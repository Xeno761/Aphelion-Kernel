# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree Kbuild Makefile for Aphelion MT6897 native frs.ko.
# FPSGO_SRC is passed by scripts/build_aphelion_native.sh so headers resolve
# cleanly even when sources are staged under OUT/modbuild/frs.

FPSGO_SRC ?= $(DEVICE_MODULES_PATH)/drivers/misc/mediatek/performance/fpsgo_v3

ccflags-y += \
	-I$(src) \
	-I$(FPSGO_SRC)/ \
	-I$(FPSGO_SRC)/mt-plat/ \
	-I$(FPSGO_SRC)/fstb/ \
	-I$(FPSGO_SRC)/fbt/include/ \
	-I$(FPSGO_SRC)/base/include/ \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat/

obj-$(CONFIG_MTK_FRS) += frs.o
