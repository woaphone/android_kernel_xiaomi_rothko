#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/thermal.h>

#include "conn_power_throttling.h"

static int wifi_cooling_get_max_state(struct thermal_cooling_device *cdev,
				      unsigned long *state)
{
	*state = CONN_PWR_THER_LV_5;
	return 0;
}

static int wifi_cooling_get_cur_state(struct thermal_cooling_device *cdev,
				      unsigned long *state)
{
	int level, ret;

	ret = conn_pwr_get_plat_level(CONN_PWR_PLAT_THERMAL_LEVEL, &level);
	if (ret)
		return ret;

	*state = level;
	return 0;
}

static int wifi_cooling_set_cur_state(struct thermal_cooling_device *cdev,
				      unsigned long state)
{
	if (state > CONN_PWR_THER_LV_5)
		return -EINVAL;

	return conn_pwr_set_thermal_level(state);
}

static const struct thermal_cooling_device_ops wifi_cooling_ops = {
	.get_max_state = wifi_cooling_get_max_state,
	.get_cur_state = wifi_cooling_get_cur_state,
	.set_cur_state = wifi_cooling_set_cur_state,
};

static int wifi_cooling_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct thermal_cooling_device *cdev;

	if (!dev->of_node)
		return -ENODEV;
	if (!conn_pwr_get_chip_id())
		return -EPROBE_DEFER;

	cdev = devm_thermal_of_cooling_device_register(dev, dev->of_node,
						       dev->of_node->name, NULL,
						       &wifi_cooling_ops);
	return PTR_ERR_OR_ZERO(cdev);
}

static const struct of_device_id wifi_cooling_match[] = {
	{ .compatible = "mediatek,wifi-level-cooler" },
	{ }
};

static struct platform_driver wifi_cooling_driver = {
	.probe = wifi_cooling_probe,
	.driver = {
		.name = "mtk-wifi-cooler",
		.of_match_table = wifi_cooling_match,
	},
};
builtin_platform_driver(wifi_cooling_driver);
