# Changelog

Everything below is verified directly against `aphelion_defconfig` and source defaults.

## v1.9.0 — Changes Since v1.8.0

- **MT6897 modules:** Integrated 23 native modules in-tree against the stock ABI and kCFI baseline (`task_turbo.ko` and `mtk_gpufreq_wrapper.ko` remain stock).
- **GPU:** Switched `mali_kbase_mt6897_r44` to a release build (`CONFIG_MALI_DEBUG=n`), trimmed debug options, enabled `ADAPTIVE_POWER_POLICY` and `GLB_PWROFF_TIMEOUT`, and enabled `GPU_DVFS_ASYNC` as experimental.
- **Touch & stylus (`driver/nt36xxx.c`):** Wake diag-mode reset, activity-gated periodic recalibration (idle-safe, palm rejection kept), pen-exit refresh, and bounded awake-error contact/pen release (after 3 consecutive errors).
- **Memory & ZRAM:** Enabled `CONFIG_ARM64_CONTPTE=y` (with `CVE-2026-99875` and `CVE-2026-43486` fixes), `kcompressd` (default `24`), `kshrink_slabd` (off Prime core), `le9uo` (`15 / 10 / 3` with OOM/boot guards), `KSM smart_scan` (default `1`), `watermark_boost_factor=0`, `watermark_scale_factor=40`, `compaction_proactiveness=0`, `zstd 1.5.7`, `LZ4KD` (default), `LZ4KDR` v1.5, OnePlus `6.1.118` `lz4armv8.S` NEON, and `ZRAM-IR` v1.4 (default `1`).
- **Scheduler & profiles:** 144 Hz CFS granularity (`4 ms / 0.5 ms / 0.5 ms / 0.3 ms`), `CACHE_HOT_BUDDY=false`, `aphelion_profile` notifier wired to `sugov_ext` margins and `ged` DCS, `powerhal_cpu_ctrl` `freq_qos_add_request()` fix and edge-triggered ADPF headroom gating, and optional `cpufreq_bouncing` (`enable=0`).
- **Storage:** `F2FS` `critical_task_priority` (`s_umount`-protected), UFS clock gating `20 ms`, WriteBooster `40%`, and backported EROFS buffer resize fix.
- **Networking & system:** `BBRv3` (default) with optional `TCP_PLB` (`0`), `HTCP`/`DCTCP`, `TFO=3`, `tcp_mtu_probing=1`, ARM64 Crypto CE (`AES_CCM`, `SHA1`, `SHA3`, `NHPOLY1305_NEON`), `CONFIG_SUSPEND_SKIP_SYNC=y`, opt-in RCU Boeffla wakelock blocker, RCU lazy shrink fix, and `kasan=off` runtime guard.
- **Build pipeline:** Switched to Neutron Clang `06092026` (LLVM 24, ThinLTO + ccache) and set `CONFIG_LOCALVERSION="-aphelion-v1.9.0"`.

- **Root & hiding:** `BakaSU` (`Xeno761/BakaSU` @ `bc8ff59e`) with multi-manager support (BakaSU, Official KernelSU, KernelSU Next, FinaSU, SukiSU, MilKSU, WildKSU) and `SUSFS` (`SUS_PATH`, `SUS_MOUNT`, `SUS_KSTAT`, `SPOOF_UNAME`, `HIDE_KSU_SUSFS_SYMBOLS`, `SPOOF_CMDLINE_OR_BOOTCONFIG`, `OPEN_REDIRECT`, `SUS_MAP`, `PRIORITY_UID_FILTER`).

## v1.8.0 (Baseline)

GKI `6.1.183` baseline with KMI/CRC verification (`android/kmi_baseline_v1.8.0.*`), `BORE`, `ADIOS`, `MGLRU`, `Re:Kernel`, `Baseband-guard`, `NoMount`, `SUSFS`, `NTSYNC`, `WireGuard`/`AmneziaWG`, and kernel-only AnyKernel3 packaging.
