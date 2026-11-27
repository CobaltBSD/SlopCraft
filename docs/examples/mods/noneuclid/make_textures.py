#!/usr/bin/env python3
"""Draws this mod's one texture, assets/textures/items/portal_wand.png: a 16 x 16 wand - a dark rod with a ring at its tip
whose inside shows a second, smaller ring (a portal seen in a portal). Run from anywhere: python make_textures.py ("make example-mods" runs it in the copy it installs; the texture is
not kept in the repository).
Nothing is copied from anywhere; the picture is these few lines."""
import os, struct, zlib

W = H = 16
px = [[(0, 0, 0, 0)] * W for _ in range(H)]

def put(x, y, c):
    if 0 <= x < W and 0 <= y < H:
        px[y][x] = c

# the rod, from the bottom left corner up to the ring
for i in range(9):
    put(1 + i, 14 - i, (70, 45, 30, 255))
    put(2 + i, 14 - i, (110, 72, 44, 255))
# the ring at the tip: a circle of radius 4 around (11, 4), and one of radius 2 inside it
for y in range(H):
    for x in range(W):
        d = ((x - 11) ** 2 + (y - 4) ** 2) ** 0.5
        if 3.3 <= d <= 4.4:
            put(x, y, (90, 200, 220, 255))
        elif d < 3.3:
            put(x, y, (40, 30, 90, 255) if (d < 1.2 or d > 2.3) else (170, 120, 230, 255))

def png(path):
    raw = b''.join(b'\x00' + bytes(v for p in row for v in p) for row in px)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    data = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)

here = os.path.dirname(os.path.abspath(__file__))
png(os.path.join(here, 'assets', 'textures', 'items', 'portal_wand.png'))
