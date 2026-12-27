// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2021 MediaTek Inc.
 */

#include <linux/list.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#include "mtk_swpm_sysfs.h"


#define MTK_SWPM_PROC_ROOT_NAME	MTK_SWPM_SYSFS_ENTRY_NAME
#define MTK_SWPM_PROC_ROOT_MODE	0644

#if MTK_SWPM_SYSFS_HAS_ENTRY
static struct mtk_swpm_sysfs_handle mtk_swpm_proc_root;
#endif

static int swpm_sys_proc_offset;
static void *mtk_swpm_sysfs_procfs_seq_start(struct seq_file *sf, loff_t *ppos)
{
	/* return null and seq_next will stop */
	if (*ppos == 0) {
		swpm_sys_proc_offset = 0;
		return (void *)(&swpm_sys_proc_offset);
	}
	return NULL;
}

static void *mtk_swpm_sysfs_procfs_seq_next(struct seq_file *sf
			, void *v, loff_t *ppos)
{
	++*ppos;
	return NULL;
}

static int mtk_swpm_sysfs_procfs_seq_show(struct seq_file *sf, void *v)
{
	struct mtk_swpm_sysfs_op *pOp = sf->private;
	char *buf;
	ssize_t out_sz;

	if (!pOp || !pOp->fs_read)
		return 0;

	buf = kzalloc(MTK_SWPM_SYSFS_BUF_READSZ, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	out_sz = pOp->fs_read(buf, MTK_SWPM_SYSFS_BUF_READSZ - 1, pOp->priv);
	if (out_sz > 0) {
		if (out_sz > MTK_SWPM_SYSFS_BUF_READSZ - 1)
			out_sz = MTK_SWPM_SYSFS_BUF_READSZ - 1;
		buf[out_sz] = '\0';
		seq_write(sf, buf, out_sz);
	}
	kfree(buf);

	return 0;
}

static void mtk_swpm_sysfs_procfs_seq_stop(struct seq_file *sf, void *v)
{
}

static const struct seq_operations mtk_swpm_sysfs_procfs_seq_ops = {
	.start = mtk_swpm_sysfs_procfs_seq_start,
	.next = mtk_swpm_sysfs_procfs_seq_next,
	.stop = mtk_swpm_sysfs_procfs_seq_stop,
	.show = mtk_swpm_sysfs_procfs_seq_show,
};

static int mtk_swpm_sysfs_procfs_open(
	struct inode *inode, struct file *filp)
{
	int error;

	error = seq_open(filp, &mtk_swpm_sysfs_procfs_seq_ops);
	if (!error)
		((struct seq_file *)filp->private_data)->private =
			pde_data(inode);
	return error;
}

static int mtk_swpm_sysfs_procfs_close(
	struct inode *inode, struct file *filp)
{
	return seq_release(inode, filp);
}

static ssize_t mtk_swpm_sysfs_procfs_read(struct file *filp,
					char __user *userbuf,
					size_t count, loff_t *f_pos)
{
	return seq_read(filp, userbuf, count, f_pos);
}

static ssize_t mtk_swpm_sysfs_procfs_write(struct file *filp,
						const char __user *userbuf,
						size_t count, loff_t *f_pos)
{
	char BufFromUser[MTK_SWPM_SYSFS_BUF_WRITESZ];
	ssize_t bSz = -EINVAL;
	struct seq_file *sf = filp->private_data;
	struct mtk_swpm_sysfs_op *pOp = sf ? sf->private : NULL;

	count = min(count, sizeof(BufFromUser) - 1);

	memset(&BufFromUser[0], 0, sizeof(BufFromUser));
	if (copy_from_user(&BufFromUser[0], userbuf, count))
		return -EFAULT;

	if (pOp && pOp->fs_write)
		bSz = pOp->fs_write(&BufFromUser[0], count, pOp->priv);
	return bSz;
}

static const struct proc_ops mtk_swpmsysfs_proc_op = {
	.proc_open = mtk_swpm_sysfs_procfs_open,
	.proc_read = mtk_swpm_sysfs_procfs_read,
	.proc_write = mtk_swpm_sysfs_procfs_write,
	.proc_lseek = seq_lseek,
	.proc_release = mtk_swpm_sysfs_procfs_close,
};

#if MTK_SWPM_SYSFS_HAS_ENTRY
static int mtk_swpm_proc_root_get(void)
{
	struct proc_dir_entry *p = NULL;
	int ret = 0;

	if (IS_MTK_SWPM_SYS_HANDLE_VALID(&mtk_swpm_proc_root))
		return ret;

	p = proc_mkdir(MTK_SWPM_PROC_ROOT_NAME, NULL);

	if (p)
		mtk_swpm_proc_root._current = (void *)p;
	else
		ret = -EPERM;
	return ret;
}
#endif

int mtk_swpm_sysfs_entry_create_plat(const char *name,
		int mode, struct mtk_swpm_sysfs_handle *parent,
		struct mtk_swpm_sysfs_handle *handle)
{
	struct proc_dir_entry *pHandle = NULL;
	int bRet = 0;
	(void)mode;

	if (!handle)
		return -EINVAL;

#if MTK_SWPM_SYSFS_HAS_ENTRY
	bRet = mtk_swpm_proc_root_get();
#endif
	if (!bRet) {
		if (parent && parent->_current)
			pHandle = (struct proc_dir_entry *)parent->_current;
#if MTK_SWPM_SYSFS_HAS_ENTRY
		else
			pHandle = (struct proc_dir_entry *)
				  mtk_swpm_proc_root._current;
#endif

		if (pHandle)
			handle->_current =
				(void *)proc_mkdir(name, pHandle);
		else
			handle->_current =
				(void *)proc_mkdir(name, NULL);

		if (!handle->_current)
			bRet = -EPERM;
	}
	return bRet;
}

int mtk_swpm_sysfs_entry_node_add_plat(const char *name,
		int mode, const struct mtk_swpm_sysfs_op *op,
		struct mtk_swpm_sysfs_handle *parent,
		struct mtk_swpm_sysfs_handle *node)
{
	struct proc_dir_entry *c = NULL;
	struct proc_dir_entry *pHandle = NULL;
	int bRet = 0;

	if (!parent || !parent->_current) {
#if MTK_SWPM_SYSFS_HAS_ENTRY
		if (!mtk_swpm_proc_root_get()) {
			pHandle = (struct proc_dir_entry *)
				  mtk_swpm_proc_root._current;
		} else
			return -EINVAL;
#else
		return -EINVAL;
#endif
	} else
		pHandle =
			(struct proc_dir_entry *)parent->_current;

	c = proc_create_data(name, (umode_t)mode, pHandle,
			     &mtk_swpmsysfs_proc_op,
			     (void *)op);

	if (node)
		node->_current = (void *)c;
	if (!c)
		bRet = -ENOMEM;
	return bRet;
}

int mtk_swpm_sysfs_entry_node_remove_plat(
		struct mtk_swpm_sysfs_handle *node)
{
	int bRet = 0;

	if (!node)
		return -EINVAL;
	pr_info("FS remove %s\n", node->name);
	return bRet;
}

int mtk_swpm_sysfs_entry_group_create_plat(const char *name,
		int mode, struct mtk_swpm_sysfs_group *_group,
		struct mtk_swpm_sysfs_handle *parent,
		struct mtk_swpm_sysfs_handle *handle)
{
	int bRet = 0;
	int idx = 0;
	struct mtk_swpm_sysfs_handle Grouper;
	struct mtk_swpm_sysfs_handle *pGrouper = &Grouper;

	if (handle)
		pGrouper = handle;

	mtk_swpm_sysfs_entry_create_plat(name, mode, parent, pGrouper);

	if (_group && IS_MTK_SWPM_SYS_HANDLE_VALID(pGrouper)) {
		for (idx = 0;; ++idx) {
			if ((_group->attrs[idx] == NULL) ||
				(idx >= _group->attr_num))
				break;

			mtk_swpm_sysfs_entry_node_add_plat(
				_group->attrs[idx]->name
				, _group->attrs[idx]->mode
				, &_group->attrs[idx]->sysfs_op
				, pGrouper
				, NULL);
		}
	}

	return bRet;
}
