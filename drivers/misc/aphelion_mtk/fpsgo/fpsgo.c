// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 fpsgo.ko leaf plugin wiring into native mtk_fpsgo.ko.
 * Tracks active render slots and smooths frame-budget quotas to reduce
 * single-frame micro-stutter.
 */

#include <linux/atomic.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>

extern int (*fpsgo_rl_create_render_in_list_fp)(int pid, unsigned long long bufID);
extern void (*fpsgo_rl_delete_render_info_fp)(int pid, unsigned long long bufID);
extern void (*fpsgo_set_last_quota_fp)(int pid, unsigned long long bufId,
				       int last_origin_quota);
extern void (*fpsgo_set_last_quota_fps_ori_fp)(int pid, unsigned long long bufId,
					       unsigned int target_fps_ori);
extern void (*fpsgo_set_last_target_t_fp)(int pid, unsigned long long bufId,
					  unsigned long long last_target_t);

static bool quota_smooth = true;
module_param(quota_smooth, bool, 0644);
MODULE_PARM_DESC(quota_smooth, "enable EMA frame-budget quota tracking (default 1)");

#define MAX_FPSGO_SLOTS 32
struct fpsgo_slot {
	int pid;
	unsigned long long buf_id;
	int ema_quota;
	unsigned int target_fps;
	unsigned long long last_target_ns;
	bool used;
};

static DEFINE_SPINLOCK(g_slot_lock);
static struct fpsgo_slot g_slots[MAX_FPSGO_SLOTS];
static atomic64_t g_render_creates = ATOMIC64_INIT(0);
static atomic64_t g_render_deletes = ATOMIC64_INIT(0);
static atomic64_t g_quota_updates = ATOMIC64_INIT(0);

static struct fpsgo_slot *find_slot_locked(int pid, unsigned long long buf_id, bool create)
{
	int i, free_idx = -1;

	for (i = 0; i < MAX_FPSGO_SLOTS; i++) {
		if (g_slots[i].used && g_slots[i].pid == pid &&
		    g_slots[i].buf_id == buf_id)
			return &g_slots[i];
		if (!g_slots[i].used && free_idx < 0)
			free_idx = i;
	}
	if (create && free_idx >= 0) {
		g_slots[free_idx].used = true;
		g_slots[free_idx].pid = pid;
		g_slots[free_idx].buf_id = buf_id;
		g_slots[free_idx].ema_quota = 0;
		g_slots[free_idx].target_fps = 0;
		g_slots[free_idx].last_target_ns = 0;
		return &g_slots[free_idx];
	}
	return NULL;
}

static int aphelion_rl_create(int pid, unsigned long long bufID)
{
	unsigned long flags;

	spin_lock_irqsave(&g_slot_lock, flags);
	find_slot_locked(pid, bufID, true);
	spin_unlock_irqrestore(&g_slot_lock, flags);
	atomic64_inc(&g_render_creates);
	return 0;
}

static void aphelion_rl_delete(int pid, unsigned long long bufID)
{
	unsigned long flags;
	struct fpsgo_slot *s;

	spin_lock_irqsave(&g_slot_lock, flags);
	s = find_slot_locked(pid, bufID, false);
	if (s)
		s->used = false;
	spin_unlock_irqrestore(&g_slot_lock, flags);
	atomic64_inc(&g_render_deletes);
}

static void aphelion_set_last_quota(int pid, unsigned long long bufId,
				    int last_origin_quota)
{
	unsigned long flags;
	struct fpsgo_slot *s;

	if (READ_ONCE(quota_smooth) && last_origin_quota > 0) {
		spin_lock_irqsave(&g_slot_lock, flags);
		s = find_slot_locked(pid, bufId, true);
		if (s) {
			if (s->ema_quota <= 0)
				s->ema_quota = last_origin_quota;
			else
				s->ema_quota = (s->ema_quota * 3 + last_origin_quota) >> 2;
		}
		spin_unlock_irqrestore(&g_slot_lock, flags);
	}
	atomic64_inc(&g_quota_updates);
}

static void aphelion_set_last_quota_fps_ori(int pid, unsigned long long bufId,
					    unsigned int target_fps_ori)
{
	unsigned long flags;
	struct fpsgo_slot *s;

	spin_lock_irqsave(&g_slot_lock, flags);
	s = find_slot_locked(pid, bufId, false);
	if (s)
		s->target_fps = target_fps_ori;
	spin_unlock_irqrestore(&g_slot_lock, flags);
}

static void aphelion_set_last_target_t(int pid, unsigned long long bufId,
				       unsigned long long last_target_t)
{
	unsigned long flags;
	struct fpsgo_slot *s;

	spin_lock_irqsave(&g_slot_lock, flags);
	s = find_slot_locked(pid, bufId, false);
	if (s)
		s->last_target_ns = last_target_t;
	spin_unlock_irqrestore(&g_slot_lock, flags);
}

static struct proc_dir_entry *g_fpsgo_proc;

static int fpsgo_proc_show(struct seq_file *m, void *v)
{
	struct fpsgo_slot snap[MAX_FPSGO_SLOTS];
	unsigned long flags;
	int i, active = 0;

	spin_lock_irqsave(&g_slot_lock, flags);
	memcpy(snap, g_slots, sizeof(snap));
	spin_unlock_irqrestore(&g_slot_lock, flags);

	for (i = 0; i < MAX_FPSGO_SLOTS; i++) {
		if (snap[i].used)
			active++;
	}

	seq_printf(m, "quota_smooth=%d active_slots=%d creates=%lld deletes=%lld quota_updates=%lld\n",
		   READ_ONCE(quota_smooth) ? 1 : 0, active,
		   atomic64_read(&g_render_creates),
		   atomic64_read(&g_render_deletes),
		   atomic64_read(&g_quota_updates));

	for (i = 0; i < MAX_FPSGO_SLOTS; i++) {
		if (!snap[i].used)
			continue;
		seq_printf(m, "pid=%d buf_id=%llu ema_quota=%d target_fps=%u last_target_ns=%llu\n",
			   snap[i].pid, snap[i].buf_id, snap[i].ema_quota,
			   snap[i].target_fps, snap[i].last_target_ns);
	}
	return 0;
}

static int fpsgo_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, fpsgo_proc_show, NULL);
}

static const struct proc_ops fpsgo_proc_ops = {
	.proc_open = fpsgo_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init fpsgo_leaf_init(void)
{
	fpsgo_rl_create_render_in_list_fp = aphelion_rl_create;
	fpsgo_rl_delete_render_info_fp = aphelion_rl_delete;
	fpsgo_set_last_quota_fp = aphelion_set_last_quota;
	fpsgo_set_last_quota_fps_ori_fp = aphelion_set_last_quota_fps_ori;
	fpsgo_set_last_target_t_fp = aphelion_set_last_target_t;
	g_fpsgo_proc = proc_create("fpsgo_aphelion", 0444, NULL, &fpsgo_proc_ops);
	pr_info("fpsgo: active leaf tracker attached to mtk_fpsgo (quota_smooth=%d)\n",
		quota_smooth);
	return 0;
}

static void __exit fpsgo_leaf_exit(void)
{
	if (g_fpsgo_proc)
		remove_proc_entry("fpsgo_aphelion", NULL);
	fpsgo_rl_create_render_in_list_fp = NULL;
	fpsgo_rl_delete_render_info_fp = NULL;
	fpsgo_set_last_quota_fp = NULL;
	fpsgo_set_last_quota_fps_ori_fp = NULL;
	fpsgo_set_last_target_t_fp = NULL;
}

module_init(fpsgo_leaf_init);
module_exit(fpsgo_leaf_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 active fpsgo leaf tracker");
