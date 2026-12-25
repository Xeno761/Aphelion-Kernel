#!/usr/bin/env bash
# Build a pinned, kernel-only AnyKernel3 recovery ZIP for Aphelion Kernel.
#
# The ZIP contains only the allowlisted AnyKernel3 runtime files, the Aphelion
# anykernel.sh configuration, the LICENSE and the raw ARM64 Image. The installer
# splits the existing on-device boot image and repacks only its kernel; it does
# not ship or flash init_boot, vendor_boot, dtbo, vbmeta, vendor_dlkm or
# system_dlkm, and it does not contain private templates or signing keys.
#
# This script only packages/validates build artifacts. It never flashes, boots,
# modifies partitions, commits or pushes.
set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

AK3_COMMIT="41f04bdb4ee30a44e429c2c1131d5e8bb32b15f1"
AK3_ARCHIVE_SHA256="792b37fec7d1221570a4f1deb777a2d2cb8261596b1465a70bd7abfb30e268a2"
AK3_ARCHIVE_URL="https://github.com/osm0sis/AnyKernel3/archive/${AK3_COMMIT}.tar.gz"

IMAGE=""
OUTPUT=""
EXPECTED_RELEASE=""
EXPECTED_VERMAGIC=""
SOURCE_COMMIT=""
TIMESTAMP=""
AK3_DIR="${APHELION_ANY_KERNEL3_DIR:-}"
AK3_ARCHIVE="${APHELION_ANY_KERNEL3_ARCHIVE:-}"
WORKDIR=""

usage() {
  cat <<'EOF'
Usage: build_anykernel_zip.sh --image PATH --output PATH [options]

Options:
  --image PATH             ARM64 kernel Image to package (required)
  --output PATH            Output AnyKernel3 ZIP path (required)
  --expected-release STR   Expected UTS_RELEASE, e.g. 6.1.183-aphelion-v1.8.0+
  --expected-vermagic STR  Expected full vermagic string (default: first line
                           of android/kmi_baseline_v1.8.0.vermagic)
  --source-commit SHA      Source commit recorded in package metadata
  --timestamp EPOCH        Fixed ZIP timestamp (default: SOURCE_DATE_EPOCH or
                           HEAD commit committer time)
  --anykernel3-dir DIR     Use an already-unpacked verified AnyKernel3 tree
                           (also APHELION_ANY_KERNEL3_DIR)
  --anykernel3-archive F   Use a local verified AnyKernel3 tarball
                           (also APHELION_ANY_KERNEL3_ARCHIVE)
  -h, --help               Show this help

The AnyKernel3 commit and archive SHA-256 are pinned in this script and every
copied upstream payload file is hash-verified before packaging.
EOF
}

fail() {
  echo "[ERROR] $*" >&2
  exit 1
}

while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="${2:?}"; shift 2 ;;
    --output) OUTPUT="${2:?}"; shift 2 ;;
    --expected-release) EXPECTED_RELEASE="${2:?}"; shift 2 ;;
    --expected-vermagic) EXPECTED_VERMAGIC="${2:?}"; shift 2 ;;
    --source-commit) SOURCE_COMMIT="${2:?}"; shift 2 ;;
    --timestamp) TIMESTAMP="${2:?}"; shift 2 ;;
    --anykernel3-dir) AK3_DIR="${2:?}"; shift 2 ;;
    --anykernel3-archive) AK3_ARCHIVE="${2:?}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) fail "unknown argument: $1" ;;
  esac
done

[ -n "$IMAGE" ] || fail "--image is required"
[ -n "$OUTPUT" ] || fail "--output is required"

if [ -z "$EXPECTED_VERMAGIC" ]; then
  baseline_vermagic="${REPO_ROOT}/android/kmi_baseline_v1.8.0.vermagic"
  if [ ! -f "$baseline_vermagic" ] || [ -L "$baseline_vermagic" ]; then
    fail "missing baseline vermagic file: ${baseline_vermagic}"
  fi
  EXPECTED_VERMAGIC="$(tr -d '\r\n' < "$baseline_vermagic")"
fi
if [ -z "$EXPECTED_RELEASE" ]; then
  EXPECTED_RELEASE="$(printf '%s\n' "$EXPECTED_VERMAGIC" | awk '{print $1}')"
fi
[ -n "$EXPECTED_RELEASE" ] || fail "cannot determine expected kernel release"
[ -n "$EXPECTED_VERMAGIC" ] || fail "cannot determine expected vermagic"

if printf '%s\n' "$EXPECTED_RELEASE" | grep -Eqv '^[A-Za-z0-9._+-]+$'; then
  fail "invalid expected release: ${EXPECTED_RELEASE}"
fi
vermagic_release="$(printf '%s\n' "$EXPECTED_VERMAGIC" | awk '{print $1}')"
if [ "$vermagic_release" != "$EXPECTED_RELEASE" ]; then
  fail "expected vermagic release '${vermagic_release}' does not match expected release '${EXPECTED_RELEASE}'"
fi

[ -e "$IMAGE" ] || fail "kernel Image not found: ${IMAGE}"
if [ ! -f "$IMAGE" ] || [ -L "$IMAGE" ]; then
  fail "kernel Image must be a regular non-symlink file: ${IMAGE}"
fi
[ -s "$IMAGE" ] || fail "kernel Image is empty: ${IMAGE}"

if [ -z "$SOURCE_COMMIT" ]; then
  if git -C "$REPO_ROOT" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    SOURCE_COMMIT="$(git -C "$REPO_ROOT" rev-parse HEAD 2>/dev/null || true)"
  fi
fi
if [ -n "$SOURCE_COMMIT" ]; then
  printf '%s\n' "$SOURCE_COMMIT" | grep -Eq '^[0-9a-f]{40}$' || \
    fail "invalid --source-commit: ${SOURCE_COMMIT}"
fi

if [ -z "$TIMESTAMP" ]; then
  if [ -n "${SOURCE_DATE_EPOCH:-}" ]; then
    TIMESTAMP="$SOURCE_DATE_EPOCH"
  elif git -C "$REPO_ROOT" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    TIMESTAMP="$(git -C "$REPO_ROOT" log -1 --format=%ct 2>/dev/null || true)"
  fi
fi
[ -n "$TIMESTAMP" ] || fail "cannot determine ZIP timestamp; pass --timestamp EPOCH"
printf '%s\n' "$TIMESTAMP" | grep -Eq '^[0-9]+$' || fail "invalid timestamp: ${TIMESTAMP}"
[ "$TIMESTAMP" -ge 315532800 ] || fail "timestamp is before 1980-01-01: ${TIMESTAMP}"

# Reject malformed kernel banners / release mismatch before packaging.
if ! grep -aFq "Linux version ${EXPECTED_RELEASE} " "$IMAGE"; then
  fail "kernel Image does not contain banner 'Linux version ${EXPECTED_RELEASE} '"
fi
if ! grep -aFq "${EXPECTED_RELEASE}" "$IMAGE"; then
  fail "kernel Image does not contain UTS_RELEASE '${EXPECTED_RELEASE}'"
fi

WORKDIR="$(mktemp -d "${TMPDIR:-/tmp}/aphelion-ak3.XXXXXX")"
cleanup() {
  rm -rf "$WORKDIR"
}
trap cleanup EXIT

verify_file_hash() {
  local path="$1" expected="$2" actual
  if [ ! -f "$path" ] || [ -L "$path" ]; then
    fail "required file missing or symlink: ${path}"
  fi
  actual="$(sha256sum "$path" | awk '{print $1}')"
  if [ "$actual" != "$expected" ]; then
    fail "integrity check failed for ${path} (got ${actual}, expected ${expected})"
  fi
}

AK3_DIR_RESOLVED=""
if [ -n "$AK3_DIR" ]; then
  if [ ! -d "$AK3_DIR" ] || [ -L "$AK3_DIR" ]; then
    fail "invalid AnyKernel3 directory: ${AK3_DIR}"
  fi
  AK3_DIR_RESOLVED="$(cd "$AK3_DIR" && pwd)"
  if [ -d "${AK3_DIR_RESOLVED}/.git" ]; then
    if git -C "$AK3_DIR_RESOLVED" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      actual_commit="$(git -C "$AK3_DIR_RESOLVED" rev-parse HEAD 2>/dev/null || true)"
      if [ "$actual_commit" != "$AK3_COMMIT" ]; then
        fail "AnyKernel3 checkout is ${actual_commit:-unknown}, expected ${AK3_COMMIT}"
      fi
    fi
  fi
else
  archive="${AK3_ARCHIVE}"
  if [ -z "$archive" ]; then
    archive="${WORKDIR}/AnyKernel3-${AK3_COMMIT}.tar.gz"
    echo "[AK3] downloading pinned AnyKernel3 ${AK3_COMMIT}"
    curl --fail --show-error --location --retry 3 --retry-delay 5 \
      "$AK3_ARCHIVE_URL" -o "$archive"
  fi
  if [ ! -f "$archive" ] || [ -L "$archive" ]; then
    fail "invalid AnyKernel3 archive: ${archive}"
  fi
  actual_archive_sha256="$(sha256sum "$archive" | awk '{print $1}')"
  if [ "$actual_archive_sha256" != "$AK3_ARCHIVE_SHA256" ]; then
    fail "AnyKernel3 archive SHA-256 mismatch (got ${actual_archive_sha256}, expected ${AK3_ARCHIVE_SHA256})"
  fi
  if tar -tzf "$archive" | grep -Eq '(^/|(^|/)\.\.(/|$))'; then
    fail "AnyKernel3 archive contains an unsafe path"
  fi
  AK3_DIR_RESOLVED="${WORKDIR}/AnyKernel3"
  mkdir -p "$AK3_DIR_RESOLVED"
  tar -xzf "$archive" -C "$AK3_DIR_RESOLVED" --strip-components=1
fi

# Verify every upstream file copied into the ZIP at the pinned commit.
verify_file_hash "$AK3_DIR_RESOLVED/LICENSE" \
  "df6f65da47d459fdf2a2ef0eadb34f37d838befc91352b64a84f35507bea95cd"
verify_file_hash "$AK3_DIR_RESOLVED/META-INF/com/google/android/update-binary" \
  "cf3ebe7183d5e3f25e9215cde7ef9dd956e836232a70f2a671891ab4889c7e7d"
verify_file_hash "$AK3_DIR_RESOLVED/META-INF/com/google/android/updater-script" \
  "32973f7f95a7ca60e4be7b740f05d5faa394c7a9cddea23fd3cf636cabb43711"
verify_file_hash "$AK3_DIR_RESOLVED/tools/ak3-core.sh" \
  "0544478d92865e2f16aab00676de475af8bbbb0abecea738716f4aea3f484c9b"
verify_file_hash "$AK3_DIR_RESOLVED/tools/busybox" \
  "66436dc1e97d22886ed2d35bd69a9cb82bb0fdba4e4267c5184cee1d39a2f5f4"
verify_file_hash "$AK3_DIR_RESOLVED/tools/fec" \
  "93e567ffbdfb5be127bfaa87c803d1d3189cc0a88a3c50034927ca00fec663a8"
verify_file_hash "$AK3_DIR_RESOLVED/tools/httools_static" \
  "14452e76ac06ea982a8ec597eeca96c91fe20fce12a784de547cd763d508b33f"
verify_file_hash "$AK3_DIR_RESOLVED/tools/lptools_static" \
  "28f288a0312fecbab4422d3d425d9c973591f92400036a19d9536f7f22299d67"
verify_file_hash "$AK3_DIR_RESOLVED/tools/magiskboot" \
  "9c07b15a7a0cfee8413b4f1f068227938d30cffb6774dac7b8eba0013c58df70"
verify_file_hash "$AK3_DIR_RESOLVED/tools/magiskpolicy" \
  "73de46f10871c3846cb0112a444bbbfae8e259ed86263729fa224fd7d78931ed"
verify_file_hash "$AK3_DIR_RESOLVED/tools/snapshotupdater_static" \
  "80114a51ed79f4f96d0fc6d6e002496c7c11b7e4308293a0c618392cb0e6168c"

AK_SCRIPT="${REPO_ROOT}/packaging/anykernel3/anykernel.sh"
if [ ! -f "$AK_SCRIPT" ] || [ -L "$AK_SCRIPT" ]; then
  fail "missing anykernel.sh template: ${AK_SCRIPT}"
fi
for required_line in \
  'do.devicecheck=1' \
  'do.modules=0' \
  'do.systemless=0' \
  'device.name1=TB373FU' \
  'device.name2=TB375FC' \
  'BLOCK=boot;' \
  'IS_SLOT_DEVICE=1;' \
  'PATCH_VBMETA_FLAG=auto;' \
  'split_boot;' \
  'flash_boot;'; do
  grep -Fqx "$required_line" "$AK_SCRIPT" || \
    fail "anykernel.sh is missing required setting/command: ${required_line}"
done
if grep -Eq '^[[:space:]]*(dump_boot|write_boot|flash_generic|unpack_ramdisk|repack_ramdisk)([[:space:]]|;|$)' "$AK_SCRIPT"; then
  fail "anykernel.sh must use kernel-only split_boot/flash_boot path"
fi

PAYLOAD="${WORKDIR}/payload"
mkdir -p "${PAYLOAD}/META-INF/com/google/android" "${PAYLOAD}/tools"
install -m 0755 "$AK3_DIR_RESOLVED/META-INF/com/google/android/update-binary" \
  "${PAYLOAD}/META-INF/com/google/android/update-binary"
# Suppress upstream osm0sis header so the AphelionKernel banner displays first.
sed -i '/AnyKernel3 by osm0sis/d' "${PAYLOAD}/META-INF/com/google/android/update-binary"
install -m 0644 "$AK3_DIR_RESOLVED/META-INF/com/google/android/updater-script" \
  "${PAYLOAD}/META-INF/com/google/android/updater-script"
for tool in ak3-core.sh busybox fec httools_static lptools_static magiskboot magiskpolicy snapshotupdater_static; do
  install -m 0755 "$AK3_DIR_RESOLVED/tools/${tool}" "${PAYLOAD}/tools/${tool}"
done
# Fallback for recoveries (e.g. OrangeFox on TB373FU/TB375FC) where getprop
# returns an empty ro.boot.slot_suffix inside the update-binary environment.
python3 - "${PAYLOAD}/tools/ak3-core.sh" <<'PYSLOT'
import sys
path = sys.argv[1]
needle = '      if [ ! "$SLOT" -a "$IS_SLOT_DEVICE" == 1 ]; then\n'
fallback = (
    '      [ "$SLOT" ] || SLOT=$(readlink /dev/block/by-name/boot 2>/dev/null | grep -o \x27_[ab]$\x27);\n'
    '      [ "$SLOT" ] || SLOT=$(readlink /dev/block/bootdevice/by-name/boot 2>/dev/null | grep -o \x27_[ab]$\x27);\n'
    '      [ "$SLOT" ] || SLOT=$(grep -o \x27androidboot\\.slot_suffix=_[ab]\x27 /proc/cmdline 2>/dev/null | sed \x27s/.*=//\x27);\n'
)
data = open(path).read()
if needle not in data:
    raise SystemExit("ak3-core.sh SLOT check anchor not found")
open(path, "w").write(data.replace(needle, fallback + needle, 1))
PYSLOT
install -m 0644 "$AK3_DIR_RESOLVED/LICENSE" "${PAYLOAD}/LICENSE"
install -m 0755 "$AK_SCRIPT" "${PAYLOAD}/anykernel.sh"
install -m 0644 "$IMAGE" "${PAYLOAD}/Image"
cmp -s "$IMAGE" "${PAYLOAD}/Image" || fail "packaged Image differs from input"

OUTPUT_DIR="$(dirname "$OUTPUT")"
mkdir -p "$OUTPUT_DIR"
if [ -L "$OUTPUT" ]; then
  fail "refusing to overwrite symlink output: ${OUTPUT}"
fi
OUTPUT_TMP="${WORKDIR}/output.zip"

export PAYLOAD_DIR="$PAYLOAD"
export OUTPUT_TMP
export ZIP_TIMESTAMP="$TIMESTAMP"
EXPECTED_IMAGE_SHA256="$(sha256sum "$IMAGE" | awk '{print $1}')"
export EXPECTED_IMAGE_SHA256
python3 - <<'PY'
import hashlib
import os
import stat
import sys
import zipfile

payload = os.environ["PAYLOAD_DIR"]
out = os.environ["OUTPUT_TMP"]
epoch = int(os.environ["ZIP_TIMESTAMP"])
image_sha = os.environ["EXPECTED_IMAGE_SHA256"]

allow = sorted([
    "Image",
    "LICENSE",
    "META-INF/com/google/android/update-binary",
    "META-INF/com/google/android/updater-script",
    "anykernel.sh",
    "tools/ak3-core.sh",
    "tools/busybox",
    "tools/fec",
    "tools/httools_static",
    "tools/lptools_static",
    "tools/magiskboot",
    "tools/magiskpolicy",
    "tools/snapshotupdater_static",
])
executable = {
    "META-INF/com/google/android/update-binary",
    "anykernel.sh",
    "tools/ak3-core.sh",
    "tools/busybox",
    "tools/fec",
    "tools/httools_static",
    "tools/lptools_static",
    "tools/magiskboot",
    "tools/magiskpolicy",
    "tools/snapshotupdater_static",
}
expected_modes = {name: (0o755 if name in executable else 0o644) for name in allow}

found = []
for root, dirs, files in os.walk(payload, followlinks=False):
    for name in list(dirs):
        if os.path.islink(os.path.join(root, name)):
            raise SystemExit(f"payload contains symlinked directory: {name}")
    for name in files:
        path = os.path.join(root, name)
        if os.path.islink(path) or not stat.S_ISREG(os.lstat(path).st_mode):
            raise SystemExit(f"payload contains non-regular file: {path}")
        rel = os.path.relpath(path, payload).replace(os.sep, "/")
        found.append(rel)
found.sort()
if found != allow:
    raise SystemExit(f"payload allowlist mismatch: found={found} expected={allow}")

import datetime
dt = datetime.datetime.fromtimestamp(epoch, datetime.timezone.utc)
date_time = (dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second)
if date_time[0] < 1980:
    raise SystemExit("ZIP timestamp predates 1980-01-01")

with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9, allowZip64=True) as zf:
    for rel in allow:
        path = os.path.join(payload, rel)
        mode = stat.S_IMODE(os.lstat(path).st_mode)
        if mode != expected_modes[rel]:
            raise SystemExit(f"unexpected mode for {rel}: {oct(mode)}")
        with open(path, "rb") as f:
            data = f.read()
        zi = zipfile.ZipInfo(rel, date_time=date_time)
        zi.create_system = 3
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = (stat.S_IFREG | mode) << 16
        zf.writestr(zi, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)

with zipfile.ZipFile(out, "r") as zf:
    infos = zf.infolist()
    names = sorted(info.filename for info in infos)
    if names != allow:
        raise SystemExit(f"written ZIP allowlist mismatch: {names}")
    for info in infos:
        if info.is_dir() or info.file_size == 0:
            raise SystemExit(f"invalid ZIP entry: {info.filename}")
        mode = stat.S_IMODE(info.external_attr >> 16)
        if mode != expected_modes[info.filename]:
            raise SystemExit(f"ZIP mode mismatch for {info.filename}: {oct(mode)}")
    image_data = zf.read("Image")
    if hashlib.sha256(image_data).hexdigest() != image_sha:
        raise SystemExit("ZIP Image SHA-256 differs from input Image")
print(f"[AK3] verified entries={len(allow)}")
PY

mv -f "$OUTPUT_TMP" "$OUTPUT"
chmod 0644 "$OUTPUT"

zip_sha256="$(sha256sum "$OUTPUT" | awk '{print $1}')"
zip_bytes="$(stat -c%s "$OUTPUT")"
image_sha256="$(sha256sum "$IMAGE" | awk '{print $1}')"
sidecar="${OUTPUT}.sha256"
if [ -L "$sidecar" ]; then
  fail "refusing to overwrite symlink checksum sidecar: ${sidecar}"
fi
printf '%s  %s\n' "$zip_sha256" "${OUTPUT##*/}" > "$sidecar"
chmod 0644 "$sidecar"
(cd "$OUTPUT_DIR" && sha256sum -c "${sidecar##*/}") || fail "checksum sidecar verification failed"
echo "[AK3] source_commit=${SOURCE_COMMIT:-unknown}"
echo "[AK3] anykernel3_commit=${AK3_COMMIT}"
echo "[AK3] expected_release=${EXPECTED_RELEASE}"
echo "[AK3] expected_vermagic=${EXPECTED_VERMAGIC}"
echo "[AK3] timestamp=${TIMESTAMP}"
echo "[AK3] image=${IMAGE}"
echo "[AK3] image_sha256=${image_sha256}"
echo "[AK3] output=${OUTPUT}"
echo "[AK3] zip_bytes=${zip_bytes}"
echo "[AK3] zip_sha256=${zip_sha256}"
echo "[AK3] contents=kernel-only boot image replacement; existing ramdisk/init_boot/vendor_boot/dtbo/vbmeta/vendor_dlkm/system_dlkm untouched"
echo "[AK3] scope=packaging validation only; not boot or device performance verification"
