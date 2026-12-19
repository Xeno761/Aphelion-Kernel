### AnyKernel3 Ramdisk Mod Script
## Aphelion Kernel kernel-only boot image installer

### AnyKernel setup
# global properties
properties() { '
kernel.string=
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

ui_print " ";
ui_print "   _        _        _ _           _  __                  _ ";
ui_print "  /_\\  _ __| |_  ___| (_)___ _ _  | |/ /___ _ _ _ _  ___| |";
ui_print " / _ \\| '_ \\ ' \\/ -_) | / _ \\ ' \\ | ' </ -_) '_| ' \\/ -_) |";
ui_print "/_/ \\_\\ .__/_||_\\___|_|_\\___/_||_||_|\\_\\___|_| |_||_\\___|_|";
ui_print "      |_|                                      by XenoOP   ";
ui_print "-----------------------------------------------------------";
ui_print " Target  : Lenovo Idea Tab Pro 12.7 (MT6897)";
ui_print " Native  : sugov | sched | ged | mali | fpsgo | nt36532";
ui_print " Mode    : Boot-only (stock vendor preserved)";
ui_print "-----------------------------------------------------------";
ui_print " ";
ui_print ">>> Unpacking stock boot image...";

split_boot;

ui_print ">>> Flashing AphelionKernel into boot...";

flash_boot;

ui_print " ";
ui_print "-----------------------------------------------------------";
ui_print "  [OK] AphelionKernel flashed cleanly.";
ui_print "  Reboot to apply.";
ui_print "-----------------------------------------------------------";
ui_print " ";
