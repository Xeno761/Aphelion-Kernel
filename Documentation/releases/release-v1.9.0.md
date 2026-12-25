<img src="../assets/release-v1.9.0.svg" alt="Aphelion Kernel v1.9.0" width="100%"/>

<p align="center">
  <b>Lenovo Idea Tab Pro 12.7 / Xiaoxin Pad Pro 12.7 2025</b> (<code>TB373FU</code> / <code>TB375FC</code>)<br/>
  Linux <code>6.1.183</code> · MT6897 · Neutron Clang <code>06092026</code> (LLVM 24, ThinLTO + ccache)
</p>

<br/>

### Summary

| Area | Changes |
| :--- | :--- |
| **Touch & Pen** | Wake reset for stuck `nt36532` touch state, activity-gated recalibration, refresh after pen lift, and contact release after repeated read errors. |
| **GPU & MT6897** | Mali-G615 `r44` release build (`CONFIG_MALI_DEBUG=n`) with adaptive power policy, DTS power-off timeout, and experimental async DVFS. `task_turbo` and `mtk_gpufreq_wrapper` stay stock. |
| **Memory & ZRAM** | `ARM64_CONTPTE` (with `CVE-2026-99875` & `CVE-2026-43486` fixes), `kcompressd`, `kshrink_slabd`, `le9uo`, `ZRAM-IR` v1.4, NEON LZ4, `zstd 1.5.7`, `LZ4KD` (default), `LZ4KDR` v1.5, and KSM `smart_scan`. |
| **Scheduler & Storage** | BORE 5.1.0, 144 Hz wakeup granularity, `aphelion_profile` linked to `sugov_ext` and `ged`, F2FS `critical_task_priority`, UFS clock gating `20 ms`, WriteBooster `40%`, and backported EROFS/RCU fixes. |
| **Network & Defaults** | BBRv3 (default, opt-in `TCP_PLB`), `HTCP`/`DCTCP`, TFO=3, ARM64 crypto extensions, `CONFIG_SUSPEND_SKIP_SYNC=y`, opt-in wakelock blocker, and `kasan=off` runtime guard. |

<br/>

### Downloads

| File | Notes |
| :--- | :--- |
| **AnyKernel3 ZIP** | Recommended — flash in recovery (replaces kernel inside `boot.img` only). |
| **Raw `Image`** | For manual `boot.img` repacking with `magiskboot`. |
| **SHA-256** | Attach checksums from the final CI run. |

<br/>

### Testing & Rollback

- Boot-tested on `TB373FU` across sequential builds before squash (final `v1.9.0` CI run pending).
- `GPU_DVFS_ASYNC` is enabled as experimental; `TCP_PLB` and `cpufreq_bouncing` default to off.
- Roll back by restoring your backup `boot.img` in recovery or with `fastboot flash boot boot.img`.

<p align="center">
  <a href="../features.md">Features</a> ·
  <a href="../../arch/arm64/configs/aphelion_defconfig">Defconfig</a> ·
  <a href="../flashing.md">Flashing &amp; Recovery</a> ·
  <a href="../../CHANGELOG.md">Changelog</a>
</p>
