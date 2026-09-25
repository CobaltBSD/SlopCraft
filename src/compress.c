/* compress.c - the DEFLATE codec on the system zlib, plus the zlib and gzip framing vanilla writes around it.
 *
 * java.util.zip.Deflater *is* zlib - the JDK bundles it and calls deflateInit2 / deflate / deflateEnd - so linking
 * the real library reproduces vanilla's compressed bytes by construction rather than by porting deflate_slow and
 * trees.c and hoping. zlib_compress = RegionFile chunks (DeflaterOutputStream, zlib wrapper) and gzip_compress =
 * CompressedStreamTools.writeCompressed (GZIPOutputStream) produce byte-for-byte the output of vanilla's Deflater
 * at DEFAULT_COMPRESSION: level 6, raw deflate, windowBits 15, memLevel 8, default strategy. Java feeds the input
 * in pieces with Z_NO_FLUSH and then Z_FINISH; zlib's output does not depend on those piece boundaries, so the
 * whole input is compressed in one pass (tests/test_deflate.c checks both, and every chunk and .dat file vanilla
 * wrote in the test worlds).
 *
 * zlib is required - there is no second implementation in this file any more, and the Makefile fails the build
 * with instructions when it cannot find one. tests/test_deflate.c is what proves the parity claim above. */
#include "util.h"
#include <string.h>
#include <stdlib.h>

#include <zlib.h>

/* zlib's own lengths are uInt, so feed anything larger a window at a time. In practice nothing here is close. */
#define ZCHUNK 0x20000000u

uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    while (n) {
        uInt k = n > ZCHUNK ? (uInt)ZCHUNK : (uInt)n;
        crc = (uint32_t)crc32((uLong)crc, (const Bytef *)p, k);
        p += k; n -= k;
    }
    return crc;
}

static uint32_t sc_adler32(const uint8_t *p, size_t n) {
    uLong a = adler32(0, Z_NULL, 0);
    while (n) {
        uInt k = n > ZCHUNK ? (uInt)ZCHUNK : (uInt)n;
        a = adler32(a, (const Bytef *)p, k);
        p += k; n -= k;
    }
    return (uint32_t)a;
}

/* Raw inflate. The contract: malloc'd and NUL terminated past the end, NULL on a malformed or truncated stream,
 * trailing bytes after the final block ignored, "expected" only a sizing hint. */
uint8_t *inflate_raw(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len) {
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, -15) != Z_OK) return NULL;
    Buf out = {0};
    buf_reserve(&out, expected ? expected + 1 : src_len * 4 + 64);
    size_t in_off = 0;
    for (;;) {
        uInt win = src_len - in_off > ZCHUNK ? (uInt)ZCHUNK : (uInt)(src_len - in_off);
        z.next_in = (Bytef *)(uintptr_t)(src + in_off);
        z.avail_in = win;
        buf_reserve(&out, 4096);
        size_t room = out.cap - out.len;
        z.next_out = out.data + out.len;
        z.avail_out = room > ZCHUNK ? (uInt)ZCHUNK : (uInt)room;
        int r = inflate(&z, Z_NO_FLUSH);
        out.len = (size_t)(z.next_out - out.data);
        in_off += win - z.avail_in;
        if (r == Z_STREAM_END) break;
        /* Z_OK with nothing consumed and nothing produced, or any error, means the stream ran out mid-block. */
        if (r != Z_OK || (z.avail_in == 0 && in_off >= src_len && z.avail_out != 0)) {
            inflateEnd(&z);
            buf_free(&out);
            return NULL;
        }
    }
    inflateEnd(&z);
    buf_reserve(&out, 1);
    out.data[out.len] = 0;
    *out_len = out.len;
    return out.data;
}

/* Raw DEFLATE of src appended to *out, as Java's Deflater(DEFAULT_COMPRESSION) writes it. piece > 0 feeds the input
 * in pieces of that size with Z_NO_FLUSH before Z_FINISH, as DeflaterOutputStream does (same output). */
static void deflate_java(Buf *out, const uint8_t *src, size_t len, size_t piece) {
    z_stream z;
    memset(&z, 0, sizeof z);
    if (deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) fatal("deflateInit2 failed");
    buf_reserve(out, (size_t)deflateBound(&z, (uLong)len) + 64);
    size_t off = 0;
    for (;;) {
        int flush = Z_NO_FLUSH;
        if (piece && off < len) {
            size_t k = len - off < piece ? len - off : piece;
            z.next_in = (Bytef *)(uintptr_t)(src + off);
            z.avail_in = (uInt)k;
            off += k;
        } else {
            z.next_in = (Bytef *)(uintptr_t)(src + off);
            z.avail_in = (uInt)(len - off);
            off = len;
            flush = Z_FINISH;
        }
        for (;;) {
            buf_reserve(out, 4096);
            size_t room = out->cap - out->len;
            z.next_out = out->data + out->len;
            z.avail_out = room > ZCHUNK ? (uInt)ZCHUNK : (uInt)room;
            int r = deflate(&z, flush);
            out->len = (size_t)(z.next_out - out->data);
            if (r == Z_STREAM_END) { deflateEnd(&z); return; }
            if (r != Z_OK && r != Z_BUF_ERROR) fatal("deflate failed (%d)", r);
            if (z.avail_out != 0 && z.avail_in == 0) break;   /* this piece is in; ask for the next one */
        }
    }
}


/* ------------------------------------------------------------------ a standalone DEFLATE symbol reader
 * Not part of the client and not compiled into it. tests/test_deflate.c walks a DEFLATE stream symbol by symbol to
 * count its length-3 matches - that is how it tells a stream written by a 4-byte-hash zlib fork from one written by
 * stock zlib - and defines SC_INHOUSE_INFLATE to ask for the bit reader and the Huffman decoder it needs. */
#ifdef SC_INHOUSE_INFLATE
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

#endif   /* SC_INHOUSE_INFLATE */

/* ================================================================== the zlib and gzip containers
 * The framing java.util.zip puts around the raw DEFLATE stream: header, then the checksum trailer. */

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

/* DeflaterOutputStream: zlib header 78 9C (deflate.c: CM 8, CINFO 7, FLEVEL 2 for level 6), adler32 big-endian */
uint8_t *zlib_compress(const uint8_t *src, size_t len, size_t *out_len) {
    Buf out = {0};
    uint8_t hdr[2] = {0x78, 0x9C};
    buf_push(&out, hdr, 2);
    deflate_java(&out, src, len, 0);
    uint32_t a = sc_adler32(src, len);
    uint8_t tail[4] = {(uint8_t)(a >> 24), (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a};
    buf_push(&out, tail, 4);
    *out_len = out.len;
    return out.data;
}

uint8_t *gzip_compress(const uint8_t *src, size_t len, size_t *out_len) {
    Buf out = {0};
    uint8_t hdr[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0};   /* java.util.zip.GZIPOutputStream: no mtime, XFL 0, OS 0 */
    buf_push(&out, hdr, 10);
    deflate_java(&out, src, len, 0);
    uint32_t c = crc32_update(0, src, len);
    uint8_t tail[8] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24),
                       (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16), (uint8_t)(len >> 24)};
    buf_push(&out, tail, 8);
    *out_len = out.len;
    return out.data;
}
