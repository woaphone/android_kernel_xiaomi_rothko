# SPDX-License-Identifier: GPL-2.0
APU_ROOT := $(srctree)/drivers/misc/mediatek/rothko-apusys
UTIL_DIR := util
APUSYS_VERSION_MIDWARE := 2.0
APUSYS_VERSION_DEBUG := 1.0
APUSYS_VERSION_MNOC := 1.5
APUSYS_VERSION_REVISER := 2.0

# Common include paths
ccflags-y += -I$(APU_ROOT)/compat_inc
ccflags-y += -include $(APU_ROOT)/compat_inc/apu_618_compat.h
ccflags-y += -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable
ccflags-y += -I$(APU_ROOT)/include
ccflags-y += -I$(APU_ROOT)/debug
ccflags-y += -I$(APU_ROOT)/debug/$(APUSYS_VERSION_DEBUG)/common
ccflags-y += -I$(APU_ROOT)/debug/$(APUSYS_VERSION_DEBUG)/interface
ccflags-y += -I$(APU_ROOT)/debug/$(APUSYS_VERSION_DEBUG)/platform
ccflags-y += -I$(APU_ROOT)/midware/$(APUSYS_VERSION_MIDWARE)
ccflags-y += -I$(APU_ROOT)/midware/$(APUSYS_VERSION_MIDWARE)/rv
ccflags-y += -I$(APU_ROOT)/midware/$(APUSYS_VERSION_MIDWARE)/ext
ccflags-y += -I$(APU_ROOT)/$(UTIL_DIR)
ccflags-y += -I$(APU_ROOT)/reviser/$(APUSYS_VERSION_REVISER)/platform
ccflags-y += -I$(APU_ROOT)/reviser/$(APUSYS_VERSION_REVISER)/common
ccflags-y += -I$(APU_ROOT)/reviser/$(APUSYS_VERSION_REVISER)/platform/v_1_0
ccflags-y += -I$(APU_ROOT)/apummu/platform
ccflags-y += -I$(APU_ROOT)/apummu/common
ccflags-y += -I$(APU_ROOT)/mnoc/$(APUSYS_VERSION_MNOC)/common
ccflags-y += -I$(APU_ROOT)/mnoc/$(APUSYS_VERSION_MNOC)/platform
ccflags-y += -I$(APU_ROOT)/mnoc/$(APUSYS_VERSION_MNOC)/utilities
ccflags-y += -I$(APU_ROOT)/mnoc/$(APUSYS_VERSION_MNOC)/interface
ccflags-y += -I$(APU_ROOT)/power/2.5/inc
ccflags-y += -I$(APU_ROOT)/power/3.0/inc
ccflags-y += -I$(APU_ROOT)/power/3.0/inc/platform
ccflags-y += -I$(APU_ROOT)/pbm
ccflags-y += -I$(APU_ROOT)/mdla
ccflags-y += -I$(APU_ROOT)/apusys_rv
ccflags-y += -I$(APU_ROOT)/ipi
ccflags-y += -I$(APU_ROOT)/sw_logger
ccflags-y += -I$(APU_ROOT)/mvpu
ccflags-y += -I$(APU_ROOT)/aps
ccflags-y += -I$(APU_ROOT)/hw_logger
ccflags-y += -I$(srctree)/drivers/rpmsg
ccflags-y += -I$(srctree)/drivers/misc/mediatek/geniezone/public
ccflags-y += -I$(srctree)/drivers/iommu/mt6989/include/linux/soc/mediatek
ccflags-y += -I$(srctree)/drivers/iommu/mt6989/arm/arm-smmu-v3
ccflags-y += -I$(srctree)/drivers/iommu/mt6989/vendor/drivers/misc/mediatek/iommu
ccflags-y += -I$(srctree)/drivers/dma-buf/heaps/mt6989
ccflags-y += -I$(srctree)/drivers/misc/mediatek/rothko_modem/include
ccflags-y += -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/include
ccflags-y += -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/vendor/drivers/misc/mediatek/scp/include
ccflags-y += -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/vendor/drivers/misc/mediatek/slbc
ccflags-y += -I$(srctree)/drivers/power/supply/rothko-ppb
ccflags-y += -I$(srctree)/drivers/media/platform/mediatek/rothko-imgsys/vendor/drivers/interconnect/mediatek
ccflags-y += -DMT6989_APUSYS_RV_PLAT_DATA

# Build apu_top BEFORE apusys so apu_top_entry_init runs before apusys_init when built-in
obj-$(CONFIG_MTK_APUSYS_SUPPORT) += power/
obj-$(CONFIG_MTK_APUSYS_SUPPORT) += apusys.o

# core
apusys-objs += core/apusys_core.o

# middleware 2.0
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem_drv.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem_rsc.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_drv.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_ctx.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_dev.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_ioctl.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem_dma.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem_aram.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_mem_pool.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_cmd.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_cmn.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_hs.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_sysfs.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_dbg.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_import.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/mdw_util.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_cmd.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_cmd_v3.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_cmd_v4.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_dev.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_tag.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/rv/mdw_rv_pb.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/ext/mdw_ext.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/ext/mdw_ext_ioctl.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/ext/mdw_ext_cmd.o
apusys-objs += midware/$(APUSYS_VERSION_MIDWARE)/ext/mdw_ext_hs.o

# util
apusys-$(CONFIG_FTRACE) += $(UTIL_DIR)/apusys_trace.o
apusys-objs += $(UTIL_DIR)/apu_bmap.o

# edma
apusys-objs += edma/edma_driver.o
apusys-objs += edma/edma_dbgfs.o
apusys-objs += edma/edma_cmd_hnd.o
apusys-objs += edma/edma_plat_device.o
apusys-objs += edma/edma_v20.o
apusys-objs += edma/edma_v30.o
apusys-objs += edma/edma_rv.o

# reviser 2.0
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_drv.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_dbg.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_export.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_import.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_hw_mgt.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_mem.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_power.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_table_mgt.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_remote.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/common/reviser_remote_cmd.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/reviser_device.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/reviser_plat.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/v_1_0/reviser_hw_v1_0.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/v_1_0/reviser_plat_v1_0.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/v_1_0/reviser_reg_v1_0.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/v_rv/reviser_hw_vrv.o
apusys-objs += reviser/$(APUSYS_VERSION_REVISER)/platform/v_rv/reviser_plat_vrv.o

# apummu
apusys-objs += apummu/common/apummu_boot.o
apusys-objs += apummu/common/apummu_drv.o
apusys-objs += apummu/common/apummu_dbg.o
apusys-objs += apummu/common/apummu_export.o
apusys-objs += apummu/common/apummu_import.o
apusys-objs += apummu/common/apummu_mem.o
apusys-objs += apummu/common/apummu_remote.o
apusys-objs += apummu/common/apummu_remote_cmd.o
apusys-objs += apummu/common/apummu_mgt.o
apusys-objs += apummu/platform/apummu_device.o
apusys-objs += apummu/platform/apummu_plat.o

# mnoc 1.5
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/common/mnoc_drv.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/common/mnoc_pmu.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/common/mnoc_tag.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/common/mnoc_rv.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/platform/mnoc_plat_device.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/platform/v1_50/mnoc_hw_v1_50.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/platform/v1_51/mnoc_hw_v1_51.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/platform/v1_52/mnoc_hw_v1_52.o
apusys-objs += mnoc/$(APUSYS_VERSION_MNOC)/utilities/mnoc_util.o

# debug
ifeq ($(CONFIG_MTK_APUSYS_DEBUG),y)
apusys-objs += debug/apu_tags.o
apusys-objs += debug/apu_tp.o
apusys-objs += debug/$(APUSYS_VERSION_DEBUG)/common/debug_drv.o
apusys-objs += debug/$(APUSYS_VERSION_DEBUG)/platform/debug_plat_device.o
apusys-objs += debug/$(APUSYS_VERSION_DEBUG)/platform/debug_platform.o
endif

# power tag
apusys-objs += power/2.5/common/apu-tag.o

# power budget
apusys-objs += pbm/apu_power_budget.o

# mdla
apusys-objs += mdla/common/mdla_cmd_proc.o
apusys-objs += mdla/common/mdla_driver.o
apusys-objs += mdla/common/mdla_ioctl.o
apusys-objs += mdla/common/mdla_main.o
apusys-objs += mdla/common/mdla_power_ctrl.o
apusys-objs += mdla/common/mdla_scheduler.o
apusys-objs += mdla/interface/mdla_cmd_proc_v1_0.o
apusys-objs += mdla/interface/mdla_cmd_proc_v1_x.o
apusys-objs += mdla/interface/mdla_cmd_proc_v1_x_sched.o
apusys-objs += mdla/interface/mdla_cmd_proc_v2_0.o
apusys-objs += mdla/interface/mdla_cmd_proc_v2_0_hw_sched.o
apusys-objs += mdla/interface/mdla_cmd_proc_v2_0_sw_sched.o
apusys-objs += mdla/interface/mdla_power_ctrl_v1_0.o
apusys-objs += mdla/interface/mdla_power_ctrl_v1_x.o
apusys-objs += mdla/interface/mdla_power_ctrl_v2_0.o
apusys-objs += mdla/platform/mdla_plat_device.o
apusys-objs += mdla/platform/mdla_plat_driver.o
apusys-objs += mdla/platform/rv/mdla_data.o
apusys-objs += mdla/platform/rv/mdla_rv.o
apusys-objs += mdla/platform/v1_0/mdla_irq_v1_0.o
apusys-objs += mdla/platform/v1_0/mdla_pmu_v1_0.o
apusys-objs += mdla/platform/v1_0/mdla_v1_0.o
apusys-objs += mdla/platform/v1_x/mdla_irq_v1_x.o
apusys-objs += mdla/platform/v1_x/mdla_pmu_v1_x.o
apusys-objs += mdla/platform/v1_x/mdla_sched_v1_x.o
apusys-objs += mdla/platform/v1_x/mdla_v1_x.o
apusys-objs += mdla/platform/v2_0/mdla_irq_v2_0.o
apusys-objs += mdla/platform/v2_0/mdla_pmu_v2_0.o
apusys-objs += mdla/platform/v2_0/mdla_sched_v2_0.o
apusys-objs += mdla/platform/v2_0/mdla_v2_0.o
apusys-objs += mdla/utilities/mdla_debug.o
apusys-objs += mdla/utilities/mdla_ipi.o
apusys-objs += mdla/utilities/mdla_profile.o
apusys-objs += mdla/utilities/mdla_trace.o
apusys-objs += mdla/utilities/mdla_util.o

# devapc
apusys-objs += devapc/dapc.o
apusys-objs += devapc/dapc_cfg.o

# apusys_rv (MT6989 only)
apusys-objs += apusys_rv/apu_config.o
apusys-objs += apusys_rv/apu_coredump.o
apusys-objs += apusys_rv/apu_excep.o
apusys-objs += apusys_rv/apu_ce_excep.o
apusys-objs += apusys_rv/apu_ipi.o
apusys-objs += apusys_rv/apu_mbox.o
apusys-objs += apusys_rv/apu_mem.o
apusys-objs += apusys_rv/apu_rproc.o
apusys-objs += apusys_rv/apu_procfs.o
apusys-objs += apusys_rv/apu_timesync.o
apusys-objs += apusys_rv/apu_deepidle.o
apusys-objs += apusys_rv/apu_regdump.o
apusys-objs += apusys_rv/apu_debug.o
apusys-objs += apusys_rv/apusys_rv_tag.o
apusys-objs += apusys_rv/aov_recovery.o
apusys-objs += apusys_rv/3.0/mt6989_plat.o

# ipi
apusys-objs += ipi/mtk_apu_rpmsg.o

# sw logger
apusys-objs += sw_logger/sw_logger.o

# mvpu
apusys-objs += mvpu/mvpu_driver.o
apusys-objs += mvpu/mvpu_plat_device.o
apusys-objs += mvpu/mvpu_ipi.o
apusys-objs += mvpu/mvpu_sysfs.o
apusys-objs += mvpu/mvpu_sec.o

# aps
apusys-objs += aps/aps_driver.o
apusys-objs += aps/aps_ipi.o
apusys-objs += aps/aps_sysfs.o

# hw logger
apusys-objs += hw_logger/hw_logger.o

# smmu device
apusys-objs += secure_mem/smmu_device.o
