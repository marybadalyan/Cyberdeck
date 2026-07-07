#!/usr/bin/env python3
"""
scale_sprites_for_esp.py
────────────────────────
Reads every Blobby/*.c RGB565 sprite, downscales it to fit within the
pet-area budget (185 × 260 px), then writes Blobby/<name>_scaled.c with
a correctly-sized uint16_t array ready to #include on the ESP32.

Run once from the repo root:
    python3 UI/PixelPet_TaskManager/scale_sprites_for_esp.py

Output files are gitignored-safe (generated) — keep originals untouched.
"""

import os, re, struct
from PIL import Image

BLOBBY   = os.path.join(os.path.dirname(__file__), "Blobby")
TRANSPARENT = 0xF81F

# Max dimensions that fit in the 185-px-wide pet column at 480x320
PET_MAX_W = 148
PET_MAX_H = 172
HUNGRY_W  = 148   # hungry sprite gets a tiny bit more height
HUNGRY_H  = 172
ICON_W    = 26    # heart / food / energy icons
ICON_H    = 26
FOOD_W    = 48
FOOD_H    = 48

SIZE_MAP = {
    "hungry":     (HUNGRY_W, HUNGRY_H),
    "heart":      (ICON_W, ICON_H),
    "energy":     (ICON_W, ICON_H),
    "water":      (ICON_W, ICON_H),
    "food":       (FOOD_W, FOOD_H),
    "background": (480, 320),   # full-screen — keep at display res
}
DEFAULT_SIZE = (PET_MAX_W, PET_MAX_H)


def rgb565_to_rgba(val: int):
    if val == TRANSPARENT:
        return (0, 0, 0, 0)
    r = ((val >> 11) & 0x1F) * 255 // 31
    g = ((val >>  5) & 0x3F) * 255 // 63
    b = ( val        & 0x1F) * 255 // 31
    return (r, g, b, 255)


def rgba_to_rgb565(r, g, b, a) -> int:
    if a < 128:
        return TRANSPARENT
    r5 = (r >> 3) & 0x1F
    g6 = (g >> 2) & 0x3F
    b5 = (b >> 3) & 0x1F
    return (r5 << 11) | (g6 << 5) | b5


def load_c_sprite(path: str) -> tuple[int, int, list[int]]:
    text = open(path).read()
    w = int(re.search(r"_WIDTH\s+(\d+)",  text).group(1))
    h = int(re.search(r"_HEIGHT\s+(\d+)", text).group(1))
    vals = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{4}", text)]
    return w, h, vals[:w * h]


def scale_sprite(w: int, h: int, vals: list[int],
                 target_w: int, target_h: int) -> tuple[int, int, list[int]]:
    scale = min(target_w / w, target_h / h)
    nw = max(1, int(w * scale))
    nh = max(1, int(h * scale))

    img = Image.new("RGBA", (w, h))
    img.putdata([rgb565_to_rgba(v) for v in vals])
    img = img.resize((nw, nh), Image.LANCZOS)

    out = []
    for pix in img.getdata():
        out.append(rgba_to_rgb565(*pix))
    return nw, nh, out


def write_c_sprite(path: str, name: str, w: int, h: int, vals: list[int]):
    NAME = name.upper()
    lines = [
        f"#pragma once",
        f"#include <stdint.h>",
        f"",
        f"#define {NAME}_WIDTH       {w}",
        f"#define {NAME}_HEIGHT      {h}",
        f"#define {NAME}_TRANSPARENT 0xF81F",
        f"",
        f"/* RGB565 — 0xF81F pixels are transparent */",
        f"static const uint16_t {name}_data[{w * h}] = {{",
    ]
    row = []
    for v in vals:
        row.append(f"0x{v:04X}")
        if len(row) == 16:
            lines.append("  " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("  " + ", ".join(row))
    lines.append("};")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")
    kb = w * h * 2 // 1024
    print(f"  {name:12s}  {w}x{h}  → {w*h*2} B ({kb} KB)  →  {os.path.basename(path)}")


def main():
    print("Scaling Blobby sprites for ESP32 display…\n")
    total = 0
    for fname in sorted(os.listdir(BLOBBY)):
        if not fname.endswith(".c") or fname.endswith("_scaled.c"):
            continue
        name = fname[:-2]
        tw, th = SIZE_MAP.get(name, DEFAULT_SIZE)
        src = os.path.join(BLOBBY, fname)
        dst = os.path.join(BLOBBY, f"{name}_scaled.c")

        w, h, vals = load_c_sprite(src)
        sw, sh, scaled = scale_sprite(w, h, vals, tw, th)
        write_c_sprite(dst, name, sw, sh, scaled)
        total += sw * sh * 2

    print(f"\nTotal flash for scaled sprites: {total} B  ({total // 1024} KB)")


if __name__ == "__main__":
    main()
