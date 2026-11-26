/* enchant.h - the 1.12.2 Enchantment registry, EnchantmentHelper, EntityPlayer.xpSeed, and the logic of
 * ContainerEnchantment and ContainerRepair. Implemented in enchant.c. No drawing: the GuiEnchantment / GuiRepair /
 * GuiBeacon screens are gui_enchant.h. */
#ifndef SC_ENCHANT_H
#define SC_ENCHANT_H

#include "player.h"

/* ---- Enchantment registry (ids as in Enchantment.registerEnchantments) ---- */
enum {
    ENCH_PROTECTION = 0, ENCH_FIRE_PROTECTION = 1, ENCH_FEATHER_FALLING = 2, ENCH_BLAST_PROTECTION = 3,
    ENCH_PROJECTILE_PROTECTION = 4, ENCH_RESPIRATION = 5, ENCH_AQUA_AFFINITY = 6, ENCH_THORNS = 7,
    ENCH_DEPTH_STRIDER = 8, ENCH_FROST_WALKER = 9, ENCH_BINDING_CURSE = 10, ENCH_SHARPNESS = 16, ENCH_SMITE = 17,
    ENCH_BANE_OF_ARTHROPODS = 18, ENCH_KNOCKBACK = 19, ENCH_FIRE_ASPECT = 20, ENCH_LOOTING = 21, ENCH_SWEEPING = 22,
    ENCH_EFFICIENCY = 32, ENCH_SILK_TOUCH = 33, ENCH_UNBREAKING = 34, ENCH_FORTUNE = 35, ENCH_POWER = 48,
    ENCH_PUNCH = 49, ENCH_FLAME = 50, ENCH_INFINITY = 51, ENCH_LUCK_OF_THE_SEA = 61, ENCH_LURE = 62,
    ENCH_MENDING = 70, ENCH_VANISHING_CURSE = 71
};

typedef struct { int id, level; } EnchData;          /* EnchantmentData */

int  ench_exists(int id);                            /* vanilla's or a mod's (mods_reg.h) */
int  ench_vanilla_exists(int id);
int  ench_count(void);                               /* registry size (30, and the mods') */
int  ench_id_at(int index);                          /* registry order: by id, a mod's among vanilla's */
const char *ench_registry_name(int id);              /* "sharpness"; a mod's in full, "coppermagic:conductive" */
int  ench_lookup(const char *name);                  /* "sharpness", "minecraft:sharpness", "mod:name"; -1 */
int  ench_min_level(int id);                         /* getMinLevel: 1 but for a mod's */
int  ench_max_level(int id);
int  ench_min_enchantability(int id, int level);
int  ench_max_enchantability(int id, int level);
int  ench_rarity_weight(int id);                     /* 10 / 5 / 2 / 1 */
int  ench_is_treasure(int id);
int  ench_type_can_enchant(int id, int item_id);     /* enchantment.type.canEnchantItem */
int  ench_type_class_can(int type, int item_id);     /* EnumEnchantmentType (ET_* order) .canEnchantItem */
int  ench_type_by_name(const char *name);            /* "all", "armor", "armor_feet" .. "wearable"; -1 */
int  ench_can_apply(int id, const ItemStack *st);    /* Enchantment.canApply */
int  ench_compatible(int a, int b);                  /* Enchantment.isCompatibleWith */
/* Enchantment.getTranslatedName ("Sharpness V", curses prefixed with a red formatting code) */
void ench_translated_name(int id, int level, char *out, int len);

/* ---- EnchantmentHelper ---- */
int  ench_item_enchantability(int item_id);          /* Item.getItemEnchantability */
int  ench_stack_is_enchantable(const ItemStack *st); /* ItemStack.isItemEnchantable */
int  ench_calc_stack_enchantability(JRandom *r, int slot, int power, const ItemStack *st);
int  ench_get_datas(int level, const ItemStack *st, int allow_treasure, EnchData *out, int max);
int  ench_build_list(JRandom *r, const ItemStack *st, int level, int allow_treasure, EnchData *out, int max);
/* addRandomEnchantment: books become enchanted books; takes ownership of st and returns the result */
ItemStack ench_add_random(JRandom *r, ItemStack st, int level, int allow_treasure);
/* getEnchantments (StoredEnchantments for enchanted books) -> count written */
int  ench_get_enchantments(const ItemStack *st, EnchData *out, int max);
void ench_add_to_stack(ItemStack *st, int id, int level);          /* ItemStack.addEnchantment ("ench") */
void ench_add_to_book(ItemStack *st, int id, int level);           /* ItemEnchantedBook.addEnchantment */

/* EntityPlayer.xpSeed: Player.xp_seed, read from the player's own "XpSeed" (a 0 re-rolled with rand.nextInt) */
int  player_xp_seed(Player *p);
void player_set_xp_seed(Player *p, int seed);

/* EntityPlayer.addExperienceLevel with a negative amount (onEnchant / ContainerRepair's output slot) */
void player_remove_levels(Player *p, int n);

/* ---- ContainerEnchantment ---- */
typedef struct EnchantTable {
    int xp_seed;
    int levels[3], clue[3], world_clue[3];
    JRandom rand;
} EnchantTable;
int  ench_bookshelf_power(World *w, int x, int y, int z);
/* onCraftMatrixChanged (server side) for the item in slot 0 */
void ench_table_update(EnchantTable *t, const ItemStack *item, int power);
/* enchantItem: slot 0..2. item / lapis are the table slots (item may be replaced by an enchanted book). Returns 1 if
 * the click was accepted. world may be NULL (no sound). */
int  ench_table_enchant(EnchantTable *t, World *w, int x, int y, int z, Player *p, ItemStack *item, ItemStack *lapis, int slot);

/* ---- ContainerRepair ---- */
typedef struct AnvilLogic {
    int maximum_cost, material_cost;
    int has_name;          /* repairedItemName != null */
    char name[128];
} AnvilLogic;
/* updateRepairOutput: returns the new output stack (caller owns) */
ItemStack anvil_update_output(AnvilLogic *a, const ItemStack *left, const ItemStack *right, int creative);
/* ContainerRepair.updateItemName's first half: record the name and apply it to the output stack the container is
 * holding right now. Both callers (GuiRepair's text field and the server's MC|ItemName handler) run
 * anvil_update_output straight afterwards, which is updateItemName's second half. */
void anvil_set_item_name(AnvilLogic *a, ItemStack *output, const char *name);
/* the output slot's canTakeStack: the levels are there (or creative) and the cost is real */
int  anvil_output_takeable(const AnvilLogic *a, const Player *p, const ItemStack *output);

#endif
