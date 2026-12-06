/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_countdown.h -- the countdown timer logic (no LVGL, no ESP-IDF).
 *
 * A one-shot countdown (user decision 2026-12-02, mockup v2): pick a
 * duration on the roller page (minutes 00-99, seconds 00-59), press
 * Start, and it counts down to zero. Pause freezes the remainder
 * (the button becomes Resume); Cancel drops back to the roller page.
 * When it reaches zero it rings through the alarm's own path -- the
 * RTC wakes the device, the ring overlay covers the screen, the Stop
 * button ends it after the same 6 s settle grace, it gives up after
 * 30 s, and it sounds the alarm's B tone (user decision 2026-12-02:
 * the same sound as the alarm, told apart on screen by the ring
 * page's "倒计时到了" line). It is one-shot: after the ring it never
 * re-arms, and the roller page remembers the last duration so the
 * next run is one tap on Start.
 *
 * The state lives in RAM while it runs, but a running or paused
 * countdown is also written to NVS (muse_settings_countdown_save,
 * 2026-12-06, review M-1): a reboot or a deep sleep no longer loses
 * it, so a countdown that comes due while the device is off rings as
 * a countdown -- never as the alarm, and never silently lost. The
 * record is (state, target epoch, frozen remainder); the last-set
 * duration is still RAM-only and comes back as the 05:00 default
 * after a reboot. Time is always an explicit parameter (the RTC
 * epoch the caller read), so the host test drives the whole state
 * machine with fake epochs and no clock: nothing here ticks on its
 * own, and nothing here touches the RTC chip -- the input task owns
 * the chip (muse_input.c) and asks this module for the target and
 * for the fire check.
 *
 * The RTC chip has one alarm register, shared with the daily alarm:
 * muse_countdown_slot_pick() is the pure rule the input task arms by
 * -- the slot always holds the earlier of the two targets, so a
 * countdown never loses the alarm and an alarm never loses a
 * countdown. A tie arms the alarm: the poll prefers the alarm too,
 * so the countdown (still pending) rings right after the alarm ring
 * ends instead of the alarm being skipped for the day.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define MUSE_COUNTDOWN_MIN_MAX 99u   /* roller range, minutes */
#define MUSE_COUNTDOWN_SEC_MAX 59u   /* roller range, seconds */
#define MUSE_COUNTDOWN_DEFAULT_S 300u /* 05:00, the mockup's first-open value */

typedef enum {
    MUSE_COUNTDOWN_IDLE = 0, /* nothing running; the roller page shows the duration */
    MUSE_COUNTDOWN_RUNNING,  /* target set, counting down */
    MUSE_COUNTDOWN_PAUSED,   /* frozen at remaining_s, Resume re-arms it */
    MUSE_COUNTDOWN_FIRED,    /* target reached; the ring is running or about to */
} muse_countdown_state_t;

typedef struct {
    muse_countdown_state_t state;
    uint32_t duration_s;  /* last set duration, kept across runs (RAM only) */
    time_t target;        /* RUNNING: the epoch it fires at; else 0 */
    uint32_t remaining_s; /* PAUSED: the frozen remainder; else 0 */
} muse_countdown_t;

void muse_countdown_init(muse_countdown_t *cd);

/* Minutes 0..99, seconds 0..59 (clamped). Only the duration changes: a
 * running countdown keeps its target, so this is safe to call any time;
 * the roller page only calls it while IDLE. */
void muse_countdown_set_duration(muse_countdown_t *cd, uint32_t minutes,
                                 uint32_t seconds);
uint32_t muse_countdown_duration_s(const muse_countdown_t *cd);

/* IDLE -> RUNNING, target = now + duration. False when the duration is
 * 00:00 (Start on an empty roller does nothing) or from any other state
 * (Resume is the way back from PAUSED). */
bool muse_countdown_start(muse_countdown_t *cd, time_t now);

/* RUNNING -> PAUSED, freezing the remainder; returns it. A pause at or
 * past the target fires instead (FIRED, returns 0): the ring, not a
 * zero-length pause, is what the user gets. No-op from any other state. */
uint32_t muse_countdown_pause(muse_countdown_t *cd, time_t now);

/* PAUSED -> RUNNING, target = now + the frozen remainder. False from any
 * other state. */
bool muse_countdown_resume(muse_countdown_t *cd, time_t now);

/* Any state -> IDLE, target and remainder cleared, duration kept: the
 * roller page still shows the last duration, so the next run is one
 * tap on Start. */
void muse_countdown_cancel(muse_countdown_t *cd);

/* The poll's fire check: RUNNING and now >= target -> FIRED (target
 * consumed) and true, once. False otherwise, and a no-op from any
 * other state. */
bool muse_countdown_fire(muse_countdown_t *cd, time_t now);

/* FIRED -> IDLE, called when the ring ends. */
void muse_countdown_ring_done(muse_countdown_t *cd);

/* Seconds left: RUNNING counts the target down (0 once past it), PAUSED
 * is the frozen remainder, FIRED is 0, IDLE is the set duration (what
 * the roller page shows). */
uint32_t muse_countdown_remaining(const muse_countdown_t *cd, time_t now);

/* The NVS record (muse_settings_countdown_save/load, 2026-12-06,
 * review M-1): what a running or paused countdown is saved as, so a
 * reboot or a deep sleep can rebuild it. NONE means no record (the
 * countdown was cancelled or its ring ended, and the keys are erased);
 * it is never written. */
#define MUSE_COUNTDOWN_SAVED_NONE 0u
#define MUSE_COUNTDOWN_SAVED_RUNNING 1u /* + target epoch */
#define MUSE_COUNTDOWN_SAVED_PAUSED 2u  /* + frozen remainder, seconds */

/* What a boot-time restore did with the saved record. */
typedef enum {
    MUSE_COUNTDOWN_RESTORE_NONE = 0, /* no record, invalid, or not fresh */
    MUSE_COUNTDOWN_RESTORE_RUNNING,  /* target in the future: re-arm it */
    MUSE_COUNTDOWN_RESTORE_FIRED,    /* target already reached: ring now */
    MUSE_COUNTDOWN_RESTORE_PAUSED,   /* frozen remainder restored */
} muse_countdown_restore_t;

/* Rebuild a fresh countdown from its NVS record. Only an IDLE struct
 * restores -- a live countdown is never clobbered -- and a record
 * that cannot be a real countdown is refused (a running target of 0
 * or absurdly far out, a paused remainder of 0 or over the 99:59
 * roller maximum). A running target already reached becomes FIRED,
 * so the ring is owed rather than lost; the duration is not in the
 * record and stays whatever the struct already holds. */
muse_countdown_restore_t muse_countdown_restore(muse_countdown_t *cd,
                                                uint8_t saved_state,
                                                time_t saved_target,
                                                uint32_t saved_remaining,
                                                time_t now);

/* The live target for the RTC slot, or 0 when nothing is running. */
time_t muse_countdown_target(const muse_countdown_t *cd);
muse_countdown_state_t muse_countdown_state(const muse_countdown_t *cd);

/* "MM:SS", minutes uncapped (99:59 is the roller's most, the format
 * holds more). `buf` needs 6 bytes. */
void muse_countdown_format_mmss(uint32_t seconds, char *buf, size_t len);

/* Which target the RTC slot holds: the earlier of the two, or NONE when
 * neither is set. A tie picks the alarm (see the header note). `now` is
 * only used to floor the arm at 2 s -- a target already past still arms
 * 2 s out, and the poll's clock check fires it sooner anyway. When a
 * pick is made, `*out_seconds` (when non-NULL) is the arm distance. */
typedef enum {
    MUSE_SLOT_NONE = 0,
    MUSE_SLOT_ALARM,
    MUSE_SLOT_COUNTDOWN,
} muse_slot_pick_t;

muse_slot_pick_t muse_countdown_slot_pick(time_t alarm_target,
                                          time_t cd_target, time_t now,
                                          uint32_t *out_seconds);
