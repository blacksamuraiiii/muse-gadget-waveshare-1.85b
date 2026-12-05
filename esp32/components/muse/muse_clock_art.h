/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_clock_art.h -- the Clock page's four card icons.
 *
 * Source: Google Material Symbols Outlined (Apache License 2.0),
 * schedule / alarm / hourglass_bottom / timer, rendered 96x96 as LVGL
 * A8 masks (9 KB each, 36 KB for the set) and recoloured at runtime.
 * Generated files beside this header; the element order must match
 * the home grid in muse_clock_ui.c.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_CLOCK_ART_COUNT 4

LV_IMAGE_DECLARE(muse_clock_art_schedule);
LV_IMAGE_DECLARE(muse_clock_art_alarm);
LV_IMAGE_DECLARE(muse_clock_art_hourglass);
LV_IMAGE_DECLARE(muse_clock_art_stopwatch);

extern const lv_image_dsc_t *const MUSE_CLOCK_ART[MUSE_CLOCK_ART_COUNT];
/* Per-card tint, same order. */
extern const uint32_t MUSE_CLOCK_ART_COLOR[MUSE_CLOCK_ART_COUNT];

#ifdef __cplusplus
}
#endif
