// SPDX-License-Identifier: GPL-2.0-only
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: MT6989 CPU LPM / deep idle driver ported to 6.18 by woaphone.
 */
/*
 * MT6989 CPU low-power firmware initialization.
 *
 * Based on MediaTek lpm_irqremain.c, lpm_resource_ctrl.c, lpm_rc.c,
 * lpm_plat_apmcu.c and lpm_plat_suspend.c (Copyright (c) 2019 MediaTek Inc.).
 * Keep runtime PSCI idle in the PSCI driver; do not replace its accounting.
 */

#define pr_fmt(fmt) "MT6989 CPU LPM: " fmt

#include <linux/capability.h>
#include <linux/cpu.h>
#include <linux/cpuhplock.h>
#include <linux/cpuidle.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/list.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/pm_qos.h>
#include <linux/proc_fs.h>
#include <linux/rothko_pstore.h>
#include <linux/sched/idle.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#include "cpuidle-psci.h"
#include "mt6989/lpm_module.h"
#include <linux/rothko_hwid.h>

#define MT6989_CPU_OFF_BLOCK_US	2
#define MT6989_SYSRAM_INFO_OFFSET	0x8
#define MT6989_SYSRAM_SIZE		0x500
#define MT6989_COMMON_SODI_DELAY_S	120
#define MT6989_COMMON_SODI_SETTLE_US	1500
#define MT6989_IDLE_RECENT_CPU		0x1b0
#define MT6989_IDLE_RECENT_CLUSTER	0x1d0
#define MT6989_IDLE_RECENT_MCUSYS	0x1d4
#define MT6989_IDLE_TIMESTAMP_LO	0x1d8
#define MT6989_IDLE_TIMESTAMP_HI	0x1dc
#define MT6989_IDLE_TOTAL_CLUSTER	0x1e8
#define MT6989_IDLE_TOTAL_MCUSYS	0x1ec
#define MT6989_IDLE_CPU_ONLINE		0x1f8
#define MT6989_SPM_DRAM_CONSTRAINT	2
#define MT6989_SPM_VALID_FW		BIT(1)
#define MT6989_SPM_TICKS_PER_SEC	32768

struct mt6989_lpm_irq {
	struct list_head list;
	unsigned int hwirq;
	u32 wakeup_src_cat;
	u32 wakeup_src;
};

static void __iomem *mt6989_mcusys_base;
static void __iomem *mt6989_sysram_base;
static struct pm_qos_request mt6989_idle_qos;
static struct hrtimer mt6989_common_sodi_timer;
static DEFINE_RAW_SPINLOCK(mt6989_s2idle_lock);
static cpumask_t mt6989_s2idle_cpumask;
static bool mt6989_spm_suspend_ready;
static bool mt6989_s2idle_hp_disabled;
static bool mt6989_common_sodi_enabled;
static bool mt6989_common_sodi_saved;
static bool mt6989_common_sodi_suspended;
static bool mt6989_common_sodi_timer_paused;
static bool mt6989_lpm_present __ro_after_init;
/* 0=WFI, 1=state4(system-vcore 0x020100ff), 2=state5(SPM s2idle 0x020180ff) */
static unsigned int s2idle_psci_mode = 2;
module_param(s2idle_psci_mode, uint, 0644);
static bool mt6989_lpm_ready __ro_after_init;
static int mt6989_init_error = -ENODEV;
static s32 mt6989_runtime_latency = PM_QOS_DEFAULT_VALUE;

unsigned int mt6989_lpm_s2idle_psci_mode(void)
{
	return READ_ONCE(s2idle_psci_mode);
}

bool mt6989_lpm_spm_suspend_ready(void)
{
	return READ_ONCE(mt6989_spm_suspend_ready);
}

static long mt6989_lpm_spm_dram_state(void)
{
	return lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_RC_SWITCH, MT_LPM_SMC_ACT_GET,
			      MT6989_SPM_DRAM_CONSTRAINT, -1);
}

/*
 * MT6989 BL31 RC_SWITCH GET checks ((rc->valid & 0x3) == 0x3) -- both
 * VALID_SW (BIT(0)) and VALID_FW (BIT(1)) -- and returns boolean 1 when ready.
 * Legacy firmware returned the raw bitmask with BIT(1) set. Accept both.
 */
static bool mt6989_lpm_rc_ready(long state)
{
	return state > 0 && ((state == 1) || (state & MT6989_SPM_VALID_FW));
}

bool mt6989_lpm_s2idle_allowed(void)
{
	if (!mt6989_lpm_ready)
		return false;

	return mt6989_lpm_rc_ready(mt6989_lpm_spm_dram_state());
}
EXPORT_SYMBOL_GPL(mt6989_lpm_s2idle_allowed);

void mt6989_lpm_suspend_source(unsigned int cpu, bool enter)
{
	if (!mt6989_lpm_ready)
		return;

	lpm_smc_cpu_pm_lp(SUSPEND_SRC,
			  enter ? MT_LPM_SMC_ACT_SET : MT_LPM_SMC_ACT_CLR,
			  cpu, 0);
}

void mt6989_lpm_s2idle_enter(unsigned int cpu)
{
	unsigned long flags;
	bool last_cpu;

	if (!mt6989_lpm_ready)
		return;

	/* Match stock mtk-lpm.ko: set SUSPEND_SRC before updating s2idle_cpumask. */
	lpm_smc_cpu_pm_lp(SUSPEND_SRC, MT_LPM_SMC_ACT_SET, cpu, 0);

	raw_spin_lock_irqsave(&mt6989_s2idle_lock, flags);
	cpumask_set_cpu(cpu, &mt6989_s2idle_cpumask);
	last_cpu = (cpumask_weight(&mt6989_s2idle_cpumask) == num_online_cpus());
	raw_spin_unlock_irqrestore(&mt6989_s2idle_lock, flags);

	if (last_cpu)
		rothko_pstore_suspend_stage(rothko_s2idle_attempt(),
					    "s2idle last cpu enter psci", (int)cpu);
}

void mt6989_lpm_s2idle_exit(unsigned int cpu, int ret)
{
	unsigned long flags;
	bool all_entered;
	unsigned int other;

	if (!mt6989_lpm_ready)
		return;

	raw_spin_lock_irqsave(&mt6989_s2idle_lock, flags);
	all_entered = (cpumask_weight(&mt6989_s2idle_cpumask) == num_online_cpus());
	cpumask_clear_cpu(cpu, &mt6989_s2idle_cpumask);
	raw_spin_unlock_irqrestore(&mt6989_s2idle_lock, flags);

	if (all_entered) {
		rothko_pstore_suspend_stage(rothko_s2idle_attempt(),
					    "s2idle first cpu exit psci", ret);
		if (ret < 0)
			pr_info_ratelimited("s2idle exit CPU%u PSCI failed ret=%d\n",
					    cpu, ret);
		/*
		 * Match stock lpm_suspend_s2idle_reflect(): wake sibling CPUs and
		 * complete system wakeup even if one CPU's PSCI suspend failed,
		 * otherwise waiting CPUs can stay parked in WFI.
		 * DT idle states carry CPUIDLE_FLAG_RCU_IDLE and arm64 cpu_suspend()
		 * already brackets itself with ct_cpuidle_enter/exit(), so RCU is
		 * already watching here.
		 */
		for_each_online_cpu(other) {
			if (other != cpu)
				wake_up_if_idle(other);
		}
		pm_system_wakeup();
	}

	lpm_smc_cpu_pm_lp(SUSPEND_SRC, MT_LPM_SMC_ACT_CLR, cpu, 0);
}

static int __init mt6989_lpm_smc_result(const char *operation,
				       unsigned long result)
{
	long ret = (long)result;

	if (ret < 0) {
		pr_err("%s failed: firmware status %ld\n", operation, ret);
		return ret;
	}

	return 0;
}

static void __init mt6989_lpm_irq_result(long ret, long *error)
{
	if (ret < 0 && !*error)
		*error = ret;
}

static int __init mt6989_lpm_map(const char *compatible, size_t min_size,
				void __iomem **base)
{
	struct device_node *np;
	struct resource resource;
	int ret;

	np = of_find_compatible_node(NULL, NULL, compatible);
	if (!np)
		return -ENODEV;

	ret = of_address_to_resource(np, 0, &resource);
	if (!ret && resource_size(&resource) < min_size)
		ret = -EINVAL;
	if (!ret) {
		*base = of_iomap(np, 0);
		if (!*base)
			ret = -ENOMEM;
	}
	of_node_put(np);
	return ret;
}

static int __init mt6989_lpm_early_init(void)
{
	struct device_node *np;
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6989"))
		return 0;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mtk-lpm");
	if (!np || !of_device_is_available(np)) {
		of_node_put(np);
		return -ENODEV;
	}
	of_node_put(np);
	mt6989_lpm_present = true;

	/* Firmware must not power off CPUs while its shared state is incomplete. */
	cpu_latency_qos_add_request(&mt6989_idle_qos, MT6989_CPU_OFF_BLOCK_US);

	ret = mt6989_lpm_map("mediatek,mcusys-ctrl", sizeof(u32),
			     &mt6989_mcusys_base);
	if (!ret)
		ret = mt6989_lpm_map("mediatek,cpupm-sysram", MT6989_SYSRAM_SIZE,
				     &mt6989_sysram_base);
	if (!ret) {
		/* Preserve the firmware-owned first two words, as the native driver does. */
		memset_io(mt6989_sysram_base + MT6989_SYSRAM_INFO_OFFSET, 0,
			  MT6989_SYSRAM_SIZE - MT6989_SYSRAM_INFO_OFFSET);
		mb();
	}

	mt6989_init_error = ret;
	if (ret)
		pr_err("shared state initialization failed: %d\n", ret);
	return ret;
}
subsys_initcall(mt6989_lpm_early_init);

static int __init mt6989_lpm_parse_irqs(struct device_node *parent,
				       struct list_head *irqs, unsigned int *count)
{
	struct device_node *np, *target;
	struct mt6989_lpm_irq *entry;
	struct irq_data *data;
	u32 values[4];
	unsigned int index = 0, i, j, type;
	int ret, cells, irq;

	while ((np = of_parse_phandle(parent, "irq-remain", index++))) {
		target = of_parse_phandle(np, "target", 0);
		cells = of_property_count_u32_elems(np, "value");
		if (!target || cells <= 0 || cells % ARRAY_SIZE(values)) {
			ret = -EINVAL;
			goto put_nodes;
		}

		for (i = 0; i < cells; i += ARRAY_SIZE(values)) {
			for (j = 0; j < ARRAY_SIZE(values); j++) {
				ret = of_property_read_u32_index(np, "value", i + j, &values[j]);
				if (ret)
					goto put_nodes;
			}

			irq = of_irq_get(target, values[1]);
			if (irq <= 0) {
				ret = irq ? irq : -EINVAL;
				goto put_nodes;
			}
			type = irq_get_trigger_type(irq);
			if (values[0]) {
				ret = irq_set_irq_type(irq, type);
				if (ret)
					goto put_nodes;
			}
			data = irq_get_irq_data(irq);
			if (!data) {
				ret = -EINVAL;
				goto put_nodes;
			}

			entry = kzalloc(sizeof(*entry), GFP_KERNEL);
			if (!entry) {
				ret = -ENOMEM;
				goto put_nodes;
			}
			entry->hwirq = irqd_to_hwirq(data);
			entry->wakeup_src_cat = values[2];
			entry->wakeup_src = values[3];
			/* Retain the native driver's submission order. */
			list_add(&entry->list, irqs);
			(*count)++;
		}

		of_node_put(target);
		of_node_put(np);
	}

	return *count ? 0 : -ENODEV;

put_nodes:
	of_node_put(target);
	of_node_put(np);
	return ret;
}

static int __init mt6989_lpm_submit_irqs(struct list_head *irqs,
					unsigned int count)
{
	struct mt6989_lpm_irq *entry;
	long legacy_error = 0, lp_error = 0;

	/* Both interfaces are present in the native MT6989 initialization chain. */
	mt6989_lpm_irq_result(lpm_smc_cpu_pm(IRQ_REMAIN_LIST_ALLOC, count, 0, 0),
			      &legacy_error);
	mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_ALLOC,
			      MT_LPM_SMC_ACT_SET, count, 0), &lp_error);

	list_for_each_entry(entry, irqs, list) {
		mt6989_lpm_irq_result(lpm_smc_cpu_pm(IRQ_REMAIN_IRQ_ADD,
				      entry->hwirq, entry->wakeup_src_cat,
				      entry->wakeup_src), &legacy_error);
		mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_IRQ,
				      MT_LPM_SMC_ACT_SET, entry->hwirq, 0), &lp_error);
		mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_WAKEUP_CAT,
				      MT_LPM_SMC_ACT_SET, entry->wakeup_src_cat, 0),
				      &lp_error);
		mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_WAKEUP_SRC,
				      MT_LPM_SMC_ACT_SET, entry->wakeup_src, 0), &lp_error);
		mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_CTRL,
				      MT_LPM_SMC_ACT_PUSH, 0, 0), &lp_error);
	}

	mt6989_lpm_irq_result(lpm_smc_cpu_pm(IRQ_REMAIN_IRQ_SUBMIT, 0, 0, 0),
			      &legacy_error);
	mt6989_lpm_irq_result(lpm_smc_cpu_pm_lp(IRQS_REMAIN_CTRL,
			      MT_LPM_SMC_ACT_SUBMIT, 0, 0), &lp_error);
	pr_info("IRQ remain count=%u, legacy status=%ld, LP status=%ld\n",
		count, legacy_error, lp_error);

	/* A firmware may implement only one of the two native interfaces. */
	return legacy_error && lp_error ? legacy_error : 0;
}

static int __init mt6989_lpm_parse_controls(struct device_node *parent,
					   const char *property, bool constraints)
{
	struct device_node *np;
	u32 id, value;
	unsigned int index = 0;
	int ret;

	while ((np = of_parse_phandle(parent, property, index++))) {
		ret = of_property_read_u32(np, "id", &id);
		if (!ret)
			ret = of_property_read_u32(np, "value", &value);
		of_node_put(np);
		if (ret)
			return ret;

		if (constraints)
			ret = mt6989_lpm_smc_result("constraint",
				lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_DOE_RC,
					value ? MT_LPM_SMC_ACT_SET : MT_LPM_SMC_ACT_CLR,
					id, 0));
		else
			ret = mt6989_lpm_smc_result("resource control",
				lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_DOE_RESOURCE_CTRL,
					MT_LPM_SMC_ACT_SET, id, value));
		if (ret)
			return ret;
	}

	return 0;
}

static irqreturn_t mt6989_spm_irq(int irq, void *data)
{
	/* The SPM firmware handles acknowledgement, as in the native driver. */
	return IRQ_HANDLED;
}

static int __init mt6989_lpm_spm_init(void)
{
	struct device_node *np;
	struct irq_data *data;
	int irq, ret;

	np = of_find_compatible_node(NULL, NULL, "mediatek,sleep");
	if (!np)
		return -ENODEV;
	irq = of_irq_get(np, 0);
	of_node_put(np);
	if (irq <= 0)
		return irq ? irq : -EINVAL;
	data = irq_get_irq_data(irq);
	if (!data)
		return -EINVAL;

	ret = request_irq(irq, mt6989_spm_irq, 0, "spm-irq", NULL);
	if (ret)
		return ret;
	ret = enable_irq_wake(irq);
	if (ret)
		goto free_spm_irq;

	ret = mt6989_lpm_smc_result("SPM pending IRQ",
		lpm_smc_spm(MT_SPM_SMC_UID_SET_PENDING_IRQ_INIT,
			   MT_LPM_SMC_ACT_SET, irqd_to_hwirq(data), 0));
	if (ret) {
		disable_irq_wake(irq);
		goto free_spm_irq;
	}
	pr_info("SPM wake IRQ hwirq=%lu\n", irqd_to_hwirq(data));
	return 0;

free_spm_irq:
	free_irq(irq, NULL);
	return ret;
}

static int mt6989_lpm_cpu_block(unsigned int cpu)
{
	cpu_latency_qos_update_request(&mt6989_idle_qos, MT6989_CPU_OFF_BLOCK_US);
	return 0;
}

static int mt6989_lpm_cpu_allow(unsigned int cpu)
{
	if (mt6989_lpm_ready)
		cpu_latency_qos_update_request(&mt6989_idle_qos, mt6989_runtime_latency);
	return 0;
}

static int __init mt6989_lpm_idle_init(void)
{
	struct cpuidle_device *dev;
	struct cpuidle_driver *drv;
	int cpu, index, bp_state, ret;
	s32 latency;

	/* Keep the DT's suspend-only state out of ordinary governor selection. */
	for_each_online_cpu(cpu) {
		dev = per_cpu(cpuidle_devices, cpu);
		if (!dev)
			return -ENODEV;
		drv = cpuidle_get_cpu_driver(dev);
		if (!drv || drv->state_count < 2)
			return -ENODEV;
		index = drv->state_count - 1;
		if (strcmp(drv->states[index].name, "s2idle"))
			continue;
		latency = (drv->states[index].exit_latency +
			   drv->states[index - 1].exit_latency) / 2;
		if (mt6989_runtime_latency == PM_QOS_DEFAULT_VALUE ||
		    latency < mt6989_runtime_latency)
			mt6989_runtime_latency = latency;
	}

	/* Bracket CPU hotplug with the same CPU-off QoS gate as the native driver. */
	bp_state = cpuhp_setup_state_nocalls(CPUHP_BP_PREPARE_DYN,
		"cpuidle/mt6989:prepare", mt6989_lpm_cpu_block, mt6989_lpm_cpu_allow);
	if (bp_state < 0)
		return bp_state;
	ret = cpuhp_setup_state_nocalls(CPUHP_AP_ONLINE_DYN,
		"cpuidle/mt6989:online", mt6989_lpm_cpu_allow, mt6989_lpm_cpu_block);
	if (ret < 0) {
		cpuhp_remove_state_nocalls(bp_state);
		return ret;
	}
	return 0;
}

static int mt6989_lpm_get_common_sodi(void)
{
	return lpm_smc_spm_dbg(MT_SPM_DBG_SMC_COMMON_SODI5_CTRL,
			       MT_LPM_SMC_ACT_GET, 0, 0);
}

static void mt6989_lpm_set_common_sodi(bool enable)
{
	long ret;

	cpuidle_pause_and_lock();
	udelay(MT6989_COMMON_SODI_SETTLE_US);
	ret = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_COMMON_SODI5_CTRL,
			      MT_LPM_SMC_ACT_SET, !!enable, 0);
	udelay(MT6989_COMMON_SODI_SETTLE_US);
	cpuidle_resume_and_unlock();
	if (ret < 0)
		pr_err("Common SODI5 %s failed: firmware status %ld\n",
		       enable ? "enable" : "disable", ret);
}

static void mt6989_lpm_common_sodi_workfn(struct work_struct *work)
{
	mt6989_lpm_set_common_sodi(true);
}

static DECLARE_WORK(mt6989_common_sodi_work, mt6989_lpm_common_sodi_workfn);

static enum hrtimer_restart mt6989_lpm_enable_common_sodi(struct hrtimer *timer)
{
	schedule_work(&mt6989_common_sodi_work);
	return HRTIMER_NORESTART;
}

static int mt6989_lpm_common_sodi_pm(struct notifier_block *nb,
				    unsigned long event, void *unused)
{
	long dram_state;
	int state;

	/*
	 * Match stock 6.1 lpm_dbg_logger.c: pause COMMON_SODI5_CTRL before
	 * suspend and restore it on PM_POST_SUSPEND, while gating hotplug
	 * and s2idle readiness.
	 */
	switch (event) {
	case PM_SUSPEND_PREPARE:
		mt6989_common_sodi_saved = false;
		mt6989_common_sodi_suspended = false;
		mt6989_common_sodi_timer_paused = false;
		if (mt6989_common_sodi_enabled) {
			mt6989_common_sodi_timer_paused =
				hrtimer_cancel(&mt6989_common_sodi_timer) > 0;
			if (cancel_work_sync(&mt6989_common_sodi_work))
				mt6989_common_sodi_timer_paused = true;
			state = mt6989_lpm_get_common_sodi();
			if (state > 0) {
				mt6989_lpm_set_common_sodi(false);
				mt6989_common_sodi_saved = true;
				mt6989_common_sodi_suspended = true;
			}
		}
		cpumask_clear(&mt6989_s2idle_cpumask);
		dram_state = mt6989_lpm_spm_dram_state();
		WRITE_ONCE(mt6989_spm_suspend_ready,
			   mt6989_lpm_ready && mt6989_lpm_rc_ready(dram_state));
		if (!mt6989_lpm_spm_suspend_ready())
			pr_info_ratelimited("SPM constraint not ready (%ld), using WFI for s2idle\n",
					    dram_state);
		else if (pm_suspend_default_s2idle() && !mt6989_s2idle_hp_disabled) {
			cpu_hotplug_disable();
			mt6989_s2idle_hp_disabled = true;
		}
		return NOTIFY_OK;
	case PM_POST_SUSPEND:
		WRITE_ONCE(mt6989_spm_suspend_ready, false);
		cpumask_clear(&mt6989_s2idle_cpumask);
		if (mt6989_s2idle_hp_disabled) {
			mt6989_s2idle_hp_disabled = false;
			cpu_hotplug_enable();
		}
		if (mt6989_common_sodi_suspended) {
			bool saved = mt6989_common_sodi_saved;

			mt6989_common_sodi_suspended = false;
			mt6989_common_sodi_saved = false;
			mt6989_lpm_set_common_sodi(saved);
		}
		if (mt6989_common_sodi_timer_paused) {
			mt6989_common_sodi_timer_paused = false;
			hrtimer_start(&mt6989_common_sodi_timer,
				      ktime_set(MT6989_COMMON_SODI_DELAY_S, 0),
				      HRTIMER_MODE_REL);
		}
		return NOTIFY_OK;
	default:
		return NOTIFY_DONE;
	}
}

static struct notifier_block mt6989_common_sodi_nb = {
	.notifier_call = mt6989_lpm_common_sodi_pm,
};

static void __init mt6989_lpm_init_suspend(struct device_node *np)
{
	u32 enabled;
	int ret;

	mt6989_common_sodi_enabled =
		!of_property_read_u32(np, "common-sodi", &enabled) && enabled;
	if (mt6989_common_sodi_enabled)
		hrtimer_setup(&mt6989_common_sodi_timer, mt6989_lpm_enable_common_sodi,
			      CLOCK_MONOTONIC, HRTIMER_MODE_REL);

	ret = register_pm_notifier(&mt6989_common_sodi_nb);
	if (ret) {
		pr_err("SPM suspend notifier registration failed: %d\n", ret);
		return;
	}

	/* The native LPM driver enables Common SODI5 after a 120 s boot delay. */
	if (mt6989_common_sodi_enabled)
		hrtimer_start(&mt6989_common_sodi_timer,
			      ktime_set(MT6989_COMMON_SODI_DELAY_S, 0), HRTIMER_MODE_REL);
}

/* MediaTek LPM debug v2 ABI for the platform's existing firmware. */
static int mt6989_idle_info_show(struct seq_file *m, void *unused)
{
	unsigned long long timestamp;
	long enabled;
	int cpu;

	enabled = lpm_smc_cpu_pm_lp(CPU_PM_COUNTER_CTRL, MT_LPM_SMC_ACT_GET, 0, 0);
	if (enabled < 0)
		return enabled;

	seq_printf(m, "\n==== CPU idle info: %s ====\n",
		   enabled ? "Enabled" : "Disabled");
	if (!enabled)
		return 0;

	timestamp = readl_relaxed(mt6989_sysram_base + MT6989_IDLE_TIMESTAMP_HI);
	timestamp <<= 32;
	timestamp |= readl_relaxed(mt6989_sysram_base + MT6989_IDLE_TIMESTAMP_LO);
	seq_puts(m, "\n========= Power off count =========\n");
	seq_puts(m, "\n-- Within 5 seconds before dumped --\n");
	seq_printf(m, "Last dump timestamp = %llu.%09llu\n",
		   timestamp / USEC_PER_SEC, timestamp % USEC_PER_SEC);
	seq_printf(m, "%8s", "cpu:");
	for_each_possible_cpu(cpu)
		seq_printf(m, " %u", readl_relaxed(mt6989_sysram_base +
						  MT6989_IDLE_RECENT_CPU + 4 * cpu));
	seq_printf(m, "\n%8s %u\n%8s %u\n%8s 0x%x\n", "cluster:",
		   readl_relaxed(mt6989_sysram_base + MT6989_IDLE_RECENT_CLUSTER),
		   "mcusys:", readl_relaxed(mt6989_sysram_base + MT6989_IDLE_RECENT_MCUSYS),
		   "online:", readl_relaxed(mt6989_sysram_base + MT6989_IDLE_CPU_ONLINE));
	seq_printf(m, "\n---- Total ----\n%8s %u\n%8s %u\n", "cluster:",
		   readl_relaxed(mt6989_sysram_base + MT6989_IDLE_TOTAL_CLUSTER),
		   "mcusys:", readl_relaxed(mt6989_sysram_base + MT6989_IDLE_TOTAL_MCUSYS));
	return 0;
}

static ssize_t mt6989_idle_info_write(struct file *file, const char __user *buf,
				      size_t count, loff_t *pos)
{
	unsigned int enabled;
	long ret;

	ret = kstrtouint_from_user(buf, count, 10, &enabled);
	if (ret)
		return ret;
	ret = lpm_smc_cpu_pm_lp(CPU_PM_COUNTER_CTRL, MT_LPM_SMC_ACT_SET, !!enabled, 0);
	return ret < 0 ? ret : count;
}

static int mt6989_idle_info_open(struct inode *inode, struct file *file)
{
	return single_open(file, mt6989_idle_info_show, NULL);
}

static const struct proc_ops mt6989_idle_info_ops = {
	.proc_open = mt6989_idle_info_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
	.proc_write = mt6989_idle_info_write,
};

static int mt6989_idle_enabled_show(struct seq_file *m, void *unused)
{
	struct cpuidle_device *dev;
	struct cpuidle_driver *drv;
	int cpu, i;

	cpus_read_lock();
	dev = per_cpu(cpuidle_devices, cpumask_first(cpu_online_mask));
	drv = dev ? cpuidle_get_cpu_driver(dev) : NULL;
	if (!drv) {
		cpus_read_unlock();
		return -ENODEV;
	}

	seq_puts(m, "==== CPU idle state: Enabled ====\nstate_index : ");
	for (i = 0; i < drv->state_count; i++)
		seq_printf(m, " %-14d", i);
	seq_puts(m, "\nstate_name  : ");
	for (i = 0; i < drv->state_count; i++)
		seq_printf(m, " %-14s", drv->states[i].name);
	seq_putc(m, '\n');
	for_each_online_cpu(cpu) {
		dev = per_cpu(cpuidle_devices, cpu);
		drv = dev ? cpuidle_get_cpu_driver(dev) : NULL;
		if (!drv)
			continue;
		seq_printf(m, "        cpu%d: ", cpu);
		for (i = 0; i < drv->state_count; i++)
			seq_printf(m, " %-14u", !READ_ONCE(dev->states_usage[i].disable));
		seq_putc(m, '\n');
	}
	cpus_read_unlock();
	seq_puts(m, "\n======== Command Usage ========\n"
		 "echo [cpu_id] [state_index] [val(dec)] > /proc/mtk_lpm/cpuidle/state/enabled\n"
		 "\t cpu_id: 0~7 -> cpu number\n"
		 "\t         10 -> all cluster0 CPU\n"
		 "\t         20 -> all cluster1 CPU\n"
		 "\t         30 -> all cluster2 CPU\n"
		 "\t        100 -> all CPU\n"
		 "\t state_index must be > 0 (index 0 cannot be modified)\n");
	return 0;
}

static ssize_t mt6989_idle_enabled_write(struct file *file, const char __user *buf,
					 size_t count, loff_t *pos)
{
	struct cpuidle_device *dev;
	struct cpuidle_driver *drv;
	unsigned int first, last, target, state, enabled, changed = 0;
	char cmd[48];
	int cpu;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!count || count >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, buf, count))
		return -EFAULT;
	cmd[count] = '\0';
	if (sscanf(cmd, "%u %u %u", &target, &state, &enabled) != 3 ||
	    !state || enabled > 1)
		return -EINVAL;

	switch (target) {
	case 10:
		first = 0;
		last = 3;
		break;
	case 20:
		first = 4;
		last = 6;
		break;
	case 30:
		first = last = 7;
		break;
	case 100:
		first = 0;
		last = 7;
		break;
	default:
		if (target > 7)
			return -EINVAL;
		first = last = target;
	}

	cpus_read_lock();
	cpuidle_pause_and_lock();
	for_each_online_cpu(cpu) {
		if (cpu < first || cpu > last)
			continue;
		dev = per_cpu(cpuidle_devices, cpu);
		drv = dev ? cpuidle_get_cpu_driver(dev) : NULL;
		if (!drv || state >= drv->state_count)
			continue;
		if (enabled)
			dev->states_usage[state].disable &= ~CPUIDLE_STATE_DISABLED_BY_USER;
		else
			dev->states_usage[state].disable |= CPUIDLE_STATE_DISABLED_BY_USER;
		changed++;
	}
	cpuidle_resume_and_unlock();
	cpus_read_unlock();
	return changed ? count : -EINVAL;
}

static int mt6989_idle_enabled_open(struct inode *inode, struct file *file)
{
	return single_open(file, mt6989_idle_enabled_show, NULL);
}

static const struct proc_ops mt6989_idle_enabled_ops = {
	.proc_open = mt6989_idle_enabled_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
	.proc_write = mt6989_idle_enabled_write,
};

static int mt6989_spm_stat_show(struct seq_file *m, void *unused)
{
	static const char * const name[] = { "AP", "26M", "VCORE" };
	static const unsigned int cmd[] = {
		MT_SPM_DBG_SMC_IDLE_PWR_STAT, MT_SPM_DBG_SMC_SUSPEND_PWR_STAT,
	};
	long count, ticks;
	int i, j;

	for (i = 0; i < ARRAY_SIZE(cmd); i++) {
		for (j = 0; j < ARRAY_SIZE(name); j++) {
			count = lpm_smc_spm_dbg(cmd[i], MT_LPM_SMC_ACT_GET, j, 0);
			ticks = lpm_smc_spm_dbg(cmd[i], MT_LPM_SMC_ACT_GET, j, 1);
			if (count < 0 || ticks < 0)
				return count < 0 ? count : ticks;
			seq_printf(m, "%s %s:%ld:%ld.%03ld\n", i ? "Suspend" : "Idle",
				   name[j], count, ticks / MT6989_SPM_TICKS_PER_SEC,
				   (ticks % MT6989_SPM_TICKS_PER_SEC) * 1000 /
				   MT6989_SPM_TICKS_PER_SEC);
		}
	}
	return 0;
}

static int mt6989_spm_fw_show(struct seq_file *m, void *unused)
{
	struct device_node *np;
	const char *version;
	long index, ready;
	int i;

	np = of_find_compatible_node(NULL, NULL, "mediatek,sleep");
	if (!np)
		return -ENODEV;
	for (i = 0; !of_property_read_string_index(np, "spmfw_version", i, &version); i++)
		seq_printf(m, "%d: %s\n", i, version);
	of_node_put(np);

	index = lpm_smc_spm(MT_SPM_SMC_UID_FW_TYPE, MT_LPM_SMC_ACT_GET, 0, 0);
	ready = mt6989_lpm_spm_dram_state();
	if (index < 0 || ready < 0)
		return index < 0 ? index : ready;
	seq_printf(m, "spmfw index: %ld\nspmfw ready: %u\n",
		   index, mt6989_lpm_rc_ready(ready));
	return 0;
}

static int mt6989_spm_sleep_show(struct seq_file *m, void *unused)
{
	long count;

	count = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_SUSPEND_DBG_CTRL,
				MT_LPM_SMC_ACT_GET, 0, 0);
	if (count < 0)
		return count;
	seq_printf(m, "%ld\n", count);
	return 0;
}

static int mt6989_spm_sodi_show(struct seq_file *m, void *unused)
{
	int state = mt6989_lpm_get_common_sodi();

	if (state < 0)
		return state;
	seq_printf(m, "%d\n", state);
	return 0;
}

static int mt6989_spm_rc_diag_show(struct seq_file *m, void *unused)
{
	static const char * const rc_name[4] = { "vcore", "bus26m", "syspll", "unused" };
	int id;

	seq_printf(m, "spm_status=0x%lx fw_type=%ld lpm_ready=%u s2idle_allowed=%u\n",
		   (unsigned long)lpm_smc_spm(MT_SPM_SMC_UID_STATUS, MT_LPM_SMC_ACT_GET, 0, 0),
		   (long)lpm_smc_spm(MT_SPM_SMC_UID_FW_TYPE, MT_LPM_SMC_ACT_GET, 0, 0),
		   mt6989_lpm_ready, mt6989_lpm_s2idle_allowed());
	for (id = 0; id < 4; id++) {
		long sw_m1 = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_RC_SWITCH, MT_LPM_SMC_ACT_GET, id, -1);
		long sw_0 = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_RC_SWITCH, MT_LPM_SMC_ACT_GET, id, 0);
		long cnt = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_RC_CNT, MT_LPM_SMC_ACT_GET, id, 0);
		long blk = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_COND_BLOCK, MT_LPM_SMC_ACT_GET, id, 0);
		seq_printf(m, "rc[%d](%s): switch(-1)=0x%lx switch(0)=0x%lx cnt=%ld block=0x%lx\n",
			   id, rc_name[id], (unsigned long)sw_m1, (unsigned long)sw_0, cnt,
			   (unsigned long)blk);
		if (blk) {
			long pll = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_RC_DUMP_PLL,
						   MT_LPM_SMC_ACT_GET, id, 0);
			int idx;

			if (pll > 0)
				seq_printf(m, "  rc[%d] pll=0x%lx\n", id, (unsigned long)pll);
			for (idx = 0; idx < 32; idx++) {
				long detail = lpm_smc_spm_dbg(MT_SPM_DBG_SMC_UID_BLOCK_DETAIL,
							      MT_LPM_SMC_ACT_GET, id, idx);

				if (detail < 0)
					break;
				if (detail)
					seq_printf(m, "  rc[%d] block_detail[%d]=0x%lx\n",
						   id, idx, (unsigned long)detail);
			}
		}
	}
	return 0;
}

static int __init mt6989_lpm_proc_init(void)
{
	struct proc_dir_entry *root, *idle, *state, *spm, *suspend;

	root = proc_mkdir("mtk_lpm", NULL);
	if (!root)
		return -ENOMEM;
	idle = proc_mkdir("cpuidle", root);
	spm = proc_mkdir("spm", root);
	suspend = proc_mkdir("suspend", root);
	if (!idle || !spm || !suspend)
		goto fail;

	state = proc_mkdir("state", idle);
	if (!state ||
	    !proc_create("info", 0644, idle, &mt6989_idle_info_ops) ||
	    !proc_create("enabled", 0644, state, &mt6989_idle_enabled_ops) ||
	    !proc_create_single("spmfw_version", 0444, spm, mt6989_spm_fw_show) ||
	    !proc_create_single("system_stat", 0444, spm, mt6989_spm_stat_show) ||
	    !proc_create_single("common_sodi", 0444, spm, mt6989_spm_sodi_show) ||
	    !proc_create_single("rc_diag", 0444, spm, mt6989_spm_rc_diag_show) ||
	    !proc_create_single("spm_sleep_count", 0444, suspend, mt6989_spm_sleep_show))
		goto fail;
	return 0;

fail:
	proc_remove(root);
	return -ENOMEM;
}

static bool __init mt6989_lpm_is_recovery_boot(void)
{
	struct {
		u32 size;
		u32 tag;
		u32 bootmode;
		u32 boottype;
	} const *tag;
	struct device_node *chosen;
	int len = 0;
	bool is_rec = false;

	chosen = of_find_node_by_path("/chosen");
	if (!chosen)
		chosen = of_find_node_by_path("/chosen@0");
	if (!chosen)
		return false;

	tag = of_get_property(chosen, "atag,boot", &len);
	if (tag && len >= 12 && tag->bootmode == 2)
		is_rec = true;
	of_node_put(chosen);
	return is_rec;
}

static int __init mt6989_lpm_init(void)
{
	struct device_node *np;
	struct mt6989_lpm_irq *entry, *next;
	unsigned int count = 0;
	LIST_HEAD(irqs);
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko cpuidle: buyaoqipianwo wbanidanglezuihaodepengyou\n");
		}
	}
	if (!mt6989_lpm_present)
		return 0;
	if (mt6989_lpm_is_recovery_boot()) {
		pr_info("recovery boot detected; skipping LPM/SPM init\n");
		return 0;
	}
	if (mt6989_init_error)
		return mt6989_init_error;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mtk-lpm");
	if (!np)
		return -ENODEV;

	cpuidle_pause_and_lock();
	ret = mt6989_lpm_parse_irqs(np, &irqs, &count);
	if (!ret)
		ret = mt6989_lpm_submit_irqs(&irqs, count);
	if (!ret)
		ret = mt6989_lpm_parse_controls(np, "resource-ctrl", false);
	if (!ret)
		ret = mt6989_lpm_parse_controls(np, "constraints", true);
	if (!ret)
		ret = mt6989_lpm_spm_init();
	if (!ret)
		ret = mt6989_lpm_idle_init();
	if (!ret)
		ret = mt6989_lpm_smc_result("power state validation",
			lpm_smc_cpu_pm(VALIDATE_PWR_STATE_CTRL, MT_LPM_SMC_ACT_SET,
				       PSCI_E_SUCCESS, 0));
	if (!ret) {
		mt6989_lpm_ready = true;
		cpu_latency_qos_update_request(&mt6989_idle_qos, mt6989_runtime_latency);
		pr_info("runtime initialization complete, latency limit=%d us\n",
			mt6989_runtime_latency);
	} else {
		pr_err("initialization failed: %d; CPU-off gate remains closed\n", ret);
	}
	cpuidle_resume_and_unlock();
	if (!ret) {
		mt6989_lpm_init_suspend(np);
		if (mt6989_lpm_proc_init())
			pr_warn("cannot expose LPM proc diagnostics\n");
	}
	of_node_put(np);

	list_for_each_entry_safe(entry, next, &irqs, list) {
		list_del(&entry->list);
		kfree(entry);
	}
	return ret;
}
late_initcall_sync(mt6989_lpm_init);
