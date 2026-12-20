/*
 * Copyright (c) 2026 myflavor <admin@myflv.cn>. All rights reserved.
 * Based on Re-Kernel project by nep_timeline@outlook.com.
 * File: rkx_frozen.c — Kernel-version compatible frozen state predicate.
 */

#include "rkx_log.h"
#include "rkx.h"
#include <linux/printk.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/freezer.h>
#include <linux/cgroup.h>
#include <linux/rcupdate.h>
#include <linux/version.h>
#include <linux/sched.h>

static inline bool rkx_is_frozen_state_compatible(struct task_struct *task)
{
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0))
	return (READ_ONCE(task->__state) & TASK_FROZEN) != 0;
#else
	return frozen(task);
#endif
}

static inline bool rkx_is_jobctl_frozen_compatible(struct task_struct *task)
{
#if (LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0))
	return cgroup_task_freeze(task);
#else
	return ((READ_ONCE(task->jobctl) & JOBCTL_TRAP_FREEZE) != 0);
#endif
}

bool rkx_is_frozen(struct task_struct *task)
{
	struct task_struct *leader;
	bool ret;

	if (!task)
		return false;

	rcu_read_lock();
	if (cgroup_task_frozen(task) || cgroup_freezing(task) ||
	    rkx_is_jobctl_frozen_compatible(task) ||
	    rkx_is_frozen_state_compatible(task) || freezing(task)) {
		rcu_read_unlock();
		return true;
	}

	leader = READ_ONCE(task->group_leader);
	ret = leader &&
	      (cgroup_task_frozen(leader) || cgroup_freezing(leader) ||
	       rkx_is_jobctl_frozen_compatible(leader) ||
	       rkx_is_frozen_state_compatible(leader) || freezing(leader));
	rcu_read_unlock();
	return ret;
}
