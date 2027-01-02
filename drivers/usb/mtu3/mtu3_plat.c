// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2016 MediaTek Inc.
 *
 * Author: Chunfeng Yun <chunfeng.yun@mediatek.com>
 */

#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/reset.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>

#include "mtu3.h"
#include "mtu3_dr.h"
#include "mtu3_debug.h"

/* MT6989 IPPC resource requests, from the vendor MTU3 driver. */
#define U3D_SSUSB_SPM_CTRL	0x40
#define U3D_SSUSB_SPM_CTRL_ACK	0x44
#define SSUSB_SPM_EMI_EN		BIT(6)
#define SSUSB_SPM_DDR_EN		BIT(4)
#define SSUSB_SPM_VRF18_REQ	BIT(3)
#define SSUSB_SPM_APSRC_REQ	BIT(2)
#define SSUSB_SPM_INFRE_REQ	BIT(1)
#define SSUSB_SPM_SRCCLKENA	BIT(0)
#define SSUSB_SPM_REQ_MSK \
	(SSUSB_SPM_SRCCLKENA | SSUSB_SPM_INFRE_REQ | SSUSB_SPM_APSRC_REQ | \
	 SSUSB_SPM_VRF18_REQ | SSUSB_SPM_DDR_EN | SSUSB_SPM_EMI_EN)
#define SSUSB_SPM_FORCE_HW_REQ_MSK	GENMASK(14, 8)
#define MTK_SIP_KERNEL_USB_CONTROL	MTK_SIP_SMC_CMD(0x527)

enum ssusb_smc_request {
	SSUSB_SMC_HWRECS_RESUME = 2,
	SSUSB_SMC_HWRECS_SUSPEND = 3,
};

int ssusb_set_power_state(struct ssusb_mtk *ssusb, enum mtu3_power_state state)
{
	struct arm_smccc_res res;
	void __iomem *ibase = ssusb->ippc_base;
	u32 request, value;
	int smc_req = -1;
	int ret;

	if (!ssusb->clk_mgr || !ssusb->clk_enabled)
		return 0;

	if (state == MTU3_STATE_POWER_OFF && !ssusb->spm_powered)
		return 0;
	if (state == MTU3_STATE_POWER_ON && ssusb->spm_powered)
		return 0;

	request = mtu3_readl(ibase, U3D_SSUSB_SPM_CTRL);
	request &= ~SSUSB_SPM_FORCE_HW_REQ_MSK;
	switch (state) {
	case MTU3_STATE_POWER_ON:
		request |= SSUSB_SPM_REQ_MSK;
		break;
	case MTU3_STATE_POWER_OFF:
		request &= ~SSUSB_SPM_REQ_MSK;
		break;
	case MTU3_STATE_RESUME:
		request |= SSUSB_SPM_REQ_MSK;
		smc_req = SSUSB_SMC_HWRECS_RESUME;
		break;
	case MTU3_STATE_SUSPEND:
		request &= ~SSUSB_SPM_REQ_MSK;
		smc_req = SSUSB_SMC_HWRECS_SUSPEND;
		break;
	}
	mtu3_writel(ibase, U3D_SSUSB_SPM_CTRL, request);
	ret = readl_poll_timeout_atomic(ibase + U3D_SSUSB_SPM_CTRL_ACK,
		value, (value & SSUSB_SPM_REQ_MSK) ==
		(request & SSUSB_SPM_REQ_MSK), 100, 20000);
	if (ret) {
		dev_err(ssusb->dev, "resource ACK timeout: request %#x, ACK %#x\n",
			request, value);
		return ret;
	}
	mdelay(2);
	if (smc_req >= 0)
		arm_smccc_smc(MTK_SIP_KERNEL_USB_CONTROL, smc_req,
			     0, 0, 0, 0, 0, 0, &res);
	ssusb->spm_powered = (state == MTU3_STATE_POWER_ON ||
			      state == MTU3_STATE_RESUME);
	return 0;
}

int ssusb_wait_power_state(struct ssusb_mtk *ssusb)
{
	unsigned long expire;
	u32 val = 0;

	if (IS_ERR_OR_NULL(ssusb->usb_mbist))
		return 0;

	expire = jiffies + msecs_to_jiffies(3000);
	while (time_before(jiffies, expire)) {
		if (regmap_read(ssusb->usb_mbist, USB_MBIST_STATUS_REG, &val))
			return -EIO;
		if (val & USB_MBIST_IDLE_BIT)
			return 0;
		dev_info_ratelimited(ssusb->dev,
				     "[WARNING] USB bus not idle, usb-mbist: 0x%x\n",
				     val);
		usleep_range(5000, 10000);
	}

	dev_warn(ssusb->dev, "[WARNING] USB bus idle wait timeout, usb-mbist: 0x%x\n",
		 val);
	return -ETIMEDOUT;
}

void ssusb_set_txdeemph(struct ssusb_mtk *ssusb)
{
	u32 txdeemph;

	if (!ssusb->gen1_txdeemph || !ssusb->mac_base)
		return;

	txdeemph = mtu3_readl(ssusb->mac_base, U3D_TXDEEMPH);
	txdeemph &= ~PIPE_TXDEEMPH_MASK;
	txdeemph |= PIPE_TXDEEMPH(0x1);
	mtu3_writel(ssusb->mac_base, U3D_TXDEEMPH, txdeemph);

	txdeemph = mtu3_readl(ssusb->mac_base, U3D_CP5_CP7_TXDEEMPH);
	txdeemph &= ~PIPE_CP5_CP7_TXDEEMPH_MASK;
	txdeemph |= PIPE_CP5_CP7_TXDEEMPH(0x1);
	mtu3_writel(ssusb->mac_base, U3D_CP5_CP7_TXDEEMPH, txdeemph);
}

void ssusb_set_noise_still_tr(struct ssusb_mtk *ssusb)
{
	if (!ssusb->noise_still_tr || !ssusb->mac_base)
		return;

	mtu3_setbits(ssusb->mac_base, U3D_USB_BUS_PERFORMANCE,
		     NOISE_STILL_TRANSFER);
	mtu3_setbits(ssusb->ippc_base, U3D_SSUSB_IP_SPARE0,
		     SSUSB_SOF_KEEP);
}

void ssusb_set_force_vbus(struct ssusb_mtk *ssusb, bool on)
{
	u32 u2ctl, misc;

	if (!ssusb->force_vbus)
		return;

	u2ctl = mtu3_readl(ssusb->ippc_base, SSUSB_U2_CTRL(0));
	misc = mtu3_readl(ssusb->mac_base, U3D_MISC_CTRL);
	if (on) {
		u2ctl &= ~SSUSB_U2_PORT_OTG_SEL;
		misc |= VBUS_FRC_EN | VBUS_ON;
	} else {
		u2ctl |= SSUSB_U2_PORT_OTG_SEL;
		misc &= ~(VBUS_FRC_EN | VBUS_ON);
	}
	mtu3_writel(ssusb->ippc_base, SSUSB_U2_CTRL(0), u2ctl);
	mtu3_writel(ssusb->mac_base, U3D_MISC_CTRL, misc);
}

int ssusb_phy_set_mode(struct ssusb_mtk *ssusb, enum phy_mode mode)
{
	int i, ret;

	if (!ssusb->mt6989)
		return 0;
	for (i = 0; i < ssusb->num_phys; i++) {
		ret = phy_set_mode(ssusb->phys[i], mode);
		if (ret)
			return ret;
	}
	return 0;
}

/* u2-port0 should be powered on and enabled; */
int ssusb_check_clocks(struct ssusb_mtk *ssusb, u32 ex_clks)
{
	void __iomem *ibase = ssusb->ippc_base;
	u32 value, check_val;
	int ret;

	check_val = ex_clks | SSUSB_SYS125_RST_B_STS | SSUSB_SYSPLL_STABLE |
			SSUSB_REF_RST_B_STS;

	ret = readl_poll_timeout(ibase + U3D_SSUSB_IP_PW_STS1, value,
			(check_val == (value & check_val)), 100, 20000);
	if (ret) {
		dev_err(ssusb->dev, "clks of sts1 are not stable!\n");
		return ret;
	}

	ret = readl_poll_timeout(ibase + U3D_SSUSB_IP_PW_STS2, value,
			(value & SSUSB_U2_MAC_SYS_RST_B_STS), 100, 10000);
	if (ret) {
		dev_err(ssusb->dev, "mac2 clock is not stable\n");
		return ret;
	}

	return 0;
}

static int wait_for_ip_sleep(struct ssusb_mtk *ssusb)
{
	bool sleep_check = true;
	u32 value;
	int ret;

	if (!ssusb->is_host)
		sleep_check = ssusb_gadget_ip_sleep_check(ssusb);

	if (!sleep_check)
		return 0;

	/* wait for ip enter sleep mode */
	ret = readl_poll_timeout(ssusb->ippc_base + U3D_SSUSB_IP_PW_STS1, value,
				 (value & SSUSB_IP_SLEEP_STS), 100, 100000);
	if (ret) {
		dev_err(ssusb->dev, "ip sleep failed!!!\n");
		ret = -EBUSY;
	} else {
		/* workaround: avoid wrong wakeup signal latch for some soc */
		usleep_range(100, 200);
	}

	return ret;
}

static int ssusb_phy_init(struct ssusb_mtk *ssusb)
{
	int i;
	int ret;

	for (i = 0; i < ssusb->num_phys; i++) {
		ret = phy_init(ssusb->phys[i]);
		if (ret)
			goto exit_phy;
	}
	return 0;

exit_phy:
	for (; i > 0; i--)
		phy_exit(ssusb->phys[i - 1]);

	return ret;
}

static int ssusb_phy_exit(struct ssusb_mtk *ssusb)
{
	int i;

	for (i = 0; i < ssusb->num_phys; i++)
		phy_exit(ssusb->phys[i]);

	return 0;
}

int ssusb_clks_enable(struct ssusb_mtk *ssusb)
{
	int ret;

	if (ssusb->clk_enabled)
		return 0;

	ret = clk_bulk_prepare_enable(BULK_CLKS_CNT, ssusb->clks);
	if (!ret)
		ssusb->clk_enabled = true;
	return ret;
}

void ssusb_clks_disable(struct ssusb_mtk *ssusb)
{
	if (!ssusb->clk_enabled)
		return;

	clk_bulk_disable_unprepare(BULK_CLKS_CNT, ssusb->clks);
	ssusb->clk_enabled = false;
}

int ssusb_phy_power_on(struct ssusb_mtk *ssusb)
{
	int i;
	int ret;

	if (ssusb->phy_powered)
		return 0;

	for (i = 0; i < ssusb->num_phys; i++) {
		ret = phy_power_on(ssusb->phys[i]);
		if (ret)
			goto power_off_phy;
	}
	ssusb->phy_powered = true;
	return 0;

power_off_phy:
	for (; i > 0; i--)
		phy_power_off(ssusb->phys[i - 1]);

	return ret;
}

void ssusb_phy_power_off(struct ssusb_mtk *ssusb)
{
	unsigned int i;

	if (!ssusb->phy_powered)
		return;

	for (i = 0; i < ssusb->num_phys; i++)
		phy_power_off(ssusb->phys[i]);
	ssusb->phy_powered = false;
}

static int ssusb_rscs_init(struct ssusb_mtk *ssusb)
{
	int ret = 0;

	ret = regulator_enable(ssusb->vusb33);
	if (ret) {
		dev_err(ssusb->dev, "failed to enable vusb33\n");
		goto vusb33_err;
	}

	ret = ssusb_clks_enable(ssusb);
	if (ret)
		goto clks_err;

	ret = ssusb_phy_init(ssusb);
	if (ret) {
		dev_err(ssusb->dev, "failed to init phy\n");
		goto phy_init_err;
	}

	ret = ssusb_phy_set_mode(ssusb,
		ssusb->dr_mode == USB_DR_MODE_PERIPHERAL ? PHY_MODE_USB_DEVICE :
		ssusb->dr_mode == USB_DR_MODE_HOST ? PHY_MODE_USB_HOST : PHY_MODE_USB_OTG);
	if (ret) {
		dev_err(ssusb->dev, "failed to set PHY mode: %d\n", ret);
		goto phy_err;
	}
	ret = ssusb_phy_power_on(ssusb);
	if (ret) {
		dev_err(ssusb->dev, "failed to power on phy\n");
		goto phy_err;
	}

	return 0;

phy_err:
	ssusb_phy_exit(ssusb);
phy_init_err:
	ssusb_clks_disable(ssusb);
clks_err:
	regulator_disable(ssusb->vusb33);
vusb33_err:
	return ret;
}

static void ssusb_rscs_exit(struct ssusb_mtk *ssusb)
{
	ssusb_set_power_state(ssusb, MTU3_STATE_POWER_OFF);
	ssusb_phy_power_off(ssusb);
	ssusb_clks_disable(ssusb);
	regulator_disable(ssusb->vusb33);
	ssusb_phy_exit(ssusb);
}

void ssusb_ip_sw_reset(struct ssusb_mtk *ssusb)
{
	/* reset whole ip (xhci & u3d) */
	mtu3_setbits(ssusb->ippc_base, U3D_SSUSB_IP_PW_CTRL0, SSUSB_IP_SW_RST);
	udelay(1);
	mtu3_clrbits(ssusb->ippc_base, U3D_SSUSB_IP_PW_CTRL0, SSUSB_IP_SW_RST);

	/*
	 * device ip may be powered on in firmware/BROM stage before entering
	 * kernel stage;
	 * power down device ip, otherwise ip-sleep will fail when working as
	 * host only mode
	 */
	mtu3_setbits(ssusb->ippc_base, U3D_SSUSB_IP_PW_CTRL2, SSUSB_IP_DEV_PDN);
}

static void ssusb_u3_drd_check(struct ssusb_mtk *ssusb)
{
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;
	u32 dev_u3p_num;
	u32 host_u3p_num;
	u32 value;

	/* u3 port0 is disabled */
	if (ssusb->u3p_dis_msk & BIT(0)) {
		otg_sx->is_u3_drd = false;
		goto out;
	}

	value = mtu3_readl(ssusb->ippc_base, U3D_SSUSB_IP_DEV_CAP);
	dev_u3p_num = SSUSB_IP_DEV_U3_PORT_NUM(value);

	value = mtu3_readl(ssusb->ippc_base, U3D_SSUSB_IP_XHCI_CAP);
	host_u3p_num = SSUSB_IP_XHCI_U3_PORT_NUM(value);

	otg_sx->is_u3_drd = !!(dev_u3p_num && host_u3p_num);

out:
	dev_info(ssusb->dev, "usb3-drd: %d\n", otg_sx->is_u3_drd);
}

static int get_ssusb_rscs(struct platform_device *pdev, struct ssusb_mtk *ssusb)
{
	struct device_node *node = pdev->dev.of_node;
	struct otg_switch_mtk *otg_sx = &ssusb->otg_switch;
	struct clk_bulk_data *clks = ssusb->clks;
	struct device *dev = &pdev->dev;
	int i;
	int ret;

	ssusb->mt6989 = of_machine_is_compatible("mediatek,MT6989");

	ssusb->vusb33 = devm_regulator_get(dev, "vusb33");
	if (IS_ERR(ssusb->vusb33)) {
		dev_err(dev, "failed to get vusb33\n");
		return PTR_ERR(ssusb->vusb33);
	}

	clks[0].id = "sys_ck";
	clks[1].id = "ref_ck";
	clks[2].id = "mcu_ck";
	clks[3].id = "dma_ck";
	clks[4].id = ssusb->mt6989 &&
		    of_property_match_string(node, "clock-names", "host_ck") >= 0 ?
			"host_ck" : "xhci_ck";
	clks[5].id = "frmcnt_ck";
	ret = devm_clk_bulk_get_optional(dev, BULK_CLKS_CNT, clks);
	if (ret)
		return ret;

	ssusb->num_phys = of_count_phandle_with_args(node,
			"phys", "#phy-cells");
	if (ssusb->num_phys > 0) {
		ssusb->phys = devm_kcalloc(dev, ssusb->num_phys,
					sizeof(*ssusb->phys), GFP_KERNEL);
		if (!ssusb->phys)
			return -ENOMEM;
	} else {
		ssusb->num_phys = 0;
	}

	for (i = 0; i < ssusb->num_phys; i++) {
		ssusb->phys[i] = devm_of_phy_get_by_index(dev, node, i);
		if (IS_ERR(ssusb->phys[i])) {
			dev_err(dev, "failed to get phy-%d\n", i);
			return PTR_ERR(ssusb->phys[i]);
		}
	}

	ssusb->ippc_base = devm_platform_ioremap_resource_byname(pdev, "ippc");
	if (IS_ERR(ssusb->ippc_base))
		return PTR_ERR(ssusb->ippc_base);

	ssusb->wakeup_irq = platform_get_irq_byname_optional(pdev, "wakeup");
	if (ssusb->wakeup_irq == -EPROBE_DEFER)
		return ssusb->wakeup_irq;

	ssusb->force_vbus = ssusb->mt6989 &&
			    of_property_read_bool(node, "mediatek,force-vbus");
	ssusb->clk_mgr = ssusb->mt6989 &&
			 of_property_read_bool(node, "mediatek,clk-mgr");
	ssusb->noise_still_tr = of_property_read_bool(node, "mediatek,noise-still-tr");
	ssusb->gen1_txdeemph = of_property_read_bool(node, "mediatek,gen1-txdeemph");
	of_property_read_u32(node, "mediatek,hwrscs-vers", &ssusb->hwrscs_vers);
	if (ssusb->clk_mgr && ssusb->hwrscs_vers != 1)
		return dev_err_probe(dev, -EINVAL, "unsupported hwrscs version %u\n",
				     ssusb->hwrscs_vers);

	if (of_property_present(node, "mediatek,usb-mbist")) {
		ssusb->usb_mbist = syscon_regmap_lookup_by_phandle(node, "mediatek,usb-mbist");
		if (IS_ERR(ssusb->usb_mbist)) {
			if (ssusb->clk_mgr)
				return dev_err_probe(dev, PTR_ERR(ssusb->usb_mbist),
						     "failed to get usb-mbist regmap\n");
			dev_warn(dev, "failed to get usb-mbist regmap: %ld\n",
				 PTR_ERR(ssusb->usb_mbist));
			ssusb->usb_mbist = NULL;
		}
	}

	ssusb->dr_mode = usb_get_dr_mode(dev);
	if (ssusb->dr_mode == USB_DR_MODE_UNKNOWN)
		ssusb->dr_mode = USB_DR_MODE_OTG;
	/* Apply the configured gadget-only mode before fetching host resources. */
	if (IS_ENABLED(CONFIG_USB_MTU3_GADGET))
		ssusb->dr_mode = USB_DR_MODE_PERIPHERAL;

	of_property_read_u32(node, "mediatek,u3p-dis-msk", &ssusb->u3p_dis_msk);

	if (ssusb->dr_mode == USB_DR_MODE_PERIPHERAL)
		goto out;

	/* if host role is supported */
	ret = ssusb_wakeup_of_property_parse(ssusb, node);
	if (ret) {
		dev_err(dev, "failed to parse uwk property\n");
		return ret;
	}

	/* optional property, ignore the error if it does not exist */
	of_property_read_u32(node, "mediatek,u2p-dis-msk",
			     &ssusb->u2p_dis_msk);

	mutex_init(&otg_sx->vbus_lock);
	/* Rothko's Type-C controller drives VBUS through extcon. */
	otg_sx->vbus = devm_regulator_get_optional(dev, "vbus");
	if (IS_ERR(otg_sx->vbus)) {
		if (PTR_ERR(otg_sx->vbus) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(otg_sx->vbus),
					     "failed to get vbus\n");
		otg_sx->vbus = NULL;
	}

	if (ssusb->dr_mode == USB_DR_MODE_HOST)
		goto out;

	/* if dual-role mode is supported */
	otg_sx->manual_drd_enabled =
		of_property_read_bool(node, "enable-manual-drd");
	otg_sx->role_sw_used = of_property_read_bool(node, "usb-role-switch");

	/* can't disable port0 when use dual-role mode */
	ssusb->u2p_dis_msk &= ~0x1;

	if (otg_sx->role_sw_used || otg_sx->manual_drd_enabled)
		goto out;

	if (of_property_present(node, "extcon")) {
		otg_sx->edev = extcon_get_edev_by_phandle(ssusb->dev, 0);
		if (IS_ERR(otg_sx->edev)) {
			return dev_err_probe(dev, PTR_ERR(otg_sx->edev),
					     "couldn't get extcon device\n");
		}
	}

out:
	dev_info(dev, "dr_mode: %d, drd: %s\n", ssusb->dr_mode,
		 otg_sx->manual_drd_enabled ? "manual" : "auto");
	dev_info(dev, "u2p_dis_msk: %x, u3p_dis_msk: %x\n",
		 ssusb->u2p_dis_msk, ssusb->u3p_dis_msk);

	return 0;
}

static int mtu3_probe(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct device *dev = &pdev->dev;
	struct ssusb_mtk *ssusb;
	int ret = -ENOMEM;

	/* all elements are set to ZERO as default value */
	ssusb = devm_kzalloc(dev, sizeof(*ssusb), GFP_KERNEL);
	if (!ssusb)
		return -ENOMEM;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret) {
		dev_err(dev, "No suitable DMA config available\n");
		return -ENOTSUPP;
	}

	platform_set_drvdata(pdev, ssusb);
	ssusb->dev = dev;

	ret = get_ssusb_rscs(pdev, ssusb);
	if (ret)
		return ret;

	ssusb_debugfs_create_root(ssusb);

	/* enable power domain */
	pm_runtime_set_active(dev);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_set_autosuspend_delay(dev, 4000);
	pm_runtime_enable(dev);
	ret = pm_runtime_resume_and_get(dev);
	if (ret) {
		pm_runtime_disable(dev);
		ssusb_debugfs_remove_root(ssusb);
		return dev_err_probe(dev, ret, "failed to power USB domain\n");
	}

	device_init_wakeup(dev, true);

	ret = ssusb_rscs_init(ssusb);
	if (ret)
		goto comm_init_err;

	if (ssusb->wakeup_irq > 0) {
		ret = dev_pm_set_dedicated_wake_irq_reverse(dev, ssusb->wakeup_irq);
		if (ret) {
			dev_err(dev, "failed to set wakeup irq %d\n", ssusb->wakeup_irq);
			goto comm_exit;
		}
		dev_info(dev, "wakeup irq %d\n", ssusb->wakeup_irq);
	}

	ret = device_reset_optional(dev);
	if (ret) {
		dev_err_probe(dev, ret, "failed to reset controller\n");
		goto comm_exit;
	}

	ssusb_ip_sw_reset(ssusb);
	ssusb_u3_drd_check(ssusb);
	ret = ssusb_set_power_state(ssusb, MTU3_STATE_POWER_ON);
	if (ret)
		goto comm_exit;

	if (IS_ENABLED(CONFIG_USB_MTU3_HOST))
		ssusb->dr_mode = USB_DR_MODE_HOST;
	else if (IS_ENABLED(CONFIG_USB_MTU3_GADGET))
		ssusb->dr_mode = USB_DR_MODE_PERIPHERAL;

	/* default as host */
	ssusb->is_host = !(ssusb->dr_mode == USB_DR_MODE_PERIPHERAL);

	switch (ssusb->dr_mode) {
	case USB_DR_MODE_PERIPHERAL:
		ret = ssusb_gadget_init(ssusb);
		if (ret) {
			dev_err(dev, "failed to initialize gadget\n");
			goto comm_exit;
		}
		break;
	case USB_DR_MODE_HOST:
		ret = ssusb_host_init(ssusb, node);
		if (ret) {
			dev_err(dev, "failed to initialize host\n");
			goto comm_exit;
		}
		break;
	case USB_DR_MODE_OTG:
		ret = ssusb_gadget_init(ssusb);
		if (ret) {
			dev_err(dev, "failed to initialize gadget\n");
			goto comm_exit;
		}

		ret = ssusb_host_init(ssusb, node);
		if (ret) {
			dev_err(dev, "failed to initialize host\n");
			goto gadget_exit;
		}

		ret = ssusb_otg_switch_init(ssusb);
		if (ret) {
			dev_err(dev, "failed to initialize switch\n");
			goto host_exit;
		}
		break;
	default:
		dev_err(dev, "unsupported mode: %d\n", ssusb->dr_mode);
		ret = -EINVAL;
		goto comm_exit;
	}

	device_enable_async_suspend(dev);
	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);
	pm_runtime_forbid(dev);

	return 0;

host_exit:
	ssusb_host_exit(ssusb);
gadget_exit:
	ssusb_gadget_exit(ssusb);
comm_exit:
	ssusb_rscs_exit(ssusb);
comm_init_err:
	pm_runtime_put_noidle(dev);
	pm_runtime_disable(dev);
	ssusb_debugfs_remove_root(ssusb);

	return ret;
}

static void mtu3_remove(struct platform_device *pdev)
{
	struct ssusb_mtk *ssusb = platform_get_drvdata(pdev);

	pm_runtime_get_sync(&pdev->dev);

	switch (ssusb->dr_mode) {
	case USB_DR_MODE_PERIPHERAL:
		ssusb_gadget_exit(ssusb);
		break;
	case USB_DR_MODE_HOST:
		ssusb_host_exit(ssusb);
		break;
	case USB_DR_MODE_OTG:
		ssusb_otg_switch_exit(ssusb);
		ssusb_gadget_exit(ssusb);
		ssusb_host_exit(ssusb);
		break;
	case USB_DR_MODE_UNKNOWN:
		/*
		 * This cannot happen because with dr_mode ==
		 * USB_DR_MODE_UNKNOWN, .probe() doesn't succeed and so
		 * .remove() wouldn't be called at all. However (little
		 * surprising) the compiler isn't smart enough to see that, so
		 * we explicitly have this case item to not make the compiler
		 * wail about an unhandled enumeration value.
		 */
		break;
	}

	ssusb_rscs_exit(ssusb);
	ssusb_debugfs_remove_root(ssusb);
	pm_runtime_disable(&pdev->dev);
	pm_runtime_put_noidle(&pdev->dev);
	pm_runtime_set_suspended(&pdev->dev);
}

static int resume_ip_and_ports(struct ssusb_mtk *ssusb, pm_message_t msg)
{
	switch (ssusb->dr_mode) {
	case USB_DR_MODE_PERIPHERAL:
		ssusb_gadget_resume(ssusb, msg);
		break;
	case USB_DR_MODE_HOST:
		ssusb_host_resume(ssusb, false);
		break;
	case USB_DR_MODE_OTG:
		ssusb_host_resume(ssusb, !ssusb->is_host);
		if (!ssusb->is_host)
			ssusb_gadget_resume(ssusb, msg);

		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int mtu3_suspend_common(struct device *dev, pm_message_t msg)
{
	struct ssusb_mtk *ssusb = dev_get_drvdata(dev);
	int ret = 0;

	/* Vendor clk-mgr manages peripheral/idle clocks and SPM votes directly. */
	if (READ_ONCE(ssusb->otg_switch.host_cleanup_pending))
		return -EBUSY;
	if (ssusb->clk_mgr && !ssusb->is_host)
		return 0;

	dev_dbg(dev, "%s\n", __func__);
	WRITE_ONCE(ssusb->is_suspended, true);

	/* Align with stock mtu3.ko: release SPM vote before host/gadget suspend. */
	ret = ssusb_set_power_state(ssusb, MTU3_STATE_SUSPEND);
	if (ret)
		goto err;

	switch (ssusb->dr_mode) {
	case USB_DR_MODE_PERIPHERAL:
		ret = ssusb_gadget_suspend(ssusb, msg);
		if (ret)
			goto pwr_err;

		break;
	case USB_DR_MODE_HOST:
		ssusb_host_suspend(ssusb);
		break;
	case USB_DR_MODE_OTG:
		if (!ssusb->is_host) {
			ret = ssusb_gadget_suspend(ssusb, msg);
			if (ret)
				goto pwr_err;
		}
		ssusb_host_suspend(ssusb);
		break;
	default:
		ret = -EINVAL;
		goto pwr_err;
	}

	ret = wait_for_ip_sleep(ssusb);
	if (ret)
		goto sleep_err;
	ret = ssusb_wait_power_state(ssusb);
	if (ret)
		goto sleep_err;

	ssusb_phy_power_off(ssusb);
	ssusb_clks_disable(ssusb);
	ssusb_wakeup_set(ssusb, true);
	return 0;

sleep_err:
	resume_ip_and_ports(ssusb, msg);
pwr_err:
	ssusb_set_power_state(ssusb, MTU3_STATE_RESUME);
err:
	WRITE_ONCE(ssusb->is_suspended, false);
	return ret;
}

static int mtu3_resume_common(struct device *dev, pm_message_t msg)
{
	struct ssusb_mtk *ssusb = dev_get_drvdata(dev);
	int ret;

	if (ssusb->clk_mgr && !ssusb->is_host)
		return 0;

	dev_dbg(dev, "%s\n", __func__);

	ssusb_wakeup_set(ssusb, false);
	ret = ssusb_clks_enable(ssusb);
	if (ret)
		goto clks_err;

	ret = ssusb_phy_power_on(ssusb);
	if (ret)
		goto phy_err;

	ret = resume_ip_and_ports(ssusb, msg);

	/* Align with stock mtu3.ko: restore SPM vote after resume_ip_and_ports(). */
	ssusb_set_power_state(ssusb, MTU3_STATE_RESUME);
	WRITE_ONCE(ssusb->is_suspended, false);
	return ret;

phy_err:
	ssusb_clks_disable(ssusb);
clks_err:
	WRITE_ONCE(ssusb->is_suspended, false);
	return ret;
}

static int __maybe_unused mtu3_suspend(struct device *dev)
{
	return mtu3_suspend_common(dev, PMSG_SUSPEND);
}

static int __maybe_unused mtu3_resume(struct device *dev)
{
	return mtu3_resume_common(dev, PMSG_SUSPEND);
}

static int __maybe_unused mtu3_runtime_suspend(struct device *dev)
{
	if (!device_may_wakeup(dev))
		return 0;

	return mtu3_suspend_common(dev, PMSG_AUTO_SUSPEND);
}

static int __maybe_unused mtu3_runtime_resume(struct device *dev)
{
	if (!device_may_wakeup(dev))
		return 0;

	return mtu3_resume_common(dev, PMSG_AUTO_SUSPEND);
}

static const struct dev_pm_ops mtu3_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(mtu3_suspend, mtu3_resume)
	SET_RUNTIME_PM_OPS(mtu3_runtime_suspend,
			   mtu3_runtime_resume, NULL)
};

#define DEV_PM_OPS (IS_ENABLED(CONFIG_PM) ? &mtu3_pm_ops : NULL)

static const struct of_device_id mtu3_of_match[] = {
	{.compatible = "mediatek,mt8173-mtu3",},
	{.compatible = "mediatek,mtu3",},
	{},
};
MODULE_DEVICE_TABLE(of, mtu3_of_match);

static struct platform_driver mtu3_driver = {
	.probe = mtu3_probe,
	.remove = mtu3_remove,
	.driver = {
		.name = MTU3_DRIVER_NAME,
		.pm = DEV_PM_OPS,
		.of_match_table = mtu3_of_match,
	},
};
module_platform_driver(mtu3_driver);

MODULE_AUTHOR("Chunfeng Yun <chunfeng.yun@mediatek.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("MediaTek USB3 DRD Controller Driver");
