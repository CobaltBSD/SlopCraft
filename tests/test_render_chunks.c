/* test_render_chunks.c - headless tests for render_chunks.c / render_block.c / render_colors.c / render_util.c.
 * Builds a World by hand, registers air/stone (+ the real liquids family), stubs the model system with a unit cube
 * and checks face culling, smooth lighting (AmbientOcclusionFace) against hand-computed values and fluid heights.
 *
 * Build (Git Bash, project root):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc tests/test_render_chunks.c src/render_util.c \
 *     src/render_colors.c src/render_block.c src/render_chunks.c src/world.c src/region.c src/block.c src/mathx.c \
 *     src/util.c src/compress.c src/zip.c src/png.c src/json.c src/nbt.c src/blocks_liquids.c src/datafix.c \
 *     -o build/test_render_chunks.exe -lopengl32 -lgdi32 -luser32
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
#include "../src/gen.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/options.h"    /* g_options: render_chunks.c reads Options.useVbo */
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* internal exports of the render_*.c files */
int  chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
int  chunks_debug_vertex(int layer, int index, float out[10]);
int  chunks_debug_group(int layer, int face, int *start, int *count, float *plane_min, float *plane_max);
void lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]);

/* ======================================================================== stubs */

int g_leaves_fancy = 1;

/* render_chunks.c reads Options.useVbo and resolves the ARB_vertex_buffer_object entry points through the platform
 * layer. Neither options.c nor a platform backend is linked here and there is no GL context, so useVbo stays 0 and
 * the vertex buffer path is never taken; the test only exercises the meshing, which is context-free. */
Options g_options;
void *plat_gl_proc(const char *name) { (void)name; return NULL; }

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
    chunks_update(8.0, 64.0, 8.0, 1.0);
    ChunkStats cs;
    chunks_stats(&cs);
    printf("chunks_update: built %d\n", cs.sections_built_last);
    CHECK(cs.sections_built_last == 1);
    chunks_update(8.0, 64.0, 8.0, 1.0);
    chunks_stats(&cs);
    CHECK(cs.sections_built_last == 0);
    chunks_mark_dirty(8, 64, 8, 8, 64, 8);
    chunks_update(8.0, 64.0, 8.0, 1.0);
    chunks_stats(&cs);
    CHECK(cs.sections_built_last == 1);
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

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
