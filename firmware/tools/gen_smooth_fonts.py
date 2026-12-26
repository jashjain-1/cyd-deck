#!/usr/bin/env python3
"""Bake 4-bit anti-aliased Plus Jakarta Sans glyphs into PROGMEM C header (0 bytes RAM!)."""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS_DIR = os.path.join(os.path.dirname(ROOT), "kindle", "fonts")
OUT_PATH = os.path.join(ROOT, "src", "ui", "smooth_fonts.h")

ASCII_CHARS = [chr(c) for c in range(32, 127)]
XL_CHARS = list("0123456789:-.+% C°")

SPECS = [
    ("SF_XS", "PlusJakartaSans-SemiBold.ttf", 12, ASCII_CHARS),
    ("SF_SM", "PlusJakartaSans-SemiBold.ttf", 15, ASCII_CHARS),
    ("SF_MD", "PlusJakartaSans-Bold.ttf",     19, ASCII_CHARS),
    ("SF_LG", "PlusJakartaSans-Bold.ttf",     28, ASCII_CHARS),
    ("SF_XL", "PlusJakartaSans-Bold.ttf",     54, XL_CHARS),
]


def bake_font(name, ttf_file, px_size, chars):
    ttf_path = os.path.join(FONTS_DIR, ttf_file)
    font = ImageFont.truetype(ttf_path, px_size)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent

    bitmap = bytearray()
    glyphs = []
    for ch in chars:
        bbox = font.getbbox(ch)
        adv = max(1, int(round(font.getlength(ch))))
        if bbox is None or ch == " ":
            glyphs.append((ord(ch), 0, 0, 0, 0, adv, 0))
            continue
        x0, y0, x1, y1 = bbox
        gw = max(0, x1 - x0)
        gh = max(0, y1 - y0)
        if gw == 0 or gh == 0:
            glyphs.append((ord(ch), 0, 0, 0, 0, adv, 0))
            continue
        img = Image.new("L", (gw, gh), 0)
        draw = ImageDraw.Draw(img)
        draw.text((-x0, -y0), ch, fill=255, font=font)
        raw = img.tobytes()
        offset = len(bitmap)
        # Pack 2 pixels per byte (4-bit alpha, high nibble first)
        for i in range(0, len(raw), 2):
            hi = raw[i] >> 4
            lo = (raw[i + 1] >> 4) if (i + 1 < len(raw)) else 0
            bitmap.append((hi << 4) | lo)
        glyphs.append((ord(ch), gw, gh, x0, y0, adv, offset))

    return name, line_h, glyphs, bitmap


def main():
    out = [
        "// Auto-generated 4-bit anti-aliased Plus Jakarta Sans fonts (PROGMEM, 0 B RAM)",
        "#pragma once",
        "#include <stdint.h>",
        "#if defined(ESP_PLATFORM) || defined(ARDUINO)",
        "#include <pgmspace.h>",
        "#else",
        "#ifndef PROGMEM",
        "#define PROGMEM",
        "#endif",
        "#define pgm_read_byte(addr) (*(const uint8_t *)(addr))",
        "#define pgm_read_dword(addr) (*(const uint32_t *)(addr))",
        "#define pgm_read_word(addr) (*(const uint16_t *)(addr))",
        "#endif",
        "",
        "struct SmoothGlyph {",
        "    uint16_t cp;",
        "    uint8_t  w, h;",
        "    int8_t   xoff, yoff;",
        "    uint8_t  adv;",
        "    uint32_t off;",
        "};",
        "struct SmoothFont {",
        "    uint8_t line_h;",
        "    uint16_t count;",
        "    const SmoothGlyph *glyphs;",
        "    const uint8_t *data;",
        "};",
        "",
    ]

    total_bytes = 0
    for name, ttf, px, chars in SPECS:
        nm, lh, glyphs, bm = bake_font(name, ttf, px, chars)
        total_bytes += len(bm) + len(glyphs) * 12
        out.append(f"static const uint8_t {nm}_DATA[] PROGMEM = {{")
        for i in range(0, len(bm), 24):
            chunk = ",".join(f"0x{b:02x}" for b in bm[i:i + 24])
            out.append(f"  {chunk},")
        out.append("};")
        out.append(f"static const SmoothGlyph {nm}_GLYPHS[] PROGMEM = {{")
        for cp, gw, gh, xo, yo, adv, off in glyphs:
            out.append(f"  {{{cp},{gw},{gh},{xo},{yo},{adv},{off}u}},")
        out.append("};")
        out.append(f"static const SmoothFont {nm} = {{{lh}, {len(glyphs)}, {nm}_GLYPHS, {nm}_DATA}};")
        out.append("")

    with open(OUT_PATH, "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")
    print(f"Wrote {OUT_PATH} (~{total_bytes // 1024} KB flash, 0 B RAM)")


if __name__ == "__main__":
    main()
