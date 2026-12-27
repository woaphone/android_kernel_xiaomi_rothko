// SPDX-License-Identifier: GPL-2.0
#include <linux/clk.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>

static int mt6989_clk_bringup_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_bulk_data *clks;
	int count;

	/* Firmware users such as the modem have no individual CCF votes. */
	count = devm_clk_bulk_get_all_enabled(dev, &clks);
	if (count < 0)
		return dev_err_probe(dev, count, "failed to enable bring-up clocks\n");
	if (!count)
		return dev_err_probe(dev, -EINVAL, "missing bring-up clocks\n");

	dev_info(dev, "enabled %d bring-up clocks\n", count);
	return 0;
}

static const struct of_device_id mt6989_clk_bringup_match[] = {
	{ .compatible = "mediatek,clk-bring-up" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6989_clk_bringup_match);

static struct platform_driver mt6989_clk_bringup_driver = {
	.probe = mt6989_clk_bringup_probe,
	.driver = {
		.name = "bring_up",
		.of_match_table = mt6989_clk_bringup_match,
	},
};
module_platform_driver(mt6989_clk_bringup_driver);

MODULE_DESCRIPTION("MediaTek MT6989 firmware clock consumer");
MODULE_LICENSE("GPL");
