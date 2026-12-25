# XenoOP: nt36532.ko is embedded zstd-compressed in boot.img via aphelion_native,
# so build with -O2 for lower touch IRQ/SPI hot-path latency.
ccflags-y += -O2 -I$(src)/include
# Makefile for the Novatek NT36xxx touchscreen driver.
# add nt36xxx_platform.o for  penlink
ccflags-$(CONFIG_DRM_MEDIATEK_V2) += -I$(DEVICE_MODULES_PATH)/drivers/gpu/drm/mediatek/mediatek_v2/
obj-$(CONFIG_TOUCHSCREEN_NT36xxx_HOSTDL_SPI) += nt36532.o
nt36532-y += nt36xxx.o
nt36532-y += nt36xxx_fw_update.o
nt36532-y += nt36xxx_ext_proc.o
nt36532-y += nt36xxx_mp_ctrlram.o
nt36532-y += nt36xxx_platform.o
