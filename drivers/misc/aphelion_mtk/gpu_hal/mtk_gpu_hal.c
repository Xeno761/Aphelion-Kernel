// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 mtk_gpu_hal dispatcher.
 * Exports all 83 function pointers and wrapper functions connecting
 * Mali, GED, gpufreq_wrapper, gpufreq_mt6897, swpm, and perf_common.
 */

#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <gpufreq_v2.h>
#include <mtk_gpu_utility.h>

struct gpu_power_change_entry {
	struct list_head list;
	char name[64];
	void (*callback)(int power_on);
};

static DEFINE_MUTEX(g_power_cb_lock);
static LIST_HEAD(g_power_cb_list);

/* Function pointers populated by Mali / GED / gpufreq_wrapper */
void (*mtk_adaptive_power_notify_fp)(void);
EXPORT_SYMBOL_GPL(mtk_adaptive_power_notify_fp);

void (*mtk_custom_boost_gpu_freq_fp)(unsigned int ui32FreqLevel);
EXPORT_SYMBOL_GPL(mtk_custom_boost_gpu_freq_fp);

unsigned int (*mtk_custom_get_gpu_freq_level_count_fp)(void);
EXPORT_SYMBOL_GPL(mtk_custom_get_gpu_freq_level_count_fp);

void (*mtk_custom_upbound_gpu_freq_fp)(unsigned int ui32FreqLevel);
EXPORT_SYMBOL_GPL(mtk_custom_upbound_gpu_freq_fp);

void (*mtk_dump_gpu_memory_usage_fp)(void);
EXPORT_SYMBOL_GPL(mtk_dump_gpu_memory_usage_fp);

void (*mtk_dvfs_loading_mode_fp)(int i32LoadingMode);
EXPORT_SYMBOL_GPL(mtk_dvfs_loading_mode_fp);

void (*mtk_dvfs_margin_value_fp)(int i32MarginValue);
EXPORT_SYMBOL_GPL(mtk_dvfs_margin_value_fp);

void (*mtk_dvfs_workload_mode_fp)(int i32WorkloadMode);
EXPORT_SYMBOL_GPL(mtk_dvfs_workload_mode_fp);

unsigned int (*mtk_get_bottom_gpu_freq_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_bottom_gpu_freq_fp);

int (*mtk_get_dvfs_loading_mode_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_dvfs_loading_mode_fp);

int (*mtk_get_dvfs_margin_value_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_dvfs_margin_value_fp);

int (*mtk_get_dvfs_workload_mode_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_dvfs_workload_mode_fp);

unsigned int (*mtk_get_fastdvfs_mode_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_fastdvfs_mode_fp);

unsigned int (*mtk_get_gpu_block_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_block_fp);

unsigned long (*mtk_get_gpu_bottom_freq_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_bottom_freq_fp);

unsigned int (*mtk_get_gpu_cur_freq_fp)(enum gpufreq_target target);
EXPORT_SYMBOL_GPL(mtk_get_gpu_cur_freq_fp);

int (*mtk_get_gpu_cur_oppidx_fp)(enum gpufreq_target target);
EXPORT_SYMBOL_GPL(mtk_get_gpu_cur_oppidx_fp);

unsigned int (*mtk_get_gpu_idle_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_idle_fp);

int (*mtk_get_gpu_limit_index_fp)(enum gpufreq_target target, enum gpuppm_limit_type type);
EXPORT_SYMBOL_GPL(mtk_get_gpu_limit_index_fp);

unsigned int (*mtk_get_gpu_limiter_fp)(enum gpufreq_target target, enum gpuppm_limit_type type);
EXPORT_SYMBOL_GPL(mtk_get_gpu_limiter_fp);

unsigned int (*mtk_get_gpu_loading_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_loading_fp);

size_t (*mtk_get_gpu_memory_pool_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_memory_pool_fp);

unsigned int (*mtk_get_gpu_memory_usage_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_memory_usage_fp);

int (*mtk_get_gpu_pmu_deinit_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_deinit_fp);

int (*mtk_get_gpu_pmu_init_fp)(struct GPU_PMU *pmus, int pmu_size, int *ret_size);
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_init_fp);

int (*mtk_get_gpu_pmu_swapnreset_fp)(struct GPU_PMU *pmus, int pmu_size);
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_swapnreset_fp);

int (*mtk_get_gpu_pmu_swapnreset_stop_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_swapnreset_stop_fp);

int (*mtk_get_loading_base_dvfs_step_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_loading_base_dvfs_step_fp);

int (*mtk_get_timer_base_dvfs_margin_fp)(void);
EXPORT_SYMBOL_GPL(mtk_get_timer_base_dvfs_margin_fp);

void (*mtk_gpu_fence_debug_dump_fp)(int fd, int pid, int type, int timeouts);
EXPORT_SYMBOL_GPL(mtk_gpu_fence_debug_dump_fp);

void (*mtk_loading_base_dvfs_step_fp)(int i32MarginValue);
EXPORT_SYMBOL_GPL(mtk_loading_base_dvfs_step_fp);

void (*mtk_ltr_gpu_pmu_start_fp)(unsigned int interval_ns);
EXPORT_SYMBOL_GPL(mtk_ltr_gpu_pmu_start_fp);

void (*mtk_ltr_gpu_pmu_stop_fp)(void);
EXPORT_SYMBOL_GPL(mtk_ltr_gpu_pmu_stop_fp);

void (*mtk_notify_gpu_freq_change_fp)(u32 clk_idx, u32 gpufreq);
EXPORT_SYMBOL_GPL(mtk_notify_gpu_freq_change_fp);

void (*mtk_set_bottom_gpu_freq_fp)(unsigned int idx);
EXPORT_SYMBOL_GPL(mtk_set_bottom_gpu_freq_fp);

void (*mtk_set_fastdvfs_mode_fp)(unsigned int u32Mode);
EXPORT_SYMBOL_GPL(mtk_set_fastdvfs_mode_fp);

void (*mtk_set_gpu_idle_fp)(unsigned int val);
EXPORT_SYMBOL_GPL(mtk_set_gpu_idle_fp);

void (*mtk_swpm_gpu_pm_start_fp)(void);
EXPORT_SYMBOL_GPL(mtk_swpm_gpu_pm_start_fp);

void (*mtk_timer_base_dvfs_margin_fp)(int i32MarginValue);
EXPORT_SYMBOL_GPL(mtk_timer_base_dvfs_margin_fp);

/* Wrapper functions */
bool mtk_get_gpu_memory_usage(unsigned int *pMemUsage)
{
	if (!mtk_get_gpu_memory_usage_fp || !pMemUsage)
		return false;
	*pMemUsage = mtk_get_gpu_memory_usage_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_memory_usage);

bool mtk_get_gpu_memory_pool(size_t *pMemPool)
{
	if (!mtk_get_gpu_memory_pool_fp || !pMemPool)
		return false;
	*pMemPool = mtk_get_gpu_memory_pool_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_memory_pool);

bool mtk_get_gpu_loading(unsigned int *pLoading)
{
	if (!mtk_get_gpu_loading_fp || !pLoading)
		return false;
	*pLoading = mtk_get_gpu_loading_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_loading);

bool mtk_get_gpu_block(unsigned int *pBlock)
{
	if (!mtk_get_gpu_block_fp || !pBlock)
		return false;
	*pBlock = mtk_get_gpu_block_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_block);

bool mtk_get_gpu_idle(unsigned int *pIlde)
{
	if (!mtk_get_gpu_idle_fp || !pIlde)
		return false;
	*pIlde = mtk_get_gpu_idle_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_idle);

bool mtk_set_bottom_gpu_freq(unsigned int ui32FreqLevel)
{
	if (!mtk_set_bottom_gpu_freq_fp)
		return false;
	mtk_set_bottom_gpu_freq_fp(ui32FreqLevel);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_set_bottom_gpu_freq);

bool mtk_get_bottom_gpu_freq(unsigned int *pui32FreqLevel)
{
	if (!mtk_get_bottom_gpu_freq_fp || !pui32FreqLevel)
		return false;
	*pui32FreqLevel = mtk_get_bottom_gpu_freq_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_bottom_gpu_freq);

bool mtk_custom_get_gpu_freq_level_count(unsigned int *pui32FreqLevelCount)
{
	if (!mtk_custom_get_gpu_freq_level_count_fp || !pui32FreqLevelCount)
		return false;
	*pui32FreqLevelCount = mtk_custom_get_gpu_freq_level_count_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_custom_get_gpu_freq_level_count);

bool mtk_custom_boost_gpu_freq(unsigned int ui32FreqLevel)
{
	if (!mtk_custom_boost_gpu_freq_fp)
		return false;
	mtk_custom_boost_gpu_freq_fp(ui32FreqLevel);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_custom_boost_gpu_freq);

bool mtk_custom_upbound_gpu_freq(unsigned int ui32FreqLevel)
{
	if (!mtk_custom_upbound_gpu_freq_fp)
		return false;
	mtk_custom_upbound_gpu_freq_fp(ui32FreqLevel);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_custom_upbound_gpu_freq);

bool mtk_dump_gpu_memory_usage(void)
{
	if (!mtk_dump_gpu_memory_usage_fp)
		return false;
	mtk_dump_gpu_memory_usage_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_dump_gpu_memory_usage);

bool mtk_get_gpu_bottom_freq(unsigned long *pulFreq)
{
	if (!mtk_get_gpu_bottom_freq_fp || !pulFreq)
		return false;
	*pulFreq = mtk_get_gpu_bottom_freq_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_bottom_freq);

bool mtk_get_gpu_floor_index(int *piIndex)
{
	if (!mtk_get_gpu_limit_index_fp || !piIndex)
		return false;
	*piIndex = mtk_get_gpu_limit_index_fp(TARGET_DEFAULT, GPUPPM_FLOOR);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_floor_index);

bool mtk_get_gpu_ceiling_index(int *piIndex)
{
	if (!mtk_get_gpu_limit_index_fp || !piIndex)
		return false;
	*piIndex = mtk_get_gpu_limit_index_fp(TARGET_DEFAULT, GPUPPM_CEILING);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_ceiling_index);

bool mtk_get_gpu_floor_limiter(unsigned int *puiLimiter)
{
	if (!mtk_get_gpu_limiter_fp || !puiLimiter)
		return false;
	*puiLimiter = mtk_get_gpu_limiter_fp(TARGET_DEFAULT, GPUPPM_FLOOR);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_floor_limiter);

bool mtk_get_gpu_ceiling_limiter(unsigned int *puiLimiter)
{
	if (!mtk_get_gpu_limiter_fp || !puiLimiter)
		return false;
	*puiLimiter = mtk_get_gpu_limiter_fp(TARGET_DEFAULT, GPUPPM_CEILING);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_ceiling_limiter);

bool mtk_get_gpu_cur_freq(unsigned int *puiFreq)
{
	if (!mtk_get_gpu_cur_freq_fp || !puiFreq)
		return false;
	*puiFreq = mtk_get_gpu_cur_freq_fp(TARGET_DEFAULT);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_cur_freq);

bool mtk_get_gpu_cur_oppidx(int *piIndex)
{
	if (!mtk_get_gpu_cur_oppidx_fp || !piIndex)
		return false;
	*piIndex = mtk_get_gpu_cur_oppidx_fp(TARGET_DEFAULT);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_cur_oppidx);

bool mtk_dvfs_margin_value(int i32MarginValue)
{
	if (!mtk_dvfs_margin_value_fp)
		return false;
	mtk_dvfs_margin_value_fp(i32MarginValue);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_dvfs_margin_value);

bool mtk_get_dvfs_margin_value(int *pi32MarginValue)
{
	if (!mtk_get_dvfs_margin_value_fp || !pi32MarginValue)
		return false;
	*pi32MarginValue = mtk_get_dvfs_margin_value_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_dvfs_margin_value);

bool mtk_loading_base_dvfs_step(int i32StepValue)
{
	if (!mtk_loading_base_dvfs_step_fp)
		return false;
	mtk_loading_base_dvfs_step_fp(i32StepValue);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_loading_base_dvfs_step);

bool mtk_get_loading_base_dvfs_step(int *pi32StepValue)
{
	if (!mtk_get_loading_base_dvfs_step_fp || !pi32StepValue)
		return false;
	*pi32StepValue = mtk_get_loading_base_dvfs_step_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_loading_base_dvfs_step);

bool mtk_timer_base_dvfs_margin(int i32MarginValue)
{
	if (!mtk_timer_base_dvfs_margin_fp)
		return false;
	mtk_timer_base_dvfs_margin_fp(i32MarginValue);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_timer_base_dvfs_margin);

bool mtk_get_timer_base_dvfs_margin(int *pi32MaginValue)
{
	if (!mtk_get_timer_base_dvfs_margin_fp || !pi32MaginValue)
		return false;
	*pi32MaginValue = mtk_get_timer_base_dvfs_margin_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_timer_base_dvfs_margin);

bool mtk_dvfs_loading_mode(int i32LoadingMode)
{
	if (!mtk_dvfs_loading_mode_fp)
		return false;
	mtk_dvfs_loading_mode_fp(i32LoadingMode);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_dvfs_loading_mode);

bool mtk_get_dvfs_loading_mode(unsigned int *pui32LoadingMode)
{
	if (!mtk_get_dvfs_loading_mode_fp || !pui32LoadingMode)
		return false;
	*pui32LoadingMode = (unsigned int)mtk_get_dvfs_loading_mode_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_dvfs_loading_mode);

bool mtk_dvfs_workload_mode(int i32WorkloadMode)
{
	if (!mtk_dvfs_workload_mode_fp)
		return false;
	mtk_dvfs_workload_mode_fp(i32WorkloadMode);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_dvfs_workload_mode);

bool mtk_get_dvfs_workload_mode(unsigned int *pui32WorkloadMode)
{
	if (!mtk_get_dvfs_workload_mode_fp || !pui32WorkloadMode)
		return false;
	*pui32WorkloadMode = (unsigned int)mtk_get_dvfs_workload_mode_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_dvfs_workload_mode);

bool mtk_set_fastdvfs_mode(unsigned int u32Mode)
{
	if (!mtk_set_fastdvfs_mode_fp)
		return false;
	mtk_set_fastdvfs_mode_fp(u32Mode);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_set_fastdvfs_mode);

bool mtk_get_fastdvfs_mode(unsigned int *pui32Mode)
{
	if (!mtk_get_fastdvfs_mode_fp || !pui32Mode)
		return false;
	*pui32Mode = mtk_get_fastdvfs_mode_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_get_fastdvfs_mode);

bool mtk_set_gpu_idle(unsigned int val)
{
	if (!mtk_set_gpu_idle_fp)
		return false;
	mtk_set_gpu_idle_fp(val);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_set_gpu_idle);

bool mtk_adaptive_power_notify(void)
{
	if (!mtk_adaptive_power_notify_fp)
		return false;
	mtk_adaptive_power_notify_fp();
	return true;
}
EXPORT_SYMBOL_GPL(mtk_adaptive_power_notify);

bool mtk_get_gpu_pmu_init(struct GPU_PMU *pmus, int pmu_size, int *ret_size)
{
	if (!mtk_get_gpu_pmu_init_fp)
		return false;
	return mtk_get_gpu_pmu_init_fp(pmus, pmu_size, ret_size) == 0;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_init);

bool mtk_get_gpu_pmu_swapnreset(struct GPU_PMU *pmus, int pmu_size)
{
	if (!mtk_get_gpu_pmu_swapnreset_fp)
		return false;
	return mtk_get_gpu_pmu_swapnreset_fp(pmus, pmu_size) == 0;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_swapnreset);

bool mtk_get_gpu_pmu_deinit(void)
{
	if (!mtk_get_gpu_pmu_deinit_fp)
		return false;
	return mtk_get_gpu_pmu_deinit_fp() == 0;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_deinit);

bool mtk_get_gpu_pmu_swapnreset_stop(void)
{
	if (!mtk_get_gpu_pmu_swapnreset_stop_fp)
		return false;
	return mtk_get_gpu_pmu_swapnreset_stop_fp() == 0;
}
EXPORT_SYMBOL_GPL(mtk_get_gpu_pmu_swapnreset_stop);

bool mtk_register_gpu_power_change(const char *name, void (*callback)(int power_on))
{
	struct gpu_power_change_entry *ent;

	if (!name || !callback)
		return false;

	ent = kzalloc(sizeof(*ent), GFP_KERNEL);
	if (!ent)
		return false;

	strscpy(ent->name, name, sizeof(ent->name));
	ent->callback = callback;

	mutex_lock(&g_power_cb_lock);
	list_add_tail(&ent->list, &g_power_cb_list);
	mutex_unlock(&g_power_cb_lock);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_register_gpu_power_change);

bool mtk_unregister_gpu_power_change(const char *name)
{
	struct gpu_power_change_entry *ent, *tmp;
	bool found = false;

	if (!name)
		return false;

	mutex_lock(&g_power_cb_lock);
	list_for_each_entry_safe(ent, tmp, &g_power_cb_list, list) {
		if (!strcmp(ent->name, name)) {
			list_del(&ent->list);
			kfree(ent);
			found = true;
		}
	}
	mutex_unlock(&g_power_cb_lock);
	return found;
}
EXPORT_SYMBOL_GPL(mtk_unregister_gpu_power_change);

void mtk_notify_gpu_power_change(int power_on)
{
	struct gpu_power_change_entry *ent;

	mutex_lock(&g_power_cb_lock);
	list_for_each_entry(ent, &g_power_cb_list, list) {
		if (ent->callback)
			ent->callback(power_on);
	}
	mutex_unlock(&g_power_cb_lock);
}
EXPORT_SYMBOL_GPL(mtk_notify_gpu_power_change);

bool mtk_notify_gpu_freq_change(u32 clk_idx, u32 gpufreq)
{
	if (!mtk_notify_gpu_freq_change_fp)
		return false;
	mtk_notify_gpu_freq_change_fp(clk_idx, gpufreq);
	return true;
}
EXPORT_SYMBOL_GPL(mtk_notify_gpu_freq_change);

void mtk_gpu_fence_debug_dump(int fd, int pid, int type, int timeouts)
{
	if (mtk_gpu_fence_debug_dump_fp)
		mtk_gpu_fence_debug_dump_fp(fd, pid, type, timeouts);
}
EXPORT_SYMBOL_GPL(mtk_gpu_fence_debug_dump);

void mtk_ltr_gpu_pmu_start(unsigned int interval_ns)
{
	if (mtk_ltr_gpu_pmu_start_fp)
		mtk_ltr_gpu_pmu_start_fp(interval_ns);
}
EXPORT_SYMBOL_GPL(mtk_ltr_gpu_pmu_start);

void mtk_ltr_gpu_pmu_stop(void)
{
	if (mtk_ltr_gpu_pmu_stop_fp)
		mtk_ltr_gpu_pmu_stop_fp();
}
EXPORT_SYMBOL_GPL(mtk_ltr_gpu_pmu_stop);

void mtk_swpm_gpu_pm_start(void)
{
	if (mtk_swpm_gpu_pm_start_fp)
		mtk_swpm_gpu_pm_start_fp();
}
EXPORT_SYMBOL_GPL(mtk_swpm_gpu_pm_start);

static int __init mtk_gpu_hal_init(void)
{
	pr_info("mtk_gpu_hal: clean-room dispatcher initialized (83 exports)\n");
	return 0;
}

static void __exit mtk_gpu_hal_exit(void)
{
	struct gpu_power_change_entry *ent, *tmp;

	mutex_lock(&g_power_cb_lock);
	list_for_each_entry_safe(ent, tmp, &g_power_cb_list, list) {
		list_del(&ent->list);
		kfree(ent);
	}
	mutex_unlock(&g_power_cb_lock);
}

module_init(mtk_gpu_hal_init);
module_exit(mtk_gpu_hal_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 clean-room mtk_gpu_hal dispatcher");
