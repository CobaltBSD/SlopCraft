# pngdiff.py A.png B.png [DIFF.png]  (python tests/scripts/pngdiff.py; needs numpy)
# Compares two 8-bit RGB/RGBA PNGs pixel by pixel: count of differing pixels, max channel difference, a histogram
# of the per-pixel max difference, and optionally a diff image (differing pixels white, scaled by difference).
import sys, zlib, struct
import numpy as np

def read_png(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n', path
    i = 8; idat = b''; w = h = ct = 0
    while i < len(d):
        n, t = struct.unpack('>I4s', d[i:i + 8]); c = d[i + 8:i + 8 + n]; i += 12 + n
        if t == b'IHDR': w, h, bd, ct, _, _, il = struct.unpack('>IIBBBBB', c); assert bd == 8 and il == 0
        elif t == b'IDAT': idat += c
    ch = {2: 3, 6: 4, 0: 1, 4: 2}[ct]
    raw = zlib.decompress(idat)
    stride = w * ch
    out = np.zeros((h, stride), dtype=np.uint8)
    prev = np.zeros(stride, dtype=np.int32)
    pos = 0
    for y in range(h):
        f = raw[pos]; line = np.frombuffer(raw[pos + 1:pos + 1 + stride], dtype=np.uint8).astype(np.int32); pos += 1 + stride
        if f == 0: cur = line
        elif f == 2: cur = (line + prev) & 255
        else:
            cur = np.zeros(stride, dtype=np.int32)
            for x in range(stride):
                a = cur[x - ch] if x >= ch else 0; b = prev[x]; c = prev[x - ch] if x >= ch else 0
                if f == 1: p = a
                elif f == 3: p = (a + b) >> 1
                else:
                    pa = abs(b - c); pb = abs(a - c); pc = abs(a + b - 2 * c)
                    p = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                cur[x] = (line[x] + p) & 255
        out[y] = cur; prev = cur
    return out.reshape(h, w, ch)[:, :, :3]

def write_png(path, img):
    h, w, _ = img.shape
    raw = b''.join(b'\x00' + img[y].tobytes() for y in range(h))
    def chunk(t, c): return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))

a = read_png(sys.argv[1]).astype(np.int32); b = read_png(sys.argv[2]).astype(np.int32)
if a.shape != b.shape: print('size differs', a.shape, b.shape); sys.exit(2)
d = np.abs(a - b).max(axis=2)
n = int((d > 0).sum())
print('%s vs %s: %dx%d, %d pixels differ (%.4f%%), max channel diff %d' % (sys.argv[1], sys.argv[2], a.shape[1], a.shape[0], n, 100.0 * n / d.size, int(d.max())))
if n:
    hist = np.bincount(d.ravel(), minlength=256)
    print('  per-pixel max diff histogram:', ', '.join('%d:%d' % (k, int(hist[k])) for k in range(1, 256) if hist[k]))
if len(sys.argv) > 3:
    img = np.zeros(a.shape, dtype=np.uint8)
    v = np.where(d > 0, np.minimum(255, 64 + d * 8), 0).astype(np.uint8)
    img[:, :, 0] = v; img[:, :, 1] = v; img[:, :, 2] = v
    write_png(sys.argv[3], img)
