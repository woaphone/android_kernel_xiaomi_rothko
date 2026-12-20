// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lightweight Xiaomi SIM tray status driver for Redmi K70 Ultra (rothko).
 * Matches DT node "xiaomi,simtray-status" and exposes the read-only "status"
 * sysfs attribute reflecting "status-gpio".
 */
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>

struct rothko_simtray {
	struct device *dev;
	struct gpio_desc *status_gpiod;
	int status_gpio;
};

static ssize_t status_show(struct device *dev,
			   struct device_attribute *attr, char *buf)
{
	struct rothko_simtray *st = dev_get_drvdata(dev);
	int val;

	if (st->status_gpiod)
		val = gpiod_get_raw_value_cansleep(st->status_gpiod);
	else
		val = gpio_get_value_cansleep(st->status_gpio);

	return sysfs_emit(buf, "%d\n", val);
}
static DEVICE_ATTR_RO(status);

static struct attribute *rothko_simtray_attrs[] = {
	&dev_attr_status.attr,
	NULL,
};
ATTRIBUTE_GROUPS(rothko_simtray);

static int rothko_simtray_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rothko_simtray *st;

	st = devm_kzalloc(dev, sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;

	st->dev = dev;
	st->status_gpio = -EINVAL;
	st->status_gpiod = devm_gpiod_get_optional(dev, "status", GPIOD_ASIS);
	if (IS_ERR(st->status_gpiod))
		return dev_err_probe(dev, PTR_ERR(st->status_gpiod),
				     "failed to acquire status-gpio\n");

	if (!st->status_gpiod) {
		st->status_gpio = of_get_named_gpio(dev->of_node, "status-gpio", 0);
		if (!gpio_is_valid(st->status_gpio)) {
			dev_err(dev, "missing valid status-gpio\n");
			return -EINVAL;
		}
	}

	platform_set_drvdata(pdev, st);
	return 0;
}

static const struct of_device_id rothko_simtray_of_match[] = {
	{ .compatible = "xiaomi,simtray-status" },
	{ }
};
MODULE_DEVICE_TABLE(of, rothko_simtray_of_match);

static struct platform_driver rothko_simtray_driver = {
	.probe = rothko_simtray_probe,
	.driver = {
		.name = "simtray-status",
		.of_match_table = rothko_simtray_of_match,
		.dev_groups = rothko_simtray_groups,
	},
};
module_platform_driver(rothko_simtray_driver);

MODULE_DESCRIPTION("Xiaomi SIM tray status driver");
MODULE_LICENSE("GPL");
