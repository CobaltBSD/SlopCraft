/* loot.c - net.minecraft.world.storage.loot: LootTable / LootPool / LootEntry (item, loot_table, empty) evaluation of
 * the JSON tables among the default resources (assets/minecraft/loot_tables), LootTable.fillInventory and
 * TileEntityLockableLoot.fillWithLoot. Functions: set_count, set_data, set_damage, furnace_smelt, looting_enchant,
 * set_nbt (SNBT, NBTTagCompound.merge), enchant_randomly, enchant_with_levels, set_attributes. Conditions:
 * killed_by_player, random_chance, random_chance_with_looting, entity_properties (on_fire), entity_scores (the
 * scoreboard in scoreboard.c). */
#include "entity_internal.h"
#include "assets.h"
#include "crafting.h"
#include "gui_enchant.h"
#include "scoreboard.h"   /* entity_scores (commands agent) */
#include "commands.h"

static StrMap g_tables;
static char g_world_tables[1100];   /* <world>/data/loot_tables, "" without a save */
static JVal g_empty_table;          /* LootTable.EMPTY_LOOT_TABLE (no pools) */

/* LootTableManager(new File(new File(worldDirectory, "data"), "loot_tables")), made by WorldServer.init: a new save
 * directory gets a fresh manager (empty cache). */
void loot_set_world_dir(const char *save_dir) {
    char d[sizeof g_world_tables];
    if (save_dir && save_dir[0]) snprintf(d, sizeof d, "%s/data/loot_tables", save_dir);
    else d[0] = 0;
    if (!strcmp(d, g_world_tables)) return;
    snprintf(g_world_tables, sizeof g_world_tables, "%s", d);
    for (uint32_t i = 0; i < g_tables.cap; i++)
        if (g_tables.keys && g_tables.keys[i] && g_tables.vals[i] != &g_empty_table) json_free(g_tables.vals[i]);
    strmap_free(&g_tables);
    memset(&g_tables, 0, sizeof g_tables);
}

/* ---- LootTableManager's Gson deserialization: a table that would throw loads as the empty table ----
 * Every class's deserializer is followed for what it requires (JsonUtils.getString / getFloat / getInt / getBoolean /
 * getJsonObject / getJsonArray and deserializeClass without a default throw when the member is missing or has the
 * wrong shape) and for the names it resolves (unknown entry types, functions, conditions, entity properties, items,
 * enchantments, attribute operations, equipment slots, entity targets, UUIDs and SNBT tags). */
static int jv_prim(const JVal *v) { return v && (v->type == J_STR || v->type == J_NUM || v->type == J_BOOL); }
static int jv_number(const JVal *v) { return v && v->type == J_NUM; }

/* new ResourceLocation(s) in the minecraft namespace: the lower-cased path, or NULL for another namespace */
static const char *rl_minecraft_path(const char *s, char *out, size_t n) {
    const char *c = strchr(s, ':');
    if (c) {
        if (c - s != 9 && c != s) return NULL;
        for (int i = 0; i < 9 && c - s == 9; i++) if ((s[i] | 32) != "minecraft"[i]) return NULL;
        s = c + 1;
    }
    size_t k = 0;
    for (; s[k] && k + 1 < n; k++) out[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]);
    out[k] = 0;
    return out;
}

/* JsonPrimitive.getAsString of a number keeps its text; of a boolean, "true" / "false" */
static const char *jv_string(const JVal *v, char *buf, size_t n) {
    if (!jv_prim(v)) return NULL;
    if (v->type == J_STR) return v->str;
    if (v->type == J_BOOL) return v->boolean ? "true" : "false";
    if (v->str) return v->str;
    snprintf(buf, n, "%.17g", v->num);
    return buf;
}

/* JsonPrimitive.getAsBoolean: a boolean, else Boolean.parseBoolean(getAsString()) */
static int jv_boolean(const JVal *v) {
    if (!v) return 0;
    if (v->type == J_BOOL) return v->boolean;
    if (v->type == J_STR && v->str) {
        const char *t = "true";
        int i = 0;
        for (; v->str[i] && t[i] && (v->str[i] | 32) == t[i]; i++) {}
        return i == 4 && !v->str[4];
    }
    return 0;
}

static int lv_range(const JVal *v) {   /* RandomValueRange.Serializer */
    if (jv_number(v)) return 1;
    return v && v->type == J_OBJ && jv_number(json_get(v, "min")) && jv_number(json_get(v, "max"));
}

static int lv_optional_int(const JVal *o, const char *k) { const JVal *v = json_get(o, k); return !v || jv_number(v); }
static int lv_optional_bool(const JVal *o, const char *k) { const JVal *v = json_get(o, k); return !v || jv_prim(v); }

static int lv_target(const JVal *v) {   /* LootContext.EntityTarget: nextString, then fromString */
    if (!v || !(v->type == J_STR || v->type == J_NUM)) return 0;
    char b[40];
    const char *s = jv_string(v, b, sizeof b);
    return !strcmp(s, "this") || !strcmp(s, "killer") || !strcmp(s, "killer_player");
}

static int lv_conditions(const JVal *list);

/* [luasys] Forge's LootFunctionManager / LootConditionManager: a mod's own, by name (entity_internal.h) */
int (*g_loot_mod_function_hook)(const char *name, const JVal *f, ItemStack *st, JRandom *rand, const LootCtx *ctx,
                                int validate);
int (*g_loot_mod_condition_hook)(const char *name, const JVal *c, JRandom *rand, const LootCtx *ctx, int validate);

/* LootConditionManager's and LootFunctionManager's own serializers (1.12.2): no mod may register these names */
static const char *const VANILLA_CONDITIONS[] = {"random_chance", "random_chance_with_looting", "entity_properties",
                                                 "killed_by_player", "entity_scores", NULL};
static const char *const VANILLA_FUNCTIONS[] = {"set_count", "enchant_with_levels", "enchant_randomly", "set_nbt",
                                                "furnace_smelt", "looting_enchant", "set_damage", "set_attributes",
                                                "set_data", NULL};

/* a ResourceLocation that names no vanilla serializer, lower-cased ("mymod:fn"), for the mods' own; NULL for vanilla's
 * (fns: functions, else conditions). A mod may register a name in the minecraft namespace too, as Forge's
 * registerCondition / registerFunction let it (only a name already taken is refused): "minecraft:" is then spelled out. */
static const char *rl_mod_name_of(const char *s, char *out, size_t n, int fns) {
    const char *c = s ? strchr(s, ':') : NULL;
    if (!s || c == s) return NULL;
    size_t k = 0;
    if (!c || (c - s == 9 && !strncmp(s, "minecraft", 9))) {
        const char *path = c ? c + 1 : s;
        char low[64];
        size_t i = 0;
        for (; path[i] && i + 1 < sizeof low; i++) low[i] = (char)(path[i] >= 'A' && path[i] <= 'Z' ? path[i] + 32 : path[i]);
        low[i] = 0;
        for (const char *const *v = fns ? VANILLA_FUNCTIONS : VANILLA_CONDITIONS; *v; v++) if (!strcmp(*v, low)) return NULL;
        snprintf(out, n, "minecraft:%s", low);
        return out;
    }
    for (; s[k] && k + 1 < n; k++) out[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]);
    out[k] = 0;
    return out;
}
#define rl_mod_condition(s, out, n) rl_mod_name_of(s, out, n, 0)
#define rl_mod_function(s, out, n) rl_mod_name_of(s, out, n, 1)

static int lv_condition(const JVal *c) {
    char b[64], nb[128];
    if (!c || c->type != J_OBJ) return 0;
    const char *name = jv_string(json_get(c, "condition"), b, sizeof b);
    if (name && g_loot_mod_condition_hook && rl_mod_condition(name, nb, sizeof nb))
        return g_loot_mod_condition_hook(nb, c, NULL, NULL, 1);
    if (!name || !(name = rl_minecraft_path(name, nb, sizeof nb))) return 0;
    if (!strcmp(name, "random_chance")) return jv_number(json_get(c, "chance"));
    if (!strcmp(name, "random_chance_with_looting"))
        return jv_number(json_get(c, "chance")) && jv_number(json_get(c, "looting_multiplier"));
    if (!strcmp(name, "killed_by_player")) return lv_optional_bool(c, "inverse");
    if (!strcmp(name, "entity_properties")) {
        const JVal *p = json_get(c, "properties");
        if (!p || p->type != J_OBJ) return 0;
        for (int i = 0; i < p->count; i++) {
            char pn[64];
            const char *k = rl_minecraft_path(p->keys[i], pn, sizeof pn);
            if (!k || strcmp(k, "on_fire") || !jv_prim(p->items[i])) return 0;
        }
        return lv_target(json_get(c, "entity"));
    }
    if (!strcmp(name, "entity_scores")) {
        const JVal *s = json_get(c, "scores");
        if (!s || s->type != J_OBJ) return 0;
        for (int i = 0; i < s->count; i++) if (!lv_range(s->items[i])) return 0;
        return lv_target(json_get(c, "entity"));
    }
    return 0;   /* "Unknown condition" */
}

static int lv_conditions(const JVal *list) {
    if (!list) return 1;
    if (list->type != J_ARR) return 0;
    for (int i = 0; i < list->count; i++) if (!lv_condition(list->items[i])) return 0;
    return 1;
}

static int attr_operation(const char *s);
static int equipment_slot_from_string(const char *s);
static int ench_id_by_name(const char *name);

static int lv_function(const JVal *f) {
    char b[64], nb[128];
    if (!f || f->type != J_OBJ) return 0;
    const char *name = jv_string(json_get(f, "function"), b, sizeof b);
    if (name && g_loot_mod_function_hook && rl_mod_function(name, nb, sizeof nb))
        return lv_conditions(json_get(f, "conditions")) && g_loot_mod_function_hook(nb, f, NULL, NULL, NULL, 1);
    if (!name || !(name = rl_minecraft_path(name, nb, sizeof nb))) return 0;
    if (!lv_conditions(json_get(f, "conditions"))) return 0;
    if (!strcmp(name, "set_count") || !strcmp(name, "looting_enchant"))
        return lv_range(json_get(f, "count")) && lv_optional_int(f, "limit");
    if (!strcmp(name, "set_data")) return lv_range(json_get(f, "data"));
    if (!strcmp(name, "set_damage")) return lv_range(json_get(f, "damage"));
    if (!strcmp(name, "enchant_with_levels")) return lv_range(json_get(f, "levels")) && lv_optional_bool(f, "treasure");
    if (!strcmp(name, "furnace_smelt")) return 1;
    if (!strcmp(name, "enchant_randomly")) {
        const JVal *l = json_get(f, "enchantments");
        if (!l) return 1;
        if (l->type != J_ARR) return 0;
        for (int i = 0; i < l->count; i++) {
            char eb[40];
            const char *e = jv_string(l->items[i], eb, sizeof eb);
            if (!e || ench_id_by_name(e) < 0) return 0;   /* "Unknown enchantment" */
        }
        return 1;
    }
    if (!strcmp(name, "set_nbt")) {
        char tb[40];
        const char *t = jv_string(json_get(f, "tag"), tb, sizeof tb);
        Nbt *n = t ? commands_parse_snbt(t, NULL, 0) : NULL;
        if (!n) return 0;
        nbt_free(n);
        return 1;
    }
    if (!strcmp(name, "set_attributes")) {
        const JVal *mods = json_get(f, "modifiers");
        if (!mods || mods->type != J_ARR || mods->count == 0) return 0;
        for (int i = 0; i < mods->count; i++) {
            const JVal *m = mods->items[i];
            char x1[40], x2[40], x3[40], x4[40];
            if (!m || m->type != J_OBJ || !jv_string(json_get(m, "name"), x1, sizeof x1) ||
                !jv_string(json_get(m, "attribute"), x2, sizeof x2)) return 0;
            const char *op = jv_string(json_get(m, "operation"), x3, sizeof x3);
            if (!op || attr_operation(op) < 0 || !lv_range(json_get(m, "amount"))) return 0;
            const JVal *slot = json_get(m, "slot");
            if (slot && slot->type == J_STR) {
                if (equipment_slot_from_string(slot->str) < 0) return 0;
            } else if (slot && slot->type == J_ARR && slot->count > 0) {
                for (int k = 0; k < slot->count; k++) {
                    const char *s = jv_string(slot->items[k], x4, sizeof x4);
                    if (!s || equipment_slot_from_string(s) < 0) return 0;
                }
            } else {
                return 0;
            }
            const JVal *id = json_get(m, "id");
            int64_t most, least;
            if (id && (!jv_string(id, x4, sizeof x4) || !uuid_parse_java(jv_string(id, x4, sizeof x4), &most, &least))) return 0;
        }
        return 1;
    }
    return 0;   /* "Unknown function" */
}

static int lv_entry(const JVal *e) {
    char b[64];
    if (!e || e->type != J_OBJ) return 0;
    const char *type = jv_string(json_get(e, "type"), b, sizeof b);
    if (!type || !lv_optional_int(e, "weight") || !lv_optional_int(e, "quality")) return 0;
    const JVal *conds = json_get(e, "conditions");
    if (conds && !lv_conditions(conds)) return 0;
    if (!strcmp(type, "item")) {
        char nb[160];
        const char *n = jv_string(json_get(e, "name"), nb, sizeof nb);
        if (!n || !item_by_name(n)) return 0;   /* JsonUtils.getItem */
        const JVal *fns = json_get(e, "functions");
        if (!fns) return 1;
        if (fns->type != J_ARR) return 0;
        for (int i = 0; i < fns->count; i++) if (!lv_function(fns->items[i])) return 0;
        return 1;
    }
    if (!strcmp(type, "loot_table")) return jv_string(json_get(e, "name"), b, sizeof b) != NULL;
    return !strcmp(type, "empty");   /* "Unknown loot entry type" */
}

static int loot_table_valid(const JVal *t) {
    if (!t || t->type != J_OBJ) return 0;
    const JVal *pools = json_get(t, "pools");
    if (!pools) return 1;
    if (pools->type != J_ARR) return 0;
    for (int p = 0; p < pools->count; p++) {
        const JVal *pool = pools->items[p];
        if (!pool || pool->type != J_OBJ || !lv_conditions(json_get(pool, "conditions"))) return 0;
        const JVal *entries = json_get(pool, "entries");
        if (!entries || entries->type != J_ARR || !lv_range(json_get(pool, "rolls"))) return 0;
        const JVal *bonus = json_get(pool, "bonus_rolls");
        if (bonus && !lv_range(bonus)) return 0;
        for (int i = 0; i < entries->count; i++) if (!lv_entry(entries->items[i])) return 0;
    }
    return 1;
}

/* JsonUtils.gsonDeserialize(GSON_INSTANCE, text, LootTable.class): a strict Gson read, then the deserializers.
 * *none is set for a document with no value (deserialized as null: the next source is asked); NULL otherwise means
 * a table that failed to load. */
static JVal *loot_table_parse(const char *text, const char *name, const char *from, int *none) {
    char err[256];
    JVal *j = json_parse_gson(text, 0, err, sizeof err);
    *none = j && j->type == J_NULL;
    if (*none) { json_free(j); return NULL; }
    if (!j || !loot_table_valid(j)) {
        log_warn("Couldn't load loot table %s from %s%s%s", name, from, j ? "" : ": ", j ? "" : err);
        json_free(j);
        return NULL;
    }
    return j;
}
/* ForgeHooks.readPoolName / readLootEntryName, as LootTableManager deserializes a built-in table (loadLootTable with
 * custom false; a world's own table is "custom": its unnamed pools and entries are named "custom#<hash>" and nothing
 * is checked): a pool's or entry's name must be a JSON primitive (JsonUtils.getString); a table outside minecraft's
 * namespace must name every pool ("Missing `name` entry for pool #n") and give each entry of a pool a name of its own
 * (its entryName, else the item's or table's name, "empty" for an empty one: "Duplicate entry name"), where one of
 * minecraft's gets "main", "pool1", ... and "#n" on a repeat. Such a JsonParseException fails the table: the empty
 * table, logged as any table that does not load. 1 when the table passes. */
static int forge_loot_names_ok(const JVal *t, const char *ns, const char *name, const char *from) {
    const JVal *pools = json_get(t, "pools");
    int vanilla = !strcmp(ns, "minecraft"), pool_count = 0, ok = 1;
    char why[300] = "";
    char **names = NULL;
    int cap = 0;
    for (int p = 0; ok && pools && pools->type == J_ARR && p < pools->count; p++) {
        const JVal *pool = pools->items[p], *pn = json_get(pool, "name");
        char b[64];
        if (pn) {
            if (!jv_string(pn, b, sizeof b)) { snprintf(why, sizeof why, "Expected name to be a string"); ok = 0; break; }
        } else {
            pool_count++;
            if (!vanilla) {
                snprintf(why, sizeof why, "Loot Table \"%s\" Missing `name` entry for pool #%d", name, pool_count - 1);
                ok = 0;
                break;
            }
        }
        const JVal *entries = json_get(pool, "entries");
        int n = 0, entry_count = 0;   /* LootTableContext.resetPoolCtx: each pool's names apart */
        for (int i = 0; ok && entries && entries->type == J_ARR && i < entries->count; i++) {
            const JVal *e = entries->items[i], *en = json_get(e, "entryName");
            char tb[64], nb[200];
            const char *type = jv_string(json_get(e, "type"), tb, sizeof tb), *en_s = NULL;
            entry_count++;
            if (en) {
                if (!(en_s = jv_string(en, nb, sizeof nb))) { snprintf(why, sizeof why, "Expected entryName to be a string"); ok = 0; break; }
            } else if (type && (!strcmp(type, "item") || !strcmp(type, "loot_table"))) {
                en_s = jv_string(json_get(e, "name"), nb, sizeof nb);
            } else if (type && !strcmp(type, "empty")) {
                en_s = "empty";
            }
            /* validateEntryName: a name not seen in this pool yet is the entry's */
            int seen = !en_s;
            for (int k = 0; k < n && !seen; k++) seen = !strcmp(names[k], en_s);
            char named[240];
            if (seen) {
                if (!vanilla) {
                    snprintf(why, sizeof why, "Loot Table \"%s\" Duplicate entry name \"%s\" for pool #%d entry #%d", name,
                             en_s ? en_s : "null", pool_count - 1, entry_count - 1);
                    ok = 0;
                    break;
                }
                for (int x = 0;; x++) {   /* minecraft's own: "<name>#<x>", the first free */
                    snprintf(named, sizeof named, "%s#%d", en_s ? en_s : "null", x);
                    int taken = 0;
                    for (int k = 0; k < n && !taken; k++) taken = !strcmp(names[k], named);
                    if (!taken) break;
                }
                en_s = named;
            }
            if (n == cap) { cap = cap ? cap * 2 : 16; names = xrealloc(names, sizeof(char *) * (size_t)cap); }
            names[n++] = xstrdup(en_s);
        }
        for (int k = 0; k < n; k++) free(names[k]);
    }
    free(names);
    if (!ok) log_warn("Couldn't load loot table %s from %s: %s", name, from, why);
    return ok;
}

/* Forge's LootTableLoadEvent for a built-in table (mods.c sets it; NULL without mods): 0 cancelled, *replacement the
 * table's JSON as the listeners left it (malloc'd) */
int (*g_loot_table_hook)(const char *name, const char *json, char **replacement);

/* LootTableManager.Loader.load: a name with a period is the empty table; <world>/data/loot_tables/<namespace>/<path>.json
 * first (one that does not deserialize is the empty table; one with no value at all falls through), then the
 * built-in /assets/<namespace>/loot_tables/<path>.json, else the empty table. */
static JVal *load_table(const char *name) {
    if (!name) return NULL;
    JVal *j = strmap_get(&g_tables, name);
    if (j) return j == &g_empty_table ? NULL : j;
    char ns[64] = "minecraft";
    const char *path = name, *colon = strchr(name, ':');
    if (colon) {
        snprintf(ns, sizeof ns, "%.*s", (int)(colon - name < 63 ? colon - name : 63), name);
        path = colon + 1;
    }
    if (strchr(path, '.')) { strmap_put(&g_tables, name, &g_empty_table); return NULL; }
    uint8_t *data = NULL;
    size_t len;
    if (g_world_tables[0]) {
        char file[1400];
        snprintf(file, sizeof file, "%s/%s/%s.json", g_world_tables, ns, path);
        data = file_read(file, &len);
        if (data) {
            int none;
            j = loot_table_parse((const char *)data, name, file, &none);
            free(data);
            if (!none) {
                strmap_put(&g_tables, name, j ? j : &g_empty_table);
                return j;
            }
        }
    }
    char file[256];
    snprintf(file, sizeof file, "loot_tables/%s.json", path);
    data = assets_load(ns, file, &len);
    int none = 1;
    if (data) {
        char from[400];
        snprintf(from, sizeof from, "/assets/%s/%s", ns, file);
        j = loot_table_parse((const char *)data, name, from, &none);
        char rl[160];
        snprintf(rl, sizeof rl, "%s:%s", ns, path);   /* the ResourceLocation, as Forge's messages print it */
        if (j && !forge_loot_names_ok(j, ns, rl, from)) { json_free(j); j = NULL; }
        if (j && g_loot_table_hook) {
            /* ForgeHooks.loadLootTable: a built-in table (not a world's own) that loaded goes through
             * LootTableLoadEvent, whose listeners may add pools, take some away or replace it; cancelled, it is the
             * empty table */
            char full[160], *other = NULL;
            snprintf(full, sizeof full, "%s:%s", ns, path);
            uint8_t *text = xmalloc(len + 1);
            memcpy(text, data, len);
            text[len] = 0;
            int ok = g_loot_table_hook(full, (const char *)text, &other);
            free(text);
            if (!ok) { json_free(j); j = NULL; }
            else if (other) {
                int none2;
                json_free(j);
                j = loot_table_parse(other, name, from, &none2);
            }
            free(other);
        }
        free(data);
    }
    if (none) { log_warn("Couldn't find resource table %s", name); j = NULL; }
    strmap_put(&g_tables, name, j ? j : &g_empty_table);
    return j;
}

typedef struct { int min_set; float min, max; } Range;

static Range range_of(const JVal *v, float def) {
    Range r = {1, def, def};
    if (!v) return r;
    if (v->type == J_NUM) { r.min = r.max = (float)v->num; return r; }
    if (v->type == J_OBJ) {
        r.min = (float)json_num(v, "min", 0.0);
        r.max = (float)json_num(v, "max", r.min);
    }
    return r;
}

static int range_int(const Range *r, JRandom *rand) { return mh_get_int(rand, floor_i(r->min), floor_i(r->max)); }
static float range_float(const Range *r, JRandom *rand) { return mh_next_float(rand, r->min, r->max); }

static Entity *ctx_entity(const LootCtx *ctx, const char *target) {
    if (!target || !strcmp(target, "this")) return ctx->looted;
    if (!strcmp(target, "killer")) return ctx->killer;
    if (!strcmp(target, "killer_player")) return ctx->killer_player;
    return NULL;
}

static int killer_looting(const LootCtx *ctx) {
    Entity *k = ctx->killer;
    if (!k || !entity_is_living(k)) return 0;
    return ench_max_level_held(k, 21);
}

static int test_condition(const JVal *c, JRandom *rand, const LootCtx *ctx) {
    char cb[64], cn[128];
    const char *raw = jv_string(json_get(c, "condition"), cb, sizeof cb);
    if (raw && g_loot_mod_condition_hook && rl_mod_condition(raw, cn, sizeof cn)) return g_loot_mod_condition_hook(cn, c, rand, ctx, 0);
    const char *cond = rl_minecraft_path(raw, cn, sizeof cn);
    if (!cond) return 0;
    if (!strcmp(cond, "killed_by_player")) {
        int inverse = jv_boolean(json_get(c, "inverse"));
        return (ctx->killer_player != NULL) != inverse;
    }
    if (!strcmp(cond, "random_chance")) return jr_next_float(rand) < (float)json_num(c, "chance", 0.0);
    if (!strcmp(cond, "random_chance_with_looting"))
        return jr_next_float(rand) < (float)json_num(c, "chance", 0.0) + (float)killer_looting(ctx) * (float)json_num(c, "looting_multiplier", 0.0);
    if (!strcmp(cond, "entity_properties")) {
        Entity *e = ctx_entity(ctx, json_str(c, "entity", "this"));
        if (!e) return 0;
        JVal *props = json_get(c, "properties");
        if (props && props->type == J_OBJ) {
            for (int i = 0; i < props->count; i++) {
                char pn[64];
                const char *k = rl_minecraft_path(props->keys[i], pn, sizeof pn);
                if (k && !strcmp(k, "on_fire")) {
                    int want = jv_boolean(props->items[i]);
                    if (entity_is_burning(e) != want) return 0;
                }
            }
        }
        return 1;
    }
    if (!strcmp(cond, "entity_scores")) {
        /* EntityHasScore (commands agent): every objective must exist and the entity (players by name, others by UUID)
         * must have a score in the RandomValueRange (min <= value <= max as floats) */
        Entity *e = ctx_entity(ctx, json_str(c, "entity", "this"));
        if (!e) return 0;
        JVal *scores = json_get(c, "scores");
        for (int i = 0; scores && scores->type == J_OBJ && i < scores->count; i++) {
            SbObjective *o = sb_objective(scores->keys[i]);
            if (!o) return 0;
            char entry[64];
            sb_entity_entry(e, entry, sizeof entry);
            if (!sb_has_score(entry, o)) return 0;
            Range r = range_of(scores->items[i], 0.0f);
            float v = (float)sb_score(entry, o)->value;
            if (!(v <= r.max && v >= r.min)) return 0;
        }
        return 1;
    }
    return 0;   /* unknown conditions */
}

static int test_all(const JVal *list, JRandom *rand, const LootCtx *ctx) {
    if (!list || list->type != J_ARR) return 1;
    for (int i = 0; i < list->count; i++) if (!test_condition(list->items[i], rand, ctx)) return 0;
    return 1;
}

/* JsonToNBT.getTagFromJson (commands.c) for the tags the engine reads outside commands: an advancement's NBTPredicate */
Nbt *nbt_parse_snbt(const char *s) { return s ? commands_parse_snbt(s, NULL, 0) : NULL; }

/* NBTTagCompound.merge: compounds merge recursively, everything else replaces (src is consumed) */
static void nbt_merge_into(Nbt *dst, Nbt *src) {
    for (int i = 0; i < src->count; i++) {
        Nbt *c = src->children[i];
        Nbt *d = c->name ? nbt_get(dst, c->name) : NULL;
        if (c->type == TAG_COMPOUND && d && d->type == TAG_COMPOUND) { nbt_merge_into(d, c); nbt_free(c); }
        else nbt_add(dst, c);
    }
    free(src->children);
    src->children = NULL;
    src->count = 0;
    nbt_free(src);
}

/* Enchantment.REGISTRY.getObject(new ResourceLocation(name)) */
static int ench_id_by_name(const char *name) {
    char nb[96];
    int mod = name ? ench_lookup(name) : -1;   /* a mod's "mod:name" */
    if (mod >= 0) return mod;
    if (!name || !(name = rl_minecraft_path(name, nb, sizeof nb))) return -1;
    for (int i = 0; i < ench_count(); i++) {
        int id = ench_id_at(i);
        if (!strcmp(ench_registry_name(id), name)) return id;
    }
    return -1;
}

/* EnchantRandomly.apply */
static void enchant_randomly(const JVal *f, ItemStack *st, JRandom *rand) {
    int book = !stack_empty(st) && st->id == 340;   /* getItem() == Items.BOOK: an emptied stack is AIR */
    int ids[64], n = 0;
    const JVal *list = json_get(f, "enchantments");
    if (list && list->type == J_ARR && list->count > 0) {
        for (int i = 0; i < list->count && n < 64; i++) {
            char eb[40];
            int id = ench_id_by_name(jv_string(list->items[i], eb, sizeof eb));
            if (id >= 0) ids[n++] = id;
        }
        if (n == 0) return;
    } else {
        for (int i = 0; i < ench_count() && n < 64; i++) {
            int id = ench_id_at(i);
            if (book || ench_can_apply(id, st)) ids[n++] = id;
        }
        if (n == 0) { log_warn("Couldn't find a compatible enchantment for item %d", st->id); return; }
    }
    int id = ids[jr_next_int_n(rand, n)];
    int lvl = mh_get_int(rand, 1, ench_max_level(id));
    if (book) {   /* Items.BOOK -> a fresh enchanted book (count 1, tags dropped like vanilla) */
        stack_free(st);
        *st = stack_make(403, 1, 0);
        ench_add_to_book(st, id, lvl);
    } else {
        ench_add_to_stack(st, id, lvl);
    }
}

/* SetAttributes.Modifier.getOperationFromInt */
static int attr_operation(const char *s) {
    if (!s) return -1;
    if (!strcmp(s, "addition")) return 0;
    if (!strcmp(s, "multiply_base")) return 1;
    if (!strcmp(s, "multiply_total")) return 2;
    return -1;
}
/* EntityEquipmentSlot.fromString */
static int equipment_slot_from_string(const char *s) {
    for (int i = 0; i < 6 && s; i++) if (!strcmp(equipment_slot_name(i), s)) return i;
    return -1;
}

/* SetAttributes.apply: per modifier (in order) a UUID (the "id" field, else UUID.randomUUID(), which does not use the
 * loot Random), then random.nextInt(slots.length) for the slot and amount.generateFloat(random); appended to the
 * stack's AttributeModifiers list by ItemStack.addAttributeModifier (Name, Amount, Operation, UUIDMost / UUIDLeast,
 * AttributeName, Slot). A malformed modifier makes vanilla reject the whole table, as the load here does (lv_function
 * above); the checks below only guard a table that never went through it. */
/* JsonUtils.getString of member k (a number's text, "true" / "false"), in one of four rotating buffers */
static const char *jget_str(const JVal *o, const char *k) {
    static SC_THREAD_LOCAL char bufs[4][48];
    static SC_THREAD_LOCAL int n;
    n = (n + 1) & 3;
    return jv_string(json_get(o, k), bufs[n], sizeof bufs[n]);
}

static void set_attributes(const JVal *f, ItemStack *st, JRandom *rand) {
    const JVal *mods = json_get(f, "modifiers");
    if (!mods || mods->type != J_ARR || mods->count == 0) { log_warn("set_attributes: missing modifiers"); return; }
    for (int i = 0; i < mods->count; i++) {                 /* deserialize everything first */
        const JVal *m = mods->items[i];
        const JVal *slot = m ? json_get(m, "slot") : NULL;
        int ok = m && m->type == J_OBJ && jget_str(m, "name") && jget_str(m, "attribute") &&
                 attr_operation(jget_str(m, "operation")) >= 0 && json_get(m, "amount") && slot &&
                 ((slot->type == J_STR && equipment_slot_from_string(slot->str) >= 0) || (slot->type == J_ARR && slot->count > 0));
        for (int k = 0; ok && slot->type == J_ARR && k < slot->count; k++)
            ok = slot->items[k]->type == J_STR && equipment_slot_from_string(slot->items[k]->str) >= 0;
        int64_t most, least;
        if (ok && json_get(m, "id") && !uuid_parse_java(jget_str(m, "id"), &most, &least)) ok = 0;
        if (!ok) { log_warn("set_attributes: invalid modifier %d", i); return; }
    }
    for (int i = 0; i < mods->count; i++) {
        const JVal *m = mods->items[i];
        int64_t most, least;
        if (json_get(m, "id")) uuid_parse_java(jget_str(m, "id"), &most, &least);
        else living_random_uuid(&most, &least);
        const JVal *slot = json_get(m, "slot");
        int pick = jr_next_int_n(rand, slot->type == J_STR ? 1 : slot->count);   /* nextInt(1) still draws */
        const char *slot_name = slot->type == J_STR ? slot->str : slot->items[pick]->str;
        Range r = range_of(json_get(m, "amount"), 0.0f);
        float amount = range_float(&r, rand);
        if (!st->tag) st->tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *list = nbt_get(st->tag, "AttributeModifiers");
        if (!list || list->type != TAG_LIST) {
            if (list) nbt_remove(st->tag, "AttributeModifiers");
            list = nbt_add(st->tag, nbt_new(TAG_LIST, "AttributeModifiers"));
        }
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(c, "Name", jget_str(m, "name"));
        nbt_set_double(c, TAG_DOUBLE, "Amount", (double)amount);
        nbt_set_int(c, TAG_INT, "Operation", attr_operation(jget_str(m, "operation")));
        nbt_set_int(c, TAG_LONG, "UUIDMost", most);
        nbt_set_int(c, TAG_LONG, "UUIDLeast", least);
        nbt_set_string(c, "AttributeName", jget_str(m, "attribute"));
        nbt_set_string(c, "Slot", slot_name);
        nbt_add(list, c);
    }
}

static void apply_function(const JVal *f, ItemStack *st, JRandom *rand, const LootCtx *ctx) {
    char fb[64], fnb[128];
    const char *raw = jv_string(json_get(f, "function"), fb, sizeof fb);
    if (raw && g_loot_mod_function_hook && rl_mod_function(raw, fnb, sizeof fnb)) { g_loot_mod_function_hook(fnb, f, st, rand, ctx, 0); return; }
    const char *fn = rl_minecraft_path(raw, fnb, sizeof fnb);
    if (!fn) return;
    const Item *it = item_by_id(st->id);
    if (!strcmp(fn, "set_count")) {
        Range r = range_of(json_get(f, "count"), 1.0f);
        st->count = range_int(&r, rand);
    } else if (!strcmp(fn, "set_data")) {
        if (stack_is_damageable(st)) { log_warn("Couldn't set data of loot item %d", st->id); return; }
        Range r = range_of(json_get(f, "data"), 0.0f);
        st->damage = range_int(&r, rand);
    } else if (!strcmp(fn, "enchant_with_levels")) {
        Range r = range_of(json_get(f, "levels"), 0.0f);
        int levels = range_int(&r, rand);
        *st = ench_add_random(rand, *st, levels, jv_boolean(json_get(f, "treasure")));
    } else if (!strcmp(fn, "enchant_randomly")) {
        enchant_randomly(f, st, rand);
    } else if (!strcmp(fn, "set_damage")) {
        if (!it || !stack_is_damageable(st)) { log_warn("Couldn't set damage of loot item %d", st->id); return; }
        Range r = range_of(json_get(f, "damage"), 1.0f);
        float v = 1.0f - range_float(&r, rand);
        st->damage = floor_i(v * (float)it->max_damage);
    } else if (!strcmp(fn, "furnace_smelt")) {
        if (stack_empty(st)) return;
        ItemStack res = furnace_smelting_result(st);
        if (stack_empty(&res)) { stack_free(&res); return; }
        res.count = st->count;
        stack_free(st);
        *st = res;
    } else if (!strcmp(fn, "looting_enchant")) {
        Entity *k = ctx->killer;
        if (!k || !entity_is_living(k)) return;
        int n = ench_max_level_held(k, 21);
        if (n == 0) return;
        Range r = range_of(json_get(f, "count"), 0.0f);
        float v = (float)n * range_float(&r, rand);
        st->count += (int)floor(v + 0.5f);
        int limit = (int)json_num(f, "limit", 0);
        if (limit != 0 && st->count > limit) st->count = limit;
    } else if (!strcmp(fn, "set_attributes")) {
        set_attributes(f, st, rand);
    } else if (!strcmp(fn, "set_nbt")) {
        char tb[40];
        const char *tag = jv_string(json_get(f, "tag"), tb, sizeof tb);
        Nbt *c = tag ? commands_parse_snbt(tag, NULL, 0) : NULL;   /* SetNBT: JsonToNBT.getTagFromJson */
        if (!c) return;
        free(c->name);
        c->name = xstrdup("tag");
        if (!st->tag) st->tag = c;
        else nbt_merge_into(st->tag, c);
    }
}

static int gen_table(const char *name, JRandom *rand, const LootCtx *ctx, ItemStack *out, int n, int max, int depth);

static int add_entry(const JVal *entry, JRandom *rand, const LootCtx *ctx, ItemStack *out, int n, int max, int depth) {
    char tb[64], nb[160];
    const char *type = jv_string(json_get(entry, "type"), tb, sizeof tb);
    if (!type || !strcmp(type, "empty")) return n;
    if (!strcmp(type, "loot_table")) return gen_table(jv_string(json_get(entry, "name"), nb, sizeof nb), rand, ctx, out, n, max, depth + 1);
    const char *iname = jv_string(json_get(entry, "name"), nb, sizeof nb);
    const Item *it = iname ? item_by_name(iname) : NULL;
    if (!it) return n;
    ItemStack st = stack_make(it->id, 1, 0);
    JVal *fns = json_get(entry, "functions");
    if (fns && fns->type == J_ARR) {
        for (int i = 0; i < fns->count; i++) {
            JVal *f = fns->items[i];
            if (!test_all(json_get(f, "conditions"), rand, ctx)) continue;
            apply_function(f, &st, rand, ctx);
        }
    }
    if (stack_empty(&st)) { stack_free(&st); return n; }
    int limit = stack_max_size(&st);
    if (st.count < limit) {
        if (n < max) out[n++] = st; else stack_free(&st);
    } else {
        for (int c = st.count; c > 0; ) {
            ItemStack part = stack_copy(&st);
            part.count = c < limit ? c : limit;
            c -= part.count;
            if (n < max) out[n++] = part; else stack_free(&part);
        }
        stack_free(&st);
    }
    return n;
}

static int effective_weight(const JVal *entry, float luck) {
    int w = (int)json_num(entry, "weight", 1.0);
    int q = (int)json_num(entry, "quality", 0.0);
    int v = floor_i((float)w + (float)q * luck);
    return v > 0 ? v : 0;
}

/* LootContext.addLootTable / removeLootTable: a table already being generated in this call chain is skipped */
static SC_THREAD_LOCAL const char *g_active[32];   /* per thread: a call chain is one thread's */
static SC_THREAD_LOCAL int g_active_n;

static const char *table_key(const char *name) { return !strncmp(name, "minecraft:", 10) ? name + 10 : name; }

static int gen_table(const char *name, JRandom *rand, const LootCtx *ctx, ItemStack *out, int n, int max, int depth) {
    (void)depth;
    if (!name) return n;
    for (int i = 0; i < g_active_n; i++)
        if (!strcmp(g_active[i], table_key(name))) { log_warn("Detected infinite loop in loot tables"); return n; }
    if (g_active_n >= 32) { log_warn("Detected infinite loop in loot tables"); return n; }
    JVal *t = load_table(name);
    if (!t) return n;
    JVal *pools = json_get(t, "pools");
    if (!pools || pools->type != J_ARR) return n;
    g_active[g_active_n++] = table_key(name);
    for (int p = 0; p < pools->count; p++) {
        JVal *pool = pools->items[p];
        if (!test_all(json_get(pool, "conditions"), rand, ctx)) continue;
        Range rolls = range_of(json_get(pool, "rolls"), 1.0f);
        Range bonus = range_of(json_get(pool, "bonus_rolls"), 0.0f);
        int count = range_int(&rolls, rand) + floor_i(range_float(&bonus, rand) * ctx->luck);
        JVal *entries = json_get(pool, "entries");
        if (!entries || entries->type != J_ARR) continue;
        for (int r = 0; r < count; r++) {
            JVal *valid[64];
            int nv = 0, total = 0;
            for (int i = 0; i < entries->count && nv < 64; i++) {
                JVal *en = entries->items[i];
                int wgt;
                if (!test_all(json_get(en, "conditions"), rand, ctx) || (wgt = effective_weight(en, ctx->luck)) <= 0) continue;
                valid[nv++] = en;
                total += wgt;
            }
            if (total == 0 || nv == 0) continue;
            int k = jr_next_int_n(rand, total);
            for (int i = 0; i < nv; i++) {
                k -= effective_weight(valid[i], ctx->luck);
                if (k >= 0) continue;
                n = add_entry(valid[i], rand, ctx, out, n, max, depth);
                break;
            }
        }
    }
    g_active_n--;
    return n;
}

/* 1 when the table loads as a table (not the empty table a missing or malformed one becomes) */
int loot_table_loads(const char *name) { return load_table(name) != NULL; }

int loot_generate(const char *table, JRandom *rand, const LootCtx *ctx, ItemStack *out, int max) {
    return gen_table(table, rand, ctx, out, 0, max, 0);
}

/* ------------------------------------------------------------------ LootTable.fillInventory */
static void shuffle_ints(int *a, int n, JRandom *r) {          /* Collections.shuffle (RandomAccess) */
    for (int i = n; i > 1; i--) { int j = jr_next_int_n(r, i); int t = a[i - 1]; a[i - 1] = a[j]; a[j] = t; }
}
static void shuffle_stacks(ItemStack *a, int n, JRandom *r) {
    for (int i = n; i > 1; i--) { int j = jr_next_int_n(r, i); ItemStack t = a[i - 1]; a[i - 1] = a[j]; a[j] = t; }
}
/* ArrayList.remove(index) */
static ItemStack take_at(ItemStack *a, int *n, int i) {
    ItemStack s = a[i];
    memmove(a + i, a + i + 1, sizeof *a * (size_t)(*n - i - 1));
    (*n)--;
    return s;
}

#define LOOT_MAX 256

void loot_fill_slots(const char *table, JRandom *rand, float luck, ItemStack *slots, int count) {
    LootCtx ctx = {NULL, NULL, NULL, luck, 0};
    ItemStack gen[LOOT_MAX];
    int ln = loot_generate(table, rand, &ctx, gen, LOOT_MAX);
    size_t cap = 1;                                /* every split adds one stack; never more stacks than items */
    for (int i = 0; i < ln; i++) cap += (size_t)(gen[i].count > 0 ? gen[i].count : 1);
    ItemStack *list = xcalloc(cap, sizeof *list), *split = xcalloc(cap, sizeof *split);
    memcpy(list, gen, sizeof *gen * (size_t)ln);
    int *empty = xcalloc((size_t)(count > 0 ? count : 1), sizeof *empty);
    /* getEmptySlotsRandomized */
    int en = 0;
    for (int i = 0; i < count; i++) if (stack_empty(&slots[i])) empty[en++] = i;
    shuffle_ints(empty, en, rand);
    /* shuffleItems(list, emptySlots.size(), random) */
    int sn = 0, k = 0;
    for (int i = 0; i < ln; i++) {                 /* iterator: drop empties, move count > 1 stacks to `split` */
        if (stack_empty(&list[i])) { stack_free(&list[i]); continue; }
        if (list[i].count > 1) { split[sn++] = list[i]; continue; }
        list[k++] = list[i];
    }
    ln = k;
    int free_slots = en - ln;                      /* vanilla never decrements this: the loop runs until `split` is empty */
    while (free_slots > 0 && sn > 0) {
        ItemStack s = take_at(split, &sn, mh_get_int(rand, 0, sn - 1));
        int half = mh_get_int(rand, 1, s.count / 2);
        ItemStack part = stack_copy(&s);           /* ItemStack.splitStack */
        part.count = half;
        s.count -= half;
        if (s.count > 1 && jr_next_bool(rand)) split[sn++] = s;
        else list[ln++] = s;
        if (part.count > 1 && jr_next_bool(rand)) split[sn++] = part;
        else list[ln++] = part;
    }
    for (int i = 0; i < sn; i++) list[ln++] = split[i];   /* list.addAll(arrayList) */
    shuffle_stacks(list, ln, rand);
    /* fill from the end of the randomized empty-slot list */
    int i = 0;
    for (; i < ln; i++) {
        if (en == 0) { log_warn("Tried to over-fill a container"); break; }
        int slot = empty[--en];
        stack_free(&slots[slot]);
        slots[slot] = list[i];
    }
    for (; i < ln; i++) stack_free(&list[i]);
    free(list);
    free(split);
    free(empty);
}

/* TileEntityLockableLoot.fillWithLoot on a tile entity compound: consumes LootTable / LootTableSeed and adds the rolled
 * stacks to its "Items" list. */
int loot_fill_tile(World *w, Nbt *tile, int slot_count, float luck) {
    const Nbt *lt = tile ? nbt_get(tile, "LootTable") : NULL;
    if (!lt || lt->type != TAG_STRING || !lt->str) return 0;
    char name[128];
    snprintf(name, sizeof name, "%s", lt->str);
    int64_t seed = nbt_int(tile, "LootTableSeed", 0);
    nbt_remove(tile, "LootTable");
    nbt_remove(tile, "LootTableSeed");
    if (slot_count <= 0 || slot_count > 256) return 0;
    ItemStack slots[256];
    memset(slots, 0, sizeof slots);
    tile_items_load(tile, slots, slot_count);
    JRandom r;
    jr_seed(&r, seed != 0 ? seed : java_new_random_seed());   /* new Random() when unseeded: never World.rand */
    loot_fill_slots(name, &r, luck, slots, slot_count);
    tile_items_save(w, tile, slots, slot_count);
    for (int i = 0; i < slot_count; i++) stack_free(&slots[i]);
    return 1;
}
