// components/ui/presentation/include/presentation/ui_intercom.h
// Independent LAN walkie-talkie page. LVGL-only; no network/audio dependency.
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

typedef enum {
    UI_IC_KEY_NONE = 0,
    UI_IC_KEY_PTT_DOWN,   /* OK pressed  -> begin talk */
    UI_IC_KEY_PTT_UP,     /* OK released -> end talk */
    UI_IC_KEY_PHRASE,     /* UP short    -> cycle/send quick phrase */
    UI_IC_KEY_HISTORY,    /* DOWN short  -> scroll history */
    UI_IC_KEY_BACK,       /* OK long     -> leave page */
} ui_intercom_key_t;

/* Create the page. All calls require LVGL context. */
void ui_intercom_open(void);
void ui_intercom_close(void);
bool ui_intercom_active(void);

/* Translate a physical key into an intent. The app layer executes side effects. */
ui_intercom_key_t ui_intercom_key(int index, bool is_long, bool is_release);

/* Render state from the network layer. `peer` may be NULL when offline. */
void ui_intercom_set_state(ui_intercom_state_t state, const char *peer_nickname);
/* Append/refresh the recent-voice list (index 0 newest). */
void ui_intercom_show_history(const ic_history_item_t *items, size_t count, size_t selected);
/* Show the currently chosen quick phrase near the bottom. */
void ui_intercom_show_phrase(const char *phrase);
/* One-line transient status (e.g. "已发送", "对方在线"). */
void ui_intercom_flash(const char *text);

#ifdef __cplusplus
}
#endif
