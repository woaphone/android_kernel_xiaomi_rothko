// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 * Author Wy Chuang<wy.chuang@mediatek.com>
 */

#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>

#include <tcpci_core.h>
#include <tcpm.h>
#include "adapter_class.h"

struct info_notifier_block {
	struct notifier_block nb;
	struct mtk_pd_adapter_info *info;
};

struct mtk_pd_adapter_info {
	struct device *dev;
	int active_idx;
	struct mutex idx_lock;
	u32 nr_port;
	unsigned int nr_notifiers;
	struct tcpc_device **tcpc;
	int *pd_type;
	struct info_notifier_block *pd_nb;
	bool force_cv;
	struct adapter_device *adapter;
};

struct apdo_pps_range {
	u32 prog_mv;
	u32 min_mv;
	u32 max_mv;
};

static struct apdo_pps_range apdo_pps_tbl[] = {
	{5000, 3300, 5900},	/* 5V Prog */
	{9000, 3300, 11000},	/* 9V Prog */
	{15000, 3300, 16000},	/* 15 VProg */
	{20000, 3300, 21000},	/* 20V Prog */
};

static inline int to_mtk_adapter_ret(int tcpm_ret)
{
	switch (tcpm_ret) {
	case TCP_DPM_RET_SUCCESS:
		return MTK_ADAPTER_OK;
	case TCP_DPM_RET_NOT_SUPPORT:
		return MTK_ADAPTER_NOT_SUPPORT;
	case TCP_DPM_RET_TIMEOUT:
		return MTK_ADAPTER_TIMEOUT;
	case TCP_DPM_RET_REJECT:
		return MTK_ADAPTER_REJECT;
	default:
		return MTK_ADAPTER_ERROR;
	}
}

enum mtk_pd_connect_type {
	MTK_PD_CONNECT_NONE,
	MTK_PD_CONNECT_HARD_RESET,
	MTK_PD_CONNECT_SOFT_RESET,
	MTK_PD_CONNECT_PE_READY_SNK,
	MTK_PD_CONNECT_PE_READY_SNK_PD30,
	MTK_PD_CONNECT_PE_READY_SNK_APDO,
	MTK_PD_CONNECT_TYPEC_ONLY_SNK,
};

static enum mtk_pd_connect_type pd_connect_tbl[] = {
	MTK_PD_CONNECT_NONE,
	MTK_PD_CONNECT_TYPEC_ONLY_SNK,
	MTK_PD_CONNECT_TYPEC_ONLY_SNK,
	MTK_PD_CONNECT_NONE,
	MTK_PD_CONNECT_PE_READY_SNK,
	MTK_PD_CONNECT_NONE,
	MTK_PD_CONNECT_PE_READY_SNK_PD30,
	MTK_PD_CONNECT_NONE,
	MTK_PD_CONNECT_PE_READY_SNK_APDO,
	MTK_PD_CONNECT_HARD_RESET,
	MTK_PD_CONNECT_SOFT_RESET,
	MTK_PD_CONNECT_TYPEC_ONLY_SNK,
	MTK_PD_CONNECT_TYPEC_ONLY_SNK,
};

static int pd_type_to_adapter_event(int pd_type)
{
	switch (pd_type) {
	case MTK_PD_CONNECT_TYPEC_ONLY_SNK:
		return TA_DETECT_FAIL;
	case MTK_PD_CONNECT_PE_READY_SNK:
	case MTK_PD_CONNECT_PE_READY_SNK_PD30:
	case MTK_PD_CONNECT_PE_READY_SNK_APDO:
		return TA_ATTACH;
	case MTK_PD_CONNECT_HARD_RESET:
		return TA_HARD_RESET;
	case MTK_PD_CONNECT_SOFT_RESET:
		return TA_SOFT_RESET;
	default:
		return TA_DETACH;
	}
}

static int pd_type_to_cap_type(int pd_type)
{
	switch (pd_type) {
	case MTK_PD_CONNECT_PE_READY_SNK:
	case MTK_PD_CONNECT_PE_READY_SNK_PD30:
		return MTK_PD;
	case MTK_PD_CONNECT_PE_READY_SNK_APDO:
		return MTK_PD_APDO;
	default:
		break;
	}
	return MTK_CAP_TYPE_UNKNOWN;
}

static void find_active_idx_and_notification(struct mtk_pd_adapter_info *info,
					     int report_idx)
{
	int i = 0, active_idx = 0, pre_active_idx = info->active_idx;
	struct adapter_device *adapter = info->adapter;
	unsigned long evt;

	/* lower index has higher priority */
	for (i = 0; i < info->nr_port; i++) {
		if (info->pd_type[i] != MTK_PD_CONNECT_NONE) {
			active_idx = i;
			break;
		}
	}
	if (i >= info->nr_port)
		active_idx = pre_active_idx;
	evt = pd_type_to_adapter_event(info->pd_type[active_idx]);

	if (active_idx != pre_active_idx) {
		if (info->pd_type[pre_active_idx] != MTK_PD_CONNECT_NONE)
			tcpm_reset_pd_charging_policy(
					info->tcpc[pre_active_idx], NULL);
		if (info->pd_type[pre_active_idx] != MTK_PD_CONNECT_NONE ||
		    report_idx == pre_active_idx)
			srcu_notifier_call_chain(&adapter->evt_nh,
						 MTK_PD_CONNECT_NONE,
						 &pre_active_idx);
		srcu_notifier_call_chain(&adapter->evt_nh, evt, &active_idx);
	} else if (report_idx == active_idx) {
		srcu_notifier_call_chain(&adapter->evt_nh, evt, &active_idx);
	}

	info->active_idx = active_idx;
}

static void pd_reset_xiaomi_state(struct adapter_device *adapter)
{
	if (!adapter)
		return;
	adapter->adapter_svid = 0;
	adapter->adapter_id = 0;
	adapter->adapter_fw_ver = 0;
	adapter->adapter_hw_ver = 0;
	adapter->uvdm_state = USBPD_UVDM_DISCONNECT;
	adapter->verifed = false;
	adapter->verify_process = false;
	adapter->verify_done = false;
	memset(&adapter->vdm_data, 0, sizeof(adapter->vdm_data));
	memset(adapter->received_pdos, 0, sizeof(adapter->received_pdos));
}

static void pd_report_connect_state(struct mtk_pd_adapter_info *info, int idx, u8 state)
{
	if (state >= ARRAY_SIZE(pd_connect_tbl))
		info->pd_type[idx] = MTK_PD_CONNECT_NONE;
	else
		info->pd_type[idx] = pd_connect_tbl[state];
	if (state == PD_CONNECT_NONE)
		pd_reset_xiaomi_state(info->adapter);
	else if (state == PD_CONNECT_PE_READY_SNK || state == PD_CONNECT_PE_READY_SNK_PD30 ||
		 state == PD_CONNECT_PE_READY_SNK_APDO)
		info->adapter->uvdm_state = USBPD_UVDM_CONNECT;
	find_active_idx_and_notification(info, idx);
}

static void pd_handle_cvdm_response(struct mtk_pd_adapter_info *info,
				    const struct tcp_ny_cvdm *cvdm)
{
	struct adapter_device *adapter = info->adapter;
	u32 vdm_hdr;
	u16 svid;
	u8 cmd;
	int i;

	if (!adapter)
		return;

	if (!cvdm->ack || cvdm->cnt < 1) {
		dev_info(info->dev, "%s: cvdm nak/empty ack=%d cnt=%u\n",
			 __func__, cvdm->ack, cvdm->cnt);
		adapter->uvdm_state = USBPD_UVDM_NAN_ACK;
		return;
	}

	vdm_hdr = cvdm->data[0];
	svid = (vdm_hdr >> 16) & 0xffff;
	cmd = vdm_hdr & 0xff;
	if (svid != XIAOMI_USB_VID && svid != XIAOMI_USB_VID_ALT) {
		dev_info(info->dev, "%s: ignore non-xiaomi svid=0x%04x\n",
			 __func__, svid);
		return;
	}

	dev_info(info->dev, "%s: svid=0x%04x cmd=%u cnt=%u\n",
		 __func__, svid, cmd, cvdm->cnt);

	switch (cmd) {
	case USBPD_UVDM_CHARGER_VERSION:
		if (cvdm->cnt >= 2)
			adapter->vdm_data.ta_version = cvdm->data[1];
		break;
	case USBPD_UVDM_CHARGER_VOLTAGE:
		if (cvdm->cnt >= 2)
			adapter->vdm_data.ta_voltage =
				(cvdm->data[1] & 0xffff) * 10 * 1000;
		break;
	case USBPD_UVDM_CHARGER_TEMP:
		if (cvdm->cnt >= 2)
			adapter->vdm_data.ta_temp =
				(cvdm->data[1] & 0xffff) * 10;
		break;
	case USBPD_UVDM_SESSION_SEED:
		if (cvdm->cnt >= 5) {
			for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
				adapter->vdm_data.s_secert[i] = cvdm->data[i + 1];
		}
		break;
	case USBPD_UVDM_AUTHENTICATION:
		if (cvdm->cnt >= 5) {
			for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
				adapter->vdm_data.digest[i] = cvdm->data[i + 1];
		}
		break;
	case USBPD_UVDM_REVERSE_AUTHEN:
		if (cvdm->cnt >= 2)
			adapter->vdm_data.reauth = !!(cvdm->data[1] & 0xffff);
		break;
	case USBPD_UVDM_VERIFIED:
	case USBPD_UVDM_REMOVE_COMPENSATION:
	default:
		break;
	}
	adapter->uvdm_state = cmd;
}

static int pd_tcp_notifier_call(struct notifier_block *nb,
				unsigned long event, void *data)
{
	struct tcp_notify *noti = data;
	struct info_notifier_block *pd_nb =
		container_of(nb, struct info_notifier_block, nb);
	struct mtk_pd_adapter_info *info = pd_nb->info;
	struct adapter_device *adapter = info->adapter;
	int idx = pd_nb - info->pd_nb;
	uint8_t old_state = TYPEC_UNATTACHED, new_state = TYPEC_UNATTACHED;

	dev_info(info->dev, "%s: port:%d event:%lu\n", __func__, idx, event);

	switch (event) {
	case TCP_NOTIFY_PD_STATE:
		dev_info(info->dev, "%s: pd state = %d\n",
			 __func__, noti->pd_state.connected);
		mutex_lock(&info->idx_lock);
		pd_report_connect_state(info, idx, noti->pd_state.connected);
		mutex_unlock(&info->idx_lock);
		break;
	case TCP_NOTIFY_TYPEC_STATE:
		old_state = noti->typec_state.old_state;
		new_state = noti->typec_state.new_state;

		if (old_state == TYPEC_UNATTACHED &&
		    (new_state == TYPEC_ATTACHED_NORP_SRC ||
		     new_state == TYPEC_ATTACHED_CUSTOM_SRC ||
		     new_state == TYPEC_ATTACHED_DBGACC_SNK)) {
			mutex_lock(&info->idx_lock);
			info->pd_type[idx] = MTK_PD_CONNECT_TYPEC_ONLY_SNK;
			find_active_idx_and_notification(info, idx);
			mutex_unlock(&info->idx_lock);
		} else if ((old_state == TYPEC_ATTACHED_NORP_SRC ||
			    old_state == TYPEC_ATTACHED_CUSTOM_SRC ||
			    old_state == TYPEC_ATTACHED_DBGACC_SNK) &&
			    new_state == TYPEC_UNATTACHED) {
			mutex_lock(&info->idx_lock);
			info->pd_type[idx] = MTK_PD_CONNECT_NONE;
			pd_reset_xiaomi_state(adapter);
			find_active_idx_and_notification(info, idx);
			mutex_unlock(&info->idx_lock);
		}
		break;
	case TCP_NOTIFY_CVDM:
		pd_handle_cvdm_response(info, &noti->cvdm_msg);
		break;
	case TCP_NOTIFY_WD_STATUS:
		srcu_notifier_call_chain(&adapter->evt_nh, MTK_TYPEC_WD_STATUS,
					 &noti->wd_status.water_detected);
		break;
	case TCP_NOTIFY_HARD_RESET_STATE:
		srcu_notifier_call_chain(&adapter->evt_nh,
					 MTK_TYPEC_HRESET_STATUS,
					 &noti->hreset_state.state);
		break;
	case TCP_NOTIFY_CC_HI:
		srcu_notifier_call_chain(&adapter->evt_nh,
					 MTK_TYPEC_CC_HI_STATUS,
					 &noti->wd_status.water_detected);
		break;
	default:
		break;
	}

	return NOTIFY_OK;
}

static int pd_get_property(struct adapter_device *dev,
			   enum adapter_property pro)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret;

	if (info == NULL)
		return -EINVAL;

	switch (pro) {
	case TYPEC_RP_LEVEL:
		mutex_lock(&info->idx_lock);
		ret = tcpm_inquire_typec_remote_rp_curr(
				info->tcpc[info->active_idx]);
		mutex_unlock(&info->idx_lock);
		break;
	case CAP_TYPE:
		mutex_lock(&info->idx_lock);
		ret = pd_type_to_cap_type(info->pd_type[info->active_idx]);
		mutex_unlock(&info->idx_lock);
		break;
	default:
		return -EINVAL;
	}

	return ret;
}

static int pd_get_status(struct adapter_device *dev, struct adapter_status *sta)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	struct pd_status status = {0,};
	int ret = TCP_DPM_RET_DENIED_UNKNOWN, active_idx = 0;

	if (info == NULL)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	ret = tcpm_dpm_pd_get_status(info->tcpc[active_idx], NULL, &status);
	sta->temperature = status.internal_temp;
	sta->ocp = !!(status.event_flags & PD_STATUS_EVENT_OCP);
	sta->otp = !!(status.event_flags & PD_STATUS_EVENT_OTP);
	sta->ovp = !!(status.event_flags & PD_STATUS_EVENT_OVP);

	return to_mtk_adapter_ret(ret);
}

static bool pd_same_sink(struct mtk_pd_adapter_info *info, int port, u32 attach_gen,
			 struct tcpm_remote_power_cap *cap)
{
	struct tcpc_device *tcpc = info->tcpc[port];
	bool same;

	if (tcpm_inquire_typec_attach_state(tcpc) != TYPEC_ATTACHED_SNK ||
	    tcpm_get_remote_power_cap(tcpc, cap) || cap->attach_gen != attach_gen)
		return false;

	mutex_lock(&info->idx_lock);
	same = info->active_idx == port;
	mutex_unlock(&info->idx_lock);
	return same;
}

static int pd_set_cap(struct adapter_device *dev, enum adapter_cap_type type,
		      int mV, int mA)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	struct tcpm_remote_power_cap cap;
	bool fixed = type == MTK_PD || type == MTK_PD_APDO_END;
	struct tcpc_device *tcpc;
	u32 attach_gen = 0;
	int active_idx, idx, ret;
	int contract_mv, contract_ma;

	if (info == NULL)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);
	tcpc = info->tcpc[active_idx];
	if (tcpm_board_pps_owned(tcpc))
		return MTK_ADAPTER_REJECT;
	if (fixed) {
		if (tcpm_inquire_typec_attach_state(tcpc) != TYPEC_ATTACHED_SNK ||
		    tcpm_get_remote_power_cap(tcpc, &cap) || !cap.nr)
			return MTK_ADAPTER_ERROR;
		attach_gen = cap.attach_gen;
	}

	dev_info(info->dev, "%s type:%d %dmV %dmA\n", __func__, type, mV, mA);

	if (type == MTK_PD_APDO_END) {
		if (mV != 5000 || !pd_same_sink(info, active_idx, attach_gen, &cap))
			return MTK_ADAPTER_ERROR;
		ret = tcpm_dpm_pd_exit_pps(tcpc, attach_gen, mA);
	} else if (type == MTK_PD_APDO_START) {
		ret = tcpm_set_apdo_charging_policy(tcpc, DPM_CHARGING_POLICY_PPS,
						    mV, mA, NULL);
	} else {
		ret = tcpm_dpm_pd_request(tcpc, mV, mA, NULL);
	}

	if (fixed && ret == TCP_DPM_RET_DROP_VBUS_INVALID)
		return MTK_ADAPTER_VBUS_INVALID;
	if (fixed && ret == TCP_DPM_RET_SUCCESS) {
		/* A completed TCPM call alone does not prove a fixed PDO is active. */
		if (tcpm_inquire_pd_contract(tcpc, &contract_mv, &contract_ma) ||
		    contract_mv != mV || contract_ma <= 0 ||
		    (type == MTK_PD_APDO_END && contract_ma > mA) ||
		    !pd_same_sink(info, active_idx, attach_gen, &cap))
			return MTK_ADAPTER_ERROR;
		idx = cap.selected_cap_idx - 1;
		if (idx < 0 || idx >= cap.nr ||
		    cap.type[idx] != TCPM_POWER_CAP_VAL_TYPE_FIXED ||
		    cap.min_mv[idx] != mV || cap.max_mv[idx] != mV)
			return MTK_ADAPTER_ERROR;
	}
	return to_mtk_adapter_ret(ret);
}

static inline int pd_get_cap_apdo(struct mtk_pd_adapter_info *info,
				  int active_idx, struct adapter_power_cap *cap)
{
	struct tcpm_power_cap_val apdo_cap;
	uint8_t cap_idx = 0;
	int ret = TCPM_ERROR_UNKNOWN, i = 0;

repeat:
	ret = tcpm_inquire_pd_source_apdo(info->tcpc[active_idx],
					  TCPM_POWER_CAP_APDO_TYPE_PPS,
					  &cap_idx, &apdo_cap);
	if (ret != TCPM_SUCCESS)
		goto out;

	/* If TA has PDP, we set pwr_limit as true */
	cap->pwr_limit[i] = apdo_cap.pwr_limit || cap->pdp ? 1 : 0;
	cap->max_mv[i] = apdo_cap.max_mv;
	cap->min_mv[i] = apdo_cap.min_mv;
	cap->ma[i] = apdo_cap.ma;
	cap->maxwatt[i] = apdo_cap.max_mv * apdo_cap.ma;
	cap->minwatt[i] = apdo_cap.min_mv * apdo_cap.ma;
	cap->type[i] = MTK_PD_APDO;

	dev_info(info->dev, "%s cap_idx[%d], %dmV ~ %dmV, %dmA pl:%d\n",
			    __func__, cap_idx, apdo_cap.min_mv,
			    apdo_cap.max_mv, apdo_cap.ma, apdo_cap.pwr_limit);
	if (++i >= ADAPTER_CAP_MAX_NR)
		goto out;
	goto repeat;
out:
	cap->nr = i;
	dev_notice(info->dev, "%s cap number = %d\n", __func__, cap->nr);
	for (i = 0; i < cap->nr; i++) {
		dev_info(info->dev,
			 "%s pps_cap[%d], %dmV ~ %dmV, %dmA pl:%d pdp:%d\n",
			 __func__, i, cap->min_mv[i], cap->max_mv[i],
			 cap->ma[i], cap->pwr_limit[i], cap->pdp);
	}

	return cap->nr ? MTK_ADAPTER_OK : MTK_ADAPTER_ERROR;
}

static inline int pd_get_cap_pdo(struct mtk_pd_adapter_info *info,
				 int active_idx, struct adapter_power_cap *cap)
{
	struct tcpm_remote_power_cap pd_cap;
	int ret = TCPM_ERROR_UNKNOWN, i = 0, j = 0;

	ret = tcpm_get_remote_power_cap(info->tcpc[active_idx], &pd_cap);
	if (ret != TCPM_SUCCESS || pd_cap.nr == 0)
		return MTK_ADAPTER_ERROR;

	dev_info(info->dev, "%s nr:%d idx:%d\n",
			    __func__, pd_cap.nr, pd_cap.selected_cap_idx);
	cap->source_port = active_idx;
	cap->attach_gen = pd_cap.attach_gen;
	cap->selected_cap_idx = -1;
	for (i = 0, j = 0; i < pd_cap.nr && j < ADAPTER_CAP_MAX_NR; i++) {
		if (pd_cap.type[i] != TCPM_POWER_CAP_VAL_TYPE_FIXED)
			continue;

		cap->max_mv[j] = pd_cap.max_mv[i];
		cap->min_mv[j] = pd_cap.min_mv[i];
		cap->ma[j] = pd_cap.ma[i];
		cap->maxwatt[j] = pd_cap.max_mv[i] * pd_cap.ma[i];
		cap->minwatt[j] = pd_cap.min_mv[i] * pd_cap.ma[i];
		cap->type[j] = MTK_PD;
		if (pd_cap.selected_cap_idx == i + 1)
			cap->selected_cap_idx = j;
		j++;
	}
	cap->nr = j;
	dev_notice(info->dev, "%s cap number = %d\n", __func__, cap->nr);
	for (i = 0; i < cap->nr; i++) {
		dev_info(info->dev, "%s cap[%d], %dmV, %dmA, %duW\n",
				    __func__, i, cap->max_mv[i],
				    cap->ma[i], cap->maxwatt[i]);
	}

	return cap->nr ? MTK_ADAPTER_OK : MTK_ADAPTER_ERROR;
}

static int pd_get_cap(struct adapter_device *dev, enum adapter_cap_type type,
		      struct adapter_power_cap *cap)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret = MTK_ADAPTER_ERROR, active_idx = 0;
	int ret_tcp = TCP_DPM_RET_DENIED_UNKNOWN;
	struct pd_source_cap_ext src_cap_ext;
	struct tcpm_remote_power_cap fixed_cap;

	if (info == NULL)
		return ret;

	if (dev->verify_process && type != MTK_PD_APDO_REGAIN)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	memset(cap, 0, sizeof(*cap));
	if (type == MTK_PD &&
	    (tcpm_get_remote_power_cap(info->tcpc[active_idx], &fixed_cap) || !fixed_cap.nr))
		return ret;

	if (type == MTK_PD_APDO_REGAIN) {
		int retry;

		for (retry = 0; retry < 15; retry++) {
			ret_tcp = tcpm_dpm_pd_get_source_cap(info->tcpc[active_idx], NULL);
			if (ret_tcp == TCP_DPM_RET_SUCCESS)
				break;
			msleep(80);
		}
		if (ret_tcp == TCP_DPM_RET_SUCCESS)
			msleep(200);
		dev_info(info->dev, "%s: regain source_cap ret=%d retry=%d\n",
			 __func__, ret_tcp, retry);
	}

	ret_tcp = tcpm_dpm_pd_get_source_cap_ext(info->tcpc[active_idx],
						 NULL, &src_cap_ext);
	if (ret_tcp == TCP_DPM_RET_SUCCESS) {
		cap->pdp = src_cap_ext.source_pdp;
		cap->source_vid = src_cap_ext.vid;
		cap->source_pid = src_cap_ext.pid;
		cap->source_xid = src_cap_ext.xid;
		cap->source_id_valid = true;
	}

	if (type == MTK_PD_APDO || type == MTK_PD_APDO_REGAIN) {
		ret = pd_get_cap_apdo(info, active_idx, cap);
		if (type == MTK_PD_APDO_REGAIN && ret == MTK_ADAPTER_OK) {
			mutex_lock(&info->idx_lock);
			info->pd_type[active_idx] = MTK_PD_CONNECT_PE_READY_SNK_APDO;
			mutex_unlock(&info->idx_lock);
		}
		if (type == MTK_PD_APDO_REGAIN)
			srcu_notifier_call_chain(&dev->evt_nh, TA_ATTACH, &active_idx);
	} else if (type == MTK_PD) {
		ret = pd_get_cap_pdo(info, active_idx, cap);
		if (ret == MTK_ADAPTER_OK && cap->attach_gen != fixed_cap.attach_gen)
			return MTK_ADAPTER_ERROR;
	} else
		ret = MTK_ADAPTER_ERROR;

	return ret;
}

static int pd_get_output(struct adapter_device *dev, int *mV, int *mA)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret = MTK_ADAPTER_ERROR, active_idx = 0;
	int ret_tcp = TCP_DPM_RET_DENIED_UNKNOWN;
	struct pd_pps_status pps_status;

	if (info == NULL)
		return ret;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	ret_tcp = tcpm_dpm_pd_get_pps_status(info->tcpc[active_idx], NULL,
					     &pps_status);
	ret = to_mtk_adapter_ret(ret_tcp);
	if (ret != MTK_ADAPTER_OK)
		return ret;

	*mV = pps_status.output_mv;
	*mA = pps_status.output_ma;

	return ret;
}

#define PPS_STATUS_VTA_NOTSUPP	(-1)
#define PPS_STATUS_ITA_NOTSUPP	(-1)
static int pd_authentication(struct adapter_device *dev,
			     struct adapter_auth_data *data)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret = MTK_ADAPTER_ERROR, active_idx = 0, i = 0;
	int ret_tcpm = TCPM_ERROR_UNKNOWN;
	int ret_tcp = TCP_DPM_RET_DENIED_UNKNOWN;
	struct tcpm_power_cap_val apdo_cap, selected_apdo_cap;
	uint8_t cap_idx = 0, apdo_idx = 0;
	struct pd_source_cap_ext src_cap_ext;
	u32 prog_mv = 0;
	int vta_meas = 0, ita_meas = 0;
	struct adapter_status status;

	if (info == NULL)
		return ret;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;

	if (tcpm_inquire_typec_attach_state(info->tcpc[active_idx]) !=
			TYPEC_ATTACHED_SNK) {
		dev_notice(info->dev, "%s not Attached.SNK\n", __func__);
		mutex_unlock(&info->idx_lock);
		return ret;
	}

	if (info->pd_type[active_idx] != MTK_PD_CONNECT_PE_READY_SNK_APDO) {
		dev_notice(info->dev, "%s pd type is not snk apdo\n", __func__);
		mutex_unlock(&info->idx_lock);
		return ret;
	}
	mutex_unlock(&info->idx_lock);

	if (!tcpm_inquire_pd_pe_ready(info->tcpc[active_idx])) {
		dev_notice(info->dev, "%s pd pe not ready\n", __func__);
		return ret;
	}

repeat:
	ret_tcpm = tcpm_inquire_pd_source_apdo(info->tcpc[active_idx],
					       TCPM_POWER_CAP_APDO_TYPE_PPS,
					       &cap_idx, &apdo_cap);
	if (ret_tcpm != TCPM_SUCCESS) {
		if (apdo_idx == 0)
			dev_notice(info->dev, "%s inquire pd apdo fail(%d)\n",
					      __func__, ret_tcpm);
		goto stop_repeat;
	}

	dev_info(info->dev, "%s cap_idx[%d], %dmV ~ %dmV, %dmA pl:%d\n",
			    __func__, cap_idx, apdo_cap.min_mv,
			    apdo_cap.max_mv, apdo_cap.ma, apdo_cap.pwr_limit);

	if (apdo_cap.min_mv > data->vcap_min ||
	    apdo_cap.max_mv < data->vcap_max ||
	    apdo_cap.ma < data->icap_min)
		goto repeat;
	if (apdo_idx == 0 || apdo_cap.ma > selected_apdo_cap.ma) {
		selected_apdo_cap = apdo_cap;
		apdo_idx = cap_idx;
		dev_info(info->dev, "%s select potential cap_idx[%d]\n",
				    __func__, cap_idx);
	}
	goto repeat;
stop_repeat:
	if (apdo_idx == 0) {
		dev_notice(info->dev, "%s no suitable apdo\n", __func__);
		return MTK_ADAPTER_ERROR;
	}

	data->vta_min = selected_apdo_cap.min_mv;
	data->vta_max = selected_apdo_cap.max_mv;
	data->ita_max = selected_apdo_cap.ma;
	data->pwr_lmt = !!selected_apdo_cap.pwr_limit;
	data->support_meas_cap = true;
	data->support_status = true;
	data->support_cc = true;
	data->vta_step = 20;
	data->ita_step = 50;
	data->ita_gap_per_vstep = 200;
	ret_tcp = tcpm_dpm_pd_get_source_cap_ext(info->tcpc[active_idx],
						 NULL, &src_cap_ext);
	if (ret_tcp == TCP_DPM_RET_SUCCESS) {
		data->pdp = src_cap_ext.source_pdp;
		if (data->pdp > 0 && !data->pwr_lmt)
			data->pwr_lmt = true;
	} else {
		dev_info(info->dev, "%s inquire pdp fail(%d)\n",
				    __func__, ret_tcp);
		if (data->pwr_lmt) {
			for (i = 0; i < ARRAY_SIZE(apdo_pps_tbl); i++) {
				if (apdo_pps_tbl[i].max_mv < data->vta_max)
					continue;
				prog_mv = min_t(u32, apdo_pps_tbl[i].prog_mv,
						data->vta_max);
				data->pdp = prog_mv * data->ita_max / 1000000;
			}
		}
	}
	ret = pd_set_cap(dev, MTK_PD_APDO_START, 5000, 3000);
	if (ret != MTK_ADAPTER_OK)
		goto out;
	ret = pd_get_output(dev, &vta_meas, &ita_meas);
	if (ret != MTK_ADAPTER_OK &&
	    ret != MTK_ADAPTER_NOT_SUPPORT)
		goto out;
	if (ret == MTK_ADAPTER_NOT_SUPPORT ||
	    vta_meas == PPS_STATUS_VTA_NOTSUPP ||
	    ita_meas == PPS_STATUS_ITA_NOTSUPP) {
		data->support_meas_cap = false;
		data->support_cc = false;
		ret = MTK_ADAPTER_OK;
	}
	ret = pd_get_status(dev, &status);
	if (ret == MTK_ADAPTER_NOT_SUPPORT) {
		data->support_status = false;
		ret = MTK_ADAPTER_OK;
	} else if (ret != MTK_ADAPTER_OK)
		goto out;
	if (info->force_cv)
		data->support_cc = false;
	dev_info(info->dev, "%s select cap_idx[%d], power limit[%d,%dW]\n",
			    __func__, apdo_idx, data->pwr_lmt, data->pdp);
out:
	if (ret != MTK_ADAPTER_OK)
		dev_notice(info->dev, "%s fail(%d)\n", __func__, ret);
	return ret;
}

static int pd_is_cc(struct adapter_device *dev, bool *cc)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret = TCP_DPM_RET_DENIED_UNKNOWN, active_idx = 0;
	struct pd_pps_status pps_status;

	if (info == NULL)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	ret = tcpm_dpm_pd_get_pps_status(info->tcpc[active_idx], NULL,
					 &pps_status);
	if (ret == TCP_DPM_RET_SUCCESS)
		*cc = !!(pps_status.real_time_flags & PD_PPS_FLAGS_CFF);

	return to_mtk_adapter_ret(ret);
}

static int pd_set_wdt(struct adapter_device *dev, u32 ms)
{
	return MTK_ADAPTER_OK;
}

static int pd_enable_wdt(struct adapter_device *dev, bool en)
{
	return MTK_ADAPTER_OK;
}

static int pd_send_hardreset(struct adapter_device *dev)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int ret = TCP_DPM_RET_DENIED_UNKNOWN, active_idx = 0;

	if (info == NULL)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	ret = tcpm_dpm_pd_hard_reset(info->tcpc[active_idx], NULL);

	return to_mtk_adapter_ret(ret);
}

static int tcp_dpm_event_cb_uvdm(struct tcpc_device *tcpc, int ret,
				 struct tcp_dpm_event *event)
{
	struct adapter_device *adapter = event->user_data;

	dev_info(&adapter->dev, "%s: ret=%d\n", __func__, ret);
	if (ret != TCP_DPM_RET_SUCCESS)
		adapter->uvdm_state = USBPD_UVDM_NAN_ACK;
	put_device(&adapter->dev);
	return 0;
}

static int pd_get_svid(struct adapter_device *dev)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	struct pd_source_cap_ext src_cap_ext;
	struct tcpm_svid_list svid_list;
	u32 vdos[VDO_MAX_NR] = {0};
	int active_idx, ret, i;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	if (dev->adapter_svid != 0 && dev->adapter_svid != 0xff00)
		return MTK_ADAPTER_OK;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	ret = tcpm_inquire_pd_partner_inform(info->tcpc[active_idx], vdos);
	if (ret != TCPM_SUCCESS) {
		tcpm_dpm_vdm_discover_id(info->tcpc[active_idx], NULL);
		tcpm_dpm_vdm_discover_svids(info->tcpc[active_idx], NULL);
		ret = tcpm_inquire_pd_partner_inform(info->tcpc[active_idx], vdos);
	}
	if (ret == TCPM_SUCCESS) {
		dev->adapter_svid = vdos[0] & 0xffff;
		dev->adapter_id = vdos[2] & 0xffff;
		dev_info(info->dev, "%s: partner inform svid=%04x id=%08x\n",
			 __func__, dev->adapter_svid, dev->adapter_id);

		memset(&svid_list, 0, sizeof(svid_list));
		if (tcpm_inquire_pd_partner_svids(info->tcpc[active_idx],
						  &svid_list) == TCPM_SUCCESS) {
			for (i = 0; i < svid_list.cnt && i < VDO_MAX_SVID_NR; i++) {
				if (svid_list.svids[i] == XIAOMI_USB_VID ||
				    svid_list.svids[i] == XIAOMI_USB_VID_ALT) {
					dev->adapter_svid = svid_list.svids[i];
					break;
				}
			}
		}
		return MTK_ADAPTER_OK;
	}

	memset(&src_cap_ext, 0, sizeof(src_cap_ext));
	ret = tcpm_dpm_pd_get_source_cap_ext(info->tcpc[active_idx],
					     NULL, &src_cap_ext);
	if (ret == TCP_DPM_RET_SUCCESS) {
		dev->adapter_svid = src_cap_ext.vid;
		dev->adapter_id = src_cap_ext.pid;
		dev->adapter_fw_ver = src_cap_ext.fw_ver;
		dev->adapter_hw_ver = src_cap_ext.hw_ver;
		dev_info(info->dev, "%s: src_cap_ext svid=%04x id=%08x\n",
			 __func__, dev->adapter_svid, dev->adapter_id);
		return MTK_ADAPTER_OK;
	}

	return MTK_ADAPTER_ERROR;
}

static int pd_request_vdm_cmd(struct adapter_device *dev, enum uvdm_state cmd,
			      unsigned char *data, unsigned int data_len)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	struct tcp_dpm_custom_vdm_data cvdm_data;
	struct tcp_dpm_event_cb_data cb_data = {
		.event_cb = tcp_dpm_event_cb_uvdm,
		.user_data = dev,
	};
	u32 out[USBPD_UVDM_SS_LEN] = {0};
	int active_idx, ret, i;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	if (dev->adapter_svid == 0 || dev->adapter_svid == 0xff00)
		pd_get_svid(dev);

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	memset(&cvdm_data, 0, sizeof(cvdm_data));
	cvdm_data.cable = false;
	cvdm_data.wait_resp = true;
	cvdm_data.data[0] = ((dev->adapter_svid & 0xffff) << 16) | 0x0100 |
			    (cmd & 0xff);

	switch (cmd) {
	case USBPD_UVDM_CHARGER_VERSION:
	case USBPD_UVDM_CHARGER_VOLTAGE:
	case USBPD_UVDM_CHARGER_TEMP:
		cvdm_data.cnt = 1;
		break;
	case USBPD_UVDM_SESSION_SEED:
	case USBPD_UVDM_AUTHENTICATION:
	case USBPD_UVDM_REVERSE_AUTHEN:
		if (data && data_len > 0)
			memcpy(out, data, min_t(unsigned int, data_len, sizeof(out)));
		for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
			cvdm_data.data[i + 1] = swab32(out[i]);
		cvdm_data.cnt = 1 + USBPD_UVDM_SS_LEN;
		break;
	case USBPD_UVDM_VERIFIED:
	case USBPD_UVDM_REMOVE_COMPENSATION:
		if (data && data_len > 0)
			memcpy(out, data, min_t(unsigned int, data_len, sizeof(u32)));
		cvdm_data.data[1] = out[0];
		cvdm_data.cnt = 1 + USBPD_UVDM_VERIFIED_LEN;
		break;
	default:
		dev_err(info->dev, "%s: unsupported uvdm cmd %d\n", __func__, cmd);
		return MTK_ADAPTER_NOT_SUPPORT;
	}

	dev_info(info->dev, "%s: cmd=%d hdr=0x%08x cnt=%u\n",
		 __func__, cmd, cvdm_data.data[0], cvdm_data.cnt);
	get_device(&dev->dev);
	ret = tcpm_dpm_send_custom_vdm(info->tcpc[active_idx], &cvdm_data, &cb_data);
	if (ret != TCPM_SUCCESS)
		put_device(&dev->dev);
	return to_mtk_adapter_ret(ret);
}

static int pd_get_power_role(struct adapter_device *dev)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int active_idx;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	dev->current_pr = tcpm_inquire_pd_power_role(info->tcpc[active_idx]);
	return MTK_ADAPTER_OK;
}

static int pd_get_current_state(struct adapter_device *dev)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int active_idx;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	dev->current_state = tcpm_inquire_pd_state_curr(info->tcpc[active_idx]);
	dev->current_state_name = tcpm_inquire_pd_state_name(info->tcpc[active_idx]);
	return MTK_ADAPTER_OK;
}

static int pd_get_pdos(struct adapter_device *dev)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	struct tcpm_power_cap pd_cap;
	int active_idx, ret, cnt;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	memset(&pd_cap, 0, sizeof(pd_cap));
	ret = tcpm_inquire_pd_source_cap(info->tcpc[active_idx], &pd_cap);
	if (ret != TCPM_SUCCESS)
		return MTK_ADAPTER_ERROR;

	memset(dev->received_pdos, 0, sizeof(dev->received_pdos));
	cnt = min_t(int, pd_cap.cnt, USBPD_PDO_MAX_NR);
	if (cnt > 0)
		memcpy(dev->received_pdos, pd_cap.pdos, cnt * sizeof(u32));
	return MTK_ADAPTER_OK;
}

static int pd_set_pd_verify_process(struct adapter_device *dev, int verifying)
{
	struct mtk_pd_adapter_info *info = adapter_dev_get_drvdata(dev);
	int active_idx;

	if (!info || !info->tcpc)
		return MTK_ADAPTER_ERROR;

	mutex_lock(&info->idx_lock);
	active_idx = info->active_idx;
	mutex_unlock(&info->idx_lock);

	dev->verify_process = !!verifying;
	dev->verify_done = !verifying;
	dev_info(info->dev, "%s: pd verify in process:%d done:%d\n",
		 __func__, dev->verify_process, dev->verify_done);
	srcu_notifier_call_chain(&dev->evt_nh, TA_ATTACH, &active_idx);
	return MTK_ADAPTER_OK;
}

static struct adapter_ops adapter_ops = {
	.get_property = pd_get_property,
	.get_status = pd_get_status,
	.set_cap = pd_set_cap,
	.get_cap = pd_get_cap,
	.get_output = pd_get_output,
	.authentication = pd_authentication,
	.is_cc = pd_is_cc,
	.set_wdt = pd_set_wdt,
	.enable_wdt = pd_enable_wdt,
	.send_hardreset = pd_send_hardreset,
	.get_svid = pd_get_svid,
	.request_vdm_cmd = pd_request_vdm_cmd,
	.get_power_role = pd_get_power_role,
	.get_pd_state = pd_get_current_state,
	.get_pdos = pd_get_pdos,
	.set_pd_verify_process = pd_set_pd_verify_process,
};

static void mtk_pd_adapter_remove_helper(struct mtk_pd_adapter_info *info)
{
	int i;

	while (info->nr_notifiers) {
		i = --info->nr_notifiers;
		unregister_tcp_dev_notifier(info->tcpc[i], &info->pd_nb[i].nb,
					    TCP_NOTIFY_TYPE_ALL);
	}
	if (!IS_ERR_OR_NULL(info->adapter))
		adapter_device_unregister(info->adapter);
	if (info->tcpc)
		for (i = 0; i < info->nr_port && info->tcpc[i]; i++)
			put_device(&info->tcpc[i]->dev);
	mutex_destroy(&info->idx_lock);
}

#define INFO_DEVM_KCALLOC(member)					\
	(info->member = devm_kcalloc(info->dev, info->nr_port,		\
				     sizeof(*info->member), GFP_KERNEL))\

static int mtk_pd_adapter_probe(struct platform_device *pdev)
{
	struct mtk_pd_adapter_info *info = NULL;
	int ret = 0, i = 0;
	char name[16];
	struct device_node *np = pdev->dev.of_node;
	const char *adapter_name = NULL;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	info->active_idx = 0;
	mutex_init(&info->idx_lock);

	ret = of_property_read_u32(np, "nr-port", &info->nr_port);
	if (ret < 0) {
		dev_notice(info->dev, "%s read nr-port property fail(%d)\n",
				      __func__, ret);
		info->nr_port = 1;
	}
	if (!info->nr_port)
		return -EINVAL;
	INFO_DEVM_KCALLOC(tcpc);
	INFO_DEVM_KCALLOC(pd_type);
	INFO_DEVM_KCALLOC(pd_nb);
	if (!info->tcpc || !info->pd_type || !info->pd_nb) {
		ret = -ENOMEM;
		goto out;
	}
	platform_set_drvdata(pdev, info);

	for (i = 0; i < info->nr_port; i++) {
		ret = snprintf(name, sizeof(name), "type_c_port%d", i);
		if (ret >= sizeof(name))
			dev_notice(info->dev,
				   "%s type_c name is truncated\n", __func__);

		info->tcpc[i] = tcpc_dev_get_by_name(name);
		if (!info->tcpc[i]) {
			ret = dev_err_probe(info->dev, -EPROBE_DEFER,
					    "waiting for %s\n", name);
			goto out;
		}
	}

	info->force_cv = of_property_read_bool(np, "force-cv");

	ret = of_property_read_string(np, "adapter-name", &adapter_name);
	if (ret < 0) {
		dev_notice(info->dev,
			   "%s read adapter-name property fail(%d)\n",
			   __func__, ret);
		adapter_name = "pd_adapter";
	}
	info->adapter = adapter_device_register(adapter_name, info->dev, info,
						&adapter_ops, NULL);
	if (IS_ERR(info->adapter)) {
		ret = PTR_ERR(info->adapter);
		dev_notice(info->dev, "%s get %s fail(%d)\n",
				      __func__, adapter_name, ret);
		goto out;
	}
	for (i = 0; i < info->nr_port; i++) {
		info->pd_nb[i].nb.notifier_call = pd_tcp_notifier_call;
		info->pd_nb[i].info = info;
		ret = register_tcp_dev_notifier(info->tcpc[i], &info->pd_nb[i].nb,
						TCP_NOTIFY_TYPE_ALL);
		if (ret < 0) {
			dev_err(info->dev, "cannot register port%d notifier: %d\n", i, ret);
			goto out;
		}
		info->nr_notifiers++;
#if IS_ENABLED(CONFIG_USB_POWER_DELIVERY)
		/* A charger may already have negotiated before this port subscribed. */
		mutex_lock(&info->idx_lock);
		if (info->pd_type[i] == MTK_PD_CONNECT_NONE) {
			u8 state = READ_ONCE(info->tcpc[i]->pd_port.pd_connect_state);

			if (state != PD_CONNECT_NONE)
				pd_report_connect_state(info, i, state);
		}
		mutex_unlock(&info->idx_lock);
#endif
	}

	dev_info(info->dev, "%s successfully\n", __func__);

	return 0;
out:
	mtk_pd_adapter_remove_helper(info);

	return ret;
}

static void mtk_pd_adapter_remove(struct platform_device *pdev)
{
	struct mtk_pd_adapter_info *info = platform_get_drvdata(pdev);

	mtk_pd_adapter_remove_helper(info);
}

static const struct of_device_id mtk_pd_adapter_of_match[] = {
	{.compatible = "mediatek,pd_adapter",},
	{},
};
MODULE_DEVICE_TABLE(of, mtk_pd_adapter_of_match);

static struct platform_driver mtk_pd_adapter_driver = {
	.probe = mtk_pd_adapter_probe,
	.remove = mtk_pd_adapter_remove,
	.driver = {
		   .name = "pd_adapter",
		   .of_match_table = mtk_pd_adapter_of_match,
	},
};
module_platform_driver(mtk_pd_adapter_driver);

MODULE_AUTHOR("wy.chuang <wy.chuang@mediatek.com>");
MODULE_DESCRIPTION("MTK PD Adapter Driver");
MODULE_LICENSE("GPL");
