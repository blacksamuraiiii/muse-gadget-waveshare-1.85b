/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "muse_countdown.h"

/*
 * Buttons, as the board reports them. The talk button is push-to-talk. On touch
 * boards the aux button puts the screen to sleep; holding it 1.5 s powers off,
 * and two quick presses toggle BLE phone setup. Without touch it opens the
 * two-button menu instead (muse_menu.h), where talk selects. Either button
 * wakes from sleep; the talk button's press is also posted, marked `wake`, so
 * holding it on through waking records a note. Waking also retries Wi-Fi at
 * once if it's down. Also runs auto-sleep and refreshes battery status into
 * muse_state.
 */

typedef enum {
    MUSE_PTT_DOWN,
    MUSE_PTT_UP,
} muse_ptt_t;

typedef struct {
    muse_ptt_t type;
    bool wake;   /* a press that woke the screen: a tap only wakes */
    int64_t at_us;   /* input edge time, before queueing or voice-task delays */
} muse_input_event_t;

/*
 * With CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP: takes the CPU's light-sleep
 * retention memory (about 15 KB of internal RAM on an S3) for good, before
 * Wi-Fi, BLE and the display fragment internal RAM, and turns light sleep on
 * for the rest of the boot behind a power lock that set_cpu_low() lets go of
 * only while resting. If the memory isn't there it logs once and light sleep
 * keeps the CPU powered, as without the option. Call once, early in boot.
 */
void muse_input_power_init(void);

/* Whether the CPU powers down in light sleep (muse_input_power_init() got its memory). */
bool muse_input_cpu_pd(void);

/* PTT events are posted to `queue` (items are muse_input_event_t). */
esp_err_t muse_input_start(QueueHandle_t queue);

/*
 * Console '>' lines go to hook first, without the '>'; it returns false for a
 * line that isn't its own. The app sets the SDK token this way
 * (main/sdk_token_console.h). Set it before muse_input_start().
 */
void muse_input_set_console_hook(bool (*hook)(const char *line));

/* LVGL microphone press/release edges; handled by the existing input task. */
void muse_input_touch_talk(bool pressed);

/* Plays the goodbye animation and powers off (from the input task). */
void muse_input_request_power_off(void);

/*
 * The daily alarm lives in the input task (it owns the buttons, the sleep paths
 * and the RTC arm). Settings call this after any change; the boot and the wake
 * handling call it too.
 */
void muse_input_alarm_sync(void);
bool muse_input_alarm_ringing(void);
/* Stop a ring from the ring page's Stop button: same stop as any key, and it
 * waits out the same 6 s panel-settling grace (2026-11-19: the wake-up phantom
 * arrives as a clean short click right on that button). False when there is no
 * ring, or while the grace still runs; the page shows a hint in that case. */
bool muse_input_alarm_stop(void);

/* The Clock page's back key. While `on`, a BOOT press is consumed here and
 * shows up in muse_input_ui_take_back() instead of starting the voice
 * pipeline, so a page with no back arrow can still be left. Settings refreshes
 * it every tick (true only while the Clock page is on screen), which also
 * turns it off the moment the user swipes to another Settings page. */
void muse_input_ui_back_key(bool on);
bool muse_input_ui_take_back(void);

/*
 * The countdown (Clock page) lives in the input task too, next to the
 * alarm: it is the input task that owns the RTC chip, so the UI asks
 * here instead of arming the chip itself. A running or paused
 * countdown is written to NVS (muse_settings_countdown_save,
 * 2026-12-06, review M-1), so a reboot or a deep sleep restores it
 * instead of losing it: the boot rebuilds it from the record, a
 * target already reached rings as a countdown, and the record is
 * cleared when the countdown is cancelled or its ring ends. Only
 * the last-set duration stays RAM-only (back to 05:00 after a
 * reboot). Start/Pause/Resume return false when there is nothing to
 * do (a zero duration, no time yet, or the wrong state); Cancel and
 * the setters never fail. The UI calls these from the LVGL thread
 * while the poll and the slot sync run on the input task -- the same
 * benign shape as the alarm's Stop button above: every call is one
 * short state change, and a button press landing in the same instant
 * as a fire only means the second call sees the new state and does
 * nothing.
 */
void muse_input_countdown_set_duration(uint32_t minutes, uint32_t seconds);
uint32_t muse_input_countdown_duration_s(void);
bool muse_input_countdown_start(void);
bool muse_input_countdown_pause(void);
bool muse_input_countdown_resume(void);
void muse_input_countdown_cancel(void);
uint32_t muse_input_countdown_remaining(void);
muse_countdown_state_t muse_input_countdown_state(void);
/* True while the ring overlay is showing a countdown ring (as opposed
 * to the daily alarm's). The ring page tells them apart by this. */
bool muse_input_countdown_ringing(void);

/* Bench only: keep the device awake so a battery sweep is not cut short by the
 * idle power-off. No effect on user-facing behaviour when unset. */
void muse_input_bench_hold(bool on);
