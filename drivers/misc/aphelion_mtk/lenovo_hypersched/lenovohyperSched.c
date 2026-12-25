// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room Lenovo lenovohyperSched replacement.
 * Preserves /proc/lenovo_hyperschedule interfaces and exports while
 * letting Aphelion's native scheduler.ko + BORE + powerhal_cpu_ctrl own
 * fair task placement without a competing replace_next_task_fair hook.
 */

#include <linux/atomic.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

static bool g_hyper_enable;
static unsigned long g_ux_period_ns = 1000000000UL;
static unsigned long g_ux_runtime_ns = 200000000UL;
static unsigned int g_ux_logctl;
static struct proc_dir_entry *g_hyper_dir;

void android_rvh_replace_next_task_fair_handler(void)
{
	/* Intentionally yielded to native scheduler.ko VIP/BORE picker. */
}
EXPORT_SYMBOL_GPL(android_rvh_replace_next_task_fair_handler);

void hyper_module_modprobe_finish(void)
{
}
EXPORT_SYMBOL_GPL(hyper_module_modprobe_finish);

static int hs_en_show(struct seq_file *m, void *v)
{
	seq_printf(m, "hyper_sched_enable: %s\n", g_hyper_enable ? "enable" : "disable");
	return 0;
}

static ssize_t hs_en_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	int val;

	if (kstrtoint_from_user(buf, count, 0, &val))
		return -EINVAL;
	g_hyper_enable = !!val;
	return count;
}

static int hs_en_open(struct inode *inode, struct file *file) { return single_open(file, hs_en_show, NULL); }
static const struct proc_ops hs_en_fops = {
	.proc_open = hs_en_open, .proc_read = seq_read,
	.proc_write = hs_en_write, .proc_lseek = seq_lseek, .proc_release = single_release,
};

static int hs_period_show(struct seq_file *m, void *v)
{
	seq_printf(m, "hyper_ux_period: %luns\n", g_ux_period_ns);
	return 0;
}
static int hs_period_open(struct inode *inode, struct file *file) { return single_open(file, hs_period_show, NULL); }
static const struct proc_ops hs_period_fops = {
	.proc_open = hs_period_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static int hs_runtime_show(struct seq_file *m, void *v)
{
	seq_printf(m, "hyper_ux_runtime: %luns\n", g_ux_runtime_ns);
	return 0;
}
static int hs_runtime_open(struct inode *inode, struct file *file) { return single_open(file, hs_runtime_show, NULL); }
static const struct proc_ops hs_runtime_fops = {
	.proc_open = hs_runtime_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static int hs_logctl_show(struct seq_file *m, void *v)
{
	seq_printf(m, "0x%x\n", g_ux_logctl);
	return 0;
}
static int hs_logctl_open(struct inode *inode, struct file *file) { return single_open(file, hs_logctl_show, NULL); }
static const struct proc_ops hs_logctl_fops = {
	.proc_open = hs_logctl_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static int hs_stat_show(struct seq_file *m, void *v)
{
	seq_puts(m, "hyper_task:0;hyper_ux_boost_task:0\n");
	return 0;
}
static int hs_stat_open(struct inode *inode, struct file *file) { return single_open(file, hs_stat_show, NULL); }
static const struct proc_ops hs_stat_fops = {
	.proc_open = hs_stat_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static int __init lenovohyperSched_init(void)
{
	g_hyper_dir = proc_mkdir("lenovo_hyperschedule", NULL);
	if (g_hyper_dir) {
		proc_create("enable", 0644, g_hyper_dir, &hs_en_fops);
		proc_create("ux_period", 0644, g_hyper_dir, &hs_period_fops);
		proc_create("ux_runtime", 0644, g_hyper_dir, &hs_runtime_fops);
		proc_create("ux_logctl", 0644, g_hyper_dir, &hs_logctl_fops);
		proc_create("ux_stat", 0444, g_hyper_dir, &hs_stat_fops);
	}
	pr_info("lenovohyperSched: clean-room init (yielded fair picker to scheduler.ko)\n");
	return 0;
}

static void __exit lenovohyperSched_exit(void)
{
	if (g_hyper_dir)
		remove_proc_subtree("lenovo_hyperschedule", NULL);
}

module_init(lenovohyperSched_init);
module_exit(lenovohyperSched_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("Clean-room Lenovo hyperSched arbitration stub");
