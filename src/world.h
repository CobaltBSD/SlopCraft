/* world.h - chunks, Anvil region IO, lighting, block access and block updates (net.minecraft.world.World / Chunk). */
#ifndef SC_WORLD_H
#define SC_WORLD_H

#include <stdint.h>
#include "block.h"
#include "util.h"

#define WORLD_HEIGHT 256
#define CHUNK_SECTIONS 16

typedef enum { LIGHT_SKY = 0, LIGHT_BLOCK = 1 } LightType;

/* Block.setBlockState flags (World.setBlockState) */
enum { SET_NOTIFY_NEIGHBORS = 1, SET_SEND_TO_CLIENT = 2, SET_NO_RERENDER = 4, SET_RERENDER_MAIN = 8, SET_NO_OBSERVERS = 16 };
#define SET_DEFAULT (SET_NOTIFY_NEIGHBORS | SET_SEND_TO_CLIENT)

typedef struct ChunkSection {
    uint16_t blocks[4096];      /* legacy (id << 4) | meta, index (y << 8) | (z << 4) | x */
    uint8_t block_light[2048];  /* nibbles */
    uint8_t sky_light[2048];
    int block_ref_count;        /* non-air blocks */
    int tick_ref_count;         /* random-ticking blocks */
    int y_base;
    int observer_count;         /* stored observers (id 218), kept with the two counts above: observers_at's skip */
} ChunkSection;

typedef struct TileEntity TileEntity;

typedef struct Chunk {
    int cx, cz;
    ChunkSection *sections[CHUNK_SECTIONS];
    uint8_t biomes[256];
    int32_t height_map[256];
    int32_t precipitation_height[256];
    int height_map_min;
    uint8_t terrain_populated, light_populated, is_modified, loaded;
    uint8_t ticked;                         /* Chunk.ticked: onTick has run once (PlayerChunkMap.getChunkIterator) */
    uint8_t has_live_entities;              /* set by the save pass: this chunk currently holds entities */
    uint8_t entities_detached;              /* the live entities have left the world; entities_nbt is the record */
    uint8_t mod_ores_pending;               /* populated, but the Lua mods' ores are still to come (mods.c) */
    uint8_t unloading;                      /* world_unload_chunk is writing it out: still loaded, going */
    uint8_t unload_queued;                  /* Chunk.unloadQueued: in droppedChunks, and nobody has asked for it since */
    int64_t inhabited_time;
    Nbt *entities_nbt;         /* raw entity/tile entity NBT kept for round-tripping until entities are live */
    Nbt *tile_entities_nbt;
    Nbt *tile_ticks_nbt;
    struct Chunk *hash_next;
    int render_refs;                        /* chunk mesh builds in flight that read this chunk (game thread only) */
    uint8_t biomes_ready;                   /* every biomes[] entry resolved, so no reader needs the generator */
    uint8_t sky_map_ready;                  /* gen_pool.c: generateSkylightMap already run, 1 + has-sky it assumed */
    int queued_light_checks;                /* Chunk.queuedLightChecks: 4096 = nothing queued */
    uint8_t needs_sky_recheck;              /* Chunk.isGapLightingUpdated */
    uint8_t dirty_sections[CHUNK_SECTIONS]; /* render dirtiness */
    uint8_t sky_gap_columns[256];           /* Chunk.updateSkylightColumns, index x + z * 16 */
    /* The light retry memo (world.c chunk_on_tick): load_id names this load of the chunk, light_count counts its light
     * writes and the block writes that change what lighting reads (a light opacity, a light value, a new section),
     * and light_retry_key holds the 5x5 neighbourhood's (load_id, light_count) as of a retry that failed without
     * changing anything (NULL when there is none). */
    uint32_t load_id, light_count;
    uint64_t *light_retry_key;
    /* [simperf] tile_entities_nbt's bookkeeping: te_gen counts the changes to the list (every writer calls
     * tile_list_changed or bumps it), te_index is tileentity.c's position index of it (one malloc block, freed with
     * the chunk), te_scanned is te_gen + 1 once tile_tick.c's tickable list has taken in the list as it stands
     * (te_scan_children / te_scan_count: the list's children array and count then, checked as well) */
    uint32_t te_gen, te_scanned;
    void *te_index;
    void *te_scan_children;
    int te_scan_count;
    /* [perf3] world_is_entity_area_loaded's answer for the 5 x 5 chunks around this one, and the
     * World.chunk_set_epoch it was worked out at (0: never) */
    uint64_t area_epoch;
    uint8_t area_ok;
} Chunk;

typedef struct ScheduledTick {
    int x, y, z;
    int block_id;
    int64_t time;
    int priority;
    int64_t order;
} ScheduledTick;

typedef struct WorldInfo {
    char level_name[128];
    int64_t seed;
    int64_t total_time, world_time;
    int spawn_x, spawn_y, spawn_z;
    int game_type;           /* 0 survival 1 creative 2 adventure 3 spectator */
    int hardcore, allow_commands, map_features, difficulty, difficulty_locked, initialized;
    char generator_name[64];
    char generator_options[4096];
    int raining, rain_time, thundering, thunder_time, clear_weather_time;
    Nbt *player;             /* singleplayer player compound from level.dat */
    Nbt *game_rules;
    Nbt *raw;                /* full level.dat root (kept for round-trip) */
} WorldInfo;

typedef void (*BlockChangeListener)(void *ctx, int x, int y, int z, BState old_state, BState new_state, int flags);
typedef void (*LightChangeListener)(void *ctx, int x, int y, int z);
/* A chunk is being taken out of the world and freed. Anything holding the Chunk * has to drop it now: the
 * PlayerChunkMap does (server_chunks.c), and before this existed it kept a pointer into freed memory that only
 * the renderer's deferred free was hiding. */
typedef void (*ChunkUnloadListener)(World *w, int cx, int cz);

/* net.minecraft.world.border.WorldBorder (world.c, "the world border"). Every World has one (World.getWorldBorder),
 * made by WorldProvider.createWorldBorder: the Nether's divides its centre by 8 on the way out (scale8), the
 * others are plain. A zeroed one is set to the constructor's values the first time world_border() sees it, which
 * for the server's overworld means WorldServer.init's - level.dat's Border* keys. Times are
 * System.currentTimeMillis, so a resize runs on the wall clock and goes on while the game is paused, as vanilla's
 * does. The listener is IBorderListener: the server puts one on its overworld's (PlayerList.setPlayerManager's
 * packets and WorldServerMulti's copies into the other dimensions); what is one of WB_*, a/b/l the values. */
enum { WB_SIZE, WB_LERP, WB_CENTER, WB_WARNING_TIME, WB_WARNING_DISTANCE, WB_DAMAGE_AMOUNT, WB_DAMAGE_BUFFER };
enum { WB_GROWING, WB_SHRINKING, WB_STATIONARY };   /* EnumBorderStatus */
typedef struct WorldBorder {
    int inited, scale8;
    double center_x, center_z;                 /* as setCenter got them (the Nether's getters divide by 8) */
    double start_diameter, end_diameter;
    int64_t start_time, end_time;
    int world_size;                            /* setSize: 29999984, MinecraftServer.getMaxWorldSize */
    double damage_amount, damage_buffer;
    int warning_time, warning_distance;
    struct World *world;                       /* whose border this is (handed to the listener) */
    void (*listener)(struct World *w, int what, double a, double b, int64_t l);
} WorldBorder;

typedef struct BlockIdMap BlockIdMap;   /* world.c: a world's block numbering (FML's id map) */
struct World {
    char dir[1024];          /* save directory ("" for none) */
    int dimension;           /* 0 overworld, -1 nether, 1 end */
    int has_sky_light;
    WorldInfo info;
    JRandom rand;
    int32_t update_lcg;      /* World.updateLCG */
    Chunk **chunk_hash;
    int chunk_hash_cap, chunk_count;
    struct TileRtTable *tile_rt;            /* tile_tick.c: the tile entities' runtime fields, this World's own */
    struct VillageCollection *villages;     /* village.c: World.villageCollection, made when first asked for */
    struct Chunk *chunk_last;               /* the last chunk world_get_chunk_if_loaded found (game thread only) */
    /* chunk_find's lookup cache (game thread only): the chunks found last, direct-mapped by the low 3 bits of each
     * coordinate; an entry holds a loaded chunk only, world_unload_chunk clears its own */
    struct WorldChunkSlot { int cx, cz; struct Chunk *c; } chunk_slots[64];
    /* changes whenever a chunk goes into or out of chunk_hash, to a value no World has had (world.c, the light
     * flood's window: what it found loaded around a position holds while this is unchanged) */
    uint64_t chunk_set_epoch;
    /* chunk_set_epoch as it was when a chunk last went out of chunk_hash (0: none has): what a cached look-up of a
     * chunk that was loaded then still finds while it is unchanged (render_chunks.c's far ring) */
    uint64_t chunk_unload_epoch;
    /* bumped whenever a chunk's dirty_sections gains a mark (render_chunks.c: the rebuild scan finds nothing new while
     * it and the chunk set are unchanged) */
    uint32_t render_dirty_gen;
    int save_cursor;                        /* hash bucket the incremental autosave stopped at */
    uint32_t chunk_loads;                   /* chunks inserted so far */
    int *forced, forced_count, forced_cap;  /* ForgeChunkManager's forced chunks (cx, cz pairs): kept loaded, ticking */
    /* ChunkProviderServer.droppedChunks (a java.util.HashSet<Long>) and loadedChunks' iteration order (fastutil's
     * Long2ObjectOpenHashMap), for a world that is not a client's: world.c, "unloading chunks" */
    struct JLongSet *dropped;
    struct FuLongMap *loaded_order;
    ScheduledTick *ticks; int tick_count, tick_cap; int64_t tick_order;
    /* WorldServer.pendingTickListEntriesHashSet: the (position, block) keys of ticks[], open addressing (world.c) */
    struct TickKey *tick_set; int tick_set_count, tick_set_cap;
    /* PathWorldListener's candidates (pathfinding.c): entity_gen counts the changes to the entity list (entity.c),
     * nav_path_gen the navigators handed a path, and nav_cache is the mobs that had one when both were last read */
    uint32_t entity_gen, nav_path_gen;
    struct NavCache { struct Entity **v; int n, cap, valid, busy; uint32_t list_gen, path_gen; } *nav_cache;
    uint32_t tile_order_seq;   /* [blocks] World.tickableTileEntities: the last order key handed out (tileentity.c) */
    int skylight_subtracted; /* World.skylightSubtracted */
    float rain_strength, prev_rain_strength, thunder_strength, prev_thunder_strength;
    BlockChangeListener on_block_change; void *listener_ctx;
    LightChangeListener on_light_change;
    ChunkUnloadListener on_chunk_unload;
    struct ChunkGenerator *generator;
    /* WorldServerMulti's DerivedWorldInfo: the Nether and the End do not own their time, weather or game rules -
     * the overworld does, and its WorldInfo is read through here. Set only for the extra worlds the server opens
     * (server.h); NULL in single player, where one dimension is loaded at a time. The scalars the rest of the code
     * reads (world_time, total_time, raining, thundering, the strengths) are copied across by the server's tick,
     * so only the game rules and the "do not advance time yourself" rule go through this pointer. */
    struct World *derived_from;
    /* WorldEntitySpawner.eligibleChunksForSpawning is a HashSet that clear() never shrinks: its table size, which
     * the order the chunks are walked in (and so every spawner draw) depends on (spawner.c) */
    int spawner_set_cap;
    /* the numbers this world's chunks store blocks by, against the engine's (world.c, FML's id map in level.dat);
     * NULL for a world with no directory */
    struct BlockIdMap *block_ids;
    /* the numbers of the other registries this world's data holds (potions, enchantments, biomes: FML/Registries),
     * against the engine's (mods_reg.c through g_world_regids_hooks); NULL without the hooks */
    void *reg_ids;
    /* the chunk batcher is meshing this World (chunks_init / chunks_shutdown). Only a rendered World defers the
     * free of an unloaded chunk until the workers are idle; every other one frees straight away (world.c). */
    int rendered;
    int is_remote;
    int read_only;          /* never write chunks or level.dat */
    int64_t session_lock_time;   /* SaveHandler.initializationTime written to session.lock (0: no lock taken) */
    int capture_block_snapshots;
    int scheduled_updates_immediate;   /* World.scheduledUpdatesAreImmediate: inside world_immediate_block_tick */
    struct EntityList *entities;
    void *map_store;        /* World.mapStorage: this save's filled maps (maps.c owns it, maps_free releases it) */
    void *game;             /* back pointer to Game */
    /* WorldServer.blockEventQueue[2] / blockEventCacheIndex (world_add_block_event, world_send_queued_block_events) */
    struct BlockEventData *block_events[2];
    int block_event_count[2], block_event_cap[2], block_event_index;
    WorldBorder border;     /* World.worldBorder: read it through world_border() */
    int update_entity_tick; /* WorldServer.updateEntityTick: ticks since the last player left (server_net.c) */
    struct GameRuleCache *rule_cache;   /* world.c: a root World's game rules, parsed (gamerule_bool/_int) */
    /* WorldServer.worldTeleporter (dimension.c): Teleporter.random, new Random(world seed) when the WorldServer is
     * made (here on first use, which draws the same numbers), and destinationCoordinateCache, whose entries
     * (struct TeleporterPortalPos, dimension.c's) world_close frees */
    struct {
        int seeded;
        JRandom rand;
        struct TeleporterPortalPos *cache;
        int cache_count, cache_cap;
    } teleporter;
    /* portal.h: the seamless portals and gravity regions in this world (NULL until a mod makes one or a save has
     * them: then every check that reads it is a NULL test) */
    struct PortalSet *portals;
};

/* ------------------------------------------------------------------ the world border (WorldBorder, world.c) */
WorldBorder *world_border(World *w);       /* World.getWorldBorder, set up on first use */
void   wb_init_default(WorldBorder *b, int nether);   /* new WorldBorder() (the Nether's when nether), no world */
double wb_center_x(const WorldBorder *b);
double wb_center_z(const WorldBorder *b);
double wb_diameter(WorldBorder *b);        /* getDiameter: a finished resize becomes setTransition(target) here */
double wb_target_size(const WorldBorder *b);
int64_t wb_time_until_target(WorldBorder *b);
int    wb_status(const WorldBorder *b);    /* WB_GROWING / WB_SHRINKING / WB_STATIONARY */
int    wb_status_color(int status);        /* EnumBorderStatus.getColor */
double wb_resize_speed(const WorldBorder *b);
double wb_min_x(WorldBorder *b);
double wb_min_z(WorldBorder *b);
double wb_max_x(WorldBorder *b);
double wb_max_z(WorldBorder *b);
int    wb_contains_block(WorldBorder *b, int x, int z);
int    wb_contains_chunk(WorldBorder *b, int cx, int cz);
int    wb_contains_bb(WorldBorder *b, AABB bb);
double wb_closest_distance(WorldBorder *b, double x, double z);
void   wb_set_center(WorldBorder *b, double x, double z);
void   wb_set_transition(WorldBorder *b, double size);                       /* setTransition(d) */
void   wb_set_transition_lerp(WorldBorder *b, double from, double to, int64_t ms);
void   wb_set_damage_amount(WorldBorder *b, double v);
void   wb_set_damage_buffer(WorldBorder *b, double v);
void   wb_set_warning_time(WorldBorder *b, int v);
void   wb_set_warning_distance(WorldBorder *b, int v);
/* the same change made through the listener's (what, a, b, l), as WorldServerMulti's listener copies it */
void   wb_apply(WorldBorder *b, int what, double a, double bv, int64_t l);
/* World.isInsideWorldBorder: the entity's position against the border, 1 block of slack each way by isOutsideBorder */
int    world_inside_border(World *w, Entity *e);
/* World.getSpawnPoint: the WorldInfo spawn, or the top of the border's centre column when the border excludes it */
void   world_spawn_point(World *w, int *x, int *y, int *z);
/* World.isBlockModifiable on a WorldServer: inside the border (spawn protection is the server's business) */
int    world_border_allows(World *w, int x, int z);

/* lifecycle */
World *world_open(const char *save_dir, int dimension);
/* WorldServerMulti: dimension `dimension` of base's save, with a copy of base's WorldInfo instead of level.dat */
World *world_open_from(const char *save_dir, int dimension, const World *base);
/* A world's block numbering (FML's id map in level.dat, see world.c): a chunk's NBT from the world's numbers into the
 * engine's as it loads, and back as it saves; one engine id as the world numbers it. world_add_mod_list_hook adds a
 * source of FML's ModList entries ({ModId, ModVersion} compounds appended to the list), at most four. */
void world_block_ids_to_engine(World *w, struct Nbt *chunk);
void world_block_ids_to_world(World *w, struct Nbt *chunk);
int  world_block_id_to_world(const World *w, int engine_id);
void world_block_ids_free(World *w);
/* the other registries' numbering (mods_reg.c sets the hooks; NULL leaves it to vanilla's, which is the game's) */
typedef struct WorldRegidsHooks {
    void *(*build)(const struct Nbt *level_root, const char *dir);
    void (*free)(void *maps);
    void (*write)(const void *maps, struct Nbt *registries);
    void (*chunk)(const void *maps, struct Nbt *chunk, int to_world);
    void (*player)(const void *maps, struct Nbt *player, int to_world);
    int (*has)(const char *registry, const char *name);   /* r4: registered now (1), not (0), not a registry it keeps (-1) */
} WorldRegidsHooks;
extern const WorldRegidsHooks *g_world_regids_hooks;
/* a player's compound (playerdata, level.dat's Player) from the world's numbers to the engine's, or back */
void world_regids_player_translate(World *w, struct Nbt *player, int to_world);
/* [fgmisc] FML's missing mappings (GameData.injectSnapshot, world.c): the registries and entries a world's saved map
 * names that the game does not have now. world_missing_read fills m from <dir>/level.dat (unknown registries, missing
 * blocks not marked dummied, missing items; each DEFAULT); g_mods_missing_hook (mods.c, for the Forge layer's
 * RegistryEvent.MissingMappings) sets each entry's action and a REMAP's target; world_missing_defaulted counts what
 * nobody answered (what FML asks about); world_missing_apply makes the answers the next world's that opens (the
 * remaps, the registries let go). world_registry_known adds a registry the game has (the Forge layer's own). */
enum { MISSING_DEFAULT, MISSING_IGNORE, MISSING_WARN, MISSING_FAIL, MISSING_REMAP };   /* MissingMappings.Action */
typedef struct {
    char registry[48];            /* "minecraft:blocks", "minecraft:items" */
    char name[160];
    int id;                       /* the world's number for it */
    int action;
    char target[160];             /* REMAP: the name it is now */
} WorldMissingEntry;
typedef struct WorldMissing {
    WorldMissingEntry *e;
    int count, cap;
    char (*unknown)[96];          /* the registries nobody has now */
    int unknown_count;
} WorldMissing;
int  world_missing_read(const char *dir, WorldMissing *m);
void world_missing_free(WorldMissing *m);
int  world_missing_defaulted(const WorldMissing *m);
void world_missing_apply(const char *dir, const WorldMissing *m);
void world_registry_known(const char *name);
extern void (*g_mods_missing_hook)(WorldMissing *m);
extern int (*g_world_registry_hook)(const char *name);   /* the Forge layer: it has this registry (RegistryManager.ACTIVE) */
/* r4: the Forge layer: its registry has this entry now (1), not (0) */
extern int (*g_world_registry_entry_hook)(const char *registry, const char *name);
/* r4: what world_missing_apply recorded for the world in dir: the name a missing entry was remapped to (NULL for none),
 * and whether a missing entry was let go (not remapped: FML loads nothing for it, and its number is free) */
const char *world_missing_remap(const char *dir, const char *registry, const char *name);
int  world_missing_dropped(const char *dir, const char *registry, const char *name);
/* r4: a structure template's compound (Template.writeToNBT) from the world's registry numbers to the engine's, or back */
void world_regids_template_translate(World *w, struct Nbt *root, int to_world);
void world_add_mod_list_hook(void (*fn)(struct Nbt *list));   /* loads level.dat (falls back to level.dat_old) */
/* WorldProvider.hasSkyLight / isSurfaceWorld / getFogColor (0xRRGGBB, -1 = the renderer's own) by dimension number;
 * a mod dimension answers through the hook, which mods.c installs (world.c) */
enum { WORLD_DIM_HAS_SKY, WORLD_DIM_SURFACE, WORLD_DIM_FOG, WORLD_DIM_CELESTIAL /* angle * 1e6, -1 = vanilla's day */,
       WORLD_DIM_RESPAWN, WORLD_DIM_MOON /* [luaevents] WorldProvider.getMoonPhase: 0..7, -1 = vanilla's */ };
/* [luaevents] level.dat as it is written (block_ids_write): the mods' own part of it (mods.c: Forge's DimensionData) */
extern void (*g_world_fml_write_hook)(struct Nbt *root);
extern int (*g_world_mod_dimension_hook)(int dimension, int what);   /* -1 = not a mod dimension */
int world_dimension_has_sky(int dimension);
int world_dimension_is_surface(int dimension);
int world_dimension_fog_color(int dimension);
World *world_create(const char *save_dir, const char *name, int64_t seed, int game_type, const char *generator);
void   world_save_all(World *w);
/* saves and frees. Whoever opened a World closes it, once: a World the server opened (server.h, world_owned) is the
 * server's to close in server_stop, and nobody else may close it afterwards. A second close is refused with a warning
 * rather than reading freed memory (the open worlds are tracked by pointer). */
void   world_close(World *w);
void   world_adopt(World *w);          /* a World built by hand (not world_open / world_create) that world_close frees */
int    world_is_open(const World *w);  /* made and not closed yet */
int    world_load_info(const char *save_dir, WorldInfo *info);
int    world_save_info(const char *save_dir, WorldInfo *info);   /* SaveHandler.saveWorldInfo without an open World */
/* SaveHandler.setSessionLock: write the session start time (ms) to <dir>/session.lock; the game calls it once per play
 * session (a dimension change carries session_lock_time over). No-op for read-only worlds. */
int    world_session_lock(World *w);
/* SaveHandler.checkSessionLock: 1 when session.lock still holds this session's time (or no lock was taken) */
int    world_check_session_lock(World *w);
/* SaveHandler.writePlayerData: playerdata/<uuid>.dat via <uuid>.dat.tmp (player NBT with an unnamed root) */
int    world_write_player_data(World *w, const Nbt *player, const char *uuid);
/* a gzipped NBT file written on the chunk writer thread (serialised now); via_tmp: <path>.tmp renamed over <path> */
void   world_write_nbt_file(const char *path, const Nbt *root, int via_tmp);
/* SaveHandler.readPlayerData (without the DataFixer step): NULL when there is no such file */
Nbt   *world_read_player_data(World *w, const char *uuid);
/* IntegratedPlayerList.writePlayerData: level.dat's Data/Player, the integrated server host's own copy. Takes a
 * copy of the compound; w->info.player points at it afterwards. */
void   world_set_host_player(World *w, const Nbt *player);

/* chunks */
Chunk *world_get_chunk(World *w, int cx, int cz);         /* loads or generates */
Chunk *world_get_chunk_if_loaded(World *w, int cx, int cz);
/* a chunk forced (on) or released (off) - Forge's ForgeChunkManager: not unloaded, random-ticked as near a player,
 * and loaded now when forced on the world's own thread; and whether it is */
void   world_force_chunk(World *w, int cx, int cz, int on);
int    world_chunk_forced(const World *w, int cx, int cz);
int    world_is_chunk_loaded(World *w, int cx, int cz);
/* [simperf] the loaded chunk or NULL, as world_is_chunk_loaded finds it: unlike world_get_chunk_if_loaded it leaves
 * Chunk.unload_queued alone (bookkeeping that vanilla does without touching a chunk uses it) */
Chunk *world_chunk_peek(World *w, int cx, int cz);
int    world_is_area_loaded(World *w, int x0, int y0, int z0, int x1, int y1, int z1);
/* World.isAreaLoaded(x - 32, 0, z - 32, x + 32, 0, z + 32, true), the test World.updateEntityWithOptionalForce makes
 * before every entity's update: the same answer, kept with the middle chunk while no chunk comes or goes */
int    world_is_entity_area_loaded(World *w, int x, int z);
void   world_unload_chunk(World *w, int cx, int cz);
/* Unloading chunks as ChunkProviderServer does (world.c), for a world that is not a client's. queue_unload is
 * queueUnload: the chunk goes into droppedChunks unless WorldProvider.canDropChunk keeps it (the overworld's spawn
 * chunks, World.isSpawnChunk); any access to it before the next unload_queued (world_get_chunk_if_loaded, so every
 * block, light and entity access, as getLoadedChunk) takes it off again. queue_unload_all is queueUnloadAll, or with
 * keep WorldServer.saveAllChunks' loop: every loaded chunk keep does not claim, in loadedChunks' order.
 * unload_queued is ChunkProviderServer.tick: up to 100 of droppedChunks still queued are saved and unloaded, in the
 * set's order, every one looked at leaving the set. */
void   world_queue_unload(World *w, int cx, int cz);
void   world_queue_unload_all(World *w, int (*keep)(World *w, int cx, int cz));
void   world_unload_queued(World *w);
/* World.isSpawnChunk: the chunk's centre within 128 blocks (each axis) of World.getSpawnPoint */
int    world_is_spawn_chunk(World *w, int cx, int cz);
/* WorldProvider.canRespawnHere: the overworld, or a mod dimension that says so (the hook's WORLD_DIM_RESPAWN) */
int    world_dimension_can_respawn(int dimension);
/* WorldSettings as GuiCreateWorld builds it. generator_options is the superflat / customized string ("" = default). */
typedef struct WorldSettings {
    int64_t seed;
    int game_type;                 /* 0 survival, 1 creative, 2 adventure, 3 spectator */
    int hardcore, allow_commands, map_features, bonus_chest;
    const char *generator;         /* "default", "flat", "largeBiomes", "amplified", "customized", "debug_all_block_states" */
    const char *generator_options;
} WorldSettings;
World *world_create_with(const char *dir, const char *name, const WorldSettings *ws);
/* The World world_create_with is making, while its spawn search (WorldServer.initialize) loads and generates chunks
 * before any server holds it; NULL otherwise. sv_world answers it for its dimension meanwhile, so what the mod layers
 * ask about the world then (its seed, biomes, blocks: a Forge carver's World.getSeed) is this world's, as it is
 * under vanilla, where the WorldServer exists before initialize runs. */
extern World *g_world_creating;
/* portal.h: a world's seamless portals - loaded as a server world opens, saved with it, freed as it closes (NULL
 * until portal_init / the first portal set; world.c calls them) */
extern void (*g_world_portal_load_hook)(World *w);
extern void (*g_world_portal_save_hook)(World *w);
extern void (*g_world_portals_free_hook)(World *w);
void   world_request_chunks(World *w, int cx, int cz, int radius, int max_per_call);
int    gamerule_int(World *w, const char *name, int def);   /* "true"/"false" -> 1/0, numbers as is */
/* GameRules (world.c): the root World's rules (DerivedWorldInfo); gamerule_bool / gamerule_int are getBoolean /
 * getInt with def for a rule the world does not have; gamerule_set is setOrCreateGameRule, the only writer;
 * gamerule_value_bool / _int parse a rule's string as GameRules.Value.setValue does */
int    gamerule_bool(World *w, const char *name, int def);
void   gamerule_set(World *w, const char *name, const char *value);
int    gamerule_value_bool(const char *v);
int    gamerule_value_int(const char *v);
int    gamerule_int_value(World *w, const char *name, int def);   /* the same as gamerule_int (an older name) */
/* Autosave a few chunks at a time (see world.c); call once per frame while playing. */
int    world_save_incremental(World *w, double budget_seconds);
/* Same, but gives up once budget_seconds of wall time has been spent loading/generating (0 = no limit). */
void   world_request_chunks_budget(World *w, int cx, int cz, int radius, int max_per_call, double budget_seconds);

/* region IO (region.c) */
Nbt   *region_read_chunk(const char *region_dir, int cx, int cz);
int    region_chunk_exists(const char *region_dir, int cx, int cz);   /* saved or queued, without reading it */
void   world_prefetch_chunk(World *w, int cx, int cz);                /* gen_prefetch or gen_prefetch_read, as fits */
/* whether chunk (cx, cz) of w is being generated on this thread right now (it is not in the world yet) */
int    world_chunk_generating(World *w, int cx, int cz);
/* frees a chunk that was never put into a world (one gen_generate_chunk made for a mod to look at) */
void   world_chunk_free(Chunk *c);
int    region_write_chunk(const char *region_dir, int cx, int cz, const Nbt *chunk);
void   region_close_all(void);
void   region_flush(void);            /* waits until every queued chunk save is on disk */
int    region_pending_saves(void);
void   region_submit_job(void (*fn)(void *arg), void *arg);   /* runs on the chunk writer thread, in queue order */
Chunk *chunk_from_nbt(World *w, const Nbt *root, int cx, int cz);
Nbt   *chunk_to_nbt(World *w, const Chunk *c);
/* a saved section's Blocks / Add / Data (add, data NULL when absent) to its stored legacy values, and back (data and
 * add written whole; returns whether any id needs Add): chunk_from_nbt's and chunk_to_nbt's, on the vector kernels
 * of src/simd.c where the CPU has them */
void   section_from_arrays(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t out[4096]);
int    section_to_arrays(const uint16_t in[4096], uint8_t blocks[4096], uint8_t data[2048], uint8_t add[2048]);
void   section_recalc_refs(ChunkSection *s);   /* blockRefCount and tickRefCount from the blocks */

/* block access */
BState world_get_state(World *w, int x, int y, int z);            /* stored state (no actual-state) */
/* WorldServer.getBlockState's provideChunk: while w is named here (on this thread), world_get_state and what reads
 * through it (world_is_air) load or generate a chunk of w that is not loaded instead of answering air, as vanilla's
 * server does for every read. Only for code whose vanilla original reads across unloaded chunks (dimension.c's
 * Teleporter); the chunk's own loading and populating run with it off. NULL turns it off; returns what was set. */
World *world_load_on_read(World *w);
BState world_get_actual_state(World *w, int x, int y, int z);
int    world_set_state(World *w, int x, int y, int z, BState s, int flags);
int    world_set_state_raw(World *w, int x, int y, int z, BState s);   /* ExtendedBlockStorage.set: the block alone */
int    world_set_air(World *w, int x, int y, int z);
int    world_destroy_block(World *w, int x, int y, int z, int drop);
int    world_is_air(World *w, int x, int y, int z);
int    world_get_height(World *w, int x, int z);                  /* heightmap */
int    world_get_top_solid_or_liquid(World *w, int x, int z);
int    world_get_precipitation_height(World *w, int x, int z);  /* Chunk.getPrecipitationHeight */
int    world_get_biome(World *w, int x, int z);

/* lighting */
int    world_get_light_for(World *w, LightType t, int x, int y, int z);  /* raw stored value */
void   world_set_light_for(World *w, LightType t, int x, int y, int z, int v);
int    world_get_light_from_neighbors_for(World *w, LightType t, int x, int y, int z);
int    world_get_combined_light(World *w, int x, int y, int z, int min_block_light); /* packed lightmap coords */
int    world_get_light(World *w, int x, int y, int z, int check_neighbors);         /* with skylight subtracted */
int    world_can_see_sky(World *w, int x, int y, int z);
void   world_check_light(World *w, int x, int y, int z);
/* A thread that has ticked a world is ending (the integrated server's, at every Save and Quit): the scratch arrays it
 * kept for itself go with it - the light flood's queue (world.c), the entity queries' and the drop capture's
 * (entity.c), the piston's push list (blocks_redstone.c). They are thread-local, so nothing else frees them, and a
 * new server thread makes its own. */
void   world_thread_exit(void);
void   entity_thread_exit(void);
void   blocks_redstone_thread_exit(void);
/* Chunk.setSkylightUpdated: flags every column for the gap recheck and runs it (Chunk.checkLight's last step) */
void   world_chunk_set_skylight_updated(World *w, Chunk *c);
/* Chunk.enqueueRelightChecks: one step (8 columns) of the relight sweep queued by queued_light_checks */
void   world_chunk_enqueue_relight_checks(World *w, Chunk *c);
/* WorldServer.playerCheckLight: World.checkLight at a random spot within 5 blocks of a player (uses w->rand), at the
 * given player's position - the draw of the player is the server's, over its own list (server_net.c) */
void   world_check_light_near(World *w, double px, double py, double pz);
/* WorldServer.updateBlocks over a chunk list (PlayerChunkMap.getChunkIterator's order): per chunk the relight
 * step, Chunk.onTick, the thunder roll, the ice and snow column and the random ticks; a debug world only ticks.
 * between (may be NULL) is called between two chunks, where the world is whole: the server lets a client thread
 * waiting for the mods' tick lock in there (server_net.c), the chunks' light work being long while a world loads. */
void   world_update_blocks_chunks(World *w, Chunk **chunks, int n, void (*between)(void));
/* Pins a chunk against unloading while an off-thread mesh build reads it (see chunk_release in world.c). Both calls
 * are made by the game thread: +1 when a build is queued, -1 when its result is collected. */
void   world_chunk_render_ref(Chunk *c, int delta);
/* ChunkCache for an off-thread chunk mesh build: while a view is installed on this thread every chunk lookup is
 * answered from its 3x3 array, so the batcher never walks the chunk hash the game thread may be rehashing. The
 * argument is a WorldChunkView; anything outside the 3x3 reads as unloaded, exactly as ChunkCache returns air. */
typedef struct WorldChunkView { int cx0, cz0; Chunk *c[9]; } WorldChunkView;
void   world_chunk_view_begin(void *view);
void   world_chunk_view_end(void);
int    world_chunk_view_active(void);   /* [simperf] this thread is a mesh build's (writes no chunk bookkeeping) */
/* A mesh build's block and light cache: a 20^3 window (the section and two blocks around it, as far as face culling,
 * ambient occlusion and fluid heights reach). While installed on the calling thread, world_get_state and
 * world_get_light_for answer positions inside the window from it - the states copied in by _begin, the light read
 * once on first use - with exactly what the uncached path returns. Anything outside the window goes the usual way.
 * Install it after the chunk view, remove it before. */
#define WORLD_SCACHE_N 20
typedef struct WorldSectionCache {
    int x0, y0, z0;                                                   /* world position of the window's corner */
    BState state[WORLD_SCACHE_N * WORLD_SCACHE_N * WORLD_SCACHE_N];   /* index (y * N + z) * N + x */
    uint8_t sky[WORLD_SCACHE_N * WORLD_SCACHE_N * WORLD_SCACHE_N];    /* 0xFF until first read */
    uint8_t blk[WORLD_SCACHE_N * WORLD_SCACHE_N * WORLD_SCACHE_N];
    uint8_t opaque[WORLD_SCACHE_N * WORLD_SCACHE_N * WORLD_SCACHE_N];  /* blk_opaque of state[] */
} WorldSectionCache;
void   world_section_cache_begin(World *w, WorldSectionCache *c, int x0, int y0, int z0);
void   world_section_cache_end(void);
/* The cache world_get_state and world_get_light_for would answer w's positions from on this thread, or NULL: for the
 * block renderer's ambient occlusion and light reads, which take it once and index it themselves
 * (world_scache_index), falling back on those two calls outside the window - and, for light, where a slot has not
 * been read yet (0xFF: SC_LIGHTPREFILL=0). The same values, without a call and a thread-local read per position. */
WorldSectionCache *world_section_cache_for(const World *w);
static inline int world_scache_index(const WorldSectionCache *sc, int x, int y, int z) {
    unsigned dx = (unsigned)x - (unsigned)sc->x0, dy = (unsigned)y - (unsigned)sc->y0, dz = (unsigned)z - (unsigned)sc->z0;
    if (dx >= WORLD_SCACHE_N || dy >= WORLD_SCACHE_N || dz >= WORLD_SCACHE_N) return -1;
    return (int)((dy * WORLD_SCACHE_N + dz) * WORLD_SCACHE_N + dx);
}
int    world_pending_free_count(void);           /* unloaded chunks still waiting for a quiet moment to be freed */
/* Frees p with free_fn once no chunk mesh build can be reading it (with the unloaded chunks, world_free_unreferenced_
 * chunks); at once for a World the batcher is not meshing. For a chunk part the game thread replaces in place. */
void   world_retire(World *w, void *p, void (*free_fn)(void *));
/* SC_STREAMLOG: how many chunks world_get_chunk has generated and how many it has read off disk since the last
 * call, and the wall seconds each cost. Reading them resets the counters. Purely an instrument; no caller in the
 * game depends on it. */
void   world_stream_counters(int *generated, int *from_disk, double *gen_seconds, double *disk_seconds);
/* Chunks a world with no generator (the client's own) fabricated empty because nothing had sent them yet. */
int    world_stream_stub_count(void);
/* The same window's wall seconds inside gen_populate_around and inside world_get_chunk as a whole, counted only
 * for the outermost call so a cascade's cost lands on the populate that caused it. Reading them resets. */
void   world_stream_phases(double *populate_seconds, double *load_seconds);
/* Resolves every biome of a chunk on the game thread, so a batcher thread never has to enter the GenLayer stack. */
void   world_ensure_biomes(World *w, Chunk *c);
/* Frees the chunks whose unload was held over. The caller must know that no mesh build is queued or running, since
 * a worker may be walking the chunk hash; render_chunks.c is the only caller and checks that. Game thread only. */
void   world_free_unreferenced_chunks(void);
void   world_generate_sky_light_map(World *w, Chunk *c);
void   world_calculate_skylight_subtracted(World *w, float partial);
float  world_get_celestial_angle(World *w, float partial);
float  world_get_sun_brightness(World *w, float partial);
int    world_get_moon_phase(World *w);

/* updates */
void   world_notify_neighbors(World *w, int x, int y, int z, const Block *changed, int update_observers);
void   world_neighbor_changed(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz);
/* World.updateComparatorOutputLevel: the comparators (and the blocks behind them) beside x y z, whose block b changed */
void   world_update_comparator_output(World *w, int x, int y, int z, const Block *b);
void   world_schedule_update(World *w, int x, int y, int z, const Block *b, int delay, int priority);
/* World.immediateBlockTick: s's updateTick now, with rand, and every tick scheduled meanwhile run at once too */
void   world_immediate_block_tick(World *w, int x, int y, int z, BState s, JRandom *rand);
int    world_is_update_scheduled(World *w, int x, int y, int z, const Block *b);   /* WorldServer.isUpdateScheduled */
/* drops the pending ticks from index n of w->ticks on (the tests' way of forgetting what setting up a scene scheduled):
 * the list and its key set together, which assigning tick_count would not do */
void   world_truncate_scheduled_ticks(World *w, int n);
int    world_is_block_tick_pending(World *w, int x, int y, int z, const Block *b); /* WorldServer.isBlockTickPending */
void   world_schedule_block_update(World *w, int x, int y, int z, const Block *b, int delay, int priority); /* chunk load */
void   world_tick(World *w);        /* scheduled ticks, random ticks, time, weather */
void   world_update_weather(World *w);      /* World.updateWeather: WorldServer.tick's first step */
void   world_initial_weather(World *w);     /* World.calculateInitialWeather, when a world is opened */
void   world_tick_after_weather(World *w);  /* the skylight, the clock and tickUpdates, after the spawner */
void   world_mark_render_dirty(World *w, int x0, int y0, int z0, int x1, int y1, int z1);
void   world_add_block_event(World *w, int x, int y, int z, const Block *b, int id, int param);
void   world_send_queued_block_events(World *w);   /* WorldServer.sendQueuedBlockEvents, end of the world tick */
/* WorldServer.fireBlockEvent's SPacketBlockAction: called for every queued event the block accepted (the server
 * installs it; NULL otherwise) */
extern void (*g_block_event_hook)(World *w, int x, int y, int z, int block, int id, int param);
/* WorldServer.sendBlockBreakProgress -> ServerWorldEventHandler: SPacketBlockBreakAnim to the other players within
 * 32 blocks. Returns 1 when w is a world the server owns (the server installs it; NULL otherwise). */
extern int (*g_block_break_progress_hook)(World *w, int breaker, int x, int y, int z, int progress);

/* redstone helpers (World.isBlockPowered etc.) */
int    world_get_strong_power(World *w, int x, int y, int z, Facing f);
int    world_get_redstone_power(World *w, int x, int y, int z, Facing f);
int    world_is_side_powered(World *w, int x, int y, int z, Facing f);
int    world_is_block_powered(World *w, int x, int y, int z);
int    world_get_indirect_power(World *w, int x, int y, int z);

/* collision / ray tracing */
void   world_get_collision_boxes(World *w, Entity *e, AABB area, BoxList *out);
int    world_collides_with_any(World *w, Entity *e, AABB area);
int    world_check_block_collision(World *w, AABB bb);   /* World.checkBlockCollision: anything not air */
int    world_is_material_in_bb(World *w, AABB area, const Material *m);
int    world_is_flammable_within(World *w, AABB area);

typedef enum { HIT_MISS, HIT_BLOCK, HIT_ENTITY } HitType;
typedef struct {
    HitType type;
    int x, y, z;
    Facing face;
    Vec3d hit;
    Entity *entity;
} RayHit;
RayHit world_ray_trace(World *w, Vec3d from, Vec3d to, int stop_on_liquid, int ignore_no_box, int return_last_uncollidable);

/* biome_colors.c */
int biome_grass_color(World *w, int x, int y, int z);
int biome_foliage_color(World *w, int x, int y, int z);
int biome_water_color(World *w, int x, int y, int z);
void biome_colors_init(void);   /* GrassColorReloadListener / FoliageColorReloadListener */

/* region.c */
void region_prewarm(void);   /* its file and queue mutexes, forced on this thread */

/* render_entities.c */
void world_send_block_break_progress(World *w, int breaker, int x, int y, int z, int progress);

/* world.c */
int world_collect_ticks_for_chunk(World *w, int cx, int cz, Nbt *list);
int    world_pending_ticks_in(World *w, int x0, int z0, int x1, int z1, ScheduledTick **out);   /* WorldServer.getPendingBlockUpdates(box) */
void world_random_ticks(World *w, int pcx, int pcz, int radius);

#endif
