# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_sanitizers import sanitizer_flags  # noqa: E402


ROOT = Path(__file__).resolve().parents[1]

# The link.error_report example every implementation and the VM test against.
DOCUMENTED_EXAMPLE = {
    "method": "link.error_report",
    "report": {
        "schema_version": 1,
        "kind": "crash",
        "reason": "panic",
        "consecutive_count": 1,
        "version": "1.0.9",
        "build_sha": "a1b2c3d4e5f60718",
        "uptime_seconds": 5321,
        "fault": {"address": "0x42012345", "return_address": "0x4200a1b2",
                  "cause": "Load access fault"},
    },
}


# The section the harness keeps across its simulated resets, as RTC memory
# does on the chip (see link_error_report_harness.c).
RETAINED_SECTION = (
    "__DATA,__err_retained" if sys.platform == "darwin" else "error_report_retained"
)


class LinkErrorReportHarnessTest(unittest.TestCase):
    # A product with its own crash-report component subclasses this test and
    # names that component's source here.
    IMPLEMENTATION = ROOT / "main" / "error_report.c"

    def test_crash_summary_across_boots(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmpdir:
            binary = Path(tmpdir) / "link_error_report_harness"
            compiled = subprocess.run(
                [
                    *cc, "-std=c11", "-D_GNU_SOURCE", "-DLINK_FAKE_CUSTOM_TIMER=1",
                    f'-DRETAINED_ATTR=__attribute__((section("{RETAINED_SECTION}")))',
                    "-Wall", "-Wextra", "-Werror", "-g",
                    *sanitizer_flags(),
                    "-I", str(ROOT / "tests" / "link_fakes"),
                    "-I", str(ROOT / "main"),
                    str(ROOT / "tests" / "link_error_report_harness.c"),
                    str(self.IMPLEMENTATION),
                    str(ROOT / "tests" / "link_fakes" / "cJSON.c"),
                    "-o", str(binary),
                ],
                text=True, capture_output=True,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
                   "UBSAN_OPTIONS": "halt_on_error=1"}
            ran = subprocess.run([str(binary)], text=True, capture_output=True, env=env)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

        reports: dict[str, list[dict]] = {}
        for line in ran.stdout.splitlines():
            label, _, payload = line.partition("=")
            self.assertLess(len(payload), 512)
            message = json.loads(payload)
            self.assertEqual(set(message), {"method", "report"})
            self.assertEqual(message["method"], "link.error_report")
            reports.setdefault(label, []).append(message["report"])

        # The crashed version and binary survive a rollback to 1.0.8, uptime
        # rounds down, and the first of two nested panics is the one reported.
        self.assertEqual(
            {"method": "link.error_report", "report": reports["panic"][0]},
            DOCUMENTED_EXAMPLE,
        )
        self.assertEqual(
            reports["after_panic"],
            [{"schema_version": 1, "kind": "crash", "reason": "watchdog",
              "consecutive_count": 2, "version": "1.0.8",
              "build_sha": "0fb2c3d4e5f60718"}],
        )
        self.assertEqual(
            reports["no_record"],
            [{"schema_version": 1, "kind": "crash", "reason": "brownout",
              "consecutive_count": 1}],
        )
        self.assertEqual(
            [(r["reason"], r["consecutive_count"]) for r in reports["in_a_row"]],
            [("panic", 1), ("interrupt_watchdog", 2), ("task_watchdog", 3),
             ("watchdog", 4), ("brownout", 5), ("efuse", 6),
             ("power_glitch", 7), ("cpu_lockup", 8)],
        )
        self.assertEqual(reports["after_normal_reset"][0]["consecutive_count"], 1)

        (abort,) = reports["abort"]
        self.assertEqual(abort["uptime_seconds"], 7)
        self.assertEqual(set(abort["fault"]), {"cause", "detail"})
        self.assertEqual(abort["fault"]["cause"], "abort")
        self.assertEqual(abort["fault"]["detail"], 'assert "a"    ' + "x" * 81)

        # A panic before error_report_init() in its boot isn't pinned on the
        # previous boot's record: the reset is reported, with nothing about a
        # build or fault the record can't vouch for.
        for label in ("early_abort", "startup_panic"):
            self.assertEqual(
                reports[label],
                [{"schema_version": 1, "kind": "crash", "reason": "panic",
                  "consecutive_count": 1}],
                label,
            )
        # It still counts toward a run of crashes, without the details of the
        # earlier crash it replaces.
        self.assertEqual(
            [(r["consecutive_count"], set(r)) for r in
             reports["crash_then_early"] + reports["crash_then_two_early"]],
            [(n, {"schema_version", "kind", "reason", "consecutive_count"})
             for n in (2, 3)],
        )

        # Restarts before registering (pairing, a deep-sleep wake) keep the
        # report until it is sent, and still end the run of crashes.
        self.assertEqual(
            reports["unsent"],
            [{"schema_version": 1, "kind": "crash", "reason": "panic",
              "consecutive_count": 1, "version": "1.0.9",
              "build_sha": "123456789abcdef0", "uptime_seconds": 42,
              "fault": {"address": "0x42002000", "cause": "Store access fault"}}],
        )
        (replaced,) = reports["replaced"]
        self.assertEqual(replaced["consecutive_count"], 1)
        self.assertEqual(replaced["fault"],
                         {"address": "0x42004000", "cause": "Illegal instruction"})


def _function(source: str, signature: str) -> str:
    start = source.index(signature)
    return source[start : source.index("\n}\n", start) + 3]

# Fakes for the fork's reset paths: a waiting report is s_report, and each
# step's result is set per case. The fork's app.c has one reset entry point
# (reset_setup_with_gate_held(const char *source)) and a server-unpair queue
# (queue_ws_control) that clears credentials before answering.
RESET_FAKES = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#define CONFIG_HOMEHUB_ERROR_REPORT 1
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
#define LED_STATE_ERROR 0
#define pdPASS 1
typedef enum { WS_CONTROL_SET_VM, WS_CONTROL_RESET_VM, WS_CONTROL_UNPAIR } ws_control_action_t;
typedef struct { ws_control_action_t action; char *url; bool setup_credentials_cleared; } ws_control_args_t;
typedef struct cJSON cJSON;
static const char *TAG = "test";
static bool s_report, s_wipe_ok, s_task_ok;
static int s_restarts;
static void setup_stage_set(const char *s) { (void)s; }
static void ui_set_status(const char *s) { (void)s; }
static void led_status_set_state(int s) { (void)s; }
static void ble_server_send_status(const char *s) { (void)s; }
static bool setup_wipe_to_clean(void) { return s_wipe_ok; }
static bool clear_setup_credentials(void) { return s_wipe_ok; }
static void error_report_discard(void) { s_report = false; }
static void finish_setup_reset_with_gate_held(void) {}
static bool operation_gate_take(int ms, const char *who) { (void)ms; (void)who; return true; }
static void operation_gate_give(void) {}
static const char *ws_control_action_name(ws_control_action_t a) { (void)a; return "test"; }
static cJSON *command_error(const char *code, const char *msg) { (void)code; (void)msg; return NULL; }
static cJSON *command_ok_accepted(void) { return NULL; }
static void free_ws_control_args(ws_control_args_t *a) { free(a); }
static void restart_after_setup_reset(void) { s_restarts++; }
static void ws_control_task(void *a) { free_ws_control_args(a); }
static int xTaskCreate(void (*fn)(void *), const char *n, int stack, void *arg, int prio, void *handle) {
    (void)n; (void)stack; (void)prio; (void)handle;
    if (!s_task_ok) return 0;
    fn(arg);
    return pdPASS;
}
"""


class LinkErrorReportResetTest(unittest.TestCase):
    """A waiting crash report goes once the pairing is erased, so it never
    reaches whoever pairs the device next, whatever fails after the erase.

    The fork's Muse build pairs then restarts (PAIR_THEN_RESTART), so its
    on_provision has no VM check; upstream's on_provision VM-check test does
    not apply here."""

    def run_harness(self, functions: list[str], main: str) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        source = (ROOT / "main" / "app.c").read_text()
        harness = RESET_FAKES + "".join(_function(source, f) for f in functions) + main
        with tempfile.TemporaryDirectory() as tmpdir:
            src = Path(tmpdir) / "reset_report.c"
            binary = Path(tmpdir) / "reset_report"
            src.write_text(harness)
            compiled = subprocess.run([*cc, "-std=c11", "-Wall", "-Werror", "-Wno-unused-function",
                                       str(src), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_reset_drops_a_waiting_report(self) -> None:
        self.run_harness(["static bool reset_setup_with_gate_held("], r"""
static bool kept(bool wipe_ok) {
    s_report = true; s_wipe_ok = wipe_ok;
    (void)reset_setup_with_gate_held("test");
    return s_report;
}
int main(void) {
    assert(!kept(true));    /* setup erased (factory reset / BLE unpair): the report is gone */
    assert(kept(false));    /* nothing erased: the device stays paired */
    return 0;
}
""")

    def test_server_unpair_drops_a_waiting_report_before_answering(self) -> None:
        self.run_harness(["static cJSON *queue_ws_control("], r"""
static bool kept(ws_control_action_t action, bool wipe_ok, bool task_ok) {
    s_report = true; s_wipe_ok = wipe_ok; s_task_ok = task_ok; s_restarts = 0;
    (void)queue_ws_control(action, NULL);
    return s_report;
}
int main(void) {
    assert(!kept(WS_CONTROL_UNPAIR, true, true));     /* device.unpair accepted: credentials cleared */
    assert(!kept(WS_CONTROL_UNPAIR, true, false));    /* no worker: erase verified, report gone, restarts */
    assert(s_restarts == 1);
    assert(kept(WS_CONTROL_UNPAIR, false, true));     /* nothing erased: still paired, report kept */
    assert(kept(WS_CONTROL_SET_VM, true, true));      /* not an unpair */
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
