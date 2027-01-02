// SPDX-License-Identifier: GPL-2.0-only
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Awinic AW86927 haptic motor driver for rothko 6.18 by woaphone.
 */
/*
 * Copyright (C) 2025 Griffin Kroah-Hartman <griffin.kroah@fairphone.com>
 *
 * Partially based on vendor driver:
 *	Copyright (c) 2021 AWINIC Technology CO., LTD
 *
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/pinctrl/consumer.h>
#include <linux/property.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/wait.h>

#include "../rothko-haptic-rtp.h"
#include <linux/rothko_hwid.h>

#define AW86927_RSTCFG_REG			0x00
#define AW86927_RSTCFG_SOFTRST			0xaa

#define AW86927_SYSST_REG			0x01
#define AW86927_SYSST_FF_AFS			BIT(3)

#define AW86927_SYSINT_REG			0x02
#define AW86927_SYSINT_BST_SCPI			BIT(7)
#define AW86927_SYSINT_BST_OVPI			BIT(6)
#define AW86927_SYSINT_UVLI			BIT(5)
#define AW86927_SYSINT_FF_AEI			BIT(4)
#define AW86927_SYSINT_FF_AFI			BIT(3)
#define AW86927_SYSINT_OCDI			BIT(2)
#define AW86927_SYSINT_OTI			BIT(1)
#define AW86927_SYSINT_DONEI			BIT(0)
/* BST_OVPI is a transient boost over-voltage blip on RAM/RTP starts;
 * it must not kill RTP playback. SCP/OCD/UVLO/OT remain fatal. */
#define AW86927_SYSINT_RTP_FAULTS		(AW86927_SYSINT_BST_SCPI | \
	AW86927_SYSINT_UVLI | \
	AW86927_SYSINT_OCDI | AW86927_SYSINT_OTI)

#define AW86927_SYSINTM_REG			0x03
#define AW86927_SYSINTM_BST_OVPM		BIT(6)
#define AW86927_SYSINTM_FF_AEM			BIT(4)
#define AW86927_SYSINTM_FF_AFM			BIT(3)
#define AW86927_SYSINTM_DONEM			BIT(0)

#define AW86927_PLAYCFG1_REG			0x06
#define AW86927_PLAYCFG1_BST_MODE_MASK		GENMASK(7, 7)
#define AW86927_PLAYCFG1_BST_MODE_BOOST		BIT(7)
#define AW86927_PLAYCFG1_BST_VOUT_VREFSET_MASK	GENMASK(6, 0)
#define AW86927_ROTHKO_BOOST_MAX		0x64
#define AW86927_ROTHKO_GAIN_MAX		0x7c
#define AW86927_MAX_EFFECTS		32
#define AW86927_RTP_QUEUE_SIZE		8192
#define AW86927_RTP_CHUNK_SIZE		128
/* Safety cap for looping effects with replay.length == 0 (FF_CONSTANT
 * otherwise sets SEQ1LOOP_INFINITELY with no stop work armed). */
#define AW86927_CONSTANT_MAX_MS		30000
#define AW86927_RAM_FIRMWARE		"aw8697_haptic.bin"

#define AW86927_PLAYCFG2_REG			0x07

#define AW86927_PLAYCFG3_REG			0x08
#define AW86927_PLAYCFG3_AUTO_BST_MASK		GENMASK(4, 4)
#define AW86927_PLAYCFG3_AUTO_BST_DISABLE	0
#define AW86927_PLAYCFG3_AUTO_BST_ENABLE	1
#define AW86927_PLAYCFG3_BRK_EN			BIT(2)
#define AW86927_PLAYCFG3_PLAY_MODE_MASK		GENMASK(1, 0)
#define AW86927_PLAYCFG3_PLAY_MODE_RAM		0
#define AW86927_PLAYCFG3_PLAY_MODE_RTP		1
#define AW86927_PLAYCFG3_PLAY_MODE_CONT		2

#define AW86927_PLAYCFG4_REG			0x09
#define AW86927_PLAYCFG4_STOP			BIT(1)
#define AW86927_PLAYCFG4_GO			BIT(0)

#define AW86927_WAVCFG1_REG			0x0a
#define AW86927_WAVCFG1_WAVSEQ1_MASK		GENMASK(6, 0)

#define AW86927_WAVCFG2_REG			0x0b
#define AW86927_WAVCFG2_WAVSEQ2_MASK		GENMASK(6, 0)

#define AW86927_WAVCFG9_REG			0x12
#define AW86927_WAVCFG9_SEQ1LOOP_MASK		GENMASK(7, 4)
#define AW86927_WAVCFG9_SEQ1LOOP_INFINITELY	0x0f

#define AW86927_CONTCFG1_REG			0x18
#define AW86927_CONTCFG1_BRK_BST_MD_MASK	GENMASK(6, 6)
#define AW86927_CONTCFG1_F0_DET			BIT(5)
#define AW86927_CONTCFG3_REG			0x1a

#define AW86927_CONTCFG5_REG			0x1c
#define AW86927_CONTCFG5_BST_BRK_GAIN_MASK	GENMASK(7, 4)
#define AW86927_CONTCFG5_BRK_GAIN_MASK		GENMASK(3, 0)

#define AW86927_CONTCFG6_REG			0x1d
#define AW86927_CONTCFG6_TRACK_EN		BIT(7)
#define AW86927_CONTCFG7_REG			0x1e
#define AW86927_CONTCFG8_REG			0x1f
#define AW86927_CONTCFG9_REG			0x20

#define AW86927_CONTCFG10_REG			0x21
#define AW86927_CONTCFG10_BRK_TIME_MASK		GENMASK(7, 0)
#define AW86927_CONTCFG10_BRK_TIME_DEFAULT	8

#define AW86927_CONTCFG11_REG			0x22
#define AW86927_CONTCFG13_REG			0x24
#define AW86927_CONTCFG13_TSET_MASK		GENMASK(7, 4)
#define AW86927_CONTCFG13_BEME_SET_MASK		GENMASK(3, 0)
#define AW86927_LRA_F0_H_REG			0x25
#define AW86927_F0_COUNTER_HZ			384000

#define AW86927_BASEADDRH_REG			0x2d
#define AW86927_BASEADDRL_REG			0x2e
#define AW86927_RTPCFG3_REG			0x2f
#define AW86927_RTPDATA_REG			0x32

#define AW86927_GLBRD5_REG			0x3f
#define AW86927_GLBRD5_STATE_MASK		GENMASK(3, 0)
#define AW86927_GLBRD5_STATE_STANDBY		0
#define AW86927_GLBRD5_STATE_RTP_GO		8

#define AW86927_RAMADDRH_REG			0x40

#define AW86927_RAMADDRL_REG			0x41

#define AW86927_RAMDATA_REG			0x42

#define AW86927_SYSCTRL3_REG			0x45
#define AW86927_SYSCTRL3_STANDBY_MASK           GENMASK(5, 5)
#define AW86927_SYSCTRL3_STANDBY_ON             1
#define AW86927_SYSCTRL3_STANDBY_OFF            0
#define AW86927_SYSCTRL3_EN_RAMINIT_MASK        GENMASK(2, 2)
#define AW86927_SYSCTRL3_EN_RAMINIT_ON          1
#define AW86927_SYSCTRL3_EN_RAMINIT_OFF         0

#define AW86927_SYSCTRL4_REG			0x46
#define AW86927_SYSCTRL4_WAVDAT_MODE_MASK	GENMASK(6, 5)
#define AW86927_SYSCTRL4_WAVDAT_24K		0
#define AW86927_SYSCTRL4_INT_EDGE_MODE_MASK	GENMASK(4, 4)
#define AW86927_SYSCTRL4_INT_EDGE_MODE_POS	0
#define AW86927_SYSCTRL4_INT_MODE_MASK		GENMASK(3, 3)
#define AW86927_SYSCTRL4_INT_MODE_EDGE		1
#define AW86927_SYSCTRL4_GAIN_BYPASS_MASK	GENMASK(0, 0)

#define AW86927_PWMCFG1_REG			0x48
#define AW86927_PWMCFG1_PRC_EN_MASK		GENMASK(7, 7)
#define AW86927_PWMCFG1_PRC_DISABLE		0

#define AW86927_PWMCFG3_REG			0x4a
#define AW86927_PWMCFG3_PR_EN_MASK		GENMASK(7, 7)
#define AW86927_PWMCFG3_PRCTIME_MASK		GENMASK(6, 0)

#define AW86927_PWMCFG4_REG			0x4b
#define AW86927_PWMCFG4_PRTIME_MASK		GENMASK(7, 0)

#define AW86927_VBATCTRL_REG			0x4c
#define AW86927_VBATCTRL_VBAT_MODE_MASK		GENMASK(6, 6)
#define AW86927_VBATCTRL_VBAT_MODE_SW		0

#define AW86927_DETCFG1_REG			0x4d
#define AW86927_DETCFG1_DET_GO_MASK		GENMASK(1, 0)
#define AW86927_DETCFG1_DET_GO_DET_SEQ0		1
#define AW86927_DETCFG1_DET_GO_NA		0

#define AW86927_DETCFG2_REG			0x4e
#define AW86927_DETCFG2_DET_SEQ0_MASK		GENMASK(6, 3)
#define AW86927_DETCFG2_DET_SEQ0_VBAT		0
#define AW86927_DETCFG2_D2S_GAIN_MASK		GENMASK(2, 0)
#define AW86927_DETCFG2_D2S_GAIN_10		4

#define AW86927_CHIPIDH_REG			0x57
#define AW86927_CHIPIDL_REG			0x58
#define AW86927_CHIPID				0x9270

#define AW86927_TMCFG_REG			0x5b
#define AW86927_TMCFG_UNLOCK			0x7d
#define AW86927_TMCFG_LOCK			0x00

#define AW86927_ANACFG11_REG			0x70

#define AW86927_ANACFG12_REG			0x71
#define AW86927_ANACFG12_BST_SKIP_MASK		GENMASK(7, 7)
#define AW86927_ANACFG12_BST_SKIP_SHUTDOWN	1

#define AW86927_ANACFG13_REG			0x72
#define AW86927_ANACFG13_BST_PC_MASK		GENMASK(7, 4)
#define AW86927_ANACFG13_BST_PEAKCUR_3P45A	6

#define AW86927_ANACFG15_REG			0x74
#define AW86927_ANACFG15_BST_PEAK_MODE_MASK	GENMASK(7, 7)
#define AW86927_ANACFG15_BST_PEAK_BACK		1

#define AW86927_ANACFG16_REG			0x75
#define AW86927_ANACFG16_BST_SRC_MASK		GENMASK(4, 4)
#define AW86927_ANACFG16_BST_SRC_3NS		0

enum aw86927_work_mode {
	AW86927_STANDBY_MODE,
	AW86927_RAM_MODE,
	AW86927_RAM_LOOP_MODE,
};

struct aw86927_data {
	struct work_struct play_work;
	struct delayed_work stop_work;
	spinlock_t effect_lock;
	struct mutex io_lock;
	wait_queue_head_t rtp_wait;
	DECLARE_KFIFO(rtp_queue, u8, AW86927_RTP_QUEUE_SIZE);
	struct device *dev;
	struct input_dev *input_dev;
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	u8 waveform[AW86927_MAX_EFFECTS];
	u16 ram_duration_ms[127];
	u8 wave_count, effect_boundary, boost;
	u8 selected_wave, level;
	u16 gain, duration;
	int playing_id;
	u32 f0_value;
	u32 custom_wave_id, rtp_period, rtp_epoch, rtp_space;
	const struct firmware *rtp_firmware;
	size_t rtp_pos;
	u8 rtp_gain;
	bool rtp_armed, rtp_requested, rtp_active, rtp_eof;
	bool running, loop, rtp_effect, play_pending, gain_pending;
};

static const struct regmap_config aw86927_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.cache_type = REGCACHE_NONE,
	.max_register = 0x80,
};

static int aw86927_wait_enter_standby(struct aw86927_data *haptics)
{
	unsigned int reg_val;
	int err;

	err = regmap_read_poll_timeout(haptics->regmap, AW86927_GLBRD5_REG, reg_val,
				       (FIELD_GET(AW86927_GLBRD5_STATE_MASK, reg_val) ==
						AW86927_GLBRD5_STATE_STANDBY),
				       2500, 2500 * 100);

	if (err) {
		dev_err(haptics->dev, "did not enter standby: %d\n", err);
		return err;
	}
	return 0;
}

static int aw86927_play_mode(struct aw86927_data *haptics, u8 play_mode)
{
	int err;

	switch (play_mode) {
	case AW86927_STANDBY_MODE:
		/* Briefly toggle standby, then toggle back to standby off */
		err = regmap_update_bits(haptics->regmap,
					 AW86927_SYSCTRL3_REG,
					 AW86927_SYSCTRL3_STANDBY_MASK,
					 FIELD_PREP(AW86927_SYSCTRL3_STANDBY_MASK,
						    AW86927_SYSCTRL3_STANDBY_ON));
		if (err)
			return err;

		err = regmap_update_bits(haptics->regmap,
					 AW86927_SYSCTRL3_REG,
					 AW86927_SYSCTRL3_STANDBY_MASK,
					 FIELD_PREP(AW86927_SYSCTRL3_STANDBY_MASK,
						    AW86927_SYSCTRL3_STANDBY_OFF));
		if (err)
			return err;

		break;

	case AW86927_RAM_MODE:
	case AW86927_RAM_LOOP_MODE:
		err = regmap_update_bits(haptics->regmap,
					 AW86927_PLAYCFG3_REG,
					 AW86927_PLAYCFG3_PLAY_MODE_MASK,
					 FIELD_PREP(AW86927_PLAYCFG3_PLAY_MODE_MASK,
						    AW86927_PLAYCFG3_PLAY_MODE_RAM));
		if (err)
			return err;

		/* Xiaomi's one-shot RAM mode enables boost. RAM loop bypasses it. */
		err = regmap_update_bits(haptics->regmap, AW86927_PLAYCFG1_REG,
					 AW86927_PLAYCFG1_BST_MODE_MASK,
					 play_mode == AW86927_RAM_MODE ?
					 AW86927_PLAYCFG1_BST_MODE_BOOST : 0);
		if (err)
			return err;

		err = regmap_update_bits(haptics->regmap,
					 AW86927_VBATCTRL_REG,
					 AW86927_VBATCTRL_VBAT_MODE_MASK,
					 FIELD_PREP(AW86927_VBATCTRL_VBAT_MODE_MASK,
						    AW86927_VBATCTRL_VBAT_MODE_SW));
		if (err)
			return err;

		break;
	}

	return 0;
}

static int aw86927_stop(struct aw86927_data *haptics)
{
	int err;

	err = regmap_write(haptics->regmap, AW86927_PLAYCFG4_REG, AW86927_PLAYCFG4_STOP);
	if (err) {
		dev_err(haptics->dev, "Failed to stop playback: %d\n", err);
		return err;
	}

	err = aw86927_wait_enter_standby(haptics);
	if (err) {
		dev_err(haptics->dev, "Failed to enter standby, trying to force it\n");
		err = aw86927_play_mode(haptics, AW86927_STANDBY_MODE);
		if (err)
			return err;
	}

	return 0;
}

static int aw86927_prepare_waveforms(struct aw86927_data *haptics);

static void aw86927_rtp_wake(struct aw86927_data *haptics)
{
	WRITE_ONCE(haptics->rtp_space, kfifo_avail(&haptics->rtp_queue));
	wake_up_interruptible(&haptics->rtp_wait);
}

static int aw86927_rtp_clear(struct aw86927_data *haptics)
{
	bool active = haptics->rtp_active;
	int ret, stop_ret;

	if (!haptics->rtp_armed)
		return 0;
	haptics->rtp_armed = false;
	haptics->rtp_requested = false;
	haptics->rtp_active = false;
	release_firmware(haptics->rtp_firmware);
	haptics->rtp_firmware = NULL;
	WRITE_ONCE(haptics->rtp_eof, false);
	WRITE_ONCE(haptics->rtp_epoch, haptics->rtp_epoch + 1);
	kfifo_reset(&haptics->rtp_queue);
	aw86927_rtp_wake(haptics);
	if (!active)
		return 0;
	ret = regmap_set_bits(haptics->regmap, AW86927_SYSINTM_REG,
			      AW86927_SYSINTM_FF_AEM | AW86927_SYSINTM_DONEM);
	stop_ret = aw86927_stop(haptics);
	return ret ?: stop_ret;
}

/* rtp_clear issues STOP only for an active stream. RAM may still be playing. */
static int aw86927_stop_effect(struct aw86927_data *haptics)
{
	bool active = haptics->rtp_active;
	int ret = aw86927_rtp_clear(haptics);

	if (ret || active)
		return ret;
	return aw86927_stop(haptics);
}

static void aw86927_rtp_abort(struct aw86927_data *haptics)
{
	unsigned long flags;

	aw86927_stop_effect(haptics);
	spin_lock_irqsave(&haptics->effect_lock, flags);
	/* A newer playback request may have arrived during firmware I/O. */
	if (!haptics->play_pending && haptics->rtp_effect) {
		haptics->running = false;
		haptics->playing_id = -1;
	}
	spin_unlock_irqrestore(&haptics->effect_lock, flags);
}

static int aw86927_rtp_feed(struct aw86927_data *haptics)
{
	const struct firmware *fw = haptics->rtp_firmware;
	u8 samples[AW86927_RTP_CHUNK_SIZE];
	size_t remaining = fw ? fw->size - haptics->rtp_pos : kfifo_len(&haptics->rtp_queue);
	unsigned int status, count;
	int ret;

	while (remaining) {
		const u8 *data = samples;

		ret = regmap_read(haptics->regmap, AW86927_SYSST_REG, &status);
		if (ret)
			return ret;
		if (status & AW86927_SYSST_FF_AFS)
			break;
		count = min_t(size_t, remaining, min_t(size_t, haptics->rtp_period,
						       sizeof(samples)));
		if (fw)
			data = fw->data + haptics->rtp_pos;
		else
			count = kfifo_out(&haptics->rtp_queue, samples, count);
		ret = regmap_noinc_write(haptics->regmap, AW86927_RTPDATA_REG, data, count);
		if (ret)
			return ret;
		if (fw)
			haptics->rtp_pos += count;
		remaining -= count;
	}
	aw86927_rtp_wake(haptics);
	if (!remaining && (fw || haptics->rtp_eof))
		return regmap_set_bits(haptics->regmap, AW86927_SYSINTM_REG,
				       AW86927_SYSINTM_FF_AEM);
	return 0;
}

static int aw86927_rtp_kick(struct aw86927_data *haptics)
{
	struct regmap *map = haptics->regmap;
	unsigned int status;
	int ret;

	if (!haptics->rtp_requested)
		return 0;
	if (haptics->rtp_active) {
		ret = regmap_clear_bits(map, AW86927_SYSINTM_REG, AW86927_SYSINTM_FF_AEM);
		return ret ?: aw86927_rtp_feed(haptics);
	}
	if (!haptics->rtp_firmware) {
		if (kfifo_is_empty(&haptics->rtp_queue) ||
		    (!haptics->rtp_eof && kfifo_len(&haptics->rtp_queue) < haptics->rtp_period))
			return 0;

		ret = aw86927_stop(haptics);
		if (ret)
			return ret;
	}
	ret = regmap_read(map, AW86927_SYSINT_REG, &status);
	if (!ret)
		ret = regmap_set_bits(map, AW86927_PLAYCFG1_REG,
				       AW86927_PLAYCFG1_BST_MODE_BOOST);
	if (!ret)
		ret = regmap_update_bits(map, AW86927_PLAYCFG3_REG,
					 AW86927_PLAYCFG3_PLAY_MODE_MASK |
					 AW86927_PLAYCFG3_AUTO_BST_MASK,
					 AW86927_PLAYCFG3_PLAY_MODE_RTP |
					 FIELD_PREP(AW86927_PLAYCFG3_AUTO_BST_MASK,
						    AW86927_PLAYCFG3_AUTO_BST_DISABLE));
	if (!ret)
		ret = regmap_write(map, AW86927_PLAYCFG2_REG, haptics->rtp_gain);
	if (ret)
		return ret;
	haptics->rtp_active = true;
	ret = regmap_write(map, AW86927_PLAYCFG4_REG, AW86927_PLAYCFG4_GO);
	if (!ret)
		ret = regmap_read_poll_timeout(map, AW86927_GLBRD5_REG, status,
					      (status & AW86927_GLBRD5_STATE_MASK) ==
					      AW86927_GLBRD5_STATE_RTP_GO, 200, 10000);
	if (!ret)
		ret = regmap_clear_bits(map, AW86927_SYSINTM_REG,
					 AW86927_SYSINTM_FF_AEM | AW86927_SYSINTM_DONEM);
	if (!ret)
		ret = aw86927_rtp_feed(haptics);
	return ret;
}

static int aw86927_init_f0(struct aw86927_data *haptics)
{
	struct regmap *regmap = haptics->regmap;
	struct device *dev = haptics->dev;
	u32 nominal, tolerance, drv1, drv2, time1, time2, margin, width;
	unsigned int boost, play, cont, vbat, det, period, f0;
	u8 raw[2];
	int ret, stopped, restored;
	struct reg_sequence setup[11], restore[5];

	if (device_property_read_u32(dev, "aw86927_vib_f0_pre", &nominal) ||
	    device_property_read_u32(dev, "aw86927_vib_f0_cali_percen", &tolerance) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_drv1_lvl", &drv1) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_drv2_lvl", &drv2) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_drv1_time", &time1) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_drv2_time", &time2) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_track_margin", &margin) ||
	    device_property_read_u32(dev, "aw86927_vib_cont_drv_width", &width) ||
	    !nominal || nominal > U16_MAX || tolerance > 100 ||
	    drv1 > 0x7f || drv2 > 0x7f || !time1 || time1 >= U8_MAX ||
	    !time2 || time2 >= U8_MAX || !margin || margin > U8_MAX || width > U8_MAX)
		return -EINVAL;

	ret = regmap_read(regmap, AW86927_PLAYCFG1_REG, &boost);
	if (ret)
		return ret;
	ret = regmap_read(regmap, AW86927_PLAYCFG3_REG, &play);
	if (ret)
		return ret;
	ret = regmap_read(regmap, AW86927_CONTCFG1_REG, &cont);
	if (ret)
		return ret;
	ret = regmap_read(regmap, AW86927_VBATCTRL_REG, &vbat);
	if (ret)
		return ret;
	ret = regmap_read(regmap, AW86927_DETCFG2_REG, &det);
	if (ret)
		return ret;

	setup[0] = (struct reg_sequence) { AW86927_PLAYCFG1_REG,
					 boost & ~AW86927_PLAYCFG1_BST_MODE_MASK };
	setup[1] = (struct reg_sequence) { AW86927_PLAYCFG3_REG,
					 (play & ~AW86927_PLAYCFG3_PLAY_MODE_MASK) |
					 AW86927_PLAYCFG3_PLAY_MODE_CONT | AW86927_PLAYCFG3_BRK_EN };
	setup[2] = (struct reg_sequence) { AW86927_CONTCFG1_REG, cont | AW86927_CONTCFG1_F0_DET };
	setup[3] = (struct reg_sequence) { AW86927_CONTCFG6_REG, AW86927_CONTCFG6_TRACK_EN | drv1 };
	setup[4] = (struct reg_sequence) { AW86927_CONTCFG7_REG, drv2 };
	setup[5] = (struct reg_sequence) { AW86927_CONTCFG8_REG, time1 };
	setup[6] = (struct reg_sequence) { AW86927_CONTCFG9_REG, time2 };
	setup[7] = (struct reg_sequence) { AW86927_CONTCFG11_REG, margin };
	setup[8] = (struct reg_sequence) { AW86927_CONTCFG3_REG, width };
	setup[9] = (struct reg_sequence) { AW86927_VBATCTRL_REG, vbat | AW86927_VBATCTRL_VBAT_MODE_MASK };
	setup[10] = (struct reg_sequence) { AW86927_DETCFG2_REG, det | AW86927_DETCFG2_D2S_GAIN_MASK };
	ret = regmap_multi_reg_write(regmap, setup, ARRAY_SIZE(setup));
	if (!ret)
		ret = regmap_write(regmap, AW86927_PLAYCFG4_REG, AW86927_PLAYCFG4_GO);
	if (!ret) {
		usleep_range(20000, 20500);
		ret = aw86927_wait_enter_standby(haptics);
	}
	if (!ret)
		ret = regmap_bulk_read(regmap, AW86927_LRA_F0_H_REG, raw, sizeof(raw));

	stopped = aw86927_stop(haptics);
	restore[0] = (struct reg_sequence) { AW86927_CONTCFG1_REG, cont };
	restore[1] = (struct reg_sequence) { AW86927_PLAYCFG3_REG, play };
	restore[2] = (struct reg_sequence) { AW86927_PLAYCFG1_REG, boost };
	restore[3] = (struct reg_sequence) { AW86927_VBATCTRL_REG, vbat };
	restore[4] = (struct reg_sequence) { AW86927_DETCFG2_REG, det };
	restored = regmap_multi_reg_write(regmap, restore, ARRAY_SIZE(restore));
	if (stopped || restored)
		return stopped ?: restored;

	period = ret ? 0 : get_unaligned_be16(raw);
	f0 = period ? AW86927_F0_COUNTER_HZ * 10 / period : 0;
	if (f0 < nominal * (100 - tolerance) / 100 ||
	    f0 > nominal * (100 + tolerance) / 100) {
		dev_warn(dev, "LRA F0 sample %u invalid (%d); using nominal %u (0.1 Hz)\n",
			 f0, ret, nominal);
		f0 = nominal;
	}
	haptics->f0_value = f0;
	return 0;
}

static ssize_t f0_value_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct aw86927_data *haptics = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", haptics->f0_value);
}
static DEVICE_ATTR_RO(f0_value);

static ssize_t custom_wave_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct aw86927_data *haptics = dev_get_drvdata(dev);
	ssize_t ret;

	mutex_lock(&haptics->io_lock);
	ret = aw86927_prepare_waveforms(haptics);
	if (!ret)
		ret = sysfs_emit(buf, "period_size=%u;max_size=%u;free_size=%u;custom_wave_id=%u;",
				 haptics->rtp_period, AW86927_RTP_QUEUE_SIZE,
				 kfifo_avail(&haptics->rtp_queue), haptics->custom_wave_id);
	mutex_unlock(&haptics->io_lock);
	return ret;
}

static ssize_t custom_wave_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct aw86927_data *haptics = dev_get_drvdata(dev);
	ssize_t ret;
	u32 epoch;

	if (!count)
		return 0;
	if (count > AW86927_RTP_QUEUE_SIZE)
		return -EMSGSIZE;
	mutex_lock(&haptics->io_lock);
	epoch = haptics->rtp_epoch;
	while (haptics->rtp_armed && !haptics->rtp_firmware &&
	       haptics->rtp_epoch == epoch && kfifo_avail(&haptics->rtp_queue) < count) {
		mutex_unlock(&haptics->io_lock);
		ret = wait_event_interruptible_timeout(haptics->rtp_wait,
			READ_ONCE(haptics->rtp_epoch) != epoch ||
			READ_ONCE(haptics->rtp_space) >= count, msecs_to_jiffies(1000));
		if (ret <= 0)
			return ret ?: -ETIMEDOUT;
		mutex_lock(&haptics->io_lock);
	}
	if (!haptics->rtp_armed || haptics->rtp_firmware || haptics->rtp_epoch != epoch) {
		ret = -EPIPE;
		goto unlock;
	}
	kfifo_in(&haptics->rtp_queue, buf, count);
	if (count % haptics->rtp_period)
		haptics->rtp_eof = true;
	aw86927_rtp_wake(haptics);
	ret = aw86927_rtp_kick(haptics);
	if (ret)
		aw86927_rtp_abort(haptics);
	else
		ret = count;
unlock:
	mutex_unlock(&haptics->io_lock);
	return ret;
}
static DEVICE_ATTR_RW(custom_wave);

static struct attribute *aw86927_attrs[] = {
	&dev_attr_f0_value.attr,
	&dev_attr_custom_wave.attr,
	NULL,
};
static const struct attribute_group aw86927_group = {
	.attrs = aw86927_attrs,
};

static int aw86927_upload(struct input_dev *dev, struct ff_effect *effect,
			  struct ff_effect *old)
{
	struct aw86927_data *haptics = input_get_drvdata(dev);
	s16 selector;
	u16 duration;
	int ret;

	if (effect->type == FF_PERIODIC) {
		if (effect->u.periodic.waveform != FF_CUSTOM ||
		    !effect->u.periodic.custom_len)
			return -EINVAL;
		if (get_user(selector, effect->u.periodic.custom_data))
			return -EFAULT;
		if (selector < 0 || selector > haptics->custom_wave_id)
			return -EINVAL;
	} else {
		/* Xiaomi reserves the next RAM entry for sustained vibration. */
		selector = haptics->effect_boundary;
	}

	mutex_lock(&haptics->io_lock);
	ret = aw86927_prepare_waveforms(haptics);
	if (ret)
		goto out;

	if (effect->type != FF_PERIODIC || selector < haptics->effect_boundary) {
		if (selector >= haptics->wave_count) {
			ret = -EINVAL;
			goto out;
		}
		duration = haptics->ram_duration_ms[selector];
	} else {
		/* The stock HAL reads a 30-second limit for streaming effects. */
		duration = 30000;
	}
	if (effect->type == FF_PERIODIC && effect->u.periodic.custom_len >= 3) {
		s16 custom[] = { selector, duration / 1000, duration % 1000 };

		if (copy_to_user(effect->u.periodic.custom_data, custom, sizeof(custom))) {
			ret = -EFAULT;
			goto out;
		}
	}
	if (selector == haptics->custom_wave_id) {
		ret = aw86927_rtp_clear(haptics);
		if (ret)
			goto out;
		haptics->rtp_armed = true;
	}
	WRITE_ONCE(haptics->waveform[effect->id], selector + 1);
out:
	mutex_unlock(&haptics->io_lock);
	return ret;
}

/* Xiaomi's AW86927 force-feedback values use a biased gain scale. */
static u8 aw86927_ff_level(u16 magnitude)
{
	if (magnitude >= 0x7fff)
		return 0x80;
	if (magnitude < 0x4000)
		return 0x1e;

	return max(0x1e, (magnitude - 0x3fff) / 128);
}

static int aw86927_playback(struct input_dev *dev, int id, int value)
{
	struct aw86927_data *haptics = input_get_drvdata(dev);
	const struct ff_effect *effect = &dev->ff->effects[id];
	unsigned int strength;
	u8 level;

	switch (effect->type) {
	case FF_RUMBLE:
		strength = max(effect->u.rumble.strong_magnitude,
			       effect->u.rumble.weak_magnitude);
		level = DIV_ROUND_CLOSEST(strength * AW86927_ROTHKO_GAIN_MAX, U16_MAX);
		break;
	case FF_CONSTANT:
		level = aw86927_ff_level(abs(effect->u.constant.level));
		break;
	default:
		level = aw86927_ff_level((u16)effect->u.periodic.magnitude);
		break;
	}

	spin_lock(&haptics->effect_lock);
	if (value <= 0 && haptics->playing_id != id) {
		spin_unlock(&haptics->effect_lock);
		return 0;
	}
	haptics->playing_id = value > 0 ? id : -1;
	haptics->selected_wave = READ_ONCE(haptics->waveform[id]);
	haptics->rtp_effect = effect->type == FF_PERIODIC &&
			     haptics->selected_wave > haptics->effect_boundary;
	haptics->level = level;
	haptics->duration = effect->type == FF_PERIODIC ? 0 : effect->replay.length;
	haptics->loop = effect->type == FF_CONSTANT || haptics->duration;
	haptics->running = value > 0 && level;
	haptics->play_pending = true;
	haptics->gain_pending = false;
	spin_unlock(&haptics->effect_lock);
	schedule_work(&haptics->play_work);
	return 0;
}

static void aw86927_set_gain(struct input_dev *dev, u16 gain)
{
	struct aw86927_data *haptics = input_get_drvdata(dev);

	spin_lock(&haptics->effect_lock);
	haptics->gain = gain;
	haptics->gain_pending = true;
	spin_unlock(&haptics->effect_lock);
	schedule_work(&haptics->play_work);
}

static int aw86927_erase(struct input_dev *dev, int id)
{
	struct aw86927_data *haptics = input_get_drvdata(dev);
	unsigned long flags;
	bool was_playing;
	u8 wave;
	int err = 0;

	spin_lock_irqsave(&haptics->effect_lock, flags);
	was_playing = haptics->playing_id == id;
	if (was_playing) {
		haptics->playing_id = -1;
		haptics->running = false;
		haptics->play_pending = false;
	}
	spin_unlock_irqrestore(&haptics->effect_lock, flags);

	wave = READ_ONCE(haptics->waveform[id]);
	WRITE_ONCE(haptics->waveform[id], 0);
	if (was_playing) {
		/*
		 * Cancel outside effect_lock and io_lock because play_work
		 * takes both locks. It also cancels stop_work, so cancel
		 * play_work first, then the delayed stop.
		 */
		cancel_work_sync(&haptics->play_work);
		cancel_delayed_work_sync(&haptics->stop_work);
	}

	mutex_lock(&haptics->io_lock);
	if (was_playing || wave == haptics->custom_wave_id + 1)
		err = aw86927_rtp_clear(haptics);
	if (!err && was_playing)
		err = aw86927_stop(haptics);
	mutex_unlock(&haptics->io_lock);
	return err;
}

static int aw86927_play_wave(struct aw86927_data *haptics, u8 wave, u8 gain,
			     bool loop)
{
	int err;

	err = aw86927_stop(haptics);
	if (err)
		return err;

	err = aw86927_play_mode(haptics, loop ? AW86927_RAM_LOOP_MODE : AW86927_RAM_MODE);
	if (err)
		return err;

	/* Mirror upstream play_sine: auto-boost engages on RAM playback
	 * (haptic_init leaves AUTO_BST disabled for standby/idle). */
	err = regmap_update_bits(haptics->regmap, AW86927_PLAYCFG3_REG,
			 AW86927_PLAYCFG3_AUTO_BST_MASK,
			 FIELD_PREP(AW86927_PLAYCFG3_AUTO_BST_MASK,
			    AW86927_PLAYCFG3_AUTO_BST_ENABLE));
	if (err)
		return err;

	/* Play the selected entry from the stock waveform table. */
	err = regmap_update_bits(haptics->regmap, AW86927_WAVCFG1_REG,
				 AW86927_WAVCFG1_WAVSEQ1_MASK,
				 FIELD_PREP(AW86927_WAVCFG1_WAVSEQ1_MASK, wave));
	if (err)
		return err;

	/* set wavseq 2 to zero */
	err = regmap_update_bits(haptics->regmap, AW86927_WAVCFG2_REG,
				 AW86927_WAVCFG2_WAVSEQ2_MASK,
				 FIELD_PREP(AW86927_WAVCFG2_WAVSEQ2_MASK, 0));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_WAVCFG9_REG,
				 AW86927_WAVCFG9_SEQ1LOOP_MASK,
				 FIELD_PREP(AW86927_WAVCFG9_SEQ1LOOP_MASK,
					    loop ? AW86927_WAVCFG9_SEQ1LOOP_INFINITELY : 0));
	if (err)
		return err;

	err = regmap_write(haptics->regmap, AW86927_PLAYCFG2_REG, gain);
	if (err)
		return err;

	/* Start playback */
	err = regmap_write(haptics->regmap, AW86927_PLAYCFG4_REG, AW86927_PLAYCFG4_GO);
	if (err)
		return err;

	return 0;
}

static void aw86927_close(struct input_dev *input)
{
	struct aw86927_data *haptics = input_get_drvdata(input);
	struct device *dev = &haptics->client->dev;
	int err;

	cancel_work_sync(&haptics->play_work);
	cancel_delayed_work_sync(&haptics->stop_work);

	mutex_lock(&haptics->io_lock);
	err = aw86927_rtp_clear(haptics);
	if (!err)
		err = aw86927_stop(haptics);
	mutex_unlock(&haptics->io_lock);
	if (err)
		dev_err(dev, "Failed to close the Driver: %d\n", err);
}

static void aw86927_stop_work(struct work_struct *work)
{
	struct aw86927_data *haptics =
		container_of(to_delayed_work(work), struct aw86927_data, stop_work);
	int ret;

	mutex_lock(&haptics->io_lock);
	ret = aw86927_stop(haptics);
	mutex_unlock(&haptics->io_lock);

	if (ret)
		dev_err(haptics->dev, "Failed to stop playback: %d\n", ret);
}

static int aw86927_play_rtp(struct aw86927_data *haptics, unsigned int selector, u8 gain)
{
	int ret;

	if (selector != haptics->custom_wave_id) {
		ret = aw86927_stop_effect(haptics);
		if (ret)
			return ret;
		ret = request_firmware_direct(&haptics->rtp_firmware,
				rothko_haptic_rtp_names[selector - haptics->effect_boundary],
				haptics->dev);
		if (ret)
			return ret;
		haptics->rtp_armed = true;
		haptics->rtp_pos = 0;
		if (!haptics->rtp_firmware->size)
			return -ENODATA;
	} else if (!haptics->rtp_armed || haptics->rtp_firmware) {
		return -EPIPE;
	}

	haptics->rtp_gain = gain;
	haptics->rtp_requested = true;
	return aw86927_rtp_kick(haptics);
}

static void aw86927_haptics_play_work(struct work_struct *work)
{
	struct aw86927_data *haptics =
		container_of(work, struct aw86927_data, play_work);
	unsigned long flags;
	bool running, loop, rtp_effect, play_pending, gain_pending;
	u8 wave, gain;
	u16 duration;
	int err;

	/* Keep the request pending until serialized with any prior RTP abort. */
	mutex_lock(&haptics->io_lock);
	spin_lock_irqsave(&haptics->effect_lock, flags);
	if (haptics->play_pending) {
		spin_unlock_irqrestore(&haptics->effect_lock, flags);
		mutex_unlock(&haptics->io_lock);
		cancel_delayed_work_sync(&haptics->stop_work);
		mutex_lock(&haptics->io_lock);
		spin_lock_irqsave(&haptics->effect_lock, flags);
	}
	running = haptics->running;
	loop = haptics->loop;
	rtp_effect = haptics->rtp_effect;
	wave = haptics->selected_wave;
	play_pending = haptics->play_pending;
	gain_pending = haptics->gain_pending;
	gain = gain_pending ? aw86927_ff_level(haptics->gain) : haptics->level;
	duration = haptics->duration;
	haptics->play_pending = false;
	haptics->gain_pending = false;
	spin_unlock_irqrestore(&haptics->effect_lock, flags);

	if (!play_pending && !gain_pending) {
		mutex_unlock(&haptics->io_lock);
		return;
	}

	if (!play_pending) {
		haptics->rtp_gain = gain;
		err = regmap_write(haptics->regmap, AW86927_PLAYCFG2_REG, gain);
	} else if (running && rtp_effect) {
		err = aw86927_play_rtp(haptics, wave - 1, gain);
		if (err)
			aw86927_rtp_abort(haptics);
	} else {
		err = aw86927_rtp_clear(haptics);
		if (!err && running && wave) {
			err = aw86927_play_wave(haptics, wave, gain, loop);
			if (!err) {
				u16 stop_ms = duration;

				/* FF_CONSTANT replay.length==0 loops forever;
				 * arm the safety cap so a lost stop can never
				 * vibrate indefinitely. */
				if (loop && !stop_ms)
					stop_ms = AW86927_CONSTANT_MAX_MS;
				if (stop_ms)
					mod_delayed_work(system_wq, &haptics->stop_work,
						 msecs_to_jiffies(stop_ms));
			}
		} else if (!err) {
			err = aw86927_stop(haptics);
		}
	}
	mutex_unlock(&haptics->io_lock);
	if (err)
		dev_err(haptics->dev, "Failed to execute playback: %d\n", err);
}

static void aw86927_hw_reset(struct aw86927_data *haptics)
{
	/* Stock reset-gpio is declared active high but the chip resets at low. */
	gpiod_set_raw_value_cansleep(haptics->reset_gpio, 0);
	usleep_range(1000, 2000);
	gpiod_set_raw_value_cansleep(haptics->reset_gpio, 1);
	usleep_range(8000, 8500);
}

static int aw86927_haptic_init(struct aw86927_data *haptics)
{
	int err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_SYSCTRL4_REG,
				 AW86927_SYSCTRL4_WAVDAT_MODE_MASK,
				 FIELD_PREP(AW86927_SYSCTRL4_WAVDAT_MODE_MASK,
					    AW86927_SYSCTRL4_WAVDAT_24K));
	if (err)
		return err;

	/* enable gain bypass */
	err = regmap_update_bits(haptics->regmap,
				 AW86927_SYSCTRL4_REG,
				 AW86927_SYSCTRL4_GAIN_BYPASS_MASK,
				 FIELD_PREP(AW86927_SYSCTRL4_GAIN_BYPASS_MASK,
					    0x01));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_TMCFG_REG, AW86927_TMCFG_UNLOCK);
	if (err)
		return err;

	err = regmap_write(haptics->regmap, AW86927_ANACFG11_REG, 0x0f);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_ANACFG12_REG,
				 AW86927_ANACFG12_BST_SKIP_MASK,
				 FIELD_PREP(AW86927_ANACFG12_BST_SKIP_MASK,
					    AW86927_ANACFG12_BST_SKIP_SHUTDOWN));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_ANACFG15_REG,
				 AW86927_ANACFG15_BST_PEAK_MODE_MASK,
				 FIELD_PREP(AW86927_ANACFG15_BST_PEAK_MODE_MASK,
					    AW86927_ANACFG15_BST_PEAK_BACK));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_ANACFG16_REG,
				 AW86927_ANACFG16_BST_SRC_MASK,
				 FIELD_PREP(AW86927_ANACFG16_BST_SRC_MASK,
					    AW86927_ANACFG16_BST_SRC_3NS));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_TMCFG_REG, AW86927_TMCFG_LOCK);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_CONTCFG1_REG,
				 AW86927_CONTCFG1_BRK_BST_MD_MASK,
				 FIELD_PREP(AW86927_CONTCFG1_BRK_BST_MD_MASK, 0x00));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_CONTCFG5_REG,
			   FIELD_PREP(AW86927_CONTCFG5_BST_BRK_GAIN_MASK, 0x05) |
				FIELD_PREP(AW86927_CONTCFG5_BRK_GAIN_MASK, 0x08));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap, AW86927_CONTCFG10_REG,
				 AW86927_CONTCFG10_BRK_TIME_MASK,
				 FIELD_PREP(AW86927_CONTCFG10_BRK_TIME_MASK,
					    AW86927_CONTCFG10_BRK_TIME_DEFAULT));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_CONTCFG13_REG,
			   FIELD_PREP(AW86927_CONTCFG13_TSET_MASK, 0x06) |
				FIELD_PREP(AW86927_CONTCFG13_BEME_SET_MASK, 0x02));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_DETCFG2_REG,
				 AW86927_DETCFG2_D2S_GAIN_MASK,
				 FIELD_PREP(AW86927_DETCFG2_D2S_GAIN_MASK,
					    AW86927_DETCFG2_D2S_GAIN_10));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_PWMCFG1_REG,
				 AW86927_PWMCFG1_PRC_EN_MASK,
				 FIELD_PREP(AW86927_PWMCFG1_PRC_EN_MASK,
					    AW86927_PWMCFG1_PRC_DISABLE));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_PWMCFG3_REG,
			   FIELD_PREP(AW86927_PWMCFG3_PR_EN_MASK, 0x01) |
				FIELD_PREP(AW86927_PWMCFG3_PRCTIME_MASK, 0x3f));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_PWMCFG4_REG,
				 AW86927_PWMCFG4_PRTIME_MASK,
				 FIELD_PREP(AW86927_PWMCFG4_PRTIME_MASK, 0x32));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_TMCFG_REG, AW86927_TMCFG_UNLOCK);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_ANACFG13_REG,
				 AW86927_ANACFG13_BST_PC_MASK,
				 FIELD_PREP(AW86927_ANACFG13_BST_PC_MASK,
					    AW86927_ANACFG13_BST_PEAKCUR_3P45A));
	if (err)
		return err;

	err = regmap_write(haptics->regmap,
			   AW86927_TMCFG_REG, AW86927_TMCFG_LOCK);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_PLAYCFG1_REG,
				 AW86927_PLAYCFG1_BST_VOUT_VREFSET_MASK,
				 FIELD_PREP(AW86927_PLAYCFG1_BST_VOUT_VREFSET_MASK,
					    haptics->boost));
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 AW86927_PLAYCFG3_REG,
				 AW86927_PLAYCFG3_AUTO_BST_MASK,
				 FIELD_PREP(AW86927_PLAYCFG3_AUTO_BST_MASK,
					    AW86927_PLAYCFG3_AUTO_BST_DISABLE));
	if (err)
		return err;

	return 0;
}

static int aw86927_load_ram(struct aw86927_data *haptics, const struct firmware *fw)
{
	const u8 *data = fw->data;
	unsigned int base, first, ae, af, sum = 0;
	u8 fifo[3];
	size_t i;
	int ret, disable_ret;

	/* Awinic RAM images have checksum, base address, then the RAM bytes. */
	if (fw->size < 9 || fw->size > 8196)
		return -EINVAL;
	for (i = 2; i < fw->size; i++)
		sum += data[i];
	if ((u16)sum != get_unaligned_be16(data))
		return -EBADMSG;
	base = get_unaligned_be16(data + 2);
	first = get_unaligned_be16(data + 5);
	if (base < 4 || base > 0x0fff || base + fw->size - 4 > 8192 ||
	    first <= base + 1 ||
	    first >= base + fw->size - 4 || (first - base - 1) % 4 ||
	    (first - base - 1) / 4 > 127)
		return -EINVAL;

	ret = aw86927_stop(haptics);
	if (ret)
		return ret;
	ret = regmap_update_bits(haptics->regmap, AW86927_SYSCTRL3_REG,
				 AW86927_SYSCTRL3_EN_RAMINIT_MASK,
				 AW86927_SYSCTRL3_EN_RAMINIT_MASK);
	if (ret)
		return ret;
	ae = base / 2;
	af = base - base / 4;
	fifo[0] = (ae >> 8) << 4 | (af >> 8);
	fifo[1] = ae;
	fifo[2] = af;
	ret = regmap_bulk_write(haptics->regmap, AW86927_BASEADDRH_REG, data + 2, 2);
	if (!ret)
		ret = regmap_bulk_write(haptics->regmap, AW86927_RTPCFG3_REG, fifo, sizeof(fifo));
	if (!ret)
		ret = regmap_bulk_write(haptics->regmap, AW86927_RAMADDRH_REG, data + 2, 2);
	for (i = 4; !ret && i < fw->size; i += 128)
		ret = regmap_noinc_write(haptics->regmap, AW86927_RAMDATA_REG,
					 data + i, min_t(size_t, fw->size - i, 128));
	disable_ret = regmap_update_bits(haptics->regmap, AW86927_SYSCTRL3_REG,
					  AW86927_SYSCTRL3_EN_RAMINIT_MASK, 0);
	if (!ret && !disable_ret) {
		haptics->wave_count = (first - base - 1) / 4;
		haptics->rtp_period = base / 4;
	}
	return ret ?: disable_ret;
}

static int aw86927_prepare_waveforms(struct aw86927_data *haptics)
{
	const struct firmware *fw;
	int ret;

	if (haptics->wave_count)
		return 0;
	lockdep_assert_held(&haptics->io_lock);
	ret = request_firmware_direct(&fw, AW86927_RAM_FIRMWARE, haptics->dev);
	if (ret)
		return ret;
	ret = aw86927_load_ram(haptics, fw);
	release_firmware(fw);
	return ret;
}

static irqreturn_t aw86927_irq(int irq, void *data)
{
	struct aw86927_data *haptics = data;
	struct device *dev = &haptics->client->dev;
	unsigned int reg_val;
	int err;

	mutex_lock(&haptics->io_lock);
	err = regmap_read(haptics->regmap, AW86927_SYSINT_REG, &reg_val);
	if (err) {
		mutex_unlock(&haptics->io_lock);
		dev_err(dev, "Failed to read SYSINT register: %d\n", err);
		return IRQ_NONE;
	}
	if (haptics->rtp_active) {
		if (reg_val & AW86927_SYSINT_RTP_FAULTS) {
			aw86927_rtp_abort(haptics);
		} else if (reg_val & AW86927_SYSINT_DONEI) {
			if (haptics->rtp_firmware) {
				aw86927_rtp_clear(haptics);
			} else {
				haptics->rtp_active = false;
				WRITE_ONCE(haptics->rtp_eof, false);
				regmap_set_bits(haptics->regmap, AW86927_SYSINTM_REG,
						AW86927_SYSINTM_FF_AEM | AW86927_SYSINTM_DONEM);
				aw86927_rtp_wake(haptics);
				if (!kfifo_is_empty(&haptics->rtp_queue) &&
				    aw86927_rtp_kick(haptics))
					aw86927_rtp_abort(haptics);
			}
		} else if ((reg_val & AW86927_SYSINT_FF_AEI) && aw86927_rtp_feed(haptics)) {
			aw86927_rtp_abort(haptics);
		}
	}
	mutex_unlock(&haptics->io_lock);

	if (reg_val & AW86927_SYSINT_BST_SCPI)
		dev_err(dev, "Received a Short Circuit Protection interrupt\n");
	if (reg_val & AW86927_SYSINT_BST_OVPI)
		dev_warn_ratelimited(dev, "Received an Over Voltage Protection interrupt (transient, ignored)\n");
	if (reg_val & AW86927_SYSINT_UVLI)
		dev_err(dev, "Received an Under Voltage Lock Out interrupt\n");
	if (reg_val & AW86927_SYSINT_OCDI)
		dev_err(dev, "Received an Over Current interrupt\n");
	if (reg_val & AW86927_SYSINT_OTI)
		dev_err(dev, "Received an Over Temperature interrupt\n");

	if (reg_val & AW86927_SYSINT_DONEI)
		dev_dbg(dev, "Chip playback done!\n");
	if (reg_val & AW86927_SYSINT_FF_AFI)
		dev_dbg(dev, "The RTP mode FIFO is almost full!\n");
	if (reg_val & AW86927_SYSINT_FF_AEI)
		dev_dbg(dev, "The RTP mode FIFO is almost empty!\n");

	return IRQ_HANDLED;
}

static int aw86927_detect(struct aw86927_data *haptics)
{
	__be16 read_buf;
	u16 chip_id;
	int err;

	err = regmap_bulk_read(haptics->regmap, AW86927_CHIPIDH_REG, &read_buf, 2);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to read CHIPID registers\n");

	chip_id = be16_to_cpu(read_buf);

	if (chip_id != AW86927_CHIPID) {
		dev_err(haptics->dev, "Unexpected CHIPID value 0x%x\n", chip_id);
		return -ENODEV;
	}

	return 0;
}

static int aw86927_probe(struct i2c_client *client)
{
	struct aw86927_data *haptics;
	struct pinctrl *pinctrl;
	struct pinctrl_state *irq_state;
	struct gpio_desc *irq_gpio;
	u32 boundary, effects, boost;
	int err, irq;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("buyaoqipianwo\n");
		pr_info("wbanidanglezuihaodepengyou weiyidepengyou\n");
		}
	}
	if (client->addr != 0x5a ||
	    device_property_read_u32(&client->dev, "aw86927_vib_bst_vol_default", &boost) ||
	    device_property_read_u32(&client->dev, "vib_effect_id_boundary", &boundary) ||
	    device_property_read_u32(&client->dev, "vib_effect_max", &effects) ||
	    !boundary || boundary >= 127 ||
	    effects != boundary + ARRAY_SIZE(rothko_haptic_rtp_names))
		return -ENODEV;

	haptics = devm_kzalloc(&client->dev, sizeof(struct aw86927_data), GFP_KERNEL);
	if (!haptics)
		return -ENOMEM;

	haptics->dev = &client->dev;
	haptics->client = client;
	haptics->boost = min_t(u32, boost, AW86927_ROTHKO_BOOST_MAX);
	haptics->gain = U16_MAX;
	haptics->playing_id = -1;
	haptics->effect_boundary = boundary;
	haptics->custom_wave_id = effects;
	mutex_init(&haptics->io_lock);
	init_waitqueue_head(&haptics->rtp_wait);
	INIT_KFIFO(haptics->rtp_queue);
	aw86927_rtp_wake(haptics);
	device_for_each_child_node_scoped(haptics->dev, child) {
		u32 id, rate_us;

		if (!fwnode_property_read_u32(child, "mtk,effect-id", &id) &&
		    id < boundary &&
		    !fwnode_property_read_u32(child, "mtk,wf-play-rate-us", &rate_us))
			haptics->ram_duration_ms[id] = min_t(u32, rate_us / 1000, U16_MAX);
	}

	i2c_set_clientdata(client, haptics);

	haptics->regmap = devm_regmap_init_i2c(client, &aw86927_regmap_config);
	if (IS_ERR(haptics->regmap))
		return dev_err_probe(haptics->dev, PTR_ERR(haptics->regmap),
					"Failed to allocate register map\n");

	haptics->input_dev = devm_input_allocate_device(haptics->dev);
	if (!haptics->input_dev)
		return -ENOMEM;

	haptics->reset_gpio = devm_gpiod_get(haptics->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(haptics->reset_gpio))
		return dev_err_probe(haptics->dev, PTR_ERR(haptics->reset_gpio),
				     "Failed to get reset gpio\n");

	/* Hardware reset */
	aw86927_hw_reset(haptics);

	/* Software reset */
	err = regmap_write(haptics->regmap, AW86927_RSTCFG_REG, AW86927_RSTCFG_SOFTRST);
	if (err)
		return dev_err_probe(haptics->dev, err,	"Failed Software reset\n");

	/* Wait ~3ms until I2C is accessible */
	usleep_range(3000, 3500);

	err = aw86927_detect(haptics);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to find chip\n");

	pinctrl = devm_pinctrl_get(haptics->dev);
	if (IS_ERR(pinctrl))
		return dev_err_probe(haptics->dev, PTR_ERR(pinctrl), "Awinic pinctrl\n");
	irq_state = pinctrl_lookup_state(pinctrl, "awinic_interrupt_active");
	if (IS_ERR(irq_state))
		return dev_err_probe(haptics->dev, PTR_ERR(irq_state), "Awinic IRQ state\n");
	err = pinctrl_select_state(pinctrl, irq_state);
	if (err)
		return dev_err_probe(haptics->dev, err, "Awinic IRQ pin\n");
	irq_gpio = devm_gpiod_get(haptics->dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio))
		return dev_err_probe(haptics->dev, PTR_ERR(irq_gpio), "Awinic IRQ GPIO\n");
	irq = gpiod_to_irq(irq_gpio);
	if (irq < 0)
		return dev_err_probe(haptics->dev, irq, "Awinic IRQ mapping\n");

	/* IRQ config */
	err = regmap_write(haptics->regmap, AW86927_SYSCTRL4_REG,
			   FIELD_PREP(AW86927_SYSCTRL4_INT_MODE_MASK,
				      AW86927_SYSCTRL4_INT_MODE_EDGE) |
				FIELD_PREP(AW86927_SYSCTRL4_INT_EDGE_MODE_MASK,
					   AW86927_SYSCTRL4_INT_EDGE_MODE_POS));
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to configure interrupt modes\n");

	err = regmap_write(haptics->regmap, AW86927_SYSINTM_REG,
			   AW86927_SYSINTM_BST_OVPM |
				AW86927_SYSINTM_FF_AEM |
				AW86927_SYSINTM_FF_AFM |
				AW86927_SYSINTM_DONEM);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to configure interrupt masks\n");


	INIT_WORK(&haptics->play_work, aw86927_haptics_play_work);
	INIT_DELAYED_WORK(&haptics->stop_work, aw86927_stop_work);
	spin_lock_init(&haptics->effect_lock);

	haptics->input_dev->name = "awinic_haptic";
	haptics->input_dev->close = aw86927_close;

	input_set_drvdata(haptics->input_dev, haptics);
	input_set_capability(haptics->input_dev, EV_FF, FF_RUMBLE);
	input_set_capability(haptics->input_dev, EV_FF, FF_CONSTANT);
	input_set_capability(haptics->input_dev, EV_FF, FF_PERIODIC);
	input_set_capability(haptics->input_dev, EV_FF, FF_CUSTOM);
	input_set_capability(haptics->input_dev, EV_FF, FF_GAIN);

	err = input_ff_create(haptics->input_dev, AW86927_MAX_EFFECTS);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to create FF dev\n");

	haptics->input_dev->ff->upload = aw86927_upload;
	haptics->input_dev->ff->playback = aw86927_playback;
	haptics->input_dev->ff->set_gain = aw86927_set_gain;
	haptics->input_dev->ff->erase = aw86927_erase;

	/* Set up registers */
	err = aw86927_play_mode(haptics, AW86927_STANDBY_MODE);
	if (err)
		return dev_err_probe(haptics->dev, err,
				     "Failed to enter standby for Haptic init\n");

	err = aw86927_haptic_init(haptics);
	if (err)
		return dev_err_probe(haptics->dev, err, "Haptic init failed\n");

	err = aw86927_init_f0(haptics);
	if (err)
		return dev_err_probe(haptics->dev, err, "F0 initialization failed\n");

	/*
	 * Request IRQ only after haptic/F0 init, whose standby/GO
	 * sequences can latch SYSINT. Drain stale status first so
	 * boot-time edges are not reported as spurious SCP/OCP.
	 */
	{
		unsigned int status;

		if (!regmap_read(haptics->regmap, AW86927_SYSINT_REG, &status))
			dev_dbg(haptics->dev,
				"discarded stale SYSINT 0x%02x before IRQ enable",
				status);
	}

	err = devm_request_threaded_irq(haptics->dev, irq, NULL, aw86927_irq,
			IRQF_ONESHOT | IRQF_TRIGGER_FALLING, NULL, haptics);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to request threaded irq");
	err = devm_device_add_group(haptics->dev, &aw86927_group);
	if (err)
		return dev_err_probe(haptics->dev, err, "Cannot expose F0 to vibrator HAL\n");

	err = input_register_device(haptics->input_dev);
	if (err)
		return dev_err_probe(haptics->dev, err, "Failed to register input device\n");

	return 0;
}

static const struct of_device_id aw86927_of_id[] = {
	{ .compatible = "awinic,awinic_haptic" },
	{ /* sentinel */ }
};

MODULE_DEVICE_TABLE(of, aw86927_of_id);

static int aw86927_pm_suspend(struct device *dev)
{
	struct aw86927_data *haptics =
		i2c_get_clientdata(to_i2c_client(dev));

	cancel_work_sync(&haptics->play_work);
	cancel_delayed_work_sync(&haptics->stop_work);
	mutex_lock(&haptics->io_lock);
	aw86927_rtp_clear(haptics);
	if (haptics->rtp_firmware) {
		release_firmware(haptics->rtp_firmware);
		haptics->rtp_firmware = NULL;
	}
	regmap_set_bits(haptics->regmap, AW86927_SYSINTM_REG,
			AW86927_SYSINTM_FF_AEM | AW86927_SYSINTM_DONEM);
	aw86927_stop(haptics);
	mutex_unlock(&haptics->io_lock);
	return 0;
}

static int aw86927_pm_resume(struct device *dev)
{
	return 0;
}

static SIMPLE_DEV_PM_OPS(aw86927_pm_ops, aw86927_pm_suspend,
			 aw86927_pm_resume);

static struct i2c_driver aw86927_driver = {
	.driver = {
		.name = "awinic_haptic",
		.of_match_table = aw86927_of_id,
		.pm = &aw86927_pm_ops,
	},
	.probe = aw86927_probe,
};

module_i2c_driver(aw86927_driver);

MODULE_AUTHOR("Griffin Kroah-Hartman <griffin.kroah@fairphone.com>");
MODULE_DESCRIPTION("AWINIC AW86927 LRA Haptic Driver");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
MODULE_FIRMWARE(AW86927_RAM_FIRMWARE);
