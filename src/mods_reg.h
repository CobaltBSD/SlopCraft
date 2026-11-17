/* mods_reg.h - the registries past blocks, items, mobs and dimensions, as the Lua mods fill them: Forge's potions,
 * potion types and brewing recipes, enchantments, biomes (with Forge's BiomeManager and BiomeDictionary), villager
 * professions with their careers and trades, and sound events (ForgeRegistries.POTIONS, POTION_TYPES, ENCHANTMENTS,
 * BIOMES, VILLAGER_PROFESSIONS, SOUND_EVENTS). The engine's own registries stay where they are (potion.c,
 * gui_enchant.c, gen_biome.c, mobs_passive2.c, sound.c); each asks here for an id it does not know, the way it asks
 * the Forge layer through its hooks for a Forge mod's. Implemented in mods_reg.c; the Lua side is mod_lua_reg.c.
 *
 * IDS. Each entry gets the number Forge's registry would give it - the lowest one free (a potion 0 and then 28 up, an
 * enchantment 11 up, a biome 40 up), vanilla's own never moving - and the Lua mods register before the Forge layer
 * starts, which then reserves their numbers in Forge's registries (slopcraft.forge.Registrar). A world keeps the
 * numbers it was saved with in level.dat's FML/Registries, as FML does; the chunks, entities and items of a world
 * whose numbers differ are translated as they load and save (world_regids_*, below), so installing or removing a mod
 * never turns one potion, enchantment or biome into another in an existing world.
 *
 * Nothing registered, nothing changes: every engine call site tests a count first, and vanilla's own registries,
 * lists, orders and random draws are untouched until a mod adds to them. */
#ifndef SC_MODS_REG_H
#define SC_MODS_REG_H

#include <stddef.h>
#include <stdint.h>
#include "mathx.h"

struct Entity;
struct World;
struct ItemStack;
struct DamageSource;
struct Nbt;

/* ================================================================== potions (Forge's Potion) */
typedef struct ModPotionAttr { int attr; char uuid[40]; double amount; int op; } ModPotionAttr;
typedef struct ModPotionDef {
    char mod[64], name[64], full[128];   /* "coppermagic:copper_sight" */
    int id;                     /* its number in Forge's potion registry: 0, then past vanilla's 27 (< 256) */
    char key[160];              /* Potion.getName: the translation key ("effect.coppermagic.copper_sight") */
    char display[128];          /* the English name when no .lang file has the key */
    int color;                  /* getLiquidColor, 0xRRGGBB */
    int bad, beneficial, instant;   /* isBadEffect, isBeneficial, isInstant */
    int icon_index;             /* getStatusIconIndex on vanilla's inventory.png, -1: hasStatusIcon false */
    char icon[200];             /* an 18x18 picture of the mod's own (renderInventoryEffect / renderHUDEffect): its
                                 * texture in the mod layer's path ("textures/<mod>/gui/effects.png"), "" none */
    int icon_u, icon_v, icon_size;   /* where in that texture, and the texture's size (256 when not given) */
    int attr_count;             /* registerPotionAttributeModifier */
    ModPotionAttr attrs[8];
    int has_ready, has_perform, has_affect;   /* the mod's isReady / performEffect / affectEntity */
    int curative_count;         /* getCurativeItems: what cures it (curePotionEffects), milk unless the mod says */
    char curative[8][128];
    int curative_set;
} ModPotionDef;

int  mods_reg_potion(ModPotionDef *d, const char **err);        /* gives d->id; 0 and *err on failure */
int  mods_reg_potion_count(void);
const ModPotionDef *mods_reg_potion_at(int i);
const ModPotionDef *mods_reg_potion_by_id(int id);
const ModPotionDef *mods_reg_potion_by_name(const char *full);
int  mods_reg_potion_cured_by(int potion, const struct ItemStack *st);   /* isCurativeItem */

/* ================================================================== potion types (PotionType) and brewing */
typedef struct ModPotionTypeDef {
    char mod[64], name[64], full[128];   /* the name an item's "Potion" tag holds */
    char base[64];              /* PotionType.baseName: potion.effect.<base>, splash_potion.effect.<base>, ... */
    char display[128];          /* "Copper Sight": "Potion of Copper Sight" when no .lang file names it */
    int id;                     /* past vanilla's 37 */
    int effect_count;
    struct { int potion, duration, amplifier, ambient, particles; } effects[8];
} ModPotionTypeDef;
int  mods_reg_potion_type(ModPotionTypeDef *d, const char **err);
int  mods_reg_potion_type_count(void);
const ModPotionTypeDef *mods_reg_potion_type_at(int i);
const ModPotionTypeDef *mods_reg_potion_type_by_name(const char *full);   /* "mod:name"; NULL for vanilla's */

/* PotionHelper.addMix (a type and an ingredient to another type), addContainerRecipe (an item and an ingredient to
 * another item, the type kept: potion + gunpowder = splash) and Forge's BrewingRecipeRegistry.addRecipe (an input
 * item, an ingredient - an item or "ore:name" - and the stack it brews into). Items are "mod:name" or
 * "mod:name@meta"; without a meta any matches. */
int  mods_reg_brew_mix(const char *in_type, const char *ingredient, const char *out_type, const char **err);
int  mods_reg_brew_container(const char *in_item, const char *ingredient, const char *out_item, const char **err);
int  mods_reg_brew_recipe(const char *input, const char *ingredient, const char *output, int count, int meta,
                          const char *potion_type, const char **err);
/* tile_tick.c's brewing stand through Forge's BrewingRecipeRegistry: vanilla's PotionHelper first (its own mixes and
 * then the mods' added to it), then the mods' BrewingRecipes in the order they were added */
int  mods_reg_brew_any(void);                                    /* any mix or recipe a mod added */
int  mods_reg_brew_is_reagent(const struct ItemStack *s);        /* the mods' part of isValidIngredient */
int  mods_reg_brew_is_input(const struct ItemStack *s);          /* the mods' part of isValidInput */
/* the mods' answer for (input, ingredient): 1 and *out (fresh) when one brews, else 0. PotionHelper.doReaction tries
 * its POTION_ITEM_CONVERSIONS (vanilla's, then the mods' container mixes) before its POTION_TYPE_CONVERSIONS
 * (vanilla's, then the mods' type mixes); BrewingRecipeRegistry tries the mods' BrewingRecipes after all of that. */
int  mods_reg_brew_container_output(const struct ItemStack *potion, const struct ItemStack *ingredient, struct ItemStack *out);
int  mods_reg_brew_type_output(const struct ItemStack *potion, const struct ItemStack *ingredient, struct ItemStack *out);
int  mods_reg_brew_recipe_output(const struct ItemStack *input, const struct ItemStack *ingredient, struct ItemStack *out);

/* ================================================================== enchantments (Forge's Enchantment) */
enum { MOD_ENCH_CUSTOM_TYPE = -1 };   /* an EnumHelper.addEnchantmentType of the mod's: its can_enchant decides */
typedef struct ModEnchDef {
    char mod[64], name[64], full[128];
    int id;                     /* Forge's number: the lowest free, 11 for the first */
    char key[160], display[128];   /* Enchantment.getName ("enchantment.coppermagic.conductive") */
    int weight;                 /* Rarity.getWeight: 10, 5, 2, 1 */
    int type;                   /* EnumEnchantmentType (gui_enchant.c ET_*), or MOD_ENCH_CUSTOM_TYPE */
    int slots;                  /* applicableEquipmentTypes: bit per EQ_* */
    int min_level, max_level;
    int min_base, min_per_level;   /* getMinEnchantability(l) = min_base + (l - 1) * min_per_level */
    int max_base, max_per_level;   /* getMaxEnchantability: max_set ? max_base + (l - 1) * max_per_level : min + 5 */
    int max_set;
    int treasure, curse, allowed_on_books;
    int incompatible_count;     /* canApplyTogether is false for these (and for itself) */
    char incompatible[16][128];
    /* the mod's own methods (mod_lua_reg.c): getMin/MaxEnchantability, canApply, canApplyAtEnchantingTable,
     * canApplyTogether, the custom type's canEnchantItem, calcDamageByCreature, calcModifierDamage, onEntityDamaged,
     * onUserHurt */
    int has_min, has_max, has_can_apply, has_can_apply_table, has_compatible, has_type_fn;
    int has_damage_bonus, has_protection, has_on_damaged, has_on_user_hurt;
    int java;                   /* r4: a Forge mod's: every method is its Java object's (ModEnchJavaHooks) */
} ModEnchDef;
/* r4: a Forge mod's Enchantment, which the Forge layer adds once the mods have registered theirs, under the id Forge
 * gave it; what its class decides is asked of the object through these (src/forge/forge_sim.inc) */
typedef struct ModEnchJavaHooks {
    int   (*enchantability)(int id, int level, int max);                  /* getMin/MaxEnchantability */
    int   (*can_apply)(int id, const struct ItemStack *st, int table);   /* canApply / canApplyAtEnchantingTable */
    int   (*together)(int id, int other);                                 /* canApplyTogether */
    int   (*type_can)(int id, const char *item);                          /* a mod type's canEnchantItem */
    float (*damage)(int id, int level, int creature_attribute);           /* calcDamageByCreature */
    int   (*protection)(int id, int level, const struct DamageSource *s); /* calcModifierDamage */
    void  (*effect)(int id, int hurt, struct Entity *user, struct Entity *other, int level);   /* onEntityDamaged / onUserHurt */
} ModEnchJavaHooks;
int  mods_reg_ench_java(ModEnchDef *d, const ModEnchJavaHooks *h, const char **err);
int  mods_reg_ench(ModEnchDef *d, const char **err);
int  mods_reg_ench_count(void);
const ModEnchDef *mods_reg_ench_at(int i);
const ModEnchDef *mods_reg_ench_by_id(int id);
const ModEnchDef *mods_reg_ench_by_name(const char *full);
int  mods_reg_ench_min_ench(const ModEnchDef *d, int level);
int  mods_reg_ench_max_ench(const ModEnchDef *d, int level);
int  mods_reg_ench_type_can(const ModEnchDef *d, int item_id);   /* type.canEnchantItem */
int  mods_reg_ench_can_apply(const ModEnchDef *d, const struct ItemStack *st);         /* canApply */
int  mods_reg_ench_can_apply_table(const ModEnchDef *d, const struct ItemStack *st);   /* canApplyAtEnchantingTable */
int  mods_reg_ench_apply_together(const ModEnchDef *d, int other);                    /* canApplyTogether(other) */
float mods_reg_ench_damage_bonus(const ModEnchDef *d, int level, int creature_attribute);
int  mods_reg_ench_protection(const ModEnchDef *d, int level, const struct DamageSource *s);
void mods_reg_ench_on_damaged(const ModEnchDef *d, struct Entity *user, struct Entity *target, int level);
void mods_reg_ench_on_user_hurt(const ModEnchDef *d, struct Entity *user, struct Entity *attacker, int level);

/* ================================================================== villager professions (VillagerRegistry) */
typedef struct ModProfessionDef {
    char mod[64], name[64], full[128];
    int id;                     /* past vanilla's six, in registration order */
    char skin[200], zombie_skin[200];   /* the mod layer's paths ("textures/<mod>/entity/villager/smith.png") */
    int career_count;
    char careers[16][64];       /* VillagerCareer names: entity.Villager.<name> */
    char career_display[16][128];
} ModProfessionDef;
int  mods_reg_profession(ModProfessionDef *d, const char **err);
int  mods_reg_profession_count(void);
const ModProfessionDef *mods_reg_profession_at(int i);
/* a trade a mod adds to a career: VillagerCareer.addTrade(level, ITradeList). profession and career are names
 * ("minecraft:librarian", "cartographer"); kind one of MOD_TRADE_*, or MOD_TRADE_FN for the mod's own code */
enum { MOD_TRADE_FN, MOD_TRADE_EMERALD_FOR_ITEMS, MOD_TRADE_ITEM_FOR_EMERALDS, MOD_TRADE_ITEM_AND_EMERALD,
       MOD_TRADE_ENCHANTED_ITEM, MOD_TRADE_ENCHANTED_BOOK, MOD_TRADE_FIXED };
typedef struct ModTradeDef {
    char profession[128], career[64];
    int level;                  /* 1.. */
    int kind;
    int handle;                 /* MOD_TRADE_FN: the front end's */
    char item[128], item2[128]; /* EmeraldForItems / ListItemForEmeralds / ListEnchantedItemForEmeralds' item;
                                 * ItemAndEmeraldToItem's bought item and sold item2 */
    int p1, p2, q1, q2;         /* PriceInfo (first, second); ItemAndEmeraldToItem's selling PriceInfo in q */
    /* MOD_TRADE_FIXED: a recipe as it stands (count in the specs' "@meta#count") */
    char buy1[160], buy2[160], sell[160];
    int max_uses;
} ModTradeDef;
int  mods_reg_trade(const ModTradeDef *t, const char **err);
/* the VillagerModHooks the engine's villagers see (entity.h's g_villager_mod_hooks) answer for these and pass the
 * rest to the Forge layer's (villager_set_forge_hooks) */

/* ================================================================== sound events */
int  mods_reg_sound(const char *full, const char **err);         /* SoundEvent registered: its id, -1 on failure */
int  mods_reg_sound_count(void);
const char *mods_reg_sound_at(int i);
int  mods_reg_sound_id(const char *full);                        /* -1 when no mod registered it */

/* ================================================================== biomes */
typedef struct ModBiomeSpawn { int category; char entity[128]; int weight, min, max; } ModBiomeSpawn;
typedef struct ModBiomeDef {
    char mod[64], name[64], full[128];
    char display[128];          /* BiomeProperties' name (Biome.getBiomeName, the debug screen) */
    int id;                     /* 40 up, below 256 */
    char base[64];              /* the vanilla biome class it extends ("plains", "forest", "taiga", ...; "" Biome) */
    float base_height, height_variation, temperature, rainfall;
    int water_color, snow, rain;
    int grass_color, foliage_color;      /* -1: the colour maps at its climate */
    int sky_color;                       /* getSkyColorByTemp, -1: vanilla's from the temperature */
    uint16_t top_block, filler_block;    /* legacy (id << 4 | meta) */
    /* BiomeDecorator: -1 keeps the base class's own */
    int trees, flowers, grass, dead_bush, mushrooms, reeds, cacti, gravel, sand, clay, big_mushrooms, waterlily;
    float extra_tree_chance;    /* < 0: the base class's */
    char mutation_of[128];      /* BiomeProperties.setBaseBiome: this is that biome's mutation */
    float spawning_chance;      /* getSpawningChance; < 0: 0.1 */
    int spawn_set[4];           /* a category whose list the mod gives in full (the base class's dropped) */
    int spawn_count;
    ModBiomeSpawn spawns[32];
    uint64_t types;             /* BiomeDictionary types (bits of the names in mods_reg.c) */
    int has_decorate, has_tree;
} ModBiomeDef;
int  mods_reg_biome(ModBiomeDef *d, const char **err);
int  mods_reg_biome_count(void);
const ModBiomeDef *mods_reg_biome_at(int i);
const ModBiomeDef *mods_reg_biome_by_id(int id);
int  mods_reg_biome_id(const char *name);       /* a Lua biome's or vanilla's ("minecraft:plains", "plains"), -1 */
/* EntityRegistry.addSpawn / removeSpawn on any biome, the mods' biomes and vanilla's alike */
int  mods_reg_biome_add_spawn(int biome, int category, const char *entity, int weight, int min, int max);
int  mods_reg_biome_remove_spawn(int biome, int category, const char *entity);
/* spawner.c's Biome.getSpawnableList, after the biome's own list: the edits mods made, in order (op 0 add, 1
 * remove, 2 clear the list first) */
typedef struct ModSpawnEdit { int op; const char *entity; int weight, min, max; } ModSpawnEdit;
int  mods_reg_biome_spawn_edits(int biome, int category, ModSpawnEdit *out, int max);
int  mods_reg_biome_spawn_base(int biome);      /* the vanilla biome whose lists a mod's biome starts from, -1 */
float mods_reg_biome_spawning_chance(int biome, float vanilla);
/* BiomeDictionary */
int  mods_reg_biome_type_index(const char *name);   /* "HOT", "forest" (case does not matter); -1 unknown */
const char *mods_reg_biome_type_name(int index);
int  mods_reg_biome_type_count(void);
uint64_t mods_reg_biome_types(int biome);           /* getTypes, with makeBestGuess for a biome with none */
int  mods_reg_biome_add_types(int biome, uint64_t types);   /* addTypes, with their supertypes (WATER) */
/* the decorator's hooks: Biome.decorate's override (after the base class's) and getRandomTreeFeature, the mod's own
 * code drawing from the decorator's Random. 0 when the biome has none. */
int  mods_reg_biome_decorate(struct World *w, JRandom *rand, int biome, int bx, int bz);
int  mods_reg_biome_tree(int biome, JRandom *rand, int *kind);

/* ================================================================== creative tabs: the potions of the mods' types
 * after each potion item's vanilla ones, and their enchantments' books at their registry place */
void mods_reg_creative_between(int tab, int prev_item, const char *prev_arg, int next_item, const char *next_arg,
                               void (*push)(void *ctx, struct ItemStack st), void *ctx);

/* ================================================================== the world's numbering (FML/Registries) */
void *world_regids_build(const struct Nbt *level_root, const char *dir);   /* NULL: nothing to translate */
void world_regids_free(void *maps);
void world_regids_write(const void *maps, struct Nbt *registries);          /* every registry but blocks */
/* [luasys] the Lua mods' own registries (sc.registries): told the world's FML/Registries as it opens, and asked to
 * write theirs into it as it saves */
void mods_reg_custom_hooks(void (*build)(const struct Nbt *root, const char *dir), void (*write)(struct Nbt *regs));
void world_regids_chunk(const void *maps, struct Nbt *chunk, int to_world);
void world_regids_player(const void *maps, struct Nbt *player, int to_world);

/* ================================================================== advancements
 * ForgeHooks.loadAdvancements' CraftingHelper.processConditions for a Lua mod's advancement file: Forge's own
 * condition types (forge:mod_loaded, minecraft:item_exists, forge:not, forge:or, forge:and, forge:false) and the
 * mod's (sc.advancements.condition), a type without a namespace taking the file's mod's. 1 load it, 0 not, -1 the
 * conditions do not parse (the file is skipped with Forge's error); -2 not a Lua mod's namespace. */
int  mods_reg_adv_conditions(const char *ns, const char *conditions_json);
int  mods_mod_present(const char *modid);       /* Loader.isModLoaded: a Lua mod or a Forge mod of that id */

/* the Lua front end (mod_lua_reg.c) */
void modlua_reg_open(void);                     /* sc.potions, sc.brewing, ... into the sc table */
void modlua_reg_close(void);
int  modlua_reg_adv_condition(const char *type, const char *json);   /* -1: no such type */
int  modlua_reg_adv_trigger_known(const char *name);                 /* -1: not a Lua mod's namespace */

/* ================================================================== lifecycle */
void mods_reg_init(void);        /* the engine hooks, once at start-up */
void mods_reg_clear(void);       /* mods_shutdown: every registration undone */
void mods_reg_lang(void);        /* the display names into the language table (mods_lang) */
/* the lines the Forge layer's Registrar reads to reserve the Lua mods' numbers in Forge's registries
 * (forge_ext.c n_lua_registry): "P\tid\tname", "T\tid\tname", "N\tid\tname", "G\tid\tname", "V\tid\tname",
 * "U\tid\tname" */
int  mods_reg_lua_registry_line(int i, char *buf, size_t n);

/* the Lua front end's behaviour (mod_lua_reg.c; stubs without LuaJIT) */
int modlua_reg_potion_ready(const char *full, int duration, int amplifier);
void modlua_reg_potion_perform(const char *full, struct Entity *e, int amplifier);
void modlua_reg_potion_affect(const char *full, struct Entity *source, struct Entity *indirect, struct Entity *target, int amplifier, double health);
int modlua_reg_ench_level_fn(const char *full, const char *which, int level, int dflt);
int modlua_reg_ench_stack_fn(const char *full, const char *which, const struct ItemStack *st, int dflt);
int modlua_reg_ench_other_fn(const char *full, const char *other, int dflt);
int modlua_reg_ench_item_fn(const char *full, const char *item, int dflt);
float modlua_reg_ench_damage_fn(const char *full, int level, int attr, float dflt);
int modlua_reg_ench_protection_fn(const char *full, int level, const struct DamageSource *s, int dflt);
void modlua_reg_ench_effect_fn(const char *full, const char *which, struct Entity *a, struct Entity *b, int level);
void modlua_reg_trade_fn(int handle, struct Entity *villager, JRandom *r);
int modlua_reg_biome_decorate(const char *full, struct World *w, JRandom *r, int bx, int bz);
int modlua_reg_biome_tree(const char *full, JRandom *r);

#endif
