// components/ui/presentation/include/presentation/ui_intercom.h
// 1:1 intercom display state. Rendered in place on the XiaoZhi home page
// (ui_xiaozhi.c) - there is no standalone page or screen switch. LVGL-only;
// no network/audio dependency.
#pragma once
#include "presentation/ui_theme.h"
#include "services/intercom_proto.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_IC_SEARCHING = 0,
    UI_IC_CONNECTED,
    UI_IC_TALKING,
    UI_IC_LISTENING,
    UI_IC_ERROR,
} ui_intercom_state_t;

/* All calls below require the LVGL lock. */
void ui_intercom_open(void);            /* home page enters intercom mode */
void ui_intercom_close(void);           /* home page returns to chat layout */
bool ui_intercom_active(void);

/* Status/transcript fed by the network layer. `peer` may be NULL/empty. */
void ui_intercom_set_state(ui_intercom_state_t state, const char *peer_nickname);
/* Replace the recent-voice list (index 0 = newest). Entries are rendered on
 * the home page as text lines (speaker, mm:ss, duration or synced text). */
void ui_intercom_show_history(const ic_history_item_t *items, size_t count);
/* One-line transient status (e.g. "正在启动…"); empty clears it. */
void ui_intercom_flash(const char *text);

/* Read-only view for the home page renderer. */
ui_intercom_state_t ui_intercom_state(void);
const char *ui_intercom_peer(void);
const char *ui_intercom_flash_text(void);
const ic_history_item_t *ui_intercom_history(size_t *count);

#ifdef __cplusplus
}
#endif
