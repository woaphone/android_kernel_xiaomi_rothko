// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet handshake submodule for Rothko (Linux 6.18).
 * Aligned with stock 6.1 millet_hs.ko.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/string.h>

#include "millet.h"

static void hs_recv_hook(void *data, unsigned int len)
{
	struct millet_data msg;

	memset(&msg, 0, sizeof(msg));
	millet_sendmsg(HANDSHK_TYPE, current, &msg);
}

static int hs_sendmsg(struct task_struct *tsk, struct millet_data *data,
		      struct millet_sock *sk)
{
	if (!data || !sk) {
		pr_err("millet-millet_hs: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = HANDSHK_TYPE;
	return millet_sendto_user(tsk, data, sk);
}

static void hs_init_millet(struct millet_sock *sk)
{
	if (!sk)
		return;

	sk->mod[HANDSHK_TYPE].monitor = SIG_TYPE;
	sk->mod[HANDSHK_TYPE].active = 1;
}

static int __init millet_hs_init(void)
{
	pr_info("millet-millet_hs: enter millet_hs_init func!\n");
	register_millet_hook(HANDSHK_TYPE, hs_recv_hook, hs_sendmsg,
			     hs_init_millet);
	init_millet_subsystem(HANDSHK_TYPE);
	return 0;
}

late_initcall(millet_hs_init);
