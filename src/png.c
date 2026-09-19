/* png.c - PNG decoder (all color types, 1-16 bit, Adam7) to RGBA8, and an RGBA8 encoder. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

static int unfilter(uint8_t *raw, size_t rawlen, uint8_t *out, int w, int h, int bpp_bits, int *consumed) {
    size_t stride = ((size_t)w * bpp_bits + 7) / 8;
    int bpp = (bpp_bits + 7) / 8;
    size_t need = (stride + 1) * (size_t)h;
    if (rawlen < need) return 0;
    uint8_t *prev = NULL;
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * (stride + 1);
        int ft = row[0];
        uint8_t *cur = out + (size_t)y * stride;
        memcpy(cur, row + 1, stride);
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)bpp ? cur[x - bpp] : 0;
            int b = prev ? prev[x] : 0;
            int c = (prev && x >= (size_t)bpp) ? prev[x - bpp] : 0;
            switch (ft) {
            case 0: break;
            case 1: cur[x] = (uint8_t)(cur[x] + a); break;
            case 2: cur[x] = (uint8_t)(cur[x] + b); break;
            case 3: cur[x] = (uint8_t)(cur[x] + ((a + b) >> 1)); break;
            case 4: cur[x] = (uint8_t)(cur[x] + paeth(a, b, c)); break;
            default: return 0;
            }
        }
        prev = cur;
    }
    *consumed = (int)need;
    return 1;
}

static int sample(const uint8_t *row, int x, int depth, int chan, int nch) {
    if (depth == 8) return row[x * nch + chan];
    if (depth == 16) return row[(x * nch + chan) * 2];
    int bit = (x * nch + chan) * depth;
    int v = (row[bit / 8] >> (8 - depth - bit % 8)) & ((1 << depth) - 1);
    return v;
}

uint8_t *png_decode(const uint8_t *data, size_t len, int *pw, int *ph) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (len < 8 || memcmp(data, sig, 8)) return NULL;
    size_t p = 8;
    int w = 0, h = 0, depth = 0, ctype = 0, interlace = 0;
    uint8_t palette[256 * 4];
    memset(palette, 255, sizeof palette);
    int trns_set = 0, trns[3] = {0};
    Buf idat = {0};
    while (p + 12 <= len) {
        uint32_t clen = be32(data + p);
        const uint8_t *type = data + p + 4, *c = data + p + 8;
        if (p + 12 + clen > len) break;
        if (!memcmp(type, "IHDR", 4)) {
            w = (int)be32(c); h = (int)be32(c + 4); depth = c[8]; ctype = c[9]; interlace = c[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            for (uint32_t i = 0; i < clen / 3 && i < 256; i++) {
                palette[i * 4] = c[i * 3]; palette[i * 4 + 1] = c[i * 3 + 1]; palette[i * 4 + 2] = c[i * 3 + 2];
            }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (ctype == 3) for (uint32_t i = 0; i < clen && i < 256; i++) palette[i * 4 + 3] = c[i];
            else if (ctype == 0 && clen >= 2) { trns[0] = (c[0] << 8) | c[1]; trns_set = 1; }
            else if (ctype == 2 && clen >= 6) {
                trns[0] = (c[0] << 8) | c[1]; trns[1] = (c[2] << 8) | c[3]; trns[2] = (c[4] << 8) | c[5]; trns_set = 1;
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            buf_push(&idat, c, clen);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + clen;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || !idat.len) { buf_free(&idat); return NULL; }
    int nch = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!nch) { buf_free(&idat); return NULL; }
    size_t rawlen;
    uint8_t *raw = zlib_decompress(idat.data, idat.len, &rawlen);
    buf_free(&idat);
    if (!raw) return NULL;
    int bits = depth * nch;
    uint8_t *rgba = xcalloc((size_t)w * h, 4);
    static const int ax[7] = {0, 4, 0, 2, 0, 1, 0}, ay[7] = {0, 0, 4, 0, 2, 0, 1};
    static const int dx[7] = {8, 8, 4, 4, 2, 2, 1}, dy[7] = {8, 8, 8, 4, 4, 2, 2};
    int passes = interlace ? 7 : 1;
    size_t off = 0;
    int maxv = (1 << depth) - 1;
    for (int pass = 0; pass < passes; pass++) {
        int pw_ = interlace ? (w - ax[pass] + dx[pass] - 1) / dx[pass] : w;
        int ph_ = interlace ? (h - ay[pass] + dy[pass] - 1) / dy[pass] : h;
        if (pw_ <= 0 || ph_ <= 0) continue;
        size_t stride = ((size_t)pw_ * bits + 7) / 8;
        uint8_t *img = xmalloc(stride * ph_);
        int used;
        if (!unfilter(raw + off, rawlen - off, img, pw_, ph_, bits, &used)) { free(img); free(raw); free(rgba); return NULL; }
        off += (size_t)used;
        for (int y = 0; y < ph_; y++) {
            const uint8_t *row = img + (size_t)y * stride;
            for (int x = 0; x < pw_; x++) {
                int ox = interlace ? ax[pass] + x * dx[pass] : x;
                int oy = interlace ? ay[pass] + y * dy[pass] : y;
                uint8_t *o = rgba + ((size_t)oy * w + ox) * 4;
                if (ctype == 3) {
                    int idx = sample(row, x, depth, 0, 1);
                    memcpy(o, palette + idx * 4, 4);
                    continue;
                }
                int v[4];
                for (int k = 0; k < nch; k++) {
                    int s = sample(row, x, depth, k, nch);
                    v[k] = depth == 16 ? s : depth == 8 ? s : s * 255 / maxv;
                }
                int raw16 = 0;
                if (ctype == 0) {
                    if (depth == 16) raw16 = (row[x * 2] << 8) | row[x * 2 + 1];
                    else raw16 = sample(row, x, depth, 0, 1);
                    o[0] = o[1] = o[2] = (uint8_t)v[0];
                    o[3] = (trns_set && raw16 == trns[0]) ? 0 : 255;
                } else if (ctype == 2) {
                    o[0] = (uint8_t)v[0]; o[1] = (uint8_t)v[1]; o[2] = (uint8_t)v[2]; o[3] = 255;
                    if (trns_set) {
                        int r, g, b;
                        if (depth == 16) {
                            r = (row[x * 6] << 8) | row[x * 6 + 1];
                            g = (row[x * 6 + 2] << 8) | row[x * 6 + 3];
                            b = (row[x * 6 + 4] << 8) | row[x * 6 + 5];
                        } else { r = v[0]; g = v[1]; b = v[2]; }
                        if (r == trns[0] && g == trns[1] && b == trns[2]) o[3] = 0;
                    }
                } else if (ctype == 4) {
                    o[0] = o[1] = o[2] = (uint8_t)v[0]; o[3] = (uint8_t)v[1];
                } else {
                    o[0] = (uint8_t)v[0]; o[1] = (uint8_t)v[1]; o[2] = (uint8_t)v[2]; o[3] = (uint8_t)v[3];
                }
            }
        }
        free(img);
    }
    free(raw);
    *pw = w; *ph = h;
    return rgba;
}

static void put_chunk(Buf *b, const char *type, const uint8_t *d, uint32_t n) {
    uint8_t hdr[8] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n,
                      (uint8_t)type[0], (uint8_t)type[1], (uint8_t)type[2], (uint8_t)type[3]};
    buf_push(b, hdr, 8);
    if (n) buf_push(b, d, n);
    uint32_t c = crc32_update(0, hdr + 4, 4);
    c = crc32_update(c, d, n);
    uint8_t cb[4] = {(uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
    buf_push(b, cb, 4);
}

int png_write(const char *path, const uint8_t *rgba, int w, int h) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    Buf b = {0};
    buf_push(&b, sig, 8);
    uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                        (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 6, 0, 0, 0};
    put_chunk(&b, "IHDR", ihdr, 13);
    size_t stride = (size_t)w * 4;
    uint8_t *raw = xmalloc((stride + 1) * h);
    for (int y = 0; y < h; y++) {
        raw[y * (stride + 1)] = 0;
        memcpy(raw + y * (stride + 1) + 1, rgba + (size_t)y * stride, stride);
    }
    size_t zl;
    uint8_t *z = zlib_compress(raw, (stride + 1) * h, &zl);
    free(raw);
    put_chunk(&b, "IDAT", z, (uint32_t)zl);
    free(z);
    put_chunk(&b, "IEND", NULL, 0);
    int ok = file_write(path, b.data, b.len);
    buf_free(&b);
    return ok;
}
