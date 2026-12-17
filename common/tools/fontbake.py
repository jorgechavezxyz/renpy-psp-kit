"""Bake a TTF into a bitmap atlas (PNG, white glyphs on alpha) + metrics file.

Metrics file format (text, one glyph per line after the header):
    FONT <line_height> <ascent>
    <codepoint> <x> <y> <w> <h> <xoff> <yoff> <advance>
xoff/yoff are offsets from the pen position (baseline at y=ascent of the line).
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

CHARS = [chr(c) for c in range(32, 127)] + list("’‘“”…—–éèáàíóúñüçÉ")


def bake(ttf: Path, px: int, out_stem: Path, atlas_w: int = 256):
    font = ImageFont.truetype(str(ttf), px)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent
    glyphs = []
    x = y = 0
    row_h = 0
    pad = 1
    for ch in CHARS:
        l, t, r, b = font.getbbox(ch)
        w, h = max(r - l, 0), max(b - t, 0)
        adv = round(font.getlength(ch))
        if x + w + pad > atlas_w:
            x, y, row_h = 0, y + row_h + pad, 0
        glyphs.append((ch, x, y, w, h, l, t, adv))
        x += w + pad
        row_h = max(row_h, h)
    atlas_h = 1
    while atlas_h < y + row_h + pad:
        atlas_h *= 2
    img = Image.new("LA", (atlas_w, atlas_h), (255, 0))
    mask = Image.new("L", (atlas_w, atlas_h), 0)
    d = ImageDraw.Draw(mask)
    for ch, gx, gy, w, h, l, t, adv in glyphs:
        if w and h:
            d.text((gx - l, gy - t), ch, font=font, fill=255)
    img.putalpha(mask)
    img.convert("RGBA").save(out_stem.with_suffix(".png"))
    with open(out_stem.with_suffix(".fnt"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"FONT {line_h} {ascent}\n")
        for ch, gx, gy, w, h, l, t, adv in glyphs:
            f.write(f"{ord(ch)} {gx} {gy} {w} {h} {l} {t} {adv}\n")
    return line_h


if __name__ == "__main__":
    ttf, px, out = sys.argv[1], int(sys.argv[2]), Path(sys.argv[3])
    print(out, "line height", bake(Path(ttf), px, out))
