/* enchant.c - the enchanting logic (enchant.h):
 *   Enchantment registry (all 1.12.2 enchantments: ids, rarity, EnumEnchantmentType, min / max enchantability,
 *   canApply, canApplyTogether, treasure / curse flags, translated names), EnchantmentHelper (calcItemStackEnchantability,
 *   buildEnchantmentList, getEnchantmentDatas, addRandomEnchantment, get / setEnchantments), ContainerEnchantment
 *   (bookshelf power, xpSeed, offers, clues, lapis / level cost, enchantItem) and ContainerRepair.updateRepairOutput
 *   (material repair, combining, enchanted books, rename, prior work penalty, "Too Expensive!").
 *
 * EntityPlayer.xpSeed is the Player's own (player.c reads and writes it as "XpSeed"). enchantItem counts
 * stat.itemEnchanted and fires the enchanted_item advancement trigger. The containers these drive are the server's
 * windows (server_window.c); the client's screens over them are gui_enchant.c. */
#include "enchant.h"
#include "gui.h"            /* i18n, gui_item_display_name */
#include "advancements.h"
#include "mods.h"           /* Forge's AnvilUpdateEvent (mods agent) */
#include "mods_reg.h"       /* the Lua mods' enchantments */
#include "blocks_internal.h"
#include "events.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

enum { IT_BOOK = 340, IT_ENCHANTED_BOOK = 403, IT_FISHING_ROD = 346, IT_BOW = 261, IT_SHEARS = 359, IT_ELYTRA = 443,
       IT_SHIELD = 442, IT_SKULL = 397, IT_DYE = 351, IT_LEATHER = 334, IT_IRON_INGOT = 265, IT_GOLD_INGOT = 266,
       IT_DIAMOND = 264, IT_EMERALD = 388, B_BOOKSHELF = 47 };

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
static int item_is_damageable(int id) {   /* Item.isDamageable: an item with subtypes still is when it does not stack */
    const Item *it = item_by_id(id);
    return it && it->max_damage > 0 && (!it->has_subtypes || it->max_stack == 1);
}
static int item_max_damage(int id) { const Item *it = item_by_id(id); return it ? it->max_damage : 0; }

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
        if (st->tag) nbt_remove(st->tag, "ench");
        nbt_free(list);
    } else if (st->id != IT_ENCHANTED_BOOK) {
        nbt_add(ensure_tag(st), list);
    } else {
        nbt_free(list);
    }
}

/* ================================================================== EntityPlayer.xpSeed */
/* the player's own field: read from its own save (player.c), copied across a respawn with the rest of the Player,
 * and 0 for a player that was never saved */
int  player_xp_seed(Player *p) { return p ? p->xp_seed : 0; }
void player_set_xp_seed(Player *p, int seed) { if (p) p->xp_seed = seed; }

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
        nbt_remove(d, "Name");
        if (d->count == 0) nbt_remove(s->tag, "display");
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

int anvil_output_takeable(const AnvilLogic *a, const Player *p, const ItemStack *output) {
    return p && (p->is_creative || p->xp_level >= a->maximum_cost) && a->maximum_cost > 0 && !stack_empty(output);
}
