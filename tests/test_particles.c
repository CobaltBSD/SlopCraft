/* test_particles.c - headless checks of particles.c against the vanilla Particle classes: textures, colours,
 * lifetimes, motion and the ParticleManager spawn rules, with the expected values worked out by hand from
 * the classes in tools/src-mcp/net/minecraft/client/particle.
 *
 * Build (Git Bash, project root):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc tests/test_particles.c src/particles.c \
 *     src/world.c src/region.c src/block.c src/mathx.c src/util.c src/compress.c src/zip.c src/png.c src/json.c \
 *     src/nbt.c src/blocks_liquids.c src/ultrafps.c src/memprofile.c src/render_gl.c -Itools/deps/include -o build/test_particles.exe \
 *     -lopengl32 -lgdi32 -luser32 -Ltools/deps/lib -lpng -lz
 *   (not src/datafix.c: datafix_process is stubbed below, and linking both duplicates it)
 */
#include "../src/render.h"
#include "../src/blocks_internal.h"
#include "../src/particles.h"
#include "../src/events.h"
#include "../src/options.h"
#include "../src/textures.h"
#include "../src/gen.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#undef NEAR
#define NEAR(a, b, eps) (fabs((double)(a) - (double)(b)) <= (eps))

/* ======================================================================== stubs */
struct Chunk;
/* world.c's generator pool, the generator's world hooks and the tile entities (gen.h, tileentity.h), not linked */
struct ChunkGenerator;
void gen_prefetch(struct ChunkGenerator *g, int cx, int cz) { (void)g; (void)cx; (void)cz; }
void gen_prefetch_read(struct ChunkGenerator *g, const char *region_dir, int cx, int cz) { (void)g; (void)region_dir; (void)cx; (void)cz; }
void gen_prefetch_round(struct ChunkGenerator *g) { (void)g; }
Nbt *gen_pool_take_read(struct ChunkGenerator *g, int cx, int cz, int *found) { (void)g; (void)cx; (void)cz; *found = 0; return 0; }
Nbt *(*gen_pool_read_fn)(const char *region_dir, int cx, int cz);
void (*gen_pool_light_fn)(struct Chunk *c, int has_sky_light);
void gen_pool_set_sky(struct ChunkGenerator *g, int has_sky_light) { (void)g; (void)has_sky_light; }
void (*gw_notify_neighbors_fn)(World *w, int x, int y, int z, int block_id);
void (*gw_immediate_tick_fn)(World *w, int x, int y, int z, int block_id, JRandom *rand);
void (*gw_tile_mark_dirty_fn)(World *w, int x, int y, int z);
/* render_gl.c's extension lookups: no GL context here, so none */
void *plat_gl_proc(const char *name) { (void)name; return NULL; }
void plat_get_size(int *w, int *h) { *w = *h = 0; }   /* render_gl.c's glx_clear: no window */
Nbt *tile_get(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; return 0; }
void tile_order_chunk_loaded(World *w, struct Chunk *c) { (void)w; (void)c; }
void tile_spawners_chunk_read(World *w, struct Chunk *c) { (void)w; (void)c; }
/* ... nor the item registry (item.c): nothing here registers an item, so every lookup misses */
const Item *item_by_id(int id) { (void)id; return 0; }
const Item *item_by_name(const char *name) { (void)name; return 0; }
void item_alias_add(const char *from, const char *to) { (void)from; (void)to; }
void entities_load_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void entities_save_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void entities_unload_chunk(World *w, struct Chunk *c) { (void)w; (void)c; }
void dragon_fight_save(World *w) { (void)w; }
/* entity.c's Math.random (blocks_liquids.c draws from it; entity.c is not linked) */
double java_math_random(void) { return 0.5; }
/* render_gl.c's GL lookups: no context here, so no optional entry point */
#include "../src/render_shader.h"
const GlCaps *gl_caps(void) { static GlCaps none; return &none; }
int gl_has_extension(const char *name) { (void)name; return 0; }   /* render_gl.c's SC_GLDEBUG: no debug output */
/* world.c: eager tile entities (Chunk.setBlockState) and the random-tick weather pass (WorldServer.updateBlocks) */
Nbt *tile_get_or_create(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; return 0; }
void lightning_weather_tick_chunk(World *w, struct Chunk *c, int raining, int thundering) { (void)w; (void)c; (void)raining; (void)thundering; }
float gen_biome_temperature_at(int id, int x, int y, int z) { (void)id; (void)x; (void)y; (void)z; return 0.8f; }
int gen_biome_can_rain(int id) { (void)id; return 1; }
void cauldron_fill_with_rain(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; }
Entity *entity_summon(World *w, const char *name, double x, double y, double z) { return 0; }
double plat_time(void) { return 0.0; }
/* a small entity list for the entity-bound particles (cloud pull, emitters, item pickup) */
static Entity *g_ents[4];
static int g_ent_count;
int world_entity_count(World *w) { return g_ent_count; }
Entity *world_entity_at(World *w, int i) { return g_ents[i]; }
int world_player_count(World *w) {
    int n = 0;
    for (int i = 0; i < g_ent_count; i++) n += g_ents[i]->kind == ENT_PLAYER;
    return n;
}
Entity *world_player_at(World *w, int i) {
    for (int k = 0; k < g_ent_count; k++)
        if (g_ents[k]->kind == ENT_PLAYER && i-- == 0) return g_ents[k];
    return 0;
}
Entity *world_entity_by_id(World *w, int id) {
    for (int i = 0; i < g_ent_count; i++) if (g_ents[i]->id == id) return g_ents[i];
    return 0;
}
Vec3d entity_look(const Entity *e, float partial) { return v3d(0, 0, 1); }
Entity *rw_view_entity(Player *p) { return p ? &p->e : 0; }
ItemStack stack_copy(const ItemStack *s) { return *s; }
void stack_free(ItemStack *s) { (void)s; }
float world_light_brightness(World *w, int x, int y, int z) { return 1.0f; }
void render_particle_entity(Entity *e, double x, double y, double z, float yaw, float partial, int packed_light, int shadow) {}
void render_particle_mob_appearance(World *w, Entity *view, float partial, float age_frac) {}
void rm_lighting_off(void) {}

Options g_options;
TextureAtlas g_block_atlas;
int g_leaves_fancy = 1;

static BState air_actual(const Block *b, BState s, World *w, int x, int y, int z) { return s; }
static int d_false(const Block *b, BState s) { return 0; }
static RenderType air_render(const Block *b, BState s) { return RENDER_INVISIBLE; }
static const BlockClass AIR_CLASS = {
    .java_name = "BlockAir", .actual_state = air_actual, .is_opaque_cube = d_false, .is_full_cube = d_false,
    .render_type = air_render,
};
static const BlockClass STONE_CLASS = { .java_name = "BlockStone" };
static const BlockClass SAND_CLASS = { .java_name = "BlockSand" };

void blocks_register_all(void) {
    block_register(0, "air", &AIR_CLASS, &MAT_AIR, 0);
    Block *st = block_register(1, "stone", &STONE_CLASS, &MAT_ROCK, 0);
    block_set_hardness(st, 1.5f);
    block_register(12, "sand", &SAND_CLASS, &MAT_SAND, 0);
    blocks_register_liquids();
}

int biome_grass_color(World *w, int x, int y, int z) { return 0x91BD59; }
int biome_foliage_color(World *w, int x, int y, int z) { return 0x77AB2F; }
int biome_water_color(World *w, int x, int y, int z) { return 0x3F76E4; }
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
/* world.c: save-side dependencies (data fixer, structure data files) */
#include "../src/datafix.h"
int datafix_process(DfType type, Nbt *tag) { (void)type; (void)tag; return 1; }
int datafix_mod_count(void) { return 0; }
void datafix_write_versions(Nbt *root) { (void)root; }
void structs_save_data(ChunkGenerator *g, struct World *w) { (void)g; (void)w; }
void (*structs_file_writer)(const char *path, const struct Nbt *root, int via_tmp);

/* render-side dependencies of particles.c */
static Sprite g_sprite;
const Sprite *models_particle_sprite(BState actual) { return &g_sprite; }
const BakedModel *models_get_item(int item_id, int damage) { return NULL; }
const Sprite *models_sprite(int index) { return &g_sprite; }
const Sprite *models_missing_sprite(void) { return &g_sprite; }
int block_color_multiplier(BState s, World *w, int x, int y, int z, int tint_index) { return 0xFFFFFF; }
uint32_t rw_lightmap_argb(int packed) { return 0xFFFFFFFFu; }
void tex_bind(const char *path) { (void)path; }
static int g_sounds;
static char g_last_sound[64];
void sound_play_delayed(const char *event, int category, float x, float y, float z, float volume, float pitch, int ticks) {
    g_sounds++; snprintf(g_last_sound, sizeof g_last_sound, "%s", event);
}

/* ======================================================================== world */
static uint32_t chunk_hash(int cx, int cz) { return (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u; }

static World *make_world(void) {
    World *w = xcalloc(1, sizeof *w);
    w->has_sky_light = 1;
    /* the World the renderer shows: particles_spawn ignores any other (the integrated server's own World spawns
     * none, as vanilla's WorldServer adds nothing to the client's ParticleManager) */
    w->rendered = 1;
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

static void put(World *w, int x, int y, int z, int id, int meta) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    ChunkSection *s = c->sections[y >> 4];
    if (!s) {
        s = c->sections[y >> 4] = xcalloc(1, sizeof *s);
        s->y_base = (y >> 4) << 4;
        memset(s->sky_light, 0xFF, sizeof s->sky_light);
    }
    int i = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    if (s->blocks[i] >> 4) s->block_ref_count--;
    s->blocks[i] = (uint16_t)(id << 4 | meta);
    if (id) s->block_ref_count++;
}

static void get(int i, int *type, double *x, double *y, double *z, float *r, float *g, float *b, int *tex) {
    /* no such particle (an earlier check failed): zeros, so the checks that follow fail instead of crashing */
    if (i < 0 || i >= particles_count()) {
        *type = *tex = -1; *x = *y = *z = 0.0; *r = *g = *b = 0.0f;
        return;
    }
    particles_debug_get(i, type, x, y, z, r, g, b, tex);
}

/* ======================================================================== tests */
int main(void) {
    blocks_init();
    World *w = make_world();
    /* stone floor at y = 63, air above */
    for (int x = -8; x < 8; x++) for (int z = -8; z < 8; z++) put(w, x, 63, z, 1, 0);

    int type, tex; double x, y, z; float r, g, b;

    /* ParticleCrit: texture 65, grey 0.6..0.9, green decays by 0.96 and blue by 0.9 each tick */
    particles_clear();
    particles_spawn(w, PT_CRIT, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    CHECK(particles_count() == 1);
    get(0, &type, &x, &y, &z, &r, &g, &b, &tex);
    CHECK(type == PT_CRIT && tex == 65);
    CHECK(r >= 0.6f && r <= 0.9f && r == g && g == b);
    CHECK(particles_queued() == 1);         /* ParticleManager.queue: joins the lists at the end of the next tick */
    float g0 = g, b0 = b;
    particles_tick(w);                      /* joins, untouched */
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(particles_queued() == 0 && particles_count() == 1 && g == g0 && b == b0);
    particles_tick(w);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(NEAR(g, g0 * 0.96, 1e-5) && NEAR(b, b0 * 0.9, 1e-5) && NEAR(r, g0, 1e-6));

    /* ParticleCrit.MagicFactory: red * 0.3, green * 0.8, texture 66 (nextTextureIndexX) */
    particles_clear();
    particles_spawn(w, PT_CRIT_MAGIC, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex == 66 && NEAR(r, b * 0.3, 1e-5) && NEAR(g, b * 0.8, 1e-5));

    /* DamageIndicatorFactory: texture 67, maxAge 20 -> alive for 21 ticks (age++ >= maxAge expires on the 21st) */
    particles_clear();
    particles_spawn(w, PT_DAMAGE_INDICATOR, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex == 67);
    for (int i = 0; i < 21; i++) particles_tick(w);   /* the joining tick + 20 */
    CHECK(particles_count() == 1);
    particles_tick(w);
    CHECK(particles_count() == 0);

    /* ParticleHeart: texture 80; AngryVillagerFactory: texture 81 and spawned 0.5 higher */
    particles_clear();
    particles_spawn(w, PT_HEART, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    particles_spawn(w, PT_VILLAGER_ANGRY, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, &y, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex == 80 && NEAR(y, 70.0, 1e-9));
    get(1, NULL, NULL, &y, NULL, &r, &g, &b, &tex);
    CHECK(tex == 81 && NEAR(y, 70.5, 1e-9) && r == 1.0f && g == 1.0f && b == 1.0f);

    /* HappyVillagerFactory: ParticleSuspendedTown with texture 82 and white colour; town aura is grey 0.2..0.3 */
    particles_clear();
    particles_spawn(w, PT_VILLAGER_HAPPY, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    particles_spawn(w, PT_TOWN_AURA, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex == 82 && r == 1.0f && b == 1.0f);
    get(1, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex == 0 && r >= 0.2f && r <= 0.3f && r == b);

    /* ParticleSpell: texture index = base + 7 - age*8/maxAge after each tick; instant spell uses base 144,
     * mob spell takes its colour from the velocity arguments */
    particles_clear();
    particles_spawn(w, PT_SPELL_INSTANT, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    particles_tick(w);
    particles_tick(w);
    get(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex >= 144 && tex <= 151);
    particles_clear();
    particles_spawn(w, PT_SPELL_MOB, 0.5, 70.0, 0.5, 0.25, 0.5, 0.75, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(r == 0.25f && g == 0.5f && b == 0.75f);
    particles_clear();
    particles_spawn(w, PT_SPELL_WITCH, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(g == 0.0f && r == b && r >= 0.35f && r <= 0.85f);

    /* ParticleEnchantmentTable: glyph texture 225..250; it starts at origin + velocity and after tick k sits at
     * origin + v * (1 - k/maxAge) - (k/maxAge)^4 * 1.2 */
    particles_clear();
    particles_spawn(w, PT_ENCHANTMENT_TABLE, 0.5, 70.0, 0.5, 1.0, 2.0, -1.0, 0);
    get(0, NULL, &x, &y, &z, NULL, NULL, NULL, &tex);
    CHECK(tex >= 225 && tex <= 250);
    CHECK(NEAR(x, 1.5, 1e-9) && NEAR(y, 72.0, 1e-9) && NEAR(z, -0.5, 1e-9));
    particles_tick(w);                      /* joins */
    particles_tick(w);                      /* age 0 -> f = 1: position = origin + v */
    particles_tick(w);                      /* age 1 */
    get(0, NULL, &x, &y, NULL, NULL, NULL, NULL, NULL);
    CHECK(x > 0.5 && x < 1.5 && y < 72.0 && y > 70.0);

    /* ParticlePortal: purple (r = 0.9f, g = 0.3f, b = f) texture 0..7, pulled back to the origin */
    particles_clear();
    particles_spawn(w, PT_PORTAL, 0.5, 70.0, 0.5, 0.5, 0.0, 0.0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex >= 0 && tex <= 7 && NEAR(r, b * 0.9f, 1e-5) && NEAR(g, b * 0.3f, 1e-5));

    /* ParticleExplosionHuge: 6 large explosions per tick for 8 ticks, then gone */
    particles_clear();
    particles_spawn(w, PT_EXPLOSION_HUGE, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    particles_tick(w);
    particles_tick(w);
    CHECK(particles_count() == 1 + 6 && particles_queued() == 0);   /* children spawned this tick joined at its end */
    int large = 0;
    for (int i = 0; i < particles_count(); i++) { get(i, &type, NULL, NULL, NULL, NULL, NULL, NULL, NULL); large += type == PT_EXPLOSION_LARGE; }
    CHECK(large == 6);
    for (int i = 0; i < 7; i++) particles_tick(w);
    int huge = 0;
    for (int i = 0; i < particles_count(); i++) { get(i, &type, NULL, NULL, NULL, NULL, NULL, NULL, NULL); huge += type == PT_EXPLOSION_HUGE; }
    CHECK(huge == 0);

    /* ParticleDrip (water): falls, and on landing expires and spawns a WATER_SPLASH */
    particles_clear();
    particles_spawn(w, PT_DRIP_WATER, 0.5, 65.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex == 113 && r == 0.0f && g == 0.0f && b == 1.0f);
    int splashed = 0;
    for (int t = 0; t < 200 && !splashed; t++) {
        particles_tick(w);
        for (int i = 0; i < particles_count(); i++) { get(i, &type, NULL, NULL, NULL, NULL, NULL, NULL, NULL); if (type == PT_WATER_SPLASH) splashed = 1; }
    }
    CHECK(splashed);

    /* ParticleLava: texture 49 and it trails SMOKE_NORMAL particles */
    particles_clear();
    particles_spawn(w, PT_LAVA, 0.5, 64.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex == 49);
    int smoke = 0;
    for (int t = 0; t < 4; t++) particles_tick(w);
    for (int i = 0; i < particles_count(); i++) { get(i, &type, NULL, NULL, NULL, NULL, NULL, NULL, NULL); smoke += type == PT_SMOKE_NORMAL; }
    CHECK(smoke > 0);

    /* ParticleFallingDust: BlockSand dust colour -2370656 = 0xDBD3A0, not the (white) block tint */
    particles_clear();
    particles_spawn(w, PT_FALLING_DUST, 0.5, 70.0, 0.5, 0, 0, 0, 12);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(NEAR(r, 0xDB / 255.0, 1e-6) && NEAR(g, 0xD3 / 255.0, 1e-6) && NEAR(b, 0xA0 / 255.0, 1e-6));

    /* ParticleNote: colour from the note value in vx: note 0 -> (sin 0, sin 2pi/3, sin 4pi/3) * 0.65 + 0.35 */
    particles_clear();
    particles_spawn(w, PT_NOTE, 0.5, 70.0, 0.5, 0.0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, &tex);
    CHECK(tex == 64 && NEAR(r, 0.35, 1e-3) && NEAR(g, 0.35 + 0.65 * 0.8660254, 2e-3) && NEAR(b, 0.35 - 0.65 * 0.8660254, 2e-3));

    /* ParticleRedstone: a zero red argument is replaced by 1 */
    particles_clear();
    particles_spawn(w, PT_REDSTONE, 0.5, 70.0, 0.5, 0.0, 0.0, 0.0, 0);
    get(0, NULL, NULL, NULL, NULL, &r, &g, &b, NULL);
    CHECK(r > 0.4f && g == 0.0f && b == 0.0f);

    /* ParticleSimpleAnimated (totem): 60..71 tick life, texture 176..183, air friction 0.6 */
    particles_clear();
    particles_spawn(w, PT_TOTEM, 0.5, 70.0, 0.5, 0.0, 0.5, 0.0, 0);
    particles_tick(w);
    particles_tick(w);
    get(0, NULL, NULL, &y, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex >= 176 && tex <= 183);
    CHECK(NEAR(y, 70.0 + (0.5 - 0.05), 1e-6));     /* motionY += yAccel(-0.05) before the move */

    /* ParticleBubble dies immediately outside water */
    particles_clear();
    particles_spawn(w, PT_WATER_BUBBLE, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    get(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &tex);
    CHECK(tex == 32);
    particles_tick(w);
    particles_tick(w);
    CHECK(particles_count() == 0);

    /* smoke settles on the stone floor: collision stops it at y = 64 */
    particles_clear();
    particles_spawn(w, PT_BLOCK_CRACK, 0.5, 64.5, 0.5, 0, -1.0, 0, 1);
    for (int t = 0; t < 10; t++) particles_tick(w);
    if (particles_count()) { get(0, NULL, NULL, &y, NULL, NULL, NULL, NULL, NULL); CHECK(y >= 64.0 - 1e-9); }

    /* ParticleFirework.Starter: a small ball (Type 0, n = 2) is the shell of a 5x5x5 grid: 16 edge columns x 5 +
     * 9 inner columns x 2 = 98 sparks, plus the flash overlay, and the blast sound on the first tick */
    {
        Nbt *fw = nbt_new(TAG_COMPOUND, "Fireworks"), *list = nbt_new(TAG_LIST, "Explosions"), *ex = nbt_new(TAG_COMPOUND, "");
        list->list_type = TAG_COMPOUND;
        nbt_set_int(ex, TAG_BYTE, "Type", 0);
        Nbt *cols = nbt_new(TAG_INT_ARRAY, "Colors");
        static int32_t red[1] = {0xFF0000};
        cols->ints = red; cols->count = 1;
        nbt_add(ex, cols); nbt_add(list, ex); nbt_add(fw, list);
        particles_clear();
        g_sounds = 0;
        particles_firework(w, 0.5, 90.0, 0.5, 0, 0, 0, fw);
        particles_tick(w);
        particles_tick(w);
        CHECK(particles_count() == 1 + 98 + 1);
        CHECK(g_sounds == 1 && !strcmp(g_last_sound, "entity.firework.blast_far"));
        int reds = 0;
        for (int i = 0; i < particles_count(); i++) { get(i, &type, NULL, NULL, NULL, &r, &g, &b, NULL); reds += type == PT_FIREWORKS_SPARK && r == 1.0f && g == 0.0f; }
        CHECK(reds >= 98);
        cols->ints = NULL; cols->count = 0;
        nbt_free(fw);
    }

    /* unknown particle ids spawn nothing (vanilla has no factory for them) */
    particles_clear();
    particles_spawn(w, 99, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    CHECK(particles_count() == 0);

    /* particle setting "minimal" drops ordinary particles but not the range-ignoring explosion types
     * (RenderGlobal.spawnParticle0 only applies the setting with a render view entity: one is placed here) */
    g_options.particles = 2;
    particles_clear();
    particles_debug_set_view(0.5, 70.0, 0.5);
    particles_spawn(w, PT_FLAME, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    CHECK(particles_count() == 0);
    particles_spawn(w, PT_EXPLOSION_NORMAL, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    CHECK(particles_count() == 1);
    /* "decreased" keeps roughly two in three */
    g_options.particles = 1;
    particles_clear();
    particles_debug_set_view(0.5, 70.0, 0.5);
    for (int i = 0; i < 900; i++) particles_spawn(w, PT_FLAME, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    CHECK(particles_count() > 520 && particles_count() < 680);
    g_options.particles = 0;

    /* the motion multipliers are the float constants widened to double: ParticleCloud (double)0.96f */
    {
        particles_clear();
        particles_spawn(w, PT_CLOUD, 0.5, 200.0, 0.5, 0.1, 0.0, 0.0, 0);   /* well clear of the test world's terrain */
        particles_tick(w);
        double mx0, x0;
        particles_debug_motion(0, &mx0, NULL, NULL);
        get(0, NULL, &x0, NULL, NULL, NULL, NULL, NULL, NULL);
        particles_tick(w);
        double mx1, x1;
        particles_debug_motion(0, &mx1, NULL, NULL);
        get(0, NULL, &x1, NULL, NULL, NULL, NULL, NULL, NULL);
        /* (the position goes through the bounding box - Particle.move offsets it and resetPositionToBB takes the
         * middle - so it can differ from x0 + mx0 in the last bit; the multiplier is exact) */
        /* (whether the second move counts as landing depends on the random vertical motion and this test world's
         * collision boxes; on the ground ParticleCloud also takes (double)0.7f) */
        CHECK((mx1 == mx0 * (double)0.96f || mx1 == mx0 * (double)0.96f * (double)0.7f) && fabs(x1 - (x0 + mx0)) < 1e-9);
    }

    /* ParticleCloud: a cloud above the feet of a player within 2 blocks moves a fifth of the way down to them */
    {
        static Entity pl;
        memset(&pl, 0, sizeof pl);
        pl.kind = ENT_PLAYER; pl.id = 7;
        pl.posX = 0.5; pl.posY = 70.0; pl.posZ = 0.5;
        pl.bb = aabb(0.2, 70.0, 0.2, 0.8, 71.8, 0.8);
        g_ents[0] = &pl; g_ent_count = 1;
        particles_clear();
        particles_spawn(w, PT_CLOUD, 0.5, 71.0, 0.5, 0.0, 0.0, 0.0, 0);
        particles_tick(w);
        double y0, my0;
        get(0, NULL, NULL, &y0, NULL, NULL, NULL, NULL, NULL);
        particles_debug_motion(0, NULL, &my0, NULL);
        particles_tick(w);
        get(0, NULL, NULL, &y, NULL, NULL, NULL, NULL, NULL);
        double moved = y0 + my0;                        /* no collision in the air */
        /* ParticleCloud.onUpdate: after the move, posY += (minY - posY) * 0.2 - a fifth of the way to the feet */
        CHECK(fabs(y - (moved + (70.0 - moved) * 0.2)) < 1e-9 && y > 70.0 && y < y0);
        g_ent_count = 0;
    }

    /* ParticleEmitter (crit hit): 16 tries in a sphere now and on each of the next 2 ticks, then gone */
    {
        static Entity tg;
        memset(&tg, 0, sizeof tg);
        tg.id = 9; tg.width = 0.6f; tg.height = 1.8f;
        tg.posX = 0.5; tg.posY = 64.0; tg.posZ = 0.5;
        tg.bb = aabb(0.2, 64.0, 0.2, 0.8, 65.8, 0.8);
        g_ents[0] = &tg; g_ent_count = 1;
        particles_clear();
        particles_emit_at_entity(w, &tg, PT_CRIT, 3);
        int n0 = particles_count();
        CHECK(n0 > 0 && n0 <= 16);
        particles_tick(w);
        int n1 = particles_count();
        CHECK(n1 > n0 && n1 <= 32);
        particles_tick(w);
        int n2 = particles_count();
        CHECK(n2 > n1 && n2 <= 48);
        particles_tick(w);                               /* the emitter is spent: nothing new */
        CHECK(particles_queued() == 0);
        int inside = 1;
        for (int i = 0; i < particles_count(); i++) {
            get(i, &type, &x, &y, &z, NULL, NULL, NULL, NULL);
            if (type != PT_CRIT || fabs(x - 0.5) > 0.6 || y < 64.0 || y > 66.5) inside = 0;
        }
        CHECK(inside);
        g_ent_count = 0;
    }

    /* ParticleItemPickup: found at the collected item's position, 3 ticks, never culled by the particle setting */
    {
        static Entity it, col;
        memset(&it, 0, sizeof it); memset(&col, 0, sizeof col);
        it.kind = ENT_ITEM; it.id = 11; it.posX = 2.25; it.posY = 64.0; it.posZ = 1.5;
        it.item.id = 264; it.item.count = 5;
        col.kind = ENT_PLAYER; col.id = 12; col.posX = 0.5; col.posY = 64.0; col.posZ = 0.5;
        g_ents[0] = &it; g_ents[1] = &col; g_ent_count = 2;
        g_options.particles = 2;
        particles_clear();
        particles_spawn(w, PT_ITEM_TAKE, 2.25, 64.0, 1.5, 12.0, 0, 0, 5);
        CHECK(particles_count() == 1);
        particles_spawn(w, PT_ITEM_TAKE, 9.0, 64.0, 9.0, 12.0, 0, 0, 1);   /* nothing stands there */
        CHECK(particles_count() == 1);
        g_options.particles = 0;
        particles_tick(w);                               /* joins */
        particles_tick(w); particles_tick(w);
        CHECK(particles_count() == 1);
        particles_tick(w);                               /* ++age == maxAge (3) */
        CHECK(particles_count() == 0);
        g_ent_count = 0;
    }

    /* ParticleMobAppearance: 30 ticks (age++ >= 30 expires on the 31st) */
    particles_clear();
    particles_spawn(w, PT_MOB_APPEARANCE, 0.5, 70.0, 0.5, 0, 0, 0, 0);
    for (int i = 0; i < 31; i++) particles_tick(w);
    CHECK(particles_count() == 1);
    particles_tick(w);
    CHECK(particles_count() == 0);

    /* ParticleManager: a list holds at most 16384 particles and drops its oldest for each newcomer */
    particles_clear();
    for (int i = 0; i < 16390; i++) particles_spawn(w, PT_SUSPENDED_DEPTH, 0.0 + i * 0.001, 70.0, 0.5, 0, 0, 0, 0);
    particles_tick(w);
    CHECK(particles_count() == 16384);
    get(0, NULL, &x, NULL, NULL, NULL, NULL, NULL, NULL);
    CHECK(NEAR(x, 6 * 0.001, 1e-6));

    printf("test_particles: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
