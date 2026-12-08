# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Host checks for the alarm ring's stop path (1.5.4b review A-11).

Compiles the real `alarm_start()`, `muse_input_alarm_stop()` and the
ring-stop branch of `input_task()` out of `muse_input.c` against a fake
clock and a fake board, and checks:

- the Stop button waits out the same 6 s panel-settling grace as the
  keys (refused inside the grace, stops at exactly 6 s);
- only a NEW key press stops a ring: a press that was already down when
  the ring started, or one that started inside the grace and stays held
  past it, never stops it -- it must be released and pressed again;
- a fresh talk edge after the grace stops the ring, and so does a
  non-talk key (bezel path) even inside the grace, as written.

`alarm_stop()` itself is stubbed (it counts calls and clears the ring):
the point here is the stop *decision*, not the re-arm that follows it.
The A-10 ordering (ring timestamp written before the ringing flag) is
pinned by a source assertion, since the race it closes is not
observable from the host.

R-3 (2026-11-22) is pinned behaviourally too, against a controllable
clock: a console test ring (`alarm_start("console")`) stamps nothing,
so the day's real alarm still arms; a real ring stamps the date and
the (h, m), and moving the alarm later the same day re-arms today,
while an unchanged time keeps the F-A1 skip (a clock jump back over
a ring that already fired still cannot ring twice).

2026-12-02 (the Clock page): `alarm_start()` split into
`alarm_start_kind(why, is_countdown)` plus a thin wrapper, and
`alarm_arm_next()` no longer arms the chip itself -- it records the
target and the slot sync (`rtc_slot_sync()`) arms the earlier of the
alarm and the countdown. The A-10 check reads `alarm_start_kind`
now, and the harness extracts `rtc_slot_sync` too, with the real
`muse_countdown.c` linked in (no countdown is running in these
scenarios, so the slot always picks the alarm).

2026-12-07 (P1 layout fix): the F-A1 stamp's NVS blob went from 4
bytes to 6 (year u16 + yday u16, little-endian), because the 4-byte
form stored tm_year and a 1-byte yday, so a restored stamp never
matched after a deep-sleep boot. `test_alarm_rung_nvs_roundtrip`
compiles the REAL save/load out of `muse_settings.c` against a fake
NVS blob store and checks the whole save -> load -> restore ->
today chain, including the Dec 6 case that caught the bug.
"""
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
INPUT = ROOT / "components" / "muse" / "muse_input.c"
SETTINGS = ROOT / "components" / "muse" / "muse_settings.c"

GRACE_US = 6_000_000

# The harness shared by both tests in this file, split in three:
# the fakes for the clock, board, RTC and alarm settings
# (HARNESS_PROLOGUE), the alarm state the extracted code shares
# plus the reset/mk_time helpers (HARNESS_TAIL), and the alarm_rung
# save/load pair in between. Each test supplies its own pair:
# no-op stubs in the stop-path test (the boot restore is out of
# scope there), the real functions from muse_settings.c against a
# fake NVS blob store in the round-trip test.
HARNESS_PROLOGUE = r"""#define _POSIX_C_SOURCE 200809L   /* localtime_r, under -std=c11 */
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "muse_countdown.h"

/* ---- fakes: a controllable clock, board and RTC ---- */
static int64_t fake_now_us;
static int64_t esp_timer_get_time(void) { return fake_now_us; }
static void esp_logi(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
#define ESP_LOGI esp_logi
#define ESP_LOGW esp_logi
#define TAG "muse_input"

typedef int esp_err_t;
#define ESP_OK 0
static const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "OK";
}
#define ALARM_DAYS_DAILY 0x7F
static const char *const WEEKDAY_NAMES[7] =
    {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static bool fake_talk_down;
static bool fake_talk_down_fn(void) { return fake_talk_down; }
typedef struct { bool (*talk_down)(void); } muse_board_t;
static muse_board_t fake_board = { fake_talk_down_fn };
#define muse_board (&fake_board)

/* Controllable clock for the R-3 arm checks (the stop-path tests
 * above leave it off, so muse_rtc_now() stays false there). */
static bool fake_rtc_ok;
static time_t fake_rtc_now;
static bool muse_rtc_now(time_t *out)
{
    if (!fake_rtc_ok) {
        return false;
    }
    *out = fake_rtc_now;
    return true;
}
static bool muse_rtc_present(void) { return true; }
static int fake_alarm_h = 7;
static int fake_alarm_m = 0;
static bool fake_alarm_on = true;
static bool muse_settings_alarm_on(void) { return fake_alarm_on; }
static int muse_rtc_arm_wakeup_in(uint32_t secs)
{
    (void)secs;
    return ESP_OK;
}
static int muse_rtc_arm_wakeup_weekly(uint32_t secs)
{
    (void)secs;
    return ESP_OK;
}
static int muse_rtc_disarm(void) { return ESP_OK; }
static void set_asleep(bool asleep, const char *why) { (void)asleep; (void)why; }
static void muse_state_poke(void) {}
/* 2026-12-06 (M-2): alarm_start_kind() reads this (32524b6 added
 * `s_ring_grace = muse_state_asleep()`). The fake says the ring
 * began with the screen dark, which is the scenario these tests
 * pin: the 6 s settle grace applies. */
static bool muse_state_asleep(void) { return true; }
static void muse_state_set_caption(const char *fmt, ...) { (void)fmt; }
static int muse_settings_alarm_hour(void) { return fake_alarm_h; }
static int muse_settings_alarm_min(void) { return fake_alarm_m; }
static int muse_settings_alarm_days(void) { return 0x7F; }
"""


HARNESS_STUBS = r"""/* 2026-12-06 (P1): alarm_start_kind() now persists the F-A1 stamp and the
 * boot path reads it back; these two are the host stubs for that pair. */
static void muse_settings_alarm_rung_save(int year, int yday, int hour, int min)
{
    (void)year; (void)yday; (void)hour; (void)min;
}
static bool __attribute__((unused)) muse_settings_alarm_rung_load(int *year, int *yday, int *hour, int *min)
{
    (void)year; (void)yday; (void)hour; (void)min;
    return false;
}

"""


HARNESS_TAIL = r"""/* ---- the alarm state the extracted code shares ---- */
#define GRACE_US 6000000
#define ALARM_TOUCH_GRACE_US (6LL * 1000 * 1000)
#define ALARM_RING_US (30LL * 1000 * 1000)
#define MUSE_BTN_TALK_PRESS   (1u << 0)
#define MUSE_BTN_TALK_RELEASE (1u << 1)
#define MUSE_BTN_AUX_PRESS    (1u << 2)
#define MUSE_BTN_AUX_RELEASE  (1u << 3)
#define MUSE_BTN_UP           (1u << 4)
#define MUSE_BTN_DOWN         (1u << 5)
#define MUSE_BTN_LEFT         (1u << 6)
#define MUSE_BTN_RIGHT        (1u << 7)
#define MUSE_BTN_ENTER        (1u << 8)
#define MUSE_BTN_ESCAPE       (1u << 9)
#define MUSE_BTN_POWER_PRESS  (1u << 10)
#define MUSE_BTN_POWER_RELEASE (1u << 11)
#define MUSE_BTN_POWER_LONG   (1u << 12)
#define MUSE_BTN_SPEAKER_PRESS (1u << 13)
#define MUSE_BTN_SPEAKER_RELEASE (1u << 14)
#define ALARM_STOP_BITS (MUSE_BTN_TALK_PRESS | MUSE_BTN_AUX_PRESS | MUSE_BTN_UP | MUSE_BTN_DOWN | \
                         MUSE_BTN_LEFT | MUSE_BTN_RIGHT | MUSE_BTN_ENTER | MUSE_BTN_ESCAPE | \
                         MUSE_BTN_POWER_PRESS | MUSE_BTN_SPEAKER_PRESS)

static bool s_alarm_ringing;
static bool s_ring_grace;   /* 2026-12-06 (M-2): alarm_start_kind() sets this */
static int64_t s_alarm_ring_us;
static int64_t s_alarm_sfx_us;
static int64_t s_alarm_quiet_us;
static time_t s_alarm_target;
static int s_alarm_last_rung_year = -1;
static int s_alarm_last_rung_yday = -1;
static int s_alarm_last_rung_h = -1;
static int s_alarm_last_rung_m = -1;
static bool s_talk_down_seen;
static int alarm_stop_calls;
/* 2026-12-02: the slot sync's shared state (the countdown itself is
 * the real one, linked in below; it stays idle in these scenarios). */
static muse_countdown_t s_countdown;
static bool s_alarm_weekly;
static bool s_ring_is_countdown;

/* alarm_stop() stubbed: the decision is what this pins, not the re-arm. */
static void __attribute__((unused)) alarm_stop(const char *why) { (void)why; alarm_stop_calls++; s_alarm_ringing = false; }
static void reset_alarm(void) {
    s_alarm_ringing = false;
    s_alarm_ring_us = 0;
    s_alarm_sfx_us = 0;
    s_alarm_quiet_us = 0;
    s_alarm_target = 0;
    s_alarm_last_rung_year = -1;
    s_alarm_last_rung_yday = -1;
    s_alarm_last_rung_h = -1;
    s_alarm_last_rung_m = -1;
    s_talk_down_seen = false;
    s_alarm_weekly = false;
    s_ring_is_countdown = false;
    muse_countdown_init(&s_countdown);
    alarm_stop_calls = 0;
}

/* 2026-11-22 (a Sunday) at h:m local -- the R-3 scenarios all run on
 * one day, so mktime/localtime_r round-trip in whatever TZ the host
 * runs in. */
static time_t __attribute__((unused)) mk_time(int day, int h, int m) {
    struct tm tm = {0};
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 10;
    tm.tm_mday = day;
    tm.tm_hour = h;
    tm.tm_min = m;
    tm.tm_isdst = -1;
    return mktime(&tm);
}
"""


def function(source, ret, name):
    """The `ret name(...) { ... }` definition, braces matched."""
    match = re.search(r"(?:static )?" + ret + r" " + name + r"\([^)]*\)\s*\{", source)
    start, pos, depth = match.start(), match.end(), 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos]


def ring_branch(source):
    """The `if (s_alarm_ringing) { ... }` stop branch of input_task()."""
    anchor = source.index("/* Waking the display makes the CST816S report one phantom press")
    start = source.rindex("if (s_alarm_ringing) {", 0, anchor)
    pos, depth = source.index("{", start) + 1, 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[start:pos]


class AlarmStopTest(unittest.TestCase):
    def test_alarm_stop_paths(self):
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or not shutil.which(cc[0]):
            self.skipTest("C compiler unavailable")
        source = INPUT.read_text()

        # A-10: the ring timestamp is written before the ringing flag, so
        # the LVGL thread can never read a fresh flag with a stale time.
        # (2026-12-02: the body moved into alarm_start_kind; the
        # alarm_start wrapper only forwards to it.)
        start = function(source, "void", "alarm_start_kind")
        self.assertLess(start.index("s_alarm_ring_us = "),
                        start.index("s_alarm_ringing = true;"))
        branch = ring_branch(source)
        self.assertIn("const bool held_edge = held_now && !s_talk_down_seen;", branch)
        self.assertIn("(held_edge && !grace)", branch)

        code = HARNESS_PROLOGUE + HARNESS_STUBS + HARNESS_TAIL
        # Order matters (C11, no implicit declarations): the kind
        # before its wrapper, the slot sync before the arm that calls it.
        code += function(source, "void", "alarm_start_kind") + "\n"
        code += function(source, "void", "alarm_start") + "\n"
        code += function(source, "void", "rtc_slot_sync") + "\n"
        code += function(source, "void", "alarm_arm_next") + "\n"
        code += function(source, "bool", "muse_input_alarm_stop") + "\n"
        code += function(source, "bool", "muse_input_alarm_ringing") + "\n"
        code += """
static void ring_key_poll(unsigned ev, unsigned touch, int64_t now_us)
{
""" + branch + """
}
"""
        code += r"""
int main(void) {
    /* The Stop button: refused inside the grace, stops at exactly 6 s. */
    reset_alarm();
    fake_now_us = 1000000; fake_talk_down = false;
    alarm_start("test");
    assert(muse_input_alarm_ringing() && s_alarm_ring_us == 1000000 && alarm_stop_calls == 0);
    fake_now_us = 1000000 + 5999999;
    assert(!muse_input_alarm_stop() && muse_input_alarm_ringing() && alarm_stop_calls == 0);
    fake_now_us = 1000000 + 6000000;
    assert(muse_input_alarm_stop() && !muse_input_alarm_ringing() && alarm_stop_calls == 1);
    assert(!muse_input_alarm_stop() && alarm_stop_calls == 1);

    /* A press already down when the ring starts (the wake-up phantom):
     * held past the grace, it never stops the ring. */
    reset_alarm();
    fake_now_us = 10000000; fake_talk_down = true;
    alarm_start("test");
    assert(s_talk_down_seen);
    ring_key_poll(0, 0, 17000000);
    assert(muse_input_alarm_ringing() && alarm_stop_calls == 0);

    /* A press that starts inside the grace and stays held past it: still
     * no stop. Only a release followed by a fresh press stops the ring. */
    reset_alarm();
    fake_now_us = 20000000; fake_talk_down = false;
    alarm_start("test");
    fake_talk_down = true;
    ring_key_poll(0, 0, 22000000);
    assert(muse_input_alarm_ringing() && alarm_stop_calls == 0);
    ring_key_poll(0, 0, 27000000);
    assert(muse_input_alarm_ringing() && alarm_stop_calls == 0);
    fake_talk_down = false;
    ring_key_poll(0, 0, 27500000);
    assert(muse_input_alarm_ringing() && alarm_stop_calls == 0);
    fake_talk_down = true;
    ring_key_poll(0, 0, 28000000);
    assert(!muse_input_alarm_ringing() && alarm_stop_calls == 1);

    /* A fresh talk edge after the grace stops the ring; the same edge
     * inside the grace does not. */
    reset_alarm();
    fake_now_us = 30000000; fake_talk_down = false;
    alarm_start("test");
    ring_key_poll(MUSE_BTN_TALK_PRESS, 0, 37000000);
    assert(!muse_input_alarm_ringing() && alarm_stop_calls == 1);
    reset_alarm();
    fake_now_us = 40000000; fake_talk_down = false;
    alarm_start("test");
    ring_key_poll(MUSE_BTN_TALK_PRESS, 0, 42000000);
    assert(muse_input_alarm_ringing() && alarm_stop_calls == 0);

    /* A non-talk key counts at once, even inside the grace (bezel path). */
    reset_alarm();
    fake_now_us = 50000000; fake_talk_down = false;
    alarm_start("test");
    ring_key_poll(MUSE_BTN_AUX_PRESS, 0, 51000000);
    assert(!muse_input_alarm_ringing() && alarm_stop_calls == 1);

    /* R-3 (2026-11-22): a console test ring stamps nothing, so the
     * day's real alarm still arms. */
    reset_alarm();
    fake_rtc_ok = true; fake_rtc_now = mk_time(22, 6, 30);
    fake_alarm_h = 7; fake_alarm_m = 0;
    alarm_start("console");
    assert(s_alarm_last_rung_yday == -1 && s_alarm_last_rung_h == -1 &&
           s_alarm_last_rung_m == -1);
    alarm_arm_next();
    assert(s_alarm_target == mk_time(22, 7, 0));

    /* A real 07:00 ring stamps date + time; moving the alarm to 09:00
     * at 08:00 re-arms today 09:00. */
    reset_alarm();
    fake_rtc_now = mk_time(22, 6, 30); fake_alarm_h = 7; fake_alarm_m = 0;
    alarm_start("clock");
    assert(s_alarm_last_rung_yday >= 0);
    assert(s_alarm_last_rung_h == 7 && s_alarm_last_rung_m == 0);
    fake_rtc_now = mk_time(22, 8, 0); fake_alarm_h = 9; fake_alarm_m = 0;
    alarm_arm_next();
    assert(s_alarm_target == mk_time(22, 9, 0));

    /* Same ring, no time change: 08:00 re-arm skips today and arms
     * tomorrow 07:00. */
    reset_alarm();
    fake_rtc_now = mk_time(22, 6, 30); fake_alarm_h = 7; fake_alarm_m = 0;
    alarm_start("clock");
    fake_rtc_now = mk_time(22, 8, 0);
    alarm_arm_next();
    assert(s_alarm_target == mk_time(23, 7, 0));

    /* And the F-A1 protection itself still holds with the time
     * unchanged: after the 07:00 ring, the clock jumping back to
     * 06:00 the same day must NOT re-arm today 07:00. */
    reset_alarm();
    fake_rtc_now = mk_time(22, 6, 30); fake_alarm_h = 7; fake_alarm_m = 0;
    alarm_start("clock");
    fake_rtc_now = mk_time(22, 6, 0);
    alarm_arm_next();
    assert(s_alarm_target == mk_time(23, 7, 0));

    printf("alarm stop paths OK (grace=%d us)\n", GRACE_US);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)
            (path / "check.c").write_text(code)
            subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "components" / "muse"),
                            str(path / "check.c"),
                            str(ROOT / "components" / "muse" / "muse_countdown.c"),
                            "-o", str(path / "check")],
                           check=True)
            subprocess.run([str(path / "check")], check=True)

    def test_alarm_rung_nvs_roundtrip(self):
        """The F-A1 stamp's NVS round trip (P1 layout fix, 2026-12-07).

        The 2026-12-06 4-byte blob was broken two ways at once: the
        save call passed tm_year (126) while every consumer expects
        the full year (2026), and yday (0-365) was stored in one byte,
        so Dec 6 (yday 339) came back as 83. After a deep-sleep boot
        alarm_rung_today() was always false and the P1 fix did
        nothing. This compiles the REAL muse_settings_alarm_rung_save
        and load out of muse_settings.c against a fake NVS blob store
        -- not the no-op stubs the stop-path test uses, which is
        exactly why the round trip was uncovered -- plus the real
        alarm_rung_restore / alarm_rung_today and alarm_start_kind
        out of muse_input.c, and checks save -> load -> restore ->
        today end to end, including the call site (a real ring must
        save the full year), the yday byte boundary, the cross-year
        cases, and the old 4-byte record being refused.
        """
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or not shutil.which(cc[0]):
            self.skipTest("C compiler unavailable")
        source = INPUT.read_text()
        settings = SETTINGS.read_text()

        code = HARNESS_PROLOGUE
        code += r"""
/* ---- fake NVS: one blob slot, byte-exact ---- */
typedef int nvs_handle_t;
static nvs_handle_t s_nvs = 1;
static uint8_t fake_blob[64];
static size_t fake_blob_len = 0;
static bool fake_blob_present = false;
static esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t length)
{
    (void)h;
    assert(strcmp(key, "alarm_rung") == 0);
    assert(length <= sizeof(fake_blob));
    memcpy(fake_blob, value, length);
    fake_blob_len = length;
    fake_blob_present = true;
    return ESP_OK;
}
static esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out_value, size_t *length)
{
    (void)h;
    assert(strcmp(key, "alarm_rung") == 0);
    if (!fake_blob_present) {
        return 1;   /* ESP_ERR_NVS_NOT_FOUND */
    }
    if (*length < fake_blob_len) {
        return 1;   /* too small: the real NVS reports invalid length */
    }
    memcpy(out_value, fake_blob, fake_blob_len);
    *length = fake_blob_len;
    return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
/* Seed the slot directly (the old 4-byte form, or no record at all). */
static void fake_blob_seed(const uint8_t *b, size_t len)
{
    if (len == 0) {
        fake_blob_present = false;
        fake_blob_len = 0;
        return;
    }
    assert(len <= sizeof(fake_blob));
    memcpy(fake_blob, b, len);
    fake_blob_len = len;
    fake_blob_present = true;
}
"""
        # The real codec, extracted from muse_settings.c (order matters:
        # the fakes above must be declared before it, and it before the
        # restore that calls load and the ring that calls save).
        code += function(settings, "void", "muse_settings_alarm_rung_save") + "\n"
        code += function(settings, "bool", "muse_settings_alarm_rung_load") + "\n"
        code += HARNESS_TAIL
        code += function(source, "void", "alarm_start_kind") + "\n"
        code += function(source, "void", "alarm_start") + "\n"
        code += function(source, "void", "rtc_slot_sync") + "\n"
        code += function(source, "void", "alarm_arm_next") + "\n"
        code += function(source, "void", "alarm_rung_restore") + "\n"
        code += function(source, "bool", "alarm_rung_today") + "\n"
        code += r"""
/* A local date at h:m -- mktime/localtime_r round-trip in whatever
 * TZ the host runs in, so the yday values below are the calendar's,
 * not the host's. */
static time_t mk_date(int year, int mon0, int day, int h, int m) {
    struct tm tm = {0};
    tm.tm_year = year - 1900; tm.tm_mon = mon0; tm.tm_mday = day;
    tm.tm_hour = h; tm.tm_min = m; tm.tm_isdst = -1;
    return mktime(&tm);
}
static int day_yday(time_t t) {
    struct tm lt;
    localtime_r(&t, &lt);
    return lt.tm_yday;
}

int main(void) {
    int y, d, h, m;
    /* The calendar facts this pins (2026 is not a leap year). */
    assert(day_yday(mk_date(2026, 11, 6, 8, 0)) == 339);
    assert(day_yday(mk_date(2027, 0, 1, 8, 0)) == 0);
    assert(day_yday(mk_date(2026, 8, 13, 8, 0)) == 255);
    assert(day_yday(mk_date(2026, 8, 14, 8, 0)) == 256);
    assert(day_yday(mk_date(2026, 11, 31, 8, 0)) == 364);

    /* 1. The P1 scenario end to end: a real 07:00 ring on Dec 6 saves
     * the stamp; a reboot restores it; the day still counts. */
    reset_alarm();
    fake_rtc_ok = true; fake_rtc_now = mk_date(2026, 11, 6, 6, 30);
    fake_alarm_h = 7; fake_alarm_m = 0; fake_talk_down = false;
    alarm_start("clock");
    /* The blob on the wire is the 6-byte layout: year u16 LE,
     * yday u16 LE, hour, minute. */
    assert(fake_blob_present && fake_blob_len == 6);
    assert(fake_blob[0] == 0xEA && fake_blob[1] == 0x07);  /* 2026 */
    assert(fake_blob[2] == 0x53 && fake_blob[3] == 0x01);  /* 339 */
    assert(fake_blob[4] == 7 && fake_blob[5] == 0);
    /* The reboot: RAM statics back to -1, then restore. */
    reset_alarm();
    alarm_rung_restore();
    assert(s_alarm_last_rung_year == 2026 && s_alarm_last_rung_yday == 339 &&
           s_alarm_last_rung_h == 7 && s_alarm_last_rung_m == 0);
    assert(alarm_rung_today(mk_date(2026, 11, 6, 8, 0)));
    assert(!alarm_rung_today(mk_date(2026, 11, 7, 8, 0)));

    /* The restored stamp gates alarm_arm_next's skip too: a clock
     * jump back to 06:00 the same day must NOT re-arm today 07:00. */
    fake_rtc_now = mk_date(2026, 11, 6, 6, 0);
    alarm_arm_next();
    assert(s_alarm_target == mk_date(2026, 11, 7, 7, 0));

    /* 2. Jan 1 (yday 0): a New Year's Day ring counts that day
     * only -- and the other way, a Dec 31 ring does not carry
     * into Jan 1. */
    reset_alarm();
    muse_settings_alarm_rung_save(2027, 0, 7, 0);
    reset_alarm();
    alarm_rung_restore();
    assert(s_alarm_last_rung_year == 2027 && s_alarm_last_rung_yday == 0);
    assert(alarm_rung_today(mk_date(2027, 0, 1, 8, 0)));
    assert(!alarm_rung_today(mk_date(2026, 11, 31, 8, 0)));
    reset_alarm();
    muse_settings_alarm_rung_save(2026, 364, 7, 0);
    reset_alarm();
    alarm_rung_restore();
    assert(s_alarm_last_rung_year == 2026 && s_alarm_last_rung_yday == 364);
    assert(alarm_rung_today(mk_date(2026, 11, 31, 8, 0)));
    assert(!alarm_rung_today(mk_date(2027, 0, 1, 8, 0)));

    /* 3. The yday byte boundary: 255 and 256 both survive the
     * round trip (the old 1-byte yday truncated 256 to 0). */
    reset_alarm();
    muse_settings_alarm_rung_save(2026, 255, 7, 0);
    reset_alarm();
    alarm_rung_restore();
    assert(s_alarm_last_rung_yday == 255);
    assert(alarm_rung_today(mk_date(2026, 8, 13, 8, 0)));
    reset_alarm();
    muse_settings_alarm_rung_save(2026, 256, 7, 0);
    reset_alarm();
    alarm_rung_restore();
    assert(s_alarm_last_rung_yday == 256);
    assert(alarm_rung_today(mk_date(2026, 8, 14, 8, 0)));

    /* 4. The old 4-byte record is refused, not misread: a device
     * that wrote it has no stamp until the next real ring. The
     * out-parameters are left alone on refusal. */
    reset_alarm();
    {
        const uint8_t old[4] = {126, 83, 7, 0};  /* 2026-12-06, old form */
        fake_blob_seed(old, sizeof(old));
    }
    y = d = h = m = -7;
    assert(!muse_settings_alarm_rung_load(&y, &d, &h, &m));
    assert(y == -7 && d == -7 && h == -7 && m == -7);
    alarm_rung_restore();
    assert(s_alarm_last_rung_year == -1 && s_alarm_last_rung_yday == -1);
    assert(!alarm_rung_today(mk_date(2026, 11, 6, 8, 0)));

    /* 5. No record at all: load is false, restore is a no-op. */
    reset_alarm();
    fake_blob_seed(NULL, 0);
    y = d = h = m = -7;
    assert(!muse_settings_alarm_rung_load(&y, &d, &h, &m));
    assert(y == -7 && d == -7 && h == -7 && m == -7);
    alarm_rung_restore();
    assert(s_alarm_last_rung_year == -1);
    assert(!alarm_rung_today(mk_date(2026, 11, 6, 8, 0)));

    printf("alarm rung nvs roundtrip OK\n");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)
            (path / "check.c").write_text(code)
            subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "components" / "muse"),
                            str(path / "check.c"),
                            str(ROOT / "components" / "muse" / "muse_countdown.c"),
                            "-o", str(path / "check")],
                           check=True)
            subprocess.run([str(path / "check")], check=True)


if __name__ == "__main__":
    unittest.main()
