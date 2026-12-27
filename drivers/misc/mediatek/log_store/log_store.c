// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2019 MediaTek Inc.
 */

#include <linux/device.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/uaccess.h>
#include <asm/memory.h>
#include "log_store_kernel.h"

static struct sram_log_header *sram_header;
static int sram_log_store_status = BUFF_NOT_READY;
static int dram_log_store_status = BUFF_NOT_READY;
static char *pbuff;
static size_t pbuff_size;
static struct pl_lk_log *dram_curlog_header;
static struct dram_buf_header *sram_dram_buff;
static bool early_log_disable;
static struct proc_dir_entry *entry;
static u32 last_boot_phase = FLAG_INVALID;
static struct regmap *map;
static u32 pmic_addr;
static bool notifiers_registered;

#define LOG_BLOCK_SIZE (512)
#define EXPDB_LOG_SIZE (2 * 1024 * 1024)
#define EMMC_LOG_BUF_SIZE (0x200000)

bool get_pmic_interface(void)
{
	struct device_node *np, *child;
	struct platform_device *pmic_pdev;
	unsigned int reg_val = 0;

	if (pmic_addr == 0)
		return false;

	np = of_find_node_by_name(NULL, "pmic");
	if (!np) {
		pr_err("log_store: pmic node not found.\n");
		return false;
	}

	child = of_get_next_child(np, NULL);
	of_node_put(np);
	if (!child) {
		pr_err("log_store: pmic child node not found.\n");
		return false;
	}

	pmic_pdev = of_find_device_by_node(child);
	of_node_put(child);
	if (!pmic_pdev) {
		pr_err("log_store: pmic child device not found.\n");
		return false;
	}

	if (pmic_pdev->dev.parent)
		map = dev_get_regmap(pmic_pdev->dev.parent, NULL);
	put_device(&pmic_pdev->dev);
	if (!map) {
		pr_err("log_store: pmic regmap not found.\n");
		return false;
	}

	regmap_read(map, pmic_addr, &reg_val);
	pr_info("log_store: read pmic register value 0x%x.\n", reg_val);
	return true;
}
EXPORT_SYMBOL_GPL(get_pmic_interface);

u32 set_pmic_boot_phase(u32 boot_phase)
{
	unsigned int reg_val = 0;
	int ret;

	if (!map && !get_pmic_interface())
		return (u32)-1;

	boot_phase = boot_phase & BOOT_PHASE_MASK;
	ret = regmap_read(map, pmic_addr, &reg_val);
	if (ret == 0) {
		reg_val = reg_val & (BOOT_PHASE_MASK << LAST_BOOT_PHASE_SHIFT);
		reg_val |= boot_phase;
		ret = regmap_write(map, pmic_addr, reg_val);
		pr_info("log_store: write pmic value 0x%x, ret %d.\n",
			reg_val, ret);
	}

	return (u32)ret;
}
EXPORT_SYMBOL_GPL(set_pmic_boot_phase);

u32 get_pmic_boot_phase(void)
{
	unsigned int reg_val = 0;
	int ret;

	if (!map && !get_pmic_interface())
		return (u32)-1;

	ret = regmap_read(map, pmic_addr, &reg_val);
	if (ret == 0) {
		reg_val = (reg_val >> LAST_BOOT_PHASE_SHIFT) & BOOT_PHASE_MASK;
		last_boot_phase = reg_val;
		return reg_val;
	}

	return (u32)-1;
}
EXPORT_SYMBOL_GPL(get_pmic_boot_phase);

/* set the flag whether store log to emmc in next boot phase in pl */
void store_log_to_emmc_enable(bool value)
{
	if (!sram_header || !sram_dram_buff) {
		pr_notice("%s: sram dram buff is NULL.\n", __func__);
		return;
	}

	if (value) {
		sram_dram_buff->flag |= NEED_SAVE_TO_EMMC;
	} else {
		sram_dram_buff->flag &= ~NEED_SAVE_TO_EMMC;
		sram_header->reboot_count = 0;
		sram_header->save_to_emmc = 0;
	}

	pr_notice("log_store: sram_dram_buff flag 0x%x, reboot count %u, %u.\n",
		  sram_dram_buff->flag, sram_header->reboot_count,
		  sram_header->save_to_emmc);
}
EXPORT_SYMBOL_GPL(store_log_to_emmc_enable);

void set_boot_phase(u32 step)
{
	if (!sram_header)
		return;

	if (sram_header->reserve[SRAM_PMIC_BOOT_PHASE] == FLAG_ENABLE) {
		set_pmic_boot_phase(step);
		if (last_boot_phase == 0)
			get_pmic_boot_phase();
	}

	sram_header->reserve[SRAM_HISTORY_BOOT_PHASE] &= ~BOOT_PHASE_MASK;
	sram_header->reserve[SRAM_HISTORY_BOOT_PHASE] |= step & BOOT_PHASE_MASK;
}
EXPORT_SYMBOL_GPL(set_boot_phase);

u32 get_last_boot_phase(void)
{
	return last_boot_phase;
}
EXPORT_SYMBOL_GPL(get_last_boot_phase);

void log_store_bootup(void)
{
	/* Boot up finish, don't save log to emmc in next boot. */
	store_log_to_emmc_enable(false);
	set_boot_phase(BOOT_PHASE_ANDROID);
	/* store printk log buff information to DRAM */
	store_printk_buff();
}
EXPORT_SYMBOL_GPL(log_store_bootup);

static int pl_lk_log_show(struct seq_file *m, void *v)
{
	if (!sram_header || !dram_curlog_header || !pbuff) {
		seq_puts(m, "log buff is null.\n");
		return 0;
	}

	seq_printf(m, "show buff sig 0x%x, size 0x%x,pl size 0x%x, lk size 0x%x, last_boot step 0x%x!\n",
		   dram_curlog_header->sig, dram_curlog_header->buff_size,
		   dram_curlog_header->sz_pl, dram_curlog_header->sz_lk,
		   sram_header->reserve[SRAM_HISTORY_BOOT_PHASE] ?
		   sram_header->reserve[SRAM_HISTORY_BOOT_PHASE] : last_boot_phase);

	if (dram_log_store_status == BUFF_READY) {
		u64 total_len = (u64)dram_curlog_header->off_pl +
				(u64)dram_curlog_header->sz_pl +
				(u64)dram_curlog_header->sz_lk;

		if (total_len <= dram_curlog_header->buff_size &&
		    total_len <= pbuff_size)
			seq_write(m, pbuff, (size_t)total_len);
	}

	return 0;
}

static int pl_lk_file_open(struct inode *inode, struct file *file)
{
	return single_open(file, pl_lk_log_show, pde_data(inode));
}

static ssize_t pl_lk_file_write(struct file *filp,
				const char __user *ubuf, size_t cnt,
				loff_t *data)
{
	char buf[64];
	unsigned long val;
	int ret;

	if (cnt >= sizeof(buf))
		return -EINVAL;

	if (copy_from_user(buf, ubuf, cnt))
		return -EFAULT;

	buf[cnt] = '\0';
	ret = kstrtoul(buf, 10, &val);
	if (ret < 0)
		return ret;

	switch (val) {
	case 0:
		log_store_bootup();
		break;
	default:
		break;
	}

	return cnt;
}

static int logstore_pm_notify(struct notifier_block *notify_block,
			      unsigned long mode, void *unused)
{
	switch (mode) {
	case PM_HIBERNATION_PREPARE:
	case PM_SUSPEND_PREPARE:
	case PM_RESTORE_PREPARE:
		set_boot_phase(BOOT_PHASE_PRE_SUSPEND);
		break;

	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		set_boot_phase(BOOT_PHASE_EXIT_RESUME);
		break;
	default:
		break;
	}
	return 0;
}

static struct notifier_block logstore_pm_nb = {
	.notifier_call = logstore_pm_notify,
};

static const struct proc_ops pl_lk_file_ops = {
	.proc_open = pl_lk_file_open,
	.proc_write = pl_lk_file_write,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

struct logstore_tag_bootmode {
	u32 size;
	u32 tag;
	u32 bootmode;
	u32 boottype;
};

#define NORMAL_BOOT_MODE 0

static unsigned int get_boot_mode_from_dts(void)
{
	struct device_node *np_chosen;
	const struct logstore_tag_bootmode *tag;
	unsigned int bootmode = NORMAL_BOOT_MODE;
	int len = 0;

	np_chosen = of_find_node_by_path("/chosen");
	if (!np_chosen)
		np_chosen = of_find_node_by_path("/chosen@0");
	if (!np_chosen) {
		pr_notice("log_store: warning: not find node: '/chosen'\n");
		return NORMAL_BOOT_MODE;
	}

	tag = of_get_property(np_chosen, "atag,boot", &len);
	if (!tag || len < (int)sizeof(*tag)) {
		pr_notice("log_store: not find valid tag: 'atag,boot'\n");
		of_node_put(np_chosen);
		return NORMAL_BOOT_MODE;
	}

	bootmode = tag->bootmode;
	pr_notice("log_store: bootmode: 0x%x boottype: 0x%x.\n",
		  tag->bootmode, tag->boottype);
	of_node_put(np_chosen);

	return bootmode;
}

static int logstore_reset(struct notifier_block *nb, unsigned long action,
			  void *data)
{
	if (!data || !sram_header)
		return 0;

	if (sram_header->reboot_count != 0 && !strcmp((char *)data, "shell"))
		store_log_to_emmc_enable(false);

	return 0;
}

static struct notifier_block logstore_reboot_notify = {
	.notifier_call = logstore_reset,
};

static int __init log_store_late_init(void)
{
	if (!sram_header || !sram_dram_buff || !dram_curlog_header ||
	    sram_log_store_status != BUFF_READY) {
		pr_notice("log_store: sram header DRAM buff is null.\n");
		dram_log_store_status = BUFF_ALLOC_ERROR;
		return 0;
	}

	if (!notifiers_registered) {
		register_pm_notifier(&logstore_pm_nb);
		register_reboot_notifier(&logstore_reboot_notify);
		notifiers_registered = true;
	}
	set_boot_phase(BOOT_PHASE_KERNEL);

	if (get_boot_mode_from_dts() != NORMAL_BOOT_MODE)
		store_log_to_emmc_enable(false);

	if (!sram_dram_buff->buf_addr || !sram_dram_buff->buf_size) {
		pr_notice("log_store: DRAM buff is null.\n");
		dram_log_store_status = BUFF_ALLOC_ERROR;
		return 0;
	}
	pr_notice("log_store: sram_dram_buff addr 0x%llx, size 0x%x.\n",
		  sram_dram_buff->buf_addr, sram_dram_buff->buf_size);

	/*
	 * The PL/LK log buffer is reserved System RAM (mblock-13-log_store).
	 * memremap(..., MEMREMAP_WC) is rejected for System RAM by the generic
	 * memremap() check (WARN at kernel/iomem.c) so /proc/pl_lk is never
	 * created. Use the write-back mapping so it resolves through the direct
	 * map of this reserved region, matching how the buffer is read here.
	 */
	pbuff = memremap(sram_dram_buff->buf_addr,
			 sram_dram_buff->buf_size, MEMREMAP_WB);
	pr_notice("[PHY layout]log_store_mem:0x%08llx-0x%08llx (0x%llx)\n",
		  (unsigned long long)sram_dram_buff->buf_addr,
		  (unsigned long long)sram_dram_buff->buf_addr +
		  sram_dram_buff->buf_size - 1,
		  (unsigned long long)sram_dram_buff->buf_size);
	if (!pbuff) {
		pr_notice("log_store: memremap dram buff failed.\n");
		dram_log_store_status = BUFF_ERROR;
		return -ENOMEM;
	}
	pbuff_size = sram_dram_buff->buf_size;

	/* check buff flag */
	if (dram_curlog_header->sig != LOG_STORE_SIG) {
		pr_notice("log_store: log sig: 0x%x.\n",
			  dram_curlog_header->sig);
		dram_log_store_status = BUFF_ERROR;
		return 0;
	}

	dram_log_store_status = BUFF_READY;
	pr_notice("log_store: buff %p, sig %x size %x pl %x, sz %x lk %x, sz %x p %x, l %x\n",
		  pbuff, dram_curlog_header->sig,
		  dram_curlog_header->buff_size,
		  dram_curlog_header->off_pl, dram_curlog_header->sz_pl,
		  dram_curlog_header->off_lk, dram_curlog_header->sz_lk,
		  dram_curlog_header->pl_flag, dram_curlog_header->lk_flag);

	entry = proc_create("pl_lk", 0664, NULL, &pl_lk_file_ops);
	if (!entry) {
		pr_notice("log_store: failed to create proc entry\n");
		return -ENOMEM;
	}

	return 0;
}

/* need mapping virtual address to phy address */
void store_printk_buff(void)
{
#if IS_BUILTIN(CONFIG_MTK_DRAM_LOG_STORE)
	char *buff;
	u32 buff_size;

	if (!sram_dram_buff) {
		pr_notice("log_store: sram_dram_buff is null.\n");
		return;
	}

	buff = log_buf_addr_get();
	buff_size = log_buf_len_get();
	if (!buff || !buff_size)
		return;

	sram_dram_buff->klog_addr = __virt_to_phys_nodebug((unsigned long)buff);
	sram_dram_buff->klog_size = buff_size;
	if (buff_size > EMMC_LOG_BUF_SIZE / 4)
		sram_dram_buff->klog_size = EMMC_LOG_BUF_SIZE / 4;

	if (!early_log_disable)
		sram_dram_buff->flag |= BUFF_EARLY_PRINTK;
	pr_notice("log_store: printk_buff addr:0x%llx, sz:0x%x, buff-flag:0x%x.\n",
		  sram_dram_buff->klog_addr,
		  sram_dram_buff->klog_size,
		  sram_dram_buff->flag);
#endif
}
EXPORT_SYMBOL_GPL(store_printk_buff);

void disable_early_log(void)
{
	pr_notice("log_store: %s.\n", __func__);
	early_log_disable = true;
	if (!sram_dram_buff) {
		pr_notice("log_store: sram_dram_buff is null.\n");
		return;
	}

	sram_dram_buff->flag &= ~BUFF_EARLY_PRINTK;
}
EXPORT_SYMBOL_GPL(disable_early_log);

int dt_get_log_store(struct mem_desc_ls *data)
{
	const struct mem_desc_ls *sram_ls;
	struct device_node *np_chosen, *np_logstore;
	int len = 0;

	if (!data)
		return 0;

	np_logstore = of_find_node_by_name(NULL, "logstore");
	if (np_logstore) {
		of_property_read_u32(np_logstore, "pmic-register", &pmic_addr);
		pr_notice("log_store: get address 0x%x.\n", pmic_addr);
		of_node_put(np_logstore);
	} else {
		pr_info("log_store: can't get pmic address.\n");
	}

	np_chosen = of_find_node_by_path("/chosen");
	if (!np_chosen)
		np_chosen = of_find_node_by_path("/chosen@0");
	if (!np_chosen)
		return 0;

	sram_ls = of_get_property(np_chosen, "log_store", &len);
	if (sram_ls && len >= (int)sizeof(*sram_ls)) {
		memcpy(data, sram_ls, sizeof(*data));
		pr_notice("log_store: [DT] log_store: 0x%x@0x%x\n",
			  data->addr, data->size);
		of_node_put(np_chosen);
		return 1;
	}

	of_node_put(np_chosen);
	return 0;
}
EXPORT_SYMBOL_GPL(dt_get_log_store);

void *get_sram_header(void)
{
	if (sram_header && sram_header->sig == SRAM_HEADER_SIG)
		return sram_header;
	return NULL;
}
EXPORT_SYMBOL_GPL(get_sram_header);

static int __init log_store_early_init(void)
{
	struct mem_desc_ls sram_ls = { 0 };

	if (dt_get_log_store(&sram_ls))
		pr_info("log_store: get ok, sram addr:0x%x, size:0x%x\n",
			sram_ls.addr, sram_ls.size);
	else
		pr_info("log_store: dt /chosen/log_store not found, using fallback\n");

	if (!sram_ls.addr)
		sram_ls.addr = CONFIG_MTK_DRAM_LOG_STORE_ADDR;
	if (!sram_ls.size)
		sram_ls.size = CONFIG_MTK_DRAM_LOG_STORE_SIZE;

	if (!sram_ls.addr || sram_ls.size < sizeof(struct sram_log_header)) {
		pr_notice("log_store: invalid sram desc addr:0x%x size:0x%x\n",
			  sram_ls.addr, sram_ls.size);
		sram_log_store_status = BUFF_ERROR;
		return 0;
	}

	sram_header = memremap(sram_ls.addr, sram_ls.size, MEMREMAP_WC);
	if (!sram_header) {
		pr_notice("log_store: memremap sram failed (0x%x, 0x%x)\n",
			  sram_ls.addr, sram_ls.size);
		sram_log_store_status = BUFF_ERROR;
		return 0;
	}

	pr_notice("log_store: sram header address %p.\n", sram_header);
	if (sram_header->sig != SRAM_HEADER_SIG) {
		pr_notice("log_store: sram header sig 0x%x.\n",
			  sram_header->sig);
		sram_log_store_status = BUFF_ERROR;
		memunmap(sram_header);
		sram_header = NULL;
		return 0;
	}

	dram_curlog_header = &sram_header->dram_curlog_header;
	sram_dram_buff = &sram_header->dram_buf;
	if (sram_dram_buff->sig != DRAM_HEADER_SIG) {
		pr_notice("log_store: sram header DRAM sig error 0x%x\n",
			  sram_dram_buff->sig);
		sram_log_store_status = BUFF_ERROR;
		sram_dram_buff = NULL;
		dram_curlog_header = NULL;
		memunmap(sram_header);
		sram_header = NULL;
		return 0;
	}

	sram_log_store_status = BUFF_READY;
	if (sram_header->reserve[SRAM_BLOCK_SIZE] == 0 ||
	    sram_header->reserve[SRAM_BLOCK_SIZE] > EXPDB_LOG_SIZE)
		sram_header->reserve[SRAM_BLOCK_SIZE] = LOG_BLOCK_SIZE;

	pr_notice("log_store: sig 0x%x flag 0x%x addr 0x%llx size 0x%x offsize 0x%x point 0x%x\n",
		  sram_dram_buff->sig, sram_dram_buff->flag,
		  sram_dram_buff->buf_addr, sram_dram_buff->buf_size,
		  sram_dram_buff->buf_offsize, sram_dram_buff->buf_point);

#ifdef MODULE
	return log_store_late_init();
#else
	return 0;
#endif
}

#ifdef MODULE
static void __exit log_store_exit(void)
{
	if (entry)
		proc_remove(entry);

	if (notifiers_registered) {
		unregister_pm_notifier(&logstore_pm_nb);
		unregister_reboot_notifier(&logstore_reboot_notify);
		notifiers_registered = false;
	}

	if (pbuff) {
		memunmap(pbuff);
		pbuff = NULL;
		pbuff_size = 0;
	}

	if (sram_header) {
		memunmap(sram_header);
		sram_header = NULL;
		sram_dram_buff = NULL;
		dram_curlog_header = NULL;
	}
}

module_init(log_store_early_init);
module_exit(log_store_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek LogStore Driver");
MODULE_AUTHOR("MediaTek Inc.");
#else
early_initcall(log_store_early_init);
late_initcall(log_store_late_init);
#endif
