#!/usr/bin/env python3
"""Convert LVGL image C arrays (C-array art) to LVGL's RLE image format.

LVGL 9.5's built-in binary image decoder supports RLE compressed
``lv_image_dsc_t`` variables when ``LV_USE_RLE`` and
``LV_BIN_DECODER_RAM_LOAD`` are enabled (see lv_bin_decoder.c and
managed_components/lvgl__lvgl/scripts/LVGLImage.py).  The compressed map is
the same 12-byte header + RLE stream that LVGLImage.py writes with
``--compress RLE`` and the descriptor flags gain LV_IMAGE_FLAGS_COMPRESSED.

This tool converts existing committed C-array assets in place, parses the
uncompressed pixel data back out of the C file so the original master source
is not required, verifies an in-memory decompress round trip, and skips
already-compressed descriptors.

Run:
    ~/.venv/bin/python3 tools/muse/rle_art.py --check components/muse/*.c
    ~/.venv/bin/python3 tools/muse/rle_art.py components/muse/<asset>.c
"""
from __future__ import annotations

import argparse
import pathlib
import re
import struct
import sys

BPP = {"A8": 8, "RGB565": 16, "RGB565A8": 16, "ARGB8888": 32, "L8": 8}
THRESHOLD = 16


def rle_compress(data: bytes, blk_size: int) -> bytes:
    """LVGLImage.RLEImage.rle_compress, byte-for-byte compatible."""
    index = 0
    out = bytearray()
    length = len(data)
    while index < length:
        start = data[index:index + blk_size]
        if len(start) < blk_size:
            break
        repeat = 0
        i = index
        while i < length and data[i:i + blk_size] == start:
            repeat += 1
            if repeat == 127:
                break
            i += blk_size
        if repeat < THRESHOLD:
            pre = data[index:index + blk_size]
            nonrep = 0
            rep = 0
            j = index
            while True:
                val = data[j:j + blk_size]
                if val == pre:
                    rep += 1
                    if rep > THRESHOLD:
                        break
                else:
                    pre = val
                    nonrep += 1 + rep
                    rep = 0
                    if nonrep >= 127:
                        nonrep = 127
                        break
                j += blk_size
                if j >= length:
                    nonrep += rep
                    break
            if nonrep == 0:
                break
            out.append((nonrep | 0x80) & 0xFF)
            out += data[index:index + nonrep * blk_size]
            index += nonrep * blk_size
        else:
            out.append(repeat & 0xFF)
            out += start
            index += repeat * blk_size
    return bytes(out)


def rle_decompress(data: bytes, out_len: int, blk_size: int) -> bytes:
    """Mirror lv_rle_decompress(); raises on malformed input."""
    out = bytearray()
    pos = 0
    while pos < len(data):
        ctrl = data[pos]
        pos += 1
        if ctrl & 0x80:
            count = blk_size * (ctrl & 0x7F)
            chunk = data[pos:pos + count]
            if len(chunk) != count:
                raise ValueError("truncated literal run")
            out += chunk
            pos += count
        else:
            if pos + blk_size > len(data):
                raise ValueError("truncated repeat run")
            chunk = data[pos:pos + blk_size]
            pos += blk_size
            out += chunk * ctrl
    if len(out) != out_len:
        raise ValueError(f"decompressed {len(out)} bytes, expected {out_len}")
    return bytes(out)


def parse_map_bytes(body: str) -> bytes:
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{1,2})\b", body))


def format_map_bytes(data: bytes) -> str:
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    return "\n" + "\n".join(lines) + "\n"


def _dsc_fields(text: str):
    """Yield (name, cf_name, map_name, flags, map_body) for each descriptor."""
    for m in re.finditer(r"const\s+lv_image_dsc_t\s+(\w+)\s*=\s*\{(.*?)\};", text, re.S):
        name, body = m.group(1), m.group(2)
        cf = re.search(r"\.cf\s*=\s*LV_COLOR_FORMAT_(\w+)", body)
        arr = re.search(r"\.data\s*=\s*(\w+)", body)
        flags = re.search(r"\.flags\s*=\s*([^,]+),", body)
        if not cf or not arr:
            continue
        am = re.search(r"uint8_t\s+" + re.escape(arr.group(1)) + r"\s*\[\]\s*=\s*\{(.*?)\};",
                       text, re.S)
        if not am:
            continue
        yield name, cf.group(1), arr.group(1), flags.group(1) if flags else "", am


def convert_file(path: pathlib.Path, check_only: bool) -> list[tuple[str, int, int]]:
    original = path.read_text(encoding="utf-8")
    if not list(_dsc_fields(original)):
        return []
    results: list[tuple[str, int, int]] = []
    if check_only:
        for name, cf_name, map_name, flags, am in _dsc_fields(original):
            if "LV_IMAGE_FLAGS_COMPRESSED" in flags:
                results.append((name, 0, 0))
                continue
            if cf_name not in BPP:
                continue
            raw = parse_map_bytes(am.group(1))
            blk = max(1, (BPP[cf_name] + 7) // 8)
            comp = rle_compress(raw, blk)
            payload = struct.pack("<III", 1, len(comp), len(raw)) + comp
            if rle_decompress(payload[12:], len(raw), blk) != raw:
                raise AssertionError(f"round trip failed for {name}")
            results.append((name, len(raw), len(payload)))
        return results
    work = original
    seen: set[str] = set()
    while True:
        todo = None
        for name, cf_name, map_name, flags, am in _dsc_fields(work):
            if name in seen:
                continue
            seen.add(name)
            if "LV_IMAGE_FLAGS_COMPRESSED" in flags:
                results.append((name, 0, 0))
                continue
            if cf_name not in BPP:
                continue
            raw = parse_map_bytes(am.group(1))
            blk = max(1, (BPP[cf_name] + 7) // 8)
            comp = rle_compress(raw, blk)
            payload = struct.pack("<III", 1, len(comp), len(raw)) + comp
            # Verify the exact stream the decoder will see.
            if rle_decompress(payload[12:], len(raw), blk) != raw:
                raise AssertionError(f"round trip failed for {name}")
            results.append((name, len(raw), len(payload)))
            if len(payload) < len(raw) and not check_only:
                todo = (name, map_name, am, payload)
            break
        if todo is None:
            break
        name, map_name, am, payload = todo
        # Replace this map body in the current text.
        work = work[:am.start(1)] + format_map_bytes(payload) + work[am.end(1):]
        # Update this descriptor's flags in the current text.
        m = re.search(r"const\s+lv_image_dsc_t\s+" + re.escape(name) + r"\s*=\s*\{(.*?)\};",
                      work, re.S)
        if m is None:
            raise AssertionError(f"dsc {name} vanished")
        body2 = m.group(1)
        if re.search(r"\.flags\s*=\s*0,", body2):
            body3 = re.sub(r"(\.flags\s*=\s*)0,", r"\1LV_IMAGE_FLAGS_COMPRESSED,", body2, count=1)
        elif re.search(r"\.flags\s*=", body2):
            if re.search(r"\.flags\s*=\s*0,", body2):
                raise AssertionError(f"flags zero unexpectedly for {name}")
            raise AssertionError(f"flags already set unexpectedly for {name}")
        elif re.search(r"\.header\.cf\s*=", body2):
            body3, n = re.subn(
                r"(\.header\.cf\s*=\s*LV_COLOR_FORMAT_\w+,\n)",
                r"\1    .header.flags = LV_IMAGE_FLAGS_COMPRESSED,\n", body2, count=1)
            if n != 1:
                raise AssertionError(f"flags insert point not found for {name}")
        else:
            body3, n = re.subn(
                r"(\.cf\s*=\s*LV_COLOR_FORMAT_\w+,\n)",
                r"\1    .flags = LV_IMAGE_FLAGS_COMPRESSED,\n", body2, count=1)
            if n != 1:
                raise AssertionError(f"flags insert point not found for {name}")
        work = work[:m.start(1)] + body3 + work[m.end(1):]
    if not check_only and work != original:
        if "RLE-compressed by tools/muse/rle_art.py" not in work:
            work = work.replace(
                '#include "lvgl.h"\n',
                '#include "lvgl.h"\n/* RLE-compressed by tools/muse/rle_art.py (LV_IMAGE_FLAGS_COMPRESSED) */\n',
                1)
        path.write_text(work, encoding="utf-8")
    return results


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="report sizes only")
    ap.add_argument("files", nargs="+", type=pathlib.Path)
    args = ap.parse_args()
    total_old = total_new = 0
    for f in args.files:
        res = convert_file(f, args.check)
        for name, old, new in res:
            if old:
                total_old += old
                total_new += new
                pct = 100.0 * (old - new) / old
                print(f"{name:36s} {old:7d} -> {new:7d}  ({pct:5.1f}% saved)")
            else:
                print(f"{name:36s} already compressed")
    print(f"TOTAL {total_old} -> {total_new}  saved {total_old - total_new} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
