// SPDX-License-Identifier: GPL-2.0
/*
 * Aphelion adaptive kernel performance profiles
 *
 * Exposes /sys/kernel/aphelion_profile/{mode,status} to switch bounded,
 * event-driven kernel subsystem defaults without polling daemons or
 * overriding MediaTek vendor thermal/DVFS limits:
 *
 *   mode         PELT      vfs_cache_pressure  vmstat_s  dirty_wb_cs
 *   battery (0)  32 ms (1)         80             30        3000
 *   balanced(1)  16 ms (2)         50             20        1500
 *   perf    (2)   8 ms (4)         35             20         500
 *   gaming  (3)   8 ms (4)         25             20         500
 */

#include <linux/dcache.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/vmstat.h>
#include <linux/writeback.h>
#include <linux/compaction.h>

#ifdef CONFIG_ZRAM_MULTI_COMP
extern u8 sysctl_zram_recomp_immediate;
#endif

extern unsigned int sched_pelt_get_multiplier(void);
extern int sched_pelt_set_multiplier(unsigned int mult);

enum aphelion_profile_id {
	APHELION_PROFILE_BATTERY = 0,
	APHELION_PROFILE_BALANCED,
	APHELION_PROFILE_PERFORMANCE,
	APHELION_PROFILE_GAMING,
	APHELION_PROFILE_COUNT,
};

struct aphelion_profile_cfg {
	const char *name;
	unsigned int pelt_mult;
	int vfs_cache_pressure;
	int vmstat_interval_sec;
	unsigned int dirty_wb_cs;
	unsigned int compaction_proact;
	u8 zram_recomp_imm;
};

static const struct aphelion_profile_cfg profile_table[APHELION_PROFILE_COUNT] = {
	[APHELION_PROFILE_BATTERY] = {
		.name = "battery",
		.pelt_mult = 1,
		.vfs_cache_pressure = 80,
		.vmstat_interval_sec = 30,
		.dirty_wb_cs = 3000,
		.compaction_proact = 0,
		.zram_recomp_imm = 2,
	},
	[APHELION_PROFILE_BALANCED] = {
		.name = "balanced",
		.pelt_mult = 2,
		.vfs_cache_pressure = 50,
		.vmstat_interval_sec = 20,
		.dirty_wb_cs = 1500,
		.compaction_proact = 0,
		.zram_recomp_imm = 1,
	},
	[APHELION_PROFILE_PERFORMANCE] = {
		.name = "performance",
		.pelt_mult = 4,
		.vfs_cache_pressure = 35,
		.vmstat_interval_sec = 20,
		.dirty_wb_cs = 500,
		.compaction_proact = 5,
		.zram_recomp_imm = 1,
	},
	[APHELION_PROFILE_GAMING] = {
		.name = "gaming",
		.pelt_mult = 4,
		.vfs_cache_pressure = 25,
		.vmstat_interval_sec = 20,
		.dirty_wb_cs = 500,
		.compaction_proact = 5,
		.zram_recomp_imm = 0,
	},
};

static DEFINE_MUTEX(aphelion_profile_lock);
static BLOCKING_NOTIFIER_HEAD(aphelion_profile_chain);
static enum aphelion_profile_id current_profile = APHELION_PROFILE_BALANCED;
static int last_pelt_rc;
static struct kobject *aphelion_profile_kobj;

static void apply_profile_locked(enum aphelion_profile_id id)
{
	const struct aphelion_profile_cfg *cfg = &profile_table[id];
	unsigned int old_wb = READ_ONCE(dirty_writeback_interval);

	last_pelt_rc = sched_pelt_set_multiplier(cfg->pelt_mult);
	WRITE_ONCE(sysctl_vfs_cache_pressure, cfg->vfs_cache_pressure);
#ifdef CONFIG_SMP
	WRITE_ONCE(sysctl_stat_interval, cfg->vmstat_interval_sec * HZ);
#endif
	WRITE_ONCE(dirty_writeback_interval, cfg->dirty_wb_cs);
	if (cfg->dirty_wb_cs && (!old_wb || cfg->dirty_wb_cs < old_wb))
		wakeup_flusher_threads(WB_REASON_PERIODIC);
	WRITE_ONCE(sysctl_compaction_proactiveness, cfg->compaction_proact);
#ifdef CONFIG_ZRAM_MULTI_COMP
	WRITE_ONCE(sysctl_zram_recomp_immediate, cfg->zram_recomp_imm);
#endif
	current_profile = id;
	blocking_notifier_call_chain(&aphelion_profile_chain, (unsigned long)id, NULL);
}

int aphelion_profile_register_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&aphelion_profile_chain, nb);
}
EXPORT_SYMBOL_GPL(aphelion_profile_register_notifier);

int aphelion_profile_unregister_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&aphelion_profile_chain, nb);
}
EXPORT_SYMBOL_GPL(aphelion_profile_unregister_notifier);

int aphelion_profile_get_mode(void)
{
	return (int)READ_ONCE(current_profile);
}
EXPORT_SYMBOL_GPL(aphelion_profile_get_mode);

static int parse_profile_input(const char *buf, enum aphelion_profile_id *out)
{
	char val[24];
	size_t len;
	int i;

	len = strscpy(val, skip_spaces(buf), sizeof(val));
	if ((ssize_t)len < 0)
		return -EINVAL;

	strim(val);
	if (!strcmp(val, "reset") || !strcmp(val, "default")) {
		*out = APHELION_PROFILE_BALANCED;
		return 0;
	}

	for (i = 0; i < APHELION_PROFILE_COUNT; i++) {
		if (!strcmp(val, profile_table[i].name)) {
			*out = i;
			return 0;
		}
	}

	if (kstrtoint(val, 10, &i) == 0 && i >= 0 && i < APHELION_PROFILE_COUNT) {
		*out = i;
		return 0;
	}

	return -EINVAL;
}

static ssize_t mode_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	ssize_t off = 0;
	int i;

	mutex_lock(&aphelion_profile_lock);
	for (i = 0; i < APHELION_PROFILE_COUNT; i++) {
		if (i == current_profile)
			off += sysfs_emit_at(buf, off, "[%s]", profile_table[i].name);
		else
			off += sysfs_emit_at(buf, off, "%s", profile_table[i].name);
		off += sysfs_emit_at(buf, off, i + 1 < APHELION_PROFILE_COUNT ? " " : "\n");
	}
	mutex_unlock(&aphelion_profile_lock);
	return off;
}

static ssize_t mode_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	enum aphelion_profile_id next;

	if (parse_profile_input(buf, &next))
		return -EINVAL;

	mutex_lock(&aphelion_profile_lock);
	if (next != current_profile) {
		apply_profile_locked(next);
		sysfs_notify(aphelion_profile_kobj, NULL, "mode");
	}
	mutex_unlock(&aphelion_profile_lock);

	return count;
}

static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	ssize_t len;

	mutex_lock(&aphelion_profile_lock);
	len = sysfs_emit(buf,
			 "profile=%s (%d)\npelt_mult=%u pelt_rc=%d\nvfs_cache_pressure=%d\nvmstat_interval_s=%d\ndirty_writeback_cs=%u\ncompaction_proactiveness=%u\nzram_recomp_immediate=%u\n",
			 profile_table[current_profile].name,
			 current_profile,
			 sched_pelt_get_multiplier(),
			 last_pelt_rc,
			 READ_ONCE(sysctl_vfs_cache_pressure),
#ifdef CONFIG_SMP
			 READ_ONCE(sysctl_stat_interval) / HZ,
#else
			 0,
#endif
			 READ_ONCE(dirty_writeback_interval),
			 READ_ONCE(sysctl_compaction_proactiveness),
#ifdef CONFIG_ZRAM_MULTI_COMP
			 READ_ONCE(sysctl_zram_recomp_immediate)
#else
			 0
#endif
			 );
	mutex_unlock(&aphelion_profile_lock);
	return len;
}

static struct kobj_attribute mode_attr = __ATTR_RW(mode);
static struct kobj_attribute status_attr = __ATTR_RO(status);

static struct attribute *aphelion_profile_attrs[] = {
	&mode_attr.attr,
	&status_attr.attr,
	NULL,
};

static const struct attribute_group aphelion_profile_group = {
	.attrs = aphelion_profile_attrs,
};

static int __init aphelion_profile_init(void)
{
	int rc;

	aphelion_profile_kobj = kobject_create_and_add("aphelion_profile", kernel_kobj);
	if (!aphelion_profile_kobj)
		return -ENOMEM;

	rc = sysfs_create_group(aphelion_profile_kobj, &aphelion_profile_group);
	if (rc) {
		kobject_put(aphelion_profile_kobj);
		aphelion_profile_kobj = NULL;
		return rc;
	}

	mutex_lock(&aphelion_profile_lock);
	apply_profile_locked(APHELION_PROFILE_BALANCED);
	mutex_unlock(&aphelion_profile_lock);

	return 0;
}
late_initcall(aphelion_profile_init);
