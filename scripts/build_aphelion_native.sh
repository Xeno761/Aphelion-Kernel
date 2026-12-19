#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Reproducible 3-pass Kbuild workflow for Aphelion MT6897 native-embedded
# performance stack modules (boot.img-only, zero vendor_boot/vendor_dlkm edits).
#
# Self-contained: uses vendored MTK headers in drivers/misc/aphelion_mtk/mtk_headers,
# pre-extracted vendor symbols in drivers/misc/aphelion_mtk/vendor_mt6897.symvers,
# and stock ABI manifest in drivers/misc/aphelion_mtk/stock_mt6897_abi.json.
#
# Pass 1: Build base vmlinux + Module.symvers with CONFIG_APHELION_NATIVE_MODS=y
#         and CONFIG_APHELION_NATIVE_MODS_DIR="" (empty table).
# Pass 2: Compile the 6 source-built MT6897 modules out-of-tree against Pass 1,
#         audit against stock Lenovo 6.1.138 ABI (kCFI + consumed exports + import_ns),
#         strip debug info, sign with the kernel build key, and zstd-19 compress.
# Pass 3: Re-link vmlinux + Image (and optional Image.gz) with
#         CONFIG_APHELION_NATIVE_MODS_DIR set to the staged .ko.zst directory.

set -euo pipefail

SRCTREE="$(cd "$(dirname "$0")/.." && pwd -P)"
MTK_SRC="${SRCTREE}/drivers/misc/aphelion_mtk"

OUT="${OUT:-${SRCTREE}/out}"
STOCK_MODS="${STOCK_MODS:-}"
DEVICE_MODULES_PATH="${DEVICE_MODULES_PATH:-${MTK_SRC}/mtk_headers}"
VENDOR_SYMVERS="${VENDOR_SYMVERS:-${MTK_SRC}/vendor_mt6897.symvers}"
ABI_MANIFEST="${ABI_MANIFEST:-${MTK_SRC}/stock_mt6897_abi.json}"
DEFCONFIG="${DEFCONFIG:-aphelion_defconfig}"
LOCALVERSION="${LOCALVERSION:-+}"
JOBS="${JOBS:-$(nproc)}"
CC_OVERRIDE="${CC:-}"
PASS3_TARGET="${PASS3_TARGET:-Image}"
SKIP_PASS1=0
SKIP_PASS3=0

while [[ $# -gt 0 ]]; do
	case "$1" in
		--skip-pass1) SKIP_PASS1=1; shift ;;
		--skip-pass3) SKIP_PASS3=1; shift ;;
		--out) OUT="$2"; shift 2 ;;
		--target) PASS3_TARGET="$2"; shift 2 ;;
		*) echo "Unknown arg: $1" >&2; exit 2 ;;
	esac
done

STAGE_DIR="${OUT}/native_mods"
SYMVERS_DIR="${OUT}/vendor_symvers"
TARGETS="cpufreq_sugov_ext,scheduler,ged,mali_kbase_mt6897_r44,mtk_fpsgo,nt36532"

# Prefer explicit LLVM_BIN or system llvm-17 if clang is not already in PATH
if [[ -z "${LLVM_BIN:-}" ]] && ! command -v clang >/dev/null 2>&1 && [[ -x /usr/lib/llvm-17/bin/clang ]]; then
	LLVM_BIN="/usr/lib/llvm-17/bin"
fi
if [[ -n "${LLVM_BIN:-}" ]]; then
	export PATH="${LLVM_BIN}:${PATH}"
fi

MAKE_COMMON=(make -C "${SRCTREE}" O="${OUT}" ARCH=arm64 LLVM=1 LOCALVERSION="${LOCALVERSION}" -j"${JOBS}")
if [[ -n "${CC_OVERRIDE}" ]]; then
	MAKE_COMMON+=(CC="${CC_OVERRIDE}")
fi

echo "=== Aphelion MT6897 Native 3-Pass Build ==="
echo "  SRCTREE: ${SRCTREE}"
echo "  OUT:     ${OUT}"
echo "  HEADERS: ${DEVICE_MODULES_PATH}"
echo "  SYMVERS: ${VENDOR_SYMVERS}"
echo "  JOBS:    ${JOBS}"

# ---------------------------------------------------------------------------
# Pass 1: base vmlinux + Module.symvers
# ---------------------------------------------------------------------------
if [[ "${SKIP_PASS1}" -eq 0 ]]; then
	echo ">>> [Pass 1] Configuring and building base vmlinux + Module.symvers..."
	mkdir -p "${OUT}"
	if [[ ! -f "${OUT}/.config" || "${SRCTREE}/arch/arm64/configs/${DEFCONFIG}" -nt "${OUT}/.config" ]]; then
		"${MAKE_COMMON[@]}" "${DEFCONFIG}"
	fi
	"${SRCTREE}/scripts/config" --file "${OUT}/.config" \
		--enable CONFIG_APHELION_NATIVE_MODS \
		--set-str CONFIG_APHELION_NATIVE_MODS_DIR ""
	"${MAKE_COMMON[@]}" olddefconfig
	"${MAKE_COMMON[@]}" vmlinux modules
fi

if [[ ! -f "${OUT}/Module.symvers" ]]; then
	echo "ERROR: ${OUT}/Module.symvers missing after Pass 1" >&2
	exit 1
fi

# Resolve relative OUT to absolute path for Kbuild M= and CONFIG_APHELION_NATIVE_MODS_DIR
OUT="$(cd "${OUT}" && pwd -P)"
STAGE_DIR="${OUT}/native_mods"
SYMVERS_DIR="${OUT}/vendor_symvers"
MAKE_COMMON=(make -C "${SRCTREE}" O="${OUT}" ARCH=arm64 LLVM=1 LOCALVERSION="${LOCALVERSION}" -j"${JOBS}")
if [[ -n "${CC_OVERRIDE}" ]]; then
	MAKE_COMMON+=(CC="${CC_OVERRIDE}")
fi

# ---------------------------------------------------------------------------
# Pass 2: build 6 MT6897 replacement modules in dependency order
# ---------------------------------------------------------------------------
echo ">>> [Pass 2] Building 6 MT6897 native modules..."
rm -rf "${STAGE_DIR}" "${SYMVERS_DIR}"
mkdir -p "${STAGE_DIR}" "${SYMVERS_DIR}"

if [[ -n "${STOCK_MODS}" && -d "${STOCK_MODS}" ]]; then
	python3 "${SRCTREE}/scripts/extract_vendor_symvers.py" \
		--mod-dir "${STOCK_MODS}" \
		--kernel-symvers "${OUT}/Module.symvers" \
		--stock-targets "${TARGETS}" \
		--exclude "${TARGETS}" \
		--out "${SYMVERS_DIR}/base_vendor.symvers"
elif [[ -f "${VENDOR_SYMVERS}" ]]; then
	cp "${VENDOR_SYMVERS}" "${SYMVERS_DIR}/base_vendor.symvers"
else
	echo "ERROR: neither STOCK_MODS nor ${VENDOR_SYMVERS} available" >&2
	exit 1
fi

build_and_stage() {
	local modname="$1"
	local mdir="$2"
	local symvers="$3"
	shift 3

	echo "  -> Building ${modname} from ${mdir}..."
	local bdir="${OUT}/modbuild/${modname}"
	rm -rf "${bdir}"
	mkdir -p "$(dirname "${bdir}")"
	cp -a "${mdir}" "${bdir}"

	# Stock Android GKI 6.1 builds vendor modules with CONFIG_INIT_STACK_ALL_ZERO=y
	# (-ftrivial-auto-var-init=zero). Enforce the same zero-init for all 6 out-of-tree
	# MTK/Novatek modules even when aphelion_defconfig sets CONFIG_INIT_STACK_NONE=y.
	"${MAKE_COMMON[@]}" \
		M="${bdir}" \
		DEVICE_MODULES_PATH="${DEVICE_MODULES_PATH}" \
		KBUILD_EXTRA_SYMBOLS="${symvers}" \
		KCFLAGS="${KCFLAGS:+${KCFLAGS} }-ftrivial-auto-var-init=zero" \
		"$@" \
		modules

	local ko="${bdir}/${modname}.ko"
	if [[ ! -f "${ko}" ]]; then
		echo "ERROR: expected ${ko} not produced" >&2
		exit 1
	fi

	# Append newly built exports to cumulative symvers for downstream targets.
	if [[ -f "${bdir}/Module.symvers" ]]; then
		cat "${bdir}/Module.symvers" >> "${SYMVERS_DIR}/cumulative.symvers"
	fi

	# Audit against stock Lenovo 6.1.138 .ko or checked-in ABI manifest
	if [[ -n "${STOCK_MODS}" && -f "${STOCK_MODS}/${modname}.ko" ]]; then
		python3 "${SRCTREE}/scripts/audit_native_mod.py" \
			--stock "${STOCK_MODS}/${modname}.ko" \
			--mod-dir "${STOCK_MODS}" \
			--built "${ko}"
	else
		python3 "${SRCTREE}/scripts/audit_native_mod.py" \
			--manifest "${ABI_MANIFEST}" \
			--target "${modname}" \
			--built "${ko}"
	fi

	# Strip debug info, sign with kernel build key (if present), and compress zstd-19
	local stripped="${STAGE_DIR}/${modname}.ko"
	cp "${ko}" "${stripped}"
	llvm-strip --strip-debug "${stripped}"
	if [[ -x "${OUT}/scripts/sign-file" && -f "${OUT}/certs/signing_key.pem" && -f "${OUT}/certs/signing_key.x509" ]]; then
		local sig_hash
		sig_hash="$(sed -n 's/^CONFIG_MODULE_SIG_HASH="\(.*\)"/\1/p' "${OUT}/.config" | head -n 1)"
		sig_hash="${sig_hash:-sha1}"
		"${OUT}/scripts/sign-file" "${sig_hash}" \
			"${OUT}/certs/signing_key.pem" \
			"${OUT}/certs/signing_key.x509" \
			"${stripped}"
	fi
	stat -c%s "${stripped}" > "${STAGE_DIR}/${modname}.ko.size"
	zstd -19 -f -q "${stripped}" -o "${STAGE_DIR}/${modname}.ko.zst"
	rm -f "${stripped}"
	printf "     staged %s.ko.zst: raw=%s B, zstd=%s B\n" \
		"${modname}" "$(cat "${STAGE_DIR}/${modname}.ko.size")" "$(stat -c%s "${STAGE_DIR}/${modname}.ko.zst")"
}

cp "${SYMVERS_DIR}/base_vendor.symvers" "${SYMVERS_DIR}/cumulative.symvers"

# 1. cpufreq_sugov_ext.ko
build_and_stage cpufreq_sugov_ext "${MTK_SRC}/sched" "${SYMVERS_DIR}/cumulative.symvers" \
	CONFIG_MTK_CPUFREQ_SUGOV_EXT=m \
	CONFIG_MTK_SCHEDULER=n \
	CONFIG_MTK_CORE_CTL=n \
	CONFIG_MTK_GEARLESS_SUPPORT=y \
	CONFIG_MTK_OPP_CAP_INFO=y \
	CONFIG_MTK_OPP_MIN=y \
	CONFIG_MTK_SCHED_FAST_LOAD_TRACKING=y \
	CONFIG_MTK_SCHED_GROUP_AWARE=y \
	CONFIG_NONLINEAR_FREQ_CTL=y \
	EXTRA_CFLAGS="-DCONFIG_MAX_NR_CPUS=8 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT_MODULE=1 -DCONFIG_MTK_SCHEDULER_MODULE=1 -DCONFIG_MTK_GEARLESS_SUPPORT=1 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_MTK_OPP_MIN=1 -DCONFIG_MTK_SCHED_FAST_LOAD_TRACKING=1 -DCONFIG_MTK_SCHED_GROUP_AWARE=1 -DCONFIG_MTK_THERMAL_INTERFACE_MODULE=1"

# 2. scheduler.ko (depends on cpufreq_sugov_ext)
build_and_stage scheduler "${MTK_SRC}/sched" "${SYMVERS_DIR}/cumulative.symvers" \
	CONFIG_MTK_SCHEDULER=m \
	CONFIG_MTK_CPUFREQ_SUGOV_EXT=n \
	CONFIG_MTK_CORE_CTL=n \
	CONFIG_MTK_EAS=y \
	CONFIG_MTK_CORE_PAUSE=y \
	CONFIG_MTK_GEARLESS_SUPPORT=y \
	CONFIG_MTK_LEAKAGE_AWARE_TEMP=y \
	CONFIG_MTK_NEWIDLE_BALANCE=y \
	CONFIG_MTK_OPP_CAP_INFO=y \
	CONFIG_MTK_OPP_MIN=y \
	CONFIG_MTK_SCHED_BIG_TASK_ROTATE=y \
	CONFIG_MTK_SCHED_FAST_LOAD_TRACKING=y \
	CONFIG_MTK_SCHED_GROUP_AWARE=y \
	CONFIG_MTK_SCHED_UPDOWN_MIGRATE=y \
	CONFIG_MTK_SCHED_VIP_TASK=y \
	CONFIG_MTK_THERMAL_AWARE_SCHEDULING=y \
	CONFIG_NONLINEAR_FREQ_CTL=y \
	EXTRA_CFLAGS="-DCONFIG_MAX_NR_CPUS=8 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_MTK_SCHEDULER_MODULE=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT_MODULE=1 -DCONFIG_MTK_EAS=1 -DCONFIG_MTK_CORE_PAUSE=1 -DCONFIG_MTK_GEARLESS_SUPPORT=1 -DCONFIG_MTK_LEAKAGE_AWARE_TEMP=1 -DCONFIG_MTK_NEWIDLE_BALANCE=1 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_MTK_OPP_MIN=1 -DCONFIG_MTK_SCHED_BIG_TASK_ROTATE=1 -DCONFIG_MTK_SCHED_FAST_LOAD_TRACKING=1 -DCONFIG_MTK_SCHED_GROUP_AWARE=1 -DCONFIG_MTK_SCHED_UPDOWN_MIGRATE=1 -DCONFIG_MTK_SCHED_VIP_TASK=1 -DCONFIG_MTK_THERMAL_AWARE_SCHEDULING=1 -DCONFIG_MTK_THERMAL_INTERFACE_MODULE=1"

# 3. ged.ko (depends on gpufreq/gpueb/sspm/system_heap/mediatek-drm/mtk_gpu_qos)
build_and_stage ged "${MTK_SRC}/ged" "${SYMVERS_DIR}/cumulative.symvers" \
	CONFIG_MTK_GPU_SUPPORT=m \
	CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=y \
	CONFIG_MTK_GPUFREQ_V2=y \
	CONFIG_MTK_GPU_SWPM_SUPPORT=y \
	CONFIG_MTK_TINYSYS_SSPM_SUPPORT=y \
	CONFIG_MTK_TINYSYS_SSPM_V3=y \
	CONFIG_MTK_QOS_FRAMEWORK=y \
	CONFIG_MTK_GPU_QOS=y \
	CONFIG_MTK_GPUEB_SUPPORT=y \
	CONFIG_MTK_FPSGO_V3=m \
	EXTRA_CFLAGS="-DCONFIG_DEVICE_MODULES_DRM_MEDIATEK_MODULE=1 -DCONFIG_MTK_FPSGO_V3_MODULE=1 -DCONFIG_MTK_GPUEB_SUPPORT_MODULE=1 -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=1 -DCONFIG_MTK_GPU_MT6897_SUPPORT_MODULE=1 -DCONFIG_MTK_GPU_QOS_MODULE=1 -DCONFIG_MTK_GPU_SUPPORT_MODULE=1 -DCONFIG_MTK_GPU_SWPM_SUPPORT=1 -DCONFIG_MTK_QOS_FRAMEWORK=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT_MODULE=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1"

# 4. mali_kbase_mt6897_r44.ko (depends on ged)
build_and_stage mali_kbase_mt6897_r44 "${MTK_SRC}/mali" "${SYMVERS_DIR}/cumulative.symvers" \
	BUILD_RULE=OOT \
	MTK_PLATFORM_VERSION=mt6897 \
	LOCAL_MTK_GPU_VERSION="mali avalon r44p1" \
	DEVCIE_MODULES_INCLUDE="-I${DEVICE_MODULES_PATH}/include -I${DEVICE_MODULES_PATH}/drivers/misc/mediatek/trusted_mem/public -I${DEVICE_MODULES_PATH}/drivers/dma-buf/heaps" \
	CONFIG_MTK_GPU_SUPPORT=m \
	CONFIG_MTK_GPUFREQ_V2=y \
	CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=y \
	CONFIG_MTK_GPU_SWPM_SUPPORT=y \
	CONFIG_MTK_TINYSYS_SSPM_SUPPORT=y \
	EXTRA_CFLAGS="-D__ANDROID_COMMON_KERNEL__ -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_MTK_GPU_SWPM_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED_MODULE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT_MODULE=1 -DCONFIG_MTK_GPU_SUPPORT_MODULE=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM_MODULE=1 -DCONFIG_MTK_GZ_KREE=1"

# 5. mtk_fpsgo.ko (depends on cpufreq_sugov_ext, scheduler, ged)
build_and_stage mtk_fpsgo "${MTK_SRC}/fpsgo_v3" "${SYMVERS_DIR}/cumulative.symvers" \
	CONFIG_MTK_FPSGO_V3=m \
	CONFIG_MTK_GEARLESS_SUPPORT=y \
	CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=y \
	CONFIG_MTK_OPP_CAP_INFO=y \
	CONFIG_MTK_OPP_MIN=y \
	CONFIG_MTK_SCHED_FAST_LOAD_TRACKING=y \
	CONFIG_MTK_SCHED_GROUP_AWARE=y \
	CONFIG_MTK_SCHED_VIP_TASK=y \
	CONFIG_NONLINEAR_FREQ_CTL=y \
	CONFIG_MTK_CM_MGR=m \
	CONFIG_MTK_DVFSRC=m \
	EXTRA_CFLAGS="-DCONFIG_MAX_NR_CPUS=8 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK_MODULE=1 -DCONFIG_MTK_CM_MGR_MODULE=1 -DCONFIG_MTK_DVFSRC_MODULE=1 -DCONFIG_MTK_CORE_CTL_MODULE=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT_MODULE=1 -DCONFIG_MTK_FPSGO_V3_MODULE=1 -DCONFIG_MTK_GEARLESS_SUPPORT=1 -DCONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=1 -DCONFIG_MTK_GPU_SUPPORT_MODULE=1 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_MTK_OPP_MIN=1 -DCONFIG_MTK_SCHEDULER_MODULE=1 -DCONFIG_MTK_SCHED_FAST_LOAD_TRACKING=1 -DCONFIG_MTK_SCHED_GROUP_AWARE=1 -DCONFIG_MTK_SCHED_VIP_TASK=1 -DCONFIG_MTK_THERMAL_INTERFACE_MODULE=1"

# 6. nt36532.ko (hardened Novatek NT36532 touchscreen driver from driver/)
build_and_stage nt36532 "${SRCTREE}/driver" "${SYMVERS_DIR}/cumulative.symvers" \
	CONFIG_TOUCHSCREEN_NT36xxx_HOSTDL_SPI=m

echo ">>> Staged native modules summary:"
ls -lh "${STAGE_DIR}"/*.ko.zst
du -ch "${STAGE_DIR}"/*.ko.zst | tail -n 1

# ---------------------------------------------------------------------------
# Pass 3: Re-link vmlinux + Image (or Image.gz) with embedded .ko.zst blobs
# ---------------------------------------------------------------------------
if [[ "${SKIP_PASS3}" -eq 0 ]]; then
	echo ">>> [Pass 3] Re-linking vmlinux + ${PASS3_TARGET} with embedded .ko.zst blobs..."
	"${SRCTREE}/scripts/config" --file "${OUT}/.config" \
		--enable CONFIG_APHELION_NATIVE_MODS \
		--set-str CONFIG_APHELION_NATIVE_MODS_DIR "${STAGE_DIR}"
	"${MAKE_COMMON[@]}" olddefconfig
	"${MAKE_COMMON[@]}" "${PASS3_TARGET}"
	IMG_PATH="${OUT}/arch/arm64/boot/${PASS3_TARGET}"
	ls -lh "${IMG_PATH}"
	IMG_SIZE="$(stat -c%s "${IMG_PATH}")"
	printf "%s = %d bytes (%.2f MiB) / 64 MiB boot partition\n" \
		"${PASS3_TARGET}" "${IMG_SIZE}" "$(awk -v sz="${IMG_SIZE}" 'BEGIN{printf "%.2f", sz/1048576}')"
	if [[ "${IMG_SIZE}" -gt 65011712 ]]; then
		echo "ERROR: ${PASS3_TARGET} (${IMG_SIZE} B) exceeds safe 62 MiB threshold for 64 MiB boot partition" >&2
		exit 1
	fi
fi
