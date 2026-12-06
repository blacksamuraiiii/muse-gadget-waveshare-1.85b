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
 *   - The NVS restore (2026-12-06, review M-1): a saved record
 *     rebuilds a fresh countdown -- running with a future target
 *     re-arms, a past target fires, a paused one keeps its frozen
 *     remainder -- and a record that cannot be a real countdown is
 *     refused. The round trip pins what the input task saves: the
 *     live struct's fields, restored into a fresh struct, come back
 *     as the same observable state.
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

    /* --- restore from the NVS record (2026-12-06, M-1) ---------------- */
    /* The record is (state, target, remaining): 1 = running with a
     * target epoch, 2 = paused with a frozen remainder, 0 = none.
     * The input task saves it on start/pause/resume and clears it on
     * cancel and when the ring ends; at boot it feeds it back here. */
    muse_countdown_t fresh;

    /* Running, target in the future: back to RUNNING, same target,
     * and the slot re-arms it (earlier than the alarm wins). */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 1, NOW + 120, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_RUNNING);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_target(&fresh) == NOW + 120);
    assert(muse_countdown_remaining(&fresh, NOW) == 120);
    uint32_t rsecs = 0;
    assert(muse_countdown_slot_pick(NOW + 300, muse_countdown_target(&fresh),
                                    NOW, &rsecs) == MUSE_SLOT_COUNTDOWN);
    assert(rsecs == 120);
    assert(muse_countdown_slot_pick(NOW + 60, muse_countdown_target(&fresh),
                                    NOW, &rsecs) == MUSE_SLOT_ALARM);
    /* The duration is not in the record: it stays the init default. */
    assert(muse_countdown_duration_s(&fresh) == 300);

    /* Restore only rebuilds a fresh countdown: a live one is never
     * clobbered, whatever the record says. */
    assert(muse_countdown_restore(&fresh, 1, NOW + 60, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_target(&fresh) == NOW + 120);
    assert(muse_countdown_restore(&fresh, 2, 0, 90, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_RUNNING);

    /* Running, target already reached: the ring is owed, not lost. */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 1, NOW - 10, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_FIRED);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_FIRED);
    assert(muse_countdown_remaining(&fresh, NOW) == 0);
    muse_countdown_ring_done(&fresh);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_IDLE);

    /* A target exactly now is already reached. */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 1, NOW, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_FIRED);

    /* Paused: the frozen remainder comes back, and Resume re-arms
     * from it. */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 2, 0, 180, NOW) ==
           MUSE_COUNTDOWN_RESTORE_PAUSED);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_PAUSED);
    assert(muse_countdown_remaining(&fresh, NOW + 1000) == 180);  /* frozen */
    assert(muse_countdown_resume(&fresh, NOW + 1000));
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_RUNNING);
    assert(muse_countdown_target(&fresh) == NOW + 1000 + 180);

    /* No record: nothing to rebuild, the struct stays idle. */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 0, 0, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_IDLE);

    /* Records that cannot be a real countdown are refused. */
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 3, NOW + 60, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);   /* unknown state */
    assert(muse_countdown_restore(&fresh, 1, 0, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);   /* running with no target */
    assert(muse_countdown_restore(&fresh, 1, NOW + 8 * 86400, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);   /* absurdly far out */
    assert(muse_countdown_restore(&fresh, 2, 0, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);   /* paused with no remainder */
    assert(muse_countdown_restore(&fresh, 2, 0, 6000, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);   /* over the 99:59 maximum */
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_IDLE);
    assert(muse_countdown_restore(NULL, 1, NOW + 60, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);

    /* Round trip: what the persist step would save from a live
     * countdown restores into a fresh struct as the same state. */
    muse_countdown_set_duration(&cd, 5, 0);
    assert(muse_countdown_start(&cd, NOW));
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 1, muse_countdown_target(&cd),
                                  0, NOW) == MUSE_COUNTDOWN_RESTORE_RUNNING);
    assert(muse_countdown_target(&fresh) == NOW + 300);
    assert(muse_countdown_pause(&cd, NOW + 120) == 180);
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 2, 0,
                                  muse_countdown_remaining(&cd, NOW + 120),
                                  NOW + 120) == MUSE_COUNTDOWN_RESTORE_PAUSED);
    assert(muse_countdown_remaining(&fresh, NOW + 9999) == 180);
    /* Cancelled: the persist step clears the record, so there is
     * nothing to restore from. */
    muse_countdown_cancel(&cd);
    muse_countdown_init(&fresh);
    assert(muse_countdown_restore(&fresh, 0, 0, 0, NOW) ==
           MUSE_COUNTDOWN_RESTORE_NONE);
    assert(muse_countdown_state(&fresh) == MUSE_COUNTDOWN_IDLE);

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
