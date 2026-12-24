/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __ROTHKO_MI_DISPLAY_H__
#define __ROTHKO_MI_DISPLAY_H__

#include <linux/device.h>

struct drm_device;

void rothko_mi_display_probe(void);
void rothko_mi_display_set_drm(struct drm_device *drm);

extern struct device_attribute rothko_dev_attr_mipi_rw;
extern struct device_attribute rothko_dev_attr_mi_status;
extern struct device_attribute rothko_dev_attr_te_stat;

#endif /* __ROTHKO_MI_DISPLAY_H__ */
