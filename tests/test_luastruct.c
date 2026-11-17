/* test_luastruct.c - MapGenStructure for Lua mods (mod_lua_struct.c and mod_lua_struct.lua): a mod's own structure -
 * its starts and their pieces, deterministic for a seed whatever order the chunks come in, built only inside the box
 * being generated and complete across chunk borders once the chunks around are there, saved in data/<Name>.dat as
 * MapGenStructureData and read back, found by /locate - and InitMapGenEvent's replacements: a cave carver of the mod's
 * own on the primer, the ravines gone, villages of the mod's own answering /locate Village. And vanilla untouched:
 * the overworld generated with the mod loaded (its structure and replacements are in dimension 7) is block for block
 * the overworld generated with no hook in place.
 *
 * The mod is tests/luastruct/lstruct, copied into build/tmp/luastructtest/mods by the test itself; its checks that need
 * no world are asserts in the mod (a failed one fails its load), the rest go through its /lstruct command.
 *
 * Usage: test_luastruct [root]   (sh tests/run.sh luastruct, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/mods.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/block.h"
#include "../src/world.h"
#include "../src/game.h"
#include "../src/commands.h"
#include "../src/gen.h"
#include "../src/gen_biome.h"
#include "../src/util.h"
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

#define SEED 20261110LL
#define DIM 7

static char g_dir[1024];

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

static char g_reply[1 << 18];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }

/* /lstruct <args...>; the mod's answer in g_reply */
static const char *lstruct(World *w, const char *a0, const char *a1, const char *a2, const char *a3) {
    char *argv[4] = {(char *)a0, (char *)a1, (char *)a2, (char *)a3};
    int argc = a3 ? 4 : a2 ? 3 : a1 ? 2 : 1;
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook("lstruct", "Tester", NULL, w, 4, argc, argv, reply, NULL) != 1)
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

/* "x0 y0 z0 x1 y1 z1;..." -> boxes */
typedef struct { int b[6]; } Box;
static int parse_boxes(const char *s, Box *out, int max, int per) {
    int n = 0;
    while (*s && n < max) {
        char *end;
        for (int i = 0; i < per; i++) {
            out[n].b[i] = (int)strtol(s, &end, 10);
            s = end;
        }
        n++;
        while (*s == ';' || *s == ' ') s++;
    }
    return n;
}

static int block_id(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }
static int loaded(World *w, int x, int z) { return world_get_chunk_if_loaded(w, x >> 4, z >> 4) != NULL; }

/* FNV-1a over every block state of chunks cx0..cx1, cz0..cz1 */
static uint64_t hash_chunks(World *w, int cx0, int cz0, int cx1, int cz1) {
    uint64_t h = 1469598103934665603ULL;
    for (int cx = cx0; cx <= cx1; cx++)
        for (int cz = cz0; cz <= cz1; cz++) {
            if (!world_get_chunk_if_loaded(w, cx, cz)) { h ^= 0xdead; h *= 1099511628211ULL; continue; }
            for (int x = 0; x < 16; x++)
                for (int z = 0; z < 16; z++)
                    for (int y = 0; y < 256; y++) {
                        h ^= world_get_state(w, cx * 16 + x, y, cz * 16 + z);
                        h *= 1099511628211ULL;
                    }
        }
    return h;
}
/* the chunks within r of (cx, cz), row by row from the north-west, or column by column from the south-east */
static void load_around(World *w, int cx, int cz, int r, int reverse) {
    for (int i = -r; i <= r; i++)
        for (int j = -r; j <= r; j++) {
            if (reverse) world_get_chunk(w, cx - j, cz - i);
            else world_get_chunk(w, cx + i, cz + j);
        }
}

/* ------------------------------------------------------------------ vanilla untouched */
static void test_vanilla(const char *root) {
    char path[1200];
    (void)root;
    unsigned (*mask)(void) = g_gen_event_mask_hook;
    unsigned (*gens)(World *, int) = g_gen_map_gens_hook;
    void (*carve)(World *, int, int, int, Primer *) = g_gen_map_gen_carve_hook;
    int (*st)(World *, int, int, JRandom *, int, int, int, int, int, int, int *, int *, int *) = g_gen_map_gen_structure_hook;
    CHECK(mask && gens && carve && st, "the mod's replacements put their hooks in");

    /* A: the overworld with no hook at all, as without the mod */
    g_gen_event_mask_hook = NULL; g_gen_map_gens_hook = NULL; g_gen_map_gen_carve_hook = NULL; g_gen_map_gen_structure_hook = NULL;
    g_gen_event_mask = 0;
    snprintf(path, sizeof path, "%s/a", g_dir);
    World *a = world_create(path, "a", SEED, 0, "default");
    g_game.world = a;
    load_around(a, 20, 20, 3, 0);
    uint64_t ha = hash_chunks(a, 18, 18, 22, 22);
    int marks_a = block_id(a, 20 * 16 + 7, 1, 20 * 16 + 7) == 20;
    world_close(a);
    g_gen_event_mask_hook = mask; g_gen_map_gens_hook = gens; g_gen_map_gen_carve_hook = carve; g_gen_map_gen_structure_hook = st;

    /* C: the same with the mod's hooks in place - they answer for dimension 7 only */
    snprintf(path, sizeof path, "%s/c", g_dir);
    World *c = world_create(path, "c", SEED, 0, "default");
    g_game.world = c;
    load_around(c, 20, 20, 3, 0);
    uint64_t hc = hash_chunks(c, 18, 18, 22, 22);
    CHECK(c->generator && c->generator->map_gens_asked && c->generator->java_map_gens == 0,
          "the overworld's generator asked InitMapGenEvent and kept its own generators (%x)", c->generator ? c->generator->java_map_gens : 0);
    CHECK(ha == hc, "the overworld with the mod's hooks is block for block the one without (%llx %llx)",
          (unsigned long long)ha, (unsigned long long)hc);
    CHECK(!marks_a && block_id(c, 20 * 16 + 7, 1, 20 * 16 + 7) != 20, "the mod's carver did not run there");
    world_close(c);
    g_game.world = NULL;
}

/* ------------------------------------------------------------------ the mod's structure */
static Box g_pieces[256], g_built[4096];
static int g_npieces, g_nbuilt;

static void read_pieces(World *w) {
    g_npieces = parse_boxes(lstruct(w, "pieces", NULL, NULL, NULL), g_pieces, 256, 6);
    Box tmp[4096];
    int n = parse_boxes(lstruct(w, "built", NULL, NULL, NULL), tmp, 4096, 2);
    g_nbuilt = n;
    memcpy(g_built, tmp, sizeof(Box) * (size_t)n);
}
static int in_built(int x, int z) {
    for (int i = 0; i < g_nbuilt; i++)
        if (x >= g_built[i].b[0] && x <= g_built[i].b[0] + 15 && z >= g_built[i].b[1] && z <= g_built[i].b[1] + 15) return 1;
    return 0;
}
static int on_boundary(const Box *p, int x, int y, int z) {
    return x == p->b[0] || x == p->b[3] || y == p->b[1] || y == p->b[4] || z == p->b[2] || z == p->b[5];
}
static int in_box(const Box *p, int x, int y, int z) {
    return x >= p->b[0] && x <= p->b[3] && y >= p->b[1] && y <= p->b[4] && z >= p->b[2] && z <= p->b[5];
}
/* the pieces' walls where they are loaded: purpur exactly where a build's box covers them; *walls the walls built,
 * *missing those purpur should be and is not, *extra purpur where no build put it; *stray purpur in the loaded chunks
 * of the area that is on no piece's wall */
static void check_walls(World *w, int cx0, int cz0, int cx1, int cz1, int *walls, int *missing, int *extra, int *stray) {
    *walls = *missing = *extra = *stray = 0;
    for (int i = 0; i < g_npieces; i++) {
        const Box *p = &g_pieces[i];
        for (int x = p->b[0]; x <= p->b[3]; x++)
            for (int z = p->b[2]; z <= p->b[5]; z++) {
                if (!loaded(w, x, z)) continue;
                for (int y = p->b[1]; y <= p->b[4]; y++) {
                    if (!on_boundary(p, x, y, z)) continue;
                    int purpur = block_id(w, x, y, z) == 201;
                    if (in_built(x, z)) { (*walls)++; if (!purpur) (*missing)++; }
                    else if (purpur) (*extra)++;
                }
            }
    }
    for (int x = cx0 * 16; x < cx1 * 16 + 16; x++)
        for (int z = cz0 * 16; z < cz1 * 16 + 16; z++) {
            if (!loaded(w, x, z)) continue;
            for (int y = 60; y < 90; y++) {
                if (block_id(w, x, y, z) != 201) continue;
                int wall = 0;
                for (int i = 0; i < g_npieces && !wall; i++) wall = in_box(&g_pieces[i], x, y, z) && on_boundary(&g_pieces[i], x, y, z);
                if (!wall) (*stray)++;
            }
        }
}

/* FNV-1a over the blocks of the pieces near the start (the last read_pieces), with their tile entities' loot tables */
static int g_sx, g_sz;
static uint64_t hash_pieces(World *w) {
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < g_npieces; i++) {
        const Box *p = &g_pieces[i];
        if (p->b[0] >> 4 < g_sx - 3 || p->b[3] >> 4 > g_sx + 3 || p->b[2] >> 4 < g_sz - 3 || p->b[5] >> 4 > g_sz + 3) continue;
        for (int x = p->b[0]; x <= p->b[3]; x++)
            for (int z = p->b[2]; z <= p->b[5]; z++)
                for (int y = p->b[1]; y <= p->b[4]; y++) { h ^= world_get_state(w, x, y, z); h *= 1099511628211ULL; }
    }
    return h;
}

/* the dimension-7 world a test runs in: the overworld's generator there, as a WorldServerMulti of a world whose own
 * overworld (dimension 0) the mod leaves alone */
static World *open_dim(const char *name, World **base_out) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    World *base = world_create(path, name, SEED, 0, "default");
    World *w = base ? world_open_from(path, DIM, base) : NULL;
    *base_out = base;
    if (w) {
        g_game.world = w;
        fire_world(MOD_EV_WORLD_LOAD, w);
    }
    return w;
}

static Nbt *tile_at(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    Nbt *l = c ? c->tile_entities_nbt : NULL;
    for (int i = 0; l && i < l->count; i++) {
        Nbt *t = l->children[i];
        if (nbt_int(t, "x", 0) == x && nbt_int(t, "y", -1) == y && nbt_int(t, "z", 0) == z) return t;
    }
    return NULL;
}

/* ------------------------------------------------------------------ the generators' place and order
 * GameRegistry.generateWorld at the end of Chunk.populate: a chunk populated with none of its neighbours to the west
 * and north there (so no neighbourhood of it is), its own structures already run for it - by weight, the lighter
 * first though registered second, the start-less generator's can_spawn asked for that chunk alone. A world of its own:
 * the others' starts are compared between worlds explored differently. */
static void test_generator_order(void) {
    World *base, *w = open_dim("f", &base);
    if (!w) { CHECK(0, "a world for the generators' order"); return; }
    lstruct(w, "order", NULL, NULL, NULL);   /* what the other worlds' chunks ran */
    world_get_chunk(w, 300, 300); world_get_chunk(w, 301, 300); world_get_chunk(w, 300, 301);
    CHECK(!strcmp(lstruct(w, "order", NULL, NULL, NULL), ""), "nothing populated yet: %s", g_reply);
    world_get_chunk(w, 301, 301);   /* (300, 300) has its three neighbours to the south-east: it is populated */
    CHECK(!strcmp(lstruct(w, "order", NULL, NULL, NULL), "LsLight@300,300;LsHeavy@300,300"),
          "the generators ran with the chunk's populate, lightest first: %s", g_reply);
    world_close(w);
    world_close(base);
    g_game.world = NULL;
}

static char g_dump_b[1 << 16];

static void test_structure(void) {
    World *base, *w = open_dim("b", &base);
    CHECK(w && w->dimension == DIM && w->generator && w->generator->kind == GEN_OVERWORLD, "a dimension-7 world");
    if (!w) return;

    /* /locate LsTower, as a command block at (64, 64) runs it */
    char out[2048];
    int ox = 0, oz = 0;
    CHECK(g_cmd_locate_hook && g_cmd_locate_hook(w, "LsTower", 64, 64, &ox, &oz) == 1, "/locate's hook answers for LsTower");
    CHECK((ox & 15) == 8 && (oz & 15) == 8, "the centre of the start's chunk: %d %d", ox, oz);
    commands_run_logic(w, NULL, 64.5, 70, 64.5, "locate LsTower", out, sizeof out);
    char want[64];
    snprintf(want, sizeof want, "\"LsTower\",\"%d\",\"%d\"", ox, oz);
    CHECK(strstr(out, "commands.locate.success") && strstr(out, want), "/locate LsTower succeeds with the hook's answer: %s", out);
    commands_run_logic(w, NULL, 64.5, 70, 64.5, "locate LsNothing", out, sizeof out);
    CHECK(strstr(out, "commands.locate.failure") != NULL, "/locate of no structure fails: %s", out);
    CHECK(g_cmd_locate_hook(w, "Stronghold", 64, 64, &ox, &oz) == -2, "vanilla's names are the generator's");
    int sx = (ox - 8) >> 4, sz = (oz - 8) >> 4;
    g_sx = sx;
    g_sz = sz;
    int px = 0, pz = 0;
    sscanf(lstruct(w, "nearest", "LsTower", "64", "64"), "%d %d", &px, &pz);
    CHECK(px == ox && pz == oz, "sc.structures.nearest agrees: %s", g_reply);

    /* the chunks two around the start's: the four in the middle have their neighbourhood populated */
    load_around(w, sx, sz, 2, 0);
    read_pieces(w);
    CHECK(g_npieces >= 2, "the start's base and wing (%d pieces)", g_npieces);
    CHECK(g_nbuilt > 0, "built in %d boxes", g_nbuilt);
    int walls, missing, extra, stray;
    check_walls(w, sx - 2, sz - 2, sx + 2, sz + 2, &walls, &missing, &extra, &stray);
    CHECK(walls > 0 && missing == 0, "every wall in a built box is there (%d of %d missing)", missing, walls);
    CHECK(extra == 0 && stray == 0, "and nothing outside the boxes being generated (%d extra, %d stray)", extra, stray);

    /* the rest of it: every piece complete across the chunk borders */
    load_around(w, sx, sz, 5, 0);
    read_pieces(w);
    check_walls(w, sx - 5, sz - 5, sx + 5, sz + 5, &walls, &missing, &extra, &stray);
    int all = 0;
    for (int i = 0; i < g_npieces; i++) {
        const Box *p = &g_pieces[i];
        if (p->b[0] >> 4 < sx - 3 || p->b[3] >> 4 > sx + 3 || p->b[2] >> 4 < sz - 3 || p->b[5] >> 4 > sz + 3) continue;
        for (int x = p->b[0]; x <= p->b[3]; x++)
            for (int z = p->b[2]; z <= p->b[5]; z++)
                for (int y = p->b[1]; y <= p->b[4]; y++)
                    if (on_boundary(p, x, y, z)) all += block_id(w, x, y, z) != 201;
    }
    CHECK(all == 0 && missing == 0 && extra == 0 && stray == 0, "the pieces near the start are whole (%d holes, %d/%d/%d)", all, missing, extra, stray);
    int cx = 0, cy = 0, cz = 0;
    CHECK(sscanf(lstruct(w, "chests", NULL, NULL, NULL), "%d %d %d", &cx, &cy, &cz) == 3, "the base's chest: %s", g_reply);
    Nbt *te = tile_at(w, cx, cy, cz);
    CHECK(block_id(w, cx, cy, cz) == 54 && te && !strcmp(nbt_string(te, "LootTable", ""), "minecraft:chests/simple_dungeon")
          && nbt_get(te, "LootTableSeed"), "a chest with its loot table and seed (generateChest)");
    int q[6];
    CHECK(sscanf(lstruct(w, "slabs", NULL, NULL, NULL), "%d %d %d %d %d %d", &q[0], &q[1], &q[2], &q[3], &q[4], &q[5]) == 6,
          "the base's slab and wool: %s", g_reply);
    BState slab = world_get_state(w, q[0], q[1], q[2]), wool = world_get_state(w, q[3], q[4], q[5]);
    int sid = 0, smeta = block_state_to_legacy(slab, &sid), wid = 0, wmeta = block_state_to_legacy(wool, &wid);
    CHECK(sid == 44 && smeta == 8 && wid == 35 && wmeta == 14, "a block with properties and one by its metadata (%d:%d %d:%d)",
          sid, smeta, wid, wmeta);
    CHECK(!strcmp(lstruct(w, "inside", "0", "0", "0"), "false false"), "is_inside far away: %s", g_reply);
    {
        const Box *p = &g_pieces[0];
        char a[16], b[16], c[16];
        snprintf(a, sizeof a, "%d", p->b[0] + 1); snprintf(b, sizeof b, "%d", p->b[1] + 1); snprintf(c, sizeof c, "%d", p->b[2] + 1);
        CHECK(!strcmp(lstruct(w, "inside", a, b, c), "true true"), "is_inside / in_bounds in the base: %s", g_reply);
    }

    /* the replacements: the mod's carver ran on every chunk this world generated, villages are the mod's */
    int carved = atoi(lstruct(w, "carved", NULL, NULL, NULL)), marks = 0, n = 0;
    for (int i = -5; i <= 5; i++)
        for (int j = -5; j <= 5; j++, n++) marks += block_id(w, (sx + i) * 16 + 7, 1, (sz + j) * 16 + 7) == 20;
    CHECK(carved >= n && marks == n, "the replaced cave carver marked every chunk (%d of %d, %d calls)", marks, n, carved);
    CHECK(w->generator->java_map_gens == (1u << EVM_CAVE | 1u << EVM_RAVINE | 1u << EVM_VILLAGE),
          "InitMapGenEvent gave the generator the mod's caves, ravines and villages (%x)", w->generator->java_map_gens);
    Box vil[256];
    int nv = parse_boxes(lstruct(w, "villages", NULL, NULL, NULL), vil, 256, 6), gold = 0, gold_out = 0;
    for (int x = (sx - 4) * 16; x < (sx + 4) * 16; x++)
        for (int z = (sz - 4) * 16; z < (sz + 4) * 16; z++)
            for (int y = 60; y <= 90; y++) {
                if (block_id(w, x, y, z) != 41) continue;
                int in = 0;
                for (int i = 0; i < nv && !in; i++) in = in_box(&vil[i], x, y, z);
                if (in) gold++; else gold_out++;
            }
    CHECK(nv > 0 && gold > 0 && gold_out == 0, "the mod's villages built in populate (%d starts, %d blocks, %d astray)", nv, gold, gold_out);
    ox = oz = 0;
    commands_run_logic(w, NULL, 64.5, 70, 64.5, "locate Village", out, sizeof out);
    sscanf(lstruct(w, "nearest", "Village", "64", "64"), "%d %d", &px, &pz);
    snprintf(want, sizeof want, "\"Village\",\"%d\",\"%d\"", px, pz);
    CHECK(strstr(out, "commands.locate.success") && strstr(out, want), "/locate Village is the mod's getNearestStructurePos (%d %d): %s", px, pz, out);

    /* MapGenStructureData: DIM7/data/LsTower.dat (Forge's per-world storage) in vanilla's layout, read back as it was */
    snprintf(g_dump_b, sizeof g_dump_b, "%s", lstruct(w, "dump", NULL, NULL, NULL));
    uint64_t hb = hash_pieces(w);
    CHECK(strlen(g_dump_b) > 20, "the starts: %.200s", g_dump_b);
    /* MapGenStructure.structureMap is a fastutil Long2ObjectOpenHashMap(1024): 2048 slots, ChunkPos.asLong's key at
     * HashCommon.mix(key) & 2047 (the next free one up on a collision), values() from the top slot down - the order
     * generateStructure builds overlapping starts in and getStructureAt finds them in */
    {
        char keys[4096];
        snprintf(keys, sizeof keys, "%s", lstruct(w, "keys", NULL, NULL, NULL));
        int kx[256], kz[256], nk = 0, collide = 0, descending = 1;
        for (char *p = keys; *p && nk < 256;) {
            if (sscanf(p, "%d,%d", &kx[nk], &kz[nk]) == 2) nk++;
            char *semi = strchr(p, ';');
            if (!semi) break;
            p = semi + 1;
        }
        int slot[256];
        for (int i = 0; i < nk; i++) {
            uint64_t k = (uint64_t)(uint32_t)kx[i] | (uint64_t)(uint32_t)kz[i] << 32;
            uint64_t h = k * 0x9E3779B97F4A7C15ULL;
            h ^= h >> 32;
            slot[i] = (int)((h ^ (h >> 16)) & 2047);
            for (int j = 0; j < i; j++) collide |= slot[j] == slot[i];
            if (i && !(kx[i - 1] == 0 && kz[i - 1] == 0) && slot[i] > slot[i - 1]) descending = 0;
        }
        CHECK(nk >= 2 && (collide || descending), "the starts in structureMap.values()' order (%d of them, %s): %s",
              nk, collide ? "a collision" : "by slot", keys);
        GenStructOrder *o = gen_struct_order_new();
        gen_struct_order_put(o, 3, 4);
        gen_struct_order_put(o, 0, 0);   /* key 0: fastutil's null key, listed first */
        gen_struct_order_put(o, -1, 0);
        int xz[6], n = gen_struct_order_list(o, xz, 3);
        CHECK(n == 3 && xz[0] == 0 && xz[1] == 0, "chunk 0, 0 (key 0) first, as fastutil's iterator gives the null key");
        gen_struct_order_free(o);
    }
    world_save_all(w);
    char path[1200];
    snprintf(path, sizeof path, "%s/b/DIM7/data/LsTower.dat", g_dir);
    Nbt *root = nbt_load_gzip(path);
    Nbt *feat = root ? nbt_get(nbt_get(root, "data"), "Features") : NULL;
    char key[32];
    snprintf(key, sizeof key, "[%d,%d]", sx, sz);
    Nbt *s = feat ? nbt_get(feat, key) : NULL;
    Nbt *bb = s ? nbt_get(s, "BB") : NULL, *ch = s ? nbt_get(s, "Children") : NULL;
    CHECK(s && !strcmp(nbt_string(s, "id", ""), "LsTower") && nbt_int(s, "ChunkX", 0) == sx && nbt_int(s, "ChunkZ", 0) == sz
          && bb && bb->type == TAG_INT_ARRAY && bb->count == 6, "Features[\"[%d,%d]\"]: id, ChunkX, ChunkZ, BB", sx, sz);
    Nbt *c0 = ch && ch->type == TAG_LIST && ch->count >= 2 ? ch->children[0] : NULL;
    Nbt *o = c0 ? nbt_get(c0, "O") : NULL, *cbb = c0 ? nbt_get(c0, "BB") : NULL;
    CHECK(c0 && !strcmp(nbt_string(c0, "id", ""), "base") && o && o->type == TAG_INT && o->v.i >= 0 && o->v.i <= 3
          && nbt_int(c0, "GD", -1) == 0 && cbb && cbb->type == TAG_INT_ARRAY && cbb->count == 6
          && nbt_int(c0, "floors", 0) >= 1 && !strcmp(nbt_string(c0, "name", ""), "tower"),
          "Children: createStructureBaseNBT (id, BB, O, GD) and the piece's own data");
    char seen[32];
    snprintf(seen, sizeof seen, "%d,%d", sx, sz);
    CHECK(s && !strcmp(nbt_string(s, "seen", ""), seen), "the start's own data (writeToNBT)");
    nbt_free(root);
    snprintf(path, sizeof path, "%s/b/DIM7/data/Village.dat", g_dir);
    CHECK(file_exists(path), "the replaced villages of dimension 7 in that dimension's own data folder");
    snprintf(path, sizeof path, "%s/b/data/Village.dat", g_dir);
    CHECK(!file_exists(path), "and not in the overworld's");
    fire_world(MOD_EV_WORLD_UNLOAD, w);   /* the structure maps go */
    fire_world(MOD_EV_WORLD_LOAD, w);
    CHECK(!strcmp(lstruct(w, "dump", NULL, NULL, NULL), g_dump_b), "read back from the file as they were:\n%.300s\n%.300s", g_reply, g_dump_b);

    world_close(w);
    world_close(base);
    g_game.world = NULL;

    /* the same world again, its chunks generated the other way round: the same starts and the same blocks */
    World *base2, *w2 = open_dim("d", &base2);
    if (!w2) { CHECK(0, "a second world"); return; }
    load_around(w2, sx, sz, 2, 1);
    load_around(w2, sx, sz, 5, 1);
    World *base3, *w3;
    uint64_t h2 = hash_pieces(w2);
    CHECK(!strcmp(lstruct(w2, "dump", NULL, NULL, NULL), g_dump_b), "the same starts from a world explored the other way");
    world_close(w2);
    world_close(base2);
    w3 = open_dim("e", &base3);
    if (!w3) { CHECK(0, "a third world"); return; }
    load_around(w3, sx, sz, 5, 0);
    uint64_t h3 = hash_pieces(w3);
    CHECK(hb == h2 && h2 == h3, "and the same blocks in its pieces (%llx %llx %llx)", (unsigned long long)hb,
          (unsigned long long)h2, (unsigned long long)h3);
    world_close(w3);
    world_close(base3);
    g_game.world = NULL;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char path[1200], src[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(g_dir, sizeof g_dir, "%s/build/tmp/luastructtest", root);
    rm_tree(g_dir);
    snprintf(path, sizeof path, "%s/mods/lstruct", g_dir);
    snprintf(src, sizeof src, "%s/tests/luastruct/lstruct", root);
    copy_tree(src, path);

    CHECK(!g_gen_map_gens_hook && !g_gen_map_gen_carve_hook && !g_gen_map_gen_structure_hook && !g_cmd_locate_hook,
          "no hook before any mod");
    mods_init(g_dir);
    CHECK(mods_count() == 1, "the test mod did not load (its asserts are in tests/luastruct/lstruct/init.lua; see the log)");
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    commands_init();

    if (mods_count() == 1) {
        test_vanilla(root);
        test_structure();
        test_generator_order();
    }

    mods_shutdown();
    CHECK(!g_gen_map_gens_hook && !g_gen_map_gen_carve_hook && !g_gen_map_gen_structure_hook && !g_cmd_locate_hook,
          "mods_shutdown took the hooks out again");
    printf("test_luastruct: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
