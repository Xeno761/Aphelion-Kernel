// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MediaTek gpufreq_v2 wrapper for MT6897.
 * Dispatches all hardware DVFS/power operations to stock mtk_gpufreq_mt6897
 * via gpufreq_register_gpufreq_fp() / gpufreq_register_gpuppm_fp(), preserving
 * all GPUEB, PMIC, AVS, thermal, and PBM safety limits.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include <gpufreq_v2.h>

static DEFINE_MUTEX(g_wrapper_lock);
static struct gpufreq_platform_fp *g_platform_fp;
static struct gpuppm_platform_fp *g_gpuppm_fp;
static struct gpufreq_shared_status *g_shared_status;

/* Commit deduplication state & telemetry */
static bool g_dedup_enable = true;
module_param_named(dedup_enable, g_dedup_enable, bool, 0644);
MODULE_PARM_DESC(dedup_enable, "skip redundant gpufreq commits at same OPP");

static unsigned int g_commit_count;
module_param_named(commit_count, g_commit_count, uint, 0444);

static unsigned int g_commit_dedup_count;
module_param_named(commit_dedup_count, g_commit_dedup_count, uint, 0444);

static unsigned int g_dual_commit_count;
module_param_named(dual_commit_count, g_dual_commit_count, uint, 0444);

static unsigned int g_dual_dedup_count;
module_param_named(dual_dedup_count, g_dual_dedup_count, uint, 0444);

static int g_last_gpu_opp = -1;
static int g_last_stack_opp = -1;

/* GED callback pointers exported to ged.ko */
unsigned long (*ged_get_last_commit_idx_fp)(void);
EXPORT_SYMBOL_GPL(ged_get_last_commit_idx_fp);

unsigned long (*ged_get_last_commit_top_idx_fp)(void);
EXPORT_SYMBOL_GPL(ged_get_last_commit_top_idx_fp);

unsigned long (*ged_get_last_commit_stack_idx_fp)(void);
EXPORT_SYMBOL_GPL(ged_get_last_commit_stack_idx_fp);

static inline void reset_commit_cache_locked(void)
{
	g_last_gpu_opp = -1;
	g_last_stack_opp = -1;
}

void gpufreq_register_gpufreq_fp(struct gpufreq_platform_fp *platform_fp)
{
	struct gpufreq_shared_status *shared;
	void (*set_cb)(struct gpufreq_shared_status *) = NULL;

	mutex_lock(&g_wrapper_lock);
	if (!g_shared_status)
		g_shared_status = kzalloc(sizeof(*g_shared_status), GFP_KERNEL);
	g_platform_fp = platform_fp;
	shared = g_shared_status;
	if (platform_fp)
		set_cb = platform_fp->set_shared_status;
	reset_commit_cache_locked();
	mutex_unlock(&g_wrapper_lock);

	/* Never hold g_wrapper_lock across vendor callbacks (prevents reentry deadlock). */
	if (set_cb && shared)
		set_cb(shared);

	/* Wire mtk_gpu_hal callbacks when present */
	if (platform_fp) {
		mtk_get_gpu_cur_freq_fp = gpufreq_get_cur_freq;
		mtk_get_gpu_cur_oppidx_fp = gpufreq_get_cur_oppidx;
		mtk_get_gpu_limit_index_fp = gpufreq_get_cur_limit_idx;
		mtk_get_gpu_limiter_fp = gpufreq_get_cur_limiter;
	}
}
EXPORT_SYMBOL_GPL(gpufreq_register_gpufreq_fp);

void gpufreq_register_gpuppm_fp(struct gpuppm_platform_fp *platform_fp)
{
	struct gpufreq_shared_status *shared;
	void (*set_cb)(struct gpufreq_shared_status *) = NULL;

	mutex_lock(&g_wrapper_lock);
	if (!g_shared_status)
		g_shared_status = kzalloc(sizeof(*g_shared_status), GFP_KERNEL);
	g_gpuppm_fp = platform_fp;
	shared = g_shared_status;
	if (platform_fp)
		set_cb = platform_fp->set_shared_status;
	reset_commit_cache_locked();
	mutex_unlock(&g_wrapper_lock);

	/* Never hold g_wrapper_lock across vendor callbacks (prevents reentry deadlock). */
	if (set_cb && shared)
		set_cb(shared);
}
EXPORT_SYMBOL_GPL(gpufreq_register_gpuppm_fp);

unsigned int gpufreq_bringup(void)
{
	return 0;
}
EXPORT_SYMBOL_GPL(gpufreq_bringup);

unsigned int gpufreq_power_ctrl_enable(void)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->power_ctrl_enable)
		ret = g_platform_fp->power_ctrl_enable();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_power_ctrl_enable);

unsigned int gpufreq_active_sleep_ctrl_enable(void)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->active_sleep_ctrl_enable)
		ret = g_platform_fp->active_sleep_ctrl_enable();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_active_sleep_ctrl_enable);

unsigned int gpufreq_get_power_state(void)
{
	unsigned int ret = GPU_PWR_OFF;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->get_power_state)
		ret = g_platform_fp->get_power_state();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_power_state);

unsigned int gpufreq_get_dvfs_state(void)
{
	unsigned int ret = DVFS_DISABLE;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->get_dvfs_state)
		ret = g_platform_fp->get_dvfs_state();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_dvfs_state);

unsigned int gpufreq_get_shader_present(void)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->get_shader_present)
		ret = g_platform_fp->get_shader_present();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_shader_present);

unsigned int gpufreq_get_segment_id(void)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_shared_status)
		ret = g_shared_status->segment_id;
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_segment_id);

void gpufreq_dump_infra_status(void)
{
	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->dump_infra_status)
		g_platform_fp->dump_infra_status(NULL, NULL, 0);
	mutex_unlock(&g_wrapper_lock);
}
EXPORT_SYMBOL_GPL(gpufreq_dump_infra_status);

void gpufreq_dump_infra_status_logbuffer(char *log_buf, int *log_len, int log_size)
{
	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->dump_infra_status)
		g_platform_fp->dump_infra_status(log_buf, log_len, log_size);
	mutex_unlock(&g_wrapper_lock);
}
EXPORT_SYMBOL_GPL(gpufreq_dump_infra_status_logbuffer);

unsigned int gpufreq_get_cur_freq(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_cur_fstack)
			ret = g_platform_fp->get_cur_fstack();
		else if (g_platform_fp->get_cur_fgpu)
			ret = g_platform_fp->get_cur_fgpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_freq);

unsigned int gpufreq_get_cur_volt(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_cur_vstack)
			ret = g_platform_fp->get_cur_vstack();
		else if (g_platform_fp->get_cur_vgpu)
			ret = g_platform_fp->get_cur_vgpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_volt);

unsigned int gpufreq_get_cur_vsram(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_cur_vsram_stack)
			ret = g_platform_fp->get_cur_vsram_stack();
		else if (g_platform_fp->get_cur_vsram_gpu)
			ret = g_platform_fp->get_cur_vsram_gpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_vsram);

unsigned int gpufreq_get_cur_power(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_cur_pstack)
			ret = g_platform_fp->get_cur_pstack();
		else if (g_platform_fp->get_cur_pgpu)
			ret = g_platform_fp->get_cur_pgpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_power);

unsigned int gpufreq_get_max_power(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_max_pstack)
			ret = g_platform_fp->get_max_pstack();
		else if (g_platform_fp->get_max_pgpu)
			ret = g_platform_fp->get_max_pgpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_max_power);

unsigned int gpufreq_get_min_power(enum gpufreq_target target)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_min_pstack)
			ret = g_platform_fp->get_min_pstack();
		else if (g_platform_fp->get_min_pgpu)
			ret = g_platform_fp->get_min_pgpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_min_power);

int gpufreq_get_cur_oppidx(enum gpufreq_target target)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_cur_idx_stack)
			ret = g_platform_fp->get_cur_idx_stack();
		else if (g_platform_fp->get_cur_idx_gpu)
			ret = g_platform_fp->get_cur_idx_gpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_oppidx);

int gpufreq_get_opp_num(enum gpufreq_target target)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_opp_num_stack)
			ret = g_platform_fp->get_opp_num_stack();
		else if (g_platform_fp->get_opp_num_gpu)
			ret = g_platform_fp->get_opp_num_gpu();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_opp_num);

unsigned int gpufreq_get_freq_by_idx(enum gpufreq_target target, int oppidx)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_fstack_by_idx)
			ret = g_platform_fp->get_fstack_by_idx(oppidx);
		else if (g_platform_fp->get_fgpu_by_idx)
			ret = g_platform_fp->get_fgpu_by_idx(oppidx);
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_freq_by_idx);

unsigned int gpufreq_get_power_by_idx(enum gpufreq_target target, int oppidx)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_pstack_by_idx)
			ret = g_platform_fp->get_pstack_by_idx(oppidx);
		else if (g_platform_fp->get_pgpu_by_idx)
			ret = g_platform_fp->get_pgpu_by_idx(oppidx);
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_power_by_idx);

int gpufreq_get_oppidx_by_freq(enum gpufreq_target target, unsigned int freq)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_idx_by_fstack)
			ret = g_platform_fp->get_idx_by_fstack(freq);
		else if (g_platform_fp->get_idx_by_fgpu)
			ret = g_platform_fp->get_idx_by_fgpu(freq);
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_oppidx_by_freq);

unsigned int gpufreq_get_leakage_power(enum gpufreq_target target, unsigned int volt)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_lkg_pstack)
			ret = g_platform_fp->get_lkg_pstack(volt, 30);
		else if (g_platform_fp->get_lkg_pgpu)
			ret = g_platform_fp->get_lkg_pgpu(volt, 30);
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_leakage_power);

unsigned int gpufreq_get_dynamic_power(enum gpufreq_target target,
				       unsigned int freq, unsigned int volt)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp) {
		if (target == TARGET_STACK && g_platform_fp->get_dyn_pstack)
			ret = g_platform_fp->get_dyn_pstack(freq, volt);
		else if (g_platform_fp->get_dyn_pgpu)
			ret = g_platform_fp->get_dyn_pgpu(freq, volt);
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_dynamic_power);

int gpufreq_get_cur_temperature(void)
{
	int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->update_temperature)
		g_platform_fp->update_temperature();
	if (g_shared_status)
		ret = g_shared_status->temperature;
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_temperature);

int gpufreq_set_limit(enum gpufreq_target target,
		      enum gpuppm_limiter limiter, int ceiling_info, int floor_info)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	reset_commit_cache_locked();
	if (g_gpuppm_fp && g_gpuppm_fp->set_limit)
		ret = g_gpuppm_fp->set_limit(target, limiter, ceiling_info, floor_info, 0);
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_set_limit);

int gpufreq_get_cur_limit_idx(enum gpufreq_target target, enum gpuppm_limit_type limit)
{
	int ret = GPUFREQ_ENOENT;

	(void)target;
	mutex_lock(&g_wrapper_lock);
	if (g_gpuppm_fp) {
		if (limit == GPUPPM_CEILING && g_gpuppm_fp->get_ceiling)
			ret = g_gpuppm_fp->get_ceiling();
		else if (limit == GPUPPM_FLOOR && g_gpuppm_fp->get_floor)
			ret = g_gpuppm_fp->get_floor();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_limit_idx);

unsigned int gpufreq_get_cur_limiter(enum gpufreq_target target, enum gpuppm_limit_type limit)
{
	unsigned int ret = 0;

	(void)target;
	mutex_lock(&g_wrapper_lock);
	if (g_gpuppm_fp) {
		if (limit == GPUPPM_CEILING && g_gpuppm_fp->get_c_limiter)
			ret = g_gpuppm_fp->get_c_limiter();
		else if (limit == GPUPPM_FLOOR && g_gpuppm_fp->get_f_limiter)
			ret = g_gpuppm_fp->get_f_limiter();
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_cur_limiter);

int gpufreq_power_control(enum gpufreq_power_state power)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	reset_commit_cache_locked();
	if (g_platform_fp && g_platform_fp->power_control)
		ret = g_platform_fp->power_control(power);
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_power_control);

int gpufreq_active_sleep_control(enum gpufreq_power_state power)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	reset_commit_cache_locked();
	if (g_platform_fp && g_platform_fp->active_sleep_control)
		ret = g_platform_fp->active_sleep_control(power);
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_active_sleep_control);

int gpufreq_commit(enum gpufreq_target target, int oppidx)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	g_commit_count++;
	if (g_dedup_enable && g_platform_fp && g_platform_fp->get_power_state &&
	    g_platform_fp->get_dvfs_state &&
	    g_platform_fp->get_power_state() == GPU_PWR_ON &&
	    g_platform_fp->get_dvfs_state() == DVFS_FREE) {
		if ((target == TARGET_STACK && g_last_stack_opp == oppidx) ||
		    (target != TARGET_STACK && g_last_gpu_opp == oppidx)) {
			g_commit_dedup_count++;
			mutex_unlock(&g_wrapper_lock);
			return GPUFREQ_SUCCESS;
		}
	}

	if (g_gpuppm_fp && g_gpuppm_fp->limited_commit) {
		ret = g_gpuppm_fp->limited_commit(target, oppidx);
		if (ret == GPUFREQ_SUCCESS) {
			if (target == TARGET_STACK)
				g_last_stack_opp = oppidx;
			else
				g_last_gpu_opp = oppidx;
		}
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_commit);

int gpufreq_dual_commit(int gpu_oppidx, int stack_oppidx)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	g_dual_commit_count++;
	if (g_dedup_enable && g_platform_fp && g_platform_fp->get_power_state &&
	    g_platform_fp->get_dvfs_state &&
	    g_platform_fp->get_power_state() == GPU_PWR_ON &&
	    g_platform_fp->get_dvfs_state() == DVFS_FREE &&
	    g_last_gpu_opp == gpu_oppidx && g_last_stack_opp == stack_oppidx) {
		g_dual_dedup_count++;
		mutex_unlock(&g_wrapper_lock);
		return GPUFREQ_SUCCESS;
	}

	if (g_gpuppm_fp && g_gpuppm_fp->limited_dual_commit) {
		ret = g_gpuppm_fp->limited_dual_commit(gpu_oppidx, stack_oppidx);
		if (ret == GPUFREQ_SUCCESS) {
			g_last_gpu_opp = gpu_oppidx;
			g_last_stack_opp = stack_oppidx;
		}
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_dual_commit);

struct gpufreq_core_mask_info *gpufreq_get_core_mask_table(void)
{
	struct gpufreq_core_mask_info *ret = NULL;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->get_core_mask_table)
		ret = g_platform_fp->get_core_mask_table();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_core_mask_table);

unsigned int gpufreq_get_core_num(void)
{
	unsigned int ret = 0;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->get_core_num)
		ret = g_platform_fp->get_core_num();
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_get_core_num);

void gpufreq_pdca_config(enum gpufreq_power_state power)
{
	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->pdca_config)
		g_platform_fp->pdca_config(power);
	mutex_unlock(&g_wrapper_lock);
}
EXPORT_SYMBOL_GPL(gpufreq_pdca_config);

void gpufreq_pdca_polling_ack(enum gpufreq_power_state power)
{
	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->pdca_polling_ack)
		g_platform_fp->pdca_polling_ack(power);
	mutex_unlock(&g_wrapper_lock);
}
EXPORT_SYMBOL_GPL(gpufreq_pdca_polling_ack);

void gpufreq_fake_mtcmos_control(enum gpufreq_power_state power)
{
	(void)power;
}
EXPORT_SYMBOL_GPL(gpufreq_fake_mtcmos_control);

void gpufreq_hardstop_dump_slog(void);
void gpufreq_hardstop_dump_slog(void)
{
	gpufreq_dump_infra_status();
}
EXPORT_SYMBOL_GPL(gpufreq_hardstop_dump_slog);

const struct gpufreq_opp_info *gpufreq_get_working_table(enum gpufreq_target target)
{
	const struct gpufreq_opp_info *tbl = NULL;

	mutex_lock(&g_wrapper_lock);
	if (g_shared_status) {
		if (target == TARGET_STACK ||
		    (target == TARGET_DEFAULT && g_shared_status->dual_buck &&
		     g_shared_status->opp_num_stack > 0))
			tbl = g_shared_status->working_table_stack;
		else
			tbl = g_shared_status->working_table_gpu;
	}
	mutex_unlock(&g_wrapper_lock);
	return tbl;
}
EXPORT_SYMBOL_GPL(gpufreq_get_working_table);

int gpufreq_set_mfgsys_config(enum gpufreq_config_target target, enum gpufreq_config_value val)
{
	int ret = GPUFREQ_ENOENT;

	mutex_lock(&g_wrapper_lock);
	if (g_platform_fp && g_platform_fp->set_mfgsys_config) {
		g_platform_fp->set_mfgsys_config(target, val);
		ret = GPUFREQ_SUCCESS;
	}
	mutex_unlock(&g_wrapper_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(gpufreq_set_mfgsys_config);

static int __init mtk_gpufreq_wrapper_init(void)
{
	g_shared_status = kzalloc(sizeof(*g_shared_status), GFP_KERNEL);
	if (!g_shared_status)
		return -ENOMEM;

	pr_info("[GPU/FREQ] clean-room wrapper initialized (dedup=%d)\n", g_dedup_enable);
	return 0;
}

static void __exit mtk_gpufreq_wrapper_exit(void)
{
	mutex_lock(&g_wrapper_lock);
	g_platform_fp = NULL;
	g_gpuppm_fp = NULL;
	kfree(g_shared_status);
	g_shared_status = NULL;
	mutex_unlock(&g_wrapper_lock);
}

module_init(mtk_gpufreq_wrapper_init);
module_exit(mtk_gpufreq_wrapper_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Aphelion clean-room MediaTek gpufreq_v2 wrapper for MT6897");
