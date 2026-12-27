# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_MTK_BATTERY_OC_POWER_THROTTLING) += mtk_battery_oc_throttling.o
obj-$(CONFIG_MTK_LOW_BATTERY_POWER_THROTTLING) += mtk_low_battery_throttling.o
obj-$(CONFIG_PMIC_LBAT_SERVICE) += pmic_lbat_service.o pmic_lvsys_notify.o
obj-$(CONFIG_MTK_POWER_THROTTLING_COMMON) += mtk_cpu_power_throttling.o mtk_gpu_power_throttling.o
subdir-ccflags-y += -I$(src) -I$(src)/include
subdir-ccflags-y += -I$(srctree)/drivers/gpu/arm/mt6989/mediatek/gpufreq
