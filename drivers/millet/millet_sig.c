// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet signal monitor submodule for Rothko (Linux 6.18).
 * Aligned with stock 6.1 millet_sig.ko using android_vh_do_send_sig_info.
 */

#include <linux/atomic.h>
#include <linux/cred.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/string.h>
#include <trace/hooks/signal.h>

#include "millet.h"

static atomic_t last_report_task = ATOMIC_INIT(0);
static atomic64_t last_report_jiffies = ATOMIC64_INIT(0);

static void millet_sig(void *unused, int sig, struct task_struct *killer,
		       struct task_struct *dst)
{
	struct millet_data data;

	if (!dst)
		return;

	if (sig != SIGKILL && sig != SIGTERM &&
	    sig != SIGABRT && sig != SIGQUIT)
		return;

	if (!millet_frozen_task_group(dst))
		return;

	memset(&data, 0, sizeof(data));
	data.mod.k_priv.sig.caller_task = current;
	data.mod.k_priv.sig.killed_task = dst;
	millet_sendmsg(SIG_TYPE, dst, &data);
}

static int signals_sendmsg(struct task_struct *tsk, struct millet_data *data,
			   struct millet_sock *sk)
{
	atomic_t *last_pid;
	unsigned long now, prev_jiffies;
	int prev_pid;
	int tgid;
	uid_t uid;

	if (!tsk || !data || !sk) {
		pr_err("millet_millet-sig: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	tgid = task_tgid_nr(tsk);
	data->mod.k_priv.sig.killed_pid = tgid;

	rcu_read_lock();
	uid = from_kuid(&init_user_ns, task_uid(tsk));
	rcu_read_unlock();

	data->uid = (int)uid;
	data->msg_type = MSG_TO_USER;
	data->owner = SIG_TYPE;

	if (!millet_frozen_task_group(tsk))
		return MILLET_SKIP;

	last_pid = (atomic_t *)sk->mod[SIG_TYPE].priv;
	if (last_pid) {
		now = jiffies;
		prev_jiffies = (unsigned long)atomic64_read(&last_report_jiffies);
		prev_pid = atomic_xchg(last_pid, tgid);
		if (prev_pid == tgid &&
		    time_before(now, prev_jiffies + msecs_to_jiffies(100)))
			return MILLET_SKIP;
		atomic64_set(&last_report_jiffies, (s64)now);
	}

	return millet_sendto_user(tsk, data, sk);
}

static void signas_init_millet(struct millet_sock *sk)
{
	if (!sk)
		return;

	sk->mod[SIG_TYPE].monitor = SIG_TYPE;
	sk->mod[SIG_TYPE].priv = &last_report_task;
	sk->mod[SIG_TYPE].active = 1;
}

static int __init millet_sig_init(void)
{
	int ret;

	pr_info("millet_millet-sig: enter sig_mod_init func!\n");
	register_millet_hook(SIG_TYPE, NULL, signals_sendmsg,
			     signas_init_millet);
	init_millet_subsystem(SIG_TYPE);

	ret = register_trace_android_vh_do_send_sig_info(millet_sig, NULL);
	if (ret) {
		pr_err("millet_millet-sig: register_trace_android_vh_do_send_sig_info failed: %d\n",
		       ret);
		unregister_millet_hook(SIG_TYPE);
		return ret;
	}

	return 0;
}

late_initcall(millet_sig_init);
