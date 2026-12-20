# SPDX-License-Identifier: GPL-2.0
APU_ROOT := $(srctree)/drivers/misc/mediatek/rothko-apusys

ccflags-y += -I$(APU_ROOT)/compat_inc
ccflags-y += -include $(APU_ROOT)/compat_inc/apu_618_compat.h
ccflags-y += -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable
ccflags-y += -I$(APU_ROOT)/include
ccflags-y += -I$(APU_ROOT)/debug
ccflags-y += -I$(APU_ROOT)/power
ccflags-y += -I$(APU_ROOT)/power/2.5/inc
ccflags-y += -I$(APU_ROOT)/power/3.0/inc
ccflags-y += -I$(APU_ROOT)/power/3.0/inc/platform
ccflags-y += -I$(srctree)/drivers/devfreq
ccflags-y += -I$(srctree)/drivers/iommu/mt6989/include/linux/soc/mediatek
ccflags-y += -I$(srctree)/drivers/misc/mediatek/rothko_modem/include
ccflags-y += -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/include
ccflags-y += -DMT6989_PLAT_DATA

obj-$(CONFIG_MTK_APUSYS_SUPPORT) += apu_top.o
apu_top-objs := \
	3.0/aputop_drv.o \
	3.0/aputop_rpmsg.o \
	3.0/platform/mt6989_aputop.o \
	3.0/platform/mt6989_ao.o \
	3.0/platform/mt6989_pwr_func.o \
	apu_top_entry.o
