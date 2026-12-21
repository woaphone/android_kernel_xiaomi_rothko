// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2021 MediaTek Inc.
 */

#include <linux/console.h>
#include <linux/cpu.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_device.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <mtk_gpu_utility.h>
#include <swpm_dbg_common_v1.h>
#include <swpm_dbg_fs_common.h>
#include <swpm_module.h>

#if IS_ENABLED(CONFIG_MTK_SWPM_PERF_ARMV8_PMU)
#include <swpm_perf_arm_pmu.h>
#endif

#define SWPM_DGB_ENABLE_NODE	"/proc/swpm/enable"

#undef swpm_dbg_log
#define swpm_dbg_log(fmt, args...) \
	do { \
		if ((long)sz > 0) { \
			int l = scnprintf(p, sz, fmt, ##args); \
			p += l; \
			sz -= l; \
		} \
	} while (0)

/* TODO: TBD swpm_status */
unsigned int swpm_status;
EXPORT_SYMBOL(swpm_status);

unsigned int swpm_gpu_debug;
EXPORT_SYMBOL(swpm_gpu_debug);

static unsigned int swpm_ltr_gpu_pmu_interval_ns = 8000000;
static bool swpm_ltr_gpu_pmu_enabled;

static ssize_t gpu_debug_read(char *ToUser, size_t sz, void *priv)
{
	char *p = ToUser;

	if (!ToUser)
		return -EINVAL;

	swpm_dbg_log("SWPM gpu_debug is %s\n",
		(swpm_gpu_debug == true) ? "enabled" : "disabled");

	return p - ToUser;
}

static ssize_t gpu_debug_write(char *FromUser, size_t sz, void *priv)
{
	int enable_time;
	int ret;
	int ipi_ret;

	ret = -EINVAL;

	if (!FromUser)
		goto out;

	if (sz >= MTK_SWPM_SYSFS_BUF_WRITESZ)
		goto out;

	ret = -EPERM;
	if (!kstrtouint(FromUser, 0, &enable_time)) {
		if (enable_time > 0) {
			ipi_ret = mtk_gpueb_power_modle_cmd(1);
			if (ipi_ret)
				pr_info("swpm: gpueb power model enable ret=%d\n",
					ipi_ret);
			if (!mtk_swpm_gpu_pm_start())
				pr_info("swpm: gpu pm start callback not registered\n");
		} else {
			ipi_ret = mtk_gpueb_power_modle_cmd(0);
			if (ipi_ret)
				pr_info("swpm: gpueb power model disable ret=%d\n",
					ipi_ret);
			if (!mtk_ltr_gpu_pmu_stop())
				pr_info("swpm: ltr gpu pmu stop callback not registered\n");
		}
		swpm_gpu_debug = (enable_time) ? true : false;
		ret = sz;
	}

out:
	return ret;
}

static const struct mtk_swpm_sysfs_op gpu_debug_fops = {
	.fs_read = gpu_debug_read,
	.fs_write = gpu_debug_write,
};

/* Alternative to the 6.1 perf_tracker gpu_pmu_enable/gpu_pmu_period path. */
static ssize_t gpu_ltr_pmu_read(char *ToUser, size_t sz, void *priv)
{
	char *p = ToUser;

	if (!ToUser)
		return -EINVAL;

	swpm_dbg_log("SWPM ltr_gpu_pmu is %s, interval_ns=%u\n",
		swpm_ltr_gpu_pmu_enabled ? "enabled" : "disabled",
		swpm_ltr_gpu_pmu_interval_ns);

	return p - ToUser;
}

static ssize_t gpu_ltr_pmu_write(char *FromUser, size_t sz, void *priv)
{
	unsigned int interval_ns = 0;
	int ret;

	ret = -EINVAL;

	if (!FromUser)
		goto out;

	if (sz >= MTK_SWPM_SYSFS_BUF_WRITESZ)
		goto out;

	if (kstrtouint(FromUser, 0, &interval_ns))
		goto out;

	if (!interval_ns) {
		mtk_ltr_gpu_pmu_stop();
		swpm_ltr_gpu_pmu_enabled = false;
		ret = sz;
	} else {
		if (interval_ns < 1000000)
			interval_ns = 1000000;
		if (!mtk_ltr_gpu_pmu_start(interval_ns)) {
			ret = -ENODEV;
			goto out;
		}
		swpm_ltr_gpu_pmu_interval_ns = interval_ns;
		swpm_ltr_gpu_pmu_enabled = true;
		ret = sz;
	}

out:
	return ret;
}

static const struct mtk_swpm_sysfs_op gpu_ltr_pmu_fops = {
	.fs_read = gpu_ltr_pmu_read,
	.fs_write = gpu_ltr_pmu_write,
};

/*
 * Diagnostic wrapper around the mfg counter PMU interface.  Writing 1
 * initialises the GPU PMU table, writing anything else releases it and a
 * read captures one swap-and-reset snapshot.
 */
static DEFINE_MUTEX(swpm_gpu_pmu_lock);
static struct GPU_PMU *swpm_gpu_pmus;
static int swpm_gpu_pmu_cnt;
static bool swpm_gpu_pmu_active;

static ssize_t gpu_pmu_read(char *ToUser, size_t sz, void *priv)
{
	char *p = ToUser;
	int i;

	if (!ToUser)
		return -EINVAL;

	mutex_lock(&swpm_gpu_pmu_lock);
	swpm_dbg_log("gpu_pmu active=%d count=%d\n",
		     swpm_gpu_pmu_active, swpm_gpu_pmu_cnt);
	if (swpm_gpu_pmu_active && swpm_gpu_pmus) {
		bool ok = mtk_get_gpu_pmu_swapnreset(swpm_gpu_pmus,
						     swpm_gpu_pmu_cnt);

		swpm_dbg_log("swapnreset=%s\n", ok ? "ok" : "failed");
		for (i = 0; i < swpm_gpu_pmu_cnt; i++) {
			swpm_dbg_log("%d %s = %u (ovf %d)\n",
				     swpm_gpu_pmus[i].id,
				     swpm_gpu_pmus[i].name ?
				     swpm_gpu_pmus[i].name : "?",
				     swpm_gpu_pmus[i].value,
				     swpm_gpu_pmus[i].overflow);
		}
	}
	mutex_unlock(&swpm_gpu_pmu_lock);

	return p - ToUser;
}

static ssize_t gpu_pmu_write(char *FromUser, size_t sz, void *priv)
{
	unsigned int enable = 0;
	struct GPU_PMU *pmus = NULL;
	int cnt = 0;
	int ret_cnt = 0;
	int ret;

	ret = -EINVAL;

	if (!FromUser)
		goto out;

	if (sz >= MTK_SWPM_SYSFS_BUF_WRITESZ)
		goto out;

	if (kstrtouint(FromUser, 0, &enable))
		goto out;

	mutex_lock(&swpm_gpu_pmu_lock);
	if (enable) {
		if (swpm_gpu_pmu_active) {
			ret = sz;
			goto unlock;
		}
		if (!mtk_get_gpu_pmu_init(NULL, 0, &cnt) || cnt <= 0) {
			pr_info("swpm: gpu pmu not ready (cnt=%d)\n", cnt);
			ret = -ENODEV;
			goto unlock;
		}
		pmus = kcalloc(cnt, sizeof(*pmus), GFP_KERNEL);
		if (!pmus) {
			ret = -ENOMEM;
			goto unlock;
		}
		if (!mtk_get_gpu_pmu_init(pmus, cnt, &ret_cnt)) {
			pr_info("swpm: gpu pmu init failed\n");
			kfree(pmus);
			ret = -EIO;
			goto unlock;
		}
		if (!mtk_get_gpu_pmu_swapnreset(pmus, cnt))
			pr_info("swpm: gpu pmu initial snapshot unavailable\n");
		swpm_gpu_pmus = pmus;
		swpm_gpu_pmu_cnt = cnt;
		swpm_gpu_pmu_active = true;
		pr_info("swpm: gpu pmu ready (%d counters)\n", cnt);
		ret = sz;
	} else {
		if (swpm_gpu_pmu_active) {
			if (!mtk_get_gpu_pmu_swapnreset_stop())
				pr_info("swpm: gpu pmu stop unavailable\n");
			if (!mtk_get_gpu_pmu_deinit())
				pr_info("swpm: gpu pmu deinit unavailable\n");
			kfree(swpm_gpu_pmus);
			swpm_gpu_pmus = NULL;
			swpm_gpu_pmu_cnt = 0;
			swpm_gpu_pmu_active = false;
		}
		ret = sz;
	}

unlock:
	mutex_unlock(&swpm_gpu_pmu_lock);
out:
	return ret;
}

static const struct mtk_swpm_sysfs_op gpu_pmu_fops = {
	.fs_read = gpu_pmu_read,
	.fs_write = gpu_pmu_write,
};

#if IS_ENABLED(CONFIG_MTK_SWPM_PERF_ARMV8_PMU)
static ssize_t swpm_arm_dsu_pmu_read(char *ToUser, size_t sz, void *priv)
{
	char *p = ToUser;
	unsigned int val;

	if (!ToUser)
		return -EINVAL;

	val = swpm_arm_dsu_pmu_get_status();

	swpm_dbg_log("SWPM arm dsu pmu is %s, type(%u)\n",
		     (val) ? "enabled" : "disabled",
		     swpm_arm_dsu_pmu_get_type());

	return p - ToUser;
}

static ssize_t swpm_arm_dsu_pmu_write(char *FromUser, size_t sz, void *priv)
{
	int enable, param;
	char cmd[8];
	int ret;

	ret = -EINVAL;

	if (!FromUser)
		goto out;

	if (sz >= MTK_SWPM_SYSFS_BUF_WRITESZ)
		goto out;

	ret = -EPERM;
	if (!kstrtouint(FromUser, 0, &enable)) {
		swpm_arm_dsu_pmu_enable(enable);
		ret = sz;
	} else if (sscanf(FromUser, "%7s %u", cmd, &param) == 2) {
		if (!strcmp(cmd, "type"))
			swpm_arm_dsu_pmu_set_type(param);
		ret = sz;
	}

out:
	return ret;
}

static const struct mtk_swpm_sysfs_op swpm_arm_dsu_pmu_fops = {
	.fs_read = swpm_arm_dsu_pmu_read,
	.fs_write = swpm_arm_dsu_pmu_write,
};

static ssize_t swpm_arm_pmu_read(char *ToUser, size_t sz, void *priv)
{
	char *p = ToUser;
	unsigned int val, i, j;

	if (!ToUser)
		return -EINVAL;

	val = swpm_arm_pmu_get_status();

	swpm_dbg_log("SWPM arm pmu is %s (%u:%u)\n",
		     (val & 0xFFFF) ? "enabled" : "disabled",
		     (val >> 20) & 0xF, (val >> 24) & 0xF);
	swpm_dbg_log("L3DC\n");
	for (i = 0; i < num_possible_cpus(); i++)
		swpm_dbg_log("%d,",
			     swpm_arm_pmu_get_idx((unsigned int)L3DC_EVT, i));
	swpm_dbg_log("\nINST_SPEC\n");
	for (i = 0; i < num_possible_cpus(); i++)
		swpm_dbg_log("%d,",
			     swpm_arm_pmu_get_idx((unsigned int)INST_SPEC_EVT, i));
	swpm_dbg_log("\nCYCLES\n");
	for (i = 0; i < num_possible_cpus(); i++)
		swpm_dbg_log("%d,",
			     swpm_arm_pmu_get_idx((unsigned int)CYCLES_EVT, i));
	swpm_dbg_log("\nDSU_CYCLES\n");
	swpm_dbg_log("%d,",
		     swpm_arm_pmu_get_idx((unsigned int)DSU_CYCLES_EVT, 0));
	swpm_dbg_log("\n");

	if (swpm_arm_ai_pmu_get()) {
		unsigned int pmu_num = ((unsigned int)PMU_NUM);

		swpm_dbg_log("Support extern core pmu: %d\n",
			(pmu_num - legacy_core_pmu_num - legacy_dsu_pmu_num));
		for (i = (legacy_core_pmu_num + legacy_dsu_pmu_num);
		     i < pmu_num; i++) {
			swpm_dbg_log("PMU %d\n", i);
			for (j = 0; j < num_possible_cpus(); j++)
				swpm_dbg_log("%d,",
					     swpm_arm_pmu_get_idx(i, j));
			swpm_dbg_log("\n");
		}
	}

	return p - ToUser;
}

static ssize_t swpm_arm_pmu_write(char *FromUser, size_t sz, void *priv)
{
	int enable, param;
	char cmd[8];
	int ret;

	ret = -EINVAL;

	if (!FromUser)
		goto out;

	if (sz >= MTK_SWPM_SYSFS_BUF_WRITESZ)
		goto out;

	ret = -EPERM;
	if (!kstrtouint(FromUser, 0, &enable)) {
		swpm_arm_pmu_enable_all(enable);
		ret = sz;
	} else if (sscanf(FromUser, "%7s %u", cmd, &param) == 2) {
		if (!strcmp(cmd, "ai")) {
			swpm_arm_ai_pmu_set(param);
			ret = sz;
		}
	}

out:
	return ret;
}

static const struct mtk_swpm_sysfs_op swpm_arm_pmu_fops = {
	.fs_read = swpm_arm_pmu_read,
	.fs_write = swpm_arm_pmu_write,
};
#endif

static void swpm_dbg_fs_init(void)
{
	/* mtk_swpm_sysfs_root_entry_create(); */
	mtk_swpm_sysfs_entry_func_node_add("gpu_debug"
			, 0644, &gpu_debug_fops, NULL, NULL);
	mtk_swpm_sysfs_entry_func_node_add("ltr_gpu_pmu"
			, 0600, &gpu_ltr_pmu_fops, NULL, NULL);
	mtk_swpm_sysfs_entry_func_node_add("gpu_pmu"
			, 0600, &gpu_pmu_fops, NULL, NULL);

#if IS_ENABLED(CONFIG_MTK_SWPM_PERF_ARMV8_PMU)
	mtk_swpm_sysfs_entry_func_node_add("swpm_arm_pmu"
			, 0644, &swpm_arm_pmu_fops, NULL, NULL);
	mtk_swpm_sysfs_entry_func_node_add("swpm_arm_dsu_pmu"
			, 0644, &swpm_arm_dsu_pmu_fops, NULL, NULL);
#endif
}

void swpm_dbg_common_fs_exit(void)
{
}
EXPORT_SYMBOL(swpm_dbg_common_fs_exit);

int swpm_dbg_common_fs_init(void)
{
	swpm_dbg_fs_init();

	return 0;
}
EXPORT_SYMBOL(swpm_dbg_common_fs_init);
MODULE_LICENSE("GPL");
