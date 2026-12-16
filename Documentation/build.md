# Aphelion Kernel Build Guide

## 1. Prerequisites & Environment

- **Host OS:** Windows with WSL 2 (Ubuntu 22.04+).
- **Filesystem Rule:** All kernel sources and compilation output directories MUST reside strictly on native WSL ext4 (`/root/Aphelion-Kernel` and `/root/Aphelion-Kernel-out`). Never compile across `/mnt/c/`.
- **Toolchain:** Google AOSP Clang 17 (`clang-r487747c` / LLVM 17.0.2 with PGO+BOLT).

## 2. Compilation Commands

Run the automated build and release synchronization script:

```bash
# In WSL:
./scripts/build_and_release.sh
```

Or manually:

```bash
export ARCH=arm64
export SUBARCH=arm64
export PATH="/root/toolchains/clang-r487747c/bin:$PATH"
export KBUILD_BUILD_TIMESTAMP=''
export KBUILD_BUILD_USER='builder'
export KBUILD_BUILD_HOST='wsl'

cd /root/Aphelion-Kernel
make ARCH=arm64 LLVM=1 O=/root/Aphelion-Kernel-out aphelion_defconfig
make -j$(nproc) ARCH=arm64 LLVM=1 O=/root/Aphelion-Kernel-out CC="ccache clang" Image
```

## 3. Incremental Acceleration

- **Kbuild `.o` Preservation:** Intermediate `.o` and `.cmd` object files are permanently preserved in `/root/Aphelion-Kernel-out`. For minor code changes or defconfig tweaks, incremental builds complete in **5 to 15 seconds**.
- **ccache:** Secondary cache layer configured at 40 GB (`~/.ccache`) with compression and neutralized timestamps.

## 3.5 GitHub Actions Remote Build

For slow local devices, the repository includes
`.github/workflows/build.yml` for standard GitHub-hosted Ubuntu runners.

- Trigger manually from **Actions -> Aphelion Kernel Build -> Run workflow**,
  selecting the branch containing the workflow. Optionally provide a separate
  branch/tag/commit in `ref` and choose whether to build in-tree modules.
- The workflow downloads the pinned AOSP Clang 17 toolchain
  (`clang-r487747c`, AOSP prebuilt commit
  `425c8149f17c8d9914bf690b4d5abe45a13fb993`), verifies its integrity, restores
  toolchain/ccache caches, applies `aphelion_defconfig` with `olddefconfig`,
  builds `Image` (and modules when requested), and uploads:
  - `aphelion-build-logs` (always, including failed builds)
  - `aphelion-kernel` (`Image`, `System.map`, symvers, `kernel.config`, config
    files, build metadata, `SHA256SUMS`)
  - `aphelion-modules` (`modules.tar.gz`, when built)
- `build-info.txt` records the exact commit, compiler/linker versions, build
  duration, cache statistics and runner resource/disk reports.
- The workflow has read-only repository permissions and requires no secrets;
  runs and artifacts are publicly visible on a public repository.
- No DTB/DTBO artifact is produced (no MT6897 board DTS in this tree; the
  device uses stock DTBO/vendor_boot), and no installation ZIP is produced
  (existing packaging is `boot.img` repacking with `magiskboot` + `avbtool`).

## 4. Standalone Touch Fix & Vendor Boot Repacking

If you encounter touch unresponsiveness or touchscreen driver initialization failure, the Novatek NT36532 touch fix can be compiled and baked directly into `vendor_boot.img`:

```bash
# In WSL:
./scripts/repack_vendor_boot.sh [path/to/stock_vendor_boot.img] [--flash]
```

This compiles the touch fix in `driver/nt36532.ko` independently against kernel symbols, injects it into the vendor ramdisk, re-signs the image with AVB, and outputs `released/vendor_boot.img`.
