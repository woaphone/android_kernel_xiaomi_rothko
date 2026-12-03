/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: ReKernel-X core integration for rothko 6.18 by woaphone.
 */
/*
 * Copyright (c) 2026 myflavor <admin@myflv.cn>. All rights reserved.
 * Based on Re-Kernel project by nep_timeline@outlook.com.
 * File: rkx.c — Module entry (init/exit) & hooks wiring.
 */

#include "rkx_log.h"
#include "rkx.h"
#include <linux/printk.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/tracepoint.h>
#include <linux/rothko_hwid.h>

bool rkx_binder_queue_ready;

static int __init rkx_init(void)
{
	rkx_log_info("starting...\n");
	rkx_log_debug("Debug mode is enabled!\n");
	rkx_log_info("Version %s |  by myflavor, Sakion Team\n", RKX_VERSION);

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko rkx: woaphone is sb / tiangou / fvv, yet she treats me very well\n");
		}
	}
	rkx_init_net_uid();
	rkx_init_free_async();

	if (rkx_register_genl() != RKX_SUCCESS)
	{
		rkx_log_err("%s: Failed to register genl family!\n", __func__);
		goto err;
	}

	rkx_log_info("start hooking!\n");

	if (rkx_register_binder() != RKX_SUCCESS)
	{
		rkx_log_err("%s: Failed to hook binder!\n", __func__);
		goto err;
	}

	if (rkx_register_signal() != RKX_SUCCESS)
	{
		rkx_log_err("%s: Failed to hook signal!\n", __func__);
		goto err;
	}

	if (rkx_register_netfilter() != RKX_SUCCESS)
	{
		rkx_log_err("%s: Failed to hook netfilter!\n", __func__);
		goto err;
	}

	smp_store_release(&rkx_binder_queue_ready, true);

	rkx_log_info("hooked!\n");
	return RKX_SUCCESS;

err:
	rkx_unregister_netfilter();
	rkx_unregister_signal();
	rkx_unregister_binder();
	tracepoint_synchronize_unregister();
	rkx_unregister_genl();
	rkx_destroy_free_async();
	rkx_destroy_net_uid();
	return RKX_ERROR;
}

static void __exit rkx_exit(void)
{
	rkx_log_info("closing...\n");
	smp_store_release(&rkx_binder_queue_ready, false);
	rkx_unregister_netfilter();
	rkx_unregister_signal();
	rkx_unregister_binder();
	tracepoint_synchronize_unregister();
	rkx_unregister_genl();
	rkx_destroy_free_async();
	rkx_destroy_net_uid();
}

module_init(rkx_init);
module_exit(rkx_exit);

MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
