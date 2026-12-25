<img src="../assets/release-v1.9.0.svg" alt="Aphelion Kernel v1.9.0" width="100%"/>

### Summary

| Area | Changes |
| :--- | :--- |
| **Touch & Pen** | Wake reset for stuck `nt36532` touch state, activity-gated recalibration, refresh after pen lift, and bounded contact release after repeated read errors (`nt36532`, RT IRQ/SPI `prio 50`). |
| **GPU & MT6897** | Mali-G615 `r44` release build (`CONFIG_MALI_DEBUG=n`) with adaptive power policy, DTS power-off timeout, and experimental async DVFS. 23 MT6897 modules built in-tree; `task_turbo` and `mtk_gpufreq_wrapper` stay stock. |
| **Memory & ZRAM** | `ARM64_CONTPTE` (64 KB contiguous PTEs with `CVE-2026-99875` & `CVE-2026-43486` fixes), `kcompressd`, `kshrink_slabd`, `le9uo` (`15/10/3` with urgency guard), `ZRAM-IR` v1.4, NEON LZ4, `zstd 1.5.7`, `LZ4KD` (default), `LZ4KDR` v1.5, and KSM `smart_scan`. |
| **Scheduler & Storage** | BORE 5.1.0, 144 Hz wakeup granularity, `aphelion_profile` controlling 11 live levers (`PELT`, `sugov_ext`, `ged` DCS & DVFS margin, `mali` autosuspend, `core_ctl`, `compaction`, `ZRAM-IR`, `vfs_cache_pressure`, `vmstat`, `dirty_wb`), F2FS `critical_task_priority`, UFS clock gating `20 ms`, WriteBooster `40%`, and EROFS/RCU fixes. |
| **Network & System** | BBRv3 (default, opt-in `TCP_PLB`), `HTCP`/`DCTCP`, `TFO=3`, ARM64 crypto extensions, `Re:Kernel`, `NoMount`, `Baseband-guard`, `BakaSU` (`bc8ff59e`) with multi-manager (BakaSU, Official KernelSU, KernelSU Next, FinaSU, SukiSU, MilKSU, WildKSU) + `SUSFS`, `WireGuard`/`AmneziaWG`, DroidSpaces/container namespaces, `CONFIG_SUSPEND_SKIP_SYNC=y`, opt-in wakelock blocker, and `kasan=off` runtime guard. |

<br/>

### Built-in Profiles

No kernel manager app required. Switch profiles with root:

```bash
cat /sys/kernel/aphelion_profile/mode
su -c 'echo gaming > /sys/kernel/aphelion_profile/mode'   # battery | balanced | performance | gaming
cat /sys/kernel/aphelion_profile/status
```

<br/>

### Downloads

| File | Purpose |
| :--- | :--- |
| **`Aphelion-Kernel-v1.9.0-02fea6eb043b-MT6897.zip`** | **Recommended** — AnyKernel3 flashable ZIP (replaces kernel `Image` in `boot.img` only). |
| **`Image`** | Raw kernel `Image` for manual `boot.img` repacking (see steps below). |

```text
57f664c2f2c33c2164528624c2e843e2d415e52962b2c0f153c5d85e24ed74cb  Aphelion-Kernel-v1.9.0-02fea6eb043b-MT6897.zip
2cbd901e6d70d3cde92fc8f5cf57ce2646bdc91b5d19f2297a1b775d62caee99  Image
```

**Manual `boot.img` repack (`Image`):**
```bash
magiskboot unpack boot.img && cp -f Image kernel && magiskboot repack boot.img
fastboot flash boot new-boot.img
```
Full guide: [`Documentation/flashing.md`](../flashing.md)

<br/>

### Verification & Rollback

- **Boot-verified on `TB373FU`:** `6.1.183-aphelion-v1.9.0+` (commit `02fea6eb0`), profile switching verified live across `battery` / `balanced` / `performance` / `gaming`, `[kcompressd0]` and `[kshrink_slabd]` active, `nt36532` `0` errors, `0` `dmesg` `WARNING:`/`BUG:`/`Oops`.
- **Rollback:** restore your backed-up `boot.img` in recovery or run `fastboot flash boot boot.img`.
