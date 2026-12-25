#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare a source-built replacement .ko against stock Lenovo 6.1.138 ABI.

Supports two audit modes:
  1. --stock <stock.ko> (local mode with full stock /root/inspect_modules dump)
  2. --manifest <stock_mt6897_abi.json> (self-contained CI mode)

Verifies:
1. All exported symbols actively consumed by stock Lenovo 6.1.138 .ko modules
   are present in the replacement .ko.
2. modinfo name and import_ns parity.
3. Strict kCFI __kcfi_typeid_* hashes for shared symbols.
"""

import argparse
import glob
import json
import os
import shutil
import subprocess
import sys

LENOVO_VM_PREFIX = "6.1.138-android14-11-gfdf3de8ccf1b"


def get_modinfo(ko: str) -> dict:
    out = subprocess.check_output(["modinfo", ko], text=True, errors="replace")
    info = {
        "name": "",
        "license": [],
        "depends": set(),
        "softdep": [],
        "alias": set(),
        "import_ns": set(),
        "parm": set(),
        "vermagic": "",
    }
    for line in out.splitlines():
        if ":" not in line:
            continue
        k, v = line.split(":", 1)
        k, v = k.strip(), v.strip()
        if k == "depends":
            info["depends"] = {x.strip() for x in v.split(",") if x.strip()}
        elif k in ("alias", "import_ns"):
            info[k].add(v)
        elif k == "parm":
            info["parm"].add(v.split(":", 1)[0].strip())
        elif k in ("license", "softdep"):
            info[k].append(v)
        elif k in ("name", "vermagic"):
            info[k] = v
    return info


def get_nm_info(nm: str, ko: str):
    out = subprocess.check_output([nm, ko], text=True, errors="replace")
    exports = set()
    undef = set()
    kcfi = {}
    for line in out.splitlines():
        parts = line.strip().split()
        if len(parts) == 2 and parts[0] == "U":
            undef.add(parts[1])
        elif len(parts) >= 3:
            val, typ, name = parts[0], parts[1], parts[2]
            if name.startswith("__ksymtab_"):
                exports.add(name[len("__ksymtab_"):])
            elif name.startswith("__kcfi_typeid_"):
                sym = name[len("__kcfi_typeid_"):]
                kcfi[sym] = val
    return exports, undef, kcfi


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stock", default="")
    ap.add_argument("--manifest", default="")
    ap.add_argument("--target", default="")
    ap.add_argument("--built", required=True)
    ap.add_argument("--mod-dir", default="/root/inspect_modules/lib/modules")
    args = ap.parse_args()

    nm = shutil.which("llvm-nm") or shutil.which("nm")
    if not nm:
        print("error: llvm-nm/nm not found", file=sys.stderr)
        return 1

    b_mi = get_modinfo(args.built)
    b_ex, _, b_kcfi = get_nm_info(nm, args.built)

    if args.stock and os.path.isfile(args.stock):
        s_mi = get_modinfo(args.stock)
        s_ex, _, s_kcfi = get_nm_info(nm, args.stock)

        # Find which exported symbols of stock are actually consumed by other Lenovo .ko files.
        consumed = {}
        for ko in sorted(glob.glob(os.path.join(args.mod_dir, "*.ko"))):
            mi = get_modinfo(ko)
            if not mi["vermagic"].startswith(LENOVO_VM_PREFIX):
                continue
            if mi["name"] == s_mi["name"]:
                continue
            _, other_ud, _ = get_nm_info(nm, ko)
            for sym in s_ex.intersection(other_ud):
                consumed.setdefault(sym, []).append(mi["name"])

        stock_name = s_mi["name"]
        stock_depends = sorted(s_mi["depends"])
        stock_ns = s_mi["import_ns"]
        stock_ex_count = len(s_ex)
        stock_size = os.path.getsize(args.stock)
        missing_all = sorted(s_ex - b_ex)
        extra_all = sorted(b_ex - s_ex)
        missing_parms = sorted(s_mi["parm"] - b_mi["parm"])
        missing_alias = sorted(s_mi["alias"] - b_mi["alias"])
    elif args.manifest and os.path.isfile(args.manifest):
        with open(args.manifest, "r", encoding="utf-8") as f:
            manifest = json.load(f)
        target = args.target or b_mi["name"]
        if target not in manifest:
            print(f"error: target '{target}' not found in {args.manifest}", file=sys.stderr)
            return 1
        entry = manifest[target]
        stock_name = entry["name"]
        stock_depends = entry["depends"]
        stock_ns = set(entry["import_ns"])
        stock_ex_count = entry["all_exports_count"]
        consumed = entry["consumed_exports"]
        s_kcfi = entry["kcfi"]
        stock_size = -1
        missing_all = []
        extra_all = []
        missing_parms = []
        missing_alias = []
    else:
        print("error: specify --stock <ko> or --manifest <json>", file=sys.stderr)
        return 1

    missing_consumed = sorted(sym for sym in consumed if sym not in b_ex)

    # kCFI mismatches on shared symbols
    shared_kcfi = set(s_kcfi).intersection(b_kcfi)
    kcfi_mismatch = sorted(
        (sym, s_kcfi[sym], b_kcfi[sym])
        for sym in shared_kcfi
        if s_kcfi[sym] != b_kcfi[sym]
    )

    print(f"=== AUDIT: {stock_name} ===")
    if stock_size >= 0:
        print(f"stock size={stock_size} B | built size={os.path.getsize(args.built)} B")
    else:
        print(f"manifest={args.manifest} | built size={os.path.getsize(args.built)} B")
    print(f"name:      stock={stock_name} built={b_mi['name']} ({'OK' if stock_name == b_mi['name'] else 'MISMATCH'})")
    print(f"depends:   stock={stock_depends} built={sorted(b_mi['depends'])}")
    print(f"exports:   stock={stock_ex_count} built={len(b_ex)} consumed_by_lenovo={len(consumed)}")
    print(f"MISSING_CONSUMED_EXPORTS: {len(missing_consumed)}")
    for sym in missing_consumed:
        print(f"  [CRITICAL] {sym} (needed by: {', '.join(sorted(consumed[sym]))})")
    if missing_all:
        unconsumed_missing = [x for x in missing_all if x not in consumed]
        print(f"missing_unconsumed_exports ({len(unconsumed_missing)}): {', '.join(unconsumed_missing[:20])}")
    if extra_all:
        print(f"extra_exports ({len(extra_all)}): {', '.join(extra_all[:20])}")

    missing_ns = stock_ns - b_mi["import_ns"]
    if stock_size >= 0:
        print(f"missing_parms ({len(missing_parms)}): {missing_parms}")
        print(f"missing_alias ({len(missing_alias)}): {missing_alias}")
    print(f"missing_import_ns ({len(missing_ns)}): {sorted(missing_ns)}")
    print(f"kCFI shared={len(shared_kcfi)} mismatches={len(kcfi_mismatch)}")
    for sym, sv, bv in kcfi_mismatch[:20]:
        print(f"  [kCFI MISMATCH] {sym}: stock={sv} built={bv}")

    return 1 if (missing_consumed or stock_name != b_mi["name"] or kcfi_mismatch or missing_ns) else 0


if __name__ == "__main__":
    raise SystemExit(main())
