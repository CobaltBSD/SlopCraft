/* riscv_vector.h - a portable C model of the RVV 1.0 intrinsics src/simd_rvv.inc and src/gl_soft.c use, for running
 * those paths on the x86_64 build machine (tests/test_simd.c, tests/test_gl_soft.c, built with -DSC_SIMD_EMUL_RVV
 * and -Itests/simd_emul; tests/run.sh does it, once per vector length). Written from the RISC-V "V" specification
 * and the RVV intrinsics specification, element by element, and only for the intrinsics used. It proves that the
 * kernels' logic gives the portable C's results when each intrinsic does what the specification says; that the
 * code compiles for riscv64 is tools/unixcheck/archcheck.sh's part.
 *
 * SC_EMUL_VLEN (bits, default 128) is the vector length modelled: the code is meant to be correct for every VLEN
 * from 128 up, so the tests run it at 128, 256 and 1024. Two things the specification leaves to the implementation
 * are modelled at their least convenient, so that code relying on them fails here:
 *   - tail elements (past vl) of every result, and the tail bits of every mask, are all ones - which "tail
 *     agnostic" allows - rather than left as they were;
 *   - vsetvl with VLMAX < AVL < 2 * VLMAX returns ceil(AVL / 2), the smallest vl the specification allows there,
 *     rather than VLMAX.
 * Every vector type is the same union of one register group's bytes (up to LMUL 8), and every mask type one byte per
 * element: the type checking proper is archcheck.sh's, against the compiler's real types. Floating point is done in
 * C on the build machine's SSE2, IEEE in round-to-nearest-even with no contraction, as RVV does in frm = RNE. */
#ifndef SC_EMUL_RISCV_VECTOR_H
#define SC_EMUL_RISCV_VECTOR_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#ifndef SC_EMUL_VLEN
#define SC_EMUL_VLEN 128
#endif
#define EMUL_VB (SC_EMUL_VLEN / 8)   /* bytes in one vector register */

typedef union {
    uint8_t u8[EMUL_VB * 8];
    uint16_t u16[EMUL_VB * 4];
    uint32_t u32[EMUL_VB * 2];
    uint64_t u64[EMUL_VB];
    int16_t i16[EMUL_VB * 4];
    int32_t i32[EMUL_VB * 2];
    float f32[EMUL_VB * 2];
    double f64[EMUL_VB];
} emul_vreg;
typedef struct { uint8_t m[SC_EMUL_VLEN]; } emul_vmask;   /* element i's bit, 0 or 1 */

typedef emul_vreg vuint8mf4_t, vuint8mf2_t, vuint8m1_t, vuint8m2_t, vuint16mf2_t, vuint16m1_t, vuint16m2_t, vuint16m4_t,
    vuint16m8_t, vuint32m1_t, vuint32m4_t, vint16m1_t, vint32m1_t, vint32m2_t, vfloat32m1_t, vfloat32m2_t,
    vfloat64m2_t;
typedef emul_vmask vbool2_t, vbool4_t, vbool8_t, vbool16_t, vbool32_t;

/* VLMAX for an element width (bits) and LMUL * 8 (mf4 = 2, mf2 = 4, m1 = 8, m2 = 16, ...) */
#define EMUL_VLMAX(sew, lmul8) ((size_t)SC_EMUL_VLEN * (lmul8) / 8 / (sew))

static inline size_t emul_vsetvl(size_t avl, size_t vlmax) {
    if (avl <= vlmax) return avl;
    if (avl < 2 * vlmax) return (avl + 1) / 2;
    return vlmax;
}
static inline emul_vreg emul_tail(void) { emul_vreg r; memset(&r, 0xFF, sizeof r); return r; }
static inline emul_vmask emul_mtail(void) { emul_vmask m; memset(&m, 1, sizeof m); return m; }

/* ---- configuration */
#define __riscv_vsetvl_e16m4(avl) emul_vsetvl((avl), EMUL_VLMAX(16, 32))
#define __riscv_vsetvl_e32m2(avl) emul_vsetvl((avl), EMUL_VLMAX(32, 16))
#define __riscv_vsetvl_e64m2(avl) emul_vsetvl((avl), EMUL_VLMAX(64, 16))
#define __riscv_vsetvlmax_e8m1() EMUL_VLMAX(8, 8)
#define __riscv_vsetvlmax_e16m2() EMUL_VLMAX(16, 16)
#define __riscv_vsetvlmax_e16m8() EMUL_VLMAX(16, 64)

/* ---- unit-stride loads and stores: exactly vl elements */
#define EMUL_LOAD(name, T, f) static inline emul_vreg name(const T *p, size_t vl) { \
        emul_vreg r = emul_tail(); for (size_t i = 0; i < vl; i++) r.f[i] = p[i]; return r; }
#define EMUL_STORE(name, T, f) static inline void name(T *p, emul_vreg v, size_t vl) { \
        for (size_t i = 0; i < vl; i++) p[i] = v.f[i]; }
EMUL_LOAD(__riscv_vle8_v_u8mf4, uint8_t, u8)
EMUL_LOAD(__riscv_vle8_v_u8mf2, uint8_t, u8)
EMUL_LOAD(__riscv_vle8_v_u8m1, uint8_t, u8)
EMUL_LOAD(__riscv_vle8_v_u8m2, uint8_t, u8)
EMUL_LOAD(__riscv_vle16_v_u16m2, uint16_t, u16)
EMUL_LOAD(__riscv_vle16_v_u16m4, uint16_t, u16)
EMUL_LOAD(__riscv_vle16_v_u16m8, uint16_t, u16)
EMUL_LOAD(__riscv_vle32_v_f32m1, float, f32)
EMUL_LOAD(__riscv_vle32_v_u32m1, uint32_t, u32)
EMUL_LOAD(__riscv_vle32_v_f32m2, float, f32)
EMUL_LOAD(__riscv_vle64_v_f64m2, double, f64)
EMUL_STORE(__riscv_vse8_v_u8mf4, uint8_t, u8)
EMUL_STORE(__riscv_vse8_v_u8mf2, uint8_t, u8)
EMUL_STORE(__riscv_vse8_v_u8m1, uint8_t, u8)
EMUL_STORE(__riscv_vse16_v_u16m2, uint16_t, u16)
EMUL_STORE(__riscv_vse16_v_u16m4, uint16_t, u16)
EMUL_STORE(__riscv_vse16_v_i16m1, int16_t, i16)
EMUL_STORE(__riscv_vse32_v_f32m1, float, f32)
EMUL_STORE(__riscv_vse64_v_f64m2, double, f64)

/* vsm: the mask's bits packed eight to a byte, element i at bit i % 8 of byte i / 8; ceil(vl / 8) bytes, so the
 * tail bits of the last byte are stored too */
#define EMUL_VSM(name) static inline void name(uint8_t *p, emul_vmask m, size_t vl) { \
        for (size_t b = 0; b < (vl + 7) / 8; b++) { uint8_t x = 0; \
            for (int k = 0; k < 8; k++) x |= (uint8_t)(m.m[b * 8 + k] << k); p[b] = x; } }
EMUL_VSM(__riscv_vsm_v_b2)
EMUL_VSM(__riscv_vsm_v_b8)
EMUL_VSM(__riscv_vsm_v_b32)

/* ---- integer operations, vector-vector and vector-scalar */
#define EMUL_VV(name, f, expr) static inline emul_vreg name(emul_vreg a, emul_vreg b, size_t vl) { \
        emul_vreg r = emul_tail(); for (size_t i = 0; i < vl; i++) r.f[i] = (expr); return r; }
#define EMUL_VX(name, f, T, expr) static inline emul_vreg name(emul_vreg a, T x, size_t vl) { \
        emul_vreg r = emul_tail(); for (size_t i = 0; i < vl; i++) r.f[i] = (expr); return r; }
EMUL_VX(__riscv_vand_vx_u8m1, u8, uint8_t, a.u8[i] & x)
EMUL_VX(__riscv_vand_vx_u16m1, u16, uint16_t, a.u16[i] & x)
EMUL_VX(__riscv_vand_vx_u16m2, u16, uint16_t, a.u16[i] & x)
EMUL_VX(__riscv_vand_vx_u32m1, u32, uint32_t, a.u32[i] & x)
EMUL_VV(__riscv_vor_vv_u16m1, u16, a.u16[i] | b.u16[i])
EMUL_VV(__riscv_vor_vv_u16m2, u16, a.u16[i] | b.u16[i])
EMUL_VV(__riscv_vor_vv_u32m4, u32, a.u32[i] | b.u32[i])
/* shifts use the low log2(SEW) bits of the amount */
EMUL_VX(__riscv_vsrl_vx_u8m1, u8, size_t, (uint8_t)(a.u8[i] >> (x & 7)))
EMUL_VX(__riscv_vsrl_vx_u16m1, u16, size_t, (uint16_t)(a.u16[i] >> (x & 15)))
EMUL_VX(__riscv_vsrl_vx_u16m2, u16, size_t, (uint16_t)(a.u16[i] >> (x & 15)))
EMUL_VX(__riscv_vsrl_vx_u32m1, u32, size_t, a.u32[i] >> (x & 31))
EMUL_VX(__riscv_vsll_vx_u16m1, u16, size_t, (uint16_t)(a.u16[i] << (x & 15)))
EMUL_VX(__riscv_vsll_vx_u16m2, u16, size_t, (uint16_t)(a.u16[i] << (x & 15)))
EMUL_VX(__riscv_vsll_vx_u32m4, u32, size_t, a.u32[i] << (x & 31))
EMUL_VV(__riscv_vssubu_vv_u8m1, u8, (uint8_t)(a.u8[i] > b.u8[i] ? a.u8[i] - b.u8[i] : 0))

/* widening (zero-extend) and narrowing (keep the low half; vnsrl shifts the wide element first) */
#define EMUL_CONV(name, ff, ft, T) static inline emul_vreg name(emul_vreg a, size_t vl) { \
        emul_vreg r = emul_tail(); for (size_t i = 0; i < vl; i++) r.ft[i] = (T)a.ff[i]; return r; }
EMUL_CONV(__riscv_vzext_vf2_u16m1, u8, u16, uint16_t)
EMUL_CONV(__riscv_vzext_vf2_u16m2, u8, u16, uint16_t)
EMUL_CONV(__riscv_vzext_vf2_u32m4, u16, u32, uint32_t)
EMUL_CONV(__riscv_vzext_vf4_u32m1, u8, u32, uint32_t)
EMUL_CONV(__riscv_vncvt_x_x_w_u8mf4, u16, u8, uint8_t)
EMUL_CONV(__riscv_vncvt_x_x_w_u8mf2, u16, u8, uint8_t)
EMUL_CONV(__riscv_vncvt_x_x_w_u8m1, u16, u8, uint8_t)
EMUL_CONV(__riscv_vncvt_x_x_w_u16mf2, u32, u16, uint16_t)
EMUL_CONV(__riscv_vncvt_x_x_w_i16m1, i32, i16, int16_t)
static inline emul_vreg __riscv_vnsrl_wx_u8m1(emul_vreg a, size_t sh, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u8[i] = (uint8_t)(a.u16[i] >> (sh & 15));
    return r;
}

/* reinterpretation: the same register bytes */
#define __riscv_vreinterpret_v_u8m1_u16m1(v) (v)
#define __riscv_vreinterpret_v_u16m1_u8m1(v) (v)
#define __riscv_vreinterpret_v_u8m2_u16m2(v) (v)
#define __riscv_vreinterpret_v_u32m4_u16m4(v) (v)
#define __riscv_vreinterpret_v_i32m1_u32m1(v) (v)

/* ---- permutations */
/* vslide1up: element 0 is x, element i the source's i - 1 */
static inline emul_vreg __riscv_vslide1up_vx_u16m8(emul_vreg a, uint16_t x, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u16[i] = i ? a.u16[i - 1] : x;
    return r;
}
/* vslidedown: element i is the source's i + off, or 0 past VLMAX */
static inline emul_vreg __riscv_vslidedown_vx_f32m1(emul_vreg a, size_t off, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = i + off < EMUL_VLMAX(32, 8) ? a.f32[i + off] : 0.0f;
    return r;
}
/* vrgather: element i is the source's element idx[i], or 0 when idx[i] >= VLMAX (of the source's group) */
static inline emul_vreg __riscv_vrgather_vv_u16m2(emul_vreg a, emul_vreg idx, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u16[i] = idx.u16[i] < EMUL_VLMAX(16, 16) ? a.u16[idx.u16[i]] : 0;
    return r;
}
static inline emul_vreg __riscv_vrgather_vx_f32m1(emul_vreg a, size_t k, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = k < EMUL_VLMAX(32, 8) ? a.f32[k] : 0.0f;
    return r;
}
static inline emul_vreg __riscv_vid_v_u32m1(size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u32[i] = (uint32_t)i;
    return r;
}
static inline float __riscv_vfmv_f_s_f32m1_f32(emul_vreg a) { return a.f32[0]; }
static inline emul_vreg __riscv_vfmv_v_f_f32m1(float x, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = x;
    return r;
}

/* ---- comparisons to masks, mask logic, vfirst */
#define EMUL_CMP(name, f, T, expr) static inline emul_vmask name(emul_vreg a, T x, size_t vl) { \
        emul_vmask m = emul_mtail(); for (size_t i = 0; i < vl; i++) m.m[i] = (expr) ? 1 : 0; return m; }
EMUL_CMP(__riscv_vmsne_vv_u16m8_b2, u16, emul_vreg, a.u16[i] != x.u16[i])
EMUL_CMP(__riscv_vmseq_vx_u16m4_b4, u16, uint16_t, a.u16[i] == x)
EMUL_CMP(__riscv_vmseq_vx_u8m1_b8, u8, uint8_t, a.u8[i] == x)
EMUL_CMP(__riscv_vmsne_vx_u8m1_b8, u8, uint8_t, a.u8[i] != x)
EMUL_CMP(__riscv_vmsltu_vx_u32m1_b32, u32, uint32_t, a.u32[i] < x)
EMUL_CMP(__riscv_vmfeq_vv_f32m1_b32, f32, emul_vreg, a.f32[i] == x.f32[i])
EMUL_CMP(__riscv_vmfne_vv_f32m1_b32, f32, emul_vreg, a.f32[i] != x.f32[i])
EMUL_CMP(__riscv_vmfne_vv_f32m2_b16, f32, emul_vreg, a.f32[i] != x.f32[i])
EMUL_CMP(__riscv_vmflt_vv_f32m1_b32, f32, emul_vreg, a.f32[i] < x.f32[i])
EMUL_CMP(__riscv_vmfgt_vv_f32m1_b32, f32, emul_vreg, a.f32[i] > x.f32[i])
EMUL_CMP(__riscv_vmfle_vf_f32m1_b32, f32, float, a.f32[i] <= x)
EMUL_CMP(__riscv_vmfge_vf_f32m1_b32, f32, float, a.f32[i] >= x)
#define EMUL_MM(name, expr) static inline emul_vmask name(emul_vmask a, emul_vmask b, size_t vl) { \
        emul_vmask m = emul_mtail(); for (size_t i = 0; i < vl; i++) m.m[i] = (expr); return m; }
EMUL_MM(__riscv_vmand_mm_b32, a.m[i] & b.m[i])
EMUL_MM(__riscv_vmandn_mm_b8, a.m[i] & !b.m[i])
EMUL_MM(__riscv_vmandn_mm_b32, a.m[i] & !b.m[i])
static inline emul_vmask __riscv_vmnot_m_b32(emul_vmask a, size_t vl) {
    emul_vmask m = emul_mtail();
    for (size_t i = 0; i < vl; i++) m.m[i] = !a.m[i];
    return m;
}
/* the first set element below vl, or -1 */
static inline long emul_vfirst(emul_vmask a, size_t vl) {
    for (size_t i = 0; i < vl; i++) if (a.m[i]) return (long)i;
    return -1;
}
#define __riscv_vfirst_m_b4(m, vl) emul_vfirst((m), (vl))
#define __riscv_vfirst_m_b8(m, vl) emul_vfirst((m), (vl))

/* vmerge: mask ? second operand : first */
static inline emul_vreg __riscv_vmerge_vxm_u8m1(emul_vreg a, uint8_t x, emul_vmask m, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u8[i] = m.m[i] ? x : a.u8[i];
    return r;
}
static inline emul_vreg __riscv_vmerge_vvm_u8m1(emul_vreg a, emul_vreg b, emul_vmask m, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u8[i] = m.m[i] ? b.u8[i] : a.u8[i];
    return r;
}
static inline emul_vreg __riscv_vmerge_vxm_u32m1(emul_vreg a, uint32_t x, emul_vmask m, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.u32[i] = m.m[i] ? x : a.u32[i];
    return r;
}
static inline emul_vreg __riscv_vmerge_vvm_f32m1(emul_vreg a, emul_vreg b, emul_vmask m, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = m.m[i] ? b.f32[i] : a.f32[i];
    return r;
}
static inline emul_vreg __riscv_vfmerge_vfm_f32m2(emul_vreg a, float x, emul_vmask m, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = m.m[i] ? x : a.f32[i];
    return r;
}

/* ---- floating point: one IEEE operation per element */
EMUL_VV(__riscv_vfadd_vv_f64m2, f64, a.f64[i] + b.f64[i])
EMUL_VV(__riscv_vfsub_vv_f64m2, f64, a.f64[i] - b.f64[i])
EMUL_VV(__riscv_vfmul_vv_f64m2, f64, a.f64[i] * b.f64[i])
EMUL_VX(__riscv_vfmul_vf_f64m2, f64, double, a.f64[i] * x)
EMUL_VV(__riscv_vfadd_vv_f32m1, f32, a.f32[i] + b.f32[i])
EMUL_VV(__riscv_vfsub_vv_f32m1, f32, a.f32[i] - b.f32[i])
EMUL_VV(__riscv_vfmul_vv_f32m1, f32, a.f32[i] * b.f32[i])
EMUL_VV(__riscv_vfdiv_vv_f32m1, f32, a.f32[i] / b.f32[i])
EMUL_VX(__riscv_vfadd_vf_f32m1, f32, float, a.f32[i] + x)
EMUL_VX(__riscv_vfmul_vf_f32m1, f32, float, a.f32[i] * x)
EMUL_VX(__riscv_vfmul_vf_f32m2, f32, float, a.f32[i] * x)
/* vfmin/vfmax are IEEE 754-2019 minimumNumber/maximumNumber: a NaN operand gives the other one; -0 is below +0 */
static inline float emul_minnum(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    if (a == b) return signbit(a) ? a : b;
    return a < b ? a : b;
}
static inline float emul_maxnum(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    if (a == b) return signbit(a) ? b : a;
    return a > b ? a : b;
}
EMUL_VX(__riscv_vfmin_vf_f32m2, f32, float, emul_minnum(a.f32[i], x))
EMUL_VX(__riscv_vfmax_vf_f32m2, f32, float, emul_maxnum(a.f32[i], x))
/* conversions: vfcvt_x_f in the dynamic rounding mode (nearest even here), vfcvt_rtz_x_f truncating; a NaN gives the
 * largest positive value and out-of-range values saturate */
static inline int32_t emul_fcvt(float x, int rtz) {
    if (x != x) return INT32_MAX;
    double d = rtz ? trunc((double)x) : nearbyint((double)x);
    return d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : (int32_t)d;
}
static inline emul_vreg __riscv_vfcvt_x_f_v_i32m2(emul_vreg a, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.i32[i] = emul_fcvt(a.f32[i], 0);
    return r;
}
static inline emul_vreg __riscv_vfcvt_rtz_x_f_v_i32m1(emul_vreg a, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.i32[i] = emul_fcvt(a.f32[i], 1);
    return r;
}
static inline emul_vreg __riscv_vfcvt_f_xu_v_f32m1(emul_vreg a, size_t vl) {
    emul_vreg r = emul_tail();
    for (size_t i = 0; i < vl; i++) r.f32[i] = (float)a.u32[i];
    return r;
}

#endif
