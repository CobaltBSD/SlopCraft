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

/* LootTableManager.Loader.load: a name with a period is the empty table; <world>/data/loot_tables/<namespace>/<path>.json
 * first (an unreadable file is the empty table), then the built-in /assets/<namespace>/loot_tables/<path>.json. */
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
            j = json_parse((const char *)data);
            free(data);
            if (!j) log_warn("Couldn't load loot table %s from %s", name, file);
            strmap_put(&g_tables, name, j ? j : &g_empty_table);
            return j;
        }
    }
    char file[256];
    snprintf(file, sizeof file, "loot_tables/%s.json", path);
    data = assets_load(ns, file, &len);
    if (!data) { log_warn("Couldn't find resource table %s", name); strmap_put(&g_tables, name, &g_empty_table); return NULL; }
    j = json_parse((const char *)data);
    free(data);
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
    const char *cond = json_str(c, "condition", "");
    if (!strncmp(cond, "minecraft:", 10)) cond += 10;
    if (!strcmp(cond, "killed_by_player")) {
        int inverse = json_bool(c, "inverse", 0);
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
                if (!strcmp(props->keys[i], "on_fire")) {
                    int want = props->items[i]->boolean;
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

/* ---- minimal SNBT (set_nbt tags like {Potion:"minecraft:water"} or {BlockEntityTag:{...}}) ---- */
static const char *snbt_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }

static Nbt *snbt_value(const char **pp, const char *name);

static Nbt *snbt_compound(const char **pp, const char *name) {
    const char *p = snbt_ws(*pp);
    if (*p != '{') return NULL;
    p++;
    Nbt *c = nbt_new(TAG_COMPOUND, name);
    for (;;) {
        p = snbt_ws(p);
        if (*p == '}') { p++; break; }
        char key[128]; int k = 0;
        if (*p == '"') { p++; while (*p && *p != '"' && k < 127) key[k++] = *p++; if (*p == '"') p++; }
        else while (*p && *p != ':' && *p != ' ' && k < 127) key[k++] = *p++;
        key[k] = 0;
        p = snbt_ws(p);
        if (*p != ':') break;
        p++;
        Nbt *v = snbt_value(&p, key);
        if (!v) break;
        nbt_add(c, v);
        p = snbt_ws(p);
        if (*p == ',') p++;
    }
    *pp = p;
    return c;
}

static Nbt *snbt_value(const char **pp, const char *name) {
    const char *p = snbt_ws(*pp);
    if (*p == '{') { Nbt *c = snbt_compound(&p, name); *pp = p; return c; }
    if (*p == '[') {
        p++;
        Nbt *l = nbt_new(TAG_LIST, name);
        for (;;) {
            p = snbt_ws(p);
            if (*p == ']') { p++; break; }
            Nbt *v = snbt_value(&p, NULL);
            if (!v) break;
            nbt_add(l, v);
            p = snbt_ws(p);
            if (*p == ',') p++;
        }
        *pp = p;
        return l;
    }
    if (*p == '"') {
        p++;
        char buf[512]; int k = 0;
        while (*p && *p != '"' && k < 511) { if (*p == '\\' && p[1]) p++; buf[k++] = *p++; }
        buf[k] = 0;
        if (*p == '"') p++;
        *pp = p;
        Nbt *s = nbt_new(TAG_STRING, name);
        free(s->str);
        s->str = xstrdup(buf);
        return s;
    }
    char buf[128]; int k = 0;
    while (*p && *p != ',' && *p != '}' && *p != ']' && k < 127) buf[k++] = *p++;
    while (k > 0 && buf[k - 1] == ' ') k--;
    buf[k] = 0;
    *pp = p;
    char suffix = k > 0 ? buf[k - 1] : 0;
    if (suffix == 'b' || suffix == 'B') { buf[k - 1] = 0; Nbt *n = nbt_new(TAG_BYTE, name); n->v.i = atoi(buf); return n; }
    if (suffix == 's' || suffix == 'S') { buf[k - 1] = 0; Nbt *n = nbt_new(TAG_SHORT, name); n->v.i = atoi(buf); return n; }
    if (suffix == 'L' || suffix == 'l') { buf[k - 1] = 0; Nbt *n = nbt_new(TAG_LONG, name); n->v.i = atoll(buf); return n; }
    if (suffix == 'f' || suffix == 'F') { buf[k - 1] = 0; Nbt *n = nbt_new(TAG_FLOAT, name); n->v.d = atof(buf); return n; }
    if (suffix == 'd' || suffix == 'D') { buf[k - 1] = 0; Nbt *n = nbt_new(TAG_DOUBLE, name); n->v.d = atof(buf); return n; }
    if (!strcmp(buf, "true") || !strcmp(buf, "false")) { Nbt *n = nbt_new(TAG_BYTE, name); n->v.i = buf[0] == 't'; return n; }
    if (strchr(buf, '.')) { Nbt *n = nbt_new(TAG_DOUBLE, name); n->v.d = atof(buf); return n; }
    int numeric = k > 0;
    for (int i = 0; i < k; i++) if (!((buf[i] >= '0' && buf[i] <= '9') || (i == 0 && buf[i] == '-'))) numeric = 0;
    if (numeric) { Nbt *n = nbt_new(TAG_INT, name); n->v.i = atoi(buf); return n; }
    Nbt *s = nbt_new(TAG_STRING, name);
    free(s->str);
    s->str = xstrdup(buf);
    return s;
}

/* JsonToNBT.getTagFromJson for command arguments (/summon, /give data tags); NULL unless a compound */
Nbt *nbt_parse_snbt(const char *s) {
    const char *p = snbt_ws(s);
    if (*p != '{') return NULL;
    return snbt_compound(&p, "");
}

int stack_is_damageable(const ItemStack *s);   /* item.c */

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

static int ench_id_by_name(const char *name) {
    if (!name) return -1;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    for (int i = 0; i < ench_count(); i++) {
        int id = ench_id_at(i);
        if (!strcmp(ench_registry_name(id), name)) return id;
    }
    return -1;
}

/* EnchantRandomly.apply */
static void enchant_randomly(const JVal *f, ItemStack *st, JRandom *rand) {
    int ids[64], n = 0;
    const JVal *list = json_get(f, "enchantments");
    if (list && list->type == J_ARR && list->count > 0) {
        for (int i = 0; i < list->count && n < 64; i++) {
            int id = list->items[i] && list->items[i]->type == J_STR ? ench_id_by_name(list->items[i]->str) : -1;
            if (id >= 0) ids[n++] = id;
        }
        if (n == 0) return;
    } else {
        for (int i = 0; i < ench_count() && n < 64; i++) {
            int id = ench_id_at(i);
            if (st->id == 340 || ench_can_apply(id, st)) ids[n++] = id;
        }
        if (n == 0) { log_warn("Couldn't find a compatible enchantment for item %d", st->id); return; }
    }
    int id = ids[jr_next_int_n(rand, n)];
    int lvl = mh_get_int(rand, 1, ench_max_level(id));
    if (st->id == 340) {   /* Items.BOOK -> a fresh enchanted book (count 1, tags dropped like vanilla) */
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
 * AttributeName, Slot). A malformed modifier makes vanilla reject the whole table; here the function is skipped. */
static void set_attributes(const JVal *f, ItemStack *st, JRandom *rand) {
    const JVal *mods = json_get(f, "modifiers");
    if (!mods || mods->type != J_ARR || mods->count == 0) { log_warn("set_attributes: missing modifiers"); return; }
    for (int i = 0; i < mods->count; i++) {                 /* deserialize everything first */
        const JVal *m = mods->items[i];
        const JVal *slot = m ? json_get(m, "slot") : NULL;
        int ok = m && m->type == J_OBJ && json_str(m, "name", NULL) && json_str(m, "attribute", NULL) &&
                 attr_operation(json_str(m, "operation", NULL)) >= 0 && json_get(m, "amount") && slot &&
                 ((slot->type == J_STR && equipment_slot_from_string(slot->str) >= 0) || (slot->type == J_ARR && slot->count > 0));
        for (int k = 0; ok && slot->type == J_ARR && k < slot->count; k++)
            ok = slot->items[k]->type == J_STR && equipment_slot_from_string(slot->items[k]->str) >= 0;
        int64_t most, least;
        if (ok && json_get(m, "id") && !uuid_from_string(json_str(m, "id", ""), &most, &least)) ok = 0;
        if (!ok) { log_warn("set_attributes: invalid modifier %d", i); return; }
    }
    for (int i = 0; i < mods->count; i++) {
        const JVal *m = mods->items[i];
        int64_t most, least;
        if (json_get(m, "id")) uuid_from_string(json_str(m, "id", ""), &most, &least);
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
        nbt_set_string(c, "Name", json_str(m, "name", ""));
        nbt_set_double(c, TAG_DOUBLE, "Amount", (double)amount);
        nbt_set_int(c, TAG_INT, "Operation", attr_operation(json_str(m, "operation", NULL)));
        nbt_set_int(c, TAG_LONG, "UUIDMost", most);
        nbt_set_int(c, TAG_LONG, "UUIDLeast", least);
        nbt_set_string(c, "AttributeName", json_str(m, "attribute", ""));
        nbt_set_string(c, "Slot", slot_name);
        nbt_add(list, c);
    }
}

static void apply_function(const JVal *f, ItemStack *st, JRandom *rand, const LootCtx *ctx) {
    const char *fn = json_str(f, "function", "");
    if (!strncmp(fn, "minecraft:", 10)) fn += 10;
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
        *st = ench_add_random(rand, *st, levels, json_bool(f, "treasure", 0));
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
        const char *tag = json_str(f, "tag", NULL);
        if (!tag) return;
        const char *p = tag;
        Nbt *c = snbt_compound(&p, "tag");
        if (!c) return;
        if (!st->tag) st->tag = c;
        else nbt_merge_into(st->tag, c);
    }
}

static int gen_table(const char *name, JRandom *rand, const LootCtx *ctx, ItemStack *out, int n, int max, int depth);

static int add_entry(const JVal *entry, JRandom *rand, const LootCtx *ctx, ItemStack *out, int n, int max, int depth) {
    const char *type = json_str(entry, "type", "item");
    if (!strcmp(type, "empty")) return n;
    if (!strcmp(type, "loot_table")) return gen_table(json_str(entry, "name", NULL), rand, ctx, out, n, max, depth + 1);
    const Item *it = item_by_name(json_str(entry, "name", ""));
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
static const char *g_active[32];
static int g_active_n;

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
    jr_seed(&r, seed != 0 ? seed : w ? jr_next_long(&w->rand) : (int64_t)rand() << 16 ^ rand());   /* new Random() when unseeded */
    loot_fill_slots(name, &r, luck, slots, slot_count);
    tile_items_save(w, tile, slots, slot_count);
    for (int i = 0; i < slot_count; i++) stack_free(&slots[i]);
    return 1;
}
