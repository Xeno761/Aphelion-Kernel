# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree Kbuild Makefile for Aphelion MT6897 native mtk_qos.ko.
# Stock Lenovo TB373FU 6.1.138 binds mediatek,mt6893-qos with SCMI + sspm_v3.

ccflags-y += \
	-I$(src) \
	-I$(src)/include \
	-I$(src)/include/sspm_v3 \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/tinysys_scmi \
	-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat

obj-$(CONFIG_MTK_QOS_FRAMEWORK) += mtk_qos.o
mtk_qos-objs := mtk_qos_common.o mtk_qos_bound.o mtk_qos_sysfs.o \
	mtk_qos_share.o qos-v6893.o mtk_qos_scmi.o
