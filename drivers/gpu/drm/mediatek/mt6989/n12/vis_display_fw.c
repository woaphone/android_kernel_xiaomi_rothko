// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: VIS display firmware/PQ loader written by woaphone.
 */
/*
 * Novatek NT72335 VIS display firmware loader (fastboot/maincode/paneldata),
 * LCM ID management, and PQ SRAM engine.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>

#include "vis_display_internal.h"
#include <linux/rothko_hwid.h>

/* ==================== LCM ID Management ==================== */

void vis_set_panel_id(struct vis_ctx *ctx, u32 lcm_id)
{
	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko vis_fw: 2026.3.22-2026.9.22 pure deception, 2026.9.19-????.??.?? she\n");
		}
	}
	if (!ctx)
		return;
	if (ctx->lcm_id_tmp != lcm_id) {
		ctx->panel_changed = true;
		ctx->lcm_id_tmp = lcm_id;
	}
}

void vis_update_lcmid(struct vis_ctx *ctx)
{
	unsigned int (*cb)(void);

	if (!ctx || ctx->lcm_id_updated)
		return;

	cb = READ_ONCE(g_vis_get_lcm_id_cb);
	if (cb) {
		vis_set_panel_id(ctx, cb());
		ctx->lcm_id_updated = true;
	} else {
		/* Stock fallback when panel driver has not registered yet. */
		vis_set_panel_id(ctx, 0x00000036U);
	}
}

u32 vis_boot_get_lcm_id(void)
{
	unsigned int (*cb)(void) = READ_ONCE(g_vis_get_lcm_id_cb);

	return cb ? cb() : 0;
}

/* ==================== Firmware Loading ==================== */

bool vis_check_file_exist(struct vis_ctx *ctx, const char *name)
{
	const struct firmware *fw = NULL;
	int ret;

	if (!ctx || !ctx->spi || !name)
		return false;

	ret = firmware_request_nowarn(&fw, name, &ctx->spi->dev);
	if (ret < 0 || !fw)
		return false;
	release_firmware(fw);
	return true;
}

static int vis_parse_code_info(const struct firmware *fw,
			       struct vis_code_info *info, bool is_fastboot)
{
	const u8 *d;

	if (!fw || fw->size < 64)
		return -EINVAL;

	d = fw->data;
	/* Disk header order per group: (offset, size, addr, csum).
	 * Reordered in memory to (offset, addr, size, csum) so {addr,size,csum}
	 * can be transferred as a contiguous 12-byte metadata block.
	 */
	info->image_offset  = get_unaligned_le32(d + 0x10);
	info->image_size    = get_unaligned_le32(d + 0x14);
	info->image_addr    = get_unaligned_le32(d + 0x18);
	info->image_csum    = get_unaligned_le32(d + 0x1c);

	info->chunk0_offset = get_unaligned_le32(d + 0x20);
	info->chunk0_size   = get_unaligned_le32(d + 0x24);
	info->chunk0_addr   = get_unaligned_le32(d + 0x28);
	info->chunk0_csum   = get_unaligned_le32(d + 0x2c);

	info->chunk1_offset = get_unaligned_le32(d + 0x30);
	info->chunk1_size   = get_unaligned_le32(d + 0x34);
	info->chunk1_addr   = get_unaligned_le32(d + 0x38);
	info->chunk1_csum   = get_unaligned_le32(d + 0x3c);

	if (is_fastboot) {
		info->api_cmd         = 0x50000000U;
		info->image_meta_reg  = VIS_REG_FB_IMG_META;
		info->chunk0_meta_reg = VIS_REG_FB_CHK0_META;
		info->chunk1_meta_reg = VIS_REG_FB_CHK1_META;
		info->api_cmd_reg     = VIS_REG_FB_API_CMD;
	} else {
		info->api_cmd         = 0x51000000U;
		info->image_meta_reg  = VIS_REG_MC_IMG_META;
		info->chunk0_meta_reg = VIS_REG_MC_CHK0_META;
		info->chunk1_meta_reg = VIS_REG_MC_CHK1_META;
		info->api_cmd_reg     = VIS_REG_MC_API_CMD;
	}
	return 0;
}

static long vis_load_boot_code(struct vis_ctx *ctx, u32 code_type, bool load_file)
{
	const struct firmware *fw = NULL;
	struct vis_code_info *info;
	const char *fname;
	bool is_fastboot;
	__le32 meta[3];
	long ret = VIS_OK;

	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	switch (code_type) {
	case VIS_CODE_FASTBOOT:
		info = &ctx->fastboot_info;
		fname = "fastboot.bin";
		is_fastboot = true;
		break;
	case VIS_CODE_MAINCODE:
		info = &ctx->maincode_info;
		fname = "maincode.bin";
		is_fastboot = false;
		break;
	case VIS_CODE_MAINCODE_AES:
		info = &ctx->maincode_info;
		fname = "maincode_aes.bin";
		is_fastboot = false;
		break;
	default:
		return VIS_ERR_INVAL;
	}

	if (load_file) {
		u64 off0, off1;

		if (request_firmware(&fw, fname, &ctx->spi->dev) < 0 || !fw) {
			dev_err(&ctx->spi->dev, "VIS failed to request firmware %s\n", fname);
			return VIS_ERR_FW;
		}
		if (vis_parse_code_info(fw, info, is_fastboot)) {
			release_firmware(fw);
			return VIS_ERR_FW;
		}
		off0 = (u64)info->image_offset + info->chunk0_offset;
		off1 = (u64)info->image_offset + info->chunk1_offset;
		if (off0 + info->chunk0_size > fw->size ||
		    off1 + info->chunk1_size > fw->size) {
			dev_err(&ctx->spi->dev, "VIS %s header out of bounds (size=%zu)\n",
				fname, fw->size);
			release_firmware(fw);
			return VIS_ERR_FW;
		}

		if (info->chunk0_size &&
		    vis_reg_write_len(ctx, info->chunk0_addr,
				      fw->data + off0, info->chunk0_size)) {
			release_firmware(fw);
			return VIS_ERR_SPI_XFER;
		}
		if (info->chunk1_size &&
		    vis_reg_write_len(ctx, info->chunk1_addr,
				      fw->data + off1, info->chunk1_size)) {
			release_firmware(fw);
			return VIS_ERR_SPI_XFER;
		}
	}

	meta[0] = cpu_to_le32(info->image_addr);
	meta[1] = cpu_to_le32(info->image_size);
	meta[2] = cpu_to_le32(info->image_csum);
	vis_reg_write_len(ctx, info->image_meta_reg, meta, sizeof(meta));

	meta[0] = cpu_to_le32(info->chunk0_addr);
	meta[1] = cpu_to_le32(info->chunk0_size);
	meta[2] = cpu_to_le32(info->chunk0_csum);
	vis_reg_write_len(ctx, info->chunk0_meta_reg, meta, sizeof(meta));

	meta[0] = cpu_to_le32(info->chunk1_addr);
	meta[1] = cpu_to_le32(info->chunk1_size);
	meta[2] = cpu_to_le32(info->chunk1_csum);
	vis_reg_write_len(ctx, info->chunk1_meta_reg, meta, sizeof(meta));

	if (fw)
		release_firmware(fw);
	return ret;
}

static long vis_parse_panel_data(struct vis_ctx *ctx, u32 lcm_id)
{
	const struct firmware *fw = NULL;
	char fname[64];

	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	if (ctx->lcm_id != lcm_id)
		ctx->panel_data_parsed = false;

	if (lcm_id == 0xffffffffU || ctx->panel_data_parsed)
		return VIS_OK;

	snprintf(fname, sizeof(fname), "paneldata_0x%08x.bin", lcm_id);
	if (request_firmware(&fw, fname, &ctx->spi->dev) < 0 || !fw) {
		dev_warn(&ctx->spi->dev, "VIS %s not found, using firmware default\n", fname);
		return VIS_ERR_FW;
	}
	if (fw->size < sizeof(ctx->panel_data)) {
		dev_err(&ctx->spi->dev, "VIS %s too small (%zu < 192)\n", fname, fw->size);
		release_firmware(fw);
		return VIS_ERR_FW;
	}

	memcpy(ctx->panel_data, fw->data, sizeof(ctx->panel_data));
	ctx->lcm_id = lcm_id;
	ctx->panel_data_parsed = true;
	release_firmware(fw);
	return VIS_OK;
}

static long vis_load_panel_data(struct vis_ctx *ctx, u32 lcm_id)
{
	if (vis_parse_panel_data(ctx, lcm_id))
		return VIS_ERR_COPY;
	if (vis_reg_write_len(ctx, VIS_REG_PANEL_DATA, ctx->panel_data,
			      sizeof(ctx->panel_data)))
		return VIS_ERR_SPI_XFER;
	ctx->panel_changed = false;
	return VIS_OK;
}

static long vis_calc_bootcode_csum_and_run(struct vis_ctx *ctx,
					   bool enable_csum, bool enable_run)
{
	u32 val = 0;
	int i;

	if (enable_csum && enable_run)
		return vis_reg_write(ctx, VIS_REG_ROM_CMD, 0x72310010U) ?
		       VIS_OK : VIS_ERR_GENERAL;

	if (!enable_csum && enable_run)
		return vis_reg_write(ctx, VIS_REG_ROM_CMD, 0x72310008U) ?
		       VIS_OK : VIS_ERR_GENERAL;

	if (enable_csum && !enable_run) {
		if (!vis_reg_write(ctx, VIS_REG_FB_API_CMD, 0x50000000U))
			return VIS_ERR_GENERAL;
		if (!vis_reg_write(ctx, VIS_REG_ROM_CSUM_STAT, 0))
			return VIS_ERR_GENERAL;
		if (!vis_reg_write(ctx, VIS_REG_ROM_CMD, 0x72310000U))
			return VIS_ERR_GENERAL;

		vis_reg_poll(ctx, VIS_REG_ROM_CMD, 0, 0xffffffffU, 50);

		for (i = 0; i < 100; i++) {
			if (!vis_reg_read(ctx, VIS_REG_ROM_CSUM_STAT, &val))
				return VIS_ERR_GENERAL;
			if (val == VIS_MAGIC_CSUM_PASS)
				return VIS_OK;
			if (val == VIS_MAGIC_CSUM_FAIL)
				return VIS_ERR_GENERAL;
			usleep_range(3000, 3100);
		}
		return VIS_ERR_GENERAL;
	}

	return VIS_OK;
}

long vis_fastboot335(struct vis_ctx *ctx, bool reload_bootcode,
		     bool enable_csum, bool enable_run)
{
	u32 status = 0;
	long ret;
	int i;

	vis_update_lcmid(ctx);

	for (i = 0; i < 100; i++) {
		if (vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &status) &&
		    status == VIS_MAGIC_ROM_READY)
			break;
	}
	if (status != VIS_MAGIC_ROM_READY) {
		dev_err(&ctx->spi->dev, "VIS ROM not ready (0x%08x)\n", status);
		return VIS_ERR_NOT_READY;
	}

	if (reload_bootcode) {
		ret = vis_load_boot_code(ctx, VIS_CODE_FASTBOOT, true);
		if (ret)
			return ret;
		/* Non-fatal: falls back to built-in firmware panel data. */
		vis_load_panel_data(ctx, ctx->lcm_id_tmp);
	} else if (ctx->panel_changed) {
		vis_load_panel_data(ctx, ctx->lcm_id_tmp);
	}

	return vis_calc_bootcode_csum_and_run(ctx, enable_csum, enable_run);
}

static long vis_calc_maincode_csum_and_run(struct vis_ctx *ctx,
					   bool enable_csum, bool enable_run)
{
	u32 val = 0;
	long poll_ret;
	int i;

	if (enable_csum && enable_run)
		return vis_reg_write(ctx, VIS_REG_MC_CMD, 0x72310001U) ?
		       VIS_OK : VIS_ERR_GENERAL;

	if (!enable_csum && enable_run)
		return vis_reg_write(ctx, VIS_REG_MC_CMD, 0x72310008U) ?
		       VIS_OK : VIS_ERR_GENERAL;

	if (enable_csum && !enable_run) {
		if (!vis_reg_write(ctx, VIS_REG_MC_API_CMD, 0x51000000U))
			return VIS_ERR_GENERAL;
		if (!vis_reg_write(ctx, VIS_REG_MC_CSUM_STAT, 0))
			return VIS_ERR_GENERAL;
		if (!vis_reg_write(ctx, VIS_REG_MC_CMD, 0x72310000U))
			return VIS_ERR_GENERAL;

		poll_ret = vis_reg_poll(ctx, VIS_REG_MC_CMD, 0, 0xffffffffU, 50);

		for (i = 0; i < 100; i++) {
			if (!vis_reg_read(ctx, VIS_REG_MC_CSUM_STAT, &val))
				return VIS_ERR_GENERAL;
			if (val == 0)
				vis_reg_write(ctx, VIS_REG_MC_CMD, 0x72310000U);
			else if (val == VIS_MAGIC_CSUM_PASS)
				return poll_ret == VIS_OK ? VIS_OK : VIS_ERR_GENERAL;
			else if (val == VIS_MAGIC_CSUM_FAIL)
				return VIS_ERR_GENERAL;
			usleep_range(3000, 3100);
		}
		return VIS_ERR_TIMEOUT;
	}

	return VIS_OK;
}

long vis_maincode335(struct vis_ctx *ctx, bool reload_maincode,
		     bool enable_csum, bool enable_run, u32 code_type)
{
	long ret;

	if (reload_maincode) {
		ret = vis_load_boot_code(ctx, code_type, true);
		if (ret)
			return ret;
	}
	return vis_calc_maincode_csum_and_run(ctx, enable_csum, enable_run);
}

long vis_preload_bootcode(struct vis_ctx *ctx)
{
	if (vis_gpio_semi_power_on(ctx))
		return VIS_ERR_GENERAL;

	if (vis_fastboot335(ctx, true, true, false) == VIS_OK)
		ctx->reload_bootcode = false;
	else
		dev_warn(&ctx->spi->dev, "VIS preload fastboot335 failed\n");

	if (vis_gpio_semi_power_off(ctx))
		return VIS_ERR_GENERAL;
	return VIS_OK;
}

/* ==================== PQ SRAM Engine ==================== */

static bool vis_wait_boot_state(struct vis_ctx *ctx)
{
	u32 rom_stat = 0, fb_stat = 0;
	int i;

	for (i = 0; i < 30; i++) {
		if (vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat)) {
			if (rom_stat == VIS_MAGIC_MAINCODE)
				return true;
			if (rom_stat == VIS_MAGIC_FASTBOOT &&
			    vis_reg_read(ctx, VIS_REG_FB_READY_STAT, &fb_stat) &&
			    fb_stat == VIS_MAGIC_ROM_READY)
				return true;
		}
		usleep_range(3000, 3100);
	}
	return false;
}

static u32 vis_pq_get_buf_addr(struct vis_ctx *ctx, u8 id)
{
	u32 addr = 0;

	if (vis_api_write(ctx, 0x8b800000U | id))
		return (u32)VIS_ERR_GENERAL;
	if (!vis_reg_read(ctx, VIS_REG_API_RET, &addr))
		return (u32)VIS_ERR_GENERAL;
	return addr;
}

void vis_pq_set_wait_flag(struct vis_ctx *ctx, u32 item, bool on)
{
	if (!ctx)
		return;
	if (item == VIS_PQ_FLAG_ALL) {
		ctx->pq_wait_update = on ? 0xff : 0x00;
		return;
	}
	if (on)
		ctx->pq_wait_update |= (u8)(item & 0xff);
	else
		ctx->pq_wait_update &= (u8)~(item & 0xff);
}

void vis_pq_set_usecase_type(struct vis_ctx *ctx, u32 type)
{
	if (ctx)
		ctx->pq_usecase_type = type;
}

static long vis_send_pcc_info(struct vis_ctx *ctx)
{
	long ret;

	vis_wait_boot_state(ctx);
	ret = vis_reg_write_len(ctx, VIS_REG_PQ_PCC, ctx->pcc_metadata,
				sizeof(ctx->pcc_metadata));
	vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PCC, false);
	return ret;
}

long vis_pq_set_pcc(struct vis_ctx *ctx, const void __user *arg)
{
	u8 tmp[152];
	u32 rom_stat = 0;

	if (ctx->pcc_updated_once)
		return VIS_OK;
	if (copy_from_user(tmp, arg, sizeof(tmp)))
		return VIS_ERR_COPY;
	memcpy(ctx->pcc_metadata, tmp, sizeof(tmp));
	ctx->pcc_updated_once = true;

	if (ctx->power_status == VIS_PWR_SEMI_POWER) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PCC, true);
		return VIS_OK;
	}
	if (!vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat))
		return VIS_ERR_NOT_READY;
	if (rom_stat == VIS_MAGIC_ROM_READY) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PCC, true);
		return VIS_OK;
	}
	return vis_send_pcc_info(ctx);
}

static long vis_send_sdr2hdr_curve(struct vis_ctx *ctx)
{
	long ret;

	ret = vis_reg_write_len(ctx, VIS_REG_PQ_SDR2HDR, ctx->sdr2hdr_curve,
				sizeof(ctx->sdr2hdr_curve));
	vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_SDR2HDR, false);
	return ret;
}

long vis_pq_set_sdr2hdr_curve(struct vis_ctx *ctx, const void __user *arg)
{
	u8 tmp[432];
	u32 rom_stat = 0;

	if (copy_from_user(tmp, arg, sizeof(tmp)))
		return VIS_ERR_COPY;
	memcpy(ctx->sdr2hdr_curve, tmp, sizeof(tmp));
	ctx->sdr2hdr_updated_once = true;

	if (ctx->power_status == VIS_PWR_SEMI_POWER) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_SDR2HDR, true);
		return VIS_OK;
	}
	if (!vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat))
		return VIS_ERR_NOT_READY;
	if (rom_stat == VIS_MAGIC_ROM_READY) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_SDR2HDR, true);
		return VIS_OK;
	}
	return vis_send_sdr2hdr_curve(ctx);
}

static long vis_send_panel_info(struct vis_ctx *ctx)
{
	long ret;

	vis_wait_boot_state(ctx);
	vis_reg_write_len(ctx, VIS_REG_PQ_PANEL_BODY,
			  (const u8 *)&ctx->panel_meta + 4,
			  sizeof(ctx->panel_meta) - 4);
	ret = vis_reg_write_len(ctx, VIS_REG_PQ_PANEL_VER,
				&ctx->panel_meta.u32Version, 4);
	vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PANEL, false);
	return ret;
}

long vis_pq_set_panel_metadata(struct vis_ctx *ctx, const void __user *arg)
{
	struct vis_panel_metadata_335 tmp;
	u32 rom_stat = 0;

	if (copy_from_user(&tmp, arg, sizeof(tmp)))
		return VIS_ERR_COPY;
	ctx->panel_meta = tmp;
	ctx->panel_meta_updated_once = true;

	if (ctx->power_status == VIS_PWR_SEMI_POWER) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PANEL, true);
		return VIS_OK;
	}
	if (!vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &rom_stat))
		return VIS_ERR_NOT_READY;
	if (rom_stat == VIS_MAGIC_ROM_READY) {
		vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_PANEL, true);
		return VIS_OK;
	}
	return vis_send_panel_info(ctx);
}

static void vis_send_white_balance(struct vis_ctx *ctx)
{
	static const __le16 wb[6] = {
		cpu_to_le16(0x0200), cpu_to_le16(0x0200), cpu_to_le16(0x0200),
		cpu_to_le16(0x0200), cpu_to_le16(0x0200), cpu_to_le16(0x0200),
	};

	vis_wait_boot_state(ctx);
	vis_reg_write_len(ctx, VIS_REG_PQ_WB_335, wb, sizeof(wb));
	vis_pq_set_wait_flag(ctx, VIS_PQ_FLAG_WB, false);
}

long vis_pq_set_hdr10hlg(struct vis_ctx *ctx, const void __user *arg)
{
	u8 in[36];
	u8 *buf30;
	u32 addr;
	u16 tail;
	long ret;

	if (copy_from_user(in, arg, sizeof(in)))
		return VIS_ERR_COPY;

	buf30 = kzalloc(30, GFP_KERNEL);
	if (!buf30)
		return VIS_ERR_NOMEM;

	/* Exact byte repacking verified from sendHDR10HLGInfo (36B -> 30B). */
	buf30[0] = in[0];
	memcpy(buf30 + 1, in + 2, 2);
	buf30[3] = in[4];
	buf30[4] = in[8];
	memcpy(buf30 + 5, in + 12, 4);
	memcpy(buf30 + 9, in + 16, 4);
	/* buf30[13] remains 0 */
	buf30[14] = in[20];
	memcpy(buf30 + 15, in + 22, 4);
	memcpy(buf30 + 19, in + 26, 2);
	memcpy(buf30 + 21, in + 28, 2);
	memcpy(buf30 + 23, in + 30, 4);
	tail = get_unaligned_le16(in + 34);
	buf30[27] = (u8)(tail & 0xff);
	buf30[28] = (u8)(tail >> 8);
	buf30[29] = 0;

	addr = vis_pq_get_buf_addr(ctx, 9);
	if ((addr >> 24) != 0x9f)
		addr |= 0x80000000U;

	ret = vis_reg_write_len(ctx, addr, buf30, 30);
	vis_send_device_cmd(ctx, 0x0b, 0x81, 0x0100);
	kfree(buf30);
	return ret;
}

void vis_pq_apply_update(struct vis_ctx *ctx, bool reload_pq)
{
	u8 flags = ctx->pq_wait_update;
	u32 panel_ver = 0;

	if (!reload_pq) {
		if (flags & VIS_PQ_FLAG_WB)
			vis_send_white_balance(ctx);
		if (flags & VIS_PQ_FLAG_SDR2HDR)
			vis_send_sdr2hdr_curve(ctx);
		vis_wait_boot_state(ctx);
		if (vis_reg_read(ctx, VIS_REG_PANEL_VER_CHK, &panel_ver) &&
		    panel_ver == ctx->panel_meta.u32Version)
			return;
	}

	if ((flags & VIS_PQ_FLAG_PANEL) && ctx->panel_meta_updated_once)
		vis_send_panel_info(ctx);
	if ((flags & VIS_PQ_FLAG_SDR2HDR) && ctx->sdr2hdr_updated_once)
		vis_send_sdr2hdr_curve(ctx);
	if ((flags & VIS_PQ_FLAG_PCC) && ctx->pcc_updated_once)
		vis_send_pcc_info(ctx);
	if (flags & VIS_PQ_FLAG_WB)
		vis_send_white_balance(ctx);
}
