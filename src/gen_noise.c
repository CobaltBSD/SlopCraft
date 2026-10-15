/* gen_noise.c - NoiseGeneratorImproved / NoiseGeneratorOctaves / NoiseGeneratorSimplex / NoiseGeneratorPerlin
 * (Minecraft 1.12.2), bit-exact with the Java double arithmetic. */
#include "gen_biome.h"
#include "cpu.h"
#include <string.h>
#if SC_X86_SIMD
#include <immintrin.h>
#endif

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

static const double GRAD_X[16] = {1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0, 1, 0, -1, 0};
static const double GRAD_Y[16] = {1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1, 1, -1, 1, -1};
static const double GRAD_Z[16] = {0, 0, 0, 0, 1, 1, -1, -1, 1, 1, -1, -1, 0, 1, 0, -1};
static const double GRAD_2X[16] = {1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0, 1, 0, -1, 0};
static const double GRAD_2Z[16] = {0, 0, 0, 0, 1, 1, -1, -1, 1, 1, -1, -1, 0, 1, 0, -1};

void noise_improved_init(NoiseImproved *n, JRandom *r) {
    n->xo = gr_double(r) * 256.0;
    n->yo = gr_double(r) * 256.0;
    n->zo = gr_double(r) * 256.0;
    for (int i = 0; i < 256; i++) n->p[i] = i;
    for (int i = 0; i < 256; i++) {
        int j = gr_int(r, 256 - i) + i;
        int t = n->p[i];
        n->p[i] = n->p[j];
        n->p[j] = t;
        n->p[i + 256] = n->p[i];
    }
}

static inline double lerp(double t, double a, double b) { return a + t * (b - a); }
static inline double grad2(int h, double x, double z) { h &= 15; return GRAD_2X[h] * x + GRAD_2Z[h] * z; }
static inline double grad(int h, double x, double y, double z) { h &= 15; return GRAD_X[h] * x + GRAD_Y[h] * y + GRAD_Z[h] * z; }

/* NoiseGeneratorImproved.populateNoiseArray, as vanilla writes it: the 2D case (ys == 1), and the 3D case for
 * shapes larger than improved_populate3's tables (no caller has one). */
static void improved_populate_plain(const NoiseImproved *g, double *arr, double x, double y, double z, int xs, int ys, int zs,
                                    double sx, double sy, double sz, double amp) {
    const int *p = g->p;
    if (ys == 1) {
        int idx = 0;
        double inv = 1.0 / amp;
        for (int i = 0; i < xs; i++) {
            double dx = x + (double)i * sx + g->xo;
            int ix = jd2i(dx);
            if (dx < (double)ix) --ix;
            int px = ix & 255;
            dx -= (double)ix;
            double fx = dx * dx * dx * (dx * (dx * 6.0 - 15.0) + 10.0);
            for (int j = 0; j < zs; j++) {
                double dz = z + (double)j * sz + g->zo;
                int iz = jd2i(dz);
                if (dz < (double)iz) --iz;
                int pz = iz & 255;
                dz -= (double)iz;
                double fz = dz * dz * dz * (dz * (dz * 6.0 - 15.0) + 10.0);
                int a = p[px] + 0;
                int aa = p[a] + pz;
                int b = p[px + 1] + 0;
                int ba = p[b] + pz;
                double l1 = lerp(fx, grad2(p[aa], dx, dz), grad(p[ba], dx - 1.0, 0.0, dz));
                double l2 = lerp(fx, grad(p[aa + 1], dx, 0.0, dz - 1.0), grad(p[ba + 1], dx - 1.0, 0.0, dz - 1.0));
                double v = lerp(fz, l1, l2);
                arr[idx] = arr[idx] + v * inv;
                idx++;
            }
        }
        return;
    }
    int idx = 0;
    double inv = 1.0 / amp;
    int last_py = -1;
    int aa = 0, ab = 0, ba = 0, bb = 0;
    double l1 = 0, l2 = 0, l3 = 0, l4 = 0;
    for (int i = 0; i < xs; i++) {
        double dx = x + (double)i * sx + g->xo;
        int ix = jd2i(dx);
        if (dx < (double)ix) --ix;
        int px = ix & 255;
        dx -= (double)ix;
        double fx = dx * dx * dx * (dx * (dx * 6.0 - 15.0) + 10.0);
        for (int j = 0; j < zs; j++) {
            double dz = z + (double)j * sz + g->zo;
            int iz = jd2i(dz);
            if (dz < (double)iz) --iz;
            int pz = iz & 255;
            dz -= (double)iz;
            double fz = dz * dz * dz * (dz * (dz * 6.0 - 15.0) + 10.0);
            for (int k = 0; k < ys; k++) {
                double dy = y + (double)k * sy + g->yo;
                int iy = jd2i(dy);
                if (dy < (double)iy) --iy;
                int py = iy & 255;
                dy -= (double)iy;
                double fy = dy * dy * dy * (dy * (dy * 6.0 - 15.0) + 10.0);
                if (k == 0 || py != last_py) {
                    last_py = py;
                    int a = p[px] + py;
                    aa = p[a] + pz;
                    ab = p[a + 1] + pz;
                    int b = p[px + 1] + py;
                    ba = p[b] + pz;
                    bb = p[b + 1] + pz;
                    l1 = lerp(fx, grad(p[aa], dx, dy, dz), grad(p[ba], dx - 1.0, dy, dz));
                    l2 = lerp(fx, grad(p[ab], dx, dy - 1.0, dz), grad(p[bb], dx - 1.0, dy - 1.0, dz));
                    l3 = lerp(fx, grad(p[aa + 1], dx, dy, dz - 1.0), grad(p[ba + 1], dx - 1.0, dy, dz - 1.0));
                    l4 = lerp(fx, grad(p[ab + 1], dx, dy - 1.0, dz - 1.0), grad(p[bb + 1], dx - 1.0, dy - 1.0, dz - 1.0));
                }
                double m1 = lerp(fy, l1, l2);
                double m2 = lerp(fy, l3, l4);
                double v = lerp(fz, m1, m2);
                arr[idx] = arr[idx] + v * inv;
                idx++;
            }
        }
    }
}

/* The 3D case reorganised, with the same arithmetic on the same operands in the same order, so every double comes
 * out as vanilla's does (tests: test_gen's noise identity check against improved_populate_plain).
 *
 * What vanilla recomputes needlessly is hoisted out: the y coordinate, its lattice cell and its fade depend on k
 * alone, and the z ones on j alone, but vanilla works them out again for every column; and the first two hash
 * levels, p[p[px] + py] and its neighbours, do not depend on z. What stays per element is vanilla's quirk, kept
 * exactly: the four x-lerps l1..l4 are recomputed only when the lattice cell in y changes ("k == 0 || py !=
 * last_py"), so every k of a run that shares a cell reuses the lerps made with the dy of the run's first k. Those
 * runs are fixed by k alone, so they are worked out once per call ("lead").
 *
 * The y loop's tail - two lerps in y, one in z, the scaled add into arr - is then a straight run over k, which the
 * SIMD versions below do two (SSE2) or four (AVX) elements at a time with the identical sequence of IEEE
 * operations (no FMA anywhere: Java rounds the multiply and the add separately). */
#define NOISE_TAB_Y 64
#define NOISE_TAB_Z 32

typedef void (*NoiseTail)(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                          const double *fy, double fz, double inv, int n);

static void noise_tail_c(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                         const double *fy, double fz, double inv, int n) {
    for (int k = 0; k < n; k++) {
        double m1 = lerp(fy[k], l1[k], l2[k]);
        double m2 = lerp(fy[k], l3[k], l4[k]);
        double v = lerp(fz, m1, m2);
        arr[k] = arr[k] + v * inv;
    }
}

#if SC_X86_SIMD
/* lerp(t, a, b) = a + t * (b - a): subtract, multiply, add, each rounded, as in Java */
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
    for (; k < n; k++) {
        double m1 = lerp(fy[k], l1[k], l2[k]);
        double m2 = lerp(fy[k], l3[k], l4[k]);
        double v = lerp(fz, m1, m2);
        arr[k] = arr[k] + v * inv;
    }
}
#endif

static NoiseTail noise_tail_pick(void) {
#if SC_X86_SIMD
    unsigned f = cpu_features();
    if (f & CPU_AVX) return noise_tail_avx;
    if (f & CPU_SSE2) return noise_tail_sse2;
#endif
    return noise_tail_c;
}

static void improved_populate3(const NoiseImproved *g, double *arr, double x, double y, double z, int xs, int ys, int zs,
                               double sx, double sy, double sz, double amp, NoiseTail tail) {
    const int *p = g->p;
    double inv = 1.0 / amp;
    int pyv[NOISE_TAB_Y];
    double dyv[NOISE_TAB_Y], fyv[NOISE_TAB_Y];
    uint8_t lead[NOISE_TAB_Y];
    for (int k = 0; k < ys; k++) {
        double dy = y + (double)k * sy + g->yo;
        int iy = jd2i(dy);
        if (dy < (double)iy) --iy;
        int py = iy & 255;
        dy -= (double)iy;
        fyv[k] = dy * dy * dy * (dy * (dy * 6.0 - 15.0) + 10.0);
        dyv[k] = dy;
        pyv[k] = py;
        lead[k] = (uint8_t)(k == 0 || py != pyv[k - 1]);
    }
    int pzv[NOISE_TAB_Z];
    double dzv[NOISE_TAB_Z], fzv[NOISE_TAB_Z];
    for (int j = 0; j < zs; j++) {
        double dz = z + (double)j * sz + g->zo;
        int iz = jd2i(dz);
        if (dz < (double)iz) --iz;
        pzv[j] = iz & 255;
        dz -= (double)iz;
        dzv[j] = dz;
        fzv[j] = dz * dz * dz * (dz * (dz * 6.0 - 15.0) + 10.0);
    }
    int ha[NOISE_TAB_Y], ha1[NOISE_TAB_Y], hb[NOISE_TAB_Y], hb1[NOISE_TAB_Y];
    double L1[NOISE_TAB_Y], L2[NOISE_TAB_Y], L3[NOISE_TAB_Y], L4[NOISE_TAB_Y];
    int idx = 0;
    for (int i = 0; i < xs; i++) {
        double dx = x + (double)i * sx + g->xo;
        int ix = jd2i(dx);
        if (dx < (double)ix) --ix;
        int px = ix & 255;
        dx -= (double)ix;
        double fx = dx * dx * dx * (dx * (dx * 6.0 - 15.0) + 10.0);
        for (int k = 0; k < ys; k++) {
            if (!lead[k]) continue;
            int a = p[px] + pyv[k], b = p[px + 1] + pyv[k];
            ha[k] = p[a]; ha1[k] = p[a + 1]; hb[k] = p[b]; hb1[k] = p[b + 1];
        }
        for (int j = 0; j < zs; j++) {
            int pz = pzv[j];
            double dz = dzv[j];
            double l1 = 0, l2 = 0, l3 = 0, l4 = 0;
            for (int k = 0; k < ys; k++) {
                if (lead[k]) {
                    double dy = dyv[k];
                    int aa = ha[k] + pz, ab = ha1[k] + pz, ba = hb[k] + pz, bb = hb1[k] + pz;
                    l1 = lerp(fx, grad(p[aa], dx, dy, dz), grad(p[ba], dx - 1.0, dy, dz));
                    l2 = lerp(fx, grad(p[ab], dx, dy - 1.0, dz), grad(p[bb], dx - 1.0, dy - 1.0, dz));
                    l3 = lerp(fx, grad(p[aa + 1], dx, dy, dz - 1.0), grad(p[ba + 1], dx - 1.0, dy, dz - 1.0));
                    l4 = lerp(fx, grad(p[ab + 1], dx, dy - 1.0, dz - 1.0), grad(p[bb + 1], dx - 1.0, dy - 1.0, dz - 1.0));
                }
                L1[k] = l1; L2[k] = l2; L3[k] = l3; L4[k] = l4;
            }
            tail(arr + idx, L1, L2, L3, L4, fyv, fzv[j], inv, ys);
            idx += ys;
        }
    }
}

static void improved_populate(const NoiseImproved *g, double *arr, double x, double y, double z, int xs, int ys, int zs,
                              double sx, double sy, double sz, double amp, NoiseTail tail) {
    if (ys == 1 || ys > NOISE_TAB_Y || zs > NOISE_TAB_Z)
        improved_populate_plain(g, arr, x, y, z, xs, ys, zs, sx, sy, sz, amp);
    else
        improved_populate3(g, arr, x, y, z, xs, ys, zs, sx, sy, sz, amp, tail);
}

void noise_octaves_init(NoiseOctaves *o, JRandom *r, int octaves) {
    if (octaves > 16) octaves = 16;
    o->count = octaves;
    for (int i = 0; i < octaves; i++) noise_improved_init(&o->gen[i], r);
}

void noise_octaves_gen3(const NoiseOctaves *o, double *arr, int x, int y, int z, int xs, int ys, int zs, double sx, double sy, double sz) {
    memset(arr, 0, sizeof(double) * (size_t)xs * (size_t)ys * (size_t)zs);
    NoiseTail tail = noise_tail_pick();
    double amp = 1.0;
    for (int i = 0; i < o->count; i++) {
        double dx = (double)x * amp * sx;
        double dy = (double)y * amp * sy;
        double dz = (double)z * amp * sz;
        int64_t lx = mh_lfloor(dx);
        int64_t lz = mh_lfloor(dz);
        dx -= (double)lx;
        dz -= (double)lz;
        lx %= 16777216LL;
        lz %= 16777216LL;
        dx += (double)lx;
        dz += (double)lz;
        improved_populate(&o->gen[i], arr, dx, dy, dz, xs, ys, zs, sx * amp, sy * amp, sz * amp, amp, tail);
        amp /= 2.0;
    }
}

void noise_octaves_gen2(const NoiseOctaves *o, double *arr, int x, int z, int xs, int zs, double sx, double sz) {
    noise_octaves_gen3(o, arr, x, 10, z, xs, 1, zs, sx, 1.0, sz);
}

/* ------------------------------------------------------------------ simplex */
static const int GRAD3[12][3] = {{1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1},
                                 {1, 0, -1}, {-1, 0, -1}, {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}};
static double SQRT_3, F2, G2;
static int simplex_consts_ready;

static void simplex_consts(void) {
    if (simplex_consts_ready) return;
    SQRT_3 = sqrt(3.0);
    F2 = 0.5 * (SQRT_3 - 1.0);
    G2 = (3.0 - SQRT_3) / 6.0;
    simplex_consts_ready = 1;
}

void gen_noise_prewarm(void) { simplex_consts(); cpu_features(); }   /* force the lazy init on the caller's thread */

void noise_simplex_init(NoiseSimplex *n, JRandom *r) {
    simplex_consts();
    n->xo = gr_double(r) * 256.0;
    n->yo = gr_double(r) * 256.0;
    n->zo = gr_double(r) * 256.0;
    for (int i = 0; i < 256; i++) n->p[i] = i;
    for (int i = 0; i < 256; i++) {
        int j = gr_int(r, 256 - i) + i;
        int t = n->p[i];
        n->p[i] = n->p[j];
        n->p[j] = t;
        n->p[i + 256] = n->p[i];
    }
}

static inline int fast_floor(double d) { return d > 0.0 ? jd2i(d) : jd2i(d) - 1; }
static inline double dot2(const int *g, double x, double y) { return (double)g[0] * x + (double)g[1] * y; }

double noise_simplex_value(const NoiseSimplex *n, double x, double y) {
    simplex_consts();
    double s = (x + y) * F2;
    int i = fast_floor(x + s);
    int j = fast_floor(y + s);
    double t = (double)(i + j) * G2;
    double X0 = (double)i - t;
    double Y0 = (double)j - t;
    double x0 = x - X0;
    double y0 = y - Y0;
    int i1, j1;
    if (x0 > y0) { i1 = 1; j1 = 0; } else { i1 = 0; j1 = 1; }
    double x1 = x0 - (double)i1 + G2;
    double y1 = y0 - (double)j1 + G2;
    double x2 = x0 - 1.0 + 2.0 * G2;
    double y2 = y0 - 1.0 + 2.0 * G2;
    int ii = i & 255, jj = j & 255;
    const int *p = n->p;
    int gi0 = p[ii + p[jj]] % 12;
    int gi1 = p[ii + i1 + p[jj + j1]] % 12;
    int gi2 = p[ii + 1 + p[jj + 1]] % 12;
    double n0, n1, n2;
    double t0 = 0.5 - x0 * x0 - y0 * y0;
    if (t0 < 0.0) n0 = 0.0; else { t0 *= t0; n0 = t0 * t0 * dot2(GRAD3[gi0], x0, y0); }
    double t1 = 0.5 - x1 * x1 - y1 * y1;
    if (t1 < 0.0) n1 = 0.0; else { t1 *= t1; n1 = t1 * t1 * dot2(GRAD3[gi1], x1, y1); }
    double t2 = 0.5 - x2 * x2 - y2 * y2;
    if (t2 < 0.0) n2 = 0.0; else { t2 *= t2; n2 = t2 * t2 * dot2(GRAD3[gi2], x2, y2); }
    return 70.0 * (n0 + n1 + n2);
}

/* NoiseGeneratorSimplex.add */
static void simplex_add(const NoiseSimplex *n, double *arr, double x, double z, int w, int h, double sx, double sz, double amp) {
    simplex_consts();
    const int *p = n->p;
    int idx = 0;
    for (int i = 0; i < h; i++) {
        double yy = (z + (double)i) * sz + n->yo;
        for (int j = 0; j < w; j++) {
            double xx = (x + (double)j) * sx + n->xo;
            double s = (xx + yy) * F2;
            int ci = fast_floor(xx + s);
            int cj = fast_floor(yy + s);
            double t = (double)(ci + cj) * G2;
            double X0 = (double)ci - t;
            double x0 = xx - X0;
            double Y0 = (double)cj - t;
            double y0 = yy - Y0;
            int i1, j1;
            if (x0 > y0) { i1 = 1; j1 = 0; } else { i1 = 0; j1 = 1; }
            double x1 = x0 - (double)i1 + G2;
            double y1 = y0 - (double)j1 + G2;
            double x2 = x0 - 1.0 + 2.0 * G2;
            double y2 = y0 - 1.0 + 2.0 * G2;
            int ii = ci & 255, jj = cj & 255;
            int gi0 = p[ii + p[jj]] % 12;
            int gi1 = p[ii + i1 + p[jj + j1]] % 12;
            int gi2 = p[ii + 1 + p[jj + 1]] % 12;
            double n0, n1, n2;
            double t0 = 0.5 - x0 * x0 - y0 * y0;
            if (t0 < 0.0) n0 = 0.0; else { t0 *= t0; n0 = t0 * t0 * dot2(GRAD3[gi0], x0, y0); }
            double t1 = 0.5 - x1 * x1 - y1 * y1;
            if (t1 < 0.0) n1 = 0.0; else { t1 *= t1; n1 = t1 * t1 * dot2(GRAD3[gi1], x1, y1); }
            double t2 = 0.5 - x2 * x2 - y2 * y2;
            if (t2 < 0.0) n2 = 0.0; else { t2 *= t2; n2 = t2 * t2 * dot2(GRAD3[gi2], x2, y2); }
            arr[idx] = arr[idx] + 70.0 * (n0 + n1 + n2) * amp;
            idx++;
        }
    }
}

void noise_perlin_init(NoisePerlin *pn, JRandom *r, int levels) {
    if (levels > 4) levels = 4;
    pn->count = levels;
    for (int i = 0; i < levels; i++) noise_simplex_init(&pn->gen[i], r);
}

double noise_perlin_value(const NoisePerlin *pn, double x, double z) {
    double v = 0.0, f = 1.0;
    for (int i = 0; i < pn->count; i++) {
        v += noise_simplex_value(&pn->gen[i], x * f, z * f) / f;
        f /= 2.0;
    }
    return v;
}

void noise_perlin_region(const NoisePerlin *pn, double *arr, double x, double z, int w, int h, double sx, double sz, double d5, double d6) {
    memset(arr, 0, sizeof(double) * (size_t)w * (size_t)h);
    double d7 = 1.0, d8 = 1.0;
    for (int i = 0; i < pn->count; i++) {
        simplex_add(&pn->gen[i], arr, x, z, w, h, sx * d8 * d7, sz * d8 * d7, 0.55 / d7);
        d8 *= d5;
        d7 *= d6;
    }
}
