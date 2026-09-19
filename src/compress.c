/* compress.c - DEFLATE decoder (RFC 1951), zlib/gzip wrappers, and a simple fixed-Huffman
 * compressor with LZ77 hash matching used for writing region files and level.dat. */
#include "util.h"
#include <string.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ checksums */
static uint32_t crc_table[256];
static int crc_ready;

uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = 1;
    }
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521; b %= 65521;
    }
    return (b << 16) | a;
}

/* ------------------------------------------------------------------ inflate */
typedef struct {
    const uint8_t *src; size_t len, pos;
    uint32_t bitbuf; int bitcnt;
    Buf out;
    int error;
} Inflater;

typedef struct { uint16_t count[16]; uint16_t symbol[320]; } Huff;

static int getbits(Inflater *s, int n) {
    while (s->bitcnt < n) {
        if (s->pos >= s->len) { s->error = 1; return 0; }
        s->bitbuf |= (uint32_t)s->src[s->pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    int v = (int)(s->bitbuf & ((1u << n) - 1));
    s->bitbuf >>= n; s->bitcnt -= n;
    return v;
}

static int huff_build(Huff *h, const uint8_t *lengths, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;
    return 0;
}

static int decode(Inflater *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= getbits(s, 1);
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count; first += count;
        first <<= 1; code <<= 1;
        if (s->error) return -1;
    }
    s->error = 1;
    return -1;
}

static const uint16_t len_base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const uint8_t len_extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const uint16_t dist_base[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const uint8_t dist_extra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

static void out_byte(Inflater *s, uint8_t b) {
    if (s->out.len == s->out.cap) buf_reserve(&s->out, 1);
    s->out.data[s->out.len++] = b;
}

static int codes(Inflater *s, const Huff *lit, const Huff *dist) {
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) { out_byte(s, (uint8_t)sym); continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        int len = len_base[sym] + getbits(s, len_extra[sym]);
        int ds = decode(s, dist);
        if (ds < 0 || ds >= 30) return -1;
        size_t d = dist_base[ds] + getbits(s, dist_extra[ds]);
        if (s->error || d > s->out.len) return -1;
        buf_reserve(&s->out, (size_t)len);
        uint8_t *o = s->out.data;
        size_t p = s->out.len;
        for (int i = 0; i < len; i++) o[p + i] = o[p + i - d];
        s->out.len += (size_t)len;
    }
}

uint8_t *inflate_raw(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len) {
    Inflater s;
    memset(&s, 0, sizeof s);
    s.src = src; s.len = src_len;
    buf_reserve(&s.out, expected ? expected : src_len * 4 + 64);
    int last;
    do {
        last = getbits(&s, 1);
        int type = getbits(&s, 2);
        if (s.error) break;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.pos + 4 > s.len) { s.error = 1; break; }
            unsigned len = s.src[s.pos] | (s.src[s.pos + 1] << 8);
            s.pos += 4;
            if (s.pos + len > s.len) { s.error = 1; break; }
            buf_push(&s.out, s.src + s.pos, len);
            s.pos += len;
        } else if (type == 1) {
            static Huff flit, fdist;
            static int fixed_ready;
            if (!fixed_ready) {
                uint8_t l[288];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                huff_build(&flit, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                huff_build(&fdist, l, 30);
                fixed_ready = 1;
            }
            if (codes(&s, &flit, &fdist)) s.error = 1;
        } else if (type == 2) {
            static const uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
            uint8_t lengths[320];
            Huff lencode, lit, dist;
            int nlen = getbits(&s, 5) + 257, ndist = getbits(&s, 5) + 1, ncode = getbits(&s, 4) + 4;
            if (nlen > 286 || ndist > 30) { s.error = 1; break; }
            memset(lengths, 0, sizeof lengths);
            for (int i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)getbits(&s, 3);
            huff_build(&lencode, lengths, 19);
            int idx = 0;
            while (idx < nlen + ndist && !s.error) {
                int sym = decode(&s, &lencode);
                if (sym < 0) break;
                if (sym < 16) { lengths[idx++] = (uint8_t)sym; continue; }
                int rep, val = 0;
                if (sym == 16) {
                    if (idx == 0) { s.error = 1; break; }
                    val = lengths[idx - 1]; rep = 3 + getbits(&s, 2);
                } else if (sym == 17) rep = 3 + getbits(&s, 3);
                else rep = 11 + getbits(&s, 7);
                if (idx + rep > nlen + ndist) { s.error = 1; break; }
                while (rep--) lengths[idx++] = (uint8_t)val;
            }
            if (s.error) break;
            huff_build(&lit, lengths, nlen);
            huff_build(&dist, lengths + nlen, ndist);
            if (codes(&s, &lit, &dist)) s.error = 1;
        } else {
            s.error = 1;
        }
    } while (!last && !s.error);
    if (s.error) { buf_free(&s.out); return NULL; }
    buf_reserve(&s.out, 1);
    s.out.data[s.out.len] = 0;
    *out_len = s.out.len;
    return s.out.data;
}

uint8_t *zlib_decompress(const uint8_t *src, size_t len, size_t *out_len) {
    if (len < 6 || (src[0] & 0x0F) != 8) return NULL;
    return inflate_raw(src + 2, len - 2, 0, out_len);
}

uint8_t *gzip_decompress(const uint8_t *src, size_t len, size_t *out_len) {
    if (len < 18 || src[0] != 0x1F || src[1] != 0x8B) return NULL;
    uint8_t flg = src[3];
    size_t p = 10;
    if (flg & 4) { if (p + 2 > len) return NULL; p += 2 + (src[p] | (src[p + 1] << 8)); }
    if (flg & 8) { while (p < len && src[p]) p++; p++; }
    if (flg & 16) { while (p < len && src[p]) p++; p++; }
    if (flg & 2) p += 2;
    if (p >= len) return NULL;
    size_t isize = src[len - 4] | (src[len - 3] << 8) | (src[len - 2] << 16) | ((size_t)src[len - 1] << 24);
    return inflate_raw(src + p, len - p, isize, out_len);
}

/* ------------------------------------------------------------------ deflate (fixed Huffman + LZ77) */
typedef struct { Buf out; uint32_t bits; int nbits; } BitWriter;

static void put_bits(BitWriter *w, uint32_t v, int n) {
    w->bits |= v << w->nbits;
    w->nbits += n;
    while (w->nbits >= 8) {
        uint8_t b = (uint8_t)w->bits;
        buf_push(&w->out, &b, 1);
        w->bits >>= 8; w->nbits -= 8;
    }
}

static void put_rev(BitWriter *w, uint32_t code, int n) {  /* huffman codes are MSB-first */
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((code >> i) & 1) << (n - 1 - i);
    put_bits(w, r, n);
}

static void put_lit(BitWriter *w, int sym) {
    if (sym < 144) put_rev(w, 0x30 + sym, 8);
    else if (sym < 256) put_rev(w, 0x190 + sym - 144, 9);
    else if (sym < 280) put_rev(w, sym - 256, 7);
    else put_rev(w, 0xC0 + sym - 280, 8);
}

static void deflate_fixed(BitWriter *w, const uint8_t *src, size_t len) {
    enum { HBITS = 15, WIN = 32768, MAXCHAIN = 32 };
    int32_t *head = xmalloc(sizeof(int32_t) << HBITS);
    int32_t *prev = xmalloc(sizeof(int32_t) * WIN);
    for (int i = 0; i < (1 << HBITS); i++) head[i] = -1;
    put_bits(w, 1, 1);  /* final block */
    put_bits(w, 1, 2);  /* fixed huffman */
    size_t i = 0;
    while (i < len) {
        int best_len = 0; size_t best_dist = 0;
        if (i + 3 <= len) {
            uint32_t h = ((src[i] << 10) ^ (src[i + 1] << 5) ^ src[i + 2]) & ((1 << HBITS) - 1);
            int32_t cand = head[h];
            int chain = MAXCHAIN;
            while (cand >= 0 && i - (size_t)cand <= WIN - 1 && chain--) {
                size_t maxl = len - i < 258 ? len - i : 258;
                size_t l = 0;
                while (l < maxl && src[cand + l] == src[i + l]) l++;
                if ((int)l > best_len) { best_len = (int)l; best_dist = i - (size_t)cand; if (l == maxl) break; }
                cand = prev[cand & (WIN - 1)];
            }
            prev[i & (WIN - 1)] = head[h];
            head[h] = (int32_t)i;
        }
        if (best_len >= 3) {
            int li = 28;
            while (len_base[li] > best_len) li--;
            put_lit(w, 257 + li);
            put_bits(w, (uint32_t)(best_len - len_base[li]), len_extra[li]);
            int di = 29;
            while (dist_base[di] > best_dist) di--;
            put_rev(w, (uint32_t)di, 5);
            put_bits(w, (uint32_t)(best_dist - dist_base[di]), dist_extra[di]);
            for (int k = 1; k < best_len; k++) {
                size_t j = i + (size_t)k;
                if (j + 3 <= len) {
                    uint32_t h = ((src[j] << 10) ^ (src[j + 1] << 5) ^ src[j + 2]) & ((1 << HBITS) - 1);
                    prev[j & (WIN - 1)] = head[h];
                    head[h] = (int32_t)j;
                }
            }
            i += (size_t)best_len;
        } else {
            put_lit(w, src[i]);
            i++;
        }
    }
    put_lit(w, 256);
    if (w->nbits) put_bits(w, 0, 8 - w->nbits);
    free(head); free(prev);
}

uint8_t *zlib_compress(const uint8_t *src, size_t len, size_t *out_len) {
    BitWriter w = {0};
    uint8_t hdr[2] = {0x78, 0x01};
    buf_push(&w.out, hdr, 2);
    deflate_fixed(&w, src, len);
    uint32_t a = adler32(src, len);
    uint8_t tail[4] = {(uint8_t)(a >> 24), (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a};
    buf_push(&w.out, tail, 4);
    *out_len = w.out.len;
    return w.out.data;
}

uint8_t *gzip_compress(const uint8_t *src, size_t len, size_t *out_len) {
    BitWriter w = {0};
    uint8_t hdr[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0};   /* java.util.zip.GZIPOutputStream: no mtime, XFL 0, OS 0 */
    buf_push(&w.out, hdr, 10);
    deflate_fixed(&w, src, len);
    uint32_t c = crc32_update(0, src, len);
    uint8_t tail[8] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24),
                       (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16), (uint8_t)(len >> 24)};
    buf_push(&w.out, tail, 8);
    *out_len = w.out.len;
    return w.out.data;
}
