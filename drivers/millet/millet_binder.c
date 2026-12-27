// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet binder monitor & binder-stat submodule for Rothko (Linux 6.18).
 * Aligned with stock 6.1 millet_binder.ko using Linux 6.18 binder vendor hooks.
 */

#include <linux/cred.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rbtree.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <trace/hooks/binder.h>

#include "../android/binder_internal.h"
#include "millet.h"

#define MILLET_BINDER_WARN_FACTOR	3

static struct hlist_head *millet_binder_procs;
static struct mutex *millet_binder_procs_lock;

static inline uid_t millet_task_uid(struct task_struct *tsk)
{
	uid_t uid;

	rcu_read_lock();
	uid = from_kuid(&init_user_ns, task_uid(tsk));
	rcu_read_unlock();
	return uid;
}

static int binder_sendmsg(struct task_struct *tsk, struct millet_data *data,
			  struct millet_sock *sk)
{
	struct task_struct *caller;
	struct task_struct *target;

	if (!tsk || !data || !sk) {
		pr_err("millet_millet-binder: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	caller = data->mod.k_priv.binder.trans.caller_task;
	target = data->mod.k_priv.binder.trans.target_task;
	if (!caller || !target) {
		pr_err("millet_millet-binder: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = BINDER_TYPE;
	data->mod.k_priv.binder.trans.caller_pid = task_pid_nr(caller);
	data->mod.k_priv.binder.trans.caller_uid = (int)millet_task_uid(caller);
	data->mod.k_priv.binder.trans.target_pid = task_pid_nr(target);
	data->uid = (int)millet_task_uid(target);

	if (!millet_frozen_task_group(tsk))
		return MILLET_SKIP;

	return millet_sendto_user(tsk, data, sk);
}

static void binder_init_millet(struct millet_sock *sk)
{
	if (!sk)
		return;

	sk->mod[BINDER_TYPE].monitor = BINDER_TYPE;
	sk->mod[BINDER_TYPE].active = 1;
}

static int binder_st_sendmsg(struct task_struct *tsk, struct millet_data *data,
			     struct millet_sock *sk)
{
	if (!tsk || !data || !sk) {
		pr_err("millet_millet-binder: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = BINDER_STAT_TYPE;
	return millet_sendto_user(tsk, data, sk);
}

static void binder_st_init_millet(struct millet_sock *sk)
{
	if (!sk)
		return;

	/* BINDER_STAT_TYPE messages route through the BINDER_TYPE monitor socket */
	sk->mod[BINDER_STAT_TYPE].monitor = BINDER_TYPE;
	sk->mod[BINDER_STAT_TYPE].active = 1;
}

static void mi_query_binder_st_hook(int uid, struct task_struct *tsk,
				    enum BINDER_STAT reason, int pid, int extra)
{
	struct millet_data data;

	memset(&data, 0, sizeof(data));
	data.uid = uid;
	data.mod.k_priv.binder.stat.task = tsk;
	data.mod.k_priv.binder.stat.pid = pid;
	data.mod.k_priv.binder.stat.reason = reason;
	data.mod.k_priv.binder.stat.extra = extra;
	millet_sendmsg(BINDER_STAT_TYPE, tsk, &data);
}

static void query_binder_app_stat(int uid)
{
	struct hlist_head *procs = READ_ONCE(millet_binder_procs);
	struct mutex *lock = READ_ONCE(millet_binder_procs_lock);
	struct binder_proc *proc;
	struct task_struct *busy_tsk = NULL;
	enum BINDER_STAT reason = BINDER_IN_IDLE;
	int busy_pid = 0;
	int busy_extra = 0;

	if (!procs || !lock) {
		mi_query_binder_st_hook(uid, current, BINDER_IN_IDLE, 0, 0);
		return;
	}

	mutex_lock(lock);
	hlist_for_each_entry(proc, procs, proc_node) {
		struct rb_node *n;

		if (!proc->tsk || proc->is_dead)
			continue;

		if (millet_task_uid(proc->tsk) != (uid_t)uid)
			continue;

		spin_lock(&proc->inner_lock);
		if (!list_empty(&proc->todo)) {
			reason = BINDER_PROC_IN_BUSY;
			busy_pid = proc->pid;
		} else {
			for (n = rb_first(&proc->threads); n; n = rb_next(n)) {
				struct binder_thread *th =
					rb_entry(n, struct binder_thread, rb_node);

				if (th->transaction_stack) {
					reason = BINDER_IN_TRANSACTION;
					busy_pid = proc->pid;
					busy_extra = th->pid;
					break;
				}
				if (!list_empty(&th->todo)) {
					reason = BINDER_THREAD_IN_BUSY;
					busy_pid = proc->pid;
					busy_extra = th->pid;
					break;
				}
			}
			if (reason == BINDER_IN_IDLE && proc->outstanding_txns > 0) {
				reason = BINDER_IN_BUSY;
				busy_pid = proc->pid;
			}
		}

		if (reason != BINDER_IN_IDLE) {
			busy_tsk = proc->tsk;
			get_task_struct(busy_tsk);
		}
		spin_unlock(&proc->inner_lock);

		if (reason != BINDER_IN_IDLE)
			break;
	}
	mutex_unlock(lock);

	mi_query_binder_st_hook(uid, busy_tsk ? busy_tsk : current,
				reason, busy_pid, busy_extra);

	if (busy_tsk)
		put_task_struct(busy_tsk);
}

static void binder_recv_hook(void *data, unsigned int len)
{
	const struct millet_userconf *conf = data;

	if (!conf || len < sizeof(*conf))
		return;

	query_binder_app_stat(conf->mod.u_priv.binder_st.uid);
}

static void mi_binder_send_event(struct task_struct *dst,
				 struct task_struct *src,
				 int caller_tid, bool oneway, int code,
				 enum BINDER_TRANS_TYPE kind)
{
	struct millet_data data;

	memset(&data, 0, sizeof(data));
	data.pri[0] = (unsigned long)kind;
	data.mod.k_priv.binder.trans.caller_task = src;
	data.mod.k_priv.binder.trans.target_task = dst;
	data.mod.k_priv.binder.trans.caller_tid = caller_tid;
	data.mod.k_priv.binder.trans.is_oneway = oneway;
	data.mod.k_priv.binder.trans.code = code;

	millet_sendmsg(BINDER_TYPE, dst, &data);
}

static void mi_binder_reply_hook(struct task_struct *dst,
				 struct task_struct *src,
				 int caller_tid, bool oneway, int code)
{
	if (!dst || !src)
		return;

	get_task_struct(dst);
	if (millet_task_uid(dst) <= READ_ONCE(frozen_uid_min)) {
		get_task_struct(src);
		mi_binder_send_event(dst, src, caller_tid, oneway, code,
				     BINDER_REPLY);
		put_task_struct(src);
	}
	put_task_struct(dst);
}

static void mi_binder_trans_hook(struct task_struct *dst,
				 struct task_struct *src,
				 int caller_tid, bool oneway, int code)
{
	if (!dst || !src)
		return;

	get_task_struct(dst);
	if (millet_task_uid(dst) > READ_ONCE(frozen_uid_min) &&
	    task_pid_nr(dst) != task_pid_nr(src)) {
		get_task_struct(src);
		mi_binder_send_event(dst, src, caller_tid, oneway, code,
				     BINDER_TRANS);
		put_task_struct(src);
	}
	put_task_struct(dst);
}

static void mi_binder_wait4_hook(struct task_struct *dst,
				 struct task_struct *src,
				 int caller_tid, bool oneway, int code)
{
	if (!dst || !src)
		return;

	get_task_struct(dst);
	if (millet_task_uid(dst) > READ_ONCE(frozen_uid_min) &&
	    task_pid_nr(dst) != task_pid_nr(src)) {
		get_task_struct(src);
		mi_binder_send_event(dst, src, caller_tid, oneway, code,
				     BINDER_WAIT4);
		put_task_struct(src);
	}
	put_task_struct(dst);
}

static void mi_binder_overflow_hook(struct task_struct *dst,
				    struct task_struct *src,
				    int caller_tid, bool oneway, int code)
{
	if (!dst || !src)
		return;

	get_task_struct(dst);
	get_task_struct(src);
	mi_binder_send_event(dst, src, caller_tid, oneway, code,
			     BINDER_OVERFLOW);
	put_task_struct(src);
	put_task_struct(dst);
}

/* Linux 6.18 binder vendor hook callbacks */

static void millet_binder_preset_vh(void *unused, struct hlist_head *hhead,
				    struct mutex *lock,
				    struct binder_proc *proc)
{
	if (!READ_ONCE(millet_binder_procs)) {
		WRITE_ONCE(millet_binder_procs_lock, lock);
		WRITE_ONCE(millet_binder_procs, hhead);
	}
}

static void millet_binder_alloc_new_buf_locked_vh(void *unused, size_t size,
						  size_t *free_async_space,
						  int is_async,
						  bool *should_fail)
{
	struct binder_alloc *alloc;
	struct binder_proc *proc;
	struct task_struct *dst;
	size_t warn_space;

	if (!is_async || !free_async_space)
		return;

	alloc = container_of(free_async_space, struct binder_alloc,
			     free_async_space);
	warn_space = READ_ONCE(binder_warn_ahead_space);
	if (alloc->free_async_space >=
	    MILLET_BINDER_WARN_FACTOR * (size + sizeof(struct binder_buffer)) &&
	    alloc->free_async_space >= warn_space)
		return;

	proc = container_of(alloc, struct binder_proc, alloc);
	dst = proc->tsk;
	if (!dst || !millet_frozen_task_group(dst))
		return;

	mi_binder_overflow_hook(dst, current, task_pid_nr(current), true, 0);
}

static void millet_binder_reply_vh(void *unused,
				   struct binder_proc *target_proc,
				   struct binder_proc *proc,
				   struct binder_thread *thread,
				   struct binder_transaction_data *tr)
{
	if (!target_proc || !target_proc->tsk || !proc || !proc->tsk || !tr)
		return;

	if (!millet_frozen_task_group(target_proc->tsk))
		return;

	mi_binder_reply_hook(target_proc->tsk, proc->tsk, task_pid_nr(current),
			     !!(tr->flags & TF_ONE_WAY), (int)tr->code);
}

static void millet_binder_trans_vh(void *unused,
				   struct binder_proc *target_proc,
				   struct binder_proc *proc,
				   struct binder_thread *thread,
				   struct binder_transaction_data *tr)
{
	if (!target_proc || !target_proc->tsk || !proc || !proc->tsk || !tr)
		return;

	if (!millet_frozen_task_group(target_proc->tsk))
		return;

	mi_binder_trans_hook(target_proc->tsk, proc->tsk, task_pid_nr(current),
			     !!(tr->flags & TF_ONE_WAY), (int)tr->code);
}

static void millet_binder_wait_for_work_vh(void *unused, bool do_proc_work,
					   struct binder_thread *thread,
					   struct binder_proc *proc)
{
	struct binder_transaction *t;
	struct task_struct *dst = NULL;
	int code = 0;

	/* Called with proc->inner_lock held; never sleep here. */
	if (do_proc_work || !thread || !proc || !proc->tsk)
		return;

	t = thread->transaction_stack;
	if (!t)
		return;

	spin_lock(&t->lock);
	if (t->from == thread && t->to_proc && t->to_proc != proc &&
	    t->to_proc->tsk &&
	    millet_task_uid(t->to_proc->tsk) > READ_ONCE(frozen_uid_min) &&
	    millet_frozen_task_group(t->to_proc->tsk)) {
		dst = t->to_proc->tsk;
		code = (int)t->code;
		get_task_struct(dst);
	}
	spin_unlock(&t->lock);

	if (dst) {
		mi_binder_wait4_hook(dst, proc->tsk, task_pid_nr(current),
				     false, code);
		put_task_struct(dst);
	}
}

static int __init millet_binder_init(void)
{
	int ret;

	pr_info("millet_millet-binder: enter init_millet_binder_drv func!\n");

	register_millet_hook(BINDER_TYPE, NULL, binder_sendmsg,
			     binder_init_millet);
	init_millet_subsystem(BINDER_TYPE);

	register_millet_hook(BINDER_STAT_TYPE, binder_recv_hook,
			     binder_st_sendmsg, binder_st_init_millet);
	init_millet_subsystem(BINDER_STAT_TYPE);

	ret = register_trace_android_vh_binder_preset(millet_binder_preset_vh,
						      NULL);
	if (ret)
		pr_err("millet_millet-binder: register preset vh failed: %d\n", ret);

	ret = register_trace_android_vh_binder_alloc_new_buf_locked(
			millet_binder_alloc_new_buf_locked_vh, NULL);
	if (ret)
		pr_err("millet_millet-binder: register alloc_new_buf vh failed: %d\n", ret);

	ret = register_trace_android_vh_binder_reply(millet_binder_reply_vh,
						     NULL);
	if (ret)
		pr_err("millet_millet-binder: register reply vh failed: %d\n", ret);

	ret = register_trace_android_vh_binder_trans(millet_binder_trans_vh,
						     NULL);
	if (ret)
		pr_err("millet_millet-binder: register trans vh failed: %d\n", ret);

	ret = register_trace_android_vh_binder_wait_for_work(
			millet_binder_wait_for_work_vh, NULL);
	if (ret)
		pr_err("millet_millet-binder: register wait_for_work vh failed: %d\n", ret);

	return 0;
}

late_initcall(millet_binder_init);
