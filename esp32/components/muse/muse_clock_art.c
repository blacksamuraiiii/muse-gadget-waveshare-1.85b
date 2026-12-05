/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_clock_art.c -- the Clock page's icon table; the pixels live in the
 * four muse_clock_art_*.c files beside it. Order matches the home grid.
 */
#include "muse_clock_art.h"
#include "muse_theme.h"

const lv_image_dsc_t *const MUSE_CLOCK_ART[MUSE_CLOCK_ART_COUNT] = {
    &muse_clock_art_schedule,
    &muse_clock_art_alarm,
    &muse_clock_art_hourglass,
    &muse_clock_art_stopwatch,
};

/* One hue each, so the grid reads like the interaction page's. */
const uint32_t MUSE_CLOCK_ART_COLOR[MUSE_CLOCK_ART_COUNT] = {
    0xa77dff, /* clock, = MUSE_THEME_ACCENT */
    0xffb45c, /* alarm, = MUSE_THEME_WARN */
    0x64d4ff, /* countdown, = MUSE_THEME_MIC_ACTIVE */
    0x6ff0bf, /* stopwatch, = MUSE_THEME_OK */
};
