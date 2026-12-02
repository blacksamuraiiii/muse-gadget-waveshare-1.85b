/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_stopwatch.h -- the stopwatch logic (no LVGL, no ESP-IDF).
 *
 * A plain stopwatch (user decision 2026-12-02, mockup v2): Start /
 * Pause, no Reset button -- leaving the page and coming back is the
 * reset. Entering the page always resets to 00:00.0, even when it
 * was running when the user left. It costs no standby power: the
 * elapsed time is computed from timestamps, never from a ticking
 * timer, so nothing wakes while the screen is off and the display
 * only refreshes while the device is awake.
 *
 * The timestamps are monotonic microseconds (esp_timer_get_time() on
 * the board), not the RTC epoch: the display shows tenths
 * ("MM:SS.t") and the RTC chip only counts whole seconds, so an
 * epoch difference cannot render the tenth. The monotonic clock
 * keeps running through light sleep -- the screen-off state -- so a
 * stopwatch left running is still right when the screen comes back,
 * and it costs nothing extra there for the same reason: no timer,
 * no wakeup, just two stored numbers. Across a deep sleep or a
 * reboot it is gone, like every other RAM-only state on this page.
 * Time is always an explicit parameter, so the host test drives the
 * whole thing with fake microseconds.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    MUSE_STOPWATCH_IDLE = 0, /* 00:00.0, Start shows */
    MUSE_STOPWATCH_RUNNING,  /* counting; Start is greyed, Pause is live */
    MUSE_STOPWATCH_PAUSED,   /* frozen; Start reads Resume */
} muse_stopwatch_state_t;

typedef struct {
    muse_stopwatch_state_t state;
    int64_t start_us;       /* RUNNING: the monotonic us it (re)started at */
    int64_t accumulated_us; /* PAUSED / IDLE: the elapsed time so far */
} muse_stopwatch_t;

void muse_stopwatch_init(muse_stopwatch_t *sw);

/* Entering the page: IDLE at 00:00.0, whatever it was doing before.
 * The reset-on-entry rule (user decision 2026-12-02). */
void muse_stopwatch_enter(muse_stopwatch_t *sw);

/* IDLE -> RUNNING (from zero), PAUSED -> RUNNING (from the frozen
 * time). A no-op while RUNNING. */
void muse_stopwatch_start(muse_stopwatch_t *sw, int64_t now_us);

/* RUNNING -> PAUSED, banking the time so far. A no-op otherwise. */
void muse_stopwatch_pause(muse_stopwatch_t *sw, int64_t now_us);

/* Elapsed microseconds: RUNNING counts from the (re)start, otherwise
 * the banked time. Never negative (a clock step back clamps to the
 * banked time). */
int64_t muse_stopwatch_elapsed_us(const muse_stopwatch_t *sw,
                                  int64_t now_us);
muse_stopwatch_state_t muse_stopwatch_state(const muse_stopwatch_t *sw);

/* "MM:SS.t", minutes uncapped (a long run reads 100:00.0, not 40:00.0).
 * `buf` needs 10 bytes. */
void muse_stopwatch_format(int64_t elapsed_us, char *buf, size_t len);
