// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

/*
 * GenieZone (hypervisor-based security platform) enables hardware protected
 * and isolated security execution environment.
 *
 * This is the log driver: a shared memory ring buffer is used for memory log,
 * exposed to userspace via /proc/gz_log and /proc/gz_log_full.
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/log2.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_fdt.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/panic_notifier.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <asm/arch_timer.h>
#include <asm/page.h>
#include <gz-trusty/smcall.h>
#include <gz-trusty/trusty.h>
#include "gz-log.h"

/*
 * NOTE: log_rb will be put at the beginning of the memory buffer.
 * The actual data buffer size is
 * lower_power_of_2(TRUSTY_LOG_SIZE - sizeof(struct log_rb)).
 * If LOG_SIZE is PAGE_SIZE * power of 2, it will waste half of buffer.
 * So set the buffer size to (power_of_2 + 1) pages.
 */
#define TRUSTY_LOG_SIZE (PAGE_SIZE * 65)
#define TRUSTY_LINE_BUFFER_SIZE 256

struct gz_log_state {
	struct device *dev;
	struct device *trusty_dev;
	struct proc_dir_entry *proc;
	struct proc_dir_entry *proc_full;

	/*
	 * This lock is here to ensure only one consumer will read
	 * from the log ring buffer at a time.
	 */
	struct mutex lock;
	struct log_rb *log;
	uint32_t get_proc;

	enum tee_id_t tee_id;
	struct notifier_block call_notifier;
	struct notifier_block panic_notifier;

	wait_queue_head_t gz_log_wq;
	atomic_t gz_log_event_count;
	atomic_t readable;
	int poll_event;
	char line_buffer[TRUSTY_LINE_BUFFER_SIZE];
};

struct gz_log_context {
	phys_addr_t paddr;
	void *virt;
	size_t size;
	enum { DYNAMIC, STATIC_MAP, STATIC_NOMAP } flag;
	struct gz_log_state *gls;
};

static struct gz_log_context glctx = {
	.paddr = 0,
	.virt = NULL,
	.size = 0,
	.flag = DYNAMIC,
};

#if IS_BUILTIN(CONFIG_MTK_GZ_LOG)
static int __init gz_log_context_init(unsigned long node, struct reserved_mem *rmem)
{
	if (!rmem) {
		pr_info("[%s] ERROR: invalid reserved memory\n", __func__);
		return -EFAULT;
	}
	glctx.paddr = rmem->base;
	glctx.size = rmem->size;
	if (!of_get_flat_dt_prop(node, "no-map", NULL))
		glctx.flag = STATIC_MAP;
	else
		glctx.flag = STATIC_NOMAP;

	pr_info("[%s] rmem:%s base(0x%llx) size(0x%zx) flag(%u)\n",
		__func__, rmem->name, (unsigned long long)glctx.paddr,
		glctx.size, glctx.flag);
	return 0;
}
static const struct reserved_mem_ops gz_log_reserved_mem_ops = {
	.node_init = gz_log_context_init,
};
RESERVEDMEM_OF_DECLARE(gz_log, "mediatek,gz-log", &gz_log_reserved_mem_ops);
#else
static void gz_log_find_mblock(void)
{
	struct device_node *mblock_root, *gz_node;
	struct reserved_mem *rmem;

	mblock_root = of_find_node_by_path("/reserved-memory");
	if (!mblock_root) {
		pr_info("%s not found /reserved-memory\n", __func__);
		return;
	}

	gz_node = of_find_compatible_node(mblock_root, NULL, "mediatek,gz-log");
	of_node_put(mblock_root);
	if (!gz_node) {
		pr_info("%s not found gz-log\n", __func__);
		return;
	}

	rmem = of_reserved_mem_lookup(gz_node);
	if (!rmem) {
		pr_info("[%s] ERROR: not found address\n", __func__);
		of_node_put(gz_node);
		return;
	}

	glctx.paddr = rmem->base;
	glctx.size = rmem->size;
	if (!of_find_property(gz_node, "no-map", NULL))
		glctx.flag = STATIC_MAP;
	else
		glctx.flag = STATIC_NOMAP;

	pr_info("[%s] rmem:%s base(0x%llx) size(0x%zx) flag(%u)\n",
		__func__, gz_node->name, (unsigned long long)glctx.paddr,
		glctx.size, glctx.flag);
	of_node_put(gz_node);
}
#endif

static int gz_log_page_init(void)
{
	if (glctx.virt)
		return 0;

#if !IS_BUILTIN(CONFIG_MTK_GZ_LOG)
	gz_log_find_mblock();
#endif

	if (glctx.flag >= STATIC_MAP) {
		if (glctx.flag == STATIC_MAP)
			glctx.virt = phys_to_virt(glctx.paddr);
		else
			glctx.virt = memremap(glctx.paddr, glctx.size,
					      MEMREMAP_WB);
	}

	if (!glctx.virt) {
		glctx.flag = DYNAMIC;
		glctx.size = TRUSTY_LOG_SIZE;
		glctx.virt = kzalloc(glctx.size, GFP_KERNEL);
		if (!glctx.virt)
			return -ENOMEM;

		glctx.paddr = virt_to_phys(glctx.virt);
	}

	pr_info("[%s] set by %s, virt addr:%p, sz:0x%zx\n",
		__func__,
		glctx.flag == STATIC_NOMAP ? "static_nomap" :
		glctx.flag == STATIC_MAP ? "static_map" : "dynamic",
		glctx.virt, glctx.size);

	return 0;
}

/* get_gz_log_buffer is deprecated after GKI */
void get_gz_log_buffer(unsigned long *addr, unsigned long *paddr,
		       unsigned long *size, unsigned long *start)
{
	*addr = *paddr = *size = *start = 0;
}
EXPORT_SYMBOL(get_gz_log_buffer);

/* driver functions */
static int trusty_log_call_notify(struct notifier_block *nb,
				  unsigned long action, void *data)
{
	struct gz_log_state *gls = container_of(nb, struct gz_log_state,
						call_notifier);

	if (action != TRUSTY_CALL_RETURNED)
		return NOTIFY_DONE;

	atomic_inc(&gls->gz_log_event_count);
	wake_up_interruptible(&gls->gz_log_wq);
	return NOTIFY_OK;
}

static int trusty_log_panic_notify(struct notifier_block *nb,
				   unsigned long action, void *data)
{
	struct gz_log_state *gls = container_of(nb, struct gz_log_state,
						panic_notifier);

	/*
	 * Don't grab the lock to hold up the panic notifier, even
	 * though this is racy.
	 */
	pr_info("trusty-log panic notifier - trusty version %s\n",
		trusty_version_str_get(gls->trusty_dev));
	atomic_inc(&gls->gz_log_event_count);
	wake_up_interruptible(&gls->gz_log_wq);
	return NOTIFY_OK;
}

static bool trusty_supports_logging(struct device *device)
{
	int ret;

	ret = trusty_std_call32(device,
				MTEE_SMCNR(SMCF_SC_SHARED_LOG_VERSION, device),
				TRUSTY_LOG_API_VERSION, 0, 0);
	if (ret == SM_ERR_UNDEFINED_SMC) {
		dev_dbg(device, "trusty-log not supported on secure side.\n");
		return false;
	} else if (ret < 0) {
		dev_dbg(device, "trusty std call (GZ_SHARED_LOG_VERSION) failed: %d\n",
			ret);
		return false;
	}

	if (ret == TRUSTY_LOG_API_VERSION) {
		dev_info(device, "trusty-log API supported: %d\n", ret);
		return true;
	}

	dev_info(device, "trusty-log unsupported api version: %d, supported: %d\n",
		 ret, TRUSTY_LOG_API_VERSION);
	return false;
}

static int log_read_line(struct gz_log_state *s, uint32_t put, uint32_t get)
{
	struct log_rb *log = s->log;
	int i;
	char c = '\0';
	size_t max_to_read =
		min((size_t)(put - get), sizeof(s->line_buffer) - 1);
	size_t mask = log->sz - 1;

	for (i = 0; i < max_to_read && c != '\n';)
		s->line_buffer[i++] = c = log->data[get++ & mask];

	s->line_buffer[i] = '\0';

	return i;
}

static int is_buf_empty(struct gz_log_state *gls)
{
	struct log_rb *log = gls->log;
	uint32_t get, put;

	if (!log)
		return 1;

	get = gls->get_proc;
	put = log->put;
	return get == put;
}

static int do_gz_log_read(struct gz_log_state *gls,
			  char __user *buf, size_t size, uint32_t get)
{
	struct log_rb *log = gls->log;
	uint32_t put, alloc, read_chars = 0, copy_chars = 0;
	unsigned long ret;

	if (!log || !log->sz || !is_power_of_2(log->sz))
		return 0;

	/*
	 * For this ring buffer, at any given point, alloc >= put >= get.
	 * The producer side of the buffer is not locked, so the put and alloc
	 * pointers must be read in a defined order (put before alloc) so
	 * that the above condition is maintained. A read barrier is needed
	 * to make sure the hardware and compiler keep the reads ordered.
	 */
	put = log->put;
	/* make sure the hardware and compiler read the correct put & alloc */
	rmb();
	alloc = log->alloc;

	if (alloc - get > log->sz) {
		pr_notice("trusty: log overflow, lose some msg.\n");
		get = alloc - log->sz;
	}

	if (get > put)
		return -EFAULT;

	while (get != put) {
		read_chars = log_read_line(gls, put, get);
		/* Force the loads from log_read_line to complete. */
		rmb();
		if (copy_chars + read_chars > size)
			break;

		ret = copy_to_user(buf + copy_chars, gls->line_buffer,
				   read_chars);
		if (ret) {
			pr_notice("[%s] copy_to_user failed ret %lu\n",
				  __func__, ret);
			break;
		}
		get += read_chars;
		copy_chars += read_chars;
	}
	gls->get_proc = get;

	return copy_chars;
}

static ssize_t gz_log_read(struct file *file, char __user *buf, size_t size,
			   loff_t *ppos)
{
	struct gz_log_state *gls = pde_data(file_inode(file));
	int ret = 0;

	/* sanity check */
	if (!buf)
		return -EINVAL;

	if (atomic_xchg(&gls->readable, 0)) {
		ret = is_buf_empty(gls) ? 0 :
		      do_gz_log_read(gls, buf, size, gls->get_proc);
		gls->poll_event = atomic_read(&gls->gz_log_event_count);
		atomic_set(&gls->readable, 1);
	}
	if (ret > 0)
		*ppos += ret;

	return ret;
}

static ssize_t gz_log_full_read(struct file *file, char __user *buf,
				size_t size, loff_t *ppos)
{
	struct gz_log_state *gls = pde_data(file_inode(file));
	int ret = 0;

	/* sanity check */
	if (!buf)
		return -EINVAL;

	if (atomic_xchg(&gls->readable, 0)) {
		uint32_t get;

		if (gls->log && gls->log->put > gls->log->sz)
			get = gls->log->put - gls->log->sz + (uint32_t)*ppos;
		else
			get = (uint32_t)*ppos;

		ret = do_gz_log_read(gls, buf, size, get);
		gls->poll_event = atomic_read(&gls->gz_log_event_count);
		atomic_set(&gls->readable, 1);
	}
	if (ret > 0)
		*ppos += ret;

	return ret;
}

static int gz_log_open(struct inode *inode, struct file *file)
{
	struct gz_log_state *gls = pde_data(inode);
	int ret;

	ret = nonseekable_open(inode, file);
	if (unlikely(ret))
		return ret;
	gls->poll_event = atomic_read(&gls->gz_log_event_count);
	return 0;
}

static int gz_log_release(struct inode *inode, struct file *file)
{
	return 0;
}

static __poll_t gz_log_poll(struct file *file, poll_table *wait)
{
	struct gz_log_state *gls = pde_data(file_inode(file));
	__poll_t mask = 0;

	if (!is_buf_empty(gls))
		return EPOLLIN | EPOLLRDNORM;

	poll_wait(file, &gls->gz_log_wq, wait);

	if (gls->poll_event != atomic_read(&gls->gz_log_event_count))
		mask |= EPOLLIN | EPOLLRDNORM;
	return mask;
}

static const struct proc_ops proc_gz_log_fops = {
	.proc_open = gz_log_open,
	.proc_read = gz_log_read,
	.proc_release = gz_log_release,
	.proc_poll = gz_log_poll,
};

static const struct proc_ops proc_gz_log_full_fops = {
	.proc_open = gz_log_open,
	.proc_read = gz_log_full_read,
	.proc_release = gz_log_release,
};

static int trusty_gz_send_ktime(struct device *trusty_dev)
{
	uint64_t current_ktime;
	uint64_t current_cnt;
	uint64_t diff_all;
	uint32_t diff_msb;
	uint32_t diff_lsb;

	current_ktime = sched_clock();
	current_cnt = __arch_counter_get_cntvct();

	diff_all = current_cnt - (13 * current_ktime) / 1000;
	diff_msb = (uint32_t)(diff_all >> 32);
	diff_lsb = (uint32_t)(diff_all & U32_MAX);

	trusty_fast_call32(trusty_dev,
			   MTEE_SMCNR(MT_SMCF_FC_KTIME_ALIGN, trusty_dev),
			   diff_msb, diff_lsb, 0);

	return 0;
}

static int trusty_gz_log_resume(struct device *dev)
{
	if (!dev->parent || !platform_get_drvdata(to_platform_device(dev->parent)))
		return 0;

	return trusty_gz_send_ktime(dev->parent);
}

static DEFINE_SIMPLE_DEV_PM_OPS(trusty_gz_log_pm_ops, NULL,
				trusty_gz_log_resume);

static int trusty_gz_log_probe(struct platform_device *pdev)
{
	int ret;
	struct gz_log_state *gls;
	struct device_node *pnode;
	u32 tee_id = 0;

	if (!pdev->dev.parent ||
	    !platform_get_drvdata(to_platform_device(pdev->dev.parent)))
		return -ENODEV;

	if (!trusty_supports_logging(pdev->dev.parent))
		return -ENXIO;

	trusty_gz_send_ktime(pdev->dev.parent);

	pnode = pdev->dev.parent->of_node;
	if (!pnode || of_property_read_u32(pnode, "tee-id", &tee_id) != 0)
		dev_info(&pdev->dev, "tee_id is not set\n");
	else
		dev_info(&pdev->dev, "--- init gz-log for MTEE %u ---\n",
			 tee_id);

	ret = gz_log_page_init();
	if (ret < 0)
		return ret;

	gls = kzalloc(sizeof(*gls), GFP_KERNEL);
	if (!gls) {
		ret = -ENOMEM;
		goto error_alloc_state;
	}

	mutex_init(&gls->lock);
	gls->dev = &pdev->dev;
	gls->trusty_dev = gls->dev->parent;
	gls->tee_id = tee_id;
	gls->get_proc = 0;

	/*
	 * STATIC: memlog is already added at preloader stage.
	 * DYNAMIC: add memlog as usual.
	 */
	if (glctx.flag == DYNAMIC) {
		ret = trusty_std_call32(gls->trusty_dev,
					MTEE_SMCNR(SMCF_SC_SHARED_LOG_ADD,
						   gls->trusty_dev),
					(u32)(glctx.paddr),
					(u32)((u64)glctx.paddr >> 32),
					glctx.size);
		if (ret < 0) {
			dev_info(&pdev->dev,
				 "std call(GZ_SHARED_LOG_ADD) failed: %d %pa\n",
				 ret, &glctx.paddr);
			goto error_std_call;
		}
	}

	gls->log = glctx.virt;
	dev_info(&pdev->dev, "gls->log virtual address:%p\n", gls->log);
	if (!gls->log) {
		ret = -ENOMEM;
		goto error_alloc_log;
	}
	glctx.gls = gls;

	init_waitqueue_head(&gls->gz_log_wq);
	gls->call_notifier.notifier_call = trusty_log_call_notify;
	ret = trusty_call_notifier_register(gls->trusty_dev,
					    &gls->call_notifier);
	if (ret < 0) {
		dev_info(&pdev->dev, "can not register trusty call notifier\n");
		goto error_call_notifier;
	}

	gls->panic_notifier.notifier_call = trusty_log_panic_notify;
	ret = atomic_notifier_chain_register(&panic_notifier_list,
					     &gls->panic_notifier);
	if (ret < 0) {
		dev_info(&pdev->dev, "failed to register panic notifier\n");
		goto error_panic_notifier;
	}
	atomic_set(&gls->gz_log_event_count, 0);
	atomic_set(&gls->readable, 1);
	platform_set_drvdata(pdev, gls);

	/* create /proc/gz_log */
	gls->proc = proc_create_data("gz_log", 0440, NULL, &proc_gz_log_fops,
				     gls);
	if (!gls->proc) {
		dev_info(&pdev->dev, "gz_log proc_create failed!\n");
		ret = -ENOMEM;
		goto error_proc_gz_log;
	}

	/* create /proc/gz_log_full */
	gls->proc_full = proc_create_data("gz_log_full", 0440, NULL,
					  &proc_gz_log_full_fops, gls);
	if (!gls->proc_full) {
		dev_info(&pdev->dev, "gz_log_full proc_create failed!\n");
		ret = -ENOMEM;
		goto error_proc_gz_log_full;
	}

	return 0;

error_proc_gz_log_full:
	proc_remove(gls->proc);
error_proc_gz_log:
	platform_set_drvdata(pdev, NULL);
	atomic_notifier_chain_unregister(&panic_notifier_list,
					 &gls->panic_notifier);
error_panic_notifier:
	trusty_call_notifier_unregister(gls->trusty_dev, &gls->call_notifier);
error_call_notifier:
	glctx.gls = NULL;
error_alloc_log:
	if (glctx.flag == DYNAMIC)
		trusty_std_call32(gls->trusty_dev,
				  MTEE_SMCNR(SMCF_SC_SHARED_LOG_RM,
					     gls->trusty_dev),
				  (u32)glctx.paddr,
				  (u32)((u64)glctx.paddr >> 32), 0);
error_std_call:
	mutex_destroy(&gls->lock);
	kfree(gls);
error_alloc_state:
	if (glctx.flag == STATIC_NOMAP && glctx.virt) {
		memunmap(glctx.virt);
		glctx.virt = NULL;
	} else if (glctx.flag == DYNAMIC && glctx.virt) {
		kfree(glctx.virt);
		glctx.virt = NULL;
		glctx.paddr = 0;
		glctx.size = 0;
	}
	return ret;
}

static void trusty_gz_log_remove(struct platform_device *pdev)
{
	int ret;
	struct gz_log_state *gls = platform_get_drvdata(pdev);

	if (!gls)
		return;

	dev_info(&pdev->dev, "%s\n", __func__);

	proc_remove(gls->proc);
	proc_remove(gls->proc_full);
	atomic_notifier_chain_unregister(&panic_notifier_list,
					 &gls->panic_notifier);
	trusty_call_notifier_unregister(gls->trusty_dev, &gls->call_notifier);

	if (glctx.flag == DYNAMIC) {
		ret = trusty_std_call32(gls->trusty_dev,
					MTEE_SMCNR(SMCF_SC_SHARED_LOG_RM,
						   gls->trusty_dev),
					(u32)glctx.paddr,
					(u32)((u64)glctx.paddr >> 32), 0);
		if (ret)
			pr_info("std call(GZ_SHARED_LOG_RM) failed: %d\n", ret);
	}

	if (glctx.flag == STATIC_NOMAP && glctx.virt)
		memunmap(glctx.virt);
	else if (glctx.flag == DYNAMIC)
		kfree(glctx.virt);

	mutex_destroy(&gls->lock);
	kfree(gls);
	memset(&glctx, 0, sizeof(glctx));
}

static const struct of_device_id trusty_gz_of_match[] = {
	{ .compatible = "android,trusty-gz-log-v1", },
	{},
};
MODULE_DEVICE_TABLE(of, trusty_gz_of_match);

static struct platform_driver trusty_gz_log_driver = {
	.probe = trusty_gz_log_probe,
	.remove = trusty_gz_log_remove,
	.driver = {
		.name = "trusty-gz-log",
		.owner = THIS_MODULE,
		.of_match_table = trusty_gz_of_match,
		.pm = pm_sleep_ptr(&trusty_gz_log_pm_ops),
	},
};

static int __init trusty_gz_log_init(void)
{
	return platform_driver_register(&trusty_gz_log_driver);
}

static void __exit trusty_gz_log_exit(void)
{
	platform_driver_unregister(&trusty_gz_log_driver);
}

arch_initcall(trusty_gz_log_init);
module_exit(trusty_gz_log_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek GenieZone Trusty Log Driver");
