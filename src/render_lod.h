/* render_lod.h - terrain past what vanilla draws, for mods (the Lua API's sc.view and sc.lod, src/mod_lua_view.c):
 *
 *   the far ring   render distances past vanilla's 32 chunks (sc.view.set_max_distance raises the maximum to at most
 *                  OPT_VIEW_MAX_LIMIT, options.h): the chunk renderer (render_chunks.c) keeps its per-frame
 *                  visibility walk inside 32 chunks and meshes and draws the sections past it from a walk of its own
 *                  spread over frames, in a pass of their own (render_far_pass in game.c);
 *   the horizon    level-of-detail terrain past the loaded chunks (render_lod.c): a height and a top-block colour per
 *                  cell, from the chunks the client has, the save's region files and the world generator evaluated
 *                  at low resolution (nothing is ever written), meshed into blocky cells 2 to 32 blocks wide in rings
 *                  on worker threads, drawn in the same pass before the near terrain.
 *
 * Neither does anything until a mod asks for it: with the maximum at 32 and the horizon off, the frame is vanilla's
 * (lod_active and chunks_far_active are 0 and every other entry point returns at once). The manual's chapter 11
 * ("Far terrain") has the design and the measurements, chapter 19 the API. */
#ifndef SC_RENDER_LOD_H
#define SC_RENDER_LOD_H

#include <stdint.h>

struct World;
struct Chunk;

/* sc.lod's settings (lod_configure): what the horizon reaches and how fine its cells are */
typedef struct LodSettings {
    int enabled;
    int distance;          /* blocks from the camera the horizon reaches, LOD_MIN_DISTANCE..LOD_MAX_DISTANCE */
    int detail;            /* 1..4: ring k (cells 2^k blocks wide) reaches 48 * detail * 2^k blocks past the loaded square */
    int generator;         /* fill never-generated land from the world generator (single player only) */
    int saves;             /* read the save's region files for chunks the client has not got (single player only) */
} LodSettings;
#define LOD_MIN_DISTANCE 256
#define LOD_MAX_DISTANCE 16384

/* Any thread (the Lua API runs on whichever holds the mods' lock): the settings take effect on the client's next
 * frame. lod_get_settings returns them as last set. */
void lod_configure(const LodSettings *s);
void lod_get_settings(LodSettings *out);
void lod_defaults(LodSettings *out);

/* The far end of the terrain's fog while the horizon is drawn (the horizon's distance), 0 when it is not: the fog of
 * the near terrain, the far ring and the horizon is one fog, so the seams between them never show a fog step. */
extern float g_lod_fog_far;

/* the client's thread, once a frame: whether the horizon is drawn this frame, and the far pass's far plane */
int  lod_active(void);
double lod_far_plane(void);
/* the client's thread, once a frame before the far pass: takes in the client's chunks, the finished tiles of the
 * workers, the Lua sampler's answers (mods_lock_try), and queues what the camera's rings need now */
void lod_frame(struct World *w, double cam_x, double cam_y, double cam_z);
/* the far pass: draws the horizon with the caller's modelview (camera rotation, camera at the origin) and fog;
 * f is the far pass's frustum. Returns the cells drawn. */
int  lod_draw(double cam_x, double cam_y, double cam_z, const void *frustum);
/* the world the client draws went away or changed dimension (game.c, chunks_shutdown's callers): everything is
 * dropped, the workers stopped */
void lod_reset(void);

/* What sc.lod.stats and the "mem" script op report. */
typedef struct LodStats {
    int tiles, tiles_meshed, tiles_pending, cells_drawn, jobs_running;
    long long gpu_bytes, cpu_bytes;
    int samples_client, samples_region, samples_generator, samples_lua;
    double mesh_ms;        /* worker time per tile meshed, averaged */
    double frame_ms, draw_ms;   /* the client's thread a frame in lod_frame and in lod_draw, since the last call */
} LodStats;
void lod_stats(LodStats *out);

/* the Lua sampler (mod_lua_view.c): asked on the client's thread with the mods' lock held; returns 1 with the
 * height (the top block's y + 1, 0..256) and colour (0xRRGGBB) of the column at (x, z) for a cell `cell` blocks
 * wide, 0 to fall back to the world generator. NULL when no mod has one. */
extern int (*g_lod_sampler_hook)(int x, int z, int cell, int *height, uint32_t *rgb);

/* tests (tests/test_lod.c): the mesher and the colour rules without a GL or a world. A tile is LOD_TILE blocks
 * square; lod_debug_mesh meshes the n*n cells of heights/colours (n = LOD_TILE / cell, row-major, z outer) with the
 * given neighbour heights around it (4*n entries: -z row, +z row, -x column, +x column; -1 = unknown) and returns
 * the vertex count; lod_debug_vertex reads vertex i back (x, y, z, r, g, b). */
#define LOD_TILE 128
int  lod_debug_mesh(int cell, const uint8_t *heights, const uint32_t *rgb, const int *border, uint32_t *hash_out);
int  lod_debug_vertex(int i, float out[6]);
/* the colour a top block gets on the horizon: the average of its up face's sprite (lod_debug_set_sprite_avg sets
 * one by hand for the tests) times its tint (0xRRGGBB, or -1 none) */
uint32_t lod_debug_top_color(uint32_t sprite_avg_rgb, int tint_rgb);
/* a cell `cell` blocks wide from its columns' heights and colours (row-major, cell * cell of each; water[i] marks a water
 * column, or NULL): its height into *h_out, its colour returned - the reduction tiles go through (reduce_cells) */
uint32_t lod_debug_reduce(int cell, const uint16_t *heights, const uint32_t *rgb, const uint8_t *water, uint16_t *h_out);

#endif
