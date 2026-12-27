/* SPDX-License-Identifier: GPL-2.0 */
/*
 * rothko_sched.h - scheduler-side support for rothko task_turbo and
 * mtk_core_ctl (task priority reweight, CPU pause mask, utilization queries).
 */
#ifndef _LINUX_ROTHKO_SCHED_H
#define _LINUX_ROTHKO_SCHED_H

#include <linux/types.h>
#include <linux/cpumask.h>

struct task_struct;
struct mutex;
struct mutex_waiter;
struct rw_semaphore;
struct rwsem_waiter;

/* Called from the Android enqueue hooks with the lock's wait_lock held. */
bool rothko_rwsem_insert(struct rw_semaphore *sem, struct rwsem_waiter *waiter,
			 bool (*priority)(struct task_struct *));
bool rothko_mutex_insert(struct mutex *lock, struct mutex_waiter *waiter,
			 bool (*priority)(struct task_struct *));

/* Internal task_turbo requests, translated under the task rq lock. */
#define ROTHKO_TURBO_NICE_ON	0xbeef
#define ROTHKO_TURBO_NICE_OFF	0xbeee

#ifdef CONFIG_SMP

/* CPUs paused by MediaTek core_ctl (hotplug-independent scheduler pause). */
extern cpumask_t __cpu_pause_mask;

static inline bool rothko_cpu_paused(int cpu)
{
	if ((unsigned int)cpu >= (unsigned int)nr_cpu_ids)
		return false;
	return cpumask_test_cpu(cpu, &__cpu_pause_mask);
}

bool rothko_cpuset_inherit_cpus(struct task_struct *task);
int rothko_sched_pause_init(void);
int rothko_sched_avoid_paused_cpu(struct task_struct *p, int cpu);
int pause_cpus(struct cpumask *cpus);
int resume_cpus(struct cpumask *cpus);
int sched_pause_cpu(int cpu);
int sched_resume_cpu(int cpu);

#else /* !CONFIG_SMP */

static inline bool rothko_cpu_paused(int cpu)
{
	return false;
}

static inline int rothko_sched_pause_init(void)
{
	return 0;
}

static inline int rothko_sched_avoid_paused_cpu(struct task_struct *p, int cpu)
{
	return cpu;
}

static inline int pause_cpus(struct cpumask *cpus)
{
	return -EOPNOTSUPP;
}

static inline int resume_cpus(struct cpumask *cpus)
{
	return -EOPNOTSUPP;
}

static inline int sched_pause_cpu(int cpu)
{
	return -EOPNOTSUPP;
}

static inline int sched_resume_cpu(int cpu)
{
	return -EOPNOTSUPP;
}

#endif /* CONFIG_SMP */

/* Scheduler utility/capacity queries used by core_ctl demand estimation. */
unsigned int rothko_sched_cpu_util_pct(unsigned int cpu, bool orig);
unsigned long rothko_sched_cpu_capacity_orig(int cpu);

/*
 * Task priority helpers for task_turbo.  Both must only be used for tasks
 * that are in the fair scheduling class.  The reweight helper assumes the
 * caller already holds p->pi_lock (as rt_mutex_setprio() callers do).
 */
void rothko_sched_set_fair_nice_fork(struct task_struct *p, int nice);
void rothko_sched_reweight_fair_nice(struct task_struct *p, int nice);

#endif /* _LINUX_ROTHKO_SCHED_H */
