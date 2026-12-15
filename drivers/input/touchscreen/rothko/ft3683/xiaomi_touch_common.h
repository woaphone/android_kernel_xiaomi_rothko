/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _ROTHKO_XIAOMI_TOUCH_COMMON_H
#define _ROTHKO_XIAOMI_TOUCH_COMMON_H

#include <linux/compiler_attributes.h>
#include <linux/types.h>

struct device;

/* Xiaomi touch v3 ioctl commands (common_mode_data.command). */
#define XIAOMI_TOUCH_CMD_SET_CUR_VALUE		0
#define XIAOMI_TOUCH_CMD_GET_CUR_VALUE		1
#define XIAOMI_TOUCH_CMD_GET_DEF_VALUE		2
#define XIAOMI_TOUCH_CMD_GET_MIN_VALUE		3
#define XIAOMI_TOUCH_CMD_GET_MAX_VALUE		4
#define XIAOMI_TOUCH_CMD_GET_MODE_ALL		5
#define XIAOMI_TOUCH_CMD_RESET_MODE		6
#define XIAOMI_TOUCH_CMD_SET_LONG_VALUE		7
#define XIAOMI_TOUCH_CMD_SET_THP_IC_CUR_VALUE	8
#define XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE	9
#define XIAOMI_TOUCH_CMD_COMMON_DATA		10
#define XIAOMI_TOUCH_CMD_SET_PALM		11

/* Xiaomi touch v3 mode identifiers. */
#define XIAOMI_TOUCH_MODE_GAME_MODE		0
#define XIAOMI_TOUCH_MODE_ACTIVE_MODE		1
#define XIAOMI_TOUCH_MODE_UP_THRESHOLD		2
#define XIAOMI_TOUCH_MODE_TOLERANCE		3
#define XIAOMI_TOUCH_MODE_AIM_SENSITIVITY	4
#define XIAOMI_TOUCH_MODE_TAP_STABILITY		5
#define XIAOMI_TOUCH_MODE_EXPERT_MODE		6
#define XIAOMI_TOUCH_MODE_EDGE_FILTER		7
#define XIAOMI_TOUCH_MODE_PANEL_ORIENTATION	8
#define XIAOMI_TOUCH_MODE_REPORT_RATE_LEGACY	9
#define XIAOMI_TOUCH_MODE_FOD_ENABLE		10
#define XIAOMI_TOUCH_MODE_AOD_ENABLE		11
#define XIAOMI_TOUCH_MODE_RESIST_RF		12
#define XIAOMI_TOUCH_MODE_IDLE_TIME		13
#define XIAOMI_TOUCH_MODE_DOUBLETAP		14
#define XIAOMI_TOUCH_MODE_GRIP_MODE		15
#define XIAOMI_TOUCH_MODE_FOD_ICON		16
#define XIAOMI_TOUCH_MODE_NONUI			17
#define XIAOMI_TOUCH_MODE_DEBUG_LEVEL		18
#define XIAOMI_TOUCH_MODE_POWER_STATUS		19
#define XIAOMI_TOUCH_MODE_PALM_SENSOR		26
#define XIAOMI_TOUCH_MODE_COUNT			31

#define XIAOMI_TOUCH_MODE_THP_MIN		20
#define XIAOMI_TOUCH_MODE_THP_MAX		199
#define XIAOMI_TOUCH_MODE_THP_COUNT		(XIAOMI_TOUCH_MODE_THP_MAX - XIAOMI_TOUCH_MODE_THP_MIN + 1)

#define XIAOMI_TOUCH_MODE_THP_IC_BASE		200
#define XIAOMI_TOUCH_MODE_THP_IC_200		200
#define XIAOMI_TOUCH_MODE_THP_IC_201		201
#define XIAOMI_TOUCH_MODE_REPORT_RATE		202
#define XIAOMI_TOUCH_MODE_THP_IC_COUNT		32

#define XIAOMI_TOUCH_HTC_IDLE			1000
#define XIAOMI_TOUCH_HTC_FOD_DOWNUP		1001
#define XIAOMI_TOUCH_HTC_ACTIVE_SCAN_RATE	1011
#define XIAOMI_TOUCH_HTC_GLOVE			1092

/* OS2 xiaomi_touch_common.ko's v3 request; sizeof is 520 on both ABIs. */
struct xiaomi_touch_request {
	__u8 touch_id;
	__u8 command;
	__u16 mode;
	__u16 length;
	__u16 reserved;
	__s32 values[128];
};

/* OS2 xiaomi_touch_common.ko GET_TOUCH_INFO payload; sizeof is 214 on both ABIs. */
struct xiaomi_touch_info {
	__u16 x_resolution;
	__u16 y_resolution;
	__u8 rx_num;
	__u8 tx_num;
	__u8 super_resolution_factor;
	__u8 thp_support_mode;
	__u8 thp_reserved0;
	__u8 frame_page_size;		/* offset 0x09: libtouchreport mmap pages per frame buf */
	__u8 frame_buf_cnt;		/* offset 0x0a: libtouchreport frame buf count */
	__u8 common_page_size;		/* offset 0x0b: libtouchreport mmap pages per common buf */
	__u8 common_buf_cnt;		/* offset 0x0c: libtouchreport common buf count */
	char driver_version[64];
	char fw_version[64];
	char config_version[64];
	__u8 panel_vendor;
	__u8 panel_color;
	__u8 panel_display;
	__u8 touch_vendor;
	__u8 reserved[5];
} __packed;

struct xiaomi_touch_ops {
	int (*read_palm)(void *data, u8 *value);
	int (*write_palm)(void *data, bool enable);
	int (*request)(void *data, struct xiaomi_touch_request *request);
	int (*panel_blank)(void *data, bool blank);
	bool reports_fod;
	/* Optional controller-backed raw/THP/upgrade paths. A missing op is
	 * never exposed as a writable sysfs node (see is_visible). */
	int (*enable_touch_raw)(void *data, bool enable);
	int (*thp_cmd)(void *data, u8 cmd, const u32 *in, size_t in_len,
		       u32 *out, size_t *out_len);
	int (*upgrade_bin)(void *data, const char *name, bool force);
};

int devm_xiaomi_touch_register(struct device *dev,
			      const struct xiaomi_touch_ops *ops,
			      void *data, u32 resolution_factor);

void xiaomi_touch_notify_palm(struct device *dev);
void xiaomi_touch_report_fod(struct device *dev, bool pressed);

/* DSI0 display blank/low-power transition; sleepable context only. */
int xiaomi_touch_panel_blank(bool blank);

#endif
