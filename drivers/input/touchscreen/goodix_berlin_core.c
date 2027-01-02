// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Goodix GT9916 SPI touch + Xiaomi DT2W/AOD/FOD driver adapted by woaphone.
 */
/*
 * Goodix "Berlin" Touchscreen IC driver
 * Copyright (C) 2020 - 2021 Goodix, Inc.
 * Copyright (C) 2023 Linaro Ltd.
 *
 * Based on goodix_ts_berlin driver.
 *
 * This driver is distinct from goodix.c since hardware interface
 * is different enough to require a new driver.
 * None of the register address or data structure are close enough
 * to the previous generations.
 *
 * Currently the driver only handles Multitouch events with already
 * programmed firmware and "config" for "Revision A/D" Berlin IC.
 *
 * Support is missing for:
 * - ESD Management
 * - Firmware update/flashing
 * - "Config" update/flashing
 * - Stylus Events
 * - Gesture Events
 * - Support for revision B
 */

#include <linux/bitfield.h>
#include <linux/completion.h>
#include <linux/export.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/mtk_tui.h>
#include <linux/mutex.h>
#include <linux/platform_data/spi-mt65xx.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/workqueue.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/sched.h>
#include <linux/sizes.h>
#include <linux/spi/spi.h>
#include <linux/suspend.h>
#include <linux/unaligned.h>

#include "goodix_berlin.h"
#include "rothko/ft3683/xiaomi_touch_common.h"
#include <linux/rothko_hwid.h>

#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
extern void rothko_touch_boost_game_mode(bool game_mode);
extern void rothko_touch_boost_irq_enter(void);
#endif

#define GOODIX_BERLIN_MAX_TOUCH			10

#define GOODIX_BERLIN_NORMAL_RESET_DELAY_MS	100

#define GOODIX_BERLIN_TOUCH_EVENT		BIT(7)
#define GOODIX_BERLIN_REQUEST_EVENT		BIT(6)
#define GOODIX_BERLIN_GESTURE_EVENT		BIT(5)
#define GOODIX_BERLIN_FOD_STATUS		BIT(3)
#define GOODIX_BERLIN_TOUCH_COUNT_MASK		GENMASK(3, 0)
#define GOODIX_BERLIN_PALM_STATUS		BIT(4)

#define GOODIX_BERLIN_REQUEST_CODE_RESET	3

#define GOODIX_BERLIN_POINT_TYPE_MASK		GENMASK(3, 0)
#define GOODIX_BERLIN_POINT_TYPE_STYLUS_HOVER	1
#define GOODIX_BERLIN_POINT_TYPE_STYLUS		3

#define GOODIX_BERLIN_TOUCH_ID_MASK		GENMASK(7, 4)

#define GOODIX_BERLIN_DEV_CONFIRM_VAL		0xAA
#define GOODIX_BERLIN_BOOTOPTION_ADDR		0x10000

#define GOODIX_BERLIN_IC_INFO_MAX_LEN		SZ_1K

#define GOODIX_BERLIN_CHECKSUM_SIZE		sizeof(u16)
#define GOODIX_BERLIN_CMD_SIZE			16
#define GOODIX_BERLIN_CMD_ACK_OK		0x80
#define GOODIX_BERLIN_CMD_PALM			0x70
#define GOODIX_BERLIN_CMD_GLOVE			0x72
#define GOODIX_BERLIN_CMD_SLEEP			0x84
#define GOODIX_BERLIN_CMD_HTC_SCAN		0x90
#define GOODIX_BERLIN_CMD_REPORT_MODE		0x91
#define GOODIX_BERLIN_CMD_REPORT_RATE		0x9d
#define GOODIX_BERLIN_CMD_GESTURE		0xa6
#define GOODIX_BERLIN_CMD_CHARGER		0xaf
#define GOODIX_BERLIN_REPORT_DIRECT		0x81

#define GOODIX_XIAOMI_CMD_SET_MODE		0
#define GOODIX_XIAOMI_CMD_GET_MODE		1
#define GOODIX_XIAOMI_MODE_FOD_ENABLE		10
#define GOODIX_XIAOMI_MODE_AOD_ENABLE		11
#define GOODIX_XIAOMI_MODE_DOUBLETAP		14
#define GOODIX_XIAOMI_MODE_FOD_ICON		16
#define GOODIX_XIAOMI_MODE_NONUI		17
#define GOODIX_XIAOMI_NONUI_NO_GESTURE		2
#define GOODIX_XIAOMI_MODE_REPORT_RATE		202
#define GOODIX_XIAOMI_FOD_KEY			0x152
#define GOODIX_BERLIN_GESTURE_BIT_SINGLE_TAP	BIT(0)
#define GOODIX_BERLIN_GESTURE_BIT_DOUBLE_TAP	BIT(1)
#define GOODIX_BERLIN_GESTURE_BIT_FOD		BIT(2)
#define GOODIX_BERLIN_GESTURE_FOD_DOWN		0x46
#define GOODIX_BERLIN_GESTURE_SINGLE_TAP	0x4c
#define GOODIX_BERLIN_GESTURE_FOD_UP		0x55
#define GOODIX_BERLIN_GESTURE_DOUBLE_TAP	0xcc
#define GOODIX_BERLIN_CMD_GAME_ON		0x17
#define GOODIX_BERLIN_CMD_GAME_OFF		0x18

struct goodix_berlin_fw_version {
	u8 rom_pid[6];
	u8 rom_vid[3];
	u8 rom_vid_reserved;
	u8 patch_pid[8];
	u8 patch_vid[4];
	u8 patch_vid_reserved;
	u8 sensor_id;
	u8 reserved[2];
	__le16 checksum;
};

struct goodix_berlin_ic_info_version {
	u8 info_customer_id;
	u8 info_version_id;
	u8 ic_die_id;
	u8 ic_version_id;
	__le32 config_id;
	u8 config_version;
	u8 frame_data_customer_id;
	u8 frame_data_version_id;
	u8 touch_data_customer_id;
	u8 touch_data_version_id;
	u8 reserved[3];
} __packed;

struct goodix_berlin_ic_info_feature {
	__le16 freqhop_feature;
	__le16 calibration_feature;
	__le16 gesture_feature;
	__le16 side_touch_feature;
	__le16 stylus_feature;
} __packed;

struct goodix_berlin_ic_info_misc {
	__le32 cmd_addr;
	__le16 cmd_max_len;
	__le32 cmd_reply_addr;
	__le16 cmd_reply_len;
	__le32 fw_state_addr;
	__le16 fw_state_len;
	__le32 fw_buffer_addr;
	__le16 fw_buffer_max_len;
	__le32 frame_data_addr;
	__le16 frame_data_head_len;
	__le16 fw_attr_len;
	__le16 fw_log_len;
	u8 pack_max_num;
	u8 pack_compress_version;
	__le16 stylus_struct_len;
	__le16 mutual_struct_len;
	__le16 self_struct_len;
	__le16 noise_struct_len;
	__le32 touch_data_addr;
	__le16 touch_data_head_len;
	__le16 point_struct_len;
	__le16 reserved1;
	__le16 reserved2;
	__le32 mutual_rawdata_addr;
	__le32 mutual_diffdata_addr;
	__le32 mutual_refdata_addr;
	__le32 self_rawdata_addr;
	__le32 self_diffdata_addr;
	__le32 self_refdata_addr;
	__le32 iq_rawdata_addr;
	__le32 iq_refdata_addr;
	__le32 im_rawdata_addr;
	__le16 im_readata_len;
	__le32 noise_rawdata_addr;
	__le16 noise_rawdata_len;
	__le32 stylus_rawdata_addr;
	__le16 stylus_rawdata_len;
	__le32 noise_data_addr;
	__le32 esd_addr;
} __packed;

struct goodix_berlin_touch {
	u8 status;
	u8 reserved;
	__le16 x;
	__le16 y;
	__le16 w;
};
#define GOODIX_BERLIN_TOUCH_SIZE	sizeof(struct goodix_berlin_touch)

struct goodix_berlin_header {
	u8 status;
	u8 reserved1;
	u8 request_type;
	u8 reserved2[3];
	__le16 checksum;
};
#define GOODIX_BERLIN_HEADER_SIZE	sizeof(struct goodix_berlin_header)

struct goodix_berlin_event {
	struct goodix_berlin_header hdr;
	/* The data below is u16/__le16 aligned */
	u8 data[GOODIX_BERLIN_TOUCH_SIZE * GOODIX_BERLIN_MAX_TOUCH +
		GOODIX_BERLIN_CHECKSUM_SIZE];
};

/* Rothko's gesture mailbox has an independent 8-byte checksummed header. */
struct goodix_berlin_gesture {
	u8 status;
	u8 reserved1[3];
	u8 type;
	u8 reserved2;
	__le16 checksum;
	__le16 x;
	__le16 y;
	u8 area;
	u8 reserved3[4];
	u8 slot;
} __packed;

struct goodix_berlin_game {
	u8 enabled;
	u8 up;
	u8 tolerance;
	u8 aim;
	u8 tap;
	u8 edge;
	u8 orientation;
};

static const struct goodix_berlin_game goodix_rothko_game_default = {
	.up = 3,
	.tolerance = 2,
	.aim = 2,
	.tap = 2,
	.edge = 0,
};

struct goodix_berlin_core {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *avdd;
	struct regulator *vddio;
	struct gpio_desc *reset_gpio;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pin_active;
	struct pinctrl_state *pin_suspend;
	struct pinctrl_state *pin_spi_mode;
	struct pinctrl_state *pin_cs_spi_mode;
	struct pinctrl_state *pin_cs_gpio_mode;
	struct touchscreen_properties props;
	struct goodix_berlin_fw_version fw_version;
	struct input_dev *input_dev;
	int irq;
	u32 resolution_factor;
	struct mutex cmd_lock;
	bool system_suspended;
	bool powered_off;
	bool panel_blank;
	bool panel_sleeping;
	s32 nonui_mode;
	bool gesture_armed;
	u8 gesture_mask_armed;
	bool gesture_irq_pending;
	bool gesture_slot_active;
	u8 gesture_slot;
	bool palm_enabled;
	bool fod_enabled;
	bool fod_icon_enabled;
	bool aod_enabled;
	bool double_tap_enabled;
	bool fod_pressed;
	bool report_rate_set;
	u8 report_rate;
	bool game_configured;
	u8 pending_expert;
	struct goodix_berlin_game game;
	u8 game_data[2];
	u8 palm;
	bool active_mode;
	s32 debug_level;
	s32 power_status;
	s32 edge_filter_values[128];
	u16 edge_filter_len;
	bool edge_filter_set;
	s32 htc_idle;
	s32 htc_fod_downup;
	s32 htc_active_scan_rate;
	bool htc_active_scan_rate_set;
	bool glove_enabled;
	bool glove_set;
	bool pending_glove_apply;
	bool charger_mode;
	bool pending_charger_apply;
	struct work_struct charger_work;
	struct notifier_block psy_nb;
	bool psy_nb_registered;
	bool pending_game_apply;
	bool pending_rate_apply;
	bool pending_palm_apply;
	bool irq_rt_set;

	/* Trusted-UI exclusive ownership: mirrors vendor goodix_tui_flag @0x52d4
	 * and the waitqueue head at core+0x820 woken by complete_all(). */
	struct completion tui_done;
	bool tui_active;
	bool tui_irq_disabled;
	bool tui_clk_enabled;
	u8 tui_saved_rate;
	bool tui_saved_rate_set;

	/* Runtime parameters extracted from IC_INFO buffer  */
	u32 cmd_addr;
	u32 touch_data_addr;

	const struct goodix_berlin_ic_data *ic_data;

	struct goodix_berlin_event event;
};

static bool goodix_berlin_checksum_valid(const u8 *data, int size)
{
	u32 cal_checksum = 0;
	u16 r_checksum;
	int i;

	if (size < GOODIX_BERLIN_CHECKSUM_SIZE)
		return false;

	for (i = 0; i < size - GOODIX_BERLIN_CHECKSUM_SIZE; i++)
		cal_checksum += data[i];

	r_checksum = get_unaligned_le16(&data[i]);

	return (u16)cal_checksum == r_checksum;
}

static bool goodix_berlin_is_dummy_data(struct goodix_berlin_core *cd,
					const u8 *data, int size)
{
	int i;

	/*
	 * If the device is missing or doesn't respond the buffer
	 * could be filled with bus default line state, 0x00 or 0xff,
	 * so declare success the first time we encounter neither.
	 */
	for (i = 0; i < size; i++)
		if (data[i] > 0 && data[i] < 0xff)
			return false;

	return true;
}

static int goodix_berlin_dev_confirm(struct goodix_berlin_core *cd)
{
	u8 tx_buf[8], rx_buf[8];
	int retry = 3;
	int error;

	memset(tx_buf, GOODIX_BERLIN_DEV_CONFIRM_VAL, sizeof(tx_buf));
	while (retry--) {
		error = regmap_raw_write(cd->regmap,
					 GOODIX_BERLIN_BOOTOPTION_ADDR,
					 tx_buf, sizeof(tx_buf));
		if (error)
			return error;

		error = regmap_raw_read(cd->regmap,
					GOODIX_BERLIN_BOOTOPTION_ADDR,
					rx_buf, sizeof(rx_buf));
		if (error)
			return error;

		if (!memcmp(tx_buf, rx_buf, sizeof(tx_buf)))
			return 0;

		usleep_range(5000, 5100);
	}

	dev_err(cd->dev, "device confirm failed, rx_buf: %*ph\n",
		(int)sizeof(rx_buf), rx_buf);

	return -EINVAL;
}

static int goodix_berlin_select_active_pinctrl(struct goodix_berlin_core *cd)
{
	int error;

	if (!cd->pinctrl)
		return 0;
	if (cd->pin_active) {
		error = pinctrl_select_state(cd->pinctrl, cd->pin_active);
		if (error)
			return error;
	}
	if (cd->pin_spi_mode) {
		error = pinctrl_select_state(cd->pinctrl, cd->pin_spi_mode);
		if (error)
			return error;
	}
	if (cd->pin_cs_spi_mode)
		return pinctrl_select_state(cd->pinctrl, cd->pin_cs_spi_mode);
	return 0;
}

static void goodix_berlin_select_suspend_pinctrl(struct goodix_berlin_core *cd)
{
	if (!cd->pinctrl)
		return;
	if (cd->pin_cs_gpio_mode)
		pinctrl_select_state(cd->pinctrl, cd->pin_cs_gpio_mode);
	if (cd->pin_suspend)
		pinctrl_select_state(cd->pinctrl, cd->pin_suspend);
}

static int goodix_berlin_power_on(struct goodix_berlin_core *cd)
{
	int error;

	error = goodix_berlin_select_active_pinctrl(cd);
	if (error)
		return error;

	error = regulator_enable(cd->vddio);
	if (error) {
		dev_err(cd->dev, "Failed to enable vddio: %d\n", error);
		return error;
	}

	/* Vendor waits 3ms for VDDIO to settle */
	usleep_range(3000, 3100);

	error = regulator_enable(cd->avdd);
	if (error) {
		dev_err(cd->dev, "Failed to enable avdd: %d\n", error);
		goto err_vddio_disable;
	}

	/* Vendor waits 15ms for AVDD to settle */
	usleep_range(15000, 15100);

	gpiod_set_value_cansleep(cd->reset_gpio, 0);

	/* Vendor waits 4ms for Firmware to initialize */
	if (device_is_compatible(cd->dev, "xiaomi,touch-spi"))
		msleep(GOODIX_BERLIN_NORMAL_RESET_DELAY_MS);
	else
		usleep_range(4000, 4100);

	error = goodix_berlin_dev_confirm(cd);
	if (error)
		goto err_dev_reset;

	/* Vendor waits 100ms for Firmware to fully boot */
	if (!device_is_compatible(cd->dev, "xiaomi,touch-spi"))
		msleep(GOODIX_BERLIN_NORMAL_RESET_DELAY_MS);

	return 0;

err_dev_reset:
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	regulator_disable(cd->avdd);
err_vddio_disable:
	regulator_disable(cd->vddio);
	return error;
}

static void goodix_berlin_power_off(struct goodix_berlin_core *cd)
{
	goodix_berlin_select_suspend_pinctrl(cd);
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	regulator_disable(cd->avdd);
	regulator_disable(cd->vddio);
}

static int goodix_berlin_read_version(struct goodix_berlin_core *cd)
{
	int error;

	error = regmap_raw_read(cd->regmap, cd->ic_data->fw_version_info_addr,
				&cd->fw_version, sizeof(cd->fw_version));
	if (error) {
		dev_err(cd->dev, "error reading fw version, %d\n", error);
		return error;
	}

	if (!goodix_berlin_checksum_valid((u8 *)&cd->fw_version,
					  sizeof(cd->fw_version))) {
		dev_err(cd->dev, "invalid fw version: checksum error\n");
		return -EINVAL;
	}

	return 0;
}

/* Only extract necessary data for runtime */
static int goodix_berlin_parse_ic_info(struct goodix_berlin_core *cd,
				       const u8 *data, u16 length)
{
	struct goodix_berlin_ic_info_misc *misc;
	unsigned int offset = 0;

	offset += sizeof(__le16); /* length */
	offset += sizeof(struct goodix_berlin_ic_info_version);
	offset += sizeof(struct goodix_berlin_ic_info_feature);

	/* IC_INFO Parameters, variable width structure */
	offset += 4 * sizeof(u8); /* drv_num, sen_num, button_num, force_num */
	if (offset >= length)
		goto invalid_offset;

#define ADVANCE_LE16_PARAMS()				\
	do {						\
		u8 param_num = data[offset++];		\
		offset += param_num * sizeof(__le16);	\
		if (offset >= length)			\
			goto invalid_offset;		\
	} while (0)
	ADVANCE_LE16_PARAMS(); /* active_scan_rate_num */
	ADVANCE_LE16_PARAMS(); /* mutual_freq_num*/
	ADVANCE_LE16_PARAMS(); /* self_tx_freq_num */
	ADVANCE_LE16_PARAMS(); /* self_rx_freq_num */
	ADVANCE_LE16_PARAMS(); /* stylus_freq_num */
#undef ADVANCE_LE16_PARAMS

	misc = (struct goodix_berlin_ic_info_misc *)&data[offset];
	cd->cmd_addr = le32_to_cpu(misc->cmd_addr);
	cd->touch_data_addr = le32_to_cpu(misc->touch_data_addr);

	return 0;

invalid_offset:
	dev_err(cd->dev, "ic_info length is invalid (offset %d length %d)\n",
		offset, length);
	return -EINVAL;
}

static int goodix_berlin_get_ic_info(struct goodix_berlin_core *cd)
{
	u8 *afe_data __free(kfree) = NULL;
	__le16 length_raw;
	u16 length;
	int error;

	afe_data = kzalloc(GOODIX_BERLIN_IC_INFO_MAX_LEN, GFP_KERNEL);
	if (!afe_data)
		return -ENOMEM;

	error = regmap_raw_read(cd->regmap, cd->ic_data->ic_info_addr,
				&length_raw, sizeof(length_raw));
	if (error) {
		dev_err(cd->dev, "failed get ic info length, %d\n", error);
		return error;
	}

	length = le16_to_cpu(length_raw);
	if (length >= GOODIX_BERLIN_IC_INFO_MAX_LEN) {
		dev_err(cd->dev, "invalid ic info length %d\n", length);
		return -EINVAL;
	}

	error = regmap_raw_read(cd->regmap, cd->ic_data->ic_info_addr, afe_data,
				length);
	if (error) {
		dev_err(cd->dev, "failed get ic info data, %d\n", error);
		return error;
	}

	/* check whether the data is valid (ex. bus default values) */
	if (goodix_berlin_is_dummy_data(cd, afe_data, length)) {
		dev_err(cd->dev, "fw info data invalid\n");
		return -EINVAL;
	}

	if (!goodix_berlin_checksum_valid(afe_data, length)) {
		dev_err(cd->dev, "fw info checksum error\n");
		return -EINVAL;
	}

	error = goodix_berlin_parse_ic_info(cd, afe_data, length);
	if (error)
		return error;

	/* check some key info */
	if (!cd->touch_data_addr) {
		dev_err(cd->dev, "touch_data_addr is null\n");
		return -EINVAL;
	}

	return 0;
}

static int goodix_berlin_get_remaining_contacts(struct goodix_berlin_core *cd,
						int n)
{
	size_t offset = 2 * GOODIX_BERLIN_TOUCH_SIZE +
				GOODIX_BERLIN_CHECKSUM_SIZE;
	u32 addr = cd->touch_data_addr + GOODIX_BERLIN_HEADER_SIZE + offset;
	int error;

	error = regmap_raw_read(cd->regmap, addr,
				&cd->event.data[offset],
				(n - 2) * GOODIX_BERLIN_TOUCH_SIZE);
	if (error) {
		dev_err_ratelimited(cd->dev, "failed to get touch data, %d\n",
				    error);
		return error;
	}

	return 0;
}

static int goodix_berlin_send_cmd_buf(struct goodix_berlin_core *cd,
				      u8 command, u8 len,
				      const u8 *payload, size_t payload_len)
{
	u8 cmd[GOODIX_BERLIN_CMD_SIZE] = { 0 };
	u8 reply[GOODIX_BERLIN_CMD_SIZE];
	u16 sum = 0;
	int error, attempt, poll;
	size_t i;

	if (len < 4 || len + 2 > sizeof(cmd) || 4 + payload_len > len)
		return -EINVAL;

	cmd[2] = len;
	cmd[3] = command;
	if (payload && payload_len)
		memcpy(cmd + 4, payload, payload_len);
	for (i = 2; i < len; i++)
		sum += cmd[i];
	put_unaligned_le16(sum, cmd + len);

	for (attempt = 0; attempt < 6; attempt++) {
		error = regmap_raw_write(cd->regmap, cd->cmd_addr, cmd, sizeof(cmd));
		if (error)
			return error;

		for (poll = 0; poll < 6; poll++) {
			error = regmap_raw_read(cd->regmap, cd->cmd_addr, reply, sizeof(reply));
			if (error)
				return error;

			switch (reply[1]) {
			case GOODIX_BERLIN_CMD_ACK_OK:
				usleep_range(4000, 4100);
				return 0;
			case 0:
			case 2:
				usleep_range(1000, 1100);
				continue;
			case 3:
				usleep_range(10000, 11000);
				break;
			}
			usleep_range(1000, 1100);
			break;
		}
	}

	dev_err(cd->dev, "report command %#x not acknowledged: %#x\n", command, reply[1]);
	return -ETIMEDOUT;
}

static int goodix_berlin_send_command(struct goodix_berlin_core *cd,
				     u8 command, u8 len, u8 arg, u8 arg2)
{
	u8 payload[2] = { arg, arg2 };
	size_t plen = len > 4 ? min_t(size_t, len - 4, sizeof(payload)) : 0;

	return goodix_berlin_send_cmd_buf(cd, command, len, payload, plen);
}

static int goodix_berlin_send_report_command(struct goodix_berlin_core *cd,
					     u8 command, u8 arg)
{
	u8 len = (command == GOODIX_BERLIN_CMD_PALM) ? 6 : 5;

	return goodix_berlin_send_command(cd, command, len, arg, 0);
}

static int goodix_berlin_send_charger(struct goodix_berlin_core *cd, bool enable)
{
	u8 arg = enable ? 1 : 0;

	return goodix_berlin_send_cmd_buf(cd, GOODIX_BERLIN_CMD_CHARGER, 5, &arg, 1);
}

static int goodix_berlin_send_glove(struct goodix_berlin_core *cd, bool enable)
{
	u8 payload[5] = { enable ? 1 : 0, 0, 0, 0, 0 };

	return goodix_berlin_send_cmd_buf(cd, GOODIX_BERLIN_CMD_GLOVE, 9, payload, sizeof(payload));
}

static u8 goodix_berlin_map_scan_rate(s32 value)
{
	if (value >= 0 && value <= 4)
		return (u8)value;
	switch (value) {
	case 60:	return 3;
	case 120:	return 2;
	case 180:	return 1;
	case 240:	return 4;
	default:	return 0;
	}
}

static int goodix_berlin_send_game(struct goodix_berlin_core *cd,
				  bool enable, const u8 data[2])
{
	return goodix_berlin_send_command(cd, enable ? GOODIX_BERLIN_CMD_GAME_ON :
					  GOODIX_BERLIN_CMD_GAME_OFF,
					  6, data[0], data[1]);
}

static int goodix_berlin_restore_reporting(struct goodix_berlin_core *cd)
{
	int error;

	if (!device_is_compatible(cd->dev, "xiaomi,touch-spi"))
		return 0;

	/* The board firmware defaults to HTC raw frames; evdev needs contacts. */
	if (!cd->cmd_addr)
		return dev_err_probe(cd->dev, -EINVAL, "missing command mailbox\n");

	error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_HTC_SCAN, 0);
	if (error)
		return error;

	error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_REPORT_MODE,
						  GOODIX_BERLIN_REPORT_DIRECT);
	if (error)
		return error;

	if (cd->report_rate_set) {
		error = goodix_berlin_send_report_command(cd,
							 GOODIX_BERLIN_CMD_REPORT_RATE,
							 cd->report_rate);
		if (error)
			dev_warn(cd->dev, "failed to restore report rate: %d\n", error);
		else
			cd->pending_rate_apply = false;
	}

	if (cd->game_configured) {
		bool hw_enable = device_is_compatible(cd->dev, "xiaomi,touch-spi") ?
				 true : cd->game.enabled;

		/*
		 * Always keep GT9916 Direct Mode on 0x17 (GAME_ON) with non-portrait
		 * orientation when edge suppression is off; 0x18 (GAME_OFF) re-enables
		 * the firmware's hardcoded portrait bottom-corner hold (y >= 2382),
		 * delaying normal taps by ~90ms and emitting 7ms pulses on release.
		 */
		error = goodix_berlin_send_game(cd, hw_enable, cd->game_data);
		if (error)
			dev_warn(cd->dev, "failed to restore game settings: %d\n", error);
		else
			cd->pending_game_apply = false;
	} else if (device_is_compatible(cd->dev, "xiaomi,touch-spi")) {
		/*
		 * Verified on rothko GT9916K (N12HTC cfg 0x6653f916): 0x17 with
		 * orient=3 (0x80) and edge=0 eliminates the portrait bottom-corner
		 * hold zone (x <= 152 || x >= 1068, y >= 2382) without rotating or
		 * shifting coordinates (16/16 full-duration taps on IME backspace/enter).
		 */
		const u8 direct_corner_free[2] = {
			goodix_rothko_game_default.up |
				(goodix_rothko_game_default.tolerance << 3) | 0x80,
			goodix_rothko_game_default.tap |
				(goodix_rothko_game_default.aim << 3),
		};

		error = goodix_berlin_send_game(cd, true, direct_corner_free);
		if (error)
			dev_warn(cd->dev, "failed to apply direct-mode corner bypass: %d\n",
				 error);
	}

	if (cd->glove_set) {
		error = goodix_berlin_send_glove(cd, cd->glove_enabled);
		if (error)
			dev_warn(cd->dev, "failed to restore glove mode: %d\n", error);
		else
			cd->pending_glove_apply = false;
	}

	error = goodix_berlin_send_charger(cd, cd->charger_mode);
	cd->pending_charger_apply = !!error;
	if (error)
		dev_warn(cd->dev, "failed to restore charger mode: %d\n", error);

	return 0;
}

/*
 * Trusted-UI (TUI) exclusive touch ownership.
 *
 * Vendor reference: goodix_core_rothko.ko (Android16 / Android15 forensics).
 *   goodix_tpd_enter_tui @ 0x33ec0:
 *     0x33f14 goodix_htc_enable(0)                - HTC scan/report gate off
 *     0x33f18 goodix_htc_set_active_scan_rate(60)  - 60 Hz scan rate
 *     0x33f40 goodix_ts_report_finger(..., 0)      - clear slots / release fingers
 *     0x33f6c brl_irq_enbale(spi, 0)               - IRQ gate off
 *     0x33f78 mt_spi_enable_master_clk(spi)        - secure SPI clock on
 *     0x33f84 goodix_tui_flag = 1                  - publish ownership flag
 *   goodix_tpd_exit_tui @ 0x34154:
 *     0x341ac mt_spi_disable_master_clk(spi)       - secure SPI clock off
 *     0x341d4 / 0x341fc brl_irq_enbale(spi, 0/1)   - IRQ gate re-sync
 *     0x34200 goodix_htc_enable(1)                 - HTC/report gate on
 *     0x34208 goodix_htc_set_active_scan_rate(135) - 135 Hz restored
 *     0x3422c complete_all(core+0x820)             - wake waiters
 *     0x34234 goodix_tui_flag = 0                  - ownership released
 *
 * The two indirect "blr x8" callbacks (struct offset +48, called with
 * (spi, 0) on enter and (spi, 0) then (spi, 1) on exit) are INFERRED to be
 * brl_irq_enbale(): the CFI type hash checked just before each call is
 * 0x8b2f27b8 (bytes b8 27 2f 8b stored at brl_irq_enbale-4, address 0x54f0),
 * and that function calls disable_irq_nosync() for arg 0 and enable_irq()
 * for arg 1. The vendor's two exit calls are its refcounted wrapper being
 * driven to 0 then back to 1; our net action is one enable_irq(). This is a
 * high-confidence inference, NOT an objdump-resolved symbol name. Hardware
 * check: during a TUI session confirm /sys/.../irq_info reports the touch
 * IRQ masked, and that it is live again immediately after TUI exit.
 *
 * This GKI core has no vendor HTC helper: it drives HTC/report mode and the
 * rate through goodix_berlin_send_report_command(). The Xiaomi rate command
 * is a 0/1 selector (0 = normal ~60 Hz, 1 = high ~135 Hz), so the vendor's
 * 60/135 Hz values map to 0/1 and the previously configured rate is saved
 * and restored. The exact Hz mapping needs real-hardware confirmation.
 */
static DEFINE_MUTEX(goodix_berlin_tui_lock);
static struct goodix_berlin_core *goodix_berlin_tui_core;

static struct goodix_berlin_core *goodix_berlin_tui_get(void)
{
	struct goodix_berlin_core *cd;

	mutex_lock(&goodix_berlin_tui_lock);
	cd = goodix_berlin_tui_core;
	mutex_unlock(&goodix_berlin_tui_lock);
	return cd;
}

static void goodix_berlin_tui_put(void *data)
{
	struct goodix_berlin_core *cd = data;
	bool was_provider;

	mutex_lock(&goodix_berlin_tui_lock);
	was_provider = goodix_berlin_tui_core == cd;
	if (was_provider)
		goodix_berlin_tui_core = NULL;
	mutex_unlock(&goodix_berlin_tui_lock);

	/* Broker contract: unregister before our private data goes away. Only
	 * do so if we were the registered provider, so we do not clear another
	 * provider that replaced us in the broker's single-slot table. */
	if (was_provider)
		mtk_tpd_register_tui_request(NULL, NULL);
}

static struct spi_device *goodix_berlin_tui_spi(struct goodix_berlin_core *cd)
{
	if (!IS_ENABLED(CONFIG_SPI_MT65XX) || !cd->dev ||
	    cd->dev->bus != &spi_bus_type)
		return NULL;
	return to_spi_device(cd->dev);
}

/* Vendor goodix_ts_report_finger(cd, buf, 0): drop every reported finger. */
static void goodix_berlin_tui_release_slots(struct goodix_berlin_core *cd)
{
	int i;

	if (!cd->input_dev)
		return;
	for (i = 0; i < GOODIX_BERLIN_MAX_TOUCH; i++) {
		input_mt_slot(cd->input_dev, i);
		input_mt_report_slot_state(cd->input_dev, MT_TOOL_FINGER, false);
	}
	input_mt_sync_frame(cd->input_dev);
	input_sync(cd->input_dev);
	if (cd->touch_data_addr)
		regmap_write(cd->regmap, cd->touch_data_addr, 0);
	WRITE_ONCE(cd->palm, 0);
}

/*
 * Common restore path for TUI exit and for rolling back a partially failed
 * enter. Called with cd->cmd_lock held. Returns the first command error but
 * always completes the recovery sequence (clock, IRQ, flag, waiters).
 */
static int goodix_berlin_tui_restore_hw(struct goodix_berlin_core *cd,
					bool wake_waiters)
{
	struct spi_device *spi = goodix_berlin_tui_spi(cd);
	int error = 0, ret;

	/* Vendor 0x341ac: release the secure SPI master clock first. */
	if (spi && cd->tui_clk_enabled) {
		mt_spi_disable_master_clk(spi);
		cd->tui_clk_enabled = false;
	}

	/*
	 * Vendor 0x341d4/0x341fc: the refcounted IRQ wrapper is driven to 0
	 * then back to 1; the net effect is making the line live again after
	 * the enter-time gate. Re-enable unconditionally: the threaded handler
	 * already drops events while system_suspended/powered_off, so this is
	 * safe even if the TUI session straddles a system suspend.
	 */
	if (cd->tui_irq_disabled) {
		enable_irq(cd->irq);
		cd->tui_irq_disabled = false;
	}

	/* Vendor 0x34200/0x34208: HTC + reporting/rate restore. */
	if (cd->cmd_addr) {
		ret = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_HTC_SCAN, 0);
		if (ret && !error)
			error = ret;
		ret = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_REPORT_MODE,
					GOODIX_BERLIN_REPORT_DIRECT);
		if (ret && !error)
			error = ret;
		/* Do not perturb the firmware default on a failed enter. */
		if (cd->tui_active || cd->tui_saved_rate_set) {
			ret = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_REPORT_RATE,
					cd->tui_saved_rate_set ?
					cd->tui_saved_rate : 0);
			if (ret && !error)
				error = ret;
		}
	}
	cd->report_rate = cd->tui_saved_rate;
	cd->report_rate_set = cd->tui_saved_rate_set;

	/* Vendor 0x3422c complete_all(); 0x34234 goodix_tui_flag = 0. */
	if (wake_waiters)
		complete_all(&cd->tui_done);
	WRITE_ONCE(cd->tui_active, false);
	return error;
}

static int goodix_berlin_tui_enter(void)
{
	struct goodix_berlin_core *cd = goodix_berlin_tui_get();
	struct spi_device *spi;
	int error = -ENODEV;

	if (!cd)
		return -ENODEV;

	mutex_lock(&cd->cmd_lock);
	if (cd->tui_active || cd->system_suspended || cd->powered_off ||
	    cd->panel_sleeping || !cd->cmd_addr) {
		error = -EBUSY;
		goto unlock;
	}

	/* A fresh wait generation; exit (or a failed enter) completes it. */
	reinit_completion(&cd->tui_done);
	cd->tui_saved_rate = cd->report_rate;
	cd->tui_saved_rate_set = cd->report_rate_set;

	/* Vendor 0x33f14: goodix_htc_enable(0). Nothing changed on failure. */
	error = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_HTC_SCAN, 0);
	if (error) {
		complete_all(&cd->tui_done);
		goto unlock;
	}
	error = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_REPORT_MODE,
					GOODIX_BERLIN_REPORT_DIRECT);
	if (error)
		goto restore;

	/* Vendor 0x33f18: active scan rate 60 -> 0x9D index 3. */
	error = goodix_berlin_send_report_command(cd,
					GOODIX_BERLIN_CMD_REPORT_RATE,
					goodix_berlin_map_scan_rate(60));
	if (error)
		goto restore;

	/* Vendor 0x33f40: clear touches, release fingers to Android. */
	goodix_berlin_tui_release_slots(cd);

	/* Vendor 0x33f6c: brl_irq_enbale(spi, 0) -> mask the touch IRQ. */
	disable_irq_nosync(cd->irq);
	cd->tui_irq_disabled = true;

	/* Vendor 0x33f78: mt_spi_enable_master_clk(spi). */
	spi = goodix_berlin_tui_spi(cd);
	if (spi) {
		mt_spi_enable_master_clk(spi);
		cd->tui_clk_enabled = true;
	}

	/* Vendor 0x33f84: goodix_tui_flag = 1 (publish last). */
	WRITE_ONCE(cd->tui_active, true);
	error = 0;
	goto unlock;

restore:
	/* Roll back every step above, including waiter wakeup. */
	goodix_berlin_tui_restore_hw(cd, true);
unlock:
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static int goodix_berlin_tui_exit(void)
{
	struct goodix_berlin_core *cd = goodix_berlin_tui_get();
	int error;

	if (!cd)
		return -ENODEV;

	mutex_lock(&cd->cmd_lock);
	if (!cd->tui_active) {
		mutex_unlock(&cd->cmd_lock);
		return 0;
	}
	error = goodix_berlin_tui_restore_hw(cd, true);
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static bool goodix_berlin_report_state(struct goodix_berlin_core *cd, int n,
				       bool report_major)
{
	struct goodix_berlin_touch *touch_data =
			(struct goodix_berlin_touch *)cd->event.data;
	struct goodix_berlin_touch *t;
	bool has_contact = false;
	int i;
	u8 type, id;

	for (i = 0; i < n; i++) {
		t = &touch_data[i];

		if (report_major) {
			type = FIELD_GET(GOODIX_BERLIN_POINT_TYPE_MASK, t->status);
			if (type == GOODIX_BERLIN_POINT_TYPE_STYLUS ||
			    type == GOODIX_BERLIN_POINT_TYPE_STYLUS_HOVER) {
				dev_warn_once(cd->dev, "Stylus event type not handled\n");
				continue;
			}
		}

		id = FIELD_GET(GOODIX_BERLIN_TOUCH_ID_MASK, t->status);
		if (id >= GOODIX_BERLIN_MAX_TOUCH) {
			dev_warn_ratelimited(cd->dev, "invalid finger id %d\n", id);
			continue;
		}

		input_mt_slot(cd->input_dev, id);
		input_mt_report_slot_state(cd->input_dev, MT_TOOL_FINGER, true);

		{
			u32 x = (u32)__le16_to_cpu(t->x) * cd->resolution_factor;
			u32 y = (u32)__le16_to_cpu(t->y) * cd->resolution_factor;

			if (cd->props.max_x && x > cd->props.max_x)
				x = cd->props.max_x;
			if (cd->props.max_y && y > cd->props.max_y)
				y = cd->props.max_y;
			touchscreen_report_pos(cd->input_dev, &cd->props, x, y, true);
		}
		/* Rothko direct mode does not supply a 0..255 touch major. */
		if (report_major)
			input_report_abs(cd->input_dev, ABS_MT_TOUCH_MAJOR,
					 __le16_to_cpu(t->w));
		has_contact = true;
	}

	input_mt_sync_frame(cd->input_dev);
	return has_contact;
}

/* Serialize physical FOD edges, mode changes and power-down with cmd_lock. */
static void goodix_berlin_set_fod_pressed(struct goodix_berlin_core *cd, bool pressed)
{
	if (cd->fod_pressed == pressed)
		return;

	cd->fod_pressed = pressed;
	input_report_key(cd->input_dev, GOODIX_XIAOMI_FOD_KEY, pressed);
	input_sync(cd->input_dev);
	if (IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO))
		xiaomi_touch_report_fod(cd->dev, pressed);
}

static u8 goodix_berlin_wants_gesture_mask(struct goodix_berlin_core *cd)
{
	u8 mask = 0;

	/* Match stock xiaomi_get_gesture_type_common + brl_gesture mapping. */
	if (!cd->panel_blank || cd->nonui_mode == GOODIX_XIAOMI_NONUI_NO_GESTURE)
		return 0;

	if (cd->fod_enabled)
		mask |= GOODIX_BERLIN_GESTURE_BIT_FOD;
	if (cd->nonui_mode == 0) {
		if (cd->double_tap_enabled)
			mask |= GOODIX_BERLIN_GESTURE_BIT_DOUBLE_TAP;
		if (cd->aod_enabled || (cd->fod_enabled && cd->fod_icon_enabled))
			mask |= GOODIX_BERLIN_GESTURE_BIT_SINGLE_TAP;
	}
	return mask;
}

static int goodix_berlin_update_gesture(struct goodix_berlin_core *cd);
static int goodix_berlin_panel_blank(void *data, bool blank);

static int goodix_berlin_read_palm(void *data, u8 *palm)
{
	struct goodix_berlin_core *cd = data;

	*palm = READ_ONCE(cd->palm);
	return 0;
}

static bool goodix_berlin_is_inactive(const struct goodix_berlin_core *cd)
{
	return cd->system_suspended || cd->powered_off || cd->gesture_armed ||
	       cd->panel_sleeping || cd->tui_active;
}

static void goodix_berlin_apply_pending_modes(struct goodix_berlin_core *cd)
{
	int error;

	if (goodix_berlin_is_inactive(cd) || !cd->cmd_addr)
		return;

	if (cd->pending_rate_apply && cd->report_rate_set) {
		error = goodix_berlin_send_report_command(cd,
							 GOODIX_BERLIN_CMD_REPORT_RATE,
							 cd->report_rate);
		if (error)
			dev_warn(cd->dev, "failed to apply deferred report rate: %d\n", error);
		else
			cd->pending_rate_apply = false;
	}
	if (cd->pending_game_apply && cd->game_configured) {
		bool hw_enable = device_is_compatible(cd->dev, "xiaomi,touch-spi") ?
				 true : cd->game.enabled;

		error = goodix_berlin_send_game(cd, hw_enable, cd->game_data);
		if (error)
			dev_warn(cd->dev, "failed to apply deferred game settings: %d\n", error);
		else
			cd->pending_game_apply = false;
	}
	if (cd->pending_palm_apply) {
		error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_PALM,
							 cd->palm_enabled);
		if (error)
			dev_warn(cd->dev, "failed to apply deferred palm mode: %d\n", error);
		else
			cd->pending_palm_apply = false;
	}
	if (cd->pending_glove_apply && cd->glove_set) {
		error = goodix_berlin_send_glove(cd, cd->glove_enabled);
		if (error)
			dev_warn(cd->dev, "failed to apply deferred glove mode: %d\n", error);
		else
			cd->pending_glove_apply = false;
	}
	if (cd->pending_charger_apply) {
		error = goodix_berlin_send_charger(cd, cd->charger_mode);
		if (error)
			dev_warn(cd->dev, "failed to apply deferred charger mode: %d\n", error);
		else
			cd->pending_charger_apply = false;
	}
}

static int goodix_berlin_charger_online(bool *online)
{
	static const char * const names[] = { "ac", "usb", "primary_chg" };
	union power_supply_propval prop;
	bool found = false;
	bool any_online = false;
	int i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		struct power_supply *psy = power_supply_get_by_name(names[i]);

		if (!psy)
			continue;
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &prop)) {
			found = true;
			if (prop.intval != 0)
				any_online = true;
		}
		power_supply_put(psy);
	}
	if (!found)
		return -ENODEV;
	*online = any_online;
	return 0;
}

static void goodix_berlin_charger_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd = container_of(work, struct goodix_berlin_core, charger_work);
	bool online;
	int error;

	if (goodix_berlin_charger_online(&online))
		return;

	mutex_lock(&cd->cmd_lock);
	if (cd->charger_mode == online && !cd->pending_charger_apply)
		goto out_unlock;
	cd->charger_mode = online;
	cd->pending_charger_apply = true;
	if (!goodix_berlin_is_inactive(cd) && cd->cmd_addr) {
		error = goodix_berlin_send_charger(cd, online);
		cd->pending_charger_apply = !!error;
		if (error)
			dev_warn(cd->dev, "set charger mode %d failed: %d\n", online, error);
	}
out_unlock:
	mutex_unlock(&cd->cmd_lock);
}

static int goodix_berlin_psy_notifier(struct notifier_block *nb, unsigned long event, void *data)
{
	struct goodix_berlin_core *cd = container_of(nb, struct goodix_berlin_core, psy_nb);
	const struct power_supply *psy = data;

	if (event != PSY_EVENT_PROP_CHANGED || !psy ||
	    (strcmp(psy->desc->name, "usb") && strcmp(psy->desc->name, "primary_chg")))
		return NOTIFY_DONE;
	schedule_work(&cd->charger_work);
	return NOTIFY_DONE;
}

static void goodix_berlin_unreg_psy(void *data)
{
	struct goodix_berlin_core *cd = data;

	if (cd->psy_nb_registered) {
		power_supply_unreg_notifier(&cd->psy_nb);
		cd->psy_nb_registered = false;
	}
	cancel_work_sync(&cd->charger_work);
}

static int goodix_berlin_write_palm(void *data, bool enable)
{
	struct goodix_berlin_core *cd = data;
	int error;

	mutex_lock(&cd->cmd_lock);
	if (goodix_berlin_is_inactive(cd)) {
		cd->palm_enabled = enable;
		if (!enable)
			WRITE_ONCE(cd->palm, 0);
		cd->pending_palm_apply = true;
		error = 0;
	} else {
		error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_PALM,
							 enable);
		if (!error) {
			cd->palm_enabled = enable;
			if (!enable)
				WRITE_ONCE(cd->palm, 0);
			cd->pending_palm_apply = false;
		}
	}
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static int goodix_berlin_set_game(struct goodix_berlin_core *cd, u16 mode, s32 value)
{
	static const u8 orientation[] = { 0, 0x40, 0, 0x80 };
	static const u8 expert[][4] = { { 2, 3, 2, 2 }, { 4, 3, 3, 2 }, { 3, 3, 4, 2 } };
	static const u8 max_value[] = { 1, 0, 4, 4, 4, 4, 3, 3, 3 };
	struct goodix_berlin_game next = cd->game_configured ? cd->game : goodix_rothko_game_default;
	struct goodix_berlin_game effective;
	u8 data[2];
	int ret;

	if (mode >= ARRAY_SIZE(max_value) || mode == 1)
		return -EOPNOTSUPP;
	if (value < 0 || value > max_value[mode] || (mode == 6 && !value))
		return -EINVAL;

	switch (mode) {
	case 0:
		next.enabled = value;
		break;
	case 2:
		next.up = value;
		break;
	case 3:
		next.tolerance = value;
		break;
	case 4:
		next.aim = value;
		break;
	case 5:
		next.tap = value;
		break;
	case 6:
		cd->pending_expert = value;
		return 0;
	case 7:
		next.edge = value;
		break;
	case 8:
		next.orientation = value;
		break;
	}

	effective = next;
	if (cd->pending_expert) {
		const u8 *preset = expert[cd->pending_expert - 1];

		effective.tolerance = preset[0];
		effective.up = preset[1];
		effective.aim = preset[2];
		effective.tap = preset[3];
	}
	{
		bool rothko = device_is_compatible(cd->dev, "xiaomi,touch-spi");
		bool hw_enable = rothko ? true : (next.enabled != 0);
		u8 orient_bits;

		/*
		 * On rothko GT9916K Direct Mode, both 0x18 (GAME_OFF) and 0x17 with
		 * portrait orientation (0x00) enforce a firmware ~90ms hold on the
		 * bottom corners (y >= 2382), breaking IME backspace/enter taps and
		 * pointer location visibility. Keep the IC on 0x17 with orient=3 (0x80)
		 * and edge=0 outside game mode (and in portrait game mode when edge==0),
		 * while still reporting real game state to userspace.
		 */
		if (!effective.enabled)
			effective.edge = 0;

		orient_bits = orientation[effective.orientation];
		if (rothko && orient_bits == 0 && (!effective.enabled || effective.edge == 0))
			orient_bits = 0x80;

		data[0] = effective.up | (effective.tolerance << 3) | orient_bits;
		data[1] = effective.tap | (effective.aim << 3) | (effective.edge << 6);

		if (goodix_berlin_is_inactive(cd)) {
			cd->game = next;
			cd->game_data[0] = data[0];
			cd->game_data[1] = data[1];
			cd->game_configured = true;
			cd->pending_expert = 0;
			cd->pending_game_apply = true;
			return 0;
		}

		ret = goodix_berlin_send_game(cd, hw_enable, data);
	}
	if (ret)
		return ret;

	cd->game = next;
	cd->game_data[0] = data[0];
	cd->game_data[1] = data[1];
	cd->game_configured = true;
	cd->pending_expert = 0;
	cd->pending_game_apply = false;
#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
	if (device_is_compatible(cd->dev, "xiaomi,touch-spi"))
		rothko_touch_boost_game_mode(next.enabled != 0);
#endif
	return 0;
}

static int goodix_berlin_set_report_rate_locked(struct goodix_berlin_core *cd, u8 rate)
{
	int error;

	if (goodix_berlin_is_inactive(cd)) {
		cd->report_rate = rate;
		cd->report_rate_set = true;
		cd->pending_rate_apply = true;
		return 0;
	}

	error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_REPORT_RATE, rate);
	if (!error) {
		cd->report_rate = rate;
		cd->report_rate_set = true;
		cd->pending_rate_apply = false;
	}
	return error;
}

static int goodix_berlin_xiaomi_get_mode(struct goodix_berlin_core *cd,
					 struct xiaomi_touch_request *request)
{
	const struct goodix_berlin_game *game;
	int error = 0;

	mutex_lock(&cd->cmd_lock);
	game = cd->game_configured ? &cd->game : &goodix_rothko_game_default;
	switch (request->mode) {
	case XIAOMI_TOUCH_MODE_GAME_MODE:
		request->values[0] = game->enabled;
		break;
	case XIAOMI_TOUCH_MODE_ACTIVE_MODE:
		request->values[0] = cd->active_mode;
		break;
	case XIAOMI_TOUCH_MODE_UP_THRESHOLD:
		request->values[0] = game->up;
		break;
	case XIAOMI_TOUCH_MODE_TOLERANCE:
		request->values[0] = game->tolerance;
		break;
	case XIAOMI_TOUCH_MODE_AIM_SENSITIVITY:
		request->values[0] = game->aim;
		break;
	case XIAOMI_TOUCH_MODE_TAP_STABILITY:
		request->values[0] = game->tap;
		break;
	case XIAOMI_TOUCH_MODE_EXPERT_MODE:
		request->values[0] = cd->pending_expert ?: 1;
		break;
	case XIAOMI_TOUCH_MODE_EDGE_FILTER:
		request->values[0] = game->edge;
		break;
	case XIAOMI_TOUCH_MODE_PANEL_ORIENTATION:
		request->values[0] = game->orientation;
		break;
	case GOODIX_XIAOMI_MODE_FOD_ENABLE:
		request->values[0] = cd->fod_enabled;
		break;
	case GOODIX_XIAOMI_MODE_AOD_ENABLE:
		request->values[0] = cd->aod_enabled;
		break;
	case GOODIX_XIAOMI_MODE_DOUBLETAP:
		request->values[0] = cd->double_tap_enabled;
		break;
	case XIAOMI_TOUCH_MODE_GRIP_MODE:
		request->values[0] = cd->edge_filter_set ? cd->edge_filter_values[0] : 0;
		break;
	case GOODIX_XIAOMI_MODE_FOD_ICON:
		request->values[0] = cd->fod_icon_enabled;
		break;
	case GOODIX_XIAOMI_MODE_NONUI:
		request->values[0] = cd->nonui_mode;
		break;
	case XIAOMI_TOUCH_MODE_DEBUG_LEVEL:
		request->values[0] = cd->debug_level;
		break;
	case XIAOMI_TOUCH_MODE_POWER_STATUS:
		request->values[0] = cd->power_status;
		break;
	case GOODIX_XIAOMI_MODE_REPORT_RATE:
		request->values[0] = cd->report_rate_set ? cd->report_rate : 0;
		break;
	case XIAOMI_TOUCH_HTC_IDLE:
		request->values[0] = cd->htc_idle;
		break;
	case XIAOMI_TOUCH_HTC_FOD_DOWNUP:
		request->values[0] = cd->htc_fod_downup;
		break;
	case XIAOMI_TOUCH_HTC_ACTIVE_SCAN_RATE:
		request->values[0] = cd->htc_active_scan_rate_set ?
				     cd->htc_active_scan_rate :
				     (cd->report_rate ? 135 : 60);
		break;
	case XIAOMI_TOUCH_HTC_GLOVE:
		request->values[0] = cd->glove_enabled;
		break;
	default:
		error = -EOPNOTSUPP;
		break;
	}
	if (!error)
		request->length = 1;
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static int goodix_berlin_xiaomi_request(void *data,
				      struct xiaomi_touch_request *request)
{
	struct goodix_berlin_core *cd = data;
	s32 value = request->values[0];
	u8 rate;
	int error = 0;

	if (request->command == XIAOMI_TOUCH_CMD_GET_CUR_VALUE ||
	    request->command == XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE)
		return goodix_berlin_xiaomi_get_mode(cd, request);

	if (request->command == XIAOMI_TOUCH_CMD_SET_LONG_VALUE) {
		if (request->mode != XIAOMI_TOUCH_MODE_GRIP_MODE)
			return -EOPNOTSUPP;
		if (request->length == 0 ||
		    request->length > ARRAY_SIZE(cd->edge_filter_values))
			return -EINVAL;
		mutex_lock(&cd->cmd_lock);
		memcpy(cd->edge_filter_values, request->values,
		       request->length * sizeof(request->values[0]));
		cd->edge_filter_len = request->length;
		cd->edge_filter_set = true;
		mutex_unlock(&cd->cmd_lock);
		return 0;
	}

	if (request->command != XIAOMI_TOUCH_CMD_SET_CUR_VALUE &&
	    request->command != XIAOMI_TOUCH_CMD_SET_THP_IC_CUR_VALUE)
		return -EOPNOTSUPP;

	if (request->mode == XIAOMI_TOUCH_MODE_GRIP_MODE) {
		if (request->length == 0 ||
		    request->length > ARRAY_SIZE(cd->edge_filter_values))
			return -EINVAL;
		mutex_lock(&cd->cmd_lock);
		memcpy(cd->edge_filter_values, request->values,
		       request->length * sizeof(request->values[0]));
		cd->edge_filter_len = request->length;
		cd->edge_filter_set = true;
		mutex_unlock(&cd->cmd_lock);
		return 0;
	}

	if (request->mode != GOODIX_XIAOMI_MODE_REPORT_RATE && request->length < 1)
		return -EINVAL;

	mutex_lock(&cd->cmd_lock);
	switch (request->mode) {
	case XIAOMI_TOUCH_MODE_ACTIVE_MODE:
		cd->active_mode = value != 0;
		break;
	case GOODIX_XIAOMI_MODE_FOD_ENABLE:
		if (value < 0 || value > 3) {
			error = -EINVAL;
		} else {
			/* Stock accepts mode 3 for real FOD packets after resume. */
			cd->fod_enabled = value != 0;
			if (!cd->fod_enabled && !cd->gesture_slot_active)
				goodix_berlin_set_fod_pressed(cd, false);
			error = goodix_berlin_update_gesture(cd);
		}
		break;
	case GOODIX_XIAOMI_MODE_AOD_ENABLE:
		if (value < 0) {
			error = -EINVAL;
		} else {
			cd->aod_enabled = value != 0;
			error = goodix_berlin_update_gesture(cd);
		}
		break;
	case GOODIX_XIAOMI_MODE_DOUBLETAP:
		if (value < 0) {
			error = -EINVAL;
		} else {
			cd->double_tap_enabled = value != 0;
			error = goodix_berlin_update_gesture(cd);
		}
		break;
	case GOODIX_XIAOMI_MODE_FOD_ICON:
		if (value < 0) {
			error = -EINVAL;
		} else {
			cd->fod_icon_enabled = value != 0;
			error = goodix_berlin_update_gesture(cd);
		}
		break;
	case GOODIX_XIAOMI_MODE_NONUI:
		if (value < 0) {
			error = -EINVAL;
		} else {
			cd->nonui_mode = value;
			error = goodix_berlin_update_gesture(cd);
		}
		break;
	case XIAOMI_TOUCH_MODE_DEBUG_LEVEL:
		cd->debug_level = value;
		break;
	case XIAOMI_TOUCH_MODE_POWER_STATUS:
		cd->power_status = value;
		break;
	case GOODIX_XIAOMI_MODE_REPORT_RATE:
		if (value < 0) {
			error = -EINVAL;
		} else {
			rate = goodix_berlin_map_scan_rate(value);
			error = goodix_berlin_set_report_rate_locked(cd, rate);
		}
		break;
	case XIAOMI_TOUCH_HTC_IDLE:
		cd->htc_idle = value;
		break;
	case XIAOMI_TOUCH_HTC_FOD_DOWNUP:
		cd->htc_fod_downup = value;
		if (cd->input_dev) {
			if (value) {
				cd->fod_pressed = true;
				input_report_key(cd->input_dev, GOODIX_XIAOMI_FOD_KEY, 1);
				input_sync(cd->input_dev);
			} else {
				cd->fod_pressed = false;
				input_report_key(cd->input_dev, GOODIX_XIAOMI_FOD_KEY, 0);
				input_report_abs(cd->input_dev, ABS_MT_WIDTH_MAJOR, 0);
				input_report_abs(cd->input_dev, ABS_MT_WIDTH_MINOR, 0);
				input_sync(cd->input_dev);
			}
			if (IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO))
				xiaomi_touch_report_fod(cd->dev, !!value);
		}
		break;
	case XIAOMI_TOUCH_HTC_ACTIVE_SCAN_RATE:
		if (value < 0) {
			error = -EINVAL;
		} else {
			cd->htc_active_scan_rate = value;
			cd->htc_active_scan_rate_set = true;
			rate = goodix_berlin_map_scan_rate(value);
			error = goodix_berlin_set_report_rate_locked(cd, rate);
		}
		break;
	case XIAOMI_TOUCH_HTC_GLOVE:
		cd->glove_enabled = value != 0;
		cd->glove_set = true;
		if (goodix_berlin_is_inactive(cd) || !cd->cmd_addr) {
			cd->pending_glove_apply = true;
		} else {
			error = goodix_berlin_send_glove(cd, cd->glove_enabled);
			cd->pending_glove_apply = !!error;
		}
		break;
	default:
		error = goodix_berlin_set_game(cd, request->mode, value);
		break;
	}
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static const struct xiaomi_touch_ops goodix_berlin_xiaomi_ops = {
	.read_palm = goodix_berlin_read_palm,
	.write_palm = goodix_berlin_write_palm,
	.request = goodix_berlin_xiaomi_request,
	.panel_blank = goodix_berlin_panel_blank,
	.reports_fod = true,
};

static bool goodix_berlin_report_palm(struct goodix_berlin_core *cd)
{
	u8 palm = !!(cd->event.hdr.request_type & GOODIX_BERLIN_PALM_STATUS);

	if (!cd->palm_enabled || cd->palm == palm)
		return false;

	WRITE_ONCE(cd->palm, palm);
	return true;
}

static void goodix_berlin_restore_palm(struct goodix_berlin_core *cd)
{
	int error;

	if (!cd->palm_enabled) {
		cd->pending_palm_apply = false;
		return;
	}
	error = goodix_berlin_send_report_command(cd, GOODIX_BERLIN_CMD_PALM, 1);
	if (error)
		dev_warn(cd->dev, "failed to restore palm reporting: %d\n", error);
	else
		cd->pending_palm_apply = false;
}

/*
 * A split read may straddle two firmware frame updates. Re-read a complete
 * self-consistent frame (header + payload matching the re-read header's count)
 * so we neither splice across frames nor silently drop a valid updated frame.
 */
static bool goodix_berlin_retry_contacts(struct goodix_berlin_core *cd,
					 u8 *touch_num_out)
{
	struct goodix_berlin_event retry;
	u8 retry_num;
	int read_len, payload_len, error;

	read_len = GOODIX_BERLIN_HEADER_SIZE +
		   max_t(int, *touch_num_out, 2) * GOODIX_BERLIN_TOUCH_SIZE +
		   GOODIX_BERLIN_CHECKSUM_SIZE;
	error = regmap_raw_read(cd->regmap, cd->touch_data_addr, &retry, read_len);
	if (error) {
		dev_warn_ratelimited(cd->dev, "touch frame reread failed: %d\n", error);
		return false;
	}

	if (!(retry.hdr.status & GOODIX_BERLIN_TOUCH_EVENT) ||
	    !goodix_berlin_checksum_valid((const u8 *)&retry.hdr,
					  GOODIX_BERLIN_HEADER_SIZE))
		return false;

	retry_num = FIELD_GET(GOODIX_BERLIN_TOUCH_COUNT_MASK,
			      retry.hdr.request_type);
	if (retry_num > GOODIX_BERLIN_MAX_TOUCH)
		return false;

	if (retry_num) {
		payload_len = retry_num * GOODIX_BERLIN_TOUCH_SIZE +
			      GOODIX_BERLIN_CHECKSUM_SIZE;
		if (GOODIX_BERLIN_HEADER_SIZE + payload_len > read_len) {
			error = regmap_raw_read(cd->regmap, cd->touch_data_addr,
						&retry,
						GOODIX_BERLIN_HEADER_SIZE + payload_len);
			if (error)
				return false;
			if (!(retry.hdr.status & GOODIX_BERLIN_TOUCH_EVENT) ||
			    !goodix_berlin_checksum_valid((const u8 *)&retry.hdr,
							  GOODIX_BERLIN_HEADER_SIZE))
				return false;
			if (FIELD_GET(GOODIX_BERLIN_TOUCH_COUNT_MASK,
				      retry.hdr.request_type) != retry_num)
				return false;
		}
		if (!goodix_berlin_checksum_valid(retry.data, payload_len))
			return false;
		memcpy(cd->event.data, retry.data, payload_len);
	}

	cd->event.hdr = retry.hdr;
	*touch_num_out = retry_num;
	return true;
}

static bool goodix_berlin_touch_handler(struct goodix_berlin_core *cd)
{
	bool rothko = device_is_compatible(cd->dev, "xiaomi,touch-spi");
	bool pressed, has_contact;
	u8 touch_num;
	int error;

	touch_num = FIELD_GET(GOODIX_BERLIN_TOUCH_COUNT_MASK,
			      cd->event.hdr.request_type);
	if (touch_num > GOODIX_BERLIN_MAX_TOUCH) {
		dev_warn(cd->dev, "invalid touch num %d\n", touch_num);
		return false;
	}

	if (touch_num) {
		int len = touch_num * GOODIX_BERLIN_TOUCH_SIZE +
			  GOODIX_BERLIN_CHECKSUM_SIZE;

		error = touch_num > 2 ?
			goodix_berlin_get_remaining_contacts(cd, touch_num) : 0;
		if ((error || !goodix_berlin_checksum_valid(cd->event.data, len)) &&
		    !(rothko && goodix_berlin_retry_contacts(cd, &touch_num))) {
			dev_err(cd->dev, "touch data checksum error: %*ph\n",
				len, cd->event.data);
			return false;
		}
	}

	has_contact = goodix_berlin_report_state(cd, touch_num, !rothko);
	if (!rothko) {
		input_sync(cd->input_dev);
		return false;
	}

	pressed = cd->fod_enabled && has_contact &&
		  (cd->event.hdr.status & GOODIX_BERLIN_FOD_STATUS);
	if (pressed != cd->fod_pressed)
		goodix_berlin_set_fod_pressed(cd, pressed);
	else
		input_sync(cd->input_dev);
	return goodix_berlin_report_palm(cd);
}

static int goodix_berlin_request_handle_reset(struct goodix_berlin_core *cd)
{
	int error;

	goodix_berlin_set_fod_pressed(cd, false);
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	usleep_range(2000, 2100);
	gpiod_set_value_cansleep(cd->reset_gpio, 0);

	msleep(GOODIX_BERLIN_NORMAL_RESET_DELAY_MS);

	error = goodix_berlin_restore_reporting(cd);
	if (!error)
		goodix_berlin_restore_palm(cd);
	return error;
}

static void goodix_berlin_release_gesture_slot(struct goodix_berlin_core *cd)
{
	struct input_dev *input = cd->input_dev;

	if (!cd->gesture_slot_active)
		return;

	cd->gesture_slot_active = false;
	cd->fod_pressed = false;
	input_report_key(input, GOODIX_XIAOMI_FOD_KEY, 0);
	input_report_abs(input, ABS_MT_WIDTH_MAJOR, 0);
	input_report_abs(input, ABS_MT_WIDTH_MINOR, 0);
	input_sync(input);
	input_mt_slot(input, cd->gesture_slot);
	input_mt_report_slot_state(input, MT_TOOL_FINGER, false);
	input_report_key(input, BTN_TOUCH, 0);
	input_report_key(input, BTN_TOOL_FINGER, 0);
	input_sync(input);
	if (IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO))
		xiaomi_touch_report_fod(cd->dev, false);
}

static int goodix_berlin_arm_gesture(struct goodix_berlin_core *cd, u8 mask)
{
	/* Exact stock brl_gesture bitmask encoding:
	 *   BIT(1) double-tap -> data[0] = 0x7f (bit7=0)
	 *   BIT(0) single-tap -> data[1] &= ~0x10 (bit4=0)
	 *   BIT(2) FOD        -> data[1] &= ~0x20 (bit5=0)
	 */
	u8 d0 = (mask & GOODIX_BERLIN_GESTURE_BIT_DOUBLE_TAP) ? 0x7f : 0xff;
	u8 d1 = 0xff;

	if (mask & GOODIX_BERLIN_GESTURE_BIT_SINGLE_TAP)
		d1 &= ~0x10;
	if (mask & GOODIX_BERLIN_GESTURE_BIT_FOD)
		d1 &= ~0x20;
	return goodix_berlin_send_command(cd, GOODIX_BERLIN_CMD_GESTURE,
					  6, d0, d1);
}

/* cmd_lock held. Power recovery already owns the normal IRQ mask. */
static int goodix_berlin_enter_sleep_locked(struct goodix_berlin_core *cd)
{
	int error;

	if (cd->panel_sleeping)
		return 0;
	if (!cd->cmd_addr)
		return -EINVAL;
	error = goodix_berlin_send_cmd_buf(cd, GOODIX_BERLIN_CMD_SLEEP, 4, NULL, 0);
	if (error) {
		dev_warn(cd->dev, "failed to enter sleep 0x84: %d\n", error);
		return error;
	}

	if (!cd->powered_off)
		disable_irq_nosync(cd->irq);
	cd->panel_sleeping = true;
	input_mt_sync_frame(cd->input_dev);
	if (cd->fod_pressed)
		goodix_berlin_set_fod_pressed(cd, false);
	else
		input_sync(cd->input_dev);
	WRITE_ONCE(cd->palm, 0);
	goodix_berlin_select_suspend_pinctrl(cd);
	return 0;
}

static int goodix_berlin_recover_power_locked(struct goodix_berlin_core *cd, bool sleep)
{
	int error;

	error = goodix_berlin_power_on(cd);
	if (error)
		return error;
	error = goodix_berlin_restore_reporting(cd);
	if (error)
		goto power_off;
	goodix_berlin_restore_palm(cd);
	if (sleep) {
		error = goodix_berlin_enter_sleep_locked(cd);
		if (error)
			goto power_off;
	}

	cd->powered_off = false;
	if (!sleep)
		enable_irq(cd->irq);
	return 0;

power_off:
	goodix_berlin_power_off(cd);
	return error;
}

static int goodix_berlin_update_gesture(struct goodix_berlin_core *cd)
{
	u8 mask = goodix_berlin_wants_gesture_mask(cd);
	bool sleep = cd->panel_blank && !mask;
	int error;

	if (cd->system_suspended || cd->tui_active)
		return 0;
	if (cd->powered_off) {
		error = goodix_berlin_recover_power_locked(cd, sleep);
		if (error || !mask)
			return error;
	}
	if (cd->panel_sleeping && !sleep) {
		error = goodix_berlin_select_active_pinctrl(cd);
		if (!error)
			error = goodix_berlin_request_handle_reset(cd);
		if (error) {
			goodix_berlin_select_suspend_pinctrl(cd);
			return error;
		}
	}
	if (mask) {
		bool was_armed = cd->gesture_armed;

		if (was_armed && mask == cd->gesture_mask_armed)
			return 0;
		if (!was_armed) {
			error = enable_irq_wake(cd->irq);
			if (error)
				return error;
		}

		error = goodix_berlin_arm_gesture(cd, mask);
		if (error) {
			if (!was_armed) {
				disable_irq_wake(cd->irq);
				/* The IC may have accepted the command without an ACK. */
				goodix_berlin_request_handle_reset(cd);
			}
			return error;
		}
		if (!was_armed) {
			input_mt_sync_frame(cd->input_dev);
			if (cd->fod_pressed)
				goodix_berlin_set_fod_pressed(cd, false);
			else
				input_sync(cd->input_dev);
			WRITE_ONCE(cd->palm, 0);
		}
		cd->gesture_armed = true;
		cd->gesture_mask_armed = mask;
		return 0;
	}
	if (cd->gesture_armed) {
		/* Leave an outstanding FOD press armed until the real up. */
		if (cd->panel_blank && cd->gesture_slot_active)
			return 0;
		goodix_berlin_release_gesture_slot(cd);
		disable_irq_wake(cd->irq);
		cd->gesture_armed = false;
		cd->gesture_mask_armed = 0;
		error = goodix_berlin_request_handle_reset(cd);
		if (error)
			return error;
	}
	if (!cd->panel_blank)
		return 0;

	if (cd->gesture_armed) {
		goodix_berlin_release_gesture_slot(cd);
		disable_irq_wake(cd->irq);
		cd->gesture_armed = false;
		cd->gesture_mask_armed = 0;
		error = goodix_berlin_request_handle_reset(cd);
		if (error)
			return error;
	}
	return sleep ? goodix_berlin_enter_sleep_locked(cd) : 0;
}

static int goodix_berlin_panel_blank(void *data, bool blank)
{
	struct goodix_berlin_core *cd = data;
	int error;

	mutex_lock(&cd->cmd_lock);
	cd->panel_blank = blank;
	error = goodix_berlin_update_gesture(cd);
	if (!error && !blank) {
		goodix_berlin_apply_pending_modes(cd);
#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
		if (device_is_compatible(cd->dev, "xiaomi,touch-spi"))
			rothko_touch_boost_game_mode(cd->game_configured &&
						     cd->game.enabled != 0);
#endif
	}
	mutex_unlock(&cd->cmd_lock);
	return error;
}

static void goodix_berlin_gesture_irq(struct goodix_berlin_core *cd)
{
	struct input_dev *input = cd->input_dev;
	struct goodix_berlin_gesture event;
	bool valid_header;
	u32 x, y;
	int error;

	error = regmap_raw_read(cd->regmap, cd->touch_data_addr, &event, sizeof(event));
	if (error)
		goto rearm;

	valid_header = goodix_berlin_checksum_valid((const u8 *)&event,
						   GOODIX_BERLIN_HEADER_SIZE);
	/* Stock also accepts status 0/type 0x55 with a bad sum, only for up. */
	if (event.type == GOODIX_BERLIN_GESTURE_FOD_UP &&
	    (valid_header ? event.status & GOODIX_BERLIN_GESTURE_EVENT : !event.status)) {
		/* End only the reported contact, never an arbitrary firmware slot. */
		if (cd->gesture_slot_active) {
			goodix_berlin_release_gesture_slot(cd);
			error = goodix_berlin_update_gesture(cd);
			if (error)
				dev_warn_ratelimited(cd->dev, "failed to leave FOD gesture: %d\n", error);
		}
		return;
	}
	if (!valid_header || !(event.status & GOODIX_BERLIN_GESTURE_EVENT))
		goto rearm;

	if (event.type == GOODIX_BERLIN_GESTURE_DOUBLE_TAP) {
		if (goodix_berlin_wants_gesture_mask(cd) & GOODIX_BERLIN_GESTURE_BIT_DOUBLE_TAP) {
			input_report_key(input, KEY_WAKEUP, 1);
			input_sync(input);
			input_report_key(input, KEY_WAKEUP, 0);
			input_sync(input);
		}
		goto rearm;
	}
	if (event.type == GOODIX_BERLIN_GESTURE_SINGLE_TAP) {
		if (goodix_berlin_wants_gesture_mask(cd) & GOODIX_BERLIN_GESTURE_BIT_SINGLE_TAP) {
			input_report_key(input, KEY_GOTO, 1);
			input_sync(input);
			input_report_key(input, KEY_GOTO, 0);
			input_sync(input);
		}
		goto rearm;
	}
	if (event.type != GOODIX_BERLIN_GESTURE_FOD_DOWN)
		goto rearm;
	if (!(goodix_berlin_wants_gesture_mask(cd) & GOODIX_BERLIN_GESTURE_BIT_FOD) ||
	    cd->gesture_slot_active)
		return;

	x = le16_to_cpu(event.x) * cd->resolution_factor;
	y = le16_to_cpu(event.y) * cd->resolution_factor;
	if (event.slot >= GOODIX_BERLIN_MAX_TOUCH ||
	    x > cd->props.max_x || y > cd->props.max_y)
		goto rearm;

	/* Stock sends key/SYN, then the MT contact from the same packet. */
	cd->gesture_slot_active = true;
	cd->gesture_slot = event.slot;
	cd->fod_pressed = true;
	input_report_key(input, GOODIX_XIAOMI_FOD_KEY, 1);
	input_sync(input);
	input_mt_slot(input, event.slot);
	input_mt_report_slot_state(input, MT_TOOL_FINGER, true);
	input_report_key(input, BTN_TOUCH, 1);
	input_report_key(input, BTN_TOOL_FINGER, 1);
	touchscreen_report_pos(input, &cd->props, x, y, true);
	input_report_abs(input, ABS_MT_WIDTH_MAJOR, event.area);
	input_report_abs(input, ABS_MT_WIDTH_MINOR, event.area);
	input_sync(input);
	if (IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO))
		xiaomi_touch_report_fod(cd->dev, true);
	return;

rearm:
	/* OEM Rothko direct-report mode rearms after tap or rejected gesture events. */
	{
		u8 mask = goodix_berlin_wants_gesture_mask(cd);

		if (mask) {
			error = goodix_berlin_arm_gesture(cd, mask);
			if (error)
				dev_warn_ratelimited(cd->dev, "failed to rearm gesture(0x%x): %d\n",
						     mask, error);
			else
				cd->gesture_mask_armed = mask;
		}
	}
}

static irqreturn_t goodix_berlin_irq(int irq, void *data)
{
	struct goodix_berlin_core *cd = data;
	struct sched_param sp = { .sched_priority = MAX_RT_PRIO - 1 };
	bool palm_changed = false;
	bool retried = false;
	int error;

	if (device_is_compatible(cd->dev, "xiaomi,touch-spi")) {
#if IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
		rothko_touch_boost_irq_enter();
#endif
		if (!READ_ONCE(cd->irq_rt_set) &&
		    !sched_setscheduler_nocheck(current, SCHED_FIFO, &sp))
			WRITE_ONCE(cd->irq_rt_set, true);
	}

	mutex_lock(&cd->cmd_lock);
	if (cd->powered_off || cd->panel_sleeping || READ_ONCE(cd->tui_active))
		goto out;
	if (cd->system_suspended) {
		/* System PM can deliver a wake IRQ before SPI is available. */
		if (cd->gesture_armed) {
			cd->gesture_irq_pending = true;
			pm_wakeup_event(cd->dev, 0);
		}
		goto out;
	}
	if (cd->gesture_armed) {
		pm_stay_awake(cd->dev);
		goodix_berlin_gesture_irq(cd);
		pm_relax(cd->dev);
		goto out;
	}

	/*
	 * First, read buffer with space for 2 touch events:
	 * - GOODIX_BERLIN_HEADER_SIZE = 8 bytes
	 * - GOODIX_BERLIN_TOUCH_SIZE * 2 = 16 bytes
	 * - GOODIX_BERLIN_CHECKLSUM_SIZE = 2 bytes
	 * For a total of 26 bytes.
	 *
	 * If only a single finger is reported, we will read 8 bytes more than
	 * needed:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Data
	 * - bytes 24-25: Checksum
	 * - bytes 18-25: Unused 8 bytes
	 *
	 * If 2 fingers are reported, we would have read the exact needed
	 * amount of data and checksum would be at the end of the buffer:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Bytes 0-7
	 * - bytes 16-23: Finger 1 Bytes 0-7
	 * - bytes 24-25: Checksum
	 *
	 * If more than 2 fingers were reported, the "Checksum" bytes would
	 * in fact contain part of the next finger data, and then
	 * goodix_berlin_get_remaining_contacts() would complete the buffer
	 * with the missing bytes, including the trailing checksum.
	 * For example, if 3 fingers are reported, then we would do:
	 * Read 1:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Bytes 0-7
	 * - bytes 16-23: Finger 1 Bytes 0-7
	 * - bytes 24-25: Finger 2 Bytes 0-1
	 * Read 2 (with length of (3 - 2) * 8 = 8 bytes):
	 * - bytes 26-31: Finger 2 Bytes 2-7
	 * - bytes 32-33: Checksum
	 */
read_header:
	error = regmap_raw_read(cd->regmap, cd->touch_data_addr,
				&cd->event,
				GOODIX_BERLIN_HEADER_SIZE +
					2 * GOODIX_BERLIN_TOUCH_SIZE +
					GOODIX_BERLIN_CHECKSUM_SIZE);
	if (error) {
		dev_warn_ratelimited(cd->dev,
				     "failed get event head data: %d\n", error);
		goto out;
	}

	if (cd->event.hdr.status == 0)
		goto out;

	if (!goodix_berlin_checksum_valid((u8 *)&cd->event.hdr,
					  GOODIX_BERLIN_HEADER_SIZE)) {
		/* Retry before acknowledging a possibly lost release frame. */
		if (!retried && device_is_compatible(cd->dev, "xiaomi,touch-spi")) {
			retried = true;
			goto read_header;
		}
		dev_warn_ratelimited(cd->dev,
				     "touch head checksum error: %*ph\n",
				     (int)GOODIX_BERLIN_HEADER_SIZE,
				     &cd->event.hdr);
		goto out_clear;
	}

	if (cd->event.hdr.status & GOODIX_BERLIN_TOUCH_EVENT)
		palm_changed = goodix_berlin_touch_handler(cd);

	if (cd->event.hdr.status & GOODIX_BERLIN_REQUEST_EVENT) {
		switch (cd->event.hdr.request_type) {
		case GOODIX_BERLIN_REQUEST_CODE_RESET:
			if (cd->reset_gpio) {
				error = goodix_berlin_request_handle_reset(cd);
				if (error)
					dev_warn_ratelimited(cd->dev,
							     "failed to restore touch reporting: %d\n",
							     error);
			}
			break;

		default:
			dev_warn(cd->dev, "unsupported request code 0x%x\n",
				 cd->event.hdr.request_type);
		}
	}


out_clear:
	/* Clear up status field */
	regmap_write(cd->regmap, cd->touch_data_addr, 0);

out:
	mutex_unlock(&cd->cmd_lock);
	if (palm_changed && IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO))
		xiaomi_touch_notify_palm(cd->dev);
	return IRQ_HANDLED;
}

static int goodix_berlin_input_dev_config(struct goodix_berlin_core *cd,
					  const struct input_id *id)
{
	struct input_dev *input_dev;
	int error;

	input_dev = devm_input_allocate_device(cd->dev);
	if (!input_dev)
		return -ENOMEM;

	cd->input_dev = input_dev;
	input_set_drvdata(input_dev, cd);

	input_dev->name = "Goodix Berlin Capacitive TouchScreen";
	input_dev->phys = "input/ts";

	input_dev->id = *id;

	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_X,
			     0, SZ_64K - 1, 0, 0);
	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_Y,
			     0, SZ_64K - 1, 0, 0);
	input_set_abs_params(cd->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);

	touchscreen_parse_properties(cd->input_dev, true, &cd->props);
	if (device_is_compatible(cd->dev, "xiaomi,touch-spi")) {
		u32 max_x, max_y;

		/* The vendor FOD monitor looks up the stock evdev name. */
		input_dev->name = "goodix_ts";
		input_set_capability(input_dev, EV_KEY, GOODIX_XIAOMI_FOD_KEY);
		input_set_capability(input_dev, EV_KEY, KEY_WAKEUP);
		input_set_capability(input_dev, EV_KEY, KEY_GOTO);
		input_set_capability(input_dev, EV_KEY, BTN_TOOL_FINGER);
		input_set_abs_params(input_dev, ABS_MT_WIDTH_MAJOR, 0, 100, 0, 0);
		input_set_abs_params(input_dev, ABS_MT_WIDTH_MINOR, 0, 100, 0, 0);
		error = device_property_read_u32(cd->dev, "goodix,panel-max-x", &max_x);
		if (error)
			return error;
		error = device_property_read_u32(cd->dev, "goodix,panel-max-y", &max_y);
		if (error)
			return error;
		input_set_abs_params(input_dev, ABS_MT_POSITION_X, 0, max_x, 0, 0);
		input_set_abs_params(input_dev, ABS_MT_POSITION_Y, 0, max_y, 0, 0);
		cd->props.max_x = max_x;
		cd->props.max_y = max_y;
	}

	error = input_mt_init_slots(cd->input_dev, GOODIX_BERLIN_MAX_TOUCH,
				    INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (error)
		return error;

	error = input_register_device(cd->input_dev);
	if (error)
		return error;

	return 0;
}

static int goodix_berlin_suspend(struct device *dev)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);

	mutex_lock(&cd->cmd_lock);
	cd->system_suspended = true;
	if (!cd->tui_active && !cd->gesture_armed && !cd->powered_off) {
		/* The threaded handler takes cmd_lock and checks powered_off. */
		if (!cd->panel_sleeping)
			disable_irq_nosync(cd->irq);
		WRITE_ONCE(cd->palm, 0);
		goodix_berlin_set_fod_pressed(cd, false);
		goodix_berlin_power_off(cd);
		cd->panel_sleeping = false;
		cd->powered_off = true;
	}
	mutex_unlock(&cd->cmd_lock);

	return 0;
}

static int goodix_berlin_resume(struct device *dev)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error = 0;

	mutex_lock(&cd->cmd_lock);
	cd->system_suspended = false;
	/* While TUI owns the device its enter/exit manage SPI, IRQ and
	 * reporting; do not race them with a power cycle here. */
	if (cd->tui_active)
		goto out_unlock;
	if (cd->gesture_irq_pending) {
		cd->gesture_irq_pending = false;
		if (cd->gesture_armed && cd->panel_blank)
			goodix_berlin_gesture_irq(cd);
	}
	error = goodix_berlin_update_gesture(cd);
	if (!error && !cd->panel_blank)
		goodix_berlin_apply_pending_modes(cd);
out_unlock:
	mutex_unlock(&cd->cmd_lock);
	return error;
}

EXPORT_GPL_SIMPLE_DEV_PM_OPS(goodix_berlin_pm_ops,
			     goodix_berlin_suspend, goodix_berlin_resume);

static void goodix_berlin_power_off_act(void *data)
{
	struct goodix_berlin_core *cd = data;

	if (!cd->powered_off)
		goodix_berlin_power_off(cd);
}

static void goodix_berlin_release_wake(void *data)
{
	struct goodix_berlin_core *cd = data;

	mutex_lock(&cd->cmd_lock);
	if (cd->gesture_armed) {
		disable_irq_wake(cd->irq);
		cd->gesture_armed = false;
		cd->gesture_mask_armed = 0;
	}
	mutex_unlock(&cd->cmd_lock);
}

static ssize_t registers_read(struct file *filp, struct kobject *kobj,
			      const struct bin_attribute *bin_attr,
			      char *buf, loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error;

	mutex_lock(&cd->cmd_lock);
	if (cd->powered_off || cd->system_suspended || cd->tui_active)
		error = -EBUSY;
	else
		error = regmap_raw_read(cd->regmap, off, buf, count);
	mutex_unlock(&cd->cmd_lock);

	return error ? error : count;
}

static ssize_t registers_write(struct file *filp, struct kobject *kobj,
			       const struct bin_attribute *bin_attr,
			       char *buf, loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error;

	mutex_lock(&cd->cmd_lock);
	if (cd->powered_off || cd->system_suspended || cd->tui_active)
		error = -EBUSY;
	else
		error = regmap_raw_write(cd->regmap, off, buf, count);
	mutex_unlock(&cd->cmd_lock);

	return error ? error : count;
}

static const BIN_ATTR_ADMIN_RW(registers, 0);

static const struct bin_attribute *const goodix_berlin_bin_attrs[] = {
	&bin_attr_registers,
	NULL,
};

static const struct attribute_group goodix_berlin_attr_group = {
	.bin_attrs = goodix_berlin_bin_attrs,
};

const struct attribute_group *goodix_berlin_groups[] = {
	&goodix_berlin_attr_group,
	NULL,
};
EXPORT_SYMBOL_GPL(goodix_berlin_groups);

int goodix_berlin_probe(struct device *dev, int irq, const struct input_id *id,
			struct regmap *regmap,
			const struct goodix_berlin_ic_data *ic_data)
{
	struct goodix_berlin_core *cd;
	u32 irq_flags = 0;
	int error;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("I believe emm\n");
		pr_info("I dont know\n");
		pr_info("I just want 99 with her\n");
		}
	}
	if (irq <= 0) {
		dev_err(dev, "Missing interrupt number\n");
		return -EINVAL;
	}

	cd = devm_kzalloc(dev, sizeof(*cd), GFP_KERNEL);
	if (!cd)
		return -ENOMEM;

	cd->dev = dev;
	cd->regmap = regmap;
	cd->irq = irq;
	cd->ic_data = ic_data;
	cd->resolution_factor = 1;
	mutex_init(&cd->cmd_lock);
	init_completion(&cd->tui_done);

	if (device_is_compatible(dev, "xiaomi,touch-spi")) {
		cd->pinctrl = devm_pinctrl_get(dev);
		if (IS_ERR(cd->pinctrl))
			return PTR_ERR(cd->pinctrl);
		cd->pin_active = pinctrl_lookup_state(cd->pinctrl, "pmx_ts_active");
		if (IS_ERR(cd->pin_active))
			return PTR_ERR(cd->pin_active);
		cd->pin_spi_mode = pinctrl_lookup_state(cd->pinctrl, "pmx_gt_spi_mode");
		if (IS_ERR(cd->pin_spi_mode))
			return PTR_ERR(cd->pin_spi_mode);
		cd->pin_suspend = pinctrl_lookup_state(cd->pinctrl, "pmx_ts_suspend");
		if (IS_ERR(cd->pin_suspend))
			cd->pin_suspend = NULL;
		cd->pin_cs_spi_mode = pinctrl_lookup_state(cd->pinctrl, "pmx_gt_cs_spi_mode");
		if (IS_ERR(cd->pin_cs_spi_mode))
			cd->pin_cs_spi_mode = NULL;
		cd->pin_cs_gpio_mode = pinctrl_lookup_state(cd->pinctrl, "pmx_gt_cs_gpio_mode");
		if (IS_ERR(cd->pin_cs_gpio_mode))
			cd->pin_cs_gpio_mode = NULL;
		error = pinctrl_select_state(cd->pinctrl, cd->pin_active);
		if (error)
			return error;
		error = pinctrl_select_state(cd->pinctrl, cd->pin_spi_mode);
		if (error)
			return error;
		if (cd->pin_cs_spi_mode) {
			error = pinctrl_select_state(cd->pinctrl, cd->pin_cs_spi_mode);
			if (error)
				return error;
		}
		error = device_property_read_u32(dev, "goodix,super-resolution-factor",
						 &cd->resolution_factor);
		if (error)
			return error;
		error = device_property_read_u32(dev, "goodix,irq-flags", &irq_flags);
		if (error)
			return error;
		cd->reset_gpio = devm_gpiod_get(dev, "goodix,reset", GPIOD_OUT_LOW);
	} else {
		cd->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	}
	if (IS_ERR(cd->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(cd->reset_gpio),
				     "Failed to request reset gpio\n");
	if (device_is_compatible(dev, "xiaomi,touch-spi"))
		gpiod_toggle_active_low(cd->reset_gpio);

	cd->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(cd->avdd))
		return dev_err_probe(dev, PTR_ERR(cd->avdd),
				     "Failed to request avdd regulator\n");

	cd->vddio = devm_regulator_get(dev,
		device_is_compatible(dev, "xiaomi,touch-spi") ? "iovdd" : "vddio");
	if (IS_ERR(cd->vddio))
		return dev_err_probe(dev, PTR_ERR(cd->vddio),
				     "Failed to request vddio regulator\n");

	error = goodix_berlin_power_on(cd);
	if (error) {
		dev_err(dev, "failed power on");
		return error;
	}

	error = devm_add_action_or_reset(dev, goodix_berlin_power_off_act, cd);
	if (error)
		return error;

	error = goodix_berlin_read_version(cd);
	if (error) {
		dev_err(dev, "failed to get version info");
		return error;
	}

	error = goodix_berlin_get_ic_info(cd);
	if (error) {
		dev_err(dev, "invalid ic info, abort");
		return error;
	}

	error = goodix_berlin_restore_reporting(cd);
	if (error)
		return error;
	if (device_is_compatible(dev, "xiaomi,touch-spi"))
		dev_info(dev, "direct touch reporting acknowledged\n");

	error = goodix_berlin_input_dev_config(cd, id);
	if (error) {
		dev_err(dev, "failed set input device");
		return error;
	}

	error = devm_request_threaded_irq(dev, cd->irq, NULL, goodix_berlin_irq,
					  IRQF_ONESHOT | irq_flags, "goodix-berlin", cd);
	if (error) {
		dev_err(dev, "request threaded irq failed: %d\n", error);
		return error;
	}

	dev_set_drvdata(dev, cd);

	if (IS_REACHABLE(CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO) &&
	    device_is_compatible(dev, "xiaomi,touch-spi")) {
		error = devm_device_init_wakeup(dev);
		if (error)
			return error;
		error = devm_add_action_or_reset(dev, goodix_berlin_release_wake, cd);
		if (error)
			return error;
		error = devm_xiaomi_touch_register(dev, &goodix_berlin_xiaomi_ops,
						  cd, cd->resolution_factor);
		if (error)
			dev_warn(dev, "failed to register Xiaomi touch features: %d\n",
				 error);
		INIT_WORK(&cd->charger_work, goodix_berlin_charger_work);
		cd->psy_nb.notifier_call = goodix_berlin_psy_notifier;
		error = power_supply_reg_notifier(&cd->psy_nb);
		if (error) {
			dev_warn(dev, "charger notifier registration failed: %d\n", error);
		} else {
			cd->psy_nb_registered = true;
			error = devm_add_action_or_reset(dev, goodix_berlin_unreg_psy, cd);
			if (error)
				return error;
			schedule_work(&cd->charger_work);
		}
	}

	/* TUI ownership is only meaningful on the Xiaomi SPI touch node. */
	if (IS_ENABLED(CONFIG_SPI_MT65XX) &&
	    device_is_compatible(dev, "xiaomi,touch-spi")) {
		mutex_lock(&goodix_berlin_tui_lock);
		goodix_berlin_tui_core = cd;
		mutex_unlock(&goodix_berlin_tui_lock);
		error = mtk_tpd_register_tui_request(goodix_berlin_tui_enter,
						     goodix_berlin_tui_exit);
		if (error) {
			mutex_lock(&goodix_berlin_tui_lock);
			if (goodix_berlin_tui_core == cd)
				goodix_berlin_tui_core = NULL;
			mutex_unlock(&goodix_berlin_tui_lock);
			dev_warn(dev, "failed to register TUI request: %d\n", error);
		} else {
			error = devm_add_action_or_reset(dev, goodix_berlin_tui_put, cd);
			if (error)
				return error;
		}
	}

	dev_dbg(dev, "Goodix Berlin %s Touchscreen Controller",
		cd->fw_version.patch_pid);

	return 0;
}
EXPORT_SYMBOL_GPL(goodix_berlin_probe);

MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Goodix Berlin Core Touchscreen driver");
MODULE_AUTHOR("Neil Armstrong <neil.armstrong@linaro.org>");
