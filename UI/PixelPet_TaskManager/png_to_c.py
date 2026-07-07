"""
Convert a PNG to a C pixel-data file in the Piskel array format.

Usage:
    python png_to_c.py <input.png> [output.c] [--name NAME]

Defaults:
    output.c  -> same base name as the PNG (Blobby.png -> Blobby.c)
    --name    -> same base name, lowercased (Blobby.png -> blobby)
"""

import sys
import os
import argparse
from PIL import Image


def rgba_to_argb(r, g, b, a):
    return (a << 24) | (r << 16) | (g << 8) | b


def png_to_c(input_png, output_c, name):
    img = Image.open(input_png).convert("RGBA")
    width, height = img.size
    raw = img.tobytes()
    pixels = [(raw[i], raw[i+1], raw[i+2], raw[i+3]) for i in range(0, len(raw), 4)]

    argb_values = [rgba_to_argb(r, g, b, a) for r, g, b, a in pixels]
    pixel_count = width * height

    name_upper = name.upper()

    with open(output_c, "w") as f:
        f.write("#include <stdint.h>\n\n")
        f.write(f"#define {name_upper}_FRAME_COUNT 1\n")
        f.write(f"#define {name_upper}_FRAME_WIDTH {width}\n")
        f.write(f"#define {name_upper}_FRAME_HEIGHT {height}\n\n")
        f.write(f'/* pixel data for "{name}" */\n\n')
        f.write(f"static const uint32_t {name}_data[1][{pixel_count}] = {{\n{{\n")

        per_row = 16
        for i, val in enumerate(argb_values):
            if i % per_row == 0:
                f.write("  ")
            f.write(f"0x{val:08x}")
            if i < pixel_count - 1:
                f.write(", ")
                if (i + 1) % per_row == 0:
                    f.write("\n")
        f.write("\n}\n};\n")

    print(f"Wrote {pixel_count} pixels ({width}x{height}) -> {output_c}")


def main():
    parser = argparse.ArgumentParser(description="PNG -> C pixel array")
    parser.add_argument("input", help="Input PNG file")
    parser.add_argument("output", nargs="?", help="Output C file (default: same name as input)")
    parser.add_argument("--name", help="C symbol name prefix (default: input basename)")
    args = parser.parse_args()

    base = os.path.splitext(os.path.basename(args.input))[0]
    output_c = args.output or (base + ".c")
    name = args.name or base.lower()

    png_to_c(args.input, output_c, name)


if __name__ == "__main__":
    main()
