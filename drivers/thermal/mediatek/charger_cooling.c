// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: MT6989 charger cooling device adapted for rothko 6.18 by woaphone.
 */
/* Copyright (c) 2020 MediaTek Inc. */

#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include "../../power/supply/rothko_pd_cp.h"
#include <linux/rothko_hwid.h>

struct charger_cooling {
	struct power_supply *psy;
	struct mutex lock;
	struct notifier_block mode_nb;
	unsigned long state;
	bool last_fast;
};

/* Stock MT6375 charger cooling table (default mode 0) vs fast mode (mode 1). */
static const int charger_limits_stock_ua[] = {
	-1, 5200000, 4600000, 4200000, 3800000, 3400000, 3000000, 2600000,
	2200000, 1800000, 1400000, 1000000, 700000, 500000, 0,
};

static const int charger_limits_fast_ua[] = {
	-1, 22500000, 19000000, 16000000, 13000000, 11000000, 9000000, 7500000,
	6000000, 5000000, 4000000, 3000000, 2200000, 1500000, 0,
};

#define CHARGER_LIMITS_COUNT ARRAY_SIZE(charger_limits_stock_ua)

static int charger_cooling_apply(struct charger_cooling *cooler, unsigned long state)
{
	bool fast = rothko_fastchg_mode_enabled();
	const int *table = fast ? charger_limits_fast_ua : charger_limits_stock_ua;
	const union power_supply_propval val = { .intval = table[state] };
	int ret;

	if (cooler->state == state && cooler->last_fast == fast)
		return 0;

	ret = power_supply_set_property(cooler->psy,
					POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX, &val);
	if (ret)
		return ret;

	WRITE_ONCE(cooler->state, state);
	cooler->last_fast = fast;
	power_supply_changed(cooler->psy);
	return 0;
}

static int charger_cooling_max(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = CHARGER_LIMITS_COUNT - 1;
	return 0;
}

static int charger_cooling_get(struct thermal_cooling_device *cdev, unsigned long *state)
{
	struct charger_cooling *cooler = cdev->devdata;

	*state = READ_ONCE(cooler->state);
	return 0;
}

static int charger_cooling_set(struct thermal_cooling_device *cdev, unsigned long state)
{
	struct charger_cooling *cooler = cdev->devdata;

	if (state >= CHARGER_LIMITS_COUNT)
		return -EINVAL;
	guard(mutex)(&cooler->lock);
	return charger_cooling_apply(cooler, state);
}

#ifdef CONFIG_ROTHKO_SC858X
extern struct blocking_notifier_head rothko_fastchg_notifier;

static int charger_cooling_mode_changed(struct notifier_block *nb, unsigned long mode, void *data)
{
	struct charger_cooling *cooler = container_of(nb, struct charger_cooling, mode_nb);

	guard(mutex)(&cooler->lock);
	return notifier_from_errno(charger_cooling_apply(cooler, cooler->state));
}

static void charger_cooling_unregister_notifier(void *data)
{
	blocking_notifier_chain_unregister(&rothko_fastchg_notifier, data);
}
#endif

static const struct thermal_cooling_device_ops charger_cooling_ops = {
	.get_max_state = charger_cooling_max,
	.get_cur_state = charger_cooling_get,
	.set_cur_state = charger_cooling_set,
};

static void charger_cooling_release(void *data)
{
	struct charger_cooling *cooler = data;
	int ret = charger_cooling_apply(cooler, 0);

	if (ret)
		dev_warn(&cooler->psy->dev, "failed to release charger cooling limit: %d\n", ret);
	power_supply_put(cooler->psy);
}

static int charger_cooling_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct charger_cooling *cooler;
	struct thermal_cooling_device *cdev;
	struct device *supplier;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko chg_cool: danshiwozhendeshishikekedouzaixiangni\n");
		}
	}
	cooler = devm_kzalloc(dev, sizeof(*cooler), GFP_KERNEL);
	if (!cooler)
		return -ENOMEM;

	cooler->psy = power_supply_get_by_name("mtk-master-charger");
	if (!cooler->psy)
		return dev_err_probe(dev, -EPROBE_DEFER, "waiting for charger manager\n");
	ret = devm_add_action_or_reset(dev, charger_cooling_release, cooler);
	if (ret)
		return ret;

	supplier = cooler->psy->dev.parent;
	ret = -EPROBE_DEFER;
	if (device_trylock(supplier)) {
		if (device_is_bound(supplier))
			ret = device_link_add(dev, supplier, DL_FLAG_AUTOREMOVE_CONSUMER) ?
				0 : -EINVAL;
		device_unlock(supplier);
	}
	if (ret)
		return dev_err_probe(dev, ret, "linking to charger manager\n");
	if (!cooler->psy->desc->set_property || !cooler->psy->desc->property_is_writeable ||
	    cooler->psy->desc->property_is_writeable(cooler->psy,
						POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX) <= 0)
		return dev_err_probe(dev, -EOPNOTSUPP, "charger has no thermal current limit\n");

	mutex_init(&cooler->lock);
#ifdef CONFIG_ROTHKO_SC858X
	cooler->mode_nb.notifier_call = charger_cooling_mode_changed;
	ret = blocking_notifier_chain_register(&rothko_fastchg_notifier, &cooler->mode_nb);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, charger_cooling_unregister_notifier, &cooler->mode_nb);
	if (ret)
		return ret;
#endif
	cdev = devm_thermal_of_cooling_device_register(dev, dev->of_node,
						       dev->of_node->name, cooler,
						       &charger_cooling_ops);
	return PTR_ERR_OR_ZERO(cdev);
}

static const struct of_device_id charger_cooling_of_match[] = {
	{ .compatible = "mediatek,mt6375-charger-cooler" },
	{ }
};
MODULE_DEVICE_TABLE(of, charger_cooling_of_match);

static struct platform_driver charger_cooling_driver = {
	.probe = charger_cooling_probe,
	.driver = {
		.name = "mtk-charger-cooling",
		.of_match_table = charger_cooling_of_match,
	},
};
module_platform_driver(charger_cooling_driver);

MODULE_SOFTDEP("pre: mt6375_charger mtk_charger");
MODULE_AUTHOR("Henry Huang <henry.huang@mediatek.com>");
MODULE_DESCRIPTION("MediaTek MT6375 charger cooling driver");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
