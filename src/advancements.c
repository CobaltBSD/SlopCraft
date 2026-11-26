/* advancements.c - net.minecraft.advancements for the integrated server: AdvancementManager / AdvancementList (jar
 * JSON files, parent resolution in the HashMap iteration order of the vanilla loader so tree layouts match),
 * AdvancementTreeNode (Walker / Buchheim tree layout), AdvancementProgress + CriterionProgress (JSON progress file),
 * PlayerAdvancements (grant, rewards, chat announcement, visibility), CriteriaTriggers with ItemPredicate,
 * EntityPredicate, LocationPredicate, DistancePredicate, MobEffectsPredicate, NBTPredicate, EnchantmentPredicate,
 * DamagePredicate and DamageSourcePredicate. */
#include "advancements.h"
#include "stats.h"
#include "entity_internal.h"
#include "assets.h"
#include "gen_biome.h"
#include "gen.h"        /* structs_inside_structure: the location predicate's "feature" test */
#include "gui.h"
#include "gui_enchant.h"
#include "crafting.h"
#include "net.h"
#include "scoreboard.h"   /* combat_death_attacker: getAttackingEntity */
#include "container.h"    /* player_toss_stack_entity: EntityPlayer.dropItem */
#include "mods.h"     /* dim_by_name: the mods' dimensions */
#include "server.h"     /* ServerProgress: the per-player progress of a player the server serves */
#include "commands.h"   /* AdvancementRewards.function */
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>

#define NO_DIM 99

/* ================================================================== small helpers */
static void norm_id(const char *in, char *out, size_t n) {
    if (!in) { if (n) out[0] = 0; return; }
    if (strchr(in, ':')) snprintf(out, n, "%s", in);
    else snprintf(out, n, "minecraft:%s", in);
}

static const char *strip_ns(const char *s) { return s && !strncmp(s, "minecraft:", 10) ? s + 10 : s; }

/* Item.REGISTRY.getObject(new ResourceLocation(name)) / Item.getByNameOrId: ResourceLocation lower-cases the whole id
 * (a mod's "botania:specialFlower" is its botania:specialflower), where item_by_name keeps a mod's path as written */
static const Item *item_by_rl(const char *name) {
    char low[160];
    size_t k = 0;
    if (!name) return NULL;
    for (; name[k] && k < sizeof low - 1; k++) low[k] = (char)tolower((unsigned char)name[k]);
    low[k] = 0;
    return item_by_name(low);
}

static int dim_by_name(const char *s) {
    s = strip_ns(s);
    if (!s) return NO_DIM;
    if (!strcmp(s, "overworld")) return 0;
    if (!strcmp(s, "the_nether")) return -1;
    if (!strcmp(s, "the_end")) return 1;
    /* a mod's dimension by its DimensionType name (Twilight Forest's "twilight_forest") */
    for (int i = 0; i < mods_dimension_count(); i++) {
        const ModDimensionDef *d = mods_dimension_at(i);
        if (d && d->name[0] && !strcmp(d->name, s)) return d->id;
    }
    return NO_DIM - 1;   /* unknown: never matches */
}

typedef struct { char *data; size_t len, cap; } SBuf;
static void sb_put(SBuf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2 + 64;
        b->data = xrealloc(b->data, b->cap);
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}
static void sb_str(SBuf *b, const char *s) { sb_put(b, s, strlen(s)); }
static void sb_json_str(SBuf *b, const char *s) {
    sb_put(b, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char esc[8];
        if (*p == '"' || *p == '\\') { esc[0] = '\\'; esc[1] = (char)*p; sb_put(b, esc, 2); }
        else if (*p < 0x20) { snprintf(esc, sizeof esc, "\\u%04x", *p); sb_str(b, esc); }
        else sb_put(b, (const char *)p, 1);
    }
    sb_put(b, "\"", 1);
}

/* ================================================================== MinMaxBounds */
typedef struct { int has_min, has_max; float min, max; } MinMax;

static MinMax mm_parse(const JVal *v) {
    MinMax m = {0, 0, 0.0f, 0.0f};
    if (!v || v->type == J_NULL) return m;
    if (v->type == J_NUM) { m.has_min = m.has_max = 1; m.min = m.max = (float)v->num; return m; }
    if (v->type != J_OBJ) return m;
    JVal *a = json_get(v, "min"), *b = json_get(v, "max");
    if (a && a->type == J_NUM) { m.has_min = 1; m.min = (float)a->num; }
    if (b && b->type == J_NUM) { m.has_max = 1; m.max = (float)b->num; }
    return m;
}
static int mm_test(const MinMax *m, float f) {
    if (m->has_min && m->min > f) return 0;
    return !(m->has_max && m->max < f);
}
static int mm_test_sq(const MinMax *m, double d) {
    if (m->has_min && (double)(m->min * m->min) > d) return 0;
    return !(m->has_max && (double)(m->max * m->max) < d);
}

/* ================================================================== NBTPredicate (NBTUtil.areNBTEquals partial) */
static int nbt_partial_equal(const Nbt *a, const Nbt *b) {
    if (a == b) return 1;
    if (!a) return 1;
    if (!b) return 0;
    if (a->type != b->type) return 0;
    if (a->type == TAG_COMPOUND) {
        for (int i = 0; i < a->count; i++) {
            const Nbt *ca = a->children[i];
            if (!ca->name || !nbt_partial_equal(ca, nbt_get(b, ca->name))) return 0;
        }
        return 1;
    }
    if (a->type == TAG_LIST) {
        if (a->count == 0) return b->count == 0;
        for (int i = 0; i < a->count; i++) {
            int found = 0;
            for (int j = 0; j < b->count && !found; j++) found = nbt_partial_equal(a->children[i], b->children[j]);
            if (!found) return 0;
        }
        return 1;
    }
    switch (a->type) {
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: case TAG_LONG: return a->v.i == b->v.i;
    case TAG_FLOAT: return (float)a->v.d == (float)b->v.d;
    case TAG_DOUBLE: return a->v.d == b->v.d;
    case TAG_STRING: return !strcmp(a->str ? a->str : "", b->str ? b->str : "");
    case TAG_BYTE_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->bytes, b->bytes, (size_t)a->count));
    case TAG_INT_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->ints, b->ints, sizeof(int32_t) * (size_t)a->count));
    case TAG_LONG_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->longs, b->longs, sizeof(int64_t) * (size_t)a->count));
    default: return 1;
    }
}

static Nbt *nbt_pred_parse(const JVal *v, int *present) {
    *present = 0;
    if (!v || v->type == J_NULL) return NULL;
    *present = 1;
    if (v->type != J_STR) return NULL;
    Nbt *t = nbt_parse_snbt(v->str);
    if (!t) log_warn("advancements: invalid nbt predicate %s", v->str);
    return t;
}

/* NBTPredicate.test(NBTBase): a tag of NULL matches only ANY */
static int nbt_pred_test(int present, const Nbt *pred, const Nbt *tag) {
    if (!present) return 1;
    if (!tag) return 0;
    return !pred || nbt_partial_equal(pred, tag);
}

/* ================================================================== ItemPredicate */
typedef struct { int ench; MinMax levels; } EnchPred;     /* ench -1: any */

typedef struct {
    int item;                  /* -1 any, -2 unknown item (never matches) */
    int has_data, data;
    MinMax count, durability;
    int durability_given;      /* "durability" was there: not MinMaxBounds.UNBOUNDED, so the stack must be damageable */
    EnchPred *ench;
    int ench_count;
    int has_potion;
    char potion[64];
    int nbt_present;
    Nbt *nbt;
} ItemPred;

static int ench_by_name(const char *name) {
    int mod = name ? ench_lookup(name) : -1;    /* a mod's "mod:name" */
    if (mod >= 0) return mod;
    name = strip_ns(name);
    for (int i = 0; i < ench_count(); i++) {
        int id = ench_id_at(i);
        const char *n = ench_registry_name(id);
        if (n && !strcmp(n, name)) return id;
    }
    return -2;
}

/* the first thing parse_advancement could not read (ItemPredicate.deserialize's JsonSyntaxException) */
static char g_parse_error[160];

/* new ResourceLocation(name).toString(): "minecraft" for a missing namespace, both halves lower-cased */
static void rl_string(const char *name, char *out, size_t n) {
    char tmp[160];
    norm_id(name ? name : "", tmp, sizeof tmp);
    size_t k = 0;
    for (; tmp[k] && k + 1 < n; k++) out[k] = (char)tolower((unsigned char)tmp[k]);
    if (n) out[k] = 0;
}

static void item_pred_parse(ItemPred *ip, const JVal *v) {
    memset(ip, 0, sizeof *ip);
    ip->item = -1;
    if (!v || v->type != J_OBJ) return;
    ip->count = mm_parse(json_get(v, "count"));
    /* MinMaxBounds.deserialize returns the UNBOUNDED singleton only for a missing or null value, and test() compares
     * by identity: "durability": {} bounds nothing but still asks for isItemStackDamageable */
    const JVal *dur = json_get(v, "durability");
    ip->durability = mm_parse(dur);
    ip->durability_given = dur && dur->type != J_NULL;
    JVal *d = json_get(v, "data");
    if (d && d->type == J_NUM) { ip->has_data = 1; ip->data = (int)d->num; }
    ip->nbt = nbt_pred_parse(json_get(v, "nbt"), &ip->nbt_present);
    const char *item = json_str(v, "item", NULL);
    if (item) {
        const Item *it = item_by_rl(item);
        char rl[160];
        rl_string(item, rl, sizeof rl);
        if (!it && !g_parse_error[0]) snprintf(g_parse_error, sizeof g_parse_error, "Unknown item id '%s'", rl);
        ip->item = it ? it->id : -2;
    }
    JVal *en = json_get(v, "enchantments");
    if (en && en->type == J_ARR && en->count > 0) {
        ip->ench = xcalloc((size_t)en->count, sizeof(EnchPred));
        ip->ench_count = en->count;
        for (int i = 0; i < en->count; i++) {
            const JVal *e = en->items[i];
            ip->ench[i].ench = -1;
            const char *name = json_str(e, "enchantment", NULL);
            if (name) {
                /* EnchantmentPredicate.deserialize: Enchantment.REGISTRY.getObject(new ResourceLocation(name)) */
                char rl[160];
                rl_string(name, rl, sizeof rl);
                ip->ench[i].ench = ench_by_name(rl);
                if (ip->ench[i].ench == -2 && !g_parse_error[0])
                    snprintf(g_parse_error, sizeof g_parse_error, "Unknown enchantment '%s'", rl);
            }
            ip->ench[i].levels = mm_parse(json_get(e, "levels"));
        }
    }
    const char *potion = json_str(v, "potion", NULL);
    if (potion) {
        /* PotionType.REGISTRY.containsKey(new ResourceLocation(potion)), else "Unknown potion" */
        char rl[160], known[160];
        rl_string(potion, rl, sizeof rl);
        potion_type_canonical(rl, known, sizeof known);
        if (strcmp(known, rl) && !g_parse_error[0]) snprintf(g_parse_error, sizeof g_parse_error, "Unknown potion '%s'", rl);
        ip->has_potion = 1;
        snprintf(ip->potion, sizeof ip->potion, "%s", rl);
    }
}

static void item_pred_free(ItemPred *ip) {
    free(ip->ench);
    nbt_free(ip->nbt);
}

/* EnchantmentHelper.getEnchantments (enchanted books use StoredEnchantments; an emptied stack's getItem() is air) */
static const Nbt *stack_ench_list(const ItemStack *st) {
    if (!st || !st->id || !st->tag) return NULL;
    return nbt_get(st->tag, !stack_empty(st) && st->id == 403 ? "StoredEnchantments" : "ench");
}

static int ench_pred_test(const EnchPred *ep, const ItemStack *st) {
    const Nbt *l = stack_ench_list(st);
    if (ep->ench != -1) {
        int found = 0, lvl = 0;
        for (int i = 0; l && i < l->count; i++)
            if (nbt_int(l->children[i], "id", -1) == ep->ench) { found = 1; lvl = (int)nbt_int(l->children[i], "lvl", 0); }
        return found && mm_test(&ep->levels, (float)lvl);
    }
    for (int i = 0; l && i < l->count; i++)
        if (mm_test(&ep->levels, (float)nbt_int(l->children[i], "lvl", 0))) return 1;
    return 0;
}

/* ItemPredicate.test. An ItemStack that shrink() emptied (ItemPotion's last potion, which CONSUME_ITEM sees after the
 * shrink) is not ItemStack.EMPTY: getItem() and getCount() answer air and 0 and it is not damageable, but getMetadata,
 * getItemDamage, the tag, its enchantments and its potion are still the stack's own. Here that is a stack with an id
 * and a count of 0; an id of 0 is EMPTY itself (no damage, no tag). */
static int item_pred_test(const ItemPred *ip, const ItemStack *st) {
    int empty = stack_empty(st);
    int id = empty ? 0 : st->id;
    int damage = st && st->id ? st->damage : 0;
    const Nbt *tag = st && st->id ? st->tag : NULL;
    if (ip->item == -2) return 0;
    if (ip->item >= 0 && id != ip->item) return 0;
    if (ip->has_data && damage != ip->data) return 0;
    if (!mm_test(&ip->count, (float)(empty ? 0 : st->count))) return 0;
    const Item *it = empty ? NULL : item_by_id(id);
    int max = it ? it->max_damage : 0;
    int unbreakable = !empty && tag && nbt_int(tag, "Unbreakable", 0);
    int damageable = max > 0 && !unbreakable;
    if (ip->durability_given && !damageable) return 0;
    if (!mm_test(&ip->durability, (float)(max - damage))) return 0;
    if (!nbt_pred_test(ip->nbt_present, ip->nbt, tag)) return 0;
    for (int i = 0; i < ip->ench_count; i++)
        if (!ench_pred_test(&ip->ench[i], st)) return 0;
    if (ip->has_potion) {
        char have[64];
        const char *p = tag ? nbt_string(tag, "Potion", NULL) : NULL;
        /* PotionUtils.getPotionFromItem: PotionType.getPotionTypeForName, "empty" for a name it does not know */
        potion_type_canonical(p ? p : "minecraft:empty", have, sizeof have);
        if (strcmp(have, ip->potion)) return 0;
    }
    return 1;
}

/* ================================================================== Location / Distance / MobEffects predicates */
typedef struct {
    MinMax x, y, z;
    int dim;                  /* NO_DIM any */
    int biome;                /* -1 any, -2 unknown */
    char feature[32];
} LocPred;

typedef struct { MinMax x, y, z, horizontal, absolute; } DistPred;

typedef struct { int potion; MinMax amplifier, duration; int ambient, visible; } EffPred;   /* -1 any */
typedef struct { int present; EffPred *e; int count; } EffectsPred;

static int biome_by_name(const char *name) {
    gen_biomes_init();
    /* Biome.REGISTRY: a mod's biome by its registry name */
    if (strchr(name, ':') && strncmp(name, "minecraft:", 10)) {
        int m = gen_biome_mod_by_registry_name(name);
        return m >= 0 ? m : -2;
    }
    name = strip_ns(name);
    for (int i = 0; i < 256; i++)
        if (gen_biomes[i].valid && gen_biomes[i].reg_name && !strcmp(gen_biomes[i].reg_name, name)) return i;
    return -2;
}

static void loc_pred_parse(LocPred *lp, const JVal *v) {
    memset(lp, 0, sizeof *lp);
    lp->dim = NO_DIM;
    lp->biome = -1;
    if (!v || v->type != J_OBJ) return;
    JVal *pos = json_get(v, "position");
    if (pos) {
        lp->x = mm_parse(json_get(pos, "x"));
        lp->y = mm_parse(json_get(pos, "y"));
        lp->z = mm_parse(json_get(pos, "z"));
    }
    const char *d = json_str(v, "dimension", NULL);
    if (d) lp->dim = dim_by_name(d);
    const char *f = json_str(v, "feature", NULL);
    if (f) snprintf(lp->feature, sizeof lp->feature, "%s", f);
    const char *b = json_str(v, "biome", NULL);
    if (b) {
        lp->biome = biome_by_name(b);
        /* LocationPredicate.deserialize: JsonSyntaxException, so the advancement is not loaded */
        if (lp->biome == -2 && !g_parse_error[0]) snprintf(g_parse_error, sizeof g_parse_error, "Unknown biome '%s'", b);
    }
}

/* ChunkProviderServer.isInsideStructure -> IChunkGenerator.isInsideStructure -> MapGenStructure.isInsideStructure:
 * a structure start one of whose components contains the position (getStructureAt), asked of the generator of the
 * world the player is in (an overworld with structures off, or a flat world without that structure, has none).
 *
 * This used to count characteristic blocks around the position, because the start boxes were not reachable from
 * here. They are now (structs_position_in_structure), and the old heuristic granted the advancement for any
 * build made of the right blocks: standing inside a hand-made end portal ring put six end_portal_frame blocks in
 * the 7x7x7 box and earned "Eye Spy" without a stronghold anywhere near. Stone brick did the same, and Fortress /
 * EndCity had the same flaw with nether brick and purpur. */
static int inside_feature(World *w, const char *feature, int x, int y, int z) {
    if (!w || !w->generator) return 0;
    return structs_inside_structure(w->generator, w, feature, x, y, z);
}

static int loc_pred_test(const LocPred *lp, World *w, float x, float y, float z) {
    if (!mm_test(&lp->x, x) || !mm_test(&lp->y, y) || !mm_test(&lp->z, z)) return 0;
    if (lp->dim != NO_DIM && (!w || lp->dim != w->dimension)) return 0;
    int bx = (int)floor(x), by = (int)floor(y), bz = (int)floor(z);
    if (lp->biome != -1) {
        if (lp->biome == -2 || !w || world_get_biome(w, bx, bz) != lp->biome) return 0;
    }
    if (lp->feature[0] && (!w || !inside_feature(w, lp->feature, bx, by, bz))) return 0;
    return 1;
}

static void dist_pred_parse(DistPred *dp, const JVal *v) {
    memset(dp, 0, sizeof *dp);
    if (!v || v->type != J_OBJ) return;
    dp->x = mm_parse(json_get(v, "x"));
    dp->y = mm_parse(json_get(v, "y"));
    dp->z = mm_parse(json_get(v, "z"));
    dp->horizontal = mm_parse(json_get(v, "horizontal"));
    dp->absolute = mm_parse(json_get(v, "absolute"));
}

static int dist_pred_test(const DistPred *dp, double x0, double y0, double z0, double x1, double y1, double z1) {
    float f = (float)(x0 - x1), f2 = (float)(y0 - y1), f3 = (float)(z0 - z1);
    if (!(mm_test(&dp->x, fabsf(f)) && mm_test(&dp->y, fabsf(f2)) && mm_test(&dp->z, fabsf(f3)))) return 0;
    if (!mm_test_sq(&dp->horizontal, (double)(f * f + f3 * f3))) return 0;
    return mm_test_sq(&dp->absolute, (double)(f * f + f2 * f2 + f3 * f3));
}

static int tri_bool(const JVal *o, const char *key) {
    JVal *v = json_get(o, key);
    return v && v->type == J_BOOL ? v->boolean : -1;
}

static void effects_pred_parse(EffectsPred *ep, const JVal *v) {
    memset(ep, 0, sizeof *ep);
    if (!v || v->type == J_NULL) return;
    ep->present = 1;
    if (v->type != J_OBJ) return;
    ep->e = xcalloc((size_t)(v->count ? v->count : 1), sizeof(EffPred));
    for (int i = 0; i < v->count; i++) {
        EffPred *e = &ep->e[ep->count++];
        /* Potion.REGISTRY.getObject: a mod's potion too, whose number may be 0 (luareg) */
        char full[160];
        snprintf(full, sizeof full, "%s%s", strchr(v->keys[i], ':') ? "" : "minecraft:", v->keys[i]);
        if (!potion_lookup(full, &e->potion)) { log_warn("advancements: unknown effect '%s'", v->keys[i]); e->potion = -2; }
        e->amplifier = mm_parse(json_get(v->items[i], "amplifier"));
        e->duration = mm_parse(json_get(v->items[i], "duration"));
        e->ambient = tri_bool(v->items[i], "ambient");
        e->visible = tri_bool(v->items[i], "visible");
    }
}

static int effects_pred_test(const EffectsPred *ep, Entity *e) {
    if (!ep->present) return 1;
    if (!e || !entity_is_living(e)) return 0;
    for (int i = 0; i < ep->count; i++) {
        const EffPred *p = &ep->e[i];
        const Effect *found = NULL;
        for (int k = 0; e->lv && k < e->lv->effect_count; k++)
            if (e->lv->effects[k].potion == p->potion) found = &e->lv->effects[k];
        if (!found) return 0;
        if (!mm_test(&p->amplifier, (float)found->amplifier)) return 0;
        if (!mm_test(&p->duration, (float)found->duration)) return 0;
        if (p->ambient >= 0 && p->ambient != (found->ambient != 0)) return 0;
        if (p->visible >= 0 && p->visible != (found->particles != 0)) return 0;
    }
    return 1;
}

/* ================================================================== EntityPredicate / Damage predicates */
typedef struct {
    int present;
    char type[64];            /* "" any */
    DistPred distance;
    LocPred location;
    EffectsPred effects;
    int nbt_present;
    Nbt *nbt;
} EntityPred;

static void entity_pred_parse(EntityPred *ep, const JVal *v) {
    memset(ep, 0, sizeof *ep);
    loc_pred_parse(&ep->location, NULL);
    if (!v || v->type == J_NULL) return;
    ep->present = 1;
    if (v->type != J_OBJ) return;
    const char *type = json_str(v, "type", NULL);
    if (type) {
        norm_id(type, ep->type, sizeof ep->type);
        if (strcmp(ep->type, "minecraft:player") && !entity_type_by_name(ep->type))
            log_warn("advancements: unknown entity type '%s'", type);
    }
    dist_pred_parse(&ep->distance, json_get(v, "distance"));
    loc_pred_parse(&ep->location, json_get(v, "location"));
    effects_pred_parse(&ep->effects, json_get(v, "effects"));
    ep->nbt = nbt_pred_parse(json_get(v, "nbt"), &ep->nbt_present);
}

static void entity_pred_free(EntityPred *ep) {
    free(ep->effects.e);
    nbt_free(ep->nbt);
}

/* CommandBase.entityToNBT */
static Nbt *entity_nbt(Entity *e) {
    if (e->kind == ENT_PLAYER && e->player) return player_save(e->player, "");
    return entity_to_nbt(e, "");
}

static int entity_pred_test(const EntityPred *ep, Player *p, Entity *e) {
    if (!ep->present) return 1;
    if (!e) return 0;
    if (ep->type[0] && strcmp(entity_type_name(e), ep->type)) return 0;
    if (!dist_pred_test(&ep->distance, p->e.posX, p->e.posY, p->e.posZ, e->posX, e->posY, e->posZ)) return 0;
    if (!loc_pred_test(&ep->location, p->e.world, (float)e->posX, (float)e->posY, (float)e->posZ)) return 0;
    if (!effects_pred_test(&ep->effects, e)) return 0;
    if (ep->nbt_present) {
        Nbt *t = entity_nbt(e);
        int ok = nbt_pred_test(1, ep->nbt, t);
        nbt_free(t);
        if (!ok) return 0;
    }
    return 1;
}

typedef struct {
    int present;
    int flag[7];              /* is_projectile, is_explosion, bypasses_armor, bypasses_invulnerability, bypasses_magic,
                               * is_fire, is_magic (-1 any) */
    EntityPred direct, source;
} DmgSrcPred;

static const char *const DS_KEYS[7] = {"is_projectile", "is_explosion", "bypasses_armor", "bypasses_invulnerability",
                                       "bypasses_magic", "is_fire", "is_magic"};
static const unsigned DS_BITS[7] = {DS_PROJECTILE, DS_EXPLOSION, DS_UNBLOCKABLE, DS_CREATIVE, DS_ABSOLUTE, DS_FIRE, DS_MAGIC};

static void dmgsrc_pred_parse(DmgSrcPred *dp, const JVal *v) {
    memset(dp, 0, sizeof *dp);
    for (int i = 0; i < 7; i++) dp->flag[i] = -1;
    entity_pred_parse(&dp->direct, NULL);
    entity_pred_parse(&dp->source, NULL);
    if (!v || v->type == J_NULL) return;
    dp->present = 1;
    for (int i = 0; i < 7; i++) dp->flag[i] = tri_bool(v, DS_KEYS[i]);
    entity_pred_parse(&dp->direct, json_get(v, "direct_entity"));
    entity_pred_parse(&dp->source, json_get(v, "source_entity"));
}

static int dmgsrc_pred_test(const DmgSrcPred *dp, Player *p, const DamageSource *s) {
    if (!dp->present) return 1;
    unsigned flags = s ? s->flags : 0;
    /* DamageSource.isExplosion also covers the named explosion sources */
    if (s && (s->type == DMG_EXPLOSION_PLAYER || (s->name && !strncmp(s->name, "explosion", 9)))) flags |= DS_EXPLOSION;
    for (int i = 0; i < 7; i++)
        if (dp->flag[i] >= 0 && dp->flag[i] != ((flags & DS_BITS[i]) != 0)) return 0;
    if (!entity_pred_test(&dp->direct, p, s ? s->immediate : NULL)) return 0;
    return entity_pred_test(&dp->source, p, s ? s->source : NULL);
}

typedef struct {
    int present;
    MinMax dealt, taken;
    EntityPred source;
    int blocked;              /* -1 any */
    DmgSrcPred type;
} DamagePred;

static void damage_pred_parse(DamagePred *dp, const JVal *v) {
    memset(dp, 0, sizeof *dp);
    dp->blocked = -1;
    entity_pred_parse(&dp->source, NULL);
    dmgsrc_pred_parse(&dp->type, NULL);
    if (!v || v->type == J_NULL) return;
    dp->present = 1;
    dp->dealt = mm_parse(json_get(v, "dealt"));
    dp->taken = mm_parse(json_get(v, "taken"));
    dp->blocked = tri_bool(v, "blocked");
    entity_pred_parse(&dp->source, json_get(v, "source_entity"));
    dmgsrc_pred_parse(&dp->type, json_get(v, "type"));
}

static int damage_pred_test(const DamagePred *dp, Player *p, const DamageSource *s, float dealt, float taken, int blocked) {
    if (!dp->present) return 1;
    if (!mm_test(&dp->dealt, dealt) || !mm_test(&dp->taken, taken)) return 0;
    if (!entity_pred_test(&dp->source, p, s ? s->source : NULL)) return 0;
    if (dp->blocked >= 0 && dp->blocked != (blocked != 0)) return 0;
    return dmgsrc_pred_test(&dp->type, p, s);
}

/* block + state properties (EnterBlockTrigger / PlacedBlockTrigger) */
typedef struct { int block; int prop_count; char **prop_names, **prop_values; } BlockPred;   /* block -1 any, -2 unknown */

static void block_pred_parse(BlockPred *bp, const JVal *cond) {
    memset(bp, 0, sizeof *bp);
    bp->block = -1;
    const char *name = json_str(cond, "block", NULL);
    if (name) {
        const Block *b = block_by_name(name);
        if (!b) log_warn("advancements: unknown block '%s'", name);
        bp->block = b ? b->id : -2;
    }
    JVal *st = json_get(cond, "state");
    if (st && st->type == J_OBJ && st->count > 0) {
        bp->prop_names = xcalloc((size_t)st->count, sizeof(char *));
        bp->prop_values = xcalloc((size_t)st->count, sizeof(char *));
        for (int i = 0; i < st->count; i++) {
            bp->prop_names[i] = xstrdup(st->keys[i]);
            const JVal *val = st->items[i];
            char buf[32];
            if (val->type == J_STR) snprintf(buf, sizeof buf, "%s", val->str);
            else if (val->type == J_BOOL) snprintf(buf, sizeof buf, "%s", val->boolean ? "true" : "false");
            else if (val->type == J_NUM) snprintf(buf, sizeof buf, "%d", (int)val->num);
            else buf[0] = 0;
            bp->prop_values[i] = xstrdup(buf);
            bp->prop_count++;
        }
    }
}

static void block_pred_free(BlockPred *bp) {
    for (int i = 0; i < bp->prop_count; i++) { free(bp->prop_names[i]); free(bp->prop_values[i]); }
    free(bp->prop_names);
    free(bp->prop_values);
}

static int block_pred_test(const BlockPred *bp, BState s) {
    if (bp->block == -2) return 0;
    if (bp->block >= 0 && BS_ID(s) != bp->block) return 0;
    const Block *b = bs_block(s);
    for (int i = 0; i < bp->prop_count; i++) {
        const Property *prop = NULL;
        for (int k = 0; k < b->prop_count; k++) if (!strcmp(b->props[k]->name, bp->prop_names[i])) prop = b->props[k];
        const char *have = prop ? bs_value_name(s, prop) : NULL;
        if (!have || strcmp(have, bp->prop_values[i])) return 0;
    }
    return 1;
}

/* ================================================================== trigger instances */
/* The entity, damage, location, distance and effect predicates of a trigger instance: some 3.5 KB, which only the
 * criteria of the triggers that read them have (a killed or bred entity, a location, a dimension's entry point...).
 * The other criteria - most of them recipe_unlocked and inventory_changed, a thousand of the vanilla registry's -
 * share one AdvCondMore that says "any" to everything (cond_more_none), as a parse of no JSON would have. */
typedef struct AdvCondMore {
    EntityPred entity, parent, partner, child, zombie, villager;
    DmgSrcPred killing_blow;
    DamagePred damage;
    LocPred location, entered, exited;
    DistPred distance;
    EffectsPred effects;
} AdvCondMore;

struct AdvConditions {
    ItemPred item;
    ItemPred *items;
    int item_count;
    MinMax occupied, full, empty;
    MinMax levels, level, durability, delta, duration, distance_mm;
    AdvCondMore *m;            /* &g_cond_none unless the conditions have one of its keys */
    BlockPred block;
    int from_dim, to_dim;
    char recipe[112];
    int has_potion;
    char potion[64];
};

static const struct { const char *name; AdvTrigger t; } TRIGGER_NAMES[] = {
    {"impossible", TRIG_IMPOSSIBLE}, {"player_killed_entity", TRIG_PLAYER_KILLED_ENTITY},
    {"entity_killed_player", TRIG_ENTITY_KILLED_PLAYER}, {"enter_block", TRIG_ENTER_BLOCK},
    {"inventory_changed", TRIG_INVENTORY_CHANGED}, {"recipe_unlocked", TRIG_RECIPE_UNLOCKED},
    {"player_hurt_entity", TRIG_PLAYER_HURT_ENTITY}, {"entity_hurt_player", TRIG_ENTITY_HURT_PLAYER},
    {"enchanted_item", TRIG_ENCHANTED_ITEM}, {"brewed_potion", TRIG_BREWED_POTION},
    {"construct_beacon", TRIG_CONSTRUCT_BEACON}, {"used_ender_eye", TRIG_USED_ENDER_EYE},
    {"summoned_entity", TRIG_SUMMONED_ENTITY}, {"bred_animals", TRIG_BRED_ANIMALS}, {"location", TRIG_LOCATION},
    {"slept_in_bed", TRIG_SLEPT_IN_BED}, {"cured_zombie_villager", TRIG_CURED_ZOMBIE_VILLAGER},
    {"villager_trade", TRIG_VILLAGER_TRADE}, {"item_durability_changed", TRIG_ITEM_DURABILITY_CHANGED},
    {"levitation", TRIG_LEVITATION}, {"changed_dimension", TRIG_CHANGED_DIMENSION}, {"tick", TRIG_TICK},
    {"tame_animal", TRIG_TAME_ANIMAL}, {"placed_block", TRIG_PLACED_BLOCK}, {"consume_item", TRIG_CONSUME_ITEM},
    {"effects_changed", TRIG_EFFECTS_CHANGED}, {"used_totem", TRIG_USED_TOTEM}, {"nether_travel", TRIG_NETHER_TRAVEL},
};

static AdvTrigger trigger_by_name(const char *s) {
    s = strip_ns(s);
    for (size_t i = 0; s && i < sizeof TRIGGER_NAMES / sizeof TRIGGER_NAMES[0]; i++)
        if (!strcmp(TRIGGER_NAMES[i].name, s)) return TRIGGER_NAMES[i].t;
    return TRIG_UNKNOWN;
}

/* AdvCondMore's predicates parsed from c's keys (none of them: "any") */
static void cond_more_parse(AdvCondMore *m, AdvTrigger t, const JVal *c) {
    if (t != TRIG_USED_ENDER_EYE) dist_pred_parse(&m->distance, json_get(c, "distance"));
    else dist_pred_parse(&m->distance, NULL);
    entity_pred_parse(&m->entity, json_get(c, "entity"));
    entity_pred_parse(&m->parent, json_get(c, "parent"));
    entity_pred_parse(&m->partner, json_get(c, "partner"));
    entity_pred_parse(&m->child, json_get(c, "child"));
    entity_pred_parse(&m->zombie, json_get(c, "zombie"));
    entity_pred_parse(&m->villager, json_get(c, "villager"));
    dmgsrc_pred_parse(&m->killing_blow, json_get(c, "killing_blow"));
    damage_pred_parse(&m->damage, json_get(c, "damage"));
    if (c && (t == TRIG_LOCATION || t == TRIG_SLEPT_IN_BED)) loc_pred_parse(&m->location, c);   /* PositionTrigger */
    else loc_pred_parse(&m->location, json_get(c, "location"));
    loc_pred_parse(&m->entered, json_get(c, "entered"));
    loc_pred_parse(&m->exited, json_get(c, "exited"));
    effects_pred_parse(&m->effects, json_get(c, "effects"));
}

/* the shared "any" AdvCondMore; made by advancements_init, before any thread but the main one loads a registry */
static AdvCondMore g_cond_none;
static int g_cond_none_ready;
static AdvCondMore *cond_more_none(void) {
    if (!g_cond_none_ready) {
        cond_more_parse(&g_cond_none, TRIG_UNKNOWN, NULL);
        g_cond_none_ready = 1;
    }
    return &g_cond_none;
}

/* whether c has a key cond_more_parse reads for trigger t */
static int cond_needs_more(AdvTrigger t, const JVal *c) {
    static const char *const KEYS[] = {"entity", "parent", "partner", "child", "zombie", "villager", "killing_blow",
                                       "damage", "location", "entered", "exited", "effects"};
    if (!c || c->type != J_OBJ) return 0;
    if (t == TRIG_LOCATION || t == TRIG_SLEPT_IN_BED) return 1;
    if (t != TRIG_USED_ENDER_EYE && json_get(c, "distance")) return 1;
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (json_get(c, KEYS[i])) return 1;
    return 0;
}

static AdvConditions *cond_parse(AdvTrigger t, const JVal *c) {
    AdvConditions *ac = xcalloc(1, sizeof *ac);
    const JVal *none = NULL;
    item_pred_parse(&ac->item, none);
    if (cond_needs_more(t, c)) {
        ac->m = xmalloc(sizeof *ac->m);
        cond_more_parse(ac->m, t, c);
    } else {
        ac->m = cond_more_none();
    }
    block_pred_parse(&ac->block, none);
    ac->from_dim = ac->to_dim = NO_DIM;
    if (!c || c->type != J_OBJ) return ac;
    item_pred_parse(&ac->item, json_get(c, "item"));
    JVal *items = json_get(c, "items");
    if (items && items->type == J_ARR && items->count > 0) {
        ac->items = xcalloc((size_t)items->count, sizeof(ItemPred));
        ac->item_count = items->count;
        for (int i = 0; i < items->count; i++) item_pred_parse(&ac->items[i], items->items[i]);
    }
    JVal *slots = json_get(c, "slots");
    if (slots) {
        ac->occupied = mm_parse(json_get(slots, "occupied"));
        ac->full = mm_parse(json_get(slots, "full"));
        ac->empty = mm_parse(json_get(slots, "empty"));
    }
    ac->levels = mm_parse(json_get(c, "levels"));
    ac->level = mm_parse(json_get(c, "level"));
    ac->durability = mm_parse(json_get(c, "durability"));
    ac->delta = mm_parse(json_get(c, "delta"));
    ac->duration = mm_parse(json_get(c, "duration"));
    if (t == TRIG_USED_ENDER_EYE) ac->distance_mm = mm_parse(json_get(c, "distance"));
    block_pred_parse(&ac->block, c);
    const char *s;
    if ((s = json_str(c, "from", NULL))) ac->from_dim = dim_by_name(s);
    if ((s = json_str(c, "to", NULL))) ac->to_dim = dim_by_name(s);
    if ((s = json_str(c, "recipe", NULL))) norm_id(s, ac->recipe, sizeof ac->recipe);
    if ((s = json_str(c, "potion", NULL))) { ac->has_potion = 1; norm_id(s, ac->potion, sizeof ac->potion); }
    return ac;
}

static void cond_free(AdvConditions *ac) {
    if (!ac) return;
    item_pred_free(&ac->item);
    for (int i = 0; i < ac->item_count; i++) item_pred_free(&ac->items[i]);
    free(ac->items);
    if (ac->m && ac->m != &g_cond_none) {
        AdvCondMore *m = ac->m;
        entity_pred_free(&m->entity); entity_pred_free(&m->parent); entity_pred_free(&m->partner);
        entity_pred_free(&m->child); entity_pred_free(&m->zombie); entity_pred_free(&m->villager);
        entity_pred_free(&m->killing_blow.direct); entity_pred_free(&m->killing_blow.source);
        entity_pred_free(&m->damage.source); entity_pred_free(&m->damage.type.direct); entity_pred_free(&m->damage.type.source);
        free(m->effects.e);
        free(m);
    }
    block_pred_free(&ac->block);
    free(ac);
}

/* ================================================================== registry */
typedef struct { Advancement *a; int ci; } Listener;
typedef struct { int result_id, result_data; char name[112]; } RecipeInfo;

/* AdvancementManager / AdvancementList: the server's, one per process as vanilla's static ADVANCEMENT_LIST is.
 * WorldServer.init of the overworld makes it from <world>/data/advancements (advancements_server_open) and /reload
 * makes it again (advancements_reload); before a world opens, and in the tests, it holds the built-in and the mods'
 * advancements only (Bootstrap's new AdvancementManager(null)). Only the thread that runs the server reads it: the
 * client has its own list (C, below), which SPacketAdvancementInfo builds. */
static struct {
    int loaded;
    unsigned generation;       /* bumped by every load: a PlayerAdvancements made for an older list starts over */
    char dir[1200];            /* the world's data/advancements, "" for none */
    int read_only;             /* a world that is not written to: its folder is not made */
    Advancement **list;        /* in the order loadAdvancements added them (Advancement.index) */
    int count;
    Advancement **values;      /* AdvancementList.advancements.values(): that HashMap's iteration order */
    Advancement **roots;       /* all roots (with and without display) in AdvancementList order */
    int root_count;
    StrMap by_id;
    Listener *listeners[TRIG_COUNT];
    int listener_count[TRIG_COUNT];
    RecipeInfo *recipes;       /* recipes named by recipe_unlocked criteria / rewards */
    int recipe_count;
    int criterion_count;       /* criteria over the whole registry; every Advancement owns [crit_base, +count) */
} R;

/* ---- PlayerAdvancements and RecipeBookServer, per player -----------------------------------------------------
 * The registry above is read-only once it is loaded and is shared; the progress is not. One of each of these
 * belongs to every player the integrated or dedicated server serves, hung off that player's ServerProgress
 * (server.h), and one more (PR_local / BK_local) to a player no server serves - the tests' - and to the client's
 * recipe book. Everything that reads or writes progress takes the set it works on, so nothing is ever swapped and
 * a served player's progress stays on the server's thread. */

typedef struct AdvProgress {
    uint8_t *obtained;         /* AdvancementProgress: one byte per registry criterion index */
    int64_t *time;             /* CriterionProgress.obtainingDate, unix seconds */
    unsigned generation;       /* the registry these are sized for (progress_size) */
    /* PlayerAdvancements. progress is a LinkedHashMap: rank is an advancement's place in it, -1 while it has no
     * entry; visible; visibilityChanged and progressChanged, LinkedHashSets: registry indices in insertion order */
    int *rank;
    int next_rank;
    uint8_t *visible;
    int *vis_changed, vis_changed_n;
    uint8_t *in_vis_changed;
    int *prog_changed, prog_changed_n;
    uint8_t *in_prog_changed;
    int first_packet;          /* isFirstPacket */
    int last_tab;              /* lastSelectedTab: a registry index, -1 for none */
    int dirty;
    /* the per-player session tracker: what the last tick saw, so this one can tell what changed */
    Player *player;
    int dimension;
    uint32_t inv_hash; int have_inv;
    uint32_t eff_hash;
    double last_x, last_y, last_z;
    int have_nether; double nether_x, nether_y, nether_z;
    int levitating; double lev_x, lev_y, lev_z; int lev_since;
    int sleeping;
} AdvProgress;

typedef struct RecipeBookState {
    StrMap unlocked;           /* RecipeBook.recipes */
    StrMap new_recipes;        /* RecipeBook.newRecipes (value non-NULL = new) */
    int gui_open, filtering;   /* RecipeBook.isGuiOpen / isFilteringCraftable */
    char **pending;            /* unlocked since the last SPacketRecipeBook ADD (served players only) */
    int pending_count;
} RecipeBookState;

static AdvProgress PR_local;
static RecipeBookState BK_local;

static void progress_size(AdvProgress *pr);
static char *adv_progress_to_json_of(AdvProgress *pr);

/* the progress / recipe book of a player: its own when the server serves it, the local one otherwise */
static AdvProgress *progress_for(Player *p) {
    ServerProgress *sp = p ? server_player_progress(&p->e) : NULL;
    if (!sp) { progress_size(&PR_local); return &PR_local; }
    if (!sp->adv) sp->adv = xcalloc(1, sizeof(AdvProgress));
    progress_size(sp->adv);
    return sp->adv;
}

static RecipeBookState *book_for(Player *p) {
    ServerProgress *sp = p ? server_player_progress(&p->e) : NULL;
    if (!sp) return &BK_local;
    if (!sp->book) sp->book = xcalloc(1, sizeof(RecipeBookState));
    return sp->book;
}

#define CRIT(pr, a, ci) ((pr)->obtained[(a)->crit_base + (ci)])
#define CRIT_TIME(pr, a, ci) ((pr)->time[(a)->crit_base + (ci)])
/* a criterion's progress: the PlayerAdvancements' for one of the server's advancements, the one its packet said for
 * one of the client's (pr is not read then) */
#define GOT(pr, a, ci) ((a)->client ? (a)->got[ci] : CRIT(pr, a, ci))

/* ResourceLocation.hashCode: 31 * namespace.hashCode() + path.hashCode() ("minecraft" when the id names none) */
int32_t adv_rl_hash(const char *id) {
    const char *colon = strchr(id, ':');
    char ns[112];
    snprintf(ns, sizeof ns, "%.*s", colon ? (int)(colon - id) : 0, id);
    return (int32_t)(31u * (uint32_t)java_string_hash(ns[0] ? ns : "minecraft") +
                     (uint32_t)java_string_hash(colon ? colon + 1 : id));
}

/* the iteration order of a java.util.HashMap<ResourceLocation, ?> the ids were put into in this order: perm[k] is
 * the index of its k-th entry (a bin Java 8 turns into a tree orders by the id text) */
static void rl_hashmap_order(const char *const *ids, int n, int *perm) {
    if (n <= 0) return;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
    for (int i = 0; i < n; i++) h[i] = adv_rl_hash(ids[i]);
    java_hashmap_order_keys(h, ids, n, perm);
    free(h);
}

/* the same for advancements: list reordered in place */
static void adv_hashmap_order(Advancement **list, int n) {
    if (n <= 1) return;
    const char **ids = xmalloc(sizeof(char *) * (size_t)n);
    int *perm = xmalloc(sizeof(int) * (size_t)n);
    Advancement **tmp = xmalloc(sizeof(Advancement *) * (size_t)n);
    for (int i = 0; i < n; i++) ids[i] = list[i]->id;
    rl_hashmap_order(ids, n, perm);
    for (int i = 0; i < n; i++) tmp[i] = list[perm[i]];
    memcpy(list, tmp, sizeof(Advancement *) * (size_t)n);
    free(ids); free(perm); free(tmp);
}

/* new HashMap<>(map) of a map iterated in list's order: a table of tableSizeFor(size / 0.75 + 1) that never resizes
 * while the entries go in, so each bin keeps the order they came in. list is reordered in place. */
static void adv_hashmap_copy_order(Advancement **list, int n) {
    if (n <= 1) return;
    int t = (int)((float)n / 0.75f + 1.0f), cap = 1;
    while (cap < t) cap <<= 1;
    int *start = xcalloc((size_t)cap + 1, sizeof(int));
    uint32_t *b = xmalloc(sizeof(uint32_t) * (size_t)n);
    Advancement **tmp = xmalloc(sizeof(Advancement *) * (size_t)n);
    for (int i = 0; i < n; i++) {
        uint32_t h = (uint32_t)adv_rl_hash(list[i]->id);
        b[i] = (h ^ h >> 16) & (uint32_t)(cap - 1);
        start[b[i] + 1]++;
    }
    for (int k = 0; k < cap; k++) start[k + 1] += start[k];
    for (int i = 0; i < n; i++) tmp[start[b[i]]++] = list[i];
    memcpy(list, tmp, sizeof(Advancement *) * (size_t)n);
    free(start); free(b); free(tmp);
}

typedef struct { Advancement *a; char parent[112]; } Pending;

typedef struct { char **paths; int count, cap; } PathList;
static void collect_path(void *ctx, const char *path) {
    PathList *l = ctx;
    size_t n = strlen(path);
    if (n < 5 || strcmp(path + n - 5, ".json")) return;
    if (l->count == l->cap) { l->cap = l->cap ? l->cap * 2 : 256; l->paths = xrealloc(l->paths, sizeof(char *) * (size_t)l->cap); }
    l->paths[l->count++] = xstrdup(path);
}

static void add_child(Advancement *parent, Advancement *child) {
    parent->children = xrealloc(parent->children, sizeof(Advancement *) * (size_t)(parent->child_count + 1));
    parent->children[parent->child_count++] = child;
}

static int criterion_index(const Advancement *a, const char *name) {
    for (int i = 0; i < a->criteria_count; i++) if (!strcmp(a->criteria[i].name, name)) return i;
    return -1;
}

static const char *frame_names[3] = {"task", "challenge", "goal"};

/* Advancement.Builder.deserialize; returns NULL on errors (vanilla skips the file) */
static Advancement *parse_advancement(const char *id, JVal *root, char *parent_out, size_t parent_n) {
    parent_out[0] = 0;
    /* JsonUtils.getJsonObject(element, "advancement") / getJsonObject(json, "criteria"), and then the empty map */
    if (!root || root->type != J_OBJ) {
        if (!g_parse_error[0]) snprintf(g_parse_error, sizeof g_parse_error, "Expected advancement to be a JsonObject");
        return NULL;
    }
    JVal *crit = json_get(root, "criteria");
    if (!crit || crit->type != J_OBJ || crit->count == 0) {
        if (!g_parse_error[0])
            snprintf(g_parse_error, sizeof g_parse_error, "%s", !crit ? "Missing criteria, expected to find a JsonObject" :
                     crit->type != J_OBJ ? "Expected criteria to be a JsonObject" : "Advancement criteria cannot be empty");
        return NULL;
    }
    Advancement *a = xcalloc(1, sizeof *a);
    snprintf(a->id, sizeof a->id, "%s", id);
    const char *parent = json_str(root, "parent", NULL);
    if (parent) norm_id(parent, parent_out, parent_n);
    JVal *disp = json_get(root, "display");
    if (disp && disp->type == J_OBJ) {
        a->has_display = 1;
        a->title = json_get(disp, "title");
        a->description = json_get(disp, "description");
        JVal *icon = json_get(disp, "icon");
        const char *item = json_str(icon, "item", NULL);
        const Item *it = item ? item_by_rl(item) : NULL;
        /* DisplayInfo.deserializeIcon -> JsonUtils.getItem throws: the advancement is not loaded */
        if (item && !it && !g_parse_error[0])
            snprintf(g_parse_error, sizeof g_parse_error, "Expected item to be an item, was unknown string '%s'", item);
        a->icon = stack_make(it ? it->id : 1, 1, (int)json_num(icon, "data", 0));
        const char *bg = json_str(disp, "background", NULL);
        if (bg) snprintf(a->background, sizeof a->background, "%s", strip_ns(bg));
        const char *frame = json_str(disp, "frame", "task");
        for (int i = 0; i < 3; i++) if (!strcmp(frame, frame_names[i])) a->frame = (AdvFrame)i;
        a->show_toast = json_bool(disp, "show_toast", 1);
        a->announce_to_chat = json_bool(disp, "announce_to_chat", 1);
        a->hidden = json_bool(disp, "hidden", 0);
    }
    a->criteria_count = crit->count;
    a->criteria = xcalloc((size_t)crit->count, sizeof(AdvCriterion));
    /* Criterion.criteriaFromJson fills a HashMap: the criteria are kept in its iteration order, which is the order
     * Advancement.Builder.writeTo sends them in and the order of the requirements when the file gives none */
    int *cperm = xmalloc(sizeof(int) * (size_t)crit->count);
    {
        int32_t *ch = xmalloc(sizeof(int32_t) * (size_t)crit->count);
        for (int i = 0; i < crit->count; i++) ch[i] = java_string_hash(crit->keys[i]);
        java_hashmap_order_keys(ch, (const char *const *)crit->keys, crit->count, cperm);
        free(ch);
    }
    for (int i = 0; i < crit->count; i++) {
        AdvCriterion *c = &a->criteria[i];
        int src = cperm[i];
        c->name = xstrdup(crit->keys[src]);
        const char *trig = json_str(crit->items[src], "trigger", "");
        c->trigger = trigger_by_name(trig);
        if (c->trigger == TRIG_UNKNOWN && strchr(trig, ':') && strncmp(trig, "minecraft:", 10) &&
            g_adv_trigger_known_hook && g_adv_trigger_known_hook(trig) == 0 && !g_parse_error[0]) {
            /* a Lua mod's namespace and no trigger of that name registered (luareg): CriteriaTriggers.get is null */
            snprintf(g_parse_error, sizeof g_parse_error, "Invalid criterion trigger: %s", trig);
        } else if (c->trigger == TRIG_UNKNOWN && strchr(trig, ':') && strncmp(trig, "minecraft:", 10)) {
            /* a mod's own trigger: its code tests the conditions and grants the criterion (the Forge layer) */
            JVal *cj = json_get(crit->items[src], "conditions");
            c->mod_trigger = xstrdup(trig);
            c->mod_conditions = cj ? json_to_text(cj) : xstrdup("{}");
        } else if (c->trigger == TRIG_UNKNOWN && !g_parse_error[0]) {
            /* Criterion.criteriaFromJson: CriteriaTriggers.get(...) == null throws, and the advancement is dropped */
            char rl[160];
            snprintf(rl, sizeof rl, "%s%s", strchr(trig, ':') ? "" : "minecraft:", trig);
            snprintf(g_parse_error, sizeof g_parse_error, "Invalid criterion trigger: %s", rl);
        }
        c->cond = cond_parse(c->trigger, json_get(crit->items[src], "conditions"));
    }
    free(cperm);
    JVal *req = json_get(root, "requirements");
    if (req && req->type == J_ARR && req->count > 0) {
        a->requirement_count = req->count;
        a->requirements = xcalloc((size_t)req->count, sizeof(int *));
        a->requirement_len = xcalloc((size_t)req->count, sizeof(int));
        for (int i = 0; i < req->count; i++) {
            const JVal *g = req->items[i];
            int n = g && g->type == J_ARR ? g->count : 0;
            a->requirements[i] = xcalloc((size_t)(n ? n : 1), sizeof(int));
            for (int k = 0; k < n; k++) {
                int ci = g->items[k]->type == J_STR ? criterion_index(a, g->items[k]->str) : -1;
                if (ci < 0) {   /* Advancement.Builder.deserialize throws */
                    if (!g_parse_error[0])
                        snprintf(g_parse_error, sizeof g_parse_error, "Unknown required criterion '%s'",
                                 g->items[k]->type == J_STR ? g->items[k]->str : "");
                } else a->requirements[i][a->requirement_len[i]++] = ci;
            }
        }
    } else {
        a->requirement_count = a->criteria_count;
        a->requirements = xcalloc((size_t)a->criteria_count, sizeof(int *));
        a->requirement_len = xcalloc((size_t)a->criteria_count, sizeof(int));
        for (int i = 0; i < a->criteria_count; i++) {
            a->requirements[i] = xcalloc(1, sizeof(int));
            a->requirements[i][0] = i;
            a->requirement_len[i] = 1;
        }
    }
    JVal *rew = json_get(root, "rewards");
    if (rew && rew->type == J_OBJ) {
        a->reward_experience = (int)json_num(rew, "experience", 0);
        const char *fn = json_str(rew, "function", NULL);
        if (fn) a->reward_function = xstrdup(fn);
        JVal *loot = json_get(rew, "loot"), *rec = json_get(rew, "recipes");
        if (loot && loot->type == J_ARR && loot->count > 0) {
            a->reward_loot = xcalloc((size_t)loot->count, sizeof(char *));
            for (int i = 0; i < loot->count; i++)
                if (loot->items[i]->type == J_STR) a->reward_loot[a->reward_loot_count++] = xstrdup(loot->items[i]->str);
        }
        if (rec && rec->type == J_ARR && rec->count > 0) {
            a->reward_recipes = xcalloc((size_t)rec->count, sizeof(char *));
            for (int i = 0; i < rec->count; i++) {
                if (rec->items[i]->type != J_STR) continue;
                char nm[112];
                norm_id(rec->items[i]->str, nm, sizeof nm);
                a->reward_recipes[a->reward_recipe_count++] = xstrdup(nm);
            }
        }
    }
    return a;
}

/* ---- AdvancementTreeNode ---- */
typedef struct TNode TNode;
struct TNode {
    Advancement *adv;
    TNode *parent, *sibling, *ancestor, *thread;
    int index;
    TNode **children;
    int child_count;
    int x;
    float y, mod, change, shift;
    TNode *all_next;
};
static TNode *tn_all;

static TNode *tn_build(TNode *self, Advancement *a, TNode *prev);

static TNode *tn_new(Advancement *a, TNode *parent, TNode *sibling, int index, int x) {
    TNode *t = xcalloc(1, sizeof *t);
    t->adv = a; t->parent = parent; t->sibling = sibling; t->index = index; t->ancestor = t; t->x = x; t->y = -1.0f;
    t->all_next = tn_all;
    tn_all = t;
    TNode *prev = NULL;
    for (int i = 0; i < a->child_count; i++) prev = tn_build(t, a->children[i], prev);
    return t;
}

static TNode *tn_build(TNode *self, Advancement *a, TNode *prev) {
    if (a->has_display) {
        prev = tn_new(a, self, prev, self->child_count + 1, self->x + 1);
        self->children = xrealloc(self->children, sizeof(TNode *) * (size_t)(self->child_count + 1));
        self->children[self->child_count++] = prev;
    } else {
        for (int i = 0; i < a->child_count; i++) prev = tn_build(self, a->children[i], prev);
    }
    return prev;
}

static TNode *tn_first_child(TNode *t) { return t->thread ? t->thread : t->child_count ? t->children[0] : NULL; }
static TNode *tn_last_child(TNode *t) { return t->thread ? t->thread : t->child_count ? t->children[t->child_count - 1] : NULL; }

static void tn_move_subtree(TNode *self, TNode *other, float f) {
    float f2 = (float)(other->index - self->index);
    if (f2 != 0.0f) {
        other->change -= f / f2;
        self->change += f / f2;
    }
    other->shift += f;
    other->y += f;
    other->mod += f;
}

static TNode *tn_get_ancestor(TNode *self, TNode *node, TNode *def) {
    if (self->ancestor && node->parent)
        for (int i = 0; i < node->parent->child_count; i++)
            if (node->parent->children[i] == self->ancestor) return self->ancestor;
    return def;
}

static TNode *tn_apportion(TNode *self, TNode *def) {
    if (!self->sibling) return def;
    TNode *in_right = self, *out_right = self, *in_left = self->sibling, *out_left = self->parent->children[0];
    float s_ir = self->mod, s_or = self->mod, s_il = in_left->mod, s_ol = out_left->mod;
    while (tn_last_child(in_left) && tn_first_child(in_right)) {
        in_left = tn_last_child(in_left);
        in_right = tn_first_child(in_right);
        out_left = tn_first_child(out_left);
        out_right = tn_last_child(out_right);
        out_right->ancestor = self;
        float f5 = in_left->y + s_il - (in_right->y + s_ir) + 1.0f;
        if (f5 > 0.0f) {
            tn_move_subtree(tn_get_ancestor(in_left, self, def), self, f5);
            s_ir += f5;
            s_or += f5;
        }
        s_il += in_left->mod;
        s_ir += in_right->mod;
        s_ol += out_left->mod;
        s_or += out_right->mod;
    }
    if (tn_last_child(in_left) && !tn_last_child(out_right)) {
        out_right->thread = tn_last_child(in_left);
        out_right->mod += s_il - s_or;
    } else {
        if (tn_first_child(in_right) && !tn_first_child(out_left)) {
            out_left->thread = tn_first_child(in_right);
            out_left->mod += s_ir - s_ol;
        }
        def = self;
    }
    return def;
}

static void tn_execute_shifts(TNode *t) {
    float f = 0.0f, f2 = 0.0f;
    for (int i = t->child_count - 1; i >= 0; i--) {
        TNode *c = t->children[i];
        c->y += f;
        c->mod += f;
        f += c->shift + (f2 += c->change);
    }
}

static void tn_first_walk(TNode *t) {
    if (t->child_count == 0) {
        t->y = t->sibling ? t->sibling->y + 1.0f : 0.0f;
        return;
    }
    TNode *def = NULL;
    for (int i = 0; i < t->child_count; i++) {
        TNode *c = t->children[i];
        tn_first_walk(c);
        def = tn_apportion(c, def ? def : c);
    }
    tn_execute_shifts(t);
    float f = (t->children[0]->y + t->children[t->child_count - 1]->y) / 2.0f;
    if (t->sibling) {
        t->y = t->sibling->y + 1.0f;
        t->mod = t->y - f;
    } else {
        t->y = f;
    }
}

static float tn_second_walk(TNode *t, float f, int n, float f2) {
    t->y += f;
    t->x = n;
    if (t->y < f2) f2 = t->y;
    for (int i = 0; i < t->child_count; i++) f2 = tn_second_walk(t->children[i], f + t->mod, n + 1, f2);
    return f2;
}

static void tn_third_walk(TNode *t, float f) {
    t->y += f;
    for (int i = 0; i < t->child_count; i++) tn_third_walk(t->children[i], f);
}

static void tn_update_position(TNode *t) {
    t->adv->x = (float)t->x;
    t->adv->y = t->y;
    for (int i = 0; i < t->child_count; i++) tn_update_position(t->children[i]);
}

static void layout_root(Advancement *root) {
    tn_all = NULL;
    TNode *t = tn_new(root, NULL, NULL, 1, 0);
    tn_first_walk(t);
    float f = tn_second_walk(t, 0.0f, 0, t->y);
    if (f < 0.0f) tn_third_walk(t, -f);
    tn_update_position(t);
    while (tn_all) {
        TNode *n = tn_all->all_next;
        free(tn_all->children);
        free(tn_all);
        tn_all = n;
    }
}

/* recipe result lookup for unlocking recipes by crafting */
static void register_recipe(const char *name) {
    for (int i = 0; i < R.recipe_count; i++) if (!strcmp(R.recipes[i].name, name)) return;
    RecipeInfo ri;
    memset(&ri, 0, sizeof ri);
    snprintf(ri.name, sizeof ri.name, "%s", name);
    ri.result_id = -1;
    char path[160];
    snprintf(path, sizeof path, "recipes/%s.json", strip_ns(name));
    size_t len;
    char *txt = (char *)assets_load("minecraft", path, &len);
    if (txt) {
        JVal *j = json_parse(txt);
        JVal *res = json_get(j, "result");
        const char *item = json_str(res, "item", NULL);
        const Item *it = item ? item_by_name(item) : NULL;
        if (it) { ri.result_id = it->id; ri.result_data = (int)json_num(res, "data", -1); }
        json_free(j);
        free(txt);
    }
    R.recipes = xrealloc(R.recipes, sizeof(RecipeInfo) * (size_t)(R.recipe_count + 1));
    R.recipes[R.recipe_count++] = ri;
}

static void adv_free_one(Advancement *a) {
    for (int k = 0; k < a->criteria_count; k++) {
        free(a->criteria[k].name);
        cond_free(a->criteria[k].cond);
        free(a->criteria[k].mod_trigger);
        free(a->criteria[k].mod_conditions);
    }
    for (int k = 0; k < a->requirement_count; k++) free(a->requirements[k]);
    for (int k = 0; k < a->reward_loot_count; k++) free(a->reward_loot[k]);
    for (int k = 0; k < a->reward_recipe_count; k++) free(a->reward_recipes[k]);
    free(a->criteria); free(a->requirements); free(a->requirement_len); free(a->reward_loot); free(a->reward_recipes);
    free(a->reward_function);
    free(a->children);
    free(a->got); free(a->got_time);
    stack_free(&a->icon);
    json_free(a->json);
    free(a);
}

static int root_order(const Advancement *a) {
    static const char *const PREF[] = {"minecraft:story/root", "minecraft:nether/root", "minecraft:end/root",
                                       "minecraft:adventure/root", "minecraft:husbandry/root"};
    for (int i = 0; i < 5; i++) if (!strcmp(a->id, PREF[i])) return i;
    return 5;
}

void (*g_adv_completed_hook)(Player *p, Advancement *a);
int (*g_adv_namespaces_hook)(const char **out, int max);
int (*g_adv_conditions_hook)(const char *ns, const char *conditions_json);
int (*g_adv_lua_conditions_hook)(const char *ns, const char *conditions_json);
int (*g_adv_trigger_known_hook)(const char *name);
void (*g_adv_reloaded_hook)(void);

/* AdvancementList.clear: every advancement goes, and the listener index and recipe table made from them */
static void registry_free(void) {
    for (int i = 0; i < R.count; i++) adv_free_one(R.list[i]);
    free(R.list); free(R.values); free(R.roots);
    strmap_free(&R.by_id);
    for (int t = 0; t < TRIG_COUNT; t++) free(R.listeners[t]);
    free(R.recipes);
    R.list = R.values = R.roots = NULL;
    R.count = R.root_count = R.recipe_count = R.criterion_count = 0;
    memset(&R.by_id, 0, sizeof R.by_id);
    memset(R.listeners, 0, sizeof R.listeners);
    memset(R.listener_count, 0, sizeof R.listener_count);
    R.recipes = NULL;
    R.loaded = 0;
}

/* the part of File.toURI().toString() that URI.relativize leaves: what java.net.URI quotes in a path comes out as
 * %XX (a space as %20); letters, digits, "-_.!~*'()", ",;:$&+=@/" and characters beyond ASCII stay as they are */
static void uri_path(const char *in, char *out, size_t n) {
    size_t k = 0;
    for (const unsigned char *c = (const unsigned char *)in; *c && k + 4 < n; c++) {
        if (*c >= 0x80 || isalnum(*c) || strchr("-_.!~*'(),;:$&+=@/", *c)) out[k++] = (char)*c;
        else k += (size_t)snprintf(out + k, n - k, "%%%02X", *c);
    }
    out[k] = 0;
}

/* FileUtils.listFiles(advancementsDir, {"json"}, true): every file under the folder whose name ends in ".json",
 * depth first, in the order File.listFiles has a directory's entries (the system's own order, as readdir's) */
static void custom_walk(PathList *l, const char *root, const char *rel, int depth) {
    char dir[1600];
    snprintf(dir, sizeof dir, "%s%s%s", root, rel[0] ? "/" : "", rel);
    DIR *d = depth < 32 ? opendir(dir) : NULL;
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char sub[1000], full[2700];
        snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", de->d_name);
        snprintf(full, sizeof full, "%s/%s", root, sub);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) custom_walk(l, root, sub, depth + 1);
        else collect_path(l, sub);
    }
    closedir(d);
}

/* map.put(id, builder) into the HashMap every source loads into: a key it has already keeps its place */
static void pending_put(Pending **pend, int *np, int *cap, StrMap *taken, Advancement *a, const char *parent) {
    for (int i = 0; strmap_get(taken, a->id) && i < *np; i++) {
        if (strcmp((*pend)[i].a->id, a->id)) continue;
        adv_free_one((*pend)[i].a);
        (*pend)[i].a = a;
        snprintf((*pend)[i].parent, sizeof (*pend)[i].parent, "%s", parent);
        strmap_put(taken, a->id, a);
        return;
    }
    if (*np == *cap) { *cap = *cap ? *cap * 2 : 256; *pend = xrealloc(*pend, sizeof(Pending) * (size_t)*cap); }
    (*pend)[*np].a = a;
    snprintf((*pend)[*np].parent, sizeof (*pend)[*np].parent, "%s", parent);
    (*np)++;
    strmap_put(taken, a->id, a);
}

/* AdvancementManager.loadCustomAdvancements: <world>/data/advancements/<namespace>/<path>.json, each in the map
 * under ResourceLocation(namespace, path) (lower case); a file right in the folder (no namespace) is not one */
static void load_custom(Pending **pend, int *np, int *cap, StrMap *taken) {
    if (!R.dir[0]) return;
    if (!R.read_only) dir_create_all(R.dir);           /* advancementsDir.mkdirs() */
    PathList files = {0};
    custom_walk(&files, R.dir, "", 0);
    for (int i = 0; i < files.count; i++) {
        char rel[1000], enc[3000], id[112], full[2400];
        snprintf(rel, sizeof rel, "%.*s", (int)strlen(files.paths[i]) - 5, files.paths[i]);   /* removeExtension */
        uri_path(rel, enc, sizeof enc);
        char *slash = strchr(enc, '/');                 /* split("/", 2) must give two parts */
        snprintf(full, sizeof full, "%s/%s", R.dir, files.paths[i]);
        free(files.paths[i]);
        if (!slash) continue;
        snprintf(id, sizeof id, "%.*s:%s", (int)(slash - enc), enc, slash + 1);
        for (char *q = id; *q; q++) *q = (char)tolower((unsigned char)*q);
        size_t len;
        char *txt = (char *)file_read(full, &len);
        if (!txt) { log_warn("Couldn't read custom advancement %s from %s", id, full); continue; }
        char err[200] = "";
        JVal *root = json_parse_gson(txt, 0, err, sizeof err);   /* JsonUtils.gsonDeserialize: not lenient */
        free(txt);
        if (!root) { log_warn("Parsing error loading custom advancement %s: %s", id, err); continue; }
        if (root->type == J_NULL) {
            log_warn("Couldn't load custom advancement %s from %s as it's empty or null", id, full);
            json_free(root);
            continue;
        }
        char parent[112];
        g_parse_error[0] = 0;
        Advancement *a = parse_advancement(id, root, parent, sizeof parent);
        if (!a || g_parse_error[0]) {
            log_warn("Parsing error loading custom advancement %s: %s", id, g_parse_error);
            if (a) adv_free_one(a);
            json_free(root);
            continue;
        }
        if (a->has_display) a->json = root;
        else json_free(root);
        pending_put(pend, np, cap, taken, a, parent);
    }
    free(files.paths);
}

/* AdvancementManager.reload: loadCustomAdvancements, then loadBuiltInAdvancements and ForgeHooks.loadAdvancements
 * (each mod's assets/<modid>/advancements), both skipping an id the map already has - a world's own file overrides
 * a built-in advancement - then AdvancementList.loadAdvancements over that HashMap and AdvancementTreeNode.layout of
 * every root with a display */
static void registry_load(void) {
    R.loaded = 1;
    R.generation++;
    Pending *pend = NULL;
    int np = 0, pcap = 0;
    StrMap taken;
    memset(&taken, 0, sizeof taken);
    load_custom(&pend, &np, &pcap, &taken);
    PathList paths = {0};
    /* vanilla's, then each mod's own (ForgeHooks.loadAdvancements: assets/<modid>/advancements in the mod's jar) */
    const char *ns_list[33];
    int ns_count = 1, first_of[33];
    ns_list[0] = "minecraft";
    if (g_adv_namespaces_hook) ns_count += g_adv_namespaces_hook(ns_list + 1, 32);
    for (int n = 0; n < ns_count; n++) {
        first_of[n] = paths.count;
        assets_list(ns_list[n], "advancements/", collect_path, &paths);
    }
    for (int i = 0; i < paths.count; i++) {
        size_t len;
        int n = 0;
        while (n + 1 < ns_count && i >= first_of[n + 1]) n++;
        if (strlen(paths.paths[i]) < strlen("advancements/") + 5 || strcmp(paths.paths[i] + strlen(paths.paths[i]) - 5, ".json")) continue;
        char id[112];
        const char *rel = paths.paths[i] + strlen("advancements/");
        /* ForgeHooks.loadAdvancements: a mod's file whose path starts with "_" (_factories.json) is not one */
        if (n > 0 && rel[0] == '_') continue;
        snprintf(id, sizeof id, "%s:%.*s", ns_list[n], (int)(strlen(rel) - 5), rel);
        if (strmap_get(&taken, id)) continue;          /* map.containsKey: a world's own file took this id */
        char *txt = (char *)assets_load(ns_list[n], paths.paths[i], &len);
        if (!txt) continue;
        JVal *root = json_parse(txt);
        free(txt);
        /* ... and one whose "conditions" are not met (a mod it names is not loaded) is left out without a word */
        JVal *cj = n > 0 && root ? json_get(root, "conditions") : NULL;
        if (cj && (g_adv_lua_conditions_hook || g_adv_conditions_hook)) {
            char *ct = json_to_text(cj);
            /* a Lua mod's file (luareg, mods_reg.c), else the Forge layer's CraftingHelper */
            int ok = g_adv_lua_conditions_hook ? g_adv_lua_conditions_hook(ns_list[n], ct) : -2;
            if (ok == -2) ok = g_adv_conditions_hook ? g_adv_conditions_hook(ns_list[n], ct) : 1;
            free(ct);
            if (ok <= 0) {
                if (ok < 0) log_warn("Parsing error loading built-in advancement %s", id);
                json_free(root);
                continue;
            }
        }
        char parent[112];
        g_parse_error[0] = 0;
        Advancement *a = parse_advancement(id, root, parent, sizeof parent);
        if (!a || g_parse_error[0]) {
            /* AdvancementManager / ForgeHooks: a JsonParseException drops the advancement, with an error */
            log_warn("Parsing error loading built-in advancement %s: %s", id, g_parse_error);
            if (a) adv_free_one(a);
            json_free(root);
            continue;
        }
        if (a->has_display) a->json = root;
        else json_free(root);
        pending_put(&pend, &np, &pcap, &taken, a, parent);
    }
    for (int i = 0; i < paths.count; i++) free(paths.paths[i]);
    free(paths.paths);
    strmap_free(&taken);
    /* AdvancementList.loadAdvancements: passes over the HashMap's entries in its iteration order (customs, built-ins
     * and mods in the order they were put, a table grown to fit them all), each pass adding what has its parent */
    {
        const char **ids = xmalloc(sizeof(char *) * (size_t)(np + 1));
        int *perm = xmalloc(sizeof(int) * (size_t)(np + 1));
        Pending *ord = xmalloc(sizeof(Pending) * (size_t)(np + 1));
        for (int i = 0; i < np; i++) ids[i] = pend[i].a->id;
        rl_hashmap_order(ids, np, perm);
        for (int i = 0; i < np; i++) ord[i] = pend[perm[i]];
        free(pend);
        pend = ord;
        free(ids);
        free(perm);
    }
    R.list = xcalloc((size_t)(np ? np : 1), sizeof(Advancement *));
    int remaining = np;
    while (remaining > 0) {
        int progress = 0;
        for (int i = 0; i < np; i++) {
            Pending *p = &pend[i];
            if (!p->a) continue;
            Advancement *parent = NULL;
            if (p->parent[0]) {
                parent = strmap_get(&R.by_id, p->parent);
                if (!parent) continue;
            }
            Advancement *a = p->a;
            a->parent = parent;
            if (parent) add_child(parent, a);
            else {
                R.roots = xrealloc(R.roots, sizeof(Advancement *) * (size_t)(R.root_count + 1));
                R.roots[R.root_count++] = a;
            }
            strmap_put(&R.by_id, a->id, a);
            a->index = R.count;
            R.list[R.count++] = a;
            p->a = NULL;
            remaining--;
            progress = 1;
        }
        if (!progress) {
            for (int i = 0; i < np; i++)
                if (pend[i].a) { log_warn("Couldn't load advancement %s (its parent %s is not there)", pend[i].a->id, pend[i].parent); }
            break;
        }
    }
    for (int i = 0; i < np; i++) {
        Advancement *a = pend[i].a;   /* unresolved parent: dropped like vanilla */
        if (a) adv_free_one(a);
    }
    free(pend);
    log_info("Loaded %d advancements", R.count);
    /* the HashMap the list keeps them in, for getAdvancements(): put in the order they were added */
    R.values = xcalloc((size_t)R.count + 1, sizeof(Advancement *));
    memcpy(R.values, R.list, sizeof(Advancement *) * (size_t)R.count);
    adv_hashmap_order(R.values, R.count);
    for (int i = 0; i < R.root_count; i++) if (R.roots[i]->has_display) layout_root(R.roots[i]);
    /* every criterion of the registry gets one index, which is what a PlayerAdvancements is an array over */
    for (int i = 0; i < R.count; i++) {
        R.list[i]->crit_base = R.criterion_count;
        R.criterion_count += R.list[i]->criteria_count;
    }
    /* trigger listener index + recipes */
    for (int i = 0; i < R.count; i++) {
        Advancement *a = R.list[i];
        for (int k = 0; k < a->criteria_count; k++) {
            AdvTrigger t = a->criteria[k].trigger;
            R.listeners[t] = xrealloc(R.listeners[t], sizeof(Listener) * (size_t)(R.listener_count[t] + 1));
            R.listeners[t][R.listener_count[t]++] = (Listener){a, k};
            if (t == TRIG_RECIPE_UNLOCKED && a->criteria[k].cond->recipe[0]) register_recipe(a->criteria[k].cond->recipe);
        }
        for (int k = 0; k < a->reward_recipe_count; k++) register_recipe(a->reward_recipes[k]);
    }
    log_info("advancements: %d advancements (%d roots, %d recipes)%s%s", R.count, R.root_count, R.recipe_count,
             R.dir[0] ? " with the world's own from " : "", R.dir);
    if (g_adv_reloaded_hook) g_adv_reloaded_hook();
}

int advancements_init(void) {
    cond_more_none();
    if (!R.loaded) registry_load();
    return R.count;
}

void advancements_server_open(const char *world_dir, int read_only) {
    registry_free();
    if (world_dir && world_dir[0]) snprintf(R.dir, sizeof R.dir, "%s/data/advancements", world_dir);
    else R.dir[0] = 0;
    R.read_only = read_only;
    registry_load();
}

void advancements_reload(void) {
    registry_free();
    registry_load();
}

int adv_count(void) { advancements_init(); return R.count; }
Advancement *adv_at(int i) { advancements_init(); return i >= 0 && i < R.count ? R.values[i] : NULL; }

Advancement *adv_get(const char *id) {
    advancements_init();
    char nm[160];
    norm_id(id, nm, sizeof nm);
    return strmap_get(&R.by_id, nm);
}

static int root_cmp(const void *x, const void *y) {
    const Advancement *a = *(Advancement *const *)x, *b = *(Advancement *const *)y;
    int oa = root_order(a), ob = root_order(b);
    return oa != ob ? oa - ob : strcmp(a->id, b->id);
}

int adv_root_count(void) {
    advancements_init();
    int n = 0;
    for (int i = 0; i < R.root_count; i++) n += R.roots[i]->has_display;
    return n;
}

Advancement *adv_root_at(int idx) {
    advancements_init();
    static Advancement **sorted;
    static int sorted_n = -1;
    static unsigned sorted_gen;
    if (sorted_n < 0 || sorted_gen != R.generation) {
        sorted_gen = R.generation;
        free(sorted);
        sorted = xcalloc((size_t)(R.root_count + 1), sizeof(Advancement *));
        sorted_n = 0;
        for (int i = 0; i < R.root_count; i++) if (R.roots[i]->has_display) sorted[sorted_n++] = R.roots[i];
        qsort(sorted, (size_t)sorted_n, sizeof(Advancement *), root_cmp);
    }
    return idx >= 0 && idx < sorted_n ? sorted[idx] : NULL;
}

/* ================================================================== text components */
static void comp_append(SBuf *b, const JVal *v, int depth);

static void format_translation(SBuf *b, const char *fmt, const JVal *with, int depth) {
    int next = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p == '%' && p[1] == '%') { sb_put(b, "%", 1); p++; continue; }
        if (*p == '%') {
            const char *q = p + 1;
            int idx = -1;
            if (*q >= '1' && *q <= '9' && q[1] == '$') { idx = *q - '1'; q += 2; }
            if (*q == 's' || *q == 'd') {
                if (idx < 0) idx = next++;
                if (with && with->type == J_ARR && idx < with->count) comp_append(b, with->items[idx], depth + 1);
                p = q;
                continue;
            }
        }
        sb_put(b, p, 1);
    }
}

static void comp_append(SBuf *b, const JVal *v, int depth) {
    if (!v || depth > 8) return;
    if (v->type == J_STR) { sb_str(b, v->str); return; }
    if (v->type == J_NUM) { char t[32]; snprintf(t, sizeof t, "%g", v->num); sb_str(b, t); return; }
    if (v->type == J_ARR) { for (int i = 0; i < v->count; i++) comp_append(b, v->items[i], depth + 1); return; }
    if (v->type != J_OBJ) return;
    static const char *const COLORS[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold",
                                           "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
    const char *color = json_str(v, "color", NULL);
    for (int i = 0; color && i < 16; i++)
        if (!strcmp(color, COLORS[i])) { char c[4] = {(char)0xC2, (char)0xA7, "0123456789abcdef"[i], 0}; sb_str(b, c); }
    const char *text = json_str(v, "text", NULL), *tr = json_str(v, "translate", NULL);
    if (text) sb_str(b, text);
    else if (tr) format_translation(b, i18n(tr), json_get(v, "with"), depth);
    JVal *extra = json_get(v, "extra");
    if (extra) comp_append(b, extra, depth + 1);
}

static void comp_text(const JVal *v, char *out, int n) {
    SBuf b = {0};
    comp_append(&b, v, 0);
    snprintf(out, (size_t)n, "%s", b.data ? b.data : "");
    free(b.data);
}

void adv_title(const Advancement *a, char *out, int n) {
    if (a && a->has_display) comp_text(a->title, out, n);
    else snprintf(out, (size_t)n, "%s", a ? a->id : "");
}

void adv_description(const Advancement *a, char *out, int n) {
    if (a && a->has_display) comp_text(a->description, out, n);
    else if (n > 0) out[0] = 0;
}

/* ================================================================== progress */
static void progress_free_arrays(AdvProgress *pr) {
    free(pr->obtained); free(pr->time); free(pr->rank); free(pr->visible);
    free(pr->vis_changed); free(pr->in_vis_changed); free(pr->prog_changed); free(pr->in_prog_changed);
    pr->obtained = NULL; pr->time = NULL; pr->rank = NULL; pr->visible = NULL;
    pr->vis_changed = pr->prog_changed = NULL; pr->in_vis_changed = pr->in_prog_changed = NULL;
}

/* the arrays of a PlayerAdvancements for the registry as it is now; one sized for an older registry (a world was
 * opened since, or /reload ran) starts over empty, as PlayerAdvancements.reload does - its owner loads it again */
static void progress_size(AdvProgress *pr) {
    if (pr->obtained && pr->generation == R.generation) return;
    progress_free_arrays(pr);
    size_t nc = (size_t)R.criterion_count + 1, na = (size_t)R.count + 1;
    pr->obtained = xcalloc(nc, 1);
    pr->time = xcalloc(nc, sizeof(int64_t));
    pr->rank = xmalloc(sizeof(int) * na);
    for (size_t i = 0; i < na; i++) pr->rank[i] = -1;
    pr->visible = xcalloc(na, 1);
    pr->vis_changed = xcalloc(na, sizeof(int));
    pr->in_vis_changed = xcalloc(na, 1);
    pr->prog_changed = xcalloc(na, sizeof(int));
    pr->in_prog_changed = xcalloc(na, 1);
    pr->next_rank = pr->vis_changed_n = pr->prog_changed_n = 0;
    pr->first_packet = 1;
    pr->last_tab = -1;
    pr->generation = R.generation;
}

static int group_done(const AdvProgress *pr, const Advancement *a, int g) {
    for (int k = 0; k < a->requirement_len[g]; k++) if (GOT(pr, a, a->requirements[g][k])) return 1;
    return 0;
}

static int is_done(const AdvProgress *pr, const Advancement *a) {
    if (!a || a->requirement_count == 0) return 0;
    for (int g = 0; g < a->requirement_count; g++) if (!group_done(pr, a, g)) return 0;
    return 1;
}

static int has_progress(const AdvProgress *pr, const Advancement *a) {
    for (int i = 0; a && i < a->criteria_count; i++) if (GOT(pr, a, i)) return 1;
    return 0;
}

/* what the screen-side calls read: the progress the server sent for one of the client's advancements, the local
 * player's (one no server serves: the tests') for one of the server's */
static const AdvProgress *view_of(const Advancement *a) {
    if (a && a->client) return NULL;
    progress_size(&PR_local);
    return &PR_local;
}

int adv_is_done(const Advancement *a) { return is_done(view_of(a), a); }

static int completed_groups(const AdvProgress *pr, const Advancement *a) {
    int n = 0;
    for (int g = 0; g < a->requirement_count; g++) n += group_done(pr, a, g);
    return n;
}

float adv_percent(const Advancement *a) {   /* AdvancementProgress.getPercent */
    if (!a || a->criteria_count == 0 || a->requirement_count == 0) return 0.0f;
    return (float)completed_groups(view_of(a), a) / (float)a->requirement_count;
}

int adv_progress_text(const Advancement *a, char *out, int n) {   /* AdvancementProgress.getProgressText */
    if (n > 0) out[0] = 0;
    if (!a || a->criteria_count == 0 || a->requirement_count <= 1) return 0;
    return snprintf(out, (size_t)n, "%d/%d", completed_groups(view_of(a), a), a->requirement_count);
}

static int completed_children_or_self(const Advancement *a) {
    if (adv_is_done(a)) return 1;
    for (int i = 0; i < a->child_count; i++) if (completed_children_or_self(a->children[i])) return 1;
    return 0;
}

int adv_is_visible(Advancement *a) {
    for (int n = 0; a && n <= 2; a = a->parent, n++) {
        if (n == 0 && completed_children_or_self(a)) return 1;
        if (!a->has_display) return 0;
        if (adv_is_done(a)) return 1;
        if (a->hidden) return 0;
    }
    return 0;
}

static void book_clear(RecipeBookState *bk) {
    for (uint32_t i = 0; i < bk->unlocked.cap; i++) if (bk->unlocked.keys && bk->unlocked.keys[i]) free(bk->unlocked.vals[i]);
    strmap_free(&bk->unlocked);
    memset(&bk->unlocked, 0, sizeof bk->unlocked);
    strmap_free(&bk->new_recipes);
    memset(&bk->new_recipes, 0, sizeof bk->new_recipes);
    for (int i = 0; i < bk->pending_count; i++) free(bk->pending[i]);
    free(bk->pending);
    bk->pending = NULL;
    bk->pending_count = 0;
    bk->gui_open = bk->filtering = 0;
}

/* PlayerAdvancements.reload's clearing: progress, visible, visibilityChanged, progressChanged, isFirstPacket = true,
 * lastSelectedTab = null (the session tracker is the player's, not the PlayerAdvancements', and stays) */
static void progress_clear(AdvProgress *pr) {
    progress_size(pr);
    memset(pr->obtained, 0, (size_t)R.criterion_count + 1);
    memset(pr->time, 0, sizeof(int64_t) * ((size_t)R.criterion_count + 1));
    for (int i = 0; i <= R.count; i++) pr->rank[i] = -1;
    memset(pr->visible, 0, (size_t)R.count + 1);
    memset(pr->in_vis_changed, 0, (size_t)R.count + 1);
    memset(pr->in_prog_changed, 0, (size_t)R.count + 1);
    pr->next_rank = pr->vis_changed_n = pr->prog_changed_n = 0;
    pr->first_packet = 1;
    pr->last_tab = -1;
    pr->dirty = 0;
}

void adv_reset_progress(void) {
    advancements_init();
    progress_clear(&PR_local);
    book_clear(&BK_local);
}

/* ================================================================== ClientAdvancementManager
 * The client's AdvancementList, which SPacketAdvancementInfo fills and nothing else: every Advancement in it is built
 * from its packet (Advancement.Builder.readFrom: the display with the server's layout, the criteria names and the
 * requirements), whatever the jar has under that id, keeps the progress the server last sent for it (got,
 * got_time), and goes when the server removes it, when a first sync starts over and when the connection ends. The
 * advancements screen and the toasts read only this list, on the client's thread, which is the only one that
 * touches it. */
static struct {
    Advancement **list;        /* roots and non-roots in the order loadAdvancements added them */
    int count, cap;
    StrMap by_id;
    unsigned generation;
} C;

static void cl_free_one(Advancement *a) {
    json_free(a->title);
    json_free(a->description);
    a->title = a->description = NULL;
    adv_free_one(a);
}

/* AdvancementList.clear and advancementToProgress.clear */
static void cl_clear(void) {
    for (int i = 0; i < C.count; i++) cl_free_one(C.list[i]);
    free(C.list);
    strmap_free(&C.by_id);
    unsigned gen = C.generation + 1;
    memset(&C, 0, sizeof C);
    C.generation = gen;
}

void adv_client_begin(int first_sync) { if (first_sync) cl_clear(); }
void adv_client_end(void) { cl_clear(); }
unsigned adv_client_generation(void) { return C.generation; }

Advancement *adv_client_get(const char *id) {
    char nm[160];
    if (!id || !C.count) return NULL;
    norm_id(id, nm, sizeof nm);
    return strmap_get(&C.by_id, nm);
}

/* AdvancementList.loadAdvancements, one entry: resolveParent, Builder.build, into the list. An id the list holds
 * already keeps its advancement (vanilla's sets keep the old object too; only its map takes the new one) */
Advancement *adv_client_define(const AdvClientDef *d) {
    Advancement *parent = d->parent ? adv_client_get(d->parent) : NULL;
    if (d->parent && !parent) return NULL;   /* resolveParent: not yet */
    Advancement *a = adv_client_get(d->id);
    if (a) { stack_free((ItemStack *)&d->icon); return a; }
    a = xcalloc(1, sizeof *a);
    a->client = 1;
    snprintf(a->id, sizeof a->id, "%s%s", strchr(d->id, ':') ? "" : "minecraft:", d->id);
    a->parent = parent;
    a->has_display = d->has_display;
    if (d->has_display) {
        a->icon = d->icon;
        a->title = json_parse(d->title_json ? d->title_json : "\"\"");
        a->description = json_parse(d->description_json ? d->description_json : "\"\"");
        a->frame = d->frame >= 0 && d->frame <= 2 ? (AdvFrame)d->frame : FRAME_TASK;
        a->show_toast = (d->flags & 2) != 0;
        a->announce_to_chat = 0;           /* DisplayInfo.read: announceToChat is not on the wire */
        a->hidden = (d->flags & 4) != 0;
        if ((d->flags & 1) && d->background) {
            /* the ResourceLocation as the engine binds it: minecraft's path bare, a mod's "<domain>:<path>" kept */
            snprintf(a->background, sizeof a->background, "%s", strip_ns(d->background));
        }
        a->x = d->x;
        a->y = d->y;
    } else {
        stack_free((ItemStack *)&d->icon);
    }
    a->criteria_count = d->criteria_count;
    a->criteria = xcalloc((size_t)(d->criteria_count + 1), sizeof(AdvCriterion));
    for (int k = 0; k < d->criteria_count; k++) {
        a->criteria[k].name = xstrdup(d->criteria[k]);
        a->criteria[k].trigger = TRIG_IMPOSSIBLE;
    }
    a->requirement_count = d->requirement_count;
    a->requirements = xcalloc((size_t)(d->requirement_count + 1), sizeof(int *));
    a->requirement_len = xcalloc((size_t)(d->requirement_count + 1), sizeof(int));
    for (int g = 0; g < d->requirement_count; g++) {
        a->requirements[g] = xcalloc((size_t)(d->requirement_len[g] + 1), sizeof(int));
        for (int k = 0; k < d->requirement_len[g]; k++) {
            int ci = criterion_index(a, d->requirements[g][k]);
            if (ci >= 0) a->requirements[g][a->requirement_len[g]++] = ci;
        }
    }
    a->got = xcalloc((size_t)d->criteria_count + 1, 1);
    a->got_time = xcalloc((size_t)d->criteria_count + 1, sizeof(int64_t));
    if (parent) add_child(parent, a);
    if (C.count == C.cap) { C.cap = C.cap ? C.cap * 2 : 64; C.list = xrealloc(C.list, sizeof(Advancement *) * (size_t)C.cap); }
    a->index = C.count;
    C.list[C.count++] = a;
    strmap_put(&C.by_id, a->id, a);
    C.generation++;
    return a;
}

/* AdvancementList.remove: the children first, each logged */
static void cl_forget(Advancement *a) {
    for (int k = 0; k < a->child_count; k++) cl_forget(a->children[k]);
    log_info("Forgot about advancement %s", a->id);
    strmap_put(&C.by_id, a->id, NULL);
    a->index = -1;
}

/* AdvancementList.removeAll: it and its children */
void adv_client_remove(const char *id) {
    Advancement *a = adv_client_get(id);
    if (!a) { log_warn("Told to remove advancement %s but I don't know what that is", id); return; }
    cl_forget(a);
    Advancement *p = a->parent;
    for (int k = 0; p && k < p->child_count; k++)
        if (p->children[k] == a) { memmove(&p->children[k], &p->children[k + 1], sizeof(Advancement *) * (size_t)(p->child_count - k - 1)); p->child_count--; break; }
    int n = 0;
    for (int i = 0; i < C.count; i++) {
        Advancement *x = C.list[i];
        if (x->index < 0) { cl_free_one(x); continue; }
        x->index = n;
        C.list[n++] = x;
    }
    C.count = n;
    C.generation++;
}

/* ClientAdvancementManager.read: the progress the server sent replaces the advancement's (AdvancementProgress.update
 * keeps the criteria the advancement has) */
void adv_client_set_progress(Advancement *a, const char *const *names, const int64_t *times, int n) {
    if (!a || !a->client) return;
    memset(a->got, 0, (size_t)a->criteria_count + 1);
    memset(a->got_time, 0, sizeof(int64_t) * ((size_t)a->criteria_count + 1));
    for (int k = 0; k < n; k++) {
        int ci = criterion_index(a, names[k]);
        if (ci < 0) continue;
        a->got[ci] = 1;
        a->got_time[ci] = times[k];
    }
}

/* GuiScreenAdvancements.setListener: the client's roots, then its other advancements, each in the order the list
 * added them (malloc'd array in *out) */
int adv_visible_list(Advancement ***out) {
    Advancement **list = xcalloc((size_t)C.count + 1, sizeof(Advancement *));
    if (C.count) memcpy(list, C.list, sizeof(Advancement *) * (size_t)C.count);
    *out = list;
    return C.count;
}

/* ServerProgress teardown (server_players.c) */
void adv_player_free(void *progress) {
    AdvProgress *pr = progress;
    if (!pr) return;
    progress_free_arrays(pr);
    free(pr);
}

void adv_recipe_book_player_free(void *book) {
    RecipeBookState *bk = book;
    if (!bk) return;
    book_clear(bk);
    free(bk);
}

/* ---- dates: "yyyy-MM-dd HH:mm:ss Z" ---- */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int64_t tm_as_utc(const struct tm *t) {
    return days_from_civil((int64_t)t->tm_year + 1900, (unsigned)(t->tm_mon + 1), (unsigned)t->tm_mday) * 86400 +
           t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
}

int adv_format_date(int64_t t, char *out, int n) {
    time_t tt = (time_t)t;
    struct tm *lt = util_localtime(&tt, &(struct tm){0});
    if (!lt) return snprintf(out, (size_t)n, "1970-01-01 00:00:00 +0000");
    struct tm l = *lt;
    long off = (long)((tm_as_utc(&l) - t) / 60);
    char sign = off < 0 ? '-' : '+';
    if (off < 0) off = -off;
    return snprintf(out, (size_t)n, "%04d-%02d-%02d %02d:%02d:%02d %c%02ld%02ld", l.tm_year + 1900, l.tm_mon + 1, l.tm_mday,
                    l.tm_hour, l.tm_min, l.tm_sec, sign, off / 60, off % 60);
}

int adv_parse_date(const char *s, int64_t *t) {
    int y, mo, d, h, mi, se;
    char sign = '+';
    int oh = 0, om = 0;
    if (!s || sscanf(s, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    const char *z = strrchr(s, ' ');
    int has_zone = 0;
    if (z && (z[1] == '+' || z[1] == '-') && strlen(z + 2) >= 4) {
        sign = z[1];
        oh = (z[2] - '0') * 10 + (z[3] - '0');
        om = (z[4] - '0') * 10 + (z[5] - '0');
        has_zone = 1;
    }
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    tmv.tm_year = y - 1900; tmv.tm_mon = mo - 1; tmv.tm_mday = d; tmv.tm_hour = h; tmv.tm_min = mi; tmv.tm_sec = se;
    int64_t v = tm_as_utc(&tmv);
    if (has_zone) v -= (sign == '-' ? -1 : 1) * (oh * 3600 + om * 60);
    else { tmv.tm_isdst = -1; v = (int64_t)mktime(&tmv); }
    *t = v;
    return 1;
}

/* ================================================================== PlayerAdvancements */
/* getProgress: an advancement without an entry gets one at the end of the progress LinkedHashMap */
static void pr_get(AdvProgress *pr, const Advancement *a) {
    if (pr->rank[a->index] < 0) pr->rank[a->index] = pr->next_rank++;
}

/* LinkedHashSet.add */
static void set_add(int *list, int *n, uint8_t *in, int i) {
    if (in[i]) return;
    in[i] = 1;
    list[(*n)++] = i;
}

static int pr_has_completed(AdvProgress *pr, const Advancement *a) {   /* hasCompletedChildrenOrSelf */
    pr_get(pr, a);
    if (is_done(pr, a)) return 1;
    for (int k = 0; k < a->child_count; k++) if (pr_has_completed(pr, a->children[k])) return 1;
    return 0;
}

static int pr_should_be_visible(AdvProgress *pr, const Advancement *a) {   /* shouldBeVisible */
    for (int n = 0; a && n <= 2; a = a->parent, n++) {
        if (n == 0 && pr_has_completed(pr, a)) return 1;
        if (!a->has_display) return 0;
        pr_get(pr, a);
        if (is_done(pr, a)) return 1;
        if (a->hidden) return 0;
    }
    return 0;
}

static void pr_ensure_visibility(AdvProgress *pr, const Advancement *a) {   /* ensureVisibility */
    int i = a->index;
    int bl = pr_should_be_visible(pr, a), bl2 = pr->visible[i];
    if (bl && !bl2) {
        pr->visible[i] = 1;
        set_add(pr->vis_changed, &pr->vis_changed_n, pr->in_vis_changed, i);
        if (pr->rank[i] >= 0) set_add(pr->prog_changed, &pr->prog_changed_n, pr->in_prog_changed, i);
    } else if (!bl && bl2) {
        pr->visible[i] = 0;
        set_add(pr->vis_changed, &pr->vis_changed_n, pr->in_vis_changed, i);
    }
    if (bl != bl2 && a->parent) pr_ensure_visibility(pr, a->parent);
    for (int k = 0; k < a->child_count; k++) pr_ensure_visibility(pr, a->children[k]);
}

typedef struct { Advancement *a; const JVal *crit; int64_t first; int has_first; } LoadEntry;

/* PlayerAdvancements.load, its fields already cleared. Gson reads the whole file first - any malformed entry or
 * date fails all of it - into a map in file order; the advancements of it go into progress sorted by their first
 * criterion date (Stream.sorted is stable: the file's order between equal ones, none last), each keeping the criteria
 * it has (AdvancementProgress.update). Then checkForAutomaticTriggers (an advancement without criteria: there is
 * none, a file must give some), ensureAllVisible and registerListeners, whose getProgress calls put every other
 * advancement into progress in that order. Returns the advancements read. */
static int pr_load(AdvProgress *pr, const char *text, const char *path) {
    advancements_init();
    progress_size(pr);
    int applied = 0;
    char err[200] = "";
    JVal *j = text ? json_parse_gson(text, 0, err, sizeof err) : NULL;
    if (text && (!j || j->type != J_OBJ)) {
        log_warn("Couldn't parse player advancements in %s: %s", path,
                 !j ? err : j->type == J_NULL ? "Found null for advancements" : "Expected BEGIN_OBJECT");
    } else if (j) {
        LoadEntry *e = xcalloc((size_t)j->count + 1, sizeof(LoadEntry));
        int ne = 0, bad = 0;
        for (int i = 0; i < j->count && !bad; i++) {   /* AdvancementProgress.Serializer.deserialize, each */
            const JVal *v = j->items[i], *crit = v && v->type == J_OBJ ? json_get(v, "criteria") : NULL;
            if (!v || v->type != J_OBJ || (crit && crit->type != J_OBJ)) { bad = 1; snprintf(err, sizeof err, "Expected advancement to be a JsonObject"); break; }
            e[ne].a = adv_get(j->keys[i]);
            e[ne].crit = crit;
            for (int k = 0; crit && k < crit->count; k++) {
                const JVal *c = crit->items[k];
                int64_t t;
                if (!c || c->type == J_OBJ || c->type == J_ARR || !c->str || !adv_parse_date(c->str, &t)) {
                    bad = 1;
                    snprintf(err, sizeof err, "Invalid datetime: %s", c && c->str ? c->str : "?");
                    break;
                }
                if (!e[ne].has_first || t < e[ne].first) { e[ne].first = t; e[ne].has_first = 1; }
            }
            ne++;
        }
        if (bad) {
            log_warn("Couldn't parse player advancements in %s: %s", path, err);
        } else {
            for (int i = 1; i < ne; i++) {   /* stable insertion sort by the first date, none last */
                LoadEntry x = e[i];
                int k = i;
                while (k > 0 && (x.has_first && (!e[k - 1].has_first || e[k - 1].first > x.first))) { e[k] = e[k - 1]; k--; }
                e[k] = x;
            }
            for (int i = 0; i < ne; i++) {
                Advancement *a = e[i].a;
                if (!a) {
                    const char *key = NULL;
                    for (int k = 0; k < j->count && !key; k++) if (j->items[k] && json_get(j->items[k], "criteria") == e[i].crit) key = j->keys[k];
                    log_warn("Ignored advancement '%s' in progress file %s - it doesn't exist anymore?", key ? key : "?", path);
                    continue;
                }
                for (int k = 0; e[i].crit && k < e[i].crit->count; k++) {   /* startProgress: update(criteria, ...) */
                    int ci = criterion_index(a, e[i].crit->keys[k]);
                    int64_t t;
                    if (ci < 0 || !adv_parse_date(e[i].crit->items[k]->str, &t)) continue;
                    CRIT(pr, a, ci) = 1;
                    CRIT_TIME(pr, a, ci) = t;
                }
                pr_get(pr, a);
                applied++;
            }
        }
        free(e);
    }
    json_free(j);
    /* ensureAllVisible: the done ones in progress order are progressChanged, then each one's ensureVisibility */
    int n = 0;
    int *order = xmalloc(sizeof(int) * ((size_t)R.count + 1));
    for (int i = 0; i < R.count; i++) if (pr->rank[i] >= 0) order[pr->rank[i]] = i;
    for (int r = 0; r < pr->next_rank; r++) {
        Advancement *a = R.list[order[r]];
        if (!is_done(pr, a)) continue;
        order[n++] = order[r];
        set_add(pr->prog_changed, &pr->prog_changed_n, pr->in_prog_changed, a->index);
    }
    for (int i = 0; i < n; i++) pr_ensure_visibility(pr, R.list[order[i]]);
    free(order);
    /* registerListeners: getProgress of every advancement, in getAdvancements() order */
    for (int i = 0; i < R.count; i++) pr_get(pr, R.values[i]);
    return applied;
}

int adv_progress_from_json(const char *text) { return pr_load(&PR_local, text, "(progress)"); }

/* PlayerAdvancements.flushDirty */
int adv_player_flush(Player *p, AdvFlush *f) {
    memset(f, 0, sizeof *f);
    if (!p) return 0;
    AdvProgress *pr = progress_for(p);
    int sent = 0;
    if (pr->vis_changed_n || pr->prog_changed_n) {
        Advancement **prog = xmalloc(sizeof(Advancement *) * ((size_t)pr->prog_changed_n + 1));
        Advancement **add = xmalloc(sizeof(Advancement *) * ((size_t)pr->vis_changed_n + 1));
        Advancement **rem = xmalloc(sizeof(Advancement *) * ((size_t)pr->vis_changed_n + 1));
        int np = 0, na = 0, nr = 0;
        for (int k = 0; k < pr->prog_changed_n; k++)
            if (pr->visible[pr->prog_changed[k]]) prog[np++] = R.list[pr->prog_changed[k]];
        for (int k = 0; k < pr->vis_changed_n; k++) {
            Advancement *a = R.list[pr->vis_changed[k]];
            if (pr->visible[a->index]) add[na++] = a;
            else rem[nr++] = a;
        }
        if (np || na || nr) {
            /* new SPacketAdvancementInfo(isFirstPacket, set, set1, map): advancementsToAdd a new HashMap filled from
             * the set, advancementsToRemove the LinkedHashSet itself, progressUpdates Maps.newHashMap(map) - a copy
             * of flushDirty's own HashMap */
            adv_hashmap_order(add, na);
            adv_hashmap_order(prog, np);
            adv_hashmap_copy_order(prog, np);
            f->first_sync = pr->first_packet;
            f->added = add; f->n_added = na;
            f->removed = rem; f->n_removed = nr;
            f->progress = prog; f->n_progress = np;
            for (int k = 0; k < pr->vis_changed_n; k++) pr->in_vis_changed[pr->vis_changed[k]] = 0;
            for (int k = 0; k < pr->prog_changed_n; k++) pr->in_prog_changed[pr->prog_changed[k]] = 0;
            pr->vis_changed_n = pr->prog_changed_n = 0;
            sent = 1;
        } else {
            free(prog); free(add); free(rem);
        }
    }
    pr->first_packet = 0;
    return sent;
}

void adv_flush_free(AdvFlush *f) {
    free(f->added); free(f->removed); free(f->progress);
    memset(f, 0, sizeof *f);
}

/* PlayerAdvancements.setSelectedTab: a root with a display, or none */
int adv_player_select_tab(Player *p, Advancement *a, const char **tab) {
    AdvProgress *pr = progress_for(p);
    int last = pr->last_tab;
    pr->last_tab = a && !a->client && !a->parent && a->has_display ? a->index : -1;
    if (tab) *tab = pr->last_tab >= 0 ? R.list[pr->last_tab]->id : NULL;
    return last != pr->last_tab;
}

char *adv_progress_to_json(void) { return adv_progress_to_json_of(&PR_local); }

static char *adv_progress_to_json_of(AdvProgress *pr) {
    advancements_init();
    progress_size(pr);
    SBuf b = {0};
    int first = 1;
    sb_str(&b, "{");
    /* PlayerAdvancements.save: a HashMap<ResourceLocation, AdvancementProgress> of the advancements with progress,
     * written by Gson in that map's order (ResourceLocation.hashCode = 31 * namespace + path); the entries go in
     * in the order of the progress LinkedHashMap, taken here as registry order (it only decides ties in a bucket) */
    Advancement **with = xcalloc((size_t)R.count + 1, sizeof(Advancement *));
    int32_t *hash = xcalloc((size_t)R.count + 1, sizeof(int32_t));
    int *perm = xcalloc((size_t)R.count + 1, sizeof(int));
    int nw = 0;
    /* the progress LinkedHashMap's order (rank; an advancement with progress always has an entry) */
    int *order = xmalloc(sizeof(int) * (size_t)(R.count + 1));
    for (int i = 0; i < R.count; i++) order[i] = -1;
    int nr = 0;
    for (int i = 0; i < R.count; i++) if (pr->rank[i] >= 0 && pr->rank[i] < R.count) order[pr->rank[i]] = i;
    for (int i = 0; i < R.count; i++) if (order[i] >= 0) order[nr++] = order[i];
    for (int i = 0; i < R.count; i++) if (pr->rank[i] < 0) order[nr++] = i;
    for (int oi = 0; oi < R.count; oi++) {
        Advancement *a = R.list[order[oi]];
        if (!has_progress(pr, a)) continue;
        hash[nw] = adv_rl_hash(a->id);
        with[nw++] = a;
    }
    {   /* a tree bin orders equal hashes by ResourceLocation.compareTo, namespace then path - the same as comparing
         * "ns:path" whole except for a namespace that is another's prefix followed by a character below ':' */
        const char **ids = xcalloc((size_t)nw + 1, sizeof(char *));
        for (int i = 0; i < nw; i++) ids[i] = with[i]->id;
        java_hashmap_order_keys(hash, ids, nw, perm);
        free(ids);
    }
    for (int wi = 0; wi < nw; wi++) {
        Advancement *a = with[perm[wi]];
        sb_str(&b, first ? "\n  " : ",\n  ");
        first = 0;
        sb_json_str(&b, a->id);
        sb_str(&b, ": {\n    \"criteria\": {");
        int cf = 1;
        /* AdvancementProgress.criteria: a HashMap<String, CriterionProgress> holding every criterion */
        int32_t *ch = xcalloc((size_t)a->criteria_count + 1, sizeof(int32_t));
        int *cp = xcalloc((size_t)a->criteria_count + 1, sizeof(int));
        const char **cn = xcalloc((size_t)a->criteria_count + 1, sizeof(char *));
        for (int k = 0; k < a->criteria_count; k++) { ch[k] = java_string_hash(a->criteria[k].name); cn[k] = a->criteria[k].name; }
        java_hashmap_order_keys(ch, cn, a->criteria_count, cp);
        free(cn);
        for (int kk = 0; kk < a->criteria_count; kk++) {
            int k = cp[kk];
            if (!CRIT(pr, a, k)) continue;
            char date[64];
            adv_format_date(CRIT_TIME(pr, a, k), date, sizeof date);
            sb_str(&b, cf ? "\n      " : ",\n      ");
            cf = 0;
            sb_json_str(&b, a->criteria[k].name);
            sb_str(&b, ": ");
            sb_json_str(&b, date);
        }
        free(ch); free(cp);
        sb_str(&b, "\n    },\n    \"done\": ");
        sb_str(&b, is_done(pr, a) ? "true" : "false");
        sb_str(&b, "\n  }");
    }
    sb_str(&b, first ? "}" : "\n}");
    free(with); free(hash); free(perm); free(order);
    return b.data;
}

/* ================================================================== granting, rewards, announcements */
/* every trigger is a no-op on a WorldClient: the server owns advancements there.  A player the integrated or
 * dedicated server serves runs all of them, against its own PlayerAdvancements (progress_for). */
static int world_ok(Player *p) {
    return p && p->e.world && !p->e.world->is_remote;
}

static const char *player_name(void) { return g_net.username[0] ? g_net.username : "Player"; }

static void apply_rewards(Player *p, Advancement *a) {
    if (!world_ok(p)) return;
    if (a->reward_experience) player_add_experience(p, a->reward_experience);
    /* each stack: addItemStackToInventory (true when any of it went in - what did not is lost, as in vanilla) and
     * then the pickup sound from the player's Random, every time; else dropItem(stack, false) - the look-direction
     * toss from the eyes, four more draws - with no pickup delay and the player as its owner */
    for (int i = 0; i < a->reward_loot_count; i++) {
        ItemStack out[64];
        LootCtx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.looted = &p->e;
        int n = loot_generate(a->reward_loot[i], &p->e.rand, &ctx, out, 64);
        for (int k = 0; k < n; k++) {
            int before = out[k].count;
            player_add_item(p, &out[k]);
            if (out[k].count < before || out[k].count <= 0) {
                stack_free(&out[k]);
                World *w = p->e.world;
                world_play_sound(w, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.item.pickup", SC_PLAYERS, 0.2f,
                                 (jr_float_diff(&p->e.rand) * 0.7f + 1.0f) * 2.0f);
                continue;
            }
            Entity *it = player_toss_stack_entity(p, out[k], 0);
            if (it) {
                it->pickupDelay = 0;
                entity_item_set_owner(it, entity_player_name(&p->e));
            }
        }
    }
    for (int i = 0; i < a->reward_recipe_count; i++) adv_trigger_recipe_unlocked(p, a->reward_recipes[i]);
}

static void on_completed(Player *p, Advancement *a) {
    apply_rewards(p, a);
    /* AdvancementRewards.function, as the player with permission level 2 and no feedback */
    if (a->reward_function && world_ok(p) && p->e.world->game) {
        char line[200];
        snprintf(line, sizeof line, "function %s", a->reward_function);
        commands_execute_as((Game *)p->e.world->game, &p->e, p->e.posX, p->e.posY, p->e.posZ, line, 0);
    }
    if (g_adv_completed_hook && world_ok(p)) g_adv_completed_hook(p, a);
    if (world_ok(p)) mods_event_advancement(&p->e, a->id);   /* luareg: AdvancementEvent on the engine's bus */
    if (!a->has_display) return;
    World *w = p ? p->e.world : NULL;
    Game *g = w ? (Game *)w->game : NULL;
    /* a player the server serves is told by packet: the announcement goes to the whole player list, and its own
     * client raises the toast from the SPacketAdvancementInfo the grant already sent (server.h) */
    int served = p && server_player_progress(&p->e) != NULL;
    if (a->announce_to_chat && (served || g) && gamerule_bool(w, "announceAdvancements", 1)) {
        char title[256], disp[320], key[64];
        adv_title(a, title, sizeof title);
        const char *col = a->frame == FRAME_CHALLENGE ? "\xC2\xA7" "5" : "\xC2\xA7" "a";
        snprintf(disp, sizeof disp, "%s[%s]\xC2\xA7r", col, title);
        snprintf(key, sizeof key, "chat.type.advancement.%s", frame_names[a->frame]);
        if (!served || !server_advancement_announce(&p->e, key, a))
            game_chat(g, "%s", i18n_fmt(key, player_name(), disp, NULL, NULL, NULL, NULL, NULL, NULL));
    }
    if (served) return;
    if (a->show_toast && (!w || !w->is_remote)) toasts_add_advancement(a);
}

/* PlayerAdvancements.grantCriterion: progressChanged, the rewards and the announcement when it completes, and then
 * ensureVisibility of a done advancement (granted now or before) */
static int grant_index(Player *p, Advancement *a, int ci) {
    AdvProgress *pr = progress_for(p);
    pr_get(pr, a);
    int was_done = is_done(pr, a), granted = 0;
    if (ci >= 0 && !CRIT(pr, a, ci)) {
        CRIT(pr, a, ci) = 1;
        CRIT_TIME(pr, a, ci) = (int64_t)time(NULL);
        pr->dirty = 1;
        set_add(pr->prog_changed, &pr->prog_changed_n, pr->in_prog_changed, a->index);
        granted = 1;
        if (!was_done && is_done(pr, a)) on_completed(p, a);
    }
    if (is_done(pr, a)) pr_ensure_visibility(pr, a);
    return granted;
}

int adv_grant(Player *p, Advancement *a, const char *criterion) {
    if (!a || a->client) return 0;
    advancements_init();
    return grant_index(p, a, criterion_index(a, criterion));
}

/* PlayerAdvancements.revokeCriterion: progressChanged, and ensureVisibility once nothing is left */
int adv_revoke(Player *p, Advancement *a, const char *criterion) {
    if (!a || a->client) return 0;
    advancements_init();
    AdvProgress *pr = progress_for(p);
    pr_get(pr, a);
    int ci = criterion_index(a, criterion), revoked = 0;
    if (ci >= 0 && CRIT(pr, a, ci)) {
        CRIT(pr, a, ci) = 0;
        CRIT_TIME(pr, a, ci) = 0;
        pr->dirty = 1;
        set_add(pr->prog_changed, &pr->prog_changed_n, pr->in_prog_changed, a->index);
        revoked = 1;
    }
    if (!has_progress(pr, a)) pr_ensure_visibility(pr, a);
    return revoked;
}

static int book_unlocked(RecipeBookState *bk, const char *recipe) {
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    return strmap_get(&bk->unlocked, nm) != NULL;
}

int adv_recipe_unlocked(const char *recipe) { return book_unlocked(&BK_local, recipe); }

/* ---- the same four calls for a player the server serves (advancements.h) ---- */
int adv_player_recipe_unlocked(Player *p, const char *recipe) { return book_unlocked(book_for(p), recipe); }

/* RecipeBookServer.remove's book half: every recipe of the list the book has is locked (RecipeBook.lock clears it
 * from recipes and newRecipes); the ones that were are handed back (malloc'd names) for SPacketRecipeBook REMOVE */
int adv_player_recipe_lock(Player *p, const char *const *names, int n, char ***removed) {
    RecipeBookState *bk = book_for(p);
    char **out = xmalloc(sizeof(char *) * (size_t)(n > 0 ? n : 1));
    int k = 0;
    for (int i = 0; i < n; i++) {
        char nm[112];
        norm_id(names[i], nm, sizeof nm);
        void *v = strmap_get(&bk->unlocked, nm);
        if (!v) continue;
        free(v);
        strmap_put(&bk->unlocked, nm, NULL);
        if (strmap_get(&bk->new_recipes, nm)) strmap_put(&bk->new_recipes, nm, NULL);
        out[k++] = xstrdup(nm);
    }
    if (k) {   /* drop the locked names so the unlocked count stays right */
        StrMap keep;
        memset(&keep, 0, sizeof keep);
        for (uint32_t i = 0; i < bk->unlocked.cap; i++)
            if (bk->unlocked.keys && bk->unlocked.keys[i] && bk->unlocked.vals[i]) strmap_put(&keep, bk->unlocked.keys[i], bk->unlocked.vals[i]);
        strmap_free(&bk->unlocked);
        bk->unlocked = keep;
        if (bk == &BK_local) recipe_book_recipes_updated();   /* no server: the client's own book changed */
    }
    *removed = out;
    return k;
}

int adv_player_recipe_is_new(Player *p, const char *recipe) {
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    return strmap_get(&book_for(p)->new_recipes, nm) != NULL;
}

void adv_player_recipe_mark_seen(Player *p, const char *recipe) {
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    RecipeBookState *bk = book_for(p);
    if (strmap_get(&bk->new_recipes, nm)) strmap_put(&bk->new_recipes, nm, NULL);
}

void adv_player_recipe_book_settings(Player *p, int gui_open, int filtering) {
    RecipeBookState *bk = book_for(p);
    bk->gui_open = gui_open != 0;
    bk->filtering = filtering != 0;
}

int adv_player_recipe_book_gui_open(Player *p) { return book_for(p)->gui_open; }
int adv_player_recipe_book_filtering(Player *p) { return book_for(p)->filtering; }

/* RecipeBookServer's "unlocked since the last packet" list, handed over: the caller frees the names and the array */
int adv_player_take_new_recipes(Player *p, char ***names) {
    RecipeBookState *bk = book_for(p);
    *names = bk->pending;
    int n = bk->pending_count;
    bk->pending = NULL;
    bk->pending_count = 0;
    return n;
}

int adv_player_obtained(Player *p, const Advancement *a, int criterion, int64_t *when) {
    AdvProgress *pr = progress_for(p);
    if (!a || criterion < 0 || criterion >= a->criteria_count) return 0;
    if (when) *when = CRIT_TIME(pr, a, criterion);
    return CRIT(pr, a, criterion);
}

int adv_player_is_done(Player *p, const Advancement *a) { return is_done(progress_for(p), a); }
int adv_player_has_progress(Player *p, const Advancement *a) { return has_progress(progress_for(p), a); }

int adv_unlocked_recipe_count(void) { return (int)BK_local.unlocked.count; }

int adv_recipe_is_new(const char *recipe) {
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    return strmap_get(&BK_local.new_recipes, nm) != NULL;
}

void adv_recipe_mark_seen(const char *recipe) {
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    if (strmap_get(&BK_local.new_recipes, nm)) strmap_put(&BK_local.new_recipes, nm, NULL);
}

int adv_recipe_book_gui_open(void) { return BK_local.gui_open; }
int adv_recipe_book_filtering(void) { return BK_local.filtering; }
void adv_recipe_book_set_settings(int gui_open, int filtering) { BK_local.gui_open = gui_open != 0; BK_local.filtering = filtering != 0; }

/* CraftingManager.REGISTRY name of recipe index i ("recipes/stick.json" -> "minecraft:stick") */
static void book_recipe_name(int i, char *out, size_t n) {
    const char *p = crafting_recipe_name(i);
    if (strchr(p, ':')) { snprintf(out, n, "%s", p); return; }   /* a mod's recipe: already "<mod>:<name>" */
    if (!strncmp(p, "recipes/", 8)) p += 8;
    snprintf(out, n, "minecraft:%s", p);
    char *dot = strrchr(out, '.');
    if (dot && !strcmp(dot, ".json")) *dot = 0;
}

/* A new RecipeBookClient (NetHandlerPlayClient.handleJoinGame creates the player with an empty book). */
void adv_recipe_book_clear(void) { book_clear(&BK_local); }

/* NetHandlerPlayClient.handleRecipeBook: the settings, then REMOVE (lock), INIT (unlock all, then markNew the
 * displayed ones) or ADD (unlock + markNew + RecipeToast.addOrUpdate per recipe). Ids are CraftingManager.REGISTRY ids;
 * the 11 special recipes (0..10) are dynamic, which RecipeBook.unlock skips; unknown ids are ignored (vanilla fails on
 * the null recipe). */
void adv_recipe_book_apply(int state, int gui_open, int filtering, const int *ids, int n, const int *shown, int m) {
    BK_local.gui_open = gui_open != 0;
    BK_local.filtering = filtering != 0;
    int total = crafting_recipe_count();
    char nm[160];
    for (int i = 0; i < n; i++) {
        int idx = ids[i] - 11;
        if (idx < 0 || idx >= total) continue;
        book_recipe_name(idx, nm, sizeof nm);
        if (state == 2) {                                                  /* REMOVE: lock */
            if (strmap_get(&BK_local.unlocked, nm)) { free(strmap_get(&BK_local.unlocked, nm)); strmap_put(&BK_local.unlocked, nm, NULL); }
            if (strmap_get(&BK_local.new_recipes, nm)) strmap_put(&BK_local.new_recipes, nm, NULL);
            continue;
        }
        if (!strmap_get(&BK_local.unlocked, nm)) strmap_put(&BK_local.unlocked, nm, xstrdup(nm));
        if (state == 1) {                                                  /* ADD */
            strmap_put(&BK_local.new_recipes, nm, (void *)1);
            ItemStack out;
            if (crafting_recipe_result(idx, &out) && !stack_empty(&out)) toasts_add_recipe(out.id, out.damage);
            stack_free(&out);
        }
    }
    for (int i = 0; state == 0 && i < m; i++) {
        int idx = shown[i] - 11;
        if (idx < 0 || idx >= total) continue;
        book_recipe_name(idx, nm, sizeof nm);
        strmap_put(&BK_local.new_recipes, nm, (void *)1);
    }
    if (state == 2) {   /* drop the locked names so the unlocked count stays right */
        StrMap keep;
        memset(&keep, 0, sizeof keep);
        for (uint32_t i = 0; i < BK_local.unlocked.cap; i++)
            if (BK_local.unlocked.keys && BK_local.unlocked.keys[i] && BK_local.unlocked.vals[i]) strmap_put(&keep, BK_local.unlocked.keys[i], BK_local.unlocked.vals[i]);
        strmap_free(&BK_local.unlocked);
        BK_local.unlocked = keep;
    }
    recipe_book_recipes_updated();   /* gui sweep: handleRecipeBook ends with the open screen's recipesUpdated */
}

static Nbt *book_write(RecipeBookState *bk, const char *name) {
    Nbt *t = nbt_new(TAG_COMPOUND, name);
    nbt_set_int(t, TAG_BYTE, "isGuiOpen", bk->gui_open);
    nbt_set_int(t, TAG_BYTE, "isFilteringCraftable", bk->filtering);
    /* getRecipes / getDisplayedRecipes: the set bits in registry order */
    Nbt *rl = nbt_list("recipes", TAG_STRING), *dl = nbt_list("toBeDisplayed", TAG_STRING);
    int total = crafting_recipe_count();
    char nm[160];
    for (int i = 0; i < total; i++) {
        book_recipe_name(i, nm, sizeof nm);
        if (strmap_get(&bk->unlocked, nm)) { Nbt *s = nbt_new(TAG_STRING, NULL); s->str = xstrdup(nm); nbt_add(rl, s); }
    }
    for (int i = 0; i < total; i++) {
        book_recipe_name(i, nm, sizeof nm);
        if (strmap_get(&bk->new_recipes, nm)) { Nbt *s = nbt_new(TAG_STRING, NULL); s->str = xstrdup(nm); nbt_add(dl, s); }
    }
    nbt_add(t, rl);
    nbt_add(t, dl);
    return t;
}

Nbt *adv_recipe_book_write(const char *name) { return book_write(&BK_local, name); }
Nbt *adv_player_recipe_book_write(Player *p, const char *name) { return book_write(book_for(p), name); }

static int book_known_recipe(const char *nm) {
    int total = crafting_recipe_count();
    char buf[160];
    for (int i = 0; i < total; i++) { book_recipe_name(i, buf, sizeof buf); if (!strcmp(buf, nm)) return 1; }
    return 0;
}

static void book_read(RecipeBookState *bk, const Nbt *t) {
    book_clear(bk);
    if (!t || t->type != TAG_COMPOUND) return;
    bk->gui_open = nbt_int(t, "isGuiOpen", 0) != 0;
    bk->filtering = nbt_int(t, "isFilteringCraftable", 0) != 0;
    char nm[112];
    const Nbt *rl = nbt_get(t, "recipes");
    for (int i = 0; rl && rl->type == TAG_LIST && i < rl->count; i++) {
        const Nbt *s = rl->children[i];
        if (s->type != TAG_STRING || !s->str) continue;
        norm_id(s->str, nm, sizeof nm);
        if (!book_known_recipe(nm)) { log_info("Tried to load unrecognized recipe: %s removed now.", nm); continue; }
        if (!strmap_get(&bk->unlocked, nm)) strmap_put(&bk->unlocked, nm, xstrdup(nm));   /* unlock */
    }
    const Nbt *dl = nbt_get(t, "toBeDisplayed");
    for (int i = 0; dl && dl->type == TAG_LIST && i < dl->count; i++) {
        const Nbt *s = dl->children[i];
        if (s->type != TAG_STRING || !s->str) continue;
        norm_id(s->str, nm, sizeof nm);
        if (!book_known_recipe(nm)) { log_info("Tried to load unrecognized recipe: %s removed now.", nm); continue; }
        strmap_put(&bk->new_recipes, nm, (void *)1);   /* markNew */
    }
}

void adv_recipe_book_read(const Nbt *t) { book_read(&BK_local, t); }
void adv_player_recipe_book_read(Player *p, const Nbt *t) { book_read(book_for(p), t); }

/* ================================================================== trigger dispatch */
typedef int (*CondTest)(const AdvConditions *c, Player *p, void *ctx);

static int has_listeners(const AdvProgress *pr, AdvTrigger t) {
    for (int i = 0; i < R.listener_count[t]; i++) {
        const Listener *l = &R.listeners[t][i];
        if (!CRIT(pr, l->a, l->ci) && !is_done(pr, l->a)) return 1;
    }
    return 0;
}

static void fire(Player *p, AdvTrigger t, CondTest test, void *ctx) {
    if (!world_ok(p)) return;
    advancements_init();
    int n = R.listener_count[t];
    if (n == 0) return;
    const AdvProgress *pr = progress_for(p);
    Listener *hits = NULL;
    int hit_count = 0;
    for (int i = 0; i < n; i++) {
        const Listener *l = &R.listeners[t][i];
        if (CRIT(pr, l->a, l->ci) || is_done(pr, l->a)) continue;
        if (!test(l->a->criteria[l->ci].cond, p, ctx)) continue;
        hits = xrealloc(hits, sizeof(Listener) * (size_t)(hit_count + 1));
        hits[hit_count++] = *l;
    }
    for (int i = 0; i < hit_count; i++) grant_index(p, hits[i].a, hits[i].ci);
    free(hits);
}

/* ---- per trigger tests ---- */
static int t_always(const AdvConditions *c, Player *p, void *ctx) { (void)c; (void)p; (void)ctx; return 1; }

static int t_inventory(const AdvConditions *c, Player *p, void *ctx) {
    (void)ctx;
    int full = 0, empty = 0, occupied = 0;
    char matched[64];
    int n = c->item_count < 64 ? c->item_count : 64;
    memset(matched, 0, sizeof matched);
    ItemStack *slots[INV_MAIN + INV_ARMOR + 1];
    int ns = 0;
    for (int i = 0; i < INV_MAIN; i++) slots[ns++] = &p->main[i];
    for (int i = 0; i < INV_ARMOR; i++) slots[ns++] = &p->armor[i];
    slots[ns++] = &p->offhand;
    for (int i = 0; i < ns; i++) {
        ItemStack *st = slots[i];
        if (stack_empty(st)) { empty++; continue; }
        occupied++;
        if (st->count >= stack_max_size(st)) full++;
        for (int k = 0; k < n; k++) if (!matched[k] && item_pred_test(&c->items[k], st)) matched[k] = 1;
    }
    if (!mm_test(&c->full, (float)full) || !mm_test(&c->empty, (float)empty) || !mm_test(&c->occupied, (float)occupied)) return 0;
    for (int k = 0; k < n; k++) if (!matched[k]) return 0;
    return 1;
}

static int t_location(const AdvConditions *c, Player *p, void *ctx) {
    (void)ctx;
    return loc_pred_test(&c->m->location, p->e.world, (float)p->e.posX, (float)p->e.posY, (float)p->e.posZ);
}

typedef struct { Entity *e; const DamageSource *s; } KillCtx;
static int t_killed(const AdvConditions *c, Player *p, void *ctx) {
    KillCtx *k = ctx;
    if (!dmgsrc_pred_test(&c->m->killing_blow, p, k->s)) return 0;
    return entity_pred_test(&c->m->entity, p, k->e);
}

typedef struct { Entity *e; const DamageSource *s; float dealt, taken; int blocked; } HurtCtx;
static int t_player_hurt_entity(const AdvConditions *c, Player *p, void *ctx) {
    HurtCtx *h = ctx;
    if (!damage_pred_test(&c->m->damage, p, h->s, h->dealt, h->taken, h->blocked)) return 0;
    return entity_pred_test(&c->m->entity, p, h->e);
}
static int t_entity_hurt_player(const AdvConditions *c, Player *p, void *ctx) {
    HurtCtx *h = ctx;
    return damage_pred_test(&c->m->damage, p, h->s, h->dealt, h->taken, h->blocked);
}

static int t_recipe(const AdvConditions *c, Player *p, void *ctx) { (void)p; return !strcmp(c->recipe, (const char *)ctx); }

static int t_enter_block(const AdvConditions *c, Player *p, void *ctx) { (void)p; return block_pred_test(&c->block, *(BState *)ctx); }

typedef struct { int x, y, z; BState s; const ItemStack *item; } PlaceCtx;
static int t_placed(const AdvConditions *c, Player *p, void *ctx) {
    PlaceCtx *pc = ctx;
    if (!block_pred_test(&c->block, pc->s)) return 0;
    if (!loc_pred_test(&c->m->location, p->e.world, (float)pc->x, (float)pc->y, (float)pc->z)) return 0;
    return item_pred_test(&c->item, pc->item);
}

static int t_item(const AdvConditions *c, Player *p, void *ctx) { (void)p; return item_pred_test(&c->item, (const ItemStack *)ctx); }

typedef struct { Entity *a, *b, *child; } BredCtx;
static int t_bred(const AdvConditions *c, Player *p, void *ctx) {
    BredCtx *b = ctx;
    if (!entity_pred_test(&c->m->child, p, b->child)) return 0;
    return (entity_pred_test(&c->m->parent, p, b->a) && entity_pred_test(&c->m->partner, p, b->b)) ||
           (entity_pred_test(&c->m->parent, p, b->b) && entity_pred_test(&c->m->partner, p, b->a));
}

static int t_entity(const AdvConditions *c, Player *p, void *ctx) { return entity_pred_test(&c->m->entity, p, (Entity *)ctx); }

typedef struct { int from, to; } DimCtx;
static int t_dimension(const AdvConditions *c, Player *p, void *ctx) {
    (void)p;
    DimCtx *d = ctx;
    if (c->from_dim != NO_DIM && c->from_dim != d->from) return 0;
    return c->to_dim == NO_DIM || c->to_dim == d->to;
}

typedef struct { double x, y, z; int duration; } PosCtx;
static int t_nether_travel(const AdvConditions *c, Player *p, void *ctx) {
    PosCtx *e = ctx;
    World *w = p->e.world;
    if (!loc_pred_test(&c->m->entered, w, (float)e->x, (float)e->y, (float)e->z)) return 0;
    if (!loc_pred_test(&c->m->exited, w, (float)p->e.posX, (float)p->e.posY, (float)p->e.posZ)) return 0;
    return dist_pred_test(&c->m->distance, e->x, e->y, e->z, p->e.posX, p->e.posY, p->e.posZ);
}

static int t_levitation(const AdvConditions *c, Player *p, void *ctx) {
    PosCtx *e = ctx;
    if (!dist_pred_test(&c->m->distance, e->x, e->y, e->z, p->e.posX, p->e.posY, p->e.posZ)) return 0;
    return mm_test(&c->duration, (float)e->duration);
}

static int t_beacon(const AdvConditions *c, Player *p, void *ctx) { (void)p; return mm_test(&c->level, (float)*(int *)ctx); }
static int t_ender_eye(const AdvConditions *c, Player *p, void *ctx) { (void)p; return mm_test_sq(&c->distance_mm, *(double *)ctx); }

typedef struct { Entity *villager; const ItemStack *item; } TradeCtx;
static int t_trade(const AdvConditions *c, Player *p, void *ctx) {
    TradeCtx *t = ctx;
    return entity_pred_test(&c->m->villager, p, t->villager) && item_pred_test(&c->item, t->item);
}

static int t_brewed(const AdvConditions *c, Player *p, void *ctx) {
    (void)p;
    return !c->has_potion || !strcmp(c->potion, (const char *)ctx);
}

typedef struct { const ItemStack *item; int n; } ItemIntCtx;
static int t_enchanted(const AdvConditions *c, Player *p, void *ctx) {
    (void)p;
    ItemIntCtx *e = ctx;
    return item_pred_test(&c->item, e->item) && mm_test(&c->levels, (float)e->n);
}

static int t_durability(const AdvConditions *c, Player *p, void *ctx) {
    (void)p;
    ItemIntCtx *e = ctx;
    if (!item_pred_test(&c->item, e->item)) return 0;
    const Item *it = item_by_id(e->item->id);
    int max = it ? it->max_damage : 0;
    if (!mm_test(&c->durability, (float)(max - e->n))) return 0;
    return mm_test(&c->delta, (float)(e->item->damage - e->n));
}

static int t_effects(const AdvConditions *c, Player *p, void *ctx) { (void)ctx; return effects_pred_test(&c->m->effects, &p->e); }

static int t_cured(const AdvConditions *c, Player *p, void *ctx) {
    BredCtx *b = ctx;
    return entity_pred_test(&c->m->zombie, p, b->a) && entity_pred_test(&c->m->villager, p, b->b);
}

/* ---- public trigger API ---- */
void adv_trigger_inventory_changed(Player *p) { fire(p, TRIG_INVENTORY_CHANGED, t_inventory, NULL); }
void adv_trigger_location(Player *p) { fire(p, TRIG_LOCATION, t_location, NULL); }
void adv_trigger_slept_in_bed(Player *p) { fire(p, TRIG_SLEPT_IN_BED, t_location, NULL); }
void adv_trigger_tick(Player *p) { if (R.listener_count[TRIG_TICK]) fire(p, TRIG_TICK, t_always, NULL); }

void adv_trigger_player_killed_entity(Player *p, Entity *killed, const DamageSource *src) {
    KillCtx k = {killed, src};
    fire(p, TRIG_PLAYER_KILLED_ENTITY, t_killed, &k);
}

void adv_trigger_entity_killed_player(Player *p, Entity *killer, const DamageSource *src) {
    KillCtx k = {killer, src};
    fire(p, TRIG_ENTITY_KILLED_PLAYER, t_killed, &k);
}

void adv_trigger_player_hurt_entity(Player *p, Entity *victim, const DamageSource *src, float dealt, float taken, int blocked) {
    HurtCtx h = {victim, src, dealt, taken, blocked};
    fire(p, TRIG_PLAYER_HURT_ENTITY, t_player_hurt_entity, &h);
}

void adv_trigger_entity_hurt_player(Player *p, const DamageSource *src, float dealt, float taken, int blocked) {
    HurtCtx h = {&p->e, src, dealt, taken, blocked};
    fire(p, TRIG_ENTITY_HURT_PLAYER, t_entity_hurt_player, &h);
}

void adv_trigger_recipe_unlocked(Player *p, const char *recipe) {
    if (!world_ok(p) || !recipe) return;
    char nm[112];
    norm_id(recipe, nm, sizeof nm);
    RecipeBookState *bk = book_for(p);
    if (!strmap_get(&bk->unlocked, nm)) {
        strmap_put(&bk->unlocked, nm, xstrdup(nm));
        strmap_put(&bk->new_recipes, nm, (void *)1);   /* RecipeBookServer.add: markNew */
        register_recipe(nm);
        if (bk == &BK_local) {
            /* NetHandlerPlayClient.handleRecipeBook (ADD): RecipeToast.addOrUpdate with the recipe's output.
             * A served player is told with SPacketRecipeBook instead (server_send.c walks pending_new). */
            for (int i = 0; i < R.recipe_count; i++) {
                const RecipeInfo *ri = &R.recipes[i];
                if (strcmp(ri->name, nm)) continue;
                if (ri->result_id > 0) toasts_add_recipe(ri->result_id, ri->result_data < 0 ? 0 : ri->result_data);
                break;
            }
            recipe_book_recipes_updated();   /* gui sweep: and the open screen's recipesUpdated */
        } else {
            bk->pending = xrealloc(bk->pending, sizeof(char *) * (size_t)(bk->pending_count + 1));
            bk->pending[bk->pending_count++] = xstrdup(nm);
        }
    }
    fire(p, TRIG_RECIPE_UNLOCKED, t_recipe, nm);
}

void adv_trigger_enter_block(Player *p, BState state) { fire(p, TRIG_ENTER_BLOCK, t_enter_block, &state); }

void adv_trigger_placed_block(Player *p, int x, int y, int z, const ItemStack *item) {
    if (!world_ok(p)) return;
    ItemStack none = {0};
    PlaceCtx pc = {x, y, z, world_get_state(p->e.world, x, y, z), item ? item : &none};
    fire(p, TRIG_PLACED_BLOCK, t_placed, &pc);
}

void adv_trigger_consume_item(Player *p, const ItemStack *item) {
    if (item) fire(p, TRIG_CONSUME_ITEM, t_item, (void *)item);
}

void adv_trigger_bred_animals(Player *p, Entity *parent, Entity *partner, Entity *child) {
    BredCtx b = {parent, partner, child};
    fire(p, TRIG_BRED_ANIMALS, t_bred, &b);
}

void adv_trigger_tame_animal(Player *p, Entity *animal) { fire(p, TRIG_TAME_ANIMAL, t_entity, animal); }

void adv_trigger_changed_dimension(Player *p, int from, int to) {
    DimCtx d = {from, to};
    fire(p, TRIG_CHANGED_DIMENSION, t_dimension, &d);
}

void adv_trigger_nether_travel(Player *p, double x, double y, double z) {
    PosCtx c = {x, y, z, 0};
    fire(p, TRIG_NETHER_TRAVEL, t_nether_travel, &c);
}

void adv_trigger_construct_beacon(Player *p, int levels) { fire(p, TRIG_CONSTRUCT_BEACON, t_beacon, &levels); }
void adv_trigger_used_ender_eye(Player *p, double d) { fire(p, TRIG_USED_ENDER_EYE, t_ender_eye, &d); }
void adv_trigger_summoned_entity(Player *p, Entity *e) { fire(p, TRIG_SUMMONED_ENTITY, t_entity, e); }

void adv_trigger_villager_trade(Player *p, Entity *villager, const ItemStack *item) {
    ItemStack none = {0};
    TradeCtx t = {villager, item ? item : &none};
    fire(p, TRIG_VILLAGER_TRADE, t_trade, &t);
}

void adv_trigger_brewed_potion(Player *p, const char *potion_type) {
    char nm[64];
    norm_id(potion_type ? potion_type : "empty", nm, sizeof nm);
    fire(p, TRIG_BREWED_POTION, t_brewed, nm);
}

void adv_trigger_enchanted_item(Player *p, const ItemStack *item, int levels) {
    ItemIntCtx c = {item, levels};
    if (item) fire(p, TRIG_ENCHANTED_ITEM, t_enchanted, &c);
}

void adv_trigger_effects_changed(Player *p) { fire(p, TRIG_EFFECTS_CHANGED, t_effects, NULL); }

void adv_trigger_cured_zombie_villager(Player *p, Entity *zombie, Entity *villager) {
    BredCtx b = {zombie, villager, NULL};
    fire(p, TRIG_CURED_ZOMBIE_VILLAGER, t_cured, &b);
}

void adv_trigger_levitation(Player *p, double x, double y, double z, int duration) {
    PosCtx c = {x, y, z, duration};
    fire(p, TRIG_LEVITATION, t_levitation, &c);
}

void adv_trigger_used_totem(Player *p, const ItemStack *item) { if (item) fire(p, TRIG_USED_TOTEM, t_item, (void *)item); }

void adv_trigger_item_durability_changed(Player *p, const ItemStack *item, int new_damage) {
    ItemIntCtx c = {item, new_damage};
    if (item) fire(p, TRIG_ITEM_DURABILITY_CHANGED, t_durability, &c);
}

/* ================================================================== event hooks */
static Player *as_local_player(Entity *e) {
    return e && e->kind == ENT_PLAYER && e->player && world_ok(e->player) ? e->player : NULL;
}

/* EntityLivingBase.onDeath / EntityPlayerMP.onDeath: the kill is the ATTACKING entity's (getAttackingEntity: the
 * combat tracker's best attacker, else attackingPlayer, else revengeTarget - a mob knocked off a cliff by a player
 * is still that player's kill), through its awardKillScore: Entity's fires entity_killed_player for a player victim,
 * EntityPlayerMP's (not for itself) counts playerKills / mobKills and fires player_killed_entity. stat.killEntity
 * is onKillEntity's, the damage's true source's. */
void adv_on_death(Entity *victim, const DamageSource *src) {
    if (!victim) return;
    Player *vp = as_local_player(victim);
    Entity *attacker = combat_death_attacker(victim);
    if (!attacker) attacker = combat_attacking_entity(victim);   /* before (or without) CombatTracker's onDeath */
    Player *ap = as_local_player(attacker);
    if (vp) {
        if (attacker && attacker->kind != ENT_PLAYER) stat_add_entity(vp, "stat.entityKilledBy.", attacker);
        if (attacker) {
            adv_trigger_entity_killed_player(vp, attacker, src);
            if (ap && ap != vp) {
                stat_add(ap, "stat.playerKills", 1);
                adv_trigger_player_killed_entity(ap, victim, src);
            }
        }
        stat_add(vp, "stat.deaths", 1);
        stat_take(vp, "stat.timeSinceDeath");   /* takeStat: the player's own table */
        return;
    }
    if (ap && attacker != victim) {
        stat_add(ap, victim->kind == ENT_PLAYER ? "stat.playerKills" : "stat.mobKills", 1);
        adv_trigger_player_killed_entity(ap, victim, src);
    }
    Player *kp = as_local_player(src ? src->source : NULL);
    if (kp) stat_add_entity(kp, "stat.killEntity.", victim);   /* EntityPlayer.onKillEntity */
}

void adv_on_damage(Entity *victim, const DamageSource *src, float dealt, float taken, int blocked) {
    Player *vp = as_local_player(victim);
    if (vp) {
        /* stat.damageTaken is recorded where the health is actually lost (entity_living.c damage_entity) */
        adv_trigger_entity_hurt_player(vp, src, dealt, taken, blocked);
    }
    Player *ap = as_local_player(src ? src->source : NULL);
    if (ap && victim != &ap->e) {
        /* stat.damageDealt is recorded by the melee attack (combat.c player_attack_entity), not per damage event */
        adv_trigger_player_hurt_entity(ap, victim, src, dealt, taken, blocked);
    }
}

/* World.getPlayerEntityByUUID: any player of that world - with the client/server split every player is an
 * EntityPlayerMP in the server's world, none of which is the client's own g->player */
static Player *player_by_uuid(World *w, int64_t most, int64_t least) {
    for (int i = 0; w && i < world_player_count(w); i++) {
        Entity *e = world_player_at(w, i);
        Player *p = e ? e->player : NULL;
        if (p && p->e.uuid_most == most && p->e.uuid_least == least && world_ok(p)) return p;
    }
    return NULL;
}

void adv_on_bred(Entity *parent, Entity *partner, Entity *child) {
    if (!parent) return;
    Player *p = NULL;
    if (parent->lv && parent->lv->has_love_cause) p = player_by_uuid(parent->world, parent->lv->love_most, parent->lv->love_least);
    if (!p && partner && partner->lv && partner->lv->has_love_cause)
        p = player_by_uuid(partner->world, partner->lv->love_most, partner->lv->love_least);
    if (!p) return;
    stat_add(p, "stat.animalsBred", 1);
    adv_trigger_bred_animals(p, parent, partner, child);
}

void adv_on_tamed(Entity *animal, Entity *player) {
    Player *p = as_local_player(player);
    if (p) adv_trigger_tame_animal(p, animal);
}

/* BlockPumpkin.trySpawnGolem / BlockSkull.checkWitherSpawn: every EntityPlayerMP within the grown box */
void adv_on_summoned(Entity *e, double range) {
    if (!e || !e->world) return;
    AABB box = aabb_grow(e->bb, range, range, range);
    for (int i = 0; i < world_player_count(e->world); i++) {
        Entity *pe = world_player_at(e->world, i);
        Player *p = pe ? pe->player : NULL;
        if (p && world_ok(p) && aabb_intersects(box, p->e.bb)) adv_trigger_summoned_entity(p, e);
    }
}

void adv_on_cured(Entity *zombie, Entity *villager, int64_t most, int64_t least) {
    Player *p = zombie ? player_by_uuid(zombie->world, most, least) : NULL;
    if (p) adv_trigger_cured_zombie_villager(p, zombie, villager);
}

void adv_on_trade(Entity *villager, Entity *player, const ItemStack *sold) {
    Player *p = as_local_player(player);
    if (!p) return;
    stat_add(p, "stat.tradedWithVillager", 1);
    adv_trigger_villager_trade(p, villager, sold);
}

void adv_on_totem(Entity *e, const ItemStack *totem) {
    Player *p = as_local_player(e);
    if (!p) return;
    stat_add_item(p, "stat.useItem.", totem->id, 1);
    adv_trigger_used_totem(p, totem);
}

void adv_on_crafted(Player *p, const ItemStack *grid, int w, int h, int amount) {
    if (!world_ok(p) || !grid) return;
    advancements_init();
    ItemStack out;
    int idx = crafting_find(grid, w, h, &out);
    if (idx < 0 || stack_empty(&out)) { stack_free(&out); return; }
    /* ItemStack.onCrafting(world, player, amountCrafted), only when it is above 0 */
    if (amount > 0) stat_add_item(p, "stat.craftItem.", out.id, amount);
    /* SlotCrafting.onCrafting -> EntityPlayer.unlockRecipes(the recipe used), unless it is dynamic */
    char nm[200];
    if (crafting_recipe_registry_name(idx, nm, sizeof nm)) adv_trigger_recipe_unlocked(p, nm);
    stack_free(&out);
}

/* ================================================================== session tick / persistence */

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static uint32_t inventory_hash(Player *p) {
    uint32_t h = 2166136261u;
    ItemStack *slots[INV_MAIN + INV_ARMOR + 1];
    int ns = 0;
    for (int i = 0; i < INV_MAIN; i++) slots[ns++] = &p->main[i];
    for (int i = 0; i < INV_ARMOR; i++) slots[ns++] = &p->armor[i];
    slots[ns++] = &p->offhand;
    for (int i = 0; i < ns; i++) {
        const ItemStack *s = slots[i];
        int e = stack_empty(s);
        h = mix(h, e ? 0u : (uint32_t)s->id);
        h = mix(h, e ? 0u : (uint32_t)s->count);
        h = mix(h, e ? 0u : (uint32_t)s->damage);
        h = mix(h, e || !s->tag ? 0u : (uint32_t)s->tag->count + 1u);
    }
    return h;
}

static uint32_t effects_hash(Entity *e) {
    uint32_t h = 2166136261u;
    for (int i = 0; e->lv && i < e->lv->effect_count; i++) {
        const Effect *ef = &e->lv->effects[i];
        h = mix(h, (uint32_t)ef->potion);
        h = mix(h, (uint32_t)ef->amplifier);
        h = mix(h, (uint32_t)(ef->ambient | ef->particles << 1));
    }
    return h;
}


/* the per-player tracker half of AdvProgress starts over for a new player object */
static void tracker_init(AdvProgress *pr, Player *p) {
    Entity *e = &p->e;
    pr->player = p;
    pr->dimension = e->world ? e->world->dimension : 0;
    pr->inv_hash = 0; pr->have_inv = 0;
    pr->have_nether = 0;
    pr->levitating = 0;
    pr->last_x = e->posX; pr->last_y = e->posY; pr->last_z = e->posZ;
    pr->eff_hash = effects_hash(e);
    pr->sleeping = p->sleeping;
}

/* EntityPlayerMP.enteredNetherPosition (saved as "enteredNetherPosition" {x, y, z}) */
int adv_entered_nether(Player *p, double out[3]) {
    AdvProgress *pr = progress_for(p);
    if (!p || pr->player != p || !pr->have_nether) return 0;
    out[0] = pr->nether_x; out[1] = pr->nether_y; out[2] = pr->nether_z;
    return 1;
}

void adv_set_entered_nether(Player *p, double x, double y, double z) {
    if (!p) return;
    AdvProgress *pr = progress_for(p);
    if (pr->player != p) tracker_init(pr, p);
    pr->have_nether = 1;
    pr->nether_x = x; pr->nether_y = y; pr->nether_z = z;
}

/* PlayerAdvancements.flushDirty, for one player and its own progress */
static void tick_player(Player *p, AdvProgress *pr) {
    World *w = p ? p->e.world : NULL;
    if (!p || !w || w->is_remote) return;
    advancements_init();
    Entity *e = &p->e;
    if (pr->player != p) tracker_init(pr, p);
#define S (*pr)
    /* PlayerList.transferPlayerToDimension / EntityPlayerMP.changeDimension */
    if (w->dimension != S.dimension) {
        int from = S.dimension, to = w->dimension;
        if (from == 0 && to == -1) { S.have_nether = 1; S.nether_x = S.last_x; S.nether_y = S.last_y; S.nether_z = S.last_z; }
        else if (from != -1 && to != 0) S.have_nether = 0;
        S.dimension = to;
        adv_trigger_changed_dimension(p, from, to);
        if (to == 0 && from == -1 && S.have_nether) adv_trigger_nether_travel(p, S.nether_x, S.nether_y, S.nether_z);
    }
    if (p->dead) { S.last_x = e->posX; S.last_y = e->posY; S.last_z = e->posZ; return; }
    adv_trigger_tick(p);
    /* potion effects: EntityPlayerMP.onNewPotionEffect / onChangedPotionEffect / onFinishedPotionEffect */
    uint32_t eh = effects_hash(e);
    int lev = entity_potion_amplifier(e, EFF_LEVITATION) >= 0;
    if (lev && !S.levitating) { S.levitating = 1; S.lev_x = e->posX; S.lev_y = e->posY; S.lev_z = e->posZ; S.lev_since = e->ticksExisted; }
    else if (!lev) S.levitating = 0;
    if (eh != S.eff_hash) { S.eff_hash = eh; adv_trigger_effects_changed(p); }
    if (S.levitating) adv_trigger_levitation(p, S.lev_x, S.lev_y, S.lev_z, e->ticksExisted - S.lev_since);
    if (e->ticksExisted % 20 == 0) adv_trigger_location(p);
    /* ContainerPlayer slot changes */
    uint32_t ih = inventory_hash(p);
    if (!S.have_inv || ih != S.inv_hash) { S.have_inv = 1; S.inv_hash = ih; adv_trigger_inventory_changed(p); }
    /* Entity.doBlockCollisions -> onInsideBlock */
    if (has_listeners(pr, TRIG_ENTER_BLOCK)) {
        AABB bb = e->bb;
        int x0 = floor_i(bb.minX + 0.001), y0 = floor_i(bb.minY + 0.001), z0 = floor_i(bb.minZ + 0.001);
        int x1 = floor_i(bb.maxX - 0.001), y1 = floor_i(bb.maxY - 0.001), z1 = floor_i(bb.maxZ - 0.001);
        if (world_is_area_loaded(w, x0, y0, z0, x1, y1, z1))
            for (int x = x0; x <= x1; x++)
                for (int y = y0; y <= y1; y++)
                    for (int z = z0; z <= z1; z++) adv_trigger_enter_block(p, world_get_state(w, x, y, z));
    }
    if (p->sleeping && !S.sleeping) adv_trigger_slept_in_bed(p);
    S.sleeping = p->sleeping;
    /* construct_beacon fires from TileEntityBeacon.updateSegmentColors itself (blocks), not from a poll here */
    S.last_x = e->posX; S.last_y = e->posY; S.last_z = e->posZ;
#undef S
}

/* the same pass for a player the server serves, run from sv_player_tick */
void advancements_tick_player(Player *p) {
    if (!p) return;
    AdvProgress *pr = progress_for(p);
    if (pr != &PR_local) tick_player(p, pr);
}

static int progress_path(Game *g, const char *sub, char *out, size_t n) {
    World *w = g ? g->world : NULL;
    Player *p = g ? g->player : NULL;
    if (!w || !p || w->is_remote || !w->dir[0]) return 0;
    char uuid[40];
    uuid_format(p->e.uuid_most, p->e.uuid_least, uuid);
    snprintf(out, n, "%s/%s/%s.json", w->dir, sub, uuid);
    return 1;
}

void advancements_load(Game *g) {
    advancements_init();
    adv_reset_progress();
    toasts_clear();
    memset(&PR_local.player, 0, sizeof PR_local - offsetof(AdvProgress, player));
    char path[1300];
    size_t len;
    char *txt = progress_path(g, "advancements", path, sizeof path) ? (char *)file_read(path, &len) : NULL;
    int n = pr_load(&PR_local, txt, path);
    if (txt) log_info("advancements: loaded progress of %d advancements from %s", n, path);
    free(txt);
    PR_local.dirty = 0;
}

void advancements_save(Game *g) {
    char path[1300], dir[1300];
    if (!progress_path(g, "advancements", path, sizeof path) || g->world->read_only || !R.loaded) return;
    snprintf(dir, sizeof dir, "%s/advancements", g->world->dir);
    dir_create(dir);
    char *json = adv_progress_to_json();
    if (!file_write(path, (const uint8_t *)json, strlen(json))) log_warn("advancements: couldn't save %s", path);
    free(json);
    PR_local.dirty = 0;
}

/* ---- PlayerAdvancements of a served player: <world>/advancements/<uuid>.json (advancements.h) ---- */
static int served_load(Player *p, const char *path, int fresh) {
    AdvProgress *pr = progress_for(p);
    if (pr == &PR_local) return 0;
    advancements_init();
    progress_clear(pr);
    if (fresh) tracker_init(pr, p);
    size_t len;
    char *txt = file_exists(path) ? (char *)file_read(path, &len) : NULL;
    int n = pr_load(pr, txt, path);
    free(txt);
    pr->dirty = 0;
    return n;
}

int adv_player_load(Player *p, const char *path) { return served_load(p, path, 1); }

/* PlayerAdvancements.reload (PlayerList.reloadResources after /reload): the listeners and every field start over and
 * load() reads the file again - which saveAllPlayerData wrote just before - against the new list */
int adv_player_reload(Player *p, const char *path) { return served_load(p, path, 0); }

int adv_player_save(Player *p, const char *path) {
    AdvProgress *pr = progress_for(p);
    if (pr == &PR_local) return 0;
    char *json = adv_progress_to_json_of(pr);
    int ok = file_write(path, (const uint8_t *)json, strlen(json));
    if (!ok) log_warn("advancements: couldn't save %s", path);
    free(json);
    pr->dirty = 0;
    return ok;
}

int adv_player_dirty(Player *p) { return progress_for(p)->dirty; }
