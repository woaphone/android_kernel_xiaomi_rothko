// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi Launch Boost (/dev/iorap_dev) compatibility driver for Linux 6.18.
 *
 * Verified against /system_ext/bin/iorapd on rothko:
 *   - Opens /dev/iorap_dev O_RDWR (u:object_r:lb_device:s0, system:system).
 *   - Queries driver version via LB_GET_VERSION (_IOR('L', 0x14, u32) =
 *     0x80044c14), selecting LbReadaheadV3 when major >= 3 (0x00030000).
 *   - Queries preread buffer size via LB_GET_PREREAD_SIZE (0xc1084c07) and
 *     reads preread entries via LB_GET_PREREAD_INFO (0xc1084c08).
 *   - Returning -ENODATA on LB_GET_PREREAD_SIZE triggers the normal "no preread
 *     info" skip path in iorapd so the daemon stays alive and responsive to
 *     IorapForwardingService without crashing or looping.
 */

#define pr_fmt(fmt) "xiaomi-iorap: " fmt

#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#define LB_IOC_MAGIC		'L'
#define LB_DRIVER_VERSION_V3	0x00030000U
#define LB_PREREAD_HDR_SIZE	264U

struct lb_preread_hdr {
	u8 raw[LB_PREREAD_HDR_SIZE];
};

#define LB_GET_PREREAD_SIZE	_IOWR(LB_IOC_MAGIC, 0x07, struct lb_preread_hdr)
#define LB_GET_PREREAD_INFO	_IOWR(LB_IOC_MAGIC, 0x08, struct lb_preread_hdr)
#define LB_GET_VERSION		_IOR(LB_IOC_MAGIC, 0x14, u32)

static atomic_t iorap_open_count = ATOMIC_INIT(0);

static int iorap_open(struct inode *inode, struct file *filp)
{
	atomic_inc(&iorap_open_count);
	return 0;
}

static int iorap_release(struct inode *inode, struct file *filp)
{
	atomic_dec_if_positive(&iorap_open_count);
	return 0;
}

static ssize_t iorap_read(struct file *filp, char __user *buf,
			  size_t count, loff_t *ppos)
{
	return 0;
}

static ssize_t iorap_write(struct file *filp, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	u8 kbuf[64];
	size_t to_copy;

	if (!count)
		return 0;
	to_copy = min_t(size_t, count, sizeof(kbuf));
	if (copy_from_user(kbuf, buf, to_copy))
		return -EFAULT;
	return count;
}

static __poll_t iorap_poll(struct file *filp, struct poll_table_struct *wait)
{
	return EPOLLIN | EPOLLRDNORM | EPOLLOUT | EPOLLWRNORM;
}

static long iorap_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	switch (cmd) {
	case LB_GET_VERSION: {
		u32 ver = LB_DRIVER_VERSION_V3;

		if (!uarg)
			return -EINVAL;
		if (copy_to_user(uarg, &ver, sizeof(ver)))
			return -EFAULT;
		return 0;
	}

	case LB_GET_PREREAD_SIZE:
	case LB_GET_PREREAD_INFO: {
		struct lb_preread_hdr hdr;

		if (!uarg)
			return -EINVAL;
		if (copy_from_user(&hdr, uarg, sizeof(hdr)))
			return -EFAULT;
		/* No recorded preread profile yet; iorapd skips cleanly. */
		return -ENODATA;
	}

	default:
		return -ENOTTY;
	}
}

static const struct file_operations iorap_fops = {
	.owner		= THIS_MODULE,
	.open		= iorap_open,
	.release	= iorap_release,
	.read		= iorap_read,
	.write		= iorap_write,
	.poll		= iorap_poll,
	.unlocked_ioctl	= iorap_ioctl,
	.compat_ioctl	= iorap_ioctl,
	.llseek		= noop_llseek,
};

static struct miscdevice iorap_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "iorap_dev",
	.fops	= &iorap_fops,
	.mode	= 0660,
};

static int __init xiaomi_iorap_init(void)
{
	int ret;

	BUILD_BUG_ON(LB_GET_VERSION != 0x80044c14U);
	BUILD_BUG_ON(LB_GET_PREREAD_SIZE != 0xc1084c07U);
	BUILD_BUG_ON(LB_GET_PREREAD_INFO != 0xc1084c08U);

	ret = misc_register(&iorap_misc);

	if (ret) {
		pr_err("failed to register /dev/iorap_dev: %d\n", ret);
		return ret;
	}

	pr_info("registered /dev/iorap_dev (driver v3.0)\n");
	return 0;
}

static void __exit xiaomi_iorap_exit(void)
{
	misc_deregister(&iorap_misc);
}

module_init(xiaomi_iorap_init);
module_exit(xiaomi_iorap_exit);

MODULE_DESCRIPTION("Xiaomi Launch Boost (/dev/iorap_dev) compatibility driver");
MODULE_LICENSE("GPL");
