/* oracle_engine.c - the engine's side of tests/oracle/Oracle.java: the same records, data files and saves, made by the
 * engine's generator and its real World (world.c: lighting, block logic, scheduled ticks, entities). Linked like the
 * unit tests against every engine object (tests/oracle/run.sh build); run from the project root.
 *
 *   oracle_engine final  SEED DIM TYPE CHUNKS OUT [FEATURES [OPTIONS]]   generateChunk -> records, stage 9
 *   oracle_engine stages SEED DIM TYPE IN OUT                            each stage of generateChunk run on VANILLA's
 *        input (the Oracle's ORACLE_STAGES records): 0 setBlocksInChunk; 1 the surface on vanilla's 0; 2 the caves on
 *        vanilla's 1; 3 the ravines on vanilla's 2 (Nether: 2, its caves on vanilla's 1)
 *   oracle_engine carve  SEED DIM TYPE cave|ravine|hell IN OUT         the carver alone on the primers of IN
 *   oracle_engine starts SEED DIM TYPE CHUNKS SAVEDIR                  world_create (its spawn search), then
 *        gen_warm_structures + gen_generate_chunk for every chunk, then the structure data files
 *   oracle_engine pop    SEED DIM TYPE CHUNKS SAVEDIR                  world_create, then world_get_chunk for every
 *        chunk in order, then the save. ORACLE_PREFETCH=N names the next N chunks to the generation pool first, as the
 *        PlayerChunkMap does (SC_GEN_WORKERS sets the workers): the result must not change. */
#include "world.h"
#include "block.h"
#include "item.h"
#include "assets.h"
#include "gen.h"
#include "gen_biome.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void world_prefetch_chunk(World *w, int cx, int cz);

static void put_record(FILE *f, int cx, int cz, int st, const uint16_t *d) {
    int32_t h[3] = {cx, cz, st};
    fwrite(h, 4, 3, f);
    fwrite(d, 2, 65536, f);
}

static void chunk_to_primer(const Chunk *c, uint16_t *d) {
    for (int x = 0; x < 16; x++)
        for (int z = 0; z < 16; z++)
            for (int y = 0; y < 256; y++) {
                const ChunkSection *s = c->sections[y >> 4];
                d[x << 12 | z << 8 | y] = s ? s->blocks[((y & 15) << 8) | (z << 4) | x] : 0;
            }
}

static void free_chunk(Chunk *c) {
    for (int s = 0; s < CHUNK_SECTIONS; s++) free(c->sections[s]);
    free(c);
}

static int read_chunks(const char *path, int **cx, int **cz) {
    FILE *in = fopen(path, "r");
    int n = 0, cap = 0, x, z;
    *cx = *cz = NULL;
    while (in && fscanf(in, "%d %d", &x, &z) == 2) {
        if (n == cap) {
            cap = cap ? cap * 2 : 256;
            *cx = xrealloc(*cx, sizeof(int) * (size_t)cap);
            *cz = xrealloc(*cz, sizeof(int) * (size_t)cap);
        }
        (*cx)[n] = x;
        (*cz)[n] = z;
        n++;
    }
    if (in) fclose(in);
    return n;
}

/* ChunkGeneratorOverworld.replaceBiomeBlocks on p (the chunk Random seeded as generateChunk seeds it) */
static void surface(ChunkGenerator *g, int cx, int cz, Primer *p) {
    jr_seed(&g->rand, jl_add(jl_mul((int64_t)cx, 341873128712LL), jl_mul((int64_t)cz, 132897987541LL)));
    int biomes[256];
    gen_provider_biomes(g, cx * 16, cz * 16, 16, 16, biomes);
    double depth[256];
    noise_perlin_region(&g->surface_noise, depth, (double)(cx * 16), (double)(cz * 16), 16, 16, 0.0625, 0.0625, 1.0, 0.5);
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            biome_gen_terrain_blocks(g, biomes[j + i * 16], g->seed, g->sea_level, &g->rand, p, cx * 16 + i, cz * 16 + j,
                                     depth[j + i * 16]);
}

/* the overworld World (with its spawn search) and, for another dimension, that dimension's World of the same save */
static World *make_world(int64_t seed, int dim, const char *type, const char *dir) {
    World *w0 = world_create(dir, "oracle", seed, 0, type);
    if (!w0 || dim == 0) return w0;
    world_save_all(w0);
    region_flush();
    return world_open(dir, dim);
}

int main(int argc, char **argv) {
    if (argc < 7) { fprintf(stderr, "usage: see tests/oracle/oracle_engine.c\n"); return 2; }
    const char *mode = argv[1];
    int64_t seed = strtoll(argv[2], NULL, 10);
    int dim = atoi(argv[3]);
    const char *type = argv[4];
    static uint16_t d[65536];
    blocks_init();
    item_init();
    assets_init(".");
    if (!strcmp(mode, "final")) {
        ChunkGenerator *g = gen_create(type, argc > 8 ? argv[8] : "", seed, dim, argc > 7 ? atoi(argv[7]) : 1);
        int *cx, *cz, n = read_chunks(argv[5], &cx, &cz);
        FILE *out = fopen(argv[6], "wb");
        for (int i = 0; i < n; i++) {
            Chunk *c = gen_generate_chunk_direct(g, NULL, cx[i], cz[i]);
            chunk_to_primer(c, d);
            put_record(out, cx[i], cz[i], 9, d);
            free_chunk(c);
        }
        fclose(out);
        return 0;
    }
    if (!strcmp(mode, "stages") || !strcmp(mode, "carve")) {
        int carve = !strcmp(mode, "carve");
        ChunkGenerator *g = gen_create(type, "", seed, dim, 1);
        FILE *in = fopen(argv[carve ? 6 : 5], "rb"), *out = fopen(argv[carve ? 7 : 6], "wb");
        if (!in || !out) return 1;
        int32_t h[3];
        Primer *p = xcalloc(1, sizeof *p);
        while (fread(h, 4, 3, in) == 3 && fread(p->data, 2, 65536, in) == 65536) {
            int cx = h[0], cz = h[1], st = h[2];
            if (carve) {
                if (!strcmp(argv[5], "cave")) carve_caves(g, cx, cz, p);
                else if (!strcmp(argv[5], "ravine")) carve_ravines(g, cx, cz, p);
                else carve_hell_caves(g, cx, cz, p);
                put_record(out, cx, cz, st, p->data);
            } else if (g->kind == GEN_OVERWORLD && st == 0) {
                Primer *q = xcalloc(1, sizeof *q);
                overworld_fill_primer(g, cx, cz, q);
                put_record(out, cx, cz, 0, q->data);
                free(q);
                surface(g, cx, cz, p);
                put_record(out, cx, cz, 1, p->data);
            } else if (g->kind == GEN_OVERWORLD && st == 1) {
                carve_caves(g, cx, cz, p);
                put_record(out, cx, cz, 2, p->data);
            } else if (g->kind == GEN_OVERWORLD && st == 2) {
                carve_ravines(g, cx, cz, p);
                put_record(out, cx, cz, 3, p->data);
            } else if (g->kind == GEN_HELL && st == 1) {
                carve_hell_caves(g, cx, cz, p);
                put_record(out, cx, cz, 2, p->data);
            }
        }
        fclose(out);
        return 0;
    }
    if (!strcmp(mode, "starts") || !strcmp(mode, "pop")) {
        int pop = !strcmp(mode, "pop");
        World *w = make_world(seed, dim, type, argv[6]);
        if (!w) return 1;
        int *cx, *cz, n = read_chunks(argv[5], &cx, &cz);
        const char *pf = getenv("ORACLE_PREFETCH");
        int prefetch = pf ? atoi(pf) : 0;
        for (int i = 0; i < n; i++) {
            if (!pop) {
                gen_warm_structures(w->generator, w, cx[i], cz[i]);
                free_chunk(gen_generate_chunk(w->generator, w, cx[i], cz[i]));
                continue;
            }
            if (prefetch > 0) {
                gen_prefetch_round(w->generator);
                for (int j = i; j < n && j < i + prefetch; j++) world_prefetch_chunk(w, cx[j], cz[j]);
            }
            world_get_chunk(w, cx[i], cz[i]);
        }
        world_save_all(w);
        region_flush();
        printf("oracle_engine: %s, %d chunks\n", mode, n);
        return 0;
    }
    fprintf(stderr, "unknown mode %s\n", mode);
    return 2;
}
