// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi Metis userspace ABI compatibility driver for Linux 6.18 (rothko).
 *
 * Exposes:
 *   - /dev/metis       (u:object_r:migt_dev:s0, mode 0666)
 *   - /dev/metis_link  (u:object_r:migt_dev:s0, mode 0666)
 *   - /sys/module/metis/parameters/<attr> (version, common_persist_vip_task, etc.)
 *
 * Verified against stock rothko 6.1 metis.ko and init.mt6989.rc:
 *   - metis_ioctl dispatches on _IOC_NR(cmd) in 0x00..0x12; cases 0x07..0x0a
 *     pass an 8-byte user payload { s32 pid; u32 val; }.
 *   - metis_link_ioctl dispatches on _IOC_NR(cmd) in 0x00..0x04; case 0x00
 *     passes an 8-byte user payload { s32 pid; u32 flags; }.
 *
 * This driver intentionally omits invasive scheduler vendor hooks so the 6.18
 * scheduler remains clean and crash-free while TurboSched / HyperOS userspace
 * opens and interacts with /dev/metis and /sys/module/metis/parameters cleanly.
 */

#define pr_fmt(fmt) "xiaomi-metis: " fmt

#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#define METIS_MAX_IOCTL_COPY	256U
#define METIS_PARAM_STR_LEN	256U

struct metis_req_u64 {
	s32 pid;
	u32 val;
};

static DEFINE_MUTEX(metis_state_lock);
static struct metis_req_u64 metis_last_vip;
static struct metis_req_u64 metis_last_link;
static atomic64_t metis_ioctl_count = ATOMIC64_INIT(0);
static atomic64_t metis_link_ioctl_count = ATOMIC64_INIT(0);

/*
 * Module parameters under /sys/module/metis/parameters/attr-name.
 * Permissions must not include world-write (0002) to satisfy
 * VERIFY_OCTAL_PERMISSIONS; init.mt6989.rc adjusts modes if needed.
 */
static char metis_version[64] = "4.0";
module_param_string(version, metis_version, sizeof(metis_version), 0644);

static char common_persist_vip_task[METIS_PARAM_STR_LEN];
module_param_string(common_persist_vip_task, common_persist_vip_task,
		    sizeof(common_persist_vip_task), 0664);

static unsigned int mi_fboost_enable = 1;
module_param(mi_fboost_enable, uint, 0664);

static unsigned int mi_freq_enable = 1;
module_param(mi_freq_enable, uint, 0664);

static unsigned int mi_switch_enable = 1;
module_param(mi_switch_enable, uint, 0664);

static unsigned int in_perf_mod;
module_param(in_perf_mod, uint, 0664);

static unsigned int metis_debug;
module_param(metis_debug, uint, 0664);

static unsigned int mi_boost_duration = 50;
module_param(mi_boost_duration, uint, 0664);

static unsigned int mi_viptask_balance = 1;
module_param(mi_viptask_balance, uint, 0664);

static unsigned int vip_link_enable = 1;
module_param(vip_link_enable, uint, 0664);

static unsigned int vip_link_async_binder = 1;
module_param(vip_link_async_binder, uint, 0664);

static unsigned int mi_link_enable = 1;
module_param(mi_link_enable, uint, 0664);

static unsigned int mi_async_binder_link_enable = 1;
module_param(mi_async_binder_link_enable, uint, 0664);

static unsigned int is_break_enable;
module_param(is_break_enable, uint, 0664);

static unsigned int trace_motion_event;
module_param(trace_motion_event, uint, 0664);

static int cold_start_app_tgid;
module_param(cold_start_app_tgid, int, 0664);

static unsigned int protect_cs;
module_param(protect_cs, uint, 0664);

static unsigned int cluaff_control;
module_param(cluaff_control, uint, 0664);

static unsigned int minor_window_app;
module_param(minor_window_app, uint, 0664);

static unsigned int reset_clus_affinity_uidlist;
module_param(reset_clus_affinity_uidlist, uint, 0664);

static unsigned int reset_rebind_task;
module_param(reset_rebind_task, uint, 0664);

#define METIS_STR_PARAM(_name)						\
static char _name##_buf[METIS_PARAM_STR_LEN];				\
module_param_string(_name, _name##_buf, sizeof(_name##_buf), 0664)

METIS_STR_PARAM(mi_viptask);
METIS_STR_PARAM(set_static_vip);
METIS_STR_PARAM(add_mi_viptask_enqueue_boost);
METIS_STR_PARAM(del_mi_viptask_enqueue_boost);
METIS_STR_PARAM(add_mi_viptask_sched_priority);
METIS_STR_PARAM(del_mi_viptask_sched_priority);
METIS_STR_PARAM(add_mi_viptask_sched_lit_core);
METIS_STR_PARAM(del_mi_viptask_sched_lit_core);
METIS_STR_PARAM(add_rebind_task_lit);
METIS_STR_PARAM(add_rebind_task_mid);
METIS_STR_PARAM(add_rebind_task_big);
METIS_STR_PARAM(del_rebind_task_lit);
METIS_STR_PARAM(del_rebind_task_mid);
METIS_STR_PARAM(del_rebind_task_big);
METIS_STR_PARAM(add_lclus_affinity_uidlist);
METIS_STR_PARAM(del_lclus_affinity_uidlist);
METIS_STR_PARAM(add_mclus_affinity_uidlist);
METIS_STR_PARAM(del_mclus_affinity_uidlist);
METIS_STR_PARAM(add_bclus_affinity_uidlist);
METIS_STR_PARAM(del_bclus_affinity_uidlist);

static int metis_open(struct inode *inode, struct file *filp)
{
	return 0;
}

static int metis_release(struct inode *inode, struct file *filp)
{
	return 0;
}

static ssize_t metis_read(struct file *filp, char __user *buf,
			  size_t count, loff_t *ppos)
{
	char out[128];
	s32 vip_pid, link_pid;
	int len;

	mutex_lock(&metis_state_lock);
	vip_pid = metis_last_vip.pid;
	link_pid = metis_last_link.pid;
	mutex_unlock(&metis_state_lock);

	len = scnprintf(out, sizeof(out),
			"version=%s enabled=%u ioctl=%lld link=%lld vip=%d lpid=%d\n",
			metis_version, READ_ONCE(mi_fboost_enable),
			atomic64_read(&metis_ioctl_count),
			atomic64_read(&metis_link_ioctl_count),
			vip_pid, link_pid);
	return simple_read_from_buffer(buf, count, ppos, out, len);
}

static ssize_t metis_write(struct file *filp, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	char kbuf[METIS_MAX_IOCTL_COPY];
	size_t to_copy;

	if (!count)
		return 0;
	to_copy = min_t(size_t, count, sizeof(kbuf) - 1);
	if (copy_from_user(kbuf, buf, to_copy))
		return -EFAULT;
	kbuf[to_copy] = '\0';
	return count;
}

static __poll_t metis_poll(struct file *filp, struct poll_table_struct *wait)
{
	return EPOLLIN | EPOLLRDNORM | EPOLLOUT | EPOLLWRNORM;
}

static long metis_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;

	if (!READ_ONCE(mi_fboost_enable))
		return -EPERM;

	atomic64_inc(&metis_ioctl_count);

	switch (nr) {
	case 0x07:
	case 0x08:
	case 0x09:
	case 0x0a:
		if (uarg) {
			if (copy_from_user(&req, uarg, sizeof(req)))
				return -EFAULT;
			mutex_lock(&metis_state_lock);
			metis_last_vip = req;
			mutex_unlock(&metis_state_lock);
		}
		return 0;

	case 0x00 ... 0x06:
	case 0x0b ... 0x12:
		return 0;

	default:
		if (size > PAGE_SIZE)
			return -EINVAL;
		if ((_IOC_DIR(cmd) & _IOC_WRITE) && size > 0 &&
		    size <= METIS_MAX_IOCTL_COPY && uarg) {
			u8 tmp[METIS_MAX_IOCTL_COPY];

			if (copy_from_user(tmp, uarg, size))
				return -EFAULT;
		}
		return 0;
	}
}

static long metis_link_ioctl(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int size = _IOC_SIZE(cmd);
	struct metis_req_u64 req;

	if (!READ_ONCE(mi_fboost_enable))
		return 0;

	atomic64_inc(&metis_link_ioctl_count);

	switch (nr) {
	case 0x00:
		if (uarg) {
			if (copy_from_user(&req, uarg, sizeof(req)))
				return -EFAULT;
			mutex_lock(&metis_state_lock);
			metis_last_link = req;
			mutex_unlock(&metis_state_lock);
		}
		return 0;

	case 0x01 ... 0x04:
		return 0;

	default:
		if (size > PAGE_SIZE)
			return -EINVAL;
		if ((_IOC_DIR(cmd) & _IOC_WRITE) && size > 0 &&
		    size <= METIS_MAX_IOCTL_COPY && uarg) {
			u8 tmp[METIS_MAX_IOCTL_COPY];

			if (copy_from_user(tmp, uarg, size))
				return -EFAULT;
		}
		return 0;
	}
}

static const struct file_operations metis_fops = {
	.owner		= THIS_MODULE,
	.open		= metis_open,
	.release	= metis_release,
	.read		= metis_read,
	.write		= metis_write,
	.poll		= metis_poll,
	.unlocked_ioctl	= metis_ioctl,
	.compat_ioctl	= metis_ioctl,
	.llseek		= noop_llseek,
};

static const struct file_operations metis_link_fops = {
	.owner		= THIS_MODULE,
	.open		= metis_open,
	.release	= metis_release,
	.read		= metis_read,
	.write		= metis_write,
	.poll		= metis_poll,
	.unlocked_ioctl	= metis_link_ioctl,
	.compat_ioctl	= metis_link_ioctl,
	.llseek		= noop_llseek,
};

static struct miscdevice metis_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "metis",
	.fops	= &metis_fops,
	.mode	= 0666,
};

static struct miscdevice metis_link_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "metis_link",
	.fops	= &metis_link_fops,
	.mode	= 0666,
};

static int __init xiaomi_metis_init(void)
{
	int ret;

	ret = misc_register(&metis_misc);
	if (ret) {
		pr_err("failed to register /dev/metis: %d\n", ret);
		return ret;
	}

	ret = misc_register(&metis_link_misc);
	if (ret) {
		pr_err("failed to register /dev/metis_link: %d\n", ret);
		misc_deregister(&metis_misc);
		return ret;
	}

	pr_info("registered /dev/metis and /dev/metis_link (version %s)\n",
		metis_version);
	return 0;
}

static void __exit xiaomi_metis_exit(void)
{
	misc_deregister(&metis_link_misc);
	misc_deregister(&metis_misc);
}

module_init(xiaomi_metis_init);
module_exit(xiaomi_metis_exit);

MODULE_DESCRIPTION("Xiaomi Metis compatibility nodes for rothko 6.18");
MODULE_LICENSE("GPL");
