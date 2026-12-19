#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract Module.symvers entries from extracted stock Lenovo 6.1.138 .ko modules.

Used as KBUILD_EXTRA_SYMBOLS when compiling source-built MT6897 replacement
modules out-of-tree against Aphelion's vmlinux.
"""

import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys

LENOVO_VM_PREFIX = "6.1.138-android14-11-gfdf3de8ccf1b"


def get_vermagic(ko: str) -> str:
    return subprocess.check_output(
        ["modinfo", "-F", "vermagic", ko], text=True, errors="replace"
    ).strip()


def get_modname(ko: str) -> str:
    out = subprocess.check_output(
        ["modinfo", "-F", "name", ko], text=True, errors="replace"
    ).strip()
    return out or os.path.basename(ko)[:-3].replace("-", "_")


def get_versions_crcs(readelf: str, ko: str) -> dict:
    """Read true u32 CRCs from __versions section (struct modversion_info)."""
    try:
        out = subprocess.check_output(
            [readelf, "-x", "__versions", ko], text=True, errors="replace",
            stderr=subprocess.DEVNULL,
        )
    except subprocess.CalledProcessError:
        return {}
    raw = bytearray()
    for line in out.splitlines():
        m = re.match(r"\s*0x[0-9a-fA-F]+\s+([0-9a-fA-F ]{8,36})", line)
        if m:
            raw.extend(bytes.fromhex(m.group(1).replace(" ", "")[:32]))
    crcs = {}
    for i in range(0, len(raw) - 63, 64):
        crc = struct.unpack("<Q", raw[i:i + 8])[0] & 0xFFFFFFFF
        name = raw[i + 8:i + 64].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        if name:
            crcs[name] = crc
    return crcs


def get_exports(nm: str, ko: str):
    """Return sorted list of exported symbol names from a .ko."""
    out = subprocess.check_output([nm, ko], text=True, errors="replace")
    ksym_syms = set()
    for line in out.splitlines():
        parts = line.strip().split()
        if len(parts) >= 3 and parts[2].startswith("__ksymtab_"):
            ksym_syms.add(parts[2][len("__ksymtab_"):])
    return sorted(ksym_syms)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mod-dir", default="/root/inspect_modules/lib/modules")
    ap.add_argument("--out", required=True)
    ap.add_argument("--vermagic-prefix", default=LENOVO_VM_PREFIX)
    ap.add_argument(
        "--exclude",
        default="",
        help="Comma-separated module names to omit (e.g. target being built)",
    )
    ap.add_argument(
        "--kernel-symvers",
        default="",
        help="Path to vmlinux Module.symvers (to distinguish vendor_boot imports)",
    )
    ap.add_argument(
        "--stock-targets",
        default="",
        help="Comma-separated stock target .ko names whose unresolved __versions "
             "imports (from vendor_boot) should be harvested with real CRCs",
    )
    args = ap.parse_args()

    nm = shutil.which("llvm-nm") or shutil.which("nm")
    readelf = shutil.which("llvm-readelf") or shutil.which("readelf")
    if not nm or not readelf:
        print("error: llvm-nm/llvm-readelf not found", file=sys.stderr)
        return 1

    excludes = {x.strip().replace("-", "_") for x in args.exclude.split(",") if x.strip()}
    lenovo_kos = []
    known_crcs = {}

    for ko in sorted(glob.glob(os.path.join(args.mod_dir, "*.ko"))):
        vm = get_vermagic(ko)
        if args.vermagic_prefix and not vm.startswith(args.vermagic_prefix):
            continue
        modname = get_modname(ko)
        lenovo_kos.append((modname, ko))
        # Harvest real u32 CRCs from every consumer's __versions table.
        known_crcs.update(get_versions_crcs(readelf, ko))

    entries = []
    seen = set()
    for modname, ko in lenovo_kos:
        if modname in excludes:
            continue
        for s in get_exports(nm, ko):
            if s in seen:
                continue
            seen.add(s)
            crc = known_crcs.get(s, 0)
            entries.append(f"0x{crc:08x}\t{s}\t{modname}\tEXPORT_SYMBOL_GPL\t\n")

    # Optionally harvest vendor_boot symbols imported by stock target .ko files
    # (modules like system_heap, mediatek-drm, aee_aed, emi, irq-dbg, mrdump,
    # tinysys-scmi live in vendor_boot rather than vendor_dlkm).
    kernel_syms = set()
    if args.kernel_symvers and os.path.isfile(args.kernel_symvers):
        with open(args.kernel_symvers, encoding="ascii", errors="replace") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) >= 2:
                    kernel_syms.add(parts[1])

    excluded_exports = set()
    for modname, ko in lenovo_kos:
        if modname in excludes:
            excluded_exports.update(get_exports(nm, ko))

    # Known symbol -> (module_name, namespace) for vendor_boot modules.
    known_vb = {
        "mtk_dma_buf_set_name": ("system_heap", "DMA_BUF"),
        "drm_register_fps_chg_callback": ("mediatek-drm", ""),
        "drm_unregister_fps_chg_callback": ("mediatek-drm", ""),
        "aee_kernel_exception_api_func": ("aee_aed", ""),
        "aee_rr_curr_gpu_dvfs_status": ("mrdump", ""),
        "aee_rr_rec_gpu_dvfs_status": ("mrdump", ""),
        "scmi_tinysys_common_set": ("tinysys-scmi", ""),
        "get_scmi_tinysys_info": ("tinysys-scmi", ""),
        "mtk_emicen_get_rk_cnt": ("emi", ""),
        "mtk_emicen_get_rk_size": ("emi", ""),
        "mt_irq_dump_status": ("irq-dbg", ""),
        "dvfsrc_get_required_opp_peak_bw": ("mtk-dvfsrc", ""),
        "hardwareinfo_set_prop": ("hardware_info", ""),
        "mtk_disp_notifier_register": ("mtk_disp_notify", ""),
        "mtk_disp_notifier_unregister": ("mtk_disp_notify", ""),
        "set_boe_tp_wakeup_flag": ("panel-nt36532-dsi-vdo-boe", ""),
        "set_tm_tp_wakeup_flag": ("panel-nt36532-dsi-vdo-tianma", ""),
        "set_tm_paper_tp_wakeup_flag": ("panel-nt36532-dsi-vdo-tianma-paper", ""),
    }

    vb_added = 0
    targets = {x.strip().replace("-", "_") for x in args.stock_targets.split(",") if x.strip()}
    for modname, ko in lenovo_kos:
        if modname not in targets:
            continue
        for s, crc in sorted(get_versions_crcs(readelf, ko).items()):
            if s == "module_layout" or s in seen or s in kernel_syms or s in excluded_exports:
                continue
            seen.add(s)
            vb_mod, vb_ns = known_vb.get(s, ("vendor_boot_ext", ""))
            if s not in known_vb:
                print(f"warning: unknown vendor_boot symbol '{s}' (imported by {modname}); namespace left empty", file=sys.stderr)
            entries.append(f"0x{crc:08x}\t{s}\t{vb_mod}\tEXPORT_SYMBOL_GPL\t{vb_ns}\n")
            vb_added += 1

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="ascii") as f:
        f.writelines(entries)

    print(f"wrote {len(entries)} vendor symbols ({vb_added} vendor_boot) to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
