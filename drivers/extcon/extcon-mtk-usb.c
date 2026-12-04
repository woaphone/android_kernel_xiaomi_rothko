// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: MT6989 USB dual-role / OTG / BC1.2 extcon bridge written by woaphone.
 */
/*
 * MediaTek USB Extcon & Type-C Dual-Role / OTG VBUS bridge for MT6989 (rothko).
 * Mirrors stock extcon-mtk-usb.ko:
 *  - Listens to type_c_port0 TCPC events (SOURCE_VBUS, TYPEC_STATE, DR_SWAP)
 *  - Offloads VBUS (SC858x cp_master OTG reverse mode + MT6375 5V boost) and
 *    role switch work onto an ordered workqueue so TCPC never blocks during boot
 *  - With mediatek,bypss-typec-sink, only enters USB_ROLE_DEVICE when BC1.2/psy
 *    reports SDP/CDP (PC/host), keeping USB_ROLE_NONE on AC/DCP/PD wall chargers
 *    so Android never pops up "File Transfer" on AC chargers.
 */
#include <linux/extcon-provider.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>

#include "charger_class.h"
#include "sc858x_charger.h"
#include "tcpm.h"
#include <linux/rothko_hwid.h>

struct mtk_extcon_info {
	struct device *dev;
	struct extcon_dev *edev;
	struct usb_role_switch *role_sw;
	struct workqueue_struct *extcon_wq;
	struct regulator *vbus;
	u32 vbus_vol;
	u32 vbus_cur;
	bool vbus_on;
	bool bypss_typec_sink;
	struct mutex lock;
	enum usb_role cur_role;
	bool role_synced;
	unsigned int attach_seq;

	struct tcpc_device *tcpc_dev;
	struct notifier_block tcpc_nb;
	bool tcpc_registered;

	struct notifier_block psy_nb;
	struct delayed_work wq_psy;
	struct work_struct wq_role;
	enum usb_role pending_role;
	bool role_dirty;

	struct work_struct wq_vbus;
	bool pending_vbus;
	bool vbus_dirty;
};

static const unsigned int usb_extcon_cable[] = {
	EXTCON_USB,
	EXTCON_USB_HOST,
	EXTCON_NONE,
};

static void mtk_usb_extcon_set_vbus_sync(struct mtk_extcon_info *extcon, bool is_on)
{
	struct charger_device *cp_master;
	int ret;

	if (!extcon->vbus)
		return;

	mutex_lock(&extcon->lock);
	if (extcon->vbus_on == is_on) {
		mutex_unlock(&extcon->lock);
		return;
	}

	cp_master = get_charger_by_name("cp_master");
	dev_info(extcon->dev, "vbus turn %s (cp_master=%s)\n",
		 is_on ? "on" : "off", cp_master ? "ok" : "none");

	if (is_on) {
		if (cp_master) {
			ret = sc858x_cp_set_otg_mode(cp_master, true);
			if (ret)
				dev_warn(extcon->dev, "cp_master OTG mode on failed: %d\n", ret);
		}
		if (extcon->vbus_vol) {
			ret = regulator_set_voltage(extcon->vbus, extcon->vbus_vol, INT_MAX);
			if (ret)
				dev_warn(extcon->dev, "vbus set voltage %u failed: %d\n",
					 extcon->vbus_vol, ret);
		}
		if (extcon->vbus_cur) {
			ret = regulator_set_current_limit(extcon->vbus,
							  extcon->vbus_cur, extcon->vbus_cur);
			if (ret)
				dev_warn(extcon->dev, "vbus set current %u failed: %d\n",
					 extcon->vbus_cur, ret);
		}
		ret = regulator_enable(extcon->vbus);
		if (ret) {
			dev_err(extcon->dev, "vbus regulator enable failed: %d\n", ret);
			if (cp_master)
				sc858x_cp_set_otg_mode(cp_master, false);
			mutex_unlock(&extcon->lock);
			return;
		}
		extcon->vbus_on = true;
	} else {
		regulator_disable(extcon->vbus);
		if (cp_master) {
			ret = sc858x_cp_set_otg_mode(cp_master, false);
			if (ret)
				dev_warn(extcon->dev, "cp_master OTG mode off failed: %d\n", ret);
		}
		extcon->vbus_on = false;
	}
	mutex_unlock(&extcon->lock);
}

static void mtk_usb_extcon_apply_vbus_work(struct work_struct *work)
{
	struct mtk_extcon_info *extcon =
		container_of(work, struct mtk_extcon_info, wq_vbus);
	bool want_on;

	mutex_lock(&extcon->lock);
	if (!extcon->vbus_dirty) {
		mutex_unlock(&extcon->lock);
		return;
	}
	want_on = extcon->pending_vbus;
	extcon->vbus_dirty = false;
	mutex_unlock(&extcon->lock);

	mtk_usb_extcon_set_vbus_sync(extcon, want_on);
}

static void mtk_usb_extcon_queue_vbus(struct mtk_extcon_info *extcon, bool is_on)
{
	if (!extcon->vbus)
		return;

	mutex_lock(&extcon->lock);
	extcon->pending_vbus = is_on;
	extcon->vbus_dirty = true;
	mutex_unlock(&extcon->lock);
	queue_work(extcon->extcon_wq, &extcon->wq_vbus);
}

static void mtk_usb_extcon_apply_role_work(struct work_struct *work)
{
	struct mtk_extcon_info *extcon =
		container_of(work, struct mtk_extcon_info, wq_role);
	enum usb_role new_role, old_role;
	bool synced;

	mutex_lock(&extcon->lock);
	if (!extcon->role_dirty) {
		mutex_unlock(&extcon->lock);
		return;
	}
	new_role = extcon->pending_role;
	old_role = extcon->cur_role;
	synced = extcon->role_synced;
	extcon->role_dirty = false;
	if (synced && new_role == old_role) {
		mutex_unlock(&extcon->lock);
		return;
	}
	extcon->cur_role = new_role;
	extcon->role_synced = true;
	mutex_unlock(&extcon->lock);

	dev_info(extcon->dev, "switch USB role: %s -> %s\n",
		 usb_role_string(old_role), usb_role_string(new_role));

	if (extcon->role_sw)
		usb_role_switch_set_role(extcon->role_sw, new_role);

	if (extcon->edev) {
		extcon_set_state_sync(extcon->edev, EXTCON_USB_HOST,
				      new_role == USB_ROLE_HOST);
		extcon_set_state_sync(extcon->edev, EXTCON_USB,
				      new_role == USB_ROLE_DEVICE);
	}
}

static void mtk_usb_extcon_set_role(struct mtk_extcon_info *extcon, enum usb_role role)
{
	mutex_lock(&extcon->lock);
	extcon->pending_role = role;
	extcon->role_dirty = true;
	mutex_unlock(&extcon->lock);
	queue_work(extcon->extcon_wq, &extcon->wq_role);
}

static bool mtk_usb_psy_check_one(const char *name)
{
	union power_supply_propval online = { 0 }, usb_type = { 0 }, ptype = { 0 };
	struct power_supply *psy;
	bool is_data = false;

	psy = power_supply_get_by_name(name);
	if (!psy)
		return false;

	if (power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &online) ||
	    !online.intval) {
		power_supply_put(psy);
		return false;
	}

	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_USB_TYPE, &usb_type))
		is_data = usb_type.intval == POWER_SUPPLY_USB_TYPE_SDP ||
			  usb_type.intval == POWER_SUPPLY_USB_TYPE_CDP;
	else if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_TYPE, &ptype) &&
		 (ptype.intval == POWER_SUPPLY_TYPE_USB ||
		  ptype.intval == POWER_SUPPLY_TYPE_USB_CDP))
		is_data = true;

	power_supply_put(psy);
	return is_data;
}

static bool mtk_usb_psy_is_data_host(void)
{
	if (mtk_usb_psy_check_one("mtk-master-charger"))
		return true;
	if (mtk_usb_psy_check_one("primary_chg"))
		return true;
	if (mtk_usb_psy_check_one("usb"))
		return true;
	return false;
}

static bool mtk_extcon_is_sink(u8 state)
{
	return state == TYPEC_ATTACHED_SNK || state == TYPEC_ATTACHED_NORP_SRC ||
	       state == TYPEC_ATTACHED_CUSTOM_SRC || state == TYPEC_ATTACHED_DBGACC_SNK;
}

static void mtk_usb_extcon_psy_detector(struct work_struct *work)
{
	struct mtk_extcon_info *extcon =
		container_of(to_delayed_work(work), struct mtk_extcon_info, wq_psy);
	struct tcpc_device *tcpc = extcon->tcpc_dev;
	unsigned int attach_seq;
	enum usb_role cur;

	mutex_lock(&extcon->lock);
	attach_seq = extcon->attach_seq;
	mutex_unlock(&extcon->lock);

	if (!mtk_extcon_is_sink(tcpm_inquire_typec_attach_state(tcpc)))
		return;

	if (!mtk_usb_psy_is_data_host() &&
	    !(tcpm_inquire_pd_connected(tcpc) && tcpm_inquire_usb_comm(tcpc)))
		return;

	/*
	 * Charger classification can select device mode, but an established
	 * role is owned by Type-C attach/detach and data-role swap events.
	 */
	mutex_lock(&extcon->lock);
	cur = extcon->role_dirty ? extcon->pending_role : extcon->cur_role;
	if (attach_seq == extcon->attach_seq && cur == USB_ROLE_NONE &&
	    mtk_extcon_is_sink(tcpm_inquire_typec_attach_state(tcpc))) {
		extcon->pending_role = USB_ROLE_DEVICE;
		extcon->role_dirty = true;
		queue_work(extcon->extcon_wq, &extcon->wq_role);
	}
	mutex_unlock(&extcon->lock);
}

static int mtk_usb_extcon_psy_notifier(struct notifier_block *nb,
				       unsigned long event, void *data)
{
	struct mtk_extcon_info *extcon =
		container_of(nb, struct mtk_extcon_info, psy_nb);
	struct power_supply *psy = data;

	if (!extcon->bypss_typec_sink || event != PSY_EVENT_PROP_CHANGED || !psy)
		return NOTIFY_DONE;

	if (!strcmp(psy->desc->name, "mtk-master-charger") ||
	    !strcmp(psy->desc->name, "primary_chg") ||
	    !strcmp(psy->desc->name, "usb"))
		queue_delayed_work(extcon->extcon_wq, &extcon->wq_psy, 0);

	return NOTIFY_DONE;
}

static int mtk_extcon_tcpc_notifier(struct notifier_block *nb,
				    unsigned long event, void *data)
{
	struct tcp_notify *noti = data;
	struct mtk_extcon_info *extcon =
		container_of(nb, struct mtk_extcon_info, tcpc_nb);
	u8 old_state, new_state;

	switch (event) {
	case TCP_NOTIFY_SOURCE_VBUS:
		dev_info(extcon->dev, "TCPC source vbus = %dmV %dmA\n",
			 noti->vbus_state.mv, noti->vbus_state.ma);
		mtk_usb_extcon_queue_vbus(extcon, noti->vbus_state.mv > 0);
		break;
	case TCP_NOTIFY_TYPEC_STATE:
		old_state = noti->typec_state.old_state;
		new_state = noti->typec_state.new_state;
		mutex_lock(&extcon->lock);
		extcon->attach_seq++;
		mutex_unlock(&extcon->lock);
		dev_info(extcon->dev, "TCPC typec state %u -> %u\n",
			 old_state, new_state);
		if (new_state == TYPEC_ATTACHED_SRC ||
		    new_state == TYPEC_ATTACHED_DEBUG) {
			mtk_usb_extcon_set_role(extcon, USB_ROLE_HOST);
		} else if ((old_state == TYPEC_ATTACHED_SRC ||
			    old_state == TYPEC_ATTACHED_DEBUG) &&
			   new_state == TYPEC_UNATTACHED) {
			mtk_usb_extcon_queue_vbus(extcon, false);
			mtk_usb_extcon_set_role(extcon, USB_ROLE_NONE);
		} else if (new_state == TYPEC_ATTACHED_AUDIO) {
			mtk_usb_extcon_queue_vbus(extcon, false);
			mtk_usb_extcon_set_role(extcon, USB_ROLE_NONE);
		} else if (old_state == TYPEC_UNATTACHED &&
			   mtk_extcon_is_sink(new_state)) {
			if (extcon->bypss_typec_sink)
				queue_delayed_work(extcon->extcon_wq, &extcon->wq_psy,
						   msecs_to_jiffies(100));
			else
				mtk_usb_extcon_set_role(extcon, USB_ROLE_DEVICE);
		} else if (mtk_extcon_is_sink(old_state) &&
			   new_state == TYPEC_UNATTACHED) {
			mtk_usb_extcon_set_role(extcon, USB_ROLE_NONE);
		}
		break;
	case TCP_NOTIFY_PD_STATE:
		if (extcon->bypss_typec_sink &&
		    (noti->pd_state.connected == PD_CONNECT_PE_READY_SNK ||
		     noti->pd_state.connected == PD_CONNECT_PE_READY_SNK_PD30 ||
		     noti->pd_state.connected == PD_CONNECT_PE_READY_SNK_APDO))
			queue_delayed_work(extcon->extcon_wq, &extcon->wq_psy, 0);
		break;
	case TCP_NOTIFY_DR_SWAP:
		dev_info(extcon->dev, "TCPC dr_swap new_role=%u\n",
			 noti->swap_state.new_role);
		if (noti->swap_state.new_role == PD_ROLE_DFP)
			mtk_usb_extcon_set_role(extcon, USB_ROLE_HOST);
		else if (noti->swap_state.new_role == PD_ROLE_UFP)
			mtk_usb_extcon_set_role(extcon, USB_ROLE_DEVICE);
		break;
	default:
		break;
	}
	return NOTIFY_OK;
}

static int mtk_usb_extcon_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct mtk_extcon_info *extcon;
	const char *tcpc_name = NULL;
	u8 init_state;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("suiranwozhidaowobushidiyi yebushiweiyi\n");
		pr_info("woaphone still keeps her in mind\n");
		}
	}
	extcon = devm_kzalloc(dev, sizeof(*extcon), GFP_KERNEL);
	if (!extcon)
		return -ENOMEM;

	extcon->dev = dev;
	mutex_init(&extcon->lock);
	extcon->cur_role = USB_ROLE_NONE;
	extcon->role_synced = false;
	INIT_WORK(&extcon->wq_role, mtk_usb_extcon_apply_role_work);
	INIT_WORK(&extcon->wq_vbus, mtk_usb_extcon_apply_vbus_work);
	INIT_DELAYED_WORK(&extcon->wq_psy, mtk_usb_extcon_psy_detector);

	extcon->edev = devm_extcon_dev_allocate(dev, usb_extcon_cable);
	if (IS_ERR(extcon->edev))
		return PTR_ERR(extcon->edev);
	ret = devm_extcon_dev_register(dev, extcon->edev);
	if (ret)
		return ret;

	extcon->role_sw = usb_role_switch_get(dev);
	if (IS_ERR(extcon->role_sw))
		return dev_err_probe(dev, PTR_ERR(extcon->role_sw),
				     "waiting for usb_role_switch\n");

	extcon->extcon_wq = alloc_ordered_workqueue("mtk_extcon_usb", 0);
	if (!extcon->extcon_wq) {
		usb_role_switch_put(extcon->role_sw);
		return -ENOMEM;
	}

	if (of_property_read_string(np, "tcpc", &tcpc_name)) {
		/* Secondary port (e.g. extcon-usb1) without TCPC: stay idle. */
		platform_set_drvdata(pdev, extcon);
		return 0;
	}

	extcon->tcpc_dev = tcpc_dev_get_by_name(tcpc_name);
	if (!extcon->tcpc_dev) {
		destroy_workqueue(extcon->extcon_wq);
		usb_role_switch_put(extcon->role_sw);
		return dev_err_probe(dev, -EPROBE_DEFER, "waiting for tcpc %s\n", tcpc_name);
	}

	if (of_find_property(np, "vbus-supply", NULL)) {
		extcon->vbus = devm_regulator_get(dev, "vbus");
		if (IS_ERR(extcon->vbus)) {
			ret = PTR_ERR(extcon->vbus);
			destroy_workqueue(extcon->extcon_wq);
			usb_role_switch_put(extcon->role_sw);
			return dev_err_probe(dev, ret, "waiting for vbus-supply\n");
		}
		of_property_read_u32(np, "vbus-voltage", &extcon->vbus_vol);
		of_property_read_u32(np, "vbus-current", &extcon->vbus_cur);
		extcon->vbus_on = false;
	}

	extcon->bypss_typec_sink = of_property_read_bool(np, "mediatek,bypss-typec-sink");

	extcon->psy_nb.notifier_call = mtk_usb_extcon_psy_notifier;
	ret = power_supply_reg_notifier(&extcon->psy_nb);
	if (ret)
		dev_warn(dev, "power_supply_reg_notifier failed: %d\n", ret);

	extcon->tcpc_nb.notifier_call = mtk_extcon_tcpc_notifier;
	ret = register_tcp_dev_notifier(extcon->tcpc_dev, &extcon->tcpc_nb,
					TCP_NOTIFY_TYPE_USB | TCP_NOTIFY_TYPE_VBUS |
					TCP_NOTIFY_TYPE_MISC);
	if (ret) {
		dev_err(dev, "register_tcp_dev_notifier failed: %d\n", ret);
		power_supply_unreg_notifier(&extcon->psy_nb);
		destroy_workqueue(extcon->extcon_wq);
		usb_role_switch_put(extcon->role_sw);
		return ret;
	}
	extcon->tcpc_registered = true;
	platform_set_drvdata(pdev, extcon);

	if (extcon->bypss_typec_sink && extcon->role_sw) {
		struct device_node *usb = of_graph_get_remote_node(np, -1, -1);

		if (usb) {
			struct property *block = of_find_property(usb, "cdp-block", NULL);

			/*
			 * The UDC and role switch are registered. Let BC1.2 run
			 * now because this port waits for its result before
			 * enabling the gadget pull-up.
			 */
			if (block && !of_remove_property(usb, block))
				dev_info(dev, "released cdp-block for USB role detection\n");
			of_node_put(usb);
		}
	}

	/* Sync initial role at boot (preserve PC ADB if plugged in, or Host if OTG). */
	init_state = tcpm_inquire_typec_attach_state(extcon->tcpc_dev);
	if (init_state == TYPEC_ATTACHED_SRC || init_state == TYPEC_ATTACHED_DEBUG) {
		mtk_usb_extcon_queue_vbus(extcon, true);
		mtk_usb_extcon_set_role(extcon, USB_ROLE_HOST);
	} else if (extcon->bypss_typec_sink) {
		queue_delayed_work(extcon->extcon_wq, &extcon->wq_psy, msecs_to_jiffies(200));
	} else if (mtk_extcon_is_sink(init_state)) {
		mtk_usb_extcon_set_role(extcon, USB_ROLE_DEVICE);
	} else {
		mtk_usb_extcon_set_role(extcon, USB_ROLE_NONE);
	}

	dev_info(dev, "mtk-extcon-usb ready (tcpc=%s bypss_sink=%d init_state=%u)\n",
		 tcpc_name, extcon->bypss_typec_sink, init_state);
	return 0;
}

static void mtk_usb_extcon_remove(struct platform_device *pdev)
{
	struct mtk_extcon_info *extcon = platform_get_drvdata(pdev);

	if (extcon->tcpc_registered)
		unregister_tcp_dev_notifier(extcon->tcpc_dev, &extcon->tcpc_nb,
					    TCP_NOTIFY_TYPE_USB | TCP_NOTIFY_TYPE_VBUS |
					    TCP_NOTIFY_TYPE_MISC);
	power_supply_unreg_notifier(&extcon->psy_nb);
	cancel_delayed_work_sync(&extcon->wq_psy);
	cancel_work_sync(&extcon->wq_role);
	cancel_work_sync(&extcon->wq_vbus);
	mtk_usb_extcon_set_vbus_sync(extcon, false);
	if (extcon->extcon_wq)
		destroy_workqueue(extcon->extcon_wq);
	if (extcon->role_sw)
		usb_role_switch_put(extcon->role_sw);
}

static void mtk_usb_extcon_shutdown(struct platform_device *pdev)
{
	struct mtk_extcon_info *extcon = platform_get_drvdata(pdev);

	mtk_usb_extcon_set_vbus_sync(extcon, false);
}

static const struct of_device_id mtk_usb_extcon_of_match[] = {
	{ .compatible = "mediatek,extcon-usb" },
	{ }
};
MODULE_DEVICE_TABLE(of, mtk_usb_extcon_of_match);

static struct platform_driver mtk_usb_extcon_driver = {
	.probe = mtk_usb_extcon_probe,
	.remove = mtk_usb_extcon_remove,
	.shutdown = mtk_usb_extcon_shutdown,
	.driver = {
		.name = "mtk-extcon-usb",
		.of_match_table = mtk_usb_extcon_of_match,
	},
};
module_platform_driver(mtk_usb_extcon_driver);

MODULE_DESCRIPTION("MediaTek MT6989 USB Extcon & Dual-Role Driver");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
