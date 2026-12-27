// SPDX-License-Identifier: GPL-2.0-only
/*
 * MTK CPU low-battery / over-current frequency throttling consumer
 * for rothko 6.18 (matches stock mtk_cpu_power_throttling.ko ABI).
 */

#include <linux/cpufreq.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/types.h>

#include "mtk_low_battery_throttling.h"
#include "mtk_battery_oc_throttling.h"

#define CPU_THROTTLE_CLUSTERS	3
#define CPU_THROTTLE_MAX_LEVEL	5

struct cpu_cluster_throttle {
	struct cpufreq_policy *policy;
	struct freq_qos_request lbat_req;
	struct freq_qos_request oc_req;
	bool lbat_added;
	bool oc_added;
};

struct mtk_cpu_throttle {
	struct device *dev;
	struct mutex lock;
	struct cpu_cluster_throttle cluster[CPU_THROTTLE_CLUSTERS];
	int lbat_max_level;
	int oc_max_level;
	u32 lbat_freq[CPU_THROTTLE_MAX_LEVEL][CPU_THROTTLE_CLUSTERS];
	u32 oc_freq[CPU_THROTTLE_MAX_LEVEL][CPU_THROTTLE_CLUSTERS];
};

static const unsigned int cluster_start_cpu[CPU_THROTTLE_CLUSTERS] = { 0, 4, 7 };

static s32 cpu_throttle_qos_value(struct cpufreq_policy *policy, u32 freq_khz)
{
	if (!freq_khz || freq_khz >= policy->cpuinfo.max_freq)
		return FREQ_QOS_MAX_DEFAULT_VALUE;
	return (s32)freq_khz;
}

static void cpu_lbat_notify(enum LOW_BATTERY_LEVEL_TAG tag, void *data)
{
	struct mtk_cpu_throttle *priv = data;
	int level = (int)tag;
	int i;

	if (!priv)
		return;

	mutex_lock(&priv->lock);
	for (i = 0; i < CPU_THROTTLE_CLUSTERS; i++) {
		struct cpu_cluster_throttle *c = &priv->cluster[i];
		s32 qos = FREQ_QOS_MAX_DEFAULT_VALUE;

		if (!c->lbat_added || !c->policy)
			continue;
		if (level > 0 && level <= priv->lbat_max_level)
			qos = cpu_throttle_qos_value(c->policy,
						     priv->lbat_freq[level - 1][i]);
		freq_qos_update_request(&c->lbat_req, qos);
	}
	mutex_unlock(&priv->lock);
}

static void cpu_oc_notify(enum BATTERY_OC_LEVEL_TAG tag, void *data)
{
	struct mtk_cpu_throttle *priv = data;
	int level = (int)tag;
	int i;

	if (!priv)
		return;

	mutex_lock(&priv->lock);
	for (i = 0; i < CPU_THROTTLE_CLUSTERS; i++) {
		struct cpu_cluster_throttle *c = &priv->cluster[i];
		s32 qos = FREQ_QOS_MAX_DEFAULT_VALUE;

		if (!c->oc_added || !c->policy)
			continue;
		if (level > 0 && level <= priv->oc_max_level)
			qos = cpu_throttle_qos_value(c->policy,
						     priv->oc_freq[level - 1][i]);
		freq_qos_update_request(&c->oc_req, qos);
	}
	mutex_unlock(&priv->lock);
}

static int cpu_throttle_parse_levels(struct mtk_cpu_throttle *priv,
				     struct device_node *np,
				     const char *max_prop,
				     const char *level_prefix,
				     u32 table[][CPU_THROTTLE_CLUSTERS])
{
	struct device *dev = priv->dev;
	u32 max_level = 0;
	int lv;

	if (of_property_read_u32(np, max_prop, &max_level))
		return 0;
	if (max_level > CPU_THROTTLE_MAX_LEVEL)
		max_level = CPU_THROTTLE_MAX_LEVEL;

	for (lv = 1; lv <= max_level; lv++) {
		char prop[64];
		int ret;

		scnprintf(prop, sizeof(prop), "%s%d", level_prefix, lv);
		ret = of_property_read_u32_array(np, prop, table[lv - 1],
						 CPU_THROTTLE_CLUSTERS);
		if (ret) {
			dev_err(dev, "failed to read %s: %d\n", prop, ret);
			return (lv == 1) ? 0 : (lv - 1);
		}
	}
	return max_level;
}

static int mtk_cpu_power_throttling_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct mtk_cpu_throttle *priv;
	int i, ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->dev = dev;
	mutex_init(&priv->lock);

	priv->lbat_max_level = cpu_throttle_parse_levels(priv, np,
		"lbat-max-level", "lbat-limit-freq-lv", priv->lbat_freq);
	priv->oc_max_level = cpu_throttle_parse_levels(priv, np,
		"oc-max-level", "oc-limit-freq-lv", priv->oc_freq);

	for (i = 0; i < CPU_THROTTLE_CLUSTERS; i++) {
		struct cpu_cluster_throttle *c = &priv->cluster[i];

		c->policy = cpufreq_cpu_get(cluster_start_cpu[i]);
		if (!c->policy) {
			ret = -EPROBE_DEFER;
			goto err_put;
		}
		ret = freq_qos_add_request(&c->policy->constraints, &c->lbat_req,
					   FREQ_QOS_MAX,
					   FREQ_QOS_MAX_DEFAULT_VALUE);
		if (ret < 0) {
			dev_err(dev, "failed to add lbat qos for cluster %d: %d\n",
				i, ret);
			cpufreq_cpu_put(c->policy);
			c->policy = NULL;
			goto err_put;
		}
		c->lbat_added = true;
		ret = freq_qos_add_request(&c->policy->constraints, &c->oc_req,
					   FREQ_QOS_MAX,
					   FREQ_QOS_MAX_DEFAULT_VALUE);
		if (ret < 0) {
			dev_err(dev, "failed to add oc qos for cluster %d: %d\n",
				i, ret);
			freq_qos_remove_request(&c->lbat_req);
			c->lbat_added = false;
			cpufreq_cpu_put(c->policy);
			c->policy = NULL;
			goto err_put;
		}
		c->oc_added = true;
	}

	if (priv->lbat_max_level > 0) {
		ret = register_low_battery_notify(cpu_lbat_notify,
						  LOW_BATTERY_PRIO_CPU_B, priv);
		if (ret < 0)
			dev_warn(dev, "register_low_battery_notify failed: %d\n", ret);
	}
	if (priv->oc_max_level > 0)
		register_battery_oc_notify(cpu_oc_notify,
					   BATTERY_OC_PRIO_CPU_B, priv);

	platform_set_drvdata(pdev, priv);
	dev_info(dev, "cpu power throttling ready (lbat=%d oc=%d)\n",
		 priv->lbat_max_level, priv->oc_max_level);
	return 0;

err_put:
	for (i--; i >= 0; i--) {
		struct cpu_cluster_throttle *c = &priv->cluster[i];

		if (c->oc_added) {
			freq_qos_remove_request(&c->oc_req);
			c->oc_added = false;
		}
		if (c->lbat_added) {
			freq_qos_remove_request(&c->lbat_req);
			c->lbat_added = false;
		}
		if (c->policy) {
			cpufreq_cpu_put(c->policy);
			c->policy = NULL;
		}
	}
	return ret;
}

static void mtk_cpu_power_throttling_remove(struct platform_device *pdev)
{
	struct mtk_cpu_throttle *priv = platform_get_drvdata(pdev);
	int i;

	for (i = 0; i < CPU_THROTTLE_CLUSTERS; i++) {
		struct cpu_cluster_throttle *c = &priv->cluster[i];

		if (c->oc_added) {
			freq_qos_remove_request(&c->oc_req);
			c->oc_added = false;
		}
		if (c->lbat_added) {
			freq_qos_remove_request(&c->lbat_req);
			c->lbat_added = false;
		}
		if (c->policy) {
			cpufreq_cpu_put(c->policy);
			c->policy = NULL;
		}
	}
}

static const struct of_device_id mtk_cpu_power_throttling_of_match[] = {
	{ .compatible = "mediatek,cpu-power-throttling" },
	{ },
};
MODULE_DEVICE_TABLE(of, mtk_cpu_power_throttling_of_match);

static struct platform_driver mtk_cpu_power_throttling_driver = {
	.probe = mtk_cpu_power_throttling_probe,
	.remove = mtk_cpu_power_throttling_remove,
	.driver = {
		.name = "mtk_cpu_power_throttling",
		.of_match_table = mtk_cpu_power_throttling_of_match,
	},
};

module_platform_driver(mtk_cpu_power_throttling_driver);

MODULE_DESCRIPTION("MediaTek CPU power throttling driver");
MODULE_LICENSE("GPL");
