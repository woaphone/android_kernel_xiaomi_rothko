/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_TUI_DEV_H
#define _MTK_TUI_DEV_H

#include <linux/fs.h>
#include <linux/types.h>

/*
 * ioctl wire values recovered from the stock AArch64 HAL (TW207-miteetuid)
 * disassembly:
 *   0x7402 - TUI_IO_WAITCMD     (4-byte command envelope, /dev/mitee-tui)
 *   0x7403 - TUI_IO_ACK         (16-byte response envelope, /dev/mitee-tui)
 *   0x7405 - register callback  (/dev/mitee-tui-supp)
 *   0x7406 - TUI_IO_ALLOC_SHM   (/dev/mitee-tui)
 *   0x7407 - TUI_IO_GET_RESOLUTION
 * The same WAIT/ACK values appear in the Stage1 skeleton patches
 * (0002: WAIT=0x7402, ACK=0x7403).  ENTER/EXIT below are new kernel-side
 * boundaries added for this port (the stock HAL drives these through the
 * WAIT/ACK command words instead).
 */
#define MTK_TUI_IO_WAITCMD		0x7402U
#define MTK_TUI_IO_ACK			0x7403U
#define MTK_TUI_IO_REGISTER_CALLBACK	0x7405U
#define MTK_TUI_IO_ALLOC_SHM		0x7406U
#define MTK_TUI_IO_GET_RESOLUTION	0x7407U
#define MTK_TUI_IO_ENTER_SESSION	0x7408U
#define MTK_TUI_IO_EXIT_SESSION		0x7409U

/* Secure-world command words carried by the WAIT envelope. */
#define MITEE_TUI_CMD_GET_RESOLUTION	1U
#define MITEE_TUI_CMD_OPEN_SESSION	2U
#define MITEE_TUI_CMD_CLOSE_SESSION	3U

#define MTK_TUI_WAIT_BYTES	4U
#define MTK_TUI_ACK_BYTES	16U
#define MTK_TUI_ACK_MAX		40U

/* Decoded 16-byte response envelope: { u64 user_address, u64 bytes }. */
struct mtk_tui_ack {
	u64 user_address;
	u64 bytes;
};

struct mtk_tui_wait_arg {
	u32 command;
	void __user *buf;
};

struct mtk_tui_ack_arg {
	void __user *buf;
	u32 bytes;
};

struct mtk_tui_shm_arg {
	u32 id;
	u64 size;
};

struct mtk_tui_resolution_arg {
	u32 width;
	u32 height;
	u32 dpi;
};

long mtk_tui_ioctl_main(struct file *filp, unsigned int cmd, unsigned long arg);
long mtk_tui_ioctl_supp(struct file *filp, unsigned int cmd, unsigned long arg);

int mtk_tui_session_enter(void);
int mtk_tui_session_exit(void);
void mtk_tui_session_abort(void);

int mtk_tui_dev_init(void);
void mtk_tui_dev_exit(void);

#endif /* _MTK_TUI_DEV_H */
