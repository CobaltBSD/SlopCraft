/* mathx.h - vectors, AABBs, facings, and Java-compatible math helpers. */
#ifndef SC_MATHX_H
#define SC_MATHX_H

#include <math.h>
#include <stdint.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF   /* Java's rounding: no fused multiply-add (util.h says why) */
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { double x, y, z; } Vec3d;
typedef struct { float x, y, z; } Vec3f;
typedef struct { double minX, minY, minZ, maxX, maxY, maxZ; } AABB;

/* EnumFacing order (index values match Minecraft's EnumFacing.getIndex()). */
typedef enum { FACE_DOWN = 0, FACE_UP = 1, FACE_NORTH = 2, FACE_SOUTH = 3, FACE_WEST = 4, FACE_EAST = 5 } Facing;
extern const int FACE_DX[6], FACE_DY[6], FACE_DZ[6];
extern const Facing FACE_OPPOSITE[6];
extern const char *const FACE_NAME[6];
/* Horizontal index (EnumFacing.getHorizontalIndex): south=0, west=1, north=2, east=3 */
extern const Facing HORIZONTAL[4];
int facing_horizontal_index(Facing f);
Facing facing_rotate_y(Facing f);           /* clockwise seen from above */
Facing facing_rotate_y_ccw(Facing f);

static inline Vec3d v3d(double x, double y, double z) { Vec3d v = {x, y, z}; return v; }
static inline Vec3d v3d_add(Vec3d a, Vec3d b) { return v3d(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline Vec3d v3d_sub(Vec3d a, Vec3d b) { return v3d(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline Vec3d v3d_scale(Vec3d a, double s) { return v3d(a.x * s, a.y * s, a.z * s); }
static inline double v3d_len(Vec3d a) { return sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
static inline double v3d_dist2(Vec3d a, Vec3d b) { Vec3d d = v3d_sub(a, b); return d.x * d.x + d.y * d.y + d.z * d.z; }

static inline AABB aabb(double x0, double y0, double z0, double x1, double y1, double z1) {
    AABB b = {x0, y0, z0, x1, y1, z1}; return b;
}
static inline AABB aabb_offset(AABB b, double x, double y, double z) {
    return aabb(b.minX + x, b.minY + y, b.minZ + z, b.maxX + x, b.maxY + y, b.maxZ + z);
}
static inline int aabb_intersects(AABB a, AABB b) {
    return a.minX < b.maxX && a.maxX > b.minX && a.minY < b.maxY && a.maxY > b.minY && a.minZ < b.maxZ && a.maxZ > b.minZ;
}
AABB aabb_expand(AABB b, double x, double y, double z);   /* AxisAlignedBB.expand (directional) */
AABB aabb_grow(AABB b, double x, double y, double z);     /* AxisAlignedBB.grow (both sides) */
double aabb_calc_x_offset(AABB self, AABB other, double off); /* other moving vs self obstacle */
double aabb_calc_y_offset(AABB self, AABB other, double off);
double aabb_calc_z_offset(AABB self, AABB other, double off);
/* AxisAlignedBB.calculateIntercept: returns 1 and fills hit/face if segment hits. */
int aabb_intercept(AABB b, Vec3d from, Vec3d to, Vec3d *hit, Facing *face);

/* Java-compatible helpers (MathHelper) */
static inline int floor_i(double v) { int i = (int)v; return v < i ? i - 1 : i; }
static inline int64_t floor_l(double v) { int64_t i = (int64_t)v; return v < (double)i ? i - 1 : i; }
static inline double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
/* MathHelper.ceil: (int)v, one up when v was above it. For every v in int range it is (int)ceil(v), without the libm
 * call ceil is on baseline x86_64 (a few per cent of a mob tick: the collision walk and the material tests) */
#ifndef SC_MATH_OUTOFLINE
static inline int ceil_i(double v) { int i = (int)v; return v > i ? i + 1 : i; }
#else
#define ceil_i(v) ((int)ceil(v))
#endif
/* MathHelper.sin / cos: the 65536-entry table (matches vanilla precision). Inline - they are called per entity, per
 * particle and per worldgen feature - over mathx.c's table, which is filled before main where the compiler can arrange
 * it; the test stays for a compiler that cannot. The names are macros over the inline forms, so a call compiles to
 * the table read and the address of mh_sin is still mathx.c's out-of-line function. */
extern float g_mh_sin_table[65536];
extern int g_mh_sin_ready;
void mh_sin_init(void);
static inline float mh_sin_inl(float v) {
    if (!g_mh_sin_ready) mh_sin_init();
    return g_mh_sin_table[(int)(v * 10430.378f) & 0xFFFF];
}
static inline float mh_cos_inl(float v) {
    if (!g_mh_sin_ready) mh_sin_init();
    return g_mh_sin_table[(int)(v * 10430.378f + 16384.0f) & 0xFFFF];
}
float mh_sin(float v);
float mh_cos(float v);
#ifndef SC_MATH_OUTOFLINE   /* (-DSC_MATH_OUTOFLINE: the calls as they were, for measuring; the same results) */
#define mh_sin(v) mh_sin_inl(v)
#define mh_cos(v) mh_cos_inl(v)
#endif
/* MathHelper.atan2 (y, x): the 257-entry arcsine table with fastInvSqrt and a cubic correction, which differs from
 * libm's atan2 in the low bits; the entity yaws and pitches vanilla computes go through this one */
double mh_atan2(double y, double x);
double mh_fast_inv_sqrt(double v);   /* MathHelper.fastInvSqrt */
float wrap_degrees(float v);

/* java.util.Random clone */
typedef struct { int64_t seed; double next_gaussian; int have_gaussian; } JRandom;
void    jr_seed(JRandom *r, int64_t seed);
int32_t jr_next(JRandom *r, int bits);
int32_t jr_next_int(JRandom *r);
int32_t jr_next_int_n(JRandom *r, int32_t bound);
int64_t jr_next_long(JRandom *r);
int     jr_next_bool(JRandom *r);
float   jr_next_float(JRandom *r);
double  jr_next_double(JRandom *r);
double  jr_next_gaussian(JRandom *r);
/* rand.nextFloat() - rand.nextFloat() (and the double and nextInt(bound) forms) with the left draw first, as Java
 * evaluates it: C leaves the two operands of a - b unsequenced, so writing it inline is compiler-dependent */
float   jr_float_diff(JRandom *r);
double  jr_double_diff(JRandom *r);
int32_t jr_int_diff(JRandom *r, int32_t bound);
/* the draws every Random user makes, inline (one 48-bit LCG step each), under the same names as macros as mh_sin's
 * are; mathx.c keeps the out-of-line functions, which are these */
static inline int32_t jr_next_inl(JRandom *r, int bits) {
    r->seed = (int64_t)(((uint64_t)r->seed * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1));
    return (int32_t)((uint64_t)r->seed >> (48 - bits));
}
static inline int32_t jr_next_int_n_inl(JRandom *r, int32_t bound) {
    if (bound <= 0) return 0;
    if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)jr_next_inl(r, 31)) >> 31);
    int32_t bits, val;
    do {
        bits = jr_next_inl(r, 31);
        val = bits % bound;
    } while ((int32_t)((uint32_t)bits - (uint32_t)val + (uint32_t)(bound - 1)) < 0);
    return val;
}
static inline float jr_next_float_inl(JRandom *r) { return (float)jr_next_inl(r, 24) / (float)(1 << 24); }
static inline double jr_next_double_inl(JRandom *r) {
    /* Random.nextDouble: ((long)next(26) << 27) + next(27), the 26 bits first (C leaves the operands of + in either
     * order, Java does not) */
    int64_t hi = (int64_t)jr_next_inl(r, 26) << 27;
    return (double)(hi + jr_next_inl(r, 27)) * (1.0 / (double)(1LL << 53));
}
#ifndef SC_MATH_OUTOFLINE
#define jr_next(r, bits) jr_next_inl(r, bits)
#define jr_next_int(r) jr_next_inl(r, 32)
#define jr_next_int_n(r, bound) jr_next_int_n_inl(r, bound)
#define jr_next_bool(r) (jr_next_inl(r, 1) != 0)
#define jr_next_float(r) jr_next_float_inl(r)
#define jr_next_double(r) jr_next_double_inl(r)
#endif

#endif
