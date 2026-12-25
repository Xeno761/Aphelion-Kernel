# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree Kbuild Makefile for Aphelion MT6897 native mtk_gpu_qos.ko.
# QOS_SRC is passed by scripts/build_aphelion_native.sh.

QOS_SRC ?= $(DEVICE_MODULES_PATH)/drivers/misc/mediatek/qos

ccflags-y += \
	-I$(src) \
	-I$(QOS_SRC) \
	-I$(DEVICE_MODULES_PATH)/drivers/gpu/mediatek/gpu_bm \
	-I$(DEVICE_MODULES_PATH)/drivers/gpu/mediatek/mt-plat \
	-I$(DEVICE_MODULES_PATH)/drivers/gpu/mediatek/gpufreq/v2/include \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat

obj-$(CONFIG_MTK_GPU_QOS) += mtk_gpu_qos.o
