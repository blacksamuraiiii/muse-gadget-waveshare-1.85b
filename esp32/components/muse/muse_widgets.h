/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_widgets.h -- the shared LVGL building blocks (1.5g).
 *
 * The back arrow was copy-pasted five times (settings, interact, snake,
 * sudoku, whack-a-mole) with the same 56x48 box at TOP_MID(-112, 28) and
 * the same bare ACCENT arrow; the card button existed as five near-copies
 * (settings card, interact main_button/list_row, snake btn, sudoku btn,
 * whack-a-mole round_btn) that had already drifted apart in shadow, border
 * and padding; and every subpage titled itself with its own font and y.
 * These three helpers are now the one definition of each.
 */
#pragma once

#include "lvgl.h"

/* The shared back arrow: 56x48 hit box at TOP_MID(-112, 28), a bare
 * MUSE_THEME_ACCENT LV_SYMBOL_LEFT at Montserrat 20 (no card behind it).
 * Returns the button so a page can hide it (snake hides it while playing);
 * the settings page's compact mode resizes the returned object. */
lv_obj_t *muse_back_button(lv_obj_t *parent, lv_event_cb_t back_cb);

/* The shared card button: CARD background, CARD_PRESSED pressed, no border,
 * no shadow, no padding, not scrollable. w/h accept lv_pct() like
 * lv_obj_set_size does; the caller positions it (set_pos or flex) and adds
 * its own label and event callbacks. Rounded rectangles only -- the
 * whack-a-mole circle keeps its local wrapper and adds its ACCENT ring on
 * top of this. */
lv_obj_t *muse_card(lv_obj_t *parent, lv_coord_t w, lv_coord_t h, int radius);

/* Shared card motion (UI unify 2026-12-29, user-approved): every muse_card
 * presses to 0.96 scale in 60 ms and releases with an overshoot back to
 * 1.0 over 120 ms -- wired inside muse_card itself, so all pages share
 * one feel. muse_card_entrance is the matching page-entry motion: fade
 * in while rising 14 px over 180 ms, started after delay_ms; grid pages
 * call it per card with 0/60/120/180 ms for the stagger. Call it after
 * positioning the card. Neither touches a layer buffer beyond the one
 * pressed card's transform. */
void muse_card_entrance(lv_obj_t *card, uint32_t delay_ms);

/* The shared subpage title: muse_font_cjk() in MUSE_THEME_ACCENT at
 * TOP_MID(0, y). The four game pages and settings all land on this; the
 * menu's list header keeps its own look on purpose (it is a system list,
 * not a subpage). */
lv_obj_t *muse_page_title(lv_obj_t *parent, const char *text, int y);

/* A floating score label ("+1" / "-5"): created under `parent`, centred on
 * cx, rising 36 px while fading out over 700 ms, then deleting itself.
 * One 700 ms lv_anim drives both the rise and the fade (the exec callback
 * derives opacity from the current y), so no second animation is still
 * running when the label goes away.
 *
 * Two game pages spawn these on every score change (金币雨 for +1 / -5,
 * 毛毛跳跃 for +1). The user asked for the same effect on both, so it is
 * one definition here instead of a copy per page.
 *
 * Call it from the LVGL timer that ticks the game, never from a worker. */
void muse_float_text(lv_obj_t *parent, const char *text, lv_color_t colour,
                     int cx, int y);

/* Register the end-of-swipe clamp for a horizontal card strip. `pitch` is
 * the card width plus the column gap. LVGL's START snap does not clamp by
 * itself, so a flick can leave the strip past the last card and show empty
 * space on the right. This keeps the snap position, and when the finger
 * stops within half a card of the end it lands the strip flush against the
 * right edge (user request 2026-11-21: all horizontal card rows behave the
 * same). The strip must be a flex ROW scroller with snap_x = START. */
void muse_strip_snap_clamp(lv_obj_t *strip, int32_t pitch);
