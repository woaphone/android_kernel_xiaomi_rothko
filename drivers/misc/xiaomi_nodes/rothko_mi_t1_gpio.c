// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lightweight Xiaomi Surge T1 antenna switch GPIO driver for rothko.
 * Matches DT node "mdm,mi_t1_chip", selects pinctrl "t1_gpio_vc_all", and
 * provides sysfs ant4_vc1..3, /proc/modem_t1_gpio_ctrl, and /dev/mi_t1_chip.
 */
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

#define MI_T1_GPIO_COUNT 3

#define MI_T1_IOCTL_MAGIC		'y'
#define MI_T1_IOCTL_GPIO_ANT4_VC1_SET	_IOWR(MI_T1_IOCTL_MAGIC, 0, int)
#define MI_T1_IOCTL_GPIO_ANT4_VC2_SET	_IOWR(MI_T1_IOCTL_MAGIC, 1, int)
#define MI_T1_IOCTL_GPIO_ANT4_VC3_SET	_IOWR(MI_T1_IOCTL_MAGIC, 2, int)
#define MI_T1_IOCTL_GPIO_ANT4_VC1_GET	_IOWR(MI_T1_IOCTL_MAGIC, 3, int)
#define MI_T1_IOCTL_GPIO_ANT4_VC2_GET	_IOWR(MI_T1_IOCTL_MAGIC, 4, int)
#define MI_T1_IOCTL_GPIO_ANT4_VC3_GET	_IOWR(MI_T1_IOCTL_MAGIC, 5, int)

static const char * const mi_t1_gpio_names[MI_T1_GPIO_COUNT] = {
	"t1_ant4_vc1",
	"t1_ant4_vc2",
	"t1_ant4_vc3",
};

struct rothko_mi_t1 {
	struct device *dev;
	struct mutex lock;
	struct pinctrl *pinctrl;
	struct pinctrl_state *vc_all;
	struct miscdevice miscdev;
	struct proc_dir_entry *proc_entry;
	int gpios[MI_T1_GPIO_COUNT];
};

static int mi_t1_get_gpio(struct rothko_mi_t1 *t1, unsigned int idx)
{
	int val;

	if (idx >= MI_T1_GPIO_COUNT || !gpio_is_valid(t1->gpios[idx]))
		return -EINVAL;

	mutex_lock(&t1->lock);
	val = gpio_get_value_cansleep(t1->gpios[idx]);
	mutex_unlock(&t1->lock);
	return val;
}

static int mi_t1_set_gpio(struct rothko_mi_t1 *t1, unsigned int idx, int val)
{
	if (idx >= MI_T1_GPIO_COUNT || !gpio_is_valid(t1->gpios[idx]))
		return -EINVAL;

	mutex_lock(&t1->lock);
	gpio_set_value_cansleep(t1->gpios[idx], !!val);
	mutex_unlock(&t1->lock);
	return 0;
}

static ssize_t mi_t1_attr_show(struct device *dev, unsigned int idx, char *buf)
{
	struct rothko_mi_t1 *t1 = dev_get_drvdata(dev);
	int val = mi_t1_get_gpio(t1, idx);

	if (val < 0)
		return val;
	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t mi_t1_attr_store(struct device *dev, unsigned int idx,
				const char *buf, size_t count)
{
	struct rothko_mi_t1 *t1 = dev_get_drvdata(dev);
	int val, ret;

	if (!count)
		return -EINVAL;
	if (buf[0] == '0')
		val = 0;
	else if (buf[0] == '1')
		val = 1;
	else
		return -EINVAL;

	ret = mi_t1_set_gpio(t1, idx, val);
	return ret ? ret : count;
}

static ssize_t ant4_vc1_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	return mi_t1_attr_show(dev, 0, buf);
}

static ssize_t ant4_vc1_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return mi_t1_attr_store(dev, 0, buf, count);
}
static DEVICE_ATTR_RW(ant4_vc1);

static ssize_t ant4_vc2_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	return mi_t1_attr_show(dev, 1, buf);
}

static ssize_t ant4_vc2_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return mi_t1_attr_store(dev, 1, buf, count);
}
static DEVICE_ATTR_RW(ant4_vc2);

static ssize_t ant4_vc3_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	return mi_t1_attr_show(dev, 2, buf);
}

static ssize_t ant4_vc3_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return mi_t1_attr_store(dev, 2, buf, count);
}
static DEVICE_ATTR_RW(ant4_vc3);

static struct attribute *rothko_mi_t1_attrs[] = {
	&dev_attr_ant4_vc1.attr,
	&dev_attr_ant4_vc2.attr,
	&dev_attr_ant4_vc3.attr,
	NULL,
};
ATTRIBUTE_GROUPS(rothko_mi_t1);

static int mi_t1_proc_show(struct seq_file *m, void *v)
{
	struct rothko_mi_t1 *t1 = m->private;
	int i;

	seq_printf(m, "GPIO cout=%d : \n", MI_T1_GPIO_COUNT);
	for (i = 0; i < MI_T1_GPIO_COUNT; i++) {
		int val = mi_t1_get_gpio(t1, i);

		seq_printf(m, "GPIO%d state=%d \n", i, val);
	}
	return 0;
}

static int mi_t1_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, mi_t1_proc_show, pde_data(inode));
}

static ssize_t mi_t1_proc_write(struct file *file, const char __user *ubuf,
				size_t count, loff_t *ppos)
{
	struct rothko_mi_t1 *t1 = pde_data(file_inode(file));
	char kbuf[MI_T1_GPIO_COUNT];
	size_t n = min_t(size_t, count, sizeof(kbuf));
	size_t i;

	if (!count)
		return 0;
	if (copy_from_user(kbuf, ubuf, n))
		return -EFAULT;

	for (i = 0; i < n; i++) {
		if (kbuf[i] == '0' || kbuf[i] == 0)
			mi_t1_set_gpio(t1, i, 0);
		else if (kbuf[i] == '1' || kbuf[i] == 1)
			mi_t1_set_gpio(t1, i, 1);
	}
	return count;
}

static const struct proc_ops mi_t1_proc_ops = {
	.proc_open	= mi_t1_proc_open,
	.proc_read	= seq_read,
	.proc_write	= mi_t1_proc_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static long mi_t1_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct rothko_mi_t1 *t1 = container_of(file->private_data,
					       struct rothko_mi_t1, miscdev);
	int __user *argp = (int __user *)arg;
	int val, idx;

	switch (cmd) {
	case MI_T1_IOCTL_GPIO_ANT4_VC1_SET:
		idx = 0;
		goto do_set;
	case MI_T1_IOCTL_GPIO_ANT4_VC2_SET:
		idx = 1;
		goto do_set;
	case MI_T1_IOCTL_GPIO_ANT4_VC3_SET:
		idx = 2;
do_set:
		if (get_user(val, argp))
			return -EFAULT;
		return mi_t1_set_gpio(t1, idx, val);
	case MI_T1_IOCTL_GPIO_ANT4_VC1_GET:
		idx = 0;
		goto do_get;
	case MI_T1_IOCTL_GPIO_ANT4_VC2_GET:
		idx = 1;
		goto do_get;
	case MI_T1_IOCTL_GPIO_ANT4_VC3_GET:
		idx = 2;
do_get:
		val = mi_t1_get_gpio(t1, idx);
		if (val < 0)
			return val;
		return put_user(val, argp) ? -EFAULT : 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations mi_t1_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= mi_t1_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= compat_ptr_ioctl,
#endif
};

static int rothko_mi_t1_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rothko_mi_t1 *t1;
	int i, ret;

	t1 = devm_kzalloc(dev, sizeof(*t1), GFP_KERNEL);
	if (!t1)
		return -ENOMEM;

	t1->dev = dev;
	mutex_init(&t1->lock);

	t1->pinctrl = devm_pinctrl_get(dev);
	if (!IS_ERR(t1->pinctrl)) {
		t1->vc_all = pinctrl_lookup_state(t1->pinctrl, "t1_gpio_vc_all");
		if (!IS_ERR(t1->vc_all)) {
			ret = pinctrl_select_state(t1->pinctrl, t1->vc_all);
			if (ret)
				dev_warn(dev, "select t1_gpio_vc_all failed: %d\n", ret);
		} else {
			t1->vc_all = NULL;
		}
	} else {
		t1->pinctrl = NULL;
	}

	for (i = 0; i < MI_T1_GPIO_COUNT; i++) {
		int gpio = of_get_named_gpio(dev->of_node, mi_t1_gpio_names[i], 0);

		t1->gpios[i] = -EINVAL;
		if (!gpio_is_valid(gpio)) {
			dev_warn(dev, "missing gpio %s\n", mi_t1_gpio_names[i]);
			continue;
		}
		ret = devm_gpio_request_one(dev, gpio, GPIOF_OUT_INIT_LOW,
					    mi_t1_gpio_names[i]);
		if (ret) {
			dev_warn(dev, "request gpio %s (%d) failed: %d\n",
				 mi_t1_gpio_names[i], gpio, ret);
			continue;
		}
		t1->gpios[i] = gpio;
	}

	t1->miscdev.minor = MISC_DYNAMIC_MINOR;
	t1->miscdev.name = "mi_t1_chip";
	t1->miscdev.fops = &mi_t1_fops;
	t1->miscdev.parent = dev;
	ret = misc_register(&t1->miscdev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register /dev/mi_t1_chip\n");

	t1->proc_entry = proc_create_data("modem_t1_gpio_ctrl", 0660, NULL,
					  &mi_t1_proc_ops, t1);
	if (!t1->proc_entry)
		dev_warn(dev, "failed to create /proc/modem_t1_gpio_ctrl\n");

	platform_set_drvdata(pdev, t1);
	return 0;
}

static void rothko_mi_t1_remove(struct platform_device *pdev)
{
	struct rothko_mi_t1 *t1 = platform_get_drvdata(pdev);

	if (t1->proc_entry)
		proc_remove(t1->proc_entry);
	misc_deregister(&t1->miscdev);
}

static const struct of_device_id rothko_mi_t1_of_match[] = {
	{ .compatible = "mdm,mi_t1_chip" },
	{ }
};
MODULE_DEVICE_TABLE(of, rothko_mi_t1_of_match);

static struct platform_driver rothko_mi_t1_driver = {
	.probe = rothko_mi_t1_probe,
	.remove = rothko_mi_t1_remove,
	.driver = {
		.name = "gpio_mi_t1",
		.of_match_table = rothko_mi_t1_of_match,
		.dev_groups = rothko_mi_t1_groups,
	},
};
module_platform_driver(rothko_mi_t1_driver);

MODULE_DESCRIPTION("Xiaomi Surge T1 antenna switch GPIO driver");
MODULE_LICENSE("GPL");
