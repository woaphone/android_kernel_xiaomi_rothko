// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet OEM cgroup v1 freezer attach guard for Rothko (Linux 6.18).
 * Aligned with stock 6.1 millet_oem_cgroup.ko.
 */

#include <linux/capability.h>
#include <linux/cgroup.h>
#include <linux/cred.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/uidgid.h>

#include "millet.h"

#ifdef CONFIG_CGROUP_FREEZER

#define MILLET_AID_SYSTEM	1000U

struct oem_cgroup_ops {
	int (*can_attach)(struct cgroup_taskset *tset);
	void (*cancel_attach)(struct cgroup_taskset *tset);
};

static struct oem_cgroup_ops oem_cgroup_hook;

static int millet_can_attach(struct cgroup_taskset *tset)
{
	struct cgroup_subsys_state *css;
	struct task_struct *task;
	const struct cred *cred = current_cred();

	cgroup_taskset_for_each(task, css, tset) {
		if (task == current)
			continue;

		if (from_kuid(&init_user_ns, cred->euid) == MILLET_AID_SYSTEM)
			continue;

		if (capable(CAP_SYS_ADMIN))
			continue;

		pr_err("millet-oem_cgroup: Permission problem\n");
		return -EPERM;
	}

	return 0;
}

static int freezer_can_attach(struct cgroup_taskset *tset)
{
	if (oem_cgroup_hook.can_attach)
		return oem_cgroup_hook.can_attach(tset);

	return 0;
}

static void freezer_cancel_attach(struct cgroup_taskset *tset)
{
	if (oem_cgroup_hook.cancel_attach)
		oem_cgroup_hook.cancel_attach(tset);
}

static int __init millet_oem_cgroup_init(void)
{
	pr_info("millet-oem_cgroup: enter oem_cgrp_init func!\n");

	oem_cgroup_hook.can_attach = millet_can_attach;
	oem_cgroup_hook.cancel_attach = freezer_cgrp_subsys.cancel_attach;
	freezer_cgrp_subsys.can_attach = freezer_can_attach;
	freezer_cgrp_subsys.cancel_attach = freezer_cancel_attach;

	return 0;
}

late_initcall(millet_oem_cgroup_init);
#endif /* CONFIG_CGROUP_FREEZER */
