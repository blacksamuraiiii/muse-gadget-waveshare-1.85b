/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_pet_text.h -- static Chinese text tables (fortune deck v3, 2026-12-23).
 *
 * The 30-card fortune deck follows the v3 development doc approved in the
 * Agent Forum (thread_01a2a12f): three grades (大吉/中吉/小吉), each card
 * carrying a six-line 六爻 hexagram, a moving line, the changed hexagram
 * name, and a four-line verse (<= 8 characters per line, manually broken).
 * All copy is original; quoted classical lines are noted in the repo history.
 *
 * Layout contract (fortune subpage, v33 mockup): left column hexagram +
 * gua name + moving-line sentence, right column grade + four verse lines.
 * Grades stay non-negative (family companion): no 凶 card.
 */
#pragma once

#include <stdint.h>

#define MUSE_PET_FOOD_RICE 0u
#define MUSE_PET_FOOD_CAKE 1u
#define MUSE_PET_FOOD_COFFEE 2u
#define MUSE_PET_FOOD_COUNT 3u

/* Number of fortune cards. Must equal MUSE_PET_FORTUNES (model header). */
uint32_t muse_pet_fortune_count(void);

/* Grade / body for card `index`. NULL when index is out of range. */
const char *muse_pet_fortune_grade(uint32_t index);
const char *muse_pet_fortune_gua_name(uint32_t index);
const char *muse_pet_fortune_bian_name(uint32_t index);
const char *muse_pet_fortune_line(uint32_t index, uint32_t line);
uint8_t muse_pet_fortune_yao_mask(uint32_t index);
uint8_t muse_pet_fortune_dong_yao(uint32_t index);

/* Food name for a MUSE_PET_FOOD_* index. NULL when out of range. */
const char *muse_pet_food_name(uint32_t index);
