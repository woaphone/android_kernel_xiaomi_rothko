// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi Metis userspace ABI compatibility driver for Linux 6.18 (rothko).
 *
 * Exposes:
 *   - /dev/metis       (u:object_r:migt_dev:s0, mode 0666)
 *   - /dev/metis_link  (u:object_r:migt_dev:s0, mode 0666)
 *   - /sys/module/metis/parameters/<attr> (version, common_persist_vip_task, etc.)
 *
 * Verified against stock rothko 6.1 metis.ko and init.mt6989.rc:
 *   - metis_ioctl dispatches on _IOC_NR(cmd) in 0x00..0x12; cases 0x07..0x0a
 *     pass an 8-byte user payload { s32 pid; u32 val; }.
 *   - metis_link_ioctl dispatches on _IOC_NR(cmd) in 0x00..0x04; case 0x00
 *     passes an 8-byte user payload { s32 pid; u32 flags; }.
 *
 * Rothko built-in policy uses per-task OEM storage for scheduling hints.
 */

#define pr_fmt(fmt) "xiaomi-metis: " fmt

#include <linux/atomic.h>
#include <linux/rothko_metis.h>
#include <linux/bitops.h>
#include <linux/cpufreq.h>
#include <linux/jiffies.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/pm_qos.h>
#include <linux/sched/clock.h>
#include <linux/sched/signal.h>
#include <linux/smp.h>
#include <linux/workqueue.h>
#include <linux/sched/task.h>
#include <linux/threads.h>
#include <linux/cred.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/plist.h>
#include <linux/rwsem.h>
#include <linux/rtmutex.h>
#include <linux/futex.h>
#include <linux/rcupdate.h>
#include <linux/refcount.h>
#include <linux/sched/prio.h>
#include <trace/hooks/vendor_hooks.h>
#include <trace/hooks/binder.h>
#include <trace/hooks/futex.h>
#include <trace/hooks/rwsem.h>
#include <trace/hooks/dtask.h>
#include "../../../drivers/android/binder_internal.h"
#include "../../../kernel/futex/futex.h"

#define METIS_MAX_IOCTL_COPY	256U
#define METIS_PARAM_STR_LEN	256U

struct metis_req_u64 {
	s32 pid;
	u32 val;
};

static DEFINE_MUTEX(metis_state_lock);
static struct metis_req_u64 metis_last_vip;
static struct metis_req_u64 metis_last_link;
static atomic64_t metis_ioctl_count = ATOMIC64_INIT(0);
static atomic64_t metis_link_ioctl_count = ATOMIC64_INIT(0);
static int metis_ui_last_cpu = -1;
static int metis_ren_last_cpu = -1;
static int metis_sf_last_cpu = -1;
static int metis_hwc_last_cpu = -1;
static int metis_foreground_uid;
static struct pid *metis_foreground_tgid;
static u64 metis_frame_boost_start;
static u64 metis_vtask_monitor_beg;
static u64 metis_vtask_monitor_end;
static bool metis_vtask_monitor;

/*
 * Module parameters under /sys/module/metis/parameters/attr-name.
 * Permissions must not include world-write (0002) to satisfy
 * VERIFY_OCTAL_PERMISSIONS; init.mt6989.rc adjusts modes if needed.
 */
static char metis_version[64] = "4.0";
module_param_string(version, metis_version, sizeof(metis_version), 0644);

static char common_persist_vip_task[METIS_PARAM_STR_LEN];
module_param_string(common_persist_vip_task, common_persist_vip_task,
		    sizeof(common_persist_vip_task), 0664);

static unsigned int mi_fboost_enable = 1;

static unsigned int mi_freq_enable = 1;
module_param(mi_freq_enable, uint, 0664);

static unsigned int mi_switch_enable = 1;
module_param(mi_switch_enable, uint, 0664);

static unsigned int in_perf_mod;
module_param(in_perf_mod, uint, 0664);

static unsigned int metis_debug;
module_param(metis_debug, uint, 0664);

static unsigned int mi_boost_duration = 50;
module_param(mi_boost_duration, uint, 0664);

static unsigned int mi_viptask_balance = 1;
module_param(mi_viptask_balance, uint, 0664);

static unsigned int vip_link_enable = 1;
module_param(vip_link_enable, uint, 0664);

static unsigned int vip_link_async_binder = 1;
module_param(vip_link_async_binder, uint, 0664);

static unsigned int mi_link_enable = 1;
module_param(mi_link_enable, uint, 0664);

static unsigned int mi_async_binder_link_enable = 1;
module_param(mi_async_binder_link_enable, uint, 0664);

static unsigned int is_break_enable;
module_param(is_break_enable, uint, 0664);

static unsigned int speed_touch_enable;
static unsigned int trace_motion_event;
#ifndef ROTHKO_TASK_POLICY
module_param(mi_fboost_enable, uint, 0664);
module_param(speed_touch_enable, uint, 0664);
module_param(trace_motion_event, uint, 0664);
#endif

static int cold_start_app_tgid;
static int metis_coldstart_set(const char *val, const struct kernel_param *kp)
{
	struct task_struct *p;
	int pid, tgid = 0, ret;

	ret = kstrtoint(val, 10, &pid);
	if (ret)
		return ret;
	if (pid < 0)
		return -EINVAL;
	if (pid) {
		rcu_read_lock();
		p = find_task_by_vpid(pid);
		if (p)
			tgid = READ_ONCE(p->tgid);
		rcu_read_unlock();
		if (!tgid)
			return -ESRCH;
	}
	WRITE_ONCE(cold_start_app_tgid, tgid);
	return 0;
}

static int metis_coldstart_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(cold_start_app_tgid));
}

static const struct kernel_param_ops metis_coldstart_ops = {
	.set = metis_coldstart_set,
	.get = metis_coldstart_get,
};
module_param_cb(cold_start_app_tgid, &metis_coldstart_ops,
		&cold_start_app_tgid, 0664);

static unsigned int protect_cs;
module_param(protect_cs, uint, 0664);

static unsigned int cluaff_control;
module_param(cluaff_control, uint, 0664);

static unsigned int minor_window_app;
module_param(minor_window_app, uint, 0664);

static unsigned int reset_clus_affinity_uidlist;

static unsigned int reset_rebind_task;

#define METIS_STR_PARAM(_name)						\
static char _name##_buf[METIS_PARAM_STR_LEN];				\
module_param_string(_name, _name##_buf, sizeof(_name##_buf), 0664)

#ifdef ROTHKO_TASK_POLICY
/*
 * Private VIP reason bits stored in task_struct::android_oem_data1[4].
 * kernel/sched only tests the slot for non-zero, so any set reason marks the
 * task as VIP while independent callers can clear their own reason bit.
 */
#define METIS_VIP_DYNAMIC	BIT(0)
#define METIS_VIP_UI		BIT(1)
#define METIS_VIP_RENDER	BIT(2)
#define METIS_VIP_LINK		BIT(3)
#define METIS_VIP_ASYNC_BINDER	BIT(4)
#define METIS_VIP_COLDSTART	BIT(5)
#define METIS_VIP_SPEED_TOUCH	BIT(6)
#define METIS_VIP_STATIC	BIT(7)
#define METIS_VIP_TRACK_MASK	GENMASK_ULL(15, 0)

struct metis_deadline {
	unsigned long next;
	bool have_next;
};

static void metis_note_deadline(struct metis_deadline *d, unsigned long expires)
{
	if (!d->have_next || time_before(expires, d->next)) {
		d->next = expires;
		d->have_next = true;
	}
}

static void metis_schedule_deadline(struct delayed_work *work,
				    const struct metis_deadline *d)
{
	unsigned long now = jiffies;

	if (d->have_next)
		mod_delayed_work(system_wq, work,
				 time_after(d->next, now) ? d->next - now : 1);
}

#define METIS_EXPIRY_SLOTS	128
struct metis_vip_expiry {
	struct pid *pid;
	u64 bits;
	unsigned long expires;
	u64 generation;
	bool foreground;
};

/* The slot, its VIP reason and exclusive link ownership change together. */
static DEFINE_MUTEX(metis_expiry_lock);
static struct pid *metis_link_pid;
static struct file *metis_link_owner;
static struct metis_vip_expiry metis_expiry[METIS_EXPIRY_SLOTS];
static struct delayed_work metis_expiry_work;

static int metis_vip_task_update(struct task_struct *p, u64 bits, u64 mask)
{
	u64 old;

	if (p->flags & PF_KTHREAD)
		return -EINVAL;
	old = READ_ONCE(metis_vip(p));
	do {
	} while (!try_cmpxchg(&metis_vip(p), &old, (old & ~mask) | bits));
	return 0;
}

static void metis_vip_rearm_locked(void)
{
	struct metis_deadline deadline = {};
	int i;

	for (i = 0; i < METIS_EXPIRY_SLOTS; i++)
		if (metis_expiry[i].pid)
			metis_note_deadline(&deadline, metis_expiry[i].expires);
	metis_schedule_deadline(&metis_expiry_work, &deadline);
}

static void metis_vip_drop_locked(struct metis_vip_expiry *e,
				  struct task_struct *p)
{
	if (p)
		metis_vip_task_update(p, 0, e->bits);
	if (e->bits == METIS_VIP_LINK && metis_link_pid == e->pid) {
		put_pid(metis_link_pid);
		metis_link_pid = NULL;
		metis_link_owner = NULL;
	}
	put_pid(e->pid);
	e->pid = NULL;
	e->bits = 0;
}

static void metis_vip_revoke_locked(struct metis_vip_expiry *e)
{
	struct task_struct *p = get_pid_task(e->pid, PIDTYPE_PID);

	metis_vip_drop_locked(e, p);
	if (p)
		put_task_struct(p);
}

static void metis_vip_expiry_workfn(struct work_struct *work)
{
	int i;

	mutex_lock(&metis_expiry_lock);
	for (i = 0; i < METIS_EXPIRY_SLOTS; i++) {
		struct metis_vip_expiry *e = &metis_expiry[i];
		struct task_struct *p;
		struct pid *pid;
		u64 generation;

		if (!e->pid || time_before(jiffies, e->expires))
			continue;
		pid = get_pid(e->pid);
		generation = e->generation;
		mutex_unlock(&metis_expiry_lock);
		p = get_pid_task(pid, PIDTYPE_PID);
		mutex_lock(&metis_expiry_lock);
		/* A renewal or slot reuse during lookup supersedes this expiry. */
		if (e->pid == pid && e->generation == generation)
			metis_vip_drop_locked(e, p);
		if (p)
			put_task_struct(p);
		put_pid(pid);
	}
	metis_vip_rearm_locked();
	mutex_unlock(&metis_expiry_lock);
}

static int metis_vip_grant_locked(struct task_struct *p, u64 bit,
				  unsigned long duration_ms, bool foreground)
{
	struct metis_vip_expiry *slot = NULL, *oldest = NULL;
	struct pid *key;
	int i, ret;

	if (!READ_ONCE(mi_fboost_enable))
		return -EPERM;
	/* Reserve the PID and slot before publishing the reason bit. */
	key = get_task_pid(p, PIDTYPE_PID);
	if (!key)
		return -ESRCH;
	for (i = 0; i < METIS_EXPIRY_SLOTS; i++) {
		struct metis_vip_expiry *e = &metis_expiry[i];

		if (e->pid == key && e->bits == bit) {
			slot = e;
			break;
		}
		if (!e->pid) {
			if (!slot)
				slot = e;
		} else if (!oldest || time_before(e->expires, oldest->expires)) {
			oldest = e;
		}
	}
	ret = metis_vip_task_update(p, bit, bit);
	if (ret) {
		put_pid(key);
		return ret;
	}
	if (!slot) {
		slot = oldest;
		metis_vip_revoke_locked(slot);
	} else if (slot->pid) {
		put_pid(slot->pid);
	}
	slot->pid = key;
	slot->bits = bit;
	slot->expires = jiffies + msecs_to_jiffies(duration_ms);
	slot->generation++;
	slot->foreground = foreground;
	if (bit == METIS_VIP_LINK)
		metis_link_pid = get_pid(key);
	metis_vip_rearm_locked();
	return 0;
}

static int metis_vip_set_state(struct task_struct *p, u64 bit,
			       unsigned long duration_ms, bool enable)
{
	struct pid *key;
	int i, ret;

	mutex_lock(&metis_expiry_lock);
	if (enable && duration_ms) {
		ret = metis_vip_grant_locked(p, bit, duration_ms, false);
	} else {
		ret = metis_vip_task_update(p, enable ? bit : 0, bit);
		key = get_task_pid(p, PIDTYPE_PID);
		for (i = 0; key && i < METIS_EXPIRY_SLOTS; i++) {
			struct metis_vip_expiry *e = &metis_expiry[i];

			if (e->pid == key && (e->bits & bit))
				metis_vip_drop_locked(e, NULL);
		}
		put_pid(key);
	}
	mutex_unlock(&metis_expiry_lock);
	return ret;
}

static void metis_link_release(struct file *filp)
{
	int i;

	mutex_lock(&metis_expiry_lock);
	if (metis_link_owner == filp) {
		for (i = 0; i < METIS_EXPIRY_SLOTS; i++) {
			struct metis_vip_expiry *e = &metis_expiry[i];

			if (e->pid == metis_link_pid && e->bits == METIS_VIP_LINK) {
				metis_vip_revoke_locked(e);
				break;
			}
		}
	}
	mutex_unlock(&metis_expiry_lock);
}

static int metis_vip_set(const char *val, const struct kernel_param *kp)
{
	struct task_struct *p;
	int tid, enabled = 1;
	char tail;

	if (sscanf(val, "%d:%d %c", &tid, &enabled, &tail) != 2 &&
	    sscanf(val, "%d %d %c", &tid, &enabled, &tail) != 2) {
		if (kstrtoint(val, 10, &tid) || !tid || tid == INT_MIN)
			return -EINVAL;
		enabled = tid > 0;
		tid = abs(tid);
	}
	if (tid <= 0 || enabled < 0 || enabled > 1)
		return -EINVAL;
	p = find_get_task_by_vpid(tid);
	if (!p)
		return -ESRCH;
	metis_vip_set_state(p, METIS_VIP_STATIC, 0, enabled);
	put_task_struct(p);
	scnprintf(kp->arg, METIS_PARAM_STR_LEN, "%d:%d", tid, enabled);
	return 0;
}

static int metis_vip_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%s\n", (char *)kp->arg);
}

static const struct kernel_param_ops metis_vip_ops = {
	.set = metis_vip_set,
	.get = metis_vip_get,
};
static char mi_viptask_buf[METIS_PARAM_STR_LEN];
static char set_static_vip_buf[METIS_PARAM_STR_LEN];
module_param_cb(mi_viptask, &metis_vip_ops, mi_viptask_buf, 0664);
module_param_cb(set_static_vip, &metis_vip_ops, set_static_vip_buf, 0664);
#else
METIS_STR_PARAM(mi_viptask);
METIS_STR_PARAM(set_static_vip);
#endif
METIS_STR_PARAM(add_mi_viptask_enqueue_boost);
METIS_STR_PARAM(del_mi_viptask_enqueue_boost);
METIS_STR_PARAM(add_mi_viptask_sched_priority);
METIS_STR_PARAM(del_mi_viptask_sched_priority);
METIS_STR_PARAM(add_mi_viptask_sched_lit_core);
METIS_STR_PARAM(del_mi_viptask_sched_lit_core);
#ifdef ROTHKO_TASK_POLICY
/* MT6989 policy0, policy4 and policy7. The cpuset remains authoritative. */
static const unsigned long clusters[] = { 0x0f, 0x70, 0x80 };
#define METIS_UID_COUNT 200000
static unsigned long cluster_uids[3][BITS_TO_LONGS(METIS_UID_COUNT)];

unsigned long metis_uid_mask(struct task_struct *p)
{
	unsigned int uid = __kuid_val(task_uid(p));
	unsigned long mask = 0;
	int i;

	if (uid >= METIS_UID_COUNT || !READ_ONCE(mi_switch_enable))
		return 0;
	for (i = 0; i < ARRAY_SIZE(clusters); i++)
		if (test_bit(uid, cluster_uids[i]))
			mask |= clusters[i];
	return mask;
}

void metis_game_control(pid_t pid, bool enabled)
{
	struct task_struct *p;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p && !(p->flags & PF_KTHREAD))
		WRITE_ONCE(metis_game(p), enabled);
	rcu_read_unlock();
}

int metis_fbt_update(pid_t pid, u64 bits, u64 mask)
{
	struct task_struct *p;
	u64 old;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (!p) {
		rcu_read_unlock();
		return -ESRCH;
	}
	old = READ_ONCE(metis_fbt(p));
	do {
	} while (!try_cmpxchg(&metis_fbt(p), &old, (old & ~mask) | bits));
	rcu_read_unlock();
	return 0;
}

/*
 * Real cluster frequency boost for metis ioctl 0x06 (fboost).
 *
 * Evidence from stock metis.ko (6.1.162):
 *   - boost_cluster @ 0x6a24 stores {bfreq, mode, duration}; fboost_run
 *     @ 0x4 applies mode 1 by raising the cluster FREQ_QOS_MIN request to
 *     min_cluster_freqs[cluster] (defaults 1324800/1785600/1708800 kHz)
 *     and mode 2 by restoring it to 0.
 *   - metis_freq_qos_request_init @ 0x7800 installs FREQ_QOS_MIN/MAX
 *     requests per policy; metis_update_policy_online @ 0x75c8 clamps the
 *     cluster boost against the effective policy maximum.
 *   - fboost_run calls the optional corectl callback (and the PerfLock
 *     get/update callbacks when an external provider registered them).
 *
 * The 6.18 rothko tree has core_ctl_set_boost() but no PerfLock provider
 * (no register_get_perflock_last_freqs_hook/update_perflock_freq_hook
 * client).  PerfLock's cache resync therefore has no in-kernel peer here;
 * this driver keeps the real frequency effect with FREQ_QOS_MIN clamped to
 * the current policy max so thermal/PPM/FPSGO upper limits stay authoritative.
 */
#define METIS_FBOOST_CLUSTERS	3
struct metis_fboost_cluster {
	struct cpufreq_policy *policy;
	struct freq_qos_request min_req;
	bool req_valid;
	bool active;
	unsigned long until;
};
static struct metis_fboost_cluster metis_fb_clusters[METIS_FBOOST_CLUSTERS];
static DEFINE_MUTEX(metis_fboost_lock);
static struct delayed_work metis_fboost_work;
static bool metis_fboost_corectl_on;
static unsigned int min_cluster_freqs[METIS_FBOOST_CLUSTERS] = {
	800000, 1000000, 900000,
};
module_param_array(min_cluster_freqs, uint, NULL, 0664);

#if IS_ENABLED(CONFIG_ROTHKO_CORE_CTL)
extern int core_ctl_set_boost(bool boost);
static void metis_fboost_corectl(bool enable)
{
	int ret = core_ctl_set_boost(enable);

	if (ret && enable)
		pr_debug("core_ctl boost enable failed: %d\n", ret);
}
#else
static void metis_fboost_corectl(bool enable) { }
#endif

static int metis_cpu_to_cluster(int cpu)
{
	int i;

	if (cpu < 0)
		return -1;
	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++)
		if (clusters[i] & BIT(cpu))
			return i;
	return -1;
}

static int metis_fboost_init_locked(void)
{
	int i, ready = 0;

	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++) {
		struct metis_fboost_cluster *fc = &metis_fb_clusters[i];
		struct cpufreq_policy *policy;
		unsigned int cpu;
		int ret;

		if (fc->policy) {
			ready++;
			continue;
		}
		cpu = __ffs(clusters[i]);
		policy = cpufreq_cpu_get(cpu);
		if (!policy)
			continue;
		ret = freq_qos_add_request(&policy->constraints, &fc->min_req,
					   FREQ_QOS_MIN,
					   FREQ_QOS_MIN_DEFAULT_VALUE);
		if (ret < 0) {
			cpufreq_cpu_put(policy);
			continue;
		}
		fc->policy = policy;
		fc->req_valid = true;
		ready++;
	}
	return ready ? 0 : -ENODEV;
}

static void metis_fboost_release_cluster_locked(int i)
{
	struct metis_fboost_cluster *fc = &metis_fb_clusters[i];

	if (fc->req_valid)
		freq_qos_update_request(&fc->min_req, FREQ_QOS_MIN_DEFAULT_VALUE);
	fc->active = false;
	fc->until = 0;
}

static void metis_fboost_stop_locked(void)
{
	int i;

	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++)
		metis_fboost_release_cluster_locked(i);
}

static int metis_fboost_start(int cluster, unsigned int duration_ms)
{
	struct metis_fboost_cluster *fc;
	struct cpufreq_policy *policy;
	unsigned int cpu, freq, maxfreq;
	bool enable_corectl = false;
	int i, ret;

	if (cluster < 0 || cluster >= METIS_FBOOST_CLUSTERS)
		return -EINVAL;
	if (!READ_ONCE(mi_freq_enable))
		return 0;

	if (!duration_ms)
		duration_ms = READ_ONCE(mi_boost_duration);
	duration_ms = clamp_t(unsigned int, duration_ms, 1, 1000);

	mutex_lock(&metis_fboost_lock);
	if (!READ_ONCE(mi_fboost_enable)) {
		ret = -EPERM;
		goto out;
	}
	ret = metis_fboost_init_locked();
	if (ret)
		goto out;
	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++)
		if (i != cluster && metis_fb_clusters[i].active)
			metis_fboost_release_cluster_locked(i);

	fc = &metis_fb_clusters[cluster];
	if (!fc->req_valid) {
		ret = -ENODEV;
		goto out;
	}
	policy = fc->policy;
	maxfreq = READ_ONCE(policy->max);
	if (!maxfreq)
		maxfreq = READ_ONCE(policy->cpuinfo.max_freq);
	freq = READ_ONCE(min_cluster_freqs[cluster]);
	if (!freq)
		freq = READ_ONCE(policy->min);
	if (!freq)
		freq = maxfreq;
	if (maxfreq && freq > maxfreq)
		freq = maxfreq;
	if (!freq) {
		ret = -ENODEV;
		goto out;
	}
	/* 0/1 are both success for freq_qos_update_request() (1 = changed). */
	ret = freq_qos_update_request(&fc->min_req, freq);
	if (ret >= 0) {
		ret = 0;
		fc->active = true;
		fc->until = jiffies + msecs_to_jiffies(duration_ms);
		mod_delayed_work(system_wq, &metis_fboost_work,
				 msecs_to_jiffies(duration_ms));
		if (!metis_fboost_corectl_on && READ_ONCE(in_perf_mod)) {
			metis_fboost_corectl_on = true;
			enable_corectl = true;
		}
	}
	cpu = __ffs(clusters[cluster]);
	pr_debug("fboost cluster %d cpu %u freq %u max %u for %u ms ret %d\n",
		 cluster, cpu, freq, maxfreq, duration_ms, ret);
	if (enable_corectl)
		metis_fboost_corectl(true);
out:
	mutex_unlock(&metis_fboost_lock);
	return ret;
}

static void metis_fboost_workfn(struct work_struct *work)
{
	struct metis_deadline deadline = {};
	int i;

	mutex_lock(&metis_fboost_lock);
	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++) {
		struct metis_fboost_cluster *fc = &metis_fb_clusters[i];

		if (!fc->active)
			continue;
		if (time_after_eq(jiffies, fc->until))
			metis_fboost_release_cluster_locked(i);
		else
			metis_note_deadline(&deadline, fc->until);
	}
	metis_schedule_deadline(&metis_fboost_work, &deadline);
	if (!deadline.have_next && metis_fboost_corectl_on) {
		metis_fboost_corectl_on = false;
		metis_fboost_corectl(false);
	}
	mutex_unlock(&metis_fboost_lock);
}

static void metis_fboost_stop(void)
{
	mutex_lock(&metis_fboost_lock);
	metis_fboost_stop_locked();
	if (metis_fboost_corectl_on) {
		metis_fboost_corectl_on = false;
		metis_fboost_corectl(false);
	}
	mutex_unlock(&metis_fboost_lock);
}

static void metis_fboost_exit(void)
{
	int i;

	mutex_lock(&metis_fboost_lock);
	metis_fboost_stop_locked();
	if (metis_fboost_corectl_on) {
		metis_fboost_corectl_on = false;
		metis_fboost_corectl(false);
	}
	for (i = 0; i < METIS_FBOOST_CLUSTERS; i++) {
		struct metis_fboost_cluster *fc = &metis_fb_clusters[i];

		if (fc->req_valid) {
			freq_qos_remove_request(&fc->min_req);
			fc->req_valid = false;
		}
		if (fc->policy) {
			cpufreq_cpu_put(fc->policy);
			fc->policy = NULL;
		}
	}
	mutex_unlock(&metis_fboost_lock);
}

/*
 * Stock metis.ko metis_link_init() (0xc90) / metis_link_exit() (0x2aa8)
 * VIP propagation hooks.  All callbacks run in atomic or spinlock-held
 * contexts, so they never sleep: VIP bits are updated with cmpxchg and the
 * expiry/ref bookkeeping uses a spinlock + RCU-safe put_task_struct().
 */
#define METIS_VIP_LOCK			BIT(8)
#define METIS_VIP_BINDER		BIT(9)
#define METIS_VIP_ART_MUTEX		BIT(10)

#define METIS_HOOK_BOOST_SLOTS		64
#define METIS_FUTEX_WAIT_SLOTS		64
/* Stock durations are in jiffies (HZ=250):
 * do_set_lock_vip() 50, do_set_binder_vip() sync 50 / async 12,
 * art-mutex owner 15.
 */
#define METIS_LOCK_VIP_JIFFIES		50UL
#define METIS_BINDER_SYNC_JIFFIES	50UL
#define METIS_BINDER_ASYNC_JIFFIES	12UL
#define METIS_ART_MUTEX_JIFFIES		15UL
#define METIS_FUTEX_RECORD_JIFFIES	(5UL * HZ)
#define METIS_MUTEX_OWNER_FLAGS		0x7UL

struct metis_hook_boost {
	u64 generation;
	struct task_struct *task;
	void *lock;
	u64 bits;
	unsigned long expires;
};

struct metis_futex_wait {
	struct task_struct *waiter;
	u64 boost_generation;
	int owner_tid;
	unsigned long expires;
};

/* Private to kernel/locking/rwsem.c; layout checked against 6.18 rwsem.c:375. */
struct metis_rwsem_waiter {
	struct list_head list;
	struct task_struct *task;
	int type;
	unsigned long timeout;
	bool handoff_set;
	bool donor_wakeup;
};

static DEFINE_SPINLOCK(metis_hook_lock);
static u64 metis_hook_generation;
static struct metis_hook_boost metis_boosts[METIS_HOOK_BOOST_SLOTS];
static struct metis_futex_wait metis_futex_waits[METIS_FUTEX_WAIT_SLOTS];
static atomic_t metis_futex_wait_count = ATOMIC_INIT(0);
static struct delayed_work metis_hook_expiry_work;

static bool metis_link_boost_enabled(void)
{
	return READ_ONCE(mi_fboost_enable) && READ_ONCE(mi_link_enable) &&
	       READ_ONCE(vip_link_enable);
}

static bool metis_async_link_enabled(void)
{
	return READ_ONCE(mi_fboost_enable) &&
	       READ_ONCE(mi_async_binder_link_enable) &&
	       READ_ONCE(vip_link_async_binder);
}

/* A normal VIP task for lock/futex/binder propagation.  Stock vip mask
 * (0x602b000) excludes the async-binder-only bit (0x4000).
 */
static bool metis_vip_task_generic(struct task_struct *p)
{
	u64 vip;

	if (!p || (READ_ONCE(p->flags) & PF_KTHREAD))
		return false;
	vip = READ_ONCE(metis_vip(p));
	if (vip & ~(u64)METIS_VIP_ASYNC_BINDER)
		return true;
	return READ_ONCE(metis_fbt(p)) & (METIS_VIP | METIS_VVIP);
}

static u64 metis_boost_other_bits_locked(struct task_struct *task, int skip)
{
	u64 bits = 0;
	int i;

	for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++)
		if (i != skip && metis_boosts[i].task == task)
			bits |= metis_boosts[i].bits;
	return bits;
}

/* Boosts and futex records share one work item. Rearm under the same lock
 * as both tables so a concurrent record cannot postpone a shorter boost.
 */
static void metis_hook_rearm_locked(void)
{
	struct metis_deadline deadline = {};
	int i;

	for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++)
		if (metis_boosts[i].task)
			metis_note_deadline(&deadline, metis_boosts[i].expires);
	for (i = 0; i < METIS_FUTEX_WAIT_SLOTS; i++)
		if (metis_futex_waits[i].waiter)
			metis_note_deadline(&deadline, metis_futex_waits[i].expires);
	metis_schedule_deadline(&metis_hook_expiry_work, &deadline);
}

/* Drop the reference after releasing metis_hook_lock. */
static struct task_struct *metis_hook_drop_locked(int slot)
{
	struct metis_hook_boost *e = &metis_boosts[slot];
	struct task_struct *task = e->task;
	u64 clear = e->bits & ~metis_boost_other_bits_locked(task, slot);

	if (clear)
		metis_vip_task_update(task, 0, clear);
	*e = (struct metis_hook_boost){};
	return task;
}

static struct task_struct *metis_hook_boost_locked(struct task_struct *p,
		u64 bits, unsigned long delta, void *lock)
{
	struct metis_hook_boost *e;
	struct task_struct *put_old = NULL;
	unsigned long expires;
	int i, slot = -1, oldest = -1;

	expires = jiffies + delta;
	for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++) {
		e = &metis_boosts[i];
		if (!e->task) {
			if (slot < 0)
				slot = i;
			continue;
		}
		if (e->lock == lock && (lock || (e->task == p && e->bits == bits))) {
			slot = i;
			break;
		}
		if (oldest < 0 || time_before(e->expires, metis_boosts[oldest].expires))
			oldest = i;
	}
	if (slot < 0)
		slot = oldest;
	e = &metis_boosts[slot];
	if (e->task == p && e->lock == lock && e->bits == bits) {
		if (time_after(expires, e->expires))
			e->expires = expires;
	} else {
		if (e->task)
			put_old = metis_hook_drop_locked(slot);
		e->task = get_task_struct(p);
		e->lock = lock;
		e->bits = bits;
		e->expires = expires;
	}
	e->generation = ++metis_hook_generation;
	metis_vip_task_update(p, bits, bits);
	metis_hook_rearm_locked();
	return put_old;
}

static u64 metis_hook_boost_task(struct task_struct *p, u64 bits,
				  unsigned long delta, void *lock)
{
	struct task_struct *put_old;
	unsigned long flags;
	u64 generation;

	if (!p || !bits || (READ_ONCE(p->flags) & PF_KTHREAD))
		return 0;
	spin_lock_irqsave(&metis_hook_lock, flags);
	put_old = metis_hook_boost_locked(p, bits, delta, lock);
	generation = metis_hook_generation;
	spin_unlock_irqrestore(&metis_hook_lock, flags);
	if (put_old)
		put_task_struct(put_old);
	return generation;
}

static void metis_hook_release(struct task_struct *p, u64 bit, void *lock,
			       u64 generation)
{
	struct task_struct *task = NULL;
	unsigned long flags;
	int i;

	if (!(READ_ONCE(metis_vip(p)) & bit))
		return;
	spin_lock_irqsave(&metis_hook_lock, flags);
	for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++) {
		struct metis_hook_boost *e = &metis_boosts[i];

		if (e->task != p || e->lock != lock || e->bits != bit)
			continue;
		if (!generation || e->generation == generation)
			task = metis_hook_drop_locked(i);
		break;
	}
	spin_unlock_irqrestore(&metis_hook_lock, flags);
	if (task)
		put_task_struct(task);
}

static void metis_hook_release_lock(void *lock)
{
	if (lock)
		metis_hook_release(current, METIS_VIP_LOCK, lock, 0);
}

static void metis_hook_expiry_workfn(struct work_struct *work)
{
	for (;;) {
		struct task_struct *task = NULL;
		unsigned long flags, now;
		int i;

		spin_lock_irqsave(&metis_hook_lock, flags);
		now = jiffies;
		for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++) {
			struct metis_hook_boost *e = &metis_boosts[i];

			if (e->task && time_after_eq(now, e->expires)) {
				task = metis_hook_drop_locked(i);
				break;
			}
		}
		for (i = 0; !task && i < METIS_FUTEX_WAIT_SLOTS; i++) {
			struct metis_futex_wait *w = &metis_futex_waits[i];

			if (w->waiter && time_after_eq(now, w->expires)) {
				task = w->waiter;
				*w = (struct metis_futex_wait){};
				atomic_dec(&metis_futex_wait_count);
				break;
			}
		}
		if (!task)
			metis_hook_rearm_locked();
		spin_unlock_irqrestore(&metis_hook_lock, flags);
		if (!task)
			return;
		put_task_struct(task);
	}
}

static void metis_futex_wait_record(struct task_struct *waiter, int owner_tid)
{
	struct task_struct *evicted = NULL;
	unsigned long flags, expires = jiffies + METIS_FUTEX_RECORD_JIFFIES;
	int i, slot = -1;

	spin_lock_irqsave(&metis_hook_lock, flags);
	for (i = 0; i < METIS_FUTEX_WAIT_SLOTS; i++) {
		if (metis_futex_waits[i].waiter == waiter) {
			slot = i;
			break;
		}
		if (!metis_futex_waits[i].waiter && slot < 0)
			slot = i;
	}
	if (slot < 0) {
		/* The table is full, so the first entry is a valid deadline. */
		slot = 0;
		for (i = 1; i < METIS_FUTEX_WAIT_SLOTS; i++)
			if (time_before(metis_futex_waits[i].expires,
					metis_futex_waits[slot].expires))
				slot = i;
		evicted = metis_futex_waits[slot].waiter;
		metis_futex_waits[slot].waiter = NULL;
		atomic_dec(&metis_futex_wait_count);
	}
	if (!metis_futex_waits[slot].waiter) {
		get_task_struct(waiter);
		metis_futex_waits[slot].waiter = waiter;
		atomic_inc(&metis_futex_wait_count);
	}
	metis_futex_waits[slot].boost_generation = 0;
	metis_futex_waits[slot].owner_tid = owner_tid;
	metis_futex_waits[slot].expires = expires;
	metis_hook_rearm_locked();
	spin_unlock_irqrestore(&metis_hook_lock, flags);
	if (evicted)
		put_task_struct(evicted);
}

static bool metis_futex_wait_take(struct task_struct *waiter, int owner_tid)
{
	struct task_struct *owner = NULL;
	unsigned long flags;
	int i, j;

	if (!waiter || atomic_read(&metis_futex_wait_count) == 0)
		return false;
	spin_lock_irqsave(&metis_hook_lock, flags);
	for (i = 0; i < METIS_FUTEX_WAIT_SLOTS; i++) {
		struct metis_futex_wait *w = &metis_futex_waits[i];

		if (w->waiter != waiter || (owner_tid && w->owner_tid != owner_tid))
			continue;
		/* Only release the grant installed for this wait. */
		for (j = 0; w->boost_generation && j < METIS_HOOK_BOOST_SLOTS; j++) {
			if (metis_boosts[j].generation == w->boost_generation) {
				owner = metis_hook_drop_locked(j);
				break;
			}
		}
		*w = (struct metis_futex_wait){};
		atomic_dec(&metis_futex_wait_count);
		break;
	}
	spin_unlock_irqrestore(&metis_hook_lock, flags);
	if (owner)
		put_task_struct(owner);
	if (i == METIS_FUTEX_WAIT_SLOTS)
		return false;
	put_task_struct(waiter);
	return true;
}

/* ---- Binder hooks (stock do_set_binder_vip @ 0x954) ---- */
static bool metis_binder_sender_vip(struct binder_transaction *t,
				    struct task_struct *caller)
{
	if (!caller || task_pid_nr(caller) != t->from_tid ||
	    task_tgid_nr(caller) != t->from_pid ||
	    (READ_ONCE(caller->flags) & PF_EXITING))
		return false;
	if (t->is_async)
		return metis_async_link_enabled() &&
		       (READ_ONCE(metis_vip(caller)) & METIS_VIP_ASYNC_BINDER);
	return metis_link_boost_enabled() && metis_vip_task_generic(caller);
}

static void metis_binder_proc_transaction_hook(void *ignore,
		struct task_struct *caller, struct task_struct *proc,
		struct task_struct *thread, int node_id,
		struct binder_transaction *t, bool pending_async)
{
	/* Capture the sender before enqueue. One-way transactions lack a
	 * from thread, and delivery may run in the receiver's context.
	 */
	t->android_oem_data1 = metis_binder_sender_vip(t, caller) ?
		caller->start_boottime : 0;
}

static void metis_binder_set_priority_hook(void *ignore,
					   struct binder_transaction *t,
					   struct task_struct *task)
{
	struct task_struct *caller;
	unsigned long delta;
	u64 start;
	bool boost = false;

	if (!t || !task)
		return;
	/* Binder invokes set_priority once. Reuse the sender stamp for the
	 * grant generation so a late restore cannot cancel a newer boost.
	 */
	start = t->android_oem_data1;
	t->android_oem_data1 = 0;
	if (!start)
		return;
	rcu_read_lock();
	caller = find_task_by_pid_ns(t->from_tid, &init_pid_ns);
	if (caller && caller->start_boottime == start)
		boost = metis_binder_sender_vip(t, caller);
	rcu_read_unlock();
	if (boost) {
		delta = t->is_async ? METIS_BINDER_ASYNC_JIFFIES :
				      METIS_BINDER_SYNC_JIFFIES;
		t->android_oem_data1 = metis_hook_boost_task(task, METIS_VIP_BINDER,
							     delta, NULL);
	}
}

static void metis_binder_restore_priority_hook(void *ignore,
					       struct binder_transaction *t)
{
	if (t && t->android_oem_data1)
		metis_hook_release(current, METIS_VIP_BINDER, NULL,
				   t->android_oem_data1);
}

/* ---- Futex hooks (stock mi_do_futex @ 0x1e5c et al.) ---- */
static void metis_alter_futex_plist_add_hook(void *ignore,
					     struct plist_node *node,
					     struct plist_head *head,
					     bool *already_on_hb)
{
	if (!node || !head || !already_on_hb || *already_on_hb)
		return;
	if (!metis_link_boost_enabled())
		return;
	if (!metis_vip_task_generic(current))
		return;
	if (current->prio < MAX_RT_PRIO)
		return;
	/* Stock inserts the VIP waiter ahead of normal waiters.  Using the
	 * plist priority keeps prio_list/node_list consistent for plist_del().
	 */
	if (node->prio >= MAX_RT_PRIO)
		node->prio = MAX_RT_PRIO - 1;
}

static void metis_do_futex_hook(void *ignore, u32 __user *uaddr, int cmd,
				unsigned int *flags, u32 __user *uaddr2)
{
	u32 word;
	int tgid = READ_ONCE(cold_start_app_tgid);
	int owner_tid;

	if (!metis_link_boost_enabled() || !uaddr)
		return;
	if (cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET)
		return;
	if (!tgid || !metis_vip_task_generic(current))
		return;
	/* Non-sleeping uaccess; stock mi_do_futex() brackets __get_user()
	 * with pagefault_disable() as well.
	 */
	pagefault_disable();
	if (__get_user(word, uaddr)) {
		pagefault_enable();
		return;
	}
	pagefault_enable();
	/* Stock mi_do_futex() records the ART lock owner tid from the futex
	 * word only for the coldstart app tgid.
	 */
	if ((word & 0xffff) != (u32)tgid)
		return;
	owner_tid = ((int)word) >> 16;
	if (owner_tid <= 0 || owner_tid == task_pid_vnr(current))
		return;
	metis_futex_wait_record(current, owner_tid);
}

static void metis_futex_sleep_start_hook(void *ignore, struct task_struct *p)
{
	struct task_struct *owner, *put_old = NULL;
	unsigned long flags;
	int i;

	if (!p || !metis_link_boost_enabled() || !metis_vip_task_generic(p) ||
	    atomic_read(&metis_futex_wait_count) == 0)
		return;
	rcu_read_lock();
	spin_lock_irqsave(&metis_hook_lock, flags);
	for (i = 0; i < METIS_FUTEX_WAIT_SLOTS; i++) {
		struct metis_futex_wait *w = &metis_futex_waits[i];

		if (w->waiter != p)
			continue;
		owner = find_task_by_vpid(w->owner_tid);
		if (owner && owner != p && !(READ_ONCE(owner->flags) & PF_KTHREAD) &&
		    !(READ_ONCE(metis_vip(owner)) & METIS_VIP_ART_MUTEX)) {
			put_old = metis_hook_boost_locked(owner, METIS_VIP_ART_MUTEX,
							 METIS_ART_MUTEX_JIFFIES, NULL);
			w->boost_generation = metis_hook_generation;
		}
		break;
	}
	spin_unlock_irqrestore(&metis_hook_lock, flags);
	rcu_read_unlock();
	if (put_old)
		put_task_struct(put_old);
}

static void metis_futex_wake_traverse_hook(void *ignore,
					   struct plist_head *chain,
					   int *target_nr, union futex_key key,
					   u32 bitset)
{
	struct futex_q *q;

	if (!chain || !metis_link_boost_enabled() ||
	    atomic_read(&metis_futex_wait_count) == 0)
		return;
	if (!(READ_ONCE(metis_vip(current)) & METIS_VIP_ART_MUTEX))
		return;
	plist_for_each_entry(q, chain, list) {
		if (q->pi_state || q->rt_waiter || !q->task)
			continue;
		if (!futex_match(&q->key, &key))
			continue;
		if (!(q->bitset & bitset))
			continue;
		if (metis_futex_wait_take(q->task, task_pid_vnr(current)))
			break;
	}
}

static void metis_futex_wait_end_hook(void *ignore, unsigned int flags,
				      u32 bitset)
{
	metis_futex_wait_take(current, 0);
}

/* ---- rwsem hooks (stock mi_rwsem_* @ 0x103c/0x120c/0x12a8/0x2e28) ---- */
static int metis_rwsem_waiter_prio(struct task_struct *p)
{
	if (!metis_vip_task_generic(p))
		return 5;
	return 2;
}

static void metis_alter_rwsem_list_add_hook(void *ignore,
					    struct rwsem_waiter *waiter,
					    struct rw_semaphore *sem,
					    bool *already_on_list)
{
	struct metis_rwsem_waiter *new_w, *w;

	if (!waiter || !sem || !already_on_list || *already_on_list)
		return;
	if (!metis_link_boost_enabled() ||
	    !metis_vip_task_generic(current))
		return;
	new_w = (struct metis_rwsem_waiter *)waiter;
	list_for_each_entry(w, &sem->wait_list, list) {
		if (w->handoff_set)
			continue;
		if (metis_rwsem_waiter_prio(w->task) <= 2)
			continue;
		list_add_tail(&new_w->list, &w->list);
		*already_on_list = true;
		return;
	}
	list_add_tail(&new_w->list, &sem->wait_list);
	*already_on_list = true;
}

static void metis_rwsem_wait_start_common(struct rw_semaphore *sem)
{
	struct task_struct *owner;

	if (!sem || !metis_link_boost_enabled() ||
	    !metis_vip_task_generic(current))
		return;
	rcu_read_lock();
	owner = rwsem_writer_owner(sem);
	if (owner && owner != current && tryget_task_struct(owner)) {
		if (owner == rwsem_writer_owner(sem))
			metis_hook_boost_task(owner, METIS_VIP_LOCK,
					      METIS_LOCK_VIP_JIFFIES, sem);
		put_task_struct(owner);
	}
	rcu_read_unlock();
}

static void metis_rwsem_write_wait_start_hook(void *ignore,
					      struct rw_semaphore *sem)
{
	metis_rwsem_wait_start_common(sem);
}

static void metis_rwsem_read_wait_start_hook(void *ignore,
					     struct rw_semaphore *sem)
{
	metis_rwsem_wait_start_common(sem);
}

static void metis_rwsem_release_hook(void *ignore, struct rw_semaphore *sem)
{
	metis_hook_release_lock(sem);
}

/* ---- mutex / rtmutex hooks (stock do_set_lock_vip @ 0x2c34) ---- */
static void metis_mutex_wait_start_hook(void *ignore, struct mutex *lock)
{
	struct task_struct *owner;
	unsigned long raw;

	if (!lock || !metis_link_boost_enabled() ||
	    !metis_vip_task_generic(current))
		return;
	raw = atomic_long_read(&lock->owner);
	owner = (struct task_struct *)(raw & ~METIS_MUTEX_OWNER_FLAGS);
	if (!owner || owner == current ||
	    !refcount_inc_not_zero(&owner->usage))
		return;
	metis_hook_boost_task(owner, METIS_VIP_LOCK,
			      METIS_LOCK_VIP_JIFFIES, lock);
	put_task_struct(owner);
}

static void metis_mutex_release_hook(void *ignore, struct mutex *lock)
{
	metis_hook_release_lock(lock);
}

static void metis_rtmutex_wait_start_hook(void *ignore,
					  struct rt_mutex_base *lock)
{
	struct task_struct *owner;

	if (!lock || !metis_link_boost_enabled() ||
	    !metis_vip_task_generic(current))
		return;
	owner = rt_mutex_owner(lock);
	if (!owner || owner == current ||
	    !refcount_inc_not_zero(&owner->usage))
		return;
	metis_hook_boost_task(owner, METIS_VIP_LOCK,
			      METIS_LOCK_VIP_JIFFIES, lock);
	put_task_struct(owner);
}

static void metis_rtmutex_release_hook(void *ignore, struct rt_mutex *lock)
{
	metis_hook_release_lock(lock);
}

static void metis_hook_tables_cleanup(void)
{
	for (;;) {
		struct task_struct *task = NULL, *waiter = NULL;
		unsigned long flags;
		int i;

		spin_lock_irqsave(&metis_hook_lock, flags);
		for (i = 0; i < METIS_HOOK_BOOST_SLOTS; i++) {
			if (metis_boosts[i].task) {
				task = metis_hook_drop_locked(i);
				break;
			}
		}
		if (!task) {
			for (i = 0; i < METIS_FUTEX_WAIT_SLOTS; i++) {
				if (metis_futex_waits[i].waiter) {
					waiter = metis_futex_waits[i].waiter;
					metis_futex_waits[i].waiter = NULL;
					metis_futex_waits[i].owner_tid = 0;
					metis_futex_waits[i].expires = 0;
					atomic_dec(&metis_futex_wait_count);
					break;
				}
			}
		}
		spin_unlock_irqrestore(&metis_hook_lock, flags);
		if (!task && !waiter)
			return;
		if (task)
			put_task_struct(task);
		if (waiter)
			put_task_struct(waiter);
	}
}

static void metis_hooks_init(void)
{
	int ret;

#define METIS_REG_HOOK(fn, cb)						\
	do {								\
		ret = register_trace_##fn(cb, NULL);			\
		if (ret)						\
			pr_warn("register %s failed: %d\n", #fn, ret);	\
	} while (0)
	METIS_REG_HOOK(android_vh_binder_proc_transaction,
		       metis_binder_proc_transaction_hook);
	METIS_REG_HOOK(android_vh_binder_set_priority,
		       metis_binder_set_priority_hook);
	METIS_REG_HOOK(android_vh_binder_restore_priority,
		       metis_binder_restore_priority_hook);
	METIS_REG_HOOK(android_vh_alter_futex_plist_add,
		       metis_alter_futex_plist_add_hook);
	METIS_REG_HOOK(android_vh_do_futex, metis_do_futex_hook);
	METIS_REG_HOOK(android_vh_futex_sleep_start,
		       metis_futex_sleep_start_hook);
	METIS_REG_HOOK(android_vh_futex_wake_traverse_plist,
		       metis_futex_wake_traverse_hook);
	METIS_REG_HOOK(android_vh_futex_wait_end, metis_futex_wait_end_hook);
	METIS_REG_HOOK(android_vh_alter_rwsem_list_add,
		       metis_alter_rwsem_list_add_hook);
	METIS_REG_HOOK(android_vh_rwsem_write_wait_start,
		       metis_rwsem_write_wait_start_hook);
	METIS_REG_HOOK(android_vh_rwsem_read_wait_start,
		       metis_rwsem_read_wait_start_hook);
	METIS_REG_HOOK(android_vh_rwsem_wake_finish, metis_rwsem_release_hook);
	METIS_REG_HOOK(android_vh_rwsem_lock_released, metis_rwsem_release_hook);
	METIS_REG_HOOK(android_vh_mutex_wait_start, metis_mutex_wait_start_hook);
	METIS_REG_HOOK(android_vh_mutex_lock_released, metis_mutex_release_hook);
	METIS_REG_HOOK(android_vh_rtmutex_wait_start,
		       metis_rtmutex_wait_start_hook);
	METIS_REG_HOOK(android_vh_rtmutex_lock_released,
		       metis_rtmutex_release_hook);
#undef METIS_REG_HOOK
}

static void metis_hooks_exit(void)
{
	unregister_trace_android_vh_binder_proc_transaction(
		metis_binder_proc_transaction_hook, NULL);
	unregister_trace_android_vh_binder_set_priority(
		metis_binder_set_priority_hook, NULL);
	unregister_trace_android_vh_binder_restore_priority(
		metis_binder_restore_priority_hook, NULL);
	unregister_trace_android_vh_alter_futex_plist_add(
		metis_alter_futex_plist_add_hook, NULL);
	unregister_trace_android_vh_do_futex(metis_do_futex_hook, NULL);
	unregister_trace_android_vh_futex_sleep_start(
		metis_futex_sleep_start_hook, NULL);
	unregister_trace_android_vh_futex_wake_traverse_plist(
		metis_futex_wake_traverse_hook, NULL);
	unregister_trace_android_vh_futex_wait_end(
		metis_futex_wait_end_hook, NULL);
	unregister_trace_android_vh_alter_rwsem_list_add(
		metis_alter_rwsem_list_add_hook, NULL);
	unregister_trace_android_vh_rwsem_write_wait_start(
		metis_rwsem_write_wait_start_hook, NULL);
	unregister_trace_android_vh_rwsem_read_wait_start(
		metis_rwsem_read_wait_start_hook, NULL);
	unregister_trace_android_vh_rwsem_wake_finish(
		metis_rwsem_release_hook, NULL);
	unregister_trace_android_vh_rwsem_lock_released(
		metis_rwsem_release_hook, NULL);
	unregister_trace_android_vh_mutex_wait_start(
		metis_mutex_wait_start_hook, NULL);
	unregister_trace_android_vh_mutex_lock_released(
		metis_mutex_release_hook, NULL);
	unregister_trace_android_vh_rtmutex_wait_start(
		metis_rtmutex_wait_start_hook, NULL);
	unregister_trace_android_vh_rtmutex_lock_released(
		metis_rtmutex_release_hook, NULL);
	cancel_delayed_work_sync(&metis_hook_expiry_work);
	metis_hook_tables_cleanup();
}

struct metis_list {
	unsigned int cluster;
	bool remove;
	bool uid;
	char last[METIS_PARAM_STR_LEN];
};

static int metis_list_get(char *buf, const struct kernel_param *kp)
{
	const struct metis_list *list = kp->arg;

	return sysfs_emit(buf, "%s\n", list->last);
}

/* Serialized by the module parameter lock. Hold pid identities, not tasks. */
static struct pid *rebound[3][5];

static int metis_task_request(struct task_struct *p, unsigned int index, bool remove)
{
	int i, j, slot = -1, ret;

	for (i = 0; i < ARRAY_SIZE(rebound[index]); i++) {
		struct pid **entry = &rebound[index][i];

		if (*entry == task_pid(p)) {
			slot = i;
			break;
		}
		rcu_read_lock();
		if (*entry && !pid_task(*entry, PIDTYPE_PID)) {
			put_pid(*entry);
			*entry = NULL;
		}
		rcu_read_unlock();
		if (!*entry)
			slot = i;
	}
	if (remove && (slot < 0 || !rebound[index][slot]))
		return 0;
	if (slot < 0)
		return -ENOSPC;
	ret = metis_rebind(p, remove ? 0 : clusters[index]);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(rebound); i++)
		for (j = 0; j < ARRAY_SIZE(rebound[i]); j++)
			if (rebound[i][j] == task_pid(p)) {
				put_pid(rebound[i][j]);
				rebound[i][j] = NULL;
			}
	if (!remove)
		rebound[index][slot] = get_task_pid(p, PIDTYPE_PID);
	return 0;
}

static int metis_list_set(const char *val, const struct kernel_param *kp)
{
	struct metis_list *list = kp->arg;
	unsigned int ids[64], count = 0, i;
	char input[METIS_PARAM_STR_LEN], *cursor, *field;
	int ret;

	if (strscpy(input, val) < 0)
		return -E2BIG;
	cursor = strim(input);
	while ((field = strsep(&cursor, ":")) != NULL) {
		if (!*field && !cursor && count)
			break;
		if (count == ARRAY_SIZE(ids) || kstrtouint(field, 10, &ids[count]))
			return -EINVAL;
		if (list->uid ? ids[count] >= METIS_UID_COUNT :
		    (!ids[count] || ids[count] > PID_MAX_LIMIT))
			return -ERANGE;
		count++;
	}
	for (i = 0; i < count; i++) {
		struct task_struct *p;

		if (list->uid) {
			assign_bit(ids[i], cluster_uids[list->cluster], !list->remove);
			continue;
		}
		p = find_get_task_by_vpid(ids[i]);
		if (!p)
			continue; /* A listed thread may already have exited. */
		ret = metis_task_request(p, list->cluster, list->remove);
		put_task_struct(p);
		if (ret)
			return ret;
	}
	strscpy(list->last, val);
	strim(list->last);
	return 0;
}

static const struct kernel_param_ops metis_list_ops = {
	.set = metis_list_set,
	.get = metis_list_get,
};

#define METIS_LIST(name, index, del, by_uid)				\
static struct metis_list name##_list = {				\
	.cluster = index, .remove = del, .uid = by_uid,			\
};									\
module_param_cb(name, &metis_list_ops, &name##_list, 0664)

METIS_LIST(add_rebind_task_lit, 0, false, false);
METIS_LIST(add_rebind_task_mid, 1, false, false);
METIS_LIST(add_rebind_task_big, 2, false, false);
METIS_LIST(del_rebind_task_lit, 0, true, false);
METIS_LIST(del_rebind_task_mid, 1, true, false);
METIS_LIST(del_rebind_task_big, 2, true, false);
METIS_LIST(add_lclus_affinity_uidlist, 0, false, true);
METIS_LIST(add_mclus_affinity_uidlist, 1, false, true);
METIS_LIST(add_bclus_affinity_uidlist, 2, false, true);
METIS_LIST(del_lclus_affinity_uidlist, 0, true, true);
METIS_LIST(del_mclus_affinity_uidlist, 1, true, true);
METIS_LIST(del_bclus_affinity_uidlist, 2, true, true);

static int metis_reset(const char *val, const struct kernel_param *kp)
{
	unsigned int value;
	int i, j, ret;

	ret = kstrtouint(val, 10, &value);
	if (ret)
		return ret;
	if (kp->arg == &reset_clus_affinity_uidlist) {
		for (i = 0; i < ARRAY_SIZE(cluster_uids); i++)
			bitmap_zero(cluster_uids[i], METIS_UID_COUNT);
	} else {
		for (i = 0; i < ARRAY_SIZE(rebound); i++) {
			for (j = 0; j < ARRAY_SIZE(rebound[i]); j++) {
				struct task_struct *p;

				if (!rebound[i][j])
					continue;
				p = get_pid_task(rebound[i][j], PIDTYPE_PID);
				if (p) {
					ret = metis_rebind(p, 0);
					put_task_struct(p);
					if (ret)
						return ret;
				}
				put_pid(rebound[i][j]);
				rebound[i][j] = NULL;
			}
		}
	}
	*(unsigned int *)kp->arg = value;
	return 0;
}

static const struct kernel_param_ops metis_reset_ops = {
	.set = metis_reset,
	.get = param_get_uint,
};
module_param_cb(reset_clus_affinity_uidlist, &metis_reset_ops, &reset_clus_affinity_uidlist, 0664);
module_param_cb(reset_rebind_task, &metis_reset_ops, &reset_rebind_task, 0664);
#else
module_param(reset_clus_affinity_uidlist, uint, 0664);
module_param(reset_rebind_task, uint, 0664);
METIS_STR_PARAM(add_rebind_task_lit);
METIS_STR_PARAM(add_rebind_task_mid);
METIS_STR_PARAM(add_rebind_task_big);
METIS_STR_PARAM(del_rebind_task_lit);
METIS_STR_PARAM(del_rebind_task_mid);
METIS_STR_PARAM(del_rebind_task_big);
METIS_STR_PARAM(add_lclus_affinity_uidlist);
METIS_STR_PARAM(del_lclus_affinity_uidlist);
METIS_STR_PARAM(add_mclus_affinity_uidlist);
METIS_STR_PARAM(del_mclus_affinity_uidlist);
METIS_STR_PARAM(add_bclus_affinity_uidlist);
METIS_STR_PARAM(del_bclus_affinity_uidlist);
#endif

static int metis_open(struct inode *inode, struct file *filp)
{
	return 0;
}

static int metis_release(struct inode *inode, struct file *filp)
{
#ifdef ROTHKO_TASK_POLICY
	metis_link_release(filp);
#endif
	return 0;
}

static ssize_t metis_read(struct file *filp, char __user *buf,
			  size_t count, loff_t *ppos)
{
	char out[128];
	s32 vip_pid, link_pid;
	int len;

	mutex_lock(&metis_state_lock);
	vip_pid = metis_last_vip.pid;
	link_pid = metis_last_link.pid;
	mutex_unlock(&metis_state_lock);

	len = scnprintf(out, sizeof(out),
			"version=%s enabled=%u ioctl=%lld link=%lld vip=%d lpid=%d\n",
			metis_version, READ_ONCE(mi_fboost_enable),
			atomic64_read(&metis_ioctl_count),
			atomic64_read(&metis_link_ioctl_count),
			vip_pid, link_pid);
	return simple_read_from_buffer(buf, count, ppos, out, len);
}

static ssize_t metis_write(struct file *filp, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	char kbuf[METIS_MAX_IOCTL_COPY];
	size_t to_copy;

	if (!count)
		return 0;
	to_copy = min_t(size_t, count, sizeof(kbuf) - 1);
	if (copy_from_user(kbuf, buf, to_copy))
		return -EFAULT;
	kbuf[to_copy] = '\0';
	return count;
}

static __poll_t metis_poll(struct file *filp, struct poll_table_struct *wait)
{
	return EPOLLIN | EPOLLRDNORM | EPOLLOUT | EPOLLWRNORM;
}

#ifdef ROTHKO_TASK_POLICY
#define METIS_DEFAULT_VIP_MS		1000
#define METIS_ASYNC_BINDER_MAX_MS	48
#define METIS_DYNAMIC_PRIO_MIN_MS	100
#define METIS_DYNAMIC_PRIO_MAX_MS	5000
#define METIS_VIP_CLEAN_MASK		(METIS_VIP_SPEED_TOUCH | METIS_VIP_UI | \
					 METIS_VIP_RENDER)

static struct task_struct *metis_ioctl_get_task(pid_t pid, bool allow_self,
						int *err)
{
	struct task_struct *p = NULL;

	if (pid <= 0) {
		if (allow_self && pid == 0) {
			get_task_struct(current);
			return current;
		}
		*err = -EINVAL;
		return NULL;
	}
	if (allow_self && pid == task_pid_vnr(current)) {
		get_task_struct(current);
		return current;
	}
	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (!p)
		*err = -EINVAL;
	return p;
}

static void metis_reset_foreground_locked(bool all)
{
	int i;

	for (i = 0; i < METIS_EXPIRY_SLOTS; i++) {
		struct metis_vip_expiry *e = &metis_expiry[i];

		if (e->pid && (all || e->foreground ||
			       e->bits == METIS_VIP_SPEED_TOUCH))
			metis_vip_revoke_locked(e);
	}
	put_pid(metis_foreground_tgid);
	metis_foreground_tgid = NULL;
	metis_foreground_uid = 0;
	WRITE_ONCE(metis_ui_last_cpu, -1);
	WRITE_ONCE(metis_ren_last_cpu, -1);
	WRITE_ONCE(metis_sf_last_cpu, -1);
	WRITE_ONCE(metis_hwc_last_cpu, -1);
	WRITE_ONCE(metis_vtask_monitor, false);
	WRITE_ONCE(metis_frame_boost_start, 0);
	metis_fboost_stop();
}

static int metis_enable_set(const char *val, const struct kernel_param *kp)
{
	unsigned int value;
	int i, ret;

	ret = kstrtouint(val, 0, &value);
	if (ret)
		return ret;
	mutex_lock(&metis_expiry_lock);
	WRITE_ONCE(*(unsigned int *)kp->arg, value);
	if (!value && kp->arg == &mi_fboost_enable) {
		metis_reset_foreground_locked(true);
	} else if (!value) {
		for (i = 0; i < METIS_EXPIRY_SLOTS; i++) {
			struct metis_vip_expiry *e = &metis_expiry[i];

			if (e->pid && e->bits == METIS_VIP_SPEED_TOUCH)
				metis_vip_revoke_locked(e);
		}
		WRITE_ONCE(metis_sf_last_cpu, -1);
		WRITE_ONCE(metis_hwc_last_cpu, -1);
	}
	mutex_unlock(&metis_expiry_lock);
	return 0;
}

static const struct kernel_param_ops metis_enable_ops = {
	.set = metis_enable_set,
	.get = param_get_uint,
};
module_param_cb(mi_fboost_enable, &metis_enable_ops, &mi_fboost_enable, 0664);
module_param_cb(speed_touch_enable, &metis_enable_ops, &speed_touch_enable, 0664);
module_param_cb(trace_motion_event, &metis_enable_ops, &trace_motion_event, 0664);

static int metis_foreground_grant(u64 bit)
{
	struct pid *tgid = task_tgid(current);
	int uid = __kuid_val(current_uid());
	int ret;

	mutex_lock(&metis_expiry_lock);
	/* UI and render threads of the same app share a foreground window. */
	if (metis_foreground_tgid && (metis_foreground_tgid != tgid ||
				      metis_foreground_uid != uid)) {
		if (READ_ONCE(metis_debug))
			pr_info("change foreground uid from %d to %d\n",
				metis_foreground_uid, uid);
		metis_reset_foreground_locked(false);
	}
	ret = metis_vip_grant_locked(current, bit, METIS_DEFAULT_VIP_MS, true);
	if (!ret) {
		if (!metis_foreground_tgid)
			metis_foreground_tgid = get_pid(tgid);
		metis_foreground_uid = uid;
		if (bit == METIS_VIP_UI) {
			WRITE_ONCE(metis_ui_last_cpu, raw_smp_processor_id());
			WRITE_ONCE(metis_vtask_monitor_beg, local_clock());
			WRITE_ONCE(metis_vtask_monitor, true);
		} else if (bit == METIS_VIP_RENDER) {
			WRITE_ONCE(metis_ren_last_cpu, raw_smp_processor_id());
		}
	}
	mutex_unlock(&metis_expiry_lock);
	return ret;
}

static int metis_touch_grant(int *last_cpu)
{
	int ret = 0;

	mutex_lock(&metis_expiry_lock);
	if (speed_touch_enable && trace_motion_event) {
		ret = metis_vip_grant_locked(current, METIS_VIP_SPEED_TOUCH,
					     METIS_DEFAULT_VIP_MS, false);
		if (!ret)
			WRITE_ONCE(*last_cpu, raw_smp_processor_id());
	}
	mutex_unlock(&metis_expiry_lock);
	return ret;
}

static long metis_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;
	struct task_struct *p;
	unsigned int ms;
	int ret;

	if (!READ_ONCE(mi_fboost_enable) && nr != 0x03 && nr != 0x09 &&
	    nr != 0x0b && nr != 0x11 && nr != 0x12)
		return -EPERM;

	atomic64_inc(&metis_ioctl_count);
	if (READ_ONCE(metis_debug))
		pr_info("ioctl nr 0x%02x cmd 0x%08x\n", nr, cmd);

	switch (nr) {
	case 0x00:
		return metis_foreground_grant(METIS_VIP_UI);
	case 0x01:
		return metis_foreground_grant(METIS_VIP_RENDER);
	case 0x02:
		return metis_foreground_grant(METIS_VIP_DYNAMIC);

	case 0x03:
		/* UI frame token release: end vtask monitor and drop fboost. */
		WRITE_ONCE(metis_vtask_monitor_end, local_clock());
		WRITE_ONCE(metis_vtask_monitor, false);
		metis_fboost_stop();
		return metis_vip_set_state(current, METIS_VIP_UI, 0, false);

	case 0x04:
	case 0x05:
		/* Reserved upstream commands: genuinely no-op in stock metis.ko. */
		return 0;

	case 0x06: {
		int cpu = READ_ONCE(metis_ui_last_cpu);
		int cluster;

		if (!READ_ONCE(mi_freq_enable))
			return 0;
		if (cpu < 0)
			cpu = raw_smp_processor_id();
		cluster = metis_cpu_to_cluster(cpu);
		if (cluster < 0)
			cluster = metis_cpu_to_cluster(raw_smp_processor_id());
		if (cluster < 0)
			return -EINVAL;
		WRITE_ONCE(metis_frame_boost_start, local_clock());
		return metis_fboost_start(cluster, READ_ONCE(mi_boost_duration));
	}

	case 0x07:
		/* {s32 pid; u32 time_ms}: set dynamic VIP on pid. */
		if (size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_vip = req;
		mutex_unlock(&metis_state_lock);
		if (req.pid <= 0)
			return -EINVAL;
		p = metis_ioctl_get_task(req.pid, false, &ret);
		if (!p)
			return ret;
		ms = req.val ? min_t(u32, req.val, 10000U) :
			       METIS_DEFAULT_VIP_MS;
		if (READ_ONCE(metis_debug))
			pr_info("set dynamic vip pid %d time %u\n", req.pid, ms);
		ret = metis_vip_set_state(p, METIS_VIP_DYNAMIC, ms, true);
		put_task_struct(p);
		return ret;

	case 0x08:
		/* {s32 pid; u32 val}: dynamic vtask priority VIP window. */
		if (size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_vip = req;
		mutex_unlock(&metis_state_lock);
		p = metis_ioctl_get_task(req.pid, true, &ret);
		if (!p)
			return ret;
		ms = clamp_t(u32, req.val, METIS_DYNAMIC_PRIO_MIN_MS,
			     METIS_DYNAMIC_PRIO_MAX_MS);
		ret = metis_vip_set_state(p, METIS_VIP_DYNAMIC, ms, true);
		put_task_struct(p);
		return ret;

	case 0x09:
		/* {s32 pid}: clear dynamic VIP on pid (0 means current). */
		if (size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		p = metis_ioctl_get_task(req.pid, true, &ret);
		if (!p)
			return ret;
		ret = metis_vip_set_state(p, METIS_VIP_DYNAMIC, 0, false);
		if (READ_ONCE(metis_debug))
			pr_info("clear dynamic vip pid %d\n", req.pid);
		put_task_struct(p);
		return ret;

	case 0x0a:
		/* {s32 pid; u32 time_ms}: async binder-link VIP window. */
		if (size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_vip = req;
		mutex_unlock(&metis_state_lock);
		if (!READ_ONCE(mi_async_binder_link_enable))
			return 0;
		p = metis_ioctl_get_task(req.pid, true, &ret);
		if (!p)
			return ret;
		ms = req.val ? min_t(u32, req.val,
				     METIS_ASYNC_BINDER_MAX_MS) :
			       METIS_ASYNC_BINDER_MAX_MS;
		ms = max_t(u32, ms, 1);
		ret = metis_vip_set_state(p, METIS_VIP_ASYNC_BINDER, ms, true);
		put_task_struct(p);
		return ret;

	case 0x0b:
		/* Cancel async binder-link VIP on the calling thread. */
		return metis_vip_set_state(current, METIS_VIP_ASYNC_BINDER,
					   0, false);

	case 0x0c:
	case 0x0d:
	case 0x0e:
		/* Reserved upstream commands: genuinely no-op in stock metis.ko. */
		return 0;

	case 0x0f:
		return metis_touch_grant(&metis_sf_last_cpu);
	case 0x10:
		return metis_touch_grant(&metis_hwc_last_cpu);

	case 0x11:
	case 0x12:
		/* Release is valid even after either touch switch is disabled. */
		return metis_vip_set_state(current, METIS_VIP_CLEAN_MASK,
					   0, false);

	default:
		return -ENOTTY;
	}
}

static long metis_link_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;
	struct task_struct *p;
	int ret;

	if (!READ_ONCE(mi_fboost_enable) && nr != 0x01 && nr != 0x04)
		return 0;

	atomic64_inc(&metis_link_ioctl_count);
	if (READ_ONCE(metis_debug))
		pr_info("link ioctl nr 0x%02x cmd 0x%08x\n", nr, cmd);

	switch (nr) {
	case 0x00:
		/* {s32 pid; u32 flags}: exclusive link VIP for pid. */
		if (size && size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_link = req;
		mutex_unlock(&metis_state_lock);
		if (req.pid <= 0)
			return -EINVAL;
		mutex_lock(&metis_expiry_lock);
		/* Stock keeps the first active link VIP until release. */
		if (metis_link_pid) {
			mutex_unlock(&metis_expiry_lock);
			return 0;
		}
		p = metis_ioctl_get_task(req.pid, false, &ret);
		if (p) {
			ret = metis_vip_grant_locked(p, METIS_VIP_LINK, 200, false);
			if (!ret)
				metis_link_owner = filp;
			put_task_struct(p);
		}
		mutex_unlock(&metis_expiry_lock);
		return ret;

	case 0x01:
		metis_link_release(filp);
		return 0;

	case 0x02:
		/* No-op in stock metis_link_ioctl. */
		return 0;

	case 0x03:
		/* Cold-start app link VIP on the calling thread. */
		if (READ_ONCE(cold_start_app_tgid) &&
		    current->tgid == READ_ONCE(cold_start_app_tgid))
			return metis_vip_set_state(current, METIS_VIP_COLDSTART,
						   200, true);
		return 0;

	case 0x04:
		/* Clear cold-start link VIP on the calling thread. */
		return metis_vip_set_state(current, METIS_VIP_COLDSTART,
					   0, false);

	default:
		return -ENOTTY;
	}
}
#else /* ROTHKO_TASK_POLICY */
static long metis_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;

	if (!READ_ONCE(mi_fboost_enable))
		return -EPERM;

	atomic64_inc(&metis_ioctl_count);
	switch (nr) {
	case 0x07 ... 0x0a:
		if (size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_vip = req;
		mutex_unlock(&metis_state_lock);
		return -EOPNOTSUPP;
	case 0x00 ... 0x06:
	case 0x0b ... 0x12:
		return -EOPNOTSUPP;
	default:
		return -ENOTTY;
	}
}

static long metis_link_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;

	if (!READ_ONCE(mi_fboost_enable))
		return 0;
	atomic64_inc(&metis_link_ioctl_count);
	switch (nr) {
	case 0x00:
		if (size && size != sizeof(req))
			return -EINVAL;
		if (!uarg || copy_from_user(&req, uarg, sizeof(req)))
			return -EFAULT;
		mutex_lock(&metis_state_lock);
		metis_last_link = req;
		mutex_unlock(&metis_state_lock);
		return -EOPNOTSUPP;
	case 0x01 ... 0x04:
		return -EOPNOTSUPP;
	default:
		return -ENOTTY;
	}
}
#endif /* ROTHKO_TASK_POLICY */

static const struct file_operations metis_fops = {
	.owner		= THIS_MODULE,
	.open		= metis_open,
	.release	= metis_release,
	.read		= metis_read,
	.write		= metis_write,
	.poll		= metis_poll,
	.unlocked_ioctl	= metis_ioctl,
	.compat_ioctl	= metis_ioctl,
	.llseek		= noop_llseek,
};

static const struct file_operations metis_link_fops = {
	.owner		= THIS_MODULE,
	.open		= metis_open,
	.release	= metis_release,
	.read		= metis_read,
	.write		= metis_write,
	.poll		= metis_poll,
	.unlocked_ioctl	= metis_link_ioctl,
	.compat_ioctl	= metis_link_ioctl,
	.llseek		= noop_llseek,
};

static struct miscdevice metis_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "metis",
	.fops	= &metis_fops,
	.mode	= 0666,
};

static struct miscdevice metis_link_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "metis_link",
	.fops	= &metis_link_fops,
	.mode	= 0666,
};

static int __init xiaomi_metis_init(void)
{
	int ret;

#ifdef ROTHKO_TASK_POLICY
	INIT_DELAYED_WORK(&metis_expiry_work, metis_vip_expiry_workfn);
	INIT_DELAYED_WORK(&metis_fboost_work, metis_fboost_workfn);
	INIT_DELAYED_WORK(&metis_hook_expiry_work, metis_hook_expiry_workfn);
#endif

	ret = misc_register(&metis_misc);
	if (ret) {
		pr_err("failed to register /dev/metis: %d\n", ret);
		return ret;
	}

	ret = misc_register(&metis_link_misc);
	if (ret) {
		pr_err("failed to register /dev/metis_link: %d\n", ret);
		misc_deregister(&metis_misc);
		return ret;
	}

#ifdef ROTHKO_TASK_POLICY
	metis_hooks_init();
#endif
	pr_info("registered /dev/metis and /dev/metis_link (version %s)\n",
		metis_version);
	return 0;
}

static void __exit xiaomi_metis_exit(void)
{
#ifdef ROTHKO_TASK_POLICY
	metis_hooks_exit();
#endif

	misc_deregister(&metis_link_misc);
	misc_deregister(&metis_misc);
#ifdef ROTHKO_TASK_POLICY
	cancel_delayed_work_sync(&metis_expiry_work);
	cancel_delayed_work_sync(&metis_fboost_work);
	mutex_lock(&metis_expiry_lock);
	metis_reset_foreground_locked(true);
	mutex_unlock(&metis_expiry_lock);
	metis_fboost_exit();
#endif
}

module_init(xiaomi_metis_init);
module_exit(xiaomi_metis_exit);

MODULE_DESCRIPTION("Xiaomi Metis compatibility nodes for rothko 6.18");
MODULE_LICENSE("GPL");
