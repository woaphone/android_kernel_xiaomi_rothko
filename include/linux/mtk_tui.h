/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Broker API between the MiTEE TUI front end (drivers/tee/mt6989) and the
 * trusted-touch exclusivity providers (D/E paths in drivers/input/...).
 *
 * The three mtk_tpd_* entry points mirror the stock tui-common.ko exports
 * register_tpd_tui_request()/tpd_enter_tui()/tpd_exit_tui() in their
 * *observable return semantics*.  In the stock module both enter/exit always
 * return 0: a NULL callback is skipped, and a non-NULL callback is invoked
 * through an indirect branch whose result is discarded.  We preserve that
 * contract deliberately so an existing provider built against the OEM header
 * sees identical behaviour.  A failing provider callback is therefore not
 * reported through these return values; providers must surface their own
 * failure through their own state and the TUI front end validates the
 * authoritative secure-world session state independently.
 * Do not "improve" these return values - changing them breaks OEM callers.
 */

#ifndef _LINUX_MTK_TUI_H
#define _LINUX_MTK_TUI_H

#include <linux/notifier.h>
#include <linux/types.h>

/*
 * Register the trusted-touch provider callbacks.
 *
 * enter/exit may sleep. They must not re-enter the broker. A provider must
 * unregister (pass NULL, NULL) before its code or private data goes away.
 * Only one provider is kept; a second registration replaces the first,
 * matching the stock module's plain pointer assignment.
 */
int mtk_tpd_register_tui_request(int (*enter)(void), int (*exit)(void));

/* Broker: NULL callback => return 0. */
int mtk_tpd_enter_tui(void);
/*
 * Broker: NULL callback => return 0; a non-NULL callback is invoked after a
 * CFI type check and its return value is intentionally ignored; this function
 * still returns 0.  This is stock OEM semantics, not an error swallow: a
 * provider failure must be detected by the front-end session state machine.
 */
int mtk_tpd_exit_tui(void);

/*
 * Display-side session hooks (for a future DRM/MTK display consumer).
 *
 * The TUI front end owns the session state machine; the display side does not
 * open the char device itself.  Registration is optional and best-effort.
 * Notifier actions are issued from the TUI front end:
 *   MTK_TUI_DISP_PREPARE  - enter TUI, map/lock the secure buffer
 *   MTK_TUI_DISP_RESTORE  - exit/abort TUI, release the secure buffer
 *   MTK_TUI_DISP_ABORT    - abnormal rollback (enter failed midway)
 * A notifier must not sleep in the atomic notifier context; use the supplied
 * work item if it needs to queue real work.  A negative return from a
 * notifier is logged but cannot veto the secure-world state transition,
 * matching how the OEM SMC/FF-A path treats display preparation failures.
 */
enum mtk_tui_display_action {
	MTK_TUI_DISP_PREPARE = 0,
	MTK_TUI_DISP_RESTORE = 1,
	MTK_TUI_DISP_ABORT = 2,
};

struct mtk_tui_display_notifier {
	struct notifier_block nb;
};

int mtk_tui_display_register(struct mtk_tui_display_notifier *nb);
void mtk_tui_display_unregister(struct mtk_tui_display_notifier *nb);

/* Query the authoritative kernel-side session state (no OEM ABI attached). */
enum mtk_tui_session_state {
	MTK_TUI_SESSION_IDLE = 0,
	MTK_TUI_SESSION_ENTERING = 1,
	MTK_TUI_SESSION_ACTIVE = 2,
	MTK_TUI_SESSION_EXITING = 3,
	MTK_TUI_SESSION_ROLLBACK = 4,
};

enum mtk_tui_session_state mtk_tui_session_state(void);

/* Whether a normal-world display may still access framebuffers. */
bool mtk_tui_display_suspended(void);

#endif /* _LINUX_MTK_TUI_H */
