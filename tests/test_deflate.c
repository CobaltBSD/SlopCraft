/* test_deflate.c - compress.c's DEFLATE encoder against java.util.zip.Deflater (zlib 1.2.8 at level 6).
 *
 * Oracle: the test worlds in build/testgame/saves (NEVER the user's own saves), which tests/testworlds.sh makes and
 * tests/testworlds.h declares. In practice the oracle is the halloween copy: it is the one test world whose
 * region files a real vanilla client wrote, and that is exactly why it is a copy and not generated. Every chunk in every region file
 * (region/, DIM-1/region/, DIM1/region/: RegionFile, compression type 2 = DeflaterOutputStream, zlib wrapper) and
 * every gzip .dat / .nbt file (CompressedStreamTools.writeCompressed = GZIPOutputStream) is decompressed with
 * zlib_decompress / gzip_decompress and recompressed with zlib_compress / gzip_compress; the result must be
 * byte-identical to what vanilla wrote. Streams SlopCraft itself wrote with its old fixed-Huffman compressor
 * (zlib header 78 01, or a single final fixed-Huffman block) are counted separately, as are streams from a JVM
 * whose zlib is a 4-byte-hash fork (no length-3 matches at all where stock zlib has some: part of the halloween
 * world was saved by such a JVM; stock zlib at no level / memLevel reproduces them), legacy McRegion .mcr
 * files (written by old Minecraft / Java versions) and gzip-compressed (type 1) region chunks.
 * The same inputs are also fed in DeflaterOutputStream-like pieces (Z_NO_FLUSH, then Z_FINISH) to check that the
 * piece boundaries do not change the output. Unit checks: known answers (lengths and CRC-32 of zlib's output for
 * generated inputs: empty, 1 byte, repetitive, 64 KiB+ window crossing, random = stored blocks, Huffman bit length
 * overflow, far matches), chunked feeding, and round trips through zlib_decompress / gzip_decompress.
 *
 * This is the check that compress.c's use of the system zlib reproduces vanilla's bytes, which is the whole reason
 * the library is a hard requirement rather than a convenience.
 *
 * Build + run from the project root (Git Bash); compress.c is included directly for its internal chunked entry:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -Itools/deps/include \
 *     tests/test_deflate.c src/util.c -Ltools/deps/lib -lz \
 *     -o build/test_deflate.exe && ./build/test_deflate.exe [saves_dir [world]]
 *   (default build/testgame/saves, every world; on Linux/BSD add -D_POSIX_C_SOURCE=200809L, drop the deps paths)
 *
 * With libdeflate ("make fastlibs"), build it a second time the way the client is built, which adds the inflate
 * check below - every stream decoded by libdeflate (the client's path) and by zlib, byte for byte the same - and
 * the round trips of the wire's deflate (zlib_compress_fast):
 *   clang ... -DSC_HAVE_LIBDEFLATE -Ibuild/deps/include tests/test_deflate.c src/util.c \
 *     -Lbuild/deps/lib -ldeflate -Ltools/deps/lib -lz -o build/test_deflate.exe
 */
/* count_len3 below reads a DEFLATE stream symbol by symbol with the bit reader and Huffman decoder that compress.c
 * keeps behind this macro and compiles for nobody else; this asks for them (the client never does). */
#define SC_INHOUSE_INFLATE 1
#include "../src/compress.c"
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------------------------ unit checks */
static uint32_t rng;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return (rng >> 16) & 0x7FFF; }

/* Generated inputs; tools-side the same generator fed Python's zlib (compress level 6, 15 bits, memLevel 8) to get
 * the expected output length and CRC-32 below. */
static uint8_t *gen_case(int which, size_t *n) {
    size_t len = 0;
    uint8_t *d = NULL;
    rng = (uint32_t)which * 7919u + 1u;
    switch (which) {
    case 0: len = 0; d = xmalloc(1); break;                                     /* empty */
    case 1: len = 1; d = xmalloc(1); d[0] = 'a'; break;                         /* one byte */
    case 2: len = 5; d = xmalloc(5); memcpy(d, "hello", 5); break;
    case 3: len = 100000; d = xmalloc(len); memset(d, 'a', len); break;         /* repetitive, max length matches */
    case 4: len = 200000; d = xmalloc(len); for (size_t i = 0; i < len; i++) d[i] = (uint8_t)(i % 37 * 7); break;
    case 5: len = 100000; d = xmalloc(len); for (size_t i = 0; i < len; i++) d[i] = (uint8_t)rnd(); break;  /* stored */
    case 6: len = 300000; d = xmalloc(len); for (size_t i = 0; i < len; i++) d[i] = (uint8_t)('a' + rnd() % 8); break;
    case 7: {                                                                   /* words: lazy matching, slides */
        static const char *const words[] = {"the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ", "dog ",
            "minecraft ", "chunk ", "region ", "deflate ", "inflate ", "huffman ", "tree ", "block ", "stone ", "\n"};
        len = 250000; d = xmalloc(len);
        size_t i = 0;
        while (i < len) {
            const char *w = words[rnd() % 18];
            for (; *w && i < len; w++) d[i++] = (uint8_t)*w;
        }
        break;
    }
    case 8: {                                                                   /* repeats beyond the window */
        uint8_t seg[1000];
        for (int k = 0; k < 1000; k++) seg[k] = (uint8_t)rnd();
        len = 150000; d = xmalloc(len);
        for (size_t i = 0; i < len; i++) d[i] = (i / 1000) % 37 == 0 || (i / 1000) % 37 == 3 ? seg[i % 1000] : (uint8_t)rnd();
        break;
    }
    case 9: {                                                                   /* Fibonacci frequencies: bit length overflow */
        uint32_t f[26];
        f[0] = 1; f[1] = 1;
        for (int k = 2; k < 26; k++) f[k] = f[k - 1] + f[k - 2];
        len = 0;
        for (int k = 0; k < 26; k++) len += f[k];
        d = xmalloc(len);
        size_t i = 0;
        for (int k = 0; k < 26; k++) for (uint32_t j = 0; j < f[k]; j++) d[i++] = (uint8_t)(k * 9 + 1);
        for (size_t k = len - 1; k > 0; k--) {                                  /* shuffle */
            size_t r = ((size_t)rnd() << 15 | rnd()) % (k + 1);
            uint8_t t = d[k]; d[k] = d[r]; d[r] = t;
        }
        break;
    }
    case 10: len = 200000; d = xmalloc(len); for (size_t i = 0; i < len; i++) d[i] = (uint8_t)(rnd() % 64); break;  /* TOO_FAR */
    case 11: {                                                                  /* runs and noise, like chunk data */
        len = 70000; d = xmalloc(len);
        size_t i = 0;
        while (i < len) {
            unsigned run = rnd() % 300, v = rnd() & 255;
            for (unsigned k = 0; k < run && i < len; k++) d[i++] = (uint8_t)v;
            unsigned noise = rnd() % 20;
            for (unsigned k = 0; k < noise && i < len; k++) d[i++] = (uint8_t)rnd();
        }
        break;
    }
    }
    *n = len;
    return d;
}
enum { NCASES = 12 };
/* zlib.compress(data, 6): output length and CRC-32 of the output */
static const struct { size_t len; uint32_t crc; } expect_zlib[NCASES] = {
    {8, 0xC36C0B3Cu},  /* case 0 */
    {9, 0xE02FA872u},  /* case 1 */
    {13, 0xAA85FE44u},  /* case 2 */
    {121, 0x1993B6B2u},  /* case 3 */
    {663, 0xA4AFCEB6u},  /* case 4 */
    {100041, 0x094E110Cu},  /* case 5 */
    {127476, 0x20FA57ECu},  /* case 6 */
    {40108, 0xA2D22D65u},  /* case 7 */
    {146240, 0x9F404C04u},  /* case 8 */
    {123058, 0x7407444Fu},  /* case 9 */
    {151392, 0x73C36F1Eu},  /* case 10 */
    {5916, 0xD5B2A90Au},  /* case 11 */
};

static uint8_t *compress_pieces(const uint8_t *src, size_t len, size_t piece, size_t *out_len) {
    Buf out = {0};
    deflate_java(&out, src, len, piece);
    *out_len = out.len;
    return out.data;
}

static void unit_checks(void) {
    static const uint8_t empty_z[] = {0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
    static const uint8_t a_z[] = {0x78, 0x9C, 0x4B, 0x04, 0x00, 0x00, 0x62, 0x00, 0x62};
    static const uint8_t empty_gz[] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0, 0x03, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t n;
    uint8_t *z = zlib_compress((const uint8_t *)"", 0, &n);
    CHECK(n == sizeof empty_z && !memcmp(z, empty_z, n), "empty zlib stream");
    free(z);
    z = zlib_compress((const uint8_t *)"a", 1, &n);
    CHECK(n == sizeof a_z && !memcmp(z, a_z, n), "zlib of \"a\"");
    free(z);
    z = gzip_compress((const uint8_t *)"", 0, &n);
    CHECK(n == sizeof empty_gz && !memcmp(z, empty_gz, n), "empty gzip stream");
    free(z);
    for (int c = 0; c < NCASES; c++) {
        size_t len, zn, un, gn, gun;
        uint8_t *d = gen_case(c, &len);
        clock_t t0 = clock();
        z = zlib_compress(d, len, &zn);
        double ms = 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
        uint32_t crc = crc32_update(0, z, zn);
        CHECK(zn == expect_zlib[c].len && crc == expect_zlib[c].crc, "case %d: %zu bytes crc %08X, want %zu %08X",
              c, zn, (unsigned)crc, expect_zlib[c].len, (unsigned)expect_zlib[c].crc);
        uint8_t *u = zlib_decompress(z, zn, &un);
        CHECK(u && un == len && !memcmp(u, d, len), "case %d: zlib round trip", c);
        free(u);
        uint8_t *g = gzip_compress(d, len, &gn);
        CHECK(gn == zn - 6 + 18 && !memcmp(g + 10, z + 2, zn - 6), "case %d: gzip body = zlib body", c);
        u = gzip_decompress(g, gn, &gun);
        CHECK(u && gun == len && !memcmp(u, d, len), "case %d: gzip round trip", c);
        free(u); free(g);
        static const size_t pieces[] = {512, 8192, 1, 3, 100000};
        for (int p = 0; p < 5; p++) {
            if (pieces[p] < 16 && len > 100000) continue;
            size_t pn;
            uint8_t *pz = compress_pieces(d, len, pieces[p], &pn);
            CHECK(pn == zn - 6 && !memcmp(pz, z + 2, pn), "case %d: fed in %zu-byte pieces differs", c, pieces[p]);
            free(pz);
        }
#ifdef SC_HAVE_LIBDEFLATE
        {   /* the wire's deflate: any valid stream, so a round trip through both inflaters, and about zlib's size */
            size_t fn, f1, f2;
            uint8_t *f = zlib_compress_fast(d, len, &fn);
            uint8_t *b1 = zlib_decompress(f, fn, &f1);
            uint8_t *b2 = inflate_raw_zlib(f + 2, fn - 2, 0, &f2);
            CHECK(b1 && f1 == len && !memcmp(b1, d, len) && b2 && f2 == len && !memcmp(b2, d, len),
                  "case %d: zlib_compress_fast round trip", c);
            /* same level, different match finder: within a few per cent either way (chunk data: +0.02 %; the
             * word soup of case 7, libdeflate's worst here: +8.6 %) */
            CHECK(fn <= zn + zn / 8 + 16, "case %d: zlib_compress_fast %zu bytes against zlib's %zu", c, fn, zn);
            free(f); free(b1); free(b2);
            /* trailing bytes after the stream are ignored, and a truncated stream is refused, by both inflaters */
            uint8_t *t = xmalloc(zn + 16);
            memcpy(t, z, zn);
            memset(t + zn, 0xA5, 16);
            b1 = zlib_decompress(t, zn + 16, &f1);
            CHECK(b1 && f1 == len && !memcmp(b1, d, len), "case %d: trailing bytes", c);
            free(b1);
            if (zn > 8) {
                b1 = inflate_raw(z + 2, zn - 2 - 4 - 3, len, &f1);
                b2 = inflate_raw_zlib(z + 2, zn - 2 - 4 - 3, len, &f2);
                CHECK(!b1 && !b2, "case %d: a truncated stream is refused (libdeflate %s, zlib %s)", c,
                      b1 ? "decodes it" : "refuses", b2 ? "decodes it" : "refuses");
                free(b1); free(b2);
            }
            free(t);
        }
#endif
        printf("case %2d: %7zu -> %7zu bytes, %.1f ms\n", c, len, zn, ms);
        free(z); free(d);
    }
}

/* ------------------------------------------------------------------ oracle: the test worlds */
static struct {
    int zlib_total, zlib_match, zlib_old, zlib_fork, zlib_mismatch;
    int gz_chunk_total, gz_chunk_match;
    int inflate_checked, inflate_same;   /* SC_HAVE_LIBDEFLATE: libdeflate's inflate against zlib's */
    int mcr_total, mcr_match;
    int dat_total, dat_match, dat_old, dat_fork, dat_mismatch;
    int piece_checked, piece_same, streams;
    int region_files, bad_streams;
    size_t raw_bytes;
    double ms;
} S;
static const char *dump_dir;

static int is_old_fixed_stream(const uint8_t *z, size_t n, int zlib) {
    if (zlib) return n > 2 && z[0] == 0x78 && z[1] == 0x01;
    return n > 10 && (z[10] & 7) == 3;      /* one final fixed-Huffman block: what the old deflate_fixed wrote */
}

static void dump_mismatch(const char *what, const uint8_t *raw, size_t n) {
    static int dumped;
    if (!dump_dir || dumped >= 5) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/mismatch%d.bin", dump_dir, dumped++);
    file_write(path, raw, n);
    printf("   (input of %s written to %s)\n", what, path);
}

static size_t first_diff(const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    size_t i = 0;
    while (i < an && i < bn && a[i] == b[i]) i++;
    return i;
}

/* Number of length-3 matches in a raw DEFLATE stream (-1 if unreadable). Stock zlib hashes 3 bytes and emits
 * length-3 matches (within TOO_FAR) in practically every chunk; zlib forks that hash 4 bytes (Chromium / Cloudflare /
 * Intel-optimised zlib, which some JVM builds link) never do. A stream without any while ours has some was written
 * by such a JVM zlib, not by the stock zlib 1.2.x that java.util.zip uses on the vanilla launcher's JRE. */
static long count_len3(const uint8_t *src, size_t len) {
    static const uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    Inflater s;
    memset(&s, 0, sizeof s);
    s.src = src; s.len = len;
    long n3 = 0;
    int last;
    do {
        Huff lit, dist, lencode;
        uint8_t l[320];
        last = getbits(&s, 1);
        int type = getbits(&s, 2);
        if (s.error || type == 3) return -1;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.pos + 4 > s.len) return -1;
            s.pos += 4 + (size_t)(s.src[s.pos] | (s.src[s.pos + 1] << 8));
            continue;
        }
        if (type == 1) {
            int i = 0;
            for (; i < 144; i++) l[i] = 8;
            for (; i < 256; i++) l[i] = 9;
            for (; i < 280; i++) l[i] = 7;
            for (; i < 288; i++) l[i] = 8;
            huff_build(&lit, l, 288);
            for (i = 0; i < 30; i++) l[i] = 5;
            huff_build(&dist, l, 30);
        } else {
            int nlen = getbits(&s, 5) + 257, ndist = getbits(&s, 5) + 1, ncode = getbits(&s, 4) + 4, idx = 0;
            if (nlen > 286 || ndist > 30) return -1;
            memset(l, 0, sizeof l);
            for (int i = 0; i < ncode; i++) l[order[i]] = (uint8_t)getbits(&s, 3);
            huff_build(&lencode, l, 19);
            while (idx < nlen + ndist && !s.error) {
                int sym = decode(&s, &lencode), rep, val = 0;
                if (sym < 0) return -1;
                if (sym < 16) { l[idx++] = (uint8_t)sym; continue; }
                if (sym == 16) { if (!idx) return -1; val = l[idx - 1]; rep = 3 + getbits(&s, 2); }
                else if (sym == 17) rep = 3 + getbits(&s, 3);
                else rep = 11 + getbits(&s, 7);
                if (idx + rep > nlen + ndist) return -1;
                while (rep--) l[idx++] = (uint8_t)val;
            }
            huff_build(&lit, l, nlen);
            huff_build(&dist, l + nlen, ndist);
        }
        for (;;) {
            int sym = decode(&s, &lit);
            if (sym < 0 || sym > 285) return -1;
            if (sym < 256) continue;
            if (sym == 256) break;
            sym -= 257;
            if (len_base[sym] + getbits(&s, len_extra[sym]) == 3) n3++;
            int ds = decode(&s, &dist);
            if (ds < 0 || ds >= 30) return -1;
            getbits(&s, dist_extra[ds]);
        }
    } while (!last && !s.error);
    return s.error ? -1 : n3;
}

/* returns 1 match, 0 mismatch (*old: 1 = SlopCraft's old compressor, 2 = a 4-byte-hash zlib fork, 0 = unexplained);
 * kind: 0 region zlib, 1 region gzip, 2 mcr, 3 dat */
static int check_stream(const char *where, const uint8_t *z, size_t n, int gz, int kind, int *old) {
    size_t un, rn;
    uint8_t *raw = gz ? gzip_decompress(z, n, &un) : zlib_decompress(z, n, &un);
    *old = 0;
    if (!raw) { S.bad_streams++; CHECK(0, "%s: unreadable stream", where); return 0; }
    S.raw_bytes += un;
#ifdef SC_HAVE_LIBDEFLATE
    {   /* the client inflated that with libdeflate; zlib must give the very same bytes */
        size_t body = gz ? 10 : 2, zn2 = 0;
        if (gz) { size_t p = 10; uint8_t flg = z[3];   /* gzip_decompress's header walk, for the body's start */
            if (flg & 4) p += 2 + (z[p] | (z[p + 1] << 8));
            if (flg & 8) { while (p < n && z[p]) p++; p++; }
            if (flg & 16) { while (p < n && z[p]) p++; p++; }
            if (flg & 2) p += 2;
            body = p; }
        uint8_t *zr = inflate_raw_zlib(z + body, n - body, 0, &zn2);
        S.inflate_checked++;
        if (zr && zn2 == un && !memcmp(zr, raw, un)) S.inflate_same++;
        else CHECK(0, "%s: libdeflate and zlib inflate it differently", where);
        free(zr);
    }
#endif
    clock_t t0 = clock();
    uint8_t *re = gz ? gzip_compress(raw, un, &rn) : zlib_compress(raw, un, &rn);
    S.ms += 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
    int same = rn == n && !memcmp(re, z, n);
    if (!same && gz && rn == n && !memcmp(re + 10, z + 10, n - 10)) same = 1;   /* body equal, header fields differ */
    if (!same) {
        size_t body = gz ? 10 : 2, tail = gz ? 8 : 4;
        *old = is_old_fixed_stream(z, n, !gz) ? 1
             : count_len3(z + body, n - body - tail) == 0 && count_len3(re + body, rn - body - tail) > 0 ? 2 : 0;
        if (!*old) {
            printf("MISMATCH %s: %zu bytes raw, vanilla %zu, ours %zu, first difference at %zu\n", where, un, n, rn,
                   first_diff(z, n, re, rn));
            dump_mismatch(where, raw, un);
        }
    } else if ((kind == 0 || kind == 3) && S.streams++ % 8 == 0) {
        /* every 8th stream again in DeflaterOutputStream-like pieces: 512 (its buffer) and 8192 (BufferedOutputStream) */
        size_t body = gz ? 10 : 2, pn;
        size_t piece = (S.piece_checked & 1) ? 512 : 8192;
        uint8_t *pz = compress_pieces(raw, un, piece, &pn);
        S.piece_checked++;
        if (pn == rn - body - (gz ? 8 : 4) && !memcmp(pz, re + body, pn)) S.piece_same++;
        else CHECK(0, "%s: fed in %zu-byte pieces, the output differs", where, piece);
        free(pz);
    }
    free(re); free(raw);
    return same;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void check_region(const char *path, int mcr) {
    size_t len;
    uint8_t *d = file_read(path, &len);
    if (!d || len < 8192) { free(d); return; }
    S.region_files++;
    for (int idx = 0; idx < 1024; idx++) {
        uint32_t o = be32(d + idx * 4);
        if (!o) continue;
        size_t start = (size_t)(o >> 8) * 4096;
        if (start + 5 > len) continue;
        uint32_t n = be32(d + start);
        int type = d[start + 4];
        if (n <= 1 || start + 4 + n > len) continue;
        char where[1100];
        snprintf(where, sizeof where, "%s chunk %d", path, idx);
        int old, ok = check_stream(where, d + start + 5, n - 1, type == 1, mcr ? 2 : type == 1 ? 1 : 0, &old);
        if (mcr) { S.mcr_total++; S.mcr_match += ok; }
        else if (type == 1) { S.gz_chunk_total++; S.gz_chunk_match += ok; }
        else {
            S.zlib_total++;
            if (ok) S.zlib_match++;
            else if (old == 1) S.zlib_old++;
            else if (old == 2) S.zlib_fork++;
            else S.zlib_mismatch++;
        }
    }
    free(d);
}

static void check_dat(const char *path) {
    size_t len;
    uint8_t *d = file_read(path, &len);
    if (!d || len < 18 || d[0] != 0x1F || d[1] != 0x8B) { free(d); return; }
    int old, ok = check_stream(path, d, len, 1, 3, &old);
    S.dat_total++;
    if (ok) S.dat_match++;
    else if (old == 1) S.dat_old++;
    else if (old == 2) S.dat_fork++;
    else S.dat_mismatch++;
    free(d);
}

static int ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static void walk(const char *dir) {
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *e;
    while ((e = readdir(dp))) {
        if (e->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(path);
        else if (ends_with(path, ".mca")) check_region(path, 0);
        else if (ends_with(path, ".mcr")) check_region(path, 1);
        else if (ends_with(path, ".dat") || ends_with(path, ".dat_old") || ends_with(path, ".dat_mcr") ||
                 ends_with(path, ".nbt")) check_dat(path);
    }
    closedir(dp);
}

static void pct(const char *what, int a, int b) { printf("%-44s %6d / %6d (%.2f%%)\n", what, a, b, b ? 100.0 * a / b : 100.0); }

int main(int argc, char **argv) {
    const char *saves = argc > 1 ? argv[1] : "build/testgame/saves";
    const char *world = argc > 2 ? argv[2] : NULL;
    dump_dir = getenv("DEFLATE_DUMP_DIR");
    if (argc > 2 && !strcmp(argv[1], "--dump-cases")) {     /* writes the generated inputs, for the known answers */
        for (int c = 0; c < NCASES; c++) {
            size_t len;
            uint8_t *d = gen_case(c, &len);
            char p[1024];
            snprintf(p, sizeof p, "%s/case%d.bin", argv[2], c);
            file_write(p, d, len);
            free(d);
        }
        return 0;
    }
    unit_checks();
    if (world) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", saves, world);
        walk(p);
    } else {
        walk(saves);
    }
    printf("\nregion files %d, raw bytes recompressed %zu in %.0f ms (%.1f MB/s)\n", S.region_files, S.raw_bytes, S.ms,
           S.ms > 0 ? (double)S.raw_bytes / 1e3 / S.ms : 0.0);
    pct("region chunks (zlib) identical to vanilla:", S.zlib_match, S.zlib_total - S.zlib_old - S.zlib_fork);
    printf("   ... skipped: SlopCraft's old fixed-Huffman compressor %d, a 4-byte-hash zlib fork (no length-3 matches)"
           " %d; mismatches: %d\n", S.zlib_old, S.zlib_fork, S.zlib_mismatch);
    pct("gzip .dat / .nbt files identical to vanilla:", S.dat_match, S.dat_total - S.dat_old - S.dat_fork);
    printf("   ... skipped: SlopCraft's old compressor %d, a 4-byte-hash zlib fork %d; mismatches: %d\n", S.dat_old,
           S.dat_fork, S.dat_mismatch);
    if (S.gz_chunk_total) pct("gzip (type 1) region chunks identical:", S.gz_chunk_match, S.gz_chunk_total);
    if (S.mcr_total) pct("legacy McRegion .mcr chunks identical (info):", S.mcr_match, S.mcr_total);
    pct("every 8th fed in 512 / 8192-byte pieces, same:", S.piece_same, S.piece_checked);
#ifdef SC_HAVE_LIBDEFLATE
    pct("streams inflated identically by libdeflate and zlib:", S.inflate_same, S.inflate_checked);
    CHECK(S.inflate_same == S.inflate_checked, "%d streams inflate differently", S.inflate_checked - S.inflate_same);
#endif
    CHECK(world || S.zlib_total > 0, "no region chunks found under %s - run  sh tests/testworlds.sh", saves);
    CHECK(S.zlib_mismatch == 0, "%d vanilla region chunks differ", S.zlib_mismatch);
    CHECK(S.dat_mismatch == 0, "%d vanilla .dat files differ", S.dat_mismatch);
    printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_DEFLATE FAILED" : "TEST_DEFLATE PASSED");
    return fails != 0;
}
