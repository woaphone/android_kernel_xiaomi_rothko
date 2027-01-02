// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: 120W PD/PPS charge-pump & stock/fastchg dual-policy driver by woaphone.
 */
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/atomic.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/proc_fs.h>
#include <linux/rothko_hwid.h>
#include <linux/seq_file.h>
#include <linux/thermal.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>

#include "mtk_charger.h"
#include "mtk_charger_algorithm_class.h"
#include "rothko_pd_cp.h"
#include "sc858x_charger.h"
#include "tcpci.h"
#include "tcpm.h"

#define ROTHKO_PPS_4_1_MAX_MV		20600
#define ROTHKO_PPS_4_1_MAX_PDO_MV	21000
#define ROTHKO_PPS_4_1_MAX_IBUS_MA	6200
#define ROTHKO_PPS_4_1_MAX_IBAT_MA	22500

#define ROTHKO_PPS_2_1_MAX_MV		10600
#define ROTHKO_PPS_2_1_MAX_PDO_MV	11000
#define ROTHKO_PPS_2_1_MAX_IBUS_MA	6200
#define ROTHKO_PPS_2_1_MAX_IBAT_MA	12400

#define ROTHKO_PPS_1_1_MAX_MV		5500
#define ROTHKO_PPS_1_1_MAX_PDO_MV	5900
#define ROTHKO_PPS_1_1_MAX_IBUS_MA	5500
#define ROTHKO_PPS_1_1_MAX_IBAT_MA	5500

#define ROTHKO_CP_DOWNSHIFT_4_TO_2_MA	8000
#define ROTHKO_CP_DOWNSHIFT_2_TO_1_MA	4200
#define ROTHKO_CP_DOWNSHIFT_COUNT	5

#define ROTHKO_PPS_CV_NORMAL_MV		4535
#define ROTHKO_PPS_CV_WARM_MV		4480
#define ROTHKO_PPS_CV_MARGIN_MV		15
#define ROTHKO_PPS_TAPER_IBAT_MA	1200
#define ROTHKO_PPS_TAPER_COUNT		4
#define ROTHKO_PPS_TAPER_START_SOC	90
#define ROTHKO_PPS_HIGH_SOC		100
#define ROTHKO_PPS_REENTER_SOC		96
#define ROTHKO_PPS_WARM_TEMP		550
#define ROTHKO_PPS_HOLD_TEMP_ENTER	580
#define ROTHKO_PPS_HOLD_TEMP_EXIT	550
#define ROTHKO_PPS_LOW_TEMP_ENTER	50
#define ROTHKO_PPS_LOW_TEMP_EXIT	80

#define ROTHKO_VERIFY_GRACE_MS		3500
#define ROTHKO_VERIFY_ACTIVE_MAX_MS	10000
#define ROTHKO_PPS_STEP_MV		20
#define ROTHKO_PPS_START_MIN_MA		900
#define ROTHKO_CP_MIN_HEADROOM_PCT	2
#define ROTHKO_CP_MAX_HEADROOM_PCT	12
#define ROTHKO_PPS_START_TUNE_LIMIT	8
#define ROTHKO_PPS_SETTLE_MS		300
#define ROTHKO_PPS_TUNE_INTERVAL_MS	300
#define ROTHKO_CP_SWITCH_TIMEOUT_MS	500
#define ROTHKO_CP_RETRY_DELAY_MS	2000
#define ROTHKO_CP_LONG_RETRY_DELAY_MS	30000
#define ROTHKO_CP_MAX_FAIL_COUNT	5
#define ROTHKO_CP_OCP_STRIKE_LIMIT	3
#define ROTHKO_CP_TRANSIENT_LIMIT	3
#define ROTHKO_CP_UCP_CLEAR_MAX	3

#define ROTHKO_STOCK_JEITA_BANDS	6
#define ROTHKO_STOCK_STEP_BANDS		4
#define ROTHKO_STOCK_THERMAL_LEVELS	16

struct rothko_jeita_fcc {
	s32 low_temp;
	s32 high_temp;
	u32 vbat_thr_mv;
	u32 fcc_low_ma;
	u32 fcc_high_ma;
};

struct rothko_jeita_fv {
	s32 low_temp;
	s32 high_temp;
	u32 fv_mv;
};

struct rothko_step_band {
	u32 low_mv;
	u32 high_mv;
	u32 fcc_ma;
};

/*
 * /proc/rothko_fastchg_mode:
 *   0 (default) = 1:1 stock Xiaomi strategy (DT JEITA + step_chg + thermal_limit_pd)
 *   1           = current unlocked ultra-fast charging mode
 */
struct blocking_notifier_head rothko_fastchg_notifier =
	BLOCKING_NOTIFIER_INIT(rothko_fastchg_notifier);
EXPORT_SYMBOL_GPL(rothko_fastchg_notifier);

static atomic_t rothko_fastchg_mode = ATOMIC_INIT(0);
static atomic_t rothko_thermal_level = ATOMIC_INIT(0);
static atomic_t rothko_thermal_fcc_override_ua = ATOMIC_INIT(-1);
static struct mtk_charger *g_rothko_chg_info;

bool rothko_fastchg_mode_enabled(void)
{
	return atomic_read(&rothko_fastchg_mode) != 0;
}
EXPORT_SYMBOL_GPL(rothko_fastchg_mode_enabled);

int rothko_get_thermal_level(void)
{
	return atomic_read(&rothko_thermal_level);
}
EXPORT_SYMBOL_GPL(rothko_get_thermal_level);

int rothko_set_thermal_level(int level)
{
	level = clamp(level, 0, ROTHKO_STOCK_THERMAL_LEVELS - 1);
	atomic_set(&rothko_thermal_level, level);
	if (g_rothko_chg_info)
		_wake_up_charger(g_rothko_chg_info);
	return 0;
}
EXPORT_SYMBOL_GPL(rothko_set_thermal_level);

int rothko_get_thermal_fcc_override_ua(void)
{
	return atomic_read(&rothko_thermal_fcc_override_ua);
}
EXPORT_SYMBOL_GPL(rothko_get_thermal_fcc_override_ua);

int rothko_set_thermal_fcc_override_ua(int ua)
{
	atomic_set(&rothko_thermal_fcc_override_ua, ua);
	if (g_rothko_chg_info)
		_wake_up_charger(g_rothko_chg_info);
	return 0;
}
EXPORT_SYMBOL_GPL(rothko_set_thermal_fcc_override_ua);

/* All policy entry points run under mtk_charger.charger_lock. */
struct rothko_pd_cp {
	struct thermal_cooling_device *battery_cdev;
	struct proc_dir_entry *proc_entry;
	struct rothko_jeita_fcc jeita_fcc[ROTHKO_STOCK_JEITA_BANDS];
	struct rothko_jeita_fv jeita_fv[ROTHKO_STOCK_JEITA_BANDS];
	struct rothko_step_band step_1[ROTHKO_STOCK_STEP_BANDS];
	struct rothko_step_band step_100[ROTHKO_STOCK_STEP_BANDS];
	struct rothko_step_band step_800[ROTHKO_STOCK_STEP_BANDS];
	u32 thermal_limit_pd[ROTHKO_STOCK_THERMAL_LEVELS];
	u32 stock_max_fcc;
	u32 stock_max_ibus;
	u32 stock_fv_ffc;
	u32 stock_ffc_high_soc;
	s32 stock_ffc_low_tbat;
	s32 stock_ffc_high_tbat;
	u32 step_fallback_hyst;
	u32 step_forward_hyst;
	int step_index;
	bool last_fast_mode;
	struct tcpc_device *tcpc;
	struct charger_device *master;
	struct charger_device *slave;
	struct power_supply *bms;
	int gpio;
	u32 attach_gen;
	u32 verify_seen_gen;
	ktime_t verify_first_seen;
	ktime_t retry_after;
	ktime_t run_started_at;
	bool verify_waiting;
	ktime_t check_5v_until;
	bool verified_session;
	bool taper_done;
	bool temp_hold;
	bool detached_exit;
	bool held;
	bool isolated;
	bool running;
	ktime_t enable_at;
	ktime_t next_tune_at;
	u32 sample_mv;
	u32 sample_master_ma;
	u32 sample_slave_ma;
	unsigned int start_tune_steps;
	unsigned int downshift_count;
	unsigned int taper_count;
	unsigned int fail_count;
	unsigned int ocp_strikes;
	unsigned int transient_errors;
	unsigned int pd_busy_count;
	unsigned int ucp_clear_count;
	int mode;
	int ratio;
	int request_mv;
	int request_ma;
	int apdo_min_mv;
	int apdo_max_mv;
	int apdo_ma;
};

struct rothko_battery_sample {
	int mv;
	int ma;
	int soc;
	int temp;
	int cv_mv;
	int temp_ibat_ma;
	bool charging;
};

static bool xiaomi_pd_verified(struct mtk_charger *info)
{
	struct adapter_device *pd = info->adapter_dev[PD];

	return pd && pd->verifed &&
	       (pd->adapter_svid == XIAOMI_USB_VID ||
		pd->adapter_svid == XIAOMI_USB_VID_ALT);
}

static bool pd_verify_in_progress(struct mtk_charger *info)
{
	struct adapter_device *pd = info->adapter_dev[PD];

	return pd && pd->verify_process;
}

static bool pd_verify_finished(struct mtk_charger *info)
{
	struct adapter_device *pd = info->adapter_dev[PD];

	return pd && (pd->verify_done || pd->verifed);
}

static int read_bms(struct power_supply *bms, enum power_supply_property prop, int *value)
{
	union power_supply_propval data;
	int ret = power_supply_get_property(bms, prop, &data);

	if (!ret)
		*value = data.intval;
	return ret;
}

static int compute_temp_ibat_ma(int temp_decideg)
{
	if (temp_decideg < ROTHKO_PPS_WARM_TEMP)
		return ROTHKO_PPS_4_1_MAX_IBAT_MA;
	if (temp_decideg < ROTHKO_PPS_HOLD_TEMP_ENTER)
		return ROTHKO_PPS_4_1_MAX_IBAT_MA -
		       (temp_decideg - ROTHKO_PPS_WARM_TEMP) *
		       (ROTHKO_PPS_4_1_MAX_IBAT_MA - 4000) /
		       (ROTHKO_PPS_HOLD_TEMP_ENTER - ROTHKO_PPS_WARM_TEMP);
	return 0;
}

static int compute_stock_jeita_fcc_ma(const struct rothko_pd_cp *cp, int temp_decideg, int vbat_mv)
{
	int i;

	for (i = 0; i < ROTHKO_STOCK_JEITA_BANDS; i++) {
		const struct rothko_jeita_fcc *b = &cp->jeita_fcc[i];

		if (temp_decideg >= b->low_temp && temp_decideg <= b->high_temp)
			return vbat_mv >= (int)b->vbat_thr_mv ? b->fcc_high_ma : b->fcc_low_ma;
	}
	return 0;
}

static int compute_stock_step_fcc_ma(struct rothko_pd_cp *cp, int vbat_mv, int cycle_count)
{
	const struct rothko_step_band *tbl;
	int idx = cp->step_index;

	if (cycle_count >= 800)
		tbl = cp->step_800;
	else if (cycle_count >= 100)
		tbl = cp->step_100;
	else
		tbl = cp->step_1;

	if (idx < 0 || idx >= ROTHKO_STOCK_STEP_BANDS)
		idx = 0;

	while (idx + 1 < ROTHKO_STOCK_STEP_BANDS &&
	       vbat_mv > (int)(tbl[idx].high_mv + cp->step_forward_hyst))
		idx++;
	while (idx > 0 &&
	       vbat_mv < (int)(tbl[idx].low_mv - cp->step_fallback_hyst))
		idx--;

	cp->step_index = idx;
	return tbl[idx].fcc_ma;
}

static int compute_thermal_fcc_ma(const struct rothko_pd_cp *cp, bool fast)
{
	int level = clamp(rothko_get_thermal_level(), 0, ROTHKO_STOCK_THERMAL_LEVELS - 1);
	int limit_ma = fast && !level ? ROTHKO_PPS_4_1_MAX_IBAT_MA : cp->thermal_limit_pd[level];
	int ovr_ua = rothko_get_thermal_fcc_override_ua();

	if (ovr_ua >= 0)
		limit_ma = min(limit_ma, ovr_ua / 1000);
	return limit_ma;
}

static int compute_stock_ibat_ma(struct rothko_pd_cp *cp, int temp_decideg, int vbat_mv, int cycle_count)
{
	int jeita_ma = compute_stock_jeita_fcc_ma(cp, temp_decideg, vbat_mv);
	int step_ma = compute_stock_step_fcc_ma(cp, vbat_mv, cycle_count);
	int therm_ma = compute_thermal_fcc_ma(cp, false);
	int ma = min_t(int, cp->stock_max_fcc, jeita_ma);

	ma = min(ma, step_ma);
	ma = min(ma, therm_ma);
	return max(ma, 0);
}

int rothko_pd_cp_stock_buck_limit_ua(struct mtk_charger *info)
{
	struct rothko_pd_cp *cp = info ? info->pd_cp : NULL;
	int temp, uv, jeita_ma, therm_ma, limit_ma;

	if (!cp)
		return -1;
	if (rothko_fastchg_mode_enabled()) {
		limit_ma = compute_thermal_fcc_ma(cp, true);
		return limit_ma == ROTHKO_PPS_4_1_MAX_IBAT_MA ? -1 : limit_ma * 1000;
	}
	if (!cp->bms)
		cp->bms = power_supply_get_by_name("bms");
	if (!cp->bms)
		return -1;
	if (read_bms(cp->bms, POWER_SUPPLY_PROP_TEMP, &temp) ||
	    read_bms(cp->bms, POWER_SUPPLY_PROP_VOLTAGE_NOW, &uv))
		return -1;

	jeita_ma = compute_stock_jeita_fcc_ma(cp, temp, uv / 1000);
	therm_ma = compute_thermal_fcc_ma(cp, false);
	limit_ma = min(jeita_ma, therm_ma);
	return max(limit_ma, 0) * 1000;
}
EXPORT_SYMBOL_GPL(rothko_pd_cp_stock_buck_limit_ua);

static int battery_sample(struct mtk_charger *info, struct rothko_battery_sample *sample)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct power_supply *bms = cp->bms;
	bool fast = rothko_fastchg_mode_enabled();
	int uv, ua, soc, temp, ret, cv_mv, max_uv, high_soc, reenter_soc;
	int cycle = 1, i, sw_cv_mv;

	ret = read_bms(bms, POWER_SUPPLY_PROP_TEMP, &temp);
	if (ret)
		return ret;
	ret = read_bms(bms, POWER_SUPPLY_PROP_VOLTAGE_NOW, &uv);
	if (ret)
		return ret;
	ret = read_bms(bms, POWER_SUPPLY_PROP_CURRENT_NOW, &ua);
	if (ret)
		return ret;
	ret = read_bms(bms, POWER_SUPPLY_PROP_CAPACITY, &soc);
	if (ret)
		return ret;
	if (read_bms(bms, POWER_SUPPLY_PROP_CYCLE_COUNT, &cycle) || cycle < 0)
		cycle = 1;

	if (!is_battery_exist(info))
		return -ERANGE;

	if (cp->last_fast_mode != fast) {
		cp->last_fast_mode = fast;
		cp->temp_hold = false;
		cp->step_index = 0;
	}

	if (fast) {
		if (cp->temp_hold) {
			if (temp < ROTHKO_PPS_HOLD_TEMP_EXIT && temp >= ROTHKO_PPS_LOW_TEMP_EXIT)
				cp->temp_hold = false;
		} else if (temp >= ROTHKO_PPS_HOLD_TEMP_ENTER || temp < ROTHKO_PPS_LOW_TEMP_ENTER) {
			cp->temp_hold = true;
		}
		high_soc = ROTHKO_PPS_HIGH_SOC;
		reenter_soc = ROTHKO_PPS_REENTER_SOC;
		cv_mv = temp < ROTHKO_PPS_WARM_TEMP ? ROTHKO_PPS_CV_NORMAL_MV : ROTHKO_PPS_CV_WARM_MV;
	} else {
		/* 1:1 stock Xiaomi FFC/CP temperature window (15.1..47.0 C, 1.0 C hysteresis). */
		s32 low_enter = cp->stock_ffc_low_tbat;
		s32 low_exit = low_enter + 10;
		s32 high_enter = cp->stock_ffc_high_tbat;
		s32 high_exit = high_enter - 10;

		if (cp->temp_hold) {
			if (temp <= high_exit && temp >= low_exit)
				cp->temp_hold = false;
		} else if (temp > high_enter || temp < low_enter) {
			cp->temp_hold = true;
		}
		high_soc = cp->stock_ffc_high_soc;
		reenter_soc = max(high_soc - 3, 85);
		cv_mv = cp->stock_fv_ffc;
		if (cycle >= 400 && cv_mv > 4450)
			cv_mv -= 5;
	}

	if (soc < reenter_soc)
		cp->taper_done = false;

	/* Use the same ceiling for admission, downshifts and the CV loop. */
	for (i = 0; i < ROTHKO_STOCK_JEITA_BANDS; i++) {
		const struct rothko_jeita_fv *band = &cp->jeita_fv[i];

		if (temp >= band->low_temp && temp <= band->high_temp &&
		    band->fv_mv > 0 && band->fv_mv < cv_mv)
			cv_mv = band->fv_mv;
	}
	sw_cv_mv = READ_ONCE(info->sw_jeita.cv) / 1000;
	if (info->enable_sw_jeita && sw_cv_mv > 0)
		cv_mv = min(cv_mv, sw_cv_mv);

	max_uv = cv_mv * 1000 + 80000;

	if (cp->temp_hold || uv < 3400000 || uv >= max_uv ||
	    soc < 0 || soc >= high_soc) {
		if (cp->running)
			dev_info(&info->pdev->dev,
				 "SC858x: battery outside PPS range (%s): %d uV (cv %d mV), temp %d, SOC %d\n",
				 fast ? "fast" : "stock", uv, cv_mv, temp, soc);
		return -ERANGE;
	}

	sample->mv = uv / 1000;
	sample->ma = abs(ua / 1000);
	sample->soc = soc;
	sample->temp = temp;
	sample->cv_mv = cv_mv;
	if (fast)
		sample->temp_ibat_ma = min(compute_temp_ibat_ma(temp),
					   compute_thermal_fcc_ma(cp, true));
	else
		sample->temp_ibat_ma = compute_stock_ibat_ma(cp, temp, sample->mv, cycle);
	sample->charging = ua < 0;
	return 0;
}

static int set_isolation(struct rothko_pd_cp *cp, bool isolate)
{
	int ret = gpio_direction_output(cp->gpio, isolate);

	if (ret)
		return ret;
	ret = gpio_get_value_cansleep(cp->gpio);
	if (ret < 0)
		return ret;
	return !!ret == isolate ? 0 : -EIO;
}

static int read_contract(struct rothko_pd_cp *cp, struct tcpm_remote_power_cap *caps,
			 int *mv, bool *fixed)
{
	int ma, index, ret;

	if (tcpm_inquire_typec_attach_state(cp->tcpc) != TYPEC_ATTACHED_SNK)
		return -ENOTCONN;
	ret = tcpm_inquire_pd_contract(cp->tcpc, mv, &ma);
	if (ret || ma <= 0)
		return -ENOTCONN;
	ret = tcpm_get_remote_power_cap(cp->tcpc, caps);
	if (ret)
		return -ENOTCONN;
	index = caps->selected_cap_idx - 1;
	if (index < 0 || index >= caps->nr)
		return -ENOTCONN;
	*fixed = caps->type[index] == TCPM_POWER_CAP_VAL_TYPE_FIXED;
	return 0;
}

static int read_tcpc_vbus(struct rothko_pd_cp *cp, u32 *mv)
{
	*mv = U32_MAX;
	return tcpci_get_vbus_voltage(cp->tcpc, mv);
}

static bool read_vbus_pair(struct rothko_pd_cp *cp, u32 *tcpc_mv, u32 *master_mv)
{
	return !read_tcpc_vbus(cp, tcpc_mv) &&
	       !sc858x_cp_get_vbus_mv(cp->master, master_mv) &&
	       abs((int)*tcpc_mv - (int)*master_mv) <= 900;
}

static bool vbus_at(struct rothko_pd_cp *cp, int low_mv, int high_mv)
{
	u32 tcpc_mv, master_mv;

	return read_vbus_pair(cp, &tcpc_mv, &master_mv) &&
	       min(tcpc_mv, master_mv) >= low_mv && max(tcpc_mv, master_mv) <= high_mv;
}

static bool wait_vbus(struct rothko_pd_cp *cp, int low_mv, int high_mv)
{
	int i;

	for (i = 0; i < 12; i++) {
		if (vbus_at(cp, low_mv, high_mv))
			return true;
		msleep(40);
	}
	return false;
}

static int stop_pumps(struct rothko_pd_cp *cp)
{
	int master_ret = charger_dev_enable(cp->master, false);
	int slave_ret = charger_dev_enable(cp->slave, false);

	return master_ret ?: slave_ret;
}

static bool fixed_5v(struct rothko_pd_cp *cp, u32 gen)
{
	struct tcpm_remote_power_cap caps;
	bool fixed;
	int mv;

	return !read_contract(cp, &caps, &mv, &fixed) &&
	       caps.attach_gen == gen && fixed && mv == 5000;
}

static bool try_recover_ucp_faults(struct rothko_pd_cp *cp,
			     struct device *dev);

static void stop_pps(struct mtk_charger *info, bool count_fail)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct device *dev = &info->pdev->dev;
	struct tcpm_remote_power_cap caps;
	bool detached, restore, fixed, reattached = false;
	u32 mv, exit_gen = cp->attach_gen;
	int contract_mv;

	if (cp->running && cp->sample_mv)
		dev_info(dev, "SC858x: last running sample %u mV, master %u mA, slave %u mA, est %u mW (mode=%d:1)\n",
			 cp->sample_mv, cp->sample_master_ma, cp->sample_slave_ma,
			 cp->sample_mv * (cp->sample_master_ma + cp->sample_slave_ma) / 1000,
			 cp->ratio ?: 4);
	cp->running = false;
	cp->enable_at = 0;
	cp->downshift_count = 0;
	cp->taper_count = 0;
	cp->ocp_strikes = 0;
	cp->transient_errors = 0;
	cp->pd_busy_count = 0;

	/* SC858x disable reads CHG_EN back and waits for switching to stop. */
	if (stop_pumps(cp))
		goto held;

	detached = tcpm_inquire_typec_attach_state(cp->tcpc) == TYPEC_UNATTACHED &&
		   !read_tcpc_vbus(cp, &mv) && mv <= 800;
	/* Pumps stopped above: safe point to drop a latched recoverable
	 * IBUS_UCP_FALL before the 5V fallback (detached sessions reset
	 * the counter; prepare_pps also clears UCP on next attach).
	 */
	if (detached)
		cp->ucp_clear_count = 0;
	else
		try_recover_ucp_faults(cp, dev);
	if (!detached) {
		/*
		 * A quick replug can skip the sampled VBUS-low interval. Scope
		 * only the exit to the new sink, never resume the old PPS session.
		 */
		if (read_contract(cp, &caps, &contract_mv, &fixed))
			goto held;
		exit_gen = caps.attach_gen;
		reattached = exit_gen != cp->attach_gen;
		if ((!fixed || contract_mv != 5000) &&
		    tcpm_dpm_pd_exit_pps(cp->tcpc, exit_gen, 500) != TCP_DPM_RET_SUCCESS)
			goto held;
		if (sc858x_cp_enable_adc(cp->master, true) ||
		    !wait_vbus(cp, 4400, 5600) || !fixed_5v(cp, exit_gen))
			goto held;
	}

	if (cp->isolated) {
		if (set_isolation(cp, false))
			goto held;
		cp->isolated = false;
	}
	if (!detached) {
		int lo, hi, ret, retry;
		bool vbus_ok = false;

		/* Allow the isolation switch and MT6375 CHGVIN node a brief settle window. */
		for (retry = 0; retry < 5; retry++) {
			ret = charger_dev_get_adc(info->chg1_dev, ADC_CHANNEL_VBUS, &lo, &hi);
			if (!ret && lo >= 4400000 && hi <= 5600000 &&
			    vbus_at(cp, 4400, 5600) && fixed_5v(cp, exit_gen)) {
				vbus_ok = true;
				break;
			}
			msleep(10);
		}
		if (!vbus_ok)
			goto held;
	} else if (tcpm_inquire_typec_attach_state(cp->tcpc) != TYPEC_UNATTACHED ||
		   read_tcpc_vbus(cp, &mv) || mv > 800) {
		goto held;
	}
	restore = !detached && READ_ONCE(info->enable_pp[CHG1_SETTING]) &&
		  !READ_ONCE(info->force_disable_pp[CHG1_SETTING]);
	if (mt6375_pps_hold(info->chg1_dev, false, restore))
		goto held;
	tcpm_release_board_pps(cp->tcpc);
	sc858x_cp_enable_adc(cp->master, false);
	sc858x_cp_enable_adc(cp->slave, false);
	cp->held = false;
	cp->verified_session = false;
	cp->detached_exit = detached || reattached;
	if (cp->detached_exit) {
		cp->ucp_clear_count = 0;
		cp->fail_count = 0;
		cp->taper_done = false;
		cp->retry_after = 0;
	} else {
		int delay_ms = ROTHKO_CP_RETRY_DELAY_MS;

		if (count_fail)
			cp->fail_count++;
		if (cp->fail_count >= ROTHKO_CP_MAX_FAIL_COUNT)
			delay_ms = ROTHKO_CP_LONG_RETRY_DELAY_MS;
		cp->retry_after = ktime_add_ms(ktime_get_boottime(), delay_ms);
	}
	dev_info(dev, "SC858x: both pumps stopped, exit=%s fail_count=%u taper_done=%d\n",
		 detached ? "detach" : "5 V", cp->fail_count, cp->taper_done);
	return;

held:
	dev_warn_ratelimited(dev, "SC858x: exit unconfirmed, MT6375 interlock held\n");
}

static bool pump_ready(struct charger_device *pump, bool switching, u32 allowed_faults)
{
	bool enabled, ready;
	u32 faults;
	int temp;

	if (sc858x_cp_get_chip_ok(pump, &ready) || !ready ||
	    charger_dev_is_enabled(pump, &enabled) || enabled != switching ||
	    sc858x_cp_get_fault_type(pump, &faults) || (faults & ~allowed_faults))
		return false;
	if (switching && (sc858x_cp_get_tdie_c(pump, &temp) || temp >= 110))
		return false;
	return true;
}

/*
 * IBUS_UCP_FALL latches in fault_type until detach (prepare_pps clears
 * it only with after_detach). A transient slave UCP while enabling the
 * dual pumps at low VBAT would otherwise wedge PPS for the whole
 * attach session. Recover only when the sole latched faults are the
 * recoverable TSBAT/UCP bits, the pumps are stopped (the clear helper
 * stops the chip itself), and cap attempts per attach session so a
 * genuinely faulting pump cannot loop start/stop forever. Serious
 * faults are never cleared here.
 */
static bool pump_fault_recoverable_ucp(struct charger_device *pump)
{
	u32 faults;

	if (sc858x_cp_get_fault_type(pump, &faults) ||
	    !(faults & BIT(SC858X_FAULT_IBUS_UCP_FALL_BIT)))
		return false;
	return !(faults & ~(BIT(SC858X_FAULT_IBUS_UCP_FALL_BIT) |
			BIT(SC858X_FAULT_TSBAT_BIT)));
}

static bool try_recover_ucp_faults(struct rothko_pd_cp *cp,
			     struct device *dev)
{
	struct charger_device *pumps[2] = { cp->master, cp->slave };
	bool needed = false;
	int ret = 0, i;

	for (i = 0; i < ARRAY_SIZE(pumps); i++)
		if (pumps[i] && pump_fault_recoverable_ucp(pumps[i]))
			needed = true;
	if (!needed)
		return false;
	if (cp->ucp_clear_count >= ROTHKO_CP_UCP_CLEAR_MAX) {
		dev_warn_ratelimited(dev,
			"SC858x: UCP fault recovery exhausted (%u attempts), not clearing",
			cp->ucp_clear_count);
		return false;
	}
	for (i = 0; i < ARRAY_SIZE(pumps); i++) {
		if (!pumps[i] || !pump_fault_recoverable_ucp(pumps[i]))
			continue;
		ret = sc858x_cp_clear_fault_type(pumps[i]);
		if (ret)
			break;
	}
	if (ret) {
		dev_warn_ratelimited(dev, "SC858x: UCP fault clear failed: %d", ret);
		return false;
	}
	cp->ucp_clear_count++;
	dev_info_ratelimited(dev,
		"SC858x: cleared latched IBUS_UCP_FALL (attempt %u/%u)",
		cp->ucp_clear_count, ROTHKO_CP_UCP_CLEAR_MAX);
	return true;
}

struct rothko_pps_mode_cfg {
	int mode;
	int ratio;
	int apdo_min_mv;
	int apdo_max_mv;
	int apdo_ma;
	int init_mv;
	u64 power;
};

static int vbus_wait_low_tol(int ratio)
{
	switch (ratio) {
	case 1:
		return 300;
	case 2:
		return 450;
	default:
		return 800;
	}
}

static int vbus_wait_high_tol(int ratio)
{
	switch (ratio) {
	case 1:
		return 250;
	case 2:
		return 350;
	default:
		return 600;
	}
}

static int vbus_start_low_tol(int ratio)
{
	switch (ratio) {
	case 1:
		return 350;
	case 2:
		return 500;
	default:
		return 900;
	}
}

static int vbus_start_high_tol(int ratio)
{
	switch (ratio) {
	case 1:
		return 250;
	case 2:
		return 350;
	default:
		return 600;
	}
}

static int vbus_headroom_floor_mv(int base_mv, int ratio)
{
	int min_margin = ratio == 1 ? 80 : (ratio == 2 ? 160 : 300);

	return base_mv + max(base_mv * ROTHKO_CP_MIN_HEADROOM_PCT / 100, min_margin);
}

static int vbus_headroom_ceiling_mv(int base_mv, int ratio)
{
	int min_margin = ratio == 1 ? 550 : (ratio == 2 ? 900 : 0);

	return base_mv + max(base_mv * ROTHKO_CP_MAX_HEADROOM_PCT / 100, min_margin);
}

static int vbus_run_ov_margin(int ratio)
{
	switch (ratio) {
	case 1:
		return 300;
	case 2:
		return 450;
	default:
		return 700;
	}
}

static int vbus_run_uv_drop(int ratio)
{
	switch (ratio) {
	case 1:
		return 300;
	case 2:
		return 600;
	default:
		return 1200;
	}
}

static int vbus_run_uv_max_drop(int ratio)
{
	switch (ratio) {
	case 1:
		return 650;
	case 2:
		return 1200;
	default:
		return 2200;
	}
}

static int vbus_run_bat_margin(int ratio)
{
	switch (ratio) {
	case 1:
		return 120;
	case 2:
		return 200;
	default:
		return 300;
	}
}

static int vbus_run_hard_bat_margin(int ratio)
{
	switch (ratio) {
	case 1:
		return 250;
	case 2:
		return 350;
	default:
		return 600;
	}
}

static int find_pps_mode_cfg(struct rothko_pd_cp *cp, int mode, int bat_mv,
			     struct rothko_pps_mode_cfg *out)
{
	struct tcpm_power_cap_val cap;
	int ratio, min_pdo, max_vbus, max_ibus, headroom, start_mv;
	int best_raw_max_mv = INT_MAX;
	bool found = false;
	u8 index = 0;

	switch (mode) {
	case SC858X_MODE_4_1:
		ratio = 4;
		min_pdo = 16000;
		max_vbus = ROTHKO_PPS_4_1_MAX_MV;
		max_ibus = ROTHKO_PPS_4_1_MAX_IBUS_MA;
		headroom = 400;
		break;
	case SC858X_MODE_2_1:
		ratio = 2;
		min_pdo = 8000;
		max_vbus = ROTHKO_PPS_2_1_MAX_MV;
		max_ibus = ROTHKO_PPS_2_1_MAX_IBUS_MA;
		headroom = 240;
		break;
	case SC858X_MODE_1_1:
		ratio = 1;
		min_pdo = 5000;
		max_vbus = ROTHKO_PPS_1_1_MAX_MV;
		max_ibus = ROTHKO_PPS_1_1_MAX_IBUS_MA;
		headroom = 160;
		break;
	default:
		return -EINVAL;
	}

	start_mv = roundup(bat_mv * ratio + headroom, ROTHKO_PPS_STEP_MV);
	memset(out, 0, sizeof(*out));

	while (!tcpm_inquire_pd_source_apdo(cp->tcpc, TCPM_POWER_CAP_APDO_TYPE_PPS,
					   &index, &cap)) {
		int usable_max, ma;
		u64 power;

		if (cap.max_mv > ROTHKO_PPS_4_1_MAX_PDO_MV || cap.max_mv < min_pdo)
			continue;
		usable_max = min(cap.max_mv, max_vbus);
		if (cap.min_mv > start_mv || usable_max < start_mv)
			continue;
		ma = min(cap.ma, max_ibus);
		if (ma < 1000)
			continue;
		power = (u64)usable_max * ma;
		if (!found || power > out->power ||
		    (power == out->power && cap.max_mv < best_raw_max_mv)) {
			found = true;
			best_raw_max_mv = cap.max_mv;
			out->mode = mode;
			out->ratio = ratio;
			out->apdo_min_mv = cap.min_mv;
			out->apdo_max_mv = usable_max;
			out->apdo_ma = ma;
			out->init_mv = start_mv;
			out->power = power;
		}
	}

	return found ? 0 : -EOPNOTSUPP;
}

static void set_pps_mode(struct rothko_pd_cp *cp, const struct rothko_pps_mode_cfg *cfg)
{
	cp->mode = cfg->mode;
	cp->ratio = cfg->ratio;
	cp->apdo_min_mv = cfg->apdo_min_mv;
	cp->apdo_max_mv = cfg->apdo_max_mv;
	cp->apdo_ma = cfg->apdo_ma;
}

static int target_current(struct mtk_charger *info, const struct rothko_battery_sample *bat,
			  const struct rothko_pps_mode_cfg *cfg, int *ibat_ma);

static int select_pps_mode(struct mtk_charger *info, const struct rothko_battery_sample *bat,
			   int *init_mv, int *init_ma)
{
	static const int try_modes[3] = {
		SC858X_MODE_4_1,
		SC858X_MODE_2_1,
		SC858X_MODE_1_1,
	};
	struct rothko_pd_cp *cp = info->pd_cp;
	struct rothko_pps_mode_cfg best = {};
	u64 best_score = 0;
	bool found = false;
	int k;

	for (k = 0; k < ARRAY_SIZE(try_modes); k++) {
		struct rothko_pps_mode_cfg cfg;
		int ma, ibat;
		u64 score;

		if (find_pps_mode_cfg(cp, try_modes[k], bat->mv, &cfg))
			continue;
		ma = target_current(info, bat, &cfg, &ibat);
		if (ma < ROTHKO_PPS_START_MIN_MA || ibat < 1500)
			continue;
		score = cfg.power;
		if (cfg.mode == SC858X_MODE_4_1)
			score += 1000000ULL;
		else if (cfg.mode == SC858X_MODE_2_1)
			score += 500000ULL;
		if (!found || score > best_score) {
			found = true;
			best_score = score;
			best = cfg;
			*init_ma = ma;
		}
	}

	if (!found)
		return -EOPNOTSUPP;

	set_pps_mode(cp, &best);
	*init_mv = best.init_mv;
	return 0;
}

static bool has_any_pps_apdo(struct rothko_pd_cp *cp)
{
	struct tcpm_power_cap_val cap;
	u8 index = 0;

	while (!tcpm_inquire_pd_source_apdo(cp->tcpc, TCPM_POWER_CAP_APDO_TYPE_PPS,
					   &index, &cap)) {
		if (cap.max_mv >= 5000 && cap.max_mv <= ROTHKO_PPS_4_1_MAX_PDO_MV &&
		    cap.ma >= 1000)
			return true;
	}
	return false;
}

static int target_current(struct mtk_charger *info, const struct rothko_battery_sample *bat,
			  const struct rothko_pps_mode_cfg *cfg, int *ibat_ma)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct charger_data *primary = &info->chg_data[CHG1_SETTING];
	int fcc = READ_ONCE(primary->thermal_charging_current_limit);
	int aicr = READ_ONCE(primary->thermal_input_current_limit);
	int master = READ_ONCE(info->chg_data[HVDVCHG1_SETTING].thermal_input_current_limit);
	int slave = READ_ONCE(info->chg_data[HVDVCHG2_SETTING].thermal_input_current_limit);
	int smart = READ_ONCE(info->sc.sc_ibat);
	int ratio = cfg ? cfg->ratio : cp->ratio;
	bool fast = rothko_fastchg_mode_enabled();
	int mode_max_ibus, mode_max_ibat, ma;

	switch (cfg ? cfg->mode : cp->mode) {
	case SC858X_MODE_1_1:
		mode_max_ibus = fast ? ROTHKO_PPS_1_1_MAX_IBUS_MA :
				min_t(int, cp->stock_max_ibus, ROTHKO_PPS_1_1_MAX_IBUS_MA);
		mode_max_ibat = ROTHKO_PPS_1_1_MAX_IBAT_MA;
		break;
	case SC858X_MODE_2_1:
		mode_max_ibus = fast ? ROTHKO_PPS_2_1_MAX_IBUS_MA : (int)cp->stock_max_ibus;
		mode_max_ibat = fast ? ROTHKO_PPS_2_1_MAX_IBAT_MA : 12000;
		break;
	default:
		mode_max_ibus = fast ? ROTHKO_PPS_4_1_MAX_IBUS_MA : (int)cp->stock_max_ibus;
		mode_max_ibat = fast ? ROTHKO_PPS_4_1_MAX_IBAT_MA : (int)cp->stock_max_fcc;
		break;
	}
	ma = min(cfg ? cfg->apdo_ma : cp->apdo_ma, mode_max_ibus);

	*ibat_ma = min(mode_max_ibat, bat->temp_ibat_ma);
	if (fast && bat->soc > ROTHKO_PPS_TAPER_START_SOC) {
		int taper_window = ROTHKO_PPS_HIGH_SOC - ROTHKO_PPS_TAPER_START_SOC;
		int remaining = ROTHKO_PPS_HIGH_SOC - bat->soc;
		int soc_limit = ROTHKO_PPS_TAPER_IBAT_MA +
				(mode_max_ibat - ROTHKO_PPS_TAPER_IBAT_MA) *
				remaining / taper_window;

		*ibat_ma = min(*ibat_ma, soc_limit);
	}
	if (fcc >= 0)
		*ibat_ma = min(*ibat_ma, fcc / 1000);
	if (smart >= 0)
		*ibat_ma = min(*ibat_ma, smart / 1000);

	/* At full 4:1 power the PPS contract needs conversion headroom.
	 * Keep all derated battery targets and bus limits on the request.
	 */
	if (!fast || ratio != 4 || *ibat_ma < ROTHKO_PPS_4_1_MAX_IBAT_MA)
		ma = min(ma, DIV_ROUND_UP(*ibat_ma, ratio));
	if (aicr >= 0)
		ma = min(ma, aicr / 1000);
	if (master >= 0 && slave >= 0)
		ma = min(ma, (master + slave) / 1000);
	else if (master >= 0)
		ma = min(ma, (master / 1000) * 2);
	else if (slave >= 0)
		ma = min(ma, (slave / 1000) * 2);
	return rounddown(ma, 50);
}

static int request_pps(struct rothko_pd_cp *cp, int mv, int ma)
{
	struct tcpm_remote_power_cap caps;
	bool fixed;
	int active_mv, ret;

	ret = tcpm_dpm_pd_request_pps(cp->tcpc, cp->attach_gen, mv, ma);
	if (ret == TCP_DPM_RET_DENIED_NOT_READY ||
	    ret == TCP_DPM_RET_DROP_PE_BUSY ||
	    ret == TCP_DPM_RET_WAIT)
		return -EAGAIN;
	if (ret != TCP_DPM_RET_SUCCESS ||
	    read_contract(cp, &caps, &active_mv, &fixed) || fixed ||
	    caps.attach_gen != cp->attach_gen || active_mv != mv)
		return -EIO;

	cp->request_mv = mv;
	cp->request_ma = ma;
	cp->pd_busy_count = 0;
	cp->next_tune_at = ktime_add_ms(ktime_get_boottime(), ROTHKO_PPS_TUNE_INTERVAL_MS);
	return 0;
}

static bool charger_policies_allow(struct mtk_charger *info)
{
	return !sc858x_is_global_otg_active() &&
	       info->enable_hv_charging && info->select_adapter_idx == PD &&
	       (!info->enable_fast_charging_indicator || info->fast_charging_indicator & PE5_ID) &&
	       !READ_ONCE(info->force_disable_pp[CHG1_SETTING]) &&
	       READ_ONCE(info->enable_pp[CHG1_SETTING]) &&
	       !READ_ONCE(info->sc.disable_charger) &&
	       info->bootmode != 1 && info->bootmode != 2 &&
	       info->bootmode != 4 && info->bootmode != 8 && info->bootmode != 9;
}

static int configure_pumps(struct rothko_pd_cp *cp, bool after_detach)
{
	int ret;

	ret = sc858x_cp_prepare_pps(cp->master, cp->mode, after_detach);
	if (!ret)
		ret = sc858x_cp_prepare_pps(cp->slave, cp->mode, after_detach);
	if (!ret)
		ret = sc858x_cp_enable_adc(cp->master, true);
	if (!ret)
		ret = sc858x_cp_enable_adc(cp->slave, true);
	return ret;
}

static int yield_other_algos_to_5v(struct mtk_charger *info)
{
	bool stopped_any = false;
	int i, ret;

	for (i = 0; i < MAX_ALG_NO; i++) {
		if (info->alg[i] && chg_alg_is_algo_running(info->alg[i]) > 0) {
			ret = chg_alg_stop_algo(info->alg[i]);
			if (ret)
				return -EBUSY;
			stopped_any = true;
		}
	}
	return stopped_any;
}

static bool start_pps(struct mtk_charger *info)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	u32 allowed_faults = BIT(SC858X_FAULT_TSBAT_BIT);
	bool after_detach = cp->detached_exit;
	struct tcpm_remote_power_cap caps;
	struct rothko_battery_sample sample;
	int mv, init_mv, ma, chgvin_min, chgvin_max, ret;
	bool fixed, buck;

	if (read_contract(cp, &caps, &mv, &fixed))
		return false;

	if (cp->attach_gen != caps.attach_gen) {
		cp->attach_gen = caps.attach_gen;
		cp->check_5v_until = 0;
		cp->fail_count = 0;
		cp->taper_done = false;
		cp->retry_after = 0;
		cp->ucp_clear_count = 0;
	}

	if (cp->taper_done)
		return false;
	if (cp->retry_after && ktime_before(ktime_get_boottime(), cp->retry_after))
		return false;
	if (cp->fail_count >= ROTHKO_CP_MAX_FAIL_COUNT)
		cp->fail_count = 0;

	/*
	 * Verify every PPS precondition before yielding to 5V. Yielding stops
	 * mtk_pd and renegotiates a fixed 5V contract; doing that while the
	 * pumps are not ready (fault, buck still on, VBUS not at 5V) drops a
	 * 120W session to 500mA trickle for ~20s and churns PD renegotiation.
	 */
	if (after_detach)
		allowed_faults |= BIT(SC858X_FAULT_IBUS_UCP_FALL_BIT);
	if (charger_dev_is_powerpath_enabled(info->chg1_dev, &buck) || !buck ||
	    battery_sample(info, &sample) || sample.mv >= sample.cv_mv ||
	    select_pps_mode(info, &sample, &init_mv, &ma))
		return false;

	if (!pump_ready(cp->master, false, allowed_faults) ||
	    !pump_ready(cp->slave, false, allowed_faults)) {
		/* Pumps are disabled here; a latched UCP-only fault is recoverable. */
		try_recover_ucp_faults(cp, &info->pdev->dev);
		if (!pump_ready(cp->master, false, allowed_faults) ||
		    !pump_ready(cp->slave, false, allowed_faults))
			return false;
	}

	if (cp->check_5v_until) {
		if (!fixed || mv != 5000) {
			if (ktime_before(ktime_get_boottime(), cp->check_5v_until))
				return true;
			cp->check_5v_until = 0;
			dev_warn_ratelimited(&info->pdev->dev,
				"SC858x: fixed 5 V contract not confirmed, got %d mV\n", mv);
			return false;
		}
		cp->check_5v_until = 0;
	}
	ret = yield_other_algos_to_5v(info);
	if (ret < 0)
		return false;
	if (ret || !fixed || mv != 5000) {
		if (!fixed_5v(cp, cp->attach_gen)) {
			ret = tcpm_dpm_pd_request(cp->tcpc, 5000, 3000, NULL);
			if (ret != TCP_DPM_RET_SUCCESS) {
				dev_warn_ratelimited(&info->pdev->dev,
					"SC858x: fixed 5 V request failed: %d\n", ret);
				return false;
			}
		}
		cp->check_5v_until = ktime_add_ms(ktime_get_boottime(), 1500);
		return true;
	}

	if (charger_dev_get_adc(info->chg1_dev, ADC_CHANNEL_VBUS, &chgvin_min, &chgvin_max) ||
	    chgvin_min < 4400000 || chgvin_max > 5600000)
		return false;

	if (tcpm_claim_board_pps(cp->tcpc, caps.attach_gen))
		return false;

	cp->attach_gen = caps.attach_gen;
	cp->verified_session = xiaomi_pd_verified(info);
	dev_info(&info->pdev->dev,
		 "SC858x: start PPS %d:1 (xm_verified=%d apdo=%d-%dmV/%dmA init=%dmV)\n",
		 cp->ratio, cp->verified_session, cp->apdo_min_mv, cp->apdo_max_mv,
		 cp->apdo_ma, init_mv);
	cp->detached_exit = false;
	cp->start_tune_steps = 0;
	cp->downshift_count = 0;
	cp->ocp_strikes = 0;
	cp->transient_errors = 0;
	cp->sample_mv = 0;
	cp->held = true;
	if (mt6375_pps_hold(info->chg1_dev, true, false) || configure_pumps(cp, after_detach))
		goto fail;
	cp->isolated = true;
	if (set_isolation(cp, true) || !fixed_5v(cp, cp->attach_gen) ||
	    !wait_vbus(cp, 4400, 5600) ||
	    !pump_ready(cp->master, false, 0) || !pump_ready(cp->slave, false, 0) ||
	    request_pps(cp, init_mv, ma) ||
	    !wait_vbus(cp, init_mv - vbus_wait_low_tol(cp->ratio),
		       init_mv + vbus_wait_high_tol(cp->ratio)))
		goto fail;
	cp->enable_at = ktime_add_ms(ktime_get_boottime(), ROTHKO_PPS_SETTLE_MS);
	return true;

fail:
	stop_pps(info, true);
	return cp->held;
}

static bool enable_pumps_after_settle(struct mtk_charger *info,
				      const struct rothko_battery_sample *bat)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct device *dev = &info->pdev->dev;
	struct tcpm_remote_power_cap caps;
	const int step_mv = cp->ratio * ROTHKO_PPS_STEP_MV;
	ktime_t switch_deadline;
	u32 tcpc_mv, master_mv, master_faults, slave_faults;
	int mv, base_mv, floor_mv, ceiling_mv, next_mv, low_mv, high_mv, req_ret;
	int ma, ibat;
	bool fixed;

	if (gpio_get_value_cansleep(cp->gpio) != 1 ||
	    read_contract(cp, &caps, &mv, &fixed) || fixed ||
	    caps.attach_gen != cp->attach_gen || mv != cp->request_mv ||
	    !pump_ready(cp->master, false, 0) || !pump_ready(cp->slave, false, 0))
		return false;
	ma = target_current(info, bat, NULL, &ibat);
	if (bat->mv >= bat->cv_mv || ma < 600 || ibat < 1500)
		return false;
	if (ktime_before(ktime_get_boottime(), cp->enable_at))
		return true;

	if (!read_vbus_pair(cp, &tcpc_mv, &master_mv)) {
		dev_warn(dev, "SC858x: cannot confirm PPS VBUS at both inputs\n");
		return false;
	}

	low_mv = min(tcpc_mv, master_mv);
	high_mv = max(tcpc_mv, master_mv);
	base_mv = bat->mv * cp->ratio;
	floor_mv = vbus_headroom_floor_mv(base_mv, cp->ratio);
	ceiling_mv = vbus_headroom_ceiling_mv(base_mv, cp->ratio);
	if (low_mv < mv - vbus_start_low_tol(cp->ratio) ||
	    high_mv > mv + vbus_start_high_tol(cp->ratio) ||
	    (low_mv <= floor_mv && high_mv >= ceiling_mv)) {
		dev_warn(dev, "SC858x: inconsistent PPS VBUS (request %d, TCPC %u, master %u mV)\n",
			 mv, tcpc_mv, master_mv);
		return false;
	}
	next_mv = mv;
	if (low_mv <= floor_mv || high_mv >= ceiling_mv) {
		next_mv = mv + (low_mv <= floor_mv ? step_mv : -step_mv);
		next_mv = clamp(next_mv, cp->apdo_min_mv, cp->apdo_max_mv);
		if (next_mv == mv || cp->start_tune_steps >= ROTHKO_PPS_START_TUNE_LIMIT) {
			dev_warn(dev, "SC858x: PPS startup tune limit (TCPC %u, master %u, window %d-%d mV)\n",
				 tcpc_mv, master_mv, floor_mv, ceiling_mv);
			return false;
		}
		dev_info(dev, "SC858x: PPS startup tune %d -> %d mV (TCPC %u, master %u, window %d-%d mV)\n",
			 mv, next_mv, tcpc_mv, master_mv, floor_mv, ceiling_mv);
	}
	if (next_mv != mv || ma < cp->request_ma) {
		req_ret = request_pps(cp, next_mv, ma);
		if (req_ret == -EAGAIN) {
			if (++cp->pd_busy_count >= ROTHKO_CP_TRANSIENT_LIMIT)
				return false;
			cp->enable_at = ktime_add_ms(ktime_get_boottime(), 100);
			return true;
		}
		if (req_ret)
			return false;
		if (next_mv != mv)
			cp->start_tune_steps++;
		cp->enable_at = ktime_add_ms(ktime_get_boottime(), ROTHKO_PPS_SETTLE_MS);
		return true;
	}

	dev_info(dev, "SC858x: PPS settled, enabling pumps %d:1 (request %d mV, VBAT %d mV)\n",
		 cp->ratio, mv, bat->mv);
	if (charger_dev_enable(cp->master, true) || charger_dev_enable(cp->slave, true))
		return false;

	switch_deadline = ktime_add_ms(ktime_get_boottime(), ROTHKO_CP_SWITCH_TIMEOUT_MS);
	for (;;) {
		if (sc858x_cp_get_fault_type(cp->master, &master_faults) ||
		    sc858x_cp_get_fault_type(cp->slave, &slave_faults) ||
		    master_faults || slave_faults)
			return false;
		if (pump_ready(cp->master, true, 0) && pump_ready(cp->slave, true, 0)) {
			cp->enable_at = 0;
			cp->running = true;
			cp->run_started_at = ktime_get_boottime();
			dev_info(dev, "SC858x: both pumps on %d:1 at %d mV, RDO %d mA\n",
				 cp->ratio, mv, cp->request_ma);
			return true;
		}
		if (!ktime_before(ktime_get_boottime(), switch_deadline))
			break;
		msleep(20);
	}

	dev_warn(dev, "SC858x: dual pump switching unconfirmed after %d ms\n",
		 ROTHKO_CP_SWITCH_TIMEOUT_MS);
	return false;
}

static int calc_step_ibatt(int ibat_target, int ibat_now)
{
	int diff = ibat_target - ibat_now;

	if (diff > 650)
		return 5;
	if (diff > 300)
		return 2;
	if (diff > 150)
		return 1;
	if (diff >= -50)
		return 0;
	if (diff < -650)
		return -5;
	if (diff < -300)
		return -2;
	return -1;
}

static int calc_step_vbatt(int cv_mv, int vbat_mv)
{
	int diff = cv_mv - vbat_mv;

	if (diff > 250)
		return 5;
	if (diff > 100)
		return 2;
	if (diff > 5)
		return 1;
	if (diff >= -5)
		return 0;
	if (diff < -15)
		return -4;
	return -2;
}

static int calc_step_ibus(int ibus_limit, int ibus_now)
{
	int diff = ibus_limit - ibus_now;

	/*
	 * diff is in mA; one step is ROTHKO_PPS_STEP_MV (20 mV).
	 * Deadband: raise VBUS only when >80 mA under the limit, hold
	 * within [-50, 80] mA, lower when >50 mA over. The old '> -30 -> +1'
	 * raised VBUS even when already over the limit, which drove the
	 * steady-state sawtooth at high VBUS.
	 */
	if (diff > 500)
		return 5;
	if (diff > 200)
		return 2;
	if (diff > 80)
		return 1;
	if (diff >= -50)
		return 0;
	if (diff < -300)
		return -2;
	return -1;
}

static int calc_step_vbus(int vbus_limit, int vbus_now)
{
	int diff = vbus_limit - vbus_now;

	if (diff > 600)
		return 5;
	if (diff > 250)
		return 2;
	if (diff >= 0)
		return 1;
	return -2;
}

static bool switch_pps_mode(struct mtk_charger *info,
			    const struct rothko_battery_sample *bat,
			    const struct rothko_pps_mode_cfg *cfg)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct device *dev = &info->pdev->dev;
	int ret = -EIO, retry, ma, ibat;

	ma = target_current(info, bat, cfg, &ibat);
	if (bat->mv >= bat->cv_mv || ma < 600 || ibat < 1500)
		return false;

	dev_info(dev, "SC858x: downshift PPS %d:1 -> %d:1 (bat=%d mV, init=%d mV, apdo=%d-%d mV/%d mA)\n",
		 cp->ratio, cfg->ratio, bat->mv, cfg->init_mv,
		 cfg->apdo_min_mv, cfg->apdo_max_mv, cfg->apdo_ma);

	/* Keep cp->held and cp->isolated asserted across the gear transition. */
	if (stop_pumps(cp)) {
		dev_warn(dev, "SC858x: downshift failed to stop pumps\n");
		return false;
	}

	set_pps_mode(cp, cfg);
	for (retry = 0; retry < ROTHKO_CP_TRANSIENT_LIMIT; retry++) {
		ret = request_pps(cp, cfg->init_mv, ma);
		if (ret != -EAGAIN)
			break;
		msleep(50);
	}
	if (ret) {
		dev_warn(dev, "SC858x: downshift PPS request %d mV/%d mA failed (%d)\n",
			 cfg->init_mv, ma, ret);
		return false;
	}

	if (!wait_vbus(cp, cfg->init_mv - vbus_wait_low_tol(cfg->ratio),
		       cfg->init_mv + vbus_wait_high_tol(cfg->ratio))) {
		dev_warn(dev, "SC858x: downshift VBUS settle timeout for %d mV\n",
			 cfg->init_mv);
		return false;
	}

	ret = configure_pumps(cp, false);
	if (ret) {
		dev_warn(dev, "SC858x: downshift configure_pumps %d:1 failed (%d)\n",
			 cfg->ratio, ret);
		return false;
	}

	cp->running = false;
	cp->enable_at = ktime_add_ms(ktime_get_boottime(), ROTHKO_PPS_SETTLE_MS);
	cp->start_tune_steps = 0;
	cp->downshift_count = 0;
	cp->taper_count = 0;
	cp->ocp_strikes = 0;
	cp->transient_errors = 0;
	return true;
}

static bool update_pps(struct mtk_charger *info, const struct rothko_battery_sample *bat)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct device *dev = &info->pdev->dev;
	struct tcpm_remote_power_cap caps;
	u32 master_ma, slave_ma, master_mv, tcpc_mv;
	int mv, ma, ibat, measured, total_ma, ibus_limit, vbus_limit, max_mv;
	int s_ibat, s_vbat, s_ibus, s_vbus, final_step, vbus_min, vbus_max, vbus_floor, req_ret;
	int hw_ibus_cap, hw_ibat_cap;
	bool fixed;

	if (ktime_ms_delta(ktime_get_boottime(), cp->run_started_at) >= 2000) {
		cp->fail_count = 0;
		cp->ucp_clear_count = 0;
	}

	ma = target_current(info, bat, NULL, &ibat);
	if (ma < 600 || ibat < 1500) {
		dev_info(dev, "SC858x: exit PPS due to low target (ibus=%d mA ibat=%d mA)\n",
			 ma, ibat);
		return false;
	}
	if (gpio_get_value_cansleep(cp->gpio) != 1) {
		dev_warn(dev, "SC858x: isolation GPIO dropped during PPS\n");
		return false;
	}
	if (!pump_ready(cp->master, true, 0) || !pump_ready(cp->slave, true, 0)) {
		dev_warn_ratelimited(dev, "SC858x: pump fault/not-ready during PPS\n");
		return false;
	}
	if (read_contract(cp, &caps, &measured, &fixed) || fixed ||
	    caps.attach_gen != cp->attach_gen || measured != cp->request_mv) {
		dev_warn_ratelimited(dev, "SC858x: PD contract lost/changed during PPS (req=%d)\n",
			 cp->request_mv);
		return false;
	}
	if (!read_vbus_pair(cp, &tcpc_mv, &master_mv) ||
	    sc858x_cp_get_ibus_ma(cp->master, &master_ma) ||
	    sc858x_cp_get_ibus_ma(cp->slave, &slave_ma)) {
		if (++cp->transient_errors < ROTHKO_CP_TRANSIENT_LIMIT) {
			dev_warn_ratelimited(dev,
					     "SC858x: transient ADC/VBUS read mismatch (%u/%u)\n",
					     cp->transient_errors, ROTHKO_CP_TRANSIENT_LIMIT);
			return true;
		}
		dev_warn(dev, "SC858x: persistent ADC/VBUS read failure during PPS\n");
		return false;
	}
	vbus_min = min(tcpc_mv, master_mv);
	vbus_max = max(tcpc_mv, master_mv);
	if (vbus_max > measured + vbus_run_ov_margin(cp->ratio)) {
		dev_warn(dev, "SC858x: PPS VBUS overvoltage (req=%d tcpc=%u master=%u mode=%d:1)\n",
			 measured, tcpc_mv, master_mv, cp->ratio);
		return false;
	}
	vbus_floor = min(measured - vbus_run_uv_drop(cp->ratio),
			 max(3000, bat->mv * cp->ratio - vbus_run_bat_margin(cp->ratio)));
	vbus_floor = max(vbus_floor, measured - vbus_run_uv_max_drop(cp->ratio));
	if (vbus_min < vbus_floor) {
		if (vbus_min < bat->mv * cp->ratio - vbus_run_hard_bat_margin(cp->ratio) ||
		    ++cp->transient_errors >= ROTHKO_CP_TRANSIENT_LIMIT) {
			dev_warn(dev,
				 "SC858x: PPS VBUS undervoltage (req=%d tcpc=%u master=%u floor=%d bat=%d mode=%d:1)\n",
				 measured, tcpc_mv, master_mv, vbus_floor, bat->mv, cp->ratio);
			return false;
		}
		dev_warn_ratelimited(dev,
				     "SC858x: transient low VBUS (req=%d tcpc=%u master=%u floor=%d, %u/%u)\n",
				     measured, tcpc_mv, master_mv, vbus_floor,
				     cp->transient_errors, ROTHKO_CP_TRANSIENT_LIMIT);
		return true;
	}
	cp->transient_errors = 0;

	cp->sample_mv = master_mv;
	cp->sample_master_ma = master_ma;
	cp->sample_slave_ma = slave_ma;
	total_ma = master_ma + slave_ma;

	switch (cp->mode) {
	case SC858X_MODE_1_1:
		hw_ibus_cap = 6000;
		hw_ibat_cap = 6000;
		break;
	case SC858X_MODE_2_1:
		hw_ibus_cap = 6600;
		hw_ibat_cap = 13200;
		break;
	default:
		hw_ibus_cap = 6600;
		hw_ibat_cap = 23500;
		break;
	}
	if (total_ma > hw_ibus_cap || bat->ma > hw_ibat_cap) {
		if (++cp->ocp_strikes >= ROTHKO_CP_OCP_STRIKE_LIMIT) {
			dev_warn(dev, "SC858x: persistent HW overcurrent IBUS=%d IBAT=%d\n",
				 total_ma, bat->ma);
			return false;
		}
	} else {
		cp->ocp_strikes = 0;
	}

	if (bat->mv >= bat->cv_mv - ROTHKO_PPS_CV_MARGIN_MV &&
	    bat->charging && bat->ma < ROTHKO_PPS_TAPER_IBAT_MA) {
		if (++cp->taper_count >= ROTHKO_PPS_TAPER_COUNT) {
			dev_info(dev, "SC858x: PPS CV taper complete at %d mV, %d mA (SOC %d%%)\n",
				 bat->mv, bat->ma, bat->soc);
			cp->taper_done = true;
			return false;
		}
	} else {
		cp->taper_count = 0;
	}

	{
		int next_mode = -1;

		if (cp->mode == SC858X_MODE_4_1 && ibat <= ROTHKO_CP_DOWNSHIFT_4_TO_2_MA)
			next_mode = SC858X_MODE_2_1;
		else if (cp->mode == SC858X_MODE_2_1 && ibat <= ROTHKO_CP_DOWNSHIFT_2_TO_1_MA)
			next_mode = SC858X_MODE_1_1;

		if (next_mode >= 0) {
			struct rothko_pps_mode_cfg next_cfg;

			if (!find_pps_mode_cfg(cp, next_mode, bat->mv, &next_cfg)) {
				if (++cp->downshift_count >= ROTHKO_CP_DOWNSHIFT_COUNT)
					return switch_pps_mode(info, bat, &next_cfg);
			} else {
				cp->downshift_count = 0;
			}
		} else {
			cp->downshift_count = 0;
		}
	}

	vbus_limit = cp->apdo_max_mv;
	/* Regulate against the battery target, independent of PPS headroom. */
	ibus_limit = rounddown(DIV_ROUND_UP(ibat, cp->ratio), 50);
	ibus_limit = min3(ibus_limit, ma, cp->apdo_ma - 50);
	if (ibus_limit < 500)
		ibus_limit = 500;

	s_ibat = calc_step_ibatt(ibat, bat->ma);
	s_vbat = calc_step_vbatt(bat->cv_mv, bat->mv);
	s_ibus = calc_step_ibus(ibus_limit, total_ma);
	s_vbus = calc_step_vbus(vbus_limit, master_mv);
	final_step = min(min(s_ibat, s_vbat), min(s_ibus, s_vbus));

	if (final_step > 0 && ktime_before(ktime_get_boottime(), cp->next_tune_at))
		final_step = 0;

	max_mv = min(cp->apdo_max_mv,
		     rounddown(vbus_headroom_ceiling_mv(bat->mv * cp->ratio, cp->ratio),
			       ROTHKO_PPS_STEP_MV));
	if (max_mv < cp->apdo_min_mv)
		max_mv = cp->apdo_min_mv;

	mv = cp->request_mv + final_step * ROTHKO_PPS_STEP_MV;
	mv = clamp(mv, cp->apdo_min_mv, max_mv);
	mv = rounddown(mv, ROTHKO_PPS_STEP_MV);

	if (mv == cp->request_mv && ma == cp->request_ma)
		return true;
	req_ret = request_pps(cp, mv, ma);
	if (req_ret == -EAGAIN) {
		if (++cp->pd_busy_count < ROTHKO_CP_TRANSIENT_LIMIT) {
			dev_info_ratelimited(dev,
					     "SC858x: PD PE busy on PPS tune %d->%d mV (%u/%u), retrying\n",
					     cp->request_mv, mv, cp->pd_busy_count,
					     ROTHKO_CP_TRANSIENT_LIMIT);
			return true;
		}
		dev_warn(dev, "SC858x: persistent PD PE busy on PPS tune %d->%d mV\n",
			 cp->request_mv, mv);
		return false;
	}
	if (req_ret) {
		dev_warn(dev, "SC858x: PPS request %d mV / %d mA failed (%d)\n",
			 mv, ma, req_ret);
		return false;
	}
	return true;
}

static bool should_wait_pd_verify(struct mtk_charger *info)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct tcpm_remote_power_cap caps;
	ktime_t now;
	s64 elapsed_ms;
	int mv;
	bool fixed;

	if (!cp->tcpc || read_contract(cp, &caps, &mv, &fixed)) {
		cp->verify_waiting = false;
		return false;
	}

	now = ktime_get_boottime();
	if (cp->verify_seen_gen != caps.attach_gen) {
		cp->verify_seen_gen = caps.attach_gen;
		cp->verify_first_seen = now;
	}

	if (pd_verify_finished(info) && !pd_verify_in_progress(info)) {
		cp->verify_waiting = false;
		return false;
	}

	elapsed_ms = ktime_ms_delta(now, cp->verify_first_seen);
	if (pd_verify_in_progress(info)) {
		cp->verify_waiting = elapsed_ms < ROTHKO_VERIFY_ACTIVE_MAX_MS;
		if (cp->verify_waiting) {
			int ret = yield_other_algos_to_5v(info);

			if (ret > 0 && (!fixed || mv != 5000))
				ret = tcpm_dpm_pd_request(cp->tcpc, 5000, 3000, NULL);
			else if (ret > 0)
				ret = 0;
			if (ret)
				dev_warn_ratelimited(&info->pdev->dev,
					"SC858x: PD verify handoff failed: %d\n", ret);
		}
		return cp->verify_waiting;
	}

	cp->verify_waiting = elapsed_ms < ROTHKO_VERIFY_GRACE_MS;
	return cp->verify_waiting;
}

static bool poll_pumps(struct mtk_charger *info, bool allow)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct rothko_battery_sample bat;
	bool policy_ok, allowed;
	int bat_ret = -ENODEV;

	policy_ok = allow && charger_policies_allow(info);
	allowed = policy_ok;
	if (allowed) {
		if (!cp->master)
			cp->master = get_charger_by_name("cp_master");
		if (!cp->slave)
			cp->slave = get_charger_by_name("cp_slave");
		if (!cp->bms)
			cp->bms = power_supply_get_by_name("bms");
		if (cp->tcpc && cp->master && cp->slave && cp->bms)
			bat_ret = battery_sample(info, &bat);
		allowed = !bat_ret;
	}
	if (cp->held) {
		cp->verify_waiting = false;
		if (!cp->verified_session &&
		    (pd_verify_in_progress(info) || xiaomi_pd_verified(info))) {
			dev_info(&info->pdev->dev,
				 "SC858x: stopping unverified PPS for Xiaomi 120W upgrade\n");
			stop_pps(info, false);
			if (!cp->held) {
				cp->fail_count = 0;
				cp->retry_after = 0;
			}
			return true;
		}
		if (!allowed && policy_ok && cp->running &&
		    bat_ret != 0 && bat_ret != -ERANGE &&
		    gpio_get_value_cansleep(cp->gpio) == 1 &&
		    pump_ready(cp->master, true, 0) &&
		    pump_ready(cp->slave, true, 0) &&
		    ++cp->transient_errors < ROTHKO_CP_TRANSIENT_LIMIT) {
			dev_warn_ratelimited(&info->pdev->dev,
					     "SC858x: transient BMS read error (%d, %u/%u)\n",
					     bat_ret, cp->transient_errors,
					     ROTHKO_CP_TRANSIENT_LIMIT);
			return true;
		}
		if (allowed && cp->enable_at && enable_pumps_after_settle(info, &bat))
			return true;
		if (allowed && cp->running && update_pps(info, &bat))
			return true;
		stop_pps(info, !cp->taper_done && (allowed || (policy_ok && bat_ret != -ERANGE)));
		return cp->held;
	}

	if (allow && charger_policies_allow(info) && should_wait_pd_verify(info))
		return true;

	cp->verify_waiting = false;
	if (allowed && start_pps(info))
		return true;
	cp->check_5v_until = 0;
	return false;
}

static int rothko_apdo_tier(const struct tcpm_remote_power_cap *caps)
{
	int index, watts = 0;

	for (index = 0; index < caps->nr; index++) {
		if (caps->type[index] == TCPM_POWER_CAP_VAL_TYPE_AUGMENT)
			watts = max(watts, caps->max_mv[index] * caps->ma[index] / 1000000);
	}
	switch (watts) {
	case 0: return 0;
	case 50: return 50;
	case 51 ... 64: return 55;
	case 65: return 65;
	case 66 ... 67: return 67;
	case 68 ... 95: return 90;
	case 96 ... 109: return 100;
	case 110 ... 135: return 120;
	default: return watts > 135 ? 120 : 33;
	}
}

bool rothko_pd_cp_poll(struct mtk_charger *info, bool allow)
{
	struct rothko_pd_cp *cp = info->pd_cp;
	struct tcpm_remote_power_cap caps;
	int mv, watts = 0, fixed_watts = 0, type = 0;
	bool active, fixed, pps, was_running;

	if (!cp)
		return false;
	if (!cp->tcpc)
		cp->tcpc = tcpc_dev_get_by_name("type_c_port0");
	was_running = cp->running;
	active = poll_pumps(info, allow);
	if (was_running != cp->running && !IS_ERR_OR_NULL(info->psy1))
		power_supply_changed(info->psy1);
	if (cp->tcpc && !read_contract(cp, &caps, &mv, &fixed)) {
		int i;

		watts = rothko_apdo_tier(&caps);
		for (i = 0; i < caps.nr; i++) {
			if (caps.type[i] == TCPM_POWER_CAP_VAL_TYPE_FIXED)
				fixed_watts = max(fixed_watts,
						  caps.max_mv[i] * caps.ma[i] / 1000000);
		}
		if (allow && info->battery_temp >= 0 && info->battery_temp <= 52) {
			pps = !fixed && caps.type[caps.selected_cap_idx - 1] == TCPM_POWER_CAP_VAL_TYPE_AUGMENT;
			type = 1;
			if (watts && (pps || has_any_pps_apdo(cp) ||
				      (info->adapter_dev[PD] &&
				       adapter_dev_get_property(info->adapter_dev[PD], CAP_TYPE) == MTK_PD_APDO)))
				type = watts >= 50 ? 4 : 3;
		}
	}
	mt6375_report_pd_tier(info, watts, type, fixed_watts);
	{
		struct adapter_device *pd = info->adapter_dev[PD];
		int cap_type = pd ? adapter_dev_get_property(pd, CAP_TYPE) : MTK_CAP_TYPE_UNKNOWN;
		int pd_type_val = 0;

		if (cap_type == MTK_PD_APDO || (cp->tcpc && has_any_pps_apdo(cp)))
			pd_type_val = 5;
		else if (cap_type == MTK_PD)
			pd_type_val = 3;
		mt6375_report_pd_auth(info,
				      pd && pd->verifed,
				      pd && pd->verify_process,
				      pd && pd->verify_done,
				      pd_type_val);
	}
	return active;
}

bool rothko_pd_cp_active(struct mtk_charger *info)
{
	return info->pd_cp && info->pd_cp->held;
}

bool rothko_pd_cp_attached(struct mtk_charger *info)
{
	return rothko_pd_cp_active(info) &&
	       tcpm_inquire_typec_attach_state(info->pd_cp->tcpc) == TYPEC_ATTACHED_SNK;
}

bool rothko_pd_cp_switching(struct mtk_charger *info)
{
	return info->pd_cp && (info->pd_cp->check_5v_until ||
			       (info->pd_cp->held && !info->pd_cp->running));
}

bool rothko_pd_cp_verifying(struct mtk_charger *info)
{
	return info->pd_cp && info->pd_cp->verify_waiting;
}

static int rothko_battery_cdev_get_max(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = ROTHKO_STOCK_THERMAL_LEVELS - 1;
	return 0;
}

static int rothko_battery_cdev_get_cur(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = rothko_get_thermal_level();
	return 0;
}

static int rothko_battery_cdev_set_cur(struct thermal_cooling_device *cdev, unsigned long state)
{
	if (state >= ROTHKO_STOCK_THERMAL_LEVELS)
		return -EINVAL;
	return rothko_set_thermal_level((int)state);
}

static const struct thermal_cooling_device_ops rothko_battery_cdev_ops = {
	.get_max_state = rothko_battery_cdev_get_max,
	.get_cur_state = rothko_battery_cdev_get_cur,
	.set_cur_state = rothko_battery_cdev_set_cur,
};

static int rothko_fastchg_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", atomic_read(&rothko_fastchg_mode));
	return 0;
}

static int rothko_fastchg_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, rothko_fastchg_proc_show, NULL);
}

static ssize_t rothko_fastchg_proc_write(struct file *file, const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	struct mtk_charger *info = g_rothko_chg_info;
	char kbuf[16];
	int val, old, ret;

	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	if (kstrtoint(strim(kbuf), 0, &val) || (val != 0 && val != 1))
		return -EINVAL;

	if (!info)
		return -ENODEV;
	/* Publish the mode and its cooling limit in the same policy cycle. */
	mutex_lock(&info->charger_lock);
	old = atomic_xchg(&rothko_fastchg_mode, val);
	ret = notifier_to_errno(blocking_notifier_call_chain(&rothko_fastchg_notifier, val, NULL));
	if (ret) {
		atomic_set(&rothko_fastchg_mode, old);
		blocking_notifier_call_chain(&rothko_fastchg_notifier, old, NULL);
	}
	mutex_unlock(&info->charger_lock);
	if (ret)
		return ret;
	pr_info("rothko_fastchg_mode set to %d (%s)\n",
		val, val ? "fast" : "stock-1to1");
	_wake_up_charger(info);
	return count;
}

static const struct proc_ops rothko_fastchg_proc_ops = {
	.proc_open = rothko_fastchg_proc_open,
	.proc_read = seq_read,
	.proc_write = rothko_fastchg_proc_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void rothko_parse_stock_policy(struct mtk_charger *info, struct rothko_pd_cp *cp,
				      struct device_node *pdm_node)
{
	static const struct rothko_jeita_fcc default_jeita_fcc[ROTHKO_STOCK_JEITA_BANDS] = {
		{ -100,   0, 4150,   800,   500 },
		{    1,  50, 4150,  2700,  1600 },
		{   51, 100, 4150,  5100,  3480 },
		{  101, 150, 4150,  7900,  6180 },
		{  151, 470, 4150, 21800, 21800 },
		{  471, 600, 4100,  2500,  2500 },
	};
	static const struct rothko_jeita_fv default_jeita_fv[ROTHKO_STOCK_JEITA_BANDS] = {
		{ -100,   0, 4500 },
		{    1,  50, 4500 },
		{   51, 100, 4500 },
		{  101, 150, 4500 },
		{  151, 470, 4550 },
		{  471, 600, 4100 },
	};
	static const struct rothko_step_band default_step_1[ROTHKO_STOCK_STEP_BANDS] = {
		{ 3000, 4150, 21800 },
		{ 4150, 4250, 15700 },
		{ 4251, 4450, 13200 },
		{ 4451, 4550, 10500 },
	};
	static const struct rothko_step_band default_step_100[ROTHKO_STOCK_STEP_BANDS] = {
		{ 3000, 4120, 21800 },
		{ 4121, 4220, 15700 },
		{ 4221, 4430, 13200 },
		{ 4431, 4550, 10500 },
	};
	static const struct rothko_step_band default_step_800[ROTHKO_STOCK_STEP_BANDS] = {
		{ 3000, 4120, 17300 },
		{ 4121, 4220, 12500 },
		{ 4221, 4430, 10500 },
		{ 4431, 4550,  8340 },
	};
	static const u32 default_thermal_pd[ROTHKO_STOCK_THERMAL_LEVELS] = {
		21800, 16000, 12000, 9000, 8000, 7000, 6000, 5000,
		 4000,  3500,  3000, 2400, 2000, 1500, 1200, 1000,
	};
	struct device_node *chg_np = info->pdev->dev.of_node;
	u32 tmp30[30], tmp18[18], tmp12[12], val;
	int i;

	memcpy(cp->jeita_fcc, default_jeita_fcc, sizeof(default_jeita_fcc));
	memcpy(cp->jeita_fv, default_jeita_fv, sizeof(default_jeita_fv));
	memcpy(cp->step_1, default_step_1, sizeof(default_step_1));
	memcpy(cp->step_100, default_step_100, sizeof(default_step_100));
	memcpy(cp->step_800, default_step_800, sizeof(default_step_800));
	memcpy(cp->thermal_limit_pd, default_thermal_pd, sizeof(default_thermal_pd));
	cp->stock_max_fcc = 21700;
	cp->stock_max_ibus = 6000;
	cp->stock_fv_ffc = 4542;
	cp->stock_ffc_high_soc = 95;
	cp->stock_ffc_low_tbat = 151;
	cp->stock_ffc_high_tbat = 470;
	cp->step_fallback_hyst = 25;
	cp->step_forward_hyst = 5;

	if (pdm_node) {
		if (!of_property_read_u32(pdm_node, "max_fcc", &val) && val >= 2000 && val <= 25000)
			cp->stock_max_fcc = val;
		if (!of_property_read_u32(pdm_node, "max_ibus", &val) && val >= 1000 && val <= 7000)
			cp->stock_max_ibus = val;
		if (!of_property_read_u32(pdm_node, "fv_ffc", &val) && val >= 4200 && val <= 4560)
			cp->stock_fv_ffc = val;
		if (!of_property_read_u32(pdm_node, "high_soc", &val) && val >= 80 && val <= 100)
			cp->stock_ffc_high_soc = val;
	}

	if (!chg_np)
		return;

	if (!of_property_read_u32(chg_np, "ffc_high_soc", &val) && val >= 80 && val <= 100)
		cp->stock_ffc_high_soc = val;
	if (!of_property_read_u32(chg_np, "ffc_low_tbat", &val) && val <= 300)
		cp->stock_ffc_low_tbat = (s32)val + 1;
	if (!of_property_read_u32(chg_np, "step_fallback_hyst", &val) && val <= 200)
		cp->step_fallback_hyst = val;
	if (!of_property_read_u32(chg_np, "step_forward_hyst", &val) && val <= 200)
		cp->step_forward_hyst = val;

	if (!of_property_read_u32_array(chg_np, "thermal_limit_pd",
					cp->thermal_limit_pd, ROTHKO_STOCK_THERMAL_LEVELS))
		dev_info(&info->pdev->dev, "SC858x: loaded stock DT thermal_limit_pd[0]=%u [15]=%u\n",
			 cp->thermal_limit_pd[0], cp->thermal_limit_pd[ROTHKO_STOCK_THERMAL_LEVELS - 1]);

	if (!of_property_read_u32_array(chg_np, "jeita_fcc_cfg", tmp30, ARRAY_SIZE(tmp30))) {
		for (i = 0; i < ROTHKO_STOCK_JEITA_BANDS; i++) {
			cp->jeita_fcc[i].low_temp = (s32)tmp30[i * 5 + 0];
			cp->jeita_fcc[i].high_temp = (s32)tmp30[i * 5 + 1];
			cp->jeita_fcc[i].vbat_thr_mv = tmp30[i * 5 + 2];
			cp->jeita_fcc[i].fcc_low_ma = tmp30[i * 5 + 3];
			cp->jeita_fcc[i].fcc_high_ma = tmp30[i * 5 + 4];
		}
		cp->stock_ffc_high_tbat = cp->jeita_fcc[4].high_temp;
	}
	if (!of_property_read_u32_array(chg_np, "jeita_fv_cfg", tmp18, ARRAY_SIZE(tmp18))) {
		for (i = 0; i < ROTHKO_STOCK_JEITA_BANDS; i++) {
			cp->jeita_fv[i].low_temp = (s32)tmp18[i * 3 + 0];
			cp->jeita_fv[i].high_temp = (s32)tmp18[i * 3 + 1];
			cp->jeita_fv[i].fv_mv = tmp18[i * 3 + 2];
		}
	}
	if (!of_property_read_u32_array(chg_np, "step_chg_cfg_1_cycle", tmp12, ARRAY_SIZE(tmp12))) {
		for (i = 0; i < ROTHKO_STOCK_STEP_BANDS; i++) {
			cp->step_1[i].low_mv = tmp12[i * 3 + 0];
			cp->step_1[i].high_mv = tmp12[i * 3 + 1];
			cp->step_1[i].fcc_ma = tmp12[i * 3 + 2];
		}
	}
	if (!of_property_read_u32_array(chg_np, "step_chg_cfg_100_cycle", tmp12, ARRAY_SIZE(tmp12))) {
		for (i = 0; i < ROTHKO_STOCK_STEP_BANDS; i++) {
			cp->step_100[i].low_mv = tmp12[i * 3 + 0];
			cp->step_100[i].high_mv = tmp12[i * 3 + 1];
			cp->step_100[i].fcc_ma = tmp12[i * 3 + 2];
		}
	}
	if (!of_property_read_u32_array(chg_np, "step_chg_cfg_800_cycle", tmp12, ARRAY_SIZE(tmp12))) {
		for (i = 0; i < ROTHKO_STOCK_STEP_BANDS; i++) {
			cp->step_800[i].low_mv = tmp12[i * 3 + 0];
			cp->step_800[i].high_mv = tmp12[i * 3 + 1];
			cp->step_800[i].fcc_ma = tmp12[i * 3 + 2];
		}
	}
}

static void free_pd_cp_resources(void *data)
{
	struct rothko_pd_cp *cp = data;

	if (cp->proc_entry)
		proc_remove(cp->proc_entry);
	if (!IS_ERR_OR_NULL(cp->battery_cdev))
		thermal_cooling_device_unregister(cp->battery_cdev);
	g_rothko_chg_info = NULL;
	gpio_free(cp->gpio);
}

void rothko_pd_cp_init(struct mtk_charger *info)
{
	struct device *dev = &info->pdev->dev;
	struct rothko_pd_cp *cp;
	struct device_node *node;
	const char *product = product_name_get();
	int gpio, ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("Second: she treats me very well\n");
		pr_info("2026.9.19-????.??.??\n");
		}
	}
	if (!product || (strcmp(product, "rothko") && strcmp(product, "rothko_global")))
		return;

	node = of_find_compatible_node(NULL, NULL, "pd_cp_manager");
	if (!node)
		return;
	gpio = of_device_is_available(node) ?
	       of_get_named_gpio(node, "mt6375_control_gpio", 0) : -ENODEV;
	if (gpio < 0) {
		of_node_put(node);
		dev_warn(dev, "SC858x: cannot resolve PPS isolation GPIO: %d\n", gpio);
		return;
	}
	cp = devm_kzalloc(dev, sizeof(*cp), GFP_KERNEL);
	if (!cp) {
		of_node_put(node);
		return;
	}
	cp->gpio = gpio;
	cp->ratio = 4;
	cp->mode = SC858X_MODE_4_1;
	rothko_parse_stock_policy(info, cp, node);
	of_node_put(node);

	ret = gpio_request(gpio, "mt6375-pps-isolation");
	if (ret) {
		dev_warn(dev, "SC858x: cannot own PPS isolation GPIO: %d\n", ret);
		return;
	}
	ret = gpio_direction_output(gpio, 0);
	if (ret) {
		dev_warn(dev, "SC858x: cannot configure PPS isolation GPIO low: %d\n", ret);
		gpio_free(gpio);
		return;
	}
	g_rothko_chg_info = info;
	cp->battery_cdev = thermal_cooling_device_register("battery", info,
							   &rothko_battery_cdev_ops);
	if (IS_ERR(cp->battery_cdev)) {
		dev_warn(dev, "SC858x: battery cooling device register failed: %ld\n",
			 PTR_ERR(cp->battery_cdev));
		cp->battery_cdev = NULL;
	}
	cp->proc_entry = proc_create("rothko_fastchg_mode", 0644, NULL,
				     &rothko_fastchg_proc_ops);
	if (!cp->proc_entry)
		dev_warn(dev, "SC858x: failed to create /proc/rothko_fastchg_mode\n");

	if (devm_add_action_or_reset(dev, free_pd_cp_resources, cp))
		return;

	info->pd_cp = cp;
	dev_info(dev, "SC858x: initialized (/proc/rothko_fastchg_mode default=0 stock-1to1, max_fcc=%u fv_ffc=%u high_soc=%u)\n",
		 cp->stock_max_fcc, cp->stock_fv_ffc, cp->stock_ffc_high_soc);
}
