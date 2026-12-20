#!/usr/bin/env python3
"""Generate the 衣物 (Clothes) + 动作 (Actions) word-card art masters.

User-confirmed design 2026-12-20 (牛津译林版一年级上册 U7/U8):
coat/scarf/beanie/sweater + dance/sing/draw/cook, same single-colour
A8 128x128 mask pipeline as the existing twenty masters (the UI
recolours at runtime; colour lives in muse_wordcards.c).

Sources (downloaded at run time, nothing binary is committed):
  coat    ARASAAC pictogram 2242   (CC BY-NC-SA 4.0, see below)
  scarf   MingCute scarf-fill      (Apache-2.0, via Iconify)
  beanie  game-icons winter-hat    (CC BY 3.0, Delapouite, via Iconify)
  sweater ARASAAC pictogram 2436
  dance   ARASAAC pictogram 2653 (ballerina; mirror + barre removed)
  sing    ARASAAC pictogram 28657
  draw    ARASAAC pictogram 11238
  cook    ARASAAC pictogram 6985
ARASAAC pictograms are CC BY-NC-SA 4.0 (author: Sergio Palao, for
ARASAAC, Gobierno de Aragon): keep the attribution in the release
notes and in muse_wordcards_art.h; non-commercial + share-alike.

Colour pictograms become masks the way the approved mockup did it:
keep the filled shapes (luminance >= 110), carve the dark outline /
detail lines out as negative space -- the game-icons look. "sing"
additionally keeps the dark music notes that sit away from the face.
"dance" flood-fills the pale mirror background away from the image
border and drops the barre row, leaving only the dancer.

Each mask is cropped to its content, scaled so the long edge is
116 px (the existing masters' content is ~116-120 px in the 128 px
canvas) and centred. Output is uncompressed A8 C arrays; compress
afterwards with the same tool as the other masters:

    python3 tools/muse/wordcards_art_gen_clothes_actions.py
    python3 tools/muse/rle_art.py components/muse/muse_wordcards_art_coat.c ...

Needs Pillow and cairosvg (SVG rendering for scarf/beanie).
"""
from __future__ import annotations

import argparse
import io
import pathlib
import re
import urllib.request
from collections import deque

from PIL import Image, ImageFilter

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "components" / "muse"
CANVAS = 128
CONTENT = 116

# word -> (kind, source id / iconify name, mask mode)
WORDS = {
    "coat": ("arasaac", "2242", "fill"),
    "scarf": ("svg", "mingcute/scarf-fill", "svg"),
    "beanie": ("svg", "game-icons/winter-hat", "svg"),
    "sweater": ("arasaac", "2436", "fill"),
    "dance": ("arasaac", "2653", "ballerina"),
    "sing": ("arasaac", "28657", "fillnotes"),
    "draw": ("arasaac", "11238", "fill"),
    "cook": ("arasaac", "6985", "fill"),
}

SOURCE_NOTE = {
    "coat": "ARASAAC pictogram 2242 (CC BY-NC-SA 4.0)",
    "scarf": "MingCute scarf-fill (Apache-2.0)",
    "beanie": "game-icons delapouite/winter-hat (CC BY 3.0)",
    "sweater": "ARASAAC pictogram 2436 (CC BY-NC-SA 4.0)",
    "dance": "ARASAAC pictogram 2653 ballerina, mirror/barre removed"
             " (CC BY-NC-SA 4.0)",
    "sing": "ARASAAC pictogram 28657 (CC BY-NC-SA 4.0)",
    "draw": "ARASAAC pictogram 11238 (CC BY-NC-SA 4.0)",
    "cook": "ARASAAC pictogram 6985 (CC BY-NC-SA 4.0)",
}


def fetch(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read()


def arasaac_image(pictogram_id: str, cache: pathlib.Path | None) -> Image.Image:
    if cache is not None:
        local = cache / f"{pictogram_id}.png"
        if local.exists():
            return Image.open(local).convert("RGBA")
    data = fetch(
        f"https://static.arasaac.org/pictograms/{pictogram_id}/"
        f"{pictogram_id}_500.png")
    return Image.open(io.BytesIO(data)).convert("RGBA")


def svg_mask(iconify_name: str, cache: pathlib.Path | None) -> Image.Image:
    import cairosvg

    local = None
    if cache is not None:
        for cand in cache.glob("*.svg"):
            if iconify_name.split("/")[-1] in cand.name:
                local = cand
                break
    if local is not None:
        svg = local.read_text()
    else:
        svg = fetch(
            f"https://api.iconify.design/{iconify_name}.svg?height=512"
        ).decode()
    # Drop the full-canvas background path game-icons ships, force white.
    svg = svg.replace('<path d="M0 0h512v512H0z"/>', "")
    svg = svg.replace("currentColor", "#fff")
    svg = re.sub(r'fill="#[0-9a-fA-F]{3,6}"', 'fill="#fff"', svg)
    svg = re.sub(r'stroke="#[0-9a-fA-F]{3,6}"', 'stroke="#fff"', svg)
    png = cairosvg.svg2png(bytestring=svg.encode(),
                           output_width=512, output_height=512)
    return Image.open(io.BytesIO(png)).convert("RGBA").split()[3]


def fill_mask(im: Image.Image, keep_notes: bool) -> Image.Image:
    """Filled shapes kept, dark outline/detail carved out."""
    w, h = im.size
    fill = Image.new("L", (w, h), 0)
    dark = Image.new("L", (w, h), 0)
    src, fd, dd = im.load(), fill.load(), dark.load()
    for y in range(h):
        for x in range(w):
            r, g, b, al = src[x, y]
            if al < 40:
                continue
            lum = r * 0.3 + g * 0.59 + b * 0.11
            if lum >= 110:
                fd[x, y] = al
            if lum < 160:
                dd[x, y] = al
    if not keep_notes:
        return fill
    # Keep dark bits far from any fill (the music notes beside the
    # face); dark pixels hugging the fill are outline and stay carved.
    dil = fill.filter(ImageFilter.MaxFilter(15))
    out = fill.copy()
    od, dld, dkd = out.load(), dil.load(), dark.load()
    for y in range(h):
        for x in range(w):
            if dkd[x, y] and not dld[x, y]:
                od[x, y] = dkd[x, y]
    return out


def ballerina_mask(im: Image.Image) -> Image.Image:
    """ARASAAC 2653: remove the mirror (pale cyan) and the barre."""
    w, h = im.size
    src = im.load()

    def is_bg(x: int, y: int) -> bool:
        r, g, b, al = src[x, y]
        return al < 40 or (r > 180 and g > 200 and b > 200)

    seen = [[False] * w for _ in range(h)]
    q: deque[tuple[int, int]] = deque()
    for x in range(w):
        for y in (0, h - 1):
            if is_bg(x, y) and not seen[y][x]:
                seen[y][x] = True
                q.append((x, y))
    for y in range(h):
        for x in (0, w - 1):
            if is_bg(x, y) and not seen[y][x]:
                seen[y][x] = True
                q.append((x, y))
    while q:
        x, y = q.popleft()
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            nx, ny = x + dx, y + dy
            if 0 <= nx < w and 0 <= ny < h and not seen[ny][nx] \
                    and is_bg(nx, ny):
                seen[ny][nx] = True
                q.append((nx, ny))
    a = Image.new("L", (w, h), 0)
    ad = a.load()
    for y in range(h):
        for x in range(w):
            if seen[y][x]:
                continue
            r, g, b, al = src[x, y]
            if al > 40 and r * 0.3 + g * 0.59 + b * 0.11 >= 110:
                ad[x, y] = al
    # Barre row and mirror remnants outside the dancer's column.
    for y in range(195, 245):
        for x in range(w):
            if x < 195 or x > 325:
                ad[x, y] = 0
    for y in range(245, h):
        for x in range(0, 198 if y < 300 else 212):
            ad[x, y] = 0
    for y in range(h):
        for x in range(w):
            if x < 140 or x > 350:
                ad[x, y] = 0
    return a


def to_master(mask: Image.Image) -> Image.Image:
    bbox = mask.getbbox()
    if bbox is None:
        raise ValueError("empty mask")
    mask = mask.crop(bbox)
    scale = CONTENT / max(mask.size)
    size = (max(1, round(mask.width * scale)),
            max(1, round(mask.height * scale)))
    mask = mask.resize(size, Image.LANCZOS)
    canvas = Image.new("L", (CANVAS, CANVAS), 0)
    canvas.paste(mask, ((CANVAS - size[0]) // 2, (CANVAS - size[1]) // 2))
    return canvas


def write_c(word: str, master: Image.Image) -> pathlib.Path:
    data = master.tobytes()
    assert len(data) == CANVAS * CANVAS
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ",".join(f"0x{b:02x}" for b in data[i:i + 16])
                     + ",")
    upper = word.upper()
    text = f"""/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_wordcards_art_{word}.c -- {word} art master.
 *
 * Generated by tools/muse/wordcards_art_gen_clothes_actions.py;
 * do not hand-edit. Source: {SOURCE_NOTE[word]}.
 * Pixel data (LVGL A8): one alpha byte per pixel, 128x128.
 * The UI recolours this mask per word at runtime
 * (lv_obj_set_style_image_recolor), so the colour is not
 * baked in here. See muse_wordcards_art.h for the source list.
 * Compress with tools/muse/rle_art.py like the other masters.
 */
#include "lvgl.h"

#ifndef LV_ATTRIBUTE_MEM_ALIGN
#define LV_ATTRIBUTE_MEM_ALIGN
#endif

#ifndef LV_ATTRIBUTE_MUSE_WORDCARDS_ART_{upper}
#define LV_ATTRIBUTE_MUSE_WORDCARDS_ART_{upper}
#endif

static const
LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST LV_ATTRIBUTE_MUSE_WORDCARDS_ART_{upper}
uint8_t muse_wordcards_art_{word}_map[] = {{
{chr(10).join(lines)}
}};

const lv_image_dsc_t muse_wordcards_art_{word} = {{
  .header = {{
    .magic = LV_IMAGE_HEADER_MAGIC,
    .cf = LV_COLOR_FORMAT_A8,
    .flags = 0,
    .w = 128,
    .h = 128,
    .stride = 128,
    .reserved_2 = 0,
  }},
  .data_size = sizeof(muse_wordcards_art_{word}_map),
  .data = muse_wordcards_art_{word}_map,
  .reserved = NULL,
}};
"""
    path = OUT_DIR / f"muse_wordcards_art_{word}.c"
    path.write_text(text)
    return path


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--src-dir", type=pathlib.Path, default=None,
                    help="reuse already-downloaded <id>.png / *.svg here "
                         "instead of fetching (offline rerun)")
    args = ap.parse_args()
    for word, (kind, source, mode) in WORDS.items():
        if kind == "svg":
            mask = svg_mask(source, args.src_dir)
        else:
            im = arasaac_image(source, args.src_dir)
            if mode == "ballerina":
                mask = ballerina_mask(im)
            else:
                mask = fill_mask(im, keep_notes=(mode == "fillnotes"))
        master = to_master(mask)
        path = write_c(word, master)
        print(f"{word}: {path.name} sum={sum(master.tobytes())}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
