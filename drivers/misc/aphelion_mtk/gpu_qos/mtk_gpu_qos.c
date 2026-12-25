// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 GPU QoS bandwidth-monitor driver (mtk_gpu_qos.ko).
 *
 * Reconstructed from interface/behavior analysis of Lenovo TB373FU stock
 * mtk_gpu_qos.ko (MT6897 / 6.1.138) and drivers/gpu/mediatek/gpu_bm/gpu_bm.h.
 *
 * Hardening/efficiency fixes vs. stock:
 *  - Cache gpufreq_get_opp_num(TARGET_DEFAULT) once per MTKGPUQoS_mode() call
 *    and guard opp_num <= 0.
 *  - NULL-check gpu_info_buf in MTKGPUQoS_mode(), bw_v1_gpu_power_change_notify(),
 *    and _mgq_proc_write().
 *  - Release DT node via of_node_put() in MTKGPUQoS_setup().
 *  - Return -EINVAL on failed kstrtoint() instead of falling through and
 *    overwriting g_force_mode / gpu_info_buf->freq.
 *  - Unregister power-change callback, cancel delayed work, and remove
 *    /proc/mgq on module exit.
 */

#define pr_fmt(fmt) "gpu_qos: " fmt

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/io.h>

#include <gpu_bm.h>
#include <mtk_gpu_utility.h>
#include <gpufreq_v2.h>
#include <mtk_qos_ipi.h>

#define GPU_QOS_LOW_LOADING_THRES	39
#define GPU_QOS_DEFAULT_FREQ_MIN	0
#define GPU_QOS_DEFAULT_FREQ_MAX	300
#define GPU_QOS_NOPRED_FREQ_MIN		2000
#define GPU_QOS_NOPRED_FREQ_MAX		2300

static DEFINE_MUTEX(mgq_lock);
static struct v1_data *gpu_info_buf;
static struct setupfw_t g_setupfw;
static struct proc_dir_entry *mgq_dir;

static bool g_force_mode;
static bool g_inited;
static unsigned int g_mode = GPU_BW_DEFAULT_MODE;
static unsigned int g_value;
static unsigned int g_saved_ctx;

static void setupfw_work_handler(struct work_struct *work);
static DECLARE_DELAYED_WORK(g_setupfw_work, setupfw_work_handler);

static void setupfw_work_handler(struct work_struct *work)
{
	int ret;

	ret = qos_ipi_to_sspm_scmi_command(QOS_IPI_SETUP_GPU_INFO,
					   (unsigned int)g_setupfw.phyaddr,
					   (unsigned int)(g_setupfw.phyaddr >> 32),
					   (unsigned int)g_setupfw.size,
					   0);
	if (ret)
		pr_info("%s: sspm_ipi_to_scmi fail (%d)\n", __func__, ret);
	else
		pr_info("%s: sspm_ipi_to_scmi success! (%d)\n", __func__, ret);

	WRITE_ONCE(g_inited, true);
}

void MTKGPUQoS_mode(int seg_flag)
{
	unsigned int gpu_loading = 0;
	int cur_opp, opp_num, opp_q1, opp_two_thirds;
	unsigned int mode, val, freq;

	if (!gpu_info_buf)
		return;

	mtk_get_gpu_loading(&gpu_loading);
	cur_opp = gpufreq_get_cur_oppidx(TARGET_DEFAULT);
	opp_num = gpufreq_get_opp_num(TARGET_DEFAULT);
	if (opp_num <= 0)
		return;

	opp_q1 = ((opp_num - 1) / 4) + 1;
	mode = READ_ONCE(g_mode);
	val = READ_ONCE(g_value);

	if (READ_ONCE(g_force_mode)) {
		if (cur_opp > opp_q1)
			freq = (mode == GPU_BW_NO_PRED_MODE) ?
				GPU_QOS_NOPRED_FREQ_MIN : GPU_QOS_DEFAULT_FREQ_MIN;
		else
			freq = (mode == GPU_BW_NO_PRED_MODE) ?
				GPU_QOS_NOPRED_FREQ_MAX : GPU_QOS_DEFAULT_FREQ_MAX;
		gpu_info_buf->freq = freq;
		return;
	}

	if (mode == GPU_BW_NO_PRED_MODE) {
		if (val >= GPU_BW_NO_PRED_RATIO_FLOOR &&
		    val <= GPU_BW_NO_PRED_RATIO_CEIL)
			gpu_info_buf->freq = val;
		else
			gpu_info_buf->freq = GPU_BW_NO_PRED_MODE;
		return;
	}

	if (mode != GPU_BW_DEFAULT_MODE)
		return;

	opp_two_thirds = (((opp_num - 1) / 3) * 2) + 1;

	if (cur_opp == (opp_num - 1) && gpu_loading <= GPU_QOS_LOW_LOADING_THRES)
		freq = GPU_BW_NO_PRED_MODE;
	else if (seg_flag && cur_opp >= opp_two_thirds)
		freq = GPU_BW_LP_MODE;
	else if (cur_opp <= GPU_BM_PEAK_INDEX_TOP_LIMIT)
		freq = GPU_BM_PEAK_PERF_MODE_LIMIT;
	else if (cur_opp <= opp_q1)
		freq = GPU_BM_PEAK_PERF_MODE;
	else
		freq = GPU_BW_DEFAULT_MODE;

	if (val >= GPU_BW_RATIO_FLOOR && val <= GPU_BW_RATIO_CEIL)
		freq = val;

	gpu_info_buf->freq = freq;
}
EXPORT_SYMBOL_GPL(MTKGPUQoS_mode);

int MTKGPUQoS_is_inited(void)
{
	return READ_ONCE(g_inited) ? 1 : 0;
}
EXPORT_SYMBOL_GPL(MTKGPUQoS_is_inited);

uint32_t MTKGPUQoS_getBW(uint32_t bw);
uint32_t MTKGPUQoS_getBW(uint32_t bw)
{
	return 0;
}
EXPORT_SYMBOL_GPL(MTKGPUQoS_getBW);

static void bw_v1_gpu_power_change_notify(int power_on)
{
	if (!gpu_info_buf)
		return;

	if (power_on) {
		gpu_info_buf->ctx = g_saved_ctx;
		MTKGPUQoS_mode(0);
	} else {
		g_saved_ctx = gpu_info_buf->ctx;
		gpu_info_buf->ctx = 0;
	}
}

static int _mgq_proc_show(struct seq_file *m, void *v)
{
	unsigned int ver;

	if (!gpu_info_buf) {
		seq_puts(m, "gpu_info_buf == null\n");
		return 0;
	}

	ver = readl(&gpu_info_buf->version);
	seq_printf(m, "version: %d\n", ver);
	if (ver == 1) {
		seq_printf(m, "ctx: \t%d\n", gpu_info_buf->ctx);
		seq_printf(m, "frame: \t%d\n", gpu_info_buf->frame);
		seq_printf(m, "job: \t%d\n", gpu_info_buf->job);
		seq_printf(m, "freq: \t%d\n", gpu_info_buf->freq);
		seq_printf(m, "mode: \t%d\n", READ_ONCE(g_mode));
		seq_printf(m, "value: \t%d\n", READ_ONCE(g_value));
	} else {
		seq_printf(m, "unknown version: 0x%x\n", ver);
	}
	return 0;
}

static int _mgq_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, _mgq_proc_show, NULL);
}

static ssize_t _mgq_proc_write(struct file *file, const char __user *buffer,
			       size_t count, loff_t *pos)
{
	char buf[32];
	size_t len = min_t(size_t, count, sizeof(buf) - 1);
	int input = -1;
	int ret;

	memset(buf, 0, sizeof(buf));
	if (copy_from_user(buf, buffer, len))
		return -EFAULT;
	buf[len] = '\0';

	ret = kstrtoint(buf, 10, &input);
	if (ret)
		return ret;

	mutex_lock(&mgq_lock);
	pr_info("%s: mode: %d\n", __func__, input);

	if (input == 0) {
		WRITE_ONCE(g_mode, GPU_BW_DEFAULT_MODE);
		WRITE_ONCE(g_value, 0);
		WRITE_ONCE(g_force_mode, false);
	} else if (input == 1) {
		WRITE_ONCE(g_force_mode, true);
		WRITE_ONCE(g_value, 0);
	} else if (input >= GPU_BW_RATIO_FLOOR && input <= GPU_BW_RATIO_CEIL) {
		WRITE_ONCE(g_mode, GPU_BW_DEFAULT_MODE);
		WRITE_ONCE(g_value, input);
		WRITE_ONCE(g_force_mode, false);
	} else if (input == GPU_BW_NO_PRED_MODE) {
		WRITE_ONCE(g_mode, GPU_BW_NO_PRED_MODE);
		WRITE_ONCE(g_force_mode, false);
	} else if (input >= GPU_BW_NO_PRED_RATIO_FLOOR &&
		   input <= GPU_BW_NO_PRED_RATIO_CEIL) {
		WRITE_ONCE(g_mode, GPU_BW_NO_PRED_MODE);
		WRITE_ONCE(g_value, input);
		WRITE_ONCE(g_force_mode, false);
	} else {
		pr_info("%s: wrong input: %d\n", __func__, input);
		mutex_unlock(&mgq_lock);
		return -EINVAL;
	}

	if (gpu_info_buf) {
		unsigned int val = READ_ONCE(g_value);

		gpu_info_buf->freq = val ? val : READ_ONCE(g_mode);
	}

	mutex_unlock(&mgq_lock);
	return count;
}

static const struct proc_ops mgq_proc_fops = {
	.proc_open	= _mgq_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_write	= _mgq_proc_write,
	.proc_release	= single_release,
};

void MTKGPUQoS_setup(struct v1_data *v1, phys_addr_t phyaddr, size_t size)
{
	struct device_node *node;
	u32 mode = GPU_BW_DEFAULT_MODE;
	u32 val = 0;

	gpu_info_buf = v1;

	node = of_find_compatible_node(NULL, NULL, "mediatek,gpu_qos");
	if (node) {
		if (of_find_property(node, "qos-mode", NULL)) {
			if (!of_property_read_u32(node, "qos-mode", &mode))
				WRITE_ONCE(g_mode, mode);
			if (!of_property_read_u32(node, "qos-value", &val))
				WRITE_ONCE(g_value, val);

			pr_info("%s: g_mode: %u, g_value: %u\n",
				__func__, g_mode, g_value);

			if (gpu_info_buf) {
				if (g_value >= GPU_BW_RATIO_FLOOR &&
				    g_value <= GPU_BW_RATIO_CEIL) {
					if (g_mode == GPU_BW_NO_PRED_MODE)
						gpu_info_buf->freq = GPU_QOS_NOPRED_FREQ_MIN + g_value;
					else if (g_mode == GPU_BW_DEFAULT_MODE)
						gpu_info_buf->freq = g_value;
				} else {
					if (g_mode == GPU_BW_NO_PRED_MODE)
						gpu_info_buf->freq = GPU_BW_NO_PRED_MODE;
					else if (g_mode == GPU_BW_DEFAULT_MODE)
						gpu_info_buf->freq = GPU_BW_DEFAULT_MODE;
				}
			}
		}
		of_node_put(node);
	} else {
		pr_info("%s: Failed to find gpu_qos node\n", __func__);
	}

	mgq_dir = proc_mkdir("mgq", NULL);
	if (mgq_dir && !proc_create("job_status", 0664, mgq_dir, &mgq_proc_fops))
		pr_warn("%s: failed to create /proc/mgq/job_status\n", __func__);

	g_setupfw.phyaddr = phyaddr;
	g_setupfw.size = size;
	queue_delayed_work_on(WORK_CPU_UNBOUND, system_wq, &g_setupfw_work, 1);

	mtk_register_gpu_power_change("qpu_qos", bw_v1_gpu_power_change_notify);
}
EXPORT_SYMBOL_GPL(MTKGPUQoS_setup);

static int __init mtk_gpu_qos_init(void)
{
	return 0;
}

static void __exit mtk_gpu_qos_exit(void)
{
	mtk_unregister_gpu_power_change("qpu_qos");
	cancel_delayed_work_sync(&g_setupfw_work);
	if (mgq_dir) {
		remove_proc_entry("job_status", mgq_dir);
		remove_proc_entry("mgq", NULL);
		mgq_dir = NULL;
	}
}

module_init(mtk_gpu_qos_init);
module_exit(mtk_gpu_qos_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek MT6897 GPU QoS driver");
