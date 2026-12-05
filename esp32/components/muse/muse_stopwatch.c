/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_stopwatch.c -- the stopwatch logic (see muse_stopwatch.h).
 *
 * Pure logic: no LVGL, no ESP-IDF, no clock of its own. Every function
 * that needs "now" takes it as a parameter, so the host test drives
 * the stopwatch with fake microseconds.
 */
#include "muse_stopwatch.h"

#include <stdio.h>

void muse_stopwatch_init(muse_stopwatch_t *sw)
{
    sw->state = MUSE_STOPWATCH_IDLE;
    sw->start_us = 0;
    sw->accumulated_us = 0;
}

void muse_stopwatch_enter(muse_stopwatch_t *sw)
{
    sw->state = MUSE_STOPWATCH_IDLE;
    sw->start_us = 0;
    sw->accumulated_us = 0;
}

void muse_stopwatch_start(muse_stopwatch_t *sw, int64_t now_us)
{
    if (sw->state == MUSE_STOPWATCH_RUNNING) {
        return;
    }
    if (sw->state == MUSE_STOPWATCH_IDLE) {
        sw->accumulated_us = 0;
    }
    sw->start_us = now_us;
    sw->state = MUSE_STOPWATCH_RUNNING;
}

void muse_stopwatch_pause(muse_stopwatch_t *sw, int64_t now_us)
{
    if (sw->state != MUSE_STOPWATCH_RUNNING) {
        return;
    }
    sw->accumulated_us = muse_stopwatch_elapsed_us(sw, now_us);
    sw->start_us = 0;
    sw->state = MUSE_STOPWATCH_PAUSED;
}

int64_t muse_stopwatch_elapsed_us(const muse_stopwatch_t *sw, int64_t now_us)
{
    if (sw->state == MUSE_STOPWATCH_RUNNING) {
        const int64_t delta = now_us - sw->start_us;
        return sw->accumulated_us + (delta > 0 ? delta : 0);
    }
    return sw->accumulated_us < 0 ? 0 : sw->accumulated_us;
}

muse_stopwatch_state_t muse_stopwatch_state(const muse_stopwatch_t *sw)
{
    return sw->state;
}

void muse_stopwatch_format(int64_t elapsed_us, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    if (elapsed_us < 0) {
        elapsed_us = 0;
    }
    /* Tenths, truncated: 1.05 s reads 1.0, never 1.1 ahead of itself. */
    const int64_t tenths = elapsed_us / 100000;
    const unsigned minutes = (unsigned)(tenths / 600);
    const unsigned seconds = (unsigned)((tenths / 10) % 60);
    const unsigned tenth = (unsigned)(tenths % 10);
    snprintf(buf, len, "%02u:%02u.%u", minutes, seconds, tenth);
}
