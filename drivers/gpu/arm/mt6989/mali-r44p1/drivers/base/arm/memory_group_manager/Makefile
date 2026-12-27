# SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note
#
# (C) COPYRIGHT 2019-2021 ARM Limited. All rights reserved.
#
# This program is free software and is provided to you under the terms of the
# GNU General Public License version 2 as published by the Free Software
# Foundation, and any use by you of this program is subject to the terms
# of such GNU license.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, you can access it online at
# http://www.gnu.org/licenses/gpl-2.0.html.
#
#

KO_CODE_PATH := $(if $(filter /%,$(src)),,$(srctree)/)$(src)

ccflags-y = -I$(KO_CODE_PATH)/../../../gpu/arm/midgard/include -I$(DEVICE_MODULES_PATH)/include/
subdir-ccflags-y += $(ccflags-y)

ifeq ($(CONFIG_MALI_MEMORY_GROUP_MANAGER), y)
obj-$(CONFIG_MALI_MEMORY_GROUP_MANAGER) += mali_mgm_$(MTK_PLATFORM_VERSION)_r44.o
mali_mgm_$(MTK_PLATFORM_VERSION)_r44-y := memory_group_manager.o
ccflags-y += -DCONFIG_MALI_MTK_PREVENT_PRINTK_TOO_MUCH
ifeq ($(MTK_PLATFORM_VERSION),mt6989)
ifeq ($(CONFIG_MTK_GPU_MT6989_SUPPORT),y)
CONFIG_MALI_MTK_MGMM := y
endif
ccflags-$(CONFIG_MALI_MTK_MGMM) += -DCONFIG_MALI_MTK_MGMM
ccflags-y += -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/include
endif
ifeq ($(MTK_PLATFORM_VERSION),mt6897)
ccflags-$(CONFIG_MALI_MTK_MGMM) += -DCONFIG_MALI_MTK_MGMM
endif
ifeq ($(MTK_PLATFORM_VERSION),mt6878)
ccflags-$(CONFIG_MALI_MTK_MGMM) += -DCONFIG_MALI_MTK_MGMM
endif
endif

ifeq ($(CONFIG_MALI_MTK_SLC_ALL_CACHE_MODE), y)
ccflags-y += -I$(srctree)/drivers/dma-buf/heaps/mt6989 -I$(srctree)/drivers/gpu/drm/mediatek/mt6989/vendor/drivers/misc/mediatek/slbc
ccflags-y += -DCONFIG_MALI_MTK_SLC_ALL_CACHE_MODE=1
endif
