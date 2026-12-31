#!/usr/bin/env python3
"""Write your name (or any text) for the Fluid effect.

    make_fluid_text.py NAME            then build and flash
    make_fluid_text.py "Ada L." --preview name.png      to look at it first

Any printable ASCII character will do, capitals and small letters, digits
and signs, and the accented letters that font.json has. The letters come
from font.json: the 8 x 11 font of FOSSASIA's Badge Magic app, as collected
in xecaz's badge.magic.xecaz (Apache 2.0), set side by side without their
empty columns.

Fluid opens with one LED looking at one cell of its sheet of ink, so the
text should be no wider than the panel (--fit, 42 columns). To get there the
letters are, as far as needed: widened a little with two columns between
them (3 or 4 letters), set as the font has them with one column between
(5 letters), or squeezed, each cell getting the share of ink that falls on
it as a grey level (easy to read up to 8 letters or so). --widen and --gap
say how it is to be done instead.

Other options: [-o src/fluid_text.h] [--size 60x20] [--thin | --outline]
(those two styles have the letters T, A and X only) [--sides star,wrench]
"""
import argparse
import json
import os

W, H, FONT_H = 60, 20, 11
FIT = 42


# Letters drawn with a single stroke, 7 x 11, for --thin: thin lines show
# how the water turns far better than the app font's double strokes.
THIN = {
    "T": ["#######"] + ["...#..."] * 10,
    "A": ["...#...", "...#...", "..#.#..", "..#.#..", ".#...#.", ".#...#.", ".#####.",
          "#.....#", "#.....#", "#.....#", "#.....#"],
    "X": ["#.....#", "#.....#", ".#...#.", ".#...#.", "..#.#..", "...#...", "..#.#..",
          ".#...#.", ".#...#.", "#.....#", "#.....#"],
}

# Block letters of 8 x 11, for --outline: doubled to 16 x 22 and drawn as
# outlines, the way the XECAZ logo is in xecaz/badge.magic.xecaz
# (tools/logo_explode.py and logo_fig8.py; X and A are from there).
BLOCK = {
    "T": ["########", "########"] + ["...##..."] * 9,
    "A": ["..####..", "..####..", ".##..##.", ".##..##.", ".##..##.", "##....##",
          "########", "########", "##....##", "##....##", "##....##"],
    "X": ["##....##", "##....##", ".##..##.", ".##..##.", "..####..", "...##...",
          "..####..", ".##..##.", ".##..##.", "##....##", "##....##"],
}

def outline_rows(text, gap, fill=0):
    """The text in doubled block letters: outlines 255, the inside fill."""
    w = len(text) * 16 + (len(text) - 1) * gap
    mask = [[False] * w for _ in range(22)]
    for n, ch in enumerate(text):
        if ch not in BLOCK:
            raise SystemExit("no block letter %r (there are only %s)" % (ch, " ".join(sorted(BLOCK))))
        for y in range(22):
            for x in range(16):
                mask[y][n * (16 + gap) + x] = BLOCK[ch][y // 2][x // 2] == "#"
    def edge(x, y):
        return any(not (0 <= y + dy < 22 and 0 <= x + dx < w and mask[y + dy][x + dx])
                   for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)))
    return [[(255 if edge(x, y) else fill) if mask[y][x] else 0 for x in range(w)] for y in range(22)]

def thin_line(text, gap):
    cols = []
    for ch in text:
        if ch not in THIN:
            raise SystemExit("no thin letter %r (there are only %s)" % (ch, " ".join(sorted(THIN))))
        if cols:
            cols += [[0] * FONT_H] * gap
        cols += [[1 if THIN[ch][y][x] == "#" else 0 for y in range(FONT_H)] for x in range(7)]
    return cols

# Small pictures to stand at the sides of a short text (--sides), 5 wide.
ICONS = {
    "star": ["..#..", "..#..", "#####", ".###.", ".#.#.", "#...#"],
    "wrench": ["#...#", "#...#", "##.##", ".###.", "..#..", "..#..", "..#..", "..#..", ".###.", ".#.#.", ".###."],
}

def add_sides(lev, names, text_w, dim):
    """Draw the two pictures left and right of the centred text, two columns clear of it."""
    h, w = len(lev), len(lev[0])
    left = (w - text_w) // 2
    for name, x0 in zip(names, (left - 2 - 5, left + text_w + 2)):
        icon = ICONS[name]
        y0 = (h - len(icon)) // 2
        if x0 < 0 or x0 + 5 > w:
            raise SystemExit("no room for the pictures at the sides")
        for y, row in enumerate(icon):
            for x, ch in enumerate(row):
                if ch == "#":
                    lev[y0 + y][x0 + x] = dim

def line(text, gap, widen=0):
    font = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "font.json")))
    cols = []                                   # each column: H values, 0 or 1
    for ch in text:
        if ch not in font:
            raise SystemExit("the font has no %r" % ch)
        rows = [int(font[ch][i:i + 2], 16) for i in range(0, 2 * FONT_H, 2)]
        used = [c for c in range(8) if any(r & (0x80 >> c) for r in rows)] or [0, 2]
        if cols:
            cols += [[0] * FONT_H] * gap
        glyph = [[1 if r & (0x80 >> c) else 0 for r in rows] for c in range(used[0], used[-1] + 1)]
        if widen and len(glyph) >= 4:           # wider: the columns a quarter in from each side, twice
            w = len(glyph)
            for at in sorted({w - 1 - w // 4, w // 4}, reverse=True):
                glyph[at:at] = [glyph[at]] * widen
        cols += glyph
    return cols


def squeeze(cols):
    n = len(cols)
    w = min(n, FIT, W)                          # as wide as it is, or squeezed to what fits
    left = (W - w) // 2                         # in the middle
    top = (H - FONT_H) // 2
    out = [[0.0] * W for _ in range(H)]
    for x in range(w):
        a, b = x * n / w, (x + 1) * n / w       # this cell covers columns a..b
        for c in range(int(a), min(n, int(b) + 1)):
            share = min(b, c + 1) - max(a, c)
            if share > 0:
                for y in range(FONT_H):
                    out[top + y][left + x] += cols[c][y] * share
        for y in range(H):
            out[y][left + x] /= (b - a)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("text")
    ap.add_argument("-o", "--output", default="src/fluid_text.h")
    ap.add_argument("--gap", type=int, help="empty columns between letters (default: 2 or 1, see above)")
    ap.add_argument("--size", default="60x20", help="Fluid's sheet of ink (GW x GH in src/fluid.c)")
    ap.add_argument("--fit", type=int, default=42, help="the widest the text may be, in cells")
    ap.add_argument("--widen", type=int, help="make every letter 2 x this many columns wider (default: 1 or 0, see above)")
    ap.add_argument("--sides", help="two pictures for the left and right of the text, e.g. star,wrench (%s)" % ", ".join(ICONS))
    ap.add_argument("--dim", type=int, default=90, help="brightness of those pictures, 0..255")
    ap.add_argument("--thin", action="store_true", help="single-stroke letters (T, A, X only)")
    ap.add_argument("--fill", type=int, default=0, help="with --outline: brightness inside the outlines, 0..255")
    ap.add_argument("--outline", action="store_true", help="doubled block letters as outlines, 22 high (T, A, X only)")
    ap.add_argument("--preview")
    a = ap.parse_args()
    global W, H, FIT
    W, H = (int(v) for v in a.size.split("x"))
    FIT = a.fit
    plain = not (a.thin or a.outline)
    if plain and a.widen is None and a.gap is None:        # the roomiest way that fits
        for a.widen, a.gap in ((1, 2), (0, 1)):
            if len(line(a.text, a.gap, a.widen)) <= min(FIT, W):
                break
    a.widen = a.widen or 0
    a.gap = 1 if a.gap is None else a.gap
    if a.outline:
        rows = outline_rows(a.text, a.gap, a.fill)
        if len(rows[0]) > W or len(rows) > H:
            raise SystemExit("%d x %d does not fit in %d x %d" % (len(rows[0]), len(rows), W, H))
        left, top = (W - len(rows[0])) // 2, (H - len(rows)) // 2
        lev = [[0] * W for _ in range(H)]
        for y, row in enumerate(rows):
            lev[top + y][left:left + len(row)] = row
        cols, squeezed = [None] * len(rows[0]), False
    else:
        cols = thin_line(a.text, a.gap) if a.thin else line(a.text, a.gap, a.widen)
        img = squeeze(cols)
        # ink coverage -> what the eye should see: a little contrast, so thin strokes stay readable
        lev = [[min(255, int(round(255 * min(1.0, v * 1.25) ** 0.8))) for v in row] for row in img]
        squeezed = len(cols) > min(FIT, W)
    if a.sides:
        add_sides(lev, a.sides.split(","), len(cols), a.dim)
    with open(a.output, "w") as f:
        f.write("/* \"%s\" in %s%s.\n"
                " * Generated by tools/badgefun/make_fluid_text.py. Brightness as seen, 0..255. */\n"
                % (a.text, "doubled block letters, as outlines" if a.outline else "the Badge Magic app's font",
                   ", squeezed from %d columns to %d" % (len(cols), min(FIT, W)) if squeezed else ""))
        f.write("static const uint8_t fluid_text[%d][%d] = {\n" % (H, W))
        for row in lev:
            f.write("\t{" + ",".join("%3d" % v for v in row) + "},\n")
        f.write("};\n")
    print("%s: %d columns%s" % (a.output, len(cols), " squeezed to %d" % min(FIT, W) if squeezed else ", centred"))
    if a.preview:
        from PIL import Image
        im = Image.new("L", (W, H))
        im.putdata([v for row in lev for v in row])
        im.resize((W * 10, H * 10), Image.NEAREST).save(a.preview)


if __name__ == "__main__":
    main()
