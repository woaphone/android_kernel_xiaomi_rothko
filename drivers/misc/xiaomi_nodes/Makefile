# SPDX-License-Identifier: GPL-2.0-only
# Composite target name "metis.o" ensures KBUILD_MODNAME="metis" even when
# built-in (=y), so module parameters appear under /sys/module/metis/parameters/.
obj-$(CONFIG_ROTHKO_METIS)	+= metis.o
metis-y				:= xiaomi_metis.o

obj-$(CONFIG_ROTHKO_IORAP)	+= xiaomi_iorap.o

obj-$(CONFIG_ROTHKO_XIAOMI_PROC_NODES)	+= xiaomi_proc_nodes.o \
					   rothko_simtray.o \
					   rothko_mi_t1_gpio.o \
					   rothko_wifi_gpio.o
