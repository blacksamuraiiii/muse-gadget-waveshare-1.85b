/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boot diagnostic record (2026-12-24, next-stage plan: "偶发死机" diagnostics).
 *
 * Keeps a small record in NVS namespace "muse_diag" that survives a crash,
 * watchdog reset or power loss:
 *   - how many times the board has booted,
 *   - the reset reason of the last 8 boots,
 *   - the lowest internal / PSRAM free heap and the lowest task stack
 *     high-water mark seen in the previous run (and the task that hit it).
 *
 * muse_diag_boot() runs once early in muse_app_run(): it prints one WARN line
 * with the previous run's record (visible in Release builds, whose default
 * log level is WARN) and starts a fresh run record for this boot.
 * muse_diag_tick() runs from the heartbeat loop; it folds the current values
 * in and writes NVS only when a value drops meaningfully (at most once a
 * minute). It never allocates from internal RAM on 185b (task table comes
 * from PSRAM when CONFIG_FREERTOS_USE_TRACE_FACILITY is on).
 */
void muse_diag_boot(void);
void muse_diag_tick(void);

#ifdef __cplusplus
}
#endif
