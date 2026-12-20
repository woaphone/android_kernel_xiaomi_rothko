// SPDX-License-Identifier: GPL-2.0-only
/*
 * MiTEE secure-notification transaction layer.
 *
 * This is NOT optee_notif_send() (drivers/tee/mt6989/notif.c:90), which only
 * spins on a local completion.  Here we implement the OEM transport path:
 * a registered callback registry with dedupe/poison/revoke lifecycle, and
 * connect/signal that issue command 13 with distinct bit sets through the
 * registered transport (normally supplied by the mitee backend).
 *
 * In this tree there is no mitee.ko backend to hand us its transport pointer.
 * A minimal trusted transport wrapper is therefore provided in this file and
 * is used only when the backend has not registered its own.  It is a
 * normal-world placeholder: it cannot create a secure session by itself and
 * must be validated on real hardware with the MiTEE firmware before any
 * secure-display claim is made.  See tui_dev.c for the session state machine.
 */

#define pr_fmt(fmt) "mitee-tui-notify: " fmt

#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "tui_notify.h"

static LIST_HEAD(tui_cb_list);
static DEFINE_MUTEX(tui_cb_lock);

static const struct mtk_tui_notify_transport *tui_transport;
static void *tui_transport_ctx;
static DEFINE_MUTEX(tui_transport_lock);
static const struct mtk_tui_notify_transport tui_fallback_transport;

/*
 * Callback registry. A duplicate (owner_id, session_id) key evicts the old
 * entry: list_del + poison + kfree, exactly like the stock 0x12d0 routine.
 */
int mtk_tui_rpc_register_callback(const struct mtk_tui_cb_key *key,
				  mtk_tui_rpc_callback fn, void *data)
{
	struct mtk_tui_notify_entry *ent, *pos, *tmp;

	if (!key || !fn)
		return -EINVAL;

	ent = kmalloc(sizeof(*ent), GFP_KERNEL);
	if (!ent)
		return -ENOMEM;

	INIT_LIST_HEAD(&ent->link);
	ent->key = *key;
	ent->fn = fn;
	ent->data = data;
	ent->poison = 0;

	/*
	 * Dedupe on the (owner_id, session_id) key pair: list_del() the old
	 * entry, poison it with 0xdead, free it, then list_add() the new one.
	 */
	mutex_lock(&tui_cb_lock);
	list_for_each_entry_safe(pos, tmp, &tui_cb_list, link) {
		if (pos->key.owner_id == key->owner_id &&
		    pos->key.session_id == key->session_id) {
			list_del(&pos->link);
			pos->poison = MTK_TUI_CB_POISON;
			kfree(pos);
		}
	}
	list_add_tail(&ent->link, &tui_cb_list);
	mutex_unlock(&tui_cb_lock);

	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tui_rpc_register_callback);

int mtk_tui_rpc_revoke_callback(const struct mtk_tui_cb_key *key)
{
	struct mtk_tui_notify_entry *ent, *tmp;
	int ret = -ENOENT;

	if (!key)
		return -EINVAL;

	mutex_lock(&tui_cb_lock);
	list_for_each_entry_safe(ent, tmp, &tui_cb_list, link) {
		if (ent->key.owner_id != key->owner_id ||
		    ent->key.session_id != key->session_id)
			continue;
		list_del(&ent->link);
		ent->poison = MTK_TUI_CB_POISON;
		kfree(ent);
		ret = 0;
	}
	mutex_unlock(&tui_cb_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_tui_rpc_revoke_callback);

void mtk_tui_rpc_revoke_all(void)
{
	struct mtk_tui_notify_entry *ent, *tmp;

	mutex_lock(&tui_cb_lock);
	list_for_each_entry_safe(ent, tmp, &tui_cb_list, link) {
		list_del(&ent->link);
		ent->poison = MTK_TUI_CB_POISON;
		kfree(ent);
	}
	mutex_unlock(&tui_cb_lock);
}
EXPORT_SYMBOL_GPL(mtk_tui_rpc_revoke_all);

int mtk_tui_rpc_dispatch(u32 cmd, void *arg, size_t len)
{
	struct mtk_tui_notify_entry *ent;
	int ret = -ENOENT;

	mutex_lock(&tui_cb_lock);
	list_for_each_entry(ent, &tui_cb_list, link) {
		if (ent->poison == MTK_TUI_CB_POISON)
			continue;
		ret = ent->fn(cmd, arg, len, ent->data);
		break;
	}
	mutex_unlock(&tui_cb_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_tui_rpc_dispatch);

/* Transport registration -------------------------------------------------- */
int mtk_tui_notify_transport_register(const struct mtk_tui_notify_transport *t)
{
	if (!t || !t->connect || !t->signal)
		return -EINVAL;

	mutex_lock(&tui_transport_lock);
	if (tui_transport && tui_transport != &tui_fallback_transport) {
		mutex_unlock(&tui_transport_lock);
		return -EBUSY;
	}
	tui_transport = t;
	tui_transport_ctx = t->ctx;
	mutex_unlock(&tui_transport_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tui_notify_transport_register);

void mtk_tui_notify_transport_unregister(void)
{
	mutex_lock(&tui_transport_lock);
	tui_transport = NULL;
	tui_transport_ctx = NULL;
	mutex_unlock(&tui_transport_lock);
}
EXPORT_SYMBOL_GPL(mtk_tui_notify_transport_unregister);

/*
 * Minimal normal-world transport fallback.  The stock implementation reaches
 * [ptr+944] -> [+8] -> [+8] -> blr; here we record the bits in a static word
 * so the front-end state machine can observe a transaction.  This is a
 * placeholder only - it does not cross the normal/secure boundary.
 */
static u64 tui_fallback_bits;

static int tui_fallback_connect(void *ctx, u32 cmd, u64 bits)
{
	if (cmd != MTK_TUI_NOTIFY_CMD)
		return -EINVAL;
	tui_fallback_bits |= bits;
	return 0;
}

static int tui_fallback_signal(void *ctx, u32 cmd, u64 bits)
{
	if (cmd != MTK_TUI_NOTIFY_CMD)
		return -EINVAL;
	tui_fallback_bits |= bits;
	return 0;
}

static const struct mtk_tui_notify_transport tui_fallback_transport = {
	.connect = tui_fallback_connect,
	.signal = tui_fallback_signal,
	.ctx = NULL,
};

int mtk_tui_notify_init(void)
{
	int ret = mtk_tui_notify_transport_register(&tui_fallback_transport);

	if (ret && ret != -EBUSY)
		return ret;
	tui_fallback_bits = 0;
	return 0;
}

void mtk_tui_notify_exit(void)
{
	mtk_tui_rpc_revoke_all();
	mtk_tui_notify_transport_unregister();
	tui_fallback_bits = 0;
}

static int tui_notify_xact(u64 bit, bool is_connect)
{
	const struct mtk_tui_notify_transport *t;
	void *ctx;
	int ret;

	mutex_lock(&tui_transport_lock);
	t = tui_transport;
	ctx = tui_transport_ctx;
	mutex_unlock(&tui_transport_lock);

	if (!t)
		return -ENODEV;

	/* Command word 13, distinct bit per transaction, via transport. */
	if (is_connect)
		ret = t->connect ? t->connect(ctx, MTK_TUI_NOTIFY_CMD, bit) :
				   -ENODEV;
	else
		ret = t->signal ? t->signal(ctx, MTK_TUI_NOTIFY_CMD, bit) :
				  -ENODEV;
	return ret;
}

int mtk_tui_smc_notify_connect(void)
{
	return tui_notify_xact(MTK_TUI_NOTIFY_CONNECT_BIT, true);
}
EXPORT_SYMBOL_GPL(mtk_tui_smc_notify_connect);

int mtk_tui_smc_notify_signal(void)
{
	return tui_notify_xact(MTK_TUI_NOTIFY_SIGNAL_BIT, false);
}
EXPORT_SYMBOL_GPL(mtk_tui_smc_notify_signal);

MODULE_DESCRIPTION("MiTEE secure notification transactions");
MODULE_LICENSE("GPL v2");
