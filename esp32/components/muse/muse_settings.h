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
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * User settings, persisted in NVS. Setters save immediately and then notify the
 * change listener (from the caller's task), which applies the setting to the
 * hardware. Brightness, auto-sleep and the speaker are polled where they're used.
 */

#define MUSE_SSID_MAX 32
#define MUSE_PASS_MAX 64
#define MUSE_HOST_MAX 63
#define MUSE_VM_MAX 63
#define MUSE_TOKEN_MAX 1023

#define MUSE_MIC_GAIN_MAX 36      /* dB; ES7210 PGA, applied in 3 dB steps */

typedef enum {
    MUSE_SETTING_VOLUME,
    MUSE_SETTING_SPEAKER,
    MUSE_SETTING_MIC_GAIN,
    MUSE_SETTING_BRIGHTNESS,
    MUSE_SETTING_SLEEP,
    MUSE_SETTING_WIFI,          /* on/off or credentials */
    MUSE_SETTING_BLE,
    MUSE_SETTING_HATCH,
    MUSE_SETTING_ALARM,         /* hour/minute/on: the input task re-arms on it */
    MUSE_SETTING_PROXY,         /* on: account API and VM host point at the relay */
    MUSE_SETTING_SPEECH,        /* voice server (TTS/ASR) settings changed */
} muse_setting_t;

typedef void (*muse_setting_cb_t)(muse_setting_t what);

esp_err_t muse_settings_init(void);
void muse_settings_set_listener(muse_setting_cb_t cb);

int muse_settings_volume(void);         /* 0..100 */
bool muse_settings_speaker_on(void);    /* off: replies are shown, not played */
int muse_settings_mic_gain(void);       /* dB, 0..MUSE_MIC_GAIN_MAX */
int muse_settings_brightness(void);     /* 10..100 */
int muse_settings_sleep_s(void);        /* 0 = never */
/* The alarm, in local time. Off means no wake source is armed at all. */
bool muse_settings_alarm_on(void);
int muse_settings_alarm_hour(void);     /* 0..23 */
int muse_settings_alarm_min(void);      /* 0..59 */
int muse_settings_alarm_days(void);     /* bit0 Sun .. bit6 Sat; 0 once, 0x7F daily */
bool muse_settings_wifi_on(void);
bool muse_settings_ble_on(void);
/* Which relay the proxy switch selects. 1 = CONFIG_MUSE_PROXY_API_URL /
 * CONFIG_MUSE_PROXY_VM_HOST, 2 = CONFIG_MUSE_PROXY2_API_URL /
 * CONFIG_MUSE_PROXY2_VM_HOST (the settings page's Server picker offers one
 * row per relay this build has configured, plus the direct default). */
#define MUSE_ENDPOINT_DIRECT  0
#define MUSE_ENDPOINT_RELAY_1 1
#define MUSE_ENDPOINT_RELAY_2 2

/* On: the account API and the VM host use a CONFIG_MUSE_PROXY*_* relay instead
 * of api.muse.ai and hatch.metaaivm.com. Off (the default) is a direct link. */
bool muse_settings_proxy(void);
/* The effective endpoint: MUSE_ENDPOINT_DIRECT while the switch is off, else
 * the relay the Server picker selected. app.c applies this to the endpoints. */
int muse_settings_proxy_level(void);
/* 1 or 2: the relay the picker last chose (kept while the switch is off, so
 * flipping the switch back on returns to it). */
int muse_settings_endpoint(void);

void muse_settings_wifi(char ssid[MUSE_SSID_MAX + 1], char pass[MUSE_PASS_MAX + 1]);
void muse_settings_hatch_host(char out[MUSE_HOST_MAX + 1]);
void muse_settings_hatch_vm(char out[MUSE_VM_MAX + 1]);
void muse_settings_hatch_token(char out[MUSE_TOKEN_MAX + 1]);
size_t muse_settings_hatch_token_len(void);

void muse_settings_set_volume(int pct);
void muse_settings_set_speaker_on(bool on);
void muse_settings_set_mic_gain(int db);
void muse_settings_set_brightness(int pct);
void muse_settings_set_sleep_s(int secs);
void muse_settings_set_alarm_on(bool on);

/* The local date of the last real alarm ring (the F-A1 stamp), persisted
 * so a deep-sleep boot can tell "today's alarm already rang" from "the
 * countdown woke us" (2026-12-06, P1 of the countdown-NVS review: the
 * RAM-only stamp was lost across deep sleep, so a countdown due in the
 * afternoon rang as ALARM 07:00 first). `year` is the full year (e.g.
 * 2026) and `yday` the full tm_yday (0-365); hour/minute the alarm's
 * HH:MM at the ring. The blob is 6 bytes, little-endian: year u16,
 * yday u16, hour u8, minute u8 (layout fixed 2026-12-07: the first
 * 4-byte form kept year and yday in one byte each, so its yday
 * truncated past Sep 13 and its year was tm_year -- a restored stamp
 * never matched. Load rejects any record that is not 6 bytes, so a
 * device that wrote the old form simply has no stamp until the next
 * real ring overwrites it in the new form). A console test ring
 * never writes it. */
void muse_settings_alarm_rung_save(int year, int yday, int hour, int min);
bool muse_settings_alarm_rung_load(int *year, int *yday, int *hour, int *min);
void muse_settings_set_alarm_hour(int hour);
void muse_settings_set_alarm_min(int min);
/* Both at once (the time picker page): one notification, one re-arm. */
void muse_settings_set_alarm_time(int hour, int min);
void muse_settings_set_alarm_days(int days);
/* The countdown's NVS record (2026-12-06, review M-1): a running or
 * paused countdown survives a reboot and a deep sleep, so one that
 * comes due while the device is off rings as a countdown. `state` is
 * MUSE_COUNTDOWN_SAVED_RUNNING (with the target epoch) or
 * MUSE_COUNTDOWN_SAVED_PAUSED (with the frozen remainder, seconds);
 * load returns false when no record exists. Clear erases the keys
 * (cancelled, or the ring ended). No listener notification: the input
 * task reads the record directly at boot. */
void muse_settings_countdown_save(uint8_t state, int64_t target,
                                  uint32_t remaining);
bool muse_settings_countdown_load(uint8_t *state, int64_t *target,
                                  uint32_t *remaining);
void muse_settings_countdown_clear(void);
void muse_settings_set_wifi_on(bool on);
void muse_settings_set_ble_on(bool on);
void muse_settings_set_proxy(bool on);
/* Pick a relay: MUSE_ENDPOINT_DIRECT turns the switch off, 1/2 turn it on and
 * select that relay. Notifies MUSE_SETTING_PROXY like the switch. */
void muse_settings_set_endpoint(int level);

/* Speech service. Empty url = use the endpoint compiled in from
 * CONFIG_MUSE_TTS_URL (which is empty in a public build). key and rate are
 * carried in the query string exactly as the service expects them, so a
 * shared secret does not have to be compiled into the firmware. */
#define MUSE_SPEECH_URL_MAX   127
#define MUSE_SPEECH_VOICE_MAX 47
#define MUSE_SPEECH_KEY_MAX   63
#define MUSE_SPEECH_RATE_MAX  7
void muse_settings_speech(char url[], size_t url_cap, char voice[], size_t voice_cap,
                          char key[], size_t key_cap, char rate[], size_t rate_cap);
void muse_settings_set_speech(const char *url, const char *voice, const char *key, const char *rate);
/* On: push-to-talk audio is transcribed by the local ASR gateway (/asr on
 * the speech server) and the text goes to Muse. Off (default): the voice
 * note goes to Muse for transcription. */
bool muse_settings_asr(void);
void muse_settings_set_asr(bool on);
/* A network name is remembered first among the saved ones and joined now;
 * an empty ssid forgets every saved network. */
void muse_settings_set_wifi(const char *ssid, const char *pass);
void muse_settings_set_hatch_host(const char *host);
void muse_settings_set_hatch_vm(const char *vm);
/* append=true adds to the stored token (for chunked BLE writes). */
esp_err_t muse_settings_set_hatch_token(const char *token, bool append);
