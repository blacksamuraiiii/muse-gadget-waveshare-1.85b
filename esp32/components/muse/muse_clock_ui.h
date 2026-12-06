/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_clock_ui.h -- the Clock page (user decision 2026-12-02,
 * redesigned on main 2026-12-05/06).
 *
 * The Settings entry "Time" opens a home page with a 2x2 grid of
 * 140x95 cards -- Clock, Alarm, Countdown, Stopwatch (Material
 * icons) -- each opening a second-level page (the 2026-12-02
 * four-row list and the "时钟" title are gone):
 *
 *   Clock      a full-screen analogue dial: 60 ticks, numerals
 *              1-12, white hour/minute hands, an ACCENT second
 *              hand, hands shortened to the upstream clock.html
 *              proportions. No date line (only "时间未同步" when
 *              there is no time yet). The time comes from the RTC
 *              and the hands move once a second.
 *   Alarm      the old Settings alarm page, rebuilt 2026-12-05:
 *              the time in 48 px (a tap opens the roller picker,
 *              titled "设置闹钟"), an enable row and a repeat row.
 *              The settings, the NVS and the arming are exactly
 *              the ones the alarm always had.
 *   Countdown  two levels (2026-12-05): a page with the duration
 *              in 48 px plus Start and Reset, and a wheel page one
 *              level down (minutes 00-99, seconds 00-59). The run
 *              page has a title and a back arrow (back does not
 *              cancel). It shares the RTC chip's one alarm register
 *              with the daily alarm (muse_input.c arbitrates the
 *              slot), rings through the alarm's own ring overlay
 *              with the alarm's B tone, and -- since 2026-12-06
 *              (review M-1) -- a running or paused countdown is
 *              written to NVS, so a reboot or a deep sleep restores
 *              it instead of losing it.
 *   Stopwatch  the big MM:SS.t, Start/Resume and Pause; pausing
 *              turns the second button into Continue/Reset
 *              (2026-12-05). Leaving the page and coming back is
 *              still the reset. It costs no standby power: the
 *              elapsed time is computed from monotonic timestamps,
 *              never from a ticking timer, so nothing wakes while
 *              the screen is off and the display only refreshes
 *              while awake.
 *
 * The Clock home page is built by Settings (muse_clock_ui_build)
 * and lives inside the Settings tile, so it comes and goes with it:
 * the Settings back button and the right-swipe gesture take the
 * user back to the Settings home, and the home page's own back
 * button does the same. Every second-level page is a child of the
 * Clock home page and is dropped when the user leaves it, so a page
 * is rebuilt fresh each time it is opened -- the stopwatch reset
 * rule and the countdown roller both rely on that.
 */
#pragma once

#include <lvgl.h>

/* Build the Clock home page under `tile` (the Settings tile) and
 * return it. `home_back_cb` runs when the user leaves the Clock home
 * page (back arrow or right swipe); Settings passes the callback
 * that shows its own home page. The page starts hidden: Settings
 * unhides it with show(). The build also resets all internal state,
 * so a fresh build is a fresh Clock. */
lv_obj_t *muse_clock_ui_build(lv_obj_t *tile, lv_event_cb_t home_back_cb);

/* The per-frame tick. Settings calls it while the Clock page is the
 * current Settings page; it is cheap enough to call every frame and
 * only redraws what changed (a hand once a second, a digit once a
 * tenth). Pages that are not open cost nothing. */
void muse_clock_ui_tick(void);
