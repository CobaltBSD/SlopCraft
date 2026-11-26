/* simd_x86.inc - the x86_64 versions of the vector kernels (simd.h), included by src/simd.c when SC_X86_SIMD.
 *
 * SSE2 is part of x86_64 and needs nothing; the SSSE3 and AVX versions are compiled with a function-level target
 * attribute (CPU_TARGET) and only ever called when cpu_features() says the CPU has the extension. Same results as the
 * portable C in simd.c, for every input its contract allows. */
#include <immintrin.h>

/* ---- noise_tail: two doubles a step (SSE2) or four (AVX). lerp(t, a, b) = a + t * (b - a): subtract, multiply,
 * add, each rounded, as in Java */
#define LERP2(t, a, b) _mm_add_pd((a), _mm_mul_pd((t), _mm_sub_pd((b), (a))))
#define LERP4(t, a, b) _mm256_add_pd((a), _mm256_mul_pd((t), _mm256_sub_pd((b), (a))))

static void noise_tail_sse2(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                            const double *fy, double fz, double inv, int n) {
    __m128d vfz = _mm_set1_pd(fz), vinv = _mm_set1_pd(inv);
    int k = 0;
    for (; k + 2 <= n; k += 2) {
        __m128d t = _mm_loadu_pd(fy + k);
        __m128d a = _mm_loadu_pd(l1 + k);
        __m128d m1 = LERP2(t, a, _mm_loadu_pd(l2 + k));
        __m128d c = _mm_loadu_pd(l3 + k);
        __m128d m2 = LERP2(t, c, _mm_loadu_pd(l4 + k));
        __m128d v = LERP2(vfz, m1, m2);
        _mm_storeu_pd(arr + k, _mm_add_pd(_mm_loadu_pd(arr + k), _mm_mul_pd(v, vinv)));
    }
    noise_tail_c(arr + k, l1 + k, l2 + k, l3 + k, l4 + k, fy + k, fz, inv, n - k);
}

CPU_TARGET("avx")
static void noise_tail_avx(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                           const double *fy, double fz, double inv, int n) {
    __m256d vfz = _mm256_set1_pd(fz), vinv = _mm256_set1_pd(inv);
    int k = 0;
    for (; k + 4 <= n; k += 4) {
        __m256d t = _mm256_loadu_pd(fy + k);
        __m256d a = _mm256_loadu_pd(l1 + k);
        __m256d m1 = LERP4(t, a, _mm256_loadu_pd(l2 + k));
        __m256d c = _mm256_loadu_pd(l3 + k);
        __m256d m2 = LERP4(t, c, _mm256_loadu_pd(l4 + k));
        __m256d v = LERP4(vfz, m1, m2);
        _mm256_storeu_pd(arr + k, _mm256_add_pd(_mm256_loadu_pd(arr + k), _mm256_mul_pd(v, vinv)));
    }
    for (; k < n; k++) {   /* not noise_tail_c: a call from an AVX function to a plain one costs a VZEROUPPER */
        double m1 = lerp(fy[k], l1[k], l2[k]);
        double m2 = lerp(fy[k], l3[k], l4[k]);
        double v = lerp(fz, m1, m2);
        arr[k] = arr[k] + v * inv;
    }
}
#undef LERP2
#undef LERP4

/* ---- changes16: sixteen entries a step, PCMPEQW against the entries shifted by one, the two compares packed to
 * bytes (PACKSSWB keeps 0 and -1) so that PMOVMSKB gives one bit per entry */
static void changes16_sse2(const uint16_t *v, int n, uint64_t *bits) {
    for (int i = 0; i < n; i += 64) {
        uint64_t w = 0;
        for (int j = 0; j < 64; j += 16) {
            const uint16_t *p = v + i + j;
            __m128i a = _mm_loadu_si128((const __m128i *)p), b = _mm_loadu_si128((const __m128i *)(p + 8));
            __m128i pa = i + j ? _mm_loadu_si128((const __m128i *)(p - 1)) : _mm_slli_si128(a, 2);   /* lane 0: below */
            __m128i pb = _mm_loadu_si128((const __m128i *)(p + 7));
            unsigned eq = (unsigned)_mm_movemask_epi8(_mm_packs_epi16(_mm_cmpeq_epi16(a, pa), _mm_cmpeq_epi16(b, pb)));
            w |= (uint64_t)(~eq & 0xFFFFu) << j;
        }
        bits[i / 64] = w | (i ? 0u : 1u);   /* entry 0 always starts a run */
    }
}

/* ---- read_states4 (SSSE3): the two nibbles of every byte split and interleaved back into entry order, and the
 * table read done by PSHUFB - once for the ids' low bytes, once for their high bytes. Two words (32 entries) a step. */
CPU_TARGET("ssse3")
static void read_states4_ssse3(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks) {
    uint8_t lo[16], hi[16];
    for (int v = 0; v < 16; v++) { lo[v] = (uint8_t)lut[v]; hi[v] = (uint8_t)(lut[v] >> 8); }
    __m128i tlo = _mm_loadu_si128((const __m128i *)lo), thi = _mm_loadu_si128((const __m128i *)hi);
    __m128i m = _mm_set1_epi8(15);
    for (int k = 0; k < 256; k += 2) {
        __m128i x = _mm_loadu_si128((const __m128i *)(words + k));
        __m128i a = _mm_and_si128(x, m), b = _mm_and_si128(_mm_srli_epi16(x, 4), m);
        __m128i e0 = _mm_unpacklo_epi8(a, b), e1 = _mm_unpackhi_epi8(a, b);   /* entries 0-15 and 16-31 */
        __m128i l0 = _mm_shuffle_epi8(tlo, e0), h0 = _mm_shuffle_epi8(thi, e0);
        __m128i l1 = _mm_shuffle_epi8(tlo, e1), h1 = _mm_shuffle_epi8(thi, e1);
        __m128i *o = (__m128i *)(blocks + k * 16);
        _mm_storeu_si128(o, _mm_unpacklo_epi8(l0, h0));
        _mm_storeu_si128(o + 1, _mm_unpackhi_epi8(l0, h0));
        _mm_storeu_si128(o + 2, _mm_unpacklo_epi8(l1, h1));
        _mm_storeu_si128(o + 3, _mm_unpackhi_epi8(l1, h1));
    }
}

/* ---- states_palette (SSE2). The search happens only where an entry differs from the one before it, so those
 * places are found eight at a time (PCMPEQW against the entries shifted by one) and the palette is searched eight
 * entries at a time; an index is written once per eight entries and once more per change. */
static int states_palette_sse2(const uint16_t *blocks, uint16_t *pal, uint8_t *idx) {
    int n = 0;
    uint8_t pv = 0;
    for (int i = 0; i < 4096; i += 8) {
        __m128i cur = _mm_loadu_si128((const __m128i *)(blocks + i));
        unsigned m;
        if (i) m = ~(unsigned)_mm_movemask_epi8(_mm_cmpeq_epi16(cur, _mm_loadu_si128((const __m128i *)(blocks + i - 1))));
        else m = ~(unsigned)_mm_movemask_epi8(_mm_cmpeq_epi16(cur, _mm_slli_si128(cur, 2))) | 1;   /* entry 0 */
        m &= 0x5555;   /* one bit per entry that differs from the one before it */
        _mm_storel_epi64((__m128i *)(idx + i), _mm_set1_epi8((char)pv));
        while (m) {
            int p = i + (sc_ctz(m) >> 1);
            m &= m - 1;
            __m128i key = _mm_set1_epi16((short)blocks[p]);
            int k = n;
            for (int c = 0; c < n; c += 8) {
                unsigned e = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi16(_mm_loadu_si128((const __m128i *)(pal + c)), key));
                int valid = n - c < 8 ? n - c : 8;
                e &= (1u << (2 * valid)) - 1;   /* the palette's own entries only, not what lies past its end */
                if (e) { k = c + (sc_ctz(e) >> 1); break; }
            }
            if (k == n) {
                if (n == 256) return -1;
                pal[n++] = blocks[p];
            }
            pv = (uint8_t)k;
            _mm_storel_epi64((__m128i *)(idx + p), _mm_set1_epi8((char)pv));   /* to p + 7: what follows overwrites */
        }
    }
    return n;
}

/* ---- pack_states4 (SSE2): 32 indices to two words, the odd entry of every byte pair shifted into the high nibble */
static void pack_states4_sse2(const uint8_t *idx, uint64_t *data) {
    __m128i lo = _mm_set1_epi16(0x0F), hi = _mm_set1_epi16(0xF0);
    for (int i = 0; i < 4096; i += 32) {
        __m128i a = _mm_loadu_si128((const __m128i *)(idx + i)), b = _mm_loadu_si128((const __m128i *)(idx + i + 16));
        a = _mm_or_si128(_mm_and_si128(a, lo), _mm_and_si128(_mm_srli_epi16(a, 4), hi));
        b = _mm_or_si128(_mm_and_si128(b, lo), _mm_and_si128(_mm_srli_epi16(b, 4), hi));
        _mm_storeu_si128((__m128i *)(data + i / 16), _mm_packus_epi16(a, b));
    }
}

/* ---- section_join (SSE2): sixteen entries a step, the Data and Add nibbles split and interleaved into entry
 * order, widened beside Blocks */
static void section_join_sse2(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out) {
    const __m128i z = _mm_setzero_si128(), m = _mm_set1_epi8(15);
    for (int k = 0; k < 4096; k += 16) {
        __m128i b = _mm_loadu_si128((const __m128i *)(blocks + k)), meta = z, hi = z;
        if (data) {
            __m128i d = _mm_loadl_epi64((const __m128i *)(data + k / 2));
            meta = _mm_unpacklo_epi8(_mm_and_si128(d, m), _mm_and_si128(_mm_srli_epi16(d, 4), m));
        }
        if (add) {
            __m128i a = _mm_loadl_epi64((const __m128i *)(add + k / 2));
            hi = _mm_unpacklo_epi8(_mm_and_si128(a, m), _mm_and_si128(_mm_srli_epi16(a, 4), m));
        }
        __m128i v0 = _mm_or_si128(_mm_or_si128(_mm_slli_epi16(_mm_unpacklo_epi8(b, z), 4), _mm_unpacklo_epi8(meta, z)),
                                  _mm_slli_epi16(_mm_unpacklo_epi8(hi, z), 12));
        __m128i v1 = _mm_or_si128(_mm_or_si128(_mm_slli_epi16(_mm_unpackhi_epi8(b, z), 4), _mm_unpackhi_epi8(meta, z)),
                                  _mm_slli_epi16(_mm_unpackhi_epi8(hi, z), 12));
        _mm_storeu_si128((__m128i *)(out + k), v0);
        _mm_storeu_si128((__m128i *)(out + k + 8), v1);
    }
}

/* 16 bytes, each under 16, to 8: the odd entry of every pair in the high nibble */
static __m128i nibbles_pack_sse2(__m128i x) {
    x = _mm_or_si128(_mm_and_si128(x, _mm_set1_epi16(0x0F)), _mm_and_si128(_mm_srli_epi16(x, 4), _mm_set1_epi16(0xF0)));
    return _mm_packus_epi16(x, _mm_setzero_si128());
}

/* ---- section_split (SSE2) */
static int section_split_sse2(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add) {
    const __m128i ff = _mm_set1_epi16(0xFF), f = _mm_set1_epi16(15);
    __m128i any = _mm_setzero_si128();
    for (int k = 0; k < 4096; k += 16) {
        __m128i v0 = _mm_loadu_si128((const __m128i *)(in + k)), v1 = _mm_loadu_si128((const __m128i *)(in + k + 8));
        _mm_storeu_si128((__m128i *)(blocks + k), _mm_packus_epi16(_mm_and_si128(_mm_srli_epi16(v0, 4), ff),
                                                                   _mm_and_si128(_mm_srli_epi16(v1, 4), ff)));
        _mm_storel_epi64((__m128i *)(data + k / 2), nibbles_pack_sse2(_mm_packus_epi16(_mm_and_si128(v0, f), _mm_and_si128(v1, f))));
        __m128i a = _mm_packus_epi16(_mm_srli_epi16(v0, 12), _mm_srli_epi16(v1, 12));
        any = _mm_or_si128(any, a);
        _mm_storel_epi64((__m128i *)(add + k / 2), nibbles_pack_sse2(a));
    }
    return _mm_movemask_epi8(_mm_cmpeq_epi8(any, _mm_setzero_si128())) != 0xFFFF;
}

/* ---- sky_layer (SSE2): one z row (sixteen columns) a step */
static int sky_layer_sse2(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4], uint8_t *nib, int lighting) {
    const __m128i zero = _mm_setzero_si128(), ones = _mm_set1_epi8(-1), one = _mm_set1_epi8(1), fifteen = _mm_set1_epi8(15);
    __m128i live = zero;
    for (int w = 0; w < 4; w++) newly[w] = 0;
    for (int z = 0; z < 16; z++) {
        __m128i o = _mm_loadu_si128((const __m128i *)(op + z * 16));
        __m128i fd = _mm_loadu_si128((const __m128i *)(found + z * 16));
        __m128i opaque = _mm_xor_si128(_mm_cmpeq_epi8(o, zero), ones);
        newly[z >> 2] |= (uint64_t)(unsigned)_mm_movemask_epi8(_mm_andnot_si128(fd, opaque)) << ((z & 3) * 16);
        fd = _mm_or_si128(fd, opaque);
        _mm_storeu_si128((__m128i *)(found + z * 16), fd);
        live = _mm_or_si128(live, _mm_xor_si128(fd, ones));
        if (!lighting) continue;
        /* if (op == 0 && light != 15) op = 1; light -= op (to 0 at most: a column stops at 0) */
        __m128i l = _mm_loadu_si128((const __m128i *)(light + z * 16));
        __m128i bump = _mm_andnot_si128(_mm_cmpeq_epi8(l, fifteen), _mm_and_si128(_mm_cmpeq_epi8(o, zero), one));
        l = _mm_subs_epu8(l, _mm_or_si128(o, bump));
        _mm_storeu_si128((__m128i *)(light + z * 16), l);
        __m128i lit = _mm_xor_si128(_mm_cmpeq_epi8(l, zero), ones);
        live = _mm_or_si128(live, lit);
        if (!nib || !_mm_movemask_epi8(lit)) continue;
        /* the row's sixteen nibbles: the new light where it is above 0, what was there elsewhere */
        uint8_t *row = nib + z * 8;
        __m128i old = _mm_loadl_epi64((const __m128i *)row);
        old = _mm_unpacklo_epi8(_mm_and_si128(old, fifteen), _mm_and_si128(_mm_srli_epi16(old, 4), fifteen));
        __m128i nv = _mm_or_si128(_mm_and_si128(lit, l), _mm_andnot_si128(lit, old));
        _mm_storel_epi64((__m128i *)row, nibbles_pack_sse2(nv));
    }
    return _mm_movemask_epi8(live) != 0;
}

/* ---- mix_s16 (SSE2): eight samples a step. NaN to 0 first (CMPORDPS), then the clamp, then CVTPS2DQ, which rounds
 * as MXCSR says - to nearest, ties to even, as lrintf does in the same default mode */
static void mix_s16_sse2(const float *acc, int16_t *out, int n) {
    const __m128 k = _mm_set1_ps(32767.0f), hi = _mm_set1_ps(32767.0f), lo = _mm_set1_ps(-32768.0f);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __m128 a = _mm_mul_ps(_mm_loadu_ps(acc + i), k), b = _mm_mul_ps(_mm_loadu_ps(acc + i + 4), k);
        a = _mm_and_ps(a, _mm_cmpord_ps(a, a));
        b = _mm_and_ps(b, _mm_cmpord_ps(b, b));
        a = _mm_max_ps(_mm_min_ps(a, hi), lo);
        b = _mm_max_ps(_mm_min_ps(b, hi), lo);
        _mm_storeu_si128((__m128i *)(out + i), _mm_packs_epi32(_mm_cvtps_epi32(a), _mm_cvtps_epi32(b)));
    }
    mix_s16_c(acc + i, out + i, n - i);
}

/* ---- nibble_rows (SSE2): a row's eight bytes split into low and high nibbles and interleaved back into order */
static void nibble_rows_sse2(const uint8_t *nib, int rows, uint8_t *out, int stride) {
    const __m128i m = _mm_set1_epi8(15);
    for (int r = 0; r < rows; r++) {
        __m128i d = _mm_loadl_epi64((const __m128i *)(nib + r * 8));
        _mm_storeu_si128((__m128i *)(out + (size_t)r * (size_t)stride),
                         _mm_unpacklo_epi8(_mm_and_si128(d, m), _mm_and_si128(_mm_srli_epi16(d, 4), m)));
    }
}
