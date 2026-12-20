// components/ui/presentation/src/ui_intercom.c
// Intercom display state only. The widgets live inside the XiaoZhi home page
// (ui_xiaozhi.c), so entering/leaving intercom never switches screens.
#include "presentation/ui_intercom.h"
#include "presentation/ui_xiaozhi.h"
#include <string.h>

static bool s_active;
static ui_intercom_state_t s_state = UI_IC_SEARCHING;
static char s_peer[IC_NICK_MAX];
static char s_flash[48];
static ic_history_item_t s_hist[IC_HISTORY_MAX];
static size_t s_count;

void ui_intercom_open(void) {
    if (s_active) return;
    s_active = true;
    s_state = UI_IC_SEARCHING;
    s_peer[0] = '\0';
    s_flash[0] = '\0';
    s_count = 0;
    memset(s_hist, 0, sizeof s_hist);
    ui_xiaozhi_intercom_enter();
}

void ui_intercom_close(void) {
    if (!s_active) return;
    s_active = false;
    ui_xiaozhi_intercom_leave();
}

bool ui_intercom_active(void) { return s_active; }

void ui_intercom_set_state(ui_intercom_state_t state, const char *peer_nickname) {
    if (!s_active) return;
    s_state = state;
    if (peer_nickname && peer_nickname[0])
        ic_text_copy(s_peer, sizeof s_peer, peer_nickname);
    else
        s_peer[0] = '\0';
    ui_xiaozhi_intercom_sync();
}

void ui_intercom_show_history(const ic_history_item_t *items, size_t count) {
    if (!s_active) return;
    s_count = 0;
    if (items) {
        for (size_t i = 0; i < count && i < IC_HISTORY_MAX; ++i)
            s_hist[s_count++] = items[i];
    }
    ui_xiaozhi_intercom_sync();
}

void ui_intercom_flash(const char *text) {
    if (!s_active) return;
    if (text && text[0])
        ic_text_copy(s_flash, sizeof s_flash, text);
    else
        s_flash[0] = '\0';
    ui_xiaozhi_intercom_sync();
}

ui_intercom_state_t ui_intercom_state(void) { return s_state; }
const char *ui_intercom_peer(void) { return s_peer; }
const char *ui_intercom_flash_text(void) { return s_flash; }
const ic_history_item_t *ui_intercom_history(size_t *count) {
    if (count) *count = s_count;
    return s_hist;
}
