// SPDX-License-Identifier: GPL-2.0
/*
 * rothko_sched.c - scheduler-side support for MediaTek core_ctl CPU pause
 * and task_turbo priority reweighting on rothko 6.18.
 *
 * The CPU pause implementation mirrors the stock MediaTek 6.1
 * eas/core_pause.c design: a global __cpu_pause_mask plus vendor hooks and
 * a high priority drain thread that migrates runnable tasks off a paused
 * CPU.  The scheduler selection paths additionally consult the mask
 * directly so pause remains effective even if a vendor hook is unavailable.
 */

#include <linux/sched.h>
#include <linux/sched/prio.h>
#include <linux/sched/task.h>
#include <linux/sched/topology.h>
#include <linux/sched/isolation.h>
#include <linux/sched/clock.h>
#include <linux/sched/types.h>
#include <linux/cpumask.h>
#include <linux/cpu.h>
#include <linux/device.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/stop_machine.h>
#include <linux/string.h>
#include <linux/export.h>
#include <trace/hooks/sched.h>

#include <linux/rothko_sched.h>
#include "sched.h"

#ifdef CONFIG_SMP

cpumask_t __cpu_pause_mask = CPU_MASK_NONE;
EXPORT_SYMBOL_GPL(__cpu_pause_mask);

static DEFINE_RAW_SPINLOCK(rothko_sched_pause_lock);
static DEFINE_RAW_SPINLOCK(rothko_drain_lock);
static cpumask_t rothko_drain_cpus = CPU_MASK_NONE;
static DECLARE_WAIT_QUEUE_HEAD(rothko_drain_wq);
static struct task_struct *rothko_pause_drain_thread;
static bool rothko_pause_inited;

#define ROTHKO_DRAIN_MAX_TASKS	4096

static bool rothko_drain_has_work(void)
{
	unsigned long flags;
	bool pending;

	raw_spin_lock_irqsave(&rothko_drain_lock, flags);
	pending = !cpumask_empty(&rothko_drain_cpus);
	raw_spin_unlock_irqrestore(&rothko_drain_lock, flags);
	return pending;
}

static int rothko_pick_dest_cpu(struct task_struct *p, int src_cpu)
{
	cpumask_t mask;
	int cpu, idle = -1;

	cpumask_and(&mask, p->cpus_ptr, cpu_active_mask);
	cpumask_andnot(&mask, &mask, &__cpu_pause_mask);
	cpumask_clear_cpu(src_cpu, &mask);
	if (!(p->flags & PF_KTHREAD))
		cpumask_and(&mask, &mask, task_cpu_possible_mask(p));
	if (cpumask_empty(&mask))
		return -1;

	for_each_cpu(cpu, &mask) {
		if (available_idle_cpu(cpu)) {
			idle = cpu;
			break;
		}
	}
	if (idle >= 0)
		return idle;
	return cpumask_first(&mask);
}

struct rothko_drain_args {
	int cpu;
	struct task_struct **tasks;
	unsigned int nr;
	unsigned int overflow;
};

static int rothko_drain_cpu_stop(void *data)
{
	struct rothko_drain_args *args = data;
	struct task_struct *g, *p;
	int cpu = args->cpu;
	struct rq *target_rq = cpu_rq(cpu);
	unsigned int i;

	/* A queued pause can be superseded while waiting for the stopper. */
	if (!rothko_cpu_paused(cpu))
		return 0;

	rcu_read_lock();
	for_each_process_thread(g, p) {
		if (args->nr >= ROTHKO_DRAIN_MAX_TASKS) {
			args->overflow = 1;
			break;
		}
		if (task_cpu(p) != cpu)
			continue;
		if (!task_on_rq_queued(p))
			continue;
		if (p == current)
			continue;
		if (is_per_cpu_kthread(p))
			continue;
		if (p->flags & PF_NO_SETAFFINITY)
			continue;
		if (is_migration_disabled(p))
			continue;
		get_task_struct(p);
		args->tasks[args->nr++] = p;
	}
	rcu_read_unlock();

	for (i = 0; i < args->nr; i++) {
		struct task_struct *t = args->tasks[i];
		struct rq_flags rf;
		struct rq *rq;
		int dest;

		if (!rothko_cpu_paused(cpu))
			break;
		rq = task_rq_lock(t, &rf);
		if (task_rq(t) == target_rq && task_on_rq_queued(t) &&
		    t != target_rq->curr && !is_migration_disabled(t) &&
		    !is_per_cpu_kthread(t) && !(t->flags & PF_NO_SETAFFINITY)) {
			dest = rothko_pick_dest_cpu(t, cpu);
			if (dest >= 0) {
				/* move_queued_task() dequeues with DEQUEUE_NOCLOCK. */
				update_rq_clock(rq);
				rq = __migrate_task(rq, &rf, t, dest);
			}
		}
		task_rq_unlock(rq, t, &rf);
	}

	return 0;
}

static int rothko_drain_one_cpu(int cpu)
{
	struct rothko_drain_args args;
	unsigned int i;
	int ret;

	if (!cpu_online(cpu) || !cpu_active(cpu))
		return 0;
	/* Match MT6989 cpu_drain_rq(): do not wake an already idle CPU. */
	if (!rothko_cpu_paused(cpu) || available_idle_cpu(cpu))
		return 0;

	memset(&args, 0, sizeof(args));
	args.cpu = cpu;
	args.tasks = kvmalloc_array(ROTHKO_DRAIN_MAX_TASKS,
				    sizeof(*args.tasks), GFP_KERNEL);
	if (!args.tasks)
		return -ENOMEM;

	/* Allocation can sleep past a resume or the last runnable task. */
	ret = 0;
	if (rothko_cpu_paused(cpu) && cpu_active(cpu) && !available_idle_cpu(cpu))
		ret = stop_one_cpu(cpu, rothko_drain_cpu_stop, &args);
	for (i = 0; i < args.nr; i++)
		put_task_struct(args.tasks[i]);
	kvfree(args.tasks);
	return ret;
}

static int rothko_pause_drain_fn(void *data)
{
	while (!kthread_should_stop()) {
		cpumask_t local;
		unsigned long flags;
		int cpu;

		wait_event_interruptible(rothko_drain_wq,
					 kthread_should_stop() ||
					 rothko_drain_has_work());
		if (kthread_should_stop())
			break;

		raw_spin_lock_irqsave(&rothko_drain_lock, flags);
		cpumask_copy(&local, &rothko_drain_cpus);
		cpumask_clear(&rothko_drain_cpus);
		raw_spin_unlock_irqrestore(&rothko_drain_lock, flags);

		for_each_cpu(cpu, &local)
			if (cpumask_test_cpu(cpu, &__cpu_pause_mask))
				rothko_drain_one_cpu(cpu);
	}

	return 0;
}

int pause_cpus(struct cpumask *cpus)
{
	unsigned long flags;
	cpumask_t newly;
	cpumask_t remaining;
	int err = 0;
	int cpu;
	bool async = false;

	if (!cpus)
		return -EINVAL;

	/* The synchronous fallback allocates and waits for a CPU stopper. */
	if (IS_ERR_OR_NULL(rothko_pause_drain_thread) && (in_atomic() || irqs_disabled()))
		return -EAGAIN;

	cpumask_clear(&newly);
	raw_spin_lock_irqsave(&rothko_sched_pause_lock, flags);
	cpumask_andnot(&newly, cpus, &__cpu_pause_mask);
	cpumask_and(&newly, &newly, cpu_active_mask);
	if (cpumask_empty(&newly)) {
		err = 1;
		goto unlock;
	}

	/* Never pause every active CPU. */
	cpumask_andnot(&remaining, cpu_active_mask, &__cpu_pause_mask);
	cpumask_andnot(&remaining, &remaining, &newly);
	if (cpumask_empty(&remaining)) {
		err = -EBUSY;
		goto unlock;
	}

	cpumask_or(&__cpu_pause_mask, &__cpu_pause_mask, &newly);
	cpumask_copy(cpus, &newly);

	if (rothko_pause_drain_thread &&
	    !IS_ERR(rothko_pause_drain_thread)) {
		/* IRQs are already disabled; preserve the outer saved state. */
		raw_spin_lock(&rothko_drain_lock);
		cpumask_or(&rothko_drain_cpus, &rothko_drain_cpus, &newly);
		raw_spin_unlock(&rothko_drain_lock);
		wake_up(&rothko_drain_wq);
		async = true;
	}
unlock:
	raw_spin_unlock_irqrestore(&rothko_sched_pause_lock, flags);

	if (!err && !async) {
		/* drain thread was unavailable: migrate synchronously */
		for_each_cpu(cpu, &newly)
			rothko_drain_one_cpu(cpu);
	}
	return err;
}
EXPORT_SYMBOL_GPL(pause_cpus);

int resume_cpus(struct cpumask *cpus)
{
	unsigned long flags;
	cpumask_t resumed;
	int err = 0;

	if (!cpus)
		return -EINVAL;

	raw_spin_lock_irqsave(&rothko_sched_pause_lock, flags);
	cpumask_and(&resumed, cpus, &__cpu_pause_mask);
	if (cpumask_empty(&resumed)) {
		err = 1;
	} else {
		cpumask_copy(cpus, &resumed);
		cpumask_andnot(&__cpu_pause_mask, &__cpu_pause_mask,
			       &resumed);
		/* Cancel requests not yet claimed by the drain thread. */
		raw_spin_lock(&rothko_drain_lock);
		cpumask_andnot(&rothko_drain_cpus, &rothko_drain_cpus, &resumed);
		raw_spin_unlock(&rothko_drain_lock);
	}
	raw_spin_unlock_irqrestore(&rothko_sched_pause_lock, flags);
	return err;
}
EXPORT_SYMBOL_GPL(resume_cpus);

int sched_pause_cpu(int cpu)
{
	cpumask_t req;
	cpumask_t avail;
	struct device *cpu_dev;

	if (cpu < 0 || cpu >= nr_cpu_ids)
		return -EINVAL;
	if (!cpu_online(cpu) || !cpu_active(cpu))
		return -EBUSY;

	cpu_dev = get_cpu_device(cpu);
	if (!cpu_dev)
		return -ENODEV;
	/* Matches stock core_pause: non-hotpluggable CPUs cannot be paused. */
	if (cpu_dev->offline_disabled)
		return -EBUSY;

	cpumask_andnot(&avail, cpu_active_mask, &__cpu_pause_mask);
	if (cpumask_weight(&avail) <= 1)
		return -EBUSY;

	cpumask_clear(&req);
	cpumask_set_cpu(cpu, &req);
	return pause_cpus(&req);
}
EXPORT_SYMBOL_GPL(sched_pause_cpu);

int rothko_sched_avoid_paused_cpu(struct task_struct *p, int cpu)
{
	cpumask_t mask;
	int alt, idle = -1;

	if (!p || !rothko_cpu_paused(cpu))
		return cpu;
	cpumask_and(&mask, p->cpus_ptr, cpu_active_mask);
	cpumask_andnot(&mask, &mask, &__cpu_pause_mask);
	if (!(p->flags & PF_KTHREAD))
		cpumask_and(&mask, &mask, task_cpu_possible_mask(p));
	if (cpumask_empty(&mask))
		return cpu;
	for_each_cpu(alt, &mask) {
		if (available_idle_cpu(alt)) {
			idle = alt;
			break;
		}
	}
	if (idle >= 0)
		return idle;
	return cpumask_first(&mask);
}
EXPORT_SYMBOL_GPL(rothko_sched_avoid_paused_cpu);

int sched_resume_cpu(int cpu)
{
	cpumask_t req;

	if (cpu < 0 || cpu >= nr_cpu_ids)
		return -EINVAL;
	if (!cpu_online(cpu) || !cpu_active(cpu))
		return -EBUSY;

	cpumask_clear(&req);
	cpumask_set_cpu(cpu, &req);
	return resume_cpus(&req);
}
EXPORT_SYMBOL_GPL(sched_resume_cpu);

/* ---- vendor hooks ---- */

static void rothko_hook_is_cpu_allowed(void *unused, struct task_struct *p,
				       int cpu, bool *allowed)
{
	if (rothko_cpu_paused(cpu) && !is_per_cpu_kthread(p))
		*allowed = false;
}

static void rothko_hook_set_cpus_allowed_by_task(void *unused,
						 const struct cpumask *cpu_valid_mask,
						 const struct cpumask *new_mask,
						 struct task_struct *p,
						 unsigned int *dest_cpu)
{
	cpumask_t avail;
	int best_cpu;

	if (!rothko_cpu_paused(*dest_cpu))
		return;

	cpumask_andnot(&avail, cpu_valid_mask, &__cpu_pause_mask);
	best_cpu = cpumask_any_and_distribute(&avail, new_mask);
	if ((unsigned int)best_cpu >= nr_cpu_ids) {
		if (p->flags & PF_KTHREAD)
			cpumask_and(&avail, cpu_valid_mask, new_mask);
		else
			cpumask_andnot(&avail, cpu_valid_mask,
				       &__cpu_pause_mask);
		*dest_cpu = cpumask_any_and_distribute(&avail,
						       cpu_valid_mask);
	} else {
		*dest_cpu = best_cpu;
	}
}

static void rothko_hook_rto_next_cpu(void *unused, int rto_cpu,
				     struct cpumask *rto_mask, int *cpu)
{
	cpumask_t avail;

	if (rothko_cpu_paused(*cpu)) {
		cpumask_andnot(&avail, rto_mask, &__cpu_pause_mask);
		*cpu = cpumask_next(rto_cpu, &avail);
	}
}

static void rothko_hook_get_nohz_timer_target(void *unused, int *cpu_p,
					      bool *done)
{
	const struct cpumask *hk_mask;
	int cpu = *cpu_p;
	int default_cpu = -1;
	int i, target = -1;

	*done = true;

	hk_mask = housekeeping_cpumask(HK_TYPE_KERNEL_NOISE);
	if (housekeeping_cpu(cpu, HK_TYPE_KERNEL_NOISE) &&
	    !rothko_cpu_paused(cpu)) {
		if (!idle_cpu(cpu))
			return;
		default_cpu = cpu;
	}

	for_each_cpu_and(i, cpu_online_mask, hk_mask) {
		if (i == cpu || rothko_cpu_paused(i))
			continue;
		if (!idle_cpu(i)) {
			target = i;
			break;
		}
	}
	if (target < 0 && default_cpu >= 0)
		target = default_cpu;
	if (target < 0) {
		for_each_cpu_and(i, cpu_online_mask, hk_mask) {
			if (!rothko_cpu_paused(i)) {
				target = i;
				break;
			}
		}
	}
	if (target < 0) {
		for_each_cpu(i, cpu_online_mask) {
			target = i;
			break;
		}
	}
	if (target >= 0)
		*cpu_p = target;
}

static void rothko_hook_can_migrate_task(void *unused, struct task_struct *p,
					 int dst_cpu, int *can_migrate)
{
	if (rothko_cpu_paused(dst_cpu))
		*can_migrate = 0;
}

static void rothko_hook_find_busiest_queue(void *unused, int dst_cpu,
					   struct sched_group *group,
					   struct cpumask *env_cpus,
					   struct rq **busiest, int *done)
{
	if (rothko_cpu_paused(dst_cpu))
		*done = 1;
}

static void rothko_hook_find_new_ilb(void *unused,
				     struct cpumask *nohz_idle_cpus_mask,
				     int *ilb)
{
	const struct cpumask *hk_mask;
	int cpu;

	hk_mask = housekeeping_cpumask(HK_TYPE_MISC);
	for_each_cpu_and(cpu, nohz_idle_cpus_mask, hk_mask) {
		if (cpu == smp_processor_id())
			continue;
		if (rothko_cpu_paused(cpu))
			continue;
		if (available_idle_cpu(cpu)) {
			*ilb = cpu;
			return;
		}
	}
	*ilb = nr_cpu_ids;
}

int rothko_sched_pause_init(void)
{
	struct sched_param param = { .sched_priority = MAX_RT_PRIO - 1 };
	int ret = 0;

	if (rothko_pause_inited)
		return 0;
	rothko_pause_inited = true;

	if (!rothko_pause_drain_thread) {
		struct task_struct *t;

		t = kthread_run(rothko_pause_drain_fn, NULL,
				"pause_drain_rqs");
		if (IS_ERR(t)) {
			pr_warn("rothko_sched: failed to create pause drain thread: %ld\n",
				PTR_ERR(t));
			rothko_pause_drain_thread = NULL;
		} else {
			rothko_pause_drain_thread = t;
			sched_setscheduler_nocheck(t, SCHED_FIFO, &param);
		}
	}

	ret |= register_trace_android_rvh_is_cpu_allowed(
		rothko_hook_is_cpu_allowed, NULL);
	ret |= register_trace_android_rvh_set_cpus_allowed_by_task(
		rothko_hook_set_cpus_allowed_by_task, NULL);
	ret |= register_trace_android_rvh_rto_next_cpu(
		rothko_hook_rto_next_cpu, NULL);
	ret |= register_trace_android_rvh_get_nohz_timer_target(
		rothko_hook_get_nohz_timer_target, NULL);
	ret |= register_trace_android_rvh_can_migrate_task(
		rothko_hook_can_migrate_task, NULL);
	ret |= register_trace_android_rvh_find_busiest_queue(
		rothko_hook_find_busiest_queue, NULL);
	ret |= register_trace_android_rvh_find_new_ilb(
		rothko_hook_find_new_ilb, NULL);
	if (ret)
		pr_warn("rothko_sched: some pause hook registrations failed\n");

	return 0;
}
EXPORT_SYMBOL_GPL(rothko_sched_pause_init);

#endif /* CONFIG_SMP */

unsigned int rothko_sched_cpu_util_pct(unsigned int cpu, bool orig)
{
	struct rq *rq;
	unsigned long util;
	unsigned long capacity;

	if (cpu >= (unsigned int)nr_cpu_ids)
		return 0;
	rq = cpu_rq(cpu);
	util = READ_ONCE(rq->cfs.avg.util_avg);
	if (sched_feat(UTIL_EST)) {
		unsigned long util_est = READ_ONCE(rq->cfs.avg.util_est);

		if (util_est > util)
			util = util_est;
	}
	if (orig)
		capacity = arch_scale_cpu_capacity(cpu);
	else
		capacity = READ_ONCE(rq->cpu_capacity);
	if (!capacity)
		capacity = arch_scale_cpu_capacity(cpu);
	if (!capacity)
		return 0;
	util = min(util, capacity);
	return (unsigned int)div64_u64((u64)util * 100, capacity);
}
EXPORT_SYMBOL_GPL(rothko_sched_cpu_util_pct);

unsigned long rothko_sched_cpu_capacity_orig(int cpu)
{
	if (cpu < 0 || cpu >= nr_cpu_ids)
		return 0;
	return arch_scale_cpu_capacity(cpu);
}
EXPORT_SYMBOL_GPL(rothko_sched_cpu_capacity_orig);

void rothko_sched_set_fair_nice_fork(struct task_struct *p, int nice)
{
	if (!p)
		return;
	p->static_prio = NICE_TO_PRIO(nice);
	p->prio = p->normal_prio = p->static_prio;
	set_load_weight(p, false);
}
EXPORT_SYMBOL_GPL(rothko_sched_set_fair_nice_fork);

void rothko_sched_reweight_fair_nice(struct task_struct *p, int nice)
{
	struct rq_flags rf;
	struct rq *rq;
	struct sched_change_ctx *ctx;

	if (!p)
		return;
	if (p->sched_class != &fair_sched_class)
		return;

	rq = __task_rq_lock(p, &rf);
	update_rq_clock(rq);
	ctx = sched_change_begin(p, DEQUEUE_SAVE | DEQUEUE_NOCLOCK);
	p->static_prio = NICE_TO_PRIO(nice);
	p->prio = p->normal_prio = p->static_prio;
	set_load_weight(p, false);
	sched_change_end(ctx);
	__task_rq_unlock(rq, &rf);
}
EXPORT_SYMBOL_GPL(rothko_sched_reweight_fair_nice);
