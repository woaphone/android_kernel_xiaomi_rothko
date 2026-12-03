/* SPDX-License-Identifier: GPL-2.0 */
#ifndef N12_VIS_DISPLAY_H
#define N12_VIS_DISPLAY_H

#include <linux/rothko_hwid.h>
#include <linux/types.h>
#include "mi_disp_ddic.h"

enum vis_dsi_cmd_type {
	EN_DSI_CMD_POWER_ON = 0,
	EN_DSI_CMD_POWER_OFF = 1,
	EN_DSI_CMD_RESET = 2,
	EN_DSI_CMD_GET_AB_STATUS = 5,
	EN_DSI_CMD_GET_IN_USECASE = 8,
	EN_DSI_CMD_PANEL_ID = 9,
};

struct mi_esd_ctx;

bool is_mi_dev_support_nova(void);
void nvt_get_lcm_id_notify(unsigned int (*get_id)(void));
void vis_display_ops_osc_tricking_notify(int (*osc_tricking)(unsigned int setting));
void vis_display_ops_send_mipi_cmd_notify(int (*send_mipi_cmd)(const struct mi_ddic_cmd *table,
							       unsigned int count,
							       unsigned int format));
void vis_display_ops_trig_off_notify(bool (*trig_off)(bool en));
void vis_display_ops_set_idlemgr_notify(void (*set_idlemgr)(bool en));
void vis_display_ops_set_mtk_drm_mode_notify(int (*set_drm_mode)(const char *name, int val));
void vis_display_ops_get_tricking_status_notify(int (*get_tricking_status)(void));
void vis_mi_esd_ctx_notify(void *esd_ctx);

int vis_fps_notify(unsigned int fps);
int vis_dsi_rate_notify(unsigned int rate);
int vis_dsi_cmd_send(u32 cmd_type, u32 length, const u8 *buffer);
int vis_dsi_cmd_recv(u32 cmd_type, u32 length, u8 *buffer);
int n12_vis_mode_notify(unsigned int fps, unsigned int rate);
int n12_vis_panel_power(bool enable);

u32 vis_display_get_CurrentUsecaseID(void);
u32 vis_display_get_MemcMode(void);
bool vis_display_needRecovery(void);
bool vis_display_ops_requestDisableVidle(void);
long vis_display_ops_analog_switch_on(void);
long vis_display_ops_analog_switch_off(void);
long vis_mi_esd_resetAB(void);
long vis_mi_esd_recover_usecase(void);

/* Actual VIS SPI protocol: no register cache or fabricated READY response. */
int n12_vis_read_register(u32 address, u32 *value);
int n12_vis_write_register(u32 address, u32 value);
int n12_vis_write_memory(u32 address, const void *data, size_t length);

#endif
