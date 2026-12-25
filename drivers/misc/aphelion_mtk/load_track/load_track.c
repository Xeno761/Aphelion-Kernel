// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 load_track module.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>

typedef void (*load_track_cb_t)(unsigned int loading);

#define MAX_LT_CB 8
static DEFINE_MUTEX(g_lt_lock);
static load_track_cb_t g_lt_cbs[MAX_LT_CB];

int reg_loading_tracking_sp(load_track_cb_t cb)
{
	int i, ret = -EBUSY;

	if (!cb)
		return -EINVAL;
	mutex_lock(&g_lt_lock);
	for (i = 0; i < MAX_LT_CB; i++) {
		if (!g_lt_cbs[i]) {
			g_lt_cbs[i] = cb;
			ret = 0;
			break;
		}
	}
	mutex_unlock(&g_lt_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(reg_loading_tracking_sp);

int unreg_loading_tracking_sp(load_track_cb_t cb)
{
	int i;

	if (!cb)
		return -EINVAL;
	mutex_lock(&g_lt_lock);
	for (i = 0; i < MAX_LT_CB; i++) {
		if (g_lt_cbs[i] == cb)
			g_lt_cbs[i] = NULL;
	}
	mutex_unlock(&g_lt_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(unreg_loading_tracking_sp);

static int __init load_track_init(void)
{
	pr_info("load_track: clean-room init\n");
	return 0;
}

static void __exit load_track_exit(void)
{
}

module_init(load_track_init);
module_exit(load_track_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 clean-room load_track");
