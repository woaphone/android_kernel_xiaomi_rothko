/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_ROTHKO_METIS_H
#define _LINUX_ROTHKO_METIS_H

#include <linux/sched.h>

#define SCA_METIS 0x10 /* Temporary cluster override, preserve user_cpus_ptr. */

#if IS_BUILTIN(CONFIG_ROTHKO_METIS) && defined(CONFIG_ANDROID_VENDOR_OEM_DATA) && defined(CONFIG_SMP)
#define ROTHKO_TASK_POLICY 1
/* Per-task OEM slots are cleared by dup_task_struct(). No PID-indexed
 * scheduler state survives exit or PID reuse. The game flag belongs to
 * the group leader, the other slots belong to individual threads.
 */
#define metis_game(p)		((p)->group_leader->android_oem_data1[0])
#define metis_cluster(p)	((p)->android_oem_data1[1])
#define metis_prefer(p)		((p)->android_oem_data1[2])
#define metis_fbt(p)		((p)->android_oem_data1[3])
#define metis_vip(p)		((p)->android_oem_data1[4])

#define METIS_VIP		BIT(0)
#define METIS_VVIP		BIT(1)
#define METIS_LS		BIT(2)
#define METIS_SOFT_SHIFT	8

unsigned long metis_uid_mask(struct task_struct *p);
int metis_rebind(struct task_struct *p, unsigned long cluster);
bool metis_fork_mask(struct task_struct *child);
void metis_game_control(pid_t pid, bool enabled);
int metis_fbt_update(pid_t pid, u64 bits, u64 mask);
#else
static inline void metis_game_control(pid_t pid, bool enabled) {}
#endif
#endif
