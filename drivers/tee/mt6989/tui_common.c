// SPDX-License-Identifier: GPL-2.0-only
/*
 * MiTEE TUI broker - normal-world side of stock tui-common.ko.
 *
 * Original OEM source (Xiaomi duchamp tui-common.c, MediaTek copyright):
 *   static int (*tpd_tui_enter_func_request)(void);
 *   static int (*tpd_tui_exit_func_request)(void);
 *   register_tpd_tui_request(enter, exit) stores both pointers;
 *   tpd_enter_tui()/tpd_exit_tui() call them if non-NULL and always return 0.
 *
 * Decompilation evidence (tui-common.ko, CFI build): the indirect call is
 * preceded by a cfi-type hash check and followed by `mov w0, #0`; the
 * callback's own return value is discarded.  We preserve the observable
 * contract (including returning 0 on a provider failure) and add a CFI-style
 * type check of our own, but we never pretend a provider failure succeeded:
 * the authoritative session state is verified separately by tui_dev.c.
 *
 * NoGZ caveat: on rothko there is no stock GenieZone secure backend in this
 * tree.  This broker is the API boundary only; it does not by itself prove a
 * secure display session.  Must be validated against the MiTEE firmware.
 */

#define pr_fmt(fmt) "mitee-tui-broker: " fmt

#include <linux/cfi.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/mtk_tui.h>
#include <linux/printk.h>

static int (*tui_enter_cb)(void);
static int (*tui_exit_cb)(void);
static DEFINE_MUTEX(tui_cb_lock);

/*
 * CFI type check: a provider built against this header has the exact
 * `int(void)` prototype.  The check is only meaningful when CONFIG_CFI is
 * on; a zero hash in that case means a malformed target and is rejected.
 */
static bool tui_cb_valid(int (*fn)(void))
{
	u32 hash;

	if (!fn)
		return false;
	if (!IS_ENABLED(CONFIG_CFI))
		return true;
	hash = cfi_get_func_hash((void *)fn);
	if (!hash) {
		pr_warn_ratelimited("provider callback %pS has no CFI hash\n", fn);
		return false;
	}
	return true;
}

int mtk_tpd_register_tui_request(int (*enter)(void), int (*exit)(void))
{
	if (enter && !tui_cb_valid(enter))
		return -EINVAL;
	if (exit && !tui_cb_valid(exit))
		return -EINVAL;

	mutex_lock(&tui_cb_lock);
	tui_enter_cb = enter;
	tui_exit_cb = exit;
	mutex_unlock(&tui_cb_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tpd_register_tui_request);

int mtk_tpd_enter_tui(void)
{
	int (*cb)(void);

	mutex_lock(&tui_cb_lock);
	cb = tui_enter_cb;
	mutex_unlock(&tui_cb_lock);

	if (!cb)
		return 0;

	/* OEM semantics: invoke, ignore result, always return 0. */
	(void)cb();
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tpd_enter_tui);

int mtk_tpd_exit_tui(void)
{
	int (*cb)(void);

	mutex_lock(&tui_cb_lock);
	cb = tui_exit_cb;
	mutex_unlock(&tui_cb_lock);

	if (!cb)
		return 0;

	/* OEM semantics: invoke, ignore result, always return 0. */
	(void)cb();
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_tpd_exit_tui);

MODULE_DESCRIPTION("MiTEE TUI touch-provider broker");
MODULE_LICENSE("GPL v2");
