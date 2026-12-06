/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _ROTHKO_XIAOMI_TOUCH_COMMON_H
#define _ROTHKO_XIAOMI_TOUCH_COMMON_H

#include <linux/types.h>

struct device;

/* OS2 xiaomi_touch_common.ko's v3 request; sizeof is 520 on both ABIs. */
struct xiaomi_touch_request {
	__u8 touch_id;
	__u8 command;
	__u16 mode;
	__u16 length;
	__u16 reserved;
	__s32 values[128];
};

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
