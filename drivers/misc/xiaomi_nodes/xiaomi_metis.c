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
 * Rothko built-in policy uses per-task OEM storage for scheduling hints.
 */

#define pr_fmt(fmt) "xiaomi-metis: " fmt

#include <linux/atomic.h>
#include <linux/rothko_metis.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/threads.h>
#include <linux/cred.h>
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

static unsigned int reset_rebind_task;

#define METIS_STR_PARAM(_name)						\
static char _name##_buf[METIS_PARAM_STR_LEN];				\
module_param_string(_name, _name##_buf, sizeof(_name##_buf), 0664)

#ifdef ROTHKO_TASK_POLICY
static int metis_vip_set(const char *val, const struct kernel_param *kp)
{
	struct task_struct *p;
	int tid, enabled = 1;
	char tail;

	if (sscanf(val, "%d:%d %c", &tid, &enabled, &tail) != 2 &&
	    sscanf(val, "%d %d %c", &tid, &enabled, &tail) != 2) {
		if (kstrtoint(val, 10, &tid) || !tid || tid == INT_MIN)
			return -EINVAL;
		enabled = tid > 0;
		tid = abs(tid);
	}
	if (tid <= 0 || enabled < 0 || enabled > 1)
		return -EINVAL;
	p = find_get_task_by_vpid(tid);
	if (!p)
		return -ESRCH;
	WRITE_ONCE(metis_vip(p), enabled);
	put_task_struct(p);
	scnprintf(kp->arg, METIS_PARAM_STR_LEN, "%d:%d", tid, enabled);
	return 0;
}

static int metis_vip_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%s\n", (char *)kp->arg);
}

static const struct kernel_param_ops metis_vip_ops = {
	.set = metis_vip_set,
	.get = metis_vip_get,
};
static char mi_viptask_buf[METIS_PARAM_STR_LEN];
static char set_static_vip_buf[METIS_PARAM_STR_LEN];
module_param_cb(mi_viptask, &metis_vip_ops, mi_viptask_buf, 0664);
module_param_cb(set_static_vip, &metis_vip_ops, set_static_vip_buf, 0664);
#else
METIS_STR_PARAM(mi_viptask);
METIS_STR_PARAM(set_static_vip);
#endif
METIS_STR_PARAM(add_mi_viptask_enqueue_boost);
METIS_STR_PARAM(del_mi_viptask_enqueue_boost);
METIS_STR_PARAM(add_mi_viptask_sched_priority);
METIS_STR_PARAM(del_mi_viptask_sched_priority);
METIS_STR_PARAM(add_mi_viptask_sched_lit_core);
METIS_STR_PARAM(del_mi_viptask_sched_lit_core);
#ifdef ROTHKO_TASK_POLICY
/* MT6989 policy0, policy4 and policy7. The cpuset remains authoritative. */
static const unsigned long clusters[] = { 0x0f, 0x70, 0x80 };
#define METIS_UID_COUNT 200000
static unsigned long cluster_uids[3][BITS_TO_LONGS(METIS_UID_COUNT)];

unsigned long metis_uid_mask(struct task_struct *p)
{
	unsigned int uid = __kuid_val(task_uid(p));
	unsigned long mask = 0;
	int i;

	if (uid >= METIS_UID_COUNT || !READ_ONCE(mi_switch_enable))
		return 0;
	for (i = 0; i < ARRAY_SIZE(clusters); i++)
		if (test_bit(uid, cluster_uids[i]))
			mask |= clusters[i];
	return mask;
}

void metis_game_control(pid_t pid, bool enabled)
{
	struct task_struct *p;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p && !(p->flags & PF_KTHREAD))
		WRITE_ONCE(metis_game(p), enabled);
	rcu_read_unlock();
}

int metis_fbt_update(pid_t pid, u64 bits, u64 mask)
{
	struct task_struct *p;
	u64 old;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (!p) {
		rcu_read_unlock();
		return -ESRCH;
	}
	old = READ_ONCE(metis_fbt(p));
	do {
	} while (!try_cmpxchg(&metis_fbt(p), &old, (old & ~mask) | bits));
	rcu_read_unlock();
	return 0;
}

struct metis_list {
	unsigned int cluster;
	bool remove;
	bool uid;
	char last[METIS_PARAM_STR_LEN];
};

static int metis_list_get(char *buf, const struct kernel_param *kp)
{
	const struct metis_list *list = kp->arg;

	return sysfs_emit(buf, "%s\n", list->last);
}

/* Serialized by the module parameter lock. Hold pid identities, not tasks. */
static struct pid *rebound[3][5];

static int metis_task_request(struct task_struct *p, unsigned int index, bool remove)
{
	int i, j, slot = -1, ret;

	for (i = 0; i < ARRAY_SIZE(rebound[index]); i++) {
		struct pid **entry = &rebound[index][i];

		if (*entry == task_pid(p)) {
			slot = i;
			break;
		}
		rcu_read_lock();
		if (*entry && !pid_task(*entry, PIDTYPE_PID)) {
			put_pid(*entry);
			*entry = NULL;
		}
		rcu_read_unlock();
		if (!*entry)
			slot = i;
	}
	if (remove && (slot < 0 || !rebound[index][slot]))
		return 0;
	if (slot < 0)
		return -ENOSPC;
	ret = metis_rebind(p, remove ? 0 : clusters[index]);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(rebound); i++)
		for (j = 0; j < ARRAY_SIZE(rebound[i]); j++)
			if (rebound[i][j] == task_pid(p)) {
				put_pid(rebound[i][j]);
				rebound[i][j] = NULL;
			}
	if (!remove)
		rebound[index][slot] = get_task_pid(p, PIDTYPE_PID);
	return 0;
}

static int metis_list_set(const char *val, const struct kernel_param *kp)
{
	struct metis_list *list = kp->arg;
	unsigned int ids[64], count = 0, i;
	char input[METIS_PARAM_STR_LEN], *cursor, *field;
	int ret;

	if (strscpy(input, val) < 0)
		return -E2BIG;
	cursor = strim(input);
	while ((field = strsep(&cursor, ":")) != NULL) {
		if (!*field && !cursor && count)
			break;
		if (count == ARRAY_SIZE(ids) || kstrtouint(field, 10, &ids[count]))
			return -EINVAL;
		if (list->uid ? ids[count] >= METIS_UID_COUNT :
		    (!ids[count] || ids[count] > PID_MAX_LIMIT))
			return -ERANGE;
		count++;
	}
	for (i = 0; i < count; i++) {
		struct task_struct *p;

		if (list->uid) {
			assign_bit(ids[i], cluster_uids[list->cluster], !list->remove);
			continue;
		}
		p = find_get_task_by_vpid(ids[i]);
		if (!p)
			continue; /* A listed thread may already have exited. */
		ret = metis_task_request(p, list->cluster, list->remove);
		put_task_struct(p);
		if (ret)
			return ret;
	}
	strscpy(list->last, val);
	strim(list->last);
	return 0;
}

static const struct kernel_param_ops metis_list_ops = {
	.set = metis_list_set,
	.get = metis_list_get,
};

#define METIS_LIST(name, index, del, by_uid)				\
static struct metis_list name##_list = {				\
	.cluster = index, .remove = del, .uid = by_uid,			\
};									\
module_param_cb(name, &metis_list_ops, &name##_list, 0664)

METIS_LIST(add_rebind_task_lit, 0, false, false);
METIS_LIST(add_rebind_task_mid, 1, false, false);
METIS_LIST(add_rebind_task_big, 2, false, false);
METIS_LIST(del_rebind_task_lit, 0, true, false);
METIS_LIST(del_rebind_task_mid, 1, true, false);
METIS_LIST(del_rebind_task_big, 2, true, false);
METIS_LIST(add_lclus_affinity_uidlist, 0, false, true);
METIS_LIST(add_mclus_affinity_uidlist, 1, false, true);
METIS_LIST(add_bclus_affinity_uidlist, 2, false, true);
METIS_LIST(del_lclus_affinity_uidlist, 0, true, true);
METIS_LIST(del_mclus_affinity_uidlist, 1, true, true);
METIS_LIST(del_bclus_affinity_uidlist, 2, true, true);

static int metis_reset(const char *val, const struct kernel_param *kp)
{
	unsigned int value;
	int i, j, ret;

	ret = kstrtouint(val, 10, &value);
	if (ret)
		return ret;
	if (kp->arg == &reset_clus_affinity_uidlist) {
		for (i = 0; i < ARRAY_SIZE(cluster_uids); i++)
			bitmap_zero(cluster_uids[i], METIS_UID_COUNT);
	} else {
		for (i = 0; i < ARRAY_SIZE(rebound); i++) {
			for (j = 0; j < ARRAY_SIZE(rebound[i]); j++) {
				struct task_struct *p;

				if (!rebound[i][j])
					continue;
				p = get_pid_task(rebound[i][j], PIDTYPE_PID);
				if (p) {
					ret = metis_rebind(p, 0);
					put_task_struct(p);
					if (ret)
						return ret;
				}
				put_pid(rebound[i][j]);
				rebound[i][j] = NULL;
			}
		}
	}
	*(unsigned int *)kp->arg = value;
	return 0;
}

static const struct kernel_param_ops metis_reset_ops = {
	.set = metis_reset,
	.get = param_get_uint,
};
module_param_cb(reset_clus_affinity_uidlist, &metis_reset_ops, &reset_clus_affinity_uidlist, 0664);
module_param_cb(reset_rebind_task, &metis_reset_ops, &reset_rebind_task, 0664);
#else
module_param(reset_clus_affinity_uidlist, uint, 0664);
module_param(reset_rebind_task, uint, 0664);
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
#endif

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
