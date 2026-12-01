#!/usr/bin/env python3
"""Draw the setup screen's own icons and write main/setup_icons.h.

    python3 tools/gen_setup_icons.py > main/setup_icons.h

The icons are drawn for this project in the style of Mac OS 8.1's: 32x32,
light from the top left, a black outline, shading inside. Colours are panel
levels, 0-7 a channel (the panel shows the top 3 bits of each). No libraries
needed. The disk icon is Basilisk II's own (DiskIcon in its disk.cpp, read
from third_party/macemu): the one the Mac shows for every disk on the Mini.

SPDX-License-Identifier: GPL-2.0-or-later
"""
import math
import os
import re

CLEAR = None


def P(r, g, b):
    return (r, g, b)


K, W = P(0, 0, 0), P(7, 7, 7)
G6, G5, G4, G3, G2, G1 = P(6, 6, 6), P(5, 5, 5), P(4, 4, 4), P(3, 3, 3), P(2, 2, 2), P(1, 1, 1)
LAV7, LAV6, LAV5, LAV4, LAV3, LAV2 = P(6, 6, 7), P(5, 5, 7), P(4, 4, 7), P(3, 3, 6), P(2, 2, 5), P(1, 1, 4)
RAINBOW = [P(2, 6, 2), P(7, 6, 1), P(7, 4, 0), P(6, 1, 1), P(4, 1, 4), P(0, 4, 6)]


class Img:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.px = [[CLEAR] * w for _ in range(h)]

    def get(self, x, y):
        return self.px[y][x] if 0 <= x < self.w and 0 <= y < self.h else CLEAR

    def put(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def fill(self, x0, y0, x1, y1, c):  # inclusive
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                self.put(x, y, c)

    def poly(self, pts, c):  # pixel centres inside the polygon (even-odd)
        for y in range(self.h):
            for x in range(self.w):
                px, py = x + 0.5, y + 0.5
                inside = False
                for i in range(len(pts)):
                    (x1, y1), (x2, y2) = pts[i], pts[i - 1]
                    if (y1 > py) != (y2 > py) and px < x1 + (py - y1) * (x2 - x1) / (y2 - y1):
                        inside = not inside
                if inside:
                    self.put(x, y, c)

    def outline(self, c=K):
        """Black edge on every drawn pixel that touches the outside."""
        src = [row[:] for row in self.px]
        for y in range(self.h):
            for x in range(self.w):
                if src[y][x] is CLEAR:
                    continue
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    nx, ny = x + dx, y + dy
                    if not (0 <= nx < self.w and 0 <= ny < self.h) or src[ny][nx] is CLEAR:
                        self.px[y][x] = c
                        break


def from_rows(rows, colours, w=None, dy=0):
    im = Img(w or len(rows[0]), w or len(rows))
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if colours.get(ch) is not None:
                im.put(x, y + dy, colours[ch])
    return im


# ---------------------------------------------------------------- Wi-Fi: a dot and three thick arcs
def wifi():
    im = Img(32, 32)
    cx, cy = 16.0, 28.0
    for y in range(32):
        for x in range(32):
            dx, dy = x + 0.5 - cx, cy - (y + 0.5)
            d, ang = math.hypot(dx, dy), math.degrees(math.atan2(dy, dx))
            c = LAV5 if d <= 3.4 else None
            for r0, r1 in ((7.0, 11.0), (13.5, 17.5), (20.0, 24.0)):
                if r0 <= d <= r1 and 47 <= ang <= 133:
                    c = LAV7 if (d > r1 - 1.3 and dx < 2) else LAV3 if d < r0 + 1.3 else LAV5
            if c:
                im.put(x, y, c)
    im.outline()
    im.put(15, 24, W), im.put(14, 25, W)
    return im


# ---------------------------------------------------------------- ROM: a ROM SIMM, straight on
def rom():
    im = Img(32, 32)
    im.fill(1, 9, 30, 21, P(0, 4, 1))
    im.fill(1, 9, 30, 9, P(1, 6, 2)), im.fill(1, 9, 1, 21, P(1, 6, 2))
    im.fill(2, 21, 30, 21, P(0, 2, 0)), im.fill(30, 10, 30, 21, P(0, 2, 0))
    for x0 in (4, 13, 22):
        im.fill(x0, 11, x0 + 6, 15, K)
        im.fill(x0 + 1, 12, x0 + 5, 12, G4)
        im.fill(x0 + 1, 13, x0 + 5, 14, G1)
    for x in range(3, 29, 3):
        im.fill(x, 17, x + 1, 20, P(6, 5, 1))
        im.fill(x + 1, 18, x + 1, 20, P(4, 3, 0))
    im.outline()
    return im


# ---------------------------------------------------------------- Mac OS 8.1: a CD with a rainbow sheen
def cd():
    im = Img(32, 32)
    cx = cy = 15.5
    for y in range(32):
        for x in range(32):
            # the disc: pixel centres within a 30-pixel circle
            if math.hypot(x + 0.5 - 16, y + 0.5 - 16) > 14.6:
                continue
            d = math.hypot(x - cx, y - cy)
            a = (math.degrees(math.atan2(y - cy, x - cx)) + 360) % 360
            c = G6
            if 4 < d < 13:
                if 200 < a < 250:
                    c = RAINBOW[min(5, int((a - 200) / 50 * 6))]
                elif 20 < a < 70:
                    c = RAINBOW[min(5, int((a - 20) / 50 * 6))]
                elif a < 200:
                    c = G5 if d > 9 else G6
                else:
                    c = W
            if d <= 4.6:
                c = G4
            if d <= 2.4:
                c = CLEAR
            im.put(x, y, c)
    im.outline()
    return im


# ---------------------------------------------------------------- the SD card
def sd_card():
    im = Img(32, 32)
    im.poly([(6, 2), (21, 2), (26, 7), (26, 29), (6, 29)], G2)
    im.fill(7, 3, 7, 28, G3), im.fill(7, 3, 20, 3, G3)
    for k in range(5):
        im.fill(9 + k * 3, 3, 10 + k * 3, 6, P(6, 5, 1))
    im.fill(8, 11, 24, 26, W)
    im.fill(8, 11, 24, 12, LAV5)
    im.fill(8, 25, 24, 26, G6)
    S = ["###", "#..", "###", "..#", "###"]
    D = ["##.", "#.#", "#.#", "#.#", "##."]
    for r in range(5):
        for k in range(3):
            if S[r][k] == "#":
                im.put(11 + k, 16 + r, LAV2)
            if D[r][k] == "#":
                im.put(16 + k, 16 + r, LAV2)
    im.fill(5, 14, 5, 18, G5)
    im.outline()
    return im


# ---------------------------------------------------------------- the Internet Archive's columned building
def internet_archive():
    im = Img(32, 32)
    im.fill(5, 3, 26, 5, G6)
    im.fill(3, 6, 28, 9, G6)
    im.fill(5, 10, 26, 22, LAV2)
    for x in (6, 10, 14, 18, 22):
        im.fill(x, 10, x + 3, 22, G5)
        im.fill(x, 10, x, 22, W)
        im.fill(x + 1, 10, x + 1, 22, G6)
        im.fill(x + 3, 10, x + 3, 22, G3)
    im.fill(4, 23, 27, 25, G6)
    im.fill(2, 26, 29, 28, G5)
    for y0, x0, x1 in ((3, 5, 26), (6, 3, 28), (23, 4, 27), (26, 2, 29)):
        im.fill(x0, y0, x1, y0, W)
    im.fill(3, 9, 28, 9, G4), im.fill(4, 25, 27, 25, G4), im.fill(2, 28, 29, 28, G3)
    im.outline()
    return im


# ---------------------------------------------------------------- settings (the startup chime): a speaker
def sound():
    im = Img(32, 32)
    im.fill(4, 12, 9, 20, LAV5)
    for x in range(10, 19):
        h = 4 + (x - 10)
        for y in range(16 - h, 17 + h):
            im.put(x, y, LAV6 if y < 16 else LAV4)
    im.fill(4, 12, 9, 12, LAV7)
    im.outline()
    for r0 in (4.0, 8.0):
        for y in range(32):
            for x in range(32):
                d = math.hypot(x + 0.5 - 18, y + 0.5 - 16.5)
                ang = abs(math.degrees(math.atan2(y + 0.5 - 16.5, x + 0.5 - 18)))
                if r0 + 2.5 <= d <= r0 + 4.0 and ang <= 48 and x > 19:
                    im.put(x, y, K)
    return im


# ---------------------------------------------------------------- the Wells Workshop mark, in the Apple menu's stripes
MARK = [
    "..#.....#.....#..",
    ".###...###...###.",
    "..#############..",
    "...###########...",
    "....####.####....",
    ".##..##...##..##.",
    "####....#....####",
    ".####..###..####.",
    "..#############..",
    "...###########...",
    "....####.####....",
    ".....##...##.....",
]
# per stripe, left to right: edge, highlight, base, turning away, dark
RAMPS = [
    (P(0, 5, 0), P(3, 7, 3), P(0, 6, 0), P(0, 5, 0), P(0, 4, 0)),
    (P(7, 6, 2), P(7, 7, 4), P(7, 6, 1), P(7, 5, 1), P(5, 4, 1)),
    (P(6, 4, 0), P(7, 5, 3), P(7, 4, 0), P(6, 4, 0), P(5, 3, 1)),
    (P(6, 0, 0), P(7, 3, 3), P(6, 0, 0), P(5, 0, 0), P(4, 0, 0)),
    (P(6, 2, 5), P(7, 3, 6), P(7, 0, 5), P(6, 1, 4), P(4, 1, 3)),
    (P(0, 0, 5), P(1, 3, 6), P(0, 2, 5), P(0, 1, 5), P(0, 0, 4)),
]


def workshop_logo():
    h, w = len(MARK), len(MARK[0])
    im = Img(w + 1, h + 1)
    on = lambda x, y: 0 <= y < h and 0 <= x < w and MARK[y][x] == "#"
    for y in range(h):
        for x in range(w):
            if on(x, y) and not on(x + 1, y + 1):
                im.put(x + 1, y + 1, G3)          # shadow, one pixel down and right
    for y in range(h):
        edge, hi, base, turn, dark = RAMPS[min(5, y * 6 // h)]
        for x in range(w):
            if on(x, y):
                t = x / (w - 1)                     # lit across the whole mark, so it reads round
                im.put(x, y, edge if t < 0.07 else hi if t < 0.2 else base if t < 0.55 else turn if t < 0.8 else dark)
    return im


# ---------------------------------------------------------------- the setup program's own small icon (application menu)
def small_mac():
    rows = [
        "                ",
        "    ########    ",
        "   #TTTTTTTT#   ",
        "  #WWWWWWWWW#S# ",
        "  #W.......#SS# ",
        "  #W.KKKKK.#SS# ",
        "  #W.KlLLK.#SS# ",
        "  #W.KLLLK.#SS# ",
        "  #W.KLLLK.#SS# ",
        "  #W.......#SS# ",
        "  #Wg..KKK.#SS# ",
        "  #Wo......#S#  ",
        "  #Wu......##   ",
        "  ##########    ",
    ]
    cmap = {"#": K, "T": P(7, 7, 6), "W": W, ".": P(6, 6, 5), "S": P(4, 4, 3), "K": K, "L": LAV6, "l": LAV7,
            "g": RAINBOW[0], "o": RAINBOW[2], "u": RAINBOW[5]}
    return from_rows(rows, cmap, w=16)


# ---------------------------------------------------------------- a disk: Basilisk II's drive icon, 1 bit,
# what the Mac shows for its disks on the Mini (GPL-2.0-or-later, like this project)
def disk():
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "third_party", "macemu", "BasiliskII", "src", "disk.cpp")
    body = re.search(r"DiskIcon\[258\] = \{(.*?)\};", open(src).read(), re.S).group(1)
    b = [int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", body)]
    im = Img(32, 32)
    for y in range(32):
        for x in range(32):
            if (b[128 + y * 4 + x // 8] >> (7 - x % 8)) & 1:  # mask, then the icon's black
                im.put(x, y, K if (b[y * 4 + x // 8] >> (7 - x % 8)) & 1 else W)
    return im


ICONS = [("icon_wifi", wifi), ("icon_rom", rom), ("icon_cd", cd), ("icon_card", sd_card),
         ("icon_ia", internet_archive), ("icon_sound", sound), ("logo", workshop_logo), ("small_mac", small_mac),
         ("icon_disk", disk)]


def main():
    palette, index = [0], {}
    images = []
    for name, fn in ICONS:
        im = fn()
        px = []
        for y in range(im.h):
            for x in range(im.w):
                c = im.px[y][x]
                if c is CLEAR:
                    px.append(0)
                    continue
                if c not in index:
                    index[c] = len(palette)
                    palette.append((c[0] << 13) | (c[1] << 8) | (c[2] << 2))
                px.append(index[c])
        images.append((name, im.w, im.h, px))
    print("/*\n * setup_icons.h - generated by tools/gen_setup_icons.py; don't edit.\n *\n"
          " * The setup screen's icons, drawn for this project. Pixels are indices into\n"
          " * setup_icon_pal (RGB565 as the panel shows it); 0 is transparent.\n *\n"
          " * SPDX-License-Identifier: GPL-2.0-or-later\n */\n#pragma once\n#include \"setup_img.h\"\n")
    print("static const uint16_t setup_icon_pal[%d] = {%s};\n" % (len(palette), ",".join("0x%04x" % v for v in palette)))
    for name, w, h, px in images:
        print("static const uint8_t %s_px[%d] = {%s};" % (name, len(px), ",".join(str(v) for v in px)))
        print("static const setup_img_t %s = {%d, %d, %s_px, setup_icon_pal};\n" % (name, w, h, name))


if __name__ == "__main__":
    main()
