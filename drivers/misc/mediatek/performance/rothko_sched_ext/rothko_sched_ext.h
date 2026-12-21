/* SPDX-License-Identifier: GPL-2.0 */
/*
 * rothko_sched_ext.h - shared per-task storage for the rothko 6.18
 * scheduler/touch auxiliary modules (touch_boost, task_turbo, cpuqos_v3,
 * mtk_core_ctl).
 *
 * Stock 6.1 MediaTek modules overlay a private "struct mtk_task" onto
 * task_struct::android_vendor_data1.  In this 6.18 tree that array has six
 * u64 slots (48 bytes) and is cleared by dup_task_struct() in kernel/fork.c.
 * Both task_turbo and cpuqos_v3 share one layout below; metis keeps using
 * android_oem_data1[0..4] and core_ctl uses android_oem_data1[5] for its
 * per-task over-threshold tracking state.
 */
#ifndef _ROTHKO_SCHED_EXT_H
#define _ROTHKO_SCHED_EXT_H

#include <linux/types.h>
#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/sched.h>

#if defined(CONFIG_ANDROID_VENDOR_OEM_DATA)

struct rothko_task_turbo_data {
	u8 turbo;		/* TURBO_ENABLE / TURBO_DISABLE */
	u8 render;		/* RenderThread auto-detected */
	u16 reserved0;
	atomic_t inherit_types;	/* bit per inheritance source */
	int inherit_cnt;	/* nested inheritance depth */
	int nice_backup;	/* original nice to restore */
};

struct rothko_cpuqos_task_data {
	u8 pd;			/* PD0..PD9, see cpuqos_v3 */
	u8 rank;		/* GROUP_RANK / TASK_RANK */
	u16 reserved0;
};

struct rothko_task_ext {
	struct rothko_task_turbo_data turbo;
	struct rothko_cpuqos_task_data cpuqos;
};

/*
 * Stock task_struct extension was much larger; keep the 6.18 overlay well
 * inside the 48-byte android_vendor_data1 array.
 */
static_assert(sizeof(struct rothko_task_ext) <=
	      sizeof(((struct task_struct *)0)->android_vendor_data1));

static inline struct rothko_task_ext *rothko_task_ext(struct task_struct *p)
{
	return (struct rothko_task_ext *)p->android_vendor_data1;
}

#endif /* CONFIG_ANDROID_VENDOR_OEM_DATA */

/* Implemented by rothko_touch_boost.c and called from the FT3683 IRQ path. */
void rothko_touch_boost_game_mode(bool game_mode);
void rothko_touch_boost_irq_enter(void);

#endif /* _ROTHKO_SCHED_EXT_H */
