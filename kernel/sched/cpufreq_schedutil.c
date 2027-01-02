// SPDX-License-Identifier: GPL-2.0
/*
 * CPUFreq governor based on scheduler-provided CPU utilization data.
 *
 * Copyright (C) 2016, Intel Corporation
 * Author: Rafael J. Wysocki <rafael.j.wysocki@intel.com>
 */
#include <linux/math64.h>
#include <linux/cpu.h>
#include <uapi/linux/sched/types.h>
#include <trace/hooks/sched.h>
#include "sched.h"

#define IOWAIT_BOOST_MIN		(SCHED_CAPACITY_SCALE / 8)
#define SUGOV_EXT_IOWAIT_BOOST_MIN	(SCHED_CAPACITY_SCALE / 16)
#define SUGOV_EXT_IOWAIT_BOOST_MAX	(SCHED_CAPACITY_SCALE / 4)
#define SUGOV_EXT_AM_WINDOW_NS		(4 * NSEC_PER_MSEC)
#define SUGOV_EXT_AM_TARGET_RATIO	819U
#define SUGOV_EXT_AM_FLOOR		SCHED_CAPACITY_SCALE
#define SUGOV_EXT_IDLE_DROP_MIN_US	1000U
#define SUGOV_EXT_AM_CEILING		1280U
#define SUGOV_EXT_AM_HISTORY		2U
#define SUGOV_EXT_AM_RAMP_UP_WINDOWS	2U
#define SUGOV_EXT_AM_IDLE_THRESH	64U
#define SUGOV_EXT_DEFAULT_UP_RATE_US	2000U
#define SUGOV_EXT_BLOCKED		BIT(1)
#define SUGOV_EXT_NR_GEARS		3U

#ifdef CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT
static unsigned int sugov_ext_target_margin[SUGOV_EXT_NR_GEARS] = {
	SUGOV_EXT_AM_CEILING, SUGOV_EXT_AM_CEILING, SUGOV_EXT_AM_CEILING
};
static unsigned int sugov_ext_target_margin_low[SUGOV_EXT_NR_GEARS] = {
	SUGOV_EXT_AM_CEILING, SUGOV_EXT_AM_CEILING, SUGOV_EXT_AM_CEILING
};
static unsigned long sugov_ext_turn_point_freq[SUGOV_EXT_NR_GEARS];

static inline unsigned int sugov_ext_gear_id(unsigned int cpu)
{
	if (cpu < 4)
		return 0;
	if (cpu < 7)
		return 1;
	return 2;
}

#endif

struct sugov_tunables {
	struct gov_attr_set	attr_set;
	unsigned int		rate_limit_us;
	unsigned int		up_rate_limit_us;
	unsigned int		down_rate_limit_us;
};

struct sugov_policy {
	struct cpufreq_policy	*policy;

	struct sugov_tunables	*tunables;
	struct list_head	tunables_hook;

	raw_spinlock_t		update_lock;
	u64			last_freq_update_time;
	s64			freq_update_delay_ns;
	unsigned int		next_freq;
	unsigned int		cached_raw_freq;
	bool			extended;
	unsigned int		am_margin;
	unsigned int		am_his[SUGOV_EXT_AM_HISTORY];
	unsigned int		am_his_idx;
	unsigned int		am_ramp_up;
	u64			am_last_update_ns;

	/* The next fields are only needed if fast switch cannot be used: */
	struct			irq_work irq_work;
	struct			kthread_work work;
	struct			mutex work_lock;
	struct			kthread_worker worker;
	struct task_struct	*thread;
	bool			work_in_progress;

	bool			limits_changed;
	bool			need_freq_update;
};

struct sugov_cpu {
	struct update_util_data	update_util;
	struct sugov_policy	*sg_policy;
	unsigned int		cpu;

	bool			iowait_boost_pending;
	unsigned int		iowait_boost;
	u64			last_update;

	unsigned long		util;
	unsigned long		bw_min;
	u64			am_last_wall_us;
	u64			am_last_idle_us;

	/* The field below is for single-CPU policies only: */
#ifdef CONFIG_NO_HZ_COMMON
	unsigned long		saved_idle_calls;
#endif
};

static DEFINE_PER_CPU(struct sugov_cpu, sugov_cpu);
static struct cpufreq_governor sugov_ext_gov;

#ifdef CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT
/* Blocked-load maintenance runs under the target rq lock, even for remote updates. */
void cpufreq_update_blocked_util(struct rq *rq)
{
	int cpu = cpu_of(rq);
	struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);
	struct update_util_data *hook;
	unsigned int flags = 0;

	hook = rcu_dereference_sched(per_cpu(cpufreq_update_util_data, cpu));
	if (!hook)
		return;
	if (hook == &sg_cpu->update_util && sg_cpu->sg_policy->extended)
		flags = SUGOV_EXT_BLOCKED;
	hook->func(hook, rq_clock(rq), flags);
}

void sugov_ext_idle_transition(struct rq *rq, bool entering)
{
	int cpu = cpu_of(rq);
	struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);
	struct update_util_data *hook;

	hook = rcu_dereference_sched(per_cpu(cpufreq_update_util_data, cpu));
	if (hook == &sg_cpu->update_util && sg_cpu->sg_policy->extended) {
		struct sugov_policy *sg_policy = sg_cpu->sg_policy;
		u64 now = rq_clock(rq);

		if (entering) {
			unsigned int min_idle_us;
			s64 delta_ns;

			/* Debounce idle drop for all clusters including single-CPU policy (CPU7). */
			min_idle_us = max_t(unsigned int,
					    READ_ONCE(sg_policy->tunables->down_rate_limit_us),
					    SUGOV_EXT_IDLE_DROP_MIN_US);
			delta_ns = now - sg_policy->last_freq_update_time;
			if (delta_ns < (s64)min_idle_us * NSEC_PER_USEC)
				return;
		}
		hook->func(hook, now, entering ? SUGOV_EXT_BLOCKED : 0);
	}
}
#endif

/************************ Governor internals ***********************/

static void sugov_update_rate_limit_us(struct sugov_policy *sg_policy)
{
	/*
	 * Cast rate_limit_us before multiplication to force 64-bit arithmetic.
	 * Otherwise, on 32-bit platforms, both operands are converted to
	 * 32-bit unsigned long and the multiplication may overflow.
	 */
	sg_policy->freq_update_delay_ns =
		(s64)sg_policy->tunables->rate_limit_us * NSEC_PER_USEC;
}

static void sugov_update_rate_limit_us_sync(struct sugov_policy *sg_policy)
{
	/*
	 * Serialize with rate_limit_us_store() to prevent this path from using
	 * a stale rate limit tunable value to set the limit for the given
	 * policy.
	 */
	guard(mutex)(&sg_policy->tunables->attr_set.update_lock);

	sugov_update_rate_limit_us(sg_policy);
}

static bool sugov_should_update_freq(struct sugov_policy *sg_policy, u64 time)
{
	s64 delta_ns;

	/*
	 * Since cpufreq_update_util() is called with rq->lock held for
	 * the @target_cpu, our per-CPU data is fully serialized.
	 *
	 * However, drivers cannot in general deal with cross-CPU
	 * requests, so while get_next_freq() will work, our
	 * sugov_update_commit() call may not for the fast switching platforms.
	 *
	 * Hence stop here for remote requests if they aren't supported
	 * by the hardware, as calculating the frequency is pointless if
	 * we cannot in fact act on it.
	 *
	 * This is needed on the slow switching platforms too to prevent CPUs
	 * going offline from leaving stale IRQ work items behind.
	 */
	if (!cpufreq_this_cpu_can_update(sg_policy->policy))
		return false;

	if (unlikely(READ_ONCE(sg_policy->limits_changed))) {
		WRITE_ONCE(sg_policy->limits_changed, false);
		sg_policy->need_freq_update = true;

		/*
		 * The above limits_changed update must occur before the reads
		 * of policy limits in cpufreq_driver_resolve_freq() or a policy
		 * limits update might be missed, so use a memory barrier to
		 * ensure it.
		 *
		 * This pairs with the write memory barrier in sugov_limits().
		 */
		smp_mb();

		return true;
	} else if (sg_policy->need_freq_update) {
		/* ignore_dl_rate_limit() wants a new frequency to be found. */
		return true;
	}

	delta_ns = time - sg_policy->last_freq_update_time;

	if (sg_policy->extended) {
		struct sugov_tunables *tunables = sg_policy->tunables;
		unsigned int up_rate = READ_ONCE(tunables->up_rate_limit_us);
		unsigned int down_rate = READ_ONCE(tunables->down_rate_limit_us);

		return delta_ns >= (s64)min(up_rate, down_rate) * NSEC_PER_USEC;
	}

	return delta_ns >= sg_policy->freq_update_delay_ns;
}

static bool sugov_ext_rate_limited(struct sugov_policy *sg_policy, u64 time,
				  unsigned int next_freq)
{
	struct sugov_tunables *tunables = sg_policy->tunables;
	s64 delta_ns = time - sg_policy->last_freq_update_time;
	unsigned int rate_us;

	rate_us = next_freq > sg_policy->next_freq ?
		  READ_ONCE(tunables->up_rate_limit_us) :
		  READ_ONCE(tunables->down_rate_limit_us);
	return delta_ns < (s64)rate_us * NSEC_PER_USEC;
}

static bool sugov_update_next_freq(struct sugov_policy *sg_policy, u64 time,
				   unsigned int next_freq)
{
	if (sg_policy->extended && !sg_policy->need_freq_update &&
	    sugov_ext_rate_limited(sg_policy, time, next_freq))
		return false;

	if (sg_policy->need_freq_update) {
		sg_policy->need_freq_update = false;
		/*
		 * The policy limits have changed, but if the return value of
		 * cpufreq_driver_resolve_freq() after applying the new limits
		 * is still equal to the previously selected frequency, the
		 * driver callback need not be invoked unless the driver
		 * specifically wants that to happen on every update of the
		 * policy limits.
		 */
		if (sg_policy->next_freq == next_freq &&
		    !cpufreq_driver_test_flags(CPUFREQ_NEED_UPDATE_LIMITS))
			return false;
	} else if (sg_policy->next_freq == next_freq) {
		return false;
	}

	sg_policy->next_freq = next_freq;
	sg_policy->last_freq_update_time = time;

	return true;
}

static void sugov_deferred_update(struct sugov_policy *sg_policy)
{
	if (!sg_policy->work_in_progress) {
		sg_policy->work_in_progress = true;
		irq_work_queue(&sg_policy->irq_work);
	}
}

/**
 * get_capacity_ref_freq - get the reference frequency that has been used to
 * correlate frequency and compute capacity for a given cpufreq policy. We use
 * the CPU managing it for the arch_scale_freq_ref() call in the function.
 * @policy: the cpufreq policy of the CPU in question.
 *
 * Return: the reference CPU frequency to compute a capacity.
 */
static __always_inline
unsigned long get_capacity_ref_freq(struct cpufreq_policy *policy)
{
	unsigned int freq = arch_scale_freq_ref(policy->cpu);

	if (freq)
		return freq;

	if (arch_scale_freq_invariant())
		return policy->cpuinfo.max_freq;

	/*
	 * Apply a 25% margin so that we select a higher frequency than
	 * the current one before the CPU is fully busy:
	 */
	return policy->cur + (policy->cur >> 2);
}

/**
 * get_next_freq - Compute a new frequency for a given cpufreq policy.
 * @sg_policy: schedutil policy object to compute the new frequency for.
 * @util: Current CPU utilization.
 * @max: CPU capacity.
 *
 * If the utilization is frequency-invariant, choose the new frequency to be
 * proportional to it, that is
 *
 * next_freq = C * max_freq * util / max
 *
 * Otherwise, approximate the would-be frequency-invariant utilization by
 * util_raw * (curr_freq / max_freq) which leads to
 *
 * next_freq = C * curr_freq * util_raw / max
 *
 * Take C = 1.25 for the frequency tipping point at (util / max) = 0.8.
 *
 * The lowest driver-supported frequency which is equal or greater than the raw
 * next_freq (as calculated above) is returned, subject to policy min/max and
 * cpufreq driver limitations.
 */
static unsigned int get_next_freq(struct sugov_policy *sg_policy,
				  unsigned long util, unsigned long max,
				  unsigned long floor, unsigned int flags)
{
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned int freq;
	unsigned long next_freq = 0;

	freq = get_capacity_ref_freq(policy);
	trace_android_vh_map_util_freq(util, freq, max, &next_freq, policy,
			&sg_policy->need_freq_update);
	if (sg_policy->extended) {
		if (!next_freq) {
			freq = policy->cpuinfo.max_freq;
			next_freq = map_util_freq(util, freq, max);
			/* Decaying blocked load does not enqueue new work. */
			if ((flags & SUGOV_EXT_BLOCKED) && sg_policy->next_freq &&
			    next_freq > sg_policy->next_freq && !scx_enabled())
				next_freq = max_t(unsigned long, sg_policy->next_freq,
						  map_util_freq(floor, freq, max));
		}

		return cpufreq_driver_resolve_freq_relation(policy, next_freq,
							    CPUFREQ_RELATION_L);
	}

	if (next_freq)
		freq = next_freq;
	else
		freq = map_util_freq(util, freq, max);

	if (freq == sg_policy->cached_raw_freq && !sg_policy->need_freq_update)
		return sg_policy->next_freq;

	sg_policy->cached_raw_freq = freq;
	return cpufreq_driver_resolve_freq(policy, freq);
}

unsigned long sugov_effective_cpu_perf(int cpu, unsigned long actual,
				 unsigned long min,
				 unsigned long max)
{
	/* Add dvfs headroom to actual utilization */
	actual = map_util_perf(actual);
	/* Actually we don't need to target the max performance */
	if (actual < max)
		max = actual;

	/*
	 * Ensure at least minimum performance while providing more compute
	 * capacity when possible.
	 */
	return max(min, max);
}

static void sugov_ext_update_adaptive_margin(struct sugov_policy *sg_policy,
					     u64 time)
{
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned int max_active = 0, margin, next_margin, j;
	u64 busiest_idle_us = 0;
	bool seeded = sg_policy->am_last_update_ns != 0;
	bool sampled = false;

	if (seeded && (s64)(time - sg_policy->am_last_update_ns) <
	    SUGOV_EXT_AM_WINDOW_NS)
		return;

	sg_policy->am_last_update_ns = time;

	for_each_cpu(j, policy->cpus) {
		struct sugov_cpu *j_sg_cpu = &per_cpu(sugov_cpu, j);
		u64 wall_us, idle_us, delta_wall, delta_idle;
		unsigned int active;

		/* Count I/O sleep as idle here; I/O wakeups have their own boost. */
		idle_us = get_cpu_idle_time(j, &wall_us, 0);
		if (!seeded || !j_sg_cpu->am_last_wall_us ||
		    wall_us <= j_sg_cpu->am_last_wall_us ||
		    idle_us < j_sg_cpu->am_last_idle_us) {
			j_sg_cpu->am_last_wall_us = wall_us;
			j_sg_cpu->am_last_idle_us = idle_us;
			continue;
		}

		delta_wall = wall_us - j_sg_cpu->am_last_wall_us;
		delta_idle = idle_us - j_sg_cpu->am_last_idle_us;
		j_sg_cpu->am_last_wall_us = wall_us;
		j_sg_cpu->am_last_idle_us = idle_us;
		sampled = true;

		if (delta_idle >= delta_wall) {
			active = 0;
		} else {
			u64 busy = delta_wall - delta_idle;

			active = min_t(u64, SCHED_CAPACITY_SCALE,
				       div64_u64(busy * SCHED_CAPACITY_SCALE,
						 delta_wall));
		}
		if (active > max_active) {
			max_active = active;
			busiest_idle_us = min(delta_idle, delta_wall);
		}
	}

	if (!sampled)
		return;

	/*
	 * Stay at 1.0x while idle without arming ramp-up on tiny heartbeats.
	 * A real wakeup after sleeping > 4ms with active load (> 6.25%) will
	 * trigger busiest_idle_us > 4000us below, matching stock MT6989 6.1
	 * update_active_ratio_gear().
	 */
	if (max_active <= SUGOV_EXT_AM_IDLE_THRESH) {
		sg_policy->am_ramp_up = 0;
		sg_policy->am_his[0] = SUGOV_EXT_AM_FLOOR;
		sg_policy->am_his[1] = SUGOV_EXT_AM_FLOOR;
		sg_policy->am_margin = SUGOV_EXT_AM_FLOOR;
		return;
	}

	/*
	 * Match stock MT6989 6.1 update_active_ratio_gear() + update_adaptive_margin():
	 * after busiest CPU idle > 4ms, give 1280 (1.25x) for 2 windows WITHOUT
	 * overwriting am_his[0..1], so the 3rd window drops back immediately if
	 * load is light instead of staying pinned at 1280 for a 3rd window (12ms).
	 */
	if (busiest_idle_us > (SUGOV_EXT_AM_WINDOW_NS / NSEC_PER_USEC))
		sg_policy->am_ramp_up = SUGOV_EXT_AM_RAMP_UP_WINDOWS;

	if (sg_policy->am_ramp_up) {
		sg_policy->am_ramp_up--;
		sg_policy->am_margin = SUGOV_EXT_AM_CEILING;
		return;
	}

	{
		unsigned int ratio = (max_active << SCHED_CAPACITY_SHIFT) /
				     SUGOV_EXT_AM_TARGET_RATIO;

		next_margin = (sg_policy->am_margin * ratio) >>
			      SCHED_CAPACITY_SHIFT;
		next_margin = clamp(next_margin, SUGOV_EXT_AM_FLOOR,
				    SUGOV_EXT_AM_CEILING);
	}

	sg_policy->am_his_idx = (sg_policy->am_his_idx + 1) %
				SUGOV_EXT_AM_HISTORY;
	sg_policy->am_his[sg_policy->am_his_idx] = next_margin;

	margin = sg_policy->am_his[0];
	for (j = 1; j < SUGOV_EXT_AM_HISTORY; j++)
		if (sg_policy->am_his[j] > margin)
			margin = sg_policy->am_his[j];

	sg_policy->am_margin = margin;
}

#ifdef CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT
static inline unsigned long sugov_ext_apply_margin(struct sugov_policy *sg_policy,
						   unsigned long util)
{
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned int gear = sugov_ext_gear_id(policy->cpu);
	unsigned long tp_freq = READ_ONCE(sugov_ext_turn_point_freq[gear]);
	unsigned int am = sg_policy->am_margin;
	unsigned int m_high = min_t(unsigned int, am,
				    READ_ONCE(sugov_ext_target_margin[gear]));

	/*
	 * Respect adaptive margin (am_margin: 1.0x when idle/light, 1.25x under
	 * active load) even when userspace sets sched_turn_point_freq, so light
	 * UI/monitor wakeups do not suffer permanent +25% frequency inflation.
	 */
	if (tp_freq && policy->cpuinfo.max_freq) {
		unsigned long max_cap = arch_scale_cpu_capacity(policy->cpu);
		unsigned long tp_util = div_u64((u64)tp_freq * max_cap,
						policy->cpuinfo.max_freq);
		unsigned long scaled_util = (util * am) >> SCHED_CAPACITY_SHIFT;
		unsigned int m_low = min_t(unsigned int, am,
					   READ_ONCE(sugov_ext_target_margin_low[gear]));

		if (scaled_util > tp_util)
			return max(tp_util, (util * m_high) >> SCHED_CAPACITY_SHIFT);
		if (scaled_util < tp_util)
			return min(tp_util, (util * m_low) >> SCHED_CAPACITY_SHIFT);
		return tp_util;
	}

	return (util * m_high) >> SCHED_CAPACITY_SHIFT;
}
#endif

static void sugov_get_util(struct sugov_cpu *sg_cpu, unsigned long boost,
			   unsigned int flags)
{
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	unsigned long min, max, util = scx_cpuperf_target(sg_cpu->cpu);
	struct rq *rq = cpu_rq(sg_cpu->cpu);
	bool blocked = flags & SUGOV_EXT_BLOCKED;
	bool idle = sg_policy->extended &&
		    idle_rq(rq) && !util && !(flags & SCHED_CPUFREQ_IOWAIT);

	if (!scx_switched_all()) {
		if (!sg_policy->extended)
			util += cpu_util_cfs_boost(sg_cpu->cpu);
		else if (!idle && (!blocked || READ_ONCE(rq->cfs.h_nr_runnable)))
			util += cpu_util_cfs(sg_cpu->cpu);
	}
	util = effective_cpu_util(sg_cpu->cpu, util, &min, &max);
	sg_cpu->bw_min = min;
	if (sg_policy->extended) {
#ifdef CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT
		unsigned long actual = sugov_ext_apply_margin(sg_policy, util);
#else
		unsigned long actual = (util * sg_policy->am_margin) >>
				       SCHED_CAPACITY_SHIFT;
#endif

		/* An empty rq still owes IRQ and reserved DL capacity. */
		if (idle) {
			sg_cpu->util = min;
			return;
		}
		actual = max(actual, boost);
		if (actual < max)
			max = actual;
		sg_cpu->util = max(min, max);
		return;
	}

	util = max(util, boost);
	sg_cpu->util = sugov_effective_cpu_perf(sg_cpu->cpu, util, min, max);
}

/**
 * sugov_iowait_reset() - Reset the IO boost status of a CPU.
 * @sg_cpu: the sugov data for the CPU to boost
 * @time: the update time from the caller
 * @set_iowait_boost: true if an IO boost has been requested
 *
 * The IO wait boost of a task is disabled after a tick since the last update
 * of a CPU. If a new IO wait boost is requested after more then a tick, then
 * we enable the boost starting from IOWAIT_BOOST_MIN, which improves energy
 * efficiency by ignoring sporadic wakeups from IO.
 */
static inline unsigned int sugov_iowait_min(struct sugov_cpu *sg_cpu)
{
	return sg_cpu->sg_policy->extended ?
	       SUGOV_EXT_IOWAIT_BOOST_MIN : IOWAIT_BOOST_MIN;
}

static inline unsigned int sugov_iowait_max(struct sugov_cpu *sg_cpu)
{
	return sg_cpu->sg_policy->extended ?
	       SUGOV_EXT_IOWAIT_BOOST_MAX : SCHED_CAPACITY_SCALE;
}

static bool sugov_iowait_reset(struct sugov_cpu *sg_cpu, u64 time,
			       bool set_iowait_boost)
{
	s64 delta_ns = time - sg_cpu->last_update;

	/* Reset boost only if a tick has elapsed since last request */
	if (delta_ns <= TICK_NSEC)
		return false;

	sg_cpu->iowait_boost = set_iowait_boost ? sugov_iowait_min(sg_cpu) : 0;
	sg_cpu->iowait_boost_pending = set_iowait_boost;

	return true;
}

/**
 * sugov_iowait_boost() - Updates the IO boost status of a CPU.
 * @sg_cpu: the sugov data for the CPU to boost
 * @time: the update time from the caller
 * @flags: SCHED_CPUFREQ_IOWAIT if the task is waking up after an IO wait
 *
 * Each time a task wakes up after an IO operation, the CPU utilization can be
 * boosted to a certain utilization which doubles at each "frequent and
 * successive" wakeup from IO, ranging from IOWAIT_BOOST_MIN to the utilization
 * of the maximum OPP.
 *
 * To keep doubling, an IO boost has to be requested at least once per tick,
 * otherwise we restart from the utilization of the minimum OPP.
 */
static void sugov_iowait_boost(struct sugov_cpu *sg_cpu, u64 time,
			       unsigned int flags)
{
	bool set_iowait_boost = flags & SCHED_CPUFREQ_IOWAIT;

	/* Reset boost if the CPU appears to have been idle enough */
	if (sg_cpu->iowait_boost &&
	    sugov_iowait_reset(sg_cpu, time, set_iowait_boost))
		return;

	/* Boost only tasks waking up after IO */
	if (!set_iowait_boost)
		return;

	/* Ensure boost doubles only one time at each request */
	if (sg_cpu->iowait_boost_pending)
		return;
	sg_cpu->iowait_boost_pending = true;

	/* Double the boost at each request */
	if (sg_cpu->iowait_boost) {
		sg_cpu->iowait_boost =
			min_t(unsigned int, sg_cpu->iowait_boost << 1,
			      sugov_iowait_max(sg_cpu));
		return;
	}

	/* First wakeup after IO: start with minimum boost */
	sg_cpu->iowait_boost = sugov_iowait_min(sg_cpu);
}

/**
 * sugov_iowait_apply() - Apply the IO boost to a CPU.
 * @sg_cpu: the sugov data for the cpu to boost
 * @time: the update time from the caller
 * @max_cap: the max CPU capacity
 *
 * A CPU running a task which woken up after an IO operation can have its
 * utilization boosted to speed up the completion of those IO operations.
 * The IO boost value is increased each time a task wakes up from IO, in
 * sugov_iowait_boost(), and it's instead decreased by this function,
 * each time an increase has not been requested (!iowait_boost_pending).
 *
 * A CPU which also appears to have been idle for at least one tick has also
 * its IO boost utilization reset.
 *
 * This mechanism is designed to boost high frequently IO waiting tasks, while
 * being more conservative on tasks which does sporadic IO operations.
 */
static unsigned long sugov_iowait_apply(struct sugov_cpu *sg_cpu, u64 time,
			       unsigned long max_cap)
{
	/* No boost currently required */
	if (!sg_cpu->iowait_boost)
		return 0;

	/* Reset boost if the CPU appears to have been idle enough */
	if (sugov_iowait_reset(sg_cpu, time, false))
		return 0;

	if (!sg_cpu->iowait_boost_pending) {
		/*
		 * No boost pending; reduce the boost value.
		 */
		sg_cpu->iowait_boost >>= 1;
		if (sg_cpu->iowait_boost < sugov_iowait_min(sg_cpu)) {
			sg_cpu->iowait_boost = 0;
			return 0;
		}
	}

	sg_cpu->iowait_boost_pending = false;

	/*
	 * sg_cpu->util is already in capacity scale; convert iowait_boost
	 * into the same scale so we can compare.
	 */
	return (sg_cpu->iowait_boost * max_cap) >> SCHED_CAPACITY_SHIFT;
}

#ifdef CONFIG_NO_HZ_COMMON
static bool sugov_hold_freq(struct sugov_cpu *sg_cpu)
{
	unsigned long idle_calls;
	bool ret;

	/*
	 * The heuristics in this function is for the fair class. For SCX, the
	 * performance target comes directly from the BPF scheduler. Let's just
	 * follow it.
	 */
	if (scx_switched_all())
		return false;

	/* if capped by uclamp_max, always update to be in compliance */
	if (uclamp_rq_is_capped(cpu_rq(sg_cpu->cpu)))
		return false;

	/*
	 * Maintain the frequency if the CPU has not been idle recently, as
	 * reduction is likely to be premature.
	 */
	idle_calls = tick_nohz_get_idle_calls_cpu(sg_cpu->cpu);
	ret = idle_calls == sg_cpu->saved_idle_calls;

	sg_cpu->saved_idle_calls = idle_calls;
	return ret;
}
#else /* !CONFIG_NO_HZ_COMMON: */
static inline bool sugov_hold_freq(struct sugov_cpu *sg_cpu) { return false; }
#endif /* !CONFIG_NO_HZ_COMMON */

/*
 * Make sugov_should_update_freq() ignore the rate limit when DL
 * has increased the utilization.
 */
static inline void ignore_dl_rate_limit(struct sugov_cpu *sg_cpu)
{
	if (cpu_bw_dl(cpu_rq(sg_cpu->cpu)) > sg_cpu->bw_min)
		sg_cpu->sg_policy->need_freq_update = true;
}

static inline bool sugov_update_single_common(struct sugov_cpu *sg_cpu,
					      u64 time, unsigned long max_cap,
					      unsigned int flags)
{
	unsigned long boost;

	sugov_iowait_boost(sg_cpu, time, flags);
	sg_cpu->last_update = time;

	ignore_dl_rate_limit(sg_cpu);

	if (!sugov_should_update_freq(sg_cpu->sg_policy, time))
		return false;

	if (sg_cpu->sg_policy->extended)
		sugov_ext_update_adaptive_margin(sg_cpu->sg_policy, time);

	boost = sugov_iowait_apply(sg_cpu, time, max_cap);
	sugov_get_util(sg_cpu, boost, flags);

	return true;
}

static void sugov_update_single_freq(struct update_util_data *hook, u64 time,
				     unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	unsigned int cached_freq = sg_policy->cached_raw_freq;
	unsigned long max_cap;
	unsigned int next_f;

	max_cap = arch_scale_cpu_capacity(sg_cpu->cpu);

	if (!sugov_update_single_common(sg_cpu, time, max_cap, flags))
		return;

	next_f = get_next_freq(sg_policy, sg_cpu->util, max_cap,
			       sg_cpu->bw_min, flags);

	if (!sg_policy->extended && sugov_hold_freq(sg_cpu) &&
	    next_f < sg_policy->next_freq &&
	    !sg_policy->need_freq_update) {
		next_f = sg_policy->next_freq;

		/* Restore cached freq as next_freq has changed */
		sg_policy->cached_raw_freq = cached_freq;
	}

	if (!sugov_update_next_freq(sg_policy, time, next_f))
		return;

	/*
	 * This code runs under rq->lock for the target CPU, so it won't run
	 * concurrently on two different CPUs for the same target and it is not
	 * necessary to acquire the lock in the fast switch case.
	 */
	if (sg_policy->policy->fast_switch_enabled) {
		cpufreq_driver_fast_switch(sg_policy->policy, next_f);
	} else {
		raw_spin_lock(&sg_policy->update_lock);
		sugov_deferred_update(sg_policy);
		raw_spin_unlock(&sg_policy->update_lock);
	}
}

static void sugov_update_single_perf(struct update_util_data *hook, u64 time,
				     unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	unsigned long prev_util = sg_cpu->util;
	unsigned long max_cap;

	/*
	 * Fall back to the "frequency" path if frequency invariance is not
	 * supported, because the direct mapping between the utilization and
	 * the performance levels depends on the frequency invariance.
	 */
	if (!arch_scale_freq_invariant()) {
		sugov_update_single_freq(hook, time, flags);
		return;
	}

	max_cap = arch_scale_cpu_capacity(sg_cpu->cpu);

	if (!sugov_update_single_common(sg_cpu, time, max_cap, flags))
		return;

	if (sugov_hold_freq(sg_cpu) && sg_cpu->util < prev_util)
		sg_cpu->util = prev_util;

	cpufreq_driver_adjust_perf(sg_cpu->cpu, sg_cpu->bw_min,
				   sg_cpu->util, max_cap);

	sg_cpu->sg_policy->need_freq_update = false;
	sg_cpu->sg_policy->last_freq_update_time = time;
}

static unsigned int sugov_next_freq_shared(struct sugov_cpu *sg_cpu, u64 time,
					   unsigned int flags)
{
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned long util = 0, sibling_util = 0, floor = 0, max_cap;
	unsigned int j;

	max_cap = arch_scale_cpu_capacity(sg_cpu->cpu);

	if (sg_policy->extended)
		sugov_ext_update_adaptive_margin(sg_policy, time);

	for_each_cpu(j, policy->cpus) {
		struct sugov_cpu *j_sg_cpu = &per_cpu(sugov_cpu, j);
		unsigned long boost;
		/* Always decay per-CPU iowait boost even for idle siblings (stock parity). */
		boost = sugov_iowait_apply(j_sg_cpu, time, max_cap);

		/* Match stock MT6989 6.1 ignore_idle_ctrl: immediately ignore idle sibling CPUs. */
		if (sg_policy->extended && j != sg_cpu->cpu &&
		    available_idle_cpu(j))
			continue;

		sugov_get_util(j_sg_cpu, boost, j == sg_cpu->cpu ? flags : 0);

		if (j != sg_cpu->cpu)
			sibling_util = max(j_sg_cpu->util, sibling_util);
		util = max(j_sg_cpu->util, util);
		floor = max(j_sg_cpu->bw_min, floor);
	}

	/*
	 * A sibling entering idle or decaying blocked load must not clamp
	 * frequency ramp-up driven by an active sibling in the same cluster.
	 */
	if ((flags & SUGOV_EXT_BLOCKED) && sibling_util && sibling_util >= util)
		flags &= ~SUGOV_EXT_BLOCKED;

	return get_next_freq(sg_policy, util, max_cap, floor, flags);
}

static void
sugov_update_shared(struct update_util_data *hook, u64 time, unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	unsigned int next_f;

	raw_spin_lock(&sg_policy->update_lock);

	sugov_iowait_boost(sg_cpu, time, flags);
	sg_cpu->last_update = time;

	ignore_dl_rate_limit(sg_cpu);

	if (sugov_should_update_freq(sg_policy, time)) {
		next_f = sugov_next_freq_shared(sg_cpu, time, flags);

		if (!sugov_update_next_freq(sg_policy, time, next_f))
			goto unlock;

		if (sg_policy->policy->fast_switch_enabled)
			cpufreq_driver_fast_switch(sg_policy->policy, next_f);
		else
			sugov_deferred_update(sg_policy);
	}
unlock:
	raw_spin_unlock(&sg_policy->update_lock);
}

static void sugov_work(struct kthread_work *work)
{
	struct sugov_policy *sg_policy = container_of(work, struct sugov_policy, work);
	unsigned int freq;
	unsigned long flags;

	/*
	 * Hold sg_policy->update_lock shortly to handle the case where:
	 * in case sg_policy->next_freq is read here, and then updated by
	 * sugov_deferred_update() just before work_in_progress is set to false
	 * here, we may miss queueing the new update.
	 *
	 * Note: If a work was queued after the update_lock is released,
	 * sugov_work() will just be called again by kthread_work code; and the
	 * request will be proceed before the sugov thread sleeps.
	 */
	raw_spin_lock_irqsave(&sg_policy->update_lock, flags);
	freq = sg_policy->next_freq;
	sg_policy->work_in_progress = false;
	raw_spin_unlock_irqrestore(&sg_policy->update_lock, flags);

	mutex_lock(&sg_policy->work_lock);
	__cpufreq_driver_target(sg_policy->policy, freq, CPUFREQ_RELATION_L);
	mutex_unlock(&sg_policy->work_lock);
}

static void sugov_irq_work(struct irq_work *irq_work)
{
	struct sugov_policy *sg_policy;

	sg_policy = container_of(irq_work, struct sugov_policy, irq_work);

	kthread_queue_work(&sg_policy->worker, &sg_policy->work);
}

/************************** sysfs interface ************************/

static struct sugov_tunables *global_tunables[2];
static DEFINE_MUTEX(global_tunables_lock);

static inline struct sugov_tunables *to_sugov_tunables(struct gov_attr_set *attr_set)
{
	return container_of(attr_set, struct sugov_tunables, attr_set);
}

static ssize_t rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);

	return sprintf(buf, "%u\n", tunables->rate_limit_us);
}

static ssize_t
rate_limit_us_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);
	struct sugov_policy *sg_policy;
	unsigned int rate_limit_us;

	if (kstrtouint(buf, 10, &rate_limit_us))
		return -EINVAL;

	tunables->rate_limit_us = rate_limit_us;

	list_for_each_entry(sg_policy, &attr_set->policy_list, tunables_hook)
		sugov_update_rate_limit_us(sg_policy);

	return count;
}

static struct governor_attr rate_limit_us = __ATTR_RW(rate_limit_us);

static struct attribute *sugov_attrs[] = {
	&rate_limit_us.attr,
	NULL
};
ATTRIBUTE_GROUPS(sugov);

static ssize_t up_rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	return sysfs_emit(buf, "%u\n",
			  READ_ONCE(to_sugov_tunables(attr_set)->up_rate_limit_us));
}

static ssize_t up_rate_limit_us_store(struct gov_attr_set *attr_set,
				     const char *buf, size_t count)
{
	unsigned int rate_us;
	int ret = kstrtouint(buf, 10, &rate_us);

	if (ret)
		return ret;

	WRITE_ONCE(to_sugov_tunables(attr_set)->up_rate_limit_us, rate_us);
	return count;
}

static ssize_t down_rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	return sysfs_emit(buf, "%u\n",
			  READ_ONCE(to_sugov_tunables(attr_set)->down_rate_limit_us));
}

static ssize_t down_rate_limit_us_store(struct gov_attr_set *attr_set,
				       const char *buf, size_t count)
{
	unsigned int rate_us;
	int ret = kstrtouint(buf, 10, &rate_us);

	if (ret)
		return ret;

	WRITE_ONCE(to_sugov_tunables(attr_set)->down_rate_limit_us, rate_us);
	return count;
}

static struct governor_attr up_rate_limit_us = __ATTR_RW(up_rate_limit_us);
static struct governor_attr down_rate_limit_us = __ATTR_RW(down_rate_limit_us);

static struct attribute *sugov_ext_attrs[] = {
	&up_rate_limit_us.attr,
	&down_rate_limit_us.attr,
	NULL
};
ATTRIBUTE_GROUPS(sugov_ext);

static void sugov_tunables_free(struct kobject *kobj)
{
	struct gov_attr_set *attr_set = to_gov_attr_set(kobj);

	kfree(to_sugov_tunables(attr_set));
}

static const struct kobj_type sugov_tunables_ktype = {
	.default_groups = sugov_groups,
	.sysfs_ops = &governor_sysfs_ops,
	.release = &sugov_tunables_free,
};

/********************** cpufreq governor interface *********************/

static const struct kobj_type sugov_ext_tunables_ktype = {
	.default_groups = sugov_ext_groups,
	.sysfs_ops = &governor_sysfs_ops,
	.release = &sugov_tunables_free,
};

static struct sugov_policy *sugov_policy_alloc(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy;

	sg_policy = kzalloc(sizeof(*sg_policy), GFP_KERNEL);
	if (!sg_policy)
		return NULL;

	sg_policy->policy = policy;
	raw_spin_lock_init(&sg_policy->update_lock);
	return sg_policy;
}

static void sugov_policy_free(struct sugov_policy *sg_policy)
{
	kfree(sg_policy);
}

static int sugov_kthread_create(struct sugov_policy *sg_policy)
{
	struct task_struct *thread;
	struct sched_attr attr = {
		.size		= sizeof(struct sched_attr),
		.sched_policy	= SCHED_DEADLINE,
		.sched_flags	= SCHED_FLAG_SUGOV,
		.sched_nice	= 0,
		.sched_priority	= 0,
		/*
		 * Fake (unused) bandwidth; workaround to "fix"
		 * priority inheritance.
		 */
		.sched_runtime	= NSEC_PER_MSEC,
		.sched_deadline = 10 * NSEC_PER_MSEC,
		.sched_period	= 10 * NSEC_PER_MSEC,
	};
	struct cpufreq_policy *policy = sg_policy->policy;
	int ret;

	/* kthread only required for slow path */
	if (policy->fast_switch_enabled)
		return 0;

	kthread_init_work(&sg_policy->work, sugov_work);
	kthread_init_worker(&sg_policy->worker);
	thread = kthread_create(kthread_worker_fn, &sg_policy->worker,
				"sugov:%d",
				cpumask_first(policy->related_cpus));
	if (IS_ERR(thread)) {
		pr_err("failed to create sugov thread: %ld\n", PTR_ERR(thread));
		return PTR_ERR(thread);
	}

	ret = sched_setattr_nocheck(thread, &attr);
	if (ret) {
		kthread_stop(thread);
		pr_warn("%s: failed to set SCHED_DEADLINE\n", __func__);
		return ret;
	}

	sg_policy->thread = thread;
	if (policy->dvfs_possible_from_any_cpu)
		set_cpus_allowed_ptr(thread, policy->related_cpus);
	else
		kthread_bind_mask(thread, policy->related_cpus);

	init_irq_work(&sg_policy->irq_work, sugov_irq_work);
	mutex_init(&sg_policy->work_lock);

	wake_up_process(thread);

	return 0;
}

static void sugov_kthread_stop(struct sugov_policy *sg_policy)
{
	/* kthread only required for slow path */
	if (sg_policy->policy->fast_switch_enabled)
		return;

	kthread_flush_worker(&sg_policy->worker);
	kthread_stop(sg_policy->thread);
	mutex_destroy(&sg_policy->work_lock);
}

static struct sugov_tunables *sugov_tunables_alloc(struct sugov_policy *sg_policy)
{
	struct sugov_tunables *tunables;

	tunables = kzalloc(sizeof(*tunables), GFP_KERNEL);
	if (tunables) {
		gov_attr_set_init(&tunables->attr_set, &sg_policy->tunables_hook);
		if (!have_governor_per_policy())
			global_tunables[sg_policy->extended] = tunables;
	}
	return tunables;
}

static void sugov_clear_global_tunables(struct sugov_policy *sg_policy)
{
	if (!have_governor_per_policy())
		global_tunables[sg_policy->extended] = NULL;
}

static int sugov_init(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy;
	struct sugov_tunables *tunables;
	int ret = 0;

	/* State should be equivalent to EXIT */
	if (policy->governor_data)
		return -EBUSY;

	cpufreq_enable_fast_switch(policy);

	sg_policy = sugov_policy_alloc(policy);
	if (!sg_policy) {
		ret = -ENOMEM;
		goto disable_fast_switch;
	}

	ret = sugov_kthread_create(sg_policy);
	if (ret)
		goto free_sg_policy;

	sg_policy->extended = IS_ENABLED(CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT) &&
			      policy->governor == &sugov_ext_gov;

	mutex_lock(&global_tunables_lock);

	tunables = global_tunables[sg_policy->extended];
	if (tunables) {
		if (WARN_ON(have_governor_per_policy())) {
			ret = -EINVAL;
			goto stop_kthread;
		}
		policy->governor_data = sg_policy;
		sg_policy->tunables = tunables;

		gov_attr_set_get(&tunables->attr_set, &sg_policy->tunables_hook);
		goto out;
	}

	tunables = sugov_tunables_alloc(sg_policy);
	if (!tunables) {
		ret = -ENOMEM;
		goto stop_kthread;
	}

	tunables->rate_limit_us = cpufreq_policy_transition_delay_us(policy);
	tunables->up_rate_limit_us = sg_policy->extended ?
		max(tunables->rate_limit_us, SUGOV_EXT_DEFAULT_UP_RATE_US) :
		tunables->rate_limit_us;
	tunables->down_rate_limit_us = tunables->rate_limit_us;

	policy->governor_data = sg_policy;
	sg_policy->tunables = tunables;

	ret = kobject_init_and_add(&tunables->attr_set.kobj,
				   sg_policy->extended ? &sugov_ext_tunables_ktype :
							 &sugov_tunables_ktype,
				   get_governor_parent_kobj(policy), "%s",
				   policy->governor->name);
	if (ret)
		goto fail;

out:
	/*
	 * Schedutil is the preferred governor for EAS, so rebuild sched domains
	 * on governor changes to make sure the scheduler knows about them.
	 */
	em_rebuild_sched_domains();
	mutex_unlock(&global_tunables_lock);
	return 0;

fail:
	kobject_put(&tunables->attr_set.kobj);
	policy->governor_data = NULL;
	sugov_clear_global_tunables(sg_policy);

stop_kthread:
	sugov_kthread_stop(sg_policy);
	mutex_unlock(&global_tunables_lock);

free_sg_policy:
	sugov_policy_free(sg_policy);

disable_fast_switch:
	cpufreq_disable_fast_switch(policy);

	pr_err("initialization failed (error %d)\n", ret);
	return ret;
}

static void sugov_exit(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	struct sugov_tunables *tunables = sg_policy->tunables;
	unsigned int count;

	mutex_lock(&global_tunables_lock);

	count = gov_attr_set_put(&tunables->attr_set, &sg_policy->tunables_hook);
	policy->governor_data = NULL;
	if (!count)
		sugov_clear_global_tunables(sg_policy);

	mutex_unlock(&global_tunables_lock);

	sugov_kthread_stop(sg_policy);
	sugov_policy_free(sg_policy);
	cpufreq_disable_fast_switch(policy);

	em_rebuild_sched_domains();
}

static int sugov_start(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	void (*uu)(struct update_util_data *data, u64 time, unsigned int flags);
	unsigned int cpu;

	sugov_update_rate_limit_us_sync(sg_policy);
	sg_policy->last_freq_update_time	= 0;
	sg_policy->next_freq			= 0;
	sg_policy->work_in_progress		= false;
	sg_policy->limits_changed		= false;
	sg_policy->cached_raw_freq		= 0;
	sg_policy->am_margin			= SUGOV_EXT_AM_CEILING;
	sg_policy->am_his[0]			= SUGOV_EXT_AM_CEILING;
	sg_policy->am_his[1]			= SUGOV_EXT_AM_CEILING;
	sg_policy->am_his_idx			= 0;
	sg_policy->am_ramp_up			= 0;
	sg_policy->am_last_update_ns		= 0;

	sg_policy->need_freq_update = cpufreq_driver_test_flags(CPUFREQ_NEED_UPDATE_LIMITS);

	if (policy_is_shared(policy))
		uu = sugov_update_shared;
	else if (!sg_policy->extended && policy->fast_switch_enabled &&
		 cpufreq_driver_has_adjust_perf())
		uu = sugov_update_single_perf;
	else
		uu = sugov_update_single_freq;

	for_each_cpu(cpu, policy->cpus) {
		struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);

		memset(sg_cpu, 0, sizeof(*sg_cpu));
		sg_cpu->cpu = cpu;
		sg_cpu->sg_policy = sg_policy;
	}

	/*
	 * Publish the hooks only after all per-CPU data is initialized, so a
	 * shared policy's sugov_update_shared() never reads an uninitialized
	 * sibling sugov_cpu.
	 */
	for_each_cpu(cpu, policy->cpus) {
		struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);

		cpufreq_add_update_util_hook(cpu, &sg_cpu->update_util, uu);
	}

	return 0;
}

static void sugov_stop(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	unsigned int cpu;

	for_each_cpu(cpu, policy->cpus)
		cpufreq_remove_update_util_hook(cpu);

	synchronize_rcu();

	if (!policy->fast_switch_enabled) {
		irq_work_sync(&sg_policy->irq_work);
		kthread_cancel_work_sync(&sg_policy->work);
	}
}

static void sugov_limits(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;

	if (!policy->fast_switch_enabled) {
		mutex_lock(&sg_policy->work_lock);
		cpufreq_policy_apply_limits(policy);
		mutex_unlock(&sg_policy->work_lock);
	}

	/*
	 * The limits_changed update below must take place before the updates
	 * of policy limits in cpufreq_set_policy() or a policy limits update
	 * might be missed, so use a memory barrier to ensure it.
	 *
	 * This pairs with the memory barrier in sugov_should_update_freq().
	 */
	smp_wmb();

	WRITE_ONCE(sg_policy->limits_changed, true);
}

static struct cpufreq_governor schedutil_gov = {
	.name			= "schedutil",
	.owner			= THIS_MODULE,
	.flags			= CPUFREQ_GOV_DYNAMIC_SWITCHING,
	.init			= sugov_init,
	.exit			= sugov_exit,
	.start			= sugov_start,
	.stop			= sugov_stop,
	.limits			= sugov_limits,
};

#ifdef CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT
static struct cpufreq_governor sugov_ext_gov = {
	.name			= "sugov_ext",
	.owner			= THIS_MODULE,
	.flags			= CPUFREQ_GOV_DYNAMIC_SWITCHING,
	.init			= sugov_init,
	.exit			= sugov_exit,
	.start			= sugov_start,
	.stop			= sugov_stop,
	.limits			= sugov_limits,
};

cpufreq_governor_init(sugov_ext_gov);

static unsigned int sugov_ext_margin_to_pct(unsigned int raw)
{
	if (raw <= SCHED_CAPACITY_SCALE)
		return 0;
	return 100U - (SCHED_CAPACITY_SCALE * 100U) / raw;
}

static ssize_t sched_turn_point_freq_show(struct kobject *kobj,
					  struct kobj_attribute *attr,
					  char *buf)
{
	int len = 0;
	unsigned int i;

	for (i = 0; i < SUGOV_EXT_NR_GEARS; i++)
		len += sysfs_emit_at(buf, len, "C%u=%lu ", i,
				     READ_ONCE(sugov_ext_turn_point_freq[i]));
	len += sysfs_emit_at(buf, len, "\n");
	return len;
}

static ssize_t sched_turn_point_freq_store(struct kobject *kobj,
					   struct kobj_attribute *attr,
					   const char *buf, size_t cnt)
{
	int cluster;
	unsigned long freq;

	if (sscanf(buf, "%d %lu", &cluster, &freq) != 2)
		return -EINVAL;
	if (cluster < 0 || cluster >= (int)SUGOV_EXT_NR_GEARS)
		return -EINVAL;
	WRITE_ONCE(sugov_ext_turn_point_freq[cluster], freq);
	return cnt;
}

static ssize_t sched_target_margin_show(struct kobject *kobj,
					struct kobj_attribute *attr,
					char *buf)
{
	int len = 0;
	unsigned int i;

	for (i = 0; i < SUGOV_EXT_NR_GEARS; i++)
		len += sysfs_emit_at(buf, len, "C%u=%u low:C%u=%u ", i,
				     sugov_ext_margin_to_pct(READ_ONCE(sugov_ext_target_margin[i])),
				     i,
				     sugov_ext_margin_to_pct(READ_ONCE(sugov_ext_target_margin_low[i])));
	len += sysfs_emit_at(buf, len, "\n");
	return len;
}

static ssize_t sched_target_margin_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t cnt)
{
	int cluster, margin;

	if (sscanf(buf, "%d %d", &cluster, &margin) != 2)
		return -EINVAL;
	if (cluster < 0 || cluster >= (int)SUGOV_EXT_NR_GEARS ||
	    margin < 0 || margin > 95)
		return -EINVAL;
	WRITE_ONCE(sugov_ext_target_margin[cluster],
		   (SCHED_CAPACITY_SCALE * 100U) / (100U - (unsigned int)margin));
	return cnt;
}

static ssize_t sched_target_margin_low_show(struct kobject *kobj,
					    struct kobj_attribute *attr,
					    char *buf)
{
	return sched_target_margin_show(kobj, attr, buf);
}

static ssize_t sched_target_margin_low_store(struct kobject *kobj,
					     struct kobj_attribute *attr,
					     const char *buf, size_t cnt)
{
	int cluster, margin;

	if (sscanf(buf, "%d %d", &cluster, &margin) != 2)
		return -EINVAL;
	if (cluster < 0 || cluster >= (int)SUGOV_EXT_NR_GEARS ||
	    margin < 0 || margin > 95)
		return -EINVAL;
	WRITE_ONCE(sugov_ext_target_margin_low[cluster],
		   (SCHED_CAPACITY_SCALE * 100U) / (100U - (unsigned int)margin));
	return cnt;
}

static struct kobj_attribute sched_turn_point_freq_attr =
	__ATTR(sched_turn_point_freq, 0664, sched_turn_point_freq_show,
	       sched_turn_point_freq_store);
static struct kobj_attribute sched_target_margin_attr =
	__ATTR(sched_target_margin, 0664, sched_target_margin_show,
	       sched_target_margin_store);
static struct kobj_attribute sched_target_margin_low_attr =
	__ATTR(sched_target_margin_low, 0664, sched_target_margin_low_show,
	       sched_target_margin_low_store);

static struct attribute *sugov_ext_sched_ctl_attrs[] = {
	&sched_turn_point_freq_attr.attr,
	&sched_target_margin_attr.attr,
	&sched_target_margin_low_attr.attr,
	NULL,
};

static const struct attribute_group sugov_ext_sched_ctl_group = {
	.attrs = sugov_ext_sched_ctl_attrs,
};

static int __init sugov_ext_sched_ctl_init(void)
{
	struct device *cpu_root = bus_get_dev_root(&cpu_subsys);
	struct kobject *kobj;
	int ret;

	if (!cpu_root)
		return -ENODEV;
	kobj = kobject_create_and_add("sched_ctl", &cpu_root->kobj);
	put_device(cpu_root);
	if (!kobj)
		return -ENOMEM;
	ret = sysfs_create_group(kobj, &sugov_ext_sched_ctl_group);
	if (ret)
		kobject_put(kobj);
	return ret;
}
late_initcall(sugov_ext_sched_ctl_init);
#endif

#ifdef CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL
struct cpufreq_governor *cpufreq_default_governor(void)
{
	if (IS_ENABLED(CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT))
		return &sugov_ext_gov;

	return &schedutil_gov;
}
#endif

bool sugov_is_governor(struct cpufreq_policy *policy)
{
	return policy->governor == &schedutil_gov ||
	       (IS_ENABLED(CONFIG_ROTHKO_CPU_FREQ_GOV_SUGOV_EXT) &&
		policy->governor == &sugov_ext_gov);
}

cpufreq_governor_init(schedutil_gov);
