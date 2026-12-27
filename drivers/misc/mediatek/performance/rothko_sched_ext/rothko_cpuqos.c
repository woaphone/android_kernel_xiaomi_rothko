// SPDX-License-Identifier: GPL-2.0
/*
 * rothko_cpuqos.c - MediaTek cpuqos_v3 (CPU cache/LLC QoS) for Linux 6.18.
 *
 * Provenance:
 *   - stock rothko 6.1 cpuqos_v3.ko and reference source
 *     kernel_device_modules-6.1/drivers/misc/mediatek/cache-auditor/cpuqos_v3/
 *     cpuqos_v3_proto.c + cpuqos_sys_common.c
 *   - merged DT node: cpuqos-v3@c0dc350 { compatible = "mediatek,cpuqos-v3";
 *     reg = <0 0xc0dc350 0 0x400>; enable = <1>; ram-base = <2>; }
 *   - stock ABI nodes:
 *       /sys/devices/system/cpu/cpuqos/{cpuqos_trace_enable,
 *           cpuqos_boot_complete, l3m_status_info, resource_percentage}
 *       /proc/cpuqosmgr/cpuqos_ioctl (CPUQOS_V3_SET_CPUQOS_MODE 0xc014670e,
 *           CPUQOS_V3_SET_CT_TASK 0xc014670f, CPUQOS_V3_SET_CT_GROUP 0xc0146710)
 *   - exported symbols: mtk_cpuqos_set, mtk_cpuqos_css_map (variables),
 *     set_cpuqos_mode, set_task_pd, set_group_pd, set_ct_task, set_ct_group.
 *
 * Per-task QoS state (pd/rank) is stored in task_struct::android_vendor_data1
 * through rothko_sched_ext.h.  The hardware register write follows the stock
 * source exactly: for non-SLC ram-base (rothko DT uses ram-base = 2), the mode
 * is written with iowrite32(mode, l3ctl_sram_base_addr); for ram-base = 0 it
 * uses slbc_sram_write(CPUQOS_MODE=0x9c, mode).
 *
 * The stock 6.1 cpuqos_ext.ko fills mtk_cpuqos_set/mtk_cpuqos_css_map with
 * write_cpuqos_v3_pd()/map_css_pd().  That module is absent in 6.18, so this
 * file now provides the same software-visible consumer: per-PD MPAM0_EL1 /
 * MPAM1_EL1 PARTID/PMG values (from cpuqos_ext.ko .rodata) written through the
 * context-switch hook, and "/top-app" -> PD2 / other cgroup paths -> PD3.
 */

#define pr_fmt(fmt) "[cpuqos] " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/cgroup.h>
#include <linux/rcupdate.h>
#include <linux/rculist.h>
#include <linux/ioport.h>
#include <linux/percpu.h>
#include <linux/mm.h>
#include <linux/io.h>
#include <linux/bits.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include <linux/delay.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/ioctl.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include <linux/smp.h>
#include <linux/atomic.h>
#include <linux/cpu.h>
#include <linux/device.h>
#include <trace/events/task.h>
#include <trace/hooks/vendor_hooks.h>
#include <trace/hooks/cgroup.h>
#include <trace/hooks/fpsimd.h>
#include <trace/hooks/mpam.h>
#include <asm/cpufeature.h>
#include <asm/sysreg.h>

#include "rothko_sched_ext.h"

#define RESOURCE_USAGE_OFS	0xC
#define SLC_CPU_DEBUG0_R_OFS	0x88
#define SLC_CPU_DEBUG1_R_OFS	0x8C
#define SLC_SRAM_SIZE		0x100
#define CPUQOS_SLBC_MODE_OFS	0x9C
#define CSS_MAX			50

#if IS_ENABLED(CONFIG_MTK_SLBC)
extern u32 slbc_sram_read(u32 offset);
extern void slbc_sram_write(u32 offset, u32 val);
#endif

struct cpuqos_v3_package {
	__u32 mode;
	__u32 pid;
	__u32 set_task;
	__u32 group_id;
	__u32 set_group;
};

#define CPUQOS_V3_SET_CPUQOS_MODE	_IOW('g', 14, struct cpuqos_v3_package)
#define CPUQOS_V3_SET_CT_TASK		_IOW('g', 15, struct cpuqos_v3_package)
#define CPUQOS_V3_SET_CT_GROUP		_IOW('g', 16, struct cpuqos_v3_package)

enum perf_mode {
	AGGRESSIVE,
	BALANCE,
	CONSERVATIVE,
	DISABLE
};

enum pd_grp {
	PD0, PD1, PD2, PD3, PD4, PD5, PD6, PD7, PD8, PD9
};

enum pd_rank {
	GROUP_RANK,
	TASK_RANK
};

enum {
	RAM_BASE_SLC,
	RAM_BASE_SYSRAM,
	RAM_BASE_TCM,
};

static int cpuqos_subsys_id = cpu_cgrp_id;
static int plat_enable;
static int ram_base;
static int boot_complete;
static int q_pid = -1;
static int cpu_qos_track_enable;
static int cpu_qos_delay = 25;
static void __iomem *l3ctl_sram_base_addr;
static resource_size_t l3ctl_sram_size;
static struct workqueue_struct *cpuqos_workq;
static struct kobject *cq_kobj;
static enum perf_mode cpuqos_perf_mode = DISABLE;

static char *cpuqos_v3_path_pd_map[] = {
	"/",
	"/foreground",
	"/background",
	"/top-app",
	"/rt",
	"/system",
	"/system-background"
};

static int cpuqos_v3_css_pd_map[CSS_MAX] = { [0 ... CSS_MAX - 1] = -1 };
static int cpuqos_v3_group_css_map[CSS_MAX] = { [0 ... CSS_MAX - 1] = -1 };
static DEFINE_PER_CPU(int, cpuqos_v3_local_pd);
static int css_init;

/*
 * Function-pointer slots exported by stock cpuqos_v3.ko.  cpuqos_ext.ko
 * normally fills them at module init; this port installs the equivalent
 * MPAM/cgroup-map consumers in cpuqos_init() and still allows a later
 * external module to overwrite them.
 */
void (*mtk_cpuqos_set)(int pd);
EXPORT_SYMBOL(mtk_cpuqos_set);
int (*mtk_cpuqos_css_map)(int id);
EXPORT_SYMBOL(mtk_cpuqos_css_map);

unsigned int get_task_pd(struct task_struct *p);
unsigned int get_task_rank(struct task_struct *p);
int mtk_cpuqos_map(int id);
void mtk_register_cpuqos_set(int pd);
void css_map(void);
int set_group_pd(int group_id, int pd);
int set_task_pd(int pid, int pd);
int set_ct_group(int group_id, bool set);
int set_ct_task(int pid, bool set);
int set_cpuqos_mode(int mode);
static int cpuqos_v3_init_cgroup_pd_map(void);

static atomic64_t stat_sync = ATOMIC64_INIT(0);
static atomic64_t stat_pd_write = ATOMIC64_INIT(0);
static atomic64_t stat_ioctl = ATOMIC64_INIT(0);
static atomic64_t stat_mode_set = ATOMIC64_INIT(0);

static inline struct rothko_cpuqos_task_data *
cq_data(struct task_struct *p)
{
	return &rothko_task_ext(p)->cpuqos;
}

unsigned int get_task_pd(struct task_struct *p)
{
	return READ_ONCE(cq_data(p)->pd);
}

unsigned int get_task_rank(struct task_struct *p)
{
	return READ_ONCE(cq_data(p)->rank);
}

int mtk_cpuqos_map(int id)
{
	if (mtk_cpuqos_css_map)
		return mtk_cpuqos_css_map(id);
	return PD0;
}

void mtk_register_cpuqos_set(int pd)
{
	if (mtk_cpuqos_set)
		mtk_cpuqos_set(pd);
}

/*
 * Stock cpuqos_ext.ko (write_cpuqos_v3_pd, .text+0x4) writes this table to
 * MPAM0_EL1 and MPAM1_EL1 while preserving bits [63:48] (MPAMEN / control).
 * Entry index is the PD number; PD0 and PD4/PD5 encode 0, and out-of-range
 * PD values fall back to 0 just like the stock `(unsigned)(pd - 1) > 8` test.
 */
#define CPUQOS_MPAM_PD_MAX	9
#define CPUQOS_MPAM_HIGH_MASK	GENMASK_ULL(63, 48)
static const u64 cpuqos_v3_mpam_pd_table[CPUQOS_MPAM_PD_MAX + 1] = {
	[0] = 0,
	[1] = 0x0000000000010002ULL,
	[2] = 0x0000000000020002ULL,
	[3] = 0x0000000000030002ULL,
	[4] = 0,
	[5] = 0,
	[6] = 0x0000000000020006ULL,
	[7] = 0x0000000000020007ULL,
	[8] = 0x0000000000020008ULL,
	[9] = 0x0000000000020009ULL,
};

static u64 cpuqos_v3_mpam_pd_value(int pd)
{
	if (pd < 1 || pd > CPUQOS_MPAM_PD_MAX)
		return 0;
	return cpuqos_v3_mpam_pd_table[pd];
}

static void cpuqos_v3_write_mpam_pd(int pd)
{
	u64 val = cpuqos_v3_mpam_pd_value(pd);
	u64 m0, m1;

	if (!system_supports_mpam())
		return;

	m0 = read_sysreg_s(SYS_MPAM0_EL1);
	write_sysreg_s((m0 & CPUQOS_MPAM_HIGH_MASK) | val, SYS_MPAM0_EL1);
	m1 = read_sysreg_s(SYS_MPAM1_EL1);
	write_sysreg_s((m1 & CPUQOS_MPAM_HIGH_MASK) | val, SYS_MPAM1_EL1);
}

static int cpuqos_v3_css_map(int id)
{
	int i;

	if (id < 0 || id >= ARRAY_SIZE(cpuqos_v3_path_pd_map))
		return PD3;
	for (i = 0; i < ARRAY_SIZE(cpuqos_v3_path_pd_map); i++) {
		if (!strcmp(cpuqos_v3_path_pd_map[i], "/top-app"))
			return id == i ? PD2 : PD3;
	}
	return PD3;
}

void css_map(void)
{
	int i;

	if (css_init)
		return;
	for (i = 0; i < ARRAY_SIZE(cpuqos_v3_path_pd_map); i++) {
		int css_id = cpuqos_v3_group_css_map[i];

		if (css_id >= 0 && css_id < CSS_MAX)
			WRITE_ONCE(cpuqos_v3_css_pd_map[css_id],
				   mtk_cpuqos_map(i));
	}
	css_init = 1;
}

static int cpuqos_v3_map_css_pd(struct cgroup_subsys_state *css)
{
	int pd;

	if (!css || css->id < 0 || css->id >= CSS_MAX)
		return PD3;
	pd = READ_ONCE(cpuqos_v3_css_pd_map[css->id]);
	return pd >= 0 ? pd : PD3;
}

static int cpuqos_v3_map_task_pd(struct task_struct *p)
{
	struct cgroup_subsys_state *css;
	int pd;
	int rank = get_task_rank(p);

	if (cpuqos_perf_mode == DISABLE)
		return PD0;
	if (rank == TASK_RANK)
		return get_task_pd(p);

	rcu_read_lock();
	css = task_css(p, cpuqos_subsys_id);
	pd = cpuqos_v3_map_css_pd(css);
	rcu_read_unlock();
	return pd;
}

static void cpuqos_v3_write_pd(int pd)
{
	this_cpu_write(cpuqos_v3_local_pd, pd);
	atomic64_inc(&stat_pd_write);
	mtk_register_cpuqos_set(pd);
}

static void cpuqos_v3_sync_task(struct task_struct *p)
{
	rcu_read_lock();
	cpuqos_v3_write_pd(cpuqos_v3_map_task_pd(p));
	rcu_read_unlock();
	atomic64_inc(&stat_sync);
}

static void cpuqos_v3_sync_current(void *task)
{
	if (task && task != current)
		return;
	cpuqos_v3_sync_task(current);
}

static void cpuqos_v3_sync_current_mb(void *task)
{
	if (task && task != current)
		return;
	smp_rmb();
	cpuqos_v3_sync_task(current);
}

static void cpuqos_v3_kick_task(struct task_struct *p, int pd)
{
	unsigned int cpu;

	if (pd >= 0)
		WRITE_ONCE(cq_data(p)->pd, (u8)pd);
	cpu = task_cpu(p);
	if (cpu < nr_cpu_ids && cpu_online(cpu))
		smp_call_function_single(cpu, cpuqos_v3_sync_current, p, 1);
}

int set_group_pd(int group_id, int pd)
{
	int css_id, old_pd, new_pd;

	if (group_id < 0 || group_id >= ARRAY_SIZE(cpuqos_v3_path_pd_map) ||
	    cpuqos_perf_mode == DISABLE || plat_enable == 0)
		return -1;

	css_id = cpuqos_v3_group_css_map[group_id];
	if (css_id < 0 || css_id >= CSS_MAX)
		return -1;

	old_pd = cpuqos_v3_css_pd_map[css_id];
	new_pd = pd >= 0 ? pd : PD3;
	if (new_pd != old_pd) {
		cpuqos_v3_css_pd_map[css_id] = new_pd;
		smp_wmb();
		smp_call_function(cpuqos_v3_sync_current_mb, NULL, 1);
	}
	return 0;
}
EXPORT_SYMBOL_GPL(set_group_pd);

int set_task_pd(int pid, int pd)
{
	struct task_struct *p;
	struct rothko_cpuqos_task_data *cq;
	int old_pd, new_pd;

	if (cpuqos_perf_mode == DISABLE || plat_enable == 0 || pid <= 0)
		return -1;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (!p)
		return -1;

	cq = cq_data(p);
	old_pd = cpuqos_v3_map_task_pd(p);
	if (pd >= 0) {
		WRITE_ONCE(cq->rank, TASK_RANK);
		new_pd = pd;
	} else {
		WRITE_ONCE(cq->rank, GROUP_RANK);
		new_pd = cpuqos_v3_map_task_pd(p);
	}
	if (new_pd != old_pd)
		cpuqos_v3_kick_task(p, new_pd);
	put_task_struct(p);
	return 0;
}
EXPORT_SYMBOL_GPL(set_task_pd);

int set_ct_group(int group_id, bool set)
{
	return set_group_pd(group_id, set ? PD2 : PD3);
}
EXPORT_SYMBOL_GPL(set_ct_group);

int set_ct_task(int pid, bool set)
{
	return set_task_pd(pid, set ? PD2 : -1);
}
EXPORT_SYMBOL_GPL(set_ct_task);

int set_cpuqos_mode(int mode)
{
	if (mode > DISABLE || mode < AGGRESSIVE || plat_enable == 0)
		return -1;

	if (ram_base != RAM_BASE_SLC) {
		if (!l3ctl_sram_base_addr) {
			pr_err("cpuqos mode %d: l3ctl SRAM not mapped (ram_base=%d)\n",
			       mode, ram_base);
			return -ENODEV;
		}
		iowrite32((u32)mode, l3ctl_sram_base_addr);
	} else {
#if IS_ENABLED(CONFIG_MTK_SLBC)
		slbc_sram_write(CPUQOS_SLBC_MODE_OFS, (u32)mode);
#else
		pr_err("cpuqos mode %d: CONFIG_MTK_SLBC disabled\n", mode);
		return -ENODEV;
#endif
	}

	cpuqos_perf_mode = mode;
	atomic64_inc(&stat_mode_set);
	pr_debug("set_cpuqos_mode=%d ram_base=%d\n", mode, ram_base);

	smp_wmb();
	smp_call_function(cpuqos_v3_sync_current_mb, NULL, 1);
	return 0;
}
EXPORT_SYMBOL_GPL(set_cpuqos_mode);

static void cpuqos_tracer(void)
{
	u32 csize = 0;

#if IS_ENABLED(CONFIG_MTK_SLBC)
	csize = slbc_sram_read(SLC_CPU_DEBUG1_R_OFS);
#else
	if (l3ctl_sram_base_addr &&
	    l3ctl_sram_size >= SLC_CPU_DEBUG1_R_OFS + sizeof(u32))
		csize = ioread32(l3ctl_sram_base_addr + SLC_CPU_DEBUG1_R_OFS);
#endif
	csize &= 0xf;
	if (!boot_complete)
		pr_info("cpuqos_mode=%d, slices=%u, cache way mode=%u\n",
			cpuqos_perf_mode, (csize & 0xC) >> 2, csize & 0x3);
}

static void cpuqos_trace_work(struct work_struct *work)
{
	if (cpu_qos_track_enable) {
		cpuqos_tracer();
		queue_delayed_work(cpuqos_workq, to_delayed_work(work),
				   msecs_to_jiffies(cpu_qos_delay));
	}
}

static DECLARE_DELAYED_WORK(cq_trace_work, cpuqos_trace_work);

/* ---- sysfs: /sys/devices/system/cpu/cpuqos ---- */

static ssize_t show_trace_enable(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "CPU QoS trace enable:%d\n",
			  cpu_qos_track_enable);
}

static ssize_t set_trace_enable(struct kobject *kobj,
				struct kobj_attribute *attr,
				const char *ubuf, size_t cnt)
{
	int enable = 0;

	if (!kstrtoint(ubuf, 10, &enable)) {
		if (enable) {
			cpu_qos_track_enable = 1;
			if (cpuqos_workq)
				queue_delayed_work(cpuqos_workq,
						   &cq_trace_work,
						   msecs_to_jiffies(cpu_qos_delay));
		} else {
			cpu_qos_track_enable = 0;
		}
	}
	return cnt;
}

static ssize_t show_boot_complete(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", boot_complete);
}

static ssize_t set_boot_complete(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *ubuf, size_t cnt)
{
	int enable = 0;

	if (!kstrtoint(ubuf, 10, &enable)) {
		if (!boot_complete && enable == 1) {
			int ret;

			/* Userspace cgroups usually exist only by now. */
			cpuqos_v3_init_cgroup_pd_map();
			css_init = 0;
			css_map();
			ret = set_cpuqos_mode(BALANCE);
			if (ret)
				pr_warn("set_cpuqos_mode(BALANCE) failed: %d\n",
					ret);
			boot_complete = 1;
			pr_info("cpuqos working!\n");
		}
	}
	return cnt;
}

static ssize_t show_resource_pct(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	u32 temp, ct_res, nct_res, total_res, ct_pct;

	if (!l3ctl_sram_base_addr ||
	    l3ctl_sram_size < RESOURCE_USAGE_OFS + sizeof(u32))
		return sysfs_emit(buf,
				  "Resource percentage unavailable (no l3ctl SRAM)\n");
	temp = ioread32(l3ctl_sram_base_addr + RESOURCE_USAGE_OFS);
	ct_res = (temp & (0xf << 4)) >> 4;
	nct_res = temp & 0xf;
	total_res = ct_res + nct_res;
	ct_pct = total_res ? (ct_res * 100) / total_res : 0;
	return sysfs_emit(buf, "Resource percentage CT:NCT = %u/%u\n",
			  ct_pct, 100 - ct_pct);
}

static ssize_t show_l3m_status(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	int css_id, i, ct_flag = 0;
	int len = 0;
	struct task_struct *p = NULL;

	len = sysfs_emit(buf, "L3 manage perf mode = %d, CT task group = ",
			 cpuqos_perf_mode);
	for (i = 0; i < ARRAY_SIZE(cpuqos_v3_path_pd_map); i++) {
		css_id = cpuqos_v3_group_css_map[i];
		if (css_id < 0 || css_id >= CSS_MAX)
			continue;
		switch (cpuqos_v3_css_pd_map[css_id]) {
		case PD2:
		case PD6:
		case PD7:
		case PD8:
		case PD9:
			len += sysfs_emit_at(buf, len, "%s ",
					     cpuqos_v3_path_pd_map[i]);
			break;
		default:
			break;
		}
	}

	if (q_pid > -1) {
		rcu_read_lock();
		p = find_task_by_vpid(q_pid);
		if (p)
			get_task_struct(p);
		rcu_read_unlock();
		if (p) {
			switch (cpuqos_v3_map_task_pd(p)) {
			case PD2:
			case PD6:
			case PD7:
			case PD8:
			case PD9:
				ct_flag = 1;
				break;
			default:
				break;
			}
			len += sysfs_emit_at(buf, len, ", pid %d is %s",
					     q_pid, ct_flag ? "CT" : "NCT");
			put_task_struct(p);
		}
	}
	len += sysfs_emit_at(buf, len, "\n");
	return len;
}

static ssize_t set_l3m_query_pid(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *ubuf, size_t cnt)
{
	int query_pid = 0;

	if (!kstrtoint(ubuf, 10, &query_pid))
		q_pid = query_pid;
	return cnt;
}

static struct kobj_attribute trace_enable_attr =
	__ATTR(cpuqos_trace_enable, 0600, show_trace_enable, set_trace_enable);
static struct kobj_attribute boot_complete_attr =
	__ATTR(cpuqos_boot_complete, 0600, show_boot_complete,
	       set_boot_complete);
static struct kobj_attribute resource_pct_attr =
	__ATTR(resource_percentage, 0600, show_resource_pct, NULL);
static struct kobj_attribute show_L3m_status_attr =
	__ATTR(l3m_status_info, 0600, show_l3m_status, set_l3m_query_pid);

static struct attribute *cpuqos_attrs[] = {
	&trace_enable_attr.attr,
	&boot_complete_attr.attr,
	&show_L3m_status_attr.attr,
	&resource_pct_attr.attr,
	NULL,
};

static struct attribute_group cpuqos_attr_group = {
	.attrs = cpuqos_attrs,
};

static int init_cpuqos_common_sysfs(void)
{
	struct device *cpu_root;
	int ret;

	cpu_root = bus_get_dev_root(&cpu_subsys);
	if (!cpu_root)
		return -ENODEV;
	cq_kobj = kobject_create_and_add("cpuqos", &cpu_root->kobj);
	put_device(cpu_root);
	if (!cq_kobj) {
		pr_err("cpuqos folder create failed\n");
		return -ENOMEM;
	}
	ret = sysfs_create_group(cq_kobj, &cpuqos_attr_group);
	if (ret) {
		kobject_put(cq_kobj);
		cq_kobj = NULL;
	}
	return ret;
}

static void __maybe_unused cleanup_cpuqos_common_sysfs(void)
{
	if (cq_kobj) {
		sysfs_remove_group(cq_kobj, &cpuqos_attr_group);
		kobject_put(cq_kobj);
		cq_kobj = NULL;
	}
}

/* ---- cgroup map + hooks ---- */

static void __map_css_pd(struct cgroup_subsys_state *css, char *tmp,
			 int pathlen)
{
	int i;

	cgroup_path(css->cgroup, tmp, pathlen);
	for (i = 0; i < ARRAY_SIZE(cpuqos_v3_path_pd_map); i++) {
		if (!strcmp(cpuqos_v3_path_pd_map[i], tmp) &&
		    css->id >= 0 && css->id < CSS_MAX) {
			WRITE_ONCE(cpuqos_v3_group_css_map[i], css->id);
			/* Map by path index i, matching css_map()/cpuqos_ext. */
			WRITE_ONCE(cpuqos_v3_css_pd_map[css->id],
				   mtk_cpuqos_map(i));
			pr_info("group_id=%d, path=%s, css_id=%d, pd_map=%d\n",
				i, tmp, css->id,
				cpuqos_v3_css_pd_map[css->id]);
		}
	}
}

static void __map_css_children(struct cgroup_subsys_state *css,
			       char *tmp, int pathlen)
{
	struct cgroup_subsys_state *child;

	list_for_each_entry_rcu(child, &css->children, sibling) {
		if (!child || !child->cgroup || child->id < 0 ||
		    child->id >= CSS_MAX)
			continue;
		__map_css_pd(child, tmp, pathlen);
		__map_css_children(child, tmp, pathlen);
	}
}

static int cpuqos_v3_init_cgroup_pd_map(void)
{
	struct cgroup_subsys_state *css;
	struct cgroup *cgroup;
	char buf[50];
	int ret = 0;

	rcu_read_lock();
	cgroup = task_cgroup(current, cpuqos_subsys_id);
	if (!cgroup) {
		ret = -ENOENT;
		goto out_unlock;
	}
	cgroup = &cgroup->root->cgrp;
	css = rcu_dereference(cgroup->subsys[cpuqos_subsys_id]);
	if (IS_ERR_OR_NULL(css)) {
		ret = -ENOENT;
		goto out_unlock;
	}
	if (css->id < 0 || css->id >= CSS_MAX) {
		ret = -ENOMEM;
		goto out_unlock;
	}
	__map_css_pd(css, buf, sizeof(buf));
	__map_css_children(css, buf, sizeof(buf));
out_unlock:
	rcu_read_unlock();
	return ret;
}

static void cpuqos_v3_hook_attach(void *ignore, struct cgroup_subsys *ss,
				  struct cgroup_taskset *tset)
{
	struct cgroup_subsys_state *css;
	struct task_struct *p;

	if (!ss || ss->id != cpuqos_subsys_id)
		return;
	cgroup_taskset_for_each(p, css, tset)
		cpuqos_v3_kick_task(p, -1);
}

static void cpuqos_v3_hook_switch(void *ignore, struct task_struct *prev,
				  struct task_struct *next)
{
	if (!prev || !next)
		return;
	cpuqos_v3_sync_task(next);
}

static void cpuqos_v3_task_newtask(void *ignore, struct task_struct *p,
				   u64 clone_flags)
{
	struct rothko_cpuqos_task_data *cq;

	if (!p)
		return;
	cq = cq_data(p);
	WRITE_ONCE(cq->pd, PD3);
	WRITE_ONCE(cq->rank, GROUP_RANK);
}

/* ---- /proc/cpuqosmgr/cpuqos_ioctl ---- */

static int cpuqos_ctl_show(struct seq_file *m, void *v)
{
	return 0;
}

static int cpuqos_ctl_open(struct inode *inode, struct file *file)
{
	return single_open(file, cpuqos_ctl_show, inode->i_private);
}

static long cpuqos_ctl_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	struct cpuqos_v3_package pkg;
	long ret = 0;

	atomic64_inc(&stat_ioctl);
	if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
		return -EFAULT;

	switch (cmd) {
	case CPUQOS_V3_SET_CPUQOS_MODE:
		ret = set_cpuqos_mode((int)pkg.mode);
		break;
	case CPUQOS_V3_SET_CT_TASK:
		ret = set_ct_task((int)pkg.pid, pkg.set_task != 0);
		break;
	case CPUQOS_V3_SET_CT_GROUP:
		ret = set_ct_group((int)pkg.group_id, pkg.set_group != 0);
		break;
	default:
		pr_info("unknown cmd %x\n", cmd);
		ret = -1;
		break;
	}
	return ret;
}

static const struct proc_ops cpuqos_ctl_fops = {
	.proc_ioctl = cpuqos_ctl_ioctl,
#ifdef CONFIG_COMPAT
	.proc_compat_ioctl = cpuqos_ctl_ioctl,
#endif
	.proc_open = cpuqos_ctl_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init cpuqos_init(void)
{
	struct device_node *np;
	struct resource res;
	struct proc_dir_entry *parent, *pe;
	u32 val;
	int ret;

	/* Equivalent to stock cpuqos_ext.ko mtk_cpuqos_v3_init(). */
	mtk_cpuqos_css_map = cpuqos_v3_css_map;
	mtk_cpuqos_set = cpuqos_v3_write_mpam_pd;

	np = of_find_compatible_node(NULL, NULL, "mediatek,cpuqos-v3");
	if (!np) {
		pr_info("cpuqos-v3 DT node not found; disabled\n");
		return 0;
	}
	if (!of_property_read_u32(np, "enable", &val))
		plat_enable = val;
	else
		plat_enable = 0;
	if (of_property_read_u32(np, "ram-base", &val))
		ram_base = RAM_BASE_SLC;
	else
		ram_base = val;

	if (!of_address_to_resource(np, 0, &res) && resource_size(&res)) {
		l3ctl_sram_size = resource_size(&res);
		l3ctl_sram_base_addr = ioremap(res.start, l3ctl_sram_size);
		if (!l3ctl_sram_base_addr) {
			l3ctl_sram_size = 0;
			pr_warn("ioremap cpuqos registers failed\n");
		}
	} else {
		pr_warn("can't get cpuqos-v3 resource\n");
	}
	of_node_put(np);

	pr_info("plat_enable=%d ram_base=%d reg=%p size=0x%llx mpam=%d\n",
		plat_enable, ram_base, l3ctl_sram_base_addr,
		(unsigned long long)l3ctl_sram_size,
		system_supports_mpam());
	if (!plat_enable)
		return 0;

	ret = init_cpuqos_common_sysfs();
	if (ret) {
		pr_err("init cpuqos sysfs failed: %d\n", ret);
		return 0;
	}

	cpuqos_perf_mode = DISABLE;
	ret = cpuqos_v3_init_cgroup_pd_map();
	if (ret)
		pr_warn("init cpuqos cgroup pd map: %d\n", ret);

	ret = register_trace_android_vh_cgroup_attach(cpuqos_v3_hook_attach,
						      NULL);
	if (ret)
		pr_warn("register android_vh_cgroup_attach failed: %d\n", ret);

	/*
	 * 6.18 calls android_vh_mpam_set(prev, next) before the switch DSB
	 * (arch/arm64/kernel/process.c), which is the intended MPAM hook; fall
	 * back to the stock is_fpsimd_save hook only if it cannot be registered.
	 */
	ret = register_trace_android_vh_mpam_set(cpuqos_v3_hook_switch, NULL);
	if (ret) {
		pr_warn("register android_vh_mpam_set failed: %d, fallback to is_fpsimd_save\n",
			ret);
		ret = register_trace_android_vh_is_fpsimd_save(
			cpuqos_v3_hook_switch, NULL);
		if (ret)
			pr_warn("register android_vh_is_fpsimd_save failed: %d\n",
				ret);
	}

	ret = register_trace_task_newtask(cpuqos_v3_task_newtask, NULL);
	if (ret)
		pr_warn("register trace_task_newtask failed: %d\n", ret);

	ret = set_cpuqos_mode(cpuqos_perf_mode);
	if (ret)
		pr_warn("init set cpuqos mode failed: %d\n", ret);
	cpuqos_tracer();

	cpuqos_workq = create_singlethread_workqueue("cpuqos_wq");
	if (!cpuqos_workq)
		pr_warn("cpuqos workqueue create failed\n");

	parent = proc_mkdir("cpuqosmgr", NULL);
	if (parent) {
		pe = proc_create("cpuqos_ioctl", 0660, parent,
				 &cpuqos_ctl_fops);
		if (!pe)
			pr_err("failed to create /proc/cpuqosmgr/cpuqos_ioctl\n");
	} else {
		pr_err("failed to create /proc/cpuqosmgr\n");
	}

	pr_info("cpuqos_v3 initialised: mode=%d\n", cpuqos_perf_mode);
	return 0;
}
late_initcall(cpuqos_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek cpuqos_v3 (rothko 6.18 port)");
MODULE_AUTHOR("Jing-Ting Wu / rothko port");
