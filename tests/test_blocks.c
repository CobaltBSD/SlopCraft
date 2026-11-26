/* test_blocks.c - headless parity checks for the block registry and the blocks_*.c family.
 *
 * Covers the invariants a save file depends on (getStateFromMeta / getMetaFromState round-trips for every
 * registered block) plus hand-checked behaviour ported from the decompiled 1.12.2 client.
 * World: flat_test, the generated superflat world declared in tests/testworlds.h, opened read-only - never
 * the user's saves. It is created on demand; tests/testworlds.sh makes the whole of build/testgame.
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_blocks.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_blocks.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_blocks.exe ..
 */
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/tile_tick.h"
#include "testworlds.h"
#include "../src/crafting.h"
#include "../src/ultrafps.h"
#include <time.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int  tile_comparator_output(World *w, int x, int y, int z);
int  tile_shulker_make_drop(World *w, int x, int y, int z, int block_id, ItemStack *out);

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-62s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

/* ------------------------------------------------------------------ meta round-trip */
/* Block.getStateFromMeta / getMetaFromState must round-trip for every metadata value the vanilla client can
 * write into a chunk, otherwise a world saved by us reloads as a different block state. Vanilla is exact for
 * every block whose meta space is fully used; blocks with unused meta bits (e.g. BlockDoublePlant's upper
 * half) normalise instead, which is listed below as an explicit exception. */
static void test_meta_roundtrip(void) {
    int bad = 0, checked = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        for (int meta = 0; meta < 16; meta++) {
            BState s = b->cls->state_from_meta(b, meta);
            if (BS_ID(s) != id) { printf("  %s meta %d -> wrong block id %d\n", b->name, meta, BS_ID(s)); bad++; continue; }
            if (BS_INDEX(s) >= b->state_count) { printf("  %s meta %d -> state index %d out of range %d\n",
                                                        b->name, meta, BS_INDEX(s), b->state_count); bad++; continue; }
            int back = b->cls->meta_from_state(b, s);
            if (back < 0 || back > 15) { printf("  %s meta %d -> getMetaFromState %d out of 0..15\n", b->name, meta, back); bad++; continue; }
            checked++;
            /* Metas that are not a distinct state normalise: re-encoding must be a fixed point. */
            BState s2 = b->cls->state_from_meta(b, back);
            if (s2 != s) { printf("  %s meta %d -> state -> meta %d -> different state\n", b->name, meta, back); bad++; }
        }
    }
    CHECK("getStateFromMeta/getMetaFromState is a fixed point for all blocks", bad == 0, "%d metas checked, %d bad", checked, bad);
}

/* Block.getStateFromMeta (block_state_from_meta) starts from getDefaultState(): a property that the metadata does not
 * encode (changing it leaves getMetaFromState unchanged) must be at its default value. The chunk table
 * (block_state_from_legacy = BLOCK_STATE_IDS.getByValue) is different on purpose: last put wins, so unstored
 * properties come back at their LAST allowed value - false for every boolean (PropertyBool iterates true, false),
 * east for a horizontal facing (Block.java:1183, ObjectIntIdentityMap.put, BlockStateContainer.setDataFromNBT). */
static void test_state_from_meta_defaults(void) {
    int bad = 0, checked = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        for (int meta = 0; meta < 16; meta++) {
            BState s = block_state_from_meta(id, meta);
            int m = b->cls->meta_from_state(b, s);
            for (int k = 0; k < b->prop_count; k++) {
                const Property *p = b->props[k];
                int stored = 0;
                for (int v = 0; v < p->count && !stored; v++)
                    if (b->cls->meta_from_state(b, bs_with(s, p, v)) != m) stored = 1;
                if (stored) continue;
                checked++;
                if (bs_get(s, p) != bs_get(b->default_state, p)) {
                    printf("  %s meta %d: unstored %s=%s, default %s\n", b->name, meta, p->name, bs_value_name(s, p),
                           bs_value_name(b->default_state, p));
                    bad++;
                }
            }
        }
    }
    CHECK("getStateFromMeta leaves unstored properties at their default", bad == 0, "%d checked, %d bad", checked, bad);
    /* PropertyBool's allowed values are ImmutableSet.of(true, false), so the last state put for a meta has every
     * unstored boolean false; unstored non-boolean properties keep their last value (door upper half: facing=east) */
    BState dirt = block_state_from_legacy(3, 0), fence = block_state_from_legacy(85, 0), door = block_state_from_legacy(64, 9);
    CHECK("chunk table keeps vanilla last-put states (dirt not snowy, fence unconnected, upper door closed)",
          bs_get(dirt, &PROP_SNOWY) == 0 && bs_get(fence, &PROP_NORTH) == 0 && bs_get(fence, &PROP_WEST) == 0 &&
          bs_get(door, &PROP_OPEN) == 0 && bs_get(door, &PROP_HINGE) == 1 && bs_get(door, &PROP_HFACING) == 3 &&
          block_state_from_meta(3, 0) == block_by_id(3)->default_state, "door upper open %d hinge %d facing %d",
          bs_get(door, &PROP_OPEN), bs_get(door, &PROP_HINGE), bs_get(door, &PROP_HFACING));
}

/* Every state reachable through getStateFromMeta must also survive bs_to_string / bs_parse, which is what
 * the debug screen and the blockstate model lookup use. */
static void test_state_strings(void) {
    int bad = 0, checked = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        for (int idx = 0; idx < b->state_count; idx++) {
            BState s = BS_MAKE(id, idx);
            char buf[512];
            if (!bs_to_string(s, buf, sizeof buf)) { printf("  %s idx %d: bs_to_string failed\n", b->name, idx); bad++; continue; }
            BState back = bs_parse(buf);
            checked++;
            if (back != s) { printf("  %s: \"%s\" parsed back to %08x (want %08x)\n", b->name, buf, back, s); bad++; }
        }
    }
    CHECK("bs_to_string/bs_parse round-trips every state", bad == 0, "%d states checked, %d bad", checked, bad);
}

/* Block.fullBlock / isOpaqueCube / isFullCube consistency: the cached BF_FULL_BLOCK flag is derived from the
 * default state's isOpaqueCube (Block.java:351) and is used by the lighting and the chunk mesher.
 * Leaves are the one vanilla exception: BlockLeaves.isOpaqueCube returns !leavesFancy, and the flag is latched
 * in the constructor while leavesFancy is still false, so leaves keep fullBlock == true in fancy graphics. */
static void test_full_block_flag(void) {
    int bad = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        if (b->id == 18 || b->id == 161) continue;   /* leaves, leaves2 */
        int want = b->cls->is_opaque_cube(b, b->default_state);
        int got = (b->flags & BF_FULL_BLOCK) != 0;
        if (want != got) { printf("  %s: fullBlock %d but isOpaqueCube(default) %d\n", b->name, got, want); bad++; }
    }
    CHECK("Block.fullBlock == isOpaqueCube(defaultState)", bad == 0, "%d mismatches", bad);
    const Block *leaves = block_by_id(18);
    CHECK("BlockLeaves keeps fullBlock latched true in fancy graphics", (leaves->flags & BF_FULL_BLOCK) != 0, "");
}

/* ------------------------------------------------------------------ world helpers */
static void set_block(World *w, int x, int y, int z, int id, int meta) {
    world_set_state(w, x, y, z, block_state_from_legacy(id, meta), 2);
}
static void clear_area(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++)
                if (!world_is_air(w, x, y, z)) world_set_air(w, x, y, z);
}
static Entity *spawn(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    if (!e) return NULL;
    entity_set_position(e, x, y, z);
    return world_add_entity(w, e);
}
static int powered_at(World *w, int x, int y, int z) {
    return bs_get(world_get_state(w, x, y, z), &PROP_POWERED) == 1;
}
/* Nudges the plate the way World.onEntityAdded would: onEntityCollidedWithBlock. */
static void bump_plate(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    b->cls->on_entity_collision(b, w, x, y, z, s, NULL);
}

/* BlockPressurePlate.Sensitivity: the stone plate is MOBS (EntityLivingBase, i.e. players AND mobs), the wooden
 * plate is EVERYTHING (any entity). Entity.doesEntityNotTriggerPressurePlate is true only for EntityBat, so a bat
 * sets off neither, while a dropped item sets off only the wooden one. */
static void test_pressure_plate_sensitivity(void) {
    enum { X = 40, Y = 5, Z = 40 };
    World *w = NULL;
    extern World *g_test_world;
    w = g_test_world;
    struct { const char *entity; int stone, wood; const char *why; } cases[] = {
        {"cow",     1, 1, "a mob is an EntityLivingBase"},
        {"bat",     0, 0, "a bat never triggers a plate"},
        {"item",    0, 1, "a dropped item is not living"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int wood = 0; wood < 2; wood++) {
            int x = X + (int)i * 4, z = Z + wood * 4;
            clear_area(w, x - 1, Y, z - 1, x + 1, Y + 2, z + 1);
            set_block(w, x, Y - 1, z, 1, 0);                                   /* stone base */
            set_block(w, x, Y, z, wood ? 72 : 70, 0);                          /* wooden / stone pressure plate */
            world_free_entities(w);
            Entity *e = spawn(w, cases[i].entity, x + 0.5, Y, z + 0.5);
            if (!e) { CHECK("pressure plate: entity spawn", 0, "%s", cases[i].entity); continue; }
            bump_plate(w, x, Y, z);
            int want = wood ? cases[i].wood : cases[i].stone;
            char label[96];
            snprintf(label, sizeof label, "%s plate + %s -> %s", wood ? "wooden" : "stone", cases[i].entity,
                     want ? "powered" : "unpowered");
            CHECK(label, powered_at(w, x, Y, z) == want, "%s", cases[i].why);
        }
    }
    world_free_entities(w);
}

/* ------------------------------------------------------------------ helpers for the tile / drop tests */
/* WorldServer.sendQueuedBlockEvents: block events (pistons, chests, shulker boxes, note blocks) are queued and run at
 * the end of the world tick, before the tile entities update. */
static void flush_events(World *w) { world_send_queued_block_events(w); }
static void tick_tiles(World *w, int n) {
    for (int i = 0; i < n; i++) {
        w->info.total_time++;
        w->info.world_time++;
        tile_entities_tick(w);
    }
}
static void kill_items(World *w) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM) e->isDead = 1;
    }
}
/* total count of live item entities of an item id (damage < 0 = any) */
static int count_items(World *w, int id, int damage) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_ITEM || e->isDead || e->item.id != id) continue;
        if (damage >= 0 && e->item.damage != damage) continue;
        n += e->item.count;
    }
    return n;
}
static void floor_at(World *w, int x0, int z0, int x1, int z1, int y) {
    for (int x = x0; x <= x1; x++)
        for (int z = z0; z <= z1; z++) set_block(w, x, y, z, 1, 0);
}

/* ------------------------------------------------------------------ dropBlockAsItemWithChance overrides */
/* Mining a crop / stem / nether wart / cocoa goes through Block.dropBlockAsItem, which must reach the overrides:
 *   BlockNetherWart: age 3 -> 2 + nextInt(3) warts (mean 3), younger -> 1
 *   BlockCocoa: age 2 -> 3 brown dye, else 1
 *   BlockCrops (wheat, age 7): 1 wheat + 3 draws of nextInt(14) <= 7 seeds (mean 3 * 8/14 = 1.714)
 *   BlockStem (age 7): 3 draws of nextInt(15) <= 7 seeds (mean 3 * 8/15 = 1.6)
 * The means are of unseeded draws, so the tolerance has to be statistically safe, not just usually met: with 400
 * trials 0.15 was 3.5 standard deviations (the stem's per-trial sd is sqrt(3 * 8/15 * 7/15) = 0.86), and one run
 * in a few hundred failed. 2000 trials make it 7.8 sd for the widest case (odds below 1e-14); the exact cases
 * (tolerance 0) need only a few. */
static void test_plant_drops(World *w) {
    enum { X = 60, Y = 5, Z = 40, TRIALS = 2000, EXACT_TRIALS = 50 };
    clear_area(w, X - 1, Y - 1, Z - 1, X + 1, Y + 1, Z + 1);
    struct { const char *what; int soil, id, meta, item, dmg; double mean, tol; int lo, hi; } cases[] = {
        {"nether wart age 3 -> 2..4 warts, mean 3", 88, 115, 3, 372, -1, 3.0, 0.15, 2, 4},
        {"nether wart age 0 -> exactly 1 wart", 88, 115, 0, 372, -1, 1.0, 0.0, 1, 1},
        {"cocoa age 2 -> 3 brown dye", 1, 127, 8, 351, 3, 3.0, 0.0, 3, 3},
        {"cocoa age 0 -> 1 brown dye", 1, 127, 0, 351, 3, 1.0, 0.0, 1, 1},
        {"wheat age 7 -> 1 wheat", 60, 59, 7, 296, -1, 1.0, 0.0, 1, 1},
        {"wheat age 7 -> seeds mean 1.714", 60, 59, 7, 295, -1, 3.0 * 8.0 / 14.0, 0.15, 0, 3},
        {"wheat age 0 -> 1 seed, no wheat", 60, 59, 0, 295, -1, 1.0, 0.0, 1, 1},
        {"pumpkin stem age 7 -> seeds mean 1.6", 60, 104, 7, 361, -1, 3.0 * 8.0 / 15.0, 0.15, 0, 3},
        {"carrots age 7 -> 1 + seeds (carrots) mean 2.714", 60, 141, 7, 391, -1, 1.0 + 3.0 * 8.0 / 14.0, 0.15, 1, 4},
    };
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        set_block(w, X, Y - 1, Z, cases[c].soil, 0);
        set_block(w, X, Y, Z, cases[c].id, cases[c].meta);
        BState s = world_get_state(w, X, Y, Z);
        const Block *b = bs_block(s);
        int total = 0, lo = 1 << 30, hi = -1;
        int trials = cases[c].tol > 0.0 ? TRIALS : EXACT_TRIALS;
        for (int t = 0; t < trials; t++) {
            kill_items(w);
            block_drop_as_item(b, w, X, Y, Z, s, 0);
            int n = count_items(w, cases[c].item, cases[c].dmg);
            total += n;
            if (n < lo) lo = n;
            if (n > hi) hi = n;
        }
        double mean = (double)total / trials;
        CHECK(cases[c].what, fabs(mean - cases[c].mean) <= cases[c].tol + 1e-9 && lo >= cases[c].lo && hi <= cases[c].hi,
              "mean %.3f range %d..%d", mean, lo, hi);
    }
    kill_items(w);
    /* Block.spawnAsEntity honours the doTileDrops game rule */
    set_block(w, X, Y, Z, 4, 0);
    gamerule_set(w, "doTileDrops", "false");
    block_drop_as_item(block_by_id(4), w, X, Y, Z, world_get_state(w, X, Y, Z), 0);
    int off = count_items(w, 4, -1);
    gamerule_set(w, "doTileDrops", "true");
    block_drop_as_item(block_by_id(4), w, X, Y, Z, world_get_state(w, X, Y, Z), 0);
    int on = count_items(w, 4, -1);
    CHECK("doTileDrops false -> no block drops; true -> cobblestone", off == 0 && on == 1, "%d %d", off, on);
    kill_items(w);
    world_set_air(w, X, Y, Z);

    /* Block.dropXpOnBlockBreak from BlockOre / BlockRedstoneOre / BlockMobSpawner.dropBlockAsItemWithChance */
    struct { const char *what; int id, lo, hi; } xp[] = {
        {"diamond ore drops 3..7 XP", 56, 3, 7}, {"coal ore drops 0..2 XP", 16, 0, 2},
        {"redstone ore drops 1..5 XP", 73, 1, 5}, {"mob spawner drops 15..43 XP", 52, 15, 43},
    };
    for (size_t c = 0; c < sizeof xp / sizeof xp[0]; c++) {
        int lo = 1 << 30, hi = -1;
        for (int t = 0; t < 60; t++) {
            for (int i = 0; i < world_entity_count(w); i++)
                if (world_entity_at(w, i)->kind == ENT_XP_ORB) world_entity_at(w, i)->isDead = 1;
            set_block(w, X, Y, Z, xp[c].id, 0);
            block_drop_as_item(block_by_id(xp[c].id), w, X, Y, Z, world_get_state(w, X, Y, Z), 0);
            int v = 0;
            for (int i = 0; i < world_entity_count(w); i++) {
                Entity *e = world_entity_at(w, i);
                if (e->kind == ENT_XP_ORB && !e->isDead) v += entity_get_int(e, "xp_orb.value", 0);
            }
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        CHECK(xp[c].what, lo >= xp[c].lo && hi <= xp[c].hi && hi > lo, "range %d..%d", lo, hi);
    }
    for (int i = 0; i < world_entity_count(w); i++)
        if (world_entity_at(w, i)->kind == ENT_XP_ORB) world_entity_at(w, i)->isDead = 1;
    kill_items(w);

    /* BlockSilverfish.dropBlockAsItemWithChance releases a silverfish instead of dropping anything */
    set_block(w, X, Y, Z, 97, 0);
    block_drop_as_item(block_by_id(97), w, X, Y, Z, world_get_state(w, X, Y, Z), 0);
    int fish = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && entity_is_type(e, "silverfish")) { fish++; e->isDead = 1; }
    }
    CHECK("infested stone releases one silverfish, no item", fish == 1 && count_items(w, 1, -1) == 0 && count_items(w, 4, -1) == 0,
          "silverfish %d", fish);
    world_set_air(w, X, Y, Z);
}

/* ------------------------------------------------------------------ parity fixes (skull owner, portal, liquids,
 * grass bone meal, weather, explosion drops) */
int  block_end_portal_try_create(World *w, int x, int y, int z);   /* block_patterns.c */
int  block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand);
void world_random_ticks(World *w, int pcx, int pcz, int radius);
void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
static int block_state_meta(BState s) { int id; return block_state_to_legacy(s, &id); }

/* BlockSkull.breakBlock writes a COPY of the profile (NBTUtil.writeGameProfile) into the drop's SkullOwner: the tile
 * entity is freed right after, so sharing its Owner compound handed freed memory to the item. */
static void test_skull_owner_drop(World *w) {
    enum { X = 20, Y = 5, Z = 70 };
    kill_items(w);
    set_block(w, X, Y - 1, Z, 1, 0);
    set_block(w, X, Y, Z, 144, 1);   /* floor skull, nodrop false */
    Nbt *t = tile_get_or_create(w, X, Y, Z);
    nbt_set_int(t, TAG_BYTE, "SkullType", 3);
    Nbt *owner = nbt_new(TAG_COMPOUND, "Owner");
    nbt_set_string(owner, "Name", "Notch");
    nbt_set_string(owner, "Id", "069a79f4-44e9-4726-a5be-fca90e38aaf5");
    nbt_add(t, owner);
    world_set_air(w, X, Y, Z);
    for (int i = 0; i < 64; i++) {   /* churn the heap: freed memory would be reused here */
        Nbt *junk = nbt_new(TAG_COMPOUND, "junkjunkjunk");
        nbt_set_string(junk, "Name", "XXXXXXXXXXXXXXXXXXXX");
        nbt_free(junk);
    }
    const char *name = "", *id = "";
    int heads = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_ITEM || e->isDead || e->item.id != 397 || e->item.damage != 3) continue;
        heads += e->item.count;
        const Nbt *so = e->item.tag ? nbt_get(e->item.tag, "SkullOwner") : NULL;
        if (so && so->type == TAG_COMPOUND) { name = nbt_string(so, "Name", ""); id = nbt_string(so, "Id", ""); }
    }
    CHECK("player head drop keeps its own SkullOwner copy", heads == 1 && !strcmp(name, "Notch") &&
          !strcmp(id, "069a79f4-44e9-4726-a5be-fca90e38aaf5") && tile_get(w, X, Y, Z) == NULL, "heads %d name '%s'", heads, name);
    kill_items(w);
}

/* BlockEndPortalFrame.getOrCreatePortalShape: frames on the north row face south, on the south row north, on the
 * west column east and on the east column west (all facing the 3x3 centre); ItemEnderEye fills the centre. A ring
 * whose frames face outwards does not match. Frame meta = horizontal index (S0 W1 N2 E3) | 4 for the eye. */
static int build_portal_ring(World *w, int cx, int y, int cz, int inward, int skip) {
    const int s = inward ? 0 : 2, n = inward ? 2 : 0, e = inward ? 3 : 1, wst = inward ? 1 : 3;
    int k = 0;
    for (int i = -1; i <= 1; i++) {
        int metas[4] = {s, n, e, wst};
        int pos[4][2] = {{cx + i, cz - 2}, {cx + i, cz + 2}, {cx - 2, cz + i}, {cx + 2, cz + i}};
        for (int j = 0; j < 4; j++, k++) set_block(w, pos[j][0], y, pos[j][1], 120, metas[j] | (k == skip ? 0 : 4));
    }
    return k;
}
static int portal_count(World *w, int cx, int y, int cz) {
    int n = 0;
    for (int x = cx - 1; x <= cx + 1; x++)
        for (int z = cz - 1; z <= cz + 1; z++) n += BS_ID(world_get_state(w, x, y, z)) == 119;
    return n;
}
static void test_end_portal_ring(World *w) {
    enum { CX = 30, Y = 5, CZ = 72 };
    clear_area(w, CX - 3, Y, CZ - 3, CX + 3, Y, CZ + 3);
    build_portal_ring(w, CX, Y, CZ, 1, 0);   /* the first frame (north row, x-1) still lacks its eye */
    int before = block_end_portal_try_create(w, CX - 1, Y, CZ - 2);
    set_block(w, CX - 1, Y, CZ - 2, 120, 0 | 4);
    int lit = block_end_portal_try_create(w, CX - 1, Y, CZ - 2);
    CHECK("End portal ring facing inwards lights (3x3 portal)", !before && lit && portal_count(w, CX, Y, CZ) == 9,
          "before %d lit %d portals %d", before, lit, portal_count(w, CX, Y, CZ));
    clear_area(w, CX - 3, Y, CZ - 3, CX + 3, Y, CZ + 3);
    build_portal_ring(w, CX, Y, CZ, 0, -1);
    int out = block_end_portal_try_create(w, CX + 2, Y, CZ);
    CHECK("End portal ring facing outwards does not light", !out && portal_count(w, CX, Y, CZ) == 0, "lit %d", out);
    clear_area(w, CX - 3, Y, CZ - 3, CX + 3, Y, CZ + 3);
}

/* Material.WATER / LAVA are MaterialLiquid, which keeps Material.blocksLight() == true: neither is translucent.
 * Water has setLightOpacity(3), so it does not use neighbour brightness; lava keeps opacity 0 and does. */
static void test_liquid_light_flags(void) {
    int ok = 1;
    for (int id = 8; id <= 11; id++) {
        const Block *b = block_by_id(id);
        int water = id <= 9;
        int unb = b->cls->use_neighbor_brightness(b, b->default_state);
        if ((b->flags & BF_TRANSLUCENT) || b->light_opacity != (water ? 3 : 0) || unb != !water) {
            printf("  %s: translucent %d opacity %d useNeighborBrightness %d\n", b->name, (b->flags & BF_TRANSLUCENT) != 0,
                   b->light_opacity, unb);
            ok = 0;
        }
    }
    CHECK("water/lava: blocksLight, opacity 3/0, useNeighborBrightness false/true", ok && MAT_WATER.blocks_light && MAT_LAVA.blocks_light, "");
}

/* BlockGrass.grow via ItemDye.applyBonemeal: canGrow is always true (the item is used up), the first 16 walks have
 * no steps and plant at the block above, so it gets tall grass or a flower; further plants only on top of grass. */
static void test_grass_bonemeal(World *w) {
    enum { X = 40, Y = 5, Z = 72 };
    clear_area(w, X - 8, Y, Z - 8, X + 8, Y + 2, Z + 8);
    for (int x = X - 8; x <= X + 8; x++)
        for (int z = Z - 8; z <= Z + 8; z++) set_block(w, x, Y - 1, z, 2, 0);
    int used = block_try_bonemeal(w, X, Y - 1, Z, &w->rand);
    int id = BS_ID(world_get_state(w, X, Y, Z)), plants = 0, bad = 0;
    for (int x = X - 8; x <= X + 8; x++)
        for (int z = Z - 8; z <= Z + 8; z++)
            for (int y = Y - 1; y <= Y + 1; y++) {
                int b = BS_ID(world_get_state(w, x, y, z));
                if (b != 31 && b != 37 && b != 38) continue;
                plants++;
                if (y != Y || BS_ID(world_get_state(w, x, y - 1, z)) != 2) bad++;
                if (b == 31 && block_state_meta(world_get_state(w, x, y, z)) != 1) bad++;
            }
    CHECK("bone meal on grass is used and plants grass/flowers on grass", used == 1 && (id == 31 || id == 37 || id == 38) &&
          plants > 1 && bad == 0, "used %d above %d plants %d bad %d", used, id, plants, bad);
    set_block(w, X, Y, Z, 1, 0);
    CHECK("bone meal on covered grass is still used (canGrow true)", block_try_bonemeal(w, X, Y - 1, Z, &w->rand) == 1, "");
    clear_area(w, X - 8, Y, Z - 8, X + 8, Y + 2, Z + 8);
}

/* WorldServer.updateBlocks "iceandsnow": 1 in 16 per chunk and tick, one LCG column; still water with a non-water
 * side freezes in cold biomes (with or without rain), snow layers form on top in cold biomes while raining, and a
 * cauldron under open sky fills 1 time in 20 where it can rain. */
static void set_chunk_biome(World *w, int cx, int cz, int biome) {
    Chunk *c = world_get_chunk(w, cx, cz);
    memset(c->biomes, biome, sizeof c->biomes);
}
static int count_in_chunk(World *w, int cx, int cz, int y, int id) {
    int n = 0;
    for (int x = cx * 16; x < cx * 16 + 16; x++)
        for (int z = cz * 16; z < cz * 16 + 16; z++) n += BS_ID(world_get_state(w, x, y, z)) == id;
    return n;
}
static void test_weather_blocks(World *w) {
    enum { Y = 100, CZ = 5 };   /* generated chunks: build high above the terrain, away from cave lava light */
    float rain = w->rain_strength, thunder = w->thunder_strength;
    /* chunk (1,5): ice plains, a sheet of still water; chunk (2,5): ice plains, stone; chunk (3,5): plains with
     * cauldrons; chunk (4,5): desert with cauldrons (rain disabled) */
    int biomes[4] = {12, 12, 1, 2};
    for (int k = 0; k < 4; k++) {
        int cx = 1 + k;
        set_chunk_biome(w, cx, CZ, biomes[k]);
        clear_area(w, cx * 16, Y, CZ * 16, cx * 16 + 15, Y + 3, CZ * 16 + 15);
        for (int x = cx * 16; x < cx * 16 + 16; x++)
            for (int z = CZ * 16; z < CZ * 16 + 16; z++) {
                set_block(w, x, Y - 1, z, 1, 0);
                if (k == 0) set_block(w, x, Y, z, 9, 0);
                if (k >= 2) set_block(w, x, Y, z, 118, 0);
            }
    }
    w->rain_strength = 0.0f;
    w->thunder_strength = 0.0f;
    for (int i = 0; i < 1600; i++) world_random_ticks(w, 1, CZ, 0);
    int ice_dry = count_in_chunk(w, 1, CZ, Y, 79);
    for (int i = 0; i < 1600; i++) world_random_ticks(w, 2, CZ, 0);
    int snow_dry = count_in_chunk(w, 2, CZ, Y, 78);
    w->rain_strength = 1.0f;
    for (int i = 0; i < 3200; i++) {
        world_random_ticks(w, 2, CZ, 0);
        world_random_ticks(w, 3, CZ, 0);
        world_random_ticks(w, 4, CZ, 0);
    }
    int snow = count_in_chunk(w, 2, CZ, Y, 78), filled = 0, filled_desert = 0;
    for (int x = 48; x < 64; x++)
        for (int z = CZ * 16; z < CZ * 16 + 16; z++) filled += block_state_meta(world_get_state(w, x, Y, z));
    for (int x = 64; x < 80; x++)
        for (int z = CZ * 16; z < CZ * 16 + 16; z++) filled_desert += block_state_meta(world_get_state(w, x, Y, z));
    /* only water with a non-water side freezes: every ice block is on the chunk's rim or next to earlier ice */
    int inner_ice = 0;
    for (int x = 17; x < 31; x++)
        for (int z = CZ * 16 + 1; z < CZ * 16 + 15; z++)
            if (BS_ID(world_get_state(w, x, Y, z)) == 79 && BS_ID(world_get_state(w, x - 1, Y, z)) != 79 &&
                BS_ID(world_get_state(w, x + 1, Y, z)) != 79 && BS_ID(world_get_state(w, x, Y, z - 1)) != 79 &&
                BS_ID(world_get_state(w, x, Y, z + 1)) != 79)
                inner_ice++;
    CHECK("cold biome: water freezes from the edges without rain", ice_dry > 0 && inner_ice == 0 && ice_dry <= 100,
          "ice %d, enclosed %d", ice_dry, inner_ice);
    CHECK("cold biome: snow layers only while raining", snow_dry == 0 && snow > 20, "dry %d rain %d", snow_dry, snow);
    CHECK("rain fills cauldrons (1 in 20 per hit), not in a desert", filled > 0 && filled < 40 && filled_desert == 0,
          "levels %d desert %d", filled, filled_desert);
    w->rain_strength = rain;
    w->thunder_strength = thunder;
    for (int k = 0; k < 4; k++) {
        int cx = 1 + k;
        clear_area(w, cx * 16, Y, CZ * 16, cx * 16 + 15, Y + 3, CZ * 16 + 15);
        set_chunk_biome(w, cx, CZ, 1);
    }
}

/* Explosion.doExplosionB -> Block.dropBlockAsItemWithChance(1 / size, 0) of each block's own class: ripe wheat adds
 * its seed rolls (which ignore the 1/4 chance) and diamond ore drops experience (both need the per-block path). */
static void test_explosion_drops(World *w) {
    enum { X = 50, Y = 5, Z = 72 };
    int seeds = 0, wheat = 0, xp = 0;
    for (int t = 0; t < 40; t++) {
        kill_items(w);
        clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 2, Z + 3);
        set_block(w, X, Y - 1, Z, 60, 7);
        set_block(w, X, Y, Z, 59, 7);
        set_block(w, X + 1, Y, Z, 56, 0);
        world_new_explosion(w, NULL, X + 0.5, Y + 0.5, Z + 0.5, 4.0f, 0, 1);
        seeds += count_items(w, 295, -1);
        wheat += count_items(w, 296, -1);
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_XP_ORB && !e->isDead) { xp += entity_get_int(e, "xp_orb.value", 0); e->isDead = 1; }
        }
    }
    CHECK("explosion drops go through the block's dropBlockAsItemWithChance", wheat > 0 && seeds > 0 && xp > 0,
          "wheat %d seeds %d ore xp %d", wheat, seeds, xp);
    kill_items(w);
    clear_area(w, X - 3, Y - 1, Z - 3, X + 3, Y + 2, Z + 3);
    for (int x = X - 3; x <= X + 3; x++)
        for (int z = Z - 3; z <= Z + 3; z++) set_block(w, x, Y - 1, z, 2, 0);
}

/* A Forge mod's own Explosion object (explosion.c, the forge stubs sweep): doExplosionA's rays list the blocks,
 * doExplosionB breaks only those still in the list - a cleared list breaks nothing, as under Forge */
int  explosion_affected_blocks(World *w, Entity *exploder, double x, double y, double z, float size, int **xyz);
void explosion_destroy(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int damages_terrain,
                       int particles, const int *xyz, int n);
static void test_explosion_halves(World *w) {
    enum { X = 50, Y = 5, Z = 72 };
    kill_items(w);
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 2, Z + 3);
    set_block(w, X + 1, Y, Z, 1, 0);
    int *xyz = NULL;
    int n = explosion_affected_blocks(w, NULL, X + 0.5, Y + 0.5, Z + 0.5, 3.0f, &xyz), listed = 0;
    for (int i = 0; i < n; i++) listed += xyz[i * 3] == X + 1 && xyz[i * 3 + 1] == Y && xyz[i * 3 + 2] == Z;
    explosion_destroy(w, NULL, X + 0.5, Y + 0.5, Z + 0.5, 3.0f, 0, 1, 0, NULL, 0);
    int kept = BS_ID(world_get_state(w, X + 1, Y, Z)) == 1;
    explosion_destroy(w, NULL, X + 0.5, Y + 0.5, Z + 0.5, 3.0f, 0, 1, 0, xyz, n);
    int broken = BS_ID(world_get_state(w, X + 1, Y, Z)) == 0;
    free(xyz);
    CHECK("a mod's Explosion: A lists, a cleared B keeps, a full B breaks", n > 0 && listed == 1 && kept && broken,
          "n %d listed %d kept %d broken %d", n, listed, kept, broken);
    kill_items(w);
    clear_area(w, X - 3, Y - 1, Z - 3, X + 3, Y + 2, Z + 3);
    for (int x = X - 3; x <= X + 3; x++)
        for (int z = Z - 3; z <= Z + 3; z++) set_block(w, x, Y - 1, z, 2, 0);
}

/* [simperf] Explosion.doExplosionA's affectedBlockPositions - which blocks, and in which order (java.util.HashSet
 * iteration, which the drops and world.rand follow) - for a fixed world.rand and a fixed field of blocks, against
 * what the engine gave before its "already in the set" test became a hash lookup: the count and an FNV-1a hash of
 * the positions in order. The set itself has no position twice, and its order runs by HashSet bucket. world.rand is
 * put back afterwards, so the checks after this one see the stream they always saw. */
static void test_explosion_set(World *w) {
    enum { X = 40, Y = 30, Z = 40 };
    JRandom saved = w->rand;
    clear_area(w, X - 12, Y - 12, Z - 12, X + 12, Y + 12, Z + 12);
    uint32_t lcg = 777;
    for (int x = X - 12; x <= X + 12; x++)
        for (int y = Y - 12; y <= Y + 12; y++)
            for (int z = Z - 12; z <= Z + 12; z++) {
                lcg = lcg * 1103515245u + 12345u;
                int r = (int)((lcg >> 8) % 16);
                if (r < 3) set_block(w, x, y, z, r == 0 ? 1 : r == 1 ? 3 : 49, 0);   /* stone, dirt, obsidian in air */
            }
    static const struct { float size; double dx, dy, dz; int n; uint64_t hash; } CASES[] = {
        {4.0f, 0.5, 0.5, 0.5, 631, 0x6d9f627855b0ed31ULL}, {6.0f, 0.3, 0.7, 0.1, 1368, 0xe310a3faad085726ULL},
        {2.0f, 0.5, 0.0, 0.5, 152, 0x0aeff1a4af99e563ULL},   /* the baseline's */
    };
    for (int c = 0; c < (int)(sizeof CASES / sizeof CASES[0]); c++) {
        jr_seed(&w->rand, 4242 + c);
        int *xyz = NULL;
        int n = explosion_affected_blocks(w, NULL, X + CASES[c].dx, Y + CASES[c].dy, Z + CASES[c].dz, CASES[c].size, &xyz);
        uint64_t h = 1469598103934665603ULL;
        int dups = 0, order = 1, prev = -1;
        int table = 16;
        while (n > table * 3 / 4) table *= 2;
        for (int i = 0; i < n; i++) {
            for (int k = 0; k < 3; k++) {
                uint32_t v = (uint32_t)xyz[i * 3 + k];
                for (int b = 0; b < 4; b++) { h ^= (v >> (8 * b)) & 0xFF; h *= 1099511628211ULL; }
            }
            for (int j = i + 1; j < n; j++)
                dups += xyz[i * 3] == xyz[j * 3] && xyz[i * 3 + 1] == xyz[j * 3 + 1] && xyz[i * 3 + 2] == xyz[j * 3 + 2];
            int32_t hh = (int32_t)(((uint32_t)xyz[i * 3 + 1] + (uint32_t)xyz[i * 3 + 2] * 31u) * 31u + (uint32_t)xyz[i * 3]);
            int bucket = (hh ^ (int32_t)((uint32_t)hh >> 16)) & (table - 1);
            if (bucket < prev) order = 0;
            prev = bucket;
        }
        free(xyz);
        CHECK("explosion: affected blocks as before (count, positions, HashSet order)", n == CASES[c].n && h == CASES[c].hash &&
              !dups && order, "size %.0f: n %d hash %016llx dups %d bucket order %d", CASES[c].size, n, (unsigned long long)h, dups, order);
    }
    clear_area(w, X - 12, Y - 12, Z - 12, X + 12, Y + 12, Z + 12);
    w->rand = saved;
}

/* ------------------------------------------------------------------ tile NBT that must survive a save */
static void test_note_and_comparator_nbt(World *w) {
    enum { X = 70, Y = 5, Z = 40 };
    clear_area(w, X - 2, Y - 1, Z - 2, X + 2, Y + 1, Z + 2);
    floor_at(w, X - 2, Z - 2, X + 2, Z + 2, Y - 1);
    /* TileEntityNote: right-click = changePitch (+1 mod 25), stored as byte "note" */
    set_block(w, X, Y, Z, 25, 0);
    const Block *nb = block_by_id(25);
    for (int i = 0; i < 3; i++) nb->cls->on_activated(nb, w, X, Y, Z, world_get_state(w, X, Y, Z), NULL, 0, FACE_UP, 0, 0, 0);
    Nbt *t = tile_get(w, X, Y, Z);
    CHECK("note block: 3 clicks -> NBT note = 3", t && nbt_int(t, "note", -1) == 3, "note %d", t ? (int)nbt_int(t, "note", -1) : -9);
    nbt_set_int(t, TAG_BYTE, "note", 24);
    nb->cls->on_activated(nb, w, X, Y, Z, world_get_state(w, X, Y, Z), NULL, 0, FACE_UP, 0, 0, 0);
    CHECK("note block: pitch 24 wraps to 0", nbt_int(tile_get(w, X, Y, Z), "note", -1) == 0, "");
    set_block(w, X + 1, Y, Z, 152, 0);   /* redstone block: previousRedstoneState -> NBT "powered" */
    world_set_state(w, X + 1, Y, Z, block_by_id(152)->default_state, SET_DEFAULT);
    nb->cls->neighbor_changed(nb, world_get_state(w, X, Y, Z), w, X, Y, Z, block_by_id(152), X + 1, Y, Z);
    CHECK("note block: powered neighbour -> NBT powered = 1", nbt_int(tile_get(w, X, Y, Z), "powered", -1) == 1, "");
    world_set_air(w, X + 1, Y, Z);
    world_set_air(w, X, Y, Z);
    CHECK("note block: tile entity removed with the block", tile_get(w, X, Y, Z) == NULL, "");

    /* Container.calcRedstone over a double chest (InventoryLargeChest, 54 slots): one full half -> 27/54 -> 8 */
    set_block(w, X, Y, Z, 54, 2);
    set_block(w, X + 1, Y, Z, 54, 2);
    ItemStack full[27];
    for (int i = 0; i < 27; i++) full[i] = stack_make(1, 64, 0);
    tile_items_save(w, tile_get_or_create(w, X, Y, Z), full, 27);
    for (int i = 0; i < 27; i++) stack_free(&full[i]);
    tile_get_or_create(w, X + 1, Y, Z);
    int sig = tile_comparator_output(w, X, Y, Z), sig2 = tile_comparator_output(w, X + 1, Y, Z);
    CHECK("double chest: one full half reads 8 from either half", sig == 8 && sig2 == 8, "got %d / %d", sig, sig2);
    world_set_air(w, X + 1, Y, Z);
    sig = tile_comparator_output(w, X, Y, Z);
    CHECK("single full chest reads 15", sig == 15, "got %d", sig);

    /* TileEntityComparator.outputSignal: comparator facing north reads the chest at z-1, NBT int "OutputSignal" */
    set_block(w, X, Y, Z + 1, 149, 2);   /* horizontal index 2 = north */
    const Block *cb = block_by_id(149);
    JRandom r;
    jr_seed(&r, 1);
    cb->cls->update_tick(cb, w, X, Y, Z + 1, world_get_state(w, X, Y, Z + 1), &r);
    Nbt *ct = tile_get(w, X, Y, Z + 1);
    CHECK("comparator: output signal stored as NBT OutputSignal", ct && nbt_int(ct, "OutputSignal", -1) == 15,
          "OutputSignal %d", ct ? (int)nbt_int(ct, "OutputSignal", -1) : -9);
    clear_area(w, X - 2, Y, Z - 2, X + 2, Y + 1, Z + 2);
}

/* ------------------------------------------------------------------ TileEntityPiston */
static void test_piston(World *w) {
    enum { X = 80, Y = 5, Z = 40 };
    clear_area(w, X - 2, Y, Z - 2, X + 6, Y + 2, Z + 2);
    floor_at(w, X - 2, Z - 2, X + 6, Z + 2, Y - 1);
    set_block(w, X, Y, Z, 33, 5);        /* piston facing east */
    set_block(w, X + 1, Y, Z, 1, 0);     /* stone in front */
    Entity *cow = spawn(w, "cow", X + 2.5, Y, Z + 0.5);
    double cow_x0 = cow ? cow->posX : 0.0;
    world_set_state(w, X - 1, Y, Z, block_by_id(152)->default_state, SET_DEFAULT);   /* power it */
    int queued = BS_ID(world_get_state(w, X + 1, Y, Z)) == 1 && bs_get(world_get_state(w, X, Y, Z), &PROP_EXTENDED) == 0;
    CHECK("piston extend: event 0 is queued, nothing moves before the end of the world tick", queued, "");
    flush_events(w);
    int head0 = BS_ID(world_get_state(w, X + 1, Y, Z)), moved0 = BS_ID(world_get_state(w, X + 2, Y, Z));
    CHECK("piston extend: head and pushed block become piston_extension", head0 == 36 && moved0 == 36, "%d %d", head0, moved0);
    Nbt *t = tile_get(w, X + 2, Y, Z);
    CHECK("piston extend: moving block carries TileEntityPiston NBT", t && nbt_int(t, "blockId", -1) == 1 &&
          nbt_int(t, "extending", -1) == 1 && nbt_int(t, "facing", -1) == 5 && nbt_int(t, "source", -1) == 0, "");
    tick_tiles(w, 2);
    CHECK("piston extend: still moving after 2 tile ticks", BS_ID(world_get_state(w, X + 2, Y, Z)) == 36, "");
    tick_tiles(w, 1);
    int head = BS_ID(world_get_state(w, X + 1, Y, Z)), stone = BS_ID(world_get_state(w, X + 2, Y, Z));
    CHECK("piston extend: placed on the 3rd tile tick (head + stone)", head == 34 && stone == 1, "%d %d", head, stone);
    CHECK("piston extend: moving tiles removed", tile_get(w, X + 2, Y, Z) == NULL && tile_get(w, X + 1, Y, Z) == NULL, "");
    if (cow) CHECK("piston extend: cow in front pushed about one block east", cow->posX - cow_x0 > 0.9 && cow->posX - cow_x0 < 1.1,
                   "moved %.3f", cow->posX - cow_x0);
    if (cow) cow->isDead = 1;

    /* a pulse that starts and ends inside one tick: event 0 finds the piston unpowered when it runs and is dropped */
    clear_area(w, X - 2, Y, Z - 2, X + 6, Y + 2, Z + 2);
    flush_events(w);                     /* the retract event the clearing queued (the old piston lost its power) */
    set_block(w, X, Y, Z, 33, 5);
    set_block(w, X + 1, Y, Z, 1, 0);
    world_set_state(w, X - 1, Y, Z, block_by_id(152)->default_state, SET_DEFAULT);
    world_set_air(w, X - 1, Y, Z);
    flush_events(w);
    tick_tiles(w, 3);
    CHECK("piston: a 0-tick pulse inside one world tick does not move it", BS_ID(world_get_state(w, X, Y, Z)) == 33 &&
          bs_get(world_get_state(w, X, Y, Z), &PROP_EXTENDED) == 0 && BS_ID(world_get_state(w, X + 1, Y, Z)) == 1, "");

    /* sticky piston, 1-tick pulse: the block still sliding out is dropped in place, not pulled back */
    clear_area(w, X - 2, Y, Z - 2, X + 6, Y + 2, Z + 2);
    set_block(w, X, Y, Z, 29, 5);
    set_block(w, X + 1, Y, Z, 1, 0);
    world_set_state(w, X - 1, Y, Z, block_by_id(152)->default_state, SET_DEFAULT);
    flush_events(w);
    tick_tiles(w, 1);
    world_set_air(w, X - 1, Y, Z);        /* retract on the next tick, before the extension finished */
    flush_events(w);
    tick_tiles(w, 3);
    int base = BS_ID(world_get_state(w, X, Y, Z)), ext = bs_get(world_get_state(w, X, Y, Z), &PROP_EXTENDED);
    int mid = BS_ID(world_get_state(w, X + 1, Y, Z)), far = BS_ID(world_get_state(w, X + 2, Y, Z));
    CHECK("sticky piston short pulse: block dropped one ahead, piston retracted", base == 29 && ext == 0 && mid == 0 && far == 1,
          "base %d ext %d mid %d far %d", base, ext, mid, far);
    clear_area(w, X - 2, Y, Z - 2, X + 6, Y + 2, Z + 2);
}

/* ------------------------------------------------------------------ numPlayersUsing / shulker animation */
static void test_container_use(World *w) {
    enum { X = 90, Y = 5, Z = 40 };
    clear_area(w, X - 2, Y, Z - 2, X + 2, Y + 2, Z + 2);
    floor_at(w, X - 2, Z - 2, X + 2, Z + 2, Y - 1);
    set_block(w, X, Y, Z, 146, 2);   /* trapped chest */
    const Block *tb = block_by_id(146);
    tile_container_use(w, X, Y, Z, 1, NULL);
    int p1 = tb->cls->weak_power(tb, world_get_state(w, X, Y, Z), w, X, Y, Z, FACE_NORTH);
    int s1 = tb->cls->strong_power(tb, world_get_state(w, X, Y, Z), w, X, Y, Z, FACE_UP);
    tile_container_use(w, X, Y, Z, 1, NULL);
    int p2 = tb->cls->weak_power(tb, world_get_state(w, X, Y, Z), w, X, Y, Z, FACE_NORTH);
    tile_container_use(w, X, Y, Z, -1, NULL);
    tile_container_use(w, X, Y, Z, -1, NULL);
    int p0 = tb->cls->weak_power(tb, world_get_state(w, X, Y, Z), w, X, Y, Z, FACE_NORTH);
    CHECK("trapped chest: power = numPlayersUsing (1, 2, back to 0), strong only upward", p1 == 1 && s1 == 1 && p2 == 2 && p0 == 0,
          "%d %d %d %d", p1, s1, p2, p0);
    world_set_air(w, X, Y, Z);

    set_block(w, X, Y, Z, 219, 1);   /* white shulker box facing up */
    const Block *sb = block_by_id(219);
    tile_container_use(w, X, Y, Z, 1, NULL);
    int st_queued = tile_shulker_animation_status(w, X, Y, Z);
    flush_events(w);
    int st_open = tile_shulker_animation_status(w, X, Y, Z);
    tick_tiles(w, 5);
    float mid = tile_shulker_progress(w, X, Y, Z, 1.0f);
    tick_tiles(w, 5);
    int st_opened = tile_shulker_animation_status(w, X, Y, Z);
    AABB bb = sb->cls->bounding_box(sb, world_get_state(w, X, Y, Z), w, X, Y, Z);
    CHECK("shulker box: opening -> 0.5 after 5 ticks -> opened after 10, lid box 1.5 high",
          st_queued == 0 && st_open == 1 && fabs(mid - 0.5f) < 1e-4 && st_opened == 2 && fabs(bb.maxY - 1.5) < 1e-6,
          "status %d, progress %.3f, status %d, maxY %.3f", st_open, mid, st_opened, bb.maxY);
    tile_container_use(w, X, Y, Z, -1, NULL);
    flush_events(w);
    tick_tiles(w, 10);
    CHECK("shulker box: closes again", tile_shulker_animation_status(w, X, Y, Z) == 0 &&
          tile_shulker_progress(w, X, Y, Z, 1.0f) == 0.0f, "");
    ItemStack drop;
    int r = tile_shulker_make_drop(w, X, Y, Z, 219, &drop);
    Nbt *bet = r > 0 && drop.tag ? nbt_get(drop.tag, "BlockEntityTag") : NULL;
    CHECK("shulker box: empty box broken in survival drops with BlockEntityTag {}", r == 1 && bet && bet->count == 0, "r %d", r);
    if (r > 0) stack_free(&drop);
    world_set_air(w, X, Y, Z);
}

/* ------------------------------------------------------------------ LootTable / Lock */
static void test_loot_and_lock(World *w, Player *p) {
    enum { X = 100, Y = 5, Z = 40 };
    clear_area(w, X - 2, Y, Z - 2, X + 2, Y + 2, Z + 2);
    floor_at(w, X - 2, Z - 2, X + 2, Z + 2, Y - 1);
    set_block(w, X, Y, Z, 54, 2);
    Nbt *t = tile_get_or_create(w, X, Y, Z);
    nbt_set_string(t, "LootTable", "minecraft:chests/simple_dungeon");
    nbt_set_int(t, TAG_LONG, "LootTableSeed", 12345);
    int sig = tile_comparator_output(w, X, Y, Z);   /* a comparator read rolls the table too */
    t = tile_get(w, X, Y, Z);
    Nbt *items = t ? nbt_get(t, "Items") : NULL;
    CHECK("loot chest: first read rolls LootTable into Items and drops the tags",
          t && !nbt_get(t, "LootTable") && !nbt_get(t, "LootTableSeed") && items && items->count > 0 && sig > 0,
          "items %d, signal %d", items ? items->count : -1, sig);

    nbt_set_string(t, "Lock", "secret");
    stack_free(&p->main[p->current_item]);
    p->main[p->current_item] = stack_make(1, 1, 0);
    int denied = tile_try_open(w, X, Y, Z, &p->e);
    ItemStack *h = &p->main[p->current_item];
    h->tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *disp = nbt_add(h->tag, nbt_new(TAG_COMPOUND, "display"));
    nbt_set_string(disp, "Name", "secret");
    int allowed = tile_try_open(w, X, Y, Z, &p->e);
    CHECK("locked chest: refused without the key, opens with an item named like the Lock", denied == 0 && allowed == 1,
          "%d %d", denied, allowed);
    stack_free(&p->main[p->current_item]);
    world_set_air(w, X, Y, Z);
}

/* ------------------------------------------------------------------ BlockDoublePlant.onBlockHarvested + shears */
static void test_double_plant_shears(World *w, Player *p) {
    enum { X = 110, Y = 5, Z = 40 };
    clear_area(w, X - 1, Y, Z - 1, X + 1, Y + 2, Z + 1);
    set_block(w, X, Y - 1, Z, 2, 0);      /* grass */
    set_block(w, X, Y, Z, 175, 2);        /* double tallgrass, lower */
    set_block(w, X, Y + 1, Z, 175, 8);    /* upper */
    stack_free(&p->main[p->current_item]);
    p->main[p->current_item] = stack_make(359, 1, 0);   /* shears */
    kill_items(w);
    const Block *b = block_by_id(175);
    b->cls->on_harvested(b, w, X, Y + 1, Z, world_get_state(w, X, Y + 1, Z), &p->e);
    int grass = count_items(w, 31, 1);
    CHECK("double tallgrass: shearing the upper half drops 2 tall grass, lower half gone",
          grass == 2 && BS_ID(world_get_state(w, X, Y, Z)) == 0, "tall grass %d, lower %d", grass, BS_ID(world_get_state(w, X, Y, Z)));
    stack_free(&p->main[p->current_item]);
    kill_items(w);
    clear_area(w, X - 1, Y, Z - 1, X + 1, Y + 2, Z + 1);

    /* BlockBed.harvestBlock: the head drops a bed of the TileEntityBed colour even though world code removes the
     * tile before the drop (player.c: onBlockHarvested, setBlockState(air), harvestBlock) */
    set_block(w, X, Y - 1, Z, 1, 0); set_block(w, X, Y - 1, Z + 1, 1, 0);
    set_block(w, X, Y, Z, 26, 0);        /* foot, facing south */
    set_block(w, X, Y, Z + 1, 26, 8);    /* head */
    nbt_set_int(tile_get_or_create(w, X, Y, Z + 1), TAG_INT, "color", 11);   /* blue */
    const Block *bed = block_by_id(26);
    BState head = world_get_state(w, X, Y, Z + 1);
    bed->cls->on_harvested(bed, w, X, Y, Z + 1, head, &p->e);
    world_set_air(w, X, Y, Z + 1);
    block_drop_as_item(bed, w, X, Y, Z + 1, head, 0);
    int blue = count_items(w, 355, 11), red = count_items(w, 355, 14);
    CHECK("bed: breaking the head drops a bed of the tile colour", blue == 1 && red == 0, "blue %d red %d", blue, red);
    kill_items(w);
    clear_area(w, X - 1, Y - 1, Z - 1, X + 1, Y + 2, Z + 2);
}

/* ------------------------------------------------------------------ BlockCommandBlock / TileEntityCommandBlock */
extern int (*g_command_block_hook)(World *w, int x, int y, int z, const char *command, char *out, int out_len);
static char g_cmd_log[256];
static int stub_command(World *w, int x, int y, int z, const char *command, char *out, int out_len) {
    (void)w; (void)x; (void)y; (void)z;
    size_t n = strlen(g_cmd_log);
    snprintf(g_cmd_log + n, sizeof g_cmd_log - n, "%s;", command);
    snprintf(out, (size_t)out_len, "{\"text\":\"ran %s\"}", command);
    return strcmp(command, "fail") ? 1 : 0;
}
static void test_command_blocks(World *w) {
    enum { X = 120, Y = 5, Z = 40 };
    clear_area(w, X - 2, Y, Z - 2, X + 5, Y + 2, Z + 2);
    floor_at(w, X - 2, Z - 2, X + 5, Z + 2, Y - 1);
    g_command_block_hook = stub_command;
    g_cmd_log[0] = 0;
    /* impulse block facing east (meta 5), then an always-active chain block and a conditional chain block */
    set_block(w, X, Y, Z, 137, 5);
    nbt_set_string(tile_get_or_create(w, X, Y, Z), "Command", "first");
    set_block(w, X + 1, Y, Z, 211, 5);
    Nbt *c1 = tile_get_or_create(w, X + 1, Y, Z);
    nbt_set_string(c1, "Command", "fail");
    nbt_set_int(c1, TAG_BYTE, "auto", 1);
    set_block(w, X + 2, Y, Z, 211, 5 | 8);   /* conditional: runs only if the block behind succeeded */
    Nbt *c2 = tile_get_or_create(w, X + 2, Y, Z);
    nbt_set_string(c2, "Command", "never");
    nbt_set_int(c2, TAG_BYTE, "auto", 1);
    const Block *cb = block_by_id(137);
    world_set_state(w, X, Y + 1, Z, block_by_id(152)->default_state, SET_DEFAULT);   /* power from above */
    cb->cls->neighbor_changed(cb, world_get_state(w, X, Y, Z), w, X, Y, Z, block_by_id(152), X, Y + 1, Z);
    Nbt *t = tile_get(w, X, Y, Z);
    int powered = t && nbt_int(t, "powered", 0), met = t && nbt_int(t, "conditionMet", 0);
    JRandom r;
    jr_seed(&r, 1);
    w->info.total_time++;
    cb->cls->update_tick(cb, w, X, Y, Z, world_get_state(w, X, Y, Z), &r);
    CHECK("command block: powered -> runs, then the chain; conditional link skipped after a failure",
          powered && met && !strcmp(g_cmd_log, "first;fail;"), "log \"%s\"", g_cmd_log);
    int succ = (int)nbt_int(tile_get(w, X, Y, Z), "SuccessCount", -1);
    int cmp = cb->cls->comparator_output(cb, world_get_state(w, X, Y, Z), w, X, Y, Z);
    CHECK("command block: SuccessCount + LastOutput stored, comparator reads SuccessCount",
          succ == 1 && cmp == 1 && !strcmp(nbt_string(tile_get(w, X, Y, Z), "LastOutput", ""), "{\"text\":\"ran first\"}") &&
          nbt_int(tile_get(w, X + 2, Y, Z), "SuccessCount", -1) == 0, "success %d comparator %d", succ, cmp);
    g_cmd_log[0] = 0;
    cb->cls->update_tick(cb, w, X, Y, Z, world_get_state(w, X, Y, Z), &r);
    CHECK("command block: at most one trigger per game tick (LastExecution)", g_cmd_log[0] == 0, "log \"%s\"", g_cmd_log);
    g_command_block_hook = NULL;
    clear_area(w, X - 2, Y, Z - 2, X + 5, Y + 2, Z + 2);
}

/* ------------------------------------------------------------------ tile entity items, harvesting, ticks, adventure */
int  tile_entity_apply_item(World *w, int x, int y, int z, Entity *player, const ItemStack *st, int extra);
ItemStack tile_banner_item(World *w, int x, int y, int z);
Nbt *tile_skull_owner(World *w, int x, int y, int z);
Nbt *tile_client_nbt(World *w, int x, int y, int z);
void tile_prepare_save(Nbt *list);
void tile_drop_inventory(World *w, int x, int y, int z);

static int count_named(World *w, int id, const char *name) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_ITEM || e->isDead || e->item.id != id) continue;
        const Nbt *d = e->item.tag ? nbt_get(e->item.tag, "display") : NULL;
        if (!strcmp(d ? nbt_string(d, "Name", "") : "", name)) n += e->item.count;
    }
    return n;
}
static const Nbt *sub_tag(const Nbt *t, const char *a, const char *b) {
    const Nbt *x = t ? nbt_get(t, a) : NULL;
    return x && b ? nbt_get(x, b) : x;
}

/* BlockCauldron with a full inventory: the bucket of water that does not fit is EntityPlayer.dropItem(stack, false) -
 * an item entity of it - and the stack the player holds stays (it used to be thrown instead, the new one leaked) */
static void test_cauldron_full_inventory(World *w, Player *p) {
    enum { X = 130, Y = 5, Z = 40 };
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 3, Z + 3);
    floor_at(w, X - 3, Z - 3, X + 3, Z + 3, Y - 1);
    kill_items(w);
    p->game_type = 0; p->is_creative = 0; p->allow_edit = 1;
    entity_set_position(&p->e, X + 1.5, Y, Z + 0.5);
    for (int i = 0; i < 36; i++) { stack_free(&p->main[i]); p->main[i] = stack_make(1, 64, 0); }
    stack_free(&p->main[p->current_item]);
    p->main[p->current_item] = stack_make(325, 16, 0);             /* empty buckets */
    set_block(w, X, Y, Z, 118, 3);                                    /* a full cauldron */
    Vec3d hit = {0.5, 1.0, 0.5};
    player_use_item_on_block(p, X, Y, Z, FACE_UP, hit, 0);
    int dropped = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead && e->item.id == 326 && e->item.count == 1) dropped++;
    }
    const ItemStack *held = &p->main[p->current_item];
    int level = block_state_meta(world_get_state(w, X, Y, Z));
    CHECK("cauldron, full inventory: the water bucket is dropped, the buckets stay held", dropped == 1 &&
          held->id == 325 && held->count == 15 && level == 0, "dropped %d held %d x%d level %d", dropped, held->id, held->count, level);
    for (int i = 0; i < 36; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    kill_items(w);
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 3, Z + 3);
}

static void test_tile_items(World *w, Player *p) {
    enum { X = 120, Y = 5, Z = 40 };
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 3, Z + 3);
    floor_at(w, X - 3, Z - 3, X + 3, Z + 3, Y - 1);
    kill_items(w);
    p->game_type = 0; p->is_creative = 0; p->allow_edit = 1;

    /* ItemBanner.onItemUse -> TileEntityBanner.setItemValues: metadata base, BlockEntityTag.Patterns only, name */
    set_block(w, X, Y, Z, 176, 0);
    ItemStack bi = stack_make(425, 1, 1);
    bi.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *bet = nbt_add(bi.tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
    nbt_set_int(bet, TAG_INT, "Base", 7);
    Nbt *pats = nbt_add(bet, nbt_new(TAG_LIST, "Patterns"));
    Nbt *pc = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(pc, "Pattern", "bs");
    nbt_set_int(pc, TAG_INT, "Color", 4);
    nbt_add(pats, pc);
    nbt_set_string(nbt_add(bi.tag, nbt_new(TAG_COMPOUND, "display")), "Name", "Flag");
    tile_entity_apply_item(w, X, Y, Z, &p->e, &bi, 0);
    stack_free(&bi);
    Nbt *t = tile_get(w, X, Y, Z);
    CHECK("banner placed: Base from the metadata, Patterns copied, CustomName", t && nbt_int(t, "Base", -1) == 1 &&
          sub_tag(t, "Patterns", NULL) && sub_tag(t, "Patterns", NULL)->count == 1 && !strcmp(nbt_string(t, "CustomName", ""), "Flag"),
          "Base %d", t ? (int)nbt_int(t, "Base", -1) : -9);
    ItemStack it = tile_banner_item(w, X, Y, Z);
    CHECK("TileEntityBanner.getItem keeps the patterns and the custom name", it.id == 425 && it.damage == 1 &&
          sub_tag(it.tag, "BlockEntityTag", "Patterns") && !strcmp(nbt_string(sub_tag(it.tag, "display", NULL), "Name", ""), "Flag"), "");
    stack_free(&it);
    const Block *bb = block_by_id(176);
    Nbt *ptag = bb->cls->pick_tag(bb, w, X, Y, Z, world_get_state(w, X, Y, Z));
    CHECK("banner pick block: getItem's patterns and name", ptag && sub_tag(ptag, "BlockEntityTag", "Patterns") &&
          !strcmp(nbt_string(sub_tag(ptag, "display", NULL), "Name", ""), "Flag"), "");
    nbt_free(ptag);
    float ex0 = p->food.exhaustion;
    player_destroy_block(p, X, Y, Z);
    CHECK("banner broken by hand: named patterned banner, no exhaustion (BlockBanner.harvestBlock)",
          count_named(w, 425, "Flag") == 1 && p->food.exhaustion == ex0, "named %d exhaustion %.4f -> %.4f",
          count_named(w, 425, "Flag"), ex0, p->food.exhaustion);
    kill_items(w);

    /* BlockContainer.harvestBlock: a named chest drops a renamed chest item (its contents spill from breakBlock) */
    set_block(w, X, Y, Z, 54, 2);
    t = tile_get_or_create(w, X, Y, Z);
    nbt_set_string(t, "CustomName", "Box");
    ItemStack slots[27];
    memset(slots, 0, sizeof slots);
    slots[0] = stack_make(1, 3, 0);
    tile_items_save(w, t, slots, 27);
    stack_free(&slots[0]);
    ex0 = p->food.exhaustion;
    player_destroy_block(p, X, Y, Z);
    CHECK("named chest: drops a chest named Box plus its contents, with exhaustion", count_named(w, 54, "Box") == 1 &&
          count_items(w, 1, -1) == 3 && fabsf(p->food.exhaustion - ex0 - 0.005f) < 1e-6f, "named %d stone %d",
          count_named(w, 54, "Box"), count_items(w, 1, -1));
    kill_items(w);

    /* BlockBed.harvestBlock: the head with its tile entity spawns the coloured bed without exhaustion */
    set_block(w, X, Y, Z, 26, 0);
    set_block(w, X, Y, Z + 1, 26, 8);
    nbt_set_int(tile_get_or_create(w, X, Y, Z + 1), TAG_INT, "color", 5);
    ex0 = p->food.exhaustion;
    player_destroy_block(p, X, Y, Z + 1);
    CHECK("bed head broken by hand: a bed of the tile colour, no exhaustion", count_items(w, 355, 5) == 1 &&
          count_items(w, 355, -1) == 1 && p->food.exhaustion == ex0, "lime %d all %d", count_items(w, 355, 5), count_items(w, 355, -1));
    kill_items(w);
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 3, Z + 3);

    /* TileEntityBeacon.writeToNBT writes no CustomName; TileEntitySkull writes Owner from its GameProfile */
    Nbt *list = nbt_new(TAG_LIST, "TileEntities");
    Nbt *beacon = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(beacon, "id", "minecraft:beacon");
    nbt_set_string(beacon, "CustomName", "Light");
    nbt_add(list, beacon);
    Nbt *sk = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(sk, "id", "minecraft:skull");
    nbt_set_int(sk, TAG_BYTE, "SkullType", 3);
    nbt_set_string(sk, "ExtraType", "Herobrine");
    nbt_add(list, sk);
    Nbt *sk0 = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(sk0, "id", "minecraft:skull");
    nbt_set_int(sk0, TAG_BYTE, "SkullType", 0);
    nbt_set_string(nbt_add(sk0, nbt_new(TAG_COMPOUND, "Owner")), "Name", "Steve");
    nbt_add(list, sk0);
    tile_prepare_save(list);
    CHECK("chunk save: beacon CustomName dropped, legacy ExtraType -> Owner, Owner only on player heads",
          !nbt_get(list->children[0], "CustomName") && !nbt_get(list->children[1], "ExtraType") &&
          !strcmp(nbt_string(sub_tag(list->children[1], "Owner", NULL), "Name", ""), "Herobrine") && !nbt_get(list->children[2], "Owner"), "");
    nbt_free(list);

    /* ItemSkull.onItemUse: SkullOwner handling */
    set_block(w, X, Y - 1, Z, 1, 0);
    set_block(w, X, Y, Z, 144, 1);
    ItemStack si = stack_make(397, 1, 3);
    si.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(si.tag, "SkullOwner", "Steve");
    tile_entity_apply_item(w, X, Y, Z, &p->e, &si, 4);
    Nbt *own = tile_skull_owner(w, X, Y, Z);
    CHECK("player head with a SkullOwner name: Owner {Name} only, type 3, Rot", own && own->count == 1 &&
          !strcmp(nbt_string(own, "Name", ""), "Steve") && nbt_int(tile_get(w, X, Y, Z), "SkullType", -1) == 3 &&
          nbt_int(tile_get(w, X, Y, Z), "Rot", -1) == 4, "");
    nbt_free(own);
    nbt_set_string(si.tag, "SkullOwner", "   ");
    tile_entity_apply_item(w, X, Y, Z, &p->e, &si, 0);
    CHECK("player head with a blank SkullOwner: no profile", tile_skull_owner(w, X, Y, Z) == NULL && !nbt_get(tile_get(w, X, Y, Z), "Owner"), "");
    Nbt *so = nbt_add(si.tag, nbt_new(TAG_COMPOUND, "SkullOwner"));
    nbt_set_string(so, "Name", "Alex");
    nbt_set_string(so, "Id", "069A79F4-44E9-4726-A5BE-FCA90E38AAF5");
    nbt_set_int(so, TAG_INT, "Junk", 1);
    Nbt *props = nbt_add(so, nbt_new(TAG_COMPOUND, "Properties"));
    Nbt *tex = nbt_add(props, nbt_new(TAG_LIST, "textures"));
    Nbt *tv = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(tv, "Value", "abc");
    nbt_add(tex, tv);
    tile_entity_apply_item(w, X, Y, Z, &p->e, &si, 0);
    own = tile_skull_owner(w, X, Y, Z);
    CHECK("SkullOwner compound read and rewritten as a GameProfile (Id lower case, unknown keys dropped)", own &&
          !strcmp(nbt_string(own, "Id", ""), "069a79f4-44e9-4726-a5be-fca90e38aaf5") && !nbt_get(own, "Junk") &&
          !strcmp(nbt_string(own, "Name", ""), "Alex") &&
          !strcmp(nbt_string(sub_tag(own, "Properties", "textures") ? sub_tag(own, "Properties", "textures")->children[0] : NULL, "Value", ""), "abc"),
          "Id %s", own ? nbt_string(own, "Id", "") : "-");
    nbt_free(own);
    Nbt *cl = tile_client_nbt(w, X, Y, Z);
    CHECK("Ctrl+pick of a player head sees the normalised Owner", cl && sub_tag(cl, "Owner", NULL) && !sub_tag(cl, "Owner", "Junk"), "");
    nbt_free(cl);
    stack_free(&si);
    si = stack_make(397, 1, 2);                        /* a zombie head never takes a profile */
    si.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(nbt_add(si.tag, nbt_new(TAG_COMPOUND, "SkullOwner")), "Name", "Steve");
    tile_entity_apply_item(w, X, Y, Z, &p->e, &si, 0);
    CHECK("SkullOwner on a zombie head is ignored (setType)", nbt_int(tile_get(w, X, Y, Z), "SkullType", -1) == 2 &&
          !nbt_get(tile_get(w, X, Y, Z), "Owner"), "");
    stack_free(&si);
    world_set_air(w, X, Y, Z);
    kill_items(w);

    /* Ctrl+pick: the client's chest tile entity only ever received id and position */
    set_block(w, X, Y, Z, 54, 2);
    t = tile_get_or_create(w, X, Y, Z);
    nbt_set_string(t, "CustomName", "Box");
    slots[0] = stack_make(1, 3, 0);
    tile_items_save(w, t, slots, 27);
    stack_free(&slots[0]);
    cl = tile_client_nbt(w, X, Y, Z);
    const Nbt *items = cl ? nbt_get(cl, "Items") : NULL;
    CHECK("Ctrl+pick of a chest: the client tile writes Lock \"\" and an empty Items list only", cl && items && items->count == 0 &&
          nbt_get(cl, "Lock") && !nbt_get(cl, "CustomName") && nbt_int(cl, "x", 0) == X, "");
    nbt_free(cl);
    tile_drop_inventory(w, X, Y, Z);
    world_set_air(w, X, Y, Z);
    kill_items(w);

    /* TileEntityStructure: a new tile entity is written with the constructor defaults */
    set_block(w, X, Y, Z, 255, 0);
    t = tile_get_or_create(w, X, Y, Z);
    CHECK("new structure block tile: posY 1, ignoreEntities, mode DATA, integrity 1", t && nbt_int(t, "posY", -1) == 1 &&
          nbt_int(t, "ignoreEntities", 0) == 1 && !strcmp(nbt_string(t, "mode", ""), "DATA") && nbt_double(t, "integrity", 0) == 1.0, "");
    world_set_air(w, X, Y, Z);

    /* BlockCactus.getSelectedBoundingBox: the outline is CACTUS_AABB, the ray-trace box the full cube */
    const Block *cac = block_by_id(81);
    AABB sel = cac->cls->selected_box(cac, cac->default_state, w, X, Y, Z), ray = cac->cls->bounding_box(cac, cac->default_state, w, X, Y, Z);
    CHECK("cactus outline 1/16 inset, bounding box full", sel.minX == 0.0625 && sel.maxX == 0.9375 && sel.maxY == 1.0 && sel.minZ == 0.0625 &&
          ray.minX == 0.0 && ray.maxX == 1.0, "");

    /* WorldServer.updateBlockTick: needs only the block's own chunk; equal entries (Block.isEqualTo) are not added
     * twice; isBlockTickPending is false outside tickUpdates */
    int cx = 1;
    while (cx < 64 && world_is_chunk_loaded(w, cx + 1, 1)) cx++;
    int ex = cx * 16 + 15, ez = 16 + 8, saved = w->tick_count;
    world_schedule_update(w, ex, Y, ez, block_by_id(93), 2, 0);
    int edge = w->tick_count - saved;
    world_schedule_update(w, ex, Y, ez, block_by_id(94), 2, 0);
    int assoc = w->tick_count - saved;
    world_schedule_update(w, ex + 1, Y, ez, block_by_id(93), 2, 0);
    int unloaded = w->tick_count - saved;
    CHECK("scheduled tick next to an unloaded chunk kept; powered/unpowered repeater equal; none in an unloaded chunk",
          edge == 1 && assoc == 1 && unloaded == 1 && world_is_update_scheduled(w, ex, Y, ez, block_by_id(94)) &&
          !world_is_block_tick_pending(w, ex, Y, ez, block_by_id(93)), "edge %d assoc %d unloaded %d", edge, assoc, unloaded);
    world_truncate_scheduled_ticks(w, saved);

    /* EntityPlayer.canPlayerEdit in adventure mode: CanPlaceOn names the block the item is placed against */
    set_block(w, X, Y - 1, Z, 1, 0);
    set_block(w, X + 1, Y - 1, Z, 3, 0);
    p->game_type = 2; p->allow_edit = 0;
    stack_free(&p->main[p->current_item]);
    p->main[p->current_item] = stack_make(4, 4, 0);
    Nbt *cpo = nbt_add(p->main[p->current_item].tag = nbt_new(TAG_COMPOUND, "tag"), nbt_new(TAG_LIST, "CanPlaceOn"));
    nbt_set_string(cpo, NULL, "minecraft:stone");
    Vec3d hit = {0.5, 1.0, 0.5};
    player_use_item_on_block(p, X, Y - 1, Z, FACE_UP, hit, 0);
    int on_stone = BS_ID(world_get_state(w, X, Y, Z));
    player_use_item_on_block(p, X + 1, Y - 1, Z, FACE_UP, hit, 0);
    int on_dirt = BS_ID(world_get_state(w, X + 1, Y, Z));
    CHECK("adventure: cobblestone with CanPlaceOn stone places on stone, not on dirt", on_stone == 4 && on_dirt == 0,
          "on stone %d on dirt %d", on_stone, on_dirt);
    p->game_type = 0; p->allow_edit = 1;
    stack_free(&p->main[p->current_item]);
    clear_area(w, X - 3, Y, Z - 3, X + 3, Y + 3, Z + 3);
    floor_at(w, X - 3, Z - 3, X + 3, Z + 3, Y - 1);
}

/* ------------------------------------------------------------------ parity sweep (blocks): command block logic,
 * detector rails, pistons and spectators, spawner class counts, BlockEntityTag rules, golems, dispenser behaviours,
 * end gateways */
void block_dispense(World *w, int x, int y, int z, int dropper);                 /* dispense.c */
int  end_gateway_teleport_entity(World *w, int x, int y, int z, Entity *e);     /* end_gateway.c */
ItemStack *minecart_inventory(Entity *e, int *count);                           /* mobs_misc.c */

static int stub_quiet(World *w, int x, int y, int z, const char *command, char *out, int out_len) {
    (void)w; (void)x; (void)y; (void)z; (void)command;
    if (out_len > 0) out[0] = 0;   /* a command that says nothing */
    return 1;
}

static void test_parity_sweep_blocks(World *w, Player *p) {
    /* CommandBlockBaseLogic.trigger */
    enum { CX = 20, CY = 5, CZ = 60 };
    clear_area(w, CX - 1, CY, CZ - 1, CX + 1, CY + 2, CZ + 1);
    set_block(w, CX, CY, CZ, 137, 5);
    const Block *cb = block_by_id(137);
    Nbt *t = tile_get_or_create(w, CX, CY, CZ);
    nbt_set_string(t, "Command", "SEARGE");
    nbt_set_int(t, TAG_BYTE, "TrackOutput", 0);
    nbt_set_int(t, TAG_BYTE, "conditionMet", 1);
    JRandom r;
    jr_seed(&r, 7);
    w->info.total_time += 10;
    cb->cls->update_tick(cb, w, CX, CY, CZ, world_get_state(w, CX, CY, CZ), &r);
    t = tile_get(w, CX, CY, CZ);
    CHECK("command block: Searge -> SuccessCount 1, no LastOutput without TrackOutput, no LastExecution",
          nbt_int(t, "SuccessCount", -1) == 1 && !nbt_get(t, "LastOutput") && !nbt_get(t, "LastExecution"), "-");
    g_command_block_hook = stub_quiet;
    nbt_set_string(t, "Command", "say");
    nbt_set_int(t, TAG_BYTE, "TrackOutput", 1);
    nbt_set_string(t, "LastOutput", "{\"text\":\"old\"}");
    nbt_set_int(t, TAG_BYTE, "UpdateLastExecution", 0);
    w->info.total_time++;
    cb->cls->update_tick(cb, w, CX, CY, CZ, world_get_state(w, CX, CY, CZ), &r);
    t = tile_get(w, CX, CY, CZ);
    CHECK("command block: a silent run clears LastOutput; UpdateLastExecution 0 writes no LastExecution",
          !nbt_get(t, "LastOutput") && !nbt_get(t, "LastExecution") && nbt_int(t, "SuccessCount", -1) == 1, "-");
    g_command_block_hook = NULL;
    clear_area(w, CX - 1, CY, CZ - 1, CX + 1, CY + 2, CZ + 1);

    /* BlockRailDetector: only minecarts power it; a chest minecart drives the comparator */
    enum { RX = 26, RY = 5, RZ = 60 };
    clear_area(w, RX - 1, RY, RZ - 1, RX + 1, RY + 2, RZ + 1);
    floor_at(w, RX - 1, RZ - 1, RX + 1, RZ + 1, RY - 1);
    set_block(w, RX, RY, RZ, 28, 0);
    const Block *det = block_by_id(28);
    Entity *cow = spawn(w, "cow", RX + 0.5, RY, RZ + 0.5);
    det->cls->on_entity_collision(det, w, RX, RY, RZ, world_get_state(w, RX, RY, RZ), cow);
    int by_cow = powered_at(w, RX, RY, RZ);
    if (cow) cow->isDead = 1;
    world_remove_dead_entities(w);
    Entity *cart = spawn(w, "chest_minecart", RX + 0.5, RY + 0.0625, RZ + 0.5);
    int n = 0;
    ItemStack *ci = cart ? minecart_inventory(cart, &n) : NULL;
    if (ci) for (int i = 0; i < 27; i++) { stack_free(&ci[i]); ci[i] = stack_make(1, 64, 0); }
    det->cls->on_entity_collision(det, w, RX, RY, RZ, world_get_state(w, RX, RY, RZ), cart);
    int by_cart = powered_at(w, RX, RY, RZ);
    int cmp = det->cls->comparator_output(det, world_get_state(w, RX, RY, RZ), w, RX, RY, RZ);
    CHECK("detector rail: a cow does not power it, a minecart does", !by_cow && by_cart, "cow %d cart %d", by_cow, by_cart);
    CHECK("detector rail: comparator reads a full chest minecart as 15", cmp == 15, "%d", cmp);
    if (cart) cart->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, RX - 1, RY, RZ - 1, RX + 1, RY + 2, RZ + 1);

    /* findMinecarts is World.getEntitiesWithinAABB: chunk by chunk, each chunk's sections bottom up, each section in
     * filing order - the comparator reads list.get(0), here the cart standing in the section below though it was
     * spawned second */
    enum { QX = 26, QY = 16, QZ = 66 };
    clear_area(w, QX - 1, QY - 1, QZ - 1, QX + 1, QY + 2, QZ + 1);
    set_block(w, QX, QY - 1, QZ, 1, 0);
    set_block(w, QX, QY, QZ, 28, 0);
    Entity *upper = spawn(w, "chest_minecart", QX + 0.5, QY + 0.0625, QZ + 0.5);
    Entity *lower = spawn(w, "chest_minecart", QX + 0.5, QY - 0.0625, QZ + 0.5);
    ItemStack *ui = upper ? minecart_inventory(upper, &n) : NULL;
    if (ui) for (int i = 0; i < 27; i++) { stack_free(&ui[i]); ui[i] = stack_make(1, 64, 0); }
    ItemStack *li = lower ? minecart_inventory(lower, &n) : NULL;
    if (li) { stack_free(&li[0]); li[0] = stack_make(1, 1, 0); }
    det->cls->on_entity_collision(det, w, QX, QY, QZ, world_get_state(w, QX, QY, QZ), upper);
    int qcmp = det->cls->comparator_output(det, world_get_state(w, QX, QY, QZ), w, QX, QY, QZ);
    CHECK("detector rail: the comparator reads the first cart in chunk order (the lower section's)", powered_at(w, QX, QY, QZ) &&
          qcmp == 1, "powered %d comparator %d", powered_at(w, QX, QY, QZ), qcmp);
    if (upper) upper->isDead = 1;
    if (lower) lower->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, QX - 1, QY - 1, QZ - 1, QX + 1, QY + 2, QZ + 1);

    /* TileEntityPiston: a spectator is not pushed (getEntitiesWithinAABBExcludingEntity: NOT_SPECTATING) */
    enum { PX = 32, PY = 5, PZ = 60 };
    clear_area(w, PX - 2, PY, PZ - 2, PX + 6, PY + 2, PZ + 2);
    floor_at(w, PX - 2, PZ - 2, PX + 6, PZ + 2, PY - 1);
    set_block(w, PX, PY, PZ, 33, 5);
    set_block(w, PX + 1, PY, PZ, 1, 0);
    player_set_game_type(p, 3);
    entity_set_position(&p->e, PX + 2.5, PY, PZ + 0.5);
    double px0 = p->e.posX;
    world_set_state(w, PX - 1, PY, PZ, block_by_id(152)->default_state, SET_DEFAULT);
    flush_events(w);
    tick_tiles(w, 3);
    CHECK("piston: a spectator in front is not pushed", BS_ID(world_get_state(w, PX + 2, PY, PZ)) == 1 && fabs(p->e.posX - px0) < 1e-9,
          "stone at +2: %d, moved %.3f", BS_ID(world_get_state(w, PX + 2, PY, PZ)) == 1, p->e.posX - px0);
    player_set_game_type(p, 0);
    clear_area(w, PX - 2, PY, PZ - 2, PX + 6, PY + 2, PZ + 2);
    flush_events(w);

    /* MobSpawnerBaseLogic: the nearby count is by Java class - husks count for a zombie spawner */
    enum { SX = 44, SY = 5, SZ = 60 };
    clear_area(w, SX - 5, SY, SZ - 5, SX + 5, SY + 3, SZ + 5);
    floor_at(w, SX - 5, SZ - 5, SX + 5, SZ + 5, SY - 1);
    set_block(w, SX, SY, SZ, 52, 0);
    Nbt *st = tile_get_or_create(w, SX, SY, SZ);
    Nbt *sd = nbt_get(st, "SpawnData");
    nbt_set_string(sd, "id", "minecraft:zombie");
    nbt_set_int(st, TAG_SHORT, "Delay", 0);
    for (int i = 0; i < 6; i++) spawn(w, "husk", SX - 3.5 + i, SY, SZ + 2.5);
    player_set_game_type(p, 0);
    entity_set_position(&p->e, SX + 0.5, SY, SZ - 3.5);
    tick_tiles(w, 1);
    int zombies = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && entity_is_type(e, "zombie")) zombies++;
        if (entity_is_type(e, "husk")) e->isDead = 1;
    }
    int delay = (int)nbt_int(tile_get(w, SX, SY, SZ), "Delay", -1);
    CHECK("spawner: six husks count as zombies (getEntitiesWithinAABB(EntityZombie.class))", zombies == 0 && delay >= 200,
          "zombies %d delay %d", zombies, delay);
    world_remove_dead_entities(w);

    /* SpawnData.Pos is getTagList("Pos", 6): a list of floats reads as empty, so the spawns land at random around the
     * spawner, not at the floats' position 50 blocks away */
    st = tile_get_or_create(w, SX, SY, SZ);
    sd = nbt_get(st, "SpawnData");
    nbt_set_string(sd, "id", "minecraft:minecart");
    Nbt *fpos = nbt_add(sd, nbt_list("Pos", TAG_FLOAT));
    for (int i = 0; i < 3; i++) {
        Nbt *f = nbt_new(TAG_FLOAT, NULL);
        f->v.d = i == 1 ? (double)SY : (i == 0 ? SX : SZ) + 50.5;
        nbt_add(fpos, f);
    }
    nbt_set_int(st, TAG_SHORT, "Delay", 0);
    tick_tiles(w, 1);
    int carts = 0, close_by = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || !entity_is_type(e, "minecart")) continue;
        carts++;
        close_by += fabs(e->posX - (SX + 0.5)) <= 5.0 && fabs(e->posZ - (SZ + 0.5)) <= 5.0;
        e->isDead = 1;
    }
    CHECK("spawner: SpawnData.Pos of floats is ignored (getTagList(\"Pos\", 6))", carts > 0 && close_by == carts, "carts %d near %d",
          carts, close_by);
    world_remove_dead_entities(w);
    clear_area(w, SX - 5, SY, SZ - 5, SX + 5, SY + 3, SZ + 5);

    /* TileEntityChest's resync counts a player only while their open container shows this chest: one opened, then
     * broken (the screen's close finds air), leaves no viewer behind for a chest placed there later */
    enum { VX = 50, VY = 5, VZ = 66 };
    clear_area(w, VX - 1, VY, VZ - 1, VX + 1, VY + 2, VZ + 1);
    floor_at(w, VX - 1, VZ - 1, VX + 1, VZ + 1, VY - 1);
    entity_set_position(&p->e, VX + 2.5, VY, VZ + 0.5);
    set_block(w, VX, VY, VZ, 146, 2);
    tile_container_use(w, VX, VY, VZ, 1, &p->e);
    int open_before = tile_chest_viewers(w, VX, VY, VZ);
    world_set_air(w, VX, VY, VZ);
    tile_container_use(w, VX, VY, VZ, -1, &p->e);   /* the close arrives after the block went */
    set_block(w, VX, VY, VZ, 146, 2);
    tile_container_use(w, VX, VY, VZ, 1, NULL);     /* opened by something that is no player's container */
    tick_tiles(w, 200);                             /* one resync (every 200 ticks, offset by the position) */
    int open_after = tile_chest_viewers(w, VX, VY, VZ);
    CHECK("chest: a viewer of a broken chest does not count for the next one there", open_before == 1 && open_after == 0,
          "before %d after %d", open_before, open_after);
    world_set_air(w, VX, VY, VZ);
    clear_area(w, VX - 1, VY, VZ - 1, VX + 1, VY + 2, VZ + 1);

    /* ItemBlock.setTileEntityNBT: a sign takes BlockEntityTag only from a player who can send commands, and reports a
     * change only when the merge changed something */
    enum { GX = 58, GY = 5, GZ = 60 };
    clear_area(w, GX, GY, GZ, GX, GY, GZ);
    set_block(w, GX, GY, GZ, 63, 0);
    ItemStack sign = stack_make(323, 1, 0);
    sign.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *bet = nbt_add(sign.tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
    nbt_set_string(bet, "Text1", "{\"text\":\"hi\"}");
    int old_cmds = w->info.allow_commands;
    w->info.allow_commands = 0;
    int r0 = tile_entity_apply_item(w, GX, GY, GZ, &p->e, &sign, 0);
    const char *t0 = nbt_string(tile_get(w, GX, GY, GZ), "Text1", "");
    w->info.allow_commands = 1;
    int r1 = tile_entity_apply_item(w, GX, GY, GZ, &p->e, &sign, 0);
    int r2 = tile_entity_apply_item(w, GX, GY, GZ, &p->e, &sign, 0);
    const char *t1 = nbt_string(tile_get(w, GX, GY, GZ), "Text1", "");
    w->info.allow_commands = old_cmds;
    CHECK("BlockEntityTag on a sign: refused without commands, applied with, unchanged the second time",
          r0 == 0 && strcmp(t0, "{\"text\":\"hi\"}") && r1 == 1 && r2 == 0 && !strcmp(t1, "{\"text\":\"hi\"}"), "%d %d %d", r0, r1, r2);
    stack_free(&sign);
    clear_area(w, GX, GY, GZ, GX, GY, GZ);

    /* BlockPumpkin.trySpawnGolem: new EntitySnowman with yaw 0, no random yaw and no onInitialSpawn - World.rand only
     * gives the 120 particles their 360 nextDouble draws */
    enum { OX = 64, OY = 5, OZ = 60 };
    clear_area(w, OX - 1, OY, OZ - 1, OX + 1, OY + 3, OZ + 1);
    floor_at(w, OX - 1, OZ - 1, OX + 1, OZ + 1, OY - 1);
    set_block(w, OX, OY, OZ, 80, 0);
    set_block(w, OX, OY + 1, OZ, 80, 0);
    JRandom expect = w->rand;
    for (int i = 0; i < 360; i++) (void)jr_next_double(&expect);
    world_set_state(w, OX, OY + 2, OZ, block_by_id(86)->default_state, SET_DEFAULT);
    Entity *golem = NULL;
    for (int i = 0; i < world_entity_count(w); i++)
        if (!world_entity_at(w, i)->isDead && entity_is_type(world_entity_at(w, i), "snowman")) golem = world_entity_at(w, i);
    JRandom after = w->rand;
    CHECK("snow golem: built with yaw 0, World.rand advanced by the 360 particle draws only",
          golem && golem->rotationYaw == 0.0f && jr_next_long(&after) == jr_next_long(&expect), "golem %p yaw %.1f", (void *)golem,
          golem ? golem->rotationYaw : -1.0f);
    if (golem) golem->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, OX - 1, OY, OZ - 1, OX + 1, OY + 3, OZ + 1);

    /* BehaviorDispenseShulkerBox: an item lying in front does not stop the box (only preventEntitySpawning does) */
    enum { DX = 70, DY = 5, DZ = 60 };
    clear_area(w, DX - 1, DY, DZ - 1, DX + 2, DY + 2, DZ + 1);
    floor_at(w, DX - 1, DZ - 1, DX + 2, DZ + 1, DY - 1);
    set_block(w, DX, DY, DZ, 23, 5);   /* dispenser facing east */
    ItemStack ds[9] = {{0}};
    ds[0] = stack_make(219, 1, 0);
    tile_items_save(w, tile_get_or_create(w, DX, DY, DZ), ds, 9);
    stack_free(&ds[0]);
    Entity *item = entity_spawn_item(w, DX + 1.5, DY + 0.1, DZ + 0.5, stack_make(1, 1, 0));
    block_dispense(w, DX, DY, DZ, 0);
    CHECK("dispenser: a shulker box is placed over a dropped item", BS_ID(world_get_state(w, DX + 1, DY, DZ)) == 219, "block %d",
          BS_ID(world_get_state(w, DX + 1, DY, DZ)));
    if (item) item->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, DX - 1, DY, DZ - 1, DX + 2, DY + 2, DZ + 1);

    /* BehaviorDispenseBoat facing up: rotationYaw = getHorizontalAngle() = 270 */
    clear_area(w, DX - 1, DY, DZ - 1, DX + 1, DY + 3, DZ + 1);
    set_block(w, DX, DY, DZ, 23, 1);   /* facing up */
    set_block(w, DX, DY + 1, DZ, 9, 0);
    ds[0] = stack_make(333, 1, 0);
    tile_items_save(w, tile_get_or_create(w, DX, DY, DZ), ds, 9);
    stack_free(&ds[0]);
    block_dispense(w, DX, DY, DZ, 0);
    Entity *boat = NULL;
    for (int i = 0; i < world_entity_count(w); i++)
        if (!world_entity_at(w, i)->isDead && entity_is_type(world_entity_at(w, i), "boat")) boat = world_entity_at(w, i);
    CHECK("dispenser: a boat dispensed upwards faces 270", boat && boat->rotationYaw == 270.0f, "yaw %.1f", boat ? boat->rotationYaw : -1.0f);
    if (boat) boat->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, DX - 1, DY, DZ - 1, DX + 1, DY + 3, DZ + 1);

    /* Entity.setPositionAndUpdate through an end gateway: the entity keeps its motion and fall distance */
    enum { EX = 76, EY = 5, EZ = 60 };
    clear_area(w, EX, EY, EZ, EX, EY, EZ);
    set_block(w, EX, EY, EZ, 209, 0);
    Nbt *gt = tile_get_or_create(w, EX, EY, EZ);
    Nbt *exit = nbt_add(gt, nbt_new(TAG_COMPOUND, "ExitPortal"));
    nbt_set_int(exit, TAG_INT, "X", 30);
    nbt_set_int(exit, TAG_INT, "Y", 20);
    nbt_set_int(exit, TAG_INT, "Z", 30);
    nbt_set_int(gt, TAG_BYTE, "ExactTeleport", 1);
    Entity *pig = spawn(w, "pig", EX + 0.5, EY, EZ + 0.5);
    if (pig) { pig->motionX = 0.3; pig->fallDistance = 2.5f; }
    int tp = pig ? end_gateway_teleport_entity(w, EX, EY, EZ, pig) : 0;
    CHECK("end gateway: a teleported pig keeps its motion and fall distance", tp && pig && fabs(pig->posX - 30.5) < 1e-9 &&
          pig->motionX == 0.3 && pig->fallDistance == 2.5f, "x %.2f motion %.2f fall %.2f", pig ? pig->posX : 0.0,
          pig ? pig->motionX : 0.0, pig ? pig->fallDistance : 0.0f);
    if (pig) pig->isDead = 1;
    world_remove_dead_entities(w);
    clear_area(w, EX, EY, EZ, EX, EY, EZ);
}

/* ------------------------------------------------------------------ UltraFPS Turbo Redstone */
/* The same random layout of wire, raised wire, redstone blocks and stone built twice - with vanilla's wire and with
 * Turbo Redstone (ultrafps.h) - then its sources switched on and off many times: every wire must come to rest at the
 * same power both ways (Turbo changes the transient, never where the wire settles). Then a 32 x 32 sheet of wire fed
 * from one corner, switched, timed both ways. */
enum { TW_X = 24, TW_Z = 24, TW_N = 20, TW_Y = 5 };
static unsigned tw_rng;
static unsigned tw_next(void) { tw_rng = tw_rng * 1103515245u + 12345u; return tw_rng >> 16; }
static uint64_t tw_powers(World *w, int n) {   /* FNV-1a over the power (or -1) of every wire cell */
    uint64_t h = 1469598103934665603ull;
    for (int x = 0; x < n; x++)
        for (int z = 0; z < n; z++)
            for (int y = TW_Y; y <= TW_Y + 1; y++) {
                BState s = world_get_state(w, TW_X + x, y, TW_Z + z);
                int v = BS_ID(s) == ID_REDSTONE_WIRE ? bs_get(s, &PROP_POWER15) : -1;
                h ^= (uint64_t)(v + 1);
                h *= 1099511628211ull;
            }
    return h;
}
static void tw_clear(World *w, int n) {
    clear_area(w, TW_X - 1, TW_Y, TW_Z - 1, TW_X + n, TW_Y + 2, TW_Z + n);
    floor_at(w, TW_X - 1, TW_Z - 1, TW_X + n, TW_Z + n, TW_Y - 1);
}
/* the random layout and its switching; the hashes after the build and after each round of switching */
static void tw_random_run(World *w, uint64_t out[6]) {
    BState wire = block_by_id(ID_REDSTONE_WIRE)->default_state, rblock = block_by_id(152)->default_state;
    BState stone = block_by_id(1)->default_state;
    tw_clear(w, TW_N);
    tw_rng = 12345;
    for (int x = 0; x < TW_N; x++)
        for (int z = 0; z < TW_N; z++) {
            unsigned r = tw_next() % 100;
            if (r < 55) world_set_state(w, TW_X + x, TW_Y, TW_Z + z, wire, SET_DEFAULT);
            else if (r < 68) {
                world_set_state(w, TW_X + x, TW_Y, TW_Z + z, stone, SET_DEFAULT);
                world_set_state(w, TW_X + x, TW_Y + 1, TW_Z + z, wire, SET_DEFAULT);
            } else if (r < 71) world_set_state(w, TW_X + x, TW_Y, TW_Z + z, rblock, SET_DEFAULT);
        }
    out[0] = tw_powers(w, TW_N);
    for (int round = 1; round < 6; round++) {
        for (int k = 0; k < 12; k++) {
            int x = (int)(tw_next() % TW_N), z = (int)(tw_next() % TW_N);
            int id = BS_ID(world_get_state(w, TW_X + x, TW_Y, TW_Z + z));
            if (id == 152) world_set_air(w, TW_X + x, TW_Y, TW_Z + z);
            else if (id == 0 || id == ID_REDSTONE_WIRE) world_set_state(w, TW_X + x, TW_Y, TW_Z + z, rblock, SET_DEFAULT);
        }
        out[round] = tw_powers(w, TW_N);
    }
}
static double tw_sheet_run(World *w, uint64_t *on, uint64_t *off) {   /* CPU seconds of 20 switchings */
    BState wire = block_by_id(ID_REDSTONE_WIRE)->default_state, rblock = block_by_id(152)->default_state;
    tw_clear(w, 32);
    for (int x = 0; x < 32; x++)
        for (int z = 0; z < 32; z++) world_set_state(w, TW_X + x, TW_Y, TW_Z + z, wire, SET_DEFAULT);
    clock_t c0 = clock();
    for (int i = 0; i < 10; i++) {
        world_set_state(w, TW_X - 1, TW_Y, TW_Z, rblock, SET_DEFAULT);
        if (i == 0) *on = tw_powers(w, 32);
        world_set_air(w, TW_X - 1, TW_Y, TW_Z);
        if (i == 0) *off = tw_powers(w, 32);
    }
    double secs = (double)(clock() - c0) / CLOCKS_PER_SEC;
    tw_clear(w, 32);
    clear_area(w, TW_X - 1, TW_Y - 1, TW_Z - 1, TW_X + 32, TW_Y - 1, TW_Z + 32);
    return secs;
}
static void test_turbo_wire(World *w) {
    int saved_flag = g_ultrafps;
    UltraSettings saved = g_ultra;
    uint64_t van[6], tur[6], off[6];
    g_ultrafps = 0;
    tw_random_run(w, van);
    g_ultrafps = 1;
    ultra_defaults(&g_ultra);
    g_ultra.turbo_wire = 1;
    tw_random_run(w, tur);
    g_ultra.turbo_wire = 0;     /* the mode on, the setting off: vanilla's wire */
    tw_random_run(w, off);
    int same = 1, same_off = 1;
    for (int i = 0; i < 6; i++) { same &= van[i] == tur[i]; same_off &= van[i] == off[i]; }
    CHECK("turbo redstone: a random layout rests at vanilla's powers", same, "%016llx %016llx",
          (unsigned long long)van[5], (unsigned long long)tur[5]);
    CHECK("turbo redstone: the setting off is vanilla's wire", same_off, "");
    uint64_t von, voff, ton, toff;
    g_ultrafps = 0;
    double tv = tw_sheet_run(w, &von, &voff);
    g_ultrafps = 1;
    g_ultra.turbo_wire = 1;
    double tt = tw_sheet_run(w, &ton, &toff);
    CHECK("turbo redstone: a 32x32 sheet fed from a corner rests at vanilla's powers", von == ton && voff == toff, "");
    printf("turbo redstone: 32x32 sheet, 10 on/off switchings: vanilla %.1f ms, turbo %.1f ms CPU\n", tv * 1e3, tt * 1e3);
    tw_clear(w, TW_N);
    clear_area(w, TW_X - 1, TW_Y - 1, TW_Z - 1, TW_X + TW_N, TW_Y - 1, TW_Z + TW_N);
    g_ultra = saved;
    g_ultrafps = saved_flag;
}

World *g_test_world;

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();

    test_meta_roundtrip();
    test_state_strings();
    test_state_from_meta_defaults();
    test_full_block_flag();

    World *w = testworld_open(root, "flat_test");
    if (!w) return 1;
    w->read_only = 1;
    gamerule_set(w, "doMobSpawning", "false");
    for (int cx = 1; cx <= 4; cx++)
        for (int cz = 1; cz <= 4; cz++) world_get_chunk(w, cx, cz);
    g_test_world = w;

    test_pressure_plate_sensitivity();
    test_plant_drops(w);
    test_liquid_light_flags();
    test_skull_owner_drop(w);
    test_end_portal_ring(w);
    test_grass_bonemeal(w);
    test_weather_blocks(w);
    test_explosion_drops(w);
    test_explosion_halves(w);
    test_explosion_set(w);
    test_note_and_comparator_nbt(w);
    test_piston(w);
    test_container_use(w);
    Player *p = player_create(w);
    entity_set_position(&p->e, 100.5, 5.0, 38.5);
    test_loot_and_lock(w, p);
    test_double_plant_shears(w, p);
    test_command_blocks(w);
    test_tile_items(w, p);
    test_cauldron_full_inventory(w, p);
    test_parity_sweep_blocks(w, p);
    test_turbo_wire(w);

    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
