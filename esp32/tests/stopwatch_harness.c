/* Host harness for the stopwatch logic: muse_stopwatch.c is pure logic
 * (no LVGL, no ESP-IDF), so it builds with plain cc on the host (same
 * pattern as test_jiaobei.py). Run by tests/test_muse_stopwatch.py.
 * Prints "ok" on success; any failed check aborts via assert.
 *
 * What it pins down (user decision 2026-12-02, mockup v2):
 *   - Entering the page resets to 00:00.0, even when it was running
 *     when the user left; there is no Reset button.
 *   - Start / Pause / Resume accumulate: pausing banks the time, and
 *     resuming continues from it; starting while running is a no-op.
 *   - The elapsed time is a difference of timestamps (the monotonic
 *     clock on the board), so nothing ticks on its own; a clock step
 *     back never shows a negative time.
 *   - The "MM:SS.t" format, tenths truncated, minutes uncapped.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "muse_stopwatch.h"

int main(void)
{
    muse_stopwatch_t sw;
    char buf[16];

    /* --- init and enter -------------------------------------------------- */
    muse_stopwatch_init(&sw);
    assert(muse_stopwatch_state(&sw) == MUSE_STOPWATCH_IDLE);
    assert(muse_stopwatch_elapsed_us(&sw, 1000000) == 0);

    /* --- start / pause / resume ------------------------------------------ */
    muse_stopwatch_start(&sw, 1000000);
    assert(muse_stopwatch_state(&sw) == MUSE_STOPWATCH_RUNNING);
    assert(muse_stopwatch_elapsed_us(&sw, 1000000) == 0);
    assert(muse_stopwatch_elapsed_us(&sw, 2500000) == 1500000);
    muse_stopwatch_start(&sw, 2500000);   /* starting while running: no-op */
    assert(muse_stopwatch_elapsed_us(&sw, 3000000) == 2000000);
    muse_stopwatch_pause(&sw, 3000000);
    assert(muse_stopwatch_state(&sw) == MUSE_STOPWATCH_PAUSED);
    assert(muse_stopwatch_elapsed_us(&sw, 3000000) == 2000000);
    assert(muse_stopwatch_elapsed_us(&sw, 9000000) == 2000000);  /* frozen */
    muse_stopwatch_pause(&sw, 9000000);   /* pausing while paused: no-op */
    assert(muse_stopwatch_elapsed_us(&sw, 9000000) == 2000000);
    muse_stopwatch_start(&sw, 9000000);   /* resume: continues from 2 s */
    assert(muse_stopwatch_state(&sw) == MUSE_STOPWATCH_RUNNING);
    assert(muse_stopwatch_elapsed_us(&sw, 10000000) == 3000000);
    muse_stopwatch_pause(&sw, 10500000);
    assert(muse_stopwatch_elapsed_us(&sw, 10500000) == 3500000);

    /* --- enter resets, even while running --------------------------------- */
    muse_stopwatch_start(&sw, 11000000);
    assert(muse_stopwatch_elapsed_us(&sw, 12000000) == 4500000);
    muse_stopwatch_enter(&sw);
    assert(muse_stopwatch_state(&sw) == MUSE_STOPWATCH_IDLE);
    assert(muse_stopwatch_elapsed_us(&sw, 12000000) == 0);

    /* --- a clock step back never shows a negative time -------------------- */
    muse_stopwatch_start(&sw, 20000000);
    assert(muse_stopwatch_elapsed_us(&sw, 19000000) == 0);
    muse_stopwatch_pause(&sw, 19000000);
    assert(muse_stopwatch_elapsed_us(&sw, 19000000) == 0);
    muse_stopwatch_enter(&sw);

    /* --- format ------------------------------------------------------------ */
    muse_stopwatch_format(0, buf, sizeof(buf));
    assert(strcmp(buf, "00:00.0") == 0);
    muse_stopwatch_format(1500000, buf, sizeof(buf));
    assert(strcmp(buf, "00:01.5") == 0);
    muse_stopwatch_format(65500000, buf, sizeof(buf));
    assert(strcmp(buf, "01:05.5") == 0);
    muse_stopwatch_format(61050000, buf, sizeof(buf));
    assert(strcmp(buf, "01:01.0") == 0);   /* 1.05 s reads 1.0, not 1.1 */
    muse_stopwatch_format(3600000000LL, buf, sizeof(buf));
    assert(strcmp(buf, "60:00.0") == 0);   /* minutes uncapped */
    muse_stopwatch_format(6000000000LL, buf, sizeof(buf));
    assert(strcmp(buf, "100:00.0") == 0);
    muse_stopwatch_format(-1000, buf, sizeof(buf));
    assert(strcmp(buf, "00:00.0") == 0);

    printf("ok\n");
    return 0;
}
