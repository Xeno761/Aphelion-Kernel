#!/usr/bin/env python3
"""Validate Aphelion KMI exports, symbol CRCs and module vermagic.

Read-only, standard-library only. Intended for CI and local pre-flight checks
before packaging a kernel or AnyKernel3 ZIP. This validates build artifacts and
KMI metadata; it does not prove runtime compatibility, bootability, or that
vendor modules load on a device.
"""

import argparse
import os
import re
import struct
import sys
from pathlib import Path

NAME_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_.$]*\Z")
CRC_RE = re.compile(r"0[xX][0-9a-fA-F]{1,8}\Z")
EXPORT_TYPES = {"EXPORT_SYMBOL", "EXPORT_SYMBOL_GPL"}


class ValidationError(ValueError):
    pass


def read_ascii(path):
    try:
        return Path(path).read_text(encoding="ascii")
    except OSError as exc:
        raise ValidationError(f"cannot read {path}: {exc}") from exc
    except UnicodeDecodeError as exc:
        raise ValidationError(f"{path} is not ASCII") from exc


def parse_symvers(path):
    """Return {name: (crc_int, provider, export_type, line_no)}."""
    entries = {}
    for lineno, line in enumerate(read_ascii(path).splitlines(), 1):
        if not line.strip():
            continue
        parts = line.split()
        if len(parts) not in (4, 5):
            raise ValidationError(f"{path}:{lineno}: malformed symvers line")
        crc_text, name, provider, export_type = parts[:4]
        if not CRC_RE.fullmatch(crc_text):
            raise ValidationError(f"{path}:{lineno}: invalid CRC {crc_text!r}")
        if not NAME_RE.fullmatch(name):
            raise ValidationError(f"{path}:{lineno}: invalid symbol {name!r}")
        if not provider:
            raise ValidationError(f"{path}:{lineno}: empty provider")
        if export_type not in EXPORT_TYPES:
            raise ValidationError(f"{path}:{lineno}: invalid export type {export_type!r}")
        if name in entries:
            raise ValidationError(f"{path}:{lineno}: duplicate symbol {name}")
        entries[name] = (int(crc_text, 16), provider, export_type, lineno)
    if not entries:
        raise ValidationError(f"{path}: no exported symbols found")
    return entries


def load_kmi_symbols(paths):
    symbols = set()
    for path in paths:
        for lineno, raw in enumerate(read_ascii(path).splitlines(), 1):
            line = raw.strip()
            if not line or line.startswith("#") or line == "[abi_symbol_list]":
                continue
            if not NAME_RE.fullmatch(line):
                raise ValidationError(f"{path}:{lineno}: invalid KMI symbol {line!r}")
            symbols.add(line)
    if not symbols:
        raise ValidationError("KMI symbol lists are empty")
    return symbols


def load_stg_symbols(path):
    text = read_ascii(path)
    symbols = {}
    for block in re.findall(r"^elf_symbol \{\n(.*?)^\}$", text, re.MULTILINE | re.DOTALL):
        fields = dict(re.findall(r"^  (\w+): (.*)$", block, re.MULTILINE))
        name = fields.get("name", "").strip().strip('"')
        crc = fields.get("crc", "").strip()
        if not name or not NAME_RE.fullmatch(name):
            raise ValidationError(f"{path}: malformed elf_symbol name {name!r}")
        if name in symbols:
            raise ValidationError(f"{path}: duplicate STG symbol {name}")
        value = None
        if crc:
            if not CRC_RE.fullmatch(crc):
                raise ValidationError(f"{path}: invalid STG CRC {crc!r} for {name}")
            value = int(crc, 16)
        symbols[name] = value
    if not symbols:
        raise ValidationError(f"{path}: no STG elf_symbol records found")
    return symbols


def parse_config(path):
    values = {}
    for lineno, raw in enumerate(read_ascii(path).splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key in values:
            raise ValidationError(f"{path}:{lineno}: duplicate config key {key}")
        values[key] = value
    return values


def config_bool(config, name):
    value = config.get(name)
    if value == "y":
        return True
    if value is None or value == "n":
        return False
    raise ValidationError(f"invalid boolean config {name}={value!r}")


def extract_uts_release(path):
    text = read_ascii(path)
    match = re.search(r'^#define UTS_RELEASE "([^"]+)"$', text, re.MULTILINE)
    if not match:
        raise ValidationError(f"{path}: UTS_RELEASE not found")
    return match.group(1)


def expected_vermagic(config, release):
    if not release or any(ch.isspace() or ord(ch) < 0x20 for ch in release):
        raise ValidationError(f"invalid kernel release {release!r}")
    parts = [release, " "]
    if config_bool(config, "CONFIG_SMP"):
        parts.append("SMP ")
    if config_bool(config, "CONFIG_PREEMPT_BUILD"):
        parts.append("preempt ")
    elif config_bool(config, "CONFIG_PREEMPT_RT"):
        parts.append("preempt_rt ")
    if config_bool(config, "CONFIG_MODULE_UNLOAD"):
        parts.append("mod_unload ")
    if config_bool(config, "CONFIG_MODVERSIONS"):
        parts.append("modversions ")
    if not config_bool(config, "CONFIG_RANDSTRUCT_NONE"):
        raise ValidationError(
            "RANDSTRUCT is enabled; refusing to guess a vermagic compatibility string")
    parts.append("aarch64")
    return "".join(parts)


def check_image(path, release):
    p = Path(path)
    if p.is_symlink() or not p.is_file():
        raise ValidationError(f"Image missing or not a regular file: {p}")
    data = p.read_bytes()
    if not data:
        raise ValidationError(f"Image is empty: {p}")
    banner = b"Linux version " + release.encode("ascii") + b" "
    if banner not in data:
        raise ValidationError(f"{p}: kernel banner does not contain {banner!r}")
    if release.encode("ascii") + b"\0" not in data:
        raise ValidationError(f"{p}: UTS_RELEASE string {release!r} not found")


def modinfo_from_ko(path):
    p = Path(path)
    if p.is_symlink() or not p.is_file():
        raise ValidationError(f"module missing or not a regular file: {p}")
    data = p.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ValidationError(f"{p}: not an ELF module")
    if data[4] != 2 or data[5] != 1:
        raise ValidationError(f"{p}: expected little-endian ELF64 module")
    header = struct.Struct("<HHIQQQIHHHHHH")
    if len(data) < 16 + header.size:
        raise ValidationError(f"{p}: truncated ELF header")
    fields = header.unpack_from(data, 16)
    e_type, e_machine, e_version = fields[:3]
    e_shoff = fields[5]
    e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = fields[7:]
    if e_type != 1 or e_machine != 183 or e_version != 1:
        raise ValidationError(f"{p}: expected ARM64 relocatable module ELF")
    sh = struct.Struct("<IIQQQQIIQQ")
    if e_ehsize != 16 + header.size or e_shentsize != sh.size:
        raise ValidationError(f"{p}: unexpected ELF header/section sizes")
    if not e_shnum or not (0 < e_shstrndx < e_shnum):
        raise ValidationError(f"{p}: missing ELF section table")
    if e_shoff < 16 + header.size or e_shoff + e_shnum * sh.size > len(data):
        raise ValidationError(f"{p}: ELF section table out of bounds")
    sections = [sh.unpack_from(data, e_shoff + i * sh.size) for i in range(e_shnum)]

    def payload(idx):
        sec = sections[idx]
        name_off, kind, flags, addr, offset, size, link, info, align, entsize = sec
        if offset + size > len(data):
            raise ValidationError(f"{p}: section {idx} out of bounds")
        if flags & 0x800:
            raise ValidationError(f"{p}: compressed section {idx} unsupported")
        return data[offset:offset + size]

    str_sec = sections[e_shstrndx]
    if str_sec[1] != 3:
        raise ValidationError(f"{p}: section-name table is not a string table")
    names = payload(e_shstrndx)

    def section_name(offset):
        if offset >= len(names):
            raise ValidationError(f"{p}: section name out of bounds")
        end = names.find(b"\0", offset)
        if end < 0:
            raise ValidationError(f"{p}: unterminated section name")
        return names[offset:end].decode("ascii", "strict")

    named = {}
    for idx, sec in enumerate(sections):
        name = section_name(sec[0])
        if name in named:
            raise ValidationError(f"{p}: duplicate section {name}")
        named[name] = idx
    if ".modinfo" not in named:
        raise ValidationError(f"{p}: missing .modinfo section")
    modinfo = payload(named[".modinfo"])
    if not modinfo or modinfo[-1] != 0:
        raise ValidationError(f"{p}: malformed .modinfo (missing NUL terminator)")
    try:
        items = modinfo[:-1].decode("ascii").split("\0") if len(modinfo) > 1 else []
    except UnicodeDecodeError as exc:
        raise ValidationError(f"{p}: non-ASCII .modinfo") from exc
    vermagics = [item[9:] for item in items if item.startswith("vermagic=")]
    if len(vermagics) != 1 or not vermagics[0]:
        raise ValidationError(f"{p}: expected exactly one vermagic entry")
    return vermagics[0], "__versions" in named


def check_modules(modules_dir, expected, need_modversions):
    root = Path(modules_dir)
    if root.is_symlink() or not root.is_dir():
        raise ValidationError(f"modules directory missing or invalid: {root}")
    modules = []
    for directory, subdirs, files in os.walk(root, followlinks=False):
        subdirs.sort()
        for subdir in list(subdirs):
            path = Path(directory) / subdir
            if path.is_symlink():
                raise ValidationError(f"refusing symlinked module directory: {path}")
        for filename in sorted(files):
            if filename.endswith(".ko"):
                modules.append(Path(directory) / filename)
    if not modules:
        raise ValidationError(f"no .ko modules found under {root}")
    for module in modules:
        vermagic, has_versions = modinfo_from_ko(module)
        if vermagic != expected:
            raise ValidationError(
                f"{module}: vermagic mismatch: got {vermagic!r}, expected {expected!r}")
        if need_modversions and not has_versions:
            raise ValidationError(f"{module}: missing __versions with CONFIG_MODVERSIONS=y")
    return len(modules)


def load_baseline_vermagic(path):
    lines = [line.strip() for line in read_ascii(path).splitlines() if line.strip()]
    if len(lines) != 1:
        raise ValidationError(f"{path}: expected exactly one vermagic line")
    return lines[0]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", required=True, type=Path,
                        help="known-good vmlinux.symvers baseline")
    parser.add_argument("--vmlinux-symvers", required=True, type=Path,
                        help="new build's vmlinux.symvers")
    parser.add_argument("--module-symvers", type=Path,
                        help="new build's Module.symvers (vmlinux + module exports)")
    parser.add_argument("--config", required=True, type=Path, help="new build .config")
    parser.add_argument("--kmi", required=True, type=Path, action="append",
                        help="KMI abi_symbol_list file (repeatable)")
    parser.add_argument("--stg", type=Path, help="ABI STG file for symbol/CRC reporting")
    parser.add_argument("--utsrelease", type=Path,
                        help="generated include/generated/utsrelease.h")
    parser.add_argument("--expected-release",
                        help="expected kernel release (e.g. from make kernelrelease)")
    parser.add_argument("--baseline-vermagic", type=Path,
                        help="known-good vermagic baseline file")
    parser.add_argument("--image", type=Path, help="built arch/arm64/boot/Image")
    parser.add_argument("--modules-dir", type=Path,
                        help="output directory to scan for built .ko modules")
    parser.add_argument("--allow-deferred-module-symbols", action="store_true",
                        help="image-only build: allow KMI symbols absent from the "
                             "vmlinux baseline to be provided by modules not built yet")
    parser.add_argument("--stg-crc-mode", choices=("report", "off"), default="report",
                        help="STG CRC mismatches are reported, not enforced: the "
                             "known-good Aphelion baseline itself differs from STG CRCs")
    args = parser.parse_args(argv)

    errors = []

    def fail(message):
        errors.append(message)
        print(f"[ERROR] {message}")

    try:
        baseline = parse_symvers(args.baseline)
        vmlinux = parse_symvers(args.vmlinux_symvers)
        for name, (_, provider, _, lineno) in vmlinux.items():
            if provider != "vmlinux":
                raise ValidationError(
                    f"{args.vmlinux_symvers}:{lineno}: non-vmlinux provider {provider!r} for {name}")

        module_exports = {}
        if args.module_symvers:
            all_exports = parse_symvers(args.module_symvers)
            for name, (crc, provider, export_type, lineno) in all_exports.items():
                if provider == "vmlinux":
                    if name not in vmlinux:
                        raise ValidationError(
                            f"{args.module_symvers}:{lineno}: vmlinux symbol {name} absent from vmlinux.symvers")
                    if vmlinux[name][0] != crc:
                        raise ValidationError(
                            f"{args.module_symvers}:{lineno}: CRC disagrees with vmlinux.symvers for {name}")
                else:
                    if name in module_exports:
                        raise ValidationError(
                            f"{args.module_symvers}:{lineno}: duplicate module export {name}")
                    module_exports[name] = (crc, provider, export_type, lineno)
        for name, (crc, provider, export_type, lineno) in module_exports.items():
            if name in vmlinux:
                raise ValidationError(
                    f"symbol {name} exported by both vmlinux and module {provider}")
        combined = dict(vmlinux)
        combined.update(module_exports)

        kmi_symbols = load_kmi_symbols(args.kmi)
        stg = load_stg_symbols(args.stg) if args.stg else None
        if stg is not None:
            missing_stg = sorted(kmi_symbols - set(stg))
            if missing_stg:
                raise ValidationError(
                    f"{len(missing_stg)} KMI symbols absent from STG: {missing_stg[:10]}")

        baseline_match = 0
        baseline_mismatch = []
        for name, (expected_crc, _, _, _) in sorted(baseline.items()):
            if name not in vmlinux:
                baseline_mismatch.append(f"{name}: missing from vmlinux.symvers")
                continue
            actual_crc = vmlinux[name][0]
            if actual_crc != expected_crc:
                baseline_mismatch.append(
                    f"{name}: CRC 0x{actual_crc:08x} != baseline 0x{expected_crc:08x}")
            else:
                baseline_match += 1
        for item in baseline_mismatch:
            fail(f"baseline CRC/symbol mismatch: {item}")

        missing_kmi = []
        deferred_kmi = []
        kmi_checked = 0
        stg_match = 0
        stg_mismatch = 0
        for name in sorted(kmi_symbols):
            if name in combined:
                kmi_checked += 1
                crc = combined[name][0]
                if stg is not None and name in stg and stg[name] is not None:
                    if crc == stg[name]:
                        stg_match += 1
                    else:
                        stg_mismatch += 1
            elif name not in baseline:
                if args.allow_deferred_module_symbols and not args.module_symvers:
                    deferred_kmi.append(name)
                else:
                    missing_kmi.append(name)
            else:
                missing_kmi.append(name)
        for name in missing_kmi:
            fail(f"KMI symbol missing from build exports: {name}")

        layout_base = baseline.get("module_layout")
        layout_now = combined.get("module_layout")
        if layout_base is None:
            fail("baseline has no module_layout CRC")
        elif layout_now is None:
            fail("new build has no module_layout export")
        elif layout_now[0] != layout_base[0]:
            fail(f"module_layout CRC 0x{layout_now[0]:08x} != baseline 0x{layout_base[0]:08x}")

        config = parse_config(args.config)
        need_modversions = config_bool(config, "CONFIG_MODVERSIONS")
        if not config_bool(config, "CONFIG_MODULES"):
            fail("CONFIG_MODULES is not enabled")

        release = args.expected_release
        if args.utsrelease:
            uts_release = extract_uts_release(args.utsrelease)
            if release is None:
                release = uts_release
            elif release != uts_release:
                fail(f"expected release {release!r} != utsrelease.h {uts_release!r}")
        if release is None:
            raise ValidationError("provide --expected-release or --utsrelease")
        computed_vermagic = expected_vermagic(config, release)
        if args.baseline_vermagic:
            baseline_vermagic = load_baseline_vermagic(args.baseline_vermagic)
            if computed_vermagic != baseline_vermagic:
                fail(f"vermagic drift: computed {computed_vermagic!r} != baseline {baseline_vermagic!r}")

        if args.image:
            try:
                check_image(args.image, release)
            except ValidationError as exc:
                fail(str(exc))

        module_count = 0
        if args.modules_dir:
            try:
                module_count = check_modules(args.modules_dir, computed_vermagic, need_modversions)
            except ValidationError as exc:
                fail(str(exc))

        print(f"[INPUT] baseline={args.baseline} symbols={len(baseline)}")
        print(f"[INPUT] vmlinux_symvers={args.vmlinux_symvers} symbols={len(vmlinux)}")
        if args.module_symvers:
            print(f"[INPUT] module_symvers={args.module_symvers} module_exports={len(module_exports)}")
        print(f"[INPUT] kmi_symbols={len(kmi_symbols)} config={args.config}")
        print(f"[SUMMARY] baseline_crc_matches={baseline_match} "
              f"baseline_crc_mismatches={len(baseline_mismatch)}")
        print(f"[SUMMARY] kmi_checked={kmi_checked} kmi_missing={len(missing_kmi)} "
              f"kmi_deferred_module_symbols={deferred_kmi}")
        print(f"[SUMMARY] module_layout_crc="
              f"{'0x%08x' % layout_now[0] if layout_now else 'missing'}")
        if stg is not None:
            print(f"[SUMMARY] stg_symbols={len(stg)} stg_kmi_crc_matches={stg_match} "
                  f"stg_kmi_crc_mismatches={stg_mismatch} mode={args.stg_crc_mode} "
                  f"(informational; known-good Aphelion baseline differs from AOSP STG CRCs)")
        print(f"[SUMMARY] release={release!r} vermagic={computed_vermagic!r} "
              f"modules_checked={module_count}")
        if deferred_kmi:
            print(f"[INFO] deferred module-provided KMI symbols (image-only mode): {deferred_kmi}")

        if errors:
            print(f"[RESULT] FAIL: {len(errors)} validation error(s)")
            return 1
        print("[RESULT] PASS: baseline CRCs, KMI symbols, release/vermagic validated")
        print("[SCOPE] Build artifact validation only; does not prove boot, vendor module "
              "loading, or hardware behavior.")
        return 0
    except ValidationError as exc:
        print(f"[ERROR] {exc}")
        print("[RESULT] FAIL: input/metadata error")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
