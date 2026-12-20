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
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

# A8 masters, 128x128 each: byte sums of the DECOMPRESSED pixels,
# measured at generation time (~/workspace/wordcards-art-gen.py for
# the twenty; tools/muse/wordcards_art_gen_clothes_actions.py for
# clothes + actions, 2026-12-20). The shipped .c files are
# RLE-compressed since 1.6c (tools/muse/rle_art.py), so this test
# decompresses with that tool's own decoder before pinning the sums:
# a later regeneration or a bad merge is caught here instead of on
# the board.
EXPECTED_ART = {
    "apple": 2143255,
    "banana": 856669,
    "cherry": 1133453,
    "peach": 1793543,
    "cat": 1734876,
    "dog": 1487589,
    "bird": 783611,
    "fish": 1250943,
    "bear": 1737382,
    "duck": 1288274,
    "frog": 1460907,
    "fox": 1057733,
    "balloon": 762140,
    "box": 1285952,
    "bag": 1646712,
    "robot": 1313993,
    "cake": 1772340,
    "milk": 1164517,
    "bread": 531518,
    "egg": 1497558,
    "coat": 1361180,
    "scarf": 1967374,
    "beanie": 1809701,
    "sweater": 2234203,
    "dance": 366701,
    "sing": 1686869,
    "draw": 1860980,
    "cook": 940918,
}


class WordCardsTest(unittest.TestCase):
    def test_wordcards_logic(self) -> None:
        # muse_wordcards.c is pure logic (no LVGL, no ESP-IDF), so it
        # builds with plain cc on the host (same pattern as
        # test_tictactoe.py).
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "wordcards"
            built = subprocess.run(
                [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2",
                 "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                 "-I", str(ROOT / "components" / "muse"),
                 str(ROOT / "tests" / "wordcards_harness.c"),
                 str(ROOT / "components" / "muse" / "muse_wordcards.c"),
                 "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("ok", ran.stdout)

    def test_wordcards_art_bytes(self) -> None:
        # The shipped A8 masters must be the generated ones: 16 KB
        # each, a real picture (some fully opaque pixels, some
        # transparent), and pairwise different (no two words sharing
        # one master by accident).
        art_dir = ROOT / "components" / "muse"
        # The shipped maps are RLE-compressed (1.6c): a 12-byte LVGL
        # header + RLE stream. Decode with rle_art.py's own decoder
        # (blk_size 1 for A8) back to the 128x128 pixels.
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "rle_art", ROOT / "tools" / "muse" / "rle_art.py")
        rle_art = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(rle_art)
        seen = {}
        for name, expected_sum in EXPECTED_ART.items():
            text = (art_dir / f"muse_wordcards_art_{name}.c").read_text()
            self.assertIn("LV_IMAGE_FLAGS_COMPRESSED", text, name)
            body = text.split(f"muse_wordcards_art_{name}_map[] = {{")[1]
            body = body.split("};")[0]
            packed = rle_art.parse_map_bytes(body)
            values = rle_art.rle_decompress(packed[12:], 128 * 128, 1)
            self.assertEqual(len(values), 128 * 128, name)
            self.assertEqual(sum(values), expected_sum, name)
            # dance (thin ballerina) is the sparsest at 785.
            self.assertGreater(sum(1 for v in values if v == 255), 500, name)
            self.assertGreater(sum(1 for v in values if v == 0), 1000, name)
            self.assertNotIn(sum(values), seen, name)
            seen[sum(values)] = name


if __name__ == "__main__":
    unittest.main()
