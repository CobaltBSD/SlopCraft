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
Facing facing_from_name(const char *name);  /* returns -1 as Facing on failure */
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
float mh_sin(float v);  /* MathHelper.sin lookup table (matches vanilla precision) */
float mh_cos(float v);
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

/* 4x4 column-major float matrices for rendering */
typedef struct { float m[16]; } Mat4;
Mat4 mat4_identity(void);
Mat4 mat4_mul(Mat4 a, Mat4 b);
Mat4 mat4_perspective(float fovy_deg, float aspect, float znear, float zfar);
Mat4 mat4_ortho(float l, float r, float b, float t, float n, float f);
Mat4 mat4_translate(float x, float y, float z);
Mat4 mat4_rotate(float deg, float x, float y, float z);
Mat4 mat4_scale(float x, float y, float z);
Vec3f mat4_transform(Mat4 m, Vec3f v);

#endif
