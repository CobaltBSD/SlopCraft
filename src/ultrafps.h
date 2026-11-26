/* ultrafps.h - UltraFPS mode (docs/DESIGN.md "UltraFPS Mode"; the manual's chapter "UltraFPS" and
 * docs/parity/ultrafps.md list every deviation it makes).
 *
 * The mode is off unless the client is started with --ultrafps, and with it off nothing here changes anything: every
 * hook in the engine reads one of the UF_* macros below, which are the vanilla value whenever g_ultrafps is 0, so
 * normal mode stays exactly as it was. With it on, the client trades fidelity for speed and memory in the places a
 * constrained machine pays most - what is drawn, how much of it, at what resolution, and what is kept resident - and
 * unlocks the "UltraFPS Settings" screen (reached from Video Settings) that sets each trade separately.
 *
 * What the mode may never change (DESIGN.md: "Compatibility/worldgen must still be identical"): saves are read and
 * written as vanilla writes them, the network protocol is untouched, servers stay fully playable, and terrain
 * generation is bit-identical. Most settings change only what is drawn, heard or kept in memory. Two change what
 * the world does - DESIGN.md allows that under the mode ("everything else is fair game") - and they are opt-in (off
 * by default) and act only on the integrated server, never on a server the client merely plays on: Far Mob AI (with
 * its Far Mob Range) and Turbo Redstone (ultra_sim_* below). With them off the simulation is vanilla's.
 * RNG calls the client makes while deciding what to draw (calculateParticleLevel's rolls, for instance) are kept in
 * vanilla's order even where the result is then thrown away, so a client-side random sequence never shifts under a
 * setting.
 *
 * The Forge layer does not run under UltraFPS (DESIGN.md: "compatible with the LuaJIT mod loader, but not the Forge
 * layer"): the game says so in the log and on the Mods screen and loads no .jar mod. Lua mods load as always.
 *
 * The settings live in <gamedir>/ultrafps.txt, "key:value" lines like options.txt's, so options.txt stays exactly
 * the file vanilla reads and writes. A key the file does not have keeps its default. */
#ifndef SC_ULTRAFPS_H
#define SC_ULTRAFPS_H

extern int g_ultrafps;   /* --ultrafps was given; never changes after start-up */

typedef struct UltraSettings {
    /* work per frame */
    int builder_threads;     /* chunk batcher threads: 0 = automatic (cores - 1), else 1..8; takes effect at start */
    int chunk_uploads;       /* finished section meshes swapped in per frame: 0 = vanilla's time budget, else a count */
    int render_scale;        /* percent of the window the world is drawn at, then scaled up: 25..100 */
    int frame_cap;           /* 0 = Video Settings' Max Framerate, else this frame rate */
    int unfocused_fps;       /* frame rate while the window has no focus: 0 = no separate cap */
    /* what is drawn */
    int entity_distance;     /* percent of vanilla's entity render distance: 25..100 */
    int tile_distance;       /* block entity render distance in blocks: 8..64 (vanilla 64; beacons and end gateways
                                keep their 256) */
    int particle_distance;   /* blocks around the camera particles spawn in: 4..32 (vanilla 32) */
    int particle_limit;      /* live particles per draw list: 256..16384 (vanilla 16384) */
    int animated_textures;   /* water, lava, fire, portal ... advance (1) or hold their first frame (0) */
    int sky, stars, sun_moon, fog, vignette, weather;   /* each 1 = drawn as vanilla, 0 = left out */
    int biome_blend;         /* 1 = vanilla's 3x3 biome colour average for grass, foliage and water; 0 = the block's
                                own biome only */
    int item_lod;            /* 0 = dropped item stacks drawn with vanilla's several models; 1 = one model */
    int entity_lod;          /* blocks beyond which mobs lose armour, held items and name tags: 0 = never */
    int lightmap_rate;       /* client ticks between lightmap recomputations: 1 (vanilla) .. 10 */
    int sound_channels;      /* simultaneous non-streaming sounds: 4..28 (vanilla 28) */
    /* resolution and memory */
    int texture_scale;       /* block atlas resolution: 0 full, 1 half, 2 quarter, 3 eighth (needs a reload) */
    int atlas_limit;         /* largest atlas side in pixels: 0 = what the driver allows, else 1024..8192 */
    int mesh_copies;         /* 1 = keep the CPU copy of every opaque section mesh after upload; 0 = drop it when
                                the GL can rebuild a region buffer without it (vanilla keeps none; normal mode drops) */
    int sound_cache_mb;      /* decoded sound kept in memory, MB: 0 = unlimited (vanilla) */
    /* drawing, continued */
    int model_batch;         /* 1 = an entity model's parts transformed on the CPU and drawn as one array per model
                                render; 0 = vanilla's display list and matrix calls per part */
    int clouds;              /* 0 = Video Settings' Clouds, 1 = at most fast (flat), 2 = none */
    /* the simulation: the integrated server only (see "The simulation" above) */
    int mob_ai_rate;         /* a far mob's AI runs every Nth tick: 1 (vanilla) .. 4 */
    int mob_ai_distance;     /* blocks from every player beyond which a mob is "far": 16..128 */
    int turbo_wire;          /* 1 = redstone wire power recomputed per wire network instead of per wire */
} UltraSettings;

extern UltraSettings g_ultra;

void ultra_defaults(UltraSettings *u);
void ultra_load(UltraSettings *u, const char *path);
void ultra_save(const UltraSettings *u, const char *path);
/* <gamedir>/ultrafps.txt, set at start-up (game.c); ultra_save_current writes g_ultra there */
void ultra_set_path(const char *path);
void ultra_save_current(void);

/* The settings as a table, for the settings screen and the file (one row per setting, in screen order). */
enum { UOPT_BOOL, UOPT_RANGE, UOPT_CHOICE };
/* what a change needs before it shows (the screen does it on Done): nothing, the chunk meshes rebuilt, the textures
 * reloaded, or a restart */
enum { UAPPLY_NOW, UAPPLY_CHUNKS, UAPPLY_RESOURCES, UAPPLY_RESTART };
typedef struct UltraOpt {
    const char *key;         /* the file's key */
    const char *label;       /* the button's caption */
    int kind;
    int offset;              /* offsetof(UltraSettings, field) */
    int min, max, step;      /* UOPT_RANGE */
    int nchoices;            /* UOPT_CHOICE: the values and their captions */
    const int *values;
    const char *const *names;
    const char *unit;        /* UOPT_RANGE: printed after the number ("%", " blocks") */
    int zero_name;           /* UOPT_RANGE: 0 is shown as min_label */
    const char *zero_label;
    int apply;
} UltraOpt;
int ultra_opt_count(void);
const UltraOpt *ultra_opt(int i);
int  ultra_get(const UltraOpt *o);
void ultra_set(const UltraOpt *o, int v);
void ultra_label(const UltraOpt *o, char *out, int n, const char *on, const char *off);   /* "Label: value" */

/* The values the engine reads. Each is vanilla's whenever the mode is off. */
#define UF_ON(field)          (!g_ultrafps || g_ultra.field)
int    ultra_builder_threads(int automatic);          /* the batcher pool size */
int    ultra_chunk_uploads(void);                      /* 0 = vanilla's budget */
double ultra_entity_weight(double vanilla_weight);     /* Entity.renderDistanceWeight */
double ultra_tile_distance_sq(double vanilla_sq);      /* TileEntity.getMaxRenderDistanceSquared */
double ultra_particle_distance_sq(void);               /* RenderGlobal.spawnParticle0's 1024 */
int    ultra_particle_limit(int vanilla_cap);
int    ultra_lightmap_due(void);                       /* this tick's lightmap update runs */
int    ultra_sound_channels(int vanilla_count);
int    ultra_texture_skip(void);                       /* mip levels dropped from the top of the atlas */
int    ultra_atlas_limit(int driver_max);
int    ultra_keep_mesh_copies(void);
long long ultra_sound_cache_bytes(void);               /* 0 = unlimited */
int    ultra_entity_lod_far(double dist_sq);           /* beyond the entity detail distance */
/* the main loop's Display.sync rate (260 = none): vanilla's cap, whether that is the 30 of a menu with no world,
 * and whether the window has the focus */
int    ultra_frame_cap(int vanilla_cap, int menu, int focused);
int    ultra_render_scale(void);                       /* percent; 100 when off */
int    ultra_model_batch(void);                        /* entity model parts batched (model_entity.c) */
int    ultra_clouds(int vanilla_clouds);               /* GameSettings.clouds as drawn: 0 off, 1 fast, 2 fancy */

/* The simulation settings. These change what the world does, so they act only on the integrated server of a client
 * started with --ultrafps: the dedicated server never sets g_ultrafps (its main() has no such flag), and every hook
 * also requires a World that is not a client's copy (World.is_remote 0), so a client playing on any other server -
 * a dedicated one, a LAN world hosted elsewhere, a Realm - changes nothing there or in its own copy of that world.
 * They are read by the server's thread at each use; a change on the settings screen applies from the next use. */
int    ultra_sim_mob_ai_rate(void);                    /* 1 when off */
double ultra_sim_mob_ai_distance_sq(void);
int    ultra_sim_turbo_wire(void);

/* the Forge layer's line on the Mods screen and in the log when --ultrafps stopped it */
const char *ultra_forge_refusal(void);
/* SlopCraft's own label for the title screen and the F3 screen */
#define ULTRAFPS_LABEL "SlopCraft UltraFPS"

#endif
