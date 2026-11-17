/* test_luasys.c - Forge's systems past its registries and events, from Lua (mod_lua_sys.c and its .lua halves): colour
 * handlers at bake time and per position, data fixers and ForgeDataVersion, a mod's own registry and its numbers in a
 * world, loot functions and conditions of a mod's own, ForgeChunkManager's tickets and forcedchunks.dat, fake players,
 * capabilities on chunks, fluids, container screens, structures, and more mod dimensions than the engine used to
 * allow.
 *
 * The mod it loads is tests/luasys/lsys, copied into build/tmp/luasystest/mods by the test itself; the checks that need
 * no world are asserts inside the mod (a failed one fails its load), the rest run through its /lsys command. The
 * objects are the client's own, built with LuaJIT.
 *
 * Usage: test_luasys [root]   (sh tests/run.sh luasys, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/mods.h"
#include "../src/mods_reg.h"
#include "../src/datafix.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/block.h"
#include "../src/render.h"
#include "../src/world.h"
#include "../src/game.h"
#include "../src/server.h"
#include "../src/util.h"
#include <lua.h>
#include "../src/mod_lua_internal.h"   /* the glue's functions, for the screens' checks */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void blocks_init(void);
int sv_dim_index(int dim);
void modlua_gui_record(int handle, int layer, int mx, int my, float partial, int width, int height, ModDrawList *out);
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)

static char g_dir[1024], g_root[1024];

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

/* tests/luasys/<src> into <dst>, recursively */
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

static char g_reply[8192];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }

/* /lsys <args...> in world w; the mod's answer in g_reply */
static const char *lsys(World *w, const char *a0, const char *a1, const char *a2, const char *a3) {
    char *argv[4] = {(char *)a0, (char *)a1, (char *)a2, (char *)a3};
    int argc = a3 ? 4 : a2 ? 3 : a1 ? 2 : 1;
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook("lsys", "Tester", NULL, w, 4, argc, argv, reply, NULL) != 1)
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

static void fire_chunk(int type, World *w, int cx, int cz, Nbt *root) {
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.w = w;
    ev.x = cx;
    ev.z = cz;
    ev.data = root;
    mods_fire(&ev);
}

/* ------------------------------------------------------------------ colours */
static void test_colors(World *w) {
    const Block *tinted = block_by_name("lsys:tinted"), *painted = block_by_name("lsys:painted");
    const Item *dye = item_by_name("lsys:dye");
    CHECK(tinted && painted && dye, "the mod's blocks and item");
    if (!tinted || !painted || !dye) return;
    mods_models_bake();   /* ModelBakeEvent: the handlers asked for every state */
    CHECK(block_color_multiplier(tinted->default_state, NULL, 0, 0, 0, 0) == 0x123456, "IBlockColor at bake time, tint 0: %06x",
          block_color_multiplier(tinted->default_state, NULL, 0, 0, 0, 0));
    CHECK(block_color_multiplier(tinted->default_state, NULL, 0, 0, 0, 1) == block_color_multiplier(block_state_from_legacy(31, 1), NULL, 0, 0, 0, 0), "\"grass\" without a world is the default grass (the tall grass's)");
    CHECK(block_color_multiplier(tinted->default_state, NULL, 0, 0, 0, 2) == 0xFFFFFF, "tint 2 has no colour");
    CHECK(item_color_multiplier(dye->id, 3, 0) == 0x100003 && item_color_multiplier(dye->id, 0, 0) == 0x100000,
          "IItemColor per damage value: %06x %06x", item_color_multiplier(dye->id, 3, 0), item_color_multiplier(dye->id, 0, 0));
    CHECK(item_color_multiplier(dye->id, 0, 1) == 0xFFFFFF, "an item's tint 1 has none");
    /* a handler that reads the position, in a client's world: asked as its section is built (render_chunks.c job_new
     * calls the hook on the client's thread for every build, whatever set it off) */
    extern void (*g_chunks_section_build_hook)(World *w, int cx, int sy, int cz);
    CHECK(g_chunks_section_build_hook == mods_models_section_rebuilt, "the renderer's section-build hook is the models'");
    world_set_state(w, 3, 20, 7, painted->default_state, 3);
    int remote = w->is_remote;
    w->is_remote = 1;
    mods_models_touch(w, 3, 20, 7);
    if (g_chunks_section_build_hook) g_chunks_section_build_hook(w, 0, 1, 0);
    int c = block_color_multiplier(painted->default_state, w, 3, 20, 7, 0);
    w->is_remote = remote;
    CHECK(c == 3 * 65536 + 7, "IBlockColor with the world and the position: %06x", c);
    CHECK(block_color_multiplier(painted->default_state, NULL, 0, 0, 0, 0) == 0x010101, "and without them, its bake-time answer");
    /* IItemColor with the whole stack: its NBT reaches the handler as the stack is drawn */
    ItemStack st = stack_make(dye->id, 1, 3);
    CHECK(item_stack_color_multiplier(&st, 0) == 0x100003, "a stack without a tag: %06x", item_stack_color_multiplier(&st, 0));
    st.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_int(st.tag, TAG_INT, "Shade", 0x00ABCD);
    CHECK(item_stack_color_multiplier(&st, 0) == 0x00ABCD, "the handler read the stack's NBT: %06x", item_stack_color_multiplier(&st, 0));
    nbt_free(st.tag);
    /* a handler given no options is asked per position (Forge always passes the world), and again at every rebuild of
     * its 16^3 render chunk, as BlockModelRenderer asks it in RenderChunk.rebuildChunk: a change anywhere in the
     * section, and a rebuild no block change set off - a light change (notifyLightSet), a renderer reload (F3+A) */
    const Block *counted = block_by_name("lsys:counted");
    CHECK(counted != NULL, "lsys:counted");
    if (counted && g_chunks_section_build_hook) {
        world_set_state(w, 1, 20, 1, counted->default_state, 3);
        w->is_remote = 1;
        mods_models_touch(w, 1, 20, 1);
        g_chunks_section_build_hook(w, 0, 1, 0);   /* the section the change marked */
        int c1 = block_color_multiplier(counted->default_state, w, 1, 20, 1, 0);
        mods_models_touch(w, 9, 25, 9);            /* the same section, far from it */
        g_chunks_section_build_hook(w, 0, 1, 0);
        int c2 = block_color_multiplier(counted->default_state, w, 1, 20, 1, 0);
        g_chunks_section_build_hook(w, 0, 1, 0);   /* rebuilt for a light change, or a reload: no block changed */
        int c3 = block_color_multiplier(counted->default_state, w, 1, 20, 1, 0);
        mods_models_touch(w, 40, 25, 40);          /* another section: no rebuild of this one */
        g_chunks_section_build_hook(w, 2, 1, 2);
        g_chunks_section_build_hook(w, 0, 2, 0);   /* the section above: not its */
        int c4 = block_color_multiplier(counted->default_state, w, 1, 20, 1, 0);
        w->is_remote = remote;
        CHECK(c1 > 0x200000 && c2 == c1 + 1, "asked per position, again over its render chunk: %06x %06x", c1, c2);
        CHECK(c3 == c2 + 1, "asked again at a rebuild no block change set off (light, F3+A): %06x %06x", c2, c3);
        CHECK(c4 == c3, "not asked for another section's rebuild: %06x %06x", c3, c4);
        CHECK(block_color_multiplier(counted->default_state, NULL, 0, 0, 0, 0) == 0x0F0F0F, "its bake-time answer with no world");
    }
    /* a handler on vanilla's own tinted blocks and items replaces vanilla's there (BlockColors.registerBlockColorHandler,
     * ItemColors.registerItemColorHandler: Forge's maps, the last registration winning); the rest stay vanilla's */
    const Block *lily = block_by_name("minecraft:waterlily"), *wire = block_by_name("minecraft:redstone_wire");
    const Block *grass = block_by_name("minecraft:grass"), *stem = block_by_name("minecraft:pumpkin_stem");
    const Block *leaves = block_by_name("minecraft:leaves");
    if (lily && wire && grass && stem && leaves) {
        CHECK(block_color_multiplier(lily->default_state, NULL, 0, 0, 0, 0) == 0x222222,
              "the lily pad's second handler, not vanilla's 7455580 nor the first: %06x", block_color_multiplier(lily->default_state, NULL, 0, 0, 0, 0));
        CHECK(block_color_multiplier(lily->default_state, w, 1, 4, 1, 0) == 0x222222, "and in a world, not vanilla's 2129968");
        BState w15 = wire->cls->state_from_meta(wire, 15), w0 = wire->cls->state_from_meta(wire, 0);
        CHECK(block_color_multiplier(w15, w, 0, 4, 0, 0) == 0x000F07 && block_color_multiplier(w0, NULL, 0, 0, 0, 0) == 0x000007,
              "the redstone wire's by its power: %06x %06x", block_color_multiplier(w15, w, 0, 4, 0, 0), block_color_multiplier(w0, NULL, 0, 0, 0, 0));
        CHECK(block_color_multiplier(grass->default_state, NULL, 0, 0, 0, 0) == 0xFFFFFF, "the grass block's handler answers -1 with no world: white");
        world_set_state(w, 5, 21, 6, grass->default_state, 3);
        w->is_remote = 1;
        mods_models_touch(w, 5, 21, 6);
        if (g_chunks_section_build_hook) g_chunks_section_build_hook(w, 0, 1, 0);
        int gc = block_color_multiplier(grass->default_state, w, 5, 21, 6, 0);
        w->is_remote = remote;
        CHECK(gc == 0x300506, "the grass block's handler at the position, not the biome's: %06x", gc);
        BState s7 = stem->cls->state_from_meta(stem, 7);
        CHECK(block_color_multiplier(s7, NULL, 0, 0, 0, 0) == ((7 * 32) << 16 | (255 - 7 * 8) << 8 | 7 * 4),
              "a stem nobody registered for keeps vanilla's colour");
        CHECK(block_color_multiplier(leaves->cls->state_from_meta(leaves, 1), NULL, 0, 0, 0, 0) == 0x619961, "spruce leaves keep vanilla's pine colour");
        ItemStack helm = stack_make(298, 1, 0);
        CHECK(item_color_multiplier(298, 0, 0) == 0x0A0B0C && item_stack_color_multiplier(&helm, 0) == 0x0A0B0C,
              "the leather helmet's handler, not vanilla's dye colour: %06x %06x", item_color_multiplier(298, 0, 0), item_stack_color_multiplier(&helm, 0));
        CHECK(item_color_multiplier(299, 0, 0) == 10511680, "the leather chestplate keeps vanilla's");
    } else CHECK(0, "vanilla's tinted blocks");
    mods_models_positions_clear();
}

/* ------------------------------------------------------------------ longs past 2^53: sc.random, sc.world.seed */
static void test_seed(World *w) {
    JRandom r;
    long long i = 0, hi = 0, lo = 0, i2 = 0, s = 0, shi = 0, slo = 0;
    sscanf(lsys(w, "seed", NULL, NULL, NULL), "%lld %lld %lld %lld %lld %lld %lld", &i, &hi, &lo, &i2, &s, &shi, &slo);
    jr_seed(&r, (int64_t)0x123456789ABCDEF0LL);
    int want = jr_next_int(&r);
    int64_t l = jr_next_long(&r);
    CHECK(i == want, "new Random(0x123456789ABCDEF0) from its halves: nextInt %lld, Java's %d (%s)", i, want, g_reply);
    CHECK(hi == (int32_t)((uint64_t)l >> 32) && lo == (long long)(uint32_t)(uint64_t)l, "nextLong exactly as its halves: %s", g_reply);
    jr_seed(&r, l);
    CHECK(i2 == jr_next_int(&r), "set_seed(hi, lo) with them: %s", g_reply);
    CHECK(s == 4242 && shi == 0 && slo == 4242, "sc.world.seed and its halves: %s", g_reply);
}

/* ------------------------------------------------------------------ data fixers */
static Nbt *chunk_root(const char *forge_version_mod, int forge_version) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_set_int(root, TAG_INT, "DataVersion", 1343);
    if (forge_version_mod) {
        Nbt *fv = nbt_add(root, nbt_new(TAG_COMPOUND, "ForgeDataVersion"));
        nbt_set_int(fv, TAG_INT, forge_version_mod, forge_version);
    }
    Nbt *lvl = nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
    nbt_set_int(lvl, TAG_INT, "xPos", 0);
    nbt_set_int(lvl, TAG_INT, "zPos", 0);
    Nbt *ents = nbt_add(lvl, nbt_new(TAG_LIST, "Entities"));
    ents->list_type = TAG_COMPOUND;
    Nbt *pig = nbt_add(ents, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(pig, "id", "minecraft:pig");
    Nbt *tes = nbt_add(lvl, nbt_new(TAG_LIST, "TileEntities"));
    tes->list_type = TAG_COMPOUND;
    Nbt *crate = nbt_add(tes, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(crate, "id", "lsys:crate");
    Nbt *items = nbt_add(crate, nbt_new(TAG_LIST, "Items"));
    items->list_type = TAG_COMPOUND;
    Nbt *it = nbt_add(items, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(it, "id", "lsys:old_dye");
    nbt_set_int(it, TAG_BYTE, "Count", 1);
    return root;
}

static void test_datafix(void) {
    CHECK(datafix_mod_count() == 1 && datafix_mod_version("lsys") == 3, "CompoundDataFixer.init(\"lsys\", 3)");
    /* data with no ForgeDataVersion: every fix of the mod runs (getVersion is -1) */
    Nbt *root = chunk_root(NULL, 0);
    CHECK(datafix_process(DF_CHUNK, root), "the fixer ran");
    Nbt *lvl = nbt_get(root, "Level");
    CHECK(nbt_int(lvl, "LsysFixed", 0) == 1 && nbt_int(lvl, "LsysFrom", 0) == -1, "the chunk fix ran once, from version -1 (%d, %d)",
          (int)nbt_int(lvl, "LsysFixed", 0), (int)nbt_int(lvl, "LsysFrom", 0));
    Nbt *pig = nbt_get(lvl, "Entities")->children[0];
    CHECK(nbt_int(pig, "LsysPig", 0) == 1 && nbt_get(pig, "LsysPig")->type == TAG_BYTE, "the entity fix reached the chunk's entity, as a byte");
    CHECK(nbt_int(pig, "LsysOrder", 0) == 1, "the fix of version 2, registered after the one of 3, ran before it (ModFixs.registerFix's order)");
    Nbt *item = nbt_get(nbt_get(lvl, "TileEntities")->children[0], "Items")->children[0];
    CHECK(!strcmp(nbt_string(item, "id", ""), "lsys:dye"), "the mod's walker carried the item fix into its tile entity: %s", nbt_string(item, "id", ""));
    CHECK(nbt_int(nbt_get(lvl, "TileEntities")->children[0], "LsysWalks", 0) == 1, "vanilla up to date: the walkers ran once, for lsys");
    nbt_free(root);
    /* vanilla's data out of date too: CompoundDataFixer.process runs the walkers once per out-of-date fixer, in
     * modFixers' HashMap order - "minecraft" (bucket 0) before "lsys" (bucket 3) - and the nested tile entity goes
     * through the same loop each time: two turns of two walks each, lsys's chunk fix coming after the first two */
    root = chunk_root(NULL, 0);
    nbt_set_int(root, TAG_INT, "DataVersion", 1342);
    CHECK(datafix_process(DF_CHUNK, root), "the fixer ran on 1342 data");
    lvl = nbt_get(root, "Level");
    CHECK(nbt_int(nbt_get(lvl, "TileEntities")->children[0], "LsysWalks", 0) == 4 && nbt_int(lvl, "LsysWalksBefore", -1) == 2,
          "the walkers ran per fixer, vanilla's turn first (%d walks, %d before lsys's fix)",
          (int)nbt_int(nbt_get(lvl, "TileEntities")->children[0], "LsysWalks", 0), (int)nbt_int(lvl, "LsysWalksBefore", -1));
    nbt_free(root);
    /* ForgeDataVersion's "minecraft" stands for the data's vanilla version (getVersions puts it over DataVersion) */
    root = chunk_root("lsys", 3);
    nbt_set_int(nbt_get(root, "ForgeDataVersion"), TAG_INT, "minecraft", 1342);
    datafix_process(DF_CHUNK, root);
    lvl = nbt_get(root, "Level");
    CHECK(nbt_int(nbt_get(lvl, "TileEntities")->children[0], "LsysWalks", 0) == 1 && !nbt_get(lvl, "LsysFixed"),
          "ForgeDataVersion.minecraft 1342: vanilla's turn alone, the walkers once");
    nbt_free(root);
    /* written at version 2: only the fix of version 3 runs */
    root = chunk_root("lsys", 2);
    datafix_process(DF_CHUNK, root);
    lvl = nbt_get(root, "Level");
    pig = nbt_get(lvl, "Entities")->children[0];
    CHECK(!nbt_get(lvl, "LsysFixed") && nbt_int(pig, "LsysPig", 0) == 1, "from version 2: the entity fix only");
    Nbt *crate = nbt_get(lvl, "TileEntities")->children[0];
    CHECK(nbt_int(crate, "LsysSaw", 0) == 2 && nbt_int(crate, "LsysMc", 0) == 1343,
          "the walker's holder answers the data's versions (lsys %d, minecraft %d), not the mod's",
          (int)nbt_int(crate, "LsysSaw", 0), (int)nbt_int(crate, "LsysMc", 0));
    nbt_free(root);
    /* a fix that throws: the exception leaves CompoundDataFixer.process, and the load fails */
    root = chunk_root(NULL, 0);
    nbt_set_int(nbt_get(root, "Level"), TAG_BYTE, "LsysBoom", 1);
    CHECK(!datafix_process(DF_CHUNK, root), "a throwing fix fails the load");
    nbt_free(root);
    root = chunk_root(NULL, 0);
    CHECK(datafix_process(DF_CHUNK, root), "and the next load is not failed by it");
    nbt_free(root);
    /* up to date: nothing */
    root = chunk_root("lsys", 3);
    datafix_process(DF_CHUNK, root);
    lvl = nbt_get(root, "Level");
    pig = nbt_get(lvl, "Entities")->children[0];
    CHECK(!nbt_get(lvl, "LsysFixed") && !nbt_get(pig, "LsysPig"), "data at the mod's version is left alone");
    nbt_free(root);
    /* a fix that hands back a compound of its own: the data is that compound from then on */
    root = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(root, "id", "minecraft:cow");
    nbt_set_int(root, TAG_INT, "LsysOld", 5);
    CHECK(datafix_process(DF_ENTITY, root), "the cow's fixes ran");
    CHECK(nbt_int(root, "LsysReplaced", 0) == 1 && !nbt_get(root, "LsysOld") && !strcmp(nbt_string(root, "id", ""), "minecraft:cow"),
          "fixTagCompound's own compound replaced the data");
    nbt_free(root);
    /* writeVersionData */
    root = nbt_new(TAG_COMPOUND, "");
    datafix_write_versions(root);
    Nbt *fv = nbt_get(root, "ForgeDataVersion");
    CHECK(fv && nbt_int(fv, "lsys", -1) == 3 && nbt_int(fv, "minecraft", -1) == 1343, "ForgeDataVersion {minecraft: 1343, lsys: 3}");
    nbt_free(root);
}

/* ------------------------------------------------------------------ a mod's registry in a world */
static void test_registry(World *w) {
    CHECK(!strcmp(lsys(w, "spells", NULL, NULL, NULL), "1 2 3 2"), "the game's numbers: %s", g_reply);
    /* a world that knows b as 0, a as 5 and a spell no longer registered as 2 */
    Nbt *level = nbt_new(TAG_COMPOUND, "");
    Nbt *regs = nbt_add(nbt_add(level, nbt_new(TAG_COMPOUND, "FML")), nbt_new(TAG_COMPOUND, "Registries"));
    Nbt *ids = nbt_add(nbt_add(regs, nbt_new(TAG_COMPOUND, "lsys:spells")), nbt_new(TAG_LIST, "ids"));
    ids->list_type = TAG_COMPOUND;
    const char *K[3] = {"lsys:b", "lsys:a", "lsys:gone"};
    const int V[3] = {0, 5, 2};
    for (int i = 0; i < 3; i++) {
        Nbt *e = nbt_add(ids, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", K[i]);
        nbt_set_int(e, TAG_INT, "V", V[i]);
    }
    void *maps = world_regids_build(level, "lsysworld");
    /* none was 0 in the game and is taken by b in the world: the lowest free (1); c keeps 3 */
    CHECK(!strcmp(lsys(w, "spells", NULL, NULL, NULL), "5 0 3 3"), "the world's numbers: %s", g_reply);
    Nbt *out = nbt_new(TAG_COMPOUND, "Registries");
    world_regids_write(maps, out);
    Nbt *l = nbt_get(nbt_get(out, "lsys:spells"), "ids");
    int seen_gone = 0, seen_none = -1, n = l ? l->count : 0;
    for (int i = 0; i < n; i++) {
        if (!strcmp(nbt_string(l->children[i], "K", ""), "lsys:gone")) seen_gone = nbt_int(l->children[i], "V", -1) == 2;
        if (!strcmp(nbt_string(l->children[i], "K", ""), "lsys:none")) seen_none = (int)nbt_int(l->children[i], "V", -1);
    }
    CHECK(n == 5 && seen_gone && seen_none == 1, "FML/Registries/lsys:spells: %d ids, the missing one kept, none at %d", n, seen_none);
    CHECK(nbt_get(nbt_get(out, "lsys:spells"), "blocked") && nbt_get(nbt_get(out, "lsys:spells"), "blocked")->type == TAG_INT_ARRAY,
          "Forge's layout");
    nbt_free(out);
    world_regids_free(maps);
    nbt_free(level);
    /* a world without the registry: the game's numbers again */
    Nbt *empty = nbt_new(TAG_COMPOUND, "");
    maps = world_regids_build(empty, "vanilla");
    CHECK(!strcmp(lsys(w, "spells", NULL, NULL, NULL), "1 2 3 4"), "back to the game's: %s", g_reply);
    world_regids_free(maps);
    nbt_free(empty);
}

/* ------------------------------------------------------------------ loot */
static void test_loot(void) {
    JRandom r;
    jr_seed(&r, 1);
    LootCtx c;
    memset(&c, 0, sizeof c);
    ItemStack out[16];
    int n = loot_generate("lsys:test", &r, &c, out, 16);
    int diamonds = 0, emeralds = 0;
    for (int i = 0; i < n; i++) {
        if (out[i].id == item_by_name("minecraft:diamond")->id) diamonds += out[i].count;
        if (out[i].id == item_by_name("minecraft:emerald")->id) emeralds += out[i].count;
        stack_free(&out[i]);
    }
    CHECK(diamonds == 6 && emeralds == 0, "set_count 3, then the mod's \"double\"; the mod's condition kept the second pool out (%d, %d)",
          diamonds, emeralds);
    CHECK(!loot_table_loads("lsys:bad"), "a table whose mod condition does not validate is the empty table");
    /* ForgeHooks.readPoolName / readLootEntryName: a table outside minecraft's namespace without a pool's name, or with
     * two entries of one name in a pool, throws as it deserializes - the empty table */
    CHECK(!loot_table_loads("lsys:unnamed"), "a mod's table with an unnamed pool does not load");
    CHECK(!loot_table_loads("lsys:dupe"), "nor one with two entries of one name in a pool");
    CHECK(loot_table_loads("lsys:named"), "the same entries told apart by entryName load");
    /* LootTableLoadEvent: the mod's pool on vanilla's junk table */
    jr_seed(&r, 2);
    int emerald = 0;
    for (int k = 0; k < 4; k++) {
        n = loot_generate("minecraft:gameplay/fishing/junk", &r, &c, out, 16);
        for (int i = 0; i < n; i++) { emerald += out[i].id == item_by_name("minecraft:emerald")->id; stack_free(&out[i]); }
    }
    CHECK(emerald == 4, "the pool added in loot_table_load rolls every time (%d)", emerald);
}

/* LootTableList.getAll: the HashSet<ResourceLocation>'s order - HashMap's, a table of 128 for 83 names (resized past
 * 12, 24, 48, 96), each in bin (h ^ h >>> 16) & 127 of h = 31 * namespace.hashCode() + path.hashCode(), a bin in the
 * order its names were added (none holds 8) */
static void test_loot_all(World *w) {
    char list[8192];
    snprintf(list, sizeof list, "%s", lsys(w, "lootall", NULL, NULL, NULL));
    char *names[128];
    int n = 0;
    for (char *p = strtok(list, ";"); p && n < 128; p = strtok(NULL, ";")) names[n++] = p;
    CHECK(n == 83, "getAll: %d names", n);
    int sorted = 1, has_mod = 0;
    for (int i = 0; i < n; i++) {
        const char *colon = strchr(names[i], ':');
        char ns[64];
        snprintf(ns, sizeof ns, "%.*s", colon ? (int)(colon - names[i]) : 0, names[i]);
        int32_t h = (int32_t)((uint32_t)java_string_hash(ns) * 31u + (uint32_t)java_string_hash(colon ? colon + 1 : names[i]));
        int bin = (int)(((uint32_t)h ^ ((uint32_t)h >> 16)) & 127);
        static int prev;
        if (i && bin < prev) sorted = 0;
        prev = bin;
        has_mod |= !strcmp(names[i], "lsys:chests/vault");
    }
    CHECK(sorted && has_mod, "in the HashSet's order, the mod's table among vanilla's");
}

/* ------------------------------------------------------------------ chunk loading */
/* [forgegui] the Forge layer's ForceChunkEvent / UnforceChunkEvent for the Lua mods' tickets (g_forge_ticket_event_hook) */
static char g_forge_tickets[128];
static void forge_ticket_seen(int force, int dim, int cx, int cz, const char *mod, int type) {
    size_t l = strlen(g_forge_tickets);
    snprintf(g_forge_tickets + l, sizeof g_forge_tickets - l, "%c%d,%d,%d%s%d;", force ? 'F' : 'U', dim, cx, cz, mod, type);
}

static void test_tickets(World *w) {
    char path[1200];
    snprintf(path, sizeof path, "%s/forcedchunks.dat", w->dir);
    /* a ticket of a mod the Lua side does not know (the Forge layer's): it must survive the Lua mods' save */
    {
        Nbt *root = nbt_new(TAG_COMPOUND, "");
        Nbt *tl = nbt_add(root, nbt_new(TAG_LIST, "TicketList"));
        tl->list_type = TAG_COMPOUND;
        Nbt *h = nbt_add(tl, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(h, "Owner", "forgemod");
        Nbt *ts = nbt_add(h, nbt_new(TAG_LIST, "Tickets"));
        ts->list_type = TAG_COMPOUND;
        Nbt *t = nbt_add(ts, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_int(t, TAG_BYTE, "Type", 0);
        nbt_set_int(t, TAG_BYTE, "ChunkListDepth", 25);
        size_t len;
        uint8_t *d = nbt_serialize(root, &len);
        file_write(path, d, len);
        free(d);
        nbt_free(root);
    }
    fire_world(MOD_EV_WORLD_LOAD, w);
    g_forge_tickets[0] = 0;
    g_forge_ticket_event_hook = forge_ticket_seen;
    CHECK(!strcmp(lsys(w, "ticket", NULL, NULL, NULL), "3 198 25"), "requestTicket, forceChunk x3: %s", g_reply);
    g_forge_ticket_event_hook = NULL;
    CHECK(!strcmp(g_forge_tickets, "F0,5,5lsys0;F0,6,6lsys0;F0,9,9lsys0;"),
          "the Lua tickets' ForceChunkEvent on the Forge layer's bus: %s", g_forge_tickets);
    CHECK(world_chunk_forced(w, 5, 5) && world_chunk_forced(w, 6, 6) && world_chunk_forced(w, 9, 9), "the chunks are the world's forced ones");
    fire_world(MOD_EV_WORLD_SAVE, w);
    size_t len = 0;
    uint8_t *d = file_read(path, &len);
    Nbt *root = d ? nbt_parse(d, len) : NULL;
    free(d);
    Nbt *tl = root ? nbt_get(root, "TicketList") : NULL;
    int lsys_tickets = -1, foreign = 0, data_ok = 0;
    for (int i = 0; tl && i < tl->count; i++) {
        const char *owner = nbt_string(tl->children[i], "Owner", "");
        Nbt *ts = nbt_get(tl->children[i], "Tickets");
        if (!strcmp(owner, "forgemod")) foreign = ts && ts->count == 1;
        if (!strcmp(owner, "lsys") && ts) {
            lsys_tickets = ts->count;
            Nbt *md = ts->count ? nbt_get(ts->children[0], "ModData") : NULL;
            data_ok = md && nbt_int(md, "cx", 0) == 5 && nbt_get(ts->children[0], "ChunkListDepth")->type == TAG_BYTE;
        }
    }
    CHECK(lsys_tickets == 2 && data_ok, "forcedchunks.dat: the mod's two tickets with their ModData (%d)", lsys_tickets);
    CHECK(foreign, "and the other owner's ticket kept");
    nbt_free(root);
    fire_world(MOD_EV_WORLD_UNLOAD, w);
    world_force_chunk(w, 5, 5, 0); world_force_chunk(w, 6, 6, 0); world_force_chunk(w, 9, 9, 0);
    /* loadWorld: the ordered callback keeps one ticket, the loaded callback forces its chunk again */
    fire_world(MOD_EV_WORLD_LOAD, w);
    CHECK(!strcmp(lsys(w, "loaded", NULL, NULL, NULL), "5,5"), "LoadingCallback with what OrderedLoadingCallback kept: %s", g_reply);
    CHECK(world_chunk_forced(w, 5, 5) && !world_chunk_forced(w, 9, 9), "its chunk forced again, the dropped ticket's not");
    lsys(w, "ticket", NULL, NULL, NULL);
    CHECK(!strcmp(lsys(w, "release", NULL, NULL, NULL), "2"), "releaseTicket unforces its chunks: %s", g_reply);
    CHECK(!world_chunk_forced(w, 6, 6) && world_chunk_forced(w, 5, 5), "the other tickets' stay");
}

/* ------------------------------------------------------------------ fake players */
static void test_fake(World *w) {
    for (int y = 0; y < 3; y++) world_set_state(w, 2, y, 2, block_by_name("minecraft:stone")->default_state, 3);
    for (int y = 3; y < 8; y++) world_set_state(w, 2, y, 2, 0, 3);
    world_set_state(w, 2, 3, 2, block_by_name("minecraft:dirt")->default_state, 3);
    int before = world_entity_count(w);
    const char *r = lsys(w, "fake", NULL, NULL, NULL);
    CHECK(!strcmp(r, "true true [lsys] [Minecraft]"), "use_on and break_block: %s", r);
    CHECK(BS_ID(world_get_state(w, 2, 4, 2)) == 0, "the dirt it placed is gone again");
    int items = 0;
    for (int i = 0; i < world_entity_count(w); i++) items += entity_is_type(world_entity_at(w, i), "item");
    CHECK(items >= 1 && world_entity_count(w) > before, "breaking it dropped the block (%d items)", items);
}

/* ------------------------------------------------------------------ chunk capabilities */
static void test_chunk_caps(World *w) {
    CHECK(!strcmp(lsys(w, "charge", "4", "4", "7"), "7"), "a chunk's capability set");
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
    fire_chunk(MOD_EV_CHUNK_UNLOAD, w, 4, 4, NULL);
    fire_chunk(MOD_EV_CHUNK_DATA_SAVE, w, 4, 4, root);
    Nbt *caps = nbt_get(nbt_get(root, "Level"), "ForgeCaps");
    Nbt *ch = caps ? nbt_get(caps, "lsys:charge") : NULL;
    CHECK(ch && nbt_int(ch, "v", 0) == 7, "saved in the chunk's ForgeCaps");
    CHECK(!strcmp(lsys(w, "charge", "4", "4", NULL), "0"), "an unloaded chunk's capability went with it: %s", g_reply);
    fire_chunk(MOD_EV_CHUNK_DATA_LOAD, w, 4, 4, root);
    CHECK(!strcmp(lsys(w, "charge", "4", "4", NULL), "7"), "and comes back with the chunk: %s", g_reply);
    nbt_free(root);
}

/* ------------------------------------------------------------------ container screens
 * The client's half of a Lua container as FML's OpenGui reaches it (the glue's gui_client_open, which mod_lua_gui.c's
 * lua_open_gui calls), and the rules both halves share (the same glue functions answer the server's window). */
static int glue(const char *fn) { return modlua_glue_fn(fn); }
static void push_named(const char *item) {
    lua_newtable(L);
    lua_pushstring(L, item); lua_setfield(L, -2, "item");
    lua_pushinteger(L, 1); lua_setfield(L, -2, "count");
}
static int geti(int t, int i) { lua_rawgeti(L, t, i); int v = (int)lua_tonumber(L, -1); lua_pop(L, 1); return v; }

/* gui_transfer's first range for a slot: [a, b), reverse */
static void transfer_range(int handle, int slot, int *a, int *b, int *rev) {
    *a = *b = *rev = -1;
    if (!glue("gui_transfer")) return;
    lua_pushinteger(L, handle); lua_pushinteger(L, slot); lua_pushinteger(L, 39);
    modlua_glue_call(3, 1);
    if (lua_istable(L, -1)) {
        lua_rawgeti(L, -1, 1);
        if (lua_istable(L, -1)) {
            int t = lua_gettop(L);
            *a = geti(t, 1); *b = geti(t, 2);
            lua_rawgeti(L, t, 3); *rev = lua_toboolean(L, -1); lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

static int valid_for(int handle, int slot, const char *item) {
    int r = -1;
    if (!glue("gui_valid")) return r;
    lua_pushinteger(L, handle); lua_pushinteger(L, slot); push_named(item);
    modlua_glue_call(3, 1);
    r = lua_isnil(L, -1) ? 2 : lua_toboolean(L, -1);
    lua_pop(L, 1);
    return r;
}

static void test_gui(World *w) {
    mods_lock();
    int handle = 0, xs = 0, ys = 0, n = 0, c0 = -9, x0 = 0, y0 = 0, c3 = 0, x3 = 0, y3 = 0;
    if (glue("gui_client_open")) {
        lua_pushinteger(L, 7); lua_pushstring(L, "lsys"); lua_pushinteger(L, 0);
        lua_pushinteger(L, 1); lua_pushinteger(L, 2); lua_pushinteger(L, 3);
        modlua_glue_call(6, 4);
        handle = (int)lua_tonumber(L, -4); xs = (int)lua_tonumber(L, -3); ys = (int)lua_tonumber(L, -2);
        if (lua_istable(L, -1)) {
            int t = lua_gettop(L);
            n = (int)lua_objlen(L, t);
            c0 = geti(t, 1); x0 = geti(t, 2); y0 = geti(t, 3);
            c3 = geti(t, 10); x3 = geti(t, 11); y3 = geti(t, 12);
        }
        lua_pop(L, 4);
    }
    CHECK(handle > 0 && xs == 176 && ys == 166 && n == 3 * (3 + 36), "the client's container: %d %dx%d, %d slots", handle, xs, ys, n / 3);
    CHECK(c0 == 0 && x0 == 56 && y0 == 17 && c3 == -10 && x3 == 8 && y3 == 84,
          "its layout: own slot 0 at 56,17, then InventoryPlayer's 9 at 8,84 (%d %d %d / %d %d %d)", c0, x0, y0, c3, x3, y3);
    /* Container.updateProgressBar */
    if (glue("gui_property")) { lua_pushinteger(L, handle); lua_pushinteger(L, 0); lua_pushinteger(L, 42); modlua_glue_call(3, 0); }
    int data = -1;
    if (glue("gui_debug")) {
        lua_pushinteger(L, 7);
        modlua_glue_call(1, 2);
        if (lua_istable(L, -1)) { lua_getfield(L, -1, "data"); data = geti(lua_gettop(L), 1); lua_pop(L, 1); }
        lua_pop(L, 2);
    }
    CHECK(data == 42, "SPacketWindowProperty reached gui.data (%d)", data);
    /* Slot.isItemValid, as the client predicts a click and the server checks it */
    int coal = valid_for(handle, 0, "minecraft:coal"), stone = valid_for(handle, 0, "minecraft:stone"), out = valid_for(handle, 2, "minecraft:coal");
    CHECK(coal == 1 && stone == 0 && out == 0, "the slots' rules: coal %d, stone %d, the output %d", coal, stone, out);
    /* transferStackInSlot's ranges: an own slot into the player's 36 (from the end), a player's slot into the first */
    int a, b, rev, a2, b2, rev2;
    transfer_range(handle, 0, &a, &b, &rev);
    transfer_range(handle, 10, &a2, &b2, &rev2);
    CHECK(a == 3 && b == 39 && rev == 1 && a2 == 0 && b2 == 1 && rev2 == 0, "transfer ranges [%d, %d) %d and [%d, %d) %d", a, b, rev, a2, b2, rev2);
    /* a text field: focused by a click inside it (guiLeft / guiTop of a 400x300 screen), typed into */
    if (glue("gui_resize")) { lua_pushinteger(L, handle); lua_pushinteger(L, 400); lua_pushinteger(L, 300); modlua_glue_call(3, 0); }
    int took = 0;
    if (glue("gui_mouse")) {
        lua_pushinteger(L, handle); lua_pushinteger(L, 112 + 12); lua_pushinteger(L, 67 + 72); lua_pushinteger(L, 0); lua_pushboolean(L, 1);
        modlua_glue_call(5, 1);
        took = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    const char *keys[4] = {"a", "b", "", "c"};
    const int codes[4] = {30, 48, 14, 46};
    for (int i = 0; i < 4; i++)
        if (glue("gui_key")) { lua_pushinteger(L, handle); lua_pushstring(L, keys[i]); lua_pushinteger(L, codes[i]); modlua_glue_call(3, 1); lua_pop(L, 1); }
    mods_unlock();
    CHECK(took && !strcmp(lsys(w, "text", NULL, NULL, NULL), "ac"), "GuiTextField: focused, typed and backspaced: %s", g_reply);
    /* drawGuiContainerBackgroundLayer, recorded: the background bound, the mod's own rectangle, the button */
    ModDrawList dl;
    mods_draw_init(&dl);
    modlua_gui_record(handle, 0, 0, 0, 0.0f, 400, 300, &dl);
    int bound = 0, widgets = 0, title = 0;
    for (int i = 0; i < dl.nstr; i++) {
        bound += !strcmp(dl.strs[i], "lsys:textures/gui/machine.png");
        widgets += !strcmp(dl.strs[i], "minecraft:textures/gui/widgets.png");
    }
    CHECK(dl.nops > 0 && bound && widgets, "the background layer: %d ops, the background %d, a button %d", dl.nops, bound, widgets);
    modlua_gui_record(handle, 1, 0, 0, 0.0f, 400, 300, &dl);
    for (int i = 0; i < dl.nstr; i++) title += !strcmp(dl.strs[i], "Machine");
    CHECK(title, "the foreground layer draws the title");
    mods_draw_free(&dl);
    mods_lock();
    if (glue("gui_closed")) { lua_pushinteger(L, handle); lua_pushboolean(L, 1); modlua_glue_call(2, 0); }
    int gone = 0;
    if (glue("gui_debug")) { lua_pushinteger(L, 7); modlua_glue_call(1, 2); gone = lua_isnil(L, -2); lua_pop(L, 2); }
    mods_unlock();
    CHECK(gone, "closing forgets the screen");
}

/* ------------------------------------------------------------------ dimensions */
static void test_dims(World *w) {
    int first = 0, last = 0;
    sscanf(lsys(w, "dims", NULL, NULL, NULL), "%d %d", &first, &last);
    CHECK(mods_dimension_count() == 70, "seventy mod dimensions registered (%d)", mods_dimension_count());
    CHECK(first >= 2 && last == first + 69, "ids %d .. %d", first, last);
    CHECK(sv_dim_index(last) == 3 + 69 && SV_MAX_WORLDS >= 73, "the server has a world slot for the 70th: %d of %d",
          sv_dim_index(last), SV_MAX_WORLDS);
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char path[1200], src[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(g_root, sizeof g_root, "%s", root);
    snprintf(g_dir, sizeof g_dir, "%s/build/tmp/luasystest", root);
    rm_tree(g_dir);
    snprintf(path, sizeof path, "%s/mods/lsys", g_dir);
    snprintf(src, sizeof src, "%s/tests/luasys/lsys", root);
    copy_tree(src, path);

    mods_init(g_dir);
    CHECK(mods_count() == 1, "the test mod did not load (its asserts are in tests/luasys/lsys/init.lua; see the log)");
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();

    if (mods_count() == 1) {
        snprintf(path, sizeof path, "%s/world", g_dir);
        World *w = world_create(path, "luasys", 4242, 0, "flat");
        if (!w) { CHECK(0, "a scratch world"); return 1; }
        g_game.world = w;
        for (int cx = -1; cx <= 1; cx++) for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
        test_colors(w);
        test_seed(w);
        test_datafix();
        test_registry(w);
        test_loot();
        test_loot_all(w);
        test_tickets(w);
        test_fake(w);
        test_chunk_caps(w);
        test_gui(w);
        test_dims(w);
        fire_world(MOD_EV_WORLD_UNLOAD, w);
        g_game.world = NULL;
    }

    mods_shutdown();
    CHECK(datafix_mod_count() == 0, "mods_shutdown let the mod's fixer go");
    printf("test_luasys: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
