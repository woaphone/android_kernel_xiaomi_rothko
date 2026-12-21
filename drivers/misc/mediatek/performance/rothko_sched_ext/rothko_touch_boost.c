// SPDX-License-Identifier: GPL-2.0
/*
 * rothko_touch_boost.c - port of the stock MediaTek touch_boost.ko
 * (touch_boost.c + xiaomi_touch_common touch IRQ boost) to Linux 6.18.
 *
 * Provenance:
 *   - stock rothko 6.1 touch_boost.ko (Android16 platform-ramdisk) symbols
 *     touch_boost, send_boost_cmd, touch_boost_get_cmd, notify_fpsgo_is_boost,
 *     ktchboost_thread, ktchboost_interrupt_thread, dbs_input_event and the
 *     /proc/touch_boost/<name> parameter nodes.
 *   - reference source kernel_device_modules-6.1/drivers/misc/mediatek/
 *     performance/touch_boost/touch_boost.c and the touch IRQ helpers in the
 *     stock xiaomi_touch_common.ko (init_touch_irq, touch_irq_boost,
 *     touch_irq_cpumask, touch_irq_boost_switch, remove_touch_irq_boost).
 *   - DT properties on the stock xiaomi_touch@0 node: normal_cpu_mask,
 *     game_cpu_mask, game_irq_boost_target, game_boost_support,
 *     normal_irq_boost_target, normal_boost_support.
 *
 * The stock 6.1 tree provides set_top_grp_aware(), group_set_threshold(),
 * group_reset_threshold() (and getters) from scheduler.ko (eas/grp_awr.c and
 * eas/group.c).  Those symbols do not exist in this 6.18 tree, so this file
 * now implements the same ABI and state machine locally:
 *   - set_top_grp_aware(): force-ctrl + refcount state, top_grp_aware flag
 *     and group-DVFS control state, validated the same way as stock.
 *   - group_set_threshold()/group_reset_threshold(): 4-group threshold table
 *     (0..100, default 20) plus the derived group threshold utilization using
 *     the real CPU capacity of cluster 0.
 * The MTK FLT/group-aware scheduler consumer (grp_awr_update_grp_awr_util())
 * is not part of the 6.18 scheduler, so no scheduler gear hint is emitted;
 * the state/getters are exported for an in-tree or vendor consumer and the
 * gas_for_ta/gas_threshold_for_ta proc interface now drives real kernel state.
 */

#define pr_fmt(fmt) "[touch_boost] " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/list.h>
#include <linux/input.h>
#include <linux/cpufreq.h>
#include <linux/pm_qos.h>
#include <linux/of.h>
#include <linux/cpumask.h>
#include <linux/namei.h>
#include <linux/path.h>
#include <linux/fs.h>
#include <linux/workqueue.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/math64.h>
#include <linux/atomic.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/device.h>
#include <linux/arch_topology.h>

#include "rothko_sched_ext.h"

#define CLUSTER_MAX		3
#define TB_MAX_POLICIES		8
#define TB_MAX_OPPS		128
#define TOUCH_TIMEOUT_MS	100
#define TOUCH_FSTB_ACTIVE_MS	100
#define TOUCH_UP		0
#define TOUCH_DOWN		1
#define TB_GROUP_ID_RECORD_MAX	4
#define TB_GRP_THRESHOLD_DEFAULT	20
#define TB_GRP_THRESHOLD_UTIL_DEFAULT	460
#define TB_FLT_MODE2_EN		2

typedef void (*fpsgo_notify_is_boost_cb)(int fpsgo_is_boosting);

extern int (*fpsgo_get_fstb_active_fp)(long long time_diff);
extern int (*fpsgo_wait_fstb_active_fp)(void);
extern int (*register_get_fpsgo_is_boosting_fp)(fpsgo_notify_is_boost_cb);
extern int (*unregister_get_fpsgo_is_boosting_fp)(fpsgo_notify_is_boost_cb);

/*
 * Stock mtk_ioctl_touch_boost exports this function-pointer slot and
 * touch_boost.ko fills it at init.  The consumer module is absent in 6.18,
 * so provide the same slot here for ABI/tooling compatibility and testing.
 */
void (*touch_boost_get_cmd_fp)(int *cmd, int *enable,
	int *deboost_when_render, int *active_time, int *boost_duration,
	int *idleprefer_ta, int *idleprefer_fg, int *util_ta, int *util_fg,
	int *cpufreq_c0, int *cpufreq_c1, int *cpufreq_c2,
	int *boost_up, int *boost_down);
EXPORT_SYMBOL_GPL(touch_boost_get_cmd_fp);

void touch_boost_get_cmd(int *cmd, int *enable_out,
	int *deboost_out, int *active_time_out, int *boost_duration_out,
	int *idleprefer_ta_out, int *idleprefer_fg_out, int *util_ta_out,
	int *util_fg_out, int *cpufreq_c0, int *cpufreq_c1, int *cpufreq_c2,
	int *boost_up_out, int *boost_down_out);

/* Stock scheduler.ko group-aware scheduling ABI implemented locally. */
void set_top_grp_aware(int val, int force_ctrl);
int get_top_grp_aware(void);
int get_top_grp_aware_refcnt(void);
int group_set_threshold(int grp_id, int val);
int group_reset_threshold(int grp_id);
int group_get_threshold(int grp_id);
int group_get_threshold_util(int grp_id);

enum {
	DEBOOST_WEHN_RENDERING = 1,
	DEBOOST_WEHN_FPSGO_BOOST = 2,
};

enum {
	TOUCH_BOOST_UNKNOWN = -1,
	TOUCH_BOOST_CPU = 0,
};

struct tb_cluster {
	u32 max_khz;
	int opp_cnt;
	u32 opp_khz[TB_MAX_OPPS];
	struct freq_qos_request min_req;
	struct freq_qos_request max_req;
	struct freq_qos_request irq_req;
	bool min_added;
	bool max_added;
	bool irq_added;
};

struct tb_boost_state {
	spinlock_t touch_lock;
	wait_queue_head_t wq;
	struct task_struct *thread;
	struct task_struct *thread_interrupt;
	int touch_event;
	atomic_t event;
};

struct tb_k_list {
	struct list_head queue_list;
	int _cmd;
	int _enable;
	int _boost_duration;
	int _active_time;
	int _deboost_when_render;
	int _idleprefer_ta;
	int _idleprefer_fg;
	int _util_ta;
	int _util_fg;
	int _cpufreq_c0;
	int _cpufreq_c1;
	int _cpufreq_c2;
	int _boost_up;
	int _boost_down;
};

struct tb_irq_boost_cfg {
	bool parsed;
	bool game_support;
	bool normal_support;
	bool have_game_mask;
	bool have_normal_mask;
	bool game_mode;
	cpumask_t game_mask;
	cpumask_t normal_mask;
	u32 game_target[TB_MAX_POLICIES];
	int game_target_cnt;
	u32 normal_target[TB_MAX_POLICIES];
	int normal_target_cnt;
};

enum tb_param_kind {
	TB_INT,
	TB_LL,
	TB_OPP,
	TB_FORCE_STOP,
	TB_GAS_FOR_TA,
	TB_GAS_THRESH,
	TB_STATS,
};

struct tb_param {
	const char *name;
	enum tb_param_kind kind;
	void *ptr;
	int cid;
};

static struct tb_cluster tb_cl[TB_MAX_POLICIES];
static int policy_num;

static int enable = 1;
static int gas_for_ta_enabled;
static int gas_threshold_for_ta;
static int boost_ta = 1;
static int boost_fg = 1;
static int idleprefer_ta = 1;
static int idleprefer_fg = 1;
static int boost_opp_cluster[CLUSTER_MAX] = { -1, -1, -1 };
static int deboost_when_render = 1;
static int boost_up;
static int boost_down = 1;
static int force_stop_boost;
static long long active_time = TOUCH_FSTB_ACTIVE_MS;
static long long boost_duration = TOUCH_TIMEOUT_MS;
static struct hrtimer hrt1;
static struct workqueue_struct *tb_wq;
static struct tb_boost_state ktchboost;
static struct tb_irq_boost_cfg tb_irq;
static int my_tid = -1;
static int touch_boost_on;
static int gas_for_ta_on;
static int isFpsgoBoosting;
static int fpsgo_callback_registered;
static DEFINE_MUTEX(fpsgo_boost_lock);
static struct proc_dir_entry *tb_dir;

static LIST_HEAD(tb_cmd_head);
static int condition_get_cmd;
static DEFINE_MUTEX(tch2pwr_lock);
static DECLARE_WAIT_QUEUE_HEAD(pwr_queue);

static atomic64_t tb_stat_boost_start = ATOMIC64_INIT(0);
static atomic64_t tb_stat_boost_stop = ATOMIC64_INIT(0);
static atomic64_t tb_stat_game_on = ATOMIC64_INIT(0);
static atomic64_t tb_stat_game_off = ATOMIC64_INIT(0);
static atomic64_t tb_stat_irq_affinity_set = ATOMIC64_INIT(0);
static atomic64_t tb_stat_irq_affinity_fail = ATOMIC64_INIT(0);
static atomic64_t tb_stat_input_events = ATOMIC64_INIT(0);
static atomic64_t tb_stat_fpsgo_cb = ATOMIC64_INIT(0);
static atomic64_t tb_stat_grp_aware = ATOMIC64_INIT(0);
static atomic64_t tb_stat_grp_threshold = ATOMIC64_INIT(0);

/* Group-aware scheduling state (stock eas/grp_awr.c + eas/group.c ABI). */
static DEFINE_MUTEX(tb_grp_lock);
static int tb_grp_threshold[TB_GROUP_ID_RECORD_MAX] = {
	TB_GRP_THRESHOLD_DEFAULT, TB_GRP_THRESHOLD_DEFAULT,
	TB_GRP_THRESHOLD_DEFAULT, TB_GRP_THRESHOLD_DEFAULT
};
static int tb_grp_threshold_util[TB_GROUP_ID_RECORD_MAX] = {
	TB_GRP_THRESHOLD_UTIL_DEFAULT, TB_GRP_THRESHOLD_UTIL_DEFAULT,
	TB_GRP_THRESHOLD_UTIL_DEFAULT, TB_GRP_THRESHOLD_UTIL_DEFAULT
};
static int tb_top_grp_aware;
static int tb_top_grp_ctrl_refcnt;
static int tb_top_grp_force_ctrl;
static int tb_grp_dvfs_ctrl;
static unsigned int tb_grp0_weight = 1;
static unsigned int tb_grp0_capacity = 1024;

static void tb_notify_touch_up_timeout(struct work_struct *work);
static DECLARE_WORK(mt_touch_timeout_work, tb_notify_touch_up_timeout);

static u64 tb_grp_threshold_util_raw(int grp_id)
{
	u64 cap = READ_ONCE(tb_grp0_capacity);
	u64 weight = READ_ONCE(tb_grp0_weight);
	u32 thr = (u32)tb_grp_threshold[grp_id];

	return div_u64(cap * weight * thr, 100);
}

static void tb_grp_update_threshold_util_locked(void)
{
	int i;

	for (i = 0; i < TB_GROUP_ID_RECORD_MAX; i++)
		WRITE_ONCE(tb_grp_threshold_util[i],
			   (int)tb_grp_threshold_util_raw(i));
}

static void tb_grp_init_capacity(void)
{
	struct cpufreq_policy *policy;
	int cpu = cpumask_first(cpu_possible_mask);
	unsigned int weight = 1;
	unsigned long cap;

	policy = cpufreq_cpu_get(cpu);
	if (policy) {
		if (!cpumask_empty(policy->related_cpus)) {
			cpu = cpumask_first(policy->related_cpus);
			weight = cpumask_weight(policy->related_cpus);
		}
		cpufreq_cpu_put(policy);
	}
	cap = arch_scale_cpu_capacity(cpu);
	if (!cap)
		cap = 1024;
	WRITE_ONCE(tb_grp0_weight, weight ? weight : 1);
	WRITE_ONCE(tb_grp0_capacity, (unsigned int)cap);
	mutex_lock(&tb_grp_lock);
	tb_grp_update_threshold_util_locked();
	mutex_unlock(&tb_grp_lock);
}

static void tb_grp_ctrl_locked(bool enable)
{
	WRITE_ONCE(tb_grp_dvfs_ctrl, enable ? TB_FLT_MODE2_EN : 0);
}

void set_top_grp_aware(int val, int force_ctrl)
{
	mutex_lock(&tb_grp_lock);
	if (force_ctrl == 1) {
		if (val == -1)
			tb_top_grp_force_ctrl = 0;
		else
			tb_top_grp_force_ctrl = 1;
	} else {
		if (val)
			tb_top_grp_ctrl_refcnt++;
		else
			tb_top_grp_ctrl_refcnt--;
	}

	if (tb_top_grp_force_ctrl == 1) {
		if (val == 1) {
			tb_grp_ctrl_locked(true);
			tb_top_grp_aware = 1;
		} else if (val == 0) {
			tb_grp_ctrl_locked(false);
			tb_top_grp_aware = 0;
		}
	} else if (tb_top_grp_force_ctrl == 0) {
		if (tb_top_grp_ctrl_refcnt > 0) {
			tb_grp_ctrl_locked(true);
			tb_top_grp_aware = 1;
		} else {
			tb_grp_ctrl_locked(false);
			tb_top_grp_aware = 0;
		}
	}
	atomic64_inc(&tb_stat_grp_aware);
	mutex_unlock(&tb_grp_lock);
}
EXPORT_SYMBOL(set_top_grp_aware);

int get_top_grp_aware(void)
{
	return READ_ONCE(tb_top_grp_aware);
}
EXPORT_SYMBOL(get_top_grp_aware);

int get_top_grp_aware_refcnt(void)
{
	return READ_ONCE(tb_top_grp_ctrl_refcnt);
}
EXPORT_SYMBOL(get_top_grp_aware_refcnt);

int group_set_threshold(int grp_id, int val)
{
	if (grp_id < 0 || grp_id >= TB_GROUP_ID_RECORD_MAX ||
	    val < 0 || val > 100)
		return -1;
	mutex_lock(&tb_grp_lock);
	tb_grp_threshold[grp_id] = val;
	tb_grp_update_threshold_util_locked();
	mutex_unlock(&tb_grp_lock);
	atomic64_inc(&tb_stat_grp_threshold);
	return 0;
}
EXPORT_SYMBOL(group_set_threshold);

int group_reset_threshold(int grp_id)
{
	if (grp_id < 0 || grp_id >= TB_GROUP_ID_RECORD_MAX)
		return -1;
	mutex_lock(&tb_grp_lock);
	tb_grp_threshold[grp_id] = TB_GRP_THRESHOLD_DEFAULT;
	tb_grp_update_threshold_util_locked();
	mutex_unlock(&tb_grp_lock);
	atomic64_inc(&tb_stat_grp_threshold);
	return 0;
}
EXPORT_SYMBOL(group_reset_threshold);

int group_get_threshold(int grp_id)
{
	if (grp_id < 0 || grp_id >= TB_GROUP_ID_RECORD_MAX)
		return 0;
	return READ_ONCE(tb_grp_threshold[grp_id]);
}
EXPORT_SYMBOL(group_get_threshold);

int group_get_threshold_util(int grp_id)
{
	if (grp_id < 0 || grp_id >= TB_GROUP_ID_RECORD_MAX)
		return -1;
	return READ_ONCE(tb_grp_threshold_util[grp_id]);
}
EXPORT_SYMBOL(group_get_threshold_util);

static int tb_update_min(int cid, int value)
{
	if (cid < 0 || cid >= policy_num || !tb_cl[cid].min_added)
		return -EINVAL;
	return freq_qos_update_request(&tb_cl[cid].min_req, value);
}

static void tb_send_boost_cmd(int enable_cmd)
{
	struct tb_k_list *node;

	mutex_lock(&tch2pwr_lock);
	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		goto out;

	node->_cmd = TOUCH_BOOST_CPU;
	node->_enable = enable_cmd;
	node->_active_time = active_time;
	node->_deboost_when_render = deboost_when_render;
	node->_boost_duration = boost_duration;
	node->_idleprefer_ta = idleprefer_ta;
	node->_idleprefer_fg = idleprefer_fg;
	node->_util_ta = boost_ta;
	node->_util_fg = boost_fg;
	node->_cpufreq_c0 = tb_cl[0].opp_cnt ? (int)tb_cl[0].max_khz : 0;
	node->_cpufreq_c1 = tb_cl[1].opp_cnt ? (int)tb_cl[1].max_khz : 0;
	node->_cpufreq_c2 = tb_cl[2].opp_cnt ? (int)tb_cl[2].max_khz : 0;
	node->_boost_up = boost_up;
	node->_boost_down = boost_down;

	list_add_tail(&node->queue_list, &tb_cmd_head);
	condition_get_cmd = 1;
out:
	mutex_unlock(&tch2pwr_lock);
	wake_up_interruptible(&pwr_queue);
}

void touch_boost_get_cmd(int *cmd, int *enable_out,
	int *deboost_out, int *active_time_out, int *boost_duration_out,
	int *idleprefer_ta_out, int *idleprefer_fg_out, int *util_ta_out,
	int *util_fg_out, int *cpufreq_c0, int *cpufreq_c1, int *cpufreq_c2,
	int *boost_up_out, int *boost_down_out)
{
	struct tb_k_list *node = NULL;

	wait_event_interruptible(pwr_queue, condition_get_cmd);

	mutex_lock(&tch2pwr_lock);
	if (!list_empty(&tb_cmd_head)) {
		node = list_first_entry(&tb_cmd_head, struct tb_k_list, queue_list);
		*cmd = node->_cmd;
		*enable_out = node->_enable;
		*active_time_out = node->_active_time;
		*boost_duration_out = node->_boost_duration;
		*deboost_out = node->_deboost_when_render;
		*idleprefer_ta_out = node->_idleprefer_ta;
		*idleprefer_fg_out = node->_idleprefer_fg;
		*util_ta_out = node->_util_ta;
		*util_fg_out = node->_util_fg;
		*cpufreq_c0 = node->_cpufreq_c0;
		*cpufreq_c1 = node->_cpufreq_c1;
		*cpufreq_c2 = node->_cpufreq_c2;
		*boost_up_out = node->_boost_up;
		*boost_down_out = node->_boost_down;
		list_del(&node->queue_list);
		kfree(node);
	}
	if (list_empty(&tb_cmd_head))
		condition_get_cmd = 0;
	mutex_unlock(&tch2pwr_lock);
}
EXPORT_SYMBOL_GPL(touch_boost_get_cmd);

static void tb_notify_touch_up_timeout(struct work_struct *work)
{
	int i;

	for (i = 0; i < policy_num; i++)
		tb_update_min(i, 0);

	touch_boost_on = 0;
	atomic64_inc(&tb_stat_boost_stop);
	tb_send_boost_cmd(0);
}

static enum hrtimer_restart mt_touch_timeout(struct hrtimer *timer)
{
	if (tb_wq)
		queue_work(tb_wq, &mt_touch_timeout_work);

	return HRTIMER_NORESTART;
}

static void tb_enable_touch_boost_timer(void)
{
	ktime_t ktime;

	if (boost_duration <= 0)
		return;
	ktime = ktime_set(0, (s64)boost_duration * 1000000LL);
	hrtimer_start(&hrt1, ktime, HRTIMER_MODE_REL);
}

static void tb_disable_touch_boost_timer(void)
{
	hrtimer_cancel(&hrt1);
}

static void tb_set_gas_threshold_for_ta(int val)
{
	int ret;

	if (val == -1)
		ret = group_reset_threshold(0);
	else
		ret = group_set_threshold(0, gas_threshold_for_ta);
	if (ret)
		pr_warn("gas_threshold_for_ta=%d group 0 update failed: %d\n",
			val, ret);
}

static void tb_set_gas_for_ta(int enabled)
{
	if (!gas_for_ta_on && enabled) {
		set_top_grp_aware(1, 0);
		gas_for_ta_on = 1;
	} else if (gas_for_ta_on && !enabled) {
		set_top_grp_aware(0, 0);
		gas_for_ta_on = 0;
	}
}

static void tb_force_stop_touch_boost(void)
{
	int i;

	tb_disable_touch_boost_timer();
	for (i = 0; i < policy_num; i++)
		tb_update_min(i, 0);
	tb_send_boost_cmd(0);
	touch_boost_on = 0;
	force_stop_boost = 0;
	atomic64_inc(&tb_stat_boost_stop);
}

static void tb_notify_fpsgo_is_boost(int is_boosting)
{
	mutex_lock(&fpsgo_boost_lock);
	isFpsgoBoosting = is_boosting;
	mutex_unlock(&fpsgo_boost_lock);
	atomic64_inc(&tb_stat_fpsgo_cb);

	if (deboost_when_render == DEBOOST_WEHN_FPSGO_BOOST && is_boosting)
		tb_force_stop_touch_boost();
}

static int tb_get_fpsgo_status(void)
{
	int is_boosting;

	if (!fpsgo_callback_registered && register_get_fpsgo_is_boosting_fp) {
		if (!register_get_fpsgo_is_boosting_fp(tb_notify_fpsgo_is_boost))
			fpsgo_callback_registered = 1;
	}

	mutex_lock(&fpsgo_boost_lock);
	is_boosting = isFpsgoBoosting;
	mutex_unlock(&fpsgo_boost_lock);
	return is_boosting;
}

static void touch_boost_work(void)
{
	int i, isact = 0;
	int fpsgo_boosting;

	fpsgo_boosting = tb_get_fpsgo_status();
	if (!fpsgo_boosting)
		tb_send_boost_cmd(0);

	switch (deboost_when_render) {
	case DEBOOST_WEHN_RENDERING:
		if (fpsgo_get_fstb_active_fp)
			isact = fpsgo_get_fstb_active_fp(active_time * 1000);
		if (isact || !enable)
			return;
		break;
	case DEBOOST_WEHN_FPSGO_BOOST:
		fpsgo_boosting = tb_get_fpsgo_status();
		if (fpsgo_boosting || !enable)
			return;
		break;
	default:
		break;
	}

	tb_disable_touch_boost_timer();
	tb_enable_touch_boost_timer();

	for (i = 0; i < policy_num; i++) {
		int idx = boost_opp_cluster[i];

		if (idx >= 0 && idx < tb_cl[i].opp_cnt && tb_cl[i].min_added)
			tb_update_min(i, tb_cl[i].opp_khz[idx]);
	}

	touch_boost_on = 1;
	atomic64_inc(&tb_stat_boost_start);
	tb_send_boost_cmd(1);
}

static int ktchboost_thread(void *ptr)
{
	int event;

	my_tid = current->pid;
	while (!kthread_should_stop()) {
		if (!atomic_read(&ktchboost.event)) {
			wait_event_interruptible(ktchboost.wq,
				atomic_read(&ktchboost.event) ||
				kthread_should_stop());
			if (kthread_should_stop())
				break;
		}
		atomic_dec(&ktchboost.event);
		event = READ_ONCE(ktchboost.touch_event);
		pr_debug("touch_event=%d\n", event);
		touch_boost_work();
	}
	return 0;
}

static int ktchboost_interrupt_thread(void *ptr)
{
	while (!kthread_should_stop()) {
		if (fpsgo_wait_fstb_active_fp &&
		    deboost_when_render == DEBOOST_WEHN_RENDERING)
			fpsgo_wait_fstb_active_fp();
		else
			msleep(60000);

		if (kthread_should_stop())
			break;
		if (READ_ONCE(touch_boost_on))
			tb_force_stop_touch_boost();
	}
	return 0;
}

static void dbs_input_touch_boost(unsigned int type, unsigned int code, int value)
{
	unsigned long flags;

	spin_lock_irqsave(&ktchboost.touch_lock, flags);
	ktchboost.touch_event = value;
	spin_unlock_irqrestore(&ktchboost.touch_lock, flags);

	atomic_inc(&ktchboost.event);
	wake_up(&ktchboost.wq);
}

static void dbs_input_event(struct input_handle *handle, unsigned int type,
			    unsigned int code, int value)
{
	atomic64_inc(&tb_stat_input_events);
	if (!enable)
		return;
	if (type != EV_KEY || code != BTN_TOUCH)
		return;
	if ((value == TOUCH_DOWN && boost_down) ||
	    (value == TOUCH_UP && boost_up))
		dbs_input_touch_boost(type, code, value);
}

static int dbs_input_connect(struct input_handler *handler,
			     struct input_dev *dev,
			     const struct input_device_id *id)
{
	struct input_handle *handle;
	int error;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;
	handle->dev = dev;
	handle->handler = handler;
	handle->name = "perfmgr";

	error = input_register_handle(handle);
	if (error)
		goto err_register;

	error = input_open_device(handle);
	if (error)
		goto err_open;

	return 0;

err_open:
	input_unregister_handle(handle);
err_register:
	kfree(handle);
	return error;
}

static void dbs_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id dbs_ids[] = {
	{ .driver_info = 1 },
	{ },
};

static struct input_handler dbs_input_handler = {
	.event = dbs_input_event,
	.connect = dbs_input_connect,
	.disconnect = dbs_input_disconnect,
	.name = "cpufreq_ond",
	.id_table = dbs_ids,
};

/*
 * Touch IRQ boost / cpumask support from stock xiaomi_touch_common.ko.
 * DT properties are read from the stock "xiaomi,touch-spi" node.
 */
static void tb_parse_touch_dt(void)
{
	struct device_node *np;
	u32 val;
	int cnt;

	np = of_find_compatible_node(NULL, NULL, "xiaomi,touch-spi");
	if (!np) {
		pr_info("xiaomi,touch-spi DT node not found; IRQ boost/affinity disabled\n");
		return;
	}

	tb_irq.game_support = of_property_read_bool(np, "game_boost_support");
	tb_irq.normal_support = of_property_read_bool(np, "normal_boost_support");

	if (!of_property_read_u32(np, "game_cpu_mask", &val) && val) {
		int cpu;

		cpumask_clear(&tb_irq.game_mask);
		for (cpu = 0; cpu < nr_cpu_ids; cpu++)
			if (val & BIT(cpu))
				cpumask_set_cpu(cpu, &tb_irq.game_mask);
		tb_irq.have_game_mask = !cpumask_empty(&tb_irq.game_mask);
	}
	if (!of_property_read_u32(np, "normal_cpu_mask", &val) && val) {
		int cpu;

		cpumask_clear(&tb_irq.normal_mask);
		for (cpu = 0; cpu < nr_cpu_ids; cpu++)
			if (val & BIT(cpu))
				cpumask_set_cpu(cpu, &tb_irq.normal_mask);
		tb_irq.have_normal_mask = !cpumask_empty(&tb_irq.normal_mask);
	}

	cnt = of_property_count_elems_of_size(np, "game_irq_boost_target",
					     sizeof(u32));
	if (cnt > 0) {
		int n = min_t(int, cnt, TB_MAX_POLICIES);

		if (!of_property_read_u32_array(np, "game_irq_boost_target",
						tb_irq.game_target, n))
			tb_irq.game_target_cnt = n;
	} else if (!of_property_read_u32(np, "game_irq_boost_target", &val)) {
		tb_irq.game_target[0] = val;
		tb_irq.game_target_cnt = 1;
	}

	cnt = of_property_count_elems_of_size(np, "normal_irq_boost_target",
					     sizeof(u32));
	if (cnt > 0) {
		int n = min_t(int, cnt, TB_MAX_POLICIES);

		if (!of_property_read_u32_array(np, "normal_irq_boost_target",
						tb_irq.normal_target, n))
			tb_irq.normal_target_cnt = n;
	} else if (!of_property_read_u32(np, "normal_irq_boost_target", &val)) {
		tb_irq.normal_target[0] = val;
		tb_irq.normal_target_cnt = 1;
	}

	tb_irq.parsed = true;
	pr_info("touch IRQ boost DT: game_support=%d normal_support=%d game_mask=%*pbl normal_mask=%*pbl target_cnt=%d/%d\n",
		tb_irq.game_support, tb_irq.normal_support,
		cpumask_pr_args(&tb_irq.game_mask),
		cpumask_pr_args(&tb_irq.normal_mask),
		tb_irq.game_target_cnt, tb_irq.normal_target_cnt);
	of_node_put(np);
}

static u32 tb_target_for(const u32 *arr, int cnt, int idx)
{
	if (cnt <= 0)
		return 0;
	if (idx < cnt)
		return arr[idx];
	return arr[cnt - 1];
}

static void tb_apply_irq_boost(bool game)
{
	int i;

	tb_irq.game_mode = game;
	for (i = 0; i < policy_num; i++) {
		u32 target = 0;

		if (game && tb_irq.game_support)
			target = tb_target_for(tb_irq.game_target,
					       tb_irq.game_target_cnt, i);
		else if (!game && tb_irq.normal_support)
			target = tb_target_for(tb_irq.normal_target,
					       tb_irq.normal_target_cnt, i);
		if (target > tb_cl[i].max_khz)
			target = tb_cl[i].max_khz;
		if (tb_cl[i].irq_added)
			freq_qos_update_request(&tb_cl[i].irq_req, target);
	}
}

void rothko_touch_boost_game_mode(bool game_mode)
{
	if (!tb_irq.parsed)
		return;

	tb_apply_irq_boost(game_mode);
	if (game_mode)
		atomic64_inc(&tb_stat_game_on);
	else
		atomic64_inc(&tb_stat_game_off);
}
EXPORT_SYMBOL_GPL(rothko_touch_boost_game_mode);

void rothko_touch_boost_irq_enter(void)
{
	const struct cpumask *mask = NULL;
	int ret;

	if (!tb_irq.parsed || in_interrupt())
		return;

	if (tb_irq.game_mode) {
		if (tb_irq.have_game_mask)
			mask = &tb_irq.game_mask;
		else if (tb_irq.have_normal_mask)
			mask = &tb_irq.normal_mask;
	} else if (tb_irq.have_normal_mask) {
		mask = &tb_irq.normal_mask;
	}
	if (!mask)
		return;

	if (cpumask_equal(&current->cpus_mask, mask))
		return;

	ret = set_cpus_allowed_ptr(current, mask);
	if (ret)
		atomic64_inc(&tb_stat_irq_affinity_fail);
	else
		atomic64_inc(&tb_stat_irq_affinity_set);
}
EXPORT_SYMBOL_GPL(rothko_touch_boost_irq_enter);

static void tb_policy_init(void)
{
	int cpu;

	for (cpu = cpumask_first(cpu_possible_mask);
	     cpu < nr_cpu_ids;
	     cpu = cpumask_next(cpu, cpu_possible_mask)) {
		struct cpufreq_policy *policy;
		struct cpufreq_frequency_table *pos;
		struct tb_cluster *c;
		u32 khz[TB_MAX_OPPS];
		int n = 0, i, j, last;

		policy = cpufreq_cpu_get(cpu);
		if (!policy)
			continue;
		if (policy_num >= TB_MAX_POLICIES) {
			cpufreq_cpu_put(policy);
			break;
		}

		c = &tb_cl[policy_num];
		memset(c, 0, sizeof(*c));

		if (policy->freq_table) {
			cpufreq_for_each_valid_entry(pos, policy->freq_table) {
				if (n < TB_MAX_OPPS)
					khz[n++] = pos->frequency;
			}
		}
		/* descending insertion sort, matching stock sort(cmp_uint) */
		for (i = 1; i < n; i++) {
			u32 v = khz[i];

			j = i - 1;
			while (j >= 0 && khz[j] < v) {
				khz[j + 1] = khz[j];
				j--;
			}
			khz[j + 1] = v;
		}
		c->opp_cnt = n;
		for (i = 0; i < n; i++)
			c->opp_khz[i] = khz[i];
		c->max_khz = n ? khz[0] : policy->max;

		/*
		 * freq_qos_add_request() returns 1 when the effective
		 * constraint changed (the normal case for a MAX request whose
		 * default is S32_MAX), 0 when it did not change, and a negative
		 * error code on failure.  Only ret < 0 is an error.
		 */
		if (freq_qos_add_request(&policy->constraints, &c->min_req,
					 FREQ_QOS_MIN, 0) >= 0)
			c->min_added = true;
		else
			pr_err("policy %d: freq_qos_add_request(min) failed\n",
			       policy_num);
		if (freq_qos_add_request(&policy->constraints, &c->max_req,
					 FREQ_QOS_MAX, c->max_khz) >= 0)
			c->max_added = true;
		else
			pr_err("policy %d: freq_qos_add_request(max) failed\n",
			       policy_num);
		if (freq_qos_add_request(&policy->constraints, &c->irq_req,
					 FREQ_QOS_MIN, 0) >= 0)
			c->irq_added = true;
		else
			pr_err("policy %d: freq_qos_add_request(irq) failed\n",
			       policy_num);

		policy_num++;
		last = cpumask_last(policy->related_cpus);
		cpufreq_cpu_put(policy);
		if (last > cpu)
			cpu = last;
	}
	pr_info("cpu_policy_init: policy_num=%d\n", policy_num);
}

static bool tb_path_exists(const char *path)
{
	struct path p;

	if (!kern_path(path, 0, &p)) {
		path_put(&p);
		return true;
	}
	return false;
}

static ssize_t tb_proc_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct tb_param *param = pde_data(file_inode(file));
	char buf[768];
	int n = 0;

	if (*ppos != 0)
		return 0;

	switch (param->kind) {
	case TB_INT:
		n = scnprintf(buf, sizeof(buf), "%d\n", *(int *)param->ptr);
		break;
	case TB_LL:
		n = scnprintf(buf, sizeof(buf), "%lld\n",
			      *(long long *)param->ptr);
		break;
	case TB_OPP:
		n = scnprintf(buf, sizeof(buf), "%d\n",
			      boost_opp_cluster[param->cid]);
		break;
	case TB_FORCE_STOP:
		n = scnprintf(buf, sizeof(buf), "%d\n", force_stop_boost);
		break;
	case TB_GAS_FOR_TA:
		n = scnprintf(buf, sizeof(buf), "%d\n", gas_for_ta_enabled);
		break;
	case TB_GAS_THRESH:
		n = scnprintf(buf, sizeof(buf), "%d\n", gas_threshold_for_ta);
		break;
	case TB_STATS:
		n = scnprintf(buf, sizeof(buf),
			"policy_num=%d enable=%d touch_boost_on=%d game=%d\n"
			"boost_start=%lld boost_stop=%lld game_on=%lld game_off=%lld\n"
			"irq_affinity_ok=%lld irq_affinity_fail=%lld input_events=%lld fpsgo_cb=%lld\n"
			"grp: top_aware=%d refcnt=%d force=%d dvfs_ctrl=%d thr0=%d thr0_util=%d cap0=%u weight0=%u\n",
			policy_num, enable, touch_boost_on, tb_irq.game_mode,
			atomic64_read(&tb_stat_boost_start),
			atomic64_read(&tb_stat_boost_stop),
			atomic64_read(&tb_stat_game_on),
			atomic64_read(&tb_stat_game_off),
			atomic64_read(&tb_stat_irq_affinity_set),
			atomic64_read(&tb_stat_irq_affinity_fail),
			atomic64_read(&tb_stat_input_events),
			atomic64_read(&tb_stat_fpsgo_cb),
			get_top_grp_aware(), get_top_grp_aware_refcnt(),
			READ_ONCE(tb_top_grp_force_ctrl),
			READ_ONCE(tb_grp_dvfs_ctrl),
			group_get_threshold(0), group_get_threshold_util(0),
			READ_ONCE(tb_grp0_capacity),
			READ_ONCE(tb_grp0_weight));
		break;
	default:
		return -EINVAL;
	}

	return simple_read_from_buffer(ubuf, count, ppos, buf, min_t(int, n,
					(int)sizeof(buf)));
}

static ssize_t tb_proc_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	struct tb_param *param = pde_data(file_inode(file));
	char buf[64];
	int val, ret;
	long long llval;

	if (param->kind == TB_STATS)
		return -EACCES;
	if (count == 0 || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (param->kind == TB_LL) {
		ret = kstrtoll(buf, 10, &llval);
		if (ret)
			return ret;
		*(long long *)param->ptr = llval;
		return count;
	}

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;

	switch (param->kind) {
	case TB_INT:
		*(int *)param->ptr = val;
		break;
	case TB_OPP:
		if (param->cid >= 0 && param->cid < policy_num &&
		    tb_cl[param->cid].opp_cnt > 0) {
			int cnt = tb_cl[param->cid].opp_cnt;

			if (val >= 0 && val < cnt)
				boost_opp_cluster[param->cid] = val;
			else
				boost_opp_cluster[param->cid] = cnt - 1;
		}
		break;
	case TB_FORCE_STOP:
		force_stop_boost = val;
		if (force_stop_boost == 1) {
			tb_force_stop_touch_boost();
			gas_for_ta_enabled = 0;
			gas_threshold_for_ta = 0;
			tb_set_gas_for_ta(0);
			tb_set_gas_threshold_for_ta(-1);
		}
		break;
	case TB_GAS_FOR_TA:
		gas_for_ta_enabled = val;
		tb_set_gas_for_ta(val);
		break;
	case TB_GAS_THRESH:
		gas_threshold_for_ta = val;
		tb_set_gas_threshold_for_ta(val);
		break;
	default:
		return -EINVAL;
	}
	return count;
}

static const struct proc_ops tb_proc_ops = {
	.proc_read = tb_proc_read,
	.proc_write = tb_proc_write,
	.proc_lseek = default_llseek,
};

static struct tb_param tb_params[] = {
	{ "enable", TB_INT, &enable, 0 },
	{ "boost_duration", TB_LL, &boost_duration, 0 },
	{ "boost_ta", TB_INT, &boost_ta, 0 },
	{ "boost_fg", TB_INT, &boost_fg, 0 },
	{ "idleprefer_ta", TB_INT, &idleprefer_ta, 0 },
	{ "idleprefer_fg", TB_INT, &idleprefer_fg, 0 },
	{ "active_time", TB_LL, &active_time, 0 },
	{ "boost_opp_cluster_0", TB_OPP, NULL, 0 },
	{ "boost_opp_cluster_1", TB_OPP, NULL, 1 },
	{ "boost_opp_cluster_2", TB_OPP, NULL, 2 },
	{ "force_stop_boost", TB_FORCE_STOP, &force_stop_boost, 0 },
	{ "deboost_when_render", TB_INT, &deboost_when_render, 0 },
	{ "gas_for_ta", TB_GAS_FOR_TA, &gas_for_ta_enabled, 0 },
	{ "gas_threshold_for_ta", TB_GAS_THRESH, &gas_threshold_for_ta, 0 },
	{ "boost_up", TB_INT, &boost_up, 0 },
	{ "boost_down", TB_INT, &boost_down, 0 },
	{ "stats", TB_STATS, NULL, 0 },
};

static void tb_create_proc(void)
{
	bool have_dir = tb_path_exists("/proc/touch_boost");
	int i;

	if (!have_dir) {
		tb_dir = proc_mkdir("touch_boost", NULL);
		if (!tb_dir) {
			pr_err("failed to create /proc/touch_boost\n");
			return;
		}
	}

	for (i = 0; i < ARRAY_SIZE(tb_params); i++) {
		struct proc_dir_entry *de;
		umode_t mode = (tb_params[i].kind == TB_STATS) ? 0444 : 0644;
		char path[64];

		if (have_dir && tb_params[i].kind == TB_FORCE_STOP &&
		    tb_path_exists("/proc/touch_boost/force_stop_boost")) {
			pr_notice("force_stop_boost is already owned by xiaomi_proc_nodes; keeping its sink\n");
			continue;
		}
		if (have_dir) {
			scnprintf(path, sizeof(path), "touch_boost/%s",
				  tb_params[i].name);
			de = proc_create_data(path, mode, NULL, &tb_proc_ops,
					      &tb_params[i]);
		} else {
			de = proc_create_data(tb_params[i].name, mode, tb_dir,
					      &tb_proc_ops, &tb_params[i]);
		}
		if (!de)
			pr_err("failed to create /proc/touch_boost/%s\n",
			       tb_params[i].name);
	}
}

static int __init touch_boost_init(void)
{
	int ret;

	tb_policy_init();
	tb_grp_init_capacity();
	tb_parse_touch_dt();

	tb_create_proc();

	tb_wq = create_singlethread_workqueue("mt_usrtch__work");
	if (!tb_wq) {
		pr_err("workqueue create failed\n");
		return -ENOMEM;
	}

	hrtimer_setup(&hrt1, mt_touch_timeout, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL);
	spin_lock_init(&ktchboost.touch_lock);
	init_waitqueue_head(&ktchboost.wq);
	atomic_set(&ktchboost.event, 0);

	ret = input_register_handler(&dbs_input_handler);
	if (ret)
		pr_warn("input_register_handler failed: %d\n", ret);

	if (policy_num > 0) {
		ktchboost.thread = kthread_run(ktchboost_thread, &ktchboost,
					       "touch_boost");
		if (IS_ERR(ktchboost.thread)) {
			pr_err("touch_boost kthread create failed\n");
			ktchboost.thread = NULL;
		}

		ktchboost.thread_interrupt = kthread_run(
			ktchboost_interrupt_thread, &ktchboost,
			"touch_boost_interrupt");
		if (IS_ERR(ktchboost.thread_interrupt)) {
			pr_err("touch_boost_interrupt kthread create failed\n");
			ktchboost.thread_interrupt = NULL;
		}
	}

	touch_boost_get_cmd_fp = touch_boost_get_cmd;
	fpsgo_callback_registered = 0;

	pr_info("touch_boost ready: policies=%d game_support=%d normal_support=%d grp_cap0=%u weight0=%u thr0=%d thr0_util=%d\n",
		policy_num, tb_irq.game_support, tb_irq.normal_support,
		READ_ONCE(tb_grp0_capacity), READ_ONCE(tb_grp0_weight),
		group_get_threshold(0), group_get_threshold_util(0));
	return 0;
}
late_initcall(touch_boost_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek TOUCH_BOOST (rothko 6.18 port)");
MODULE_AUTHOR("MediaTek Inc. / rothko port");
