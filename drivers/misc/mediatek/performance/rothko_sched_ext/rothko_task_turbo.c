// SPDX-License-Identifier: GPL-2.0
/*
 * rothko_task_turbo.c - MediaTek task_turbo.ko core functionality for 6.18.
 *
 * Provenance:
 *   - stock rothko 6.1 task_turbo.ko (symbols set_turbo_task,
 *     set_turbo_task_param, unset_turbo_task_param, start_turbo_inherit,
 *     stop_turbo_inherit, binder_stop_turbo_inherit, probe_* vendor hooks)
 *   - reference source kernel_device_modules-6.1/drivers/misc/mediatek/
 *     task_turbo/task_turbo.c
 *
 * In 6.1 MediaTek used private task_struct fields at 0xc48/0xc4c and the
 * vendor hook signatures had extra arguments.  On this 6.18 tree the same
 * state is stored in the sanctioned android_vendor_data1 array (see
 * rothko_sched_ext.h), set_user_nice() exposes a two-argument
 * android_rvh_set_user_nice hook, and binder_restore_priority takes only the
 * transaction pointer.  rwsem waiter reordering + writer owner inheritance,
 * futex/mutex waiter reordering and rtmutex/fork priority rq reweight are
 * wired through the existing 6.18 vendor hooks and kernel/sched helpers.
 *
 * User interfaces:
 *   - /sys/module/task_turbo/parameters/{feats,turbo_pid,unset_turbo_pid}
 *     (same names, modes and values 0 / latency(7) / launch(15) as stock)
 *   - /proc/task_turbo/{stats,feats,turbo_pid,unset_turbo_pid}
 */

#define pr_fmt(fmt) "Task-Turbo: " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/sched/prio.h>
#include <linux/sched/rt.h>
#include <linux/sched/deadline.h>
#include <linux/sched/types.h>
#include <linux/pid.h>
#include <linux/threads.h>
#include <linux/resource.h>
#include <linux/rcupdate.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/errno.h>
#include <linux/moduleparam.h>
#include <linux/cpumask.h>
#include <uapi/linux/prctl.h>
#include <trace/hooks/vendor_hooks.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/binder.h>
#include <trace/hooks/sys.h>
#include <linux/futex.h>
#include <linux/plist.h>
#include <linux/mutex.h>
#include <futex/futex.h>
#include <trace/hooks/rwsem.h>
#include <trace/hooks/futex.h>
#include <trace/hooks/dtask.h>
#include <android/binder_internal.h>
#include <linux/rothko_sched.h>

#include "rothko_sched_ext.h"

#define TURBO_PID_COUNT		8
#define TURBO_ENABLE		1
#define TURBO_DISABLE		0
#define INHERIT_THRESHOLD	4
#define RENDER_THREAD_NAME	"RenderThread"

#define task_turbo_nice(nice)	((nice) == 0xbeef || (nice) == 0xbeee)
#define task_restore_nice(nice)	((nice) == 0xbeee)
#define TURBO_NICE_ON		0xbeef
#define TURBO_NICE_OFF		0xbeee

enum {
	START_INHERIT = -1,
	RWSEM_INHERIT = 0,
	BINDER_INHERIT,
	END_INHERIT,
};

enum {
	SUB_FEAT_LOCK		= 1U << 0,
	SUB_FEAT_BINDER		= 1U << 1,
	SUB_FEAT_SCHED		= 1U << 2,
	SUB_FEAT_FLAVOR_BIGCORE = 1U << 3,
};

#define SUB_FEAT_LATENCY	(SUB_FEAT_LOCK | SUB_FEAT_BINDER | SUB_FEAT_SCHED)
#define SUB_FEAT_LAUNCH		(SUB_FEAT_LATENCY | SUB_FEAT_FLAVOR_BIGCORE)

#define type_offset(type)	((type) * 4)
#define type_number(type)	(1U << type_offset(type))

static DEFINE_SPINLOCK(TURBO_SPIN_LOCK);
static pid_t turbo_pid_list[TURBO_PID_COUNT];
static unsigned int task_turbo_feats;

static atomic64_t stat_turbo_set = ATOMIC64_INIT(0);
static atomic64_t stat_turbo_unset = ATOMIC64_INIT(0);
static atomic64_t stat_inherit_start = ATOMIC64_INIT(0);
static atomic64_t stat_inherit_stop = ATOMIC64_INIT(0);
static atomic64_t stat_binder_inherit = ATOMIC64_INIT(0);
static atomic64_t stat_binder_stop = ATOMIC64_INIT(0);
static atomic64_t stat_nice_ok = ATOMIC64_INIT(0);
static atomic64_t stat_nice_denied = ATOMIC64_INIT(0);
static atomic64_t stat_fork = ATOMIC64_INIT(0);
static atomic64_t stat_select_rq = ATOMIC64_INIT(0);
static atomic64_t stat_render = ATOMIC64_INIT(0);
static atomic64_t stat_hook_fail = ATOMIC64_INIT(0);
static atomic64_t stat_rwsem_inherit = ATOMIC64_INIT(0);
static atomic64_t stat_futex_add = ATOMIC64_INIT(0);
static atomic64_t stat_mutex_add = ATOMIC64_INIT(0);
static atomic64_t stat_rtmutex_reweight = ATOMIC64_INIT(0);

static inline struct rothko_task_turbo_data *tt_data(struct task_struct *p)
{
	return &rothko_task_ext(p)->turbo;
}

static bool tt_is_fair_policy(struct task_struct *p)
{
	return p->policy == SCHED_NORMAL || p->policy == SCHED_BATCH;
}

static bool tt_is_turbo_task(struct task_struct *p)
{
	struct rothko_task_turbo_data *d;

	if (!p)
		return false;
	d = tt_data(p);
	return d->turbo || atomic_read(&d->inherit_types);
}

static void tt_init_task_attr(struct task_struct *p)
{
	struct rothko_task_turbo_data *d = tt_data(p);

	d->turbo = TURBO_DISABLE;
	d->render = 0;
	atomic_set(&d->inherit_types, 0);
	d->inherit_cnt = 0;
	d->nice_backup = task_nice(p);
}

static bool tt_sub_feat_enable(int type)
{
	return (READ_ONCE(task_turbo_feats) & type) != 0;
}

static bool tt_is_inherit_turbo(struct task_struct *task, int type)
{
	unsigned int types;

	if (!task)
		return false;
	types = atomic_read(&tt_data(task)->inherit_types);
	if (types == 0)
		return false;
	return ((types >> type_offset(type)) & 0xf) > 0;
}

static bool tt_test_turbo_cnt(struct task_struct *task)
{
	return tt_data(task)->inherit_cnt < INHERIT_THRESHOLD;
}

static void tt_set_scheduler_tuning(struct task_struct *task)
{
	if (!task || !tt_is_fair_policy(task))
		return;
	if (!tt_sub_feat_enable(SUB_FEAT_SCHED))
		return;
	/* The set_user_nice hook rewrites the sentinel into the allowed nice. */
	set_user_nice(task, TURBO_NICE_ON);
}

static void tt_unset_scheduler_tuning(struct task_struct *task)
{
	if (!task || !tt_is_fair_policy(task))
		return;
	set_user_nice(task, TURBO_NICE_OFF);
}

static bool tt_start_turbo_inherit(struct task_struct *task, int type, int cnt)
{
	struct rothko_task_turbo_data *d;

	if (!task || type <= START_INHERIT || type >= END_INHERIT)
		return false;
	d = tt_data(task);
	atomic_add(type_number(type), &d->inherit_types);
	if (d->inherit_cnt < cnt + 1)
		d->inherit_cnt = cnt + 1;
	tt_set_scheduler_tuning(task);
	atomic64_inc(&stat_inherit_start);
	return true;
}

static bool tt_stop_turbo_inherit(struct task_struct *task, int type)
{
	struct rothko_task_turbo_data *d;

	if (!task || type <= START_INHERIT || type >= END_INHERIT)
		return false;
	d = tt_data(task);
	if (atomic_read(&d->inherit_types) == 0)
		return false;
	atomic_sub(type_number(type), &d->inherit_types);
	if (atomic_read(&d->inherit_types) > 0)
		return false;
	tt_unset_scheduler_tuning(task);
	d->inherit_cnt = 0;
	atomic64_inc(&stat_inherit_stop);
	return true;
}

static bool tt_binder_start_turbo_inherit(struct task_struct *from,
					  struct task_struct *to)
{
	struct rothko_task_turbo_data *fd;

	if (!tt_sub_feat_enable(SUB_FEAT_BINDER))
		return false;
	if (!from || !to)
		return false;
	if (!tt_is_turbo_task(from) || !tt_test_turbo_cnt(from))
		return false;
	if (!tt_is_turbo_task(to)) {
		fd = tt_data(from);
		if (tt_start_turbo_inherit(to, BINDER_INHERIT,
					   fd->inherit_cnt)) {
			atomic64_inc(&stat_binder_inherit);
			return true;
		}
	}
	return false;
}

static void tt_binder_stop_turbo_inherit(struct task_struct *p)
{
	if (!p)
		return;
	if (tt_is_inherit_turbo(p, BINDER_INHERIT)) {
		tt_stop_turbo_inherit(p, BINDER_INHERIT);
		atomic64_inc(&stat_binder_stop);
	}
}


/* ---- lock wait-list turbo insertion / rwsem owner inheritance ---- */

/* Must match the leading members of kernel/locking/rwsem.c's waiter. */
struct tt_rwsem_waiter {
	struct list_head list;
	struct task_struct *task;
};

/* Must match the leading members of kernel/locking/mutex.h's waiter. */
struct tt_mutex_waiter {
	struct list_head list;
	struct task_struct *task;
	void *ww_ctx;
};

#define TT_RWSEM_READER_OWNED		(1UL << 0)
#define TT_RWSEM_NONSPINNABLE		(1UL << 1)
#define TT_RWSEM_OWNER_FLAGS_MASK	(TT_RWSEM_READER_OWNED | \
					 TT_RWSEM_NONSPINNABLE)
#define TT_RWSEM_WRITER_MASK		(1UL << 0)

static inline struct task_struct *tt_rwsem_owner(struct rw_semaphore *sem)
{
	return (struct task_struct *)(atomic_long_read(&sem->owner) &
				      ~TT_RWSEM_OWNER_FLAGS_MASK);
}

static inline bool tt_is_rwsem_reader_owned(struct rw_semaphore *sem)
{
#if IS_ENABLED(CONFIG_DEBUG_RWSEMS)
	long count = atomic_long_read(&sem->count);

	if (count & TT_RWSEM_WRITER_MASK)
		return false;
#endif
	return atomic_long_read(&sem->owner) & TT_RWSEM_READER_OWNED;
}

static void tt_rwsem_list_add(struct task_struct *task,
			      struct list_head *entry,
			      struct list_head *head)
{
	struct list_head *pos, *n;
	struct tt_rwsem_waiter *waiter;

	if (!tt_sub_feat_enable(SUB_FEAT_LOCK)) {
		list_add_tail(entry, head);
		return;
	}

	if (tt_is_turbo_task(task)) {
		list_for_each_safe(pos, n, head) {
			waiter = list_entry(pos, struct tt_rwsem_waiter, list);
			if (!tt_is_turbo_task(waiter->task)) {
				list_add(entry, waiter->list.prev);
				return;
			}
		}
	}
	list_add_tail(entry, head);
}

static void tt_rwsem_stop_turbo_inherit(struct rw_semaphore *sem)
{
	unsigned long flags;
	struct task_struct *inherit_task;

	raw_spin_lock_irqsave(&sem->wait_lock, flags);
	inherit_task = (struct task_struct *)READ_ONCE(sem->android_vendor_data1);
	if (inherit_task == current) {
		tt_stop_turbo_inherit(current, RWSEM_INHERIT);
		WRITE_ONCE(sem->android_vendor_data1, 0);
	}
	raw_spin_unlock_irqrestore(&sem->wait_lock, flags);
}

static void tt_rwsem_start_turbo_inherit(struct rw_semaphore *sem)
{
	struct task_struct *owner, *inherited_owner;
	struct rothko_task_turbo_data *td;

	if (!tt_sub_feat_enable(SUB_FEAT_LOCK))
		return;
	if (!tt_is_turbo_task(current) || !tt_test_turbo_cnt(current))
		return;

	owner = tt_rwsem_owner(sem);
	inherited_owner = (struct task_struct *)
		READ_ONCE(sem->android_vendor_data1);
	td = tt_data(current);
	if (owner && !tt_is_rwsem_reader_owned(sem) &&
	    !tt_is_turbo_task(owner) && !inherited_owner) {
		if (tt_start_turbo_inherit(owner, RWSEM_INHERIT,
					   td->inherit_cnt)) {
			WRITE_ONCE(sem->android_vendor_data1,
				   (u64)owner);
			atomic64_inc(&stat_rwsem_inherit);
		}
	}
}

static void probe_rwsem_init(void *ignore, struct rw_semaphore *sem)
{
	if (sem)
		WRITE_ONCE(sem->android_vendor_data1, 0);
}

static void probe_rwsem_wake(void *ignore, struct rw_semaphore *sem)
{
	if (sem)
		tt_rwsem_start_turbo_inherit(sem);
}

static void probe_rwsem_write_finished(void *ignore, struct rw_semaphore *sem)
{
	if (sem)
		tt_rwsem_stop_turbo_inherit(sem);
}

static void probe_alter_rwsem_list_add(void *ignore,
				       struct rwsem_waiter *waiter,
				       struct rw_semaphore *sem,
				       bool *already_on_list)
{
	struct tt_rwsem_waiter *w = (struct tt_rwsem_waiter *)waiter;

	tt_rwsem_list_add(w->task, &w->list, &sem->wait_list);
	*already_on_list = true;
}

static void probe_alter_futex_plist_add(void *ignore,
					struct plist_node *q_list,
					struct plist_head *hb_chain,
					bool *already_on_hb)
{
	struct futex_q *this, *next;
	struct plist_node *current_node = q_list;
	struct plist_node *this_node;
	bool this_turbo;

	*already_on_hb = false;
	if (!tt_sub_feat_enable(SUB_FEAT_LOCK) ||
	    !tt_is_turbo_task(current))
		return;

	plist_for_each_entry_safe(this, next, hb_chain, list) {
		this_turbo = tt_is_turbo_task(this->task);
		if ((!this->pi_state || !this->rt_waiter) && !this_turbo) {
			this_node = &this->list;
			list_add(&current_node->node_list,
				 this_node->node_list.prev);
			*already_on_hb = true;
			atomic64_inc(&stat_futex_add);
			return;
		}
	}
}

static void probe_alter_mutex_list_add(void *ignore, struct mutex *lock,
				       struct mutex_waiter *waiter,
				       struct list_head *list,
				       bool *already_on_list)
{
	struct tt_mutex_waiter *w = (struct tt_mutex_waiter *)waiter;
	struct tt_mutex_waiter *pos;

	*already_on_list = false;
	if (!tt_sub_feat_enable(SUB_FEAT_LOCK) ||
	    !tt_is_turbo_task(current) || !list || w->ww_ctx)
		return;

	list_for_each_entry(pos, list, list) {
		if (!tt_is_turbo_task(pos->task)) {
			list_add_tail(&w->list, &pos->list);
			*already_on_list = true;
			atomic64_inc(&stat_mutex_add);
			return;
		}
	}
}

/* ---- vendor hook probes ---- */

static bool tt_backup_valid(struct rothko_task_turbo_data *d)
{
	return d->nice_backup >= MIN_NICE && d->nice_backup <= MAX_NICE;
}

static bool tt_policy_rt_or_dl(struct task_struct *p)
{
	return dl_prio(p->prio) || rt_prio(p->prio) ||
	       p->policy == SCHED_DEADLINE || p->policy == SCHED_FIFO ||
	       p->policy == SCHED_RR;
}

static void probe_prepare_prio_fork(void *ignore, struct task_struct *p)
{
	struct rothko_task_turbo_data *cur;

	if (!p)
		return;
	/* dup_task_struct() already zeroed vendor_data1 in 6.18. */
	tt_init_task_attr(p);
	if (tt_is_turbo_task(current)) {
		cur = tt_data(current);
		if (tt_backup_valid(cur)) {
			if (tt_policy_rt_or_dl(p)) {
				p->static_prio = NICE_TO_PRIO(cur->nice_backup);
			} else {
				rothko_sched_set_fair_nice_fork(p,
						cur->nice_backup);
			}
			tt_data(p)->nice_backup = cur->nice_backup;
		}
	}
	atomic64_inc(&stat_fork);
}

static void probe_finish_prio_fork(void *ignore, struct task_struct *p)
{
	if (!p)
		return;
	if (!rt_prio(p->prio) && !dl_prio(p->prio))
		tt_data(p)->nice_backup = PRIO_TO_NICE(p->prio);
}

static void probe_set_user_nice(void *ignore, struct task_struct *p,
				long *nice)
{
	struct rothko_task_turbo_data *d;
	long allowed;

	if (!p || !nice)
		return;
	if ((*nice < MIN_NICE || *nice > MAX_NICE) &&
	    !task_turbo_nice(*nice))
		return;
	d = tt_data(p);

	if (!task_turbo_nice(*nice))
		d->nice_backup = (int)*nice;

	if (tt_is_turbo_task(p) && !task_restore_nice(*nice)) {
		allowed = rlimit_to_nice((long)task_rlimit(p, RLIMIT_NICE));
		if (allowed > MAX_NICE) {
			atomic64_inc(&stat_nice_denied);
			*nice = tt_backup_valid(d) ? d->nice_backup :
						     task_nice(p);
		} else {
			*nice = clamp_t(long, allowed, MIN_NICE, MAX_NICE);
			atomic64_inc(&stat_nice_ok);
		}
	} else {
		*nice = tt_backup_valid(d) ? d->nice_backup : task_nice(p);
	}
}

static void probe_setscheduler(void *ignore, struct task_struct *p)
{
	if (!p)
		return;
	if (!rt_prio(p->prio) && !dl_prio(p->prio))
		tt_data(p)->nice_backup = PRIO_TO_NICE(p->prio);
}

static void probe_rtmutex_prepare_setprio(void *ignore,
					  struct task_struct *p,
					  struct task_struct *pi_task)
{
	struct rothko_task_turbo_data *d;

	if (!p || !tt_is_turbo_task(p))
		return;
	if (dl_prio(p->prio) || rt_prio(p->prio))
		return;
	d = tt_data(p);
	if (!tt_backup_valid(d))
		return;
	rothko_sched_reweight_fair_nice(p, d->nice_backup);
	atomic64_inc(&stat_rtmutex_reweight);
}

static void probe_binder_transaction_init(void *ignore,
					  struct binder_transaction *t)
{
	if (t)
		t->android_vendor_data1 = 0;
}

static void probe_binder_set_priority(void *ignore,
				      struct binder_transaction *t,
				      struct task_struct *task)
{
	struct task_struct *from = NULL;

	if (!t || !task)
		return;
	if (t->from)
		from = t->from->task;
	if (tt_binder_start_turbo_inherit(from, task))
		t->android_vendor_data1 = (u64)task->pid;
}

static void probe_binder_restore_priority(void *ignore,
					  struct binder_transaction *t)
{
	pid_t pid;
	struct task_struct *p;

	if (!t || !t->android_vendor_data1)
		return;
	pid = (pid_t)t->android_vendor_data1;
	t->android_vendor_data1 = 0;
	if (pid <= 0)
		return;
	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (!p)
		return;
	tt_binder_stop_turbo_inherit(p);
	put_task_struct(p);
}

static void probe_select_task_rq_fair(void *ignore, struct task_struct *p,
				      int prev_cpu, int sd_flag,
				      int wake_flags, int *new_cpu)
{
	cpumask_t allowed;
	unsigned long best_cap = 0, best_spare = 0;
	int cpu, best = -1, best_idle = -1;

	if (!p || !new_cpu || !tt_is_turbo_task(p))
		return;
	if (!tt_sub_feat_enable(SUB_FEAT_FLAVOR_BIGCORE))
		return;

	cpumask_and(&allowed, p->cpus_ptr, cpu_active_mask);
	cpumask_and(&allowed, &allowed, cpu_online_mask);
	cpumask_andnot(&allowed, &allowed, &__cpu_pause_mask);
	if (cpumask_empty(&allowed))
		return;

	/*
	 * Avoid funneling every turbo/binder-inherited task onto the sole prime
	 * core (CPU7). Use all non-little big/medium cores (cap > min_cap),
	 * preferring an idle medium core (or prev_cpu if already in the big tier)
	 * and only spilling onto prime CPU7 when medium cores are busy.
	 */
	{
		unsigned long min_cap = ULONG_MAX;
		unsigned long best_idle_cap = ULONG_MAX;

		for_each_cpu(cpu, &allowed) {
			unsigned long cap = rothko_sched_cpu_capacity_orig(cpu);

			if (cap && cap < min_cap)
				min_cap = cap;
		}
		if (min_cap == ULONG_MAX)
			min_cap = 0;

		for_each_cpu(cpu, &allowed) {
			unsigned long cap = rothko_sched_cpu_capacity_orig(cpu);
			unsigned int pct;
			unsigned long spare;

			if (!cap)
				cap = 1;
			if (cap <= min_cap && cpumask_weight(&allowed) > 1)
				continue;
			pct = rothko_sched_cpu_util_pct(cpu, false);
			if (pct > 100)
				pct = 100;
			spare = div64_u64(cap * (100 - pct), 100);
			if (available_idle_cpu(cpu)) {
				if (cap < best_idle_cap ||
				    (cap == best_idle_cap && cpu == prev_cpu)) {
					best_idle_cap = cap;
					best_idle = cpu;
				}
			} else if (spare > best_spare ||
				   (spare == best_spare && cpu == prev_cpu)) {
				best_spare = spare;
				best_cap = cap;
				best = cpu;
			}
		}
	}
	if (best_idle >= 0)
		best = best_idle;
	if (best >= 0 && best < nr_cpu_ids) {
		*new_cpu = best;
		atomic64_inc(&stat_select_rq);
	}
}

static bool tt_add_pid_locked(pid_t pid)
{
	int i, free_idx = -1;

	for (i = 0; i < TURBO_PID_COUNT; i++) {
		if (turbo_pid_list[i] == pid)
			return true;
		if (free_idx < 0 && !turbo_pid_list[i])
			free_idx = i;
	}
	if (free_idx < 0)
		return false;
	turbo_pid_list[free_idx] = pid;
	return true;
}

static void tt_remove_pid_locked(pid_t pid)
{
	int i;

	for (i = 0; i < TURBO_PID_COUNT; i++) {
		if (turbo_pid_list[i] == pid) {
			turbo_pid_list[i] = 0;
			break;
		}
	}
}

static int tt_set_turbo_task(pid_t pid, int val)
{
	struct task_struct *p;
	struct rothko_task_turbo_data *d;

	if (pid <= 0 || pid > PID_MAX_DEFAULT)
		return -EINVAL;
	if (val != 0 && val != 1)
		return -EINVAL;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (!p)
		return -ESRCH;

	d = tt_data(p);
	d->turbo = val ? TURBO_ENABLE : TURBO_DISABLE;
	if (d->turbo) {
		tt_set_scheduler_tuning(p);
		atomic64_inc(&stat_turbo_set);
	} else {
		tt_unset_scheduler_tuning(p);
		atomic64_inc(&stat_turbo_unset);
	}
	pr_debug("pid=%d turbo=%d pid=%d\n", pid, d->turbo, p->pid);
	put_task_struct(p);
	return 0;
}

static void tt_add_turbo_task(struct task_struct *p)
{
	unsigned long flags;
	struct rothko_task_turbo_data *d;
	bool added = false;

	if (!p)
		return;
	spin_lock_irqsave(&TURBO_SPIN_LOCK, flags);
	added = tt_add_pid_locked(p->pid);
	spin_unlock_irqrestore(&TURBO_SPIN_LOCK, flags);
	if (!added)
		return;
	d = tt_data(p);
	if (d->turbo)
		return;
	d->turbo = TURBO_ENABLE;
	tt_set_scheduler_tuning(p);
	atomic64_inc(&stat_turbo_set);
}

static void probe_syscall_prctl_finished(void *ignore, int option,
					 struct task_struct *p)
{
	struct rothko_task_turbo_data *d;

	if (option != PR_SET_NAME || !p)
		return;
	if (!tt_sub_feat_enable(SUB_FEAT_FLAVOR_BIGCORE))
		return;
	if (strncmp(p->comm, RENDER_THREAD_NAME, TASK_COMM_LEN) != 0)
		return;
	d = tt_data(p);
	d->render = 1;
	atomic64_inc(&stat_render);
	tt_add_turbo_task(p);
}

/* ---- model parameters (same names/values as stock task_turbo.ko) ---- */

static int set_task_turbo_feats(const char *buf, const struct kernel_param *kp)
{
	unsigned int val;
	int ret, i;
	unsigned long flags;
	pid_t to_unset[TURBO_PID_COUNT];

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val != 0 && val != SUB_FEAT_LATENCY && val != SUB_FEAT_LAUNCH)
		return -EINVAL;

	spin_lock_irqsave(&TURBO_SPIN_LOCK, flags);
	WRITE_ONCE(task_turbo_feats, val);
	memset(to_unset, 0, sizeof(to_unset));
	if (val == 0) {
		for (i = 0; i < TURBO_PID_COUNT; i++) {
			to_unset[i] = turbo_pid_list[i];
			turbo_pid_list[i] = 0;
		}
	}
	spin_unlock_irqrestore(&TURBO_SPIN_LOCK, flags);

	if (val == 0) {
		for (i = 0; i < TURBO_PID_COUNT; i++)
			if (to_unset[i])
				tt_set_turbo_task(to_unset[i], TURBO_DISABLE);
	}
	pr_info("%s: task_turbo_feats is change to %u successfully\n",
		__func__, val);
	return 0;
}

static const struct kernel_param_ops task_turbo_feats_param_ops = {
	.set = set_task_turbo_feats,
	.get = param_get_uint,
};

param_check_uint(feats, &task_turbo_feats);
module_param_cb(feats, &task_turbo_feats_param_ops, &task_turbo_feats, 0644);
MODULE_PARM_DESC(feats, "enable task turbo features if needed");

static unsigned int turbo_pid_param;

static int set_turbo_task_param(const char *buf, const struct kernel_param *kp)
{
	unsigned int pid;
	unsigned long flags;
	int ret;

	ret = kstrtouint(buf, 0, &pid);
	if (ret)
		return ret;
	if (pid == 0 || pid > PID_MAX_DEFAULT)
		return -EINVAL;
	if (!READ_ONCE(task_turbo_feats))
		return -EINVAL;

	spin_lock_irqsave(&TURBO_SPIN_LOCK, flags);
	if (!tt_add_pid_locked(pid)) {
		spin_unlock_irqrestore(&TURBO_SPIN_LOCK, flags);
		return -ENOSPC;
	}
	spin_unlock_irqrestore(&TURBO_SPIN_LOCK, flags);

	ret = tt_set_turbo_task(pid, TURBO_ENABLE);
	if (!ret)
		turbo_pid_param = pid;
	return ret;
}

static const struct kernel_param_ops turbo_pid_param_ops = {
	.set = set_turbo_task_param,
	.get = param_get_int,
};

param_check_uint(turbo_pid, &turbo_pid_param);
module_param_cb(turbo_pid, &turbo_pid_param_ops, &turbo_pid_param, 0644);
MODULE_PARM_DESC(turbo_pid, "set turbo task by pid");

static unsigned int unset_turbo_pid_param;

static int unset_turbo_task_param(const char *buf, const struct kernel_param *kp)
{
	unsigned int pid;
	unsigned long flags;
	int ret;

	ret = kstrtouint(buf, 0, &pid);
	if (ret)
		return ret;
	if (pid == 0 || pid > PID_MAX_DEFAULT)
		return -EINVAL;

	spin_lock_irqsave(&TURBO_SPIN_LOCK, flags);
	tt_remove_pid_locked(pid);
	spin_unlock_irqrestore(&TURBO_SPIN_LOCK, flags);

	ret = tt_set_turbo_task(pid, TURBO_DISABLE);
	if (!ret)
		unset_turbo_pid_param = pid;
	return ret;
}

static const struct kernel_param_ops unset_turbo_pid_param_ops = {
	.set = unset_turbo_task_param,
	.get = param_get_int,
};

param_check_uint(unset_turbo_pid, &unset_turbo_pid_param);
module_param_cb(unset_turbo_pid, &unset_turbo_pid_param_ops,
		&unset_turbo_pid_param, 0644);
MODULE_PARM_DESC(unset_turbo_pid, "unset turbo task by pid");

/* ---- /proc/task_turbo test/status interface ---- */

enum {
	TT_PROC_STATS,
	TT_PROC_FEATS,
	TT_PROC_TURBO_PID,
	TT_PROC_UNSET_PID,
};

struct tt_proc_param {
	enum { TT_PROC_RO, TT_PROC_RW } mode;
	int which;
};

static struct tt_proc_param tt_proc_stats = { TT_PROC_RO, TT_PROC_STATS };
static struct tt_proc_param tt_proc_feats = { TT_PROC_RW, TT_PROC_FEATS };
static struct tt_proc_param tt_proc_tpid = { TT_PROC_RW, TT_PROC_TURBO_PID };
static struct tt_proc_param tt_proc_upid = { TT_PROC_RW, TT_PROC_UNSET_PID };

static int tt_stats_show(struct seq_file *m, void *v)
{
	int i;

	seq_printf(m, "feats=%u\n", READ_ONCE(task_turbo_feats));
	seq_printf(m, "turbo_set=%lld turbo_unset=%lld\n",
		   atomic64_read(&stat_turbo_set),
		   atomic64_read(&stat_turbo_unset));
	seq_printf(m, "inherit_start=%lld inherit_stop=%lld\n",
		   atomic64_read(&stat_inherit_start),
		   atomic64_read(&stat_inherit_stop));
	seq_printf(m, "binder_inherit=%lld binder_stop=%lld\n",
		   atomic64_read(&stat_binder_inherit),
		   atomic64_read(&stat_binder_stop));
	seq_printf(m, "nice_ok=%lld nice_denied=%lld\n",
		   atomic64_read(&stat_nice_ok),
		   atomic64_read(&stat_nice_denied));
	seq_printf(m, "fork=%lld select_rq=%lld render=%lld hook_fail=%lld\n",
		   atomic64_read(&stat_fork),
		   atomic64_read(&stat_select_rq),
		   atomic64_read(&stat_render),
		   atomic64_read(&stat_hook_fail));
	seq_printf(m, "rwsem_inherit=%lld futex_add=%lld mutex_add=%lld rtmutex_reweight=%lld\n",
		   atomic64_read(&stat_rwsem_inherit),
		   atomic64_read(&stat_futex_add),
		   atomic64_read(&stat_mutex_add),
		   atomic64_read(&stat_rtmutex_reweight));
	seq_puts(m, "turbo_pids:");
	for (i = 0; i < TURBO_PID_COUNT; i++)
		if (turbo_pid_list[i])
			seq_printf(m, " %d", turbo_pid_list[i]);
	seq_puts(m, "\n");
	return 0;
}

static int tt_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, tt_stats_show, inode->i_private);
}

static ssize_t tt_proc_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct tt_proc_param *pp = pde_data(file_inode(file));
	char buf[64];
	int n;

	if (pp->which == TT_PROC_STATS)
		return seq_read(file, ubuf, count, ppos);
	switch (pp->which) {
	case TT_PROC_FEATS:
		n = scnprintf(buf, sizeof(buf), "%u\n",
			      READ_ONCE(task_turbo_feats));
		break;
	case TT_PROC_TURBO_PID:
		n = scnprintf(buf, sizeof(buf), "%d\n", (int)turbo_pid_param);
		break;
	case TT_PROC_UNSET_PID:
		n = scnprintf(buf, sizeof(buf), "%d\n",
			      (int)unset_turbo_pid_param);
		break;
	default:
		return -EINVAL;
	}
	return simple_read_from_buffer(ubuf, count, ppos, buf, n);
}

static ssize_t tt_proc_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	struct tt_proc_param *pp = pde_data(file_inode(file));
	char buf[32];
	int ret;

	if (pp->mode == TT_PROC_RO)
		return -EACCES;
	if (count == 0 || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	switch (pp->which) {
	case TT_PROC_FEATS:
		ret = set_task_turbo_feats(buf, NULL);
		break;
	case TT_PROC_TURBO_PID:
		ret = set_turbo_task_param(buf, NULL);
		break;
	case TT_PROC_UNSET_PID:
		ret = unset_turbo_task_param(buf, NULL);
		break;
	default:
		return -EINVAL;
	}
	return ret ? ret : (ssize_t)count;
}

static const struct proc_ops tt_stats_fops = {
	.proc_open = tt_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static const struct proc_ops tt_param_fops = {
	.proc_read = tt_proc_read,
	.proc_write = tt_proc_write,
	.proc_lseek = default_llseek,
};

static void tt_create_proc(void)
{
	struct proc_dir_entry *dir;

	dir = proc_mkdir("task_turbo", NULL);
	if (!dir) {
		pr_err("failed to create /proc/task_turbo\n");
		return;
	}
	if (!proc_create_data("stats", 0444, dir, &tt_stats_fops,
			      &tt_proc_stats))
		pr_err("failed to create task_turbo/stats\n");
	if (!proc_create_data("feats", 0644, dir, &tt_param_fops,
			      &tt_proc_feats))
		pr_err("failed to create task_turbo/feats\n");
	if (!proc_create_data("turbo_pid", 0644, dir, &tt_param_fops,
			      &tt_proc_tpid))
		pr_err("failed to create task_turbo/turbo_pid\n");
	if (!proc_create_data("unset_turbo_pid", 0644, dir, &tt_param_fops,
			      &tt_proc_upid))
		pr_err("failed to create task_turbo/unset_turbo_pid\n");
}

static int tt_reg(const char *name, int ret)
{
	if (ret) {
		atomic64_inc(&stat_hook_fail);
		pr_warn("register %s failed: %d\n", name, ret);
	}
	return ret;
}

static int __init task_turbo_init(void)
{
	int ret;

	tt_create_proc();

	tt_reg("android_rvh_prepare_prio_fork",
	       register_trace_android_rvh_prepare_prio_fork(
		       probe_prepare_prio_fork, NULL));
	tt_reg("android_rvh_finish_prio_fork",
	       register_trace_android_rvh_finish_prio_fork(
		       probe_finish_prio_fork, NULL));
	tt_reg("android_rvh_set_user_nice",
	       register_trace_android_rvh_set_user_nice(
		       probe_set_user_nice, NULL));
	tt_reg("android_rvh_setscheduler",
	       register_trace_android_rvh_setscheduler(
		       probe_setscheduler, NULL));
	tt_reg("android_rvh_rtmutex_prepare_setprio",
	       register_trace_android_rvh_rtmutex_prepare_setprio(
		       probe_rtmutex_prepare_setprio, NULL));
	tt_reg("android_rvh_select_task_rq_fair",
	       register_trace_android_rvh_select_task_rq_fair(
		       probe_select_task_rq_fair, NULL));
	tt_reg("android_vh_rwsem_init",
	       register_trace_android_vh_rwsem_init(
		       probe_rwsem_init, NULL));
	tt_reg("android_vh_rwsem_wake",
	       register_trace_android_vh_rwsem_wake(
		       probe_rwsem_wake, NULL));
	tt_reg("android_vh_rwsem_write_finished",
	       register_trace_android_vh_rwsem_write_finished(
		       probe_rwsem_write_finished, NULL));
	tt_reg("android_vh_alter_rwsem_list_add",
	       register_trace_android_vh_alter_rwsem_list_add(
		       probe_alter_rwsem_list_add, NULL));
	tt_reg("android_vh_alter_futex_plist_add",
	       register_trace_android_vh_alter_futex_plist_add(
		       probe_alter_futex_plist_add, NULL));
	tt_reg("android_vh_alter_mutex_list_add",
	       register_trace_android_vh_alter_mutex_list_add(
		       probe_alter_mutex_list_add, NULL));
	tt_reg("android_vh_binder_transaction_init",
	       register_trace_android_vh_binder_transaction_init(
		       probe_binder_transaction_init, NULL));
	tt_reg("android_vh_binder_set_priority",
	       register_trace_android_vh_binder_set_priority(
		       probe_binder_set_priority, NULL));
	tt_reg("android_vh_binder_restore_priority",
	       register_trace_android_vh_binder_restore_priority(
		       probe_binder_restore_priority, NULL));
	tt_reg("android_vh_syscall_prctl_finished",
	       register_trace_android_vh_syscall_prctl_finished(
		       probe_syscall_prctl_finished, NULL));

	ret = 0;
	pr_info("task_turbo ready: feats=%u (0/latency=7/launch=15)\n",
		task_turbo_feats);
	return ret;
}
late_initcall(task_turbo_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek task_turbo (rothko 6.18 port)");
MODULE_AUTHOR("MediaTek Inc. / rothko port");
