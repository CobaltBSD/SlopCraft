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

/* ------------------------------------------------------------------ the hooks a game without fluids keeps */
static int fake_calls;
static int fake_hook(int op, const Block *b, World *w, int x, int y, int z, double *out) {
    (void)op; (void)b; (void)w; (void)x; (void)y; (void)z;
    fake_calls++;
    out[0] = 0.25;
    return 1;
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
    const Item *acid_bucket = item_by_name("lfl:acid_bucket");
    const int y = g_ground;
    if (!tank || !acid || !acid_bucket) { CHECK(0, "the tank, the acid and its bucket"); return; }
    put(w, 2, y, 2, tank, 0);
    CHECK(!strcmp(lfl(w, "tankfill 2 %d 2 1500", y), "1500 fill 1500"), "a tile entity's tank, from above: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankfill 2 %d 2 3000", y), "2500 fill 1500,fill 2500"), "filled to its capacity: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankdrain 2 %d 2 1000", y), "1000 3000"), "drained from the north, kept in its data: %s", g_reply);
    CHECK(!strcmp(lfl(w, "tankdown 2 %d 2", y), "nil"), "no handler on the bottom: %s", g_reply);

    /* a bucket: the acid's source picked up, poured back */
    put(w, 20, y, 24, acid, 0);
    CHECK(!strcmp(lfl(w, "pickup 20 %d 24", y), "lfl:acid_bucket") && id_at(w, 20, y, 24) == 0, "tryPickUpFluid: %s", g_reply);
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
    CHECK(r == 1 && filled.id == acid_bucket->id && id_at(w, 20, y, 24) == 0, "FillBucketEvent ALLOW with the filled bucket (%d, %d)", r, filled.id);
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
    p->main[0] = stack_make(acid_bucket->id, 1, 0);
    player_use_item(p, 0);
    CHECK(id_at(w, 20, y, 22) == acid->id && level_at(w, 20, y, 22) == 0 && p->main[0].id == bucket.id && p->main[0].count == 1,
          "the acid's bucket poured at the player's feet (%d, held %d)", id_at(w, 20, y, 22), p->main[0].id);
    g_game.player = NULL;

    CHECK(!strcmp(lfl(w, "nbt"), "true int goo 0"), "a FluidStack through the engine's NBT: %s", g_reply);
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
        fire_world(MOD_EV_WORLD_UNLOAD, w);
        g_game.world = NULL;
    }

    mods_shutdown();
    CHECK(g_forge_fluid_hook == fake_hook, "mods_shutdown gave the hook back");
    const Block *acid = block_by_name("lfl:acid");
    CHECK(!acid || acid->cls->light_value != NULL, "the block's class is its own again");
    printf("test_luafluid: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
