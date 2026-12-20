// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020 MediaTek Inc.
 * Rothko 6.18.66: MT6989 uses APU power 3.0 exclusively; legacy 2.5 symbols
 * referenced by shared sub-drivers are stubbed here.
 */

#include <linux/device.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "apu_top_entry.h"
#include "2.5/inc/apusys_power.h"

int g_apupw_drv_ver = 3;
EXPORT_SYMBOL(g_apupw_drv_ver);

static int __init apu_top_entry_init(void)
{
	return apu_top_3_init();
}

static void __exit apu_top_entry_exit(void)
{
	apu_top_3_exit();
}

int apu_power_drv_init(struct apusys_core_info *info)
{
	pr_info("%s ++\n", __func__);
	return aputop_dbg_init(info);
}
EXPORT_SYMBOL(apu_power_drv_init);

void apu_power_drv_exit(void)
{
	aputop_dbg_exit();
}
EXPORT_SYMBOL(apu_power_drv_exit);

/* Legacy APU power 2.5 shims for MT6989 (power 3.0 platform) */
bool apusys_power_check(void)
{
	return true;
}
EXPORT_SYMBOL(apusys_power_check);

int apu_power_device_register(enum DVFS_USER user, struct platform_device *pdev)
{
	return 0;
}
EXPORT_SYMBOL(apu_power_device_register);

void apu_power_device_unregister(enum DVFS_USER user)
{
}
EXPORT_SYMBOL(apu_power_device_unregister);

int apu_device_power_on(enum DVFS_USER user)
{
	return 0;
}
EXPORT_SYMBOL(apu_device_power_on);

int apu_device_power_off(enum DVFS_USER user)
{
	return 0;
}
EXPORT_SYMBOL(apu_device_power_off);

int apu_device_power_suspend(enum DVFS_USER user, int suspend)
{
	return 0;
}
EXPORT_SYMBOL(apu_device_power_suspend);

void apu_device_set_opp(enum DVFS_USER user, uint8_t opp)
{
}
EXPORT_SYMBOL(apu_device_set_opp);

bool apu_get_power_on_status(enum DVFS_USER user)
{
	return true;
}
EXPORT_SYMBOL(apu_get_power_on_status);

int apu_power_callback_device_register(enum POWER_CALLBACK_USER user,
				       void (*power_on_callback)(void *para),
				       void (*power_off_callback)(void *para))
{
	return 0;
}
EXPORT_SYMBOL(apu_power_callback_device_register);

void apu_power_callback_device_unregister(enum POWER_CALLBACK_USER user)
{
}
EXPORT_SYMBOL(apu_power_callback_device_unregister);

uint8_t apusys_boost_value_to_opp(enum DVFS_USER user, uint8_t boost_value)
{
	return 0;
}
EXPORT_SYMBOL(apusys_boost_value_to_opp);

struct apupwr_tag *apupw_get_tag(void)
{
	return NULL;
}
EXPORT_SYMBOL(apupw_get_tag);

subsys_initcall(apu_top_entry_init);
module_exit(apu_top_entry_exit);
MODULE_LICENSE("GPL");
