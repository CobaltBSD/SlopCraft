/* gui_enchant.c - enchanting table, anvil and beacon.
 *   Enchantment registry (all 1.12.2 enchantments: ids, rarity, EnumEnchantmentType, min / max enchantability,
 *   canApply, canApplyTogether, treasure / curse flags, translated names), EnchantmentHelper (calcItemStackEnchantability,
 *   buildEnchantmentList, getEnchantmentDatas, addRandomEnchantment, get / setEnchantments), ContainerEnchantment
 *   (bookshelf power, xpSeed, offers, clues, lapis / level cost, enchantItem), ContainerRepair.updateRepairOutput
 *   (material repair, combining, enchanted books, rename, prior work penalty, "Too Expensive!", anvil damage, XP),
 *   ContainerBeacon (payment, power selection stored as Primary / Secondary in the tile NBT) and the GuiEnchantment
 *   (book model, standard galactic offers, tooltips), GuiRepair (name field) and GuiBeacon screens.
 *
 * EntityPlayer.xpSeed is held here per player; it is read from the level.dat player's "XpSeed" on first use and
 * player.c saves it through player_xp_seed. enchantItem counts stat.itemEnchanted and fires the enchanted_item
 * advancement trigger. The beacon's payment slot is TileEntityBeacon's own (kept in the tile's compound while it is
 * loaded, never saved; a hopper can fill it, tile_tick.c): the screen reads it every tick, writes it after a click,
 * and on close drops one item of it, as ContainerBeacon.onContainerClosed does. */
#include "advancements.h"
#include "mods.h"   /* Forge's AnvilUpdateEvent (mods agent) */
#include "mods_reg.h"   /* the Lua mods' enchantments */
#include "gui_container.h"
#include "gui_enchant.h"
#include "textures.h"
#include "render_mobs.h"
#include "model_entity.h"
#include "blocks_internal.h"
#include "tile_tick.h"
#include "entity.h"
#include "platform.h"
#include "events.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

int  stack_tags_equal(const ItemStack *a, const ItemStack *b);
int  item_enchantability(const Item *it);
Nbt *nbt_clone(const Nbt *t);

#define I18N_FMT1(key, a) i18n_fmt(key, a, NULL, NULL, NULL, NULL, NULL, NULL, NULL)

enum { IT_BOOK = 340, IT_ENCHANTED_BOOK = 403, IT_FISHING_ROD = 346, IT_BOW = 261, IT_SHEARS = 359, IT_ELYTRA = 443,
       IT_SHIELD = 442, IT_SKULL = 397, IT_DYE = 351, IT_LEATHER = 334, IT_IRON_INGOT = 265, IT_GOLD_INGOT = 266,
       IT_DIAMOND = 264, IT_EMERALD = 388, B_BOOKSHELF = 47 };
enum { GUI_KIND_ENCHANTING_TABLE = 4, GUI_KIND_BEACON = 6, GUI_KIND_ANVIL = 10 };

/* ================================================================== item classification */
/* instanceof ItemSword / ItemAxe / ItemTool / ItemArmor, a mod's subclass of them included (item_class_kind) */
static int is_sword(int id) { return item_class_kind(item_by_id(id)) == ITEMK_SWORD; }
static int is_axe(int id) { return item_class_kind(item_by_id(id)) == ITEMK_AXE; }
static int is_item_tool(int id) {   /* ItemTool: shovels, pickaxes, axes (hoes are ItemHoe) */
    int k = item_class_kind(item_by_id(id));
    return k == ITEMK_PICKAXE || k == ITEMK_AXE || k == ITEMK_SHOVEL;
}
static int armor_slot_of(int id) {  /* 0 feet, 1 legs, 2 chest, 3 head; -1 not ItemArmor */
    const Item *it = item_by_id(id);
    return it && item_class_kind(it) == ITEMK_ARMOR ? it->armor_slot : -1;
}
static int item_is_damageable(int id) {   /* Item.isDamageable */
    const Item *it = item_by_id(id);
    return it && it->max_damage > 0 && !it->has_subtypes;
}
static int item_max_damage(int id) { const Item *it = item_by_id(id); return it ? it->max_damage : 0; }

static int stack_is_damageable(const ItemStack *s) {   /* ItemStack.isItemStackDamageable */
    if (stack_empty(s) || item_max_damage(s->id) <= 0) return 0;
    return !(s->tag && nbt_int(s->tag, "Unbreakable", 0) != 0);
}

int ench_item_enchantability(int item_id) {
    if (item_id == IT_BOOK || item_id == IT_FISHING_ROD || item_id == IT_BOW) return 1;
    const Item *it = item_by_id(item_id);
    return it && item_id != 0 ? item_enchantability(it) : 0;
}

static int stack_is_enchanted(const ItemStack *s) {   /* ItemStack.isItemEnchanted */
    const Nbt *l = s->tag ? nbt_get(s->tag, "ench") : NULL;
    return l && l->type == TAG_LIST && l->count > 0;
}

int ench_stack_is_enchantable(const ItemStack *s) {
    if (stack_empty(s)) return 0;
    int ok;
    if (s->id == IT_BOOK) ok = s->count == 1;
    else if (s->id == IT_ENCHANTED_BOOK) ok = 0;
    else {
        const Item *it = item_by_id(s->id);
        ok = it && it->max_stack == 1 && item_is_damageable(s->id);
    }
    return ok && !stack_is_enchanted(s);
}

/* ================================================================== Enchantment registry */
enum { ET_ALL, ET_ARMOR, ET_ARMOR_FEET, ET_ARMOR_LEGS, ET_ARMOR_CHEST, ET_ARMOR_HEAD, ET_WEAPON, ET_DIGGER,
       ET_FISHING_ROD, ET_BREAKABLE, ET_BOW, ET_WEARABLE, ET_COUNT };

typedef struct { int id; const char *name, *key; int weight, type, max_level, treasure, curse; } EnchDef;
static const EnchDef ENCHANTS[] = {
    {0, "protection", "protect.all", 10, ET_ARMOR, 4, 0, 0},
    {1, "fire_protection", "protect.fire", 5, ET_ARMOR, 4, 0, 0},
    {2, "feather_falling", "protect.fall", 5, ET_ARMOR_FEET, 4, 0, 0},
    {3, "blast_protection", "protect.explosion", 2, ET_ARMOR, 4, 0, 0},
    {4, "projectile_protection", "protect.projectile", 5, ET_ARMOR, 4, 0, 0},
    {5, "respiration", "oxygen", 2, ET_ARMOR_HEAD, 3, 0, 0},
    {6, "aqua_affinity", "waterWorker", 2, ET_ARMOR_HEAD, 1, 0, 0},
    {7, "thorns", "thorns", 1, ET_ARMOR_CHEST, 3, 0, 0},
    {8, "depth_strider", "waterWalker", 2, ET_ARMOR_FEET, 3, 0, 0},
    {9, "frost_walker", "frostWalker", 2, ET_ARMOR_FEET, 2, 1, 0},
    {10, "binding_curse", "binding_curse", 1, ET_WEARABLE, 1, 1, 1},
    {16, "sharpness", "damage.all", 10, ET_WEAPON, 5, 0, 0},
    {17, "smite", "damage.undead", 5, ET_WEAPON, 5, 0, 0},
    {18, "bane_of_arthropods", "damage.arthropods", 5, ET_WEAPON, 5, 0, 0},
    {19, "knockback", "knockback", 5, ET_WEAPON, 2, 0, 0},
    {20, "fire_aspect", "fire", 2, ET_WEAPON, 2, 0, 0},
    {21, "looting", "lootBonus", 2, ET_WEAPON, 3, 0, 0},
    {22, "sweeping", "sweeping", 2, ET_WEAPON, 3, 0, 0},
    {32, "efficiency", "digging", 10, ET_DIGGER, 5, 0, 0},
    {33, "silk_touch", "untouching", 1, ET_DIGGER, 1, 0, 0},
    {34, "unbreaking", "durability", 5, ET_BREAKABLE, 3, 0, 0},
    {35, "fortune", "lootBonusDigger", 2, ET_DIGGER, 3, 0, 0},
    {48, "power", "arrowDamage", 10, ET_BOW, 5, 0, 0},
    {49, "punch", "arrowKnockback", 2, ET_BOW, 2, 0, 0},
    {50, "flame", "arrowFire", 2, ET_BOW, 1, 0, 0},
    {51, "infinity", "arrowInfinite", 1, ET_BOW, 1, 0, 0},
    {61, "luck_of_the_sea", "lootBonusFishing", 2, ET_FISHING_ROD, 3, 0, 0},
    {62, "lure", "fishingSpeed", 2, ET_FISHING_ROD, 3, 0, 0},
    {70, "mending", "mending", 2, ET_BREAKABLE, 1, 1, 0},
    {71, "vanishing_curse", "vanishing_curse", 1, ET_ALL, 1, 1, 1},
};
#define N_ENCHANTS ((int)(sizeof ENCHANTS / sizeof ENCHANTS[0]))

static const EnchDef *ench_def(int id) {
    for (int i = 0; i < N_ENCHANTS; i++) if (ENCHANTS[i].id == id) return &ENCHANTS[i];
    return NULL;
}

/* Enchantment.REGISTRY in its iteration order - by id, a mod's (mods_reg.c) among vanilla's at the number Forge
 * gave it - made again whenever a mod adds one */
static int g_ench_order[512], g_ench_order_n, g_ench_order_mods = -1;
static void ench_order(void) {
    int mods = mods_reg_ench_count();
    if (mods == g_ench_order_mods) return;
    g_ench_order_mods = mods;
    g_ench_order_n = 0;
    int vi = 0, mi = 0;
    int ids[512], n = 0;
    for (int i = 0; i < mods && n < 512; i++) ids[n++] = mods_reg_ench_at(i)->id;
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && ids[b - 1] > ids[b]; b--) { int t = ids[b]; ids[b] = ids[b - 1]; ids[b - 1] = t; }
    while ((vi < N_ENCHANTS || mi < n) && g_ench_order_n < 512) {
        if (mi >= n || (vi < N_ENCHANTS && ENCHANTS[vi].id < ids[mi])) g_ench_order[g_ench_order_n++] = ENCHANTS[vi++].id;
        else g_ench_order[g_ench_order_n++] = ids[mi++];
    }
}

int ench_vanilla_exists(int id) { return ench_def(id) != NULL; }
int ench_exists(int id) { return ench_def(id) != NULL || mods_reg_ench_by_id(id) != NULL; }
int ench_count(void) { ench_order(); return g_ench_order_n; }
int ench_id_at(int index) { ench_order(); return index >= 0 && index < g_ench_order_n ? g_ench_order[index] : -1; }
const char *ench_registry_name(int id) {
    const EnchDef *d = ench_def(id);
    const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
    return d ? d->name : m ? m->full : NULL;
}
int ench_lookup(const char *name) {
    if (!name) return -1;
    const ModEnchDef *m = mods_reg_ench_by_name(name);
    if (m) return m->id;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    else if (strchr(name, ':')) return -1;
    for (int i = 0; i < N_ENCHANTS; i++) if (!strcmp(ENCHANTS[i].name, name)) return ENCHANTS[i].id;
    return -1;
}
int ench_min_level(int id) { const ModEnchDef *m = mods_reg_ench_by_id(id); return m ? m->min_level : 1; }
int ench_max_level(int id) {
    const EnchDef *d = ench_def(id);
    const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
    return d ? d->max_level : m ? m->max_level : 0;
}
int ench_rarity_weight(int id) {
    const EnchDef *d = ench_def(id);
    const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
    return d ? d->weight : m ? m->weight : 0;
}
int ench_is_treasure(int id) {
    const EnchDef *d = ench_def(id);
    const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
    return d ? d->treasure : m ? m->treasure : 0;
}

int ench_min_enchantability(int id, int n) {
    if (!ench_def(id)) { const ModEnchDef *m = mods_reg_ench_by_id(id); if (m) return mods_reg_ench_min_ench(m, n); }
    switch (id) {
    case 0: return 1 + (n - 1) * 11;
    case 1: return 10 + (n - 1) * 8;
    case 2: return 5 + (n - 1) * 6;
    case 3: return 5 + (n - 1) * 8;
    case 4: return 3 + (n - 1) * 6;
    case 5: return 10 * n;
    case 6: return 1;
    case 7: return 10 + 20 * (n - 1);
    case 8: case 9: return n * 10;
    case 10: return 25;
    case 16: return 1 + (n - 1) * 11;
    case 17: case 18: return 5 + (n - 1) * 8;
    case 19: return 5 + 20 * (n - 1);
    case 20: return 10 + 20 * (n - 1);
    case 21: case 35: case 61: case 62: return 15 + (n - 1) * 9;
    case 22: return 5 + (n - 1) * 9;
    case 32: return 1 + 10 * (n - 1);
    case 33: return 15;
    case 34: return 5 + (n - 1) * 8;
    case 48: return 1 + (n - 1) * 10;
    case 49: return 12 + (n - 1) * 20;
    case 50: case 51: return 20;
    case 70: return n * 25;
    case 71: return 25;
    default: return 1 + n * 10;
    }
}

int ench_max_enchantability(int id, int n) {
    if (!ench_def(id)) { const ModEnchDef *m = mods_reg_ench_by_id(id); if (m) return mods_reg_ench_max_ench(m, n); }
    int base50 = 1 + n * 10 + 50;   /* super.getMinEnchantability(n) + 50 */
    switch (id) {
    case 0: return ench_min_enchantability(id, n) + 11;
    case 1: case 3: return ench_min_enchantability(id, n) + 8;
    case 2: case 4: return ench_min_enchantability(id, n) + 6;
    case 5: return ench_min_enchantability(id, n) + 30;
    case 6: return 41;
    case 8: case 9: case 22: case 48: return ench_min_enchantability(id, n) + 15;
    case 10: case 50: case 51: case 71: return 50;
    case 16: case 17: case 18: return ench_min_enchantability(id, n) + 20;
    case 49: return ench_min_enchantability(id, n) + 25;
    case 70: return ench_min_enchantability(id, n) + 50;
    case 7: case 19: case 20: case 21: case 32: case 33: case 34: case 35: case 61: case 62: return base50;
    default: return ench_min_enchantability(id, n) + 5;
    }
}

/* EnumEnchantmentType.canEnchantItem */
static int type_can_enchant(int type, int id) {
    switch (type) {
    case ET_ALL:
        for (int t = ET_ARMOR; t < ET_COUNT; t++) if (type_can_enchant(t, id)) return 1;
        return 0;
    case ET_ARMOR: return armor_slot_of(id) >= 0;
    case ET_ARMOR_FEET: return armor_slot_of(id) == 0;
    case ET_ARMOR_LEGS: return armor_slot_of(id) == 1;
    case ET_ARMOR_CHEST: return armor_slot_of(id) == 2;
    case ET_ARMOR_HEAD: return armor_slot_of(id) == 3;
    case ET_WEAPON: return is_sword(id);
    case ET_DIGGER: return is_item_tool(id);
    case ET_FISHING_ROD: return id == IT_FISHING_ROD;
    case ET_BREAKABLE: return item_is_damageable(id);
    case ET_BOW: return id == IT_BOW;
    case ET_WEARABLE: return armor_slot_of(id) >= 0 || id == IT_ELYTRA || id == IT_SKULL || id == ID_PUMPKIN || id == ID_LIT_PUMPKIN;
    default: return 0;
    }
}

int ench_type_class_can(int type, int item_id) { return item_id > 0 && type >= 0 && type < ET_COUNT && type_can_enchant(type, item_id); }

int ench_type_by_name(const char *name) {
    static const char *const NAMES[ET_COUNT] = {"all", "armor", "armor_feet", "armor_legs", "armor_chest", "armor_head",
                                                "weapon", "digger", "fishing_rod", "breakable", "bow", "wearable"};
    for (int i = 0; name && i < ET_COUNT; i++) if (!strcmp(NAMES[i], name)) return i;
    return -1;
}

int ench_type_can_enchant(int id, int item_id) {
    const EnchDef *d = ench_def(id);
    if (!d) { const ModEnchDef *m = mods_reg_ench_by_id(id); return m && item_id > 0 && mods_reg_ench_type_can(m, item_id); }
    return item_id > 0 && type_can_enchant(d->type, item_id);
}

int ench_can_apply(int id, const ItemStack *st) {
    if (stack_empty(st)) return 0;
    if (!ench_def(id)) { const ModEnchDef *m = mods_reg_ench_by_id(id); return m && mods_reg_ench_can_apply(m, st); }
    if ((id == ENCH_SHARPNESS || id == ENCH_SMITE || id == ENCH_BANE_OF_ARTHROPODS) && is_axe(st->id)) return 1;
    if (id == ENCH_EFFICIENCY && st->id == IT_SHEARS) return 1;
    if (id == ENCH_UNBREAKING && stack_is_damageable(st)) return 1;
    if (id == ENCH_THORNS && armor_slot_of(st->id) >= 0) return 1;
    return ench_type_can_enchant(id, st->id);
}

static int is_protection(int id) { return id >= 0 && id <= 4; }
static int is_damage(int id) { return id >= 16 && id <= 18; }

/* Enchantment.canApplyTogether (this = a) */
static int can_apply_together(int a, int b) {
    if (is_protection(a) && is_protection(b)) return a != b && (a == ENCH_FEATHER_FALLING || b == ENCH_FEATHER_FALLING);
    if (is_damage(a)) return !is_damage(b);
    switch (a) {
    case ENCH_INFINITY: return b != ENCH_MENDING && a != b;
    case ENCH_FROST_WALKER: return a != b && b != ENCH_DEPTH_STRIDER;
    case ENCH_DEPTH_STRIDER: return a != b && b != ENCH_FROST_WALKER;
    case ENCH_LOOTING: case ENCH_FORTUNE: case ENCH_LUCK_OF_THE_SEA: return a != b && b != ENCH_SILK_TOUCH;
    case ENCH_SILK_TOUCH: return a != b && b != ENCH_FORTUNE;
    default: return a != b;
    }
}

/* canApplyTogether of a (this) and b, a mod's own for a mod's enchantment */
static int apply_together(int a, int b) {
    const ModEnchDef *m = ench_def(a) ? NULL : mods_reg_ench_by_id(a);
    if (m) return mods_reg_ench_apply_together(m, b);
    if (!ench_def(b)) return a != b;   /* vanilla's against a mod's: Enchantment's this != ench */
    return can_apply_together(a, b);
}

int ench_compatible(int a, int b) { return apply_together(a, b) && apply_together(b, a); }

void ench_translated_name(int id, int level, char *out, int len) {
    const EnchDef *d = ench_def(id);
    const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
    if (!d && !m) { snprintf(out, (size_t)len, "?"); return; }
    char key[200], lkey[64];
    if (d) snprintf(key, sizeof key, "enchantment.%s", d->key);
    else snprintf(key, sizeof key, "%s", m->key);
    const char *name = i18n(key);
    char base[200];
    int curse = d ? d->curse : m->curse, maxl = d ? d->max_level : m->max_level;
    snprintf(base, sizeof base, "%s%s", curse ? "\xC2\xA7" "c" : "", name);
    if (level == 1 && maxl == 1) { snprintf(out, (size_t)len, "%s", base); return; }
    snprintf(lkey, sizeof lkey, "enchantment.level.%d", level);
    snprintf(out, (size_t)len, "%s %s", base, i18n(lkey));
}

/* ================================================================== EnchantmentHelper */
static int java_round_f(float v) { return (int)floor((double)v + 0.5); }   /* Math.round(float) */

int ench_calc_stack_enchantability(JRandom *r, int slot, int power, const ItemStack *st) {
    if (ench_item_enchantability(st->id) <= 0) return 0;
    if (power > 15) power = 15;
    int a = jr_next_int_n(r, 8);
    int b = jr_next_int_n(r, power + 1);
    int n = a + 1 + (power >> 1) + b;
    if (slot == 0) return n / 3 > 1 ? n / 3 : 1;
    if (slot == 1) return n * 2 / 3 + 1;
    return n > power * 2 ? n : power * 2;
}

/* EnchantmentHelper.getEnchantmentDatas as Forge patches it: over Enchantment.REGISTRY, each enchantment that may be
 * at the table (canApplyAtEnchantingTable, or isAllowedOnBooks for a book), its highest level from getMaxLevel down to
 * getMinLevel whose enchantability range holds the level */
int ench_get_datas(int level, const ItemStack *st, int allow_treasure, EnchData *out, int max) {
    int n = 0;
    int book = st->id == IT_BOOK;
    ench_order();
    for (int i = 0; i < g_ench_order_n && n < max; i++) {
        int id = g_ench_order[i];
        const EnchDef *d = ench_def(id);
        const ModEnchDef *m = d ? NULL : mods_reg_ench_by_id(id);
        int treasure = d ? d->treasure : m->treasure;
        int table = d ? type_can_enchant(d->type, st->id) : mods_reg_ench_can_apply_table(m, st);
        int books = d ? 1 : m->allowed_on_books;
        int lo = d ? 1 : m->min_level, hi = d ? d->max_level : m->max_level;
        if ((treasure && !allow_treasure) || !(table || (book && books))) continue;
        for (int lv = hi; lv > lo - 1; lv--) {
            if (level < ench_min_enchantability(id, lv) || level > ench_max_enchantability(id, lv)) continue;
            out[n].id = id;
            out[n].level = lv;
            n++;
            break;
        }
    }
    return n;
}

static int weighted_pick(JRandom *r, const EnchData *list, int n) {   /* WeightedRandom.getRandomItem */
    int total = 0;
    for (int i = 0; i < n; i++) total += ench_rarity_weight(list[i].id);
    if (total <= 0) return 0;
    int v = jr_next_int_n(r, total);
    for (int i = 0; i < n; i++) {
        v -= ench_rarity_weight(list[i].id);
        if (v < 0) return i;
    }
    return n - 1;
}

int ench_build_list(JRandom *r, const ItemStack *st, int level, int allow_treasure, EnchData *out, int max) {
    int e = ench_item_enchantability(st->id);
    if (e <= 0 || max <= 0) return 0;
    int a = jr_next_int_n(r, e / 4 + 1);
    int b = jr_next_int_n(r, e / 4 + 1);
    level += 1 + a + b;
    float f1 = jr_next_float(r);
    float f2 = jr_next_float(r);
    float f = (f1 + f2 - 1.0f) * 0.15f;
    float fl = (float)level;
    float v = fl + fl * f;
    level = java_round_f(v);
    if (level < 1) level = 1;
    EnchData datas[64];
    int nd = ench_get_datas(level, st, allow_treasure, datas, 64);
    int n = 0;
    if (nd <= 0) return 0;
    out[n++] = datas[weighted_pick(r, datas, nd)];
    while (jr_next_int_n(r, 50) <= level) {
        int last = out[n - 1].id, k = 0;
        for (int i = 0; i < nd; i++) if (ench_compatible(last, datas[i].id)) datas[k++] = datas[i];   /* removeIncompatible */
        nd = k;
        if (nd == 0 || n >= max) break;
        out[n++] = datas[weighted_pick(r, datas, nd)];
        level /= 2;
    }
    return n;
}

static Nbt *ensure_tag(ItemStack *st) {
    if (!st->tag) st->tag = nbt_new(TAG_COMPOUND, "tag");
    return st->tag;
}

void ench_add_to_stack(ItemStack *st, int id, int level) {
    Nbt *tag = ensure_tag(st);
    Nbt *l = nbt_get(tag, "ench");
    if (!l || l->type != TAG_LIST) { l = nbt_new(TAG_LIST, "ench"); l->list_type = TAG_COMPOUND; nbt_add(tag, l); }
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(c, TAG_SHORT, "id", (int16_t)id);
    nbt_set_int(c, TAG_SHORT, "lvl", (int16_t)(int8_t)level);   /* setShort("lvl", (byte)n) */
    nbt_add(l, c);
}

void ench_add_to_book(ItemStack *st, int id, int level) {
    Nbt *tag = ensure_tag(st);
    Nbt *l = nbt_get(tag, "StoredEnchantments");
    if (!l || l->type != TAG_LIST) { l = nbt_new(TAG_LIST, "StoredEnchantments"); l->list_type = TAG_COMPOUND; nbt_add(tag, l); }
    for (int i = 0; i < l->count; i++) {
        Nbt *c = l->children[i];
        if ((int)(int16_t)nbt_int(c, "id", -1) != id) continue;
        if ((int)(int16_t)nbt_int(c, "lvl", 0) < level) nbt_set_int(c, TAG_SHORT, "lvl", (int16_t)level);
        return;
    }
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(c, TAG_SHORT, "id", (int16_t)id);
    nbt_set_int(c, TAG_SHORT, "lvl", (int16_t)level);
    nbt_add(l, c);
}

ItemStack ench_add_random(JRandom *r, ItemStack st, int level, int allow_treasure) {
    EnchData list[32];
    int n = ench_build_list(r, &st, level, allow_treasure, list, 32);
    int book = st.id == IT_BOOK;
    if (book) { stack_free(&st); st = stack_make(IT_ENCHANTED_BOOK, 1, 0); }
    for (int i = 0; i < n; i++) {
        if (book) ench_add_to_book(&st, list[i].id, list[i].level);
        else ench_add_to_stack(&st, list[i].id, list[i].level);
    }
    return st;
}

int ench_get_enchantments(const ItemStack *st, EnchData *out, int max) {
    if (stack_empty(st) || !st->tag) return 0;
    const Nbt *l = nbt_get(st->tag, st->id == IT_ENCHANTED_BOOK ? "StoredEnchantments" : "ench");
    int n = 0;
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int id = (int)(int16_t)nbt_int(c, "id", 0), lvl = (int)(int16_t)nbt_int(c, "lvl", 0);
        if (!ench_exists(id)) continue;
        int k;
        for (k = 0; k < n; k++) if (out[k].id == id) break;   /* LinkedHashMap.put keeps the first position */
        if (k < n) { out[k].level = lvl; continue; }
        if (n >= max) break;
        out[n].id = id;
        out[n].level = lvl;
        n++;
    }
    return n;
}

static void nbt_remove_child(Nbt *parent, const char *name) {
    if (!parent) return;
    for (int i = 0; i < parent->count; i++) {
        if (!parent->children[i]->name || strcmp(parent->children[i]->name, name)) continue;
        nbt_free(parent->children[i]);
        memmove(parent->children + i, parent->children + i + 1, sizeof(Nbt *) * (size_t)(parent->count - i - 1));
        parent->count--;
        return;
    }
}

/* EnchantmentHelper.setEnchantments */
static void ench_set_enchantments(const EnchData *map, int n, ItemStack *st) {
    Nbt *list = nbt_new(TAG_LIST, "ench");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < n; i++) {
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(c, TAG_SHORT, "id", (int16_t)map[i].id);
        nbt_set_int(c, TAG_SHORT, "lvl", (int16_t)map[i].level);
        nbt_add(list, c);
        if (st->id == IT_ENCHANTED_BOOK) ench_add_to_book(st, map[i].id, map[i].level);
    }
    if (list->count == 0) {
        if (st->tag) nbt_remove_child(st->tag, "ench");
        nbt_free(list);
    } else if (st->id != IT_ENCHANTED_BOOK) {
        nbt_add(ensure_tag(st), list);
    } else {
        nbt_free(list);
    }
}

/* ================================================================== EntityPlayer.xpSeed */
typedef struct { Player *p; int seed; } XpSeedSlot;
static XpSeedSlot g_xp_seeds[8];

static XpSeedSlot *xp_seed_slot(Player *p) {
    for (int i = 0; i < 8; i++) if (g_xp_seeds[i].p == p) return &g_xp_seeds[i];
    XpSeedSlot *s = NULL;
    for (int i = 0; i < 8 && !s; i++) if (!g_xp_seeds[i].p) s = &g_xp_seeds[i];
    if (!s) s = &g_xp_seeds[0];
    s->p = p;
    const Nbt *pl = p->e.world ? p->e.world->info.player : NULL;
    if (pl && nbt_get(pl, "XpSeed")) s->seed = (int)nbt_int(pl, "XpSeed", 0);
    else s->seed = jr_next_int(&p->e.rand);
    return s;
}

int  player_xp_seed(Player *p) { return p ? xp_seed_slot(p)->seed : 0; }
void player_set_xp_seed(Player *p, int seed) { if (p) xp_seed_slot(p)->seed = seed; }

/* EntityPlayer.addExperienceLevel for negative amounts / onEnchant (gui_enchant.h: the anvil's output slot on the
 * server side charges the levels through it too) */
void player_remove_levels(Player *p, int n) {
    p->xp_level -= n;
    if (p->xp_level < 0) {
        p->xp_level = 0;
        p->xp = 0.0f;
        p->xp_total = 0;
    }
}

/* ================================================================== ContainerEnchantment */
int ench_bookshelf_power(World *w, int x, int y, int z) {
    int n = 0;
    for (int dz = -1; dz <= 1; dz++) {
        for (int dx = -1; dx <= 1; dx++) {
            if ((dz == 0 && dx == 0) || !world_is_air(w, x + dx, y, z + dz) || !world_is_air(w, x + dx, y + 1, z + dz)) continue;
            if (BS_ID(world_get_state(w, x + dx * 2, y, z + dz * 2)) == B_BOOKSHELF) n++;
            if (BS_ID(world_get_state(w, x + dx * 2, y + 1, z + dz * 2)) == B_BOOKSHELF) n++;
            if (dx == 0 || dz == 0) continue;
            if (BS_ID(world_get_state(w, x + dx * 2, y, z + dz)) == B_BOOKSHELF) n++;
            if (BS_ID(world_get_state(w, x + dx * 2, y + 1, z + dz)) == B_BOOKSHELF) n++;
            if (BS_ID(world_get_state(w, x + dx, y, z + dz * 2)) == B_BOOKSHELF) n++;
            if (BS_ID(world_get_state(w, x + dx, y + 1, z + dz * 2)) == B_BOOKSHELF) n++;
        }
    }
    return n;
}

/* getEnchantmentList */
static int table_enchant_list(EnchantTable *t, const ItemStack *item, int slot, int level, EnchData *out, int max) {
    jr_seed(&t->rand, (int64_t)(int32_t)((uint32_t)t->xp_seed + (uint32_t)slot));
    int n = ench_build_list(&t->rand, item, level, 0, out, max);
    if (item->id == IT_BOOK && n > 1) {
        int k = jr_next_int_n(&t->rand, n);
        memmove(out + k, out + k + 1, sizeof *out * (size_t)(n - k - 1));
        n--;
    }
    return n;
}

void ench_table_update(EnchantTable *t, const ItemStack *item, int power) {
    for (int i = 0; i < 3; i++) { t->levels[i] = 0; t->clue[i] = -1; t->world_clue[i] = -1; }
    if (stack_empty(item) || !ench_stack_is_enchantable(item)) return;
    jr_seed(&t->rand, (int64_t)t->xp_seed);
    for (int n = 0; n < 3; n++) {
        t->levels[n] = ench_calc_stack_enchantability(&t->rand, n, power, item);
        if (t->levels[n] < n + 1) t->levels[n] = 0;
    }
    for (int n = 0; n < 3; n++) {
        if (t->levels[n] <= 0) continue;
        EnchData list[32];
        int k = table_enchant_list(t, item, n, t->levels[n], list, 32);
        if (k <= 0) continue;
        const EnchData *d = &list[jr_next_int_n(&t->rand, k)];
        t->clue[n] = d->id;
        t->world_clue[n] = d->level;
    }
}

int ench_table_enchant(EnchantTable *t, World *w, int x, int y, int z, Player *p, ItemStack *item, ItemStack *lapis, int slot) {
    int cost = slot + 1;
    int creative = p->is_creative;
    if ((stack_empty(lapis) || lapis->count < cost) && !creative) return 0;
    if (!(t->levels[slot] > 0 && !stack_empty(item) && ((p->xp_level >= cost && p->xp_level >= t->levels[slot]) || creative))) return 0;
    EnchData list[32];
    int n = table_enchant_list(t, item, slot, t->levels[slot], list, 32);
    if (n <= 0) return 1;
    /* EntityPlayer.onEnchant */
    player_remove_levels(p, cost);
    player_set_xp_seed(p, jr_next_int(&p->e.rand));
    int book = item->id == IT_BOOK;
    if (book) { stack_free(item); *item = stack_make(IT_ENCHANTED_BOOK, 1, 0); }
    for (int i = 0; i < n; i++) {
        if (book) ench_add_to_book(item, list[i].id, list[i].level);
        else ench_add_to_stack(item, list[i].id, list[i].level);
    }
    stat_add(p, "stat.itemEnchanted", 1);                     /* advancements */
    adv_trigger_enchanted_item(p, item, cost);
    if (!creative) {
        lapis->count -= cost;
        if (lapis->count <= 0) stack_free(lapis);
    }
    t->xp_seed = player_xp_seed(p);
    ench_table_update(t, item, w ? ench_bookshelf_power(w, x, y, z) : 0);
    if (w) world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, "block.enchantment_table.use", SC_BLOCKS, 1.0f,
                            jr_next_float(&w->rand) * 0.1f + 0.9f);
    return 1;
}

/* ================================================================== ContainerRepair */
static int stack_has_display_name(const ItemStack *s) {
    const Nbt *d = s->tag ? nbt_get(s->tag, "display") : NULL;
    const Nbt *n = d && d->type == TAG_COMPOUND ? nbt_get(d, "Name") : NULL;
    return n && n->type == TAG_STRING;
}

static void stack_clear_custom_name(ItemStack *s) {
    Nbt *d = s->tag ? nbt_get(s->tag, "display") : NULL;
    if (d && d->type == TAG_COMPOUND) {
        nbt_remove_child(d, "Name");
        if (d->count == 0) nbt_remove_child(s->tag, "display");
    }
    if (s->tag && s->tag->count == 0) { nbt_free(s->tag); s->tag = NULL; }
}

static void stack_set_display_name(ItemStack *s, const char *name) {
    Nbt *tag = ensure_tag(s);
    Nbt *d = nbt_get(tag, "display");
    if (!d || d->type != TAG_COMPOUND) d = nbt_add(tag, nbt_new(TAG_COMPOUND, "display"));
    nbt_set_string(d, "Name", name);
}

static int stack_repair_cost(const ItemStack *s) {
    const Nbt *c = s->tag ? nbt_get(s->tag, "RepairCost") : NULL;
    return c && c->type == TAG_INT ? (int)c->v.i : 0;
}

static int is_blank(const char *s) {   /* StringUtils.isBlank */
    for (; s && *s; s++) if (!isspace((unsigned char)*s)) return 0;
    return 1;
}

/* Item.getIsRepairable (ItemTool / ItemSword / ItemArmor / ItemElytra / ItemShield) */
static int repair_material(int id) {
    switch (id) {
    case 268: case 269: case 270: case 271: case IT_SHIELD: return ID_PLANKS;
    case 272: case 273: case 274: case 275: return ID_COBBLESTONE;
    case 256: case 257: case 258: case 267: return IT_IRON_INGOT;
    case 276: case 277: case 278: case 279: return IT_DIAMOND;
    case 283: case 284: case 285: case 286: return IT_GOLD_INGOT;
    case IT_ELYTRA: return IT_LEATHER;
    default: break;
    }
    if (id >= 298 && id <= 301) return IT_LEATHER;
    if (id >= 302 && id <= 309) return IT_IRON_INGOT;
    if (id >= 310 && id <= 313) return IT_DIAMOND;
    if (id >= 314 && id <= 317) return IT_GOLD_INGOT;
    return -1;
}

static int map_find(const EnchData *m, int n, int id) {
    for (int i = 0; i < n; i++) if (m[i].id == id) return i;
    return -1;
}

ItemStack anvil_update_output(AnvilLogic *a, const ItemStack *left, const ItemStack *right, int creative) {
    ItemStack none = {0};
    a->maximum_cost = 1;
    int n2 = 0, n3 = 0, n4 = 0;
    if (stack_empty(left)) { a->maximum_cost = 0; return none; }
    ItemStack out = stack_copy(left);
    EnchData map[64];
    int nmap = ench_get_enchantments(&out, map, 64);
    int has_right = !stack_empty(right);
    n3 += stack_repair_cost(left) + (has_right ? stack_repair_cost(right) : 0);
    a->material_cost = 0;
    if (has_right) {
        /* ForgeHooks.onAnvilChange(this, left, right, output, name, baseCost): AnvilUpdateEvent - cancelled, no output;
         * an output of the listener's, with its cost and material cost, in place of vanilla's */
        ItemStack mod_out = {0};
        int mod_cost = a->maximum_cost, mod_material = 0;
        int ar = mods_event_anvil_update(left, right, a->has_name ? a->name : NULL, n3, &mod_out, &mod_cost, &mod_material);
        if (ar == 0) { stack_free(&out); return none; }
        if (ar == 2) {
            stack_free(&out);
            a->maximum_cost = mod_cost;
            a->material_cost = mod_material;
            return mod_out;
        }
        EnchData rmap[64];
        int nr = right->id == IT_ENCHANTED_BOOK ? ench_get_enchantments(right, rmap, 64) : 0;
        int book = right->id == IT_ENCHANTED_BOOK && nr > 0;
        int max_damage = item_max_damage(out.id);
        /* a mod's item answers getIsRepairable itself (its front end, or a Lua item's repair material) */
        int mod_rep = item_mod_repairable(left, right);
        if (stack_is_damageable(&out) && (mod_rep >= 0 ? mod_rep : repair_material(left->id) == right->id)) {
            int k = out.damage < max_damage / 4 ? out.damage : max_damage / 4;
            if (k <= 0) { stack_free(&out); a->maximum_cost = 0; return none; }
            int used;
            for (used = 0; k > 0 && used < right->count; used++) {
                out.damage -= k;
                n2++;
                k = out.damage < max_damage / 4 ? out.damage : max_damage / 4;
            }
            a->material_cost = used;
        } else {
            if (!(book || (out.id == right->id && stack_is_damageable(&out)))) {
                stack_free(&out);
                a->maximum_cost = 0;
                return none;
            }
            if (stack_is_damageable(&out) && !book) {
                int l = max_damage - left->damage;
                int r = item_max_damage(right->id) - right->damage;
                int bonus = r + max_damage * 12 / 100;
                int total = l + bonus;
                int dmg = max_damage - total;
                if (dmg < 0) dmg = 0;
                if (dmg < out.damage) {
                    out.damage = dmg;
                    n2 += 2;
                }
            }
            nr = ench_get_enchantments(right, rmap, 64);
            int any_bad = 0, any_ok = 0;
            for (int i = 0; i < nr; i++) {
                int e = rmap[i].id;
                int idx = map_find(map, nmap, e);
                int cur = idx >= 0 ? map[idx].level : 0;
                int lvl = rmap[i].level;
                lvl = cur == lvl ? lvl + 1 : (lvl > cur ? lvl : cur);
                int ok = ench_can_apply(e, left);
                if (creative || left->id == IT_ENCHANTED_BOOK) ok = 1;
                for (int j = 0; j < nmap; j++) {
                    if (map[j].id == e || ench_compatible(e, map[j].id)) continue;
                    ok = 0;
                    n2++;
                }
                if (!ok) { any_bad = 1; continue; }
                any_ok = 1;
                if (lvl > ench_max_level(e)) lvl = ench_max_level(e);
                if (idx >= 0) map[idx].level = lvl;
                else if (nmap < 64) { map[nmap].id = e; map[nmap].level = lvl; nmap++; }
                int w = ench_rarity_weight(e);
                int cost = w == 10 ? 1 : w == 5 ? 2 : w == 2 ? 4 : 8;
                if (book) cost = cost / 2 > 1 ? cost / 2 : 1;
                n2 += cost * lvl;
                if (left->count > 1) n2 = 40;
            }
            if (any_bad && !any_ok) { stack_free(&out); a->maximum_cost = 0; return none; }
        }
    }
    if (!a->has_name || is_blank(a->name)) {
        if (stack_has_display_name(left)) {
            n4 = 1;
            n2 += n4;
            stack_clear_custom_name(&out);
        }
    } else {
        char disp[256];
        gui_item_display_name(left, disp, sizeof disp);
        if (strcmp(a->name, disp)) {
            n4 = 1;
            n2 += n4;
            stack_set_display_name(&out, a->name);
        }
    }
    a->maximum_cost = n3 + n2;
    if (n2 <= 0) stack_free(&out);
    if (n4 == n2 && n4 > 0 && a->maximum_cost >= 40) a->maximum_cost = 39;
    if (a->maximum_cost >= 40 && !creative) stack_free(&out);
    if (!stack_empty(&out)) {
        int n = stack_repair_cost(&out);
        if (has_right && n < stack_repair_cost(right)) n = stack_repair_cost(right);
        if (n4 != n2 || n4 == 0) n = n * 2 + 1;
        nbt_set_int(ensure_tag(&out), TAG_INT, "RepairCost", n);
        ench_set_enchantments(map, nmap, &out);
        return out;
    }
    stack_free(&out);
    return none;
}

/* ContainerRepair.updateItemName's first half (gui_enchant.h): the name is recorded and applied to the output
 * stack the container is holding, and the caller runs anvil_update_output next. */
void anvil_set_item_name(AnvilLogic *a, ItemStack *output, const char *name) {
    a->has_name = 1;
    snprintf(a->name, sizeof a->name, "%s", name ? name : "");
    if (output && !stack_empty(output)) {
        if (is_blank(a->name)) stack_clear_custom_name(output);
        else stack_set_display_name(output, a->name);
    }
}

/* ================================================================== shared screen helpers */
static double dist_sq(Game *g, int x, int y, int z) {
    Entity *e = &g->player->e;
    double dx = e->posX - (x + 0.5), dy = e->posY - (y + 0.5), dz = e->posZ - (z + 0.5);
    return dx * dx + dy * dy + dz * dz;
}

static int stacks_equal(const ItemStack *a, const ItemStack *b) {   /* ItemStack.areItemStacksEqual */
    if (stack_empty(a) && stack_empty(b)) return 1;
    if (stack_empty(a) || stack_empty(b)) return 0;
    return a->count == b->count && a->id == b->id && a->damage == b->damage && stack_tags_equal(a, b);
}

static void wheel_noop(Screen *s, Game *g, int delta) { (void)s; (void)g; (void)delta; }

static void give_back(Game *g, ItemStack *s) {   /* Container.clearContainer */
    if (stack_empty(s)) { stack_free(s); return; }
    ItemStack t = *s;
    memset(s, 0, sizeof *s);
    player_place_back(g->player, t);
}

/* ================================================================== standard galactic font / EnchantmentNameParts */
typedef int (*CharWidthFn)(int c);

static int g_sga_width[256], g_sga_ready;

static void sga_init(void) {
    static int sga_gen = -1;
    if (g_sga_ready && sga_gen == assets_generation()) return;   /* FontRenderer.onResourceManagerReload */
    sga_gen = assets_generation();
    g_sga_ready = 1;
    for (int i = 0; i < 256; i++) g_sga_width[i] = 6;
    int w, h;
    uint8_t *px = tex_pixels("textures/font/ascii_sga.png", &w, &h);
    if (px && w >= 16 && h >= 16) {   /* FontRenderer.readFontTexture */
        int ch = h / 16, cw = w / 16;
        float scale = 8.0f / (float)cw;
        for (int i = 0; i < 256; i++) {
            int col = i % 16, row = i / 16, x;
            for (x = cw - 1; x >= 0; x--) {
                int empty = 1;
                for (int y = 0; y < ch && empty; y++)
                    if (px[((row * ch + y) * w + col * cw + x) * 4 + 3]) empty = 0;
                if (!empty) break;
            }
            x++;
            g_sga_width[i] = (int)(0.5 + (double)((float)x * scale)) + 1;
        }
    }
    free(px);
    g_sga_width[32] = 4;
}

static int sga_char_width(int c) { return c == ' ' ? 4 : (c > 32 && c < 127 ? g_sga_width[c] : 0); }
static int std_char_width(int c) { return font_char_width((uint32_t)c); }

/* FontRenderer.sizeStringToWidth for plain text */
static int size_to_width(const char *s, int len, int width, CharWidthFn cw) {
    int j = 0, k = 0, l = -1;
    for (; k < len; k++) {
        if (s[k] == ' ') l = k;
        j += cw((unsigned char)s[k]);
        if (j > width) break;
    }
    return k != len && l != -1 && l < k ? l : k;
}

/* listFormattedStringToWidth (wrapFormattedStringToWidth + split) for plain text; returns the line count */
static int wrap_to_width(const char *s, int width, CharWidthFn cw, char lines[][128], int max_lines) {
    int n = 0;
    const char *p = s;
    for (;;) {
        int len = (int)strlen(p);
        int i = size_to_width(p, len, width, cw);
        if (i <= 0 && len > 0) i = 1;
        if (len <= i) {
            if (len > 0 || n == 0) { if (n < max_lines) snprintf(lines[n], 128, "%s", p); n++; }
            break;
        }
        if (n < max_lines) snprintf(lines[n], 128, "%.*s", i, p);
        n++;
        p += i + (p[i] == ' ' ? 1 : 0);
    }
    return n < max_lines ? n : max_lines;
}

static const char NAME_PARTS[] = "the elder scrolls klaatu berata niktu xyzzy bless curse light darkness fire air earth water "
    "hot dry cold wet ignite snuff embiggen twist shorten stretch fiddle destroy imbue galvanize enchant free limited "
    "range of towards inside sphere cube self other ball mental physical grow shrink demon elemental spirit animal "
    "creature beast humanoid undead fresh stale phnglui mglwnafh cthulhu rlyeh wgahnagl fhtagnbaguette";
static char g_parts[96][24];
static int g_nparts;
static JRandom g_name_rand;

static void name_parts_init(void) {
    if (g_nparts) return;
    const char *p = NAME_PARTS;
    while (*p && g_nparts < 96) {
        const char *e = strchr(p, ' ');
        int len = e ? (int)(e - p) : (int)strlen(p);
        snprintf(g_parts[g_nparts++], sizeof g_parts[0], "%.*s", len, p);
        if (!e) break;
        p = e + 1;
    }
}

/* EnchantmentNameParts.generateNewRandomName (wrapped with the standard font, at most two lines) */
static void generate_name(int width, char *out, int len) {
    name_parts_init();
    int count = jr_next_int_n(&g_name_rand, 2) + 3;
    char s[256] = "";
    for (int i = 0; i < count; i++) {
        if (i > 0) strncat(s, " ", sizeof s - strlen(s) - 1);
        strncat(s, g_parts[jr_next_int_n(&g_name_rand, g_nparts)], sizeof s - strlen(s) - 1);
    }
    char lines[8][128];
    int n = wrap_to_width(s, width, std_char_width, lines, 8);
    if (n >= 2) snprintf(out, (size_t)len, "%s %s", lines[0], lines[1]);
    else snprintf(out, (size_t)len, "%s", n ? lines[0] : "");
}

/* standardGalacticFontRenderer.drawSplitString */
static void sga_draw_split(const char *s, int x, int y, int wrap, uint32_t color) {
    sga_init();
    char lines[8][128];
    int n = wrap_to_width(s, wrap, sga_char_width, lines, 8);
    if ((color & 0xFC000000u) == 0) color |= 0xFF000000u;
    glEnable(GL_ALPHA_TEST);
    glColor4f((float)(color >> 16 & 255) / 255.0f, (float)(color >> 8 & 255) / 255.0f, (float)(color & 255) / 255.0f,
              (float)(color >> 24 & 255) / 255.0f);
    tex_bind("textures/font/ascii_sga.png");
    for (int l = 0; l < n; l++, y += FONT_HEIGHT) {
        float cx = (float)x, cy = (float)y;
        for (const char *p = lines[l]; *p; p++) {
            int c = (unsigned char)*p;
            if (c == ' ') { cx += 4.0f; continue; }
            if (c < 33 || c > 126) continue;
            int u = c % 16 * 8, v = c / 16 * 8, wd = g_sga_width[c];
            float f = (float)wd - 0.01f;
            glBegin(GL_TRIANGLE_STRIP);
            glTexCoord2f((float)u / 128.0f, (float)v / 128.0f); glVertex3f(cx, cy, 0);
            glTexCoord2f((float)u / 128.0f, ((float)v + 7.99f) / 128.0f); glVertex3f(cx, cy + 7.99f, 0);
            glTexCoord2f(((float)u + f - 1.0f) / 128.0f, (float)v / 128.0f); glVertex3f(cx + f - 1.0f, cy, 0);
            glTexCoord2f(((float)u + f - 1.0f) / 128.0f, ((float)v + 7.99f) / 128.0f); glVertex3f(cx + f - 1.0f, cy + 7.99f, 0);
            glEnd();
            cx += (float)wd;
        }
    }
    glColor4f(1, 1, 1, 1);
}

/* ================================================================== GuiEnchantment */
#define ENCH_TEX "textures/gui/container/enchanting_table.png"

typedef struct {
    int x, y, z;
    ItemStack slots[2];
    EnchantTable table;
    char title[128];
    EnchantView v;
} EnchExt;

static void enchant_sync_view(EnchExt *x) {   /* the local container's fields, as a client's are */
    for (int i = 0; i < 3; i++) {
        x->v.levels[i] = x->table.levels[i];
        x->v.clue[i] = x->table.clue[i];
        x->v.world_clue[i] = x->table.world_clue[i];
    }
    x->v.xp_seed = x->table.xp_seed;
}

void ench_view_init(EnchantView *v) {
    memset(v, 0, sizeof *v);
    jr_seed(&v->rand, (int64_t)(plat_time() * 1000000.0) ^ (int64_t)(intptr_t)v);
}

void ench_view_free(EnchantView *v) { stack_free(&v->last); }

static void enchant_recompute(EnchExt *x, Game *g) {
    int power = g->world ? ench_bookshelf_power(g->world, x->x, x->y, x->z) : 0;
    ench_table_update(&x->table, &x->slots[0], power);
}

static void enchant_changed(Container *c, int i) {
    if (i == 0 || i == 1) enchant_recompute(c->owner, c->g);
}

/* ContainerEnchantment.transferStackInSlot (also the server window's, net_gui.c) */
ItemStack ench_transfer_stack(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return none;
    ItemStack ret = stack_copy(s2);
    int ok = 1;
    if (n == 0 || n == 1) {
        ok = container_merge(c, s2, 2, 38, 1);
    } else if (s2->id == IT_DYE && s2->damage == 4) {
        ok = container_merge(c, s2, 1, 2, 1);
    } else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s2)) {
        if (s2->tag && s2->count == 1) {
            slot_put(c, 0, stack_copy(s2));
            s2->count = 0;
        } else {
            slot_put(c, 0, stack_make(s2->id, 1, s2->damage));
            s2->count--;
        }
    } else {
        ok = 0;
    }
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s2)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s2) && s2->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s2);
    return ret;
}

static void enchant_draw_book(Game *g, EnchantView *x, float partial) {
    Model *book = model_get("ModelBook");
    if (!book) return;
    int sf = g->scale_factor > 0 ? g->scale_factor : 1;
    glPushMatrix();
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glViewport((g->scaled_width - 320) / 2 * sf, (g->scaled_height - 240) / 2 * sf, 320 * sf, 240 * sf);
    glTranslatef(-0.34f, 0.23f, 0.0f);
    glFrustum(-12.0, 12.0, -9.0, 9.0, 9.0, 80.0);          /* gluPerspective(90, 4/3, 9, 80) */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_CULL_FACE);
    rm_lighting(1);
    glTranslatef(0.0f, 3.3f, -16.0f);
    glScalef(5.0f, 5.0f, 5.0f);
    glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
    tex_bind("textures/entity/enchanting_table_book.png");
    glRotatef(20.0f, 1.0f, 0.0f, 0.0f);
    float f4 = x->oopen + (x->open - x->oopen) * partial;
    glTranslatef((1.0f - f4) * 0.2f, (1.0f - f4) * 0.1f, (1.0f - f4) * 0.25f);
    glRotatef(-(1.0f - f4) * 90.0f - 90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
    float f5 = x->oflip + (x->flip - x->oflip) * partial + 0.25f;
    float f6 = x->oflip + (x->flip - x->oflip) * partial + 0.75f;
    f5 = (f5 - (float)floor_i(f5)) * 1.6f - 0.3f;
    f6 = (f6 - (float)floor_i(f6)) * 1.6f - 0.3f;
    if (f5 < 0.0f) f5 = 0.0f;
    if (f6 < 0.0f) f6 = 0.0f;
    if (f5 > 1.0f) f5 = 1.0f;
    if (f6 > 1.0f) f6 = 1.0f;
    glEnable(GL_NORMALIZE);
    model_render(book, NULL, 0.0f, f5, f6, f4, 0.0f, 0.0625f);
    glDisable(GL_NORMALIZE);
    rm_lighting(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glViewport(0, 0, g->display_width, g->display_height);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
}

void ench_view_draw_bg(EnchantView *x, struct ContainerScreen *cs, Game *g, int mx, int my, float partial, int lapis) {
    Player *p = g->player;
    int left = cs->left, top = cs->top;
    tex_bind(ENCH_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(left, top, 0, 0, cs->xsize, cs->ysize);
    enchant_draw_book(g, x, partial);
    /* the client container's xpSeed is the server value & 0xFFFFFFF0 */
    jr_seed(&g_name_rand, (int64_t)(int32_t)((uint32_t)x->xp_seed & 0xFFFFFFF0u));
    for (int i = 0; i < 3; i++) {
        int n6 = left + 60, n7 = n6 + 20, row = top + 14 + 19 * i;
        tex_bind(ENCH_TEX);
        glColor4f(1, 1, 1, 1);
        int lvl = x->levels[i];
        if (lvl == 0) {
            gui_draw_tex(n6, row, 0, 185, 108, 19);
            continue;
        }
        char num[16], name[256];
        snprintf(num, sizeof num, "%d", lvl);
        int n9 = 86 - font_width(num);
        generate_name(n9, name, sizeof name);
        uint32_t color = 6839882;
        if (!((lapis >= i + 1 && p->xp_level >= lvl) || p->is_creative)) {
            gui_draw_tex(n6, row, 0, 185, 108, 19);
            gui_draw_tex(n6 + 1, row + 1, 16 * i, 239, 16, 16);
            sga_draw_split(name, n7, top + 16 + 19 * i, n9, (color & 0xFEFEFE) >> 1);
            color = 4226832;
        } else {
            int n11 = mx - (left + 60), n12 = my - row;
            if (n11 >= 0 && n12 >= 0 && n11 < 108 && n12 < 19) {
                gui_draw_tex(n6, row, 0, 204, 108, 19);
                color = 0xFFFF80;
            } else {
                gui_draw_tex(n6, row, 0, 166, 108, 19);
            }
            gui_draw_tex(n6 + 1, row + 1, 16 * i, 223, 16, 16);
            sga_draw_split(name, n7, top + 16 + 19 * i, n9, color);
            color = 8453920;
        }
        font_draw_shadow(num, (float)(n7 + 86 - font_width(num)), (float)(top + 16 + 19 * i + 7), color);
        glColor4f(1, 1, 1, 1);
    }
}

static void enchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    EnchExt *x = cs->ext;
    enchant_sync_view(x);
    ench_view_draw_bg(&x->v, cs, g, mx, my, partial, stack_empty(&x->slots[1]) ? 0 : x->slots[1].count);
}

static void enchant_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    EnchExt *x = cs->ext;
    cs_draw_label(x->title, 12, 5);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

/* GuiEnchantment.drawScreen's tooltip over an offer: the clue, then outside creative the level requirement or the
 * lapis and level costs */
void ench_view_draw_tooltip(const EnchantView *x, struct ContainerScreen *cs, Game *g, int mx, int my, int lapis) {
    Player *p = g->player;
    if (!p) return;
    for (int i = 0; i < 3; i++) {
        int lvl = x->levels[i], clue = x->clue[i], wl = x->world_clue[i], cost = i + 1;
        if (!cs_point_in_region(cs, 60, 14 + 19 * i, 108, 17, mx, my) || lvl <= 0 || wl < 0 || !ench_exists(clue)) continue;
        char name[160], l0[256], l2[256], l3[256];
        const char *lines[4];
        int n = 0;
        ench_translated_name(clue, wl, name, sizeof name);
        snprintf(l0, sizeof l0, "\xC2\xA7" "f" "\xC2\xA7" "o%s", I18N_FMT1("container.enchant.clue", name));
        lines[n++] = l0;
        if (!p->is_creative) {
            lines[n++] = "";
            char num[16];
            if (p->xp_level < lvl) {
                snprintf(num, sizeof num, "%d", lvl);
                snprintf(l2, sizeof l2, "\xC2\xA7" "c%s", I18N_FMT1("container.enchant.level.requirement", num));
                lines[n++] = l2;
            } else {
                snprintf(num, sizeof num, "%d", cost);
                snprintf(l2, sizeof l2, "\xC2\xA7%c%s", lapis >= cost ? '7' : 'c',
                         cost == 1 ? i18n("container.enchant.lapis.one") : I18N_FMT1("container.enchant.lapis.many", num));
                snprintf(l3, sizeof l3, "\xC2\xA7" "7%s",
                         cost == 1 ? i18n("container.enchant.level.one") : I18N_FMT1("container.enchant.level.many", num));
                lines[n++] = l2;
                lines[n++] = l3;
            }
        }
        gui_draw_tooltip(g, lines, n, mx, my);
        break;
    }
}

static void enchant_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    EnchExt *x = cs->ext;
    cs_draw(s, g, mx, my, partial);
    enchant_sync_view(x);
    ench_view_draw_tooltip(&x->v, cs, g, mx, my, stack_empty(&x->slots[1]) ? 0 : x->slots[1].count);
}

int ench_view_row_at(struct ContainerScreen *cs, int mx, int my) {
    for (int i = 0; i < 3; i++) {
        int n6 = mx - (cs->left + 60), n7 = my - (cs->top + 14 + 19 * i);
        if (n6 >= 0 && n7 >= 0 && n6 < 108 && n7 < 19) return i;
    }
    return -1;
}

int ench_view_can_enchant(const EnchantView *v, Player *p, const ItemStack *item, const ItemStack *lapis, int row) {
    if (!p || row < 0 || row > 2) return 0;
    int n = row + 1, have = stack_empty(lapis) ? 0 : lapis->count;
    if (have < n && !p->is_creative) return 0;
    if (v->levels[row] <= 0 || stack_empty(item)) return 0;
    return (p->xp_level >= n && p->xp_level >= v->levels[row]) || p->is_creative;
}

static void enchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    cs_mouse_down(s, g, mx, my, button);
    if (!s->data || g->screen != s) return;
    EnchExt *x = cs->ext;
    for (int i = 0; i < 3; i++) {
        int n6 = mx - (cs->left + 60), n7 = my - (cs->top + 14 + 19 * i);
        if (n6 < 0 || n7 < 0 || n6 >= 108 || n7 >= 19) continue;
        ench_table_enchant(&x->table, g->world, x->x, x->y, x->z, g->player, &x->slots[0], &x->slots[1], i);
    }
}

/* GuiEnchantment.tickBook */
void ench_view_tick(EnchantView *x, const ItemStack *item) {
    if (!stacks_equal(item, &x->last)) {
        stack_free(&x->last);
        x->last = stack_copy(item);
        do {
            int a = jr_next_int_n(&x->rand, 4);
            int b = jr_next_int_n(&x->rand, 4);
            x->flip_t += (float)(a - b);
        } while (x->flip <= x->flip_t + 1.0f && x->flip >= x->flip_t - 1.0f);
    }
    x->ticks++;
    x->oflip = x->flip;
    x->oopen = x->open;
    int any = x->levels[0] || x->levels[1] || x->levels[2];
    x->open += any ? 0.2f : -0.2f;
    if (x->open < 0.0f) x->open = 0.0f;
    if (x->open > 1.0f) x->open = 1.0f;
    float f = (x->flip_t - x->flip) * 0.4f;
    if (f < -0.2f) f = -0.2f;
    if (f > 0.2f) f = 0.2f;
    x->flip_a += (f - x->flip_a) * 0.9f;
    x->flip += x->flip_a;
}

static int enchant_tick(ContainerScreen *cs, Game *g) {
    EnchExt *x = cs->ext;
    if (!g->world || BS_ID(world_get_state(g->world, x->x, x->y, x->z)) != 116 || dist_sq(g, x->x, x->y, x->z) > 64.0) {
        game_display_screen(g, NULL);
        return 1;
    }
    enchant_sync_view(x);
    ench_view_tick(&x->v, &x->slots[0]);
    return 0;
}

static void enchant_close(ContainerScreen *cs, Game *g) {
    EnchExt *x = cs->ext;
    give_back(g, &x->slots[0]);
    give_back(g, &x->slots[1]);
    ench_view_free(&x->v);
}

static const ScreenClass ENCHANT_SCREEN_CLASS = {
    "GuiEnchantment", cs_init, enchant_draw, cs_tick, cs_key, enchant_mouse_down, cs_mouse_up, cs_mouse_drag, wheel_noop, cs_close, 0, cs_closed};

Screen *screen_enchanting(Game *g, int x, int y, int z) {
    if (!g->player || !g->world) return NULL;
    ContainerScreen *cs = container_screen_alloc(GUI_KIND_ENCHANTING_TABLE);
    EnchExt *e = xcalloc(1, sizeof *e);
    cs->ext = e;
    cs->texture = ENCH_TEX;
    e->x = x; e->y = y; e->z = z;
    ench_view_init(&e->v);
    e->table.xp_seed = player_xp_seed(g->player);
    Nbt *t = tile_get(g->world, x, y, z);
    const char *custom = t ? nbt_string(t, "CustomName", NULL) : NULL;
    snprintf(e->title, sizeof e->title, "%s", custom && custom[0] ? custom : i18n("container.enchant"));
    Container *c = &cs->c;
    container_add(c, &e->slots[0], INV_OTHER, 0, 15, 47, SK_ENCHANT_ITEM);
    container_add(c, &e->slots[1], INV_OTHER, 1, 35, 47, SK_ENCHANT_LAPIS);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = e;
    c->transfer = ench_transfer_stack;
    c->changed = enchant_changed;
    cs->draw_bg = enchant_bg;
    cs->draw_fg = enchant_fg;
    cs->on_tick = enchant_tick;
    cs->on_close = enchant_close;
    return screen_new(&ENCHANT_SCREEN_CLASS, cs);
}

/* ================================================================== GuiRepair */
#define ANVIL_TEX "textures/gui/container/anvil.png"

typedef struct {
    int x, y, z;
    ItemStack slots[3];
    AnvilLogic logic;
    TextField field;
    ItemStack last_left;       /* last slot 0 contents seen by the GUI listener */
    ContainerScreen *cs;
} AnvilExt;

static void anvil_recompute(AnvilExt *a) {
    Player *p = a->cs->c.g->player;
    ItemStack out = anvil_update_output(&a->logic, &a->slots[0], &a->slots[1], p && p->is_creative);
    stack_free(&a->slots[2]);
    a->slots[2] = out;
}

/* ContainerRepair.updateItemName */
static void anvil_update_item_name(AnvilExt *a, const char *name) {
    anvil_set_item_name(&a->logic, &a->slots[2], name);
    anvil_recompute(a);
}

/* GuiRepair.renameItem */
static void anvil_rename(AnvilExt *a) {
    const char *text = a->field.text;
    if (!stack_empty(&a->slots[0]) && !stack_has_display_name(&a->slots[0])) {
        char disp[256];
        gui_item_display_name(&a->slots[0], disp, sizeof disp);
        if (!strcmp(text, disp)) text = "";
    }
    char copy[256];
    snprintf(copy, sizeof copy, "%s", text);
    anvil_update_item_name(a, copy);
}

static void anvil_changed(Container *c, int i) {
    AnvilExt *a = c->owner;
    if (i != 0 && i != 1) return;
    anvil_recompute(a);                                   /* onCraftMatrixChanged */
    if (!stacks_equal(&a->slots[0], &a->last_left)) {     /* GuiRepair.sendSlotContents(slot 0) */
        stack_free(&a->last_left);
        a->last_left = stack_copy(&a->slots[0]);
        if (stack_empty(&a->slots[0])) {
            textfield_set(&a->field, "");
            a->field.enabled = 0;
        } else {
            char disp[256];
            gui_item_display_name(&a->slots[0], disp, sizeof disp);
            textfield_set(&a->field, disp);
            a->field.line_scroll = 0;
            a->field.enabled = 1;
            anvil_rename(a);
        }
    }
}

static int anvil_can_take(Container *c, int i) {
    if (i != 2) return 1;
    AnvilExt *a = c->owner;
    Player *p = c->g->player;
    return (p->is_creative || p->xp_level >= a->logic.maximum_cost) && a->logic.maximum_cost > 0 && !stack_empty(&a->slots[2]);
}

/* output Slot.onTake */
static void anvil_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    if (i != 2) return;
    AnvilExt *a = c->owner;
    Game *g = c->g;
    Player *p = g->player;
    World *w = g->world;
    int cost = a->logic.maximum_cost;
    if (!p->is_creative) player_remove_levels(p, cost);
    slot_put(c, 0, stack_make(0, 0, 0));
    int mat = a->logic.material_cost;
    if (mat > 0 && !stack_empty(&a->slots[1]) && a->slots[1].count > mat) {
        a->slots[1].count -= mat;
        c->dirty = 1;
        if (c->changed) c->changed(c, 1);
    } else {
        slot_put(c, 1, stack_make(0, 0, 0));
    }
    a->logic.maximum_cost = 0;
    if (!w) return;
    BState st = world_get_state(w, a->x, a->y, a->z);
    if (!p->is_creative && BS_ID(st) == ID_ANVIL && jr_next_float(&p->e.rand) < 0.12f) {
        int id;
        int meta = block_state_to_legacy(st, &id);
        int dmg = (meta >> 2 & 3) + 1;
        if (dmg > 2) {
            world_set_state(w, a->x, a->y, a->z, BS_AIR, 3);
            world_play_event(w, NULL, 1029, a->x, a->y, a->z, 0);
        } else {
            world_set_state(w, a->x, a->y, a->z, block_state_from_legacy(ID_ANVIL, (meta & 3) | dmg << 2), 2);
            world_play_event(w, NULL, 1030, a->x, a->y, a->z, 0);
        }
    } else {
        world_play_event(w, NULL, 1030, a->x, a->y, a->z, 0);
    }
}

/* ContainerRepair.transferStackInSlot */
static ItemStack transfer_anvil(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return none;
    ItemStack ret = stack_copy(s2);
    int ok = 1;
    if (n == 2) ok = container_merge(c, s2, 3, 39, 1);
    else if (n == 0 || n == 1) ok = container_merge(c, s2, 3, 39, 0);
    else if (n >= 3 && n < 39) ok = container_merge(c, s2, 0, 2, 0);
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s2)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s2) && s2->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s2);
    return ret;
}

static void anvil_layout(ContainerScreen *cs, Game *g) {
    (void)g;
    AnvilExt *a = cs->ext;
    a->field.x = cs->left + 62;
    a->field.y = cs->top + 24;
}

/* GuiRepair.drawGuiContainerBackgroundLayer: the window, the field's box (dark without an item), and the cross
 * over the arrow when there are inputs but no output */
void anvil_view_draw_bg(struct ContainerScreen *cs, const ItemStack *left, const ItemStack *right, const ItemStack *out) {
    tex_bind(ANVIL_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    gui_draw_tex(cs->left + 59, cs->top + 20, 0, cs->ysize + (stack_empty(left) ? 16 : 0), 110, 16);
    if ((!stack_empty(left) || !stack_empty(right)) && stack_empty(out))
        gui_draw_tex(cs->left + 99, cs->top + 45, cs->xsize, 0, 28, 21);
}

static void anvil_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    AnvilExt *a = cs->ext;
    anvil_view_draw_bg(cs, &a->slots[0], &a->slots[1], &a->slots[2]);
}

/* GuiRepair.drawGuiContainerForegroundLayer */
void anvil_view_draw_fg(struct ContainerScreen *cs, Game *g, int max_cost, const ItemStack *out, int can_take) {
    glDisable(GL_LIGHTING);
    glDisable(GL_BLEND);
    cs_draw_label(i18n("container.repair"), 60, 6);
    if (max_cost <= 0) return;
    uint32_t color = 8453920;
    int show = 1;
    char num[16];
    snprintf(num, sizeof num, "%d", max_cost);
    const char *str = I18N_FMT1("container.repair.cost", num);
    if (max_cost >= 40 && !(g->player && g->player->is_creative)) {
        str = i18n("container.repair.expensive");
        color = 0xFF6060;
    } else if (stack_empty(out)) {
        show = 0;
    } else if (!can_take) {
        color = 0xFF6060;
    }
    if (!show) return;
    uint32_t shade = 0xFF000000u | (color & 0xFCFCFC) >> 2 | (color & 0xFF000000u);
    int x = cs->xsize - 8 - font_width(str);
    if (gui_is_unicode()) {   /* the unicode font gets a dark box instead of the three shadow copies */
        gui_draw_rect(x - 3, 65, cs->xsize - 7, 77, 0xFF000000u);
        gui_draw_rect(x - 2, 66, cs->xsize - 8, 76, 0xFF3B3B3Bu);
    } else {
        font_draw(str, (float)x, 68.0f, shade);
        font_draw(str, (float)(x + 1), 67.0f, shade);
        font_draw(str, (float)(x + 1), 68.0f, shade);
    }
    font_draw(str, (float)x, 67.0f, color);
}

static void anvil_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)mx; (void)my;
    AnvilExt *a = cs->ext;
    anvil_view_draw_fg(cs, g, a->logic.maximum_cost, &a->slots[2], anvil_can_take(&cs->c, 2));
}

/* GuiTextField.drawTextBox without background (text / disabled colour -1) */
void anvil_view_draw_field(TextField *t) {
    uint32_t color = 0xFFFFFF;
    int len = (int)strlen(t->text);
    if (t->line_scroll > len) t->line_scroll = len;
    char visible[256], before[256];
    font_trim(t->text + t->line_scroll, t->w, visible, sizeof visible);
    int cur = t->cursor - t->line_scroll;
    font_draw_shadow(visible, (float)t->x, (float)t->y, color);
    if (t->focused && t->cursor_counter / 6 % 2 == 0 && cur >= 0 && cur <= (int)strlen(visible)) {
        snprintf(before, sizeof before, "%.*s", cur, visible);
        int cx = t->x + font_width(before);
        if (t->cursor < len || text_u16_units(t->text, len) >= t->max_len) gui_draw_rect(cx, t->y - 1, cx + 1, t->y + 1 + FONT_HEIGHT, 0xFFD0D0D0u);
        else font_draw_shadow("_", (float)cx, (float)t->y, color);
    }
}

static void anvil_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    cs_draw(s, g, mx, my, partial);
    glDisable(GL_LIGHTING);
    glDisable(GL_BLEND);
    anvil_view_draw_field(&((AnvilExt *)cs->ext)->field);
}

static void anvil_key(Screen *s, Game *g, int key, uint32_t chr) {
    ContainerScreen *cs = s->data;
    AnvilExt *a = cs->ext;
    if (!key) {
        if (a->field.focused && a->field.enabled && textfield_key(&a->field, 0, chr)) anvil_rename(a);
        return;
    }
    if (a->field.focused && key != KEY_ESCAPE) {
        /* textboxKeyTyped consumes printable keys (they arrive as characters) and the editing keys */
        if (a->field.enabled && textfield_key(&a->field, key, 0)) anvil_rename(a);
        return;
    }
    cs_key(s, g, key, chr);
}

static void anvil_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    cs_mouse_down(s, g, mx, my, button);
    /* then nameField.mouseClicked - [forgegui5] on this screen object whatever the loop did (2 only outside a press) */
    if (!s->data) return;
    textfield_click(&((AnvilExt *)cs->ext)->field, mx, my, button);
}

static int anvil_tick(ContainerScreen *cs, Game *g) {
    AnvilExt *a = cs->ext;
    if (!g->world || BS_ID(world_get_state(g->world, a->x, a->y, a->z)) != ID_ANVIL || dist_sq(g, a->x, a->y, a->z) > 64.0) {
        game_display_screen(g, NULL);
        return 1;
    }
    textfield_tick(&a->field);
    return 0;
}

static void anvil_close(ContainerScreen *cs, Game *g) {
    AnvilExt *a = cs->ext;
    give_back(g, &a->slots[0]);
    give_back(g, &a->slots[1]);
    stack_free(&a->slots[2]);
    stack_free(&a->last_left);
}

static const ScreenClass ANVIL_SCREEN_CLASS = {
    "GuiRepair", cs_init, anvil_draw, cs_tick, anvil_key, anvil_mouse_down, cs_mouse_up, cs_mouse_drag, wheel_noop, cs_close, 0, cs_closed};

Screen *screen_anvil(Game *g, int x, int y, int z) {
    if (!g->player || !g->world) return NULL;
    ContainerScreen *cs = container_screen_alloc(GUI_KIND_ANVIL);
    AnvilExt *a = xcalloc(1, sizeof *a);
    cs->ext = a;
    cs->texture = ANVIL_TEX;
    a->cs = cs;
    a->x = x; a->y = y; a->z = z;
    textfield_init(&a->field, 0, 0, 103, 12, 35);
    a->field.bordered = 0;
    a->field.enabled = 0;
    Container *c = &cs->c;
    container_add(c, &a->slots[0], INV_OTHER, 0, 27, 47, SK_NORMAL);
    container_add(c, &a->slots[1], INV_OTHER, 1, 76, 47, SK_NORMAL);
    container_add(c, &a->slots[2], INV_OTHER, 2, 134, 47, SK_CRAFT_RESULT);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = a;
    c->transfer = transfer_anvil;
    c->changed = anvil_changed;
    c->on_take = anvil_on_take;
    c->custom_can_take = anvil_can_take;
    cs->draw_bg = anvil_bg;
    cs->draw_fg = anvil_fg;
    cs->on_tick = anvil_tick;
    cs->on_close = anvil_close;
    cs->layout = anvil_layout;
    return screen_new(&ANVIL_SCREEN_CLASS, cs);
}

/* ================================================================== GuiBeacon */
#define BEACON_TEX "textures/gui/container/beacon.png"

typedef struct {
    int x, y, z;
    ItemStack payment;
    BeaconView v;
} BeaconExt;

static const int BEACON_EFFECTS[4][2] = {{EFF_SPEED, EFF_HASTE}, {EFF_RESISTANCE, EFF_JUMP_BOOST}, {EFF_STRENGTH, 0}, {EFF_REGENERATION, 0}};
static const int BEACON_EFFECT_COUNT[4] = {2, 2, 1, 1};

static int potion_icon_index(int id) {   /* Potion.getStatusIconIndex */
    switch (id) {
    case EFF_SPEED: return 0;
    case EFF_HASTE: return 2;
    case EFF_STRENGTH: return 4;
    case EFF_REGENERATION: return 7;
    case EFF_JUMP_BOOST: return 10;
    case EFF_RESISTANCE: return 14;
    default: return 0;
    }
}

/* GuiBeacon.Button(id, x, y, iconTexture, iconX, iconY): a GuiButton of 22 by 22 with no label, added to the
 * buttonList ([forgegui3] the screen's buttons kept elsewhere: game.h) */
static BeaconButton *beacon_add_button(BeaconView *b, int kind, int id, int x, int y, int u, int v) {
    BeaconButton *bt = &b->btn[b->nbtn < (int)(sizeof b->btn / sizeof b->btn[0]) ? b->nbtn++ : b->nbtn - 1];
    memset(bt, 0, sizeof *bt);
    button_init(&bt->b, id, b->left + x, b->top + y, 22, 22, "");
    bt->kind = kind; bt->u = u; bt->v = v;
    screen_button_add(&bt->b);
    return bt;
}

static BeaconButton *beacon_add_power(BeaconView *b, int id, int x, int y, int effect, int tier) {
    int icon = potion_icon_index(effect);
    BeaconButton *bt = beacon_add_button(b, BEACON_BTN_POWER, id, x, y, icon % 8 * 18, 198 + icon / 8 * 18);
    bt->effect = effect;
    bt->tier = tier;
    return bt;
}

/* GuiBeacon.updateScreen: the confirm button follows the payment and the primary power; the first time after initGui
 * (buttonsNotDrawn, the levels known) the power buttons are made - ids from 100, each tier's centred over its row -
 * and added to the buttonList */
void beacon_view_tick(BeaconView *b, int has_payment) {
    int primary = beacon_valid_effect(b->primary), id = 100;
    if (!b->built && b->levels >= 0) {
        b->built = 1;
        for (int tier = 0; tier <= 2; tier++) {
            int count = BEACON_EFFECT_COUNT[tier], width = count * 22 + (count - 1) * 2;
            for (int j = 0; j < count; j++) {
                int effect = BEACON_EFFECTS[tier][j];
                BeaconButton *bt = beacon_add_power(b, id++, 76 + j * 24 - width / 2, 22 + tier * 25, effect, tier);
                if (tier >= b->levels) bt->b.enabled = 0;
                else if (effect == primary) bt->selected = 1;
            }
        }
        int count = BEACON_EFFECT_COUNT[3] + 1, width = count * 22 + (count - 1) * 2;
        for (int j = 0; j < count - 1; j++) {
            BeaconButton *bt = beacon_add_power(b, id++, 167 + j * 24 - width / 2, 47, BEACON_EFFECTS[3][j], 3);
            if (3 >= b->levels) bt->b.enabled = 0;
            else if (BEACON_EFFECTS[3][j] == beacon_valid_effect(b->secondary)) bt->selected = 1;
        }
        if (primary) {
            BeaconButton *bt = beacon_add_power(b, id++, 167 + (count - 1) * 24 - width / 2, 47, primary, 3);
            if (3 >= b->levels) bt->b.enabled = 0;
            else if (primary == beacon_valid_effect(b->secondary)) bt->selected = 1;
        }
    }
    if (b->nbtn > 0) b->btn[0].b.enabled = has_payment && primary != 0;   /* beaconConfirmButton.enabled */
}

/* GuiBeacon.initGui: the confirm (-1) and cancel (-2) buttons, the confirm disabled, buttonsNotDrawn */
void beacon_view_init(BeaconView *b, int left, int top) {
    b->nbtn = 0;
    b->built = 0;
    b->left = left;
    b->top = top;
    beacon_add_button(b, BEACON_BTN_CONFIRM, -1, 164, 107, 90, 220)->b.enabled = 0;
    beacon_add_button(b, BEACON_BTN_CANCEL, -2, 190, 107, 112, 220);
}

/* GuiButton.hovered as drawButton sets it (a hidden or removed button is not drawn) */
static int beacon_button_hovered(const BeaconButton *bt, int mx, int my) {
    const Button *b = &bt->b;
    return b->visible && !b->removed && mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
}

/* drawGuiContainerBackgroundLayer (the window, the four payment items) and the buttons */
void beacon_view_draw_bg(const BeaconView *b, struct ContainerScreen *cs, int mx, int my) {
    tex_bind(BEACON_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    ItemStack icons[4] = {stack_make(IT_EMERALD, 1, 0), stack_make(IT_DIAMOND, 1, 0), stack_make(IT_GOLD_INGOT, 1, 0), stack_make(IT_IRON_INGOT, 1, 0)};
    for (int i = 0; i < 4; i++) gui_draw_item(&icons[i], cs->left + 42 + 22 * i, cs->top + 109);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    for (int i = 0; i < b->nbtn; i++) {   /* GuiScreen.drawScreen: buttons (GuiBeacon.Button.drawButton) */
        const BeaconButton *bt = &b->btn[i];
        int x = bt->b.x, y = bt->b.y, w = bt->b.w;
        if (!bt->b.visible || bt->b.removed) continue;
        tex_bind(BEACON_TEX);
        glColor4f(1, 1, 1, 1);
        int u = 0;
        if (!bt->b.enabled) u += w * 2;
        else if (bt->selected) u += w;
        else if (beacon_button_hovered(bt, mx, my)) u += w * 3;
        gui_draw_tex(x, y, u, 219, w, bt->b.h);
        if (bt->kind == BEACON_BTN_POWER) tex_bind("textures/gui/container/inventory.png");
        gui_draw_tex(x + 2, y + 2, bt->u, bt->v, 18, 18);
    }
}

/* drawGuiContainerForegroundLayer: the two headings and the hovered button's tooltip */
void beacon_view_draw_fg(const BeaconView *b, struct ContainerScreen *cs, Game *g, int mx, int my) {
    font_draw_centered(i18n("tile.beacon.primary"), 62, 10, 0xE0E0E0);
    font_draw_centered(i18n("tile.beacon.secondary"), 169, 10, 0xE0E0E0);
    for (int i = 0; i < b->nbtn; i++) {
        const BeaconButton *bt = &b->btn[i];
        if (!beacon_button_hovered(bt, mx, my)) continue;
        char text[128];
        if (bt->kind == BEACON_BTN_CONFIRM) snprintf(text, sizeof text, "%s", i18n("gui.done"));
        else if (bt->kind == BEACON_BTN_CANCEL) snprintf(text, sizeof text, "%s", i18n("gui.cancel"));
        else snprintf(text, sizeof text, "%s%s", i18n(potion_name(bt->effect)), bt->tier >= 3 && bt->effect != EFF_REGENERATION ? " II" : "");
        const char *line = text;
        gui_draw_tooltip(g, &line, 1, mx - cs->left, my - cs->top);
        break;
    }
}

/* GuiBeacon.actionPerformed: by the id for confirm and cancel (a mod's button of id -1 or -2 too), a PowerButton's
 * choice otherwise */
static int beacon_view_action(BeaconView *b, const Button *act, int has_payment) {
    if (!act) return -1;
    if (act->id == -2) return BEACON_BTN_CANCEL;
    if (act->id == -1) return BEACON_BTN_CONFIRM;
    for (int i = 0; i < b->nbtn; i++) {
        const BeaconButton *bt = &b->btn[i];
        if (&bt->b != act || bt->kind != BEACON_BTN_POWER) continue;
        if (bt->selected) return -1;
        if (bt->tier < 3) b->primary = bt->effect;   /* tileBeacon.setField(1 / 2, Potion.getIdFromPotion(effect)) */
        else b->secondary = bt->effect;
        screen_buttons_clear();                      /* this.buttonList.clear(): the mods' buttons with them */
        beacon_view_init(b, b->left, b->top);        /* this.initGui() */
        beacon_view_tick(b, has_payment);            /* this.updateScreen() */
        return BEACON_BTN_POWER;
    }
    return -1;
}

/* [forgegui4] the beacon a press is on, for its actionPerformed (game.c ScreenAction) */
static BeaconView *beacon_pressing;
static int beacon_pressing_payment, beacon_last;
static void (*beacon_on_acted)(Screen *s, Game *g, int what);

static void beacon_view_act(Screen *s, Game *g, Button *act) {
    int r = beacon_view_action(beacon_pressing, act, beacon_pressing_payment);
    if (r == -1) return;
    beacon_last = r;
    if (beacon_on_acted) beacon_on_acted(s, g, r);
}

/* GuiScreen.mouseClicked: [forgegui4] every button the press is on, in buttonList's order - ActionPerformedEvent.Pre
 * (game.c screen_button_act; cancelled, the loop ends), the click, actionPerformed with the button it left (a power
 * chosen makes the buttons again: the loop goes on over the new ones, as Forge's index over buttonList does), Post -
 * then [forgegui3] the mods' after them */
int beacon_view_click(BeaconView *b, int mx, int my, int has_payment, void (*acted)(Screen *s, Game *g, int what)) {
    unsigned shown = screen_shown();
    beacon_pressing = b;
    beacon_pressing_payment = has_payment;
    beacon_on_acted = acted;
    beacon_last = -1;
    for (int i = 0; i < b->nbtn; i++) {
        Button *bt = &b->btn[i].b, *act;
        if (!button_hit(bt, mx, my)) continue;
        int go = screen_button_act(bt, &act);
        if (screen_shown() != shown) return beacon_last;
        if (!go) return beacon_last;
        gui_play_click();
        if (!screen_button_done(beacon_view_act, act)) return beacon_last;
    }
    screen_mods_press(mx, my, beacon_view_act);
    return beacon_last;
}

/* [blocks] TileEntityBeacon.payment, which the container's slot is */
static void beacon_payment_load(BeaconExt *b, Game *g) {
    Nbt *t = g->world ? tile_get(g->world, b->x, b->y, b->z) : NULL;
    stack_free(&b->payment);
    memset(&b->payment, 0, sizeof b->payment);
    if (t) tile_items_load(t, &b->payment, 1);
}
static void beacon_payment_store(BeaconExt *b, Game *g) {
    Nbt *t = g->world ? tile_get(g->world, b->x, b->y, b->z) : NULL;
    if (t) tile_items_save(g->world, t, &b->payment, 1);
}
static void beacon_after_click(ContainerScreen *cs, Game *g) { beacon_payment_store(cs->ext, g); }

static void beacon_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    BeaconExt *b = cs->ext;
    beacon_view_draw_bg(&b->v, cs, mx, my);
}

static void beacon_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    BeaconExt *b = cs->ext;
    beacon_view_draw_fg(&b->v, cs, g, mx, my);
}

/* GuiBeacon.initGui after GuiContainer's (guiLeft, guiTop) */
static void beacon_layout(ContainerScreen *cs, Game *g) {
    BeaconExt *b = cs->ext;
    (void)g;
    beacon_view_init(&b->v, cs->left, cs->top);
}

static int beacon_tick(ContainerScreen *cs, Game *g) {
    BeaconExt *b = cs->ext;
    Nbt *t = g->world ? tile_get(g->world, b->x, b->y, b->z) : NULL;
    if (!t || BS_ID(world_get_state(g->world, b->x, b->y, b->z)) != ID_BEACON || dist_sq(g, b->x, b->y, b->z) > 64.0) {
        game_display_screen(g, NULL);
        return 1;
    }
    beacon_payment_load(b, g);
    b->v.levels = nbt_get(t, "Levels") ? (int)nbt_int(t, "Levels", 0) : -1;
    beacon_view_tick(&b->v, !stack_empty(&b->payment));
    return 0;
}

/* GuiBeacon.actionPerformed's cancel and confirm */
static void beacon_acted(Screen *s, Game *g, int r) {
    ContainerScreen *cs = s->data;
    BeaconExt *b = cs->ext;
    if (r == BEACON_BTN_CANCEL) { game_display_screen(g, NULL); return; }
    if (r == BEACON_BTN_CONFIRM) {
        /* NetHandlerPlayServer "MC|Beacon": consume one payment item, store the powers */
        beacon_payment_load(b, g);
        if (!stack_empty(&b->payment)) {
            b->payment.count--;
            st_normalize(&b->payment);
            beacon_payment_store(b, g);
            Nbt *t = tile_get_or_create(g->world, b->x, b->y, b->z);
            if (t) {
                nbt_set_int(t, TAG_INT, "Primary", beacon_valid_effect(b->v.primary));
                nbt_set_int(t, TAG_INT, "Secondary", beacon_valid_effect(b->v.secondary));
                Chunk *ch = world_get_chunk_if_loaded(g->world, b->x >> 4, b->z >> 4);
                if (ch) ch->is_modified = 1;
            }
        }
        game_display_screen(g, NULL);
    }
}

static void beacon_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    BeaconExt *b = cs->ext;
    /* GuiContainer.mouseClicked: the loop, then - [forgegui5] whatever it did - the slot code (cs_mouse_down; not over
     * the container confirm / cancel closed) */
    if (button == 0) beacon_view_click(&b->v, mx, my, !stack_empty(&b->payment), beacon_acted);
    cs_mouse_down(s, g, mx, my, button);
}

/* ContainerBeacon.transferStackInSlot */
ItemStack gui_transfer_beacon(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return none;
    ItemStack ret = stack_copy(s2);
    int ok;
    if (n == 0) ok = container_merge(c, s2, 1, 37, 1);
    else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s2) && s2->count == 1) ok = container_merge(c, s2, 0, 1, 0);
    else if (n >= 1 && n < 28) ok = container_merge(c, s2, 28, 37, 0);
    else if (n >= 28 && n < 37) ok = container_merge(c, s2, 1, 28, 0);
    else ok = container_merge(c, s2, 1, 37, 0);
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s2)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s2) && s2->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s2);
    return ret;
}

static void beacon_close(ContainerScreen *cs, Game *g) {
    BeaconExt *b = cs->ext;
    beacon_payment_load(b, g);
    if (stack_empty(&b->payment)) { stack_free(&b->payment); return; }
    /* ContainerBeacon.onContainerClosed: beaconSlot.decrStackSize(getSlotStackLimit() = 1) is dropped (dropItem) */
    ItemStack t = stack_copy(&b->payment);
    t.count = 1;
    b->payment.count--;
    st_normalize(&b->payment);
    beacon_payment_store(b, g);
    stack_free(&b->payment);
    player_toss_stack(g->player, t, 0);
}

static const ScreenClass BEACON_SCREEN_CLASS = {
    "GuiBeacon", cs_init, cs_draw, cs_tick, cs_key, beacon_mouse_down, cs_mouse_up, cs_mouse_drag, wheel_noop, cs_close, 0, cs_closed};

Screen *screen_beacon(Game *g, int x, int y, int z) {
    if (!g->player || !g->world) return NULL;
    Nbt *t = tile_get_or_create(g->world, x, y, z);
    ContainerScreen *cs = container_screen_alloc(GUI_KIND_BEACON);
    BeaconExt *b = xcalloc(1, sizeof *b);
    cs->ext = b;
    cs->texture = BEACON_TEX;
    cs->xsize = 230;
    cs->ysize = 219;
    b->x = x; b->y = y; b->z = z;
    b->v.levels = t && nbt_get(t, "Levels") ? (int)nbt_int(t, "Levels", 0) : -1;
    b->v.primary = t ? beacon_valid_effect((int)nbt_int(t, "Primary", 0)) : 0;
    b->v.secondary = t ? beacon_valid_effect((int)nbt_int(t, "Secondary", 0)) : 0;
    beacon_payment_load(b, g);
    Container *c = &cs->c;
    container_add(c, &b->payment, INV_OTHER, 0, 136, 110, SK_BEACON_PAYMENT);
    container_add_player_inventory(c, g->player, 36, 137);
    c->owner = b;
    c->transfer = gui_transfer_beacon;
    cs->draw_bg = beacon_bg;
    cs->draw_fg = beacon_fg;
    cs->layout = beacon_layout;
    cs->on_tick = beacon_tick;
    cs->on_close = beacon_close;
    cs->after_click = beacon_after_click;
    return screen_new(&BEACON_SCREEN_CLASS, cs);
}
