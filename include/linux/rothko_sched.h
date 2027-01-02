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

#ifdef CONFIG_SMP

/* CPUs paused by MediaTek core_ctl (hotplug-independent scheduler pause). */
extern cpumask_t __cpu_pause_mask;

static inline bool rothko_pause_active(void)
{
#if NR_CPUS <= BITS_PER_LONG
	return unlikely(READ_ONCE(cpumask_bits(&__cpu_pause_mask)[0]) != 0);
#else
	return unlikely(!cpumask_empty(&__cpu_pause_mask));
#endif
}

static inline bool rothko_cpu_paused(int cpu)
{
	if ((unsigned int)cpu >= (unsigned int)nr_cpu_ids)
		return false;
	return unlikely(cpumask_test_cpu(cpu, &__cpu_pause_mask));
}

int rothko_sched_pause_init(void);
void rothko_sched_cpu_deactivate(int cpu);
void rothko_sched_drain_pending(int cpu);
int rothko_sched_avoid_paused_cpu(struct task_struct *p, int cpu);
int pause_cpus(struct cpumask *cpus);
int resume_cpus(struct cpumask *cpus);
int sched_pause_cpu(int cpu);
int sched_resume_cpu(int cpu);

#else /* !CONFIG_SMP */

static inline bool rothko_pause_active(void)
{
	return false;
}

static inline void rothko_sched_cpu_deactivate(int cpu) { }
static inline void rothko_sched_drain_pending(int cpu) { }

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
 * caller holds p->pi_lock with IRQs disabled, but does not hold the rq lock
 * (as at entry to rt_mutex_setprio()).
 */
void rothko_sched_set_fair_nice_fork(struct task_struct *p, int nice);
void rothko_sched_reweight_fair_nice(struct task_struct *p, int nice);

#endif /* _LINUX_ROTHKO_SCHED_H */
