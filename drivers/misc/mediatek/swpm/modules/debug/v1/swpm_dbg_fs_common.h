/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2021 MediaTek Inc.
 */

#ifndef __SWPM_DBG_FS_COMMON_H__
#define __SWPM_DBG_FS_COMMON_H__

#include <linux/types.h>
#include <mtk_swpm_common_sysfs.h>
#include <mtk_swpm_sysfs.h>

/* Implemented by the in-tree GED / MT6989 GPU utility code. */
extern int mtk_gpueb_power_modle_cmd(unsigned int enable);
extern bool mtk_swpm_gpu_pm_start(void);
extern bool mtk_ltr_gpu_pmu_stop(void);
extern bool mtk_ltr_gpu_pmu_start(unsigned int interval_ns);

#endif /* __SWPM_DBG_FS_COMMON_H__ */
