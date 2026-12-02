/* Host harness for the countdown logic: muse_countdown.c is pure logic
 * (no LVGL, no ESP-IDF), so it builds with plain cc on the host (same
 * pattern as test_jiaobei.py). Run by tests/test_muse_countdown.py.
 * Prints "ok" on success; any failed check aborts via assert.
 *
 * What it pins down (user decision 2026-12-02, mockup v2):
 *   - The default duration is 05:00 (300 s); the roller clamps minutes
 *     to 0..99 and seconds to 0..59.
 *   - Start only from IDLE with a non-zero duration; the target is
 *     now + duration, and a second Start is refused.
 *   - Pause freezes the remainder, Resume re-arms from it; a pause on
 *     the target itself fires instead of pausing to zero.
 *   - Cancel drops to IDLE but keeps the duration, so the next run is
 *     one tap on Start; the ring ends with ring_done() back to IDLE.
 *   - The fire check: false before the target, true once at it, false
 *     again after; the remaining is 0 once fired and the duration
 *     while idle.
 *   - The RTC slot rule (one alarm register, shared with the daily
 *     alarm): the earlier target wins, a tie goes to the alarm, and
 *     the arm is floored at 2 s (the chip refuses less).
 *   - The "MM:SS" format, minutes uncapped.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "muse_countdown.h"

/* A fake RTC epoch, far from 0 so a "0 means unset" check still bites. */
#define NOW ((time_t)1700000000)

int main(void)
{
    muse_countdown_t cd;
    char buf[16];

    /* --- init and the duration ---------------------------------------- */
    muse_countdown_init(&cd);
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_IDLE);
    assert(muse_countdown_duration_s(&cd) == 300);
    assert(muse_countdown_target(&cd) == 0);
    assert(muse_countdown_remaining(&cd, NOW) == 300);

    muse_countdown_set_duration(&cd, 5, 30);
    assert(muse_countdown_duration_s(&cd) == 330);
    muse_countdown_set_duration(&cd, 120, 70);   /* clamped to 99:59 */
    assert(muse_countdown_duration_s(&cd) == 99 * 60 + 59);
    muse_countdown_set_duration(&cd, 0, 0);
    assert(muse_countdown_duration_s(&cd) == 0);

    /* --- start -------------------------------------------------------- */
    assert(!muse_countdown_start(&cd, NOW));     /* 00:00 does nothing */
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_IDLE);
    muse_countdown_set_duration(&cd, 5, 0);
    assert(muse_countdown_start(&cd, NOW));
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_target(&cd) == NOW + 300);
    assert(!muse_countdown_start(&cd, NOW));     /* already running */
    assert(muse_countdown_remaining(&cd, NOW) == 300);
    assert(muse_countdown_remaining(&cd, NOW + 299) == 1);
    assert(muse_countdown_remaining(&cd, NOW + 300) == 0);

    /* --- pause / resume ------------------------------------------------ */
    assert(muse_countdown_pause(&cd, NOW + 120) == 180);
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_PAUSED);
    assert(muse_countdown_target(&cd) == 0);
    assert(muse_countdown_remaining(&cd, NOW + 1000) == 180);  /* frozen */
    assert(muse_countdown_resume(&cd, NOW + 1000));
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_target(&cd) == NOW + 1000 + 180);
    assert(muse_countdown_remaining(&cd, NOW + 1000 + 179) == 1);
    assert(!muse_countdown_resume(&cd, NOW));    /* not paused: refused */

    /* --- pause on the target fires instead ------------------------------ */
    assert(muse_countdown_pause(&cd, NOW + 1000 + 180) == 0);
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_FIRED);
    assert(muse_countdown_remaining(&cd, NOW + 1000 + 180) == 0);

    /* --- ring_done ------------------------------------------------------ */
    muse_countdown_ring_done(&cd);
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_IDLE);
    assert(muse_countdown_duration_s(&cd) == 300);  /* kept for the next run */

    /* --- fire ------------------------------------------------------------ */
    assert(muse_countdown_start(&cd, NOW));
    assert(!muse_countdown_fire(&cd, NOW + 299));
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_fire(&cd, NOW + 300));
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_FIRED);
    assert(muse_countdown_target(&cd) == 0);
    assert(!muse_countdown_fire(&cd, NOW + 301));   /* once only */
    muse_countdown_ring_done(&cd);

    /* --- cancel ---------------------------------------------------------- */
    assert(muse_countdown_start(&cd, NOW));
    assert(muse_countdown_pause(&cd, NOW + 10) == 290);
    muse_countdown_cancel(&cd);
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_IDLE);
    assert(muse_countdown_target(&cd) == 0);
    assert(muse_countdown_remaining(&cd, NOW) == 300);  /* duration kept */
    muse_countdown_cancel(&cd);  /* cancelling IDLE is a no-op */
    assert(muse_countdown_state(&cd) == MUSE_COUNTDOWN_IDLE);
    assert(muse_countdown_pause(&cd, NOW) == 0);   /* pausing IDLE: no-op */
    assert(!muse_countdown_resume(&cd, NOW));      /* resuming IDLE: refused */

    /* --- format ----------------------------------------------------------- */
    muse_countdown_format_mmss(0, buf, sizeof(buf));
    assert(strcmp(buf, "00:00") == 0);
    muse_countdown_format_mmss(65, buf, sizeof(buf));
    assert(strcmp(buf, "01:05") == 0);
    muse_countdown_format_mmss(5999, buf, sizeof(buf));
    assert(strcmp(buf, "99:59") == 0);
    muse_countdown_format_mmss(6000, buf, sizeof(buf));
    assert(strcmp(buf, "100:00") == 0);   /* minutes uncapped */

    /* --- the slot pick ---------------------------------------------------- */
    uint32_t secs = 0;
    assert(muse_countdown_slot_pick(0, 0, NOW, &secs) == MUSE_SLOT_NONE);
    assert(secs == 0);
    assert(muse_countdown_slot_pick(NOW + 60, 0, NOW, &secs) == MUSE_SLOT_ALARM);
    assert(secs == 60);
    assert(muse_countdown_slot_pick(0, NOW + 60, NOW, &secs) == MUSE_SLOT_COUNTDOWN);
    assert(secs == 60);
    assert(muse_countdown_slot_pick(NOW + 60, NOW + 120, NOW, &secs) == MUSE_SLOT_ALARM);
    assert(secs == 60);
    assert(muse_countdown_slot_pick(NOW + 120, NOW + 60, NOW, &secs) == MUSE_SLOT_COUNTDOWN);
    assert(secs == 60);
    /* A tie arms the alarm: the poll prefers it too, so the countdown
     * stays pending and rings right after the alarm ring ends. */
    assert(muse_countdown_slot_pick(NOW + 60, NOW + 60, NOW, &secs) == MUSE_SLOT_ALARM);
    assert(secs == 60);
    /* The arm is floored at 2 s: a target already past still arms 2 s
     * out, and the poll's clock check fires it sooner anyway. */
    assert(muse_countdown_slot_pick(NOW, NOW + 60, NOW, &secs) == MUSE_SLOT_ALARM);
    assert(secs == 2);
    assert(muse_countdown_slot_pick(NOW - 100, 0, NOW, &secs) == MUSE_SLOT_ALARM);
    assert(secs == 2);
    assert(muse_countdown_slot_pick(0, 0, NOW, NULL) == MUSE_SLOT_NONE);

    printf("ok\n");
    return 0;
}
