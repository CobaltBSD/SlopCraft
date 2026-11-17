/* test_luafluid.c - Forge's fluid system from Lua (mod_lua_fluid.c and mod_lua_fluid.lua): a mod with no fluid installs
 * nothing; FluidRegistry, FluidStack, FluidTank and the item containers (asserts inside the mod); a classic fluid's
 * source spreading as BlockFluidClassic flows and decaying once the source goes; a finite fluid levelling out
 * (BlockFluidFinite); how full a block is and how it pushes, through the engine's hook and an entity; the fluid block's
 * light and faces; a tile entity's tank as its IFluidHandler per side; FluidUtil with a bucket, the vanilla bucket's
 * FillBucketEvent, vanilla water as a handler; a stack's NBT through the engine's compounds; the hook chained in front
 * of another front end's.
 *
 * The mods it loads are tests/luafluid/plain and tests/luafluid/lfl, copied into build/tmp/luafluidtest by the test
 * itself; the checks that need no world are asserts inside lfl (a failed one fails its load), the rest run through its
 * /lfl command. The objects are the client's own, built with LuaJIT.
 *
 * Usage: test_luafluid [root]   (sh tests/run.sh luafluid, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/mods.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/block.h"
#include "../src/player.h"
#include "../src/world.h"
#include "../src/game.h"
#include "../src/util.h"
#include "../src/dispense.h"
#include "../src/model.h"
#include "../src/render.h"
#include "../src/render_world.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void blocks_init(void);
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)

static void rm_tree_cb(void *ctx, const char *name, int is_dir);
static void rm_tree(const char *path) {
    dir_list(path, rm_tree_cb, (void *)path);
    remove(path);
    rmdir(path);
}
static void rm_tree_cb(void *ctx, const char *name, int is_dir) {
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", (const char *)ctx, name);
    if (is_dir) rm_tree(p);
    else remove(p);
}

typedef struct { const char *src, *dst; } CopyCtx;
static void copy_tree(const char *src, const char *dst);
static void copy_cb(void *ctx, const char *name, int is_dir) {
    const CopyCtx *c = ctx;
    char s[1400], d[1400];
    snprintf(s, sizeof s, "%s/%s", c->src, name);
    snprintf(d, sizeof d, "%s/%s", c->dst, name);
    if (is_dir) { copy_tree(s, d); return; }
    size_t len = 0;
    uint8_t *data = file_read(s, &len);
    if (!data || !file_write(d, data, len)) { printf("FAIL could not copy %s\n", s); fails++; }
    free(data);
}
static void copy_tree(const char *src, const char *dst) {
    CopyCtx c = {src, dst};
    dir_create_all(dst);
    dir_list(src, copy_cb, &c);
}

static char g_reply[512];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }

/* /lfl <args...> in world w (numbers formatted in); the mod's answer in g_reply */
static const char *lfl(World *w, const char *fmt, ...) {
    char buf[256], *argv[8];
    int argc = 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    for (char *p = strtok(buf, " "); p && argc < 8; p = strtok(NULL, " ")) argv[argc++] = p;
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook("lfl", "Tester", NULL, w, 4, argc, argv, reply, NULL) != 1)
        snprintf(g_reply, sizeof g_reply, "(the command failed)");
    return g_reply;
}

static void fire_world(int type, World *w) {
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.w = w;
    mods_fire(&ev);
}

static int g_ground;   /* the first air above the flat world's surface */

static int id_at(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }
static int level_at(World *w, int x, int y, int z) { int id; return block_state_to_legacy(world_get_state(w, x, y, z), &id); }
static void put(World *w, int x, int y, int z, const Block *b, int meta) {
    world_set_state(w, x, y, z, b ? block_state_from_meta(b->id, meta) : BS_AIR, 3);
}
static void ticks(World *w, int n) { for (int i = 0; i < n; i++) world_tick(w); }

/* the universal bucket full of acid: its contents at the root of its tag */
static ItemStack acid_stack(const Item *ub) {
    ItemStack s = stack_make(ub->id, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(s.tag, "FluidName", "acid");
    nbt_set_int(s.tag, TAG_INT, "Amount", 1000);
    return s;
}

Nbt *tile_get_or_create(World *w, int x, int y, int z);
void tile_items_save(World *w, Nbt *t, const ItemStack *slots, int n);
void tile_items_load(const Nbt *t, ItemStack *slots, int n);

/* a tile entity's record (tileentity.c) */
Nbt *tile_get(World *w, int x, int y, int z);
static Nbt *tile_record_at(World *w, int x, int y, int z) { return tile_get(w, x, y, z); }

/* ------------------------------------------------------------------ the hooks a game without fluids keeps */
static int fake_calls;
static int fake_hook(int op, const Block *b, World *w, int x, int y, int z, double *out) {
    (void)op; (void)b; (void)w; (void)x; (void)y; (void)z;
    fake_calls++;
    out[0] = 0.25;
    return 1;
}

/* the Forge layer's side of a Java mod's fluid (mods.h g_forge_fluid_block_hook / g_forge_fluids_hook), played by a
 * stand-in: its fluid "jfluid" (density 3000, temperature 400, doesVaporize) has minecraft:sponge as its IFluidBlock -
 * a BlockFluidBase with a density and temperature of its own (setDensity(2500), setTemperature(450)) - a bucket's
 * worth per block, drained with a tag */
static const Block *g_jblock;
static int g_jplaced_heat = -2;   /* the tag of the FluidStack the Lua side placed: its Heat */
static int fake_block_hook(int op, const Block *b, World *w, int x, int y, int z, const char *fluid, int amount,
                           const Nbt *tag, int doit, char *out, int out_n) {
    if (b != g_jblock) return 0;
    switch (op) {
    case 0: snprintf(out, (size_t)out_n, "jfluid"); return 1;
    case 1: snprintf(out, (size_t)out_n, "1"); return 1;
    case 2:
        if (doit) world_set_state(w, x, y, z, BS_MAKE(0, 0), 3);
        snprintf(out, (size_t)out_n, "jfluid\t1000\t{Heat:7}");
        return 1;
    case 3:
        if (!fluid || strcmp(fluid, "jfluid") || amount < 1000) { snprintf(out, (size_t)out_n, "0"); return 1; }
        g_jplaced_heat = tag ? (int)nbt_int(tag, "Heat", -1) : -1;
        if (doit) world_set_state(w, x, y, z, g_jblock->default_state, 3);
        snprintf(out, (size_t)out_n, "1000");
        return 1;
    case 4: snprintf(out, (size_t)out_n, "2500\t450"); return 1;
    }
    return 0;
}
static char *fake_fluids_hook(void) {
    char t[160];
    /* the layer's water is Forge's own too: the name is the first one's (the Lua side's), as registerFluid keeps */
    /* jfluid has a bucket in the layer's FluidRegistry (addBucketForFluid): the one universal bucket's too */
    snprintf(t, sizeof t, "water\t1000\t300\t1000\t0\t0\t9\njfluid\t3000\t400\t5000\t0\t0\t%d\tminecraft:blocks/sponge\t1\t0\t1\n",
             g_jblock->id);
    return xstrdup(t);
}

/* ------------------------------------------------------------------ the universal bucket's model per stack
 * ModelDynBucket through BakedDynBucketOverrideHandler.handleItemState (mods.h ModModelHooks.item_stack, which
 * item_model_for asks as RenderItem.getItemModelWithOverrides does): the vanilla empty bucket's layer on
 * forge:items/bucket_base, Forge's fluid mask in nine strips (convertTextureHorizontal's, fewer than the vertical
 * scan's twelve) north and south on the fluid's still texture, the cover on forge:items/bucket_cover; a gas upside
 * down; a stack with no registered fluid in it the model's own water. */
static void test_bucket_models(void) {
    CHECK(models_init(), "models_init with the mod's sprites");
    item_models_init();
    const Item *ub = item_by_name("forge:bucketfilled"), *bucket = item_by_name("minecraft:bucket");
    const BakedModel *vb = bucket ? models_get_item(bucket->id, 0) : NULL;
    if (!ub || !vb) { CHECK(0, "the universal bucket and the vanilla bucket's model"); return; }
    ItemStack acid = acid_stack(ub), gas = acid_stack(ub), none = stack_make(ub->id, 1, 0), water = acid_stack(ub);
    nbt_set_string(gas.tag, "FluidName", "lfl_gas");
    nbt_set_string(water.tag, "FluidName", "water");
    const BakedModel *ma = item_model_for(&acid, NULL, NULL), *mg = item_model_for(&gas, NULL, NULL);
    const BakedModel *mn = item_model_for(&none, NULL, NULL), *mw = item_model_for(&water, NULL, NULL);
    CHECK(ma && mg && mn && ma != mg && ma != mn && mn == mw && ma != models_get_item(ub->id, 0),
          "a model per fluid, the empty bucket's the water one");
    CHECK(item_model_for(&acid, NULL, NULL) == ma, "baked once per fluid (the handler's cache)");
    int nb = vb->quad_count;
    CHECK(ma && ma->quad_count == nb + 2 * 9 + 2, "base %d + 2 x 9 fluid strips + 2 cover quads: %d", nb, ma ? ma->quad_count : -1);
    if (!ma || !mg || ma->quad_count != nb + 20 || mg->quad_count != nb + 20) return;
    int base = models_find_sprite("forge:items/bucket_base"), cover = models_find_sprite("forge:items/bucket_cover");
    int acid_still = models_find_sprite("blocks/lfl/acid_still"), water_still = models_find_sprite("blocks/water_still");
    CHECK(base >= 0 && cover >= 0 && ma->quads[0].sprite == base && ma->quads[nb + 18].sprite == cover,
          "the base on bucket_base, the cover on bucket_cover (%d %d)", base, cover);
    CHECK(ma->quads[nb].sprite == acid_still && mn->quads[nb].sprite == water_still && ma->particle_sprite == acid_still,
          "the strips on the fluid's still texture (%d, %d), its particle", ma->quads[nb].sprite, acid_still);
    /* the first strip: x 5..11, rows 3..4 of the mask, at 7.498 / 16, untinted (tint index 1, no IItemColor) */
    const BakedQuad *q = &ma->quads[nb];
    float minx = 1, maxx = 0, miny = 1, maxy = 0;
    for (int v = 0; v < 4; v++) {
        if (q->pos[v][0] < minx) minx = q->pos[v][0];
        if (q->pos[v][0] > maxx) maxx = q->pos[v][0];
        if (q->pos[v][1] < miny) miny = q->pos[v][1];
        if (q->pos[v][1] > maxy) maxy = q->pos[v][1];
    }
    CHECK(fabsf(minx - 5 / 16.0f) < 1e-6f && fabsf(maxx - 11 / 16.0f) < 1e-6f && fabsf(miny - 12 / 16.0f) < 1e-6f &&
          fabsf(maxy - 13 / 16.0f) < 1e-6f && fabsf(q->pos[0][2] - 7.498f / 16.0f) < 1e-6f && q->face == FACE_NORTH &&
          q->tint_index == 1 && ma->quads[nb + 9].face == FACE_SOUTH, "genQuad's first strip");
    /* isLighterThanAir: the whole model turned about the block's centre */
    const BakedQuad *g = &mg->quads[nb];
    CHECK(fabsf(g->pos[0][0] - (1 - q->pos[0][0])) < 1e-6f && fabsf(g->pos[0][1] - (1 - q->pos[0][1])) < 1e-6f &&
          fabsf(g->pos[0][2] - q->pos[0][2]) < 1e-6f && fabsf(mg->quads[0].pos[0][1] - (1 - ma->quads[0].pos[0][1])) < 1e-6f,
          "flipGas: the gas's bucket upside down");
    CHECK(!memcmp(ma->display, vb->display, sizeof ma->display), "forge:default-item: item/generated's transforms");
    stack_free(&acid); stack_free(&gas); stack_free(&none); stack_free(&water);
}

/* ------------------------------------------------------------------ the view from inside a fluid
 * EntityRenderer.updateFogColor with Forge's Block.getFogColor (render_world.c rw_mod_fluid_fog, the GL-free half):
 * BlockFluidBase gives its fluid's colour while the viewpoint is below its surface (getFilledPercentage), and past the
 * surface hands over to the block beyond it (pos.down(densityDir)); vanilla's water is not a mod's fluid. */
static void test_fog(World *w) {
    const Block *acid = block_by_name("lfl:acid");
    if (!acid) { CHECK(0, "the acid's block"); return; }
    const int x = 12, z = 28, y = g_ground;
    const Material *m = NULL, *before;
    put(w, x, y, z, acid, 0);                       /* a source: full, (4 + 1) / (4 + 1) */
    m = before = blk_material(world_get_state(w, x, y, z));
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 0.5, z + 0.5, &m) == 0x40FF40 && m == before,
          "within the acid: its colour, 40FF40 (%06x)", rw_mod_fluid_fog(w, x + 0.5, y + 0.5, z + 0.5, &m));
    m = before;
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 1.5, z + 0.5, &m) == -1 && m == before, "in the air above it: none");
    put(w, x, y, z, acid, 2);                       /* two quanta left: (2 + 1) / (4 + 1) = 0.6 of the block */
    m = before;
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 0.5, z + 0.5, &m) == 0x40FF40, "below a lower surface: still within");
    m = before;
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 0.8, z + 0.5, &m) == -1 && m == blk_material(world_get_state(w, x, y + 1, z)),
          "past the surface: the block above it (densityDir -1) answers, air");
    put(w, x, y + 1, z, acid, 0);                   /* acid above: the next block is the fluid's own, within it */
    m = before;
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 0.8, z + 0.5, &m) == 0x40FF40, "past the surface into more acid: its colour");
    put(w, x, y + 1, z, NULL, 0);
    put(w, x, y, z, block_by_name("minecraft:water"), 0);
    m = before;
    CHECK(rw_mod_fluid_fog(w, x + 0.5, y + 0.5, z + 0.5, &m) == -1 && m == before, "vanilla water: none of Forge's");
    put(w, x, y, z, NULL, 0);
}

/* ------------------------------------------------------------------ ModelFluid's vertex colour
 * BakedFluid.buildQuads' putVertex gives every vertex the fluid's colour, its alpha too (an UnpackedBakedQuad's COLOR
 * element), which Forge's VertexLighterFlat multiplies by tint 0 (white: the block has no IBlockColor) and the
 * shading, keeping the alpha: the goo's 0x80C08040 meshes as translucent, the acid's 0xFF40FF40 as opaque. */
typedef struct RVAttr { float sky, blk; uint8_t r, g, b, a; } RVAttr;
typedef struct RMesh { Vertex *v; RVAttr *a; int count, cap; } RMesh;
int blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
void rmesh_free(RMesh *m);

static void test_vertex_colour(World *w) {
    const Block *goo = block_by_name("lfl:goo"), *acid = block_by_name("lfl:acid");
    if (!goo || !acid) { CHECK(0, "the goo's and the acid's blocks"); return; }
    const int x = 20, z = 20, y = g_ground;
    int remote = w->is_remote;
    for (int k = 0; k < 2; k++) {
        const Block *b = k ? acid : goo;
        put(w, x, y, z, b, k ? 0 : 7);   /* a full block of either */
        w->is_remote = 1;
        mods_models_touch(w, x, y, z);   /* its model at the position, from its extended state */
        RMesh m;
        memset(&m, 0, sizeof m);
        blockrender_block(w, world_get_state(w, x, y, z), x, y, z, &m, 0, 0, 0, 1);
        w->is_remote = remote;
        int n = m.count, alpha_ok = n > 0, hue_ok = n > 0;
        for (int i = 0; i < n; i++) {
            const Vertex *v = &m.v[i];
            if (v->a != (k ? 0xFF : 0x80)) alpha_ok = 0;
            /* the colour times the shading: green over red as 0x80 / 0xC0 (goo), 0xFF / 0x40 (acid) */
            if (k ? !(v->g > 3 * v->r) : !(v->r > v->g && v->g > v->b && v->b > 0)) hue_ok = 0;
        }
        CHECK(alpha_ok, "%s: every vertex has the fluid colour's alpha %02x (%d vertices, the first %02x)", k ? "acid" : "goo",
              k ? 0xFF : 0x80, n, n ? m.v[0].a : 0);
        CHECK(hue_ok, "%s: the vertex colour is the fluid's (%02x %02x %02x)", k ? "acid" : "goo", n ? m.v[0].r : 0,
              n ? m.v[0].g : 0, n ? m.v[0].b : 0);
        CHECK(block_color_multiplier(world_get_state(w, x, y, z), w, x, y, z, 0) == 0xFFFFFF,
              "no IBlockColor of the fluid's own: tint 0 is white");
        rmesh_free(&m);
    }
    put(w, x, y, z, NULL, 0);
}

/* ------------------------------------------------------------------ BlockFluidClassic */
static void test_classic(World *w) {
    const Block *acid = block_by_name("lfl:acid");
    const int cx = 8, cz = 8, y = g_ground;
    CHECK(acid && (acid->flags & BF_MOD_FLUID) && acid->layer == LAYER_TRANSLUCENT,
          "the acid block is an IFluidBlock drawn translucent (flags %x, layer %d)", acid ? acid->flags : 0, acid ? (int)acid->layer : -1);
    if (!acid) return;
    put(w, cx, y, cz, acid, 0);
    ticks(w, 200);
    /* quanta 4 on a flat floor: every direction is as good as any (no way down within quanta / 2), so the source
     * makes a diamond of levels 1..3, nothing past it */
    int wrong = 0;
    for (int dx = -5; dx <= 5; dx++)
        for (int dz = -5; dz <= 5; dz++) {
            int d = abs(dx) + abs(dz), id = id_at(w, cx + dx, y, cz + dz), lv = level_at(w, cx + dx, y, cz + dz);
            int ok = d <= 3 ? id == acid->id && lv == d : id == 0;
            if (!ok && wrong++ < 4) printf("  at %d,%d: id %d level %d, expected %s %d\n", dx, dz, id, lv, d <= 3 ? "acid" : "air", d);
        }
    CHECK(!wrong, "the source spread as BlockFluidClassic flows (%d wrong)", wrong);
    CHECK(id_at(w, cx, y - 1, cz) != acid->id, "it does not displace the ground");

    /* how full and how it pushes: getFilledPercentage, getFlowVector */
    double v[3] = {0, 0, 0};
    CHECK(g_forge_fluid_hook && g_forge_fluid_hook(0, acid, w, cx, y, cz, v) && fabs(v[0] - 1.0) < 1e-6, "a source is full: %f", v[0]);
    CHECK(g_forge_fluid_hook(0, acid, w, cx + 3, y, cz, v) && fabs(v[0] - 0.4) < 1e-6, "level 3 of quanta 4: 2/5 full: %f", v[0]);
    CHECK(!strcmp(lfl(w, "filled acid %d %d %d", cx + 1, y, cz), "0.8000"), "getFilledPercentage from Lua: %s", g_reply);
    CHECK(g_forge_fluid_hook(1, acid, w, cx + 1, y, cz, v) && v[0] > 0.99 && fabs(v[2]) < 1e-9 && v[1] == 0.0,
          "it flows away from the source, east: %f %f %f", v[0], v[1], v[2]);
    CHECK(!strcmp(lfl(w, "flow %d %d %d", cx, y, cz + 2), "0.0000 0.0000 1.0000"), "and south two blocks south: %s", g_reply);
    Entity *pig = world_spawn_mob_at(w, "pig", cx + 0.5, y, cz + 0.5);
    CHECK(pig && entity_is_inside_of_material(pig, &MAT_WATER), "a pig in the source is inside it (eye %f)", pig ? entity_get_eye_height(pig) : 0);
    if (pig) {
        entity_set_position(pig, cx + 3.5, y, cz + 0.5);
        CHECK(!entity_is_inside_of_material(pig, &MAT_WATER), "but not in a 2/5 full block, eye at %f", entity_get_eye_height(pig));
        pig->isDead = 1;
    }
    /* getLightValue: maxScaledLight (the fluid's luminosity, 6) times the quanta's share; shouldSideBeRendered */
    BState src = world_get_state(w, cx, y, cz), edge = world_get_state(w, cx + 3, y, cz);
    CHECK(blk_light_value(src) == 6 && blk_light_value(edge) == 1, "light per level: %d %d", blk_light_value(src), blk_light_value(edge));
    CHECK(!acid->cls->should_side_render(acid, src, w, cx, y, cz, FACE_EAST) && acid->cls->should_side_render(acid, src, w, cx, y, cz, FACE_UP),
          "no face against itself, the top always");
    CHECK(!strcmp(lfl(w, "density %d %d %d", cx, y, cz), "1200 320") && !strcmp(lfl(w, "density %d %d %d", cx, y + 5, cz), "2147483647 2147483647"),
          "BlockFluidBase.getDensity / getTemperature: %s", g_reply);

    /* the source goes: everything decays */
    put(w, cx, y, cz, NULL, 0);
    ticks(w, 300);
    int left = 0;
    for (int dx = -5; dx <= 5; dx++) for (int dz = -5; dz <= 5; dz++) left += id_at(w, cx + dx, y, cz + dz) == acid->id;
    CHECK(left == 0, "without its source the flow decays away (%d left)", left);
}

/* ------------------------------------------------------------------ BlockFluidFinite */
static void test_finite(World *w) {
    const Block *goo = block_by_name("lfl:goo"), *stone = block_by_name("minecraft:stone");
    const int y = g_ground;
    if (!goo) { CHECK(0, "the goo block"); return; }
    /* a pool of two cells walled in: eight quanta become four and four, with no draw of World.rand */
    for (int x = 3; x <= 6; x++) for (int z = 19; z <= 21; z++) put(w, x, y, z, stone, 0);
    put(w, 5, y, 20, NULL, 0);
    put(w, 4, y, 20, goo, 7);
    ticks(w, 100);
    CHECK(id_at(w, 4, y, 20) == goo->id && id_at(w, 5, y, 20) == goo->id && level_at(w, 4, y, 20) == 3 && level_at(w, 5, y, 20) == 3,
          "a full block levels out into its neighbour: %d/%d %d/%d", id_at(w, 4, y, 20), level_at(w, 4, y, 20), id_at(w, 5, y, 20), level_at(w, 5, y, 20));
    /* in the open it spreads, and the quanta are kept */
    put(w, 24, y, 8, goo, 7);
    ticks(w, 300);
    int total = 0, cells = 0;
    for (int x = 16; x <= 31; x++)
        for (int z = 0; z <= 15; z++)
            if (id_at(w, x, y, z) == goo->id) { cells++; total += level_at(w, x, y, z) + 1; }
    CHECK(total == 8 && cells > 1, "spread over %d cells with %d quanta of 8", cells, total);
    /* IFluidBlock.place: half a bucket is four quanta; into a block of four, a block of eight */
    /* (FluidBlockWrapper's contents are getFilledPercentage's: (4 + 1) / (8 + 1) of a bucket) */
    CHECK(!strcmp(lfl(w, "goo 10 %d 28 500", y), "500 556 false"), "BlockFluidFinite.place, then its handler's contents: %s", g_reply);
    CHECK(!strcmp(lfl(w, "goo 10 %d 28 1000", y), "500 1000 true"), "a full block takes only what is missing: %s", g_reply);
    /* a finite fluid falls: goo above air drops onto the ground */
    put(w, 12, y + 3, 28, goo, 3);
    ticks(w, 100);
    CHECK(id_at(w, 12, y + 3, 28) == 0 && id_at(w, 12, y, 28) == goo->id, "it fell to the ground");
}

/* ------------------------------------------------------------------ handlers, FluidUtil, buckets */
static void test_handlers(World *w) {
    const Block *tank = block_by_name("lfl:tank"), *acid = block_by_name("lfl:acid"), *water = block_by_name("minecraft:water");
    const Item *acid_bucket = item_by_name("forge:bucketfilled");
    const int y = g_ground;
    if (!tank || !acid || !acid_bucket) { CHECK(0, "the tank, the acid and its bucket"); return; }
    put(w, 2, y, 2, tank, 0);
    CHECK(!strcmp(lfl(w, "tankfill 2 %d 2 1500", y), "1500 fill 1500"), "a tile entity's tank, from above: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankfill 2 %d 2 3000", y), "2500 fill 1500,fill 2500"), "filled to its capacity: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankdrain 2 %d 2 1000", y), "1000 3000"), "drained from the north, kept in its data: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankdown 2 %d 2", y), "nil"), "no handler on the bottom: %s", g_reply);

    /* TileFluidHandler: a FluidTank of the capacity on every side, its writeToNBT at the root of the tile's record
     * (FluidName, Amount; Empty "" when there is nothing), read back from there */
    const Block *jar = block_by_name("lfl:jar");
    if (!jar) { CHECK(0, "the jar"); return; }
    put(w, 4, y, 2, jar, 0);
    CHECK(!strcmp(lfl(w, "jaramount 4 %d 2", y), "empty 2000"), "an empty tank of 2000 from below: %s", g_reply);
    CHECK(mods_tile_command(w, 4, y, 2, 0), "the jar's record written");
    Nbt *rec = tile_record_at(w, 4, y, 2);
    CHECK(rec && !strcmp(nbt_string(rec, "Empty", "-"), "") && !nbt_get(rec, "FluidName"), "an empty tank: Empty \"\" at the root");
    CHECK(!strcmp(lfl(w, "jarfill 4 %d 2 1500", y), "1500") && !strcmp(lfl(w, "jarfill 4 %d 2 900 up", y), "500"),
          "filled from two sides, one tank: %s", g_reply);
    mods_tile_command(w, 4, y, 2, 0);
    rec = tile_record_at(w, 4, y, 2);
    const Nbt *ld = rec ? nbt_get(rec, "LuaData") : NULL;
    CHECK(rec && !strcmp(nbt_string(rec, "FluidName", ""), "acid") && nbt_get(rec, "Amount") && nbt_get(rec, "Amount")->type == TAG_INT &&
          nbt_int(rec, "Amount", 0) == 2000 && !nbt_get(rec, "Empty") && (!ld || !nbt_get(ld, "tank")),
          "FluidTank.writeToNBT at the record's root: %s %d", rec ? nbt_string(rec, "FluidName", "") : "?", rec ? (int)nbt_int(rec, "Amount", 0) : 0);
    if (rec) nbt_set_int(rec, TAG_INT, "Amount", 700);
    CHECK(mods_tile_command(w, 4, y, 2, 1) && !strcmp(lfl(w, "jaramount 4 %d 2", y), "acid:700 2000"),
          "readFromNBT from the root (the record rewritten as /blockdata does): %s", g_reply);

    /* a bucket: the acid's source picked up, poured back */
    put(w, 20, y, 24, acid, 0);
    CHECK(!strcmp(lfl(w, "pickup 20 %d 24", y), "forge:bucketfilled") && id_at(w, 20, y, 24) == 0, "tryPickUpFluid: %s", g_reply);
    CHECK(!strcmp(lfl(w, "pour 20 %d 24", y), "minecraft:bucket") && id_at(w, 20, y, 24) == acid->id && level_at(w, 20, y, 24) == 0,
          "tryPlaceFluid: %s", g_reply);
    CHECK(!strcmp(lfl(w, "pickup 20 %d 25", y), "nil"), "nothing to pick up from air: %s", g_reply);
    put(w, 26, y, 26, water, 0);
    CHECK(!strcmp(lfl(w, "pickup 26 %d 26", y), "minecraft:water_bucket") && id_at(w, 26, y, 26) == 0, "vanilla water through BlockLiquidWrapper: %s", g_reply);
    CHECK(!strcmp(lfl(w, "fluidfor minecraft:flowing_lava"), "lava") && !strcmp(lfl(w, "fluidfor lfl:goo"), "goo"), "lookupFluidForBlock");

    /* the vanilla bucket's FillBucketEvent at the acid's source: the acid's own bucket, the source gone */
    Player *p = player_create(w);
    p->e.custom_name = xstrdup("Tester");
    entity_set_position(&p->e, 20.5, y, 22.5);
    g_game.player = p;
    ItemStack bucket = stack_make(item_by_name("minecraft:bucket")->id, 1, 0), filled = stack_make(0, 0, 0);
    int r = mods_event_fill_bucket(&p->e, &bucket, 1, 20, y, 24, &filled);
    CHECK(r == 1 && filled.id == acid_bucket->id && filled.tag && !strcmp(nbt_string(filled.tag, "FluidName", ""), "acid") &&
          nbt_int(filled.tag, "Amount", 0) == 1000 && id_at(w, 20, y, 24) == 0,
          "FillBucketEvent ALLOW with the universal bucket, the acid in its tag (%d, %d)", r, filled.id);
    stack_free(&filled);
    put(w, 20, y, 24, acid, 2);
    r = mods_event_fill_bucket(&p->e, &bucket, 1, 20, y, 24, &filled);
    CHECK(r == -1 && id_at(w, 20, y, 24) == acid->id, "a flowing block cannot be picked up: the use is cancelled (%d)", r);
    put(w, 20, y, 24, NULL, 0);
    r = mods_event_fill_bucket(&p->e, &bucket, 1, 2, y - 1, 2, &filled);
    CHECK(r == 0, "any other block is vanilla's (%d)", r);
    /* the acid's own bucket in the hand, the player looking at the ground: UniversalBucket.onItemRightClick pours it
     * on the block looked at, and the hand holds an empty bucket */
    for (int dy = 0; dy < 3; dy++) put(w, 20, y + dy, 22, NULL, 0);
    entity_set_position(&p->e, 20.5, y, 22.5);
    p->e.rotationPitch = 90.0f;
    p->current_item = 0;
    stack_free(&p->main[0]);
    p->main[0] = acid_stack(acid_bucket);
    player_use_item(p, 0);
    CHECK(id_at(w, 20, y, 22) == acid->id && level_at(w, 20, y, 22) == 0 && p->main[0].id == bucket.id && p->main[0].count == 1,
          "the acid's bucket poured at the player's feet (%d, held %d)", id_at(w, 20, y, 22), p->main[0].id);
    g_game.player = NULL;

    /* UniversalBucket.getItemStackDisplayName and getSubItems */
    char nm[128];
    ItemStack ub = acid_stack(acid_bucket);
    item_display_name(&ub, nm, sizeof nm);
    CHECK(!strcmp(nm, "Acid Bucket"), "the bucket's name from its fluid: %s", nm);
    stack_free(&ub);
    ub = stack_make(acid_bucket->id, 1, 0);
    item_display_name(&ub, nm, sizeof nm);
    CHECK(!strcmp(nm, "item.forge.bucketFilled.name"), "an empty universal bucket: the item's own name: %s", nm);
    const ModCreative *cr = mods_creative();
    int listed = 0, acid_listed = 0, java_listed = 0;
    for (int i = 0; cr && i < cr->item_count; i++) {
        if (cr->items[i].item_id != acid_bucket->id) continue;
        listed++;
        if (cr->items[i].tag && !strcmp(nbt_string(cr->items[i].tag, "FluidName", ""), "acid")) acid_listed++;
        if (cr->items[i].tag && !strcmp(nbt_string(cr->items[i].tag, "FluidName", ""), "jfluid")) java_listed = listed;
    }
    /* the union of both front ends' bucket fluids, in the registry's order: the Lua acid, then the layer's jfluid */
    CHECK(listed == 2 && acid_listed == 1 && java_listed == 2,
          "the creative list: a filled bucket per fluid with a bucket (the acid, the Java mod's jfluid): %d, %d, %d",
          listed, acid_listed, java_listed);
    ItemStack jb = stack_make(acid_bucket->id, 1, 0);
    jb.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(jb.tag, "FluidName", "jfluid");
    nbt_set_int(jb.tag, TAG_INT, "Amount", 1000);
    item_display_name(&jb, nm, sizeof nm);
    CHECK(!strcmp(nm, "fluid.jfluid Bucket"), "the Java fluid's bucket names it by its unlocalized name: %s", nm);
    stack_free(&jb);

    /* DispenseFluidContainer, the universal bucket's dispenser behaviour: a full one placed in front, the empty
     * container left; an empty one (no tag) picks the source up again */
    const Block *disp = block_by_name("minecraft:dispenser");
    for (int dx = 0; dx < 3; dx++) put(w, 40 + dx, y, 40, NULL, 0);
    world_set_state(w, 40, y, 40, bs_with(disp->default_state, &PROP_FACING, FACE_EAST), 2);
    ItemStack slots[9] = {{0}};
    slots[0] = acid_stack(acid_bucket);
    tile_items_save(w, tile_get_or_create(w, 40, y, 40), slots, 9);
    stack_free(&slots[0]);
    block_dispense(w, 40, y, 40, 0);
    tile_items_load(tile_get(w, 40, y, 40), slots, 9);
    CHECK(id_at(w, 41, y, 40) == acid->id && level_at(w, 41, y, 40) == 0 && slots[0].id == bucket.id && slots[0].count == 1,
          "dumpContainer: the acid in front, an empty bucket in the slot (%d, %d)", id_at(w, 41, y, 40), slots[0].id);
    for (int i = 0; i < 9; i++) stack_free(&slots[i]);
    slots[0] = stack_make(acid_bucket->id, 2, 0);
    tile_items_save(w, tile_get(w, 40, y, 40), slots, 9);
    stack_free(&slots[0]);
    block_dispense(w, 40, y, 40, 0);
    tile_items_load(tile_get(w, 40, y, 40), slots, 9);
    int full = -1;
    for (int i = 1; i < 9; i++) if (slots[i].id == acid_bucket->id && slots[i].tag) full = i;
    CHECK(id_at(w, 41, y, 40) == 0 && slots[0].id == acid_bucket->id && slots[0].count == 1 && !slots[0].tag && full > 0 &&
          !strcmp(nbt_string(slots[full].tag, "FluidName", ""), "acid"),
          "fillContainer: the source picked up, the filled bucket added to the dispenser, one empty left (%d, %d)",
          id_at(w, 41, y, 40), full);
    for (int i = 0; i < 9; i++) stack_free(&slots[i]);

    CHECK(!strcmp(lfl(w, "nbt"), "true int goo 0"), "a FluidStack through the engine's NBT: %s", g_reply);
    CHECK(!strcmp(lfl(w, "fluidmap"), "800 500 0 acid:800 goo:100 2"), "FluidHandlerFluidMap: %s", g_reply);

    /* a Java mod's fluid block (the Forge layer's IFluidBlock) as a handler from Lua, its fluid in the registry */
    put(w, 30, y, 30, g_jblock, 0);
    CHECK(!strcmp(lfl(w, "java %d %d %d", 30, y, 30), "3000 2500 250 jfluid:1000 jfluid 300 450 7 true") && id_at(w, 30, y, 30) == 0,
          "FluidBlockWrapper over a Java IFluidBlock, FluidRegistry with the layer's fluids; the block's own density and "
          "temperature (BlockFluidBase.setDensity apart from its fluid), the drained stack's tag, doesVaporize: %s", g_reply);
    CHECK(!strcmp(lfl(w, "javaplace %d %d %d", 30, y, 30), "true") && id_at(w, 30, y, 30) == g_jblock->id && g_jplaced_heat == 3,
          "tryPlaceFluid of the Java fluid places its block through the layer, its stack's tag with it: %s %d", g_reply, g_jplaced_heat);
}

/* level.dat's DefaultFluidList (FluidRegistry.writeDefaultFluidList / loadFluidDefaults), the Lua fluids for the Forge
 * layer's FluidRegistry, BlockFluidBase.getPackedLightmapCoords' block flags */
static void test_registry_sync(void) {
    Nbt *forge = nbt_new(TAG_COMPOUND, "Forge");
    CHECK(g_mods_forge_data_save_hook != NULL && g_mods_forge_data_load_hook != NULL, "the level.dat hooks are in");
    if (g_mods_forge_data_save_hook) g_mods_forge_data_save_hook(forge);
    const Nbt *list = nbt_get(forge, "DefaultFluidList");
    int water = 0, acid = 0, goo = 0;
    for (int i = 0; list && i < list->count; i++) {
        const char *s = list->children[i]->str ? list->children[i]->str : "";
        water += !strcmp(s, "minecraft:water");
        acid += !strcmp(s, "lfl:acid");
        goo += !strcmp(s, "lfl:goo");
    }
    CHECK(list && list->list_type == TAG_STRING && water == 1 && acid == 1 && goo == 1,
          "DefaultFluidList: every name's default as mod:name (%d entries)", list ? list->count : -1);
    /* a world whose default for acid is a mod not here: this installation's default stands (Forge logs it) */
    nbt_remove(forge, "DefaultFluidList");
    Nbt *l2 = nbt_add(forge, nbt_new(TAG_LIST, "DefaultFluidList"));
    l2->list_type = TAG_STRING;
    Nbt *e = nbt_add(l2, nbt_new(TAG_STRING, NULL));
    e->str = xstrdup("othermod:acid");
    if (g_mods_forge_data_load_hook) g_mods_forge_data_load_hook(forge);
    if (g_mods_forge_data_load_hook) g_mods_forge_data_load_hook(NULL);   /* a world without the list */
    nbt_free(forge);
    forge = nbt_new(TAG_COMPOUND, "Forge");
    if (g_mods_forge_data_save_hook) g_mods_forge_data_save_hook(forge);
    list = nbt_get(forge, "DefaultFluidList");
    acid = 0;
    for (int i = 0; list && i < list->count; i++) acid += list->children[i]->str && !strcmp(list->children[i]->str, "lfl:acid");
    CHECK(acid == 1, "the installation's default kept for a fluid the world names but this one lacks");
    nbt_free(forge);
    /* the Lua fluids, as Registrar.luaFluid registers them into the Forge layer's FluidRegistry */
    char *t = g_lua_fluids_hook ? g_lua_fluids_hook() : NULL;
    CHECK(t && strstr(t, "acid\tlfl\t") && strstr(t, "\tlfl:acid\t1\t") && strstr(t, "goo\tlfl\t") && strstr(t, "\nU") &&
          !strstr(t, "water\t"), "the Lua fluids for Forge's FluidRegistry: %s", t ? t : "(none)");
    free(t);
    const Block *goo_b = block_by_name("lfl:goo");
    CHECK(goo_b && (goo_b->flags & BF_FLUID_LIGHT) && !(goo_b->flags & BF_FLUID_LIGHT_DOWN),
          "a fluid block's lightmap is the brighter of it and the block above");
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char path[1200], src[1200], dir[1024];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(dir, sizeof dir, "%s/build/tmp/luafluidtest", root);
    rm_tree(dir);

    /* a mod with no fluid: nothing of the fluid system is installed */
    snprintf(path, sizeof path, "%s/plain/mods/plain", dir);
    snprintf(src, sizeof src, "%s/tests/luafluid/plain", root);
    copy_tree(src, path);
    snprintf(path, sizeof path, "%s/plain", dir);
    mods_init(path);
    CHECK(mods_count() == 1, "the plain mod did not load (see the log)");
    mods_start(NULL);
    CHECK(g_forge_fluid_hook == NULL, "no fluid: the engine's fluid hook is not installed");
    CHECK(!mods_listened(MOD_EV_FILL_BUCKET), "no fluid: nobody listens for FillBucketEvent");
    mods_shutdown();

    snprintf(path, sizeof path, "%s/lfl/mods/lfl", dir);
    snprintf(src, sizeof src, "%s/tests/luafluid/lfl", root);
    copy_tree(src, path);
    snprintf(path, sizeof path, "%s/lfl", dir);
    mods_init(path);
    CHECK(mods_count() == 1, "the test mod did not load (its asserts are in tests/luafluid/lfl/init.lua; see the log)");
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    CHECK(g_forge_fluid_hook == NULL, "nothing is installed before the blocks have their ids");
    /* another front end's hook (the Forge layer's) was there first: ours goes in front of it when the game is ready */
    g_forge_fluid_hook = fake_hook;
    g_jblock = block_by_name("minecraft:sponge");
    ((Block *)g_jblock)->flags |= BF_MOD_FLUID;   /* a Java mod's fluid block, as mods_block_extra marks one */
    g_forge_fluid_block_hook = fake_block_hook;
    g_forge_fluids_hook = fake_fluids_hook;
    mods_start(NULL);

    if (mods_count() == 1) {
        snprintf(path, sizeof path, "%s/world", dir);
        World *w = world_create(path, "luafluid", 4242, 0, "flat");
        if (!w) { CHECK(0, "a scratch world"); return 1; }
        g_game.world = w;
        for (int cx = -1; cx <= 1; cx++) for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
        for (g_ground = 255; g_ground > 0 && id_at(w, 8, g_ground - 1, 8) == 0; g_ground--) {}

        fire_world(MOD_EV_WORLD_LOAD, w);
        double v[3] = {0, 0, 0};
        const Block *water = block_by_name("minecraft:water");
        CHECK(g_forge_fluid_hook != fake_hook && g_forge_fluid_hook(0, water, w, 0, 0, 0, v) && v[0] == 0.25 && fake_calls == 1,
              "a block not ours goes to the hook that was there");
        /* ... and one installed over ours later is put behind it when the next world loads */
        int (*mine)(int, const Block *, World *, int, int, int, double *) = g_forge_fluid_hook;
        g_forge_fluid_hook = fake_hook;
        fire_world(MOD_EV_WORLD_LOAD, w);
        CHECK(g_forge_fluid_hook == mine, "ours in front again after a world load");

        test_classic(w);
        test_finite(w);
        test_handlers(w);
        test_fog(w);
        test_bucket_models();
        test_vertex_colour(w);
        test_registry_sync();
        fire_world(MOD_EV_WORLD_UNLOAD, w);
        g_game.world = NULL;
    }

    mods_shutdown();
    ((Block *)g_jblock)->flags &= ~BF_MOD_FLUID;
    g_forge_fluid_block_hook = NULL;
    g_forge_fluids_hook = NULL;
    CHECK(g_forge_fluid_hook == fake_hook, "mods_shutdown gave the hook back");
    const Block *acid = block_by_name("lfl:acid");
    CHECK(!acid || acid->cls->light_value != NULL, "the block's class is its own again");
    printf("test_luafluid: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
