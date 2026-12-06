// SPDX-License-Identifier: GPL-2.0-only
/*
 * MiTEE TUI front-end character devices.
 *
 * Nodes: /dev/mitee-tui (main) and /dev/mitee-tui-supp (supp), matching the
 * stock miteetuid HAL rc script (chmod 0660 / chown system:system).  devtmpfs
 * creates them at 0600 by default; we never loosen them here, and SELinux
 * remains the final authority.  No new permissive context is introduced.
 *
 * ioctl values are taken from the stock HAL disassembly, WAIT/ACK wire
 * encoding is shared with the Stage1 skeleton.  The secure display path is
 * NOT complete: this driver only owns the normal-world session state machine
 * and exports display notifier hooks for a later DRM-side task to consume.
 * No 1:1 secure display is claimed without MiTEE firmware validation.
 *
 * Session state machine:
 *   IDLE --enter--> ENTERING --ok--> ACTIVE --exit--> EXITING --ok--> IDLE
 *     ^                 |                         |
 *     |                 +---- fail --> ROLLBACK <-+
 *     +---------------------------------+
 * Every failure path rolls back: revoke callback, release buffer, restore
 * display/touch and signal the transport.  No authorized-but-unreclaimed
 * session is left behind.
 */

#define pr_fmt(fmt) "mitee-tui: " fmt

#include <linux/capability.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mtk_tui.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>

#include "tui_dev.h"
#include "tui_notify.h"

#define MTK_TUI_DEV_NAME	"mitee-tui"
#define MTK_TUI_SUPP_NAME	"mitee-tui-supp"
#define MTK_TUI_DEV_MINORS	2

static dev_t tui_devt;
static struct class *tui_class;
static struct cdev tui_main_cdev;
static struct cdev tui_supp_cdev;
static struct device *tui_main_dev;
static struct device *tui_supp_dev;

static DEFINE_MUTEX(tui_session_lock);
static enum mtk_tui_session_state tui_session_state_val = MTK_TUI_SESSION_IDLE;
static struct mtk_tui_cb_key tui_session_key;
static bool tui_cb_registered;
static bool tui_shm_allocated;
static u64 tui_shm_size;

static ATOMIC_NOTIFIER_HEAD(tui_display_chain);

/* Broker API from mtk_tui.h - declared here for the rollback path. */
int mtk_tpd_enter_tui(void);
int mtk_tpd_exit_tui(void);

enum mtk_tui_session_state mtk_tui_session_state(void)
{
	enum mtk_tui_session_state s;

	mutex_lock(&tui_session_lock);
	s = tui_session_state_val;
	mutex_unlock(&tui_session_lock);
	return s;
}
EXPORT_SYMBOL_GPL(mtk_tui_session_state);

bool mtk_tui_display_suspended(void)
{
	enum mtk_tui_session_state s = mtk_tui_session_state();

	return s == MTK_TUI_SESSION_ENTERING || s == MTK_TUI_SESSION_ACTIVE;
}
EXPORT_SYMBOL_GPL(mtk_tui_display_suspended);

int mtk_tui_display_register(struct mtk_tui_display_notifier *nb)
{
	if (!nb || !nb->nb.notifier_call)
		return -EINVAL;
	return atomic_notifier_chain_register(&tui_display_chain, &nb->nb);
}
EXPORT_SYMBOL_GPL(mtk_tui_display_register);

void mtk_tui_display_unregister(struct mtk_tui_display_notifier *nb)
{
	if (nb)
		atomic_notifier_chain_unregister(&tui_display_chain, &nb->nb);
}
EXPORT_SYMBOL_GPL(mtk_tui_display_unregister);

static void tui_display_notify(enum mtk_tui_display_action action)
{
	int ret = atomic_notifier_call_chain(&tui_display_chain, action, NULL);

	if (ret != NOTIFY_OK && ret != NOTIFY_DONE)
		pr_warn_ratelimited("display notifier action %d returned %d\n",
				    action, ret);
}

/* Kernel-side callback registered with the notify transaction layer. */
static int tui_rpc_callback(u32 cmd, void *arg, size_t len, void *data)
{
	const u8 *wire = arg;
	struct mtk_tui_ack ack;

	if (cmd != MTK_TUI_IO_WAITCMD || len != MTK_TUI_ACK_BYTES)
		return -EINVAL;

	ack.user_address = get_unaligned_le64(wire);
	ack.bytes = get_unaligned_le64(wire + sizeof(u64));
	if (ack.bytes > MTK_TUI_ACK_MAX)
		return -EMSGSIZE;
	if (!ack.user_address && ack.bytes)
		return -EFAULT;
	/* The user address stays opaque; no uaccess is done in callback. */
	return 0;
}

/*
 * Tear down an active session.  Must be called with tui_session_lock held.
 * We release the lock around the callbacks (they may sleep) and reacquire it,
 * then mark the session IDLE.  All resources are revoked unconditionally.
 */
static void tui_session_teardown_locked(enum mtk_tui_display_action action)
{
	if (tui_cb_registered) {
		mtk_tui_rpc_revoke_callback(&tui_session_key);
		tui_cb_registered = false;
	}
	if (tui_shm_allocated) {
		tui_shm_allocated = false;
		tui_shm_size = 0;
	}
	tui_session_state_val = MTK_TUI_SESSION_ROLLBACK;

	/* Restore display/touch outside the lock; callbacks may sleep. */
	mutex_unlock(&tui_session_lock);
	tui_display_notify(action);
	(void)mtk_tpd_exit_tui();
	(void)mtk_tui_smc_notify_signal();
	mutex_lock(&tui_session_lock);

	tui_session_state_val = MTK_TUI_SESSION_IDLE;
}

int mtk_tui_session_enter(void)
{
	struct mtk_tui_cb_key key = { .owner_id = 1, .session_id = 1 };
	int ret;

	mutex_lock(&tui_session_lock);
	if (tui_session_state_val != MTK_TUI_SESSION_IDLE) {
		mutex_unlock(&tui_session_lock);
		return -EBUSY;
	}
	tui_session_state_val = MTK_TUI_SESSION_ENTERING;
	mutex_unlock(&tui_session_lock);

	/* 1. Take exclusive touch from the trusted-touch provider. */
	ret = mtk_tpd_enter_tui();
	if (ret)
		goto rollback;

	/* 2. Announce the connect transaction to the secure transport. */
	ret = mtk_tui_smc_notify_connect();
	if (ret)
		goto rollback;

	/* 3. Prepare the display side. */
	tui_display_notify(MTK_TUI_DISP_PREPARE);

	/* 4. Commit the session and register the callback. */
	mutex_lock(&tui_session_lock);
	tui_session_key = key;
	tui_cb_registered = true;
	tui_session_state_val = MTK_TUI_SESSION_ACTIVE;
	mutex_unlock(&tui_session_lock);

	ret = mtk_tui_rpc_register_callback(&key, tui_rpc_callback, NULL);
	if (ret)
		goto rollback;

	return 0;

rollback:
	mutex_lock(&tui_session_lock);
	tui_session_teardown_locked(MTK_TUI_DISP_ABORT);
	mutex_unlock(&tui_session_lock);
	return ret ?: -EIO;
}
EXPORT_SYMBOL_GPL(mtk_tui_session_enter);

int mtk_tui_session_exit(void)
{
	mutex_lock(&tui_session_lock);
	if (tui_session_state_val != MTK_TUI_SESSION_ACTIVE) {
		mutex_unlock(&tui_session_lock);
		return -EINVAL;
	}
	tui_session_state_val = MTK_TUI_SESSION_EXITING;
	tui_session_teardown_locked(MTK_TUI_DISP_RESTORE);
	mutex_unlock(&tui_session_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tui_session_exit);

void mtk_tui_session_abort(void)
{
	mutex_lock(&tui_session_lock);
	if (tui_session_state_val == MTK_TUI_SESSION_IDLE) {
		mutex_unlock(&tui_session_lock);
		return;
	}
	tui_session_teardown_locked(MTK_TUI_DISP_ABORT);
	mutex_unlock(&tui_session_lock);
}
EXPORT_SYMBOL_GPL(mtk_tui_session_abort);

/* ioctl handlers ---------------------------------------------------------- */
static int tui_wait_cmd(u32 cmd, void __user *buf)
{
	u8 wire[MTK_TUI_WAIT_BYTES];

	if (!buf)
		return -EINVAL;
	/* Only the OPEN/CLOSE/GET_RESOLUTION envelopes are meaningful. */
	if (cmd != MITEE_TUI_CMD_OPEN_SESSION &&
	    cmd != MITEE_TUI_CMD_CLOSE_SESSION &&
	    cmd != MITEE_TUI_CMD_GET_RESOLUTION)
		return -EINVAL;
	put_unaligned_le32(cmd, wire);
	if (copy_to_user(buf, wire, sizeof(wire)))
		return -EFAULT;
	return 0;
}

static int tui_deliver_ack(void __user *buf)
{
	u8 wire[MTK_TUI_ACK_BYTES];
	int ret;

	if (!buf)
		return -EINVAL;
	if (copy_from_user(wire, buf, sizeof(wire)))
		return -EFAULT;
	ret = mtk_tui_rpc_dispatch(MTK_TUI_IO_WAITCMD, wire, sizeof(wire));
	return ret;
}

static long tui_ioctl_common(unsigned int cmd, unsigned long arg, bool supp)
{

	switch (cmd) {
	case MTK_TUI_IO_WAITCMD: {
		struct mtk_tui_wait_arg wait;

		if (supp)
			return -ENOTTY;
		if (copy_from_user(&wait, (void __user *)arg, sizeof(wait)))
			return -EFAULT;
		return tui_wait_cmd(wait.command, wait.buf);
	}
	case MTK_TUI_IO_ACK: {
		struct mtk_tui_ack_arg ack_arg;

		if (supp)
			return -ENOTTY;
		if (copy_from_user(&ack_arg, (void __user *)arg,
				   sizeof(ack_arg)))
			return -EFAULT;
		if (ack_arg.bytes != MTK_TUI_ACK_BYTES)
			return -EINVAL;
		return tui_deliver_ack(ack_arg.buf);
	}
	case MTK_TUI_IO_REGISTER_CALLBACK: {
		struct { u32 owner_id; u32 session_id; void __user *fn; } cb_arg;

		if (!supp)
			return -ENOTTY;
		if (copy_from_user(&cb_arg, (void __user *)arg,
				   sizeof(cb_arg)))
			return -EFAULT;
		/* Userspace cannot inject a kernel function pointer.  The
		 * kernel-side callback is fixed in tui_rpc_callback(). */
		if (cb_arg.fn)
			return -EPERM;
		return 0;
	}
	case MTK_TUI_IO_ALLOC_SHM: {
		struct mtk_tui_shm_arg shm_arg;

		if (supp)
			return -ENOTTY;
		if (copy_from_user(&shm_arg, (void __user *)arg,
				   sizeof(shm_arg)))
			return -EFAULT;
		if (!shm_arg.size || shm_arg.size > SZ_16M)
			return -EINVAL;
		mutex_lock(&tui_session_lock);
		if (tui_session_state_val != MTK_TUI_SESSION_ACTIVE) {
			mutex_unlock(&tui_session_lock);
			return -EPERM;
		}
		tui_shm_size = shm_arg.size;
		tui_shm_allocated = true;
		mutex_unlock(&tui_session_lock);
		return 0;
	}
	case MTK_TUI_IO_GET_RESOLUTION: {
		struct mtk_tui_resolution_arg res = { 0 };

		if (supp)
			return -ENOTTY;
		/* Real resolution must come from the display side; no secure
		 * display data is fabricated here. */
		if (copy_to_user((void __user *)arg, &res, sizeof(res)))
			return -EFAULT;
		return 0;
	}
	case MTK_TUI_IO_ENTER_SESSION:
		if (supp)
			return -ENOTTY;
		return mtk_tui_session_enter();
	case MTK_TUI_IO_EXIT_SESSION:
		if (supp)
			return -ENOTTY;
		return mtk_tui_session_exit();
	default:
		return -ENOTTY;
	}
}

static long tui_main_ioctl(struct file *filp, unsigned int cmd,
			   unsigned long arg)
{
	return tui_ioctl_common(cmd, arg, false);
}

static long tui_supp_ioctl(struct file *filp, unsigned int cmd,
			   unsigned long arg)
{
	return tui_ioctl_common(cmd, arg, true);
}

static int tui_open(struct inode *inode, struct file *filp)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	return 0;
}

static const struct file_operations tui_main_fops = {
	.owner		= THIS_MODULE,
	.open		= tui_open,
	.unlocked_ioctl	= tui_main_ioctl,
	.compat_ioctl	= tui_main_ioctl,
	.llseek		= noop_llseek,
};

static const struct file_operations tui_supp_fops = {
	.owner		= THIS_MODULE,
	.open		= tui_open,
	.unlocked_ioctl	= tui_supp_ioctl,
	.compat_ioctl	= tui_supp_ioctl,
	.llseek		= noop_llseek,
};

int mtk_tui_dev_init(void)
{
	dev_t dev;
	int ret;

	ret = alloc_chrdev_region(&dev, 0, MTK_TUI_DEV_MINORS, MTK_TUI_DEV_NAME);
	if (ret)
		return ret;
	tui_devt = dev;

	tui_class = class_create(MTK_TUI_DEV_NAME);
	if (IS_ERR(tui_class)) {
		ret = PTR_ERR(tui_class);
		goto err_region;
	}

	cdev_init(&tui_main_cdev, &tui_main_fops);
	tui_main_cdev.owner = THIS_MODULE;
	ret = cdev_add(&tui_main_cdev, dev, 1);
	if (ret)
		goto err_class;

	cdev_init(&tui_supp_cdev, &tui_supp_fops);
	tui_supp_cdev.owner = THIS_MODULE;
	ret = cdev_add(&tui_supp_cdev, dev + 1, 1);
	if (ret)
		goto err_main_cdev;

	tui_main_dev = device_create(tui_class, NULL, dev, NULL,
				     MTK_TUI_DEV_NAME);
	if (IS_ERR(tui_main_dev)) {
		ret = PTR_ERR(tui_main_dev);
		goto err_supp_cdev;
	}
	tui_supp_dev = device_create(tui_class, NULL, dev + 1, NULL,
				     MTK_TUI_SUPP_NAME);
	if (IS_ERR(tui_supp_dev)) {
		ret = PTR_ERR(tui_supp_dev);
		goto err_main_dev;
	}

	ret = mtk_tui_notify_init();
	if (ret)
		goto err_devices;

	pr_info("registered %s and %s (%d:%d), mode 0600 initially\n",
		MTK_TUI_DEV_NAME, MTK_TUI_SUPP_NAME, MAJOR(dev), MINOR(dev));
	return 0;

err_devices:
	device_destroy(tui_class, dev + 1);
err_main_dev:
	device_destroy(tui_class, dev);
err_supp_cdev:
	cdev_del(&tui_supp_cdev);
err_main_cdev:
	cdev_del(&tui_main_cdev);
err_class:
	class_destroy(tui_class);
err_region:
	unregister_chrdev_region(tui_devt, MTK_TUI_DEV_MINORS);
	return ret;
}

void mtk_tui_dev_exit(void)
{
	mtk_tui_session_abort();
	mtk_tui_notify_exit();
	device_destroy(tui_class, tui_devt + 1);
	device_destroy(tui_class, tui_devt);
	cdev_del(&tui_supp_cdev);
	cdev_del(&tui_main_cdev);
	class_destroy(tui_class);
	unregister_chrdev_region(tui_devt, MTK_TUI_DEV_MINORS);
}

MODULE_DESCRIPTION("MiTEE TUI front-end character devices");
MODULE_LICENSE("GPL v2");
