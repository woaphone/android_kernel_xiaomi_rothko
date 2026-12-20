/* SPDX-License-Identifier: GPL-2.0 */
#ifndef N12_VIS_DISPLAY_INTERNAL_H
#define N12_VIS_DISPLAY_INTERNAL_H

#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/ioctl.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>
#include <linux/spi/spi-mem.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "vis_display.h"

/* Novatek VIS internal result codes (exact match to stock vis_display.ko). */
#define VIS_OK			0L
#define VIS_ERR_COPY		0xdeadffffL
#define VIS_ERR_GENERAL		0xdeadfffeL
#define VIS_ERR_NOT_READY	0xdeadfffdL
#define VIS_ERR_INVAL		0xdeadfffcL
#define VIS_ERR_SPI_XFER	0xdeadfffbL
#define VIS_ERR_NOMEM		0xdeadfffaL
#define VIS_ERR_FW		0xdeadfff9L
#define VIS_ERR_DDIC		0xdeadfff8L
#define VIS_ERR_TIMEOUT		0xdeadfff7L
#define VIS_ERR_POWER_REJECT	0xdeadfff6L

/* Default SPI & memory buffer sizing */
#define VIS_SPI_DEFAULT_RATE	24000000U
#define VIS_SPI_MEM_TX_SIZE	24576U
#define VIS_SPI_MEM_RX_SIZE	4096U
#define VIS_NETLINK_PROTO	30
#define VIS_NETLINK_DST_PORT	100

/* ASIC mailbox / control registers */
#define VIS_REG_ROM_CMD		0x9f0a0000U
#define VIS_REG_ROM_CSUM_STAT	0x9f0a0004U
#define VIS_REG_ROM_INIT_STAT	0x9f0a000cU
#define VIS_REG_FB_API_CMD	0x9f0a0010U
#define VIS_REG_FB_IMG_META	0x9f0a0020U
#define VIS_REG_FB_CHK0_META	0x9f0a0030U
#define VIS_REG_FB_CHK1_META	0x9f0a0040U

#define VIS_REG_MC_CMD		0x9f0a0080U
#define VIS_REG_MC_CSUM_STAT	0x9f0a0084U
#define VIS_REG_FB_READY_STAT	0x9f0a008cU
#define VIS_REG_MC_API_CMD	0x9f0a0090U
#define VIS_REG_NAON_STAT	0x9f0a009cU
#define VIS_REG_MC_IMG_META	0x9f0a00a0U
#define VIS_REG_MC_CHK0_META	0x9f0a00b0U
#define VIS_REG_MC_CHK1_META	0x9f0a00c0U

#define VIS_REG_USECASE_SYS	0x9f0a00d0U
#define VIS_REG_ANALOG_SW_STAT	0x9f0a00e4U
#define VIS_REG_PQ_DONE		0x9f0a00f8U
#define VIS_REG_HEARTBEAT_TX	0x9f0a0110U
#define VIS_REG_HEARTBEAT_RX	0x9f0a0114U
#define VIS_REG_API_CMD		0x9f0a0120U
#define VIS_REG_API_QUEUE	0x9f0a0124U
#define VIS_REG_API_RET		0x9f0a0128U
#define VIS_REG_BURST_CMD	0x9f0a0140U
#define VIS_REG_TE_SOURCE	0x9f0a017cU
#define VIS_REG_FACTORY_STAT	0x9f0a0180U
#define VIS_REG_FACTORY_CRC_RES	0x9f0a0184U
#define VIS_REG_FACTORY_RX_DONE	0x9f0a0190U
#define VIS_REG_FACTORY_RX_RES	0x9f0a0194U
#define VIS_REG_PANEL_ESD	0x9f0a01c4U
#define VIS_REG_FACTORY_DDIC	0x9f0a01c8U
#define VIS_REG_PANEL_VER_CHK	0x9f0a02d8U
#define VIS_REG_PANEL_DATA	0x9f0a0300U

#define VIS_REG_PQ_WB_335	0x9f0a07d8U
#define VIS_REG_PQ_PANEL_VER	0x9f0a07f8U
#define VIS_REG_PQ_PCC		0x9f0a0800U
#define VIS_REG_PQ_PANEL_BODY	0x9f0a0898U
#define VIS_REG_PQ_SDR2HDR	0x9f0a0910U

#define VIS_REG_FACTORY_PARAM0	0x9f0a0c00U
#define VIS_REG_FACTORY_PARAM1	0x9f0a0c04U
#define VIS_REG_FACTORY_PARAM2	0x9f0a0c08U
#define VIS_REG_FACTORY_PARAM3	0x9f0a0c10U
#define VIS_REG_FACTORY_PARAM4	0x9f0a0c14U
#define VIS_REG_FACTORY_PARAM5	0x9f0a0c18U
#define VIS_REG_FACTORY_CLR0	0x9f0a0c20U
#define VIS_REG_FACTORY_CLR1	0x9f0a0c24U
#define VIS_REG_FACTORY_CLR2	0x9f0a0c28U
#define VIS_REG_FACTORY_CLR3	0x9f0a0c30U
#define VIS_REG_FACTORY_CLR4	0x9f0a0c34U
#define VIS_REG_FACTORY_CLR5	0x9f0a0c38U

#define VIS_REG_CHIP_ID		0xc00c002cU
#define VIS_REG_CLK_TUNE	0xc00c033cU
#define VIS_REG_NO_RESET_PIN	0xd00c0000U

/* Boot state magic values in VIS_REG_ROM_INIT_STAT */
#define VIS_MAGIC_ROM_READY	0x72318888U
#define VIS_MAGIC_FASTBOOT	0x72317777U
#define VIS_MAGIC_MAINCODE	0x72316666U
#define VIS_MAGIC_CSUM_PASS	0x72310888U
#define VIS_MAGIC_CSUM_FAIL	0x72310fffU

/* Power status enum (0..7) */
enum vis_power_status {
	VIS_PWR_NO_POWER = 0,
	VIS_PWR_SEMI_POWER = 1,
	VIS_PWR_POWER_ON = 2,
	VIS_PWR_TO_SEMI_POWER = 3,
	VIS_PWR_TO_NO_POWER = 4,
	VIS_PWR_STANDBY = 5,
	VIS_PWR_SEMI_POWER_ON = 6,
	VIS_PWR_PRELOAD_BOOTCODE = 7,
};

/* Power control commands (0..10) */
enum vis_power_cmd {
	VIS_PWR_CMD_POWER_ON = 0,
	VIS_PWR_CMD_POWER_OFF = 1,
	VIS_PWR_CMD_SEMI_POWER_ON = 2,
	VIS_PWR_CMD_SEMI_POWER_OFF = 3,
	VIS_PWR_CMD_STANDBY_POWER_OFF = 4,
	VIS_PWR_CMD_FRC_RESET = 5,
	VIS_PWR_CMD_FORCE_POWER_OFF = 6,
	VIS_PWR_CMD_FORCE_SEMI_POWER_OFF = 7,
	VIS_PWR_CMD_STATE_6_TO_2 = 8,
	VIS_PWR_CMD_STATE_5_1_OR_2_6 = 9,
	VIS_PWR_CMD_RESET_INTO_SEMI_POWER = 10,
};

/* IC stage enum */
enum vis_ic_stage {
	VIS_STAGE_ROM = 0,
	VIS_STAGE_BOOTCODE = 1,
	VIS_STAGE_MAINCODE = 2,
	VIS_STAGE_UNKNOWN = 6,
};

/* Firmware code types */
enum vis_code_type {
	VIS_CODE_FASTBOOT = 0,
	VIS_CODE_MAINCODE = 1,
	VIS_CODE_MAINCODE_AES = 4,
};

/* Scenarios */
#define VIS_SCENARIO_AB		0U
#define VIS_SCENARIO_DB		1U
#define VIS_SCENARIO_D2		5U
#define VIS_SCENARIO_AES	0x32U

/* PQ pending flags */
#define VIS_PQ_FLAG_PANEL	BIT(0)
#define VIS_PQ_FLAG_SDR2HDR	BIT(1)
#define VIS_PQ_FLAG_PCC		BIT(3)
#define VIS_PQ_FLAG_WB		BIT(4)
#define VIS_PQ_FLAG_ALL		0xfeU

/* IOCTL ABI: all 34 commands are encoded with _IOW('n', nr, size) */
#define VIS_IOC_MAGIC			'n'
#define NVT_IOC_WR_USECASE		_IOW(VIS_IOC_MAGIC, 0x01, u8[160])
#define NVT_IOC_WR_PQ			_IOW(VIS_IOC_MAGIC, 0x02, u8[8])
#define NVT_IOC_WR_PCC			_IOW(VIS_IOC_MAGIC, 0x04, u8[152])
#define NVT_IOC_WR_POWER		_IOW(VIS_IOC_MAGIC, 0x06, u32)
#define NVT_IOC_WR_RESET		_IOW(VIS_IOC_MAGIC, 0x07, u32)
#define NVT_IOC_WR_FRC_STATUS		_IOW(VIS_IOC_MAGIC, 0x08, u8[8])
#define NVT_IOC_RD_ABNORMAL_STATUS	_IOW(VIS_IOC_MAGIC, 0x0d, u32)
#define NVT_IOC_RD_READY_STATUS		_IOW(VIS_IOC_MAGIC, 0x0f, u32)
#define NVT_IOC_WR_DSI_CLOCK_SWITCH	_IOW(VIS_IOC_MAGIC, 0x11, u32)
#define NVT_IOC_WR_ESD			_IOW(VIS_IOC_MAGIC, 0x12, u32)
#define NVT_IOC_WR_TIMESTAMP		_IOW(VIS_IOC_MAGIC, 0x13, u32)
#define NVT_IOC_RD_REGISTER		_IOW(VIS_IOC_MAGIC, 0x14, u8[8])
#define NVT_IOC_WR_DEBUG		_IOW(VIS_IOC_MAGIC, 0x64, u32)
#define NVT_IOC_WR_TEST			_IOW(VIS_IOC_MAGIC, 0x65, u32)
#define NVT_IOC_WR_SPI_SPEED		_IOW(VIS_IOC_MAGIC, 0x66, u32)
#define NVT_IOC_WR_BASETEST		_IOW(VIS_IOC_MAGIC, 0x68, u8[32])
#define NVT_IOC_WR_VERIFY		_IOW(VIS_IOC_MAGIC, 0x69, u32)
#define NVT_IOC_WR_S_TIME		_IOW(VIS_IOC_MAGIC, 0x6b, u8[16])
#define NVT_IOC_WR_WATCHDOG		_IOW(VIS_IOC_MAGIC, 0x71, u8[20])
#define NVT_IOC_WR_FACTORY		_IOW(VIS_IOC_MAGIC, 0x72, u8[64])
#define NVT_IOC_WR_DSI			_IOW(VIS_IOC_MAGIC, 0x75, u32)
#define NVT_IOC_RD_ABNORMAL_GPIO	_IOW(VIS_IOC_MAGIC, 0x76, u32)
#define NVT_IOC_WR_SDR2HDR_CURVE_335	_IOW(VIS_IOC_MAGIC, 0x77, u8[432])
#define NVT_IOC_WR_PANEL_METADATA_335	_IOW(VIS_IOC_MAGIC, 0x7a, u8[112])
#define NVT_IOC_RD_USECASE_INFO_DRIVER	_IOW(VIS_IOC_MAGIC, 0x7b, u8[160])
#define NVT_IOC_WR_STEP_TEST		_IOW(VIS_IOC_MAGIC, 0x7c, u8[8])
#define NVT_IOC_WR_HDR10HLG_METADATA	_IOW(VIS_IOC_MAGIC, 0x7e, u8[36])
#define NVT_IOC_WR_HDR_LIGHT_PLUS_TEST	_IOW(VIS_IOC_MAGIC, 0x7f, u8[12])
#define NVT_IOC_WR_AES_TEST		_IOW(VIS_IOC_MAGIC, 0x80, u8[64])
#define NVT_IOC_RD_PANEL_LCM_ID		_IOW(VIS_IOC_MAGIC, 0x81, u32)
#define NVT_IOC_RD_USECASE_ID		_IOW(VIS_IOC_MAGIC, 0x82, u32)
#define NVT_IOC_SET_TRICKING		_IOW(VIS_IOC_MAGIC, 0x83, u32)
#define NVT_IOC_WR_DRM_COLOR_MODE	_IOW(VIS_IOC_MAGIC, 0x84, u8[56])
#define NVT_IOC_WR_LIGHTPLUS_ON_PARAM	_IOW(VIS_IOC_MAGIC, 0x85, u32)

struct vis_code_info {
	u32 image_offset;
	u32 image_addr;
	u32 image_size;
	u32 image_csum;
	u32 chunk0_offset;
	u32 chunk0_addr;
	u32 chunk0_size;
	u32 chunk0_csum;
	u32 chunk1_offset;
	u32 chunk1_addr;
	u32 chunk1_size;
	u32 chunk1_csum;
	u32 api_cmd;
	u32 image_meta_reg;
	u32 chunk0_meta_reg;
	u32 chunk1_meta_reg;
	u32 api_cmd_reg;
};

struct vis_usecase_cmd {
	u32 enScenario;			/* 0x00 */
	u32 rsv_04[2];			/* 0x04..0x0b */
	u32 enMEMC;			/* 0x0c */
	u32 enMEMCAlt;			/* 0x10 */
	u8  bUseMEMCAlt;		/* 0x14 */
	u8  pad_15[3];			/* 0x15..0x17 */
	u32 enSharpness;		/* 0x18 */
	u32 enSDR2HDR;			/* 0x1c */
	u32 enCCE;			/* 0x20 */
	u32 enLUT3D;			/* 0x24 */
	u32 enPCC;			/* 0x28 */
	u32 rsv_2c;			/* 0x2c */
	u32 enResRx0;			/* 0x30 */
	u32 rsv_34;			/* 0x34 */
	u32 enResTx0;			/* 0x38 */
	u32 enFrameRateTx0;		/* 0x3c */
	u32 enFormatRx0;		/* 0x40 */
	u32 enFormatTx0;		/* 0x44 */
	u32 u32DataRateRx0;		/* 0x48 */
	u32 u32DataRateTx0;		/* 0x4c */
	u32 enColorMode;		/* 0x50 */
	u32 enMEMCLowLatency;		/* 0x54 */
	u32 enMixerWB;			/* 0x58 */
	u8  bForceUsecaseChange;	/* 0x5c */
	u8  pad_5d[3];			/* 0x5d..0x5f */
	u32 enOSDBit;			/* 0x60 */
	u8  bEnableDebugLine;		/* 0x64 */
	u8  pad_65[3];			/* 0x65..0x67 */
	u32 u32ThermalThreshold;	/* 0x68 */
	u32 enSharpnessEnable;		/* 0x6c */
	u32 enNovaMEMC;			/* 0x70 */
	u32 enDisplayMode;		/* 0x74 */
	u32 enLDSRMode;			/* 0x78 */
	u32 enUsecaseTrigger;		/* 0x7c */
	u8  EN_30To60Fix120;		/* 0x80 */
	u8  pad_81[3];			/* 0x81..0x83 */
	u32 u32MEMCPowerSavingMode;	/* 0x84 */
	u32 u32MEMCGameType;		/* 0x88 */
	u8  bExtraFlag140;		/* 0x8c */
	u8  pad_8d;			/* 0x8d */
	u8  u8ExtraByte142;		/* 0x8e */
	u8  u8ExtraByte143;		/* 0x8f */
	u32 enExpectedInputFramerate;	/* 0x90 */
	u32 enMEMCoffThreshold;		/* 0x94 */
	u8  enLightPlus;		/* 0x98 */
	u8  pad_99[3];			/* 0x99..0x9b */
	u32 LightPlusMode;		/* 0x9c */
};

struct vis_color_mode_335 {
	u16 u16CMGlobalSaturation;
	u16 u16CMGlobalContrast;
	u8  u8CMGlobalBrightness;
	u8  u8CMSkinDataHue;
	u16 u16CMSkinDataSaturation;
};

struct vis_panel_metadata_335 {
	u32 u32Version;
	u8  u8SRGainDisplay;
	u8  u8CCELowGain;
	u8  u8CCEMidGain;
	u8  u8CCEHighGain;
	u8  u8TNRLow[12];
	u8  u8TNRMid[12];
	u8  u8TNRHigh[12];
	u8  u8SDR2HDRGain;
	u8  u8SDR2HDRBLEGain;
	u8  u8Reserved[2];
	struct vis_color_mode_335 stColorMode[2][4];
};

struct vis_pq_setting {
	u32 enType;
	u16 u16Value;
	u16 pad;
};

struct vis_frc_status {
	u32 enstat;
	u32 reserved;
};

struct vis_reg_rw {
	u32 addr;
	u32 value;
};

struct vis_watchdog_cmd {
	u32 pad0;
	u32 encmd;
	u32 send_magic;
	u32 recv_magic;
	u8  bPowerOn;
	u8  bSemiPower;
	u16 pad1;
};

struct vis_light_plus_ioc {
	u32 mode;
	u16 sdr_max_nits;
	u16 pad;
	u32 reserved;
};

struct vis_drm_color_mode_ioc {
	char name[52];
	int value;
};

struct vis_base_test_ioc {
	u32 wr_len;
	u32 pad0;
	u64 wr_buf;
	u32 rd_len;
	u32 pad1;
	u64 rd_buf;
};

struct vis_light_plus_state {
	u32 hdr_light_mode;
	u16 sdr_max_nits;
	u16 hdr_max_nits;
	u16 sdr2hdr_threshold;
	u16 hdr_hdr_threshold;
	u16 sdr2hdr_rate;
	u16 sdr2hdr_threshold_rate;
	u32 on_param;
	u16 last_sdr_max_nits[2];
	u8  change;
	u8  first_param_flag;
	u8  last_param_flag;
};

struct vis_ctx {
	struct spi_device *spi;
	struct spi_mem mem;
	struct miscdevice miscdev;
	bool misc_registered;

	/* Locks */
	spinlock_t spi_lock;
	struct mutex reg_lock;
	struct mutex ioctl_lock;
	struct mutex semi_power_lock;
	struct mutex usecase_lock;
	struct mutex power_lock;
	struct mutex dsi_lock;
	struct mutex dev_list_lock;

	/* Users & fasync */
	unsigned int users;
	struct fasync_struct *async_queue;

	/* SPI DMA-safe buffers */
	u8 *tx_buf;
	u8 *rx_buf;
	u8 *mem_tx;
	u32 mem_tx_size;
	u32 clock_rate;
	u32 spi_api_mode;
	u32 spi_addr_single_line;
	u32 spi_data_buswidth;

	/* GPIOs & regulators */
	struct gpio_desc *always08;
	struct gpio_desc *always18;
	struct gpio_desc *always12;
	struct gpio_desc *reset_n;
	struct gpio_desc *ready;
	struct regulator *reg_ason_1p8;
	struct regulator *reg_ason_1p2;
	bool reg_ason_1p8_en;
	bool reg_ason_1p2_en;
	bool reset_high;
	bool frc_clk_en;

	/* Power & UseCase state */
	u32 power_status;
	u32 ic_stage;
	u32 pre_scenario;
	u32 maincode_type;
	u32 panel_fps;
	u32 dsi_rate;
	bool in_usecase;
	bool reload_pq;
	bool reload_bootcode;
	bool panel_changed;
	bool reload_maincode;
	bool need_esd_check;
	bool need_recovery;
	bool keep_factory_env;
	bool need_osc_tricking;
	bool aes_clk_enabled;
	u8 te_source;
	u8 factory_mode;
	u8 factory_test_mode;
	u32 current_timestamp;
	u32 heartbeat_magic;
	struct vis_usecase_cmd active_usecase;
	struct vis_usecase_cmd driver_usecase;
	struct vis_usecase_cmd esd_usecase;

	/* Firmware & panel data cache */
	struct vis_code_info fastboot_info;
	struct vis_code_info maincode_info;
	u32 lcm_id;
	u32 lcm_id_tmp;
	bool lcm_id_updated;
	bool panel_data_parsed;
	u8 panel_data[192];

	/* PQ cache */
	u8 pq_wait_update;
	u32 pq_usecase_type;
	u8 pcc_metadata[152];
	bool pcc_updated_once;
	u8 sdr2hdr_curve[432];
	bool sdr2hdr_updated_once;
	struct vis_panel_metadata_335 panel_meta;
	bool panel_meta_updated_once;

	/* LightPlus */
	struct vis_light_plus_state lp;

	/* Feature flags (stock defaults) */
	bool enable_check_ready_pin;
	bool enable_check_rom_state;
	bool enable_always_on_1p2;
	bool enable_skip_fps_check;
	bool enable_usecase_fail_reset;
	bool enable_cross_cursor;
	bool enable_debug_number;
	bool support_keep_factory_env;
	bool apply_preload_bootcode;

	/* Preload & Heartbeat & Netlink */
	bool preload_running;
	wait_queue_head_t hb_wait_wq;
	struct workqueue_struct *hb_wq;
	struct work_struct hb_work;
	struct task_struct *hb_task;
	struct sock *nl_sock;
};

/* Global active VIS context and callbacks */
extern struct vis_ctx *g_vis;
extern int vis_debug_level;
extern unsigned int (*g_vis_get_lcm_id_cb)(void);
extern int (*g_vis_osc_tricking_cb)(unsigned int setting);
extern int (*g_vis_send_mipi_cmd_cb)(const struct mi_ddic_cmd *table,
				     unsigned int count, unsigned int format);
extern bool (*g_vis_trig_off_cb)(bool en);
extern void (*g_vis_set_idlemgr_cb)(bool en);
extern int (*g_vis_set_drm_mode_cb)(const char *name, int val);
extern int (*g_vis_get_tricking_status_cb)(void);
extern void *g_vis_esd_ctx;

/* SPI & register layer (vis_display_spi.c) */
int vis_spi_init_ctx(struct vis_ctx *ctx, struct spi_device *spi);
void vis_spi_set_clock(struct vis_ctx *ctx, u32 mhz);
void vis_spi_set_master_clk(struct vis_ctx *ctx, bool enable);
int vis_spi_raw_transfer(struct vis_ctx *ctx, const u8 *tx, u32 tx_len,
			 u8 *rx, u32 rx_len);
bool vis_reg_write(struct vis_ctx *ctx, u32 addr, u32 value);
long vis_reg_write_len(struct vis_ctx *ctx, u32 addr, const void *data, u32 len);
bool vis_reg_read(struct vis_ctx *ctx, u32 addr, u32 *value);
bool vis_reg_read_amount(struct vis_ctx *ctx, u32 addr, u32 len, u8 *out_buf);
long vis_reg_poll(struct vis_ctx *ctx, u32 reg, u32 expect, u32 mask, u32 timeout_ms);
long vis_api_write(struct vis_ctx *ctx, u32 cmd);
long vis_api_write_noclean(struct vis_ctx *ctx, u32 cmd);
long vis_api_read(struct vis_ctx *ctx, u32 cmd, u32 *out_val);
long vis_send_device_cmd(struct vis_ctx *ctx, u8 type, u8 sub_type, u16 value);
long vis_send_burst_cmd(struct vis_ctx *ctx, u32 length, const u8 *data);

/* GPIO & Netlink layer (vis_display_spi.c) */
int vis_gpio_init(struct vis_ctx *ctx);
int vis_gpio_set_pin(struct vis_ctx *ctx, u32 pin_type, int val);
void vis_gpio_set_frc_clock(struct vis_ctx *ctx, bool enable);
long vis_gpio_power_on(struct vis_ctx *ctx);
long vis_gpio_power_off(struct vis_ctx *ctx);
long vis_gpio_semi_power_on(struct vis_ctx *ctx);
long vis_gpio_semi_power_off(struct vis_ctx *ctx);
long vis_gpio_frc_reset(struct vis_ctx *ctx);
int vis_gpio_get_ready(struct vis_ctx *ctx);
int vis_notify_init(struct vis_ctx *ctx);
void vis_notify_exit(struct vis_ctx *ctx);
int vis_notify_send_msg(struct vis_ctx *ctx, const char *buf, u16 len);

/* Firmware & PQ layer (vis_display_fw.c) */
void vis_update_lcmid(struct vis_ctx *ctx);
void vis_set_panel_id(struct vis_ctx *ctx, u32 lcm_id);
u32 vis_boot_get_lcm_id(void);
bool vis_check_file_exist(struct vis_ctx *ctx, const char *name);
long vis_fastboot335(struct vis_ctx *ctx, bool reload_bootcode,
		     bool enable_csum, bool enable_run);
long vis_maincode335(struct vis_ctx *ctx, bool reload_maincode,
		     bool enable_csum, bool enable_run, u32 code_type);
long vis_preload_bootcode(struct vis_ctx *ctx);
void vis_pq_set_wait_flag(struct vis_ctx *ctx, u32 item, bool on);
void vis_pq_set_usecase_type(struct vis_ctx *ctx, u32 type);
long vis_pq_set_pcc(struct vis_ctx *ctx, const void __user *arg);
long vis_pq_set_sdr2hdr_curve(struct vis_ctx *ctx, const void __user *arg);
long vis_pq_set_panel_metadata(struct vis_ctx *ctx, const void __user *arg);
long vis_pq_set_hdr10hlg(struct vis_ctx *ctx, const void __user *arg);
void vis_pq_apply_update(struct vis_ctx *ctx, bool reload_pq);

/* Power, UseCase, LightPlus, Heartbeat & DSI layer (vis_display_ops.c) */
void vis_reset_light_plus_param(struct vis_ctx *ctx);
long vis_ops_set_light_plus(struct vis_ctx *ctx, const void __user *arg);
long vis_send_light_plus_cmd(struct vis_ctx *ctx);
void vis_ops_update_status_by_power(struct vis_ctx *ctx, u32 state);
long vis_ops_power_control(struct vis_ctx *ctx, u32 cmd);
bool vis_ops_update_power_before_usecase(struct vis_ctx *ctx, u32 target);
void vis_ops_wait_semi_power_lock(struct vis_ctx *ctx);
void vis_ops_before_usecase(struct vis_ctx *ctx, u32 target);
void vis_ops_after_usecase_success(struct vis_ctx *ctx, u32 target);
void vis_ops_after_usecase_fail(struct vis_ctx *ctx, u32 target);
long vis_set_usecase335(struct vis_ctx *ctx, const struct vis_usecase_cmd *in);
long vis_factory_set_factory_mode(struct vis_ctx *ctx, u32 fac[16]);
u32 vis_dsi_get_panel_fps_enum(struct vis_ctx *ctx);
bool vis_dsi_is_panel_fps_match(struct vis_ctx *ctx, u32 fps_enum);
long vis_dsi_switch_clock(struct vis_ctx *ctx, u32 opt);
void vis_heartbeat_start(struct vis_ctx *ctx);
void vis_heartbeat_stop(struct vis_ctx *ctx);

#endif
