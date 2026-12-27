# SPDX-License-Identifier: GPL-2.0

ccflags-y += -I$(src)/inc
ccflags-y += -I$(src)/mtk_swpm_fs
ccflags-y += -I$(src)/modules/include
ccflags-y += -I$(src)/modules/debug/v1
ccflags-y += -I$(src)/modules/debug/v6989
ccflags-y += -I$(src)/modules/debug/v6989/subsys
ccflags-y += -I$(srctree)/drivers/misc/mediatek/sspm/v3
ccflags-y += -I$(srctree)/drivers/gpu/arm/mt6989/mediatek/mt-plat

mtk_swpm-y := swpm_module.o
mtk_swpm-y += swpm_scmi.o
mtk_swpm-y += swpm_module_psp.o
mtk_swpm-y += mtk_swpm_fs/mtk_swpm_common_sysfs.o
mtk_swpm-y += mtk_swpm_fs/mtk_swpm_sysfs_procfs.o
mtk_swpm-y += modules/debug/v1/swpm_dbg_fs_common.o
mtk_swpm-y += modules/debug/v6989/swpm_v6989.o
mtk_swpm-y += modules/debug/v6989/swpm_v6989_ext.o
mtk_swpm-y += modules/debug/v6989/swpm_v6989_subsys.o
mtk_swpm-y += modules/debug/v6989/swpm_v6989_dbg_init.o

obj-$(CONFIG_MTK_SWPM_MODULE) += mtk_swpm.o
obj-$(CONFIG_MTK_SWPM_PERF_ARMV8_PMU) += swpm_perf_arm_pmu.o
