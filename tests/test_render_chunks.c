/* test_render_chunks.c - headless tests for render_chunks.c / render_block.c / render_colors.c / render_util.c.
 * Builds a World by hand, registers air/stone (+ the real liquids family), stubs the model system with a unit cube
 * and checks face culling, smooth lighting (AmbientOcclusionFace) against hand-computed values and fluid heights.
 *
 * Build (Git Bash, project root):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc tests/test_render_chunks.c src/render_util.c \
 *     src/render_colors.c src/render_block.c src/render_chunks.c src/world.c src/region.c src/block.c src/mathx.c \
 *     src/util.c src/compress.c src/zip.c src/png.c src/json.c src/nbt.c src/blocks_liquids.c src/datafix.c \
 *     src/ultrafps.c src/memprofile.c src/render_gl.c src/render_terrain_glsl.c \
 *     -Itools/deps/include -o build/test_render_chunks.exe -lopengl32 -lgdi32 -luser32 \
 *     -Ltools/deps/lib -lpng -lz && ./build/test_render_chunks.exe
 */
#include "../src/render.h"
#include "../src/blocks_internal.h"

/* world.c loads/saves chunk entities through the entity system, which this test does not link */
struct Chunk;
void entities_load_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void entities_save_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void entities_unload_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void dragon_fight_save(World *w) { (void)w; }
Entity *entity_summon(World *w, const char *name, double x, double y, double z) { (void)w; (void)name; (void)x; (void)y; (void)z; return 0; }
double plat_time(void) { return 0.0; }
int world_entity_count(World *w) { (void)w; return 0; }
Entity *world_entity_at(World *w, int i) { (void)w; (void)i; return 0; }
/* ... nor the generator pool, the generator's world hooks or the tile entities (gen.h, tileentity.h) */
struct ChunkGenerator;
struct Nbt;
void gen_prefetch(struct ChunkGenerator *g, int cx, int cz) { (void)g; (void)cx; (void)cz; }
void gen_prefetch_read(struct ChunkGenerator *g, const char *region_dir, int cx, int cz) { (void)g; (void)region_dir; (void)cx; (void)cz; }
void gen_prefetch_round(struct ChunkGenerator *g) { (void)g; }
struct Nbt *gen_pool_take_read(struct ChunkGenerator *g, int cx, int cz, int *found) { (void)g; (void)cx; (void)cz; *found = 0; return 0; }
struct Nbt *(*gen_pool_read_fn)(const char *region_dir, int cx, int cz);
void (*gen_pool_light_fn)(struct Chunk *c, int has_sky_light);
void gen_pool_set_sky(struct ChunkGenerator *g, int has_sky_light) { (void)g; (void)has_sky_light; }
void (*gw_notify_neighbors_fn)(World *w, int x, int y, int z, int block_id);
void (*gw_tile_mark_dirty_fn)(World *w, int x, int y, int z);
void (*gw_immediate_tick_fn)(World *w, int x, int y, int z, int block_id, JRandom *rand);
struct Nbt *tile_get(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; return 0; }
void tile_order_chunk_loaded(World *w, struct Chunk *c) { (void)w; (void)c; }
void tile_spawners_chunk_read(World *w, struct Chunk *c) { (void)w; (void)c; }
/* entity.c's Math.random (blocks_liquids.c draws from it; entity.c is not linked) */
double java_math_random(void) { return 0.5; }
/* render_shader.c's capability flags: no GL here, so every optional path is off */
#include "../src/render_shader.h"
const GlCaps *gl_caps(void) { static GlCaps none; return &none; }
void *gl_proc_checked(int has_core, const char *core, int has_ext, const char *ext) {
    (void)has_core; (void)core; (void)has_ext; (void)ext;
    return 0;
}
int gl_has_extension(const char *name) { (void)name; return 0; }
#include "../src/gen.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/options.h"    /* g_options: render_chunks.c reads Options.useVbo */
#include "../src/memprofile.h" /* the parked columns test runs under whichever SC_MEMORY_PROFILE says */
#include <stdlib.h>
#include <string.h>
#include <math.h>
/* item.c is not linked: world.c's level.dat and missing-mapping code asks it about items, which no test here has */
const Item *item_by_id(int id) { (void)id; return NULL; }
const Item *item_by_name(const char *name) { (void)name; return NULL; }
void item_alias_add(const char *from, const char *to) { (void)from; (void)to; }

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
/* the render_*.c files' internal exports (chunks_debug_*, lightmap_sample, render_now_seconds) are in render.h */

/* ======================================================================== stubs */

int g_leaves_fancy = 1;
int g_leaves_lite_any;              /* blocks_all.c's: the far ring's reduced detail (render_chunks.c) */
SC_THREAD_LOCAL int t_leaves_lite;

/* render_chunks.c reads Options.useVbo and resolves the ARB_vertex_buffer_object entry points through the platform
 * layer. Neither options.c nor a platform backend is linked here and there is no GL context, so useVbo stays 0 and
 * the vertex buffer path is never taken; the test only exercises the meshing, which is context-free. */
Options g_options;
void *plat_gl_proc(const char *name) { (void)name; return NULL; }
void plat_get_size(int *w, int *h) { *w = *h = 0; }   /* render_gl.c's glx_clear: no window */

static BState air_actual(const Block *b, BState s, World *w, int x, int y, int z) { return s; }
static int d_false(const Block *b, BState s) { return 0; }
static RenderType air_render(const Block *b, BState s) { return RENDER_INVISIBLE; }
static const BlockClass AIR_CLASS = {
    .java_name = "BlockAir", .actual_state = air_actual, .is_opaque_cube = d_false, .is_full_cube = d_false,
    .render_type = air_render,
};
static const BlockClass STONE_CLASS = { .java_name = "BlockStone" };

void blocks_register_all(void) {
    block_register(0, "air", &AIR_CLASS, &MAT_AIR, 0);
    Block *st = block_register(1, "stone", &STONE_CLASS, &MAT_ROCK, 0);
    block_set_hardness(st, 1.5f);
    blocks_register_liquids();
}

int biome_grass_color(World *w, int x, int y, int z) { return 0x91BD59; }
int biome_foliage_color(World *w, int x, int y, int z) { return 0x77AB2F; }
int biome_water_color(World *w, int x, int y, int z) { return 0x3F76E4; }
int tile_flower_pot_contents(World *w, int x, int y, int z, int *item_damage) { return -1; }
uint8_t *assets_load_png(const char *ns, const char *path, int *w, int *h) { return NULL; }
void block_drop_as_item(const Block *b, World *w, int x, int y, int z, BState s, int fortune) {}
void block_observer_notify(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz) {}
void tile_on_block_changed(World *w, int x, int y, int z, BState old_state, BState new_state) {}
void entity_collect_collision_boxes(World *w, Entity *except, AABB area, BoxList *out) {}
void world_play_event(World *w, Entity *except, int type, int x, int y, int z, int data) {}
void entity_fall(Entity *e, float dist, float damage_multiplier) {}
void entity_set_motion_y(Entity *e, double my) {}
Facing entity_horizontal_facing(const Entity *e) { return FACE_NORTH; }
void entity_set_portal(Entity *e, int x, int y, int z) {}
void entity_change_dimension(Entity *e, int dimension) {}
void world_play_sound(World *w, Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch) {}
void world_spawn_particle(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {}
int block_is_exception_for_attaching(const Block *b) { return 0; }
ChunkGenerator *gen_create(const char *generator_name, const char *options, int64_t seed, int dimension, int map_features) { return NULL; }
void gen_destroy(ChunkGenerator *g) {}
int gen_chunk_check_light(ChunkGenerator *g, struct World *w, struct Chunk *c) { return 1; }
void gen_provider_biomes(ChunkGenerator *g, int x, int z, int w, int h, int *out) { for (int i = 0; i < w * h; i++) out[i] = 1; }
struct Chunk *gen_generate_chunk(ChunkGenerator *g, struct World *w, int cx, int cz) { return NULL; }
void gen_populate_around(ChunkGenerator *g, struct World *w, int cx, int cz) {}
int gen_biome_at(ChunkGenerator *g, int x, int z) { return 1; }
void gen_find_spawn(ChunkGenerator *g, struct World *w, int *x, int *y, int *z) {}
void gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {}
void gen_warm_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {}
void gen_prewarm(void) {}
void gen_create_bonus_chest(struct World *w) {}
void nav_on_block_update(World *w, int x, int y, int z, BState old, BState s) {}
Nbt *tile_get_or_create(World *w, int x, int y, int z) { return NULL; }
/* world.c updateBlocks (weather) hooks */
void lightning_weather_tick_chunk(World *w, struct Chunk *c, int raining, int thundering) {}
float gen_biome_temperature_at(int id, int x, int y, int z) { return 0.8f; }
int gen_biome_can_rain(int id) { return 1; }
void cauldron_fill_with_rain(World *w, int x, int y, int z) {}
/* render_colors.c resource-pack generation counter, and world.c's save-side structure data hooks */
int assets_generation(void) { return 0; }
void structs_save_data(ChunkGenerator *g, struct World *w) {}
void (*structs_file_writer)(const char *path, const struct Nbt *root, int via_tmp);

/* ---- model system stub: unit cube for stone, like FaceBakery output of block/cube_all ---- */
static Sprite g_sprites[6];
static BakedModel g_cube;

static const uint8_t FACE_VERT[6][4][3] = {
    {{FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}},
    {{FACE_WEST, FACE_UP, FACE_NORTH}, {FACE_WEST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_NORTH}},
    {{FACE_EAST, FACE_UP, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_UP, FACE_NORTH}},
    {{FACE_WEST, FACE_UP, FACE_SOUTH}, {FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_SOUTH}},
    {{FACE_WEST, FACE_UP, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_WEST, FACE_UP, FACE_SOUTH}},
    {{FACE_EAST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_UP, FACE_NORTH}},
};

static void setup_models(void) {
    static const char *names[6] = {"missingno", "blocks/stone", "blocks/water_still", "blocks/water_flow", "blocks/lava_still", "blocks/lava_flow"};
    for (int i = 0; i < 6; i++) {
        snprintf(g_sprites[i].name, sizeof g_sprites[i].name, "%s", names[i]);
        g_sprites[i].w = g_sprites[i].h = 16;
        g_sprites[i].u0 = (float)i / 8.0f; g_sprites[i].u1 = (float)(i + 1) / 8.0f;
        g_sprites[i].v0 = 0.0f; g_sprites[i].v1 = 0.125f;
    }
    static BakedQuad quads[6];
    float p[6];
    p[FACE_WEST] = 0; p[FACE_DOWN] = 0; p[FACE_NORTH] = 0; p[FACE_EAST] = 1; p[FACE_UP] = 1; p[FACE_SOUTH] = 1;
    for (int f = 0; f < 6; f++) {
        BakedQuad *q = &quads[f];
        for (int i = 0; i < 4; i++) {
            for (int k = 0; k < 3; k++) q->pos[i][k] = p[FACE_VERT[f][i][k]];
            q->uv[i][0] = (i == 0 || i == 1) ? g_sprites[1].u0 : g_sprites[1].u1;
            q->uv[i][1] = (i == 0 || i == 3) ? g_sprites[1].v0 : g_sprites[1].v1;
        }
        q->face = (Facing)f; q->tint_index = -1; q->shade = 1; q->cull_face = (int8_t)f; q->sprite = 1;
    }
    g_cube.quads = quads; g_cube.quad_count = 6; g_cube.ambient_occlusion = 1;
}

int models_get_for_state(BState actual, int x, int y, int z, const BakedModel **out, int max) {
    if (BS_ID(actual) != ID_STONE || max < 1) return 0;
    out[0] = &g_cube;
    return 1;
}
/* the same model as a variant set, for blockrender_block_hidden (render_block.c) */
int models_get_state_sets(BState s, const ModelVariantSet **out, int max) {
    static BakedModel *one[1] = {&g_cube};
    static int weight[1] = {1};
    static const ModelVariantSet set = {one, weight, 1, 1};
    if (BS_ID(s) != ID_STONE || max < 1) return 0;
    out[0] = &set;
    return 1;
}
const struct BakedModel *(*g_models_mod_state)(uint32_t s, int x, int y, int z, int *handled);
const Sprite *models_sprite(int index) { return index >= 0 && index < 6 ? &g_sprites[index] : NULL; }
int models_find_sprite(const char *name) {
    for (int i = 0; i < 6; i++) if (!strcmp(g_sprites[i].name, name)) return i;
    return -1;
}
const Sprite *models_missing_sprite(void) { return &g_sprites[0]; }

/* ======================================================================== hand-built world */

static uint32_t chunk_hash(int cx, int cz) { return (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u; }

static World *make_world(void) {
    World *w = xcalloc(1, sizeof *w);
    w->has_sky_light = 1;
    w->chunk_hash_cap = 64;
    w->chunk_hash = xcalloc(64, sizeof(Chunk *));
    for (int cx = -2; cx <= 2; cx++)
        for (int cz = -2; cz <= 2; cz++) {
            Chunk *c = xcalloc(1, sizeof *c);
            c->cx = cx; c->cz = cz; c->loaded = 1;
            memset(c->biomes, 1, sizeof c->biomes);
            uint32_t h = chunk_hash(cx, cz) & 63u;
            c->hash_next = w->chunk_hash[h];
            w->chunk_hash[h] = c;
            w->chunk_count++;
        }
    return w;
}

static void set_nib(uint8_t *a, int i, int v) {
    int sh = (i & 1) << 2;
    a[i >> 1] = (uint8_t)((a[i >> 1] & ~(15 << sh)) | ((v & 15) << sh));
}

static ChunkSection *section_at(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return NULL;
    ChunkSection *s = c->sections[y >> 4];
    if (!s) {
        s = c->sections[y >> 4] = xcalloc(1, sizeof *s);
        s->y_base = (y >> 4) << 4;
        memset(s->sky_light, 0xFF, sizeof s->sky_light);   /* open sky everywhere */
    }
    return s;
}

static int sidx(int x, int y, int z) { return ((y & 15) << 8) | ((z & 15) << 4) | (x & 15); }

static void put(World *w, int x, int y, int z, int id, int meta) {
    ChunkSection *s = section_at(w, x, y, z);
    int i = sidx(x, y, z);
    if (s->blocks[i] >> 4) s->block_ref_count--;
    s->blocks[i] = (uint16_t)(id << 4 | meta);
    if (id) s->block_ref_count++;
    set_nib(s->sky_light, i, (id == ID_STONE) ? 0 : 15);
}

static void set_block_light(World *w, int x, int y, int z, int v) { set_nib(section_at(w, x, y, z)->block_light, sidx(x, y, z), v); }

/* A world of (2*radius+1)^2 loaded chunks with one block of stone at y = 0 under all of them and air above, for
 * the visibility-walk reach test. One block thick, so every column has geometry in exactly one section and the
 * count the walk should reach is a number and not an estimate. */
static World *make_flat_world(int radius) {
    World *w = xcalloc(1, sizeof *w);
    w->has_sky_light = 1;
    w->chunk_hash_cap = 1024;
    w->chunk_hash = xcalloc((size_t)w->chunk_hash_cap, sizeof(Chunk *));
    for (int cx = -radius; cx <= radius; cx++)
        for (int cz = -radius; cz <= radius; cz++) {
            Chunk *c = xcalloc(1, sizeof *c);
            c->cx = cx; c->cz = cz; c->loaded = 1;
            memset(c->biomes, 1, sizeof c->biomes);
            uint32_t h = chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1);
            c->hash_next = w->chunk_hash[h];
            w->chunk_hash[h] = c;
            w->chunk_count++;
        }
    for (int cx = -radius; cx <= radius; cx++)
        for (int cz = -radius; cz <= radius; cz++)
            for (int lx = 0; lx < 16; lx++)
                for (int lz = 0; lz < 16; lz++)
                    put(w, cx * 16 + lx, 0, cz * 16 + lz, ID_STONE, 0);
    return w;
}

/* A strip of chunks along z, three wide (x -1..1) and `len` long each way, stone at y 0 - the far ring's test: a render
 * distance of 128 without the 66 000 chunks a full square would be. Only the middle column's sections can be built
 * (a build wants the four chunks beside it loaded). */
static World *make_strip_world(int len) {
    World *w = xcalloc(1, sizeof *w);
    w->has_sky_light = 1;
    w->chunk_hash_cap = 2048;
    w->chunk_hash = xcalloc((size_t)w->chunk_hash_cap, sizeof(Chunk *));
    for (int cx = -1; cx <= 1; cx++)
        for (int cz = -len; cz <= len; cz++) {
            Chunk *c = xcalloc(1, sizeof *c);
            c->cx = cx; c->cz = cz; c->loaded = 1;
            memset(c->biomes, 1, sizeof c->biomes);
            uint32_t h = chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1);
            c->hash_next = w->chunk_hash[h];
            w->chunk_hash[h] = c;
            w->chunk_count++;
        }
    for (int cx = -1; cx <= 1; cx++)
        for (int cz = -len; cz <= len; cz++)
            for (int lx = 0; lx < 16; lx++)
                for (int lz = 0; lz < 16; lz++) put(w, cx * 16 + lx, 0, cz * 16 + lz, ID_STONE, 0);
    return w;
}

static void clear_world(World *w) {
    for (int cx = -2; cx <= 2; cx++)
        for (int cz = -2; cz <= 2; cz++) {
            Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
            for (int s = 0; s < 16; s++) { free(c->sections[s]); c->sections[s] = NULL; }
        }
}

/* the quad (4 consecutive vertices) of `layer` whose vertices all lie in the plane axis==value and inside the
 * unit square starting at (a0, b0) of the other two axes; returns first vertex index or -1 */
static int find_quad(int layer, int count, int axis, float value, float a0, float b0) {
    int ax = axis == 0 ? 1 : 0, bx = axis == 2 ? 1 : 2;
    for (int q = 0; q < count; q++) {
        int ok = 1;
        for (int i = 0; i < 4 && ok; i++) {
            float v[10];
            chunks_debug_vertex(layer, q * 4 + i, v);
            if (fabsf(v[axis] - value) > 1e-4f) ok = 0;
            if (v[ax] < a0 - 1e-4f || v[ax] > a0 + 1.0001f || v[bx] < b0 - 1e-4f || v[bx] > b0 + 1.0001f) ok = 0;
        }
        if (ok) return q * 4;
    }
    return -1;
}

/* Pump chunks_update until the batcher has nothing left to hand back, and return how many sections it collected
 * altogether. The meshes are built on the batcher's threads, so a section queued by one call comes back on some
 * later one, a few at a time; what a single call takes only measures the scheduler. */
static int collect_all(void) {
    /* A frame is a visibility walk and then a rebuild pass over what it reached (setupTerrain's renderInfos loop),
     * so the settle has to run both: chunks_update on its own has no candidates to find. */
    return chunks_debug_settle(8.0, 64.0, 8.0, 400);
}

/* The translucent layer must come out back to front: quad n's centre is never farther from the camera than quad
 * n-1's. Positions from chunks_debug_vertex are relative to the section origin, so the camera is too. Reports the
 * x of the first and last quad's centre, which says which end of a line of blocks is drawn first. */
static void sorted_from(int nq, float cx, float cy, float cz, float *first_x, float *last_x) {
    float prev = 3.4e38f;
    int bad = 0;
    for (int q = 0; q < nq; q++) {
        float mx = 0, my = 0, mz = 0, v[10];
        for (int k = 0; k < 4; k++) {
            chunks_debug_vertex(LAYER_TRANSLUCENT, q * 4 + k, v);
            mx += v[0] * 0.25f; my += v[1] * 0.25f; mz += v[2] * 0.25f;
        }
        float dx = mx - cx, dy = my - cy, dz = mz - cz;
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > prev + 1e-3f) bad++;
        prev = d2;
        if (q == 0) *first_x = mx;
        if (q == nq - 1) *last_x = mx;
    }
    printf("  sorted from (%g,%g,%g): %d out of order, first quad x %.2f last %.2f\n",
           (double)cx, (double)cy, (double)cz, bad, (double)*first_x, (double)*last_x);
    CHECK(bad == 0);
}

/* ======================================================================== tests */

int main(void) {
    blocks_init();
    setup_models();
    World *w = make_world();
    RenderSettings rs = {8, 2, 1, 4, 1};
    chunks_init(w, &rs);
    int counts[LAYER_COUNT];

    /* 1. single stone block in open air -> 6 quads */
    put(w, 8, 64, 8, ID_STONE, 0);
    int total = chunks_debug_build_section(w, 0, 4, 0, counts);
    printf("single stone: total %d solid %d\n", total, counts[LAYER_SOLID]);
    CHECK(total == 6 && counts[LAYER_SOLID] == 6);

    /* 2. top face AO of an unobstructed block = full brightness */
    int q = find_quad(LAYER_SOLID, counts[LAYER_SOLID], 1, 1.0f, 8.0f, 8.0f);
    CHECK(q >= 0);
    for (int i = 0; q >= 0 && i < 4; i++) {
        float v[10];
        chunks_debug_vertex(LAYER_SOLID, q + i, v);
        printf("  top v%d pos(%g,%g,%g) rgb(%g,%g,%g) sky %g blk %g\n", i, v[0], v[1], v[2], v[5], v[6], v[7], v[8], v[9]);
        CHECK(v[5] == 255.0f && v[6] == 255.0f && v[7] == 255.0f);
        CHECK(v[8] == 240.0f && v[9] == 0.0f);
    }
    /* side shade: north face = 0.8 -> (int)(255*0.8f) = 204 */
    q = find_quad(LAYER_SOLID, counts[LAYER_SOLID], 2, 8.0f, 8.0f, 0.0f);
    CHECK(q >= 0);
    if (q >= 0) { float v[10]; chunks_debug_vertex(LAYER_SOLID, q, v); CHECK(v[5] == 204.0f); }

    /* 3. two adjacent -> 10 quads */
    put(w, 9, 64, 8, ID_STONE, 0);
    total = chunks_debug_build_section(w, 0, 4, 0, counts);
    printf("two adjacent stones: %d\n", total);
    CHECK(total == 10);

    /* 4. corner AO case: stone diagonally above-south of (8,64,8), block light 14 at the air block east-above.
     * Hand evaluation of AmbientOcclusionFace.updateVertexBrightness for the UP face (flag0 = true, pos2 = (8,65,8)):
     *   corners E,W,N,S: c0=(9,65,8) air blk14, c1=(7,65,8) air, c2=(8,65,7) air, c3=(8,65,9) stone (ao 0.2, light 0)
     *   f10=(0.2+1+1+1)/4=0.8 -> vert idx 2; f11=1 -> idx 3; f12=1 -> idx 0; f13=0.8 -> idx 1
     *   brightness: n8=0 replaced by n9; blk: idx2 (n8,n5,n3,n9)=(0+224+0+0)>>2=56, idx3 (n7,n5,n4,n9)=56, others 0 */
    put(w, 8, 65, 9, ID_STONE, 0);
    set_block_light(w, 9, 65, 8, 14);
    total = chunks_debug_build_section(w, 0, 4, 0, counts);
    printf("corner AO case: %d quads\n", total);
    CHECK(total == 16);
    q = find_quad(LAYER_SOLID, counts[LAYER_SOLID], 1, 1.0f, 8.0f, 8.0f);
    CHECK(q >= 0);
    {
        static const float exp_rgb[4] = {255, 204, 204, 255}, exp_blk[4] = {0, 0, 56, 56};
        for (int i = 0; q >= 0 && i < 4; i++) {
            float v[10];
            chunks_debug_vertex(LAYER_SOLID, q + i, v);
            printf("  top v%d pos(%g,%g,%g) rgb %g sky %g blk %g (expect %g / 240 / %g)\n", i, v[0], v[1], v[2], v[5], v[8], v[9],
                   exp_rgb[i], exp_blk[i]);
            CHECK(v[5] == exp_rgb[i] && v[8] == 240.0f && v[9] == exp_blk[i]);
        }
    }

    /* 5. flat lighting: top face uses packed light of the block above, colour = shade only */
    rs.smooth_lighting = 0;
    chunks_settings_changed(&rs);
    chunks_debug_build_section(w, 0, 4, 0, counts);
    q = find_quad(LAYER_SOLID, counts[LAYER_SOLID], 1, 1.0f, 8.0f, 8.0f);
    CHECK(q >= 0);
    for (int i = 0; q >= 0 && i < 4; i++) {
        float v[10];
        chunks_debug_vertex(LAYER_SOLID, q + i, v);
        CHECK(v[5] == 255.0f && v[8] == 240.0f && v[9] == 0.0f);
    }
    rs.smooth_lighting = 2;
    chunks_settings_changed(&rs);

    /* 6. fluids: 3x3 pool of water sources at y=70 */
    clear_world(w);
    for (int x = 4; x <= 6; x++)
        for (int z = 4; z <= 6; z++) put(w, x, 70, z, ID_WATER, 0);
    float h = liquid_block_height(w, 5, 70, 5, &MAT_WATER);
    printf("pool interior corner height %.7f\n", h);
    CHECK(fabsf(h - 0.8888889f) < 1e-6f);
    total = chunks_debug_build_section(w, 0, 4, 0, counts);
    printf("pool: total %d translucent %d\n", total, counts[LAYER_TRANSLUCENT]);
    CHECK(counts[LAYER_TRANSLUCENT] == 9 + 9 + 9 + 24);
    {
        float want = (float)(6.0 + (double)(0.8888889f - 0.001f));
        int found = 0, bad = 0;
        for (int i = 0; i < counts[LAYER_TRANSLUCENT] * 4; i++) {
            float v[10];
            chunks_debug_vertex(LAYER_TRANSLUCENT, i, v);
            if (v[0] == 5.0f && v[2] == 5.0f && v[1] > 6.5f) { found++; if (fabsf(v[1] - want) > 1e-5f) bad++; }
        }
        printf("  vertices at interior corner: %d (bad %d), expected y %.7f\n", found, bad, want);
        CHECK(found > 0 && bad == 0);
        /* still water: UVs of the top of the centre block span water_still (sprite 2), tint 0x3F76E4 */
        q = -1;
        for (int k = 0; k < counts[LAYER_TRANSLUCENT] && q < 0; k++) {
            float v[10];
            chunks_debug_vertex(LAYER_TRANSLUCENT, k * 4, v);
            if (v[0] == 5.0f && v[2] == 5.0f && v[1] > 6.5f) q = k * 4;
        }
        CHECK(q >= 0);
        if (q >= 0) {
            float v[10];
            chunks_debug_vertex(LAYER_TRANSLUCENT, q, v);
            printf("  top quad v0 uv(%g,%g) rgb(%g,%g,%g)\n", v[3], v[4], v[5], v[6], v[7]);
            CHECK(v[3] == g_sprites[2].u0 && v[4] == g_sprites[2].v0);
            CHECK(v[5] == (float)(int)((float)0x3F / 255.0f * 255.0f) && v[7] == (float)(int)((float)0xE4 / 255.0f * 255.0f));
        }
    }
    /* single isolated source: getFluidHeight = 1 - (11/9 + 3) / 14 */
    clear_world(w);
    put(w, 8, 70, 8, ID_WATER, 0);
    h = liquid_block_height(w, 8, 70, 8, &MAT_WATER);
    printf("isolated source corner height %.7f\n", h);
    CHECK(fabsf(h - (1.0f - (11.0f / 9.0f + 3.0f) / 14.0f)) < 1e-5f);
    chunks_debug_build_section(w, 0, 4, 0, counts);
    CHECK(counts[LAYER_TRANSLUCENT] == 1 + 1 + 1 + 8);

    /* 7. lightmap bilinear sampling: index = sky*16 + block (vanilla texture layout), texel = c/16 */
    {
        uint8_t lm[768], out[3];
        for (int b = 0; b < 16; b++)
            for (int s = 0; s < 16; s++) { lm[(s * 16 + b) * 3] = (uint8_t)(b * 16); lm[(s * 16 + b) * 3 + 1] = (uint8_t)(s * 16); lm[(s * 16 + b) * 3 + 2] = 0; }
        lightmap_sample(lm, 240.0f, 120.0f, out);
        printf("lightmap sample(sky 240, blk 120) = %d,%d,%d\n", out[0], out[1], out[2]);
        CHECK(out[0] == 120 && out[1] == 240);
        lightmap_sample(lm, 0.0f, 0.0f, out);
        CHECK(out[0] == 0 && out[1] == 0);
    }

    /* 8. colours */
    CHECK(block_color_multiplier(BLOCKS[ID_WATER]->default_state, w, 0, 64, 0, 0) == 0x3F76E4);
    CHECK(block_color_multiplier(BLOCKS[ID_STONE]->default_state, w, 0, 64, 0, 0) == 0xFFFFFF);
    CHECK(item_color_multiplier(298, 0, 0) == 10511680);

    /* 9. chunks_update builds sections of chunks whose 8 neighbours are loaded */
    clear_world(w);
    put(w, 8, 64, 8, ID_STONE, 0);
    put(w, 40, 64, 8, ID_STONE, 0);    /* chunk (2,0): neighbours not loaded -> not built */
    int built = collect_all();
    printf("chunks_update: built %d (the 3x3 columns whose own neighbours are loaded: %d)\n",
           built, 9 * CHUNK_SECTIONS);
    CHECK(built == 9 * CHUNK_SECTIONS);
    CHECK(collect_all() == 0);
    chunks_mark_dirty(8, 64, 8, 8, 64, 8);   /* expands by one block: sections y>>4 = 3 and 4 of column (0,0) */
    int again = collect_all();
    printf("after mark_dirty: rebuilt %d\n", again);
    CHECK(again == 2);
    chunks_shutdown();

    /* 10. face groups: every quad sits in the group matching its own normal, inside the recorded plane range, and a
     * group the drawing code skips contains only quads facing away from the camera (so nothing visible is dropped). */
    clear_world(w);
    for (int x = 4; x < 12; x++)
        for (int z = 4; z < 12; z++) {
            put(w, x, 64, z, ID_STONE, 0);
            if ((x + z) % 3 == 0) put(w, x, 65, z, ID_STONE, 0);
        }
    chunks_debug_build_section(w, 0, 4, 0, counts);
    static const float NORMAL[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};
    int grouped = 0, group_fail = 0, skip_fail = 0;
    for (int face = 0; face < 6; face++) {
        int start, count;
        float pmin, pmax;
        chunks_debug_group(LAYER_SOLID, face, &start, &count, &pmin, &pmax);
        grouped += count / 4;
        for (int i = start; i < start + count; i += 4) {
            float v[4][10];
            for (int k = 0; k < 4; k++) chunks_debug_vertex(LAYER_SOLID, i + k, v[k]);
            float ax = v[1][0] - v[0][0], ay = v[1][1] - v[0][1], az = v[1][2] - v[0][2];
            float bx = v[2][0] - v[0][0], by = v[2][1] - v[0][1], bz = v[2][2] - v[0][2];
            float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
            float len = (float)sqrt(nx * nx + ny * ny + nz * nz);
            if (len > 0) { nx /= len; ny /= len; nz /= len; }
            if (fabsf(nx - NORMAL[face][0]) > 1e-4f || fabsf(ny - NORMAL[face][1]) > 1e-4f ||
                fabsf(nz - NORMAL[face][2]) > 1e-4f) group_fail++;
            float plane = face == FACE_DOWN || face == FACE_UP ? v[0][1] : face == FACE_NORTH || face == FACE_SOUTH ? v[0][2] : v[0][0];
            if (plane < pmin - 1e-4f || plane > pmax + 1e-4f) group_fail++;
            /* a camera on the back side of the whole group must not be able to see this quad */
            float cam = face == FACE_DOWN ? pmax + 3.0f : face == FACE_UP ? pmin - 3.0f
                      : face == FACE_NORTH ? pmax + 3.0f : face == FACE_SOUTH ? pmin - 3.0f
                      : face == FACE_WEST ? pmax + 3.0f : pmin - 3.0f;
            float to = cam - plane;                       /* camera minus the quad's plane along the face axis */
            float facing = NORMAL[face][0] != 0 ? NORMAL[face][0] : NORMAL[face][1] != 0 ? NORMAL[face][1] : NORMAL[face][2];
            if (to * facing > 0.0f) skip_fail++;          /* would have been visible: skipping it would be a bug */
        }
    }
    printf("face groups: %d axis-aligned quads, %d misplaced, %d wrongly skippable\n", grouped, group_fail, skip_fail);
    CHECK(grouped > 0 && group_fail == 0 && skip_fail == 0);
    chunks_shutdown();

    /* 11. the translucent layer: quads come out back to front from the camera they were sorted for, and
     * RenderGlobal.renderBlockLayer's rule - re-sort when the camera has moved more than one block from where it
     * last sorted - decides when that order is redone. The layer lives in a vertex buffer now, so getting this
     * wrong is not a wasted sort but a frame drawn in the wrong order. */
    clear_world(w);
    for (int x = 1; x <= 13; x += 2) put(w, x, 70, 8, ID_WATER, 0);   /* isolated sources, 2 apart, along x */
    chunks_debug_build_section(w, 0, 4, 0, counts);
    printf("translucent line: %d quads\n", counts[LAYER_TRANSLUCENT]);
    CHECK(counts[LAYER_TRANSLUCENT] == 7 * (1 + 1 + 1 + 8));
    {
        /* the last quad's centre must never be farther from the camera than the one before it. Positions from
         * chunks_debug_vertex are relative to the section origin, so the camera has to be too. */
        int nq = counts[LAYER_TRANSLUCENT];
        float first_mid = 0.0f, last_mid = 0.0f;

        /* built with the camera at the section centre (chunks_debug_build_section) */
        sorted_from(nq, 8.0f, 8.0f, 8.0f, &first_mid, &last_mid);

        /* first call: nothing has been sorted yet, so the threshold is met however small the move */
        CHECK(chunks_debug_resort(0, 4, 0, -50.0, 72.0, 8.0) == 1);
        sorted_from(nq, -50.0f, 8.0f, 8.0f, &first_mid, &last_mid);
        CHECK(first_mid > last_mid);        /* camera far to the west: the east end is drawn first */

        /* half a block is not a block: the order is left alone, still the one sorted for x = -50 */
        CHECK(chunks_debug_resort(0, 4, 0, -50.5, 72.0, 8.0) == 0);
        sorted_from(nq, -50.0f, 8.0f, 8.0f, &first_mid, &last_mid);
        CHECK(first_mid > last_mid);

        /* 1.01 blocks is: sorted again, for a camera that has barely moved, so the order does not change */
        CHECK(chunks_debug_resort(0, 4, 0, -51.01, 72.0, 8.0) == 1);
        sorted_from(nq, -51.01f, 8.0f, 8.0f, &first_mid, &last_mid);
        CHECK(first_mid > last_mid);

        /* across to the other side: the order has to come out reversed */
        CHECK(chunks_debug_resort(0, 4, 0, 70.0, 72.0, 8.0) == 1);
        sorted_from(nq, 70.0f, 8.0f, 8.0f, &first_mid, &last_mid);
        CHECK(first_mid < last_mid);        /* camera far to the east: the west end is drawn first */
    }
    chunks_shutdown();

    /* ---- ItemColors with NBT (render_colors.c item_stack_color_multiplier), values from ItemColors.init ---- */
    {
        ItemStack st = {0};
        st.id = 299; st.count = 1;                               /* leather chestplate, undyed: 10511680 */
        CHECK(item_stack_color_multiplier(&st, 0) == 10511680);
        CHECK(item_stack_color_multiplier(&st, 1) == 0xFFFFFF);  /* overlay layer untinted */
        Nbt *tag = nbt_new(TAG_COMPOUND, "tag"), *disp = nbt_new(TAG_COMPOUND, "display");
        nbt_set_int(disp, TAG_INT, "color", 0x3355AA);
        nbt_add(tag, disp);
        st.tag = tag;
        CHECK(item_stack_color_multiplier(&st, 0) == 0x3355AA);  /* dyed */
        /* the GUI path: the stash filled when the model is resolved feeds blockrender_item_model's lookup */
        render_item_tint_context(&st);
        CHECK(render_item_tint_lookup(299, 0, 0) == 0x3355AA);
        CHECK(render_item_tint_lookup(300, 0, 0) == 10511680);   /* a different item falls back to the table */
        nbt_free(tag);

        ItemStack map = {0};                                     /* filled map without MapColor: -12173266 */
        map.id = 358; map.count = 1;
        CHECK(item_stack_color_multiplier(&map, 1) == (-12173266 & 0xFFFFFF) && item_stack_color_multiplier(&map, 0) == 0xFFFFFF);

        ItemStack star = {0};                                    /* firework star: Explosion.Colors averaged */
        star.id = 402; star.count = 1;
        CHECK(item_stack_color_multiplier(&star, 1) == 0x8A8A8A);
        Nbt *t2 = nbt_new(TAG_COMPOUND, "tag"), *ex = nbt_new(TAG_COMPOUND, "Explosion"), *cols = nbt_new(TAG_INT_ARRAY, "Colors");
        static int32_t two[2] = {0xFF0000, 0x0000FF};
        cols->ints = two; cols->count = 2;
        nbt_add(ex, cols); nbt_add(t2, ex);
        star.tag = t2;
        CHECK(item_stack_color_multiplier(&star, 1) == 0x7F007F);
        cols->ints = NULL; cols->count = 0;
        nbt_free(t2);

        ItemStack egg = {0};                                     /* spawn egg: creeper 894731 / 0 */
        egg.id = 383; egg.count = 1;
        Nbt *t3 = nbt_new(TAG_COMPOUND, "tag"), *et = nbt_new(TAG_COMPOUND, "EntityTag");
        nbt_set_string(et, "id", "minecraft:creeper");
        nbt_add(t3, et);
        egg.tag = t3;
        CHECK(item_stack_color_multiplier(&egg, 0) == 894731 && item_stack_color_multiplier(&egg, 1) == 0);
        nbt_free(t3);
    }

    /* 12. the per-facing skip is conservative for EVERY eye, not only for one placed far behind each group.
     * The skip has no vanilla counterpart - vanilla submits a section's whole layer and lets GL_CULL_FACE sort
     * the facings out - so the only thing that makes it legitimate is that it can never drop a quad the GPU
     * would have rasterised. That is what this sweeps: a section with geometry at several heights and depths,
     * an eye at every point of a 9x9x9 grid running well outside the section in all three axes, and for every
     * (eye, facing) where group_faces_away says skip, every quad of that group checked against that eye on its
     * own plane. A quad facing the eye inside a skipped group would be a dropped pixel. */
    clear_world(w);
    for (int x = 2; x < 14; x++)
        for (int z = 2; z < 14; z++) {
            put(w, x, 64, z, ID_STONE, 0);                                  /* a floor at the section's y = 0 */
            if ((x * 7 + z * 3) % 5 == 0) put(w, x, 68, z, ID_STONE, 0);    /* scattered blocks higher up */
            if ((x + z) % 4 == 0) put(w, x, 74, z, ID_STONE, 0);            /* and higher again */
        }
    put(w, 7, 70, 7, ID_STONE, 0);                                          /* one block on its own in the middle */
    chunks_debug_build_section(w, 0, 4, 0, counts);
    {
        static const float NORMAL[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};
        int skips = 0, kept = 0, wrong = 0;
        for (int ex = 0; ex < 9; ex++)
            for (int ey = 0; ey < 9; ey++)
                for (int ez = 0; ez < 9; ez++) {
                    /* -8 .. 24 in steps of 4: outside the section on both sides of all three axes, and inside */
                    float cx = -8.0f + 4.0f * ex, cy = -8.0f + 4.0f * ey, cz = -8.0f + 4.0f * ez;
                    for (int face = 0; face < 6; face++) {
                        int start, count;
                        float pmin, pmax;
                        chunks_debug_group(LAYER_SOLID, face, &start, &count, &pmin, &pmax);
                        if (count == 0) continue;
                        if (!chunks_debug_group_faces_away(LAYER_SOLID, face, cx, cy, cz)) { kept++; continue; }
                        skips++;
                        for (int i = start; i < start + count; i += 4) {
                            float v[10];
                            chunks_debug_vertex(LAYER_SOLID, i, v);
                            /* the quad's own plane coordinate, and the eye's along the same axis */
                            float plane = NORMAL[face][1] != 0 ? v[1] : NORMAL[face][2] != 0 ? v[2] : v[0];
                            float eye = NORMAL[face][1] != 0 ? cy : NORMAL[face][2] != 0 ? cz : cx;
                            float n = NORMAL[face][0] + NORMAL[face][1] + NORMAL[face][2];   /* +1 or -1 */
                            if ((eye - plane) * n > 0.0f) wrong++;   /* front-facing, and it was skipped */
                        }
                    }
                }
        printf("facing skip sweep: %d eye/facing pairs skipped, %d kept, %d skipped quads faced the eye\n",
               skips, kept, wrong);
        CHECK(skips > 0 && kept > 0 && wrong == 0);
        /* and the skip is not vacuous: an eye above the floor keeps its up faces and drops its down faces */
        CHECK(chunks_debug_group_faces_away(LAYER_SOLID, FACE_DOWN, 8.0f, 20.0f, 8.0f) == 1);
        CHECK(chunks_debug_group_faces_away(LAYER_SOLID, FACE_UP, 8.0f, 20.0f, 8.0f) == 0);
        CHECK(chunks_debug_group_faces_away(LAYER_SOLID, FACE_DOWN, 8.0f, -20.0f, 8.0f) == 0);
        CHECK(chunks_debug_group_faces_away(LAYER_SOLID, FACE_UP, 8.0f, -20.0f, 8.0f) == 1);
        CHECK(chunks_debug_group_faces_away(LAYER_SOLID, 6, 8.0f, 20.0f, 8.0f) == 0);   /* never skipped */
    }
    chunks_shutdown();

    /* 13. RenderGlobal.getRenderedChunks - the F3 overlay's "C:" numerator. A section counts when the walk
     * reached it, it has been built (not CompiledChunk.DUMMY) and at least one of the four layers has geometry
     * (!CompiledChunk.isEmpty()). It is the union over the layers, not the largest single layer's draw list:
     * a section holding nothing but water is empty in the solid layer and vanilla counts it. */
    {
        int none[1] = {0};
        int dummy[1] = {-1};
        int solid[1] = {1 << LAYER_SOLID};
        int water[1] = {1 << LAYER_TRANSLUCENT};
        CHECK(chunks_debug_rendered_sections(none, 1) == 0);      /* built and empty: isEmpty() */
        CHECK(chunks_debug_rendered_sections(dummy, 1) == 0);     /* reached but not built: DUMMY */
        CHECK(chunks_debug_rendered_sections(solid, 1) == 1);
        CHECK(chunks_debug_rendered_sections(water, 1) == 1);     /* translucent only still counts */
        /* five sections: three solid-only, two water-only. The largest single layer's list is 3; the answer is 5 */
        int mix[6] = {1 << LAYER_SOLID, 1 << LAYER_TRANSLUCENT, 1 << LAYER_SOLID,
                      1 << LAYER_TRANSLUCENT, 1 << LAYER_SOLID, 0};
        CHECK(chunks_debug_rendered_sections(mix, 6) == 5);
        /* a section counts once however many layers it has geometry in */
        int all[1] = {(1 << LAYER_COUNT) - 1};
        CHECK(chunks_debug_rendered_sections(all, 1) == 1);
        int cut[2] = {1 << LAYER_CUTOUT, 1 << LAYER_CUTOUT_MIPPED};
        CHECK(chunks_debug_rendered_sections(cut, 2) == 2);
        printf("getRenderedChunks: union over layers, 5 of the 6 mixed sections counted\n");
    }

    /* The visibility walk reaches the whole world in range with no GL under it.
     *
     * A section becomes passable to the walk because it is built, never because its geometry reached the GPU -
     * there is no GL context here at all, so g_vbo_ok is 0, section_upload does nothing and Section.vbo_ok stays
     * 0 for every section, exactly as in the headless build (src/gl_null.c) and on the OpenGL 1.1 path. If the
     * walk ever came to depend on the upload it would stop at the frontier of what it had already drawn, queue
     * nothing further and settle at a fixed fraction of the world - which from the outside looks just like a
     * world that has finished loading. Here it is a number: one flat block of stone under every column, so every
     * column has geometry in exactly one section, and the walk must reach (2r+1)^2 of them - the square the
     * render distance covers - and must grow with the render distance rather than stick at a frontier. */
    {
        for (int pass = 0; pass < 2; pass++) {
            int rd = pass ? 6 : 3;
            /* one ring spare: a section is built only when all eight surrounding chunks are loaded */
            World *fw = make_flat_world(rd + 1);
            RenderSettings frs = {rd, 2, 1, 4, 1};
            chunks_init(fw, &frs);
            int reach = chunks_debug_walk_reach(8.0, 100.0, 8.0, 1, 20000);
            int want = (2 * rd + 1) * (2 * rd + 1);
            printf("walk reach, no GL, render distance %d: %d sections of a wanted %d\n", rd, reach, want);
            CHECK(reach == want);
        }
    }

    /* The memory profile's parked columns (memprofile.h; run the suite with SC_MEMORY_PROFILE=high to exercise
     * them, =low for the dropped copies). The camera goes far enough away for the first view's columns to be
     * dropped, and comes back: under high they were parked rather than freed, and whatever the profile the walk
     * then reaches what it reached before - a revived column is rebuilt from the world like a new one. */
    {
        int rd = 3;
        World *fw = make_flat_world(14);
        RenderSettings frs = {rd, 2, 1, 4, 1};
        chunks_init(fw, &frs);
        int before = chunks_debug_walk_reach(8.0, 100.0, 8.0, 1, 20000);
        chunks_debug_walk_reach(8.0 + 16 * 10, 100.0, 8.0, 1, 20000);
        int parked = 0;
        long long parked_bytes = 0;
        chunks_parked(&parked, &parked_bytes);
        int after = chunks_debug_walk_reach(8.0, 100.0, 8.0, 1, 20000);
        printf("memory profile %s: %d columns parked; walk reach %d, then %d after coming back\n",
               memp_name(memp_get()), parked, before, after);
        /* (high keeps them while the machine has memory to spare: on one that has less than the margin free, the
         * columns go back as they come) */
        CHECK(memp_get() == MEMP_HIGH ? parked >= (2 * rd + 1) * (2 * rd + 1) || memp_cache_room(MEMP_CACHE_MESHES, 0) < 0
                                      : parked == 0);
        CHECK(before == (2 * rd + 1) * (2 * rd + 1) && after == before);
        chunks_shutdown();
        chunks_parked(&parked, &parked_bytes);
        CHECK(parked == 0 && parked_bytes == 0);   /* a new world starts with none */
    }

    /* The far ring (render_lod.h): render distance 128, which only a mod's maximum allows. The per-frame walk stops at
     * 32 chunks; the far walk, spread over chunks_update calls, reaches the rest of the strip in the view's cone (the
     * camera looks towards -z) and its candidates are built; the F3 total is the whole square's, (2*128+1)^2 sections
     * of 16; a column the terrain draws is "covered" for the horizon; the reduced detail rebuilds the far ring and
     * only it; and when the camera moves 100 chunks the columns out of range go. */
    {
        int rd = 128, len = 129;
        World *fw = make_strip_world(len);
        RenderSettings frs = {rd, 2, 1, 4, 1};
        chunks_init(fw, &frs);
        chunks_set_view(0, 0.0f, 0.0f, -1.0f);
        chunks_debug_settle(8.0, 100.0, 8.0, 4000);
        ChunkStats cs;
        chunks_stats(&cs);
        ChunksFarStats fs;
        chunks_far_stats(&fs);
        printf("far ring, render distance %d: %d sections in the F3 total, near walk %d, far: %d columns, %d sections "
               "built (%d near), %d walks\n", rd, cs.sections_total, fs.near_radius, fs.columns[1], fs.built[1],
               fs.built[0], fs.walks);
        CHECK(chunks_far_active());
        CHECK(cs.sections_total == (2 * rd + 1) * (2 * rd + 1) * 16);
        CHECK(fs.near_radius == 32);
        /* the middle column from z -33 to -128 (the far ring towards -z), one stone section each */
        CHECK(fs.built[1] == rd - 32);
        CHECK(fs.walks > 0 && fs.lite == 0);
        CHECK(chunks_column_covered(0, -100) == 1 && chunks_column_covered(1, -100) == 0 && chunks_column_covered(0, 100) == 0);
        /* inside the per-frame walk's square every loaded chunk is the terrain's, built or not (an edge column of the
         * strip is never built): the horizon must not draw over it; a chunk not loaded is the horizon's */
        CHECK(chunks_column_covered(1, -10) == 1 && chunks_column_covered(0, 10) == 1 && chunks_column_covered(5, 0) == 0);
        /* reduced detail: the far ring is built again so, the near square is not */
        chunks_set_far_detail(1);
        chunks_debug_settle(8.0, 100.0, 8.0, 4000);
        chunks_far_stats(&fs);
        printf("far ring, reduced detail: %d of %d far sections reduced\n", fs.lite, fs.built[1]);
        CHECK(fs.lite == rd - 32 && fs.built[1] == rd - 32);
        /* A portal's view (render_portal.c) from column (0, -100), in the far ring: what its walk reaches is near ITS
         * camera, so it is built again in full as the near walk's sections are - the 61 from z -128 to -68, 32 chunks
         * around it - a few a frame (the columns beside the strip's middle can never be built, and must not keep the
         * buildable ones out of the view's candidates) */
        {
            int seeds[1][3] = {{0, 0, -100}}, rounds = 0, reach = 0;
            for (; rounds < 40; rounds++) {
                reach = chunks_debug_portal_walk((const int (*)[3])seeds, 1, 8.0, 100.0, 8.0 - 16 * 100);
                chunks_debug_settle(8.0, 100.0, 8.0, 4000);
                chunks_far_stats(&fs);
                if (fs.lite == rd - 32 - 61) break;
            }
            printf("far ring, a portal view at z -100: %d sections in its walk, %d far sections still reduced after %d "
                   "rounds\n", reach, fs.lite, rounds + 1);
            CHECK(reach == 61 && fs.lite == rd - 32 - 61);
        }
        chunks_set_far_detail(0);
        chunks_debug_settle(8.0, 100.0, 8.0, 4000);
        chunks_far_stats(&fs);
        CHECK(fs.lite == 0);
        /* and one from column (0, 100), behind the camera and so outside the far walk's cone: the columns its walk
         * makes are no far walk's, and far_sweep - which frees the far ring's columns that no walk has reached for a
         * while - leaves them alone while the view shows them (the low profile's while is two seconds: not timed here) */
        {
            int seeds[1][3] = {{0, 0, 100}}, reach = 0, freed0 = fs.freed;
            for (int i = 0; i < 40 && reach != 61; i++) {   /* its sections are built a few a frame */
                reach = chunks_debug_portal_walk((const int (*)[3])seeds, 1, 8.0, 100.0, 8.0 + 16 * 100);
                chunks_debug_settle(8.0, 100.0, 8.0, 4000);
            }
            chunks_far_stats(&fs);
            printf("far ring, a portal view at z 100: %d sections in its walk, %d columns swept\n", reach, fs.freed - freed0);
            CHECK(reach == 61);
            CHECK(memp_get() == MEMP_LOW || fs.freed == freed0);
        }
        /* a hundred chunks towards -z: what is now more than 129 behind goes */
        chunks_debug_settle(8.0, 100.0, 8.0 - 16 * 100, 4000);
        chunks_far_stats(&fs);
        int cols = fs.columns[0] + fs.columns[1];
        printf("far ring, moved 100 chunks: %d columns, %d far sections built\n", cols, fs.built[1]);
        CHECK(cols <= 3 * (len + 1 + (rd - 100) + 2));
        chunks_set_view(1, 0.0f, 0.0f, -1.0f);
        chunks_shutdown();
        chunks_far_stats(&fs);
        CHECK(fs.columns[0] == 0 && fs.columns[1] == 0);
    }

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
