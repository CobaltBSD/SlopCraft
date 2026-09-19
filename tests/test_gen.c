/* test_gen.c - world generation tests without the block registry.
 * Links only gen_*.c + mathx.c + util.c + json.c + nbt.c + compress.c + zip.c; the World / block-state functions the
 * generator needs are provided here by a minimal in-memory world that stores legacy (id << 4 | meta) values.
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/test_gen.exe tests/test_gen.c \
 *     src/gen.c src/gen_noise.c src/gen_layer.c src/gen_biome.c src/gen_overworld.c src/gen_carvers.c \
 *     src/gen_features.c src/gen_structures.c src/gen_flat.c src/gen_hell.c src/gen_end.c \
 *     src/mathx.c src/util.c src/json.c src/nbt.c src/compress.c src/zip.c && ./build/test_gen.exe
 * The structure section reads templates from libraries/.../minecraft-1.12.2-client.jar (data only) when present. */
#include "../src/gen.h"
#include "../src/gen_biome.h"
#include "../src/world.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ------------------------------------------------------------------ stubs for the linker */
BState block_state_from_legacy(int id, int meta) { return BS_MAKE(id, meta); }
BState bs_parse(const char *str) { (void)str; return BS_AIR; }                      /* templates need the registry */
/* templates: read straight from the vanilla client jar when it is present (as the game does); block states then
 * come from gen_block_id_from_name (meta 0) because bs_parse needs the block registry */
static Zip *jar;
uint8_t *assets_load(const char *ns, const char *path, size_t *len) {
    if (!jar) return NULL;
    char name[512];
    snprintf(name, sizeof name, "assets/%s/%s", ns && *ns ? ns : "minecraft", path);
    return zip_read(jar, name, len);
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
static struct { char name[40]; double x, y, z; int prof; char loot[64]; } spawned[MAX_SPAWNED];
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

int main(void) {
    jar = zip_open("libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar");
    if (!jar) printf("client jar not found: template structures (igloos, end cities, mansions, fossils) are skipped\n");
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
            case 4: if (jar) CHECK(loot_n > 0 && count_spawned("evocation_illager") + count_spawned("vindication_illager") > 0); break;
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
        if (jar) CHECK(chunk_hash(c) == 0x9eeae6c7u);   /* desert fossils need the templates */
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

    if (fails) printf("%d FAILURES\n", fails);
    else printf("all gen tests passed\n");
    return fails ? 1 : 0;
}
