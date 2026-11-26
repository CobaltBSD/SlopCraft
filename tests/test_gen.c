/* test_gen.c - world generation tests without the block registry.
 * Links only gen_*.c + mathx.c + util.c + json.c + nbt.c + compress.c + zip.c + datafix.c + cpu.c + simd.c; the World / block-state functions the
 * generator needs are provided here by a minimal in-memory world that stores legacy (id << 4 | meta) values.
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/test_gen.exe tests/test_gen.c \
 *     src/gen.c src/gen_noise.c src/gen_layer.c src/gen_biome.c src/gen_overworld.c src/gen_carvers.c \
 *     src/gen_features.c src/gen_structures.c src/gen_flat.c src/gen_hell.c src/gen_end.c src/gen_pool.c \
 *     src/mathx.c src/util.c src/json.c src/nbt.c src/compress.c src/zip.c src/datafix.c src/cpu.c src/simd.c \
 *     -Itools/deps/include -Ltools/deps/lib -lz && ./build/test_gen.exe
 *   (datafix.c: templates go through the STRUCTURE data fixer like TemplateManager.readTemplateFromStream)
 * The structure section reads templates from the imported default resources (resources/assets/...) when present. */
#include "../src/gen.h"
#include "../src/gen_biome.h"
#include "../src/world.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ------------------------------------------------------------------ stubs for the linker */
BState block_state_from_legacy(int id, int meta) { return BS_MAKE(id, meta); }
BState bs_parse(const char *str) { (void)str; return BS_AIR; }                      /* templates need the registry */
/* templates: read from the imported default resources when they are present (as the game does); block states then
 * come from gen_block_id_from_name (meta 0) because bs_parse needs the block registry */
static int have_resources;   /* the default resources are imported */
uint8_t *assets_load(const char *ns, const char *path, size_t *len) {
    if (!have_resources) return NULL;
    char name[600];
    snprintf(name, sizeof name, "resources/assets/%s/%s", ns && *ns ? ns : "minecraft", path);
    return file_read(name, len);
}
int block_state_to_legacy(BState s, int *id) { if (id) *id = BS_ID(s); return BS_INDEX(s) & 15; }
Block *BLOCKS[4096];      /* empty registry: the debug world generator then only places its barrier floor */
int BLOCK_COUNT_MAX;
void section_recalc_refs(ChunkSection *s) {
    s->block_ref_count = 0;
    s->tick_ref_count = 0;
    for (int i = 0; i < 4096; i++) if (s->blocks[i]) s->block_ref_count++;
}
/* WorldEntitySpawner.performWorldGenSpawning: needs the entity registry, so it is a no-op here. It is the last
 * thing ChunkGeneratorOverworld.populate does with the populate random (the ice/snow pass below it draws
 * nothing), so skipping it cannot change any block the tests below look at. */
void entity_world_gen_spawning(World *w, int biome, int cx, int cz, JRandom *rand) {
    (void)w; (void)biome; (void)cx; (void)cz; (void)rand;
}
/* structure entity hooks: record what the generator asked for */
#define MAX_SPAWNED 4096
static struct {
    char name[40]; double x, y, z; int prof; char loot[64];
    float yaw; int facing, tx, ty, tz; int64_t uuid_most;   /* template entities */
} spawned[MAX_SPAWNED];
static int nspawned;
static int count_spawned(const char *name) {
    int n = 0;
    for (int i = 0; i < nspawned; i++) n += !strcmp(spawned[i].name, name);
    return n;
}
struct Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession) {
    (void)w;
    if (nspawned < MAX_SPAWNED) {
        snprintf(spawned[nspawned].name, sizeof spawned[0].name, "%s", name);
        spawned[nspawned].x = x; spawned[nspawned].y = y; spawned[nspawned].z = z;
        spawned[nspawned].prof = profession;
        spawned[nspawned].loot[0] = 0;
        nspawned++;
    }
    return NULL;
}
struct Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world);
int entity_spawn_template(World *w, const Nbt *tag, float yaw) {
    int i = nspawned;
    entity_create_from_nbt(w, tag, 0);
    if (i < nspawned) {
        spawned[i].yaw = yaw;
        spawned[i].facing = (int)nbt_int(tag, "Facing", -1);
        spawned[i].tx = (int)nbt_int(tag, "TileX", 0);
        spawned[i].ty = (int)nbt_int(tag, "TileY", 0);
        spawned[i].tz = (int)nbt_int(tag, "TileZ", 0);
        spawned[i].uuid_most = nbt_int(tag, "UUIDMost", 0);
    }
    return 1;
}
struct Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world) {
    (void)w; (void)add_to_world;
    const Nbt *pos = nbt_get(tag, "Pos");
    if (nspawned < MAX_SPAWNED) {
        const char *id = nbt_string(tag, "id", "?");
        if (!strncmp(id, "minecraft:", 10)) id += 10;
        snprintf(spawned[nspawned].name, sizeof spawned[0].name, "%s", id);
        snprintf(spawned[nspawned].loot, sizeof spawned[0].loot, "%s", nbt_string(tag, "LootTable", ""));
        if (pos && pos->count == 3) {
            spawned[nspawned].x = pos->children[0]->v.d;
            spawned[nspawned].y = pos->children[1]->v.d;
            spawned[nspawned].z = pos->children[2]->v.d;
        }
        spawned[nspawned].prof = -1;
        nspawned++;
    }
    return NULL;
}

/* ------------------------------------------------------------------ fake world */
#define HCAP 65536
static Chunk *table[HCAP];
static long chunks_generated, blocks_set;

static uint32_t hsh(int cx, int cz) { return ((uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u) & (HCAP - 1); }

Chunk *world_get_chunk_if_loaded(World *w, int cx, int cz) {
    (void)w;
    for (Chunk *c = table[hsh(cx, cz)]; c; c = c->hash_next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

static void fake_heightmap(Chunk *c) {
    for (int x = 0; x < 16; x++)
        for (int z = 0; z < 16; z++) {
            int h = 0;
            for (int y = 255; y >= 0; y--) {
                ChunkSection *s = c->sections[y >> 4];
                uint16_t v = s ? s->blocks[((y & 15) << 8) | (z << 4) | x] : 0;
                if (v && gen_light_opacity(v >> 4) != 0) { h = y + 1; break; }
            }
            c->height_map[(z << 4) | x] = h;
        }
}

Chunk *world_get_chunk(World *w, int cx, int cz) {
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (c) return c;
    gen_warm_structures(w->generator, w, cx, cz);   /* as world.c does: the structure half runs before generation */
    c = gen_generate_chunk(w->generator, w, cx, cz);
    chunks_generated++;
    c->loaded = 1;
    uint32_t h = hsh(cx, cz);
    c->hash_next = table[h];
    table[h] = c;
    fake_heightmap(c);
    gen_populate_around(w->generator, w, cx, cz);
    return c;
}

int world_set_state(World *w, int x, int y, int z, BState s, int flags) {
    (void)flags;
    if (y < 0 || y >= 256) return 0;
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    ChunkSection *sec = c->sections[y >> 4];
    if (!sec) {
        sec = c->sections[y >> 4] = xcalloc(1, sizeof *sec);
        sec->y_base = (y >> 4) << 4;
    }
    int id;
    int meta = block_state_to_legacy(s, &id);
    sec->blocks[((y & 15) << 8) | ((z & 15) << 4) | (x & 15)] = (uint16_t)((id << 4) | meta);
    blocks_set++;
    int col = ((z & 15) << 4) | (x & 15);
    if (id && gen_light_opacity(id) && y + 1 > c->height_map[col]) c->height_map[col] = y + 1;
    return 1;
}

void world_check_light(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; }
void world_chunk_set_skylight_updated(World *w, Chunk *c) { (void)w; (void)c; }
void tile_spawner_mark_new(Nbt *t) { (void)t; }   /* tileentity.c: a new spawner's potentialSpawns link */
/* world.c: a template's registry numbers through the save's id maps - this world has none, so they stay */
void world_regids_template_translate(World *w, Nbt *root, int to_world) { (void)w; (void)root; (void)to_world; }

int world_get_height(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? c->height_map[((z & 15) << 4) | (x & 15)] : 0;
}

int world_get_light_for(World *w, LightType t, int x, int y, int z) {
    if (t == LIGHT_BLOCK) return 0;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 15;
    return y >= c->height_map[((z & 15) << 4) | (x & 15)] ? 15 : 0;
}

static void world_reset(void) {
    for (int i = 0; i < HCAP; i++) {
        Chunk *c = table[i];
        while (c) {
            Chunk *n = c->hash_next;
            for (int s = 0; s < 16; s++) free(c->sections[s]);
            nbt_free(c->tile_entities_nbt);
            free(c);
            c = n;
        }
        table[i] = NULL;
    }
}

static uint16_t chunk_block(const Chunk *c, int x, int y, int z) {
    const ChunkSection *s = c->sections[y >> 4];
    return s ? s->blocks[((y & 15) << 8) | (z << 4) | x] : 0;
}

static uint32_t chunk_hash(const Chunk *c) {
    uint32_t h = 2166136261u;
    for (int y = 0; y < 256; y++)
        for (int z = 0; z < 16; z++)
            for (int x = 0; x < 16; x++) {
                uint16_t v = chunk_block(c, x, y, z);
                h = (h ^ (v & 0xFF)) * 16777619u;
                h = (h ^ (v >> 8)) * 16777619u;
            }
    for (int i = 0; i < 256; i++) h = (h ^ c->biomes[i]) * 16777619u;
    return h;
}

static void dump_column(const Chunk *c, int x, int z) {
    printf("  column (%d,%d) biome %d (%s):", c->cx * 16 + x, c->cz * 16 + z, c->biomes[(z << 4) | x],
           gen_biome_name(c->biomes[(z << 4) | x]));
    int top = 0;
    for (int y = 255; y >= 0; y--) if (chunk_block(c, x, y, z)) { top = y; break; }
    printf(" top y=%d\n   ", top);
    for (int y = top; y >= 0 && y > top - 12; y--) {
        uint16_t v = chunk_block(c, x, y, z);
        printf(" %d:%d:%d", y, v >> 4, v & 15);
    }
    printf("\n");
}

static int count_id(const Chunk *c, int id) {
    int n = 0;
    for (int y = 0; y < 256; y++)
        for (int z = 0; z < 16; z++)
            for (int x = 0; x < 16; x++) if ((chunk_block(c, x, y, z) >> 4) == id) n++;
    return n;
}

/* ------------------------------------------------------------------ MapGenStructureData / MapGenStructureIO */
static const Nbt *sio_child(const Nbt *start, int i) {
    const Nbt *l = nbt_get(start, "Children");
    return l && l->type == TAG_LIST && i >= 0 && i < l->count ? l->children[i] : NULL;
}
static int sio_nchildren(const Nbt *start) {
    const Nbt *l = nbt_get(start, "Children");
    return l && l->type == TAG_LIST ? l->count : 0;
}
static const int32_t *sio_bb(const Nbt *t) {
    const Nbt *b = nbt_get(t, "BB");
    return b && b->type == TAG_INT_ARRAY && b->count == 6 ? b->ints : NULL;
}
static int sio_type(const Nbt *t, const char *k) { const Nbt *c = nbt_get(t, k); return c ? (int)c->type : -1; }
static int sio_is(const Nbt *piece, const char *id) { return piece && !strcmp(nbt_string(piece, "id", ""), id); }
/* the compound's keys in stored order, joined with spaces */
static void sio_keys(const Nbt *t, char *out, size_t n) {
    out[0] = 0;
    for (int i = 0; t && i < t->count; i++) {
        if (strlen(out) + strlen(t->children[i]->name) + 2 >= n) break;
        if (i) strcat(out, " ");
        strcat(out, t->children[i]->name);
    }
}
static int sio_same_bytes(const Nbt *a, const Nbt *b) {
    if (!a || !b) return 0;
    size_t la = 0, lb = 0;
    uint8_t *ba = nbt_serialize(a, &la), *bb = nbt_serialize(b, &lb);
    int same = la == lb && !memcmp(ba, bb, la);
    free(ba);
    free(bb);
    return same;
}
/* the start nearest to (ccx, ccz) within 8 chunks */
static Nbt *sio_find_start(ChunkGenerator *g, const char *name, int ccx, int ccz, int *ocx, int *ocz) {
    for (int r = 0; r <= 8; r++)
        for (int dx = -r; dx <= r; dx++)
            for (int dz = -r; dz <= r; dz++) {
                if (abs(dx) != r && abs(dz) != r) continue;
                Nbt *t = structs_start_nbt(g, name, ccx + dx, ccz + dz);
                if (t) { *ocx = ccx + dx; *ocz = ccz + dz; return t; }
            }
    return NULL;
}

/* One run over the area around chunk (ccx, ccz): the centre chunk's terrain first (it creates every start within 8
 * chunks, MapGenStructure.generate), optionally every start then replaced by its NBT round trip, then the (2R+1)^2
 * area loaded and populated. Records the inner chunk hashes, the structure entities and the start's tags. */
typedef struct {
    uint32_t hash[32 * 32];
    long prismarine;
    int nspawned, villagers, reloaded, mismatches, scx, scz;
    Nbt *fresh, *after;
} SioRun;
static void sio_run(World *w, int dim, const char *name, int ccx, int ccz, int R, int reload, SioRun *out) {
    memset(out, 0, sizeof *out);
    ChunkGenerator *g = gen_create("default", "", 1234567890123LL, dim, 1);
    w->generator = g;
    w->dimension = dim;
    nspawned = 0;
    gen_warm_structures(g, w, ccx, ccz);   /* the structure half of generateChunk (world.c does this too) */
    Chunk *c = gen_generate_chunk(g, w, ccx, ccz);
    for (int s = 0; s < 16; s++) free(c->sections[s]);
    nbt_free(c->tile_entities_nbt);
    free(c);
    out->fresh = sio_find_start(g, name, ccx, ccz, &out->scx, &out->scz);
    if (reload) out->reloaded = structs_debug_reload_starts(g, &out->mismatches);
    for (int cx = ccx - R; cx <= ccx + R; cx++)
        for (int cz = ccz - R; cz <= ccz + R; cz++) world_get_chunk(w, cx, cz);
    int k = 0;
    for (int cx = ccx - R + 1; cx < ccx + R; cx++)
        for (int cz = ccz - R + 1; cz < ccz + R; cz++) {
            Chunk *ch = world_get_chunk_if_loaded(w, cx, cz);
            out->hash[k++] = chunk_hash(ch);
            out->prismarine += count_id(ch, B_PRISMARINE) + count_id(ch, B_SEA_LANTERN);
        }
    out->nspawned = nspawned;
    out->villagers = count_spawned("villager") + count_spawned("zombie_villager");
    if (out->fresh) out->after = structs_start_nbt(g, name, out->scx, out->scz);
    world_reset();
    gen_destroy(g);
    w->dimension = 0;
}

/* ------------------------------------------------------------------ oracle taken from real vanilla 1.12.2 saves
 * Every row below was read out of a region file the vanilla 1.12.2 client wrote (worlds in the user's own saves),
 * with tests/oracle/genverify.c --emit-oracle. Only the two things a saved chunk records that nothing after generation
 * can change are pinned:
 *   biome_hash    Chunk.blockBiomeArray, written once by ChunkGenerator*.generateChunk and never again
 *   bedrock_hash  which of the 256*5 cells at y 0..4 are bedrock. Biome.generateBiomeTerrain draws
 *                 rand.nextInt(5) per column per y from the chunk-seeded Random, and nothing in populate
 *                 replaces bedrock, so this pins the terrain Random's seeding and the bedrock pass.
 * Both are reproducible from gen_provider_biomes / gen_generate_chunk, so no populate is needed and no
 * world-simulation effect (fluid flow, falling blocks, leaf decay) can reach them.
 * tests/oracle/genverify.c verified these over the whole of those worlds: 2.2 million biome cells and 6.1 million
 * bedrock candidates matched vanilla exactly. A change to the biome layer stack, the noise field's chunk seeding
 * or the surface builder moves one of these hashes. */
typedef struct { int64_t seed; int dim, cx, cz; uint32_t biome_hash, bedrock_hash; } VanillaChunk;
static const VanillaChunk VANILLA[] = {
    {7490535728224015589LL, 0, 0, 0, 0x59e88dc5u, 0xe9889681u},
    {7490535728224015589LL, 0, 19, 6, 0xf0a352c5u, 0x8f672dd8u},
    {7490535728224015589LL, 0, 6, 13, 0xbda3695bu, 0x500fd4e8u},
    {7490535728224015589LL, 0, 25, 19, 0x2f7815c5u, 0xfc80849du},
    {7490535728224015589LL, 0, 12, 26, 0x37091ac5u, 0x2fd3f17bu},
    {7490535728224015589LL, 0, 31, -16, 0x2f7815c5u, 0x40e3bf8bu},
    {7490535728224015589LL, 0, 18, -9, 0x640c65b9u, 0xede7ce4au},
    {7490535728224015589LL, 0, 5, -2, 0x1fffae25u, 0xe0dc2288u},
    /* (seed 444526517861560597 chunk 8,10 is deliberately not here: a dungeon's WorldGenDungeons.setBlockToAir
     * carved into its bedrock layer during populate, so its saved mask is not pure terrain any more. When adding
     * rows from --emit-oracle, drop any that fail here for that reason rather than "fixing" the generator.) */
    {444526517861560597LL, 0, 9, 12, 0x78d762c5u, 0xe451962eu},
    {444526517861560597LL, 0, 13, 13, 0x37d9e539u, 0x4e48fcd6u},
    {-629113658467158560LL, 0, 0, 0, 0x083236d3u, 0x745ba9cbu},
    {-629113658467158560LL, 0, 6, 13, 0x7d419dc5u, 0x76682067u},
    {-629113658467158560LL, 0, 13, 26, 0x7d419dc5u, 0xa834581cu},
    {-629113658467158560LL, 0, 18, -10, 0xbdc4a4c7u, 0x685a2510u},
    {7490535728224015589LL, -1, 0, 0, 0x614891c5u, 0x589b750du},
    {7490535728224015589LL, -1, 5, 9, 0x614891c5u, 0x0252d425u},
    {7490535728224015589LL, -1, 0, -4, 0x614891c5u, 0xad11775au},
    {7490535728224015589LL, 1, 0, 0, 0x40ebc2c5u, 0x09d6a1c5u},
    {7490535728224015589LL, 1, 0, -11, 0x40ebc2c5u, 0x09d6a1c5u},
    {7490535728224015589LL, 1, -14, 11, 0x40ebc2c5u, 0x09d6a1c5u},
};

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

/* ------------------------------------------------------------------ vanilla fixtures
 * Expected values computed by Mojang's own 1.12.2 code: the unpatched client jar, remapped and run headless with a
 * WorldServer of its own (no Forge patch, no engine code involved), on the same seeds and inputs - tests/oracle
 * (run.sh gen for the chunks, run.sh fixtures for the trees and fossils, run.sh starts for the starts' data files).
 * Each pins a place where the engine was found to differ from it, and now does not. FNV-1a, y outermost, then z,
 * then x, over legacy values (low byte, high byte) for whole chunks and over block ids alone for the boxes below:
 * this test's world has
 * no block registry, so template states carry no properties here, and no block logic (BlockLeaves.breakBlock marks
 * the leaves a trunk replaces for a decay check). */
static uint32_t box_hash(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    uint32_t h = 2166136261u;
    for (int y = y0; y <= y1; y++)
        for (int z = z0; z <= z1; z++)
            for (int x = x0; x <= x1; x++) {
                uint16_t v = gw_get(w, x, y, z) >> 4;
                h = (h ^ (v & 0xFF)) * 16777619u;
                h = (h ^ (v >> 8)) * 16777619u;
            }
    return h;
}

/* NoiseGeneratorImproved.populateNoiseArray (3D) and NoiseGeneratorOctaves.generateNoiseOctaves exactly as vanilla
 * writes them, as the reference for gen_noise.c, whose 3D case is reorganised and has SIMD tails (src/cpu.c picks
 * them; SC_SIMD=none / sse2 / avx runs this test on each). Every double must agree, not just come close. */
static double ref_lerp(double t, double a, double b) { return a + t * (b - a); }
static double ref_grad(int h, double x, double y, double z) {
    static const double GX[16] = {1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0, 1, 0, -1, 0};
    static const double GY[16] = {1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1, 1, -1, 1, -1};
    static const double GZ[16] = {0, 0, 0, 0, 1, 1, -1, -1, 1, 1, -1, -1, 0, 1, 0, -1};
    h &= 15;
    return GX[h] * x + GY[h] * y + GZ[h] * z;
}
static void ref_octaves3(const NoiseOctaves *o, double *arr, int x, int y, int z, int xs, int ys, int zs, double sx, double sy, double sz) {
    memset(arr, 0, sizeof(double) * (size_t)xs * (size_t)ys * (size_t)zs);
    double amp = 1.0;
    for (int oc = 0; oc < o->count; oc++) {
        const NoiseImproved *g = &o->gen[oc];
        const int *p = g->p;
        double ox = (double)x * amp * sx, oy = (double)y * amp * sy, oz = (double)z * amp * sz;
        int64_t lx = mh_lfloor(ox), lz = mh_lfloor(oz);
        ox -= (double)lx; oz -= (double)lz;
        lx %= 16777216LL; lz %= 16777216LL;
        ox += (double)lx; oz += (double)lz;
        double ssx = sx * amp, ssy = sy * amp, ssz = sz * amp, inv = 1.0 / amp;
        int idx = 0, last_py = -1, aa = 0, ab = 0, ba = 0, bb = 0;
        double l1 = 0, l2 = 0, l3 = 0, l4 = 0;
        for (int i = 0; i < xs; i++) {
            double dx = ox + (double)i * ssx + g->xo;
            int ix = jd2i(dx); if (dx < (double)ix) --ix;
            int px = ix & 255; dx -= (double)ix;
            double fx = dx * dx * dx * (dx * (dx * 6.0 - 15.0) + 10.0);
            for (int j = 0; j < zs; j++) {
                double dz = oz + (double)j * ssz + g->zo;
                int iz = jd2i(dz); if (dz < (double)iz) --iz;
                int pz = iz & 255; dz -= (double)iz;
                double fz = dz * dz * dz * (dz * (dz * 6.0 - 15.0) + 10.0);
                for (int k = 0; k < ys; k++) {
                    double dy = oy + (double)k * ssy + g->yo;
                    int iy = jd2i(dy); if (dy < (double)iy) --iy;
                    int py = iy & 255; dy -= (double)iy;
                    double fy = dy * dy * dy * (dy * (dy * 6.0 - 15.0) + 10.0);
                    if (k == 0 || py != last_py) {
                        last_py = py;
                        int a = p[px] + py; aa = p[a] + pz; ab = p[a + 1] + pz;
                        int b = p[px + 1] + py; ba = p[b] + pz; bb = p[b + 1] + pz;
                        l1 = ref_lerp(fx, ref_grad(p[aa], dx, dy, dz), ref_grad(p[ba], dx - 1.0, dy, dz));
                        l2 = ref_lerp(fx, ref_grad(p[ab], dx, dy - 1.0, dz), ref_grad(p[bb], dx - 1.0, dy - 1.0, dz));
                        l3 = ref_lerp(fx, ref_grad(p[aa + 1], dx, dy, dz - 1.0), ref_grad(p[ba + 1], dx - 1.0, dy, dz - 1.0));
                        l4 = ref_lerp(fx, ref_grad(p[ab + 1], dx, dy - 1.0, dz - 1.0), ref_grad(p[bb + 1], dx - 1.0, dy - 1.0, dz - 1.0));
                    }
                    double v = ref_lerp(fz, ref_lerp(fy, l1, l2), ref_lerp(fy, l3, l4));
                    arr[idx] = arr[idx] + v * inv;
                    idx++;
                }
            }
        }
        amp /= 2.0;
    }
}

static void test_noise_identity(void) {
    NoiseOctaves o;
    JRandom r, q;
    jr_seed(&r, 1234567);
    noise_octaves_init(&o, &r, 16);
    jr_seed(&q, 99);
    static double a[40 * 17 * 17], b[40 * 17 * 17];
    int bad = 0, calls = 0;
    for (int t = 0; t < 3000; t++) {
        int xs = 1 + jr_next_int_n(&q, 17), ys = 2 + jr_next_int_n(&q, 39), zs = 1 + jr_next_int_n(&q, 17);
        int big = jr_next_int_n(&q, 4) == 0;
        int x = jr_next_int_n(&q, big ? 2000000000 : 20000) - (big ? 1000000000 : 10000);
        int y = jr_next_int_n(&q, 600) - 300;
        int z = jr_next_int_n(&q, big ? 2000000000 : 20000) - (big ? 1000000000 : 10000);
        double sx = jr_next_double(&q) * (jr_next_bool(&q) ? 1000.0 : 1.0);
        double sy = jr_next_double(&q) * (jr_next_bool(&q) ? 3000.0 : 1.0);
        double sz = jr_next_double(&q) * (jr_next_bool(&q) ? 1000.0 : 1.0);
        if (t < 50) { xs = 5; ys = 33; zs = 5; x = t * 4; z = -t * 4; y = 0; sx = sz = 684.412; sy = t & 1 ? 684.412 : 684.412 / 160.0; }
        noise_octaves_gen3(&o, a, x, y, z, xs, ys, zs, sx, sy, sz);
        ref_octaves3(&o, b, x, y, z, xs, ys, zs, sx, sy, sz);
        calls++;
        if (memcmp(a, b, sizeof(double) * (size_t)(xs * ys * zs))) bad++;
    }
    printf("noise: %d octave calls against vanilla's loop, %d differ\n", calls, bad);
    CHECK(bad == 0);
}

static void test_vanilla_fixtures(void) {
    /* 0. getBlockFaceShape(UP) == SOLID, which BlockSnow.canPlaceBlockAt asks of the block under a snow layer the
     *    generator's freeze pass places: BlockPistonBase is SOLID retracted or on the side it faces away from,
     *    BlockPistonExtension on the side it faces, BlockTrapDoor on top when it is the top half and closed */
    CHECK(gen_face_up_solid(33, 1) && gen_face_up_solid(29, 8 | 0) && !gen_face_up_solid(33, 8 | 1));
    CHECK(gen_face_up_solid(34, 1) && !gen_face_up_solid(34, 0) && !gen_face_up_solid(34, 2));
    CHECK(gen_face_up_solid(96, 8) && gen_face_up_solid(167, 8 | 3) && !gen_face_up_solid(96, 8 | 4) && !gen_face_up_solid(96, 0));
    /* 1. The terrain of the chunk the Forge route left uncarved (seed 12345, chunk -13,10: vanilla's MapGenCaves carves
     *    1958 blocks of it between y 11 and 50) and its neighbours, as ChunkGeneratorOverworld.generateChunk leaves it.
     *    The engine's carvers matched vanilla's here all along; the Forge route's peer World answered seed 0 while the
     *    world was still being created (world.h g_world_creating). */
    static const struct { int cx, cz; uint32_t hash; } CAVES[] = {
        {-13, 10, 0x36a58cb5u}, {-13, 9, 0x86b6abd5u}, {-12, 10, 0xa2a26eb5u}, {-14, 10, 0x1b785b45u},
    };
    World *w = xcalloc(1, sizeof *w);
    w->dimension = 0;
    w->has_sky_light = 1;
    w->info.seed = 12345;
    ChunkGenerator *g = gen_create("default", "", 12345, 0, 1);
    w->generator = g;
    for (int i = 0; i < (int)(sizeof CAVES / sizeof CAVES[0]); i++) {
        Chunk *c = gen_generate_chunk(g, w, CAVES[i].cx, CAVES[i].cz);
        uint32_t h = 2166136261u;
        for (int y = 0; y < 256; y++)
            for (int z = 0; z < 16; z++)
                for (int x = 0; x < 16; x++) {
                    uint16_t v = chunk_block(c, x, y, z);
                    h = (h ^ (v & 0xFF)) * 16777619u;
                    h = (h ^ (v >> 8)) * 16777619u;
                }
        if (h != CAVES[i].hash) printf("  vanilla fixture: caves of chunk %d,%d hash %08x, vanilla %08x\n", CAVES[i].cx, CAVES[i].cz, h, CAVES[i].hash);
        CHECK(h == CAVES[i].hash);
        for (int s = 0; s < 16; s++) free(c->sections[s]);
        free(c);
    }
    gen_destroy(g);

    /* 2. On a bare superflat world (bedrock, two dirt, grass): three big trees from the one shared WorldGenBigTree
     *    (Biome.BIG_TREE_FEATURE, so this must run before anything else grows one: its heightLimit carries over, as in
     *    vanilla), whose first foliage node is basePos.up(heightLimit - leafDistanceLimit), not the trunk top; four
     *    and four fossils, one per rotation (Template.getZeroPositionWithTransform takes 1 off both sizes whatever the
     *    mirror). */
    w->info.seed = 12345;
    g = gen_create("flat", "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;", 12345, 0, 0);
    w->generator = g;
    for (int x = -2; x <= 40; x++)
        for (int z = -2; z <= 12; z++) world_get_chunk(w, x, z);
    static const uint32_t TREES[3] = {0x80d01108u, 0x705d192bu, 0xccff01f2u};
    for (int k = 0; k < 3; k++) {
        JRandom r;
        jr_seed(&r, k + 1);
        int ok = feature_tree(w, &r, 8, 4, 8 + 48 * k, 1 /* TREE_BIG */, 0, 0, 0);
        uint32_t h = box_hash(w, -8, 0, -8 + 48 * k, 24, 40, 24 + 48 * k);
        if (h != TREES[k]) printf("  vanilla fixture: big tree %d (%d) hash %08x, vanilla %08x\n", k, ok, h, TREES[k]);
        CHECK(ok && h == TREES[k]);
    }
    if (have_resources) {
        static const struct { int cx; uint32_t hash; } FOSSILS[] = {
            {20, 0x1ad8ce9du}, {21, 0x45703285u}, {22, 0x73559eb5u}, {28, 0x0cf29d45u},   /* rotations 1, 2, 0, 3 */
        };
        for (int i = 0; i < 4; i++) {
            gen_fossil(w, 12345, FOSSILS[i].cx * 16, 0);
            uint32_t h = box_hash(w, FOSSILS[i].cx * 16, 0, 0, FOSSILS[i].cx * 16 + 15, 40, 15);
            if (h != FOSSILS[i].hash) printf("  vanilla fixture: fossil in chunk %d,0 hash %08x, vanilla %08x\n", FOSSILS[i].cx, h, FOSSILS[i].hash);
            CHECK(h == FOSSILS[i].hash);
        }
    }
    world_reset();
    gen_destroy(g);

    /* 3. Structure starts as MapGenStructureData stores them (the raw NBT of Features/[x,z]): End cities and mansions
     *    stand on ChunkPrimer.findGroundBlockIdx, which vanilla reads one column along z and one block off. */
    static const struct { int64_t seed; int dim; const char *name; int cx, cz; uint32_t hash; size_t len; } STARTS[] = {
        {99, 1, "EndCity", 63, 23, 0xbb39cfdfu, 9908},
        {99, 1, "EndCity", -33, 62, 0x97ad6174u, 1439},
        {12345, 0, "Mansion", -699, 530, 0x76fe7cbbu, 83645},
        {-4172144997902289642LL, 0, "Mansion", -304, 1154, 0x6d2b4fdau, 87606},
    };
    for (int i = 0; have_resources && i < (int)(sizeof STARTS / sizeof STARTS[0]); i++) {
        g = gen_create("default", "", STARTS[i].seed, STARTS[i].dim, 1);
        w->generator = g;
        w->dimension = STARTS[i].dim;
        w->has_sky_light = STARTS[i].dim == 0;
        w->info.seed = STARTS[i].seed;
        gen_warm_structures(g, w, STARTS[i].cx, STARTS[i].cz);
        Nbt *t = structs_start_nbt(g, STARTS[i].name, STARTS[i].cx, STARTS[i].cz);
        size_t len = 0;
        uint8_t *bytes = t ? nbt_serialize(t, &len) : NULL;
        uint32_t h = bytes ? fnv1a(bytes, len) : 0;
        if (h != STARTS[i].hash || len != STARTS[i].len)
            printf("  vanilla fixture: %s start [%d,%d] seed %lld: %zu bytes hash %08x, vanilla %zu bytes %08x\n", STARTS[i].name,
                   STARTS[i].cx, STARTS[i].cz, (long long)STARTS[i].seed, len, h, STARTS[i].len, STARTS[i].hash);
        CHECK(h == STARTS[i].hash && len == STARTS[i].len);
        free(bytes);
        nbt_free(t);
        world_reset();
        gen_destroy(g);
    }
    free(w);
    printf("vanilla fixtures: caves, big trees, fossils, structure starts checked\n");
}

static void test_vanilla_oracle(World *w) {
    int n = (int)(sizeof VANILLA / sizeof VANILLA[0]);
    int bad_biome = 0, bad_bedrock = 0;
    uint32_t sweep = 0;
    for (int i = 0; i < n; i++) {
        const VanillaChunk *v = &VANILLA[i];
        ChunkGenerator *g = gen_create("default", "", v->seed, v->dim, 1);
        w->generator = g;
        w->dimension = v->dim;
        w->has_sky_light = v->dim == 0;
        w->info.seed = v->seed;
        /* BiomeProvider.getBiomes: the same call ChunkGenerator*.generateChunk makes for Chunk.setBiomeArray */
        int mine[256];
        uint8_t biomes[256];
        gen_provider_biomes(g, v->cx * 16, v->cz * 16, 16, 16, mine);
        for (int j = 0; j < 256; j++) biomes[j] = (uint8_t)mine[j];
        uint32_t bh = fnv1a(biomes, 256);
        /* as world.c does: the structure half of generateChunk runs first, and a structure piece can cut into the
         * bedrock layer, so the bedrock mask only matches vanilla's with the structures in place */
        gen_warm_structures(g, w, v->cx, v->cz);
        Chunk *c = gen_generate_chunk(g, w, v->cx, v->cz);
        uint8_t bed[256 * 5];
        for (int y = 0; y < 5; y++)
            for (int j = 0; j < 256; j++)
                bed[y * 256 + j] = (chunk_block(c, j & 15, y, j >> 4) >> 4) == B_BEDROCK;
        uint32_t rh = fnv1a(bed, sizeof bed);
        if (bh != v->biome_hash) {
            bad_biome++;
            printf("  vanilla oracle: seed %lld dim %d chunk %d,%d biomes %08x, vanilla %08x\n",
                   (long long)v->seed, v->dim, v->cx, v->cz, bh, v->biome_hash);
        }
        if (rh != v->bedrock_hash) {
            bad_bedrock++;
            printf("  vanilla oracle: seed %lld dim %d chunk %d,%d bedrock %08x, vanilla %08x\n",
                   (long long)v->seed, v->dim, v->cx, v->cz, rh, v->bedrock_hash);
        }
        sweep = sweep * 31u + chunk_hash(c);
        for (int s = 0; s < 16; s++) free(c->sections[s]);
        nbt_free(c->tile_entities_nbt);
        free(c);
        world_reset();
        gen_destroy(g);
    }
    w->dimension = 0;
    w->has_sky_light = 1;
    printf("vanilla oracle: %d saved chunks, biome arrays wrong %d, bedrock wrong %d, terrain sweep %08x\n", n,
           bad_biome, bad_bedrock, sweep);
    CHECK(bad_biome == 0);
    CHECK(bad_bedrock == 0);
    /* The whole unpopulated terrain of those 20 chunks, over three real seeds and all three dimensions. The
     * hashes above only cover biomes and bedrock; this catches any other change to the noise field, the surface
     * builder, the carvers or the structure pieces written into the primer. Re-pin it deliberately, and only
     * after tests/oracle/genverify.c still reports the same numbers against those saves. */
    CHECK(sweep == 0x3ab23d28u);
}

static void test_structure_io(World *w) {
    /* HashMap order of NBTTagCompound keys, derived by hand: bucket = (h ^ h >>> 16) & 15 with h = String.hashCode,
     * insertion order inside a bucket. "BB" = 66*31+66 = 2112 -> 0, "Type" -> 2, "Zombie" -> 5, "id" = 105*31+100 =
     * 3355 -> 11, "VCount" -> 12, "GD" = 71*31+68 = 2269 -> 13, "HPos" -> 13 (inserted after GD), "O" = 79 -> 15;
     * for the start: "Valid" -> 5, "ChunkZ" -> 8, "Children" -> 11 (after id), "ChunkX" -> 14. */
    static const struct { const char *name; int dim, x, z, R; } S[] = {
        {"Village", 0, -776, 824, 5}, {"Temple", 0, -760, 680, 3}, {"Mineshaft", 0, 1600, 1600, 5},
        {"Stronghold", 0, -872, 1576, 5}, {"Monument", 0, 1304, 792, 4}, {"Mansion", 0, -1032, 632, 5},
        {"Fortress", -1, 0, 0, 5}, {"EndCity", 1, 0, 0, 5},
    };
    char keys[512];
    for (size_t si = 0; si < sizeof S / sizeof S[0]; si++) {
        const char *name = S[si].name;
        if ((!strcmp(name, "Mansion") || !strcmp(name, "EndCity")) && !have_resources) continue;
        int fx = S[si].x, fz = S[si].z;
        if (!strcmp(name, "Fortress") || !strcmp(name, "EndCity")) {
            ChunkGenerator *g = gen_create("default", "", 1234567890123LL, S[si].dim, 1);
            /* MapGenNetherBridge.getNearestStructurePos needs the world that generate() gives it */
            gen_warm_structures(g, NULL, 0, 0);
            CHECK(structs_find_nearest(g, NULL, name, 0, 0, &fx, &fz) == 1);
            gen_destroy(g);
        }
        SioRun *a = xcalloc(1, sizeof *a), *b = xcalloc(1, sizeof *b);
        sio_run(w, S[si].dim, name, fx >> 4, fz >> 4, S[si].R, 0, a);
        sio_run(w, S[si].dim, name, fx >> 4, fz >> 4, S[si].R, 1, b);
        const Nbt *t = a->fresh, *p0 = sio_child(t, 0);
        CHECK(t != NULL && p0 != NULL);
        if (!t || !p0) { free(a); free(b); continue; }
        int cx = a->scx, cz = a->scz;
        printf("structure io %-10s start [%d,%d]: %d pieces, %d reloaded (%d NBT mismatches), entities %d/%d",
               name, cx, cz, sio_nchildren(t), b->reloaded, b->mismatches, a->nspawned, b->nspawned);
        /* the start compound (StructureStart.writeStructureComponentsToNBT) */
        CHECK(!strcmp(nbt_string(t, "id", ""), name));
        CHECK(nbt_int(t, "ChunkX", 0) == cx && nbt_int(t, "ChunkZ", 0) == cz);
        CHECK(sio_type(t, "BB") == TAG_INT_ARRAY && sio_type(t, "Children") == TAG_LIST);
        CHECK(sio_type(p0, "O") == TAG_INT && sio_type(p0, "GD") == TAG_INT && sio_bb(p0) != NULL);
        /* NBT round trip, then the blocks generated from the read-back starts equal the originals' */
        CHECK(b->reloaded > 0 && b->mismatches == 0);
        CHECK(a->nspawned == b->nspawned);
        int n = (2 * S[si].R - 1) * (2 * S[si].R - 1), same = 0;
        for (int i = 0; i < n; i++) same += a->hash[i] == b->hash[i];
        printf(", chunks identical %d/%d\n", same, n);
        if (!strcmp(name, "Monument")) {
            /* the read-back monument is rebuilt from its seed (wasCreated is not saved), which reseeds the populate
             * Random like vanilla, so only the monument itself must match */
            CHECK(a->prismarine > 1000 && a->prismarine == b->prismarine);
        } else {
            CHECK(same == n);
        }
        CHECK(sio_same_bytes(a->after, b->after));
        const int32_t *bb = sio_bb(p0);
        if (!strcmp(name, "Village")) {
            CHECK(cx == -49 && cz == 51 && nbt_int(t, "Valid", 0) == 1 && sio_type(t, "Valid") == TAG_BYTE);
            sio_keys(t, keys, sizeof keys);
            CHECK(!strcmp(keys, "BB Valid ChunkZ id Children ChunkX"));
            /* StructureVillagePieces.Start: Well(start, 0, rand, (cx << 4) + 2, (cz << 4) + 2), box y 64..78 */
            CHECK(sio_is(p0, "ViStart") && nbt_int(p0, "GD", 9) == 0);
            CHECK(bb && bb[0] == -782 && bb[1] == 64 && bb[2] == 818 && bb[3] == -777 && bb[4] == 78 && bb[5] == 823);
            CHECK(nbt_int(p0, "HPos", 0) == -1 && nbt_int(p0, "VCount", 9) == 0 && sio_type(p0, "Type") == TAG_BYTE);
            sio_keys(p0, keys, sizeof keys);
            CHECK(!strcmp(keys, "BB Type Zombie id VCount GD HPos O"));
            int paths = 0;
            for (int i = 0; i < sio_nchildren(t); i++) {
                const Nbt *q = sio_child(t, i);
                const int32_t *qb = sio_bb(q);
                if (!sio_is(q, "ViSR") || !qb) continue;
                int xs = qb[3] - qb[0] + 1, zs = qb[5] - qb[2] + 1;
                CHECK(nbt_int(q, "Length", 0) == (xs > zs ? xs : zs));   /* Path: max(getXSize, getZSize) */
                paths++;
            }
            CHECK(paths > 0);
            /* after generation: Village.villagersSpawned of every house adds up to the villagers spawned */
            int vcount = 0;
            for (int i = 0; i < sio_nchildren(a->after); i++) vcount += (int)nbt_int(sio_child(a->after, i), "VCount", 0);
            CHECK(a->villagers > 0 && vcount == a->villagers);
        } else if (!strcmp(name, "Temple")) {
            /* the swamp hut: Feature(rand, cx * 16, 64, cz * 16, 7, 7, 9) */
            CHECK(sio_is(p0, "TeSH") && nbt_int(p0, "Width", 0) == 7 && nbt_int(p0, "Height", 0) == 7 &&
                  nbt_int(p0, "Depth", 0) == 9 && nbt_int(p0, "HPos", 0) == -1 && nbt_int(p0, "Witch", 9) == 0);
            int o = (int)nbt_int(p0, "O", -1), axis_z = o == 0 || o == 2;
            CHECK(bb && bb[0] == cx * 16 && bb[1] == 64 && bb[2] == cz * 16 && bb[4] == 70);
            CHECK(bb && bb[3] - bb[0] + 1 == (axis_z ? 7 : 9) && bb[5] - bb[2] + 1 == (axis_z ? 9 : 7));
            sio_keys(p0, keys, sizeof keys);
            CHECK(!strcmp(keys, "BB Height id Witch GD Width HPos Depth O"));
            CHECK(nbt_int(sio_child(a->after, 0), "Witch", 0) == 1);   /* the witch was spawned */
        } else if (!strcmp(name, "Mineshaft")) {
            /* Room(0, rand, (cx << 4) + 2, (cz << 4) + 2, type): no coordBaseMode, 8..13 wide */
            CHECK(sio_is(p0, "MSRoom") && nbt_int(p0, "O", 0) == -1 && nbt_int(p0, "GD", 9) == 0);
            CHECK(bb && bb[0] == cx * 16 + 2 && bb[2] == cz * 16 + 2 && bb[3] - bb[0] >= 7 && bb[3] - bb[0] <= 12);
            CHECK(sio_type(p0, "MST") == TAG_INT && sio_type(p0, "Entrances") == TAG_LIST);
            int corridors = 0;
            for (int i = 1; i < sio_nchildren(t); i++) {
                const Nbt *q = sio_child(t, i);
                const int32_t *qb = sio_bb(q);
                if (!qb) continue;
                int o = (int)nbt_int(q, "O", -1);
                if (sio_is(q, "MSCorridor")) {
                    /* sectionCount = (axis Z ? zsize : xsize) / 5 */
                    int len = o == 0 || o == 2 ? qb[5] - qb[2] + 1 : qb[3] - qb[0] + 1;
                    CHECK(nbt_int(q, "Num", -1) == len / 5);
                    CHECK(!(nbt_int(q, "hr", 0) && nbt_int(q, "sc", 0)));  /* hasSpiders = !hasRails && ... */
                    corridors++;
                } else if (sio_is(q, "MSCrossing")) {
                    CHECK(o == -1 && nbt_int(q, "tf", 0) == (qb[4] - qb[1] + 1 > 3));
                }
            }
            CHECK(corridors > 0);
        } else if (!strcmp(name, "Stronghold")) {
            /* Stairs2 -> Stairs(0, rand, (cx << 4) + 2, (cz << 4) + 2): source, OPENING, 5 x 11 x 5 */
            CHECK(sio_is(p0, "SHStart") && nbt_int(p0, "Source", 0) == 1 && sio_type(p0, "Source") == TAG_BYTE);
            CHECK(!strcmp(nbt_string(p0, "EntryDoor", ""), "OPENING") && nbt_int(p0, "GD", 9) == 0);
            CHECK(bb && bb[0] == cx * 16 + 2 && bb[2] == cz * 16 + 2 && bb[3] - bb[0] == 4 && bb[4] - bb[1] == 10);
            int portal = -1;
            for (int i = 0; i < sio_nchildren(t); i++) if (sio_is(sio_child(t, i), "SHPR")) portal = i;
            CHECK(portal > 0 && nbt_int(sio_child(t, portal), "Mob", 9) == 0);
            CHECK(portal > 0 && nbt_int(sio_child(a->after, portal), "Mob", 0) == 1);   /* spawner placed */
        } else if (!strcmp(name, "Monument")) {
            /* MonumentBuilding(rand, cx * 16 + 8 - 29, cz * 16 + 8 - 29, facing): 58 x 23 x 58 at y 39 */
            CHECK(sio_nchildren(t) == 1 && sio_is(p0, "OMB") && nbt_int(p0, "GD", 9) == 0);
            CHECK(bb && bb[0] == cx * 16 - 21 && bb[1] == 39 && bb[2] == cz * 16 - 21 && bb[3] == cx * 16 + 36 &&
                  bb[4] == 61 && bb[5] == cz * 16 + 36);
            CHECK(p0->count == 4);                              /* Piece.writeStructureToNBT writes nothing */
            const Nbt *pr = nbt_get(t, "Processed"), *pa = nbt_get(a->after, "Processed");
            CHECK(pr && pr->type == TAG_LIST && pr->count == 0);
            int inside = 1;
            for (int i = 0; pa && i < pa->count; i++) {
                int px = (int)nbt_int(pa->children[i], "X", 0) * 16 + 8, pz = (int)nbt_int(pa->children[i], "Z", 0) * 16 + 8;
                if (px + 15 < bb[0] || px > bb[3] || pz + 15 < bb[2] || pz > bb[5]) inside = 0;
            }
            CHECK(pa && pa->count > 0 && inside);
        } else if (!strcmp(name, "Mansion")) {
            /* Placer.entrance: MansionTemplate "entrance" at the start position offset 9 towards rotation.rotate(WEST) */
            static const char *const rots[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
            static const int wdx[4] = {-9, 0, 9, 0}, wdz[4] = {0, -9, 0, 9};
            int r = -1;
            for (int i = 0; i < 4; i++) if (!strcmp(nbt_string(p0, "Rot", ""), rots[i])) r = i;
            CHECK(sio_is(p0, "WMP") && !strcmp(nbt_string(p0, "Template", ""), "entrance"));
            CHECK(!strcmp(nbt_string(p0, "Mi", ""), "NONE") && nbt_int(p0, "O", 0) == 2 && r >= 0);
            if (r >= 0) CHECK(nbt_int(p0, "TPX", 0) == cx * 16 + 8 + wdx[r] && nbt_int(p0, "TPZ", 0) == cz * 16 + 8 + wdz[r]);
            CHECK(nbt_int(p0, "TPY", 0) >= 61);
        } else if (!strcmp(name, "Fortress")) {
            /* StructureNetherBridgePieces.Start(rand, (cx << 4) + 2, (cz << 4) + 2): Crossing3 19 x 10 x 19 */
            CHECK(sio_is(p0, "NeStart") && nbt_int(p0, "GD", 9) == 0 && p0->count == 4);
            CHECK(bb && bb[0] == cx * 16 + 2 && bb[2] == cz * 16 + 2 && bb[3] - bb[0] == 18 && bb[4] - bb[1] == 9);
            int ends = 0;
            for (int i = 0; i < sio_nchildren(t); i++) {
                const Nbt *q = sio_child(t, i);
                if (sio_is(q, "NeBEF")) { CHECK(sio_type(q, "Seed") == TAG_INT); ends++; }
                if (sio_is(q, "NeSCLT") || sio_is(q, "NeSCRT")) CHECK(sio_type(q, "Chest") == TAG_BYTE);
                if (sio_is(q, "NeMT")) CHECK(nbt_int(q, "Mob", 9) == 0);
            }
            CHECK(ends > 0);
        } else if (!strcmp(name, "EndCity")) {
            /* startHouseTower: CityTemplate "base_floor" at (cx * 16 + 8, y, cz * 16 + 8), overwrite, rotation from
             * new Random(cx + cz * 10387313); then "second_floor" at transform(-1, 0, -1), no overwrite */
            static const char *const rots[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
            static const int sdx[4] = {-1, 1, 1, -1}, sdz[4] = {-1, -1, 1, 1};
            JRandom rr;
            jr_seed(&rr, (int64_t)(cx + cz * 10387313));
            int r = gr_int(&rr, 4);
            const Nbt *p1 = sio_child(t, 1);
            CHECK(sio_is(p0, "ECP") && !strcmp(nbt_string(p0, "Template", ""), "base_floor") && nbt_int(p0, "OW", 0) == 1);
            CHECK(!strcmp(nbt_string(p0, "Rot", ""), rots[r]) && nbt_int(p0, "O", 0) == 2 && nbt_int(p0, "GD", 9) == 0);
            CHECK(nbt_int(p0, "TPX", 0) == cx * 16 + 8 && nbt_int(p0, "TPZ", 0) == cz * 16 + 8 && nbt_int(p0, "TPY", 0) >= 60);
            CHECK(sio_is(p1, "ECP") && !strcmp(nbt_string(p1, "Template", ""), "second_floor") && nbt_int(p1, "OW", 9) == 0);
            CHECK(nbt_int(p1, "TPX", 0) == cx * 16 + 8 + sdx[r] && nbt_int(p1, "TPZ", 0) == cz * 16 + 8 + sdz[r] &&
                  nbt_int(p1, "TPY", 0) == nbt_int(p0, "TPY", 1));
        }
        nbt_free(a->fresh); nbt_free(a->after); nbt_free(b->fresh); nbt_free(b->after);
        free(a);
        free(b);
    }

    /* save -> reload -> generate: <world>/data/Village.dat is written by structs_save_data and read back by the next
     * generator (initializeStructureData); VCount comes back, so the villagers are not spawned a second time */
    {
        char dir[128], path[200], dpath[160];
        snprintf(dir, sizeof dir, "build/test_gen_sd_%lu", (unsigned long)time(NULL) ^ (unsigned long)clock());
        snprintf(dpath, sizeof dpath, "%s/data", dir);
        snprintf(path, sizeof path, "%s/data/Village.dat", dir);
        dir_create(dir);
        snprintf(w->dir, sizeof w->dir, "%s", dir);
        int counts[2] = {0, 0}, loaded[2] = {0, 0};
        for (int pass = 0; pass < 2; pass++) {
            ChunkGenerator *g = gen_create("default", "", 1234567890123LL, 0, 1);
            w->generator = g;
            nspawned = 0;
            for (int cx = -49 - 4; cx <= -49 + 4; cx++)
                for (int cz = 51 - 4; cz <= 51 + 4; cz++) world_get_chunk(w, cx, cz);
            counts[pass] = count_spawned("villager") + count_spawned("zombie_villager");
            loaded[pass] = structs_loaded_starts(g, "Village");
            if (pass == 0) {
                w->read_only = 1;
                structs_save_data(g, w);                   /* read-only worlds never write */
                CHECK(!file_exists(path));
                w->read_only = 0;
            }
            structs_save_data(g, w);
            world_reset();
            gen_destroy(g);
            CHECK(file_exists(path));
        }
        printf("structure io save/reload: villagers %d then %d, starts loaded %d then %d\n", counts[0], counts[1], loaded[0],
               loaded[1]);
        CHECK(counts[0] > 0 && counts[1] == 0);
        CHECK(loaded[0] == 0 && loaded[1] > 0);
        Nbt *root = nbt_load_gzip(path);
        const Nbt *data = nbt_get(root, "data"), *features = nbt_get(data, "Features");
        const Nbt *v = nbt_get(features, "[-49,51]");
        CHECK(root && root->count == 1 && data && data->count == 1 && features && features->type == TAG_COMPOUND);
        CHECK(v && !strcmp(nbt_string(v, "id", ""), "Village") && nbt_int(v, "Valid", 0) == 1);
        int vcount = 0;
        for (int i = 0; i < sio_nchildren(v); i++) vcount += (int)nbt_int(sio_child(v, i), "VCount", 0);
        CHECK(vcount == counts[0]);
        /* every start is keyed by formatChunkCoords(ChunkX, ChunkZ) */
        for (int i = 0; features && i < features->count; i++) {
            char key[40];
            snprintf(key, sizeof key, "[%d,%d]", (int)nbt_int(features->children[i], "ChunkX", 0),
                     (int)nbt_int(features->children[i], "ChunkZ", 0));
            CHECK(!strcmp(key, features->children[i]->name));
        }
        nbt_free(root);
        static const char *const files[] = {"Village", "Mineshaft", "Stronghold", "Temple", "Monument", "Mansion"};
        for (int i = 0; i < 6; i++) {
            snprintf(path, sizeof path, "%s/%s.dat", dpath, files[i]);
            remove(path);
        }
        rmdir(dpath);
        rmdir(dir);
        w->dir[0] = 0;
        w->generator = NULL;
    }
}

/* ---- the parity sweep's fixes: generator options read as Gson's strict reader and JsonUtils read them,
 * structure lookups per generator like vanilla's, template entities, the save's TemplateManager ---- */
static Nbt *tlist(const char *name, TagType t) {
    Nbt *l = nbt_new(TAG_LIST, name);
    l->list_type = t;
    return l;
}
static Nbt *tnum(TagType t, double v) {
    Nbt *n = nbt_new(t, NULL);
    if (t == TAG_FLOAT || t == TAG_DOUBLE) n->v.d = v;
    else n->v.i = (int64_t)v;
    return n;
}
/* a one-entity template: pos (0.5, 0.5, 0.03125) in block (0, 0, 0) */
static Nbt *one_entity_template(Nbt *ent) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *size = tlist("size", TAG_INT);
    for (int i = 0; i < 3; i++) nbt_add(size, tnum(TAG_INT, 1));
    nbt_add(root, size);
    nbt_add(root, tlist("palette", TAG_COMPOUND));
    nbt_add(root, tlist("blocks", TAG_COMPOUND));
    Nbt *ents = tlist("entities", TAG_COMPOUND), *e = nbt_new(TAG_COMPOUND, NULL);
    Nbt *pos = tlist("pos", TAG_DOUBLE), *bp = tlist("blockPos", TAG_INT);
    nbt_add(pos, tnum(TAG_DOUBLE, 0.5)); nbt_add(pos, tnum(TAG_DOUBLE, 0.5)); nbt_add(pos, tnum(TAG_DOUBLE, 0.03125));
    for (int i = 0; i < 3; i++) nbt_add(bp, tnum(TAG_INT, 0));
    nbt_add(e, pos);
    nbt_add(e, bp);
    free(ent->name);
    ent->name = xstrdup("nbt");
    nbt_add(e, ent);
    nbt_add(ents, e);
    nbt_add(root, ents);
    nbt_set_int(root, TAG_INT, "DataVersion", 1343);
    return root;
}

static void test_sweep_worldgen(World *w) {
    /* ChunkGeneratorSettings.Factory.jsonToFactory */
    GenSettings s;
    gen_settings_parse(&s, "{\"seaLevel\":70}");
    CHECK(s.seaLevel == 70);
    gen_settings_parse(&s, "{\"coordinateScale\":100,\"seaLevel\":\"70\",\"useCaves\":false}");
    CHECK(s.coordinateScale == 100.0f && s.seaLevel == 63 && s.useCaves == 1);       /* a string is no Int: stops */
    gen_settings_parse(&s, "{\"useCaves\":0,\"dungeonChance\":3}");
    CHECK(s.useCaves == 0 && s.dungeonChance == 3);                                  /* parseBoolean("0"), goes on */
    gen_settings_parse(&s, "{\"useCaves\":false,\"useDungeons\":\"TRUE\",\"useRavines\":\"yes\"}");
    CHECK(s.useCaves == 0 && s.useDungeons == 1 && s.useRavines == 0);
    gen_settings_parse(&s, "{\"useCaves\":FALSE,\"seaLevel\":12}");
    CHECK(s.useCaves == 0 && s.seaLevel == 12);                                      /* peekKeyword ignores case */
    static const char *const strict_errors[] = {
        "{\"seaLevel\":70,}", "{\"seaLevel\":70 /*c*/}", "{'seaLevel':70}", "{seaLevel:70}", "{\"seaLevel\":070}",
        "{\"seaLevel\"=70}", "{\"seaLevel\":70;\"useCaves\":false}", "{\"seaLevel\":NaN}", "{\"seaLevel\":70,\"x\":[1,]}",
        "{\"seaLevel\":70,\"x\":\"\\q\"}", "{\"seaLevel\":70,\"x\":\"\\u12G4\"}", "{\"seaLevel\":7.}", "[{\"seaLevel\":70}]",
        "{\"seaLevel\":70", "{\"seaLevel\":-}",
    };
    for (size_t i = 0; i < sizeof strict_errors / sizeof strict_errors[0]; i++) {
        gen_settings_parse(&s, strict_errors[i]);
        if (s.seaLevel != 63) printf("strict JSON accepted: %s\n", strict_errors[i]);
        CHECK(s.seaLevel == 63);
    }
    static const struct { const char *json; int sea; } ints[] = {
        {"{\"seaLevel\":1e2}", 100}, {"{\"seaLevel\":63.9}", 63}, {"{\"seaLevel\":-0.5}", 0}, {"{\"seaLevel\":-63.9}", -63},
        {"{\"seaLevel\":3000000000}", -1294967296}, {"{\"seaLevel\":-2147483649}", 2147483647}, {"{\"seaLevel\":1e40}", 0},
        {"{\"seaLevel\":4.294967297E9}", 1}, {"{\"seaLevel\":70} trailing", 70}, {"{\"seaLevel\":70,\"seaLevel\":80}", 80},
        {"{\"seaL\\u0065vel\":71}", 71}, {" \n{ \"seaLevel\" : 72 }", 72}, {"{\"x\":{\"seaLevel\":1},\"seaLevel\":73}", 73},
    };
    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) {
        gen_settings_parse(&s, ints[i].json);
        if (s.seaLevel != ints[i].sea) printf("%s -> seaLevel %d, want %d\n", ints[i].json, s.seaLevel, ints[i].sea);
        CHECK(s.seaLevel == ints[i].sea);
    }
    gen_settings_parse(&s, "{\"coordinateScale\":0.1,\"heightScale\":1e40,\"baseSize\":null,\"stretchY\":5}");
    CHECK(s.coordinateScale == 0.1f && isinf(s.heightScale) && s.baseSize == 8.5f && s.stretchY == 12.0f);

    /* getNearestStructurePos per generator */
    int x, z;
    ChunkGenerator *g = gen_create("customized", "{\"useVillages\":false,\"useStrongholds\":false,\"useMansions\":false}",
                                   1234567890123LL, 0, 1);
    gen_warm_structures(g, NULL, 0, 0);
    CHECK(structs_find_nearest(g, NULL, "Village", 0, 0, &x, &z) == 1 && x == -776 && z == 824);   /* still answers */
    CHECK(structs_find_nearest(g, NULL, "Mansion", 0, 0, &x, &z) == 1 && x == -1032 && z == 632);
    CHECK(structs_find_nearest(g, NULL, "Stronghold", 0, 0, &x, &z) == -1);   /* MapGenStronghold.world is null */
    CHECK(structs_find_nearest(g, NULL, "Fortress", 0, 0, &x, &z) == 0);
    CHECK(structs_inside_structure(g, NULL, "Village", -776, 70, 824) == 0);  /* never generated: no starts */
    gen_destroy(g);
    g = gen_create("default", "", 1234567890123LL, 0, 0);                     /* structures off */
    gen_warm_structures(g, NULL, 0, 0);
    CHECK(structs_find_nearest(g, NULL, "Village", 0, 0, &x, &z) == 0);
    CHECK(structs_possible_creatures(g, NULL, 0, 64, 0) == STRUCT_MOBS_NONE);
    gen_destroy(g);
    g = gen_create("flat", "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;village,biome_1", 1234567890123LL, 0, 0);
    CHECK(structs_find_nearest(g, NULL, "Village", 0, 0, &x, &z) == 0);      /* no generators with structures off */
    gen_destroy(g);
    g = gen_create("flat", "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;village,biome_1", 1234567890123LL, 0, 1);
    gen_warm_structures(g, NULL, 0, 0);
    CHECK(structs_find_nearest(g, NULL, "Village", 0, 0, &x, &z) == 1);
    CHECK(structs_find_nearest(g, NULL, "Monument", 0, 0, &x, &z) == 0);     /* not in the preset */
    CHECK(structs_find_nearest(g, NULL, "Mansion", 0, 0, &x, &z) == 0);
    gen_destroy(g);
    g = gen_create("default", "", 1234567890123LL, -1, 0);                    /* a Nether with structures off */
    gen_warm_structures(g, NULL, 0, 0);
    CHECK(structs_find_nearest(g, NULL, "Fortress", 0, 0, &x, &z) == -1);    /* MapGenNetherBridge.world is null */
    gen_recreate_structures(g, NULL, 0, 0);                                    /* a chunk read from disk */
    CHECK(structs_find_nearest(g, NULL, "Fortress", 0, 0, &x, &z) == 1);
    gen_destroy(g);

    /* Template.addEntitiesToWorld */
    w->generator = NULL;
    Nbt *frame = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(frame, "id", "minecraft:item_frame");
    nbt_set_int(frame, TAG_BYTE, "Facing", 2);                   /* north */
    Nbt *root = one_entity_template(frame);
    nspawned = 0;
    gen_template_place_nbt(w, root, 10, 64, 20, 0, 1, 0, 1.0f, 0);   /* CLOCKWISE_90 */
    CHECK(nspawned == 1 && spawned[0].facing == 3 && spawned[0].tx == 10 && spawned[0].ty == 64 && spawned[0].tz == 20);
    CHECK(nspawned == 1 && spawned[0].yaw == -90.0f);
    printf("template item frame: facing %d tile %d %d %d yaw %g\n", spawned[0].facing, spawned[0].tx, spawned[0].ty,
           spawned[0].tz, spawned[0].yaw);
    nbt_free(root);
    Nbt *vil = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(vil, "id", "minecraft:villager");
    Nbt *rot = tlist("Rotation", TAG_FLOAT);
    nbt_add(rot, tnum(TAG_FLOAT, 450.0)); nbt_add(rot, tnum(TAG_FLOAT, 0.0));
    nbt_add(vil, rot);
    root = one_entity_template(vil);
    nspawned = 0;
    gen_template_place_nbt(w, root, 0, 64, 0, 1, 2, 0, 1.0f, 0);    /* LEFT_RIGHT, CLOCKWISE_180 */
    gen_template_place_nbt(w, root, 0, 64, 0, 1, 2, 0, 1.0f, 0);
    CHECK(nspawned == 2 && spawned[0].yaw == -270.0f);
    CHECK(nspawned == 2 && spawned[0].uuid_most != spawned[1].uuid_most);  /* UUID.randomUUID() each time */
    CHECK(nspawned == 2 && ((spawned[0].uuid_most >> 12) & 15) == 4);
    nbt_free(root);

    /* the save's TemplateManager: <world>/structures first, one cache per save, keyed by the path */
    char dir[128], sdir[200], file[260];
    snprintf(dir, sizeof dir, "build/test_gen_tm_%lu", (unsigned long)time(NULL) ^ (unsigned long)clock());
    snprintf(sdir, sizeof sdir, "%s/structures/igloo", dir);
    dir_create_all(sdir);
    snprintf(file, sizeof file, "%s/igloo_top.nbt", sdir);
    root = one_entity_template(nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(root, "author", "sweep");
    CHECK(nbt_save_gzip(file, root));
    nbt_free(root);
    snprintf(w->dir, sizeof w->dir, "%s", dir);
    const Nbt *t1 = gen_templates_get(w, "igloo/igloo_top");
    CHECK(t1 && !strcmp(nbt_string(t1, "author", ""), "sweep"));
    CHECK(gen_templates_get(w, "minecraft:Igloo/Igloo_Top") == t1);
    Nbt *mine = one_entity_template(nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(mine, "author", "mine");
    gen_templates_put(w, "fossils/fossil_spine_01", mine);
    CHECK(gen_templates_get(w, "fossils/fossil_spine_01") == mine);
    gen_templates_remove(w, "fossils/fossil_spine_01");
    /* the jar's again: told apart by content, since the freed template's address may be the new one's */
    if (have_resources) {
        const Nbt *jar = gen_templates_get(w, "fossils/fossil_spine_01");
        CHECK(jar && strcmp(nbt_string(jar, "author", ""), "mine"));
    }
    CHECK(gen_templates_get(w, "no/such_template") == NULL);
    remove(file);
    snprintf(sdir, sizeof sdir, "%s/structures/igloo", dir); rmdir(sdir);
    snprintf(sdir, sizeof sdir, "%s/structures", dir); rmdir(sdir);
    rmdir(dir);
    w->dir[0] = 0;
    if (have_resources) CHECK(gen_templates_get(w, "igloo/igloo_top") != NULL);   /* another save: the jar's */
}

int main(void) {
    have_resources = file_exists("resources/index.txt");
    if (!have_resources) printf("default resources not imported: template structures (igloos, end cities, mansions, fossils) are skipped\n");
    test_vanilla_fixtures();   /* first: it grows the session's first big tree */
    test_noise_identity();
    /* ---- java.util.Random known values ---- */
    JRandom r;
    jr_seed(&r, 0);
    CHECK(jr_next_int(&r) == -1155484576);
    jr_seed(&r, 42);
    CHECK(gr_int(&r, 10) == 0);
    jr_seed(&r, 12345);
    CHECK(jr_next_long(&r) == 6674089274190705457LL);
    jr_seed(&r, 42);
    CHECK(jr_next_int_n(&r, 10) == 0);

    /* ---- biome table / colours ---- */
    CHECK(!strcmp(gen_biome_name(1), "Plains"));
    CHECK(!strcmp(gen_biome_name(165), "Mesa (Bryce)"));
    CHECK(gen_biome_temperature(2) == 2.0f && gen_biome_rainfall(6) == 0.9f);
    CHECK(gen_biome_temperature_at(1, 0, 64, 0) == 0.8f);
    CHECK(gen_biome_temperature_at(1, 0, 200, 0) < 0.8f);
    {
        int sc = gen_biome_grass_color(BIOME_SWAMPLAND, 100, 64, 100);
        CHECK(sc == 5011004 || sc == 6975545);
        CHECK(gen_biome_foliage_color(BIOME_MESA, 0, 64, 0) == 10387789);
        CHECK(gen_biome_water_color(BIOME_SWAMPLAND) == 14745518 % 0x1000000);
        uint8_t *gm = calloc(256 * 256 * 4, 1);
        for (int i = 0; i < 65536; i++) { gm[i * 4] = (uint8_t)(i >> 8); gm[i * 4 + 1] = (uint8_t)i; gm[i * 4 + 2] = 7; }
        gen_biome_set_colormaps(gm, gm);
        /* plains: temp 0.8, rain 0.4 -> x = (int)((1-0.8)*255) = 50, y = (int)((1-0.32)*255) = 173 */
        int pc = gen_biome_grass_color(BIOME_PLAINS, 0, 64, 0);
        printf("plains grass colour index -> %06x\n", pc);
        CHECK(pc == ((173 << 16) | (50 << 8) | 7) || pc == ((173 << 16) | (51 << 8) | 7));
        CHECK(gen_biome_grass_color(BIOME_ROOFED_FOREST, 0, 64, 0) != gen_biome_grass_color(BIOME_FOREST, 0, 64, 0));
        free(gm);
    }

    const int64_t SEED = 1234567890123LL;
    World *w = xcalloc(1, sizeof *w);
    w->dimension = 0;
    w->has_sky_light = 1;
    w->info.seed = SEED;
    ChunkGenerator *g = gen_create("default", "", SEED, 0, 1);
    w->generator = g;

    /* ---- biomes ---- */
    printf("biomes (seed %lld):\n", (long long)SEED);
    int distinct[256] = {0}, ndistinct = 0;
    for (int z = -2000; z <= 2000; z += 500) {
        printf(" z=%6d:", z);
        for (int x = -2000; x <= 2000; x += 500) {
            int b = gen_biome_at(g, x, z);
            printf(" %3d", b);
            CHECK(biome_valid(b));
        }
        printf("\n");
    }
    for (int z = -4096; z < 4096; z += 64)
        for (int x = -4096; x < 4096; x += 64) {
            int b = gen_biome_at(g, x, z);
            if (b >= 0 && b < 256 && !distinct[b]++) ndistinct++;
        }
    printf(" distinct biomes in 8192^2 area: %d\n", ndistinct);
    CHECK(ndistinct >= 12);
    CHECK(distinct[BIOME_OCEAN] > 0);
    CHECK(distinct[BIOME_RIVER] > 0);

    /* ---- terrain, no population ---- */
    clock_t t0 = clock();
    Chunk *c0 = gen_generate_chunk(g, w, 0, 0);
    Chunk *c0b = gen_generate_chunk(g, w, 0, 0);
    CHECK(chunk_hash(c0) == chunk_hash(c0b));
    printf("chunk 0,0 hash %08x, generated in %.1f ms\n", chunk_hash(c0), (double)(clock() - t0) * 500.0 / CLOCKS_PER_SEC);
    for (int i = 0; i < 4; i++) dump_column(c0, i * 5, i * 5);
    /* bedrock floor and stone */
    for (int x = 0; x < 16; x++)
        for (int z = 0; z < 16; z++) CHECK((chunk_block(c0, x, 0, z) >> 4) == B_BEDROCK);
    CHECK(count_id(c0, B_STONE) > 16 * 16 * 30);
    for (int s = 0; s < 16; s++) { free(c0->sections[s]); free(c0b->sections[s]); }
    free(c0);
    free(c0b);

    /* ---- surface statistics over a region ---- */
    int n_water = 0, n_land = 0, minh = 999, maxh = -1, caves_air = 0;
    for (int cx = -4; cx < 4; cx++)
        for (int cz = -4; cz < 4; cz++) {
            Chunk *c = gen_generate_chunk(g, w, cx, cz);
            for (int x = 0; x < 16; x++)
                for (int z = 0; z < 16; z++) {
                    int top = 0;
                    for (int y = 255; y >= 0; y--) if (chunk_block(c, x, y, z)) { top = y; break; }
                    if (top < minh) minh = top;
                    if (top > maxh) maxh = top;
                    int id = chunk_block(c, x, top, z) >> 4;
                    if (id == B_WATER || id == B_ICE) n_water++; else n_land++;
                    for (int y = 1; y < top - 5; y++) if (!chunk_block(c, x, y, z)) caves_air++;
                }
            for (int s = 0; s < 16; s++) free(c->sections[s]);
            free(c);
        }
    printf("8x8 chunks: land columns %d water columns %d, surface y %d..%d, underground air %d\n", n_land, n_water, minh, maxh, caves_air);
    CHECK(minh >= 20 && maxh <= 200 && maxh >= 62);
    CHECK(caves_air > 0);

    /* ---- population via the fake world ---- */
    t0 = clock();
    for (int cx = -3; cx <= 3; cx++)
        for (int cz = -3; cz <= 3; cz++) world_get_chunk(w, cx, cz);
    printf("populated area: %ld chunks generated, %ld blocks set by populators, %.0f ms\n", chunks_generated, blocks_set,
           (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC);
    uint32_t pop_hash = 0;
    int populated = 0;
    for (int cx = -2; cx <= 2; cx++)
        for (int cz = -2; cz <= 2; cz++) {
            Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
            CHECK(c != NULL);
            if (!c) continue;
            populated += c->terrain_populated;
            pop_hash = pop_hash * 31u + chunk_hash(c);
        }
    printf("populated chunks in inner 5x5: %d, hash %08x\n", populated, pop_hash);
    CHECK(populated == 25);
    {
        Chunk *c = world_get_chunk_if_loaded(w, 0, 0);
        int logs = count_id(c, B_LOG) + count_id(c, B_LOG2), leaves = count_id(c, B_LEAVES) + count_id(c, B_LEAVES2);
        int ores = count_id(c, B_COAL_ORE) + count_id(c, B_IRON_ORE);
        int grass = count_id(c, B_TALLGRASS);
        printf("chunk 0,0 after population: logs %d leaves %d coal+iron %d tallgrass %d\n", logs, leaves, ores, grass);
        for (int i = 0; i < 3; i++) dump_column(c, 3 + i * 5, 7);
    }
    /* determinism of population: regenerate from scratch */
    world_reset();
    gen_destroy(g);
    g = gen_create("default", "", SEED, 0, 1);
    w->generator = g;
    for (int cx = -3; cx <= 3; cx++)
        for (int cz = -3; cz <= 3; cz++) world_get_chunk(w, cx, cz);
    uint32_t pop_hash2 = 0;
    for (int cx = -2; cx <= 2; cx++)
        for (int cz = -2; cz <= 2; cz++) pop_hash2 = pop_hash2 * 31u + chunk_hash(world_get_chunk_if_loaded(w, cx, cz));
    CHECK(pop_hash == pop_hash2);
    /* The same with the terrain generation pool (gen_pool.c): every chunk handed to the worker threads ahead of time,
     * in a scrambled order, before the area is loaded in the usual order. The populated bytes must not change, and
     * neither may the state generation leaves in the generator - its Random, which the Nether's and the End's
     * populate read unseeded, and Biome.topBlock, which the lakes read. */
    {
        JRandom rand_inline = g->rand;
        BiomeSurface surf_inline[256];
        memcpy(surf_inline, g->surf, sizeof surf_inline);
#ifdef _WIN32
        _putenv("SC_GEN_WORKERS=2");
#else
        setenv("SC_GEN_WORKERS", "2", 1);
#endif
        world_reset();
        gen_destroy(g);
        g = gen_create("default", "", SEED, 0, 1);
        w->generator = g;
        gen_prefetch_round(g);
        for (int i = 0; i < 81; i++) { int k = (i * 23) % 81; gen_prefetch(g, k % 9 - 4, k / 9 - 4); }
        for (int cx = -3; cx <= 3; cx++)
            for (int cz = -3; cz <= 3; cz++) world_get_chunk(w, cx, cz);
        uint32_t pop_hash3 = 0;
        for (int cx = -2; cx <= 2; cx++)
            for (int cz = -2; cz <= 2; cz++) pop_hash3 = pop_hash3 * 31u + chunk_hash(world_get_chunk_if_loaded(w, cx, cz));
        int hits, stolen, waited, missed, dropped;
        double wait_s;
        gen_pool_stats(g, &hits, &stolen, &waited, &missed, &dropped, &wait_s);
        printf("with the generation pool: hash %08x, %d chunks from the workers, %d taken back, %d waited for, %d not asked for\n",
               pop_hash3, hits, stolen, waited, missed);
        CHECK(pop_hash3 == pop_hash);
        CHECK(hits > 0);
        CHECK(g->rand.seed == rand_inline.seed);
        CHECK(!memcmp(g->surf, surf_inline, sizeof surf_inline));
        /* the Nether and the End: every chunk and the Random after it, one by one, inline against the pool */
        for (int dim = -1; dim <= 1; dim += 2) {
            ChunkGenerator *a = gen_create("default", "", SEED, dim, 1), *b = gen_create("default", "", SEED, dim, 1);
            gen_prefetch_round(b);
            for (int i = 0; i < 16; i++) gen_prefetch(b, i % 4, i / 4); /* and give the workers time to finish most of them */
            for (clock_t t = clock(); clock() - t < CLOCKS_PER_SEC / 2;) {}
            int same = 1, from_pool = 0;
            for (int i = 0; i < 16; i++) {
                Chunk *ca = gen_generate_chunk(a, w, i % 4, i / 4), *cb = gen_generate_chunk(b, w, i % 4, i / 4);
                same &= chunk_hash(ca) == chunk_hash(cb) && a->rand.seed == b->rand.seed;
                for (int s = 0; s < 16; s++) { free(ca->sections[s]); free(cb->sections[s]); }
                free(ca);
                free(cb);
            }
            gen_pool_stats(b, &hits, &stolen, &waited, &missed, &dropped, &wait_s);
            from_pool = hits;
            printf("dimension %d with the generation pool: %s, %d chunks from the workers\n", dim, same ? "identical" : "DIFFERENT", from_pool);
            CHECK(same);
            gen_destroy(a);
            gen_destroy(b);
        }
    }

    /* ---- spawn ---- */
    int sx, sy, sz;
    gen_find_spawn(g, w, &sx, &sy, &sz);
    printf("spawn: %d %d %d (biome %d)\n", sx, sy, sz, gen_biome_at(g, sx, sz));
    CHECK(sy == 64);
    world_reset();
    gen_destroy(g);

    /* ---- structures in a larger populated area ---- */
    {
        g = gen_create("default", "", SEED, 0, 1);
        w->generator = g;
        t0 = clock();
        const int R = 12;
        for (int cx = -R; cx <= R; cx++)
            for (int cz = -R; cz <= R; cz++) world_get_chunk(w, cx, cz);
        long counts[256] = {0};
        for (int cx = -R + 1; cx < R; cx++)
            for (int cz = -R + 1; cz < R; cz++) {
                Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
                for (int y = 0; y < 256; y++)
                    for (int z = 0; z < 16; z++)
                        for (int x = 0; x < 16; x++) counts[chunk_block(c, x, y, z) >> 4]++;
            }
        printf("overworld %dx%d populated in %.0f ms: rails %ld fences %ld webs %ld mossy %ld spawners %ld logs %ld leaves %ld"
               " stonebrick %ld sandstone %ld cobble %ld lava %ld water %ld snow %ld\n",
               2 * R - 1, 2 * R - 1, (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC, counts[B_RAIL], counts[B_FENCE],
               counts[B_WEB], counts[B_MOSSY_COBBLESTONE], counts[B_MOB_SPAWNER], counts[B_LOG] + counts[B_LOG2],
               counts[B_LEAVES] + counts[B_LEAVES2], counts[B_STONEBRICK], counts[B_SANDSTONE], counts[B_COBBLESTONE],
               counts[B_LAVA] + counts[B_FLOWING_LAVA], counts[B_WATER] + counts[B_FLOWING_WATER], counts[B_SNOW_LAYER]);
        CHECK(counts[B_COAL_ORE] > 1000);
        CHECK(counts[B_MOB_SPAWNER] + counts[B_RAIL] + counts[B_FENCE] > 0);
        world_reset();
        gen_destroy(g);
    }
    {
        g = gen_create("default", "", SEED, -1, 1);
        w->generator = g;
        w->dimension = -1;
        const int R = 10;
        for (int cx = -R; cx <= R; cx++)
            for (int cz = -R; cz <= R; cz++) world_get_chunk(w, cx, cz);
        long bricks = 0, glow = 0, quartz = 0;
        for (int cx = -R + 1; cx < R; cx++)
            for (int cz = -R + 1; cz < R; cz++) {
                Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
                for (int y = 0; y < 128; y++)
                    for (int z = 0; z < 16; z++)
                        for (int x = 0; x < 16; x++) {
                            int id = chunk_block(c, x, y, z) >> 4;
                            bricks += id == B_NETHER_BRICK;
                            glow += id == B_GLOWSTONE;
                            quartz += id == B_QUARTZ_ORE;
                        }
            }
        printf("nether %dx%d: nether brick %ld glowstone %ld quartz %ld\n", 2 * R - 1, 2 * R - 1, bricks, glow, quartz);
        CHECK(glow > 0 && quartz > 0);
        world_reset();
        gen_destroy(g);
        w->dimension = 0;
    }

    /* ---- structures: locate each type like /locate, populate around it, check blocks, tile entities, entities ---- */
    {
        static const char *names[] = {"Village", "Temple", "Mineshaft", "Monument", "Mansion", "Stronghold"};
        for (int si = 0; si < 6; si++) {
            g = gen_create("default", "", SEED, 0, 1);
            w->generator = g;
            nspawned = 0;
            int fx = 0, fz = 0;
            gen_warm_structures(g, w, 0, 0);    /* the spawn chunks: MapGenStronghold gets its world */
            int found = structs_find_nearest(g, w, names[si], 0, 0, &fx, &fz);
            /* MapGenMineshaft.getNearestStructurePos seeds its Random with (x ^ z) ^ seed, unlike generation, so vanilla
             * /locate Mineshaft points at chunks without one; probe a fixed area far enough out that the distance
             * term (nextInt(80) < max(|x|,|z|)) always passes instead. */
            if (si == 2) { fx = 1600; fz = 1600; }
            CHECK(found);
            if (!found) { gen_destroy(g); continue; }
            const int R = si == 4 ? 7 : 5;
            for (int cx = (fx >> 4) - R; cx <= (fx >> 4) + R; cx++)
                for (int cz = (fz >> 4) - R; cz <= (fz >> 4) + R; cz++) world_get_chunk(w, cx, cz);
            long counts[256] = {0};
            int loot_n = 0;
            char loot_seen[512] = "";
            for (int cx = (fx >> 4) - R + 1; cx < (fx >> 4) + R; cx++)
                for (int cz = (fz >> 4) - R + 1; cz < (fz >> 4) + R; cz++) {
                    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
                    for (int y = 0; y < 256; y++)
                        for (int z = 0; z < 16; z++)
                            for (int x = 0; x < 16; x++) counts[chunk_block(c, x, y, z) >> 4]++;
                    for (int i = 0; c->tile_entities_nbt && i < c->tile_entities_nbt->count; i++) {
                        const char *lt = nbt_string(c->tile_entities_nbt->children[i], "LootTable", NULL);
                        if (!lt) continue;
                        loot_n++;
                        if (!strstr(loot_seen, lt + 17) && strlen(loot_seen) + strlen(lt) < sizeof loot_seen - 2) {
                            strcat(loot_seen, lt + 17); /* skip "minecraft:chests/" */
                            strcat(loot_seen, " ");
                        }
                    }
                }
            int villagers = count_spawned("villager") + count_spawned("zombie_villager");
            printf("%-10s at %6d %6d (biome %3d): loot chests %d [%s] villagers %d witch %d elders %d illagers %d minecart chests %d"
                   " | path %ld rails %ld prismarine %ld portal frames %ld dark oak planks %ld snow %ld\n",
                   names[si], fx, fz, gen_biome_at(g, fx, fz), loot_n, loot_seen, villagers, count_spawned("witch"),
                   count_spawned("elder_guardian"), count_spawned("evocation_illager") + count_spawned("vindication_illager"),
                   count_spawned("chest_minecart"), counts[B_GRASS_PATH], counts[B_RAIL], counts[B_PRISMARINE],
                   counts[B_END_PORTAL_FRAME], counts[B_PLANKS], counts[B_SNOW]);
            switch (si) {
            case 0: CHECK(villagers > 0); CHECK(counts[B_GRASS_PATH] + counts[B_GRAVEL] > 0); break;
            case 1: CHECK(loot_n > 0 || count_spawned("witch") > 0 || counts[B_SNOW] > 0); break;
            case 2: CHECK(counts[B_RAIL] > 0); CHECK(counts[B_WEB] > 0); break;
            case 3: CHECK(counts[B_PRISMARINE] > 1000); CHECK(count_spawned("elder_guardian") == 3); break;
            case 4: if (have_resources) CHECK(loot_n > 0 && count_spawned("evocation_illager") + count_spawned("vindication_illager") > 0); break;
            case 5: CHECK(counts[B_END_PORTAL_FRAME] == 12); CHECK(loot_n > 0); break;
            }
            world_reset();
            gen_destroy(g);
        }
    }

    /* ---- regression pins: values this port produces for SEED, plus invariants derived from the vanilla code ---- */
    {
        g = gen_create("default", "", SEED, 0, 1);
        w->generator = g;
        /* biome ids along z = 0 (BiomeProvider.getBiome, i.e. the voronoi index layer) */
        printf("biome line z=0:");
        int line[17];
        for (int i = 0; i <= 16; i++) { line[i] = gen_biome_at(g, -2048 + i * 256, 0); printf(" %d", line[i]); }
        static const int line_pin[17] = {34, 3, 27, 1, 3, 4, 3, 6, 6, 165, 0, 0, 16, 1, 24, 134, 4};
        for (int i = 0; i <= 16; i++) CHECK(line[i] == line_pin[i]);
        printf("\n");
        /* surface height (top non-air block of the unpopulated chunk) at named coordinates */
        static const int hx[6] = {0, 100, -500, 777, 64, 256}, hz[6] = {0, -11, 300, -1234, -128, 192};
        int heights[6];
        printf("surface heights:");
        for (int i = 0; i < 6; i++) {
            Chunk *c = gen_generate_chunk(g, w, hx[i] >> 4, hz[i] >> 4);
            int top = 0;
            for (int y = 255; y >= 0; y--) if (chunk_block(c, hx[i] & 15, y, hz[i] & 15)) { top = y; break; }
            heights[i] = top;
            printf(" (%d,%d)=%d:%d", hx[i], hz[i], top, chunk_block(c, hx[i] & 15, top, hz[i] & 15) >> 4);
            for (int s = 0; s < 16; s++) free(c->sections[s]);
            free(c);
        }
        printf("\n");
        static const int height_pin[6] = {62, 63, 68, 62, 79, 87};
        for (int i = 0; i < 6; i++) CHECK(heights[i] == height_pin[i]);
        /* structure positions (/locate from the origin) */
        static const char *snames[] = {"Village", "Temple", "Monument", "Mansion", "Stronghold", "Mineshaft"};
        int spos[6][2];
        gen_warm_structures(g, w, 0, 0);
        for (int i = 0; i < 6; i++) {
            spos[i][0] = spos[i][1] = 0;
            CHECK(structs_find_nearest(g, w, snames[i], 0, 0, &spos[i][0], &spos[i][1]));
            printf("locate %s: %d %d\n", snames[i], spos[i][0], spos[i][1]);
        }
        static const int spos_pin[6][2] = {{-776, 824}, {-760, 680}, {1304, 792}, {-1032, 632}, {-872, 1576}, {-952, -856}};
        for (int i = 0; i < 6; i++) CHECK(spos[i][0] == spos_pin[i][0] && spos[i][1] == spos_pin[i][1]);
        /* vanilla-derived invariants: village/temple chunks sit in the first 24 chunks of their 32-chunk cell,
         * monuments in deep ocean, first-ring strongholds 88..168 chunks from the origin (4*32 +- 1.25*32) */
        for (int i = 0; i < 2; i++) {
            int cx = spos[i][0] >> 4, cz = spos[i][1] >> 4;
            CHECK(((cx % 32) + 32) % 32 < 24 && ((cz % 32) + 32) % 32 < 24);
        }
        CHECK(gen_biome_at(g, spos[2][0], spos[2][1]) == BIOME_DEEP_OCEAN);
        {
            double d = sqrt((double)(spos[4][0] >> 4) * (spos[4][0] >> 4) + (double)(spos[4][1] >> 4) * (spos[4][1] >> 4));
            CHECK(d >= 87.0 && d <= 169.0);
        }
        /* ore histogram of one populated chunk */
        for (int cx = 9; cx <= 11; cx++)
            for (int cz = 9; cz <= 11; cz++) world_get_chunk(w, cx, cz);
        Chunk *c = world_get_chunk_if_loaded(w, 10, 10);
        int ores[6] = {count_id(c, B_COAL_ORE), count_id(c, B_IRON_ORE), count_id(c, B_GOLD_ORE), count_id(c, B_REDSTONE_ORE),
                       count_id(c, B_DIAMOND_ORE), count_id(c, B_LAPIS_ORE)};
        printf("chunk 10,10 ores coal %d iron %d gold %d redstone %d diamond %d lapis %d, hash %08x\n", ores[0], ores[1],
               ores[2], ores[3], ores[4], ores[5], chunk_hash(c));
        CHECK(ores[0] == 172 && ores[1] == 82 && ores[2] == 56 && ores[3] == 22 && ores[4] == 0 && ores[5] == 11);
        if (have_resources) CHECK(chunk_hash(c) == 0x9eeae6c7u);   /* desert fossils need the templates */
        world_reset();
        /* BiomeMesa.genTerrainBlocks only counts stone blocks towards its 15-block limit: the mesa surface near
         * (64,-128) is clay/sand, never bare stone */
        {
            Chunk *m = gen_generate_chunk(g, w, 64 >> 4, -128 >> 4);
            int stone_tops = 0, clay_tops = 0;
            for (int x = 0; x < 16; x++)
                for (int z = 0; z < 16; z++) {
                    int top = 0;
                    for (int y = 255; y >= 0; y--) if (chunk_block(m, x, y, z)) { top = y; break; }
                    int id = chunk_block(m, x, top, z) >> 4;
                    int b = m->biomes[(z << 4) | x];
                    if (b != BIOME_MESA && b != BIOME_MUTATED_MESA) continue;
                    if (id == B_STONE) stone_tops++;
                    if (id == B_HARDENED_CLAY || id == B_STAINED_HARDENED_CLAY || id == B_SAND) clay_tops++;
                }
            printf("mesa chunk: clay/sand tops %d, stone tops %d\n", clay_tops, stone_tops);
            CHECK(clay_tops > 0 && stone_tops == 0);
            for (int s = 0; s < 16; s++) free(m->sections[s]);
            free(m);
        }
        gen_destroy(g);
    }
    /* ---- the End: obsidian spikes each get their ender crystal ---- */
    {
        g = gen_create("default", "", SEED, 1, 1);
        w->generator = g;
        w->dimension = 1;
        nspawned = 0;
        for (int cx = -5; cx <= 5; cx++)
            for (int cz = -5; cz <= 5; cz++) world_get_chunk(w, cx, cz);
        long obsidian = 0;
        for (int cx = -4; cx <= 4; cx++)
            for (int cz = -4; cz <= 4; cz++) obsidian += count_id(world_get_chunk_if_loaded(w, cx, cz), B_OBSIDIAN);
        printf("end: obsidian %ld, ender crystals %d\n", obsidian, count_spawned("ender_crystal"));
        CHECK(count_spawned("ender_crystal") == 10);
        CHECK(obsidian > 1000);
        world_reset();
        gen_destroy(g);
        w->dimension = 0;
    }

    /* ---- the same chunks vanilla 1.12.2 itself generated (tests/oracle/genverify.c) ---- */
    test_vanilla_oracle(w);

    /* ---- structure starts saved to and read from <world>/data/<Name>.dat ---- */
    test_structure_io(w);

    /* ---- other generators ---- */
    static const char *types[] = {"largeBiomes", "amplified", "customized", "default_1_1", "flat"};
    for (int i = 0; i < 5; i++) {
        g = gen_create(types[i], "", SEED, 0, 1);
        w->generator = g;
        Chunk *c = world_get_chunk(w, 0, 0);
        world_get_chunk(w, 1, 0); world_get_chunk(w, 0, 1); world_get_chunk(w, 1, 1);
        int top = 0;
        for (int y = 255; y >= 0; y--) if (chunk_block(c, 8, y, 8)) { top = y; break; }
        printf("%-12s chunk 0,0 hash %08x top@8,8 = %d biome %d\n", types[i], chunk_hash(c), top, c->biomes[8 * 16 + 8]);
        world_reset();
        gen_destroy(g);
    }
    /* WorldProvider: Biome.getBiome(flatGeneratorInfo.getBiome(), Biomes.DEFAULT) - an unknown id is Ocean, a known one kept */
    g = gen_create("flat", "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;200;", SEED, 0, 1);
    CHECK(g->single_biome == 0);
    gen_destroy(g);
    g = gen_create("flat", "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;6;", SEED, 0, 1);
    CHECK(g->single_biome == 6);
    gen_destroy(g);
    for (int dim = -1; dim <= 1; dim += 2) {
        g = gen_create("default", "", SEED, dim, 1);
        w->generator = g;
        w->dimension = dim;
        Chunk *c = world_get_chunk(w, 0, 0);
        world_get_chunk(w, 1, 0); world_get_chunk(w, 0, 1); world_get_chunk(w, 1, 1);
        printf("dimension %d chunk 0,0 hash %08x non-air %d\n", dim, chunk_hash(c), 16 * 16 * 256 - count_id(c, 0));
        world_reset();
        gen_destroy(g);
    }

    test_sweep_worldgen(w);

    if (fails) printf("%d FAILURES\n", fails);
    else printf("all gen tests passed\n");
    return fails ? 1 : 0;
}
