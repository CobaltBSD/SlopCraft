#!/usr/bin/env python3
# make_textures.py - the textures of this example mod (vehicles), drawn from nothing:
#
#     python make_textures.py [mod directory]     (default: the directory this script is in)
#
# "make example-mods" runs it in the copy it installs; the textures are not kept in the repository.
#
# writes assets/textures/entity/vehicles.png, the one atlas every vehicle's mesh is textured from - 128 x 128, an
# 8 x 8 grid of 16 x 16 cells, each a material (paint, glass, rubber, a tyre's tread, a rim, lights, wood, ...) whose
# number init.lua's CELL table names - and the item icons assets/textures/items/<vehicle>.png (16 x 16). Everything is
# made here by code (flat colours, gradients, a seeded noise, a few drawn shapes): no image is copied from anywhere.
# Deterministic: the same files every run. Plain Python 3 (zlib and struct for the PNG), no other module.
import os
import random
import struct
import sys
import zlib

MOD = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))


def png(path, w, h, px):
    """px: rows of (r, g, b, a) tuples"""
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw.extend(bytes(px[y][x]))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def clamp(v):
    return max(0, min(255, int(round(v))))


def hexc(s):
    s = s.lstrip("#")
    return (int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16))


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def shade(c, k):
    return tuple(c[i] * k for i in range(3))


rng = random.Random(20261126)
W = H = 128
atlas = [[(255, 0, 255, 255) for _ in range(W)] for _ in range(H)]


def cell(n, fn):
    """fn(x, y) -> rgb for 0..15 within cell n"""
    cx, cy = (n % 8) * 16, (n // 8) * 16
    for y in range(16):
        for x in range(16):
            c = fn(x, y)
            a = 255 if len(c) == 3 else c[3]
            atlas[cy + y][cx + x] = (clamp(c[0]), clamp(c[1]), clamp(c[2]), a)


def noisy(base, amount):
    def f(x, y):
        k = 1 + (rng.random() - 0.5) * amount
        return shade(base, k)
    return f


def paint(base):
    # car paint: a little noise, a soft highlight towards the top of the cell
    def f(x, y):
        k = 1.06 - 0.12 * (y / 15.0) + (rng.random() - 0.5) * 0.04
        return shade(base, k)
    return f


def window(frame):
    glass_top, glass_bot = hexc("5a7088"), hexc("1c2834")

    def f(x, y):
        if x < 2 or x > 13 or y < 2 or y > 13:
            return shade(frame, 0.95 + (rng.random() - 0.5) * 0.04)
        # the glass is clear: the mesh renderer cuts out pixels this transparent, so a cabin is seen into and out of
        g = mix(glass_top, glass_bot, (y - 2) / 11.0)
        return (g[0], g[1], g[2], 0)
    return f


def door(base):
    def f(x, y):
        c = shade(base, 1.04 - 0.1 * (y / 15.0) + (rng.random() - 0.5) * 0.03)
        if x == 1 or x == 14:
            c = shade(base, 0.55)           # the seams
        if y in (6,) and 9 <= x <= 12:
            c = (190, 190, 195)             # the handle
        return c
    return f


CELLS = {}

# 0 tyre sidewall, 1 tread, 2 rim, 3 chrome, 4 trim, 5 glass, 6 head light, 7 tail light
cell(0, noisy(hexc("1e1e20"), 0.12))
cell(1, lambda x, y: hexc("141416") if (y % 4 == 0 or x in (5, 10)) else shade(hexc("2a2a2c"), 1 + (rng.random() - 0.5) * 0.1))


def rim(x, y):
    import math
    dx, dy = x - 7.5, y - 7.5
    r = math.hypot(dx, dy)
    a = math.atan2(dy, dx)
    if r > 7.2:
        return hexc("202022")
    if r > 6.2:
        return hexc("8a8c90")
    if r < 1.6:
        return hexc("505256")
    spoke = (math.cos(a * 5) > 0.55)
    return hexc("c4c6ca") if spoke else hexc("34363a")


cell(2, rim)
cell(3, lambda x, y: mix(hexc("e8eaee"), hexc("8c9096"), abs(y - 6) / 9.0))
cell(4, noisy(hexc("2c2c30"), 0.08))
cell(5, lambda x, y: mix(hexc("6e86a0"), hexc("1e2a36"), y / 15.0) + (0,))


def lamp(inner, outer):
    def f(x, y):
        import math
        r = math.hypot(x - 7.5, y - 7.5)
        if r < 3:
            return (255, 255, 255)
        if r < 6:
            return inner
        return outer
    return f


cell(6, lamp(hexc("f4ecc4"), hexc("b8b8b0")))
cell(7, lambda x, y: hexc("e02018") if (x % 5 != 0) else hexc("801010"))
# 8 interior, 9 seat, 10 number plate, 11 grille, 12 wood, 13 white, 14 red stripe, 15 yellow
cell(8, noisy(hexc("3a3a3e"), 0.15))
cell(9, lambda x, y: shade(hexc("6a4428"), 0.85 if y % 5 == 0 else 1.0 + (rng.random() - 0.5) * 0.08))
PLATE = ["................",
         "................",
         "................",
         ".##..##..#.###..",
         "#...#...##...#..",
         ".#..#....#..#...",
         "..#.#....#...#..",
         "##...##.###.##..",
         "................"]


def plate(x, y):
    if y < 3 or y > 12:
        return hexc("202020")
    row = PLATE[min(len(PLATE) - 1, y - 3)] if y - 3 < len(PLATE) else "." * 16
    return hexc("141414") if row[x] == "#" else hexc("ececdc")


cell(10, plate)
cell(11, lambda x, y: hexc("b0b4b8") if y % 3 == 1 else hexc("101012"))
cell(12, lambda x, y: shade(hexc("8a5a2e"), 0.82 + 0.18 * ((x * 3 + y // 4) % 7) / 6.0))
cell(13, paint(hexc("eeeeea")))
cell(14, paint(hexc("c81e1e")))
cell(15, paint(hexc("f2c418")))
# 16 truck blue, 17 sedan red, 18 kart green, 19 orange, 20 aluminium, 21 dark metal, 22 instruments, 23 black rubber
cell(16, paint(hexc("2456a8")))
cell(17, paint(hexc("b4141c")))
cell(18, paint(hexc("2a9a3a")))
cell(19, paint(hexc("ee7a12")))
cell(20, lambda x, y: shade(hexc("c8ccd0"), 1.0 + 0.05 * ((x + y) % 3 - 1) + (rng.random() - 0.5) * 0.03))
cell(21, noisy(hexc("44464a"), 0.2))


def instruments(x, y):
    import math
    for (gx, gy) in ((4, 8), (11, 8)):
        r = math.hypot(x - gx, y - gy)
        if r < 3.2:
            if r > 2.4:
                return hexc("c8c8c8")
            if abs((x - gx) - (gy - y)) < 0.8 and y <= gy:
                return hexc("ff6020")
            return hexc("101010")
    return hexc("242428")


cell(22, instruments)
cell(23, noisy(hexc("121212"), 0.1))
# 24-27 windows with a frame of each paint; 28, 29 doors
cell(24, window(hexc("b4141c")))
cell(25, window(hexc("2456a8")))
cell(26, window(hexc("eeeeea")))
cell(27, window(hexc("f2c418")))
cell(28, door(hexc("b4141c")))
cell(29, door(hexc("2456a8")))
# 30 the truck bed's planks, 31 canvas, 32 the plane's registration, 33 propeller tip, 34 exhaust, 35 indicator
cell(30, lambda x, y: shade(hexc("7a5530"), 0.7 if x % 4 == 0 else 0.95 + (rng.random() - 0.5) * 0.1))
cell(31, noisy(hexc("7c7a5c"), 0.1))
REG = ["................",
       "................",
       "................",
       "................",
       ".###.###...#..#.",
       ".#...#.....#.#..",
       ".###.#...#.##...",
       "...#.#.....#.#..",
       ".###.###...#..#.",
       "................"]


def registration(x, y):
    row = REG[y] if y < len(REG) else "." * 16
    return hexc("1a1a1a") if row[x] == "#" else shade(hexc("eeeeea"), 1.0 + (rng.random() - 0.5) * 0.03)


cell(32, registration)
cell(33, lambda x, y: hexc("f2c418") if y < 4 else shade(hexc("8a5a2e"), 0.9))
cell(34, lambda x, y: mix(hexc("6a6a6a"), hexc("1a1a1a"), min(1.0, ((x - 7.5) ** 2 + (y - 7.5) ** 2) ** 0.5 / 7)))
cell(35, lamp(hexc("ffb030"), hexc("a06010")))
# 36 a disc of the spinning propeller (translucent), 37 kart frame tube, 38 seat belt / straps, 39 carbon
cell(36, lambda x, y: (60, 50, 40, 70 if ((x - 7.5) ** 2 + (y - 7.5) ** 2) < 56 else 0))
cell(37, lambda x, y: mix(hexc("d0d2d6"), hexc("606266"), abs(y - 5) / 10.0))
cell(38, noisy(hexc("1a1a3a"), 0.1))
cell(39, lambda x, y: hexc("26262a") if (x + y) % 4 < 2 else hexc("1a1a1c"))

png(os.path.join(MOD, "assets", "textures", "entity", "vehicles.png"), W, H, atlas)

# ---------------------------------------------------------------- item icons (16 x 16)
T = (0, 0, 0, 0)


def icon(name, rows, pal):
    px = [[T] * 16 for _ in range(16)]
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch != ".":
                c = pal[ch]
                px[y][x] = (c[0], c[1], c[2], 255)
    png(os.path.join(MOD, "assets", "textures", "items", name + ".png"), 16, 16, px)


BASE = {"k": hexc("161616"), "g": hexc("9aaab8"), "w": hexc("dcdcdc"), "s": hexc("8a8c90"), "y": hexc("f4ecc4"),
        "t": hexc("e02018")}

icon("car", ["................",
             "................",
             "................",
             "................",
             "................",
             ".....rrrrrr.....",
             "....rggrrggr....",
             "...rgggrrgggr...",
             ".rrrrrrrrrrrrrr.",
             "yrrrrrrrrrrrrrrt",
             "rrrrrrrrrrrrrrrr",
             "rrrkkkrrrrrkkkrr",
             "..kkskk...kkskk.",
             "...kkk.....kkk..",
             "................",
             "................"], dict(BASE, r=hexc("b4141c")))
icon("truck", ["................",
               "................",
               "................",
               "................",
               "..........bbbb..",
               "..........bggb..",
               "..........bgggb.",
               "dddddddddbbbbbby",
               "dddddddddbbbbbbb",
               "bbbbbbbbbbbbbbbb",
               "bbkkkbbbbbbkkkbb",
               ".kkskk....kkskk.",
               "..kkk......kkk..",
               "................",
               "................",
               "................"], dict(BASE, b=hexc("2456a8"), d=hexc("7a5530")))
icon("kart", ["................",
              "................",
              "................",
              "................",
              "................",
              "................",
              "......hh........",
              "......hh........",
              ".....ooo.....s..",
              "....ooooo...s...",
              "..yyyyyyyyyyyy..",
              ".kkkyyyyyyyykkk.",
              ".kskssssssssksk.",
              ".kkk........kkk.",
              "................",
              "................"], dict(BASE, h=hexc("2a9a3a"), o=hexc("ee7a12")))
icon("plane", ["................",
               ".......ww.......",
               ".......ww.......",
               ".......gg.......",
               "wwwwwwwwwwwwwwww",
               "rrrrrrrwwrrrrrrr",
               "wwwwwwwwwwwwwwww",
               ".......ww.......",
               ".......ww.......",
               ".......ww.......",
               ".......ww.......",
               "......wwww......",
               "....rrwwwwrr....",
               ".......ww.......",
               "................",
               "................"], dict(BASE, r=hexc("c81e1e")))
print("vehicles textures written into", MOD)
