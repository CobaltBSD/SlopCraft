/* mathx.c - ports of AxisAlignedBB, EnumFacing, MathHelper and java.util.Random. */
#include "mathx.h"
#include <string.h>

const int FACE_DX[6] = {0, 0, 0, 0, -1, 1};
const int FACE_DY[6] = {-1, 1, 0, 0, 0, 0};
const int FACE_DZ[6] = {0, 0, -1, 1, 0, 0};
const Facing FACE_OPPOSITE[6] = {FACE_UP, FACE_DOWN, FACE_SOUTH, FACE_NORTH, FACE_EAST, FACE_WEST};
const char *const FACE_NAME[6] = {"down", "up", "north", "south", "west", "east"};
const Facing HORIZONTAL[4] = {FACE_SOUTH, FACE_WEST, FACE_NORTH, FACE_EAST};

int facing_horizontal_index(Facing f) {
    switch (f) {
    case FACE_SOUTH: return 0;
    case FACE_WEST: return 1;
    case FACE_NORTH: return 2;
    case FACE_EAST: return 3;
    default: return -1;
    }
}

Facing facing_from_name(const char *name) {
    for (int i = 0; i < 6; i++) if (!strcmp(FACE_NAME[i], name)) return (Facing)i;
    return (Facing)-1;
}

Facing facing_rotate_y(Facing f) {
    switch (f) {
    case FACE_NORTH: return FACE_EAST;
    case FACE_EAST: return FACE_SOUTH;
    case FACE_SOUTH: return FACE_WEST;
    case FACE_WEST: return FACE_NORTH;
    default: return f;
    }
}

Facing facing_rotate_y_ccw(Facing f) {
    switch (f) {
    case FACE_NORTH: return FACE_WEST;
    case FACE_EAST: return FACE_NORTH;
    case FACE_SOUTH: return FACE_EAST;
    case FACE_WEST: return FACE_SOUTH;
    default: return f;
    }
}

AABB aabb_expand(AABB b, double x, double y, double z) {
    if (x < 0) b.minX += x; else if (x > 0) b.maxX += x;
    if (y < 0) b.minY += y; else if (y > 0) b.maxY += y;
    if (z < 0) b.minZ += z; else if (z > 0) b.maxZ += z;
    return b;
}

AABB aabb_grow(AABB b, double x, double y, double z) {
    return aabb(b.minX - x, b.minY - y, b.minZ - z, b.maxX + x, b.maxY + y, b.maxZ + z);
}

double aabb_calc_x_offset(AABB s, AABB o, double d) {
    if (o.maxY <= s.minY || o.minY >= s.maxY || o.maxZ <= s.minZ || o.minZ >= s.maxZ) return d;
    if (d > 0.0 && o.maxX <= s.minX) { double t = s.minX - o.maxX; if (t < d) d = t; }
    else if (d < 0.0 && o.minX >= s.maxX) { double t = s.maxX - o.minX; if (t > d) d = t; }
    return d;
}

double aabb_calc_y_offset(AABB s, AABB o, double d) {
    if (o.maxX <= s.minX || o.minX >= s.maxX || o.maxZ <= s.minZ || o.minZ >= s.maxZ) return d;
    if (d > 0.0 && o.maxY <= s.minY) { double t = s.minY - o.maxY; if (t < d) d = t; }
    else if (d < 0.0 && o.minY >= s.maxY) { double t = s.maxY - o.minY; if (t > d) d = t; }
    return d;
}

double aabb_calc_z_offset(AABB s, AABB o, double d) {
    if (o.maxX <= s.minX || o.minX >= s.maxX || o.maxY <= s.minY || o.minY >= s.maxY) return d;
    if (d > 0.0 && o.maxZ <= s.minZ) { double t = s.minZ - o.maxZ; if (t < d) d = t; }
    else if (d < 0.0 && o.minZ >= s.maxZ) { double t = s.maxZ - o.minZ; if (t > d) d = t; }
    return d;
}

static int intermediate(Vec3d a, Vec3d b, int axis, double v, Vec3d *out) {
    double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    double da = axis == 0 ? dx : axis == 1 ? dy : dz;
    double av = axis == 0 ? a.x : axis == 1 ? a.y : a.z;
    if (da * da < (double)1.0E-7f) return 0;
    double t = (v - av) / da;
    if (t < 0.0 || t > 1.0) return 0;
    *out = v3d(a.x + dx * t, a.y + dy * t, a.z + dz * t);
    return 1;
}

int aabb_intercept(AABB b, Vec3d from, Vec3d to, Vec3d *hit, Facing *face) {
    static const Facing faces[6] = {FACE_WEST, FACE_EAST, FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH};
    double planes[6] = {b.minX, b.maxX, b.minY, b.maxY, b.minZ, b.maxZ};
    int found = 0;
    Vec3d best = {0, 0, 0};
    for (int i = 0; i < 6; i++) {
        int axis = i / 2;
        Vec3d p;
        if (!intermediate(from, to, axis, planes[i], &p)) continue;
        int inside = axis == 0 ? (p.y >= b.minY && p.y <= b.maxY && p.z >= b.minZ && p.z <= b.maxZ)
                   : axis == 1 ? (p.x >= b.minX && p.x <= b.maxX && p.z >= b.minZ && p.z <= b.maxZ)
                               : (p.x >= b.minX && p.x <= b.maxX && p.y >= b.minY && p.y <= b.maxY);
        if (!inside) continue;
        if (!found || v3d_dist2(from, p) < v3d_dist2(from, best)) {
            best = p; *face = faces[i]; found = 1;
        }
    }
    if (found) *hit = best;
    return found;
}

static float sin_table[65536];
static int sin_ready;

static void sin_init(void) {
    for (int n = 0; n < 65536; n++) sin_table[n] = (float)sin((double)n * M_PI * 2.0 / 65536.0);
    sin_ready = 1;
}

float mh_sin(float v) { if (!sin_ready) sin_init(); return sin_table[(int)(v * 10430.378f) & 0xFFFF]; }
float mh_cos(float v) { if (!sin_ready) sin_init(); return sin_table[(int)(v * 10430.378f + 16384.0f) & 0xFFFF]; }

float wrap_degrees(float f) {
    f = fmodf(f, 360.0f);
    if (f >= 180.0f) f -= 360.0f;
    if (f < -180.0f) f += 360.0f;
    return f;
}

/* ---- java.util.Random ---- */
#define JR_MULT 0x5DEECE66DLL
#define JR_MASK ((1LL << 48) - 1)

void jr_seed(JRandom *r, int64_t seed) { r->seed = (seed ^ JR_MULT) & JR_MASK; r->have_gaussian = 0; }

int32_t jr_next(JRandom *r, int bits) {
    r->seed = (int64_t)(((uint64_t)r->seed * (uint64_t)JR_MULT + 0xBULL) & (uint64_t)JR_MASK);
    return (int32_t)((uint64_t)r->seed >> (48 - bits));
}

int32_t jr_next_int(JRandom *r) { return jr_next(r, 32); }

int32_t jr_next_int_n(JRandom *r, int32_t bound) {
    if (bound <= 0) return 0;
    if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)jr_next(r, 31)) >> 31);
    int32_t bits, val;
    do {
        bits = jr_next(r, 31);
        val = bits % bound;
    } while ((int32_t)((uint32_t)bits - (uint32_t)val + (uint32_t)(bound - 1)) < 0);
    return val;
}

int64_t jr_next_long(JRandom *r) {
    int64_t hi = (int64_t)jr_next(r, 32);
    return (int64_t)((uint64_t)hi << 32) + (int64_t)jr_next(r, 32);
}

int jr_next_bool(JRandom *r) { return jr_next(r, 1) != 0; }
float jr_next_float(JRandom *r) { return (float)jr_next(r, 24) / (float)(1 << 24); }
double jr_next_double(JRandom *r) {
    return (double)(((int64_t)jr_next(r, 26) << 27) + jr_next(r, 27)) * (1.0 / (double)(1LL << 53));
}

double jr_next_gaussian(JRandom *r) {
    if (r->have_gaussian) { r->have_gaussian = 0; return r->next_gaussian; }
    double v1, v2, s;
    do {
        v1 = 2 * jr_next_double(r) - 1;
        v2 = 2 * jr_next_double(r) - 1;
        s = v1 * v1 + v2 * v2;
    } while (s >= 1 || s == 0);
    double mul = sqrt(-2 * log(s) / s);
    r->next_gaussian = v2 * mul;
    r->have_gaussian = 1;
    return v1 * mul;
}

/* ---- matrices ---- */
Mat4 mat4_identity(void) {
    Mat4 m;
    memset(&m, 0, sizeof m);
    m.m[0] = m.m[5] = m.m[10] = m.m[15] = 1;
    return m;
}

Mat4 mat4_mul(Mat4 a, Mat4 b) {
    Mat4 r;
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

Mat4 mat4_perspective(float fovy, float aspect, float n, float f) {
    Mat4 m;
    memset(&m, 0, sizeof m);
    float t = 1.0f / (float)tan(fovy * M_PI / 360.0);
    m.m[0] = t / aspect;
    m.m[5] = t;
    m.m[10] = (f + n) / (n - f);
    m.m[11] = -1;
    m.m[14] = 2 * f * n / (n - f);
    return m;
}

Mat4 mat4_ortho(float l, float r, float b, float t, float n, float f) {
    Mat4 m = mat4_identity();
    m.m[0] = 2 / (r - l);
    m.m[5] = 2 / (t - b);
    m.m[10] = -2 / (f - n);
    m.m[12] = -(r + l) / (r - l);
    m.m[13] = -(t + b) / (t - b);
    m.m[14] = -(f + n) / (f - n);
    return m;
}

Mat4 mat4_translate(float x, float y, float z) {
    Mat4 m = mat4_identity();
    m.m[12] = x; m.m[13] = y; m.m[14] = z;
    return m;
}

Mat4 mat4_rotate(float deg, float x, float y, float z) {
    float len = (float)sqrt(x * x + y * y + z * z);
    if (len == 0) return mat4_identity();
    x /= len; y /= len; z /= len;
    float a = (float)(deg * M_PI / 180.0), c = (float)cos(a), s = (float)sin(a), t = 1 - c;
    Mat4 m = mat4_identity();
    m.m[0] = t * x * x + c;     m.m[4] = t * x * y - s * z; m.m[8] = t * x * z + s * y;
    m.m[1] = t * x * y + s * z; m.m[5] = t * y * y + c;     m.m[9] = t * y * z - s * x;
    m.m[2] = t * x * z - s * y; m.m[6] = t * y * z + s * x; m.m[10] = t * z * z + c;
    return m;
}

Mat4 mat4_scale(float x, float y, float z) {
    Mat4 m = mat4_identity();
    m.m[0] = x; m.m[5] = y; m.m[10] = z;
    return m;
}

Vec3f mat4_transform(Mat4 m, Vec3f v) {
    Vec3f r;
    r.x = m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12];
    r.y = m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13];
    r.z = m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14];
    return r;
}
