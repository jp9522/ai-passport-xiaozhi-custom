// components/ui/presentation/src/ui_intercom.c
#include "presentation/ui_intercom.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *s_scr;
static lv_obj_t *s_status_dot, *s_status_text, *s_peer_text;
static lv_obj_t *s_big_state, *s_big_hint, *s_phrase, *s_flash;
static lv_obj_t *s_hist[4];       /* visible history rows */
static ui_intercom_state_t s_state = UI_IC_SEARCHING;
static bool s_active;

static const char *state_title(ui_intercom_state_t st) {
    switch (st) {
        case UI_IC_CONNECTED: return "在线待机";
        case UI_IC_TALKING:   return "正在讲话";
        case UI_IC_LISTENING: return "正在收听";
        case UI_IC_ERROR:     return "网络异常";
        default:              return "寻找对端";
    }
}
static uint32_t state_color(ui_intercom_state_t st) {
    switch (st) {
        case UI_IC_TALKING:   return 0xE7A185;
        case UI_IC_LISTENING: return UI_ACCENT;
        case UI_IC_ERROR:     return 0xE0463A;
        case UI_IC_CONNECTED: return UI_GOLD;
        default:              return UI_MUTED;
    }
}

void ui_intercom_open(void) {
    if (s_active) return;
    s_scr = ui_theme_screen();
    s_active = true;
    s_state = UI_IC_SEARCHING;

    /* Header + status dot. */
    ui_theme_text(s_scr, "局域网对讲 · 半双工", 14, 8, 180, &ui_font_caption, UI_MUTED);
    s_status_dot = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_status_dot);
    lv_obj_set_size(s_status_dot, 10, 10);
    lv_obj_set_pos(s_status_dot, 196, 12);
    lv_obj_set_style_radius(s_status_dot, 5, 0);
    lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(UI_MUTED), 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);

    s_status_text = ui_theme_text(s_scr, "寻找对端", 14, 30, 212, &ui_font_title, UI_INK);
    s_peer_text = ui_theme_text(s_scr, "对端：--", 14, 58, 212, &ui_font_caption, UI_MUTED);

    /* Central PTT indicator. */
    lv_obj_t *ring = ui_theme_panel(s_scr, 66, 82, 108, 108, false);
    lv_obj_set_style_radius(ring, 54, 0);
    s_big_state = ui_theme_text(s_scr, "按住 OK", 70, 104, 100, &ui_font_title, UI_ACCENT);
    lv_obj_set_style_text_align(s_big_state, LV_TEXT_ALIGN_CENTER, 0);
    s_big_hint = ui_theme_text(s_scr, "说话", 70, 132, 100, &ui_font_caption, UI_MUTED);
    lv_obj_set_style_text_align(s_big_hint, LV_TEXT_ALIGN_CENTER, 0);

    /* Recent voice history (4 visible rows). */
    ui_theme_text(s_scr, "最近语音", 14, 198, 100, &ui_font_caption, UI_MUTED);
    for (int i = 0; i < 4; ++i) {
        s_hist[i] = ui_theme_text(s_scr, "—", 14, 216 + i * 16, 212,
                                  &ui_font_caption, UI_MUTED);
    }
    s_phrase = ui_theme_text(s_scr, "↑ 快捷短语：在吗？", 14, 282, 212,
                             &ui_font_caption, UI_GOLD);
    s_flash = ui_theme_text(s_scr, "", 14, 168, 212, &ui_font_caption, UI_ACCENT);
    lv_obj_set_style_text_align(s_flash, LV_TEXT_ALIGN_CENTER, 0);

    lv_scr_load(s_scr);
}

void ui_intercom_close(void) {
    if (!s_active) return;
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    s_active = false;
    memset(s_hist, 0, sizeof s_hist);
}
bool ui_intercom_active(void) { return s_active; }

ui_intercom_key_t ui_intercom_key(int index, bool is_long, bool is_release) {
    /* index: 0=UP, 1=DOWN, 2=OK (matches hal button order in this repo). */
    if (index == 2) {
        if (is_long) return UI_IC_KEY_BACK;
        if (is_release) return UI_IC_KEY_PTT_UP;
        return UI_IC_KEY_PTT_DOWN;
    }
    if (index == 0) return UI_IC_KEY_PHRASE;
    if (index == 1) return UI_IC_KEY_HISTORY;
    return UI_IC_KEY_NONE;
}

void ui_intercom_set_state(ui_intercom_state_t state, const char *peer_nickname) {
    if (!s_active) return;
    s_state = state;
    lv_color_t c = lv_color_hex(state_color(state));
    lv_obj_set_style_bg_color(s_status_dot, c, 0);
    lv_label_set_text(s_status_text, state_title(state));
    lv_obj_set_style_text_color(s_status_text, c, 0);

    char buf[IC_NICK_MAX + 12];
    if (peer_nickname && peer_nickname[0])
        snprintf(buf, sizeof buf, "对端：%s", peer_nickname);
    else
        snprintf(buf, sizeof buf, "对端：搜索中…");
    lv_label_set_text(s_peer_text, buf);

    if (state == UI_IC_TALKING) {
        lv_label_set_text(s_big_state, "讲话中");
        lv_label_set_text(s_big_hint, "松开 OK 发送");
    } else if (state == UI_IC_LISTENING) {
        lv_label_set_text(s_big_state, "收听中");
        lv_label_set_text(s_big_hint, "请保持安静");
    } else {
        lv_label_set_text(s_big_state, "按住 OK");
        lv_label_set_text(s_big_hint, "说话");
    }
    lv_obj_set_style_text_color(s_big_state, c, 0);
}

void ui_intercom_show_history(const ic_history_item_t *items, size_t count, size_t selected) {
    if (!s_active) return;
    for (int i = 0; i < 4; ++i) {
        char buf[IC_TEXT_MAX + 16];
        size_t idx = (size_t)i + selected;
        if (items && idx < count) {
            const ic_history_item_t *it = &items[idx];
            const char *arrow = it->dir == IC_DIR_OUT ? "我 ›" : "‹ 他";
            snprintf(buf, sizeof buf, "%s %s（%us）", arrow, it->text,
                     (unsigned)(it->duration_ms / 1000u));
            lv_obj_set_style_text_color(s_hist[i],
                lv_color_hex(i == 0 ? UI_INK : UI_MUTED), 0);
        } else {
            snprintf(buf, sizeof buf, "—");
            lv_obj_set_style_text_color(s_hist[i], lv_color_hex(UI_MUTED), 0);
        }
        lv_label_set_text(s_hist[i], buf);
    }
}

void ui_intercom_show_phrase(const char *phrase) {
    if (!s_active || !phrase) return;
    char buf[IC_TEXT_MAX + 16];
    snprintf(buf, sizeof buf, "↑ 快捷短语：%s", phrase);
    lv_label_set_text(s_phrase, buf);
}

void ui_intercom_flash(const char *text) {
    if (!s_active || !text) return;
    lv_label_set_text(s_flash, text);
}
