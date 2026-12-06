/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_countdown.c -- the countdown timer logic (see muse_countdown.h).
 *
 * Pure logic: no LVGL, no ESP-IDF, no clock of its own. Every function
 * that needs "now" takes it as a parameter, so the host test drives
 * the state machine with fake epochs.
 */
#include "muse_countdown.h"

#include <stdio.h>

void muse_countdown_init(muse_countdown_t *cd)
{
    cd->state = MUSE_COUNTDOWN_IDLE;
    cd->duration_s = MUSE_COUNTDOWN_DEFAULT_S;
    cd->target = 0;
    cd->remaining_s = 0;
}

void muse_countdown_set_duration(muse_countdown_t *cd, uint32_t minutes,
                                 uint32_t seconds)
{
    if (minutes > MUSE_COUNTDOWN_MIN_MAX) {
        minutes = MUSE_COUNTDOWN_MIN_MAX;
    }
    if (seconds > MUSE_COUNTDOWN_SEC_MAX) {
        seconds = MUSE_COUNTDOWN_SEC_MAX;
    }
    cd->duration_s = minutes * 60u + seconds;
}

uint32_t muse_countdown_duration_s(const muse_countdown_t *cd)
{
    return cd->duration_s;
}

bool muse_countdown_start(muse_countdown_t *cd, time_t now)
{
    if (cd->state != MUSE_COUNTDOWN_IDLE || cd->duration_s == 0) {
        return false;
    }
    cd->target = now + (time_t)cd->duration_s;
    cd->remaining_s = 0;
    cd->state = MUSE_COUNTDOWN_RUNNING;
    return true;
}

uint32_t muse_countdown_pause(muse_countdown_t *cd, time_t now)
{
    if (cd->state != MUSE_COUNTDOWN_RUNNING) {
        return 0;
    }
    if (now >= cd->target) {
        /* Paused on the target itself: the ring, not a zero-length
         * pause. The poll fires it from FIRED. */
        cd->target = 0;
        cd->remaining_s = 0;
        cd->state = MUSE_COUNTDOWN_FIRED;
        return 0;
    }
    cd->remaining_s = (uint32_t)(cd->target - now);
    cd->target = 0;
    cd->state = MUSE_COUNTDOWN_PAUSED;
    return cd->remaining_s;
}

bool muse_countdown_resume(muse_countdown_t *cd, time_t now)
{
    if (cd->state != MUSE_COUNTDOWN_PAUSED) {
        return false;
    }
    cd->target = now + (time_t)cd->remaining_s;
    cd->remaining_s = 0;
    cd->state = MUSE_COUNTDOWN_RUNNING;
    return true;
}

void muse_countdown_cancel(muse_countdown_t *cd)
{
    cd->state = MUSE_COUNTDOWN_IDLE;
    cd->target = 0;
    cd->remaining_s = 0;
}

bool muse_countdown_fire(muse_countdown_t *cd, time_t now)
{
    if (cd->state != MUSE_COUNTDOWN_RUNNING || now < cd->target) {
        return false;
    }
    cd->target = 0;
    cd->remaining_s = 0;
    cd->state = MUSE_COUNTDOWN_FIRED;
    return true;
}

void muse_countdown_ring_done(muse_countdown_t *cd)
{
    if (cd->state == MUSE_COUNTDOWN_FIRED) {
        cd->state = MUSE_COUNTDOWN_IDLE;
    }
}

muse_countdown_restore_t muse_countdown_restore(muse_countdown_t *cd,
                                                uint8_t saved_state,
                                                time_t saved_target,
                                                uint32_t saved_remaining,
                                                time_t now)
{
    if (cd == NULL || cd->state != MUSE_COUNTDOWN_IDLE) {
        return MUSE_COUNTDOWN_RESTORE_NONE;
    }
    if (saved_state == MUSE_COUNTDOWN_SAVED_RUNNING) {
        /* A countdown is at most 99:59 out when it is saved, and the
         * clock only moves forward across a reboot: a target further
         * than a week out cannot be a real one (a clock jump back
         * that far would have broken the alarm too). */
        if (saved_target <= 0 ||
            saved_target > now + (time_t)(7 * 24 * 60 * 60)) {
            return MUSE_COUNTDOWN_RESTORE_NONE;
        }
        if (saved_target > now) {
            cd->target = saved_target;
            cd->remaining_s = 0;
            cd->state = MUSE_COUNTDOWN_RUNNING;
            return MUSE_COUNTDOWN_RESTORE_RUNNING;
        }
        /* Already reached while the device was off: the ring is owed,
         * not lost -- the caller rings it as a countdown. */
        cd->target = 0;
        cd->remaining_s = 0;
        cd->state = MUSE_COUNTDOWN_FIRED;
        return MUSE_COUNTDOWN_RESTORE_FIRED;
    }
    if (saved_state == MUSE_COUNTDOWN_SAVED_PAUSED) {
        /* A frozen remainder is a duration, so the roller's 99:59
         * maximum is an exact bound; 0 never pauses (a pause on the
         * target fires instead). */
        if (saved_remaining == 0 ||
            saved_remaining > MUSE_COUNTDOWN_MIN_MAX * 60u + MUSE_COUNTDOWN_SEC_MAX) {
            return MUSE_COUNTDOWN_RESTORE_NONE;
        }
        cd->target = 0;
        cd->remaining_s = saved_remaining;
        cd->state = MUSE_COUNTDOWN_PAUSED;
        return MUSE_COUNTDOWN_RESTORE_PAUSED;
    }
    return MUSE_COUNTDOWN_RESTORE_NONE;
}

uint32_t muse_countdown_remaining(const muse_countdown_t *cd, time_t now)
{
    switch (cd->state) {
        case MUSE_COUNTDOWN_RUNNING:
            return now >= cd->target ? 0 : (uint32_t)(cd->target - now);
        case MUSE_COUNTDOWN_PAUSED:
            return cd->remaining_s;
        case MUSE_COUNTDOWN_FIRED:
            return 0;
        case MUSE_COUNTDOWN_IDLE:
        default:
            return cd->duration_s;
    }
}

time_t muse_countdown_target(const muse_countdown_t *cd)
{
    return cd->state == MUSE_COUNTDOWN_RUNNING ? cd->target : 0;
}

muse_countdown_state_t muse_countdown_state(const muse_countdown_t *cd)
{
    return cd->state;
}

void muse_countdown_format_mmss(uint32_t seconds, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    snprintf(buf, len, "%02u:%02u", (unsigned)(seconds / 60u),
             (unsigned)(seconds % 60u));
}

muse_slot_pick_t muse_countdown_slot_pick(time_t alarm_target,
                                          time_t cd_target, time_t now,
                                          uint32_t *out_seconds)
{
    muse_slot_pick_t pick = MUSE_SLOT_NONE;
    time_t target = 0;
    if (alarm_target != 0 && (cd_target == 0 || alarm_target <= cd_target)) {
        pick = MUSE_SLOT_ALARM;
        target = alarm_target;
    } else if (cd_target != 0) {
        pick = MUSE_SLOT_COUNTDOWN;
        target = cd_target;
    }
    if (out_seconds != NULL) {
        if (pick == MUSE_SLOT_NONE) {
            *out_seconds = 0;
        } else {
            uint32_t secs = target > now ? (uint32_t)(target - now) : 0;
            *out_seconds = secs < 2 ? 2 : secs;
        }
    }
    return pick;
}
