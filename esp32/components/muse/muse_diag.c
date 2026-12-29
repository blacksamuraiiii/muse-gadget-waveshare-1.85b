/* SPDX-License-Identifier: Apache-2.0 */
/* Boot diagnostics persisted in NVS: reset reasons, low heap, low task stack.
 * See muse_diag.h for the intent and the log line this module produces. */
#include "muse_diag.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include "esp_core_dump.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "muse_diag";

#define NVS_NS "muse_diag"
#define RUN_MAGIC 0x4D444941u /* "MDIA" */
#define RST_HIST_MAX 8u
#define STACK_TASK_MAX 16

/* Written at boot and whenever the run's worst values drop further. */
typedef struct {
    uint32_t magic;
    uint32_t heap_min_int;   /* bytes, lowest internal free this run */
    uint32_t heap_min_psram; /* bytes, lowest PSRAM free this run */
    uint32_t stack_min;      /* bytes, lowest task stack high-water this run */
    char stack_task[STACK_TASK_MAX];
} muse_diag_run_t;

typedef struct {
    uint8_t n;                      /* entries used (1..RST_HIST_MAX) */
    uint8_t r[RST_HIST_MAX];        /* oldest first, r[n-1] = this boot */
} muse_diag_rst_t;

static nvs_handle_t s_nvs;
static bool s_have_nvs;
static muse_diag_run_t s_cur;
static uint32_t s_saved_int, s_saved_psram, s_saved_stack;
static int64_t s_last_save_us;
static bool s_first_pending;   /* the first improvement saves at once, not after 60 s */
static uint32_t s_ticks;

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    default: return "other";
    }
}

static uint32_t heap_min_psram(void)
{
#if CONFIG_SPIRAM
    return (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
#else
    return 0;
#endif
}

static void save_run(void)
{
    if (!s_have_nvs || nvs_set_blob(s_nvs, "run", &s_cur, sizeof(s_cur)) != ESP_OK
        || nvs_commit(s_nvs) != ESP_OK) {
        return;
    }
    s_saved_int = s_cur.heap_min_int;
    s_saved_psram = s_cur.heap_min_psram;
    s_saved_stack = s_cur.stack_min;
    s_last_save_us = esp_timer_get_time();
}

void muse_diag_boot(void)
{
    s_have_nvs = nvs_open(NVS_NS, NVS_READWRITE, &s_nvs) == ESP_OK;
    muse_diag_run_t prev = { 0 };
    size_t pn = sizeof(prev);
    const bool have_prev = s_have_nvs && nvs_get_blob(s_nvs, "run", &prev, &pn) == ESP_OK
                           && pn == sizeof(prev) && prev.magic == RUN_MAGIC;
    muse_diag_rst_t hist = { 0 };
    size_t hn = sizeof(hist);
    if (!s_have_nvs || nvs_get_blob(s_nvs, "rh", &hist, &hn) != ESP_OK || hn != sizeof(hist)
        || hist.n > RST_HIST_MAX) {
        hist.n = 0;
    }
    uint32_t boots = 0;
    if (s_have_nvs) {
        (void)nvs_get_u32(s_nvs, "boots", &boots);
    }
    boots++;
    if (hist.n == RST_HIST_MAX) {
        memmove(hist.r, hist.r + 1, RST_HIST_MAX - 1);
        hist.n = RST_HIST_MAX - 1;
    }
    hist.r[hist.n++] = (uint8_t)esp_reset_reason();

    memset(&s_cur, 0, sizeof(s_cur));
    s_cur.magic = RUN_MAGIC;
    s_cur.heap_min_int = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_cur.heap_min_psram = heap_min_psram();
    s_cur.stack_min = UINT32_MAX;

    char seen[64];
    size_t at = 0;
    for (uint8_t i = 0; i < hist.n && at + 10 < sizeof(seen); i++) {
        at += (size_t)snprintf(seen + at, sizeof(seen) - at, "%s%s",
                               i ? "," : "", reset_name((esp_reset_reason_t)hist.r[i]));
    }
    if (!s_have_nvs) {
        ESP_LOGW(TAG, "boot=%lu reset=%s nvs unavailable, not persisted",
                 (unsigned long)boots, reset_name(esp_reset_reason()));
        return;
    }
    if (nvs_set_u32(s_nvs, "boots", boots) == ESP_OK
        && nvs_set_blob(s_nvs, "rh", &hist, sizeof(hist)) == ESP_OK
        && nvs_set_blob(s_nvs, "run", &s_cur, sizeof(s_cur)) == ESP_OK) {
        (void)nvs_commit(s_nvs);
    }
    s_saved_int = s_cur.heap_min_int;
    s_saved_psram = s_cur.heap_min_psram;
    s_saved_stack = s_cur.stack_min;
    s_last_save_us = esp_timer_get_time();
    s_first_pending = true;

    if (have_prev) {
        ESP_LOGW(TAG, "boot=%lu reset=%s resets=[%s] prev run: heap_int_min=%luK "
                      "heap_psram_min=%luK stack_min=%luB(%s)",
                 (unsigned long)boots, reset_name(esp_reset_reason()), seen,
                 (unsigned long)(prev.heap_min_int / 1024),
                 (unsigned long)(prev.heap_min_psram / 1024),
                 (unsigned long)prev.stack_min,
                 prev.stack_task[0] ? prev.stack_task : "-");
    } else {
        ESP_LOGW(TAG, "boot=%lu reset=%s resets=[%s] prev run: none",
                 (unsigned long)boots, reset_name(esp_reset_reason()), seen);
    }
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    /* A panic in the previous run leaves an ELF core dump in the "coredump"
     * partition. image_get returns the stored dump's flash address and size
     * (ESP_ERR_NOT_FOUND when the partition is blank); the dump stays until
     * the next crash overwrites it. Read-out and decode steps:
     * esp32/notes/20261229-1.6l-coredump说明.md. */
    {
        size_t cd_addr = 0, cd_size = 0;
        if (esp_core_dump_image_get(&cd_addr, &cd_size) == ESP_OK) {
            ESP_LOGW(TAG, "coredump in flash: %u bytes @0x%x (idf.py coredump-info reads it)",
                     (unsigned)cd_size, (unsigned)cd_addr);
        }
    }
#endif
}

#if CONFIG_FREERTOS_USE_TRACE_FACILITY
static void sample_stacks(void)
{
    enum { SCAN_MAX = 40 };
    static TaskStatus_t *s_tasks;
    if (!s_tasks) {
        s_tasks = heap_caps_malloc(SCAN_MAX * sizeof(*s_tasks),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_tasks) {
            return;
        }
    }
    const UBaseType_t n = uxTaskGetSystemState(s_tasks, SCAN_MAX, NULL);
    for (UBaseType_t i = 0; i < n; i++) {
        const char *name = s_tasks[i].pcTaskName;
        if (!name || strncmp(name, "IDLE", 4) == 0 || strncmp(name, "ipc", 3) == 0) {
            continue;   /* idle and the two IPC tasks are sized to idle, never the alarm */
        }
        const uint32_t bytes = (uint32_t)s_tasks[i].usStackHighWaterMark * sizeof(StackType_t);
        if (bytes < s_cur.stack_min) {
            s_cur.stack_min = bytes;
            strlcpy(s_cur.stack_task, name, sizeof(s_cur.stack_task));
        }
    }
}
#endif

/* Called from the heartbeat loop (~5 s). */
void muse_diag_tick(void)
{
    if (!s_have_nvs) {
        return;
    }
    const uint32_t hi = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    if (hi < s_cur.heap_min_int) {
        s_cur.heap_min_int = hi;
    }
    const uint32_t hp = heap_min_psram();
    if (hp && hp < s_cur.heap_min_psram) {
        s_cur.heap_min_psram = hp;
    }
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    if ((s_ticks++ % 6u) == 0u) {
        sample_stacks();
    }
#endif
    /* Persist only on a meaningful drop, at most once a minute (NVS wear). */
    const bool worse = (s_cur.heap_min_int + 1024u < s_saved_int)
                       || (s_saved_psram && s_cur.heap_min_psram + 4096u < s_saved_psram)
                       || (s_cur.stack_min != UINT32_MAX
                           && s_saved_stack - s_cur.stack_min >= 64u);
    if (worse && (s_first_pending || esp_timer_get_time() - s_last_save_us >= 60 * 1000 * 1000)) {
        save_run();
        s_first_pending = false;
    }
}
