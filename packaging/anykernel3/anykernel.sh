### AnyKernel3 Ramdisk Mod Script
## Aphelion Kernel kernel-only boot image installer

### AnyKernel setup
# global properties
properties() { '
kernel.string=Aphelion Kernel (kernel-only boot image replacement)
do.devicecheck=1
do.modules=0
do.systemless=0
do.cleanup=1
do.cleanuponabort=0
device.name1=TB373FU
device.name2=TB375FC
device.name3=tb373fu
device.name4=tb375fc
supported.versions=
supported.patchlevels=
supported.vendorpatchlevels=
'; } # end properties

### AnyKernel install
# This package intentionally installs ONLY the kernel into the existing boot
# partition. It reads and repacks the on-device boot image with split_boot and
# flash_boot (never dump_boot/write_boot), preserving the existing ramdisk,
# header fields and AVB metadata. It must not ship or touch init_boot,
# vendor_boot, dtbo, vbmeta, vendor_dlkm or system_dlkm.
BLOCK=boot;
IS_SLOT_DEVICE=1;
PATCH_VBMETA_FLAG=auto;

. tools/ak3-core.sh;

split_boot;
flash_boot;
