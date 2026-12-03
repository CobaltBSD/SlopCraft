/* world.c - World / Chunk / WorldServer core: chunk cache, block access, heightmaps, lighting,
 * neighbour notification, scheduled and random ticks, redstone queries, collision and ray tracing.
 *
 * Everything here belongs to the game thread, with one exception: the chunk mesher reads it from the batcher
 * threads (render_chunks.c). That reading is confined to a WorldChunkView - the ChunkCache equivalent, a 3x3 block
 * of columns resolved here before a build is queued - so a worker never walks the chunk hash, which chunk_insert
 * rehashes in place, and never enters the generator, whose GenLayer stack has one shared arena. The lifetime half
 * is world_chunk_render_ref and the pending-free list. */
#include "mods.h"
#include "world.h"
#include "dragon_fight.h"
#include "platform.h"   /* plat_time for the chunk loading budget */
#include "entity.h"
#include "gen.h"
#include "blocks_internal.h"
#include "datafix.h"
#include "simd.h"       /* sky_light_map's vector path */
#include "gen_biome.h"
#include "tile_tick.h"
#include "entity_internal.h"
#include <ctype.h>
#include <math.h>
#include <limits.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#define SEA_LEVEL 63
/* World.lightUpdateBlockList. Vanilla's is a field of each World; here it is scratch, one per thread, because the
 * client's thread relights its own world (block changes from the server, checkLight on its ticks) while the
 * integrated server's thread relights the server's - one shared array had the two floods writing into each other's
 * queue, which could leave wrong light in the world the server saves. Allocated on a thread's first light update. */
#define LIGHT_UPDATE_CAP 32768
static SC_THREAD_LOCAL int *light_update_list;

void world_thread_exit(void) {
    free(light_update_list);
    light_update_list = NULL;
}

/* ------------------------------------------------------------------ world info (level.dat) */
static void copy_str(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

static Nbt *ensure_game_rules(Nbt *data);
/* String.equalsIgnoreCase for ASCII names */
static int str_casecmp(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 1;
    return *a != *b;
}

static int info_from_nbt(WorldInfo *info, Nbt *root) {
    Nbt *d = nbt_get(root, "Data");
    if (!d) return 0;
    /* SaveFormatOld.getWorldData: new WorldInfo(dataFixer.process(FixTypes.LEVEL, Data)) (the LEVEL walker fixes the
     * Player tag as PLAYER); an exception is caught there and the file counts as unreadable */
    if (!datafix_process(DF_LEVEL, d)) return 0;
    memset(info, 0, sizeof *info);
    copy_str(info->level_name, sizeof info->level_name, nbt_string(d, "LevelName", "World"));
    info->seed = nbt_int(d, "RandomSeed", 0);
    info->total_time = nbt_int(d, "Time", 0);
    info->world_time = nbt_int(d, "DayTime", info->total_time);
    info->spawn_x = (int)nbt_int(d, "SpawnX", 0);
    info->spawn_y = (int)nbt_int(d, "SpawnY", 64);
    info->spawn_z = (int)nbt_int(d, "SpawnZ", 0);
    info->game_type = (int)nbt_int(d, "GameType", 0);
    info->hardcore = (int)nbt_int(d, "hardcore", 0);
    info->allow_commands = (int)nbt_int(d, "allowCommands", info->game_type == 1);
    info->map_features = (int)nbt_int(d, "MapFeatures", 1);
    info->difficulty = (int)nbt_int(d, "Difficulty", 2);
    info->difficulty_locked = (int)nbt_int(d, "DifficultyLocked", 0);
    info->initialized = (int)nbt_int(d, "initialized", 1);
    /* WorldInfo(NBTTagCompound): WorldType.byName ignores case (unknown names become DEFAULT) and the versioned
     * DEFAULT type with generatorVersion 0 (or none) is DEFAULT_1_1; generatorOptions is read only with a name */
    copy_str(info->generator_name, sizeof info->generator_name, "default");
    const char *gname = nbt_string(d, "generatorName", NULL);
    if (gname) {
        static const char *const types[] = {"default", "flat", "largeBiomes", "amplified", "customized",
                                            "debug_all_block_states", "default_1_1"};
        for (int i = 0; i < (int)(sizeof types / sizeof types[0]); i++)
            if (!str_casecmp(types[i], gname)) { copy_str(info->generator_name, sizeof info->generator_name, types[i]); break; }
        if (!strcmp(info->generator_name, "default") && nbt_int(d, "generatorVersion", 0) == 0)
            copy_str(info->generator_name, sizeof info->generator_name, "default_1_1");
        copy_str(info->generator_options, sizeof info->generator_options, nbt_string(d, "generatorOptions", ""));
    }
    info->raining = (int)nbt_int(d, "raining", 0);
    info->rain_time = (int)nbt_int(d, "rainTime", 0);
    info->thundering = (int)nbt_int(d, "thundering", 0);
    info->thunder_time = (int)nbt_int(d, "thunderTime", 0);
    info->clear_weather_time = (int)nbt_int(d, "clearWeatherTime", 0);
    info->player = nbt_get(d, "Player");
    info->game_rules = ensure_game_rules(d);
    info->raw = root;
    return 1;
}

int world_load_info(const char *dir, WorldInfo *info) {
    char path[1100];
    snprintf(path, sizeof path, "%s/level.dat", dir);
    Nbt *root = nbt_load_gzip(path);
    if (root && info_from_nbt(info, root)) return 1;
    nbt_free(root);
    snprintf(path, sizeof path, "%s/level.dat_old", dir);
    root = nbt_load_gzip(path);
    if (root && info_from_nbt(info, root)) {
        log_warn("%s/level.dat is unreadable, using level.dat_old", dir);
        return 1;
    }
    nbt_free(root);
    return 0;
}

/* GameRules: the 1.12.2 constructor's rules with their defaults, in the TreeMap (name) order WorldInfo writes them.
 * Every level.dat vanilla writes carries the full compound; rules missing from an older or hand-made file are added
 * with their defaults, as GameRules.readFromNBT leaves them. */
static const char *const DEFAULT_RULES[][2] = {
    {"announceAdvancements", "true"},
    {"commandBlockOutput", "true"},
    {"disableElytraMovementCheck", "false"},
    {"doDaylightCycle", "true"},
    {"doEntityDrops", "true"},
    {"doFireTick", "true"},
    {"doLimitedCrafting", "false"},
    {"doMobLoot", "true"},
    {"doMobSpawning", "true"},
    {"doTileDrops", "true"},
    {"doWeatherCycle", "true"},
    {"gameLoopFunction", "-"},
    {"keepInventory", "false"},
    {"logAdminCommands", "true"},
    {"maxCommandChainLength", "65536"},
    {"maxEntityCramming", "24"},
    {"mobGriefing", "true"},
    {"naturalRegeneration", "true"},
    {"randomTickSpeed", "3"},
    {"reducedDebugInfo", "false"},
    {"sendCommandFeedback", "true"},
    {"showDeathMessages", "true"},
    {"spawnRadius", "10"},
    {"spectatorsGenerateChunks", "true"},
};

#define DEFAULT_RULE_COUNT ((int)(sizeof DEFAULT_RULES / sizeof DEFAULT_RULES[0]))

/* Bumped by everything that changes a rule's string (gamerule_set, a level.dat read or rebuilt): the parsed rules a
 * root World keeps (GameRuleCache) are for one generation. Atomic: the client's and the server's threads each have
 * their own Worlds, but both may write. */
static unsigned g_gamerule_gen = 1;
static void gamerules_changed(void) { sc_atomic_add_fetch(&g_gamerule_gen, 1, SC_ATOMIC_RELEASE); }

static Nbt *ensure_game_rules(Nbt *data) {
    Nbt *r = nbt_get(data, "GameRules");
    if (!r) { r = nbt_new(TAG_COMPOUND, "GameRules"); nbt_add(data, r); }
    for (int i = 0; i < DEFAULT_RULE_COUNT; i++)
        if (!nbt_get(r, DEFAULT_RULES[i][0])) nbt_set_string(r, DEFAULT_RULES[i][0], DEFAULT_RULES[i][1]);
    gamerules_changed();
    return r;
}

/* ------------------------------------------------------------------ game rules (GameRules)
 * WorldServerMulti's DerivedWorldInfo.getGameRulesInstance hands out the overworld's GameRules, so the Nether and
 * the End read and write the overworld's rules: every reader and writer here goes to the root World
 * (World.derived_from), never to the copy of level.dat a dimension was opened from. Every write goes through
 * gamerule_set, which bumps the generation; the readers take the vanilla rules from a parsed copy per root World
 * that is rebuilt when the generation has moved, and a mod's rule from the NBT. */

/* GameRules.Value.setValue: valueBoolean = Boolean.parseBoolean (equalsIgnoreCase "true"); valueInteger = 1/0 from
 * that, replaced by Integer.parseInt when the string is a number (so "abc" is 0, "TRUE" is 1, "07" is 7). Java's
 * parseInt: an optional sign, then decimal digits, nothing else (no blanks), in int range. */
int gamerule_value_bool(const char *v) { return v && !str_casecmp(v, "true"); }
int gamerule_value_int(const char *v) {
    int b = gamerule_value_bool(v);
    if (!v || !*v) return b;
    const char *p = v;
    int neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if (!*p) return b;
    long long n = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return b;
        n = n * 10 + (*p - '0');
        if (n > (long long)INT_MAX + 1) return b;
    }
    if (!neg && n > INT_MAX) return b;
    return (int)(neg ? -n : n);
}

struct GameRuleCache {
    unsigned gen;
    unsigned char present[DEFAULT_RULE_COUNT], b[DEFAULT_RULE_COUNT];
    int i[DEFAULT_RULE_COUNT];
};
static World *rules_root(World *w) {
    while (w->derived_from) w = w->derived_from;
    return w;
}
/* a vanilla rule's index in DEFAULT_RULES (in name order, so a binary search), or -1 for any other name */
static int default_rule_index(const char *name) {
    int lo = 0, hi = DEFAULT_RULE_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1, c = strcmp(name, DEFAULT_RULES[mid][0]);
        if (!c) return mid;
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return -1;
}
static const struct GameRuleCache *rules_cache(World *root) {
    unsigned gen = sc_atomic_load_n(&g_gamerule_gen, SC_ATOMIC_ACQUIRE);
    struct GameRuleCache *c = sc_atomic_load_n(&root->rule_cache, SC_ATOMIC_ACQUIRE);
    if (c && sc_atomic_load_n(&c->gen, SC_ATOMIC_ACQUIRE) == gen) return c;
    if (!c) {   /* (the client's and the server's thread may both read one World: one cache wins) */
        struct GameRuleCache *mine = xcalloc(1, sizeof *mine), *none = NULL;
        if (sc_atomic_compare_exchange_n(&root->rule_cache, &none, mine, 0, SC_ATOMIC_ACQ_REL, SC_ATOMIC_ACQUIRE)) c = mine;
        else { free(mine); c = none; }
    }
    for (int k = 0; k < DEFAULT_RULE_COUNT; k++) {
        const char *v = nbt_string(root->info.game_rules, DEFAULT_RULES[k][0], NULL);
        c->present[k] = v != NULL;
        c->b[k] = (unsigned char)gamerule_value_bool(v);
        c->i[k] = gamerule_value_int(v);
    }
    sc_atomic_store_n(&c->gen, gen, SC_ATOMIC_RELEASE);
    return c;
}

/* GameRules.getBoolean; def when the world has no such rule */
int gamerule_bool(World *w, const char *name, int def) {
    World *r = rules_root(w);
    int k = default_rule_index(name);
    if (k >= 0) {
        const struct GameRuleCache *c = rules_cache(r);
        return c->present[k] ? c->b[k] : def;
    }
    const char *v = nbt_string(r->info.game_rules, name, NULL);
    return v ? gamerule_value_bool(v) : def;
}
/* GameRules.getInt; def when the world has no such rule */
int gamerule_int(World *w, const char *name, int def) {
    World *r = rules_root(w);
    int k = default_rule_index(name);
    if (k >= 0) {
        const struct GameRuleCache *c = rules_cache(r);
        return c->present[k] ? c->i[k] : def;
    }
    const char *v = nbt_string(r->info.game_rules, name, NULL);
    return v ? gamerule_value_int(v) : def;
}
int gamerule_int_value(World *w, const char *name, int def) { return gamerule_int(w, name, def); }

/* GameRules.setOrCreateGameRule on the root World's rules (made, with the level.dat compound they live in, when the
 * world has none yet): the one writer of a rule's string */
void gamerule_set(World *w, const char *name, const char *value) {
    w = rules_root(w);
    if (!w->info.game_rules) {
        if (!w->info.raw) w->info.raw = nbt_new(TAG_COMPOUND, "");
        Nbt *d = nbt_get(w->info.raw, "Data");
        if (!d) d = nbt_add(w->info.raw, nbt_new(TAG_COMPOUND, "Data"));
        Nbt *r = nbt_get(d, "GameRules");
        if (!r || r->type != TAG_COMPOUND) r = nbt_add(d, nbt_new(TAG_COMPOUND, "GameRules"));
        w->info.game_rules = r;
    }
    nbt_set_string(w->info.game_rules, name, value);
    gamerules_changed();
}

/* ------------------------------------------------------------------ the world's block numbering (FML's id map)
 * A mod block's id is handed out when the game starts (a Lua mod's from 256 up, a Forge block's by Forge's registry
 * after those), so it depends on which mods are installed; the chunks store numbers. FML keeps the numbers a world was
 * saved with in its level.dat - FML/Registries/minecraft:blocks/ids, {K: "mod:name", V: id} - and so does this, in
 * the same layout (a world saved by Forge is read the same way, and Forge reads ours). The world keeps its own
 * numbering for good: a chunk is translated to the engine's ids as it loads and back as it saves, so a chunk nobody
 * visited this session is still right next time. A block the world knows that is not registered now loads as air
 * and keeps its id reserved, so its blocks come back with the mod in the chunks that were not saved meanwhile; a
 * block the world has never seen gets its engine id when that is free in the world, the next free one otherwise. A
 * world with no map (a vanilla one, or one saved before this) is taken to use the engine's ids, as it always was. */
struct BlockIdMap {
    int identity;                 /* the world's numbers are the engine's: nothing to translate */
    uint16_t to_engine[4096];     /* world id -> engine id; 0 (air) for a block not registered now */
    uint16_t to_world[4096];      /* engine id -> world id */
    char *name[4096];             /* world id -> "mod:name"; NULL for an id the world does not use */
};

#define MOD_LIST_HOOKS 4
static void (*g_mod_list_hooks[MOD_LIST_HOOKS])(Nbt *list);
void world_add_mod_list_hook(void (*fn)(Nbt *list)) {
    for (int i = 0; i < MOD_LIST_HOOKS; i++) {
        if (g_mod_list_hooks[i] == fn) return;
        if (!g_mod_list_hooks[i]) { g_mod_list_hooks[i] = fn; return; }
    }
}

static void block_full_name(const Block *b, char *out, size_t n) {
    if (strchr(b->name, ':')) snprintf(out, n, "%s", b->name);
    else snprintf(out, n, "minecraft:%s", b->name);
}

/* a compound's child, removed and freed (nothing when there is none) */
static void nbt_drop(Nbt *c, const char *name) {
    if (!c || c->type != TAG_COMPOUND) return;
    for (int i = 0; i < c->count; i++) {
        if (!c->children[i]->name || strcmp(c->children[i]->name, name)) continue;
        nbt_free(c->children[i]);
        memmove(&c->children[i], &c->children[i + 1], sizeof c->children[0] * (size_t)(c->count - i - 1));
        c->count--;
        return;
    }
}

static const Nbt *saved_block_ids(const Nbt *root) {
    const Nbt *fml = root ? nbt_get(root, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    const Nbt *blocks = regs ? nbt_get(regs, "minecraft:blocks") : NULL;
    const Nbt *ids = blocks ? nbt_get(blocks, "ids") : NULL;
    return ids && ids->type == TAG_LIST ? ids : NULL;
}

void world_block_ids_free(World *w) {
    if (w && w->reg_ids && g_world_regids_hooks) { g_world_regids_hooks->free(w->reg_ids); w->reg_ids = NULL; }
    if (!w || !w->block_ids) return;
    for (int i = 0; i < 4096; i++) free(w->block_ids->name[i]);
    free(w->block_ids);
    w->block_ids = NULL;
}

/* ------------------------------------------------------------------ the other registries' numbering
 * FML/Registries' potions, enchantments, biomes, sound events, potion types and villager professions: mods_reg.c
 * keeps the world's numbers and translates the chunks and players that hold them, beside the block map here */
const WorldRegidsHooks *g_world_regids_hooks;

void world_regids_player_translate(World *w, Nbt *player, int to_world) {
    if (w && w->reg_ids && g_world_regids_hooks) g_world_regids_hooks->player(w->reg_ids, player, to_world);
}

/* [fgmisc] ------------------------------------------------ FML's missing mappings (GameData.injectSnapshot)
 * What a world's saved registries (level.dat FML/Registries) name that the game does not have now. A registry FML
 * does not know at all - a mod's own, its mod gone - is one; FML asks before such a world opens ("Forge Mod Loader
 * detected missing/unknown registrie(s)"), and once it is accepted the registry is not saved again. A block or an item
 * the registry no longer has is an entry; the mods are asked about each (RegistryEvent.MissingMappings, which the
 * Forge layer posts through g_mods_missing_hook): REMAP gives the old name's id to another entry (the world's numbers
 * of that block are then the new block's, a stack of the old item is the new item, and the alias is saved, as FML
 * saves it), IGNORE, WARN and FAIL keep it missing without asking, and what nobody answered (DEFAULT) is what FML
 * asks about ("detected missing registry entries", with a backup of the world). A missing block keeps its id,
 * saved in the registry's "dummied" list as FML marks it, so the world is not asked about it again; a missing item is
 * dropped, as FML drops it (stacks of it are empty). */
void (*g_mods_missing_hook)(WorldMissing *m);

/* the registries FML saves, and those the Forge layer has besides (world_registry_known) */
#define KNOWN_REGS_MAX 64
static char g_known_regs[KNOWN_REGS_MAX][96] = {
    "minecraft:blocks", "minecraft:items", "minecraft:potions", "minecraft:biomes", "minecraft:soundevents",
    "minecraft:potiontypes", "minecraft:enchantments", "minecraft:villagerprofessions", "minecraft:entities",
    "minecraft:recipes", "minecraft:dataserializers",
};
static int g_known_reg_count = 11;

void world_registry_known(const char *name) {
    if (!name || !name[0]) return;
    for (int i = 0; i < g_known_reg_count; i++) if (!strcmp(g_known_regs[i], name)) return;
    if (g_known_reg_count < KNOWN_REGS_MAX) snprintf(g_known_regs[g_known_reg_count++], sizeof g_known_regs[0], "%s", name);
}

int (*g_world_registry_hook)(const char *name);
int (*g_world_registry_entry_hook)(const char *registry, const char *name);
static int registry_known(const char *name) {
    for (int i = 0; i < g_known_reg_count; i++) if (!strcmp(g_known_regs[i], name)) return 1;
    return g_world_registry_hook && g_world_registry_hook(name);
}

/* what the world that opens next answers (world_missing_apply): its folder (for the log), the remaps (old name -> new name, blocks and
 * items) and the unknown registries the player let go */
#define REMAPS_MAX 256
static char g_missing_dir[1024];
static struct { char registry[48], from[160], to[160]; } g_remaps[REMAPS_MAX];
static int g_remap_count;
/* r4: the entries of the registries past blocks and items that were let go (FML's processMissing loads nothing for an
 * entry it was not told to remap: its number is free in the registry from then on) */
#define DROPS_MAX 512
static struct { char registry[48], name[160]; } g_drops[DROPS_MAX];
static int g_drop_count;
static char g_dropped_regs[16][96];
static int g_dropped_reg_count;

static void full_name(const char *k, char *out, size_t n) {
    if (strchr(k, ':')) snprintf(out, n, "%s", k); else snprintf(out, n, "minecraft:%s", k);
}

static int list_has_string(const Nbt *l, const char *s) {
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++)
        if (l->children[i]->type == TAG_STRING && l->children[i]->str && !strcmp(l->children[i]->str, s)) return 1;
    return 0;
}

static void missing_add(WorldMissing *m, const char *registry, const char *name, int id) {
    if (m->count == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 16;
        m->e = xrealloc(m->e, sizeof m->e[0] * (size_t)m->cap);
    }
    WorldMissingEntry *e = &m->e[m->count++];
    memset(e, 0, sizeof *e);
    snprintf(e->registry, sizeof e->registry, "%s", registry);
    snprintf(e->name, sizeof e->name, "%s", name);
    e->id = id;
    e->action = MISSING_DEFAULT;
}

/* r4: whether a registry past blocks and items has the entry now: the engine's own registries (mods_reg.c) or the
 * Forge layer's (a Forge mod's entry, or a registry of a mod's own) */
static int registry_has_entry(const char *registry, const char *name) {
    int r = g_world_regids_hooks && g_world_regids_hooks->has ? g_world_regids_hooks->has(registry, name) : -1;
    if (r > 0) return 1;
    if (g_world_registry_entry_hook && g_world_registry_entry_hook(registry, name) > 0) return 1;
    return 0;
}

/* ResourceLocation.compareTo: the namespace, then the path (ForgeRegistry.Snapshot keeps its ids in a TreeMap) */
static int rl_compare(const char *a, const char *b) {
    const char *ca = strchr(a, ':'), *cb = strchr(b, ':');
    size_t na = ca ? (size_t)(ca - a) : 0, nb = cb ? (size_t)(cb - b) : 0;
    int c = strncmp(a, b, na < nb ? na : nb);
    if (c == 0 && na != nb) c = na < nb ? -1 : 1;
    if (c) return c;
    return strcmp(ca ? ca + 1 : a, cb ? cb + 1 : b);
}

static int missing_entry_cmp(const void *x, const void *y) {
    const WorldMissingEntry *a = x, *b = y;
    return rl_compare(a->name, b->name);
}

/* ResourceLocation.hashCode: 31 * namespace.hashCode() + path.hashCode() */
static int32_t rl_hash(const char *name) {
    char ns[96];
    const char *c = strchr(name, ':');
    snprintf(ns, sizeof ns, "%.*s", c ? (int)(c - name) : 9, c ? name : "minecraft");
    return (int32_t)(31u * (uint32_t)java_string_hash(ns) + (uint32_t)java_string_hash(c ? c + 1 : name));
}

/* GameData.injectSnapshot's order. FMLContainer.readData puts level.dat's FML/Registries into a HashMap<ResourceLocation,
 * Snapshot> in the order the NBTTagCompound (a HashMap<String, NBTBase>) gives its keys, and every walk after that -
 * the unknown registries, each registry's MissingMappings, the "Missing <registry>:" groups of the question - is that
 * map's order; within a registry the entries are in the snapshot's TreeMap order. */
static int registries_in_fml_order(const Nbt *regs, int *order) {
    int n = regs && regs->type == TAG_COMPOUND ? regs->count : 0;
    if (n <= 0) return 0;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
    int *keys = xmalloc(sizeof(int) * (size_t)n);
    for (int i = 0; i < n; i++) h[i] = java_string_hash(regs->children[i]->name ? regs->children[i]->name : "");
    java_hashmap_order(h, n, keys);                          /* the compound's key set */
    for (int i = 0; i < n; i++) {
        const char *k = regs->children[keys[i]]->name ? regs->children[keys[i]]->name : "";
        char full[160];
        if (strchr(k, ':')) snprintf(full, sizeof full, "%s", k); else snprintf(full, sizeof full, "minecraft:%s", k);
        h[i] = rl_hash(full);
    }
    int *perm = xmalloc(sizeof(int) * (size_t)n);
    java_hashmap_order(h, n, perm);                          /* the snapshot map */
    for (int i = 0; i < n; i++) order[i] = keys[perm[i]];
    free(perm);
    free(keys);
    free(h);
    return n;
}

int world_missing_read(const char *dir, WorldMissing *m) {
    WorldInfo info;
    memset(m, 0, sizeof *m);
    memset(&info, 0, sizeof info);
    if (!dir || !world_load_info(dir, &info)) return 0;
    const Nbt *fml = info.raw ? nbt_get(info.raw, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    int nregs = regs && regs->type == TAG_COMPOUND ? regs->count : 0;
    int *order = xmalloc(sizeof(int) * (size_t)(nregs + 1));
    nregs = registries_in_fml_order(regs, order);
    for (int o = 0; o < nregs; o++) {
        const char *rn = regs->children[order[o]]->name;
        if (!rn || registry_known(rn)) continue;
        m->unknown = xrealloc(m->unknown, sizeof m->unknown[0] * (size_t)(m->unknown_count + 1));
        snprintf(m->unknown[m->unknown_count++], sizeof m->unknown[0], "%s", rn);
    }
    char full[256];
    for (int o = 0; o < nregs; o++) {
        const Nbt *reg = regs->children[order[o]];
        const char *rn = reg->name;
        if (!rn || !registry_known(rn) || reg->type != TAG_COMPOUND) continue;
        /* the registries FML does not save (RegistryBuilder.disableSaving) have nothing to be missing */
        if (!strcmp(rn, "minecraft:recipes") || !strcmp(rn, "minecraft:dataserializers")) continue;
        const Nbt *ids = nbt_get(reg, "ids"), *dummied = nbt_get(reg, "dummied");
        int first = m->count;
        for (int i = 0; ids && ids->type == TAG_LIST && i < ids->count; i++) {
            const char *k = nbt_string(ids->children[i], "K", NULL);
            if (!k || !k[0]) continue;
            full_name(k, full, sizeof full);
            int id = (int)nbt_int(ids->children[i], "V", -1);
            if (!strcmp(rn, "minecraft:blocks")) {
                /* a name the registry does not have now, and FML did not mark a dummy when the world was last saved */
                const Block *b = block_by_name(full);
                if (b && b->id >= 0 && b->id < 4096 && BLOCKS[b->id] == b) continue;
                if (list_has_string(dummied, full) || list_has_string(dummied, k)) continue;
            } else if (!strcmp(rn, "minecraft:items")) {
                if (item_by_name(full)) continue;      /* by name, as every stack is saved */
            } else {
                /* r4: every other registry FML saves - potions, biomes, enchantments, sound events, potion types,
                 * villager professions, entities, and the mods' own - by name; vanilla's own entries never go */
                if (!strncmp(full, "minecraft:", 10) || registry_has_entry(rn, full)) continue;
            }
            missing_add(m, rn, full, id);
        }
        if (m->count - first > 1) qsort(m->e + first, (size_t)(m->count - first), sizeof m->e[0], missing_entry_cmp);
    }
    free(order);
    nbt_free(info.raw);
    return m->count + m->unknown_count;
}

void world_missing_free(WorldMissing *m) {
    if (!m) return;
    free(m->e);
    free(m->unknown);
    memset(m, 0, sizeof *m);
}

int world_missing_defaulted(const WorldMissing *m) {
    int n = 0;
    for (int i = 0; m && i < m->count; i++) if (m->e[i].action == MISSING_DEFAULT) n++;
    return n;
}

void world_missing_apply(const char *dir, const WorldMissing *m) {
    snprintf(g_missing_dir, sizeof g_missing_dir, "%s", dir ? dir : "");
    g_remap_count = 0;
    g_drop_count = 0;
    g_dropped_reg_count = 0;
    for (int i = 0; m && i < m->unknown_count && g_dropped_reg_count < 16; i++)
        snprintf(g_dropped_regs[g_dropped_reg_count++], sizeof g_dropped_regs[0], "%s", m->unknown[i]);
    for (int i = 0; m && i < m->count; i++) {
        const WorldMissingEntry *e = &m->e[i];
        switch (e->action) {
        case MISSING_REMAP:
            if (g_remap_count >= REMAPS_MAX || !e->target[0]) break;
            log_info("  Remapping %s -> %s.", e->name, e->target);
            snprintf(g_remaps[g_remap_count].registry, sizeof g_remaps[0].registry, "%s", e->registry);
            snprintf(g_remaps[g_remap_count].from, sizeof g_remaps[0].from, "%s", e->name);
            snprintf(g_remaps[g_remap_count].to, sizeof g_remaps[0].to, "%s", e->target);
            g_remap_count++;
            if (!strcmp(e->registry, "minecraft:items")) item_alias_add(e->name, e->target);
            break;
        case MISSING_WARN: log_warn("  %s may cause world breakage!", e->name); break;
        case MISSING_DEFAULT: log_warn("Unidentified mapping from registry %s: %s: %d", e->registry, e->name, e->id); break;
        default: break;
        }
        /* r4: a registry past blocks (whose missing entries are dummied) and items (whose stacks are emptied): the
         * entry is let go unless it was remapped */
        if (e->action != MISSING_REMAP && strcmp(e->registry, "minecraft:blocks") && strcmp(e->registry, "minecraft:items") &&
            g_drop_count < DROPS_MAX) {
            snprintf(g_drops[g_drop_count].registry, sizeof g_drops[0].registry, "%s", e->registry);
            snprintf(g_drops[g_drop_count].name, sizeof g_drops[0].name, "%s", e->name);
            g_drop_count++;
        }
    }
}

/* the world world_missing_apply answered for, whatever slashes end its folder's name */
static int missing_dir_is(const char *dir) {
    size_t a = strlen(g_missing_dir), b = dir ? strlen(dir) : 0;
    while (a && (g_missing_dir[a - 1] == '/' || g_missing_dir[a - 1] == '\\')) a--;
    while (b && (dir[b - 1] == '/' || dir[b - 1] == '\\')) b--;
    return a && a == b && !strncmp(g_missing_dir, dir, a);
}

const char *world_missing_remap(const char *dir, const char *registry, const char *name) {
    if (!missing_dir_is(dir)) return NULL;
    for (int i = 0; i < g_remap_count; i++)
        if (!strcmp(g_remaps[i].registry, registry) && !strcmp(g_remaps[i].from, name)) return g_remaps[i].to;
    return NULL;
}

int world_missing_dropped(const char *dir, const char *registry, const char *name) {
    if (!missing_dir_is(dir)) return 0;
    for (int i = 0; i < g_drop_count; i++)
        if (!strcmp(g_drops[i].registry, registry) && !strcmp(g_drops[i].name, name)) return 1;
    return 0;
}

/* r4: TemplateManager's templates hold what tile entities and entities hold - enchantment and potion numbers - and
 * those are the world's numbers, as FML's injected registries make every number the world's: a template read (the
 * save's structures/ or a jar's) comes to the engine's numbers, one written goes back to the world's */
void world_regids_template_translate(World *w, Nbt *root, int to_world) {
    if (w && w->reg_ids && g_world_regids_hooks && root) g_world_regids_hooks->player(w->reg_ids, root, to_world);
}

/* the block a missing name was remapped to for the world being opened, or NULL */
static const Block *remapped_block(const char *name) {
    for (int i = 0; i < g_remap_count; i++) {
        if (strcmp(g_remaps[i].registry, "minecraft:blocks") || strcmp(g_remaps[i].from, name)) continue;
        const Block *b = block_by_name(g_remaps[i].to);
        return b && b->id >= 0 && b->id < 4096 && BLOCKS[b->id] == b ? b : NULL;
    }
    return NULL;
}

static int registry_dropped(const char *name) {
    for (int i = 0; i < g_dropped_reg_count; i++) if (!strcmp(g_dropped_regs[i], name)) return 1;
    return 0;
}

/* the world's map against the blocks registered now: world_open / world_create_with, after level.dat is read. 0
 * when the world's numbers cannot hold every block registered now - 4096 ids, less those the world keeps for blocks
 * that are missing - which FML's registry refuses too ("Invalid id ... - maximum id range exceeded"): the world is
 * not opened then, rather than have two blocks share a number in its files. */
static int block_ids_build(World *w) {
    BlockIdMap *m = xcalloc(1, sizeof *m);
    const Nbt *ids = saved_block_ids(w->info.raw);
    uint8_t mapped[4096];           /* engine ids the world already has a number for */
    char full[256];
    int moved = 0, missing = 0;
    memset(mapped, 0, sizeof mapped);
    for (int i = 0; i < 4096; i++) { m->to_engine[i] = ids ? (uint16_t)(i < 256 ? i : 0) : (uint16_t)i; m->to_world[i] = (uint16_t)i; }
    /* vanilla's own blocks keep their ids whatever the map says, as FML never moves them */
    for (int v = 0; ids && v < 256; v++) {
        if (!BLOCKS[v] || strchr(BLOCKS[v]->name, ':')) continue;
        block_full_name(BLOCKS[v], full, sizeof full);
        m->name[v] = xstrdup(full);
        mapped[v] = 1;
    }
    for (int i = 0; ids && i < ids->count; i++) {
        const Nbt *e = ids->children[i];
        const char *k = nbt_string(e, "K", NULL);
        int v = (int)nbt_int(e, "V", -1);
        if (!k || !k[0] || v < 0 || v >= 4096 || m->name[v]) continue;
        if (strchr(k, ':')) snprintf(full, sizeof full, "%s", k); else snprintf(full, sizeof full, "minecraft:%s", k);
        const Block *b = block_by_name(full);
        if (!(b && b->id >= 0 && b->id < 4096 && BLOCKS[b->id] == b)) {
            /* [fgmisc] RegistryEvent.MissingMappings' REMAP: the old id is the new block's, saved under its name */
            const Block *r = remapped_block(full);
            if (r && !mapped[r->id]) { b = r; block_full_name(r, full, sizeof full); }
        }
        m->name[v] = xstrdup(full);
        if (b && b->id >= 0 && b->id < 4096 && BLOCKS[b->id] == b && !mapped[b->id]) {
            m->to_engine[v] = (uint16_t)b->id;
            m->to_world[b->id] = (uint16_t)v;
            mapped[b->id] = 1;
            if (b->id != v) moved++;
        } else {
            m->to_engine[v] = 0;
            missing++;
            log_warn("%s: the world has block %s (id %d), which is not registered now: it loads as air, and its id "
                     "stays reserved for when the mod is back", w->dir, full, v);
        }
    }
    /* the engine's blocks the world has no number for yet: a new world, or a mod added since it was saved */
    int next = 256, no_room = 0;
    for (int e = 0; e < 4096; e++) {
        if (!BLOCKS[e] || (ids && mapped[e])) continue;
        int v = e;
        if (m->name[v]) {
            while (next < 4096 && m->name[next]) next++;
            if (next >= 4096) {
                log_warn("%s: no free block id left in this world for %s: its 4096 ids are taken by the blocks registered "
                         "now and those it keeps for blocks that are missing", w->dir, BLOCKS[e]->name);
                no_room++;
                continue;
            }
            v = next;
            moved++;
        }
        block_full_name(BLOCKS[e], full, sizeof full);
        m->name[v] = xstrdup(full);
        m->to_engine[v] = (uint16_t)e;
        m->to_world[e] = (uint16_t)v;
    }
    m->identity = !moved && !missing;
    if (!m->identity)
        log_info("%s: %d block id(s) of this world differ from the game's and are translated as chunks load and save"
                 "%s", w->dir, moved + missing, missing ? " (some blocks are missing: see above)" : "");
    world_block_ids_free(w);
    w->block_ids = m;
    if (g_world_regids_hooks) w->reg_ids = g_world_regids_hooks->build(w->info.raw, w->dir);
    if (no_room) {
        log_warn("%s: %d block(s) have no id in this world, so it is not opened (Forge would refuse the registry too)", w->dir, no_room);
        return 0;
    }
    return 1;
}

/* the map into level.dat, as FMLContainer.getDataForWriting writes it: ModList, and Registries with this world's
 * minecraft:blocks (any other registry a Forge save put there is kept as it was) */
static int cmp_name_entry(const void *a, const void *b) {
    return strcmp(nbt_string(*(Nbt *const *)a, "K", ""), nbt_string(*(Nbt *const *)b, "K", ""));
}

/* [fgmisc] a registry's aliases list: the old {K: from, V: to} entries, then this session's remaps of that registry */
static void write_aliases(Nbt *al, const Nbt *old, const char *registry) {
    for (int i = 0; old && old->type == TAG_LIST && i < old->count; i++) {
        const char *k = nbt_string(old->children[i], "K", NULL), *v = nbt_string(old->children[i], "V", NULL);
        if (!k || !v) continue;
        Nbt *e = nbt_add(al, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", k);
        nbt_set_string(e, "V", v);
    }
    for (int i = 0; i < g_remap_count; i++) {
        if (strcmp(g_remaps[i].registry, registry)) continue;
        int dup = 0;
        for (int j = 0; j < al->count && !dup; j++) dup = !strcmp(nbt_string(al->children[j], "K", ""), g_remaps[i].from);
        if (dup) continue;
        Nbt *e = nbt_add(al, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", g_remaps[i].from);
        nbt_set_string(e, "V", g_remaps[i].to);
    }
}

void (*g_world_fml_write_hook)(Nbt *root);   /* [luaevents] world.h */

static void block_ids_write(World *w, Nbt *root) {
    const BlockIdMap *m = w->block_ids;
    if (root && g_world_fml_write_hook) g_world_fml_write_hook(root);
    if (!m || !root) return;
    Nbt *fml = nbt_get(root, "FML");
    if (!fml || fml->type != TAG_COMPOUND) { nbt_drop(root, "FML"); fml = nbt_add(root, nbt_new(TAG_COMPOUND, "FML")); }
    nbt_drop(fml, "ModList");
    Nbt *mods = nbt_add(fml, nbt_new(TAG_LIST, "ModList"));
    mods->list_type = TAG_COMPOUND;
    Nbt *mc = nbt_add(mods, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_string(mc, "ModId", "minecraft");
    nbt_set_string(mc, "ModVersion", "1.12.2");
    for (int i = 0; i < MOD_LIST_HOOKS; i++) if (g_mod_list_hooks[i]) g_mod_list_hooks[i](mods);
    Nbt *regs = nbt_get(fml, "Registries");
    if (!regs || regs->type != TAG_COMPOUND) { nbt_drop(fml, "Registries"); regs = nbt_add(fml, nbt_new(TAG_COMPOUND, "Registries")); }
    /* [fgmisc] a registry nobody has now, which the player let go of as the world opened, is not saved again */
    for (int i = regs->count - 1; i >= 0; i--)
        if (regs->children[i]->name && registry_dropped(regs->children[i]->name)) nbt_drop(regs, regs->children[i]->name);
    Nbt *old_aliases[2] = {NULL, NULL};   /* the aliases the world had, kept */
    for (int r = 0; r < 2; r++) {
        Nbt *reg = nbt_get(regs, r ? "minecraft:items" : "minecraft:blocks");
        Nbt *al = reg ? nbt_get(reg, "aliases") : NULL;
        if (al && al->type == TAG_LIST) {
            size_t n = 0;
            uint8_t *d = nbt_serialize(al, &n);
            old_aliases[r] = d ? nbt_parse(d, n) : NULL;
            free(d);
        }
    }
    nbt_drop(regs, "minecraft:blocks");
    Nbt *blocks = nbt_add(regs, nbt_new(TAG_COMPOUND, "minecraft:blocks"));
    Nbt *list = nbt_add(blocks, nbt_new(TAG_LIST, "ids"));
    list->list_type = TAG_COMPOUND;
    for (int v = 0; v < 4096; v++) {
        if (!m->name[v]) continue;
        Nbt *e = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", m->name[v]);
        nbt_set_int(e, TAG_INT, "V", v);
    }
    if (list->count > 1) qsort(list->children, (size_t)list->count, sizeof list->children[0], cmp_name_entry);
    /* [fgmisc] aliases: the world's own and this session's remaps (ForgeRegistry.addAlias); dummied: the blocks it has
     * that are missing now (GameData.injectSnapshot's markDummy), which FML does not ask about again */
    Nbt *al = nbt_add(blocks, nbt_new(TAG_LIST, "aliases"));
    al->list_type = TAG_COMPOUND;
    write_aliases(al, old_aliases[0], "minecraft:blocks");
    Nbt *ov = nbt_add(blocks, nbt_new(TAG_LIST, "overrides"));
    ov->list_type = TAG_COMPOUND;
    Nbt *dm = nbt_add(blocks, nbt_new(TAG_LIST, "dummied"));
    dm->list_type = TAG_STRING;
    for (int v = 1; v < 4096; v++) {
        if (!m->name[v] || m->to_engine[v]) continue;
        Nbt *s = nbt_new(TAG_STRING, NULL);
        s->str = xstrdup(m->name[v]);
        nbt_add(dm, s);
    }
    Nbt *blocked = nbt_add(blocks, nbt_new(TAG_INT_ARRAY, "blocked"));
    blocked->count = 0;
    blocked->ints = NULL;
    if (w->reg_ids && g_world_regids_hooks) g_world_regids_hooks->write(w->reg_ids, regs);
    /* [fgmisc] minecraft:items as FML saves it: every item by name with the id the game gives it (stacks are saved by
     * name, so the numbers are FML's bookkeeping), and the aliases */
    nbt_drop(regs, "minecraft:items");
    Nbt *items = nbt_add(regs, nbt_new(TAG_COMPOUND, "minecraft:items"));
    Nbt *il = nbt_add(items, nbt_new(TAG_LIST, "ids"));
    il->list_type = TAG_COMPOUND;
    char full[256];
    for (int id = 0; id < ITEM_ID_LIMIT; id++) {
        const Item *it = item_by_id(id);
        if (!it || !it->name || it->id != id) continue;
        full_name(it->name, full, sizeof full);
        Nbt *e = nbt_add(il, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", full);
        nbt_set_int(e, TAG_INT, "V", id);
    }
    if (il->count > 1) qsort(il->children, (size_t)il->count, sizeof il->children[0], cmp_name_entry);
    Nbt *ial = nbt_add(items, nbt_new(TAG_LIST, "aliases"));
    ial->list_type = TAG_COMPOUND;
    write_aliases(ial, old_aliases[1], "minecraft:items");
    Nbt *iov = nbt_add(items, nbt_new(TAG_LIST, "overrides"));
    iov->list_type = TAG_COMPOUND;
    Nbt *idm = nbt_add(items, nbt_new(TAG_LIST, "dummied"));
    idm->list_type = TAG_STRING;
    Nbt *ib = nbt_add(items, nbt_new(TAG_INT_ARRAY, "blocked"));
    ib->count = 0;
    ib->ints = NULL;
    nbt_free(old_aliases[0]);
    nbt_free(old_aliases[1]);
}

/* one chunk's numbers through a table: the sections (Blocks, Add, Data), a moving piston's block and an enderman's
 * carried block - the only places a chunk stores a block by number rather than by name */
static int nib(const uint8_t *a, int i) { return (a[i >> 1] >> ((i & 1) << 2)) & 15; }
static void set_nib(uint8_t *a, int i, int v) {
    int sh = (i & 1) << 2;
    a[i >> 1] = (uint8_t)((a[i >> 1] & ~(15 << sh)) | ((v & 15) << sh));
}

static void remap_entities(Nbt *list, const uint16_t *t) {
    for (int i = 0; list && list->type == TAG_LIST && i < list->count; i++) {
        Nbt *e = list->children[i];
        const char *id = nbt_string(e, "id", "");
        if (!strcmp(id, "minecraft:enderman") || !strcmp(id, "Enderman")) {
            Nbt *c = nbt_get(e, "carried");
            if (c && (c->type == TAG_SHORT || c->type == TAG_INT) && c->v.i > 0 && c->v.i < 4096) c->v.i = t[c->v.i];
        }
        remap_entities(nbt_get(e, "Passengers"), t);
    }
}

static void remap_chunk(Nbt *root, const uint16_t *t) {
    Nbt *lvl = nbt_get(root, "Level");
    if (!lvl) return;
    Nbt *secs = nbt_get(lvl, "Sections");
    for (int i = 0; secs && secs->type == TAG_LIST && i < secs->count; i++) {
        Nbt *s = secs->children[i];
        Nbt *blocks = nbt_get(s, "Blocks"), *data = nbt_get(s, "Data"), *add = nbt_get(s, "Add");
        if (!blocks || blocks->type != TAG_BYTE_ARRAY || blocks->count != 4096) continue;
        int have_data = data && data->type == TAG_BYTE_ARRAY && data->count == 2048;
        int have_add = add && add->type == TAG_BYTE_ARRAY && add->count == 2048;
        uint8_t hi[2048];
        int any_hi = 0, changed = 0;
        memset(hi, 0, sizeof hi);
        for (int k = 0; k < 4096; k++) {
            int id = blocks->bytes[k] | (have_add ? nib(add->bytes, k) << 8 : 0);
            int to = t[id];
            if (to != id) {
                changed = 1;
                if (!to && have_data) set_nib(data->bytes, k, 0);   /* a block that is gone: plain air */
            }
            blocks->bytes[k] = (uint8_t)(to & 0xFF);
            if (to >> 8) { set_nib(hi, k, to >> 8); any_hi = 1; }
        }
        if (!changed) continue;
        if (any_hi) {
            if (!have_add) { add = nbt_add(s, nbt_new(TAG_BYTE_ARRAY, "Add")); add->bytes = xmalloc(2048); add->count = 2048; }
            memcpy(add->bytes, hi, 2048);
        } else if (add) {
            nbt_drop(s, "Add");
        }
    }
    Nbt *tes = nbt_get(lvl, "TileEntities");
    for (int i = 0; tes && tes->type == TAG_LIST && i < tes->count; i++) {
        Nbt *te = tes->children[i];
        const char *id = nbt_string(te, "id", "");
        if (strcmp(id, "minecraft:piston") && strcmp(id, "Piston")) continue;
        Nbt *b = nbt_get(te, "blockId");
        if (b && b->v.i > 0 && b->v.i < 4096) b->v.i = t[b->v.i];
    }
    remap_entities(nbt_get(lvl, "Entities"), t);
}

void world_block_ids_to_engine(World *w, Nbt *chunk) {
    if (w->block_ids && !w->block_ids->identity) remap_chunk(chunk, w->block_ids->to_engine);
}

void world_block_ids_to_world(World *w, Nbt *chunk) {
    if (w->block_ids && !w->block_ids->identity) remap_chunk(chunk, w->block_ids->to_world);
}

int world_block_id_to_world(const World *w, int engine_id) {
    return w->block_ids && engine_id >= 0 && engine_id < 4096 ? w->block_ids->to_world[engine_id] : engine_id;
}

static void info_to_nbt(World *w) {
    WorldInfo *in = &w->info;
    if (!in->raw) {
        in->raw = nbt_new(TAG_COMPOUND, "");
        nbt_add(in->raw, nbt_new(TAG_COMPOUND, "Data"));
    }
    Nbt *d = nbt_get(in->raw, "Data");
    nbt_set_string(d, "LevelName", in->level_name);
    nbt_set_int(d, TAG_LONG, "RandomSeed", in->seed);
    nbt_set_int(d, TAG_LONG, "Time", in->total_time);
    nbt_set_int(d, TAG_LONG, "DayTime", in->world_time);
    nbt_set_int(d, TAG_INT, "SpawnX", in->spawn_x);
    nbt_set_int(d, TAG_INT, "SpawnY", in->spawn_y);
    nbt_set_int(d, TAG_INT, "SpawnZ", in->spawn_z);
    nbt_set_int(d, TAG_INT, "GameType", in->game_type);
    nbt_set_int(d, TAG_BYTE, "hardcore", in->hardcore);
    nbt_set_int(d, TAG_BYTE, "allowCommands", in->allow_commands);
    nbt_set_int(d, TAG_BYTE, "MapFeatures", in->map_features);
    nbt_set_int(d, TAG_BYTE, "Difficulty", in->difficulty);
    nbt_set_int(d, TAG_BYTE, "DifficultyLocked", in->difficulty_locked);
    nbt_set_int(d, TAG_BYTE, "initialized", 1);
    nbt_set_string(d, "generatorName", in->generator_name);
    nbt_set_string(d, "generatorOptions", in->generator_options);
    nbt_set_int(d, TAG_INT, "generatorVersion", strcmp(in->generator_name, "default") ? 0 : 1);   /* WorldType.getVersion */
    nbt_set_int(d, TAG_BYTE, "raining", in->raining);
    nbt_set_int(d, TAG_INT, "rainTime", in->rain_time);
    nbt_set_int(d, TAG_BYTE, "thundering", in->thundering);
    nbt_set_int(d, TAG_INT, "thunderTime", in->thunder_time);
    nbt_set_int(d, TAG_INT, "clearWeatherTime", in->clear_weather_time);
    /* WorldServer.saveLevel copies the border into WorldInfo (the size as getDiameter() has it now, the time left
     * of a resize as BorderSizeLerpTime) and WorldInfo writes the two warning ints as doubles */
    WorldBorder *wb = world_border(w);
    nbt_set_double(d, TAG_DOUBLE, "BorderCenterX", wb_center_x(wb));
    nbt_set_double(d, TAG_DOUBLE, "BorderCenterZ", wb_center_z(wb));
    nbt_set_double(d, TAG_DOUBLE, "BorderSize", wb_diameter(wb));
    nbt_set_int(d, TAG_LONG, "BorderSizeLerpTime", wb_time_until_target(wb));
    nbt_set_double(d, TAG_DOUBLE, "BorderSafeZone", wb->damage_buffer);
    nbt_set_double(d, TAG_DOUBLE, "BorderDamagePerBlock", wb->damage_amount);
    nbt_set_double(d, TAG_DOUBLE, "BorderSizeLerpTarget", wb_target_size(wb));
    nbt_set_double(d, TAG_DOUBLE, "BorderWarningBlocks", (double)wb->warning_distance);
    nbt_set_double(d, TAG_DOUBLE, "BorderWarningTime", (double)wb->warning_time);
    nbt_set_int(d, TAG_INT, "version", 19133);
    nbt_set_int(d, TAG_INT, "DataVersion", 1343);
    datafix_write_versions(d);   /* Forge's WorldInfo.updateTagCompound: the mods' data versions (datafix.h) */
    nbt_set_int(d, TAG_LONG, "LastPlayed", (int64_t)time(NULL) * 1000);
    Nbt *ver = nbt_new(TAG_COMPOUND, "Version");
    nbt_set_int(ver, TAG_INT, "Id", 1343);
    nbt_set_string(ver, "Name", "1.12.2");
    nbt_set_int(ver, TAG_BYTE, "Snapshot", 0);
    nbt_add(d, ver);
    in->player = nbt_get(d, "Player");
    in->game_rules = ensure_game_rules(d);
    /* every level.dat vanilla writes has SizeOnDisk (WorldInfo.sizeOnDisk, which nothing in 1.12.2 updates) and
     * DimensionData */
    if (!nbt_get(d, "SizeOnDisk")) nbt_set_int(d, TAG_LONG, "SizeOnDisk", 0);
    if (!nbt_get(d, "DimensionData")) nbt_add(d, nbt_new(TAG_COMPOUND, "DimensionData"));
    block_ids_write(w, in->raw);
}

/* The file side of SaveHandler.saveWorldInfoWithPlayer, run on the chunk writer thread (vanilla writes level.dat
 * on the server thread, never the render thread): compress, write level.dat_new, check it, rotate. */
typedef struct { char dir[1024]; uint8_t *raw; size_t len; } LevelDatJob;

static void level_dat_write(void *arg) {
    LevelDatJob *j = arg;
    char cur[1100], old[1100], tmp[1100];
    snprintf(cur, sizeof cur, "%s/level.dat", j->dir);
    snprintf(old, sizeof old, "%s/level.dat_old", j->dir);
    snprintf(tmp, sizeof tmp, "%s/level.dat_new", j->dir);
    size_t zn;
    uint8_t *z = gzip_compress(j->raw, j->len, &zn);
    int written = z && file_write(tmp, z, zn);
    free(z);
    free(j->raw);
    free(j);
    if (!written) { log_warn("could not write %s", tmp); return; }
    /* Read the new file back before it replaces anything: a bad write (full disk, a writer bug) must never
     * turn a good level.dat into an unreadable one. */
    Nbt *fresh = nbt_load_gzip(tmp);
    int fresh_ok = fresh && nbt_get(fresh, "Data");
    nbt_free(fresh);
    if (!fresh_ok) { log_warn("%s did not read back, keeping the previous level.dat", tmp); remove(tmp); return; }
    /* Only rotate the current level.dat into level.dat_old when it is valid, so a corrupt
     * level.dat never replaces a good backup (vanilla rotates unconditionally). */
    Nbt *check = nbt_load_gzip(cur);
    if (check && nbt_get(check, "Data")) {
        remove(old);
        rename(cur, old);
    } else {
        remove(cur);
    }
    nbt_free(check);
    rename(tmp, cur);
}

static void save_level_dat(World *w) {
    /* WorldServerMulti.saveLevel() is empty: the Nether and the End share the overworld's level.dat and must not
     * write over it (they share its directory, so they would). */
    if (!w->dir[0] || w->read_only || w->derived_from) return;
    info_to_nbt(w);
    LevelDatJob *j = xcalloc(1, sizeof *j);
    snprintf(j->dir, sizeof j->dir, "%s", w->dir);
    j->raw = nbt_serialize(w->info.raw, &j->len);
    if (!j->raw) { free(j); log_warn("could not serialise level.dat"); return; }
    region_submit_job(level_dat_write, j);
}

/* SaveHandler.saveWorldInfo for a WorldInfo read with world_load_info, without opening the world
 * (AnvilSaveConverter.convertMapFormat). info->raw stays owned by the caller. Returns 1 when level.dat exists. */
int world_save_info(const char *dir, WorldInfo *info) {
    World *w = xcalloc(1, sizeof *w);
    snprintf(w->dir, sizeof w->dir, "%s", dir);
    w->info = *info;
    save_level_dat(w);
    *info = w->info;
    free(w);
    /* save_level_dat queues the write on the chunk writer thread; vanilla's saveWorldInfo is synchronous, and the
     * caller (AnvilSaveConverter.convertMapFormat) reads level.dat straight after, so wait for it to land. */
    region_flush();
    char cur[1100];
    snprintf(cur, sizeof cur, "%s/level.dat", dir);
    return file_exists(cur);
}

/* ------------------------------------------------------------------ chunk cache */
#include "world_javamaps.inc"

static uint32_t chunk_hash(int cx, int cz) { return (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u; }

/* ChunkCache: the 3x3 columns a chunk mesh build is allowed to see, resolved by the game thread before the build is
 * handed to a batcher thread. A worker must never walk the chunk hash - chunk_insert rehashes it, freeing the bucket
 * array and rewriting every chunk's hash_next, which a concurrent reader would follow into freed memory. Vanilla has
 * the same boundary for the same reason: RenderChunk reads through a ChunkCache built from world.getChunk() calls on
 * the calling thread, and ChunkCache.getBlockState returns air for anything outside its array. */
typedef WorldChunkView ChunkView;
static SC_THREAD_LOCAL const ChunkView *tls_view;

/* SC_CHUNKCACHE=0 goes back to the lookup as it was before the lookup cache (a measuring arm; both find the same
 * chunk). Read once, when the first World is made. */
static int g_chunk_cache_on = 1;

static Chunk *chunk_find(World *w, int cx, int cz) {
    if (g_chunk_cache_on) {
        /* A view is only ever installed by a mesh build of the World the renderer draws (render_chunks.c), so any
         * other World skips the thread-local read. */
        if (w->rendered) {
            const ChunkView *v = tls_view;
            if (v) {
                int dx = cx - v->cx0, dz = cz - v->cz0;
                if (dx < 0 || dx > 2 || dz < 0 || dz > 2) return NULL;
                return v->c[dz * 3 + dx];
            }
        }
        /* Block and light access come in runs over a few neighbouring chunks (a populate's 2x2, a light flood's 3x3,
         * a mob's surroundings), so the chunks found last are kept by position: a hit is one compare, against the
         * hash walk's two or three cache lines per chunk it passes. Only the thread that owns this World gets here,
         * as for chunk_last below, and world_unload_chunk clears the slot of a chunk it takes out. */
        struct WorldChunkSlot *s = &w->chunk_slots[(cx & 7) | (cz & 7) << 3];
        if (s->c && s->cx == cx && s->cz == cz) return s->c;
        if (!w->chunk_hash_cap) return NULL;
        for (Chunk *c = w->chunk_hash[chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1)]; c; c = c->hash_next)
            if (c->cx == cx && c->cz == cz) { s->cx = cx; s->cz = cz; s->c = c; return c; }
        return NULL;
    }
    const ChunkView *v = tls_view;
    if (v) {
        int dx = cx - v->cx0, dz = cz - v->cz0;
        if (dx < 0 || dx > 2 || dz < 0 || dz > 2) return NULL;   /* outside the cache: air, as in vanilla */
        return v->c[dz * 3 + dx];
    }
    /* Light and block access come in runs on one chunk; the last hit short-cuts the hash walk. Only the thread that
     * owns this World gets here (a mesh worker always has its view, and the integrated server's own worlds are
     * touched by its thread alone - server.h), and world_unload_chunk clears it. */
    Chunk *last = w->chunk_last;
    if (last && last->cx == cx && last->cz == cz) return last;
    if (!w->chunk_hash_cap) return NULL;
    for (Chunk *c = w->chunk_hash[chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1)]; c; c = c->hash_next)
        if (c->cx == cx && c->cz == cz) { w->chunk_last = c; return c; }
    return NULL;
}

/* chunk_find's slot hit, inline, for the per-block paths below (world_get_state's, the area tests): for a World no
 * view is ever installed for it is exactly chunk_find's first step, and a miss (or a World the renderer draws, or
 * SC_FASTPATH=0, or SC_CHUNKCACHE=0, which fills no slot) takes the call */
static inline Chunk *chunk_find_fast(World *w, int cx, int cz) {
    if (g_block_fastpath && g_chunk_cache_on && !w->rendered) {
        const struct WorldChunkSlot *s = &w->chunk_slots[(cx & 7) | (cz & 7) << 3];
        if (s->c && s->cx == cx && s->cz == cz) return s->c;
    }
    return chunk_find(w, cx, cz);
}
/* world_get_chunk_if_loaded through chunk_find_fast (the same chunk, the same unloadQueued) */
static inline Chunk *chunk_loaded_fast(World *w, int cx, int cz) {
    Chunk *c = chunk_find_fast(w, cx, cz);
    if (c && c->unload_queued) c->unload_queued = 0;
    return c;
}

/* ChunkProviderServer.getLoadedChunk: a chunk asked for is no longer on its way out (chunk.unloadQueued = false).
 * World.getChunk (provideChunk -> loadChunk) comes through here, so every block and light read and write does;
 * WorldServer.isChunkLoaded (chunkExists: isBlockLoaded, isAreaLoaded) does not - world_is_chunk_loaded. Only a
 * server's chunk is ever queued, so a client's (and a mesh worker's view of one) is never written to. */
Chunk *world_get_chunk_if_loaded(World *w, int cx, int cz) {
    Chunk *c = chunk_find(w, cx, cz);
    if (c && c->unload_queued) c->unload_queued = 0;
    return c;
}

/* loadedChunks.get: the chunk, leaving unloadQueued as it is (ChunkProviderServer.tick's own look-up) */
static Chunk *chunk_peek(World *w, int cx, int cz) {
    if (!w->chunk_hash_cap) return NULL;
    for (Chunk *c = w->chunk_hash[chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1)]; c; c = c->hash_next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

/* ChunkPos.asLong */
static int64_t chunk_pos_long(int cx, int cz) { return (int64_t)(((uint64_t)(uint32_t)cz << 32) | (uint32_t)cx); }

void world_chunk_view_begin(void *view) { tls_view = view; }
void world_chunk_view_end(void) { tls_view = NULL; }
int world_chunk_view_active(void) { return tls_view != NULL; }

static uint64_t g_chunk_set_epochs;
static void chunk_set_changed(World *w) {
    w->chunk_set_epoch = sc_atomic_add_fetch(&g_chunk_set_epochs, 1, SC_ATOMIC_RELAXED);
}

static void chunk_insert(World *w, Chunk *c) {
    if ((w->chunk_count + 1) * 2 > w->chunk_hash_cap) {
        int ncap = w->chunk_hash_cap ? w->chunk_hash_cap * 2 : 1024;
        Chunk **nh = xcalloc((size_t)ncap, sizeof(Chunk *));
        for (int i = 0; i < w->chunk_hash_cap; i++) {
            Chunk *c2 = w->chunk_hash[i];
            while (c2) {
                Chunk *next = c2->hash_next;
                uint32_t k = chunk_hash(c2->cx, c2->cz) & (uint32_t)(ncap - 1);
                c2->hash_next = nh[k];
                nh[k] = c2;
                c2 = next;
            }
        }
        free(w->chunk_hash);
        w->chunk_hash = nh;
        w->chunk_hash_cap = ncap;
    }
    uint32_t k = chunk_hash(c->cx, c->cz) & (uint32_t)(w->chunk_hash_cap - 1);
    c->hash_next = w->chunk_hash[k];
    w->chunk_hash[k] = c;
    w->chunk_count++;
    chunk_set_changed(w);
    w->chunk_loads++;
    /* ChunkProviderServer.loadedChunks.put: the order queueUnloadAll and saveAllChunks will find it in */
    if (!w->is_remote) {
        if (!w->loaded_order) { w->loaded_order = xcalloc(1, sizeof(FuLongMap)); fu_init(w->loaded_order, 8192); }
        fu_put(w->loaded_order, chunk_pos_long(c->cx, c->cz));
    }
    /* one counter for every world, and with a server thread two threads insert chunks, so the increment is atomic
     * (the value only has to be unique; a single-threaded run gets the same sequence as before) */
    static volatile uint32_t next_load_id;
#if defined(__GNUC__) || defined(__clang__)
    c->load_id = (uint32_t)sc_sync_add_and_fetch(&next_load_id, 1);
    if (!c->load_id) c->load_id = (uint32_t)sc_sync_add_and_fetch(&next_load_id, 1);
#else
    c->load_id = ++next_load_id;
    if (!c->load_id) c->load_id = ++next_load_id;   /* 0 stands for "not loaded" in light_retry_key */
#endif
}

/* WorldServer.isChunkLoaded: ChunkProviderServer.chunkExists, which leaves unloadQueued alone */
int world_is_chunk_loaded(World *w, int cx, int cz) { return chunk_find_fast(w, cx, cz) != NULL; }
Chunk *world_chunk_peek(World *w, int cx, int cz) { return chunk_find(w, cx, cz); }

static void region_dir(World *w, char *out, size_t n) {
    if (w->dimension == 0) snprintf(out, n, "%s/region", w->dir);
    else snprintf(out, n, "%s/DIM%d/region", w->dir, w->dimension);
}

static void pool_sky_light_map(Chunk *c, int has_sky_light);

/* The server's PlayerChunkMap is about to ask for this chunk (gen_pool.c): a worker generates it, or reads it when
 * it is saved, in the meantime. */
void world_prefetch_chunk(World *w, int cx, int cz) {
    /* (the look-up leaves Chunk.unload_queued as it is: naming a chunk must not keep it from being unloaded) */
    if (!w->generator || chunk_find(w, cx, cz)) return;
    if (w->dir[0]) {
        char rd[1100];
        region_dir(w, rd, sizeof rd);
        if (region_chunk_exists(rd, cx, cz)) {
            gen_pool_read_fn = region_read_chunk;
            gen_pool_light_fn = pool_sky_light_map;
            gen_prefetch_read(w->generator, rd, cx, cz);
            return;
        }
    }
    gen_pool_light_fn = pool_sky_light_map;
    gen_pool_set_sky(w->generator, w->has_sky_light);
    gen_prefetch(w->generator, cx, cz);
}

static void chunk_free(Chunk *c) {
    for (int i = 0; i < CHUNK_SECTIONS; i++) free(c->sections[i]);
    free(c->light_retry_key);
    nbt_free(c->entities_nbt);
    nbt_free(c->tile_entities_nbt);
    free(c->te_index);   /* [simperf] tileentity.c's position index of it */
    nbt_free(c->tile_ticks_nbt);
    free(c);
}

void world_chunk_free(Chunk *c) { if (c) chunk_free(c); }

/* The chunk mesher builds on worker threads and reads the live chunks through a ChunkCache-style view, exactly as
 * vanilla's RenderChunk does - vanilla's ChunkCache holds Chunk references and the garbage collector keeps them
 * alive for as long as a worker is using them. Here that has to be explicit, and it covers more than the chunks a
 * build names: the mesher reaches neighbours through world_get_chunk_if_loaded, which walks the chunk hash's
 * buckets, so unlinking a chunk is only safe while its memory stays valid. Every unload therefore goes on a pending
 * list, and world_free_unreferenced_chunks is called at a point where the batcher is idle - no build queued and
 * none running - so no worker can be holding or traversing one. Only the game thread touches any of this. */
static Chunk **g_pending_free;
static int g_pending_free_count, g_pending_free_cap;

void world_chunk_render_ref(Chunk *c, int delta) { if (c) c->render_refs += delta; }

/* Parts of a live chunk that the game thread replaces while a build may be reading them: a full SPacketChunkData for
 * a chunk already loaded drops sections and the block entity list (net_client.c). They wait with the unloaded
 * chunks; a build reads them only while it runs, so the next idle moment frees them all. */
typedef struct { void *p; void (*free_fn)(void *); } Retired;
static Retired *g_retired;
static int g_retired_count, g_retired_cap;

void world_retire(World *w, void *p, void (*free_fn)(void *)) {
    if (!p) return;
    if (!w->rendered) { free_fn(p); return; }
    if (g_retired_count == g_retired_cap) {
        g_retired_cap = g_retired_cap ? g_retired_cap * 2 : 64;
        g_retired = xrealloc(g_retired, sizeof *g_retired * (size_t)g_retired_cap);
    }
    g_retired[g_retired_count].p = p;
    g_retired[g_retired_count++].free_fn = free_fn;
}

static void retired_free_all(void) {
    for (int i = 0; i < g_retired_count; i++) g_retired[i].free_fn(g_retired[i].p);
    g_retired_count = 0;
}

/* a retired section is about a sixteenth of a chunk */
int world_pending_free_count(void) { return g_pending_free_count + g_retired_count / 16; }

static void chunk_release(World *w, Chunk *c) {
    /* Only the World the chunk batcher is meshing (chunks_init) can have a worker looking at a chunk, and only the
     * thread that owns that World unloads from it. A World nobody is rendering - the integrated server's own, once
     * single player runs split (server.h) - frees its chunks outright, which is what keeps the server's unload path
     * off this list and therefore off the renderer's thread. */
    if (!w->rendered) { chunk_free(c); return; }
    if (g_pending_free_count == g_pending_free_cap) {
        g_pending_free_cap = g_pending_free_cap ? g_pending_free_cap * 2 : 64;
        g_pending_free = xrealloc(g_pending_free, sizeof(Chunk *) * (size_t)g_pending_free_cap);
    }
    g_pending_free[g_pending_free_count++] = c;
}

/* The caller guarantees no mesh build is queued or running. */
void world_free_unreferenced_chunks(void) {
    /* "Idle" only means no build is queued or running: finished builds still waiting in the batcher's done list
     * (collect_built stops on its time budget) hold render refs, and dropping them decrements render_refs. A chunk
     * they pin stays on the list until they are collected, or that decrement writes into freed memory. */
    int j = 0;
    for (int i = 0; i < g_pending_free_count; i++) {
        Chunk *c = g_pending_free[i];
        if (c->render_refs > 0) g_pending_free[j++] = c;
        else chunk_free(c);
    }
    g_pending_free_count = j;
    retired_free_all();   /* no build is running, and a queued one reads the chunk's current parts */
}

static void chunk_generate_height_map(World *w, Chunk *c);

/* SC_STREAMLOG's counters (world.h). Written only from the thread that owns the world - the server thread for a
 * split world - and read once a second by the frame loop, which is a benign race on four ints. */
static int g_stream_generated, g_stream_disk, g_stream_stub, g_stream_depth;
static double g_stream_gen_time, g_stream_disk_time, g_stream_pop_time, g_stream_load_time;

int world_stream_stub_count(void) { int n = g_stream_stub; g_stream_stub = 0; return n; }

void world_stream_phases(double *populate_seconds, double *load_seconds) {
    if (populate_seconds) *populate_seconds = g_stream_pop_time;
    if (load_seconds) *load_seconds = g_stream_load_time;
    g_stream_pop_time = g_stream_load_time = 0.0;
}

void world_stream_counters(int *generated, int *from_disk, double *gen_seconds, double *disk_seconds) {
    if (generated) *generated = g_stream_generated;
    if (from_disk) *from_disk = g_stream_disk;
    if (gen_seconds) *gen_seconds = g_stream_gen_time;
    if (disk_seconds) *disk_seconds = g_stream_disk_time;
    g_stream_generated = g_stream_disk = 0;
    g_stream_gen_time = g_stream_disk_time = 0.0;
}

/* mods.h (mods_models.c): the dynamic mod models of the world being drawn follow its changes */
void (*g_mods_models_touch_hook)(World *w, int x, int y, int z);
void (*g_mods_models_chunk_hook)(World *w, struct Chunk *c);

/* mods.h (mods_tiles.c): a chunk's mod tile entities come and go with it; the ticks of the mods' tiles */
void (*g_mods_tile_chunk_hook)(World *w, struct Chunk *c, int loaded);
void (*g_mods_tile_tick_hook)(World *w);
/* mods.h (mods.c): a server chunk is loaded and its neighbourhood populated (the Lua mods' ores it may now get) */
void (*g_mods_chunk_loaded_hook)(World *w, int cx, int cz);
/* Forge's ChunkEvent.Load (Chunk.onLoad, before the populate) and Unload (Chunk.onUnload, before the save), on both
 * sides; mods.c sets it (mods_event_chunk), NULL without mods */
void (*g_mods_chunk_event_hook)(World *w, int cx, int cz, int load);
/* Forge's ChunkDataEvent with the chunk's whole compound, which a handler reads (op 0: Load, ChunkIOProvider.syncCallback
 * - after the entities and tile entities are in, before ChunkEvent.Load) or adds to (op 1: Save, AnvilChunkLoader.
 * saveChunk - after writeChunkToNBT, before the compound is written, so what it added is in the file); op 2 (root
 * NULL) says the chunk is gone, so a view of it a front end keeps (a Forge Chunk, its capabilities) is dropped.
 * mods.c sets it (mods_chunk_data), NULL without mods: no compound is kept and nothing differs. */
void (*g_mods_chunk_data_hook)(World *w, int cx, int cz, Nbt *root, int op);

/* The chunks being generated on this thread (ChunkGenerator.generateChunk, before the chunk is in the world): a mod's
 * generator that reads the world may ask for the very chunk it is making, which must not start generating it again */
#define GENERATING_MAX 16
static SC_THREAD_LOCAL struct { World *w; int cx, cz; } g_generating[GENERATING_MAX];
static SC_THREAD_LOCAL int g_generating_depth;

int world_chunk_generating(World *w, int cx, int cz) {
    for (int i = 0; i < g_generating_depth; i++)
        if (g_generating[i].w == w && g_generating[i].cx == cx && g_generating[i].cz == cz) return 1;
    return 0;
}

Chunk *world_get_chunk(World *w, int cx, int cz) {
    Chunk *c = chunk_loaded_fast(w, cx, cz);
    if (c) return c;
    /* Only the outermost call is timed: populate loads its own neighbours through here, and a nested load's cost
     * belongs to the populate that asked for it, not beside it. The depth is only counted for a world that has a
     * generator - the server's - because the client's own world is asked for chunks from the other thread, and a
     * depth shared between the two made every server load look like a nested one and charged nothing. */
    int outer = w->generator && g_stream_depth++ == 0;
    double t_load = plat_time(), t_disk = t_load;
    Nbt *data_root = NULL;   /* the compound the chunk was read from, for ChunkDataEvent.Load (g_mods_chunk_data_hook) */
    if (w->dir[0]) {
        char rd[1100];
        region_dir(w, rd, sizeof rd);
        int read_ahead = 0;
        Nbt *root = w->generator ? gen_pool_take_read(w->generator, cx, cz, &read_ahead) : NULL;
        if (!read_ahead) root = region_read_chunk(rd, cx, cz);
        if (root) {
            /* AnvilChunkLoader.loadChunk: fixer.process(FixTypes.CHUNK, nbt); an exception out of the fixer reaches
             * ChunkProviderServer.loadChunkFromFile's catch ("Couldn't load chunk"), which lets the chunk generate */
            if (datafix_process(DF_CHUNK, root)) {
                world_block_ids_to_engine(w, root);      /* the world's block numbers -> the engine's */
                if (w->reg_ids && g_world_regids_hooks) g_world_regids_hooks->chunk(w->reg_ids, root, 0);
                c = chunk_from_nbt(w, root, cx, cz);
            }
            else log_warn("Couldn't load chunk %d,%d: data fixer exception", cx, cz);
            if (c && g_mods_chunk_data_hook) data_root = root;   /* kept until the chunk's entities are in */
            else nbt_free(root);
        }
    }
    int generated = 0;
    /* A world with no generator - the client's own, whose chunks arrive as packets - fabricates an empty chunk
     * here instead, which is not streaming work and is counted apart from it. */
    if (c) { g_stream_disk++; g_stream_disk_time += plat_time() - t_disk; }
    else if (!w->generator) g_stream_stub++;
    if (!c) {
        double t_gen = plat_time();
        if (w->generator) gen_warm_structures(w->generator, w, cx, cz);   /* ChunkGenerator.generateChunk's structure half */
        if (w->generator && g_generating_depth < GENERATING_MAX) {
            g_generating[g_generating_depth].w = w;
            g_generating[g_generating_depth].cx = cx;
            g_generating[g_generating_depth].cz = cz;
            g_generating_depth++;
            c = gen_generate_chunk(w->generator, w, cx, cz);
            g_generating_depth--;
        } else {
            c = w->generator ? gen_generate_chunk(w->generator, w, cx, cz) : NULL;
        }
        if (c) { g_stream_generated++; g_stream_gen_time += plat_time() - t_gen; }
        if (!c) {
            c = xcalloc(1, sizeof *c);
            c->cx = cx; c->cz = cz;
            c->queued_light_checks = 4096;
            memset(c->biomes, 0xFF, 256);
        }
        generated = 1;
    }
    /* NetHandlerPlayClient.handleChunkData: outside WorldProviderSurface every chunk the client receives gets
     * resetRelightChecks, and WorldClient.updateBlocks then sweeps it (World.playMoodSoundAndCheckLight). That client
     * sweep is what lights the Nether's primer lava and any glowstone populate could not light; this one world stands
     * in for the WorldClient too, so a Nether or End chunk is queued whenever it is loaded, not only when generated. */
    if (w->dimension != 0) c->queued_light_checks = 0;
    c->loaded = 1;
    for (int i = 0; i < CHUNK_SECTIONS; i++) c->dirty_sections[i] = 1;
    w->render_dirty_gen++;
    chunk_insert(w, c);
    if (!generated) tile_spawners_chunk_read(w, c);   /* AnvilChunkLoader.loadEntities' TileEntity.create */
    tile_order_chunk_loaded(w, c);   /* [blocks] Chunk.onLoad: World.addTileEntities, before the entities */
    entities_load_chunk(w, c);
    if (g_mods_tile_chunk_hook && !generated) g_mods_tile_chunk_hook(w, c, 1);   /* mods_tiles.c: the mods' tiles */
    if (data_root) {   /* ChunkIOProvider.syncCallback: ChunkDataEvent.Load, after loadEntities, before onLoad */
        g_mods_chunk_data_hook(w, cx, cz, data_root, 0);
        nbt_free(data_root);
    }
    if (g_mods_chunk_event_hook) g_mods_chunk_event_hook(w, cx, cz, 1);          /* Chunk.onLoad: ChunkEvent.Load */
    if (generated) {
        /* a chunk from gen_pool.c has had both already, identically, unless this World listens for light changes */
        if (c->sky_map_ready != 1 + (w->has_sky_light != 0) || w->on_light_change) {
            chunk_generate_height_map(w, c);
            world_generate_sky_light_map(w, c);
        }
        c->is_modified = 1;
    } else {
        int min = INT_MAX;
        for (int i = 0; i < 256; i++) if (c->height_map[i] < min) min = c->height_map[i];
        c->height_map_min = min;
        for (int i = 0; i < 256; i++) c->precipitation_height[i] = -999;
    }
    /* MapGenStructure.recreateStructures: structure starts intersecting a chunk read from disk are rebuilt from the
     * seed, so a structure spanning chunks generated in different sessions is completed consistently */
    if (!generated && w->generator) gen_recreate_structures(w->generator, w, cx, cz);
    double t_pop = plat_time();
    if (w->generator) gen_populate_around(w->generator, w, cx, cz);
    if (w->generator && g_mods_chunk_loaded_hook) g_mods_chunk_loaded_hook(w, cx, cz);
    if (outer) g_stream_pop_time += plat_time() - t_pop;
    /* A chunk saved without biomes (an old save, or one written before its biomes were resolved) needs the GenLayer
     * stack for them. The mesher needs them all before its first build, so resolve them here, inside the budgeted
     * chunk loading, rather than in the frame's build-queue step, where every such chunk coming into view cost up to
     * a few milliseconds of the frame. The values are the provider's either way (Chunk.getBiome). */
    if (w->generator) world_ensure_biomes(w, c);
    world_mark_render_dirty(w, cx * 16 - 1, 0, cz * 16 - 1, cx * 16 + 16, 255, cz * 16 + 16);
    if (w->generator) g_stream_depth--;
    if (outer) g_stream_load_time += plat_time() - t_load;
    return c;
}

static int chunk_has_entities(const Chunk *c) {
    return c->entities_nbt && c->entities_nbt->count > 0;
}

/* Marks the chunks that currently hold live entities. Rebuilding every chunk's entity NBT just to find out would
 * cost more than the save itself, so this is one pass over the entity list instead (Chunk.hasEntities). */
static void mark_entity_chunks(World *w) {
    for (int i = 0; i < w->chunk_hash_cap; i++)
        for (Chunk *c = w->chunk_hash[i]; c; c = c->hash_next) c->has_live_entities = 0;
    int n = world_entity_count(w);
    for (int i = 0; i < n; i++) {
        Entity *e = world_entity_at(w, i);
        if (!e || e->kind == ENT_PLAYER || e->isDead) continue;   /* the player lives in level.dat */
        Chunk *c = world_get_chunk_if_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4);
        if (c) c->has_live_entities = 1;
    }
}

static int chunk_needs_saving(const Chunk *c) {
    return c->is_modified || c->has_live_entities || chunk_has_entities(c);
}

static void chunk_save(World *w, Chunk *c) {
    if (!w->dir[0] || w->read_only) return;
    char rd[1100];
    region_dir(w, rd, sizeof rd);
    entities_save_chunk(w, c);
    Nbt *n = chunk_to_nbt(w, c);
    /* AnvilChunkLoader.saveChunk: ChunkDataEvent.Save with the compound writeChunkToNBT made, in the game's block
     * numbers as Forge's handlers see them; what a handler adds to it is written */
    if (g_mods_chunk_data_hook) g_mods_chunk_data_hook(w, c->cx, c->cz, n, 1);
    world_block_ids_to_world(w, n);                      /* back into the world's own numbers */
    if (w->reg_ids && g_world_regids_hooks) g_world_regids_hooks->chunk(w->reg_ids, n, 1);
    if (!region_write_chunk(rd, c->cx, c->cz, n)) log_warn("failed to save chunk %d,%d", c->cx, c->cz);
    nbt_free(n);
    c->is_modified = 0;
}

void world_unload_chunk(World *w, int cx, int cz) {
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (!c || c->unloading) return;
    /* The chunk stays in the table while it is written out, as vanilla's stays in loadedChunks until it is saved: a
     * mod's code run from here (a tile entity's record, an entity's NBT) that reads the world finds it loaded rather
     * than loading a stale copy of it from disk. Such a read may load other chunks, which can rehash the table, so
     * the chunk's link is looked up only once all of that is over. */
    c->unloading = 1;
    entities_unload_chunk(w, c);
    if (g_mods_tile_chunk_hook) g_mods_tile_chunk_hook(w, c, 0);   /* the mods' tiles write their records */
    if (g_mods_chunk_event_hook) g_mods_chunk_event_hook(w, cx, cz, 0);   /* Chunk.onUnload: ChunkEvent.Unload */
    /* ChunkProviderServer.tick: saveChunkData whatever Chunk.needsSaving says (the InhabitedTime the player chunk map
     * added, LastUpdate); a client's world only keeps what it changed */
    if (!w->is_remote || c->is_modified || chunk_has_entities(c)) chunk_save(w, c);
    if (g_mods_chunk_data_hook) g_mods_chunk_data_hook(w, cx, cz, NULL, 2);   /* the front ends' views of it go */
    Chunk **pp = &w->chunk_hash[chunk_hash(cx, cz) & (uint32_t)(w->chunk_hash_cap - 1)];
    while (*pp && *pp != c) pp = &(*pp)->hash_next;
    if (!*pp) return;
    *pp = c->hash_next;
    w->chunk_count--;
    chunk_set_changed(w);
    w->chunk_unload_epoch = w->chunk_set_epoch;
    if (w->chunk_last == c) w->chunk_last = NULL;
    struct WorldChunkSlot *slot = &w->chunk_slots[(cx & 7) | (cz & 7) << 3];
    if (slot->c == c) slot->c = NULL;
    if (w->loaded_order) fu_remove(w->loaded_order, chunk_pos_long(cx, cz));
    if (w->on_chunk_unload) w->on_chunk_unload(w, cx, cz);
    chunk_release(w, c);
}

/* Every loaded chunk, as a list taken now: a pass that runs code which may load chunks (saving runs a mod's tile
 * entity and entity code, which may read the world) walks this rather than the table that load would rehash. */
static Chunk **chunks_snapshot(World *w, int *count) {
    Chunk **list = xmalloc(sizeof(Chunk *) * (size_t)(w->chunk_count > 0 ? w->chunk_count : 1));
    int n = 0;
    for (int i = 0; i < w->chunk_hash_cap; i++)
        for (Chunk *c = w->chunk_hash[i]; c && n < w->chunk_count; c = c->hash_next) list[n++] = c;
    *count = n;
    return list;
}

void world_force_chunk(World *w, int cx, int cz, int on) {
    if (!w) return;
    for (int i = 0; i < w->forced_count; i++) {
        if (w->forced[i * 2] != cx || w->forced[i * 2 + 1] != cz) continue;
        if (on) return;
        /* ForgeChunkManager.unforceChunk copies the multimap without it: the others keep their order */
        memmove(w->forced + i * 2, w->forced + i * 2 + 2, sizeof(int) * 2 * (size_t)(w->forced_count - i - 1));
        w->forced_count--;
        return;
    }
    if (!on) return;
    if (w->forced_count == w->forced_cap) {
        w->forced_cap = w->forced_cap ? w->forced_cap * 2 : 16;
        w->forced = xrealloc(w->forced, sizeof(int) * 2 * (size_t)w->forced_cap);
    }
    w->forced[w->forced_count * 2] = cx;
    w->forced[w->forced_count * 2 + 1] = cz;
    w->forced_count++;
}

int world_chunk_forced(const World *w, int cx, int cz) {
    for (int i = 0; w && i < w->forced_count; i++) if (w->forced[i * 2] == cx && w->forced[i * 2 + 1] == cz) return 1;
    return 0;
}

/* ------------------------------------------------------------------ unloading chunks
 * ChunkProviderServer as vanilla has it. Nothing unloads a chunk but ChunkProviderServer.tick, and only a chunk in
 * droppedChunks whose unloadQueued is still set: queueUnload puts it there (PlayerChunkMap.removeEntry when the last
 * watcher goes, WorldServer.saveAllChunks for every chunk no player's map holds, PlayerChunkMap.tick's
 * queueUnloadAll for a dimension nobody can respawn in once its last player has left), and any access before the
 * tick takes it back (world_get_chunk_if_loaded). WorldProvider.canDropChunk never lets the overworld's spawn chunks
 * go, so once loaded - MinecraftServer.initialWorldChunkLoad loads them before the server is ready - they stay, with
 * their tile entities, entities and scheduled ticks running while a player is anywhere in the overworld. */
int world_is_spawn_chunk(World *w, int cx, int cz) {
    int sx, sy, sz;
    world_spawn_point(w, &sx, &sy, &sz);
    int dx = cx * 16 + 8 - sx, dz = cz * 16 + 8 - sz;
    return dx >= -128 && dx <= 128 && dz >= -128 && dz <= 128;
}

/* WorldProvider.canDropChunk: WorldProviderSurface keeps its spawn chunks; the Nether, the End and (as Forge's
 * WorldProvider does, for a DimensionType that does not shouldLoadSpawn) a mod's dimension drop anything */
static int world_can_drop_chunk(World *w, int cx, int cz) {
    return w->dimension != 0 || !world_is_spawn_chunk(w, cx, cz);
}

int world_dimension_can_respawn(int dimension) {
    if (dimension == 0) return 1;
    if (dimension == -1 || dimension == 1) return 0;
    return g_world_mod_dimension_hook && g_world_mod_dimension_hook(dimension, WORLD_DIM_RESPAWN) > 0;
}

static void queue_chunk(World *w, Chunk *c) {
    if (!world_can_drop_chunk(w, c->cx, c->cz)) return;
    if (!w->dropped) { w->dropped = xcalloc(1, sizeof(JLongSet)); w->dropped->free_head = -1; }
    jls_add(w->dropped, chunk_pos_long(c->cx, c->cz));
    c->unload_queued = 1;
}

void world_queue_unload(World *w, int cx, int cz) {
    if (!w || w->is_remote) return;
    Chunk *c = chunk_peek(w, cx, cz);
    if (c) queue_chunk(w, c);
}

void world_queue_unload_all(World *w, int (*keep)(World *w, int cx, int cz)) {
    if (!w || w->is_remote || !w->loaded_order || !w->loaded_order->size) return;
    int64_t *keys = xmalloc(sizeof(int64_t) * (size_t)w->loaded_order->size);
    int n = fu_order(w->loaded_order, keys);
    for (int i = 0; i < n; i++) {
        int cx = (int)(uint32_t)keys[i], cz = (int)(uint32_t)((uint64_t)keys[i] >> 32);
        if (keep && keep(w, cx, cz)) continue;
        Chunk *c = chunk_peek(w, cx, cz);
        if (c) queue_chunk(w, c);
    }
    free(keys);
}

void world_unload_queued(World *w) {
    JLongSet *s = w ? w->dropped : NULL;
    if (!s || !s->size) return;
    /* Forge: the forced chunks come out of the set before it is walked (Set.remove) */
    for (int i = 0; i < w->forced_count; i++) jls_remove(s, chunk_pos_long(w->forced[i * 2], w->forced[i * 2 + 1]), 1);
    int unloaded = 0;
    int64_t bin[64];
    for (int b = 0; b < s->cap && unloaded < 100; b++) {
        /* the bin as the iterator walks it: its next links as they are when the iterator gets to it (Iterator.remove
         * leaves the order of what is still ahead alone) */
        int count = 0;
        for (int p = s->tab[b]; p >= 0; p = s->nd[p].next) {
            if (count == (int)(sizeof bin / sizeof bin[0])) break;
            bin[count++] = s->nd[p].key;
        }
        for (int k = 0; k < count && unloaded < 100; k++) {
            int cx = (int)(uint32_t)bin[k], cz = (int)(uint32_t)((uint64_t)bin[k] >> 32);
            Chunk *c = chunk_peek(w, cx, cz);
            if (c && c->unload_queued) { world_unload_chunk(w, cx, cz); unloaded++; }
            jls_remove(s, bin[k], 0);   /* iterator.remove(), whether it went or not */
        }
        /* a bin longer than the copy (a tree of more than 64 chunks: never in practice) is walked again from its
         * new head, which is where the iterator would be */
        if (count == (int)(sizeof bin / sizeof bin[0]) && s->tab[b] >= 0) b--;
    }
}

/* Loads (generating if needed) up to max_per_call missing chunks nearest to (pcx, pcz). Generating one chunk also
 * populates its neighbours and can take tens of milliseconds, so budget_seconds > 0 stops once that much time has
 * been spent: the caller keeps its frame rate instead of stalling for a second when the player walks into new land. */
void world_request_chunks_budget(World *w, int pcx, int pcz, int radius, int max_per_call, double budget_seconds) {
    /* spiral outwards so the nearest chunks load first */
    if (radius < 0) return;
    int side = 2 * radius + 1, n = 0, loaded = 0;
    int *spiral = xmalloc(sizeof(int) * 2 * (size_t)side * (size_t)side);
    for (int r = 0; r <= radius; r++)
        for (int dx = -r; dx <= r; dx++)
            for (int dz = -r; dz <= r; dz++) {
                if (abs(dx) != r && abs(dz) != r) continue;
                spiral[n * 2] = pcx + dx;
                spiral[n * 2 + 1] = pcz + dz;
                n++;
            }
    double t0 = budget_seconds > 0.0 ? plat_time() : 0.0;
    /* The terrain generation pool (gen_pool.c) is told the same spiral a few dozen chunks ahead of the loop, so that
     * the chunks after the one being populated are generated (or read) on its workers meanwhile - the dedicated
     * server's spawn area, a dimension change's landing site. The order the loop loads them in, and so every
     * populate, is unchanged; a chunk the pool has not got to is generated here as before. Only a world with a
     * generator (the server's own) has a pool. */
    int ahead = 0;
    if (w->generator && n > 1) gen_prefetch_round(w->generator);
    for (int i = 0; i < n && loaded < max_per_call; i++) {
        for (; w->generator && n > 1 && ahead < n && ahead < i + 40; ahead++)
            world_prefetch_chunk(w, spiral[ahead * 2], spiral[ahead * 2 + 1]);
        if (world_is_chunk_loaded(w, spiral[i * 2], spiral[i * 2 + 1])) continue;
        world_get_chunk(w, spiral[i * 2], spiral[i * 2 + 1]);
        loaded++;
        if (budget_seconds > 0.0 && plat_time() - t0 >= budget_seconds) break;
    }
    free(spiral);
}

void world_request_chunks(World *w, int pcx, int pcz, int radius, int max_per_call) {
    world_request_chunks_budget(w, pcx, pcz, radius, max_per_call, 0.0);
}

static int pos_valid(int x, int y, int z) {
    return x >= -30000000 && z >= -30000000 && x < 30000000 && z < 30000000 && y >= 0 && y < 256;
}

int world_is_area_loaded(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    if (y1 < 0 || y0 >= 256) return 0;
    x0 >>= 4; z0 >>= 4; x1 >>= 4; z1 >>= 4;
    for (int cx = x0; cx <= x1; cx++)
        for (int cz = z0; cz <= z1; cz++)
            if (!world_is_chunk_loaded(w, cx, cz)) return 0;
    return 1;
}

static int is_block_loaded(World *w, int x, int z) { return world_is_chunk_loaded(w, x >> 4, z >> 4); }

/* [perf3] World.updateEntityWithOptionalForce's isAreaLoaded(x - 32, 0, z - 32, x + 32, 0, z + 32, true): the 5 x 5
 * chunks around the entity's (x - 32 >> 4 is (x >> 4) - 2 for every x), 25 chunkExists look-ups for every entity
 * every tick - 8-9 % of the server's thread in a world of a thousand animals, most of it hash walks, since 25 chunks
 * around each of a thousand entities do not fit the look-up cache's 64 slots. The answer depends on the middle
 * chunk's coordinates and on which chunks are in the World's hash, and nothing else: WorldServer.isChunkLoaded is
 * ChunkProviderServer.chunkExists, which reads the map and changes nothing (world_is_chunk_loaded). So it is kept
 * with the middle chunk - which has to be loaded for the answer to be yes - under World.chunk_set_epoch, the number
 * that changes whenever a chunk enters or leaves the hash: one look-up while nothing loads or unloads, and the same
 * loop as before the first time after something did. SC_AREACACHE=0 is the loop every time. */
static int g_area_cache = 1;
int world_is_entity_area_loaded(World *w, int x, int z) {
    if (!g_area_cache) return world_is_area_loaded(w, x - 32, 0, z - 32, x + 32, 0, z + 32);
    int cx = x >> 4, cz = z >> 4;
    Chunk *c = chunk_find_fast(w, cx, cz);
    if (!c) return 0;
    if (c->area_epoch != w->chunk_set_epoch || !w->chunk_set_epoch) {
        c->area_ok = (uint8_t)world_is_area_loaded(w, x - 32, 0, z - 32, x + 32, 0, z + 32);
        c->area_epoch = w->chunk_set_epoch;
    }
    return c->area_ok;
}

/* ------------------------------------------------------------------ chunk-level block access */
static BState chunk_get_state(const Chunk *c, int lx, int y, int lz) {
    if (y < 0 || y >= 256) return BS_AIR;
    ChunkSection *s = c->sections[y >> 4];
    if (!s) return BS_AIR;
    uint16_t v = s->blocks[((y & 15) << 8) | (lz << 4) | lx];
    if (!v) return BS_AIR;
    return g_block_fastpath ? block_state_from_legacy_inl(v >> 4, v & 15) : block_state_from_legacy(v >> 4, v & 15);
}

static int chunk_light_opacity(const Chunk *c, int lx, int y, int lz) { return blk_light_opacity(chunk_get_state(c, lx, y, lz)); }

static int chunk_top_filled_segment(const Chunk *c) {
    for (int i = CHUNK_SECTIONS - 1; i >= 0; i--) if (c->sections[i]) return c->sections[i]->y_base;
    return 0;
}

#define SIDX(lx, y, lz) ((((y) & 15) << 8) | ((lz) << 4) | (lx))

static ChunkSection *new_section(World *w, int sy) {
    ChunkSection *s = xcalloc(1, sizeof *s);
    s->y_base = sy << 4;
    if (w->has_sky_light) memset(s->sky_light, 0, sizeof s->sky_light);
    return s;
}

static int chunk_can_see_sky(const Chunk *c, int lx, int y, int lz) { return y >= c->height_map[(lz << 4) | lx]; }

static int chunk_get_light_for(World *w, const Chunk *c, LightType t, int lx, int y, int lz) {
    ChunkSection *s = c->sections[y >> 4];
    if (!s) return chunk_can_see_sky(c, lx, y, lz) ? (t == LIGHT_SKY ? 15 : 0) : 0;
    if (t == LIGHT_SKY) return w->has_sky_light ? nib(s->sky_light, SIDX(lx, y, lz)) : 0;
    return nib(s->block_light, SIDX(lx, y, lz));
}

static void notify_light_set(World *w, int x, int y, int z) {
    if (w->on_light_change) w->on_light_change(w->listener_ctx, x, y, z);
}

/* sky_light_map with all 256 columns of the chunk a layer at a time instead of one column top to bottom, a layer per
 * call of the vector kernel simd_sky_layer (src/simd.c: SSE2, NEON or RVV). Each column's answer is its own and
 * depends only on the layers above it, so walking the layers for all columns at once gives every column the same
 * heights and the same nibbles as walking it alone; the walk ends when the last column has found its height and run
 * out of light. A layer's opacities are read once, a run of equal blocks asking light_opacity once (the runs found by
 * simd_changes16). Used where nothing is told of the nibbles written (gen_pool.c's workers, the server's worlds: the
 * order of those notifications would differ), and given up for the per-column loop if any block's opacity is outside
 * 0..255, which only a mod could make it. tests/test_saves.c compares the two over every chunk of the test worlds.
 * Returns 0 when it gave up. */
static int layer_opacity(const ChunkSection *s, int y, int air_op, uint8_t op[256]) {
    if (!s) { memset(op, air_op, 256); return 1; }
    const uint16_t *v = s->blocks + ((y & 15) << 8);
    uint64_t ch[4];
    int start = 0, cur = 0;
    simd_changes16(v, 256, ch);
    for (int w = 0; w < 4; w++)
        for (uint64_t m = ch[w]; m; m &= m - 1) {
            int p = w * 64 + sc_ctzll(m);
            memset(op + start, cur, (size_t)(p - start));   /* the run before this one */
            start = p;
            cur = v[p] ? blk_light_opacity(block_state_from_legacy(v[p] >> 4, v[p] & 15)) : air_op;
            if (cur < 0 || cur > 255) return 0;
        }
    memset(op + start, cur, (size_t)(256 - start));
    return 1;
}

static int sky_light_map_layers(Chunk *c, int has_sky_light) {
    int air_op = blk_light_opacity(BS_AIR);
    if (air_op < 0 || air_op > 255) return 0;
    int top = chunk_top_filled_segment(c);
    uint8_t op[256], light[256], found[256];   /* per column (z * 16 + x): the light going down it, 0xFF once found */
    memset(light, has_sky_light ? 15 : 0, sizeof light);
    memset(found, 0, sizeof found);
    for (int y = top + 16 - 1; y >= 0; y--) {
        ChunkSection *s = c->sections[y >> 4];
        if (!layer_opacity(s, y, air_op, op)) return 0;
        uint64_t newly[4];
        uint8_t *nib = s ? s->sky_light + ((y & 15) << 8) / 2 : NULL;
        int live = simd_sky_layer(op, light, found, newly, nib, has_sky_light && y >= 1);
        /* the height: the first layer from the top (y + 1 in height_map terms) with a nonzero opacity */
        for (int k = 0; k < 4; k++)
            for (uint64_t m = newly[k]; m; m &= m - 1) {
                c->height_map[k * 64 + sc_ctzll(m)] = y + 1;
                if (y + 1 < c->height_map_min) c->height_map_min = y + 1;
            }
        if (!live) break;
    }
    return 1;
}

/* Chunk.generateSkylightMap, which ChunkGenerator*.generateChunk runs last. w may be NULL: then nothing is notified
 * (gen_pool.c runs it on a worker, for a chunk no World holds yet). */
static void sky_light_map(World *w, Chunk *c, int has_sky_light) {
    c->light_count++;
    if ((!w || !w->on_light_change) && simd_active()) {
        c->height_map_min = INT_MAX;
        for (int i = 0; i < 256; i++) c->precipitation_height[i] = -999;
        if (sky_light_map_layers(c, has_sky_light)) { c->is_modified = 1; return; }
    }
    int top = chunk_top_filled_segment(c);
    c->height_map_min = INT_MAX;   /* Integer.MAX_VALUE: no column has a block */
    for (int lx = 0; lx < 16; lx++) {
        for (int lz = 0; lz < 16; lz++) {
            c->precipitation_height[lx + (lz << 4)] = -999;
            for (int y = top + 16; y > 0; y--) {
                if (chunk_light_opacity(c, lx, y - 1, lz) == 0) continue;
                c->height_map[(lz << 4) | lx] = y;
                if (y < c->height_map_min) c->height_map_min = y;
                break;
            }
            if (!has_sky_light) continue;
            int light = 15, y = top + 16 - 1;
            do {
                int op = chunk_light_opacity(c, lx, y, lz);
                if (op == 0 && light != 15) op = 1;
                light -= op;
                if (light > 0) {
                    ChunkSection *s = c->sections[y >> 4];
                    if (s) {
                        set_nib(s->sky_light, SIDX(lx, y, lz), light);
                        /* Chunk.generateSkylightMap notifies for every nibble it writes; this runs on live chunks
                         * from chunk_set_state, and without it already-built meshes keep the old sky light */
                        if (w) notify_light_set(w, (c->cx << 4) + lx, y, (c->cz << 4) + lz);
                    }
                }
            } while (--y > 0 && light > 0);
        }
    }
    c->is_modified = 1;
}

void world_generate_sky_light_map(World *w, Chunk *c) { sky_light_map(w, c, w->has_sky_light); }

/* gen_pool.c: a worker runs generateChunk's last step too, and world_get_chunk skips it for such a chunk when the
 * World it lands in notifies nobody of light changes (the server's worlds) and has the sky light it assumed */
static void pool_sky_light_map(Chunk *c, int has_sky_light) {
    sky_light_map(NULL, c, has_sky_light);
    c->sky_map_ready = (uint8_t)(1 + (has_sky_light != 0));
}

static void chunk_generate_height_map(World *w, Chunk *c) {
    (void)w;
    int top = chunk_top_filled_segment(c);
    c->height_map_min = INT_MAX;   /* Integer.MAX_VALUE: no column has a block */
    for (int lx = 0; lx < 16; lx++)
        for (int lz = 0; lz < 16; lz++) {
            c->precipitation_height[lx + (lz << 4)] = -999;
            for (int y = top + 16; y > 0; y--) {
                if (chunk_light_opacity(c, lx, y - 1, lz) != 0) {
                    c->height_map[(lz << 4) | lx] = y;
                    if (y < c->height_map_min) c->height_map_min = y;
                    break;
                }
            }
        }
}

static int check_light_for(World *w, LightType t, int x, int y, int z);

/* EnumFacing.Plane.HORIZONTAL iteration order: NORTH, EAST, SOUTH, WEST */
static const int HZ_DX[4] = {0, 1, 0, -1}, HZ_DZ[4] = {-1, 0, 1, 0};

/* Chunk.updateSkylightNeighborHeight (c is the chunk the call is made on: it is marked dirty) */
static void update_skylight_neighbor_height(World *w, Chunk *c, int x, int z, int y0, int y1) {
    if (y1 > y0 && world_is_area_loaded(w, x - 16, -16, z - 16, x + 16, 16, z + 16)) {
        for (int y = y0; y < y1; y++) check_light_for(w, LIGHT_SKY, x, y, z);
        c->is_modified = 1;
    }
}

/* Chunk.checkSkylightNeighborHeight. ref + 1 wraps as Java's int does: next to a chunk with no blocks at all its
 * lowest horizon is Integer.MAX_VALUE, and vanilla's MAX_VALUE + 1 goes negative, so nothing is relit there. */
static void check_skylight_neighbor_height(World *w, Chunk *c, int x, int z, int ref) {
    int h = world_get_height(w, x, z);
    if (h > ref) update_skylight_neighbor_height(w, c, x, z, ref, h + 1);
    else if (h < ref) update_skylight_neighbor_height(w, c, x, z, h, (int)((unsigned)ref + 1u));
}

/* World.getChunksLowestHorizon */
static int chunks_lowest_horizon(World *w, int x, int z) {
    if (x < -30000000 || z < -30000000 || x >= 30000000 || z >= 30000000) return SEA_LEVEL + 1;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? c->height_map_min : 0;
}

/* Chunk.propagateSkylightOcclusion: the column is only flagged; recheckGaps does the work from Chunk.onTick */
static void propagate_skylight_occlusion(Chunk *c, int lx, int lz) {
    c->sky_gap_columns[lx + lz * 16] = 1;
    c->needs_sky_recheck = 1;
}

/* Chunk.recheckGaps(onlyOne): for every flagged column, re-run the sky light over the height difference against
 * each horizontal neighbour column. This is what carries sky light sideways into ravines, under overhangs and
 * across chunk borders after Chunk.checkLight, since generateSkylightMap only lights straight down. */
static void chunk_recheck_gaps(World *w, Chunk *c, int only_one) {
    int bx = c->cx * 16 + 8, bz = c->cz * 16 + 8;
    if (!world_is_area_loaded(w, bx - 16, -16, bz - 16, bx + 16, 16, bz + 16)) return;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) {
            if (!c->sky_gap_columns[i + j * 16]) continue;
            c->sky_gap_columns[i + j * 16] = 0;
            int h = c->height_map[(j << 4) | i];
            int x = c->cx * 16 + i, z = c->cz * 16 + j;
            int lowest = 0x7FFFFFFF;
            for (int f = 0; f < 4; f++) {
                int v = chunks_lowest_horizon(w, x + HZ_DX[f], z + HZ_DZ[f]);
                if (v < lowest) lowest = v;
            }
            check_skylight_neighbor_height(w, c, x, z, lowest);
            for (int f = 0; f < 4; f++) check_skylight_neighbor_height(w, c, x + HZ_DX[f], z + HZ_DZ[f], h);
            if (only_one) return;
        }
    c->needs_sky_recheck = 0;
}

void world_chunk_set_skylight_updated(World *w, Chunk *c) {
    memset(c->sky_gap_columns, 1, sizeof c->sky_gap_columns);
    chunk_recheck_gaps(w, c, 0);
}

static void chunk_relight_block(World *w, Chunk *c, int lx, int y, int lz) {
    c->light_count++;
    int old = c->height_map[(lz << 4) | lx] & 255;
    int h = old;
    if (y > old) h = y;
    while (h > 0 && chunk_light_opacity(c, lx, h - 1, lz) == 0) h--;
    if (h == old) return;
    int wx = c->cx * 16 + lx, wz = c->cz * 16 + lz;
    /* World.markBlocksDirtyVertical */
    {
        int a = h, b = old;
        if (a > b) { int t = a; a = b; b = t; }
        if (w->has_sky_light) for (int yy = a; yy <= b; yy++) check_light_for(w, LIGHT_SKY, wx, yy, wz);
        world_mark_render_dirty(w, wx, a, wz, wx, b, wz);
    }
    c->height_map[(lz << 4) | lx] = h;
    if (w->has_sky_light) {
        if (h < old) {
            for (int yy = h; yy < old; yy++) {
                ChunkSection *s = c->sections[yy >> 4];
                if (!s) continue;
                set_nib(s->sky_light, SIDX(lx, yy, lz), 15);
                notify_light_set(w, wx, yy, wz);
            }
        } else {
            for (int yy = old; yy < h; yy++) {
                ChunkSection *s = c->sections[yy >> 4];
                if (!s) continue;
                set_nib(s->sky_light, SIDX(lx, yy, lz), 0);
                notify_light_set(w, wx, yy, wz);
            }
        }
        int light = 15, hh = h;
        while (hh > 0 && light > 0) {
            int op = chunk_light_opacity(c, lx, --hh, lz);
            if (op == 0) op = 1;
            light -= op;
            if (light < 0) light = 0;
            ChunkSection *s = c->sections[hh >> 4];
            if (s) set_nib(s->sky_light, SIDX(lx, hh, lz), light);
        }
    }
    int n6 = c->height_map[(lz << 4) | lx];
    int lo = n6, hi = old;
    if (lo > hi) { int t = lo; lo = hi; hi = t; }
    if (n6 < c->height_map_min) c->height_map_min = n6;
    if (w->has_sky_light) {
        for (int i = 0; i < 4; i++) update_skylight_neighbor_height(w, c, wx + HZ_DX[i], wz + HZ_DZ[i], lo, hi);
        update_skylight_neighbor_height(w, c, wx, wz, lo, hi);
    }
    c->is_modified = 1;
}

/* Chunk.setBlockState. Returns previous state, or (BState)-1 when nothing changed. */
static BState chunk_set_state(World *w, Chunk *c, int x, int y, int z, BState s) {
    int lx = x & 15, lz = z & 15, col = (lz << 4) | lx;
    if (y >= c->precipitation_height[col] - 1) c->precipitation_height[col] = -999;
    int height = c->height_map[col];
    BState old = chunk_get_state(c, lx, y, lz);
    if (old == s) return (BState)-1;
    /* the light retry memo (chunk_light_retry) counts what Chunk.checkLight reads: a block's light opacity and light
     * value, and which sections exist - not a change of metadata alone, such as a leaf's check_decay */
    if (blk_light_opacity(s) != blk_light_opacity(old) || blk_light_value(s) != blk_light_value(old) || !c->sections[y >> 4])
        c->light_count++;
    const Block *nb = bs_block(s), *ob = bs_block(old);
    ChunkSection *sec = c->sections[y >> 4];
    int new_section_above_height = 0;
    if (!sec) {
        if (nb->id == 0) return (BState)-1;
        sec = c->sections[y >> 4] = new_section(w, y >> 4);
        new_section_above_height = y >= height;
    }
    int id;
    int meta = block_state_to_legacy(s, &id);
    uint16_t *cell = &sec->blocks[SIDX(lx, y, lz)];
    int old_air = ob->material == &MAT_AIR, new_air = nb->material == &MAT_AIR;
    if (!old_air) { sec->block_ref_count--; if (ob->flags & BF_TICKS_RANDOMLY) sec->tick_ref_count--; }
    if (!new_air) { sec->block_ref_count++; if (nb->flags & BF_TICKS_RANDOMLY) sec->tick_ref_count++; }
    sec->observer_count += (id == 218) - (*cell >> 4 == 218);
    *cell = (uint16_t)((id << 4) | meta);
    if (ob != nb && !w->is_remote) ob->cls->break_block(ob, w, x, y, z, old);
    if (ob != nb) tile_on_block_changed(w, x, y, z, old, s);
    uint16_t now = sec->blocks[SIDX(lx, y, lz)];
    if (block_state_from_legacy(now >> 4, now & 15) >> 16 != (uint32_t)nb->id) return (BState)-1;
    if (new_section_above_height) {
        world_generate_sky_light_map(w, c);
    } else {
        int nop = blk_light_opacity(s), oop = blk_light_opacity(old);
        if (nop > 0) {
            if (y >= height) chunk_relight_block(w, c, lx, y + 1, lz);
        } else if (y == height - 1) {
            chunk_relight_block(w, c, lx, y, lz);
        }
        if (nop != oop && (nop < oop || chunk_get_light_for(w, c, LIGHT_SKY, lx, y, lz) > 0 ||
                           chunk_get_light_for(w, c, LIGHT_BLOCK, lx, y, lz) > 0)) {
            /* deferred to recheckGaps on the chunk's next tick, as in vanilla: doing it here dropped the column for
             * good whenever the 3x3 chunks were not all loaded (routine during population), and ran sky checks in
             * worlds without sky light */
            propagate_skylight_occlusion(c, lx, lz);
        }
    }
    if (ob != nb && !w->is_remote) nb->cls->on_block_added(nb, w, x, y, z, s);
    c->is_modified = 1;
    return old;
}

/* ------------------------------------------------------------------ world block access */
/* The section cache of a mesh build (world.h). While one is installed on this thread, world_get_state and
 * world_get_light_for answer every position inside its 20^3 window from it: block states copied in when it is
 * installed, light read through the ordinary path the first time a position is asked for and kept. A build asks
 * the same few thousand positions dozens of times over (face culling, ambient occlusion, fluid heights, the
 * actual-state neighbours), so this is most of what it used to spend walking chunk -> section -> legacy table.
 * The answers are the ones the uncached path gives at the moment the cache was filled; the build already reads
 * live chunks without a lock (render_chunks.c), so a block changed while it runs was already a matter of timing,
 * and the change marks the section for another build either way. */
static SC_THREAD_LOCAL WorldSectionCache *tls_scache;

static SC_THREAD_LOCAL World *tls_load_on_read;   /* world_load_on_read */

World *world_load_on_read(World *w) {
    World *was = tls_load_on_read;
    tls_load_on_read = w;
    return was;
}

/* kept out of line so that world_get_state's cached path stays a handful of instructions with no spills */
#if defined(__GNUC__) || defined(__clang__)
SC_NOINLINE
#endif
static BState world_get_state_direct(World *w, int x, int y, int z) {
    if (!pos_valid(x, y, z)) return BS_AIR;
    Chunk *c = chunk_loaded_fast(w, x >> 4, z >> 4);
    if (!c) {
        /* World.getBlockState on a WorldServer: provideChunk, the chunk's own loading and populating run as usual
         * (with this off). A world with no generator - a client's - has nothing to load a chunk from. */
        if (tls_load_on_read != w || !w->generator) return BS_AIR;
        tls_load_on_read = NULL;
        c = world_get_chunk(w, x >> 4, z >> 4);
        tls_load_on_read = w;
    }
    return chunk_get_state(c, x & 15, y, z & 15);
}

static inline int scache_index(const WorldSectionCache *sc, int x, int y, int z) {
    unsigned dx = (unsigned)x - (unsigned)sc->x0, dy = (unsigned)y - (unsigned)sc->y0, dz = (unsigned)z - (unsigned)sc->z0;
    if (dx >= WORLD_SCACHE_N || dy >= WORLD_SCACHE_N || dz >= WORLD_SCACHE_N) return -1;
    return (int)((dy * WORLD_SCACHE_N + dz) * WORLD_SCACHE_N + dx);
}

/* The window's light, both kinds, read in bulk when the cache is installed rather than position by position on first
 * use: every byte is what world_get_light_for_direct answers for its position - y below 0 read at 0, above 255 or
 * outside the world or in a chunk the view does not have sky 15 and block 0, a missing section chunk_get_light_for's
 * can-see-sky rule, a section its nibbles (sky 0 in a world without sky light) - read through the same chunk lookup,
 * so the values are the uncached path's at the moment the cache is filled, the moment its block states are copied.
 * A section's rows of sixteen nibbles go through simd_nibble_rows (SSE2 / NEON / RVV). SC_LIGHTPREFILL=0 leaves the
 * light to be read on first use (the measuring arm; the meshes are the same either way, see the manual's ch. 16). */
static int g_light_prefill = 1;

static void scache_fill_light(World *w, WorldSectionCache *sc) {
    enum { N = WORLD_SCACHE_N };
    uint8_t tsky[256], tblk[256];
    for (int ccz = sc->z0 >> 4; ccz <= (sc->z0 + N - 1) >> 4; ccz++)
        for (int ccx = sc->x0 >> 4; ccx <= (sc->x0 + N - 1) >> 4; ccx++) {
            int ax = ccx * 16 > sc->x0 ? ccx * 16 : sc->x0, bx = ccx * 16 + 16 < sc->x0 + N ? ccx * 16 + 16 : sc->x0 + N;
            int az = ccz * 16 > sc->z0 ? ccz * 16 : sc->z0, bz = ccz * 16 + 16 < sc->z0 + N ? ccz * 16 + 16 : sc->z0 + N;
            int nx = bx - ax, nz = bz - az, lx0 = ax & 15, lz0 = az & 15, dx0 = ax - sc->x0, dz0 = az - sc->z0;
            /* the world's edge is a chunk boundary (30 000 000 = 16 * 1 875 000): a chunk is inside or outside */
            Chunk *c = pos_valid(ccx * 16, 0, ccz * 16) ? world_get_chunk_if_loaded(w, ccx, ccz) : NULL;
            for (int dy = 0; dy < N; dy++) {
                int y = sc->y0 + dy, yy = y < 0 ? 0 : y;
                size_t base = ((size_t)dy * N + (size_t)dz0) * N + (size_t)dx0;
                uint8_t *osky = sc->sky + base, *oblk = sc->blk + base;
                ChunkSection *s = c && yy < 256 ? c->sections[yy >> 4] : NULL;
                if (!c || yy >= 256 || !s) {
                    for (int z = 0; z < nz; z++) {
                        for (int x = 0; x < nx; x++) {
                            int see = !c || yy >= 256 ? 1 : yy >= c->height_map[((lz0 + z) << 4) | (lx0 + x)];
                            osky[(size_t)z * N + (size_t)x] = (uint8_t)(c && yy < 256 ? (see ? 15 : 0) : 15);
                        }
                        memset(oblk + (size_t)z * N, 0, (size_t)nx);
                    }
                    continue;
                }
                size_t row = (size_t)((yy & 15) << 7 | lz0 << 3);   /* byte of nibble SIDX(0, yy, lz0) */
                if (nx == 16) {   /* the window's middle column of chunks: straight into the cache's rows */
                    simd_nibble_rows(s->block_light + row, nz, oblk, N);
                    if (w->has_sky_light) simd_nibble_rows(s->sky_light + row, nz, osky, N);
                    else for (int z = 0; z < nz; z++) memset(osky + (size_t)z * N, 0, 16);
                    continue;
                }
                simd_nibble_rows(s->block_light + row, nz, tblk, 16);
                if (w->has_sky_light) simd_nibble_rows(s->sky_light + row, nz, tsky, 16);
                else memset(tsky, 0, sizeof tsky);
                for (int z = 0; z < nz; z++) {
                    memcpy(oblk + (size_t)z * N, tblk + z * 16 + lx0, (size_t)nx);
                    memcpy(osky + (size_t)z * N, tsky + z * 16 + lx0, (size_t)nx);
                }
            }
        }
}

void world_section_cache_begin(World *w, WorldSectionCache *sc, int x0, int y0, int z0) {
    sc->x0 = x0; sc->y0 = y0; sc->z0 = z0;
    for (int dz = 0; dz < WORLD_SCACHE_N; dz++)
        for (int dx = 0; dx < WORLD_SCACHE_N; dx++) {
            int x = x0 + dx, z = z0 + dz;
            /* world_get_state_direct, one chunk lookup per column instead of per block */
            Chunk *c = pos_valid(x, 0, z) ? world_get_chunk_if_loaded(w, x >> 4, z >> 4) : NULL;
            BState *out = &sc->state[dz * WORLD_SCACHE_N + dx];
            for (int dy = 0; dy < WORLD_SCACHE_N; dy++) {
                int y = y0 + dy;
                out[dy * WORLD_SCACHE_N * WORLD_SCACHE_N] = c && y >= 0 && y < 256 ? chunk_get_state(c, x & 15, y, z & 15) : BS_AIR;
            }
        }
    if (g_light_prefill) scache_fill_light(w, sc);
    else {
        memset(sc->sky, 0xFF, sizeof sc->sky);
        memset(sc->blk, 0xFF, sizeof sc->blk);
    }
    /* Block.isOpaqueCube depends on the state alone (and, for leaves, the graphics setting), so runs of one state
     * - most of a section - ask it once */
    BState last = (BState)-1;
    uint8_t last_o = 0;
    for (int i = 0; i < WORLD_SCACHE_N * WORLD_SCACHE_N * WORLD_SCACHE_N; i++) {
        if (sc->state[i] != last) { last = sc->state[i]; last_o = (uint8_t)(blk_opaque(last) != 0); }
        sc->opaque[i] = last_o;
    }
    tls_scache = sc;
}

void world_section_cache_end(void) { tls_scache = NULL; }

WorldSectionCache *world_section_cache_for(const World *w) { return w->rendered || !g_chunk_cache_on ? tls_scache : NULL; }

BState world_get_state(World *w, int x, int y, int z) {
    /* only a mesh build installs the cache, and only for the World the renderer draws (as chunk_find's view) */
    const WorldSectionCache *sc = w->rendered || !g_chunk_cache_on ? tls_scache : NULL;
    if (sc) {
        int i = scache_index(sc, x, y, z);
        if (i >= 0) return sc->state[i];
    }
    return world_get_state_direct(w, x, y, z);
}

BState world_get_actual_state(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->actual_state(b, s, w, x, y, z);
}

int world_is_air(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y, z)) == &MAT_AIR; }

void world_check_light(World *w, int x, int y, int z) {
    if (w->has_sky_light) check_light_for(w, LIGHT_SKY, x, y, z);
    check_light_for(w, LIGHT_BLOCK, x, y, z);
}

/* World.updateObservingBlocksAt: the six neighbours read, each observer among them told. A neighbour in a loaded
 * chunk whose section holds no observer (ChunkSection.observer_count) is passed over after the chunk's look-up -
 * which is the read's one side effect there, taking the chunk off the unload queue - and every other neighbour is
 * read as before, a chunk not loaded through world_get_state, which may load it. Not where a mesh build's section
 * cache answers the reads. SC_OBSERVER_SKIP=0 reads all six; SC_OBSERVER_CHECK=1 reads the skipped ones too and logs
 * an observer found there. */
static int g_observer_skip = 1, g_observer_check;
static void observers_at(World *w, int x, int y, int z, const Block *changed) {
    int fast = g_observer_skip && !w->rendered && !tls_scache;
    for (int f = 0; f < 6; f++) {
        static const Facing order[6] = {FACE_WEST, FACE_EAST, FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH};
        Facing o = order[f];
        int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
        if (fast && pos_valid(nx, ny, nz)) {
            Chunk *c = chunk_loaded_fast(w, nx >> 4, nz >> 4);
            const ChunkSection *s = c ? c->sections[ny >> 4] : NULL;
            if (c && (!s || s->observer_count <= 0)) {
                if (g_observer_check && BS_ID(chunk_get_state(c, nx & 15, ny, nz & 15)) == 218)
                    log_warn("SC_OBSERVER_CHECK: an observer at %d %d %d in a section counted without one", nx, ny, nz);
                continue;
            }
        }
        if (BS_ID(world_get_state(w, nx, ny, nz)) == 218) block_observer_notify(w, nx, ny, nz, changed, x, y, z);
    }
}

/* World.updateComparatorOutputLevel: the neighbours in EnumFacing.Plane.HORIZONTAL order (north, east, south, west),
 * which decides the order in which several comparators reading one container schedule their ticks */
void world_update_comparator_output(World *w, int x, int y, int z, const Block *nb) {
    static const Facing plane[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) {
        Facing f = plane[i];
        int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
        if (!is_block_loaded(w, nx, nz)) continue;
        BState ns = world_get_state(w, nx, y, nz);
        int nid = BS_ID(ns);
        if (nid == 149 || nid == 150) {
            world_neighbor_changed(w, nx, y, nz, nb, x, y, z);
        } else if (blk_is_normal_cube(ns)) {
            nx += FACE_DX[f]; nz += FACE_DZ[f];
            ns = world_get_state(w, nx, y, nz);
            nid = BS_ID(ns);
            if (nid == 149 || nid == 150) world_neighbor_changed(w, nx, y, nz, nb, x, y, z);
        }
    }
}

int world_set_state(World *w, int x, int y, int z, BState s, int flags) {
    if (!pos_valid(x, y, z)) return 0;
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    BState old = chunk_set_state(w, c, x, y, z, s);
    if (old == (BState)-1) return 0;
    /* Chunk.setBlockState: an ITileEntityProvider gets its tile entity right away (a /setblock spawner renders its
     * mob, a placed chest can be read by comparators before anyone opens it) */
    if (BS_ID(old) != BS_ID(s)) tile_get_or_create(w, x, y, z);
    if (blk_light_opacity(s) != blk_light_opacity(old) || blk_light_value(s) != blk_light_value(old))
        world_check_light(w, x, y, z);
    /* the integrated client redraws for every change, whatever SET_SEND_TO_CLIENT says */
    if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, old, s, flags);
    /* World.notifyBlockUpdate -> PathWorldListener: mobs whose path crosses a changed collision box re-path */
    if ((flags & SET_SEND_TO_CLIENT) && (!w->is_remote || !(flags & SET_NO_RERENDER)) && c->terrain_populated)
        nav_on_block_update(w, x, y, z, old, s);
    if (!w->is_remote && (flags & SET_NOTIFY_NEIGHBORS)) {
        world_notify_neighbors(w, x, y, z, bs_block(old), 1);
        const Block *nb = bs_block(s);
        if (nb->cls->has_comparator_output(nb, s)) world_update_comparator_output(w, x, y, z, nb);
    } else if (!w->is_remote && !(flags & SET_NO_OBSERVERS)) {
        observers_at(w, x, y, z, bs_block(s));
    }
    return 1;
}

int world_set_air(World *w, int x, int y, int z) { return world_set_state(w, x, y, z, BS_AIR, 3); }

/* ExtendedBlockStorage.set on a loaded chunk's section: the block and the section's counts alone - no light, height
 * map, tile entity or block callbacks, as vanilla's section write has none (a mod that rewrites a chunk through
 * Chunk.getBlockStorageArray: Underground Biomes' strata). The chunk is saved with it, and a client that has the chunk
 * is told, as the listener tells it of any change. Returns 1 when the block changed. */
int world_set_state_raw(World *w, int x, int y, int z, BState s) {
    if (!pos_valid(x, y, z)) return 0;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 0;
    const Block *nb = bs_block(s);
    ChunkSection *sec = c->sections[y >> 4];
    int fresh_section = 0;
    if (!sec) {
        if (nb->material == &MAT_AIR) return 0;
        sec = c->sections[y >> 4] = new_section(w, y >> 4);
        fresh_section = 1;
    }
    int id, meta = block_state_to_legacy(s, &id);
    uint16_t *cell = &sec->blocks[SIDX(x & 15, y, z & 15)];
    uint16_t v = (uint16_t)((id << 4) | (meta & 15));
    if (*cell == v) return 0;
    BState old = *cell ? block_state_from_legacy(*cell >> 4, *cell & 15) : BS_AIR;
    const Block *ob = bs_block(old);
    if (ob->material != &MAT_AIR) { sec->block_ref_count--; if (ob->flags & BF_TICKS_RANDOMLY) sec->tick_ref_count--; }
    if (nb->material != &MAT_AIR) { sec->block_ref_count++; if (nb->flags & BF_TICKS_RANDOMLY) sec->tick_ref_count++; }
    sec->observer_count += (v >> 4 == 218) - (*cell >> 4 == 218);
    *cell = v;
    /* the light retry memo counts what Chunk.checkLight reads, as chunk_set_state does: a light opacity, a light
     * value, a new section - not a change of metadata alone */
    if (fresh_section || blk_light_opacity(s) != blk_light_opacity(old) || blk_light_value(s) != blk_light_value(old))
        c->light_count++;
    c->is_modified = 1;
    if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, old, s, SET_SEND_TO_CLIENT);
    return 1;
}

int world_destroy_block(World *w, int x, int y, int z, int drop) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->material == &MAT_AIR) return 0;
    world_play_event(w, NULL, 2001, x, y, z, (int)((uint32_t)b->id | ((uint32_t)b->cls->meta_from_state(b, s) << 12)));
    if (drop) block_drop_as_item(b, w, x, y, z, s, 0);
    return world_set_state(w, x, y, z, BS_AIR, 3);
}

/* render_world.c's DebugRendererNeighborsUpdate feed (--debug-render neighbors only): each block an update reaches */
void (*g_debug_neighbor_hook)(World *w, int x, int y, int z);

void world_neighbor_changed(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz) {
    if (w->is_remote) return;
    if (g_debug_neighbor_hook) g_debug_neighbor_hook(w, x, y, z);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    b->cls->neighbor_changed(b, s, w, x, y, z, changed, fx, fy, fz);
}

/* Forge's NeighborNotifyEvent, which notifyNeighborsOfStateChange posts first; mods.c sets it, NULL without mods */
int (*g_mods_neighbor_notify_hook)(World *w, int x, int y, int z, int sides, int force_redstone);

void world_notify_neighbors(World *w, int x, int y, int z, const Block *changed, int update_observers) {
    if (g_mods_neighbor_notify_hook && !g_mods_neighbor_notify_hook(w, x, y, z, 0x3F, update_observers)) return;
    world_neighbor_changed(w, x - 1, y, z, changed, x, y, z);
    world_neighbor_changed(w, x + 1, y, z, changed, x, y, z);
    world_neighbor_changed(w, x, y - 1, z, changed, x, y, z);
    world_neighbor_changed(w, x, y + 1, z, changed, x, y, z);
    world_neighbor_changed(w, x, y, z - 1, changed, x, y, z);
    world_neighbor_changed(w, x, y, z + 1, changed, x, y, z);
    if (update_observers) observers_at(w, x, y, z, changed);
}

int world_get_height(World *w, int x, int z) {
    if (x < -30000000 || z < -30000000 || x >= 30000000 || z >= 30000000) return SEA_LEVEL + 1;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? c->height_map[((z & 15) << 4) | (x & 15)] : 0;
}

int world_get_top_solid_or_liquid(World *w, int x, int z) {
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    int y = chunk_top_filled_segment(c) + 16;
    while (y >= 0) {
        const Material *m = blk_material(chunk_get_state(c, x & 15, y - 1, z & 15));
        if (m->blocks_movement && m != &MAT_LEAVES) break;
        y--;
    }
    return y;
}

int world_get_biome(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 1;
    int b = c->biomes[((z & 15) << 4) | (x & 15)];
    if (b == 255) {
        b = w->generator ? gen_biome_at(w->generator, x, z) : 1;
        c->biomes[((z & 15) << 4) | (x & 15)] = (uint8_t)b;
    }
    return b;
}

/* ------------------------------------------------------------------ lighting */
/* Chunk.getBiome resolves a missing entry through the BiomeProvider, i.e. through the GenLayer stack - which has one
 * shared scratch arena (IntCache in vanilla) and cannot be entered from two threads at once. The chunk mesher runs
 * on the batcher threads and reads biomes for block tints, so every entry is resolved here, on the game thread,
 * before a build that could touch this chunk is queued. */
void world_ensure_biomes(World *w, Chunk *c) {
    if (!c || c->biomes_ready) return;
    c->biomes_ready = 1;
    int missing = 0;
    for (int i = 0; i < 256; i++) if (c->biomes[i] == 255) { missing = 1; break; }
    if (!missing) return;
    if (!w->generator) {
        for (int i = 0; i < 256; i++) if (c->biomes[i] == 255) c->biomes[i] = 1;
        return;
    }
    int ids[256];
    gen_provider_biomes(w->generator, c->cx << 4, c->cz << 4, 16, 16, ids);
    for (int lz = 0; lz < 16; lz++)
        for (int lx = 0; lx < 16; lx++) {
            int i = (lz << 4) | lx;
            if (c->biomes[i] == 255) c->biomes[i] = (uint8_t)ids[i];
        }
}

#if defined(__GNUC__) || defined(__clang__)
SC_NOINLINE
#endif
static int world_get_light_for_direct(World *w, LightType t, int x, int y, int z);

int world_get_light_for(World *w, LightType t, int x, int y, int z) {
    WorldSectionCache *sc = w->rendered || !g_chunk_cache_on ? tls_scache : NULL;
    if (sc) {
        int i = scache_index(sc, x, y, z);
        if (i >= 0) {
            uint8_t *slot = (t == LIGHT_SKY ? sc->sky : sc->blk) + i;
            if (*slot == 0xFF) *slot = (uint8_t)world_get_light_for_direct(w, t, x, y, z);
            return *slot;
        }
    }
    return world_get_light_for_direct(w, t, x, y, z);
}

static int world_get_light_for_direct(World *w, LightType t, int x, int y, int z) {
    if (y < 0) y = 0;
    if (!pos_valid(x, y, z)) return t == LIGHT_SKY ? 15 : 0;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return t == LIGHT_SKY ? 15 : 0;
    return chunk_get_light_for(w, c, t, x & 15, y, z & 15);
}

static void chunk_set_light_for(World *w, Chunk *c, LightType t, int x, int y, int z, int v);

void world_set_light_for(World *w, LightType t, int x, int y, int z, int v) {
    if (!pos_valid(x, y, z)) return;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return;
    chunk_set_light_for(w, c, t, x, y, z, v);
}

/* World.setLightFor once the chunk is found (x, y, z are world coordinates, valid) */
static void chunk_set_light_for(World *w, Chunk *c, LightType t, int x, int y, int z, int v) {
    ChunkSection *s = c->sections[y >> 4];
    if (!s) {
        s = c->sections[y >> 4] = new_section(w, y >> 4);
        world_generate_sky_light_map(w, c);
    }
    c->is_modified = 1;
    c->light_count++;
    if (t == LIGHT_SKY) { if (w->has_sky_light) set_nib(s->sky_light, SIDX(x & 15, y, z & 15), v); }
    else set_nib(s->block_light, SIDX(x & 15, y, z & 15), v);
    notify_light_set(w, x, y, z);
}

int world_can_see_sky(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? chunk_can_see_sky(c, x & 15, y, z & 15) : 0;
}

static int get_raw_light(World *w, int x, int y, int z, LightType t) {
    if (t == LIGHT_SKY && world_can_see_sky(w, x, y, z)) return 15;
    BState s = world_get_state(w, x, y, z);
    int lv = blk_light_value(s);
    int light = t == LIGHT_SKY ? 0 : lv;
    int op = blk_light_opacity(s);
    if (op >= 15 && lv > 0) op = 1;
    if (op < 1) op = 1;
    if (op >= 15) return 0;
    if (light >= 14) return light;
    static const Facing order[6] = {FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH, FACE_WEST, FACE_EAST};
    for (int i = 0; i < 6; i++) {
        Facing f = order[i];
        int v = world_get_light_for(w, t, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]) - op;
        if (v > light) light = v;
        if (light >= 14) return light;
    }
    return light;
}

/* ---- the flood on a window of chunks
 * Every position World.checkLightFor reads or writes lies within 18 blocks of its origin along each axis (an entry is
 * queued at most 17 away, and its raw light reads the six next to it), so within a window of 4x4 chunks. The window
 * resolves those chunks once per call and the reads and writes below go to them directly, each one the plain
 * accessor's code with the chunk already found: the same values in the same order, so the same flood. The chunks of
 * the area check (world_is_area_loaded's, made by the same lookups) are filled in first; the ring beyond it on first
 * use. Each cell is touched as world_get_chunk_if_loaded touches a chunk - its unload_queued cleared - the first
 * time an accessor that looks the chunk up reaches it, which is what the plain path does at its first lookup there.
 * SC_LIGHTWIN=0 is the plain path (a measuring arm). */
static int g_light_win_on = 1;

typedef struct LightWin {
    World *w;
    int cx0, cz0;           /* the window's corner chunk */
    Chunk *c[16];           /* [dz * 4 + dx] */
    uint8_t state[16];      /* 0 not looked up, 1 looked up (the area check), 2 touched */
} LightWin;

#if defined(__GNUC__) || defined(__clang__)
SC_NOINLINE
#endif
static Chunk *lw_touch(LightWin *lw, int i) {
    if (lw->state[i] == 0) lw->c[i] = chunk_find(lw->w, lw->cx0 + (i & 3), lw->cz0 + (i >> 2));
    lw->state[i] = 2;
    Chunk *c = lw->c[i];
    if (c && c->unload_queued) c->unload_queued = 0;
    return c;
}

/* the last area check's result on this thread (check_light_for_win) */
typedef struct LightWinMemo {
    const World *w;
    uint64_t epoch;
    int x0, z0, loaded;
    Chunk *c[16];
    uint8_t state[16];
} LightWinMemo;
static SC_THREAD_LOCAL LightWinMemo t_light_memo;

/* world_get_chunk_if_loaded(w, x >> 4, z >> 4); *out set when the column is outside the window */
static inline Chunk *lw_chunk(LightWin *lw, int x, int z, int *out) {
    unsigned dx = (unsigned)((x >> 4) - lw->cx0), dz = (unsigned)((z >> 4) - lw->cz0);
    if ((dx | dz) > 3) { *out = 1; return NULL; }
    int i = (int)(dz * 4 + dx);
    return lw->state[i] == 2 ? lw->c[i] : lw_touch(lw, i);
}

static int lw_get_light(LightWin *lw, LightType t, int x, int y, int z) {   /* world_get_light_for */
    if (y < 0) y = 0;
    if (!pos_valid(x, y, z)) return t == LIGHT_SKY ? 15 : 0;
    int out = 0;
    Chunk *c = lw_chunk(lw, x, z, &out);
    if (out) return world_get_light_for_direct(lw->w, t, x, y, z);
    if (!c) return t == LIGHT_SKY ? 15 : 0;
    return chunk_get_light_for(lw->w, c, t, x & 15, y, z & 15);
}

static BState lw_get_state(LightWin *lw, int x, int y, int z) {   /* world_get_state */
    if (!pos_valid(x, y, z)) return BS_AIR;
    int out = 0;
    Chunk *c = lw_chunk(lw, x, z, &out);
    if (out) return world_get_state_direct(lw->w, x, y, z);
    return c ? chunk_get_state(c, x & 15, y, z & 15) : BS_AIR;
}

static void lw_set_light(LightWin *lw, LightType t, int x, int y, int z, int v) {   /* world_set_light_for */
    if (!pos_valid(x, y, z)) return;
    int out = 0;
    Chunk *c = lw_chunk(lw, x, z, &out);
    if (out) { world_set_light_for(lw->w, t, x, y, z, v); return; }
    if (c) chunk_set_light_for(lw->w, c, t, x, y, z, v);
}

static int lw_raw_light(LightWin *lw, int x, int y, int z, LightType t) {   /* get_raw_light */
    if (t == LIGHT_SKY) {
        int out = 0;
        Chunk *c = lw_chunk(lw, x, z, &out);
        if (out ? world_can_see_sky(lw->w, x, y, z) : c && chunk_can_see_sky(c, x & 15, y, z & 15)) return 15;
    }
    BState s = lw_get_state(lw, x, y, z);
    int lv = blk_light_value(s);
    int light = t == LIGHT_SKY ? 0 : lv;
    int op = blk_light_opacity(s);
    if (op >= 15 && lv > 0) op = 1;
    if (op < 1) op = 1;
    if (op >= 15) return 0;
    if (light >= 14) return light;
    static const Facing order[6] = {FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH, FACE_WEST, FACE_EAST};
    for (int i = 0; i < 6; i++) {
        Facing f = order[i];
        int v = lw_get_light(lw, t, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]) - op;
        if (v > light) light = v;
        if (light >= 14) return light;
    }
    return light;
}

/* check_light_for on the window: the plain one below, line for line, with the window's accessors */
static int check_light_for_win(World *w, LightType t, int x0, int y0, int z0) {
    LightWin lw;
    lw.w = w;
    lw.cx0 = (x0 - 18) >> 4;
    lw.cz0 = (z0 - 18) >> 4;
    /* world_is_area_loaded(w, x0 - 17, y0 - 17, z0 - 17, x0 + 17, y0 + 17, z0 + 17). Its answer and the chunks it
     * found depend on the column and on which chunks are loaded, not on y: a run of checks down one column (a
     * height change's, Chunk.checkLight's) reuses the last call's while no chunk has come or gone since. */
    if (y0 + 17 < 0 || y0 - 17 >= 256) return 0;
    LightWinMemo *m = &t_light_memo;
    if (m->w != w || m->epoch != w->chunk_set_epoch || m->x0 != x0 || m->z0 != z0) {
        m->w = w; m->epoch = w->chunk_set_epoch; m->x0 = x0; m->z0 = z0;
        m->loaded = 1;
        memset(m->state, 0, sizeof m->state);
        for (int cx = (x0 - 17) >> 4; cx <= (x0 + 17) >> 4 && m->loaded; cx++)
            for (int cz = (z0 - 17) >> 4; cz <= (z0 + 17) >> 4; cz++) {
                Chunk *c = chunk_find(w, cx, cz);
                if (!c) { m->loaded = 0; break; }
                int i = (cz - lw.cz0) * 4 + (cx - lw.cx0);
                m->c[i] = c;
                m->state[i] = 1;
            }
    }
    if (!m->loaded) return 0;
    memcpy(lw.c, m->c, sizeof lw.c);
    memcpy(lw.state, m->state, sizeof lw.state);
    const int cap = LIGHT_UPDATE_CAP;
    if (!light_update_list) light_update_list = xmalloc(sizeof(int) * LIGHT_UPDATE_CAP);
    int *list = light_update_list;
    int head = 0, tail = 0;
    int cur = lw_get_light(&lw, t, x0, y0, z0);
    int raw = lw_raw_light(&lw, x0, y0, z0, t);
    if (raw > cur) {
        list[tail++] = 133152;
    } else if (raw < cur) {
        list[tail++] = 0x20820 | cur << 18;
        while (head < tail) {
            int e = list[head++];
            int x = (e & 63) - 32 + x0, y = (e >> 6 & 63) - 32 + y0, z = (e >> 12 & 63) - 32 + z0;
            int level = e >> 18 & 15;
            if (lw_get_light(&lw, t, x, y, z) != level) continue;
            lw_set_light(&lw, t, x, y, z, 0);
            if (level <= 0 || abs(x - x0) + abs(y - y0) + abs(z - z0) >= 17) continue;
            for (int f = 0; f < 6; f++) {
                int nx = x + FACE_DX[f], ny = y + FACE_DY[f], nz = z + FACE_DZ[f];
                int op = blk_light_opacity(lw_get_state(&lw, nx, ny, nz));
                if (op < 1) op = 1;
                if (lw_get_light(&lw, t, nx, ny, nz) != level - op || tail >= cap) continue;
                list[tail++] = (nx - x0 + 32) | (ny - y0 + 32) << 6 | (nz - z0 + 32) << 12 | (level - op) << 18;
            }
        }
        head = 0;
    }
    while (head < tail) {
        int e = list[head++];
        int x = (e & 63) - 32 + x0, y = (e >> 6 & 63) - 32 + y0, z = (e >> 12 & 63) - 32 + z0;
        int stored = lw_get_light(&lw, t, x, y, z);
        int want = lw_raw_light(&lw, x, y, z, t);
        if (want == stored) continue;
        lw_set_light(&lw, t, x, y, z, want);
        if (want <= stored) continue;
        if (abs(x - x0) + abs(y - y0) + abs(z - z0) >= 17 || tail >= cap - 6) continue;
#define ENQ(dx, dy, dz) list[tail++] = (x + (dx) - x0 + 32) + ((y + (dy) - y0 + 32) << 6) + ((z + (dz) - z0 + 32) << 12)
        if (lw_get_light(&lw, t, x - 1, y, z) < want) ENQ(-1, 0, 0);
        if (lw_get_light(&lw, t, x + 1, y, z) < want) ENQ(1, 0, 0);
        if (lw_get_light(&lw, t, x, y - 1, z) < want) ENQ(0, -1, 0);
        if (lw_get_light(&lw, t, x, y + 1, z) < want) ENQ(0, 1, 0);
        if (lw_get_light(&lw, t, x, y, z - 1) < want) ENQ(0, 0, -1);
        if (lw_get_light(&lw, t, x, y, z + 1) < want) ENQ(0, 0, 1);
#undef ENQ
    }
    return 1;
}

static int check_light_for(World *w, LightType t, int x0, int y0, int z0) {
    /* the window stands in for the plain accessors only where they read the chunks themselves: not inside a mesh
     * build, whose view and section cache answer them instead (no build relights, but the plain path is the rule) */
    if (g_light_win_on && (!w->rendered || (!tls_view && !tls_scache))) return check_light_for_win(w, t, x0, y0, z0);
    if (!world_is_area_loaded(w, x0 - 17, y0 - 17, z0 - 17, x0 + 17, y0 + 17, z0 + 17)) return 0;
    const int cap = LIGHT_UPDATE_CAP;
    if (!light_update_list) light_update_list = xmalloc(sizeof(int) * LIGHT_UPDATE_CAP);
    int head = 0, tail = 0;
    int cur = world_get_light_for(w, t, x0, y0, z0);
    int raw = get_raw_light(w, x0, y0, z0, t);
    if (raw > cur) {
        light_update_list[tail++] = 133152;
    } else if (raw < cur) {
        light_update_list[tail++] = 0x20820 | cur << 18;
        while (head < tail) {
            int e = light_update_list[head++];
            int x = (e & 63) - 32 + x0, y = (e >> 6 & 63) - 32 + y0, z = (e >> 12 & 63) - 32 + z0;
            int level = e >> 18 & 15;
            if (world_get_light_for(w, t, x, y, z) != level) continue;
            world_set_light_for(w, t, x, y, z, 0);
            if (level <= 0 || abs(x - x0) + abs(y - y0) + abs(z - z0) >= 17) continue;
            for (int f = 0; f < 6; f++) {
                int nx = x + FACE_DX[f], ny = y + FACE_DY[f], nz = z + FACE_DZ[f];
                int op = blk_light_opacity(world_get_state(w, nx, ny, nz));
                if (op < 1) op = 1;
                if (world_get_light_for(w, t, nx, ny, nz) != level - op || tail >= cap) continue;
                light_update_list[tail++] = (nx - x0 + 32) | (ny - y0 + 32) << 6 | (nz - z0 + 32) << 12 | (level - op) << 18;
            }
        }
        head = 0;
    }
    while (head < tail) {
        int e = light_update_list[head++];
        int x = (e & 63) - 32 + x0, y = (e >> 6 & 63) - 32 + y0, z = (e >> 12 & 63) - 32 + z0;
        int stored = world_get_light_for(w, t, x, y, z);
        int want = get_raw_light(w, x, y, z, t);
        if (want == stored) continue;
        world_set_light_for(w, t, x, y, z, want);
        if (want <= stored) continue;
        if (abs(x - x0) + abs(y - y0) + abs(z - z0) >= 17 || tail >= cap - 6) continue;
#define ENQ(dx, dy, dz) light_update_list[tail++] = (x + (dx) - x0 + 32) + ((y + (dy) - y0 + 32) << 6) + ((z + (dz) - z0 + 32) << 12)
        if (world_get_light_for(w, t, x - 1, y, z) < want) ENQ(-1, 0, 0);
        if (world_get_light_for(w, t, x + 1, y, z) < want) ENQ(1, 0, 0);
        if (world_get_light_for(w, t, x, y - 1, z) < want) ENQ(0, -1, 0);
        if (world_get_light_for(w, t, x, y + 1, z) < want) ENQ(0, 1, 0);
        if (world_get_light_for(w, t, x, y, z - 1) < want) ENQ(0, 0, -1);
        if (world_get_light_for(w, t, x, y, z + 1) < want) ENQ(0, 0, 1);
#undef ENQ
    }
    return 1;
}

int world_get_light_from_neighbors_for(World *w, LightType t, int x, int y, int z) {
    if (!w->has_sky_light && t == LIGHT_SKY) return 0;
    if (y < 0) y = 0;
    if (!pos_valid(x, y, z) || !is_block_loaded(w, x, z)) return t == LIGHT_SKY ? 15 : 0;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->cls->use_neighbor_brightness(b, s)) {
        int v = world_get_light_for(w, t, x, y + 1, z);
        int e = world_get_light_for(w, t, x + 1, y, z); if (e > v) v = e;
        e = world_get_light_for(w, t, x - 1, y, z); if (e > v) v = e;
        e = world_get_light_for(w, t, x, y, z + 1); if (e > v) v = e;
        e = world_get_light_for(w, t, x, y, z - 1); if (e > v) v = e;
        return v;
    }
    return world_get_light_for(w, t, x, y, z);
}

int world_get_combined_light(World *w, int x, int y, int z, int min_block_light) {
    int sky = world_get_light_from_neighbors_for(w, LIGHT_SKY, x, y, z);
    int blk = world_get_light_from_neighbors_for(w, LIGHT_BLOCK, x, y, z);
    if (blk < min_block_light) blk = min_block_light;
    return sky << 20 | blk << 4;
}

int world_get_light(World *w, int x, int y, int z, int check_neighbors) {
    if (x < -30000000 || z < -30000000 || x >= 30000000 || z >= 30000000) return 15;
    if (check_neighbors) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        if (b->cls->use_neighbor_brightness(b, s)) {
            int v = world_get_light(w, x, y + 1, z, 0);
            int e = world_get_light(w, x + 1, y, z, 0); if (e > v) v = e;
            e = world_get_light(w, x - 1, y, z, 0); if (e > v) v = e;
            e = world_get_light(w, x, y, z + 1, 0); if (e > v) v = e;
            e = world_get_light(w, x, y, z - 1, 0); if (e > v) v = e;
            return v;
        }
    }
    if (y < 0) return 0;
    if (y >= 256) y = 255;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 0;
    ChunkSection *s = c->sections[y >> 4];
    if (!s) return (w->has_sky_light && w->skylight_subtracted < 15) ? 15 - w->skylight_subtracted : 0;
    int sky = w->has_sky_light ? nib(s->sky_light, SIDX(x & 15, y, z & 15)) : 0;
    int blk = nib(s->block_light, SIDX(x & 15, y, z & 15));
    sky -= w->skylight_subtracted;
    return blk > sky ? blk : sky;
}

/* [luagui] a Lua dimension's provider functions, asked as the world asks (mods.h) */
int (*g_mods_provider_fn_hook)(struct World *w, int what, float partial, float *out);

float world_get_celestial_angle(World *w, float partial) {
    if (w->dimension == 1) return 0.0f;      /* WorldProviderEnd */
    if (w->dimension == -1) return 0.5f;     /* WorldProviderHell */
    float fn;
    if (w->dimension != 0 && g_mods_provider_fn_hook && g_mods_provider_fn_hook(w, 0, partial, &fn)) return fn;
    if (w->dimension != 0 && g_world_mod_dimension_hook) {
        /* a mod provider whose calculateCelestialAngle keeps the sun still (Twilight Forest's endless dusk) */
        int fixed = g_world_mod_dimension_hook(w->dimension, WORLD_DIM_CELESTIAL);
        if (fixed >= 0) return (float)fixed / 1000000.0f;
    }
    int i = (int)(w->info.world_time % 24000LL);
    float f = ((float)i + partial) / 24000.0f - 0.25f;
    if (f < 0.0f) f += 1.0f;
    if (f > 1.0f) f -= 1.0f;
    float f1 = 1.0f - (float)((cos((double)f * M_PI) + 1.0) / 2.0);
    return f + (f1 - f) / 3.0f;
}

static float rain_strength(World *w, float p) { return w->prev_rain_strength + (w->rain_strength - w->prev_rain_strength) * p; }
static float thunder_strength(World *w, float p) {
    return (w->prev_thunder_strength + (w->thunder_strength - w->prev_thunder_strength) * p) * rain_strength(w, p);
}

void world_calculate_skylight_subtracted(World *w, float partial) {
    float a = world_get_celestial_angle(w, partial);
    float f = 1.0f - (mh_cos(a * ((float)M_PI * 2)) * 2.0f + 0.5f);
    f = clampf(f, 0.0f, 1.0f);
    f = 1.0f - f;
    f = (float)((double)f * (1.0 - (double)(rain_strength(w, partial) * 5.0f) / 16.0));
    f = (float)((double)f * (1.0 - (double)(thunder_strength(w, partial) * 5.0f) / 16.0));
    f = 1.0f - f;
    w->skylight_subtracted = (int)(f * 11.0f);
}

float world_get_sun_brightness(World *w, float partial) {
    float a = world_get_celestial_angle(w, partial);
    float f = 1.0f - (mh_cos(a * ((float)M_PI * 2)) * 2.0f + 0.2f);
    f = clampf(f, 0.0f, 1.0f);
    f = 1.0f - f;
    f = (float)((double)f * (1.0 - (double)(rain_strength(w, partial) * 5.0f) / 16.0));
    f = (float)((double)f * (1.0 - (double)(thunder_strength(w, partial) * 5.0f) / 16.0));
    return f * 0.8f + 0.2f;
}

int world_get_moon_phase(World *w) {
    /* [luaevents] a mod provider's getMoonPhase (a Lua dimension's moon_phase) */
    float fn;
    if (w->dimension != 0 && w->dimension != -1 && w->dimension != 1 && g_mods_provider_fn_hook &&
        g_mods_provider_fn_hook(w, 1, 0.0f, &fn))
        return (int)fn & 7;
    if (w->dimension != 0 && w->dimension != -1 && w->dimension != 1 && g_world_mod_dimension_hook) {
        int m = g_world_mod_dimension_hook(w->dimension, WORLD_DIM_MOON);
        if (m >= 0) return m & 7;
    }
    return (int)((w->info.world_time / 24000LL % 8LL + 8LL) % 8LL);
}

/* ------------------------------------------------------------------ scheduled ticks (WorldServer) */
static int tick_cmp(const ScheduledTick *a, const ScheduledTick *b) {
    if (a->time != b->time) return a->time < b->time ? -1 : 1;
    if (a->priority != b->priority) return a->priority < b->priority ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static int tick_qsort_cmp(const void *a, const void *b) { return tick_cmp(a, b); }

/* [blocks] Block.isEqualTo: the same block, or one isAssociatedBlock names (BlockRedstoneDiode.isSameDiode: the
 * powered and unpowered repeater / comparator; BlockRedstoneTorch: lit and unlit torch) */
static int tick_block_equal(int a, int b) {
    if (a == b) return 1;
    int lo = a < b ? a : b, hi = a < b ? b : a;
    return hi == lo + 1 && (lo == 75 || lo == 93 || lo == 149);   /* unlit/lit torch, repeater, comparator */
}

/* WorldServer.pendingTickListEntriesHashSet. NextTickListEntry.equals is the position and Block.isEqualTo, which
 * tick_block_equal makes an equivalence (each id with itself, and the three lit/unlit pairs with each other), so a
 * key is the position and the lower id of its pair, and the set holds exactly one key per entry in w->ticks: an add
 * equal to a pending entry is refused (tick_add), and tickUpdates takes every due entry out of both at once. It
 * replaces a scan of every pending tick on each add, which was quadratic in the pending count - population schedules
 * a tick for every falling block and liquid it places, and those ran into the thousands while travelling (tick_add
 * was 8 % of the server thread there). Open addressing, linear probing, deletion by backward shift. */
typedef struct TickKey { int x, y, z, id; } TickKey;   /* id 0 (air, never scheduled) marks an empty slot */

static int tick_canon(int id) { return id == 76 || id == 94 || id == 150 ? id - 1 : id; }
static uint32_t tick_key_hash(int x, int y, int z, int id) {
    uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)z * 0x85EBCA77u ^ (uint32_t)y * 0xC2B2AE3Du ^ (uint32_t)id * 0x27D4EB2Fu;
    return h ^ (h >> 16);
}
static int tick_set_slot(const World *w, int x, int y, int z, int id) {   /* the key's slot, or the empty one it would go in */
    uint32_t mask = (uint32_t)w->tick_set_cap - 1, i = tick_key_hash(x, y, z, id) & mask;
    for (;; i = (i + 1) & mask) {
        const TickKey *k = &w->tick_set[i];
        if (!k->id || (k->x == x && k->y == y && k->z == z && k->id == id)) return (int)i;
    }
}
static int tick_set_has(const World *w, int x, int y, int z, int block_id) {
    if (!w->tick_set_count) return 0;
    return w->tick_set[tick_set_slot(w, x, y, z, tick_canon(block_id))].id != 0;
}
static void tick_set_add(World *w, int x, int y, int z, int block_id) {
    if ((w->tick_set_count + 1) * 2 > w->tick_set_cap) {
        TickKey *old = w->tick_set;
        int ocap = w->tick_set_cap;
        w->tick_set_cap = ocap ? ocap * 2 : 1024;
        w->tick_set = xcalloc((size_t)w->tick_set_cap, sizeof *w->tick_set);
        for (int i = 0; i < ocap; i++)
            if (old[i].id) w->tick_set[tick_set_slot(w, old[i].x, old[i].y, old[i].z, old[i].id)] = old[i];
        free(old);
    }
    int id = tick_canon(block_id);
    TickKey *k = &w->tick_set[tick_set_slot(w, x, y, z, id)];
    if (k->id) return;
    k->x = x; k->y = y; k->z = z; k->id = id;
    w->tick_set_count++;
}
static void tick_set_remove(World *w, int x, int y, int z, int block_id) {
    if (!w->tick_set_count) return;
    uint32_t mask = (uint32_t)w->tick_set_cap - 1, i = (uint32_t)tick_set_slot(w, x, y, z, tick_canon(block_id));
    if (!w->tick_set[i].id) return;
    w->tick_set[i].id = 0;
    w->tick_set_count--;
    /* backward shift: pull each later key of the run into the hole when its home slot does not lie after the hole */
    for (uint32_t j = (i + 1) & mask; w->tick_set[j].id; j = (j + 1) & mask) {
        const TickKey *k = &w->tick_set[j];
        uint32_t home = tick_key_hash(k->x, k->y, k->z, k->id) & mask;
        if (((j - home) & mask) >= ((j - i) & mask)) {
            w->tick_set[i] = *k;
            w->tick_set[j].id = 0;
            i = j;
        }
    }
}

/* WorldServer.isUpdateScheduled: the entry is in pendingTickListEntriesHashSet (NextTickListEntry.equals) */
int world_is_update_scheduled(World *w, int x, int y, int z, const Block *b) { return tick_set_has(w, x, y, z, b->id); }

void world_truncate_scheduled_ticks(World *w, int n) {
    if (n < 0) n = 0;
    for (int i = n; i < w->tick_count; i++) tick_set_remove(w, w->ticks[i].x, w->ticks[i].y, w->ticks[i].z, w->ticks[i].block_id);
    if (n < w->tick_count) w->tick_count = n;
}

/* [blocks] WorldServer.pendingTickListEntriesThisTick: the entries tickUpdates took this tick and has not run yet */
static SC_THREAD_LOCAL const World *g_run_world;   /* per thread: another thread's tickUpdates is not this one's */
static SC_THREAD_LOCAL const ScheduledTick *g_run;
static SC_THREAD_LOCAL int g_run_pos, g_run_count;

/* WorldServer.isBlockTickPending (BlockRedstoneDiode.updateState, BlockRedstoneComparator.onStateChange): only
 * entries of the batch tickUpdates is running that have not been ticked yet; false outside tickUpdates */
int world_is_block_tick_pending(World *w, int x, int y, int z, const Block *b) {
    if (w != g_run_world) return 0;
    for (int i = g_run_pos; i < g_run_count; i++) {
        const ScheduledTick *t = &g_run[i];
        if (t->x == x && t->y == y && t->z == z && tick_block_equal(b->id, t->block_id)) return 1;
    }
    return 0;
}

static void tick_add(World *w, int x, int y, int z, const Block *b, int delay, int priority) {
    if (tick_set_has(w, x, y, z, b->id)) return;          /* pendingTickListEntriesHashSet.contains */
    tick_set_add(w, x, y, z, b->id);
    if (w->tick_count == w->tick_cap) {
        w->tick_cap = w->tick_cap ? w->tick_cap * 2 : 256;
        w->ticks = xrealloc(w->ticks, sizeof(ScheduledTick) * (size_t)w->tick_cap);
    }
    ScheduledTick *t = &w->ticks[w->tick_count++];
    t->x = x; t->y = y; t->z = z;
    t->block_id = b->id;
    t->time = w->info.total_time + delay;
    t->priority = priority;
    t->order = w->tick_order++;
}

/* WorldServer.updateBlockTick: only when the block's chunk is loaded (World.isBlockLoaded: y 0..255); an entry equal
 * to one already pending (same position, Block.isEqualTo) is not added. Air (never scheduled here) is skipped. */
void world_schedule_update(World *w, int x, int y, int z, const Block *b, int delay, int priority) {
    if (b->material == &MAT_AIR) return;
    /* WorldServer.updateBlockTick under scheduledUpdatesAreImmediate (a population spring's immediateBlockTick): the
     * tick runs now, with the World's Random, when the 8-block area is loaded, and is dropped when it is not; fire
     * (requiresUpdates false) is scheduled a tick ahead instead */
    if (w->scheduled_updates_immediate) {
        if (b->id != ID_FIRE) {
            if (world_is_area_loaded(w, x - 8, y - 8, z - 8, x + 8, y + 8, z + 8)) {
                BState s = world_get_state(w, x, y, z);
                const Block *sb = bs_block(s);
                if (sb->material != &MAT_AIR && sb == b) sb->cls->update_tick(sb, w, x, y, z, s, &w->rand);
            }
            return;
        }
        delay = 1;
    }
    if (y < 0 || y >= 256 || !world_is_chunk_loaded(w, x >> 4, z >> 4)) return;
    tick_add(w, x, y, z, b, delay, priority);
}

void world_immediate_block_tick(World *w, int x, int y, int z, BState s, JRandom *rand) {
    const Block *b = bs_block(s);
    w->scheduled_updates_immediate = 1;
    b->cls->update_tick(b, w, x, y, z, s, rand);
    w->scheduled_updates_immediate = 0;
}

/* WorldServer.scheduleBlockUpdate: the chunk loader's TileTicks entries, added without the loaded check (the chunk
 * is not in the world yet while it is read) */
void world_schedule_block_update(World *w, int x, int y, int z, const Block *b, int delay, int priority) {
    if (b->material == &MAT_AIR) return;
    tick_add(w, x, y, z, b, delay, priority);
}

/* WorldServer.getPendingBlockUpdates(box, false): every pending tick with x in [x0, x1) and z in [z0, z1) (no test on
 * y) - first pendingTickListEntriesTreeSet's, in its order (NextTickListEntry.compareTo: the time, the priority, then
 * tickEntryID), then pendingTickListEntriesThisTick's: the entries of the batch tickUpdates is running (when this is
 * called from one of its ticks - a command block's /clone or /save-all) that it has not run yet, in the batch's order.
 * Copies, as the caller may schedule more; *out is malloc'd (NULL when there are none). */
int world_pending_ticks_in(World *w, int x0, int z0, int x1, int z1, ScheduledTick **out) {
    int n = 0, cap = 0;
    ScheduledTick *sel = NULL;
    for (int pass = 0; pass < 2; pass++) {
        const ScheduledTick *src = pass == 0 ? w->ticks : g_run;
        int from = pass == 0 ? 0 : g_run_pos, to = pass == 0 ? w->tick_count : g_run_count;
        if (pass == 1 && w != g_run_world) break;
        int first = n;
        for (int i = from; i < to; i++) {
            const ScheduledTick *t = &src[i];
            if (t->x < x0 || t->x >= x1 || t->z < z0 || t->z >= z1) continue;
            if (n == cap) {
                cap = cap ? cap * 2 : 64;
                sel = xrealloc(sel, sizeof(ScheduledTick) * (size_t)cap);
            }
            sel[n++] = *t;
        }
        /* w->ticks is kept in insertion order between two tickUpdates; the TreeSet iterates sorted */
        if (pass == 0 && n - first > 1) qsort(sel + first, (size_t)(n - first), sizeof *sel, tick_qsort_cmp);
    }
    *out = sel;
    return n;
}

/* WorldServer.getPendingBlockUpdates(chunk, false) for AnvilChunkLoader.writeChunkToNBT: x in [cx*16 - 2, cx*16 + 16)
 * and z likewise (the chunk plus the two block columns west and north of it, which the neighbouring chunk saves as
 * well), in world_pending_ticks_in's order */
int world_collect_ticks_for_chunk(World *w, int cx, int cz, Nbt *list) {
    ScheduledTick *sel;
    int n = world_pending_ticks_in(w, cx * 16 - 2, cz * 16 - 2, cx * 16 + 16, cz * 16 + 16, &sel);
    for (int k = 0; k < n; k++) {
        const ScheduledTick *t = &sel[k];
        Nbt *e = nbt_new(TAG_COMPOUND, NULL);
        char name[128];
        snprintf(name, sizeof name, "minecraft:%s", block_by_id(t->block_id)->name);
        nbt_set_string(e, "i", name);
        nbt_set_int(e, TAG_INT, "x", t->x);
        nbt_set_int(e, TAG_INT, "y", t->y);
        nbt_set_int(e, TAG_INT, "z", t->z);
        nbt_set_int(e, TAG_INT, "t", t->time - w->info.total_time);
        nbt_set_int(e, TAG_INT, "p", t->priority);
        nbt_add(list, e);
    }
    free(sel);
    return n;
}

static void tick_updates(World *w) {
    if (!w->tick_count) return;
    qsort(w->ticks, (size_t)w->tick_count, sizeof(ScheduledTick), tick_qsort_cmp);
    int due = 0;
    while (due < w->tick_count && due < 65536 && w->ticks[due].time <= w->info.total_time) due++;
    if (!due) return;
    ScheduledTick *run = xmalloc(sizeof(ScheduledTick) * (size_t)due);
    memcpy(run, w->ticks, sizeof(ScheduledTick) * (size_t)due);
    for (int i = 0; i < due; i++) tick_set_remove(w, run[i].x, run[i].y, run[i].z, run[i].block_id);
    memmove(w->ticks, w->ticks + due, sizeof(ScheduledTick) * (size_t)(w->tick_count - due));
    w->tick_count -= due;
    const World *prev_world = g_run_world;
    const ScheduledTick *prev_run = g_run;
    int prev_pos = g_run_pos, prev_count = g_run_count;
    g_run_world = w; g_run = run; g_run_count = due;
    for (int i = 0; i < due; i++) {
        ScheduledTick *t = &run[i];
        g_run_pos = i + 1;                                  /* iterator.remove() before the tick runs */
        if (!world_is_area_loaded(w, t->x, t->y, t->z, t->x, t->y, t->z)) {
            /* scheduleUpdate(pos, block, 0): updateBlockTick drops it again, the chunk is not loaded */
            world_schedule_update(w, t->x, t->y, t->z, block_by_id(t->block_id), 0, 0);
            continue;
        }
        BState s = world_get_state(w, t->x, t->y, t->z);
        const Block *b = bs_block(s);
        if (b->material != &MAT_AIR && tick_block_equal(b->id, t->block_id)) b->cls->update_tick(b, w, t->x, t->y, t->z, s, &w->rand);
    }
    g_run_world = prev_world; g_run = prev_run; g_run_pos = prev_pos; g_run_count = prev_count;
    free(run);
}

/* Chunk.getPrecipitationHeight (cached per column; reset by chunk_set_state like vanilla's -999): one above the
 * highest block that blocks movement or is a liquid, -1 for an empty column. */
int world_get_precipitation_height(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return world_get_height(w, x, z);
    int col = (x & 15) | (z & 15) << 4;
    if (c->precipitation_height[col] != -999) return c->precipitation_height[col];
    int top = -1;
    for (int s = CHUNK_SECTIONS - 1; s >= 0; s--) if (c->sections[s]) { top = s * 16; break; }
    int y = top + 15, found = -1;
    while (y > 0 && found == -1) {
        const Material *m = blk_material(chunk_get_state(c, x & 15, y, z & 15));
        if (!m->blocks_movement && !m->liquid) y--;
        else found = y + 1;
    }
    c->precipitation_height[col] = found;
    return found;
}

static int legacy_meta(BState s) { int id; return block_state_to_legacy(s, &id); }

/* Biome.getTemperature(pos) at the biome of the column */
static float temperature_at(World *w, int x, int y, int z) { return gen_biome_temperature_at(world_get_biome(w, x, z), x, y, z); }
static int is_water_material(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y, z)) == &MAT_WATER; }

/* World.canBlockFreeze(pos, noWaterAdj = true) (canBlockFreezeNoWater): still-level water below block light 10 in a
 * biome colder than 0.15 that is not enclosed by water on all four sides */
static int can_block_freeze_no_water(World *w, int x, int y, int z) {
    if (temperature_at(w, x, y, z) >= 0.15f) return 0;
    if (y < 0 || y >= 256 || world_get_light_for(w, LIGHT_BLOCK, x, y, z) >= 10) return 0;
    BState s = world_get_state(w, x, y, z);
    if ((BS_ID(s) != ID_WATER && BS_ID(s) != ID_FLOWING_WATER) || legacy_meta(s) != 0) return 0;   /* LEVEL == 0 */
    return !(is_water_material(w, x - 1, y, z) && is_water_material(w, x + 1, y, z) && is_water_material(w, x, y, z - 1) &&
             is_water_material(w, x, y, z + 1));
}

/* World.canSnowAt(pos, checkLight = true) */
static int can_snow_at(World *w, int x, int y, int z) {
    if (temperature_at(w, x, y, z) >= 0.15f) return 0;
    if (y < 0 || y >= 256 || world_get_light_for(w, LIGHT_BLOCK, x, y, z) >= 10) return 0;
    if (blk_material(world_get_state(w, x, y, z)) != &MAT_AIR) return 0;
    const Block *snow = block_by_id(ID_SNOW_LAYER);
    return snow->cls->can_place_at(snow, w, x, y, z);
}

/* Chunk.enqueueRelightChecks: eight 16-block columns per tick, 4096 in all, re-running World.checkLight over the
 * chunk's air blocks. queued_light_checks starts at 4096 (nothing queued) and only ChunkGeneratorHell resets it,
 * which is how the Nether - where Chunk.checkLight does nothing for want of sky light - gets lit at all. */
static void chunk_enqueue_relight_checks(World *w, Chunk *c) {
    if (c->queued_light_checks >= 4096) return;
    int bx = c->cx << 4, bz = c->cz << 4;
    for (int i = 0; i < 8; i++) {
        if (c->queued_light_checks >= 4096) return;
        int sy = c->queued_light_checks % 16;
        int lx = c->queued_light_checks / 16 % 16;
        int lz = c->queued_light_checks / 256;
        c->queued_light_checks++;
        for (int j = 0; j < 16; j++) {
            int y = (sy << 4) + j;
            int edge = j == 0 || j == 15 || lx == 0 || lx == 15 || lz == 0 || lz == 15;
            ChunkSection *s = c->sections[sy];
            if ((s || !edge) && (!s || blk_material(chunk_get_state(c, lx, y, lz)) != &MAT_AIR)) continue;
            int x = bx + lx, z = bz + lz;
            for (int f = 0; f < 6; f++) {
                int nx = x + FACE_DX[f], ny = y + FACE_DY[f], nz = z + FACE_DZ[f];
                if (blk_light_value(world_get_state(w, nx, ny, nz)) > 0) world_check_light(w, nx, ny, nz);
            }
            world_check_light(w, x, y, z);
        }
    }
}

void world_chunk_enqueue_relight_checks(World *w, Chunk *c) { chunk_enqueue_relight_checks(w, c); }

/* Chunk.onTick(false): first the deferred gap recheck (recheckGaps(isRemote): everything at once on the server, one
 * column a tick on a client), then a chunk whose terrain is populated but whose light never finished (checkLight
 * bails out when the surrounding area is not loaded, which happens constantly during cascading population) retries
 * every tick. */
/* The checkLight retry reads (and may write) blocks, light and the loaded state of the 5x5 chunks around c only:
 * its checks sit in c's columns, and World.checkLight's flood stops 17 blocks out. So when a retry failed without
 * writing anything, the next one - from the same state - would do exactly the same and fail again, until one of
 * those 25 chunks is loaded, unloaded or written to. The key records each one's load_id and light_count.
 *
 * Of a block, all it reads is the light opacity and the light value (World.getRawLight, Chunk.checkLight's
 * getLightOpacity and getLightValue) and whether its section exists (getTopFilledSegment), so a write that leaves
 * those as they were does not count (chunk_set_state). In a Twilight Forest canopy that matters: leaf random ticks
 * clear check_decay on a thousand leaves a second, and each of them used to send the 25 chunks around it through
 * a full retry that failed exactly as the last one had - around a twentieth of the server's thread. */
static void light_retry_key(World *w, const Chunk *c, uint64_t key[25]) {
    int i = 0;
    for (int dz = -2; dz <= 2; dz++)
        for (int dx = -2; dx <= 2; dx++) {
            const Chunk *n = world_get_chunk_if_loaded(w, c->cx + dx, c->cz + dz);
            key[i++] = n ? (uint64_t)n->load_id << 32 | n->light_count : 0;
        }
}

static void chunk_light_retry(World *w, Chunk *c) {
    uint64_t key[25];
    light_retry_key(w, c, key);
    if (c->light_retry_key && !memcmp(c->light_retry_key, key, sizeof key)) return;   /* same state: fails again */
    gen_chunk_check_light(w->generator, w, c);
    uint64_t after[25];
    if (!c->light_populated) {
        light_retry_key(w, c, after);
        if (!memcmp(after, key, sizeof key)) {   /* failed and wrote nothing: remember the state */
            if (!c->light_retry_key) c->light_retry_key = xmalloc(sizeof key);
            memcpy(c->light_retry_key, key, sizeof key);
            return;
        }
    }
    free(c->light_retry_key);
    c->light_retry_key = NULL;
}

static void chunk_on_tick(World *w, Chunk *c) {
    c->ticked = 1;
    if (c->needs_sky_recheck && w->has_sky_light) chunk_recheck_gaps(w, c, w->is_remote);
    if (!c->light_populated && c->terrain_populated && w->generator) chunk_light_retry(w, c);
}

void world_check_light_near(World *w, double px, double py, double pz) {
    int x = floor_i(px) + jr_next_int_n(&w->rand, 11) - 5;
    int y = floor_i(py) + jr_next_int_n(&w->rand, 11) - 5;
    int z = floor_i(pz) + jr_next_int_n(&w->rand, 11) - 5;
    world_check_light(w, x, y, z);
}

/* one chunk of WorldServer.updateBlocks: the relight step, Chunk.onTick, the thunder roll, then with chance 1/16 the
 * ice / snow / fillWithRain column (one update-LCG step), then randomTickSpeed LCG positions per ticking section */
static void random_tick_chunk(World *w, Chunk *c, int speed, int raining, int thundering) {
    chunk_enqueue_relight_checks(w, c);     /* "checkNextLight" */
    chunk_on_tick(w, c);                    /* "tickChunk" */
    lightning_weather_tick_chunk(w, c, raining, thundering);
    if (jr_next_int_n(&w->rand, 16) == 0) {   /* "iceandsnow" */
        w->update_lcg = (int32_t)((uint32_t)w->update_lcg * 3u + 1013904223u);
        int r = w->update_lcg >> 2;
        int x = c->cx * 16 + (r & 15), z = c->cz * 16 + (r >> 8 & 15);
        int y = world_get_precipitation_height(w, x, z);
        if (can_block_freeze_no_water(w, x, y - 1, z)) world_set_state(w, x, y - 1, z, block_by_id(ID_ICE)->default_state, SET_DEFAULT);
        if (raining && can_snow_at(w, x, y, z)) world_set_state(w, x, y, z, block_by_id(ID_SNOW_LAYER)->default_state, SET_DEFAULT);
        if (raining && gen_biome_can_rain(world_get_biome(w, x, z)) && BS_ID(world_get_state(w, x, y - 1, z)) == ID_CAULDRON)
            cauldron_fill_with_rain(w, x, y - 1, z);   /* Block.fillWithRain: only BlockCauldron overrides it */
    }
    if (speed <= 0) return;
    for (int si = 0; si < CHUNK_SECTIONS; si++) {
        ChunkSection *s = c->sections[si];
        if (!s || !s->tick_ref_count) continue;
        for (int k = 0; k < speed; k++) {
            w->update_lcg = (int32_t)((uint32_t)w->update_lcg * 3u + 1013904223u);
            int r = w->update_lcg >> 2;
            int lx = r & 15, lz = r >> 8 & 15, ly = r >> 16 & 15;
            uint16_t v = s->blocks[(ly << 8) | (lz << 4) | lx];
            if (!v) continue;
            BState st = block_state_from_legacy(v >> 4, v & 15);
            const Block *b = bs_block(st);
            if (b->flags & BF_TICKS_RANDOMLY)
                b->cls->random_tick(b, w, c->cx * 16 + lx, s->y_base + ly, c->cz * 16 + lz, st, &w->rand);
        }
    }
}

/* WorldServer.updateBlocks for the chunks around one point (a world nobody serves: the chunks within radius of it) */
void world_random_ticks(World *w, int pcx, int pcz, int radius) {
    int speed = gamerule_int(w, "randomTickSpeed", 3);
    int raining = (double)w->rain_strength > 0.2;                                  /* World.isRaining */
    int thundering = (double)(w->thunder_strength * w->rain_strength) > 0.9;       /* World.isThundering */
    for (int i = 0; i < w->chunk_hash_cap; i++) {
        for (Chunk *c = w->chunk_hash[i]; c; c = c->hash_next) {
            /* (Forge's getPersistentChunksIterableFor: a forced chunk ticks as one near a player does) */
            if ((abs(c->cx - pcx) > radius || abs(c->cz - pcz) > radius) && !(w->forced_count && world_chunk_forced(w, c->cx, c->cz))) {
                /* PlayerChunkMap.getChunkIterator hands out a chunk whose terrain is populated but whose light is
                 * not whatever its distance from the player, so its Chunk.onTick keeps retrying checkLight. Without
                 * this, chunks past the random-tick range kept their straight-down generateSkylightMap light (dark
                 * ravines and overhangs) until the player walked up to them. Only the light half is run here. */
                if (!c->light_populated && c->terrain_populated) {
                    chunk_enqueue_relight_checks(w, c);
                    chunk_on_tick(w, c);
                }
                continue;
            }
            random_tick_chunk(w, c, speed, raining, thundering);
        }
    }
}

void world_update_blocks_chunks(World *w, Chunk **chunks, int n, void (*between)(void)) {
    if (!strcmp(w->info.generator_name, "debug_all_block_states")) {
        for (int i = 0; i < n; i++) chunk_on_tick(w, chunks[i]);
        return;
    }
    int speed = gamerule_int(w, "randomTickSpeed", 3);
    int raining = (double)w->rain_strength > 0.2;
    int thundering = (double)(w->thunder_strength * w->rain_strength) > 0.9;
    for (int i = 0; i < n; i++) {
        if (i && between) between();
        random_tick_chunk(w, chunks[i], speed, raining, thundering);
    }
}

/* World.tick = World.updateWeather, the first thing WorldServer.tick does (super.tick()): before the sleep check,
 * the mob spawner and the chunk unloading, whose World.rand draws come after its timer draws */
void world_update_weather(World *w) {
    /* World.updateWeather returns at once for a provider without sky light: WorldProviderHell's and WorldProviderEnd's
     * init() never call WorldProvider.init, which is what sets hasSkyLight. Their strengths are what
     * calculateInitialWeather gave them when they were opened (world_initial_weather), for as long as they stay open,
     * and the previous strengths are never written either. */
    if (!w->has_sky_light) return;
    /* the clear-weather timer pins both timers to 1 or 2 so an active storm ends on the next decrement, and the
     * regular timers then run in the same tick (no else). Strengths step in double precision. */
    w->prev_rain_strength = w->rain_strength;
    w->prev_thunder_strength = w->thunder_strength;
    if (w->derived_from) {
        /* a WorldServerMulti with sky light (a mod's dimension): DerivedWorldInfo's getters are the overworld's and its
         * setters are empty, so of the timers only the draws are left; the strengths follow the overworld's flags */
        const WorldInfo *in = &w->derived_from->info;
        if (gamerule_int(w, "doWeatherCycle", 1)) {
            if (in->thunder_time <= 0) jr_next_int_n(&w->rand, in->thundering ? 12000 : 168000);
            if (in->rain_time <= 0) jr_next_int_n(&w->rand, in->raining ? 12000 : 168000);
        }
        w->thunder_strength = clampf((float)((double)w->thunder_strength + (in->thundering ? 0.01 : -0.01)), 0, 1);
        w->rain_strength = clampf((float)((double)w->rain_strength + (in->raining ? 0.01 : -0.01)), 0, 1);
        return;
    }
    {
        if (gamerule_int(w, "doWeatherCycle", 1)) {
            if (w->info.clear_weather_time > 0) {
                w->info.clear_weather_time--;
                w->info.thunder_time = w->info.thundering ? 1 : 2;
                w->info.rain_time = w->info.raining ? 1 : 2;
            }
            if (w->info.thunder_time <= 0) {
                w->info.thunder_time = w->info.thundering ? jr_next_int_n(&w->rand, 12000) + 3600 : jr_next_int_n(&w->rand, 168000) + 12000;
            } else if (--w->info.thunder_time <= 0) {
                w->info.thundering = !w->info.thundering;
            }
            if (w->info.rain_time <= 0) {
                w->info.rain_time = w->info.raining ? jr_next_int_n(&w->rand, 12000) + 12000 : jr_next_int_n(&w->rand, 168000) + 12000;
            } else if (--w->info.rain_time <= 0) {
                w->info.raining = !w->info.raining;
            }
        }
        w->thunder_strength = clampf((float)((double)w->thunder_strength + (w->info.thundering ? 0.01 : -0.01)), 0, 1);
        w->rain_strength = clampf((float)((double)w->rain_strength + (w->info.raining ? 0.01 : -0.01)), 0, 1);
    }
}

/* the rest of WorldServer.tick's clock: calculateSkylightSubtracted(1.0f) from the time as it was, then the clock moves,
 * then tickUpdates */
void world_tick_after_weather(World *w) {
    world_calculate_skylight_subtracted(w, 1.0f);
    /* DerivedWorldInfo.setWorldTotalTime / setWorldTime are empty: a WorldServerMulti cannot advance the clock,
     * the overworld does it for every dimension (the server copies the result across before this call). */
    if (!w->derived_from) {
        w->info.total_time++;
        if (gamerule_int(w, "doDaylightCycle", 1)) w->info.world_time++;
    }
    tick_updates(w);
}

void world_tick(World *w) {
    world_update_weather(w);
    world_tick_after_weather(w);
}

/* ------------------------------------------------------------------ redstone queries */
int world_get_strong_power(World *w, int x, int y, int z, Facing f) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->strong_power(b, s, w, x, y, z, f);
}

static int strong_power_all(World *w, int x, int y, int z) {
    static const Facing order[6] = {FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH, FACE_WEST, FACE_EAST};
    int n = 0;
    for (int i = 0; i < 6; i++) {
        Facing f = order[i];
        int v = world_get_strong_power(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], f);
        if (v > n) n = v;
        if (n >= 15) return n;
    }
    return n;
}

int world_get_redstone_power(World *w, int x, int y, int z, Facing f) {
    BState s = world_get_state(w, x, y, z);
    if (blk_is_normal_cube(s)) return strong_power_all(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->weak_power(b, s, w, x, y, z, f);
}

int world_is_side_powered(World *w, int x, int y, int z, Facing f) { return world_get_redstone_power(w, x, y, z, f) > 0; }

int world_is_block_powered(World *w, int x, int y, int z) {
    static const Facing order[6] = {FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH, FACE_WEST, FACE_EAST};
    for (int i = 0; i < 6; i++) {
        Facing f = order[i];
        if (world_get_redstone_power(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], f) > 0) return 1;
    }
    return 0;
}

int world_get_indirect_power(World *w, int x, int y, int z) {
    int n = 0;
    for (int f = 0; f < 6; f++) {
        int v = world_get_redstone_power(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], (Facing)f);
        if (v >= 15) return 15;
        if (v > n) n = v;
    }
    return n;
}

/* ------------------------------------------------------------------ the world border
 * net.minecraft.world.border.WorldBorder, one per World (world.h). The arithmetic is vanilla's to the cast: the
 * lerp fraction is a float division, the extents clamp to +-worldSize, and getDiameter turns a finished resize into
 * setTransition(endDiameter) - which tells the listener, so the server's SET_SIZE goes out the first time anybody
 * asks after the resize ended, exactly when vanilla's does. */
static void wb_defaults(WorldBorder *b, World *w) {
    memset(b, 0, sizeof *b);
    b->inited = 1;
    b->start_diameter = b->end_diameter = 6.0E7;
    b->world_size = 29999984;
    b->damage_amount = 0.2;
    b->damage_buffer = 5.0;
    b->warning_time = 15;
    b->warning_distance = 5;
    b->world = w;
    b->scale8 = w && w->dimension == -1;   /* WorldProviderHell.createWorldBorder */
}

/* WorldServer.init: the overworld's border from WorldInfo (level.dat's Border* keys, each one only when present).
 * WorldServerMulti.init does none of this - the other dimensions start from the constructor's values. */
static void wb_from_level(WorldBorder *b, World *w) {
    Nbt *d = w->info.raw ? nbt_get(w->info.raw, "Data") : NULL;
    if (!d) return;
    double size = nbt_double(d, "BorderSize", 6.0E7);
    int64_t lerp_time = nbt_int(d, "BorderSizeLerpTime", 0);
    double lerp_target = nbt_double(d, "BorderSizeLerpTarget", 6.0E7);
    b->center_x = nbt_double(d, "BorderCenterX", 0.0);
    b->center_z = nbt_double(d, "BorderCenterZ", 0.0);
    b->damage_amount = nbt_double(d, "BorderDamagePerBlock", 0.2);
    b->damage_buffer = nbt_double(d, "BorderSafeZone", 5.0);
    /* getInteger of the TAG_DOUBLE WorldInfo writes: NBTTagDouble.getInt is MathHelper.floor */
    b->warning_distance = (int)floor(nbt_double(d, "BorderWarningBlocks", 5.0));
    b->warning_time = (int)floor(nbt_double(d, "BorderWarningTime", 15.0));
    if (lerp_time > 0) wb_set_transition_lerp(b, size, lerp_target, lerp_time);
    else wb_set_transition(b, size);
}

void wb_init_default(WorldBorder *b, int nether) {
    wb_defaults(b, NULL);
    b->scale8 = nether;
}

WorldBorder *world_border(World *w) {
    WorldBorder *b = &w->border;
    if (!b->inited) {
        wb_defaults(b, w);
        if (!w->is_remote && w->dimension == 0 && !w->derived_from) wb_from_level(b, w);
    }
    return b;
}

static void wb_tell(WorldBorder *b, int what, double a, double v, int64_t l) {
    if (b->listener) b->listener(b->world, what, a, v, l);
}

double wb_center_x(const WorldBorder *b) { return b->scale8 ? b->center_x / 8.0 : b->center_x; }
double wb_center_z(const WorldBorder *b) { return b->scale8 ? b->center_z / 8.0 : b->center_z; }
double wb_target_size(const WorldBorder *b) { return b->end_diameter; }

int wb_status(const WorldBorder *b) {
    if (b->end_diameter < b->start_diameter) return WB_SHRINKING;
    if (b->end_diameter > b->start_diameter) return WB_GROWING;
    return WB_STATIONARY;
}

int wb_status_color(int status) {
    return status == WB_GROWING ? 4259712 : status == WB_SHRINKING ? 0xFF3030 : 2138367;
}

double wb_diameter(WorldBorder *b) {
    if (wb_status(b) != WB_STATIONARY) {
        double f = (double)((float)(util_wall_millis() - b->start_time) / (float)(b->end_time - b->start_time));
        if (f < 1.0) return b->start_diameter + (b->end_diameter - b->start_diameter) * f;
        wb_set_transition(b, b->end_diameter);
    }
    return b->start_diameter;
}

int64_t wb_time_until_target(WorldBorder *b) {
    return wb_status(b) == WB_STATIONARY ? 0 : b->end_time - util_wall_millis();
}

double wb_resize_speed(const WorldBorder *b) {
    if (b->end_time == b->start_time) return 0.0;
    return fabs(b->start_diameter - b->end_diameter) / (double)(b->end_time - b->start_time);
}

double wb_min_x(WorldBorder *b) {
    double d = wb_center_x(b) - wb_diameter(b) / 2.0;
    return d < (double)-b->world_size ? (double)-b->world_size : d;
}
double wb_min_z(WorldBorder *b) {
    double d = wb_center_z(b) - wb_diameter(b) / 2.0;
    return d < (double)-b->world_size ? (double)-b->world_size : d;
}
double wb_max_x(WorldBorder *b) {
    double d = wb_center_x(b) + wb_diameter(b) / 2.0;
    return d > (double)b->world_size ? (double)b->world_size : d;
}
double wb_max_z(WorldBorder *b) {
    double d = wb_center_z(b) + wb_diameter(b) / 2.0;
    return d > (double)b->world_size ? (double)b->world_size : d;
}

int wb_contains_block(WorldBorder *b, int x, int z) {
    return (double)(x + 1) > wb_min_x(b) && (double)x < wb_max_x(b) && (double)(z + 1) > wb_min_z(b) && (double)z < wb_max_z(b);
}

int wb_contains_chunk(WorldBorder *b, int cx, int cz) {
    /* ChunkPos.getXEnd is (x << 4) + 15 */
    return (double)((cx << 4) + 15) > wb_min_x(b) && (double)(cx << 4) < wb_max_x(b) &&
           (double)((cz << 4) + 15) > wb_min_z(b) && (double)(cz << 4) < wb_max_z(b);
}

int wb_contains_bb(WorldBorder *b, AABB bb) {
    return bb.maxX > wb_min_x(b) && bb.minX < wb_max_x(b) && bb.maxZ > wb_min_z(b) && bb.minZ < wb_max_z(b);
}

double wb_closest_distance(WorldBorder *b, double x, double z) {
    double d3 = z - wb_min_z(b), d4 = wb_max_z(b) - z, d5 = x - wb_min_x(b), d6 = wb_max_x(b) - x;
    double d = d5 < d6 ? d5 : d6;
    d = d < d3 ? d : d3;
    return d < d4 ? d : d4;
}

void wb_set_center(WorldBorder *b, double x, double z) {
    b->center_x = x;
    b->center_z = z;
    wb_tell(b, WB_CENTER, x, z, 0);
}

void wb_set_transition(WorldBorder *b, double size) {
    b->start_diameter = b->end_diameter = size;
    b->start_time = b->end_time = util_wall_millis();
    wb_tell(b, WB_SIZE, size, 0, 0);
}

void wb_set_transition_lerp(WorldBorder *b, double from, double to, int64_t ms) {
    b->start_diameter = from;
    b->end_diameter = to;
    b->start_time = util_wall_millis();
    b->end_time = b->start_time + ms;
    wb_tell(b, WB_LERP, from, to, ms);
}

void wb_set_damage_amount(WorldBorder *b, double v) { b->damage_amount = v; wb_tell(b, WB_DAMAGE_AMOUNT, v, 0, 0); }
void wb_set_damage_buffer(WorldBorder *b, double v) { b->damage_buffer = v; wb_tell(b, WB_DAMAGE_BUFFER, v, 0, 0); }
void wb_set_warning_time(WorldBorder *b, int v) { b->warning_time = v; wb_tell(b, WB_WARNING_TIME, v, 0, 0); }
void wb_set_warning_distance(WorldBorder *b, int v) { b->warning_distance = v; wb_tell(b, WB_WARNING_DISTANCE, v, 0, 0); }

void wb_apply(WorldBorder *b, int what, double a, double v, int64_t l) {
    switch (what) {
    case WB_SIZE: wb_set_transition(b, a); break;
    case WB_LERP: wb_set_transition_lerp(b, a, v, l); break;
    case WB_CENTER: wb_set_center(b, a, v); break;
    case WB_WARNING_TIME: wb_set_warning_time(b, (int)a); break;
    case WB_WARNING_DISTANCE: wb_set_warning_distance(b, (int)a); break;
    case WB_DAMAGE_AMOUNT: wb_set_damage_amount(b, a); break;
    case WB_DAMAGE_BUFFER: wb_set_damage_buffer(b, a); break;
    }
}

int world_inside_border(World *w, Entity *e) {
    WorldBorder *b = world_border(w);
    double x0 = wb_min_x(b), z0 = wb_min_z(b), x1 = wb_max_x(b), z1 = wb_max_z(b);
    if (e->outside_border) { x0 += 1.0; z0 += 1.0; x1 -= 1.0; z1 -= 1.0; }
    else { x0 -= 1.0; z0 -= 1.0; x1 += 1.0; z1 += 1.0; }
    return e->posX > x0 && e->posX < x1 && e->posZ > z0 && e->posZ < z1;
}

void world_spawn_point(World *w, int *x, int *y, int *z) {
    WorldInfo *in = w->derived_from ? &w->derived_from->info : &w->info;   /* DerivedWorldInfo.getSpawnX.. */
    *x = in->spawn_x; *y = in->spawn_y; *z = in->spawn_z;
    WorldBorder *b = world_border(w);
    if (!wb_contains_block(b, *x, *z)) {
        /* getHeight(new BlockPos(getCenterX(), 0.0, getCenterZ())): BlockPos floors the doubles */
        *x = floor_i(wb_center_x(b));
        *z = floor_i(wb_center_z(b));
        *y = world_get_height(w, *x, *z);
    }
}

int world_border_allows(World *w, int x, int z) {
    return w->is_remote || wb_contains_block(world_border(w), x, z);
}

/* ------------------------------------------------------------------ collision / ray tracing */
/* SC_COLLIDE=0 gathers the boxes block by block through world_get_state as before (a measuring arm);
 * SC_COLLIDE_CHECK=1 gathers every list both ways and logs any call whose lists differ. */
static int g_collide_fast = 1, g_collide_check = 0;

/* World.getCollisionBoxes' block half. A column's blocks are read from its chunk's sections directly - the chunk
 * looked up once, as world_get_state's first read in it would - and a block stored as air, or every block of a
 * section that does not exist, is passed over without the call: air's addCollisionBoxToList adds nothing anywhere
 * (block_collides_never), and nothing else happens for it. Every other block is asked as before, in the same order,
 * so the list is the same list. */
static void collision_blocks(World *w, Entity *e, AABB area, BoxList *out, int fast) {
    int x0 = floor_i(area.minX) - 1, x1 = ceil_i(area.maxX) + 1;
    int y0 = floor_i(area.minY) - 1, y1 = ceil_i(area.maxY) + 1;
    int z0 = floor_i(area.minZ) - 1, z1 = ceil_i(area.maxZ) + 1;
    /* the world border: an entity inside it (isInsideWorldBorder, with a block of slack by isOutsideBorder) meets
     * every block position the border excludes as stone, which is the whole of how the border stops anything.
     * isOutsideBorder is brought up to date on the way, for every block visited (as vanilla does it). */
    WorldBorder *wb = world_border(w);
    int was_outside = e && e->outside_border;
    int inside = e && world_inside_border(w, e);
    const Block *stone = block_by_id(1);
    /* WorldBorder.contains(BlockPos) per block, with the extents read once for the call */
    double bx0 = inside ? wb_min_x(wb) : 0, bx1 = inside ? wb_max_x(wb) : 0;
    double bz0 = inside ? wb_min_z(wb) : 0, bz1 = inside ? wb_max_z(wb) : 0;
    /* the plain accessors are what a mesh build's view and section cache stand in for; no build gathers boxes, but
     * the fast path is taken only where world_get_state reads the chunks itself */
    if (fast && w->rendered && (tls_view || tls_scache)) fast = 0;
    const Block *air = bs_block(BS_AIR);
    if (fast && !block_collides_never(air)) fast = 0;
    const Block *unit_last = NULL;
    int unit = 0;
    for (int x = x0; x < x1; x++) {
        for (int z = z0; z < z1; z++) {
            int edge_x = x == x0 || x == x1 - 1, edge_z = z == z0 || z == z1 - 1;
            if ((edge_x && edge_z) || !is_block_loaded(w, x, z)) continue;
            int walled = inside && !((double)(x + 1) > bx0 && (double)x < bx1 && (double)(z + 1) > bz0 && (double)z < bz1);
            int ytop = (edge_x || edge_z) ? y1 - 1 : y1;   /* the edge columns stop a block short */
            if (fast && !walled) {
                if (y0 < ytop && e && was_outside == inside) e->outside_border = !inside;
                /* world_get_state: positions outside the world are air without a look-up; the first one inside
                 * looks the chunk up (and so takes it off the unload queue) */
                int ya = y0 < 0 ? 0 : y0, yb = ytop > 256 ? 256 : ytop;
                if (ya >= yb || x < -30000000 || z < -30000000 || x >= 30000000 || z >= 30000000) continue;
                Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
                if (!c) continue;
                int lx = x & 15, lz = z & 15;
                for (int y = ya; y < yb; y++) {
                    const ChunkSection *sec = c->sections[y >> 4];
                    if (!sec) { y |= 15; continue; }   /* the rest of this section is air */
                    uint16_t v = sec->blocks[SIDX(lx, y, lz)];
                    if (!v) continue;
                    BState s = block_state_from_legacy(v >> 4, v & 15);
                    const Block *b = bs_block(s);
                    /* a whole-block box (stone, dirt, planks): the default calls' own box and test, made here */
                    if (b != unit_last) { unit_last = b; unit = block_collision_unit_cube(b); }
                    if (unit) block_add_box_if_intersects(x, y, z, area, out, aabb(0, 0, 0, 1, 1, 1));
                    else b->cls->add_collision_boxes(b, s, w, x, y, z, area, out);
                }
                continue;
            }
            for (int y = y0; y < ytop; y++) {
                if (e && was_outside == inside) e->outside_border = !inside;
                if (walled) { stone->cls->add_collision_boxes(stone, stone->default_state, w, x, y, z, area, out); continue; }
                BState s = world_get_state(w, x, y, z);
                const Block *b = bs_block(s);
                b->cls->add_collision_boxes(b, s, w, x, y, z, area, out);
            }
        }
    }
}

static int boxlists_equal(const BoxList *a, const BoxList *b) {
    if (a->count != b->count) return 0;
    for (int i = 0; i < a->count; i++)
        if (memcmp(&a->boxes[i], &b->boxes[i], sizeof(AABB))) return 0;
    return 1;
}

void world_get_collision_boxes(World *w, Entity *e, AABB area, BoxList *out) {
    Entity *saved_entity = g_block_collision_entity;   /* Block.addCollisionBoxToList receives the entity */
    g_block_collision_entity = e;
    if (g_collide_check) {
        BoxList plain = {0}, fast = {0};
        collision_blocks(w, e, area, &plain, 0);
        collision_blocks(w, e, area, &fast, 1);
        if (!boxlists_equal(&plain, &fast))
            log_warn("SC_COLLIDE_CHECK: %d boxes against %d at %.3f %.3f %.3f", fast.count, plain.count, area.minX, area.minY, area.minZ);
        for (int i = 0; i < plain.count; i++) boxlist_add(out, plain.boxes[i]);
        free(plain.boxes);
        free(fast.boxes);
    } else {
        collision_blocks(w, e, area, out, g_collide_fast);
    }
    g_block_collision_entity = saved_entity;
    entity_collect_collision_boxes(w, e, area, out);
}

int world_collides_with_any(World *w, Entity *e, AABB area) {
    BoxList l = {0};
    world_get_collision_boxes(w, e, area, &l);
    int hit = l.count > 0;
    free(l.boxes);
    return hit;
}

/* World.checkBlockCollision: any block that is not air in the box */
int world_check_block_collision(World *w, AABB bb) {
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++)
            for (int z = z0; z < z1; z++)
                if (blk_material(world_get_state(w, x, y, z)) != &MAT_AIR) return 1;
    return 0;
}

int world_is_material_in_bb(World *w, AABB bb, const Material *m) {
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++)
            for (int z = z0; z < z1; z++)
                if (blk_material(world_get_state(w, x, y, z)) == m) return 1;
    return 0;
}

int world_is_flammable_within(World *w, AABB bb) {
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    if (!world_is_area_loaded(w, x0, y0, z0, x1, y1, z1)) return 0;
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++)
            for (int z = z0; z < z1; z++) {
                int id = BS_ID(world_get_state(w, x, y, z));
                if (id == 51 || id == 10 || id == 11) return 1;
            }
    return 0;
}

static int block_ray_trace(World *w, int x, int y, int z, BState s, Vec3d from, Vec3d to, RayHit *hit) {
    const Block *b = bs_block(s);
    AABB bb = b->cls->bounding_box(b, s, w, x, y, z);
    Vec3d a = v3d(from.x - x, from.y - y, from.z - z), c = v3d(to.x - x, to.y - y, to.z - z);
    Vec3d p;
    Facing f;
    if (!aabb_intercept(bb, a, c, &p, &f)) return 0;
    hit->type = HIT_BLOCK;
    hit->x = x; hit->y = y; hit->z = z;
    hit->face = f;
    hit->hit = v3d(p.x + x, p.y + y, p.z + z);
    hit->entity = NULL;
    return 1;
}

RayHit world_ray_trace(World *w, Vec3d from, Vec3d to, int stop_on_liquid, int ignore_no_box, int return_last) {
    RayHit miss = {0};
    RayHit last = {0};
    miss.type = HIT_MISS;
    last.type = HIT_MISS;
    int have_last = 0;
    if (isnan(from.x) || isnan(from.y) || isnan(from.z) || isnan(to.x) || isnan(to.y) || isnan(to.z)) return miss;
    int ex = floor_i(to.x), ey = floor_i(to.y), ez = floor_i(to.z);
    int x = floor_i(from.x), y = floor_i(from.y), z = floor_i(from.z);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    AABB box;
    RayHit hit;
    if ((!ignore_no_box || b->cls->collision_box(b, s, w, x, y, z, &box)) && b->cls->can_collide_check(b, s, stop_on_liquid) &&
        block_ray_trace(w, x, y, z, s, from, to, &hit))
        return hit;
    int steps = 200;
    while (steps-- >= 0) {
        if (isnan(from.x) || isnan(from.y) || isnan(from.z)) return miss;
        if (x == ex && y == ey && z == ez) return return_last && have_last ? last : miss;
        int mx = 1, my = 1, mz = 1;
        double nx = 999.0, ny = 999.0, nz = 999.0;
        if (ex > x) nx = x + 1.0; else if (ex < x) nx = x + 0.0; else mx = 0;
        if (ey > y) ny = y + 1.0; else if (ey < y) ny = y + 0.0; else my = 0;
        if (ez > z) nz = z + 1.0; else if (ez < z) nz = z + 0.0; else mz = 0;
        double tx = 999.0, ty = 999.0, tz = 999.0;
        double dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;
        if (mx) tx = (nx - from.x) / dx;
        if (my) ty = (ny - from.y) / dy;
        if (mz) tz = (nz - from.z) / dz;
        if (tx == -0.0) tx = -1.0E-4;
        if (ty == -0.0) ty = -1.0E-4;
        if (tz == -0.0) tz = -1.0E-4;
        Facing face;
        if (tx < ty && tx < tz) {
            face = ex > x ? FACE_WEST : FACE_EAST;
            from = v3d(nx, from.y + dy * tx, from.z + dz * tx);
        } else if (ty < tz) {
            face = ey > y ? FACE_DOWN : FACE_UP;
            from = v3d(from.x + dx * ty, ny, from.z + dz * ty);
        } else {
            face = ez > z ? FACE_NORTH : FACE_SOUTH;
            from = v3d(from.x + dx * tz, from.y + dy * tz, nz);
        }
        x = floor_i(from.x) - (face == FACE_EAST);
        y = floor_i(from.y) - (face == FACE_UP);
        z = floor_i(from.z) - (face == FACE_SOUTH);
        s = world_get_state(w, x, y, z);
        b = bs_block(s);
        if (ignore_no_box && b->material != &MAT_PORTAL && !b->cls->collision_box(b, s, w, x, y, z, &box)) continue;
        if (b->cls->can_collide_check(b, s, stop_on_liquid)) {
            if (block_ray_trace(w, x, y, z, s, from, to, &hit)) return hit;
            continue;
        }
        last.type = HIT_MISS;
        last.x = x; last.y = y; last.z = z;
        last.face = face;
        last.hit = from;
        have_last = 1;
    }
    return return_last && have_last ? last : miss;
}

/* ------------------------------------------------------------------ misc */
void world_mark_render_dirty(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    if (w->on_block_change) {
        /* encode a range update as a special call with old == new == -1 */
        for (int cx = (x0 - 1) >> 4; cx <= (x1 + 1) >> 4; cx++)
            for (int cz = (z0 - 1) >> 4; cz <= (z1 + 1) >> 4; cz++) {
                Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
                if (!c) continue;
                for (int sy = (y0 - 1) >> 4; sy <= (y1 + 1) >> 4; sy++)
                    if (sy >= 0 && sy < CHUNK_SECTIONS) c->dirty_sections[sy] = 1;
            }
        w->render_dirty_gen++;
    }
}

/* WorldServer.addBlockEvent: queued (an equal BlockEventData already in the current queue is dropped) and run by
 * world_send_queued_block_events at the end of the world tick. A remote world (WorldClient, World.addBlockEvent)
 * runs the event at once, as SPacketBlockAction does. */
typedef struct BlockEventData { int x, y, z, block, id, param; } BlockEventData;

void world_add_block_event(World *w, int x, int y, int z, const Block *b, int id, int param) {
    if (!b) return;
    if (w->is_remote) {
        BState s = world_get_state(w, x, y, z);
        if (BS_ID(s) == b->id) b->cls->event_received(b, s, w, x, y, z, id, param);
        return;
    }
    int q = w->block_event_index;
    BlockEventData d = {x, y, z, b->id, id, param};
    for (int i = 0; i < w->block_event_count[q]; i++) {
        const BlockEventData *e = &w->block_events[q][i];
        if (e->x == x && e->y == y && e->z == z && e->block == d.block && e->id == id && e->param == param) return;
    }
    if (w->block_event_count[q] == w->block_event_cap[q]) {
        w->block_event_cap[q] = w->block_event_cap[q] ? w->block_event_cap[q] * 2 : 16;
        w->block_events[q] = xrealloc(w->block_events[q], sizeof(BlockEventData) * (size_t)w->block_event_cap[q]);
    }
    w->block_events[q][w->block_event_count[q]++] = d;
}

/* WorldServer.sendQueuedBlockEvents / fireBlockEvent: events added while a queue runs go to the other queue, which
 * runs next; an event whose block has changed since it was queued is skipped. An event the block accepts goes to
 * the players within 64 blocks as SPacketBlockAction (g_block_event_hook), which is what opens a chest's lid, plays
 * a note block's note and moves a piston on their clients. */
void (*g_block_event_hook)(World *w, int x, int y, int z, int block, int id, int param);
int (*g_block_break_progress_hook)(World *w, int breaker, int x, int y, int z, int progress);

void world_send_queued_block_events(World *w) {
    while (w->block_event_count[w->block_event_index] > 0) {
        int q = w->block_event_index;
        w->block_event_index ^= 1;
        for (int i = 0; i < w->block_event_count[q]; i++) {
            BlockEventData d = w->block_events[q][i];
            BState s = world_get_state(w, d.x, d.y, d.z);
            if (BS_ID(s) != d.block) continue;
            const Block *b = bs_block(s);
            if (b->cls->event_received(b, s, w, d.x, d.y, d.z, d.id, d.param) && g_block_event_hook)
                g_block_event_hook(w, d.x, d.y, d.z, d.block, d.id, d.param);
        }
        w->block_event_count[q] = 0;
    }
}

/* ------------------------------------------------------------------ SaveHandler: session lock and player files */
int world_session_lock(World *w) {
    if (!w || !w->dir[0] || w->read_only) return 0;
    int64_t t = util_wall_millis();
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)((uint64_t)t >> (56 - 8 * i));   /* DataOutputStream.writeLong */
    char path[1100];
    snprintf(path, sizeof path, "%s/session.lock", w->dir);
    if (!file_write(path, b, 8)) { log_warn("Failed to check session lock, aborting"); return 0; }
    w->session_lock_time = t;
    return 1;
}

int world_check_session_lock(World *w) {
    if (!w || !w->session_lock_time) return 1;
    char path[1100];
    snprintf(path, sizeof path, "%s/session.lock", w->dir);
    size_t len = 0;
    uint8_t *b = file_read(path, &len);
    if (!b || len < 8) {
        free(b);
        log_warn("Failed to check session lock, aborting");
        return 0;
    }
    uint64_t t = 0;
    for (int i = 0; i < 8; i++) t = t << 8 | b[i];
    free(b);
    if ((int64_t)t != w->session_lock_time) {
        log_warn("The save is being accessed from another location, aborting");
        return 0;
    }
    return 1;
}

/* CompressedStreamTools.writeCompressed on the chunk writer thread: the tag is serialised here (game thread), the
 * gzip and the write run in queue order behind the chunks, as the server thread does them outside the render
 * thread. Playerdata does not go through the queue - see world_write_player_data below. */
typedef struct { char path[1200]; uint8_t *raw; size_t len; int via_tmp; } NbtFileJob;

static void nbt_file_write(const char *path, uint8_t *raw, size_t len, int via_tmp) {
    size_t zn;
    uint8_t *z = gzip_compress(raw, len, &zn);
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int ok = z && file_write(via_tmp ? tmp : path, z, zn);
    if (ok && via_tmp) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) log_warn("could not write %s", path);
    free(z);
    free(raw);
}

static void nbt_file_job(void *arg) {
    NbtFileJob *j = arg;
    nbt_file_write(j->path, j->raw, j->len, j->via_tmp);
    free(j);
}

void world_write_nbt_file(const char *path, const Nbt *root, int via_tmp) {
    NbtFileJob *j = xcalloc(1, sizeof *j);
    snprintf(j->path, sizeof j->path, "%s", path);
    j->via_tmp = via_tmp;
    j->raw = nbt_serialize(root, &j->len);
    if (!j->raw) { free(j); return; }
    region_submit_job(nbt_file_job, j);
}

int world_write_player_data(World *w, const Nbt *player, const char *uuid) {
    if (!w || !w->dir[0] || w->read_only || !player || !uuid) return 0;
    char dir[1100], dat[1200];
    snprintf(dir, sizeof dir, "%s/playerdata", w->dir);
    dir_create(dir);
    snprintf(dat, sizeof dat, "%s/%s.dat", dir, uuid);
    /* SaveHandler.writePlayerData is synchronous, and has to be: a player who logs out and straight back in reads
     * this file off the disk, and a write still sitting in the writer thread's queue behind a few hundred chunks
     * would hand it the previous session's data - the wrong dimension, the wrong position, the wrong inventory.
     * It is under a kilobyte, gzipped on the caller's thread, which is the server's. */
    size_t len = 0;
    uint8_t *raw;
    if (datafix_mod_count()) {
        /* Forge's SaveHandler.writePlayerData: the mods' data versions beside DataVersion (datafix.h) */
        uint8_t *orig = nbt_serialize(player, &len);   /* a copy without item.c's nbt_clone (world_set_host_player) */
        Nbt *copy = orig ? nbt_parse(orig, len) : NULL;
        free(orig);
        if (!copy) return 0;
        datafix_write_versions(copy);
        raw = nbt_serialize(copy, &len);
        nbt_free(copy);
    } else raw = nbt_serialize(player, &len);
    if (!raw) return 0;
    nbt_file_write(dat, raw, len, 1);         /* <uuid>.dat.tmp, then renamed over <uuid>.dat */
    return 1;
}

Nbt *world_read_player_data(World *w, const char *uuid) {
    if (!w || !w->dir[0] || !uuid) return NULL;
    char path[1200];
    snprintf(path, sizeof path, "%s/playerdata/%s.dat", w->dir, uuid);
    Nbt *t = file_exists(path) ? nbt_load_gzip(path) : NULL;
    /* SaveHandler.readPlayerData: dataFixer.process(FixTypes.PLAYER, ...); an exception out of it is the catch that
     * logs "Failed to load player data" and reads nothing */
    if (t && !datafix_process(DF_PLAYER, t)) {
        log_warn("Failed to load player data for %s", uuid);
        nbt_free(t);
        t = NULL;
    }
    return t;
}

/* IntegratedPlayerList.writePlayerData (IntegratedPlayerList.java:23-28) keeps the host's compound as
 * hostPlayerData, and WorldServer.saveLevel hands it to SaveHandler.saveWorldInfoWithPlayer
 * (WorldServer.java:776), which writes it into level.dat as Data/Player - and that is where
 * PlayerList.readPlayerDataFromFile (PlayerList.java:256-267) reads the host back from. Every world a vanilla
 * client wrote keeps its single player there and nowhere else, so the tag has to be kept up to date as well as
 * read. WorldInfo.cloneNBTCompound falls back to the tag already held when it is handed none, which is what
 * leaving w->info.player alone does here. Takes a copy: the caller owns `player`. */
void world_set_host_player(World *w, const Nbt *player) {
    if (!w || !player || !w->info.raw) return;
    Nbt *d = nbt_get(w->info.raw, "Data");
    if (!d) return;
    /* serialise and parse back, as region.c does for a chunk's kept lists: a deep copy without reaching for
     * item.c's nbt_clone, which not every program that links world.c links */
    size_t n;
    uint8_t *raw = nbt_serialize(player, &n);
    Nbt *copy = raw ? nbt_parse(raw, n) : NULL;
    free(raw);
    if (!copy) return;
    free(copy->name);
    copy->name = xstrdup("Player");
    for (int i = 0; i < d->count; i++)
        if (d->children[i]->name && !strcmp(d->children[i]->name, "Player")) {
            nbt_free(d->children[i]);
            memmove(&d->children[i], &d->children[i + 1], sizeof(Nbt *) * (size_t)(d->count - i - 1));
            d->count--;
            break;
        }
    nbt_add(d, copy);
    w->info.player = copy;
}

/* ------------------------------------------------------------------ lifecycle */
/* [blocks] loot.c loot_set_world_dir (WorldServer.init's LootTableManager(<dir>/data/loot_tables)), installed by
 * item_init; NULL in programs without the loot code */
void (*g_world_dir_hook)(const char *save_dir);
/* WorldProvider.hasSkyLight, isSurfaceWorld and getFogColor by dimension number. The vanilla three are fixed; a mod
 * dimension's come from its definition (mods.h), which mods.c hands over through the hook - NULL in a build or a
 * test without the mod layer, where every dimension is a vanilla one. */
int (*g_world_mod_dimension_hook)(int dimension, int what);

int world_dimension_has_sky(int dimension) {
    if (dimension == 0) return 1;
    return g_world_mod_dimension_hook && g_world_mod_dimension_hook(dimension, WORLD_DIM_HAS_SKY) > 0;
}

int world_dimension_is_surface(int dimension) {
    if (dimension == 0) return 1;
    return g_world_mod_dimension_hook && g_world_mod_dimension_hook(dimension, WORLD_DIM_SURFACE) > 0;
}

int world_dimension_fog_color(int dimension) {
    return g_world_mod_dimension_hook ? g_world_mod_dimension_hook(dimension, WORLD_DIM_FOG) : -1;
}

/* gen.h gw_notify_neighbors_fn: World.notifyNeighborsRespectDebug(pos, block, false) for the generator's templates */
static void gen_notify_neighbors(World *w, int x, int y, int z, int block_id) {
    if (!strncmp(w->info.generator_name, "debug", 5)) return;   /* WorldType.DEBUG_ALL_BLOCK_STATES */
    if (block_id >= 0 && block_id < 4096 && BLOCKS[block_id]) world_notify_neighbors(w, x, y, z, BLOCKS[block_id], 0);
}

/* [blocks] gen.h gw_tile_mark_dirty_fn: TileEntity.markDirty of the tile entity at x/y/z, when there is one */
static void gen_tile_mark_dirty(World *w, int x, int y, int z) {
    if (!tile_get(w, x, y, z)) return;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != 0) world_update_comparator_output(w, x, y, z, bs_block(s));
}

/* gen.h gw_immediate_tick_fn: World.immediateBlockTick of a liquid's default state, for the generator's springs */
static void gen_immediate_tick(World *w, int x, int y, int z, int block_id, JRandom *rand) {
    world_immediate_block_tick(w, x, y, z, block_state_from_legacy(block_id, 0), rand);
}

/* ------------------------------------------------------------------ the open worlds
 * Every World that world_close may free is in this list from its making (world_alloc, or world_adopt for one built by
 * hand - the client's WorldClient) until world_close takes it out, so a second close of the same World - a caller
 * that freed a World someone else owned, which is how the server's test once crashed after server_stop had already
 * closed the server's own world - is caught by its pointer alone, before anything in the freed memory is read. A
 * few worlds are open at a time; the list is guarded by a spin lock because the server's thread opens the Nether
 * while the client's thread may be closing its WorldClient. */
static World **g_open_worlds;
static int g_open_world_count, g_open_world_cap;
static volatile int g_open_worlds_lock;

static void open_worlds_lock(void) { while (sc_atomic_exchange_n(&g_open_worlds_lock, 1, SC_ATOMIC_ACQUIRE)) {} }
static void open_worlds_unlock(void) { sc_atomic_store_n(&g_open_worlds_lock, 0, SC_ATOMIC_RELEASE); }

void world_adopt(World *w) {
    if (!w) return;
    open_worlds_lock();
    if (g_open_world_count == g_open_world_cap) {
        g_open_world_cap = g_open_world_cap ? g_open_world_cap * 2 : 8;
        g_open_worlds = xrealloc(g_open_worlds, sizeof *g_open_worlds * (size_t)g_open_world_cap);
    }
    g_open_worlds[g_open_world_count++] = w;
    open_worlds_unlock();
}

int world_is_open(const World *w) {
    int found = 0;
    open_worlds_lock();
    for (int i = 0; i < g_open_world_count && !found; i++) found = g_open_worlds[i] == w;
    open_worlds_unlock();
    return found;
}

/* takes w out of the list; 0 when it was not in it */
static int world_disown(const World *w) {
    int found = 0;
    open_worlds_lock();
    for (int i = 0; i < g_open_world_count; i++)
        if (g_open_worlds[i] == w) { g_open_worlds[i] = g_open_worlds[--g_open_world_count]; found = 1; break; }
    open_worlds_unlock();
    return found;
}

static World *world_alloc(const char *dir, int dimension) {
    gw_notify_neighbors_fn = gen_notify_neighbors;
    gw_tile_mark_dirty_fn = gen_tile_mark_dirty;
    gw_immediate_tick_fn = gen_immediate_tick;
    static int switches_read;
    if (!switches_read) {
        switches_read = 1;
        const char *e = getenv("SC_CHUNKCACHE");
        if (e) g_chunk_cache_on = atoi(e) != 0;
        e = getenv("SC_LIGHTWIN");
        if (e) g_light_win_on = atoi(e) != 0;
        e = getenv("SC_COLLIDE");
        if (e) g_collide_fast = atoi(e) != 0;
        e = getenv("SC_OBSERVER_SKIP");
        if (e) g_observer_skip = atoi(e) != 0;
        e = getenv("SC_AREACACHE");
        if (e) g_area_cache = atoi(e) != 0;
        g_observer_check = getenv("SC_OBSERVER_CHECK") != NULL;
        g_collide_check = getenv("SC_COLLIDE_CHECK") != NULL;
        e = getenv("SC_LIGHTPREFILL");
        if (e) g_light_prefill = atoi(e) != 0;
    }
    World *w = xcalloc(1, sizeof *w);
    world_adopt(w);
    snprintf(w->dir, sizeof w->dir, "%s", dir ? dir : "");
    if (w->dir[0] && g_world_dir_hook) g_world_dir_hook(w->dir);   /* [blocks] per-world loot tables */
    w->dimension = dimension;
    w->has_sky_light = world_dimension_has_sky(dimension);
    jr_seed(&w->rand, (int64_t)time(NULL));
    w->update_lcg = jr_next_int(&w->rand);
    return w;
}


World *world_open(const char *dir, int dimension) {
    region_prewarm();
    gen_prewarm();          /* nothing lazily initialised in the generator may first run on a worker */
    World *w = world_alloc(dir, dimension);
    if (!world_load_info(dir, &w->info)) {
        /* SaveHandler.loadWorldInfo: no level.dat (nor level.dat_old) is simply no world yet - the caller is about to
         * create one (--new-world, a new single-player world, a dedicated server's first start) - and returns null
         * quietly; only a file that is there and cannot be read is worth a warning */
        char ld[1100], lo[1100];
        snprintf(ld, sizeof ld, "%s/level.dat", dir ? dir : "");
        snprintf(lo, sizeof lo, "%s/level.dat_old", dir ? dir : "");
        if (file_exists(ld) || file_exists(lo)) log_warn("no readable level.dat in %s", dir);
        world_disown(w);
        free(w);
        return NULL;
    }
    if (!block_ids_build(w)) {
        world_block_ids_free(w);
        nbt_free(w->info.raw);
        world_disown(w);
        free(w);
        return NULL;
    }
    /* AnvilSaveHandler.getChunkLoader: new File(worldDir, "DIM-1" / "DIM1").mkdirs() as the dimension is opened.
     * Without it the first chunk save finds no <world>/DIM-1/region to write into. */
    if (dimension != 0 && dir && dir[0]) {
        char dd[1200];
        snprintf(dd, sizeof dd, "%s/DIM%d", dir, dimension);
        dir_create_all(dd);
    }
    world_initial_weather(w);
    w->generator = gen_create(w->info.generator_name, w->info.generator_options, w->info.seed, dimension, w->info.map_features);
    world_calculate_skylight_subtracted(w, 1.0f);
    world_border(w);   /* WorldServer.init: the overworld's border from level.dat, its resize timed from now */
    if (g_world_portal_load_hook) g_world_portal_load_hook(w);   /* portal.h: a save's portals, when it has any */
    log_info("opened world '%s' (seed %lld, generator %s)", w->info.level_name, (long long)w->info.seed, w->info.generator_name);
    return w;
}

/* World.calculateInitialWeather, from the WorldServer constructor: full rain when WorldInfo says it rains, and full
 * thunder only when it also rains. The previous strengths are Java's 0 - which only a world without sky light keeps
 * (World.updateWeather never writes them there), so one with sky light starts with them equal, as its first
 * updateWeather leaves them. A WorldServerMulti reads the flags through DerivedWorldInfo: the overworld's. */
void world_initial_weather(World *w) {
    const WorldInfo *in = w->derived_from ? &w->derived_from->info : &w->info;
    w->rain_strength = in->raining ? 1.0f : 0.0f;
    w->thunder_strength = in->raining && in->thundering ? 1.0f : 0.0f;
    w->prev_rain_strength = w->has_sky_light ? w->rain_strength : 0.0f;
    w->prev_thunder_strength = w->has_sky_light ? w->thunder_strength : 0.0f;
}

World *g_world_creating;   /* world.h */
/* WorldServerMulti: a dimension that reads the overworld's WorldInfo (DerivedWorldInfo) is opened from that
 * WorldInfo rather than from level.dat - which a world created a moment ago may not have on disk yet. The copy
 * of the level.dat root it keeps is its own; it never writes it (World.derived_from). */
World *world_open_from(const char *dir, int dimension, const World *base) {
    if (!base || !base->info.raw) return world_open(dir, dimension);
    size_t n;
    uint8_t *raw = nbt_serialize(base->info.raw, &n);
    Nbt *root = raw ? nbt_parse(raw, n) : NULL;
    free(raw);
    if (!root) return world_open(dir, dimension);
    region_prewarm();
    gen_prewarm();
    World *w = world_alloc(dir, dimension);
    if (!info_from_nbt(&w->info, root)) { nbt_free(root); world_disown(w); free(w); return NULL; }
    if (!block_ids_build(w)) { world_block_ids_free(w); nbt_free(root); world_disown(w); free(w); return NULL; }
    if (dimension != 0 && dir && dir[0]) {
        char dd[1200];
        snprintf(dd, sizeof dd, "%s/DIM%d", dir, dimension);
        dir_create_all(dd);
    }
    world_initial_weather(w);
    w->generator = gen_create(w->info.generator_name, w->info.generator_options, w->info.seed, dimension, w->info.map_features);
    world_calculate_skylight_subtracted(w, 1.0f);
    if (g_world_portal_load_hook) g_world_portal_load_hook(w);
    log_info("opened dimension %d of '%s' (seed %lld, generator %s)", dimension, w->info.level_name, (long long)w->info.seed, w->info.generator_name);
    return w;
}

/* WorldInfo(WorldSettings) + WorldServer.initialize: spawn search, then the bonus chest when asked for.
 * Hardcore locks the difficulty at hard, as vanilla does. */
World *world_create_with(const char *dir, const char *name, const WorldSettings *ws) {
    dir_create(dir);
    World *w = world_alloc(dir, 0);
    block_ids_build(w);             /* a new world numbers its blocks as the engine does */
    copy_str(w->info.level_name, sizeof w->info.level_name, name);
    w->info.seed = ws->seed;
    w->info.game_type = ws->game_type;
    w->info.hardcore = ws->hardcore;
    w->info.allow_commands = ws->allow_commands;
    w->info.map_features = ws->map_features;
    w->info.difficulty = ws->hardcore ? 3 : 2;
    if (ws->hardcore) w->info.difficulty_locked = 1;
    copy_str(w->info.generator_name, sizeof w->info.generator_name, ws->generator ? ws->generator : "default");
    copy_str(w->info.generator_options, sizeof w->info.generator_options, ws->generator_options ? ws->generator_options : "");
    w->info.spawn_y = 64;
    w->generator = gen_create(w->info.generator_name, w->info.generator_options, ws->seed, 0, w->info.map_features);
    World *outer = g_world_creating;
    g_world_creating = w;
    gen_find_spawn(w->generator, w, &w->info.spawn_x, &w->info.spawn_y, &w->info.spawn_z);
    if (ws->bonus_chest) gen_create_bonus_chest(w);
    g_world_creating = outer;
    w->info.initialized = 1;        /* WorldServer.initialize's worldInfo.setServerInitialized(true) */
    save_level_dat(w);
    return w;
}

World *world_create(const char *dir, const char *name, int64_t seed, int game_type, const char *generator) {
    WorldSettings ws = {seed, game_type, 0, game_type == 1, 1, 0, generator, ""};
    return world_create_with(dir, name, &ws);
}

void world_save_all(World *w) {
    /* WorldServer.saveAllChunks -> saveLevel -> checkSessionLock: another game took the world over, nothing is saved
     * (MinecraftServer.saveAllWorlds only logs the MinecraftException) */
    if (!world_check_session_lock(w)) return;
    double t0 = plat_time();
    mark_entity_chunks(w);
    int n, saved = 0;
    Chunk **list = chunks_snapshot(w, &n);
    for (int i = 0; i < n; i++)
        if (chunk_needs_saving(list[i])) { chunk_save(w, list[i]); saved++; }
    free(list);
    if (saved && getenv("SC_TIMELOG"))
        log_info("save: dimension %d: %d of %d chunks serialised and queued in %.0f ms, %d writes waiting", w->dimension,
                 saved, n, (plat_time() - t0) * 1e3, region_pending_saves());
    dragon_fight_save(w);           /* DragonFightManager state into level.dat */
    save_level_dat(w);
    structs_file_writer = world_write_nbt_file;
    structs_save_data(w->generator, w);     /* WorldServer.saveLevel: mapStorage.saveAllData() (structure starts) */
    if (g_mods_world_hook) g_mods_world_hook(w, 1);   /* WorldEvent.Save: the mods' saved data */
    if (w->portals && g_world_portal_save_hook) g_world_portal_save_hook(w);   /* portal.h */
}

/* Autosave without the frame hitch of writing every loaded chunk at once: continues where the last call stopped and
 * gives up after budget_seconds (AnvilChunkLoader's write queue does the same job on the vanilla server thread).
 * Returns the number of chunks written; level.dat is written on the pass that completes the sweep. */
int world_save_incremental(World *w, double budget_seconds) {
    if (!w->dir[0] || w->read_only || w->chunk_hash_cap <= 0) return 0;
    if (w->save_cursor <= 0) {
        if (!world_check_session_lock(w)) return 0;   /* saveAllChunks: the lock is checked before anything is written */
        mark_entity_chunks(w);
        w->save_cursor = 0;
    }
    double t0 = plat_time();
    int saved = 0;
    while (w->save_cursor < w->chunk_hash_cap) {
        /* the bucket's chunks, then their saves (a save may run mods' code that loads a chunk: see chunks_snapshot) */
        Chunk *bucket[64];
        int n = 0;
        for (Chunk *c = w->chunk_hash[w->save_cursor]; c && n < 64; c = c->hash_next)
            if (chunk_needs_saving(c)) bucket[n++] = c;
        for (int i = 0; i < n; i++) { chunk_save(w, bucket[i]); saved++; }
        w->save_cursor++;
        if (plat_time() - t0 >= budget_seconds) return saved;
    }
    w->save_cursor = 0;             /* sweep complete */
    dragon_fight_save(w);
    save_level_dat(w);
    structs_file_writer = world_write_nbt_file;
    structs_save_data(w->generator, w);
    if (w->portals && g_world_portal_save_hook) g_world_portal_save_hook(w);
    return saved;
}

/* portal.h: a world's portals read from its save as it opens (set at start-up: portal_init), written with it, and
 * freed with it (set with the first portal set made) */
void (*g_world_portal_load_hook)(World *w);
void (*g_world_portal_save_hook)(World *w);
void (*g_world_portals_free_hook)(World *w);
/* mods.h: a world is going away (the mods' tile entities in it are forgotten); NULL without the mod layer */
void (*g_mods_world_closed_hook)(World *w);
/* mods.h: WorldEvent.Load / Save / Unload (0, 1, 2); NULL without the mod layer */
void (*g_mods_world_hook)(World *w, int what);

/* [blocks] blocks_redstone.c: forget the per-World block data (torch burnout lists, tile entity runtime fields) */
void (*g_blocks_world_closed_hook)(World *w);

void world_close(World *w) {
    if (!w) return;
    /* closed already (or never one of ours): touching it would read freed memory */
    if (!world_disown(w)) { log_warn("world_close: %p is not an open world - closed twice?", (void *)w); return; }
    world_save_all(w);
    if (g_blocks_world_closed_hook) g_blocks_world_closed_hook(w);
    if (g_mods_world_hook) g_mods_world_hook(w, 2);
    if (g_mods_world_closed_hook) g_mods_world_closed_hook(w);
    /* chunks_shutdown has stopped the batcher by now (and a program without a renderer never started one), so the
     * chunks whose unload was held over can go too - all of them, since chunks_shutdown dropped every render ref */
    for (int i = 0; i < g_pending_free_count; i++) chunk_free(g_pending_free[i]);
    g_pending_free_count = 0;
    retired_free_all();
    for (int i = 0; i < w->chunk_hash_cap; i++) {
        Chunk *c = w->chunk_hash[i];
        while (c) { Chunk *n = c->hash_next; chunk_free(c); c = n; }
    }
    free(w->chunk_hash);
    free(w->forced);
    if (w->dropped) { jls_free(w->dropped); free(w->dropped); }
    if (w->loaded_order) { free(w->loaded_order->key); free(w->loaded_order); }
    free(w->ticks);
    free(w->tick_set);
    if (w->nav_cache) { free(w->nav_cache->v); free(w->nav_cache); }
    free(w->block_events[0]);
    free(w->block_events[1]);
    free(w->teleporter.cache);
    if (w->portals && g_world_portals_free_hook) g_world_portals_free_hook(w);
    gen_destroy(w->generator);
    nbt_free(w->info.raw);
    free(w->rule_cache);
    gamerules_changed();    /* (a World allocated where this one was must not find its parsed rules) */
    world_block_ids_free(w);
    double t0 = plat_time();
    int pending = region_pending_saves();
    region_close_all();
    if (pending && getenv("SC_TIMELOG"))
        log_info("save: %d queued writes finished %.0f ms after the world was closed", pending, (plat_time() - t0) * 1e3);
    free(w);
}
