// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lightweight Xiaomi CN WiFi SAR antenna GPIO driver for rothko.
 * Matches DT node "wlan,xiaomi_wifi_gpio" (GPIO 109 + 30ms debounce +
 * generic netlink family "wifi_sar" / multicast group "sar_event").
 */
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/rothko_hwid.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>

#define WIFI_SAR_GENL_NAME		"wifi_sar"
#define WIFI_SAR_GENL_VERSION		1
#define WIFI_SAR_DEFAULT_DEBOUNCE_MS	30

enum wifi_sar_attrs {
	WIFI_SAR_ATTR_UNSPEC,
	WIFI_SAR_ATTR_STATUS,
	__WIFI_SAR_ATTR_MAX,
};
#define WIFI_SAR_ATTR_MAX (__WIFI_SAR_ATTR_MAX - 1)

enum wifi_sar_cmds {
	WIFI_SAR_CMD_UNSPEC,
	WIFI_SAR_CMD_GET_STATUS,
	WIFI_SAR_CMD_NOTIFY_STATUS,
};

struct rothko_wifi_gpio {
	struct device *dev;
	int gpio;
	int irq;
	u32 debounce_ms;
	struct mutex debounce_lock;
	u32 generation;
	bool pending;
	bool wake_held;
	struct delayed_work debounce_work;
};

static struct rothko_wifi_gpio *g_wifi_gpio;

static const struct nla_policy wifi_sar_policy[WIFI_SAR_ATTR_MAX + 1] = {
	[WIFI_SAR_ATTR_STATUS] = { .type = NLA_U32 },
};

static const struct genl_multicast_group wifi_sar_mcgrps[] = {
	{ .name = "sar_event" },
};

static struct genl_family wifi_sar_genl_family;

static int wifi_sar_send_status(u32 status)
{
	struct sk_buff *skb;
	void *hdr;
	int ret;

	skb = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;

	hdr = genlmsg_put(skb, 0, 0, &wifi_sar_genl_family, 0,
			  WIFI_SAR_CMD_NOTIFY_STATUS);
	if (!hdr) {
		nlmsg_free(skb);
		return -EMSGSIZE;
	}

	if (nla_put_u32(skb, WIFI_SAR_ATTR_STATUS, status)) {
		genlmsg_cancel(skb, hdr);
		nlmsg_free(skb);
		return -EMSGSIZE;
	}

	genlmsg_end(skb, hdr);
	ret = genlmsg_multicast(&wifi_sar_genl_family, skb, 0, 0, GFP_KERNEL);
	if (ret && ret != -ESRCH)
		return ret;
	return 0;
}

static int wifi_sar_get_status_cmd(struct sk_buff *skb, struct genl_info *info)
{
	struct rothko_wifi_gpio *wg = READ_ONCE(g_wifi_gpio);
	int status;

	if (!wg || !gpio_is_valid(wg->gpio))
		return -ENODEV;

	status = gpio_get_value_cansleep(wg->gpio);
	return wifi_sar_send_status((u32)status);
}

static const struct genl_ops wifi_sar_ops[] = {
	{
		.cmd = WIFI_SAR_CMD_GET_STATUS,
		.doit = wifi_sar_get_status_cmd,
	},
};

static struct genl_family wifi_sar_genl_family = {
	.name = WIFI_SAR_GENL_NAME,
	.version = WIFI_SAR_GENL_VERSION,
	.maxattr = WIFI_SAR_ATTR_MAX,
	.policy = wifi_sar_policy,
	.module = THIS_MODULE,
	.ops = wifi_sar_ops,
	.n_ops = ARRAY_SIZE(wifi_sar_ops),
	.mcgrps = wifi_sar_mcgrps,
	.n_mcgrps = ARRAY_SIZE(wifi_sar_mcgrps),
};

static void wifi_gpio_debounce_work(struct work_struct *work)
{
	struct rothko_wifi_gpio *wg = container_of(to_delayed_work(work),
						   struct rothko_wifi_gpio,
						   debounce_work);
	u32 generation;
	int val;

	mutex_lock(&wg->debounce_lock);
	/* A new IRQ may have requeued us before this invocation took the lock. */
	if (!wg->pending || delayed_work_pending(&wg->debounce_work)) {
		mutex_unlock(&wg->debounce_lock);
		return;
	}
	generation = wg->generation;
	wg->pending = false;
	mutex_unlock(&wg->debounce_lock);

	val = gpio_get_value_cansleep(wg->gpio);
	(void)wifi_sar_send_status((u32)val);

	mutex_lock(&wg->debounce_lock);
	if (generation == wg->generation && !wg->pending && wg->wake_held) {
		pm_relax(wg->dev);
		wg->wake_held = false;
	}
	mutex_unlock(&wg->debounce_lock);
}

static irqreturn_t wifi_gpio_irq_thread(int irq, void *data)
{
	struct rothko_wifi_gpio *wg = data;

	mutex_lock(&wg->debounce_lock);
	wg->generation++;
	wg->pending = true;
	if (!wg->wake_held) {
		pm_stay_awake(wg->dev);
		wg->wake_held = true;
	}

	mod_delayed_work(system_wq, &wg->debounce_work,
			 msecs_to_jiffies(wg->debounce_ms));
	mutex_unlock(&wg->debounce_lock);
	return IRQ_HANDLED;
}

static int rothko_wifi_gpio_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rothko_wifi_gpio *wg;
	int ret;

	wg = devm_kzalloc(dev, sizeof(*wg), GFP_KERNEL);
	if (!wg)
		return -ENOMEM;

	wg->dev = dev;
	if (of_property_read_u32(dev->of_node, "debounce-time", &wg->debounce_ms))
		wg->debounce_ms = WIFI_SAR_DEFAULT_DEBOUNCE_MS;

	wg->gpio = of_get_named_gpio(dev->of_node, "status-gpio", 0);
	if (!gpio_is_valid(wg->gpio)) {
		dev_err(dev, "failed to get status-gpio (%d)\n", wg->gpio);
		return -EINVAL;
	}

	ret = devm_gpio_request_one(dev, wg->gpio, GPIOF_IN, "status-gpio");
	if (ret) {
		dev_err(dev, "request gpio %d failed: %d\n", wg->gpio, ret);
		return ret;
	}

	wg->irq = gpio_to_irq(wg->gpio);
	if (wg->irq < 0) {
		dev_err(dev, "gpio_to_irq(%d) failed: %d\n", wg->gpio, wg->irq);
		return wg->irq;
	}

	INIT_DELAYED_WORK(&wg->debounce_work, wifi_gpio_debounce_work);
	mutex_init(&wg->debounce_lock);

	ret = devm_request_threaded_irq(dev, wg->irq, NULL, wifi_gpio_irq_thread,
					IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
					IRQF_ONESHOT | IRQF_NO_AUTOEN, "xiaomi_wifi_gpio", wg);
	if (ret) {
		dev_err(dev, "failed to request irq %d: %d\n", wg->irq, ret);
		return ret;
	}

	device_set_wakeup_capable(dev, true);
	ret = device_wakeup_enable(dev);
	if (!ret) {
		ret = dev_pm_set_wake_irq(dev, wg->irq);
		if (ret)
			dev_warn(dev, "failed to set wake irq %d: %d\n", wg->irq, ret);
	}

	platform_set_drvdata(pdev, wg);
	WRITE_ONCE(g_wifi_gpio, wg);
	enable_irq(wg->irq);
	dev_info(dev, "xiaomi_wifi_gpio probed (gpio=%d irq=%d debounce=%ums)\n",
		 wg->gpio, wg->irq, wg->debounce_ms);
	return 0;
}

static void rothko_wifi_gpio_remove(struct platform_device *pdev)
{
	struct rothko_wifi_gpio *wg = platform_get_drvdata(pdev);

	WRITE_ONCE(g_wifi_gpio, NULL);
	disable_irq(wg->irq);
	cancel_delayed_work_sync(&wg->debounce_work);
	mutex_lock(&wg->debounce_lock);
	wg->pending = false;
	if (wg->wake_held) {
		pm_relax(&pdev->dev);
		wg->wake_held = false;
	}
	mutex_unlock(&wg->debounce_lock);
	dev_pm_clear_wake_irq(&pdev->dev);
	device_wakeup_disable(&pdev->dev);
	device_set_wakeup_capable(&pdev->dev, false);
}

static const struct of_device_id rothko_wifi_gpio_of_match[] = {
	{ .compatible = "wlan,xiaomi_wifi_gpio" },
	{ }
};
MODULE_DEVICE_TABLE(of, rothko_wifi_gpio_of_match);

static struct platform_driver rothko_wifi_gpio_driver = {
	.probe = rothko_wifi_gpio_probe,
	.remove = rothko_wifi_gpio_remove,
	.driver = {
		.name = "xiaomi_wifi_gpio",
		.of_match_table = rothko_wifi_gpio_of_match,
	},
};

static bool wifi_gpio_registered;

static int __init rothko_wifi_gpio_init(void)
{
	int ret;

	/* Stock driver is CN-only (hw_country == 0). */
	if (get_hw_country_version() != 0)
		return 0;

	ret = genl_register_family(&wifi_sar_genl_family);
	if (ret)
		return ret;

	ret = platform_driver_register(&rothko_wifi_gpio_driver);
	if (ret) {
		genl_unregister_family(&wifi_sar_genl_family);
		return ret;
	}

	wifi_gpio_registered = true;
	return 0;
}

static void __exit rothko_wifi_gpio_exit(void)
{
	if (!wifi_gpio_registered)
		return;
	platform_driver_unregister(&rothko_wifi_gpio_driver);
	genl_unregister_family(&wifi_sar_genl_family);
	wifi_gpio_registered = false;
}

late_initcall(rothko_wifi_gpio_init);
module_exit(rothko_wifi_gpio_exit);

MODULE_DESCRIPTION("Xiaomi WiFi SAR GPIO netlink driver");
MODULE_LICENSE("GPL");
