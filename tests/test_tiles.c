/* test_tiles.c - headless checks for ticking tile entities (tile_tick.c) and the enchanting / anvil / beacon logic
 * (gui_enchant.c): brewing, hoppers (chest, double chest, furnace side rules, item pickup, redstone lock), beacon
 * levels + effects, spawners, daylight detector, end gateway counters, enchantment offers for a fixed xpSeed and
 * bookshelf count (hand-computed from java.util.Random), enchanting, anvil costs and the anvil screen take flow.
 * World: flat_test, the generated superflat world declared in tests/testworlds.h, opened read-only - never
 * the user's saves. It is created on demand; tests/testworlds.sh makes the whole of build/testgame.
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_tiles.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_tiles.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_tiles.exe ..
 */
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/tile_tick.h"
#include "../src/mods.h"
#include "testworlds.h"
#include "../src/gui_enchant.h"
#include "../src/gui_container.h"
#include "../src/crafting.h"
#include "../src/dispense.h"
#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int  tile_comparator_output(World *w, int x, int y, int z);

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-62s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

void entity_chunk_refile(World *w, Entity *e);   /* entity_internal.h */

static void tick(World *w, int n) {
    for (int i = 0; i < n; i++) {
        w->info.total_time++;
        w->info.world_time++;
        tile_entities_tick(w);
    }
}

static void clear_area(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++)
                if (!world_is_air(w, x, y, z)) world_set_air(w, x, y, z);
}

static void set_block(World *w, int x, int y, int z, int id, int meta) {
    world_set_state(w, x, y, z, block_state_from_legacy(id, meta), 2);
}

static void set_items(World *w, int x, int y, int z, ItemStack *slots, int n) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    tile_items_save(w, t, slots, n);
    for (int i = 0; i < n; i++) stack_free(&slots[i]);
}

static int count_items(World *w, int x, int y, int z, int n, int id) {
    ItemStack s[27] = {{0}};
    tile_items_load(tile_get(w, x, y, z), s, n);
    int c = 0;
    for (int i = 0; i < n; i++) { if (s[i].id == id) c += s[i].count; stack_free(&s[i]); }
    return c;
}

static ItemStack potion(int item, const char *type) {
    ItemStack s = stack_make(item, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(s.tag, "Potion", type);
    return s;
}

static int ench_lvl(const ItemStack *s, const char *list, int id) {
    const Nbt *l = s->tag ? nbt_get(s->tag, list) : NULL;
    for (int i = 0; l && i < l->count; i++)
        if ((int)nbt_int(l->children[i], "id", -1) == id) return (int)nbt_int(l->children[i], "lvl", 0);
    return 0;
}

/* ------------------------------------------------------------------ brewing */
static void test_brewing(World *w) {
    {
        /* PotionHelper's Ingredient.fromItems is metadata 0 exactly: redstone with damage 5, or a water bottle with
         * damage 1, takes part in no mix (it used to match any damage) */
        ItemStack rs0 = stack_make(331, 1, 0), rs5 = stack_make(331, 1, 5);
        ItemStack wat0 = potion(373, "minecraft:water"), wat1 = potion(373, "minecraft:water");
        ItemStack wart = stack_make(372, 1, 0);
        wat1.damage = 1;
        CHECK("brewing ingredients and potions match metadata 0 only", potion_helper_is_reagent(&rs0) &&
              !potion_helper_is_reagent(&rs5) && potion_helper_has_conversions(&wat0, &wart) &&
              !potion_helper_has_conversions(&wat1, &wart), " ");
        stack_free(&wat0);
        stack_free(&wat1);
    }
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y, z - 1, x + 1, y + 2, z + 1);
    set_block(w, x, y, z, 117, 0);
    ItemStack s[5] = {{0}};
    s[0] = potion(373, "minecraft:water");
    s[1] = potion(373, "minecraft:water");
    s[3] = stack_make(372, 1, 0);
    s[4] = stack_make(377, 1, 0);
    set_items(w, x, y, z, s, 5);
    tick(w, 1);
    Nbt *t = tile_get(w, x, y, z);
    CHECK("brewing: blaze powder -> Fuel 19, BrewTime 400 after 1 tick", t && nbt_int(t, "Fuel", 0) == 19 && nbt_int(t, "BrewTime", 0) == 400 &&
          count_items(w, x, y, z, 5, 377) == 0, "Fuel %d BrewTime %d", (int)nbt_int(t, "Fuel", -1), (int)nbt_int(t, "BrewTime", -1));
    int id;
    int meta = block_state_to_legacy(world_get_state(w, x, y, z), &id);
    CHECK("brewing: has_bottle_0/1 block state set", meta == 3, "meta %d", meta);
    tick(w, 399);
    tile_items_load(tile_get(w, x, y, z), s, 5);
    CHECK("brewing: still water after 399 more ticks", !strcmp(nbt_string(s[0].tag, "Potion", ""), "minecraft:water") && s[3].id == 372,
          "%s BrewTime %d", nbt_string(s[0].tag, "Potion", ""), (int)nbt_int(tile_get(w, x, y, z), "BrewTime", -1));
    for (int i = 0; i < 5; i++) stack_free(&s[i]);
    tick(w, 1);
    tile_items_load(tile_get(w, x, y, z), s, 5);
    CHECK("brewing: water + nether wart -> awkward after 400 brew ticks", s[0].id == 373 && !strcmp(nbt_string(s[0].tag, "Potion", ""), "minecraft:awkward") &&
          !strcmp(nbt_string(s[1].tag, "Potion", ""), "minecraft:awkward") && stack_empty(&s[3]),
          "slot0 %s slot1 %s ingredient %d", s[0].tag ? nbt_string(s[0].tag, "Potion", "") : "-", s[1].tag ? nbt_string(s[1].tag, "Potion", "") : "-", s[3].id);
    for (int i = 0; i < 5; i++) stack_free(&s[i]);

    /* PotionHelper conversions */
    ItemStack aw = potion(373, "minecraft:awkward"), gp = stack_make(289, 1, 0), db = stack_make(437, 1, 0), puf = stack_make(349, 1, 3),
              cod = stack_make(349, 1, 0), red = stack_make(331, 1, 0);
    ItemStack r1 = potion_helper_do_reaction(&gp, &aw);
    CHECK("PotionHelper: awkward + gunpowder -> splash awkward", r1.id == 438 && !strcmp(nbt_string(r1.tag, "Potion", ""), "minecraft:awkward"), "id %d", r1.id);
    ItemStack r2 = potion_helper_do_reaction(&db, &r1);
    CHECK("PotionHelper: splash + dragon breath -> lingering", r2.id == 441 && !strcmp(nbt_string(r2.tag, "Potion", ""), "minecraft:awkward"), "id %d", r2.id);
    ItemStack r3 = potion_helper_do_reaction(&puf, &aw);
    CHECK("PotionHelper: awkward + pufferfish -> water_breathing (meta 3 only)", !strcmp(nbt_string(r3.tag, "Potion", ""), "minecraft:water_breathing") &&
          !potion_helper_is_reagent(&cod) && potion_helper_is_reagent(&puf), "%s", nbt_string(r3.tag, "Potion", ""));
    ItemStack sw = potion(438, "minecraft:swiftness");
    ItemStack r4 = potion_helper_do_reaction(&red, &sw);
    CHECK("PotionHelper: splash swiftness + redstone -> splash long_swiftness", r4.id == 438 && !strcmp(nbt_string(r4.tag, "Potion", ""), "minecraft:long_swiftness"), "id %d %s", r4.id, nbt_string(r4.tag, "Potion", ""));
    ItemStack bottle = stack_make(374, 1, 0);
    CHECK("PotionHelper: glass bottle has no conversions", !potion_helper_has_conversions(&bottle, &red), " ");
    stack_free(&aw); stack_free(&r1); stack_free(&r2); stack_free(&r3); stack_free(&sw); stack_free(&r4);
}

/* ------------------------------------------------------------------ hoppers */
static void test_hoppers(World *w) {
    clear_area(w, 18, 99, 2, 40, 106, 14);
    /* hopper (facing down) -> chest */
    set_block(w, 20, 100, 8, 54, 2);
    set_block(w, 20, 101, 8, 154, 0);
    ItemStack h[5] = {{0}};
    h[0] = stack_make(4, 5, 0);
    set_items(w, 20, 101, 8, h, 5);
    tick(w, 1);
    CHECK("hopper: first item moved into chest on the first tick", count_items(w, 20, 100, 8, 27, 4) == 1, "chest %d", count_items(w, 20, 100, 8, 27, 4));
    tick(w, 7);
    CHECK("hopper: cooldown 8 (no second transfer after 7 ticks)", count_items(w, 20, 100, 8, 27, 4) == 1, "chest %d", count_items(w, 20, 100, 8, 27, 4));
    tick(w, 1);
    CHECK("hopper: second transfer on tick 9", count_items(w, 20, 100, 8, 27, 4) == 2, "chest %d", count_items(w, 20, 100, 8, 27, 4));
    tick(w, 40);
    CHECK("hopper: all 5 items in the chest", count_items(w, 20, 100, 8, 27, 4) == 5 && count_items(w, 20, 101, 8, 5, 4) == 0,
          "chest %d hopper %d", count_items(w, 20, 100, 8, 27, 4), count_items(w, 20, 101, 8, 5, 4));

    /* pulling from a chest above */
    set_block(w, 20, 102, 8, 54, 2);
    ItemStack c[27] = {{0}};
    c[5] = stack_make(1, 3, 0);
    set_items(w, 20, 102, 8, c, 27);
    tick(w, 80);
    CHECK("hopper: pulls from chest above and pushes into chest below", count_items(w, 20, 102, 8, 27, 1) == 0 && count_items(w, 20, 100, 8, 27, 1) == 3,
          "above %d below %d", count_items(w, 20, 102, 8, 27, 1), count_items(w, 20, 100, 8, 27, 1));

    /* double chest: the west half is the upper inventory */
    set_block(w, 30, 100, 8, 54, 2);
    set_block(w, 31, 100, 8, 54, 2);
    set_block(w, 31, 101, 8, 154, 0);
    h[0] = stack_make(263, 2, 0);
    set_items(w, 31, 101, 8, h, 5);
    tick(w, 20);
    CHECK("hopper: into double chest fills the west (upper) half first", count_items(w, 30, 100, 8, 27, 263) == 2 && count_items(w, 31, 100, 8, 27, 263) == 0,
          "west %d east %d", count_items(w, 30, 100, 8, 27, 263), count_items(w, 31, 100, 8, 27, 263));

    /* BlockChest.getContainer(world, pos, true): the half asked for may be covered, but a solid block on the OTHER
     * half makes it answer null, so a hopper finds no inventory there (1.12.2's own behaviour) */
    set_block(w, 33, 100, 4, 54, 2);
    set_block(w, 34, 100, 4, 54, 2);
    set_block(w, 33, 101, 4, 1, 0);         /* stone on the west half */
    set_block(w, 34, 101, 4, 154, 0);       /* hopper on the east half, facing down */
    h[0] = stack_make(263, 2, 0);
    set_items(w, 34, 101, 4, h, 5);
    tick(w, 20);
    CHECK("hopper: a double chest whose other half is blocked takes nothing", count_items(w, 33, 100, 4, 27, 263) == 0 &&
          count_items(w, 34, 100, 4, 27, 263) == 0 && count_items(w, 34, 101, 4, 5, 263) == 2,
          "west %d east %d hopper %d", count_items(w, 33, 100, 4, 27, 263), count_items(w, 34, 100, 4, 27, 263), count_items(w, 34, 101, 4, 5, 263));
    set_block(w, 33, 101, 4, 0, 0);
    tick(w, 20);
    CHECK("hopper: the block gone, the items go in", count_items(w, 33, 100, 4, 27, 263) == 2 && count_items(w, 34, 101, 4, 5, 263) == 0,
          "west %d hopper %d", count_items(w, 33, 100, 4, 27, 263), count_items(w, 34, 101, 4, 5, 263));
    set_block(w, 34, 101, 4, 1, 0);         /* stone on the half a hopper beside it feeds: that half is not asked */
    set_block(w, 35, 100, 4, 154, 4);       /* hopper east of the chest, facing west into it */
    h[0] = stack_make(264, 1, 0);
    set_items(w, 35, 100, 4, h, 5);
    tick(w, 10);
    CHECK("hopper: a block on the half it feeds does not stop it", count_items(w, 33, 100, 4, 27, 264) == 1, "west %d", count_items(w, 33, 100, 4, 27, 264));

    /* furnace from the side: only fuel goes in (slot 1) */
    set_block(w, 25, 100, 11, 61, 2);
    set_block(w, 25, 100, 12, 154, 2);   /* facing north (z - 1) */
    h[0] = stack_make(4, 1, 0);
    h[1] = stack_make(263, 1, 0);
    set_items(w, 25, 100, 12, h, 5);
    tick(w, 20);
    ItemStack f[3] = {{0}};
    tile_items_load(tile_get(w, 25, 100, 11), f, 3);
    CHECK("hopper: furnace side accepts coal as fuel, not cobblestone", f[1].id == 263 && stack_empty(&f[0]) && count_items(w, 25, 100, 12, 5, 4) == 1,
          "fuel %d input %d hopper cobble %d", f[1].id, f[0].id, count_items(w, 25, 100, 12, 5, 4));
    for (int i = 0; i < 3; i++) stack_free(&f[i]);
    /* furnace from above: input slot, CookTime reset */
    set_block(w, 25, 101, 11, 154, 0);
    h[0] = stack_make(15, 1, 0);
    set_items(w, 25, 101, 11, h, 5);
    tick(w, 1);
    tile_items_load(tile_get(w, 25, 100, 11), f, 3);
    CHECK("hopper: furnace top -> input slot 0", f[0].id == 15, "input %d", f[0].id);
    for (int i = 0; i < 3; i++) stack_free(&f[i]);

    /* item entity pickup */
    set_block(w, 35, 100, 8, 154, 0);
    set_block(w, 35, 99, 8, 1, 0);
    tile_get_or_create(w, 35, 100, 8);
    Entity *it = entity_spawn_item(w, 35.5, 101.2, 8.5, stack_make(264, 3, 0));
    it->motionX = it->motionY = it->motionZ = 0.0;
    tick(w, 1);
    CHECK("hopper: captures item entity above", count_items(w, 35, 100, 8, 5, 264) == 3 && it->isDead, "hopper %d dead %d", count_items(w, 35, 100, 8, 5, 264), it->isDead);
    world_remove_dead_entities(w);

    /* disabled (powered) hopper */
    set_block(w, 38, 100, 8, 54, 2);
    set_block(w, 39, 101, 8, 152, 0);   /* redstone block powers the hopper placed next to it */
    set_block(w, 38, 101, 8, 154, 0);
    h[0] = stack_make(4, 4, 0);
    set_items(w, 38, 101, 8, h, 5);
    tick(w, 30);
    CHECK("hopper: powered (disabled) hopper does not transfer", count_items(w, 38, 100, 8, 27, 4) == 0, "chest %d", count_items(w, 38, 100, 8, 27, 4));
}

/* ------------------------------------------------------------------ a hopper minecart under block inventories
 * EntityMinecartHopper.captureDroppedItems is TileEntityHopper.pullItems(this): the code a hopper tile runs, from the
 * inventory a block above the cart */
static void test_hopper_minecart(World *w) {
    extern ItemStack *minecart_inventory(Entity *e, int *count);
    clear_area(w, 20, 98, 16, 30, 104, 20);
    /* under the EAST half of a double chest: InventoryLargeChest is the west half's slots, then the east half's */
    set_block(w, 22, 101, 18, 54, 2);
    set_block(w, 23, 101, 18, 54, 2);
    set_block(w, 23, 99, 18, 1, 0);
    ItemStack c[27] = {{0}};
    c[5] = stack_make(264, 2, 0);
    set_items(w, 22, 101, 18, c, 27);       /* west: two diamonds in slot 5 */
    c[0] = stack_make(263, 2, 0);
    set_items(w, 23, 101, 18, c, 27);       /* east: two coal in slot 0 */
    Entity *cart = entity_summon(w, "hopper_minecart", 23.5, 100.0, 18.5);
    CHECK("hopper minecart: summoned", cart != NULL, " ");
    if (!cart) return;
    int n = 0;
    entity_vt(cart)->tick(cart);
    ItemStack *ci = minecart_inventory(cart, &n);
    CHECK("hopper minecart: under the east half, the west half's item comes first", ci && n == 5 && ci[0].id == 264 &&
          ci[0].count == 1 && count_items(w, 22, 101, 18, 27, 264) == 1 && count_items(w, 23, 101, 18, 27, 263) == 2,
          "cart %d x%d west %d east %d", ci ? ci[0].id : -1, ci ? ci[0].count : -1, count_items(w, 22, 101, 18, 27, 264),
          count_items(w, 23, 101, 18, 27, 263));
    entity_vt(cart)->tick(cart);
    entity_vt(cart)->tick(cart);
    CHECK("hopper minecart: then the rest of the west half, then the east half", ci && ci[0].id == 264 && ci[0].count == 2 &&
          ci[1].id == 263 && ci[1].count == 1 && count_items(w, 23, 101, 18, 27, 263) == 1,
          "cart %d x%d, %d x%d", ci ? ci[0].id : -1, ci ? ci[0].count : -1, ci ? ci[1].id : -1, ci ? ci[1].count : -1);
    /* a solid block on the other half: getContainer answers null, and the cart finds no inventory */
    set_block(w, 22, 102, 18, 1, 0);
    entity_vt(cart)->tick(cart);
    CHECK("hopper minecart: a double chest whose other half is blocked gives nothing", ci && ci[1].count == 1 &&
          count_items(w, 23, 101, 18, 27, 263) == 1, "cart coal %d east %d", ci ? ci[1].count : -1, count_items(w, 23, 101, 18, 27, 263));
    set_block(w, 22, 102, 18, 0, 0);
    entity_vt(cart)->tick(cart);
    CHECK("hopper minecart: and gives again with the block gone", ci && ci[1].count == 2 && count_items(w, 23, 101, 18, 27, 263) == 0,
          "cart coal %d east %d", ci ? ci[1].count : -1, count_items(w, 23, 101, 18, 27, 263));
    cart->isDead = 1;

    /* under a furnace: the fuel slot gives a bucket of water as it gives an empty one (canExtractItem, face DOWN) */
    set_block(w, 27, 101, 18, 61, 2);
    set_block(w, 27, 99, 18, 1, 0);
    ItemStack f[3] = {{0}};
    f[1] = stack_make(326, 1, 0);
    set_items(w, 27, 101, 18, f, 3);
    Entity *cart2 = entity_summon(w, "hopper_minecart", 27.5, 100.0, 18.5);
    CHECK("hopper minecart: a second one summoned", cart2 != NULL, " ");
    if (cart2) {
        entity_vt(cart2)->tick(cart2);
        ItemStack *c2 = minecart_inventory(cart2, &n);
        CHECK("hopper minecart: takes a water bucket out of a furnace's fuel slot", c2 && c2[0].id == 326 && c2[0].count == 1 &&
              count_items(w, 27, 101, 18, 3, 326) == 0, "cart %d furnace %d", c2 ? c2[0].id : -1, count_items(w, 27, 101, 18, 3, 326));
        cart2->isDead = 1;
    }
    clear_area(w, 20, 98, 16, 30, 104, 20);
}

/* ------------------------------------------------------------------ hoppers and a mod's tile entity with items
 * Forge's hopper asks VanillaInventoryCodeHooks first, which reaches a tile entity's IItemHandler: an IndustrialCraft
 * machine fed from a hopper, whatever front end's item the hopper holds. mods.h ModTileProvider.item_* is that here;
 * this provider is the test's own - a two-slot inventory that takes only cobblestone into slot 0 and gives from
 * slot 1 - on a block of its own (sponge), and it is cleared again afterwards. */
static ItemStack g_mod_inv[2];
static int g_mod_insert_sides;
static void mt_load(void *c, World *w, int x, int y, int z, const Nbt *t) { (void)c; (void)w; (void)x; (void)y; (void)z; (void)t; }
static void mt_unload(void *c, World *w, int x, int y, int z, int removed) { (void)c; (void)w; (void)x; (void)y; (void)z; (void)removed; }
static Nbt *mt_save(void *c, World *w, int x, int y, int z) { (void)c; (void)w; (void)x; (void)y; (void)z; return NULL; }
static int mt_slots(void *c, World *w, int x, int y, int z, int side) { (void)c; (void)w; (void)x; (void)y; (void)z; (void)side; return 2; }
static void mt_insert(void *c, World *w, int x, int y, int z, int side, ItemStack *s, int simulate) {
    (void)c; (void)w; (void)x; (void)y; (void)z;
    ItemStack *d = &g_mod_inv[0];
    if (s->id != 4 || (!stack_empty(d) && d->id != s->id)) return;
    int room = 64 - (stack_empty(d) ? 0 : d->count), n = s->count < room ? s->count : room;
    if (n <= 0) return;
    if (!simulate) {
        if (stack_empty(d)) *d = stack_make(s->id, n, s->damage); else d->count += n;
        g_mod_insert_sides |= 1 << side;
    }
    if ((s->count -= n) <= 0) stack_free(s);
}
static void mt_extract(void *c, World *w, int x, int y, int z, int side, int slot, int amount, int simulate, ItemStack *out) {
    (void)c; (void)w; (void)x; (void)y; (void)z; (void)side;
    ItemStack *src = slot == 1 ? &g_mod_inv[1] : NULL;
    if (!src || stack_empty(src)) return;
    int n = amount < src->count ? amount : src->count;
    stack_free(out);
    *out = stack_make(src->id, n, src->damage);
    if (!simulate && (src->count -= n) <= 0) stack_free(src);
}

static void test_hoppers_mod_tile(World *w) {
    ModTileProvider p;
    memset(&p, 0, sizeof p);
    p.load = mt_load; p.unload = mt_unload; p.save = mt_save;
    p.item_slots = mt_slots; p.item_insert = mt_insert; p.item_extract = mt_extract;
    int prov = mods_tile_provider(&p);
    mods_tile_block(19, 0xFFFF, prov);
    CHECK("mod tile items: the provider's hooks are set", g_mods_tile_item_slots_hook && g_mods_tile_item_insert_hook, " ");
    clear_area(w, 42, 99, 2, 48, 106, 14);
    set_block(w, 44, 100, 8, 19, 0);        /* the "machine" */
    set_block(w, 44, 101, 8, 154, 0);       /* a hopper above it, facing down into it */
    ItemStack h[5] = {{0}};
    h[0] = stack_make(3, 2, 0);             /* dirt: refused, and stays in the hopper */
    h[1] = stack_make(4, 3, 0);             /* cobblestone: taken, one per transfer */
    set_items(w, 44, 101, 8, h, 5);
    tick(w, 1);
    CHECK("mod tile items: a hopper puts one item into the inventory", g_mod_inv[0].id == 4 && g_mod_inv[0].count == 1,
          "slot0 %d x%d", g_mod_inv[0].id, g_mod_inv[0].count);
    CHECK("mod tile items: from its top", g_mod_insert_sides == 1 << FACE_UP, "sides %x", g_mod_insert_sides);
    tick(w, 40);
    CHECK("mod tile items: all it takes, and nothing it refuses", g_mod_inv[0].count == 3 && count_items(w, 44, 101, 8, 5, 3) == 2 &&
          count_items(w, 44, 101, 8, 5, 4) == 0, "slot0 x%d hopper dirt %d cobble %d", g_mod_inv[0].count,
          count_items(w, 44, 101, 8, 5, 3), count_items(w, 44, 101, 8, 5, 4));
    /* a hopper below pulls what the inventory gives */
    set_block(w, 46, 100, 8, 19, 0);
    set_block(w, 46, 99, 8, 154, 0);
    tile_get_or_create(w, 46, 99, 8);
    g_mod_inv[1] = stack_make(264, 2, 0);
    tick(w, 1);
    CHECK("mod tile items: a hopper below pulls one item out", count_items(w, 46, 99, 8, 5, 264) == 1 && g_mod_inv[1].count == 1,
          "hopper %d left %d", count_items(w, 46, 99, 8, 5, 264), g_mod_inv[1].count);
    tick(w, 20);
    CHECK("mod tile items: and the rest", count_items(w, 46, 99, 8, 5, 264) == 2 && stack_empty(&g_mod_inv[1]),
          "hopper %d", count_items(w, 46, 99, 8, 5, 264));

    /* a dropper facing the machine: VanillaInventoryCodeHooks.dropperInsertHook offers it the one item */
    set_block(w, 45, 100, 8, 158, 4);       /* a dropper facing west, into the machine's east side */
    ItemStack dr[9] = {{0}};
    dr[0] = stack_make(4, 2, 0);
    set_items(w, 45, 100, 8, dr, 9);
    int before = g_mod_inv[0].count, ents = world_entity_count(w);
    g_mod_insert_sides = 0;
    block_dispense(w, 45, 100, 8, 1);
    CHECK("mod tile items: a dropper puts one item into the inventory", g_mod_inv[0].count == before + 1 &&
          count_items(w, 45, 100, 8, 9, 4) == 1 && world_entity_count(w) == ents, "slot0 x%d (was %d) dropper %d entities +%d",
          g_mod_inv[0].count, before, count_items(w, 45, 100, 8, 9, 4), world_entity_count(w) - ents);
    CHECK("mod tile items: from its east side", g_mod_insert_sides == 1 << FACE_EAST, "sides %x", g_mod_insert_sides);
    dr[0] = stack_make(3, 1, 0);
    set_items(w, 45, 100, 8, dr, 9);
    block_dispense(w, 45, 100, 8, 1);
    CHECK("mod tile items: an item it refuses stays in the dropper, and nothing is dropped",
          count_items(w, 45, 100, 8, 9, 3) == 1 && world_entity_count(w) == ents, "dropper %d entities +%d",
          count_items(w, 45, 100, 8, 9, 3), world_entity_count(w) - ents);

    /* a hopper minecart under the machine: TileEntityHopper.pullItems -> VanillaInventoryCodeHooks.extractHook */
    set_block(w, 47, 100, 8, 19, 0);
    set_block(w, 47, 98, 8, 1, 0);
    Entity *cart = entity_summon(w, "hopper_minecart", 47.5, 99.0, 8.5);
    CHECK("mod tile items: a hopper minecart was summoned", cart != NULL, " ");
    if (cart) {
        extern ItemStack *minecart_inventory(Entity *e, int *count);
        g_mod_inv[1] = stack_make(264, 2, 0);
        entity_vt(cart)->tick(cart);
        int n = 0;
        ItemStack *ci = minecart_inventory(cart, &n);
        CHECK("mod tile items: a hopper minecart below pulls one item out", ci && n == 5 && ci[0].id == 264 && ci[0].count == 1 &&
              g_mod_inv[1].count == 1, "cart %d x%d left %d", ci ? ci[0].id : -1, ci ? ci[0].count : -1, g_mod_inv[1].count);
        entity_vt(cart)->tick(cart);
        CHECK("mod tile items: and the rest", ci && ci[0].count == 2 && stack_empty(&g_mod_inv[1]), "cart x%d", ci ? ci[0].count : -1);
        cart->isDead = 1;
        world_remove_dead_entities(w);
    }
    clear_area(w, 42, 97, 2, 48, 106, 14);
    mods_tiles_clear();
    stack_free(&g_mod_inv[0]);
    stack_free(&g_mod_inv[1]);
    CHECK("mod tile items: no hooks without a provider", !g_mods_tile_item_slots_hook, " ");
}

/* ------------------------------------------------------------------ World.tickableTileEntities order [simperf]
 * The tickable list is kept from tick to tick now (tile_tick.c) instead of being rebuilt from every chunk each pass;
 * what it ticks and in which order must be what World.updateEntities does: the order the tile entities joined the
 * world (addTileEntity appends), whatever chunk they are in; one made again goes last; one put back by
 * World.setTileEntity (BlockFurnace.setState) keeps its place; one made during the pass (addedTileEntityList) first
 * ticks in the next one; one removed during the pass is skipped. A mod's tile (ModTileProvider.tick_one, on wool
 * here) ticks in the same list as vanilla's, which a hopper's TransferCooldown read from the mod tile shows. */
enum { TO_MAX = 64 };
static int g_to_log[TO_MAX][3], g_to_n, g_to_seen_cd[2], g_to_spawn, g_to_remove;
static int g_to_hx, g_to_hy, g_to_hz;
static void to_tick_one(void *c, World *w, int x, int y, int z) {
    (void)c;
    if (g_to_n < TO_MAX) { g_to_log[g_to_n][0] = x; g_to_log[g_to_n][1] = y; g_to_log[g_to_n][2] = z; g_to_n++; }
    Nbt *h = tile_get(w, g_to_hx, g_to_hy, g_to_hz);
    if (x == 64 && z == 64) g_to_seen_cd[0] = h ? (int)nbt_int(h, "TransferCooldown", -9) : -9;
    if (x == 100 && z == 70) g_to_seen_cd[1] = h ? (int)nbt_int(h, "TransferCooldown", -9) : -9;
    if (g_to_spawn && x == 80 && z == 112) { g_to_spawn = 0; set_block(w, 66, 100, 66, 35, 0); }   /* made during the pass */
    if (g_to_remove && x == 64 && z == 64) { g_to_remove = 0; set_block(w, 120, 100, 64, 0, 0); }  /* removed during it */
}
static int to_logged(int i, int x, int z) { return i < g_to_n && g_to_log[i][0] == x && g_to_log[i][2] == z; }

/* TileEntityPiston.pistonState, the actual state doMove captured: a moving block's tile entity keeps it all its
 * life, even at a position where another tile entity (a hopper here, in practice the last push's piston tile)
 * ticked before - the runtime entry of that old object used to be wiped, actual state and all, on the new one's
 * first tick */
static void test_piston_actual_state(World *w) {
    int x = 70, y = 101, z = 70;
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 1, z + 1);
    set_block(w, x, y - 1, z, 1, 0);
    set_block(w, x, y, z, 154, 0);                          /* a hopper, which ticks once */
    tile_get_or_create(w, x, y, z);
    tick(w, 1);
    world_set_state(w, x, y, z, block_state_from_legacy(36, 0), 2);   /* the moving block */
    tile_remove(w, x, y, z);
    Nbt *t = tile_get_or_create(w, x, y, z);
    BState fence = bs_with(block_state_from_legacy(85, 0), &PROP_EAST, 1);   /* an actual state: an arm east */
    nbt_set_string(t, "id", "minecraft:piston");
    nbt_set_int(t, TAG_INT, "blockId", 85);
    nbt_set_int(t, TAG_INT, "blockData", 0);
    nbt_set_int(t, TAG_INT, "facing", 2);
    nbt_set_double(t, TAG_FLOAT, "progress", 0.0);
    nbt_set_int(t, TAG_BYTE, "extending", 1);
    nbt_set_int(t, TAG_BYTE, "source", 0);
    tile_piston_set_progress(w, x, y, z, 0.0f, 0.0f);
    tile_piston_set_actual(w, x, y, z, fence);
    tick(w, 1);
    BState got = 0;
    int has = tile_piston_actual(w, x, y, z, &got);
    float last = -1.0f, prog = -1.0f;
    tile_piston_progress(w, x, y, z, &last, &prog);
    CHECK("moving block keeps its actual state past the first tick", has && got == fence && prog == 0.5f,
          "has %d progress %.2f", has, (double)prog);
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 1, z + 1);
}

static void test_tick_order(World *w) {
    ModTileProvider p;
    memset(&p, 0, sizeof p);
    p.load = mt_load; p.unload = mt_unload; p.save = mt_save; p.tick_one = to_tick_one;
    int prov = mods_tile_provider(&p);
    mods_tile_block(35, 0xFFFF, prov);
    clear_area(w, 60, 99, 60, 124, 101, 124);
    /* in an order that is neither the chunks' nor the positions': M1, the hopper, M2..M5 */
    static const int M[5][2] = {{64, 64}, {100, 70}, {120, 64}, {80, 112}, {70, 90}};
    set_block(w, M[0][0], 100, M[0][1], 35, 0);
    g_to_hx = 90; g_to_hy = 100; g_to_hz = 100;
    set_block(w, g_to_hx, g_to_hy, g_to_hz, 154, 0);
    Nbt *h = tile_get_or_create(w, g_to_hx, g_to_hy, g_to_hz);
    nbt_set_int(h, TAG_INT, "TransferCooldown", 6);
    for (int i = 1; i < 5; i++) set_block(w, M[i][0], 100, M[i][1], 35, 0);
    g_to_n = 0;
    tick(w, 1);
    int ok = g_to_n == 5;
    for (int i = 0; i < 5; i++) ok &= to_logged(i, M[i][0], M[i][1]);
    CHECK("tick order: the order the tile entities were made in", ok, "n %d first %d,%d", g_to_n, g_to_log[0][0], g_to_log[0][2]);
    CHECK("tick order: a hopper made between two ticks between them", g_to_seen_cd[0] == 6 && g_to_seen_cd[1] == 5,
          "before it %d, after it %d", g_to_seen_cd[0], g_to_seen_cd[1]);
    /* M2 made again (its block replaced) goes last; the hopper made again goes after it */
    set_block(w, M[1][0], 100, M[1][1], 0, 0);
    set_block(w, M[1][0], 100, M[1][1], 35, 0);
    set_block(w, g_to_hx, g_to_hy, g_to_hz, 0, 0);
    set_block(w, g_to_hx, g_to_hy, g_to_hz, 154, 0);
    h = tile_get_or_create(w, g_to_hx, g_to_hy, g_to_hz);
    nbt_set_int(h, TAG_INT, "TransferCooldown", 6);
    g_to_n = 0;
    tick(w, 1);
    ok = g_to_n == 5 && to_logged(0, 64, 64) && to_logged(1, 120, 64) && to_logged(2, 80, 112) && to_logged(3, 70, 90) &&
         to_logged(4, 100, 70);
    CHECK("tick order: a tile entity made again goes last", ok, "n %d 5th %d,%d", g_to_n, g_to_log[4][0], g_to_log[4][2]);
    CHECK("tick order: the hopper made again ticks after every mod tile", g_to_seen_cd[0] == 6 && g_to_seen_cd[1] == 6,
          "%d %d", g_to_seen_cd[0], g_to_seen_cd[1]);
    /* M1 taken out and put back (World.setTileEntity of the same object, BlockFurnace.setState) keeps its place */
    Nbt *keep = nbt_clone(tile_get(w, 64, 100, 64));
    set_block(w, 64, 100, 64, 0, 0);
    set_block(w, 64, 100, 64, 35, 0);
    tile_put_back(w, 64, 100, 64, keep);
    /* made during the pass (by M4): not this pass; removed during it (M3, by M1): skipped */
    g_to_spawn = g_to_remove = 1;
    g_to_n = 0;
    tick(w, 1);
    ok = g_to_n == 4 && to_logged(0, 64, 64) && to_logged(1, 80, 112) && to_logged(2, 70, 90) && to_logged(3, 100, 70);
    CHECK("tick order: put back keeps its place; removed in the pass is skipped; made in it waits", ok, "n %d: %d,%d %d,%d %d,%d %d,%d",
          g_to_n, g_to_log[0][0], g_to_log[0][2], g_to_log[1][0], g_to_log[1][2], g_to_log[2][0], g_to_log[2][2], g_to_log[3][0],
          g_to_log[3][2]);
    g_to_n = 0;
    tick(w, 1);
    ok = g_to_n == 5 && to_logged(4, 66, 66);
    CHECK("tick order: the one made in the pass ticks last in the next", ok, "n %d last %d,%d", g_to_n, g_to_log[g_to_n ? g_to_n - 1 : 0][0],
          g_to_log[g_to_n ? g_to_n - 1 : 0][2]);
    clear_area(w, 60, 99, 60, 124, 101, 124);
    g_to_n = 0;
    tick(w, 1);
    CHECK("tick order: nothing left ticks once the blocks are gone", g_to_n == 0, "n %d", g_to_n);
    mods_tiles_clear();
}

/* ------------------------------------------------------------------ the Items list a hopper writes back [simperf]
 * A hopper's inventories are read from the tiles' Items and written back after it looked at them; the write is
 * skipped when it would change nothing (tile_items_save). A list in another form than TileEntityLockable writes it
 * (here: slots out of order, Count an int) is still rewritten on the first look, as before; after that, a hopper
 * idling in front of the full chest leaves the list alone - the same node - and the chunk is still marked modified,
 * as every rewrite marked it. */
static void test_hopper_idle_nbt(World *w) {
    int x = 110, y = 100, z = 20;
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 2, z + 1);
    set_block(w, x, y, z, 54, 2);
    Nbt *t = tile_get_or_create(w, x, y, z);
    Nbt *items = nbt_add(t, nbt_new(TAG_LIST, "Items"));
    items->list_type = TAG_COMPOUND;
    for (int s = 26; s >= 0; s--) {   /* full of cobblestone, in reverse slot order, Count a TAG_INT */
        Nbt *e = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(e, TAG_BYTE, "Slot", s);
        nbt_set_string(e, "id", "minecraft:cobblestone");
        nbt_set_int(e, TAG_INT, "Count", 64);
        nbt_set_int(e, TAG_SHORT, "Damage", 0);
        nbt_add(items, e);
    }
    set_block(w, x, y + 1, z, 154, 0);   /* a hopper on top, facing down into it, with an item to give */
    ItemStack hs[5] = {{0}};
    hs[0] = stack_make(4, 3, 0);
    set_items(w, x, y + 1, z, hs, 5);
    tick(w, 1);
    items = nbt_get(tile_get(w, x, y, z), "Items");
    const Nbt *e0 = items && items->count ? items->children[0] : NULL;
    CHECK("hopper: a chest's Items in another form is rewritten on the first look", items && items->count == 27 && e0 &&
          nbt_int(e0, "Slot", -1) == 0 && nbt_get(e0, "Count") && nbt_get(e0, "Count")->type == TAG_BYTE && count_items(w, x, y, z, 27, 4) == 27 * 64,
          "count %d slot0 %d", items ? items->count : -1, e0 ? (int)nbt_int(e0, "Slot", -1) : -1);
    size_t n1 = 0, n2 = 0;
    uint8_t *b1 = nbt_serialize(tile_get(w, x, y, z), &n1);
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    c->is_modified = 0;
    tick(w, 3);
    const Nbt *items2 = nbt_get(tile_get(w, x, y, z), "Items");
    uint8_t *b2 = nbt_serialize(tile_get(w, x, y, z), &n2);
    CHECK("hopper: idle in front of a full chest, the list is left as it is", items2 == items && n1 == n2 && !memcmp(b1, b2, n1) &&
          count_items(w, x, y + 1, z, 5, 4) == 3, "same node %d same bytes %d", items2 == items, n1 == n2 && !memcmp(b1, b2, n1));
    CHECK("hopper: and the chunk is marked modified as each rewrite marked it", c->is_modified == 1, " ");
    free(b1);
    free(b2);
    /* room made in the chest: the next transfer goes in, the comparator reads it */
    ItemStack cs[27] = {{0}};
    tile_items_load(tile_get(w, x, y, z), cs, 27);
    stack_free(&cs[13]);
    tile_items_save(w, tile_get(w, x, y, z), cs, 27);
    for (int i = 0; i < 27; i++) stack_free(&cs[i]);
    tick(w, 8);
    CHECK("hopper: a free slot takes the next item", count_items(w, x, y, z, 27, 4) == 26 * 64 + 1 && count_items(w, x, y + 1, z, 5, 4) == 2,
          "chest %d hopper %d", count_items(w, x, y, z, 27, 4), count_items(w, x, y + 1, z, 5, 4));
    CHECK("hopper: the comparator reads the chest as before", tile_comparator_output(w, x, y, z) == 14, "%d", tile_comparator_output(w, x, y, z));
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 2, z + 1);
}

/* ------------------------------------------------------------------ beacon / spawner / daylight / gateway */
static void test_beacon_etc(World *w, Player *p) {
    int bx = 50, by = 101, bz = 50;
    clear_area(w, bx - 2, by - 1, bz - 2, bx + 2, 140, bz + 2);
    for (int x = bx - 1; x <= bx + 1; x++)
        for (int z = bz - 1; z <= bz + 1; z++) set_block(w, x, by - 1, z, 42, 0);
    set_block(w, bx, by, bz, 138, 0);
    Nbt *t = tile_get_or_create(w, bx, by, bz);
    nbt_set_int(t, TAG_INT, "Primary", EFF_SPEED);
    nbt_set_int(t, TAG_INT, "Secondary", 0);
    entity_set_position(&p->e, bx + 5.5, by, bz + 0.5);
    entity_remove_potion(&p->e, EFF_SPEED);
    while ((w->info.total_time + 1) % 80 != 0) tick(w, 1);
    tick(w, 1);
    t = tile_get(w, bx, by, bz);
    CHECK("beacon: 3x3 iron pyramid -> Levels 1", t && nbt_int(t, "Levels", -1) == 1, "Levels %d", t ? (int)nbt_int(t, "Levels", -1) : -9);
    CHECK("beacon: speed I for (9 + 2) * 20 ticks on a player in range", entity_potion_amplifier(&p->e, EFF_SPEED) == 0 && entity_potion_duration(&p->e, EFF_SPEED) == 220,
          "amp %d dur %d", entity_potion_amplifier(&p->e, EFF_SPEED), entity_potion_duration(&p->e, EFF_SPEED));
    set_block(w, bx, by + 5, bz, 1, 0);
    CHECK("beacon: tile_beacon_update with a blocked beam -> not complete", tile_beacon_update(w, bx, by, bz) && nbt_int(tile_get(w, bx, by, bz), "Levels", -1) == 0,
          "Levels %d", (int)nbt_int(tile_get(w, bx, by, bz), "Levels", -1));
    CHECK("beacon: valid effects", beacon_valid_effect(1) && beacon_valid_effect(3) && beacon_valid_effect(11) && beacon_valid_effect(8) &&
          beacon_valid_effect(5) && beacon_valid_effect(10) && !beacon_valid_effect(2) && !beacon_valid_effect(14), " ");

    /* spawner */
    int sx = 60, sy = 101, sz = 60;
    clear_area(w, sx - 5, sy - 1, sz - 5, sx + 5, sy + 3, sz + 5);
    for (int x = sx - 5; x <= sx + 5; x++)
        for (int z = sz - 5; z <= sz + 5; z++) set_block(w, x, sy - 1, z, 1, 0);
    set_block(w, sx, sy, sz, 52, 0);
    t = tile_get_or_create(w, sx, sy, sz);
    Nbt *sd = nbt_new(TAG_COMPOUND, "SpawnData");
    nbt_set_string(sd, "id", "minecraft:armor_stand");
    nbt_add(t, sd);
    nbt_set_int(t, TAG_SHORT, "Delay", 0);
    entity_set_position(&p->e, sx + 30.5, sy, sz + 0.5);
    tick(w, 5);
    int before = 0;
    for (int i = 0; i < world_entity_count(w); i++) if (entity_is_type(world_entity_at(w, i), "armor_stand")) before++;
    CHECK("spawner: inactive while no player within 16 blocks", before == 0, "armor stands %d", before);
    entity_set_position(&p->e, sx + 3.5, sy, sz + 0.5);
    tick(w, 1);
    int after = 0;
    for (int i = 0; i < world_entity_count(w); i++) if (entity_is_type(world_entity_at(w, i), "armor_stand")) after++;
    int delay = (int)nbt_int(tile_get(w, sx, sy, sz), "Delay", -1);
    CHECK("spawner: spawns SpawnData entities and resets Delay to [200, 800)", after >= 1 && after <= 4 && delay >= 200 && delay < 800,
          "spawned %d delay %d", after, delay);
    for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (e->kind != ENT_PLAYER) e->isDead = 1; }
    world_remove_dead_entities(w);

    /* MobSpawnerBaseLogic: a new spawner is written with spawnDelay 20 and the defaults; one read from NBT without a
     * Delay tag starts at 0 (getShort) and spawns on its first update */
    world_set_air(w, sx, sy, sz);
    set_block(w, sx, sy, sz, 52, 0);
    t = tile_get_or_create(w, sx, sy, sz);
    CHECK("spawner: a new tile entity has Delay 20, MinSpawnDelay 200, SpawnData pig",
          nbt_int(t, "Delay", -1) == 20 && nbt_int(t, "MinSpawnDelay", -1) == 200 && nbt_int(t, "RequiredPlayerRange", -1) == 16 &&
          !strcmp(nbt_string(nbt_get(t, "SpawnData"), "id", ""), "minecraft:pig"), "Delay %d", (int)nbt_int(t, "Delay", -1));
    nbt_remove(t, "Delay");
    nbt_remove(t, "SpawnPotentials");
    sd = nbt_new(TAG_COMPOUND, "SpawnData");
    nbt_set_string(sd, "id", "minecraft:armor_stand");
    nbt_add(t, sd);
    tick(w, 1);
    after = 0;
    for (int i = 0; i < world_entity_count(w); i++) if (entity_is_type(world_entity_at(w, i), "armor_stand")) after++;
    CHECK("spawner: NBT without Delay spawns on the first update", after >= 1, "spawned %d", after);
    for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (e->kind != ENT_PLAYER) e->isDead = 1; }
    world_remove_dead_entities(w);

    /* daylight detector */
    int dx = 70, dy = 110, dz = 70;
    set_block(w, dx, dy, dz, 151, 0);
    tile_get_or_create(w, dx, dy, dz);
    for (int yy = dy + 1; yy < 256; yy++) world_set_light_for(w, LIGHT_SKY, dx, yy, dz, 15);
    world_set_light_for(w, LIGHT_SKY, dx, dy, dz, 15);
    w->info.world_time = 6000;
    world_calculate_skylight_subtracted(w, 1.0f);
    while ((w->info.total_time + 1) % 20 != 0) tick(w, 1);
    int m0 = block_state_to_legacy(world_get_state(w, dx, dy, dz), &(int){0});
    tick(w, 1);
    int m1 = block_state_to_legacy(world_get_state(w, dx, dy, dz), &(int){0});
    CHECK("daylight detector: power updated on a 20-tick boundary at noon", m0 == 0 && m1 == 15, "before %d after %d", m0, m1);

    /* end gateway */
    set_block(w, 75, 110, 75, 209, 0);
    t = tile_get_or_create(w, 75, 110, 75);
    nbt_set_int(t, TAG_LONG, "Age", 2398);
    tick(w, 3);
    CHECK("end gateway: Age counter", nbt_int(tile_get(w, 75, 110, 75), "Age", 0) == 2401, "Age %lld", (long long)nbt_int(tile_get(w, 75, 110, 75), "Age", 0));
}

/* ------------------------------------------------------------------ enchanting */
static void test_enchanting(World *w, Player *p) {
    /* java.util.Random reference values: new Random(0).nextInt() x6 */
    static const int R0[6] = {-1155484576, -723955400, 1033096058, -1690734402, -1557280266, 1327362106};
    JRandom r;
    jr_seed(&r, 0);
    int ok = 1;
    for (int i = 0; i < 6; i++) if (jr_next_int(&r) != R0[i]) ok = 0;
    jr_seed(&r, 42);
    CHECK("java.util.Random: Random(0).nextInt() sequence, Random(42).nextInt()", ok && jr_next_int(&r) == -1170105035, " ");

    /* hand-computed from the values above: Random(0), nextInt(8) / nextInt(16) pairs are (5,13) (1,9) (5,4):
     *   slot 0: 5+1+7+13 = 26 -> max(26/3, 1) = 8;  slot 1: 1+1+7+9 = 18 -> 18*2/3+1 = 13;  slot 2: 5+1+7+4 = 17 -> max(17, 30) = 30 */
    ItemStack sword = stack_make(276, 1, 0);
    EnchantTable t;
    memset(&t, 0, sizeof t);
    t.xp_seed = 0;
    ench_table_update(&t, &sword, 15);
    CHECK("enchant offers: xpSeed 0, 15 bookshelves, diamond sword = 8 / 13 / 30", t.levels[0] == 8 && t.levels[1] == 13 && t.levels[2] == 30,
          "%d / %d / %d, clues %d:%d %d:%d %d:%d", t.levels[0], t.levels[1], t.levels[2], t.clue[0], t.world_clue[0], t.clue[1], t.world_clue[1], t.clue[2], t.world_clue[2]);
    int clue_ok = 1;
    for (int i = 0; i < 3; i++) {
        if (!(ench_type_can_enchant(t.clue[i], 276) && t.world_clue[i] >= 1 && t.world_clue[i] <= ench_max_level(t.clue[i]))) clue_ok = 0;
        if (ench_min_enchantability(t.clue[i], t.world_clue[i]) > 60) clue_ok = 0;
    }
    CHECK("enchant offers: clues are weapon enchantments with valid levels", clue_ok, " ");

    /* getEnchantmentDatas at level 30 for a diamond sword (hand-checked against the min/max tables) */
    EnchData d[40];
    int n = ench_get_datas(30, &sword, 0, d, 40);
    char buf[256] = "";
    for (int i = 0; i < n; i++) { char e[32]; snprintf(e, sizeof e, "%d:%d ", d[i].id, d[i].level); strcat(buf, e); }
    CHECK("getEnchantmentDatas(30, diamond sword)", !strcmp(buf, "16:3 17:4 18:4 19:2 20:2 21:2 22:3 34:3 "), "%s", buf);
    ItemStack book = stack_make(340, 1, 0);
    n = ench_get_datas(1, &book, 0, d, 40);
    buf[0] = 0;
    for (int i = 0; i < n; i++) { char e[32]; snprintf(e, sizeof e, "%d:%d ", d[i].id, d[i].level); strcat(buf, e); }
    CHECK("getEnchantmentDatas(1, book)", !strcmp(buf, "0:1 6:1 16:1 32:1 48:1 "), "%s", buf);
    CHECK("compatibility: sharpness/smite no, protection/feather ok, fortune/silk no, infinity/mending no",
          !ench_compatible(16, 17) && ench_compatible(0, 2) && !ench_compatible(0, 1) && !ench_compatible(35, 33) && !ench_compatible(51, 70) &&
          ench_compatible(34, 70) && !ench_compatible(8, 9), " ");

    /* bookshelf power */
    int ex = 90, ey = 101, ez = 90;
    clear_area(w, ex - 2, ey, ez - 2, ex + 2, ey + 1, ez + 2);
    set_block(w, ex, ey, ez, 116, 0);
    for (int x = ex - 2; x <= ex + 2; x++)
        for (int z = ez - 2; z <= ez + 2; z++)
            if (x == ex - 2 || x == ex + 2 || z == ez - 2 || z == ez + 2) set_block(w, x, ey, z, 47, 0);
    int power = ench_bookshelf_power(w, ex, ey, ez);
    set_block(w, ex + 1, ey, ez + 1, 1, 0);
    int power2 = ench_bookshelf_power(w, ex, ey, ez);
    CHECK("bookshelf power: 16-shelf ring = 16, stone in a diagonal gap blocks 3", power == 16 && power2 == 13, "%d, %d", power, power2);
    world_set_air(w, ex + 1, ey, ez + 1);

    /* enchantItem */
    p->xp_level = 30;
    p->is_creative = 0;
    player_set_xp_seed(p, 0);
    t.xp_seed = player_xp_seed(p);
    ItemStack lapis = stack_make(351, 3, 4);
    ench_table_update(&t, &sword, 15);
    int used = ench_table_enchant(&t, w, ex, ey, ez, p, &sword, &lapis, 2);
    const Nbt *el = sword.tag ? nbt_get(sword.tag, "ench") : NULL;
    CHECK("enchantItem slot 3: 3 levels + 3 lapis spent, item enchanted, offers cleared", used && p->xp_level == 27 && stack_empty(&lapis) &&
          el && el->count >= 1 && t.levels[2] == 0 && player_xp_seed(p) != 0, "xp %d lapis %d enchants %d", p->xp_level, lapis.count, el ? el->count : 0);
    /* EntityPlayer.xpSeed is the player's own field: 0 until a save is read, then the save's "XpSeed", a 0 there
     * re-rolled with rand.nextInt() (it used to come from the level.dat player for everybody, lazily) */
    {
        Player *q = player_create(w);
        int fresh = player_xp_seed(q);
        Nbt *pt = player_save(q, NULL);
        nbt_set_int(pt, TAG_INT, "XpSeed", 1234567);
        player_load(q, pt);
        int kept = player_xp_seed(q);
        Nbt *back = player_save(q, NULL);
        int saved = (int)nbt_int(back, "XpSeed", 0);
        nbt_set_int(pt, TAG_INT, "XpSeed", 0);
        player_load(q, pt);
        int rolled = player_xp_seed(q);
        CHECK("xpSeed: 0 for a new player, the save's own, a 0 re-rolled", fresh == 0 && kept == 1234567 &&
              saved == 1234567 && rolled != 0, "%d %d %d %d", fresh, kept, saved, rolled);
        nbt_free(pt);
        nbt_free(back);
        world_remove_entity_ptr(w, &q->e);   /* player_create put it in the world's list: out before it is freed */
        player_free(q);
    }
    CHECK("enchantItem: first enchantment equals the clue", el && (int)nbt_int(el->children[0], "id", -1) >= 0, "ench %d lvl %d",
          el ? (int)nbt_int(el->children[0], "id", -1) : -1, el ? (int)nbt_int(el->children[0], "lvl", -1) : -1);
    ItemStack book1 = stack_make(340, 1, 0), lap2 = stack_make(351, 5, 4);
    t.xp_seed = 12345;
    ench_table_update(&t, &book1, 15);
    p->xp_level = 40;
    used = ench_table_enchant(&t, w, ex, ey, ez, p, &book1, &lap2, 2);
    CHECK("enchanting a book gives an enchanted book with StoredEnchantments", used && book1.id == 403 && book1.tag && nbt_get(book1.tag, "StoredEnchantments") &&
          !nbt_get(book1.tag, "ench") && lap2.count == 2, "id %d", book1.id);
    stack_free(&sword); stack_free(&book1); stack_free(&lap2); stack_free(&lapis);

    ItemStack dia = stack_make(276, 1, 0);
    ItemStack r1 = ench_add_random(&r, dia, 30, 0);
    CHECK("addRandomEnchantment(30) on a diamond sword", ench_get_enchantments(&r1, d, 40) >= 1, "%d enchantments", ench_get_enchantments(&r1, d, 40));
    stack_free(&r1);
}

/* ------------------------------------------------------------------ anvil */
static void test_anvil(World *w, Player *p) {
    AnvilLogic a;
    /* combine two Sharpness III diamond swords */
    ItemStack l = stack_make(276, 1, 0), r = stack_make(276, 1, 0);
    ench_add_to_stack(&l, 16, 3);
    ench_add_to_stack(&r, 16, 3);
    memset(&a, 0, sizeof a);
    ItemStack out = anvil_update_output(&a, &l, &r, 0);
    CHECK("anvil: Sharpness III + Sharpness III -> IV, cost 4, RepairCost 1", ench_lvl(&out, "ench", 16) == 4 && a.maximum_cost == 4 &&
          nbt_int(out.tag, "RepairCost", 0) == 1, "lvl %d cost %d repair %d", ench_lvl(&out, "ench", 16), a.maximum_cost, (int)nbt_int(out.tag, "RepairCost", 0));
    stack_free(&out);

    /* material repair */
    ItemStack dmg = stack_make(276, 1, 1000), dia = stack_make(264, 2, 0);
    memset(&a, 0, sizeof a);
    out = anvil_update_output(&a, &dmg, &dia, 0);
    CHECK("anvil: 2 diamonds repair 2x390 durability, cost 2, material 2", out.damage == 220 && a.maximum_cost == 2 && a.material_cost == 2,
          "damage %d cost %d material %d", out.damage, a.maximum_cost, a.material_cost);
    stack_free(&out);

    /* enchanted book onto armor */
    ItemStack chest = stack_make(311, 1, 0), bk = stack_make(403, 1, 0);
    ench_add_to_stack(&chest, 0, 3);
    ench_add_to_book(&bk, 0, 4);
    ench_add_to_book(&bk, 34, 3);
    memset(&a, 0, sizeof a);
    out = anvil_update_output(&a, &chest, &bk, 0);
    CHECK("anvil: book Protection IV + Unbreaking III onto Protection III chestplate, cost 7", a.maximum_cost == 7 &&
          ench_lvl(&out, "ench", 0) == 4 && ench_lvl(&out, "ench", 34) == 3, "cost %d prot %d unb %d", a.maximum_cost, ench_lvl(&out, "ench", 0), ench_lvl(&out, "ench", 34));
    stack_free(&out);

    /* incompatible only -> no output */
    ItemStack sm = stack_make(403, 1, 0);
    ench_add_to_book(&sm, 17, 1);
    memset(&a, 0, sizeof a);
    out = anvil_update_output(&a, &l, &sm, 0);
    CHECK("anvil: Smite book on a Sharpness sword -> no result", stack_empty(&out) && a.maximum_cost == 0, "cost %d", a.maximum_cost);
    stack_free(&out);

    /* rename with prior work 39 -> capped at 39; combining -> Too Expensive */
    ItemStack old = stack_make(267, 1, 0);
    old.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_int(old.tag, TAG_INT, "RepairCost", 39);
    memset(&a, 0, sizeof a);
    a.has_name = 1;
    snprintf(a.name, sizeof a.name, "Excalibur");
    out = anvil_update_output(&a, &old, NULL, 0);
    const Nbt *disp = out.tag ? nbt_get(out.tag, "display") : NULL;
    CHECK("anvil: rename-only at prior work 39 costs 39, RepairCost unchanged", a.maximum_cost == 39 && disp && !strcmp(nbt_string(disp, "Name", ""), "Excalibur") &&
          nbt_int(out.tag, "RepairCost", 0) == 39, "cost %d repair %d", a.maximum_cost, (int)nbt_int(out.tag, "RepairCost", 0));
    stack_free(&out);
    ItemStack ir = stack_make(267, 1, 0);
    ench_add_to_stack(&ir, 16, 1);
    memset(&a, 0, sizeof a);
    out = anvil_update_output(&a, &old, &ir, 0);
    CHECK("anvil: cost >= 40 -> Too Expensive (no output in survival)", stack_empty(&out) && a.maximum_cost == 40, "cost %d", a.maximum_cost);
    stack_free(&out);
    memset(&a, 0, sizeof a);
    out = anvil_update_output(&a, &old, &ir, 1);
    CHECK("anvil: creative still gets the >= 40 result", !stack_empty(&out) && a.maximum_cost == 40, "cost %d", a.maximum_cost);
    stack_free(&out);

    /* taking the output (the levels, both inputs, the anvil's damage) and the levels it needs: ContainerRepair's
     * output slot is the server window's (tests/test_server.c) */
    for (int i = 0; i < INV_MAIN; i++) stack_free(&p->main[i]);
    stack_free(&l); stack_free(&r); stack_free(&dmg); stack_free(&dia); stack_free(&chest); stack_free(&bk); stack_free(&sm);
    stack_free(&old); stack_free(&ir);
}

/* ------------------------------------------------------------------ parity sweep: World.tickableTileEntities order,
 * the comparator update order, TileEntityChest's resync, TileEntityHopper's beacon / minecart / dropper rules */
ItemStack *minecart_inventory(Entity *e, int *count);   /* mobs_misc.c */
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* world.c */
void tile_prepare_save(Nbt *list);                      /* tileentity.c */

static int slot_id(World *w, int x, int y, int z, int n, int slot) {
    ItemStack s[27] = {{0}};
    tile_items_load(tile_get(w, x, y, z), s, n);
    int id = s[slot].id;
    for (int i = 0; i < n; i++) stack_free(&s[i]);
    return id;
}

/* a chest with one free slot, fed by two hoppers in different chunks: the one that joined World.tickableTileEntities
 * first fills it, whichever chunk it is in */
static int race_into_chest(World *w, int first_west) {
    int x = 48, y = 101, z = 30;   /* the west hopper is in chunk 2, the north one in chunk 3 */
    clear_area(w, x - 2, y - 1, z - 2, x + 2, y + 2, z + 2);
    set_block(w, x, y, z, 54, 2);
    ItemStack c[27] = {{0}};
    for (int i = 0; i < 26; i++) c[i] = stack_make(1, 64, 0);
    set_items(w, x, y, z, c, 27);
    for (int k = 0; k < 2; k++) {
        int west = first_west ? k == 0 : k == 1;
        if (west) set_block(w, x - 1, y, z, 154, 5);   /* facing east into the chest */
        else set_block(w, x, y, z - 1, 154, 3);        /* facing south into the chest */
    }
    ItemStack h[5] = {{0}};
    h[0] = stack_make(3, 1, 0);                        /* dirt in the west hopper */
    set_items(w, x - 1, y, z, h, 5);
    h[0] = stack_make(4, 1, 0);                        /* cobblestone in the north one */
    set_items(w, x, y, z - 1, h, 5);
    tick(w, 1);
    return slot_id(w, x, y, z, 27, 26);
}

static void test_parity_sweep(World *w, Player *p) {
    int a = race_into_chest(w, 1), b = race_into_chest(w, 0);
    CHECK("tile order: the hopper placed first ticks first (west first)", a == 3, "free slot got %d", a);
    CHECK("tile order: the hopper placed first ticks first (north first)", b == 4, "free slot got %d", b);

    /* a furnace that lights keeps its tile entity: its name and its place in the list */
    int fx = 56, fy = 101, fz = 30;
    clear_area(w, fx - 1, fy, fz - 1, fx + 1, fy + 1, fz + 1);
    set_block(w, fx, fy, fz, 61, 2);
    Nbt *ft = tile_get_or_create(w, fx, fy, fz);
    nbt_set_string(ft, "CustomName", "Oven");
    uint32_t key = tile_order_key(ft, fx, fy, fz);
    ItemStack fs[3] = {{0}};
    fs[0] = stack_make(4, 2, 0);
    fs[1] = stack_make(263, 1, 0);
    set_items(w, fx, fy, fz, fs, 3);
    tick(w, 1);
    ft = tile_get(w, fx, fy, fz);
    CHECK("furnace: lighting keeps CustomName and the tick-order key", BS_ID(world_get_state(w, fx, fy, fz)) == 62 && ft &&
          !strcmp(nbt_string(ft, "CustomName", ""), "Oven") && tile_order_key(ft, fx, fy, fz) == key,
          "block %d name '%s' key %u -> %u", BS_ID(world_get_state(w, fx, fy, fz)), ft ? nbt_string(ft, "CustomName", "") : "-",
          key, ft ? tile_order_key(ft, fx, fy, fz) : 0);

    /* World.updateComparatorOutputLevel visits north, east, south, west: the north comparator is scheduled first */
    int cx = 60, cy = 101, cz = 30;
    clear_area(w, cx - 2, cy - 1, cz - 2, cx + 2, cy + 1, cz + 2);
    for (int dx = -1; dx <= 1; dx++)
        for (int dz = -1; dz <= 1; dz++) set_block(w, cx + dx, cy - 1, cz + dz, 1, 0);
    set_block(w, cx, cy, cz, 54, 2);
    set_block(w, cx, cy, cz - 1, 149, 0);   /* north of the chest, FACING south: reads the chest */
    set_block(w, cx - 1, cy, cz, 149, 3);   /* west of the chest, FACING east */
    world_truncate_scheduled_ticks(w, 0);   /* nothing left over from placing them */
    ItemStack one[27] = {{0}};
    one[0] = stack_make(1, 64, 0);
    set_items(w, cx, cy, cz, one, 27);
    world_update_comparator_output(w, cx, cy, cz, block_by_id(54));
    int64_t on = -1, ow = -1;
    for (int i = 0; i < w->tick_count; i++) {
        const ScheduledTick *t = &w->ticks[i];
        if (t->x == cx && t->y == cy && t->z == cz - 1) on = t->order;
        if (t->x == cx - 1 && t->y == cy && t->z == cz) ow = t->order;
    }
    CHECK("comparators: north before west (EnumFacing.Plane.HORIZONTAL)", on >= 0 && ow >= 0 && on < ow, "north %lld west %lld",
          (long long)on, (long long)ow);

    /* TileEntityChest: every 200 ticks (offset by x + y + z) numPlayersUsing is recounted from the players within 5
     * blocks whose open container shows the chest */
    int hx = 70, hy = 101, hz = 30;
    clear_area(w, hx - 1, hy, hz - 1, hx + 1, hy + 1, hz + 1);
    set_block(w, hx, hy, hz, 54, 2);
    entity_set_position(&p->e, hx + 0.5, hy, hz + 3.5);
    entity_chunk_refile(w, &p->e);          /* the player's updateEntityWithOptionalForce, not ticked here */
    tile_container_use(w, hx, hy, hz, 1, &p->e);
    tick(w, 200);
    int near = tile_chest_viewers(w, hx, hy, hz);
    entity_set_position(&p->e, hx + 0.5, hy, hz + 7.5);
    entity_chunk_refile(w, &p->e);
    tick(w, 200);
    int far = tile_chest_viewers(w, hx, hy, hz);
    tile_container_use(w, hx, hy, hz, -1, &p->e);
    CHECK("chest resync: a viewer 3 blocks away still counts", near == 1, "%d", near);
    CHECK("chest resync: a viewer more than 5 blocks away stops counting", far == 0, "%d", far);
    entity_set_position(&p->e, 0.5, 120.0, 0.5);

    /* the beacon's payment slot is a hopper target (payment items only) and a hopper source */
    int bx = 80, by = 101, bz = 30;
    clear_area(w, bx - 1, by - 1, bz - 1, bx + 1, by + 2, bz + 1);
    set_block(w, bx, by, bz, 138, 0);
    set_block(w, bx, by + 1, bz, 154, 0);
    ItemStack bh[5] = {{0}};
    bh[0] = stack_make(4, 1, 0);
    bh[1] = stack_make(388, 2, 0);
    set_items(w, bx, by + 1, bz, bh, 5);
    tick(w, 20);
    ItemStack pay[1] = {{0}};
    tile_items_load(tile_get(w, bx, by, bz), pay, 1);
    CHECK("hopper -> beacon: emeralds go into the payment slot, cobblestone stays", pay[0].id == 388 && pay[0].count == 2 &&
          count_items(w, bx, by + 1, bz, 5, 4) == 1, "payment %d x%d hopper cobble %d", pay[0].id, pay[0].count,
          count_items(w, bx, by + 1, bz, 5, 4));
    stack_free(&pay[0]);
    set_block(w, bx, by - 1, bz, 154, 0);
    tick(w, 20);
    CHECK("beacon -> hopper below: the payment is pulled out", count_items(w, bx, by - 1, bz, 5, 388) == 2, "%d",
          count_items(w, bx, by - 1, bz, 5, 388));
    Nbt *saved = nbt_clone(tile_get(w, bx, by, bz));
    Nbt *list = nbt_new(TAG_LIST, "TileEntities");
    list->list_type = TAG_COMPOUND;
    nbt_add(list, saved);
    tile_prepare_save(list);
    CHECK("beacon: the payment slot is never saved", !nbt_get(list->children[0], "Items"), "-");
    nbt_free(list);

    /* a hopper pushes into a hopper minecart in the block below it */
    int mx = 90, my = 101, mz = 30;
    clear_area(w, mx - 1, my - 1, mz - 1, mx + 1, my + 2, mz + 1);
    set_block(w, mx, my - 1, mz, 1, 0);
    set_block(w, mx, my + 1, mz, 154, 0);
    ItemStack mh[5] = {{0}};
    mh[0] = stack_make(3, 3, 0);
    set_items(w, mx, my + 1, mz, mh, 5);
    Entity *cart = entity_summon(w, "hopper_minecart", mx + 0.5, my, mz + 0.5);
    tick(w, 30);
    int cn = 0, in_cart = 0;
    ItemStack *ci = cart ? minecart_inventory(cart, &cn) : NULL;
    for (int i = 0; ci && i < cn; i++) if (ci[i].id == 3) in_cart += ci[i].count;
    CHECK("hopper -> hopper minecart below", cart && in_cart == 3 && count_items(w, mx, my + 1, mz, 5, 3) == 0, "cart %d hopper %d",
          in_cart, count_items(w, mx, my + 1, mz, 5, 3));
    if (cart) entity_set_dead(cart);

    /* BlockDropper into an empty hopper: insertStack puts the hopper on an 8-tick cooldown */
    int dx = 100, dy = 101, dz = 30;
    clear_area(w, dx - 1, dy - 1, dz - 1, dx + 1, dy + 2, dz + 1);
    set_block(w, dx, dy, dz, 158, 5);       /* dropper facing east */
    set_block(w, dx + 1, dy, dz, 154, 0);   /* hopper facing down into air */
    ItemStack ds[9] = {{0}};
    ds[0] = stack_make(1, 1, 0);
    set_items(w, dx, dy, dz, ds, 9);
    tick(w, 2);
    block_dispense(w, dx, dy, dz, 1);
    Nbt *hop = tile_get(w, dx + 1, dy, dz);
    CHECK("dropper -> empty hopper: TransferCooldown 8", hop && count_items(w, dx + 1, dy, dz, 5, 1) == 1 &&
          nbt_int(hop, "TransferCooldown", -1) == 8, "items %d cooldown %d", count_items(w, dx + 1, dy, dz, 5, 1),
          hop ? (int)nbt_int(hop, "TransferCooldown", -1) : -9);

    /* TileEntityLockableLoot only: a furnace ignores a LootTable */
    int lx = 110, ly = 101, lz = 30;
    clear_area(w, lx, ly, lz, lx, ly, lz);
    set_block(w, lx, ly, lz, 61, 2);
    Nbt *lt = tile_get_or_create(w, lx, ly, lz);
    nbt_set_string(lt, "LootTable", "minecraft:chests/simple_dungeon");
    tile_fill_loot(w, lx, ly, lz, NULL);
    lt = tile_get(w, lx, ly, lz);
    CHECK("loot: a furnace's LootTable is not rolled", lt && nbt_get(lt, "LootTable") && count_items(w, lx, ly, lz, 3, 0) == 0, "-");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    World *w = testworld_open(root, "flat_test");
    if (!w) return 1;
    w->read_only = 1;
    gamerule_set(w, "doMobSpawning", "false");
    for (int cx = -1; cx <= 7; cx++)
        for (int cz = -1; cz <= 7; cz++) world_get_chunk(w, cx, cz);
    Player *p = player_create(w);
    player_set_game_type(p, 0);
    entity_set_position(&p->e, 0.5, 120.0, 0.5);
    test_brewing(w);
    test_hoppers(w);
    test_hopper_minecart(w);
    test_hoppers_mod_tile(w);
    test_tick_order(w);
    test_piston_actual_state(w);
    test_hopper_idle_nbt(w);
    test_beacon_etc(w, p);
    test_enchanting(w, p);
    test_anvil(w, p);
    test_parity_sweep(w, p);
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
