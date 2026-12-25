# Aphelion Kernel v1.9.0 — Feature Catalog & Status

Source of truth: [`arch/arm64/configs/aphelion_defconfig`](../arch/arm64/configs/aphelion_defconfig) and [`scripts/build_aphelion_native.sh`](../scripts/build_aphelion_native.sh).

## Status Legend

| Status | Meaning |
| :--- | :--- |
| **Enabled by default** | Present and active out of the box |
| **Included (selectable)** | Compiled in; switchable via sysfs/procfs |
| **Optional (off by default)** | Compiled in, inactive until explicitly enabled |
| **Experimental** | Active on current release candidate; monitor on device |
| **Stock** | Intentionally left to the vendor `.ko` module |

---

## 01 — Touch & Interaction (`driver/nt36xxx.c`)

| Feature | Status | Details / Tunable |
| :--- | :--- | :--- |
| Wake diag-mode reset (`TEST_MODE_2 → NORMAL_MODE → HOST_READY`) | Enabled by default | Clears stuck Novatek touch state in `nvt_restore_cmd_func()` |
| Activity-gated periodic ReK | Enabled by default | Requires real touch activity, 250 ms idle gap, 25 s min interval; zero work when idle/screen-off; palm rejection preserved |
| Pen-exit refresh | Enabled by default | Schedules `nvt_rek_schedule(250)` after stylus lift |
| Bounded awake-error contact/pen release | Enabled by default | Releases contacts/pen after 3 consecutive awake `XFER_ERROR` frames |
| RT IRQ + RT SPI message pump | Enabled by default | `irq/56-NVT-ts` and `spi2` pump at `RT prio 50` |
| `/proc/nvt_health` diagnostics | Enabled by default | Read-only error/lock/frame telemetry |
| `CHECK_PEN_DATA_CHECKSUM` | Optional (off by default) | Left `0` until firmware byte 79 is validated |

---

## 02 — Native MediaTek MT6897 Integration

23 embedded native modules (built against stock ABI/kCFI):
`cpufreq_sugov_ext`, `cpufreq_bouncing`, `cpuqos_v3`, `load_track`, `uload_ind`, `extend_reclaim`, `scheduler`, `lenovohyperSched`, `mtk_core_ctl`, `powerhal_cpu_ctrl`, `mtk_perf_common`, `touch_boost`, `mtk_cm_mgr`, `mtk_cm_mgr_mt6897`, `mtk_qos`, `mtk_gpu_hal`, `mtk_gpu_qos`, `ged`, `mali_kbase_mt6897_r44`, `mtk_fpsgo`, `fpsgo`, `frs`, `nt36532`.

| Feature | Status | Details / Tunable |
| :--- | :--- | :--- |
| `mali_kbase_mt6897_r44` release build | Enabled by default | `CONFIG_MALI_DEBUG := n`; trimmed `MEMORY_DEBUG`, `DIAGNOSIS_MODE`, `POWER_TRANSITION_TIMEOUT_DEBUG`, `GPU_FREQUENCY_TRACE` |
| `CONFIG_MALI_MTK_ADAPTIVE_POWER_POLICY` | Enabled by default | Adapts CSF MCU power-off timing to frame cadence |
| `CONFIG_MALI_MTK_GLB_PWROFF_TIMEOUT` | Enabled by default | Uses platform DTS timeout instead of hardcoded 800 µs |
| `CONFIG_MALI_MTK_GPU_DVFS_ASYNC` | Experimental | Async top/stack GPU OPP scaling counters |
| `powerhal_cpu_ctrl` QoS + edge-triggered ADPF | Enabled by default | `/proc/perfmgr_aphelion/cpu_ctrl/perfserv_freq` (all 3 clusters) |
| `/proc/fpsgo_aphelion` | Enabled by default | Read-only render slot / EMA quota telemetry |
| `aphelion_profile` notifier chain | Enabled by default | `/sys/kernel/aphelion_profile/mode` tunes PELT, `sugov_ext` margins, `ged` DCS & DVFS margin, `mali` autosuspend, `core_ctl` offline throttle, `compaction_proactiveness`, `zram_recomp_immediate`, `vfs_cache_pressure`, `vmstat_interval`, and `dirty_writeback_interval` |
| `cpufreq_bouncing` anti-bounce hold | Optional (off by default) | Bounded down-rate hold window (`enable=0`) |
| `touch_boost` | Optional (off by default) | `boost_opp_cluster_*=-1` default; runtime tunable under `/proc/touch_boost/` |
| `task_turbo.ko` / `mtk_gpufreq_wrapper.ko` | Stock | Intentionally kept stock for stability and GPUEB SRAM safety |

---

## 03 — Memory, ZRAM & Compression

| Feature | Status | Details / Tunable |
| :--- | :--- | :--- |
| `CONFIG_ARM64_CONTPTE` (64 KB ContPTE) | Enabled by default | Includes `CVE-2026-99875` and `CVE-2026-43486` fixes |
| `CONFIG_LRU_GEN` (MGLRU) | Enabled by default | Multi-generational LRU |
| `le9uo` working-set protection | Enabled by default | `/proc/sys/vm/{workingset_protection=1, anon_min_ratio=15, clean_low_ratio=10, clean_min_ratio=3}` with OOM/boot guards |
| `kcompressd` async ZRAM offload | Enabled by default | `/proc/sys/vm/kcompressd` (default `24`, range `0..256`); no `pglist_data` change |
| `kshrink_slabd` async global slab reclaim | Enabled by default | Pinned off Prime core (`cpu 7`) |
| `ZRAM-IR` v1.4 immediate recompression | Enabled by default | `/proc/sys/vm/zram_recomp_immediate` (default `1`, range `0..3`) |
| `LZ4KD` (`CONFIG_CRYPTO_LZ4KD=y`) | Enabled by default | `CONFIG_ZRAM_DEF_COMP="lz4kd"` (if ROM init does not override) |
| `LZ4KDR` v1.5 (`CONFIG_CRYPTO_LZ4KDR=y`) | Included (selectable) | Uses `kmalloc(2048)` hash table |
| `lz4armv8.S` NEON acceleration | Enabled by default | OnePlus 6.1.118 implementation, CFI-safe, `may_use_simd()` guarded |
| `lib/zstd 1.5.7` | Enabled by default | Upgraded from 1.4.10 (Linux v6.15), `-O3` |
| `KSM` `smart_scan` | Enabled by default | `/sys/kernel/mm/ksm/smart_scan` (`1`), exponential backoff |
| Watermarks / compaction | Enabled by default | `watermark_boost_factor=0`, `watermark_scale_factor=40` (ROM may adjust), `compaction_proactiveness=0` |

---

## 04 — Storage, Scheduler, Power & Networking

| Feature | Status | Details / Tunable |
| :--- | :--- | :--- |
| `F2FS` `critical_task_priority` | Enabled by default | `/sys/fs/f2fs/<disk>/critical_task_priority` (`CAP_SYS_NICE`, `[100, 139]`, `s_umount`-protected) |
| UFS power & WriteBooster | Enabled by default | `clk_gating.delay_ms=20`, `wb_flush_threshold=40%` |
| `EROFS` global buffer resize fix | Enabled by default | Backported fix |
| `BORE 5.1.0` + 144 Hz CFS granularity | Enabled by default | `latency=4ms`, `min_gran=0.5ms`, `wakeup_gran=0.5ms`, `migration_cost=0.3ms`, `CACHE_HOT_BUDDY=false` |
| `CONFIG_SUSPEND_SKIP_SYNC=y` | Enabled by default | Reversible via `/sys/power/sync_on_suspend` |
| RCU Boeffla wakelock blocker | Optional (off by default) | `/sys/class/misc/boeffla_wakelock_blocker/wakelock_blocker` |
| `RCU_LAZY` + shrink underflow fix | Enabled by default | `rcutree.enable_rcu_lazy=1` |
| ARM64 Crypto CE | Enabled by default | `AES_ARM64_CE_CCM`, `SHA1_ARM64_CE`, `SHA3_ARM64`, `NHPOLY1305_NEON` |
| `BBRv3` + `HTCP` + `DCTCP` | Enabled by default | `CONFIG_DEFAULT_TCP_CONG="bbr"`, `TFO=3`, `tcp_mtu_probing=1` |
| `BBRv3` `TCP_PLB` | Optional (off by default) | `/sys/module/tcp_bbr/parameters/plb_enabled` (`0`), uses `tcp_sock::android_kabi_reserved1` |
| `kasan=off` runtime guard | Enabled by default | `CONFIG_KASAN=y` / `CONFIG_KASAN_HW_TAGS=y` retained for GKI struct ABI parity |

---

## 05 — Root, Containers & System Extras

| Feature | Status | Details / How to Use |
| :--- | :--- | :--- |
| `Re:Kernel` (`CONFIG_REKERNEL=y`) | Enabled by default | Watches `cgroup` freezer, Binder, signal, and netfilter events and notifies a compatible userspace tombstone/freezer daemon over Generic Netlink so frozen background apps are briefly woken instead of killed or hanging. Stays passive until a userspace client attaches. Upstream: [Sakion-Team/Re-Kernel](https://github.com/Sakion-Team/Re-Kernel) |
| `NoMount` (`CONFIG_NOMOUNT=y`) | Enabled by default | In-tree mountless path redirection support |
| `Baseband-guard` (`CONFIG_BBG=y`) | Enabled by default | Vendored in-tree (`Baseband-guard/`) |
| `BakaSU` / `KernelSU` + `SUSFS` (`CONFIG_KSU=y`) | Enabled by default | Submodule `Xeno761/BakaSU` (`bc8ff59e`), multi-manager (BakaSU, Official KernelSU, KernelSU Next, FinaSU, SukiSU, MilKSU, WildKSU, plus FinaSU dynamic manager), `CONFIG_KSU_SUSFS=y` (`SUS_PATH`, `SUS_MOUNT`, `SUS_KSTAT`, `SPOOF_UNAME`, `HIDE_KSU_SUSFS_SYMBOLS`, `SPOOF_CMDLINE_OR_BOOTCONFIG`, `OPEN_REDIRECT`, `SUS_MAP`, `PRIORITY_UID_FILTER`) |
| `WireGuard` / `AmneziaWG` | Enabled (`=y` / `=m`) | Built-in `WireGuard` and loadable `AmneziaWG` module |
| Container / DroidSpaces support | Enabled by default | `CGROUPS`, `NAMESPACES` (`UTS`/`IPC`/`USER`/`PID`/`NET`), `SECCOMP`, `OVERLAY_FS`, `BINFMT_MISC` |
