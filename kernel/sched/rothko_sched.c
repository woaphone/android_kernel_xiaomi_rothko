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
#include <linux/sched/rt.h>
#include <linux/sched/task.h>
#include <linux/sched/topology.h>
#include <linux/sched/signal.h>
#include <linux/sched/clock.h>
#include <linux/sched/types.h>
#include <linux/cpumask.h>
#include <linux/cpu.h>
#include <linux/device.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/rcupdate.h>
#include <linux/mm.h>
#include <linux/stop_machine.h>
#include <linux/export.h>
#include <trace/hooks/sched.h>

#include <linux/rothko_metis.h>
#include <linux/rothko_sched.h>
#include "sched.h"
#include "smp.h"

#ifdef CONFIG_SMP

cpumask_t __cpu_pause_mask = CPU_MASK_NONE;
EXPORT_SYMBOL_GPL(__cpu_pause_mask);

/* Serialize pause state, generation changes and queue ownership together. */
static DEFINE_RAW_SPINLOCK(rothko_sched_pause_lock);
static DEFINE_PER_CPU(unsigned long, rothko_pause_generation);
static unsigned long rothko_generation;
static cpumask_t rothko_drain_cpus = CPU_MASK_NONE;
static DECLARE_WAIT_QUEUE_HEAD(rothko_drain_wq);
static struct task_struct *rothko_pause_drain_thread;
static bool rothko_pause_inited;

/* p->pi_lock stabilizes the effective affinity and the saved user mask. */
static bool rothko_unpaused_mask(struct task_struct *p, struct cpumask *mask)
{
	cpumask_and(mask, p->cpus_ptr, cpu_active_mask);
	cpumask_andnot(mask, mask, &__cpu_pause_mask);
	if (!(p->flags & PF_KTHREAD))
		cpumask_and(mask, mask, task_cpu_possible_mask(p));
#ifdef ROTHKO_TASK_POLICY
	/* SCA_METIS keeps the user mask for restoration after the override. */
	if (READ_ONCE(metis_cluster(p)))
		return !cpumask_empty(mask);
#endif
	if (p->user_cpus_ptr)
		cpumask_and(mask, mask, p->user_cpus_ptr);
	return !cpumask_empty(mask);
}

static int rothko_pick_dest_cpu(struct task_struct *p)
{
	unsigned long util, best_spare = 0;
	int cpu, start, best = -1, best_rank = -1;
	cpumask_t mask;

	if (!rothko_unpaused_mask(p, &mask))
		return -1;

	util = max_t(unsigned long, READ_ONCE(p->se.avg.util_avg),
		     READ_ONCE(p->se.avg.util_est) & ~UTIL_AVG_UNCHANGED);
	util = min(max(util, uclamp_eff_value(p, UCLAMP_MIN)),
		   uclamp_eff_value(p, UCLAMP_MAX));

	/* Prefer a CPU we can run on immediately, then fit and headroom. */
	start = cpumask_any_distribute(&mask);
	for_each_cpu_wrap(cpu, &mask, start) {
		struct rq *rq = cpu_rq(cpu);
		unsigned long cap = READ_ONCE(rq->cpu_capacity);
		unsigned long load = cpu_util_cfs(cpu);
		unsigned long spare = cap - min(cap, load);
		int prio = READ_ONCE(rq->rt.highest_prio.curr);
		int rank = 0;

		if (!sched_dl_runnable(rq) && (prio >= MAX_RT_PRIO || p->prio < prio))
			rank += 4;
		if (rt_task(p) ? arch_scale_cpu_capacity(cpu) >= util : spare >= util)
			rank += 2;
		if (available_idle_cpu(cpu))
			rank++;
		if (rank > best_rank || (rank == best_rank && spare > best_spare)) {
			best = cpu;
			best_rank = rank;
			best_spare = spare;
		}
	}
	return best;
}

int rothko_sched_avoid_paused_cpu(struct task_struct *p, int cpu)
{
	int dest;

	if (!p || !rothko_cpu_paused(cpu) || is_migration_disabled(p) ||
	    p->nr_cpus_allowed == 1)
		return cpu;
	dest = rothko_pick_dest_cpu(p);
	return dest < 0 ? cpu : dest;
}
EXPORT_SYMBOL_GPL(rothko_sched_avoid_paused_cpu);

#define ROTHKO_DRAIN_BATCH	64
#define ROTHKO_DRAIN_RETRIES	3

struct rothko_drain_args {
	int cpu;
	unsigned long generation;
	unsigned int nr;
	bool overflow;
	struct task_struct *tasks[ROTHKO_DRAIN_BATCH];
};

static bool rothko_drain_current(const struct rothko_drain_args *args)
{
	int cpu = args->cpu;

	return smp_load_acquire(&per_cpu(rothko_pause_generation, cpu)) == args->generation &&
	       rothko_cpu_paused(cpu) && cpu_active(cpu);
}

static bool rothko_drain_candidate(struct task_struct *p, int cpu)
{
	return task_cpu(p) == cpu && task_on_rq_queued(p) &&
	       !(p->flags & PF_NO_SETAFFINITY) && !is_migration_disabled(p) &&
	       p->nr_cpus_allowed > 1;
}

/* Walk the task list in process context. Pinned tasks must not fill a batch. */
static void rothko_collect_tasks(struct rothko_drain_args *args)
{
	struct task_struct *g, *p;
	cpumask_t mask;

	args->nr = 0;
	args->overflow = false;
	guard(rcu)();
	for_each_process_thread(g, p) {
		if (task_cpu(p) != args->cpu || !task_on_rq_queued(p))
			continue;
		guard(raw_spinlock_irqsave)(&p->pi_lock);
		if (!rothko_drain_candidate(p, args->cpu) || !rothko_unpaused_mask(p, &mask))
			continue;
		if (args->nr == ARRAY_SIZE(args->tasks)) {
			args->overflow = true;
			return;	/* Leave both loops. */
		}
		args->tasks[args->nr++] = get_task_struct(p);
	}
}

static int rothko_drain_cpu_stop(void *data)
{
	struct rothko_drain_args *args = data;
	unsigned long flags;
	unsigned int i;

	if (!rothko_drain_current(args))
		return 0;

	/* A remote wakeup may have been queued before the pause was visible. */
	local_irq_save(flags);
	flush_smp_call_function_queue();
	local_irq_restore(flags);

	for (i = 0; i < args->nr; i++) {
		struct task_struct *p = args->tasks[i];
		struct rq_flags rf;
		struct rq *rq = task_rq_lock(p, &rf);

		if (!rothko_drain_current(args)) {
			task_rq_unlock(rq, p, &rf);
			break;
		}
		if (rothko_drain_candidate(p, args->cpu) && !task_current(rq, p)) {
			int dest = rothko_pick_dest_cpu(p);

			if (dest >= 0 && dest != args->cpu && rothko_drain_current(args)) {
				update_rq_clock(rq);
				rq = __migrate_task(rq, &rf, p, dest);
			}
		}
		task_rq_unlock(rq, p, &rf);
	}
	return 0;
}

static void rothko_drain_one_cpu(int cpu, unsigned long generation)
{
	/* Reuse one bounded batch, also for concurrent synchronous callers. */
	struct rothko_drain_args args = { .cpu = cpu, .generation = generation };
	struct rq *rq = cpu_rq(cpu);
	unsigned int batches = DIV_ROUND_UP(READ_ONCE(rq->nr_running), ROTHKO_DRAIN_BATCH);
	unsigned int retries = ROTHKO_DRAIN_RETRIES;
	unsigned int i;
	int ret;

	while (rothko_drain_current(&args) && !available_idle_cpu(cpu)) {
		rothko_collect_tasks(&args);
		if (!args.nr && !READ_ONCE(rq->ttwu_pending))
			break;
		ret = stop_one_cpu(cpu, rothko_drain_cpu_stop, &args);
		for (i = 0; i < args.nr; i++)
			put_task_struct(args.tasks[i]);
		if (!ret && args.overflow && batches) {
			batches--;
			continue;
		}
		/* Recheck for late wakeups, failed migrations or a failed stopper. */
		if (!retries)
			break;
		retries--;
		cond_resched();
	}
}

static bool rothko_drain_has_work(void)
{
	guard(raw_spinlock_irqsave)(&rothko_sched_pause_lock);
	return !cpumask_empty(&rothko_drain_cpus);
}

static int rothko_pause_drain_fn(void *data)
{
	while (!kthread_should_stop()) {
		unsigned long generation = 0;
		int cpu;

		wait_event_interruptible(rothko_drain_wq,
					 kthread_should_stop() || rothko_drain_has_work());
		if (kthread_should_stop())
			break;

		scoped_guard (raw_spinlock_irqsave, &rothko_sched_pause_lock) {
			cpu = cpumask_first(&rothko_drain_cpus);
			if (cpu < nr_cpu_ids) {
				cpumask_clear_cpu(cpu, &rothko_drain_cpus);
				generation = per_cpu(rothko_pause_generation, cpu);
			}
		}
		if (cpu < nr_cpu_ids)
			rothko_drain_one_cpu(cpu, generation);
	}
	return 0;
}

void rothko_sched_drain_pending(int cpu)
{
	if (!READ_ONCE(rothko_pause_drain_thread))
		return;
	scoped_guard (raw_spinlock_irqsave, &rothko_sched_pause_lock) {
		if (!rothko_cpu_paused(cpu) || cpumask_test_and_set_cpu(cpu, &rothko_drain_cpus))
			return;
	}
	wake_up(&rothko_drain_wq);
}

int pause_cpus(struct cpumask *cpus)
{
	unsigned long flags, generation;
	cpumask_t newly;
	cpumask_t remaining;
	int err = 0;
	int cpu;
	bool async = READ_ONCE(rothko_pause_drain_thread) != NULL;

	if (!cpus)
		return -EINVAL;

	/* The synchronous fallback waits for a CPU stopper. */
	if (!async && (in_atomic() || irqs_disabled()))
		return -EAGAIN;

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

	generation = ++rothko_generation;
	cpumask_or(&__cpu_pause_mask, &__cpu_pause_mask, &newly);
	for_each_cpu(cpu, &newly)
		smp_store_release(&per_cpu(rothko_pause_generation, cpu), generation);
	cpumask_copy(cpus, &newly);

	if (async)
		cpumask_or(&rothko_drain_cpus, &rothko_drain_cpus, &newly);
unlock:
	raw_spin_unlock_irqrestore(&rothko_sched_pause_lock, flags);

	if (err)
		return err;
	if (async) {
		wake_up(&rothko_drain_wq);
	} else {
		/* drain thread was unavailable: migrate synchronously */
		for_each_cpu(cpu, &newly)
			rothko_drain_one_cpu(cpu, generation);
	}
	return 0;
}
EXPORT_SYMBOL_GPL(pause_cpus);

static void rothko_resume_locked(int cpu)
{
	lockdep_assert_held(&rothko_sched_pause_lock);
	cpumask_clear_cpu(cpu, &__cpu_pause_mask);
	cpumask_clear_cpu(cpu, &rothko_drain_cpus);
	rothko_generation++;
	smp_store_release(&per_cpu(rothko_pause_generation, cpu), rothko_generation);
}

/* Called after clearing cpu_active, serialized against new pause requests. */
void rothko_sched_cpu_deactivate(int cpu)
{
	guard(raw_spinlock_irqsave)(&rothko_sched_pause_lock);
	rothko_resume_locked(cpu);
	if (cpumask_subset(cpu_active_mask, &__cpu_pause_mask)) {
		int remaining = cpumask_first(cpu_active_mask);

		if (remaining < nr_cpu_ids)
			rothko_resume_locked(remaining);
	}
}

int resume_cpus(struct cpumask *cpus)
{
	cpumask_t resumed;
	int cpu;

	if (!cpus)
		return -EINVAL;

	guard(raw_spinlock_irqsave)(&rothko_sched_pause_lock);
	if (!cpumask_and(&resumed, cpus, &__cpu_pause_mask))
		return 1;
	for_each_cpu(cpu, &resumed)
		rothko_resume_locked(cpu);
	cpumask_copy(cpus, &resumed);
	return 0;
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

static void rothko_hook_rto_next_cpu(void *unused, int rto_cpu,
				     struct cpumask *rto_mask, int *cpu)
{
	cpumask_t avail;

	if (rothko_cpu_paused(*cpu)) {
		cpumask_andnot(&avail, rto_mask, &__cpu_pause_mask);
		*cpu = cpumask_next(rto_cpu, &avail);
	}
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
		} else {
			WRITE_ONCE(rothko_pause_drain_thread, t);
			sched_setscheduler_nocheck(t, SCHED_FIFO, &param);
		}
	}

	ret |= register_trace_android_rvh_rto_next_cpu(
		rothko_hook_rto_next_cpu, NULL);
	ret |= register_trace_android_rvh_can_migrate_task(
		rothko_hook_can_migrate_task, NULL);
	ret |= register_trace_android_rvh_find_busiest_queue(
		rothko_hook_find_busiest_queue, NULL);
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
	if (!p || nice < MIN_NICE || nice > MAX_NICE ||
	    p->sched_class != &fair_sched_class)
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
	int old_prio;

	if (!p || nice < MIN_NICE || nice > MAX_NICE)
		return;
	/* rtmutex_prepare_setprio holds pi_lock with IRQs off, before rq_lock. */
	lockdep_assert_held(&p->pi_lock);
	lockdep_assert_irqs_disabled();
	if (p->sched_class != &fair_sched_class || task_nice(p) == nice)
		return;

	rq = __task_rq_lock(p, &rf);
	update_rq_clock(rq);
	old_prio = p->prio;
	ctx = sched_change_begin(p, DEQUEUE_SAVE | DEQUEUE_NOCLOCK);
	p->static_prio = NICE_TO_PRIO(nice);
	set_load_weight(p, true);
	p->prio = p->normal_prio = p->static_prio;
	sched_change_end(ctx);
	p->sched_class->prio_changed(rq, p, old_prio);
	__task_rq_unlock(rq, &rf);
}
EXPORT_SYMBOL_GPL(rothko_sched_reweight_fair_nice);
