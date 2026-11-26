/* simd_neon.inc - the arm64 versions of the vector kernels (simd.h), included by src/simd.c when SC_NEON.
 *
 * Advanced SIMD is part of AArch64, so nothing here needs an attribute or a run-time check: every arm64 CPU runs it.
 * The registers are 128 bits like SSE's, and each kernel follows its SSE2 twin in simd_x86.inc step for step where
 * the instruction sets agree. Where they do not:
 *   - NEON has no PMOVMSKB. A compare gives 0x00/0xFF lanes; neon_bits16 turns sixteen of those into sixteen bits
 *     (AND with each lane's bit weight, then ADDV across each half: the weights of a half sum to at most 255), and
 *     where one bit per lane is not needed a narrowed compare is read as a uint64_t, a byte per lane;
 *   - TBL (vqtbl1q_u8) is PSHUFB for indices under 16, and the de-/interleaving loads and stores (LD2/ST2) replace
 *     the unpack-and-pack sequences;
 *   - the float to int conversion is FCVTNS (vcvtnq_s32_f32): nearest, ties to even, whatever FPCR says - the same
 *     as lrintf in the default rounding mode, which is the only one the client ever runs in.
 * Floating point: vaddq/vsubq/vmulq_f64 are one IEEE operation each; with -ffp-contract=off (and the pragma in
 * simd.c) no compiler fuses them into FMLA. */
#include <arm_neon.h>

/* ---- noise_tail: two doubles a step, as the SSE2 version */
static void noise_tail_neon(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                            const double *fy, double fz, double inv, int n) {
    const float64x2_t vfz = vdupq_n_f64(fz), vinv = vdupq_n_f64(inv);
    int k = 0;
    for (; k + 2 <= n; k += 2) {
        float64x2_t t = vld1q_f64(fy + k);
        float64x2_t a = vld1q_f64(l1 + k), b = vld1q_f64(l2 + k);
        float64x2_t m1 = vaddq_f64(a, vmulq_f64(t, vsubq_f64(b, a)));          /* lerp(t, l1, l2) */
        float64x2_t c = vld1q_f64(l3 + k), d = vld1q_f64(l4 + k);
        float64x2_t m2 = vaddq_f64(c, vmulq_f64(t, vsubq_f64(d, c)));          /* lerp(t, l3, l4) */
        float64x2_t v = vaddq_f64(m1, vmulq_f64(vfz, vsubq_f64(m2, m1)));      /* lerp(fz, m1, m2) */
        vst1q_f64(arr + k, vaddq_f64(vld1q_f64(arr + k), vmulq_f64(v, vinv)));
    }
    noise_tail_c(arr + k, l1 + k, l2 + k, l3 + k, l4 + k, fy + k, fz, inv, n - k);
}

/* Sixteen 0x00/0xFF lanes to sixteen bits, lane i to bit i */
static inline unsigned neon_bits16(uint8x16_t m) {
    static const uint8_t weight[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    uint8x16_t b = vandq_u8(m, vld1q_u8(weight));
    return (unsigned)vaddv_u8(vget_low_u8(b)) | (unsigned)vaddv_u8(vget_high_u8(b)) << 8;
}

/* ---- changes16: sixteen entries a step; the two compares (eight 16-bit lanes each) narrowed to sixteen bytes */
static void changes16_neon(const uint16_t *v, int n, uint64_t *bits) {
    for (int i = 0; i < n; i += 64) {
        uint64_t w = 0;
        for (int j = 0; j < 64; j += 16) {
            const uint16_t *p = v + i + j;
            uint16x8_t a = vld1q_u16(p), b = vld1q_u16(p + 8);
            uint16x8_t pa = i + j ? vld1q_u16(p - 1) : vextq_u16(a, a, 7);   /* entries -1..6; lane 0 is set below */
            uint16x8_t pb = vld1q_u16(p + 7);
            uint8x16_t eq = vcombine_u8(vmovn_u16(vceqq_u16(a, pa)), vmovn_u16(vceqq_u16(b, pb)));
            w |= (uint64_t)neon_bits16(vmvnq_u8(eq)) << j;
        }
        bits[i / 64] = w | (i ? 0u : 1u);   /* entry 0 always starts a run */
    }
}

/* ---- read_states4: the SSSE3 version's steps, with TBL for PSHUFB and the low and high bytes of the ids stored
 * interleaved by ST2 (byte 2e is id e's low byte, 2e + 1 its high one: little-endian uint16_t) */
static void read_states4_neon(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks) {
    uint8_t lo[16], hi[16];
    for (int v = 0; v < 16; v++) { lo[v] = (uint8_t)lut[v]; hi[v] = (uint8_t)(lut[v] >> 8); }
    const uint8x16_t tlo = vld1q_u8(lo), thi = vld1q_u8(hi), m = vdupq_n_u8(15);
    for (int k = 0; k < 256; k += 2) {
        uint8x16_t x = vld1q_u8((const uint8_t *)(words + k));             /* 32 entries, two a byte, low nibble first */
        uint8x16_t a = vandq_u8(x, m), b = vshrq_n_u8(x, 4);
        uint8x16_t e0 = vzip1q_u8(a, b), e1 = vzip2q_u8(a, b);            /* entries 0-15 and 16-31 */
        uint8x16x2_t o0, o1;
        o0.val[0] = vqtbl1q_u8(tlo, e0); o0.val[1] = vqtbl1q_u8(thi, e0);
        o1.val[0] = vqtbl1q_u8(tlo, e1); o1.val[1] = vqtbl1q_u8(thi, e1);
        vst2q_u8((uint8_t *)(blocks + k * 16), o0);
        vst2q_u8((uint8_t *)(blocks + k * 16 + 16), o1);
    }
}

/* ---- states_palette: the runs from changes16_neon, and the palette searched eight entries a step */
static int find16_neon(const uint16_t *pal, int n, uint16_t key) {
    const uint16x8_t k = vdupq_n_u16(key);
    for (int c = 0; c < n; c += 8) {
        /* a byte per palette entry, 0xFF where it is the key (pal has room past n: see simd.h) */
        uint64_t e = vget_lane_u64(vreinterpret_u64_u8(vmovn_u16(vceqq_u16(vld1q_u16(pal + c), k))), 0);
        if (n - c < 8) e &= (1ull << (8 * (n - c))) - 1;   /* the palette's own entries only */
        if (e) return c + (sc_ctzll(e) >> 3);
    }
    return n;
}

static int states_palette_neon(const uint16_t *blocks, uint16_t *pal, uint8_t *idx) {
    uint64_t ch[64];
    changes16_neon(blocks, 4096, ch);
    return palette_from_changes(blocks, ch, pal, idx, find16_neon);
}

/* ---- pack_states4: LD2 splits even and odd entries; each output byte is even | odd << 4. 32 entries a step */
static void pack_states4_neon(const uint8_t *idx, uint64_t *data) {
    const uint8x16_t m = vdupq_n_u8(15);
    for (int i = 0; i < 4096; i += 32) {
        uint8x16x2_t p = vld2q_u8(idx + i);
        vst1q_u8((uint8_t *)(data + i / 16), vorrq_u8(vandq_u8(p.val[0], m), vshlq_n_u8(p.val[1], 4)));
    }
}

/* Eight bytes of nibbles to sixteen bytes, low nibble first */
static inline uint8x16_t nibbles_neon(const uint8_t *p) {
    uint8x8_t d = vld1_u8(p);
    uint8x8x2_t z = vzip_u8(vand_u8(d, vdup_n_u8(15)), vshr_n_u8(d, 4));
    return vcombine_u8(z.val[0], z.val[1]);
}

/* Sixteen bytes, each under 16, to eight: the odd entry of every pair in the high nibble (as nibbles_pack_sse2:
 * the pair read as one little-endian 16-bit lane) */
static inline uint8x8_t nibbles_pack_neon(uint8x16_t x) {
    uint16x8_t w = vreinterpretq_u16_u8(x);
    w = vorrq_u16(vandq_u16(w, vdupq_n_u16(0x0F)), vandq_u16(vshrq_n_u16(w, 4), vdupq_n_u16(0xF0)));
    return vmovn_u16(w);
}

/* ---- section_join: sixteen entries a step, widened by USHLL (blocks << 4) and UXTL */
static void section_join_neon(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out) {
    for (int k = 0; k < 4096; k += 16) {
        uint8x16_t b = vld1q_u8(blocks + k);
        uint8x16_t meta = data ? nibbles_neon(data + k / 2) : vdupq_n_u8(0);
        uint8x16_t hi = add ? nibbles_neon(add + k / 2) : vdupq_n_u8(0);
        uint16x8_t v0 = vorrq_u16(vorrq_u16(vshll_n_u8(vget_low_u8(b), 4), vmovl_u8(vget_low_u8(meta))),
                                  vshlq_n_u16(vmovl_u8(vget_low_u8(hi)), 12));
        uint16x8_t v1 = vorrq_u16(vorrq_u16(vshll_n_u8(vget_high_u8(b), 4), vmovl_u8(vget_high_u8(meta))),
                                  vshlq_n_u16(vmovl_u8(vget_high_u8(hi)), 12));
        vst1q_u16(out + k, v0);
        vst1q_u16(out + k + 8, v1);
    }
}

/* ---- section_split: SHRN narrows (in >> 4) to bytes, keeping the low eight bits as the C does; in >> 12 is under 16 */
static int section_split_neon(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add) {
    const uint16x8_t f = vdupq_n_u16(15);
    uint8x16_t any = vdupq_n_u8(0);
    for (int k = 0; k < 4096; k += 16) {
        uint16x8_t v0 = vld1q_u16(in + k), v1 = vld1q_u16(in + k + 8);
        vst1q_u8(blocks + k, vcombine_u8(vshrn_n_u16(v0, 4), vshrn_n_u16(v1, 4)));
        vst1_u8(data + k / 2, nibbles_pack_neon(vcombine_u8(vmovn_u16(vandq_u16(v0, f)), vmovn_u16(vandq_u16(v1, f)))));
        uint8x16_t a = vcombine_u8(vmovn_u16(vshrq_n_u16(v0, 12)), vmovn_u16(vshrq_n_u16(v1, 12)));
        any = vorrq_u8(any, a);
        vst1_u8(add + k / 2, nibbles_pack_neon(a));
    }
    return vmaxvq_u8(any) != 0;
}

/* ---- sky_layer: one z row (sixteen columns) a step, as the SSE2 version; BSL picks new light or old nibble */
static int sky_layer_neon(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4], uint8_t *nib, int lighting) {
    const uint8x16_t one = vdupq_n_u8(1), fifteen = vdupq_n_u8(15);
    uint8x16_t live = vdupq_n_u8(0);
    for (int w = 0; w < 4; w++) newly[w] = 0;
    for (int z = 0; z < 16; z++) {
        uint8x16_t o = vld1q_u8(op + z * 16), fd = vld1q_u8(found + z * 16);
        uint8x16_t opaque = vtstq_u8(o, o);                                   /* 0xFF where op != 0 */
        newly[z >> 2] |= (uint64_t)neon_bits16(vbicq_u8(opaque, fd)) << ((z & 3) * 16);
        fd = vorrq_u8(fd, opaque);
        vst1q_u8(found + z * 16, fd);
        live = vorrq_u8(live, vmvnq_u8(fd));
        if (!lighting) continue;
        uint8x16_t l = vld1q_u8(light + z * 16);
        /* if (op == 0 && light != 15) op = 1; light -= op, saturating at 0 (UQSUB) */
        uint8x16_t bump = vandq_u8(vbicq_u8(vceqq_u8(o, vdupq_n_u8(0)), vceqq_u8(l, fifteen)), one);
        l = vqsubq_u8(l, vorrq_u8(o, bump));
        vst1q_u8(light + z * 16, l);
        uint8x16_t lit = vtstq_u8(l, l);
        live = vorrq_u8(live, lit);
        if (!nib || !vmaxvq_u8(lit)) continue;
        uint8_t *row = nib + z * 8;
        vst1_u8(row, nibbles_pack_neon(vbslq_u8(lit, l, nibbles_neon(row))));
    }
    return vmaxvq_u8(live) != 0;
}

/* ---- mix_s16: eight samples a step. NaN to 0 (a NaN is the one value not equal to itself), the clamp, FCVTNS
 * (nearest, ties to even), and SQXTN to 16 bits (the values are in range already) */
static void mix_s16_neon(const float *acc, int16_t *out, int n) {
    const float32x4_t k = vdupq_n_f32(32767.0f), hi = vdupq_n_f32(32767.0f), lo = vdupq_n_f32(-32768.0f);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        float32x4_t a = vmulq_f32(vld1q_f32(acc + i), k), b = vmulq_f32(vld1q_f32(acc + i + 4), k);
        a = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a), vceqq_f32(a, a)));
        b = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(b), vceqq_f32(b, b)));
        a = vmaxq_f32(vminq_f32(a, hi), lo);
        b = vmaxq_f32(vminq_f32(b, hi), lo);
        vst1q_s16(out + i, vcombine_s16(vqmovn_s32(vcvtnq_s32_f32(a)), vqmovn_s32(vcvtnq_s32_f32(b))));
    }
    mix_s16_c(acc + i, out + i, n - i);
}

/* ---- nibble_rows: the low and high nibbles of a row's eight bytes, interleaved by ZIP1/ZIP2 */
static void nibble_rows_neon(const uint8_t *nib, int rows, uint8_t *out, int stride) {
    const uint8x8_t m = vdup_n_u8(15);
    for (int r = 0; r < rows; r++) {
        uint8x8_t d = vld1_u8(nib + r * 8);
        uint8x8x2_t z = vzip_u8(vand_u8(d, m), vshr_n_u8(d, 4));
        vst1q_u8(out + (size_t)r * (size_t)stride, vcombine_u8(z.val[0], z.val[1]));
    }
}
