/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "muse_settings_ui.h"
#include "muse_theme.h"   /* MUSE_THEME_*, the one colour table (1.5b) */
#include "muse_font.h"    /* muse_font_btn(), muse_font_cjk(), the one CJK chain */
#include "muse_widgets.h" /* the shared back arrow / card / title (1.5g) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_timer.h"

#include "muse_audio.h"
#include "muse_battery.h"
#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_clock_ui.h"
#include "muse_input.h"
#include "muse_keypad.h"
#include "muse_link.h"
#include "muse_rtc.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_text.h"
#include "muse_tts.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"
#if CONFIG_MUSE_VIDEO
#include "muse_video.h"
#endif

/* Keep content in a column that stays inside a round panel (and fits a 368 px one). */
#define LIST_W 330
#define LIST_TOP 84
#define ROW_H 58
#define MAX_APS 12


typedef void (*text_done_cb_t)(const char *text);

/* The screen size the text page is scaled to (see text_px). */
static int s_text_scale = 466;
static lv_obj_t *s_tile;
static lv_obj_t *s_current;
static lv_obj_t *s_home, *s_wifi, *s_hatch, *s_speech, *s_ble, *s_sound, *s_sleep, *s_battery, *s_power,
    *s_text, *s_clock;

/*
 * Only home is kept. A sub-page is built when it opens and deleted on the way
 * back, so only the one on screen holds RAM: all of them at once cost ~50 KB,
 * which a board without PSRAM needs for Link's session.
 */
typedef struct {
    lv_obj_t **obj;
    void (*build)(lv_obj_t *tile);
} page_t;

/* Home values. */
static lv_obj_t *s_home_wifi, *s_home_hatch, *s_home_ble, *s_home_sound, *s_home_sleep, *s_home_battery, *s_about,
    *s_home_update, *s_home_clock, *s_home_speech;
#if CONFIG_MUSE_VIDEO
static lv_obj_t *s_home_camera;
#endif

/* Clock page (the old Alarm page moved there, 2026-12-02). */

/* Wi-Fi page. */
static lv_obj_t *s_wifi_sw, *s_wifi_status, *s_wifi_saved, *s_wifi_scan_btn, *s_wifi_scan_lbl, *s_wifi_list;
static uint32_t s_shown_scan_gen = UINT32_MAX;
static muse_wifi_ap_t s_aps[MAX_APS];
static muse_wifi_saved_t s_saved[MUSE_WIFI_SAVED_MAX];
static lv_obj_t *s_saved_vals[MUSE_WIFI_SAVED_MAX];
static int s_saved_n = -1;   /* as listed; -1 before the first fill */
static int s_forget_armed = -1;
static int64_t s_forget_armed_us;
static char s_join_ssid[MUSE_SSID_MAX + 1];

/* Hatch page. */
static lv_obj_t *s_hatch_status, *s_hatch_host, *s_hatch_vm, *s_hatch_token, *s_hatch_sdk_token;
/* Speech service rows: the values live in NVS, this is the display side. The
 * status line is the probe's answer, never the configuration. */
static lv_obj_t *s_sp_url, *s_sp_voice, *s_sp_key, *s_sp_rate, *s_sp_asr, *s_sp_status;
static lv_obj_t *s_link_status, *s_link_reset_lbl;
static int64_t s_link_reset_armed_us;
static int64_t s_sdk_token_bad_us;   /* when an invalid SDK token was entered */

/* Bluetooth page. */
static lv_obj_t *s_ble_sw, *s_ble_status;

/* Sound page. */
static lv_obj_t *s_spk_sw, *s_vol_val, *s_vol_sl, *s_gain_val, *s_gain_sl, *s_bright_val, *s_bright_sl, *s_mic_bar, *s_mic_val;

/* Sleep page. */
static const int SLEEP_CHOICES[] = { 0, 30, 60, 120, 300, 600 };
static const char *const SLEEP_NAMES[] = { "Never", "30 seconds", "1 minute", "2 minutes", "5 minutes", "10 minutes" };
#define SLEEP_COUNT (int)(sizeof(SLEEP_CHOICES) / sizeof(SLEEP_CHOICES[0]))
static lv_obj_t *s_sleep_checks[SLEEP_COUNT], *s_sleep_rows[SLEEP_COUNT];
static int s_sleep_shown = -1;

/* Battery page. */
static lv_obj_t *s_batt_status, *s_batt_level, *s_batt_drain, *s_batt_full, *s_batt_off, *s_batt_slept, *s_batt_wakes,
    *s_batt_busy, *s_batt_awake, *s_batt_learn;
static int64_t s_batt_shown_us;

/* Update page (over the air, from Link's own release channel). */
static lv_obj_t *s_update, *s_update_status, *s_update_running, *s_update_latest;

/* Text entry page. */
static lv_obj_t *s_text_title, *s_text_ta;
static lv_obj_t *s_text_kp;                 /* a screen under 2" */
static lv_obj_t *s_text_kb, *s_text_show;   /* a bigger one */
static text_done_cb_t s_text_done;
static lv_obj_t *s_text_back;

/* ---------- building blocks ---------- */

/* Network and phone names can have characters the fonts lack (muse_text.h). */
#define SHOWN_MAX 96

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    char shown[SHOWN_MAX];
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, muse_text_showable(text, shown, sizeof(shown)));
    return l;
}

static void set_text(lv_obj_t *l, const char *text)
{
    char shown[SHOWN_MAX];
    text = muse_text_showable(text, shown, sizeof(shown));
    if (strcmp(lv_label_get_text(l), text) != 0) {
        lv_label_set_text(l, text);
    }
}

static lv_obj_t *note(lv_obj_t *list, const char *text)
{
    /* The shared chain, not bare Montserrat 16: a note can carry a Wi-Fi
     * SSID, and bare Montserrat drew a Chinese SSID as tofu boxes
     * (2026-11-03). */
    lv_obj_t *l = label(list, muse_font_cjk(), MUSE_THEME_DIM, text);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static void go_back(void);

static void on_gesture(lv_event_t *e)
{
    (void)e;
    /* Dragging a slider right isn't a "back" swipe. */
    lv_obj_t *pressed = lv_indev_get_active_obj();
    if (pressed && lv_obj_check_type(pressed, &lv_slider_class)) {
        return;
    }
    if (lv_indev_get_gesture_dir(lv_indev_active()) == LV_DIR_RIGHT) {
        lv_indev_wait_release(lv_indev_active());
        go_back();
    }
}

/* Swipe right on a page to go back. By default a swipe bubbles up past the
 * page to the screen, so the page has to stop it. */
static void catch_swipes(lv_obj_t *p)
{
    lv_obj_remove_flag(p, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(p, on_gesture, LV_EVENT_GESTURE, NULL);
}

static void on_back(lv_event_t *e)
{
    (void)e;
    go_back();
}

/* A page: title, optional back arrow, and a vertically scrolling column. */
static lv_obj_t *page(lv_obj_t *tile, const char *title, bool back, lv_obj_t **list_out)
{
    /* Flat short panels, and ones too narrow for LIST_W, get tighter rows. */
    const bool compact = !muse_board->round && (muse_board->height <= 240 || muse_board->width < LIST_W);
    const int list_top = compact ? (back ? 48 : 36) : LIST_TOP;
    lv_obj_t *p = lv_obj_create(tile);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    catch_swipes(p);

    /* The title is the shared subpage title (muse_font_cjk + ACCENT), the
     * same one every game subpage uses; only its y and letter spacing keep
     * the compact-panel variations. */
    lv_obj_t *t = muse_page_title(p, title, compact ? (back ? 12 : 8) : 44);
    lv_obj_set_style_text_letter_space(t, compact ? 0 : 2, 0);

    if (back) {
        lv_obj_t *b = muse_back_button(p, on_back);
        if (compact) {
            lv_obj_set_size(b, 44, 44);
            lv_obj_align(b, LV_ALIGN_TOP_LEFT, 4, 0);
        }
    }

    lv_obj_t *list = lv_obj_create(p);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, compact ? muse_board->width - 16 : LIST_W, muse_board->height - list_top);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, list_top);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(list, 10, 0);
    /* Clear the page dots on flat panels, or the bottom curve on round ones. */
    lv_obj_set_style_pad_bottom(list, compact ? 32 : 110, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    *list_out = list;
    return p;
}

static lv_obj_t *card(lv_obj_t *list, bool clickable)
{
    /* muse_card is the shared look (CARD / CARD_PRESSED / radius / no
     * border or shadow); the flex row the icon / text / value live in, and
     * the non-clickable variant (info_row), stay local to this list. */
    lv_obj_t *c;
    if (clickable) {
        c = muse_card(list, lv_pct(100), ROW_H, 18);
    } else {
        c = lv_obj_create(list);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, lv_pct(100), ROW_H);
        lv_obj_set_style_radius(c, 18, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(MUSE_THEME_CARD), 0);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_set_style_pad_hor(c, 16, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, 12, 0);
    return c;
}

/* Tappable row: icon, text, right-aligned value. */
/* Without cb, the row only shows its value. */
static lv_obj_t *row(lv_obj_t *list, const char *icon, const char *text, lv_obj_t **value_out,
                     lv_event_cb_t cb, void *user)
{
    lv_obj_t *c = card(list, cb != NULL);
    if (icon) {
        label(c, muse_font_btn(), MUSE_THEME_ACCENT, icon);
    }
    lv_obj_t *t = label(c, muse_font_btn(), MUSE_THEME_TEXT, text);
    lv_obj_set_flex_grow(t, 1);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    if (value_out) {
        /* Shared chain: a row value can be a Wi-Fi SSID (SETTINGS row, 2026-11-03). */
        lv_obj_t *v = label(c, muse_font_cjk(), MUSE_THEME_DIM, "");
        lv_obj_set_style_max_width(v, 130, 0);
        lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
        *value_out = v;
    }
    if (cb) {
        lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, user);
    }
    return c;
}

static lv_obj_t *switch_row(lv_obj_t *list, const char *text, bool on, lv_event_cb_t cb)
{
    lv_obj_t *c = card(list, false);
    lv_obj_t *t = label(c, muse_font_btn(), MUSE_THEME_TEXT, text);
    lv_obj_set_flex_grow(t, 1);
    lv_obj_t *sw = lv_switch_create(c);
    lv_obj_set_size(sw, 60, 32);
    lv_obj_set_style_bg_color(sw, lv_color_hex(MUSE_THEME_DOT_OFF), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(MUSE_THEME_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

static lv_obj_t *button(lv_obj_t *list, const char *text, uint32_t color, lv_event_cb_t cb, lv_obj_t **label_out)
{
    lv_obj_t *b = card(list, true);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *l = label(b, muse_font_btn(), color, text);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    if (label_out) {
        *label_out = l;
    }
    return b;
}

/* Label + value on one line, slider below. */
static lv_obj_t *slider(lv_obj_t *list, const char *text, int lo, int hi, int value, lv_obj_t **value_out,
                        lv_event_cb_t cb)
{
    lv_obj_t *c = lv_obj_create(list);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(c, 8, 0);
    lv_obj_set_style_pad_ver(c, 6, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);

    label(c, muse_font_btn(), MUSE_THEME_TEXT, text);
    lv_obj_t *v = label(c, muse_font_btn(), MUSE_THEME_ACCENT, "");
    lv_obj_align(v, LV_ALIGN_TOP_RIGHT, 0, 0);
    *value_out = v;

    lv_obj_t *s = lv_slider_create(c);
    lv_obj_set_width(s, lv_pct(94));
    lv_obj_set_height(s, 12);
    lv_obj_align(s, LV_ALIGN_TOP_MID, 0, 40);
    lv_slider_set_range(s, lo, hi);
    lv_slider_set_value(s, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s, lv_color_hex(MUSE_THEME_RULE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(MUSE_THEME_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(MUSE_THEME_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 6, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 16);
    lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s, cb, LV_EVENT_RELEASED, NULL);

    lv_obj_t *spacer = lv_obj_create(c);   /* room below the slider */
    lv_obj_remove_style_all(spacer);
    lv_obj_set_size(spacer, 1, 1);
    lv_obj_align(spacer, LV_ALIGN_TOP_LEFT, 0, 64);
    return s;
}

/* A column of rows inside the page's list, filled in later. */
static lv_obj_t *column(lv_obj_t *list)
{
    lv_obj_t *l = lv_obj_create(list);
    lv_obj_remove_style_all(l);
    lv_obj_set_size(l, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(l, 10, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

/* Label and value, not tappable. */
static lv_obj_t *info_row(lv_obj_t *list, const char *text)
{
    lv_obj_t *c = card(list, false);
    lv_obj_set_height(c, 44);
    lv_obj_t *t = label(c, muse_font_cjk(), MUSE_THEME_TEXT, text);
    lv_obj_set_flex_grow(t, 1);
    return label(c, muse_font_cjk(), MUSE_THEME_ACCENT, "");
}

/* ---------- navigation ---------- */

static void drop(lv_obj_t *p)
{
    lv_obj_t **const pages[] = { &s_wifi, &s_hatch, &s_speech, &s_ble, &s_sound, &s_sleep, &s_battery,
                                  &s_power, &s_update, &s_text, &s_clock };
    bool speech = (p == s_speech);
    for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
        if (*pages[i] == p) {
            *pages[i] = NULL;
        }
    }
    if (speech) {
        /* This page owns these children; clear the statics with it so no later
         * tick or refresh can touch a deleted LVGL object (1.6b review s-3). */
        s_sp_url = s_sp_voice = s_sp_key = s_sp_rate = s_sp_asr = s_sp_status = NULL;
    }
    lv_obj_delete_async(p);   /* we may be in one of its own events */
}

static void show(lv_obj_t *p)
{
    lv_obj_t *prev = s_current;
    if (prev == p) {
        return;
    }
    if (prev) {
        lv_obj_add_flag(prev, LV_OBJ_FLAG_HIDDEN);
    }
    if (prev == s_sound) {
        muse_voice_set_monitor(false);
    }
    lv_obj_remove_flag(p, LV_OBJ_FLAG_HIDDEN);
    s_current = p;
    if (p == s_sound && !muse_board->epaper) {   /* as in the tick: no meter on e-paper */
        muse_voice_set_monitor(true);
    }
    muse_ui_set_swipe_enabled(p == s_home);
    /* Home keeps nothing open; the text page returns to the page that opened it. */
    if (prev && prev != s_home && (p == s_home || prev == s_text)) {
        drop(prev);
    }
}

static void close_text(void);

static void go_back(void)
{
    if (s_current == s_text) {
        close_text();
    } else if (s_current != s_home) {
        show(s_home);
    }
}

static void on_nav(lv_event_t *e)
{
    const page_t *page = lv_event_get_user_data(e);
    if (!*page->obj) {
        page->build(s_tile);
    }
    show(*page->obj);
    muse_settings_ui_tick(true);   /* fill it in now, not at the next tick */
}

/* ---------- text entry ---------- */

/* Laid out for a 466 px screen; a smaller round one scales it about its centre. */
static int text_px(int v)
{
    return v * s_text_scale / 466;
}

static int text_y(int y)
{
    return muse_board->height / 2 + text_px(y - 233);
}

static void close_text(void)
{
    lv_textarea_set_text(s_text_ta, "");   /* don't leave secrets in the widget */
    show(s_text_back);
}

static void on_text_ready(lv_event_t *e)
{
    (void)e;
    text_done_cb_t done = s_text_done;
    char *text = strdup(lv_textarea_get_text(s_text_ta));
    close_text();
    if (done && text) {
        done(text);
    }
    if (text) {
        memset(text, 0, strlen(text));
        free(text);
    }
}

static void on_text_cancel(lv_event_t *e)
{
    (void)e;
    close_text();
}

static void on_text_show(lv_event_t *e)
{
    (void)e;
    bool pw = !lv_textarea_get_password_mode(s_text_ta);
    lv_textarea_set_password_mode(s_text_ta, pw);
    lv_label_set_text(lv_obj_get_child(s_text_show, 0), pw ? "Show" : "Hide");
}

/* Beside the keyboard's field, a button to show a password. */
static void fit_show_button(bool password)
{
    int w = text_px(300), show_w = 70, gap = 8;
    lv_obj_set_width(s_text_ta, password ? w - show_w - gap : w);
    lv_obj_align(s_text_ta, LV_ALIGN_TOP_MID, password ? -(show_w + gap) / 2 : 0, text_y(76));
    lv_obj_align(s_text_show, LV_ALIGN_TOP_MID, (w - show_w) / 2, text_y(76));
    lv_label_set_text(lv_obj_get_child(s_text_show, 0), "Show");
    if (password) {
        lv_obj_remove_flag(s_text_show, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_text_show, LV_OBJ_FLAG_HIDDEN);
    }
}

static void build_keyboard(void)
{
    s_text_show = lv_button_create(s_text);
    lv_obj_remove_style_all(s_text_show);
    lv_obj_set_size(s_text_show, 70, text_px(48));
    lv_obj_set_style_radius(s_text_show, 14, 0);
    lv_obj_set_style_bg_opa(s_text_show, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_text_show, lv_color_hex(MUSE_THEME_CARD), 0);
    lv_obj_add_event_cb(s_text_show, on_text_show, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(s_text_show, muse_font_cjk(), MUSE_THEME_TEXT, "Show"));

    /* Inside the circle, or across the rest of the screen. */
    s_text_kb = lv_keyboard_create(s_text);
    int y = text_y(136);
    if (muse_board->round) {
        lv_obj_set_size(s_text_kb, text_px(384), text_px(206));
    } else {
        int w = muse_board->width - 16;
        int h = muse_board->height - y - 8;
        lv_obj_set_size(s_text_kb, w, LV_MIN(h, w * 206 / 384));
    }
    lv_obj_align(s_text_kb, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_opa(s_text_kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_text_kb, 2, 0);
    lv_obj_set_style_pad_gap(s_text_kb, 4, 0);
    lv_obj_set_style_text_font(s_text_kb, muse_font_btn(), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_text_kb, lv_color_hex(MUSE_THEME_CARD), LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_text_kb, lv_color_hex(MUSE_THEME_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_radius(s_text_kb, 8, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_text_kb, 0, LV_PART_ITEMS);
    lv_obj_remove_flag(s_text_kb, LV_OBJ_FLAG_GESTURE_BUBBLE);   /* a sloppy swipe mustn't lose the text */
    lv_keyboard_set_textarea(s_text_kb, s_text_ta);
    lv_obj_add_event_cb(s_text_kb, on_text_ready, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_text_kb, on_text_cancel, LV_EVENT_CANCEL, NULL);
}

static void build_text_page(lv_obj_t *tile)
{
    s_text = lv_obj_create(tile);
    lv_obj_remove_style_all(s_text);
    lv_obj_set_size(s_text, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_text, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_text, LV_OBJ_FLAG_HIDDEN);
    catch_swipes(s_text);
    lv_obj_t *back = muse_back_button(s_text, on_back);

    /* Between the back arrow and its mirror image. */
    s_text_title = label(s_text, muse_font_btn(), MUSE_THEME_ACCENT, "");
    lv_obj_set_width(s_text_title, 150);
    lv_obj_set_style_text_align(s_text_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_text_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_text_title, LV_ALIGN_TOP_MID, 0, 40);

    const lv_font_t *font = muse_font_btn();
    int h = text_px(48), border = 2;
    int pad = (h - 2 * border - lv_font_get_line_height(font)) / 2;
    s_text_ta = lv_textarea_create(s_text);
    lv_textarea_set_one_line(s_text_ta, true);
    lv_obj_set_size(s_text_ta, text_px(300), h);
    lv_obj_set_style_text_font(s_text_ta, font, 0);
    lv_obj_set_style_pad_ver(s_text_ta, pad > 0 ? pad : 0, 0);
    lv_obj_set_style_pad_hor(s_text_ta, 14, 0);
    lv_obj_set_style_bg_color(s_text_ta, lv_color_hex(MUSE_THEME_CARD), 0);
    lv_obj_set_style_text_color(s_text_ta, lv_color_hex(MUSE_THEME_TEXT), 0);
    lv_obj_set_style_border_color(s_text_ta, lv_color_hex(MUSE_THEME_ACCENT), 0);
    lv_obj_set_style_border_width(s_text_ta, border, 0);
    lv_obj_set_style_radius(s_text_ta, 14, 0);
    lv_obj_set_style_text_font(s_text_ta, muse_font_cjk(), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_color(s_text_ta, lv_color_hex(MUSE_THEME_DIM), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_add_state(s_text_ta, LV_STATE_FOCUSED);
    if (muse_board->epaper) {
        /* The theme blinks the cursor every 400 ms, and an e-paper panel
         * refreshes only once the screen has stopped changing. */
        lv_obj_set_style_anim_duration(s_text_ta, 0, LV_PART_CURSOR);
    }
    lv_obj_align(s_text_ta, LV_ALIGN_TOP_MID, 0, text_y(76));

    /* A full keyboard's keys are too small to hit on a screen under 2". */
    if (muse_board->diagonal_in >= 2.0f) {
        build_keyboard();
        return;
    }

    /* The keys out to the screen's edges, and the rest squeezed in above them:
     * the back arrow beside the field, the title over both. */
    lv_obj_align(s_text_title, LV_ALIGN_TOP_MID, 0, text_y(16));
    lv_obj_set_width(s_text_title, text_px(180));
    lv_obj_set_width(s_text_ta, text_px(224));
    lv_obj_align(s_text_ta, LV_ALIGN_TOP_MID, 0, text_y(44));
    lv_obj_set_size(back, text_px(48), h);
    lv_obj_align(back, LV_ALIGN_TOP_MID, -text_px(140), text_y(44));
    s_text_kp = muse_keypad_create(s_text, s_text_ta, muse_board->round);
    int top = text_y(98);
    lv_obj_set_size(s_text_kp, muse_board->width, muse_board->height - top);
    lv_obj_align(s_text_kp, LV_ALIGN_TOP_MID, 0, top);
    if (muse_board->round) {
        /* Lifts the bottom row's labels inside the circle. The button matrix
         * stretches edge keys' taps over padding up to LV_DPI_DEF / 10, and not
         * at all over more, so this much keeps them reaching the edge. */
        lv_obj_set_style_pad_bottom(s_text_kp, LV_DPI_DEF / 10, 0);
    }
    lv_obj_add_event_cb(s_text_kp, on_text_ready, LV_EVENT_READY, NULL);
}

/* The hint shows in the empty field, so keep it short. */
static void open_text(const char *title, const char *initial, bool password, int max_len, const char *hint,
                      text_done_cb_t done, lv_obj_t *back)
{
    if (!s_text) {
        build_text_page(s_tile);
    }
    set_text(s_text_title, title);
    lv_textarea_set_max_length(s_text_ta, max_len);
    lv_textarea_set_password_mode(s_text_ta, password);
    lv_textarea_set_text(s_text_ta, initial ? initial : "");
    lv_textarea_set_placeholder_text(s_text_ta, hint ? hint : "");
    if (s_text_kp) {
        muse_keypad_reset(s_text_kp, password);
    } else {
        lv_keyboard_set_mode(s_text_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
        fit_show_button(password);
    }
    s_text_done = done;
    s_text_back = back;
    show(s_text);
}

/* ---------- Wi-Fi ---------- */

static void on_wifi_sw(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    muse_settings_set_wifi_on(on);
    if (on) {
        /* 1.5b: off -> on restarts the driver, not just re-kicks the
         * keeper (muse_wifi_apply() via the settings notify). A wedged
         * driver survives keeper re-kicks, which is why the toggle used
         * to do nothing after a disconnect left Wi-Fi stuck joining. */
        muse_wifi_restart();
    }
}

static void on_wifi_scan(lv_event_t *e)
{
    (void)e;
    muse_wifi_scan();
}

static void on_wifi_pass(const char *pass)
{
    muse_settings_set_wifi(s_join_ssid, pass);
}

static bool is_saved(const char *ssid)
{
    for (int i = 0; i < s_saved_n; i++) {
        if (!strcmp(s_saved[i].ssid, ssid)) {
            return true;
        }
    }
    return false;
}

/* A saved network asks again too, in case its password changed. */
static void on_wifi_ap(lv_event_t *e)
{
    const muse_wifi_ap_t *ap = &s_aps[(int)(intptr_t)lv_event_get_user_data(e)];
    strlcpy(s_join_ssid, ap->ssid, sizeof(s_join_ssid));
    if (ap->secure) {
        open_text(ap->ssid, "", true, MUSE_PASS_MAX, "Password", on_wifi_pass, s_wifi);
    } else {
        muse_settings_set_wifi(s_join_ssid, "");
    }
}

static void on_other_ssid(const char *ssid)
{
    if (!ssid[0]) {
        return;
    }
    strlcpy(s_join_ssid, ssid, sizeof(s_join_ssid));
    open_text(ssid, "", true, MUSE_PASS_MAX, "Empty if it's open", on_wifi_pass, s_wifi);
}

static void on_wifi_other(lv_event_t *e)
{
    (void)e;
    open_text("Other network", "", false, MUSE_SSID_MAX, "Network name", on_other_ssid, s_wifi);
}

/* Two taps within a few seconds forget a saved network. */
static void on_wifi_saved(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    int64_t now = esp_timer_get_time();
    if (s_forget_armed == i && now - s_forget_armed_us < 4000000) {
        muse_wifi_forget(s_saved[i].ssid);
        s_forget_armed = -1;
        return;
    }
    s_forget_armed = i;
    s_forget_armed_us = now;
}

static bool same_saved(const muse_wifi_saved_t *a, int n)
{
    if (n != s_saved_n) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(a[i].ssid, s_saved[i].ssid) || a[i].hidden != s_saved[i].hidden) {
            return false;
        }
    }
    return true;
}

static void rebuild_saved_list(void)
{
    muse_wifi_saved_t saved[MUSE_WIFI_SAVED_MAX];
    int n = muse_wifi_saved(saved, MUSE_WIFI_SAVED_MAX);
    if (same_saved(saved, n)) {
        return;
    }
    memcpy(s_saved, saved, n * sizeof(saved[0]));
    s_saved_n = n;
    s_forget_armed = -1;
    s_shown_scan_gen = UINT32_MAX;   /* re-mark the saved ones in the scan list */
    lv_obj_clean(s_wifi_saved);
    if (n) {
        note(s_wifi_saved, "Saved networks");
    }
    for (int i = 0; i < n; i++) {
        row(s_wifi_saved, LV_SYMBOL_WIFI, saved[i].ssid, &s_saved_vals[i], on_wifi_saved, (void *)(intptr_t)i);
    }
}

static void tick_saved_list(const muse_wifi_status_t *w)
{
    if (s_forget_armed >= 0 && esp_timer_get_time() - s_forget_armed_us >= 4000000) {
        s_forget_armed = -1;
    }
    for (int i = 0; i < s_saved_n; i++) {
        const char *text = "";
        uint32_t color = MUSE_THEME_DIM;
        if (i == s_forget_armed) {
            text = "Tap to forget";
            color = MUSE_THEME_DANGER;
        } else if (w->state == MUSE_WIFI_CONNECTED && !strcmp(w->ssid, s_saved[i].ssid)) {
            text = "Connected";
            color = MUSE_THEME_OK;
        } else if (s_saved[i].hidden) {
            text = "Hidden";
        }
        set_text(s_saved_vals[i], text);
        lv_obj_set_style_text_color(s_saved_vals[i], lv_color_hex(color), 0);
    }
}

/* Returns true when fresh results include a saved network. */
static bool rebuild_scan_list(void)
{
    uint32_t gen;
    int n = muse_wifi_scan_results(s_aps, MAX_APS, &gen);
    if (gen == s_shown_scan_gen) {
        return false;
    }
    bool fresh = s_shown_scan_gen != UINT32_MAX, saved_seen = false;
    s_shown_scan_gen = gen;
    lv_obj_clean(s_wifi_list);
    for (int i = 0; i < n; i++) {
        lv_obj_t *v;
        row(s_wifi_list, NULL, s_aps[i].ssid, &v, on_wifi_ap, (void *)(intptr_t)i);
        bool saved = is_saved(s_aps[i].ssid);
        saved_seen |= saved;
        char buf[24];
        if (muse_board->epaper) {
            snprintf(buf, sizeof(buf), "%s", saved ? "saved" : s_aps[i].secure ? "secured" : "open");
        } else {
            snprintf(buf, sizeof(buf), "%s%d dBm", saved ? "saved  " : (s_aps[i].secure ? "" : "open  "), s_aps[i].rssi);
        }
        lv_label_set_text(v, buf);
    }
    if (gen && !n) {
        note(s_wifi_list, "No networks found");
    }
    return fresh && saved_seen;
}

static void build_wifi_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_wifi = page(tile, "WI-FI", true, &list);
    s_shown_scan_gen = UINT32_MAX;   /* the lists start empty */
    s_saved_n = -1;
    s_forget_armed = -1;
    s_wifi_sw = switch_row(list, "Wi-Fi", muse_settings_wifi_on(), on_wifi_sw);
    s_wifi_status = note(list, "");

    s_wifi_saved = column(list);
    s_wifi_scan_btn = button(list, LV_SYMBOL_REFRESH "  Scan for networks", MUSE_THEME_ACCENT, on_wifi_scan, &s_wifi_scan_lbl);
    s_wifi_list = column(list);

    row(list, LV_SYMBOL_EDIT, "Other network...", NULL, on_wifi_other, NULL);
    lv_obj_t *mac = info_row(list, "MAC address");
    uint8_t m[6];
    if (esp_read_mac(m, ESP_MAC_WIFI_STA) == ESP_OK) {
        char buf[18];
        snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
        lv_label_set_text(mac, buf);
    }
    note(list, "Muse remembers up to 8 networks and joins the strongest one in range. Tap a saved one twice to "
               "forget it.");
}

static void tick_wifi(void)
{
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    char buf[128];
    switch (w.state) {
    case MUSE_WIFI_OFF:
        strlcpy(buf, "Wi-Fi is off", sizeof(buf));
        break;
    case MUSE_WIFI_NO_NETWORK:
        strlcpy(buf, "No saved networks. Scan and pick one.", sizeof(buf));
        break;
    case MUSE_WIFI_CONNECTING:
        snprintf(buf, sizeof(buf), "Joining %s\n%s", w.ssid, w.detail);
        break;
    case MUSE_WIFI_CONNECTED:
        if (muse_board->epaper) {
            snprintf(buf, sizeof(buf), "Connected to %s\n%s", w.ssid, w.ip);
        } else {
            snprintf(buf, sizeof(buf), "Connected to %s\n%s  -  %d dBm", w.ssid, w.ip, w.rssi);
        }
        break;
    case MUSE_WIFI_NOT_NEARBY:
        strlcpy(buf, "No saved network nearby\nLooking again within a minute", sizeof(buf));
        break;
    case MUSE_WIFI_FAILED:
    default:
        snprintf(buf, sizeof(buf), "Couldn't join %s\n%s", w.ssid, w.detail);
        break;
    }
    set_text(s_wifi_status, buf);
    lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(w.state == MUSE_WIFI_CONNECTED ? MUSE_THEME_OK :
                                                            w.state == MUSE_WIFI_FAILED ? MUSE_THEME_WARN : MUSE_THEME_DIM), 0);

    bool on = w.state != MUSE_WIFI_OFF;
    if (on != lv_obj_has_state(s_wifi_sw, LV_STATE_CHECKED)) {
        lv_obj_set_state(s_wifi_sw, LV_STATE_CHECKED, on);
    }
    lv_obj_set_flag(s_wifi_scan_btn, LV_OBJ_FLAG_HIDDEN, !on);
    lv_obj_set_flag(s_wifi_list, LV_OBJ_FLAG_HIDDEN, !on);
    set_text(s_wifi_scan_lbl, muse_wifi_scanning() ? "Scanning..." : LV_SYMBOL_REFRESH "  Scan for networks");
    rebuild_saved_list();
    tick_saved_list(&w);
    /* The scan found one: join it now rather than at the next look. */
    if (rebuild_scan_list() && w.state == MUSE_WIFI_NOT_NEARBY) {
        muse_wifi_apply();
    }
}

/* ---------- Hatch ---------- */

static void on_hatch_vm_done(const char *text) { muse_settings_set_hatch_vm(text); }

/* One save path for the four speech fields: whichever row was edited, the
 * other three are read back from settings and stored with it. */
static void speech_host(const char *url, char *out, size_t cap);   /* defined with the rows below */

static void speech_save(const char *url, const char *voice, const char *key, const char *rate)
{
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    muse_settings_speech(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    muse_settings_set_speech(url ? url : u, voice ? voice : v, key ? key : k, rate ? rate : r);
    /* Whatever was probed describes the old endpoint, not this one. */
    muse_speech_config_changed();
}

static void on_sp_url_done(const char *text) { speech_save(text, NULL, NULL, NULL); }
static void on_sp_voice_done(const char *text) { speech_save(NULL, text, NULL, NULL); }
static void on_sp_key_done(const char *text) { speech_save(NULL, NULL, text, NULL); }
static void on_sp_rate_done(const char *text) { speech_save(NULL, NULL, NULL, text); }

/* Each row opens the text editor on the current value; the key is masked. */
static void speech_fields(char *u, size_t uc, char *v, size_t vc, char *k, size_t kc, char *r, size_t rc)
{
    muse_settings_speech(u, uc, v, vc, k, kc, r, rc);
}

static void on_sp_url(lv_event_t *e)
{
    (void)e;
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    speech_fields(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    char host[MUSE_SPEECH_URL_MAX + 1] = {0};
    speech_host(u, host, sizeof(host));
    open_text("Voice server", host, false, MUSE_SPEECH_URL_MAX,
              "Host only, e.g. voice.example.com; empty uses the build", on_sp_url_done, s_speech);
}

static void on_sp_voice(lv_event_t *e)
{
    (void)e;
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    speech_fields(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    open_text("Voice", v, false, MUSE_SPEECH_VOICE_MAX, "e.g. zh-CN-XiaoyiNeural", on_sp_voice_done, s_speech);
}

static void on_sp_key(lv_event_t *e)
{
    (void)e;
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    speech_fields(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    open_text("Speech key", "", true, MUSE_SPEECH_KEY_MAX, "Shared secret, sent as k=...; empty for none", on_sp_key_done, s_speech);
}

static void on_sp_rate(lv_event_t *e)
{
    (void)e;
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    speech_fields(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    open_text("Rate", r, false, MUSE_SPEECH_RATE_MAX, "Speech service units, e.g. +8% or +4Hz", on_sp_rate_done, s_speech);
}

/* Called with the settings page is shown and when the speech rows change. */
/* What the device will actually use. Empty settings fall back to the endpoint
 * compiled into this build, whose query already carries the key/voice/rate, so
 * the page can show real values instead of "from build". */
static void speech_effective(char *url, size_t url_cap, char *voice, size_t voice_cap,
                            char *key, size_t key_cap, char *rate, size_t rate_cap)
{
    url[0] = voice[0] = key[0] = rate[0] = '\0';
    muse_settings_speech(url, url_cap, voice, voice_cap, key, key_cap, rate, rate_cap);
    if (url[0]) {
        return;   /* the settings page wins */
    }
    const char *build = CONFIG_MUSE_TTS_URL;
    if (!build[0]) {
        return;
    }
    const char *q = strchr(build, '?');
    size_t base_len = q ? (size_t)(q - build) : strlen(build);
    if (base_len >= url_cap) base_len = url_cap - 1;
    memcpy(url, build, base_len);
    url[base_len] = '\0';
    if (!q) {
        return;
    }
    /* Pull k= / voice= / rate= out of the compiled query. */
    const struct { const char *name; char *out; size_t cap; } F[] = {
        { "k=", key, key_cap }, { "voice=", voice, voice_cap }, { "rate=", rate, rate_cap },
    };
    for (size_t f = 0; f < sizeof(F) / sizeof(F[0]); f++) {
        const char *at = strstr(q, F[f].name);
        if (!at) continue;
        at += strlen(F[f].name);
        size_t len = strcspn(at, "&");
        if (len >= F[f].cap) len = F[f].cap - 1;
        memcpy(F[f].out, at, len);
        F[f].out[len] = '\0';
    }
}

/* Muse's "Server" row shows a bare host, no scheme and no path. Same here: the
 * service answers on the host root now (nginx maps / to /tts), so the field the
 * user edits is a host, exactly like the Muse server row. */
static void speech_host(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://");
    if (p) {
        p += 3;
    } else {
        p = url;
    }
    size_t n = strcspn(p, "/?#");
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, p, n);
    out[n] = '\0';
}

static void refresh_speech_rows(void)
{
    /* The page is built on entry and freed on the way back; ticking must not
     * touch labels that no longer exist. */
    if (!s_speech) {
        return;
    }
    char u[MUSE_SPEECH_URL_MAX + 1] = {0}, v[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char k[MUSE_SPEECH_KEY_MAX + 1] = {0}, r[MUSE_SPEECH_RATE_MAX + 1] = {0};
    speech_effective(u, sizeof(u), v, sizeof(v), k, sizeof(k), r, sizeof(r));
    char host[MUSE_SPEECH_URL_MAX + 1] = {0};
    speech_host(u, host, sizeof(host));
    if (s_sp_url) set_text(s_sp_url, host[0] ? host : "Not set");
    if (s_sp_voice) set_text(s_sp_voice, v[0] ? v : "Not set");
    /* Same shape as the Muse SDK token row: a recognisable prefix, never
     * the whole secret. */
    if (s_sp_key) {
        if (k[0]) {
            char preview[MUSE_SPEECH_KEY_MAX + 8];
            snprintf(preview, sizeof(preview), "%.12s...", k);
            set_text(s_sp_key, preview);
        } else {
            set_text(s_sp_key, "Not set");
        }
    }
    if (s_sp_rate) set_text(s_sp_rate, r[0] ? r : "Not set");
}

/* The status line under the rows: what the probe found, not what the fields
 * say. Same shape as the Muse page, so "Connected" means the same thing on
 * both. */
static void tick_sp_status(void)
{
    if (!s_speech || !s_sp_status) {
        return;
    }
    muse_speech_status_t st;
    muse_speech_status(&st);
    char buf[96];
    if (st.detail[0]) {
        snprintf(buf, sizeof(buf), "%s\n%s", muse_speech_state_name(st.state), st.detail);
    } else {
        strlcpy(buf, muse_speech_state_name(st.state), sizeof(buf));
    }
    set_text(s_sp_status, buf);
    lv_obj_set_style_text_color(s_sp_status, lv_color_hex(st.state == MUSE_SPEECH_REACHABLE ? MUSE_THEME_OK :
                                                          st.state == MUSE_SPEECH_UNREACHABLE ? MUSE_THEME_WARN : MUSE_THEME_DIM), 0);
}

static void on_sp_test(lv_event_t *e)
{
    (void)e;
    muse_speech_test();
}

static void on_sp_asr(lv_event_t *e)
{
    muse_settings_set_asr(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}

static void on_hatch_token_done(const char *text)
{
    if (text[0]) {
        muse_settings_set_hatch_token(text, false);
    }
}

/* A valid token is stored and the device restarts to use it. */
static void on_hatch_sdk_token_done(const char *text)
{
    if (text[0] && !muse_link_sdk_token_set(text)) {
        s_sdk_token_bad_us = esp_timer_get_time();
    }
}

static void on_hatch_sdk_token(lv_event_t *e)
{
    (void)e;
    open_text("SDK token", "", true, 48 /* mgst_ and 43 more */, "Empty keeps the current one; a new one restarts",
              on_hatch_sdk_token_done, s_hatch);
}

/* --- Muse server picker ------------------------------------------------
 * A typed hostname is not usable on a 360 px circle (user decision
 * 2026-11-11), so the Server row opens a short list instead: one row per
 * relay this build configured (the CONFIG_MUSE_PROXY*_* pairs) plus the
 * direct default. Picking a relay also turns the Muse proxy switch on,
 * picking the direct row turns it off, so the two controls never disagree.
 * The list is inline under the row (an accordion), which keeps it out of
 * the page_t / pages[] plumbing: nothing new to release. */
static lv_obj_t *s_srv_list;
static lv_obj_t *s_srv_mark[3];   /* OK glyph of each choice, NULL when unused */

/* "https://muse-vm.example.com" -> "example.com": the service label is the
 * same on both relays and the row only has room for the rest. */
static const char *short_host(const char *host, char *buf, size_t cap)
{
    const char *p = strstr(host, "://");
    p = (p && p[3]) ? p + 3 : host;
    const char *dot1 = strchr(p, '.');
    const char *last = strrchr(p, '.');
    const char *start = (dot1 && last && dot1 != last) ? dot1 + 1 : p;
    size_t n = strcspn(start, "/");
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(buf, start, n);
    buf[n] = 0;
    return buf;
}

static void on_server_pick(lv_event_t *e)
{
    (void)e;
    if (!s_srv_list) {
        return;
    }
    if (lv_obj_has_flag(s_srv_list, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(s_srv_list, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_srv_list, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_server_choice(lv_event_t *e)
{
    int level = (int)(intptr_t)lv_event_get_user_data(e);
    muse_settings_set_endpoint(level);
    if (s_srv_list) {
        lv_obj_add_flag(s_srv_list, LV_OBJ_FLAG_HIDDEN);
    }
}

/* One choice: the label on the left, the OK glyph on the right when it is the
 * active one (tick_hatch keeps that mark in step). */
static void server_choice(lv_obj_t *list, const char *text, int level)
{
    lv_obj_t *c = card(list, true);
    /* Secondary look: flatter and shorter than a top-level row, so the
     * indented block reads as a sub-page of the Server row. */
    lv_obj_set_height(c, 46);
    lv_obj_set_style_radius(c, 14, 0);
    lv_obj_t *t = label(c, muse_font_cjk(), MUSE_THEME_TEXT, text);
    lv_obj_set_flex_grow(t, 1);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *m = label(c, muse_font_btn(), MUSE_THEME_ACCENT, "");
    lv_obj_add_event_cb(c, on_server_choice, LV_EVENT_CLICKED, (void *)(intptr_t)level);
    s_srv_mark[level] = m;
}

static void relay_choice(lv_obj_t *list, const char *host, int level)
{
    char addr[48];
    char text[64];
    snprintf(text, sizeof(text), "中转 · %s", short_host(host, addr, sizeof(addr)));
    server_choice(list, text, level);
}

/* The Server row's right-hand value (user 2026-11-11): the direct default, or
 * "<registrable domain>代理" for the picked relay. */
static void server_value(char *buf, size_t cap)
{
    int level = muse_settings_proxy_level();
    const char *host = level == MUSE_ENDPOINT_RELAY_2 ? CONFIG_MUSE_PROXY2_VM_HOST
                     : level == MUSE_ENDPOINT_RELAY_1 ? CONFIG_MUSE_PROXY_VM_HOST
                                                      : "";
    char addr[48];
    if (!host[0]) {
        strlcpy(buf, "官方直连", cap);
        return;
    }
    snprintf(buf, cap, "%s代理", short_host(host, addr, sizeof(addr)));
}

static void on_hatch_vm(lv_event_t *e)
{
    (void)e;
    char vm[MUSE_VM_MAX + 1];
    muse_settings_hatch_vm(vm);
    open_text("VM ID", vm, false, MUSE_VM_MAX, "Optional", on_hatch_vm_done, s_hatch);
}

static void on_hatch_token(lv_event_t *e)
{
    (void)e;
    open_text("Device token", "", true, MUSE_TOKEN_MAX, "Empty keeps the current one", on_hatch_token_done, s_hatch);
}

static void on_hatch_test(lv_event_t *e)
{
    (void)e;
    muse_hatch_test();
}

/* Two taps within a few seconds: this wipes Wi-Fi and the Muse app pairing. */
static void on_link_reset(lv_event_t *e)
{
    (void)e;
    int64_t now = esp_timer_get_time();
    if (s_link_reset_armed_us && now - s_link_reset_armed_us < 5000000) {
        set_text(s_link_reset_lbl, "Resetting...");
        muse_link_reset_setup();
        return;
    }
    s_link_reset_armed_us = now;
    set_text(s_link_reset_lbl, "Tap again to reset");
}

static void build_hatch_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_hatch = page(tile, "MUSE", true, &list);
    s_link_reset_armed_us = 0;
    s_link_status = note(list, "");
    button(list, "Reset pairing", MUSE_THEME_DANGER, on_link_reset, &s_link_reset_lbl);
    s_hatch_status = note(list, "");
    /* No Muse proxy switch any more (user 2026-11-11: "有点多余"): the
     * Server row IS the switch. Its right-hand value names the current
     * link, and tapping it opens the indented list below (one row per
     * relay this build has, plus the direct default). */
    row(list, NULL, "Server", &s_hatch_host, on_server_pick, NULL);
    /* The relay value ("<domain>代理") is wider than the 130 px slot. */
    lv_obj_set_style_max_width(s_hatch_host, 170, 0);
    s_srv_list = column(list);
    lv_obj_set_style_pad_left(s_srv_list, 26, 0);   /* 缩进一格：读起来像二级页 */
    lv_obj_add_flag(s_srv_list, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 3; i++) {
        s_srv_mark[i] = NULL;
    }
    server_choice(s_srv_list, "官方直连", MUSE_ENDPOINT_DIRECT);
    if (CONFIG_MUSE_PROXY_API_URL[0] && CONFIG_MUSE_PROXY_VM_HOST[0]) {
        relay_choice(s_srv_list, CONFIG_MUSE_PROXY_VM_HOST, MUSE_ENDPOINT_RELAY_1);
    }
    if (CONFIG_MUSE_PROXY2_API_URL[0] && CONFIG_MUSE_PROXY2_VM_HOST[0]) {
        relay_choice(s_srv_list, CONFIG_MUSE_PROXY2_VM_HOST, MUSE_ENDPOINT_RELAY_2);
    }
    row(list, NULL, "VM ID", &s_hatch_vm, on_hatch_vm, NULL);
    row(list, NULL, "Device token", &s_hatch_token, on_hatch_token, NULL);
    row(list, NULL, "SDK token", &s_hatch_sdk_token, on_hatch_sdk_token, NULL);
    button(list, "Test connection", MUSE_THEME_ACCENT, on_hatch_test, NULL);
    note(list, "Pair with the Muse app to use your account; a device token here overrides it, and a long one is "
               "easier to send over Bluetooth. The VM ID picks one of your VMs. The SDK token is from "
               "gadgets.muse.ai; one set here replaces the firmware's. "
               "Server picks the link: the official direct one, or a relay compiled into this build. "
               "Reset pairing forgets Wi-Fi and the app pairing, then restarts.");
}

static void tick_hatch(void)
{
    char link[96];
    const char *paired = !muse_link_hatch_linked()    ? "not paired"
                         : muse_link_sdk_token_changed() ? "paired with another SDK token, pair again to use this one"
                                                         : "paired";
    snprintf(link, sizeof(link), "Muse app: %s\n%s", paired, muse_link_state_name(muse_link_state()));
    set_text(s_link_status, link);
    if (s_link_reset_armed_us && esp_timer_get_time() - s_link_reset_armed_us >= 5000000) {
        s_link_reset_armed_us = 0;
        set_text(s_link_reset_lbl, "Reset pairing");
    }

    muse_hatch_status_t h;
    muse_hatch_status(&h);
    char buf[96];
    if (h.detail[0]) {
        snprintf(buf, sizeof(buf), "%s\n%s", muse_hatch_state_name(h.state), h.detail);
    } else {
        strlcpy(buf, muse_hatch_state_name(h.state), sizeof(buf));
    }
    set_text(s_hatch_status, buf);
    lv_obj_set_style_text_color(s_hatch_status, lv_color_hex(h.state == MUSE_HATCH_REACHABLE ? MUSE_THEME_OK :
                                                             h.state == MUSE_HATCH_UNREACHABLE ? MUSE_THEME_WARN : MUSE_THEME_DIM), 0);

    char vm[MUSE_VM_MAX + 1], sv[48];
    muse_settings_hatch_vm(vm);
    server_value(sv, sizeof(sv));
    set_text(s_hatch_host, sv);
    int level = muse_settings_proxy_level();
    for (int i = 0; i < 3; i++) {
        if (s_srv_mark[i]) {
            set_text(s_srv_mark[i], i == level ? LV_SYMBOL_OK : "");
        }
    }
    /* One set here, else the one it connected to. */
    set_text(s_hatch_vm, vm[0] ? vm : h.vm_id[0] ? h.vm_id : "Not set");
    /* The device token is a credential, so none of it shows. Pairing stores one
     * (muse_link_hatch_linked); one typed in here overrides it. */
    set_text(s_hatch_token, muse_settings_hatch_token_len() ? "Set here" :
                            muse_link_hatch_linked() ? "Set" : "Not set");
    /* The hint gadgets.muse.ai shows. */
    const char *sdk = muse_link_sdk_token();
    if (sdk) {
        snprintf(buf, sizeof(buf), "%.12s...", sdk);
    }
    if (s_sdk_token_bad_us && esp_timer_get_time() - s_sdk_token_bad_us < 5000000) {
        set_text(s_hatch_sdk_token, "Not a token");
    } else {
        s_sdk_token_bad_us = 0;
        set_text(s_hatch_sdk_token, sdk ? buf : "Not set");
    }
}

/* ---------- Bluetooth ---------- */

static void on_ble_sw(lv_event_t *e)
{
    muse_settings_set_ble_on(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}

static void on_ble_forget(lv_event_t *e)
{
    (void)e;
    muse_ble_forget_all();
}

/* Voice: the speech service this build talks to (reply TTS and local ASR).
 * Kept off the MUSE page because it is a separate service with its own host,
 * voice and shared secret. */
static void build_speech_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_speech = page(tile, "Voice", true, &list);
    row(list, NULL, "Server", &s_sp_url, on_sp_url, NULL);
    row(list, NULL, "Voice", &s_sp_voice, on_sp_voice, NULL);
    row(list, NULL, "Auth key", &s_sp_key, on_sp_key, NULL);
    row(list, NULL, "Rate", &s_sp_rate, on_sp_rate, NULL);
    s_sp_asr = switch_row(list, "Local ASR", muse_settings_asr(), on_sp_asr);
    s_sp_status = note(list, "");
    button(list, "Test connection", MUSE_THEME_ACCENT, on_sp_test, NULL);
    note(list, "Replies are spoken by this service. Server is a host only, the "
               "key is sent as k=..., and the rate uses the service's own unit "
               "(+8% by default, not a multiplier). Empty fields fall back to "
               "what this build was compiled with. With Local ASR on, speech is "
               "transcribed by /asr on this server and the text goes to Muse; "
               "off sends the voice note to Muse to transcribe.");
    refresh_speech_rows();
    /* Ask on entry: the point of the status line is that it is measured, and a
     * page that only answers after a tap would still show "Not tested" as the
     * first thing the user sees. The request is two characters of synthesis. */
    muse_speech_test();
}

static void tick_speech(void)
{
    refresh_speech_rows();
    tick_sp_status();
}

static void build_ble_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_ble = page(tile, "BLUETOOTH", true, &list);
    s_ble_sw = switch_row(list, "Phone setup", muse_settings_ble_on(), on_ble_sw);
    s_ble_status = note(list, "");
    button(list, "Forget paired phones", MUSE_THEME_DANGER, on_ble_forget, NULL);
    note(list, "When on, Muse is visible to phones nearby. Open tools/ble_setup.html in Chrome, "
               "connect, and enter the code Muse shows to pair.");
}

static void tick_ble(void)
{
    muse_ble_status_t b;
    muse_ble_status(&b);
    char buf[96];
    switch (b.state) {
    case MUSE_BLE_OFF:
        strlcpy(buf, "Off", sizeof(buf));
        break;
    case MUSE_BLE_ADVERTISING:
        snprintf(buf, sizeof(buf), "Visible as %s", b.name);
        break;
    case MUSE_BLE_CONNECTED:
    default:
        snprintf(buf, sizeof(buf), "Phone connected\n%s", b.secure ? "Paired" : "Waiting for pairing");
        break;
    }
    set_text(s_ble_status, buf);
    lv_obj_set_style_text_color(s_ble_status, lv_color_hex(b.state == MUSE_BLE_CONNECTED && b.secure ? MUSE_THEME_OK : MUSE_THEME_DIM), 0);
    bool on = muse_settings_ble_on();
    if (on != lv_obj_has_state(s_ble_sw, LV_STATE_CHECKED)) {
        lv_obj_set_state(s_ble_sw, LV_STATE_CHECKED, on);
    }
}

/* ---------- Sound ---------- */

static void set_val(lv_obj_t *l, const char *fmt, int v)
{
    char buf[16];
    snprintf(buf, sizeof(buf), fmt, v);
    set_text(l, buf);
}

static void on_speaker_sw(lv_event_t *e)
{
    muse_settings_set_speaker_on(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}

static void on_volume(lv_event_t *e)
{
    int v = lv_slider_get_value(s_vol_sl);
    set_val(s_vol_val, "%d%%", v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        muse_settings_set_volume(v);
        muse_voice_request_chirp();
    } else {
        muse_audio_set_volume(v);
    }
}

static void on_gain(lv_event_t *e)
{
    int db = lv_slider_get_value(s_gain_sl) * 3;
    set_val(s_gain_val, "%d dB", db);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        muse_settings_set_mic_gain(db);
    } else {
        muse_audio_set_mic_gain(db);
    }
}

static void on_bright(lv_event_t *e)
{
    int v = lv_slider_get_value(s_bright_sl);
    set_val(s_bright_val, "%d%%", v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        muse_settings_set_brightness(v);
    } else {
        muse_ui_preview_brightness(v);
    }
}

static void build_sound_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_sound = page(tile, "SOUND", true, &list);
    if (muse_board->audio_init) {
        s_spk_sw = switch_row(list, "Speaker", muse_settings_speaker_on(), on_speaker_sw);
        s_vol_sl = slider(list, "Volume", 0, 100, muse_settings_volume(), &s_vol_val, on_volume);
    }
    s_gain_sl = slider(list, "Mic gain", 0, MUSE_MIC_GAIN_MAX / 3, muse_settings_mic_gain() / 3, &s_gain_val, on_gain);

    lv_obj_t *meter = lv_obj_create(list);
    lv_obj_remove_style_all(meter);
    lv_obj_set_size(meter, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(meter, 8, 0);
    lv_obj_remove_flag(meter, LV_OBJ_FLAG_SCROLLABLE);
    label(meter, muse_font_cjk(), MUSE_THEME_DIM, "Mic level");
    s_mic_val = label(meter, muse_font_cjk(), MUSE_THEME_DIM, "");
    lv_obj_align(s_mic_val, LV_ALIGN_TOP_RIGHT, 0, 0);
    s_mic_bar = lv_bar_create(meter);
    lv_obj_set_size(s_mic_bar, lv_pct(94), 10);
    lv_obj_align(s_mic_bar, LV_ALIGN_TOP_MID, 0, 26);
    lv_bar_set_range(s_mic_bar, 0, 60);   /* -70..-10 dBFS */
    lv_obj_set_style_bg_color(s_mic_bar, lv_color_hex(MUSE_THEME_RULE), LV_PART_MAIN);
    lv_obj_set_style_anim_duration(s_mic_bar, 80, 0);
    if (muse_board->epaper) {
        lv_obj_add_flag(meter, LV_OBJ_FLAG_HIDDEN);
    } else {
        note(list, "Talk at arm's length: the bar should reach green (-30 to -15 dBFS) without going orange.");
    }

    if (!muse_board->epaper) {
        s_bright_sl = slider(list, "Brightness", 10, 100, muse_settings_brightness(), &s_bright_val, on_bright);
        set_val(s_bright_val, "%d%%", muse_settings_brightness());
    }
    if (s_vol_val) set_val(s_vol_val, "%d%%", muse_settings_volume());
    set_val(s_gain_val, "%d dB", muse_settings_mic_gain() / 3 * 3);
}

static void tick_sound(void)
{
    bool on = muse_settings_speaker_on();   /* also toggled from the face */
    if (s_spk_sw && on != lv_obj_has_state(s_spk_sw, LV_STATE_CHECKED)) {
        lv_obj_set_state(s_spk_sw, LV_STATE_CHECKED, on);
    }
    if (muse_board->epaper) return;
    float db = muse_voice_monitor_db();
    int v = (int)(db + 70.0f);
    v = v < 0 ? 0 : (v > 60 ? 60 : v);
    lv_bar_set_value(s_mic_bar, v, LV_ANIM_ON);
    uint32_t color = db > -12.0f ? MUSE_THEME_WARN : (db > -30.0f ? MUSE_THEME_OK : MUSE_THEME_ACCENT);
    lv_obj_set_style_bg_color(s_mic_bar, lv_color_hex(color), LV_PART_INDICATOR);
    set_val(s_mic_val, "%d dBFS", (int)db);
}

/* ---------- Sleep ---------- */

static void tick_sleep(void);

static void on_sleep_choice(lv_event_t *e)
{
    int secs = SLEEP_CHOICES[(int)(intptr_t)lv_event_get_user_data(e)];
    muse_settings_set_sleep_s(secs);
    tick_sleep();
}

static void on_sleep_now(lv_event_t *e)
{
    (void)e;
    muse_state_set_asleep(true);
}

static void build_sleep_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_sleep = page(tile, "AUTO-SLEEP", true, &list);
    s_sleep_shown = -1;
    note(list, "Turn the screen off after Muse has been idle for:");
    for (int i = 0; i < SLEEP_COUNT; i++) {
        s_sleep_rows[i] = row(list, NULL, SLEEP_NAMES[i], &s_sleep_checks[i], on_sleep_choice,
                              (void *)(intptr_t)i);
        lv_obj_set_style_text_color(s_sleep_checks[i], lv_color_hex(MUSE_THEME_ACCENT), 0);
    }
    button(list, LV_SYMBOL_EYE_CLOSE "  Sleep now", MUSE_THEME_ACCENT, on_sleep_now, NULL);
    note(list, "Tap the screen or press either button to wake.");
}

static const char *sleep_name(int secs)
{
    for (int i = 0; i < SLEEP_COUNT; i++) {
        if (SLEEP_CHOICES[i] == secs) {
            return SLEEP_NAMES[i];
        }
    }
    return "Custom";
}

static void tick_sleep(void)
{
    int cur = muse_settings_sleep_s();
    for (int i = 0; i < SLEEP_COUNT; i++) {
        set_text(s_sleep_checks[i], SLEEP_CHOICES[i] == cur ? LV_SYMBOL_OK : "");
        if (muse_board->epaper && cur != s_sleep_shown) {
            lv_obj_set_style_bg_color(s_sleep_rows[i],
                                      lv_color_hex(SLEEP_CHOICES[i] == cur ? MUSE_THEME_CARD_PRESSED : MUSE_THEME_CARD), 0);
        }
    }
    s_sleep_shown = cur;
}

/* ---------- Clock ---------- */

/* The old Alarm page moved into the Clock page (2026-12-02): the
 * Settings home row is now "Time", and everything alarm -- the
 * switch, the time picker, the repeat mask, the ring hint -- lives
 * in muse_clock_ui.c. Leaving the Clock home page returns here. */
static void on_clock_back(lv_event_t *e)
{
    (void)e;
    show(s_home);
}

static void build_clock_page(lv_obj_t *tile)
{
    s_clock = muse_clock_ui_build(tile, on_clock_back);
}

/* ---------- Battery ---------- */

static void on_battery_reset(lv_event_t *e)
{
    (void)e;
    muse_battery_reset();
    s_batt_shown_us = 0;   /* show it now */
}

static void build_battery_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_battery = page(tile, "BATTERY", true, &list);
    s_batt_shown_us = 0;
    s_batt_status = note(list, "");
    s_batt_level = info_row(list, "Battery");
    s_batt_learn = info_row(list, "Gauge learn");
    s_batt_drain = info_row(list, "Used");
    s_batt_full = info_row(list, "A full charge");
    s_batt_off = info_row(list, "Screen off");
    s_batt_slept = info_row(list, "Chip asleep");
    s_batt_wakes = info_row(list, "Wakes");
    s_batt_busy = info_row(list, "CPU busy");
    s_batt_awake = note(list, "");
    button(list, LV_SYMBOL_REFRESH "  Start over", MUSE_THEME_ACCENT, on_battery_reset, NULL);
    note(list, "Measures from unplugging USB until it's plugged back in. The gauge moves in 1% steps, so give it a "
               "few hours. Chip asleep is time in light sleep; CPU busy is time a core was running a task.");
}

/* A per-mille figure as a percentage. */
static void set_pm(lv_obj_t *l, int pm)
{
    char buf[16] = "-";
    if (pm >= 0) {
        snprintf(buf, sizeof(buf), "%d.%d%%", pm / 10, pm % 10);
    }
    set_text(l, buf);
}

static void tick_battery(void)
{
    int64_t now = esp_timer_get_time();
    if (s_batt_shown_us && now - s_batt_shown_us < (muse_board->epaper ? 30000000 : 1000000)) {
        return;
    }
    s_batt_shown_us = now;
    muse_battery_t b;
    muse_battery_read(&b);
    muse_power_t p = muse_state_power();
    char buf[96], t[24];

    int h = (int)(b.secs / 3600), m = (int)(b.secs / 60 % 60);
    if (h) {
        snprintf(t, sizeof(t), "%d h %d min", h, m);
    } else {
        snprintf(t, sizeof(t), "%d min", m);
    }
    if (!b.started) {
        strlcpy(buf, p.battery_pct < 0 ? "No battery" : "Unplug USB to start measuring.", sizeof(buf));
    } else {
        snprintf(buf, sizeof(buf), b.running ? "On battery for %s" : "Last run: %s on battery", t);
    }
    set_text(s_batt_status, buf);

    if (p.battery_pct < 0) {
        strlcpy(buf, "None", sizeof(buf));
    } else if (p.battery_mv) {
        snprintf(buf, sizeof(buf), "%s%d%%  %d.%02d V", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct,
                 p.battery_mv / 1000, p.battery_mv % 1000 / 10);
    } else {
        snprintf(buf, sizeof(buf), "%s%d%%", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct);
    }
    set_text(s_batt_level, buf);

    char learn[64];
    muse_battery_learn_text(learn, sizeof(learn));
    set_text(s_batt_learn, learn);

    int used = b.pct_start - b.pct_now, rate10, full_h;
    if (!b.started) {
        set_text(s_batt_drain, "-");
        set_text(s_batt_full, "-");
    } else if (muse_battery_drain(&b, &rate10, &full_h)) {
        snprintf(buf, sizeof(buf), "%d%%, %d.%d%%/h", used, rate10 / 10, rate10 % 10);
        set_text(s_batt_drain, buf);
        snprintf(buf, sizeof(buf), "lasts ~%d h", full_h);
        set_text(s_batt_full, buf);
    } else {
        snprintf(buf, sizeof(buf), "%d%% so far", used > 0 ? used : 0);
        set_text(s_batt_drain, buf);
        set_text(s_batt_full, "measuring");
    }

    set_pm(s_batt_off, b.started ? b.screen_off_pm : -1);
    set_pm(s_batt_slept, b.started ? b.slept_pm : -1);
    set_pm(s_batt_busy, b.started ? b.busy_pm : -1);
    if (b.started && b.secs && b.slept_pm >= 0) {
        int per10 = (int)(b.sleeps * 10LL / b.secs);
        snprintf(buf, sizeof(buf), "%d.%d/s", per10 / 10, per10 % 10);
        set_text(s_batt_wakes, buf);
    } else {
        set_text(s_batt_wakes, "-");
    }
    buf[0] = '\0';
    if (b.started && b.awake[0]) {
        snprintf(buf, sizeof(buf), "Also kept awake by: %s", b.awake);
    }
    set_text(s_batt_awake, buf);
}

/* ---------- Power ---------- */

static void on_power_off(lv_event_t *e)
{
    (void)e;
    show(s_home);
    muse_ui_show_face();
    muse_input_request_power_off();
}

static void build_power_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_power = page(tile, "POWER", true, &list);
    note(list, "Power Muse off completely?");
    button(list, LV_SYMBOL_POWER "  Power off", MUSE_THEME_DANGER, on_power_off, NULL);
    button(list, "Cancel", MUSE_THEME_TEXT, on_back, NULL);
    char text[128];
    const char *power = muse_board->power_button ? muse_board->power_button : muse_board->talk_button;
    const char *sleep = muse_board->power_button ? muse_board->power_button : muse_board->aux_button;
    if (sleep) {
        snprintf(text, sizeof(text), "Press the %s button to turn it back on. To just turn the screen off, press the %s button.",
                 power, sleep);
    } else {
        /* No button turns the screen off (the 1.85C's BOOT talks). */
        snprintf(text, sizeof(text), "Press the %s button to turn it back on.", power);
    }
    note(list, text);
}

/* ---------- Update ---------- */

static void on_update_check(lv_event_t *e)
{
    (void)e;
    /* The row and the note both follow the check from here: the tick reads
     * Link's status line, which is also where the failure text lands. */
    muse_link_ota_check();
    muse_settings_ui_tick(true);
}

static void build_update_page(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_update = page(tile, "UPDATE", true, &list);
    s_update_status = note(list, "");
    s_update_running = info_row(list, "On this device");
    s_update_latest = info_row(list, "Latest release");
    button(list, LV_SYMBOL_DOWNLOAD "  Check for updates", MUSE_THEME_ACCENT, on_update_check, NULL);
    note(list, "Reads the latest GitHub release and installs it if it is newer. Wi-Fi must be on; Muse restarts by "
               "itself when the update is done. Settings, pairing and saved networks survive.");
}

static void tick_update(void)
{
    char buf[96];
    set_text(s_update_running, esp_app_get_description()->version);
    muse_link_ota_status(buf, sizeof(buf));
    set_text(s_update_status, buf);
    /* Split the same line: "Installing 1.1 42%" -> latest stays readable. */
    const char *sp = strchr(buf, ' ');
    if (sp && strncmp(buf, "latest", 6) == 0) {
        set_text(s_update_latest, sp + 1);
    } else if (sp && strncmp(buf, "Installing", 10) == 0) {
        set_text(s_update_latest, sp + 1);
    } else {
        set_text(s_update_latest, "-");
    }
}

/* ---------- Home ---------- */

static const page_t WIFI = { &s_wifi, build_wifi_page };
static const page_t HATCH = { &s_hatch, build_hatch_page };
static const page_t SPEECH = { &s_speech, build_speech_page };
static const page_t BLE = { &s_ble, build_ble_page };
static const page_t SOUND = { &s_sound, build_sound_page };
static const page_t SLEEP = { &s_sleep, build_sleep_page };
static const page_t CLOCK = { &s_clock, build_clock_page };
static const page_t BATTERY = { &s_battery, build_battery_page };
static const page_t POWER = { &s_power, build_power_page };
static const page_t UPDATE = { &s_update, build_update_page };

#if CONFIG_MUSE_VIDEO
/* Phone camera: the video view, which asks the phone for a stream. */
static void on_camera(lv_event_t *e)
{
    (void)e;
    muse_video_open();
}
#endif

static void build_home(lv_obj_t *tile)
{
    lv_obj_t *list;
    s_home = page(tile, "SETTINGS", false, &list);
    /* Clock first: it is the row the user reaches for most (2026-11-19,
     * then the Alarm row; the Clock page took the alarm in 2026-12-02). */
    row(list, LV_SYMBOL_BELL, "Time", &s_home_clock, on_nav, (void *)&CLOCK);
    /* The value reads "工作日闹钟7:30", wider than the 130 px default. */
    lv_obj_set_style_max_width(s_home_clock, 168, 0);
    row(list, LV_SYMBOL_WIFI, "Wi-Fi", &s_home_wifi, on_nav, (void *)&WIFI);
    row(list, LV_SYMBOL_HOME, "Muse", &s_home_hatch, on_nav, (void *)&HATCH);
    row(list, LV_SYMBOL_AUDIO, "Voice", &s_home_speech, on_nav, (void *)&SPEECH);
    row(list, LV_SYMBOL_BLUETOOTH, "Bluetooth", &s_home_ble, on_nav, (void *)&BLE);
    row(list, LV_SYMBOL_VOLUME_MAX, "Sound", &s_home_sound, on_nav, (void *)&SOUND);
    row(list, LV_SYMBOL_EYE_CLOSE, "Sleep", &s_home_sleep, on_nav, (void *)&SLEEP);
    row(list, LV_SYMBOL_BATTERY_FULL, "Battery", &s_home_battery, on_nav, (void *)&BATTERY);
    /* Only when Link registered an updater (see muse_link.h): other boards and
     * builds without OTA keep the plain list. */
    if (muse_link_ota_ready()) {
        row(list, LV_SYMBOL_DOWNLOAD, "Update", &s_home_update, on_nav, (void *)&UPDATE);
    }
#if CONFIG_MUSE_VIDEO
    if (muse_video_supported()) {
        row(list, LV_SYMBOL_VIDEO, "Phone camera", &s_home_camera, on_camera, NULL);
    }
#endif
    if (muse_board->power_off) {
        row(list, LV_SYMBOL_POWER, "Power off", NULL, on_nav, (void *)&POWER);
    }
    s_about = note(list, "");
}

/* The Clock row's value: the alarm in words (user decision 2026-12-05).
 * One-at-a-time masks read "一次"/"工作日"/"周末"/"每日"; a mask the four
 * buttons never made reads "自定义". */
static const char *clock_row_alarm_text(void)
{
    static char buf[28];
    if (!muse_settings_alarm_on()) {
        snprintf(buf, sizeof(buf), "无闹钟");
        return buf;
    }
    const int days = muse_settings_alarm_days();
    const char *when = days == 0x7F   ? "每日"
                       : days == 0x3E ? "工作日"
                       : days == 0x41 ? "周末"
                       : days == 0    ? "一次"
                                      : "自定义";
    snprintf(buf, sizeof(buf), "%s闹钟%d:%02d", when,
             muse_settings_alarm_hour(), muse_settings_alarm_min());
    return buf;
}

static void tick_home(void)
{
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    static const char *const WIFI_VALUES[] = { "Off", "Not set", "Joining", "", "Failed", "Not nearby" };
    set_text(s_home_wifi, w.state == MUSE_WIFI_CONNECTED ? w.ssid : WIFI_VALUES[w.state]);

    muse_hatch_status_t h;
    muse_hatch_status(&h);
    set_text(s_home_hatch, muse_hatch_state_name(h.state));

    /* Not "does a URL exist" - that read "Connected" for a host whose domain
     * had been suspended. Only a probe that came back with audio says so. */
    {
        muse_speech_status_t st;
        muse_speech_status(&st);
        set_text(s_home_speech, muse_speech_state_name(st.state));
    }

    muse_ble_status_t b;
    muse_ble_status(&b);
    set_text(s_home_ble, b.state == MUSE_BLE_OFF ? "Off" : (b.state == MUSE_BLE_CONNECTED ? "Connected" : "On"));

    if (!muse_board->audio_init) {
        set_text(s_home_sound, muse_board->mic_init ? "Mic only" : "No audio");
    } else if (muse_settings_speaker_on()) {
        set_val(s_home_sound, "Vol %d%%", muse_settings_volume());
    } else {
        set_text(s_home_sound, "Muted");
    }
    set_text(s_home_sleep, sleep_name(muse_settings_sleep_s()));
    {
        /* The Clock row summarises the alarm (user decision 2026-12-05):
         * "无闹钟" / "每日闹钟7:00" / "工作日闹钟7:30". The time itself
         * lives on the Clock page's dial. */
        set_text(s_home_clock, clock_row_alarm_text());
    }

    muse_power_t p = muse_state_power();
    char buf[96];
    if (p.battery_pct < 0) {
        strlcpy(buf, "USB", sizeof(buf));
    } else {
        snprintf(buf, sizeof(buf), "%s%d%%", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct);
    }
    set_text(s_home_battery, buf);
#if CONFIG_MUSE_VIDEO
    if (s_home_camera) {
        set_text(s_home_camera, muse_video_has_client() ? "Ready" : "No phone");
    }
#endif

    snprintf(buf, sizeof(buf), "Muse %s  -  %s", esp_app_get_description()->version,
             w.state == MUSE_WIFI_CONNECTED ? w.ip : "offline");
    set_text(s_about, buf);

    if (s_home_update) {
        char ota[64];
        muse_link_ota_status(ota, sizeof(ota));
        set_text(s_home_update, ota);
    }
}

/* ---------- public ---------- */

void muse_settings_ui_build(lv_obj_t *tile)
{
    if (muse_board->round && muse_board->height < 466) {
        s_text_scale = muse_board->height;
    }
    s_tile = tile;
    build_home(tile);
    show(s_home);
}

void muse_settings_ui_tick(bool visible)
{
    /* BOOT is the Clock page's back key only while that page is the one on
     * screen (see muse_input_ui_back_key); refreshed every tick, so a swipe
     * to another tile turns it off at once. */
    muse_input_ui_back_key(visible && s_current == s_clock);
    static bool was_visible;
    if (visible != was_visible) {
        was_visible = visible;
        /* Only listen to the mic while the Sound page is actually on screen. */
        muse_voice_set_monitor(visible && s_current == s_sound && !muse_board->epaper);
    }
    if (!visible) {
        return;
    }
    if (s_current == s_home) {
        tick_home();
    } else if (s_current == s_wifi) {
        tick_wifi();
    } else if (s_current == s_hatch) {
        tick_hatch();
    } else if (s_current == s_speech) {
        tick_speech();
    } else if (s_current == s_ble) {
        tick_ble();
    } else if (s_current == s_sound) {
        tick_sound();
    } else if (s_current == s_sleep) {
        tick_sleep();
    } else if (s_current == s_clock) {
        muse_clock_ui_tick();
    } else if (s_current == s_battery) {
        tick_battery();
    } else if (s_current == s_update) {
        tick_update();
    }
}

bool muse_settings_ui_in_subpage(void)
{
    return s_current != s_home;
}
