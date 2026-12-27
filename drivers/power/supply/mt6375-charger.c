// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 adaptation)
 * MT6375 buck charger driver adapted for rothko 6.18 by woaphone.
 * Personal note: woaphone only twice real heart; 2026.9.19-????.??.?? I just want 99.
 * buyaoqipianwowbanidanglezuihaodepengyouweiyidepengyou
 * suiranwozhidaowobushidiyiyebushiweiyi
 * danshiwozhendeshishikekedouzaixiangni
 * xiwangnibuyaoqipianwowoxiangxinnide
 */
/*
 * Copyright (c) 2021 MediaTek Inc.
 *
 * Author: ShuFan Lee <shufan_lee@richtek.com>
 */

#include <dt-bindings/power/mtk-charger.h>
#include <linux/completion.h>
#include <linux/iio/consumer.h>
#include <linux/i2c.h>
#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/math64.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/usb/role.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/workqueue.h>
#include <linux/power_supply.h>

#include "charger_class.h"
#include "sc858x_charger.h"
#include "rothko_pd_cp.h"
#include "adapter_class.h"
#include "mtk_charger.h"

#include "mtk_chg_type_det.h"
#include <tcpm.h>
#include <tcpci.h>


#include <linux/time.h>
#include <linux/jiffies.h>
#include <linux/sched/clock.h>
#ifdef OPLUS_FEATURE_CHG_BASIC
#include <mt-plat/mtk_boot_common.h>
#include <soc/oplus/system/oplus_project.h>
//#include "../../vendor/oplus/kernel/system/include/oplus_project.h"
#endif

/* oplus add for hvdcp charging */
#define OPLUS_HVDCP_DISABLE_INTERVAL round_jiffies_relative(msecs_to_jiffies(15000))
#define OPLUS_HVDCP_DETECT_TO_DETACH_TIME 90

#define HVDCP_EXIT_NORMAL	0
#define HVDCP_EXIT_ABNORMAL	1

#define POWER_SUPPLY_TYPE_USB_HVDCP 13
#define POWER_SUPPLY_TYPE_USB_HVDCP_3 14

#ifdef OPLUS_FEATURE_CHG_BASIC
static bool dbg_log_en = true;
#else
static bool dbg_log_en;
#endif
struct mt6375_chg_data *oplus_ddata;
bool is_mtksvooc_project = false;
#ifdef OPLUS_FEATURE_CHG_BASIC
bool g_support_icl_optimization = false;
#endif
module_param(dbg_log_en, bool, 0644);
#define mt_dbg(dev, fmt, ...) \
	do { \
		if (dbg_log_en) \
			dev_info(dev, "%s " fmt, __func__, ##__VA_ARGS__); \
	} while (0)
#define PHY_MODE_BC11_SET 1
#define PHY_MODE_BC11_CLR 2
#define M_TO_U(val)	((val) * 1000)
#define U_TO_M(val)	((val) / 1000)

#define MT6375_MANUFACTURER	"Mediatek"

#define MT6375_REG_CORE_CTRL2	0x106
#define MT6375_REG_TM_PAS_CODE1	0x107
#define MT6375_REG_CHG_BATPRO	0x117
#define MT6375_REG_CHG_TOP1	0x120
#define MT6375_REG_CHG_TOP2	0x121
#define MT6375_REG_CHG_AICR	0x122
#define MT6375_REG_CHG_MIVR	0x123
#define MT6375_REG_CHG_VCHG	0x125
#define MT6375_REG_CHG_ICHG	0x126
#define MT6375_REG_CHG_TMR	0x127
#define MT6375_REG_CHG_EOC	0x128
#define MT6375_REG_CHG_VSYS	0x129
#define MT6375_REG_CHG_WDT	0x12A
#define MT6375_REG_CHG_PUMPX	0x12B
#define MT6375_REG_CHG_AICC1	0x12C
#define MT6375_REG_CHG_AICC2	0x12D
#ifdef OPLUS_FEATURE_CHG_BASIC
#define MT6375_REG_THR_REGU1	0x12E
#endif
#define MT6375_REG_OTG_LBP	0x130
#define MT6375_REG_OTG_V	0x131
#define MT6375_REG_OTG_C	0x132
#define MT6375_REG_BAT_COMP	0x133
#define MT6375_REG_CHG_STAT	0x134
#define MT6375_REG_CHG_DUMY0	0x135
#define MT6375_REG_CHG_HD_TOP1	0x13B
#define MT6375_REG_CHG_HD_BUCK5	0x140
#define MT6375_REG_BC12_FUNC	0x150
#define MT6375_REG_BC12_STAT	0x151
#define MT6375_REG_DPDM_CTRL1	0x153
#define MT6375_REG_DPDM_CTRL2	0x154
#define MT6375_REG_DPDM_CTRL4	0x156
#define MT6375_REG_CHRD_CTRL2	0x161
#define MT6375_REG_USBID_CTRL1	0x15D
#define MT6375_REG_USBID_CTRL2	0x15E
#define MT6375_REG_VBAT_MON_RPT	0x19C
#define MT6375_REG_BATEND_CODE	0x19E
#define MT6375_REG_ADC_CONFG1	0x1A4
#define MT6375_REG_ADC_ZCV_RPT	0x1CA
#define MT6375_REG_CHG_STAT0	0x1E0
#define MT6375_REG_CHG_STAT1	0x1E1

#define FGADC_SYS_INFO_CON0     0x2F9

#define MT6375_REG_CHRDET_STAT	0x1E4

#define MT6375_HVDCP_TRIGGER 0x01E3
#define MT6375_HVDCP_SETTING_CTRL1	0x155
#define MT6375_HVDCP_SETTING_CTRL2	0x157

#define MT6375_MSK_BATFET_DIS	0x40
#define MT6375_MSK_BLEED_DIS_EN	BIT(7)
#define MT6375_MSK_OTG_EN	0x04
#define MT6375_MSK_OTG_CV	0x3F
#define MT6375_MSK_OTG_CC	0x07
#define MT6375_MSK_CLK_FREQ	0xC0
#define MT6375_MSK_COMP_CLAMP	0x03
#define MT6375_MSK_BUCK_RAMPOFT	0xC0
#define BOOT_TIMES_MASK         0xC0
#define BOOT_TIMES_SHIFT        6

#define ADC_CONV_TIME_US	2200
#define ADC_VBAT_SCALE		1250
#define ADC_TO_VBAT_RAW(vbat)	((vbat) * 1000 / ADC_VBAT_SCALE)
#define ADC_FROM_VBAT_RAW(raw)	((raw) * ADC_VBAT_SCALE / 1000)

#define NORMAL_CHARGING_CURR_UA	500000
#define FAST_CHARGING_CURR_UA	1500000
#define RECHG_THRESHOLD		100
#define DEFAULT_PMIC_UVLO_mV	2000
#define DPDM_OV_THRESHOLD_mV	3850

#ifdef OPLUS_FEATURE_CHG_BASIC
static int mt6375_set_ship_mode(struct charger_device *chgdev);
static int mt6375_set_pr_swap_state(struct charger_device *chgdev, bool state);
static int detach_count = 0;
#define DETACH_MAX 2
#define OPLUS_CHRD_UV_THD 2600
#define OPLUS_CHRD_OV_THD 14500
#endif

enum mt6375_chg_reg_field {
	/* MT6375_REG_CORE_CTRL2 */
	F_SHIP_RST_DIS, F_PD_MDEN,
	/* MT6375_REG_CHG_BATPRO */
	F_BATINT, F_BATPROTECT_EN,
#ifdef CONFIG_OPLUS_ENABLE_6375_RESET
	//#ifdef OPLUS_BUG_STABILITY
	F_CHG_EN, F_BUCK_EN, F_HZ, F_QON_RST_EN, F_BATFET_DISDLY, F_BATFET_DIS, F_PP_PG_FLAG,
	//#endif
#else
	/* MT6375_REG_CHG_TOP1 */
	F_CHG_EN, F_BUCK_EN, F_HZ, F_BATFET_DISDLY, F_BATFET_DIS, F_PP_PG_FLAG,
#endif
	/* MT6375_REG_CHG_TOP2 */
	F_VBUS_OV,
	/* MT6375_REG_CHG_AICR */
	F_ILIM_EN, F_IAICR,
	/* MT6375_REG_CHG_MIVR */
	F_VMIVR,
	/* MT6375_REG_CHG_VCHG */
	F_CV, F_VREC,
	/* MT6375_REG_CHG_ICHG */
	F_CC,
	/* MT6375_REG_CHG_TMR */
	F_CHG_TMR, F_CHG_TMR_EN,
	/* MT6375_REG_CHG_EOC */
	F_EOC_RST, F_TE, F_IEOC,
	/* MT6375_REG_CHG_VSYS */
	F_BLEED_DIS_EN,
	/* MT6375_REG_CHG_WDT */
	F_WDT, F_WDT_RST, F_WDT_EN,
	/* MT6375_REG_CHG_PUMPX */
	F_PE20_CODE, F_PE10_INC, F_PE_SEL, F_PE_EN,
	/* MT6375_REG_CHG_AICC1 */
	F_AICC_VTH, F_AICC_EN,
#ifdef OPLUS_FEATURE_CHG_BASIC
	/* MT6375_REG_THR_REGU1 */
	F_DIG_THREG_EN,
#endif
	/* MT6375_REG_CHG_AICC2 */
	F_AICC_RPT, F_AICC_ONESHOT,
	/* MT6375_REG_OTG_LBP */
	F_OTG_LBP,
	/* MT6375_REG_OTG_C */
	F_OTG_CC,
	/* MT6375_REG_BAT_COMP */
	F_IRCMP_V, F_IRCMP_R,
	/* MT6375_REG_CHG_STAT */
	F_IC_STAT,
	/* MT6375_REG_CHG_HD_TOP1 */
	F_FORCE_VBUS_SINK,
	/* MT6375_REG_BC12_FUNC */
	F_DCDT_SEL, F_SPEC_TA_EN, F_BC12_EN,
	/* MT6375_REG_BC12_STAT */
	F_PORT_STAT,
	/* MT6375_REG_DPDM_CTRL1 */
	F_DM_DET_EN, F_DP_DET_EN, F_DPDM_SW_VCP_EN, F_MANUAL_MODE,
	/* MT6375_REG_DPDM_CTRL2 */
	F_DP_LDO_VSEL, F_DP_LDO_EN,
	/* MT6375_REG_DPDM_CTRL4 */
	F_DP_PULL_RSEL, F_DP_PULL_REN,
	/* MT6375_REG_CHRD_CTRL2 */
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for uvlo */
	F_CHRD_UV_VREF, F_CHRD_OV_VREF,
#endif
	/* MT6375_REG_ADC_CONFG1 */
	F_VBAT_MON_EN,
	/* MT6375_REG_CHG_STAT0 */
	F_ST_PWR_RDY,
	/* MT6375_REG_CHG_STAT1 */
	F_ST_MIVR,
	/* MT6375_REG_CHRDET_STAT */
#ifdef OPLUS_FEATURE_CHG_BASIC
	F_CHRDET_EXT,
#endif
	/* MT6375_REG_USBID_CTRL1 */
	F_IS_TDET, F_ID_RUPSEL, F_USBID_EN,
	/* MT6375_REG_USBID_CTRL2 */
	F_USBID_FLOATING,
	/* MT6375_REG_OTG_V */
	F_OTG_CV,
	F_MAX,
};

enum {
	CHG_STAT_SLEEP,
	CHG_STAT_VBUS_RDY,
	CHG_STAT_TRICKLE,
	CHG_STAT_PRE,
	CHG_STAT_FAST,
	CHG_STAT_EOC,
	CHG_STAT_BKGND,
	CHG_STAT_DONE,
	CHG_STAT_FAULT,
	CHG_STAT_OTG = 15,
	CHG_STAT_MAX,
};

enum {
	PORT_STAT_NOINFO,
	PORT_STAT_APPLE_10W = 8,
	PORT_STAT_SAMSUNG,
	PORT_STAT_APPLE_5W,
	PORT_STAT_APPLE_12W,
	PORT_STAT_UNKNOWN_TA,
	PORT_STAT_SDP,
	PORT_STAT_CDP,
	PORT_STAT_DCP,
};

enum mt6375_adc_chan {
	ADC_CHAN_CHGVINDIV5,
	ADC_CHAN_VSYS,
	ADC_CHAN_VBAT,
	ADC_CHAN_IBUS,
	ADC_CHAN_IBAT,
	ADC_CHAN_TEMP_JC,
	ADC_CHAN_TS,
	ADC_CHAN_USBDP,
	ADC_CHAN_USBDM,
	ADC_CHAN_SBU2,
#ifdef OPLUS_FEATURE_CHG_BASIC
	ADC_CHAN_PDVBUS, //add PD_VBUS
#endif
	ADC_CHAN_MAX,
};

enum mt6375_attach_trigger {
	ATTACH_TRIG_IGNORE,
	ATTACH_TRIG_PWR_RDY,
	ATTACH_TRIG_TYPEC,
};

enum mt6375_usbsw {
	USBSW_CHG = 0,
	USBSW_USB,
};

enum mt6375_chg_dtprop_type {
	DTPROP_U32,
	DTPROP_BOOL,
};

struct mt6375_chg_data {
	struct device *dev;
	struct regmap *rmap;
	struct regmap_field *rmap_fields[F_MAX];
#ifdef CONFIG_ROTHKO_SC858X
	struct mutex pps_lock;
	bool pps_hold;
	int apdo_max;
	int fixed_watts;
	int quick_charge_type;
	bool pd_authentication;
	bool pd_verifying;
	bool pd_verify_done;
	int pd_type;
#endif
	struct power_supply *psy;
	struct power_supply *usb_psy;
	struct power_supply *ac_psy;
	struct power_supply_desc psy_desc;
	struct regulator_dev *rdev;
	struct regulator_desc rdesc;
	struct iio_channel *iio_adcs;
	struct mutex attach_lock;
	u32 attach_gen;
	bool stopping;
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	struct mutex detach_count_lock;
#endif
	struct mutex pe_lock;
	struct mutex cv_lock;
	struct mutex hm_lock;
	struct mutex pwr_rdy_dwork_lock;
	struct workqueue_struct *wq;
	struct work_struct bc12_work;
	struct delayed_work pwr_rdy_dwork;
	struct completion pe_done;
	struct completion aicc_done;
	struct charger_device *chgdev;

	int active_idx;
	enum power_supply_type *psy_type;
	enum power_supply_usb_type *psy_usb_type;
	atomic_t *attach;
	bool *bc12_dn;
	bool pwr_rdy;
	bool batprotect_en;
	u32 hm_use_cnt;
	u32 zcv;
	u32 cv;
	atomic_t eoc_cnt;
	atomic_t tchg;
	int vbat0_flag;

#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
/* oplus add for hvdcp */
	struct delayed_work hvdcp_work;
	struct delayed_work hvdcp_result_check_work;
	int hvdcp_type;
	unsigned long long hvdcp_detect_time;
	unsigned long long hvdcp_detach_time;
	bool hvdcp_cfg_9v_done;
	int hvdcp_exit_stat;
	bool oplus_hvdcp_detect;
	bool oplus_get_hvdcp_bc12_result;
#endif
	struct regulator *otg_regu;
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
	int bc12_retry;
#endif
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for charging icon disappears slowly */
	bool wd0_status;
/* oplus add for bc12 detecting after ovp on */
	bool pdvbus_ovp_status;
	bool pr_swap_state;
#endif
	unsigned int detach_irq;

	atomic_t no_6pin_used;
};

struct mt6375_chg_platform_data {
	u32 aicr;
	u32 mivr;
	u32 ichg;
	u32 ieoc;
	u32 cv;
	u32 wdt;
	u32 otg_lbp;
	u32 ircmp_v;
	u32 ircmp_r;
	u32 vbus_ov;
	u32 vrec;
	u32 chg_tmr;
	u32 dcdt_sel;
	u32 nr_port;
	u32 bc12_sel;
	u32 boot_mode;
	u32 boot_type;
	u32 pmic_uvlo;
	enum mt6375_attach_trigger attach_trig;
	const char *chg_name;
	bool chg_tmr_en;
	bool wdt_en;
	bool te_en;
	bool usb_killer_detect;
	bool spec_ta_en;
};

struct mt6375_chg_range {
	u32 min;
	u32 max;
	u16 step;
	u8 offset;
	const u32 *table;
	u16 num_table;
	bool round_up;
};

struct mt6375_chg_field {
	const char *name;
	const struct mt6375_chg_range *range;
	struct reg_field field;
};

static const char *const mt6375_port_stat_names[] = {
	[PORT_STAT_NOINFO] = "No Info",
	[PORT_STAT_APPLE_10W] = "Apple 10W",
	[PORT_STAT_SAMSUNG] = "Samsung",
	[PORT_STAT_APPLE_5W] = "Apple 5W",
	[PORT_STAT_APPLE_12W] = "Apple 12W",
	[PORT_STAT_UNKNOWN_TA] = "Unknown TA",
	[PORT_STAT_SDP] = "SDP",
	[PORT_STAT_CDP] = "CDP",
	[PORT_STAT_DCP] = "DCP",
};

static const char *const mt6375_attach_trig_names[] = {
	"ignore", "pwr_rdy", "typec",
};

static const u32 mt6375_chg_vbus_ov[] = {
	5800, 6500, 11000, 14500,
};

static const u32 mt6375_chg_wdt[] = {
	8000, 40000, 80000, 160000,
};

static const u32 mt6375_chg_otg_cc[] = {
	500, 700, 1100, 1300, 1800, 2100, 2400,
};

static const u32 mt6375_usbid_rup[] = {
	500000, 75000, 5000, 1000,
};

static const u32 mt6375_usbid_src_ton[] = {
	400, 1000, 4000, 10000, 40000, 100000, 400000,
};

/* for regulator usage */
static const u32 mt6375_chg_otg_cc_micro[] = {
	500000, 700000, 1100000, 1300000, 1800000, 2100000, 2400000,
};

static const u32 mt6375_chg_dpdm_ldo_vsel[] = {
	600, 650, 700, 750, 1800, 2800, 3300,
};

#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for uvlo */
static const u32 mt6375_chg_chrd_ov[] = {
        6000, 6500, 7000, 7500, 8500, 9500, 10500, 11500, 12500, 14500
};
#endif

#define MT6375_CHG_RANGE(_min, _max, _step, _offset, _ru) \
{ \
	.min = _min, \
	.max = _max, \
	.step = _step, \
	.offset = _offset, \
	.round_up = _ru, \
}

#define MT6375_CHG_RANGE_T(_table, _ru) \
	{ .table = _table, .num_table = ARRAY_SIZE(_table), .round_up = _ru, }

static const struct mt6375_chg_range mt6375_chg_ranges[F_MAX] = {
	[F_BATINT] = MT6375_CHG_RANGE(3900, 4710, 10, 0, false),
	[F_VBUS_OV] = MT6375_CHG_RANGE_T(mt6375_chg_vbus_ov, false),
	[F_IAICR] = MT6375_CHG_RANGE(100, 3225, 25, 2, false),
	[F_VMIVR] = MT6375_CHG_RANGE(3900, 13400, 100, 0, true),
	[F_CV] = MT6375_CHG_RANGE(3900, 4710, 10, 0, false),
	[F_VREC] = MT6375_CHG_RANGE(100, 200, 100, 0, false),
	[F_CC] = MT6375_CHG_RANGE(300, 3150, 50, 6, false),
	[F_CHG_TMR] = MT6375_CHG_RANGE(5, 20, 5, 0, false),
	[F_IEOC] = MT6375_CHG_RANGE(100, 800, 50, 1, false),
	[F_WDT] = MT6375_CHG_RANGE_T(mt6375_chg_wdt, false),
	[F_PE20_CODE] = MT6375_CHG_RANGE(5500, 20000, 500, 0, false),
	[F_AICC_VTH] = MT6375_CHG_RANGE(3900, 13400, 100, 0, true),
	[F_AICC_RPT] = MT6375_CHG_RANGE(100, 3225, 25, 2, false),
	[F_OTG_LBP] = MT6375_CHG_RANGE(2700, 3800, 100, 4, false),
	[F_OTG_CC] = MT6375_CHG_RANGE_T(mt6375_chg_otg_cc, true),
	[F_IRCMP_V] = MT6375_CHG_RANGE(0, 224, 32, 0, false),
	[F_IRCMP_R] = MT6375_CHG_RANGE(0, 116900, 16700, 0, false),
	[F_DCDT_SEL] = MT6375_CHG_RANGE(0, 600, 300, 0, false),
	[F_DP_LDO_VSEL] = MT6375_CHG_RANGE_T(mt6375_chg_dpdm_ldo_vsel, false),
	[F_OTG_CV] = MT6375_CHG_RANGE(4850, 5500, 25, 20, false),
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for uvlo */
	[F_CHRD_UV_VREF] = MT6375_CHG_RANGE(2600, 3700, 100, 0, false),
	[F_CHRD_OV_VREF] = MT6375_CHG_RANGE_T(mt6375_chg_chrd_ov, false),
#endif
};

#define MT6375_CHG_FIELD_RANGE(_fd, _reg, _lsb, _msb, _range) \
	[_fd] = { \
		.name = #_fd, \
		.range = _range ? &mt6375_chg_ranges[_fd] : NULL, \
		.field = REG_FIELD(_reg, _lsb, _msb) \
	}

#define MT6375_CHG_FIELD(_fd, _reg, _lsb, _msb) \
	MT6375_CHG_FIELD_RANGE(_fd, _reg, _lsb, _msb, (_msb > _lsb))

static const struct mt6375_chg_field mt6375_chg_fields[F_MAX] = {
	MT6375_CHG_FIELD(F_SHIP_RST_DIS, MT6375_REG_CORE_CTRL2, 0, 0),
	MT6375_CHG_FIELD(F_PD_MDEN, MT6375_REG_CORE_CTRL2, 1, 1),
	MT6375_CHG_FIELD(F_BATINT, MT6375_REG_CHG_BATPRO, 0, 6),
	MT6375_CHG_FIELD(F_BATPROTECT_EN, MT6375_REG_CHG_BATPRO, 7, 7),
	MT6375_CHG_FIELD(F_CHG_EN, MT6375_REG_CHG_TOP1, 0, 0),
	MT6375_CHG_FIELD(F_BUCK_EN, MT6375_REG_CHG_TOP1, 1, 1),
	MT6375_CHG_FIELD(F_HZ, MT6375_REG_CHG_TOP1, 3, 3),
#ifdef CONFIG_OPLUS_ENABLE_6375_RESET
	//#ifdef OPLUS_BUG_STABILITY
	MT6375_CHG_FIELD(F_QON_RST_EN, MT6375_REG_CHG_TOP1, 4, 4),
	//#endif
#endif
	MT6375_CHG_FIELD(F_BATFET_DISDLY, MT6375_REG_CHG_TOP1, 5, 5),
	MT6375_CHG_FIELD(F_BATFET_DIS, MT6375_REG_CHG_TOP1, 6, 6),
	MT6375_CHG_FIELD(F_PP_PG_FLAG, MT6375_REG_CHG_TOP1, 7, 7),
	MT6375_CHG_FIELD(F_VBUS_OV, MT6375_REG_CHG_TOP2, 0, 1),
	MT6375_CHG_FIELD(F_IAICR, MT6375_REG_CHG_AICR, 0, 6),
	MT6375_CHG_FIELD(F_ILIM_EN, MT6375_REG_CHG_AICR, 7, 7),
	MT6375_CHG_FIELD(F_VMIVR, MT6375_REG_CHG_MIVR, 0, 6),
	MT6375_CHG_FIELD(F_CV, MT6375_REG_CHG_VCHG, 0, 6),
	MT6375_CHG_FIELD_RANGE(F_VREC, MT6375_REG_CHG_VCHG, 7, 7, true),
	MT6375_CHG_FIELD(F_CC, MT6375_REG_CHG_ICHG, 0, 5),
	MT6375_CHG_FIELD(F_CHG_TMR, MT6375_REG_CHG_TMR, 4, 5),
	MT6375_CHG_FIELD(F_CHG_TMR_EN, MT6375_REG_CHG_TMR, 7, 7),
	MT6375_CHG_FIELD(F_EOC_RST, MT6375_REG_CHG_EOC, 0, 0),
	MT6375_CHG_FIELD(F_TE, MT6375_REG_CHG_EOC, 1, 1),
	MT6375_CHG_FIELD(F_IEOC, MT6375_REG_CHG_EOC, 4, 7),
	MT6375_CHG_FIELD(F_BLEED_DIS_EN, MT6375_REG_CHG_VSYS, 7, 7),
	MT6375_CHG_FIELD(F_WDT, MT6375_REG_CHG_WDT, 0, 1),
	MT6375_CHG_FIELD(F_WDT_RST, MT6375_REG_CHG_WDT, 2, 2),
	MT6375_CHG_FIELD(F_WDT_EN, MT6375_REG_CHG_WDT, 3, 3),
	MT6375_CHG_FIELD(F_PE20_CODE, MT6375_REG_CHG_PUMPX, 0, 4),
	MT6375_CHG_FIELD(F_PE10_INC, MT6375_REG_CHG_PUMPX, 5, 5),
	MT6375_CHG_FIELD(F_PE_SEL, MT6375_REG_CHG_PUMPX, 6, 6),
	MT6375_CHG_FIELD(F_PE_EN, MT6375_REG_CHG_PUMPX, 7, 7),
	MT6375_CHG_FIELD(F_AICC_VTH, MT6375_REG_CHG_AICC1, 0, 6),
	MT6375_CHG_FIELD(F_AICC_EN, MT6375_REG_CHG_AICC1, 7, 7),
#ifdef OPLUS_FEATURE_CHG_BASIC
	MT6375_CHG_FIELD(F_DIG_THREG_EN, MT6375_REG_THR_REGU1, 6, 6),
#endif
	MT6375_CHG_FIELD(F_AICC_RPT, MT6375_REG_CHG_AICC2, 0, 6),
	MT6375_CHG_FIELD(F_AICC_ONESHOT, MT6375_REG_CHG_AICC2, 7, 7),
	MT6375_CHG_FIELD(F_OTG_CC, MT6375_REG_OTG_C, 0, 2),
	MT6375_CHG_FIELD(F_OTG_LBP, MT6375_REG_OTG_LBP, 0, 3),
	MT6375_CHG_FIELD(F_IRCMP_V, MT6375_REG_BAT_COMP, 0, 2),
	MT6375_CHG_FIELD(F_IRCMP_R, MT6375_REG_BAT_COMP, 4, 6),
	MT6375_CHG_FIELD_RANGE(F_IC_STAT, MT6375_REG_CHG_STAT, 0, 3, false),
	MT6375_CHG_FIELD(F_FORCE_VBUS_SINK, MT6375_REG_CHG_HD_TOP1, 6, 6),
	MT6375_CHG_FIELD(F_DCDT_SEL, MT6375_REG_BC12_FUNC, 4, 5),
	MT6375_CHG_FIELD(F_SPEC_TA_EN, MT6375_REG_BC12_FUNC, 6, 6),
	MT6375_CHG_FIELD(F_BC12_EN, MT6375_REG_BC12_FUNC, 7, 7),
	MT6375_CHG_FIELD_RANGE(F_PORT_STAT, MT6375_REG_BC12_STAT, 0, 3, false),
	MT6375_CHG_FIELD(F_DM_DET_EN, MT6375_REG_DPDM_CTRL1, 0, 0),
	MT6375_CHG_FIELD(F_DP_DET_EN, MT6375_REG_DPDM_CTRL1, 1, 1),
	MT6375_CHG_FIELD(F_DPDM_SW_VCP_EN, MT6375_REG_DPDM_CTRL1, 5, 5),
	MT6375_CHG_FIELD(F_MANUAL_MODE, MT6375_REG_DPDM_CTRL1, 7, 7),
	MT6375_CHG_FIELD(F_DP_LDO_VSEL, MT6375_REG_DPDM_CTRL2, 4, 6),
	MT6375_CHG_FIELD(F_DP_LDO_EN, MT6375_REG_DPDM_CTRL2, 7, 7),
	MT6375_CHG_FIELD(F_DP_PULL_RSEL, MT6375_REG_DPDM_CTRL4, 6, 6),
	MT6375_CHG_FIELD(F_DP_PULL_REN, MT6375_REG_DPDM_CTRL4, 7, 7),
#ifdef OPLUS_FEATURE_CHG_BASIC
	MT6375_CHG_FIELD(F_CHRD_UV_VREF, MT6375_REG_CHRD_CTRL2, 4, 7),
/* oplus add for ov */
	MT6375_CHG_FIELD(F_CHRD_OV_VREF, MT6375_REG_CHRD_CTRL2, 0, 3),
#endif
	MT6375_CHG_FIELD(F_VBAT_MON_EN, MT6375_REG_ADC_CONFG1, 5, 5),
	MT6375_CHG_FIELD(F_ST_PWR_RDY, MT6375_REG_CHG_STAT0, 0, 0),
	MT6375_CHG_FIELD(F_ST_MIVR, MT6375_REG_CHG_STAT1, 7, 7),
	MT6375_CHG_FIELD_RANGE(F_IS_TDET, MT6375_REG_USBID_CTRL1, 2, 4, false),
	MT6375_CHG_FIELD_RANGE(F_ID_RUPSEL, MT6375_REG_USBID_CTRL1,
			       5, 6, false),
	MT6375_CHG_FIELD(F_USBID_EN, MT6375_REG_USBID_CTRL1, 7, 7),
	MT6375_CHG_FIELD(F_USBID_FLOATING, MT6375_REG_USBID_CTRL2, 1, 1),
	MT6375_CHG_FIELD(F_OTG_CV, MT6375_REG_OTG_V, 0, 5),
#ifdef OPLUS_FEATURE_CHG_BASIC
	MT6375_CHG_FIELD(F_CHRDET_EXT, MT6375_REG_CHRDET_STAT, 2, 2),
#endif
};

#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
int mt6375_get_hvdcp_status(struct mt6375_chg_data *ddata, int val);
int mt6375_set_hvdcp_detect_enable(struct mt6375_chg_data *ddata);
int mt6375_set_hvdcp_detect_disable(struct mt6375_chg_data *ddata);
int mt6375_set_hvdcp_to_5v(void);
int mt6375_set_hvdcp_to_9v(void);
int mt6375_reset_hvdcp_reg(struct mt6375_chg_data *ddata, bool en);
void oplus_set_hvdcp_flag_clear(void);
#endif
#if defined(OPLUS_FEATURE_CHG_BASIC) || defined(CONFIG_OPLUS_HVDCP_SUPPORT)
static int mt6375_chg_enable_bc12(struct mt6375_chg_data *ddata, bool en);
#endif

static inline int mt6375_chg_field_set(struct mt6375_chg_data *ddata,
				       enum mt6375_chg_reg_field fd, u32 val);
static int mt6375_enable_hm(struct mt6375_chg_data *ddata, bool en)
{
	int ret = 0;

	mutex_lock(&ddata->hm_lock);
	if (en) {
		if (ddata->hm_use_cnt == 0) {
			ret = regmap_write(ddata->rmap, MT6375_REG_TM_PAS_CODE1,
					   0x69);
			if (ret < 0)
				goto out;
		}
		ddata->hm_use_cnt++;
	} else {
		if (ddata->hm_use_cnt == 1) {
			ret = regmap_write(ddata->rmap, MT6375_REG_TM_PAS_CODE1,
					   0x00);
			if (ret < 0)
				goto out;
		}
		if (ddata->hm_use_cnt > 0)
			ddata->hm_use_cnt--;
	}
out:
	mutex_unlock(&ddata->hm_lock);
	return ret;
}

static int mt6375_set_boost_param(struct mt6375_chg_data *ddata, bool bst)
{
	int i, ret;
	u8 val;

	static const u16 regs[] = {
		MT6375_REG_CHG_TOP2,
		MT6375_REG_CHG_DUMY0,
		MT6375_REG_CHG_HD_BUCK5,
		MT6375_REG_CHG_VSYS,
	};
	static const u8 msks[] = {
		MT6375_MSK_CLK_FREQ,
		MT6375_MSK_COMP_CLAMP,
		MT6375_MSK_BUCK_RAMPOFT,
		MT6375_MSK_BLEED_DIS_EN,
	};
	static const u8 buck[] = {
		0x01, 0x00, 0x01, 0x01,
	};
	static const u8 boost[] = {
		0x00, 0x03, 0x03, 0x00,
	};

	ret = mt6375_enable_hm(ddata, true);
	if (ret < 0)
		return ret;
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		val = bst ? boost[i] : buck[i];
		val <<= ffs(msks[i]) - 1;
		ret = regmap_update_bits(ddata->rmap, regs[i], msks[i], val);
		if (ret < 0) {
			dev_err(ddata->dev,
				"failed to set reg0x%02X=0x%02X, msk0x%02X\n",
				regs[i], val, msks[i]);
			goto recover;
		}
	}
	goto out;
recover:
	/*
	 * we do not guarantee the recovery is OK
	 * keep the error code from above
	 */
	for (; i >= 0; i--) {
		val = bst ? buck[i] : boost[i];
		val <<= ffs(msks[i]) - 1;
		if (regmap_update_bits(ddata->rmap, regs[i], msks[i],
				       val) < 0) {
			dev_err(ddata->dev,
				"failed to set reg0x%02X=0x%02X, msk0x%02X\n",
				regs[i], val, msks[i]);
		}
	}
out:
	mt6375_enable_hm(ddata, false);
	return ret;
}

static bool mt6375_chg_is_usb_killer(struct mt6375_chg_data *ddata)
{
	int i, ret, vdp, vdm;
	bool killer = false;
	static const u32 vdiff = 200;
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);
	static const struct {
		enum mt6375_chg_reg_field fd;
		u32 val;
	} settings[] = {
		{ F_MANUAL_MODE, 1 },
		{ F_DPDM_SW_VCP_EN, 1 },
		{ F_DP_DET_EN, 1 },
		{ F_DM_DET_EN, 1 },
		{ F_DP_LDO_VSEL, 1800 },
		{ F_DP_LDO_EN, 1 },
		{ F_DP_PULL_RSEL, 0 },
		{ F_DP_PULL_REN, 1 },
	};

	if (!pdata->usb_killer_detect) {
		mt_dbg(ddata->dev, "disabled\n");
		return false;
	}

	/* turn on usb dp 1.8V */
	for (i = 0; i < ARRAY_SIZE(settings); i++) {
		ret = mt6375_chg_field_set(ddata, settings[i].fd,
					   settings[i].val);
		if (ret < 0)
			goto recover;
	}
	--i;

	/* check usb dpdm */
	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_USBDP],
					 &vdp);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to read usbdp voltage\n");
		goto recover;
	}
	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_USBDM],
					 &vdm);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to read usbdm voltage\n");
		goto recover;
	}
	vdp = U_TO_M(vdp);
	vdm = U_TO_M(vdm);
	mt_dbg(ddata->dev, "dp=%dmV, dm=%dmV, vdiff=%dmV\n", vdp, vdm,
	       abs(vdp - vdm));
	if (abs(vdp - vdm) < vdiff) {
		mt_dbg(ddata->dev, "suspect usb killer\n");
		killer = true;
	}
recover:
	/* we do not guarantee the recovery is OK */
	for (; i >= 0; i--)
		mt6375_chg_field_set(ddata, settings[i].fd, 0);
	return killer;
}

static int mt6375_chg_set_usbsw(struct mt6375_chg_data *ddata,
				enum mt6375_usbsw usbsw);

static int mt6375_chg_regulator_enable(struct regulator_dev *rdev)
{
	int ret;
	struct mt6375_chg_data *ddata = rdev->reg_data;

	if (mt6375_chg_is_usb_killer(ddata))
		return -EIO;
	/* Ensure BC1.2 is off and DP/DM is routed to USB MAC for OTG host */
	mt6375_chg_field_set(ddata, F_BC12_EN, 0);
	mt6375_chg_set_usbsw(ddata, USBSW_USB);
	ret = mt6375_set_boost_param(ddata, true);
	if (ret < 0)
		return ret;
	ret = regulator_enable_regmap(rdev);
	if (ret < 0) {
		mt6375_set_boost_param(ddata, false);
		return ret;
	}
	return 0;
}

static int mt6375_chg_regulator_disable(struct regulator_dev *rdev)
{
	int ret;
	struct mt6375_chg_data *ddata = rdev->reg_data;

	ret = mt6375_set_boost_param(ddata, false);
	if (ret < 0)
		return ret;
	ret = regulator_disable_regmap(rdev);
	if (ret < 0) {
		mt6375_set_boost_param(ddata, true);
		return ret;
	}
	return 0;
}

static const struct regulator_ops mt6375_chg_otg_rops = {
	.enable = mt6375_chg_regulator_enable,
	.disable = mt6375_chg_regulator_disable,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_linear,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_current_limit = regulator_set_current_limit_regmap,
	.get_current_limit = regulator_get_current_limit_regmap,
};

static const struct regulator_desc mt6375_chg_otg_rdesc = {
	.of_match = "mt6375,otg-vbus",
	.ops = &mt6375_chg_otg_rops,
	.owner = THIS_MODULE,
	.type = REGULATOR_VOLTAGE,
	.min_uV = 4850000,
	.uV_step = 25000,
	.n_voltages = 47,
	.linear_min_sel = 20,
	.curr_table = mt6375_chg_otg_cc_micro,
	.n_current_limits = ARRAY_SIZE(mt6375_chg_otg_cc_micro),
	.csel_reg = MT6375_REG_OTG_C,
	.csel_mask = MT6375_MSK_OTG_CC,
	.vsel_reg = MT6375_REG_OTG_V,
	.vsel_mask = MT6375_MSK_OTG_CV,
	.enable_reg = MT6375_REG_CHG_TOP1,
	.enable_mask = MT6375_MSK_OTG_EN,
};

static const struct mt6375_chg_platform_data mt6375_chg_pdata_def = {
	.aicr = 3225,
	.mivr = 4400,
	.ichg = 2000,
	.ieoc = 150,
	.cv = 4200,
	.wdt = 40000,
	.vbus_ov = 14500,
	.vrec = 100,
	.ircmp_v = 0,
	.ircmp_r = 0,	/* uOhm */
	.chg_tmr = 10,	/* hr */
	.dcdt_sel = 600,
	.nr_port = 1,
	.wdt_en = false,
	.te_en = true,
	.chg_tmr_en = true,
	.chg_name = "primary_chg",
	.usb_killer_detect = false,
	.spec_ta_en = true,
};

static inline u8 mt6375_chg_val_toreg(const struct mt6375_chg_range *range,
				      u32 val)
{
	int i;
	u8 reg;

	if (!range)
		return val;

	if (range->table) {
		if (val <= range->table[0])
			return 0;
		for (i = 1; i < range->num_table - 1; i++) {
			if (val == range->table[i])
				return i;
			if (val > range->table[i] &&
			     val < range->table[i + 1])
				return range->round_up ? i + 1 : i;
		}
		return range->num_table - 1;
	}
	if (val <= range->min)
		reg = 0;
	else if (val >= range->max)
		reg = (range->max - range->min) / range->step;
	else if (range->round_up)
		reg = DIV_ROUND_UP(val - range->min, range->step);
	else
		reg = (val - range->min) / range->step;
	return reg + range->offset;
}

static inline u32 mt6375_chg_reg_toval(const struct mt6375_chg_range *range,
				       u8 reg)
{
	if (!range)
		return reg;
	return range->table ? range->table[reg] :
			      range->min + range->step * (reg - range->offset);
}

static inline int mt6375_chg_field_get(struct mt6375_chg_data *ddata,
				       enum mt6375_chg_reg_field fd, u32 *val)
{
	int ret;
	u32 regval = 0;

	ret = regmap_field_read(ddata->rmap_fields[fd], &regval);
	if (ret < 0)
		return ret;
	*val = mt6375_chg_reg_toval(mt6375_chg_fields[fd].range, regval);
	mt_dbg(ddata->dev, "%s, reg=0x%02X, val=%d\n",
	       mt6375_chg_fields[fd].name, regval, *val);
	return 0;
}

static inline int mt6375_chg_field_set(struct mt6375_chg_data *ddata,
				       enum mt6375_chg_reg_field fd, u32 val)
{
	mt_dbg(ddata->dev, "%s, val=%d\n", mt6375_chg_fields[fd].name,
	       val);
	val = mt6375_chg_val_toreg(mt6375_chg_fields[fd].range, val);
#ifdef CONFIG_ROTHKO_SC858X
	if (fd == F_CHG_EN || fd == F_BUCK_EN) {
		int ret;

		mutex_lock(&ddata->pps_lock);
		if (val && ddata->pps_hold)
			ret = -EBUSY;
		else
			ret = regmap_field_write(ddata->rmap_fields[fd], val);
		mutex_unlock(&ddata->pps_lock);
		return ret;
	}
#endif
	return regmap_field_write(ddata->rmap_fields[fd], val);
}

static int mt6375_chg_enable_charging(struct mt6375_chg_data *ddata, bool en)
{
	int ret;

	mutex_lock(&ddata->cv_lock);
	ret = mt6375_chg_field_set(ddata, F_CHG_EN, en);
	mutex_unlock(&ddata->cv_lock);
	return ret;
}

static int mt6375_chg_is_enabled(struct mt6375_chg_data *ddata, bool *en)
{
	int ret = 0;
	u32 val = 0;

	ret = mt6375_chg_field_get(ddata, F_CHG_EN, &val);
	if (ret < 0)
		return ret;
	*en = val;
	return 0;
}

static int mt6375_chg_is_charge_done(struct mt6375_chg_data *ddata, bool *done)
{
	int ret;
	union power_supply_propval val;

	ret = power_supply_get_property(ddata->psy, POWER_SUPPLY_PROP_STATUS,
					&val);
	if (ret < 0)
		return ret;
	*done = (val.intval == POWER_SUPPLY_STATUS_FULL);
	return 0;
}

static int mt6375_chg_set_cv(struct mt6375_chg_data *ddata, u32 mV)
{
	int ret = 0;
	bool done = false, enabled = false;

	mutex_lock(&ddata->cv_lock);
	if (ddata->batprotect_en) {
		dev_notice(ddata->dev,
			   "batprotect enabled, should not set cv\n");
		goto out;
	}
	if (mV <= ddata->cv || mV >= ddata->cv + RECHG_THRESHOLD)
		goto out_cv;
	ret = mt6375_chg_is_charge_done(ddata, &done);
	if (ret < 0 || !done)
		goto out_cv;
	ret = mt6375_chg_is_enabled(ddata, &enabled);
	if (ret < 0 || !enabled)
		goto out_cv;
	if (mt6375_chg_field_set(ddata, F_CHG_EN, false) < 0)
		dev_notice(ddata->dev, "failed to disable charging\n");
out_cv:
	ret = mt6375_chg_field_set(ddata, F_CV, mV);
	if (!ret)
		ddata->cv = mV;
	if (done && enabled)
		mt6375_chg_field_set(ddata, F_CHG_EN, true);
out:
	mutex_unlock(&ddata->cv_lock);
	return ret;
}

#ifdef OPLUS_FEATURE_CHG_BASIC
static int mt6375_charger_get_online(struct mt6375_chg_data *ddata, int *online_status)
{
	int ret;
	int val;
	int attach;

	ret = mt6375_chg_field_get(ddata, F_CHRDET_EXT, &val);
	attach = atomic_read(&ddata->attach[ddata->active_idx]);
	if (!ret && !val && attach) {
		*online_status = val;
		dev_info(ddata->dev,"%s, chrdet:%d attach:%d. \n", __func__, val, attach);
	} else {
		*online_status = attach;
	}

	return 0;
}
#endif

static int mt6375_get_chg_status(struct mt6375_chg_data *ddata)
{
	int ret = 0, attach;
	u32 stat;
	bool chg_en = false;

	mutex_lock(&ddata->attach_lock);
#ifdef OPLUS_FEATURE_CHG_BASIC
	mt6375_charger_get_online(ddata, &attach);
#else
	attach = atomic_read(&ddata->attach[ddata->active_idx]);
#endif
	mutex_unlock(&ddata->attach_lock);
	if (!attach)
		return POWER_SUPPLY_STATUS_NOT_CHARGING;

	ret = mt6375_chg_is_enabled(ddata, &chg_en);
	if (ret < 0)
		return ret;
	ret = mt6375_chg_field_get(ddata, F_IC_STAT, &stat);
	if (ret < 0)
		return ret;
	switch (stat) {
	case CHG_STAT_OTG:
		return POWER_SUPPLY_STATUS_DISCHARGING;
	case CHG_STAT_VBUS_RDY:
	case CHG_STAT_TRICKLE:
	case CHG_STAT_PRE:
	case CHG_STAT_FAST:
	case CHG_STAT_EOC:
	case CHG_STAT_BKGND:
		if (chg_en)
			return POWER_SUPPLY_STATUS_CHARGING;
		else
			return POWER_SUPPLY_STATUS_NOT_CHARGING;
	case CHG_STAT_DONE:
		return POWER_SUPPLY_STATUS_FULL;
	case CHG_STAT_SLEEP:
	case CHG_STAT_FAULT:
		return POWER_SUPPLY_STATUS_NOT_CHARGING;
	default:
		return POWER_SUPPLY_STATUS_UNKNOWN;
	}
}

static int mt6375_chg_check_dpdm_ov(struct mt6375_chg_data *ddata, int attach)
{
	struct chgdev_notify *mtk_chg_noti = &(ddata->chgdev->noti);
	int ret, vdp, vdm;

	if (attach == ATTACH_TYPE_NONE)
		return 0;

	/* Check if USB DPDM is Over Voltage */
	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_USBDP], &vdp);
	if (ret < 0) {
		dev_notice(ddata->dev, "%s: Failed to read USB DP voltage\n", __func__);
		return ret;
	}

	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_USBDM], &vdm);
	if (ret < 0) {
		dev_notice(ddata->dev, "%s: Failed to read USB DM voltage\n", __func__);
		return ret;
	}

	vdp = U_TO_M(vdp);
	vdm = U_TO_M(vdm);
	if (vdp >= DPDM_OV_THRESHOLD_mV || vdm >= DPDM_OV_THRESHOLD_mV) {
		dev_notice(ddata->dev, "%s: USB DPDM OV! valid: %dmV vdp: %dmV,vdm: %dmV\n",
			   __func__, DPDM_OV_THRESHOLD_mV, vdp, vdm);
		mtk_chg_noti->dpdmov_stat = true;
		charger_dev_notify(ddata->chgdev, CHARGER_DEV_NOTIFY_DPDM_OVP);
		return -EOVERFLOW;
	}
	return 0;
}

static enum power_supply_type mt6375_chg_get_psy_type(
		struct mt6375_chg_data *ddata, int idx)
{
	return POWER_SUPPLY_TYPE_USB;
}

static int mt6375_chg_attach_pre_process(struct mt6375_chg_data *ddata,
					  enum mt6375_attach_trigger trig,
					  int attach)
{
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	int ret;
#endif
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);
	int i = 0, idx = ONLINE_GET_IDX(attach);
	int active_idx = 0, pre_active_idx = 0;
	bool was_online, online, pd_attach_changed;

	if (trig < ATTACH_TRIG_IGNORE || trig > ATTACH_TRIG_TYPEC ||
	    attach < 0 || attach > 0xff || idx >= pdata->nr_port ||
	    ONLINE_GET_ATTACH(attach) >= ATTACH_TYPE_MAX)
		return -EINVAL;

	mt_dbg(ddata->dev, "trig=%s,attach=0x%x\n",
	       mt6375_attach_trig_names[trig], attach);
	/* if attach trigger is not match, ignore it */
	if (pdata->attach_trig != trig) {
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
		/*
		 * For unstable adapters, allow one lightweight pre-reset on
		 * pwr_rdy attach before any Type-C/PD attach is established.
		 * Avoid toggling DPDM once we already have an active attach.
		 */
		if (trig == ATTACH_TRIG_PWR_RDY && ONLINE_GET_ATTACH(attach)) {
			ret = mt6375_reset_hvdcp_reg(ddata, true);
			if (ret < 0)
				mt_dbg(ddata->dev, "%s: ignored-trig pre-reset failed\n",
				       __func__);
		}
#endif
		mt_dbg(ddata->dev, "trig=%s ignored\n",
		       mt6375_attach_trig_names[trig]);
		return 0;
	}
	attach = ONLINE_GET_ATTACH(attach);
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	mutex_lock(&ddata->detach_count_lock);
	if (attach == 0)
		detach_count++;

	if (attach == 0)
		ret = mt6375_reset_hvdcp_reg(ddata, false);
	else
		ret = mt6375_reset_hvdcp_reg(ddata, true);
	if (ret < 0)
		mt_dbg(ddata->dev, "%s: fail to write hvdcp_device_type\n", __func__);

	if (!attach && (detach_count < DETACH_MAX)) {
		cancel_delayed_work_sync(&ddata->hvdcp_work);
		cancel_delayed_work_sync(&ddata->hvdcp_result_check_work);
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_UNKNOWN;
		if (true == is_mtksvooc_project) {
			printk(KERN_ERR "!!! %s: the hvdcp_detach_time:%llu %llu %d %d\n",
				__func__, ddata->hvdcp_detach_time, ddata->hvdcp_detect_time,
				OPLUS_HVDCP_DETECT_TO_DETACH_TIME, ddata->hvdcp_cfg_9v_done);
			if (ddata->hvdcp_cfg_9v_done &&
					(ddata->hvdcp_detach_time - ddata->hvdcp_detect_time
					<= OPLUS_HVDCP_DETECT_TO_DETACH_TIME)) {
				ddata->hvdcp_exit_stat = HVDCP_EXIT_ABNORMAL;

			} else {
				ddata->hvdcp_exit_stat = HVDCP_EXIT_NORMAL;
			}
			ddata->hvdcp_detect_time = 0;
			ddata->hvdcp_detach_time = 0;
			ddata->hvdcp_cfg_9v_done = false;
		}
	}

	if (attach != 0)
		detach_count = 0;
	mutex_unlock(&ddata->detach_count_lock);
#endif

	mutex_lock(&ddata->attach_lock);
	if (ddata->stopping) {
		mutex_unlock(&ddata->attach_lock);
		return -ESHUTDOWN;
	}

	was_online = atomic_read(&ddata->attach[ddata->active_idx]) != ATTACH_TYPE_NONE;
	if (attach == ATTACH_TYPE_NONE) {
#ifdef CONFIG_ROTHKO_SC858X
		if (idx == ddata->active_idx) {
			ddata->apdo_max = 0;
			ddata->fixed_watts = 0;
			ddata->quick_charge_type = 0;
		}
#endif
		ddata->bc12_dn[idx] = false;
		if (ddata->usb_psy)
			ddata->psy_usb_type[idx] = POWER_SUPPLY_USB_TYPE_UNKNOWN;
	}
	/* A negotiated PD attachment supersedes a completed BC1.2 result. */
	pd_attach_changed = attach > ATTACH_TYPE_PD && attach < ATTACH_TYPE_MAX &&
			    attach != atomic_read(&ddata->attach[idx]);
	if (!ddata->bc12_dn[idx] || pd_attach_changed) {
		if (attach != atomic_read(&ddata->attach[idx]))
			ddata->attach_gen++;
		atomic_set(&ddata->attach[idx], attach);
	}

	active_idx = ddata->active_idx;
	pre_active_idx = active_idx;
	for (i = 0; i < pdata->nr_port; i++) {
		if (atomic_read(&ddata->attach[i]) > ATTACH_TYPE_NONE) {
			active_idx = i;
			break;
		}
	}

	if (pdata->nr_port > 1 && attach == ATTACH_TYPE_TYPEC &&
	    !ddata->bc12_dn[idx]) {
		ddata->psy_type[idx] = mt6375_chg_get_psy_type(ddata, idx);
		ddata->bc12_dn[idx] = true;
		switch (ddata->psy_type[idx]) {
		case POWER_SUPPLY_TYPE_USB:
			ddata->psy_usb_type[idx] = POWER_SUPPLY_USB_TYPE_SDP;
			break;
		case POWER_SUPPLY_TYPE_USB_DCP:
		case POWER_SUPPLY_TYPE_APPLE_BRICK_ID:
			ddata->psy_type[idx] = POWER_SUPPLY_TYPE_USB_DCP;
			ddata->psy_usb_type[idx] = POWER_SUPPLY_USB_TYPE_DCP;
			break;
		case POWER_SUPPLY_TYPE_USB_CDP:
			ddata->psy_usb_type[idx] = POWER_SUPPLY_USB_TYPE_CDP;
			break;
		default:
			ddata->psy_type[idx] = POWER_SUPPLY_TYPE_USB;
			ddata->psy_usb_type[idx] = POWER_SUPPLY_USB_TYPE_DCP;
			break;
		}
	}
	ddata->psy_desc.type = ddata->psy_type[active_idx];

	ddata->active_idx = active_idx;

	/* Report the physical connection before the BC1.2/CDP wait. */
	online = atomic_read(&ddata->attach[active_idx]) != ATTACH_TYPE_NONE;
	if (ddata->usb_psy && (was_online != online ||
			      (pd_attach_changed && idx == active_idx))) {
		power_supply_changed(ddata->usb_psy);
		if (ddata->ac_psy)
			power_supply_changed(ddata->ac_psy);
	}

	if ((attach > ATTACH_TYPE_PD && ddata->bc12_dn[idx] && !pd_attach_changed) ||
	    (active_idx == pre_active_idx && idx != active_idx))
		goto unlock;

	if (!queue_work(ddata->wq, &ddata->bc12_work))
		dev_notice(ddata->dev, "%s bc12 work already queued\n", __func__);
unlock:
	mutex_unlock(&ddata->attach_lock);
	return 0;
}

static void mt6375_chg_pwr_rdy_process(struct mt6375_chg_data *ddata)
{
	int ret;
	u32 val;

	ret = mt6375_chg_field_get(ddata, F_ST_PWR_RDY, &val);
	if (ret < 0 || ddata->pwr_rdy == val)
		return;
	ddata->pwr_rdy = val;
	mt_dbg(ddata->dev, "pwr_rdy=%d\n", val);
	ret = mt6375_chg_field_set(ddata, F_BLEED_DIS_EN, !ddata->pwr_rdy);
	if (ret < 0)
		dev_err(ddata->dev, "failed to set bleed discharge = %d\n",
			!ddata->pwr_rdy);
	ret = mt6375_chg_attach_pre_process(ddata, ATTACH_TRIG_PWR_RDY,
				val ? ATTACH_TYPE_PWR_RDY : ATTACH_TYPE_NONE);
	if (ret)
		dev_err(ddata->dev, "failed to process power-ready attach: %d\n", ret);
}

static void mt6375_chg_pwr_rdy_dwork_func(struct work_struct *work)
{
	struct delayed_work *dwork = to_delayed_work(work);
	struct mt6375_chg_data *ddata = container_of(dwork,
						     struct mt6375_chg_data,
						     pwr_rdy_dwork);

	mutex_lock(&ddata->pwr_rdy_dwork_lock);
	mt6375_chg_pwr_rdy_process(ddata);
	if (!ddata->pwr_rdy) {
		complete(&ddata->aicc_done);
		complete(&ddata->pe_done);
	}
	mutex_unlock(&ddata->pwr_rdy_dwork_lock);
}

static int mt6375_chg_set_usbsw(struct mt6375_chg_data *ddata,
				enum mt6375_usbsw usbsw)
{
	struct phy *phy;
	int ret, mode = (usbsw == USBSW_CHG) ? PHY_MODE_BC11_SET :
					       PHY_MODE_BC11_CLR;

	mt_dbg(ddata->dev, "usbsw=%d\n", usbsw);
	phy = phy_get(ddata->dev, "usb2-phy");
	if (IS_ERR_OR_NULL(phy)) {
		dev_err(ddata->dev, "failed to get usb2-phy\n");
		return -ENODEV;
	}
	ret = phy_set_mode_ext(phy, PHY_MODE_USB_DEVICE, mode);
	if (ret)
		dev_err(ddata->dev, "failed to set phy ext mode\n");
	phy_put(ddata->dev, phy);
	return ret;
}

#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
int mt6375_get_hvdcp_type(void)
{
	if (!oplus_ddata) {
		printk(KERN_ERR "%s NULL\n", __func__);
		return POWER_SUPPLY_TYPE_USB_DCP;
    }

	return oplus_ddata->hvdcp_type;
}
EXPORT_SYMBOL(mt6375_get_hvdcp_type);

void mt6375_enable_hvdcp_detect(void)
{
	int ret = 0;

	if (!oplus_ddata) {
			printk(KERN_ERR "%s oplusmpci NULL\n", __func__);
			return ;
	}

	dev_err(oplus_ddata->dev, "%s\n", __func__);
	oplus_ddata->oplus_hvdcp_detect = true;
	printk("%s: enable hvdcp detect is_mtksvooc_project = %d %d\n",
			__func__, is_mtksvooc_project, oplus_ddata->hvdcp_exit_stat);

	if (true == is_mtksvooc_project) {
		if (HVDCP_EXIT_NORMAL == oplus_ddata->hvdcp_exit_stat){
			regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL1, 0xff, 0x00);
			goto enable_hvdcp;
		} else {
			//disable hvdcp
			printk("%s: HVDCP_EXIT_ABNORMAL not enable hvdcp \n", __func__);
			return;
		}
	}

enable_hvdcp:
	mt6375_chg_enable_bc12(oplus_ddata, false);
	/* Greenland add delay to avoid D+ voltage drop on QC18W OP92CBIH . ALM ID:9908073*/
	msleep(400);
	mt6375_chg_enable_bc12(oplus_ddata, true);

	msleep(1000);

	if (oplus_ddata->oplus_get_hvdcp_bc12_result == true) {
		printk("%s HVDCP retry bc12 get result is DCP!\n", __func__);
		ret = mt6375_reset_hvdcp_reg(oplus_ddata, true);
		if (ret < 0)
			printk("cannot reset all the hvdcp reg!\n");
		ret = mt6375_set_hvdcp_detect_enable(oplus_ddata);
		if (ret < 0)
			printk("%s: fail to enable hvdcp detect\n", __func__);
		/*mt6375_chg_set_usbsw(oplus_ddata, USBSW_CHG);*/
		schedule_delayed_work(&oplus_ddata->hvdcp_result_check_work, msecs_to_jiffies(1000));
		printk(" %s: start hvdcp_result_check_work\n", __func__);
	} else {
		printk("HVDCP retry bc12 get result is not DCP!\n");
		mt6375_chg_enable_bc12(oplus_ddata, false);
	}

	oplus_ddata->oplus_get_hvdcp_bc12_result = false;
}
EXPORT_SYMBOL(mt6375_enable_hvdcp_detect);

void oplus_set_hvdcp_flag_clear(void)
{
	if (oplus_ddata == NULL)
		return;

	oplus_ddata->oplus_get_hvdcp_bc12_result = false;
	oplus_ddata->oplus_hvdcp_detect = false;
}
EXPORT_SYMBOL(oplus_set_hvdcp_flag_clear);
#endif

static bool is_usb_rdy(struct device *dev)
{
	bool ready = true;
	struct device_node *node;

	node = of_parse_phandle(dev->of_node, "usb", 0);
	if (node) {
		/*
		 * cdp-block may be written with a value by the board DT, so
		 * test for presence instead of using of_property_read_bool().
		 */
		ready = !of_property_present(node, "cdp-block");
		of_node_put(node);
		mt_dbg(dev, "usb ready = %d\n", ready);
	} else
		dev_warn(dev, "usb node missing or invalid\n");
	return ready;
}

static enum usb_role mt6375_get_usb_role(struct device *dev)
{
	struct device_node *usb;
	struct usb_role_switch *sw;
	enum usb_role role;

	usb = of_parse_phandle(dev->of_node, "usb", 0);
	if (!usb)
		return USB_ROLE_NONE;

	sw = usb_role_switch_find_by_fwnode(of_fwnode_handle(usb));
	of_node_put(usb);
	if (IS_ERR_OR_NULL(sw))
		return USB_ROLE_NONE;

	role = usb_role_switch_get_role(sw);
	usb_role_switch_put(sw);
	return role;
}

static bool mt6375_usb_device_role(struct device *dev)
{
	return mt6375_get_usb_role(dev) == USB_ROLE_DEVICE;
}

static int mt6375_chg_wait_usb_ready(struct mt6375_chg_data *ddata)
{
	int active_idx = ddata->active_idx;
	int attach = atomic_read(&ddata->attach[active_idx]);
	u32 attach_gen = ddata->attach_gen;
	int i;
	static const int max_wait_cnt = 250;

	dev_info(ddata->dev, "check CDP block\n");
	for (i = 0; i < max_wait_cnt; i++) {
		if (ddata->stopping)
			return -ESHUTDOWN;
		if (ddata->attach_gen != attach_gen ||
		    ddata->active_idx != active_idx ||
		    atomic_read(&ddata->attach[active_idx]) != attach)
			return -EAGAIN;
		if (is_usb_rdy(ddata->dev))
			break;
		if (attach != ATTACH_TYPE_PWR_RDY && attach != ATTACH_TYPE_TYPEC)
			return -ENOTCONN;
		mutex_unlock(&ddata->attach_lock);
		msleep(100);
		mutex_lock(&ddata->attach_lock);
	}
	if (ddata->stopping)
		return -ESHUTDOWN;
	if (ddata->attach_gen != attach_gen || ddata->active_idx != active_idx ||
	    atomic_read(&ddata->attach[active_idx]) != attach)
		return -EAGAIN;
	if (i == max_wait_cnt)
		dev_notice(ddata->dev, "%s: CDP timeout\n", __func__);
	else
		dev_info(ddata->dev, "%s: CDP free\n", __func__);
	return 0;
}

static int mt6375_chg_enable_bc12_locked(struct mt6375_chg_data *ddata, bool en)
{
	int ret;
#ifdef OPLUS_FEATURE_CHG_BASIC
	int active_idx = ddata->active_idx;
#endif

	mt_dbg(ddata->dev, "en=%d\n", en);
	if (en) {
		enum usb_role role = mt6375_get_usb_role(ddata->dev);

		/*
		 * BC1.2 and USB host/gadget share DP/DM. Never hijack DP/DM
		 * while USB is in HOST or DEVICE role.
		 */
		if (role == USB_ROLE_HOST) {
			mt6375_chg_field_set(ddata, F_BC12_EN, 0);
			mt6375_chg_set_usbsw(ddata, USBSW_USB);
			return -EBUSY;
		}
		if (role == USB_ROLE_DEVICE)
			return -EBUSY;
	}
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for dp after bc12 */
	if (ddata->psy_desc.type == POWER_SUPPLY_TYPE_USB_DCP &&
		ddata->psy_usb_type[active_idx] == POWER_SUPPLY_USB_TYPE_DCP)
		ret = mt6375_chg_set_usbsw(ddata, USBSW_CHG);
	else
		ret = mt6375_chg_set_usbsw(ddata, en ? USBSW_CHG : USBSW_USB);
#else
	ret = mt6375_chg_set_usbsw(ddata, en ? USBSW_CHG : USBSW_USB);
#endif
	if (ret)
		return ret;
	return mt6375_chg_field_set(ddata, F_BC12_EN, en);
}

#if defined(OPLUS_FEATURE_CHG_BASIC) || defined(CONFIG_OPLUS_HVDCP_SUPPORT)
static int mt6375_chg_enable_bc12(struct mt6375_chg_data *ddata, bool en)
{
	int ret = 0;

	mutex_lock(&ddata->attach_lock);
	if (ddata->stopping)
		ret = -ESHUTDOWN;
	else if (en)
		ret = mt6375_chg_wait_usb_ready(ddata);
	if (!ret)
		ret = mt6375_chg_enable_bc12_locked(ddata, en);
	mutex_unlock(&ddata->attach_lock);
	return ret;
}
#endif
#ifdef OPLUS_FEATURE_CHG_BASIC
#define MT6375_BC12_RETRY_CNT	3
#endif

/*
 * Once the gadget owns DP/DM, BC1.2 cannot run again without dropping the
 * host link, and mt6375_chg_enable_bc12() refuses to do so. Keep reporting
 * the data port instead of leaving the charger type unknown.
 */
static bool mt6375_chg_keep_usb_data(struct mt6375_chg_data *ddata, int idx,
				     u32 port)
{
	bool cdp;

	if (!mt6375_usb_device_role(ddata->dev))
		return false;

	cdp = port == PORT_STAT_CDP ||
	      (port != PORT_STAT_SDP &&
	       ddata->psy_usb_type[idx] == POWER_SUPPLY_USB_TYPE_CDP);
	ddata->psy_desc.type = cdp ? POWER_SUPPLY_TYPE_USB_CDP : POWER_SUPPLY_TYPE_USB;
	ddata->psy_type[idx] = ddata->psy_desc.type;
	ddata->psy_usb_type[idx] = cdp ? POWER_SUPPLY_USB_TYPE_CDP :
					 POWER_SUPPLY_USB_TYPE_SDP;
#ifdef OPLUS_FEATURE_CHG_BASIC
	ddata->bc12_retry = 0;
#endif
	dev_info(ddata->dev, "keep USB data port as %s\n", cdp ? "CDP" : "SDP");
	return true;
}

static void mt6375_chg_bc12_work_func(struct work_struct *work)
{
	struct mt6375_chg_data *ddata = container_of(work,
						     struct mt6375_chg_data,
						     bc12_work);
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);
	bool bc12_ctrl = !(pdata->nr_port > 1), bc12_en = false, rpt_psy = true;
	int ret = 0, attach = ATTACH_TYPE_NONE, active_idx = 0;
	u32 val = 0;

#ifdef OPLUS_FEATURE_CHG_BASIC
	struct tcpc_device *tcpc = tcpc_dev_get_by_name("type_c_port0");

	if (tcpc == NULL) {
		pr_info("%s: get type_c_port0 fail\n", __func__);
	}
#endif

	mutex_lock(&ddata->attach_lock);

	active_idx = ddata->active_idx;
	attach = atomic_read(&ddata->attach[active_idx]);

	if (ddata->stopping) {
		mutex_unlock(&ddata->attach_lock);
		return;
	}
	if (mt6375_get_usb_role(ddata->dev) == USB_ROLE_HOST) {
		mt6375_chg_field_set(ddata, F_BC12_EN, 0);
		mt6375_chg_set_usbsw(ddata, USBSW_USB);
		mutex_unlock(&ddata->attach_lock);
		return;
	}
	if (bc12_ctrl && pdata->boot_mode != 5 &&
	    (attach == ATTACH_TYPE_PWR_RDY || attach == ATTACH_TYPE_TYPEC) &&
	    !ddata->bc12_dn[active_idx] && !mt6375_usb_device_role(ddata->dev)) {
		ret = mt6375_chg_wait_usb_ready(ddata);
		if (ret) {
			mutex_unlock(&ddata->attach_lock);
			return;
		}
	}

	dev_info(ddata->dev, "attach=%d\n", attach);


	if (attach > ATTACH_TYPE_NONE && pdata->boot_mode == 5) {
		/* skip bc12 to speed up ADVMETA_BOOT */
		dev_notice(ddata->dev, "force SDP in meta mode\n");
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;
		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB;
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_SDP;
		goto out;
	}

	switch (attach) {
	case ATTACH_TYPE_NONE:
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for bc1.2 retry */
		ddata->bc12_retry = 0;
		oplus_ddata->oplus_hvdcp_detect = false;
		oplus_ddata->oplus_get_hvdcp_bc12_result = false;
#endif
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add to solve the charging icon intermittently */
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_UNKNOWN;
#else
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;
		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB;
#endif
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_UNKNOWN;

#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for charging icon disappears slowly */
		if (oplus_ddata->oplus_hvdcp_detect == false) {
			power_supply_changed(ddata->psy);
			if (tcpc) {
				tcpci_notify_bc12_complete_state(tcpc, true);
			}
		}
#endif

		goto out;
	case ATTACH_TYPE_TYPEC:
		if (pdata->nr_port > 1)
			goto out;
		fallthrough;
	case ATTACH_TYPE_PWR_RDY:
		if (!ddata->bc12_dn[active_idx]) {
			if (mt6375_chg_keep_usb_data(ddata, active_idx, PORT_STAT_NOINFO)) {
				rpt_psy = false;
				power_supply_changed(ddata->psy);
#ifdef OPLUS_FEATURE_CHG_BASIC
				if (tcpc)
					tcpci_notify_bc12_complete_state(tcpc, true);
#endif
				goto out;
			}
			bc12_en = true;
			rpt_psy = false;
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
			ddata->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
			ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_UNKNOWN;
#endif
			goto out;
		}
		ret = mt6375_chg_field_get(ddata, F_PORT_STAT, &val);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to get port stat\n");
			rpt_psy = false;
			goto out;
		}
		break;
	case ATTACH_TYPE_PD_SDP:
		val = PORT_STAT_SDP;
		break;
	case ATTACH_TYPE_PD_DCP:
		val = PORT_STAT_DCP;
		break;
	case ATTACH_TYPE_PD_NONSTD:
		val = PORT_STAT_UNKNOWN_TA;
		break;
	default:
		dev_info(ddata->dev,
			 "%s: using tradtional bc12 flow!\n", __func__);
		break;
	}

	switch (val) {
	case PORT_STAT_NOINFO:
		bc12_ctrl = false;
		rpt_psy = false;
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for bc1.2 retry */
		ddata->bc12_retry = 0;
#endif
		dev_info(ddata->dev, "%s no info\n", __func__);
		goto out;
	case PORT_STAT_APPLE_5W:
	case PORT_STAT_APPLE_10W:
	case PORT_STAT_APPLE_12W:
	case PORT_STAT_SAMSUNG:
	case PORT_STAT_DCP:
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB_DCP;

		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB_DCP;
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_DCP;

#ifndef OPLUS_FEATURE_CHG_BASIC
/* oplus add for dp after bc12 done*/
		bc12_en = true;
#endif
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for bc1.2 retry */
		ddata->bc12_retry = 0;
#endif
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
		if (oplus_ddata->oplus_hvdcp_detect == true) {
			oplus_ddata->oplus_get_hvdcp_bc12_result = true;
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for dp bc12 done */
			bc12_en = true;
#endif
		}
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for dp bc12 done */
		if (oplus_ddata->oplus_hvdcp_detect == false) {
			regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL1, 0xff, 0x80);
		}
#endif
		printk("%s: enable hvdcp detect is_mtksvooc_project = %d\n", __func__, is_mtksvooc_project);
		if (true == is_mtksvooc_project) {
			ret = mt6375_reset_hvdcp_reg(ddata, true);
			if (ret < 0)
				printk("cannot reset all the hvdcp reg!\n");
			printk("vooc dpdm drop gnd\n");
		} else {
			ret = mt6375_reset_hvdcp_reg(ddata, true);
			if (ret < 0)
				printk("cannot reset all the hvdcp reg!\n");
			ret = mt6375_set_hvdcp_detect_enable(ddata);
			if (ret < 0)
				printk("%s: fail to enable hvdcp detect\n", __func__);
			schedule_delayed_work(&ddata->hvdcp_result_check_work, msecs_to_jiffies(3000));
		}
#endif

		break;
	case PORT_STAT_SDP:
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for bc1.2 retry and otg recon */
		if (attach == ATTACH_TYPE_PD_SDP)
			ddata->bc12_retry = 0;
		else
			ddata->bc12_retry++;
#endif
#ifndef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;

		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB;
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_SDP;

#endif

		break;
	case PORT_STAT_CDP:
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for bc1.2 retry */
		ddata->bc12_retry++;
#endif
#ifndef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB_CDP;

		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB_CDP;
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_CDP;

#endif

		break;
	case PORT_STAT_UNKNOWN_TA:
#ifndef OPLUS_FEATURE_CHG_BASIC
/* oplus modify for charging */
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;

		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB;
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_DCP;

#else
		ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB_DCP;
		ddata->psy_type[active_idx] = POWER_SUPPLY_TYPE_USB;
#endif
		ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_DCP;
#ifdef OPLUS_FEATURE_CHG_BASIC
		bc12_ctrl = false;
		rpt_psy = false;
		ddata->bc12_retry = 0;
#endif
		break;
	default:
		bc12_ctrl = false;
		rpt_psy = false;
		dev_info(ddata->dev, "Unknown port stat %d\n", val);
		goto out;
	}
	dev_info(ddata->dev, "port stat = %s\n", mt6375_port_stat_names[val]);
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for qc bc1.2 retry */
	if (oplus_ddata->oplus_hvdcp_detect == true)
		ddata->bc12_retry = 0;
	/*
	 * A retry needs BC1.2 to take DP/DM again, which is refused while the
	 * gadget is connected. Report the detected data port and finish.
	 */
	if (ddata->bc12_retry && (val == PORT_STAT_SDP || val == PORT_STAT_CDP) &&
	    mt6375_chg_keep_usb_data(ddata, active_idx, val))
		bc12_en = false;
	if (ddata->bc12_retry && ddata->bc12_retry < MT6375_BC12_RETRY_CNT) {
		dev_info(ddata->dev, "bc12_retry = %d\n", ddata->bc12_retry);
		bc12_en = true;
		mutex_unlock(&ddata->attach_lock);
		mt6375_chg_enable_bc12(ddata, false);
		goto retry_bc12;
	} else if (ddata->bc12_retry == 0) {
		dev_info(ddata->dev, "report power supply changed, bc12_retry = %d\n", ddata->bc12_retry);
		if (oplus_ddata->oplus_hvdcp_detect == false) {
			power_supply_changed(ddata->psy);
			if (tcpc) {
				tcpci_notify_bc12_complete_state(tcpc, true);
			}
		}
	}
#endif

out:
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	if (!attach) {
		cancel_delayed_work_sync(&ddata->hvdcp_work);
		cancel_delayed_work_sync(&ddata->hvdcp_result_check_work);
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_UNKNOWN;

		ret = mt6375_reset_hvdcp_reg(ddata, false);
		if (ret < 0)
			printk("%s: fail to write dpdm_ctrl\n", __func__);
	}
#endif
	/*
	 * attach_lock also covers the psy fields written below, because
	 * mt6375_chg_get_property() reads them under the same lock.
	 */
	if (bc12_ctrl) {
		ret = mt6375_chg_check_dpdm_ov(ddata, attach);
		if (ret) {
			int disable_ret = mt6375_chg_enable_bc12_locked(ddata, false);

			if (disable_ret)
				dev_err(ddata->dev, "failed to disable unsafe BC1.2: %d\n",
					disable_ret);
			mutex_unlock(&ddata->attach_lock);
			return;
		}
		if (mt6375_chg_enable_bc12_locked(ddata, bc12_en) < 0) {
			dev_notice(ddata->dev, "failed to set bc12 = %d\n",
					       bc12_en);
			/*
			 * BC1.2 was refused because the gadget owns DP/DM.
			 * Leaving psy_usb_type at UNKNOWN makes Android treat
			 * the link as charge-only, so publish the data port
			 * that the running gadget already represents.
			 */
			if (bc12_en && mt6375_chg_keep_usb_data(ddata,
							       active_idx, val))
				rpt_psy = true;
		}
	}
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	if (rpt_psy && oplus_ddata->oplus_hvdcp_detect == false)
		power_supply_changed(ddata->psy);
#else
	if (rpt_psy)
		power_supply_changed(ddata->psy);
#endif
	if (rpt_psy && ddata->usb_psy) {
		power_supply_changed(ddata->usb_psy);
		if (ddata->ac_psy)
			power_supply_changed(ddata->ac_psy);
	}
	mutex_unlock(&ddata->attach_lock);

#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
	if ((attach == ATTACH_TYPE_PD_DCP || attach == ATTACH_TYPE_PD_SDP) &&
			oplus_ddata->oplus_hvdcp_detect == false) {
		if (val == PORT_STAT_SDP) {
			ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;
		}
		power_supply_changed(ddata->psy);
		if (tcpc) {
			tcpci_notify_bc12_complete_state(tcpc, true);
		}
		dev_err(ddata->dev, "bc12 work pd_dcp flow\n");
		return;
	}
retry_bc12:
	if (bc12_ctrl && (mt6375_chg_enable_bc12(ddata, bc12_en) < 0))
		dev_err(ddata->dev, "failed to set bc12 = %d\n", bc12_en);
	if (rpt_psy) {
		if (ddata->bc12_retry == 1 &&  oplus_ddata->oplus_hvdcp_detect == false
				&& val == PORT_STAT_UNKNOWN_TA) {
			power_supply_changed(ddata->psy);
			if (tcpc) {
				tcpci_notify_bc12_complete_state(tcpc, true);
			}
		}
		/*Add for SDP report*/
		if (ddata->bc12_retry == 3 &&  oplus_ddata->oplus_hvdcp_detect == false
				&& val == PORT_STAT_SDP) {
			ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;
			ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_SDP;
			power_supply_changed(ddata->psy);
			if (tcpc) {
				tcpci_notify_bc12_complete_state(tcpc, true);
			}
		}
		/*Add for CDP report*/
		if (ddata->bc12_retry == 3 && oplus_ddata->oplus_hvdcp_detect == false
				&& val == PORT_STAT_CDP) {
			ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB_CDP;
			ddata->psy_usb_type[active_idx] = POWER_SUPPLY_USB_TYPE_CDP;
			power_supply_changed(ddata->psy);
			if (tcpc) {
				tcpci_notify_bc12_complete_state(tcpc, true);
			}
		}
	}
#endif
}

#define MT6375_CHG_PSY_USB_TYPES (BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) | \
	BIT(POWER_SUPPLY_USB_TYPE_SDP) | BIT(POWER_SUPPLY_USB_TYPE_CDP) | \
	BIT(POWER_SUPPLY_USB_TYPE_DCP))

static enum power_supply_property mt6375_chg_psy_properties[] = {
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
	POWER_SUPPLY_PROP_TYPE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CALIBRATE,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
};

static int mt6375_chg_property_is_writeable(struct power_supply *psy,
					    enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
	case POWER_SUPPLY_PROP_STATUS:
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_ENERGY_EMPTY:
		return 1;
	default:
		return 0;
	}
	return 0;
}

static int mt6375_chg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(psy);
	int ret = 0;
	u16 data;
	u32 _val = 0;

	mt_dbg(ddata->dev, "psp=%d\n", psp);
	switch (psp) {
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = MT6375_MANUFACTURER;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		mutex_lock(&ddata->attach_lock);
#ifdef OPLUS_FEATURE_CHG_BASIC
		mt6375_charger_get_online(ddata, &val->intval);
#else
		val->intval = atomic_read(&ddata->attach[ddata->active_idx]);
#endif
		mutex_unlock(&ddata->attach_lock);
		break;
	case POWER_SUPPLY_PROP_STATUS:
		ret = mt6375_get_chg_status(ddata);
		if (ret < 0)
			return ret;
		val->intval = ret;
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_get(ddata, F_CC, &val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		mutex_lock(&ddata->cv_lock);
		ret = mt6375_chg_field_get(ddata, F_CV, &val->intval);
		mutex_unlock(&ddata->cv_lock);
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_get(ddata, F_IAICR, &val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_get(ddata, F_VMIVR, &val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		ret = mt6375_chg_field_get(ddata, F_IEOC, &val->intval);
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		mutex_lock(&ddata->attach_lock);
		val->intval = ddata->psy_usb_type[ddata->active_idx];
		mutex_unlock(&ddata->attach_lock);
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		if (ddata->psy_usb_type[ddata->active_idx] == POWER_SUPPLY_USB_TYPE_SDP)
			val->intval = 500000;
		else if (ddata->psy_usb_type[ddata->active_idx] == POWER_SUPPLY_USB_TYPE_DCP)
			val->intval = 3225000;
		else if (ddata->psy_usb_type[ddata->active_idx] == POWER_SUPPLY_USB_TYPE_CDP)
			val->intval = 1500000;
		else
			val->intval = 500000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		if (ddata->psy_usb_type[ddata->active_idx] == POWER_SUPPLY_USB_TYPE_DCP)
			val->intval = 22000000;
		else
			val->intval = 5000000;
		break;
	case POWER_SUPPLY_PROP_TYPE:
		mutex_lock(&ddata->attach_lock);
		val->intval = ddata->psy_desc.type;
		mutex_unlock(&ddata->attach_lock);
		break;
	case POWER_SUPPLY_PROP_CALIBRATE:
		mutex_lock(&ddata->cv_lock);
		ret = mt6375_chg_field_get(ddata, F_VBAT_MON_EN, &_val);
		if (_val) {
			ret = -EBUSY;
			dev_notice(ddata->dev, "vbat_mon is enabled\n");
			mutex_unlock(&ddata->cv_lock);
			break;
		}
		ret = mt6375_chg_field_set(ddata, F_VBAT_MON_EN, 1);
		if (ret < 0) {
			dev_notice(ddata->dev, "failed to enable vbat monitor\n");
			mutex_unlock(&ddata->cv_lock);
			break;
		}
		usleep_range(ADC_CONV_TIME_US * 2, ADC_CONV_TIME_US * 3);
		ret = regmap_bulk_read(ddata->rmap, MT6375_REG_VBAT_MON_RPT, &data, 2);
		if (ret < 0)
			dev_notice(ddata->dev, "failed to get vbat monitor report\n");
		else
			val->intval = ADC_FROM_VBAT_RAW(be16_to_cpu(data));
		if (mt6375_chg_field_set(ddata, F_VBAT_MON_EN, 0) < 0)
			dev_notice(ddata->dev, "failed to disable vbat monitor\n");
		mutex_unlock(&ddata->cv_lock);
		break;
	case POWER_SUPPLY_PROP_ENERGY_EMPTY:
		val->intval = ddata->vbat0_flag;
		break;
	default:
		ret = -EINVAL;
		break;
	}
	return ret;
}

static int mt6375_chg_set_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   const union power_supply_propval *val)
{
	int ret = 0;
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(psy);

	mt_dbg(ddata->dev, "psp=%d\n", psp);
	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = mt6375_chg_attach_pre_process(ddata, ATTACH_TRIG_TYPEC,
					     val->intval);
		break;
	case POWER_SUPPLY_PROP_STATUS:
		ret = mt6375_chg_enable_charging(ddata, val->intval);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_set(ddata, F_CC, val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		ret = mt6375_chg_set_cv(ddata, val->intval);
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_set(ddata, F_IAICR, val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		mutex_lock(&ddata->pe_lock);
		ret = mt6375_chg_field_set(ddata, F_VMIVR, val->intval);
		mutex_unlock(&ddata->pe_lock);
		break;
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		ret = mt6375_chg_field_set(ddata, F_IEOC, val->intval);
		break;
	case POWER_SUPPLY_PROP_ENERGY_EMPTY:
		ddata->vbat0_flag = val->intval;
		break;
	default:
		ret = -EINVAL;
		break;
	}
	return ret;
}

static char *mt6375_psy_supplied_to[] = {
	"battery",
	"mtk-master-charger",
#ifdef CONFIG_MTK_ROTHKO_USB_POWER_SUPPLY
	"usb",
#endif
};

static const struct power_supply_desc mt6375_psy_desc = {
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = MT6375_CHG_PSY_USB_TYPES,
	.properties = mt6375_chg_psy_properties,
	.num_properties = ARRAY_SIZE(mt6375_chg_psy_properties),
	.property_is_writeable = mt6375_chg_property_is_writeable,
	.get_property = mt6375_chg_get_property,
	.set_property = mt6375_chg_set_property,
};

/* The following functions are for mtk charger device */

static int mt6375_enable_charging(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_enable_charging(ddata, en);
}

static int mt6375_is_enabled(struct charger_device *chgdev, bool *en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_is_enabled(ddata, en);
}

static int mt6375_set_ichg(struct charger_device *chgdev, u32 uA)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val = { .intval = U_TO_M(uA) };

	mt_dbg(ddata->dev, "ichg=%d\n", uA);
	return power_supply_set_property(ddata->psy,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT, &val);
}

static int mt6375_get_ichg(struct charger_device *chgdev, u32 *uA)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val;

	ret = power_supply_get_property(ddata->psy,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT, &val);
	if (ret < 0)
		return ret;
	*uA = M_TO_U(val.intval);
	return 0;
}

static int mt6375_get_min_ichg(struct charger_device *chgdev, u32 *uA)
{
	*uA = M_TO_U(mt6375_chg_fields[F_CC].range->min);
	return 0;
}

static int mt6375_set_cv(struct charger_device *chgdev, u32 uV)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "cv=%d\n", uV);
	return mt6375_chg_set_cv(ddata, U_TO_M(uV));
}

static int mt6375_get_cv(struct charger_device *chgdev, u32 *uV)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val;

	ret = power_supply_get_property(ddata->psy,
		POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE, &val);
	if (ret < 0)
		return ret;
	*uV = M_TO_U(val.intval);
	return 0;
}

static int mt6375_set_aicr(struct charger_device *chgdev, u32 uA)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val = { .intval = U_TO_M(uA) };

	mt_dbg(ddata->dev, "aicr=%d\n", uA);
	return power_supply_set_property(ddata->psy,
		POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
}

static int mt6375_get_aicr(struct charger_device *chgdev, u32 *uA)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val;

	ret = power_supply_get_property(ddata->psy,
		POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
	if (ret < 0)
		return ret;
	*uA = M_TO_U(val.intval);
	return 0;
}

static int mt6375_get_min_aicr(struct charger_device *chgdev, u32 *uA)
{
	*uA = M_TO_U(mt6375_chg_fields[F_IAICR].range->min);
	return 0;
}

static int mt6375_set_mivr(struct charger_device *chgdev, u32 uV)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val = { .intval = U_TO_M(uV) };

	mt_dbg(ddata->dev, "mivr=%d\n", uV);
	return power_supply_set_property(ddata->psy,
		POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT, &val);
}

static int mt6375_get_mivr(struct charger_device *chgdev, u32 *uV)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val;

	ret = power_supply_get_property(ddata->psy,
		POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT, &val);
	if (ret < 0)
		return ret;
	*uV = M_TO_U(val.intval);
	return 0;
}

static int mt6375_get_mivr_state(struct charger_device *chgdev, bool *active)
{
	int ret;
	u32 val;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	*active = false;
	ret = mt6375_chg_field_get(ddata, F_ST_MIVR, &val);
	if (ret < 0)
		return ret;
	*active = val;
	return 0;
}

static int mt6375_get_adc(struct charger_device *chgdev, enum adc_channel chan,
			  int *min, int *max)
{
	int ret;
	enum mt6375_adc_chan adc_chan;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	switch (chan) {
	case ADC_CHANNEL_VBUS:
		adc_chan = ADC_CHAN_CHGVINDIV5;
		break;
	case ADC_CHANNEL_VSYS:
		adc_chan = ADC_CHAN_VSYS;
		break;
	case ADC_CHANNEL_VBAT:
		adc_chan = ADC_CHAN_VBAT;
		break;
	case ADC_CHANNEL_IBUS:
		adc_chan = ADC_CHAN_IBUS;
		break;
	case ADC_CHANNEL_IBAT:
		adc_chan = ADC_CHAN_IBAT;
		break;
	case ADC_CHANNEL_TEMP_JC:
		adc_chan = ADC_CHAN_TEMP_JC;
		break;
	case ADC_CHANNEL_USBID:
		adc_chan = ADC_CHAN_SBU2;
		break;
	default:
		return -EINVAL;
	}
	ret = iio_read_channel_processed(&ddata->iio_adcs[adc_chan], min);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to read adc\n");
		return ret;
	}
	*max = *min;
	return 0;
}

static int mt6375_get_vbus(struct charger_device *chgdev, u32 *vbus)
{
	return mt6375_get_adc(chgdev, ADC_CHANNEL_VBUS, vbus, vbus);
}

static int mt6375_get_ibus(struct charger_device *chgdev, u32 *ibus)
{
	return mt6375_get_adc(chgdev, ADC_CHANNEL_IBUS, ibus, ibus);
}

static int mt6375_get_ibat(struct charger_device *chgdev, u32 *ibat)
{
	return mt6375_get_adc(chgdev, ADC_CHANNEL_IBAT, ibat, ibat);
}

#define ABNORMAL_TEMP_JC	120
static int mt6375_get_tchg(struct charger_device *chgdev,
			   int *tchg_min, int *tchg_max)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	int temp_jc = 0, ret = 0, retry_cnt = 3;

	/* temp abnormal workaround */
	do {
		ret = mt6375_get_adc(chgdev, ADC_CHANNEL_TEMP_JC, &temp_jc,
				     &temp_jc);
	} while ((ret < 0 || temp_jc >= ABNORMAL_TEMP_JC) && (--retry_cnt) > 0);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get temp jc\n");
		return ret;
	}
	/* use last result if temp_jc is abnormal */
	if (temp_jc >= ABNORMAL_TEMP_JC)
		temp_jc = atomic_read(&ddata->tchg);
	else
		atomic_set(&ddata->tchg, temp_jc);
	*tchg_min = *tchg_max = temp_jc;
	mt_dbg(ddata->dev, "tchg=%d\n", temp_jc);
	return 0;
}

static int mt6375_get_zcv(struct charger_device *chgdev, u32 *uV)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	*uV = M_TO_U(ddata->zcv);
	return 0;
}

static int mt6375_set_ieoc(struct charger_device *chgdev, u32 uA)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	union power_supply_propval val = { .intval = U_TO_M(uA) };

	mt_dbg(ddata->dev, "ieoc=%d\n", uA);
	return power_supply_set_property(ddata->psy,
		POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT, &val);
}

static int mt6375_reset_eoc_state(struct charger_device *chgdev)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_field_set(ddata, F_EOC_RST, 1);
}

static int mt6375_sw_check_eoc(struct charger_device *chgdev, u32 uA)
{
	int ret, ibat;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	ret = mt6375_get_ibat(chgdev, &ibat);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get ibat\n");
		return ret;
	}

	if (ibat <= uA) {
		/* if it happens 3 times, trigger EOC event */
		if (atomic_read(&ddata->eoc_cnt) == 2) {
			atomic_set(&ddata->eoc_cnt, 0);
			mt_dbg(ddata->dev, "ieoc=%d, ibat=%d\n", uA, ibat);
			charger_dev_notify(ddata->chgdev,
					   CHARGER_DEV_NOTIFY_EOC);
		} else
			atomic_inc(&ddata->eoc_cnt);
	} else
		atomic_set(&ddata->eoc_cnt, 0);
	return 0;
}

static int mt6375_is_charge_done(struct charger_device *chgdev, bool *done)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_is_charge_done(ddata, done);
}

static int mt6375_enable_te(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "en=%d\n", en);
	return mt6375_chg_field_set(ddata, F_TE, en);
}

static int mt6375_enable_buck(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
/*#ifdef OPLUS_FEATURE_CHG_BASIC
	//?need to fix int boot_mode = get_boot_mode();
	int boot_mode = 0;
#endif*/

	mt_dbg(ddata->dev, "en=%d\n", en);
/*#ifdef OPLUS_FEATURE_CHG_BASIC
	if (boot_mode == META_BOOT || boot_mode == FACTORY_BOOT ||
	    boot_mode == ADVMETA_BOOT || boot_mode == ATE_FACTORY_BOOT) {
		mt_dbg(ddata->dev, "Meta mode or FTM stop charging!\n");
		return mt6375_chg_field_set(ddata, F_BUCK_EN, 0);
	}
#endif*/
	return mt6375_chg_field_set(ddata, F_BUCK_EN, en);
}

static int mt6375_is_buck_enabled(struct charger_device *chgdev, bool *en)
{
	int ret;
	u32 val;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	ret = mt6375_chg_field_get(ddata, F_BUCK_EN, &val);
	if (ret < 0)
		return ret;
	*en = val;
	return 0;
}

static int mt6375_enable_chg_timer(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "en=%d\n", en);
	return mt6375_chg_field_set(ddata, F_CHG_TMR_EN, en);
}

static int mt6375_is_chg_timer_enabled(struct charger_device *chgdev, bool *en)
{
	int ret;
	u32 val;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	ret = mt6375_chg_field_get(ddata, F_CHG_TMR_EN, &val);
	if (ret < 0)
		return ret;
	*en = val;
	return 0;
}

static int mt6375_enable_hz(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_field_set(ddata, F_HZ, en ? 1 : 0);
}

static int mt6375_kick_wdt(struct charger_device *chgdev)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_field_set(ddata, F_WDT_RST, 1);
}

static int mt6375_run_aicc(struct charger_device *chgdev, u32 *uA)
{
	int ret;
	bool active;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	long ret_comp;

	ret = mt6375_get_mivr_state(chgdev, &active);
	if (ret < 0)
		return ret;
	if (!active) {
		mt_dbg(ddata->dev, "mivr loop is not active\n");
		return 0;
	}

	mutex_lock(&ddata->pe_lock);
	mutex_lock(&ddata->pwr_rdy_dwork_lock);
	if (!ddata->pwr_rdy) {
		mutex_unlock(&ddata->pwr_rdy_dwork_lock);
		dev_info(ddata->dev, "detach\n");
		ret = -EPERM;
		goto out;
	}
	reinit_completion(&ddata->aicc_done);
	mutex_unlock(&ddata->pwr_rdy_dwork_lock);
	ret = mt6375_chg_field_set(ddata, F_AICC_EN, 1);
	if (ret < 0)
		goto out;

	/* worst case = 128steps * 52msec = 6656ms */
	ret_comp = wait_for_completion_interruptible_timeout(&ddata->aicc_done,
		msecs_to_jiffies(7000));
	if (ret_comp == 0)
		ret = -ETIMEDOUT;
	else if (ret_comp < 0)
		ret = -EINTR;
	else
		ret = 0;
	if (ret < 0) {
		dev_err(ddata->dev, "failed to wait aicc (%d)\n", ret);
		goto out;
	}
	if (!ddata->pwr_rdy) {
		dev_info(ddata->dev, "detach\n");
		ret = -EPERM;
		goto out;
	}
	ret = mt6375_chg_field_get(ddata, F_AICC_RPT, uA);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get aicc report\n");
		goto out;
	}
	*uA = M_TO_U(*uA);
out:
	mt6375_chg_field_set(ddata, F_AICC_EN, 0);
	mutex_unlock(&ddata->pe_lock);
	return ret;
}

static int mt6375_run_pe(struct mt6375_chg_data *ddata, bool pe20)
{
	int ret;
	unsigned long timeout = pe20 ? 1400 : 2800;
	long ret_comp;

	ret = mt6375_chg_field_set(ddata, F_IAICR, 800);
	if (ret < 0)
		return ret;
	ret = mt6375_chg_field_set(ddata, F_CC, 2000);
	if (ret < 0)
		return ret;
	ret = mt6375_chg_field_set(ddata, F_CHG_EN, 1);
	if (ret < 0)
		return ret;
	ret = mt6375_chg_field_set(ddata, F_PE_SEL, pe20);
	if (ret < 0)
		return ret;
	mutex_lock(&ddata->pwr_rdy_dwork_lock);
	if (!ddata->pwr_rdy) {
		mutex_unlock(&ddata->pwr_rdy_dwork_lock);
		dev_info(ddata->dev, "detach\n");
		ret = -EPERM;
		goto out;
	}
	reinit_completion(&ddata->pe_done);
	mutex_unlock(&ddata->pwr_rdy_dwork_lock);
	ret = mt6375_chg_field_set(ddata, F_PE_EN, 1);
	if (ret < 0)
		goto out;

	ret_comp = wait_for_completion_interruptible_timeout(&ddata->pe_done,
		msecs_to_jiffies(timeout));
	if (ret_comp == 0)
		ret = -ETIMEDOUT;
	else if (ret_comp < 0)
		ret = -EINTR;
	else
		ret = 0;
	if (ret < 0) {
		dev_err(ddata->dev, "failed to wait pe (%d)\n", ret);
		goto out;
	}
	if (!ddata->pwr_rdy) {
		dev_info(ddata->dev, "detach\n");
		ret = -EPERM;
		goto out;
	}
out:
	mt6375_chg_field_set(ddata, F_PE_EN, 0);
	return ret;
}

static int mt6375_set_pe_current_pattern(struct charger_device *chgdev,
					 bool inc)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mutex_lock(&ddata->pe_lock);
	mt_dbg(ddata->dev, "inc=%d\n", inc);
	ret = mt6375_chg_field_set(ddata, F_PE10_INC, inc);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set pe10 up/down\n");
		goto out;
	}
	ret = mt6375_run_pe(ddata, false);
out:
	mutex_unlock(&ddata->pe_lock);
	return ret;
}

static int mt6375_set_pe20_efficiency_table(struct charger_device *chgdev)
{
	return 0;
}

static int mt6375_set_pe20_current_pattern(struct charger_device *chgdev,
					   u32 uV)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mutex_lock(&ddata->pe_lock);
	mt_dbg(ddata->dev, "pe20=%d\n", uV);
	ret = mt6375_chg_field_set(ddata, F_PE20_CODE, U_TO_M(uV));
	if (ret < 0) {
		dev_info(ddata->dev, "%s: failed to set pe20 code\n", __func__);
		goto out;
	}
	ret = mt6375_run_pe(ddata, true);
out:
	mutex_unlock(&ddata->pe_lock);
	return ret;
}

static int mt6375_enable_pe_cable_drop_comp(struct charger_device *chgdev,
					    bool en)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	if (en)
		return 0;
	mutex_lock(&ddata->pe_lock);
	mt_dbg(ddata->dev, "en=%d\n", en);
	ret = mt6375_chg_field_set(ddata, F_PE20_CODE, 0x1F);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set cable drop comp code\n");
		goto out;
	}
	ret = mt6375_run_pe(ddata, true);
out:
	mutex_unlock(&ddata->pe_lock);
	return ret;
}

static int mt6375_reset_pe_ta(struct charger_device *chgdev)
{
	int ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mutex_lock(&ddata->pe_lock);
	mt_dbg(ddata->dev, "++\n");
	ret = mt6375_chg_field_set(ddata, F_VMIVR, 4600);
	if (ret < 0)
		goto out;
	ret = mt6375_chg_field_set(ddata, F_IAICR, 100);
	if (ret < 0)
		goto out;
	msleep(250);
	ret = mt6375_chg_field_set(ddata, F_IAICR, 500);
out:
	mutex_unlock(&ddata->pe_lock);
	return ret;
}

static int mt6375_set_otg_cc(struct charger_device *chgdev, u32 uA)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "otg_cc=%d\n", uA);
	return mt6375_chg_field_set(ddata, F_OTG_CC, U_TO_M(uA));
}

static int mt6375_enable_otg(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "en=%d\n", en);
	if (ddata->otg_regu && !IS_ERR(ddata->otg_regu))
		return en ? regulator_enable(ddata->otg_regu) :
			    regulator_disable(ddata->otg_regu);
	if (IS_ERR_OR_NULL(ddata->rdev))
		return -ENODEV;
	return en ? mt6375_chg_regulator_enable(ddata->rdev) :
		    mt6375_chg_regulator_disable(ddata->rdev);
}

static int mt6375_set_otg_vol(struct charger_device *chgdev, u32 uv)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "otg_vol=%d\n", uv);
	return mt6375_chg_field_set(ddata, F_OTG_CV, U_TO_M(uv));
}

static int mt6375_enable_discharge(struct charger_device *chgdev, bool en)
{
	int i, ret;
	u32 val;
	const int dischg_retry_cnt = 3;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "en=%d\n", en);
	ret = mt6375_enable_hm(ddata, true);
	if (ret < 0)
		return ret;

	ret = mt6375_chg_field_set(ddata, F_FORCE_VBUS_SINK, en);
	if (ret < 0) {
		dev_info(ddata->dev, "%s: failed to set dischg %d\n", __func__, en);
		goto out;
	}

	/* for disable, make sure it is disabled */
	if (!en) {
		for (i = 0; i < dischg_retry_cnt; i++) {
			ret = mt6375_chg_field_get(ddata, F_FORCE_VBUS_SINK,
						   &val);
			if (ret < 0)
				continue;
			if (!val)
				break;
			mt6375_chg_field_set(ddata, F_FORCE_VBUS_SINK, 0);
		}
		if (i == dischg_retry_cnt) {
			dev_err(ddata->dev, "failed to disable dischg\n");
			ret = -EINVAL;
		}
	}
out:
	mt6375_enable_hm(ddata, false);
	return ret;
}

static int mt6375_enable_chg_type_det(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	int attach = en ? ATTACH_TYPE_TYPEC : ATTACH_TYPE_NONE;

	mt_dbg(ddata->dev, "en=%d\n", en);
	return mt6375_chg_attach_pre_process(ddata, ATTACH_TRIG_TYPEC, attach);
}

#define DUMP_REG_BUF_SIZE	1024
static int mt6375_dump_registers(struct charger_device *chgdev)
{
	int i, ret;
	u32 val;
	u16 data;
	char buf[DUMP_REG_BUF_SIZE] = "\0";
	static struct {
		const char *name;
		const char *unit;
		enum mt6375_chg_reg_field fd;
	} settings[] = {
		{ .fd = F_CC, .name = "CC", .unit = "mA" },
		{ .fd = F_IAICR, .name = "AICR", .unit = "mA" },
		{ .fd = F_VMIVR, .name = "MIVR", .unit = "mV" },
		{ .fd = F_IEOC, .name = "IEOC", .unit = "mA" },
		{ .fd = F_CV, .name = "CV", .unit = "mV" },
	};
	static struct {
		const char *name;
		const char *unit;
		enum mt6375_adc_chan chan;
	} adcs[] = {
		{ .chan = ADC_CHAN_CHGVINDIV5, .name = "VBUS", .unit = "mV" },
		{ .chan = ADC_CHAN_IBUS, .name = "IBUS", .unit = "mA" },
		{ .chan = ADC_CHAN_VBAT, .name = "VBAT", .unit = "mV" },
		{ .chan = ADC_CHAN_IBAT, .name = "IBAT", .unit = "mA" },
		{ .chan = ADC_CHAN_VSYS, .name = "VSYS", .unit = "mV" },
	};
	static struct {
		const u16 reg;
		const char *name;
	} regs[] = {
		{ .reg = MT6375_REG_CHG_STAT, .name = "CHG_STAT" },
		{ .reg = MT6375_REG_CHG_STAT0, .name = "CHG_STAT0" },
		{ .reg = MT6375_REG_CHG_STAT1, .name = "CHG_STAT1" },
		{ .reg = MT6375_REG_CHG_TOP1, .name = "CHG_TOP1" },
		{ .reg = MT6375_REG_CHG_TOP2, .name = "CHG_TOP2" },
		{ .reg = MT6375_REG_CHG_EOC, .name = "CHG_EOC" },
	};
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	for (i = 0; i < ARRAY_SIZE(settings); i++) {
		ret = mt6375_chg_field_get(ddata, settings[i].fd, &val);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to get %s\n",
				settings[i].name);
			return ret;
		}
		if (i == ARRAY_SIZE(settings) - 1)
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = %d%s\n", settings[i].name, val,
				  settings[i].unit);
		else
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = %d%s, ", settings[i].name, val,
				  settings[i].unit);
	}

	for (i = 0; i < ARRAY_SIZE(adcs); i++) {
		ret = iio_read_channel_processed(&ddata->iio_adcs[adcs[i].chan],
						 &val);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to read adc %s\n",
				adcs[i].name);
			return ret;
		}
		val = U_TO_M(val);
		if (i == ARRAY_SIZE(adcs) - 1)
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = %d%s\n", adcs[i].name, val,
				  adcs[i].unit);
		else
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = %d%s, ", adcs[i].name, val,
				  adcs[i].unit);
	}

	/* No need to lock, it is only for information dump */
	if (ddata->batprotect_en) {
		ret = regmap_bulk_read(ddata->rmap, MT6375_REG_VBAT_MON_RPT,
				       &data, 2);
		if (ret < 0)
			dev_err(ddata->dev,
				"failed to get vbat monitor report\n");
		else {
			val = ADC_FROM_VBAT_RAW(be16_to_cpu(data));
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "VBATCELL = %dmV\n", val);
		}
	}

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		ret = regmap_read(ddata->rmap, regs[i].reg, &val);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to read %s\n",
				regs[i].name);
			return ret;
		}
		if (i == ARRAY_SIZE(regs) - 1)
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = 0x%02X\n", regs[i].name, val);
		else
			scnprintf(buf + strlen(buf), DUMP_REG_BUF_SIZE,
				  "%s = 0x%02X, ", regs[i].name, val);
	}
	dev_info(ddata->dev, "%s %s", __func__, buf);
	return 0;
}

static int mt6375_do_event(struct charger_device *chgdev, u32 event, u32 args)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	switch (event) {
	case EVENT_FULL:
	case EVENT_RECHARGE:
	case EVENT_DISCHARGE:
		power_supply_changed(ddata->psy);
		break;
	default:
		break;
	}
	return 0;
}

static int mt6375_plug_in(struct charger_device *chgdev)
{
	int ret = 0;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);

	mt_dbg(ddata->dev, "++\n");
	if (pdata->wdt_en) {
		ret = mt6375_chg_field_set(ddata, F_WDT_EN, 1);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to enable WDT\n");
			return ret;
		}
	}
	return ret;
}

static int mt6375_plug_out(struct charger_device *chgdev)
{
	int ret = 0;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);

	mt_dbg(ddata->dev, "++\n");
	if (pdata->wdt_en) {
		ret = mt6375_chg_field_set(ddata, F_WDT_EN, 0);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to disable WDT\n");
			return ret;
		}
	}
	return 0;
}

static int mt6375_enable_6pin_battery_charging(struct charger_device *chgdev,
					       bool en)
{
	int ret = 0;
	u16 data, batend_code;
	u32 vbat, cv;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);

	mutex_lock(&ddata->cv_lock);
	if (ddata->batprotect_en == en)
		goto out;

	mt_dbg(ddata->dev, "en=%d\n", en);
	if (!en)
		goto dis_pro;

	/* If no 6pin used, always bypass this function */
	if (atomic_read(&ddata->no_6pin_used) == 1)
		goto dis_pro;

	ret = mt6375_chg_field_set(ddata, F_VBAT_MON_EN, 1);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to enable vbat monitor\n");
		goto out;
	}
	usleep_range(ADC_CONV_TIME_US * 2, ADC_CONV_TIME_US * 3);
	ret = regmap_bulk_read(ddata->rmap, MT6375_REG_VBAT_MON_RPT, &data, 2);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get vbat monitor report\n");
		goto dis_mon;
	}
	vbat = ADC_FROM_VBAT_RAW(be16_to_cpu(data));
	ret = mt6375_chg_field_get(ddata, F_CV, &cv);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get cv\n");
		goto dis_mon;
	}
	mt_dbg(ddata->dev, "vbat = %dmV, cv = %dmV\n", vbat, cv);
	if (vbat >= cv) {
		dev_warn(ddata->dev, "vbat(%d) >= cv(%d), should not start\n",
			 vbat, cv);
		goto dis_mon;
	} else if (vbat <= pdata->pmic_uvlo) {
		/*
		 * If no 6pin used, vbat detected by vbat mon will be much
		 * lower than the PMIC UVLO.
		 */
		atomic_set(&ddata->no_6pin_used, 1);
		dev_notice(ddata->dev, "vbat <= PMIC UVLO(%d mV), should not start\n",
			   pdata->pmic_uvlo);
		goto dis_mon;
	}

	ret = mt6375_chg_field_set(ddata, F_BATINT, cv);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set batint\n");
		goto dis_mon;
	}
	batend_code = ADC_TO_VBAT_RAW(cv);
	batend_code = cpu_to_be16(batend_code);
	mt_dbg(ddata->dev, "batend code = 0x%04X\n", batend_code);
	ret = regmap_bulk_write(ddata->rmap, MT6375_REG_BATEND_CODE,
				&batend_code, 2);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set batend code\n");
		goto dis_mon;
	}
	ret = mt6375_chg_field_set(ddata, F_BATPROTECT_EN, 1);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to enable bat protect\n");
		goto dis_mon;
	}
	ret = mt6375_chg_field_set(ddata, F_CV,
				   mt6375_chg_fields[F_CV].range->max);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set maximum cv\n");
		goto dis_pro;
	}
	ddata->batprotect_en = true;
	mt_dbg(ddata->dev, "successfully\n");
	goto out;
dis_pro:
	if (mt6375_chg_field_set(ddata, F_BATPROTECT_EN, 0) < 0)
		dev_notice(ddata->dev, "failed to disable bat protect\n");
	if (mt6375_chg_field_set(ddata, F_CV, ddata->cv) < 0)
		dev_notice(ddata->dev, "failed to set cv\n");
dis_mon:
	if (mt6375_chg_field_set(ddata, F_VBAT_MON_EN, 0) < 0)
		dev_notice(ddata->dev, "failed to disable vbat monitor\n");
	ddata->batprotect_en = false;
out:
	mutex_unlock(&ddata->cv_lock);
	return ret;
}

static int mt6375_set_boot_volt_times(struct charger_device *chgdev, u32 val)
{
	u16 data = 0, ret;
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	ret = regmap_bulk_read(ddata->rmap, FGADC_SYS_INFO_CON0, &data, sizeof(data));
	if (ret)
		return ret;
	data &= ~BOOT_TIMES_MASK;
	data |= (val << BOOT_TIMES_SHIFT & BOOT_TIMES_MASK);
	ret = regmap_bulk_write(ddata->rmap, FGADC_SYS_INFO_CON0,
				&data, sizeof(data));
	if (ret)
		return ret;

	return 0;
}

static int mt6375_enable_usbid(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	int ret = 0;

	ret = mt6375_chg_field_set(ddata, F_PD_MDEN, en ? 0 : 1);
	if (ret < 0)
		return ret;
	return mt6375_chg_field_set(ddata, F_USBID_EN, en ? 1 : 0);
}

static inline u32 mt6375_trans_usbid_rup(u32 rup)
{
	int i = 0;
	int maxidx = ARRAY_SIZE(mt6375_usbid_rup) - 1;

	if (rup >= mt6375_usbid_rup[0])
		return 0;
	if (rup <= mt6375_usbid_rup[maxidx])
		return maxidx;

	for (i = 0; i < maxidx; i++) {
		if (rup == mt6375_usbid_rup[i])
			return i;
		if (rup < mt6375_usbid_rup[i] &&
		    rup > mt6375_usbid_rup[i + 1]) {
			if ((mt6375_usbid_rup[i] - rup) <=
			    (rup - mt6375_usbid_rup[i + 1]))
				return i;
			else
				return i + 1;
		}
	}
	return maxidx;
}

static int mt6375_set_usbid_rup(struct charger_device *chgdev, u32 rup)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	u32 val = mt6375_trans_usbid_rup(rup);

	return mt6375_chg_field_set(ddata, F_ID_RUPSEL, val);
}

static inline u32 mt6375_trans_usbid_src_ton(u32 src_ton)
{
	int i = 0;
	int maxidx = ARRAY_SIZE(mt6375_usbid_src_ton) - 1;

	/* There is actually an option, always on, after 400000 */
	if (src_ton == 0)
		return maxidx + 1;
	if (src_ton <= mt6375_usbid_src_ton[0])
		return 0;
	if (src_ton >= mt6375_usbid_src_ton[maxidx])
		return maxidx;

	for (i = 0; i < maxidx; i++) {
		if (src_ton == mt6375_usbid_src_ton[i])
			return i;
		if (src_ton > mt6375_usbid_src_ton[i] &&
		    src_ton < mt6375_usbid_src_ton[i + 1]) {
			if ((src_ton - mt6375_usbid_src_ton[i]) <=
			    (mt6375_usbid_src_ton[i + 1] - src_ton))
				return i;
			else
				return i + 1;
		}
	}
	return maxidx;
}

static int mt6375_set_usbid_src_ton(struct charger_device *chgdev, u32 src_ton)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);
	u32 val = mt6375_trans_usbid_src_ton(src_ton);

	return mt6375_chg_field_set(ddata, F_IS_TDET, val);
}

static int mt6375_enable_usbid_floating(struct charger_device *chgdev, bool en)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	return mt6375_chg_field_set(ddata, F_USBID_FLOATING, en ? 1 : 0);
}

static const struct charger_properties mt6375_chg_props = {
	.alias_name = "mt6375_chg",
};

static const struct charger_ops mt6375_chg_ops = {
	/* cable plug in/out */
	.plug_in = mt6375_plug_in,
	.plug_out = mt6375_plug_out,
	/* enable */
	.enable = mt6375_enable_charging,
	.is_enabled = mt6375_is_enabled,
	/* charging current */
	.set_charging_current = mt6375_set_ichg,
	.get_charging_current = mt6375_get_ichg,
	.get_min_charging_current = mt6375_get_min_ichg,
	/* charging voltage */
	.set_constant_voltage = mt6375_set_cv,
	.get_constant_voltage = mt6375_get_cv,
	/* input current limit */
	.set_input_current = mt6375_set_aicr,
	.get_input_current = mt6375_get_aicr,
	.get_min_input_current = mt6375_get_min_aicr,
	/* MIVR */
	.set_mivr = mt6375_set_mivr,
	.get_mivr = mt6375_get_mivr,
	.get_mivr_state = mt6375_get_mivr_state,
	/* ADC */
	.get_adc = mt6375_get_adc,
	.get_vbus_adc = mt6375_get_vbus,
	.get_ibus_adc = mt6375_get_ibus,
	.get_ibat_adc = mt6375_get_ibat,
	.get_tchg_adc = mt6375_get_tchg,
	.get_zcv = mt6375_get_zcv,
	/* charing termination */
	.set_eoc_current = mt6375_set_ieoc,
	.enable_termination = mt6375_enable_te,
	.reset_eoc_state = mt6375_reset_eoc_state,
	.safety_check = mt6375_sw_check_eoc,
	.is_charging_done = mt6375_is_charge_done,
	/* power path */
	.enable_powerpath = mt6375_enable_buck,
	.is_powerpath_enabled = mt6375_is_buck_enabled,
	/* timer */
	.enable_safety_timer = mt6375_enable_chg_timer,
	.is_safety_timer_enabled = mt6375_is_chg_timer_enabled,
	.kick_wdt = mt6375_kick_wdt,
	/* AICL */
	.run_aicl = mt6375_run_aicc,
	/* PE+/PE+20 */
	.send_ta_current_pattern = mt6375_set_pe_current_pattern,
	.set_pe20_efficiency_table = mt6375_set_pe20_efficiency_table,
	.send_ta20_current_pattern = mt6375_set_pe20_current_pattern,
	.reset_ta = mt6375_reset_pe_ta,
	.enable_cable_drop_comp = mt6375_enable_pe_cable_drop_comp,
	/* OTG */
	.set_boost_current_limit = mt6375_set_otg_cc,
	.enable_otg = mt6375_enable_otg,
	.set_boost_voltage_limit = mt6375_set_otg_vol,
	.enable_discharge = mt6375_enable_discharge,
	/* charger type detection */
	.enable_chg_type_det = mt6375_enable_chg_type_det,
	/* misc */
	.dump_registers = mt6375_dump_registers,
	.enable_hz = mt6375_enable_hz,
	/* event */
	.event = mt6375_do_event,
	/* 6pin battery */
	.enable_6pin_battery_charging = mt6375_enable_6pin_battery_charging,

	/* set boot volt times*/
	.set_boot_volt_times = mt6375_set_boot_volt_times,

#ifdef OPLUS_FEATURE_CHG_BASIC
	.enable_ship_mode = mt6375_set_ship_mode,
	.set_pr_swap_state = mt6375_set_pr_swap_state,
#endif
	/* TypeC */
	.enable_usbid = mt6375_enable_usbid,
	.set_usbid_rup = mt6375_set_usbid_rup,
	.set_usbid_src_ton = mt6375_set_usbid_src_ton,
	.enable_usbid_floating = mt6375_enable_usbid_floating,
};

#ifdef CONFIG_ROTHKO_SC858X
int mt6375_pps_hold(struct charger_device *chgdev, bool hold, bool restore_buck)
{
	const unsigned int mask = BIT(0) | BIT(1);
	struct mt6375_chg_data *ddata;
	unsigned int value;
	int ret;

	if (!chgdev || chgdev->ops != &mt6375_chg_ops)
		return -ENODEV;
	ddata = charger_get_data(chgdev);

	mutex_lock(&ddata->pps_lock);
	if (hold) {
		/* Keep the interlock on even when a bus error leaves state unknown. */
		ddata->pps_hold = true;
		ret = regmap_update_bits(ddata->rmap, MT6375_REG_CHG_TOP1, mask, 0);
		if (!ret) {
			ret = regmap_read(ddata->rmap, MT6375_REG_CHG_TOP1, &value);
			if (!ret && (value & mask))
				ret = -EIO;
		}
	} else {
		ret = regmap_update_bits(ddata->rmap, MT6375_REG_CHG_TOP1, mask,
					 restore_buck ? BIT(1) : 0);
		if (!ret)
			ddata->pps_hold = false;
	}
	mutex_unlock(&ddata->pps_lock);
	return ret;
}
#endif


static irqreturn_t mt6375_fl_wdt_handler(int irq, void *data)
{
	int ret;
	struct mt6375_chg_data *ddata = data;

	ret = mt6375_chg_field_set(ddata, F_WDT_RST, 1);
	if (ret < 0)
		dev_notice(ddata->dev, "failed to kick wdt\n");
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_pwr_rdy_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	queue_delayed_work(system_freezable_wq, &ddata->pwr_rdy_dwork, 0);
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_detach_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	queue_delayed_work(system_freezable_wq, &ddata->pwr_rdy_dwork, 0);
	return IRQ_HANDLED;
}

#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
int mt6375_get_hvdcp_status(struct mt6375_chg_data *ddata, int val)
{
	if (!ddata) {
		return -EINVAL;
	} else {
		regmap_read(ddata->rmap, MT6375_HVDCP_TRIGGER, &val);
		return val;
	}
}

int mt6375_set_hvdcp_detect_enable(struct mt6375_chg_data *ddata)
{
	if (!ddata) {
		return -EINVAL;
	} else {
		regmap_update_bits(ddata->rmap, MT6375_REG_BC12_STAT, 0x20, 0x20);
		return 0;
	}
}

int mt6375_set_hvdcp_detect_disable(struct mt6375_chg_data *ddata)
{
	if (!ddata) {
		return -EINVAL;
	} else {
		regmap_update_bits(ddata->rmap, MT6375_HVDCP_TRIGGER, 0x40, 0x00);
		return 0;
	}
}

int mt6375_set_hvdcp_to_5v(void)
{
	if (!oplus_ddata) {
		return -EINVAL;
	} else {
		regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL2, 0xff, 0x80);
		regmap_update_bits(oplus_ddata->rmap, MT6375_HVDCP_SETTING_CTRL1, 0xff, 0x02);
		regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL4, 0xff, 0x0c);
		regmap_update_bits(oplus_ddata->rmap, MT6375_HVDCP_SETTING_CTRL2, 0xff, 0x00);
		return 0;
	}
}
EXPORT_SYMBOL(mt6375_set_hvdcp_to_5v);

int mt6375_set_hvdcp_to_9v(void)
{
	if (!oplus_ddata) {
		return -EINVAL;
	} else {
		regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL1, 0xff, 0xA3);
		regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL2, 0xff, 0xe8);
		regmap_update_bits(oplus_ddata->rmap, MT6375_HVDCP_SETTING_CTRL1, 0xff, 0x00);
		regmap_update_bits(oplus_ddata->rmap, MT6375_REG_DPDM_CTRL4, 0xff, 0xc0);
		regmap_update_bits(oplus_ddata->rmap, MT6375_HVDCP_SETTING_CTRL2, 0xff, 0xc0);
		return 0;
	}
}
EXPORT_SYMBOL(mt6375_set_hvdcp_to_9v);

int mt6375_reset_hvdcp_reg(struct mt6375_chg_data *ddata, bool en)
{
	if (!ddata)
		return -EINVAL;

//if pr_swap, ignore set manual mode
	if (en == false && ddata->pr_swap_state)  {
		pr_info("ignore manual mode\n");
		en = true;
	}
//if charger not attached, set HVDCP as manual mode, or set as normal mode
	if (en) {
		regmap_update_bits(ddata->rmap, MT6375_REG_DPDM_CTRL1, 0xff, 0x00);
		regmap_update_bits(ddata->rmap, MT6375_HVDCP_SETTING_CTRL1, 0xff, 0x00);
	} else {
		regmap_update_bits(ddata->rmap, MT6375_REG_DPDM_CTRL1, 0xff, 0xa3);
		regmap_update_bits(ddata->rmap, MT6375_HVDCP_SETTING_CTRL1, 0xff, 0x33);
	}

	regmap_update_bits(ddata->rmap, MT6375_REG_DPDM_CTRL2, 0xff, 0x00);
	regmap_update_bits(ddata->rmap, MT6375_REG_DPDM_CTRL4, 0xff, 0x00);
	regmap_update_bits(ddata->rmap, MT6375_HVDCP_SETTING_CTRL2, 0xff, 0x00);
	return 0;
}

static void mt6375_hvdcp_result_check_work(struct work_struct *work)
{
	int ret = 0;
	int val = 0;
	struct mt6375_chg_data *ddata = container_of(work, struct mt6375_chg_data, hvdcp_result_check_work.work);
	struct tcpc_device *tcpc;

	mt_dbg(ddata->dev, "%s\n", __func__);

	tcpc = tcpc_dev_get_by_name("type_c_port0");
	if (tcpc == NULL) {
		pr_info("%s: get type_c_port0 fail\n", __func__);
	}

	ret = mt6375_get_hvdcp_status(ddata, val);
	if (ret < 0) {
		printk("%s: fail to read device_type\n", __func__);
	}

	printk("%s: device type: %d\n", __func__, ret);

	if (ret & BIT(6)) {
		printk("%s: hvdcp detect\n", __func__);
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_USB_HVDCP;
#ifdef OPLUS_FEATURE_CHG_BASIC
		if (tcpc)
			tcpci_notify_hvdcp_detect_dn(tcpc, true);
#endif
		ret = mt6375_set_hvdcp_to_5v();
		if (ret < 0)
			printk("%s: fail to write dpdm_ctrl\n", __func__);
	} else {
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_USB_DCP;
#ifdef OPLUS_FEATURE_CHG_BASIC
		if (tcpc)
			tcpci_notify_hvdcp_detect_dn(tcpc, true);
#endif
		printk("%s: hvdcp not detect\n", __func__);
	}
	ddata->oplus_hvdcp_detect = false;
}

void oplus_notify_hvdcp_detect_stat(void)
{
	struct mt6375_chg_data *ddata = oplus_ddata;

	if (ddata && true == is_mtksvooc_project) {
		ddata->hvdcp_cfg_9v_done = true;
#ifdef OPLUS_FEATURE_CHG_BASIC
		ddata->hvdcp_detect_time = local_clock() / 1000000;
#else
		ddata->hvdcp_detect_time = cpu_clock(smp_processor_id()) / 1000000;
#endif
		printk(KERN_ERR "oplus_notify_hvdcp_detect_stat hvdcp2 detect: %d, the detect time: %llu\n",
				ddata->hvdcp_cfg_9v_done, ddata->hvdcp_detect_time);
	}
}
EXPORT_SYMBOL(oplus_notify_hvdcp_detect_stat);

static void mt6375_hvdcp_work(struct work_struct *work)
{
	int ret = 0;
	int val = 0;
	struct mt6375_chg_data *ddata = container_of(work, struct mt6375_chg_data, hvdcp_work.work);

	mt_dbg(ddata->dev, "%s\n", __func__);

	ret = mt6375_get_hvdcp_status(ddata, val);
	if (ret < 0) {
		printk("%s: fail to read device_type\n", __func__);
	}

	printk("%s: device type: %d\n", __func__, ret);

	if (val & BIT(6)) {
		printk("%s: hvdcp detect\n", __func__);
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_USB_HVDCP;
		ret = mt6375_set_hvdcp_to_5v();
		if (ret < 0)
			printk("%s: fail to write dpdm_ctrl\n", __func__);
	} else {
		ddata->hvdcp_type = POWER_SUPPLY_TYPE_USB_DCP;
		printk("%s: hvdcp not detect\n", __func__);
	}
}
#endif

#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for charging icon disappears slowly */
void oplus_get_wd0_stat(bool wd0_status)
{
	oplus_ddata->wd0_status = wd0_status;
}
EXPORT_SYMBOL(oplus_get_wd0_stat);
#endif

static irqreturn_t mt6375_fl_vbus_ov_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	charger_dev_notify(ddata->chgdev, CHARGER_DEV_NOTIFY_VBUS_OVP);
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_chg_tout_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	charger_dev_notify(ddata->chgdev, CHARGER_DEV_NOTIFY_SAFETY_TIMEOUT);
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_bc12_dn_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;
	int attach;

	mt_dbg(ddata->dev, "++\n");
	mutex_lock(&ddata->attach_lock);
	attach = atomic_read(&ddata->attach[0]);
	if (attach == ATTACH_TYPE_NONE) {
		ddata->bc12_dn[0] = false;
		mutex_unlock(&ddata->attach_lock);
		dev_notice(ddata->dev, "%s attach=%d\n",
			   __func__, attach);
		return IRQ_HANDLED;
	}
	ddata->bc12_dn[0] = true;
	mutex_unlock(&ddata->attach_lock);

	if (attach < ATTACH_TYPE_PD)
		if (!queue_work(ddata->wq, &ddata->bc12_work))
			dev_notice(ddata->dev, "%s bc12 work already queued\n",
					       __func__);
	return IRQ_HANDLED;
}

#ifdef OPLUS_FEATURE_CHG_BASIC
static irqreturn_t mt6375_int_chrdet_ext_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;
	int ret;
	u32 val;
	int pdvbus = 0;

	struct tcpc_device *tcpc = tcpc_dev_get_by_name("type_c_port0");
	if (tcpc == NULL) {
		pr_info("%s: get type_c_port0 fail\n", __func__);
		return IRQ_HANDLED;
	}

	mt_dbg(ddata->dev, "++\n");

	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_PDVBUS], &pdvbus);
	if (ret)
		dev_err(ddata->dev, "[%s] Failed to read pdvbus voltage\n", __func__);
	pdvbus = U_TO_M(pdvbus);
	dev_info(ddata->dev, "[%s] pd_vbus = %d", __func__, pdvbus);
	ret = mt6375_chg_field_get(data, F_CHRDET_EXT, &val);
	if (ret < 0)
		return ret;
	if (!val) {
		mt_dbg(ddata->dev, "chrdet dettach\n");
		tcpci_notify_chrdet_state(tcpc, false);
		if (pdvbus > OPLUS_CHRD_UV_THD) {
			dev_info(ddata->dev, "[%s] hardware ovp\n", __func__);
			ddata->pdvbus_ovp_status = true;
		} else {
			ddata->pdvbus_ovp_status = false;
		}
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
		if (ddata->hvdcp_cfg_9v_done == true)
			ddata->hvdcp_detach_time = local_clock() / 1000000;
#endif
/* oplus add for charging icon disappears slowly */
		if (!oplus_ddata->wd0_status) {
			ddata->psy_desc.type = POWER_SUPPLY_TYPE_USB;
			ddata->psy_usb_type[ddata->active_idx] = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		}
		mt6375_chg_attach_pre_process(ddata, ATTACH_TRIG_TYPEC, val);
	} else {
		mt_dbg(ddata->dev, "chrdet attach\n");
/* oplus add for bc12_dn flag */
		//ddata->bc12_dn[ddata->active_idx] = false;
		tcpci_notify_chrdet_state(tcpc, true);
		if (ddata->pdvbus_ovp_status) {
			dev_info(ddata->dev, "[%s] hardware ovp before, set online\n", __func__);
			mt6375_chg_attach_pre_process(ddata, ATTACH_TRIG_TYPEC, val);
			ddata->pdvbus_ovp_status = false;
		}
	}
	return IRQ_HANDLED;
}
#endif

static irqreturn_t mt6375_fl_pe_done_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	complete(&ddata->pe_done);
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_aicc_done_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;

	mt_dbg(ddata->dev, "++\n");
	complete(&ddata->aicc_done);
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_fl_batpro_done_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;
	int ret;

	mt_dbg(ddata->dev, "++\n");
	ret = mt6375_enable_6pin_battery_charging(ddata->chgdev, false);
	charger_dev_notify(ddata->chgdev, CHARGER_DEV_NOTIFY_BATPRO_DONE);
	return ret < 0 ? ret : IRQ_HANDLED;
}

static irqreturn_t mt6375_adc_vbat_mon_ov_handler(int irq, void *data)
{
	struct mt6375_chg_data *ddata = data;
	u32 cv = 0;
	int ret;

	ret = mt6375_get_cv(ddata->chgdev, &cv);
	if (ret < 0)
		return ret;
	mt_dbg(ddata->dev, "cv = %dmV\n", U_TO_M(cv));
	return IRQ_HANDLED;
}

static irqreturn_t mt6375_usbid_evt_handler(int irq, void *data)
{
	return IRQ_HANDLED;
}

struct mt6375_chg_dtprop {
	const char *name;
	const char *legacy_name;
	size_t offset;
	enum mt6375_chg_reg_field field;
	enum mt6375_chg_dtprop_type type;
	bool optional;
};

#define MT6375_CHG_DTPROP(_prop_name, _var, _field, _type, _opt) \
{ \
	.name = _prop_name, \
	.legacy_name = #_var, \
	.field = _field, \
	.type = _type, \
	.offset = offsetof(struct mt6375_chg_platform_data, _var), \
	.optional = _opt, \
}

static const struct mt6375_chg_dtprop mt6375_chg_dtprops[] = {
	MT6375_CHG_DTPROP("vbus-ov", vbus_ov, F_VBUS_OV, DTPROP_U32, false),
	MT6375_CHG_DTPROP("chg-tmr", chg_tmr, F_CHG_TMR, DTPROP_U32, false),
	MT6375_CHG_DTPROP("chg-tmr-en", chg_tmr_en, F_CHG_TMR_EN, DTPROP_BOOL, false),
	MT6375_CHG_DTPROP("otg-lbp", otg_lbp, F_OTG_LBP, DTPROP_U32, false),
	MT6375_CHG_DTPROP("ircmp-v", ircmp_v, F_IRCMP_V, DTPROP_U32, false),
	MT6375_CHG_DTPROP("ircmp-r", ircmp_r, F_IRCMP_R, DTPROP_U32, false),
	MT6375_CHG_DTPROP("wdt", wdt, F_WDT, DTPROP_U32, false),
	MT6375_CHG_DTPROP("wdt-en", wdt_en, F_WDT_EN, DTPROP_BOOL, false),
	MT6375_CHG_DTPROP("te-en", te_en, F_TE, DTPROP_BOOL, false),
	MT6375_CHG_DTPROP("mivr", mivr, F_VMIVR, DTPROP_U32, true),
	MT6375_CHG_DTPROP("aicr", aicr, F_IAICR, DTPROP_U32, true),
	MT6375_CHG_DTPROP("ichg", ichg, F_CC, DTPROP_U32, true),
	MT6375_CHG_DTPROP("ieoc", ieoc, F_IEOC, DTPROP_U32, true),
	MT6375_CHG_DTPROP("cv", cv, F_CV, DTPROP_U32, true),
	MT6375_CHG_DTPROP("vrec", vrec, F_VREC, DTPROP_U32, true),
	MT6375_CHG_DTPROP("dcdt-sel", dcdt_sel, F_DCDT_SEL, DTPROP_U32, true),
	MT6375_CHG_DTPROP("spec-ta-en", spec_ta_en, F_SPEC_TA_EN, DTPROP_BOOL, true),
	MT6375_CHG_DTPROP("nr-port", nr_port, F_MAX, DTPROP_U32, true),
};

static inline u32 pdata_get_val(void *pdata, const struct mt6375_chg_dtprop *dp)
{
	if (dp->type == DTPROP_BOOL)
		return *((bool *)(pdata + dp->offset));
	return *((u32 *)(pdata + dp->offset));
}

static int mt6375_chg_apply_dt(struct mt6375_chg_data *ddata)
{
	int i, ret;
	u32 val;
	const struct mt6375_chg_dtprop *dp;

	mt_dbg(ddata->dev, "++\n");
	for (i = 0; i < ARRAY_SIZE(mt6375_chg_dtprops); i++) {
		dp = &mt6375_chg_dtprops[i];
		if (dp->field >= F_MAX)
			continue;
		val = pdata_get_val(dev_get_platdata(ddata->dev), dp);
#ifdef OPLUS_FEATURE_CHG_BASIC
		if (g_support_icl_optimization &&
		   (strncmp(dp->name, "aicr", 4) == 0)) {
			dev_err(ddata->dev, "dont set icl, keep icl setting in lk\n");
			continue;
		}
#endif
		ret = mt6375_chg_field_set(ddata, dp->field, val);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to write dtprop %s\n",
				dp->name);
			if (!dp->optional)
				return ret;
		}
	}
	return 0;
}

static void mt6375_chg_parse_dt_helper(struct device *dev, void *pdata,
				       const struct mt6375_chg_dtprop *dp)
{
	int ret;
	void *val = pdata + dp->offset;

	if (dp->type == DTPROP_BOOL)
		*((bool *)val) = device_property_read_bool(dev, dp->name) ||
				 device_property_read_bool(dev, dp->legacy_name);
	else {
		ret = device_property_read_u32(dev, dp->name, val) ?
		      device_property_read_u32(dev, dp->legacy_name, val) : 0;
		if (ret < 0)
			dev_info(dev, "property %s (legacy_name: %s) not found\n",
				 dp->name, dp->legacy_name);
	}
}

static int mt6375_chg_get_pdata(struct device *dev)
{
	int i;
	u32 val;
	const struct {
		u32 size;
		u32 tag;
		u32 boot_mode;
		u32 boot_type;
	} *tag;
	struct device_node *boot_np, *pmic_uvlo_np, *np = dev->of_node;
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(dev);

	mt_dbg(dev, "%s: entry. Get pdata now.\n", __func__);
	if (np) {
		pdata = devm_kzalloc(dev, sizeof(*pdata), GFP_KERNEL);
		if (!pdata)
			return -ENOMEM;
		memcpy(pdata, &mt6375_chg_pdata_def, sizeof(*pdata));
		for (i = 0; i < ARRAY_SIZE(mt6375_chg_dtprops); i++)
			mt6375_chg_parse_dt_helper(dev, pdata,
						   &mt6375_chg_dtprops[i]);
		pdata->usb_killer_detect = device_property_read_bool(dev, "usb-killer-detect") ||
					   device_property_read_bool(dev, "usb_killer_detect");

		/* mediatek chgdev name */
		if (of_property_read_string(np, "chg_name", &pdata->chg_name) &&
		    of_property_read_string(np, "chg-name", &pdata->chg_name))
			dev_notice(dev, "failed to get chg_name\n");

		/* mediatek boot mode */
		boot_np = of_parse_phandle(np, "boot-mode", 0);
		if (!boot_np)
			boot_np = of_parse_phandle(np, "boot_mode", 0);

		if (!boot_np) {
			dev_err(dev, "failed to get bootmode phandle\n");
			return -ENODEV;
		}
		tag = of_get_property(boot_np, "atag,boot", NULL);
		if (!tag) {
			dev_err(dev, "failed to get atag,boot\n");
			return -EINVAL;
		}
		dev_info(dev, "sz:0x%x tag:0x%x mode:0x%x type:0x%x\n",
			 tag->size, tag->tag, tag->boot_mode, tag->boot_type);
		pdata->boot_mode = tag->boot_mode;
		pdata->boot_type = tag->boot_type;

		if (of_property_read_u32(np, "bc12-sel", &val) < 0 &&
		    of_property_read_u32(np, "bc12_sel", &val) < 0) {
			dev_err(dev, "property bc12_sel not found\n");
			return -EINVAL;
		}
		if (val != MTK_CTD_BY_SUBPMIC &&
		    val != MTK_CTD_BY_SUBPMIC_PWR_RDY)
			pdata->attach_trig = ATTACH_TRIG_IGNORE;
		else if (IS_ENABLED(CONFIG_TCPC_CLASS) &&
			 val == MTK_CTD_BY_SUBPMIC)
			pdata->attach_trig = ATTACH_TRIG_TYPEC;
		else
			pdata->attach_trig = ATTACH_TRIG_PWR_RDY;

		pmic_uvlo_np = of_parse_phandle(np, "pmic-uvlo", 0);
		if (!pmic_uvlo_np)
			dev_notice(dev, "Failed to get pmic-uvlo phandle\n");

		if (of_property_read_u32(pmic_uvlo_np, "uvlo-level", &val) < 0)
			dev_notice(dev, "property uvlo-level not found, use default: %d mv\n",
				   DEFAULT_PMIC_UVLO_mV);

		if (val != 0)
			pdata->pmic_uvlo = val;
		else
			pdata->pmic_uvlo = DEFAULT_PMIC_UVLO_mV;

		dev->platform_data = pdata;
	}
	return pdata ? 0 : -ENODEV;
}

static int mt6375_chg_init_setting(struct mt6375_chg_data *ddata)
{
	int ret;
	u32 val;
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);

	mt_dbg(ddata->dev, "%s: entry. Init setting now.\n", __func__);

#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for uvlo & ov */
	ret = mt6375_chg_field_set(ddata, F_CHRD_UV_VREF, OPLUS_CHRD_UV_THD);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set chrdet uv level\n");
		return ret;
	}
	ret = mt6375_chg_field_set(ddata, F_CHRD_OV_VREF, OPLUS_CHRD_OV_THD);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set chrdet ov level\n");
		return ret;
	}
#endif

	ret = mt6375_chg_field_set(ddata, F_AICC_ONESHOT, 1);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to set aicc oneshot\n");
		return ret;
	}

	ret = mt6375_chg_field_set(ddata, F_BC12_EN, 0);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable bc12\n");
		return ret;
	}
	mt6375_chg_set_usbsw(ddata, USBSW_USB);

	/* set aicr = 200mA in 1:META_BOOT 5:ADVMETA_BOOT */
	if (pdata->boot_mode == 1 || pdata->boot_mode == 5) {
		ret = mt6375_chg_field_set(ddata, F_IAICR, 200);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to set aicr 200mA\n");
			return ret;
		}
	}

	ret = mt6375_chg_apply_dt(ddata);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to apply dt property\n");
		return ret;
	}

	ret = mt6375_chg_field_set(ddata, F_ILIM_EN, 0);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable ilim\n");
		return ret;
	}

#ifdef CONFIG_OPLUS_ENABLE_6375_RESET
	//#ifdef OPLUS_BUG_STABILITY
	ret = mt6375_chg_field_set(ddata, F_QON_RST_EN, 0);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable qon_rst\n");
		return ret;
	}
	//#endif
#endif

	/*
	 * disable wdt to save 1mA power consumption
	 * it will be turned back on later
	 * if it is enabled in dt property and TA attached
	 */
	ret = mt6375_chg_field_set(ddata, F_WDT_EN, 0);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable WDT\n");
		return ret;
	}
#ifdef OPLUS_FEATURE_CHG_BASIC
	if (get_eng_version() == HIGH_TEMP_AGING) {
		ret = mt6375_chg_field_set(ddata, F_DIG_THREG_EN, 0);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to disable thermal dig en\n");
			return ret;
		}
	}
#endif
	/* if get failed, just ignore it */
	ret = mt6375_chg_field_get(ddata, F_PP_PG_FLAG, &val);
	if (ret >= 0 && val)
		dev_warn(ddata->dev, "BATSYSUV occurred\n");
	return mt6375_chg_field_set(ddata, F_PP_PG_FLAG, 1);
}

static int mt6375_chg_get_iio_adc(struct mt6375_chg_data *ddata)
{
	int ret;
	u16 zcv;

	mt_dbg(ddata->dev, "%s: entry. Get 6375 ADC data.\n", __func__);
	ddata->iio_adcs = devm_iio_channel_get_all(ddata->dev);
	if (IS_ERR(ddata->iio_adcs))
		return PTR_ERR(ddata->iio_adcs);
	ret = regmap_bulk_read(ddata->rmap, MT6375_REG_ADC_ZCV_RPT, &zcv, 2);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to get zcv\n");
		return ret;
	}
	ddata->zcv = ADC_FROM_VBAT_RAW(be16_to_cpu(zcv));
	return 0;
}

static bool rothko_is_ac(int attach, int type)
{
	if (attach == ATTACH_TYPE_PD_DCP || attach == ATTACH_TYPE_PD_NONSTD)
		return true;
	return attach > ATTACH_TYPE_NONE && attach < ATTACH_TYPE_PD &&
	       type == POWER_SUPPLY_USB_TYPE_DCP;
}

static int rothko_ac_get_property(struct power_supply *psy,
				  enum power_supply_property property,
				  union power_supply_propval *val)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(psy);
	int idx;

	if (property != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	mutex_lock(&ddata->attach_lock);
	idx = ddata->active_idx;
	val->intval = rothko_is_ac(atomic_read(&ddata->attach[idx]),
				    ddata->psy_usb_type[idx]);
	mutex_unlock(&ddata->attach_lock);
	return 0;
}

static const enum power_supply_property rothko_ac_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static const struct power_supply_desc rothko_ac_desc = {
	.name = "ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = rothko_ac_properties,
	.num_properties = ARRAY_SIZE(rothko_ac_properties),
	.get_property = rothko_ac_get_property,
};

static const enum power_supply_property rothko_usb_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
};

static int rothko_usb_get_property(struct power_supply *psy,
				   enum power_supply_property property,
				   union power_supply_propval *val)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(psy);
	int attach, type;

	mutex_lock(&ddata->attach_lock);
	attach = atomic_read(&ddata->attach[ddata->active_idx]);
	type = ddata->psy_usb_type[ddata->active_idx];
	mutex_unlock(&ddata->attach_lock);

	switch (property) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = attach != ATTACH_TYPE_NONE;
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = attach != ATTACH_TYPE_NONE;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		/* Only report the known USB data-port limits, not a PD estimate. */
		if (attach <= ATTACH_TYPE_NONE || attach >= ATTACH_TYPE_PD ||
		    (type != POWER_SUPPLY_USB_TYPE_SDP &&
		     type != POWER_SUPPLY_USB_TYPE_CDP))
			return -ENODATA;
		if (property == POWER_SUPPLY_PROP_VOLTAGE_MAX)
			val->intval = 5000000;
		else
			val->intval = type == POWER_SUPPLY_USB_TYPE_CDP ? 1500000 : 500000;
		return 0;
	default:
		return -EINVAL;
	}
}

static ssize_t real_type_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct power_supply *psy = dev_get_drvdata(dev);
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(psy);
	int attach, type;
	static const char * const types[] = {
		[POWER_SUPPLY_USB_TYPE_UNKNOWN] = "Unknown",
		[POWER_SUPPLY_USB_TYPE_SDP] = "USB",
		[POWER_SUPPLY_USB_TYPE_DCP] = "USB_DCP",
		[POWER_SUPPLY_USB_TYPE_CDP] = "USB_CDP",
	};

	mutex_lock(&ddata->attach_lock);
	attach = atomic_read(&ddata->attach[ddata->active_idx]);
	type = ddata->psy_usb_type[ddata->active_idx];
	mutex_unlock(&ddata->attach_lock);

	if (attach == ATTACH_TYPE_NONE)
		return sysfs_emit(buf, "Unknown\n");
	if (attach >= ATTACH_TYPE_PD && attach < ATTACH_TYPE_MAX)
		return sysfs_emit(buf, "USB_PD\n");
	if (type < 0 || type >= ARRAY_SIZE(types))
		return sysfs_emit(buf, "Unknown\n");

	return sysfs_emit(buf, "%s\n", types[type]);
}
static DEVICE_ATTR_RO(real_type);

#ifdef CONFIG_ROTHKO_SC858X
void mt6375_report_pd_tier(struct mtk_charger *info, int watts, int type,
			    int fixed_watts)
{
	struct charger_device *primary = info->chg1_dev;
	struct mt6375_chg_data *ddata;
	char quick[40], apdo[40];
	char *env[] = { quick, apdo, NULL };

	if (!primary || primary->ops != &mt6375_chg_ops)
		return;
	ddata = charger_get_data(primary);
	mutex_lock(&ddata->attach_lock);
	if (!ddata->usb_psy || ddata->stopping)
		goto out;
	if (atomic_read(&ddata->attach[ddata->active_idx]) < ATTACH_TYPE_PD) {
		watts = 0;
		fixed_watts = 0;
		type = 0;
	}
	if (ddata->quick_charge_type == type && ddata->apdo_max == watts &&
	    ddata->fixed_watts == fixed_watts)
		goto out;
	ddata->fixed_watts = fixed_watts;
	ddata->apdo_max = watts;
	ddata->quick_charge_type = type;
	mutex_unlock(&ddata->attach_lock);
	snprintf(quick, sizeof(quick), "POWER_SUPPLY_QUICK_CHARGE_TYPE=%d", type);
	snprintf(apdo, sizeof(apdo), "POWER_SUPPLY_APDO_MAX=%d", watts);
	kobject_uevent_env(&info->pdev->dev.kobj, KOBJ_CHANGE, env);
	power_supply_changed(ddata->usb_psy);
	return;
out:
	mutex_unlock(&ddata->attach_lock);
}

static ssize_t quick_charge_type_show(struct device *dev, struct device_attribute *attr,
				      char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int type;

	mutex_lock(&ddata->attach_lock);
	type = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD ?
		ddata->quick_charge_type : 0;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", type);
}
static DEVICE_ATTR_RO(quick_charge_type);

static ssize_t apdo_max_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int watts;

	mutex_lock(&ddata->attach_lock);
	watts = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD ?
		ddata->apdo_max : 0;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", watts);
}
static DEVICE_ATTR_RO(apdo_max);

/* Adapter capability in watts. Fixed PDOs do not imply PPS support. */
static ssize_t power_max_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int watts = 0;

	mutex_lock(&ddata->attach_lock);
	if (atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD)
		watts = ddata->apdo_max ?: ddata->fixed_watts;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", watts);
}
static DEVICE_ATTR_RO(power_max);

void mt6375_report_pd_auth(struct mtk_charger *info, bool auth, bool verifying,
			   bool verify_done, int pd_type)
{
	struct charger_device *primary = info->chg1_dev;
	struct mt6375_chg_data *ddata;
	bool changed;

	if (!primary || primary->ops != &mt6375_chg_ops)
		return;
	ddata = charger_get_data(primary);
	mutex_lock(&ddata->attach_lock);
	if (!ddata->usb_psy || ddata->stopping)
		goto out;
	if (atomic_read(&ddata->attach[ddata->active_idx]) < ATTACH_TYPE_PD) {
		auth = false;
		verifying = false;
		verify_done = false;
		pd_type = 0;
	}
	changed = ddata->pd_authentication != auth ||
		  ddata->pd_verifying != verifying ||
		  ddata->pd_verify_done != verify_done ||
		  ddata->pd_type != pd_type;
	if (!changed)
		goto out;
	ddata->pd_authentication = auth;
	ddata->pd_verifying = verifying;
	ddata->pd_verify_done = verify_done;
	ddata->pd_type = pd_type;
	mutex_unlock(&ddata->attach_lock);
	power_supply_changed(ddata->usb_psy);
	return;
out:
	mutex_unlock(&ddata->attach_lock);
}

static ssize_t pd_authentication_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool auth;

	mutex_lock(&ddata->attach_lock);
	auth = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD &&
	       ddata->pd_authentication;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", auth ? 1 : 0);
}

static ssize_t pd_authentication_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	struct adapter_device *pd;
	int val;

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	mutex_lock(&ddata->attach_lock);
	ddata->pd_authentication = !!val;
	mutex_unlock(&ddata->attach_lock);
	pd = get_adapter_by_name("pd_adapter");
	if (pd) {
		pd->verifed = !!val;
		if (val) {
			struct adapter_power_cap cap = { 0 };
			adapter_dev_get_cap(pd, MTK_PD_APDO_REGAIN, &cap);
		}
	}
	if (ddata->usb_psy)
		power_supply_changed(ddata->usb_psy);
	return count;
}
static DEVICE_ATTR_RW(pd_authentication);

static ssize_t pd_verifying_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool verifying;

	mutex_lock(&ddata->attach_lock);
	verifying = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD &&
		    ddata->pd_verifying;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", verifying ? 1 : 0);
}

static ssize_t pd_verifying_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	struct adapter_device *pd;
	int val;

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	mutex_lock(&ddata->attach_lock);
	ddata->pd_verifying = !!val;
	if (!val)
		ddata->pd_verify_done = true;
	mutex_unlock(&ddata->attach_lock);
	pd = get_adapter_by_name("pd_adapter");
	if (pd)
		adapter_dev_set_pd_verify_process(pd, val);
	if (ddata->usb_psy)
		power_supply_changed(ddata->usb_psy);
	return count;
}
static DEVICE_ATTR_RW(pd_verifying);

static ssize_t pd_verify_done_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool done;

	mutex_lock(&ddata->attach_lock);
	done = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD &&
	       ddata->pd_verify_done;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", done ? 1 : 0);
}

static ssize_t pd_verify_done_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	struct adapter_device *pd;
	int val;

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	mutex_lock(&ddata->attach_lock);
	ddata->pd_verify_done = !!val;
	mutex_unlock(&ddata->attach_lock);
	pd = get_adapter_by_name("pd_adapter");
	if (pd)
		pd->verify_done = !!val;
	if (ddata->usb_psy)
		power_supply_changed(ddata->usb_psy);
	return count;
}
static DEVICE_ATTR_RW(pd_verify_done);

static ssize_t adapter_id_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct adapter_device *pd = get_adapter_by_name("pd_adapter");

	if (pd)
		adapter_dev_get_svid(pd);
	return sysfs_emit(buf, "%08x\n", pd ? pd->adapter_id : 0);
}
static DEVICE_ATTR_RO(adapter_id);

static ssize_t typec_mode_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct tcpc_device *tcpc = tcpc_dev_get_by_name("type_c_port0");
	const char *mode = "Nothing attached";
	u8 state;
	int rp;

	if (!tcpc)
		return sysfs_emit(buf, "%s\n", mode);
	state = tcpm_inquire_typec_attach_state(tcpc);
	switch (state) {
	case TYPEC_ATTACHED_SNK:
	case TYPEC_ATTACHED_NORP_SRC:
	case TYPEC_ATTACHED_CUSTOM_SRC:
	case TYPEC_ATTACHED_DBGACC_SNK:
		rp = tcpm_inquire_typec_remote_rp_curr(tcpc);
		if (rp >= 3000)
			mode = "Source attached (high current)";
		else if (rp >= 1500)
			mode = "Source attached (medium current)";
		else
			mode = "Source attached (default current)";
		break;
	case TYPEC_ATTACHED_SRC:
		mode = "Sink attached";
		break;
	case TYPEC_ATTACHED_AUDIO:
		mode = "Audio Adapter";
		break;
	default:
		mode = "Nothing attached";
		break;
	}
	return sysfs_emit(buf, "%s\n", mode);
}
static DEVICE_ATTR_RO(typec_mode);

static ssize_t typec_cc_orientation_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	struct tcpc_device *tcpc = tcpc_dev_get_by_name("type_c_port0");
	int orient = 0;

	if (tcpc && tcpm_inquire_typec_attach_state(tcpc) != TYPEC_UNATTACHED)
		orient = tcpm_inquire_cc_polarity(tcpc) ? 2 : 1;
	return sysfs_emit(buf, "%d\n", orient);
}
static DEVICE_ATTR_RO(typec_cc_orientation);

static ssize_t pd_type_show(struct device *dev,
			    struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int pd_type;

	mutex_lock(&ddata->attach_lock);
	pd_type = atomic_read(&ddata->attach[ddata->active_idx]) >= ATTACH_TYPE_PD ?
		  ddata->pd_type : 0;
	mutex_unlock(&ddata->attach_lock);
	return sysfs_emit(buf, "%d\n", pd_type);
}
static DEVICE_ATTR_RO(pd_type);
#endif

static ssize_t voltage_now_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ret, uv;

	/* Factory usb/voltage_now reports mV. */
	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_CHGVINDIV5], &uv);
	return ret < 0 ? ret : sysfs_emit(buf, "%d\n", U_TO_M(uv));
}
static DEVICE_ATTR_RO(voltage_now);

static ssize_t current_now_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ret, ua;

	/* Factory usb/current_now reports mA. */
	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_IBUS], &ua);
	return ret < 0 ? ret : sysfs_emit(buf, "%d\n", U_TO_M(ua));
}
static DEVICE_ATTR_RO(current_now);

static ssize_t power_now_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct mt6375_chg_data *ddata = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ret, uv, ua;

	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_CHGVINDIV5], &uv);
	if (ret < 0)
		return ret;

	ret = iio_read_channel_processed(&ddata->iio_adcs[ADC_CHAN_IBUS], &ua);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%lld\n", div_s64((s64)uv * ua, 1000000));
}
static DEVICE_ATTR_RO(power_now);

#ifdef CONFIG_ROTHKO_SC858X_READBACK
/* Stock sc858x_reg_fields[24, 29, 53] and ops_cp_get_{ibus,vbus,ibatt,tdie}. */
#define SC858X_SWITCH_STATUS	0x0a
#define SC858X_SWITCHING	BIT(1)
#define SC858X_CHARGE_CONTROL	0x0b
#define SC858X_CHARGE_ENABLE	BIT(7)
#define SC858X_ADC_CONTROL	0x15
#define SC858X_ADC_ENABLE	BIT(7)
#define SC858X_IBUS_ADC		0x17
#define SC858X_VBUS_ADC		0x19
#define SC858X_IBAT_ADC		0x23
#define SC858X_TDIE_ADC		0x27

#ifndef CONFIG_ROTHKO_SC858X
struct sc858x_pump {
	const char *name;
	u16 addr;
	struct i2c_client *client;
	struct charger_device *chgdev;
};

/* Class references can outlive I2C unbind; callbacks use these stable slots. */
static DEFINE_MUTEX(sc858x_lock);
static struct sc858x_pump sc858x_master = { .name = "cp_master", .addr = 0x6e };
static struct sc858x_pump sc858x_slave = { .name = "cp_slave", .addr = 0x6f };
static struct i2c_driver sc858x_driver;

#endif

struct sc858x_read_attr {
	struct device_attribute attr;
	const char *compatible;
	u8 reg;
};

static int sc858x_read_value(struct i2c_client *client, u8 reg)
{
	int ret;

	if (reg == SC858X_SWITCH_STATUS) {
		ret = i2c_smbus_read_byte_data(client, reg);
		return ret < 0 ? ret : !!(ret & SC858X_SWITCHING);
	}

	ret = i2c_smbus_read_byte_data(client, SC858X_ADC_CONTROL);
	if (ret < 0)
		return ret;
	if (reg == SC858X_ADC_CONTROL)
		return !!(ret & SC858X_ADC_ENABLE);
	if (!(ret & SC858X_ADC_ENABLE))
		return -ENODATA;

	/* The factory ADC result is a single big-endian register pair. */
	ret = i2c_smbus_read_word_swapped(client, reg);
	if (ret < 0)
		return ret;
	if (reg == SC858X_TDIE_ADC) {
		int ctrl;

		/* An enabled ADC may still hold its last sample, not a fresh one. */
		ctrl = i2c_smbus_read_byte_data(client, SC858X_ADC_CONTROL);
		if (ctrl < 0)
			return ctrl;
		if (!(ctrl & SC858X_ADC_ENABLE) || !ret)
			return -ENODATA;
		return ret >> 1;
	}
	if (reg == SC858X_VBUS_ADC)
		return ret * 625 / 100;
	if (reg == SC858X_IBAT_ADC)
		return ret * 375 / 100;
	return ret * 15625 / 10000;
}

#ifndef CONFIG_ROTHKO_SC858X
static int sc858x_enable(struct charger_device *chgdev, bool enable)
{
	struct sc858x_pump *pump = charger_get_data(chgdev);
	struct i2c_client *client;
	int ret;

	/* No enable path until PD handoff and fault handling are in place. */
	if (enable)
		return -EOPNOTSUPP;

	mutex_lock(&sc858x_lock);
	ret = -ENODEV;
	if (pump->chgdev != chgdev)
		goto out;
	client = pump->client;
	ret = i2c_smbus_read_byte_data(client, SC858X_CHARGE_CONTROL);
	if (ret < 0)
		goto out;
	if (ret & SC858X_CHARGE_ENABLE) {
		ret = i2c_smbus_write_byte_data(client, SC858X_CHARGE_CONTROL,
					       ret & ~SC858X_CHARGE_ENABLE);
		if (ret < 0)
			goto out;
		ret = i2c_smbus_read_byte_data(client, SC858X_CHARGE_CONTROL);
		if (ret < 0)
			goto out;
		if (ret & SC858X_CHARGE_ENABLE) {
			ret = -EIO;
			goto out;
		}
	}
	ret = sc858x_read_value(client, SC858X_SWITCH_STATUS);
	if (ret > 0)
		ret = -EBUSY;
out:
	mutex_unlock(&sc858x_lock);
	return ret;
}

static int sc858x_read_charger(struct charger_device *chgdev, u8 reg)
{
	struct sc858x_pump *pump = charger_get_data(chgdev);
	int ret = -ENODEV;

	mutex_lock(&sc858x_lock);
	if (pump->chgdev == chgdev)
		ret = sc858x_read_value(pump->client, reg);
	mutex_unlock(&sc858x_lock);
	return ret;
}

static int sc858x_is_enabled(struct charger_device *chgdev, bool *enabled)
{
	int ret = sc858x_read_charger(chgdev, SC858X_SWITCH_STATUS);

	if (ret < 0)
		return ret;
	*enabled = ret;
	return 0;
}

static int sc858x_get_adc(struct charger_device *chgdev, enum adc_channel chan,
			  int *min, int *max)
{
	u8 reg;
	int ret;

	switch (chan) {
	case ADC_CHANNEL_VBUS:
		reg = SC858X_VBUS_ADC;
		break;
	case ADC_CHANNEL_IBUS:
		reg = SC858X_IBUS_ADC;
		break;
	case ADC_CHANNEL_IBAT:
		reg = SC858X_IBAT_ADC;
		break;
	case ADC_CHANNEL_TEMP_JC:
		reg = SC858X_TDIE_ADC;
		break;
	default:
		return -EOPNOTSUPP;
	}

	/* Last ADC sample only; this provider never starts conversion. */
	ret = sc858x_read_charger(chgdev, reg);
	if (ret < 0)
		return ret;
	/* The charger class uses uV/uA and degrees C, unlike the stock CP ops. */
	*min = *max = reg == SC858X_TDIE_ADC ? ret : ret * 1000;
	return 0;
}

static int sc858x_get_vbus(struct charger_device *chgdev, u32 *vbus)
{
	return sc858x_get_adc(chgdev, ADC_CHANNEL_VBUS, vbus, vbus);
}

static int sc858x_get_ibus(struct charger_device *chgdev, u32 *ibus)
{
	return sc858x_get_adc(chgdev, ADC_CHANNEL_IBUS, ibus, ibus);
}

static int sc858x_get_ibat(struct charger_device *chgdev, u32 *ibat)
{
	return sc858x_get_adc(chgdev, ADC_CHANNEL_IBAT, ibat, ibat);
}

static int sc858x_get_tdie(struct charger_device *chgdev, int *min, int *max)
{
	return sc858x_get_adc(chgdev, ADC_CHANNEL_TEMP_JC, min, max);
}

static const struct charger_ops sc858x_charger_ops = {
	.enable = sc858x_enable,
	.is_enabled = sc858x_is_enabled,
	.get_adc = sc858x_get_adc,
	.get_vbus_adc = sc858x_get_vbus,
	.get_ibus_adc = sc858x_get_ibus,
	.get_ibat_adc = sc858x_get_ibat,
	.get_tchg_adc = sc858x_get_tdie,
};

static const struct of_device_id sc858x_of_match[] = {
	{ .compatible = "sc,sc858x-master", .data = &sc858x_master },
	{ .compatible = "sc,sc858x-slave", .data = &sc858x_slave },
	{ }
};
MODULE_DEVICE_TABLE(of, sc858x_of_match);

static int sc858x_probe(struct i2c_client *client)
{
	struct sc858x_pump *pump = (void *)i2c_get_match_data(client);
	struct charger_device *chgdev;
	int ret = 0;

	if (!pump || client->addr != pump->addr)
		return -ENODEV;
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA |
				     I2C_FUNC_SMBUS_READ_WORD_DATA))
		return -EOPNOTSUPP;

	mutex_lock(&sc858x_lock);
	if (pump->client) {
		ret = -EBUSY;
		goto out;
	}
	chgdev = charger_device_register(pump->name, &client->dev, pump,
					 &sc858x_charger_ops, NULL);
	if (IS_ERR(chgdev)) {
		ret = PTR_ERR(chgdev);
		goto out;
	}
	i2c_set_clientdata(client, pump);
	pump->client = client;
	pump->chgdev = chgdev;
out:
	mutex_unlock(&sc858x_lock);
	return ret;
}

static void sc858x_remove(struct i2c_client *client)
{
	struct sc858x_pump *pump = i2c_get_clientdata(client);
	struct charger_device *chgdev;

	mutex_lock(&sc858x_lock);
	chgdev = pump->chgdev;
	pump->chgdev = NULL;
	pump->client = NULL;
	mutex_unlock(&sc858x_lock);
	charger_device_unregister(chgdev);
}

static struct i2c_driver sc858x_driver = {
	.probe = sc858x_probe,
	.remove = sc858x_remove,
	.driver = {
		.name = "rothko-sc858x",
		.of_match_table = sc858x_of_match,
		.suppress_bind_attrs = true,
	},
};

#endif

static ssize_t sc858x_read_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	const struct sc858x_read_attr *field =
		container_of(attr, struct sc858x_read_attr, attr);
	struct device_node *np;
	struct i2c_client *client;
	int ret = -EBUSY;

	np = of_find_compatible_node(NULL, NULL, field->compatible);
	if (!np)
		return -ENODEV;
	client = of_device_is_available(np) ? of_find_i2c_device_by_node(np) : NULL;
	of_node_put(np);
	if (!client)
		return -ENODEV;

	/* Serialize I2C readback with control writes on a bound pump. */
	if (device_trylock(&client->dev)) {
		if (!device_is_registered(&client->dev)) {
			ret = -ENODEV;
#ifdef CONFIG_ROTHKO_SC858X
		} else if (client->dev.driver) {
			ret = sc858x_read_legacy(client, field->reg);
		} else {
			ret = sc858x_read_value(client, field->reg);
#else
		} else if (!client->dev.driver ||
			   client->dev.driver == &sc858x_driver.driver) {
			mutex_lock(&sc858x_lock);
			ret = sc858x_read_value(client, field->reg);
			mutex_unlock(&sc858x_lock);
#endif
		}
		device_unlock(&client->dev);
	}
	put_device(&client->dev);
	return ret < 0 ? ret : sysfs_emit(buf, "%d\n", ret);
}

#define SC858X_ATTR(role, name, addr) \
	static struct sc858x_read_attr role##_##name = { \
		.attr = __ATTR(cp_##role##_##name, 0444, sc858x_read_show, NULL), \
		.compatible = "sc,sc858x-" #role, .reg = addr, \
	}
SC858X_ATTR(master, enabled, SC858X_SWITCH_STATUS);
SC858X_ATTR(master, adc_enabled, SC858X_ADC_CONTROL);
SC858X_ATTR(master, last_vbus_mv, SC858X_VBUS_ADC);
SC858X_ATTR(master, last_ibus_ma, SC858X_IBUS_ADC);
SC858X_ATTR(master, last_tdie_c, SC858X_TDIE_ADC);
SC858X_ATTR(slave, enabled, SC858X_SWITCH_STATUS);
SC858X_ATTR(slave, adc_enabled, SC858X_ADC_CONTROL);
SC858X_ATTR(slave, last_vbus_mv, SC858X_VBUS_ADC);
SC858X_ATTR(slave, last_ibus_ma, SC858X_IBUS_ADC);
SC858X_ATTR(slave, last_tdie_c, SC858X_TDIE_ADC);
#endif

/* Keep ADC reads out of the asynchronous connection uevent. */
static struct attribute *rothko_usb_attrs[] = {
#ifdef CONFIG_ROTHKO_SC858X
	&dev_attr_quick_charge_type.attr,
	&dev_attr_apdo_max.attr,
	&dev_attr_power_max.attr,
	&dev_attr_pd_authentication.attr,
	&dev_attr_pd_verifying.attr,
	&dev_attr_pd_verify_done.attr,
	&dev_attr_pd_type.attr,
	&dev_attr_adapter_id.attr,
	&dev_attr_typec_mode.attr,
	&dev_attr_typec_cc_orientation.attr,
#endif
	&dev_attr_real_type.attr,
	&dev_attr_voltage_now.attr,
	&dev_attr_current_now.attr,
	&dev_attr_power_now.attr,
#ifdef CONFIG_ROTHKO_SC858X_READBACK
	&master_enabled.attr.attr,
	&master_adc_enabled.attr.attr,
	&master_last_vbus_mv.attr.attr,
	&master_last_ibus_ma.attr.attr,
	&master_last_tdie_c.attr.attr,
	&slave_enabled.attr.attr,
	&slave_adc_enabled.attr.attr,
	&slave_last_vbus_mv.attr.attr,
	&slave_last_ibus_ma.attr.attr,
	&slave_last_tdie_c.attr.attr,
#endif
	NULL,
};
ATTRIBUTE_GROUPS(rothko_usb);

static char *rothko_usb_supplied_to[] = { "battery" };

static const struct power_supply_desc rothko_usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = rothko_usb_properties,
	.num_properties = ARRAY_SIZE(rothko_usb_properties),
	.get_property = rothko_usb_get_property,
	.external_power_changed = power_supply_changed,
};

static int mt6375_chg_init_psy(struct mt6375_chg_data *ddata)
{
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);
	struct power_supply_config cfg = {
		.drv_data = ddata,
		.fwnode = dev_fwnode(ddata->dev),
		.supplied_to = mt6375_psy_supplied_to,
		.num_supplicants = ARRAY_SIZE(mt6375_psy_supplied_to),
	};

	mt_dbg(ddata->dev, "%s: entry. Init power supply now.\n", __func__);
	memcpy(&ddata->psy_desc, &mt6375_psy_desc, sizeof(ddata->psy_desc));
	ddata->psy_desc.name = pdata->chg_name;
	ddata->psy = devm_power_supply_register(ddata->dev, &ddata->psy_desc,
						&cfg);
	if (IS_ERR(ddata->psy))
		return PTR_ERR(ddata->psy);

	if (IS_ENABLED(CONFIG_MTK_ROTHKO_USB_POWER_SUPPLY) &&
	    !strcmp(pdata->chg_name, "primary_chg")) {
		struct power_supply_config usb_cfg = {
			.drv_data = ddata,
			.attr_grp = rothko_usb_groups,
			.supplied_to = rothko_usb_supplied_to,
			.num_supplicants = ARRAY_SIZE(rothko_usb_supplied_to),
		};
		struct power_supply *usb;

		usb = devm_power_supply_register(ddata->dev, &rothko_usb_desc, &usb_cfg);
		if (IS_ERR(usb)) {
			dev_warn(ddata->dev, "Failed to register USB power supply: %pe\n", usb);
		} else {
			struct power_supply *ac;

			usb_cfg.attr_grp = NULL;
			ac = devm_power_supply_register(ddata->dev, &rothko_ac_desc, &usb_cfg);
			if (IS_ERR(ac))
				dev_warn(ddata->dev, "AC supply registration failed: %pe\n", ac);
			mutex_lock(&ddata->attach_lock);
			ddata->ac_psy = IS_ERR(ac) ? NULL : ac;
			ddata->usb_psy = usb;
			power_supply_changed(usb);
			if (ddata->ac_psy)
				power_supply_changed(ddata->ac_psy);
			mutex_unlock(&ddata->attach_lock);
		}
	}

	return 0;
}

static int mt6375_chg_init_regulator(struct mt6375_chg_data *ddata)
{
	struct regulator_config cfg = {
		.dev = ddata->dev,
		.driver_data = ddata,
		.regmap = ddata->rmap,
	};

	mt_dbg(ddata->dev, "%s: entry. Init regulator now.\n", __func__);
	memcpy(&ddata->rdesc, &mt6375_chg_otg_rdesc, sizeof(ddata->rdesc));
	ddata->rdesc.name = dev_name(ddata->dev);
	ddata->rdev = devm_regulator_register(ddata->dev, &ddata->rdesc, &cfg);
	return IS_ERR(ddata->rdev) ? PTR_ERR(ddata->rdev) : 0;
}

static int mt6375_chg_init_chgdev(struct mt6375_chg_data *ddata)
{
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);

	mt_dbg(ddata->dev, "%s: entry. Init charger device now.\n", __func__);
	ddata->chgdev = charger_device_register(pdata->chg_name, ddata->dev,
						ddata, &mt6375_chg_ops,
						&mt6375_chg_props);
	return IS_ERR(ddata->chgdev) ? PTR_ERR(ddata->chgdev) : 0;
}

#define DDATA_DEVM_KCALLOC(member)					\
	(ddata->member = devm_kcalloc(ddata->dev, pdata->nr_port,	\
				      sizeof(*ddata->member), GFP_KERNEL))\

static int mt6375_chg_init_multi_ports(struct mt6375_chg_data *ddata)
{
	struct mt6375_chg_platform_data *pdata = dev_get_platdata(ddata->dev);
	int i = 0;

	mt_dbg(ddata->dev, "%s ++\n", __func__);

	if (pdata->nr_port < 1 || pdata->nr_port > 16)
		return -EINVAL;

	if (pdata->nr_port > 1 && pdata->attach_trig != ATTACH_TRIG_TYPEC)
		return -EPERM;

	DDATA_DEVM_KCALLOC(psy_type);
	DDATA_DEVM_KCALLOC(psy_usb_type);
	DDATA_DEVM_KCALLOC(attach);
	DDATA_DEVM_KCALLOC(bc12_dn);
	if (!ddata->psy_type || !ddata->psy_usb_type || !ddata->attach ||
	    !ddata->bc12_dn)
		return -ENOMEM;

	ddata->active_idx = 0;
	for (i = 0; i < pdata->nr_port; i++) {
		ddata->psy_type[i] = POWER_SUPPLY_TYPE_USB;
		ddata->psy_usb_type[i] = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		atomic_set(&ddata->attach[i], ATTACH_TYPE_NONE);
		ddata->bc12_dn[i] = false;
	}

	return 0;
}

#define MT6375_CHG_IRQ(_name) \
{ \
	.name = #_name, \
	.hdlr = mt6375_##_name##_handler, \
}

static int mt6375_chg_init_irq(struct mt6375_chg_data *ddata)
{
	int i, ret;
	struct {
		const char * const name;
		irq_handler_t const hdlr;
	} mt6375_chg_irqs[] = {
		MT6375_CHG_IRQ(fl_wdt),
		MT6375_CHG_IRQ(fl_pwr_rdy),
		MT6375_CHG_IRQ(fl_vbus_ov),
		MT6375_CHG_IRQ(fl_chg_tout),
		MT6375_CHG_IRQ(fl_detach),
		MT6375_CHG_IRQ(fl_bc12_dn),
#ifdef OPLUS_FEATURE_CHG_BASIC
		MT6375_CHG_IRQ(int_chrdet_ext),
#endif
		MT6375_CHG_IRQ(fl_pe_done),
		MT6375_CHG_IRQ(fl_aicc_done),
		MT6375_CHG_IRQ(fl_batpro_done),
		MT6375_CHG_IRQ(adc_vbat_mon_ov),
		MT6375_CHG_IRQ(usbid_evt),
	};

	mt_dbg(ddata->dev, "%s: entry. Init irq now.\n", __func__);
	for (i = 0; i < ARRAY_SIZE(mt6375_chg_irqs); i++) {
		ret = platform_get_irq_byname(to_platform_device(ddata->dev),
					      mt6375_chg_irqs[i].name);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to get irq %s\n",
				mt6375_chg_irqs[i].name);
			return ret;
		}
		ret = devm_request_threaded_irq(ddata->dev, ret, NULL,
						mt6375_chg_irqs[i].hdlr,
						IRQF_ONESHOT,
						dev_name(ddata->dev), ddata);
		if (ret < 0) {
			dev_err(ddata->dev, "failed to request irq %s\n",
				mt6375_chg_irqs[i].name);
			return ret;
		}
	}
	return 0;
}

static int mt6375_set_shipping_mode(struct mt6375_chg_data *ddata)
{
	int ret;

	ret = mt6375_chg_field_set(ddata, F_SHIP_RST_DIS, 1);
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable ship reset\n");
		return ret;
	}
#ifdef OPLUS_FEATURE_CHG_BASIC
	ret = mt6375_chg_field_set(ddata, F_BATFET_DISDLY, 1);
#else
	ret = mt6375_chg_field_set(ddata, F_BATFET_DISDLY, 0);
#endif
	if (ret < 0) {
		dev_err(ddata->dev, "failed to disable ship mode delay\n");
		return ret;
	}

	ret = mt6375_chg_field_set(ddata, F_BUCK_EN, 0);
	if (ret < 0) {
		dev_notice(ddata->dev, "failed to disable chg buck en\n");
		return ret;
	}

	return regmap_update_bits(ddata->rmap, MT6375_REG_CHG_TOP1,
				  MT6375_MSK_BATFET_DIS, 0xFF);
}

#ifdef OPLUS_FEATURE_CHG_BASIC
static int mt6375_set_ship_mode(struct charger_device *chgdev)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	mt_dbg(ddata->dev, "mt6375_set_ship_mode\n");
	return mt6375_set_shipping_mode(ddata);
}

/*BSP.CHG.Basic, 2022/02/19, modify for uvlo*/
bool mt6375_int_chrdet_attach(void)
{
	struct mt6375_chg_data *ddata = oplus_ddata;
	int ret;
	u32 val;

	if (NULL == oplus_ddata) {
		return -EINVAL;
	}

	ret = mt6375_chg_field_get(oplus_ddata, F_CHRDET_EXT, &val);
	if (!val) {
		mt_dbg(ddata->dev, "int chrdet dettach, val = %d\n", val);
		return false;
	} else {
		mt_dbg(ddata->dev, "int chrdet attach, val = %d\n", val);
		return true;
	}
}
EXPORT_SYMBOL(mt6375_int_chrdet_attach);

static int mt6375_set_pr_swap_state(struct charger_device *chgdev, bool state)
{
	struct mt6375_chg_data *ddata = charger_get_data(chgdev);

	if (!ddata)
		return -EINVAL;

	ddata->pr_swap_state = state;
	return 0;
}
#endif

static ssize_t shipping_mode_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	int ret;
	unsigned long magic;
	struct mt6375_chg_data *ddata = dev_get_drvdata(dev);

	ret = kstrtoul(buf, 0, &magic);
	if (ret < 0) {
		dev_warn(dev, "parsing number fail\n");
		return ret;
	}
	if (magic != 5526789)
		return -EINVAL;
	ret = mt6375_set_shipping_mode(ddata);
	return ret < 0 ? ret : count;
}
static const DEVICE_ATTR_WO(shipping_mode);

static void mt6375_chg_stop_work(void *data)
{
	struct mt6375_chg_data *ddata = data;

	mutex_lock(&ddata->attach_lock);
	WRITE_ONCE(ddata->stopping, true);
	mutex_unlock(&ddata->attach_lock);

	cancel_delayed_work_sync(&ddata->pwr_rdy_dwork);
	cancel_work_sync(&ddata->bc12_work);
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	cancel_delayed_work_sync(&ddata->hvdcp_work);
	cancel_delayed_work_sync(&ddata->hvdcp_result_check_work);
#endif
	destroy_workqueue(ddata->wq);

	if (!IS_ERR_OR_NULL(ddata->chgdev))
		charger_device_unregister(ddata->chgdev);
}

static void mt6375_chg_destroy_locks(void *data)
{
	struct mt6375_chg_data *ddata = data;

	mutex_destroy(&ddata->pwr_rdy_dwork_lock);
	mutex_destroy(&ddata->hm_lock);
	mutex_destroy(&ddata->cv_lock);
	mutex_destroy(&ddata->pe_lock);
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	mutex_destroy(&ddata->detach_count_lock);
#endif
	mutex_destroy(&ddata->attach_lock);
}

static int mt6375_chg_probe(struct platform_device *pdev)
{
	int i, ret;
	struct mt6375_chg_data *ddata;
	struct device *dev = &pdev->dev;
	const struct mt6375_chg_field *fds = mt6375_chg_fields;

	dev_info(dev, "%s: entry. 6375 charger probe now.\n", __func__);
	ddata = devm_kzalloc(dev, sizeof(*ddata), GFP_KERNEL);
	if (!ddata)
		return -ENOMEM;

	ddata->dev = dev;
#ifdef CONFIG_ROTHKO_SC858X
	mutex_init(&ddata->pps_lock);
#endif
	ddata->rmap = dev_get_regmap(dev->parent, NULL);
	if (!ddata->rmap) {
		dev_err(dev, "failed to get regmap\n");
		return -ENODEV;
	}

	for (i = 0; i < F_MAX; i++) {
		ddata->rmap_fields[i] = devm_regmap_field_alloc(dev,
								ddata->rmap,
								fds[i].field);
		if (IS_ERR(ddata->rmap_fields[i])) {
			dev_err(dev, "failed to allocate regmap field\n");
			return PTR_ERR(ddata->rmap_fields[i]);
		}
	}

#ifdef OPLUS_FEATURE_CHG_BASIC
	g_support_icl_optimization = of_property_read_bool(dev->of_node, "support_icl_optimization");
	dev_info(dev, "%s: support_icl_optimization=%d\n", __func__, g_support_icl_optimization);
#endif

	ret = mt6375_chg_get_pdata(dev);
	if (ret < 0) {
		dev_err(dev, "failed to get platform data\n");
		return ret;
	}

	/* Resolve all ADC providers before changing charger registers. */
	ret = mt6375_chg_get_iio_adc(ddata);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get iio adc\n");

	oplus_ddata = ddata;
	is_mtksvooc_project = true;
	init_completion(&ddata->pe_done);
	init_completion(&ddata->aicc_done);
	mutex_init(&ddata->attach_lock);
#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	mutex_init(&ddata->detach_count_lock);
#endif
	mutex_init(&ddata->pe_lock);
	mutex_init(&ddata->cv_lock);
	mutex_init(&ddata->hm_lock);
	mutex_init(&ddata->pwr_rdy_dwork_lock);
	ret = devm_add_action_or_reset(dev, mt6375_chg_destroy_locks, ddata);
	if (ret)
		return ret;

	ddata->pwr_rdy = false;
	atomic_set(&ddata->eoc_cnt, 0);
	atomic_set(&ddata->no_6pin_used, 0);
	ddata->wq = create_singlethread_workqueue(dev_name(dev));
	if (!ddata->wq) {
		dev_err(dev, "failed to create workqueue\n");
		return -ENOMEM;
	}

	INIT_WORK(&ddata->bc12_work, mt6375_chg_bc12_work_func);

	INIT_DELAYED_WORK(&ddata->pwr_rdy_dwork, mt6375_chg_pwr_rdy_dwork_func);

#ifdef CONFIG_OPLUS_HVDCP_SUPPORT
	INIT_DELAYED_WORK(&ddata->hvdcp_work, mt6375_hvdcp_work);
	INIT_DELAYED_WORK(&ddata->hvdcp_result_check_work, mt6375_hvdcp_result_check_work);
	ddata->hvdcp_detect_time = 0;
	ddata->hvdcp_detach_time = 0;
	ddata->hvdcp_cfg_9v_done = false;
	ddata->hvdcp_exit_stat = HVDCP_EXIT_NORMAL;
	ddata->hvdcp_type = POWER_SUPPLY_TYPE_UNKNOWN;
	ddata->oplus_get_hvdcp_bc12_result = false;
	ddata->oplus_hvdcp_detect = false;
#endif
#ifdef OPLUS_FEATURE_CHG_BASIC
/* oplus add for pd become usb port */
	ddata->bc12_retry = 0;
/* oplus add for identify ovp */
	ddata->pdvbus_ovp_status = false;
#endif

	platform_set_drvdata(pdev, ddata);

	ret = device_create_file(dev, &dev_attr_shipping_mode);
	if (ret < 0) {
		dev_err(dev, "failed to create shipping mode attribute\n");
		goto out_wq;
	}

	ret = mt6375_chg_init_setting(ddata);
	if (ret < 0) {
		dev_err(dev, "failed to init setting\n");
		goto out_attr;
	}

	ret = mt6375_chg_init_multi_ports(ddata);
	if (ret < 0) {
		dev_notice(dev, "failed to init multi ports\n");
		goto out_attr;
	}

	ret = mt6375_chg_init_regulator(ddata);
	if (ret < 0) {
		dev_err(dev, "failed to init regulator\n");
		goto out_attr;
	}

	ret = mt6375_chg_init_psy(ddata);
	if (ret < 0) {
		dev_err(dev, "failed to init power supply\n");
		goto out_attr;
	}


	/* Release IRQs, then stop work, then unregister the supplies. */
	ret = devm_add_action_or_reset(dev, mt6375_chg_stop_work, ddata);
	if (ret)
		goto out_managed;
	ddata->otg_regu = devm_regulator_get_optional(ddata->dev, "usb-otg-vbus");
	if (IS_ERR(ddata->otg_regu))
		ddata->otg_regu = NULL;
	ret = mt6375_chg_init_chgdev(ddata);
	if (ret < 0) {
		dev_err(dev, "failed to init chgdev\n");
		goto out_managed;
	}

	ret = mt6375_chg_init_irq(ddata);
	if (ret < 0) {
		dev_err(dev, "failed to init irq\n");
		goto out_managed;
	}

	queue_delayed_work(system_freezable_wq, &ddata->pwr_rdy_dwork,
			   msecs_to_jiffies(2000));
	mt_dbg(dev, "successfully\n");

	return 0;

out_managed:
	device_remove_file(dev, &dev_attr_shipping_mode);
	return ret;
out_attr:
	device_remove_file(dev, &dev_attr_shipping_mode);
out_wq:
	destroy_workqueue(ddata->wq);
	return ret;
}

static void mt6375_chg_remove(struct platform_device *pdev)
{
	device_remove_file(&pdev->dev, &dev_attr_shipping_mode);
}

static const struct of_device_id __maybe_unused mt6375_chg_of_match[] = {
	{ .compatible = "mediatek,mt6375-chg", },
	{ },
};
MODULE_DEVICE_TABLE(of, mt6375_chg_of_match);

static struct platform_driver mt6375_chg_driver = {
	.probe = mt6375_chg_probe,
	.remove = mt6375_chg_remove,
	.driver = {
		.name = "mt6375-chg",
		.of_match_table = of_match_ptr(mt6375_chg_of_match),
	},
};
#if defined(CONFIG_ROTHKO_SC858X_READBACK) && !defined(CONFIG_ROTHKO_SC858X)
static bool sc858x_driver_registered;

static int __init mt6375_chg_init(void)
{
	int ret;

	ret = platform_driver_register(&mt6375_chg_driver);
	if (ret)
		return ret;

	ret = i2c_add_driver(&sc858x_driver);
	if (ret)
		pr_warn("rothko-sc858x: failed to register I2C driver: %d\n", ret);
	else
		sc858x_driver_registered = true;

	return 0;
}
module_init(mt6375_chg_init);

static void __exit mt6375_chg_exit(void)
{
	if (sc858x_driver_registered)
		i2c_del_driver(&sc858x_driver);
	platform_driver_unregister(&mt6375_chg_driver);
}
module_exit(mt6375_chg_exit);
#else
module_platform_driver(mt6375_chg_driver);
#endif

MODULE_AUTHOR("ShuFan Lee <shufan_lee@richtek.com>");
MODULE_DESCRIPTION("MT6375 Charger Driver");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL v2");
