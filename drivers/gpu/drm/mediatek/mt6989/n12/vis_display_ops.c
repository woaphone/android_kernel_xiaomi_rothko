// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: VIS display power/usecase state machine written by woaphone.
 */
/*
 * Novatek NT72335 VIS display power state machine, UseCase engine,
 * LightPlus, ESD recovery, Heartbeat watchdog, and DSI/DRM notifications.
 */
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>

#include "vis_display_internal.h"
#include <linux/rothko_hwid.h>

static u32 vis_read_ic_stage(struct vis_ctx *ctx)
{
	u32 val = 0;

	if (!vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &val))
		return VIS_STAGE_UNKNOWN;
	if (val == VIS_MAGIC_ROM_READY)
		return VIS_STAGE_ROM;
	if (val == VIS_MAGIC_FASTBOOT)
		return VIS_STAGE_BOOTCODE;
	if (val == VIS_MAGIC_MAINCODE)
		return VIS_STAGE_MAINCODE;
	return VIS_STAGE_UNKNOWN;
}

/* ==================== LightPlus ==================== */

void vis_reset_light_plus_param(struct vis_ctx *ctx)
{
	if (!ctx)
		return;
	ctx->lp.hdr_light_mode = 0;
	ctx->lp.sdr_max_nits = 0;
	ctx->lp.hdr_max_nits = 0;
	ctx->lp.sdr2hdr_threshold = 0;
	ctx->lp.hdr_hdr_threshold = 0;
	ctx->lp.sdr2hdr_rate = 0;
	ctx->lp.sdr2hdr_threshold_rate = 0;
	ctx->lp.change = 1;
}

long vis_send_light_plus_cmd(struct vis_ctx *ctx)
{
	int (*send_cb)(const struct mi_ddic_cmd *, unsigned int, unsigned int);
	struct mi_ddic_cmd tbl = { 0 };
	int ret;

	if (!ctx)
		return VIS_ERR_GENERAL;

	send_cb = READ_ONCE(g_vis_send_mipi_cmd_cb);
	if (!send_cb)
		return VIS_ERR_GENERAL;
	if (ctx->active_usecase.enScenario != VIS_SCENARIO_DB &&
	    ctx->active_usecase.enScenario != VIS_SCENARIO_D2)
		return VIS_ERR_GENERAL;
	if (!ctx->lp.change)
		return VIS_ERR_GENERAL;
	if (!(ctx->lp.sdr2hdr_rate | ctx->lp.sdr2hdr_threshold_rate))
		return VIS_ERR_GENERAL;

	tbl.command = 0x4e; /* 'N' */
	tbl.count = 13;
	tbl.para_list[0] = 0x56; /* 'V' */
	tbl.para_list[1] = 0x54; /* 'T' */
	tbl.para_list[2] = 0x30; /* '0' */
	put_unaligned_le16((u16)ctx->lp.hdr_light_mode, &tbl.para_list[3]);
	put_unaligned_le16(ctx->lp.sdr_max_nits, &tbl.para_list[5]);
	put_unaligned_le16(ctx->lp.hdr_max_nits, &tbl.para_list[7]);
	put_unaligned_le16(ctx->lp.sdr2hdr_threshold, &tbl.para_list[9]);
	put_unaligned_le16(ctx->lp.hdr_hdr_threshold, &tbl.para_list[11]);

	ctx->lp.change = 0;
	ret = send_cb(&tbl, 1, 0);
	return ret < 0 ? -ECOMM : VIS_OK;
}

long vis_ops_set_light_plus(struct vis_ctx *ctx, const void __user *arg)
{
	struct vis_light_plus_ioc u = { 0 };
	u32 hdr_nits, s2h_th;

	if (copy_from_user(&u, arg, sizeof(u)))
		return VIS_ERR_COPY;

	if (u.sdr_max_nits != ctx->lp.sdr_max_nits)
		ctx->lp.change = 1;
	ctx->lp.hdr_light_mode = u.mode;
	ctx->lp.sdr_max_nits = u.sdr_max_nits;

	hdr_nits = ((u32)ctx->lp.sdr2hdr_rate * u.sdr_max_nits) / 10;
	s2h_th = ((u32)ctx->lp.sdr2hdr_threshold_rate * u.sdr_max_nits) / 10;
	if (hdr_nits >= 490)
		hdr_nits = 489;

	ctx->lp.hdr_max_nits = (u16)hdr_nits;
	ctx->lp.hdr_hdr_threshold = (u16)hdr_nits;
	ctx->lp.sdr2hdr_threshold = (u16)s2h_th;

	if (ctx->lp.first_param_flag == 1) {
		ctx->lp.last_sdr_max_nits[0] = 0;
		ctx->lp.last_sdr_max_nits[1] = 0;
		ctx->lp.first_param_flag = 0;
	}
	if (!ctx->lp.last_param_flag) {
		if (hdr_nits == ctx->lp.last_sdr_max_nits[0])
			ctx->lp.change = 0;
		if (!(hdr_nits < ctx->lp.last_sdr_max_nits[0] &&
		      ctx->lp.last_sdr_max_nits[0] < ctx->lp.last_sdr_max_nits[1]) &&
		    ctx->lp.on_param > ctx->lp.sdr_max_nits) {
			ctx->lp.sdr_max_nits = (u16)ctx->lp.on_param;
			ctx->lp.last_sdr_max_nits[1] = ctx->lp.last_sdr_max_nits[0];
			ctx->lp.last_sdr_max_nits[0] = (u16)hdr_nits;
			ctx->lp.sdr2hdr_threshold =
				((u32)ctx->lp.sdr_max_nits * ctx->lp.sdr2hdr_threshold_rate) / 10;
		} else {
			ctx->lp.last_param_flag = 1;
		}
	}

	return vis_send_light_plus_cmd(ctx);
}

/* ==================== Power State Machine ==================== */

static void vis_set_esd_check(struct vis_ctx *ctx, bool en)
{
	if (!ctx)
		return;
	WRITE_ONCE(ctx->need_esd_check, en);
	if (en)
		wake_up_interruptible(&ctx->hb_wait_wq);
}

void vis_ops_update_status_by_power(struct vis_ctx *ctx, u32 state)
{
	if (!ctx)
		return;

	ctx->power_status = state;
	switch (state) {
	case VIS_PWR_NO_POWER:
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_ALL, true);
		ctx->driver_usecase.enScenario = VIS_SCENARIO_AB;
		ctx->pre_scenario = VIS_SCENARIO_AB;
		ctx->keep_factory_env = false;
		ctx->reload_pq = true;
		ctx->reload_bootcode = true;
		ctx->reload_maincode = true;
		vis_reset_light_plus_param(ctx);
		vis_notify_send_msg(ctx, "ICPowerOff", 10);
		break;
	case VIS_PWR_SEMI_POWER:
		ctx->reload_pq = true;
		ctx->reload_bootcode = true;
		ctx->reload_maincode = true;
		vis_reset_light_plus_param(ctx);
		break;
	case VIS_PWR_STANDBY:
		ctx->reload_maincode = false;
		break;
	case VIS_PWR_SEMI_POWER_ON:
		ctx->reload_maincode = true;
		break;
	default:
		break;
	}
}

static int vis_preload_thread_fn(void *data)
{
	struct vis_ctx *ctx = data;
	long preload_ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko vis_ops: woaphone only twice real heart, second is her\n");
		}
	}
	preload_ret = vis_preload_bootcode(ctx);
	mutex_lock(&ctx->power_lock);
	if (ctx->power_status == VIS_PWR_PRELOAD_BOOTCODE) {
		vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
		if (preload_ret == VIS_OK)
			ctx->reload_bootcode = false;
	}
	WRITE_ONCE(ctx->preload_running, false);
	mutex_unlock(&ctx->power_lock);
	return 0;
}

static void vis_wait_preload_done_locked(struct vis_ctx *ctx)
{
	int i;

	mutex_unlock(&ctx->power_lock);
	for (i = 0; i < 60; i++) {
		if (!READ_ONCE(ctx->preload_running))
			break;
		usleep_range(5000, 5100);
	}
	mutex_lock(&ctx->power_lock);
}

static void vis_wait_power_in_semi_power(struct vis_ctx *ctx)
{
	bool notified = false;
	int i;

	for (i = 0; i < 50; i++) {
		u32 st = READ_ONCE(ctx->power_status);

		if (st == VIS_PWR_TO_SEMI_POWER && !notified) {
			vis_send_device_cmd(ctx, 0x0f, 0x12, 1);
			notified = true;
		}
		if (st == VIS_PWR_SEMI_POWER)
			return;
		usleep_range(10000, 10100);
	}
}

static long vis_power_control_locked(struct vis_ctx *ctx, u32 cmd)
{
	u32 st = ctx->power_status;
	long ret = VIS_OK;

	switch (cmd) {
	case VIS_PWR_CMD_POWER_ON:
		if (st != VIS_PWR_NO_POWER)
			break;
		ret = vis_gpio_power_on(ctx);
		if (ret)
			break;
		if (ctx->apply_preload_bootcode) {
			struct task_struct *t;

			ctx->power_status = VIS_PWR_PRELOAD_BOOTCODE;
			WRITE_ONCE(ctx->preload_running, true);
			t = kthread_run(vis_preload_thread_fn, ctx,
					"VIS_DISPLAY_PRE_LOAD_BOOTCODE_POWER");
			if (IS_ERR(t)) {
				WRITE_ONCE(ctx->preload_running, false);
				vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
			}
		} else {
			vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
		}
		break;

	case VIS_PWR_CMD_POWER_OFF:
		if (st == VIS_PWR_NO_POWER) {
			ret = vis_gpio_power_off(ctx);
			vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		} else if (st == VIS_PWR_SEMI_POWER || st == VIS_PWR_STANDBY) {
			ctx->power_status = VIS_PWR_TO_NO_POWER;
			ret = vis_gpio_power_off(ctx);
			vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		} else if (st == VIS_PWR_POWER_ON || st == VIS_PWR_SEMI_POWER_ON) {
			ctx->power_status = VIS_PWR_TO_NO_POWER;
			ret = vis_gpio_power_off(ctx);
			dev_warn(&ctx->spi->dev,
				 "VIS powered off directly from active state %u\n", st);
			vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		} else if (st == VIS_PWR_TO_SEMI_POWER) {
			ctx->power_status = VIS_PWR_TO_NO_POWER;
			vis_wait_power_in_semi_power(ctx);
			ret = vis_gpio_power_off(ctx);
			vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		} else if (st == VIS_PWR_PRELOAD_BOOTCODE) {
			ctx->power_status = VIS_PWR_TO_NO_POWER;
			vis_wait_preload_done_locked(ctx);
			ret = vis_gpio_power_off(ctx);
			vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		}
		vis_set_esd_check(ctx, false);
		break;

	case VIS_PWR_CMD_SEMI_POWER_ON:
		if (st == VIS_PWR_SEMI_POWER) {
			ret = vis_gpio_semi_power_on(ctx);
			if (!ret)
				vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER_ON);
		} else if (st == VIS_PWR_TO_SEMI_POWER) {
			vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER_ON);
		} else if (st == VIS_PWR_STANDBY) {
			ret = vis_gpio_semi_power_on(ctx);
			if (!ret)
				ctx->power_status = VIS_PWR_POWER_ON;
		} else if (st == VIS_PWR_PRELOAD_BOOTCODE) {
			vis_wait_preload_done_locked(ctx);
			if (ctx->power_status == VIS_PWR_SEMI_POWER ||
			    ctx->power_status == VIS_PWR_PRELOAD_BOOTCODE) {
				ret = vis_gpio_semi_power_on(ctx);
				if (!ret)
					vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER_ON);
			}
		}
		break;

	case VIS_PWR_CMD_SEMI_POWER_OFF:
		if (st == VIS_PWR_POWER_ON || st == VIS_PWR_SEMI_POWER_ON) {
			bool ready = false;
			int i;

			for (i = 0; i < 50; i++) {
				u32 rom_stat = 0, uc_sys = 0;

				if (READ_ONCE(ctx->in_usecase)) {
					if (ctx->support_keep_factory_env) {
						ctx->keep_factory_env = true;
						vis_set_esd_check(ctx, false);
						return VIS_OK;
					}
					vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat);
					vis_reg_read(ctx, VIS_REG_USECASE_SYS, &uc_sys);
					/* Avoid stock recursive mutex deadlock via unlocked call. */
					return vis_power_control_locked(ctx,
						VIS_PWR_CMD_FORCE_SEMI_POWER_OFF);
				}

				vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat);
				vis_reg_read(ctx, VIS_REG_USECASE_SYS, &uc_sys);
				if (rom_stat == VIS_MAGIC_MAINCODE &&
				    (uc_sys == 0 || (uc_sys & 0xff0f00ffU) == 0x5a010000U)) {
					ready = true;
					break;
				}
				usleep_range(10000, 10100);
			}

			if (!ready && ctx->support_keep_factory_env) {
				ctx->keep_factory_env = true;
			} else {
				ret = vis_gpio_semi_power_off(ctx);
				if (!ret)
					vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
			}
		}
		vis_set_esd_check(ctx, false);
		break;

	case VIS_PWR_CMD_STANDBY_POWER_OFF:
		if (st == VIS_PWR_POWER_ON) {
			ret = vis_gpio_semi_power_off(ctx);
			if (!ret)
				vis_ops_update_status_by_power(ctx, VIS_PWR_STANDBY);
		}
		break;

	case VIS_PWR_CMD_FRC_RESET:
		if (st == VIS_PWR_POWER_ON || st == VIS_PWR_SEMI_POWER_ON)
			ret = vis_gpio_frc_reset(ctx);
		break;

	case VIS_PWR_CMD_FORCE_POWER_OFF:
		if (st != VIS_PWR_NO_POWER) {
			ret = vis_gpio_power_off(ctx);
			if (!ret)
				vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		}
		vis_set_esd_check(ctx, false);
		break;

	case VIS_PWR_CMD_FORCE_SEMI_POWER_OFF:
		if (st == VIS_PWR_POWER_ON || st == VIS_PWR_TO_SEMI_POWER ||
		    st == VIS_PWR_STANDBY || st == VIS_PWR_SEMI_POWER_ON ||
		    st == VIS_PWR_PRELOAD_BOOTCODE) {
			ret = vis_gpio_semi_power_off(ctx);
			if (!ret)
				vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
		}
		vis_set_esd_check(ctx, false);
		break;

	case VIS_PWR_CMD_STATE_6_TO_2:
		if (st == VIS_PWR_SEMI_POWER_ON)
			ctx->power_status = VIS_PWR_POWER_ON;
		break;

	case VIS_PWR_CMD_STATE_5_1_OR_2_6:
		if (st == VIS_PWR_STANDBY)
			vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
		else if (st == VIS_PWR_POWER_ON)
			vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER_ON);
		break;

	case VIS_PWR_CMD_RESET_INTO_SEMI_POWER:
		vis_gpio_power_off(ctx);
		vis_ops_update_status_by_power(ctx, VIS_PWR_NO_POWER);
		ret = vis_gpio_power_on(ctx);
		if (!ret) {
			if (ctx->apply_preload_bootcode) {
				vis_preload_bootcode(ctx);
				vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
				ctx->reload_bootcode = false;
			} else {
				vis_ops_update_status_by_power(ctx, VIS_PWR_SEMI_POWER);
			}
		}
		break;

	default:
		ret = VIS_ERR_INVAL;
		break;
	}
	return ret;
}

long vis_ops_power_control(struct vis_ctx *ctx, u32 cmd)
{
	long ret;

	if (!ctx)
		return VIS_ERR_GENERAL;

	mutex_lock(&ctx->power_lock);
	ret = vis_power_control_locked(ctx, cmd);
	mutex_unlock(&ctx->power_lock);
	return ret;
}

void vis_ops_wait_semi_power_lock(struct vis_ctx *ctx)
{
	mutex_lock(&ctx->semi_power_lock);
	mutex_unlock(&ctx->semi_power_lock);
}

bool vis_ops_update_power_before_usecase(struct vis_ctx *ctx, u32 target)
{
	u32 st = READ_ONCE(ctx->power_status);
	int i;

	switch (st) {
	case VIS_PWR_NO_POWER:
	case VIS_PWR_PRELOAD_BOOTCODE:
		if (target == VIS_SCENARIO_AB)
			return false;
		for (i = 0; i < 21; i++) {
			usleep_range(30000, 30100);
			if (READ_ONCE(ctx->power_status) == VIS_PWR_SEMI_POWER)
				return vis_ops_power_control(ctx, VIS_PWR_CMD_SEMI_POWER_ON) == VIS_OK;
		}
		return false;

	case VIS_PWR_SEMI_POWER:
		return vis_ops_power_control(ctx, VIS_PWR_CMD_SEMI_POWER_ON) == VIS_OK;

	case VIS_PWR_POWER_ON:
	case VIS_PWR_SEMI_POWER_ON:
		return true;

	case VIS_PWR_TO_SEMI_POWER:
	case VIS_PWR_TO_NO_POWER:
		return false;

	case VIS_PWR_STANDBY:
		if (target == VIS_SCENARIO_AB)
			return true;
		return vis_ops_power_control(ctx, VIS_PWR_CMD_SEMI_POWER_ON) == VIS_OK;

	default:
		return false;
	}
}

/* ==================== UseCase Switching ==================== */

void vis_ops_before_usecase(struct vis_ctx *ctx, u32 target)
{
	void (*idlemgr_cb)(bool) = READ_ONCE(g_vis_set_idlemgr_cb);
	int (*osc_cb)(unsigned int) = READ_ONCE(g_vis_osc_tricking_cb);
	int (*chk_cb)(void) = READ_ONCE(g_vis_get_tricking_status_cb);

	if (idlemgr_cb && target != VIS_SCENARIO_AB &&
	    ctx->pre_scenario == VIS_SCENARIO_AB)
		idlemgr_cb(false);

	if (target == VIS_SCENARIO_AB || target == VIS_SCENARIO_AES)
		vis_set_esd_check(ctx, false);

	if (!osc_cb)
		return;

	if ((target == VIS_SCENARIO_DB || target == VIS_SCENARIO_D2) &&
	    ctx->pre_scenario == VIS_SCENARIO_AB) {
		int i;

		ctx->need_osc_tricking = true;
		osc_cb(4); /* CLOSE_TRICKING_112G */
		if (chk_cb) {
			for (i = 0; i < 5; i++) {
				if (chk_cb() == 0)
					break;
				msleep(5);
				osc_cb(4);
			}
		}
	} else if (target == VIS_SCENARIO_AB &&
		   (ctx->pre_scenario == VIS_SCENARIO_DB ||
		    ctx->pre_scenario == VIS_SCENARIO_D2)) {
		ctx->need_osc_tricking = true;
	} else {
		ctx->need_osc_tricking = false;
	}
}

void vis_ops_after_usecase_success(struct vis_ctx *ctx, u32 target)
{
	void (*idlemgr_cb)(bool) = READ_ONCE(g_vis_set_idlemgr_cb);
	int (*osc_cb)(unsigned int) = READ_ONCE(g_vis_osc_tricking_cb);

	if (target == VIS_SCENARIO_AES && !ctx->aes_clk_enabled) {
		ctx->aes_clk_enabled = true;
		vis_spi_set_master_clk(ctx, true);
	} else if (target == VIS_SCENARIO_AB && ctx->aes_clk_enabled) {
		ctx->aes_clk_enabled = false;
		vis_spi_set_master_clk(ctx, false);
	}

	if (target == VIS_SCENARIO_AB && idlemgr_cb)
		idlemgr_cb(true);

	if (target == VIS_SCENARIO_DB || target == VIS_SCENARIO_D2)
		vis_set_esd_check(ctx, true);

	if (osc_cb && ctx->need_osc_tricking) {
		osc_cb(target == VIS_SCENARIO_AB ? 4 : 5);
		msleep(5);
		osc_cb(0); /* OPEN_TRICKING_NO_PRAM */
	}
}

void vis_ops_after_usecase_fail(struct vis_ctx *ctx, u32 target)
{
	void (*idlemgr_cb)(bool) = READ_ONCE(g_vis_set_idlemgr_cb);
	int (*osc_cb)(unsigned int) = READ_ONCE(g_vis_osc_tricking_cb);

	if (target == VIS_SCENARIO_AES && ctx->aes_clk_enabled) {
		ctx->aes_clk_enabled = false;
		vis_spi_set_master_clk(ctx, false);
	} else if (target == VIS_SCENARIO_AB && !ctx->aes_clk_enabled) {
		/* Keep AES clock intact if switching back from AES failed */
	}

	if (idlemgr_cb)
		idlemgr_cb(target != VIS_SCENARIO_AB);

	if (target == VIS_SCENARIO_DB || target == VIS_SCENARIO_D2)
		vis_set_esd_check(ctx, false);
	else
		vis_set_esd_check(ctx, true);

	if (osc_cb && ctx->need_osc_tricking) {
		osc_cb(target != VIS_SCENARIO_AB ? 4 : 5);
		msleep(5);
		osc_cb(0);
	}
}

static void vis_prepare_usecase_burst32(struct vis_ctx *ctx,
					const struct vis_usecase_cmd *cmd,
					u8 out[32])
{
	bool ldsr_data_path = (cmd->enMEMC == 0 && cmd->enLDSRMode != 0);
	u8 memc_nib;

	if (cmd->enScenario == VIS_SCENARIO_DB || cmd->enScenario == VIS_SCENARIO_D2)
		vis_pq_set_usecase_type(ctx, 1);

	if (cmd->enLightPlus) {
		u32 m = cmd->LightPlusMode;

		ctx->lp.sdr2hdr_rate = ((m >> 12) & 0xf) * 10 + ((m >> 8) & 0xf);
		ctx->lp.sdr2hdr_threshold_rate = ((m >> 4) & 0xf) * 10 + (m & 0xf);
	} else {
		vis_reset_light_plus_param(ctx);
	}

	memset(out, 0, 32);
	out[0] = (u8)cmd->enScenario;
	out[3] = 0x0f;
	out[4] = (u8)cmd->enResRx0;
	out[5] = (u8)cmd->enFormatRx0;
	out[8] = (u8)cmd->enResTx0;
	out[9] = (u8)cmd->enFrameRateTx0;
	out[10] = (u8)cmd->enFormatTx0;

	memc_nib = cmd->bUseMEMCAlt ? ((cmd->enMEMCAlt << 1) | 1) : (cmd->enMEMC << 1);
	out[16] = ((cmd->enColorMode & 0x3) << 6) | (memc_nib & 0x0f);
	out[17] = ((cmd->enSDR2HDR & 0x7) << 4) |
		  ((cmd->enLDSRMode & 0x7) << 1) |
		  ((cmd->enColorMode >> 2) & 0x1);
	out[18] = ((cmd->enMixerWB != 0) << 7) |
		  ((cmd->enMEMCLowLatency & 0x1) << 6) |
		  ((cmd->enPCC & 0x1) << 4) |
		  ((cmd->enLUT3D & 0x3) << 2) |
		  (cmd->enCCE & 0x3);
	out[19] = ((cmd->enSharpness & 0x7) << 1) | (cmd->enLightPlus & 0x1);
	out[21] = ((cmd->bExtraFlag140 & 0x1) << 7) |
		  ((cmd->enMEMCoffThreshold & 0x7) << 4) |
		  (cmd->enExpectedInputFramerate & 0x7);
	out[22] = cmd->u8ExtraByte142;
	out[23] = cmd->u8ExtraByte143;
	put_unaligned_le16((u16)cmd->u32DataRateRx0, out + 24);
	put_unaligned_le16((u16)cmd->u32DataRateTx0, out + 26);
	out[28] = ((cmd->enSharpnessEnable != 0) << 7) |
		  ((cmd->enNovaMEMC != 0) << 3);
	out[29] = ((cmd->EN_30To60Fix120 & 0x1) << 7) |
		  ((cmd->u32MEMCPowerSavingMode & 0x7) << 4) |
		  ((cmd->u32MEMCGameType & 0x7) << 1) |
		  (cmd->enUsecaseTrigger & 0x1);
	out[30] = (u8)cmd->u32ThermalThreshold;
	out[31] = ((cmd->bForceUsecaseChange & 0x1) << 7) |
		  ((ldsr_data_path ? 1 : 0) << 5) |
		  ((cmd->enDisplayMode != 0) << 4) |
		  ((cmd->enOSDBit & 0x7) << 1) |
		  ((ctx->enable_cross_cursor || cmd->bEnableDebugLine) ? 1 : 0);
}

long vis_set_usecase335(struct vis_ctx *ctx, const struct vis_usecase_cmd *in)
{
	struct vis_usecase_cmd cmd;
	u8 burst32[32];
	u32 next, prev, mc_type, reg_val = 0;
	bool check_fps = false;
	bool send_burst = true;
	bool do_fastboot = false;
	bool set_te = true;
	bool send_apply = true;
	bool do_naon_mc = true;
	bool mc_run_flag = false;
	bool wait_uc_ready = true;
	bool (*trig_cb)(bool);
	long ret;

	if (!ctx || !ctx->spi || !in)
		return VIS_OK;

	cmd = *in;
	next = cmd.enScenario;
	prev = ctx->pre_scenario;

	mc_type = (next == VIS_SCENARIO_AES) ? VIS_CODE_MAINCODE_AES : VIS_CODE_MAINCODE;
	if (mc_type != ctx->maincode_type)
		ctx->reload_maincode = true;

	/* Exact step flag table recovered from setUseCase335. */
	if (prev == VIS_SCENARIO_AES && next == VIS_SCENARIO_AB) {
		wait_uc_ready = false;
	} else if (prev == VIS_SCENARIO_D2 && next == VIS_SCENARIO_DB) {
		check_fps = true;
	} else if (prev == VIS_SCENARIO_AB && next == VIS_SCENARIO_DB) {
		check_fps = true;
		do_fastboot = true;
		send_apply = false;
		do_naon_mc = true;
		mc_run_flag = true;
	} else if (prev == VIS_SCENARIO_DB && next == VIS_SCENARIO_D2) {
		check_fps = true;
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_SDR2HDR, true);
	} else if (prev == VIS_SCENARIO_AB && next == VIS_SCENARIO_D2) {
		check_fps = true;
		do_fastboot = true;
		send_apply = false;
		do_naon_mc = true;
		mc_run_flag = true;
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_SDR2HDR, true);
	} else if (prev == VIS_SCENARIO_AB && next == VIS_SCENARIO_AES) {
		do_fastboot = true;
		send_apply = false;
		do_naon_mc = true;
		mc_run_flag = true;
		wait_uc_ready = false;
	}

	/* Step 4: Trigger-Off notify */
	trig_cb = READ_ONCE(g_vis_trig_off_cb);
	if (trig_cb && cmd.enDisplayMode == 0)
		trig_cb(cmd.enMEMC >= 1 && cmd.enMEMC <= 5);

	/* Step 6: Panel FPS sync & check */
	if (cmd.enMEMC == 0)
		cmd.enFrameRateTx0 = vis_dsi_get_panel_fps_enum(ctx);
	if (!ctx->enable_skip_fps_check && !(ctx->te_source & 1) && check_fps) {
		if (!vis_dsi_is_panel_fps_match(ctx, cmd.enFrameRateTx0))
			return VIS_ERR_INVAL;
	}

	/* Step 7: RMW 0xc00c033c bits [19:16] = 0xa */
	if (vis_reg_read(ctx, VIS_REG_CLK_TUNE, &reg_val)) {
		reg_val = (reg_val & ~0x000f0000U) | 0x000a0000U;
		vis_reg_write(ctx, VIS_REG_CLK_TUNE, reg_val);
	}

	/* Step 8 & 9: Prepare 32B burst and check IC stage */
	vis_prepare_usecase_burst32(ctx, &cmd, burst32);
	ctx->ic_stage = vis_read_ic_stage(ctx);

	/* Step 10: Send 32B burst command */
	if (send_burst) {
		ret = vis_send_burst_cmd(ctx, sizeof(burst32), burst32);
		if (ret)
			return ret;
	}

	/* Step 11: Fastboot + PQ update */
	if (ctx->ic_stage == VIS_STAGE_ROM && do_fastboot) {
		if (ctx->reload_bootcode)
			ret = vis_fastboot335(ctx, true, true, true);
		else
			ret = vis_fastboot335(ctx, false, false, true);
		if (ret)
			return VIS_ERR_GENERAL;

		ctx->reload_bootcode = false;
		vis_pq_apply_update(ctx, ctx->reload_pq);
		ctx->reload_pq = false;
		vis_reg_write(ctx, VIS_REG_PQ_DONE, 0x5a0001ffU);
	}

	/* Step 12: Wait NAON power on */
	if (do_naon_mc) {
		if (vis_reg_poll(ctx, VIS_REG_NAON_STAT, 2, 0xffffffffU, 200))
			dev_err(&ctx->spi->dev, "VIS NAON poll timeout\n");
		ctx->power_status = VIS_PWR_POWER_ON;
	}

	/* Step 13: Wait Bootcode ready */
	if (do_fastboot) {
		if (vis_reg_poll(ctx, VIS_REG_ROM_INIT_STAT,
				 VIS_MAGIC_FASTBOOT, 0xffffffffU, 200))
			dev_err(&ctx->spi->dev, "VIS fastboot ready poll timeout\n");
	}

	/* Step 14: Configure TE source */
	if (set_te) {
		ctx->ic_stage = vis_read_ic_stage(ctx);
		if (ctx->ic_stage == VIS_STAGE_BOOTCODE ||
		    ctx->ic_stage == VIS_STAGE_MAINCODE) {
			u32 te_val = 0x5a550000U;

			if (ctx->te_source == 1) {
				if (next == VIS_SCENARIO_DB)
					te_val = 0x5a550101U;
				else if (next == VIS_SCENARIO_D2) {
					if (cmd.enResTx0 == 4 || cmd.enResTx0 == 9)
						te_val = 0x5a550102U;
					else if (cmd.enResTx0 == 11)
						te_val = 0x5a550200U;
					else
						te_val = 0x5a550104U;
				} else {
					te_val = 0x5a550100U;
				}
				if (ctx->factory_mode == 9)
					te_val |= 0x80U;
				ctx->panel_changed = true;
			}
			vis_reg_write(ctx, VIS_REG_TE_SOURCE, te_val);
		}
	}

	/* Step 15: Send apply API command */
	if (send_apply)
		vis_send_device_cmd(ctx, 0x0f, 0xf8, 0x0000);

	/* Step 16: Load/run Maincode */
	if (do_naon_mc) {
		ctx->ic_stage = vis_read_ic_stage(ctx);
		if (ctx->ic_stage == VIS_STAGE_BOOTCODE && next != VIS_SCENARIO_AB) {
			if (!ctx->reload_maincode) {
				if (vis_maincode335(ctx, false, true, true, mc_type))
					return VIS_ERR_GENERAL;
				ctx->ic_stage = VIS_STAGE_MAINCODE;
			} else if (vis_check_file_exist(ctx, "maincode.bin")) {
				u32 load_type = (ctx->te_source == 1) ? VIS_CODE_MAINCODE : mc_type;

				if (vis_maincode335(ctx, true, true, mc_run_flag, load_type))
					return VIS_ERR_GENERAL;
				ctx->ic_stage = VIS_STAGE_MAINCODE;
				ctx->reload_maincode = true;
				ctx->maincode_type = mc_type;
			} else {
				dev_warn(&ctx->spi->dev, "VIS maincode.bin not found, skipping\n");
			}
		}
	}

	/* Step 17: Wait UseCase ready */
	if (wait_uc_ready) {
		u32 target_sys = in->enUsecaseTrigger ? 0x5a100000U : 0x5a210000U;

		ret = vis_reg_poll(ctx, VIS_REG_USECASE_SYS, target_sys,
				   0xffff0000U, 5000);
		if (ret) {
			if (next == VIS_SCENARIO_AB)
				dev_warn(&ctx->spi->dev,
					 "VIS AB wait usecase ready timeout\n");
			else
				return VIS_ERR_GENERAL;
		}
	}

	/* Step 18: AES extra ready wait */
	if (next == VIS_SCENARIO_AES)
		vis_reg_poll(ctx, VIS_REG_USECASE_SYS, 0x5a210032U, 0xffffffffU, 500);

	/* Step 19: Commit driver state & power down digital core on AB */
	ctx->pre_scenario = next;
	ctx->active_usecase = cmd;
	ctx->ic_stage = (next < 2) ? VIS_STAGE_BOOTCODE : VIS_STAGE_MAINCODE;
	ctx->in_usecase = false;

	if (next != VIS_SCENARIO_AB) {
		ctx->driver_usecase = cmd;
		return VIS_OK;
	}

	if (ctx->power_status != VIS_PWR_TO_NO_POWER) {
		if (prev == VIS_SCENARIO_AES)
			vis_ops_power_control(ctx, VIS_PWR_CMD_FORCE_SEMI_POWER_OFF);
		vis_ops_power_control(ctx, VIS_PWR_CMD_SEMI_POWER_OFF);
	}
	ctx->driver_usecase = cmd;
	vis_reg_write(ctx, VIS_REG_NO_RESET_PIN, 0x0eU);
	return VIS_OK;
}

/* ==================== Analog Switch & ESD Recovery ==================== */

long vis_display_ops_analog_switch_on(void)
{
	struct vis_ctx *ctx = g_vis;
	long ret;

	if (!ctx)
		return VIS_ERR_GENERAL;
	ret = vis_send_device_cmd(ctx, 0x0f, 0x2f, 0x0001);
	if (ret)
		return ret;
	return vis_reg_poll(ctx, VIS_REG_ANALOG_SW_STAT, 0x5a000001U, 0xff00000fU, 500);
}
EXPORT_SYMBOL_GPL(vis_display_ops_analog_switch_on);

long vis_display_ops_analog_switch_off(void)
{
	struct vis_ctx *ctx = g_vis;
	long ret;

	if (!ctx)
		return VIS_ERR_GENERAL;
	ret = vis_send_device_cmd(ctx, 0x0f, 0x2f, 0x0000);
	if (ret)
		return ret;
	return vis_reg_poll(ctx, VIS_REG_ANALOG_SW_STAT, 0x5a000000U, 0xff00000fU, 500);
}
EXPORT_SYMBOL_GPL(vis_display_ops_analog_switch_off);

u32 vis_display_get_CurrentUsecaseID(void)
{
	return g_vis ? READ_ONCE(g_vis->active_usecase.enScenario) : 0;
}
EXPORT_SYMBOL_GPL(vis_display_get_CurrentUsecaseID);

u32 vis_display_get_MemcMode(void)
{
	return g_vis ? READ_ONCE(g_vis->active_usecase.enMEMC) : 0;
}
EXPORT_SYMBOL_GPL(vis_display_get_MemcMode);

bool vis_display_needRecovery(void)
{
	return g_vis ? READ_ONCE(g_vis->need_recovery) : false;
}
EXPORT_SYMBOL_GPL(vis_display_needRecovery);

bool vis_display_ops_requestDisableVidle(void)
{
	u32 st;

	if (!g_vis)
		return false;
	st = READ_ONCE(g_vis->power_status);
	/* Allow vidle only in NO_POWER(0), SEMI_POWER(1), STANDBY(5). */
	return !(st == VIS_PWR_NO_POWER || st == VIS_PWR_SEMI_POWER ||
		 st == VIS_PWR_STANDBY);
}
EXPORT_SYMBOL_GPL(vis_display_ops_requestDisableVidle);

long vis_mi_esd_resetAB(void)
{
	struct vis_ctx *ctx = g_vis;
	struct vis_usecase_cmd ab_cmd = { 0 };
	long ret;

	if (!ctx)
		return VIS_OK;

	ctx->esd_usecase = ctx->active_usecase;
	if (ctx->pre_scenario == VIS_SCENARIO_AB)
		return VIS_OK;

	mutex_lock(&ctx->usecase_lock);
	ctx->in_usecase = true;
	vis_ops_wait_semi_power_lock(ctx);

	if (ctx->support_keep_factory_env && ctx->keep_factory_env) {
		ctx->in_usecase = false;
		mutex_unlock(&ctx->usecase_lock);
		return VIS_OK;
	}
	if (!vis_ops_update_power_before_usecase(ctx, VIS_SCENARIO_AB)) {
		ctx->in_usecase = false;
		mutex_unlock(&ctx->usecase_lock);
		return VIS_ERR_POWER_REJECT;
	}

	ret = vis_set_usecase335(ctx, &ab_cmd);
	ctx->in_usecase = false;
	mutex_unlock(&ctx->usecase_lock);

	if (ctx->support_keep_factory_env && ret)
		ctx->keep_factory_env = true;
	return ret;
}
EXPORT_SYMBOL_GPL(vis_mi_esd_resetAB);

long vis_mi_esd_recover_usecase(void)
{
	struct vis_ctx *ctx = g_vis;
	u32 target;
	long ret;

	if (!ctx)
		return VIS_OK;

	target = ctx->esd_usecase.enScenario;
	if (target == VIS_SCENARIO_AB)
		return VIS_OK;

	mutex_lock(&ctx->usecase_lock);
	ctx->in_usecase = true;
	vis_ops_wait_semi_power_lock(ctx);

	if (ctx->support_keep_factory_env && ctx->keep_factory_env) {
		ctx->in_usecase = false;
		mutex_unlock(&ctx->usecase_lock);
		return VIS_OK;
	}
	if (!vis_ops_update_power_before_usecase(ctx, target)) {
		ctx->in_usecase = false;
		mutex_unlock(&ctx->usecase_lock);
		return VIS_ERR_POWER_REJECT;
	}

	vis_ops_before_usecase(ctx, target);
	ctx->esd_usecase.enFrameRateTx0 = vis_dsi_get_panel_fps_enum(ctx);
	ret = vis_set_usecase335(ctx, &ctx->esd_usecase);
	if (ret == VIS_OK)
		vis_ops_after_usecase_success(ctx, target);
	else
		vis_ops_after_usecase_fail(ctx, target);

	ctx->in_usecase = false;
	mutex_unlock(&ctx->usecase_lock);

	if (ctx->enable_usecase_fail_reset && ret &&
	    ctx->pre_scenario == VIS_SCENARIO_AB && target != VIS_SCENARIO_AB)
		vis_ops_power_control(ctx, VIS_PWR_CMD_RESET_INTO_SEMI_POWER);
	if (ctx->support_keep_factory_env && ret)
		ctx->keep_factory_env = true;
	return ret;
}
EXPORT_SYMBOL_GPL(vis_mi_esd_recover_usecase);

/* ==================== Heartbeat Watchdog ==================== */

static void vis_heartbeat_work_fn(struct work_struct *work)
{
	struct vis_ctx *ctx = container_of(work, struct vis_ctx, hb_work);
	u32 rom_stat = 0, uc_sys = 0, rx_magic = 0;
	bool need_rec = false;
	int i;

	if (!ctx || !ctx->spi) {
		if (ctx)
			ctx->need_recovery = false;
		return;
	}

	if (READ_ONCE(ctx->power_status) != VIS_PWR_POWER_ON) {
		ctx->need_recovery = false;
		ctx->heartbeat_magic = (ctx->heartbeat_magic + 1) & 0xffffU;
		return;
	}

	if (vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat) &&
	    vis_reg_read(ctx, VIS_REG_USECASE_SYS, &uc_sys) &&
	    rom_stat == VIS_MAGIC_MAINCODE &&
	    (uc_sys >> 16) == 0x5a21U) {
		if (vis_reg_write(ctx, VIS_REG_HEARTBEAT_TX, ctx->heartbeat_magic)) {
			msleep(100);
			if (READ_ONCE(ctx->power_status) == VIS_PWR_POWER_ON) {
				need_rec = true;
				for (i = 0; i < 3; i++) {
					msleep(100);
					if (!vis_reg_read(ctx, VIS_REG_HEARTBEAT_RX, &rx_magic) ||
					    rx_magic == ctx->heartbeat_magic) {
						need_rec = false;
						break;
					}
				}
			}
		}
	}

	ctx->need_recovery = need_rec;
	ctx->heartbeat_magic = (ctx->heartbeat_magic + 1) & 0xffffU;

	if (need_rec) {
		void *esd = READ_ONCE(g_vis_esd_ctx);

		dev_err(&ctx->spi->dev, "VIS heartbeat mismatch (magic=0x%04x rx=0x%04x)\n",
			(ctx->heartbeat_magic - 1) & 0xffffU, rx_magic);
		/* Optional stock mi_esd_ctx wakeup if registered by mi_disp */
		if (esd) {
			atomic_set((atomic_t *)((u8 *)esd + 0x20), 1);
			wake_up_interruptible((wait_queue_head_t *)((u8 *)esd + 0x08));
		}
	}
}

static int vis_heartbeat_thread_fn(void *data)
{
	struct vis_ctx *ctx = data;

	while (!kthread_should_stop()) {
		wait_event_interruptible(ctx->hb_wait_wq,
					 READ_ONCE(ctx->need_esd_check) ||
					 kthread_should_stop());
		if (kthread_should_stop())
			break;
		if (READ_ONCE(ctx->need_esd_check) && ctx->hb_wq)
			queue_work(ctx->hb_wq, &ctx->hb_work);
		msleep_interruptible(2000);
	}
	return 0;
}

void vis_heartbeat_start(struct vis_ctx *ctx)
{
	init_waitqueue_head(&ctx->hb_wait_wq);
	ctx->hb_wq = alloc_workqueue("workqueue_335Heartbeat", WQ_PERCPU, 0);
	if (!ctx->hb_wq)
		return;
	INIT_WORK(&ctx->hb_work, vis_heartbeat_work_fn);
	ctx->hb_task = kthread_run(vis_heartbeat_thread_fn, ctx,
				   "VIS_CHECK_335HEARTBEAT");
	if (IS_ERR(ctx->hb_task)) {
		ctx->hb_task = NULL;
		destroy_workqueue(ctx->hb_wq);
		ctx->hb_wq = NULL;
	}
}

void vis_heartbeat_stop(struct vis_ctx *ctx)
{
	if (ctx->hb_task) {
		wake_up_interruptible(&ctx->hb_wait_wq);
		kthread_stop(ctx->hb_task);
		ctx->hb_task = NULL;
	}
	if (ctx->hb_wq) {
		cancel_work_sync(&ctx->hb_work);
		destroy_workqueue(ctx->hb_wq);
		ctx->hb_wq = NULL;
	}
}

/* ==================== DSI Notification & Exports ==================== */

u32 vis_dsi_get_panel_fps_enum(struct vis_ctx *ctx)
{
	u32 fps = ctx ? READ_ONCE(ctx->panel_fps) : 120;

	switch (fps) {
	case 24:  return 0;
	case 30:  return 1;
	case 60:  return 2;
	case 90:  return 3;
	case 120: return 4;
	case 144: return 5;
	case 165: return 6;
	case 180:
	case 185: return 7;
	case 192: return 8;
	case 240: return 9;
	case 480: return 10;
	case 960: return 11;
	default:  return 2;
	}
}

bool vis_dsi_is_panel_fps_match(struct vis_ctx *ctx, u32 fps_enum)
{
	u32 fps = ctx ? READ_ONCE(ctx->panel_fps) : 0;

	if (!fps)
		return true;
	if ((fps_enum == 2 && fps == 60) ||
	    (fps_enum == 3 && fps == 90) ||
	    (fps_enum == 4 && fps == 120) ||
	    (fps_enum == 5 && fps == 144) ||
	    (fps_enum == 6 && fps == 165) ||
	    (fps_enum == 7 && (fps == 180 || fps == 185)) ||
	    (fps_enum == 9 && fps == 240))
		return true;
	return false;
}

long vis_dsi_switch_clock(struct vis_ctx *ctx, u32 opt)
{
	if (opt > 1)
		return VIS_ERR_INVAL;
	return vis_send_device_cmd(ctx, 4, 1, (u16)opt);
}

int vis_fps_notify(unsigned int fps)
{
	if (!g_vis)
		return (int)VIS_ERR_INVAL;
	WRITE_ONCE(g_vis->panel_fps, fps);
	return 0;
}
EXPORT_SYMBOL_GPL(vis_fps_notify);

int vis_dsi_rate_notify(unsigned int rate)
{
	if (!g_vis)
		return (int)VIS_ERR_INVAL;
	WRITE_ONCE(g_vis->dsi_rate, rate);
	return 0;
}
EXPORT_SYMBOL_GPL(vis_dsi_rate_notify);

int n12_vis_mode_notify(unsigned int fps, unsigned int rate)
{
	if (!g_vis)
		return (int)VIS_ERR_INVAL;
	WRITE_ONCE(g_vis->panel_fps, fps);
	WRITE_ONCE(g_vis->dsi_rate, rate);
	return 0;
}
EXPORT_SYMBOL_GPL(n12_vis_mode_notify);

int vis_dsi_cmd_send(u32 cmd_type, u32 length, const u8 *buffer)
{
	struct vis_ctx *ctx = g_vis;
	long ret;

	if (!ctx)
		return (int)VIS_ERR_INVAL;

	mutex_lock(&ctx->dsi_lock);
	switch (cmd_type) {
	case EN_DSI_CMD_POWER_ON:
		if (length && buffer)
			vis_set_panel_id(ctx, buffer[0]);
		ret = vis_ops_power_control(ctx, VIS_PWR_CMD_POWER_ON);
		break;
	case EN_DSI_CMD_POWER_OFF:
		ret = vis_ops_power_control(ctx, VIS_PWR_CMD_POWER_OFF);
		break;
	case EN_DSI_CMD_RESET:
		ret = vis_ops_power_control(ctx, VIS_PWR_CMD_FRC_RESET);
		break;
	case EN_DSI_CMD_PANEL_ID:
		if (length >= 4 && buffer)
			vis_set_panel_id(ctx, get_unaligned_le32(buffer));
		ret = VIS_OK;
		break;
	default:
		ret = VIS_ERR_INVAL;
		break;
	}
	mutex_unlock(&ctx->dsi_lock);
	return (int)ret;
}
EXPORT_SYMBOL_GPL(vis_dsi_cmd_send);

int vis_dsi_cmd_recv(u32 cmd_type, u32 length, u8 *buffer)
{
	struct vis_ctx *ctx = g_vis;

	if (!ctx || !length || !buffer)
		return (int)VIS_ERR_INVAL;

	switch (cmd_type) {
	case EN_DSI_CMD_GET_AB_STATUS:
		buffer[0] = (READ_ONCE(ctx->pre_scenario) == VIS_SCENARIO_AB) ? 1 : 0;
		return 0;
	case EN_DSI_CMD_GET_IN_USECASE:
		buffer[0] = READ_ONCE(ctx->in_usecase) ? 1 : 0;
		return 0;
	default:
		return (int)VIS_ERR_INVAL;
	}
}
EXPORT_SYMBOL_GPL(vis_dsi_cmd_recv);

int n12_vis_panel_power(bool enable)
{
	return vis_dsi_cmd_send(enable ? EN_DSI_CMD_POWER_ON : EN_DSI_CMD_POWER_OFF,
				0, NULL);
}
EXPORT_SYMBOL_GPL(n12_vis_panel_power);

/* ==================== Factory Test Mode ==================== */

static long vis_factory_poll_done(struct vis_ctx *ctx, int max_retries)
{
	u32 val = 0;
	int retry;

	for (retry = 0; retry <= max_retries; retry++) {
		val = 0;
		vis_reg_read(ctx, VIS_REG_FACTORY_STAT, &val);
		if ((val & 0xffU) == 1U)
			return VIS_OK;
		if (retry == max_retries)
			break;
		msleep(100);
	}
	dev_err(&ctx->spi->dev,
		"VIS factory status poll timeout (0x%08x=0x%08x)\n",
		VIS_REG_FACTORY_STAT, val);
	return VIS_ERR_GENERAL;
}

static long vis_factory_mode_ic_crc(struct vis_ctx *ctx, u32 fac[16])
{
	u32 api_cmd = 0;
	u32 res_reg = VIS_REG_FACTORY_CRC_RES;
	u32 val = 0;
	int max_retries = 150;
	bool send_cmd = true;

	if (vis_reg_poll(ctx, VIS_REG_USECASE_SYS, 0x5a210000U, 0xff3f0000U, 500))
		dev_warn(&ctx->spi->dev,
			 "VIS factory IC CRC: poll 0x%08x timeout, continuing\n",
			 VIS_REG_USECASE_SYS);

	switch (fac[1]) {
	case 1:
		api_cmd = 0x0f300301U;
		break;
	case 2:
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM0, fac[9]);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM1, fac[10]);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM2, fac[11]);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM3, fac[12]);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM4, fac[13]);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM5, fac[14]);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR0, 0);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR1, 0);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR2, 0);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR3, 0);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR4, 0);
		vis_reg_write(ctx, VIS_REG_FACTORY_CLR5, 0);
		api_cmd = 0x0f300302U;
		break;
	case 3:
		api_cmd = 0x0f300303U;
		break;
	case 17:
		api_cmd = 0x0f300311U;
		res_reg = VIS_REG_FACTORY_RX_RES;
		break;
	case 18:
		api_cmd = 0x0f300312U;
		res_reg = VIS_REG_FACTORY_RX_RES;
		break;
	case 19:
		api_cmd = 0x0f300313U;
		res_reg = VIS_REG_FACTORY_RX_RES;
		break;
	case 34:
		send_cmd = false;
		res_reg = VIS_REG_FACTORY_RX_RES;
		break;
	default:
		api_cmd = 0x0f300300U;
		max_retries = 100;
		break;
	}

	if (send_cmd && vis_api_write(ctx, api_cmd)) {
		dev_err(&ctx->spi->dev,
			"VIS factory IC CRC: write API 0x%08x failed\n", api_cmd);
		return VIS_ERR_GENERAL;
	}
	if (vis_factory_poll_done(ctx, max_retries))
		return VIS_ERR_GENERAL;

	vis_reg_read(ctx, res_reg, &val);
	fac[8] = val;
	return VIS_OK;
}

long vis_factory_set_factory_mode(struct vis_ctx *ctx, u32 fac[16])
{
	u32 val = 0;
	bool ok;

	switch (fac[0]) {
	case 0:
		ok = vis_reg_read(ctx, VIS_REG_CHIP_ID, &val);
		if (ok && (val & 0xfffff000U) == 0x72335000U) {
			fac[3] = 1;
			return VIS_OK;
		}
		fac[3] = 0;
		return ok ? VIS_ERR_INVAL : VIS_ERR_GENERAL;

	case 3:
		return vis_factory_mode_ic_crc(ctx, fac);

	case 4:
		if (vis_api_write(ctx, 0x0f300000U))
			return VIS_ERR_GENERAL;
		return vis_factory_poll_done(ctx, 10);

	case 7:
		if (fac[1] == 1) {
			ctx->te_source = 1;
			ctx->factory_mode = (u8)fac[2];
		} else {
			ctx->te_source = 0;
			ctx->factory_mode = 0;
		}
		return VIS_OK;

	case 10:
		if (vis_reg_poll(ctx, VIS_REG_USECASE_SYS,
				 0x5a210000U, 0xff3f0000U, 500))
			dev_warn(&ctx->spi->dev,
				 "VIS factory DDIC: poll 0x%08x timeout, continuing\n",
				 VIS_REG_USECASE_SYS);
		vis_reg_write(ctx, VIS_REG_FACTORY_PARAM0, fac[15]);
		if (vis_api_write_noclean(ctx, 0x0f300701U))
			return VIS_ERR_GENERAL;
		if (vis_factory_poll_done(ctx, 150))
			return VIS_ERR_GENERAL;
		vis_reg_read(ctx, VIS_REG_FACTORY_DDIC, &val);
		return val ? VIS_ERR_DDIC : VIS_OK;

	case 11:
		if (vis_reg_poll(ctx, VIS_REG_FACTORY_RX_DONE, 0x1U, 0xfU, 500))
			return VIS_ERR_GENERAL;
		if (vis_reg_poll(ctx, VIS_REG_FACTORY_RX_RES, 0x0U, 0xffffU, 500))
			return VIS_ERR_GENERAL;
		return VIS_OK;

	default:
		return VIS_OK;
	}
}
