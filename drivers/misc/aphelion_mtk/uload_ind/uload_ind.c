// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 uload_ind CPU over-utilization indicator.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

typedef void (*load_track_cb_t)(unsigned int loading);
extern int reg_loading_tracking_sp(load_track_cb_t cb);
extern int unreg_loading_tracking_sp(load_track_cb_t cb);

static unsigned int g_curr_loading;
static bool g_onoff = true;
static struct proc_dir_entry *g_proc_dir;

static void uload_cb(unsigned int loading)
{
	WRITE_ONCE(g_curr_loading, loading);
}

static int uload_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%u\n", READ_ONCE(g_curr_loading));
	return 0;
}
static int uload_open(struct inode *inode, struct file *file) { return single_open(file, uload_show, NULL); }
static const struct proc_ops uload_fops = {
	.proc_open = uload_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static int __init uload_ind_init(void)
{
	reg_loading_tracking_sp(uload_cb);
	g_proc_dir = proc_mkdir("uload_ind_aphelion", NULL);
	if (g_proc_dir)
		proc_create("curr_cpu_loading", 0444, g_proc_dir, &uload_fops);
	pr_info("uload_ind: clean-room init (onoff=%d)\n", g_onoff);
	return 0;
}

static void __exit uload_ind_exit(void)
{
	if (g_proc_dir)
		remove_proc_subtree("uload_ind_aphelion", NULL);
	unreg_loading_tracking_sp(uload_cb);
}

module_init(uload_ind_init);
module_exit(uload_ind_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 clean-room uload_ind");
