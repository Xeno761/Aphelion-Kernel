# Aphelion Kernel Build Guide

## 1. Prerequisites & Environment

- **Host OS:** Windows with WSL 2 (Ubuntu 22.04+) or Linux x86-64.
- **Filesystem Rule:** All kernel sources and compilation output directories MUST reside strictly on native WSL ext4 (`/root/Aphelion-Kernel` and `/root/Aphelion-Kernel-out`). Never compile across `/mnt/c/`.
- **Toolchain:** Google AOSP Clang 17 (`clang-r487747c` / LLVM 17.0.2 with PGO+BOLT), AOSP prebuilt commit `425c8149f17c8d9914bf690b4d5abe45a13fb993`. Do not substitute another compiler for release builds.
- **Kernel baseline:** Linux `6.1.183`, arm64 GKI/ACK tree with `KernelSU` and `Baseband-guard` submodules pinned by `.gitmodules`.

## 2. Deterministic Build Identity and Vermagic

The known-good Aphelion release and vermagic are:

```text
UTS_RELEASE = 6.1.183-aphelion-v1.8.0+
vermagic    = 6.1.183-aphelion-v1.8.0+ SMP preempt mod_unload modversions aarch64
```

`CONFIG_LOCALVERSION` in `arch/arm64/configs/aphelion_defconfig` is
`"-aphelion-v1.8.0"` and `CONFIG_LOCALVERSION_AUTO` is not set. The extra
`+` comes from `scripts/setlocalversion` because the repository is not at a
clean annotated/signed tag. To make the suffix deterministic regardless of
whether `v1.8.0` is a lightweight tag or new commits were added, always build
with:

```bash
export LOCALVERSION=+
```

Leaving `LOCALVERSION` unset is not sufficient for reproducible CI, and
setting `LOCALVERSION` to an empty string removes `+` and causes vermagic/CRC
drift against the known-good baseline. The build must also use a non-empty,
deterministic timestamp; an empty `KBUILD_BUILD_TIMESTAMP` makes
`init/Makefile` fall back to the current clock time. CI and
`scripts/build_and_release.sh` use the checked-out commit committer time:

```bash
commit_epoch="$(git log -1 --format=%ct)"
export KBUILD_BUILD_TIMESTAMP="$(date -u -d "@${commit_epoch}" '+%a %b %d %H:%M:%S UTC %Y')"
export KBUILD_BUILD_USER=builder
export KBUILD_BUILD_HOST=wsl
```

Do not enable unsafe ccache sloppiness settings such as `file_macro`,
`time_macros`, `include_file_mtime` or `include_file_ctime`; CI explicitly
resets sloppiness to empty and keeps only safe compression settings.

## 3. Compilation Commands

Run the local automated build and release synchronization script (requires the
local WSL toolchain, vendor symbol trees and stock boot template):

```bash
# In WSL:
./scripts/build_and_release.sh
```

Or manually:

```bash
export ARCH=arm64
export SUBARCH=arm64
export LOCALVERSION=+
export PATH="/root/toolchains/clang-r487747c/bin:$PATH"
commit_epoch="$(git log -1 --format=%ct)"
export KBUILD_BUILD_TIMESTAMP="$(date -u -d "@${commit_epoch}" '+%a %b %d %H:%M:%S UTC %Y')"
export KBUILD_BUILD_USER='builder'
export KBUILD_BUILD_HOST='wsl'

cd /root/Aphelion-Kernel
make ARCH=arm64 LLVM=1 O=/root/Aphelion-Kernel-out aphelion_defconfig
make ARCH=arm64 LLVM=1 O=/root/Aphelion-Kernel-out olddefconfig
make -j"$(nproc)" ARCH=arm64 LLVM=1 O=/root/Aphelion-Kernel-out CC="ccache clang" Image modules
```

`aphelion_defconfig` is the build source of truth. `aphelion_release.config` is
preserved and validated separately; it is not applied by the existing scripts.
Required config invariants include `CONFIG_MODULES=y`, `CONFIG_MODVERSIONS=y`,
`CONFIG_MODULE_SIG_SHA1=y`, `CONFIG_MODULE_SIG_HASH="sha1"`,
`CONFIG_RANDSTRUCT_NONE=y`, `CONFIG_LOCALVERSION="-aphelion-v1.8.0"` and
`CONFIG_LOCALVERSION_AUTO` unset; `CONFIG_ZERO_CALL_USED_REGS`,
`CONFIG_SLUB_DEBUG`, `CONFIG_WQ_WATCHDOG` and `CONFIG_PM_DEBUG` must remain
disabled. CI fails explicitly if any invariant is missing or violated.

## 4. Incremental Acceleration

- **Kbuild `.o` Preservation:** Intermediate `.o` and `.cmd` object files are preserved in `/root/Aphelion-Kernel-out`. Incremental builds are much faster.
- **ccache:** Local releases use `~/.ccache` (40 GB default) with compression and no sloppiness flags. GitHub Actions defaults to a 5 GB ccache cap (configurable `1`-`8` GiB) to stay within the 10 GB total repository cache limit alongside the pinned toolchain cache.

## 5. KMI, CRC and Vermagic Validation

The workflow validates build artifacts before uploading anything using
`scripts/validate_kmi.py` and pinned read-only baselines:

- `android/kmi_baseline_v1.8.0.symvers` — known-good `vmlinux.symvers`
  (15,376 symbols; SHA-256
  `3ca632631862e090ab7f1507775a81cc44ab7f4ead2c8da90d9a1587cfa24e97`).
- `android/kmi_baseline_v1.8.0.vermagic` — known-good vermagic line
  (SHA-256 `3052a2df35b30a3a1d54eebdfd0e2683fa1ba83ce3a2dbcda6910aafc978ea78`).
- `android/abi_gki_aarch64` and `android/abi_gki_aarch64_mtk` — KMI symbol lists.
- `android/abi_gki_aarch64.stg` — ABI STG used for symbol presence reporting.

Validation enforces all of the following and fails the build on any error:

1. Every baseline exported symbol and CRC matches the new `vmlinux.symvers`
   (including `module_layout`; known-good CRC `0x3747ecf0`).
2. All KMI symbols are present in the build's exports. For `image` mode only,
   symbols absent from the baseline and provided by in-tree modules
   (`arc4_crypt`, `arc4_setkey`, `hci_cmd_sync_status`) may be deferred; in
   `device_ready`/`release` mode `Module.symvers` and every built `.ko` are
   validated.
3. Computed vermagic from `.config` + `utsrelease` matches the baseline, the
   `Image` banner/UTS_RELEASE matches, and every built `.ko` has the exact
   expected `vermagic=` in `.modinfo` plus `__versions` with
   `CONFIG_MODVERSIONS=y`.
4. All KMI symbols exist in the STG. STG CRC equality is reported for
   diagnostics but not enforced because the known-good Aphelion baseline itself
   differs from the AOSP STG CRCs (1,121/3,592 KMI CRCs match); baseline CRC
   equality is the authoritative compatibility gate.

`kernel/module/version.c` has permissive hooks (`check_version`,
`check_modstruct_version`, `same_magic`; empty `module_layout`). They mask CRC
and vermagic drift at module load time, so build-time validation above is
mandatory and these hooks must not be weakened or used as an alternative to
preserving `ANDROID_KABI_USE`/genksyms compatibility.

## 6. GitHub Actions Remote Build

Workflow: `.github/workflows/build.yml`, trigger `workflow_dispatch` only.
Repository permissions are read-only (`contents: read`) and no secrets or
private keys are used. Public repository runs, logs and artifacts are publicly
visible.

### Inputs

- `ref` — branch, tag or commit to build (blank = selected workflow branch).
- `mode` — one of:
  - `targeted` — configure + compile only listed `.o` targets (default:
    `net/wireless/nl80211.o drivers/net/ppp/ppp_generic.o`).
  - `image` — configure + build `Image` and validate its KMI/CRC/vermagic.
  - `device_ready` — single `make ... Image modules` build, strict KMI/CRC/
    vermagic validation including all `.ko`, plus kernel-only AnyKernel3 ZIP.
  - `release` — same as `device_ready` plus clean tracked-tree check and
    release manifest.
- `targets` — space-separated safe `.o` paths for `targeted` mode.
- `ccache_max_gib` — integer `1`-`8`, default `5`.

### Jobs and verification

- **lint job:** installs `shellcheck` and pinned `actionlint v1.7.7`
  (archive SHA-256
  `023070a287cd8cccd71515fedc843f1985bf96c436b7effaecce67290e7e0757`), runs
  `actionlint -shellcheck=shellcheck .github/workflows/build.yml`, shellchecks
  `scripts/build_anykernel_zip.sh` and `scripts/build_and_release.sh`, and
  byte-compiles `scripts/validate_kmi.py`.
- **build job:** checks out source, records exact commit/submodules, frees disk
  space, requires >=12 GiB free, installs build dependencies, restores the
  pinned AOSP Clang toolchain cache, verifies regular files AND symlink targets
  for the key tools (`clang`, `clang++`, `clang-17`, `lld`, `llvm-ar`,
  `llvm-nm`, `llvm-objcopy`, `llvm-objdump`, `llvm-readobj`,
  `llvm-symbolizer`, `AndroidVersion.txt`, and `ld.lld`, `llvm-ranlib`,
  `llvm-readelf`, `llvm-strip` symlinks), then saves toolchain and ccache with
  separate `actions/cache/restore` and `actions/cache/save` steps. ccache is
  saved even after failed compiles.
- Action pins: `actions/checkout@11d5960a326750d5838078e36cf38b85af677262`
  (v4.4.0), `actions/cache/restore@0057852bfaa89a56745cba8c7296529d2fc39830`
  and `actions/cache/save@0057852bfaa89a56745cba8c7296529d2fc39830` (v4.3.0),
  `actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02`
  (v4.6.2).

### Artifacts and checksums

Successful kernel artifacts are uploaded separately from always-available
failed-build diagnostics; every distributed directory has a `SHA256SUMS`
verified with `sha256sum -c` (checksum failures fail the job):

- `aphelion-build-logs` (always, diagnostics): configure/build/toolchain logs,
  `build-info.txt`, KMI validation output, runner/disk/ccache reports,
  configured config snapshots.
- `aphelion-kernel` (successful `image`/`device_ready`/`release`): `Image`,
  `System.map`, `vmlinux.symvers`, `Module.symvers` when built, configs,
  validation/build reports, release manifest, `SHA256SUMS`.
- `aphelion-modules` (`device_ready`/`release`): deterministic
  `modules.tar.gz` of built `.ko` files, `SHA256SUMS`.
- `aphelion-anykernel3` (`device_ready`/`release`): deterministic kernel-only
  AnyKernel3 ZIP, `.sha256` sidecar, `package-info.txt`, `SHA256SUMS`.

No DTB/DTBO artifact is produced: no MT6897 board DTS exists in
`arch/arm64/boot/dts`; the device uses stock DTBO/vendor_boot. Private boot
templates, signing keys, AI/research files, prompts, logs and credentials are
never packaged or published.

## 7. Kernel-only AnyKernel3 Recovery ZIP

`scripts/build_anykernel_zip.sh` packages a pinned AnyKernel3
(`41f04bdb4ee30a44e429c2c1131d5e8bb32b15f1`, archive SHA-256
`792b37fec7d1221570a4f1deb777a2d2cb8261596b1465a70bd7abfb30e268a2`) using
`packaging/anykernel3/anykernel.sh`. The ZIP contains only the allowlisted
payload:

- `Image`
- `anykernel.sh`
- `META-INF/com/google/android/update-binary`
- `META-INF/com/google/android/updater-script`
- `tools/{ak3-core.sh,busybox,fec,httools_static,lptools_static,magiskboot,magiskpolicy,snapshotupdater_static}`
- `LICENSE`

The installer uses `BLOCK=boot`, `IS_SLOT_DEVICE=1`, `do.devicecheck=1`
(TB373FU/TB375FC and lowercase variants), `do.modules=0`,
`do.systemless=0`, `PATCH_VBMETA_FLAG=auto`, and executes only
`split_boot; flash_boot;`. It reads and repacks the existing on-device `boot`
partition, replacing its kernel while preserving the existing ramdisk/header
fields and AVB flags. It does not ship or touch `init_boot`, `vendor_boot`,
`dtbo`, `vbmeta`, `vendor_dlkm` or `system_dlkm`, and does not use
`write_boot`. The script verifies upstream AnyKernel3 file hashes, the Image
release/banner, allowlists every ZIP entry, writes a `.sha256` sidecar and
verifies it:

```bash
scripts/build_anykernel_zip.sh \
  --image out/arch/arm64/boot/Image \
  --output dist/aphelion-kernel.zip \
  --expected-release 6.1.183-aphelion-v1.8.0+ \
  --anykernel3-archive /path/to/AnyKernel3-41f04bdb4ee30a44e429c2c1131d5e8bb32b15f1.tar.gz
```

Compilation or packaging success is not boot, vendor-module-load or
performance validation. Always keep a verified stock `boot` backup and follow
`Documentation/flashing.md`; do not flash or reboot without explicit user
approval.
