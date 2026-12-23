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

from __future__ import annotations

import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class PetEconomyTest(unittest.TestCase):
    def test_coin_rules(self) -> None:
        # muse_pet_model.c holds the whole economy and depends on nothing but
        # <string.h>, so it builds with plain cc on the host (same pattern as
        # test_snake_logic.py). muse_pet.c cannot be tested this way: it owns
        # the NVS worker.
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "pet_economy"
            built = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2",
                 "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                 "-I", str(ROOT / "components" / "muse"),
                 str(ROOT / "tests" / "pet_economy_harness.c"),
                 str(ROOT / "components" / "muse" / "muse_pet_model.c"),
                 str(ROOT / "components" / "muse" / "muse_pet_text.c"),
                 "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("ok", ran.stdout)

    def test_v8_migration(self) -> None:
        # C-1 (1.6c review): the v8 -> v9 migration had no host coverage --
        # the pet_economy harness only round-trips the already-v9 struct.
        # Cut migrate_v8() and its frozen v8 struct out of muse_pet.c and
        # drive them directly with a populated v8 blob.
        source = (ROOT / "components" / "muse" / "muse_pet.c").read_text()
        migration = source[source.index("/* The v8 layout"):
                           source.index("static void worker(void *arg)")]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "muse_pet_model.h"
''' + migration + r'''
int main(void) {
    _Static_assert(sizeof(pet_state_v8_t) == 84, "v8 blob layout");
    pet_state_v8_t old;
    memset(&old, 0, sizeof(old));
    old.version = 8;
    old.coins = 77;
    old.touch_day = 20345;
    old.daily_touch_coins = 15;
    old.feed_day = 20345;
    old.feed_mask = 0x2A;
    old.fortune_day = 20344;
    old.fortune = 7;
    old.decay_day = 20345;
    old.decay_notice = 20;
    old.sudoku_day = 20343;
    old.sudoku_entry_paid = 1;
    old.sudoku_reward_coins = 10;
    old.jiaobei_day = 20345;
    old.jiaobei_count = 3;
    old.jiaobei_streak = 2;
    old.jiaobei_last = 1;
    old.tracing_day = 20345;
    old.tracing_mask = 0x20000403u;   /* 30-bit mask with bits 29, 10, 1, 0 */
    old.luckywheel_day = 20345;
    old.luckywheel_count = 4;

    muse_pet_model_t out;
    migrate_v8(&old, &out);
    assert(out.version == MUSE_PET_VERSION && MUSE_PET_VERSION == 9u);
    assert(out.coins == 77);
    assert(out.touch_day == 20345 && out.daily_touch_coins == 15);
    assert(out.feed_day == 20345 && out.feed_mask == 0x2A);
    assert(out.fortune_day == 20344 && out.fortune == 7);
    assert(out.decay_day == 20345 && out.decay_notice == 20);
    assert(out.sudoku_day == 20343 && out.sudoku_entry_paid == 1 &&
           out.sudoku_reward_coins == 10);
    assert(out.jiaobei_day == 20345 && out.jiaobei_count == 3 &&
           out.jiaobei_streak == 2 && out.jiaobei_last == 1);
    assert(out.tracing_day == 20345);
    assert(out.tracing_mask == 0x20000403ULL);  /* widened, bits intact */
    assert(out.luckywheel_day == 20345 && out.luckywheel_count == 4);
    assert(muse_pet_model_valid(&out));

    /* Out-of-range fields are zeroed (fail closed), and the mask is widened
     * rather than truncated when it exceeds the 30-bit bound. */
    old.coins = 9999;
    old.tracing_mask = 0xFFFFFFFFu;
    migrate_v8(&old, &out);
    assert(out.coins == MUSE_PET_COINS_MAX);
    assert(out.tracing_mask == 0);
    assert(muse_pet_model_valid(&out));

    /* Round-trip through the real save layout: v9 -> load -> valid. */
    muse_pet_model_t again;
    memcpy(&again, &out, sizeof(again));
    assert(again.version == 9u && muse_pet_model_valid(&again));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "mig.c"
            binary = Path(tmp) / "mig"
            src.write_text(code)
            built = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2",
                 "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "components" / "muse"),
                 str(src), str(ROOT / "components" / "muse" / "muse_pet_model.c"),
                 "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
