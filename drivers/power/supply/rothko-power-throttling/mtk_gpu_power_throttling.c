// SPDX-License-Identifier: GPL-2.0-only
/*
 * MTK GPU low-battery / over-current frequency throttling consumer
 * for rothko 6.18 (matches stock mtk_gpu_power_throttling.ko ABI).
 */

#include <linux/errno.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/types.h>

#include <mtk_gpufreq.h>

#include "mtk_low_battery_throttling.h"
#include "mtk_battery_oc_throttling.h"

#define GPU_THROTTLE_MAX_LEVEL	5
#define GPU_FREQ_UNLIMITED	0x7fffffffU

struct mtk_gpu_throttle {
	struct device *dev;
	struct mutex lock;
	int lbat_max_level;
	int oc_max_level;
	u32 lbat_freq[GPU_THROTTLE_MAX_LEVEL];
	u32 oc_freq[GPU_THROTTLE_MAX_LEVEL];
};

static int gpu_throttle_parse_levels(struct device *dev, struct device_node *np,
				     const char *max_prop, const char *freq_prop,
				     u32 *table)
{
	u32 max_level = 0;
	int ret;

	if (of_property_read_u32(np, max_prop, &max_level))
		return 0;
	if (max_level > GPU_THROTTLE_MAX_LEVEL)
		max_level = GPU_THROTTLE_MAX_LEVEL;
	if (!max_level)
		return 0;

	ret = of_property_read_u32_array(np, freq_prop, table, max_level);
	if (ret) {
		dev_err(dev, "failed to read %s: %d\n", freq_prop, ret);
		return 0;
	}
	return (int)max_level;
}

static void gpu_throttle_set(struct mtk_gpu_throttle *priv,
			     enum gpuppm_limiter limiter,
			     const u32 *freqs, int max_level, int level)
{
	int ceiling = GPUPPM_RESET_IDX;
	int ret;

	if (level > 0 && level <= max_level) {
		u32 freq = freqs[level - 1];

		if (freq && freq != GPU_FREQ_UNLIMITED)
			ceiling = (int)freq;
	}

	mutex_lock(&priv->lock);
	ret = gpufreq_set_limit(TARGET_DEFAULT, limiter, ceiling,
				GPUPPM_KEEP_IDX);
	if (ret)
		dev_err(priv->dev, "gpufreq_set_limit(limiter=%d, ceiling=%d) failed: %d\n",
			limiter, ceiling, ret);
	mutex_unlock(&priv->lock);
}

static void gpu_lbat_notify(enum LOW_BATTERY_LEVEL_TAG tag, void *data)
{
	struct mtk_gpu_throttle *priv = data;

	if (!priv)
		return;
	gpu_throttle_set(priv, LIMIT_LOW_BATT, priv->lbat_freq,
			 priv->lbat_max_level, (int)tag);
}

static void gpu_oc_notify(enum BATTERY_OC_LEVEL_TAG tag, void *data)
{
	struct mtk_gpu_throttle *priv = data;

	if (!priv)
		return;
	gpu_throttle_set(priv, LIMIT_BATT_OC, priv->oc_freq,
			 priv->oc_max_level, (int)tag);
}

static int mtk_gpu_power_throttling_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct mtk_gpu_throttle *priv;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->dev = dev;
	mutex_init(&priv->lock);

	priv->lbat_max_level = gpu_throttle_parse_levels(dev, np,
		"lbat-max-level", "lbat-limit-freq", priv->lbat_freq);
	priv->oc_max_level = gpu_throttle_parse_levels(dev, np,
		"oc-max-level", "oc-limit-freq", priv->oc_freq);

	if (priv->lbat_max_level > 0) {
		ret = register_low_battery_notify(gpu_lbat_notify,
						  LOW_BATTERY_PRIO_GPU, priv);
		if (ret < 0)
			dev_warn(dev, "register_low_battery_notify failed: %d\n", ret);
	}
	if (priv->oc_max_level > 0)
		register_battery_oc_notify(gpu_oc_notify,
					   BATTERY_OC_PRIO_GPU, priv);

	platform_set_drvdata(pdev, priv);
	dev_info(dev, "gpu power throttling ready (lbat=%d oc=%d)\n",
		 priv->lbat_max_level, priv->oc_max_level);
	return 0;
}

static void mtk_gpu_power_throttling_remove(struct platform_device *pdev)
{
	struct mtk_gpu_throttle *priv = platform_get_drvdata(pdev);

	if (!priv)
		return;
	mutex_lock(&priv->lock);
	gpufreq_set_limit(TARGET_DEFAULT, LIMIT_LOW_BATT, GPUPPM_RESET_IDX,
			  GPUPPM_KEEP_IDX);
	gpufreq_set_limit(TARGET_DEFAULT, LIMIT_BATT_OC, GPUPPM_RESET_IDX,
			  GPUPPM_KEEP_IDX);
	mutex_unlock(&priv->lock);
}

static const struct of_device_id mtk_gpu_power_throttling_of_match[] = {
	{ .compatible = "mediatek,gpu-power-throttling" },
	{ },
};
MODULE_DEVICE_TABLE(of, mtk_gpu_power_throttling_of_match);

static struct platform_driver mtk_gpu_power_throttling_driver = {
	.probe = mtk_gpu_power_throttling_probe,
	.remove = mtk_gpu_power_throttling_remove,
	.driver = {
		.name = "mtk_gpu_power_throttling",
		.of_match_table = mtk_gpu_power_throttling_of_match,
	},
};

module_platform_driver(mtk_gpu_power_throttling_driver);

MODULE_DESCRIPTION("MediaTek GPU power throttling driver");
MODULE_LICENSE("GPL");
