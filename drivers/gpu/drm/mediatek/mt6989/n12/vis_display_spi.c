// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: VIS display SPI/GPIO transport written by woaphone.
 */
/*
 * Novatek NT72335 VIS display SPI transport, API queue, GPIO power
 * sequencing, and Netlink notification channel (protocol 30).
 */
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/ktime.h>
#include <linux/mt6685-335clk.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_data/spi-mt65xx.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <net/netlink.h>
#include <net/sock.h>

#include "vis_display_internal.h"
#include <linux/rothko_hwid.h>

int vis_spi_init_ctx(struct vis_ctx *ctx, struct spi_device *spi)
{
	int ret;

	ctx->spi = spi;
	ctx->mem.spi = spi;
	ctx->mem.name = "novatek-vis";
	ctx->clock_rate = VIS_SPI_DEFAULT_RATE;
	of_property_read_u32(spi->dev.of_node, "spi-max-frequency", &ctx->clock_rate);
	if (!ctx->clock_rate)
		ctx->clock_rate = VIS_SPI_DEFAULT_RATE;

	ctx->spi_api_mode = 0x27;
	ctx->spi_addr_single_line = 0;
	ctx->spi_data_buswidth = 2;
	ctx->mem_tx_size = VIS_SPI_MEM_TX_SIZE;

	ctx->tx_buf = devm_kzalloc(&spi->dev, 4096, GFP_KERNEL | GFP_DMA);
	ctx->rx_buf = devm_kzalloc(&spi->dev, 4096, GFP_KERNEL | GFP_DMA);
	ctx->mem_tx = devm_kmalloc(&spi->dev, ctx->mem_tx_size, GFP_KERNEL | GFP_DMA);
	if (!ctx->tx_buf || !ctx->rx_buf || !ctx->mem_tx)
		return -ENOMEM;

	spi->bits_per_word = 8;
	spi->max_speed_hz = ctx->clock_rate;
	spi->mode = SPI_TX_DUAL | SPI_RX_DUAL;
	ret = spi_setup(spi);
	if (ret) {
		spi->mode = SPI_TX_DUAL;
		ret = spi_setup(spi);
	}
	if (ret)
		return dev_err_probe(&spi->dev, ret, "VIS SPI setup failed\n");

	return 0;
}

void vis_spi_set_clock(struct vis_ctx *ctx, u32 mhz)
{
	if (!ctx || !mhz)
		return;
	if (mhz > 50)
		mhz = 50;
	ctx->clock_rate = mhz * 1000000U;
	if (ctx->spi)
		ctx->spi->max_speed_hz = ctx->clock_rate;
}

void vis_spi_set_master_clk(struct vis_ctx *ctx, bool enable)
{
	if (!ctx || !ctx->spi)
		return;
	if (enable)
		mt_spi_enable_master_clk(ctx->spi);
	else
		mt_spi_disable_master_clk(ctx->spi);
}

static int vis_spi_xfer_locked(struct vis_ctx *ctx, const u8 *tx, u32 tx_len,
			       u8 *rx, u32 rx_len)
{
	u32 len = max(tx_len, rx_len);
	struct spi_transfer xfer = {
		.bits_per_word = 8,
		.speed_hz = ctx->clock_rate,
		.tx_nbits = SPI_NBITS_SINGLE,
		.rx_nbits = SPI_NBITS_SINGLE,
		.len = len,
	};
	u8 *tmp_tx = NULL, *tmp_rx = NULL;
	int ret;

	if (!ctx->spi || !len)
		return -EINVAL;

	if (len <= 4096) {
		if (tx) {
			memcpy(ctx->tx_buf, tx, tx_len);
			if (len > tx_len)
				memset(ctx->tx_buf + tx_len, 0, len - tx_len);
			xfer.tx_buf = ctx->tx_buf;
		}
		if (rx)
			xfer.rx_buf = ctx->rx_buf;
		ret = spi_sync_transfer(ctx->spi, &xfer, 1);
		if (!ret && rx)
			memcpy(rx, ctx->rx_buf, rx_len);
		return ret;
	}

	if (tx) {
		tmp_tx = kzalloc(len, GFP_KERNEL | GFP_DMA);
		if (!tmp_tx)
			return -ENOMEM;
		memcpy(tmp_tx, tx, tx_len);
		xfer.tx_buf = tmp_tx;
	}
	if (rx) {
		tmp_rx = kzalloc(len, GFP_KERNEL | GFP_DMA);
		if (!tmp_rx) {
			kfree(tmp_tx);
			return -ENOMEM;
		}
		xfer.rx_buf = tmp_rx;
	}

	ret = spi_sync_transfer(ctx->spi, &xfer, 1);
	if (!ret && rx)
		memcpy(rx, tmp_rx, rx_len);

	kfree(tmp_rx);
	kfree(tmp_tx);
	return ret;
}

int vis_spi_raw_transfer(struct vis_ctx *ctx, const u8 *tx, u32 tx_len,
			 u8 *rx, u32 rx_len)
{
	int ret;

	if (!ctx || !ctx->spi)
		return -ENODEV;

	mutex_lock(&ctx->reg_lock);
	ret = vis_spi_xfer_locked(ctx, tx, tx_len, rx, rx_len);
	mutex_unlock(&ctx->reg_lock);
	return ret;
}

static int vis_read_write_status_locked(struct vis_ctx *ctx, u8 *status)
{
	u8 tx[4] = { 0x35, 0, 0, 0 };
	u8 rx[4] = { 0 };
	int ret;

	ret = vis_spi_xfer_locked(ctx, tx, sizeof(tx), rx, sizeof(rx));
	if (!ret)
		*status = rx[1];
	return ret;
}

static int vis_spi_unlock_locked(struct vis_ctx *ctx)
{
	u8 wren[4] = { 0x06, 0, 0, 0 };
	u8 wrsr[4] = { 0x01, 0x80, 0, 0 };
	int ret;

	ret = vis_spi_xfer_locked(ctx, wren, sizeof(wren), NULL, 0);
	if (ret)
		return ret;
	return vis_spi_xfer_locked(ctx, wrsr, sizeof(wrsr), NULL, 0);
}

static bool vis_spi_ready335_locked(struct vis_ctx *ctx)
{
	u8 st = 0;
	int i;

	if (vis_read_write_status_locked(ctx, &st))
		return false;
	if (st == 0x83)
		return true;
	if ((st & 0x7c) || !(st & 0x02)) {
		if (vis_spi_unlock_locked(ctx))
			return false;
	}

	for (i = 0; i < 500; i++) {
		if (!ctx->reset_high)
			return false;
		if (vis_read_write_status_locked(ctx, &st))
			return false;
		if ((st & 0x81) == 0x81)
			return true;
		usleep_range(1000, 1100);
	}
	return false;
}

static u8 vis_get_op_cmd(struct vis_ctx *ctx, u32 op_type, u8 *addr_bw, u8 *data_bw)
{
	u8 bw = ctx->spi_data_buswidth;
	bool addr1 = (ctx->spi_addr_single_line == 1);

	*data_bw = (bw == 2 || bw == 4) ? bw : 1;
	*addr_bw = addr1 ? 1 : *data_bw;

	if (op_type == 0) {
		if (bw == 2)
			return addr1 ? 0xc5 : 0x45;
		if (bw == 4)
			return addr1 ? 0xe5 : 0x48;
		return 0x42;
	}
	if (op_type == 1) {
		if (bw == 2)
			return addr1 ? 0xc8 : 0x65;
		if (bw == 4)
			return addr1 ? 0xe8 : 0x68;
		return 0x62;
	}
	return 0x42;
}

static long vis_spi_write_mem(struct vis_ctx *ctx, u32 addr, const u8 *data,
			      u32 length, u32 op_type)
{
	u8 addr_bw, data_bw, opcode;
	u32 off = 0, remaining = length;
	long ret = VIS_OK;

	if (!ctx || !ctx->spi || !ctx->mem_tx || !data || !length)
		return VIS_ERR_NOMEM;

	opcode = vis_get_op_cmd(ctx, op_type, &addr_bw, &data_bw);

	mutex_lock(&ctx->reg_lock);
	while (remaining > 0) {
		u32 chunk = min(remaining, ctx->mem_tx_size);
		struct spi_mem_op op = SPI_MEM_OP(
			SPI_MEM_OP_CMD(opcode, 1),
			SPI_MEM_OP_ADDR(4, addr, addr_bw),
			SPI_MEM_OP_NO_DUMMY,
			SPI_MEM_OP_DATA_OUT(chunk, ctx->mem_tx, data_bw));
		int err;

		op.max_freq = ctx->clock_rate;
		memcpy(ctx->mem_tx, data + off, chunk);

		if (!vis_spi_ready335_locked(ctx)) {
			ret = VIS_ERR_NOT_READY;
			break;
		}

		err = spi_mem_adjust_op_size(&ctx->mem, &op);
		if (err) {
			dev_warn_ratelimited(&ctx->spi->dev,
					     "VIS spi_mem_adjust_op_size err=%d\n", err);
		} else if (op.data.nbytes && op.data.nbytes < chunk) {
			chunk = op.data.nbytes;
		}

		err = spi_mem_exec_op(&ctx->mem, &op);
		if (err) {
			/* Fallback to 1-1-2 or single wire if controller rejected 1-2-2 */
			if (err == -EOPNOTSUPP && addr_bw == 2) {
				struct spi_mem_op fb = SPI_MEM_OP(
					SPI_MEM_OP_CMD(op_type == 1 ? 0xc8 : 0xc5, 1),
					SPI_MEM_OP_ADDR(4, addr, 1),
					SPI_MEM_OP_NO_DUMMY,
					SPI_MEM_OP_DATA_OUT(chunk, ctx->mem_tx, 2));

				fb.max_freq = ctx->clock_rate;
				err = spi_mem_exec_op(&ctx->mem, &fb);
			}
			if (err) {
				dev_err_ratelimited(&ctx->spi->dev,
						    "VIS spi_mem_exec_op addr=0x%08x len=%u err=%d\n",
						    addr, chunk, err);
				ret = VIS_ERR_SPI_XFER;
				break;
			}
		}

		off += chunk;
		remaining -= chunk;
		if (op_type == 0)
			addr += chunk;
	}
	mutex_unlock(&ctx->reg_lock);
	return ret;
}

bool vis_reg_write(struct vis_ctx *ctx, u32 addr, u32 value)
{
	__le32 le_val = cpu_to_le32(value);

	if (!ctx || !ctx->spi)
		return false;

	if (ctx->spi_api_mode & BIT(0))
		return vis_spi_write_mem(ctx, addr, (const u8 *)&le_val, 4, 0) == VIS_OK;

	mutex_lock(&ctx->reg_lock);
	if (!vis_spi_ready335_locked(ctx)) {
		mutex_unlock(&ctx->reg_lock);
		return false;
	}
	{
		u8 tx[12] = { 0 };
		int err;

		tx[0] = 0x42;
		put_unaligned_be32(addr, tx + 1);
		put_unaligned_le32(value, tx + 5);
		err = vis_spi_xfer_locked(ctx, tx, sizeof(tx), NULL, 0);
		mutex_unlock(&ctx->reg_lock);
		return err == 0;
	}
}

long vis_reg_write_len(struct vis_ctx *ctx, u32 addr, const void *data, u32 len)
{
	if (!ctx || !ctx->spi || !data || !len)
		return VIS_ERR_INVAL;

	if (ctx->spi_api_mode & BIT(1))
		return vis_spi_write_mem(ctx, addr, data, len, 0);

	/* Single-wire fallback */
	mutex_lock(&ctx->reg_lock);
	{
		const u8 *src = data;
		u32 off = 0, rem = len;
		long ret = VIS_OK;

		while (rem > 0) {
			u32 chunk = min_t(u32, rem, 4080);
			u32 aligned = ALIGN(chunk, 4);
			u32 tx_len = ALIGN(aligned + 5, 4) + 4;
			u8 *buf = kzalloc(tx_len, GFP_KERNEL | GFP_DMA);

			if (!buf) {
				ret = VIS_ERR_NOMEM;
				break;
			}
			buf[0] = 0x42;
			put_unaligned_be32(addr + off, buf + 1);
			memcpy(buf + 5, src + off, chunk);
			if (!vis_spi_ready335_locked(ctx)) {
				kfree(buf);
				ret = VIS_ERR_NOT_READY;
				break;
			}
			if (vis_spi_xfer_locked(ctx, buf, tx_len, NULL, 0)) {
				kfree(buf);
				ret = VIS_ERR_SPI_XFER;
				break;
			}
			kfree(buf);
			off += chunk;
			rem -= chunk;
		}
		mutex_unlock(&ctx->reg_lock);
		return ret;
	}
}

bool vis_reg_read(struct vis_ctx *ctx, u32 addr, u32 *value)
{
	u8 cmd_addr[8] = { 0 };
	u8 cmd_rd[8] = { 0 };
	u8 rx[8] = { 0 };
	int err;

	if (!ctx || !ctx->spi || !value)
		return false;

	mutex_lock(&ctx->reg_lock);
	if (!vis_spi_ready335_locked(ctx)) {
		mutex_unlock(&ctx->reg_lock);
		return false;
	}
	cmd_addr[0] = 0x43;
	put_unaligned_be32(addr, cmd_addr + 1);
	err = vis_spi_xfer_locked(ctx, cmd_addr, sizeof(cmd_addr), NULL, 0);
	if (err || !vis_spi_ready335_locked(ctx)) {
		mutex_unlock(&ctx->reg_lock);
		return false;
	}
	cmd_rd[0] = 0x44;
	err = vis_spi_xfer_locked(ctx, cmd_rd, sizeof(cmd_rd), rx, sizeof(rx));
	mutex_unlock(&ctx->reg_lock);
	if (err)
		return false;

	*value = get_unaligned_le32(rx + 1);
	return true;
}

bool vis_reg_read_amount(struct vis_ctx *ctx, u32 addr, u32 len, u8 *out_buf)
{
	u32 buf_len;
	u8 cmd_addr[8] = { 0 };
	u8 *tx, *rx;
	int err;

	if (!ctx || !ctx->spi || !out_buf || !len)
		return false;

	buf_len = ALIGN(len + 5, 4) + 4;
	tx = kzalloc(buf_len, GFP_KERNEL | GFP_DMA);
	rx = kzalloc(buf_len, GFP_KERNEL | GFP_DMA);
	if (!tx || !rx) {
		kfree(tx);
		kfree(rx);
		return false;
	}
	memset(out_buf, 0, len);

	mutex_lock(&ctx->reg_lock);
	if (!vis_spi_ready335_locked(ctx)) {
		mutex_unlock(&ctx->reg_lock);
		goto err_free;
	}
	cmd_addr[0] = 0x43;
	put_unaligned_be32(addr, cmd_addr + 1);
	cmd_addr[5] = (u8)(len >> 2);
	err = vis_spi_xfer_locked(ctx, cmd_addr, sizeof(cmd_addr), NULL, 0);
	if (err || !vis_spi_ready335_locked(ctx)) {
		mutex_unlock(&ctx->reg_lock);
		goto err_free;
	}
	tx[0] = 0x44;
	err = vis_spi_xfer_locked(ctx, tx, buf_len, rx, buf_len);
	mutex_unlock(&ctx->reg_lock);
	if (err)
		goto err_free;

	memcpy(out_buf, rx + 1, len);
	kfree(tx);
	kfree(rx);
	return true;

err_free:
	kfree(tx);
	kfree(rx);
	return false;
}

long vis_reg_poll(struct vis_ctx *ctx, u32 reg, u32 expect, u32 mask, u32 timeout_ms)
{
	s64 start_ms = ktime_to_ms(ktime_get());
	u32 val = 0;
	int i;

	for (i = 0; i < 334; i++) {
		if (!vis_reg_read(ctx, reg, &val))
			return VIS_ERR_GENERAL;
		if ((val & mask) == expect)
			return VIS_OK;
		if ((ktime_to_ms(ktime_get()) - start_ms) > (s64)timeout_ms)
			return VIS_ERR_TIMEOUT;
		usleep_range(3000, 3100);
	}
	return VIS_ERR_TIMEOUT;
}

long vis_api_write_noclean(struct vis_ctx *ctx, u32 cmd)
{
	long ret = vis_reg_poll(ctx, VIS_REG_API_CMD, 0xffffffffU, 0xffffffffU, 300);

	if (ret)
		return ret;
	if (!vis_reg_write(ctx, VIS_REG_API_CMD, cmd))
		return VIS_ERR_GENERAL;
	return VIS_OK;
}

long vis_api_write(struct vis_ctx *ctx, u32 cmd)
{
	long ret = vis_api_write_noclean(ctx, cmd);

	if (ret)
		return ret;
	return vis_reg_poll(ctx, VIS_REG_API_QUEUE, 1, 1, 300);
}

long vis_api_read(struct vis_ctx *ctx, u32 cmd, u32 *out_val)
{
	long ret, poll_ret;

	ret = vis_reg_poll(ctx, VIS_REG_API_CMD, 0xffffffffU, 0xffffffffU, 300);
	if (ret)
		return ret;
	ret = vis_reg_poll(ctx, VIS_REG_API_QUEUE, 1, 1, 300);
	if (ret)
		return ret;
	if (!vis_reg_write(ctx, VIS_REG_API_CMD, cmd))
		return VIS_ERR_GENERAL;
	ret = vis_reg_poll(ctx, VIS_REG_API_CMD, 0xffffffffU, 0xffffffffU, 300);
	if (ret)
		return ret;
	poll_ret = vis_reg_poll(ctx, VIS_REG_API_QUEUE, 1, 1, 300);
	if (!vis_reg_read(ctx, VIS_REG_API_RET, out_val))
		return VIS_ERR_GENERAL;
	return poll_ret;
}

long vis_send_device_cmd(struct vis_ctx *ctx, u8 type, u8 sub_type, u16 value)
{
	u8 buf[4] = {
		(u8)(value & 0xff),
		(u8)(value >> 8),
		sub_type,
		type,
	};
	long ret = VIS_ERR_GENERAL;
	int i;

	if (vis_reg_poll(ctx, VIS_REG_API_QUEUE, 1, 1, 300))
		dev_warn_ratelimited(&ctx->spi->dev,
				     "VIS API queue busy before cmd %02x/%02x\n",
				     type, sub_type);

	for (i = 0; i < 10; i++) {
		ret = vis_reg_write_len(ctx, VIS_REG_API_CMD, buf, sizeof(buf));
		if (vis_reg_poll(ctx, VIS_REG_API_QUEUE, 1, 1, 300) == VIS_OK)
			break;
	}
	return ret;
}

long vis_send_burst_cmd(struct vis_ctx *ctx, u32 length, const u8 *data)
{
	if (!data || !length || length > 0x40000)
		return VIS_ERR_INVAL;
	return vis_reg_write_len(ctx, VIS_REG_BURST_CMD, data, length);
}

/* ==================== GPIO & Power Sequencing ==================== */

static int vis_req_gpio(struct spi_device *spi, const char *prop,
			struct gpio_desc **out, enum gpiod_flags flags)
{
	int num, ret;
	unsigned long gpio_flags;

	num = of_get_named_gpio(spi->dev.of_node, prop, 0);
	if (num < 0)
		return num;

	gpio_flags = (flags == GPIOD_IN) ? GPIOF_IN :
		((flags == GPIOD_OUT_HIGH) ? GPIOF_OUT_INIT_HIGH : GPIOF_OUT_INIT_LOW);
	ret = devm_gpio_request_one(&spi->dev, num, gpio_flags, prop);
	if (ret)
		return ret;
	*out = gpio_to_desc(num);
	return 0;
}

int vis_gpio_init(struct vis_ctx *ctx)
{
	struct spi_device *spi = ctx->spi;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko vis_spi: I believe emm, I dont know, I just want 99\n");
		}
	}
	ret = vis_req_gpio(spi, "nvt,always08", &ctx->always08, GPIOD_OUT_HIGH);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "VIS always08 GPIO\n");

	ret = vis_req_gpio(spi, "nvt,always18", &ctx->always18, GPIOD_OUT_HIGH);
	if (ret) {
		ctx->reg_ason_1p8 = devm_regulator_get(&spi->dev, "ason_1p8");
		if (IS_ERR(ctx->reg_ason_1p8)) {
			ret = PTR_ERR(ctx->reg_ason_1p8);
			ctx->reg_ason_1p8 = NULL;
			return dev_err_probe(&spi->dev, ret, "VIS always18 GPIO/regulator\n");
		}
		ret = regulator_enable(ctx->reg_ason_1p8);
		if (ret)
			return ret;
		ctx->reg_ason_1p8_en = true;
	}

	if (ctx->enable_always_on_1p2) {
		ret = vis_req_gpio(spi, "nvt,always12", &ctx->always12, GPIOD_OUT_HIGH);
		if (ret) {
			ctx->reg_ason_1p2 = devm_regulator_get(&spi->dev, "ason_1p2");
			if (IS_ERR(ctx->reg_ason_1p2)) {
				ctx->reg_ason_1p2 = NULL;
			} else {
				ret = regulator_enable(ctx->reg_ason_1p2);
				if (ret)
					return ret;
				ctx->reg_ason_1p2_en = true;
			}
		}
	}

	ret = vis_req_gpio(spi, "nvt,resetN", &ctx->reset_n, GPIOD_OUT_LOW);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "VIS resetN GPIO\n");
	ctx->reset_high = false;

	ret = vis_req_gpio(spi, "nvt,ready", &ctx->ready, GPIOD_IN);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "VIS ready GPIO\n");

	mt6685_set_335_dcxo_mode(0);
	return 0;
}

void vis_gpio_set_frc_clock(struct vis_ctx *ctx, bool enable)
{
	if (!ctx)
		return;
	ctx->frc_clk_en = enable;
	mt6685_set_335_dcxo(enable);
}

int vis_gpio_set_pin(struct vis_ctx *ctx, u32 pin_type, int val)
{
	int on = val ? 1 : 0;

	if (!ctx)
		return VIS_ERR_GENERAL;

	switch (pin_type) {
	case 0:
		if (!ctx->always08)
			return VIS_ERR_GENERAL;
		gpiod_set_raw_value_cansleep(ctx->always08, on);
		return 0;
	case 1:
		if (ctx->always18) {
			gpiod_set_raw_value_cansleep(ctx->always18, on);
			return 0;
		}
		if (!ctx->reg_ason_1p8)
			return VIS_ERR_GENERAL;
		if (on && !ctx->reg_ason_1p8_en) {
			int ret = regulator_enable(ctx->reg_ason_1p8);

			if (!ret)
				ctx->reg_ason_1p8_en = true;
			return ret;
		}
		if (!on && ctx->reg_ason_1p8_en) {
			int ret = regulator_disable(ctx->reg_ason_1p8);

			if (!ret)
				ctx->reg_ason_1p8_en = false;
			return ret;
		}
		return 0;
	case 2:
		if (ctx->always12) {
			gpiod_set_raw_value_cansleep(ctx->always12, on);
			return 0;
		}
		if (!ctx->reg_ason_1p2)
			return VIS_ERR_GENERAL;
		if (on && !ctx->reg_ason_1p2_en) {
			int ret = regulator_enable(ctx->reg_ason_1p2);

			if (!ret)
				ctx->reg_ason_1p2_en = true;
			return ret;
		}
		if (!on && ctx->reg_ason_1p2_en) {
			int ret = regulator_disable(ctx->reg_ason_1p2);

			if (!ret)
				ctx->reg_ason_1p2_en = false;
			return ret;
		}
		return 0;
	case 3:
		if (!ctx->reset_n)
			return VIS_ERR_GENERAL;
		ctx->reset_high = (on != 0);
		gpiod_set_raw_value_cansleep(ctx->reset_n, on);
		return 0;
	case 8:
		vis_gpio_set_frc_clock(ctx, on != 0);
		return 0;
	default:
		return 0;
	}
}

long vis_gpio_power_on(struct vis_ctx *ctx)
{
	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	vis_gpio_set_pin(ctx, 0, 1);
	usleep_range(4500, 4600);
	vis_gpio_set_pin(ctx, 1, 1);
	if (ctx->enable_always_on_1p2) {
		usleep_range(4500, 4600);
		vis_gpio_set_pin(ctx, 2, 1);
	}
	usleep_range(12000, 12100);
	pinctrl_pm_select_default_state(&ctx->spi->dev);
	vis_gpio_set_frc_clock(ctx, true);
	usleep_range(10000, 10100);
	vis_gpio_set_frc_clock(ctx, false);
	usleep_range(2000, 2100);
	return VIS_OK;
}

long vis_gpio_power_off(struct vis_ctx *ctx)
{
	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	vis_gpio_set_pin(ctx, 3, 0);
	usleep_range(10000, 11000);
	vis_gpio_set_frc_clock(ctx, false);
	usleep_range(2500, 3000);
	pinctrl_pm_select_sleep_state(&ctx->spi->dev);
	if (ctx->enable_always_on_1p2) {
		vis_gpio_set_pin(ctx, 2, 0);
		usleep_range(10000, 11000);
	}
	vis_gpio_set_pin(ctx, 1, 0);
	usleep_range(10000, 11000);
	vis_gpio_set_pin(ctx, 0, 0);
	usleep_range(10000, 11000);
	return VIS_OK;
}

long vis_gpio_semi_power_on(struct vis_ctx *ctx)
{
	u32 val = 0;
	int i;

	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	for (i = 0; i < 21; i++) {
		vis_gpio_set_frc_clock(ctx, true);
		usleep_range(10000, 10100);
		vis_gpio_set_pin(ctx, 3, 1);
		usleep_range(12000, 12100);

		if (ctx->enable_check_ready_pin && !vis_gpio_get_ready(ctx))
			goto retry;

		if (!ctx->enable_check_rom_state)
			return VIS_OK;

		usleep_range(5000, 5100);
		val = 0;
		if (vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &val) &&
		    val == VIS_MAGIC_ROM_READY)
			return VIS_OK;

retry:
		dev_warn(&ctx->spi->dev,
			 "VIS semi_power_on retry %d (ready=%d rom=0x%08x)\n",
			 i + 1, vis_gpio_get_ready(ctx), val);
		vis_gpio_set_frc_clock(ctx, false);
		usleep_range(10000, 10100);
		vis_gpio_set_pin(ctx, 3, 0);
		usleep_range(2500, 3000);
	}
	return VIS_ERR_TIMEOUT;
}

long vis_gpio_semi_power_off(struct vis_ctx *ctx)
{
	if (!ctx || !ctx->spi)
		return VIS_ERR_GENERAL;

	vis_gpio_set_pin(ctx, 3, 0);
	usleep_range(10000, 11000);
	vis_gpio_set_frc_clock(ctx, false);
	usleep_range(2500, 3000);
	return VIS_OK;
}

long vis_gpio_frc_reset(struct vis_ctx *ctx)
{
	u32 val = 0;
	int i;

	if (!ctx || !ctx->reset_n)
		return VIS_ERR_GENERAL;

	for (i = 0; i < 4; i++) {
		vis_gpio_set_pin(ctx, 3, 0);
		mdelay(11);
		vis_gpio_set_pin(ctx, 3, 1);
		mdelay(11);
		if (vis_reg_read(ctx, VIS_REG_ROM_INIT_STAT, &val) &&
		    val == VIS_MAGIC_ROM_READY)
			return VIS_OK;
		msleep(20);
	}
	return VIS_ERR_TIMEOUT;
}

int vis_gpio_get_ready(struct vis_ctx *ctx)
{
	if (!ctx || !ctx->ready)
		return 0;
	return gpiod_get_raw_value_cansleep(ctx->ready);
}

/* ==================== Netlink (Protocol 30) ==================== */

int vis_notify_send_msg(struct vis_ctx *ctx, const char *buf, u16 len)
{
	struct sk_buff *skb;
	struct nlmsghdr *nlh;

	if (!ctx || !ctx->nl_sock || !buf || !len)
		return VIS_ERR_GENERAL;

	skb = nlmsg_new(len, GFP_ATOMIC);
	if (!skb)
		return VIS_ERR_GENERAL;

	nlh = nlmsg_put(skb, 0, 0, VIS_NETLINK_PROTO, len, 0);
	if (!nlh) {
		kfree_skb(skb);
		return VIS_ERR_GENERAL;
	}
	memcpy(nlmsg_data(nlh), buf, len);
	netlink_unicast(ctx->nl_sock, skb, VIS_NETLINK_DST_PORT, MSG_DONTWAIT);
	return 0;
}

static void vis_notify_rcv_msg(struct sk_buff *skb)
{
	struct nlmsghdr *nlh;

	if (!skb || skb->len < NLMSG_HDRLEN)
		return;
	nlh = nlmsg_hdr(skb);
	if (nlmsg_data(nlh) && g_vis)
		vis_notify_send_msg(g_vis, "hello users!!!", 14);
}

int vis_notify_init(struct vis_ctx *ctx)
{
	struct netlink_kernel_cfg cfg = {
		.input = vis_notify_rcv_msg,
	};

	if (ctx->nl_sock)
		return 0;
	ctx->nl_sock = netlink_kernel_create(&init_net, VIS_NETLINK_PROTO, &cfg);
	if (!ctx->nl_sock) {
		dev_err(&ctx->spi->dev, "VIS netlink protocol %d create failed\n",
			VIS_NETLINK_PROTO);
		return VIS_ERR_GENERAL;
	}
	return 0;
}

void vis_notify_exit(struct vis_ctx *ctx)
{
	if (ctx && ctx->nl_sock) {
		netlink_kernel_release(ctx->nl_sock);
		ctx->nl_sock = NULL;
	}
}
