// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rothko (Redmi K70 Ultra / MT6989) mi_display procfs/debugfs/sysfs support.
 *
 * Stock Xiaomi/MTK mediatek-drm exposes /proc/mi_display and a sysfs
 * mipi_rw attribute.  This port restores the mi_display directory with:
 *   /proc/mi_display/mipi_rw_prim     raw DSI write/read (stock format)
 *   /proc/mi_display/mipi_rw_sec      secondary DSI alias (ENODEV if absent)
 *   /proc/mi_display/mipi_batch_prim  multiple packets in one CMDQ batch
 *   /proc/mi_display/mipi_batch_sec   secondary batch alias
 *   /proc/mi_display/status           DRM/DSI/TE/mmclk summary
 *   /proc/mi_display/panel_info       active panel params summary
 *   /proc/mi_display/te_stat          measured TE intervals (write to reset)
 *   /proc/mi_display/usage            help text
 * The same status/te_stat/raw nodes are mirrored in debugfs and the panel
 * sysfs device exposes mipi_rw, mi_status and te_stat attributes.
 *
 * mipi_rw format (compatible with stock mi_dsi_panel_write_mipi_reg):
 *   <rw> <read_size> <hex byte> [hex byte ...]
 *   rw = 0 : write one MIPI packet; bytes[0] is DCS/generic command,
 *            bytes[1..] are parameters (up to 128 parameter bytes).
 *   rw != 0: DCS read; read_size is 1..0x50; register address is bytes[7]
 *            when at least 8 bytes are provided (stock layout), otherwise
 *            bytes[0] (short form "1 <len> <reg>").
 *
 * mipi_batch format:
 *   one packet per line (or ';'-separated):
 *   <hex cmd> <hex param> [hex param ...]
 *   All packets are queued in one CMDQ batch (max 20 packets per write).
 */

#include <linux/atomic.h>
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/kstrtox.h>
#include <linux/list.h>
#include <linux/minmax.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <drm/drm_crtc.h>
#include <drm/drm_device.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <video/mipi_display.h>

#include "mi_disp_ddic.h"
#include "mtk_drm_drv.h"
#include "mtk_panel_ext.h"
#include "mtk_dsi.h"
#include "mtk_disp_pmqos.h"
#include "mtk_debug.h"
#include "rothko_mi_display.h"

#define ROTHKO_MI_RW_MAX_BYTES	129U	/* 1 command + 128 params */
#define ROTHKO_MI_RW_MAX_READ	0x50U	/* stock limit: must be < 0x51 */
#define ROTHKO_MI_RX_CHUNK	10U	/* RT_MAX_NUM in mtk_panel_ext.h */
#define ROTHKO_MI_BATCH_MAX	MAX_TX_CMD_NUM
#define ROTHKO_MI_RESULT_MAX	512U
#define ROTHKO_MI_INPUT_MAX	4096U

struct rothko_mi_packet {
	u8 data[ROTHKO_MI_RW_MAX_BYTES];
	u8 len;
};

static DEFINE_MUTEX(rothko_mi_display_lock);
static DEFINE_MUTEX(rothko_mi_drm_lock);
static char rothko_mi_display_result[ROTHKO_MI_RESULT_MAX] = "no operation yet\n";
static struct drm_device *rothko_mi_drm;
static struct proc_dir_entry *rothko_mi_proc_root;
#if IS_ENABLED(CONFIG_DEBUG_FS)
static struct dentry *rothko_mi_debugfs_root;
#endif

static bool rothko_mi_is_blank(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char *rothko_mi_next_token(char **cursor)
{
	char *p = *cursor;
	char *start;

	while (*p && rothko_mi_is_blank(*p))
		p++;
	if (!*p) {
		*cursor = p;
		return NULL;
	}
	start = p;
	while (*p && !rothko_mi_is_blank(*p))
		p++;
	if (*p) {
		*p = '\0';
		p++;
	}
	*cursor = p;
	return start;
}

static char *rothko_mi_next_line(char **cursor)
{
	char *p = *cursor;
	char *start;

	while (*p && (rothko_mi_is_blank(*p) || *p == ';'))
		p++;
	if (!*p) {
		*cursor = p;
		return NULL;
	}
	start = p;
	while (*p && *p != '\n' && *p != '\r' && *p != ';')
		p++;
	if (*p) {
		*p = '\0';
		p++;
	}
	*cursor = p;
	return start;
}

static int rothko_mi_parse_hex_byte(char *token, u8 *value)
{
	if (!token || !*token)
		return -EINVAL;
	return kstrtou8(token, 16, value);
}

static u8 rothko_mi_packet_type(u8 command, size_t len)
{
	if (command <= 0xaf) {
		if (len == 1)
			return MIPI_DSI_DCS_SHORT_WRITE;
		if (len == 2)
			return MIPI_DSI_DCS_SHORT_WRITE_PARAM;
		return MIPI_DSI_DCS_LONG_WRITE;
	}
	if (len == 1)
		return MIPI_DSI_GENERIC_SHORT_WRITE_1_PARAM;
	if (len == 2)
		return MIPI_DSI_GENERIC_SHORT_WRITE_2_PARAM;
	return MIPI_DSI_GENERIC_LONG_WRITE;
}

static bool rothko_mi_secondary_present(void)
{
	struct drm_device *drm;
	struct mtk_drm_private *priv;
	bool present = false;

	mutex_lock(&rothko_mi_drm_lock);
	drm = rothko_mi_drm;
	if (drm && drm->dev_private) {
		priv = drm->dev_private;
		present = priv->ddp_comp[DDP_COMPONENT_DSI1] != NULL;
	}
	mutex_unlock(&rothko_mi_drm_lock);
	return present;
}

static int rothko_mi_send_packets(struct rothko_mi_packet *packets,
				  unsigned int count)
{
	struct mtk_ddic_dsi_msg msg = {};
	unsigned int i;

	if (!packets || !count || count > ROTHKO_MI_BATCH_MAX)
		return -EINVAL;

	msg.channel = 0;
	msg.flags = 0;
	msg.tx_cmd_num = count;
	for (i = 0; i < count; i++) {
		msg.type[i] = rothko_mi_packet_type(packets[i].data[0],
						    packets[i].len);
		msg.tx_len[i] = packets[i].len;
		msg.tx_buf[i] = packets[i].data;
	}
	return mtk_ddic_dsi_send_cmd(&msg, true);
}

static int rothko_mi_exec_rw(char *input, char *result, size_t result_size)
{
	char *cursor = input;
	char *token;
	unsigned int rw, read_size;
	u8 bytes[ROTHKO_MI_RW_MAX_BYTES];
	unsigned int nbytes = 0;
	int ret;

	token = rothko_mi_next_token(&cursor);
	if (!token || kstrtouint(token, 0, &rw))
		return -EINVAL;
	token = rothko_mi_next_token(&cursor);
	if (!token || kstrtouint(token, 0, &read_size))
		return -EINVAL;

	while ((token = rothko_mi_next_token(&cursor))) {
		if (nbytes >= ROTHKO_MI_RW_MAX_BYTES)
			return -EINVAL;
		if (rothko_mi_parse_hex_byte(token, &bytes[nbytes]))
			return -EINVAL;
		nbytes++;
	}

	if (!rw) {
		struct rothko_mi_packet pkt = {};

		if (!nbytes)
			return -EINVAL;
		memcpy(pkt.data, bytes, nbytes);
		pkt.len = (u8)nbytes;
		ret = rothko_mi_send_packets(&pkt, 1);
		if (!ret)
			scnprintf(result, result_size,
				  "write ok: %u byte(s) type=0x%02x\n",
				  nbytes, rothko_mi_packet_type(pkt.data[0],
								pkt.len));
		else
			scnprintf(result, result_size, "write error: %d\n", ret);
		return ret;
	}

	if (!read_size || read_size > ROTHKO_MI_RW_MAX_READ)
		return -EINVAL;

	{
		u8 reg;
		u8 rx[ROTHKO_MI_RW_MAX_READ] = {};
		unsigned int off = 0;
		size_t pos;

		if (nbytes >= 8)
			reg = bytes[7];
		else if (nbytes >= 1)
			reg = bytes[0];
		else
			return -EINVAL;

		while (off < read_size) {
			unsigned int chunk = min_t(unsigned int, read_size - off,
						   ROTHKO_MI_RX_CHUNK);
			u8 tx[1];
			struct mtk_ddic_dsi_msg msg = {};

			if ((unsigned int)reg + off > 0xff) {
				ret = -EINVAL;
				break;
			}
			tx[0] = (u8)(reg + off);
			msg.channel = 0;
			msg.flags = 0;
			msg.tx_cmd_num = 1;
			msg.type[0] = MIPI_DSI_DCS_READ;
			msg.tx_buf[0] = tx;
			msg.tx_len[0] = 1;
			msg.rx_cmd_num = 1;
			msg.rx_buf[0] = rx + off;
			msg.rx_len[0] = chunk;
			ret = mtk_ddic_dsi_read_cmd(&msg);
			if (ret)
				break;
			off += chunk;
		}

		if (ret) {
			scnprintf(result, result_size,
				  "read error: %d (reg=0x%02x len=%u)\n",
				  ret, reg, read_size);
			return ret;
		}

		pos = (size_t)scnprintf(result, result_size,
					"read reg=0x%02x len=%u:", reg, off);
		for (unsigned int i = 0; i < off; i++) {
			if (pos + 4 >= result_size)
				break;
			pos += (size_t)scnprintf(result + pos, result_size - pos,
						 " %02x", rx[i]);
		}
		if (pos < result_size)
			scnprintf(result + pos, result_size - pos, "\n");
	}
	return 0;
}

static int rothko_mi_exec_batch(char *input, char *result, size_t result_size)
{
	struct rothko_mi_packet *packets;
	char *cursor = input;
	unsigned int count = 0;
	int ret;

	packets = kcalloc(ROTHKO_MI_BATCH_MAX, sizeof(*packets), GFP_KERNEL);
	if (!packets)
		return -ENOMEM;

	for (;;) {
		char *line = rothko_mi_next_line(&cursor);
		char *p;
		char *token;
		struct rothko_mi_packet *pkt;

		if (!line)
			break;
		p = line;
		token = rothko_mi_next_token(&p);
		if (!token)
			continue;
		if (count >= ROTHKO_MI_BATCH_MAX) {
			ret = -E2BIG;
			goto out;
		}
		pkt = &packets[count];
		if (rothko_mi_parse_hex_byte(token, &pkt->data[0])) {
			ret = -EINVAL;
			goto out;
		}
		pkt->len = 1;
		while ((token = rothko_mi_next_token(&p))) {
			if (pkt->len >= ROTHKO_MI_RW_MAX_BYTES) {
				ret = -EINVAL;
				goto out;
			}
			if (rothko_mi_parse_hex_byte(token,
						    &pkt->data[pkt->len])) {
				ret = -EINVAL;
				goto out;
			}
			pkt->len++;
		}
		count++;
	}

	if (!count) {
		ret = -EINVAL;
		goto out;
	}

	ret = rothko_mi_send_packets(packets, count);
	if (!ret)
		scnprintf(result, result_size, "batch ok: %u command(s)\n",
			  count);
	else
		scnprintf(result, result_size, "batch error: %d\n", ret);
out:
	kfree(packets);
	return ret;
}

static void rothko_mi_reset_te_stat(void)
{
	unsigned long flags;

	spin_lock_irqsave(&lcm_fps_ctx[0].lock, flags);
	lcm_fps_ctx[0].head_idx = 0;
	lcm_fps_ctx[0].num = 0;
	lcm_fps_ctx[0].last_ns = 0;
	lcm_fps_ctx[0].fps = 0;
	memset(lcm_fps_ctx[0].array, 0, sizeof(lcm_fps_ctx[0].array));
	atomic_set(&lcm_fps_ctx[0].skip_update, 0);
	spin_unlock_irqrestore(&lcm_fps_ctx[0].lock, flags);
}

static void rothko_mi_fill_te_stat(char *buf, size_t size)
{
	unsigned long flags;
	unsigned long long samples[LCM_FPS_ARRAY_SIZE];
	unsigned long long last_ns, cached_fps, sum = 0;
	unsigned long long min_ns = ~0ULL, max_ns = 0, avg_ns = 0;
	unsigned int num, head, dsi_mode, skip_update;
	unsigned int i;
	size_t len = 0;

	if (!atomic_read(&lcm_fps_ctx[0].is_inited)) {
		scnprintf(buf, size, "te_stat: lcm_fps_ctx[0] not initialized\n");
		return;
	}

	memset(samples, 0, sizeof(samples));
	spin_lock_irqsave(&lcm_fps_ctx[0].lock, flags);
	dsi_mode = lcm_fps_ctx[0].dsi_mode;
	num = min_t(unsigned int, lcm_fps_ctx[0].num, LCM_FPS_ARRAY_SIZE);
	head = lcm_fps_ctx[0].head_idx % LCM_FPS_ARRAY_SIZE;
	cached_fps = lcm_fps_ctx[0].fps;
	skip_update = atomic_read(&lcm_fps_ctx[0].skip_update);
	last_ns = lcm_fps_ctx[0].last_ns;
	for (i = 0; i < num; i++)
		samples[i] = lcm_fps_ctx[0].array[(head + i) %
						 LCM_FPS_ARRAY_SIZE];
	spin_unlock_irqrestore(&lcm_fps_ctx[0].lock, flags);

	len += (size_t)scnprintf(buf + len, size - len,
		"te_stat: inited=1 dsi_mode=%u samples=%u cached_fps=%llu skip_update=%u last_ns=%llu\n",
		dsi_mode, num, cached_fps, skip_update, last_ns);

	for (i = 0; i < num; i++) {
		sum += samples[i];
		min_ns = min(min_ns, samples[i]);
		max_ns = max(max_ns, samples[i]);
	}

	if (num) {
		avg_ns = sum / num;
		len += (size_t)scnprintf(buf + len, size - len,
			"interval_ns: last=%llu min=%llu max=%llu avg=%llu\n",
			samples[num - 1], min_ns, max_ns, avg_ns);
		len += (size_t)scnprintf(buf + len, size - len,
			"te_fps: instant=%llu min_fps=%llu max_fps=%llu avg_fps=%llu\n",
			samples[num - 1] ? 1000000000ULL / samples[num - 1] : 0,
			max_ns ? 1000000000ULL / max_ns : 0,
			min_ns ? 1000000000ULL / min_ns : 0,
			avg_ns ? 1000000000ULL / avg_ns : 0);
		if (len < size)
			len += (size_t)scnprintf(buf + len, size - len,
						 "samples_ns:");
		for (i = 0; i < num; i++) {
			if (len + 24 >= size)
				break;
			len += (size_t)scnprintf(buf + len, size - len,
						 " %llu", samples[i]);
		}
		if (len < size)
			scnprintf(buf + len, size - len, "\n");
	}
}

static void rothko_mi_fill_panel_info(char *buf, size_t size)
{
	struct drm_device *drm;
	struct mtk_drm_private *priv;
	struct mtk_ddp_comp *comp;
	struct mtk_dsi *dsi;
	struct mtk_panel_ext *ext;
	size_t len = 0;

	mutex_lock(&rothko_mi_drm_lock);
	drm = rothko_mi_drm;
	if (!drm || !drm->dev_private) {
		scnprintf(buf, size, "panel_info: not bound\n");
		mutex_unlock(&rothko_mi_drm_lock);
		return;
	}
	priv = drm->dev_private;
	comp = priv->ddp_comp[DDP_COMPONENT_DSI0];
	if (!comp) {
		scnprintf(buf, size, "panel_info: dsi0 absent\n");
		mutex_unlock(&rothko_mi_drm_lock);
		return;
	}
	dsi = container_of(comp, struct mtk_dsi, ddp_comp);
	ext = dsi->ext;
	len += (size_t)scnprintf(buf + len, size - len,
		"panel_info: dev=%s\n",
		(dsi->panel && dsi->panel->dev) ?
			dev_name(dsi->panel->dev) : "unknown");
	len += (size_t)scnprintf(buf + len, size - len,
		"dsi0: data_rate=%u data_rate_khz=%u lanes=%u\n",
		dsi->data_rate, dsi->data_rate_khz, dsi->lanes);
	if (ext && ext->params) {
		const struct mtk_panel_params *p = ext->params;

		len += (size_t)scnprintf(buf + len, size - len,
			"params: pll_clk=%u data_rate=%u data_rate_khz=%u real_te_duration=%u lp_perline_en=%u cmd_null_pkt_en=%u cmd_null_pkt_len=%u\n",
			p->pll_clk, p->data_rate, p->data_rate_khz,
			p->real_te_duration, p->lp_perline_en,
			p->cmd_null_pkt_en, p->cmd_null_pkt_len);
		len += (size_t)scnprintf(buf + len, size - len,
			"dsc: enable=%u ver=%u bpc=%u bpp=%u slice_mode=%u chunk_size=%u pic=%ux%u\n",
			p->dsc_params.enable, p->dsc_params.ver,
			p->dsc_params.bit_per_channel,
			p->dsc_params.bit_per_pixel,
			p->dsc_params.slice_mode, p->dsc_params.chunk_size,
			p->dsc_params.pic_width, p->dsc_params.pic_height);
		len += (size_t)scnprintf(buf + len, size - len,
			"phy_timcon: lpx=%u hs_prpr=%u hs_zero=%u hs_trail=%u clk_zero=%u clk_trail=%u da_hs_exit=%u\n",
			p->phy_timcon.lpx, p->phy_timcon.hs_prpr,
			p->phy_timcon.hs_zero, p->phy_timcon.hs_trail,
			p->phy_timcon.clk_zero, p->phy_timcon.clk_trail,
			p->phy_timcon.da_hs_exit);
	} else {
		len += (size_t)scnprintf(buf + len, size - len,
					 "params: none\n");
	}
	mutex_unlock(&rothko_mi_drm_lock);
}

static void rothko_mi_fill_status(char *buf, size_t size)
{
	struct drm_device *drm;
	struct mtk_drm_private *priv;
	struct drm_crtc *crtc;
	unsigned long flags;
	unsigned int num, head, cached_fps, skip_update, dsi_mode;
	unsigned long long last_ns;
	size_t len = 0;
	int i;

	mutex_lock(&rothko_mi_drm_lock);
	drm = rothko_mi_drm;
	if (!drm || !drm->dev_private) {
		scnprintf(buf, size, "mi_display: not bound\n");
		mutex_unlock(&rothko_mi_drm_lock);
		return;
	}
	priv = drm->dev_private;
	len += (size_t)scnprintf(buf + len, size - len,
				 "mi_display: rothko 6.18.66\n");

	crtc = list_first_entry_or_null(&drm->mode_config.crtc_list,
					struct drm_crtc, head);
	if (crtc && crtc->state) {
		const struct drm_display_mode *m = &crtc->state->adjusted_mode;

		len += (size_t)scnprintf(buf + len, size - len,
			"crtc0 mode: %dx%d clock=%u vrefresh=%u htotal=%u vtotal=%u hfp=%u hbp=%u vfp=%u vbp=%u\n",
			m->hdisplay, m->vdisplay, m->clock,
			drm_mode_vrefresh(m), m->htotal, m->vtotal,
			m->hsync_start - m->hdisplay,
			m->htotal - m->hsync_end,
			m->vsync_start - m->vdisplay,
			m->vtotal - m->vsync_end);
	} else {
		len += (size_t)scnprintf(buf + len, size - len,
					 "crtc0 mode: unavailable\n");
	}

	spin_lock_irqsave(&lcm_fps_ctx[0].lock, flags);
	dsi_mode = lcm_fps_ctx[0].dsi_mode;
	num = min_t(unsigned int, lcm_fps_ctx[0].num, LCM_FPS_ARRAY_SIZE);
	head = lcm_fps_ctx[0].head_idx % LCM_FPS_ARRAY_SIZE;
	cached_fps = lcm_fps_ctx[0].fps;
	skip_update = atomic_read(&lcm_fps_ctx[0].skip_update);
	last_ns = lcm_fps_ctx[0].last_ns;
	spin_unlock_irqrestore(&lcm_fps_ctx[0].lock, flags);
	len += (size_t)scnprintf(buf + len, size - len,
		"lcm_fps_ctx[0]: dsi_mode=%u samples=%u head=%u fps=%u skip_update=%u last_ns=%llu\n",
		dsi_mode, num, head, cached_fps, skip_update, last_ns);

	for (i = 0; i < 2; i++) {
		enum mtk_ddp_comp_id id = i ? DDP_COMPONENT_DSI1 :
					      DDP_COMPONENT_DSI0;
		struct mtk_ddp_comp *comp = priv->ddp_comp[id];
		struct mtk_dsi *dsi;
		struct mtk_panel_ext *ext;

		if (!comp) {
			len += (size_t)scnprintf(buf + len, size - len,
						 "dsi%d: absent\n", i);
			continue;
		}
		dsi = container_of(comp, struct mtk_dsi, ddp_comp);
		ext = dsi->ext;
		len += (size_t)scnprintf(buf + len, size - len,
			"dsi%d: data_rate=%u data_rate_khz=%u lanes=%u\n",
			i, dsi->data_rate, dsi->data_rate_khz, dsi->lanes);
		if (ext && ext->params) {
			const struct mtk_panel_params *p = ext->params;

			len += (size_t)scnprintf(buf + len, size - len,
				"dsi%d params: pll_clk=%u data_rate=%u real_te_duration=%u\n",
				i, p->pll_clk, p->data_rate,
				p->real_te_duration);
		}
	}

	len += (size_t)scnprintf(buf + len, size - len,
		"mmclk_req=%lu\n", mtk_drm_get_freq(NULL, "mi_display"));
	mutex_unlock(&rothko_mi_drm_lock);
}

static ssize_t rothko_mi_text_read(char __user *ubuf, size_t count,
				   loff_t *ppos,
				   void (*fill)(char *buf, size_t size))
{
	char *buf;
	ssize_t ret;

	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	fill(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, strlen(buf));
	kfree(buf);
	return ret;
}

static ssize_t rothko_mi_status_read(struct file *file, char __user *ubuf,
				     size_t count, loff_t *ppos)
{
	return rothko_mi_text_read(ubuf, count, ppos, rothko_mi_fill_status);
}

static ssize_t rothko_mi_panel_info_read(struct file *file, char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	return rothko_mi_text_read(ubuf, count, ppos,
				   rothko_mi_fill_panel_info);
}

static ssize_t rothko_mi_te_stat_read(struct file *file, char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	return rothko_mi_text_read(ubuf, count, ppos,
				   rothko_mi_fill_te_stat);
}

static const char rothko_mi_usage_text[] =
	"mi_display (rothko 6.18) usage:\n"
	"\n"
	"mipi_rw_prim / mipi_rw_sec:\n"
	"  write: echo \"<rw> <read_size> <hex...>\" > /proc/mi_display/mipi_rw_prim\n"
	"    rw=0: one MIPI packet; first byte is command, following bytes are params.\n"
	"    rw!=0: DCS read; read_size is 1..0x50; register is byte[7] when >=8 bytes\n"
	"           are supplied (stock layout), otherwise byte[0] (short form).\n"
	"  read: cat /proc/mi_display/mipi_rw_prim  (shows last operation result)\n"
	"\n"
	"mipi_batch_prim / mipi_batch_sec:\n"
	"  write: one packet per line or ';'-separated: \"<hex cmd> <hex param> ...\"\n"
	"         (max 20 packets in one CMDQ batch)\n"
	"  example: printf 'f0 55 aa 52 08 01\\nc3 dd ...\\n' > /proc/mi_display/mipi_batch_prim\n"
	"  read: cat /proc/mi_display/mipi_batch_prim  (shows last operation result)\n"
	"\n"
	"status / panel_info:\n"
	"  read-only diagnostics: DRM/DSI params, mode, lcm_fps_ctx[0], mmclk_req.\n"
	"\n"
	"te_stat:\n"
	"  read: TE interval/fps statistics from lcm_fps_ctx[0] (recorded on TE IRQ).\n"
	"  write: echo reset > /proc/mi_display/te_stat  (clear statistics)\n";

static ssize_t rothko_mi_usage_read(struct file *file, char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(ubuf, count, ppos,
				       rothko_mi_usage_text,
				       strlen(rothko_mi_usage_text));
}

static ssize_t rothko_mi_result_read(struct file *file, char __user *ubuf,
				     size_t count, loff_t *ppos)
{
	char *buf;
	ssize_t ret;

	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&rothko_mi_display_lock);
	scnprintf(buf, PAGE_SIZE, "%s", rothko_mi_display_result);
	mutex_unlock(&rothko_mi_display_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, strlen(buf));
	kfree(buf);
	return ret;
}

static ssize_t rothko_mi_write_user(const char __user *ubuf, size_t count,
				    bool batch, bool secondary)
{
	char *buf;
	int ret;

	if (!count || count > ROTHKO_MI_INPUT_MAX)
		return -EINVAL;
	if (secondary && !rothko_mi_secondary_present())
		return -ENODEV;
	buf = memdup_user_nul(ubuf, count);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	mutex_lock(&rothko_mi_display_lock);
	if (batch)
		ret = rothko_mi_exec_batch(buf, rothko_mi_display_result,
					   sizeof(rothko_mi_display_result));
	else
		ret = rothko_mi_exec_rw(buf, rothko_mi_display_result,
					sizeof(rothko_mi_display_result));
	mutex_unlock(&rothko_mi_display_lock);
	kfree(buf);
	return ret ? ret : (ssize_t)count;
}

static ssize_t rothko_mi_rw_prim_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	return rothko_mi_write_user(ubuf, count, false, false);
}

static ssize_t rothko_mi_rw_sec_write(struct file *file,
				      const char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	return rothko_mi_write_user(ubuf, count, false, true);
}

static ssize_t rothko_mi_batch_prim_write(struct file *file,
					  const char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	return rothko_mi_write_user(ubuf, count, true, false);
}

static ssize_t rothko_mi_batch_sec_write(struct file *file,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	return rothko_mi_write_user(ubuf, count, true, true);
}

static ssize_t rothko_mi_te_stat_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	char buf[16];
	unsigned int i;

	if (!count || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';
	for (i = 0; i < count; i++) {
		char c = buf[i];

		if (c == '\n' || c == '\r' || c == ' ' || c == '\t')
			continue;
		if (c == 'r' || c == 'R' || c == 'c' || c == 'C' || c == '0') {
			rothko_mi_reset_te_stat();
			return (ssize_t)count;
		}
		return -EINVAL;
	}
	return -EINVAL;
}

static const struct proc_ops rothko_mi_status_pops = {
	.proc_read = rothko_mi_status_read,
};

static const struct proc_ops rothko_mi_panel_info_pops = {
	.proc_read = rothko_mi_panel_info_read,
};

static const struct proc_ops rothko_mi_te_stat_pops = {
	.proc_read = rothko_mi_te_stat_read,
	.proc_write = rothko_mi_te_stat_write,
};

static const struct proc_ops rothko_mi_usage_pops = {
	.proc_read = rothko_mi_usage_read,
};

static const struct proc_ops rothko_mi_rw_prim_pops = {
	.proc_read = rothko_mi_result_read,
	.proc_write = rothko_mi_rw_prim_write,
};

static const struct proc_ops rothko_mi_rw_sec_pops = {
	.proc_read = rothko_mi_result_read,
	.proc_write = rothko_mi_rw_sec_write,
};

static const struct proc_ops rothko_mi_batch_prim_pops = {
	.proc_read = rothko_mi_result_read,
	.proc_write = rothko_mi_batch_prim_write,
};

static const struct proc_ops rothko_mi_batch_sec_pops = {
	.proc_read = rothko_mi_result_read,
	.proc_write = rothko_mi_batch_sec_write,
};

#if IS_ENABLED(CONFIG_DEBUG_FS)
static const struct file_operations rothko_mi_status_dbg_fops = {
	.read = rothko_mi_status_read,
};

static const struct file_operations rothko_mi_panel_info_dbg_fops = {
	.read = rothko_mi_panel_info_read,
};

static const struct file_operations rothko_mi_te_stat_dbg_fops = {
	.read = rothko_mi_te_stat_read,
	.write = rothko_mi_te_stat_write,
};

static const struct file_operations rothko_mi_rw_prim_dbg_fops = {
	.read = rothko_mi_result_read,
	.write = rothko_mi_rw_prim_write,
};

static const struct file_operations rothko_mi_batch_prim_dbg_fops = {
	.read = rothko_mi_result_read,
	.write = rothko_mi_batch_prim_write,
};
#endif

/* Panel sysfs attributes; exposed under /sys/class/mi_display/disp-DSI-0/ */
static ssize_t mipi_rw_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	size_t len;
	char *tmp;

	tmp = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	mutex_lock(&rothko_mi_display_lock);
	len = (size_t)scnprintf(tmp, PAGE_SIZE, "%s", rothko_mi_display_result);
	mutex_unlock(&rothko_mi_display_lock);
	if (len + 1 < PAGE_SIZE)
		scnprintf(tmp + len, PAGE_SIZE - len,
			  "usage: <rw:0|1> <read_size> <hex...>\n");
	len = strlen(tmp);
	if (len >= PAGE_SIZE) {
		kfree(tmp);
		return -EINVAL;
	}
	memcpy(buf, tmp, len + 1);
	kfree(tmp);
	return (ssize_t)len;
}

static ssize_t mipi_rw_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	char *tmp;
	int ret;

	if (!count || count > ROTHKO_MI_INPUT_MAX)
		return -EINVAL;
	tmp = kmalloc(count + 1, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	memcpy(tmp, buf, count);
	tmp[count] = '\0';
	mutex_lock(&rothko_mi_display_lock);
	ret = rothko_mi_exec_rw(tmp, rothko_mi_display_result,
				sizeof(rothko_mi_display_result));
	mutex_unlock(&rothko_mi_display_lock);
	kfree(tmp);
	return ret ? ret : (ssize_t)count;
}

static ssize_t mi_status_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	rothko_mi_fill_status(buf, PAGE_SIZE);
	return (ssize_t)strlen(buf);
}

static ssize_t te_stat_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	rothko_mi_fill_te_stat(buf, PAGE_SIZE);
	return (ssize_t)strlen(buf);
}

static ssize_t te_stat_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	if (!count)
		return -EINVAL;
	if (buf[0] == 'r' || buf[0] == 'R' || buf[0] == 'c' || buf[0] == 'C' ||
	    buf[0] == '0') {
		rothko_mi_reset_te_stat();
		return (ssize_t)count;
	}
	return -EINVAL;
}

struct device_attribute rothko_dev_attr_mipi_rw = __ATTR_RW(mipi_rw);
struct device_attribute rothko_dev_attr_mi_status = __ATTR_RO(mi_status);
struct device_attribute rothko_dev_attr_te_stat = __ATTR_RW(te_stat);

void rothko_mi_display_set_drm(struct drm_device *drm)
{
	mutex_lock(&rothko_mi_drm_lock);
	rothko_mi_drm = drm;
	mutex_unlock(&rothko_mi_drm_lock);
}

void rothko_mi_display_probe(void)
{
	struct proc_dir_entry *root;

	if (rothko_mi_proc_root)
		return;

	root = proc_mkdir("mi_display", NULL);
	if (!root) {
		pr_err("mi_display: failed to create /proc/mi_display\n");
		return;
	}
	rothko_mi_proc_root = root;

	if (!proc_create("mipi_rw_prim", 0644, root,
			 &rothko_mi_rw_prim_pops))
		pr_err("mi_display: failed to create mipi_rw_prim\n");
	if (!proc_create("mipi_rw_sec", 0644, root,
			 &rothko_mi_rw_sec_pops))
		pr_err("mi_display: failed to create mipi_rw_sec\n");
	if (!proc_create("mipi_batch_prim", 0644, root,
			 &rothko_mi_batch_prim_pops))
		pr_err("mi_display: failed to create mipi_batch_prim\n");
	if (!proc_create("mipi_batch_sec", 0644, root,
			 &rothko_mi_batch_sec_pops))
		pr_err("mi_display: failed to create mipi_batch_sec\n");
	if (!proc_create("status", 0444, root, &rothko_mi_status_pops))
		pr_err("mi_display: failed to create status\n");
	if (!proc_create("panel_info", 0444, root, &rothko_mi_panel_info_pops))
		pr_err("mi_display: failed to create panel_info\n");
	if (!proc_create("te_stat", 0644, root, &rothko_mi_te_stat_pops))
		pr_err("mi_display: failed to create te_stat\n");
	if (!proc_create("usage", 0444, root, &rothko_mi_usage_pops))
		pr_err("mi_display: failed to create usage\n");

#if IS_ENABLED(CONFIG_DEBUG_FS)
	rothko_mi_debugfs_root = debugfs_create_dir("mi_display", NULL);
	if (!IS_ERR_OR_NULL(rothko_mi_debugfs_root)) {
		debugfs_create_file("status", 0444, rothko_mi_debugfs_root,
				    NULL, &rothko_mi_status_dbg_fops);
		debugfs_create_file("panel_info", 0444,
				    rothko_mi_debugfs_root, NULL,
				    &rothko_mi_panel_info_dbg_fops);
		debugfs_create_file("te_stat", 0644, rothko_mi_debugfs_root,
				    NULL, &rothko_mi_te_stat_dbg_fops);
		debugfs_create_file("mipi_rw_prim", 0644,
				    rothko_mi_debugfs_root, NULL,
				    &rothko_mi_rw_prim_dbg_fops);
		debugfs_create_file("mipi_batch_prim", 0644,
				    rothko_mi_debugfs_root, NULL,
				    &rothko_mi_batch_prim_dbg_fops);
	}
#endif
}
