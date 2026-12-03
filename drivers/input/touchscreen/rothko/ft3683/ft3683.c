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
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>

#include "xiaomi_touch_common.h"
#include <linux/rothko_hwid.h>

#define FT3683_POINTS		10
#define FT3683_REPORT_LEN	90
#define FT3683_DATA_OFFSET	7
#define FT3683_TRANSFER_LEN	(FT3683_REPORT_LEN + FT3683_DATA_OFFSET + 2)
#define FT3683_DMA_BUF_LEN	ALIGN(FT3683_TRANSFER_LEN, 128)
#define FT3683_SPI_RETRIES	3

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
	if (type == 0 && !p[0] && !p[1] && !p[2] && !p[3])
		return true;
	return false;
}

static void ft3683_release_all(struct ft3683 *ts)
{
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static int ft3683_report(struct ft3683 *ts, const u8 *data)
{
	struct input_dev *input = ts->input;
	u8 type = data[1] >> 4;
	u8 count = data[1] & 0x0f;
	unsigned long seen = 0;
	unsigned int step, base, records, i;

	if (data[1] == 0xff && data[2] == 0xff &&
	    data[3] == 0xff && data[4] == 0xff) {
		ft3683_release_all(ts);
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
		/* Gesture, firmware status and pen records are not finger packets. */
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
		u32 x, y, pressure, major, minor;

		if (ft3683_slot_empty(p, type))
			continue;

		input_mt_slot(input, id);
		input_mt_report_slot_state(input, MT_TOOL_FINGER,
					   event == 0 || event == 2);
		if (event != 0 && event != 2)
			continue;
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
		dev_info_once(&ts->spi->dev,
			      "first touch: type=%u count=%u id=%u x=%u y=%u factor=%u\n",
			      type, count, id, x, y, ts->factor);
		input_report_abs(input, ABS_MT_POSITION_X, x);
		input_report_abs(input, ABS_MT_POSITION_Y, y);
		input_report_abs(input, ABS_MT_PRESSURE, pressure);
		input_report_abs(input, ABS_MT_TOUCH_MAJOR, major);
		input_report_abs(input, ABS_MT_TOUCH_MINOR, minor);
		input_report_abs(input, ABS_MT_WIDTH_MAJOR, major);
		input_report_abs(input, ABS_MT_WIDTH_MINOR, minor);
	}
	input_mt_sync_frame(input);
	input_sync(input);
	return 0;
}

static void ft3683_handle_gesture_locked(struct ft3683 *ts)
{
	u8 state = 0;
	u8 gbuf[8] = { 0 };
	int ret;

	ret = ft3683_read(ts, 0xd0, &state, 1);
	if (ret || state != 1)
		return;
	ret = ft3683_read(ts, 0xd3, gbuf, sizeof(gbuf));
	if (ret)
		return;
	if (gbuf[0] == 0x24) {
		input_report_key(ts->input, KEY_WAKEUP, 1);
		input_sync(ts->input);
		input_report_key(ts->input, KEY_WAKEUP, 0);
		input_sync(ts->input);
	}
}

static irqreturn_t ft3683_irq(int irq, void *arg)
{
	struct ft3683 *ts = arg;
	u8 data[FT3683_REPORT_LEN];
	int ret;

	mutex_lock(&ts->lock);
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
		ret = ft3683_report(ts, data);
		if (ret)
			dev_warn_ratelimited(&ts->spi->dev,
					     "irq parse failed: %d (hdr=%*ph)\n",
					     ret, 12, data);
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

static struct attribute *ft3683_attrs[] = {
	&dev_attr_firmware_version.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ft3683);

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

static bool ft3683_wants_gesture(struct ft3683 *ts)
{
	return ts->double_tap_enabled && ts->nonui_mode == 0;
}

/* Caller holds pm_lock (never ts->lock, so disable_irq cannot deadlock irq). */
static int ft3683_enter_sleep_locked(struct ft3683 *ts)
{
	int ret;

	if (ts->suspended)
		return 0;
	if (ft3683_wants_gesture(ts)) {
		mutex_lock(&ts->lock);
		ft3683_release_all(ts);
		ret = ft3683_write_reg(ts, 0xd1, 0x3f);
		if (!ret)
			ret = ft3683_write_reg(ts, 0xd0, 0x01);
		if (!ret) {
			ts->gesture_armed = true;
			mutex_unlock(&ts->lock);
			enable_irq_wake(ts->spi->irq);
			ts->suspended = true;
			return 0;
		}
		mutex_unlock(&ts->lock);
		dev_warn(&ts->spi->dev, "enter gesture mode failed: %d, falling back to sleep\n", ret);
	}
	disable_irq(ts->spi->irq);
	mutex_lock(&ts->lock);
	ret = ft3683_write_reg(ts, 0xa5, 3);
	ft3683_release_all(ts);
	mutex_unlock(&ts->lock);
	if (ret)
		dev_warn(&ts->spi->dev, "enter sleep reg 0xa5 failed: %d\n", ret);
	ret = ft3683_select_suspend_pinctrl(ts);
	if (ret)
		dev_warn(&ts->spi->dev, "select suspend pinctrl failed: %d\n", ret);
	ts->suspended = true;
	return 0;
}

static int ft3683_exit_sleep_locked(struct ft3683 *ts)
{
	int attempt, ret = 0;
	bool was_gesture;

	if (!ts->suspended)
		return 0;
	was_gesture = ts->gesture_armed;
	if (was_gesture) {
		disable_irq_wake(ts->spi->irq);
		disable_irq(ts->spi->irq);
	}
	ft3683_select_active_pinctrl(ts);
	mutex_lock(&ts->lock);
	ts->gesture_armed = false;
	for (attempt = 0; attempt < 2; attempt++) {
		ft3683_reset(ts, false);
		ret = ft3683_identify(ts);
		if (!ret)
			break;
	}
	if (!ret)
		ft3683_ensure_point_mode(ts);
	else
		dev_warn(&ts->spi->dev, "resume identify failed: %d, re-enabling irq anyway\n",
			 ret);
	mutex_unlock(&ts->lock);
	ts->suspended = false;
	enable_irq(ts->spi->irq);
	return ret;
}

static int ft3683_panel_blank(void *data, bool blank)
{
	struct ft3683 *ts = data;
	int ret = 0;

	mutex_lock(&ts->pm_lock);
	ts->panel_blanked = blank;
	if (blank)
		ret = ft3683_enter_sleep_locked(ts);
	else if (!ts->pm_suspended)
		ret = ft3683_exit_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static int ft3683_xiaomi_request(void *data, struct xiaomi_touch_request *request)
{
	struct ft3683 *ts = data;

	if (request->command == 1) {
		mutex_lock(&ts->pm_lock);
		if (request->mode == 14) {
			request->values[0] = ts->double_tap_enabled;
			request->length = 1;
			mutex_unlock(&ts->pm_lock);
			return 0;
		}
		if (request->mode == 17) {
			request->values[0] = ts->nonui_mode;
			request->length = 1;
			mutex_unlock(&ts->pm_lock);
			return 0;
		}
		mutex_unlock(&ts->pm_lock);
		return -EOPNOTSUPP;
	}
	if (request->command != 0 || request->length != 1 || request->values[0] < 0)
		return -EINVAL;
	mutex_lock(&ts->pm_lock);
	if (request->mode == 14) {
		ts->double_tap_enabled = request->values[0] != 0;
		mutex_unlock(&ts->pm_lock);
		return 0;
	}
	if (request->mode == 17) {
		ts->nonui_mode = request->values[0];
		mutex_unlock(&ts->pm_lock);
		return 0;
	}
	mutex_unlock(&ts->pm_lock);
	return -EOPNOTSUPP;
}

static const struct xiaomi_touch_ops ft3683_xiaomi_ops = {
	.read_palm = ft3683_read_palm,
	.request = ft3683_xiaomi_request,
	.panel_blank = ft3683_panel_blank,
};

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
	mutex_init(&ts->lock);
	mutex_init(&ts->pm_lock);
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
	ft3683_read(ts, 0xa6, &fw_ver, 1);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;
	ts->input->name = "focaltech_ts";
	ts->input->id.bustype = BUS_SPI;
	input_set_capability(ts->input, EV_KEY, BTN_TOUCH);
	input_set_capability(ts->input, EV_KEY, BTN_TOOL_FINGER);
	input_set_capability(ts->input, EV_KEY, KEY_WAKEUP);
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
	return devm_xiaomi_touch_register(dev, &ft3683_xiaomi_ops, ts, ts->factor);
}

static int ft3683_suspend(struct device *dev)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&ts->pm_lock);
	ts->pm_suspended = true;
	ret = ft3683_enter_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return ret;
}

static int ft3683_resume(struct device *dev)
{
	struct ft3683 *ts = dev_get_drvdata(dev);
	int ret = 0;

	mutex_lock(&ts->pm_lock);
	ts->pm_suspended = false;
	if (!ts->panel_blanked)
		ret = ft3683_exit_sleep_locked(ts);
	mutex_unlock(&ts->pm_lock);
	return ret;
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
	.id_table = ft3683_ids,
};
module_spi_driver(ft3683_driver);

MODULE_DESCRIPTION("Redmi K70 Ultra Focaltech FT3683 SPI touchscreen");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
