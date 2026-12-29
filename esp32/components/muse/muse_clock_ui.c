/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_clock_ui.c -- the Clock page (see muse_clock_ui.h).
 *
 * Navigation: the Clock home page is a 2x2 grid of 140x95 cards;
 * each opens a second-level page that is a child of the home page
 * and is dropped when the user leaves it, so every open is a fresh
 * build (the stopwatch reset rule and the countdown roller both
 * rely on that).
 * Back is the top-left "<" or a right swipe, the same as the alarm
 * roller page; the Clock home page's own back returns to Settings.
 *
 * Geometry: the mockups are drawn for the 360x360 round screen, so
 * every y there is written as an offset from the screen centre here
 * (cy() - 100 for the first row, cy() - 76 for the big time, and so
 * on). On the 185b that reproduces the mockup pixel for pixel; on
 * any other size the page stays centred instead of drifting.
 *
 * The dial is plain LVGL objects: a round CARD face, sixty tick
 * lines (every fifth one longer), twelve numeral labels, and three
 * hand lines whose points live in static arrays -- lv_line_set_points()
 * keeps the pointer, so the arrays must outlive the lines. The
 * hands are redrawn only when the second changes.
 *
 * The stopwatch's big time is two labels in a flex row: "MM:SS" in
 * the 48 px clock font and ".t" in Montserrat 28, bottom-aligned.
 * The clock font has no decimal point (its range is 0-9 and ':'),
 * so the tenth rides in the smaller font, nudged up 5 px to sit on
 * the same baseline (48 px: ascent 47, descent 13; 28 px: ascent
 * 28, descent 8).
 *
 * The tick never pokes the sleep timer: the stopwatch display only
 * refreshes while awake, and the countdown's target lives in the
 * RTC chip, so the screen still goes dark on schedule and the
 * countdown still wakes the device when it fires.
 */
#include "muse_clock_ui.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_timer.h"
#include "muse_alarm_ui.h"
#include "muse_board.h"
#include "muse_clock_art.h"
#include "muse_font.h"
#include "muse_input.h"
#include "muse_rtc.h"
#include "muse_settings.h"
#include "muse_stopwatch.h"
#include "muse_theme.h"
#include "muse_widgets.h"

LV_FONT_DECLARE(muse_font_clock_48);

/* ------------------------------------------------------------------ */
/* Geometry: mockup coordinates as offsets from the screen centre.    */
/* ------------------------------------------------------------------ */

static int clock_w(void)
{
    return muse_board->width;
}
static int clock_h(void)
{
    return muse_board->height;
}
static int clock_cx(void)
{
    return clock_w() / 2;
}
static int clock_cy(void)
{
    return clock_h() / 2;
}
/* One row width for every second-level page (2026-12-05 redesign):
 * 320 px wide, 56 px tall, 16 px radius. The home page uses the 2x2 grid
 * below instead. */
static int clock_row_w(void)
{
    return 320;
}
static int clock_row_x(void)
{
    return 20;
}

/* The home page's 2x2 grid: the interaction page's own card geometry
 * (140x95, radius 18, icon on top, title under it). The far corners sit
 * 176 px from the centre, inside the round panel's 180 px radius -- the
 * first 150x124 attempt put them at 225 px and the panel cropped them
 * (user report 2026-12-05, photo). */
#define CLOCK_GRID_W 140
#define CLOCK_GRID_H 95
#define CLOCK_GRID_ICON 56 /* UI unify 2026-12-29: was 52, now matches the interact/learn grids */
#define CLOCK_GRID_RADIUS 18
static int clock_grid_x(int i)
{
    return (i % 2) ? 185 : 35;
}
static int clock_grid_y(int i)
{
    return (i / 2) ? 185 : 80;
}
static int clock_title_y(void)
{
    /* Same line as the back arrow, the Settings subpages' own y (44), not
     * jammed against the top edge (user, 2026-12-05: look at Wi-Fi / Muse). */
    return 44;
}

static void set_text_if_changed(lv_obj_t *label, const char *text)
{
    if (label == NULL || text == NULL) {
        return;
    }
    const char *cur = lv_label_get_text(label);
    if (cur == NULL || strcmp(cur, text) != 0) {
        lv_label_set_text(label, text);
    }
}

/* A home-grid card, the interaction page's own shape: 140x95, radius 18,
 * icon on top, title under it. */
static lv_obj_t *clock_grid_card(lv_obj_t *page, int i, const char *text,
                                 lv_event_cb_t cb)
{
    lv_obj_t *card = muse_card(page, CLOCK_GRID_W, CLOCK_GRID_H,
                               CLOCK_GRID_RADIUS);
    lv_obj_set_pos(card, clock_grid_x(i), clock_grid_y(i));
    lv_obj_t *icon = lv_image_create(card);
    lv_image_set_src(icon, MUSE_CLOCK_ART[i]);
    /* The masters are 96 px A8 masks; draw them at 56 px. The object size
     * must be set too: a scaled image keeps its source bounds otherwise,
     * so the icon drifts off-centre (user report 2026-12-05). */
    lv_image_set_scale(icon, (uint32_t)(256 * CLOCK_GRID_ICON / 96));
    lv_obj_set_size(icon, CLOCK_GRID_ICON, CLOCK_GRID_ICON);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_image_recolor(icon,
                                   lv_color_hex(MUSE_CLOCK_ART_COLOR[i]), 0);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *label = lv_label_create(card);
    lv_obj_set_style_text_font(label, muse_font_cjk(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(MUSE_THEME_TEXT), 0);
    lv_label_set_text(label, text);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 64);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, cb, LV_EVENT_CLICKED, NULL);
    muse_card_entrance(card, (uint32_t)i * 60);
    return card;
}

/* A button with its own background colour. A CARD button keeps the
 * shared pressed state; a coloured one keeps its colour when pressed,
 * so a pressed green button does not flash CARD. */
static lv_obj_t *clock_button(lv_obj_t *page, int x, int y, int w, int h,
                              uint32_t bg, const char *text,
                              uint32_t text_color, lv_event_cb_t cb,
                              lv_obj_t **label_out)
{
    lv_obj_t *btn = muse_card(page, w, h, 14);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
    if (bg != MUSE_THEME_CARD) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(bg), LV_STATE_PRESSED);
    }
    lv_obj_t *label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, muse_font_cjk(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(text_color), 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    }
    if (label_out != NULL) {
        *label_out = label;
    }
    return btn;
}

/* The button's background in both states: a CARD button keeps the
 * shared pressed colour, a coloured one keeps its colour when
 * pressed, so a greyed-out Start never flashes green under a finger. */
static void clock_button_look(lv_obj_t *btn, uint32_t bg)
{
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(
        btn,
        lv_color_hex(bg == MUSE_THEME_CARD ? MUSE_THEME_CARD_PRESSED : bg),
        LV_STATE_PRESSED);
}

/* ------------------------------------------------------------------ */
/* Page state.                                                        */
/* ------------------------------------------------------------------ */

static lv_obj_t *s_clock;        /* the home page, owned by Settings */
static lv_obj_t *s_home_rows;    /* the home page's own contents (back, title, four rows) */
static lv_obj_t *s_current;      /* the page currently shown */
static lv_obj_t *s_dial;         /* the analogue dial page */
static lv_obj_t *s_alarm;        /* the alarm page */
static lv_obj_t *s_alarm_time;   /* the alarm roller picker */
static lv_obj_t *s_cd_set;       /* the countdown page (its own 48 px time) */
static lv_obj_t *s_cd_wheels;    /* the countdown wheel page (third level) */
static lv_obj_t *s_cd_big;       /* the 48 px duration on the countdown page */
static lv_obj_t *s_cd_run;       /* the countdown run page */
static lv_obj_t *s_stopwatch;    /* the stopwatch page */
static lv_obj_t *s_cd_min_roller; /* the countdown's minute wheel */
static lv_obj_t *s_cd_sec_roller; /* the countdown's second wheel */
static lv_event_cb_t s_home_back_cb;

static void show_clock(lv_obj_t *page)
{
    if (page == NULL || s_current == page) {
        return;
    }
    /* The home page itself is never hidden: every second-level page is
     * its child, and LVGL hides a hidden parent's children with it --
     * which showed up as a black screen (2026-12-05). Hide only the
     * home page's own contents. */
    if (s_current == s_clock) {
        lv_obj_add_flag(s_home_rows, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_current, LV_OBJ_FLAG_HIDDEN);
    }
    s_current = page;
    if (page == s_clock) {
        lv_obj_remove_flag(s_home_rows, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void cd_set_save(void);   /* defined below; no-ops once the rollers are gone */

/* Drop the current second-level page (if any) and return home. The
 * page is deleted asynchronously, so the pointer is cleared first:
 * a tick between here and the delete must not touch it. */
static void back_to_home(void)
{
    if (s_current == NULL || s_current == s_clock) {
        show_clock(s_clock);
        return;
    }
    lv_obj_t *page = s_current;
    if (page == s_dial) {
        s_dial = NULL;
    } else if (page == s_alarm) {
        s_alarm = NULL;
    } else if (page == s_alarm_time) {
        /* BOOT is the one exit that does not save first (the back
         * button and the swipe both save on the way out, in
         * muse_alarm_ui's on_page_back): save here too, or the
         * rollers' fresh values are lost (m-1, 2026-12-06). The
         * save no-ops once the rollers are gone, so a second exit
         * cannot write through freed objects. */
        muse_alarm_ui_time_page_save();
        s_alarm_time = NULL;
    } else if (page == s_cd_set) {
        s_cd_set = NULL;
    } else if (page == s_cd_wheels) {
        cd_set_save();
        s_cd_wheels = NULL;
        /* The rollers go with the page: clear them, or a later save
         * would write through freed objects. */
        s_cd_min_roller = NULL;
        s_cd_sec_roller = NULL;
    } else if (page == s_cd_run) {
        s_cd_run = NULL;
    } else if (page == s_stopwatch) {
        s_stopwatch = NULL;
    }
    s_current = s_clock;
    lv_obj_delete_async(page);
    lv_obj_remove_flag(s_home_rows, LV_OBJ_FLAG_HIDDEN);
}

/* The roller pointers are cleared with the page that owns them (see
 * back_to_home). */
static void on_page_gesture(lv_event_t *e)
{
    /* The countdown's wheel page scrolls vertically; a gesture raised while
     * sliding a wheel must not leave the page (user, 2026-12-05: scrolling
     * the wheels jumped back to the grid). */
    if (lv_event_get_current_target(e) == s_cd_wheels) {
        return;
    }
    const lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_RIGHT) {
        lv_event_cb_t cb = (lv_event_cb_t)lv_event_get_user_data(e);
        if (cb != NULL) {
            cb(e);
        }
    }
}

static void add_back_gesture(lv_obj_t *page, lv_event_cb_t back_cb)
{
    lv_obj_add_event_cb(page, on_page_gesture, LV_EVENT_GESTURE,
                        (void *)back_cb);
}

/* A long press anywhere on a page = back (the pages carry no arrow). */
static void on_page_long_press(lv_event_t *e)
{
    /* A wheel page must not be left by a long press: a wheel that reached
     * its end keeps the finger down and still fires LONG_PRESSED, so every
     * scroll looked like a back gesture (user, 2026-12-05: "scrolling the
     * countdown wheels returns on its own"). Gesture recognition is off in
     * this build, so this long press is the only non-button way out. */
    if (lv_event_get_current_target(e) == s_cd_wheels) {
        return;
    }
    lv_event_cb_t cb = (lv_event_cb_t)lv_event_get_user_data(e);
    if (cb != NULL) {
        cb(e);
    }
}

/* Let a press on any child reach the page: without the bubble flag a long
 * press that starts on a card or a button is consumed there and the page
 * never sees it. Called once per page, after its contents are built. */
static void page_bubble(lv_obj_t *page)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(page); i++) {
        lv_obj_t *c = lv_obj_get_child(page, i);
        lv_obj_add_flag(c, LV_OBJ_FLAG_EVENT_BUBBLE);
        page_bubble(c);
    }
}

static lv_obj_t *clock_page(lv_obj_t *parent, const char *title,
                            lv_event_cb_t back_cb)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, clock_w(), clock_h());
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);
    /* Back arrow as everywhere else in Settings; a long press, BOOT and a
     * right swipe leave the page too (2026-12-05). The title is the
     * project's own subpage title, so the Clock pages match every other
     * page. The full-bleed pages (dial, countdown run) use
     * clock_page_bare() instead. */
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    muse_page_title(page, title, clock_title_y());
    muse_back_button(page, back_cb);
    add_back_gesture(page, back_cb);
    lv_obj_add_event_cb(page, on_page_long_press, LV_EVENT_LONG_PRESSED,
                        (void *)back_cb);
    return page;
}

/* A second-level page with no title and no controls of its own: the dial
 * and the countdown run page are full-bleed. Same back rules (long press,
 * BOOT, right swipe). */
static lv_obj_t *clock_page_bare(lv_obj_t *parent, lv_event_cb_t back_cb)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, clock_w(), clock_h());
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    add_back_gesture(page, back_cb);
    lv_obj_add_event_cb(page, on_page_long_press, LV_EVENT_LONG_PRESSED,
                        (void *)back_cb);
    return page;
}

/* ------------------------------------------------------------------ */
/* The Clock home page: four rows.                                    */
/* ------------------------------------------------------------------ */

static void open_dial(void);
static void open_alarm(void);
static void open_cd_set(void);
static void open_cd_wheels(void);
static void on_cd_open_wheels(lv_event_t *e);
static void open_cd_run(void);
static void open_stopwatch(void);
static void on_picker_back(lv_event_t *e);
static void on_cd_start(lv_event_t *e);
static void on_cd_reset(lv_event_t *e);

static void on_home_dial(lv_event_t *e)
{
    (void)e;
    open_dial();
}
static void on_home_alarm(lv_event_t *e)
{
    (void)e;
    open_alarm();
}
static void on_home_countdown(lv_event_t *e)
{
    (void)e;
    /* A running or paused countdown opens on the run page, so the
     * user never has to guess where it went; otherwise the roller. */
    const muse_countdown_state_t st = muse_input_countdown_state();
    if (st == MUSE_COUNTDOWN_RUNNING || st == MUSE_COUNTDOWN_PAUSED) {
        open_cd_run();
    } else {
        open_cd_set();
    }
}
static void on_home_stopwatch(lv_event_t *e)
{
    (void)e;
    open_stopwatch();
}

static void clock_home_back(void)
{
    back_to_home();
    if (s_home_back_cb != NULL) {
        s_home_back_cb(NULL);
    }
}

static void on_home_back(lv_event_t *e)
{
    (void)e;
    clock_home_back();
}

lv_obj_t *muse_clock_ui_build(lv_obj_t *tile, lv_event_cb_t home_back_cb)
{
    s_home_back_cb = home_back_cb;
    s_dial = NULL;
    s_alarm = NULL;
    s_alarm_time = NULL;
    s_cd_set = NULL;
    s_cd_wheels = NULL;
    s_cd_big = NULL;
    s_cd_run = NULL;
    s_stopwatch = NULL;
    s_cd_min_roller = NULL;
    s_cd_sec_roller = NULL;
    s_home_rows = NULL;

    s_clock = lv_obj_create(tile);
    lv_obj_remove_style_all(s_clock);
    lv_obj_set_size(s_clock, clock_w(), clock_h());
    lv_obj_set_scrollbar_mode(s_clock, LV_SCROLLBAR_MODE_OFF);
    /* The home page's own contents sit in their own container, so a
     * second-level page (a child of s_clock) can open without the home
     * page being hidden -- see show_clock(). */
    s_home_rows = lv_obj_create(s_clock);
    lv_obj_remove_style_all(s_home_rows);
    lv_obj_set_size(s_home_rows, clock_w(), clock_h());
    lv_obj_set_scrollbar_mode(s_home_rows, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(s_home_rows, LV_OBJ_FLAG_SCROLLABLE);
    muse_page_title(s_home_rows, "Time", clock_title_y());
    muse_back_button(s_home_rows, on_home_back);
    add_back_gesture(s_home_rows, on_home_back);
    lv_obj_add_event_cb(s_home_rows, on_page_long_press,
                        LV_EVENT_LONG_PRESSED, (void *)on_home_back);
    clock_grid_card(s_home_rows, 0, "时钟", on_home_dial);
    clock_grid_card(s_home_rows, 1, "闹钟", on_home_alarm);
    clock_grid_card(s_home_rows, 2, "倒计时", on_home_countdown);
    clock_grid_card(s_home_rows, 3, "秒表", on_home_stopwatch);
    page_bubble(s_home_rows);
    s_current = s_clock;
    return s_clock;
}

/* ------------------------------------------------------------------ */
/* The dial page: an analogue clock.                                  */
/* ------------------------------------------------------------------ */

/* The face sits 5 px below centre so the date line has room under it
 * without pushing the face off the top. */
static int dial_cx(void)
{
    return clock_cx();
}
static int dial_cy(void)
{
    return clock_cy();
}
static int dial_r(void)
{
    /* Full bleed (user decision 2026-12-05): the face fills the panel with
     * a 12 px margin -- no title, no back arrow, no date line. */
    const int m = clock_w() < clock_h() ? clock_w() : clock_h();
    return m / 2 - 12;
}

static lv_obj_t *s_dial_hands[3]; /* hour, minute, second */
static lv_point_precise_t s_dial_hand_pts[3][2];
static lv_obj_t *s_dial_dot;
static lv_obj_t *s_dial_date;
static lv_point_precise_t s_dial_tick_pts[60][2];
static int s_dial_last_sec = -1;
static int s_dial_last_yday = -1;

/* One hand: from `from` px off the pin (negative = a tail behind it) out to
 * `len` px. The Muse demo's own proportions (clock.html): thick hour and
 * minute hands with rounded caps, a thin second hand with a short tail. */
static void dial_set_hand(int idx, double angle_deg, int from, int len)
{
    const double rad = angle_deg * 3.14159265358979323846 / 180.0;
    s_dial_hand_pts[idx][0].x = (float)(dial_cx() + from * sin(rad));
    s_dial_hand_pts[idx][0].y = (float)(dial_cy() - from * cos(rad));
    s_dial_hand_pts[idx][1].x = (float)(dial_cx() + len * sin(rad));
    s_dial_hand_pts[idx][1].y = (float)(dial_cy() - len * cos(rad));
    lv_line_set_points(s_dial_hands[idx], s_dial_hand_pts[idx], 2);
}

static void dial_refresh(void)
{
    if (s_dial == NULL) {
        return;
    }
    time_t now;
    if (!muse_rtc_now(&now)) {
        /* No time yet: the hands stay hidden and the centre says so,
         * instead of a dial stuck at 12:00. */
        for (int i = 0; i < 3; i++) {
            lv_obj_add_flag(s_dial_hands[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(s_dial_dot, LV_OBJ_FLAG_HIDDEN);
        set_text_if_changed(s_dial_date, "时间未同步");
        s_dial_last_sec = -1;
        s_dial_last_yday = -1;
        return;
    }
    struct tm lt;
    localtime_r(&now, &lt);
    if (lt.tm_sec == s_dial_last_sec && lt.tm_yday == s_dial_last_yday) {
        return;
    }
    s_dial_last_sec = lt.tm_sec;
    s_dial_last_yday = lt.tm_yday;
    set_text_if_changed(s_dial_date, "");
    for (int i = 0; i < 3; i++) {
        lv_obj_remove_flag(s_dial_hands[i], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(s_dial_dot, LV_OBJ_FLAG_HIDDEN);
    const int r = dial_r();
    /* The minute hand moves with the seconds, so it glides instead of
     * jumping once a minute; the hour hand moves with the minutes. */
    dial_set_hand(0, ((lt.tm_hour % 12) + lt.tm_min / 60.0) * 30.0, 10,
                  (int)(r * 0.42));
    dial_set_hand(1, (lt.tm_min + lt.tm_sec / 60.0) * 6.0, 8, (int)(r * 0.60));
    /* The second hand stops well inside the numerals (0.78R) and carries
     * the demo's short tail: at 0.70R its tip grazed the digits. */
    dial_set_hand(2, lt.tm_sec * 6.0, (int)(-r * 0.14), (int)(r * 0.66));
}

static void on_dial_back(lv_event_t *e)
{
    (void)e;
    back_to_home();
}

static void open_dial(void)
{
    if (s_dial == NULL) {
        const int r = dial_r();
        s_dial = clock_page_bare(s_clock, on_dial_back);
        /* The face: a round CARD disc. */
        lv_obj_t *face = lv_obj_create(s_dial);
        lv_obj_remove_style_all(face);
        lv_obj_set_size(face, 2 * r, 2 * r);
        lv_obj_set_style_bg_color(face, lv_color_hex(MUSE_THEME_CARD), 0);
        lv_obj_set_style_radius(face, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_pos(face, dial_cx() - r, dial_cy() - r);
        lv_obj_remove_flag(face, LV_OBJ_FLAG_CLICKABLE);
        /* Sixty ticks, the Muse demo's own dial: a long white tick on every
         * fifth minute, a short dim one in between (user, 2026-12-05: keep
         * the small ticks). Points are in page coordinates, the same as the
         * snake and tracing lines. */
        for (int i = 0; i < 60; i++) {
            const bool big = i % 5 == 0;
            const double rad = i * 6.0 * 3.14159265358979323846 / 180.0;
            const double inner = big ? 0.88 : 0.93;
            s_dial_tick_pts[i][0].x = (float)(dial_cx() + r * inner * sin(rad));
            s_dial_tick_pts[i][0].y = (float)(dial_cy() - r * inner * cos(rad));
            s_dial_tick_pts[i][1].x = (float)(dial_cx() + r * 0.97 * sin(rad));
            s_dial_tick_pts[i][1].y = (float)(dial_cy() - r * 0.97 * cos(rad));
            lv_obj_t *tick = lv_line_create(s_dial);
            lv_line_set_points(tick, s_dial_tick_pts[i], 2);
            lv_obj_set_style_line_width(tick, big ? 4 : 2, 0);
            lv_obj_set_style_line_color(
                tick, lv_color_hex(big ? MUSE_THEME_TEXT : MUSE_THEME_DIM), 0);
            lv_obj_remove_flag(tick, LV_OBJ_FLAG_CLICKABLE);
        }
        /* Numerals 1-12 at 0.78R (the hands stop inside them). */
        for (int i = 0; i < 12; i++) {
            const int n = i == 0 ? 12 : i;
            const double rad = i * 30.0 * 3.14159265358979323846 / 180.0;
            char buf[4];
            snprintf(buf, sizeof(buf), "%d", n);
            lv_obj_t *num = lv_label_create(s_dial);
            lv_obj_set_style_text_font(num, &lv_font_montserrat_16, 0);
            lv_obj_set_style_text_color(num, lv_color_hex(MUSE_THEME_TEXT),
                                        0);
            lv_label_set_text(num, buf);
            lv_obj_align(num, LV_ALIGN_CENTER,
                         (int)(dial_cx() + r * 0.78 * sin(rad)) - clock_cx(),
                         (int)(dial_cy() - r * 0.78 * cos(rad)) - clock_cy());
            lv_obj_remove_flag(num, LV_OBJ_FLAG_CLICKABLE);
        }
        /* The hands: the demo's proportions (hour 12 px, minute 7 px, a thin
         * second hand with a tail). */
        static const uint32_t HAND_COLOR[3] = {MUSE_THEME_TEXT, MUSE_THEME_TEXT,
                                               MUSE_THEME_ACCENT};
        static const int HAND_WIDTH[3] = {12, 7, 3};
        for (int i = 0; i < 3; i++) {
            s_dial_hands[i] = lv_line_create(s_dial);
            lv_line_set_points(s_dial_hands[i], s_dial_hand_pts[i], 2);
            lv_obj_set_style_line_width(s_dial_hands[i], HAND_WIDTH[i], 0);
            lv_obj_set_style_line_color(s_dial_hands[i],
                                        lv_color_hex(HAND_COLOR[i]), 0);
            lv_obj_set_style_line_rounded(s_dial_hands[i], true, 0);
            lv_obj_remove_flag(s_dial_hands[i], LV_OBJ_FLAG_CLICKABLE);
        }
        /* The pin: a face-coloured hub drawn over the hands' roots, the
         * ACCENT dot on top of it. */
        lv_obj_t *hub = lv_obj_create(s_dial);
        lv_obj_remove_style_all(hub);
        lv_obj_set_size(hub, 22, 22);
        lv_obj_set_style_bg_color(hub, lv_color_hex(MUSE_THEME_CARD), 0);
        lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_pos(hub, dial_cx() - 11, dial_cy() - 11);
        lv_obj_remove_flag(hub, LV_OBJ_FLAG_CLICKABLE);
        s_dial_dot = lv_obj_create(s_dial);
        lv_obj_remove_style_all(s_dial_dot);
        lv_obj_set_size(s_dial_dot, 8, 8);
        lv_obj_set_style_bg_color(s_dial_dot, lv_color_hex(MUSE_THEME_ACCENT),
                                  0);
        lv_obj_set_style_radius(s_dial_dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_pos(s_dial_dot, dial_cx() - 4, dial_cy() - 4);
        lv_obj_remove_flag(s_dial_dot, LV_OBJ_FLAG_CLICKABLE);
        s_dial_date = lv_label_create(s_dial);
        lv_obj_set_style_text_font(s_dial_date, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(s_dial_date,
                                    lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(s_dial_date, "");
        /* No date line any more (full-bleed face, 2026-12-05): this label
         * only ever says "时间未同步", centred under the pin. */
        lv_obj_align(s_dial_date, LV_ALIGN_CENTER, 0, 44);
        lv_obj_remove_flag(s_dial_date, LV_OBJ_FLAG_CLICKABLE);
        s_dial_last_sec = -1;
        s_dial_last_yday = -1;
    }
    page_bubble(s_dial);
    show_clock(s_dial);
    dial_refresh();
}

/* ------------------------------------------------------------------ */
/* The alarm page: the old Settings alarm page, moved here.           */
/* ------------------------------------------------------------------ */

/* Repeat masks, in the order a tap cycles them (the old Settings
 * order): Once, Every day, Workdays, Weekends. The labels are Chinese
 * here -- the old page used English, the mockup uses Chinese. */
static const uint8_t ALARM_DAY_MASKS[4] = {0x00, 0x7F, 0x3E, 0x41};

static lv_obj_t *s_alarm_sw;
static lv_obj_t *s_alarm_big;      /* the 48 px time, tap for the wheels */
static lv_obj_t *s_alarm_days_value;
static lv_obj_t *s_alarm_hint;

static void alarm_refresh(void)
{
    if (s_alarm == NULL) {
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%02u:%02u", muse_settings_alarm_hour(),
             muse_settings_alarm_min());
    set_text_if_changed(s_alarm_big, buf);
    set_text_if_changed(s_alarm_days_value,
                        muse_alarm_ui_days_cn(muse_settings_alarm_days()));
    /* The switch follows the setting, whichever side changed it. */
    lv_obj_set_state(s_alarm_sw, LV_STATE_CHECKED, muse_settings_alarm_on());
    set_text_if_changed(s_alarm_hint,
                        muse_input_alarm_ringing()
                            ? "正在响铃，按任意键停止"
                            : "点时间进入滚轮页");
}

static void on_alarm_sw(lv_event_t *e)
{
    muse_settings_set_alarm_on(lv_obj_has_state(lv_event_get_target(e),
                                                LV_STATE_CHECKED));
    alarm_refresh();
}

static void on_alarm_time(lv_event_t *e)
{
    (void)e;
    if (s_alarm_time == NULL) {
        s_alarm_time = muse_alarm_ui_build_time_page(s_clock, on_picker_back);
    }
    show_clock(s_alarm_time);
}

static void on_picker_back(lv_event_t *e)
{
    (void)e;
    show_clock(s_alarm);
    lv_obj_delete_async(s_alarm_time);
    s_alarm_time = NULL;
}

static int tap_direction(lv_event_t *e)
{
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target(e), &a);
    return p.x > (a.x1 + a.x2) / 2 ? 1 : -1;
}

static void on_alarm_days(lv_event_t *e)
{
    const uint8_t cur = muse_settings_alarm_days();
    int idx = -1;
    for (int i = 0; i < 4; i++) {
        if (ALARM_DAY_MASKS[i] == cur) {
            idx = i;
            break;
        }
    }
    /* A mask the four buttons never made (a custom mask) steps to the
     * first entry rather than pretending to be one of them, so the row
     * always ends up on something it can show. */
    idx = idx < 0 ? 0 : (idx + tap_direction(e) + 4) % 4;
    muse_settings_set_alarm_days(ALARM_DAY_MASKS[idx]);
    alarm_refresh();
}

static void on_alarm_back(lv_event_t *e)
{
    (void)e;
    back_to_home();
}

static void open_alarm(void)
{
    if (s_alarm == NULL) {
        s_alarm = clock_page(s_clock, "闹钟", on_alarm_back);
        /* The time is the page's focal point (2026-12-05 redesign): 48 px
         * digits you tap for the wheels, then two rows -- on/off and repeat
         * -- the same shape as the other Clock pages. */
        s_alarm_big = lv_label_create(s_alarm);
        lv_obj_set_style_text_font(s_alarm_big, &muse_font_clock_48, 0);
        lv_obj_set_style_text_color(s_alarm_big,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
        lv_label_set_text(s_alarm_big, "");
        lv_obj_align(s_alarm_big, LV_ALIGN_TOP_MID, 0, 84);
        lv_obj_add_flag(s_alarm_big, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(s_alarm_big, 16);
        lv_obj_add_event_cb(s_alarm_big, on_alarm_time, LV_EVENT_CLICKED,
                            NULL);
        /* Row 1: the on/off switch. */
        lv_obj_t *sw_row = muse_card(s_alarm, clock_row_w(), 56, 16);
        lv_obj_set_pos(sw_row, clock_row_x(), 156);
        lv_obj_set_flex_flow(sw_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(sw_row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(sw_row, 16, 0);
        lv_obj_t *sw_label = lv_label_create(sw_row);
        lv_obj_set_style_text_font(sw_label, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(sw_label, lv_color_hex(MUSE_THEME_TEXT),
                                    0);
        lv_label_set_text(sw_label, "启用");
        lv_obj_set_flex_grow(sw_label, 1);
        s_alarm_sw = lv_switch_create(sw_row);
        lv_obj_set_size(s_alarm_sw, 60, 32);
        lv_obj_set_style_bg_color(s_alarm_sw,
                                  lv_color_hex(MUSE_THEME_DOT_OFF), 0);
        lv_obj_set_style_bg_color(s_alarm_sw,
                                  lv_color_hex(MUSE_THEME_ACCENT),
                                  LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_event_cb(s_alarm_sw, on_alarm_sw, LV_EVENT_VALUE_CHANGED,
                            NULL);
        /* Row 2: the repeat rule (tap left half = previous, right = next). */
        lv_obj_t *days_row = muse_card(s_alarm, clock_row_w(), 56, 16);
        lv_obj_set_pos(days_row, clock_row_x(), 224);
        lv_obj_set_flex_flow(days_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(days_row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(days_row, 16, 0);
        lv_obj_set_style_pad_column(days_row, 12, 0);
        lv_obj_t *days_label = lv_label_create(days_row);
        lv_obj_set_style_text_font(days_label, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(days_label,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
        lv_label_set_text(days_label, "重复");
        lv_obj_set_flex_grow(days_label, 1);
        s_alarm_days_value = lv_label_create(days_row);
        lv_obj_set_style_text_font(s_alarm_days_value, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(s_alarm_days_value,
                                    lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(s_alarm_days_value, "");
        lv_obj_add_event_cb(days_row, on_alarm_days, LV_EVENT_CLICKED, NULL);
        s_alarm_hint = lv_label_create(s_alarm);
        lv_obj_set_style_text_font(s_alarm_hint, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(s_alarm_hint,
                                    lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(s_alarm_hint, "");
        lv_obj_align(s_alarm_hint, LV_ALIGN_TOP_MID, 0, clock_cy() + 112);
        lv_obj_t *hint2 = lv_label_create(s_alarm);
        lv_obj_set_style_text_font(hint2, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(hint2, lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(hint2, "熄屏后到时唤醒响铃");
        lv_obj_align(hint2, LV_ALIGN_TOP_MID, 0, clock_cy() + 130);
    }
    page_bubble(s_alarm);
    show_clock(s_alarm);
    alarm_refresh();
}

/* ------------------------------------------------------------------ */
/* The countdown pages.                                               */
/* ------------------------------------------------------------------ */

static void cd_set_save(void)
{
    if (s_cd_min_roller == NULL || s_cd_sec_roller == NULL) {
        return;
    }
    muse_input_countdown_set_duration(
        (uint32_t)lv_roller_get_selected(s_cd_min_roller),
        (uint32_t)lv_roller_get_selected(s_cd_sec_roller));
}

/* The countdown page's big time: the duration that will run (05:00 on the
 * first open). */
static void cd_big_refresh(void)
{
    if (s_cd_set == NULL) {
        return;
    }
    char buf[8];
    muse_countdown_format_mmss(muse_input_countdown_duration_s(), buf,
                               sizeof(buf));
    set_text_if_changed(s_cd_big, buf);
}

static void on_cd_set_back(lv_event_t *e)
{
    (void)e;
    /* Leaving only saves the duration -- it never starts. */
    cd_set_save();
    back_to_home();
}

static void on_cd_open_wheels(lv_event_t *e)
{
    (void)e;
    open_cd_wheels();
}

/* Second level (2026-12-05, the alarm page's shape): the duration in 48 px
 * that opens the wheels when tapped, Start and Reset below it. The wheels
 * live one level down so sliding them can never be taken for a swipe back. */
static void open_cd_set(void)
{
    if (s_cd_set == NULL) {
        s_cd_set = clock_page(s_clock, "倒计时", on_cd_set_back);
        s_cd_big = lv_label_create(s_cd_set);
        lv_obj_set_style_text_font(s_cd_big, &muse_font_clock_48, 0);
        lv_obj_set_style_text_color(s_cd_big, lv_color_hex(MUSE_THEME_TEXT),
                                    0);
        lv_label_set_text(s_cd_big, "05:00");
        lv_obj_align(s_cd_big, LV_ALIGN_TOP_MID, 0, 130);
        lv_obj_add_flag(s_cd_big, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(s_cd_big, 16);
        lv_obj_add_event_cb(s_cd_big, on_cd_open_wheels, LV_EVENT_CLICKED,
                            NULL);
        clock_button(s_cd_set, clock_cx() - 145, 214, 140, 54,
                     MUSE_THEME_OK, "开始", 0x000000, on_cd_start, NULL);
        clock_button(s_cd_set, clock_cx() + 5, 214, 140, 54,
                     MUSE_THEME_CARD, "重置", MUSE_THEME_TEXT, on_cd_reset,
                     NULL);
        lv_obj_t *hint = lv_label_create(s_cd_set);
        lv_obj_set_style_text_font(hint, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(hint, "点时间设置时长，点开始计时");
        lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 292);
    }
    page_bubble(s_cd_set);
    show_clock(s_cd_set);
    cd_big_refresh();
}

/* Third level: the two wheels, the alarm picker's own look. Leaving saves
 * (the mockup's "saved on exit"), and the page cannot be swiped away. */
static void on_cd_wheels_back(lv_event_t *e)
{
    (void)e;
    cd_set_save();
    lv_obj_t *page = s_cd_wheels;
    s_cd_wheels = NULL;
    s_cd_min_roller = NULL;
    s_cd_sec_roller = NULL;
    if (s_cd_set != NULL) {
        show_clock(s_cd_set);
        cd_big_refresh();
    } else {
        /* The second level was already dropped (e.g. the home key ran
         * first): go home instead of showing a freed page. */
        back_to_home();
    }
    lv_obj_delete_async(page);
}

static void open_cd_wheels(void)
{
    if (s_cd_wheels == NULL) {
        const uint32_t dur = muse_input_countdown_duration_s();
        s_cd_wheels = clock_page(s_clock, "设置倒计时", on_cd_wheels_back);
        const int roller_w = clock_w() < 300 ? MUSE_ALARM_UI_ROLLER_W_SMALL
                                             : MUSE_ALARM_UI_ROLLER_W;
        /* 126 px apart (roller_w/2 + 8), the tighter spacing f684163
         * set: the two-level split (32342c4) rewrote this page with
         * the old +17 and the 144 px gap came back (m-3, 2026-12-06).
         * The alarm roller keeps its own +17 (muse_alarm_ui.c). */
        const int dx = roller_w / 2 + 8;
        s_cd_min_roller = muse_alarm_ui_make_roller(s_cd_wheels, -dx,
                                                    dur / 60, 100);
        s_cd_sec_roller = muse_alarm_ui_make_roller(s_cd_wheels, dx, dur % 60,
                                                    60);
        lv_obj_t *colon = lv_label_create(s_cd_wheels);
        lv_obj_set_style_text_font(colon, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(colon, lv_color_hex(MUSE_THEME_TEXT), 0);
        lv_label_set_text(colon, ":");
        lv_obj_align(colon, LV_ALIGN_TOP_MID, 0, clock_cy() - 14);
        lv_obj_t *hint = lv_label_create(s_cd_wheels);
        lv_obj_set_style_text_font(hint, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(hint, "滑动选择，离页保存");
        lv_obj_align(hint, LV_ALIGN_TOP_MID, 0,
                     clock_cy() + MUSE_ALARM_UI_ROLLER_H / 2 + 40);
    }
    page_bubble(s_cd_wheels);
    show_clock(s_cd_wheels);
}

/* Reset = the mockup's first-open value (05:00), saved as the duration so
 * Start right after Reset runs five minutes. */
static void on_cd_reset(lv_event_t *e)
{
    (void)e;
    const uint32_t def = MUSE_COUNTDOWN_DEFAULT_S;
    muse_input_countdown_set_duration(def / 60, def % 60);
    if (s_cd_min_roller != NULL) {
        lv_roller_set_selected(s_cd_min_roller, (uint16_t)(def / 60),
                               LV_ANIM_OFF);
    }
    if (s_cd_sec_roller != NULL) {
        lv_roller_set_selected(s_cd_sec_roller, (uint16_t)(def % 60),
                               LV_ANIM_OFF);
    }
    cd_big_refresh();
}

static void on_cd_start(lv_event_t *e)
{
    (void)e;
    cd_set_save();
    if (muse_input_countdown_start()) {
        open_cd_run();
    }
    /* A zero duration or no time yet: Start does nothing, and the
     * user stays on the roller to pick a duration. */
}

static lv_obj_t *s_cd_run_time;
static lv_obj_t *s_cd_pause_lbl;

static void cd_run_refresh_time(void)
{
    if (s_cd_run == NULL) {
        return;
    }
    char buf[8];
    muse_countdown_format_mmss(muse_input_countdown_remaining(), buf,
                               sizeof(buf));
    set_text_if_changed(s_cd_run_time, buf);
}

static void cd_run_refresh_pause(void)
{
    if (s_cd_run == NULL) {
        return;
    }
    set_text_if_changed(s_cd_pause_lbl,
                        muse_input_countdown_state() ==
                                MUSE_COUNTDOWN_PAUSED
                            ? "继续"
                            : "暂停");
}

static void on_cd_pause(lv_event_t *e)
{
    (void)e;
    const muse_countdown_state_t st = muse_input_countdown_state();
    if (st == MUSE_COUNTDOWN_RUNNING) {
        muse_input_countdown_pause();
    } else if (st == MUSE_COUNTDOWN_PAUSED) {
        muse_input_countdown_resume();
    }
    cd_run_refresh_pause();
    cd_run_refresh_time();
}

static void on_cd_cancel(lv_event_t *e)
{
    (void)e;
    muse_input_countdown_cancel();
    open_cd_set();
}

static void on_cd_run_back(lv_event_t *e)
{
    (void)e;
    /* Back, not Cancel: the countdown keeps running and the home card's
     * 倒计时 tile opens this page again (user, 2026-12-05). */
    back_to_home();
}

static void open_cd_run(void)
{
    if (s_cd_run == NULL) {
        s_cd_run = clock_page(s_clock, "倒计时", on_cd_run_back);
        /* Same title and same button row as every other page: the run page
         * used to be bare, which read as a different app (user, 2026-12-05). */
        s_cd_run_time = lv_label_create(s_cd_run);
        lv_obj_set_style_text_font(s_cd_run_time, &muse_font_clock_48, 0);
        lv_obj_set_style_text_color(s_cd_run_time,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
        lv_label_set_text(s_cd_run_time, "");
        lv_obj_align(s_cd_run_time, LV_ALIGN_TOP_MID, 0, 130);
        lv_obj_t *sub = lv_label_create(s_cd_run);
        lv_obj_set_style_text_font(sub, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(sub, "到时响铃");
        lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 288);
        clock_button(s_cd_run, clock_cx() - 145, 214, 140, 54,
                     MUSE_THEME_CARD, "暂停", MUSE_THEME_TEXT, on_cd_pause,
                     &s_cd_pause_lbl);
        clock_button(s_cd_run, clock_cx() + 5, 214, 140, 54,
                     MUSE_THEME_DANGER, "取消", 0x000000, on_cd_cancel, NULL);
    }
    page_bubble(s_cd_run);
    show_clock(s_cd_run);
    cd_run_refresh_time();
    cd_run_refresh_pause();
}

/* ------------------------------------------------------------------ */
/* The stopwatch page.                                                */
/* ------------------------------------------------------------------ */

/* The stopwatch's own state (the page pointer s_stopwatch lives above). */
static muse_stopwatch_t s_sw;
static lv_obj_t *s_sw_big;
static lv_obj_t *s_sw_tenth;
static lv_obj_t *s_sw_start_btn;
static lv_obj_t *s_sw_start_lbl;
static lv_obj_t *s_sw_pause_btn;
static lv_obj_t *s_sw_pause_lbl;
static muse_stopwatch_state_t s_sw_last_state = MUSE_STOPWATCH_IDLE;

static void sw_refresh_buttons(void)
{
    if (s_stopwatch == NULL) {
        return;
    }
    const muse_stopwatch_state_t st = muse_stopwatch_state(&s_sw);
    if (st == MUSE_STOPWATCH_RUNNING) {
        clock_button_look(s_sw_start_btn, MUSE_THEME_CARD);
        set_text_if_changed(s_sw_start_lbl, "开始");
        lv_obj_set_style_text_color(s_sw_start_lbl,
                                    lv_color_hex(MUSE_THEME_DIM), 0);
        clock_button_look(s_sw_pause_btn, MUSE_THEME_CARD);
        set_text_if_changed(s_sw_pause_lbl, "暂停");
        lv_obj_set_style_text_color(s_sw_pause_lbl,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
    } else if (st == MUSE_STOPWATCH_PAUSED) {
        clock_button_look(s_sw_start_btn, MUSE_THEME_OK);
        set_text_if_changed(s_sw_start_lbl, "继续");
        lv_obj_set_style_text_color(s_sw_start_lbl,
                                    lv_color_hex(0x000000), 0);
        /* Paused: the second button is Reset -- leave and come back, the
         * page's own reset rule (user, 2026-12-05). */
        clock_button_look(s_sw_pause_btn, MUSE_THEME_CARD);
        set_text_if_changed(s_sw_pause_lbl, "复位");
        lv_obj_set_style_text_color(s_sw_pause_lbl,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
    } else {
        clock_button_look(s_sw_start_btn, MUSE_THEME_OK);
        set_text_if_changed(s_sw_start_lbl, "开始");
        lv_obj_set_style_text_color(s_sw_start_lbl,
                                    lv_color_hex(0x000000), 0);
        clock_button_look(s_sw_pause_btn, MUSE_THEME_CARD);
        set_text_if_changed(s_sw_pause_lbl, "暂停");
        lv_obj_set_style_text_color(s_sw_pause_lbl,
                                    lv_color_hex(MUSE_THEME_DIM), 0);
    }
    s_sw_last_state = st;
}

static void sw_refresh_time(void)
{
    if (s_stopwatch == NULL) {
        return;
    }
    char buf[16];
    muse_stopwatch_format(
        muse_stopwatch_elapsed_us(&s_sw, esp_timer_get_time()), buf,
        sizeof(buf));
    /* "MM:SS.t" -- the clock font draws the minutes and seconds, the
     * tenth rides in the smaller font beside it. */
    char *dot = strchr(buf, '.');
    char main_part[16];
    if (dot != NULL) {
        const size_t n = (size_t)(dot - buf);
        if (n >= sizeof(main_part)) {
            memcpy(main_part, buf, sizeof(main_part) - 1);
            main_part[sizeof(main_part) - 1] = '\0';
        } else {
            memcpy(main_part, buf, n);
            main_part[n] = '\0';
        }
    } else {
        snprintf(main_part, sizeof(main_part), "%s", buf);
    }
    set_text_if_changed(s_sw_big, main_part);
    set_text_if_changed(s_sw_tenth, dot != NULL ? dot : ".0");
}

static void on_sw_start(lv_event_t *e)
{
    (void)e;
    muse_stopwatch_start(&s_sw, esp_timer_get_time());
    sw_refresh_buttons();
    sw_refresh_time();
}

static void on_sw_pause(lv_event_t *e)
{
    (void)e;
    if (muse_stopwatch_state(&s_sw) == MUSE_STOPWATCH_PAUSED) {
        /* Reset: leave the page and come back -- the build calls enter(),
         * which zeroes the watch (user, 2026-12-05). */
        back_to_home();
        open_stopwatch();
        return;
    }
    muse_stopwatch_pause(&s_sw, esp_timer_get_time());
    sw_refresh_buttons();
    sw_refresh_time();
}

static void on_sw_back(lv_event_t *e)
{
    (void)e;
    back_to_home();
}

static void open_stopwatch(void)
{
    if (s_stopwatch == NULL) {
        s_stopwatch = clock_page(s_clock, "秒表", on_sw_back);
        muse_stopwatch_enter(&s_sw);
        s_sw_last_state = MUSE_STOPWATCH_IDLE;
        /* The big time: a flex row, "MM:SS" in the 48 px clock font
         * and ".t" in Montserrat 28, bottom-aligned. The small label
         * is nudged up 5 px so the two sit on one baseline (the 48
         * px font's descent is 13, the 28 px font's is 8). */
        lv_obj_t *row = lv_obj_create(s_stopwatch);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 130);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        s_sw_big = lv_label_create(row);
        lv_obj_set_style_text_font(s_sw_big, &muse_font_clock_48, 0);
        lv_obj_set_style_text_color(s_sw_big, lv_color_hex(MUSE_THEME_TEXT),
                                    0);
        lv_label_set_text(s_sw_big, "00:00");
        s_sw_tenth = lv_label_create(row);
        lv_obj_set_style_text_font(s_sw_tenth, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(s_sw_tenth,
                                    lv_color_hex(MUSE_THEME_TEXT), 0);
        lv_label_set_text(s_sw_tenth, ".0");
        lv_obj_set_style_translate_y(s_sw_tenth, -5, 0);
        lv_obj_t *sub = lv_label_create(s_stopwatch);
        lv_obj_set_style_text_font(sub, muse_font_cjk(), 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(MUSE_THEME_DIM), 0);
        lv_label_set_text(sub, "计时从 RTC 走，熄屏也不停");
        lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 288);
        s_sw_start_btn = clock_button(s_stopwatch, clock_cx() - 145, 214, 140,
                                      54, MUSE_THEME_OK, "开始", 0x000000,
                                      on_sw_start, &s_sw_start_lbl);
        s_sw_pause_btn = clock_button(s_stopwatch, clock_cx() + 5, 214, 140, 54,
                                      MUSE_THEME_CARD, "暂停",
                                      MUSE_THEME_TEXT, on_sw_pause,
                                      &s_sw_pause_lbl);
    }
    page_bubble(s_stopwatch);
    show_clock(s_stopwatch);
    sw_refresh_buttons();
    sw_refresh_time();
}

/* ------------------------------------------------------------------ */
/* The tick.                                                          */
/* ------------------------------------------------------------------ */

void muse_clock_ui_tick(void)
{
    if (s_current == NULL || s_clock == NULL) {
        return;
    }
    /* BOOT is this page group's back key (Settings arms it every tick):
     * a second-level page goes back to the grid, the grid goes back to
     * Settings. */
    if (muse_input_ui_take_back()) {
        if (s_current == s_clock) {
            clock_home_back();
        } else {
            back_to_home();
        }
        return;
    }
    if (s_current == s_dial) {
        dial_refresh();
    } else if (s_current == s_cd_set) {
        /* The duration may have changed on the wheel page below. */
        cd_big_refresh();
    } else if (s_current == s_alarm) {
        alarm_refresh();
    } else if (s_current == s_cd_run) {
        /* The countdown's state only changes here (its own buttons)
         * or by firing, so a state change means the ring started:
         * the run page gives way to the roller page, and the ring
         * overlay sits on top of it. */
        const muse_countdown_state_t st = muse_input_countdown_state();
        if (st == MUSE_COUNTDOWN_RUNNING || st == MUSE_COUNTDOWN_PAUSED) {
            cd_run_refresh_time();
            cd_run_refresh_pause();
        } else {
            open_cd_set();
        }
    } else if (s_current == s_stopwatch) {
        /* The display only refreshes while awake, and the tick never
         * pokes the sleep timer: the screen still goes dark on
         * schedule, and the stopwatch keeps counting through it. */
        if (muse_stopwatch_state(&s_sw) != s_sw_last_state) {
            sw_refresh_buttons();
        }
        sw_refresh_time();
    }
}
