/* mods_reg.c - the Lua mods' registries past blocks, items, mobs and dimensions (mods_reg.h): potions, potion types
 * and brewing, enchantments, villager professions and trades, sound events, biomes with Forge's BiomeManager and
 * BiomeDictionary, their place in the creative tabs, and the numbering a world keeps of them (FML/Registries).
 *
 * Each registry here is what Forge's is for a Forge mod's entry: the object vanilla's code asks (Potion.isReady,
 * Enchantment.getMinEnchantability, Biome.getRandomTreeFeature, ...) answers from the definition the mod gave, or -
 * where a Forge mod overrides the method - from the mod's own function (mod_lua_reg.c). The engine reaches these
 * where it reaches the Forge layer's: the potions through ModPotionHooks (potion.c), the professions through
 * VillagerModHooks (mobs_passive2.c), the rest at the place vanilla's code would meet the mod's object.
 *
 * Everything is registered while the mods load and read-only afterwards, so the chunk mesher and the terrain
 * workers may read a biome's numbers without a lock; what calls into Lua takes the bus lock (mod_lua_reg.c). */
#include "mods_reg.h"
#include "mods.h"
#include "entity_internal.h"
#include "gen_biome.h"
#include "gui.h"
#include "gui_enchant.h"
#include "advancements.h"
#include "crafting.h"
#include "item.h"

#include "render.h"
#include "textures.h"
#include "util.h"
#include "world.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the Lua front end's behaviour (mod_lua_reg.c; stubs without LuaJIT) */
int   modlua_reg_potion_ready(const char *full, int duration, int amplifier);
void  modlua_reg_potion_perform(const char *full, Entity *e, int amplifier);
void  modlua_reg_potion_affect(const char *full, Entity *source, Entity *indirect, Entity *target, int amplifier,
                               double health);
int   modlua_reg_ench_level_fn(const char *full, const char *which, int level, int dflt);
int   modlua_reg_ench_stack_fn(const char *full, const char *which, const ItemStack *st, int dflt);
int   modlua_reg_ench_other_fn(const char *full, const char *other, int dflt);
int   modlua_reg_ench_item_fn(const char *full, const char *item, int dflt);
float modlua_reg_ench_damage_fn(const char *full, int level, int creature_attribute, float dflt);
int   modlua_reg_ench_protection_fn(const char *full, int level, const DamageSource *s, int dflt);
void  modlua_reg_ench_effect_fn(const char *full, const char *which, Entity *a, Entity *b, int level);
void  modlua_reg_trade_fn(int handle, Entity *villager, JRandom *r);
int   modlua_reg_biome_decorate(const char *full, World *w, JRandom *r, int bx, int bz);
int   modlua_reg_biome_tree(const char *full, JRandom *r);

/* "name" in a mod's namespace: lower-case letters, digits, underscores, slashes and dots, as a ResourceLocation path */
static int good_name(const char *s) {
    if (!s || !*s) return 0;
    for (; *s; s++) if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '_' || *s == '/' || *s == '.')) return 0;
    return 1;
}

/* "mod:name" from a definition's mod and name */
static void make_full(char *out, size_t n, const char *mod, const char *name) { snprintf(out, n, "%s:%s", mod, name); }

/* a ResourceLocation as Forge reads it: no colon is minecraft's, both halves lower-cased */
static void rl_canon(const char *in, char *out, size_t n) {
    const char *c = in ? strchr(in, ':') : NULL;
    size_t k = 0;
    if (!in) in = "";
    if (!c) k = (size_t)snprintf(out, n, "minecraft:");
    for (const char *p = in; *p && k + 1 < n; p++) out[k++] = (char)tolower((unsigned char)*p);
    out[k < n ? k : n - 1] = 0;
}

/* an item as a brewing recipe names it: "mod:name", "mod:name@meta" (no meta: any), or "ore:name" */
typedef struct { char spec[160]; int resolved, item, meta, ore; } ItemSpec;
static void spec_set(ItemSpec *s, const char *spec);
static int spec_matches(ItemSpec *s, const ItemStack *st);

/* ================================================================== potions */
static ModPotionDef *g_potion_by_id[256];
static ModPotionDef *g_potion_list[256];
static int g_potion_count;

static int lp_known(int p) { return p >= 0 && p < 256 && g_potion_by_id[p] != NULL; }
static int lp_by_name(const char *n) {
    char c[160];
    rl_canon(n, c, sizeof c);
    for (int i = 0; i < g_potion_count; i++) if (!strcmp(g_potion_list[i]->full, c)) return g_potion_list[i]->id;
    return -1;
}
static const char *lp_key(int p) { return g_potion_by_id[p]->key; }
static int lp_color(int p) { return g_potion_by_id[p]->color; }
static int lp_bad(int p) { return g_potion_by_id[p]->bad; }
static int lp_good(int p) { return g_potion_by_id[p]->beneficial; }
static int lp_instant(int p) { return g_potion_by_id[p]->instant; }
static int lp_icon(int p) { return g_potion_by_id[p]->icon_index; }
/* Potion.isReady: the mod's own, else Potion's for a potion that is not one of vanilla's - false, or PotionHealth's
 * duration >= 1 for an instant one (the class an instant mod potion extends) */
static int lp_ready(int p, int duration, int amp) {
    const ModPotionDef *d = g_potion_by_id[p];
    if (d->has_ready) {
        int r = modlua_reg_potion_ready(d->full, duration, amp);
        if (r >= 0) return r;
    }
    return d->instant ? duration >= 1 : 0;
}
static void lp_perform(Entity *e, int p, int amp) {
    const ModPotionDef *d = g_potion_by_id[p];
    if (d->has_perform) modlua_reg_potion_perform(d->full, e, amp);
}
/* Potion.applyAttributesModifiersToEntity / removeAttributesModifiersFromEntity: each modifier the potion registered,
 * named "<getName()> <amplifier>", its amount times amplifier + 1 (getAttributeModifierAmount) */
static void lp_attributes(Entity *e, int p, int amp, int apply) {
    const ModPotionDef *d = g_potion_by_id[p];
    for (int i = 0; i < d->attr_count; i++) {
        const ModPotionAttr *a = &d->attrs[i];
        int64_t most, least;
        if (a->attr < 0 || !uuid_from_string(a->uuid, &most, &least)) continue;
        Living *lv = entity_living(e);
        if (!lv || a->attr >= ATTR_COUNT || !lv->attr[a->attr].registered) continue;   /* getAttributeInstance null */
        living_remove_modifier(e, a->attr, most, least);
        if (apply) {
            char name[200];
            snprintf(name, sizeof name, "%s %d", d->key, amp);
            living_add_modifier(e, a->attr, most, least, name, a->amount * (double)(amp + 1), a->op, 1);
        }
    }
}
/* renderHUDEffect / renderInventoryEffect: the mod's 18x18 picture where the vanilla icon goes (x + 3, y + 3 in the
 * HUD's 24x24 frame; x + 6, y + 7 in the inventory's panel), with the HUD's fading alpha */
static void lp_draw(int p, int duration, int amp, int ambient, int x, int y, float alpha, int inventory) {
    const ModPotionDef *d = g_potion_by_id[p];
    (void)duration; (void)amp; (void)ambient;
    if (!d->icon[0]) return;
    tex_bind(d->icon);
    glColor4f(1.0f, 1.0f, 1.0f, alpha);
    float size = (float)(d->icon_size > 0 ? d->icon_size : 256);
    gui_draw_tex_scaled(inventory ? x + 6 : x + 3, inventory ? y + 7 : y + 3, (float)d->icon_u, (float)d->icon_v, 18, 18,
                        18, 18, size, size);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}
/* Potion.affectEntity: the mod's own, else Potion's for a potion that is not instant_health or instant_damage -
 * performEffect */
static void lp_affect(Entity *source, Entity *indirect, Entity *target, int p, int amp, double health) {
    const ModPotionDef *d = g_potion_by_id[p];
    if (d->has_affect) modlua_reg_potion_affect(d->full, source, indirect, target, amp, health);
    else if (d->has_perform) modlua_reg_potion_perform(d->full, target, amp);
}

static const char *lp_name(int p) { return g_potion_by_id[p]->full; }
static const ModPotionHooks LUA_POTION_HOOKS = {
    lp_known, lp_by_name, lp_key, lp_color, lp_bad, lp_good, lp_instant, lp_icon, lp_ready, lp_perform, lp_attributes,
    lp_draw, lp_affect, lp_name,
};

int mods_reg_potion(ModPotionDef *d, const char **err) {
    if (!good_name(d->name)) { *err = "a potion needs a name of lower-case letters, digits and underscores"; return 0; }
    make_full(d->full, sizeof d->full, d->mod, d->name);
    for (int i = 0; i < g_potion_count; i++)
        if (!strcmp(g_potion_list[i]->full, d->full)) { *err = "that potion is registered already"; return 0; }
    /* ForgeRegistry.add: the lowest id free - 0, which vanilla leaves empty, then past MobEffects' 27 */
    int id = -1;
    for (int i = 0; i < 256 && id < 0; i++) if ((i == 0 || i >= EFF_COUNT) && !g_potion_by_id[i]) id = i;
    if (id < 0) { *err = "no potion id left (Forge's potion registry ends at 255: SPacketEntityEffect sends a byte)"; return 0; }
    d->id = id;
    if (!d->key[0]) snprintf(d->key, sizeof d->key, "effect.%s.%s", d->mod, d->name);
    ModPotionDef *c = xmalloc(sizeof *c);
    *c = *d;
    g_potion_by_id[id] = c;
    g_potion_list[g_potion_count++] = c;
    potion_add_mod_hooks(&LUA_POTION_HOOKS);
    return 1;
}
int mods_reg_potion_count(void) { return g_potion_count; }
const ModPotionDef *mods_reg_potion_at(int i) { return i >= 0 && i < g_potion_count ? g_potion_list[i] : NULL; }
const ModPotionDef *mods_reg_potion_by_id(int id) { return id >= 0 && id < 256 ? g_potion_by_id[id] : NULL; }
/* PotionEffect.isCurativeItem: a Lua potion's own list (by item, any metadata unless one was given), else Forge's
 * default of the milk bucket alone; 1 for every other potion (vanilla's and a Forge mod's: milk) */
int mods_reg_potion_cured_by(int potion, const ItemStack *st) {
    const ModPotionDef *d = mods_reg_potion_by_id(potion);
    if (!d || !d->curative_set) return !stack_empty(st) && st->id == 335;
    for (int i = 0; i < d->curative_count; i++) {
        ItemSpec sp;
        spec_set(&sp, d->curative[i]);
        if (spec_matches(&sp, st)) return 1;
    }
    return 0;
}

const ModPotionDef *mods_reg_potion_by_name(const char *full) {
    int id = full ? lp_by_name(full) : -1;
    return id >= 0 ? g_potion_by_id[id] : NULL;
}

/* ================================================================== potion types */
#define VANILLA_POTION_TYPES 37     /* PotionType.registerPotionTypes: empty 0 .. luck 36 */
static ModPotionTypeDef **g_ptypes;
static int g_ptype_count;

int mods_reg_potion_type(ModPotionTypeDef *d, const char **err) {
    if (!good_name(d->name)) { *err = "a potion type needs a name of lower-case letters, digits and underscores"; return 0; }
    make_full(d->full, sizeof d->full, d->mod, d->name);
    for (int i = 0; i < g_ptype_count; i++)
        if (!strcmp(g_ptypes[i]->full, d->full)) { *err = "that potion type is registered already"; return 0; }
    for (int i = 0; i < d->effect_count; i++)
        if (!potion_is_valid(d->effects[i].potion)) { *err = "a potion type names an effect nobody registered"; return 0; }
    if (!d->base[0]) snprintf(d->base, sizeof d->base, "%s", d->name);
    d->id = VANILLA_POTION_TYPES + g_ptype_count;
    g_ptypes = xrealloc(g_ptypes, sizeof *g_ptypes * (size_t)(g_ptype_count + 1));
    g_ptypes[g_ptype_count] = xmalloc(sizeof *d);
    *g_ptypes[g_ptype_count++] = *d;
    return 1;
}
int mods_reg_potion_type_count(void) { return g_ptype_count; }
const ModPotionTypeDef *mods_reg_potion_type_at(int i) { return i >= 0 && i < g_ptype_count ? g_ptypes[i] : NULL; }
const ModPotionTypeDef *mods_reg_potion_type_by_name(const char *full) {
    char c[160];
    if (!full || !g_ptype_count) return NULL;
    rl_canon(full, c, sizeof c);
    for (int i = 0; i < g_ptype_count; i++) if (!strcmp(g_ptypes[i]->full, c)) return g_ptypes[i];
    return NULL;
}

/* ================================================================== brewing */
typedef struct {
    int kind;
    ItemSpec in, ingredient;
    char in_type[128], out_type[128];
    ItemSpec out_item;              /* a container mix's item, a recipe's output item */
    int out_count, out_meta;        /* a recipe's output stack, made when the items exist */
    char out_potion[128];
} BrewEntry;
enum { BREW_TYPE_MIX, BREW_CONTAINER_MIX, BREW_RECIPE };
static BrewEntry *g_brews;
static int g_brew_count;

static void spec_set(ItemSpec *s, const char *spec) {
    memset(s, 0, sizeof *s);
    snprintf(s->spec, sizeof s->spec, "%s", spec ? spec : "");
}
/* resolved when first used, by which time every item exists */
static void spec_resolve(ItemSpec *s) {
    if (s->resolved) return;
    s->resolved = 1;
    s->item = -1;
    s->meta = -1;
    if (!strncmp(s->spec, "ore:", 4)) { s->ore = 1; return; }
    char name[160];
    snprintf(name, sizeof name, "%s", s->spec);
    char *at = strchr(name, '@');
    if (at) { *at = 0; s->meta = atoi(at + 1); }
    const Item *it = item_by_name(name);
    if (!it) { log_warn("mods: brewing names \"%s\", which is no item", s->spec); return; }
    s->item = it->id;
}
/* OreDictionary.itemMatches(target, input, false): the item, and the meta unless the target's is the wildcard; an ore
 * name is BrewingOreRecipe's list of every item under it */
static int spec_matches(ItemSpec *s, const ItemStack *st) {
    if (stack_empty(st)) return 0;
    spec_resolve(s);
    if (s->ore) {
        const Item *it = item_by_id(st->id);
        const char *names[32];
        if (!it || !it->name) return 0;
        char full[160], with[176];
        if (strchr(it->name, ':')) snprintf(full, sizeof full, "%s", it->name);
        else snprintf(full, sizeof full, "minecraft:%s", it->name);
        snprintf(with, sizeof with, "%s@%d", full, st->damage);
        int n = oredict_names_of(full, names, 32);
        for (int i = 0; i < n; i++) if (!strcmp(names[i], s->spec + 4)) return 1;
        n = oredict_names_of(with, names, 32);
        for (int i = 0; i < n; i++) if (!strcmp(names[i], s->spec + 4)) return 1;
        return 0;
    }
    return s->item > 0 && st->id == s->item && (s->meta < 0 || st->damage == s->meta);
}

static BrewEntry *brew_new(int kind) {
    g_brews = xrealloc(g_brews, sizeof *g_brews * (size_t)(g_brew_count + 1));
    BrewEntry *b = &g_brews[g_brew_count++];
    memset(b, 0, sizeof *b);
    b->kind = kind;
    return b;
}

/* a potion type's name as the brewing table compares it: vanilla's bare ("awkward"), a mod's "mod:name" */
static int type_known(const char *full, char *out, size_t n) {
    char c[160];
    rl_canon(full, c, sizeof c);
    if (!strncmp(c, "minecraft:", 10)) {
        PotionSpec sp[2];
        static const char *const PLAIN[] = {"empty", "water", "mundane", "thick", "awkward"};
        int ok = potion_type_effects(c, sp, 2) > 0;
        for (int i = 0; i < 5 && !ok; i++) ok = !strcmp(c + 10, PLAIN[i]);
        if (!ok) return 0;
        snprintf(out, n, "%s", c + 10);
        return 1;
    }
    if (!mods_reg_potion_type_by_name(c)) return 0;
    snprintf(out, n, "%s", c);
    return 1;
}

int mods_reg_brew_mix(const char *in_type, const char *ingredient, const char *out_type, const char **err) {
    char a[128], b[128];
    if (!type_known(in_type, a, sizeof a) || !type_known(out_type, b, sizeof b)) {
        *err = "PotionHelper.addMix names a potion type nobody registered (register it first)";
        return 0;
    }
    if (!ingredient || !ingredient[0]) { *err = "a mix needs an ingredient"; return 0; }
    BrewEntry *e = brew_new(BREW_TYPE_MIX);
    snprintf(e->in_type, sizeof e->in_type, "%s", a);
    snprintf(e->out_type, sizeof e->out_type, "%s", b);
    spec_set(&e->ingredient, ingredient);
    return 1;
}

int mods_reg_brew_container(const char *in_item, const char *ingredient, const char *out_item, const char **err) {
    if (!in_item || !in_item[0] || !out_item || !out_item[0] || !ingredient || !ingredient[0]) {
        *err = "a container recipe needs an input item, an ingredient and an output item";
        return 0;
    }
    BrewEntry *e = brew_new(BREW_CONTAINER_MIX);
    spec_set(&e->in, in_item);
    spec_set(&e->ingredient, ingredient);
    spec_set(&e->out_item, out_item);
    return 1;
}

int mods_reg_brew_recipe(const char *input, const char *ingredient, const char *output, int count, int meta,
                         const char *potion, const char **err) {
    if (!input || !input[0] || !ingredient || !ingredient[0] || !output || !output[0] || count < 1) {
        *err = "a brewing recipe needs an input, an ingredient and an output";
        return 0;
    }
    BrewEntry *e = brew_new(BREW_RECIPE);
    spec_set(&e->in, input);
    spec_set(&e->ingredient, ingredient);
    spec_set(&e->out_item, output);
    e->out_count = count;
    e->out_meta = meta;
    if (potion && potion[0]) rl_canon(potion, e->out_potion, sizeof e->out_potion);
    return 1;
}

int mods_reg_brew_any(void) { return g_brew_count > 0; }

int mods_reg_brew_is_reagent(const ItemStack *s) {
    for (int i = 0; i < g_brew_count; i++) if (spec_matches(&g_brews[i].ingredient, s)) return 1;
    return 0;
}

/* BrewingRecipe.isInput of the mods' recipes (VanillaBrewingRecipe's - the potions and the glass bottle - is the
 * engine's) */
int mods_reg_brew_is_input(const ItemStack *s) {
    for (int i = 0; i < g_brew_count; i++) if (g_brews[i].kind == BREW_RECIPE && spec_matches(&g_brews[i].in, s)) return 1;
    return 0;
}

/* PotionUtils.getPotionFromItem's name as type_known spells it */
static void stack_type(const ItemStack *s, char *out, size_t n) {
    const char *t = s->tag ? nbt_string(s->tag, "Potion", NULL) : NULL;
    if (!t || !type_known(t, out, n)) snprintf(out, n, "empty");
}

/* PotionUtils.addPotionToItemStack on a fresh stack of item */
static ItemStack with_type(int item, const char *type) {
    ItemStack s = stack_make(item, 1, 0);
    if (strcmp(type, "empty")) {
        char full[160];
        if (strchr(type, ':')) snprintf(full, sizeof full, "%s", type);
        else snprintf(full, sizeof full, "minecraft:%s", type);
        s.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(s.tag, "Potion", full);
    }
    return s;
}

/* PotionHelper.doReaction's half for the mixes the mods added to its two lists, after vanilla's own of each list:
 * POTION_ITEM_CONVERSIONS first (the type kept), then POTION_TYPE_CONVERSIONS (the item kept). The caller has
 * tried vanilla's container mixes before the mods' container mixes, and vanilla's type mixes before the mods' -
 * which is why there are two calls: which 0 the container mixes, 1 the type mixes. */
static int mix_output(const ItemStack *potion, const ItemStack *ingredient, ItemStack *out, int which) {
    char type[160];
    stack_type(potion, type, sizeof type);
    for (int i = 0; i < g_brew_count; i++) {
        BrewEntry *e = &g_brews[i];
        if (which == 0 && e->kind == BREW_CONTAINER_MIX && spec_matches(&e->in, potion) && spec_matches(&e->ingredient, ingredient)) {
            spec_resolve(&e->out_item);
            if (e->out_item.item <= 0) continue;
            *out = with_type(e->out_item.item, type);
            return 1;
        }
        if (which == 1 && e->kind == BREW_TYPE_MIX && !strcmp(e->in_type, type) && spec_matches(&e->ingredient, ingredient)) {
            *out = with_type(potion->id, e->out_type);
            return 1;
        }
    }
    return 0;
}

int mods_reg_brew_container_output(const ItemStack *potion, const ItemStack *ingredient, ItemStack *out) {
    return g_brew_count && !stack_empty(potion) && mix_output(potion, ingredient, out, 0);
}
int mods_reg_brew_type_output(const ItemStack *potion, const ItemStack *ingredient, ItemStack *out) {
    return g_brew_count && !stack_empty(potion) && mix_output(potion, ingredient, out, 1);
}

/* BrewingRecipe.getOutput of each recipe a mod added, in order: the first whose input and ingredient match */
int mods_reg_brew_recipe_output(const ItemStack *input, const ItemStack *ingredient, ItemStack *out) {
    for (int i = 0; i < g_brew_count; i++) {
        BrewEntry *e = &g_brews[i];
        if (e->kind != BREW_RECIPE || !spec_matches(&e->in, input) || !spec_matches(&e->ingredient, ingredient)) continue;
        spec_resolve(&e->out_item);
        if (e->out_item.item <= 0) continue;
        *out = stack_make(e->out_item.item, e->out_count, e->out_item.meta >= 0 ? e->out_item.meta : e->out_meta);
        if (e->out_potion[0]) { out->tag = nbt_new(TAG_COMPOUND, "tag"); nbt_set_string(out->tag, "Potion", e->out_potion); }
        return 1;
    }
    return 0;
}

/* ================================================================== enchantments */
static ModEnchDef **g_enchs;
static int g_ench_count;

int mods_reg_ench(ModEnchDef *d, const char **err) {
    if (!good_name(d->name)) { *err = "an enchantment needs a name of lower-case letters, digits and underscores"; return 0; }
    make_full(d->full, sizeof d->full, d->mod, d->name);
    for (int i = 0; i < g_ench_count; i++)
        if (!strcmp(g_enchs[i]->full, d->full)) { *err = "that enchantment is registered already"; return 0; }
    if (d->max_level < d->min_level || d->min_level < 1) { *err = "an enchantment's levels run from min_level (1 up) to max_level"; return 0; }
    /* the lowest free id, as Forge's registry gives it (vanilla leaves 11..15 free first) */
    int id = -1;
    for (int i = 0; i < 32767 && id < 0; i++) {
        if (ench_vanilla_exists(i)) continue;
        int taken = 0;
        for (int k = 0; k < g_ench_count && !taken; k++) taken = g_enchs[k]->id == i;
        if (!taken) id = i;
    }
    d->id = id;
    if (!d->key[0]) snprintf(d->key, sizeof d->key, "enchantment.%s.%s", d->mod, d->name);
    g_enchs = xrealloc(g_enchs, sizeof *g_enchs * (size_t)(g_ench_count + 1));
    g_enchs[g_ench_count] = xmalloc(sizeof *d);
    *g_enchs[g_ench_count++] = *d;
    ench_count();   /* Enchantment.REGISTRY's order made again here, while the mods load, not on a later thread */
    return 1;
}
/* r4: a Forge mod's, at the id Forge's registry gave it (the Lua mods' were reserved there first, so it is free) */
static const ModEnchJavaHooks *g_ench_java;
int mods_reg_ench_java(ModEnchDef *d, const ModEnchJavaHooks *h, const char **err) {
    if (d->id < 0 || ench_vanilla_exists(d->id) || mods_reg_ench_by_id(d->id)) { *err = "that enchantment id is taken"; return 0; }
    for (int i = 0; i < g_ench_count; i++)
        if (!strcmp(g_enchs[i]->full, d->full)) { *err = "that enchantment is registered already"; return 0; }
    d->java = 1;
    g_ench_java = h;
    g_enchs = xrealloc(g_enchs, sizeof *g_enchs * (size_t)(g_ench_count + 1));
    g_enchs[g_ench_count] = xmalloc(sizeof *d);
    *g_enchs[g_ench_count++] = *d;
    ench_count();
    return 1;
}
#define EJ(d) ((d)->java && g_ench_java)

int mods_reg_ench_count(void) { return g_ench_count; }
const ModEnchDef *mods_reg_ench_at(int i) { return i >= 0 && i < g_ench_count ? g_enchs[i] : NULL; }
const ModEnchDef *mods_reg_ench_by_id(int id) {
    for (int i = 0; i < g_ench_count; i++) if (g_enchs[i]->id == id) return g_enchs[i];
    return NULL;
}
const ModEnchDef *mods_reg_ench_by_name(const char *full) {
    char c[160];
    if (!full || !g_ench_count) return NULL;
    rl_canon(full, c, sizeof c);
    for (int i = 0; i < g_ench_count; i++) if (!strcmp(g_enchs[i]->full, c)) return g_enchs[i];
    return NULL;
}

/* Enchantment.getMinEnchantability: the mod's own, its numbers, or Enchantment's 1 + level * 10 */
int mods_reg_ench_min_ench(const ModEnchDef *d, int level) {
    if (EJ(d)) return g_ench_java->enchantability(d->id, level, 0);
    int v = d->min_per_level || d->min_base ? d->min_base + (level - 1) * d->min_per_level : 1 + level * 10;
    return d->has_min ? modlua_reg_ench_level_fn(d->full, "min_enchantability", level, v) : v;
}
/* getMaxEnchantability: Enchantment's getMinEnchantability(level) + 5 */
int mods_reg_ench_max_ench(const ModEnchDef *d, int level) {
    if (EJ(d)) return g_ench_java->enchantability(d->id, level, 1);
    int v = d->max_set ? d->max_base + (level - 1) * d->max_per_level : mods_reg_ench_min_ench(d, level) + 5;
    return d->has_max ? modlua_reg_ench_level_fn(d->full, "max_enchantability", level, v) : v;
}
int mods_reg_ench_type_can(const ModEnchDef *d, int item_id) {
    if (d->type == MOD_ENCH_CUSTOM_TYPE) {
        const Item *it = item_by_id(item_id);
        char full[160];
        if (!it || (!d->has_type_fn && !EJ(d))) return 0;
        if (strchr(it->name, ':')) snprintf(full, sizeof full, "%s", it->name);
        else snprintf(full, sizeof full, "minecraft:%s", it->name);
        if (EJ(d)) return g_ench_java->type_can(d->id, full);
        return modlua_reg_ench_item_fn(d->full, full, 0);
    }
    return ench_type_class_can(d->type, item_id);
}
/* Enchantment.canApply: Forge's is canApplyAtEnchantingTable, whose own default is type.canEnchantItem */
int mods_reg_ench_can_apply(const ModEnchDef *d, const ItemStack *st) {
    if (stack_empty(st)) return 0;
    if (EJ(d)) return g_ench_java->can_apply(d->id, st, 0);
    int v = mods_reg_ench_can_apply_table(d, st);
    return d->has_can_apply ? modlua_reg_ench_stack_fn(d->full, "can_apply", st, v) : v;
}
/* canApplyAtEnchantingTable(stack): stack.getItem().canApplyAtEnchantingTable(stack, this), whose default is
 * type.canEnchantItem(item) */
int mods_reg_ench_can_apply_table(const ModEnchDef *d, const ItemStack *st) {
    if (stack_empty(st)) return 0;
    if (EJ(d)) return g_ench_java->can_apply(d->id, st, 1);
    int v = mods_reg_ench_type_can(d, st->id);
    return d->has_can_apply_table ? modlua_reg_ench_stack_fn(d->full, "can_apply_at_table", st, v) : v;
}
/* canApplyTogether(other): Enchantment's this != other, less the ones the mod named, or the mod's own */
int mods_reg_ench_apply_together(const ModEnchDef *d, int other) {
    if (other == d->id) return 0;
    if (EJ(d)) return g_ench_java->together(d->id, other);
    const char *on = ench_registry_name(other);
    char full[160];
    if (!on) return 1;
    if (strchr(on, ':')) snprintf(full, sizeof full, "%s", on);
    else snprintf(full, sizeof full, "minecraft:%s", on);
    int v = 1;
    for (int i = 0; i < d->incompatible_count && v; i++) v = strcmp(d->incompatible[i], full) != 0;
    return d->has_compatible ? modlua_reg_ench_other_fn(d->full, full, v) : v;
}
float mods_reg_ench_damage_bonus(const ModEnchDef *d, int level, int attr) {
    if (EJ(d)) return g_ench_java->damage(d->id, level, attr);
    return d->has_damage_bonus ? modlua_reg_ench_damage_fn(d->full, level, attr, 0.0f) : 0.0f;
}
int mods_reg_ench_protection(const ModEnchDef *d, int level, const DamageSource *s) {
    if (EJ(d)) return g_ench_java->protection(d->id, level, s);
    return d->has_protection ? modlua_reg_ench_protection_fn(d->full, level, s, 0) : 0;
}
void mods_reg_ench_on_damaged(const ModEnchDef *d, Entity *user, Entity *target, int level) {
    if (EJ(d)) { g_ench_java->effect(d->id, 0, user, target, level); return; }
    if (d->has_on_damaged) modlua_reg_ench_effect_fn(d->full, "on_entity_damaged", user, target, level);
}
void mods_reg_ench_on_user_hurt(const ModEnchDef *d, Entity *user, Entity *attacker, int level) {
    if (EJ(d)) { g_ench_java->effect(d->id, 1, user, attacker, level); return; }
    if (d->has_on_user_hurt) modlua_reg_ench_effect_fn(d->full, "on_user_hurt", user, attacker, level);
}

/* ================================================================== sound events */
static char **g_sounds;
static int g_sound_count;
static int g_vanilla_sounds = -1;      /* SoundEvent.REGISTRY's size: the mods' ids come after */

const char *net_sound_name(int id);    /* net_client.c: vanilla's SoundEvent ids */

static int vanilla_sound_count(void) {
    if (g_vanilla_sounds < 0) { int n = 0; while (net_sound_name(n)) n++; g_vanilla_sounds = n; }
    return g_vanilla_sounds;
}

int mods_reg_sound(const char *full, const char **err) {
    char c[160];
    rl_canon(full, c, sizeof c);
    if (!strncmp(c, "minecraft:", 10)) { *err = "a mod's sound event is in its own namespace"; return -1; }
    if (!good_name(strchr(c, ':') + 1)) { *err = "a sound event's name is lower-case letters, digits, dots and underscores"; return -1; }
    for (int i = 0; i < g_sound_count; i++) if (!strcmp(g_sounds[i], c)) return vanilla_sound_count() + i;
    g_sounds = xrealloc(g_sounds, sizeof *g_sounds * (size_t)(g_sound_count + 1));
    g_sounds[g_sound_count++] = xstrdup(c);
    return vanilla_sound_count() + g_sound_count - 1;
}
int mods_reg_sound_count(void) { return g_sound_count; }
const char *mods_reg_sound_at(int i) { return i >= 0 && i < g_sound_count ? g_sounds[i] : NULL; }
int mods_reg_sound_id(const char *full) {
    char c[160];
    if (!full || !g_sound_count) return -1;
    rl_canon(full, c, sizeof c);
    for (int i = 0; i < g_sound_count; i++) if (!strcmp(g_sounds[i], c)) return vanilla_sound_count() + i;
    return -1;
}

/* ================================================================== villager professions and trades */
static ModProfessionDef **g_profs;
static int g_prof_count;
static ModTradeDef *g_trades;
static int g_trade_count;
static const VillagerModHooks *g_forge_villagers;

static const char *const VANILLA_PROFS[6] = {"minecraft:farmer", "minecraft:librarian", "minecraft:priest",
                                             "minecraft:smith", "minecraft:butcher", "minecraft:nitwit"};

static const ModProfessionDef *lua_prof(int id) {
    for (int i = 0; i < g_prof_count; i++) if (g_profs[i]->id == id) return g_profs[i];
    return NULL;
}

static int vd_profession_count(void) {
    int n = 6 + g_prof_count, f = g_forge_villagers ? g_forge_villagers->profession_count() : 6;
    return f > n ? f : n;
}
static int vd_career_count(int p) {
    const ModProfessionDef *d = lua_prof(p);
    if (d) return d->career_count;
    return g_forge_villagers ? g_forge_villagers->career_count(p) : 0;
}
static const char *vd_career_name(int p, int career) {
    const ModProfessionDef *d = lua_prof(p);
    if (d) {
        if (d->career_count <= 0) return NULL;
        /* VillagerProfession.getCareer: an id past the last is the first */
        if (career < 1 || career > d->career_count) career = 1;
        return d->careers[career - 1];
    }
    return g_forge_villagers && g_forge_villagers->career_name ? g_forge_villagers->career_name(p, career) : NULL;
}
static const char *vd_skin(int p) {
    const ModProfessionDef *d = lua_prof(p);
    if (d) return d->skin[0] ? d->skin : NULL;
    return g_forge_villagers && g_forge_villagers->skin ? g_forge_villagers->skin(p) : NULL;
}
static const char *vd_zombie_skin(int p) {
    const ModProfessionDef *d = lua_prof(p);
    if (d) return d->zombie_skin[0] ? d->zombie_skin : NULL;
    return g_forge_villagers && g_forge_villagers->zombie_skin ? g_forge_villagers->zombie_skin(p) : NULL;
}
static const char *vd_profession_name(int p) {
    const ModProfessionDef *d = lua_prof(p);
    if (d) return d->full;
    if (g_forge_villagers) return g_forge_villagers->profession_name(p);
    return p >= 0 && p < 6 ? VANILLA_PROFS[p] : NULL;
}
static int vd_profession_id(const char *name) {
    char c[160];
    rl_canon(name, c, sizeof c);
    for (int i = 0; i < g_prof_count; i++) if (!strcmp(g_profs[i]->full, c)) return g_profs[i]->id;
    if (g_forge_villagers) return g_forge_villagers->profession_id(name);
    for (int i = 0; i < 6; i++) if (!strcmp(VANILLA_PROFS[i], c)) return i;
    return -1;
}

/* EntityVillager.PriceInfo.getPrice */
static int price_of(JRandom *r, int first, int second) {
    return first >= second ? first : first + jr_next_int_n(r, second - first + 1);
}

/* "mod:name", "mod:name@meta" or "mod:name@meta#count" as a stack (count 1 unless given), empty when unknown */
static ItemStack spec_stack(const char *spec) {
    char name[160];
    int meta = 0, count = 1;
    snprintf(name, sizeof name, "%s", spec ? spec : "");
    char *hash = strchr(name, '#');
    if (hash) { *hash = 0; count = atoi(hash + 1); }
    char *at = strchr(name, '@');
    if (at) { *at = 0; meta = atoi(at + 1); }
    const Item *it = name[0] ? item_by_name(name) : NULL;
    return it ? stack_make(it->id, count > 0 ? count : 1, meta) : stack_make(0, 0, 0);
}

/* one ITradeList.addMerchantRecipe of a trade a mod added, drawing from the villager's Random as vanilla's classes
 * of that name draw */
static void run_trade(const ModTradeDef *t, Entity *e) {
    JRandom *r = &e->rand;
    int emerald = item_by_name("emerald") ? item_by_name("emerald")->id : 388;
    ItemStack a, b, c;
    switch (t->kind) {
    case MOD_TRADE_FN:
        modlua_reg_trade_fn(t->handle, e, r);
        return;
    case MOD_TRADE_EMERALD_FOR_ITEMS: {          /* EntityVillager.EmeraldForItems */
        int n = price_of(r, t->p1, t->p2);
        a = spec_stack(t->item);
        if (stack_empty(&a)) return;
        a.count = n;
        villager_add_trade(e, a, stack_make(0, 0, 0), stack_make(emerald, 1, 0), 0, 7, 1);
        return;
    }
    case MOD_TRADE_ITEM_FOR_EMERALDS: {          /* ListItemForEmeralds: a negative price is items per emerald */
        int n = price_of(r, t->p1, t->p2);
        c = spec_stack(t->item);
        if (stack_empty(&c)) return;
        if (n < 0) { a = stack_make(emerald, 1, 0); c.count = -n; }
        else { a = stack_make(emerald, n, 0); c.count = 1; }
        villager_add_trade(e, a, stack_make(0, 0, 0), c, 0, 7, 1);
        return;
    }
    case MOD_TRADE_ITEM_AND_EMERALD: {           /* ItemAndEmeraldToItem */
        int i = price_of(r, t->p1, t->p2), j = price_of(r, t->q1, t->q2);
        a = spec_stack(t->item);
        c = spec_stack(t->item2);
        if (stack_empty(&a) || stack_empty(&c)) { stack_free(&a); stack_free(&c); return; }
        a.count = i;
        c.count = j;
        villager_add_trade(e, a, stack_make(emerald, 1, 0), c, 0, 7, 1);
        return;
    }
    case MOD_TRADE_ENCHANTED_ITEM: {             /* ListEnchantedItemForEmeralds */
        int n = price_of(r, t->p1, t->p2);
        b = spec_stack(t->item);
        if (stack_empty(&b)) return;
        b.count = 1;
        c = ench_add_random(r, b, 5 + jr_next_int_n(r, 15), 0);
        villager_add_trade(e, stack_make(emerald, n, 0), stack_make(0, 0, 0), c, 0, 7, 1);
        return;
    }
    case MOD_TRADE_ENCHANTED_BOOK: {             /* ListEnchantedBookForEmeralds */
        int k = jr_next_int_n(r, ench_count());
        int eid = ench_id_at(k);
        int lvl = mh_get_int(r, ench_min_level(eid), ench_max_level(eid));
        const Item *book = item_by_name("enchanted_book"), *plain = item_by_name("book");
        ItemStack s = stack_make(book ? book->id : 403, 1, 0);
        ench_add_to_book(&s, eid, lvl);
        int n = 2 + jr_next_int_n(r, 5 + lvl * 10) + 3 * lvl;
        if (ench_is_treasure(eid)) n *= 2;
        if (n > 64) n = 64;
        villager_add_trade(e, stack_make(plain ? plain->id : 340, 1, 0), stack_make(emerald, n, 0), s, 0, 7, 1);
        return;
    }
    case MOD_TRADE_FIXED:                        /* a MerchantRecipe as it stands */
        a = spec_stack(t->buy1);
        b = spec_stack(t->buy2);
        c = spec_stack(t->sell);
        if (stack_empty(&a) || stack_empty(&c)) { stack_free(&a); stack_free(&b); stack_free(&c); return; }
        villager_add_trade(e, a, b, c, 0, t->max_uses > 0 ? t->max_uses : 7, 1);
        return;
    default: return;
    }
}

/* the trades mods added to (profession, career, level) through VillagerCareer.addTrade, in the order they were */
static void lua_trades(Entity *e, int p, int career, int level) {
    const char *pn = vd_profession_name(p), *cn = villager_career_name(p, career);
    char pc[160];
    if (!pn || !cn) return;
    rl_canon(pn, pc, sizeof pc);
    for (int i = 0; i < g_trade_count; i++) {
        const ModTradeDef *t = &g_trades[i];
        if (t->level == level && !strcmp(t->profession, pc) && !strcmp(t->career, cn)) run_trade(t, e);
    }
}

static void vd_trades(Entity *e, int p, int career, int level) {
    /* Forge's career lists: what the Lua mods added (they register first), then the Forge mods' */
    lua_trades(e, p, career, level);
    if (g_forge_villagers && !lua_prof(p)) g_forge_villagers->trades(e, p, career, level);
}

static const VillagerModHooks VILLAGER_DISPATCH = {
    .profession_count = vd_profession_count, .career_count = vd_career_count, .trades = vd_trades,
    .career_name = vd_career_name, .skin = vd_skin, .zombie_skin = vd_zombie_skin,
    .profession_name = vd_profession_name, .profession_id = vd_profession_id,
};

static void villager_hooks_install(void) {
    g_villager_mod_hooks = g_prof_count || g_trade_count ? &VILLAGER_DISPATCH : g_forge_villagers;
}

void villager_set_forge_hooks(const VillagerModHooks *h) {
    g_forge_villagers = h;
    villager_hooks_install();
}

int mods_reg_profession(ModProfessionDef *d, const char **err) {
    if (!good_name(d->name)) { *err = "a profession needs a name of lower-case letters, digits and underscores"; return 0; }
    make_full(d->full, sizeof d->full, d->mod, d->name);
    for (int i = 0; i < 6; i++) if (!strcmp(VANILLA_PROFS[i], d->full)) { *err = "that is vanilla's profession"; return 0; }
    for (int i = 0; i < g_prof_count; i++)
        if (!strcmp(g_profs[i]->full, d->full)) { *err = "that profession is registered already"; return 0; }
    if (d->career_count < 1) { *err = "a profession has at least one career"; return 0; }
    d->id = 6 + g_prof_count;
    g_profs = xrealloc(g_profs, sizeof *g_profs * (size_t)(g_prof_count + 1));
    g_profs[g_prof_count] = xmalloc(sizeof *d);
    *g_profs[g_prof_count++] = *d;
    villager_hooks_install();
    return 1;
}
int mods_reg_profession_count(void) { return g_prof_count; }
const ModProfessionDef *mods_reg_profession_at(int i) { return i >= 0 && i < g_prof_count ? g_profs[i] : NULL; }

int mods_reg_trade(const ModTradeDef *t, const char **err) {
    if (t->level < 1) { *err = "a trade's career level is 1 or more"; return 0; }
    if (!t->career[0] || !t->profession[0]) { *err = "a trade names its profession and career"; return 0; }
    g_trades = xrealloc(g_trades, sizeof *g_trades * (size_t)(g_trade_count + 1));
    g_trades[g_trade_count] = *t;
    rl_canon(t->profession, g_trades[g_trade_count].profession, sizeof g_trades[g_trade_count].profession);
    g_trade_count++;
    villager_hooks_install();
    return 1;
}

/* ================================================================== biomes */
static ModBiomeDef **g_biomes;
static int g_biome_count;
static short g_spawn_base[256];       /* a Lua biome's vanilla spawn-list biome, 0 = none (stored + 1) */

int mods_reg_biome_id(const char *name) {
    char c[160];
    if (!name || !*name) return -1;
    rl_canon(name, c, sizeof c);
    for (int i = 0; i < g_biome_count; i++) if (!strcmp(g_biomes[i]->full, c)) return g_biomes[i]->id;
    gen_biomes_init();
    for (int i = 0; i < 256; i++)
        if (gen_biomes[i].valid && !gen_biomes[i].lua && !strncmp(c, "minecraft:", 10) && !strcmp(gen_biomes[i].reg_name, c + 10)) return i;
    return gen_biome_mod_by_registry_name(c);    /* a Forge mod's */
}

static int biome_id_free(int id) { return !gen_biomes[id].valid && !gen_biome_is_mod(id); }

int mods_reg_biome(ModBiomeDef *d, const char **err) {
    if (!good_name(d->name)) { *err = "a biome needs a name of lower-case letters, digits and underscores"; return 0; }
    make_full(d->full, sizeof d->full, d->mod, d->name);
    for (int i = 0; i < g_biome_count; i++)
        if (!strcmp(g_biomes[i]->full, d->full)) { *err = "that biome is registered already"; return 0; }
    gen_biomes_init();
    /* ForgeRegistry.add: the lowest id free (Biome.REGISTRY keeps vanilla's; 40 is the first free one) */
    int id = -1;
    for (int i = 0; i < 256 && id < 0; i++) if (biome_id_free(i)) id = i;
    if (id < 0) { *err = "no biome id left (Forge's biome registry ends at 255: a chunk stores biomes as bytes)"; return 0; }
    int mut = -1;
    if (d->mutation_of[0]) {
        mut = mods_reg_biome_id(d->mutation_of);
        if (mut < 0 || !biome_valid(mut)) { *err = "mutation_of names a biome nobody registered"; return 0; }
    }
    ModBiomeDef *c = xmalloc(sizeof *c);
    *c = *d;
    c->id = id;
    if (!c->display[0]) snprintf(c->display, sizeof c->display, "%s", c->name);
    int spawn = 200;
    GenBiome *b = gen_biome_add(id, c->full, c->display, c->base, &spawn);
    if (!b) {
        free(c);
        *err = "unknown base (plains, desert, forest, birch_forest, roofed_forest, flower_forest, taiga, mega_taiga, "
               "swamp, river, ocean, hills, snow, ice_spikes, mushroom_island, beach, stone_beach, jungle, jungle_edge, "
               "savanna, mesa, hell, end, void, or none)";
        return 0;
    }
    /* BiomeProperties */
    b->base_height = c->base_height;
    b->height_variation = c->height_variation;
    b->temperature = c->temperature;
    b->rainfall = c->rainfall;
    b->water_color = c->water_color;
    b->snow = (uint8_t)(c->snow != 0);
    b->rain = (uint8_t)(c->rain != 0);
    b->grass_color = c->grass_color;
    b->foliage_color = c->foliage_color;
    b->sky_color = c->sky_color;
    if (c->top_block) b->top_block = c->top_block;
    if (c->filler_block) b->filler_block = c->filler_block;
    /* BiomeDecorator: what the mod set, over its class's */
    if (c->trees >= 0 || c->trees == -999) b->trees = c->trees;
    if (c->flowers >= 0) b->flowers = c->flowers;
    if (c->grass >= 0) b->grass = c->grass;
    if (c->dead_bush >= 0) b->dead_bush = c->dead_bush;
    if (c->mushrooms >= 0) b->mushrooms = c->mushrooms;
    if (c->reeds >= 0) b->reeds = c->reeds;
    if (c->cacti >= 0) b->cacti = c->cacti;
    if (c->gravel >= 0) b->gravel_patches = c->gravel;
    if (c->sand >= 0) b->sand_patches = c->sand;
    if (c->clay >= 0) b->clay = c->clay;
    if (c->big_mushrooms >= 0) b->big_mushrooms = c->big_mushrooms;
    if (c->waterlily >= 0) b->waterlily = c->waterlily;
    if (c->extra_tree_chance >= 0.0f) b->extra_tree_chance = c->extra_tree_chance;
    if (mut >= 0) { b->mutation_base = (int16_t)mut; gen_biome_relink(); }
    /* BiomeSavanna adds llamas only on a plateau (base height above 1.1) */
    if (spawn == 35 && c->base_height > 1.1f) spawn = 36;
    g_spawn_base[id] = (short)(spawn + 1);
    g_biomes = xrealloc(g_biomes, sizeof *g_biomes * (size_t)(g_biome_count + 1));
    g_biomes[g_biome_count++] = c;
    /* the lists the mod gave in full replace its class's for that category */
    for (int cat = 0; cat < 4; cat++) if (c->spawn_set[cat]) mods_reg_biome_remove_spawn(id, cat, NULL);
    for (int i = 0; i < c->spawn_count; i++)
        mods_reg_biome_add_spawn(id, c->spawns[i].category, c->spawns[i].entity, c->spawns[i].weight, c->spawns[i].min, c->spawns[i].max);
    if (c->types) mods_reg_biome_add_types(id, c->types);
    *d = *c;
    return 1;
}
int mods_reg_biome_count(void) { return g_biome_count; }
const ModBiomeDef *mods_reg_biome_at(int i) { return i >= 0 && i < g_biome_count ? g_biomes[i] : NULL; }
const ModBiomeDef *mods_reg_biome_by_id(int id) {
    for (int i = 0; i < g_biome_count; i++) if (g_biomes[i]->id == id) return g_biomes[i];
    return NULL;
}

/* ---- spawn lists: EntityRegistry.addSpawn / removeSpawn, and a mod biome's own lists ---- */
typedef struct { int biome, category, op; char entity[128]; int weight, min, max; } SpawnEdit;
static SpawnEdit *g_spawn_edits;
static int g_spawn_edit_count;

/* an entity name as the spawn lists hold it: vanilla's bare ("zombie"), a mod's in full */
static void spawn_name(const char *in, char *out, size_t n) {
    char c[160];
    rl_canon(in, c, sizeof c);
    snprintf(out, n, "%s", strncmp(c, "minecraft:", 10) ? c : c + 10);
}

static void spawn_edit(int biome, int cat, int op, const char *entity, int w, int mn, int mx) {
    g_spawn_edits = xrealloc(g_spawn_edits, sizeof *g_spawn_edits * (size_t)(g_spawn_edit_count + 1));
    SpawnEdit *e = &g_spawn_edits[g_spawn_edit_count++];
    memset(e, 0, sizeof *e);
    e->biome = biome; e->category = cat; e->op = op;
    if (entity) spawn_name(entity, e->entity, sizeof e->entity);
    e->weight = w; e->min = mn; e->max = mx;
}

int mods_reg_biome_add_spawn(int biome, int category, const char *entity, int weight, int min, int max) {
    if (biome < 0 || biome > 255 || category < 0 || category > 3 || !entity || !*entity) return 0;
    spawn_edit(biome, category, 0, entity, weight, min, max);
    return 1;
}
/* entity NULL: the whole list (a mod biome's category it gives in full) */
int mods_reg_biome_remove_spawn(int biome, int category, const char *entity) {
    if (biome < 0 || biome > 255 || category < 0 || category > 3) return 0;
    spawn_edit(biome, category, entity ? 1 : 2, entity, 0, 0, 0);
    return 1;
}

int mods_reg_biome_spawn_edits(int biome, int category, ModSpawnEdit *out, int max) {
    int n = 0;
    for (int i = 0; i < g_spawn_edit_count && n < max; i++) {
        const SpawnEdit *e = &g_spawn_edits[i];
        if (e->biome != biome || e->category != category) continue;
        out[n].op = e->op;
        out[n].entity = e->entity;
        out[n].weight = e->weight;
        out[n].min = e->min;
        out[n].max = e->max;
        n++;
    }
    return n;
}

int mods_reg_biome_spawn_base(int biome) { return biome >= 0 && biome < 256 && g_spawn_base[biome] ? g_spawn_base[biome] - 1 : -1; }

float mods_reg_biome_spawning_chance(int biome, float vanilla) {
    const ModBiomeDef *d = g_spawn_base[biome & 255] ? mods_reg_biome_by_id(biome) : NULL;
    return d && d->spawning_chance >= 0.0f ? d->spawning_chance : vanilla;
}

/* ---- BiomeDictionary ---- */
static const char *const TYPE_NAMES[] = {
    "HOT", "COLD", "SPARSE", "DENSE", "WET", "DRY", "SAVANNA", "CONIFEROUS", "JUNGLE", "SPOOKY", "DEAD", "LUSH",
    "NETHER", "END", "MUSHROOM", "MAGICAL", "RARE", "OCEAN", "RIVER", "WATER", "MESA", "FOREST", "PLAINS", "MOUNTAIN",
    "HILLS", "SWAMP", "SANDY", "SNOWY", "WASTELAND", "BEACH", "VOID",
};
#define N_BUILTIN_TYPES ((int)(sizeof TYPE_NAMES / sizeof TYPE_NAMES[0]))
static char g_custom_types[64 - N_BUILTIN_TYPES][32];   /* Type.getType(name) of a name nobody declared yet */
static int g_custom_type_count;
static uint64_t g_types[256];
static int g_types_ready;
#define T(n) ((uint64_t)1 << (n))
enum { TY_HOT, TY_COLD, TY_SPARSE, TY_DENSE, TY_WET, TY_DRY, TY_SAVANNA, TY_CONIFEROUS, TY_JUNGLE, TY_SPOOKY, TY_DEAD,
       TY_LUSH, TY_NETHER, TY_END, TY_MUSHROOM, TY_MAGICAL, TY_RARE, TY_OCEAN, TY_RIVER, TY_WATER, TY_MESA, TY_FOREST,
       TY_PLAINS, TY_MOUNTAIN, TY_HILLS, TY_SWAMP, TY_SANDY, TY_SNOWY, TY_WASTELAND, TY_BEACH, TY_VOID };

int mods_reg_biome_type_index(const char *name) {
    char up[32];
    size_t k = 0;
    if (!name || !*name) return -1;
    for (; name[k] && k < sizeof up - 1; k++) up[k] = (char)toupper((unsigned char)name[k]);
    up[k] = 0;
    for (int i = 0; i < N_BUILTIN_TYPES; i++) if (!strcmp(TYPE_NAMES[i], up)) return i;
    for (int i = 0; i < g_custom_type_count; i++) if (!strcmp(g_custom_types[i], up)) return N_BUILTIN_TYPES + i;
    /* BiomeDictionary.Type.getType: a new type of that name */
    if (g_custom_type_count >= (int)(sizeof g_custom_types / sizeof g_custom_types[0])) return -1;
    snprintf(g_custom_types[g_custom_type_count], sizeof g_custom_types[0], "%s", up);
    return N_BUILTIN_TYPES + g_custom_type_count++;
}
const char *mods_reg_biome_type_name(int i) {
    if (i >= 0 && i < N_BUILTIN_TYPES) return TYPE_NAMES[i];
    if (i >= N_BUILTIN_TYPES && i < N_BUILTIN_TYPES + g_custom_type_count) return g_custom_types[i - N_BUILTIN_TYPES];
    return NULL;
}
int mods_reg_biome_type_count(void) { return N_BUILTIN_TYPES + g_custom_type_count; }

/* BiomeDictionary.registerVanillaBiomes */
static void types_ready(void) {
    if (g_types_ready) return;
    g_types_ready = 1;
    static const struct { int id; uint64_t t; } V[] = {
        {0, T(TY_OCEAN)}, {1, T(TY_PLAINS)}, {2, T(TY_HOT) | T(TY_DRY) | T(TY_SANDY)}, {3, T(TY_MOUNTAIN) | T(TY_HILLS)},
        {4, T(TY_FOREST)}, {5, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST)}, {6, T(TY_WET) | T(TY_SWAMP)}, {7, T(TY_RIVER)},
        {8, T(TY_HOT) | T(TY_DRY) | T(TY_NETHER)}, {9, T(TY_COLD) | T(TY_DRY) | T(TY_END)},
        {10, T(TY_COLD) | T(TY_OCEAN) | T(TY_SNOWY)}, {11, T(TY_COLD) | T(TY_RIVER) | T(TY_SNOWY)},
        {12, T(TY_COLD) | T(TY_SNOWY) | T(TY_WASTELAND)}, {13, T(TY_COLD) | T(TY_SNOWY) | T(TY_MOUNTAIN)},
        {14, T(TY_MUSHROOM) | T(TY_RARE)}, {15, T(TY_MUSHROOM) | T(TY_BEACH) | T(TY_RARE)}, {16, T(TY_BEACH)},
        {17, T(TY_HOT) | T(TY_DRY) | T(TY_SANDY) | T(TY_HILLS)}, {18, T(TY_FOREST) | T(TY_HILLS)},
        {19, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_HILLS)}, {20, T(TY_MOUNTAIN)},
        {21, T(TY_HOT) | T(TY_WET) | T(TY_DENSE) | T(TY_JUNGLE)}, {22, T(TY_HOT) | T(TY_WET) | T(TY_DENSE) | T(TY_JUNGLE) | T(TY_HILLS)},
        {23, T(TY_HOT) | T(TY_WET) | T(TY_JUNGLE) | T(TY_FOREST) | T(TY_RARE)}, {24, T(TY_OCEAN)}, {25, T(TY_BEACH)},
        {26, T(TY_COLD) | T(TY_BEACH) | T(TY_SNOWY)}, {27, T(TY_FOREST)}, {28, T(TY_FOREST) | T(TY_HILLS)},
        {29, T(TY_SPOOKY) | T(TY_DENSE) | T(TY_FOREST)}, {30, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_SNOWY)},
        {31, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_SNOWY) | T(TY_HILLS)},
        {32, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST)}, {33, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_HILLS)},
        {34, T(TY_MOUNTAIN) | T(TY_FOREST) | T(TY_SPARSE)}, {35, T(TY_HOT) | T(TY_SAVANNA) | T(TY_PLAINS) | T(TY_SPARSE)},
        {36, T(TY_HOT) | T(TY_SAVANNA) | T(TY_PLAINS) | T(TY_SPARSE) | T(TY_RARE)}, {37, T(TY_MESA) | T(TY_SANDY) | T(TY_DRY)},
        {38, T(TY_MESA) | T(TY_SANDY) | T(TY_DRY) | T(TY_SPARSE)}, {39, T(TY_MESA) | T(TY_SANDY) | T(TY_DRY)},
        {127, T(TY_VOID)}, {129, T(TY_PLAINS) | T(TY_RARE)}, {130, T(TY_HOT) | T(TY_DRY) | T(TY_SANDY) | T(TY_RARE)},
        {131, T(TY_MOUNTAIN) | T(TY_SPARSE) | T(TY_RARE)}, {132, T(TY_FOREST) | T(TY_HILLS) | T(TY_RARE)},
        {133, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {134, T(TY_WET) | T(TY_SWAMP) | T(TY_HILLS) | T(TY_RARE)}, {140, T(TY_COLD) | T(TY_SNOWY) | T(TY_HILLS) | T(TY_RARE)},
        {149, T(TY_HOT) | T(TY_WET) | T(TY_DENSE) | T(TY_JUNGLE) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {151, T(TY_HOT) | T(TY_SPARSE) | T(TY_JUNGLE) | T(TY_HILLS) | T(TY_RARE)},
        {155, T(TY_FOREST) | T(TY_DENSE) | T(TY_HILLS) | T(TY_RARE)}, {156, T(TY_FOREST) | T(TY_DENSE) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {157, T(TY_SPOOKY) | T(TY_DENSE) | T(TY_FOREST) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {158, T(TY_COLD) | T(TY_CONIFEROUS) | T(TY_FOREST) | T(TY_SNOWY) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {160, T(TY_DENSE) | T(TY_FOREST) | T(TY_RARE)}, {161, T(TY_DENSE) | T(TY_FOREST) | T(TY_HILLS) | T(TY_RARE)},
        {162, T(TY_MOUNTAIN) | T(TY_SPARSE) | T(TY_RARE)},
        {163, T(TY_HOT) | T(TY_DRY) | T(TY_SPARSE) | T(TY_SAVANNA) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {164, T(TY_HOT) | T(TY_DRY) | T(TY_SPARSE) | T(TY_SAVANNA) | T(TY_HILLS) | T(TY_RARE)},
        {165, T(TY_HOT) | T(TY_DRY) | T(TY_SPARSE) | T(TY_MOUNTAIN) | T(TY_RARE)},
        {166, T(TY_HOT) | T(TY_DRY) | T(TY_SPARSE) | T(TY_HILLS) | T(TY_RARE)},
        {167, T(TY_HOT) | T(TY_DRY) | T(TY_SPARSE) | T(TY_MOUNTAIN) | T(TY_RARE)},
    };
    for (size_t i = 0; i < sizeof V / sizeof V[0]; i++) mods_reg_biome_add_types(V[i].id, V[i].t);
}

/* addTypes: the types and their supertypes (listSupertypes: WATER over OCEAN and RIVER) */
int mods_reg_biome_add_types(int biome, uint64_t types) {
    if (biome < 0 || biome > 255) return 0;
    if (!g_types_ready) types_ready();
    if (types & (T(TY_OCEAN) | T(TY_RIVER))) types |= T(TY_WATER);
    g_types[biome] |= types;
    return 1;
}

/* BiomeDictionary.makeBestGuess, for a biome no mod gave a type */
static uint64_t best_guess(int id) {
    const GenBiome *b = biome_get(id);
    uint64_t t = 0;
    if (!b) return 0;
    int humid = b->rainfall > 0.85f;
    if (b->trees >= 3) {
        if (humid && b->temperature >= 0.9f) t |= T(TY_JUNGLE);
        else if (!humid) { t |= T(TY_FOREST); if (b->temperature <= 0.2f) t |= T(TY_CONIFEROUS); }
    } else if (b->height_variation <= 0.3f && b->height_variation >= 0.0f) {
        if (!humid || b->base_height >= 0.0f) t |= T(TY_PLAINS);
    }
    if (b->rainfall > 0.85f) t |= T(TY_WET);
    if (b->rainfall < 0.15f) t |= T(TY_DRY);
    if (b->temperature > 0.85f) t |= T(TY_HOT);
    if (b->temperature < 0.15f) t |= T(TY_COLD);
    if (b->trees > 0 && b->trees < 3) t |= T(TY_SPARSE);
    else if (b->trees >= 10) t |= T(TY_DENSE);
    if (humid && b->base_height < 0.0f && b->height_variation <= 0.3f && b->height_variation >= 0.0f) t |= T(TY_SWAMP);
    if (b->base_height <= -0.5f) t |= b->height_variation == 0.0f ? T(TY_RIVER) : T(TY_OCEAN);
    if (b->height_variation >= 0.4f && b->height_variation < 1.5f) t |= T(TY_HILLS);
    if (b->height_variation >= 1.5f) t |= T(TY_MOUNTAIN);
    if (b->snow) t |= T(TY_SNOWY);
    if (LEG_ID(b->top_block) != B_SAND && b->temperature >= 1.0f && b->rainfall < 0.2f) t |= T(TY_SAVANNA);
    if (LEG_ID(b->top_block) == B_SAND) t |= T(TY_SANDY);
    else if (LEG_ID(b->top_block) == B_MYCELIUM) t |= T(TY_MUSHROOM);
    if (LEG_ID(b->filler_block) == B_HARDENED_CLAY) t |= T(TY_MESA);
    return t;
}

/* getTypes: ensureHasTypes first - a biome with none gets makeBestGuess's, and FML's warning */
uint64_t mods_reg_biome_types(int biome) {
    if (biome < 0 || biome > 255) return 0;
    if (!g_types_ready) types_ready();
    if (!g_types[biome] && biome_valid(biome)) {
        mods_reg_biome_add_types(biome, best_guess(biome));
        log_warn("No types have been added to Biome %s, types have been assigned on a best-effort guess",
                 gen_biomes[biome].reg_name ? gen_biomes[biome].reg_name : "?");
    }
    return g_types[biome];
}

/* ---- the decorator's hooks (gen_features.c) ---- */
int mods_reg_biome_decorate(World *w, JRandom *rand, int biome, int bx, int bz) {
    const ModBiomeDef *d = biome >= 0 && biome < 256 && g_spawn_base[biome] ? mods_reg_biome_by_id(biome) : NULL;
    if (!d || !d->has_decorate) return 0;
    return modlua_reg_biome_decorate(d->full, w, rand, bx, bz);
}

int mods_reg_biome_tree(int biome, JRandom *rand, int *kind) {
    const ModBiomeDef *d = biome >= 0 && biome < 256 && g_spawn_base[biome] ? mods_reg_biome_by_id(biome) : NULL;
    if (!d || !d->has_tree) return 0;
    int k = modlua_reg_biome_tree(d->full, rand);
    if (k < 0) return 0;
    *kind = k;
    return 1;
}

/* ================================================================== the creative tabs */
/* the vanilla tabs whose relevant enchantment types list an enchantment's type (CreativeTabs.TOOLS / COMBAT) */
static int ench_tab_relevant(int tab, int type) {
    enum { ET_ALL, ET_ARMOR, ET_ARMOR_FEET, ET_ARMOR_LEGS, ET_ARMOR_CHEST, ET_ARMOR_HEAD, ET_WEAPON, ET_DIGGER,
           ET_FISHING_ROD, ET_BREAKABLE, ET_BOW, ET_WEARABLE };
    if (tab == 8) return type == ET_ALL || type == ET_DIGGER || type == ET_FISHING_ROD || type == ET_BREAKABLE;
    if (tab == 9) return type == ET_ARMOR || type == ET_ARMOR_FEET || type == ET_ARMOR_HEAD || type == ET_ARMOR_LEGS ||
                         type == ET_ARMOR_CHEST || type == ET_BOW || type == ET_WEAPON || type == ET_WEARABLE ||
                         type == ET_BREAKABLE;
    return 0;
}

static void push_book(int ench, int level, void (*push)(void *, ItemStack), void *ctx) {
    const Item *book = item_by_name("enchanted_book");
    ItemStack s = stack_make(book ? book->id : 403, 1, 0);
    ench_add_to_book(&s, ench, level);
    push(ctx, s);
}

/* ItemEnchantedBook.getSubItems for the mods' enchantments whose ids lie in (lo, hi): the search tab every level,
 * a tab with relevant types the highest */
static void books_between(int tab, int lo, int hi, void (*push)(void *, ItemStack), void *ctx) {
    for (int k = 0; k < ench_count(); k++) {
        int id = ench_id_at(k);
        const ModEnchDef *m = id > lo && id < hi ? mods_reg_ench_by_id(id) : NULL;
        if (!m || m->type == MOD_ENCH_CUSTOM_TYPE) continue;
        if (tab == 5) for (int l = m->min_level; l <= m->max_level; l++) push_book(id, l, push, ctx);
        else if (ench_tab_relevant(tab, m->type)) push_book(id, m->max_level, push, ctx);
    }
}

void mods_reg_creative_between(int tab, int prev_item, const char *prev_arg, int next_item, const char *next_arg,
                               void (*push)(void *ctx, ItemStack st), void *ctx) {
    /* the potions of the mods' types after vanilla's of each potion item: ItemPotion.getSubItems walks
     * PotionType.REGISTRY, where a mod's types follow vanilla's; ItemTippedArrow the types with effects */
    if (g_ptype_count && prev_item != next_item &&
        (prev_item == 373 || prev_item == 438 || prev_item == 441 || prev_item == 440) &&
        (tab == 5 || (prev_item == 440 ? tab == 9 : tab == 10))) {
        for (int i = 0; i < g_ptype_count; i++) {
            if (prev_item == 440 && g_ptypes[i]->effect_count == 0) continue;
            ItemStack s = with_type(prev_item, g_ptypes[i]->full);
            push(ctx, s);
        }
    }
    /* the books of the mods' enchantments at their place in Enchantment.REGISTRY (by id) */
    if (g_ench_count && (tab == 5 || tab == 8 || tab == 9)) {
        int pb = prev_item == 403 && prev_arg ? atoi(prev_arg) : -1;
        int nb = next_item == 403 && next_arg ? atoi(next_arg) : -1;
        if (prev_item == 403 && next_item == 403) { if (nb != pb) books_between(tab, pb, nb, push, ctx); }
        else if (prev_item != 403 && next_item == 403) books_between(tab, -1, nb, push, ctx);
        else if (prev_item == 403 && next_item != 403) books_between(tab, pb, 1 << 30, push, ctx);
    }
}

/* ================================================================== a world's numbering (FML/Registries)
 * Forge keeps every registry's numbers in level.dat (FMLContainer.getDataForWriting): blocks (world.c), and the
 * potions, biomes, enchantments, sound events, potion types and villager professions here, each a list of
 * {K: "mod:name", V: id}. Three of them are numbers in the world's data - a potion effect's Id byte (an entity's
 * ActiveEffects, an item's CustomPotionEffects, an area effect cloud's Effects, a beacon's Primary and Secondary),
 * an enchantment's id short (an item's ench and StoredEnchantments) and a chunk's Biomes bytes - so a world whose
 * numbers differ from the game's is translated as its chunks and players load and save, as world.c does blocks: an
 * entry the world knows keeps its world number, one it has never seen gets the game's when that is free in the world
 * and the next free one otherwise, and one that is not registered now keeps its number reserved (an effect of it is
 * dropped as vanilla drops an unknown potion's, an enchantment stays on the item unread, a biome column is worked
 * out again by the generator). With no mod registering one of them, every world's numbers are the game's, and
 * nothing is walked. */
enum { RG_POTIONS, RG_BIOMES, RG_ENCHANTMENTS, RG_SOUNDS, RG_POTIONTYPES, RG_PROFESSIONS, RG_COUNT };
static const char *const RG_NAMES[RG_COUNT] = {"minecraft:potions", "minecraft:biomes", "minecraft:enchantments",
                                               "minecraft:soundevents", "minecraft:potiontypes",
                                               "minecraft:villagerprofessions"};
static const int RG_MAX[RG_COUNT] = {256, 256, 32767, 65536, 65536, 1024};

typedef struct { int world, engine; char *name; int dropped; } RgEntry;   /* dropped: r4, see rg_build */
typedef struct {
    RgEntry *e;
    int n, cap;
    int identity;
} RgMap;
typedef struct { RgMap m[RG_COUNT]; } RegIds;

/* the game's own entries of a registry, i-th by i: its name and number; 0 past the end */
static int rg_entry(int r, int i, char *name, size_t n, int *id) {
    switch (r) {
    case RG_POTIONS:
        /* MobEffects 1..27, then the Lua mods', then (r4) the Forge mods' by their registry names, in id order */
        if (i < EFF_COUNT - 1) { *id = i + 1; snprintf(name, n, "minecraft:%s", potion_short_name(i + 1)); return 1; }
        i -= EFF_COUNT - 1;
        if (i < g_potion_count) { *id = g_potion_list[i]->id; snprintf(name, n, "%s", g_potion_list[i]->full); return 1; }
        i -= g_potion_count;
        for (int p = 0; p < 256; p++) {
            if ((p > 0 && p < EFF_COUNT) || g_potion_by_id[p]) continue;
            const char *rn = potion_mod_registry_name(p);
            if (!rn || i--) continue;
            *id = p;
            snprintf(name, n, "%s", rn);
            return 1;
        }
        return 0;
    case RG_BIOMES: {
        gen_biomes_init();
        int k = 0;
        for (int b = 0; b < 256; b++) {
            const char *rn = gen_biomes[b].valid ? gen_biomes[b].reg_name : NULL;
            char mod[128];
            if (!rn && gen_biome_is_mod(b) && gen_biome_mod_registry_name(b, mod, sizeof mod)) rn = mod;
            if (!rn || !*rn) continue;
            if (k++ != i) continue;
            *id = b;
            snprintf(name, n, "%s%s", strchr(rn, ':') ? "" : "minecraft:", rn);
            return 1;
        }
        return 0;
    }
    case RG_ENCHANTMENTS:
        if (i >= ench_count()) return 0;
        *id = ench_id_at(i);
        snprintf(name, n, "%s%s", strchr(ench_registry_name(*id), ':') ? "" : "minecraft:", ench_registry_name(*id));
        return 1;
    case RG_SOUNDS: {
        int v = vanilla_sound_count();
        if (i < v) { *id = i; snprintf(name, n, "minecraft:%s", net_sound_name(i)); return 1; }
        if (i - v < g_sound_count) { *id = i; snprintf(name, n, "%s", g_sounds[i - v]); return 1; }
        return 0;
    }
    case RG_POTIONTYPES: {
        static const char *const V[VANILLA_POTION_TYPES] = {
            "empty", "water", "mundane", "thick", "awkward", "night_vision", "long_night_vision", "invisibility",
            "long_invisibility", "leaping", "long_leaping", "strong_leaping", "fire_resistance", "long_fire_resistance",
            "swiftness", "long_swiftness", "strong_swiftness", "slowness", "long_slowness", "water_breathing",
            "long_water_breathing", "healing", "strong_healing", "harming", "strong_harming", "poison", "long_poison",
            "strong_poison", "regeneration", "long_regeneration", "strong_regeneration", "strength", "long_strength",
            "strong_strength", "weakness", "long_weakness", "luck"};
        if (i < VANILLA_POTION_TYPES) { *id = i; snprintf(name, n, "minecraft:%s", V[i]); return 1; }
        if (i - VANILLA_POTION_TYPES < g_ptype_count) { *id = i; snprintf(name, n, "%s", g_ptypes[i - VANILLA_POTION_TYPES]->full); return 1; }
        return 0;
    }
    case RG_PROFESSIONS:
        if (i < 6) { *id = i; snprintf(name, n, "%s", VANILLA_PROFS[i]); return 1; }
        if (i - 6 < g_prof_count) { *id = g_profs[i - 6]->id; snprintf(name, n, "%s", g_profs[i - 6]->full); return 1; }
        return 0;
    default: return 0;
    }
}

/* vanilla's own entries keep their numbers whatever the map says, as FML never moves them */
static int rg_vanilla(const char *name) { return !strncmp(name, "minecraft:", 10); }

/* a number one of vanilla's own entries of the registry has */
static int rg_vanilla_id(int r, int v) {
    char name[200];
    int id;
    for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) if (id == v && rg_vanilla(name)) return 1;
    return 0;
}

static void rg_put(RgMap *m, int world, int engine, const char *name) {
    if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 64; m->e = xrealloc(m->e, sizeof *m->e * (size_t)m->cap); }
    m->e[m->n].world = world;
    m->e[m->n].engine = engine;
    m->e[m->n].dropped = 0;
    m->e[m->n++].name = xstrdup(name);
}
static int rg_world_taken(const RgMap *m, int world) {
    for (int i = 0; i < m->n; i++) if (m->e[i].world == world) return 1;
    return 0;
}
static int rg_to_engine(const RgMap *m, int r, int world) {
    for (int i = 0; i < m->n; i++) if (m->e[i].world == world) return m->e[i].engine;
    /* a number neither side names: vanilla's own as it is; any other is nothing in this world (r4: as FML's registry,
     * with the save's snapshot injected, has nothing at a number the snapshot does not name) */
    return m->identity || rg_vanilla_id(r, world) ? world : -1;
}
static int rg_to_world(const RgMap *m, int engine) {
    for (int i = 0; i < m->n; i++) if (m->e[i].engine == engine) return m->e[i].world;
    return engine;
}

static const Nbt *saved_ids(const Nbt *root, const char *reg) {
    const Nbt *fml = root ? nbt_get(root, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    const Nbt *r = regs ? nbt_get(regs, reg) : NULL;
    const Nbt *ids = r ? nbt_get(r, "ids") : NULL;
    return ids && ids->type == TAG_LIST ? ids : NULL;
}

static void rg_build(RgMap *m, int r, const Nbt *root, const char *dir) {
    const Nbt *ids = saved_ids(root, RG_NAMES[r]);
    char name[200];
    int id, moved = 0, missing = 0;
    memset(m, 0, sizeof *m);
    if (ids) {
        for (int i = 0; i < ids->count; i++) {
            const char *k = nbt_string(ids->children[i], "K", NULL);
            int v = (int)nbt_int(ids->children[i], "V", -1);
            char c[200];
            if (!k || !*k || v < 0 || v >= RG_MAX[r] || rg_world_taken(m, v)) continue;
            rl_canon(k, c, sizeof c);
            if (rg_vanilla(c)) continue;
            int engine = -1;
            for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) if (!strcmp(name, c)) { engine = id; break; }
            if (engine >= 0 && rg_to_world(m, engine) != engine) engine = -1;   /* two names for one entry: keep one */
            if (engine < 0) {
                /* r4: what the player and the mods answered when the world was opened (world_missing_apply): a REMAP
                 * makes the world's number the new entry's; one let go (FML's processMissing loads nothing for it)
                 * leaves its number free, as it is free in a registry FML has injected the snapshot into */
                const char *to = world_missing_remap(dir, RG_NAMES[r], c);
                if (to) {
                    for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) if (!strcmp(name, to)) { engine = id; break; }
                    if (engine >= 0 && rg_to_world(m, engine) != engine) engine = -1;
                    if (engine >= 0) { rg_put(m, v, engine, to); moved += engine != v; continue; }
                }
                if (world_missing_dropped(dir, RG_NAMES[r], c)) {
                    /* its number means nothing from now on (what holds it reads as missing) and it is not saved again */
                    rg_put(m, v, -1, c);
                    m->e[m->n - 1].dropped = 1;
                    moved++;
                    continue;
                }
            }
            rg_put(m, v, engine, c);
            if (engine < 0) {
                missing++;
                log_warn("%s: the world has %s %s (id %d), which is not registered now: its id stays reserved for when "
                         "the mod is back", dir ? dir : "", RG_NAMES[r] + 10, c, v);
            } else if (engine != v) moved++;
        }
    }
    /* the game's entries the world has no number for: their own when free in the world, else the lowest free */
    for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) {
        int known = rg_vanilla(name);
        for (int i = 0; i < m->n && !known; i++) known = m->e[i].engine == id;
        if (known) continue;
        int w = id;
        if (rg_world_taken(m, w)) {
            w = 0;
            while (w < RG_MAX[r] && (rg_world_taken(m, w) || rg_vanilla_id(r, w))) w++;
            moved++;
        }
        rg_put(m, w, id, name);
    }
    m->identity = !moved && !missing;
    if (!m->identity)
        log_info("%s: %d %s id(s) of this world differ from the game's and are translated as it loads and saves",
                 dir ? dir : "", moved + missing, RG_NAMES[r] + 10);
}

/* [luasys] the Lua mods' own registries (sc.registries, mod_lua_sys.c): their numbers in the same FML/Registries */
static void (*g_custom_build)(const Nbt *root, const char *dir);
static void (*g_custom_write)(Nbt *regs);
void mods_reg_custom_hooks(void (*build)(const Nbt *root, const char *dir), void (*write)(Nbt *regs)) {
    g_custom_build = build;
    g_custom_write = write;
}

void *world_regids_build(const Nbt *root, const char *dir) {
    RegIds *ri = xcalloc(1, sizeof *ri);
    mods_dimensions_world_open(root);   /* [luaevents] the world's numbers for the Lua mods' dimensions (mods.c) */
    for (int r = 0; r < RG_COUNT; r++) rg_build(&ri->m[r], r, root, dir);
    if (g_custom_build) g_custom_build(root, dir);
    return ri;
}

void world_regids_free(void *maps) {
    RegIds *ri = maps;
    if (!ri) return;
    for (int r = 0; r < RG_COUNT; r++) {
        for (int i = 0; i < ri->m[r].n; i++) free(ri->m[r].e[i].name);
        free(ri->m[r].e);
    }
    free(ri);
}

static int cmp_k(const void *a, const void *b) {
    return strcmp(nbt_string(*(Nbt *const *)a, "K", ""), nbt_string(*(Nbt *const *)b, "K", ""));
}

static void nbt_drop_child(Nbt *c, const char *name) {
    for (int i = 0; c && c->type == TAG_COMPOUND && i < c->count; i++) {
        if (!c->children[i]->name || strcmp(c->children[i]->name, name)) continue;
        nbt_free(c->children[i]);
        memmove(&c->children[i], &c->children[i + 1], sizeof c->children[0] * (size_t)(c->count - i - 1));
        c->count--;
        return;
    }
}

/* FMLContainer.getDataForWriting's registries, in Forge's layout: ids (sorted by name), aliases, overrides,
 * dummied, blocked */
void world_regids_write(const void *maps, Nbt *regs) {
    const RegIds *ri = maps;
    char name[200];
    int id;
    if (!ri || !regs) return;
    for (int r = 0; r < RG_COUNT; r++) {
        const RgMap *m = &ri->m[r];
        nbt_drop_child(regs, RG_NAMES[r]);
        Nbt *reg = nbt_add(regs, nbt_new(TAG_COMPOUND, RG_NAMES[r]));
        Nbt *list = nbt_add(reg, nbt_new(TAG_LIST, "ids"));
        list->list_type = TAG_COMPOUND;
        /* vanilla's at their own numbers, then everything the map holds */
        for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) {
            if (!rg_vanilla(name)) continue;
            Nbt *e = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
            nbt_set_string(e, "K", name);
            nbt_set_int(e, TAG_INT, "V", id);
        }
        for (int i = 0; i < m->n; i++) {
            if (m->e[i].dropped) continue;      /* r4: let go when the world opened: FML does not save it again */
            Nbt *e = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
            nbt_set_string(e, "K", m->e[i].name);
            nbt_set_int(e, TAG_INT, "V", m->e[i].world);
        }
        if (list->count > 1) qsort(list->children, (size_t)list->count, sizeof list->children[0], cmp_k);
        static const char *const LISTS[] = {"aliases", "overrides", "dummied"};
        for (int i = 0; i < 3; i++) {
            Nbt *l = nbt_add(reg, nbt_new(TAG_LIST, LISTS[i]));
            l->list_type = i == 2 ? TAG_STRING : TAG_COMPOUND;
        }
        Nbt *blocked = nbt_add(reg, nbt_new(TAG_INT_ARRAY, "blocked"));
        blocked->count = 0;
        blocked->ints = NULL;
    }
    if (g_custom_write) g_custom_write(regs);
}

/* one number through a map: to the engine an entry missing now is -1 */
static int rg_map(const RegIds *ri, int r, int v, int to_world) {
    return to_world ? rg_to_world(&ri->m[r], v) : rg_to_engine(&ri->m[r], r, v);
}

/* an effect list (ActiveEffects, CustomPotionEffects, Effects): each Id byte; an effect of a potion missing now
 * is dropped, as PotionEffect.readCustomPotionEffectFromNBT drops one of an unknown potion */
static void walk_effects(const RegIds *ri, Nbt *list, int to_world) {
    for (int i = 0; i < list->count; i++) {
        Nbt *c = list->children[i];
        Nbt *idt = c->type == TAG_COMPOUND ? nbt_get(c, "Id") : NULL;
        if (!idt) continue;
        int v = rg_map(ri, RG_POTIONS, (int)(idt->v.i & 0xFF), to_world);
        if (v < 0) {
            nbt_free(c);
            memmove(&list->children[i], &list->children[i + 1], sizeof list->children[0] * (size_t)(list->count - i - 1));
            list->count--;
            i--;
            continue;
        }
        idt->v.i = (int8_t)v;
    }
}

/* an enchantment list (ench, StoredEnchantments): each id short; one of an enchantment missing now is kept as
 * -2 - its world number, which no enchantment has and which goes back to the number when the item is saved */
static void walk_enchs(const RegIds *ri, Nbt *list, int to_world) {
    for (int i = 0; i < list->count; i++) {
        Nbt *c = list->children[i];
        Nbt *idt = c->type == TAG_COMPOUND ? nbt_get(c, "id") : NULL;
        if (!idt) continue;
        int v = (int)(int16_t)idt->v.i;
        if (to_world && v <= -2) v = -2 - v;
        else {
            int w = rg_map(ri, RG_ENCHANTMENTS, v, to_world);
            v = w < 0 ? -2 - v : w;
        }
        idt->v.i = (int16_t)v;
    }
}

static void walk(const RegIds *ri, Nbt *n, int to_world, int depth) {
    if (!n || depth > 64) return;
    if (n->type == TAG_LIST) {
        for (int i = 0; i < n->count; i++) walk(ri, n->children[i], to_world, depth + 1);
        return;
    }
    if (n->type != TAG_COMPOUND) return;
    int pot = !ri->m[RG_POTIONS].identity, en = !ri->m[RG_ENCHANTMENTS].identity;
    for (int i = 0; i < n->count; i++) {
        Nbt *c = n->children[i];
        const char *k = c->name ? c->name : "";
        if (c->type == TAG_LIST && pot && (!strcmp(k, "ActiveEffects") || !strcmp(k, "CustomPotionEffects") || !strcmp(k, "Effects")))
            walk_effects(ri, c, to_world);
        else if (c->type == TAG_LIST && en && (!strcmp(k, "ench") || !strcmp(k, "StoredEnchantments")))
            walk_enchs(ri, c, to_world);
        else if (c->type == TAG_COMPOUND || c->type == TAG_LIST)
            walk(ri, c, to_world, depth + 1);
    }
    /* TileEntityBeacon: its two powers are potion numbers */
    const char *id = nbt_string(n, "id", NULL);
    if (pot && id && (!strcmp(id, "minecraft:beacon") || !strcmp(id, "Beacon"))) {
        static const char *const F[2] = {"Primary", "Secondary"};
        for (int i = 0; i < 2; i++) {
            Nbt *p = nbt_get(n, F[i]);
            if (!p || p->v.i <= 0) continue;
            int v = rg_map(ri, RG_POTIONS, (int)p->v.i, to_world);
            p->v.i = v < 0 ? 0 : v;
        }
    }
}

void world_regids_chunk(const void *maps, Nbt *chunk, int to_world) {
    const RegIds *ri = maps;
    if (!ri || !chunk) return;
    Nbt *lvl = nbt_get(chunk, "Level");
    if (!lvl) return;
    if (!ri->m[RG_BIOMES].identity) {
        Nbt *b = nbt_get(lvl, "Biomes");
        if (b && b->type == TAG_BYTE_ARRAY) {
            for (int i = 0; i < b->count; i++) {
                int v = b->bytes[i];
                if (v == 255) continue;               /* not worked out yet */
                int m = rg_map(ri, RG_BIOMES, v, to_world);
                b->bytes[i] = (uint8_t)(m < 0 ? 255 : m);   /* a biome missing now: the generator's again */
            }
        }
    }
    if (ri->m[RG_POTIONS].identity && ri->m[RG_ENCHANTMENTS].identity) return;
    walk(ri, nbt_get(lvl, "Entities"), to_world, 0);
    walk(ri, nbt_get(lvl, "TileEntities"), to_world, 0);
}

void world_regids_player(const void *maps, Nbt *player, int to_world) {
    const RegIds *ri = maps;
    if (!ri || !player || (ri->m[RG_POTIONS].identity && ri->m[RG_ENCHANTMENTS].identity)) return;
    walk(ri, player, to_world, 0);
}

/* ================================================================== advancement conditions */
/* CraftingHelper.getCondition(json, context) */
static int condition(const JVal *c, const char *ns, int depth) {
    char type[160];
    if (!c || c->type != J_OBJ || depth > 32) return -1;
    const char *t = json_str(c, "type", NULL);
    if (!t) return -1;
    /* JsonContext.appendModId: a type with no namespace is the file's mod's */
    if (strchr(t, ':')) snprintf(type, sizeof type, "%s", t);
    else snprintf(type, sizeof type, "%s:%s", ns, t);
    if (!strcmp(type, "forge:mod_loaded")) {
        const char *id = json_str(c, "modid", NULL);
        return id ? mods_mod_present(id) : -1;
    }
    if (!strcmp(type, "minecraft:item_exists")) {
        const char *it = json_str(c, "item", NULL);
        char full[160];
        if (!it) return -1;
        if (strchr(it, ':')) snprintf(full, sizeof full, "%s", it);
        else snprintf(full, sizeof full, "%s:%s", ns, it);     /* appendModId */
        return item_by_name(strncmp(full, "minecraft:", 10) ? full : full + 10) != NULL;
    }
    if (!strcmp(type, "forge:not")) {
        int v = condition(json_get(c, "value"), ns, depth + 1);
        return v < 0 ? -1 : !v;
    }
    if (!strcmp(type, "forge:or") || !strcmp(type, "forge:and")) {
        const JVal *vs = json_get(c, "values");
        int any = 0, all = 1;
        if (!vs || vs->type != J_ARR) return -1;
        for (int i = 0; i < vs->count; i++) {
            int v = condition(vs->items[i], ns, depth + 1);   /* every child parses first, as Forge's do */
            if (v < 0) return -1;
            any |= v;
            all &= v;
        }
        return type[6] == 'o' ? any : all;
    }
    if (!strcmp(type, "forge:false")) return 0;
    /* a mod's own condition type (its _factories.json; sc.advancements.condition) */
    char *text = json_to_text(c);
    int v = modlua_reg_adv_condition(type, text);
    free(text);
    if (v < 0) log_warn("Unknown condition type: %s", type);
    return v;
}

int mods_reg_adv_conditions(const char *ns, const char *json) {
    int lua = 0;
    for (int i = 0; ns && i < mods_count() && !lua; i++) lua = !strcmp(mods_id_at(i), ns);
    if (!lua) return -2;
    JVal *v = json_parse(json ? json : "[]");
    int r = 1;
    if (!v || v->type != J_ARR) r = -1;            /* "Conditions must be an array of JsonObjects" */
    for (int i = 0; r == 1 && i < v->count; i++) {
        int c = condition(v->items[i], ns, 0);
        if (c <= 0) r = c;
    }
    json_free(v);
    return r;
}

/* r4: whether a registry FML saves has the entry now, for world.c's missing mappings: the six registries kept here,
 * and minecraft:entities (EntityList, the mods' mobs in it); -1 for a registry this does not keep */
static int world_regids_has(const char *registry, const char *entry) {
    char name[200];
    int id;
    if (!strcmp(registry, "minecraft:entities")) return entity_type_by_name(entry) != NULL;
    for (int r = 0; r < RG_COUNT; r++) {
        if (strcmp(registry, RG_NAMES[r])) continue;
        for (int j = 0; rg_entry(r, j, name, sizeof name, &id); j++) if (!strcmp(name, entry)) return 1;
        return 0;
    }
    return -1;
}

/* ================================================================== lifecycle */
static const WorldRegidsHooks REGIDS_HOOKS = {
    world_regids_build, world_regids_free, world_regids_write, world_regids_chunk, world_regids_player, world_regids_has,
};

void mods_reg_init(void) {
    g_world_regids_hooks = &REGIDS_HOOKS;
    g_gen_biome_decorate_hook = mods_reg_biome_decorate;
    g_gen_biome_tree_hook = mods_reg_biome_tree;
    g_adv_lua_conditions_hook = mods_reg_adv_conditions;
    g_adv_trigger_known_hook = modlua_reg_adv_trigger_known;
    ench_count();   /* the registry's order, made once on the thread that starts the game */
}

void mods_reg_clear(void) {
    for (int i = 0; i < g_potion_count; i++) { g_potion_by_id[g_potion_list[i]->id] = NULL; free(g_potion_list[i]); }
    g_potion_count = 0;
    potion_remove_mod_hooks(&LUA_POTION_HOOKS);
    for (int i = 0; i < g_ptype_count; i++) free(g_ptypes[i]);
    free(g_ptypes); g_ptypes = NULL; g_ptype_count = 0;
    free(g_brews); g_brews = NULL; g_brew_count = 0;
    for (int i = 0; i < g_ench_count; i++) free(g_enchs[i]);
    free(g_enchs); g_enchs = NULL; g_ench_count = 0;
    ench_count();
    for (int i = 0; i < g_sound_count; i++) free(g_sounds[i]);
    free(g_sounds); g_sounds = NULL; g_sound_count = 0;
    for (int i = 0; i < g_prof_count; i++) free(g_profs[i]);
    free(g_profs); g_profs = NULL; g_prof_count = 0;
    free(g_trades); g_trades = NULL; g_trade_count = 0;
    villager_hooks_install();
    for (int i = 0; i < g_biome_count; i++) { gen_biome_remove(g_biomes[i]->id); g_spawn_base[g_biomes[i]->id] = 0; free(g_biomes[i]); }
    free(g_biomes); g_biomes = NULL; g_biome_count = 0;
    free(g_spawn_edits); g_spawn_edits = NULL; g_spawn_edit_count = 0;
    memset(g_types, 0, sizeof g_types);
    g_types_ready = 0;
    g_custom_type_count = 0;
    biome_manager_reset();
}

/* the English names a mod gave in Lua, where no .lang file of its has the key (mods_lang) */
static void lang_default(const char *key, const char *value) {
    if (value && *value && !i18n_has(key)) i18n_put(key, value);
}

void mods_reg_lang(void) {
    char key[256], val[256];
    for (int i = 0; i < g_potion_count; i++) lang_default(g_potion_list[i]->key, g_potion_list[i]->display);
    for (int i = 0; i < g_ench_count; i++) lang_default(g_enchs[i]->key, g_enchs[i]->display);
    /* ItemPotion.getItemStackDisplayName: potion.effect.<base>; the splash, lingering and tipped arrow ones */
    for (int i = 0; i < g_ptype_count; i++) {
        static const char *const PRE[4][2] = {{"potion", "Potion of %s"}, {"splash_potion", "Splash Potion of %s"},
                                             {"lingering_potion", "Lingering Potion of %s"}, {"tipped_arrow", "Arrow of %s"}};
        if (!g_ptypes[i]->display[0]) continue;
        for (int k = 0; k < 4; k++) {
            snprintf(key, sizeof key, "%s.effect.%s", PRE[k][0], g_ptypes[i]->base);
            snprintf(val, sizeof val, PRE[k][1], g_ptypes[i]->display);
            lang_default(key, val);
        }
    }
    /* EntityVillager.getDisplayName: entity.Villager.<career> */
    for (int i = 0; i < g_prof_count; i++)
        for (int c = 0; c < g_profs[i]->career_count; c++) {
            snprintf(key, sizeof key, "entity.Villager.%s", g_profs[i]->careers[c]);
            lang_default(key, g_profs[i]->career_display[c]);
        }
}

int mods_reg_lua_registry_line(int i, char *buf, size_t n) {
    if (i < g_potion_count) { snprintf(buf, n, "P\t%d\t%s", g_potion_list[i]->id, g_potion_list[i]->full); return 1; }
    i -= g_potion_count;
    if (i < g_ptype_count) { snprintf(buf, n, "T\t%d\t%s", g_ptypes[i]->id, g_ptypes[i]->full); return 1; }
    i -= g_ptype_count;
    if (i < g_ench_count) { snprintf(buf, n, "N\t%d\t%s", g_enchs[i]->id, g_enchs[i]->full); return 1; }
    i -= g_ench_count;
    if (i < g_biome_count) { snprintf(buf, n, "G\t%d\t%s", g_biomes[i]->id, g_biomes[i]->full); return 1; }
    i -= g_biome_count;
    if (i < g_prof_count) { snprintf(buf, n, "V\t%d\t%s", g_profs[i]->id, g_profs[i]->full); return 1; }
    i -= g_prof_count;
    if (i < g_sound_count) { snprintf(buf, n, "U\t%d\t%s", vanilla_sound_count() + i, g_sounds[i]); return 1; }
    return 0;
}
