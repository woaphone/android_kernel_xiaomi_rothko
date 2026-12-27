// SPDX-License-Identifier: GPL-2.0-only
/*
 * MiTEE TUI front-end character devices.
 *
 * Nodes: /dev/mitee-tui (main) and /dev/mitee-tui-supp (supp), matching the
 * stock miteetuid HAL rc script (chmod 0660 / chown system:system) and stock
 * tui.ko ABI.  Both devices share the same ioctl dispatch as in stock tui.ko;
 * access control is enforced by devnode mode 0660 (system:system) and SELinux
 * (u:object_r:mitee_tui_device:s0).  miteetuid runs as uid 1000 (system)
 * without CAP_SYS_ADMIN, so open() must not require CAP_SYS_ADMIN.
 *
 * Stock tui.ko ioctl wire numbers (verified from rothko 6.1 tui.ko):
 *   0x7401 - TUI_IO_NOTIFY            (no-op ack)
 *   0x7402 - TUI_IO_WAITCMD           (blocks until cmd, copies u32 to user)
 *   0x7403 - TUI_IO_ACK               (copies 16-byte {u64 addr, u64 len})
 *   0x7404 - TUI_IO_EXIT / cleanup    (tears down active TUI session)
 *   0x7405 - TUI_IO_NOTIFY_SIGNAL     (signals secure transport)
 *   0x7406 - TUI_IO_REGISTER_CALLBACK (registers kernel RPC callback; arg=0)
 *   0x7407 - TUI_IO_ALLOC_SHM         (allocates mappable SHM, returns anon fd)
 *   0x7408 - TUI_IO_FREE_SHM          (frees SHM id)
 *   0x7409 - MTK_TUI_IO_EXIT_SESSION  (port-specific explicit session exit)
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

#include <linux/anon_inodes.h>
#include <linux/atomic.h>
#include <linux/cdev.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/kref.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mtk_tui.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#include "tui_dev.h"
#include "tui_notify.h"

#define MTK_TUI_DEV_NAME	"mitee-tui"
#define MTK_TUI_SUPP_NAME	"mitee-tui-supp"
#define MTK_TUI_DEV_MINORS	2

/* Stock rothko tui.ko ioctl command numbers (type = 0x74 = 't'). */
#define STOCK_TUI_IOC_MAGIC		0x74U
#define STOCK_TUI_IO_NOTIFY		0x7401U
#define STOCK_TUI_IO_WAITCMD		0x7402U
#define STOCK_TUI_IO_ACK		0x7403U
#define STOCK_TUI_IO_EXIT		0x7404U
#define STOCK_TUI_IO_NOTIFY_SIGNAL	0x7405U
#define STOCK_TUI_IO_REGISTER_CALLBACK	0x7406U
#define STOCK_TUI_IO_ALLOC_SHM		0x7407U
#define STOCK_TUI_IO_FREE_SHM		0x7408U

#define STOCK_TUI_CB_OWNER_ID		1U
#define STOCK_TUI_CB_SESSION_ID		3U

struct tui_shm_ioctl_data {
	u64 size;
	u32 flags;
	s32 id;
};

struct tui_shm_obj {
	struct kref refcount;
	void *kaddr;
	size_t size;
	s32 id;
	u32 flags;
};

static dev_t tui_devt;
static struct class *tui_class;
static struct cdev tui_main_cdev;
static struct cdev tui_supp_cdev;
static struct device *tui_main_dev;
static struct device *tui_supp_dev;

static atomic_t tui_open_count = ATOMIC_INIT(0);
static DECLARE_COMPLETION(tui_wait_comp);
static DECLARE_COMPLETION(tui_ack_comp);
static DEFINE_MUTEX(tui_ack_lock);
static u32 tui_pending_cmd;
static u8 tui_last_rsp[MTK_TUI_ACK_MAX];
static bool tui_exiting;

static DEFINE_MUTEX(tui_shm_lock);
static DEFINE_IDR(tui_shm_idr);

static DEFINE_MUTEX(tui_session_lock);
static enum mtk_tui_session_state tui_session_state_val = MTK_TUI_SESSION_IDLE;
static struct file *tui_session_owner;
static struct mtk_tui_cb_key tui_session_key;
static bool tui_cb_registered;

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

	if (cmd == MTK_TUI_RPC_CMD_CALLBACK) {
		u32 tui_cmd;

		if (!arg || len < sizeof(tui_cmd))
			return -EINVAL;
		tui_cmd = *(const u32 *)arg;
		WRITE_ONCE(tui_pending_cmd, tui_cmd);
		complete(&tui_wait_comp);
		return 0;
	}

	if (cmd != STOCK_TUI_IO_WAITCMD || len != MTK_TUI_ACK_BYTES)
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

/* Shared-memory object helpers matching stock tui_shm_* ABI. */
static void tui_shm_release_obj(struct kref *ref)
{
	struct tui_shm_obj *shm = container_of(ref, struct tui_shm_obj, refcount);

	vfree(shm->kaddr);
	kfree(shm);
}

static void tui_shm_put(struct tui_shm_obj *shm)
{
	if (shm)
		kref_put(&shm->refcount, tui_shm_release_obj);
}

static int tui_shm_fop_mmap(struct file *filp, struct vm_area_struct *vma)
{
	struct tui_shm_obj *shm = filp->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;

	if (!shm || !shm->kaddr)
		return -EINVAL;
	if (size > shm->size)
		return -EINVAL;

	return remap_vmalloc_range(vma, shm->kaddr, vma->vm_pgoff);
}

static int tui_shm_fop_release(struct inode *inode, struct file *filp)
{
	struct tui_shm_obj *shm = filp->private_data;

	filp->private_data = NULL;
	tui_shm_put(shm);
	return 0;
}

static const struct file_operations tui_shm_fops = {
	.owner		= THIS_MODULE,
	.mmap		= tui_shm_fop_mmap,
	.release	= tui_shm_fop_release,
};

static int tui_ioctl_shm_alloc(void __user *uarg)
{
	struct tui_shm_ioctl_data data;
	struct tui_shm_obj *shm;
	size_t alloc_size;
	int id, fd;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&data, uarg, sizeof(data)))
		return -EFAULT;
	if (!data.size || data.size > SZ_16M || data.flags != 0)
		return -EINVAL;

	alloc_size = PAGE_ALIGN((size_t)data.size);
	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return -ENOMEM;

	shm->kaddr = vmalloc_user(alloc_size);
	if (!shm->kaddr) {
		kfree(shm);
		return -ENOMEM;
	}
	shm->size = alloc_size;
	shm->flags = data.flags;
	kref_init(&shm->refcount);

	mutex_lock(&tui_shm_lock);
	id = idr_alloc(&tui_shm_idr, shm, 1, 0, GFP_KERNEL);
	mutex_unlock(&tui_shm_lock);
	if (id < 0) {
		tui_shm_put(shm);
		return id;
	}
	shm->id = id;
	data.id = id;

	if (copy_to_user(uarg, &data, sizeof(data))) {
		mutex_lock(&tui_shm_lock);
		idr_remove(&tui_shm_idr, id);
		mutex_unlock(&tui_shm_lock);
		tui_shm_put(shm);
		return -EFAULT;
	}

	/* Extra ref for the returned anon file descriptor. */
	kref_get(&shm->refcount);
	fd = anon_inode_getfd("tui_shm", &tui_shm_fops, shm,
			      O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		tui_shm_put(shm);
		mutex_lock(&tui_shm_lock);
		idr_remove(&tui_shm_idr, id);
		mutex_unlock(&tui_shm_lock);
		tui_shm_put(shm);
		return fd;
	}

	return fd;
}

static int tui_ioctl_shm_free(void __user *uarg)
{
	struct tui_shm_ioctl_data data;
	struct tui_shm_obj *shm;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&data, uarg, sizeof(data)))
		return -EFAULT;
	if (data.id <= 0)
		return -EINVAL;

	mutex_lock(&tui_shm_lock);
	shm = idr_remove(&tui_shm_idr, data.id);
	mutex_unlock(&tui_shm_lock);
	if (!shm)
		return -ENOENT;

	tui_shm_put(shm);
	return 0;
}

static void tui_shm_destroy_all(void)
{
	struct tui_shm_obj *shm;
	int id;

	mutex_lock(&tui_shm_lock);
	idr_for_each_entry(&tui_shm_idr, shm, id) {
		idr_remove(&tui_shm_idr, id);
		tui_shm_put(shm);
	}
	idr_destroy(&tui_shm_idr);
	mutex_unlock(&tui_shm_lock);
}

/*
 * Tear down an active session.  Must be called with tui_session_lock held.
 * We release the lock around the callbacks (they may sleep) and reacquire it,
 * then mark the session IDLE.  All resources are revoked unconditionally.
 */
static void tui_session_teardown_locked(enum mtk_tui_display_action action)
{
	if (tui_session_state_val == MTK_TUI_SESSION_IDLE ||
	    tui_session_state_val == MTK_TUI_SESSION_ROLLBACK)
		return;
	tui_session_owner = NULL;
	if (tui_cb_registered) {
		mtk_tui_rpc_revoke_callback(&tui_session_key);
		tui_cb_registered = false;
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
	struct mtk_tui_cb_key key = {
		.owner_id = STOCK_TUI_CB_OWNER_ID,
		.session_id = 1,
	};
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

	/* 4. Register the callback before publishing ACTIVE to avoid racing exit(). */
	ret = mtk_tui_rpc_register_callback(&key, tui_rpc_callback, NULL);
	if (ret)
		goto rollback;

	mutex_lock(&tui_session_lock);
	if (tui_session_state_val != MTK_TUI_SESSION_ENTERING) {
		mutex_unlock(&tui_session_lock);
		mtk_tui_rpc_revoke_callback(&key);
		return -ECANCELED;
	}
	tui_session_key = key;
	tui_cb_registered = true;
	tui_session_state_val = MTK_TUI_SESSION_ACTIVE;
	mutex_unlock(&tui_session_lock);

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
static int tui_wait_cmd_user(void __user *uarg)
{
	u32 cmd_id;
	int ret;

	if (!uarg)
		return -EINVAL;

	ret = wait_for_completion_interruptible(&tui_wait_comp);
	if (ret)
		return -ERESTARTSYS;
	if (READ_ONCE(tui_exiting))
		return -ENODEV;

	cmd_id = READ_ONCE(tui_pending_cmd);
	reinit_completion(&tui_wait_comp);

	if (copy_to_user(uarg, &cmd_id, sizeof(cmd_id)))
		return -EFAULT;
	return 0;
}

static int tui_ack_cmd_user(void __user *uarg)
{
	u8 wire[MTK_TUI_ACK_BYTES];
	struct mtk_tui_ack ack;
	int ret;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(wire, uarg, sizeof(wire)))
		return -EFAULT;

	ack.user_address = get_unaligned_le64(wire);
	ack.bytes = get_unaligned_le64(wire + sizeof(u64));
	if (ack.bytes > MTK_TUI_ACK_MAX)
		return -EMSGSIZE;
	if (ack.bytes > 0) {
		u8 tmp[MTK_TUI_ACK_MAX];

		if (!ack.user_address)
			return -EFAULT;
		if (copy_from_user(tmp,
				   (const void __user *)(uintptr_t)ack.user_address,
				   ack.bytes))
			return -EFAULT;
		mutex_lock(&tui_ack_lock);
		memcpy(tui_last_rsp, tmp, ack.bytes);
		mutex_unlock(&tui_ack_lock);
	}

	ret = mtk_tui_rpc_dispatch(STOCK_TUI_IO_WAITCMD, wire, sizeof(wire));
	if (ret == -ENOENT)
		ret = 0;
	complete(&tui_ack_comp);
	return ret;
}

static long tui_ioctl_common(struct file *filp, unsigned int cmd,
			     unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	if (_IOC_TYPE(cmd) != STOCK_TUI_IOC_MAGIC)
		return -EINVAL;

	switch (cmd) {
	case STOCK_TUI_IO_NOTIFY:
		return 0;

	case STOCK_TUI_IO_WAITCMD:
		return tui_wait_cmd_user(uarg);

	case STOCK_TUI_IO_ACK:
		return tui_ack_cmd_user(uarg);

	case STOCK_TUI_IO_EXIT:
		mtk_tui_session_abort();
		return 0;

	case STOCK_TUI_IO_NOTIFY_SIGNAL: {
		int ret = mtk_tui_smc_notify_signal();

		if (ret)
			pr_warn_ratelimited("notify signal returned %d\n", ret);
		return 0;
	}

	case STOCK_TUI_IO_REGISTER_CALLBACK: {
		struct mtk_tui_cb_key key = {
			.owner_id = STOCK_TUI_CB_OWNER_ID,
			.session_id = STOCK_TUI_CB_SESSION_ID,
		};
		int ret;

		ret = mtk_tui_rpc_register_callback(&key, tui_rpc_callback,
						    NULL);
		if (ret) {
			pr_err("register TUI RPC callback failed: %d\n", ret);
			return ret;
		}
		mutex_lock(&tui_session_lock);
		tui_session_key = key;
		tui_cb_registered = true;
		tui_session_owner = filp;
		mutex_unlock(&tui_session_lock);
		pr_info("registered TUI RPC callback (owner=%u, session=%u)\n",
			key.owner_id, key.session_id);
		return 0;
	}

	case STOCK_TUI_IO_ALLOC_SHM:
		return tui_ioctl_shm_alloc(uarg);

	case STOCK_TUI_IO_FREE_SHM:
		return tui_ioctl_shm_free(uarg);

	case MTK_TUI_IO_EXIT_SESSION:
		return mtk_tui_session_exit();

	default:
		pr_warn_ratelimited("unknown ioctl 0x%x\n", cmd);
		return -ENOTTY;
	}
}

static int tui_open(struct inode *inode, struct file *filp)
{
	atomic_inc(&tui_open_count);
	return 0;
}

static int tui_release(struct inode *inode, struct file *filp)
{
	mutex_lock(&tui_session_lock);
	if (tui_session_owner == filp) {
		if (tui_session_state_val != MTK_TUI_SESSION_IDLE) {
			tui_session_teardown_locked(MTK_TUI_DISP_ABORT);
		} else {
			if (tui_cb_registered) {
				mtk_tui_rpc_revoke_callback(&tui_session_key);
				tui_cb_registered = false;
			}
			tui_session_owner = NULL;
		}
	}
	mutex_unlock(&tui_session_lock);

	atomic_dec_if_positive(&tui_open_count);
	return 0;
}

static const struct file_operations tui_fops = {
	.owner		= THIS_MODULE,
	.open		= tui_open,
	.release	= tui_release,
	.unlocked_ioctl	= tui_ioctl_common,
	.compat_ioctl	= tui_ioctl_common,
	.llseek		= noop_llseek,
};

static char *tui_devnode(const struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0660;
	return NULL;
}

int mtk_tui_dev_init(void)
{
	dev_t dev;
	int ret;

	WRITE_ONCE(tui_exiting, false);

	ret = alloc_chrdev_region(&dev, 0, MTK_TUI_DEV_MINORS, MTK_TUI_DEV_NAME);
	if (ret)
		return ret;
	tui_devt = dev;

	tui_class = class_create(MTK_TUI_DEV_NAME);
	if (IS_ERR(tui_class)) {
		ret = PTR_ERR(tui_class);
		goto err_region;
	}
	tui_class->devnode = tui_devnode;

	cdev_init(&tui_main_cdev, &tui_fops);
	tui_main_cdev.owner = THIS_MODULE;
	ret = cdev_add(&tui_main_cdev, dev, 1);
	if (ret)
		goto err_class;

	cdev_init(&tui_supp_cdev, &tui_fops);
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

	pr_info("registered %s and %s (%d:%d), mode 0660\n",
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
	WRITE_ONCE(tui_exiting, true);
	complete_all(&tui_wait_comp);
	complete_all(&tui_ack_comp);
	mtk_tui_session_abort();
	mtk_tui_notify_exit();
	tui_shm_destroy_all();
	device_destroy(tui_class, tui_devt + 1);
	device_destroy(tui_class, tui_devt);
	cdev_del(&tui_supp_cdev);
	cdev_del(&tui_main_cdev);
	class_destroy(tui_class);
	unregister_chrdev_region(tui_devt, MTK_TUI_DEV_MINORS);
}

MODULE_DESCRIPTION("MiTEE TUI front-end character devices");
MODULE_LICENSE("GPL v2");
