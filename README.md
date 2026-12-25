<img src="Documentation/assets/banner.svg" alt="Aphelion Kernel — Lenovo Idea Tab Pro 12.7 (TB373FU / TB375FC)" width="100%"/>

<p align="center">
  <a href="https://github.com/Xeno761/Aphelion-Kernel/releases/latest"><img src="https://img.shields.io/github/v/release/Xeno761/Aphelion-Kernel?label=Release&color=D9A441&labelColor=0C0F14&style=flat-square" alt="Latest release"/></a>
  <a href="https://github.com/Xeno761/Aphelion-Kernel/releases"><img src="https://img.shields.io/github/downloads/Xeno761/Aphelion-Kernel/total?label=Downloads&color=343B48&labelColor=0C0F14&style=flat-square" alt="Total downloads"/></a>
  <img src="https://img.shields.io/badge/Kernel-6.1.183-343B48?labelColor=0C0F14&style=flat-square" alt="Linux 6.1.183"/>
  <img src="https://img.shields.io/badge/SoC-MT6897-343B48?labelColor=0C0F14&style=flat-square" alt="MT6897"/>
  <img src="https://img.shields.io/badge/License-GPL--2.0-343B48?labelColor=0C0F14&style=flat-square" alt="GPL-2.0"/>
</p>

<p align="center">
  Custom Linux 6.1 kernel for the <b>Lenovo Idea Tab Pro 12.7</b> / <b>Xiaoxin Pad Pro 12.7 2025</b>.<br/>
  Tested on TB373FU with Android 14 stock vendor modules. Thermal, charging, camera, audio, and radio drivers remain stock.
</p>

<br/>

### What changed

| Area | Summary |
| :--- | :--- |
| **Touch & Pen** | Fixes stuck touch state after wake, avoids idle recalibration wakeups, refreshes after stylus lift, and releases contacts after repeated read errors (`nt36532`, RT IRQ/SPI). |
| **GPU & Platform** | Switches the Mali-G615 driver to a release build with adaptive power policy and DTS power-off timeout. Builds MT6897 scheduler, FPSGO, GED, and PowerHAL control modules in-tree. |
| **Memory & ZRAM** | Adds 64 KB contiguous PTEs (`ARM64_CONTPTE`), background swap compression (`kcompressd`), off-prime slab reclaim (`kshrink_slabd`), `zstd 1.5.7`, `LZ4KD` (default), `LZ4KDR`, ARM64 NEON LZ4, `ZRAM-IR`, MGLRU, `le9uo`, and KSM `smart_scan`. |
| **Scheduler & Storage** | BORE scheduler, 144 Hz wakeup granularity, switchable power profiles (`battery` / `balanced` / `performance` / `gaming`), ADIOS I/O scheduler, F2FS priority support, and adjusted UFS power/WriteBooster defaults. |
| **Network & Apps** | BBRv3 TCP congestion control (default, optional `TCP_PLB`), WireGuard / AmneziaWG, `NTSYNC` for Windows translation layers, `BINFMT_MISC`, `OVERLAY_FS`, `FUSE`, `TUN`, and external USB device drivers. |
| **Root & Extras** | Multi-manager root support (BakaSU, Official KernelSU, KernelSU Next, FinaSU, SukiSU, MilKSU, WildKSU) with SUSFS, NoMount, Baseband-guard, Re:Kernel, and an optional wakelock blocker (empty by default). |

<br/>

### Install

Back up your current `boot.img` before flashing.

1. Download the **AnyKernel3 ZIP** from [Releases](https://github.com/Xeno761/Aphelion-Kernel/releases).
2. Flash it in OrangeFox or TWRP. It only replaces the kernel inside `boot.img` and does not touch `dtbo`, `vbmeta`, `vendor_boot`, `vendor_dlkm`, or `system_dlkm`.
3. Reboot.

To revert to stock, restore your backup `boot.img` in recovery or run `fastboot flash boot boot.img`.

<br/>

### Profiles

No kernel manager app is required. Switch profiles with root via sysfs:

```bash
# Check current profile (default: balanced)
cat /sys/kernel/aphelion_profile/mode

# Switch: battery | balanced | performance | gaming (or 0..3; default/reset -> balanced)
su -c 'echo gaming > /sys/kernel/aphelion_profile/mode'

# View applied parameters
cat /sys/kernel/aphelion_profile/status
```

<br/>

### Compatibility

| | |
| :--- | :--- |
| **Devices** | `TB373FU` (Wi-Fi) · `TB375FC` (sister `peridot` variant) |
| **Kernel** | Linux `6.1.183` GKI (originally based on `6.1.138`, `android14-6.1` compatible) |
| **Toolchain** | Neutron Clang `06092026` (LLVM 24, ThinLTO + ccache) |
| **Left stock** | `task_turbo.ko`, `mtk_gpufreq_wrapper.ko`, thermal, PMIC, charging, camera, audio, radio |
| **Defaults** | `CONFIG_SUSPEND_SKIP_SYNC=y` (`/sys/power/sync_on_suspend`) · `kasan=off` (keeps GKI struct ABI) |

<br/>

### Documentation

- **[Features & Tunables](Documentation/features.md)** — full list of features, defaults, experimental flags, and sysfs/procfs paths.
- **[v1.9.0 Release Notes](Documentation/releases/release-v1.9.0.md)** — summary, downloads, testing status, and rollback notes.
- **[Flashing & Recovery](Documentation/flashing.md)** — AnyKernel3 flashing, fastbootd checks, and manual `magiskboot` repacking.
- **[Build Guide](Documentation/build.md)** — toolchain setup, build commands, and KMI validation.
- **[Changelog](CHANGELOG.md)** — changes from `v1.8.0` to `v1.9.0`.
