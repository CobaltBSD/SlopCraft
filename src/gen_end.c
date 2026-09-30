/* gen_end.c - ChunkGeneratorEnd of Minecraft 1.12.2: island terrain, outer islands, chorus plants, end gateways
 * and the BiomeEndDecorator obsidian spikes. */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

struct EndGen {
    NoiseOctaves lperlin1, lperlin2, perlin1, noise5, noise6;
    NoiseSimplex island;
    int spikes_ready;
    int64_t spikes_seed;
    struct { int x, z, radius, height, guarded; } spikes[10];
};

void end_init(ChunkGenerator *g) {
    EndGen *e = xcalloc(1, sizeof *e);
    g->end = e;
    g->sea_level = 63;
    jr_seed(&g->rand, g->seed);
    noise_octaves_init(&e->lperlin1, &g->rand, 16);
    noise_octaves_init(&e->lperlin2, &g->rand, 16);
    noise_octaves_init(&e->perlin1, &g->rand, 8);
    noise_octaves_init(&e->noise5, &g->rand, 10);
    noise_octaves_init(&e->noise6, &g->rand, 16);
    noise_simplex_init(&e->island, &g->rand);
    structs_init(g);
}

void end_free(ChunkGenerator *g) {
    structs_free(g);
    free(g->end);
    g->end = NULL;
}

/* ChunkGeneratorEnd.getIslandHeightValue */
static float island_height(EndGen *e, int n, int n2, int n3, int n4) {
    float f = (float)(n * 2 + n3);
    float f2 = (float)(n2 * 2 + n4);
    float f3 = 100.0f - (float)sqrt((double)(f * f + f2 * f2)) * 8.0f;
    if (f3 > 80.0f) f3 = 80.0f;
    if (f3 < -100.0f) f3 = -100.0f;
    for (int i = -12; i <= 12; ++i)
        for (int j = -12; j <= 12; ++j) {
            int64_t l = (int64_t)n + i;
            int64_t l2 = (int64_t)n2 + j;
            if (l * l + l2 * l2 <= 4096 || !(noise_simplex_value(&e->island, (double)l, (double)l2) < (double)-0.9f)) continue;
            float al = fabsf((float)l), al2 = fabsf((float)l2);
            float f4 = fmodf(al * 3439.0f + al2 * 147.0f, 13.0f) + 9.0f;
            f = (float)(n3 - i * 2);
            f2 = (float)(n4 - j * 2);
            float f5 = 100.0f - (float)sqrt((double)(f * f + f2 * f2)) * f4;
            if (f5 > 80.0f) f5 = 80.0f;
            if (f5 < -100.0f) f5 = -100.0f;
            if (f5 > f3) f3 = f5;
        }
    return f3;
}

Chunk *end_generate(ChunkGenerator *g, World *w, int cx, int cz) {
    jr_seed(&g->rand, jl_add(jl_mul((int64_t)cx, 341873128712LL), jl_mul((int64_t)cz, 132897987541LL)));
    Primer *p = xcalloc(1, sizeof *p);
    end_fill_primer(g, cx, cz, p);
    /* buildSurfaces only touches Blocks.STONE, which the End never contains: no-op - but Forge begins it with
     * ChunkGeneratorEvent.ReplaceBiomeBlocks, whose handlers may change the primer */
    if ((g_gen_event_mask & (1u << GEV_REPLACE_BIOME_BLOCKS)) && g_gen_replace_biome_blocks_hook)
        g_gen_replace_biome_blocks_hook(w, cx, cz, p);
    /* structs_generate is NOT called here: it only warms the structure start maps (it ignores the primer),
     * but it mutates them, does disk IO and reads live chunks, so it runs on the game thread in
     * world_get_chunk via gen_warm_structures, leaving this function a pure function of (seed, cx, cz). */
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    memset(c->biomes, BIOME_SKY, sizeof c->biomes);
    free(p);
    return c;
}

/* ChunkGeneratorEnd.setBlocksInChunk */
void end_fill_primer(ChunkGenerator *g, int cx, int cz, Primer *p) {
    EndGen *e = g->end;
    /* getHeights(n*2, 0, n2*2, 3, 33, 3) */
    double pnr[297], ar[297], br[297], buf[297];
    double d = 684.412 * 2.0;
    int x = cx * 2, z = cz * 2;
    /* Forge's ChunkGeneratorEvent.InitNoiseField first: a handler that denies the computation hands back the field */
    memset(buf, 0, sizeof buf);
    if (g->world && (g_gen_event_mask & (1u << GEV_INIT_NOISE_FIELD)) && g_gen_init_noise_field_hook
        && g_gen_init_noise_field_hook(g->world, buf, 297, x, 0, z, 3, 33, 3))
        goto set_blocks;
    noise_octaves_gen3(&e->perlin1, pnr, x, 0, z, 3, 33, 3, d / 80.0, 4.277575000000001, d / 80.0);
    noise_octaves_gen3(&e->lperlin1, ar, x, 0, z, 3, 33, 3, d, 684.412, d);
    noise_octaves_gen3(&e->lperlin2, br, x, 0, z, 3, 33, 3, d, 684.412, d);
    int idx = 0;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float f = island_height(e, x / 2, z / 2, i, j);
            for (int k = 0; k < 33; k++) {
                double d4 = ar[idx] / 512.0;
                double d5 = br[idx] / 512.0;
                double d6 = (pnr[idx] / 10.0 + 1.0) / 2.0;
                double d7 = d6 < 0.0 ? d4 : (d6 > 1.0 ? d5 : d4 + (d5 - d4) * d6);
                d7 -= 8.0;
                d7 += (double)f;
                if (k > 33 / 2 - 2) {
                    double d3 = (double)((float)(k - (33 / 2 - 2)) / 64.0f);
                    d3 = d3 < 0.0 ? 0.0 : d3 > 1.0 ? 1.0 : d3;
                    d7 = d7 * (1.0 - d3) + -3000.0 * d3;
                }
                if (k < 8) {
                    double d3 = (double)((float)(8 - k) / (8.0f - 1.0f));
                    d7 = d7 * (1.0 - d3) + -30.0 * d3;
                }
                buf[idx++] = d7;
            }
        }
set_blocks:
    /* setBlocksInChunk */
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            for (int k = 0; k < 32; k++) {
                double d2 = buf[((i + 0) * 3 + j + 0) * 33 + k];
                double d3 = buf[((i + 0) * 3 + j + 1) * 33 + k];
                double d4 = buf[((i + 1) * 3 + j + 0) * 33 + k];
                double d5 = buf[((i + 1) * 3 + j + 1) * 33 + k];
                double d6 = (buf[((i + 0) * 3 + j + 0) * 33 + k + 1] - d2) * 0.25;
                double d7 = (buf[((i + 0) * 3 + j + 1) * 33 + k + 1] - d3) * 0.25;
                double d8 = (buf[((i + 1) * 3 + j + 0) * 33 + k + 1] - d4) * 0.25;
                double d9 = (buf[((i + 1) * 3 + j + 1) * 33 + k + 1] - d5) * 0.25;
                for (int i2 = 0; i2 < 4; i2++) {
                    double d11 = d2, d12 = d3;
                    double d13 = (d4 - d2) * 0.125, d14 = (d5 - d3) * 0.125;
                    for (int i3 = 0; i3 < 8; i3++) {
                        double d16 = d11;
                        double d17 = (d12 - d11) * 0.125;
                        for (int i4 = 0; i4 < 8; i4++) {
                            primer_set(p, i3 + i * 8, i2 + k * 4, i4 + j * 8, d16 > 0.0 ? LEG(B_END_STONE, 0) : 0);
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
}

int end_is_island_chunk(ChunkGenerator *g, int cx, int cz) {
    return (int64_t)cx * cx + (int64_t)cz * cz > 4096 && island_height(g->end, cx, cz, 1, 1) >= 0.0f;
}

int end_island_height(ChunkGenerator *g, int cx, int cz, int a, int b) { return (int)island_height(g->end, cx, cz, a, b); }

/* WorldGenEndIsland */
static void end_island(World *w, JRandom *rand, int x, int y, int z) {
    float f = (float)(gr_int(rand, 3) + 4);
    int dy = 0;
    while (f > 0.5f) {
        int lo = mh_floor((double)-f), hi = mh_ceil((double)f);
        for (int i = lo; i <= hi; i++)
            for (int j = lo; j <= hi; j++) {
                if (!((float)(i * i + j * j) <= (f + 1.0f) * (f + 1.0f))) continue;
                gw_set(w, x + i, y + dy, z + j, LEG(B_END_STONE, 0), 2);
            }
        f = (float)((double)f - ((double)gr_int(rand, 2) + 0.5));
        --dy;
    }
}

static int chorus_neighbors_empty(World *w, int x, int y, int z, int except_dir) {
    static const int dx[4] = {0, 1, 0, -1}, dz[4] = {-1, 0, 1, 0};
    for (int i = 0; i < 4; i++) {
        if (i == except_dir) continue;
        if (!gw_is_air(w, x + dx[i], y, z + dz[i])) return 0;
    }
    return 1;
}

static void chorus_grow(World *w, int x, int y, int z, JRandom *rand, int ox, int oz, int max, int depth) {
    static const int dx[4] = {0, 1, 0, -1}, dz[4] = {-1, 0, 1, 0};
    int h = gr_int(rand, 4) + 1;
    if (depth == 0) ++h;
    for (int i = 0; i < h; i++) {
        if (!chorus_neighbors_empty(w, x, y + i + 1, z, -1)) return;
        gw_set(w, x, y + i + 1, z, LEG(B_CHORUS_PLANT, 0), 2);
    }
    int branched = 0;
    if (depth < 4) {
        int n = gr_int(rand, 4);
        if (depth == 0) ++n;
        for (int i = 0; i < n; i++) {
            int f = gr_int(rand, 4);
            int px = x + dx[f], py = y + h, pz = z + dz[f];
            if (abs(px - ox) >= max || abs(pz - oz) >= max || !gw_is_air(w, px, py, pz) || !gw_is_air(w, px, py - 1, pz) ||
                !chorus_neighbors_empty(w, px, py, pz, (f + 2) % 4))
                continue;
            branched = 1;
            gw_set(w, px, py, pz, LEG(B_CHORUS_PLANT, 0), 2);
            chorus_grow(w, px, py, pz, rand, ox, oz, max, depth + 1);
        }
    }
    if (!branched) gw_set(w, x, y + h, z, LEG(B_CHORUS_FLOWER, 5), 2);
}

/* WorldGenEndGateway */
static void end_gateway(World *w, int x, int y, int z) {
    for (int dz = -1; dz <= 1; dz++)
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int bx = dx == 0, by = dy == 0, bz = dz == 0, edge = abs(dy) == 2;
                uint16_t v;
                if (bx && by && bz) v = LEG(B_END_GATEWAY, 0);
                else if (by) v = 0;
                else if (edge && bx && bz) v = LEG(B_BEDROCK, 0);
                else if ((!bx && !bz) || edge) v = 0;
                else v = LEG(B_BEDROCK, 0);
                gw_set(w, x + dx, y + dy, z + dz, v, 2);
            }
}

void end_populate(ChunkGenerator *g, World *w, int cx, int cz) {
    EndGen *e = g->end;
    JRandom *r = &g->rand; /* not reseeded: continues from the last generateChunk */
    int bx = cx * 16, bz = cz * 16;
    gen_ev(GEV_POP_PRE, 0, w, r, cx, cz, 0, 0, 0, 0);     /* Forge's PopulateChunkEvent.Pre / Post around it */
    if (g->map_features) structs_generate_structure(g, w, r, cx, cz);
    /* biome.decorate(world, world.rand, pos): the End decorator runs on World.rand, not the generator Random (its
     * ores never match without stone; the spikes use it for the crystal's yaw) */
    biome_decorate(g, w, &w->rand, gw_biome(w, bx + 16, bz + 16), bx, bz);
    int64_t l = (int64_t)cx * cx + (int64_t)cz * cz;
    if (l > 4096) {
        float f = island_height(e, cx, cz, 1, 1);
        if (f < -20.0f && gr_int(r, 14) == 0) {
            int x = gr_int(r, 16) + 8, y = 55 + gr_int(r, 16), z = gr_int(r, 16) + 8;
            end_island(w, r, bx + x, y, bz + z);
            if (gr_int(r, 4) == 0) {
                x = gr_int(r, 16) + 8; y = 55 + gr_int(r, 16); z = gr_int(r, 16) + 8;
                end_island(w, r, bx + x, y, bz + z);
            }
        }
        if (island_height(e, cx, cz, 1, 1) > 40.0f) {
            int n = gr_int(r, 5);
            for (int i = 0; i < n; i++) {
                int x = gr_int(r, 16) + 8, z = gr_int(r, 16) + 8;
                int h = gw_height(w, bx + x, bz + z);
                if (h <= 0) continue;
                int y = h - 1;
                if (!gw_is_air(w, bx + x, y + 1, bz + z) || gw_id(w, bx + x, y, bz + z) != B_END_STONE) continue;
                gw_set(w, bx + x, y + 1, bz + z, LEG(B_CHORUS_PLANT, 0), 2);
                chorus_grow(w, bx + x, y + 1, bz + z, r, bx + x, bz + z, 8, 0);
            }
            if (gr_int(r, 700) == 0) {
                int x = gr_int(r, 16) + 8, z = gr_int(r, 16) + 8;
                int h = gw_height(w, bx + x, bz + z);
                if (h > 0) {
                    int y = h + 3 + gr_int(r, 7);
                    end_gateway(w, bx + x, y, bz + z);
                    /* TileEntityEndGateway.setExactPosition(spawnPoint): WorldProviderEnd.getSpawnCoordinate() */
                    Nbt *te = nbt_new(TAG_COMPOUND, NULL);
                    nbt_set_string(te, "id", "minecraft:end_gateway");
                    nbt_set_int(te, TAG_LONG, "Age", 0);
                    Nbt *exit = nbt_new(TAG_COMPOUND, "ExitPortal");
                    nbt_set_int(exit, TAG_INT, "X", 100);
                    nbt_set_int(exit, TAG_INT, "Y", 50);
                    nbt_set_int(exit, TAG_INT, "Z", 0);
                    nbt_add(te, exit);
                    nbt_set_int(te, TAG_BYTE, "ExactTeleport", 1);
                    gw_set_tile_nbt(w, bx + x, y, bz + z, te);
                    nbt_free(te);
                }
            }
        }
    }
    gen_ev(GEV_POP_POST, 0, w, r, cx, cz, 0, 0, 0, 0);
}

/* BiomeEndDecorator.getSpikesForWorld + WorldGenSpikes */
void end_spikes_decorate(ChunkGenerator *g, World *w, JRandom *rand, int bx, int bz) {
    EndGen *e = g->end;
    if (!e) return;
    if (!e->spikes_ready) {
        JRandom r;
        jr_seed(&r, g->seed);
        int64_t key = jr_next_long(&r) & 0xFFFF;
        int list[10];
        for (int i = 0; i < 10; i++) list[i] = i;
        jr_seed(&r, key);
        for (int i = 10; i > 1; i--) {
            int j = gr_int(&r, i);
            int t = list[i - 1];
            list[i - 1] = list[j];
            list[j] = t;
        }
        for (int i = 0; i < 10; i++) {
            e->spikes[i].x = jd2i(42.0 * cos(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
            e->spikes[i].z = jd2i(42.0 * sin(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
            e->spikes[i].radius = 2 + list[i] / 3;
            e->spikes[i].height = 76 + list[i] * 3;
            e->spikes[i].guarded = list[i] == 1 || list[i] == 2;
        }
        e->spikes_ready = 1;
    }
    for (int s = 0; s < 10; s++) {
        int cxs = e->spikes[s].x, czs = e->spikes[s].z, rad = e->spikes[s].radius, height = e->spikes[s].height;
        if (bx != ((cxs - rad) & -16) || bz != ((czs - rad) & -16)) continue;
        for (int x = cxs - rad; x <= cxs + rad; x++)
            for (int y = 0; y <= height + 10; y++)
                for (int z = czs - rad; z <= czs + rad; z++) {
                    double ddx = (double)x - (double)cxs, ddz = (double)z - (double)czs;
                    if (ddx * ddx + 0.0 + ddz * ddz <= (double)(rad * rad + 1) && y < height) {
                        gw_set(w, x, y, z, LEG(B_OBSIDIAN, 0), 2);
                        continue;
                    }
                    if (y <= 65) continue;
                    gw_set(w, x, y, z, 0, 2);
                }
        if (e->spikes[s].guarded) {
            for (int i = -2; i <= 2; i++)
                for (int j = -2; j <= 2; j++) {
                    if (abs(i) == 2 || abs(j) == 2) {
                        gw_set(w, cxs + i, height, czs + j, LEG(B_IRON_BARS, 0), 2);
                        gw_set(w, cxs + i, height + 1, czs + j, LEG(B_IRON_BARS, 0), 2);
                        gw_set(w, cxs + i, height + 2, czs + j, LEG(B_IRON_BARS, 0), 2);
                    }
                    gw_set(w, cxs + i, height + 3, czs + j, LEG(B_IRON_BARS, 0), 2);
                }
        }
        {   /* new EntityEnderCrystal (no beam target, not invulnerable) at the spike top, yaw rand.nextFloat() * 360 */
            float yaw = gr_float(rand) * 360.0f;
            Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_string(tag, "id", "minecraft:ender_crystal");
            Nbt *pos = nbt_new(TAG_LIST, "Pos");
            pos->list_type = TAG_DOUBLE;
            nbt_set_double(pos, TAG_DOUBLE, NULL, (double)((float)cxs + 0.5f));
            nbt_set_double(pos, TAG_DOUBLE, NULL, (double)(height + 1));
            nbt_set_double(pos, TAG_DOUBLE, NULL, (double)((float)czs + 0.5f));
            nbt_add(tag, pos);
            Nbt *rot = nbt_new(TAG_LIST, "Rotation");
            rot->list_type = TAG_FLOAT;
            nbt_set_double(rot, TAG_FLOAT, NULL, (double)yaw);
            nbt_set_double(rot, TAG_FLOAT, NULL, 0.0);
            nbt_add(tag, rot);
            nbt_set_int(tag, TAG_BYTE, "ShowBottom", 1);
            gw_spawn_entity_nbt(w, tag);
        }
        gw_set(w, cxs, height, czs, LEG(B_BEDROCK, 0), 2);
    }
}
