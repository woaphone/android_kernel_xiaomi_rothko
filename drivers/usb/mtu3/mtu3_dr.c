// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: MT6989 MTU3 3-state dual-role / OTG controller adapted by woaphone.
 */
/*
 * mtu3_dr.c - dual role switch and host glue layer
 *
 * Copyright (C) 2016 MediaTek Inc.
 *
 * Author: Chunfeng Yun <chunfeng.yun@mediatek.com>
 */

#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/platform_device.h>
#include <linux/string_choices.h>
#include "mtu3.h"
#include "mtu3_dr.h"
#include "mtu3_debug.h"
#include <linux/rothko_hwid.h>

#define USB2_PORT 2
#define USB3_PORT 3

static inline struct ssusb_mtk *otg_sx_to_ssusb(struct otg_switch_mtk *otg_sx)
{
	return container_of(otg_sx, struct ssusb_mtk, otg_switch);
}

static void toggle_opstate(struct ssusb_mtk *ssusb)
{
	mtu3_setbits(ssusb->mac_base, U3D_DEVICE_CONTROL, DC_SESSION);
	mtu3_setbits(ssusb->mac_base, U3D_POWER_MANAGEMENT, SOFT_CONN);
}

/* only port0 supports dual-role mode */
static int ssusb_port0_switch(struct ssusb_mtk *ssusb,
	int version, bool tohost)
{
	void __iomem *ibase = ssusb->ippc_base;
	u32 value;

	dev_dbg(ssusb->dev, "%s (switch u%d port0 to %s)\n", __func__,
		version, tohost ? "host" : "device");

	if (version == USB2_PORT) {
		/* 1. power off and disable u2 port0 */
		value = mtu3_readl(ibase, SSUSB_U2_CTRL(0));
		value |= SSUSB_U2_PORT_PDN | SSUSB_U2_PORT_DIS;
		mtu3_writel(ibase, SSUSB_U2_CTRL(0), value);

		/* 2. power on, enable u2 port0 and select its mode */
		value = mtu3_readl(ibase, SSUSB_U2_CTRL(0));
		value &= ~(SSUSB_U2_PORT_PDN | SSUSB_U2_PORT_DIS);
		if (tohost) {
			value &= ~SSUSB_U2_PORT_OTG_SEL;
			value |= SSUSB_U2_PORT_HOST_SEL;
		} else {
			value &= ~SSUSB_U2_PORT_HOST_SEL;
		}
		mtu3_writel(ibase, SSUSB_U2_CTRL(0), value);
	} else {
		/* 1. power off and disable u3 port0 */
		value = mtu3_readl(ibase, SSUSB_U3_CTRL(0));
		value |= SSUSB_U3_PORT_PDN | SSUSB_U3_PORT_DIS;
		mtu3_writel(ibase, SSUSB_U3_CTRL(0), value);

		/* 2. power on, enable u3 port0 and select its mode */
		value = mtu3_readl(ibase, SSUSB_U3_CTRL(0));
		value &= ~(SSUSB_U3_PORT_PDN | SSUSB_U3_PORT_DIS);
		if (tohost) {
			value &= ~SSUSB_U3_PORT_DUAL_MODE;
			value |= SSUSB_U3_PORT_HOST_SEL;
		} else {
			value &= ~SSUSB_U3_PORT_HOST_SEL;
		}
		mtu3_writel(ibase, SSUSB_U3_CTRL(0), value);
	}

	return 0;
}

static int ssusb_match_xhci_child(struct device *dev, void *data)
{
	struct device_node *np = dev->of_node;

	if (!np)
		return 0;
	if (of_device_is_compatible(np, "mediatek,mtk-xhci") ||
	    of_device_is_compatible(np, "mediatek,mtk-xhci-p1")) {
		*(struct platform_device **)data = to_platform_device(dev);
		get_device(dev);
		return 1;
	}
	return 0;
}

static struct platform_device *ssusb_find_xhci_pdev(struct ssusb_mtk *ssusb)
{
	struct platform_device *pdev = NULL;

	device_for_each_child(ssusb->dev, &pdev, ssusb_match_xhci_child);
	return pdev;
}

static int ssusb_xhci_detach(struct ssusb_mtk *ssusb)
{
	struct platform_device *xhci_pdev = ssusb_find_xhci_pdev(ssusb);
	int ret;

	if (!xhci_pdev)
		return 0;

	/* Block automatic re-binding while clocks/power are off. */
	ret = device_set_driver_override(&xhci_pdev->dev, "mtu3-xhci-disabled");
	if (!ret)
		device_release_driver(&xhci_pdev->dev);
	put_device(&xhci_pdev->dev);
	return ret;
}

static int ssusb_xhci_attach(struct ssusb_mtk *ssusb)
{
	struct platform_device *xhci_pdev = ssusb_find_xhci_pdev(ssusb);
	int ret;

	if (!xhci_pdev)
		return -ENODEV;

	ret = device_set_driver_override(&xhci_pdev->dev, "");
	if (!ret) {
		ret = device_attach(&xhci_pdev->dev);
		if (ret >= 0)
			ret = ret == 1 ? 0 : -ENODEV;
	}
	put_device(&xhci_pdev->dev);
	return ret;
}

static int ssusb_ip_sleep(struct ssusb_mtk *ssusb)
{
	void __iomem *ibase = ssusb->ippc_base;
	u32 value;
	int ret;

	/* Power down/disable u3 port0 and clear dual-mode trap bit */
	value = mtu3_readl(ibase, SSUSB_U3_CTRL(0));
	value |= SSUSB_U3_PORT_PDN | SSUSB_U3_PORT_DIS;
	value &= ~SSUSB_U3_PORT_DUAL_MODE;
	mtu3_writel(ibase, SSUSB_U3_CTRL(0), value);

	/* Power down/disable u2 port0 and clear OTG_SEL trap bit */
	value = mtu3_readl(ibase, SSUSB_U2_CTRL(0));
	value |= SSUSB_U2_PORT_PDN | SSUSB_U2_PORT_DIS;
	value &= ~SSUSB_U2_PORT_OTG_SEL;
	mtu3_writel(ibase, SSUSB_U2_CTRL(0), value);

	/* Power down device and host IPs */
	mtu3_setbits(ibase, U3D_SSUSB_IP_PW_CTRL2, SSUSB_IP_DEV_PDN);
	mtu3_setbits(ibase, U3D_SSUSB_IP_PW_CTRL1, SSUSB_IP_HOST_PDN);

	ret = readl_poll_timeout(ibase + U3D_SSUSB_IP_PW_STS1, value,
				 (value & SSUSB_IP_SLEEP_STS), 100, 100000);
	if (ret)
		dev_info(ssusb->dev, "ip sleep failed!!! (sts1=0x%x)\n", value);
	return ret;
}

static int switch_port_to_on(struct ssusb_mtk *ssusb, enum phy_mode mode)
{
	int ret;

	dev_info(ssusb->dev, "port on (%d)\n", mode);

	ret = ssusb_clks_enable(ssusb);
	if (ret)
		return ret;

	ret = ssusb_set_power_state(ssusb, MTU3_STATE_POWER_ON);
	if (ret)
		goto err_clks;

	ret = ssusb_phy_power_on(ssusb);
	if (ret)
		goto err_pwr;

	ret = ssusb_phy_set_mode(ssusb, mode);
	if (ret)
		goto err_phy;

	ssusb_ip_sw_reset(ssusb);
	return 0;

err_phy:
	ssusb_phy_power_off(ssusb);
err_pwr:
	ssusb_set_power_state(ssusb, MTU3_STATE_POWER_OFF);
err_clks:
	ssusb_clks_disable(ssusb);
	return ret;
}

static int switch_port_to_off(struct ssusb_mtk *ssusb)
{
	int ret;

	dev_info(ssusb->dev, "port off\n");

	if (ssusb->u3d && ssusb->u3d->irq > 0)
		synchronize_irq(ssusb->u3d->irq);
	ret = ssusb_wait_power_state(ssusb);
	if (ret)
		return ret;
	if (ssusb->is_host) {
		ret = ssusb_host_disable(ssusb);
		if (ret)
			return ret;
		ssusb->is_host = false;
		ssusb->otg_switch.current_role = USB_ROLE_NONE;
	}
	ret = ssusb_ip_sleep(ssusb);
	if (ret)
		return ret;
	ret = ssusb_phy_set_mode(ssusb, PHY_MODE_INVALID);
	if (ret)
		return ret;
	ssusb_phy_power_off(ssusb);
	ret = ssusb_set_power_state(ssusb, MTU3_STATE_POWER_OFF);
	if (ret)
		return ret;
	ssusb_clks_disable(ssusb);
	return 0;
}

static int switch_port_to_host(struct ssusb_mtk *ssusb)
{
	u32 check_clk = 0;
	int ret;

	dev_dbg(ssusb->dev, "%s\n", __func__);

	ssusb_port0_switch(ssusb, USB2_PORT, true);

	if (ssusb->otg_switch.is_u3_drd) {
		ssusb_port0_switch(ssusb, USB3_PORT, true);
		check_clk = SSUSB_U3_MAC_RST_B_STS;
	}

	ret = ssusb_check_clocks(ssusb, check_clk);
	if (ret)
		return ret;

	/*
	 * On MT6989 (or whenever device IP is powered down after mtu3_stop()),
	 * touching mac_base in toggle_opstate() causes an AXI hang.
	 */
	if (!ssusb->mt6989 && ssusb->u3d && ssusb->u3d->is_active)
		toggle_opstate(ssusb);
	return 0;
}

static int switch_port_to_device(struct ssusb_mtk *ssusb)
{
	u32 check_clk = 0;

	dev_dbg(ssusb->dev, "%s\n", __func__);

	ssusb_port0_switch(ssusb, USB2_PORT, false);

	if (ssusb->otg_switch.is_u3_drd) {
		ssusb_port0_switch(ssusb, USB3_PORT, false);
		check_clk = SSUSB_U3_MAC_RST_B_STS;
	}

	return ssusb_check_clocks(ssusb, check_clk);
}

int ssusb_set_vbus(struct otg_switch_mtk *otg_sx, int is_on)
{
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);
	struct regulator *vbus = otg_sx->vbus;
	bool enable = !!is_on;
	int ret = 0;

	if (!vbus)
		return 0;

	mutex_lock(&otg_sx->vbus_lock);
	if (enable != otg_sx->vbus_enabled) {
		ret = enable ? regulator_enable(vbus) : regulator_disable(vbus);
		if (ret)
			dev_err(ssusb->dev, "failed to turn VBUS %s: %d\n",
				str_on_off(enable), ret);
		else
			otg_sx->vbus_enabled = enable;
	}
	mutex_unlock(&otg_sx->vbus_lock);

	return ret;
}

static int ssusb_leave_host(struct ssusb_mtk *ssusb)
{
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;
	int ret;

	/* Keep HOST visible until VBUS, xHCI and the bus have all quiesced. */
	WRITE_ONCE(otg_sx->host_cleanup_pending, true);
	ret = ssusb_set_vbus(otg_sx, 0);
	if (ret)
		return ret;
	msleep(50);
	ret = ssusb_xhci_detach(ssusb);
	if (ret)
		return ret;
	ret = switch_port_to_off(ssusb);
	if (ret)
		return ret;
	msleep(50);
	WRITE_ONCE(otg_sx->host_cleanup_pending, false);
	return 0;
}

static void ssusb_stop_gadget(struct mtu3 *mtu)
{
	unsigned long flags;
	bool connected;

	spin_lock_irqsave(&mtu->lock, flags);
	connected = mtu->connected;
	mtu->connected = false;
	mtu->g.speed = USB_SPEED_UNKNOWN;
	if (mtu->is_active) {
		mtu3_stop(mtu);
		mtu3_gadget_disconnect(mtu);
	}
	spin_unlock_irqrestore(&mtu->lock, flags);

	/* The link-speed IRQ took a reference on connection. */
	if (connected)
		pm_runtime_put(mtu->dev);
}

static int ssusb_set_mode_v2(struct otg_switch_mtk *otg_sx, enum usb_role desired_role)
{
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);
	struct mtu3 *mtu = ssusb->u3d;
	enum usb_role current_role = otg_sx->current_role;
	unsigned long flags, expire;
	int ret, cleanup_ret;

	if (current_role == desired_role && !otg_sx->host_cleanup_pending &&
	    (current_role != USB_ROLE_NONE || !ssusb->clk_enabled))
		return 0;

	dev_info(ssusb->dev, "set role (clk_mgr): %s -> %s\n",
		 usb_role_string(current_role), usb_role_string(desired_role));
	mtu3_dbg_trace(ssusb->dev, "set role : %s", usb_role_string(desired_role));

	expire = jiffies + HZ;
	while (time_before(jiffies, expire) && READ_ONCE(ssusb->is_suspended))
		msleep(20);
	if (READ_ONCE(ssusb->is_suspended))
		return -EBUSY;

	ret = pm_runtime_resume_and_get(ssusb->dev);
	if (ret)
		return ret;

	/* Step 1: leave current role and cleanly power off IP/PHY/SPM/clks */
	switch (otg_sx->host_cleanup_pending ? USB_ROLE_HOST : current_role) {
	case USB_ROLE_HOST:
		ret = ssusb_leave_host(ssusb);
		if (ret)
			goto out_put;
		break;
	case USB_ROLE_DEVICE:
		ssusb_stop_gadget(mtu);
		mtu3_device_disable(mtu);
		otg_sx->current_role = USB_ROLE_NONE;
		ret = switch_port_to_off(ssusb);
		if (ret) {
			dev_warn(ssusb->dev,
				 "device port off incomplete (%d), keeping wakelock\n",
				 ret);
			goto out_put;
		}
		pm_relax(ssusb->dev);
		break;
	case USB_ROLE_NONE:
		/* Retry an incomplete device power-off before another IP reset. */
		if (ssusb->clk_enabled) {
			ret = switch_port_to_off(ssusb);
			if (ret)
				goto out_put;
			pm_relax(ssusb->dev);
		}
		break;
	default:
		dev_err(ssusb->dev, "invalid current role: %d\n", current_role);
	}

	/* Step 2: enter desired role with full IP reset and fresh xHCI probe */
	switch (desired_role) {
	case USB_ROLE_HOST:
		ret = switch_port_to_on(ssusb, PHY_MODE_USB_HOST);
		if (ret) {
			dev_err(ssusb->dev, "failed to power on for host: %d\n", ret);
			goto out_put;
		}
		ssusb->is_host = true;
		ret = ssusb_host_enable(ssusb);
		if (ret)
			goto detach_host;
		ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_HOST);
		ret = switch_port_to_host(ssusb);
		if (ret)
			goto detach_host;
		ret = ssusb_xhci_attach(ssusb);
		if (ret) {
			dev_err(ssusb->dev, "failed to attach xhci child: %d\n", ret);
			goto detach_host;
		}
		ssusb_set_noise_still_tr(ssusb);
		ret = ssusb_set_vbus(otg_sx, 1);
		if (ret)
			goto detach_host;
		break;
	case USB_ROLE_DEVICE:
		pm_stay_awake(ssusb->dev);
		ret = switch_port_to_on(ssusb, PHY_MODE_USB_DEVICE);
		if (ret) {
			dev_err(ssusb->dev, "failed to power on for device: %d\n", ret);
			pm_relax(ssusb->dev);
			goto out_put;
		}
		ssusb->is_host = false;
		ret = mtu3_device_enable(mtu);
		if (ret)
			goto disable_device;
		ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_DEVICE);
		ret = switch_port_to_device(ssusb);
		if (ret)
			goto disable_device;
		spin_lock_irqsave(&mtu->lock, flags);
		if (!mtu->is_active)
			mtu3_start(mtu);
		spin_unlock_irqrestore(&mtu->lock, flags);
		break;
	case USB_ROLE_NONE:
		ssusb->is_host = false;
		break;
	default:
		dev_err(ssusb->dev, "invalid desired role: %d\n", desired_role);
		ret = -EINVAL;
		goto out_put;
	}

	otg_sx->current_role = desired_role;
	goto out_put;

detach_host:
	cleanup_ret = ssusb_leave_host(ssusb);
	if (cleanup_ret) {
		if (ssusb->is_host)
			otg_sx->current_role = USB_ROLE_HOST;
		dev_err(ssusb->dev, "failed to unwind host: %d\n", cleanup_ret);
	}
	goto out_put;
disable_device:
	mtu3_device_disable(mtu);
	cleanup_ret = switch_port_to_off(ssusb);
	if (cleanup_ret)
		dev_err(ssusb->dev, "failed to unwind device: %d\n", cleanup_ret);
	pm_relax(ssusb->dev);
out_put:
	pm_runtime_put(ssusb->dev);
	return ret;
}

static void ssusb_mode_sw_work_v2(struct work_struct *work)
{
	struct otg_switch_mtk *otg_sx =
		container_of(work, struct otg_switch_mtk, dr_work);

	ssusb_set_mode_v2(otg_sx, READ_ONCE(otg_sx->desired_role));
}

static void ssusb_mode_sw_work(struct work_struct *work)
{
	struct otg_switch_mtk *otg_sx =
		container_of(work, struct otg_switch_mtk, dr_work);
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);
	struct mtu3 *mtu = ssusb->u3d;
	enum usb_role desired_role = otg_sx->desired_role;
	enum usb_role current_role = otg_sx->current_role;
	unsigned long flags;
	int ret;

	if (current_role == desired_role)
		return;

	dev_info(ssusb->dev, "set role: %s -> %s\n",
		 usb_role_string(current_role), usb_role_string(desired_role));
	mtu3_dbg_trace(ssusb->dev, "set role : %s", usb_role_string(desired_role));
	pm_runtime_get_sync(ssusb->dev);

	switch (desired_role) {
	case USB_ROLE_HOST:
		ssusb_stop_gadget(mtu);
		otg_sx->current_role = USB_ROLE_NONE;
		ret = ssusb_phy_set_mode(ssusb, PHY_MODE_USB_HOST);
		if (ret)
			goto mode_err;
		ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_HOST);
		ret = ssusb_host_enable(ssusb);
		if (ret)
			goto mode_err;
		ret = switch_port_to_host(ssusb);
		if (ret)
			goto mode_err;
		ret = ssusb_set_vbus(otg_sx, 1);
		if (ret)
			goto mode_err;
		ssusb->is_host = true;
		otg_sx->current_role = USB_ROLE_HOST;
		break;
	case USB_ROLE_DEVICE:
		ret = ssusb_set_vbus(otg_sx, 0);
		if (ret)
			goto mode_err;
		ret = ssusb_phy_set_mode(ssusb, PHY_MODE_USB_DEVICE);
		if (ret)
			goto mode_err;
		ssusb->is_host = false;
		otg_sx->current_role = USB_ROLE_NONE;
		ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_DEVICE);
		ret = switch_port_to_device(ssusb);
		if (ret)
			goto mode_err;
		spin_lock_irqsave(&mtu->lock, flags);
		if (!mtu->is_active)
			mtu3_start(mtu);
		spin_unlock_irqrestore(&mtu->lock, flags);
		otg_sx->current_role = USB_ROLE_DEVICE;
		break;
	case USB_ROLE_NONE:
		ret = ssusb_set_vbus(otg_sx, 0);
		if (ret)
			goto mode_err;
		if (current_role == USB_ROLE_HOST) {
			ret = ssusb_phy_set_mode(ssusb, PHY_MODE_USB_DEVICE);
			if (ret)
				goto mode_err;
		}
		ssusb->is_host = false;
		ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_DEVICE);
		ssusb_stop_gadget(mtu);
		otg_sx->current_role = USB_ROLE_NONE;
		ret = switch_port_to_device(ssusb);
		if (ret)
			goto mode_err;
		break;
	default:
		dev_err(ssusb->dev, "invalid role\n");
	}
	pm_runtime_put(ssusb->dev);
	return;

mode_err:
	dev_err(ssusb->dev, "failed to switch USB role: %d\n", ret);
	pm_runtime_put(ssusb->dev);
}

static void ssusb_set_mode(struct otg_switch_mtk *otg_sx, enum usb_role role)
{
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);

	if (ssusb->dr_mode != USB_DR_MODE_OTG)
		return;

	WRITE_ONCE(otg_sx->desired_role, role);
	queue_work(system_freezable_wq, &otg_sx->dr_work);
}

static int ssusb_id_notifier(struct notifier_block *nb,
	unsigned long event, void *ptr)
{
	struct otg_switch_mtk *otg_sx =
		container_of(nb, struct otg_switch_mtk, id_nb);

	ssusb_set_mode(otg_sx, event ? USB_ROLE_HOST : USB_ROLE_DEVICE);

	return NOTIFY_DONE;
}

static int ssusb_extcon_register(struct otg_switch_mtk *otg_sx)
{
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);
	struct extcon_dev *edev = otg_sx->edev;
	int ret;

	/* extcon is optional */
	if (!edev)
		return 0;

	otg_sx->id_nb.notifier_call = ssusb_id_notifier;
	ret = devm_extcon_register_notifier(ssusb->dev, edev, EXTCON_USB_HOST,
					&otg_sx->id_nb);
	if (ret < 0) {
		dev_err(ssusb->dev, "failed to register notifier for USB-HOST\n");
		return ret;
	}

	ret = extcon_get_state(edev, EXTCON_USB_HOST);
	dev_dbg(ssusb->dev, "EXTCON_USB_HOST: %d\n", ret);

	/* default as host, switch to device mode if needed */
	if (!ret)
		ssusb_set_mode(otg_sx, USB_ROLE_DEVICE);

	return 0;
}

/*
 * We provide an interface via debugfs to switch between host and device modes
 * depending on user input.
 * This is useful in special cases, such as uses TYPE-A receptacle but also
 * wants to support dual-role mode.
 */
void ssusb_mode_switch(struct ssusb_mtk *ssusb, int to_host)
{
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;

	ssusb_set_mode(otg_sx, to_host ? USB_ROLE_HOST : USB_ROLE_DEVICE);
}

void ssusb_set_force_mode(struct ssusb_mtk *ssusb,
			  enum mtu3_dr_force_mode mode)
{
	u32 value;

	value = mtu3_readl(ssusb->ippc_base, SSUSB_U2_CTRL(0));
	switch (mode) {
	case MTU3_DR_FORCE_DEVICE:
		value |= SSUSB_U2_PORT_FORCE_IDDIG | SSUSB_U2_PORT_RG_IDDIG;
		break;
	case MTU3_DR_FORCE_HOST:
		value |= SSUSB_U2_PORT_FORCE_IDDIG;
		value &= ~SSUSB_U2_PORT_RG_IDDIG;
		break;
	case MTU3_DR_FORCE_NONE:
		value &= ~(SSUSB_U2_PORT_FORCE_IDDIG | SSUSB_U2_PORT_RG_IDDIG);
		break;
	default:
		return;
	}
	mtu3_writel(ssusb->ippc_base, SSUSB_U2_CTRL(0), value);
}

static int ssusb_role_sw_set(struct usb_role_switch *sw, enum usb_role role)
{
	struct ssusb_mtk *ssusb = usb_role_switch_get_drvdata(sw);
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;

	if (ssusb->clk_mgr) {
		guard(mutex)(&otg_sx->role_lock);

		if (!otg_sx->role_ready)
			return -ENODEV;
		return ssusb_set_mode_v2(otg_sx, role);
	}

	ssusb_set_mode(otg_sx, role);

	return 0;
}

static enum usb_role ssusb_role_sw_get(struct usb_role_switch *sw)
{
	struct ssusb_mtk *ssusb = usb_role_switch_get_drvdata(sw);
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;

	guard(mutex)(&otg_sx->role_lock);
	return otg_sx->role_ready ? otg_sx->current_role : USB_ROLE_NONE;
}

static int ssusb_role_sw_register(struct otg_switch_mtk *otg_sx)
{
	struct usb_role_switch_desc role_sx_desc = { 0 };
	struct ssusb_mtk *ssusb = otg_sx_to_ssusb(otg_sx);
	struct device *dev = ssusb->dev;
	enum usb_dr_mode mode;
	int ret;

	if (!otg_sx->role_sw_used)
		return 0;

	mode = usb_get_role_switch_default_mode(dev);
	if (mode == USB_DR_MODE_PERIPHERAL)
		otg_sx->default_role = USB_ROLE_DEVICE;
	else if (mode == USB_DR_MODE_HOST)
		otg_sx->default_role = USB_ROLE_HOST;
	else
		otg_sx->default_role = USB_ROLE_NONE;
	otg_sx->current_role = ssusb->is_host ? USB_ROLE_HOST : USB_ROLE_DEVICE;

	role_sx_desc.set = ssusb_role_sw_set;
	role_sx_desc.get = ssusb_role_sw_get;
	role_sx_desc.fwnode = dev_fwnode(dev);
	role_sx_desc.driver_data = ssusb;
	role_sx_desc.allow_userspace_control = true;
	mutex_init(&otg_sx->role_lock);
	mutex_lock(&otg_sx->role_lock);
	otg_sx->role_sw = usb_role_switch_register(dev, &role_sx_desc);
	if (IS_ERR(otg_sx->role_sw)) {
		mutex_unlock(&otg_sx->role_lock);
		return PTR_ERR(otg_sx->role_sw);
	}

	if (ssusb->clk_mgr)
		otg_sx->default_role = USB_ROLE_NONE;

	if (otg_sx->default_role == USB_ROLE_NONE) {
		if (ssusb->clk_mgr) {
			/* Keep the switch available to retry a failed boot-idle transition. */
			ret = ssusb_leave_host(ssusb);
			if (ret)
				dev_warn(dev, "initial host cleanup pending: %d\n", ret);
		} else {
			ret = ssusb_set_vbus(otg_sx, 0);
			if (!ret)
				ret = ssusb_phy_set_mode(ssusb, PHY_MODE_USB_DEVICE);
			if (!ret) {
				ssusb_set_force_mode(ssusb, MTU3_DR_FORCE_DEVICE);
				ret = switch_port_to_device(ssusb);
			}
			if (ret) {
				mutex_unlock(&otg_sx->role_lock);
				usb_role_switch_unregister(otg_sx->role_sw);
				return ret;
			}
			ssusb->is_host = false;
			otg_sx->current_role = USB_ROLE_NONE;
		}
		WRITE_ONCE(otg_sx->desired_role, USB_ROLE_NONE);
	} else {
		ssusb_set_mode(otg_sx, otg_sx->default_role);
	}

	otg_sx->role_ready = true;
	mutex_unlock(&otg_sx->role_lock);
	return 0;
}

int ssusb_otg_switch_init(struct ssusb_mtk *ssusb)
{
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;
	int ret = 0;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko mtu3: buyaoqipianwo woxiangxinnide\n");
		}
	}
	INIT_WORK(&otg_sx->dr_work,
		  ssusb->clk_mgr ? ssusb_mode_sw_work_v2 : ssusb_mode_sw_work);
	if (ssusb->clk_mgr && ssusb->is_host)
		otg_sx->current_role = USB_ROLE_HOST;

	if (otg_sx->manual_drd_enabled)
		ssusb_dr_debugfs_init(ssusb);
	else if (otg_sx->role_sw_used)
		ret = ssusb_role_sw_register(otg_sx);
	else
		ret = ssusb_extcon_register(otg_sx);

	return ret;
}

void ssusb_otg_switch_exit(struct ssusb_mtk *ssusb)
{
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;

	if (otg_sx->role_sw) {
		guard(mutex)(&otg_sx->role_lock);

		otg_sx->role_ready = false;
	}
	cancel_work_sync(&otg_sx->dr_work);
	if (otg_sx->current_role == USB_ROLE_DEVICE) {
		ssusb_stop_gadget(ssusb->u3d);
		if (ssusb->clk_mgr)
			pm_relax(ssusb->dev);
	}
	usb_role_switch_unregister(otg_sx->role_sw);
}
