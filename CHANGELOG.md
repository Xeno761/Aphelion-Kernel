# Changelog

All notable changes for Aphelion Kernel (`TB373FU` / `TB375FC`, MT6897). Every version string, default, and path below is verified directly against source and `arch/arm64/configs/aphelion_defconfig`.

## v1.9.0

- **Base:** Linux `6.1.183` (originally based on `6.1.138`, `android14-6.1` GKI compatible) · Vermagic `6.1.183-aphelion-v1.9.0+`
- **Toolchain:** Neutron Clang `06092026` (LLVM 24, ThinLTO + ccache), `-march=armv9-a -mtune=cortex-a715`

### Root, Hiding & Security
- `BakaSU` (`Xeno761/BakaSU` @ `bc8ff59e`) with `CONFIG_KSU_MULTI_MANAGER_SUPPORT=y` — 7 built-in manager certificates: **BakaSU**, **Official KernelSU**, **KernelSU Next** (primary + alt), **FinaSU** (+ dynamic manager), **SukiSU**, **MilKSU**, **WildKSU**.
- `SUSFS v2.4.0` (`CONFIG_KSU_SUSFS=y`): `SUS_PATH`, `SUS_MOUNT`, `SUS_KSTAT`, `SPOOF_UNAME`, `ENABLE_LOG`, `HIDE_KSU_SUSFS_SYMBOLS`, `SPOOF_CMDLINE_OR_BOOTCONFIG`, `OPEN_REDIRECT`, `SUS_MAP`, `PRIORITY_UID_FILTER`.
- `NoMount` (`CONFIG_NOMOUNT=y`), vendored `Baseband-guard` (`CONFIG_BBG=y`), and `Re:Kernel 11.7` (`CONFIG_REKERNEL=y`, GenL v1, passive until a compatible client attaches: `https://github.com/Sakion-Team/Re-Kernel`).
- `CONFIG_KASAN=y` + `CONFIG_KASAN_HW_TAGS=y` kept in defconfig for GKI struct ABI parity; `kasan=off` in cmdline disables runtime tag checking.

### Native MT6897 Stack & GPU (`Mali-G615 r44p1`)
- Built and audited **23 native modules** in-tree against stock ABI/kCFI baselines (`MISSING_CONSUMED_EXPORTS: 0`): `cpufreq_sugov_ext`, `cpufreq_bouncing`, `cpuqos_v3`, `load_track`, `uload_ind`, `extend_reclaim`, `scheduler`, `lenovohyperSched`, `mtk_core_ctl`, `powerhal_cpu_ctrl`, `mtk_perf_common`, `touch_boost`, `mtk_cm_mgr`, `mtk_cm_mgr_mt6897`, `mtk_qos`, `mtk_gpu_hal`, `mtk_gpu_qos`, `ged`, `mali_kbase_mt6897_r44`, `mtk_fpsgo`, `fpsgo`, `frs`, `nt36532`. `task_turbo.ko` and `mtk_gpufreq_wrapper.ko` stay stock.
- Switched `mali_kbase_mt6897_r44` to a release build (`CONFIG_MALI_DEBUG := n`, trimmed `MEMORY_DEBUG`, `DIAGNOSIS_MODE`, `POWER_TRANSITION_TIMEOUT_DEBUG`, `GPU_FREQUENCY_TRACE`), enabled `ADAPTIVE_POWER_POLICY` and `GLB_PWROFF_TIMEOUT`, and enabled experimental `GPU_DVFS_ASYNC`.
- Fixed `powerhal_cpu_ctrl` `freq_qos_add_request()` return check and added edge-triggered ADPF `<80%` headroom gating. Added read-only `/proc/fpsgo_aphelion`.

### Touch & Stylus (`driver/nt36xxx.c`)
- Permanent wake diag-mode reset (`TEST_MODE_2 → NORMAL_MODE → HOST_READY`), activity-gated periodic ReK (250 ms idle gap, 25 s min interval; zero idle/screen-off work, palm rejection kept), pen-exit refresh, and bounded awake-error contact/pen release after 3 consecutive errors (fixed fallthrough off-by-one bug).
- `RT prio 50` IRQ thread + `spi2` pump; read-only `/proc/nvt_health` (`CHECK_PEN_DATA_CHECKSUM=0` kept until firmware byte 79 is validated).

### Memory, ZRAM & Compression
- Enabled `CONFIG_ARM64_CONTPTE=y` (64 KB contiguous PTEs) with upstream fixes for `CVE-2026-99875` (`486d396b`) and `CVE-2026-43486` (`97c5550b`).
- Added `kcompressd` async swap writeback (default `24`, fixed writeback/lock/reclaim race), `kshrink_slabd` off-Prime global slab reclaim, `le9uo` (`15/10/3` with urgent-priority and swap-unavailable guards), and `KSM smart_scan` (default `1`).
- Upgraded `lib/zstd` from `1.4.10` to `1.5.7` (Linux `v6.15`, `-O3`), added `ZRAM-IR 1.4` (default `1`), `LZ4KD` (defconfig default), `LZ4KDR 1.5` (`kmalloc(2048)` hash table), and OnePlus `6.1.118` `lz4armv8.S` NEON acceleration (`may_use_simd()`, CFI-safe).
- Tuned `watermark_boost_factor=0`, `watermark_scale_factor=40`, `compaction_proactiveness=0`.

### Built-in Profiles & Scheduler
- Wired `/sys/kernel/aphelion_profile/mode` (`battery` / `balanced` / `performance` / `gaming`) across **11 live levers**: `PELT`, `sugov_ext` margins, `ged` DCS & DVFS margin, `mali` autosuspend, `core_ctl` offline throttle, `compaction_proactiveness`, `ZRAM-IR`, `vfs_cache_pressure`, `vmstat_interval`, and `dirty_writeback_interval`.
- `BORE`, 144 Hz CFS granularity (`4 / 0.5 / 0.5 / 0.3 ms`), `CACHE_HOT_BUDDY=false`, optional `cpufreq_bouncing` (`enable=0`), and `arch/arm64/lib/copy_page.S` synced to Linux `v6.12`.

### Storage, Networking & Extras
- `ADIOS`, `F2FS` `critical_task_priority` (`CAP_SYS_NICE`, `100..139`, `s_umount`-protected), UFS `clk_gating.delay_ms=20`, WriteBooster `40%`, backported `EROFS` buffer resize fix and `RCU_LAZY` shrink underflow fix.
- `BBRv3` (default `bbr`) + opt-in `TCP_PLB` (`0`, stored in `tcp_sock::android_kabi_reserved1`), `FQ`/`CAKE`, `HTCP`/`DCTCP`, `TFO=3`, `tcp_mtu_probing=1`, `WireGuard` (`=y`), `AmneziaWG` (`=m`), ARM64 Crypto CE (`AES_ARM64_CE_CCM`, `SHA1_ARM64_CE`, `SHA3_ARM64`, `NHPOLY1305_NEON`).
- `CONFIG_NTSYNC=y`, `BINFMT_MISC`, `OVERLAY_FS`, `FUSE`, `TUN`, `CGROUPS` + namespaces (`UTS`/`IPC`/`USER`/`PID`/`NET`) + `SECCOMP` (DroidSpaces/containers), USB serial/Ethernet/UVC/USBIP, `CONFIG_SUSPEND_SKIP_SYNC=y`, and opt-in RCU Boeffla wakelock blocker (empty by default).

## v1.8.0 (Baseline)

GKI `6.1.183` baseline with KMI/CRC verification (`android/kmi_baseline_v1.8.0.*`), `BORE`, `ADIOS`, `MGLRU`, `Re:Kernel`, `Baseband-guard`, `NoMount`, `SUSFS`, `NTSYNC`, `WireGuard`/`AmneziaWG`, and kernel-only AnyKernel3 packaging.
