/* test_items.c - headless checks for the items / crafting / loot domain (item.c, crafting.c, loot.c):
 *   item table values against Item.registerItems / ItemArmor / ToolMaterial (stack sizes, durability, subtypes,
 *   enchantability, food), every dynamic IRecipe (armor dyes, fireworks, tipped arrows, banner duplicate / add
 *   pattern, shield decoration, shulker box colouring, repair) with hand-computed results, JSON shaped (incl.
 *   mirrored) and shapeless matching, and loot tables drawn against an independent java.util.Random reference
 *   (gameplay/fishing/fish, chests/igloo_chest), enchant_with_levels / enchant_randomly, LootTable.fillInventory.
 * Usage: test_items [root]   (root = directory containing assets; default "..")
 * Build (Git Bash, project root, after make):
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_items.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_items.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && (cd build && ./test_items.exe ..) */
#include "../src/item.h"
#include "../src/entity.h"
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/crafting.h"
#include "../src/gui_enchant.h"
#include "../src/enchant.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int   item_enchantability(const Item *it);
int   stack_food_heal(const ItemStack *s);
float stack_food_saturation(const ItemStack *s);
int   crafting_recipe_exists(const char *name);
void  i18n_load(const char *lang);
int   gui_item_tooltip_lines(const ItemStack *st, char out[][256], int max);

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-64s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

/* ------------------------------------------------------------------ independent java.util.Random */
typedef struct { uint64_t s; } JR;
static void jr_init(JR *r, int64_t seed) { r->s = ((uint64_t)seed ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1); }
static int32_t jnext(JR *r, int bits) {
    r->s = (r->s * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
    return (int32_t)(int64_t)(r->s >> (48 - bits));
}
static int32_t jint(JR *r, int32_t bound) {
    if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)jnext(r, 31)) >> 31);
    int32_t bits, val;
    do { bits = jnext(r, 31); val = bits % bound; } while (bits - val + (bound - 1) < 0);
    return val;
}
static int jgetint(JR *r, int lo, int hi) { return lo >= hi ? lo : jint(r, hi - lo + 1) + lo; }

/* ------------------------------------------------------------------ helpers */
static int id_of(const char *name) { const Item *it = item_by_name(name); return it ? it->id : -1; }
static ItemStack mk(const char *name, int count, int dmg) { return stack_make(id_of(name), count, dmg); }
static void free_grid(ItemStack *g, int n) { for (int i = 0; i < n; i++) stack_free(&g[i]); }
static const Nbt *sub(const ItemStack *s, const char *name) { return s->tag ? nbt_get(s->tag, name) : NULL; }
static Nbt *banner_tag(int ncount) {
    Nbt *tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *bet = nbt_add(tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
    Nbt *list = nbt_add(bet, nbt_new(TAG_LIST, "Patterns"));
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < ncount; i++) {
        Nbt *p = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(p, "Pattern", "bs");
        nbt_set_int(p, TAG_INT, "Color", 1);
        nbt_add(list, p);
    }
    return tag;
}

/* ------------------------------------------------------------------ item table */
static void test_item_table(void) {
    static const struct { const char *name; int stack, dmg, sub; } T[] = {
        {"iron_shovel", 1, 250, 0}, {"golden_pickaxe", 1, 32, 0}, {"diamond_sword", 1, 1561, 0}, {"wooden_hoe", 1, 59, 0},
        {"bow", 1, 384, 0}, {"shield", 1, 336, 0}, {"elytra", 1, 432, 0}, {"fishing_rod", 1, 64, 0},
        {"carrot_on_a_stick", 1, 25, 0}, {"flint_and_steel", 1, 64, 0}, {"shears", 1, 238, 0},
        {"diamond_helmet", 1, 363, 0}, {"leather_boots", 1, 65, 0}, {"golden_chestplate", 1, 112, 0},
        {"chainmail_leggings", 1, 225, 0}, {"iron_boots", 1, 195, 0},
        {"sign", 16, 0, 0}, {"bucket", 16, 0, 0}, {"water_bucket", 1, 0, 0}, {"milk_bucket", 1, 0, 0},
        {"snowball", 16, 0, 0}, {"egg", 16, 0, 0}, {"ender_pearl", 16, 0, 0}, {"written_book", 16, 0, 0},
        {"writable_book", 1, 0, 0}, {"armor_stand", 16, 0, 0}, {"banner", 16, 0, 1}, {"cake", 1, 0, 0}, {"bed", 1, 0, 1},
        {"potion", 1, 0, 0}, {"splash_potion", 1, 0, 0}, {"lingering_potion", 1, 0, 0}, {"enchanted_book", 1, 0, 0},
        {"totem_of_undying", 1, 0, 0}, {"saddle", 1, 0, 0}, {"minecart", 1, 0, 0}, {"boat", 1, 0, 0},
        {"iron_horse_armor", 1, 0, 0}, {"record_13", 1, 0, 0}, {"knowledge_book", 1, 0, 0}, {"mushroom_stew", 1, 0, 0},
        {"rabbit_stew", 1, 0, 0}, {"beetroot_soup", 1, 0, 0}, {"dye", 64, 0, 1}, {"coal", 64, 0, 1},
        {"golden_apple", 64, 0, 1}, {"skull", 64, 0, 1}, {"fish", 64, 0, 1}, {"cooked_fish", 64, 0, 1},
        {"white_shulker_box", 1, 0, 0}, {"spawn_egg", 64, 0, 0}, {"tipped_arrow", 64, 0, 0}, {"filled_map", 64, 0, 1},
        {"wool", 64, 0, 1}, {"anvil", 64, 0, 1}, {"stone_slab", 64, 0, 1}, {"end_crystal", 64, 0, 0},
    };
    int bad = 0;
    char first[160] = "";
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        const Item *it = item_by_name(T[i].name);
        if (!it || it->max_stack != T[i].stack || it->max_damage != T[i].dmg || (it->has_subtypes != 0) != T[i].sub) {
            if (!bad++) snprintf(first, sizeof first, "%s: stack %d dmg %d sub %d", T[i].name, it ? it->max_stack : -1,
                                 it ? it->max_damage : -1, it ? it->has_subtypes : -1);
        }
    }
    CHECK("item table: stack size / durability / subtypes (57 items)", bad == 0, "%d bad %s", bad, first);
    CHECK("enchantability: book 1, fishing rod 1, bow 1",
          item_enchantability(item_by_name("book")) == 1 && item_enchantability(item_by_name("fishing_rod")) == 1 &&
          item_enchantability(item_by_name("bow")) == 1, "%d %d %d", item_enchantability(item_by_name("book")),
          item_enchantability(item_by_name("fishing_rod")), item_enchantability(item_by_name("bow")));
    /* Item.isDamageable is maxDamage > 0 && (!hasSubtypes || maxStackSize == 1): a mod's damageable item with
     * subtypes takes BREAKABLE enchantments (mending, unbreaking) as long as it does not stack */
    {
        Item *pick = (Item *)item_by_name("iron_pickaxe");
        int sub0 = pick->has_subtypes, stack0 = pick->max_stack;
        ItemStack ps = mk("iron_pickaxe", 1, 0);
        pick->has_subtypes = 1;
        int one = ench_can_apply(ENCH_MENDING, &ps);
        pick->max_stack = 16;
        int many = ench_can_apply(ENCH_MENDING, &ps);
        pick->has_subtypes = sub0;
        pick->max_stack = stack0;
        stack_free(&ps);
        CHECK("Item.isDamageable: subtypes and a stack of one still take mending; a stacking one does not", one && !many, "%d %d", one, many);
    }
    CHECK("enchantability: iron sword 14, gold helmet 25, stone hoe 0",
          item_enchantability(item_by_name("iron_sword")) == 14 && item_enchantability(item_by_name("golden_helmet")) == 25 &&
          item_enchantability(item_by_name("stone_hoe")) == 0, "");
    ItemStack salmon = mk("cooked_fish", 1, 1), stew = mk("rabbit_stew", 1, 0), gc = mk("golden_carrot", 1, 0);
    char nm[128];
    ItemStack pot = mk("potion", 1, 0);
    pot.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(pot.tag, "Potion", "minecraft:long_swiftness");
    item_display_name(&pot, nm, sizeof nm);
    CHECK("display name: long swiftness potion -> potion.effect.swiftness", !strcmp(nm, "potion.effect.swiftness") ||
          !strcmp(nm, "Potion of Swiftness"), "%s", nm);
    stack_free(&pot);
    ItemStack arrow = mk("tipped_arrow", 1, 0);
    item_display_name(&arrow, nm, sizeof nm);
    CHECK("display name: untagged tipped arrow -> tipped_arrow.effect.empty", !strcmp(nm, "tipped_arrow.effect.empty") ||
          !strcmp(nm, "Uncraftable Tipped Arrow"), "%s", nm);
    ItemStack ban = mk("banner", 1, 4);
    item_display_name(&ban, nm, sizeof nm);
    CHECK("display name: banner damage 4 -> item.banner.blue.name", !strcmp(nm, "item.banner.blue.name") || !strcmp(nm, "Blue Banner"), "%s", nm);
    CHECK("food: cooked salmon 6/0.8, rabbit stew 10/0.6, golden carrot 6/1.2",
          stack_food_heal(&salmon) == 6 && stack_food_saturation(&salmon) == 0.8f && stack_food_heal(&stew) == 10 &&
          stack_food_saturation(&stew) == 0.6f && stack_food_heal(&gc) == 6 && stack_food_saturation(&gc) == 1.2f, "");
}

/* ------------------------------------------------------------------ recipes */
static int craft(ItemStack *grid, int w, int h, ItemStack *out) { return crafting_find(grid, w, h, out); }

static void test_json_recipes(void) {
    ItemStack g[9] = {{0}}, out;
    g[0] = mk("planks", 1, 2);
    g[2] = mk("planks", 1, 2);   /* 2x2: planks stacked vertically = sticks */
    int r = craft(g, 2, 2, &out);
    CHECK("shaped: 2 planks in a column -> 4 sticks", r >= 0 && out.id == id_of("stick") && out.count == 4, "id %d n %d", out.id, out.count);
    stack_free(&out); free_grid(g, 9);
    /* stone axe "XX","X#"," #" and its mirror "XX","#X"," #"-mirrored */
    int c = id_of("cobblestone"), s = id_of("stick");
    ItemStack a[9] = {{0}};
    a[0] = stack_make(c, 1, 0); a[1] = stack_make(c, 1, 0); a[3] = stack_make(c, 1, 0); a[4] = stack_make(s, 1, 0); a[7] = stack_make(s, 1, 0);
    r = craft(a, 3, 3, &out);
    CHECK("shaped: stone axe", r >= 0 && out.id == id_of("stone_axe"), "id %d", out.id);
    stack_free(&out); free_grid(a, 9);
    memset(a, 0, sizeof a);
    a[1] = stack_make(c, 1, 0); a[2] = stack_make(c, 1, 0); a[5] = stack_make(c, 1, 0); a[4] = stack_make(s, 1, 0); a[7] = stack_make(s, 1, 0);
    r = craft(a, 3, 3, &out);
    CHECK("shaped: mirrored stone axe", r >= 0 && out.id == id_of("stone_axe"), "id %d", out.id);
    stack_free(&out); free_grid(a, 9);
    memset(a, 0, sizeof a);
    a[8] = mk("wool", 1, 0); a[0] = mk("dye", 1, 1);   /* shapeless dye + white wool -> red wool */
    r = craft(a, 3, 3, &out);
    CHECK("shapeless: white wool + red dye anywhere -> red wool", r >= 0 && out.id == id_of("wool") && out.damage == 14, "id %d dmg %d", out.id, out.damage);
    stack_free(&out); free_grid(a, 9);
    memset(a, 0, sizeof a);
    a[0] = mk("stone", 1, 0); a[1] = mk("stone", 1, 0); a[2] = mk("stone", 1, 0);
    r = craft(a, 3, 3, &out);
    CHECK("shaped: 3 stone -> 6 stone slabs (data 0)", r >= 0 && out.id == id_of("stone_slab") && out.count == 6 && out.damage == 0, "n %d", out.count);
    stack_free(&out); free_grid(a, 9);
    CHECK("recipe registry names: minecraft:stick, armordye, bogus", crafting_recipe_exists("minecraft:stick") &&
          crafting_recipe_exists("armordye") && !crafting_recipe_exists("minecraft:nope"), "");
}

static void test_special_recipes(void) {
    ItemStack g[9], out, rem[9];
    /* RecipesArmorDyes: hand computed (see EnumDyeColor RED 0xB02E26, YELLOW 0xFED83D) */
    memset(g, 0, sizeof g);
    g[0] = mk("leather_helmet", 1, 0); g[4] = mk("dye", 1, 1);
    int r = craft(g, 3, 3, &out);
    const Nbt *d = sub(&out, "display");
    CHECK("armor dye: helmet + red = 0xB02E26", r >= 0 && out.id == id_of("leather_helmet") && d && nbt_int(d, "color", 0) == 0xB02E26,
          "%06X", d ? (int)nbt_int(d, "color", 0) : -1);
    stack_free(&out);
    g[5] = mk("dye", 1, 11);
    r = craft(g, 3, 3, &out);
    d = sub(&out, "display");
    CHECK("armor dye: helmet + red + yellow = 0xD78331", r >= 0 && d && nbt_int(d, "color", 0) == 0xD78331, "%06X", d ? (int)nbt_int(d, "color", 0) : -1);
    stack_free(&out); free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = mk("iron_helmet", 1, 0); g[1] = mk("dye", 1, 1);
    CHECK("armor dye: iron helmet + dye does not match", craft(g, 3, 3, NULL) < 0, "");
    free_grid(g, 9);

    /* RecipeFireworks */
    memset(g, 0, sizeof g);
    g[0] = mk("paper", 1, 0); g[1] = mk("gunpowder", 1, 0); g[2] = mk("gunpowder", 1, 0);
    r = craft(g, 3, 3, &out);
    d = sub(&out, "Fireworks");
    CHECK("fireworks: paper + 2 gunpowder -> 3 rockets, Flight 2, no Explosions",
          r >= 0 && out.id == id_of("fireworks") && out.count == 3 && d && nbt_int(d, "Flight", 0) == 2 && !nbt_get(d, "Explosions"), "n %d", out.count);
    stack_free(&out); free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = mk("gunpowder", 1, 0); g[1] = mk("dye", 1, 1); g[2] = mk("diamond", 1, 0); g[3] = mk("feather", 1, 0);
    r = craft(g, 3, 3, &out);
    d = sub(&out, "Explosion");
    const Nbt *cols = d ? nbt_get(d, "Colors") : NULL;
    CHECK("fireworks: star gunpowder+red+diamond+feather -> Colors[11743532] Trail Type 4",
          r >= 0 && out.id == id_of("firework_charge") && cols && cols->count == 1 && cols->ints[0] == 11743532 &&
          nbt_int(d, "Trail", 0) == 1 && nbt_int(d, "Type", -1) == 4 && !nbt_get(d, "Flicker"), "");
    ItemStack star = out;
    free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[4] = stack_copy(&star); g[0] = mk("dye", 1, 4);
    r = craft(g, 3, 3, &out);
    d = sub(&out, "Explosion");
    const Nbt *fade = d ? nbt_get(d, "FadeColors") : NULL;
    CHECK("fireworks: star + blue dye -> FadeColors[2437522]", r >= 0 && out.id == id_of("firework_charge") && fade &&
          fade->count == 1 && fade->ints[0] == 2437522 && out.count == 1, "");
    stack_free(&out); free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = mk("paper", 1, 0); g[1] = mk("gunpowder", 1, 0); g[2] = stack_copy(&star);
    r = craft(g, 3, 3, &out);
    d = sub(&out, "Fireworks");
    const Nbt *ex = d ? nbt_get(d, "Explosions") : NULL;
    CHECK("fireworks: rocket with star -> Explosions[1], Flight 1", r >= 0 && ex && ex->count == 1 && nbt_int(d, "Flight", 0) == 1, "");
    stack_free(&out); free_grid(g, 9); stack_free(&star);
    memset(g, 0, sizeof g);
    g[0] = mk("paper", 1, 0); for (int i = 1; i < 5; i++) g[i] = mk("gunpowder", 1, 0);
    CHECK("fireworks: 4 gunpowder does not match", craft(g, 3, 3, NULL) < 0, "");
    free_grid(g, 9);

    /* RecipeTippedArrow */
    memset(g, 0, sizeof g);
    for (int i = 0; i < 9; i++) g[i] = mk("arrow", 1, 0);
    stack_free(&g[4]);
    g[4] = mk("lingering_potion", 1, 0);
    g[4].tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(g[4].tag, "Potion", "minecraft:poison");
    r = craft(g, 3, 3, &out);
    CHECK("tipped arrow: 8 arrows + lingering poison -> 8 tipped arrows (Potion poison)",
          r >= 0 && out.id == id_of("tipped_arrow") && out.count == 8 && !strcmp(nbt_string(out.tag, "Potion", ""), "minecraft:poison"), "n %d", out.count);
    stack_free(&out);
    crafting_remaining(g, 3, 3, rem);
    int all_empty = 1;
    for (int i = 0; i < 9; i++) { if (!stack_empty(&rem[i])) all_empty = 0; stack_free(&rem[i]); }
    CHECK("tipped arrow: nothing remains in the grid", all_empty, "");
    stack_free(&g[0]); g[0] = mk("spectral_arrow", 1, 0);
    CHECK("tipped arrow: a spectral arrow in the ring does not match", craft(g, 3, 3, NULL) < 0, "");
    free_grid(g, 9);

    /* the lingering potion's tags go through PotionType's registry and PotionEffect's NBT round trip */
    memset(g, 0, sizeof g);
    for (int i = 0; i < 9; i++) g[i] = mk("arrow", 1, 0);
    stack_free(&g[4]);
    g[4] = mk("lingering_potion", 1, 0);
    g[4].tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(g[4].tag, "Potion", "Strong_Swiftness");
    Nbt *cl = nbt_add(g[4].tag, nbt_new(TAG_LIST, "CustomPotionEffects"));
    cl->list_type = TAG_COMPOUND;
    Nbt *c1 = nbt_add(cl, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_int(c1, TAG_INT, "Id", 1);                      /* any numeric type: getByte */
    nbt_set_int(c1, TAG_BYTE, "Amplifier", -3);
    nbt_set_int(c1, TAG_INT, "Duration", 200);
    Nbt *c2 = nbt_add(cl, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_int(c2, TAG_BYTE, "Id", 99);                    /* no such potion: dropped */
    r = craft(g, 3, 3, &out);
    const Nbt *ol = out.tag ? nbt_get(out.tag, "CustomPotionEffects") : NULL;
    const Nbt *o1 = ol && ol->count == 1 ? ol->children[0] : NULL;
    CHECK("tipped arrow: Potion normalised, effects re-serialized (Amplifier 0, ShowParticles 1, unknown Id dropped)",
          r >= 0 && !strcmp(nbt_string(out.tag, "Potion", ""), "minecraft:strong_swiftness") && o1 &&
          nbt_get(o1, "Id")->type == TAG_BYTE && nbt_int(o1, "Amplifier", -1) == 0 && nbt_int(o1, "Duration", 0) == 200 &&
          nbt_int(o1, "ShowParticles", 0) == 1 && nbt_get(o1, "Ambient") != NULL, "");
    stack_free(&out);
    nbt_set_string(g[4].tag, "Potion", "minecraft:no_such_potion");
    r = craft(g, 3, 3, &out);
    CHECK("tipped arrow: an unknown Potion name is left out", r >= 0 && out.tag && !nbt_get(out.tag, "Potion"), "");
    stack_free(&out);
    free_grid(g, 9);

    /* RecipesBanners.RecipeDuplicatePattern */
    memset(g, 0, sizeof g);
    g[0] = mk("banner", 1, 15); g[0].tag = banner_tag(2);
    g[3] = mk("banner", 1, 15);
    r = craft(g, 3, 3, &out);
    CHECK("banner duplicate: patterned + blank same colour -> copy", r >= 0 && out.id == id_of("banner") && out.count == 1 && out.tag, "");
    stack_free(&out);
    crafting_remaining(g, 3, 3, rem);
    CHECK("banner duplicate: patterned banner stays in the grid", rem[0].id == id_of("banner") && rem[0].tag && stack_empty(&rem[3]), "");
    for (int i = 0; i < 9; i++) stack_free(&rem[i]);
    g[3].damage = 1;
    CHECK("banner duplicate: different base colour does not match", craft(g, 3, 3, NULL) < 0, "");
    free_grid(g, 9);

    /* RecipesBanners.RecipeAddPattern */
    memset(g, 0, sizeof g);
    g[4] = mk("banner", 1, 15); g[6] = mk("dye", 1, 4); g[7] = mk("dye", 1, 4); g[8] = mk("dye", 1, 4);
    r = craft(g, 3, 3, &out);
    const Nbt *bet = sub(&out, "BlockEntityTag");
    const Nbt *pl = bet ? nbt_get(bet, "Patterns") : NULL;
    CHECK("banner pattern: bottom stripe of blue -> Patterns[{bs,4}]", r >= 0 && pl && pl->count == 1 &&
          !strcmp(nbt_string(pl->children[0], "Pattern", ""), "bs") && nbt_int(pl->children[0], "Color", -1) == 4, "");
    stack_free(&out);
    stack_free(&g[7]); g[7] = mk("dye", 1, 5);
    CHECK("banner pattern: mixed dye colours do not match", craft(g, 3, 3, NULL) < 0, "");
    free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = mk("banner", 1, 0); g[1] = mk("skull", 1, 4); g[2] = mk("dye", 1, 15);   /* creeper charge, works in 2x2 */
    r = craft(g, 2, 2, &out);
    bet = sub(&out, "BlockEntityTag");
    pl = bet ? nbt_get(bet, "Patterns") : NULL;
    CHECK("banner pattern: creeper head item pattern (2x2 grid) -> cre", r >= 0 && pl && pl->count == 1 &&
          !strcmp(nbt_string(pl->children[0], "Pattern", ""), "cre"), "");
    stack_free(&out);
    g[0].tag = banner_tag(6);
    CHECK("banner pattern: 6 patterns already -> no match", craft(g, 2, 2, NULL) < 0, "");
    free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = mk("banner", 1, 15); g[4] = mk("dye", 1, 1);
    r = craft(g, 3, 3, &out);
    bet = sub(&out, "BlockEntityTag");
    pl = bet ? nbt_get(bet, "Patterns") : NULL;
    CHECK("banner pattern: lone centre dye -> circle (mc)", r >= 0 && pl && !strcmp(nbt_string(pl->children[0], "Pattern", ""), "mc"), "");
    stack_free(&out); free_grid(g, 9);

    /* ShieldRecipes.Decoration */
    memset(g, 0, sizeof g);
    g[0] = mk("shield", 1, 10); g[1] = mk("banner", 1, 1); g[1].tag = banner_tag(1);
    r = craft(g, 2, 2, &out);
    bet = sub(&out, "BlockEntityTag");
    CHECK("shield decoration: Base 1 + Patterns copied, damage kept", r >= 0 && out.id == id_of("shield") && out.damage == 10 && bet &&
          nbt_int(bet, "Base", -1) == 1 && nbt_get(bet, "Patterns"), "");
    ItemStack decorated = out;
    free_grid(g, 9);
    memset(g, 0, sizeof g);
    g[0] = decorated; g[1] = mk("banner", 1, 1);
    CHECK("shield decoration: already decorated shield does not match", craft(g, 2, 2, NULL) < 0, "");
    free_grid(g, 9);

    /* ShulkerBoxRecipes.ShulkerBoxColoring */
    memset(g, 0, sizeof g);
    g[0] = mk("purple_shulker_box", 1, 0);
    g[0].tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_add(g[0].tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
    g[3] = mk("dye", 1, 1);
    r = craft(g, 2, 2, &out);
    CHECK("shulker colouring: purple box + red dye -> red box keeping tag", r >= 0 && out.id == id_of("red_shulker_box") && sub(&out, "BlockEntityTag"),
          "id %d", out.id);
    stack_free(&out);
    g[1] = mk("dye", 1, 2);
    CHECK("shulker colouring: two dyes do not match", craft(g, 2, 2, NULL) < 0, "");
    free_grid(g, 9);

    /* RecipeRepairItem: max 250, remaining 150 + 50 + 12 = 212 -> damage 38 */
    memset(g, 0, sizeof g);
    g[0] = mk("iron_pickaxe", 1, 100); g[3] = mk("iron_pickaxe", 1, 200);
    r = craft(g, 2, 2, &out);
    CHECK("repair: two iron pickaxes -> damage 38", r >= 0 && out.id == id_of("iron_pickaxe") && out.damage == 38, "dmg %d", out.damage);
    stack_free(&out); free_grid(g, 9);
}

/* ------------------------------------------------------------------ loot */
static void test_loot(void) {
    LootCtx ctx = {0};
    ItemStack out[64];
    int ok = 1;
    for (int64_t seed = 1; seed <= 200 && ok; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:gameplay/fishing/fish", &r, &ctx, out, 64);
        JR ref; jr_init(&ref, seed);
        int k = jint(&ref, 100), want = k < 60 ? 0 : k < 85 ? 1 : k < 87 ? 2 : 3;
        if (n != 1 || out[0].id != id_of("fish") || out[0].damage != want || out[0].count != 1) ok = 0;
        for (int i = 0; i < n; i++) stack_free(&out[i]);
    }
    CHECK("loot fishing/fish vs java.util.Random reference (200 seeds)", ok, "");

    JR anchor; jr_init(&anchor, 42);
    CHECK("reference Random(42).nextInt() == -1170105035", jnext(&anchor, 32) == -1170105035, "");

    static const struct { const char *name; int weight, lo, hi; } IGLOO[] = {
        {"apple", 15, 1, 3}, {"coal", 15, 1, 4}, {"gold_nugget", 10, 1, 3}, {"stone_axe", 2, 1, 1},
        {"rotten_flesh", 10, 1, 1}, {"emerald", 1, 1, 1}, {"wheat", 10, 2, 3},
    };
    ok = 1;
    int64_t bad_seed = 0;
    for (int64_t seed = 1000; seed < 1300 && ok; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:chests/igloo_chest", &r, &ctx, out, 64);
        JR ref; jr_init(&ref, seed);
        int rolls = jgetint(&ref, 2, 8), m = 0;
        ItemStack want[16];
        for (int i = 0; i < rolls; i++) {
            int k = jint(&ref, 63), e = 0;
            while ((k -= IGLOO[e].weight) >= 0) e++;
            want[m++] = stack_make(id_of(IGLOO[e].name), jgetint(&ref, IGLOO[e].lo, IGLOO[e].hi), 0);
        }
        (void)jint(&ref, 1);   /* second pool: one entry, nextInt(1) still draws */
        want[m++] = stack_make(id_of("golden_apple"), 1, 0);
        if (n != m) ok = 0;
        for (int i = 0; ok && i < n; i++) if (out[i].id != want[i].id || out[i].count != want[i].count || out[i].damage != 0) ok = 0;
        if (!ok) bad_seed = seed;
        JRandom after = r;
        if (ok && jr_next_int(&after) != jnext(&ref, 32)) { ok = 0; bad_seed = -seed; }   /* same number of draws */
        for (int i = 0; i < n; i++) stack_free(&out[i]);
    }
    CHECK("loot chests/igloo_chest vs java.util.Random reference (300 seeds)", ok, "seed %lld", (long long)bad_seed);

    /* enchant_with_levels (fishing treasure, level 30 + treasure) */
    int books = 0, bows = 0, bad = 0;
    for (int64_t seed = 1; seed < 400; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:gameplay/fishing/treasure", &r, &ctx, out, 64);
        for (int i = 0; i < n; i++) {
            if (out[i].id == id_of("book")) bad++;
            if (out[i].id == id_of("enchanted_book")) { books++; const Nbt *l = sub(&out[i], "StoredEnchantments"); if (!l || l->count < 1) bad++; }
            if (out[i].id == id_of("bow") || out[i].id == id_of("fishing_rod")) {
                bows++;
                const Nbt *l = sub(&out[i], "ench");
                int max = item_by_id(out[i].id)->max_damage;   /* set_damage 0..0.25 of durability left */
                if (!l || l->count < 1 || out[i].damage < max * 3 / 4 || out[i].damage > max) bad++;
            }
            stack_free(&out[i]);
        }
    }
    CHECK("enchant_with_levels: treasure books / bows / rods are enchanted", books > 0 && bows > 0 && bad == 0, "books %d tools %d bad %d", books, bows, bad);

    /* enchant_randomly: simple dungeon enchanted books carry exactly one stored enchantment */
    books = 0; bad = 0;
    for (int64_t seed = 1; seed < 300; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:chests/simple_dungeon", &r, &ctx, out, 64);
        for (int i = 0; i < n; i++) {
            if (out[i].id == id_of("enchanted_book")) {
                books++;
                const Nbt *l = sub(&out[i], "StoredEnchantments");
                if (!l || l->count != 1) bad++;
                else { int id = (int)nbt_int(l->children[0], "id", -1), lv = (int)nbt_int(l->children[0], "lvl", 0);
                       if (!ench_exists(id) || lv < 1 || lv > ench_max_level(id)) bad++; }
            }
            stack_free(&out[i]);
        }
    }
    CHECK("enchant_randomly: dungeon enchanted books have one valid enchantment", books > 0 && bad == 0, "books %d bad %d", books, bad);

    /* LootTable.fillInventory */
    ok = 1;
    for (int64_t seed = 1; seed < 100 && ok; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:chests/simple_dungeon", &r, &ctx, out, 64);
        int want_total = 0;
        for (int i = 0; i < n; i++) { want_total += out[i].count; stack_free(&out[i]); }
        ItemStack slots[27];
        memset(slots, 0, sizeof slots);
        slots[5] = stack_make(id_of("diamond"), 7, 0);
        jr_seed(&r, seed);
        loot_fill_slots("minecraft:chests/simple_dungeon", &r, 0.0f, slots, 27);
        int total = 0;
        for (int i = 0; i < 27; i++) if (i != 5 && !stack_empty(&slots[i])) total += slots[i].count;
        if (total != want_total || slots[5].id != id_of("diamond") || slots[5].count != 7) ok = 0;
        ItemStack again[27];
        memset(again, 0, sizeof again);
        again[5] = stack_make(id_of("diamond"), 7, 0);
        jr_seed(&r, seed);
        loot_fill_slots("minecraft:chests/simple_dungeon", &r, 0.0f, again, 27);
        for (int i = 0; i < 27; i++) if (again[i].id != slots[i].id || again[i].count != slots[i].count) ok = 0;
        free_grid(slots, 27); free_grid(again, 27);
    }
    CHECK("fillInventory: item total kept, occupied slot untouched, deterministic", ok, "");

    Nbt *tile = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(tile, "LootTable", "minecraft:chests/igloo_chest");
    nbt_set_int(tile, TAG_LONG, "LootTableSeed", 12345);
    int rolled = loot_fill_tile(NULL, tile, 27, 0.0f);
    const Nbt *items = nbt_get(tile, "Items");
    CHECK("loot_fill_tile: consumes LootTable, writes Items", rolled && !nbt_get(tile, "LootTable") && !nbt_get(tile, "LootTableSeed") &&
          items && items->count >= 3, "items %d", items ? items->count : -1);
    CHECK("loot_fill_tile: second call does nothing", loot_fill_tile(NULL, tile, 27, 0.0f) == 0, "");
    nbt_free(tile);
}


void loot_set_world_dir(const char *save_dir);
int  loot_table_loads(const char *name);
/* every built-in table must get through the strict Gson read and the deserializers */
static int g_tables_seen, g_tables_bad;
static void visit_table(void *ctx, const char *path) {
    (void)ctx;
    size_t l = strlen(path);
    if (l < 17 || strcmp(path + l - 5, ".json")) return;
    char name[160];
    snprintf(name, sizeof name, "minecraft:%.*s", (int)(l - 12 - 5), path + 12);   /* "loot_tables/" ... ".json" */
    g_tables_seen++;
    if (!loot_table_loads(name)) { g_tables_bad++; printf("  %s does not load\n", name); }
}

/* ------------------------------------------------------------------ SetAttributes + per-world loot tables */
void loot_set_world_dir(const char *save_dir);
static float jfloat(JR *r) { return (float)jnext(r, 24) / (float)(1 << 24); }
static void test_set_attributes(const char *root) {
    /* LootTableManager reads <world>/data/loot_tables/<namespace>/<path>.json before the built-in tables */
    char dir[512], path[640];
    const char *parts[] = {"build", "build/tmp", "build/tmp/loot_world", "build/tmp/loot_world/data",
                           "build/tmp/loot_world/data/loot_tables", "build/tmp/loot_world/data/loot_tables/minecraft",
                           "build/tmp/loot_world/data/loot_tables/minecraft/test"};
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) { snprintf(path, sizeof path, "%s/%s", root, parts[i]); dir_create(path); }
    snprintf(dir, sizeof dir, "%s/build/tmp/loot_world", root);
    snprintf(path, sizeof path, "%s/data/loot_tables/minecraft/test/attrs.json", dir);
    const char *json =
        "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:diamond_sword\",\"functions\":["
        "{\"function\":\"set_attributes\",\"modifiers\":["
        "{\"name\":\"A\",\"attribute\":\"generic.movementSpeed\",\"operation\":\"multiply_base\",\"amount\":{\"min\":0.1,\"max\":0.5},"
        "\"slot\":[\"mainhand\",\"offhand\",\"head\"],\"id\":\"01234567-89ab-cdef-0123-456789abcdef\"},"
        "{\"name\":\"B\",\"attribute\":\"generic.attackDamage\",\"operation\":\"addition\",\"amount\":5,\"slot\":\"mainhand\","
        "\"id\":\"11111111-2222-3333-4444-555555555555\"}]}]}]}]}";
    file_write(path, (const uint8_t *)json, strlen(json));
    snprintf(path, sizeof path, "%s/data/loot_tables/minecraft/chests/igloo_chest.json", dir);   /* override of a built-in */
    snprintf(dir, sizeof dir, "%s/build/tmp/loot_world/data/loot_tables/minecraft/chests", root);
    dir_create(dir);
    const char *igloo = "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\"}]}]}";
    file_write(path, (const uint8_t *)igloo, strlen(igloo));
    snprintf(dir, sizeof dir, "%s/build/tmp/loot_world", root);
    loot_set_world_dir(dir);

    LootCtx ctx = {0};
    ItemStack out[8];
    int ok = 1;
    int64_t bad = 0;
    static const char *const SLOT[3] = {"mainhand", "offhand", "head"};
    for (int64_t seed = 1; seed <= 100 && ok; seed++) {
        JRandom r; jr_seed(&r, seed);
        int n = loot_generate("minecraft:test/attrs", &r, &ctx, out, 8);
        JR ref; jr_init(&ref, seed);
        (void)jint(&ref, 1);                              /* entry pick (total weight 1) */
        int slot = jint(&ref, 3);                          /* modifier A: slot, then amount */
        float amount = jfloat(&ref) * (0.5f - 0.1f) + 0.1f;
        (void)jint(&ref, 1);                               /* modifier B: a single slot still draws; a fixed amount does not */
        const Nbt *l = n == 1 ? sub(&out[0], "AttributeModifiers") : NULL;
        if (!l || l->count != 2) { ok = 0; bad = seed; break; }
        const Nbt *a = l->children[0], *b = l->children[1];
        ok = !strcmp(nbt_string(a, "Name", ""), "A") && !strcmp(nbt_string(a, "AttributeName", ""), "generic.movementSpeed") &&
             nbt_int(a, "Operation", -1) == 1 && nbt_double(a, "Amount", 0) == (double)amount &&
             !strcmp(nbt_string(a, "Slot", ""), SLOT[slot]) &&
             nbt_int(a, "UUIDMost", 0) == 0x0123456789ABCDEFLL && nbt_int(a, "UUIDLeast", 0) == 0x0123456789ABCDEFLL &&
             nbt_get(a, "Amount")->type == TAG_DOUBLE && nbt_get(a, "UUIDMost")->type == TAG_LONG &&
             !strcmp(nbt_string(b, "Slot", ""), "mainhand") && nbt_int(b, "Operation", -1) == 0 && nbt_double(b, "Amount", 0) == 5.0 &&
             nbt_int(b, "UUIDMost", 0) == 0x1111111122223333LL && nbt_int(b, "UUIDLeast", 0) == 0x4444555555555555LL;
        JRandom after = r;
        if (ok && jr_next_int(&after) != jnext(&ref, 32)) ok = 0;   /* same number of draws */
        if (!ok) bad = seed;
        /* ItemStack.getAttributeModifiers: the NBT list replaces the sword's own modifiers, filtered by Slot */
        if (ok) {
            ItemAttrMod m[8];
            int k = stack_attribute_modifiers(&out[0], EQ_MAINHAND, m, 8);
            int want = slot == 0 ? 2 : 1;
            if (k != want || strcmp(m[k - 1].attr, "generic.attackDamage") || m[k - 1].amount != 5.0 || m[k - 1].is_default) { ok = 0; bad = -seed; }
        }
        for (int i = 0; i < n; i++) stack_free(&out[i]);
    }
    CHECK("set_attributes: NBT, slot pick and amount vs java.util.Random reference", ok, "seed %lld", (long long)bad);

    JRandom r; jr_seed(&r, 5);
    int n = loot_generate("minecraft:chests/igloo_chest", &r, &ctx, out, 8);
    CHECK("per-world data/loot_tables overrides a built-in table", n == 1 && out[0].id == id_of("stick"), "n %d id %d", n, n ? out[0].id : -1);
    for (int i = 0; i < n; i++) stack_free(&out[i]);
    jr_seed(&r, 5);
    n = loot_generate("minecraft:chests/bad.name", &r, &ctx, out, 8);
    CHECK("a table name with a period is the empty table", n == 0, "n %d", n);
    /* LootTableManager: a world table Gson or a deserializer rejects is the empty table; one with no value at all
     * (deserialized as null) falls through to the built-in one */
    static const char *const BAD[][2] = {
        {"unknown_item", "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:no_such_item\"}]}]}"},
        {"trailing_comma", "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\"},]}]}"},
        {"no_rolls", "{\"pools\":[{\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\"}]}]}"},
        {"range_without_max", "{\"pools\":[{\"rolls\":{\"min\":1},\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\"}]}]}"},
        {"unknown_function", "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\",\"functions\":[{\"function\":\"explode\"}]}]}]}"},
        {"no_type", "{\"pools\":[{\"rolls\":1,\"entries\":[{\"name\":\"minecraft:stick\"}]}]}"},
        {"bad_snbt", "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\",\"functions\":[{\"function\":\"set_nbt\",\"tag\":\"{a:}\"}]}]}]}"},
    };
    int all_empty = 1;
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        snprintf(path, sizeof path, "%s/build/tmp/loot_world/data/loot_tables/minecraft/test/%s.json", root, BAD[i][0]);
        file_write(path, (const uint8_t *)BAD[i][1], strlen(BAD[i][1]));
        char name[96];
        snprintf(name, sizeof name, "minecraft:test/%s", BAD[i][0]);
        jr_seed(&r, 5);
        n = loot_generate(name, &r, &ctx, out, 8);
        if (n != 0) { all_empty = 0; printf("  %s rolled %d\n", BAD[i][0], n); }
        for (int k = 0; k < n; k++) stack_free(&out[k]);
    }
    CHECK("malformed world tables (unknown item, trailing comma, missing rolls / max / type, unknown function, bad SNBT) are empty", all_empty, "");
    snprintf(path, sizeof path, "%s/build/tmp/loot_world/data/loot_tables/minecraft/chests/simple_dungeon.json", root);
    file_write(path, (const uint8_t *)"  ", 2);
    CHECK("an empty world table falls through to the built-in one", loot_table_loads("minecraft:chests/simple_dungeon"), "");
    {
        /* JsonToNBT for set_nbt: typed arrays and the rest of the syntax */
        const char *tj = "{\"pools\":[{\"rolls\":1,\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:stick\",\"functions\":[{\"function\":\"minecraft:SET_NBT\",\"tag\":\"{a:[I;1,2,3],b:{c:1b}}\"}]}]}]}";
        snprintf(path, sizeof path, "%s/build/tmp/loot_world/data/loot_tables/minecraft/test/typed.json", root);
        file_write(path, (const uint8_t *)tj, strlen(tj));
        jr_seed(&r, 5);
        n = loot_generate("minecraft:test/typed", &r, &ctx, out, 8);
        const Nbt *ta = n == 1 && out[0].tag ? nbt_get(out[0].tag, "a") : NULL;
        CHECK("set_nbt: an int array, ResourceLocation-cased function name", ta && ta->type == TAG_INT_ARRAY && ta->count == 3, "n %d", n);
        for (int k = 0; k < n; k++) stack_free(&out[k]);
    }
    loot_set_world_dir("");
    jr_seed(&r, 5);
    n = loot_generate("minecraft:chests/igloo_chest", &r, &ctx, out, 8);
    CHECK("another save directory gets a fresh table cache", n >= 2 && out[n - 1].id == id_of("golden_apple"), "n %d", n);
    assets_list("minecraft", "loot_tables/", visit_table, NULL);
    CHECK("all built-in loot tables load", g_tables_seen >= 80 && g_tables_bad == 0, "%d of %d bad", g_tables_bad, g_tables_seen);
    for (int i = 0; i < n; i++) stack_free(&out[i]);

    /* default modifiers: diamond sword main hand only; diamond chestplate only in the chest slot, both UUID halves set */
    ItemStack sw = mk("diamond_sword", 1, 0), cp = mk("diamond_chestplate", 1, 0), sh = mk("shears", 1, 0);
    ItemAttrMod m[8];
    int k1 = stack_attribute_modifiers(&sw, EQ_MAINHAND, m, 8);
    /* HashMultimap order: "generic.attackSpeed" hashes to bucket 10, "generic.attackDamage" to 11 */
    int ok1 = k1 == 2 && m[1].amount == 6.0 && fabs(m[0].amount + 2.4) < 1e-6 && m[1].most == (int64_t)0xCB3F55D3645C4F38ULL && m[1].is_default;
    int k2 = stack_attribute_modifiers(&sw, EQ_OFFHAND, m, 8);
    int k3 = stack_attribute_modifiers(&cp, EQ_CHEST, m, 8);
    int ok3 = k3 == 2 && m[1].amount == 8.0 && m[0].amount == 2.0 && !strcmp(m[0].attr, "generic.armorToughness");   /* buckets 12, 13 */
    int k4 = stack_attribute_modifiers(&cp, EQ_MAINHAND, m, 8), k5 = stack_attribute_modifiers(&sh, EQ_MAINHAND, m, 8);
    CHECK("getAttributeModifiers defaults: sword main hand, armour own slot, shears none", ok1 && k2 == 0 && ok3 && k4 == 0 && k5 == 0,
          "%d %d %d %d %d", k1, k2, k3, k4, k5);
    stack_free(&sw); stack_free(&cp); stack_free(&sh);
}

/* ------------------------------------------------------------------ names and tooltips (en_us) */
static void test_names_tooltips(void) {
    i18n_load("en_us");
    char nm[128], lines[16][128];
    ItemStack pot = mk("splash_potion", 1, 0);
    pot.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(pot.tag, "Potion", "minecraft:strong_swiftness");
    item_display_name(&pot, nm, sizeof nm);
    CHECK("name: splash strong_swiftness -> Splash Potion of Swiftness", !strcmp(nm, "Splash Potion of Swiftness"), "%s", nm);
    int n = item_add_information(&pot, 0, lines, 16);
    CHECK("tooltip: Speed II (1:30) / blank / When Applied: / +40% Speed", n == 4 && !strcmp(lines[0], "§" "9Speed II (1:30)") &&
          !strcmp(lines[2], "§" "5When Applied:") && !strcmp(lines[3], "§" "9+40% Speed"), "%d [%s] [%s]", n, n > 0 ? lines[0] : "", n > 3 ? lines[3] : "");
    stack_free(&pot);
    ItemStack arrow = mk("tipped_arrow", 1, 0);
    arrow.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(arrow.tag, "Potion", "minecraft:poison");
    item_display_name(&arrow, nm, sizeof nm);
    n = item_add_information(&arrow, 0, lines, 16);
    CHECK("tipped arrow of poison: name + Poison (0:05) at 1/8 duration", !strcmp(nm, "Arrow of Poison") && n == 1 &&
          !strcmp(lines[0], "§" "cPoison (0:05)"), "%s / %s", nm, n ? lines[0] : "");
    stack_free(&arrow);
    ItemStack rec = mk("record_cat", 1, 0);
    n = item_add_information(&rec, 0, lines, 16);
    CHECK("record_cat tooltip: C418 - cat", n == 1 && !strcmp(lines[0], "C418 - cat"), "%s", n ? lines[0] : "");
    ItemStack sh = mk("shield", 1, 0);
    sh.tag = banner_tag(1);
    nbt_set_int(nbt_get(sh.tag, "BlockEntityTag"), TAG_INT, "Base", 4);
    item_display_name(&sh, nm, sizeof nm);
    n = item_add_information(&sh, 0, lines, 16);
    CHECK("shield Base 4: Blue Shield + Red Base", !strcmp(nm, "Blue Shield") && n == 1 && !strcmp(lines[0], "Red Base"), "%s / %s", nm, n ? lines[0] : "");
    stack_free(&sh);
    ItemStack star = mk("firework_charge", 1, 0);
    star.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *ex = nbt_add(star.tag, nbt_new(TAG_COMPOUND, "Explosion"));
    nbt_set_int(ex, TAG_BYTE, "Type", 1);
    Nbt *ca = nbt_new(TAG_INT_ARRAY, "Colors");
    ca->count = 2; ca->ints = malloc(2 * sizeof(int32_t)); ca->ints[0] = 11743532; ca->ints[1] = 123;
    nbt_add(ex, ca);
    nbt_set_int(ex, TAG_BYTE, "Flicker", 1);
    n = item_add_information(&star, 0, lines, 16);
    CHECK("firework star: Large Ball / Red, Custom / Twinkle", n == 3 && !strcmp(lines[0], "Large Ball") && !strcmp(lines[1], "Red, Custom") &&
          !strcmp(lines[2], "Twinkle"), "%d [%s] [%s]", n, n > 1 ? lines[1] : "", n > 2 ? lines[2] : "");
    stack_free(&star);
    ItemStack egg = mk("spawn_egg", 1, 0);
    egg.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(nbt_add(egg.tag, nbt_new(TAG_COMPOUND, "EntityTag")), "id", "minecraft:zombie");
    item_display_name(&egg, nm, sizeof nm);
    CHECK("spawn egg: Spawn Zombie", !strcmp(nm, "Spawn Zombie"), "%s", nm);
    stack_free(&egg);
    ItemStack ga = mk("golden_apple", 1, 1), rc = mk("record_11", 1, 0), dia = mk("diamond", 1, 0);
    CHECK("rarity: enchanted golden apple EPIC, record RARE, diamond COMMON",
          item_rarity_code(&ga) == 'd' && item_rarity_code(&rc) == 'b' && item_rarity_code(&dia) == 'f', "");
    ItemStack head = mk("skull", 1, 3);
    head.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(head.tag, "SkullOwner", "Notch");
    item_display_name(&head, nm, sizeof nm);
    CHECK("player head: Notch's Head", !strcmp(nm, "Notch's Head"), "%s", nm);
    stack_free(&head);

    /* ItemStack.getTooltip's modifier lines: HashMultimap order (speed before damage), base values and Sharpness
     * folded into the "equals" lines; shears have no modifiers; an NBT modifier with the weapon UUID is a plus line */
    /* getTooltip(Minecraft.player, ...): the base values come from a player (with none, vanilla shows the bare
     * modifiers) */
    static Player tooltip_player;
    tooltip_player.e.kind = ENT_PLAYER;
    tooltip_player.e.player = &tooltip_player;
    g_game.player = &tooltip_player;
    static char tl[40][256];
    ItemStack sw = mk("diamond_sword", 1, 0);
    sw.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *el = nbt_add(sw.tag, nbt_new(TAG_LIST, "ench"));
    el->list_type = TAG_COMPOUND;
    Nbt *e1 = nbt_add(el, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_int(e1, TAG_SHORT, "id", 16);
    nbt_set_int(e1, TAG_SHORT, "lvl", 2);
    int nt = gui_item_tooltip_lines(&sw, tl, 40);
    CHECK("tooltip: sword Sharpness II -> 1.6 Attack Speed, 8.5 Attack Damage",
          nt == 6 && strstr(tl[3], "When in main hand:") && strstr(tl[4], " 1.6 Attack Speed") && strstr(tl[5], " 8.5 Attack Damage"),
          "%d [%s] [%s] [%s]", nt, nt > 3 ? tl[3] : "", nt > 4 ? tl[4] : "", nt > 5 ? tl[5] : "");
    stack_free(&sw);
    ItemStack shr = mk("shears", 1, 0);
    nt = gui_item_tooltip_lines(&shr, tl, 40);
    CHECK("tooltip: shears show no attribute lines", nt == 1, "%d", nt);
    stack_free(&shr);
    ItemStack nb = mk("stick", 1, 0);
    nb.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *al = nbt_add(nb.tag, nbt_new(TAG_LIST, "AttributeModifiers"));
    al->list_type = TAG_COMPOUND;
    Nbt *a1 = nbt_add(al, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(a1, "AttributeName", "generic.attackDamage");
    nbt_set_string(a1, "Name", "x");
    nbt_set_int(a1, TAG_LONG, "UUIDMost", (int64_t)0xCB3F55D3645C4F38ULL);
    nbt_set_int(a1, TAG_LONG, "UUIDLeast", (int64_t)0xA4979C13A33DB5CFULL);
    nbt_set_double(a1, TAG_DOUBLE, "Amount", 3.0);
    nbt_set_int(a1, TAG_INT, "Operation", 0);
    nt = gui_item_tooltip_lines(&nb, tl, 40);
    CHECK("tooltip: NBT modifier with the weapon UUID is a blue plus line in every slot", nt == 1 + 6 * 3 && strstr(tl[3], "+3 Attack Damage"),
          "%d [%s]", nt, nt > 3 ? tl[3] : "");
    stack_free(&nb);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    test_item_table();
    test_json_recipes();
    test_special_recipes();
    test_loot();
    test_set_attributes(root);
    test_names_tooltips();
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
