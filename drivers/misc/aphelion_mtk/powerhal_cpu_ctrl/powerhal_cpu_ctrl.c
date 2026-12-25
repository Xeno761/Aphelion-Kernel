// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 powerhal_cpu_ctrl bridge.
 * Owns ADPF callback fan-out, FPSGO boost notification, DSU sport mode,
 * and per-cluster freq_qos userlimit min/max clamps (via cpufreq policy notifier).
 */

#include <linux/atomic.h>
#include <linux/cpufreq.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "powerhal_cpu_ctrl.h"

#define MAX_ADPF_CB	8
#define MAX_CLUSTERS	4
#define MAX_ADPF_SESS	64

typedef void (*fpsgo_notify_is_boost_cb)(int fpsgo_is_boosting);

extern int cpufreq_set_cci_mode(unsigned int mode);
int (*register_get_fpsgo_is_boosting_fp)(fpsgo_notify_is_boost_cb func_cb);
EXPORT_SYMBOL_GPL(register_get_fpsgo_is_boosting_fp);
int (*unregister_get_fpsgo_is_boosting_fp)(fpsgo_notify_is_boost_cb func_cb);
EXPORT_SYMBOL_GPL(unregister_get_fpsgo_is_boosting_fp);

static DEFINE_MUTEX(g_adpf_lock);
static adpfCallback g_adpf_cbs[MAX_ADPF_CB];
static struct _SESSION *g_sessions;
static long g_last_target_ns[MAX_ADPF_SESS];
static bool g_adpf_below_target[MAX_ADPF_SESS];

static DEFINE_MUTEX(g_boost_lock);
static bool g_adpf_enable = true;
static bool g_sf_hint_low_power;
static int g_last_boost_cmd;
static int g_last_boost_val;
static int g_fpsgo_boosting;
static unsigned int g_dsu_sport_mode;

struct cluster_qos_state {
	struct freq_qos_request min_req;
	struct freq_qos_request max_req;
	unsigned int first_cpu;
	unsigned int min_freq;
	unsigned int max_freq;
	bool active;
};

static DEFINE_MUTEX(g_qos_lock);
static struct cluster_qos_state g_clusters[MAX_CLUSTERS];
static int g_num_clusters;

static struct proc_dir_entry *g_proc_root;
static struct proc_dir_entry *g_proc_ctrl;

static int adpf_dispatch_locked(struct _SESSION *s)
{
	int i, ret = 0;

	if (!g_adpf_enable || !s)
		return 0;

	for (i = 0; i < MAX_ADPF_CB; i++) {
		if (g_adpf_cbs[i])
			ret = g_adpf_cbs[i](s);
	}
	return ret;
}

int adpf_register_callback(adpfCallback callback)
{
	int i, idx = -EBUSY;

	if (!callback)
		return -EINVAL;

	mutex_lock(&g_adpf_lock);
	for (i = 0; i < MAX_ADPF_CB; i++) {
		if (!g_adpf_cbs[i]) {
			g_adpf_cbs[i] = callback;
			idx = i;
			break;
		}
	}
	mutex_unlock(&g_adpf_lock);
	return idx;
}
EXPORT_SYMBOL_GPL(adpf_register_callback);

int adpf_unregister_callback(int idx)
{
	if (idx < 0 || idx >= MAX_ADPF_CB)
		return -EINVAL;

	mutex_lock(&g_adpf_lock);
	g_adpf_cbs[idx] = NULL;
	mutex_unlock(&g_adpf_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(adpf_unregister_callback);

static void notify_fpsgo_is_boost(int fpsgo_is_boosting)
{
	mutex_lock(&g_boost_lock);
	g_fpsgo_boosting = fpsgo_is_boosting;
	mutex_unlock(&g_boost_lock);
}

static void ph_boost_get_cmd(int *cmd, int *value)
{
	if (!cmd || !value)
		return;

	mutex_lock(&g_boost_lock);
	g_last_boost_cmd = *cmd;
	g_last_boost_val = *value;
	mutex_unlock(&g_boost_lock);
}

static int ph_dsu_sport_mode(unsigned int mode)
{
	if (READ_ONCE(g_dsu_sport_mode) == mode)
		return 0;
	WRITE_ONCE(g_dsu_sport_mode, mode);
	return cpufreq_set_cci_mode(mode);
}

static struct _SESSION *find_session_locked(unsigned int sid, int *out_idx)
{
	int i;

	if (!g_sessions)
		return NULL;

	for (i = 0; i < MAX_ADPF_SESS; i++) {
		if (g_sessions[i].used == SESSION_USED && g_sessions[i].sid == sid) {
			if (out_idx)
				*out_idx = i;
			return &g_sessions[i];
		}
	}
	return NULL;
}

static int ph_adpf_create_session_hint(unsigned int sid, unsigned int tgid,
				       unsigned int uid, int *threadIds,
				       int threadIds_size, long durationNanos)
{
	struct _SESSION *s = NULL;
	int i, idx = -1, copy_n, ret = 0;

	if (!g_adpf_enable || !g_sessions)
		return 0;

	mutex_lock(&g_adpf_lock);
	s = find_session_locked(sid, &idx);
	if (!s) {
		for (i = 0; i < MAX_ADPF_SESS; i++) {
			if (g_sessions[i].used == SESSION_UNUSED) {
				s = &g_sessions[i];
				idx = i;
				break;
			}
		}
	}
	if (!s) {
		mutex_unlock(&g_adpf_lock);
		return -ENOSPC;
	}

	memset(s, 0, sizeof(*s));
	s->cmd = ADPF_CREATE_HINT_SESSION;
	s->sid = sid;
	s->tgid = tgid;
	s->uid = uid;
	s->used = SESSION_USED;
	s->durationNanos = durationNanos;
	g_last_target_ns[idx] = durationNanos;
	g_adpf_below_target[idx] = false;
	copy_n = clamp(threadIds_size, 0, ADPF_MAX_THREAD);
	if (threadIds && copy_n > 0)
		memcpy(s->threadIds, threadIds, copy_n * sizeof(int));
	s->threadIds_size = copy_n;
	ret = adpf_dispatch_locked(s);
	mutex_unlock(&g_adpf_lock);
	return ret;
}

static int ph_adpf_get_preferred_rate(long long *preferredRate)
{
	if (!preferredRate)
		return -EINVAL;
	/* 120Hz preferred ADPF frame interval on TB373FU (~8.33ms) */
	*preferredRate = 8333333LL;
	return 0;
}

static int ph_adpf_update_work_duration(unsigned int sid, long targetDurationNanos)
{
	struct _SESSION *s;
	int idx = -1, ret = 0;

	mutex_lock(&g_adpf_lock);
	s = find_session_locked(sid, &idx);
	if (s && idx >= 0) {
		/* Dedup identical target duration writes */
		if (g_last_target_ns[idx] != targetDurationNanos) {
			g_last_target_ns[idx] = targetDurationNanos;
			g_adpf_below_target[idx] = false;
			s->cmd = ADPF_UPDATE_TARGET_WORK_DURATION;
			s->targetDurationNanos = targetDurationNanos;
			ret = adpf_dispatch_locked(s);
		}
	}
	mutex_unlock(&g_adpf_lock);
	return ret;
}

static int ph_adpf_report_actual_work_duration(unsigned int sid,
					       struct _ADPF_WORK_DURATION *workDuration,
					       int work_duration_size)
{
	struct _SESSION *s;
	int idx = -1, n, ret = 0;
	long actual_ns = 0, target_ns = 0;

	mutex_lock(&g_adpf_lock);
	s = find_session_locked(sid, &idx);
	if (s) {
		n = clamp(work_duration_size, 0, ADPF_MAX_THREAD);
		s->cmd = ADPF_REPORT_ACTUAL_WORK_DURATION;
		s->work_duration_size = n;
		if (workDuration && n > 0) {
			actual_ns = workDuration[n - 1].durationNanos;
			s->durationNanos = actual_ns;
		}
		if (idx >= 0)
			target_ns = g_last_target_ns[idx];
		/*
		 * Edge-triggered <80% headroom gating: forward the first
		 * below-target report so scheduler drops clocks on heavy->light
		 * transitions, then suppress consecutive duplicate reports.
		 */
		if (!(target_ns > 0 && actual_ns > 0 &&
		      actual_ns < (target_ns - (target_ns / 5)))) {
			if (idx >= 0)
				g_adpf_below_target[idx] = false;
			ret = adpf_dispatch_locked(s);
		} else if (idx < 0 || !g_adpf_below_target[idx]) {
			if (idx >= 0)
				g_adpf_below_target[idx] = true;
			ret = adpf_dispatch_locked(s);
		}
	}
	mutex_unlock(&g_adpf_lock);
	return ret;
}

static int ph_adpf_simple_cmd(unsigned int sid, unsigned int cmd, int hint)
{
	struct _SESSION *s;
	int idx = -1, ret = 0;

	mutex_lock(&g_adpf_lock);
	s = find_session_locked(sid, &idx);
	if (s) {
		s->cmd = cmd;
		s->hint = hint;
		ret = adpf_dispatch_locked(s);
		if (cmd == ADPF_CLOSE && idx >= 0) {
			s->used = SESSION_UNUSED;
			g_last_target_ns[idx] = 0;
			g_adpf_below_target[idx] = false;
		}
	}
	mutex_unlock(&g_adpf_lock);
	return ret;
}

static int ph_adpf_pause(unsigned int sid) { return ph_adpf_simple_cmd(sid, ADPF_PAUSE, 0); }
static int ph_adpf_resume(unsigned int sid) { return ph_adpf_simple_cmd(sid, ADPF_RESUME, 0); }
static int ph_adpf_close(unsigned int sid) { return ph_adpf_simple_cmd(sid, ADPF_CLOSE, 0); }
static int ph_adpf_sent_hint(unsigned int sid, int hint) { return ph_adpf_simple_cmd(sid, ADPF_SENT_HINT, hint); }

static int ph_adpf_set_threads(unsigned int sid, int *threadIds, int threadIds_size)
{
	struct _SESSION *s;
	int copy_n, ret = 0;

	mutex_lock(&g_adpf_lock);
	s = find_session_locked(sid, NULL);
	if (s) {
		copy_n = clamp(threadIds_size, 0, ADPF_MAX_THREAD);
		if (threadIds && copy_n > 0)
			memcpy(s->threadIds, threadIds, copy_n * sizeof(int));
		s->threadIds_size = copy_n;
		s->cmd = ADPF_SET_THREADS;
		ret = adpf_dispatch_locked(s);
	}
	mutex_unlock(&g_adpf_lock);
	return ret;
}

static void attach_policy_qos(struct cpufreq_policy *pol)
{
	int i;

	if (!pol)
		return;

	mutex_lock(&g_qos_lock);
	for (i = 0; i < g_num_clusters; i++) {
		if (g_clusters[i].first_cpu == pol->cpu) {
			mutex_unlock(&g_qos_lock);
			return;
		}
	}
	if (g_num_clusters >= MAX_CLUSTERS) {
		mutex_unlock(&g_qos_lock);
		return;
	}
	i = g_num_clusters;
	if (freq_qos_add_request(&pol->constraints, &g_clusters[i].min_req,
				 FREQ_QOS_MIN, pol->cpuinfo.min_freq) >= 0) {
		if (freq_qos_add_request(&pol->constraints, &g_clusters[i].max_req,
					 FREQ_QOS_MAX, pol->cpuinfo.max_freq) >= 0) {
			g_clusters[i].first_cpu = pol->cpu;
			g_clusters[i].min_freq = pol->cpuinfo.min_freq;
			g_clusters[i].max_freq = pol->cpuinfo.max_freq;
			g_clusters[i].active = true;
			g_num_clusters++;
		} else {
			freq_qos_remove_request(&g_clusters[i].min_req);
		}
	}
	mutex_unlock(&g_qos_lock);
}

static int ph_cpufreq_policy_cb(struct notifier_block *nb,
				unsigned long event, void *data)
{
	if (event == CPUFREQ_CREATE_POLICY)
		attach_policy_qos((struct cpufreq_policy *)data);
	return NOTIFY_OK;
}

static struct notifier_block g_cpufreq_nb = {
	.notifier_call = ph_cpufreq_policy_cb,
};

static void attach_existing_policies(void)
{
	int cpu;
	struct cpufreq_policy *pol;

	for_each_possible_cpu(cpu) {
		pol = cpufreq_cpu_get(cpu);
		if (!pol)
			continue;
		if (pol->cpu == cpu)
			attach_policy_qos(pol);
		cpufreq_cpu_put(pol);
	}
}

static void init_cluster_qos(void)
{
	attach_existing_policies();
	cpufreq_register_notifier(&g_cpufreq_nb, CPUFREQ_POLICY_NOTIFIER);
}

static int adpf_en_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", g_adpf_enable ? 1 : 0);
	return 0;
}

static ssize_t adpf_en_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	int val;

	if (kstrtoint_from_user(buf, count, 0, &val))
		return -EINVAL;
	g_adpf_enable = !!val;
	return count;
}

static int adpf_en_open(struct inode *inode, struct file *file)
{
	return single_open(file, adpf_en_show, NULL);
}

static const struct proc_ops adpf_en_fops = {
	.proc_open = adpf_en_open,
	.proc_read = seq_read,
	.proc_write = adpf_en_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int sf_lp_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", g_sf_hint_low_power ? 1 : 0);
	return 0;
}

static ssize_t sf_lp_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	int val;

	if (kstrtoint_from_user(buf, count, 0, &val))
		return -EINVAL;
	g_sf_hint_low_power = !!val;
	return count;
}

static int sf_lp_open(struct inode *inode, struct file *file)
{
	return single_open(file, sf_lp_show, NULL);
}

static const struct proc_ops sf_lp_fops = {
	.proc_open = sf_lp_open,
	.proc_read = seq_read,
	.proc_write = sf_lp_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int perfserv_freq_show(struct seq_file *m, void *v)
{
	int i;

	if (READ_ONCE(g_num_clusters) == 0)
		attach_existing_policies();

	mutex_lock(&g_qos_lock);
	for (i = 0; i < g_num_clusters; i++)
		seq_printf(m, "cluster %d (cpu%u) min:%u max:%u\n",
			   i, g_clusters[i].first_cpu,
			   g_clusters[i].min_freq, g_clusters[i].max_freq);
	mutex_unlock(&g_qos_lock);
	return 0;
}

static ssize_t perfserv_freq_write(struct file *file, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	char kbuf[64];
	int cid;
	unsigned int min_f, max_f;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	if (sscanf(kbuf, "%d %u %u", &cid, &min_f, &max_f) != 3)
		return -EINVAL;

	if (READ_ONCE(g_num_clusters) == 0)
		attach_existing_policies();

	mutex_lock(&g_qos_lock);
	if (cid < 0 || cid >= g_num_clusters || !g_clusters[cid].active) {
		mutex_unlock(&g_qos_lock);
		return -EINVAL;
	}
	if (min_f > 0) {
		g_clusters[cid].min_freq = min_f;
		freq_qos_update_request(&g_clusters[cid].min_req, min_f);
	}
	if (max_f > 0) {
		g_clusters[cid].max_freq = max_f;
		freq_qos_update_request(&g_clusters[cid].max_req, max_f);
	}
	mutex_unlock(&g_qos_lock);
	return count;
}

static int perfserv_freq_open(struct inode *inode, struct file *file)
{
	return single_open(file, perfserv_freq_show, NULL);
}

static const struct proc_ops perfserv_freq_fops = {
	.proc_open = perfserv_freq_open,
	.proc_read = seq_read,
	.proc_write = perfserv_freq_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init powerhal_cpu_ctrl_init(void)
{
	g_sessions = kcalloc(MAX_ADPF_SESS, sizeof(*g_sessions), GFP_KERNEL);
	if (!g_sessions)
		return -ENOMEM;

	init_cluster_qos();

	boost_get_cmd_fp = ph_boost_get_cmd;
	powerhal_dsu_sport_mode_fp = ph_dsu_sport_mode;
	powerhal_adpf_create_session_hint_fp = ph_adpf_create_session_hint;
	powerhal_adpf_get_hint_session_preferred_rate_fp = ph_adpf_get_preferred_rate;
	powerhal_adpf_update_work_duration_fp = ph_adpf_update_work_duration;
	powerhal_adpf_report_actual_work_duration_fp = ph_adpf_report_actual_work_duration;
	powerhal_adpf_pause_fp = ph_adpf_pause;
	powerhal_adpf_resume_fp = ph_adpf_resume;
	powerhal_adpf_close_fp = ph_adpf_close;
	powerhal_adpf_sent_hint_fp = ph_adpf_sent_hint;
	powerhal_adpf_set_threads_fp = ph_adpf_set_threads;

	if (register_get_fpsgo_is_boosting_fp)
		register_get_fpsgo_is_boosting_fp(notify_fpsgo_is_boost);

	g_proc_root = proc_mkdir("perfmgr_aphelion", NULL);
	if (g_proc_root) {
		g_proc_ctrl = proc_mkdir("cpu_ctrl", g_proc_root);
		if (g_proc_ctrl) {
			proc_create("adpf_enable", 0644, g_proc_ctrl, &adpf_en_fops);
			proc_create("sf_hint_low_power_enabled", 0644, g_proc_ctrl, &sf_lp_fops);
			proc_create("perfserv_freq", 0644, g_proc_ctrl, &perfserv_freq_fops);
		}
	}

	pr_info("powerhal_cpu_ctrl: active bridge init (clusters=%d, adpf=%d)\n",
		g_num_clusters, g_adpf_enable);
	return 0;
}

static void __exit powerhal_cpu_ctrl_exit(void)
{
	int i;

	cpufreq_unregister_notifier(&g_cpufreq_nb, CPUFREQ_POLICY_NOTIFIER);

	if (g_proc_ctrl)
		remove_proc_subtree("cpu_ctrl", g_proc_root);
	if (g_proc_root)
		remove_proc_entry("perfmgr_aphelion", NULL);

	if (unregister_get_fpsgo_is_boosting_fp)
		unregister_get_fpsgo_is_boosting_fp(notify_fpsgo_is_boost);

	boost_get_cmd_fp = NULL;
	powerhal_dsu_sport_mode_fp = NULL;
	powerhal_adpf_create_session_hint_fp = NULL;
	powerhal_adpf_get_hint_session_preferred_rate_fp = NULL;
	powerhal_adpf_update_work_duration_fp = NULL;
	powerhal_adpf_report_actual_work_duration_fp = NULL;
	powerhal_adpf_pause_fp = NULL;
	powerhal_adpf_resume_fp = NULL;
	powerhal_adpf_close_fp = NULL;
	powerhal_adpf_sent_hint_fp = NULL;
	powerhal_adpf_set_threads_fp = NULL;

	mutex_lock(&g_qos_lock);
	for (i = 0; i < g_num_clusters; i++) {
		if (g_clusters[i].active) {
			freq_qos_remove_request(&g_clusters[i].min_req);
			freq_qos_remove_request(&g_clusters[i].max_req);
			g_clusters[i].active = false;
		}
	}
	mutex_unlock(&g_qos_lock);

	kfree(g_sessions);
	g_sessions = NULL;
}

module_init(powerhal_cpu_ctrl_init);
module_exit(powerhal_cpu_ctrl_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 active powerhal_cpu_ctrl & ADPF arbiter");
