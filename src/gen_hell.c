/* gen_hell.c - ChunkGeneratorHell (the Nether) of Minecraft 1.12.2 and its population features
 * (WorldGenHellLava, WorldGenFire, WorldGenGlowStone1/2, quartz / magma ores, mushrooms). */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

struct HellGen {
    NoiseOctaves lperlin1, lperlin2, perlin1, slowsand_gravel, netherrack_exclusivity, scale, depth;
};

void hell_init(ChunkGenerator *g) {
    HellGen *h = xcalloc(1, sizeof *h);
    g->hell = h;
    g->sea_level = 63;
    jr_seed(&g->rand, g->seed);
    noise_octaves_init(&h->lperlin1, &g->rand, 16);
    noise_octaves_init(&h->lperlin2, &g->rand, 16);
    noise_octaves_init(&h->perlin1, &g->rand, 8);
    noise_octaves_init(&h->slowsand_gravel, &g->rand, 4);
    noise_octaves_init(&h->netherrack_exclusivity, &g->rand, 4);
    noise_octaves_init(&h->scale, &g->rand, 10);
    noise_octaves_init(&h->depth, &g->rand, 16);
    structs_init(g);
}

void hell_free(ChunkGenerator *g) {
    structs_free(g);
    free(g->hell);
    g->hell = NULL;
}

/* ChunkGeneratorHell.getHeights (5x17x5) */
static void hell_heights(HellGen *h, double *out, int x, int y, int z) {
    const int xs = 5, ys = 17, zs = 5;
    double pnr[425], ar[425], br[425];   /* not static: generation pool workers run this at the same time */
    noise_octaves_gen3(&h->perlin1, pnr, x, y, z, xs, ys, zs, 8.555150000000001, 34.2206, 8.555150000000001);
    noise_octaves_gen3(&h->lperlin1, ar, x, y, z, xs, ys, zs, 684.412, 2053.236, 684.412);
    noise_octaves_gen3(&h->lperlin2, br, x, y, z, xs, ys, zs, 684.412, 2053.236, 684.412);
    double col[17];
    for (int k = 0; k < ys; k++) {
        col[k] = cos((double)k * M_PI * 6.0 / (double)ys) * 2.0;
        double d3 = (double)k;
        if (k > ys / 2) d3 = (double)(ys - 1 - k);
        if (d3 < 4.0) {
            d3 = 4.0 - d3;
            col[k] = col[k] - d3 * d3 * d3 * 10.0;
        }
    }
    int idx = 0;
    for (int i = 0; i < xs; i++)
        for (int j = 0; j < zs; j++)
            for (int k = 0; k < ys; k++) {
                double d6 = col[k];
                double d7 = ar[idx] / 512.0;
                double d8 = br[idx] / 512.0;
                double d9 = (pnr[idx] / 10.0 + 1.0) / 2.0;
                double d10 = d9 < 0.0 ? d7 : (d9 > 1.0 ? d8 : d7 + (d8 - d7) * d9);
                d10 -= d6;
                if (k > ys - 4) {
                    double d5 = (double)((float)(k - (ys - 4)) / 3.0f);
                    d10 = d10 * (1.0 - d5) + -10.0 * d5;
                }
                out[idx++] = d10;
            }
}

Chunk *hell_generate(ChunkGenerator *g, World *w, int cx, int cz) {
    HellGen *h = g->hell;
    jr_seed(&g->rand, jl_add(jl_mul((int64_t)cx, 341873128712LL), jl_mul((int64_t)cz, 132897987541LL)));
    Primer *p = xcalloc(1, sizeof *p);
    /* prepareHeights: getHeights, which Forge begins with ChunkGeneratorEvent.InitNoiseField - a handler that denies
     * it hands back the field to use */
    double buf[425];
    memset(buf, 0, sizeof buf);
    if (!(g_gen_event_mask & (1u << GEV_INIT_NOISE_FIELD)) || !g_gen_init_noise_field_hook
        || !g_gen_init_noise_field_hook(w, buf, 425, cx * 4, 0, cz * 4, 5, 17, 5))
        hell_heights(h, buf, cx * 4, 0, cz * 4);
    int lava_level = g->sea_level / 2 + 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            for (int k = 0; k < 16; k++) {
                double d2 = buf[((i + 0) * 5 + j + 0) * 17 + k];
                double d3 = buf[((i + 0) * 5 + j + 1) * 17 + k];
                double d4 = buf[((i + 1) * 5 + j + 0) * 17 + k];
                double d5 = buf[((i + 1) * 5 + j + 1) * 17 + k];
                double d6 = (buf[((i + 0) * 5 + j + 0) * 17 + k + 1] - d2) * 0.125;
                double d7 = (buf[((i + 0) * 5 + j + 1) * 17 + k + 1] - d3) * 0.125;
                double d8 = (buf[((i + 1) * 5 + j + 0) * 17 + k + 1] - d4) * 0.125;
                double d9 = (buf[((i + 1) * 5 + j + 1) * 17 + k + 1] - d5) * 0.125;
                for (int i2 = 0; i2 < 8; i2++) {
                    double d11 = d2, d12 = d3;
                    double d13 = (d4 - d2) * 0.25, d14 = (d5 - d3) * 0.25;
                    for (int i3 = 0; i3 < 4; i3++) {
                        double d16 = d11;
                        double d17 = (d12 - d11) * 0.25;
                        for (int i4 = 0; i4 < 4; i4++) {
                            uint16_t v = 0;
                            if (k * 8 + i2 < lava_level) v = LEG(B_LAVA, 0);
                            if (d16 > 0.0) v = LEG(B_NETHERRACK, 0);
                            primer_set(p, i3 + i * 4, i2 + k * 8, i4 + j * 4, v);
                            d16 += d17;
                        }
                        d11 += d13;
                        d12 += d14;
                    }
                    d2 += d6;
                    d3 += d7;
                    d4 += d8;
                    d5 += d9;
                }
            }
    /* buildSurfaces, which Forge begins with ChunkGeneratorEvent.ReplaceBiomeBlocks */
    if (!(g_gen_event_mask & (1u << GEV_REPLACE_BIOME_BLOCKS)) || !g_gen_replace_biome_blocks_hook
        || g_gen_replace_biome_blocks_hook(w, cx, cz, p)) {
        int sea = g->sea_level + 1;
        double slowsand[256], gravel[256], depth[256];
        noise_octaves_gen3(&h->slowsand_gravel, slowsand, cx * 16, cz * 16, 0, 16, 16, 1, 0.03125, 0.03125, 1.0);
        noise_octaves_gen3(&h->slowsand_gravel, gravel, cx * 16, 109, cz * 16, 16, 1, 16, 0.03125, 1.0, 0.03125);
        noise_octaves_gen3(&h->netherrack_exclusivity, depth, cx * 16, cz * 16, 0, 16, 16, 1, 0.0625, 0.0625, 0.0625);
        JRandom *r = &g->rand;
        for (int i = 0; i < 16; i++)
            for (int j = 0; j < 16; j++) {
                int soul = slowsand[i + j * 16] + gr_double(r) * 0.2 > 0.0;
                int grav = gravel[i + j * 16] + gr_double(r) * 0.2 > 0.0;
                int n4 = jd2i(depth[i + j * 16] / 3.0 + 3.0 + gr_double(r) * 0.25);
                int n5 = -1;
                uint16_t top = LEG(B_NETHERRACK, 0), fill = LEG(B_NETHERRACK, 0);
                for (int k = 127; k >= 0; --k) {
                    int bedrock = k >= 127 - gr_int(r, 5);
                    if (!bedrock) bedrock = k <= gr_int(r, 5);
                    if (bedrock) {
                        primer_set(p, j, k, i, LEG(B_BEDROCK, 0));
                        continue;
                    }
                    uint16_t cur = primer_get(p, j, k, i);
                    if (cur == 0) {
                        n5 = -1;
                        continue;
                    }
                    if (LEG_ID(cur) != B_NETHERRACK) continue;
                    if (n5 == -1) {
                        if (n4 <= 0) {
                            top = 0;
                            fill = LEG(B_NETHERRACK, 0);
                        } else if (k >= sea - 4 && k <= sea + 1) {
                            top = LEG(B_NETHERRACK, 0);
                            fill = LEG(B_NETHERRACK, 0);
                            if (grav) {
                                top = LEG(B_GRAVEL, 0);
                                fill = LEG(B_NETHERRACK, 0);
                            }
                            if (soul) {
                                top = LEG(B_SOUL_SAND, 0);
                                fill = LEG(B_SOUL_SAND, 0);
                            }
                        }
                        if (k < sea && top == 0) top = LEG(B_LAVA, 0);
                        n5 = n4;
                        if (k >= sea - 1) primer_set(p, j, k, i, top);
                        else primer_set(p, j, k, i, fill);
                        continue;
                    }
                    if (n5 <= 0) continue;
                    --n5;
                    primer_set(p, j, k, i, fill);
                }
            }
    }
    if (gen_map_gens(g, w) & (1u << EVM_NETHER_CAVE)) g_gen_map_gen_carve_hook(w, EVM_NETHER_CAVE, cx, cz, p);
    else carve_hell_caves(g, cx, cz, p);
    /* structs_generate is NOT called here: it only warms the structure start maps (it ignores the primer),
     * but it mutates them, does disk IO and reads live chunks, so it runs on the game thread in
     * world_get_chunk via gen_warm_structures, leaving this function a pure function of (seed, cx, cz). */
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    memset(c->biomes, BIOME_HELL, sizeof c->biomes);
    /* ChunkGeneratorHell.generateChunk ends with chunk.resetRelightChecks(). The Nether has no sky light and
     * Chunk.checkLight does nothing without it, so the terrain's lava, fire and glowstone are lit only by the
     * relight sweep WorldServer.updateBlocks drives from this queue. */
    c->queued_light_checks = 0;
    free(p);
    return c;
}

/* WorldGenHellLava */
static void hell_lava(World *w, JRandom *rand, int x, int y, int z, int inside_rock) {
    if (gw_id(w, x, y + 1, z) != B_NETHERRACK) return;
    uint16_t s = gw_get(w, x, y, z);
    if (s != 0 && LEG_ID(s) != B_NETHERRACK) return;
    int rock = 0, air = 0;
    if (gw_id(w, x - 1, y, z) == B_NETHERRACK) rock++;
    if (gw_id(w, x + 1, y, z) == B_NETHERRACK) rock++;
    if (gw_id(w, x, y, z - 1) == B_NETHERRACK) rock++;
    if (gw_id(w, x, y, z + 1) == B_NETHERRACK) rock++;
    if (gw_id(w, x, y - 1, z) == B_NETHERRACK) rock++;
    if (gw_is_air(w, x - 1, y, z)) air++;
    if (gw_is_air(w, x + 1, y, z)) air++;
    if (gw_is_air(w, x, y, z - 1)) air++;
    if (gw_is_air(w, x, y, z + 1)) air++;
    if (gw_is_air(w, x, y - 1, z)) air++;
    if ((!inside_rock && rock == 4 && air == 1) || rock == 5) {
        gw_set(w, x, y, z, LEG(B_FLOWING_LAVA, 0), 2);
        gw_immediate_liquid_tick(w, x, y, z, B_FLOWING_LAVA, rand);
    }
}

/* WorldGenFire */
static void hell_fire(World *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 64; i++) {
        int a = gr_int(rand, 8), b = gr_int(rand, 8), c = gr_int(rand, 4), d = gr_int(rand, 4), e = gr_int(rand, 8), f = gr_int(rand, 8);
        int px = x + a - b, py = y + c - d, pz = z + e - f;
        if (!gw_is_air(w, px, py, pz) || gw_id(w, px, py - 1, pz) != B_NETHERRACK) continue;
        gw_set(w, px, py, pz, LEG(B_FIRE, 0), 2);
    }
}

/* WorldGenGlowStone1 / WorldGenGlowStone2 (identical in 1.12.2) */
static void hell_glowstone(World *w, JRandom *rand, int x, int y, int z) {
    if (!gw_is_air(w, x, y, z)) return;
    if (gw_id(w, x, y + 1, z) != B_NETHERRACK) return;
    gw_set(w, x, y, z, LEG(B_GLOWSTONE, 0), 2);
    static const int dx[6] = {0, 0, 0, 0, -1, 1}, dy[6] = {-1, 1, 0, 0, 0, 0}, dz[6] = {0, 0, -1, 1, 0, 0};
    for (int i = 0; i < 1500; i++) {
        int a = gr_int(rand, 8), b = gr_int(rand, 8), c = gr_int(rand, 12), d = gr_int(rand, 8), e = gr_int(rand, 8);
        int px = x + a - b, py = y - c, pz = z + d - e;
        if (!gw_is_air(w, px, py, pz)) continue;
        int n = 0;
        for (int f = 0; f < 6; f++) {
            if (gw_id(w, px + dx[f], py + dy[f], pz + dz[f]) == B_GLOWSTONE) ++n;
            if (n > 1) break;
        }
        if (n != 1) continue;
        gw_set(w, px, py, pz, LEG(B_GLOWSTONE, 0), 2);
    }
}

void hell_populate(ChunkGenerator *g, World *w, int cx, int cz) {
    JRandom *r = &g->rand; /* not reseeded in 1.12.2: continues from the last generateChunk */
    int bx = cx * 16, bz = cz * 16;
    /* Forge's events (gen_biome.h), where its patch to ChunkGeneratorHell.populate posts them */
    gen_ev(GEV_POP_PRE, 0, w, r, cx, cz, 0, 0, 0, 0);
    int biome = gw_biome(w, bx + 16, bz + 16);
    structs_generate_structure(g, w, r, cx, cz); /* ungated: only starts already in the map (see generateChunk) */
    if (gen_ev(GEV_POPULATE, EVP_NETHER_LAVA, w, r, cx, cz, 0, 0, 0, 0))
    for (int i = 0; i < 8; i++) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 120) + 4, z = gr_int(r, 16) + 8;
        hell_lava(w, r, bx + x, y, bz + z, 0);
    }
    if (gen_ev(GEV_POPULATE, EVP_FIRE, w, r, cx, cz, 0, 0, 0, 0))
    for (int i = 0;;) {
        int a = gr_int(r, 10) + 1;
        int lim = gr_int(r, a) + 1;
        if (!(i < lim)) break;
        int x = gr_int(r, 16) + 8, y = gr_int(r, 120) + 4, z = gr_int(r, 16) + 8;
        hell_fire(w, r, bx + x, y, bz + z);
        ++i;
    }
    if (gen_ev(GEV_POPULATE, EVP_GLOWSTONE, w, r, cx, cz, 0, 0, 0, 0)) {
    for (int i = 0;;) {
        int a = gr_int(r, 10) + 1;
        int lim = gr_int(r, a);
        if (!(i < lim)) break;
        int x = gr_int(r, 16) + 8, y = gr_int(r, 120) + 4, z = gr_int(r, 16) + 8;
        hell_glowstone(w, r, bx + x, y, bz + z);
        ++i;
    }
    for (int i = 0; i < 10; i++) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 128), z = gr_int(r, 16) + 8;
        hell_glowstone(w, r, bx + x, y, bz + z);
    }
    }
    gen_ev(GEV_POP_POST, 0, w, r, cx, cz, 0, 0, 0, 0);
    gen_ev(GEV_DEC_PRE, 0, w, r, cx, cz, 0, 0, 0, 0);
    if (gen_ev(GEV_DECORATE, EVD_SHROOM, w, r, cx, cz, 0, 0, 0, 0)) {
    if (gr_bool(r)) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 128), z = gr_int(r, 16) + 8;
        feature_bush(w, r, bx + x, y, bz + z, B_BROWN_MUSHROOM, 1);
    }
    if (gr_bool(r)) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 128), z = gr_int(r, 16) + 8;
        feature_bush(w, r, bx + x, y, bz + z, B_RED_MUSHROOM, 1);
    }
    }
    if (gen_ore_ev(EVO_QUARTZ, w, r, bx, bz, LEG(B_QUARTZ_ORE, 0), 14, MINABLE_NETHERRACK))
    for (int i = 0; i < 16; i++) {
        int x = gr_int(r, 16), y = gr_int(r, 108) + 10, z = gr_int(r, 16);
        feature_minable(w, r, bx + x, y, bz + z, LEG(B_QUARTZ_ORE, 0), 14, MINABLE_NETHERRACK);
    }
    int level = g->sea_level / 2 + 1;
    if (gen_ev(GEV_POPULATE, EVP_NETHER_MAGMA, w, r, cx, cz, 0, 0, 0, 0))
    for (int i = 0; i < 4; i++) {
        int x = gr_int(r, 16), y = level - 5 + gr_int(r, 10), z = gr_int(r, 16);
        feature_minable(w, r, bx + x, y, bz + z, LEG(B_MAGMA, 0), 33, MINABLE_NETHERRACK);
    }
    /* the second lava pass, moved by 8 with forge.cfg's fixVanillaCascading (MC-117810) */
    int off = g_gen_fix_vanilla_cascading ? 8 : 0;
    if (gen_ev(GEV_POPULATE, EVP_NETHER_LAVA2, w, r, cx, cz, 0, 0, 0, 0))
    for (int i = 0; i < 16; i++) {
        int x = gr_int(r, 16) + off, y = gr_int(r, 108) + 10, z = gr_int(r, 16) + off;
        hell_lava(w, r, bx + x, y, bz + z, 1);
    }
    biome_decorate(g, w, r, biome, bx, bz);
    gen_ev(GEV_DEC_POST, 0, w, r, cx, cz, 0, 0, 0, 0);
}
