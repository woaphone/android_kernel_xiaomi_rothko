// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Hand-ported VIS Pixelworks/Novatek display coprocessor core by woaphone.
 */
/*
 * Novatek NT72335 VIS display driver for Redmi K70 Ultra (rothko, MT6989).
 * Implements /dev/vis_display_spidev ioctl ABI, Netlink channel 30,
 * firmware/PQ loading, power/UseCase state machine, and MTK DRM hooks.
 */
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/mt6685-335clk.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "vis_display_internal.h"
#include <linux/rothko_hwid.h>

/* Compile-time verification of stock ABI sizes and ioctl command encodings. */
static_assert(sizeof(struct vis_code_info) == 68);
static_assert(sizeof(struct vis_usecase_cmd) == 160);
static_assert(sizeof(struct vis_panel_metadata_335) == 112);
static_assert(sizeof(struct vis_pq_setting) == 8);
static_assert(sizeof(struct vis_frc_status) == 8);
static_assert(sizeof(struct vis_reg_rw) == 8);
static_assert(sizeof(struct vis_watchdog_cmd) == 20);
static_assert(sizeof(struct vis_light_plus_ioc) == 12);
static_assert(sizeof(struct vis_drm_color_mode_ioc) == 56);
static_assert(sizeof(struct vis_base_test_ioc) == 32);

static_assert(NVT_IOC_WR_USECASE             == 0x40a06e01U);
static_assert(NVT_IOC_WR_PQ                  == 0x40086e02U);
static_assert(NVT_IOC_WR_PCC                 == 0x40986e04U);
static_assert(NVT_IOC_WR_POWER               == 0x40046e06U);
static_assert(NVT_IOC_WR_RESET               == 0x40046e07U);
static_assert(NVT_IOC_WR_FRC_STATUS          == 0x40086e08U);
static_assert(NVT_IOC_RD_ABNORMAL_STATUS     == 0x40046e0dU);
static_assert(NVT_IOC_RD_READY_STATUS        == 0x40046e0fU);
static_assert(NVT_IOC_WR_DSI_CLOCK_SWITCH    == 0x40046e11U);
static_assert(NVT_IOC_WR_ESD                 == 0x40046e12U);
static_assert(NVT_IOC_WR_TIMESTAMP           == 0x40046e13U);
static_assert(NVT_IOC_RD_REGISTER            == 0x40086e14U);
static_assert(NVT_IOC_WR_DEBUG               == 0x40046e64U);
static_assert(NVT_IOC_WR_TEST                == 0x40046e65U);
static_assert(NVT_IOC_WR_SPI_SPEED           == 0x40046e66U);
static_assert(NVT_IOC_WR_BASETEST            == 0x40206e68U);
static_assert(NVT_IOC_WR_VERIFY              == 0x40046e69U);
static_assert(NVT_IOC_WR_S_TIME              == 0x40106e6bU);
static_assert(NVT_IOC_WR_WATCHDOG            == 0x40146e71U);
static_assert(NVT_IOC_WR_FACTORY             == 0x40406e72U);
static_assert(NVT_IOC_WR_DSI                 == 0x40046e75U);
static_assert(NVT_IOC_RD_ABNORMAL_GPIO       == 0x40046e76U);
static_assert(NVT_IOC_WR_SDR2HDR_CURVE_335   == 0x41b06e77U);
static_assert(NVT_IOC_WR_PANEL_METADATA_335  == 0x40706e7aU);
static_assert(NVT_IOC_RD_USECASE_INFO_DRIVER == 0x40a06e7bU);
static_assert(NVT_IOC_WR_STEP_TEST           == 0x40086e7cU);
static_assert(NVT_IOC_WR_HDR10HLG_METADATA   == 0x40246e7eU);
static_assert(NVT_IOC_WR_HDR_LIGHT_PLUS_TEST == 0x400c6e7fU);
static_assert(NVT_IOC_WR_AES_TEST            == 0x40406e80U);
static_assert(NVT_IOC_RD_PANEL_LCM_ID        == 0x40046e81U);
static_assert(NVT_IOC_RD_USECASE_ID          == 0x40046e82U);
static_assert(NVT_IOC_SET_TRICKING           == 0x40046e83U);
static_assert(NVT_IOC_WR_DRM_COLOR_MODE      == 0x40386e84U);
static_assert(NVT_IOC_WR_LIGHTPLUS_ON_PARAM  == 0x40046e85U);

struct vis_ctx *g_vis;
int vis_debug_level = 3;
module_param_named(debug_level, vis_debug_level, int, 0644);

unsigned int (*g_vis_get_lcm_id_cb)(void);
int (*g_vis_osc_tricking_cb)(unsigned int setting);
int (*g_vis_send_mipi_cmd_cb)(const struct mi_ddic_cmd *table,
			      unsigned int count, unsigned int format);
bool (*g_vis_trig_off_cb)(bool en);
void (*g_vis_set_idlemgr_cb)(bool en);
int (*g_vis_set_drm_mode_cb)(const char *name, int val);
int (*g_vis_get_tricking_status_cb)(void);
void *g_vis_esd_ctx;

bool is_mi_dev_support_nova(void)
{
	const char *product = product_name_get();

	return product && !get_hw_country_version() && !strcmp(product, "rothko");
}
EXPORT_SYMBOL_GPL(is_mi_dev_support_nova);

void nvt_get_lcm_id_notify(unsigned int (*get_id)(void))
{
	WRITE_ONCE(g_vis_get_lcm_id_cb, get_id);
}
EXPORT_SYMBOL_GPL(nvt_get_lcm_id_notify);

void vis_display_ops_osc_tricking_notify(int (*osc_tricking)(unsigned int setting))
{
	WRITE_ONCE(g_vis_osc_tricking_cb, osc_tricking);
}
EXPORT_SYMBOL_GPL(vis_display_ops_osc_tricking_notify);

void vis_display_ops_send_mipi_cmd_notify(int (*send_mipi_cmd)(const struct mi_ddic_cmd *table,
							       unsigned int count,
							       unsigned int format))
{
	WRITE_ONCE(g_vis_send_mipi_cmd_cb, send_mipi_cmd);
}
EXPORT_SYMBOL_GPL(vis_display_ops_send_mipi_cmd_notify);

void vis_display_ops_trig_off_notify(bool (*trig_off)(bool en))
{
	WRITE_ONCE(g_vis_trig_off_cb, trig_off);
}
EXPORT_SYMBOL_GPL(vis_display_ops_trig_off_notify);

void vis_display_ops_set_idlemgr_notify(void (*set_idlemgr)(bool en))
{
	WRITE_ONCE(g_vis_set_idlemgr_cb, set_idlemgr);
}
EXPORT_SYMBOL_GPL(vis_display_ops_set_idlemgr_notify);

void vis_display_ops_set_mtk_drm_mode_notify(int (*set_drm_mode)(const char *name, int val))
{
	WRITE_ONCE(g_vis_set_drm_mode_cb, set_drm_mode);
}
EXPORT_SYMBOL_GPL(vis_display_ops_set_mtk_drm_mode_notify);

void vis_display_ops_get_tricking_status_notify(int (*get_tricking_status)(void))
{
	WRITE_ONCE(g_vis_get_tricking_status_cb, get_tricking_status);
}
EXPORT_SYMBOL_GPL(vis_display_ops_get_tricking_status_notify);

void vis_mi_esd_ctx_notify(void *esd_ctx)
{
	WRITE_ONCE(g_vis_esd_ctx, esd_ctx);
}
EXPORT_SYMBOL_GPL(vis_mi_esd_ctx_notify);

/* Legacy direct SPI helpers kept exported for existing callers. */
int n12_vis_read_register(u32 address, u32 *value)
{
	if (!g_vis || !value)
		return -ENODEV;
	return vis_reg_read(g_vis, address, value) ? 0 : -EIO;
}
EXPORT_SYMBOL_GPL(n12_vis_read_register);

int n12_vis_write_register(u32 address, u32 value)
{
	if (!g_vis)
		return -ENODEV;
	return vis_reg_write(g_vis, address, value) ? 0 : -EIO;
}
EXPORT_SYMBOL_GPL(n12_vis_write_register);

int n12_vis_write_memory(u32 address, const void *data, size_t length)
{
	if (!g_vis)
		return -ENODEV;
	if (!data || !length || length > U32_MAX)
		return -EINVAL;
	return vis_reg_write_len(g_vis, address, data, (u32)length) == VIS_OK ? 0 : -EIO;
}
EXPORT_SYMBOL_GPL(n12_vis_write_memory);

/* ==================== IOCTL Helpers ==================== */

static long vis_ioctl_pq_setting(struct vis_ctx *ctx, void __user *arg)
{
	struct vis_pq_setting st = { 0 };
	long ret;

	if (copy_from_user(&st, arg, sizeof(st)))
		return VIS_ERR_COPY;

	switch (st.enType) {
	case 0:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x50, st.u16Value);
		if (!ret)
			ctx->active_usecase.enSharpness = st.u16Value;
		return ret;
	case 1:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x20, st.u16Value);
		if (!ret)
			ctx->active_usecase.enCCE = st.u16Value;
		return ret;
	case 2:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x30, st.u16Value);
		if (!ret)
			ctx->active_usecase.enColorMode = st.u16Value;
		return ret;
	case 3:  return vis_send_device_cmd(ctx, 0x0b, 0x31, st.u16Value);
	case 4:  return vis_send_device_cmd(ctx, 0x0b, 0x32, st.u16Value);
	case 5:  return vis_send_device_cmd(ctx, 0x0b, 0x33, st.u16Value);
	case 6:  return vis_send_device_cmd(ctx, 0x0b, 0x34, st.u16Value);
	case 7:  return vis_send_device_cmd(ctx, 0x0b, 0x35, st.u16Value);
	case 8:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x37, st.u16Value);
		if (!ret)
			ctx->active_usecase.enSDR2HDR = st.u16Value;
		return ret;
	case 9:  return vis_send_device_cmd(ctx, 0x0b, 0x50, st.u16Value);
	case 10: return vis_send_device_cmd(ctx, 0x0b, 0x51, st.u16Value);
	case 11:
	case 21: return vis_send_device_cmd(ctx, 0x0b, 0x52, st.u16Value);
	case 12: return vis_send_device_cmd(ctx, 0x0b, 0x53, st.u16Value);
	case 13: return vis_send_device_cmd(ctx, 0x0b, 0x54, st.u16Value);
	case 14: return vis_send_device_cmd(ctx, 0x0b, 0x55, st.u16Value);
	case 15:
		ret = vis_send_device_cmd(ctx, 0x01, 0x00, st.u16Value);
		if (!ret) {
			ctx->active_usecase.enMEMC = st.u16Value;
			ctx->active_usecase.bUseMEMCAlt = 0;
		}
		return ret;
	case 16:
		ret = vis_send_device_cmd(ctx, 0x01, 0x03, st.u16Value);
		if (!ret) {
			ctx->active_usecase.enMEMCAlt = st.u16Value;
			ctx->active_usecase.bUseMEMCAlt = 1;
		}
		return ret;
	case 17: return vis_send_device_cmd(ctx, 0x01, 0xf0, st.u16Value);
	case 18:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x60, st.u16Value);
		if (!ret)
			ctx->active_usecase.enPCC = st.u16Value;
		return ret;
	case 19:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x40, st.u16Value);
		if (!ret)
			ctx->active_usecase.enLUT3D = st.u16Value;
		return ret;
	case 20: return vis_send_device_cmd(ctx, 0x0b, 0x3b, st.u16Value);
	case 22:
		ret = vis_send_device_cmd(ctx, 0x0b, 0x53, st.u16Value);
		if (!ret)
			ctx->active_usecase.enLDSRMode = st.u16Value;
		return ret;
	case 23:
		if (st.u16Value == 0) {
			ctx->lp.hdr_light_mode = 0;
			ctx->lp.sdr_max_nits = 0;
			ctx->lp.hdr_max_nits = 0;
			ctx->lp.sdr2hdr_threshold = 0;
			ctx->lp.hdr_hdr_threshold = 0;
			ctx->lp.change = 1;
			vis_send_light_plus_cmd(ctx);
			ctx->lp.sdr2hdr_rate = 0;
			ctx->lp.sdr2hdr_threshold_rate = 0;
		} else {
			u16 v = st.u16Value;

			ctx->lp.sdr2hdr_rate = ((v >> 12) & 0xf) * 10 + ((v >> 8) & 0xf);
			ctx->lp.sdr2hdr_threshold_rate = ((v >> 4) & 0xf) * 10 + (v & 0xf);
		}
		return VIS_OK;
	case 24: return vis_send_device_cmd(ctx, 0x0b, 0x36, st.u16Value);
	case 25: return vis_send_device_cmd(ctx, 0x0b, 0x38, st.u16Value);
	default:
		return VIS_ERR_INVAL;
	}
}

static void vis_ioctl_set_power(struct vis_ctx *ctx, unsigned long arg)
{
	switch (arg) {
	case 0:    vis_ops_power_control(ctx, VIS_PWR_CMD_FORCE_POWER_OFF); break;
	case 1:    vis_ops_power_control(ctx, VIS_PWR_CMD_POWER_ON); break;
	case 2:    vis_ops_power_control(ctx, VIS_PWR_CMD_FORCE_SEMI_POWER_OFF); break;
	case 3:    vis_ops_power_control(ctx, VIS_PWR_CMD_SEMI_POWER_ON); break;
	case 4:    vis_ops_power_control(ctx, VIS_PWR_CMD_STATE_5_1_OR_2_6); break;
	case 5:    vis_ops_power_control(ctx, VIS_PWR_CMD_STATE_6_TO_2); break;
	case 0x50: vis_ops_power_control(ctx, VIS_PWR_CMD_RESET_INTO_SEMI_POWER); break;
	default:
		if (arg & BIT(16))
			vis_gpio_set_pin(ctx, (arg >> 8) & 0xff, arg & 0xff);
		break;
	}
}

static long vis_ioctl_get_frc_status(struct vis_ctx *ctx, void __user *arg)
{
	struct vis_frc_status st = { 0 };
	u32 pwr = READ_ONCE(ctx->power_status);
	u32 boot_stat = 0;

	if (pwr == VIS_PWR_SEMI_POWER || pwr == VIS_PWR_STANDBY) {
		st.enstat = 5;
	} else if (pwr == VIS_PWR_POWER_ON) {
		vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &boot_stat);
		if (boot_stat == VIS_MAGIC_ROM_READY)
			st.enstat = 0;
		else if (boot_stat == VIS_MAGIC_FASTBOOT)
			st.enstat = 1;
		else if (boot_stat == VIS_MAGIC_MAINCODE)
			st.enstat = 2;
		else
			st.enstat = 6;
	} else {
		st.enstat = 4;
	}
	return (long)(int)copy_to_user(arg, &st, sizeof(st));
}

static long vis_ioctl_get_abnormal(struct vis_ctx *ctx, void __user *arg)
{
	u32 val = 0;

	if (vis_api_read(ctx, 0x8fa2ffffU, &val))
		return VIS_ERR_TIMEOUT;
	if (copy_to_user(arg, &val, sizeof(val)))
		return VIS_ERR_COPY;
	return VIS_OK;
}

static long vis_ioctl_get_esd(struct vis_ctx *ctx, void __user *arg)
{
	u32 val = 0;

	if (!vis_reg_read(ctx, VIS_REG_PANEL_ESD, &val))
		return VIS_ERR_GENERAL;
	val >>= 24;
	if (copy_to_user(arg, &val, sizeof(val)))
		return VIS_ERR_COPY;
	return VIS_OK;
}

static long vis_ioctl_timestamp(struct vis_ctx *ctx, void __user *arg)
{
	u32 rom_stat = 0;

	if (copy_from_user(&ctx->current_timestamp, arg, sizeof(ctx->current_timestamp)))
		return VIS_ERR_COPY;
	if (!vis_gpio_get_ready(ctx))
		return VIS_OK;
	if (!vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat))
		return VIS_ERR_NOT_READY;
	if (rom_stat == VIS_MAGIC_MAINCODE || rom_stat == VIS_MAGIC_FASTBOOT) {
		if (vis_api_write(ctx, 0x0f280000U | (u16)(ctx->current_timestamp >> 16)))
			return VIS_ERR_GENERAL;
		if (vis_api_write(ctx, 0x0f290000U | (u16)(ctx->current_timestamp & 0xffff)))
			return VIS_ERR_GENERAL;
	}
	return VIS_OK;
}

static long vis_ioctl_read_reg(struct vis_ctx *ctx, void __user *arg)
{
	struct vis_reg_rw reg = { 0 };

	if (copy_from_user(&reg, arg, sizeof(reg)))
		return VIS_ERR_COPY;
	if (!vis_reg_read(ctx, reg.addr, &reg.value))
		return VIS_ERR_NOT_READY;
	if (copy_to_user(arg, &reg, sizeof(reg)))
		return VIS_ERR_COPY;
	return VIS_OK;
}

static long vis_ioctl_set_debug(struct vis_ctx *ctx, unsigned long arg)
{
	if (arg & 0x04)
		vis_debug_level = (int)((arg >> 8) & 0x0f);
	if (!(arg & 0x08))
		return VIS_OK;
	if (arg & 0x400) {
		if (ctx->power_status >= VIS_PWR_POWER_ON &&
		    vis_api_write(ctx, 0x0f210001U))
			return VIS_ERR_GENERAL;
		return VIS_OK;
	}
	switch ((u32)arg) {
	case 0x08:
		if (ctx->power_status >= VIS_PWR_POWER_ON &&
		    vis_api_write(ctx, 0x0f210000U))
			return VIS_ERR_GENERAL;
		break;
	case 0x38: ctx->enable_cross_cursor = true; break;
	case 0x48: ctx->enable_cross_cursor = false; break;
	case 0x58: ctx->enable_debug_number = true; break;
	case 0x68: ctx->enable_debug_number = false; break;
	case 0x78:
		ctx->enable_cross_cursor = true;
		ctx->enable_debug_number = true;
		break;
	case 0x88:
		ctx->enable_cross_cursor = false;
		ctx->enable_debug_number = false;
		break;
	default:
		break;
	}
	return VIS_OK;
}

static long vis_ioctl_watchdog(struct vis_ctx *ctx, void __user *arg)
{
	struct vis_watchdog_cmd wd = { 0 };
	u32 pwr = READ_ONCE(ctx->power_status);
	bool ok = true;

	if (copy_from_user(&wd, arg, sizeof(wd)))
		return VIS_ERR_COPY;

	wd.bPowerOn = (pwr == VIS_PWR_POWER_ON) ? 1 : 0;
	wd.bSemiPower = (pwr == VIS_PWR_SEMI_POWER || pwr == VIS_PWR_STANDBY) ? 1 : 0;

	if (pwr == VIS_PWR_POWER_ON) {
		if (wd.encmd == 0)
			ok = vis_reg_write(ctx, VIS_REG_HEARTBEAT_TX, wd.send_magic);
		else if (wd.encmd == 1)
			ok = vis_reg_read(ctx, VIS_REG_HEARTBEAT_RX, &wd.recv_magic);
	}

	if (copy_to_user(arg, &wd, sizeof(wd)))
		return VIS_ERR_COPY;
	return ok ? 1 : 0;
}

static long vis_ioctl_base_test(struct vis_ctx *ctx, void __user *arg)
{
	struct vis_base_test_ioc bt = { 0 };
	u8 *tx = NULL, *rx = NULL;
	int err;

	if (copy_from_user(&bt, arg, sizeof(bt)))
		return VIS_ERR_COPY;
	if (bt.wr_len > 0x40000 || bt.rd_len > 0x40000)
		return VIS_ERR_INVAL;

	if (bt.wr_len && bt.wr_buf) {
		tx = kzalloc(bt.wr_len, GFP_KERNEL | GFP_DMA);
		if (!tx)
			return VIS_ERR_NOMEM;
		if (copy_from_user(tx, u64_to_user_ptr(bt.wr_buf), bt.wr_len)) {
			kfree(tx);
			return VIS_ERR_COPY;
		}
	}
	if (bt.rd_len && bt.rd_buf) {
		rx = kzalloc(bt.rd_len, GFP_KERNEL | GFP_DMA);
		if (!rx) {
			kfree(tx);
			return VIS_ERR_NOMEM;
		}
	}

	err = vis_spi_raw_transfer(ctx, tx, bt.wr_len, rx, bt.rd_len);
	if (!err && rx && bt.rd_len) {
		if (copy_to_user(u64_to_user_ptr(bt.rd_buf), rx, bt.rd_len))
			err = -EFAULT;
	}
	kfree(rx);
	kfree(tx);
	return err ? VIS_ERR_GENERAL : VIS_OK;
}

static bool vis_ioctl_always_allowed(unsigned int cmd)
{
	switch (cmd) {
	case NVT_IOC_WR_POWER:
	case NVT_IOC_RD_READY_STATUS:
	case NVT_IOC_WR_TIMESTAMP:
	case NVT_IOC_WR_DEBUG:
	case NVT_IOC_WR_TEST:
	case NVT_IOC_WR_SPI_SPEED:
	case NVT_IOC_WR_DSI:
	case NVT_IOC_RD_PANEL_LCM_ID:
	case NVT_IOC_WR_FRC_STATUS:
	case NVT_IOC_WR_STEP_TEST:
	case NVT_IOC_WR_WATCHDOG:
	case NVT_IOC_WR_DRM_COLOR_MODE:
	case NVT_IOC_WR_AES_TEST:
	case NVT_IOC_WR_PANEL_METADATA_335:
	case NVT_IOC_WR_PCC:
	case NVT_IOC_RD_USECASE_INFO_DRIVER:
	case NVT_IOC_WR_SDR2HDR_CURVE_335:
		return true;
	default:
		return false;
	}
}

static bool vis_ioctl_power_allowed(u32 pwr, unsigned int cmd)
{
	if (vis_ioctl_always_allowed(cmd))
		return true;

	switch (pwr) {
	case VIS_PWR_NO_POWER:
	case VIS_PWR_TO_NO_POWER:
		return false;
	case VIS_PWR_SEMI_POWER:
		return cmd == NVT_IOC_WR_USECASE;
	case VIS_PWR_POWER_ON:
		return true;
	case VIS_PWR_TO_SEMI_POWER:
		return cmd == NVT_IOC_RD_REGISTER || cmd == NVT_IOC_WR_USECASE;
	case VIS_PWR_STANDBY:
		return cmd == NVT_IOC_WR_FACTORY || cmd == NVT_IOC_WR_USECASE;
	case VIS_PWR_SEMI_POWER_ON:
		return cmd == NVT_IOC_RD_REGISTER || cmd == NVT_IOC_WR_BASETEST ||
		       cmd == NVT_IOC_WR_FACTORY || cmd == NVT_IOC_WR_USECASE;
	case VIS_PWR_PRELOAD_BOOTCODE:
		return cmd == NVT_IOC_WR_BASETEST || cmd == NVT_IOC_WR_FACTORY ||
		       cmd == NVT_IOC_WR_USECASE;
	default:
		return false;
	}
}

static long vis_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct vis_ctx *ctx = g_vis;
	struct vis_usecase_cmd uc = { 0 };
	u32 fac[16] = { 0 };
	void __user *uarg = (void __user *)arg;
	u32 pwr;
	long ret = VIS_OK;

	if (_IOC_TYPE(cmd) != VIS_IOC_MAGIC)
		return -ENOTTY;
	if (!ctx)
		return VIS_ERR_GENERAL;

	/* Lockless fast-path commands (stock exact behavior) */
	if (cmd == NVT_IOC_RD_USECASE_ID) {
		u32 scen = READ_ONCE(ctx->active_usecase.enScenario);

		if (copy_to_user(uarg, &scen, sizeof(scen)))
			return VIS_ERR_COPY;
		return VIS_OK;
	}
	if (cmd == NVT_IOC_SET_TRICKING) {
		u32 tid = 0;

		if (!copy_from_user(&tid, uarg, sizeof(tid)))
			dev_dbg(&ctx->spi->dev, "VIS SET_TRICKING id=%u\n", tid);
		return VIS_OK;
	}

	if (cmd == NVT_IOC_WR_USECASE) {
		if (copy_from_user(&uc, uarg, sizeof(uc)))
			return VIS_ERR_COPY;
	}

	if (cmd == NVT_IOC_WR_FACTORY) {
		if (copy_from_user(fac, uarg, sizeof(fac)))
			return VIS_ERR_COPY;
		if (fac[0] == 7) {
			mutex_lock(&ctx->ioctl_lock);
			ctx->factory_test_mode = (u8)fac[0];
			ret = vis_factory_set_factory_mode(ctx, fac);
			mutex_unlock(&ctx->ioctl_lock);
			if (copy_to_user(uarg, fac, sizeof(fac)))
				return VIS_ERR_COPY;
			return ret;
		}
	}

	pwr = READ_ONCE(ctx->power_status);
	if (!vis_ioctl_power_allowed(pwr, cmd)) {
		if ((pwr == VIS_PWR_NO_POWER || pwr == VIS_PWR_TO_NO_POWER) &&
		    cmd == NVT_IOC_WR_USECASE &&
		    uc.enScenario == VIS_SCENARIO_AB &&
		    ctx->pre_scenario != VIS_SCENARIO_AB) {
			ctx->pre_scenario = VIS_SCENARIO_AB;
			return VIS_OK;
		}
		return VIS_ERR_GENERAL;
	}

	if (ctx->support_keep_factory_env && ctx->keep_factory_env &&
	    cmd != NVT_IOC_WR_STEP_TEST && cmd != NVT_IOC_WR_BASETEST)
		return VIS_OK;

	mutex_lock(&ctx->ioctl_lock);
	if (cmd != NVT_IOC_WR_USECASE &&
	    READ_ONCE(ctx->power_status) == VIS_PWR_TO_SEMI_POWER) {
		mutex_unlock(&ctx->ioctl_lock);
		return VIS_OK;
	}

	switch (cmd) {
	case NVT_IOC_WR_USECASE:
		if ((uc.enScenario | ctx->pre_scenario) == 0) {
			ret = VIS_OK;
			break;
		}
		mutex_lock(&ctx->usecase_lock);
		ctx->in_usecase = true;
		vis_ops_wait_semi_power_lock(ctx);
		if (ctx->support_keep_factory_env && ctx->keep_factory_env) {
			ctx->in_usecase = false;
			mutex_unlock(&ctx->usecase_lock);
			ret = VIS_OK;
			break;
		}
		if (!vis_ops_update_power_before_usecase(ctx, uc.enScenario)) {
			ctx->in_usecase = false;
			mutex_unlock(&ctx->usecase_lock);
			ret = VIS_ERR_POWER_REJECT;
			break;
		}
		vis_ops_before_usecase(ctx, uc.enScenario);
		ret = vis_set_usecase335(ctx, &uc);
		if (ret == VIS_OK)
			vis_ops_after_usecase_success(ctx, uc.enScenario);
		else
			vis_ops_after_usecase_fail(ctx, uc.enScenario);
		ctx->in_usecase = false;
		mutex_unlock(&ctx->usecase_lock);

		if (ctx->enable_usecase_fail_reset && ret &&
		    ctx->pre_scenario == VIS_SCENARIO_AB &&
		    uc.enScenario != VIS_SCENARIO_AB)
			vis_ops_power_control(ctx, VIS_PWR_CMD_RESET_INTO_SEMI_POWER);
		if (ctx->support_keep_factory_env && ret)
			ctx->keep_factory_env = true;
		break;

	case NVT_IOC_WR_PQ:
		ret = vis_ioctl_pq_setting(ctx, uarg);
		break;

	case NVT_IOC_WR_PCC:
		ret = vis_pq_set_pcc(ctx, uarg);
		break;

	case NVT_IOC_WR_POWER:
		vis_ioctl_set_power(ctx, arg);
		ret = VIS_OK;
		break;

	case NVT_IOC_WR_RESET:
		ret = vis_ops_power_control(ctx, VIS_PWR_CMD_FRC_RESET);
		break;

	case NVT_IOC_WR_FRC_STATUS:
		ret = vis_ioctl_get_frc_status(ctx, uarg);
		break;

	case NVT_IOC_RD_ABNORMAL_STATUS:
	case NVT_IOC_RD_ABNORMAL_GPIO:
		ret = vis_ioctl_get_abnormal(ctx, uarg);
		break;

	case NVT_IOC_RD_READY_STATUS: {
		u32 rdy = (u32)vis_gpio_get_ready(ctx);

		ret = copy_to_user(uarg, &rdy, sizeof(rdy)) ? VIS_ERR_COPY : VIS_OK;
		break;
	}

	case NVT_IOC_WR_DSI_CLOCK_SWITCH:
		ret = vis_dsi_switch_clock(ctx, (u32)arg);
		break;

	case NVT_IOC_WR_ESD:
		ret = vis_ioctl_get_esd(ctx, uarg);
		break;

	case NVT_IOC_WR_TIMESTAMP:
		ret = vis_ioctl_timestamp(ctx, uarg);
		break;

	case NVT_IOC_RD_REGISTER:
		ret = vis_ioctl_read_reg(ctx, uarg);
		break;

	case NVT_IOC_WR_DEBUG:
		ret = vis_ioctl_set_debug(ctx, arg);
		break;

	case NVT_IOC_WR_TEST:
		if (arg == 0x3eb)
			ret = vis_send_device_cmd(ctx, 0, 0, 0);
		else
			ret = VIS_OK;
		break;

	case NVT_IOC_WR_SPI_SPEED:
		vis_spi_set_clock(ctx, (u32)arg);
		ret = VIS_OK;
		break;

	case NVT_IOC_WR_BASETEST:
		ret = vis_ioctl_base_test(ctx, uarg);
		break;

	case NVT_IOC_WR_FACTORY:
		ctx->factory_test_mode = (u8)fac[0];
		ret = vis_factory_set_factory_mode(ctx, fac);
		if (ctx->support_keep_factory_env &&
		    (ret || (fac[0] == 3 && fac[8] != 0) ||
		     (fac[0] == 9 && fac[6] != 0)))
			ctx->keep_factory_env = true;
		if (copy_to_user(uarg, fac, sizeof(fac)))
			ret = VIS_ERR_COPY;
		break;

	case NVT_IOC_WR_VERIFY:
	case NVT_IOC_WR_S_TIME:
	case NVT_IOC_WR_STEP_TEST:
	case NVT_IOC_WR_AES_TEST:
		ret = VIS_OK;
		break;

	case NVT_IOC_WR_WATCHDOG:
		ret = vis_ioctl_watchdog(ctx, uarg);
		break;

	case NVT_IOC_WR_DSI:
		if (arg <= 2)
			vis_dsi_cmd_send((u32)arg, 0, NULL);
		ret = VIS_OK;
		break;

	case NVT_IOC_WR_SDR2HDR_CURVE_335:
		ret = vis_pq_set_sdr2hdr_curve(ctx, uarg);
		break;

	case NVT_IOC_WR_PANEL_METADATA_335:
		ret = vis_pq_set_panel_metadata(ctx, uarg);
		break;

	case NVT_IOC_RD_USECASE_INFO_DRIVER:
		ret = copy_to_user(uarg, &ctx->driver_usecase,
				   sizeof(ctx->driver_usecase)) ?
		      VIS_ERR_COPY : VIS_OK;
		break;

	case NVT_IOC_WR_HDR10HLG_METADATA:
		ret = vis_pq_set_hdr10hlg(ctx, uarg);
		break;

	case NVT_IOC_WR_HDR_LIGHT_PLUS_TEST:
		ret = vis_ops_set_light_plus(ctx, uarg);
		break;

	case NVT_IOC_RD_PANEL_LCM_ID: {
		u32 id = vis_boot_get_lcm_id();

		ret = copy_to_user(uarg, &id, sizeof(id)) ? VIS_ERR_COPY : VIS_OK;
		break;
	}

	case NVT_IOC_WR_DRM_COLOR_MODE: {
		struct vis_drm_color_mode_ioc m = { 0 };
		int (*drm_cb)(const char *, int);

		if (copy_from_user(&m, uarg, sizeof(m))) {
			ret = VIS_ERR_COPY;
			break;
		}
		m.name[sizeof(m.name) - 1] = '\0';
		drm_cb = READ_ONCE(g_vis_set_drm_mode_cb);
		ret = drm_cb ? drm_cb(m.name, m.value) : VIS_OK;
		break;
	}

	case NVT_IOC_WR_LIGHTPLUS_ON_PARAM: {
		u32 on_param = 0;

		if (copy_from_user(&on_param, uarg, sizeof(on_param))) {
			ret = VIS_ERR_COPY;
			break;
		}
		ctx->lp.on_param = on_param;
		ctx->lp.first_param_flag = 1;
		ctx->lp.last_param_flag = 0;
		ret = VIS_OK;
		break;
	}

	default:
		ret = -ENOTTY;
		break;
	}

	mutex_unlock(&ctx->ioctl_lock);
	return ret;
}

static long vis_compat_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	return vis_ioctl(filp, cmd, (unsigned long)(u32)arg);
}

static ssize_t vis_read(struct file *filp, char __user *buf, size_t count, loff_t *ppos)
{
	return 0;
}

static ssize_t vis_write(struct file *filp, const char __user *buf, size_t count, loff_t *ppos)
{
	return 0;
}

static int vis_open(struct inode *inode, struct file *filp)
{
	struct vis_ctx *ctx = g_vis;

	if (!ctx)
		return -ENXIO;

	mutex_lock(&ctx->dev_list_lock);
	ctx->users++;
	filp->private_data = ctx;
	nonseekable_open(inode, filp);
	mutex_unlock(&ctx->dev_list_lock);
	return 0;
}

static int vis_release(struct inode *inode, struct file *filp)
{
	struct vis_ctx *ctx = g_vis;

	if (!ctx) {
		filp->private_data = NULL;
		return (int)VIS_ERR_INVAL;
	}
	mutex_lock(&ctx->dev_list_lock);
	filp->private_data = NULL;
	if (ctx->users)
		ctx->users--;
	mutex_unlock(&ctx->dev_list_lock);
	return 0;
}

static int vis_fasync(int fd, struct file *filp, int on)
{
	struct vis_ctx *ctx = g_vis;

	if (!ctx)
		return -1;
	return fasync_helper(fd, filp, on, &ctx->async_queue);
}

static const struct file_operations vis_display_fops = {
	.owner          = THIS_MODULE,
	.read           = vis_read,
	.write          = vis_write,
	.unlocked_ioctl = vis_ioctl,
	.compat_ioctl   = vis_compat_ioctl,
	.open           = vis_open,
	.release        = vis_release,
	.fasync         = vis_fasync,
};

/* ==================== SPI Driver Lifecycle ==================== */

static int vis_display_probe(struct spi_device *spi)
{
	struct vis_ctx *ctx;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone is sb\n");
		pr_info("woaphone is tiangou\n");
		pr_info("woaphone is a fvv\n");
		}
	}
	/* Stock loads 335CLK before VIS; builtin probes can reach VIS first. */
	if (!mt6685_335clk_ready())
		return -EPROBE_DEFER;

	ctx = devm_kzalloc(&spi->dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	spin_lock_init(&ctx->spi_lock);
	mutex_init(&ctx->reg_lock);
	mutex_init(&ctx->ioctl_lock);
	mutex_init(&ctx->semi_power_lock);
	mutex_init(&ctx->usecase_lock);
	mutex_init(&ctx->power_lock);
	mutex_init(&ctx->dsi_lock);
	mutex_init(&ctx->dev_list_lock);

	/* Stock default flags and initial state */
	ctx->power_status = VIS_PWR_NO_POWER;
	ctx->ic_stage = VIS_STAGE_ROM;
	ctx->maincode_type = 3;
	ctx->panel_fps = 120;
	ctx->lcm_id = 0xffffffffU;
	ctx->lcm_id_tmp = 0xffffffffU;
	ctx->pq_usecase_type = 1;
	ctx->reload_pq = true;
	ctx->reload_bootcode = true;
	ctx->panel_changed = true;
	ctx->reload_maincode = true;
	ctx->enable_check_ready_pin = true;
	ctx->enable_check_rom_state = true;
	vis_reset_light_plus_param(ctx);

	ret = vis_spi_init_ctx(ctx, spi);
	if (ret)
		return ret;

	ret = vis_gpio_init(ctx);
	if (ret)
		return ret;

	vis_notify_init(ctx);

	/* Stock host probe starts in powered analog-bypass state (SEMI_POWER = 1). */
	ctx->power_status = VIS_PWR_SEMI_POWER;
	spi_set_drvdata(spi, ctx);
	WRITE_ONCE(g_vis, ctx);

	ctx->miscdev.minor = MISC_DYNAMIC_MINOR;
	ctx->miscdev.name = "vis_display_spidev";
	ctx->miscdev.fops = &vis_display_fops;
	ctx->miscdev.mode = 0660;
	ret = misc_register(&ctx->miscdev);
	if (ret) {
		WRITE_ONCE(g_vis, NULL);
		vis_notify_exit(ctx);
		return dev_err_probe(&spi->dev, ret, "VIS misc_register failed\n");
	}
	ctx->misc_registered = true;

	vis_heartbeat_start(ctx);
	dev_info(&spi->dev,
		 "Novatek NT72335 VIS ready (/dev/vis_display_spidev, SPI %u Hz, 1-2-2 Dual)\n",
		 ctx->clock_rate);
	return 0;
}

static void vis_display_remove(struct spi_device *spi)
{
	struct vis_ctx *ctx = spi_get_drvdata(spi);

	if (!ctx)
		return;
	vis_heartbeat_stop(ctx);
	if (ctx->misc_registered) {
		misc_deregister(&ctx->miscdev);
		ctx->misc_registered = false;
	}
	WRITE_ONCE(g_vis, NULL);
	vis_notify_exit(ctx);
}

static const struct of_device_id vis_display_of_match[] = {
	{ .compatible = "novatek,vis-display" },
	{ }
};
MODULE_DEVICE_TABLE(of, vis_display_of_match);

static struct spi_driver vis_display_host_driver = {
	.driver = {
		.name = "vis_display_host",
		.of_match_table = vis_display_of_match,
	},
	.probe = vis_display_probe,
	.remove = vis_display_remove,
};

static int __init vis_display_host_init(void)
{
	if (!is_mi_dev_support_nova())
		return 0;
	return spi_register_driver(&vis_display_host_driver);
}
module_init(vis_display_host_init);

static void __exit vis_display_host_exit(void)
{
	if (is_mi_dev_support_nova())
		spi_unregister_driver(&vis_display_host_driver);
}
module_exit(vis_display_host_exit);

MODULE_DESCRIPTION("Novatek NT72335 VIS display driver for Redmi K70 Ultra (rothko)");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
