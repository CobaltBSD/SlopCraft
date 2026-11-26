/* spawner.c - WorldEntitySpawner (natural spawning around players, chunk-generation animal spawning), Biome spawn
 * lists, EntitySpawnPlacementRegistry, and structure mob placement for world generation. */
#include "entity_internal.h"
#include "gen.h"
#include "gen_biome.h"   /* ChunkGenerator.sea_level */
#include "mods.h"        /* g_mods_possible_creatures_hook */
#include "mods_reg.h"    /* the Lua mods' biomes and EntityRegistry.addSpawn */
#include "server.h"      /* g_server: a dedicated server's spawn-monsters / spawn-animals / spawn-npcs */
#include "server_internal.h"

/* placement: EntitySpawnPlacementRegistry's type when a mod's list gave it (1 in water, 0 on the ground), -1 for the
 * engine's own table (entity_spawn_placement) */
/* orig: the entry's index in the list it came from (canCreatureTypeSpawnHere's identity, below), -1 for one a
 * WorldEvent.PotentialSpawns listener added [luaevents] */
typedef struct { const char *name; int weight, min, max, placement, orig; } SpawnEntry;
#define SPAWN_LIST_MAX 32
/* source: which List object this is, for canCreatureTypeSpawnHere's list.contains(entry), which compares
 * Biome.SpawnListEntry objects by identity - every Biome instance (and structure generator) builds its own. A biome
 * list is its biome id; the structure lists are negative; a mod's list compares by name (its objects are Java's). */
enum { SRC_FORTRESS = -1, SRC_SWAMP_HUT = -2, SRC_MONUMENT = -3, SRC_MOD = -1000 };
typedef struct { SpawnEntry e[SPAWN_LIST_MAX]; int n; int source; } SpawnList;

static void add(SpawnList *l, const char *name, int weight, int min, int max) {
    if (l->n >= SPAWN_LIST_MAX) return;
    l->e[l->n].name = name; l->e[l->n].weight = weight; l->e[l->n].min = min; l->e[l->n].max = max;
    l->e[l->n].placement = -1;
    l->e[l->n].orig = l->n;   /* (renumbered once the list is whole: possible_creatures) */
    l->n++;
}

int (*g_mods_possible_creatures_hook)(World *w, int what, int cat, int x, int y, int z, ModSpawnEntry *out, int max,
                                      float *chance);

/* The mod's answer where the mod decides what spawns (mods.h): a dimension of a mod's own chunk generator, or a
 * biome a mod registered. 1 when out is the mod's list (what 0: WorldServer.getPossibleCreatures, 1: the biome's
 * Biome.getSpawnableList with *chance its getSpawningChance); 0 leaves the engine's vanilla tables. A vanilla
 * world without the Forge layer never gets past the first test. */
static int mod_spawn_list(World *w, int what, int cat, int x, int y, int z, SpawnList *out, float *chance) {
    if (!g_mods_possible_creatures_hook || !w) return 0;
    const ChunkGenerator *g = (const ChunkGenerator *)w->generator;
    if (!(g && g->kind == GEN_MOD) && !gen_biome_is_mod(world_get_biome(w, x, z))) return 0;
    ModSpawnEntry e[SPAWN_LIST_MAX];
    int n = g_mods_possible_creatures_hook(w, what, cat, x, y, z, e, SPAWN_LIST_MAX, chance);
    if (n < 0) return 0;
    memset(out, 0, sizeof *out);
    out->source = SRC_MOD;
    for (int i = 0; i < n && i < SPAWN_LIST_MAX; i++) {
        add(out, e[i].name, e[i].weight, e[i].min, e[i].max);
        out->e[out->n - 1].placement = e[i].placement;
    }
    return 1;
}
static void remove_named(SpawnList *l, const char *name) {
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->e[i].name, name)) { memmove(&l->e[i], &l->e[i + 1], sizeof(SpawnEntry) * (size_t)(l->n - i - 1)); l->n--; i--; }
}

/* Biome constructors: default lists then per-class changes. Mutated biomes (id >= 128) share their parent's class. */
/* ChunkGenerator*.getPossibleCreatures structure part: swamp huts, ocean monuments and nether fortresses replace the
 * biome's monster list entirely. Which one applies is the generator's question (structs_possible_creatures, gen.h):
 * the overworld's isSwampHut and, with useMonuments, isPositionInStructure; the Nether's isInsideStructure, or the
 * fortress's box over nether brick; nothing for the flat, End and debug generators. source names the list, as the
 * List object vanilla's canCreatureTypeSpawnHere compares with contains(). */
static void structure_monsters(const char *const *names, const int *weights, const int *mins, const int *maxs, int n, SpawnList *out, int source) {
    memset(out, 0, sizeof *out);
    out->source = source;
    for (int i = 0; i < n; i++) add(out, names[i], weights[i], mins[i], maxs[i]);
}


/* 1 if a structure list was written to out */
static int structure_spawn_list(World *w, int cat, int x, int y, int z, SpawnList *out) {
    if (cat != CAT_MONSTER) return 0;
    int which = structs_possible_creatures(w->generator, w, x, y, z);
    if (which == STRUCT_MOBS_FORTRESS) {
        /* ChunkGeneratorHell.getPossibleCreatures: MapGenNetherBridge.getSpawnList */
        static const char *const names[] = {"blaze", "zombie_pigman", "wither_skeleton", "skeleton", "magma_cube"};
        static const int weights[] = {10, 5, 8, 2, 3}, mins[] = {2, 4, 5, 5, 4}, maxs[] = {3, 4, 5, 5, 4};
        structure_monsters(names, weights, mins, maxs, 5, out, SRC_FORTRESS);
        return 1;
    }
    /* ChunkGeneratorOverworld.getPossibleCreatures asks isSwampHut / isPositionInStructure, which look the position
     * up in the structure map. Using getNearestStructurePos here instead would both scan outwards over thousands of
     * chunk positions (it dominated the entity tick) and answer a different question. */
    if (which == STRUCT_MOBS_SWAMP_HUT) {
        static const char *const names[] = {"witch"};
        static const int weights[] = {1}, mins[] = {1}, maxs[] = {1};
        structure_monsters(names, weights, mins, maxs, 1, out, SRC_SWAMP_HUT);
        return 1;
    }
    if (which == STRUCT_MOBS_MONUMENT) {
        static const char *const names[] = {"guardian"};
        static const int weights[] = {1}, mins[] = {2}, maxs[] = {4};
        structure_monsters(names, weights, mins, maxs, 1, out, SRC_MONUMENT);
        return 1;
    }
    return 0;
}

/* World.getSeaLevel: 63 unless the generator set it (customized worlds, flat worlds) */
int world_sea_level(World *w) {
    return w && w->generator ? ((ChunkGenerator *)w->generator)->sea_level : 63;
}

static void biome_class_spawn_list(int biome, int cat, SpawnList *out) {
    int b = biome >= 128 ? biome - 128 : biome;
    if (biome == 140) b = 12;
    if (biome == 155 || biome == 156) b = 27;
    if (biome == 132) b = -132;   /* flower forest */
    if (b == 8) {   /* hell */
        if (cat == CAT_MONSTER) { add(out, "ghast", 50, 4, 4); add(out, "zombie_pigman", 100, 4, 4); add(out, "magma_cube", 2, 4, 4); add(out, "enderman", 1, 4, 4); }
        return;
    }
    if (b == 9) {   /* the end */
        if (cat == CAT_MONSTER) add(out, "enderman", 10, 4, 4);
        return;
    }
    if (biome == 127) return;   /* void */
    if (b == 14 || b == 15) {   /* mushroom island */
        if (cat == CAT_CREATURE) add(out, "mooshroom", 8, 4, 8);
        if (cat == CAT_AMBIENT) add(out, "bat", 10, 8, 8);
        return;
    }
    switch (cat) {
    case CAT_CREATURE:
        add(out, "sheep", 12, 4, 4); add(out, "pig", 10, 4, 4); add(out, "chicken", 10, 4, 4); add(out, "cow", 8, 4, 4);
        break;
    case CAT_MONSTER:
        add(out, "spider", 100, 4, 4); add(out, "zombie", 95, 4, 4); add(out, "zombie_villager", 5, 1, 1); add(out, "skeleton", 100, 4, 4);
        add(out, "creeper", 100, 4, 4); add(out, "slime", 100, 4, 4); add(out, "enderman", 10, 1, 4); add(out, "witch", 5, 1, 1);
        break;
    case CAT_WATER_CREATURE: add(out, "squid", 10, 4, 4); break;
    case CAT_AMBIENT: add(out, "bat", 10, 8, 8); break;
    }
    switch (b) {
    case 0: case 10: case 24:                     /* oceans */
    case 7: case 11:                              /* rivers */
    case 16: case 26: case 25:                    /* beaches */
    case 37: case 38: case 39:                    /* mesa */
        if (cat == CAT_CREATURE) out->n = 0;
        break;
    case 1:                                       /* plains */
        if (cat == CAT_CREATURE) { add(out, "horse", 5, 2, 6); add(out, "donkey", 1, 1, 3); }
        break;
    case 2: case 17:                              /* desert */
        if (cat == CAT_CREATURE) { out->n = 0; add(out, "rabbit", 4, 2, 3); }
        if (cat == CAT_MONSTER) {
            remove_named(out, "zombie"); remove_named(out, "zombie_villager");
            add(out, "zombie", 19, 4, 4); add(out, "zombie_villager", 1, 1, 1); add(out, "husk", 80, 4, 4);
        }
        break;
    case 3: case 20: case 34:                     /* extreme hills */
        if (cat == CAT_CREATURE) add(out, "llama", 5, 4, 6);
        break;
    case 4: case 18:                              /* forest */
        if (cat == CAT_CREATURE) add(out, "wolf", 5, 4, 4);
        break;
    case -132:                                    /* flower forest */
        if (cat == CAT_CREATURE) add(out, "rabbit", 4, 2, 3);
        break;
    case 5: case 19: case 30: case 31: case 32: case 33:   /* taiga, cold taiga, mega taiga */
        if (cat == CAT_CREATURE) { add(out, "wolf", 8, 4, 4); add(out, "rabbit", 4, 2, 3); }
        break;
    case 6:                                       /* swamp */
        if (cat == CAT_MONSTER) add(out, "slime", 1, 1, 1);
        break;
    case 12: case 13:                             /* ice plains / mountains */
        if (cat == CAT_CREATURE) { out->n = 0; add(out, "rabbit", 10, 2, 3); add(out, "polar_bear", 1, 1, 2); }
        /* BiomeSnow: the skeleton entry is re-added first, then the stray (audit: the other order) */
        if (cat == CAT_MONSTER) { remove_named(out, "skeleton"); add(out, "skeleton", 20, 4, 4); add(out, "stray", 80, 4, 4); }
        break;
    case 21: case 22: case 23:                    /* jungle */
        if (cat == CAT_MONSTER && biome != 23 && biome != 151) add(out, "ocelot", 2, 1, 1);   /* BiomeJungle: not the edges */
        if (cat == CAT_CREATURE) { add(out, "parrot", 40, 1, 2); add(out, "chicken", 10, 4, 4); }
        break;
    case 35: case 36:                             /* savanna */
        if (cat == CAT_CREATURE) { add(out, "horse", 1, 2, 6); add(out, "donkey", 1, 1, 1); }
        if (cat == CAT_CREATURE && biome == 36) add(out, "llama", 8, 4, 4);   /* BiomeSavanna: base height above 1.1 */
        break;
    default: break;
    }
}

/* Biome.getSpawnableList: the lists the biome's class constructor made (a Lua mod's biome: those of the vanilla
 * class it extends), then what mods changed - EntityRegistry.addSpawn (an entry of that entity updated in place, else
 * a new one at the end), removeSpawn, and a mod biome's own list of a category, which replaces its class's */
static void biome_spawn_list(int biome, int cat, SpawnList *out) {
    memset(out, 0, sizeof *out);
    out->source = biome;
    int base = mods_reg_biome_spawn_base(biome);
    biome_class_spawn_list(base >= 0 ? base : biome, cat, out);
    ModSpawnEdit ed[64];
    int n = mods_reg_biome_spawn_edits(biome, cat, ed, 64);
    for (int i = 0; i < n; i++) {
        if (ed[i].op == 2) { out->n = 0; continue; }
        if (ed[i].op == 1) { remove_named(out, ed[i].entity); continue; }
        int k;
        for (k = 0; k < out->n && strcmp(out->e[k].name, ed[i].entity); k++) {}
        if (k < out->n) { out->e[k].weight = ed[i].weight; out->e[k].min = ed[i].min; out->e[k].max = ed[i].max; }
        else add(out, ed[i].entity, ed[i].weight, ed[i].min, ed[i].max);
    }
}

/* WorldServer.getPossibleCreatures -> IChunkGenerator.getPossibleCreatures (a mod's, in its world) */
static void possible_creatures(World *w, int cat, int x, int y, int z, SpawnList *out) {
    if (!mod_spawn_list(w, 0, cat, x, y, z, out, NULL) && !structure_spawn_list(w, cat, x, y, z, out))
        biome_spawn_list(world_get_biome(w, x, z), cat, out);
    for (int i = 0; i < out->n; i++) out->e[i].orig = i;   /* each entry's place in the list as it stands */
}

/* [luaevents] WorldServer.getSpawnListEntryForTypeAt: the chunk generator's list through ForgeEventFactory.
 * getPotentialSpawns (WorldEvent.PotentialSpawns), which a Lua listener may change or cancel (nothing spawns); NULL
 * without mods. A world of a mod's own generator or biome has had the Forge layer's event in mod_spawn_list. */
int (*g_mods_potential_spawns_hook)(World *w, int cat, int x, int y, int z, ModSpawnEntry *e, int *orig, int n, int max);
/* [forgegui] the Forge layer's WorldEvent.PotentialSpawns for the engine's own lists (a vanilla world's biome or
 * structure list), before the Lua mods' as on Forge's one bus: the same list, its entries' orig as above; NULL without
 * the layer */
int (*g_forge_potential_spawns_hook)(World *w, int cat, int x, int y, int z, ModSpawnEntry *e, int *orig, int n, int max);

static void potential_spawns(World *w, int cat, int x, int y, int z, SpawnList *out) {
    possible_creatures(w, cat, x, y, z, out);
    int forge = g_forge_potential_spawns_hook && out->source != SRC_MOD;
    if (!g_mods_potential_spawns_hook && !forge) return;
    ModSpawnEntry e[SPAWN_LIST_MAX];
    int orig[SPAWN_LIST_MAX], n = out->n;
    for (int i = 0; i < out->n; i++) {
        e[i].name = out->e[i].name; e[i].weight = out->e[i].weight; e[i].min = out->e[i].min; e[i].max = out->e[i].max;
        e[i].placement = out->e[i].placement;
        orig[i] = i;
    }
    if (forge) n = g_forge_potential_spawns_hook(w, cat, x, y, z, e, orig, n, SPAWN_LIST_MAX);
    if (n >= 0 && g_mods_potential_spawns_hook) n = g_mods_potential_spawns_hook(w, cat, x, y, z, e, orig, n, SPAWN_LIST_MAX);
    if (n < 0) { out->n = 0; return; }
    SpawnList was = *out;
    out->n = 0;
    for (int i = 0; i < n && i < SPAWN_LIST_MAX; i++) {
        SpawnEntry *d = &out->e[out->n++];
        d->name = e[i].name; d->weight = e[i].weight; d->min = e[i].min; d->max = e[i].max;
        /* [luagui] an entry a Lua listener added is told apart by its table (<= -2: in_list), as Forge's by its object */
        d->orig = orig[i] >= 0 && orig[i] < was.n ? was.e[orig[i]].orig : orig[i] <= -2 ? orig[i] : -1;
        d->placement = orig[i] >= 0 && orig[i] < was.n ? was.e[orig[i]].placement : -1;
    }
}

/* getPossibleCreatures for callers outside this file (tests): writes up to max names / weights, returns the count. */
int spawner_possible_creatures(World *w, int cat, int x, int y, int z, const char **names, int *weights, int max) {
    SpawnList l;
    possible_creatures(w, cat, x, y, z, &l);
    int n = l.n < max ? l.n : max;
    for (int i = 0; i < n; i++) { if (names) names[i] = l.e[i].name; if (weights) weights[i] = l.e[i].weight; }
    return n;
}

/* [forgegui] getSpawnListEntryForTypeAt's list after the PotentialSpawns listeners (Forge layer, then Lua), for tests:
 * names / weights / origs (each entry's orig as in_list reads it) up to max, the count; 0 when cancelled */
int spawner_potential_spawns(World *w, int cat, int x, int y, int z, const char **names, int *weights, int *origs, int max) {
    SpawnList l;
    potential_spawns(w, cat, x, y, z, &l);
    int n = l.n < max ? l.n : max;
    for (int i = 0; i < n; i++) {
        if (names) names[i] = l.e[i].name;
        if (weights) weights[i] = l.e[i].weight;
        if (origs) origs[i] = l.e[i].orig;
    }
    return n;
}

static float biome_spawning_chance(int biome) {
    int base = mods_reg_biome_spawn_base(biome);   /* a Lua mod's biome: its own, else its class's */
    int b = base >= 0 ? base : biome;
    return mods_reg_biome_spawning_chance(biome, (b == 12 || b == 13 || b == 140) ? 0.07f : 0.1f);
}

static const SpawnEntry *weighted_pick(const SpawnList *l, JRandom *r) {
    int total = 0;
    for (int i = 0; i < l->n; i++) total += l->e[i].weight;
    if (total <= 0) return NULL;
    int k = jr_next_int_n(r, total);
    for (int i = 0; i < l->n; i++) {
        k -= l->e[i].weight;
        if (k < 0) return &l->e[i];
    }
    return NULL;
}

/* EntitySpawnPlacementRegistry */
int entity_spawn_placement(const EntityType *t) {
    if (!t) return 0;
    const char *n = t->name;
    if (!strcmp(n, "minecraft:squid") || !strcmp(n, "minecraft:guardian") || !strcmp(n, "minecraft:elder_guardian")) return 1;
    return 0;
}

static int valid_empty_spawn_block(BState s) {
    const Block *b = bs_block(s);
    if (blk_is_block_normal_cube(s)) return 0;
    if (b->cls->can_provide_power && b->cls->can_provide_power(b, s)) return 0;
    if (b->material->liquid) return 0;
    int id = BS_ID(s);
    return !(id == ID_RAIL || id == 27 || id == 28 || id == 157);
}

/* WorldEntitySpawner.canCreatureTypeSpawnAtLocation */
int spawner_can_creature_type_spawn_at(int placement, World *w, int x, int y, int z) {
    if (!wb_contains_block(world_border(w), x, z)) return 0;   /* nothing spawns outside the world border */
    if (y < 0 || y >= 256) return 0;
    BState s = world_get_state(w, x, y, z);
    if (placement == 1) {
        return blk_material(s) == &MAT_WATER && blk_material(world_get_state(w, x, y - 1, z)) == &MAT_WATER &&
               !blk_is_normal_cube(world_get_state(w, x, y + 1, z));
    }
    BState down = world_get_state(w, x, y - 1, z);
    const Block *db = bs_block(down);
    if (!db->cls->is_top_solid(db, down)) return 0;
    int id = db->id;
    return id != ID_BEDROCK && id != ID_BARRIER && valid_empty_spawn_block(s) && valid_empty_spawn_block(world_get_state(w, x, y + 1, z));
}

static int category_of(const Entity *e) {
    if (!e->type || !e->lv) return -1;
    return e->type->category;
}

/* World.countEntities(Class): entities whose isNoDespawnRequired() is true are not counted against the cap. Over
 * loadedEntityList, so a mob killed after its own turn in the last updateEntities (dead, still listed) counts too. */
static int count_category(World *w, int cat) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER || category_of(e) != cat) continue;
        if (e->lv && e->lv->persistence_required) continue;
        n++;
    }
    return n;
}

/* WorldServer.canCreatureTypeSpawnHere: list.contains(entry), the very SpawnListEntry object (audit: matched by name,
 * so a pack picked in one biome went on spawning across the border into another biome with that mob) */
static int in_list(const SpawnList *l, const SpawnList *from, const SpawnEntry *e) {
    if (l->source == SRC_MOD || from->source == SRC_MOD) {
        for (int i = 0; i < l->n; i++) if (!strcmp(l->e[i].name, e->name)) return 1;
        return 0;
    }
    int idx = e->orig;    /* the entry as it was in its own list: one a PotentialSpawns listener added is in none */
    if (idx <= -2) {      /* [luagui] a Lua listener's own: the same table added to this list too */
        for (int i = 0; i < l->n; i++) if (l->e[i].orig == idx) return 1;
        return 0;
    }
    if (l->source != from->source || idx < 0) return 0;
    /* (the list as its PotentialSpawns listeners left it: an entry they removed is not in it) */
    for (int i = 0; i < l->n; i++) if (l->e[i].orig == idx) return 1;
    return 0;
}

typedef struct { int cx, cz; } CPos;

/* java.util.HashSet<ChunkPos> iteration: bucket order of HashMap.hash(ChunkPos.hashCode) in a table that starts at 16
 * and doubles past three quarters full - and, the set being one field of the world's spawner cleared each tick,
 * never shrinks - then insertion order within a bucket (the buckets stay far below treeifying) */
static uint32_t chunkpos_hash(int x, int z) {
    uint32_t a = 1664525u * (uint32_t)x + 1013904223u;
    uint32_t b = 1664525u * ((uint32_t)z ^ 0xDEADBEEFu) + 1013904223u;
    uint32_t h = a ^ b;
    return h ^ (h >> 16);
}
static void hashset_order(World *w, CPos *v, int n) {
    int cap = w->spawner_set_cap > 16 ? w->spawner_set_cap : 16;
    while (n > cap / 4 * 3) cap *= 2;
    w->spawner_set_cap = cap;
    if (n < 2) return;
    CPos *out = xmalloc(sizeof *out * (size_t)n);
    int *start = xcalloc((size_t)cap + 1, sizeof *start);
    for (int i = 0; i < n; i++) start[(chunkpos_hash(v[i].cx, v[i].cz) & (uint32_t)(cap - 1)) + 1]++;
    for (int b = 0; b < cap; b++) start[b + 1] += start[b];
    for (int i = 0; i < n; i++) out[start[chunkpos_hash(v[i].cx, v[i].cz) & (uint32_t)(cap - 1)]++] = v[i];
    memcpy(v, out, sizeof *out * (size_t)n);
    free(out);
    free(start);
}
/* the same for (x, z) pairs (tests) */
void spawner_order_chunks(World *w, int *xz, int n) {
    CPos *v = xmalloc(sizeof *v * (size_t)(n > 0 ? n : 1));
    for (int i = 0; i < n; i++) { v[i].cx = xz[2 * i]; v[i].cz = xz[2 * i + 1]; }
    hashset_order(w, v, n);
    for (int i = 0; i < n; i++) { xz[2 * i] = v[i].cx; xz[2 * i + 1] = v[i].cz; }
    free(v);
}

#define math_random java_math_random   /* the shared java.lang.Math.random() stream (entity.c) */

/* WorldEntitySpawner.findChunksForSpawning */
static int find_chunks_for_spawning(World *w, int hostile, int peaceful, int animals) {
    if (!hostile && !peaceful) return 0;
    CPos *chunks = NULL;
    int count = 0, cap = 0, eligible_total = 0;
    /* a world the server streams to players has a PlayerChunkMap; a bare world (tests) uses its loaded chunks */
    int served = sv_chunkmap_player_count(w) > 0;
    for (int p = 0; p < world_entity_count(w); p++) {
        Entity *pl = world_entity_at(w, p);
        if (pl->kind != ENT_PLAYER || !pl->player || pl->player->game_type == 3) continue;
        int j = floor_i(pl->posX / 16.0), k = floor_i(pl->posZ / 16.0);
        for (int i1 = -8; i1 <= 8; i1++)
            for (int j1 = -8; j1 <= 8; j1++) {
                int edge = i1 == -8 || i1 == 8 || j1 == -8 || j1 == 8;
                int cx = j + i1, cz = k + j1, dup = 0;
                for (int q = 0; q < count; q++) if (chunks[q].cx == cx && chunks[q].cz == cz) { dup = 1; break; }
                if (dup) continue;
                eligible_total++;
                if (edge || !wb_contains_chunk(world_border(w), cx, cz)) continue;
                /* PlayerChunkMap.getEntry(x, z) != null && isSentToPlayers(): only chunks within the view distance
                 * that went out to the players (audit: any loaded chunk, e.g. the spawn chunks or a short render
                 * distance's unloaded margin, counted) */
                if (served) {
                    int sent = 0;
                    if (sv_chunkmap_entry_players(w, cx, cz, &sent, NULL, 0) < 0 || !sent) continue;
                }
                if (!world_get_chunk_if_loaded(w, cx, cz)) continue;
                if (count == cap) { cap = cap ? cap * 2 : 512; chunks = xrealloc(chunks, sizeof(CPos) * (size_t)cap); }
                chunks[count].cx = cx; chunks[count].cz = cz; count++;
            }
    }
    hashset_order(w, chunks, count);       /* "for (ChunkPos chunkPos : this.eligibleChunksForSpawning)" */
    int spawned_total = 0;
    int sx, sy, sz;
    world_spawn_point(w, &sx, &sy, &sz);   /* WorldServer.getSpawnPoint */
    static const int cats[4] = {CAT_MONSTER, CAT_CREATURE, CAT_AMBIENT, CAT_WATER_CREATURE};
    static const int caps[4] = {70, 10, 15, 5};
    for (int ci = 0; ci < 4; ci++) {
        int cat = cats[ci];
        int peaceful_type = cat != CAT_MONSTER, animal = cat == CAT_CREATURE;
        if (!((!peaceful_type || peaceful) && (peaceful_type || hostile) && (!animal || animals))) continue;
        int existing = count_category(w, cat);
        int limit = caps[ci] * eligible_total / 289;
        if (existing > limit) continue;
        for (int c = 0; c < count; c++) {
            Chunk *ch = world_get_chunk_if_loaded(w, chunks[c].cx, chunks[c].cz);
            if (!ch) continue;
            int bx = chunks[c].cx * 16 + jr_next_int_n(&w->rand, 16);
            int bz = chunks[c].cz * 16 + jr_next_int_n(&w->rand, 16);
            int hgt = world_get_height(w, bx, bz) + 1;
            int k = (hgt + 15) / 16 * 16;
            int top = 0;
            for (int s = CHUNK_SECTIONS - 1; s >= 0; s--) if (ch->sections[s]) { top = s * 16; break; }
            int by = jr_next_int_n(&w->rand, k > 0 ? k : top + 16 - 1);
            if (blk_is_normal_cube(world_get_state(w, bx, by, bz))) continue;
            int spawned = 0;
            int done_chunk = 0;
            for (int k2 = 0; k2 < 3 && !done_chunk; k2++) {
                int x = bx, y = by, z = bz;
                const SpawnEntry *entry = NULL;
                SpawnGroupData group = {SGD_NONE, 0};   /* IEntityLivingData, one per pack */
                SpawnList list;
                int l3 = (int)ceil(math_random() * 4.0);
                for (int i4 = 0; i4 < l3; i4++) {
                    x += jr_int_diff(&w->rand, 6);
                    y += jr_int_diff(&w->rand, 1);
                    z += jr_int_diff(&w->rand, 6);
                    float fx = (float)x + 0.5f, fz = (float)z + 0.5f;   /* float, as vanilla (differs past 2^23) */
                    if (world_is_any_player_within(w, (double)fx, (double)y, (double)fz, 24.0)) continue;
                    double dsx = sx - (double)fx, dsy = sy - (double)y, dsz = sz - (double)fz;
                    if (dsx * dsx + dsy * dsy + dsz * dsz < 576.0) continue;
                    if (!entry) {
                        potential_spawns(w, cat, x, y, z, &list);   /* getSpawnListEntryForTypeAt */
                        entry = weighted_pick(&list, &w->rand);
                        if (!entry) break;
                    }
                    /* WorldServer.canCreatureTypeSpawnHere: getPossibleCreatures through getPotentialSpawns again
                     * ([luagui] the event posted at this position too), then list.contains(entry) */
                    SpawnList here;
                    potential_spawns(w, cat, x, y, z, &here);
                    if (!in_list(&here, &list, entry)) continue;
                    const EntityType *t = entity_type_by_name(entry->name);
                    if (!t || !spawner_can_creature_type_spawn_at(entry->placement >= 0 ? entry->placement : entity_spawn_placement(t),
                                                                  w, x, y, z)) continue;
                    Entity *e = entity_create(w, t);
                    if (!e) break;
                    entity_set_location_and_angles(e, (double)fx, (double)y, (double)fz, jr_next_float(&w->rand) * 360.0f, 0.0f);
                    const EntityVT *vt = entity_vt(e);
                    /* ForgeEventFactory.canEntitySpawn: LivingSpawnEvent.CheckSpawn's ALLOW / DENY, or the mob's own
                     * checks for DEFAULT */
                    int cs = mods_event_check_spawn(w, e, fx, (double)y, fz, 0);
                    if (cs > 0 || (cs == 0 && vt->can_spawn_here(e) && vt->is_not_colliding(e))) {
                        /* ForgeEventFactory.doSpecialSpawn: cancelled, the mob is not given its onInitialSpawn */
                        if (mods_event_special_spawn(w, e, fx, (double)y, fz, 0)) entity_after_spawn_init_group(e, &group);
                        int failed = 0;
                        if (vt->is_not_colliding(e)) {
                            spawned++;
                            world_add_entity(w, e);
                        } else {
                            failed = 1;   /* setDead: the entity still answers getMaxSpawnedInChunk (audit: 4) */
                        }
                        int max = vt->max_spawned_in_chunk(e);
                        if (failed) entity_free(e);
                        if (spawned >= max) { done_chunk = 1; break; }
                    } else {
                        entity_free(e);
                    }
                    spawned_total += 0;
                }
            }
            spawned_total += spawned;
        }
    }
    free(chunks);
    return spawned_total;
}

/* World.spawnHostileMobs / spawnPeacefulMobs as MinecraftServer.setDifficultyForAllWorlds sets them: hardcore both;
 * single player (the integrated server) monsters unless peaceful and always animals; a dedicated server its
 * spawn-monsters and spawn-animals properties, whatever the difficulty (audit: both were taken from the difficulty
 * and the properties were ignored) */
static void allowed_spawn_types(World *w, int *hostile, int *peaceful) {
    if (w->info.hardcore) { *hostile = 1; *peaceful = 1; return; }
    if (g_server.running && g_server.dedicated) { *hostile = g_server.spawn_monsters; *peaceful = g_server.spawn_animals; return; }
    *hostile = w->info.difficulty != 0;
    *peaceful = 1;
}

/* WorldServer.updateEntityWithOptionalForce: with spawn-animals off every EntityAnimal and EntityWaterMob it updates
 * is set dead, with spawn-npcs off every INpc (the villager); MinecraftServer.canSpawnAnimals / canSpawnNPCs are true
 * on an integrated server */
int spawner_server_rejects_entity(World *w, Entity *e) {
    if (!w || w->is_remote || !e->type || !g_server.running || !g_server.dedicated) return 0;
    if (!g_server.spawn_animals && ((e->type->flags & ETF_ANIMAL) ||
        ((e->type->flags & ETF_WATER) && !entity_is_type(e, "guardian") && !entity_is_type(e, "elder_guardian")))) return 1;
    if (!g_server.spawn_npcs && entity_is_type(e, "villager")) return 1;
    return 0;
}

/* WorldServer.tick's mobSpawner section: doMobSpawning, never in a debug world (audit: it spawned there) */
void world_spawn_tick(World *w) {
    if (!w || w->is_remote) return;
    if (!gamerule_bool(w, "doMobSpawning", 1) || !strcmp(w->info.generator_name, "debug_all_block_states")) return;
    int hostile, peaceful;
    allowed_spawn_types(w, &hostile, &peaceful);
    find_chunks_for_spawning(w, hostile, peaceful, w->info.total_time % 400 == 0);
}

/* WorldEntitySpawner.performWorldGenSpawning (called by chunk population with the generator's random) */
void entity_world_gen_spawning(World *w, int biome, int cx, int cz, JRandom *rand) {
    SpawnList list;
    float chance = biome_spawning_chance(biome);
    /* the populate's biome is the one at the chunk's corner + 16 (getBiome(blockpos.add(16, 0, 16))) */
    if (!mod_spawn_list(w, 1, CAT_CREATURE, cx * 16 + 16, 0, cz * 16 + 16, &list, &chance)) biome_spawn_list(biome, CAT_CREATURE, &list);
    if (list.n == 0) return;
    int center_x = cx * 16 + 8, center_z = cz * 16 + 8, dx = 16, dz = 16;
    while (jr_next_float(rand) < chance) {
        const SpawnEntry *entry = weighted_pick(&list, &w->rand);
        if (!entry) return;
        int count = entry->min + jr_next_int_n(rand, 1 + entry->max - entry->min);
        SpawnGroupData group = {SGD_NONE, 0};   /* IEntityLivingData, one per pack */
        int j = center_x + jr_next_int_n(rand, dx), k = center_z + jr_next_int_n(rand, dz);
        int l = j, i1 = k;
        for (int j1 = 0; j1 < count; j1++) {
            int placed = 0;
            for (int k1 = 0; !placed && k1 < 4; k1++) {
                int y = world_get_top_solid_or_liquid(w, j, k);
                if (spawner_can_creature_type_spawn_at(0, w, j, y, k)) {
                    const EntityType *t = entity_type_by_name(entry->name);
                    Entity *e = t ? entity_create(w, t) : NULL;
                    if (!e) continue;
                    entity_set_location_and_angles(e, (double)((float)j + 0.5f), (double)y, (double)((float)k + 0.5f), jr_next_float(rand) * 360.0f, 0.0f);
                    world_add_entity(w, e);
                    entity_after_spawn_init_group(e, &group);
                    placed = 1;
                }
                j += jr_int_diff(rand, 5);
                for (k += jr_int_diff(rand, 5); j < center_x || j >= center_x + dx || k < center_z || k >= center_z + dx;
                     k = i1 + jr_int_diff(rand, 5))
                    j = l + jr_int_diff(rand, 5);
            }
        }
    }
}

Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession) {
    const EntityType *t = entity_type_by_name(name);
    if (!t || (t->flags & ETF_UNKNOWN)) return NULL;
    Entity *e = entity_create(w, t);
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, 0.0f, 0.0f);
    entity_after_spawn_init(e);
    if (entity_is_type(e, "villager") && profession >= 0) villager_set_profession(e, profession);
    if (entity_is_type(e, "zombie_villager") && profession >= 0) {
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(tag, TAG_INT, "Profession", profession);
        entity_vt(e)->read_nbt(e, tag);
        nbt_free(tag);
    }
    if (e->lv && (entity_is_type(e, "witch") || entity_is_type(e, "elder_guardian") || entity_is_type(e, "evocation_illager") ||
                  entity_is_type(e, "vindication_illager") || entity_is_type(e, "zombie_villager") || entity_is_type(e, "shulker")))
        living_enable_persistence(e);
    return world_add_entity(w, e);
}

/* ================================================================== MobSpawnerBaseLogic
 * Shared by TileEntityMobSpawner (tile_tick.c) and EntityMinecartMobSpawner (mobs_misc.c). The state lives in this
 * struct; readFromNBT / writeToNBT use exactly vanilla's tag names so both owners round-trip their compound. */

void mob_spawner_init(MobSpawnerLogic *s) {
    memset(s, 0, sizeof *s);
    s->spawn_delay = 20;
    s->min_delay = 200; s->max_delay = 800; s->spawn_count = 4;
    s->max_nearby = 6; s->activating_range = 16; s->spawn_range = 4;
    s->spawn_data = nbt_new(TAG_COMPOUND, "SpawnData");
    nbt_set_string(s->spawn_data, "id", "minecraft:pig");   /* new WeightedSpawnerEntity(): {id: "minecraft:pig"} */
    s->spawn_weight = 1;
}

void mob_spawner_free(MobSpawnerLogic *s) {
    nbt_free(s->spawn_data); s->spawn_data = NULL;
    nbt_free(s->potentials); s->potentials = NULL;
}

/* WeightedRandom.getRandomItem over SpawnPotentials ("Weight" + "Entity") */
static void spawner_pick_potential(MobSpawnerLogic *s, World *w) {
    if (!s->potentials || s->potentials->count <= 0) return;
    int total = 0;
    for (int i = 0; i < s->potentials->count; i++) {
        int weight = (int)nbt_int(s->potentials->children[i], "Weight", 1);
        total += weight > 0 ? weight : 0;
    }
    if (total <= 0) return;
    int r = jr_next_int_n(&w->rand, total);
    for (int i = 0; i < s->potentials->count; i++) {
        const Nbt *c = s->potentials->children[i];
        int weight = (int)nbt_int(c, "Weight", 1);
        if (weight <= 0) continue;
        r -= weight;
        if (r >= 0) continue;
        const Nbt *ent = nbt_get(c, "Entity");
        nbt_free(s->spawn_data);
        s->spawn_data = ent ? nbt_clone(ent) : nbt_new(TAG_COMPOUND, "SpawnData");
        free(s->spawn_data->name);
        s->spawn_data->name = xstrdup("SpawnData");
        s->spawn_weight = weight;
        return;
    }
}

void mob_spawner_read(MobSpawnerLogic *s, const Nbt *t, World *w) {
    /* NBTTagCompound.getShort returns 0 for a missing key, so these read 0, not the current value */
    s->spawn_delay = (int)(int16_t)nbt_int(t, "Delay", 0);
    nbt_free(s->potentials); s->potentials = NULL;
    const Nbt *sp = nbt_get(t, "SpawnPotentials");
    if (sp && sp->type == TAG_LIST) s->potentials = nbt_clone(sp);
    const Nbt *sd = nbt_get(t, "SpawnData");
    if (sd && sd->type == TAG_COMPOUND) {
        nbt_free(s->spawn_data);
        s->spawn_data = nbt_clone(sd);
        s->spawn_weight = 1;
    } else if (s->potentials && s->potentials->count) {
        spawner_pick_potential(s, w);
    }
    if (nbt_has(t, "MinSpawnDelay")) {
        s->min_delay = (int)(int16_t)nbt_int(t, "MinSpawnDelay", s->min_delay);
        s->max_delay = (int)(int16_t)nbt_int(t, "MaxSpawnDelay", 0);
        s->spawn_count = (int)(int16_t)nbt_int(t, "SpawnCount", 0);
    }
    if (nbt_has(t, "MaxNearbyEntities")) {
        s->max_nearby = (int)(int16_t)nbt_int(t, "MaxNearbyEntities", s->max_nearby);
        s->activating_range = (int)(int16_t)nbt_int(t, "RequiredPlayerRange", 0);
    }
    if (nbt_has(t, "SpawnRange")) s->spawn_range = (int)(int16_t)nbt_int(t, "SpawnRange", s->spawn_range);
}

void mob_spawner_write(const MobSpawnerLogic *s, Nbt *t) {
    const char *id = s->spawn_data ? nbt_string(s->spawn_data, "id", NULL) : NULL;
    if (!id || !*id) return;   /* getEntityId() == null: nothing is written */
    nbt_set_int(t, TAG_SHORT, "Delay", s->spawn_delay);
    nbt_set_int(t, TAG_SHORT, "MinSpawnDelay", s->min_delay);
    nbt_set_int(t, TAG_SHORT, "MaxSpawnDelay", s->max_delay);
    nbt_set_int(t, TAG_SHORT, "SpawnCount", s->spawn_count);
    nbt_set_int(t, TAG_SHORT, "MaxNearbyEntities", s->max_nearby);
    nbt_set_int(t, TAG_SHORT, "RequiredPlayerRange", s->activating_range);
    nbt_set_int(t, TAG_SHORT, "SpawnRange", s->spawn_range);
    nbt_add(t, nbt_clone(s->spawn_data));
    if (s->potentials && s->potentials->count) {
        nbt_add(t, nbt_clone(s->potentials));
    } else {
        Nbt *list = nbt_list("SpawnPotentials", TAG_COMPOUND);
        Nbt *one = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(one, TAG_INT, "Weight", s->spawn_weight > 0 ? s->spawn_weight : 1);
        Nbt *ent = nbt_clone(s->spawn_data);
        free(ent->name); ent->name = xstrdup("Entity");
        nbt_add(one, ent);
        nbt_add(list, one);
        nbt_add(t, list);
    }
}

static void spawner_reset_timer(MobSpawnerLogic *s, World *w) {
    s->spawn_delay = s->max_delay <= s->min_delay ? s->min_delay : s->min_delay + jr_next_int_n(&w->rand, s->max_delay - s->min_delay);
    spawner_pick_potential(s, w);
    /* broadcastEvent(1): EntityMinecartMobSpawner sends entity state 1 (audit: not sent) */
    if (s->owner && !w->is_remote) world_set_entity_state(s->owner, 1);
}

/* MobSpawnerBaseLogic.setDelayToMin(1) on a client: the delay restarts at the minimum */
void mob_spawner_set_delay_to_min(MobSpawnerLogic *s, World *w, int id) {
    if (id == 1 && w && w->is_remote) s->spawn_delay = s->min_delay;
}

/* MobSpawnerBaseLogic.updateSpawner, isRemote branch, for the spawner minecart (the block's is in render_tile.c):
 * while a non-spectator is within RequiredPlayerRange, SMOKE_NORMAL and FLAME at one point of the cart's block drawn
 * from the client world's Random, the delay counting down and the mob rotation advancing (audit: a client cart never
 * puffed) */
void mob_spawner_client_update(MobSpawnerLogic *s, World *w, int bx, int by, int bz) {
    if (!world_is_any_player_within(w, bx + 0.5, by + 0.5, bz + 0.5, s->activating_range)) { s->prev_mob_rot = s->mob_rot; return; }
    double x = (double)((float)bx + jr_next_float(&w->rand));
    double y = (double)((float)by + jr_next_float(&w->rand));
    double z = (double)((float)bz + jr_next_float(&w->rand));
    world_spawn_particle(w, PT_SMOKE_NORMAL, x, y, z, 0.0, 0.0, 0.0, 0);
    world_spawn_particle(w, PT_FLAME, x, y, z, 0.0, 0.0, 0.0, 0);
    if (s->spawn_delay > 0) s->spawn_delay--;
    s->prev_mob_rot = s->mob_rot;
    s->mob_rot = fmod(s->mob_rot + (double)(1000.0f / ((float)s->spawn_delay + 200.0f)), 360.0);
}

/* AnvilChunkLoader.readWorldEntityPos(tag, world, x, y, z, false): the entity (with its own rotation) and, recursively,
 * its "Passengers" at the same spot, not yet in the world */
static Entity *spawner_read_entity(World *w, const Nbt *tag, double x, double y, double z) {
    Entity *e = entity_create_from_nbt(w, tag, 0);
    if (!e) return NULL;
    if (e->type && (e->type->flags & ETF_UNKNOWN)) { entity_free(e); return NULL; }
    entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
    return e;
}

/* AnvilChunkLoader.spawnEntity: the entity, then its passengers (each riding it), recursively */
static void spawner_spawn_with_passengers(World *w, Entity *e, const Nbt *tag, double x, double y, double z) {
    world_add_entity(w, e);
    const Nbt *pl = nbt_get(tag, "Passengers");
    if (!pl || pl->type != TAG_LIST) return;
    for (int i = 0; i < pl->count; i++) {
        Entity *p = spawner_read_entity(w, pl->children[i], x, y, z);
        if (!p) continue;
        spawner_spawn_with_passengers(w, p, pl->children[i], x, y, z);
        entity_start_riding(p, e, 1);
    }
}

/* World.getEntitiesWithinAABB(entity.getClass(), box): instances of the class, subclasses included (a zombie spawner
 * counts husks, zombie villagers and pigmen; spiders count cave spiders; slimes magma cubes; cows mooshrooms;
 * guardians elder guardians) */
static int spawner_is_instance(const Entity *o, const EntityType *t) {
    if (!o->type || o->kind == ENT_PLAYER) return 0;
    if (o->type == t) return 1;
    static const char *const SUB[][2] = {
        {"zombie", "husk"}, {"zombie", "zombie_villager"}, {"zombie", "zombie_pigman"}, {"spider", "cave_spider"},
        {"slime", "magma_cube"}, {"cow", "mooshroom"}, {"guardian", "elder_guardian"},
    };
    for (size_t i = 0; i < sizeof SUB / sizeof SUB[0]; i++)
        if (entity_is_type(o, SUB[i][1]) && !strncmp(t->name, "minecraft:", 10) && !strcmp(t->name + 10, SUB[i][0])) return 1;
    return 0;
}

/* MobSpawnerBaseLogic.updateSpawner (server side). audit: a cart without SpawnData spawned nothing (vanilla: a pig), the
 * yaw was rolled before the nearby count (vanilla: after), at most 64 neighbours were counted, only the exact type
 * counted, and SpawnData passengers were not spawned */
void mob_spawner_update(MobSpawnerLogic *s, World *w, int bx, int by, int bz) {
    if (!world_is_any_player_within(w, bx + 0.5, by + 0.5, bz + 0.5, s->activating_range)) return;
    if (s->spawn_delay == -1) spawner_reset_timer(s, w);
    if (s->spawn_delay > 0) { s->spawn_delay--; return; }
    int any = 0;
    for (int i = 0; i < s->spawn_count; i++) {
        const Nbt *pos = nbt_get(s->spawn_data, "Pos");
        int pn = pos && pos->type == TAG_LIST && pos->list_type == TAG_DOUBLE ? pos->count : 0;   /* getTagList("Pos", 6) */
        double x = pn >= 1 ? pos->children[0]->v.d : (double)bx + jr_double_diff(&w->rand) * (double)s->spawn_range + 0.5;
        double y = pn >= 2 ? pos->children[1]->v.d : (double)(by + jr_next_int_n(&w->rand, 3) - 1);
        double z = pn >= 3 ? pos->children[2]->v.d : (double)bz + jr_double_diff(&w->rand) * (double)s->spawn_range + 0.5;
        const char *id = nbt_string(s->spawn_data, "id", NULL);
        const EntityType *type = id ? entity_type_by_name(id) : NULL;
        Entity *e = type ? spawner_read_entity(w, s->spawn_data, x, y, z) : NULL;
        if (!e) return;
        AABB box = aabb_grow(aabb(bx, by, bz, bx + 1, by + 1, bz + 1), s->spawn_range, s->spawn_range, s->spawn_range);
        int near = 0;
        for (int k = 0; k < world_entity_count(w); k++) {
            Entity *o = world_entity_at(w, k);
            if (!o->isDead && aabb_intersects(o->bb, box) && spawner_is_instance(o, e->type)) near++;
        }
        if (near >= s->max_nearby) { entity_free(e); spawner_reset_timer(s, w); return; }
        entity_set_location_and_angles(e, e->posX, e->posY, e->posZ, jr_next_float(&w->rand) * 360.0f, 0.0f);
        int mob = e->lv && e->lv->is_mob;
        if (mob) {
            const EntityVT *vt = entity_vt(e);
            /* ForgeEventFactory.canEntitySpawnSpawner: CheckSpawn (from a spawner), the mob's checks for DEFAULT */
            int cs = mods_event_check_spawn(w, e, e->posX, e->posY, e->posZ, 1);
            if (cs < 0 || (cs == 0 && (!vt->can_spawn_here(e) || !vt->is_not_colliding(e)))) { entity_free(e); continue; }
            const Nbt *idt = nbt_get(s->spawn_data, "id");
            if (s->spawn_data->count == 1 && idt && idt->type == TAG_STRING &&
                mods_event_special_spawn(w, e, e->posX, e->posY, e->posZ, 1))
                entity_after_spawn_init(e);
        }
        spawner_spawn_with_passengers(w, e, s->spawn_data, x, y, z);
        world_play_event(w, NULL, 2004, bx, by, bz, 0);
        if (mob) living_spawn_explosion_particles(e);
        any = 1;
    }
    if (any) spawner_reset_timer(s, w);
}
