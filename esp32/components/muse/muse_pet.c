/* Public-edition staging: local UI additions and/or privacy review; see source manifest. */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_pet.c -- 1.5a pet worker.
 *
 * Adapted from TamaMe (asos520-rgb/tamame-esp32,
 * firmware-overlay/esp32/components/muse/muse_pet.c, Apache-2.0).
 * Deleted versus TamaMe, each for a design reason (see PHASE1-NOTES.md):
 *  - clock_start() / self-started SNTP: this project already does RTC adopt
 *    + SNTP in muse_time_start() (design §4.5.2). The worker uses time().
 *  - muse_mem.h: not needed here; the worker allocates no heap buffers.
 *  - Uncalibrated-decay tracking (36-second quanta, reserved seconds):
 *    1.5a has no hourly decay, so there is nothing to accrue while the clock
 *    is uncalibrated; the model simply does nothing until calibrated.
 *  - PET_CONVERSATION / SFX: conversation rewards are cancelled (§4.6) and
 *    1.5a adds no pet sound effects (§5.3).
 *  - TamaMe's "persist at most every 30 minutes" tick rule: 1.5a persists on
 *    every state change instead, including the initial day's living cost,
 *    because design §4.4 requires "先落盘再公布成功" and the living-cost
 *    notice must only be announced after it is persisted.
 *
 * Threading contract (design §3.1, §6.2): this task is the ONLY writer of
 * pet state. UI threads send actions and read the published snapshot and
 * the feedback queue; they never touch the worker's private state.
 */
#include "muse_pet.h"

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include <string.h>
#include <time.h>

#define MUSE_PET_NVS_NAMESPACE "pet_pub_stats" /* design §4.4, TamaMe name */
#define MUSE_PET_NVS_KEY "state"
#define MUSE_PET_QUEUE_LEN 8    /* design §6.2, TamaMe shape */
#define MUSE_PET_TICK_MS 30000  /* 30 s round: day rollover check, no polling */
#define MUSE_PET_STACK 4096     /* TamaMe starting point; see PHASE1-NOTES.md §6 */
#define MUSE_PET_PRIORITY 2     /* below input (6) and serial (5) in 1.4d */

static const char *TAG = "muse_pet";

/* One queued command. `arg` is the game outcome (-1 lose / 0 draw / +1 win)
 * for PET_GAME and 0 for everything else (1.5a settles by result). */
typedef struct {
    muse_pet_action_t action;
    int32_t arg;
} pet_cmd_t;

/* The 1.4 / 1.5a v2 layout, kept verbatim so an upgrade can carry coins and
 * day counters across instead of disabling rewards (see migrate_v2). */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t daily_feed_coins;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
} pet_state_v2_t;

_Static_assert(sizeof(pet_state_v2_t) == 40, "v2 blob layout changed");

/* The 1.5a..1.5f v3 layout (all mini-game fees, no sudoku ledger). Same 40
 * bytes as v2, so the version word -- not the size -- is what tells them
 * apart. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
} pet_state_v3_t;

_Static_assert(sizeof(pet_state_v3_t) == 40, "v3 blob layout changed");

/* The 1.5.2..1.5.3b v4 layout: v3 plus the sudoku daily ledger, still
 * no 掷圣杯 ledger. 52 bytes. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
    int32_t sudoku_day;
    uint32_t sudoku_entry_paid;
    uint32_t sudoku_reward_coins;
} pet_state_v4_t;

_Static_assert(sizeof(pet_state_v4_t) == 52, "v4 blob layout changed");

static QueueHandle_t s_commands;
static QueueHandle_t s_feedback;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static muse_pet_model_t s_visible;
static bool s_ready;
static bool s_started;
static bool s_storage_error;

static void publish(const muse_pet_model_t *s)
{
    portENTER_CRITICAL(&s_lock);
    s_visible = *s;
    s_ready = true;
    portEXIT_CRITICAL(&s_lock);
}

static bool store(nvs_handle_t h, const muse_pet_model_t *s)
{
    return nvs_set_blob(h, MUSE_PET_NVS_KEY, s, sizeof(*s)) == ESP_OK &&
           nvs_commit(h) == ESP_OK;
}

/* Read the version word of a possibly-v2/v3 blob without type-punning the
 * pointer (the toolchain builds with -Werror=strict-aliasing). */
static uint32_t blob_version(const muse_pet_model_t *blob)
{
    uint32_t version = 0;
    memcpy(&version, blob, sizeof(version));
    return version;
}

/* v2 kept one "already fed today" coin counter; v3 keeps a mask with one bit
 * per food (user decision 2026-10-25: each food pays its own 10). Which food
 * the old counter covered is unknown, so the three foods start unclaimed --
 * on the upgrade day that can pay up to 30 coins one extra time. Coins and the
 * touch / fortune / decay day counters carry over untouched. */
static void migrate_v2(const pet_state_v2_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
}

/* v3 -> v4 (user decision 2026-11-01, score-to-coin settlement): the only
 * layout change is the sudoku daily ledger (entry paid today + coins paid by
 * today's puzzles). Everything else carries over untouched; the ledger starts
 * empty, which is exactly right -- the day it is first written is the day the
 * sudoku page charges its entry fee. */
static void migrate_v3(const pet_state_v3_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = -1;
    out->sudoku_entry_paid = 0;
    out->sudoku_reward_coins = 0;
}

/* v4 -> v5 (user decision 2026-11-14, 掷圣杯): the only layout change
 * is the 掷圣杯 daily ledger (day + tosses settled today). Everything
 * else carries over untouched; the ledger starts empty, which is
 * exactly right -- the day it is first written is the day the 掷筊
 * page charges its first 5-coin toss. The streak and last result
 * (v6) start empty too (memset), for the same reason. */
static void migrate_v4(const pet_state_v4_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = old->sudoku_day;
    out->sudoku_entry_paid = old->sudoku_entry_paid > 1
                                 ? 0
                                 : old->sudoku_entry_paid;
    out->sudoku_reward_coins =
        old->sudoku_reward_coins > MUSE_PET_SUDOKU_DAILY_MAX
            ? 0
            : old->sudoku_reward_coins;
    out->jiaobei_day = -1;
    out->jiaobei_count = 0;
}

/* The v5 layout (this branch before the streak): v4 plus the 掷圣杯
 * daily ledger (day + tosses settled today). 60 bytes. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
    int32_t sudoku_day;
    uint32_t sudoku_entry_paid;
    uint32_t sudoku_reward_coins;
    int32_t jiaobei_day;
    uint32_t jiaobei_count;
} pet_state_v5_t;

_Static_assert(sizeof(pet_state_v5_t) == 60, "v5 blob layout changed");

/* v5 -> v6 (user decision 2026-11-14, 掷圣杯 streak survives leaving
 * the page): the only layout change is the day's streak + last result.
 * Everything else carries over untouched, including the toss count --
 * a streak earned before the upgrade cannot be reconstructed (the
 * result was never stored), so it starts at 0 with last = none, which
 * is exactly right: the board re-enters showing the ready state until
 * the next toss of the day. */
static void migrate_v5(const pet_state_v5_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = old->sudoku_day;
    out->sudoku_entry_paid = old->sudoku_entry_paid > 1
                                 ? 0
                                 : old->sudoku_entry_paid;
    out->sudoku_reward_coins =
        old->sudoku_reward_coins > MUSE_PET_SUDOKU_DAILY_MAX
            ? 0
            : old->sudoku_reward_coins;
    out->jiaobei_day = old->jiaobei_day;
    out->jiaobei_count = old->jiaobei_count > MUSE_PET_JIAOBEI_DAILY_MAX
                             ? 0
                             : old->jiaobei_count;
    out->jiaobei_streak = 0;
    out->jiaobei_last = 0;
}

/* The v6 layout (1.5.4b): v5 plus the day's 掷圣杯 streak + last
 * result. 68 bytes. Frozen: both later steps (v6 -> v7 描红, v7 -> v8
 * 幸运大转盘) read this blob, and so does the direct v6 -> current
 * jump below. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
    int32_t sudoku_day;
    uint32_t sudoku_entry_paid;
    uint32_t sudoku_reward_coins;
    int32_t jiaobei_day;
    uint32_t jiaobei_count;
    uint32_t jiaobei_streak;
    uint32_t jiaobei_last;
} pet_state_v6_t;

_Static_assert(sizeof(pet_state_v6_t) == 68, "v6 blob layout changed");

/* v6 -> current (user decisions 2026-11-20, 描红写字 + 幸运大转盘):
 * the layout changes are the two daily ledgers -- 描红 (day +
 * per-character paid mask) and the wheel (day + paid spins settled
 * today). Everything else carries over untouched; both ledgers start
 * empty, which is exactly right -- the day each is first written is
 * the day its page first charges or pays. */
static void migrate_v6(const pet_state_v6_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = old->sudoku_day;
    out->sudoku_entry_paid = old->sudoku_entry_paid > 1
                                 ? 0
                                 : old->sudoku_entry_paid;
    out->sudoku_reward_coins =
        old->sudoku_reward_coins > MUSE_PET_SUDOKU_DAILY_MAX
            ? 0
            : old->sudoku_reward_coins;
    out->jiaobei_day = old->jiaobei_day;
    out->jiaobei_count = old->jiaobei_count > MUSE_PET_JIAOBEI_DAILY_MAX
                             ? 0
                             : old->jiaobei_count;
    out->jiaobei_streak = old->jiaobei_streak > MUSE_PET_JIAOBEI_LEDGER_MAX
                              ? 0
                              : old->jiaobei_streak;
    out->jiaobei_last = old->jiaobei_last > 3 ? 0 : old->jiaobei_last;
    out->tracing_day = -1;
    out->tracing_mask = 0;
    out->luckywheel_day = -1;
    out->luckywheel_count = 0;
}

/* The v7 layout (this branch before the lucky wheel): v6 plus the 描红
 * daily ledger. 76 bytes: the v6 tail already ends on a 4-byte field,
 * so the two new members add 8 with no padding. Frozen like v6 -- the
 * direct v7 -> current jump below reads this blob. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
    int32_t sudoku_day;
    uint32_t sudoku_entry_paid;
    uint32_t sudoku_reward_coins;
    int32_t jiaobei_day;
    uint32_t jiaobei_count;
    uint32_t jiaobei_streak;
    uint32_t jiaobei_last;
    int32_t tracing_day;
    uint32_t tracing_mask;
} pet_state_v7_t;

_Static_assert(sizeof(pet_state_v7_t) == 76, "v7 blob layout changed");

/* v7 -> current (user decision 2026-11-20, 幸运大转盘): the only layout
 * change is the wheel daily ledger (day + paid spins settled today).
 * The 描红 ledger carries over as stored, so a board that traced
 * characters before this update keeps its paid mask; the wheel ledger
 * starts empty, which is exactly right -- the day it is first written
 * is the day the wheel page charges its first 2-coin spin. */
static void migrate_v7(const pet_state_v7_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = old->sudoku_day;
    out->sudoku_entry_paid = old->sudoku_entry_paid > 1
                                 ? 0
                                 : old->sudoku_entry_paid;
    out->sudoku_reward_coins =
        old->sudoku_reward_coins > MUSE_PET_SUDOKU_DAILY_MAX
            ? 0
            : old->sudoku_reward_coins;
    out->jiaobei_day = old->jiaobei_day;
    out->jiaobei_count = old->jiaobei_count > MUSE_PET_JIAOBEI_DAILY_MAX
                             ? 0
                             : old->jiaobei_count;
    out->jiaobei_streak = old->jiaobei_streak > MUSE_PET_JIAOBEI_LEDGER_MAX
                              ? 0
                              : old->jiaobei_streak;
    out->jiaobei_last = old->jiaobei_last > 3 ? 0 : old->jiaobei_last;
    out->tracing_day = old->tracing_day;
    out->tracing_mask = old->tracing_mask < (1u << MUSE_PET_TRACING_CHARS)
                            ? old->tracing_mask
                            : 0;
    out->luckywheel_day = -1;
    out->luckywheel_count = 0;
}

/* The v8 layout (this branch before the 2026-12-20 mask widening): v7
 * plus the 幸运大转盘 ledger, with tracing_mask still uint32_t. 84 bytes.
 * Frozen like v7 -- the direct v8 -> current jump below reads this blob. */
typedef struct {
    uint32_t version;
    uint32_t coins;
    int32_t touch_day;
    uint32_t daily_touch_coins;
    int32_t feed_day;
    uint32_t feed_mask;
    int32_t fortune_day;
    uint32_t fortune;
    int32_t decay_day;
    uint32_t decay_notice;
    int32_t sudoku_day;
    uint32_t sudoku_entry_paid;
    uint32_t sudoku_reward_coins;
    int32_t jiaobei_day;
    uint32_t jiaobei_count;
    uint32_t jiaobei_streak;
    uint32_t jiaobei_last;
    int32_t tracing_day;
    uint32_t tracing_mask;
    int32_t luckywheel_day;
    uint32_t luckywheel_count;
} pet_state_v8_t;

_Static_assert(sizeof(pet_state_v8_t) == 84, "v8 blob layout changed");

/* v8 -> current (2026-12-20, slimming step 4): tracing_mask widens from
 * uint32_t to uint64_t so the 描红 ledger can grow past 32 characters
 * without another layout change. The stored 30-bit mask carries over as
 * stored; every other field is the same. */
static void migrate_v8(const pet_state_v8_t *old, muse_pet_model_t *out)
{
    memset(out, 0, sizeof(*out));
    out->version = MUSE_PET_VERSION;
    out->coins = old->coins > MUSE_PET_COINS_MAX ? MUSE_PET_COINS_MAX : old->coins;
    out->touch_day = old->touch_day;
    out->daily_touch_coins = old->daily_touch_coins > MUSE_PET_TOUCH_DAILY_MAX
                                 ? MUSE_PET_TOUCH_DAILY_MAX
                                 : old->daily_touch_coins;
    out->feed_day = old->feed_day;
    out->feed_mask = old->feed_mask < (1u << MUSE_PET_FEED_KINDS)
                         ? old->feed_mask
                         : 0;
    out->fortune_day = old->fortune_day;
    out->fortune = old->fortune < MUSE_PET_FORTUNES ? old->fortune : 0;
    out->decay_day = old->decay_day;
    out->decay_notice = old->decay_notice > MUSE_PET_COINS_MAX
                            ? MUSE_PET_COINS_MAX
                            : old->decay_notice;
    out->sudoku_day = old->sudoku_day;
    out->sudoku_entry_paid = old->sudoku_entry_paid > 1
                                 ? 0
                                 : old->sudoku_entry_paid;
    out->sudoku_reward_coins =
        old->sudoku_reward_coins > MUSE_PET_SUDOKU_DAILY_MAX
            ? 0
            : old->sudoku_reward_coins;
    out->jiaobei_day = old->jiaobei_day;
    out->jiaobei_count = old->jiaobei_count > MUSE_PET_JIAOBEI_DAILY_MAX
                             ? 0
                             : old->jiaobei_count;
    out->jiaobei_streak = old->jiaobei_streak > MUSE_PET_JIAOBEI_LEDGER_MAX
                              ? 0
                              : old->jiaobei_streak;
    out->jiaobei_last = old->jiaobei_last > 3 ? 0 : old->jiaobei_last;
    out->tracing_day = old->tracing_day;
    out->tracing_mask = old->tracing_mask < (1u << MUSE_PET_TRACING_CHARS)
                            ? (uint64_t)old->tracing_mask
                            : 0;
    out->luckywheel_day = old->luckywheel_day;
    out->luckywheel_count = old->luckywheel_count > MUSE_PET_LUCKYWHEEL_LEDGER_MAX
                                ? 0
                                : old->luckywheel_count;
}

static void worker(void *arg)
{
    (void)arg;
    nvs_handle_t h;
    if (nvs_open(MUSE_PET_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "storage unavailable");
        portENTER_CRITICAL(&s_lock);
        s_storage_error = true;
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(NULL);
        return;
    }
    muse_pet_model_t state;
    size_t bytes = sizeof(state);
    esp_err_t err = nvs_get_blob(h, MUSE_PET_NVS_KEY, &state, &bytes);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        muse_pet_model_init(&state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "initial save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v6_t) &&
               blob_version(&state) == 6u) {
        /* 1.5.4b state: add the two empty 2026-11-20 ledgers (描红 +
         * 幸运大转盘) instead of disabling rewards. Persist before
         * publishing so a later read never sees v6. */
        pet_state_v6_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v6(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v6 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v8_t) &&
               blob_version(&state) == 8u) {
        /* 1.6b 描红 state: tracing_mask widens to uint64_t; keep every
         * ledger including the paid mask. Persist before publishing so a
         * later read never sees v8. */
        pet_state_v8_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v8(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v8 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v7_t) &&
               blob_version(&state) == 7u) {
        /* 1.5.4c 描红 state: add the empty wheel ledger instead of
         * disabling rewards, and keep the paid mask. Persist before
         * publishing so a later read never sees v7. */
        pet_state_v7_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v7(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v7 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v5_t) &&
               blob_version(&state) == 5u) {
        /* This branch's 掷圣杯 state: add the day's streak + last
         * result instead of disabling rewards. Persist before
         * publishing so a later read never sees v5. */
        pet_state_v5_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v5(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v5 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v4_t) &&
               blob_version(&state) == 4u) {
        /* 1.5.2..1.5.3b state: add the empty 掷圣杯 ledger instead of
         * disabling rewards. Persist before publishing so a later read
         * never sees v4. */
        pet_state_v4_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v4(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v4 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v3_t) &&
               blob_version(&state) == 3u) {
        /* 1.5a..1.5f state: add the empty sudoku ledger instead of disabling
         * rewards. Persist before publishing so a later read never sees v3. */
        pet_state_v3_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v3(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v3 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err == ESP_OK && bytes == sizeof(pet_state_v2_t) &&
               blob_version(&state) == 2u) {
        /* 1.4 / earlier 1.5a state: carry it over rather than disabling
         * rewards (user decision 2026-10-25). Persist the migrated form before
         * publishing, so a later read never sees v2 again. */
        pet_state_v2_t legacy;
        memcpy(&legacy, &state, sizeof(legacy));
        migrate_v2(&legacy, &state);
        if (!store(h, &state)) {
            ESP_LOGE(TAG, "migration save failed");
            nvs_close(h);
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGW(TAG, "pet state migrated v2 -> v%d", (int)MUSE_PET_VERSION);
    } else if (err != ESP_OK || bytes != sizeof(state) ||
               !muse_pet_model_valid(&state)) {
        /* Never silently reset (design §4.4): rewards stay disabled until a
         * Test console ">pet.reset" clears the blob and the device reboots. */
        ESP_LOGE(TAG, "invalid storage; rewards disabled");
        portENTER_CRITICAL(&s_lock);
        s_storage_error = true;
        portEXIT_CRITICAL(&s_lock);
        nvs_close(h);
        vTaskDelete(NULL);
        return;
    }

    /* Settle the current day's living cost before the first snapshot, and
     * persist it before publishing: the notice must only be announced after
     * it is on disk (design §4.4). A failed store here keeps the loaded
     * state; the next tick retries the decay. Roll the daily caps here too
     * so the first snapshot is fresh even when the board boots after the
     * day boundary (2026-11-07 feed bug: yesterday's feed_mask). */
    muse_pet_model_t settled = state;
    muse_pet_model_decay(&settled, time(NULL));
    muse_pet_model_roll_daily(&settled, time(NULL));
    if (memcmp(&settled, &state, sizeof(state)) != 0) {
        if (store(h, &settled)) {
            state = settled;
        } else {
            ESP_LOGE(TAG, "initial decay save failed; retrying on next tick");
        }
    }
    publish(&state);

    for (;;) {
        pet_cmd_t cmd = {PET_TOUCH, 0};  /* overwritten by the receive below */
        bool command = xQueueReceive(s_commands, &cmd,
                                     pdMS_TO_TICKS(MUSE_PET_TICK_MS)) == pdTRUE;
        muse_pet_action_t action = cmd.action;
        muse_pet_model_t candidate = state;
        int64_t now = time(NULL);
        muse_pet_result_t result;
        if (command) {
            result = muse_pet_model_apply(&candidate, action, now, esp_random(),
                                          cmd.arg);
        } else {
            /* Tick: day rollover / living cost / daily caps only. No action,
             * no feedback. The cap roll is what keeps the snapshot's
             * feed_mask fresh: without it the mask is only rolled when a
             * feed action is applied, so on a new day the UI reads
             * yesterday's mask until the first feed of that day
             * (2026-11-07: rice always answered "already fed today"). */
            muse_pet_model_decay(&candidate, now);
            muse_pet_model_roll_daily(&candidate, now);
            result = PET_OK;
        }
        bool changed = memcmp(&candidate, &state, sizeof(state)) != 0;
        if (changed) {
            /* Persist before publishing success (design §4.4). */
            if (!store(h, &candidate)) {
                if (command) {
                    result = PET_STORAGE;
                }
                candidate = state; /* revert: RAM must not run ahead of disk */
                changed = false;
            }
        }
        if (result != PET_STORAGE) {
            state = candidate;
            if (changed) {
                publish(&state);
            }
        }
        if (command && action != PET_DECAY_ACK) {
            /* Feedback is only a UI notification -- the snapshot is the
             * authority -- so a full queue must never stall this task.
             * 1.5b: send with a 100 ms timeout and drop on timeout
             * instead of TamaMe's portMAX_DELAY (the UI tick drains every
             * frame, so a drop means the consumer stopped, not that the
             * state is wrong; the next snapshot refresh still lands).
             * The command's arg is echoed verbatim (2026-11-21 review
             * P1-1): PET_FEE carries the paying game's tag. */
            muse_pet_feedback_t feedback = {
                .action = action,
                .result = result,
                .fortune = state.fortune,
                .arg = cmd.arg,
            };
            if (xQueueSend(s_feedback, &feedback, pdMS_TO_TICKS(100)) != pdTRUE) {
                ESP_LOGW(TAG, "feedback dropped (queue full)");
            }
        }
    }
}

void muse_pet_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    s_commands = xQueueCreate(MUSE_PET_QUEUE_LEN, sizeof(pet_cmd_t));
    s_feedback = xQueueCreate(MUSE_PET_QUEUE_LEN, sizeof(muse_pet_feedback_t));
    /*
     * Internal RAM stack, on purpose: NVS commits disable cache, so a PSRAM
     * stack is unsafe here (TamaMe comment, design §6.2). xTaskCreate with
     * no PSRAM-stack option already lands the stack in internal RAM; do NOT
     * "optimise" this into a PSRAM stack to save internal RAM.
     */
    if (!s_commands || !s_feedback ||
        xTaskCreate(worker, "muse_pet", MUSE_PET_STACK, NULL,
                    MUSE_PET_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "worker unavailable");
    }
}

bool muse_pet_ready(void)
{
    portENTER_CRITICAL(&s_lock);
    bool ready = s_ready;
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

bool muse_pet_storage_error(void)
{
    portENTER_CRITICAL(&s_lock);
    bool bad = s_storage_error;
    portEXIT_CRITICAL(&s_lock);
    return bad;
}

static bool request_cmd(muse_pet_action_t action, int32_t arg)
{
    portENTER_CRITICAL(&s_lock);
    bool ready = s_ready;
    portEXIT_CRITICAL(&s_lock);
    pet_cmd_t cmd = {action, arg};
    return ready && s_commands && xQueueSend(s_commands, &cmd, 0) == pdTRUE;
}

bool muse_pet_request(muse_pet_action_t action)
{
    /* 1.5b: PET_DECAY_ACK takes a day (see muse_pet_decay_ack()). The
     * bare request would carry arg 0, which never matches a real
     * decay_day, so refuse it rather than silently ACKing nothing. */
    if (action == PET_DECAY_ACK) {
        return false;
    }
    return request_cmd(action, 0);
}

bool muse_pet_request_fee(int32_t tag)
{
    /* 2026-11-21 review P1-1: the tag rides the command's arg and is
     * echoed back in the receipt (worker_task), so muse_interact_ui.c
     * can route a refusal to the page that paid for the round instead
     * of whatever tile happens to be visible when the receipt lands. */
    return request_cmd(PET_FEE, tag);
}

bool muse_pet_decay_ack(int32_t day)
{
    return request_cmd(PET_DECAY_ACK, day);
}

bool muse_pet_request_game(int outcome)
{
    /* The UI decides win/lose/draw at click time (design §5.2) and tells the
     * worker, which settles 5/-5/0. Anything that is not a win or a loss is a
     * draw. */
    int32_t arg = outcome > 0 ? 1 : (outcome < 0 ? -1 : 0);
    return request_cmd(PET_GAME, arg);
}

bool muse_pet_debug_set_coins(int32_t coins)
{
    /* Test only: the console's >pet.coins=N. The model clamps and refuses
     * negatives; the command itself is Test-gated in muse_input.c. */
    return request_cmd(PET_SET_COINS, coins);
}

bool muse_pet_request_jiaobei_toss(int32_t result)
{
    /* Only 1..3 record a result; anything else is a bare toss (charged
     * and counted, streak untouched), like the console's request. */
    int32_t arg = result >= 1 && result <= 3 ? result : 0;
    return request_cmd(PET_JIAOBEI_TOSS, arg);
}

bool muse_pet_request_tracing_solve(int char_idx)
{
    /* Only 0..29 are queued; an out-of-range index is refused here so
     * a UI bug cannot mint coins or corrupt the ledger -- the model
     * re-checks (PET_BUSY) anyway. */
    if (char_idx < 0 || char_idx >= (int)MUSE_PET_TRACING_CHARS) {
        return false;
    }
    return request_cmd(PET_TRACING_SOLVE, (int32_t)char_idx);
}

bool muse_pet_request_luckywheel_spin(int32_t result, bool free)
{
    /* Only 1..5 carry a result; anything else is a bare spin (charged
     * and counted, no prize paid), like the console's request. The
     * free bit rides above the result byte. */
    int32_t arg = result >= 1 && result <= 5 ? result : 0;
    if (free) {
        arg |= MUSE_PET_LUCKY_FREE;
    }
    return request_cmd(PET_LUCKYWHEEL_SPIN, arg);
}

bool muse_pet_request_play_reward(uint32_t coins)
{
    /* Clamped here as well as in the model: the queue's arg is int32_t and a
     * caller passing (uint32_t)-1 must not become a huge payout. The clamp
     * here and the worker's (muse_pet_model.c, PET_PLAY_REWARD) must both
     * be MUSE_PET_ROUND_COIN_HARD_MAX: clamping here any lower would
     * silently cap a payout the worker would have paid in full (the
     * maths page has no per-game ceiling below the wallet since
     * 2026-11-17 -- 20 correct answers pay 40, not 20), and the other
     * games are unaffected, since their UIs convert with their own
     * 20-coin ceiling before they get here. */
    int32_t arg = coins > MUSE_PET_ROUND_COIN_HARD_MAX ? (int32_t)MUSE_PET_ROUND_COIN_HARD_MAX
                                                       : (int32_t)coins;
    return request_cmd(PET_PLAY_REWARD, arg);
}

bool muse_pet_snapshot(muse_pet_model_t *out)
{
    if (out == NULL) {
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    bool ready = s_ready;
    *out = s_visible;
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

bool muse_pet_feedback(muse_pet_feedback_t *out)
{
    return out != NULL && s_feedback &&
           xQueueReceive(s_feedback, out, 0) == pdTRUE;
}

bool muse_pet_feedback_requeue(const muse_pet_feedback_t *fb)
{
    return fb != NULL && s_feedback &&
           xQueueSendToFront(s_feedback, fb, 0) == pdTRUE;
}

bool muse_pet_erase_storage(void)
{
    nvs_handle_t h;
    if (nvs_open(MUSE_PET_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_erase_key(h, MUSE_PET_NVS_KEY);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}
