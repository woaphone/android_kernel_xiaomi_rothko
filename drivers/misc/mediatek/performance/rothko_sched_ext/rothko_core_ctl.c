// SPDX-License-Identifier: GPL-2.0
/*
 * rothko_core_ctl.c - MediaTek mtk_core_ctl for Linux 6.18 (rothko).
 *
 * Provenance:
 *   - stock rothko 6.1 mtk_core_ctl.ko / kernel_device_modules-6.1/
 *     drivers/misc/mediatek/sched/core_ctl/{core_ctl.c,sched_avg.c}
 *   - stock CPU pause: drivers/misc/mediatek/sched/eas/core_pause.c,
 *     reimplemented in kernel/sched/rothko_sched.c with __cpu_pause_mask,
 *     scheduler selection/migration checks and a drain kthread.
 *
 * Features:
 *   - per-cluster sysfs attributes (min_cpus, max_cpus, offline_throttle_ms,
 *     up_thres, not_preferred, core_ctl_boost, enable, global_state,
 *     thermal_up_thres, cpu_busy_up_thres)
 *   - /proc/cpumgr/core_ioctl ABI (CORE_CTL_* _IOW('g',1..9))
 *   - scheduler tick demand evaluation (busy stats, over-threshold task
 *     accounting, core_ctl policy thread, pause/resume through scheduler).
 */

#define pr_fmt(fmt) "[core_ctl] " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/cpu.h>
#include <linux/cpuhplock.h>
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/cpufreq.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/sched/rt.h>
#include <linux/sched/clock.h>
#include <linux/sched/topology.h>
#include <linux/rcupdate.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/ioctl.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/errno.h>
#include <linux/moduleparam.h>
#include <linux/atomic.h>
#include <linux/ktime.h>
#include <linux/delay.h>
#include <linux/minmax.h>
#include <linux/math64.h>
#include <trace/hooks/vendor_hooks.h>
#include <trace/hooks/sched.h>
#include <trace/events/sched.h>
#include <linux/rothko_sched.h>
#include <sched/sched.h>

#include "rothko_sched_ext.h"

#if IS_ENABLED(CONFIG_MTK_ROTHKO_THERMAL_INTERFACE)
extern int get_cpu_temp(int cpu_id);
#endif

#define ROTHKO_CTL_MAX_CLUSTERS		4
#define ROTHKO_CTL_MAX_CPUS_PER_CLUSTER	8
#define ROTHKO_CTL_MAX_BTASK_THRESH	100
#define ROTHKO_CTL_TASK_SLOT		5

#define MAX_CLUSTERS			3
#define MAX_CPUS_PER_CLUSTER		6
#define MAX_BTASK_THRESH		100
#define BIG_TASK_AVG_THRESHOLD		25
#define MAX_NR_RUNNING_THRESHOLD	4
#define CORE_CTL_PERIODIC_TRACK_MS	4
#define MAX_UTIL_TRACKER_PERIODIC_MS	8
#define OVER_THRES_SIZE			2

#define TAG "core_ctl"

enum {
	DISABLE_POLICY = 0,
	AGGRESSIVE_POLICY,
	CONSERVATIVE_POLICY,
	POLICY_CNT
};

enum over_thres_type {
	NO_OVER_THRES = 0,
	OVER_DN_THRES,
	OVER_UP_THRES
};

struct core_ctl_pkg {
	union {
		__u32 cid;
		__u32 cpu;
	};
	union {
		__u32 min;
		__u32 is_pause;
		__u32 throttle_ms;
		__u32 not_preferred_cpus;
		__u32 boost;
		__u32 thres;
		__u32 enable_policy;
	};
	__u32 max;
};

#define CORE_CTL_FORCE_RESUME_CPU	_IOW('g', 1, struct core_ctl_pkg)
#define CORE_CTL_FORCE_PAUSE_CPU	_IOW('g', 2, struct core_ctl_pkg)
#define CORE_CTL_SET_OFFLINE_THROTTLE_MS _IOW('g', 3, struct core_ctl_pkg)
#define CORE_CTL_SET_LIMIT_CPUS		_IOW('g', 4, struct core_ctl_pkg)
#define CORE_CTL_SET_NOT_PREFERRED	_IOW('g', 5, struct core_ctl_pkg)
#define CORE_CTL_SET_BOOST		_IOW('g', 6, struct core_ctl_pkg)
#define CORE_CTL_SET_UP_THRES		_IOW('g', 7, struct core_ctl_pkg)
#define CORE_CTL_ENABLE_POLICY		_IOW('g', 8, struct core_ctl_pkg)
#define CORE_CTL_SET_CPU_BUSY_THRES	_IOW('g', 9, struct core_ctl_pkg)

struct cluster_data {
	bool inited;
	bool enable;
	unsigned int cluster_id;
	unsigned int first_cpu;
	unsigned int num_cpus;
	unsigned int min_cpus;
	unsigned int max_cpus;
	unsigned int active_cpus;
	unsigned int up_thres;
	unsigned int down_thres;
	unsigned int thermal_degree_thres;
	unsigned int thermal_up_thres;
	unsigned int need_cpus;
	unsigned int new_need_cpus;
	unsigned int boost;
	unsigned int nr_up;
	unsigned int nr_down;
	unsigned int need_spread_cpus;
	unsigned int nr_assist;
	unsigned int nr_not_preferred_cpus;
	unsigned int nr_paused_cpus;
	unsigned int cpu_busy_up_thres;
	unsigned int cpu_busy_down_thres;
	unsigned long max_cap;
	cpumask_t cpu_mask;
	bool pending;
	spinlock_t pending_lock;
	struct task_struct *core_ctl_thread;
	s64 offline_throttle_ms;
	s64 next_offline_time;
	struct kobject kobj;
};

struct cpu_data {
	bool not_preferred;
	bool paused_by_cc;
	bool force_paused;
	unsigned int cpu;
	unsigned int cpu_util_pct;
	unsigned int is_busy;
	struct cluster_data *cluster;
};

struct over_thres_stats {
	int nr_over_dn_thres;
	int nr_over_up_thres;
	int dn_thres;
	int up_thres;
	atomic_long_t max_task_util;
	u64 nr_over_dn_thres_prod_sum;
	u64 nr_over_up_thres_prod_sum;
	u64 dn_last_update_time;
	u64 up_last_update_time;
};

static DEFINE_PER_CPU(struct cpu_data, cpu_state);
static DEFINE_PER_CPU(struct over_thres_stats, cpu_over_thres_state);
static DEFINE_PER_CPU(u64, ctl_nr_last);
static DEFINE_PER_CPU(u64, ctl_nr_max);
static DEFINE_PER_CPU(spinlock_t, ctl_nr_lock);
static DEFINE_PER_CPU(spinlock_t, ctl_over_lock);
static struct cluster_data cluster_state[ROTHKO_CTL_MAX_CLUSTERS];
static unsigned int num_clusters;
static unsigned long ctl_cluster_max_cap[ROTHKO_CTL_MAX_CLUSTERS];
static u64 ctl_cluster_last_over_time[ROTHKO_CTL_MAX_CLUSTERS];
static unsigned int ctl_over_thres[OVER_THRES_SIZE] = { 30, 50 };
static bool ctl_thres_ready;
static int global_task_util;

static DEFINE_SPINLOCK(state_lock);
static DEFINE_SPINLOCK(check_lock);
static DEFINE_SPINLOCK(core_ctl_force_lock);
static bool debug_enable;
static unsigned int enable_policy;
static unsigned int periodic_debug_enable;
static int periodic_debug_delay = 50;
static unsigned int default_min_cpus[ROTHKO_CTL_MAX_CLUSTERS] = { 4, 2, 0, 0 };
static unsigned int default_busy_up_thres[ROTHKO_CTL_MAX_CLUSTERS] = {
	60, 80, 80, 80
};

static unsigned long heaviest_thres = 520;
static unsigned int max_task_util;
static unsigned int big_cpu_ts;

static atomic64_t stat_pause_ok = ATOMIC64_INIT(0);
static atomic64_t stat_resume_ok = ATOMIC64_INIT(0);
static atomic64_t stat_pause_fail = ATOMIC64_INIT(0);
static atomic64_t stat_ioctl = ATOMIC64_INIT(0);

#define core_ctl_debug(x...) do { if (debug_enable) pr_info(x); } while (0)

int core_ctl_force_pause_cpu(unsigned int cpu, bool is_pause);
int core_ctl_enable_policy(unsigned int policy);
int core_ctl_set_boost(bool boost);
int core_ctl_set_limit_cpus(unsigned int cid, unsigned int min,
			    unsigned int max);
int core_ctl_set_min_cpus(unsigned int cid, unsigned int min);
int core_ctl_set_max_cpus(unsigned int cid, unsigned int max);
int core_ctl_set_offline_throttle_ms(unsigned int cid,
				     unsigned int throttle_ms);
int core_ctl_set_not_preferred(unsigned int not_preferred_cpus);
int core_ctl_set_up_thres(int cid, unsigned int val);
int core_ctl_set_cpu_busy_thres(unsigned int cid, unsigned int pct);
void core_ctl_update_active_cpu(unsigned int cpu);
int sched_isolate_count(const cpumask_t *mask, bool include_offline);

static int ctl_get_cpu_temp(int cpu)
{
#if IS_ENABLED(CONFIG_MTK_ROTHKO_THERMAL_INTERFACE)
	return get_cpu_temp(cpu);
#else
	return 25000;
#endif
}

static inline u64 ctl_task_over_get(struct task_struct *p)
{
	return READ_ONCE(p->android_oem_data1[ROTHKO_CTL_TASK_SLOT]);
}

static inline void ctl_task_over_set(struct task_struct *p, u64 v)
{
	WRITE_ONCE(p->android_oem_data1[ROTHKO_CTL_TASK_SLOT], v);
}

static struct cluster_data *ctl_find_cluster(unsigned int cpu)
{
	if (cpu >= nr_cpu_ids)
		return NULL;
	return per_cpu(cpu_state, cpu).cluster;
}

int sched_isolate_count(const cpumask_t *mask, bool include_offline)
{
	cpumask_t count_mask = CPU_MASK_NONE;

	if (include_offline) {
		cpumask_andnot(&count_mask, cpu_possible_mask,
			       cpu_online_mask);
		cpumask_or(&count_mask, &count_mask, &__cpu_pause_mask);
		cpumask_and(&count_mask, &count_mask, mask);
		return cpumask_weight(&count_mask);
	}
	cpumask_and(&count_mask, mask, &__cpu_pause_mask);
	return cpumask_weight(&count_mask);
}

static unsigned int ctl_get_active_cpu_count(const struct cluster_data *cluster)
{
	return cluster->num_cpus -
		sched_isolate_count(&cluster->cpu_mask, true);
}

static bool ctl_is_active(const struct cpu_data *state)
{
	return cpu_online(state->cpu) && !rothko_cpu_paused(state->cpu);
}

static void ctl_update_cluster_active(struct cluster_data *cluster)
{
	cpumask_t mask;

	cpumask_and(&mask, &cluster->cpu_mask, cpu_online_mask);
	cluster->active_cpus = cpumask_weight(&mask);
	cpumask_and(&mask, &cluster->cpu_mask, &__cpu_pause_mask);
	cluster->nr_paused_cpus = cpumask_weight(&mask);
}

/* ---- over-threshold task accounting (port of sched_avg.c subset) ---- */

static enum over_thres_type ctl_over_type(struct over_thres_stats *st,
					  unsigned long util)
{
	if ((int)util >= st->up_thres)
		return OVER_UP_THRES;
	if ((int)util >= st->dn_thres)
		return OVER_DN_THRES;
	return NO_OVER_THRES;
}

static void ctl_over_update_locked(struct over_thres_stats *st,
				   enum over_thres_type type,
				   unsigned long util, int inc)
{
	u64 now;
	s64 diff;

	if (type == NO_OVER_THRES)
		return;
	if ((long)util > atomic_long_read(&st->max_task_util))
		atomic_long_set(&st->max_task_util, (long)util);

	now = sched_clock();
	if (type == OVER_UP_THRES) {
		diff = (s64)(now - st->dn_last_update_time);
		if (diff >= 0) {
			st->dn_last_update_time = now;
			st->nr_over_dn_thres_prod_sum +=
				(u64)max(st->nr_over_dn_thres, 0) * (u64)diff;
			st->nr_over_dn_thres =
				max(st->nr_over_dn_thres + inc, 0);
		}
		diff = (s64)(now - st->up_last_update_time);
		if (diff >= 0) {
			st->up_last_update_time = now;
			st->nr_over_up_thres_prod_sum +=
				(u64)max(st->nr_over_up_thres, 0) * (u64)diff;
			st->nr_over_up_thres =
				max(st->nr_over_up_thres + inc, 0);
		}
	} else {
		diff = (s64)(now - st->dn_last_update_time);
		if (diff >= 0) {
			st->dn_last_update_time = now;
			st->nr_over_dn_thres_prod_sum +=
				(u64)max(st->nr_over_dn_thres, 0) * (u64)diff;
			st->nr_over_dn_thres =
				max(st->nr_over_dn_thres + inc, 0);
		}
	}
}

static void ctl_account_task(struct task_struct *p, int cpu, int inc)
{
	struct over_thres_stats *st;
	enum over_thres_type old_type, new_type;
	unsigned long util, flags;

	if (!p || cpu < 0 || cpu >= nr_cpu_ids)
		return;
	util = READ_ONCE(p->se.avg.util_avg);

	spin_lock_irqsave(&per_cpu(ctl_over_lock, cpu), flags);
	st = &per_cpu(cpu_over_thres_state, cpu);
	if ((long)util > atomic_long_read(&st->max_task_util))
		atomic_long_set(&st->max_task_util, (long)util);

	old_type = (enum over_thres_type)ctl_task_over_get(p);
	new_type = ctl_over_type(st, util);

	if (inc > 0) {
		if (old_type != NO_OVER_THRES)
			ctl_over_update_locked(st, old_type, util, -1);
		if (new_type != NO_OVER_THRES)
			ctl_over_update_locked(st, new_type, util, 1);
	} else if (inc < 0) {
		if (old_type != NO_OVER_THRES)
			ctl_over_update_locked(st, old_type, util, -1);
		new_type = NO_OVER_THRES;
	} else {
		if (old_type != new_type) {
			if (old_type != NO_OVER_THRES)
				ctl_over_update_locked(st, old_type, util, -1);
			if (new_type != NO_OVER_THRES)
				ctl_over_update_locked(st, new_type, util, 1);
		} else if (new_type != NO_OVER_THRES) {
			ctl_over_update_locked(st, new_type, util, 0);
		}
	}
	ctl_task_over_set(p, (u64)new_type);
	spin_unlock_irqrestore(&per_cpu(ctl_over_lock, cpu), flags);
}

static void ctl_enqueue_task_fair(void *ignore, struct rq *rq,
				  struct task_struct *p, int flags)
{
	ctl_account_task(p, cpu_of(rq), 1);
}

static void ctl_dequeue_task_fair(void *ignore, struct rq *rq,
				  struct task_struct *p, int flags)
{
	ctl_account_task(p, cpu_of(rq), -1);
}

static void ctl_pelt_se_tp(void *ignore, struct sched_entity *se)
{
	struct task_struct *p;
	int cpu;

	if (!ctl_thres_ready || !entity_is_task(se) || !se->on_rq)
		return;
	p = task_of(se);
	cpu = cpu_of(task_rq(p));
	ctl_account_task(p, cpu, 0);
}

static void ctl_sched_update_nr_running(void *ignore, struct rq *rq,
					int change)
{
	int cpu = cpu_of(rq);
	unsigned long flags;
	u64 nr = READ_ONCE(rq->nr_running);

	spin_lock_irqsave(&per_cpu(ctl_nr_lock, cpu), flags);
	per_cpu(ctl_nr_last, cpu) = nr;
	if (nr > per_cpu(ctl_nr_max, cpu))
		per_cpu(ctl_nr_max, cpu) = nr;
	spin_unlock_irqrestore(&per_cpu(ctl_nr_lock, cpu), flags);
}

static int ctl_get_max_nr_running(int cpu)
{
	unsigned long flags;
	u64 max_nr;

	spin_lock_irqsave(&per_cpu(ctl_nr_lock, cpu), flags);
	max_nr = per_cpu(ctl_nr_max, cpu);
	per_cpu(ctl_nr_max, cpu) = per_cpu(ctl_nr_last, cpu);
	spin_unlock_irqrestore(&per_cpu(ctl_nr_lock, cpu), flags);
	return (int)max_nr;
}

static void ctl_max_util_task(int *util)
{
	struct over_thres_stats *st;
	int cpu, max_util = 0;
	ktime_t now;
	static ktime_t last_update;

	if (!util)
		return;
	now = ktime_get();
	if (ktime_before(now, ktime_add_ms(last_update,
					   MAX_UTIL_TRACKER_PERIODIC_MS))) {
		*util = global_task_util;
		return;
	}
	last_update = now;
	global_task_util = 0;
	for_each_possible_cpu(cpu) {
		long v;

		st = &per_cpu(cpu_over_thres_state, cpu);
		v = atomic_long_read(&st->max_task_util);
		if (cpu_online(cpu) && (int)v > global_task_util)
			global_task_util = (int)v;
		atomic_long_set(&st->max_task_util, 0);
	}
	max_util = global_task_util;
	*util = max_util;
}

static int ctl_get_nr_over_thres_avg(int cluster_id, int *dn_avg,
				     int *up_avg, int *sum_dn, int *sum_up)
{
	u64 curr_time = sched_clock();
	s64 diff, d;
	u64 dn_tmp = 0, up_tmp = 0;
	unsigned long flags;
	int cpu;
	struct over_thres_stats *st;
	cpumask_t cls_cpus;

	*dn_avg = *up_avg = 0;
	*sum_dn = *sum_up = 0;
	if (!ctl_thres_ready)
		return -EPROTO;
	if (cluster_id < 0 || cluster_id >= (int)num_clusters)
		return -EINVAL;

	diff = (s64)(curr_time - ctl_cluster_last_over_time[cluster_id]);
	if (diff <= 0)
		return -EPROTO;
	ctl_cluster_last_over_time[cluster_id] = curr_time;

	cpumask_copy(&cls_cpus, &cluster_state[cluster_id].cpu_mask);
	for_each_cpu(cpu, &cls_cpus) {
		spin_lock_irqsave(&per_cpu(ctl_over_lock, cpu), flags);
		st = &per_cpu(cpu_over_thres_state, cpu);
		if (st->nr_over_dn_thres < 0)
			st->nr_over_dn_thres = 0;
		if (st->nr_over_up_thres < 0)
			st->nr_over_up_thres = 0;

		*sum_dn += st->nr_over_dn_thres;
		*sum_up += st->nr_over_up_thres;
		d = (s64)(curr_time - st->dn_last_update_time);
		if (d > 0)
			dn_tmp += st->nr_over_dn_thres_prod_sum +
				(u64)st->nr_over_dn_thres * (u64)d;
		d = (s64)(curr_time - st->up_last_update_time);
		if (d > 0)
			up_tmp += st->nr_over_up_thres_prod_sum +
				(u64)st->nr_over_up_thres * (u64)d;
		st->dn_last_update_time = curr_time;
		st->up_last_update_time = curr_time;
		st->nr_over_dn_thres_prod_sum = 0;
		st->nr_over_up_thres_prod_sum = 0;
		spin_unlock_irqrestore(&per_cpu(ctl_over_lock, cpu), flags);
	}
	*dn_avg = (int)div64_u64(dn_tmp * 100, (u64)diff);
	*up_avg = (int)div64_u64(up_tmp * 100, (u64)diff);
	return 0;
}

static void ctl_over_thresh_chg_notify(void)
{
	int cpu;
	u64 curr = sched_clock();

	if (!ctl_thres_ready)
		return;

	for_each_possible_cpu(cpu) {
		struct cluster_data *c = ctl_find_cluster(cpu);
		struct over_thres_stats *st;
		struct task_struct *p;
		unsigned long flags;
		int nr_dn = 0, nr_up = 0;

		if (!c || !c->inited)
			continue;
		st = &per_cpu(cpu_over_thres_state, cpu);

		spin_lock_irqsave(&per_cpu(ctl_over_lock, cpu), flags);
		if (c->cluster_id == 0) {
			st->dn_thres = INT_MAX;
		} else {
			unsigned int prev = c->cluster_id - 1;

			st->dn_thres = (int)div64_u64(
				(u64)cluster_state[prev].up_thres *
				ctl_cluster_max_cap[prev], 100);
		}
		if (c->cluster_id == num_clusters - 1) {
			st->up_thres = INT_MAX;
		} else {
			st->up_thres = (int)div64_u64(
				(u64)c->up_thres * ctl_cluster_max_cap[c->cluster_id],
				100);
		}
		spin_unlock_irqrestore(&per_cpu(ctl_over_lock, cpu), flags);

		if (!cpu_online(cpu))
			continue;

		raw_spin_lock_irqsave(&cpu_rq(cpu)->__lock, flags);
		spin_lock(&per_cpu(ctl_over_lock, cpu));
		list_for_each_entry(p, &cpu_rq(cpu)->cfs_tasks,
				    se.group_node) {
			enum over_thres_type type;
			unsigned long util = READ_ONCE(p->se.avg.util_avg);

			type = ctl_over_type(st, util);
			ctl_task_over_set(p, (u64)type);
			if (type == OVER_UP_THRES) {
				nr_dn++;
				nr_up++;
			} else if (type == OVER_DN_THRES) {
				nr_dn++;
			}
		}
		st->nr_over_dn_thres = nr_dn;
		st->nr_over_up_thres = nr_up;
		st->nr_over_dn_thres_prod_sum = 0;
		st->nr_over_up_thres_prod_sum = 0;
		st->dn_last_update_time = curr;
		st->up_last_update_time = curr;
		spin_unlock(&per_cpu(ctl_over_lock, cpu));
		raw_spin_unlock_irqrestore(&cpu_rq(cpu)->__lock, flags);
	}
}

static void ctl_sched_avg_init(void)
{
	int cpu;

	for_each_possible_cpu(cpu) {
		struct over_thres_stats *st = &per_cpu(cpu_over_thres_state,
						       cpu);

		spin_lock_init(&per_cpu(ctl_nr_lock, cpu));
		spin_lock_init(&per_cpu(ctl_over_lock, cpu));
		per_cpu(ctl_nr_last, cpu) = 0;
		per_cpu(ctl_nr_max, cpu) = 0;
		st->nr_over_dn_thres = 0;
		st->nr_over_up_thres = 0;
		st->nr_over_dn_thres_prod_sum = 0;
		st->nr_over_up_thres_prod_sum = 0;
		st->dn_last_update_time = sched_clock();
		st->up_last_update_time = st->dn_last_update_time;
		st->dn_thres = INT_MAX;
		st->up_thres = INT_MAX;
		atomic_long_set(&st->max_task_util, 0);
	}
	for (cpu = 0; cpu < (int)num_clusters; cpu++)
		ctl_cluster_last_over_time[cpu] = sched_clock();
	ctl_thres_ready = true;
	ctl_over_thresh_chg_notify();
}

/* ---- busy / demand helpers ---- */

static unsigned int apply_limits(const struct cluster_data *cluster,
				 unsigned int need_cpus)
{
	return min(max(cluster->min_cpus, need_cpus), cluster->max_cpus);
}

static bool adjustment_possible(const struct cluster_data *cluster,
				unsigned int need)
{
	return (need < cluster->active_cpus ||
		(need > cluster->active_cpus && cluster->nr_paused_cpus));
}

static void wake_up_core_ctl_thread(struct cluster_data *cluster)
{
	unsigned long flags;

	if (!cluster || !cluster->core_ctl_thread)
		return;
	spin_lock_irqsave(&cluster->pending_lock, flags);
	cluster->pending = true;
	spin_unlock_irqrestore(&cluster->pending_lock, flags);
	wake_up_process(cluster->core_ctl_thread);
}

static bool demand_eval(struct cluster_data *cluster)
{
	unsigned long flags;
	unsigned int need_cpus = 0;
	bool ret = false, need_flag = false;
	unsigned int new_need, old_need;
	s64 now, elapsed;

	if (unlikely(!cluster || !cluster->inited))
		return false;

	spin_lock_irqsave(&state_lock, flags);
	if (cluster->boost || !cluster->enable || !enable_policy)
		need_cpus = cluster->max_cpus;
	else
		need_cpus = cluster->new_need_cpus;

	cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	new_need = apply_limits(cluster, need_cpus);
	need_flag = adjustment_possible(cluster, new_need);
	old_need = cluster->need_cpus;
	now = ktime_to_ms(ktime_get());

	if (new_need > cluster->active_cpus) {
		ret = true;
	} else {
		if (new_need == cluster->active_cpus) {
			cluster->next_offline_time = now;
			cluster->need_cpus = new_need;
			goto unlock;
		}
		elapsed = now - cluster->next_offline_time;
		ret = elapsed >= cluster->offline_throttle_ms;
	}
	if (ret) {
		cluster->next_offline_time = now;
		cluster->need_cpus = new_need;
	}
	(void)old_need;
unlock:
	spin_unlock_irqrestore(&state_lock, flags);
	return ret && need_flag;
}

static void apply_demand(struct cluster_data *cluster)
{
	if (demand_eval(cluster))
		wake_up_core_ctl_thread(cluster);
}

static unsigned int get_over_threshold(int index)
{
	if (index >= 0 && index < OVER_THRES_SIZE)
		return ctl_over_thres[index];
	return 100;
}

static void get_busy_cpus(void)
{
	struct cluster_data *cluster;
	struct cpu_data *c;
	int cid, i, cpus;

	for (cid = 0; cid < (int)num_clusters; cid++) {
		cluster = &cluster_state[cid];
		cpus = 0;
		for_each_cpu(i, &cluster->cpu_mask) {
			c = &per_cpu(cpu_state, i);
			if (c->is_busy &&
			    ctl_get_max_nr_running(i) > MAX_NR_RUNNING_THRESHOLD)
				cpus++;
		}
		cluster->need_spread_cpus = cpus;
	}
}

static void get_nr_running_big_task(void)
{
	int avg_down[MAX_CLUSTERS] = { 0 };
	int avg_up[MAX_CLUSTERS] = { 0 };
	int nr_up[MAX_CLUSTERS] = { 0 };
	int nr_down[MAX_CLUSTERS] = { 0 };
	int i, delta;

	for (i = 0; i < (int)num_clusters; i++)
		ctl_get_nr_over_thres_avg(i, &avg_down[i], &avg_up[i],
					  &nr_down[i], &nr_up[i]);

	for (i = 0; i < (int)num_clusters; i++) {
		cluster_state[i].nr_up = 0;
		cluster_state[i].nr_down = 0;
		if (nr_up[i]) {
			if (avg_up[i] / nr_up[i] > BIG_TASK_AVG_THRESHOLD)
				cluster_state[i].nr_up = nr_up[i];
			else
				cluster_state[i].nr_up =
					avg_up[i] / BIG_TASK_AVG_THRESHOLD >
					nr_up[i] ? nr_up[i] :
					avg_up[i] / BIG_TASK_AVG_THRESHOLD;
		}
		delta = nr_down[i] - nr_up[i];
		if (nr_down[i] && delta > 0) {
			if (((avg_down[i] - avg_up[i]) / delta) >
			    BIG_TASK_AVG_THRESHOLD)
				cluster_state[i].nr_down = delta;
			else
				cluster_state[i].nr_down =
					(avg_down[i] - avg_up[i]) / delta <
					BIG_TASK_AVG_THRESHOLD ? delta :
					(avg_down[i] - avg_up[i]) /
					BIG_TASK_AVG_THRESHOLD;
		}
	}
}

static void check_heaviest_util(void)
{
	struct cluster_data *big_cluster, *mid_cluster;
	unsigned int max_capacity;

	if (num_clusters <= 2)
		return;
	ctl_max_util_task((int *)&max_task_util);
	big_cluster = &cluster_state[num_clusters - 1];
	mid_cluster = &cluster_state[big_cluster->cluster_id - 1];
	big_cpu_ts = ctl_get_cpu_temp(big_cluster->first_cpu);
	heaviest_thres = mid_cluster->up_thres;
	if (big_cpu_ts > big_cluster->thermal_degree_thres)
		heaviest_thres = mid_cluster->thermal_up_thres;
	max_capacity = (unsigned int)ctl_cluster_max_cap[mid_cluster->cluster_id];
	heaviest_thres = div64_u64(heaviest_thres * max_capacity, 100);
	if (big_cluster->new_need_cpus)
		return;
	if (max_task_util > heaviest_thres) {
		big_cluster->new_need_cpus++;
		if (mid_cluster->new_need_cpus > 0)
			mid_cluster->new_need_cpus--;
	}
}

static int get_prev_cluster_nr_assist(int index)
{
	if (index == 0)
		return 0;
	return cluster_state[index - 1].nr_assist;
}

static void core_ctl_main_algo(void)
{
	unsigned int index;
	int temp_need_cpus;

	get_busy_cpus();
	get_nr_running_big_task();
	for (index = 0; index < num_clusters; index++) {
		struct cluster_data *cluster = &cluster_state[index];

		if (index == 0) {
			cluster->nr_assist = cluster->nr_up;
			cluster->nr_assist += cluster->need_spread_cpus;
			cluster->new_need_cpus = cluster->num_cpus;
			continue;
		}
		temp_need_cpus = 0;
		temp_need_cpus += cluster->nr_up;
		temp_need_cpus += cluster->nr_down;
		temp_need_cpus += cluster->need_spread_cpus;
		temp_need_cpus += get_prev_cluster_nr_assist(index);
		cluster->new_need_cpus = temp_need_cpus;
		cluster->nr_assist = temp_need_cpus > (int)cluster->max_cpus ?
			(temp_need_cpus - cluster->max_cpus) : 0;
	}
	check_heaviest_util();
}

static inline bool window_check(void)
{
	unsigned long flags;
	ktime_t now = ktime_get();
	static ktime_t tracking_last_update;
	bool do_check = false;

	spin_lock_irqsave(&check_lock, flags);
	if (ktime_after(now, ktime_add_ms(tracking_last_update,
					  CORE_CTL_PERIODIC_TRACK_MS))) {
		do_check = true;
		tracking_last_update = now;
	}
	spin_unlock_irqrestore(&check_lock, flags);
	return do_check;
}

static void core_ctl_tick(void *data, struct rq *rq)
{
	unsigned long flags;
	struct cluster_data *cluster;
	struct cpu_data *c;
	int cpu, index;

	if (!rq || rq->cpu == 0)
		return;
	if (!window_check())
		return;

	spin_lock_irqsave(&state_lock, flags);
	for_each_possible_cpu(cpu) {
		c = &per_cpu(cpu_state, cpu);
		cluster = c->cluster;
		if (!cluster || !cluster->inited)
			continue;

		c->cpu_util_pct = rothko_sched_cpu_util_pct(cpu, false);
		if (c->cpu_util_pct >= cluster->cpu_busy_up_thres)
			c->is_busy = 1;
		else if (c->cpu_util_pct < cluster->cpu_busy_down_thres)
			c->is_busy = 0;
	}
	if (enable_policy)
		core_ctl_main_algo();
	spin_unlock_irqrestore(&state_lock, flags);

	for (index = 0; index < num_clusters; index++)
		apply_demand(&cluster_state[index]);
}

/* ---- core_ctl policy thread ---- */

static void set_min_cpus(struct cluster_data *cluster, unsigned int val);
static void set_max_cpus(struct cluster_data *cluster, unsigned int val);

static int test_set_val(struct cluster_data *cluster, unsigned int val)
{
	cpumask_t disable_mask;
	unsigned int disable_cpus, total_min = 0;
	unsigned long flags;
	int i;

	cpumask_clear(&disable_mask);
	cpumask_andnot(&disable_mask, cpu_possible_mask, cpu_online_mask);
	cpumask_or(&disable_mask, &disable_mask, &__cpu_pause_mask);
	disable_cpus = cpumask_weight(&disable_mask);
	if ((int)disable_cpus >= ((int)nr_cpu_ids - 2))
		return -EINVAL;

	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < ROTHKO_CTL_MAX_CLUSTERS; i++)
		total_min += (i == (int)cluster->cluster_id) ? val :
			     cluster_state[i].min_cpus;
	spin_unlock_irqrestore(&state_lock, flags);
	if (total_min < 2) {
		pr_info("%s: invalid setting, retain cpus should >= 2\n", TAG);
		return -EINVAL;
	}
	return 0;
}

static void set_min_cpus(struct cluster_data *cluster, unsigned int val)
{
	unsigned long flags;

	if (val < cluster->min_cpus && test_set_val(cluster, val))
		return;
	spin_lock_irqsave(&state_lock, flags);
	cluster->min_cpus = min(val, cluster->max_cpus);
	spin_unlock_irqrestore(&state_lock, flags);
	wake_up_core_ctl_thread(cluster);
}

static void set_max_cpus(struct cluster_data *cluster, unsigned int val)
{
	unsigned long flags;

	if (val < cluster->min_cpus && test_set_val(cluster, val))
		return;
	spin_lock_irqsave(&state_lock, flags);
	val = min(val, cluster->num_cpus);
	cluster->max_cpus = val;
	cluster->min_cpus = min(cluster->min_cpus, cluster->max_cpus);
	spin_unlock_irqrestore(&state_lock, flags);
	wake_up_core_ctl_thread(cluster);
}

static bool test_disable_cpu(unsigned int cpu)
{
	cpumask_t disable_mask;
	unsigned int disable_cpus, possible;

	cpumask_clear(&disable_mask);
	cpumask_andnot(&disable_mask, cpu_possible_mask, cpu_online_mask);
	cpumask_or(&disable_mask, &disable_mask, &__cpu_pause_mask);
	cpumask_set_cpu(cpu, &disable_mask);
	disable_cpus = cpumask_weight(&disable_mask);
	possible = cpumask_weight(cpu_possible_mask);
	if (!possible || possible <= 2)
		return false;
	if (disable_cpus > possible - 2)
		return false;
	return true;
}

static struct cpumask try_to_pause(struct cluster_data *cluster, int need)
{
	unsigned long flags;
	unsigned int num_cpus = cluster->num_cpus, nr_paused = 0;
	int cpu, ret;
	bool success, check_not_prefer = cluster->nr_not_preferred_cpus;
	bool check_busy = true;
	struct cpumask cpu_pause_res;

	cpumask_clear(&cpu_pause_res);
again:
	nr_paused = 0;
	spin_lock_irqsave(&state_lock, flags);
	for (cpu = nr_cpu_ids - 1; cpu >= 0; cpu--) {
		struct cpu_data *c;

		success = false;
		if (!cpumask_test_cpu(cpu, &cluster->cpu_mask))
			continue;
		if (!num_cpus--)
			break;
		c = &per_cpu(cpu_state, cpu);
		if (!ctl_is_active(c))
			continue;
		if (!test_disable_cpu(cpu))
			continue;
		if (check_busy && c->is_busy)
			continue;
		if (c->force_paused)
			continue;
		if (cluster->active_cpus == (unsigned int)need)
			break;
		if (check_not_prefer && !c->not_preferred)
			continue;

		spin_unlock_irqrestore(&state_lock, flags);
		core_ctl_debug("%s: Trying to pause CPU%u\n", TAG, c->cpu);
		ret = sched_pause_cpu(c->cpu);
		if (ret < 0)
			core_ctl_debug("%s: Unable to pause CPU%u err=%d\n",
				       TAG, c->cpu, ret);
		else if (!ret) {
			success = true;
			cpumask_set_cpu(c->cpu, &cpu_pause_res);
			nr_paused++;
		} else {
			cpumask_set_cpu(c->cpu, &cpu_pause_res);
		}
		spin_lock_irqsave(&state_lock, flags);
		if (success) {
			if (cpu_online(c->cpu))
				c->paused_by_cc = true;
			else if (nr_paused)
				nr_paused--;
		}
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	}
	cluster->nr_paused_cpus += nr_paused;
	spin_unlock_irqrestore(&state_lock, flags);

	if (check_busy ||
	    (check_not_prefer && cluster->active_cpus != (unsigned int)need)) {
		num_cpus = cluster->num_cpus;
		check_not_prefer = false;
		check_busy = false;
		goto again;
	}
	return cpu_pause_res;
}

static struct cpumask try_to_resume(struct cluster_data *cluster, int need)
{
	unsigned long flags;
	unsigned int num_cpus = cluster->num_cpus, cpu, nr_resumed = 0;
	bool check_not_prefer = cluster->nr_not_preferred_cpus;
	bool success;
	int ret;
	struct cpumask cpu_resume_res;

	cpumask_clear(&cpu_resume_res);
again:
	nr_resumed = 0;
	spin_lock_irqsave(&state_lock, flags);
	for_each_cpu(cpu, &cluster->cpu_mask) {
		struct cpu_data *c;

		success = false;
		if (!num_cpus--)
			break;
		c = &per_cpu(cpu_state, cpu);
		if (!c->paused_by_cc)
			continue;
		if (c->force_paused)
			continue;
		if (!cpu_online(c->cpu))
			continue;
		if (!rothko_cpu_paused(c->cpu))
			continue;
		if (cluster->active_cpus == (unsigned int)need)
			break;
		if (!check_not_prefer && c->not_preferred)
			continue;

		spin_unlock_irqrestore(&state_lock, flags);
		core_ctl_debug("%s: Trying to resume CPU%u\n", TAG, c->cpu);
		ret = sched_resume_cpu(c->cpu);
		if (ret < 0)
			core_ctl_debug("%s: Unable to resume CPU%u err=%d\n",
				       TAG, c->cpu, ret);
		else if (!ret) {
			success = true;
			cpumask_set_cpu(c->cpu, &cpu_resume_res);
			nr_resumed++;
		}
		spin_lock_irqsave(&state_lock, flags);
		if (success)
			c->paused_by_cc = false;
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	}
	if (cluster->nr_paused_cpus >= nr_resumed)
		cluster->nr_paused_cpus -= nr_resumed;
	else
		cluster->nr_paused_cpus = 0;
	spin_unlock_irqrestore(&state_lock, flags);

	if (check_not_prefer &&
	    cluster->active_cpus != (unsigned int)need) {
		num_cpus = cluster->num_cpus;
		check_not_prefer = false;
		goto again;
	}
	return cpu_resume_res;
}

static void do_core_ctl(struct cluster_data *cluster)
{
	unsigned int need;
	unsigned long flags;
	struct cpumask cpu_pause_res, cpu_resume_res;

	need = apply_limits(cluster, cluster->need_cpus);
	if (adjustment_possible(cluster, need)) {
		core_ctl_debug("%s: Trying to adjust cluster %u from %u to %u\n",
			       TAG, cluster->cluster_id,
			       cluster->active_cpus, need);
		cpu_hotplug_disable();
		spin_lock_irqsave(&core_ctl_force_lock, flags);
		if (cluster->active_cpus > need) {
			cpumask_clear(&cpu_pause_res);
			cpu_pause_res = try_to_pause(cluster, need);
		} else if (cluster->active_cpus < need) {
			cpumask_clear(&cpu_resume_res);
			cpu_resume_res = try_to_resume(cluster, need);
		}
		spin_unlock_irqrestore(&core_ctl_force_lock, flags);
		if (!cpumask_empty(&cpu_pause_res))
			pr_info("[Core Pause] pause_res=0x%lx online=0x%lx paused=0x%lx\n",
				cpumask_bits(&cpu_pause_res)[0],
				cpumask_bits(cpu_online_mask)[0],
				cpumask_bits(&__cpu_pause_mask)[0]);
		if (!cpumask_empty(&cpu_resume_res))
			pr_info("[Core Pause] resume_res=0x%lx online=0x%lx paused=0x%lx\n",
				cpumask_bits(&cpu_resume_res)[0],
				cpumask_bits(cpu_online_mask)[0],
				cpumask_bits(&__cpu_pause_mask)[0]);
		cpu_hotplug_enable();
	}
}

static int try_core_ctl(void *data)
{
	struct cluster_data *cluster = data;
	unsigned long flags;

	while (!kthread_should_stop()) {
		set_current_state(TASK_INTERRUPTIBLE);
		spin_lock_irqsave(&cluster->pending_lock, flags);
		if (!cluster->pending) {
			spin_unlock_irqrestore(&cluster->pending_lock, flags);
			schedule();
			if (kthread_should_stop())
				break;
			spin_lock_irqsave(&cluster->pending_lock, flags);
		}
		set_current_state(TASK_RUNNING);
		cluster->pending = false;
		spin_unlock_irqrestore(&cluster->pending_lock, flags);
		do_core_ctl(cluster);
	}
	return 0;
}

/* ---- exported controls ---- */

int core_ctl_force_pause_cpu(unsigned int cpu, bool is_pause)
{
	int ret;
	unsigned long flags;
	struct cpu_data *c;
	struct cluster_data *cluster;

	if (cpu >= nr_cpu_ids)
		return -EINVAL;
	if (!cpu_online(cpu) || !cpu_active(cpu))
		return -EBUSY;

	cpu_hotplug_disable();
	if (is_pause && !test_disable_cpu(cpu)) {
		cpu_hotplug_enable();
		pr_info("%s: force pause failed, retain cpus should >= 2\n", TAG);
		return -EBUSY;
	}

	c = &per_cpu(cpu_state, cpu);
	cluster = c->cluster;
	spin_lock_irqsave(&core_ctl_force_lock, flags);
	if (is_pause)
		ret = sched_pause_cpu(cpu);
	else
		ret = sched_resume_cpu(cpu);
	if (ret) {
		goto unlock;
	}
	if (cluster) {
		spin_lock(&state_lock);
		c->force_paused = is_pause;
		if (c->paused_by_cc) {
			c->paused_by_cc = false;
			if (cluster->nr_paused_cpus)
				cluster->nr_paused_cpus--;
		}
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
		spin_unlock(&state_lock);
	}
	if (is_pause) {
		atomic64_inc(&stat_pause_ok);
		pr_info("Pause success: cpu=%u paused=0x%lx online=0x%lx\n",
			cpu, cpumask_bits(&__cpu_pause_mask)[0],
			cpumask_bits(cpu_online_mask)[0]);
	} else {
		atomic64_inc(&stat_resume_ok);
		pr_info("Resume success: cpu=%u paused=0x%lx online=0x%lx\n",
			cpu, cpumask_bits(&__cpu_pause_mask)[0],
			cpumask_bits(cpu_online_mask)[0]);
	}
unlock:
	spin_unlock_irqrestore(&core_ctl_force_lock, flags);
	if (ret < 0)
		atomic64_inc(&stat_pause_fail);
	cpu_hotplug_enable();
	return ret;
}
EXPORT_SYMBOL(core_ctl_force_pause_cpu);

int core_ctl_enable_policy(unsigned int policy)
{
	unsigned long flags;
	unsigned int old;

	spin_lock_irqsave(&state_lock, flags);
	old = enable_policy;
	enable_policy = policy;
	spin_unlock_irqrestore(&state_lock, flags);
	if (old != policy)
		pr_info("%s: Change policy from %d to %d successfully.\n",
			TAG, old, policy);
	return 0;
}
EXPORT_SYMBOL(core_ctl_enable_policy);

int core_ctl_set_boost(bool boost)
{
	int ret = 0;
	unsigned long flags;
	unsigned int i;
	bool changed = false;

	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < num_clusters; i++) {
		struct cluster_data *cluster = &cluster_state[i];

		if (boost) {
			if (!cluster->boost) {
				cluster->boost = 1;
				changed = true;
			}
		} else if (cluster->boost) {
			cluster->boost = 0;
			changed = true;
		} else {
			ret = -EINVAL;
			break;
		}
	}
	spin_unlock_irqrestore(&state_lock, flags);
	if (changed)
		for (i = 0; i < num_clusters; i++)
			apply_demand(&cluster_state[i]);
	return ret;
}
EXPORT_SYMBOL(core_ctl_set_boost);

int core_ctl_set_limit_cpus(unsigned int cid, unsigned int min,
			    unsigned int max)
{
	struct cluster_data *cluster;
	unsigned long flags;

	if (cid >= num_clusters || max < min)
		return -EINVAL;
	spin_lock_irqsave(&state_lock, flags);
	cluster = &cluster_state[cid];
	max = min(max, cluster->num_cpus);
	min = min(min, max);
	cluster->max_cpus = max;
	cluster->min_cpus = min;
	spin_unlock_irqrestore(&state_lock, flags);
	wake_up_core_ctl_thread(cluster);
	return 0;
}
EXPORT_SYMBOL(core_ctl_set_limit_cpus);

int core_ctl_set_min_cpus(unsigned int cid, unsigned int min)
{
	if (cid >= num_clusters)
		return -EINVAL;
	set_min_cpus(&cluster_state[cid], min);
	return 0;
}
EXPORT_SYMBOL(core_ctl_set_min_cpus);

int core_ctl_set_max_cpus(unsigned int cid, unsigned int max)
{
	if (cid >= num_clusters)
		return -EINVAL;
	set_max_cpus(&cluster_state[cid], max);
	return 0;
}
EXPORT_SYMBOL(core_ctl_set_max_cpus);

static void set_offline_throttle_ms(struct cluster_data *cluster,
				    unsigned int val)
{
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	cluster->offline_throttle_ms = val;
	spin_unlock_irqrestore(&state_lock, flags);
	apply_demand(cluster);
}

int core_ctl_set_offline_throttle_ms(unsigned int cid,
				     unsigned int throttle_ms)
{
	if (cid >= num_clusters)
		return -EINVAL;
	set_offline_throttle_ms(&cluster_state[cid], throttle_ms);
	return 0;
}
EXPORT_SYMBOL(core_ctl_set_offline_throttle_ms);

static inline void set_not_preferred_locked(int cpu, bool enable)
{
	struct cpu_data *c;
	struct cluster_data *cluster;

	if (cpu < 0 || cpu >= nr_cpu_ids)
		return;
	c = &per_cpu(cpu_state, cpu);
	cluster = c->cluster;
	if (enable) {
		if (!c->not_preferred) {
			c->not_preferred = true;
			if (cluster)
				cluster->nr_not_preferred_cpus++;
		}
	} else if (c->not_preferred) {
		c->not_preferred = false;
		if (cluster && cluster->nr_not_preferred_cpus)
			cluster->nr_not_preferred_cpus--;
	}
}

int core_ctl_set_not_preferred(unsigned int not_preferred_cpus)
{
	unsigned long flags;
	int i;

	if (nr_cpu_ids < 32 &&
	    not_preferred_cpus > (unsigned int)((1U << nr_cpu_ids) - 1))
		return -EINVAL;
	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < nr_cpu_ids; i++)
		set_not_preferred_locked(i,
					 !!(not_preferred_cpus & BIT(i)));
	spin_unlock_irqrestore(&state_lock, flags);
	return 0;
}
EXPORT_SYMBOL_GPL(core_ctl_set_not_preferred);

static int set_up_thres(struct cluster_data *cluster, unsigned int val)
{
	unsigned long flags;
	unsigned int old;
	bool changed = false;

	if (val > 100)
		return -EINVAL;
	spin_lock_irqsave(&state_lock, flags);
	old = cluster->up_thres;
	if (old != val) {
		if (cluster->cluster_id < OVER_THRES_SIZE)
			ctl_over_thres[cluster->cluster_id] = val;
		cluster->up_thres = val;
		if (cluster->cluster_id + 1 < num_clusters)
			cluster_state[cluster->cluster_id + 1].down_thres =
				val;
		changed = true;
	}
	spin_unlock_irqrestore(&state_lock, flags);
	if (changed)
		ctl_over_thresh_chg_notify();
	return 0;
}

int core_ctl_set_up_thres(int cid, unsigned int val)
{
	if (cid < 0 || cid >= (int)num_clusters || val > MAX_BTASK_THRESH)
		return -EINVAL;
	return set_up_thres(&cluster_state[cid], val);
}
EXPORT_SYMBOL(core_ctl_set_up_thres);

static void set_cpu_busy_up_thres(struct cluster_data *cluster,
				  unsigned int val)
{
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	cluster->cpu_busy_up_thres = val;
	cluster->cpu_busy_down_thres = val > 20 ? val - 20 : 0;
	spin_unlock_irqrestore(&state_lock, flags);
}

int core_ctl_set_cpu_busy_thres(unsigned int cid, unsigned int pct)
{
	if (cid >= num_clusters || pct > 100)
		return -EINVAL;
	set_cpu_busy_up_thres(&cluster_state[cid], pct);
	return 0;
}
EXPORT_SYMBOL(core_ctl_set_cpu_busy_thres);

void core_ctl_update_active_cpu(unsigned int cpu)
{
	struct cluster_data *cluster;
	unsigned long flags;

	if (cpu >= nr_cpu_ids)
		return;
	spin_lock_irqsave(&state_lock, flags);
	cluster = ctl_find_cluster(cpu);
	if (cluster)
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	spin_unlock_irqrestore(&state_lock, flags);
}
EXPORT_SYMBOL(core_ctl_update_active_cpu);

/* ---- sysfs attributes ---- */

struct core_ctl_attr {
	struct attribute attr;
	ssize_t (*show)(const struct cluster_data *state, char *buf);
	ssize_t (*store)(struct cluster_data *state, const char *buf,
			 size_t count);
};

static ssize_t show_min_cpus(const struct cluster_data *state, char *buf)
{
	return sysfs_emit(buf, "%u\n", state->min_cpus);
}

static ssize_t store_min_cpus(struct cluster_data *state, const char *buf,
			      size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	set_min_cpus((struct cluster_data *)state, val);
	return count;
}

static ssize_t show_max_cpus(const struct cluster_data *state, char *buf)
{
	return sysfs_emit(buf, "%u\n", state->max_cpus);
}

static ssize_t store_max_cpus(struct cluster_data *state, const char *buf,
			      size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	set_max_cpus((struct cluster_data *)state, val);
	return count;
}

static ssize_t show_offline_throttle_ms(const struct cluster_data *state,
					char *buf)
{
	return sysfs_emit(buf, "%lld\n", state->offline_throttle_ms);
}

static ssize_t store_offline_throttle_ms(struct cluster_data *state,
					 const char *buf, size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	set_offline_throttle_ms((struct cluster_data *)state, val);
	return count;
}

static ssize_t show_up_thres(const struct cluster_data *state, char *buf)
{
	return sysfs_emit(buf, "%u\n", state->up_thres);
}

static ssize_t store_up_thres(struct cluster_data *state, const char *buf,
			      size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	if (state->cluster_id >= num_clusters - 1)
		return -EINVAL;
	if (val > MAX_BTASK_THRESH)
		return -EINVAL;
	if (set_up_thres((struct cluster_data *)state, val))
		return -EINVAL;
	return count;
}

static ssize_t show_not_preferred(const struct cluster_data *state, char *buf)
{
	unsigned long flags;
	ssize_t count = 0;
	unsigned int cpu;

	spin_lock_irqsave(&state_lock, flags);
	for_each_cpu(cpu, &state->cpu_mask) {
		struct cpu_data *c = &per_cpu(cpu_state, cpu);

		count += sysfs_emit_at(buf, count, "CPU#%u: %u\n",
				       c->cpu, c->not_preferred);
	}
	spin_unlock_irqrestore(&state_lock, flags);
	return count;
}

static ssize_t store_not_preferred(struct cluster_data *state,
				   const char *buf, size_t count)
{
	unsigned int val[ROTHKO_CTL_MAX_CPUS_PER_CLUSTER];
	unsigned long flags;
	unsigned int i;
	int ret;

	ret = sscanf(buf, "%u %u %u %u %u %u %u %u",
		     &val[0], &val[1], &val[2], &val[3],
		     &val[4], &val[5], &val[6], &val[7]);
	if (ret != (int)state->num_cpus)
		return -EINVAL;
	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < state->num_cpus; i++)
		set_not_preferred_locked(state->first_cpu + i,
					 val[i] != 0);
	spin_unlock_irqrestore(&state_lock, flags);
	return count;
}

static ssize_t show_core_ctl_boost(const struct cluster_data *state,
				   char *buf)
{
	return sysfs_emit(buf, "%u\n", state->boost);
}

static ssize_t store_core_ctl_boost(struct cluster_data *state,
				    const char *buf, size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	if (state->cluster_id != 0 || val > 1)
		return -EINVAL;
	core_ctl_set_boost(val != 0);
	return count;
}

static ssize_t show_enable(const struct cluster_data *state, char *buf)
{
	return sysfs_emit(buf, "%u\n", state->enable);
}

static ssize_t store_enable(struct cluster_data *state, const char *buf,
			    size_t count)
{
	unsigned int val;
	bool bval;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	bval = val != 0;
	if (bval != state->enable) {
		state->enable = bval;
		apply_demand((struct cluster_data *)state);
	}
	return count;
}

static ssize_t show_thermal_up_thres(const struct cluster_data *state,
				     char *buf)
{
	return sysfs_emit(buf, "%u\n", state->thermal_up_thres);
}

static ssize_t show_cpu_busy_up_thres(const struct cluster_data *state,
				      char *buf)
{
	return sysfs_emit(buf, "%u\n", state->cpu_busy_up_thres);
}

static ssize_t store_cpu_busy_up_thres(struct cluster_data *state,
				       const char *buf, size_t count)
{
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	if (state->cluster_id >= num_clusters - 1)
		return -EINVAL;
	if (val > MAX_BTASK_THRESH)
		val = MAX_BTASK_THRESH;
	set_cpu_busy_up_thres((struct cluster_data *)state, val);
	return count;
}

static ssize_t show_global_state(const struct cluster_data *state, char *buf)
{
	unsigned long flags;
	unsigned int cpu;
	ssize_t count = 0;

	spin_lock_irqsave(&state_lock, flags);
	if (state->inited) {
		count += sysfs_emit_at(buf, count, "Cluster%u\n",
				       state->cluster_id);
		count += sysfs_emit_at(buf, count, "\tFirst CPU: %u\n",
				       state->first_cpu);
		count += sysfs_emit_at(buf, count, "\tActive CPUs: %u\n",
				       ctl_get_active_cpu_count(state));
		count += sysfs_emit_at(buf, count, "\tNeed CPUs: %u\n",
				       state->need_cpus);
		count += sysfs_emit_at(buf, count,
				       "\tNR Paused CPUs(pause by core_ctl): %u\n",
				       state->nr_paused_cpus);
	}
	for_each_cpu(cpu, &state->cpu_mask) {
		struct cpu_data *c = &per_cpu(cpu_state, cpu);

		count += sysfs_emit_at(buf, count, "CPU%u\n", cpu);
		count += sysfs_emit_at(buf, count, "\tOnline: %u\n",
				       cpu_online(cpu));
		count += sysfs_emit_at(buf, count, "\tPaused: %u\n",
				       rothko_cpu_paused(cpu));
		count += sysfs_emit_at(buf, count,
				       "\tPaused by core_ctl: %u\n",
				       c->paused_by_cc);
		count += sysfs_emit_at(buf, count, "\tCPU utils(%%): %u\n",
				       c->cpu_util_pct);
		count += sysfs_emit_at(buf, count, "\tIs busy: %u\n",
				       c->is_busy);
		count += sysfs_emit_at(buf, count, "\tNot preferred: %u\n",
				       c->not_preferred);
	}
	spin_unlock_irqrestore(&state_lock, flags);
	return count;
}

#define core_ctl_attr_rw(_name) \
	static struct core_ctl_attr _name = \
		__ATTR(_name, 0600, show_##_name, store_##_name)
#define core_ctl_attr_ro(_name) \
	static struct core_ctl_attr _name = \
		__ATTR(_name, 0400, show_##_name, NULL)

core_ctl_attr_rw(min_cpus);
core_ctl_attr_rw(max_cpus);
core_ctl_attr_rw(offline_throttle_ms);
core_ctl_attr_rw(up_thres);
core_ctl_attr_rw(not_preferred);
core_ctl_attr_rw(core_ctl_boost);
core_ctl_attr_rw(enable);
core_ctl_attr_ro(global_state);
core_ctl_attr_ro(thermal_up_thres);
core_ctl_attr_rw(cpu_busy_up_thres);

static struct attribute *core_ctl_default_attrs[] = {
	&min_cpus.attr,
	&max_cpus.attr,
	&offline_throttle_ms.attr,
	&up_thres.attr,
	&not_preferred.attr,
	&core_ctl_boost.attr,
	&enable.attr,
	&global_state.attr,
	&thermal_up_thres.attr,
	&cpu_busy_up_thres.attr,
	NULL,
};

static const struct attribute_group core_ctl_attr_group = {
	.attrs = core_ctl_default_attrs,
};

static const struct attribute_group *core_ctl_default_groups[] = {
	&core_ctl_attr_group,
	NULL,
};

static ssize_t core_ctl_sysfs_show(struct kobject *kobj,
				   struct attribute *attr, char *buf)
{
	struct cluster_data *data = container_of(kobj, struct cluster_data,
						 kobj);
	struct core_ctl_attr *cattr = container_of(attr,
						   struct core_ctl_attr, attr);
	if (!cattr->show)
		return -EIO;
	return cattr->show(data, buf);
}

static ssize_t core_ctl_sysfs_store(struct kobject *kobj,
				    struct attribute *attr,
				    const char *buf, size_t count)
{
	struct cluster_data *data = container_of(kobj, struct cluster_data,
						 kobj);
	struct core_ctl_attr *cattr = container_of(attr,
						   struct core_ctl_attr, attr);
	if (!cattr->store)
		return -EIO;
	return cattr->store(data, buf, count);
}

static const struct sysfs_ops core_ctl_sysfs_ops = {
	.show = core_ctl_sysfs_show,
	.store = core_ctl_sysfs_store,
};

static void core_ctl_kobj_release(struct kobject *kobj)
{
}

static struct kobj_type ktype_core_ctl = {
	.release = core_ctl_kobj_release,
	.sysfs_ops = &core_ctl_sysfs_ops,
	.default_groups = core_ctl_default_groups,
};

/* ---- cluster setup ---- */

static int ctl_cluster_init(const struct cpumask *mask)
{
	struct device *dev;
	struct cluster_data *cluster;
	unsigned int first_cpu = cpumask_first(mask);
	unsigned int cpu, cid;
	int ret = 0;

	if (num_clusters >= ROTHKO_CTL_MAX_CLUSTERS)
		return -EINVAL;
	cid = num_clusters;
	cluster = &cluster_state[cid];
	cluster->cluster_id = cid;
	cpumask_copy(&cluster->cpu_mask, mask);
	cluster->num_cpus = cpumask_weight(mask);
	if (!cluster->num_cpus ||
	    cluster->num_cpus > ROTHKO_CTL_MAX_CPUS_PER_CLUSTER)
		return -EINVAL;
	cluster->first_cpu = first_cpu;
	cluster->min_cpus = min(default_min_cpus[cid & 3], cluster->num_cpus);
	cluster->max_cpus = cluster->num_cpus;
	cluster->need_cpus = cluster->num_cpus;
	cluster->new_need_cpus = cluster->num_cpus;
	cluster->up_thres = 100;
	cluster->thermal_up_thres = 80;
	cluster->cpu_busy_up_thres = default_busy_up_thres[cid & 3];
	cluster->cpu_busy_down_thres =
		cluster->cpu_busy_up_thres > 20 ?
		cluster->cpu_busy_up_thres - 20 : 0;
	cluster->offline_throttle_ms = 100;
	cluster->next_offline_time = ktime_to_ms(ktime_get()) + 100;
	cluster->enable = true;
	cluster->active_cpus = cluster->num_cpus;
	cluster->inited = true;
	spin_lock_init(&cluster->pending_lock);

	for_each_cpu(cpu, mask) {
		struct cpu_data *state = &per_cpu(cpu_state, cpu);

		state->cluster = cluster;
		state->cpu = cpu;
	}

	dev = get_cpu_device(first_cpu);
	if (dev) {
		kobject_init(&cluster->kobj, &ktype_core_ctl);
		ret = kobject_add(&cluster->kobj, &dev->kobj, "core_ctl");
		if (ret) {
			pr_warn("kobject_add core_ctl on cpu%u failed: %d\n",
				first_cpu, ret);
			kobject_put(&cluster->kobj);
		}
	}
	num_clusters++;
	return 0;
}

static int ctl_init_clusters(void)
{
	unsigned int cpu;
	cpumask_t mask;

	for (cpu = cpumask_first(cpu_possible_mask);
	     cpu < nr_cpu_ids;
	     cpu = cpumask_next(cpu, cpu_possible_mask)) {
		struct cpufreq_policy *policy;
		unsigned int last;

		policy = cpufreq_cpu_get(cpu);
		if (!policy)
			continue;
		cpumask_and(&mask, policy->related_cpus, cpu_possible_mask);
		if (!cpumask_empty(&mask))
			ctl_cluster_init(&mask);
		last = cpumask_last(policy->related_cpus);
		cpufreq_cpu_put(policy);
		if (last > cpu)
			cpu = last;
	}
	if (!num_clusters) {
		cpumask_copy(&mask, cpu_possible_mask);
		ctl_cluster_init(&mask);
	}
	if (!num_clusters)
		return -ENODEV;
	return 0;
}

static void ctl_finalize_clusters(void)
{
	unsigned int cid, cpu;
	struct sched_param param = { .sched_priority = MAX_RT_PRIO - 1 };

	for (cid = 0; cid < num_clusters; cid++) {
		struct cluster_data *cluster = &cluster_state[cid];
		unsigned long max_cap = 0;

		for_each_cpu(cpu, &cluster->cpu_mask) {
			unsigned long cap = rothko_sched_cpu_capacity_orig(cpu);

			if (cap > max_cap)
				max_cap = cap;
		}
		ctl_cluster_max_cap[cid] = max_cap ? max_cap : 1024;

		if (cid == num_clusters - 1) {
			cluster->up_thres = INT_MAX;
		} else {
			cluster->up_thres = get_over_threshold(cid);
		}
		cluster->down_thres = cid == 0 ? INT_MAX :
			get_over_threshold(cid - 1);
		if (cid == 2) {
			cluster->thermal_degree_thres = 65000;
			cluster->thermal_up_thres = INT_MAX;
		} else {
			cluster->thermal_degree_thres = INT_MAX;
			cluster->thermal_up_thres = 80;
		}

		cluster->core_ctl_thread = kthread_run(try_core_ctl, cluster,
						       "core_ctl_v3/%u",
						       cluster->first_cpu);
		if (IS_ERR(cluster->core_ctl_thread)) {
			pr_warn("failed to create core_ctl thread for cluster %u\n",
				cid);
			cluster->core_ctl_thread = NULL;
		} else {
			sched_setscheduler_nocheck(cluster->core_ctl_thread,
						   SCHED_FIFO, &param);
		}
		ctl_update_cluster_active(cluster);
	}
}

/* ---- cpu hotplug ---- */

static int ctl_cpuhp_state(unsigned int cpu, bool online)
{
	struct cpu_data *state = &per_cpu(cpu_state, cpu);
	struct cluster_data *cluster = state->cluster;
	unsigned int need;
	bool do_wakeup, resume = false;
	unsigned long flags;
	cpumask_t req;

	if (!cluster || !cluster->inited)
		return 0;

	spin_lock_irqsave(&state_lock, flags);
	if (online) {
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	} else {
		if (state->paused_by_cc) {
			state->paused_by_cc = false;
			if (cluster->nr_paused_cpus)
				cluster->nr_paused_cpus--;
			resume = true;
		}
		if (rothko_cpu_paused(cpu))
			resume = true;
		state->cpu_util_pct = 0;
		state->force_paused = false;
		cluster->active_cpus = ctl_get_active_cpu_count(cluster);
	}
	need = apply_limits(cluster, cluster->need_cpus);
	do_wakeup = adjustment_possible(cluster, need);
	spin_unlock_irqrestore(&state_lock, flags);

	if (resume) {
		cpumask_clear(&req);
		cpumask_set_cpu(cpu, &req);
		resume_cpus(&req);
	}
	if (do_wakeup)
		wake_up_core_ctl_thread(cluster);
	return 0;
}

static int core_ctl_prepare_online_cpu(unsigned int cpu)
{
	return ctl_cpuhp_state(cpu, true);
}

static int core_ctl_prepare_dead_cpu(unsigned int cpu)
{
	return ctl_cpuhp_state(cpu, false);
}

/* ---- proc interface ---- */

static int core_ctl_show(struct seq_file *m, void *v)
{
	return 0;
}

static int core_ctl_open(struct inode *inode, struct file *file)
{
	return single_open(file, core_ctl_show, inode->i_private);
}

static long core_ioctl_impl(struct file *filp, unsigned int cmd,
			    unsigned long arg)
{
	struct core_ctl_pkg pkg;
	int ret = 0;

	atomic64_inc(&stat_ioctl);
	if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
		return -EFAULT;

	switch (cmd) {
	case CORE_CTL_FORCE_RESUME_CPU:
		ret = core_ctl_force_pause_cpu(pkg.cpu, false);
		break;
	case CORE_CTL_FORCE_PAUSE_CPU:
		ret = core_ctl_force_pause_cpu(pkg.cpu,
					       pkg.is_pause != 0);
		break;
	case CORE_CTL_SET_OFFLINE_THROTTLE_MS:
		ret = core_ctl_set_offline_throttle_ms(pkg.cid,
						       pkg.throttle_ms);
		break;
	case CORE_CTL_SET_LIMIT_CPUS:
		ret = core_ctl_set_limit_cpus(pkg.cid, pkg.min, pkg.max);
		break;
	case CORE_CTL_SET_NOT_PREFERRED:
		ret = core_ctl_set_not_preferred(pkg.not_preferred_cpus);
		break;
	case CORE_CTL_SET_BOOST:
		ret = core_ctl_set_boost(pkg.boost != 0);
		break;
	case CORE_CTL_SET_UP_THRES:
		ret = core_ctl_set_up_thres(pkg.cid, pkg.thres);
		break;
	case CORE_CTL_ENABLE_POLICY:
		ret = core_ctl_enable_policy(pkg.enable_policy);
		break;
	case CORE_CTL_SET_CPU_BUSY_THRES:
		ret = core_ctl_set_cpu_busy_thres(pkg.cid, pkg.thres);
		break;
	default:
		pr_info("unknown cmd 0x%x\n", cmd);
		ret = -1;
		break;
	}
	return ret;
}

static long core_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	return core_ioctl_impl(filp, cmd, arg);
}

static const struct proc_ops core_ctl_fops = {
	.proc_ioctl = core_ioctl,
#ifdef CONFIG_COMPAT
	.proc_compat_ioctl = core_ioctl,
#endif
	.proc_open = core_ctl_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int core_ctl_stats_show(struct seq_file *m, void *v)
{
	unsigned int i;

	seq_printf(m, "clusters=%u policy_enable=%u paused_mask=0x%lx\n",
		   num_clusters, enable_policy,
		   cpumask_bits(&__cpu_pause_mask)[0]);
	seq_printf(m, "pause_ok=%lld resume_ok=%lld pause_fail=%lld ioctl=%lld\n",
		   atomic64_read(&stat_pause_ok),
		   atomic64_read(&stat_resume_ok),
		   atomic64_read(&stat_pause_fail),
		   atomic64_read(&stat_ioctl));
	for (i = 0; i < num_clusters; i++) {
		struct cluster_data *c = &cluster_state[i];

		seq_printf(m, "cluster%u first_cpu=%u num=%u min=%u max=%u active=%u pause_cc=%u boost=%u enable=%u\n",
			   c->cluster_id, c->first_cpu, c->num_cpus,
			   c->min_cpus, c->max_cpus, c->active_cpus,
			   c->nr_paused_cpus, c->boost, c->enable);
	}
	return 0;
}

static int core_ctl_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, core_ctl_stats_show, inode->i_private);
}

static const struct proc_ops core_ctl_stats_fops = {
	.proc_open = core_ctl_stats_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

/* ---- module parameters ---- */

static int set_core_ctl_policy(const char *buf,
			       const struct kernel_param *kp)
{
	unsigned int val;
	int ret = kstrtouint(buf, 0, &val);

	if (ret)
		return ret;
	if (val >= POLICY_CNT)
		return -EINVAL;
	return core_ctl_enable_policy(val);
}

static const struct kernel_param_ops ctl_policy_ops = {
	.set = set_core_ctl_policy,
	.get = param_get_uint,
};

param_check_uint(policy_enable, &enable_policy);
module_param_cb(policy_enable, &ctl_policy_ops, &enable_policy, 0600);
MODULE_PARM_DESC(policy_enable, "echo cpu pause policy if needed");
module_param_named(debug_enable, debug_enable, bool, 0600);
module_param_named(periodic_debug_enable, periodic_debug_enable, uint, 0600);
module_param_named(periodic_debug_delay, periodic_debug_delay, int, 0600);

static int __init core_ctl_init(void)
{
	struct proc_dir_entry *parent, *pe;
	int ret, hpstate_dead, hpstate_online;

	rothko_sched_pause_init();

	hpstate_dead = cpuhp_setup_state(CPUHP_AP_ONLINE_DYN,
					 "core_ctl/cpu_pause:dead",
					 NULL, core_ctl_prepare_dead_cpu);
	if (hpstate_dead < 0)
		pr_warn("fail to setup cpuhp_dead: %d\n", hpstate_dead);
	hpstate_online = cpuhp_setup_state(CPUHP_AP_ONLINE_DYN,
					   "core_ctl/cpu_pause:online",
					   core_ctl_prepare_online_cpu, NULL);
	if (hpstate_online < 0)
		pr_warn("fail to setup cpuhp_online: %d\n", hpstate_online);

	ret = ctl_init_clusters();
	if (ret) {
		pr_err("cluster init failed: %d\n", ret);
		return 0;
	}
	ctl_finalize_clusters();
	ctl_sched_avg_init();

	register_trace_android_vh_scheduler_tick(core_ctl_tick, NULL);
	register_trace_android_rvh_enqueue_task_fair(ctl_enqueue_task_fair,
						     NULL);
	register_trace_android_rvh_dequeue_task_fair(ctl_dequeue_task_fair,
						     NULL);
	register_trace_pelt_se_tp(ctl_pelt_se_tp, NULL);
	register_trace_sched_update_nr_running_tp(
		ctl_sched_update_nr_running, NULL);

	parent = proc_mkdir("cpumgr", NULL);
	if (parent) {
		pe = proc_create("core_ioctl", 0660, parent, &core_ctl_fops);
		if (!pe)
			pr_err("Could not create /proc/cpumgr/core_ioctl\n");
		pe = proc_create("core_stats", 0444, parent,
				 &core_ctl_stats_fops);
		if (!pe)
			pr_warn("Could not create /proc/cpumgr/core_stats\n");
	} else {
		pr_err("Could not create /proc/cpumgr\n");
	}

	pr_info("core_ctl ready: clusters=%u\n", num_clusters);
	return 0;
}
late_initcall(core_ctl_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Mediatek core_ctl (rothko 6.18 port)");
MODULE_AUTHOR("Mediatek Inc. / rothko port");
