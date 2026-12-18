// SPDX-License-Identifier: GPL-2.0-only
/*
 * Aphelion boot-image-embedded native module substitution.
 *
 * Allows explicitly staged, source-built, zstd-compressed .ko modules
 * embedded inside vmlinux (.rodata.aphelion_mods) to supersede matching
 * stock vendor modules inside load_module() while preserving stock
 * vendor_boot/vendor_dlkm partitions, module load order, dependencies,
 * signatures, ELF checks, and module parameters.
 */

#define pr_fmt(fmt) "aphelion_native: " fmt

#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/vmalloc.h>
#include <linux/zstd.h>

#include "internal.h"

enum aphelion_mod_state {
	APHELION_MOD_IDLE = 0,
	APHELION_MOD_SUBSTITUTED,
	APHELION_MOD_EXCLUDED,
	APHELION_MOD_FAILED,
};

struct aphelion_native_mod {
	const char *name;
	const u8 *data;
	size_t zstd_len;
	size_t raw_len;
	atomic_t state;
};

#include "aphelion_native_table.h"

static struct aphelion_native_mod aphelion_native_mods[] = {
	APHELION_NATIVE_MOD_ENTRIES
	{ .name = NULL }
};

static bool aphelion_native_enabled = true;
/* Temporary bisection: enable cpufreq_sugov_ext + scheduler first while
 * isolating the bootanimation reboot across the GPU/FPSGO stack.
 */
static char aphelion_native_exclude[256] = "ged,mali_kbase_mt6897_r44,mtk_fpsgo";

static int __init aphelion_native_setup(char *str)
{
	if (!str)
		return 0;

	if (kstrtobool(str, &aphelion_native_enabled))
		pr_warn("invalid aphelion.native_mods value '%s'\n", str);

	return 0;
}
early_param("aphelion.native_mods", aphelion_native_setup);

static int __init aphelion_native_exclude_setup(char *str)
{
	if (str)
		strscpy(aphelion_native_exclude, str,
			sizeof(aphelion_native_exclude));
	return 0;
}
early_param("aphelion.native_mods_exclude", aphelion_native_exclude_setup);

static bool is_module_excluded(const char *name)
{
	const char *p = aphelion_native_exclude;
	size_t nlen = strlen(name);

	if (!*p || !nlen)
		return false;

	while (*p) {
		const char *comma = strchr(p, ',');
		size_t tok_len = comma ? (size_t)(comma - p) : strlen(p);

		if (tok_len == nlen) {
			size_t i;

			for (i = 0; i < nlen; i++) {
				char a = p[i] == '-' ? '_' : p[i];
				char b = name[i] == '-' ? '_' : name[i];

				if (a != b)
					break;
			}
			if (i == nlen)
				return true;
		}

		if (!comma)
			break;
		p = comma + 1;
	}
	return false;
}

static bool is_supported_platform(void)
{
	static int cached = -1;
	int val = READ_ONCE(cached);

	if (unlikely(val < 0)) {
		val = of_machine_is_compatible("mediatek,mt6897") ? 1 : 0;
		WRITE_ONCE(cached, val);
	}
	return val != 0;
}

static struct aphelion_native_mod *find_entry(const char *name)
{
	struct aphelion_native_mod *entry;

	if (!name || !*name)
		return NULL;

	for (entry = aphelion_native_mods; entry->name; entry++) {
		if (!strcmp(entry->name, name))
			return entry;
	}
	return NULL;
}

static int decompress_entry(const struct aphelion_native_mod *entry,
			    void **out_buf)
{
	size_t ws_size = zstd_dctx_workspace_bound();
	void *workspace;
	void *dst;
	zstd_dctx *dctx;
	size_t ret;

	if (!entry->data || !entry->zstd_len || !entry->raw_len)
		return -EINVAL;

	/* Sanity guard against corrupt/absurd embedded descriptor sizes. */
	if (entry->raw_len > (16UL * 1024 * 1024))
		return -E2BIG;

	workspace = vmalloc(ws_size);
	if (!workspace)
		return -ENOMEM;

	dst = vmalloc(entry->raw_len);
	if (!dst) {
		vfree(workspace);
		return -ENOMEM;
	}

	dctx = zstd_init_dctx(workspace, ws_size);
	if (!dctx) {
		vfree(dst);
		vfree(workspace);
		return -ENOMEM;
	}

	ret = zstd_decompress_dctx(dctx, dst, entry->raw_len,
				   entry->data, entry->zstd_len);
	vfree(workspace);

	if (zstd_is_error(ret)) {
		pr_err("%s: zstd decompress failed (code %u)\n",
		       entry->name, zstd_get_error_code(ret));
		vfree(dst);
		return -EIO;
	}

	if (ret != entry->raw_len) {
		pr_err("%s: decompressed size mismatch (%zu != %zu)\n",
		       entry->name, ret, entry->raw_len);
		vfree(dst);
		return -EIO;
	}

	*out_buf = dst;
	return 0;
}

/*
 * Returns:
 *   1 if an embedded replacement was decompressed into *out_buf / *out_len
 *     (caller owns *out_buf and frees it with vfree()).
 *   0 if no substitution applies (or decompression failed and caller should
 *     fall back to loading the original stock module).
 */
int aphelion_native_get_module(const char *name, void **out_buf, size_t *out_len)
{
	struct aphelion_native_mod *entry;
	void *buf = NULL;
	int err;

	if (!aphelion_native_enabled)
		return 0;

	if (!is_supported_platform())
		return 0;

	entry = find_entry(name);
	if (!entry)
		return 0;

	if (is_module_excluded(name)) {
		atomic_set(&entry->state, APHELION_MOD_EXCLUDED);
		pr_info("%s: excluded by cmdline; loading stock module\n", name);
		return 0;
	}

	if (atomic_read(&entry->state) == APHELION_MOD_FAILED)
		return 0;

	err = decompress_entry(entry, &buf);
	if (err) {
		atomic_set(&entry->state, APHELION_MOD_FAILED);
		pr_err("%s: substitution failed (%d); falling back to stock\n",
		       name, err);
		return 0;
	}

	atomic_cmpxchg(&entry->state, APHELION_MOD_IDLE,
		       APHELION_MOD_SUBSTITUTED);
	if (atomic_read(&entry->state) == APHELION_MOD_FAILED) {
		vfree(buf);
		return 0;
	}
	pr_info("substituting %s (%zu -> %zu bytes, zstd)\n",
		name, entry->zstd_len, entry->raw_len);

	*out_buf = buf;
	*out_len = entry->raw_len;
	return 1;
}

void aphelion_native_mark_failed(const char *name)
{
	struct aphelion_native_mod *entry = find_entry(name);

	if (entry)
		atomic_set(&entry->state, APHELION_MOD_FAILED);
}

#ifdef CONFIG_SYSFS
static const char *state_to_str(int state)
{
	switch (state) {
	case APHELION_MOD_IDLE:
		return "idle";
	case APHELION_MOD_SUBSTITUTED:
		return "substituted";
	case APHELION_MOD_EXCLUDED:
		return "excluded";
	case APHELION_MOD_FAILED:
		return "failed";
	default:
		return "unknown";
	}
}

static ssize_t aphelion_native_mods_show(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 char *buf)
{
	struct aphelion_native_mod *entry;
	ssize_t len = 0;

	len += sysfs_emit_at(buf, len, "enabled=%d platform_ok=%d\n",
			     aphelion_native_enabled ? 1 : 0,
			     is_supported_platform() ? 1 : 0);

	for (entry = aphelion_native_mods; entry->name; entry++) {
		len += sysfs_emit_at(buf, len, "%s %zu %zu %s\n",
				     entry->name, entry->raw_len,
				     entry->zstd_len,
				     state_to_str(atomic_read(&entry->state)));
	}
	return len;
}

static struct kobj_attribute aphelion_native_mods_attr =
	__ATTR_RO(aphelion_native_mods);

static int __init aphelion_native_sysfs_init(void)
{
	int err = sysfs_create_file(kernel_kobj, &aphelion_native_mods_attr.attr);

	if (err)
		pr_warn("failed to create /sys/kernel/aphelion_native_mods (%d)\n",
			err);
	return 0;
}
late_initcall(aphelion_native_sysfs_init);
#endif
