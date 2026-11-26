/* test_simd.c - every version of every vector kernel of src/simd.c against the kernel's portable C, on random
 * inputs: the same bytes out (doubles and floats compared bit for bit), the same return value, and nothing written
 * where the C writes nothing.
 *
 * What runs depends on how it is built. Built plainly it runs the versions this machine has (SSE2, SSSE3, AVX on
 * x86_64; NEON on arm64; RVV on riscv64 with V). Built with -DSC_SIMD_EMUL_NEON or -DSC_SIMD_EMUL_RVV and
 * -Itests/simd_emul it runs the NEON or RVV versions on the x86_64 build machine, against portable models of their
 * intrinsics (the headers in tests/simd_emul; for RVV once per vector length, -DSC_EMUL_VLEN=...). tests/run.sh's "simd"
 * suite does all of those. With an argument "bench" it also times each version against the C.
 *
 *   clang -std=c99 -O2 -ffp-contract=off -Isrc tests/test_simd.c src/simd.c src/cpu.c src/util.c -o test_simd -lm
 *   clang ... -DSC_SIMD_EMUL_RVV -DSC_EMUL_VLEN=256 -Itests/simd_emul ...   (the RVV versions, modelled) */
#include "simd.h"
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#if defined(SC_SIMD_EMUL_RVV) && !defined(SC_EMUL_VLEN)
#define SC_EMUL_VLEN 128   /* as tests/simd_emul/riscv_vector.h has it */
#endif

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static uint32_t rn(uint32_t n) { return n ? rnd() % n : 0; }
static double rdouble(void) {
    /* noise-like magnitudes most of the time, anything finite now and then */
    if (rn(16)) return ((double)rnd() / 4294967296.0 - 0.5) * (double)(1u << rn(12));
    uint64_t b;
    do { b = (uint64_t)rnd() << 32 | rnd(); } while (((b >> 52) & 0x7FF) == 0x7FF);
    double d;
    memcpy(&d, &b, 8);
    return d;
}

/* A section-like array: runs of a few values, or noise */
static void fill16(uint16_t *v, int n, int kinds, int maxrun, int wide) {
    uint16_t pal[300];
    for (int k = 0; k < kinds; k++) pal[k] = (uint16_t)(wide ? rnd() : rn(4096));
    for (int i = 0; i < n;) {
        uint16_t x = pal[rn((uint32_t)kinds)];
        for (int r = 1 + (int)rn((uint32_t)maxrun); r-- && i < n;) v[i++] = x;
    }
}

/* the versions of kernel k this CPU can run, past the C (variant 0); the count, with the versions in out */
static int runnable(int k, const SimdVariant **all, int *idx) {
    int n = simd_variants(k, all), m = 0;
    cpu_force_mask(~0u);
    unsigned f = cpu_features();
    for (int i = 1; i < n; i++) {
        if (((*all)[i].needs & f) == (*all)[i].needs) idx[m++] = i;
        else printf("  %s: %s not on this CPU, not run\n", simd_kernel_name(k), (*all)[i].isa);
    }
    return m;
}

static int bench;
/* the performance counter (Windows) or the thread's CPU time: fine-grained, unlike clock() on Windows */
static double now(void) {
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* ---------------------------------------------------------------- the kernels, one test each */

static void t_noise_tail(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_NOISE_TAIL, &v, idx);
    SimdNoiseTail ref = (SimdNoiseTail)v[0].fn;
    for (int j = 0; j < m; j++) {
        SimdNoiseTail f = (SimdNoiseTail)v[idx[j]].fn;
        int bad = 0;
        for (int t = 0; t < 3000; t++) {
            int n = t < 70 ? t : (int)rn(70);
            double l[4][70], fy[70], a[70], b[70];
            for (int k = 0; k < n; k++) {
                for (int q = 0; q < 4; q++) l[q][k] = rdouble();
                fy[k] = rn(8) ? (double)rnd() / 4294967296.0 : rdouble();
                a[k] = b[k] = rdouble();
            }
            double fz = (double)rnd() / 4294967296.0, inv = 1.0 / (double)(1 + rn(1 << 16));
            ref(a, l[0], l[1], l[2], l[3], fy, fz, inv, n);
            f(b, l[0], l[1], l[2], l[3], fy, fz, inv, n);
            bad += memcmp(a, b, (size_t)n * sizeof a[0]) != 0;
        }
        CHECK(!bad, "noise_tail %s: %d of 3000 calls differ from the C", v[idx[j]].isa, bad);
        printf("  noise_tail %s: 3000 calls, %d differ\n", v[idx[j]].isa, bad);
    }
}

static void t_changes16(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_CHANGES16, &v, idx);
    typedef void (*Fn)(const uint16_t *, int, uint64_t *);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 2000; t++) {
            static const int sizes[] = {64, 128, 256, 4096};
            int n = sizes[t % 4];
            uint16_t a[4096];
            uint64_t ra[64], rb[64];
            fill16(a, n, 1 + (int)rn(20), 1 + (int)rn(t % 3 ? 40 : 2), (int)rn(2));
            memset(rb, 0xA5, sizeof rb);
            ((Fn)v[0].fn)(a, n, ra);
            ((Fn)v[idx[j]].fn)(a, n, rb);
            bad += memcmp(ra, rb, (size_t)(n / 64) * 8) != 0 || (n < 4096 && rb[n / 64] != 0xA5A5A5A5A5A5A5A5ull);
        }
        CHECK(!bad, "changes16 %s: %d of 2000 arrays differ from the C", v[idx[j]].isa, bad);
        printf("  changes16 %s: 2000 arrays, %d differ\n", v[idx[j]].isa, bad);
    }
}

static void t_read_states4(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_READ_STATES4, &v, idx);
    typedef void (*Fn)(const uint64_t *, const uint16_t *, uint16_t *);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 300; t++) {
            uint64_t w[256];
            uint16_t lut[16], a[4096 + 8], b[4096 + 8];
            for (int k = 0; k < 256; k++) w[k] = (uint64_t)rnd() << 32 | rnd();
            for (int k = 0; k < 16; k++) lut[k] = (uint16_t)rnd();
            memset(b, 0xA5, sizeof b);
            ((Fn)v[0].fn)(w, lut, a);
            ((Fn)v[idx[j]].fn)(w, lut, b);
            bad += memcmp(a, b, 4096 * 2) != 0 || b[4096] != 0xA5A5;
        }
        CHECK(!bad, "read_states4 %s: %d of 300 sections differ from the C", v[idx[j]].isa, bad);
        printf("  read_states4 %s: 300 sections, %d differ\n", v[idx[j]].isa, bad);
    }
}

static void t_states_palette(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_STATES_PALETTE, &v, idx);
    typedef int (*Fn)(const uint16_t *, uint16_t *, uint8_t *);
    for (int j = 0; j < m; j++) {
        int bad = 0, over = 0;
        for (int t = 0; t < 1500; t++) {
            uint16_t blocks[4096], pa[264] = {0}, pb[264] = {0};
            uint8_t ia[4096 + 8], ib[4096 + 8];
            int kinds = t < 300 ? 1 + t : 1 + (int)rn(t & 1 ? 17 : 300);
            fill16(blocks, 4096, kinds, 1 + (int)rn(64), (int)rn(2));
            if (t % 7 == 0) blocks[0] = blocks[1] ^ 1;
            if (t % 11 == 0) blocks[4095] = (uint16_t)rnd();
            int na = ((Fn)v[0].fn)(blocks, pa, ia), nb = ((Fn)v[idx[j]].fn)(blocks, pb, ib);
            over += na < 0;
            bad += na != nb || (na >= 0 && (memcmp(pa, pb, (size_t)na * 2) || memcmp(ia, ib, 4096)));
        }
        CHECK(!bad, "states_palette %s: %d of 1500 sections differ from the C", v[idx[j]].isa, bad);
        printf("  states_palette %s: 1500 sections (%d past 256 ids), %d differ\n", v[idx[j]].isa, over, bad);
    }
}

static void t_pack_states4(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_PACK_STATES4, &v, idx);
    typedef void (*Fn)(const uint8_t *, uint64_t *);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 300; t++) {
            uint8_t in[4096];
            uint64_t a[257], b[257];
            for (int k = 0; k < 4096; k++) in[k] = (uint8_t)rn(16);
            memset(b, 0xA5, sizeof b);
            ((Fn)v[0].fn)(in, a);
            ((Fn)v[idx[j]].fn)(in, b);
            bad += memcmp(a, b, 256 * 8) != 0 || b[256] != 0xA5A5A5A5A5A5A5A5ull;
        }
        CHECK(!bad, "pack_states4 %s: %d of 300 sections differ from the C", v[idx[j]].isa, bad);
        printf("  pack_states4 %s: 300 sections, %d differ\n", v[idx[j]].isa, bad);
    }
}

static void t_section_join_split(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_SECTION_JOIN, &v, idx);
    typedef void (*Join)(const uint8_t *, const uint8_t *, const uint8_t *, uint16_t *);
    typedef int (*Split)(const uint16_t *, uint8_t *, uint8_t *, uint8_t *);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 400; t++) {
            uint8_t bl[4096], ad[2048], da[2048];
            uint16_t a[4097], b[4097];
            for (int k = 0; k < 4096; k++) bl[k] = (uint8_t)rnd();
            for (int k = 0; k < 2048; k++) { ad[k] = (uint8_t)rnd(); da[k] = (uint8_t)rnd(); }
            const uint8_t *add = t % 3 ? ad : NULL, *data = t % 5 == 4 ? NULL : da;
            memset(b, 0xA5, sizeof b);
            ((Join)v[0].fn)(bl, add, data, a);
            ((Join)v[idx[j]].fn)(bl, add, data, b);
            bad += memcmp(a, b, 4096 * 2) != 0 || b[4096] != 0xA5A5;
        }
        CHECK(!bad, "section_join %s: %d of 400 sections differ from the C", v[idx[j]].isa, bad);
        printf("  section_join %s: 400 sections, %d differ\n", v[idx[j]].isa, bad);
    }
    m = runnable(SIMD_K_SECTION_SPLIT, &v, idx);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 400; t++) {
            uint16_t in[4096];
            uint8_t b1[4097], d1[2049], a1[2049], b2[4097], d2[2049], a2[2049];
            /* ids under 256 (no Add), up to 4095, and anything */
            for (int k = 0; k < 4096; k++) in[k] = (uint16_t)(t % 3 == 0 ? rn(4096) : t % 3 == 1 ? rnd() : rnd() & 0x0FFF);
            if (t % 3 == 0 && t % 2) in[rn(4096)] |= 0x1000;
            memset(b2, 0xA5, sizeof b2); memset(d2, 0xA5, sizeof d2); memset(a2, 0xA5, sizeof a2);
            int ra = ((Split)v[0].fn)(in, b1, d1, a1), rb = ((Split)v[idx[j]].fn)(in, b2, d2, a2);
            bad += ra != rb || memcmp(b1, b2, 4096) || memcmp(d1, d2, 2048) || memcmp(a1, a2, 2048) ||
                   b2[4096] != 0xA5 || d2[2048] != 0xA5 || a2[2048] != 0xA5;
        }
        CHECK(!bad, "section_split %s: %d of 400 sections differ from the C", v[idx[j]].isa, bad);
        printf("  section_split %s: 400 sections, %d differ\n", v[idx[j]].isa, bad);
    }
}

/* Whole chunks: a column of layers from the top down, the state carried from layer to layer as world.c does */
static void t_sky_layer(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_SKY_LAYER, &v, idx);
    typedef int (*Fn)(const uint8_t *, uint8_t *, uint8_t *, uint64_t *, uint8_t *, int);
    for (int j = 0; j < m; j++) {
        int bad = 0, layers = 0;
        for (int t = 0; t < 200; t++) {
            uint8_t la[256], lb[256], fa[256], fb[256], na[129], nb[129];
            int sky = t % 4 != 3;
            for (int i = 0; i < 256; i++) { la[i] = lb[i] = sky ? 15 : 0; fa[i] = fb[i] = 0; }
            int density = 1 + (int)rn(40);
            for (int y = 255; y >= 0; y--) {
                uint8_t op[256];
                for (int i = 0; i < 256; i++) {
                    uint32_t r = rn((uint32_t)density * 4);
                    op[i] = r == 0 ? (uint8_t)rn(256) : r == 1 ? 15 : r == 2 ? (uint8_t)(1 + rn(3)) : 0;
                }
                for (int i = 0; i < 128; i++) na[i] = nb[i] = (uint8_t)rnd();
                na[128] = nb[128] = 0x5A;
                uint64_t wa[4], wb[4] = {1, 2, 3, 4};
                int lighting = sky && y >= 1, with_nib = rn(4) != 0;
                int ra = ((Fn)v[0].fn)(op, la, fa, wa, with_nib ? na : NULL, lighting);
                int rb = ((Fn)v[idx[j]].fn)(op, lb, fb, wb, with_nib ? nb : NULL, lighting);
                layers++;
                if (ra != rb || memcmp(la, lb, 256) || memcmp(fa, fb, 256) || memcmp(wa, wb, sizeof wa) ||
                    memcmp(na, nb, 129)) { bad++; break; }
                if (!ra) break;
            }
        }
        CHECK(!bad, "sky_layer %s: %d of 200 chunks differ from the C", v[idx[j]].isa, bad);
        printf("  sky_layer %s: 200 chunks (%d layers), %d differ\n", v[idx[j]].isa, layers, bad);
    }
}

static void t_mix_s16(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_MIX_S16, &v, idx);
    typedef void (*Fn)(const float *, int16_t *, int);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 2000; t++) {
            int n = t < 80 ? t : (int)rn(2049);
            static float acc[2049];
            static int16_t a[2050], b[2050];
            for (int i = 0; i < n; i++) {
                switch (rn(12)) {
                case 0: acc[i] = ((float)(int)(rnd() % 65536) - 32768.0f + 0.5f) / 32767.0f; break;   /* near a tie */
                case 1: acc[i] = (float)((int)rn(7) - 3) * 0.75f; break;                              /* past the clamp */
                case 2: { static const float sp[] = {NAN, INFINITY, -INFINITY, -0.0f, 0.0f, 1.0f, -1.0f, 1e30f, -1e30f};
                          acc[i] = sp[rn(9)]; break; }
                default: acc[i] = ((float)rnd() / 4294967296.0f - 0.5f) * 2.2f; break;
                }
            }
            b[n] = 0x5A5A;
            ((Fn)v[0].fn)(acc, a, n);
            ((Fn)v[idx[j]].fn)(acc, b, n);
            bad += memcmp(a, b, (size_t)n * 2) != 0 || b[n] != 0x5A5A;
        }
        CHECK(!bad, "mix_s16 %s: %d of 2000 buffers differ from the C", v[idx[j]].isa, bad);
        printf("  mix_s16 %s: 2000 buffers, %d differ\n", v[idx[j]].isa, bad);
    }
}

/* Rows of a section's light nibbles into a strided window, as world.c's section cache takes them; the bytes around
 * each 16-byte row (the stride's gap, and past the last row) must keep what they held */
static void t_nibble_rows(void) {
    const SimdVariant *v;
    int idx[8], m = runnable(SIMD_K_NIBBLE_ROWS, &v, idx);
    typedef void (*Fn)(const uint8_t *, int, uint8_t *, int);
    for (int j = 0; j < m; j++) {
        int bad = 0;
        for (int t = 0; t < 2000; t++) {
            static uint8_t nib[16 * 8 * 16], a[16 * 40 + 64], b[16 * 40 + 64];
            int rows = t < 40 ? t % 17 : (int)rn(17), stride = 16 + (int)rn(25);
            for (int k = 0; k < rows * 8; k++) nib[k] = (uint8_t)rnd();
            memset(a, 0xA5, sizeof a);
            memset(b, 0xA5, sizeof b);
            ((Fn)v[0].fn)(nib, rows, a, stride);
            ((Fn)v[idx[j]].fn)(nib, rows, b, stride);
            bad += memcmp(a, b, sizeof a) != 0;
        }
        CHECK(!bad, "nibble_rows %s: %d of 2000 windows differ from the C", v[idx[j]].isa, bad);
        printf("  nibble_rows %s: 2000 windows, %d differ\n", v[idx[j]].isa, bad);
    }
    /* and the C against nib_get's reading of the nibbles, so that the reference itself is the one world.c means */
    uint8_t nib[8], out[16];
    int ok = 1;
    for (int t = 0; t < 100; t++) {
        for (int k = 0; k < 8; k++) nib[k] = (uint8_t)rnd();
        ((Fn)v[0].fn)(nib, 1, out, 16);
        for (int k = 0; k < 16; k++) ok &= out[k] == ((nib[k >> 1] >> ((k & 1) << 2)) & 15);
    }
    CHECK(ok, "nibble_rows c: not nibble k = byte k/2's low nibble for even k, high for odd");
}

/* ---------------------------------------------------------------- bench: each version against the C */

static void bench_all(void) {
    static uint16_t blocks[4096], u16[4096];
    static uint8_t bl[4096], nibs[2048], idx8[4096 + 8], op[256], light[256], found[256];
    static uint64_t words[256];
    static uint16_t pal[264];
    static double arr[33], l[4][33], fy[33];
    static float acc[2048];
    static int16_t out[2048];
    fill16(blocks, 4096, 6, 30, 0);
    for (int k = 0; k < 4096; k++) { bl[k] = (uint8_t)rnd(); idx8[k] = (uint8_t)rn(16); }
    for (int k = 0; k < 2048; k++) { nibs[k] = (uint8_t)rnd(); acc[k] = (float)rnd() / 4294967296.0f - 0.5f; }
    for (int k = 0; k < 256; k++) { words[k] = (uint64_t)rnd() << 32 | rnd(); op[k] = (uint8_t)(rn(4) ? 0 : rn(16)); }
    for (int k = 0; k < 33; k++) { fy[k] = 0.3; for (int q = 0; q < 4; q++) l[q][k] = rdouble(); }
    uint16_t lut[16];
    for (int k = 0; k < 16; k++) lut[k] = (uint16_t)rnd();
    printf("bench (ns per call; the C, then each version):\n");
    for (int k = 0; k < SIMD_K_COUNT; k++) {
        const SimdVariant *v;
        int n = simd_variants(k, &v);
        unsigned f = cpu_features();
        printf("  %-15s", simd_kernel_name(k));
        for (int i = 0; i < n; i++) {
            if ((v[i].needs & f) != v[i].needs) continue;
            /* the best of five rounds: the machine is shared, and the slowest rounds are someone else's */
            int reps = k == SIMD_K_NOISE_TAIL || k == SIMD_K_SKY_LAYER ? 100000 : k == SIMD_K_MIX_S16 ? 1000 : 10000;
            double best = 1e30;
            for (int round = 0; round < 5; round++) {
                double t0 = now();
                for (int r = 0; r < reps; r++) {
                    switch (k) {
                    case SIMD_K_NOISE_TAIL: ((SimdNoiseTail)v[i].fn)(arr, l[0], l[1], l[2], l[3], fy, 0.5, 1.0 / 256, 33); break;
                    case SIMD_K_CHANGES16: ((void (*)(const uint16_t *, int, uint64_t *))v[i].fn)(blocks, 4096, words); break;
                    case SIMD_K_READ_STATES4: ((void (*)(const uint64_t *, const uint16_t *, uint16_t *))v[i].fn)(words, lut, u16); break;
                    case SIMD_K_STATES_PALETTE: ((int (*)(const uint16_t *, uint16_t *, uint8_t *))v[i].fn)(blocks, pal, idx8); break;
                    case SIMD_K_PACK_STATES4: ((void (*)(const uint8_t *, uint64_t *))v[i].fn)(idx8, words); break;
                    case SIMD_K_SECTION_JOIN: ((void (*)(const uint8_t *, const uint8_t *, const uint8_t *, uint16_t *))v[i].fn)(bl, nibs, nibs, u16); break;
                    case SIMD_K_SECTION_SPLIT: ((int (*)(const uint16_t *, uint8_t *, uint8_t *, uint8_t *))v[i].fn)(blocks, bl, nibs, nibs); break;
                    case SIMD_K_SKY_LAYER: { uint64_t w4[4]; memset(light, 15, 256); memset(found, 0, 256);
                        ((int (*)(const uint8_t *, uint8_t *, uint8_t *, uint64_t *, uint8_t *, int))v[i].fn)(op, light, found, w4, nibs, 1); break; }
                    case SIMD_K_MIX_S16: ((void (*)(const float *, int16_t *, int))v[i].fn)(acc, out, 2048); break;
                    case SIMD_K_NIBBLE_ROWS: ((void (*)(const uint8_t *, int, uint8_t *, int))v[i].fn)(nibs, 16, bl, 20); break;
                    }
                }
                if (now() - t0 < best) best = now() - t0;
            }
            printf("  %s %.0f", v[i].isa, best * 1e9 / reps);
        }
        printf("\n");
    }
}

int main(int argc, char **argv) {
    bench = argc > 1 && !strcmp(argv[1], "bench");
    char cpu[300];
    cpu_force_mask(~0u);
    cpu_describe(cpu, sizeof cpu);
#if SC_SIMD_EMUL
#ifdef SC_SIMD_EMUL_RVV
    printf("cpu: %s (RVV modelled in C at VLEN %d)\n", cpu, SC_EMUL_VLEN);
#else
    printf("cpu: %s (NEON modelled in C)\n", cpu);
#endif
#else
    printf("cpu: %s\n", cpu);
#endif
    for (int k = 0; k < SIMD_K_COUNT; k++) {
        const SimdVariant *v;
        int n = simd_variants(k, &v);
        printf("%s:", simd_kernel_name(k));
        for (int i = 0; i < n; i++) printf(" %s", v[i].isa);
        printf("\n");
    }
    t_noise_tail();
    t_changes16();
    t_read_states4();
    t_states_palette();
    t_pack_states4();
    t_section_join_split();
    t_sky_layer();
    t_mix_s16();
    t_nibble_rows();
    if (bench) bench_all();
    cpu_force_mask(~0u);
    printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_SIMD FAILED" : "TEST_SIMD PASSED");
    return fails ? 1 : 0;
}
