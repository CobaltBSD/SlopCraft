/* simd_rvv.inc - the riscv64 versions of the vector kernels (simd.h), included by src/simd.c when SC_RVV.
 *
 * Written with the RVV 1.0 intrinsics (<riscv_vector.h>, the __riscv_ names) and vector-length agnostic: nothing
 * assumes a VLEN beyond the 128 bits the V extension guarantees. Each loop takes as many elements as one register
 * group holds (vsetvlmax), and passes that count, or what is left when that is fewer, as vl itself - every count
 * here is then a whole multiple of 8 (the arrays are 256 or 4096 long, the groups a power of two of at least 16),
 * which the mask stores and the nibble pairs rely on. Each function carries CPU_RVV_TARGET: on a build for rv64gc it
 * is compiled for V while the rest of the program is not, and cpu_features() calls it only where the kernel has
 * enabled V for the process (cpu.c); on a build for V as a whole it is empty.
 *
 * How the operations that have no single RVV instruction are done:
 *   - "where an entry differs from the one before it": vslide1up shifts the entries up by one and inserts the entry
 *     before the group (or anything unequal for entry 0), vmsne compares, and vsm stores the mask register as it is -
 *     mask bit i is bit i % 8 of byte i / 8, which on a little-endian machine is bit i of the uint64_t bitmap;
 *   - pairs of entries are handled as one element of twice the width (vreinterpret, which the spec defines as the
 *     same bytes - element 2i of a 16-bit view is the low half of element i of the 32-bit view), so that nibbles are
 *     interleaved or packed with shifts and a narrowing (vncvt / vnsrl) instead of a shuffle;
 *   - a table lookup is vrgather, from a 16-entry register group;
 *   - a per-element choice is vmerge under a mask.
 * Loads and stores use the element width of the array they touch, so nothing needs more alignment than its type
 * (a misaligned vector access may trap or be emulated slowly on real hardware).
 * Floating point: vfadd/vfsub/vfmul are one IEEE operation each in the dynamic rounding mode (frm, nearest at start-up
 * and never changed), never fused; vfcvt_x_f rounds in the same mode, as lrintf does. */
#include <riscv_vector.h>

static inline size_t rvv_min(size_t a, size_t b) { return a < b ? a : b; }

/* ---- noise_tail: VLMAX doubles a step (two register groups' worth of m2) */
CPU_RVV_TARGET static void noise_tail_rvv(double *arr, const double *l1, const double *l2, const double *l3,
                                          const double *l4, const double *fy, double fz, double inv, int n) {
    for (size_t k = 0, vl; k < (size_t)n; k += vl) {
        vl = __riscv_vsetvl_e64m2((size_t)n - k);
        vfloat64m2_t t = __riscv_vle64_v_f64m2(fy + k, vl);
        vfloat64m2_t a = __riscv_vle64_v_f64m2(l1 + k, vl), b = __riscv_vle64_v_f64m2(l2 + k, vl);
        vfloat64m2_t m1 = __riscv_vfadd_vv_f64m2(a, __riscv_vfmul_vv_f64m2(t, __riscv_vfsub_vv_f64m2(b, a, vl), vl), vl);
        vfloat64m2_t c = __riscv_vle64_v_f64m2(l3 + k, vl), d = __riscv_vle64_v_f64m2(l4 + k, vl);
        vfloat64m2_t m2 = __riscv_vfadd_vv_f64m2(c, __riscv_vfmul_vv_f64m2(t, __riscv_vfsub_vv_f64m2(d, c, vl), vl), vl);
        /* lerp(fz, m1, m2): fz * (m2 - m1), the scalar on the right (multiplication commutes exactly in IEEE) */
        vfloat64m2_t v = __riscv_vfadd_vv_f64m2(m1, __riscv_vfmul_vf_f64m2(__riscv_vfsub_vv_f64m2(m2, m1, vl), fz, vl), vl);
        vfloat64m2_t s = __riscv_vfadd_vv_f64m2(__riscv_vle64_v_f64m2(arr + k, vl), __riscv_vfmul_vf_f64m2(v, inv, vl), vl);
        __riscv_vse64_v_f64m2(arr + k, s, vl);
    }
}

/* ---- changes16: VLMAX entries a step (e16m8: at least 64), compared with the same entries slid up by one */
CPU_RVV_TARGET static void changes16_rvv(const uint16_t *v, int n, uint64_t *bits) {
    uint8_t *out = (uint8_t *)bits;
    size_t vlmax = __riscv_vsetvlmax_e16m8();
    for (size_t i = 0, vl; i < (size_t)n; i += vl) {
        vl = rvv_min((size_t)n - i, vlmax);
        vuint16m8_t cur = __riscv_vle16_v_u16m8(v + i, vl);
        uint16_t before = i ? v[i - 1] : (uint16_t)~v[0];   /* entry 0 always differs */
        vuint16m8_t prev = __riscv_vslide1up_vx_u16m8(cur, before, vl);
        __riscv_vsm_v_b2(out + i / 8, __riscv_vmsne_vv_u16m8_b2(cur, prev, vl), vl);
    }
}

/* ---- read_states4: VLMAX bytes (two entries each) a step. The nibbles zero-extended to 16-bit indices, both looked
 * up in the 16 ids (vrgather), and each pair stored as one 32-bit element, the first entry in the low half - which,
 * stored as 16-bit elements, is the two ids in entry order */
CPU_RVV_TARGET static void read_states4_rvv(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks) {
    const uint8_t *src = (const uint8_t *)words;
    vuint16m2_t tab = __riscv_vle16_v_u16m2(lut, 16);   /* an m2 group holds at least 16 */
    size_t vlmax = __riscv_vsetvlmax_e8m1();
    for (size_t i = 0, vl; i < 2048; i += vl) {
        vl = rvv_min(2048 - i, vlmax);
        vuint8m1_t x = __riscv_vle8_v_u8m1(src + i, vl);
        vuint16m2_t a = __riscv_vzext_vf2_u16m2(__riscv_vand_vx_u8m1(x, 15, vl), vl);
        vuint16m2_t b = __riscv_vzext_vf2_u16m2(__riscv_vsrl_vx_u8m1(x, 4, vl), vl);
        vuint32m4_t ida = __riscv_vzext_vf2_u32m4(__riscv_vrgather_vv_u16m2(tab, a, vl), vl);
        vuint32m4_t idb = __riscv_vzext_vf2_u32m4(__riscv_vrgather_vv_u16m2(tab, b, vl), vl);
        vuint32m4_t pair = __riscv_vor_vv_u32m4(ida, __riscv_vsll_vx_u32m4(idb, 16, vl), vl);
        __riscv_vse16_v_u16m4(blocks + 2 * i, __riscv_vreinterpret_v_u32m4_u16m4(pair), 2 * vl);
    }
}

/* ---- states_palette: the runs from changes16_rvv; the palette searched VLMAX entries a step (vmseq + vfirst) */
CPU_RVV_TARGET static int find16_rvv(const uint16_t *pal, int n, uint16_t key) {
    for (size_t c = 0, vl; c < (size_t)n; c += vl) {
        vl = __riscv_vsetvl_e16m4((size_t)n - c);
        long f = __riscv_vfirst_m_b4(__riscv_vmseq_vx_u16m4_b4(__riscv_vle16_v_u16m4(pal + c, vl), key, vl), vl);
        if (f >= 0) return (int)c + (int)f;
    }
    return n;
}

CPU_RVV_TARGET static int states_palette_rvv(const uint16_t *blocks, uint16_t *pal, uint8_t *idx) {
    uint64_t ch[64];
    changes16_rvv(blocks, 4096, ch);
    return palette_from_changes(blocks, ch, pal, idx, find16_rvv);
}

/* ---- pack_states4: each pair of indices read as one 16-bit element (low byte first), packed into its low byte as
 * lo | hi << 4, and narrowed */
CPU_RVV_TARGET static void pack_states4_rvv(const uint8_t *idx, uint64_t *data) {
    uint8_t *out = (uint8_t *)data;
    size_t vlmax = __riscv_vsetvlmax_e16m2();
    for (size_t i = 0, vl; i < 2048; i += vl) {   /* i: output bytes, two entries each */
        vl = rvv_min(2048 - i, vlmax);
        vuint16m2_t w = __riscv_vreinterpret_v_u8m2_u16m2(__riscv_vle8_v_u8m2(idx + 2 * i, 2 * vl));
        w = __riscv_vor_vv_u16m2(__riscv_vand_vx_u16m2(w, 0x0F, vl),
                                 __riscv_vand_vx_u16m2(__riscv_vsrl_vx_u16m2(w, 4, vl), 0xF0, vl), vl);
        __riscv_vse8_v_u8m1(out + i, __riscv_vncvt_x_x_w_u8m1(w, vl), vl);
    }
}

/* vl / 2 bytes of nibbles to vl bytes, low nibble first: each byte widened to 16 bits as lo | hi << 8 */
CPU_RVV_TARGET static inline vuint8m1_t nibbles_rvv(const uint8_t *p, size_t vl) {
    size_t h = vl / 2;
    vuint16m1_t w = __riscv_vzext_vf2_u16m1(__riscv_vle8_v_u8mf2(p, h), h);
    w = __riscv_vor_vv_u16m1(__riscv_vand_vx_u16m1(w, 15, h), __riscv_vsll_vx_u16m1(__riscv_vsrl_vx_u16m1(w, 4, h), 8, h), h);
    return __riscv_vreinterpret_v_u16m1_u8m1(w);
}

/* vl bytes, each under 16, to vl / 2: the odd entry of every pair in the high nibble */
CPU_RVV_TARGET static inline vuint8mf2_t nibbles_pack_rvv(vuint8m1_t x, size_t vl) {
    size_t h = vl / 2;
    vuint16m1_t w = __riscv_vreinterpret_v_u8m1_u16m1(x);
    w = __riscv_vor_vv_u16m1(__riscv_vand_vx_u16m1(w, 0x0F, h), __riscv_vand_vx_u16m1(__riscv_vsrl_vx_u16m1(w, 4, h), 0xF0, h), h);
    return __riscv_vncvt_x_x_w_u8mf2(w, h);
}

/* ---- section_join: VLMAX entries (e8m1) a step, widened to 16 bits */
CPU_RVV_TARGET static void section_join_rvv(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out) {
    size_t vlmax = __riscv_vsetvlmax_e8m1();
    for (size_t k = 0, vl; k < 4096; k += vl) {
        vl = rvv_min(4096 - k, vlmax);
        vuint16m2_t v = __riscv_vsll_vx_u16m2(__riscv_vzext_vf2_u16m2(__riscv_vle8_v_u8m1(blocks + k, vl), vl), 4, vl);
        if (data) v = __riscv_vor_vv_u16m2(v, __riscv_vzext_vf2_u16m2(nibbles_rvv(data + k / 2, vl), vl), vl);
        if (add) {
            vuint16m2_t a = __riscv_vzext_vf2_u16m2(nibbles_rvv(add + k / 2, vl), vl);
            v = __riscv_vor_vv_u16m2(v, __riscv_vsll_vx_u16m2(a, 12, vl), vl);
        }
        __riscv_vse16_v_u16m2(out + k, v, vl);
    }
}

/* ---- section_split: vnsrl narrows (in >> 4) and (in >> 12) to bytes, keeping the low eight bits as the C does */
CPU_RVV_TARGET static int section_split_rvv(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add) {
    size_t vlmax = __riscv_vsetvlmax_e16m2();
    int any = 0;
    for (size_t k = 0, vl; k < 4096; k += vl) {
        vl = rvv_min(4096 - k, vlmax);
        vuint16m2_t v = __riscv_vle16_v_u16m2(in + k, vl);
        __riscv_vse8_v_u8m1(blocks + k, __riscv_vnsrl_wx_u8m1(v, 4, vl), vl);
        vuint8m1_t meta = __riscv_vncvt_x_x_w_u8m1(__riscv_vand_vx_u16m2(v, 15, vl), vl);
        __riscv_vse8_v_u8mf2(data + k / 2, nibbles_pack_rvv(meta, vl), vl / 2);
        vuint8m1_t a = __riscv_vnsrl_wx_u8m1(v, 12, vl);
        any |= __riscv_vfirst_m_b8(__riscv_vmsne_vx_u8m1_b8(a, 0, vl), vl) >= 0;
        __riscv_vse8_v_u8mf2(add + k / 2, nibbles_pack_rvv(a, vl), vl / 2);
    }
    return any;
}

/* ---- sky_layer: VLMAX columns (e8m1) a step; "newly found" goes out through vsm like changes16's bits */
CPU_RVV_TARGET static int sky_layer_rvv(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4],
                                        uint8_t *nib, int lighting) {
    uint8_t *nb = (uint8_t *)newly;
    size_t vlmax = __riscv_vsetvlmax_e8m1();
    int live = 0;
    for (size_t i = 0, vl; i < 256; i += vl) {
        vl = rvv_min(256 - i, vlmax);
        vuint8m1_t o = __riscv_vle8_v_u8m1(op + i, vl), fd = __riscv_vle8_v_u8m1(found + i, vl);
        vbool8_t opaque = __riscv_vmsne_vx_u8m1_b8(o, 0, vl);
        __riscv_vsm_v_b8(nb + i / 8, __riscv_vmandn_mm_b8(opaque, __riscv_vmsne_vx_u8m1_b8(fd, 0, vl), vl), vl);
        fd = __riscv_vmerge_vxm_u8m1(fd, 0xFF, opaque, vl);                  /* found |= 0xFF where opaque */
        __riscv_vse8_v_u8m1(found + i, fd, vl);
        live |= __riscv_vfirst_m_b8(__riscv_vmseq_vx_u8m1_b8(fd, 0, vl), vl) >= 0;
        if (!lighting) continue;
        vuint8m1_t l = __riscv_vle8_v_u8m1(light + i, vl);
        /* if (op == 0 && light != 15) op = 1 - where that holds op is 0, so the 1 can be merged in - then light -= op,
         * saturating at 0 (vssubu) */
        vbool8_t bump = __riscv_vmandn_mm_b8(__riscv_vmseq_vx_u8m1_b8(o, 0, vl), __riscv_vmseq_vx_u8m1_b8(l, 15, vl), vl);
        l = __riscv_vssubu_vv_u8m1(l, __riscv_vmerge_vxm_u8m1(o, 1, bump, vl), vl);
        __riscv_vse8_v_u8m1(light + i, l, vl);
        vbool8_t lit = __riscv_vmsne_vx_u8m1_b8(l, 0, vl);
        if (__riscv_vfirst_m_b8(lit, vl) < 0) continue;
        live = 1;
        if (!nib) continue;
        vuint8m1_t nv = __riscv_vmerge_vvm_u8m1(nibbles_rvv(nib + i / 2, vl), l, lit, vl);   /* new where lit */
        __riscv_vse8_v_u8mf2(nib + i / 2, nibbles_pack_rvv(nv, vl), vl / 2);
    }
    return live;
}

/* ---- mix_s16: VLMAX samples (e32m2) a step. NaN to 0 (vmfne of a value with itself is true only for NaN), the
 * clamp, vfcvt_x_f (the dynamic rounding mode: nearest, ties to even, as lrintf), and a narrowing to 16 bits (the
 * values are in range already) */
CPU_RVV_TARGET static void mix_s16_rvv(const float *acc, int16_t *out, int n) {
    for (size_t i = 0, vl; i < (size_t)n; i += vl) {
        vl = __riscv_vsetvl_e32m2((size_t)n - i);
        vfloat32m2_t s = __riscv_vfmul_vf_f32m2(__riscv_vle32_v_f32m2(acc + i, vl), 32767.0f, vl);
        s = __riscv_vfmerge_vfm_f32m2(s, 0.0f, __riscv_vmfne_vv_f32m2_b16(s, s, vl), vl);
        s = __riscv_vfmax_vf_f32m2(__riscv_vfmin_vf_f32m2(s, 32767.0f, vl), -32768.0f, vl);
        __riscv_vse16_v_i16m1(out + i, __riscv_vncvt_x_x_w_i16m1(__riscv_vfcvt_x_f_v_i32m2(s, vl), vl), vl);
    }
}

/* ---- nibble_rows: a row at a time, its eight bytes widened to sixteen by nibbles_rvv (VLEN >= 128 holds them) */
CPU_RVV_TARGET static void nibble_rows_rvv(const uint8_t *nib, int rows, uint8_t *out, int stride) {
    for (int r = 0; r < rows; r++)
        __riscv_vse8_v_u8m1(out + (size_t)r * (size_t)stride, nibbles_rvv(nib + r * 8, 16), 16);
}
