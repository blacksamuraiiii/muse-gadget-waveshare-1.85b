/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_clock_ui.h -- the Clock page (user decision 2026-12-02).
 *
 * The Settings entry "Alarm" became "时钟", a home page with four
 * rows -- Clock, Alarm, Countdown, Stopwatch -- each opening a
 * second-level page (mockups v4/v2):
 *
 *   Clock      an analogue dial: 12 ticks (the hour ticks long),
 *              numerals 1-12, white hour/minute hands, an ACCENT
 *              second hand, the date line under it. The time comes
 *              from the RTC and the hands move once a second.
 *   Alarm      the old Settings alarm page, moved here unchanged in
 *              behaviour: an on/off switch, the time (a tap opens
 *              the roller picker), the repeat mask, and two hint
 *              lines. The settings, the NVS and the arming are
 *              exactly the ones the alarm always had.
 *   Countdown  a roller page (minutes 00-99, seconds 00-59) with a
 *              green Start button, and a run page with the big
 *              MM:SS, Pause/Resume and a red Cancel. It shares the
 *              RTC chip's one alarm register with the daily alarm
 *              (muse_input.c arbitrates the slot), and rings through
 *              the alarm's own ring overlay with the alarm's B tone.
 *   Stopwatch  the big MM:SS.t, Start/Resume and Pause, no Reset
 *              button -- leaving the page and coming back is the
 *              reset. It costs no standby power: the elapsed time
 *              is computed from monotonic timestamps, never from a
 *              ticking timer, so nothing wakes while the screen is
 *              off and the display only refreshes while awake.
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
