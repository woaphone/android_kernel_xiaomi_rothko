// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 *
 * SWPM QoS command transport over the upstream MT6989 tinysys SCMI
 * protocol (feature ID from the DT "scmi-qos" property).
 */

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/scmi_protocol.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/tinysys-scmi.h>

#include "mtk_qos_ipi.h"

static DEFINE_MUTEX(swpm_scmi_lock);
static u32 swpm_qos_feature_id;
static bool swpm_qos_id_valid;
static bool swpm_qos_enabled;
static bool swpm_qos_warned;

static int swpm_scmi_lookup_feature_locked(void)
{
	struct scmi_tinysys_info_st *info;
	int ret;

	if (swpm_qos_id_valid)
		return 0;

	info = get_scmi_tinysys_info();
	if (!info || !info->sdev || !info->sdev->dev.of_node)
		return -EPROBE_DEFER;

	ret = of_property_read_u32(info->sdev->dev.of_node, "scmi-qos",
				   &swpm_qos_feature_id);
	if (ret) {
		if (!swpm_qos_warned) {
			swpm_qos_warned = true;
			pr_notice("swpm: missing tinysys scmi-qos property (%d)\n",
				  ret);
		}
		return ret;
	}

	pr_info("swpm: tinysys scmi-qos feature id %u\n",
		swpm_qos_feature_id);
	swpm_qos_id_valid = true;
	return 0;
}

static int swpm_scmi_enable_qos_locked(void)
{
	struct scmi_tinysys_info_st *info;
	int ret;

	ret = swpm_scmi_lookup_feature_locked();
	if (ret)
		return ret;

	if (swpm_qos_enabled)
		return 0;

	info = get_scmi_tinysys_info();
	if (!info || !info->ph)
		return -EPROBE_DEFER;

	/*
	 * Match the 6.1 QoS initialize sequence.  The stock MT6989 stacks
	 * send this from both mtk_qos and mtk_gpu_qos, so the firmware
	 * treats it as idempotent.
	 */
	ret = scmi_tinysys_common_set(info->ph, swpm_qos_feature_id,
				      QOS_IPI_QOS_ENABLE, 0, 0, 0,
				      QOS_IPI_SCMI_SET);
	if (ret) {
		pr_info_ratelimited("swpm: scmi qos enable failed (%d)\n", ret);
		return ret;
	}
	swpm_qos_enabled = true;
	return 0;
}

/*
 * Compatibility entry point used by the ported 6.1 SWPM sources.  Returns
 * the ack data for GET commands, 0 for SET commands and -1 on failure,
 * matching the original mtk_qos helper contract.
 */
int qos_ipi_to_sspm_scmi_command(unsigned int cmd, unsigned int p1,
				 unsigned int p2, unsigned int p3,
				 unsigned int p4)
{
	struct scmi_tinysys_info_st *info;
	struct scmi_tinysys_status rvalue = {0};
	int ret = 0;
	int ack = 0;

	mutex_lock(&swpm_scmi_lock);

	ret = swpm_scmi_lookup_feature_locked();
	if (ret) {
		ack = -1;
		goto out;
	}

	/* Best effort: some firmware keeps QoS/SWPM services always enabled. */
	swpm_scmi_enable_qos_locked();

	info = get_scmi_tinysys_info();
	if (!info || !info->ph) {
		ret = -ENODEV;
		ack = -1;
		goto out;
	}

	if (cmd >= NR_QOS_IPI) {
		pr_info("swpm: invalid qos ipi cmd %u\n", cmd);
		ret = -EINVAL;
		ack = -1;
		goto out;
	}

	switch (p4) {
	case QOS_IPI_SCMI_SET:
		ret = scmi_tinysys_common_set(info->ph, swpm_qos_feature_id,
					      cmd, p1, p2, p3, p4);
		if (ret) {
			pr_info_ratelimited("swpm: scmi set cmd %u failed: %d\n",
					    cmd, ret);
			ack = -1;
			goto out;
		}
		ack = 0;
		break;
	case QOS_IPI_SCMI_GET:
		ret = scmi_tinysys_common_get(info->ph, swpm_qos_feature_id,
					      cmd, &rvalue);
		if (ret) {
			pr_info_ratelimited("swpm: scmi get cmd %u failed: %d\n",
					    cmd, ret);
			ack = -1;
			goto out;
		}
		if (!rvalue.r1) {
			pr_info_ratelimited("swpm: scmi get cmd %u empty ack\n",
					    cmd);
			ack = -1;
			goto out;
		}
		ack = (int)rvalue.r1;
		break;
	default:
		pr_info("swpm: invalid qos ipi mode %u\n", p4);
		ack = -1;
		break;
	}

out:
	mutex_unlock(&swpm_scmi_lock);
	return ack;
}
EXPORT_SYMBOL_GPL(qos_ipi_to_sspm_scmi_command);
