/* simd.c - the vector kernels (simd.h): the portable C of each, the dispatch, and the per-architecture versions,
 * which live in three files of their own so that each can be read on its own terms:
 *
 *   src/simd_x86.inc    SSE2, SSSE3 and AVX (x86_64), with function-level target attributes where beyond SSE2
 *   src/simd_neon.inc   NEON (arm64), which every arm64 CPU has
 *   src/simd_rvv.inc    RVV 1.0 intrinsics (riscv64), vector-length agnostic: written for any VLEN from 128 up
 *
 * Each is compiled only for its own architecture (cpu.h's SC_X86_SIMD, SC_NEON, SC_RVV). The portable C below is
 * the reference every version is compared with (tests/test_simd.c), and what runs everywhere else and under
 * SC_SIMD=none. */
#include "simd.h"
#include "cpu.h"
#include "compat.h"
#include <math.h>
#include <string.h>

/* No a*b+c fused into one instruction: the noise kernel rounds as Java does (cpu.h, and the manual's ch. 16) */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

/* ================================================================= the portable C */

static inline double lerp(double t, double a, double b) { return a + t * (b - a); }

static void noise_tail_c(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                         const double *fy, double fz, double inv, int n) {
    for (int k = 0; k < n; k++) {
        double m1 = lerp(fy[k], l1[k], l2[k]);
        double m2 = lerp(fy[k], l3[k], l4[k]);
        double v = lerp(fz, m1, m2);
        arr[k] = arr[k] + v * inv;
    }
}

static void changes16_c(const uint16_t *v, int n, uint64_t *bits) {
    for (int i = 0; i < n; i += 64) {
        uint64_t w = 0;
        for (int j = 0; j < 64; j++)
            if (i + j == 0 || v[i + j] != v[i + j - 1]) w |= 1ull << j;
        bits[i / 64] = w;
    }
}

static void read_states4_c(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks) {
    for (int k = 0; k < 256; k++) {
        uint64_t w = words[k];
        for (int j = 0; j < 16; j++) blocks[k * 16 + j] = lut[(w >> (4 * j)) & 15];
    }
}

/* A block equal to the one before it (most of a section: runs of stone, air, water) takes that one's index without
 * a search. */
static int states_palette_c(const uint16_t *blocks, uint16_t *pal, uint8_t *idx) {
    int n = 0, prev = -1;
    uint8_t pv = 0;
    for (int i = 0; i < 4096; i++) {
        if (blocks[i] == prev) { idx[i] = pv; continue; }
        prev = blocks[i];
        int k = 0;
        while (k < n && pal[k] != blocks[i]) k++;
        if (k == n) {
            if (n == 256) return -1;
            pal[n++] = blocks[i];
        }
        idx[i] = pv = (uint8_t)k;
    }
    return n;
}

static void pack_states4_c(const uint8_t *idx, uint64_t *data) {
    for (int k = 0; k < 256; k++) {
        uint64_t w = 0;
        for (int j = 0; j < 16; j++) w |= (uint64_t)idx[k * 16 + j] << (4 * j);
        data[k] = w;
    }
}

static int nib_get(const uint8_t *a, int i) { return (a[i >> 1] >> ((i & 1) << 2)) & 15; }

static void section_join_c(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out) {
    for (int k = 0; k < 4096; k++) {
        int id = blocks[k] | (add ? nib_get(add, k) << 8 : 0);
        int meta = data ? nib_get(data, k) : 0;
        out[k] = (uint16_t)(id << 4 | meta);
    }
}

static int section_split_c(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add) {
    int any_add = 0;
    for (int k = 0; k < 4096; k += 2) {
        blocks[k] = (uint8_t)(in[k] >> 4);
        blocks[k + 1] = (uint8_t)(in[k + 1] >> 4);
        data[k / 2] = (uint8_t)((in[k] & 15) | (in[k + 1] & 15) << 4);
        add[k / 2] = (uint8_t)(in[k] >> 12 | (in[k + 1] >> 12) << 4);
        any_add |= add[k / 2] != 0;
    }
    return any_add;
}

static int sky_layer_c(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4], uint8_t *nib, int lighting) {
    int live = 0;
    for (int w = 0; w < 4; w++) newly[w] = 0;
    for (int i = 0; i < 256; i++) {
        if (op[i] && !found[i]) newly[i >> 6] |= 1ull << (i & 63);
        if (op[i]) found[i] = 0xFF;
        if (!found[i]) live = 1;
        if (!lighting) continue;
        int o = op[i], l = light[i];
        if (o == 0 && l != 15) o = 1;
        l = l > o ? l - o : 0;
        light[i] = (uint8_t)l;
        if (!l) continue;
        live = 1;
        if (nib) {
            int sh = (i & 1) << 2;
            nib[i >> 1] = (uint8_t)((nib[i >> 1] & ~(15 << sh)) | l << sh);
        }
    }
    return live;
}

static void mix_s16_c(const float *acc, int16_t *out, int n) {
    for (int i = 0; i < n; i++) {
        float s = acc[i] * 32767.0f;
        if (!(s == s)) s = 0;
        out[i] = (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int)lrintf(s));
    }
}

static void nibble_rows_c(const uint8_t *nib, int rows, uint8_t *out, int stride) {
    for (int r = 0; r < rows; r++)
        for (int k = 0; k < 16; k++) out[(size_t)r * (size_t)stride + (size_t)k] = (uint8_t)((nib[r * 8 + k / 2] >> ((k & 1) << 2)) & 15);
}

#if SC_NEON || SC_RVV
/* states_palette from the places the ids change (simd_changes16's bits): one palette search per run, by `find` (the
 * index of key in pal[0..n), or n), and the run's indices filled after it. The NEON and RVV versions are this with
 * their own two halves. */
static inline int palette_from_changes(const uint16_t *blocks, const uint64_t ch[64], uint16_t *pal, uint8_t *idx,
                                       int (*find)(const uint16_t *pal, int n, uint16_t key)) {
    int n = 0, start = 0;
    uint8_t pv = 0;
    for (int w = 0; w < 64; w++)
        for (uint64_t m = ch[w]; m; m &= m - 1) {
            int p = w * 64 + sc_ctzll(m);
            memset(idx + start, pv, (size_t)(p - start));   /* the run before this one */
            start = p;
            int k = find(pal, n, blocks[p]);
            if (k == n) {
                if (n == 256) return -1;
                pal[n++] = blocks[p];
            }
            pv = (uint8_t)k;
        }
    memset(idx + start, pv, (size_t)(4096 - start));
    return n;
}
#endif

/* ================================================================= the versions per architecture */

#if SC_X86_SIMD
#include "simd_x86.inc"
#endif
#if SC_NEON
#include "simd_neon.inc"
#endif
#if SC_RVV
#include "simd_rvv.inc"
#endif

/* ================================================================= the dispatch */

/* Each kernel's versions, the portable C first and the rest in the order they are preferred in: a call takes the
 * last one whose features the CPU has (after SC_SIMD's cap). */
#define FN(f) ((void (*)(void))(f))
#define C_ONLY(f) {"c", 0, FN(f)}

static const SimdVariant V_NOISE_TAIL[] = {
    C_ONLY(noise_tail_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(noise_tail_sse2)},
    {"avx", CPU_AVX, FN(noise_tail_avx)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(noise_tail_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(noise_tail_rvv)},
#endif
};

static const SimdVariant V_CHANGES16[] = {
    C_ONLY(changes16_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(changes16_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(changes16_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(changes16_rvv)},
#endif
};

static const SimdVariant V_READ_STATES4[] = {
    C_ONLY(read_states4_c),
#if SC_X86_SIMD
    {"ssse3", CPU_SSSE3, FN(read_states4_ssse3)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(read_states4_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(read_states4_rvv)},
#endif
};

static const SimdVariant V_STATES_PALETTE[] = {
    C_ONLY(states_palette_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(states_palette_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(states_palette_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(states_palette_rvv)},
#endif
};

static const SimdVariant V_PACK_STATES4[] = {
    C_ONLY(pack_states4_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(pack_states4_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(pack_states4_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(pack_states4_rvv)},
#endif
};

static const SimdVariant V_SECTION_JOIN[] = {
    C_ONLY(section_join_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(section_join_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(section_join_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(section_join_rvv)},
#endif
};

static const SimdVariant V_SECTION_SPLIT[] = {
    C_ONLY(section_split_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(section_split_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(section_split_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(section_split_rvv)},
#endif
};

static const SimdVariant V_SKY_LAYER[] = {
    C_ONLY(sky_layer_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(sky_layer_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(sky_layer_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(sky_layer_rvv)},
#endif
};

static const SimdVariant V_MIX_S16[] = {
    C_ONLY(mix_s16_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(mix_s16_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(mix_s16_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(mix_s16_rvv)},
#endif
};

static const SimdVariant V_NIBBLE_ROWS[] = {
    C_ONLY(nibble_rows_c),
#if SC_X86_SIMD
    {"sse2", CPU_SSE2, FN(nibble_rows_sse2)},
#endif
#if SC_NEON
    {"neon", CPU_NEON, FN(nibble_rows_neon)},
#endif
#if SC_RVV
    {"rvv", CPU_RVV, FN(nibble_rows_rvv)},
#endif
};

#define COUNT(a) ((int)(sizeof a / sizeof a[0]))
static const struct { const char *name; const SimdVariant *v; int n; } KERNELS[SIMD_K_COUNT] = {
    [SIMD_K_NOISE_TAIL]     = {"noise_tail", V_NOISE_TAIL, COUNT(V_NOISE_TAIL)},
    [SIMD_K_CHANGES16]      = {"changes16", V_CHANGES16, COUNT(V_CHANGES16)},
    [SIMD_K_READ_STATES4]   = {"read_states4", V_READ_STATES4, COUNT(V_READ_STATES4)},
    [SIMD_K_STATES_PALETTE] = {"states_palette", V_STATES_PALETTE, COUNT(V_STATES_PALETTE)},
    [SIMD_K_PACK_STATES4]   = {"pack_states4", V_PACK_STATES4, COUNT(V_PACK_STATES4)},
    [SIMD_K_SECTION_JOIN]   = {"section_join", V_SECTION_JOIN, COUNT(V_SECTION_JOIN)},
    [SIMD_K_SECTION_SPLIT]  = {"section_split", V_SECTION_SPLIT, COUNT(V_SECTION_SPLIT)},
    [SIMD_K_SKY_LAYER]      = {"sky_layer", V_SKY_LAYER, COUNT(V_SKY_LAYER)},
    [SIMD_K_MIX_S16]        = {"mix_s16", V_MIX_S16, COUNT(V_MIX_S16)},
    [SIMD_K_NIBBLE_ROWS]    = {"nibble_rows", V_NIBBLE_ROWS, COUNT(V_NIBBLE_ROWS)},
};

/* The best version of kernel k for the features in use: a few compares per call, and nothing cached, so that
 * cpu_force_mask takes effect on the next call. */
static void (*pick(int k))(void) {
    const SimdVariant *v = KERNELS[k].v;
    unsigned f = cpu_features();
    for (int i = KERNELS[k].n - 1; i > 0; i--)
        if ((v[i].needs & f) == v[i].needs) return v[i].fn;
    return v[0].fn;
}

int simd_variants(int k, const SimdVariant **out) {
    if (k < 0 || k >= SIMD_K_COUNT) return 0;
    *out = KERNELS[k].v;
    return KERNELS[k].n;
}

const char *simd_kernel_name(int k) { return k >= 0 && k < SIMD_K_COUNT ? KERNELS[k].name : "?"; }

int simd_active(void) { return (cpu_features() & CPU_SIMD_BASE) != 0 && SC_ANY_SIMD; }

typedef void (*ChangesFn)(const uint16_t *, int, uint64_t *);
typedef void (*ReadStatesFn)(const uint64_t *, const uint16_t *, uint16_t *);
typedef int (*PaletteFn)(const uint16_t *, uint16_t *, uint8_t *);
typedef void (*PackFn)(const uint8_t *, uint64_t *);
typedef void (*JoinFn)(const uint8_t *, const uint8_t *, const uint8_t *, uint16_t *);
typedef int (*SplitFn)(const uint16_t *, uint8_t *, uint8_t *, uint8_t *);
typedef int (*SkyFn)(const uint8_t *, uint8_t *, uint8_t *, uint64_t *, uint8_t *, int);
typedef void (*MixFn)(const float *, int16_t *, int);
typedef void (*NibbleRowsFn)(const uint8_t *, int, uint8_t *, int);

SimdNoiseTail simd_noise_tail(void) { return (SimdNoiseTail)pick(SIMD_K_NOISE_TAIL); }
void simd_changes16(const uint16_t *v, int n, uint64_t *bits) { ((ChangesFn)pick(SIMD_K_CHANGES16))(v, n, bits); }
void simd_read_states4(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks) {
    ((ReadStatesFn)pick(SIMD_K_READ_STATES4))(words, lut, blocks);
}
int simd_states_palette(const uint16_t *blocks, uint16_t *pal, uint8_t *idx) {
    return ((PaletteFn)pick(SIMD_K_STATES_PALETTE))(blocks, pal, idx);
}
void simd_pack_states4(const uint8_t *idx, uint64_t *data) { ((PackFn)pick(SIMD_K_PACK_STATES4))(idx, data); }
void simd_section_join(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out) {
    ((JoinFn)pick(SIMD_K_SECTION_JOIN))(blocks, add, data, out);
}
int simd_section_split(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add) {
    return ((SplitFn)pick(SIMD_K_SECTION_SPLIT))(in, blocks, data, add);
}
int simd_sky_layer(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4], uint8_t *nib, int lighting) {
    return ((SkyFn)pick(SIMD_K_SKY_LAYER))(op, light, found, newly, nib, lighting);
}
void simd_mix_s16(const float *acc, int16_t *out, int n) { ((MixFn)pick(SIMD_K_MIX_S16))(acc, out, n); }
void simd_nibble_rows(const uint8_t *nib, int rows, uint8_t *out, int stride) {
    ((NibbleRowsFn)pick(SIMD_K_NIBBLE_ROWS))(nib, rows, out, stride);
}
