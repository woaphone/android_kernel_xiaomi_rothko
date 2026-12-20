/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_TUI_NOTIFY_H
#define _MTK_TUI_NOTIFY_H

#include <linux/bits.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/types.h>

/*
 * OEM evidence used here (aarch64 decompilation of the stock modules):
 *
 *  mitee_rpc_register_callback @ 0x12d0
 *      get_state -> kmalloc(0xcc0) -> mutex -> dedupe on the (state+24,
 *      state+28) key pair: list_del() the old entry, poison it with 0xdead ->
 *      list_add() the new entry.
 *  mitee_smc_notify_init @ 0x7144
 *      stores the transport pointer in the state object.
 *  connect @ 0x7154 / signal @ 0x7220
 *      reach the transport through [ptr+944] -> [+8] -> [+8] -> blr,
 *      put command word 13 on the stack, and set distinct 64-bit bits:
 *      connect = 0x0000000100000000, signal = 0x0000000200000000.
 *
 * The existing optee_notif_send() is only a spinlock + completion (a local
 * wait queue) and is NOT this transport.  Do not substitute it here.
 */

#define MTK_TUI_NOTIFY_CMD            13U
#define MTK_TUI_NOTIFY_CONNECT_BIT    BIT_ULL(40)                   /* 0x0000010000000000ULL */
#define MTK_TUI_NOTIFY_SIGNAL_BIT     (BIT_ULL(41) | BIT_ULL(48))   /* 0x0001020000000000ULL */
#define MTK_TUI_RPC_CMD_CALLBACK      0x5aU
#define MTK_TUI_CB_POISON             0xdeadU

/* Callback key pair, mirroring state+24 / state+28 in the stock module. */
struct mtk_tui_cb_key {
	u32 owner_id;   /* +24 */
	u32 session_id; /* +28 */
};

/*
 * Callback signature.  arg is a kernel buffer owned by the front end; the
 * callback must not retain it after returning.  Return 0 on success, -errno
 * on failure.  The callback may sleep.
 */
typedef int (*mtk_tui_rpc_callback)(u32 cmd, void *arg, size_t len,
				    void *data);

struct mtk_tui_notify_entry {
	struct list_head link;
	struct mtk_tui_cb_key key;
	mtk_tui_rpc_callback fn;
	void *data;
	u32 poison;
};

/*
 * Notify transport ops.  The stock module reaches these through a multiply
 * indirect table; we use an explicit ops pointer but keep the same command
 * word and bit constants so a firmware bridge sees the same wire values.
 */
struct mtk_tui_notify_transport {
	struct module *owner;
	int (*connect)(void *ctx, u32 cmd, u64 bits);
	int (*signal)(void *ctx, u32 cmd, u64 bits);
	void *ctx;
};

/* Lifecycle: callback registry ------------------------------------------- */
int mtk_tui_rpc_register_callback(const struct mtk_tui_cb_key *key,
				  mtk_tui_rpc_callback fn, void *data);
int mtk_tui_rpc_revoke_callback(const struct mtk_tui_cb_key *key);
void mtk_tui_rpc_revoke_all(void);
int mtk_tui_rpc_dispatch(u32 cmd, void *arg, size_t len);

/* Lifecycle: transport ---------------------------------------------------- */
int mtk_tui_notify_transport_register(const struct mtk_tui_notify_transport *t);
void mtk_tui_notify_transport_unregister(void);
int mtk_tui_notify_init(void);
void mtk_tui_notify_exit(void);

/* Transaction entry points ------------------------------------------------ */
int mtk_tui_smc_notify_connect(void);
int mtk_tui_smc_notify_signal(void);

#endif /* _MTK_TUI_NOTIFY_H */
