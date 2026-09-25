/* gen_carvers.c - MapGenBase, MapGenCaves, MapGenRavine and MapGenCavesHell of Minecraft 1.12.2.
 * All Java left-to-right evaluation orders of Random calls are made explicit with temporaries. */
#include "gen_biome.h"
#include <math.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

#define PI_F 3.1415927f
#define RANGE 8

static inline float fsin(float v) { return mh_sin(v); }
static inline float fcos(float v) { return mh_cos(v); }

/* ------------------------------------------------------------------ caves */
static int cave_can_replace(uint16_t s, uint16_t above) {
    int id = LEG_ID(s);
    if (id == B_STONE || id == B_DIRT || id == B_GRASS || id == B_HARDENED_CLAY || id == B_STAINED_HARDENED_CLAY ||
        id == B_SANDSTONE || id == B_RED_SANDSTONE || id == B_MYCELIUM || id == B_SNOW_LAYER)
        return 1;
    return (id == B_SAND || id == B_GRAVEL) && gen_material(LEG_ID(above)) != M_WATER;
}

static void cave_tunnel(ChunkGenerator *g, int64_t seed, int cx, int cz, Primer *p, double x, double y, double z, float width,
                        float yaw, float pitch, int step, int max_step, double yscale) {
    double cxd = (double)(cx * 16 + 8), czd = (double)(cz * 16 + 8);
    float yaw_d = 0.0f, pitch_d = 0.0f;
    JRandom rnd;
    jr_seed(&rnd, seed);
    if (max_step <= 0) {
        int r = RANGE * 16 - 16;
        max_step = r - gr_int(&rnd, r / 4);
    }
    int room = 0;
    if (step == -1) {
        step = max_step / 2;
        room = 1;
    }
    int branch = gr_int(&rnd, max_step / 2) + max_step / 4;
    int steep = gr_int(&rnd, 6) == 0;
    for (; step < max_step; ++step) {
        double d7 = 1.5 + (double)(fsin((float)step * PI_F / (float)max_step) * width);
        double d8 = d7 * yscale;
        float f6 = fcos(pitch);
        float f7 = fsin(pitch);
        x += (double)(fcos(yaw) * f6);
        y += (double)f7;
        z += (double)(fsin(yaw) * f6);
        pitch = steep ? pitch * 0.92f : pitch * 0.7f;
        pitch += pitch_d * 0.1f;
        yaw += yaw_d * 0.1f;
        pitch_d *= 0.9f;
        yaw_d *= 0.75f;
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            pitch_d += (a - b) * c * 2.0f;
        }
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            yaw_d += (a - b) * c * 4.0f;
        }
        if (!room && step == branch && width > 1.0f && max_step > 0) {
            int64_t s1 = gr_long(&rnd);
            float w1 = gr_float(&rnd) * 0.5f + 0.5f;
            cave_tunnel(g, s1, cx, cz, p, x, y, z, w1, yaw - 1.5707964f, pitch / 3.0f, step, max_step, 1.0);
            int64_t s2 = gr_long(&rnd);
            float w2 = gr_float(&rnd) * 0.5f + 0.5f;
            cave_tunnel(g, s2, cx, cz, p, x, y, z, w2, yaw + 1.5707964f, pitch / 3.0f, step, max_step, 1.0);
            return;
        }
        if (!room && gr_int(&rnd, 4) == 0) continue;
        {
            double d9 = x - cxd, d10 = z - czd;
            double d11 = (double)(max_step - step);
            double d12 = (double)(width + 2.0f + 16.0f);
            if (d9 * d9 + d10 * d10 - d11 * d11 > d12 * d12) return;
        }
        if (x < cxd - 16.0 - d7 * 2.0 || z < czd - 16.0 - d7 * 2.0 || x > cxd + 16.0 + d7 * 2.0 || z > czd + 16.0 + d7 * 2.0) continue;
        int x0 = mh_floor(x - d7) - cx * 16 - 1;
        int x1 = mh_floor(x + d7) - cx * 16 + 1;
        int y0 = mh_floor(y - d8) - 1;
        int y1 = mh_floor(y + d8) + 1;
        int z0 = mh_floor(z - d7) - cz * 16 - 1;
        int z1 = mh_floor(z + d7) - cz * 16 + 1;
        if (x0 < 0) x0 = 0;
        if (x1 > 16) x1 = 16;
        if (y0 < 1) y0 = 1;
        if (y1 > 248) y1 = 248;
        if (z0 < 0) z0 = 0;
        if (z1 > 16) z1 = 16;
        int water = 0;
        for (int i = x0; !water && i < x1; ++i)
            for (int k = z0; !water && k < z1; ++k)
                for (int j = y1 + 1; !water && j >= y0 - 1; --j) {
                    if (j < 0 || j >= 256) continue;
                    int id = LEG_ID(primer_get(p, i, j, k));
                    if (id == B_FLOWING_WATER || id == B_WATER) water = 1;
                    if (j == y0 - 1 || i == x0 || i == x1 - 1 || k == z0 || k == z1 - 1) continue;
                    j = y0;
                }
        if (water) continue;
        for (int i = x0; i < x1; ++i) {
            double d13 = ((double)(i + cx * 16) + 0.5 - x) / d7;
            for (int k = z0; k < z1; ++k) {
                double d14 = ((double)(k + cz * 16) + 0.5 - z) / d7;
                int grass = 0;
                if (!(d13 * d13 + d14 * d14 < 1.0)) continue;
                for (int j = y1; j > y0; --j) {
                    double d15 = ((double)(j - 1) + 0.5 - y) / d8;
                    if (!(d15 > -0.7) || !(d13 * d13 + d15 * d15 + d14 * d14 < 1.0)) continue;
                    uint16_t s = primer_get(p, i, j, k);
                    uint16_t above = primer_get(p, i, j + 1, k);
                    if (LEG_ID(s) == B_GRASS || LEG_ID(s) == B_MYCELIUM) grass = 1;
                    if (!cave_can_replace(s, above)) continue;
                    if (j - 1 < 10) {
                        primer_set(p, i, j, k, LEG(B_LAVA, 0));
                        continue;
                    }
                    primer_set(p, i, j, k, 0);
                    if (!grass || LEG_ID(primer_get(p, i, j - 1, k)) != B_DIRT) continue;
                    int bid = gen_provider_biome(g, i + cx * 16, k + cz * 16);
                    uint16_t top = biome_valid(bid) ? g->surf[bid].top : LEG(B_GRASS, 0);   /* MapGenCaves.digBlock reads the topBlock genTerrainBlocks just wrote */
                    primer_set(p, i, j - 1, k, LEG(LEG_ID(top), 0));
                }
            }
        }
        if (room) break;
    }
}

static void cave_recursive(ChunkGenerator *g, JRandom *rand, int chunk_x, int chunk_z, int cx, int cz, Primer *p) {
    int a = gr_int(rand, 15) + 1;
    int b = gr_int(rand, a) + 1;
    int count = gr_int(rand, b);
    if (gr_int(rand, 7) != 0) count = 0;
    for (int i = 0; i < count; i++) {
        double x = (double)(chunk_x * 16 + gr_int(rand, 16));
        int yb = gr_int(rand, 120) + 8;
        double y = (double)gr_int(rand, yb);
        double z = (double)(chunk_z * 16 + gr_int(rand, 16));
        int tunnels = 1;
        if (gr_int(rand, 4) == 0) {
            int64_t s = gr_long(rand);
            float w = 1.0f + gr_float(rand) * 6.0f;
            cave_tunnel(g, s, cx, cz, p, x, y, z, w, 0.0f, 0.0f, -1, -1, 0.5);
            tunnels += gr_int(rand, 4);
        }
        for (int j = 0; j < tunnels; j++) {
            float yaw = gr_float(rand) * (PI_F * 2.0f);
            float pitch = (gr_float(rand) - 0.5f) * 2.0f / 8.0f;
            float fa = gr_float(rand) * 2.0f;
            float width = fa + gr_float(rand);
            if (gr_int(rand, 10) == 0) {
                float m1 = gr_float(rand);
                float m2 = gr_float(rand);
                width *= m1 * m2 * 3.0f + 1.0f;
            }
            int64_t s = gr_long(rand);
            cave_tunnel(g, s, cx, cz, p, x, y, z, width, yaw, pitch, 0, 0, 1.0);
        }
    }
}

/* ------------------------------------------------------------------ ravines */
static void ravine_tunnel(ChunkGenerator *g, int64_t seed, int cx, int cz, Primer *p, double x, double y, double z, float width,
                          float yaw, float pitch, int step, int max_step, double yscale) {
    JRandom rnd;
    jr_seed(&rnd, seed);
    double cxd = (double)(cx * 16 + 8), czd = (double)(cz * 16 + 8);
    float yaw_d = 0.0f, pitch_d = 0.0f;
    if (max_step <= 0) {
        int r = RANGE * 16 - 16;
        max_step = r - gr_int(&rnd, r / 4);
    }
    int room = 0;
    if (step == -1) {
        step = max_step / 2;
        room = 1;
    }
    float rs[1024];
    float f6 = 1.0f;
    for (int i = 0; i < 256; i++) {
        if (i == 0 || gr_int(&rnd, 3) == 0) {
            float a = gr_float(&rnd);
            f6 = 1.0f + a * gr_float(&rnd);
        }
        rs[i] = f6 * f6;
    }
    for (; step < max_step; ++step) {
        double d7 = 1.5 + (double)(fsin((float)step * PI_F / (float)max_step) * width);
        double d8 = d7 * yscale;
        d7 *= (double)gr_float(&rnd) * 0.25 + 0.75;
        d8 *= (double)gr_float(&rnd) * 0.25 + 0.75;
        float f7 = fcos(pitch);
        float f8 = fsin(pitch);
        x += (double)(fcos(yaw) * f7);
        y += (double)f8;
        z += (double)(fsin(yaw) * f7);
        pitch *= 0.7f;
        pitch += pitch_d * 0.05f;
        yaw += yaw_d * 0.05f;
        pitch_d *= 0.8f;
        yaw_d *= 0.5f;
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            pitch_d += (a - b) * c * 2.0f;
        }
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            yaw_d += (a - b) * c * 4.0f;
        }
        if (!room && gr_int(&rnd, 4) == 0) continue;
        {
            double d9 = x - cxd, d10 = z - czd;
            double d11 = (double)(max_step - step);
            double d12 = (double)(width + 2.0f + 16.0f);
            if (d9 * d9 + d10 * d10 - d11 * d11 > d12 * d12) return;
        }
        if (x < cxd - 16.0 - d7 * 2.0 || z < czd - 16.0 - d7 * 2.0 || x > cxd + 16.0 + d7 * 2.0 || z > czd + 16.0 + d7 * 2.0) continue;
        int x0 = mh_floor(x - d7) - cx * 16 - 1;
        int x1 = mh_floor(x + d7) - cx * 16 + 1;
        int y0 = mh_floor(y - d8) - 1;
        int y1 = mh_floor(y + d8) + 1;
        int z0 = mh_floor(z - d7) - cz * 16 - 1;
        int z1 = mh_floor(z + d7) - cz * 16 + 1;
        if (x0 < 0) x0 = 0;
        if (x1 > 16) x1 = 16;
        if (y0 < 1) y0 = 1;
        if (y1 > 248) y1 = 248;
        if (z0 < 0) z0 = 0;
        if (z1 > 16) z1 = 16;
        int water = 0;
        for (int i = x0; !water && i < x1; ++i)
            for (int k = z0; !water && k < z1; ++k)
                for (int j = y1 + 1; !water && j >= y0 - 1; --j) {
                    if (j < 0 || j >= 256) continue;
                    int id = LEG_ID(primer_get(p, i, j, k));
                    if (id == B_FLOWING_WATER || id == B_WATER) water = 1;
                    if (j == y0 - 1 || i == x0 || i == x1 - 1 || k == z0 || k == z1 - 1) continue;
                    j = y0;
                }
        if (water) continue;
        for (int i = x0; i < x1; ++i) {
            double d13 = ((double)(i + cx * 16) + 0.5 - x) / d7;
            for (int k = z0; k < z1; ++k) {
                double d14 = ((double)(k + cz * 16) + 0.5 - z) / d7;
                int grass = 0;
                if (!(d13 * d13 + d14 * d14 < 1.0)) continue;
                for (int j = y1; j > y0; --j) {
                    double d15 = ((double)(j - 1) + 0.5 - y) / d8;
                    if (!((d13 * d13 + d14 * d14) * (double)rs[j - 1] + d15 * d15 / 6.0 < 1.0)) continue;
                    uint16_t s = primer_get(p, i, j, k);
                    int id = LEG_ID(s);
                    if (id == B_GRASS) grass = 1;
                    if (id != B_STONE && id != B_DIRT && id != B_GRASS) continue;
                    if (j - 1 < 10) {
                        primer_set(p, i, j, k, LEG(B_FLOWING_LAVA, 0));
                        continue;
                    }
                    primer_set(p, i, j, k, 0);
                    if (!grass || LEG_ID(primer_get(p, i, j - 1, k)) != B_DIRT) continue;
                    int bid = gen_provider_biome(g, i + cx * 16, k + cz * 16);
                    primer_set(p, i, j - 1, k, biome_valid(bid) ? g->surf[bid].top : LEG(B_GRASS, 0));
                }
            }
        }
        if (room) break;
    }
}

static void ravine_recursive(ChunkGenerator *g, JRandom *rand, int chunk_x, int chunk_z, int cx, int cz, Primer *p) {
    if (gr_int(rand, 50) != 0) return;
    double x = (double)(chunk_x * 16 + gr_int(rand, 16));
    int yb = gr_int(rand, 40) + 8;
    double y = (double)(gr_int(rand, yb) + 20);
    double z = (double)(chunk_z * 16 + gr_int(rand, 16));
    float yaw = gr_float(rand) * (PI_F * 2.0f);
    float pitch = (gr_float(rand) - 0.5f) * 2.0f / 8.0f;
    float fa = gr_float(rand) * 2.0f;
    float width = (fa + gr_float(rand)) * 2.0f;
    int64_t s = gr_long(rand);
    ravine_tunnel(g, s, cx, cz, p, x, y, z, width, yaw, pitch, 0, 0, 3.0);
}

/* ------------------------------------------------------------------ MapGenBase.generate */
typedef void (*RecursiveFn)(ChunkGenerator *g, JRandom *rand, int chunk_x, int chunk_z, int cx, int cz, Primer *p);

static void mapgen_generate(ChunkGenerator *g, int cx, int cz, Primer *p, RecursiveFn fn) {
    JRandom rand;
    jr_seed(&rand, g->seed);
    int64_t l1 = gr_long(&rand);
    int64_t l2 = gr_long(&rand);
    for (int i = cx - RANGE; i <= cx + RANGE; ++i)
        for (int j = cz - RANGE; j <= cz + RANGE; ++j) {
            int64_t a = jl_mul((int64_t)i, l1);
            int64_t b = jl_mul((int64_t)j, l2);
            jr_seed(&rand, a ^ b ^ g->seed);
            fn(g, &rand, i, j, cx, cz, p);
        }
}

void carve_caves(ChunkGenerator *g, int cx, int cz, Primer *p) { mapgen_generate(g, cx, cz, p, cave_recursive); }
void carve_ravines(ChunkGenerator *g, int cx, int cz, Primer *p) { mapgen_generate(g, cx, cz, p, ravine_recursive); }

/* ------------------------------------------------------------------ MapGenCavesHell */
static void hell_tunnel(ChunkGenerator *g, int64_t seed, int cx, int cz, Primer *p, double x, double y, double z, float width,
                        float yaw, float pitch, int step, int max_step, double yscale) {
    double cxd = (double)(cx * 16 + 8), czd = (double)(cz * 16 + 8);
    float yaw_d = 0.0f, pitch_d = 0.0f;
    JRandom rnd;
    jr_seed(&rnd, seed);
    if (max_step <= 0) {
        int r = RANGE * 16 - 16;
        max_step = r - gr_int(&rnd, r / 4);
    }
    int room = 0;
    if (step == -1) {
        step = max_step / 2;
        room = 1;
    }
    int branch = gr_int(&rnd, max_step / 2) + max_step / 4;
    int steep = gr_int(&rnd, 6) == 0;
    for (; step < max_step; ++step) {
        double d7 = 1.5 + (double)(fsin((float)step * PI_F / (float)max_step) * width);
        double d8 = d7 * yscale;
        float f6 = fcos(pitch);
        float f7 = fsin(pitch);
        x += (double)(fcos(yaw) * f6);
        y += (double)f7;
        z += (double)(fsin(yaw) * f6);
        pitch = steep ? pitch * 0.92f : pitch * 0.7f;
        pitch += pitch_d * 0.1f;
        yaw += yaw_d * 0.1f;
        pitch_d *= 0.9f;
        yaw_d *= 0.75f;
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            pitch_d += (a - b) * c * 2.0f;
        }
        {
            float a = gr_float(&rnd), b = gr_float(&rnd), c = gr_float(&rnd);
            yaw_d += (a - b) * c * 4.0f;
        }
        if (!room && step == branch && width > 1.0f) {
            int64_t s1 = gr_long(&rnd);
            float w1 = gr_float(&rnd) * 0.5f + 0.5f;
            hell_tunnel(g, s1, cx, cz, p, x, y, z, w1, yaw - 1.5707964f, pitch / 3.0f, step, max_step, 1.0);
            int64_t s2 = gr_long(&rnd);
            float w2 = gr_float(&rnd) * 0.5f + 0.5f;
            hell_tunnel(g, s2, cx, cz, p, x, y, z, w2, yaw + 1.5707964f, pitch / 3.0f, step, max_step, 1.0);
            return;
        }
        if (!room && gr_int(&rnd, 4) == 0) continue;
        {
            double d9 = x - cxd, d10 = z - czd;
            double d11 = (double)(max_step - step);
            double d12 = (double)(width + 2.0f + 16.0f);
            if (d9 * d9 + d10 * d10 - d11 * d11 > d12 * d12) return;
        }
        if (x < cxd - 16.0 - d7 * 2.0 || z < czd - 16.0 - d7 * 2.0 || x > cxd + 16.0 + d7 * 2.0 || z > czd + 16.0 + d7 * 2.0) continue;
        int x0 = mh_floor(x - d7) - cx * 16 - 1;
        int x1 = mh_floor(x + d7) - cx * 16 + 1;
        int y0 = mh_floor(y - d8) - 1;
        int y1 = mh_floor(y + d8) + 1;
        int z0 = mh_floor(z - d7) - cz * 16 - 1;
        int z1 = mh_floor(z + d7) - cz * 16 + 1;
        if (x0 < 0) x0 = 0;
        if (x1 > 16) x1 = 16;
        if (y0 < 1) y0 = 1;
        if (y1 > 120) y1 = 120;
        if (z0 < 0) z0 = 0;
        if (z1 > 16) z1 = 16;
        int lava = 0;
        for (int i = x0; !lava && i < x1; ++i)
            for (int k = z0; !lava && k < z1; ++k)
                for (int j = y1 + 1; !lava && j >= y0 - 1; --j) {
                    if (j < 0 || j >= 128) continue;
                    int id = LEG_ID(primer_get(p, i, j, k));
                    if (id == B_FLOWING_LAVA || id == B_LAVA) lava = 1;
                    if (j == y0 - 1 || i == x0 || i == x1 - 1 || k == z0 || k == z1 - 1) continue;
                    j = y0;
                }
        if (lava) continue;
        for (int i = x0; i < x1; ++i) {
            double d13 = ((double)(i + cx * 16) + 0.5 - x) / d7;
            for (int k = z0; k < z1; ++k) {
                double d14 = ((double)(k + cz * 16) + 0.5 - z) / d7;
                for (int j = y1; j > y0; --j) {
                    double d15 = ((double)(j - 1) + 0.5 - y) / d8;
                    if (!(d15 > -0.7) || !(d13 * d13 + d15 * d15 + d14 * d14 < 1.0)) continue;
                    int id = LEG_ID(primer_get(p, i, j, k));
                    if (id != B_NETHERRACK && id != B_DIRT && id != B_GRASS) continue;
                    primer_set(p, i, j, k, 0);
                }
            }
        }
        if (room) break;
    }
}

static void hell_cave_recursive(ChunkGenerator *g, JRandom *rand, int chunk_x, int chunk_z, int cx, int cz, Primer *p) {
    int a = gr_int(rand, 10) + 1;
    int b = gr_int(rand, a) + 1;
    int count = gr_int(rand, b);
    if (gr_int(rand, 5) != 0) count = 0;
    for (int i = 0; i < count; i++) {
        double x = (double)(chunk_x * 16 + gr_int(rand, 16));
        double y = (double)gr_int(rand, 128);
        double z = (double)(chunk_z * 16 + gr_int(rand, 16));
        int tunnels = 1;
        if (gr_int(rand, 4) == 0) {
            int64_t s = gr_long(rand);
            float w = 1.0f + gr_float(rand) * 6.0f;
            hell_tunnel(g, s, cx, cz, p, x, y, z, w, 0.0f, 0.0f, -1, -1, 0.5);
            tunnels += gr_int(rand, 4);
        }
        for (int j = 0; j < tunnels; j++) {
            float yaw = gr_float(rand) * (PI_F * 2.0f);
            float pitch = (gr_float(rand) - 0.5f) * 2.0f / 8.0f;
            float fa = gr_float(rand) * 2.0f;
            float width = fa + gr_float(rand);
            int64_t s = gr_long(rand);
            hell_tunnel(g, s, cx, cz, p, x, y, z, width * 2.0f, yaw, pitch, 0, 0, 0.5);
        }
    }
}

void carve_hell_caves(ChunkGenerator *g, int cx, int cz, Primer *p) { mapgen_generate(g, cx, cz, p, hell_cave_recursive); }
