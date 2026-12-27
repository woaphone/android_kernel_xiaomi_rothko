// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2023 MediaTek Inc.
 */

#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/workqueue.h>

#include <mtk_qos_ipi.h>

#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
#include <sspm_reservedmem.h>
#endif

#include <mtk_swpm_common_sysfs.h>
#include <mtk_swpm_sysfs.h>
#include <swpm_dbg_common_v1.h>
#include <swpm_dbg_fs_common.h>
#include <swpm_module.h>
#include <swpm_v6989.h>
#include <swpm_v6989_ext.h>
#include <swpm_v6989_subsys.h>

/****************************************************************************
 *  Global Variables
 ****************************************************************************/
struct share_wrap *wrap_d;

/****************************************************************************
 *  Local Variables
 ****************************************************************************/
static unsigned int swpm_init_state;
static bool swpm_ext_inited;
static bool swpm_timer_ready;

#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
/* share dram for subsys related table communication */
static phys_addr_t rec_phys_addr, rec_virt_addr;
static unsigned long long rec_size;
#endif

static DEFINE_MUTEX(swpm_init_lock);

static void swpm_init_retry(struct work_struct *work);
static DECLARE_WORK(swpm_init_retry_work, swpm_init_retry);

static void swpm_probe_retry_work_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(swpm_probe_retry_work, swpm_probe_retry_work_fn);

/****************************************************************************
 *  Static Function
 ****************************************************************************/
static void swpm_send_enable_ipi(unsigned int type, unsigned int enable)
{
#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
	struct qos_ipi_data qos_d;

	qos_d.cmd = QOS_IPI_SWPM_ENABLE;
	qos_d.u.swpm_enable.type = type;
	qos_d.u.swpm_enable.enable = enable;
	qos_ipi_to_sspm_scmi_command(qos_d.cmd, type, enable, 0,
				     QOS_IPI_SCMI_SET);
#endif
}

static void swpm_try_ext_init(void)
{
	if (swpm_ext_inited)
		return;
	if (!swpm_init_state || !wrap_d)
		return;

	swpm_ext_inited = true;
	swpm_v6989_ext_init();
}

#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
static void swpm_send_init_ipi(unsigned int addr, unsigned int size,
			       unsigned int ch_num)
{
	unsigned int offset;

	mutex_lock(&swpm_init_lock);
	if (swpm_init_state) {
		mutex_unlock(&swpm_init_lock);
		return;
	}

	offset = swpm_set_and_get_cmd(addr, size, 0, SWPM_COMMON_INIT);

	if (offset == (unsigned int)-1) {
		pr_info_ratelimited("swpm: qos ipi not ready init fail\n");
		goto error;
	} else if (offset == 0) {
		pr_info_ratelimited("swpm: share sram init fail\n");
		goto error;
	} else {
		pr_info("swpm init offset = 0x%x\n", offset);
	}

	/* get wrapped sram address */
	wrap_d = (struct share_wrap *)sspm_sbuf_get(offset);

	/* exception control for illegal sbuf request */
	if (!wrap_d) {
		pr_notice("swpm: share sram offset fail\n");
		goto error;
	}

	swpm_init_state = 1;
	swpm_try_ext_init();
	mutex_unlock(&swpm_init_lock);
	return;

error:
	swpm_init_state = 0;
	mutex_unlock(&swpm_init_lock);
}
#endif

static inline void swpm_pass_to_sspm(void)
{
#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
	swpm_send_init_ipi((unsigned int)(rec_phys_addr & 0xFFFFFFFF),
			   (unsigned int)(rec_size & 0xFFFFFFFF), 2);
#endif
}

static void swpm_init_retry(struct work_struct *work)
{
#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
	if (!swpm_init_state)
		swpm_pass_to_sspm();
#endif
}

static void swpm_probe_retry_work_fn(struct work_struct *work)
{
	int ret;

	if (swpm_init_state)
		return;

	ret = swpm_v6989_init();
	if (!ret && swpm_init_state)
		pr_info("swpm: init success after retry\n");
}

static void swpm_log_loop(struct timer_list *t)
{
	/* initialization retry */
	if (!swpm_init_state)
		schedule_work(&swpm_init_retry_work);

	swpm_v6989_power_log();

	swpm_call_event_notifier(SWPM_LOG_DATA_NOTIFY, NULL);

	mod_timer(t, jiffies + msecs_to_jiffies(swpm_log_interval_ms));
}

/* critical section function */
static void swpm_timer_init(void)
{
	swpm_lock(&swpm_mutex);

	if (!swpm_timer_ready) {
		swpm_timer.function = swpm_log_loop;
		timer_setup(&swpm_timer, swpm_log_loop, TIMER_DEFERRABLE);
		swpm_timer_ready = true;
	}

	swpm_unlock(&swpm_mutex);
}

/***************************************************************************
 *  API
 ***************************************************************************/
void swpm_set_enable(unsigned int type, unsigned int enable)
{
	if (!swpm_init_state
	    || (type != ALL_SWPM_TYPE && type >= NR_SWPM_TYPE))
		return;

	if (type == ALL_SWPM_TYPE) {
		int i;

		for_each_pwr_mtr(i) {
			if (enable) {
				if (swpm_get_status(i))
					continue;
				swpm_set_status(i);
			} else {
				if (!swpm_get_status(i))
					continue;
				swpm_clr_status(i);
			}
		}
		swpm_send_enable_ipi(type, enable);
	} else if (type < NR_SWPM_TYPE) {
		if (enable && !swpm_get_status(type))
			swpm_set_status(type);
		else if (!enable && swpm_get_status(type))
			swpm_clr_status(type);

		swpm_send_enable_ipi(type, enable);
	}
}

int swpm_v6989_init(void)
{
	if (swpm_init_state && swpm_timer_ready)
		return 0;

#if IS_ENABLED(CONFIG_MTK_TINYSYS_SSPM_SUPPORT)
	rec_phys_addr = 0;
	rec_virt_addr = 0;
	rec_size = 0;

	swpm_get_rec_addr(&rec_phys_addr,
			  &rec_virt_addr,
			  &rec_size);

	if (!rec_virt_addr) {
		pr_info_ratelimited("swpm: waiting for SSPM SWPM reserved memory\n");
		schedule_delayed_work(&swpm_probe_retry_work,
				      msecs_to_jiffies(200));
		return -EAGAIN;
	}

	pr_debug("swpm: rec_virt_addr = 0x%llx, size = %llu\n",
		 (unsigned long long)rec_virt_addr, rec_size);

	if (!swpm_init_state)
		swpm_pass_to_sspm();

	if (!swpm_init_state) {
		/* SCMI/QoS may not be ready yet; the timer is not running. */
		schedule_delayed_work(&swpm_probe_retry_work,
				      msecs_to_jiffies(500));
	}
#else
	return -ENODEV;
#endif

	/* Only setup timer function */
	swpm_timer_init();
	return swpm_init_state ? 0 : -EAGAIN;
}

bool swpm_v6989_is_ready(void)
{
	return swpm_init_state && swpm_timer_ready;
}
EXPORT_SYMBOL_GPL(swpm_v6989_is_ready);

void swpm_v6989_exit(void)
{
	cancel_delayed_work_sync(&swpm_probe_retry_work);

	swpm_lock(&swpm_mutex);

	if (swpm_timer_ready) {
		timer_delete_sync(&swpm_timer);
		swpm_timer_ready = false;
	}
	if (swpm_init_state)
		swpm_set_enable(ALL_SWPM_TYPE, 0);

	swpm_unlock(&swpm_mutex);

	if (swpm_ext_inited) {
		swpm_ext_inited = false;
		swpm_v6989_ext_exit();
	}
}
