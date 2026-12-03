/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (c) 2019 MediaTek Inc. */

#ifndef __ADAPTOR_HW_H__
#define __ADAPTOR_HW_H__

int do_hw_power_on(struct adaptor_ctx *ctx);
int do_hw_power_off(struct adaptor_ctx *ctx);
void adaptor_set_wakeup(struct adaptor_ctx *ctx, bool awake);

int adaptor_hw_power_on(struct adaptor_ctx *ctx);
int adaptor_hw_power_off(struct adaptor_ctx *ctx);
int adaptor_hw_init(struct adaptor_ctx *ctx);
int adaptor_hw_sensor_reset(struct adaptor_ctx *ctx);


#endif
