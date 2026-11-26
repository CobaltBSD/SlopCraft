/* arm_neon.h - a portable C model of the NEON intrinsics src/simd_neon.inc and src/gl_soft.c use, for running those
 * paths on the x86_64 build machine (tests/test_simd.c, tests/test_gl_soft.c, built with -DSC_SIMD_EMUL_NEON and
 * -Itests/simd_emul; tests/run.sh does it). It is a model of the instructions' documented behaviour, lane by lane,
 * written from the Arm ARM's descriptions - not a copy of anyone's header - and only of the intrinsics used. What it
 * proves is that the kernels' logic gives the portable C's results when each intrinsic does what Arm says it does;
 * what it cannot prove is that the real instructions do (they do: that is what the architecture defines) or that
 * the code compiles for arm64, which tools/unixcheck/archcheck.sh checks with the real <arm_neon.h>.
 *
 * Floating point is done in C on the build machine's SSE2 (IEEE binary32/binary64, round to nearest even, no
 * contraction: the tests are built with -ffp-contract=off), as AArch64's does it in its default mode. */
#ifndef SC_EMUL_ARM_NEON_H
#define SC_EMUL_ARM_NEON_H

#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { uint8_t v[8]; } uint8x8_t;
typedef struct { uint8_t v[16]; } uint8x16_t;
typedef struct { uint16_t v[4]; } uint16x4_t;
typedef struct { uint16_t v[8]; } uint16x8_t;
typedef struct { uint32_t v[2]; } uint32x2_t;
typedef struct { uint32_t v[4]; } uint32x4_t;
typedef struct { uint64_t v[1]; } uint64x1_t;
typedef struct { int16_t v[4]; } int16x4_t;
typedef struct { int16_t v[8]; } int16x8_t;
typedef struct { int32_t v[4]; } int32x4_t;
typedef struct { float v[4]; } float32x4_t;
typedef struct { double v[2]; } float64x2_t;
typedef struct { uint8x8_t val[2]; } uint8x8x2_t;
typedef struct { uint8x16_t val[2]; } uint8x16x2_t;

#define EMUL_N(t) ((int)(sizeof(t) / sizeof(((t *)0)->v[0])))
#define EMUL_MAP2(T, name, expr) static inline T name(T a, T b) { T r; for (int i = 0; i < EMUL_N(T); i++) r.v[i] = (expr); return r; }

/* ---- loads, stores, duplicates */
static inline uint8x8_t vld1_u8(const uint8_t *p) { uint8x8_t r; memcpy(r.v, p, 8); return r; }
static inline uint8x16_t vld1q_u8(const uint8_t *p) { uint8x16_t r; memcpy(r.v, p, 16); return r; }
static inline uint16x8_t vld1q_u16(const uint16_t *p) { uint16x8_t r; memcpy(r.v, p, 16); return r; }
static inline uint32x4_t vld1q_u32(const uint32_t *p) { uint32x4_t r; memcpy(r.v, p, 16); return r; }
static inline float32x4_t vld1q_f32(const float *p) { float32x4_t r; memcpy(r.v, p, 16); return r; }
static inline float64x2_t vld1q_f64(const double *p) { float64x2_t r; memcpy(r.v, p, 16); return r; }
static inline void vst1_u8(uint8_t *p, uint8x8_t a) { memcpy(p, a.v, 8); }
static inline void vst1q_u8(uint8_t *p, uint8x16_t a) { memcpy(p, a.v, 16); }
static inline void vst1q_u16(uint16_t *p, uint16x8_t a) { memcpy(p, a.v, 16); }
static inline void vst1q_s16(int16_t *p, int16x8_t a) { memcpy(p, a.v, 16); }
static inline void vst1q_f32(float *p, float32x4_t a) { memcpy(p, a.v, 16); }
static inline void vst1q_f64(double *p, float64x2_t a) { memcpy(p, a.v, 16); }
/* LD2: element 2i to val[0][i], 2i + 1 to val[1][i]; ST2 the reverse */
static inline uint8x16x2_t vld2q_u8(const uint8_t *p) {
    uint8x16x2_t r;
    for (int i = 0; i < 16; i++) { r.val[0].v[i] = p[2 * i]; r.val[1].v[i] = p[2 * i + 1]; }
    return r;
}
static inline void vst2q_u8(uint8_t *p, uint8x16x2_t a) {
    for (int i = 0; i < 16; i++) { p[2 * i] = a.val[0].v[i]; p[2 * i + 1] = a.val[1].v[i]; }
}
static inline uint8x8_t vdup_n_u8(uint8_t x) { uint8x8_t r; for (int i = 0; i < 8; i++) r.v[i] = x; return r; }
static inline uint8x16_t vdupq_n_u8(uint8_t x) { uint8x16_t r; for (int i = 0; i < 16; i++) r.v[i] = x; return r; }
static inline uint16x8_t vdupq_n_u16(uint16_t x) { uint16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = x; return r; }
static inline uint32x2_t vdup_n_u32(uint32_t x) { uint32x2_t r; r.v[0] = r.v[1] = x; return r; }
static inline uint32x4_t vdupq_n_u32(uint32_t x) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = x; return r; }
static inline float32x4_t vdupq_n_f32(float x) { float32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = x; return r; }
static inline float64x2_t vdupq_n_f64(double x) { float64x2_t r; r.v[0] = r.v[1] = x; return r; }
static inline float32x4_t vdupq_laneq_f32(float32x4_t a, int l) { return vdupq_n_f32(a.v[l]); }

/* ---- lanes, halves, reinterpretation (the same bytes, little-endian) */
static inline uint8x8_t vget_low_u8(uint8x16_t a) { uint8x8_t r; memcpy(r.v, a.v, 8); return r; }
static inline uint8x8_t vget_high_u8(uint8x16_t a) { uint8x8_t r; memcpy(r.v, a.v + 8, 8); return r; }
static inline uint16x4_t vget_low_u16(uint16x8_t a) { uint16x4_t r; memcpy(r.v, a.v, 8); return r; }
static inline uint8x16_t vcombine_u8(uint8x8_t a, uint8x8_t b) { uint8x16_t r; memcpy(r.v, a.v, 8); memcpy(r.v + 8, b.v, 8); return r; }
static inline uint16x8_t vcombine_u16(uint16x4_t a, uint16x4_t b) { uint16x8_t r; memcpy(r.v, a.v, 8); memcpy(r.v + 4, b.v, 8); return r; }
static inline int16x8_t vcombine_s16(int16x4_t a, int16x4_t b) { int16x8_t r; memcpy(r.v, a.v, 8); memcpy(r.v + 4, b.v, 8); return r; }
static inline uint64_t vget_lane_u64(uint64x1_t a, int l) { return a.v[l]; }
static inline uint32_t vget_lane_u32(uint32x2_t a, int l) { return a.v[l]; }
static inline float vgetq_lane_f32(float32x4_t a, int l) { return a.v[l]; }
#define EMUL_REINTERPRET(name, From, To) static inline To name(From a) { To r; memcpy(&r, &a, sizeof r); return r; }
EMUL_REINTERPRET(vreinterpret_u64_u8, uint8x8_t, uint64x1_t)
EMUL_REINTERPRET(vreinterpret_u32_u8, uint8x8_t, uint32x2_t)
EMUL_REINTERPRET(vreinterpret_u8_u32, uint32x2_t, uint8x8_t)
EMUL_REINTERPRET(vreinterpretq_u16_u8, uint8x16_t, uint16x8_t)
EMUL_REINTERPRET(vreinterpretq_u32_f32, float32x4_t, uint32x4_t)
EMUL_REINTERPRET(vreinterpretq_f32_u32, uint32x4_t, float32x4_t)
EMUL_REINTERPRET(vreinterpretq_u32_s32, int32x4_t, uint32x4_t)
/* EXT: the top n lanes of a, then the bottom 8 - n of b */
static inline uint16x8_t vextq_u16(uint16x8_t a, uint16x8_t b, int n) {
    uint16x8_t r;
    for (int i = 0; i < 8; i++) r.v[i] = i + n < 8 ? a.v[i + n] : b.v[i + n - 8];
    return r;
}
/* ZIP1/ZIP2: interleave the low (high) halves */
static inline uint8x16_t vzip1q_u8(uint8x16_t a, uint8x16_t b) { uint8x16_t r; for (int i = 0; i < 8; i++) { r.v[2 * i] = a.v[i]; r.v[2 * i + 1] = b.v[i]; } return r; }
static inline uint8x16_t vzip2q_u8(uint8x16_t a, uint8x16_t b) { uint8x16_t r; for (int i = 0; i < 8; i++) { r.v[2 * i] = a.v[8 + i]; r.v[2 * i + 1] = b.v[8 + i]; } return r; }
static inline uint8x8x2_t vzip_u8(uint8x8_t a, uint8x8_t b) {
    uint8x8x2_t r;
    for (int i = 0; i < 4; i++) {
        r.val[0].v[2 * i] = a.v[i]; r.val[0].v[2 * i + 1] = b.v[i];
        r.val[1].v[2 * i] = a.v[4 + i]; r.val[1].v[2 * i + 1] = b.v[4 + i];
    }
    return r;
}
/* TBL with one table register: an index of 16 or more gives 0 */
static inline uint8x16_t vqtbl1q_u8(uint8x16_t t, uint8x16_t idx) {
    uint8x16_t r;
    for (int i = 0; i < 16; i++) r.v[i] = idx.v[i] < 16 ? t.v[idx.v[i]] : 0;
    return r;
}

/* ---- integer arithmetic and logic */
EMUL_MAP2(uint8x16_t, vandq_u8, a.v[i] & b.v[i])
EMUL_MAP2(uint8x8_t, vand_u8, a.v[i] & b.v[i])
EMUL_MAP2(uint8x16_t, vorrq_u8, a.v[i] | b.v[i])
EMUL_MAP2(uint8x16_t, vbicq_u8, a.v[i] & (uint8_t)~b.v[i])
EMUL_MAP2(uint16x8_t, vandq_u16, a.v[i] & b.v[i])
EMUL_MAP2(uint16x8_t, vorrq_u16, a.v[i] | b.v[i])
EMUL_MAP2(uint32x4_t, vandq_u32, a.v[i] & b.v[i])
EMUL_MAP2(uint32x4_t, vbicq_u32, a.v[i] & ~b.v[i])
EMUL_MAP2(uint8x16_t, vqsubq_u8, a.v[i] > b.v[i] ? a.v[i] - b.v[i] : 0)
EMUL_MAP2(uint8x16_t, vceqq_u8, a.v[i] == b.v[i] ? 0xFF : 0)
EMUL_MAP2(uint8x16_t, vtstq_u8, (a.v[i] & b.v[i]) ? 0xFF : 0)
EMUL_MAP2(uint16x8_t, vceqq_u16, a.v[i] == b.v[i] ? 0xFFFF : 0)
static inline uint8x16_t vmvnq_u8(uint8x16_t a) { for (int i = 0; i < 16; i++) a.v[i] = (uint8_t)~a.v[i]; return a; }
static inline uint32x4_t vmvnq_u32(uint32x4_t a) { for (int i = 0; i < 4; i++) a.v[i] = ~a.v[i]; return a; }
static inline uint8x16_t vbslq_u8(uint8x16_t m, uint8x16_t a, uint8x16_t b) {
    for (int i = 0; i < 16; i++) a.v[i] = (uint8_t)((m.v[i] & a.v[i]) | (~m.v[i] & b.v[i]));
    return a;
}
static inline uint32x4_t vbslq_u32(uint32x4_t m, uint32x4_t a, uint32x4_t b) {
    for (int i = 0; i < 4; i++) a.v[i] = (m.v[i] & a.v[i]) | (~m.v[i] & b.v[i]);
    return a;
}
static inline float32x4_t vbslq_f32(uint32x4_t m, float32x4_t a, float32x4_t b) {
    return vreinterpretq_f32_u32(vbslq_u32(m, vreinterpretq_u32_f32(a), vreinterpretq_u32_f32(b)));
}
/* shifts by an immediate (the real intrinsics check its range at compile time; archcheck.sh compiles them) */
static inline uint8x16_t vshrq_n_u8(uint8x16_t a, int n) { for (int i = 0; i < 16; i++) a.v[i] = (uint8_t)(a.v[i] >> n); return a; }
static inline uint8x8_t vshr_n_u8(uint8x8_t a, int n) { for (int i = 0; i < 8; i++) a.v[i] = (uint8_t)(a.v[i] >> n); return a; }
static inline uint8x16_t vshlq_n_u8(uint8x16_t a, int n) { for (int i = 0; i < 16; i++) a.v[i] = (uint8_t)(a.v[i] << n); return a; }
static inline uint16x8_t vshrq_n_u16(uint16x8_t a, int n) { for (int i = 0; i < 8; i++) a.v[i] = (uint16_t)(a.v[i] >> n); return a; }
static inline uint32x4_t vshrq_n_u32(uint32x4_t a, int n) { for (int i = 0; i < 4; i++) a.v[i] = a.v[i] >> n; return a; }
static inline uint16x8_t vshlq_n_u16(uint16x8_t a, int n) { for (int i = 0; i < 8; i++) a.v[i] = (uint16_t)(a.v[i] << n); return a; }
/* widening and narrowing: USHLL/UXTL zero-extend, XTN and SHRN keep the low half, SQXTN saturates */
static inline uint16x8_t vshll_n_u8(uint8x8_t a, int n) { uint16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (uint16_t)(a.v[i] << n); return r; }
static inline uint16x8_t vmovl_u8(uint8x8_t a) { return vshll_n_u8(a, 0); }
static inline uint32x4_t vmovl_u16(uint16x4_t a) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i]; return r; }
static inline uint8x8_t vmovn_u16(uint16x8_t a) { uint8x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (uint8_t)a.v[i]; return r; }
static inline uint16x4_t vmovn_u32(uint32x4_t a) { uint16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (uint16_t)a.v[i]; return r; }
static inline uint8x8_t vshrn_n_u16(uint16x8_t a, int n) { uint8x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (uint8_t)(a.v[i] >> n); return r; }
static inline int16x4_t vqmovn_s32(int32x4_t a) {
    int16x4_t r;
    for (int i = 0; i < 4; i++) r.v[i] = (int16_t)(a.v[i] > 32767 ? 32767 : a.v[i] < -32768 ? -32768 : a.v[i]);
    return r;
}
/* across-lane: ADDV (sum, modulo the lane width), UMAXV */
static inline uint8_t vaddv_u8(uint8x8_t a) { unsigned s = 0; for (int i = 0; i < 8; i++) s += a.v[i]; return (uint8_t)s; }
static inline uint32_t vaddvq_u32(uint32x4_t a) { return a.v[0] + a.v[1] + a.v[2] + a.v[3]; }
static inline uint8_t vmaxvq_u8(uint8x16_t a) { uint8_t m = 0; for (int i = 0; i < 16; i++) if (a.v[i] > m) m = a.v[i]; return m; }

/* ---- floating point: one IEEE operation per lane */
EMUL_MAP2(float64x2_t, vaddq_f64, a.v[i] + b.v[i])
EMUL_MAP2(float64x2_t, vsubq_f64, a.v[i] - b.v[i])
EMUL_MAP2(float64x2_t, vmulq_f64, a.v[i] * b.v[i])
EMUL_MAP2(float32x4_t, vaddq_f32, a.v[i] + b.v[i])
EMUL_MAP2(float32x4_t, vsubq_f32, a.v[i] - b.v[i])
EMUL_MAP2(float32x4_t, vmulq_f32, a.v[i] * b.v[i])
EMUL_MAP2(float32x4_t, vdivq_f32, a.v[i] / b.v[i])
/* FMIN/FMAX: a NaN in either operand gives a NaN; -0 is below +0 */
static inline float emul_fmin(float a, float b) {
    if (a != a || b != b) return NAN;
    if (a == b) return signbit(a) ? a : b;
    return a < b ? a : b;
}
static inline float emul_fmax(float a, float b) {
    if (a != a || b != b) return NAN;
    if (a == b) return signbit(a) ? b : a;
    return a > b ? a : b;
}
EMUL_MAP2(float32x4_t, vminq_f32, emul_fmin(a.v[i], b.v[i]))
EMUL_MAP2(float32x4_t, vmaxq_f32, emul_fmax(a.v[i], b.v[i]))
#define EMUL_FCMP(name, op) static inline uint32x4_t name(float32x4_t a, float32x4_t b) { \
        uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] op b.v[i] ? ~0u : 0; return r; }
EMUL_FCMP(vceqq_f32, ==)
EMUL_FCMP(vcltq_f32, <)
EMUL_FCMP(vcleq_f32, <=)
EMUL_FCMP(vcgtq_f32, >)
EMUL_FCMP(vcgeq_f32, >=)
/* FCVTZS (truncate) and FCVTNS (nearest, ties to even): a NaN gives 0, out-of-range values saturate */
static inline int32_t emul_cvt(float x, int nearest) {
    if (x != x) return 0;
    double d = nearest ? nearbyint((double)x) : trunc((double)x);
    return d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : (int32_t)d;
}
static inline int32x4_t vcvtq_s32_f32(float32x4_t a) { int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = emul_cvt(a.v[i], 0); return r; }
static inline int32x4_t vcvtnq_s32_f32(float32x4_t a) { int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = emul_cvt(a.v[i], 1); return r; }
static inline float32x4_t vcvtq_f32_u32(uint32x4_t a) { float32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (float)a.v[i]; return r; }

#endif
