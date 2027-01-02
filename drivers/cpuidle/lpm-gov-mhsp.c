// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek LPM MHSP (Multi-History State Predictor) cpuidle governor
 * 1:1 port from stock MT6989 OS4.0.2.0 lpm-gov-MHSP.ko to Linux 6.18.
 */

#include <linux/cpu.h>
#include <linux/cpuhotplug.h>
#include <linux/cpuidle.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/math.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/percpu.h>
#include <linux/pm_qos.h>
#include <linux/sched/idle.h>
#include <linux/string.h>
#include <linux/tick.h>
#include <linux/topology.h>
#include <trace/events/ipi.h>
#include <trace/hooks/cpuidle.h>

#define MHSP_HIST_5_SIZE	5
#define MHSP_HIST_32_SIZE	32
#define MHSP_HTMR_HIST_SIZE	16
#define MHSP_STD_THRESH_US	500ULL
#define MHSP_SHORT_RATIO_THRESH	1151U	/* count * 100 > 1151 -> >= 12/32 */
#define MHSP_DEEP_HIT_PCT_MIN	61U	/* deep_hit * 100 / deep_req < 61 */
#define MHSP_HTMR_EXTRA_NS	100000ULL
#define MHSP_HTMR_MARGIN_NS	1000ULL

/* predict_info bit definitions matching stock lpm-gov-MHSP.ko */
#define MHSP_PRED_SHORT_FALLBACK	BIT(0)
#define MHSP_PRED_LONG_CHECK		BIT(1)
#define MHSP_PRED_SHORT_HIT		BIT(3)
#define MHSP_PRED_LONG_1_PASS		0x4100U
#define MHSP_PRED_LONG_1_CLAMP		0x8100U
#define MHSP_PRED_LONG_2_PASS		0x4200U
#define MHSP_PRED_LONG_2_CLAMP		0x8200U
#define MHSP_PRED_LONG_0_PASS		0x4400U
#define MHSP_PRED_LONG_0_CLAMP		0x8400U
#define MHSP_PRED_HTMR_CLAMP		BIT(16)
#define MHSP_PRED_HTMR_RELEASE		BIT(17)
#define MHSP_PRED_HTMR_ARMED		BIT(19)
#define MHSP_PRED_NO_DEEP_STATE		BIT(20)
#define MHSP_PRED_LATENCY_WFI		BIT(21)
#define MHSP_PRED_SHORT_TIMER_WFI	BIT(22)
#define MHSP_PRED_ALL_DISABLED		BIT(23)

struct mhsp_cpu_state {
	bool htmr_merge;
	int ipi_pending;
	int in_idle;
	int ipi_wakeup;
	int enable;
	int last_idx;
	s64 latency_req;
	u64 predicted_ns;
	u64 next_timer_ns;
	unsigned int deepest_state;
	int htmr_wkup;
	unsigned int predict_info;

	bool htmr_cancel;
	int htmr_cnt;
	u64 hstate_resi_ns;
	int htmr_idx;
	int htmr_stat[2];
	int htmr_hist[MHSP_HTMR_HIST_SIZE];

	u64 slp_std;
	u32 hist_5[MHSP_HIST_5_SIZE];
	int hist_5_cnt;
	int hist_5_idx;
	int last_ipi_wakeup;
	int hist_5_short_cnt;

	int hist_32_cnt;
	int hist_32_idx;
	int hist_32_short_cnt;
	u32 hist_32[MHSP_HIST_32_SIZE];
	u32 hist_32_deep[MHSP_HIST_32_SIZE];
	u32 hstate_resi_us;
	u32 deep_req_cnt;
	u32 deep_hit_cnt;
};

struct mhsp_gov_info {
	int cpu;
	struct notifier_block nb;
	struct hrtimer histtimer;
	struct mhsp_cpu_state st;
};

static DEFINE_PER_CPU(struct mhsp_gov_info, mhsp_gov_infos);
static bool mhsp_traces_registered;

static enum hrtimer_restart mhsp_histtimer_fn(struct hrtimer *h)
{
	struct mhsp_gov_info *info = this_cpu_ptr(&mhsp_gov_infos);

	if (info->st.htmr_cancel) {
		info->st.htmr_cancel = false;
		return HRTIMER_NORESTART;
	}

	info->st.htmr_wkup = 1;
	return HRTIMER_NORESTART;
}

static void mhsp_ipi_raise(void *ignore, const struct cpumask *mask,
			   const char *unused)
{
	int cpu;

	for_each_cpu(cpu, mask) {
		struct mhsp_gov_info *info;

		if ((unsigned int)cpu >= nr_cpu_ids)
			break;
		info = per_cpu_ptr(&mhsp_gov_infos, cpu);
		WRITE_ONCE(info->st.ipi_pending, 1);
		if (READ_ONCE(info->st.in_idle))
			WRITE_ONCE(info->st.ipi_wakeup, 1);
	}
}

static void mhsp_ipi_entry(void *ignore, const char *unused)
{
	struct mhsp_gov_info *info = this_cpu_ptr(&mhsp_gov_infos);

	WRITE_ONCE(info->st.ipi_wakeup, 0);
	WRITE_ONCE(info->st.ipi_pending, 0);
}

static void mhsp_cpuidle_enter_prepare(void *ignore, int *state,
				       struct cpuidle_device *dev)
{
	struct mhsp_gov_info *info = this_cpu_ptr(&mhsp_gov_infos);

	if (READ_ONCE(info->st.ipi_pending))
		*state = 0;
}

static void mhsp_cpuidle_exit_post(void *ignore, int state,
				   struct cpuidle_device *dev)
{
	struct mhsp_gov_info *info;
	int cpu;

	if (!dev)
		return;
	cpu = dev->cpu;
	if ((unsigned int)cpu >= nr_cpu_ids)
		return;

	info = per_cpu_ptr(&mhsp_gov_infos, cpu);
	info->st.last_ipi_wakeup = READ_ONCE(info->st.ipi_wakeup) ? 1 : 0;
	WRITE_ONCE(info->st.in_idle, 0);

	if (READ_ONCE(info->st.enable)) {
		struct mhsp_gov_info *this_info = this_cpu_ptr(&mhsp_gov_infos);

		if (hrtimer_active(&this_info->histtimer) &&
		    hrtimer_get_remaining(&this_info->histtimer) > 0)
			this_info->st.htmr_cancel = true;
	}
}

static int mhsp_cpu_qos_notify(struct notifier_block *nb,
			       unsigned long val, void *v)
{
	struct mhsp_gov_info *info = container_of(nb, struct mhsp_gov_info, nb);
	int cpu;

	if (!READ_ONCE(info->st.enable))
		return NOTIFY_OK;

	cpu = info->cpu;
	preempt_disable();
	if (cpu != smp_processor_id() && cpu_online(cpu) && cpu_active(cpu))
		wake_up_if_idle(cpu);
	preempt_enable();

	return NOTIFY_OK;
}

static int mhsp_online_cpu(unsigned int cpu)
{
	struct device *dev = get_cpu_device(cpu);
	struct mhsp_gov_info *info;

	if (!dev || cpu >= nr_cpu_ids)
		return 0;

	info = per_cpu_ptr(&mhsp_gov_infos, cpu);
	info->cpu = (int)cpu;
	info->nb.notifier_call = mhsp_cpu_qos_notify;
	dev_pm_qos_add_notifier(dev, &info->nb, DEV_PM_QOS_RESUME_LATENCY);
	return 0;
}

static int mhsp_offline_cpu(unsigned int cpu)
{
	struct device *dev = get_cpu_device(cpu);
	struct mhsp_gov_info *info;

	if (!dev || cpu >= nr_cpu_ids)
		return 0;

	info = per_cpu_ptr(&mhsp_gov_infos, cpu);
	dev_pm_qos_remove_notifier(dev, &info->nb, DEV_PM_QOS_RESUME_LATENCY);
	return 0;
}

static int mhsp_register_traces(void)
{
	int ret;

	ret = register_trace_ipi_raise(mhsp_ipi_raise, NULL);
	if (ret) {
		pr_info("[mtk-gov] register_trace_ipi_raise fail\n");
		return ret;
	}

	ret = register_trace_ipi_entry(mhsp_ipi_entry, NULL);
	if (ret) {
		pr_info("[mtk-gov] register_trace_ipi_entry fail\n");
		goto err_ipi_entry;
	}

	ret = register_trace_prio_android_vh_cpu_idle_enter(
			mhsp_cpuidle_enter_prepare, NULL, INT_MIN);
	if (ret) {
		pr_info("[mtk-gov] register_trace_prio_android_vh_cpu_idle_enter fail\n");
		goto err_idle_enter;
	}

	ret = register_trace_prio_android_vh_cpu_idle_exit(
			mhsp_cpuidle_exit_post, NULL, INT_MIN);
	if (ret) {
		pr_info("[mtk-gov] register_trace_prio_android_vh_cpu_idle_exit fail\n");
		goto err_idle_exit;
	}

	mhsp_traces_registered = true;
	return 0;

err_idle_exit:
	unregister_trace_android_vh_cpu_idle_enter(mhsp_cpuidle_enter_prepare, NULL);
err_idle_enter:
	unregister_trace_ipi_entry(mhsp_ipi_entry, NULL);
err_ipi_entry:
	unregister_trace_ipi_raise(mhsp_ipi_raise, NULL);
	return ret;
}

static void mhsp_unregister_traces(void)
{
	if (!mhsp_traces_registered)
		return;

	if (unregister_trace_ipi_raise(mhsp_ipi_raise, NULL))
		pr_info("[mtk-gov] unregister_trace_ipi_raise fail\n");
	if (unregister_trace_ipi_entry(mhsp_ipi_entry, NULL))
		pr_info("[mtk-gov] unregister_trace_ipi_entry fail\n");
	if (unregister_trace_android_vh_cpu_idle_enter(mhsp_cpuidle_enter_prepare, NULL))
		pr_info("[mtk-gov] unregister_trace_android_vh_cpu_idle_enter fail\n");
	if (unregister_trace_android_vh_cpu_idle_exit(mhsp_cpuidle_exit_post, NULL))
		pr_info("[mtk-gov] unregister_trace_android_vh_cpu_idle_exit fail\n");

	mhsp_traces_registered = false;
}

static int mhsp_enable_device(struct cpuidle_driver *drv,
			      struct cpuidle_device *dev)
{
	struct mhsp_gov_info *info;
	struct device_node *lpm_np;
	unsigned int hs = 0;
	int ret;

	if (!drv || !dev || dev->cpu >= nr_cpu_ids)
		return -EINVAL;

	info = per_cpu_ptr(&mhsp_gov_infos, dev->cpu);
	memset(&info->st, 0, sizeof(info->st));
	info->cpu = (int)dev->cpu;
	hrtimer_setup(&info->histtimer, mhsp_histtimer_fn,
		      CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED);

	if (!mhsp_traces_registered) {
		ret = mhsp_register_traces();
		if (ret)
			return ret;
	}

	/* Default deepest_state to last valid non-s2idle state if DT lacks info */
	if (drv->state_count > 1)
		info->st.deepest_state = drv->state_count - 1;

	lpm_np = of_find_compatible_node(NULL, NULL, "mediatek,mtk-lpm");
	if (!lpm_np) {
		pr_info("[mtk-gov] dts find %s fail\n", "mediatek,mtk-lpm");
		WRITE_ONCE(info->st.enable, 1);
		return 0;
	}

	{
		struct of_phandle_args args;
		int idx = 0;
		int cluster = topology_cluster_id(dev->cpu);

		while (!of_parse_phandle_with_args(lpm_np, "cpu-gov-info",
						   NULL, idx, &args)) {
			struct device_node *gov_np = args.np;

			if (!gov_np)
				break;

			if (cluster == idx) {
				const char *last_state = NULL;
				struct property *prop;
				const char *hname;
				int i;

				if (!of_property_read_string(gov_np,
							     "last-idle-state",
							     &last_state) &&
				    last_state) {
					for (i = drv->state_count - 1; i > 0; i--) {
						if (!strcmp(last_state,
							    drv->states[i].name)) {
							info->st.deepest_state = i;
							break;
						}
					}
				}

				prop = of_find_property(gov_np, "hidden-state", NULL);
				if (prop) {
					for (hname = of_prop_next_string(prop, NULL);
					     hname;
					     hname = of_prop_next_string(prop, hname)) {
						for (i = 0; i < drv->state_count; i++) {
							if (!strcmp(hname,
								    drv->states[i].name)) {
								hs = (unsigned int)i;
								break;
							}
						}
					}
				}
			}

			of_node_put(gov_np);
			idx++;
		}
	}
	of_node_put(lpm_np);

	if (hs < (unsigned int)drv->state_count) {
		info->st.hstate_resi_ns = drv->states[hs].target_residency_ns;
		info->st.hstate_resi_us = drv->states[hs].target_residency;
	}

	pr_info("[mtk-gov] cpu:%d, deepest = %u, hs = %u, hstate_resi = %u\n",
		info->cpu, info->st.deepest_state, hs, info->st.hstate_resi_us);

	WRITE_ONCE(info->st.enable, 1);
	return 0;
}

static void mhsp_disable_device(struct cpuidle_driver *drv,
				struct cpuidle_device *dev)
{
	struct mhsp_gov_info *info;
	int cpu;
	bool any_enabled = false;

	if (!dev || dev->cpu >= nr_cpu_ids)
		return;

	info = per_cpu_ptr(&mhsp_gov_infos, dev->cpu);
	WRITE_ONCE(info->st.enable, 0);
	hrtimer_cancel(&info->histtimer);

	for_each_possible_cpu(cpu) {
		if (READ_ONCE(per_cpu_ptr(&mhsp_gov_infos, cpu)->st.enable)) {
			any_enabled = true;
			break;
		}
	}

	if (!any_enabled)
		mhsp_unregister_traces();
}

static int mhsp_select(struct cpuidle_driver *drv, struct cpuidle_device *dev,
		       bool *stop_tick)
{
	struct mhsp_gov_info *info = this_cpu_ptr(&mhsp_gov_infos);
	struct mhsp_cpu_state *st = &info->st;
	s64 latency_req = cpuidle_governor_latency_req(dev->cpu);
	ktime_t delta_tick = 0;
	s64 next_timer_ns;
	u64 last_res_ns;
	u64 predict_ns = 0;
	u32 actual_us;
	int idx = 0;
	int disabled_cnt = 0;
	int i;

	*stop_tick = true;
	WRITE_ONCE(st->in_idle, 1);
	last_res_ns = dev->last_residency_ns;

	/* 1. History update (merge previous sample if woken by histtimer) */
	if (st->htmr_merge) {
		int p5 = st->hist_5_idx ? (st->hist_5_idx - 1) : (MHSP_HIST_5_SIZE - 1);
		int p32 = st->hist_32_idx ? (st->hist_32_idx - 1) : (MHSP_HIST_32_SIZE - 1);
		u32 prev_us;
		int bucket;

		st->hist_5_idx = p5;
		st->hist_32_idx = p32;
		if (st->hist_32[p32] < st->hstate_resi_us) {
			if (st->hist_5_short_cnt > 0)
				st->hist_5_short_cnt--;
			if (st->hist_32_short_cnt > 0)
				st->hist_32_short_cnt--;
		}

		st->htmr_merge = false;
		prev_us = st->hist_5[p5];

		if (st->htmr_cnt >= MHSP_HTMR_HIST_SIZE) {
			int old_b = st->htmr_hist[st->htmr_idx];

			if ((unsigned int)old_b < 2)
				st->htmr_stat[old_b]--;
		}

		if (st->predict_info & MHSP_PRED_HTMR_CLAMP)
			bucket = st->htmr_wkup ? 1 : 0;
		else
			bucket = (dev->last_residency_ns >= st->hstate_resi_ns) ? 1 : 0;

		st->htmr_stat[bucket]++;
		st->htmr_hist[st->htmr_idx] = bucket;
		st->htmr_idx = (st->htmr_idx == MHSP_HTMR_HIST_SIZE - 1) ? 0 : (st->htmr_idx + 1);
		if (st->htmr_cnt < MHSP_HTMR_HIST_SIZE)
			st->htmr_cnt++;

		last_res_ns += (u64)prev_us * 1000ULL;
	} else if (st->hist_5_cnt <= MHSP_HIST_5_SIZE - 1) {
		st->hist_5_cnt++;
	}

	/* Evict old 32-sample deep-request tracking before overwriting slot */
	if (st->hist_32_deep[st->hist_32_idx]) {
		if (st->deep_req_cnt)
			st->deep_req_cnt--;
		if (st->hist_32[st->hist_32_idx] >= st->hstate_resi_us &&
		    st->deep_hit_cnt)
			st->deep_hit_cnt--;
	}

	actual_us = (u32)div_u64(last_res_ns, 1000U);
	st->hist_5[st->hist_5_idx] = actual_us;
	st->hist_32[st->hist_32_idx] = actual_us;
	st->hist_32_deep[st->hist_32_idx] = (st->last_idx > 0) ? 1 : 0;

	if (actual_us < st->hstate_resi_us && st->last_ipi_wakeup != 1) {
		if (st->hist_5_short_cnt <= 4)
			st->hist_5_short_cnt++;
	} else {
		st->hist_5_short_cnt = 0;
	}
	st->hist_5_idx = (st->hist_5_idx >= MHSP_HIST_5_SIZE - 1) ? 0 : (st->hist_5_idx + 1);

	if (st->last_idx >= 1) {
		if (st->deep_req_cnt <= MHSP_HIST_32_SIZE - 1)
			st->deep_req_cnt++;
		if (actual_us >= st->hstate_resi_us &&
		    st->deep_hit_cnt <= MHSP_HIST_32_SIZE - 1)
			st->deep_hit_cnt++;
	}

	if (actual_us < st->hstate_resi_us)
		st->hist_32_short_cnt++;
	else
		st->hist_32_short_cnt = 0;

	st->hist_32_idx = (st->hist_32_idx >= MHSP_HIST_32_SIZE - 1) ? 0 : (st->hist_32_idx + 1);
	if (st->hist_32_cnt <= MHSP_HIST_32_SIZE - 1)
		st->hist_32_cnt++;

	/* 2. Query next scheduled timer */
	st->slp_std = 0;
	st->predict_info = 0;
	st->latency_req = latency_req;
	st->predicted_ns = 0;

	next_timer_ns = tick_nohz_get_sleep_length(&delta_tick);
	if (next_timer_ns < 0)
		next_timer_ns = 0;
	st->next_timer_ns = (u64)next_timer_ns;

	/* 3. Fast path: cannot enter state 1 due to timer or latency */
	if (drv->state_count < 2 ||
	    ((next_timer_ns < drv->states[1].target_residency_ns ||
	      latency_req < drv->states[1].exit_latency_ns) &&
	     !dev->states_usage[0].disable)) {
		*stop_tick = !(drv->states[0].flags & CPUIDLE_FLAG_POLLING);
		st->last_idx = 0;
		if (drv->state_count <= 1)
			st->predict_info |= MHSP_PRED_NO_DEEP_STATE;
		else if (latency_req < drv->states[1].exit_latency_ns)
			st->predict_info |= MHSP_PRED_LATENCY_WFI;
		else
			st->predict_info |= MHSP_PRED_SHORT_TIMER_WFI;
		return 0;
	}

	/* 4. Multi-history sleep-duration predictor */
	if (st->htmr_wkup) {
		st->htmr_wkup = 0;
		st->htmr_merge = true;
		if (st->htmr_cnt >= MHSP_HTMR_HIST_SIZE &&
		    st->htmr_stat[0] > st->htmr_stat[1]) {
			st->predict_info |= MHSP_PRED_HTMR_CLAMP;
			predict_ns = (st->hstate_resi_ns > MHSP_HTMR_MARGIN_NS) ?
				     (st->hstate_resi_ns - MHSP_HTMR_MARGIN_NS) : 0;
		} else {
			st->predict_info |= MHSP_PRED_HTMR_RELEASE;
			predict_ns = 0;
		}
	} else {
		bool short_hit = false;
		u64 predict_us = 0;

		/* 4a. 5-sample variance predictor (trim max outlier once if needed) */
		if (st->hist_5_cnt >= MHSP_HIST_5_SIZE &&
		    st->hist_5_short_cnt <= 4) {
			u32 thresh = U32_MAX;
			int tries;

			for (tries = 0; tries < MHSP_HIST_5_SIZE; tries++) {
				u64 sum = 0, var_sum = 0, avg, std;
				u32 cnt = 0, max_v = 0, next_thresh;

				for (i = 0; i < MHSP_HIST_5_SIZE; i++) {
					u32 v = st->hist_5[i];

					if (v <= thresh) {
						sum += v;
						cnt++;
						if (v > max_v)
							max_v = v;
					}
				}
				if (!cnt || (tries > 0 && !max_v))
					break;

				avg = div_u64(sum, cnt);
				for (i = 0; i < MHSP_HIST_5_SIZE; i++) {
					u32 v = st->hist_5[i];

					if (v <= thresh) {
						s64 diff = (s64)v - (s64)avg;

						var_sum += (u64)(diff * diff);
					}
				}
				std = int_sqrt(div_u64(var_sum, cnt));
				st->slp_std = std;

				/* Match stock: accept/fallback if tight variance OR mean dominates std. */
				if (std <= MHSP_STD_THRESH_US || avg > 6ULL * std) {
					if (sum >= cnt) {
						predict_us = avg;
						st->predict_info |= MHSP_PRED_SHORT_HIT;
						short_hit = true;
					}
					break;
				}

				if (cnt < MHSP_HIST_5_SIZE || !max_v)
					break;
				next_thresh = max_v - 1;
				if (next_thresh >= thresh)
					break;
				thresh = next_thresh;
			}
		}

		/* 4b. 32-sample long-term shallow-pattern predictor */
		if (!short_hit) {
			if (st->hist_5_cnt >= MHSP_HIST_5_SIZE &&
			    st->hist_5_short_cnt <= 4)
				st->predict_info |= MHSP_PRED_SHORT_FALLBACK;
			else
				st->predict_info |= MHSP_PRED_LONG_CHECK;

			if (st->hist_32_cnt >= MHSP_HIST_32_SIZE) {
				u32 streak = 0, run2 = 0, run3 = 0;
				int pos = st->hist_32_idx;
				u32 clamp_us = st->hstate_resi_us ?
					       (st->hstate_resi_us - 1) : 0;

				for (i = 0; i < MHSP_HIST_32_SIZE; i++) {
					int sidx = (pos >= MHSP_HIST_32_SIZE) ?
						   (pos - MHSP_HIST_32_SIZE) : pos;

					pos++;
					if (st->hist_32[sidx] < st->hstate_resi_us)
						streak++;
					else
						streak = 0;

					if (streak > 1)
						run2++;
					if (streak > 2)
						run3++;
				}

				if (st->hist_32_short_cnt >= 2) {
					if (run3 * 100U > MHSP_SHORT_RATIO_THRESH) {
						st->predict_info |= MHSP_PRED_LONG_2_CLAMP;
						predict_us = clamp_us;
					} else {
						st->predict_info |= MHSP_PRED_LONG_2_PASS;
					}
				} else if (st->hist_32_short_cnt == 1) {
					if (run2 * 100U > MHSP_SHORT_RATIO_THRESH) {
						st->predict_info |= MHSP_PRED_LONG_1_CLAMP;
						predict_us = clamp_us;
					} else {
						st->predict_info |= MHSP_PRED_LONG_1_PASS;
					}
				} else {
					u32 pct = st->deep_req_cnt ?
						  (st->deep_hit_cnt * 100U / st->deep_req_cnt) : 0;

					if (pct < MHSP_DEEP_HIT_PCT_MIN) {
						st->predict_info |= MHSP_PRED_LONG_0_CLAMP;
						predict_us = clamp_us;
					} else {
						st->predict_info |= MHSP_PRED_LONG_0_PASS;
					}
				}
			}
		}

		predict_ns = predict_us * 1000ULL;
	}

	st->predicted_ns = predict_ns;

	/* 5. Pick deepest allowed idle state */
	{
		u64 eff_ns = (predict_ns && predict_ns < (u64)next_timer_ns) ?
			     predict_ns : (u64)next_timer_ns;

		for (i = 0; i < drv->state_count && i < CPUIDLE_STATE_MAX; i++) {
			if (dev->states_usage[i].disable) {
				disabled_cnt++;
				continue;
			}
			if ((u64)drv->states[i].target_residency_ns > eff_ns)
				break;
			if (drv->states[i].exit_latency_ns > latency_req)
				break;
			idx = i;
		}
	}

	if (!idx && disabled_cnt == (int)st->deepest_state)
		st->predict_info |= MHSP_PRED_ALL_DISABLED;

	st->last_idx = idx;
	if (idx >= 0 && idx < drv->state_count)
		*stop_tick = !(drv->states[idx].flags & CPUIDLE_FLAG_POLLING);

	/* 6. Arm shallow-promotion hrtimer if prediction capped us below deepest */
	if (predict_ns && (unsigned int)idx < st->deepest_state &&
	    idx + 1 < drv->state_count &&
	    !dev->states_usage[idx + 1].disable &&
	    drv->states[idx + 1].exit_latency_ns <= latency_req) {
		u64 next_resi = (u64)drv->states[idx + 1].target_residency_ns;
		u64 next_lim = (next_resi > MHSP_HTMR_MARGIN_NS) ?
			       (next_resi - MHSP_HTMR_MARGIN_NS) : 0;
		u64 hstate_lim = (st->hstate_resi_ns > MHSP_HTMR_MARGIN_NS) ?
				 (st->hstate_resi_ns - MHSP_HTMR_MARGIN_NS) : 0;
		u64 wait_ns;

		if (predict_ns < st->hstate_resi_ns) {
			wait_ns = hstate_lim;
		} else {
			u64 cand = predict_ns + MHSP_HTMR_EXTRA_NS;

			wait_ns = min(cand, next_lim);
		}

		if ((u64)next_timer_ns > wait_ns &&
		    ((u64)next_timer_ns - wait_ns) > next_lim) {
			hrtimer_start_range_ns(&info->histtimer,
					       ns_to_ktime(wait_ns), 0,
					       HRTIMER_MODE_REL_PINNED);
			st->predict_info |= MHSP_PRED_HTMR_ARMED;
		}
	}

	return idx;
}

static void mhsp_reflect(struct cpuidle_device *dev, int index)
{
	struct mhsp_gov_info *info = this_cpu_ptr(&mhsp_gov_infos);

	if (info->st.htmr_cancel) {
		hrtimer_try_to_cancel(&info->histtimer);
		info->st.htmr_cancel = false;
	}
	dev->last_state_idx = index;
}

static struct cpuidle_governor lpm_gov_mhsp = {
	.name = "lpm_gov_mhsp",
	.rating = 15,
	.enable = mhsp_enable_device,
	.disable = mhsp_disable_device,
	.select = mhsp_select,
	.reflect = mhsp_reflect,
};

static int __init lpm_gov_mhsp_init(void)
{
	struct device_node *np;
	u32 enabled = 0;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mtk-lpm");
	if (np) {
		if (!of_property_read_u32(np, "lpm-gov-enable", &enabled) &&
		    enabled)
			lpm_gov_mhsp.rating = 30;
		of_node_put(np);
	}

	cpuhp_setup_state(CPUHP_AP_ONLINE_DYN, "mtk-cpu-lpm",
			  mhsp_online_cpu, mhsp_offline_cpu);

	return cpuidle_register_governor(&lpm_gov_mhsp);
}
late_initcall(lpm_gov_mhsp_init);

MODULE_DESCRIPTION("MediaTek LPM MHSP cpuidle governor");
MODULE_LICENSE("GPL");
