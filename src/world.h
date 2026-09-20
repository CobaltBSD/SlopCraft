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
    uint8_t has_live_entities;              /* set by the save pass: this chunk currently holds entities */
    int64_t inhabited_time;
    Nbt *entities_nbt;         /* raw entity/tile entity NBT kept for round-tripping until entities are live */
    Nbt *tile_entities_nbt;
    Nbt *tile_ticks_nbt;
    struct Chunk *hash_next;
    int render_refs;                        /* chunk mesh builds in flight that read this chunk (game thread only) */
    uint8_t biomes_ready;                   /* every biomes[] entry resolved, so no reader needs the generator */
    int queued_light_checks;                /* Chunk.queuedLightChecks: 4096 = nothing queued */
    uint8_t needs_sky_recheck;
    uint8_t dirty_sections[CHUNK_SECTIONS]; /* render dirtiness */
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

struct World {
    char dir[1024];          /* save directory ("" for none) */
    int dimension;           /* 0 overworld, -1 nether, 1 end */
    int has_sky_light;
    WorldInfo info;
    JRandom rand;
    int32_t update_lcg;      /* World.updateLCG */
    Chunk **chunk_hash;
    int chunk_hash_cap, chunk_count;
    int save_cursor;                        /* hash bucket the incremental autosave stopped at */
    int unload_cursor;                      /* hash bucket world_unload_far_chunks looks at next */
    ScheduledTick *ticks; int tick_count, tick_cap; int64_t tick_order;
    int skylight_subtracted; /* World.skylightSubtracted */
    float rain_strength, prev_rain_strength, thunder_strength, prev_thunder_strength;
    BlockChangeListener on_block_change; void *listener_ctx;
    LightChangeListener on_light_change;
    struct ChunkGenerator *generator;
    int is_remote;
    int read_only;          /* never write chunks or level.dat */
    int64_t session_lock_time;   /* SaveHandler.initializationTime written to session.lock (0: no lock taken) */
    int capture_block_snapshots;
    struct EntityList *entities;
    void *game;             /* back pointer to Game */
    /* WorldServer.blockEventQueue[2] / blockEventCacheIndex (world_add_block_event, world_send_queued_block_events) */
    struct BlockEventData *block_events[2];
    int block_event_count[2], block_event_cap[2], block_event_index;
};

/* lifecycle */
World *world_open(const char *save_dir, int dimension);   /* loads level.dat (falls back to level.dat_old) */
World *world_create(const char *save_dir, const char *name, int64_t seed, int game_type, const char *generator);
void   world_save_all(World *w);
void   world_close(World *w);                              /* saves and frees */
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

/* chunks */
Chunk *world_get_chunk(World *w, int cx, int cz);         /* loads or generates */
Chunk *world_get_chunk_if_loaded(World *w, int cx, int cz);
int    world_is_chunk_loaded(World *w, int cx, int cz);
int    world_is_area_loaded(World *w, int x0, int y0, int z0, int x1, int y1, int z1);
void   world_unload_chunk(World *w, int cx, int cz);
void   world_unload_far_chunks(World *w, int cx, int cz, int radius);
/* WorldSettings as GuiCreateWorld builds it. generator_options is the superflat / customized string ("" = default). */
typedef struct WorldSettings {
    int64_t seed;
    int game_type;                 /* 0 survival, 1 creative, 2 adventure, 3 spectator */
    int hardcore, allow_commands, map_features, bonus_chest;
    const char *generator;         /* "default", "flat", "largeBiomes", "amplified", "customized", "debug_all_block_states" */
    const char *generator_options;
} WorldSettings;
World *world_create_with(const char *dir, const char *name, const WorldSettings *ws);
void   world_request_chunks(World *w, int cx, int cz, int radius, int max_per_call);
int    gamerule_int(World *w, const char *name, int def);   /* "true"/"false" -> 1/0, numbers as is */
/* Autosave a few chunks at a time (see world.c); call once per frame while playing. */
int    world_save_incremental(World *w, double budget_seconds);
/* Same, but gives up once budget_seconds of wall time has been spent loading/generating (0 = no limit). */
void   world_request_chunks_budget(World *w, int cx, int cz, int radius, int max_per_call, double budget_seconds);

/* region IO (region.c) */
Nbt   *region_read_chunk(const char *region_dir, int cx, int cz);
int    region_write_chunk(const char *region_dir, int cx, int cz, const Nbt *chunk);
void   region_close_all(void);
void   region_flush(void);            /* waits until every queued chunk save is on disk */
int    region_pending_saves(void);
void   region_submit_job(void (*fn)(void *arg), void *arg);   /* runs on the chunk writer thread, in queue order */
Chunk *chunk_from_nbt(World *w, const Nbt *root, int cx, int cz);
Nbt   *chunk_to_nbt(World *w, const Chunk *c);

/* block access */
BState world_get_state(World *w, int x, int y, int z);            /* stored state (no actual-state) */
BState world_get_actual_state(World *w, int x, int y, int z);
int    world_set_state(World *w, int x, int y, int z, BState s, int flags);
int    world_set_air(World *w, int x, int y, int z);
int    world_destroy_block(World *w, int x, int y, int z, int drop);
int    world_is_air(World *w, int x, int y, int z);
int    world_get_height(World *w, int x, int z);                  /* heightmap */
int    world_get_top_solid_or_liquid(World *w, int x, int z);
int    world_get_precipitation_height(World *w, int x, int z);  /* Chunk.getPrecipitationHeight */
int    world_get_biome(World *w, int x, int z);
int    world_is_valid(int y);

/* lighting */
int    world_get_light_for(World *w, LightType t, int x, int y, int z);  /* raw stored value */
void   world_set_light_for(World *w, LightType t, int x, int y, int z, int v);
int    world_get_light_from_neighbors_for(World *w, LightType t, int x, int y, int z);
int    world_get_combined_light(World *w, int x, int y, int z, int min_block_light); /* packed lightmap coords */
int    world_get_light(World *w, int x, int y, int z, int check_neighbors);         /* with skylight subtracted */
int    world_can_see_sky(World *w, int x, int y, int z);
void   world_check_light(World *w, int x, int y, int z);
/* Pins a chunk against unloading while an off-thread mesh build reads it (see chunk_release in world.c). Both calls
 * are made by the game thread: +1 when a build is queued, -1 when its result is collected. */
void   world_chunk_render_ref(Chunk *c, int delta);
/* ChunkCache for an off-thread chunk mesh build: while a view is installed on this thread every chunk lookup is
 * answered from its 3x3 array, so the batcher never walks the chunk hash the game thread may be rehashing. The
 * argument is a WorldChunkView; anything outside the 3x3 reads as unloaded, exactly as ChunkCache returns air. */
typedef struct WorldChunkView { int cx0, cz0; Chunk *c[9]; } WorldChunkView;
void   world_chunk_view_begin(void *view);
void   world_chunk_view_end(void);
int    world_pending_free_count(void);           /* unloaded chunks still waiting for a quiet moment to be freed */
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
void   world_schedule_update(World *w, int x, int y, int z, const Block *b, int delay, int priority);
int    world_is_update_scheduled(World *w, int x, int y, int z, const Block *b);   /* WorldServer.isUpdateScheduled */
int    world_is_block_tick_pending(World *w, int x, int y, int z, const Block *b); /* WorldServer.isBlockTickPending */
void   world_schedule_block_update(World *w, int x, int y, int z, const Block *b, int delay, int priority); /* chunk load */
void   world_tick(World *w);        /* scheduled ticks, random ticks, time, weather */
void   world_mark_render_dirty(World *w, int x0, int y0, int z0, int x1, int y1, int z1);
void   world_add_block_event(World *w, int x, int y, int z, const Block *b, int id, int param);
void   world_send_queued_block_events(World *w);   /* WorldServer.sendQueuedBlockEvents, end of the world tick */

/* redstone helpers (World.isBlockPowered etc.) */
int    world_get_strong_power(World *w, int x, int y, int z, Facing f);
int    world_get_redstone_power(World *w, int x, int y, int z, Facing f);
int    world_is_side_powered(World *w, int x, int y, int z, Facing f);
int    world_is_block_powered(World *w, int x, int y, int z);
int    world_is_block_indirectly_powered(World *w, int x, int y, int z);
int    world_get_indirect_power(World *w, int x, int y, int z);

/* collision / ray tracing */
void   world_get_collision_boxes(World *w, Entity *e, AABB area, BoxList *out);
int    world_collides_with_any(World *w, Entity *e, AABB area);
int    world_contains_material(World *w, AABB area, const Material *m);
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

#endif
