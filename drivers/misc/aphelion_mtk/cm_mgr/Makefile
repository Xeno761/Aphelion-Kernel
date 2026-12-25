# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree Kbuild Makefile for Aphelion MT6897 native mtk_cm_mgr.ko and
# mtk_cm_mgr_mt6897.ko.

ccflags-y += \
	-I$(src) \
	-I$(src)/include \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/sspm/v3 \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/tinysys_scmi \
	-I$(DEVICE_MODULES_PATH)/include

obj-$(CONFIG_MTK_CM_MGR) += mtk_cm_mgr.o
mtk_cm_mgr-y := mtk_cm_mgr_common.o

obj-$(CONFIG_MTK_CM_MGR_MT6897) += mtk_cm_mgr_mt6897.o
