# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree Kbuild Makefile for Aphelion MT6897 native cpuqos_v3.ko.
# SCHED_SRC is passed by scripts/build_aphelion_native.sh.

SCHED_SRC ?= $(DEVICE_MODULES_PATH)/drivers/misc/mediatek/sched

ccflags-y += \
	-I$(srctree) \
	-I$(src) \
	-I$(SCHED_SRC)

obj-$(CONFIG_MTK_CPUQOS_V3) += cpuqos_v3.o
