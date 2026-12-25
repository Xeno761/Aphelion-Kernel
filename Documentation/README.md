# Aphelion Kernel Documentation

Documentation for **Aphelion Kernel** on the **Lenovo Idea Tab Pro 12.7 / Xiaoxin Pad Pro 12.7 2025** (`TB373FU` / `TB375FC`, Dimensity 8300 / MT6897).

## Index

| Document | Contents |
| :--- | :--- |
| [Features & Status](features.md) | Full list of features, defaults, experimental flags, and sysfs/procfs paths. |
| [Build Guide](build.md) | Toolchain setup, build commands, reproducibility notes, and KMI validation. |
| [Flashing & Recovery](flashing.md) | AnyKernel3 flashing, fastbootd notes, manual `magiskboot` repack, and rollback. |
| [Releases](releases/release-v1.9.0.md) | Current release notes and AVB signing assets. |

## Platform Summary

- **Devices:** `TB373FU` (Wi-Fi), `TB375FC` (sister `peridot` variant)
- **SoC / GPU:** MediaTek Dimensity 8300 (`MT6897`) · Mali-G615 MC6 (`r44p1`)
- **Kernel:** Linux `6.1.183` GKI (originally based on `6.1.138`, `android14-6.1` compatible)
- **Config:** [`arch/arm64/configs/aphelion_defconfig`](../arch/arm64/configs/aphelion_defconfig)
- **Toolchain:** Neutron Clang `06092026` (LLVM 24, ThinLTO + ccache)
- **ABI / KMI:** Core exported structs stay GKI-compatible; custom state uses `ANDROID_KABI_RESERVE` where needed.
- **In-tree extras:** `Baseband-guard` is vendored in-tree; `KernelSU` is tracked as a submodule.
