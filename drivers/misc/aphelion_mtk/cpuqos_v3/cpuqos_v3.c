// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 CPUQoS v3 driver (cpuqos_v3.ko).
 *
 * Reconstructed from interface/behavior analysis of Lenovo TB373FU stock
 * cpuqos_v3.ko (MT6897 / 6.1.138) and drivers/misc/aphelion_mtk/sched/eas/group.h.
 *
 * Improvements/hardening vs. stock:
 *  - Deduplicate per-CPU mtk_cpuqos_set(pd) writes on context switch when
 *    the effective partition ID (pd) has not changed (hot-path optimization).
 *  - Strict bounds check css_id >= 0 && css_id < MAX_CSS (fixes stock OOB
 *    path when css_id == 50 in __map_css_pd()).
 *  - Proper get_task_struct()/put_task_struct() refcounting in set_task_pd().
 *  - Proper put_device()/iounmap() and full proc/sysfs/tracepoint teardown
 *    on module exit.
 *  - Return proper -EFAULT/-EINVAL from cpuqos_ctl_ioctl() instead of -EPERM.
 */

#define pr_fmt(fmt) "cpuqos_v3: " fmt

#include <linux/cgroup.h>
#include <linux/cpu.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/ioctl.h>
#include <linux/kernfs.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/percpu.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/smp.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <trace/events/task.h>
#include <trace/hooks/cgroup.h>
#include <trace/hooks/fpsimd.h>

#include <linux/sched/cputime.h>
#include <kernel/sched/sched.h>
#include <common.h>

#define MAX_GROUPS		7
#define MAX_CSS			50
#define DEFAULT_PD		3
#define CPUQOS_MODE_DISABLE	3
#define CPUQOS_SLBC_MODE_OFFS	0x9c
#define CPUQOS_SLBC_STAT_OFFS	0x8c

#define get_cpuqos_task(p) \
	(&((struct mtk_task *)&(p)->android_vendor_data1)->cpuqos_task)

struct _CPUQOS_V3_PACKAGE {
	u32 mode;
	int pid;
	int set_task;
	int group_id;
	int set_group;
};

#define CPUQOS_V3_SET_MODE	_IOW('g', 14, struct _CPUQOS_V3_PACKAGE)
#define CPUQOS_V3_SET_TASK	_IOW('g', 15, struct _CPUQOS_V3_PACKAGE)
#define CPUQOS_V3_SET_GROUP	_IOW('g', 16, struct _CPUQOS_V3_PACKAGE)

extern int slbc_sram_read(u32 offset);
extern int slbc_sram_write(u32 offset, u32 val);

int set_group_pd(int group_id, int pd);
int set_task_pd(int pid, int pd);
int set_ct_group(int group_id, bool set);
int set_ct_task(int pid, bool set);
int set_cpuqos_mode(int mode);

int (*mtk_cpuqos_css_map)(int css_id);
EXPORT_SYMBOL_GPL(mtk_cpuqos_css_map);

void (*mtk_cpuqos_set)(int pd);
EXPORT_SYMBOL_GPL(mtk_cpuqos_set);

static const char *const cpuqos_group_paths[MAX_GROUPS] = {
	"/",
	"/foreground",
	"/background",
	"/top-app",
	"/rt",
	"/system",
	"/system-background",
};

static int group_css_map[MAX_GROUPS] = { -1, -1, -1, -1, -1, -1, -1 };
static int css_pd_map[MAX_CSS];
static int cpuqos_perf_mode = CPUQOS_MODE_DISABLE;
static int plat_enable;
static u32 use_ram_base;
static int cpuqos_trace_en;
static int cpuqos_boot_done;
static void __iomem *ram_base;
static struct device_node *cpuqos_node;
static struct kobject *cpuqos_kobj;
static struct proc_dir_entry *cpuqos_proc_dir;
static struct proc_dir_entry *cpuqos_proc_ioctl;
static bool hooks_registered;

static DEFINE_PER_CPU(int, cur_cpu_pd) = -1;

static int cpuqos_v3_resolve_pd(struct task_struct *p)
{
	struct cpuqos_task_struct *ct;
	struct cgroup_subsys_state *css;
	int pd = DEFAULT_PD;

	if (READ_ONCE(cpuqos_perf_mode) == CPUQOS_MODE_DISABLE)
		return 0;

	ct = get_cpuqos_task(p);
	if (READ_ONCE(ct->rank) == 1)
		return READ_ONCE(ct->pd);

	rcu_read_lock();
	css = task_css(p, cpu_cgrp_id);
	if (css && css->id >= 0 && css->id < MAX_CSS) {
		int mapped = READ_ONCE(css_pd_map[css->id]);

		if (mapped >= 0)
			pd = mapped;
	}
	rcu_read_unlock();

	return pd;
}

static void cpuqos_v3_write_pd(int pd)
{
	void (*fn)(int);
	int prev;

	prev = this_cpu_read(cur_cpu_pd);
	if (prev == pd)
		return;

	this_cpu_write(cur_cpu_pd, pd);
	fn = READ_ONCE(mtk_cpuqos_set);
	if (fn)
		fn(pd);
}

static void cpuqos_v3_sync_task(struct task_struct *p)
{
	int pd;

	if (!p)
		return;
	preempt_disable();
	pd = cpuqos_v3_resolve_pd(p);
	cpuqos_v3_write_pd(pd);
	preempt_enable();
}

static void cpuqos_v3_sync_current_mb(void *info)
{
	struct task_struct *p = (struct task_struct *)info;

	if (p && p != current)
		return;

	smp_rmb();
	cpuqos_v3_sync_task(current);
}

static void cpuqos_v3_hook_attach(void *data, struct cgroup_subsys *ss,
				  struct cgroup_taskset *tset)
{
	struct cgroup_subsys_state *css;
	struct task_struct *p;

	if (!tset || !ss || ss->id != cpu_cgrp_id)
		return;

	cgroup_taskset_for_each(p, css, tset) {
		if (p == current)
			cpuqos_v3_sync_task(p);
	}
}

static void cpuqos_v3_hook_switch(void *data, struct task_struct *prev,
				  struct task_struct *next)
{
	if (next)
		cpuqos_v3_sync_task(next);
}

static void cpuqos_v3_task_newtask(void *data, struct task_struct *task,
				   unsigned long clone_flags)
{
	struct cpuqos_task_struct *ct;

	if (!task)
		return;
	ct = get_cpuqos_task(task);
	ct->pd = DEFAULT_PD;
	ct->rank = 0;
}

int set_group_pd(int group_id, int pd)
{
	int css_id, new_pd, old_pd;

	if (group_id < 0 || group_id >= MAX_GROUPS)
		return -EINVAL;
	if (!plat_enable || READ_ONCE(cpuqos_perf_mode) == CPUQOS_MODE_DISABLE)
		return -EINVAL;

	css_id = READ_ONCE(group_css_map[group_id]);
	if (css_id < 0 || css_id >= MAX_CSS)
		return -EINVAL;

	new_pd = (pd >= 0) ? pd : DEFAULT_PD;
	old_pd = READ_ONCE(css_pd_map[css_id]);
	if (old_pd == new_pd)
		return 0;

	WRITE_ONCE(css_pd_map[css_id], new_pd);
	smp_wmb();
	cpuqos_v3_sync_task(current);
	smp_call_function(cpuqos_v3_sync_current_mb, NULL, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(set_group_pd);

int set_task_pd(int pid, int pd)
{
	struct task_struct *p;
	struct cpuqos_task_struct *ct;
	int new_pd, new_rank;

	if (pid <= 0)
		return -EINVAL;
	if (!plat_enable || READ_ONCE(cpuqos_perf_mode) == CPUQOS_MODE_DISABLE)
		return -EINVAL;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (!p) {
		rcu_read_unlock();
		return -ESRCH;
	}
	get_task_struct(p);
	rcu_read_unlock();

	ct = get_cpuqos_task(p);
	if (pd >= 0) {
		new_pd = pd;
		new_rank = 1;
	} else {
		new_pd = DEFAULT_PD;
		new_rank = 0;
	}

	WRITE_ONCE(ct->pd, new_pd);
	WRITE_ONCE(ct->rank, new_rank);
	smp_wmb();
	cpuqos_v3_sync_task(current);
	smp_call_function(cpuqos_v3_sync_current_mb, NULL, 0);

	put_task_struct(p);
	return 0;
}
EXPORT_SYMBOL_GPL(set_task_pd);

int set_ct_group(int group_id, bool set)
{
	return set_group_pd(group_id, set ? 2 : 3);
}
EXPORT_SYMBOL_GPL(set_ct_group);

int set_ct_task(int pid, bool set)
{
	return set_task_pd(pid, set ? 2 : -1);
}
EXPORT_SYMBOL_GPL(set_ct_task);

int set_cpuqos_mode(int mode)
{
	if (mode < 0 || mode > CPUQOS_MODE_DISABLE)
		return -EINVAL;
	if (!plat_enable)
		return -ENODEV;

	WRITE_ONCE(cpuqos_perf_mode, mode);
	if (use_ram_base && ram_base)
		writel((u32)mode, ram_base);
	else
		slbc_sram_write(CPUQOS_SLBC_MODE_OFFS, (u32)mode);

	smp_wmb();
	cpuqos_v3_sync_task(current);
	smp_call_function(cpuqos_v3_sync_current_mb, NULL, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(set_cpuqos_mode);

static void __map_css_pd(struct cgroup_subsys_state *css, char *path_buf)
{
	int i, (*map_fn)(int);

	if (!css || !css->cgroup || !css->cgroup->kn)
		return;

	kernfs_path_from_node(css->cgroup->kn, NULL, path_buf, 50);
	for (i = 0; i < MAX_GROUPS; i++) {
		if (strcmp(cpuqos_group_paths[i], path_buf) != 0)
			continue;
		if (css->id < 0 || css->id >= MAX_CSS)
			continue;

		group_css_map[i] = css->id;
		if (READ_ONCE(cpuqos_perf_mode) == CPUQOS_MODE_DISABLE) {
			css_pd_map[css->id] = 0;
		} else {
			map_fn = READ_ONCE(mtk_cpuqos_css_map);
			css_pd_map[css->id] = map_fn ? map_fn(css->id) : 0;
		}
		pr_info("group_id=%d, path=%s, css_id=%d, pd_map=%d\n",
			i, path_buf, css->id, css_pd_map[css->id]);
	}
}

static void __map_css_children(struct cgroup_subsys_state *css, char *path_buf)
{
	struct cgroup_subsys_state *child;

	rcu_read_lock();
	css_for_each_child(child, css) {
		__map_css_pd(child, path_buf);
		__map_css_children(child, path_buf);
	}
	rcu_read_unlock();
}

static int cpuqos_v3_init_cgroup_pd_map(void)
{
	struct cgroup_subsys_state *root_css;
	char path_buf[50];
	int i;

	for (i = 0; i < MAX_CSS; i++)
		css_pd_map[i] = DEFAULT_PD;

	memset(path_buf, 0, sizeof(path_buf));

	rcu_read_lock();
	root_css = task_css(current, cpu_cgrp_id);
	if (!root_css || !root_css->ss || !root_css->ss->root) {
		rcu_read_unlock();
		return -ENOENT;
	}
	while (root_css && root_css->parent)
		root_css = root_css->parent;
	if (!root_css) {
		rcu_read_unlock();
		return -ENOENT;
	}
	__map_css_pd(root_css, path_buf);
	__map_css_children(root_css, path_buf);
	rcu_read_unlock();

	return 0;
}

static ssize_t cpuqos_boot_complete_store(struct kobject *kobj,
					  struct kobj_attribute *attr,
					  const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(cpuqos_boot_done, val);
	return count;
}

static ssize_t cpuqos_boot_complete_show(struct kobject *kobj,
					 struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", READ_ONCE(cpuqos_boot_done));
}

static ssize_t cpuqos_trace_enable_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(cpuqos_trace_en, !!val);
	return count;
}

static ssize_t cpuqos_trace_enable_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", READ_ONCE(cpuqos_trace_en));
}

static ssize_t resource_percentage_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	int stat = plat_enable ? slbc_sram_read(CPUQOS_SLBC_STAT_OFFS) : -ENODEV;

	return scnprintf(buf, PAGE_SIZE, "mode=%d stat=0x%x\n",
			 READ_ONCE(cpuqos_perf_mode), stat);
}

static struct kobj_attribute boot_complete_attr =
	__ATTR_RW(cpuqos_boot_complete);
static struct kobj_attribute trace_enable_attr =
	__ATTR_RW(cpuqos_trace_enable);
static struct kobj_attribute resource_pct_attr =
	__ATTR_RO(resource_percentage);

static struct attribute *cpuqos_attrs[] = {
	&boot_complete_attr.attr,
	&trace_enable_attr.attr,
	&resource_pct_attr.attr,
	NULL,
};

static struct attribute_group cpuqos_attr_group = {
	.attrs = cpuqos_attrs,
};

static int init_cpuqos_common_sysfs(void)
{
	int ret;

	cpuqos_kobj = kobject_create_and_add("cpuqos", kernel_kobj);
	if (!cpuqos_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(cpuqos_kobj, &cpuqos_attr_group);
	if (ret) {
		kobject_put(cpuqos_kobj);
		cpuqos_kobj = NULL;
	}
	return ret;
}

static void cleanup_cpuqos_common_sysfs(void)
{
	if (cpuqos_kobj) {
		sysfs_remove_group(cpuqos_kobj, &cpuqos_attr_group);
		kobject_put(cpuqos_kobj);
		cpuqos_kobj = NULL;
	}
}

static long cpuqos_ctl_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	struct _CPUQOS_V3_PACKAGE pkg;

	memset(&pkg, 0, sizeof(pkg));

	switch (cmd) {
	case CPUQOS_V3_SET_MODE:
		if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
			return -EFAULT;
		return set_cpuqos_mode((int)pkg.mode);
	case CPUQOS_V3_SET_TASK:
		if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
			return -EFAULT;
		return set_task_pd(pkg.pid, pkg.set_task ? 2 : -1);
	case CPUQOS_V3_SET_GROUP:
		if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
			return -EFAULT;
		return set_group_pd(pkg.group_id, pkg.set_group ? 2 : 3);
	default:
		pr_info("%s: unknown cmd %x\n", __func__, cmd);
		return -EINVAL;
	}
}

static const struct proc_ops cpuqos_ioctl_fops = {
	.proc_ioctl = cpuqos_ctl_ioctl,
};

static int platform_cpuqos_v3_probe(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct platform_device *res_pdev;
	struct resource *res;
	u32 enable = 0;

	cpuqos_node = node;
	if (!of_property_read_u32(node, "enable", &enable))
		plat_enable = (int)enable;
	else
		pr_info("%s unable to get plat_enable\n", __func__);

	pr_info("cpuqos_v3 plat_enable=%d\n", plat_enable);

	if (of_property_read_u32(node, "ram-base", &use_ram_base)) {
		pr_info("failed to find ram-base @ %s\n", __func__);
		use_ram_base = 0;
	}

	res_pdev = of_find_device_by_node(node);
	if (!res_pdev) {
		pr_info("failed to find cpuqos_v3 pdev @ %s\n", __func__);
		return 0;
	}

	res = platform_get_resource(res_pdev, IORESOURCE_MEM, 0);
	if (res) {
		ram_base = ioremap(res->start, resource_size(res));
		if (!ram_base)
			pr_err("%s: failed to ioremap cpuqos_v3 resource\n", __func__);
	} else {
		pr_info("%s can't get cpuqos_v3 resource\n", __func__);
	}

	put_device(&res_pdev->dev);
	return 0;
}

static const struct of_device_id cpuqos_v3_of_match[] = {
	{ .compatible = "mediatek,cpuqos-v3" },
	{},
};
MODULE_DEVICE_TABLE(of, cpuqos_v3_of_match);

static struct platform_driver cpuqos_v3_driver = {
	.probe = platform_cpuqos_v3_probe,
	.driver = {
		.name = "cpuqos_v3",
		.of_match_table = cpuqos_v3_of_match,
	},
};

static int __init cpuqos_v3_init(void)
{
	int ret;

	ret = platform_driver_register(&cpuqos_v3_driver);
	if (ret)
		return ret;

	if (!plat_enable) {
		pr_info("cpuqos_v3 is disable at this platform\n");
		return 0;
	}

	ret = init_cpuqos_common_sysfs();
	if (ret) {
		pr_info("init cpuqos sysfs failed\n");
		goto err_plat;
	}

	WRITE_ONCE(cpuqos_perf_mode, CPUQOS_MODE_DISABLE);

	ret = cpuqos_v3_init_cgroup_pd_map();
	if (ret) {
		pr_info("init cpuqos failed\n");
		goto err_sysfs;
	}

	ret = register_trace_android_vh_cgroup_attach(cpuqos_v3_hook_attach, NULL);
	if (ret) {
		pr_info("register android_vh_cgroup_attach failed\n");
		goto err_sysfs;
	}

	ret = register_trace_android_vh_is_fpsimd_save(cpuqos_v3_hook_switch, NULL);
	if (ret) {
		pr_info("register android_vh_is_fpsimd_save failed\n");
		goto err_unreg_attach;
	}

	ret = register_trace_task_newtask(cpuqos_v3_task_newtask, NULL);
	if (ret) {
		pr_info("register trace_task_newtask failed\n");
		goto err_unreg_switch;
	}

	hooks_registered = true;

	cpuqos_proc_dir = proc_mkdir("cpuqosmgr", NULL);
	if (cpuqos_proc_dir)
		cpuqos_proc_ioctl = proc_create("cpuqos_ioctl", 0660,
						cpuqos_proc_dir,
						&cpuqos_ioctl_fops);
	if (!cpuqos_proc_ioctl) {
		pr_info("cpuqos folder create failed\n");
		ret = -ENOMEM;
		goto err_unreg_all;
	}

	pr_info("init cpuqos mode = %d\n", READ_ONCE(cpuqos_perf_mode));
	ret = set_cpuqos_mode(READ_ONCE(cpuqos_perf_mode));
	if (ret)
		pr_info("init set cpuqos mode failed\n");

	pr_info("cpuqos working!\n");
	return 0;

err_unreg_all:
	unregister_trace_task_newtask(cpuqos_v3_task_newtask, NULL);
err_unreg_switch:
	unregister_trace_android_vh_is_fpsimd_save(cpuqos_v3_hook_switch, NULL);
err_unreg_attach:
	unregister_trace_android_vh_cgroup_attach(cpuqos_v3_hook_attach, NULL);
	hooks_registered = false;
err_sysfs:
	cleanup_cpuqos_common_sysfs();
err_plat:
	platform_driver_unregister(&cpuqos_v3_driver);
	return ret;
}

static void __exit cpuqos_v3_exit(void)
{
	if (cpuqos_proc_ioctl) {
		remove_proc_entry("cpuqos_ioctl", cpuqos_proc_dir);
		cpuqos_proc_ioctl = NULL;
	}
	if (cpuqos_proc_dir) {
		remove_proc_entry("cpuqosmgr", NULL);
		cpuqos_proc_dir = NULL;
	}
	if (hooks_registered) {
		unregister_trace_task_newtask(cpuqos_v3_task_newtask, NULL);
		unregister_trace_android_vh_is_fpsimd_save(cpuqos_v3_hook_switch, NULL);
		unregister_trace_android_vh_cgroup_attach(cpuqos_v3_hook_attach, NULL);
		hooks_registered = false;
	}
	cleanup_cpuqos_common_sysfs();
	if (ram_base) {
		iounmap(ram_base);
		ram_base = NULL;
	}
	platform_driver_unregister(&cpuqos_v3_driver);
}

module_init(cpuqos_v3_init);
module_exit(cpuqos_v3_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek MT6897 CPUQoS v3 driver");
