// SPDX-License-Identifier: GPL-2.0
/*
 * Clean-room MT6897 extend_reclaim interface.
 * Safe no-op/telemetry stub so stock kswapd/MGLRU + tuned KSM handle reclaim cleanly.
 */

#include <linux/kernel.h>
#include <linux/module.h>

static int __init extend_reclaim_init(void)
{
	pr_info("extend_reclaim: clean-room init\n");
	return 0;
}

static void __exit extend_reclaim_exit(void)
{
}

module_init(extend_reclaim_init);
module_exit(extend_reclaim_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Aphelion");
MODULE_DESCRIPTION("MT6897 clean-room extend_reclaim");
