// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include <asm/cacheflush.h>
#include <linux/cdev.h>
#include <linux/dma-mapping.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/sched.h>
#include <linux/uaccess.h>
#include <linux/compat.h>
#include <linux/freezer.h>
#include <linux/proc_fs.h>
#include <linux/string.h>
#include <linux/miscdevice.h>
#include <linux/types.h>
#include <linux/dma-fence.h>
#include <linux/sync_file.h>
#include <linux/slab.h>

#include "mtk-hcp_kernelfence.h"

struct fence_list *fence_info_list;
int hcp_kernel_fence_dbg_en;
module_param(hcp_kernel_fence_dbg_en, int, 0644);

bool hcp_kernel_fence_ts_dbg_enable(void)
{
	return hcp_kernel_fence_dbg_en;
}

static const char *dma_fence_get_name(struct dma_fence *fence)
{
	struct fence_info *f_entry =
		container_of(fence, struct fence_info, kFence);
	pr_info("imgsys get driver name\n");
	return f_entry->name;
}

static void dma_fence_cb_release(struct dma_fence *fence)
{
	struct fence_info *f_entry =
		container_of(fence, struct fence_info, kFence);
	unsigned long flags;

	if (fence_info_list) {
		spin_lock_irqsave(&fence_info_list->fence_lock, flags);
		if (!list_empty(&f_entry->fence_entry))
			list_del_init(&f_entry->fence_entry);
		spin_unlock_irqrestore(&fence_info_list->fence_lock, flags);
	}
	kfree_rcu(f_entry, rcu);
}

static const struct dma_fence_ops fence_ops = {
	.get_driver_name = dma_fence_get_name,
	.get_timeline_name = dma_fence_get_name,
	.wait = dma_fence_default_wait,
	.release = dma_fence_cb_release,
};

static int mtk_hcp_acquire_KernelFence(unsigned int *fds, int fd_num)
{
	int i, fd;
	unsigned long flags;
	struct fence_info *f_entry;
	struct sync_file *sync_file;

	if (!fence_info_list)
		return -ENODEV;

	if (fd_num < 0 || fd_num > 3) {
		pr_info("fd num over the limit\n");
		return -EINVAL;
	}

	/* create new fence */
	for (i = 0; i < fd_num; i++) {
		f_entry = kzalloc(sizeof(struct fence_info), GFP_KERNEL);
		if (!f_entry)
			return -ENOMEM;

		INIT_LIST_HEAD(&f_entry->fence_entry);
		spin_lock_init(&f_entry->lock);
		dma_fence_init(&f_entry->kFence, &fence_ops, &f_entry->lock, 0, 0);
		sync_file = sync_file_create(&f_entry->kFence);
		dma_fence_put(&f_entry->kFence);
		if (sync_file == NULL) {
			pr_info("sync_file create fail\n");
			return -ENOMEM;
		}

		fd = get_unused_fd_flags(O_CLOEXEC);
		pr_info("imgsys_fw-fence-fd(%d)\n", fd);
		if (fd < 0) {
			fput(sync_file->file);
			return fd;
		}

		f_entry->use_fence = 1;
		f_entry->fd = (unsigned int)fd;
		f_entry->tgid = task_tgid_nr(current);
		if (snprintf(f_entry->name, sizeof(f_entry->name),
			"imgsys-%d-%d", f_entry->tgid, f_entry->fd) <= 0)
			pr_info("imgsys_fw set fence name fail\n");
		if (hcp_kernel_fence_ts_dbg_enable())
			pr_info("acquire fence:%s-tgid(%d)\n", f_entry->name,
				f_entry->tgid);

		spin_lock_irqsave(&fence_info_list->fence_lock, flags);
		list_add_tail(&f_entry->fence_entry, &fence_info_list->list);
		spin_unlock_irqrestore(&fence_info_list->fence_lock, flags);

		fds[i] = (unsigned int)fd;
		fd_install(fd, sync_file->file);
	}
	return 0;
}

static int mtk_hcp_release_KernelFence(unsigned int *fds, int fd_num)
{
	int i;
	unsigned long flags;
	struct fence_info *f_entry;
	struct fence_info *f_entry_temp;

	if (!fence_info_list)
		return -ENODEV;

	if (hcp_dbg_enable())
		pr_debug("set release fence flag\n");
	if (fd_num < 0 || fd_num > 3) {
		pr_info("fd num over the limit\n");
		return -EINVAL;
	}
	spin_lock_irqsave(&fence_info_list->fence_lock, flags);
	for (i = 0; i < fd_num; i++) {
		list_for_each_entry_safe(f_entry, f_entry_temp, &fence_info_list->list,
				fence_entry) {
			if ((f_entry->fd == fds[i]) && (f_entry->use_fence == 1)) {
				pr_info("set fence release imgsys_fw-(%d/%d/%p)\n",
						i, fds[i], &f_entry->kFence);
				f_entry->release_fence = 1;
				break;
			}
		}
		if (hcp_dbg_enable())
			pr_debug("imgsys_fw-(%d/%d)--\n", i, fds[i]);
	}
	spin_unlock_irqrestore(&fence_info_list->fence_lock, flags);
	return 0;
}

int mtk_hcp_set_KernelFence(unsigned int *fds, uint8_t fd_num, int get)
{
	if (!fds)
		return -EINVAL;
	if (get == 1)
		return mtk_hcp_acquire_KernelFence(fds, fd_num);
	else
		return mtk_hcp_release_KernelFence(fds, fd_num);
}
EXPORT_SYMBOL(mtk_hcp_set_KernelFence);

int mtk_hcp_init_KernelFence(void)
{
	if (fence_info_list)
		return 0;
	fence_info_list = kzalloc(sizeof(struct fence_list), GFP_KERNEL);
	if (!fence_info_list)
		return -ENOMEM;
	INIT_LIST_HEAD(&fence_info_list->list);
	spin_lock_init(&fence_info_list->fence_lock);
	return 0;
}
EXPORT_SYMBOL(mtk_hcp_init_KernelFence);

int mtk_hcp_uninit_KernelFence(void)
{
	struct fence_info *f_entry;
	struct fence_info *f_entry_temp;
	struct fence_list *flist;
	unsigned long flags;

	if (!fence_info_list)
		return 0;

	flist = fence_info_list;
	fence_info_list = NULL;

	spin_lock_irqsave(&flist->fence_lock, flags);
	list_for_each_entry_safe(f_entry, f_entry_temp, &flist->list, fence_entry)
		list_del_init(&f_entry->fence_entry);
	spin_unlock_irqrestore(&flist->fence_lock, flags);

	kfree(flist);
	return 0;
}
EXPORT_SYMBOL(mtk_hcp_uninit_KernelFence);
