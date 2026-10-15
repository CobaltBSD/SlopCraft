/* test_dispense.c - headless checks for dispense.c (BlockDispenser.dispense / BlockDropper.dispense and the
 * IBehaviorDispenseItem registry) and for the entity-query gaps that were filled in the blocks_*.c family:
 * TileEntityDispenser.getDispenseSlot against a hand-computed java.util.Random sequence, arrow / default item /
 * TNT / spawn egg / bucket fill + empty / boat behaviours, the dropper's "insert into the facing inventory else
 * eject" rule, BlockButton.checkPressed arrow detection and BlockFarmland.turnToDirt pushing entities out.
 * World: flat_test, the generated superflat world declared in tests/testworlds.h, opened read-only - never
 * 1.12.2/saves. It is created on demand; tools/testworlds.sh makes the whole of build/testgame.
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_dispense.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_dispense.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_dispense.exe ..
 */
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/crafting.h"
#include "testworlds.h"
#include "../src/dispense.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
void block_farmland_turn_to_dirt(World *w, int x, int y, int z);

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-62s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

enum { B_DISPENSER = 23, B_DROPPER = 158, B_CHEST = 54, B_WOODEN_BUTTON = 143, B_STONE = 1, B_WATER = 9,
       B_FARMLAND = 60, B_FIRE = 51 };
enum { IT_STICK = 280, IT_ARROW = 262, IT_BUCKET = 325, IT_WATER_BUCKET = 326, IT_SPAWN_EGG = 383,
       IT_FLINT_AND_STEEL = 259, IT_TNT = 46 };

/* ------------------------------------------------------------------ world helpers */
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

static ItemStack get_item(World *w, int x, int y, int z, int n, int slot) {
    ItemStack s[27] = {{0}};
    tile_items_load(tile_get(w, x, y, z), s, n);
    ItemStack out = s[slot];
    memset(&s[slot], 0, sizeof s[slot]);
    for (int i = 0; i < n; i++) stack_free(&s[i]);
    return out;
}

/* dispenser / dropper facing east at (x,y,z), TRIGGERED false */
static void place_dispenser(World *w, int x, int y, int z, int id, Facing f) {
    const Block *b = block_by_id(id);
    world_set_state(w, x, y, z, bs_with(bs_with(b->default_state, &PROP_FACING, f), &PROP_TRIGGERED, 0), 2);
}

static Entity *only_new_entity(World *w, EntityKind kind) {
    Entity *found = NULL;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != kind || e->player) continue;
        if (found) return NULL;   /* more than one */
        found = e;
    }
    return found;
}

static void reset_entities(World *w) { world_free_entities(w); }

/* ------------------------------------------------------------------ getDispenseSlot */
/* Hand-computed java.util.Random: seed 1234, non-empty slots {0,3,7}, five consecutive getDispenseSlot calls.
 * Each call draws nextInt(1), nextInt(2), nextInt(3) (nextInt is skipped for empty slots) and keeps the last
 * slot whose draw was 0; nextInt(1) is always 0, so slot 0 is always the starting candidate.
 * seed=1234 -> 3, 7, 7, 3, 3. A dispenser whose slots are all empty returns -1 without drawing. */
static void test_slot_rng(void) {
    ItemStack slots[9] = {{0}};
    slots[0] = stack_make(IT_STICK, 1, 0);
    slots[3] = stack_make(IT_STICK, 1, 0);
    slots[7] = stack_make(IT_STICK, 1, 0);
    static const int expect[5] = {3, 7, 7, 3, 3};
    dispense_seed_rng(1234);
    int got[5];
    for (int i = 0; i < 5; i++) got[i] = dispense_pick_slot(slots, 9);
    CHECK("getDispenseSlot: seed 1234 slots {0,3,7} -> 3,7,7,3,3",
          !memcmp(got, expect, sizeof expect), "got %d,%d,%d,%d,%d", got[0], got[1], got[2], got[3], got[4]);
    for (int i = 0; i < 9; i++) stack_free(&slots[i]);

    ItemStack one[9] = {{0}};
    one[4] = stack_make(IT_STICK, 1, 0);
    dispense_seed_rng(99);
    int n = dispense_pick_slot(one, 9);
    CHECK("getDispenseSlot: a single filled slot is always picked", n == 4, "got %d", n);
    stack_free(&one[4]);

    ItemStack empty[9] = {{0}};
    CHECK("getDispenseSlot: all slots empty -> -1", dispense_pick_slot(empty, 9) == -1, "");
}

/* ------------------------------------------------------------------ arrow */
/* BehaviorProjectileDispense: shoot(facing.x, facing.y + 0.1, facing.z, 1.1f, 6.0f) from getDispensePosition. */
static void test_arrow(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    place_dispenser(w, x, y, z, B_DISPENSER, FACE_EAST);
    ItemStack s[9] = {{0}};
    s[0] = stack_make(IT_ARROW, 3, 0);
    set_items(w, x, y, z, s, 9);
    dispense_seed_rng(1);
    jr_seed(&w->rand, 5555);

    block_dispense(w, x, y, z, 0);

    Entity *a = only_new_entity(w, ENT_ARROW);
    CHECK("arrow: exactly one arrow entity spawned", a != NULL, "");
    if (!a) return;
    CHECK("arrow: spawned at getDispensePosition (x + 0.5 + 0.7)",
          fabs(a->posX - (x + 0.5 + 0.7)) < 1e-9 && fabs(a->posY - (y + 0.5)) < 1e-9 && fabs(a->posZ - (z + 0.5)) < 1e-9,
          "%.4f %.4f %.4f", a->posX, a->posY, a->posZ);
    /* The spread comes from the arrow's own Random, which vanilla creates unseeded (Entity.rand = new Random()), so
     * the exact motion is not reproducible; check the shot instead: the ideal direction (1, 0.1, 0) normalised times
     * 1.1, plus Gaussian noise of sigma 0.0075 * 6.0 * 1.1 = 0.0495 per axis (6 sigma bound). */
    double mx = a->motionX, my = a->motionY, mz = a->motionZ;
    double ilen = sqrt(1.0 + (double)0.1f * (double)0.1f);
    double ix = 1.1 / ilen, iy = (double)0.1f * 1.1 / ilen;
    CHECK("arrow: vanilla velocity 1.1 with 6.0 inaccuracy",
          fabs(mx - ix) < 0.297 && fabs(my - iy) < 0.297 && fabs(mz) < 0.297 && (mx != ix || my != iy || mz != 0.0),
          "got %.6f/%.6f/%.6f ideal %.6f/%.6f/0", mx, my, mz, ix, iy);
    double speed = sqrt(mx * mx + my * my + mz * mz);
    CHECK("arrow: speed is about 1.1 and points east", speed > 0.8 && speed < 1.4 && mx > 0.8, "speed %.4f", speed);
    ItemStack left = get_item(w, x, y, z, 9, 0);
    CHECK("arrow: the dispensed stack shrinks by one", left.id == IT_ARROW && left.count == 2, "count %d", left.count);
    stack_free(&left);
}

/* ------------------------------------------------------------------ default behaviour */
static void test_default_item(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    place_dispenser(w, x, y, z, B_DISPENSER, FACE_EAST);
    ItemStack s[9] = {{0}};
    s[4] = stack_make(IT_STICK, 5, 0);
    set_items(w, x, y, z, s, 9);
    dispense_seed_rng(7);
    block_dispense(w, x, y, z, 0);

    Entity *it = only_new_entity(w, ENT_ITEM);
    CHECK("default dispense: one item entity ejected", it != NULL, "");
    if (!it) return;
    CHECK("default dispense: single item, ejected east, motionY about 0.2",
          it->item.id == IT_STICK && it->item.count == 1 && it->motionX > 0.1 && it->motionX < 0.35 &&
          fabs(it->motionY - 0.2) < 0.1 && fabs(it->motionZ) < 0.1,
          "count %d m=%.3f/%.3f/%.3f", it->item.count, it->motionX, it->motionY, it->motionZ);
    CHECK("default dispense: y lowered by 0.15625 for a horizontal facing",
          fabs(it->posY - (y + 0.5 - 0.15625)) < 1e-9, "%.5f", it->posY);
    ItemStack left = get_item(w, x, y, z, 9, 4);
    CHECK("default dispense: slot shrinks by one", left.count == 4, "count %d", left.count);
    stack_free(&left);
}

/* ------------------------------------------------------------------ dropper */
static void test_dropper(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    place_dispenser(w, x, y, z, B_DROPPER, FACE_EAST);
    set_block(w, x + 1, y, z, B_CHEST, 2);
    ItemStack s[9] = {{0}};
    s[0] = stack_make(IT_STICK, 3, 0);
    set_items(w, x, y, z, s, 9);
    ItemStack c[27] = {{0}};
    set_items(w, x + 1, y, z, c, 27);
    dispense_seed_rng(3);

    block_dispense(w, x, y, z, 1);

    ItemStack in_chest = get_item(w, x + 1, y, z, 27, 0);
    ItemStack left = get_item(w, x, y, z, 9, 0);
    CHECK("dropper: one item pushed into the chest in front",
          in_chest.id == IT_STICK && in_chest.count == 1, "id %d count %d", in_chest.id, in_chest.count);
    CHECK("dropper: source slot shrinks by one", left.id == IT_STICK && left.count == 2, "count %d", left.count);
    CHECK("dropper: nothing is ejected when an inventory accepted the item",
          only_new_entity(w, ENT_ITEM) == NULL, "");
    stack_free(&in_chest);
    stack_free(&left);

    /* no inventory in front: BehaviorDefaultDispenseItem (breaking the chest drops its contents, so clear first) */
    clear_area(w, x + 1, y, z, x + 3, y + 2, z);
    reset_entities(w);
    dispense_seed_rng(3);
    block_dispense(w, x, y, z, 1);
    Entity *it = only_new_entity(w, ENT_ITEM);
    CHECK("dropper: ejects the item when there is no inventory", it != NULL && it->item.id == IT_STICK, "");
    left = get_item(w, x, y, z, 9, 0);
    CHECK("dropper: source slot shrinks again", left.count == 1, "count %d", left.count);
    stack_free(&left);
}

/* ------------------------------------------------------------------ buckets */
static void test_buckets(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    place_dispenser(w, x, y, z, B_DISPENSER, FACE_EAST);
    ItemStack s[9] = {{0}};
    s[0] = stack_make(IT_WATER_BUCKET, 1, 0);
    set_items(w, x, y, z, s, 9);
    dispense_seed_rng(11);
    block_dispense(w, x, y, z, 0);

    int placed = BS_ID(world_get_state(w, x + 1, y, z));
    ItemStack left = get_item(w, x, y, z, 9, 0);
    CHECK("water bucket: places a water source in front", placed == B_WATER || placed == 8, "block %d", placed);
    CHECK("water bucket: the slot becomes an empty bucket", left.id == IT_BUCKET && left.count == 1,
          "id %d count %d", left.id, left.count);
    stack_free(&left);

    /* empty bucket picks the source back up */
    world_set_state(w, x + 1, y, z, block_state_from_legacy(B_WATER, 0), 2);
    ItemStack s2[9] = {{0}};
    s2[0] = stack_make(IT_BUCKET, 1, 0);
    set_items(w, x, y, z, s2, 9);
    dispense_seed_rng(11);
    block_dispense(w, x, y, z, 0);
    left = get_item(w, x, y, z, 9, 0);
    CHECK("empty bucket: picks up the source block", world_is_air(w, x + 1, y, z), "block %d",
          BS_ID(world_get_state(w, x + 1, y, z)));
    CHECK("empty bucket: the slot becomes a water bucket", left.id == IT_WATER_BUCKET && left.count == 1,
          "id %d count %d", left.id, left.count);
    stack_free(&left);

    /* a stack of two buckets: one fills, the filled bucket goes to a free slot */
    world_set_state(w, x + 1, y, z, block_state_from_legacy(B_WATER, 0), 2);
    ItemStack s3[9] = {{0}};
    s3[0] = stack_make(IT_BUCKET, 2, 0);
    set_items(w, x, y, z, s3, 9);
    dispense_seed_rng(11);
    block_dispense(w, x, y, z, 0);
    ItemStack a0 = get_item(w, x, y, z, 9, 0), a1 = get_item(w, x, y, z, 9, 1);
    CHECK("empty bucket: a stack of 2 leaves 1 bucket and adds a water bucket",
          a0.id == IT_BUCKET && a0.count == 1 && a1.id == IT_WATER_BUCKET && a1.count == 1,
          "slot0 %d x%d slot1 %d x%d", a0.id, a0.count, a1.id, a1.count);
    stack_free(&a0);
    stack_free(&a1);
}

/* ------------------------------------------------------------------ spawn egg / TNT */
static void test_spawn_egg_and_tnt(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    place_dispenser(w, x, y, z, B_DISPENSER, FACE_EAST);
    ItemStack egg = stack_make(IT_SPAWN_EGG, 2, 0);
    egg.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *et = nbt_add(egg.tag, nbt_new(TAG_COMPOUND, "EntityTag"));
    nbt_set_string(et, "id", "minecraft:pig");
    ItemStack s[9] = {{0}};
    s[0] = egg;
    set_items(w, x, y, z, s, 9);
    dispense_seed_rng(21);
    block_dispense(w, x, y, z, 0);

    Entity *pig = NULL;
    for (int i = 0; i < world_entity_count(w); i++)
        if (entity_is_type(world_entity_at(w, i), "pig")) pig = world_entity_at(w, i);
    CHECK("spawn egg: a pig is spawned one block in front", pig != NULL, "");
    if (pig)
        CHECK("spawn egg: at (x + 1 + 0.5, (float)y + 0.2f, z + 0.5)",
              fabs(pig->posX - (x + 1 + 0.5)) < 1e-9 && fabs(pig->posY - (double)((float)y + 0.2f)) < 1e-9 &&
              fabs(pig->posZ - (z + 0.5)) < 1e-9, "%.6f %.6f %.6f", pig->posX, pig->posY, pig->posZ);
    ItemStack left = get_item(w, x, y, z, 9, 0);
    CHECK("spawn egg: the stack shrinks by one", left.id == IT_SPAWN_EGG && left.count == 1, "count %d", left.count);
    stack_free(&left);

    reset_entities(w);
    ItemStack s2[9] = {{0}};
    s2[0] = stack_make(IT_TNT, 2, 0);
    set_items(w, x, y, z, s2, 9);
    dispense_seed_rng(22);
    block_dispense(w, x, y, z, 0);
    Entity *tnt = only_new_entity(w, ENT_TNT);
    CHECK("tnt: primed tnt spawned at the block in front, fuse 80",
          tnt && fabs(tnt->posX - (x + 1.5)) < 1e-9 && fabs(tnt->posY - y) < 1e-9 && tnt->fuse == 80,
          "%s", tnt ? "pos/fuse mismatch or ok" : "no entity");
    left = get_item(w, x, y, z, 9, 0);
    CHECK("tnt: the stack shrinks by one", left.count == 1, "count %d", left.count);
    stack_free(&left);
}

/* ------------------------------------------------------------------ flint and steel */
static void test_flint_and_steel(World *w) {
    int x = 8, y = 101, z = 8;
    clear_area(w, x - 1, y - 1, z - 1, x + 3, y + 2, z + 1);
    reset_entities(w);
    set_block(w, x + 1, y - 1, z, B_STONE, 0);
    place_dispenser(w, x, y, z, B_DISPENSER, FACE_EAST);
    ItemStack s[9] = {{0}};
    s[0] = stack_make(IT_FLINT_AND_STEEL, 1, 0);
    set_items(w, x, y, z, s, 9);
    dispense_seed_rng(31);
    block_dispense(w, x, y, z, 0);
    CHECK("flint and steel: lights a fire in front", BS_ID(world_get_state(w, x + 1, y, z)) == B_FIRE,
          "block %d", BS_ID(world_get_state(w, x + 1, y, z)));
    ItemStack left = get_item(w, x, y, z, 9, 0);
    CHECK("flint and steel: takes one point of damage", left.id == IT_FLINT_AND_STEEL && left.damage == 1,
          "damage %d", left.damage);
    stack_free(&left);
    clear_area(w, x + 1, y, z, x + 1, y, z);
}

/* ------------------------------------------------------------------ BlockButton.checkPressed */
static void test_button_arrow(World *w) {
    int x = 10, y = 101, z = 10;
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 2, z + 1);
    reset_entities(w);
    set_block(w, x, y - 1, z, B_STONE, 0);
    const Block *b = block_by_id(B_WOODEN_BUTTON);
    BState s = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_UP), &PROP_POWERED, 0);
    world_set_state(w, x, y, z, s, 2);

    Entity *arrow = entity_create_by_name(w, "arrow");
    entity_set_position(arrow, x + 0.5, y + 0.02, z + 0.5);
    world_add_entity(w, arrow);

    s = world_get_state(w, x, y, z);
    b->cls->on_entity_collision(b, w, x, y, z, s, arrow);
    CHECK("button: an arrow inside the button presses it",
          bs_get(world_get_state(w, x, y, z), &PROP_POWERED) == 1, "powered %d",
          bs_get(world_get_state(w, x, y, z), &PROP_POWERED));

    /* removing the arrow releases it on the next scheduled tick */
    entity_set_dead(arrow);
    world_remove_dead_entities(w);
    s = world_get_state(w, x, y, z);
    b->cls->update_tick(b, w, x, y, z, s, &w->rand);
    CHECK("button: releases once the arrow is gone",
          bs_get(world_get_state(w, x, y, z), &PROP_POWERED) == 0, "powered %d",
          bs_get(world_get_state(w, x, y, z), &PROP_POWERED));
}

/* ------------------------------------------------------------------ BlockFarmland.turnToDirt */
static void test_farmland_push(World *w) {
    int x = 12, y = 101, z = 12;
    clear_area(w, x - 1, y - 1, z - 1, x + 1, y + 2, z + 1);
    reset_entities(w);
    set_block(w, x, y, z, B_FARMLAND, 0);
    Entity *pig = entity_summon(w, "pig", x + 0.5, y + 0.9375, z + 0.5);
    CHECK("farmland: test pig spawned", pig != NULL, "");
    if (!pig) return;
    double before = pig->posY;
    block_farmland_turn_to_dirt(w, x, y, z);
    CHECK("farmland: turns to dirt", BS_ID(world_get_state(w, x, y, z)) == 3, "block %d",
          BS_ID(world_get_state(w, x, y, z)));
    CHECK("farmland: an entity in the top slice is pushed up out of the block",
          fabs(pig->posY - (before + 0.0625 + 0.001)) < 1e-9, "%.5f -> %.5f", before, pig->posY);
}

/* ------------------------------------------------------------------ */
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
    if (!w->info.game_rules) w->info.game_rules = nbt_new(TAG_COMPOUND, "GameRules");
    nbt_set_string(w->info.game_rules, "doMobSpawning", "false");
    for (int cx = -1; cx <= 3; cx++)
        for (int cz = -1; cz <= 3; cz++) world_get_chunk(w, cx, cz);

    test_slot_rng();
    test_arrow(w);
    test_default_item(w);
    test_dropper(w);
    test_buckets(w);
    test_spawn_egg_and_tnt(w);
    test_flint_and_steel(w);
    test_button_arrow(w);
    test_farmland_push(w);

    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
