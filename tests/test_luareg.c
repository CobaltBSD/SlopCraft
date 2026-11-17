/* test_luareg.c - the Lua mods' registries past blocks and items (mods_reg.c, mod_lua_reg.c): potions with their
 * attribute modifiers and behaviour, potion types and brewing, enchantments and their effects, biomes with Forge's
 * BiomeManager / BiomeDictionary and spawn lists, villager professions and trades, sound events, advancement
 * conditions, Forge's Configuration over a file of the mod's choosing, and the numbering a world keeps of them
 * (FML/Registries, translated as chunks and players load and save). It also checks that with nothing registered the
 * overworld's biome layers draw exactly what they drew before.
 *
 * The mod it loads is written into build/tmp/luaregtest by the test itself. The objects are the client's own, built
 * with LuaJIT; this file needs SC_HAVE_LUA only for itself.
 *
 * Usage: test_luareg [root]   (sh ../runtests.sh luareg, which runs it from build/ with root "..")
 * Build (Git Bash, project root, after make):
 *   clang -std=c99 -O2 -Isrc -Itools/deps/include -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain_t.o && \
 *     clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include tests/test_luareg.c \
 *     $(ls src/[a-z]*.o | grep -v '^src/game.o$') build/tmp/game_nomain_t.o -o build/tmp/test_luareg.exe \
 *     -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg \
 *     -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm -ldbghelp && (cd build && ./tmp/test_luareg.exe ..)
 */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/mods.h"
#include "../src/mods_reg.h"
#include "../src/gen_biome.h"
#include "../src/gen.h"
#include "../src/gui_enchant.h"
#include "../src/tile_tick.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void blocks_init(void);
int  spawner_possible_creatures(World *w, int cat, int x, int y, int z, const char **names, int *weights, int max);
float ench_modifier_for_creature(const ItemStack *s, int attr);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)

static char g_dir[1024];

/* a scratch directory emptied, without a shell */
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

static void write_file(const char *path, const char *text) {
    if (!file_write(path, (const uint8_t *)text, strlen(text))) { printf("FAIL could not write %s\n", path); fails++; }
}

static const char *MOD_LUA =
    "ZAP = sc.potions.register { name = 'zap', display_name = 'Zap', color = 0x22CCFF,\n"
    "  attributes = {{ attribute = 'generic.movementSpeed', uuid = '11111111-2222-3333-4444-555555555555',\n"
    "                  amount = 0.1, operation = 2 }},\n"
    "  ready = function(duration, amplifier) return duration % 10 == 0 end,\n"
    "  perform = function(e, amplifier) sc.entities.set_motion(e.id, 0, 5 + amplifier, 0) end,\n"
    "  curative_items = { 'minecraft:golden_apple' } }\n"
    "JOLT = sc.potions.register { name = 'jolt', instant = true, bad = true,\n"
    "  affect = function(src, ind, t, amplifier, health) sc.entities.set_motion(t.id, health, 0, 0) end }\n"
    "assert(ZAP == 'lrtest:zap' and JOLT == 'lrtest:jolt')\n"
    "assert(sc.potions.id(ZAP) == 0 and sc.potions.id(JOLT) == 28, 'potion ids ' .. tostring(sc.potions.id(ZAP)))\n"
    "sc.potions.type { name = 'zap', display_name = 'Zap', effects = {{ ZAP, 3600, 0 }} }\n"
    "sc.potions.type { name = 'long_zap', base = 'zap', effects = {{ ZAP, 9600, 0 }} }\n"
    "sc.brewing.mix('minecraft:awkward', 'minecraft:redstone_block', 'lrtest:zap')\n"
    "sc.brewing.mix('lrtest:zap', 'minecraft:redstone', 'lrtest:long_zap')\n"
    "sc.brewing.container('minecraft:potion', 'minecraft:slime_ball', 'minecraft:splash_potion')\n"
    "sc.brewing.recipe { input = 'minecraft:glass_bottle', ingredient = 'minecraft:diamond', output = 'minecraft:experience_bottle' }\n"
    "SHOCK = sc.enchantments.register { name = 'shock', display_name = 'Shock', rarity = 'rare', type = 'weapon',\n"
    "  max_level = 3, min_enchantability = { base = 10, per_level = 10 }, incompatible = { 'minecraft:sharpness' },\n"
    "  damage_bonus = function(level, creature) return level * 1.5 + (creature == 'undead' and 10 or 0) end,\n"
    "  on_entity_damaged = function(user, target, level) sc.entities.set_motion(target.id, 0, 0, level) end }\n"
    "assert(sc.enchantments.id(SHOCK) == 11, 'enchantment id ' .. tostring(sc.enchantments.id(SHOCK)))\n"
    "FIELDS = sc.biomes.register { name = 'zap_fields', display_name = 'Zap Fields', base = 'plains',\n"
    "  temperature = 0.9, rainfall = 0.6, base_height = 0.2, height_variation = 0.1, decorator = { trees = 2 },\n"
    "  generation = {{ 'warm', 10 }}, types = { 'PLAINS', 'MAGICAL' }, village = true, spawn_biome = true,\n"
    "  spawns = { creature = {{ 'minecraft:cow', 5, 2, 4 }} } }\n"
    "GROVE = sc.biomes.register { name = 'grove', base = 'forest', temperature = 0.7, rainfall = 0.9, sky_color = 0x123456,\n"
    "  decorator = { trees = 12 } }\n"
    "assert(sc.biomes.id(FIELDS) == 40 and sc.biomes.id(GROVE) == 41)\n"
    "sc.biomes.add_spawn('minecraft:plains', 'monster', 'minecraft:blaze', 3, 1, 1)\n"
    "sc.biomes.add_spawn('minecraft:plains', 'monster', 'minecraft:zombie', 7, 2, 2)\n"
    "assert(sc.biomes.has_type(FIELDS, 'magical') and sc.biomes.has_type('minecraft:ocean', 'WATER'))\n"
    "ELEC = sc.villagers.profession { name = 'electrician', careers = {{ name = 'wirer', display_name = 'Wirer',\n"
    "  trades = { [1] = {{ emerald_for = 'minecraft:redstone', price = { 10, 12 } },\n"
    "                    function(v, random) return {{ buy = 'minecraft:emerald#' .. (1 + random:next_int(3)), sell = 'minecraft:glowstone' }} end,\n"
    "                    { buy1 = 'minecraft:emerald#2', buy2 = 'minecraft:book', sell = 'minecraft:name_tag', max_uses = 3 } } } }} }\n"
    "sc.villagers.trade('minecraft:farmer', 'farmer', 1, { sell = 'minecraft:golden_carrot', price = { 2, 3 } })\n"
    "SND = sc.sounds.register('zap')\n"
    "sc.advancements.trigger { name = 'zapped', test = function(cond, data, player) return data.power >= (cond.power or 0) end }\n"
    "sc.advancements.condition { name = 'always', test = function(json) return json.value == true end }\n"
    "local cfg = sc.config.open('lrtest/machines.cfg')\n"
    "VOLT = cfg:get_int('general', 'voltage', 230, 0, 1000, 'Mains voltage')\n"
    "assert(cfg:get('general', 'motto', 'zap away', 'What it says') == 'zap away')\n"
    "assert(cfg:get_bool('general.wires', 'insulated', true, 'Are the wires insulated') == true)\n"
    "local l = cfg:get_list('general', 'colours', { 'red', 'black' }, 'Wire colours')\n"
    "assert(#l == 2 and l[2] == 'black')\n"
    "assert(cfg:has_changed())\n"
    "cfg:save()\n"
    "assert(not cfg:has_changed())\n";

/* the file Forge's Configuration.save writes for the gets above */
static const char *CFG_EXPECTED =
    "# Configuration file\n"
    "\n"
    "general {\n"
    "    # Wire colours\n"
    "    S:colours <\n"
    "        red\n"
    "        black\n"
    "     >\n"
    "\n"
    "    # What it says\n"
    "    S:motto=zap away\n"
    "\n"
    "    # Mains voltage [range: 0 ~ 1000, default: 230]\n"
    "    I:voltage=230\n"
    "\n"
    "    wires {\n"
    "        # Are the wires insulated [default: true]\n"
    "        B:insulated=true\n"
    "    }\n"
    "\n"
    "}\n"
    "\n";

/* a biome layer area of the overworld's generator (what both runs of the "nothing changes" check compare) */
static void sample_layers(int64_t seed, int *out, int n) {
    LayerStack *s = layers_create(seed, 0, 4, 4, -1);
    layers_get_gen(s, -n / 2, -n / 2, n, 1, out);
    layers_destroy(s);
}

/* [forgegui] the Forge layer's WorldEvent.PotentialSpawns over a vanilla world's list (spawner.c
 * g_forge_potential_spawns_hook): what a handler of its leaves - the first entry taken out, a creeper of its own added
 * (the same object every time: one number) - is the list the spawner draws from; cancelled, nothing */
static int g_forge_spawns_cancel, g_forge_spawns_seen;
static int forge_spawns(World *w, int cat, int x, int y, int z, ModSpawnEntry *e, int *orig, int n, int max) {
    (void)w; (void)cat; (void)x; (void)y; (void)z;
    g_forge_spawns_seen = n;
    if (g_forge_spawns_cancel) return -1;
    if (n < 1 || n >= max) return n;
    memmove(&e[0], &e[1], sizeof *e * (size_t)(n - 1));
    memmove(&orig[0], &orig[1], sizeof *orig * (size_t)(n - 1));
    e[n - 1].name = "creeper"; e[n - 1].weight = 77; e[n - 1].min = 1; e[n - 1].max = 2; e[n - 1].placement = 0;
    orig[n - 1] = -(1 << 29) - 3;
    return n;
}

static int has_name(const char **names, int *weights, int n, const char *name, int weight) {
    for (int i = 0; i < n; i++) if (!strcmp(names[i], name) && (weight < 0 || weights[i] == weight)) return 1;
    return 0;
}

static int g_pushed, g_pushed_lvl[16], g_pushed_item[16];
static void count_push(void *ctx, ItemStack st) {
    EnchData d[4];
    (void)ctx;
    if (g_pushed < 16) {
        g_pushed_item[g_pushed] = st.id;
        g_pushed_lvl[g_pushed] = ench_get_enchantments(&st, d, 4) == 1 ? d[0].level : 0;
    }
    g_pushed++;
    stack_free(&st);
}

static ItemStack potion_of(const char *item, const char *type) {
    ItemStack s = stack_make(item_by_name(item)->id, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(s.tag, "Potion", type);
    return s;
}

static void test_registries(const char *root) {
    char path[1200];
    /* ---- potions ---- */
    const ModPotionDef *zap = mods_reg_potion_by_name("lrtest:zap"), *jolt = mods_reg_potion_by_name("lrtest:jolt");
    CHECK(zap && zap->id == 0, "lrtest:zap took id %d, Forge's registry gives the first mod potion 0", zap ? zap->id : -1);
    CHECK(jolt && jolt->id == 28, "lrtest:jolt took id %d, expected 28 (past MobEffects' 27)", jolt ? jolt->id : -1);
    CHECK(potion_is_mod(0) && potion_is_valid(28) && !potion_is_valid(29), "the potion registry's view of the ids");
    CHECK(!strcmp(potion_name(0), "effect.lrtest.zap"), "the potion's key is %s", potion_name(0));
    CHECK(potion_liquid_color(0) == 0x22CCFF && potion_is_bad(28) && potion_is_instant(28), "colour, bad, instant");
    int id = -1;
    CHECK(potion_lookup("lrtest:jolt", &id) && id == 28, "Potion.getPotionFromResourceLocation found %d", id);
    CHECK(potion_lookup("minecraft:speed", &id) && id == EFF_SPEED, "vanilla's lookup still works");

    /* ---- potion types and brewing ---- */
    PotionSpec sp[4];
    CHECK(potion_type_effects("lrtest:long_zap", sp, 4) == 1 && sp[0].potion == 0 && sp[0].duration == 9600, "a mod type's effects");
    char canon[160];
    CHECK(!strcmp(potion_type_canonical("lrtest:zap", canon, sizeof canon), "lrtest:zap"), "the type is known: %s", canon);
    ItemStack awk = potion_of("potion", "minecraft:awkward");
    ItemStack rb = stack_make(item_by_name("redstone_block")->id, 1, 0), rs = stack_make(item_by_name("redstone")->id, 1, 0);
    CHECK(potion_helper_is_reagent(&rb), "a block a mod's mix names is a reagent");
    CHECK(potion_helper_has_conversions(&awk, &rb), "awkward + redstone block converts");
    ItemStack z = potion_helper_do_reaction(&rb, &awk);
    CHECK(z.tag && !strcmp(nbt_string(z.tag, "Potion", ""), "lrtest:zap"), "awkward + redstone block = %s", z.tag ? nbt_string(z.tag, "Potion", "") : "(none)");
    ItemStack lz = potion_helper_do_reaction(&rs, &z);
    CHECK(lz.tag && !strcmp(nbt_string(lz.tag, "Potion", ""), "lrtest:long_zap"), "zap + redstone = long_zap");
    ItemStack sugar = stack_make(item_by_name("sugar")->id, 1, 0);
    ItemStack sw = potion_helper_do_reaction(&sugar, &awk);
    CHECK(sw.tag && !strcmp(nbt_string(sw.tag, "Potion", ""), "minecraft:swiftness"), "vanilla's mixes are untouched");
    ItemStack slime = stack_make(item_by_name("slime_ball")->id, 1, 0);
    ItemStack sp2 = potion_helper_do_reaction(&slime, &z);
    CHECK(sp2.id == item_by_name("splash_potion")->id && sp2.tag && !strcmp(nbt_string(sp2.tag, "Potion", ""), "lrtest:zap"),
          "a container mix keeps the type");
    ItemStack bottle = stack_make(item_by_name("glass_bottle")->id, 1, 0), dia = stack_make(item_by_name("diamond")->id, 1, 0), xp = {0};
    CHECK(potion_helper_is_reagent(&dia) && mods_reg_brew_is_input(&bottle), "a BrewingRecipe's ingredient and input");
    CHECK(mods_reg_brew_recipe_output(&bottle, &dia, &xp) && xp.id == item_by_name("experience_bottle")->id, "the BrewingRecipe brews");
    stack_free(&awk); stack_free(&z); stack_free(&lz); stack_free(&sw); stack_free(&sp2); stack_free(&xp);

    /* the potion item's colour (PotionUtils.getColor over the type's effects) */
    ItemStack zp = potion_of("potion", "lrtest:zap");
    CHECK(potion_color_from_stack(&zp) == 0x22CCFF, "a mod type's potion is its effect's colour (%06x)", potion_color_from_stack(&zp));
    stack_free(&zp);

    /* ---- enchantments ---- */
    CHECK(ench_exists(11) && ench_lookup("lrtest:shock") == 11, "the enchantment is id 11");
    int pos10 = -1, pos11 = -1, pos16 = -1;
    for (int i = 0; i < ench_count(); i++) {
        if (ench_id_at(i) == 10) pos10 = i;
        if (ench_id_at(i) == 11) pos11 = i;
        if (ench_id_at(i) == 16) pos16 = i;
    }
    CHECK(pos10 >= 0 && pos11 == pos10 + 1 && pos16 == pos11 + 1, "Enchantment.REGISTRY order puts 11 between 10 and 16");
    CHECK(ench_min_enchantability(11, 2) == 20 && ench_max_enchantability(11, 2) == 25, "enchantability lines");
    CHECK(ench_rarity_weight(11) == 2 && ench_max_level(11) == 3, "rarity and levels");
    CHECK(!ench_compatible(11, ENCH_SHARPNESS) && !ench_compatible(ENCH_SHARPNESS, 11) && ench_compatible(11, ENCH_KNOCKBACK),
          "canApplyTogether both ways");
    ItemStack sword = stack_make(item_by_name("diamond_sword")->id, 1, 0), pick = stack_make(item_by_name("diamond_pickaxe")->id, 1, 0);
    CHECK(ench_can_apply(11, &sword) && !ench_can_apply(11, &pick), "a weapon enchantment applies to a sword alone");
    EnchData d[64];
    int nd = ench_get_datas(30, &sword, 0, d, 64), found = 0;
    for (int i = 0; i < nd; i++) if (d[i].id == 11 && d[i].level == 3) found = 1;
    CHECK(found, "getEnchantmentDatas at 30 offers shock III");
    ench_add_to_stack(&sword, 11, 2);
    CHECK(fabsf(ench_modifier_for_creature(&sword, CREATURE_UNDEFINED) - 3.0f) < 1e-4f &&
          fabsf(ench_modifier_for_creature(&sword, CREATURE_UNDEAD) - 13.0f) < 1e-4f, "calcDamageByCreature from Lua");

    /* ---- the creative tabs: the books at their registry place, the potions after each potion item's vanilla ones ---- */
    g_pushed = 0;
    mods_reg_creative_between(5, 403, "10:1", 403, "16:1", count_push, NULL);
    CHECK(g_pushed == 3 && g_pushed_lvl[0] == 1 && g_pushed_lvl[2] == 3, "search: shock I..III between curse of binding and sharpness (%d)", g_pushed);
    g_pushed = 0;
    mods_reg_creative_between(9, 403, "10:1", 403, "16:5", count_push, NULL);
    CHECK(g_pushed == 1 && g_pushed_lvl[0] == 3, "combat: shock III alone (%d)", g_pushed);
    g_pushed = 0;
    mods_reg_creative_between(8, 403, "10:1", 403, "32:5", count_push, NULL);
    CHECK(g_pushed == 0, "tools: a weapon enchantment's book is not on it (%d)", g_pushed);
    g_pushed = 0;
    mods_reg_creative_between(10, 373, "minecraft:luck", 438, "minecraft:water", count_push, NULL);
    CHECK(g_pushed == 2 && g_pushed_item[0] == 373, "brewing: the two mod types after vanilla's potions (%d)", g_pushed);
    g_pushed = 0;
    mods_reg_creative_between(10, 373, "minecraft:luck", 373, "minecraft:luck", count_push, NULL);
    CHECK(g_pushed == 0, "nothing between two of vanilla's own (%d)", g_pushed);

    /* ---- biomes ---- */
    CHECK(biome_valid(40) && gen_biomes[40].lua && gen_biomes[40].cls == BC_PLAINS, "zap_fields is biome 40, a plains");
    CHECK(gen_biomes[41].trees == 12 && gen_biomes[41].cls == BC_FOREST, "the decorator's numbers");
    CHECK(gen_biome_sky_color(41) == 0x123456 && gen_biome_sky_color(40) == -1 && gen_biome_sky_color(1) == -1, "getSkyColorByTemp");
    CHECK(!biome_equal_or_mesa_plateau(40, 1), "a mod's biome is a class of its own (isEqualTo)");
    CHECK(biome_manager_modded(BMT_WARM) && biome_manager_count(BMT_WARM) == 7 && biome_manager_at(BMT_WARM, 6, NULL) == 40,
          "BiomeManager.addBiome(WARM)");
    CHECK(!biome_manager_modded(BMT_COOL), "the lists nobody touched are not modded");
    CHECK(biome_manager_village_allowed(40) && biome_manager_spawn_allowed(40), "village and spawn biomes");
    int type_magic = mods_reg_biome_type_index("MAGICAL");
    CHECK(mods_reg_biome_types(40) & ((uint64_t)1 << type_magic), "BiomeDictionary types");
    uint64_t grove = mods_reg_biome_types(41);
    /* makeBestGuess: 12 trees but high humidity (rainfall above 0.85) is neither a jungle (temperature 0.7) nor a forest */
    CHECK((grove & ((uint64_t)1 << mods_reg_biome_type_index("DENSE"))) && (grove & ((uint64_t)1 << mods_reg_biome_type_index("WET"))) &&
          !(grove & ((uint64_t)1 << mods_reg_biome_type_index("FOREST"))), "makeBestGuess for a biome with no types: dense and wet");
    static int ids[256 * 256];
    int n40 = 0;
    for (int64_t seed = 1; seed <= 8 && !n40; seed++) {
        LayerStack *s = layers_create(seed, 0, 4, 4, -1);
        layers_get_gen(s, -128, -128, 256, 256, ids);
        for (int i = 0; i < 256 * 256; i++) n40 += ids[i] == 40;
        if (getenv("LUAREG_DEBUG")) { int cnt[256] = {0}; for (int i = 0; i < 65536; i++) cnt[ids[i] & 255]++; for (int b = 0; b < 256; b++) if (cnt[b]) printf("biome %d: %d\n", b, cnt[b]); }
        layers_destroy(s);
    }
    CHECK(n40 > 0, "the overworld's layers place zap_fields (%d cells)", n40);

    /* ---- sound events and professions ---- */
    CHECK(mods_reg_sound_id("lrtest:zap") >= 500, "the sound event follows vanilla's (%d)", mods_reg_sound_id("lrtest:zap"));
    CHECK(g_villager_mod_hooks && g_villager_mod_hooks->profession_count() == 7, "seven professions");
    CHECK(g_villager_mod_hooks->profession_id("lrtest:electrician") == 6 &&
          !strcmp(g_villager_mod_hooks->profession_name(6), "lrtest:electrician") &&
          !strcmp(g_villager_mod_hooks->profession_name(0), "minecraft:farmer"), "profession names");
    CHECK(g_villager_mod_hooks->career_count(6) == 1 && !strcmp(g_villager_mod_hooks->career_name(6, 1), "wirer"), "careers");

    /* ---- advancement conditions ---- */
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"forge:mod_loaded\",\"modid\":\"lrtest\"}]") == 1, "mod_loaded");
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"forge:mod_loaded\",\"modid\":\"nope\"}]") == 0, "mod_loaded, absent");
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"forge:not\",\"value\":{\"type\":\"forge:false\"}},"
                                            "{\"type\":\"minecraft:item_exists\",\"item\":\"minecraft:stick\"}]") == 1, "not / item_exists");
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"always\",\"value\":true}]") == 1, "the mod's own condition type");
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"always\",\"value\":false}]") == 0, "the mod's own, unmet");
    CHECK(mods_reg_adv_conditions("lrtest", "[{\"type\":\"mod_loaded\",\"modid\":\"lrtest\"}]") == -1, "no namespace: the mod's");
    CHECK(mods_reg_adv_conditions("minecraft", "[]") == -2, "not a Lua mod's namespace");

    /* ---- Configuration ---- */
    snprintf(path, sizeof path, "%s/config/lrtest/machines.cfg", g_dir);
    size_t len = 0;
    char *text = (char *)file_read(path, &len);
    CHECK(text && len == strlen(CFG_EXPECTED) && !memcmp(text, CFG_EXPECTED, len), "Configuration.save's file:\n%.*s", (int)len, text ? text : "");
    free(text);
    (void)root;
}

/* a world: potions on an entity, attribute modifiers, isReady / performEffect, an instant one; an enchantment's
 * onEntityDamaged; spawn lists; a villager's trades */
static void test_world(const char *root) {
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/build/tmp/luaregtest/world", root);
    rm_tree(dir);
    World *w = world_create(dir, "luareg", 4242, 1, "flat");
    if (!w) { CHECK(0, "a scratch world"); return; }
    for (int cx = -1; cx <= 1; cx++) for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
    Entity *zb = entity_create(w, entity_type_by_name("minecraft:zombie"));
    entity_set_position(zb, 8.5, 5.0, 8.5);
    world_add_entity(w, zb);
    double speed0 = entity_attribute(zb, ATTR_MOVEMENT_SPEED);
    entity_add_potion(zb, 0, 25, 1, 0, 1);
    CHECK(entity_potion_duration(zb, 0) == 25, "a mod potion of id 0 on an entity");
    CHECK(fabs(entity_attribute(zb, ATTR_MOVEMENT_SPEED) - speed0 * 1.2) < 1e-6, "its modifier: +10%% x (amp + 1): %f -> %f",
          speed0, entity_attribute(zb, ATTR_MOVEMENT_SPEED));
    zb->motionY = 0;
    for (int i = 0; i < 5; i++) potion_tick_effects(zb);   /* 25 .. 21: isReady at 20 not yet */
    CHECK(zb->motionY == 0, "performEffect waited for isReady");
    potion_tick_effects(zb);                               /* 20 */
    CHECK(fabs(zb->motionY - 6.0) < 1e-9, "performEffect ran with the amplifier (motionY %f)", zb->motionY);
    for (int i = 0; i < 25; i++) potion_tick_effects(zb);
    CHECK(entity_potion_duration(zb, 0) == 0 && fabs(entity_attribute(zb, ATTR_MOVEMENT_SPEED) - speed0) < 1e-9,
          "the effect ran out and its modifier went");
    /* milk: Forge's curePotionEffects, each effect whose isCurativeItem holds; zap is cured by a golden apple alone */
    entity_add_potion(zb, 0, 200, 0, 0, 1);
    entity_add_potion(zb, EFF_SPEED, 200, 0, 0, 1);
    ItemStack milk = stack_make(item_by_name("milk_bucket")->id, 1, 0);
    entity_potion_drink(zb, &milk);
    CHECK(entity_potion_duration(zb, 0) > 0 && entity_potion_duration(zb, EFF_SPEED) == 0, "milk cures speed, not zap");
    ItemStack gapple = stack_make(item_by_name("golden_apple")->id, 1, 0);
    CHECK(mods_reg_potion_cured_by(0, &gapple) && !mods_reg_potion_cured_by(0, &milk) && mods_reg_potion_cured_by(EFF_SPEED, &milk),
          "getCurativeItems");
    potion_remove_active(zb, 0);
    potion_apply_instant(zb, 28, 0, zb, zb, 0.75);
    CHECK(fabs(zb->motionX - 0.75) < 1e-9, "affectEntity of the instant one (health factor %f)", zb->motionX);

    /* onEntityDamaged over the attacker's main hand */
    Entity *sk = entity_create(w, entity_type_by_name("minecraft:skeleton"));
    entity_set_position(sk, 10.5, 5.0, 8.5);
    world_add_entity(w, sk);
    ItemStack sword = stack_make(item_by_name("diamond_sword")->id, 1, 0);
    ench_add_to_stack(&sword, 11, 3);
    stack_free(living_slot(sk, EQ_MAINHAND));
    *living_slot(sk, EQ_MAINHAND) = sword;
    zb->motionZ = 0;
    combat_apply_arthropod(sk, zb);
    CHECK(fabs(zb->motionZ - 3.0) < 1e-9, "onEntityDamaged ran with the level (motionZ %f)", zb->motionZ);

    /* spawn lists: a mod biome's own creature list, addSpawn on vanilla's plains (updated in place, and new) */
    Chunk *c = world_get_chunk(w, 0, 0);
    const char *names[64];
    int weights[64];
    c->biomes[0] = 40;
    int n = spawner_possible_creatures(w, CAT_CREATURE, 0, 5, 0, names, weights, 64);
    CHECK(n == 1 && has_name(names, weights, n, "cow", 5), "zap_fields' creatures are its own (%d)", n);
    n = spawner_possible_creatures(w, CAT_MONSTER, 0, 5, 0, names, weights, 64);
    CHECK(has_name(names, weights, n, "spider", 100), "its monsters are its class's");
    c->biomes[0] = 1;
    n = spawner_possible_creatures(w, CAT_MONSTER, 0, 5, 0, names, weights, 64);
    CHECK(has_name(names, weights, n, "blaze", 3) && has_name(names, weights, n, "zombie", 7) && !has_name(names, weights, n, "zombie", 95),
          "plains' monsters with addSpawn's blaze and the zombie's weight replaced");
    {
        int origs[64], all = n, m;
        g_forge_potential_spawns_hook = forge_spawns;
        m = spawner_potential_spawns(w, CAT_MONSTER, 0, 5, 0, names, weights, origs, 64);
        CHECK(g_forge_spawns_seen == all && m == all && has_name(names, weights, m, "creeper", 77) && origs[m - 1] == -(1 << 29) - 3 &&
              origs[0] == 1, "PotentialSpawns on the Forge layer's bus for plains: %d of %d, the creeper %d", m, all, origs[m - 1]);
        g_forge_spawns_cancel = 1;
        m = spawner_potential_spawns(w, CAT_MONSTER, 0, 5, 0, names, weights, origs, 64);
        CHECK(m == 0, "a cancelled PotentialSpawns left %d entries", m);
        g_forge_spawns_cancel = 0;
        g_forge_potential_spawns_hook = NULL;
    }

    /* a villager of the mod's profession: its career's trades, from the villager's Random */
    Nbt *vt = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(vt, "id", "minecraft:villager");
    nbt_set_int(vt, TAG_INT, "Profession", 6);
    nbt_set_string(vt, "ProfessionName", "lrtest:electrician");
    Nbt *pos = nbt_add(vt, nbt_new(TAG_LIST, "Pos"));
    pos->list_type = TAG_DOUBLE;
    for (int i = 0; i < 3; i++) { Nbt *dd = nbt_add(pos, nbt_new(TAG_DOUBLE, NULL)); dd->v.d = i == 1 ? 5.0 : 4.5; }
    Entity *v = entity_create_from_nbt(w, vt, 1);
    nbt_free(vt);
    int count = 0;
    MerchantRecipe *r = v ? villager_get_recipes(v, &count) : NULL;
    CHECK(r && count == 3, "the wirer's first level has three trades (%d)", count);
    if (r && count == 3) {
        CHECK(r[2].buy1.count == 2 && r[2].buy2.id == item_by_name("book")->id && r[2].sell.id == item_by_name("name_tag")->id &&
              r[2].max_uses == 3, "a fixed MerchantRecipe");
        CHECK(r[0].buy1.id == item_by_name("redstone")->id && r[0].buy1.count >= 10 && r[0].buy1.count <= 12 &&
              r[0].sell.id == item_by_name("emerald")->id, "EmeraldForItems: %d redstone", r[0].buy1.count);
        CHECK(r[1].buy1.id == item_by_name("emerald")->id && r[1].buy1.count >= 1 && r[1].buy1.count <= 3 &&
              r[1].sell.id == item_by_name("glowstone")->id, "the mod's ITradeList function");
    }
    world_close(w);
}

/* the numbering a world keeps: a map that differs from the game's is translated both ways */
static void test_regids(void) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *fml = nbt_add(root, nbt_new(TAG_COMPOUND, "FML"));
    Nbt *regs = nbt_add(fml, nbt_new(TAG_COMPOUND, "Registries"));
    struct { const char *reg, *k; int v; } E[] = {
        {"minecraft:potions", "lrtest:zap", 30}, {"minecraft:potions", "gone:fizz", 31},
        {"minecraft:enchantments", "lrtest:shock", 50}, {"minecraft:enchantments", "gone:spark", 51},
        {"minecraft:biomes", "lrtest:zap_fields", 41}, {"minecraft:biomes", "lrtest:grove", 40},
    };
    for (size_t i = 0; i < sizeof E / sizeof E[0]; i++) {
        Nbt *r = nbt_get(regs, E[i].reg);
        if (!r) { r = nbt_add(regs, nbt_new(TAG_COMPOUND, E[i].reg)); Nbt *l = nbt_add(r, nbt_new(TAG_LIST, "ids")); l->list_type = TAG_COMPOUND; }
        Nbt *e = nbt_add(nbt_get(r, "ids"), nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", E[i].k);
        nbt_set_int(e, TAG_INT, "V", E[i].v);
    }
    void *maps = world_regids_build(root, "test");
    /* a chunk as the world has it */
    Nbt *chunk = nbt_new(TAG_COMPOUND, "");
    Nbt *lvl = nbt_add(chunk, nbt_new(TAG_COMPOUND, "Level"));
    Nbt *bio = nbt_add(lvl, nbt_new(TAG_BYTE_ARRAY, "Biomes"));
    bio->count = 256;
    bio->bytes = xcalloc(256, 1);
    bio->bytes[0] = 41; bio->bytes[1] = 40; bio->bytes[2] = 1;
    Nbt *ents = nbt_add(lvl, nbt_new(TAG_LIST, "Entities"));
    ents->list_type = TAG_COMPOUND;
    Nbt *zb = nbt_add(ents, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(zb, "id", "minecraft:zombie");
    Nbt *ae = nbt_add(zb, nbt_new(TAG_LIST, "ActiveEffects"));
    ae->list_type = TAG_COMPOUND;
    int effects[3] = {30, 31, 1};
    for (int i = 0; i < 3; i++) { Nbt *ef = nbt_add(ae, nbt_new(TAG_COMPOUND, NULL)); nbt_set_int(ef, TAG_BYTE, "Id", effects[i]); }
    Nbt *hand = nbt_add(zb, nbt_new(TAG_LIST, "HandItems"));
    hand->list_type = TAG_COMPOUND;
    Nbt *it = nbt_add(hand, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(it, "id", "minecraft:diamond_sword");
    Nbt *tag = nbt_add(it, nbt_new(TAG_COMPOUND, "tag"));
    Nbt *en = nbt_add(tag, nbt_new(TAG_LIST, "ench"));
    en->list_type = TAG_COMPOUND;
    int enchs[3] = {50, 51, 16};
    for (int i = 0; i < 3; i++) {
        Nbt *ec = nbt_add(en, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_int(ec, TAG_SHORT, "id", enchs[i]);
        nbt_set_int(ec, TAG_SHORT, "lvl", 1);
    }
    world_regids_chunk(maps, chunk, 0);
    CHECK(bio->bytes[0] == 40 && bio->bytes[1] == 41 && bio->bytes[2] == 1, "biomes to the game's: %d %d %d", bio->bytes[0], bio->bytes[1], bio->bytes[2]);
    CHECK(ae->count == 2 && nbt_int(ae->children[0], "Id", -1) == 0 && nbt_int(ae->children[1], "Id", -1) == 1,
          "effects: zap 30 -> 0, a missing one dropped, vanilla's kept (%d left)", ae->count);
    CHECK(nbt_int(en->children[0], "id", -1) == 11 && nbt_int(en->children[1], "id", 0) < 0 && nbt_int(en->children[2], "id", -1) == 16,
          "enchantments: shock 50 -> 11, a missing one held aside (%d), vanilla's kept", (int)nbt_int(en->children[1], "id", 0));
    world_regids_chunk(maps, chunk, 1);
    CHECK(bio->bytes[0] == 41 && bio->bytes[1] == 40, "biomes back to the world's");
    CHECK(nbt_int(ae->children[0], "Id", -1) == 30, "the effect back to 30");
    CHECK(nbt_int(en->children[0], "id", -1) == 50 && nbt_int(en->children[1], "id", -1) == 51, "the enchantments back, the missing one too");
    /* what is written: every registry, the missing names kept */
    Nbt *out = nbt_new(TAG_COMPOUND, "Registries");
    world_regids_write(maps, out);
    Nbt *pl = nbt_get(nbt_get(out, "minecraft:potions"), "ids");
    int saw_zap = 0, saw_gone = 0, saw_jolt = -1, saw_speed = 0;
    for (int i = 0; pl && i < pl->count; i++) {
        const char *k = nbt_string(pl->children[i], "K", "");
        int v = (int)nbt_int(pl->children[i], "V", -1);
        if (!strcmp(k, "lrtest:zap")) saw_zap = v == 30;
        if (!strcmp(k, "gone:fizz")) saw_gone = v == 31;
        if (!strcmp(k, "lrtest:jolt")) saw_jolt = v;
        if (!strcmp(k, "minecraft:speed")) saw_speed = v == 1;
    }
    CHECK(saw_zap && saw_gone && saw_speed, "the potions map keeps the world's numbers");
    CHECK(saw_jolt == 28, "a potion the world had not seen keeps the game's number when it is free (%d)", saw_jolt);
    CHECK(nbt_get(out, "minecraft:soundevents") && nbt_get(out, "minecraft:villagerprofessions") && nbt_get(out, "minecraft:potiontypes"),
          "the other registries are written");
    nbt_free(out);
    nbt_free(chunk);
    world_regids_free(maps);
    /* a vanilla world (no map): the game's numbers, nothing translated */
    Nbt *empty = nbt_new(TAG_COMPOUND, "");
    maps = world_regids_build(empty, "vanilla");
    Nbt *c2 = nbt_new(TAG_COMPOUND, "");
    Nbt *l2 = nbt_add(c2, nbt_new(TAG_COMPOUND, "Level"));
    Nbt *b2 = nbt_add(l2, nbt_new(TAG_BYTE_ARRAY, "Biomes"));
    b2->count = 256;
    b2->bytes = xcalloc(256, 1);
    b2->bytes[0] = 40;
    world_regids_chunk(maps, c2, 0);
    CHECK(b2->bytes[0] == 40, "a world with no map uses the game's numbers");
    nbt_free(c2);
    nbt_free(empty);
    world_regids_free(maps);
    nbt_free(root);
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char path[1200];
    setvbuf(stdout, NULL, _IONBF, 0);

    /* nothing registered, nothing changes: the overworld's layers before any mod */
    static int before[2048], after[2048];
    sample_layers(987654321LL, before, 2048);

    snprintf(g_dir, sizeof g_dir, "%s/build/tmp/luaregtest", root);
    rm_tree(g_dir);
    snprintf(path, sizeof path, "%s/mods/lrtest", g_dir);
    dir_create_all(path);
    snprintf(path, sizeof path, "%s/mods/lrtest/mod.json", g_dir);
    write_file(path, "{\"id\":\"lrtest\",\"name\":\"Lua registries test\",\"version\":\"1\"}");
    snprintf(path, sizeof path, "%s/mods/lrtest/init.lua", g_dir);
    write_file(path, MOD_LUA);

    mods_init(g_dir);
    CHECK(mods_count() == 1, "the test mod did not load: %s", mods_failed_count() ? "see the log" : "");
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();

    if (mods_count() == 1) {
        test_registries(root);
        test_world(root);
        test_regids();
    }

    mods_shutdown();
    CHECK(mods_reg_potion_count() == 0 && mods_reg_ench_count() == 0 && mods_reg_biome_count() == 0 && !biome_valid(40),
          "mods_shutdown undid every registration");
    CHECK(!potion_is_valid(0) && !ench_exists(11) && !biome_manager_modded(BMT_WARM), "and the engine's views of them");
    sample_layers(987654321LL, after, 2048);
    CHECK(!memcmp(before, after, sizeof before), "the overworld's layers draw what they drew before any mod");

    printf("test_luareg: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
