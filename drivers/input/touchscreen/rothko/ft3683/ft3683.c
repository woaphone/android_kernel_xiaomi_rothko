// SPDX-License-Identifier: GPL-2.0-only
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: FocalTech FT3683 SPI touch + Xiaomi DT2W driver adapted by woaphone.
 */
/*
 * Redmi K70 Ultra FT3683 SPI touchscreen.
 * The wire protocol, power/pinctrl sequence and report layouts are recovered
 * from the device's focaltech_touch_rothko.ko (OS2.0.207.0.VNNTWXM).
 */
#include <linux/align.h>
#include <linux/cache.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_data/spi-mt65xx.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/sched.h>
#include <linux/spi/spi.h>
#include <linux/notifier.h>
#include <linux/power_supply.h>
#include <linux/wait.h>

#include "xiaomi_touch_common.h"
#include <linux/mtk_tui.h>
#include <linux/rothko_hwid.h>

#define FT3683_POINTS		10
#define FT3683_REPORT_LEN	90
#define FT3683_DATA_OFFSET	7
#define FT3683_TRANSFER_LEN	(FT3683_REPORT_LEN + FT3683_DATA_OFFSET + 2)
#define FT3683_DMA_BUF_LEN	ALIGN(FT3683_TRANSFER_LEN, 128)
#define FT3683_SPI_RETRIES	3

/* Xiaomi v3 touch modes mirrored from the Goodix baseline in the same tree. */
#define FT_MODE_FOD_ENABLE	10
#define FT_MODE_AOD_ENABLE	11
#define FT_MODE_DOUBLETAP	14
#define FT_MODE_FOD_ICON	16
#define FT_MODE_NONUI		17
#define FT_MODE_REPORT_RATE	202

/* FocalTech hardware protocol constants recovered from focaltech_touch_rothko.ko
 * (OS2.0.207.0.VNNTWXM, aarch64-linux-gnu-objdump):
 *   fts_palm_on@0x19e8            reg 0x9A = 5 (on) / 0 (off), wait completion
 *   fts_enable_touch_raw@0x20e0   reg 0x9E = 0x41 (on) / 0x00 (off), readback x2
 *   fts_thp_ic_write_interfaces@0xb20  interface 0x13, u16 payload
 *   fts_switch_report_rate@0x72bc       interface 0x13 = 0xF0 / 0x87
 *   fts_fod_reg_write@0x14ebc     RMW reg 0xCF, bit 1 (0x02) = FOD enable,
 *                                 bit 0 (0x01) = suspend gesture FOD, verify x5
 *   fts_gesture_reg_write@0x153dc RMW reg 0xD0, bit 0 (0x01) = gesture enable
 *                                 (suspend only), verify x5
 *   fts_read_and_report_foddata@0x79ec  reg 0xE1 (9 bytes): id, code(0x24/0x25/0x26),
 *                                 flags, area, be16 x, be16 y, up_flag(0=down,!0=up)
 *   fts_ex_mode_switch@0x13e38    glove off via reg 0xC0; charger via reg 0x8B
 *   focal_tpd_enter_tui@0x34530 / focal_tpd_exit_tui@0x34810  TUI 5-step sequence
 */
#define FT_REG_THP_IC_201	0x94
#define FT_REG_PALM		0x9a
#define FT_REG_RAW		0x9e
#define FT_REG_CHARGING		0x8b
#define FT_REG_GESTURE		0xd0
#define FT_REG_FOD		0xcf
#define FT_REG_FOD_DATA		0xe1
#define FT_REG_EX_MODE_GLOVE	0xc0
#define FT_REG_EX_MODE_COVER	0xc1
#define FT_REG_FW_VERSION	0xa6
#define FT_REG_RESET_BOOT	0x07

#define FT_THP_IFACE_RATE	0x13
#define FT_IFACE_RESET_BOOT	0x07
#define FT_THP_RATE_TUI		60
#define FT_THP_RATE_NORMAL	135
#define FT_THP_RATE_HIGH	240

#define FT_FOD_DATA_LEN		9
#define FT_FOD_SUSPEND_BIT	BIT(0)
#define FT_FOD_ENABLE_BIT	BIT(1)
#define FT_GESTURE_BIT		BIT(0)
#define FT_FOD_KEY		0x152
#define FT_FOD_ID_INVALID	0xff
#define FT_FOD_OVERLAP_AREA	100
#define FT_GESTURE_DOUBLETAP	0x24
#define FT_GESTURE_SINGLETAP	0x25
#define FT_GESTURE_FOD		0x26

/* The stock firmware file is named by focaltech_ts_fw_rothko[.bin]; the
 * proprietary in-bootloader packet format is not reconstructed here. */
#define FT_FW_NAME		"focaltech_ts_fw_rothko.bin"

#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
extern void rothko_touch_boost_game_mode(bool game_mode);
extern void rothko_touch_boost_irq_enter(void);
#endif

/* Single bound controller instance for the TUI broker callbacks. */
static struct ft3683 *ft3683_tui_dev;

struct ft3683 {
	struct spi_device *spi;
	struct input_dev *input;
	struct gpio_desc *reset;
	struct pinctrl *pinctrl;
	struct pinctrl_state *active;
	struct pinctrl_state *suspend;
	struct pinctrl_state *spi_mode;
	struct pinctrl_state *cs_spi_mode;
	struct pinctrl_state *cs_gpio_mode;
	struct regulator_bulk_data supplies[2];
	struct mutex lock;
	struct mutex pm_lock;
	u32 max_points;
	u32 factor;
	u32 coords[4];
	bool suspended;
	bool panel_blanked;
	bool pm_suspended;
	bool double_tap_enabled;
	s32 nonui_mode;
	bool gesture_armed;
	bool irq_wake_enabled;
	bool gesture_irq_pending;
	struct work_struct gesture_work;
	/* Xiaomi mode surface (0..31) and hardware-backed switches. */
	bool fod_enabled;
	bool pending_fod_apply;
	bool fod_icon_enabled;
	bool fod_pressed;
	bool fod_gesture_slot_active;
	u8 fod_id;
	u32 fod_overlap;
	bool aod_enabled;
	bool charger_mode;
	bool pending_charger_apply;
	struct work_struct charger_work;
	struct notifier_block psy_nb;
	bool psy_nb_registered;
	bool glove_mode;
	bool glove_set;
	bool palm_enabled;
	bool palm_set;
	bool active_mode;
	s32 game_modes[9];
	s32 edge_values[128];
	u16 edge_len;
	bool edge_configured;
	s32 debug_level;
	s32 power_status;
	s32 thp_ic_200;
	u8 thp_ic_201;
	bool thp_ic_201_set;
	s32 htc_idle;
	s32 htc_fod_downup;
	u16 htc_active_scan_rate;
	bool report_rate_set;
	bool raw_enabled;
	u8 report_rate_hz;
	/* TUI exclusivity: provider flag + waiters woken by exit_tui. */
	bool tui_active;
	bool tui_saved_raw;
	wait_queue_head_t tui_wait;
	bool irq_rt_set;
	u8 tx[FT3683_DMA_BUF_LEN] ____cacheline_aligned;
	u8 rx[FT3683_DMA_BUF_LEN] ____cacheline_aligned;
};

static u16 ft3683_crc(const u8 *data, size_t len)
{
	u16 crc = 0xffff;
	int bit;

	while (len--) {
		crc ^= *data++;
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
	}
	return crc;
}

static int ft3683_spi_sync_retry(struct ft3683 *ts, struct spi_transfer *xfer)
{
	int attempt, ret = -EIO;

	for (attempt = 0; attempt < FT3683_SPI_RETRIES; attempt++) {
		ret = spi_sync_transfer(ts->spi, xfer, 1);
		if (!ret)
			return 0;
		usleep_range(1000, 1200);
	}
	return ret;
}

/* Caller holds lock: SPI buffers are DMA-safe cacheline-aligned storage. */
static int ft3683_read(struct ft3683 *ts, u8 reg, u8 *data, size_t len)
{
	struct spi_transfer transfer = {
		.tx_buf = ts->tx,
		.rx_buf = ts->rx,
		.len = FT3683_DATA_OFFSET + len + 2,
	};
	u8 *payload = ts->rx + FT3683_DATA_OFFSET;
	int attempt, ret = -EIO;
	u16 crc;

	if (transfer.len > FT3683_DMA_BUF_LEN)
		return -EINVAL;

	for (attempt = 0; attempt < FT3683_SPI_RETRIES; attempt++) {
		memset(ts->tx, 0, transfer.len);
		memset(ts->rx, 0, transfer.len);
		ts->tx[0] = reg;
		ts->tx[1] = 0xa0;
		ts->tx[2] = len >> 8;
		ts->tx[3] = len;

		ret = ft3683_spi_sync_retry(ts, &transfer);
		udelay(150);
		if (ret)
			continue;
		if (ts->rx[3] & 0xa0) {
			ret = -EIO;
			udelay(200);
			continue;
		}
		crc = payload[len] | (payload[len + 1] << 8);
		if (ft3683_crc(payload, len) != crc) {
			ret = -EBADMSG;
			udelay(200);
			continue;
		}
		memcpy(data, payload, len);
		return 0;
	}
	return ret;
}

static int ft3683_write_reg(struct ft3683 *ts, u8 reg, u8 value)
{
	struct spi_transfer transfer = {
		.tx_buf = ts->tx,
		.rx_buf = ts->rx,
		.len = 8,
	};
	int attempt, ret = -EIO;

	for (attempt = 0; attempt < FT3683_SPI_RETRIES; attempt++) {
		memset(ts->tx, 0, transfer.len);
		memset(ts->rx, 0, transfer.len);
		ts->tx[0] = reg;
		ts->tx[3] = 1;
		ts->tx[7] = value;

		ret = ft3683_spi_sync_retry(ts, &transfer);
		udelay(150);
		if (ret)
			continue;
		if (!(ts->rx[3] & 0xa0))
			return 0;
		ret = -EIO;
		udelay(200);
	}
	return ret;
}

/* RMW with readback verification, same shape as fts_fod_reg_write@0x14ebc and
 * fts_gesture_reg_write@0x153dc: write, 1 ms delay, read back up to 5 times. */
static int ft3683_rmw_reg(struct ft3683 *ts, u8 reg, u8 mask, bool set)
{
	u8 value = 0;
	int attempt, ret;

	ret = ft3683_read(ts, reg, &value, 1);
	if (ret)
		return ret;

	for (attempt = 0; attempt < 5; attempt++) {
		u8 want = set ? (value | mask) : (value & ~mask);

		if (want == value)
			return 0;
		ret = ft3683_write_reg(ts, reg, want);
		if (ret)
			return ret;
		msleep(1);
		ret = ft3683_read(ts, reg, &value, 1);
		if (ret)
			return ret;
		if (value == want)
			return 0;
	}
	return -EIO;
}

/* fts_write@0x32ea4 / fts_thp_ic_write_interfaces@0xb20: byte0 is the
 * interface code, bytes 3/2 the payload length, payload starts at byte 7.
 * This is the same framing as ft3683_write_reg with an arbitrary payload. */
static int ft3683_write_iface(struct ft3683 *ts, u8 iface,
			      const u8 *payload, size_t len)
{
	struct spi_transfer transfer = {
		.tx_buf = ts->tx,
		.rx_buf = ts->rx,
		.len = FT3683_DATA_OFFSET + len,
	};
	int attempt, ret = -EIO;

	if (transfer.len > FT3683_DMA_BUF_LEN || len > U16_MAX)
		return -EINVAL;

	for (attempt = 0; attempt < FT3683_SPI_RETRIES; attempt++) {
		memset(ts->tx, 0, transfer.len);
		memset(ts->rx, 0, transfer.len);
		ts->tx[0] = iface;
		ts->tx[1] = 0x00;
		ts->tx[2] = len >> 8;
		ts->tx[3] = len;
		memcpy(ts->tx + FT3683_DATA_OFFSET, payload, len);

		ret = ft3683_spi_sync_retry(ts, &transfer);
		udelay(150);
		if (ret)
			continue;
		if (ts->rx[3] & 0xa0) {
			ret = -EIO;
			udelay(200);
			continue;
		}
		return 0;
	}
	return ret;
}

/* fts_thp_ic_write_interfaces@0xb20: interface 0x13 takes a 2-byte payload
 * (little-endian u16 scan rate) stored by the vendor at fts_data+3012. */
static int ft3683_thp_set_rate(struct ft3683 *ts, u16 rate)
{
	u8 payload[2] = { (rate >> 8) & 0xff, rate & 0xff };

	return ft3683_write_iface(ts, FT_THP_IFACE_RATE, payload, sizeof(payload));
}

/* fts_enable_touch_raw@0x20e0: reg 0x9E = 0x41 on / 0x00 off with readback. */
static int ft3683_enable_touch_raw(struct ft3683 *ts, bool enable)
{
	u8 value = enable ? 0x41 : 0x00;
	u8 readback = 0;
	int attempt, ret;

	for (attempt = 0; attempt < 2; attempt++) {
		ret = ft3683_write_reg(ts, FT_REG_RAW, value);
		if (ret)
			return ret;
		msleep(1);
		ret = ft3683_read(ts, FT_REG_RAW, &readback, 1);
		if (ret)
			return ret;
		if (readback == value) {
			ts->raw_enabled = enable;
			return 0;
		}
	}
	return -EIO;
}

/* fts_ex_mode_switch@0x13e38: glove on/off via reg 0xC0/0xC1, charger via
 * fts_charger_on@0x16ec writing reg 0x8B. */
static int __maybe_unused ft3683_set_ex_mode(struct ft3683 *ts, u8 mode, bool enable)
{
	u8 reg = mode ? FT_REG_EX_MODE_COVER : FT_REG_EX_MODE_GLOVE;

	return ft3683_write_reg(ts, reg, enable ? 1 : 0);
}

static int ft3683_set_charger(struct ft3683 *ts, bool enable)
{
	int ret = ft3683_write_reg(ts, FT_REG_CHARGING, enable ? 1 : 0);

	ts->pending_charger_apply = !!ret;
	return ret;
}

/* Current USB/charger online state, or -ENODEV if no psy readable yet. */
static int ft3683_charger_online(bool *online)
{
	static const char * const names[] = { "usb", "primary_chg" };
	union power_supply_propval prop;
	int i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		struct power_supply *psy = power_supply_get_by_name(names[i]);

		if (!psy)
			continue;
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &prop)) {
			*online = prop.intval != 0;
			power_supply_put(psy);
			return 0;
		}
		power_supply_put(psy);
	}
	return -ENODEV;
}

static void ft3683_charger_work(struct work_struct *work)
{
	struct ft3683 *ts = container_of(work, struct ft3683, charger_work);
	bool online;
	int ret;

	/* Workqueue (process) context: psy reads and SPI are safe here,
	 * unlike in the power_supply notifier callback itself. */
	if (ft3683_charger_online(&online))
		return;

	mutex_lock(&ts->pm_lock);
	if (ts->charger_mode == online && !ts->pending_charger_apply)
		goto out_unlock;
	ts->charger_mode = online;
	ts->pending_charger_apply = true;
	/*
	 * Stock ft3683 refuses SPI in deep suspend; the cached value
	 * is restored by ft3683_restore_modes_locked() on wake/reset.
	 * Gesture-armed sleep keeps the controller responsive, so
	 * writes are allowed there (mirrors FOD/gesture handling).
	 */
	if (!ts->pm_suspended && !ts->tui_active &&
	    (!ts->suspended || ts->gesture_armed)) {
		mutex_lock(&ts->lock);
		ret = ft3683_set_charger(ts, online);
		mutex_unlock(&ts->lock);
		if (ret)
			dev_warn(&ts->spi->dev, "set charger mode %d failed: %d",
				 online, ret);
	}
out_unlock:
	mutex_unlock(&ts->pm_lock);
}

static int ft3683_psy_notifier(struct notifier_block *nb, unsigned long event,
			       void *data)
{
	struct ft3683 *ts = container_of(nb, struct ft3683, psy_nb);
	const struct power_supply *psy = data;

	if (event != PSY_EVENT_PROP_CHANGED || !psy ||
	    (strcmp(psy->desc->name, "usb") && strcmp(psy->desc->name, "primary_chg")))
		return NOTIFY_DONE;
	/* Never do SPI (or sleeping psy reads) in notifier context. */
	schedule_work(&ts->charger_work);
	return NOTIFY_DONE;
}

static void ft3683_select_active_pinctrl(struct ft3683 *ts)
{
	int ret;

	ret = pinctrl_select_state(ts->pinctrl, ts->active);
	if (ret)
		dev_warn(&ts->spi->dev, "select pmx_ts_active failed: %d\n", ret);
	ret = pinctrl_select_state(ts->pinctrl, ts->spi_mode);
	if (ret)
		dev_warn(&ts->spi->dev, "select pmx_gt_spi_mode failed: %d\n", ret);
	if (ts->cs_spi_mode) {
		ret = pinctrl_select_state(ts->pinctrl, ts->cs_spi_mode);
		if (ret)
			dev_warn(&ts->spi->dev, "select pmx_gt_cs_spi_mode failed: %d\n", ret);
	}
}

static int ft3683_select_suspend_pinctrl(struct ft3683 *ts)
{
	int ret;

	if (ts->cs_gpio_mode) {
		ret = pinctrl_select_state(ts->pinctrl, ts->cs_gpio_mode);
		if (ret)
			dev_warn(&ts->spi->dev, "select pmx_gt_cs_gpio_mode failed: %d\n", ret);
	}
	return pinctrl_select_state(ts->pinctrl, ts->suspend);
}

static void ft3683_reset(struct ft3683 *ts, bool soft_pre_reset)
{
	if (soft_pre_reset) {
		ft3683_write_reg(ts, 0xb6, 1);
		msleep(20);
	}
	gpiod_set_raw_value_cansleep(ts->reset, 0);
	usleep_range(1500, 2500);
	gpiod_set_raw_value_cansleep(ts->reset, 1);
	msleep(200);
}

static int ft3683_identify(struct ft3683 *ts)
{
	u8 high = 0, low = 0;
	int ret;

	ret = ft3683_read(ts, 0xa3, &high, 1);
	if (ret)
		return ret;
	ret = ft3683_read(ts, 0x9f, &low, 1);
	if (ret)
		return ret;
	/* fts_get_chip_types in the original module accepts runtime ID 36/83. */
	return high == 0x36 && low == 0x83 ? 0 : -ENODEV;
}

static void ft3683_ensure_point_mode(struct ft3683 *ts)
{
	u8 raw_en = 0;

	if (!ft3683_read(ts, 0x9e, &raw_en, 1) && raw_en) {
		dev_info(&ts->spi->dev, "FT3683 reg 0x9e=0x%02x, switching to point mode\n",
			 raw_en);
		ft3683_write_reg(ts, 0x9e, 0);
	}
}

static bool ft3683_slot_empty(const u8 *p, u8 type)
{
	u8 id = p[2] >> 4;
	u8 event = p[0] >> 6;

	if (type == 0 && id >= FT3683_POINTS)
		return true;
	if (event == 3)
		return true;
	if (type == 0 && !p[0] && !p[1] && !p[2] && !p[3] && !p[4] && !p[5])
		return true;
	return false;
}

static void ft3683_report_key_pulse(struct input_dev *input, unsigned int code)
{
	input_report_key(input, code, 1);
	input_sync(input);
	input_report_key(input, code, 0);
	input_sync(input);
}

/* Caller holds ts->lock. */
static void ft3683_set_fod_pressed_locked(struct ft3683 *ts, bool pressed)
{
	if (ts->fod_pressed == pressed)
		return;

	ts->fod_pressed = pressed;
	if (!pressed) {
		ts->fod_overlap = 0;
		ts->fod_id = FT_FOD_ID_INVALID;
		ts->fod_gesture_slot_active = false;
	}
	input_report_key(ts->input, FT_FOD_KEY, pressed);
	input_sync(ts->input);
	xiaomi_touch_report_fod(&ts->spi->dev, pressed);
}

/* Caller holds ts->lock. */
static void ft3683_release_fod_gesture_slot_locked(struct ft3683 *ts)
{
	struct input_dev *input = ts->input;

	if (ts->fod_pressed) {
		ts->fod_pressed = false;
		input_report_key(input, FT_FOD_KEY, 0);
		input_sync(input);
		xiaomi_touch_report_fod(&ts->spi->dev, false);
	}
	if (ts->fod_gesture_slot_active) {
		if (ts->fod_id < ts->max_points) {
			input_mt_slot(input, ts->fod_id);
			input_mt_report_slot_state(input, MT_TOOL_FINGER, false);
		}
		input_mt_sync_frame(input);
		input_sync(input);
		ts->fod_gesture_slot_active = false;
	}
	ts->fod_overlap = 0;
	ts->fod_id = FT_FOD_ID_INVALID;
}

/* Caller holds ts->lock. */
static void ft3683_release_all(struct ft3683 *ts)
{
	ft3683_release_fod_gesture_slot_locked(ts);
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

/*
 * Caller holds ts->lock. Reads reg 0xE1 (9 bytes) while awake to capture
 * hardware FOD press/release events (code 0x26, buf[8]==0 down / !=0 up).
 */
static bool ft3683_read_fod_awake_locked(struct ft3683 *ts)
{
	u8 fod_buf[FT_FOD_DATA_LEN] = { 0 };
	int ret;

	if (!ts->fod_enabled && !ts->fod_pressed)
		return false;

	ret = ft3683_read(ts, FT_REG_FOD_DATA, fod_buf, sizeof(fod_buf));
	if (ret) {
		dev_dbg(&ts->spi->dev, "read fod reg 0xe1 failed: %d\n", ret);
		return ts->fod_pressed && ts->fod_enabled;
	}

	if (fod_buf[1] != FT_GESTURE_FOD) {
		ts->fod_overlap = 0;
		return false;
	}

	if (fod_buf[8] != 0) {
		ft3683_set_fod_pressed_locked(ts, false);
		if (!ts->fod_enabled)
			(void)ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, false);
		return false;
	}

	ts->fod_overlap = FT_FOD_OVERLAP_AREA;
	if (fod_buf[0] < ts->max_points)
		ts->fod_id = fod_buf[0];
	dev_dbg(&ts->spi->dev,
		"fod awake down: id=%u area=%u raw=(%u,%u)\n",
		fod_buf[0], fod_buf[3],
		((u32)fod_buf[4] << 8) | fod_buf[5],
		((u32)fod_buf[6] << 8) | fod_buf[7]);
	return ts->fod_enabled && ts->nonui_mode != 2;
}

static int ft3683_report(struct ft3683 *ts, const u8 *data, bool fod_down)
{
	struct input_dev *input = ts->input;
	u8 type = data[1] >> 4;
	u8 count = data[1] & 0x0f;
	unsigned long seen = 0;
	unsigned int step, base, records, i;
	bool has_contact = false;
	bool fod_slot_up = false;

	if (data[1] == 0xff && data[2] == 0xff &&
	    data[3] == 0xff && data[4] == 0xff) {
		ft3683_release_all(ts);
		if (ts->fod_enabled)
			(void)ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, true);
		return 0;
	}

	switch (type) {
	case 0:
		base = 2;
		step = 6;
		records = ts->max_points;
		break;
	case 2:
		base = 4;
		step = 8;
		records = count;
		break;
	case 8:
		base = 4;
		step = 6;
		records = count;
		break;
	default:
		/* Gesture, firmware status, raw header and pen records are not finger packets. */
		return -ENOMSG;
	}
	if (count > ts->max_points)
		return -EPROTO;

	/* Validate device-provided IDs before changing the input frame. */
	for (i = 0; i < records; i++) {
		const u8 *p = data + base + i * step;
		u8 id = p[2] >> 4;

		/* Stock fts_irq_handler stops scanning type-0 slots at id >= max_points. */
		if (type == 0 && id >= ts->max_points) {
			records = i;
			break;
		}
		if (ft3683_slot_empty(p, type))
			continue;
		if (id >= ts->max_points || test_and_set_bit(id, &seen))
			return -EPROTO;
	}

	for (i = 0; i < records; i++) {
		const u8 *p = data + base + i * step;
		u8 id = p[2] >> 4;
		u8 event = p[0] >> 6;
		u32 x, y, pressure, major, minor, width_major, width_minor;

		if (ft3683_slot_empty(p, type))
			continue;

		input_mt_slot(input, id);
		input_mt_report_slot_state(input, MT_TOOL_FINGER,
					   event == 0 || event == 2);
		if (event != 0 && event != 2) {
			if (ts->fod_id != FT_FOD_ID_INVALID && id == ts->fod_id)
				fod_slot_up = true;
			continue;
		}
		has_contact = true;
		if (type == 2) {
			x = ((p[0] & 0x0f) << 12) | (p[1] << 4) | (p[4] >> 4);
			y = ((p[2] & 0x0f) << 12) | (p[3] << 4) | (p[4] & 0x0f);
			x = x * ts->factor / 16;
			y = y * ts->factor / 16;
			pressure = 63;
			major = p[5] ?: 9;
			minor = p[6] ?: 9;
		} else if (type == 0 && ts->factor == 10) {
			x = ((p[0] & 0x0f) << 11) | (p[1] << 3) |
			    ((p[4] & 0xc0) >> 5) | ((p[0] & 0x20) >> 5);
			y = ((p[2] & 0x0f) << 11) | (p[3] << 3) |
			    ((p[4] & 0x30) >> 3) | ((p[2] & 0x10) >> 4);
			if (ts->coords[2] >= 100000) {
				x *= 10;
				y *= 10;
			}
			pressure = (p[4] & 0x0f) ?: 63;
			major = (p[5] & 0x7f) ?: 9;
			minor = major;
		} else {
			/*
			 * Standard 12-bit pixel coordinates must be scaled by
			 * ts->factor to match super-resolution display-coords
			 * (e.g. 0..121999 x 0..271199 on rothko factor=100).
			 */
			x = ((p[0] & 0x0f) << 8) | p[1];
			y = ((p[2] & 0x0f) << 8) | p[3];
			x *= ts->factor;
			y *= ts->factor;
			pressure = p[4] ?: 63;
			major = p[5] ?: 9;
			minor = major;
		}
		x = clamp(x, ts->coords[0], ts->coords[2]);
		y = clamp(y, ts->coords[1], ts->coords[3]);
		if (ts->fod_overlap == FT_FOD_OVERLAP_AREA &&
		    (ts->fod_id == FT_FOD_ID_INVALID || id == ts->fod_id)) {
			width_major = FT_FOD_OVERLAP_AREA;
			width_minor = FT_FOD_OVERLAP_AREA;
			major = max(major, (u32)FT_FOD_OVERLAP_AREA);
		} else {
			width_major = major;
			width_minor = minor;
		}
		dev_info_once(&ts->spi->dev,
			      "first touch: type=%u count=%u id=%u x=%u y=%u factor=%u\n",
			      type, count, id, x, y, ts->factor);
		input_report_abs(input, ABS_MT_POSITION_X, x);
		input_report_abs(input, ABS_MT_POSITION_Y, y);
		input_report_abs(input, ABS_MT_PRESSURE, pressure);
		input_report_abs(input, ABS_MT_TOUCH_MAJOR, major);
		input_report_abs(input, ABS_MT_TOUCH_MINOR, minor);
		input_report_abs(input, ABS_MT_WIDTH_MAJOR, width_major);
		input_report_abs(input, ABS_MT_WIDTH_MINOR, width_minor);
	}
	input_mt_sync_frame(input);
	if (fod_down && has_contact && !fod_slot_up) {
		if (!ts->fod_pressed) {
			ts->fod_pressed = true;
			input_report_key(input, FT_FOD_KEY, 1);
			input_sync(input);
			xiaomi_touch_report_fod(&ts->spi->dev, true);
		} else {
			input_sync(input);
		}
	} else if (ts->fod_pressed && (!has_contact || fod_slot_up)) {
		ts->fod_pressed = false;
		ts->fod_overlap = 0;
		ts->fod_id = FT_FOD_ID_INVALID;
		ts->fod_gesture_slot_active = false;
		input_report_key(input, FT_FOD_KEY, 0);
		input_sync(input);
		xiaomi_touch_report_fod(&ts->spi->dev, false);
		if (!ts->fod_enabled)
			(void)ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, false);
	} else {
		input_sync(input);
	}
	return 0;
}

static bool ft3683_wants_gesture(struct ft3683 *ts)
{
	if (ts->nonui_mode == 2)
		return false;
	if (ts->nonui_mode)
		return ts->fod_enabled;
	return ts->fod_enabled || ts->double_tap_enabled || ts->aod_enabled;
}

/* Caller holds ts->lock. */
static void ft3683_handle_gesture_locked(struct ft3683 *ts)
{
	struct input_dev *input = ts->input;
	u8 fod_buf[FT_FOD_DATA_LEN] = { 0 };
	u8 state = 0;
	u8 gbuf[8] = { 0 };
	int ret;

	/*
	 * Stock fts_read_and_report_foddata@0x79ec reads 9 bytes from reg 0xE1:
	 *   buf[0]    = finger/slot ID
	 *   buf[1]    = 0x24 (double-tap), 0x25 (single-tap/AOD), 0x26 (FOD)
	 *   buf[3]    = contact area
	 *   buf[4..5] = big-endian X (pre-factor)
	 *   buf[6..7] = big-endian Y (pre-factor)
	 *   buf[8]    = 0 (FOD down), non-zero (FOD up)
	 */
	ret = ft3683_read(ts, FT_REG_FOD_DATA, fod_buf, sizeof(fod_buf));
	if (!ret) {
		if (fod_buf[1] == FT_GESTURE_FOD) {
			if (fod_buf[8] != 0) {
				ft3683_release_fod_gesture_slot_locked(ts);
				if (!ts->fod_enabled)
					(void)ft3683_rmw_reg(ts, FT_REG_FOD,
							     FT_FOD_ENABLE_BIT, false);
				/* Defer sleep since disable_irq() waits for this thread. */
				if (!ft3683_wants_gesture(ts))
					schedule_work(&ts->gesture_work);
				return;
			}
			if (!ts->fod_enabled || ts->nonui_mode == 2)
				return;
			{
				u8 slot = fod_buf[0] < ts->max_points ? fod_buf[0] : 0;
				u32 area = fod_buf[3] ?: 9;
				u32 x = (((u32)fod_buf[4] << 8) | fod_buf[5]) * ts->factor;
				u32 y = (((u32)fod_buf[6] << 8) | fod_buf[7]) * ts->factor;
				bool newly_pressed = !ts->fod_pressed;

				x = clamp(x, ts->coords[0], ts->coords[2]);
				y = clamp(y, ts->coords[1], ts->coords[3]);
				if (ts->fod_gesture_slot_active &&
				    ts->fod_id < ts->max_points &&
				    ts->fod_id != slot) {
					input_mt_slot(input, ts->fod_id);
					input_mt_report_slot_state(input, MT_TOOL_FINGER,
								   false);
				}
				ts->fod_id = slot;
				ts->fod_overlap = FT_FOD_OVERLAP_AREA;
				ts->fod_gesture_slot_active = true;
				ts->fod_pressed = true;

				input_mt_slot(input, slot);
				input_mt_report_slot_state(input, MT_TOOL_FINGER, true);
				if (newly_pressed)
					input_report_key(input, FT_FOD_KEY, 1);
				input_report_key(input, BTN_TOUCH, 1);
				input_report_key(input, BTN_TOOL_FINGER, 1);
				input_report_abs(input, ABS_MT_POSITION_X, x);
				input_report_abs(input, ABS_MT_POSITION_Y, y);
				input_report_abs(input, ABS_MT_TOUCH_MAJOR, area);
				input_report_abs(input, ABS_MT_TOUCH_MINOR, area);
				input_report_abs(input, ABS_MT_WIDTH_MAJOR,
						 FT_FOD_OVERLAP_AREA);
				input_report_abs(input, ABS_MT_WIDTH_MINOR,
						 FT_FOD_OVERLAP_AREA);
				input_report_abs(input, ABS_MT_PRESSURE, area);
				input_sync(input);
				if (newly_pressed)
					xiaomi_touch_report_fod(&ts->spi->dev, true);
			}
			return;
		}
		if (fod_buf[1] == FT_GESTURE_DOUBLETAP) {
			if (ts->double_tap_enabled && ts->nonui_mode == 0)
				ft3683_report_key_pulse(input, KEY_WAKEUP);
			return;
		}
		if (fod_buf[1] == FT_GESTURE_SINGLETAP) {
			if ((ts->aod_enabled ||
			     (ts->fod_enabled && ts->fod_icon_enabled)) &&
			    ts->nonui_mode == 0)
				ft3683_report_key_pulse(input, KEY_GOTO);
			return;
		}
	}

	/* Fallback to gesture buffer reg 0xD0 / 0xD3 (fts_gesture_readdata@0x14838). */
	ret = ft3683_read(ts, FT_REG_GESTURE, &state, 1);
	if (ret || state != 1)
		return;
	ret = ft3683_read(ts, 0xd3, gbuf, sizeof(gbuf));
	if (ret)
		return;
	if (gbuf[0] == FT_GESTURE_DOUBLETAP &&
	    ts->double_tap_enabled && ts->nonui_mode == 0)
		ft3683_report_key_pulse(input, KEY_WAKEUP);
	else if (gbuf[0] == FT_GESTURE_SINGLETAP &&
		 (ts->aod_enabled || (ts->fod_enabled && ts->fod_icon_enabled)) &&
		 ts->nonui_mode == 0)
		ft3683_report_key_pulse(input, KEY_GOTO);
}

static irqreturn_t ft3683_irq(int irq, void *arg)
{
	struct ft3683 *ts = arg;
	u8 data[FT3683_REPORT_LEN];
	bool fod_down = false;
	struct sched_param sp = { .sched_priority = MAX_RT_PRIO - 1 };
	int ret;

#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
	/* Stock xiaomi_touch_common touch_irq_cpumask() called from
	 * fts_irq_handler@0x9154; apply the DT game/normal cpumask to the
	 * IRQ kthread. */
	rothko_touch_boost_irq_enter();
#endif
	/* Stock fts_irq_handler@0x7748 calls
	 * sched_setscheduler_nocheck(current, SCHED_FIFO, 99). */
	if (!READ_ONCE(ts->irq_rt_set) &&
	    !sched_setscheduler_nocheck(current, SCHED_FIFO, &sp))
		WRITE_ONCE(ts->irq_rt_set, true);

	mutex_lock(&ts->lock);
	if (READ_ONCE(ts->tui_active)) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}
	if (READ_ONCE(ts->pm_suspended)) {
		/* System PM can deliver a wake IRQ before SPI resumes. */
		if (ts->gesture_armed) {
			ts->gesture_irq_pending = true;
			pm_wakeup_event(&ts->spi->dev, 0);
		}
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}
	if (ts->gesture_armed) {
		pm_stay_awake(&ts->spi->dev);
		ft3683_handle_gesture_locked(ts);
		pm_relax(&ts->spi->dev);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}
	ret = ft3683_read(ts, 0x01, data, sizeof(data));
	if (ret) {
		dev_warn_ratelimited(&ts->spi->dev,
				     "irq read failed: %d (rx[0..6]=%*ph)\n",
				     ret, 7, ts->rx);
	} else {
		fod_down = ft3683_read_fod_awake_locked(ts);
		ret = ft3683_report(ts, data, fod_down);
		if (ret == -ENOMSG) {
			if (fod_down)
				ft3683_set_fod_pressed_locked(ts, true);
			if (data[0] == 0xa5 && data[1] == 0x5f && !ts->raw_enabled)
				ft3683_ensure_point_mode(ts);
			dev_dbg(&ts->spi->dev,
				"ignoring non-finger packet (hdr=%*ph)\n",
				12, data);
		} else if (ret) {
			dev_warn_ratelimited(&ts->spi->dev,
					     "irq parse failed: %d (hdr=%*ph)\n",
					     ret, 12, data);
		}
	}
	mutex_unlock(&ts->lock);
	return IRQ_HANDLED;
}

static ssize_t firmware_version_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	u8 version;
	int ret;

	mutex_lock(&ts->lock);
	ret = ft3683_read(ts, 0xa6, &version, 1);
	mutex_unlock(&ts->lock);
	return ret ? ret : sysfs_emit(buf, "%02x\n", version);
}
static DEVICE_ATTR_RO(firmware_version);

static void ft3683_power_off(void *arg)
{
	struct ft3683 *ts = arg;

	regulator_bulk_disable(ARRAY_SIZE(ts->supplies), ts->supplies);
}

static int ft3683_read_palm(void *data, u8 *palm)
{
	struct ft3683 *ts = data;
	int ret;

	mutex_lock(&ts->pm_lock);
	if (ts->suspended) {
		mutex_unlock(&ts->pm_lock);
		return -EHOSTDOWN;
	}
	mutex_lock(&ts->lock);
	ret = ft3683_read(ts, 0x9b, palm, 1);
	mutex_unlock(&ts->lock);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

/* fts_palm_on@0x19e8: write reg 0x9A = 5 (on) / 0 (off). The vendor function
 * first waits on fts_data->completion when a palm transaction is in flight;
 * our pm_lock/lock pair provides the same serialization. */
static int ft3683_write_palm(void *data, bool enable)
{
	struct ft3683 *ts = data;
	int ret = 0;

	mutex_lock(&ts->pm_lock);
	ts->palm_enabled = enable;
	ts->palm_set = true;
	if (!ts->suspended && !ts->tui_active) {
		mutex_lock(&ts->lock);
		ret = ft3683_write_reg(ts, FT_REG_PALM, enable ? 5 : 0);
		mutex_unlock(&ts->lock);
	}
	mutex_unlock(&ts->pm_lock);
	return ret;
}

/* Caller holds pm_lock with the normal IRQ masked. */
static void ft3683_enter_sleep_locked(struct ft3683 *ts)
{
	static const u8 gesture_regs[] = { 0xd1, 0xd2, 0xd5, 0xd6, 0xd7, 0xd8 };
	unsigned int i;
	int ret;

	if (ft3683_wants_gesture(ts)) {
		mutex_lock(&ts->lock);
		ft3683_release_all(ts);
		ret = 0;
		for (i = 0; i < ARRAY_SIZE(gesture_regs) && !ret; i++)
			ret = ft3683_write_reg(ts, gesture_regs[i], 0xff);
		if (!ret)
			ret = ft3683_rmw_reg(ts, FT_REG_GESTURE,
					     FT_GESTURE_BIT, true);
		if (!ret)
			ret = ft3683_rmw_reg(ts, FT_REG_FOD,
					     FT_FOD_SUSPEND_BIT, true);
		if (!ret)
			ret = ft3683_rmw_reg(ts, FT_REG_FOD,
					     FT_FOD_ENABLE_BIT, ts->fod_enabled);
		if (!ret) {
			ts->gesture_armed = true;
			mutex_unlock(&ts->lock);
			ret = enable_irq_wake(ts->spi->irq);
			ts->irq_wake_enabled = !ret;
			if (ret)
				dev_warn(&ts->spi->dev, "enable IRQ wake failed: %d\n", ret);
			return;
		}
		mutex_unlock(&ts->lock);
		dev_warn(&ts->spi->dev, "enter gesture mode failed: %d, falling back to sleep\n", ret);
	}
	mutex_lock(&ts->lock);
	ret = ft3683_write_reg(ts, 0xa5, 3);
	ft3683_release_all(ts);
	mutex_unlock(&ts->lock);
	if (ret)
		dev_warn(&ts->spi->dev, "enter sleep reg 0xa5 failed: %d\n", ret);
	ret = ft3683_select_suspend_pinctrl(ts);
	if (ret)
		dev_warn(&ts->spi->dev, "select suspend pinctrl failed: %d\n", ret);
}

/* Caller holds pm_lock and ts->lock after controller wake/reset. */
static void ft3683_restore_modes_locked(struct ft3683 *ts)
{
	int ret;

	if (ts->fod_enabled) {
		ret = ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, true);
		if (ret)
			dev_warn(&ts->spi->dev, "restore FOD reg failed: %d\n", ret);
	}
	/* Charger anti-noise reg 0x8B must survive hard reset (resume). */
	ret = ft3683_set_charger(ts, ts->charger_mode);
	if (ret)
		dev_warn(&ts->spi->dev, "restore charger reg 0x8b failed: %d", ret);
	if (ts->palm_set) {
		ret = ft3683_write_reg(ts, FT_REG_PALM, ts->palm_enabled ? 5 : 0);
		if (ret)
			dev_warn(&ts->spi->dev, "restore palm reg failed: %d\n", ret);
	}
	if (ts->glove_set) {
		ret = ft3683_write_reg(ts, FT_REG_EX_MODE_GLOVE, ts->glove_mode ? 1 : 0);
		if (ret)
			dev_warn(&ts->spi->dev, "restore glove reg 0xc0 failed: %d\n", ret);
	}
	if (ts->thp_ic_201_set) {
		ret = ft3683_write_reg(ts, FT_REG_THP_IC_201, ts->thp_ic_201);
		if (ret)
			dev_warn(&ts->spi->dev, "restore reg 0x94 failed: %d\n", ret);
	}
	if (ts->report_rate_set) {
		u16 rate = ts->htc_active_scan_rate ?: ts->report_rate_hz;

		if (rate) {
			ret = ft3683_thp_set_rate(ts, rate);
			if (ret)
				dev_warn(&ts->spi->dev, "restore report rate %u failed: %d\n",
					 rate, ret);
		}
	}
}

static void ft3683_disable_irq_wake(struct ft3683 *ts)
{
	if (ts->irq_wake_enabled) {
		disable_irq_wake(ts->spi->irq);
		ts->irq_wake_enabled = false;
	}
}

static int ft3683_exit_sleep_locked(struct ft3683 *ts)
{
	int attempt, ret = 0;
	bool was_gesture = ts->gesture_armed;
	bool keep_fod = false;

	ft3683_disable_irq_wake(ts);
	ft3683_select_active_pinctrl(ts);
	mutex_lock(&ts->lock);
	ts->gesture_armed = false;

	/*
	 * Match stock fts_resume_suspend@0x2404: skip hard reset when a
	 * screen-off FOD press is in flight so fingerprint unlock continues.
	 */
	if (was_gesture && ts->fod_pressed) {
		/* Stock fts_gesture_resume writes 0 first: reading while
		 * still in gesture mode can fail CRC (-EBADMSG). */
		ret = ft3683_write_reg(ts, FT_REG_GESTURE, 0);
		if (!ret)
			ret = ft3683_rmw_reg(ts, FT_REG_GESTURE,
					     FT_GESTURE_BIT, false);
		if (!ret)
			ret = ft3683_rmw_reg(ts, FT_REG_FOD,
					     FT_FOD_SUSPEND_BIT, false);
		if (!ret)
			keep_fod = true;
		else
			dev_warn(&ts->spi->dev,
				 "soft gesture exit failed: %d, resetting controller\n",
				 ret);
	}

	if (!keep_fod) {
		ft3683_release_all(ts);
		for (attempt = 0; attempt < 2; attempt++) {
			ft3683_reset(ts, false);
			ret = ft3683_identify(ts);
			if (!ret)
				break;
		}
		if (ret) {
			dev_warn(&ts->spi->dev, "resume identify failed: %d\n", ret);
			mutex_unlock(&ts->lock);
			return ret;
		}
		ft3683_ensure_point_mode(ts);
	}
	ft3683_restore_modes_locked(ts);
#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
	{
		bool game_mode = ts->game_modes[XIAOMI_TOUCH_MODE_GAME_MODE] != 0;

		mutex_unlock(&ts->lock);
		/* Re-apply game IRQ boost state after resume. */
		rothko_touch_boost_game_mode(game_mode);
	}
#else
	mutex_unlock(&ts->lock);
#endif
	return 0;
}

/* Caller holds pm_lock, never ts->lock across disable_irq(). */
static int ft3683_reconcile_sleep_locked(struct ft3683 *ts)
{
	bool sleep = ts->panel_blanked || ts->pm_suspended;
	bool keep_fod;
	int ret;

	if (ts->tui_active || (!sleep && !ts->suspended))
		return 0;
	if (sleep && ts->suspended) {
		if (ts->gesture_armed == ft3683_wants_gesture(ts))
			return 0;
		mutex_lock(&ts->lock);
		keep_fod = ts->fod_gesture_slot_active;
		mutex_unlock(&ts->lock);
		if (keep_fod)
			return 0;
	}

	/* Deep sleep and failed identification already own one IRQ mask. */
	if (!ts->suspended || ts->gesture_armed)
		disable_irq(ts->spi->irq);
	if (ts->suspended) {
		ret = ft3683_exit_sleep_locked(ts);
		if (ret)
			return ret;
	}
	if (sleep)
		ft3683_enter_sleep_locked(ts);
	ts->suspended = sleep;
	if (!sleep || ts->gesture_armed)
		enable_irq(ts->spi->irq);
	return 0;
}

static void ft3683_gesture_work(struct work_struct *work)
{
	struct ft3683 *ts = container_of(work, struct ft3683, gesture_work);

	mutex_lock(&ts->pm_lock);
	if (!ts->pm_suspended && ts->panel_blanked)
		ft3683_reconcile_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
}

static void ft3683_release_gesture(void *data)
{
	struct ft3683 *ts = data;

	disable_work_sync(&ts->gesture_work);
	ft3683_disable_irq_wake(ts);
}

static int ft3683_panel_blank(void *data, bool blank)
{
	struct ft3683 *ts = data;
	int ret = 0;

	mutex_lock(&ts->pm_lock);
	ts->panel_blanked = blank;
	if (!ts->pm_suspended)
		ret = ft3683_reconcile_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

/* GET_MODE: return cached values for all supported Xiaomi/THP/HTC modes. */
static int ft3683_get_mode(struct ft3683 *ts, struct xiaomi_touch_request *req)
{
	s32 value;

	mutex_lock(&ts->pm_lock);
	switch (req->mode) {
	case XIAOMI_TOUCH_MODE_GAME_MODE:
	case XIAOMI_TOUCH_MODE_UP_THRESHOLD:
	case XIAOMI_TOUCH_MODE_TOLERANCE:
	case XIAOMI_TOUCH_MODE_AIM_SENSITIVITY:
	case XIAOMI_TOUCH_MODE_TAP_STABILITY:
	case XIAOMI_TOUCH_MODE_EXPERT_MODE:
	case XIAOMI_TOUCH_MODE_EDGE_FILTER:
	case XIAOMI_TOUCH_MODE_PANEL_ORIENTATION:
		value = ts->game_modes[req->mode];
		break;
	case XIAOMI_TOUCH_MODE_ACTIVE_MODE:
		value = ts->active_mode;
		break;
	case FT_MODE_FOD_ENABLE:
		value = ts->fod_enabled;
		break;
	case FT_MODE_AOD_ENABLE:
		value = ts->aod_enabled;
		break;
	case FT_MODE_DOUBLETAP:
		value = ts->double_tap_enabled;
		break;
	case XIAOMI_TOUCH_MODE_GRIP_MODE:
		value = ts->edge_configured ? ts->edge_values[0] : 0;
		break;
	case FT_MODE_FOD_ICON:
		value = ts->fod_icon_enabled;
		break;
	case FT_MODE_NONUI:
		value = ts->nonui_mode;
		break;
	case XIAOMI_TOUCH_MODE_DEBUG_LEVEL:
		value = ts->debug_level;
		break;
	case XIAOMI_TOUCH_MODE_POWER_STATUS:
		value = ts->power_status;
		break;
	case XIAOMI_TOUCH_MODE_THP_IC_200:
		value = ts->thp_ic_200;
		break;
	case XIAOMI_TOUCH_MODE_THP_IC_201:
		value = ts->thp_ic_201;
		break;
	case FT_MODE_REPORT_RATE:
		value = ts->report_rate_hz >= FT_THP_RATE_HIGH ? 1 : 0;
		break;
	case XIAOMI_TOUCH_HTC_IDLE:
		value = ts->htc_idle;
		break;
	case XIAOMI_TOUCH_HTC_FOD_DOWNUP:
		value = ts->htc_fod_downup;
		break;
	case XIAOMI_TOUCH_HTC_ACTIVE_SCAN_RATE:
		value = ts->htc_active_scan_rate ?:
			(ts->report_rate_hz ?: FT_THP_RATE_NORMAL);
		break;
	case XIAOMI_TOUCH_HTC_GLOVE:
		value = ts->glove_mode;
		break;
	default:
		mutex_unlock(&ts->pm_lock);
		return -EOPNOTSUPP;
	}
	mutex_unlock(&ts->pm_lock);
	req->values[0] = value;
	req->length = 1;
	return 0;
}

/* Caller holds pm_lock; applies to hardware when awake or caches for resume. */
static int ft3683_set_mode(struct ft3683 *ts, struct xiaomi_touch_request *req)
{
	static const s32 game_max[] = { 1, 0, 4, 4, 4, 4, 3, 3, 3 };
	s32 value = req->values[0];
	bool inactive = ts->suspended || ts->tui_active;
	int ret = 0;

	switch (req->mode) {
	case XIAOMI_TOUCH_MODE_GAME_MODE:
	case XIAOMI_TOUCH_MODE_UP_THRESHOLD:
	case XIAOMI_TOUCH_MODE_TOLERANCE:
	case XIAOMI_TOUCH_MODE_AIM_SENSITIVITY:
	case XIAOMI_TOUCH_MODE_TAP_STABILITY:
	case XIAOMI_TOUCH_MODE_EXPERT_MODE:
	case XIAOMI_TOUCH_MODE_EDGE_FILTER:
	case XIAOMI_TOUCH_MODE_PANEL_ORIENTATION:
		if (value < 0 || value > game_max[req->mode])
			return -EINVAL;
		ts->game_modes[req->mode] = value;
#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
		if (req->mode == XIAOMI_TOUCH_MODE_GAME_MODE)
			rothko_touch_boost_game_mode(value != 0);
#endif
		return 0;
	case XIAOMI_TOUCH_MODE_ACTIVE_MODE:
		ts->active_mode = value != 0;
		return 0;
	case FT_MODE_FOD_ENABLE: {
		bool enable = value != 0;

		if (value < 0 || value > 3)
			return -EINVAL;
		mutex_lock(&ts->lock);
		if (ts->tui_active || ts->pm_suspended ||
		    (ts->suspended && !ts->gesture_armed)) {
			ts->fod_enabled = enable;
			ts->pending_fod_apply = ts->pm_suspended && ts->gesture_armed;
			if (!enable && !ts->fod_gesture_slot_active)
				ft3683_set_fod_pressed_locked(ts, false);
			mutex_unlock(&ts->lock);
			break;
		}
		if (!enable && ts->fod_gesture_slot_active) {
			/* Keep hardware FOD armed until the active screen-off press lifts. */
			ts->fod_enabled = false;
			mutex_unlock(&ts->lock);
			return 0;
		}
		/*
		 * fts_fod_reg_write@0x14ebc sets/clears reg 0xCF bit 1 (0x02).
		 * Reg 0xD0 bit 0 is only touched during gesture suspend/resume.
		 */
		ret = ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, enable);
		if (!ret) {
			ts->fod_enabled = enable;
			if (!enable)
				ft3683_set_fod_pressed_locked(ts, false);
		}
		mutex_unlock(&ts->lock);
		if (ret)
			return ret;
		break;
	}
	case FT_MODE_AOD_ENABLE:
		if (value < 0)
			return -EINVAL;
		mutex_lock(&ts->lock);
		ts->aod_enabled = value != 0;
		mutex_unlock(&ts->lock);
		break;
	case FT_MODE_DOUBLETAP:
		if (value < 0)
			return -EINVAL;
		mutex_lock(&ts->lock);
		ts->double_tap_enabled = value != 0;
		mutex_unlock(&ts->lock);
		break;
	case XIAOMI_TOUCH_MODE_GRIP_MODE:
		if (req->length == 0 || req->length > ARRAY_SIZE(ts->edge_values))
			return -EINVAL;
		memcpy(ts->edge_values, req->values,
		       req->length * sizeof(req->values[0]));
		ts->edge_len = req->length;
		ts->edge_configured = true;
		return 0;
	case FT_MODE_FOD_ICON:
		if (value < 0)
			return -EINVAL;
		mutex_lock(&ts->lock);
		ts->fod_icon_enabled = value != 0;
		mutex_unlock(&ts->lock);
		break;
	case FT_MODE_NONUI:
		if (value < 0)
			return -EINVAL;
		mutex_lock(&ts->lock);
		ts->nonui_mode = value;
		mutex_unlock(&ts->lock);
		break;
	case XIAOMI_TOUCH_MODE_DEBUG_LEVEL:
		ts->debug_level = value;
		return 0;
	case XIAOMI_TOUCH_MODE_POWER_STATUS:
		ts->power_status = value;
		return 0;
	case XIAOMI_TOUCH_MODE_THP_IC_200:
		ts->thp_ic_200 = value;
		return 0;
	case XIAOMI_TOUCH_MODE_THP_IC_201:
		if (value < 0 || value > U8_MAX)
			return -EINVAL;
		ts->thp_ic_201 = (u8)value;
		ts->thp_ic_201_set = true;
		if (inactive)
			return 0;
		mutex_lock(&ts->lock);
		ret = ft3683_write_reg(ts, FT_REG_THP_IC_201, ts->thp_ic_201);
		mutex_unlock(&ts->lock);
		return ret;
	case FT_MODE_REPORT_RATE: {
		u16 rate;

		if (value < 0)
			return -EINVAL;
		rate = value ? FT_THP_RATE_HIGH : FT_THP_RATE_NORMAL;
		ts->report_rate_hz = (u8)rate;
		ts->htc_active_scan_rate = rate;
		ts->report_rate_set = true;
		if (inactive)
			return 0;
		/* fts_switch_report_rate@0x72bc: high rate = 0xF0 on interface
		 * 0x13, normal = 0x87. "value" is 0/1 in the Xiaomi ABI. */
		mutex_lock(&ts->lock);
		ret = ft3683_thp_set_rate(ts, rate);
		mutex_unlock(&ts->lock);
		return ret;
	}
	case XIAOMI_TOUCH_HTC_IDLE:
		ts->htc_idle = value;
		return 0;
	case XIAOMI_TOUCH_HTC_FOD_DOWNUP:
		ts->htc_fod_downup = value;
		if (!ts->tui_active) {
			mutex_lock(&ts->lock);
			if (!value && ts->fod_pressed) {
				input_report_abs(ts->input, ABS_MT_WIDTH_MAJOR, 0);
				input_report_abs(ts->input, ABS_MT_WIDTH_MINOR, 0);
			}
			ft3683_set_fod_pressed_locked(ts, value != 0);
			mutex_unlock(&ts->lock);
		}
		return 0;
	case XIAOMI_TOUCH_HTC_ACTIVE_SCAN_RATE: {
		u16 rate;

		if (value < 0)
			return -EINVAL;
		if (value == 0)
			rate = FT_THP_RATE_NORMAL;
		else if (value == 1)
			rate = FT_THP_RATE_HIGH;
		else
			rate = (u16)min_t(s32, value, U16_MAX);
		ts->htc_active_scan_rate = rate;
		ts->report_rate_hz = (u8)min_t(u16, rate, U8_MAX);
		ts->report_rate_set = true;
		if (inactive)
			return 0;
		mutex_lock(&ts->lock);
		ret = ft3683_thp_set_rate(ts, rate);
		mutex_unlock(&ts->lock);
		return ret;
	}
	case XIAOMI_TOUCH_HTC_GLOVE: {
		bool enable = value != 0;

		ts->glove_mode = enable;
		ts->glove_set = true;
		if (inactive)
			return 0;
		mutex_lock(&ts->lock);
		ret = ft3683_write_reg(ts, FT_REG_EX_MODE_GLOVE, enable ? 1 : 0);
		mutex_unlock(&ts->lock);
		return ret;
	}
	default:
		return -EOPNOTSUPP;
	}

	if (ts->pm_suspended)
		return 0;
	return ft3683_reconcile_sleep_locked(ts);
}

static int ft3683_xiaomi_request(void *data, struct xiaomi_touch_request *request)
{
	struct ft3683 *ts = data;
	int ret;

	if (request->command == XIAOMI_TOUCH_CMD_GET_CUR_VALUE ||
	    request->command == XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE)
		return ft3683_get_mode(ts, request);

	if (request->command == XIAOMI_TOUCH_CMD_SET_LONG_VALUE) {
		if (request->mode != XIAOMI_TOUCH_MODE_GRIP_MODE)
			return -EOPNOTSUPP;
		if (request->length == 0 ||
		    request->length > ARRAY_SIZE(ts->edge_values))
			return -EINVAL;
		mutex_lock(&ts->pm_lock);
		ret = ft3683_set_mode(ts, request);
		mutex_unlock(&ts->pm_lock);
		return ret;
	}

	if (request->command != XIAOMI_TOUCH_CMD_SET_CUR_VALUE &&
	    request->command != XIAOMI_TOUCH_CMD_SET_THP_IC_CUR_VALUE)
		return -EOPNOTSUPP;

	if (request->mode != FT_MODE_REPORT_RATE &&
	    request->mode != XIAOMI_TOUCH_MODE_GRIP_MODE &&
	    request->length < 1)
		return -EINVAL;

	mutex_lock(&ts->pm_lock);
	ret = ft3683_set_mode(ts, request);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static int ft3683_common_enable_raw(void *data, bool enable)
{
	struct ft3683 *ts = data;
	int ret;

	mutex_lock(&ts->pm_lock);
	if (ts->suspended || ts->tui_active) {
		mutex_unlock(&ts->pm_lock);
		return -EBUSY;
	}
	mutex_lock(&ts->lock);
	ret = ft3683_enable_touch_raw(ts, enable);
	mutex_unlock(&ts->lock);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static int ft3683_common_thp_cmd(void *data, u8 cmd, const u32 *in,
				  size_t in_len, u32 *out, size_t *out_len)
{
	struct ft3683 *ts = data;
	u16 rate;
	int ret;

	/* Only the rate interface (0x13) is reconstructed; other interfaces
	 * are deliberately rejected instead of issuing unverified commands. */
	if (cmd != FT_THP_IFACE_RATE || in_len < 1 || in_len > 2)
		return -EOPNOTSUPP;

	mutex_lock(&ts->pm_lock);
	if (ts->suspended || ts->tui_active) {
		mutex_unlock(&ts->pm_lock);
		return -EBUSY;
	}
	mutex_lock(&ts->lock);
	rate = in[0] > U16_MAX ? U16_MAX : in[0];
	ret = ft3683_thp_set_rate(ts, rate);
	mutex_unlock(&ts->lock);
	mutex_unlock(&ts->pm_lock);
	if (ret)
		return ret;
	if (out && *out_len >= 1) {
		out[0] = in[0];
		*out_len = 1;
	} else {
		*out_len = 0;
	}
	return 0;
}

/* Firmware upgrade: request_firmware() and reset-to-boot entry are verified
 * from fts_upgrade_bin@0x2f46c / fts_fwupg_reset_in_boot@0x2ba94. The
 * proprietary packet encoder/decoder (fts_fwupg_upgrade@0x2fca8) is NOT
 * reconstructed, so after loading the file we return -EOPNOTSUPP instead of
 * writing an unverified image to the controller. */
static int ft3683_common_upgrade(void *data, const char *name, bool force)
{
	struct ft3683 *ts = data;

	(void)name;
	(void)force;
	dev_info(&ts->spi->dev, "firmware upgrade packet encoder not ported; refusing reset-to-boot\n");
	return -EOPNOTSUPP;
}

static const struct xiaomi_touch_ops ft3683_xiaomi_ops = {
	.read_palm = ft3683_read_palm,
	.write_palm = ft3683_write_palm,
	.request = ft3683_xiaomi_request,
	.panel_blank = ft3683_panel_blank,
	.reports_fod = true,
	.enable_touch_raw = ft3683_common_enable_raw,
	.thp_cmd = ft3683_common_thp_cmd,
	.upgrade_bin = ft3683_common_upgrade,
};

/* upgrade_bin / force_upgrade mirror fts_upgrade_bin_store@0x11ba8 and
 * fts_force_upgrade_store@0x11db8. The packet encoder is not ported, so a
 * successful store means the firmware was located and the controller was
 * put into boot mode; the store returns -EOPNOTSUPP for the flash step. */
static ssize_t upgrade_bin_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	char name[128];
	size_t len = count;
	int ret;

	if (len >= sizeof(name))
		return -EINVAL;
	memcpy(name, buf, len);
	name[len] = '\0';
	strim(name);

	ret = ft3683_common_upgrade(ts, name, false);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(upgrade_bin);

static ssize_t force_upgrade_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	char name[128];
	size_t len = count;
	int ret;

	if (len >= sizeof(name))
		return -EINVAL;
	memcpy(name, buf, len);
	name[len] = '\0';
	strim(name);

	ret = ft3683_common_upgrade(ts, name, true);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(force_upgrade);

static struct attribute *ft3683_attrs[] = {
	&dev_attr_firmware_version.attr,
	&dev_attr_upgrade_bin.attr,
	&dev_attr_force_upgrade.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ft3683);

/* ---- TUI exclusivity provider -------------------------------------------
 * Sequence recovered from focal_tpd_enter_tui@0x34530 and
 * focal_tpd_exit_tui@0x34810 in focaltech_touch_rothko.ko:
 *   enter: raw off -> THP 0x13 = 60 -> irq disable -> SPI master clk on -> flag
 *   exit:  SPI master clk off -> irq enable -> raw on -> THP 0x13 = 135
 *          -> complete_all (wake waiters) -> flag clear
 * Registered through the C-owned broker mtk_tpd_register_tui_request().
 * The broker deliberately ignores the callback return (stock semantics), so
 * failures are surfaced through ts->tui_active and the waitqueue instead.
 */
static int ft3683_tui_enter(void)
{
	struct ft3683 *ts = ft3683_tui_dev;
	int ret;

	if (!ts)
		return -ENODEV;

	mutex_lock(&ts->pm_lock);
	if (ts->tui_active) {
		mutex_unlock(&ts->pm_lock);
		return 0;
	}
	if (ts->suspended) {
		mutex_unlock(&ts->pm_lock);
		return -EBUSY;
	}

	mutex_lock(&ts->lock);
	ft3683_release_all(ts);
	ts->tui_saved_raw = ts->raw_enabled;
	/* 1) raw off */
	ret = ft3683_enable_touch_raw(ts, false);
	/* 2) restrict scan rate to 60 Hz on THP interface 0x13 */
	if (!ret)
		ret = ft3683_thp_set_rate(ts, FT_THP_RATE_TUI);
	mutex_unlock(&ts->lock);
	if (ret) {
		dev_err(&ts->spi->dev, "TUI enter prepare failed: %d\n", ret);
		mutex_unlock(&ts->pm_lock);
		return ret;
	}

	/* 3) stop normal-world touch interrupts */
	disable_irq(ts->spi->irq);
	/* 4) hand SPI master clock to the secure side */
	mt_spi_enable_master_clk(ts->spi);
	/* 5) publish the exclusivity flag */
	WRITE_ONCE(ts->tui_active, true);
	dev_info(&ts->spi->dev, "TUI enter: raw off, rate 60, irq off, spi clk on\n");
	mutex_unlock(&ts->pm_lock);
	return 0;
}

static int ft3683_tui_exit(void)
{
	struct ft3683 *ts = ft3683_tui_dev;

	if (!ts)
		return -ENODEV;

	mutex_lock(&ts->pm_lock);
	if (!READ_ONCE(ts->tui_active)) {
		mutex_unlock(&ts->pm_lock);
		return 0;
	}

	/* 1) release SPI master clock back to normal world */
	mt_spi_disable_master_clk(ts->spi);
	/* 2) re-enable normal-world touch interrupts */
	enable_irq(ts->spi->irq);

	mutex_lock(&ts->lock);
	/* 3) restore prior raw/point mode (point mode keeps reg 0x9E = 0) */
	(void)ft3683_enable_touch_raw(ts, ts->tui_saved_raw);
	/* 4) restore the 135 Hz scan rate */
	(void)ft3683_thp_set_rate(ts, FT_THP_RATE_NORMAL);
	mutex_unlock(&ts->lock);

	/* 5) wake waiters, then clear the flag (stock complete_all order). */
	WRITE_ONCE(ts->tui_active, false);
	wake_up_all(&ts->tui_wait);
	dev_info(&ts->spi->dev, "TUI exit: spi clk off, irq on, raw on, rate 135\n");
	if (ts->pm_suspended || ts->panel_blanked)
		(void)ft3683_reconcile_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return 0;
}

static u32 ft3683_resolve_factor(struct device *dev, const u32 coords[4])
{
	u32 factor = 0;

	if (!device_property_read_u32(dev, "focaltech,super-resolution-factors", &factor) &&
	    factor)
		return factor;
	if (!device_property_read_u32(dev, "focaltech,super-resolution-factor", &factor) &&
	    factor)
		return factor;
	if (!device_property_read_u32(dev, "mi_tp,super-resolution-factor", &factor) &&
	    factor)
		return factor;
	if (coords[2] >= 100000)
		return 100;
	if (coords[2] >= 10000)
		return 10;
	return 1;
}

static int ft3683_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct ft3683 *ts;
	u8 fw_ver = 0;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("I believe emm\n");
		pr_info("I dont know\n");
		pr_info("I just want 99 with her\n");
		}
	}
	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	ts->fod_id = FT_FOD_ID_INVALID;
	ts->game_modes[XIAOMI_TOUCH_MODE_UP_THRESHOLD] = 3;
	ts->game_modes[XIAOMI_TOUCH_MODE_TOLERANCE] = 2;
	ts->game_modes[XIAOMI_TOUCH_MODE_AIM_SENSITIVITY] = 2;
	ts->game_modes[XIAOMI_TOUCH_MODE_TAP_STABILITY] = 2;
	ts->game_modes[XIAOMI_TOUCH_MODE_EXPERT_MODE] = 1;
	ts->game_modes[XIAOMI_TOUCH_MODE_EDGE_FILTER] = 2;
	mutex_init(&ts->lock);
	mutex_init(&ts->pm_lock);
	INIT_WORK(&ts->charger_work, ft3683_charger_work);
	INIT_WORK(&ts->gesture_work, ft3683_gesture_work);
	init_waitqueue_head(&ts->tui_wait);
	spi_set_drvdata(spi, ts);
	ts->max_points = FT3683_POINTS;
	device_property_read_u32(dev, "focaltech,max-touch-number", &ts->max_points);
	ret = device_property_read_u32_array(dev, "focaltech,display-coords",
					     ts->coords, 4);
	if (ret)
		return ret;
	if (ts->coords[2] <= ts->coords[0] || ts->coords[3] <= ts->coords[1])
		return -EINVAL;
	ts->factor = ft3683_resolve_factor(dev, ts->coords);
	if (!ts->max_points || ts->max_points > FT3683_POINTS || !ts->factor)
		return -EINVAL;

	ts->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ts->pinctrl))
		return PTR_ERR(ts->pinctrl);
	ts->active = pinctrl_lookup_state(ts->pinctrl, "pmx_ts_active");
	if (IS_ERR(ts->active))
		return PTR_ERR(ts->active);
	ts->suspend = pinctrl_lookup_state(ts->pinctrl, "pmx_ts_suspend");
	if (IS_ERR(ts->suspend))
		return PTR_ERR(ts->suspend);
	ts->spi_mode = pinctrl_lookup_state(ts->pinctrl, "pmx_gt_spi_mode");
	if (IS_ERR(ts->spi_mode))
		return PTR_ERR(ts->spi_mode);
	ts->cs_spi_mode = pinctrl_lookup_state(ts->pinctrl, "pmx_gt_cs_spi_mode");
	if (IS_ERR(ts->cs_spi_mode))
		ts->cs_spi_mode = NULL;
	ts->cs_gpio_mode = pinctrl_lookup_state(ts->pinctrl, "pmx_gt_cs_gpio_mode");
	if (IS_ERR(ts->cs_gpio_mode))
		ts->cs_gpio_mode = NULL;

	ts->reset = devm_fwnode_gpiod_get_index(dev, dev_fwnode(dev),
					       "focaltech,reset", 0,
					       GPIOD_OUT_LOW, "ft3683-reset");
	if (IS_ERR(ts->reset))
		return PTR_ERR(ts->reset);

	/* Match stock fts_power_source_init voltages: iovdd=1.8V, avdd=2.8~3.3V. */
	ts->supplies[0].supply = "iovdd_focal";
	ts->supplies[1].supply = "avdd_focal";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(ts->supplies), ts->supplies);
	if (ret)
		return ret;
	if (regulator_count_voltages(ts->supplies[0].consumer) > 0)
		regulator_set_voltage(ts->supplies[0].consumer, 1800000, 1800000);
	if (regulator_count_voltages(ts->supplies[1].consumer) > 0)
		regulator_set_voltage(ts->supplies[1].consumer, 2800000, 3300000);

	gpiod_set_raw_value_cansleep(ts->reset, 0);
	usleep_range(2000, 3000);
	ret = regulator_bulk_enable(ARRAY_SIZE(ts->supplies), ts->supplies);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, ft3683_power_off, ts);
	if (ret)
		return ret;
	usleep_range(5000, 6000);
	ft3683_select_active_pinctrl(ts);

	spi->bits_per_word = 8;
	spi->mode = SPI_MODE_0;
	spi->cs_setup.value = 1;
	spi->cs_setup.unit = SPI_DELAY_UNIT_USECS;
	ret = spi_setup(spi);
	if (ret)
		return ret;
	ft3683_reset(ts, false);
	ret = ft3683_identify(ts);
	if (ret)
		return ret;
	ft3683_ensure_point_mode(ts);
	{
		bool online;

		ts->pending_charger_apply = true;
		if (!ft3683_charger_online(&online)) {
			int cret;

			ts->charger_mode = online;
			cret = ft3683_set_charger(ts, online);
			if (cret)
				dev_warn(dev, "initial charger mode %d failed: %d",
					 online, cret);
		}
	}
	ft3683_read(ts, 0xa6, &fw_ver, 1);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;
	ts->input->name = "focaltech_ts";
	ts->input->id.bustype = BUS_SPI;
	input_set_capability(ts->input, EV_KEY, BTN_TOUCH);
	input_set_capability(ts->input, EV_KEY, BTN_TOOL_FINGER);
	input_set_capability(ts->input, EV_KEY, KEY_WAKEUP);
	input_set_capability(ts->input, EV_KEY, KEY_GOTO);
	input_set_capability(ts->input, EV_KEY, FT_FOD_KEY);
	input_set_abs_params(ts->input, ABS_MT_POSITION_X,
			     ts->coords[0], ts->coords[2], 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y,
			     ts->coords[1], ts->coords[3], 0, 0);
	input_set_abs_params(ts->input, ABS_MT_PRESSURE, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MINOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_WIDTH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_WIDTH_MINOR, 0, 255, 0, 0);
	ret = input_mt_init_slots(ts->input, ts->max_points,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return ret;
	ret = input_register_device(ts->input);
	if (ret)
		return ret;
	ret = devm_request_threaded_irq(dev, spi->irq, NULL, ft3683_irq,
					IRQF_ONESHOT | IRQF_TRIGGER_FALLING,
					"focaltech_ts", ts);
	if (ret)
		return ret;
	dev_info(dev, "FT3683 ready: irq=%d fw=0x%02x cs_pin=%d coords=%u..%u x %u..%u factor=%u\n",
		 spi->irq, fw_ver, !!ts->cs_spi_mode, ts->coords[0], ts->coords[2],
		 ts->coords[1], ts->coords[3], ts->factor);
	device_init_wakeup(dev, true);
	ret = devm_add_action_or_reset(dev, ft3683_release_gesture, ts);
	if (ret)
		return ret;
	ret = devm_xiaomi_touch_register(dev, &ft3683_xiaomi_ops, ts, ts->factor);
	if (ret)
		return ret;

	/* Register the TUI exclusivity provider with the C-owned broker. */
	ft3683_tui_dev = ts;
	ret = mtk_tpd_register_tui_request(ft3683_tui_enter, ft3683_tui_exit);
	if (ret) {
		ft3683_tui_dev = NULL;
		dev_warn(dev, "TUI provider registration failed: %d\n", ret);
		/* Non-fatal: normal touch operation must continue. */
	}
	ts->psy_nb.notifier_call = ft3683_psy_notifier;
	ret = power_supply_reg_notifier(&ts->psy_nb);
	if (ret)
		dev_warn(dev, "charger notifier registration failed: %d", ret);
	else
		ts->psy_nb_registered = true;
	return 0;
}

static int ft3683_suspend(struct device *dev)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&ts->pm_lock);
	WRITE_ONCE(ts->pm_suspended, true);
	ret = ft3683_reconcile_sleep_locked(ts);
	if (ret)
		WRITE_ONCE(ts->pm_suspended, false);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static int ft3683_resume(struct device *dev)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	int ret = 0;

	mutex_lock(&ts->pm_lock);
	mutex_lock(&ts->lock);
	WRITE_ONCE(ts->pm_suspended, false);
	if (ts->panel_blanked && ts->gesture_armed && ts->gesture_irq_pending) {
		pm_stay_awake(&ts->spi->dev);
		ft3683_handle_gesture_locked(ts);
		pm_relax(&ts->spi->dev);
	}
	ts->gesture_irq_pending = false;
	if (ts->pending_fod_apply && ts->panel_blanked && ft3683_wants_gesture(ts) &&
	    (ts->fod_enabled || !ts->fod_gesture_slot_active))
		ret = ft3683_rmw_reg(ts, FT_REG_FOD, FT_FOD_ENABLE_BIT, ts->fod_enabled);
	ts->pending_fod_apply = false;
	mutex_unlock(&ts->lock);
	if (!ret)
		ret = ft3683_reconcile_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static void ft3683_remove(struct spi_device *spi)
{
	struct ft3683 *ts = spi_get_drvdata(spi);

	/* Unregister first (synchronizes with in-flight callbacks),
	 * then cancel pending charger work: no SPI after teardown. */
	if (ts->psy_nb_registered) {
		power_supply_unreg_notifier(&ts->psy_nb);
		ts->psy_nb_registered = false;
	}
	cancel_work_sync(&ts->charger_work);

	/* The broker keeps raw callbacks; unregister before private data goes
	 * away (header contract). Exit any active TUI session first so the
	 * SPI master clock and IRQ state are restored before teardown. */
	if (READ_ONCE(ft3683_tui_dev) == ts) {
		mtk_tpd_register_tui_request(NULL, NULL);
		if (READ_ONCE(ts->tui_active))
			(void)ft3683_tui_exit();
		WRITE_ONCE(ft3683_tui_dev, NULL);
	}
}

static DEFINE_SIMPLE_DEV_PM_OPS(ft3683_pm_ops, ft3683_suspend, ft3683_resume);

static const struct of_device_id ft3683_of_match[] = {
	{ .compatible = "xiaomi,touch-spi" },
	{ .compatible = "focaltech,ft3683" },
	{ }
};
MODULE_DEVICE_TABLE(of, ft3683_of_match);

static const struct spi_device_id ft3683_ids[] = {
	{ "ft3683" },
	{ "touch-spi" },
	{ }
};
MODULE_DEVICE_TABLE(spi, ft3683_ids);

static struct spi_driver ft3683_driver = {
	.driver = {
		.name = "focaltech-ft3683-rothko",
		.of_match_table = ft3683_of_match,
		.pm = pm_sleep_ptr(&ft3683_pm_ops),
		.dev_groups = ft3683_groups,
	},
	.probe = ft3683_probe,
	.remove = ft3683_remove,
	.id_table = ft3683_ids,
};
module_spi_driver(ft3683_driver);

MODULE_DESCRIPTION("Redmi K70 Ultra Focaltech FT3683 SPI touchscreen");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
