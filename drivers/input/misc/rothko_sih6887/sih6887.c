// SPDX-License-Identifier: GPL-2.0-only
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Silicon Integrated SIH6887 haptic driver for rothko 6.18 by woaphone.
 */
/*
 * Rothko SIH6887 force feedback.
 * Register definitions follow the OnePlus MT6989 SIH688x source.
 * The 0809 tuning and effect numbering follow the Rothko stock module.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/property.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "../rothko-haptic-rtp.h"
#include "sih6887-effects.h"
#include <linux/rothko_hwid.h>

#define SIH_ID			0x00
#define SIH_INT			0x02
#define SIH_INT_MASK		0x03
#define SIH_SYSCTRL1		0x04
#define SIH_SYSCTRL2		0x06
#define SIH_GAIN		0x07
#define SIH_STATE_CTRL		0x0c
#define SIH_STATUS		0x0e
#define SIH_GO			0x0f
#define SIH_WAVESEQ		0x10
#define SIH_WAVELOOP		0x18
#define SIH_RAM_BASE		0x20
#define SIH_FIFO_CFG		0x22
#define SIH_FIFO_CLEAR		0x26
#define SIH_RTP_THRESHOLD	0x27
#define SIH_RAM_ADDR		0x28
#define SIH_RAM_DATA		0x2a
#define SIH_RTP_DATA		0x2b
#define SIH_BOOST		0x43
#define SIH_F0_TRIM		0x6b
#define SIH_TRACKING_PERIOD	0xda
#define SIH_STANDBY		BIT(0)
#define SIH_STATUS_STATE_MASK	GENMASK(5, 2)
#define SIH_STATUS_RTP_STATE	(2 << 2)
#define SIH_FIFO_FULL		BIT(7)
#define SIH_INT_FAULTS		GENMASK(7, 5)
#define SIH_INT_DONE		BIT(2)
#define SIH_INT_FIFO_EMPTY	BIT(1)
#define SIH_RAM_INIT		BIT(7)
#define SIH_RAM_GO		BIT(0)
#define SIH_RTP_GO		BIT(1)
#define SIH_CONT_GO		BIT(2)
#define SIH_TRACK_F0		BIT(0)
#define SIH_STOP		BIT(4)
#define SIH_TRACKING_F0_COEFF	1966080000U
#define SIH_EFFECT_SLOTS	32
#define SIH_CUSTOM_SIZE		SZ_64K
#define SIH_XFER_SIZE		256
#define SIH_RAM_FIRMWARE	"aw8697_haptic.bin"

struct sih_play_request {
	int slot;
	u16 selector;
	u16 duration;
	u8 level;
	bool loop;
	bool run;
};

struct sih6887 {
	struct i2c_client *client;
	struct regmap *map;
	struct gpio_desc *reset;
	struct mutex io_lock;
	spinlock_t request_lock;
	struct work_struct play_work;
	struct work_struct gain_work;
	struct delayed_work stop_work;
	struct sih_play_request pending;
	unsigned int gain;
	u8 effect_level;
	unsigned int f0;
	unsigned long stop_at;
	bool running;
	bool streaming;
	bool stream_armed;
	bool stream_waiting;
	bool suspended;
	wait_queue_head_t stream_wait;
	u32 stream_epoch;
	unsigned int stream_space;
	u16 base;
	u16 wave_count;
	u16 boundary;
	u16 custom_id;
	u16 selectors[SIH_EFFECT_SLOTS];
	u16 wave_ms[127];
	const struct firmware *rtp;
	size_t rtp_pos;
	struct kfifo stream;
	u8 tx[1 + SIH_XFER_SIZE];
};

static const struct regmap_config sih_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static int sih_write_samples(struct sih6887 *sih, u8 reg, const u8 *data, size_t len)
{
	int ret;

	sih->tx[0] = reg;
	if (data != sih->tx + 1)
		memcpy(sih->tx + 1, data, len);
	ret = i2c_master_send(sih->client, sih->tx, len + 1);
	return ret < 0 ? ret : ret != len + 1 ? -EIO : 0;
}

static int sih_program_tuning(struct sih6887 *sih, u32 boost)
{
	int ret;

	ret = regmap_multi_reg_write(sih->map, sih_0809_tuning,
				     ARRAY_SIZE(sih_0809_tuning));
	if (ret)
		return ret;

	/* Rothko's 0809 DT requests 9.5 V and the matching analog boost range. */
	ret = regmap_write(sih->map, SIH_BOOST, (boost - 35) * 1000 / 625);
	if (ret)
		return ret;
	ret = regmap_update_bits(sih->map, 0x42, 0x0f, 0x06);
	if (ret)
		return ret;
	ret = regmap_update_bits(sih->map, 0x45, 0xee, 0x44);
	if (ret)
		return ret;
	return regmap_update_bits(sih->map, 0x46, 0x60, 0x40);
}

/* The tracking period is little-endian. The HAL expects F0 in tenths of Hz. */
static int sih_measure_f0(struct sih6887 *sih)
{
	unsigned int status, period;
	u8 raw[3];
	int ret;

	ret = regmap_write(sih->map, SIH_F0_TRIM, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(sih->map, SIH_STATE_CTRL, SIH_TRACK_F0, 0);
	if (ret)
		return ret;
	ret = regmap_read(sih->map, SIH_INT, &status);
	if (ret)
		return ret;
	ret = regmap_write(sih->map, SIH_GO, SIH_CONT_GO);
	if (ret)
		return ret;
	usleep_range(2000, 2500);
	ret = regmap_read_poll_timeout(sih->map, SIH_STATUS, status,
				       status & SIH_STANDBY, 2000, 500000);
	if (ret) {
		regmap_write(sih->map, SIH_GO, SIH_STOP);
		return ret;
	}
	ret = regmap_read(sih->map, SIH_INT, &status);
	if (ret)
		return ret;
	ret = regmap_bulk_read(sih->map, SIH_TRACKING_PERIOD, raw, sizeof(raw));
	if (ret)
		return ret;
	period = get_unaligned_le24(raw);
	if (!period)
		return -ENODATA;
	sih->f0 = SIH_TRACKING_F0_COEFF / period;
	return 0;
}

static int sih_load_ram(struct sih6887 *sih)
{
	const struct firmware *fw;
	unsigned int i, first, end;
	u16 checksum = 0, base, ae, af;
	u8 fifo[3];
	int ret, exit_ret;

	ret = request_firmware_direct(&fw, SIH_RAM_FIRMWARE, &sih->client->dev);
	if (ret)
		return ret;
	ret = -EINVAL;
	if (fw->size < 9 || fw->size > SZ_8K)
		goto out;
	for (i = 2; i < fw->size; i++)
		checksum += fw->data[i];
	base = get_unaligned_be16(fw->data + 2);
	first = get_unaligned_be16(fw->data + 5);
	if (checksum != get_unaligned_be16(fw->data) || base < 256 ||
	    base > SZ_4K || first <= base || (first - base - 1) % 4)
		goto out;

	sih->wave_count = (first - base - 1) / 4;
	if (sih->wave_count <= sih->boundary ||
	    sih->wave_count > ARRAY_SIZE(sih->wave_ms) ||
	    5 + 4 * sih->wave_count > fw->size)
		goto out;
	for (i = 0; i < sih->wave_count; i++) {
		first = get_unaligned_be16(fw->data + 5 + 4 * i);
		end = get_unaligned_be16(fw->data + 7 + 4 * i);
		if (end < first || end >= base + fw->size - 4)
			goto out;
		/* The stock wave file plays at 24 kHz. */
		sih->wave_ms[i] = DIV_ROUND_UP(end - first + 1, 24);
	}

	ret = regmap_update_bits(sih->map, SIH_SYSCTRL1, SIH_RAM_INIT, SIH_RAM_INIT);
	if (ret)
		goto out;
	ae = base / 2;
	af = base - base / 4;
	fifo[0] = af;
	fifo[1] = ae;
	fifo[2] = (af >> 8) << 4 | (ae >> 8);
	ret = regmap_bulk_write(sih->map, SIH_RAM_BASE, fw->data + 2, 2);
	if (!ret)
		ret = regmap_bulk_write(sih->map, SIH_FIFO_CFG, fifo, sizeof(fifo));
	if (!ret)
		ret = regmap_bulk_write(sih->map, SIH_RAM_ADDR, fw->data + 2, 2);
	for (i = 4; !ret && i < fw->size; i += SIH_XFER_SIZE)
		ret = sih_write_samples(sih, SIH_RAM_DATA, fw->data + i,
					min_t(size_t, fw->size - i, SIH_XFER_SIZE));
	exit_ret = regmap_update_bits(sih->map, SIH_SYSCTRL1, SIH_RAM_INIT, 0);
	if (!ret)
		ret = exit_ret;
	if (!ret)
		sih->base = base;
out:
	release_firmware(fw);
	return ret;
}

static u8 sih_ff_level(u16 magnitude)
{
	if (magnitude >= 0x7fff)
		return 0x80;
	if (magnitude < 0x4000)
		return 0x1e;

	return max_t(u8, 0x1e, (magnitude - 0x3fff) >> 7);
}

static void sih_stream_wake(struct sih6887 *sih)
{
	WRITE_ONCE(sih->stream_space, kfifo_avail(&sih->stream));
	wake_up_interruptible(&sih->stream_wait);
}

static void sih_stop_hw(struct sih6887 *sih, bool disarm)
{
	unsigned int status;

	regmap_update_bits(sih->map, SIH_INT_MASK, SIH_INT_FIFO_EMPTY, 0);
	if (sih->running && !regmap_write(sih->map, SIH_GO, SIH_STOP))
		regmap_read_poll_timeout(sih->map, SIH_STATUS, status,
					 status & SIH_STANDBY, 1000, 30000);
	release_firmware(sih->rtp);
	sih->rtp = NULL;
	sih->running = false;
	sih->streaming = false;
	sih->stop_at = 0;
	if (disarm) {
		sih->stream_armed = false;
		sih->stream_waiting = false;
		kfifo_reset(&sih->stream);
		WRITE_ONCE(sih->stream_epoch, sih->stream_epoch + 1);
		sih_stream_wake(sih);
	}
}

static void sih_stop(struct sih6887 *sih)
{
	sih_stop_hw(sih, true);
}

static int sih_fill_fifo(struct sih6887 *sih)
{
	unsigned int status;
	size_t len;
	int ret = 0;

	for (unsigned int i = 0; i < sih->base / SIH_XFER_SIZE; i++) {
		ret = regmap_read(sih->map, SIH_STATUS, &status);
		if (ret || (status & SIH_FIFO_FULL))
			break;
		if (sih->streaming) {
			len = kfifo_out(&sih->stream, sih->tx + 1, SIH_XFER_SIZE);
			if (len)
				ret = sih_write_samples(sih, SIH_RTP_DATA, sih->tx + 1, len);
		} else {
			len = min_t(size_t, SIH_XFER_SIZE, sih->rtp->size - sih->rtp_pos);
			if (len) {
				ret = sih_write_samples(sih, SIH_RTP_DATA,
							sih->rtp->data + sih->rtp_pos, len);
				if (!ret)
					sih->rtp_pos += len;
			}
		}
		if (ret)
			break;
		if (!len)
			break;
	}
	if (sih->streaming)
		sih_stream_wake(sih);
	if (ret)
		return ret;
	if ((sih->streaming && kfifo_is_empty(&sih->stream)) ||
	    (sih->rtp && sih->rtp_pos == sih->rtp->size))
		return regmap_update_bits(sih->map, SIH_INT_MASK, SIH_INT_FIFO_EMPTY, 0);
	return regmap_update_bits(sih->map, SIH_INT_MASK,
				  SIH_INT_FIFO_EMPTY, SIH_INT_FIFO_EMPTY);
}

static int sih_start_rtp(struct sih6887 *sih)
{
	unsigned int status;
	int ret;

	ret = regmap_write(sih->map, SIH_FIFO_CLEAR, 1);
	if (!ret)
		ret = regmap_write(sih->map, SIH_RTP_THRESHOLD, 5);
	if (!ret)
		ret = regmap_read(sih->map, SIH_INT, &status);
	if (!ret)
		ret = regmap_update_bits(sih->map, SIH_INT_MASK,
					 SIH_INT_FIFO_EMPTY, 0);
	if (!ret)
		ret = regmap_write(sih->map, SIH_GO, SIH_RTP_GO);
	if (!ret)
		ret = regmap_read_poll_timeout(sih->map, SIH_STATUS, status,
					       (status & SIH_STATUS_STATE_MASK) ==
					       SIH_STATUS_RTP_STATE, 200, 10000);
	if (ret)
		return ret;
	sih->running = true;
	return sih_fill_fifo(sih);
}

static irqreturn_t sih_irq(int irq, void *arg)
{
	struct sih6887 *sih = arg;
	unsigned int ints;

	mutex_lock(&sih->io_lock);
	if (!regmap_read(sih->map, SIH_INT, &ints)) {
		if (ints & SIH_INT_FAULTS) {
			sih_stop(sih);
		} else if (ints & SIH_INT_DONE) {
			if (sih->streaming && sih->stream_armed) {
				regmap_update_bits(sih->map, SIH_INT_MASK,
						   SIH_INT_FIFO_EMPTY, 0);
				sih->running = false;
				sih->streaming = false;
				sih->stream_waiting = true;
				sih_stream_wake(sih);
				if (!kfifo_is_empty(&sih->stream)) {
					sih->stream_waiting = false;
					sih->streaming = true;
					if (sih_start_rtp(sih))
						sih_stop(sih);
				}
			} else {
				sih_stop_hw(sih, false);
			}
		} else if ((ints & SIH_INT_FIFO_EMPTY) && (sih->rtp || sih->streaming) &&
			   sih_fill_fifo(sih)) {
			sih_stop(sih);
		}
	}
	mutex_unlock(&sih->io_lock);
	return IRQ_HANDLED;
}

static int sih_apply_gain(struct sih6887 *sih)
{
	return regmap_write(sih->map, SIH_GAIN, sih->effect_level);
}

static int sih_start(struct sih6887 *sih, const struct sih_play_request *request)
{
	unsigned int status, wave;
	u16 selector = request->selector;
	int ret;

	sih->effect_level = request->level;
	ret = sih_apply_gain(sih);
	if (ret)
		return ret;
	ret = regmap_read(sih->map, SIH_INT, &status);
	if (ret)
		return ret;
	if (request->loop || selector < sih->boundary) {
		wave = selector + 1;
		ret = regmap_write(sih->map, SIH_WAVESEQ, wave);
		if (!ret)
			ret = regmap_write(sih->map, SIH_WAVESEQ + 1, 0);
		if (!ret)
			ret = regmap_write(sih->map, SIH_WAVELOOP,
					   request->loop ? 0xf0 : 0);
		if (ret)
			return ret;
		ret = regmap_write(sih->map, SIH_GO, SIH_RAM_GO);
		if (!ret)
			sih->running = true;
		return ret;
	}

	if (selector == sih->custom_id) {
		if (!sih->stream_armed)
			return -EPIPE;
		if (kfifo_is_empty(&sih->stream)) {
			sih->stream_waiting = true;
			return 0;
		}
		sih->streaming = true;
	} else {
		ret = request_firmware_direct(&sih->rtp,
					      rothko_haptic_rtp_names[selector - sih->boundary],
					      &sih->client->dev);
		if (ret)
			return ret;
		if (!sih->rtp->size)
			return -ENODATA;
		sih->rtp_pos = 0;
	}
	return sih_start_rtp(sih);
}

static void sih_play_work(struct work_struct *work)
{
	struct sih6887 *sih = container_of(work, struct sih6887, play_work);
	struct sih_play_request request;
	bool keep_stream;
	int ret;

	spin_lock_irq(&sih->request_lock);
	request = sih->pending;
	spin_unlock_irq(&sih->request_lock);
	keep_stream = request.run && !request.loop && request.selector == sih->custom_id;
	mutex_lock(&sih->io_lock);
	sih_stop_hw(sih, !keep_stream);
	if (!request.run || sih->suspended)
		goto out;

	ret = sih_start(sih, &request);
	if (ret) {
		sih_stop(sih);
		dev_err_ratelimited(&sih->client->dev, "effect %u failed: %d\n",
				    request.selector, ret);
	} else if (request.duration) {
		sih->stop_at = jiffies + msecs_to_jiffies(request.duration);
		mod_delayed_work(system_wq, &sih->stop_work,
				 msecs_to_jiffies(request.duration));
	}
out:
	mutex_unlock(&sih->io_lock);
}

static void sih_stop_work(struct work_struct *work)
{
	struct sih6887 *sih = container_of(to_delayed_work(work), struct sih6887, stop_work);

	mutex_lock(&sih->io_lock);
	if (sih->stop_at && time_after_eq(jiffies, sih->stop_at))
		sih_stop(sih);
	mutex_unlock(&sih->io_lock);
}

static int sih_upload(struct input_dev *input, struct ff_effect *effect, struct ff_effect *old)
{
	struct sih6887 *sih = input_get_drvdata(input);
	s16 selector = sih->boundary;

	if (effect->type == FF_PERIODIC) {
		s16 data[3];
		unsigned int ms;

		if (effect->u.periodic.waveform != FF_CUSTOM ||
		    !effect->u.periodic.custom_len)
			return -EINVAL;
		if (get_user(selector, effect->u.periodic.custom_data))
			return -EFAULT;
		if (selector < 0 || selector > sih->custom_id)
			return -EINVAL;
		ms = selector < sih->boundary ? sih->wave_ms[selector] : 30000;
		if (effect->u.periodic.custom_len >= ARRAY_SIZE(data)) {
			data[0] = selector;
			data[1] = ms / 1000;
			data[2] = ms % 1000;
			if (copy_to_user(effect->u.periodic.custom_data, data, sizeof(data)))
				return -EFAULT;
		}
		if (selector == sih->custom_id) {
			mutex_lock(&sih->io_lock);
			sih_stop(sih);
			sih->stream_armed = true;
			sih_stream_wake(sih);
			mutex_unlock(&sih->io_lock);
		}
	}

	WRITE_ONCE(sih->selectors[effect->id], selector);
	return 0;
}

static void sih_queue(struct sih6887 *sih, const struct sih_play_request *request)
{
	unsigned long flags;

	spin_lock_irqsave(&sih->request_lock, flags);
	if (request->run || request->slot == sih->pending.slot) {
		sih->pending = *request;
		schedule_work(&sih->play_work);
	}
	spin_unlock_irqrestore(&sih->request_lock, flags);
}

static int sih_playback(struct input_dev *input, int slot, int value)
{
	struct sih6887 *sih = input_get_drvdata(input);
	const struct ff_effect *effect = &input->ff->effects[slot];
	struct sih_play_request request = {
		.slot = slot,
		.selector = READ_ONCE(sih->selectors[slot]),
		.loop = effect->type != FF_PERIODIC,
		.run = value > 0,
	};
	u16 magnitude;

	if (effect->type == FF_RUMBLE) {
		magnitude = max(effect->u.rumble.strong_magnitude, effect->u.rumble.weak_magnitude);
		request.level = DIV_ROUND_CLOSEST(magnitude * 0x80, U16_MAX);
	} else {
		magnitude = effect->type == FF_CONSTANT ? abs(effect->u.constant.level) :
			    (u16)effect->u.periodic.magnitude;
		request.level = sih_ff_level(magnitude);
	}
	if (request.loop)
		request.duration = effect->replay.length;
	sih_queue(sih, &request);
	return 0;
}

static void sih_gain_work(struct work_struct *work)
{
	struct sih6887 *sih = container_of(work, struct sih6887, gain_work);
	u8 level = sih_ff_level(READ_ONCE(sih->gain));
	int ret;

	mutex_lock(&sih->io_lock);
	sih->effect_level = level;
	ret = sih_apply_gain(sih);
	mutex_unlock(&sih->io_lock);
	if (ret)
		dev_err_ratelimited(&sih->client->dev, "set gain failed: %d\n", ret);
}

static void sih_set_gain(struct input_dev *input, u16 gain)
{
	struct sih6887 *sih = input_get_drvdata(input);

	WRITE_ONCE(sih->gain, gain);
	schedule_work(&sih->gain_work);
}

static int sih_erase(struct input_dev *input, int slot)
{
	struct sih6887 *sih = input_get_drvdata(input);
	unsigned long flags;
	bool was_pending;
	u16 selector;

	spin_lock_irqsave(&sih->request_lock, flags);
	was_pending = sih->pending.slot == slot;
	if (was_pending) {
		sih->pending.slot = -1;
		sih->pending.run = false;
	}
	spin_unlock_irqrestore(&sih->request_lock, flags);

	selector = READ_ONCE(sih->selectors[slot]);
	WRITE_ONCE(sih->selectors[slot], 0);
	if (was_pending)
		cancel_delayed_work_sync(&sih->stop_work);

	mutex_lock(&sih->io_lock);
	if (was_pending || selector == sih->custom_id)
		sih_stop(sih);
	mutex_unlock(&sih->io_lock);
	return 0;
}

static ssize_t custom_wave_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct sih6887 *sih = dev_get_drvdata(dev);
	unsigned int free;

	mutex_lock(&sih->io_lock);
	free = kfifo_avail(&sih->stream);
	mutex_unlock(&sih->io_lock);
	/* The vendor HAL tokenizes this record on semicolons. */
	return sysfs_emit(buf, "period_size=%u;max_size=%u;free_size=%u;custom_wave_id=%u;",
			  sih->base / 4, SIH_CUSTOM_SIZE, free, sih->custom_id);
}

static ssize_t custom_wave_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct sih6887 *sih = dev_get_drvdata(dev);
	ssize_t ret;
	u32 epoch;

	if (!count)
		return 0;
	if (count > SIH_CUSTOM_SIZE)
		return -EMSGSIZE;

	mutex_lock(&sih->io_lock);
	epoch = sih->stream_epoch;
	while (sih->stream_armed && sih->stream_epoch == epoch &&
	       kfifo_avail(&sih->stream) < count) {
		mutex_unlock(&sih->io_lock);
		ret = wait_event_interruptible_timeout(sih->stream_wait,
			READ_ONCE(sih->stream_epoch) != epoch ||
			READ_ONCE(sih->stream_space) >= count, msecs_to_jiffies(1000));
		if (ret <= 0)
			return ret ?: -ETIMEDOUT;
		mutex_lock(&sih->io_lock);
	}
	if (!sih->stream_armed || sih->stream_epoch != epoch) {
		ret = -EPIPE;
		goto unlock;
	}
	kfifo_in(&sih->stream, buf, count);
	sih_stream_wake(sih);
	if (sih->stream_waiting) {
		sih->stream_waiting = false;
		sih->streaming = true;
		ret = sih_start_rtp(sih);
		if (ret)
			sih_stop(sih);
		else
			ret = count;
	} else if (sih->streaming) {
		ret = sih_fill_fifo(sih);
		if (ret)
			sih_stop(sih);
		else
			ret = count;
	} else {
		ret = count;
	}
unlock:
	mutex_unlock(&sih->io_lock);
	return ret;
}
static DEVICE_ATTR_RW(custom_wave);

static ssize_t f0_value_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct sih6887 *sih = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", sih->f0);
}
static DEVICE_ATTR_RO(f0_value);

static struct attribute *sih_attrs[] = {
	&dev_attr_custom_wave.attr,
	&dev_attr_f0_value.attr,
	NULL,
};
ATTRIBUTE_GROUPS(sih);

static void sih_cleanup(void *data)
{
	struct sih6887 *sih = data;

	cancel_work_sync(&sih->play_work);
	cancel_work_sync(&sih->gain_work);
	cancel_delayed_work_sync(&sih->stop_work);
	mutex_lock(&sih->io_lock);
	sih_stop(sih);
	mutex_unlock(&sih->io_lock);
	kfifo_free(&sih->stream);
}

static int sih_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct input_dev *input;
	struct sih6887 *sih;
	struct gpio_desc *irq_gpio;
	struct pinctrl *pins;
	u32 boundary, effects, boost, f0;
	unsigned int chip;
	const char *lra;
	int irq, ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("buyaoqipianwo\n");
		pr_info("wbanidanglezuihaodepengyou weiyidepengyou\n");
		}
	}
	if (device_property_read_string(dev, "lra_name", &lra) || strcmp(lra, "0809") ||
	    device_property_read_u32(dev, "vib_effect_id_boundary", &boundary) ||
	    device_property_read_u32(dev, "vib_effect_max", &effects) ||
	    device_property_read_u32(dev, "vib_f0_pre", &f0) || !f0 ||
	    device_property_read_u32(dev, "vib_bst_vol_default", &boost) ||
	    boundary != 10 || effects != boundary + ARRAY_SIZE(rothko_haptic_rtp_names) ||
	    boost <= 90 || boost > 100)
		return -EINVAL;
	sih = devm_kzalloc(dev, sizeof(*sih), GFP_KERNEL);
	if (!sih)
		return -ENOMEM;

	sih->client = client;
	sih->boundary = boundary;
	sih->custom_id = effects;
	sih->f0 = f0;
	sih->gain = U16_MAX;
	sih->pending.slot = -1;
	mutex_init(&sih->io_lock);
	spin_lock_init(&sih->request_lock);
	init_waitqueue_head(&sih->stream_wait);
	INIT_WORK(&sih->play_work, sih_play_work);
	INIT_WORK(&sih->gain_work, sih_gain_work);
	INIT_DELAYED_WORK(&sih->stop_work, sih_stop_work);
	i2c_set_clientdata(client, sih);

	sih->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(sih->reset))
		return dev_err_probe(dev, PTR_ERR(sih->reset), "reset GPIO\n");
	usleep_range(1000, 1500);
	gpiod_set_raw_value_cansleep(sih->reset, 1);
	usleep_range(3500, 4000);
	sih->map = devm_regmap_init_i2c(client, &sih_regmap);
	if (IS_ERR(sih->map))
		return PTR_ERR(sih->map);
	ret = regmap_read(sih->map, SIH_ID, &chip);
	if (ret || chip != 0x87)
		return dev_err_probe(dev, ret ?: -ENODEV, "SIH6887 chip ID\n");
	ret = regmap_write(sih->map, SIH_ID, 0xaa);
	if (ret)
		return ret;
	usleep_range(3500, 4000);
	ret = sih_program_tuning(sih, boost);
	if (ret)
		return dev_err_probe(dev, ret, "SIH6887 tuning\n");
	ret = sih_measure_f0(sih);
	if (ret)
		dev_warn(dev, "F0 measurement failed (%d), using DT value %u\n",
			 ret, sih->f0);
	ret = sih_load_ram(sih);
	if (ret)
		return dev_err_probe(dev, ret, "SIH6887 waveform initialization\n");

	pins = devm_pinctrl_get_select(dev, "sih_interrupt_active");
	if (IS_ERR(pins))
		return dev_err_probe(dev, PTR_ERR(pins), "interrupt pin state\n");
	irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio))
		return dev_err_probe(dev, PTR_ERR(irq_gpio), "interrupt GPIO\n");
	irq = gpiod_to_irq(irq_gpio);
	if (irq < 0)
		return irq;
	ret = kfifo_alloc(&sih->stream, SIH_CUSTOM_SIZE, GFP_KERNEL);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, sih_cleanup, sih);
	if (ret)
		return ret;
	ret = regmap_write(sih->map, SIH_INT_MASK, SIH_INT_FAULTS | SIH_INT_DONE);
	if (ret)
		return ret;
	ret = devm_request_threaded_irq(dev, irq, NULL, sih_irq,
				       IRQF_TRIGGER_FALLING | IRQF_ONESHOT, "sih_haptic", sih);
	if (ret)
		return dev_err_probe(dev, ret, "SIH6887 interrupt\n");

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	input->name = "si_haptic";
	input->id.bustype = BUS_I2C;
	input_set_drvdata(input, sih);
	input_set_capability(input, EV_FF, FF_CONSTANT);
	input_set_capability(input, EV_FF, FF_RUMBLE);
	input_set_capability(input, EV_FF, FF_PERIODIC);
	input_set_capability(input, EV_FF, FF_CUSTOM);
	input_set_capability(input, EV_FF, FF_GAIN);
	ret = input_ff_create(input, SIH_EFFECT_SLOTS);
	if (ret)
		return ret;
	input->ff->upload = sih_upload;
	input->ff->playback = sih_playback;
	input->ff->set_gain = sih_set_gain;
	input->ff->erase = sih_erase;
	ret = input_register_device(input);
	if (ret)
		return ret;

	dev_info(dev, "SIH6887 0809 ready, %u RAM waveforms, F0 %u (0.1 Hz)\n",
		 sih->wave_count, sih->f0);
	return 0;
}

static int sih_suspend(struct device *dev)
{
	struct sih6887 *sih = dev_get_drvdata(dev);

	mutex_lock(&sih->io_lock);
	sih->suspended = true;
	sih_stop(sih);
	mutex_unlock(&sih->io_lock);
	return 0;
}

static int sih_resume(struct device *dev)
{
	struct sih6887 *sih = dev_get_drvdata(dev);

	mutex_lock(&sih->io_lock);
	sih->suspended = false;
	mutex_unlock(&sih->io_lock);
	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(sih_pm_ops, sih_suspend, sih_resume);

static const struct of_device_id sih_of_match[] = {
	{ .compatible = "silicon,sih_haptic_688X" },
	{ }
};
MODULE_DEVICE_TABLE(of, sih_of_match);

static struct i2c_driver sih_driver = {
	.driver = {
		.name = "sih_haptic_688X",
		.of_match_table = sih_of_match,
		.dev_groups = sih_groups,
		.pm = pm_sleep_ptr(&sih_pm_ops),
	},
	.probe = sih_probe,
};
module_i2c_driver(sih_driver);

MODULE_FIRMWARE(SIH_RAM_FIRMWARE);
MODULE_DESCRIPTION("Rothko SIH6887 haptic controller");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
