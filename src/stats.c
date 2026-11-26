/* stats.c - net.minecraft.stats for the local single player: StatList names (general stats, per block / item / entity
 * stats with the replaceAllSimilarBlocks merges), StatisticsManagerServer JSON (<world>/stats/<uuid>.json),
 * EntityPlayer.addMovementStat / addMountedMovementStat / fall distances from per tick position deltas, container
 * interaction stats (wrapping g_client_hooks.open_container) and GuiStats (General / Blocks / Items / Mobs). */
#include "stats.h"
#include "advancements.h"
#include "entity_internal.h"
#include "gui_screens.h"
#include "textures.h"
#include "assets.h"
#include "crafting.h"
#include "scoreboard.h"
#include "net.h"            /* CPacketClientStatus REQUEST_STATS */
#include "server.h"         /* ServerProgress: the per-player table of a player the server serves */
#include <math.h>
#include <limits.h>

/* ================================================================== storage
 * One table belongs to the local client (the GuiStats screens read it) and one to each player the integrated or
 * dedicated server serves, hung off that player's ServerProgress (server.h).  Every entry point picks its table
 * from the Player it is given and nothing is ever swapped, so the server's tables stay on the server's thread and
 * the client's on the client's. */
typedef struct { char *name; int value; int dirty; } StatEntry;
typedef struct StatTable {
    StatEntry *e;
    int count, cap;
    StrMap index;   /* name -> (intptr_t)(i + 1) */
    int dirty;      /* something changed since the last save */
    int put_all;    /* readStatFile's putAll size (-1: no file was read): the ConcurrentHashMap's history */
    /* EntityPlayer.onUpdate's per-tick deltas (the movement statistics) */
    Player *player;
    World *world;
    int have_pos;
    double x, y, z;
    float fall;
    int sleeping;
} StatTable;

static StatTable ST_local = {.put_all = -1};
#define ST ST_local

static StatEntry *table_entry(StatTable *t, const char *name, int create) {
    intptr_t i = (intptr_t)strmap_get(&t->index, name);
    if (i) return &t->e[i - 1];
    if (!create) return NULL;
    if (t->count == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 128;
        t->e = xrealloc(t->e, sizeof(StatEntry) * (size_t)t->cap);
    }
    StatEntry *e = &t->e[t->count++];
    e->name = xstrdup(name);
    e->value = 0;
    e->dirty = 0;
    strmap_put(&t->index, name, (void *)(intptr_t)t->count);
    return e;
}

static StatEntry *stat_entry(const char *name, int create) { return table_entry(&ST_local, name, create); }

/* the table of a player: its own when the server serves it, the local client's otherwise */
static StatTable *table_for(Player *p) {
    ServerProgress *pr = p ? server_player_progress(&p->e) : NULL;
    if (!pr) return &ST_local;
    if (!pr->stats) { pr->stats = xcalloc(1, sizeof(StatTable)); ((StatTable *)pr->stats)->put_all = -1; }
    return pr->stats;
}

static void table_free(StatTable *t) {
    if (!t) return;
    for (int i = 0; i < t->count; i++) free(t->e[i].name);
    free(t->e);
    strmap_free(&t->index);
    memset(t, 0, sizeof *t);
    t->put_all = -1;
}

/* EntityPlayerMP.addStat is per player, and only one player's statistics exist here: the local client's, in
 * <world>/stats/<uuid>.json. A player the integrated server serves over a connection - a LAN guest, or the host
 * itself once single player runs through the loopback (server.h) - has an EntityPlayerMP that is not the
 * EntityPlayerSP these screens read, so its counters are dropped rather than added to the host's. It also keeps
 * this table off the server's thread, which is the other half of the reason (see the manual, "The server thread").
 * A statistics slice on the server side is what would fill it in. */
static int local_ok(Player *p) {
    return !p || (p->e.world && !p->e.world->is_remote);
}

void stat_set(const char *name, int value) {
    if (!name) return;
    stat_entry(name, 1)->value = value;
    ST.dirty = 1;
}

static void table_add(StatTable *t, const char *name, int amount) {
    StatEntry *e = table_entry(t, name, 1);
    /* StatisticsManager.increaseStat: readStat + amount in int arithmetic, which wraps */
    e->value = (int)(int32_t)((uint32_t)e->value + (uint32_t)amount);
    e->dirty = 1;
    t->dirty = 1;
}

void stat_add(Player *p, const char *name, int amount) {
    if (!name || !local_ok(p)) return;
    StatTable *t = table_for(p);
    if (t == &ST_local) thread_guard_client_only("stat_add");
    table_add(t, name, amount);
    /* EntityPlayerMP.addStat -> the stat criteria's scores of this player (scoreboard.c) */
    sb_on_stat(p ? entity_player_name(&p->e) : sb_player_name(), name, amount);
}

/* StatisticsManager.unlockAchievement(player, stat, value): the player's entry set outright (dirty for
 * SPacketStatistics), no scoreboard change - that is takeStat's */
void stat_set_player(Player *p, const char *name, int value) {
    if (!name || !local_ok(p)) return;
    StatTable *t = table_for(p);
    if (t == &ST_local) thread_guard_client_only("stat_set_player");
    StatEntry *e = table_entry(t, name, 1);
    e->value = value;
    e->dirty = 1;
    t->dirty = 1;
}

/* EntityPlayerMP.takeStat: statsFile.unlockAchievement(this, stat, 0), then every objective of the stat's criteria
 * sets this player's score to 0 */
void stat_take(Player *p, const char *name) {
    if (!name || !local_ok(p)) return;
    stat_set_player(p, name, 0);
    sb_take_stat(p ? entity_player_name(&p->e) : sb_player_name(), name);
}

/* StatisticsManager.readStat of a player's own table (the local client's when p is not served) */
int stat_get_player(Player *p, const char *name) {
    if (!name || !local_ok(p)) return 0;
    StatEntry *e = table_entry(table_for(p), name, 0);
    return e ? e->value : 0;
}

/* ---- the per-player tables the server hangs off ServerProgress (stats.h) ---- */
void stats_player_free(void *table) {
    table_free(table);
    free(table);
}

void stats_player_mark_all_dirty(Player *p) {
    StatTable *t = table_for(p);
    for (int i = 0; i < t->count; i++) t->e[i].dirty = 1;
}

void stats_each_dirty(Player *p, void (*cb)(void *ctx, const char *name, int value), void *ctx, int clear) {
    StatTable *t = table_for(p);
    for (int i = 0; i < t->count; i++) {
        if (!t->e[i].dirty) continue;
        if (clear) t->e[i].dirty = 0;
        cb(ctx, t->e[i].name, t->e[i].value);
    }
}

int stats_player_dirty(Player *p) { return table_for(p)->dirty; }

/* JsonPrimitive.getAsInt on a number: Integer.parseInt, else Long.parseLong(...).intValue(), else
 * BigDecimal.intValue - the low 32 bits of the integer part */
static int json_int_value(double d) {
    if (d != d) return 0;
    if (d >= 9.2233720368547758e18 || d <= -9.2233720368547758e18) return 0;
    return (int)(int32_t)(uint32_t)(uint64_t)(int64_t)d;
}

/* StatList.getOneShotStat: every StatBase name (built once from stats_each_criteria) */
static StrMap g_stat_names;
static int g_stat_names_built;
static void stat_name_cb(void *ctx, const char *name) { (void)ctx; strmap_put(&g_stat_names, name, (void *)1); }
static int stat_name_known(const char *name) {
    if (!g_stat_names_built) { stats_each_criteria(stat_name_cb, NULL); g_stat_names_built = 1; }
    return strmap_get(&g_stat_names, name) != NULL;
}

/* StatisticsManagerServer.readStatFile: statsData.clear(), then putAll(parseJson(file)) - parseJson keeps the names
 * StatList knows (warning about the rest), reads a number or {"value": n} (anything else is 0) and returns a
 * HashMap, so the entries reach the ConcurrentHashMap in that HashMap's order (stats_player_save replays it) */
int stats_player_load(Player *p, const char *path) {
    StatTable *t = table_for(p);
    size_t len;
    char *txt = (char *)file_read(path, &len);
    if (!txt) return 0;
    JVal *j = json_parse(txt);
    int n = 0;
    if (!j) {
        log_warn("Couldn't parse statistics file %s", path);
    } else {
        table_free(t);
        int cnt = j->type == J_OBJ ? j->count : 0;
        const char **keys = xcalloc((size_t)cnt + 1, sizeof(char *));
        int *vals = xcalloc((size_t)cnt + 1, sizeof(int));
        int32_t *hash = xcalloc((size_t)cnt + 1, sizeof(int32_t));
        int *perm = xcalloc((size_t)cnt + 1, sizeof(int));
        StrMap seen = {0};
        for (int i = 0; i < cnt; i++) {
            /* Gson's JsonObject keeps a repeated name at its first position with its last value */
            const JVal *v = j->items[i];
            const JVal *num = v->type == J_NUM ? v : v->type == J_OBJ ? json_get(v, "value") : NULL;
            int value = num && num->type == J_NUM ? json_int_value(num->num) : 0;
            intptr_t at = (intptr_t)strmap_get(&seen, j->keys[i]);
            if (at) { if (at > 0) vals[at - 1] = value; continue; }
            if (!stat_name_known(j->keys[i])) {
                log_warn("Invalid statistic in %s: Don't know what %s is", path, j->keys[i]);
                strmap_put(&seen, j->keys[i], (void *)(intptr_t)-1);
                continue;
            }
            keys[n] = j->keys[i];
            vals[n] = value;
            hash[n] = java_string_hash(j->keys[i]);
            n++;
            strmap_put(&seen, j->keys[i], (void *)(intptr_t)n);
        }
        java_hashmap_order(hash, n, perm);
        for (int i = 0; i < n; i++) table_entry(t, keys[perm[i]], 1)->value = vals[perm[i]];
        t->put_all = n;
        strmap_free(&seen);
        free(keys); free(vals); free(hash); free(perm);
    }
    json_free(j);
    free(txt);
    /* StatisticsManagerServer.readStatFile: everything loaded counts as unsent */
    for (int i = 0; i < t->count; i++) t->e[i].dirty = 1;
    t->dirty = 0;
    return n;
}

/* StatisticsManagerServer.dumpJson: a JsonObject filled in the iteration order of statsData, a ConcurrentHashMap
 * keyed by StatBase (hashCode = statId.hashCode()) that saw readStatFile's putAll and then a put per new statistic */
int stats_player_save(Player *p, const char *path) {
    StatTable *t = table_for(p);
    Buf b = {0};
    buf_push(&b, "{", 1);
    int first = 1;
    int32_t *hash = xcalloc((size_t)t->count + 1, sizeof(int32_t));
    int *perm = xcalloc((size_t)t->count + 1, sizeof(int));
    for (int i = 0; i < t->count; i++) hash[i] = java_string_hash(t->e[i].name);
    java_chm_order(hash, t->count, t->put_all, perm);
    for (int k = 0; k < t->count; k++) {
        int i = perm[k];
        char tmp[256];
        int l = snprintf(tmp, sizeof tmp, "%s\"%s\":%d", first ? "" : ",", t->e[i].name, t->e[i].value);
        buf_push(&b, tmp, (size_t)l);
        first = 0;
    }
    buf_push(&b, "}", 2);
    free(hash); free(perm);
    int ok = file_write(path, b.data, strlen((const char *)b.data));
    buf_free(&b);
    t->dirty = 0;
    return ok;
}

/* The tenths-of-a-heart counters, added as Math.round(amount * 10.0f):
 *   stat.damageDealt  EntityPlayer.attackTargetEntityWithCurrentItem: the target's health before the swing minus after
 *                     (melee only; arrows and thorns do not count)
 *   stat.damageTaken  EntityPlayer.damageEntity: the damage left after armour, potions and absorption, when != 0 */
void stat_add_damage(Player *p, const char *name, float amount) {
    if (amount != amount || amount >= 3.4028235E37f || amount <= -3.4028235E37f) return;
    int v = (int)floorf(amount * 10.0f + 0.5f);
    if (v) stat_add(p, name, v);
}

int stat_get(const char *name) {
    StatEntry *e = name ? stat_entry(name, 0) : NULL;
    return e ? e->value : 0;
}

void stats_reset(void) {
    for (int i = 0; i < ST.count; i++) free(ST.e[i].name);
    free(ST.e);
    strmap_free(&ST.index);
    memset(&ST, 0, sizeof ST);
}

int stats_count(void) {
    int n = 0;
    for (int i = 0; i < ST.count; i++) n += ST.e[i].value != 0;
    return n;
}

/* ================================================================== StatList naming */
enum { SK_MINE, SK_CRAFT, SK_USE, SK_BREAK, SK_PICKUP, SK_DROP };

static unsigned char craftable[ITEM_ID_LIMIT];   /* 0 unknown, 1 no, 2 yes */
static int craftable_done;

static void visit_recipe_result(void *ctx, const char *path) {
    (void)ctx;
    size_t len;
    char *txt = (char *)assets_load("minecraft", path, &len);
    if (!txt) return;
    JVal *j = json_parse(txt);
    const Item *it = item_by_name(json_str(json_get(j, "result"), "item", ""));
    if (it && it->id >= 0 && it->id < ITEM_ID_LIMIT) craftable[it->id] = 2;
    json_free(j);
    free(txt);
}

/* StatList.initCraftableStats: recipe outputs + smelting results */
static void init_craftable(void) {
    if (craftable_done) return;
    craftable_done = 1;
    assets_list("minecraft", "recipes/", visit_recipe_result, NULL);
    for (int id = 1; id < ITEM_ID_LIMIT; id++) {
        const Item *it = item_by_id(id);
        if (!it) continue;
        int metas = it->has_subtypes ? 16 : 1;
        for (int m = 0; m < metas; m++) {
            ItemStack in = stack_make(id, 1, m);
            ItemStack out = furnace_smelting_result(&in);
            if (!stack_empty(&out) && out.id < ITEM_ID_LIMIT) craftable[out.id] = 2;
            stack_free(&out);
        }
    }
}

static int base_exists(int kind, int id) {
    if (id <= 0 || id >= 32000) return 0;
    const Item *it;
    if (kind == SK_MINE) {
        if (id >= 4096 || !BLOCKS[id]) return 0;
        it = item_from_block(BLOCKS[id]);
        return it && it->id != 0 && !(BLOCKS[id]->flags & BF_NO_STATS);
    }
    it = item_by_id(id);
    if (!it || !it->name) return 0;
    if (kind == SK_CRAFT) { init_craftable(); return id < ITEM_ID_LIMIT && craftable[id] == 2; }
    if (kind == SK_BREAK) return it->max_damage > 0 && (!it->has_subtypes || it->max_stack == 1);
    return 1;
}

/* StatList.replaceAllSimilarBlocks (block ids double as item ids) -> id whose stat is used, -1 for none */
static int stat_resolve(int kind, int id) {
    static const int PAIRS[][2] = {{9, 8}, {11, 10}, {91, 86}, {62, 61}, {74, 73}, {94, 93}, {150, 149}, {76, 75},
                                   {124, 123}, {43, 44}, {125, 126}, {181, 182}, {2, 3}, {60, 3}};
    static SC_THREAD_LOCAL int maps[4][256], have[4];
    if (kind == SK_PICKUP || kind == SK_DROP || id >= 256) return base_exists(kind, id) ? id : -1;
    if (id < 0 || kind < 0 || kind > SK_BREAK) return -1;
    if (!have[kind]) {
        int *map = maps[kind];
        for (int i = 0; i < 256; i++) map[i] = base_exists(kind, i) ? i : -1;
        for (size_t k = 0; k < sizeof PAIRS / sizeof PAIRS[0]; k++) {
            int a = PAIRS[k][0], b = PAIRS[k][1];
            if (map[a] >= 0 && map[b] < 0) map[b] = map[a];
            else map[a] = map[b];
        }
        have[kind] = 1;
    }
    return maps[kind][id];
}

static const char *const PREFIXES[6] = {"stat.mineBlock.", "stat.craftItem.", "stat.useItem.", "stat.breakItem.",
                                        "stat.pickup.", "stat.drop."};

static int kind_of_prefix(const char *prefix) {
    for (int i = 0; i < 6; i++) if (!strcmp(prefix, PREFIXES[i])) return i;
    return -1;
}

static int stat_name_for(int kind, int id, char *out, int n) {
    int r = stat_resolve(kind, id);
    if (r < 0) return 0;
    const Item *it = kind == SK_MINE ? item_from_block(BLOCKS[r]) : item_by_id(r);
    if (!it || !it->name) return 0;
    snprintf(out, (size_t)n, "%sminecraft.%s", PREFIXES[kind], it->name);
    return 1;
}

int stat_item_name(const char *prefix, int item_id, char *out, int n) {
    int kind = kind_of_prefix(prefix);
    return kind >= 0 && kind != SK_MINE && stat_name_for(kind, item_id, out, n);
}

void stat_add_item(Player *p, const char *prefix, int item_id, int amount) {
    char name[160];
    if (stat_item_name(prefix, item_id, name, sizeof name)) stat_add(p, name, amount);
}

void stat_use_item(Entity *e, int item_id) {
    if (e && e->kind == ENT_PLAYER && e->player && item_id > 0) stat_add_item(e->player, "stat.useItem.", item_id, 1);
}

void stat_add_mined(Player *p, BState state) {
    char name[160];
    if (stat_name_for(SK_MINE, BS_ID(state), name, sizeof name)) stat_add(p, name, 1);
}

static int has_egg(const EntityType *t) { return t && (t->egg_primary || t->egg_secondary) && t->old_name; }

void stat_add_entity(Player *p, const char *prefix, const Entity *e) {
    if (!e || !has_egg(e->type)) return;
    char name[160];
    snprintf(name, sizeof name, "%s%s", prefix, e->type->old_name);
    stat_add(p, name, 1);
}

void stats_on_jump(Player *p) { stat_add(p, "stat.jump", 1); }

/* ================================================================== formatting (IStatType) */
static void java_double(double d, char *out, int n) {
    char buf[64];
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, d);
        if (strtod(buf, NULL) == d) break;
    }
    if (!strchr(buf, '.') && !strchr(buf, 'e')) strcat(buf, ".0");
    snprintf(out, (size_t)n, "%s", buf);
}

static int stat_type(const char *name) {
    if (!strcmp(name, "stat.playOneMinute") || !strcmp(name, "stat.timeSinceDeath") || !strcmp(name, "stat.sneakTime")) return 1;
    size_t l = strlen(name);
    if (l > 5 && !strcmp(name + l - 5, "OneCm")) return 2;
    if (!strcmp(name, "stat.damageDealt") || !strcmp(name, "stat.damageTaken")) return 3;
    return 0;
}

const char *stat_format(const char *name, int v, char *out, int n) {
    char num[64];
    switch (stat_type(name)) {
    case 1: {
        double s = v / 20.0, m = s / 60.0, h = m / 60.0, d = h / 24.0, y = d / 365.0;
        if (y > 0.5) snprintf(out, (size_t)n, "%.2f y", y);
        else if (d > 0.5) snprintf(out, (size_t)n, "%.2f d", d);
        else if (h > 0.5) snprintf(out, (size_t)n, "%.2f h", h);
        else if (m > 0.5) snprintf(out, (size_t)n, "%.2f m", m);
        else { java_double(s, num, sizeof num); snprintf(out, (size_t)n, "%s s", num); }
        break;
    }
    case 2: {
        double m = v / 100.0, km = m / 1000.0;
        if (km > 0.5) snprintf(out, (size_t)n, "%.2f km", km);
        else if (m > 0.5) snprintf(out, (size_t)n, "%.2f m", m);
        else snprintf(out, (size_t)n, "%d cm", v);
        break;
    }
    case 3: snprintf(out, (size_t)n, "%.2f", v * 0.1); break;
    default: {
        /* NumberFormat.getIntegerInstance(Locale.US) */
        char digits[32];
        snprintf(digits, sizeof digits, "%d", v < 0 ? -v : v);
        int len = (int)strlen(digits), k = 0;
        if (v < 0) num[k++] = '-';
        for (int i = 0; i < len; i++) {
            if (i > 0 && (len - i) % 3 == 0) num[k++] = ',';
            num[k++] = digits[i];
        }
        num[k] = 0;
        snprintf(out, (size_t)n, "%s", num);
    }
    }
    return out;
}

/* ================================================================== JSON */
int stats_from_json(const char *text) {
    JVal *j = text ? json_parse(text) : NULL;
    if (!j || j->type != J_OBJ) { json_free(j); return 0; }
    int n = 0;
    for (int i = 0; i < j->count; i++) {
        const JVal *v = j->items[i];
        if (v->type == J_NUM) { stat_set(j->keys[i], (int)v->num); n++; }
        else if (v->type == J_OBJ) {
            JVal *val = json_get(v, "value");
            if (val && val->type == J_NUM) { stat_set(j->keys[i], (int)val->num); n++; }
        }
    }
    json_free(j);
    return n;
}

char *stats_to_json(void) {
    Buf b = {0};
    buf_push(&b, "{", 1);
    int first = 1;
    for (int i = 0; i < ST.count; i++) {
        char tmp[256];
        int l = snprintf(tmp, sizeof tmp, "%s\"%s\":%d", first ? "" : ",", ST.e[i].name, ST.e[i].value);
        buf_push(&b, tmp, (size_t)l);
        first = 0;
    }
    buf_push(&b, "}", 2);   /* includes the terminator */
    return (char *)b.data;
}

/* ================================================================== session */
static void (*orig_open_container)(void *ctx, Player *p, int x, int y, int z, int kind);

/* BlockChest / BlockFurnace / ... onBlockActivated stats */
static void open_container_hook(void *ctx, Player *p, int x, int y, int z, int kind) {
    static const char *const NAMES[] = {"stat.chestOpened", "stat.enderchestOpened", "stat.craftingTableInteraction",
                                        "stat.furnaceInteraction", NULL, "stat.brewingstandInteraction",
                                        "stat.beaconInteraction", "stat.hopperInspected", "stat.dispenserInspected",
                                        "stat.shulkerBoxOpened", NULL};
    /* the stats are added by the Block*.onBlockActivated overrides; a spectator's displayGUIChest adds none */
    if (p && p->e.world && !p->e.world->is_remote && p->game_type != 3) {
        const char *name = NULL;
        if (kind >= 0 && kind <= 10) name = NAMES[kind];
        if (kind == 0 && BS_ID(world_get_state(p->e.world, x, y, z)) == 146) name = "stat.trappedChestTriggered";
        if (kind == 8 && BS_ID(world_get_state(p->e.world, x, y, z)) == 158) name = "stat.dropperInspected";
        /* no GUI_ENTITY_MERCHANT mapping: TALKED_TO_VILLAGER is added by EntityVillager.processInteract
         * (mobs_passive2.c villager_interact, main hand only), not when the trade GUI opens */
        if (name) stat_add(p, name, 1);
    }
    if (orig_open_container) orig_open_container(ctx, p, x, y, z, kind);
}

static int stats_path(Game *g, char *out, size_t n) {
    World *w = g ? g->world : NULL;
    Player *p = g ? g->player : NULL;
    if (!w || !p || w->is_remote || !w->dir[0]) return 0;
    char uuid[40];
    uuid_format(p->e.uuid_most, p->e.uuid_least, uuid);
    snprintf(out, n, "%s/stats/%s.json", w->dir, uuid);
    return 1;
}

void stats_load(Game *g) {
    stats_reset();
    if (g_client_hooks.open_container != open_container_hook) {
        orig_open_container = g_client_hooks.open_container;
        g_client_hooks.open_container = open_container_hook;
    }
    char path[1300];
    if (!stats_path(g, path, sizeof path)) return;
    size_t len;
    char *txt = (char *)file_read(path, &len);
    if (txt) {
        int n = stats_from_json(txt);
        log_info("stats: loaded %d statistics from %s", n, path);
        free(txt);
    }
    ST.dirty = 0;
}

void stats_save(Game *g) {
    char path[1300], dir[1300];
    if (!stats_path(g, path, sizeof path) || g->world->read_only) return;
    snprintf(dir, sizeof dir, "%s/stats", g->world->dir);
    dir_create(dir);
    char *json = stats_to_json();
    if (!file_write(path, (const uint8_t *)json, strlen(json))) log_warn("stats: couldn't save %s", path);
    free(json);
    ST.dirty = 0;
}

static int is_horse_type(const Entity *v) {
    static const char *const H[] = {"horse", "donkey", "mule", "skeleton_horse", "zombie_horse", "llama"};
    for (int i = 0; i < 6; i++) if (entity_is_type(v, H[i])) return 1;
    return 0;
}

/* EntityPlayer.onUpdate's statistics, for one player and its own table */
static void tick_player(Player *p, StatTable *t) {
    World *w = p ? p->e.world : NULL;
    if (!p || !w || w->is_remote) return;
    Entity *e = &p->e;
    if (t->player != p || t->world != w) {
        t->have_pos = 0;
        t->fall = 0.0f;
        t->player = p;
        t->world = w;
        t->sleeping = p->sleeping;
    }
#define MV (*t)
    /* EntityPlayer.onUpdate */
    stat_add(p, "stat.playOneMinute", 1);
    if (!p->dead && e->health > 0.0f) stat_add(p, "stat.timeSinceDeath", 1);
    if (e->sneaking || p->input.sneak) stat_add(p, "stat.sneakTime", 1);
    if (p->sleeping && !MV.sleeping) stat_add(p, "stat.sleepInBed", 1);
    MV.sleeping = p->sleeping;
    if (MV.have_pos && !p->dead) {
        double dx = e->posX - MV.x, dy = e->posY - MV.y, dz = e->posZ - MV.z;
        double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < 100.0 * 100.0) {
            if (e->riding) {
                /* addMountedMovementStat */
                int n = (int)lroundf(sqrtf((float)d2) * 100.0f);
                Entity *v = e->riding;
                if (n > 0) {
                    if (v->kind == ENT_VEHICLE && entity_type_name(v) && strstr(entity_type_name(v), "minecart")) stat_add(p, "stat.minecartOneCm", n);
                    else if (entity_is_type(v, "boat")) stat_add(p, "stat.boatOneCm", n);
                    else if (entity_is_type(v, "pig")) stat_add(p, "stat.pigOneCm", n);
                    else if (is_horse_type(v)) stat_add(p, "stat.horseOneCm", n);
                }
            } else if (entity_is_inside_of_material(e, &MAT_WATER)) {
                int n = (int)lroundf(sqrtf((float)d2) * 100.0f);
                if (n > 0) stat_add(p, "stat.diveOneCm", n);
            } else if (e->inWater) {
                int n = (int)lroundf(sqrtf((float)(dx * dx + dz * dz)) * 100.0f);
                if (n > 0) stat_add(p, "stat.swimOneCm", n);
            } else if (entity_is_on_ladder(e)) {
                if (dy > 0.0) stat_add(p, "stat.climbOneCm", (int)llround(dy * 100.0));
            } else if (e->onGround) {
                int n = (int)lroundf(sqrtf((float)(dx * dx + dz * dz)) * 100.0f);
                if (n > 0) stat_add(p, e->sprinting ? "stat.sprintOneCm" : entity_is_sneaking(e) ? "stat.crouchOneCm" : "stat.walkOneCm", n);
            } else if (entity_is_elytra_flying(e)) {
                /* gliding counts all three axes, and every tick of it (no 25 cm floor) */
                int n = (int)lroundf(sqrtf((float)d2) * 100.0f);
                stat_add(p, "stat.aviateOneCm", n);
            } else {
                int n = (int)lroundf(sqrtf((float)(dx * dx + dz * dz)) * 100.0f);
                if (n > 25) stat_add(p, "stat.flyOneCm", n);
            }
        }
        /* EntityPlayer.fall: landing after falling at least 2 blocks */
        if (MV.fall >= 2.0f && e->fallDistance == 0.0f && e->onGround && !e->inWater && !p->allow_flying)
            stat_add(p, "stat.fallOneCm", (int)llround((double)MV.fall * 100.0));
    }
    MV.fall = e->fallDistance;
    MV.x = e->posX; MV.y = e->posY; MV.z = e->posZ;
    MV.have_pos = 1;
#undef MV
}

void stats_tick(Game *g) {
    Player *p = g ? g->player : NULL;
    if (!p || !g->world || p->e.world != g->world) return;
    tick_player(p, &ST_local);
}

/* the same counters for a player the server serves, run from sv_player_tick */
void stats_tick_player(Player *p) {
    if (!p) return;
    StatTable *t = table_for(p);
    if (t != &ST_local) tick_player(p, t);
}

/* ================================================================== GuiStats */
static const char *const GENERAL[] = {
    "stat.leaveGame", "stat.playOneMinute", "stat.timeSinceDeath", "stat.sneakTime", "stat.walkOneCm", "stat.crouchOneCm",
    "stat.sprintOneCm", "stat.swimOneCm", "stat.fallOneCm", "stat.climbOneCm", "stat.flyOneCm", "stat.diveOneCm",
    "stat.minecartOneCm", "stat.boatOneCm", "stat.pigOneCm", "stat.horseOneCm", "stat.aviateOneCm", "stat.jump",
    "stat.drop", "stat.damageDealt", "stat.damageTaken", "stat.deaths", "stat.mobKills", "stat.animalsBred",
    "stat.playerKills", "stat.fishCaught", "stat.talkedToVillager", "stat.tradedWithVillager", "stat.cakeSlicesEaten",
    "stat.cauldronFilled", "stat.cauldronUsed", "stat.armorCleaned", "stat.bannerCleaned", "stat.brewingstandInteraction",
    "stat.beaconInteraction", "stat.dropperInspected", "stat.hopperInspected", "stat.dispenserInspected",
    "stat.noteblockPlayed", "stat.noteblockTuned", "stat.flowerPotted", "stat.trappedChestTriggered",
    "stat.enderchestOpened", "stat.itemEnchanted", "stat.recordPlayed", "stat.furnaceInteraction",
    "stat.craftingTableInteraction", "stat.chestOpened", "stat.sleepInBed", "stat.shulkerBoxOpened",
};
#define N_GENERAL ((int)(sizeof GENERAL / sizeof GENERAL[0]))

/* scoreboard.c (commands agent): IScoreCriteria.INSTANCES gets a ScoreCriteriaStat from every StatBase constructor, in
 * creation order - the general stats (StatList's static fields), killEntity / entityKilledBy for each spawn egg
 * (EntityList.ENTITY_EGGS), then StatList.init's mining, use, break, craft and pickup / drop stats. They are made
 * before replaceAllSimilarBlocks merges them, so merged-away names (stat.mineBlock.minecraft.grass) are criteria too. */
void stats_each_criteria(void (*cb)(void *ctx, const char *name), void *ctx) {
    char b[200];
    for (int i = 0; i < N_GENERAL; i++) cb(ctx, GENERAL[i]);
    for (int i = 0; i < entity_type_count(); i++) {
        const EntityType *t = entity_type_at(i);
        if (!has_egg(t)) continue;
        snprintf(b, sizeof b, "stat.killEntity.%s", t->old_name);
        cb(ctx, b);
        snprintf(b, sizeof b, "stat.entityKilledBy.%s", t->old_name);
        cb(ctx, b);
    }
    for (int id = 1; id < 4096; id++) {
        if (!base_exists(SK_MINE, id)) continue;
        const Item *it = item_from_block(BLOCKS[id]);
        if (!it || !it->name) continue;
        snprintf(b, sizeof b, "%sminecraft.%s", PREFIXES[SK_MINE], it->name);
        cb(ctx, b);
    }
    static const int KINDS[3] = {SK_USE, SK_BREAK, SK_CRAFT};
    for (int k = 0; k < 3; k++)
        for (int id = 1; id < 32000; id++) {
            if (!base_exists(KINDS[k], id)) continue;
            snprintf(b, sizeof b, "%sminecraft.%s", PREFIXES[KINDS[k]], item_by_id(id)->name);
            cb(ctx, b);
        }
    for (int id = 1; id < 32000; id++) {
        if (!base_exists(SK_PICKUP, id)) continue;
        snprintf(b, sizeof b, "%sminecraft.%s", PREFIXES[SK_PICKUP], item_by_id(id)->name);
        cb(ctx, b);
        snprintf(b, sizeof b, "%sminecraft.%s", PREFIXES[SK_DROP], item_by_id(id)->name);
        cb(ctx, b);
    }
}

typedef struct {
    ButtonList buttons;
    int mode;                  /* 0 general, 1 blocks, 2 items, 3 mobs */
    ScrollList lists[4];
    int *ids[2];               /* block ids (item ids of the block items) / item ids */
    int id_count[2];
    const EntityType **mobs;
    int mob_count;
    int sort_column[2], sort_order[2], header_pressed[2];
    int downloading;           /* GuiStats.doesGuiPauseGame: waiting for SPacketStatistics (servers only) */
} StatsData;

static StatsData *g_stats_data;

static void draw_sprite(int x, int y, int u, int v) {
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/container/stats_icons.png");
    gui_draw_tex_scaled(x, y, (float)u, (float)v, 18, 18, 18, 18, 128.0f, 128.0f);
}

/* stat of column c for list kind (1 blocks, 2 items): -1 when the stat does not exist */
static int column_kind(int list, int c) {
    static const int BLOCK_COLS[5] = {SK_CRAFT, SK_USE, SK_MINE, SK_PICKUP, SK_DROP};
    static const int ITEM_COLS[5] = {SK_BREAK, SK_CRAFT, SK_USE, SK_PICKUP, SK_DROP};
    return list == 1 ? BLOCK_COLS[c] : ITEM_COLS[c];
}

static int column_stat(int list, int c, int item_id, char *name, int n) {
    int kind = column_kind(list, c);
    if (kind == SK_MINE) {
        const Item *it = item_by_id(item_id);
        const Block *b = it ? block_from_item(it) : NULL;
        return b && stat_name_for(SK_MINE, b->id, name, n);
    }
    return stat_name_for(kind, item_id, name, n);
}

static int stat_positive(int kind, int id) {
    char name[160];
    return stat_name_for(kind, id, name, sizeof name) && stat_get(name) > 0;
}

static void build_lists(StatsData *d) {
    free(d->ids[0]); free(d->ids[1]); free(d->mobs);
    d->ids[0] = xcalloc(4096, sizeof(int));
    d->ids[1] = xcalloc(32000, sizeof(int));
    d->id_count[0] = d->id_count[1] = 0;
    /* MINE_BLOCK_STATS */
    for (int id = 1; id < 4096; id++) {
        if (!BLOCKS[id] || stat_resolve(SK_MINE, id) != id) continue;
        const Item *it = item_from_block(BLOCKS[id]);
        if (!it) continue;
        if (stat_positive(SK_MINE, id) || stat_positive(SK_USE, it->id) || stat_positive(SK_CRAFT, it->id) ||
            stat_positive(SK_PICKUP, it->id) || stat_positive(SK_DROP, it->id))
            d->ids[0][d->id_count[0]++] = it->id;
    }
    /* USE_ITEM_STATS (items that are not ItemBlocks) */
    for (int id = 256; id < 32000; id++) {
        const Item *it = item_by_id(id);
        if (!it || !it->name || it->block) continue;
        if (stat_positive(SK_USE, id) || stat_positive(SK_BREAK, id) || stat_positive(SK_CRAFT, id) ||
            stat_positive(SK_PICKUP, id) || stat_positive(SK_DROP, id))
            d->ids[1][d->id_count[1]++] = id;
    }
    d->mob_count = 0;
    d->mobs = xcalloc((size_t)entity_type_count() + 1, sizeof(EntityType *));
    for (int i = 0; i < entity_type_count(); i++) {
        const EntityType *t = entity_type_at(i);
        if (!has_egg(t)) continue;
        char a[160], b[160];
        snprintf(a, sizeof a, "stat.killEntity.%s", t->old_name);
        snprintf(b, sizeof b, "stat.entityKilledBy.%s", t->old_name);
        if (stat_get(a) > 0 || stat_get(b) > 0) d->mobs[d->mob_count++] = t;
    }
}

static int stats_compare(StatsData *d, int list, int a, int b) {
    int col = d->sort_column[list - 1];
    if (col >= 0) {
        char na[160], nb[160];
        int ha = column_stat(list, col, a, na, sizeof na), hb = column_stat(list, col, b, nb, sizeof nb);
        if (ha || hb) {
            if (!ha) return 1;
            if (!hb) return -1;
            int va = stat_get(na), vb = stat_get(nb);
            if (va != vb) return (va - vb) * d->sort_order[list - 1];
        }
    }
    return a - b;
}

/* Collections.sort with the current column / order (stable insertion sort) */
static void sort_ids(StatsData *d, int list) {
    int *ids = d->ids[list - 1], n = d->id_count[list - 1];
    for (int i = 1; i < n; i++) {
        int v = ids[i], j = i - 1;
        while (j >= 0 && stats_compare(d, list, ids[j], v) > 0) { ids[j + 1] = ids[j]; j--; }
        ids[j + 1] = v;
    }
}

static void sort_by_column(StatsData *d, int list, int col) {
    int *so = &d->sort_order[list - 1], *sc = &d->sort_column[list - 1];
    if (col != *sc) { *sc = col; *so = -1; }
    else if (*so == -1) *so = 1;
    else { *sc = -1; *so = 0; }
    sort_ids(d, list);
}

static void render_stat(int list, int c, int item_id, int x, int y, int even) {
    char name[160], txt[64];
    if (column_stat(list, c, item_id, name, sizeof name)) stat_format(name, stat_get(name), txt, sizeof txt);
    else snprintf(txt, sizeof txt, "-");
    font_draw_shadow(txt, (float)(x - font_width(txt)), (float)(y + 5), even ? 0xFFFFFF : 0x909090);
}

static void draw_general_entry(ScrollList *l, int i, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    const char *key = !strcmp(GENERAL[i], "stat.craftingTableInteraction") ? "stat.workbenchInteraction" : GENERAL[i];
    uint32_t col = i % 2 == 0 ? 0xFFFFFF : 0x909090;
    font_draw_shadow(i18n(key), (float)(x + 2), (float)(y + 1), col);
    char v[64];
    stat_format(GENERAL[i], stat_get(GENERAL[i]), v, sizeof v);
    font_draw_shadow(v, (float)(x + 2 + 213 - font_width(v)), (float)(y + 1), col);
}

static void draw_header(StatsData *d, int list, int x, int y) {
    static const int ICONS[2][5] = {{18, 36, 54, 90, 108}, {72, 18, 36, 90, 108}};
    int hp = d->header_pressed[list - 1];
    if (!plat_mouse_down(0)) hp = d->header_pressed[list - 1] = -1;
    for (int c = 0; c < 5; c++) {
        int cx = x + 115 + 50 * c - 18;
        draw_sprite(cx, y + 1, 0, hp == c ? 0 : 18);
    }
    int sc = d->sort_column[list - 1];
    if (sc != -1) draw_sprite(x + 79 + 50 * sc, y + 1, d->sort_order[list - 1] == 1 ? 36 : 18, 0);
    for (int c = 0; c < 5; c++) {
        int cx = x + 115 + 50 * c - 18;
        if (hp == c) draw_sprite(cx + 1, y + 2, ICONS[list - 1][c], 18);
        else draw_sprite(cx, y + 1, ICONS[list - 1][c], 18);
    }
}

static void draw_item_entry(ScrollList *l, int i, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    StatsData *d = g_stats_data;
    int list = l == &d->lists[1] ? 1 : 2;
    if (i == 0) draw_header(d, list, x, y - l->header_padding);
    int id = d->ids[list - 1][i];
    draw_sprite(x + 40 + 1, y + 1, 0, 0);
    ItemStack st = stack_make(id, 1, 0);
    gui_draw_item(&st, x + 40 + 2, y + 2);
    for (int c = 0; c < 5; c++) render_stat(list, c, id, x + 115 + 50 * c, y, i % 2 == 0);
}

static void draw_mob_entry(ScrollList *l, int i, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    StatsData *d = g_stats_data;
    const EntityType *t = d->mobs[i];
    char key[160], name[160], a[160], b[160], sa[16], sb[16];
    snprintf(key, sizeof key, "entity.%s.name", t->old_name);
    snprintf(name, sizeof name, "%s", i18n(key));
    snprintf(a, sizeof a, "stat.killEntity.%s", t->old_name);
    snprintf(b, sizeof b, "stat.entityKilledBy.%s", t->old_name);
    int kills = stat_get(a), killed = stat_get(b);
    snprintf(sa, sizeof sa, "%d", kills);
    snprintf(sb, sizeof sb, "%d", killed);
    char l1[256], l2[256];
    snprintf(l1, sizeof l1, "%s", kills ? i18n_fmt("stat.entityKills", sa, name, NULL, NULL, NULL, NULL, NULL, NULL)
                                        : i18n_fmt("stat.entityKills.none", name, NULL, NULL, NULL, NULL, NULL, NULL, NULL));
    snprintf(l2, sizeof l2, "%s", killed ? i18n_fmt("stat.entityKilledBy", name, sb, NULL, NULL, NULL, NULL, NULL, NULL)
                                         : i18n_fmt("stat.entityKilledBy.none", name, NULL, NULL, NULL, NULL, NULL, NULL, NULL));
    font_draw_shadow(name, (float)(x + 2 - 10), (float)(y + 1), 0xFFFFFF);
    font_draw_shadow(l1, (float)(x + 2), (float)(y + 1 + FONT_HEIGHT), kills ? 0x909090 : 0x606060);
    font_draw_shadow(l2, (float)(x + 2), (float)(y + 1 + FONT_HEIGHT * 2), killed ? 0x909090 : 0x606060);
}

static void stats_layout(Screen *s, Game *g);
static Screen *g_stats_screen;

/* GuiStats.initGui: CPacketClientStatus REQUEST_STATS, and "Downloading statistics..." until the answer arrives
 * (onStatsUpdated). The integrated server of a single-player world answers within the tick, so there the lists are
 * shown at once. */
static void stats_init(Screen *s, Game *g) {
    StatsData *d = s->data;
    g_stats_screen = s;
    d->downloading = net_active();
    if (d->downloading) net_send_client_status(1);
    stats_layout(s, g);
}

/* IProgressMeter.onStatsUpdated (NetHandlerPlayClient.handleStatistics with GuiStats open) */
void stats_screen_updated(void) {
    Screen *s = g_stats_screen;
    if (!s || !s->data || !((StatsData *)s->data)->downloading) return;
    ((StatsData *)s->data)->downloading = 0;
    stats_layout(s, &g_game);
}

static void stats_layout(Screen *s, Game *g) {
    (void)g;
    StatsData *d = s->data;
    g_stats_data = d;
    int w = s->width, h = s->height;
    build_lists(d);
    float amounts[4];
    for (int i = 0; i < 4; i++) amounts[i] = d->lists[i].amount;
    sl_init(&d->lists[0], w, h, 32, h - 64, 10, 220, w / 2 + 124);
    d->lists[0].size = N_GENERAL;
    d->lists[0].draw_entry = draw_general_entry;
    for (int k = 1; k <= 2; k++) {
        sl_init(&d->lists[k], w, h, 32, h - 64, 20, 375, w / 2 + 140);
        d->lists[k].header_padding = 20;
        d->lists[k].size = d->id_count[k - 1];
        d->lists[k].draw_entry = draw_item_entry;
    }
    sl_init(&d->lists[3], w, h, 32, h - 64, FONT_HEIGHT * 4, 220, w / 2 + 124);
    d->lists[3].size = d->mob_count;
    d->lists[3].draw_entry = draw_mob_entry;
    for (int i = 0; i < 4; i++) { d->lists[i].show_selection_box = 0; d->lists[i].amount = amounts[i]; }
    for (int k = 1; k <= 2; k++) sort_ids(d, k);   /* keep the chosen ordering after a resize */
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, w / 2 + 4, h - 28, 150, 20, i18n("gui.done"));
    bl_add(&d->buttons, 1, w / 2 - 160, h - 52, 80, 20, i18n("stat.generalButton"));
    bl_add(&d->buttons, 2, w / 2 - 80, h - 52, 80, 20, i18n("stat.blocksButton"))->enabled = d->id_count[0] > 0;
    bl_add(&d->buttons, 3, w / 2, h - 52, 80, 20, i18n("stat.itemsButton"))->enabled = d->id_count[1] > 0;
    bl_add(&d->buttons, 4, w / 2 + 80, h - 52, 80, 20, i18n("stat.mobsButton"))->enabled = d->mob_count > 0;
}

static void hover_text(const char *s, int mx, int my) {
    if (!s || !*s) return;
    int x = mx + 12, y = my - 12, w = font_width(s);
    gui_draw_gradient(x - 3, y - 3, x + w + 3, y + 8 + 3, 0xC0000000u, 0xC0000000u);
    font_draw_shadow(s, (float)x, (float)y, 0xFFFFFFFF);
}

static const char *header_key(int list, int c) {
    static const char *const B[5] = {"stat.crafted", "stat.used", "stat.mined", "stat.pickup", "stat.dropped"};
    static const char *const I[5] = {"stat.depleted", "stat.crafted", "stat.used", "stat.pickup", "stat.dropped"};
    return list == 1 ? B[c] : I[c];
}

static void stats_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    StatsData *d = s->data;
    g_stats_data = d;
    if (d->downloading) {
        static const char *const LOADING[7] = {"oooooo", "Oooooo", "oOoooo", "ooOooo", "oooOoo", "ooooOo", "oooooO"};
        gui_draw_default_background(g);
        font_draw_centered(i18n("multiplayer.downloadingStats"), s->width / 2, s->height / 2, 0xFFFFFF);
        font_draw_centered(LOADING[(int)((int64_t)(plat_time() * 1000.0) / 150 % 7)], s->width / 2, s->height / 2 + FONT_HEIGHT * 2, 0xFFFFFF);
        return;
    }
    ScrollList *l = &d->lists[d->mode];
    sl_draw(l, g, mx, my);
    if ((d->mode == 1 || d->mode == 2) && my >= l->top && my <= l->bottom) {
        /* Stats.renderDecorations */
        int idx = sl_index_at(l, mx, my);
        int x0 = (l->width - l->list_width) / 2;
        if (idx >= 0) {
            if (mx >= x0 + 40 && mx <= x0 + 40 + 20) {
                ItemStack st = stack_make(d->ids[d->mode - 1][idx], 1, 0);
                char name[256];
                gui_item_display_name(&st, name, sizeof name);
                hover_text(name, mx, my);
            }
        } else {
            for (int c = 0; c < 5; c++)
                if (mx >= x0 + 115 + 50 * c - 18 && mx <= x0 + 115 + 50 * c) hover_text(i18n(header_key(d->mode, c)), mx, my);
        }
    }
    font_draw_centered(i18n("gui.stats"), s->width / 2, 20, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

static void stats_action(Screen *s, Game *g, Button *b) {   /* GuiStats.actionPerformed */
    StatsData *d = s->data;
    switch (b->id) {
    case 0: game_display_screen(g, g->world ? screen_pause() : NULL); return;
    case 1: d->mode = 0; return;
    case 2: d->mode = 1; return;
    case 3: d->mode = 2; return;
    case 4: d->mode = 3; return;
    default: return;
    }
}

static void stats_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    StatsData *d = s->data;
    if (d->downloading) return;   /* no buttons or lists yet */
    /* GuiStats.handleMouseInput: super.handleMouseInput (mouseClicked: the loop), then displaySlot.handleMouseInput -
     * [forgegui5] the list the loop's action left shown, whatever it did */
    if (bl_press(&d->buttons, mx, my, button, stats_action) == 2) return;
    if (button != 0 || (d->mode != 1 && d->mode != 2)) return;
    ScrollList *l = &d->lists[d->mode];
    if (my < l->top || my > l->bottom) return;
    int x0 = l->left + l->width / 2 - l->list_width / 2, x1 = l->left + l->width / 2 + l->list_width / 2;
    int rel = my - l->top - l->header_padding + (int)l->amount - 4;
    if (mx < x0 || mx > x1 || rel >= 0 || l->size == 0) return;
    /* GuiStats.Stats.clickedHeader */
    int hx = mx - x0, hp = -1;
    for (int c = 0; c < 5; c++) if (hx >= 79 + 50 * c && hx < 115 + 50 * c) hp = c;
    d->header_pressed[d->mode - 1] = hp;
    if (hp >= 0) {
        sort_by_column(d, d->mode, hp);
        gui_play_click();
    }
}

static void stats_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

static void stats_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    StatsData *d = s->data;
    if (d->downloading) return;
    sl_wheel(&d->lists[d->mode], delta);
}

static void stats_close(Screen *s, Game *g) {
    (void)g;
    StatsData *d = s->data;
    if (!d) return;
    if (g_stats_data == d) g_stats_data = NULL;
    if (g_stats_screen == s) g_stats_screen = NULL;
    free(d->ids[0]); free(d->ids[1]); free(d->mobs);
    free(d);
    s->data = NULL;
}

static const ScreenClass STATS_CLASS = {.name = "GuiStats", .init = stats_init, .draw = stats_draw, .key = stats_key,
    .mouse_down = stats_mouse_down, .wheel = stats_wheel, .close = stats_close, .pauses_game = 1};

Screen *screen_statistics(void) {
    StatsData *d = xcalloc(1, sizeof *d);
    d->sort_column[0] = d->sort_column[1] = -1;
    d->header_pressed[0] = d->header_pressed[1] = -1;
    return screen_new(&STATS_CLASS, d);
}
