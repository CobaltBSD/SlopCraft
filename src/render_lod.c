/* render_lod.c - the level-of-detail horizon past the loaded chunks, for mods (render_lod.h; sc.lod in
 * mod_lua_view.c). Nothing here runs until a mod turns it on: lod_active is 0 and every entry point returns at once.
 *
 * WHAT IT DRAWS. The world in tiles of LOD_TILE (128) blocks, 8 x 8 chunks, each tile a grid of cells 1, 2, 4, 8, 16 or
 * 32 blocks wide - finer next to the loaded chunks, coarser away from them, in rings counted from the loaded square's
 * edge (want_level: cells of 2^k to 48 * detail * 2^k blocks past it). A cell is one height and one colour (see
 * reduce_cells: the 15/16 quantile of its columns' tops, the colour of what is at that height, water at its level
 * where half the cell is water). It is meshed as a block of that height - a top face, and a wall down to each lower
 * neighbour - so the horizon has Minecraft's shape, with the faces shaded as vanilla shades a block's (top 1.0, north
 * and south 0.8, east and west 0.6) and lit through the same lightmap texture at full sky light, so day, night and
 * the sky's colour reach it exactly as they reach the terrain. Only the cells of chunks the chunk renderer does not
 * draw are drawn (chunks_column_covered, per chunk at draw time), in the far pass before the near terrain
 * (render_far_pass in game.c), with the terrain's fog moved out to the horizon's distance (g_lod_fog_far).
 *
 * WHERE THE CELLS COME FROM, best first:
 *   - the chunks the client holds (the client's thread reads them: the height map, the block under it, the biome);
 *   - the save's region files, for chunks the client has not got (single player; a worker reads, inflates and
 *     parses them - region_read_chunk is safe beside the integrated server's writer);
 *   - the world generator, for land nothing has generated: the overworld's density field and biomes evaluated at the
 *     cells' centres, never a chunk generated or written (gen_lod_heights; single player, each worker with a
 *     generator of its own built from the server's seed and options), with a canopy where the biome grows trees;
 *   - or instead of the generator a mod's sampler (sc.lod.sampler), asked on the client's thread with the mods' lock.
 * A cell's colour is its top block's: the average colour of the up face's sprite of its model (the atlas read back
 * once) times its tint - the biome's grass, foliage or water colour, as BlockColors gives it - so where the horizon
 * meets the chunks the colours agree with what the terrain's own textures average to.
 *
 * HOW. A tile is sampled (client data on the client's thread within a budget, the rest on a worker), then meshed on a
 * worker into a vertex array whose cells are grouped by chunk, so that the draw can leave out the chunks the terrain
 * covers with one range per chunk, and uploaded into a buffer of its own. Tiles are taken nearest first; a tile
 * whose ring changes is meshed again at its new size while the old mesh is drawn; a tile whose chunks have arrived on
 * the client since it was sampled is sampled again; tiles past the distance are freed. */
#include "render_lod.h"
#include "render.h"
#include "render_shader.h"   /* gl_caps, gl_proc_checked */
#include "render_gl.h"
#include "gen.h"
#include "gen_biome.h"
#include "model.h"
#include "maps.h"
#include "mods.h"
#include "server.h"
#include "options.h"
#include "platform.h"
#include "sc_thread.h"
#include "util.h"
#include "world.h"
#include "mathx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

float g_lod_fog_far;
int (*g_lod_sampler_hook)(int x, int z, int cell, int *height, uint32_t *rgb);

/* ======================================================================== settings */
static ScMutex g_cfg_lock;
static int g_cfg_lock_ready;
static LodSettings g_cfg = {0, 2048, 2, 1, 1};
/* g_cfg.enabled for the frame's own question (lod_active): one word, written under the lock and read without it, so
 * a frame with no horizon costs a load and a branch, not a lock and a copy of the settings */
static volatile int g_cfg_enabled;
static LodSettings g_run;               /* what this frame runs with (the client's thread) */

void lod_defaults(LodSettings *out) {
    out->enabled = 0;
    out->distance = 2048;
    out->detail = 2;
    out->generator = 1;
    out->saves = 1;
}

static void cfg_lock(void) {
    if (!g_cfg_lock_ready) { sc_mutex_init(&g_cfg_lock); g_cfg_lock_ready = 1; }
    sc_mutex_lock(&g_cfg_lock);
}

void lod_configure(const LodSettings *s) {
    LodSettings n = *s;
    if (n.distance < LOD_MIN_DISTANCE) n.distance = LOD_MIN_DISTANCE;
    if (n.distance > LOD_MAX_DISTANCE) n.distance = LOD_MAX_DISTANCE;
    if (n.detail < 1) n.detail = 1;
    if (n.detail > 4) n.detail = 4;
    n.enabled = n.enabled != 0;
    n.generator = n.generator != 0;
    n.saves = n.saves != 0;
    cfg_lock();
    g_cfg = n;
    g_cfg_enabled = n.enabled;
    sc_mutex_unlock(&g_cfg_lock);
}

void lod_get_settings(LodSettings *out) {
    cfg_lock();
    *out = g_cfg;
    sc_mutex_unlock(&g_cfg_lock);
}

/* ======================================================================== colours */
/* Per legacy block value (id << 4 | meta, as sections store it): the up face's average colour (0xRRGGBB; 0xFF000000
 * none: air, or nothing drawn on top) and how it is tinted. Built once on the client's thread, read by the workers. */
enum { TINT_NONE, TINT_GRASS, TINT_FOLIAGE, TINT_WATER, TINT_BIRCH, TINT_SPRUCE, TINT_LILY };
#define NO_COLOR 0xFF000000u
static uint32_t *g_leg_rgb;
static uint8_t *g_leg_tint;
static int g_colors_ready;

static uint32_t mul_rgb(uint32_t a, uint32_t b) {
    uint32_t r = ((a >> 16 & 255) * (b >> 16 & 255) + 127) / 255, g = ((a >> 8 & 255) * (b >> 8 & 255) + 127) / 255,
             bl = ((a & 255) * (b & 255) + 127) / 255;
    return r << 16 | g << 8 | bl;
}

uint32_t lod_debug_top_color(uint32_t sprite_avg_rgb, int tint_rgb) {
    return tint_rgb < 0 ? sprite_avg_rgb & 0xFFFFFFu : mul_rgb(sprite_avg_rgb, (uint32_t)tint_rgb);
}

/* the tint of a legacy value's top for a biome, BlockColors' rules for the vanilla blocks */
static int tint_rgb(int kind, int biome, int x, int y, int z) {
    switch (kind) {
    case TINT_GRASS: return gen_biome_grass_color(biome, x, y, z);
    case TINT_FOLIAGE: return gen_biome_foliage_color(biome, x, y, z);
    case TINT_WATER: return gen_biome_water_color(biome);
    case TINT_BIRCH: return 0x80A755;       /* ColorizerFoliage.getFoliageColorBirch */
    case TINT_SPRUCE: return 0x619961;      /* ColorizerFoliage.getFoliageColorPine */
    case TINT_LILY: return 0x208030;
    default: return -1;
    }
}

/* the colour a block at (x, y, z) with this biome puts on the horizon; NO_COLOR when it has none */
static uint32_t leg_color(uint16_t leg, int biome, int x, int y, int z) {
    uint32_t c = g_leg_rgb[leg];
    if (biome < 0 || biome > 254 || !biome_get(biome)) biome = 1;   /* not resolved yet: plains */
    if (c == NO_COLOR) return NO_COLOR;
    int t = tint_rgb(g_leg_tint[leg], biome, x, y, z);
    return t < 0 ? c : mul_rgb(c, (uint32_t)t);
}

static int find_sprite(const char *name) {
    for (int i = 0; i < g_block_atlas.sprite_count; i++)
        if (!strcmp(g_block_atlas.sprites[i].name, name)) return i;
    return -1;
}

/* Reads the atlas back (its level 0, once) and averages every sprite; then each legacy value's up face. Without the
 * pixels (the null GL of the headless build reads back nothing) MapColor stands in. */
static void colors_build(void) {
    if (g_colors_ready) return;
    g_colors_ready = 1;
    g_leg_rgb = xmalloc(sizeof *g_leg_rgb * 65536);
    g_leg_tint = xcalloc(65536, 1);
    int aw = g_block_atlas.width, ah = g_block_atlas.height, ns = g_block_atlas.sprite_count;
    uint32_t *spr = xmalloc(sizeof *spr * (size_t)(ns > 0 ? ns : 1));
    int have_pixels = 0;
    if (aw > 0 && ah > 0 && g_block_atlas.gl_texture) {
        uint8_t *px = xcalloc((size_t)aw * (size_t)ah, 4);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (size_t i = 0; i < (size_t)aw * (size_t)ah && !have_pixels; i++) have_pixels = px[i * 4 + 3] != 0;
        for (int s = 0; s < ns; s++) {
            const Sprite *sp = &g_block_atlas.sprites[s];
            double r = 0, g = 0, b = 0, wsum = 0;
            for (int y = sp->y; y < sp->y + sp->h && y < ah; y++)
                for (int x = sp->x; x < sp->x + sp->w && x < aw; x++) {
                    const uint8_t *p = &px[((size_t)y * (size_t)aw + (size_t)x) * 4];
                    double a = p[3] / 255.0;
                    r += p[0] * a; g += p[1] * a; b += p[2] * a; wsum += a;
                }
            spr[s] = wsum > 0 ? (uint32_t)(r / wsum + 0.5) << 16 | (uint32_t)(g / wsum + 0.5) << 8 | (uint32_t)(b / wsum + 0.5)
                              : NO_COLOR;
        }
        free(px);
    }
    int water = find_sprite("blocks/water_still"), lava = find_sprite("blocks/lava_still");
    for (int leg = 0; leg < 65536; leg++) {
        int id = leg >> 4, meta = leg & 15;
        g_leg_rgb[leg] = NO_COLOR;
        if (id == 0) continue;
        BState s = block_state_from_legacy(id, meta);
        const Block *b = s ? bs_block(s) : NULL;
        if (!b || BS_ID(s) == 0) continue;
        uint32_t c = NO_COLOR;
        int tint = -1;
        if (id == 8 || id == 9) { if (water >= 0 && have_pixels) c = spr[water]; tint = 0; }
        else if (id == 10 || id == 11) { if (lava >= 0 && have_pixels) c = spr[lava]; }
        else if (have_pixels) {
            const BakedModel *m = NULL;
            if (models_get_for_state(s, 0, 0, 0, &m, 1) > 0 && m) {
                float best = -1e9f;
                for (int q = 0; q < m->quad_count; q++) {
                    const BakedQuad *bq = &m->quads[q];
                    if (bq->face != FACE_UP) continue;
                    float top = bq->pos[0][1];
                    if (top <= best) continue;
                    best = top;
                    c = bq->sprite < ns ? spr[bq->sprite] : NO_COLOR;
                    tint = bq->tint_index;
                }
            }
            if (c == NO_COLOR) {
                const Sprite *ps = models_particle_sprite(s);
                if (ps) for (int i = 0; i < ns; i++) if (&g_block_atlas.sprites[i] == ps) { c = spr[i]; break; }
            }
        }
        if (!have_pixels || c == NO_COLOR) {
            int mc = map_color_of_state(s, NULL, 0, 0, 0);
            if (mc > 0) { c = map_color_argb(mc * 4 + 2) & 0xFFFFFFu; tint = -1; }
        }
        g_leg_rgb[leg] = c;
        if (tint >= 0) {
            int k = TINT_FOLIAGE;
            if (id == 2 || id == 31 || id == 175 || id == 106 || id == 83) k = TINT_GRASS;
            else if (id == 8 || id == 9) k = TINT_WATER;
            else if (id == 18) k = (meta & 3) == 1 ? TINT_SPRUCE : (meta & 3) == 2 ? TINT_BIRCH : TINT_FOLIAGE;
            else if (id == 111) k = TINT_LILY;
            g_leg_tint[leg] = (uint8_t)k;
        }
    }
    free(spr);
    log_info("lod: block colours from %s", have_pixels ? "the atlas's sprites" : "MapColor (no atlas pixels)");
}

/* ======================================================================== tiles and jobs */
#define TILE_CHUNKS (LOD_TILE / 16)
#define TILE_COLS (LOD_TILE * LOD_TILE)
#define MAX_LEVEL 5                     /* 32-block cells */
#define TILE_BUCKETS 4096

enum { T_NEW, T_SAMPLING, T_LUA, T_MESH_WAIT, T_MESHING, T_READY };

typedef struct LodVert { float x, y, z; uint8_t r, g, b, a; } LodVert;   /* 16 bytes, relative to the tile's corner */

typedef struct LodTile {
    int tx, tz;
    int state, level, want;             /* level: of the data (and of the mesh being made); want: the ring's now */
    int mesh_level;                     /* the level of the mesh drawn now, plus one (0: none) */
    int n;                              /* cells per side of the data */
    uint16_t *h;                        /* n*n heights (0xFFFF: unknown) */
    uint32_t *rgb;
    uint64_t client_mask;               /* the chunks (bit cz * 8 + cx) whose cells came from the client's chunks */
    int lua_pos;                        /* T_LUA: the next cell to ask the mod's sampler about */
    int hmin, hmax;                     /* of the mesh drawn, for the frustum */
    int resample, remesh;
    /* the mesh drawn: one buffer, the vertices grouped by slot (chunk, or 2x2 chunks for 32-block cells) */
    unsigned int vbo;
    int pool_at;                        /* the shared buffer: where its vertices start (-1: not in it) */
    LodVert *cpu;                       /* no vertex buffers: the arrays are drawn from here */
    int verts, slots, slot_first[64], slot_count[64];
    int stamp;                          /* lod_frame's last pass that wanted it */
    struct LodTile *next;
} LodTile;

typedef struct LodJob {
    int kind;                           /* 0 sample, 1 mesh */
    LodTile *tile;                      /* the client's; a job never touches it, only what it was handed */
    int tx, tz, level, n;
    /* sample: the full-resolution columns the client's thread filled (height 0xFFFF: not filled), and which chunks
     * the worker is to read or generate */
    uint16_t *ch;                       /* TILE_COLS */
    uint32_t *crgb;
    uint64_t need;
    int generator_ok, saves_ok, lua;    /* sources the worker may use */
    uint16_t *h;                        /* out: n*n cells */
    uint32_t *rgb;
    int from_region, from_gen;
    /* mesh */
    int border[4 * LOD_TILE];           /* -z row, +z row, -x column, +x column; -1 unknown */
    LodVert *verts;
    int nverts, slots, slot_first[64], slot_count[64], hmin, hmax;
    double ms;
    struct LodJob *next;
} LodJob;

static LodTile *g_tiles[TILE_BUCKETS];
static int g_tile_n, g_stamp;
static int g_list_ok;                   /* lod_frame's list of the tiles wanted is current (lod_reset clears it) */
static int g_settled;                   /* the last pass over the list found nothing to do and no job out: none is
                                         * made until something changes (a new list, a job back, a chunk arrived) */
static World *g_world;                  /* the client world the tiles are of */
static int g_dim = 9999;

/* the workers */
#define LOD_WORKERS_MAX 2
static ScMutex g_q_lock;
static ScCond g_q_cond;
static ScThread g_threads[LOD_WORKERS_MAX];
static int g_workers, g_quit, g_pool_ready;
static LodJob *g_todo, *g_todo_tail, *g_done;
static int g_running, g_inflight;
static ChunkGenerator *g_gens[LOD_WORKERS_MAX];
static char g_region_dir[1100];
static int g_have_gen;
static long long g_cpu_bytes, g_gpu_bytes;
static int g_samples[4], g_cells_drawn;
static double g_mesh_ms_sum, g_frame_s, g_draw_s;
static int g_frame_n, g_draw_n;
static int g_mesh_ms_n;

static unsigned tile_hash(int tx, int tz) { return ((unsigned)tx * 0x9E3779B1u ^ (unsigned)tz * 0x85EBCA77u) & (TILE_BUCKETS - 1); }

static LodTile *tile_find(int tx, int tz) {
    for (LodTile *t = g_tiles[tile_hash(tx, tz)]; t; t = t->next)
        if (t->tx == tx && t->tz == tz) return t;
    return NULL;
}

/* ---- GL entry points (vertex buffers, as render_chunks.c resolves them) */
typedef void (APIENTRY *PFNGenBuffersL)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNDeleteBuffersL)(GLsizei, const GLuint *);
typedef void (APIENTRY *PFNBindBufferL)(GLenum, GLuint);
typedef void (APIENTRY *PFNBufferDataL)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void (APIENTRY *PFNMultiDrawArraysL)(GLenum, const GLint *, const GLsizei *, GLsizei);
static PFNGenBuffersL p_gen;
static PFNDeleteBuffersL p_del;
static PFNBindBufferL p_bind;
static PFNBufferDataL p_data;
static PFNMultiDrawArraysL p_multi;
typedef void (APIENTRY *PFNCopyBufferSubDataL)(GLenum, GLenum, ptrdiff_t, ptrdiff_t, ptrdiff_t);
static PFNCopyBufferSubDataL p_copy;
typedef void (APIENTRY *PFNBufferSubDataL)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
static PFNBufferSubDataL p_subdata;
static int g_vbo = -1;
#define LOD_ARRAY_BUFFER 0x8892
#define LOD_STATIC_DRAW 0x88E4
#define LOD_COPY_READ_BUFFER 0x8F36

/* The shared buffer: every tile's vertices in one buffer object, positions relative to an origin of the whole horizon
 * (g_ox, g_oz, a tile corner near where the camera was when it began), so that the draw is one bind, one set of
 * pointers, one modelview and one glMultiDrawArrays over every visible tile's ranges - at 8192 blocks some 5000
 * tiles in view, which drawn one by one cost more than the terrain. Its space is handed out first-fit from a list of
 * free spans and grows on the GPU (glCopyBufferSubData, GL 3.1); without that, each tile keeps a buffer of its own. */
static GLuint g_pool;
static int g_pool_cap, g_pool_used;
typedef struct LodSpan { int at, n; } LodSpan;
static LodSpan *g_free;
static int g_nfree, g_free_cap;
static int g_ox, g_oz, g_origin_set;

static void span_put(int at, int n) {
    int i = 0;
    while (i < g_nfree && g_free[i].at < at) i++;
    if (i > 0 && g_free[i - 1].at + g_free[i - 1].n == at) {
        g_free[i - 1].n += n;
        if (i < g_nfree && at + n == g_free[i].at) {
            g_free[i - 1].n += g_free[i].n;
            memmove(&g_free[i], &g_free[i + 1], sizeof *g_free * (size_t)(g_nfree - i - 1));
            g_nfree--;
        }
        return;
    }
    if (i < g_nfree && at + n == g_free[i].at) { g_free[i].at = at; g_free[i].n += n; return; }
    if (g_nfree == g_free_cap) { g_free_cap = g_free_cap ? g_free_cap * 2 : 64; g_free = xrealloc(g_free, sizeof *g_free * (size_t)g_free_cap); }
    memmove(&g_free[i + 1], &g_free[i], sizeof *g_free * (size_t)(g_nfree - i));
    g_free[i].at = at;
    g_free[i].n = n;
    g_nfree++;
}

static int span_take(int n) {
    for (int i = 0; i < g_nfree; i++) {
        if (g_free[i].n < n) continue;
        int at = g_free[i].at;
        g_free[i].at += n;
        g_free[i].n -= n;
        if (!g_free[i].n) { memmove(&g_free[i], &g_free[i + 1], sizeof *g_free * (size_t)(g_nfree - i - 1)); g_nfree--; }
        return at;
    }
    return -1;
}

/* room for n more vertices: the buffer doubled (at least), the old contents copied on the GPU */
static void pool_grow(int n) {
    int cap = g_pool_cap * 2;
    if (cap < g_pool_cap + n) cap = g_pool_cap + n;
    if (cap < 1 << 18) cap = 1 << 18;   /* 4 MB of 16-byte vertices to start with */
    GLuint nb;
    p_gen(1, &nb);
    p_bind(LOD_ARRAY_BUFFER, nb);
    p_data(LOD_ARRAY_BUFFER, (ptrdiff_t)(sizeof(LodVert) * (size_t)cap), NULL, LOD_STATIC_DRAW);
    if (g_pool) {
        p_bind(LOD_COPY_READ_BUFFER, g_pool);
        p_copy(LOD_COPY_READ_BUFFER, LOD_ARRAY_BUFFER, 0, 0, (ptrdiff_t)(sizeof(LodVert) * (size_t)g_pool_cap));
        p_bind(LOD_COPY_READ_BUFFER, 0);
        GLuint ob = g_pool;
        p_del(1, &ob);
    }
    p_bind(LOD_ARRAY_BUFFER, 0);
    span_put(g_pool_cap, cap - g_pool_cap);
    g_pool = nb;
    g_pool_cap = cap;
}

static void gl_init(void) {
    if (g_vbo >= 0) return;
    const GlCaps *caps = gl_caps();
    int v = caps->version;
    p_gen = (PFNGenBuffersL)(uintptr_t)gl_proc_checked(v >= 15, "glGenBuffers", caps->vbo_arb, "glGenBuffersARB");
    p_del = (PFNDeleteBuffersL)(uintptr_t)gl_proc_checked(v >= 15, "glDeleteBuffers", caps->vbo_arb, "glDeleteBuffersARB");
    p_bind = (PFNBindBufferL)(uintptr_t)gl_proc_checked(v >= 15, "glBindBuffer", caps->vbo_arb, "glBindBufferARB");
    p_data = (PFNBufferDataL)(uintptr_t)gl_proc_checked(v >= 15, "glBufferData", caps->vbo_arb, "glBufferDataARB");
    p_multi = (PFNMultiDrawArraysL)(uintptr_t)gl_proc_checked(v >= 14, "glMultiDrawArrays", caps->multi_draw, "glMultiDrawArraysEXT");
    p_copy = (PFNCopyBufferSubDataL)(uintptr_t)gl_proc_checked(caps->copy_buffer, "glCopyBufferSubData", 0, NULL);
    p_subdata = (PFNBufferSubDataL)(uintptr_t)gl_proc_checked(v >= 15, "glBufferSubData", caps->vbo_arb, "glBufferSubDataARB");
    g_vbo = g_options.use_vbo && p_gen && p_del && p_bind && p_data;
    if (g_vbo && p_copy && p_subdata && p_multi) g_vbo = 2;   /* the shared buffer */
}

static void tile_free_mesh(LodTile *t) {
    if (t->vbo && p_del) { GLuint b = t->vbo; p_del(1, &b); }
    t->vbo = 0;
    if (t->pool_at >= 0 && t->verts) { span_put(t->pool_at, t->verts); g_pool_used -= t->verts; }
    t->pool_at = -1;
    g_gpu_bytes -= t->cpu ? 0 : (long long)t->verts * (long long)sizeof(LodVert);
    if (t->cpu) g_cpu_bytes -= (long long)t->verts * (long long)sizeof(LodVert);
    free(t->cpu);
    t->cpu = NULL;
    t->verts = 0;
    t->mesh_level = 0;
}

static void tile_free(LodTile *t) {
    tile_free_mesh(t);
    g_cpu_bytes -= (long long)t->n * t->n * (long long)(sizeof(uint16_t) + sizeof(uint32_t));
    free(t->h);
    free(t->rgb);
    free(t);
    g_tile_n--;
}

static void job_free(LodJob *j) {
    free(j->ch); free(j->crgb); free(j->h); free(j->rgb); free(j->verts);
    free(j);
}

/* ======================================================================== sampling */
/* a column's colour with this bit is water (or ice on it): reduce_cells keeps a lake at its level */
#define COL_WATER 0x80000000u
static int leg_is_water(uint16_t leg) { int id = leg >> 4; return id == 8 || id == 9 || id == 79; }

/* the columns of a saved chunk into the job's full-resolution grid: HeightMap gives the top, the sections the block
 * under it (and a snow layer on it), Biomes the tint */
static int sample_region(LodJob *j, int cx, int cz) {
    Nbt *root = region_read_chunk(g_region_dir, cx, cz);
    if (!root) return 0;
    const Nbt *lv = nbt_get(root, "Level");
    const Nbt *hm = lv ? nbt_get(lv, "HeightMap") : NULL;
    const Nbt *secs = lv ? nbt_get(lv, "Sections") : NULL;
    const Nbt *bio = lv ? nbt_get(lv, "Biomes") : NULL;
    if (!hm || hm->type != TAG_INT_ARRAY || hm->count < 256 || !secs || secs->type != TAG_LIST ||
        !nbt_int(lv, "TerrainPopulated", 0)) {
        nbt_free(root);
        return 0;
    }
    static SC_THREAD_LOCAL uint16_t *sec[16];
    static SC_THREAD_LOCAL int have_buf;
    if (!have_buf) { for (int i = 0; i < 16; i++) sec[i] = xmalloc(sizeof(uint16_t) * 4096); have_buf = 1; }
    int present = 0;
    for (int i = 0; i < secs->count; i++) {
        const Nbt *s = secs->children[i];
        int y = (int)nbt_int(s, "Y", -1);
        const Nbt *bl = nbt_get(s, "Blocks"), *add = nbt_get(s, "Add"), *data = nbt_get(s, "Data");
        if (y < 0 || y > 15 || !bl || bl->count < 4096) continue;
        section_from_arrays(bl->bytes, add && add->count >= 2048 ? add->bytes : NULL, data && data->count >= 2048 ? data->bytes : NULL, sec[y]);
        present |= 1 << y;
    }
    int bx = cx * 16 - j->tx * LOD_TILE, bz = cz * 16 - j->tz * LOD_TILE;
    for (int lz = 0; lz < 16; lz++)
        for (int lx = 0; lx < 16; lx++) {
            int h = hm->ints[(lz << 4) | lx];
            uint16_t top = 0, above = 0;
            int y = h - 1;
            while (y >= 0) {                /* the height map's top may be a block the table has no colour for */
                if (present >> (y >> 4) & 1) top = sec[y >> 4][((y & 15) << 8) | (lz << 4) | lx];
                if (top && g_leg_rgb[top] != NO_COLOR) break;
                y--;
            }
            if (y < 0) continue;
            if (y + 1 < 256 && present >> ((y + 1) >> 4) & 1) above = sec[(y + 1) >> 4][(((y + 1) & 15) << 8) | (lz << 4) | lx];
            if ((above >> 4) == 78) top = above;   /* a snow layer on top shows as snow */
            int biome = bio && bio->count >= 256 ? bio->bytes[(lz << 4) | lx] : 1;
            int wx = cx * 16 + lx, wz = cz * 16 + lz;
            uint32_t c = leg_color(top, biome, wx, y, wz);
            if (c == NO_COLOR) continue;
            int k = (bz + lz) * LOD_TILE + bx + lx;
            j->ch[k] = (uint16_t)(y + 1);
            j->crgb[k] = c | (leg_is_water(top) ? COL_WATER : 0);
        }
    nbt_free(root);
    return 1;
}

/* the client's own chunk (the client's thread): the same, from its arrays */
static void sample_client(LodJob *j, Chunk *c) {
    int bx = c->cx * 16 - j->tx * LOD_TILE, bz = c->cz * 16 - j->tz * LOD_TILE;
    for (int lz = 0; lz < 16; lz++)
        for (int lx = 0; lx < 16; lx++) {
            int y = c->height_map[(lz << 4) | lx] - 1;
            uint16_t top = 0, above = 0;
            while (y >= 0) {
                const ChunkSection *s = c->sections[y >> 4];
                top = s ? s->blocks[((y & 15) << 8) | (lz << 4) | lx] : 0;
                if (top && g_leg_rgb[top] != NO_COLOR) break;
                y--;
            }
            if (y < 0) continue;
            if (y + 1 < 256 && c->sections[(y + 1) >> 4]) above = c->sections[(y + 1) >> 4]->blocks[(((y + 1) & 15) << 8) | (lz << 4) | lx];
            if ((above >> 4) == 78) top = above;
            int wx = c->cx * 16 + lx, wz = c->cz * 16 + lz;
            uint32_t col = leg_color(top, c->biomes[(lz << 4) | lx], wx, y, wz);
            if (col == NO_COLOR) continue;
            int k = (bz + lz) * LOD_TILE + bx + lx;
            j->ch[k] = (uint16_t)(y + 1);
            j->crgb[k] = col | (leg_is_water(top) ? COL_WATER : 0);
        }
}

/* The cells from the full-resolution columns. A cell of one column is that column. A larger one is:
 *   - water, at the water's own level, when at least half its columns are water - a lake or a river keeps its
 *     surface instead of vanishing under the highest bank of the cell;
 *   - otherwise a block whose height is the 15/16 quantile of its columns' tops - the highest but for a sixteenth -
 *     so that a single column far above the rest (a pole, a lone tree on a plain, a pillar, a stray block) does not
 *     raise the whole cell into a tower: a cell of 16 blocks over a plain with one such column was a 16-block-wide
 *     column of that height on the horizon. The ridge of a hill, a mountain and a forest's canopy cover more than a
 *     sixteenth of their cells and keep their height;
 *   - coloured by the columns whose tops are within 3 blocks of that height: what is seen from above - a forest's
 *     cell is its leaves' colour, a plain's its grass, with no average of both that neither has.
 * 0xFFFF where no column is known. */

static int cmp_u16(const void *a, const void *b) { return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b; }

static void reduce_cells(LodJob *j) {
    int c = 1 << j->level, n = j->n;
    uint16_t hs[32 * 32], ws[32 * 32];
    for (int cz = 0; cz < n; cz++)
        for (int cx = 0; cx < n; cx++) {
            int cnt = 0, wn = 0, i = cz * n + cx;
            for (int z = cz * c; z < cz * c + c; z++)
                for (int x = cx * c; x < cx * c + c; x++) {
                    int k = z * LOD_TILE + x;
                    if (j->ch[k] == 0xFFFF) continue;
                    hs[cnt++] = j->ch[k];
                    if (j->crgb[k] & COL_WATER) ws[wn++] = j->ch[k];
                }
            if (!cnt) { j->h[i] = 0xFFFF; j->rgb[i] = 0; continue; }
            int water = wn * 2 >= cnt, h;
            if (water) {
                qsort(ws, (size_t)wn, sizeof *ws, cmp_u16);
                h = ws[wn / 2];
            } else {
                qsort(hs, (size_t)cnt, sizeof *hs, cmp_u16);
                h = hs[cnt - 1 - cnt / 16];
            }
            uint32_t r = 0, g = 0, b = 0, m = 0;
            for (int z = cz * c; z < cz * c + c; z++)
                for (int x = cx * c; x < cx * c + c; x++) {
                    int k = z * LOD_TILE + x;
                    if (j->ch[k] == 0xFFFF) continue;
                    if (water ? !(j->crgb[k] & COL_WATER) : (j->ch[k] > h || j->ch[k] + 3 < h)) continue;
                    r += j->crgb[k] >> 16 & 255; g += j->crgb[k] >> 8 & 255; b += j->crgb[k] & 255;
                    m++;
                }
            if (!m) m = 1;
            j->h[i] = (uint16_t)h;
            j->rgb[i] = (r / m) << 16 | (g / m) << 8 | (b / m);
        }
}

uint32_t lod_debug_reduce(int cell, const uint16_t *heights, const uint32_t *rgb, const uint8_t *water, uint16_t *h_out) {
    LodJob j;
    memset(&j, 0, sizeof j);
    int level = 0;
    while ((1 << level) < cell && level < MAX_LEVEL) level++;
    j.level = level;
    j.n = 1;
    j.ch = xmalloc(sizeof(uint16_t) * TILE_COLS);
    j.crgb = xmalloc(sizeof(uint32_t) * TILE_COLS);
    memset(j.ch, 0xFF, sizeof(uint16_t) * TILE_COLS);
    int c = 1 << level;
    for (int z = 0; z < c; z++)
        for (int x = 0; x < c; x++) {
            j.ch[z * LOD_TILE + x] = heights[z * c + x];
            j.crgb[z * LOD_TILE + x] = rgb[z * c + x] | (water && water[z * c + x] ? COL_WATER : 0);
        }
    uint16_t h;
    uint32_t col;
    j.h = &h;
    j.rgb = &col;
    reduce_cells(&j);
    free(j.ch);
    free(j.crgb);
    *h_out = h;
    return col;
}

/* The generator for the cells nothing else filled: one point at each cell's centre. A biome that grows trees gets a
 * canopy - the leaves' colour mixed in by how many trees its decorator plants, and the height of a small tree on
 * top - since the cells from real chunks have their trees in the height map and the colours, and the two meet. */
static void sample_generator(LodJob *j, ChunkGenerator *gen) {
    int c = 1 << j->level, n = j->n, cnt = 0;
    /* cells finer than the generator's own 4-block grid share its point: one point per 4 x 4 blocks at most */
    int step = c < 4 ? 4 : c, per = step / c, gn = LOD_TILE / step;
    int *xs = xmalloc(sizeof(int) * (size_t)(gn * gn)), *zs = xmalloc(sizeof(int) * (size_t)(gn * gn)), *idx = xmalloc(sizeof(int) * (size_t)(gn * gn));
    for (int gi = 0; gi < gn * gn; gi++) {
        int gx = gi % gn, gz = gi / gn, unknown = 0;
        for (int k = 0; k < per * per && !unknown; k++) unknown = j->h[(gz * per + k / per) * n + gx * per + k % per] == 0xFFFF;
        if (!unknown) continue;
        xs[cnt] = j->tx * LOD_TILE + gx * step + step / 2;
        zs[cnt] = j->tz * LOD_TILE + gz * step + step / 2;
        idx[cnt++] = gi;
    }
    if (cnt) {
        int *hs = xmalloc(sizeof(int) * (size_t)cnt), *bs = xmalloc(sizeof(int) * (size_t)cnt);
        uint16_t *tops = xmalloc(sizeof(uint16_t) * (size_t)cnt);
        if (gen_lod_heights(gen, xs, zs, cnt, hs, tops, bs)) {
            uint16_t oak = (18 << 4);
            for (int p = 0; p < cnt; p++) {
                uint32_t col = leg_color(tops[p], bs[p], xs[p], hs[p] - 1, zs[p]);
                if (col == NO_COLOR) col = leg_color(2 << 4, bs[p], xs[p], hs[p] - 1, zs[p]);
                int h = hs[p];
                const GenBiome *b = biome_get(bs[p]);
                int water = (tops[p] >> 4) == 8 || (tops[p] >> 4) == 9 || (tops[p] >> 4) == 79;
                if (b && b->trees > 0 && !water) {
                    int trees = b->trees > 10 ? 10 : b->trees;
                    uint32_t leaves = leg_color(oak, bs[p], xs[p], h, zs[p]);
                    if (leaves != NO_COLOR) {
                        uint32_t w = (uint32_t)(trees * 65 / 10);   /* up to 65 % leaves */
                        uint32_t r = ((col >> 16 & 255) * (100 - w) + (leaves >> 16 & 255) * w) / 100;
                        uint32_t g = ((col >> 8 & 255) * (100 - w) + (leaves >> 8 & 255) * w) / 100;
                        uint32_t bl = ((col & 255) * (100 - w) + (leaves & 255) * w) / 100;
                        col = r << 16 | g << 8 | bl;
                    }
                    if (trees >= 5) h += 5;
                }
                if (h > 256) h = 256;
                int gx = idx[p] % gn, gz = idx[p] / gn;
                for (int k = 0; k < per * per; k++) {
                    int i = (gz * per + k / per) * n + gx * per + k % per;
                    if (j->h[i] != 0xFFFF) continue;
                    j->h[i] = (uint16_t)h;
                    j->rgb[i] = col;
                }
            }
            j->from_gen += cnt;
        }
        free(hs); free(bs); free(tops);
    }
    free(xs); free(zs); free(idx);
}

/* ======================================================================== meshing */
static LodVert *g_mv;                   /* lod_debug_mesh's output */
static int g_mv_n;

/* A face as two triangles (0 1 2, 0 2 3): a buffer of GL_QUADS is converted to triangles by the driver at every draw
 * (the terrain's own reason for its index buffer, section "terrain as indexed triangles" of render_chunks.c), and the
 * horizon's faces are flat, so the split is invisible. */
#define LOD_FACE_VERTS 6
static void push_quad(LodVert **v, int *n, int *cap, const float p[4][3], uint32_t rgb, float shade) {
    static const int ORDER[LOD_FACE_VERTS] = {0, 1, 2, 0, 2, 3};
    if (*n + LOD_FACE_VERTS > *cap) { *cap = *cap ? *cap * 2 : 6144; *v = xrealloc(*v, sizeof **v * (size_t)*cap); }
    uint8_t r = (uint8_t)((rgb >> 16 & 255) * shade + 0.5f), g = (uint8_t)((rgb >> 8 & 255) * shade + 0.5f),
            b = (uint8_t)((rgb & 255) * shade + 0.5f);
    for (int i = 0; i < LOD_FACE_VERTS; i++) {
        LodVert *o = &(*v)[(*n)++];
        o->x = p[ORDER[i]][0]; o->y = p[ORDER[i]][1]; o->z = p[ORDER[i]][2];
        o->r = r; o->g = g; o->b = b; o->a = 255;
    }
}

/* The cells as blocks: a top face at the cell's height and a wall down to each lower neighbour (within the tile, or
 * across its edge from `border`; none where the neighbour is unknown), counter-clockwise from outside, grouped by slot
 * - one chunk, or 2 x 2 for cells of 32 - in slot order. Returns the vertex count. */
static int mesh_cells(int level, int n, const uint16_t *h, const uint32_t *rgb, const int *border, LodVert **out,
                      int *slots, int *slot_first, int *slot_count, int *hmin, int *hmax) {
    int c = 1 << level, sw = c < 16 ? 16 : c, spl = LOD_TILE / sw, cps = sw / c;   /* slots per side, cells per slot side */
    int nv = 0, cap = 0;
    *hmin = 256; *hmax = 0;
    *slots = spl * spl;
    for (int s = 0; s < spl * spl; s++) {
        int sx = s % spl, sz = s / spl;
        slot_first[s] = nv;
        for (int cz = sz * cps; cz < sz * cps + cps; cz++)
            for (int cx = sx * cps; cx < sx * cps + cps; cx++) {
                int i = cz * n + cx;
                if (h[i] == 0xFFFF) continue;
                float y = (float)h[i], x0 = (float)(cx * c), x1 = (float)(cx * c + c), z0 = (float)(cz * c), z1 = (float)(cz * c + c);
                if (h[i] < *hmin) *hmin = h[i];
                if (h[i] > *hmax) *hmax = h[i];
                const float top[4][3] = {{x0, y, z0}, {x0, y, z1}, {x1, y, z1}, {x1, y, z0}};
                push_quad(out, &nv, &cap, top, rgb[i], 1.0f);
                /* the four neighbours: -z, +z, -x, +x */
                int nb[4];
                nb[0] = cz > 0 ? h[i - n] : border[cx];
                nb[1] = cz < n - 1 ? h[i + n] : border[n + cx];
                nb[2] = cx > 0 ? h[i - 1] : border[2 * n + cz];
                nb[3] = cx < n - 1 ? h[i + 1] : border[3 * n + cz];
                for (int f = 0; f < 4; f++) {
                    int hn = nb[f];
                    /* unknown (no data, or the next tile not made yet): a skirt as deep as the cell is wide, so the
                     * top never floats over the gap and a coarser tile beside it meets it */
                    if (hn == 0xFFFF || hn < 0) hn = h[i] - (c > 4 ? c : 4);
                    if (hn < 0) hn = 0;
                    if (hn >= h[i]) continue;
                    float yb = (float)hn;
                    if (f == 0) { const float q[4][3] = {{x1, y, z0}, {x1, yb, z0}, {x0, yb, z0}, {x0, y, z0}}; push_quad(out, &nv, &cap, q, rgb[i], 0.8f); }
                    else if (f == 1) { const float q[4][3] = {{x0, y, z1}, {x0, yb, z1}, {x1, yb, z1}, {x1, y, z1}}; push_quad(out, &nv, &cap, q, rgb[i], 0.8f); }
                    else if (f == 2) { const float q[4][3] = {{x0, y, z0}, {x0, yb, z0}, {x0, yb, z1}, {x0, y, z1}}; push_quad(out, &nv, &cap, q, rgb[i], 0.6f); }
                    else { const float q[4][3] = {{x1, y, z1}, {x1, yb, z1}, {x1, yb, z0}, {x1, y, z0}}; push_quad(out, &nv, &cap, q, rgb[i], 0.6f); }
                }
            }
        slot_count[s] = nv - slot_first[s];
    }
    return nv;
}

int lod_debug_mesh(int cell, const uint8_t *heights, const uint32_t *rgb, const int *border, uint32_t *hash_out) {
    int level = 0;
    while ((1 << level) < cell && level < MAX_LEVEL) level++;
    int n = LOD_TILE >> level;
    uint16_t *h = xmalloc(sizeof(uint16_t) * (size_t)(n * n));
    for (int i = 0; i < n * n; i++) h[i] = heights[i] == 255 ? 0xFFFF : heights[i];
    int slots, sf[64], sc[64], hmin, hmax;
    free(g_mv);
    g_mv = NULL;
    g_mv_n = mesh_cells(level, n, h, rgb, border, &g_mv, &slots, sf, sc, &hmin, &hmax);
    free(h);
    if (hash_out) {
        uint32_t x = 2166136261u;   /* FNV-1a over the vertices' bytes */
        const uint8_t *p = (const uint8_t *)g_mv;
        for (size_t i = 0; i < (size_t)g_mv_n * sizeof(LodVert); i++) { x ^= p[i]; x *= 16777619u; }
        *hash_out = x;
    }
    return g_mv_n;
}

int lod_debug_vertex(int i, float out[6]) {
    if (i < 0 || i >= g_mv_n) return 0;
    out[0] = g_mv[i].x; out[1] = g_mv[i].y; out[2] = g_mv[i].z;
    out[3] = g_mv[i].r; out[4] = g_mv[i].g; out[5] = g_mv[i].b;
    return 1;
}

/* ======================================================================== the workers */
static void run_job(LodJob *j, int worker) {
    double t0 = render_now_seconds();
    if (j->kind == 0) {
        int n = j->n;
        if (j->saves_ok && g_region_dir[0])
            for (int s = 0; s < 64; s++)
                if (j->need >> s & 1) {
                    int cx = j->tx * TILE_CHUNKS + (s & 7), cz = j->tz * TILE_CHUNKS + (s >> 3);
                    if (region_chunk_exists(g_region_dir, cx, cz) && sample_region(j, cx, cz)) j->from_region++;
                }
        j->h = xmalloc(sizeof(uint16_t) * (size_t)(n * n));
        j->rgb = xmalloc(sizeof(uint32_t) * (size_t)(n * n));
        reduce_cells(j);
        if (j->generator_ok && !j->lua && g_gens[worker]) sample_generator(j, g_gens[worker]);
    } else {
        j->nverts = mesh_cells(j->level, j->n, j->h, j->rgb, j->border, &j->verts, &j->slots, j->slot_first,
                               j->slot_count, &j->hmin, &j->hmax);
    }
    j->ms = (render_now_seconds() - t0) * 1e3;
}

typedef struct WorkerArg { int index; } WorkerArg;
static WorkerArg g_wargs[LOD_WORKERS_MAX];

static void worker_main(void *arg) {
    int me = ((WorkerArg *)arg)->index;
    for (;;) {
        sc_mutex_lock(&g_q_lock);
        while (!g_todo && !g_quit) sc_cond_wait(&g_q_cond, &g_q_lock);
        if (g_quit) { sc_mutex_unlock(&g_q_lock); break; }
        LodJob *j = g_todo;
        g_todo = j->next;
        if (!g_todo) g_todo_tail = NULL;
            g_running++;
        sc_mutex_unlock(&g_q_lock);
        j->next = NULL;
        run_job(j, me);
        sc_mutex_lock(&g_q_lock);
        j->next = g_done;
        g_done = j;
        g_running--;
        sc_cond_broadcast(&g_q_cond);
        sc_mutex_unlock(&g_q_lock);
    }
}

/* the sources of single player: the integrated server's overworld - its region directory and its generator's seed and
 * options, a generator of each worker's own built from them here on the client's thread */
static void pool_start(World *cw) {
    if (g_pool_ready) return;
    g_pool_ready = 1;
    sc_mutex_init(&g_q_lock);
    sc_cond_init(&g_q_cond);
    g_quit = 0;
    g_region_dir[0] = 0;
    g_have_gen = 0;
    World *sw = server_overworld();
    if (sw && cw && cw->dimension == 0) {
        if (sw->dir[0]) snprintf(g_region_dir, sizeof g_region_dir, "%s/region", sw->dir);
        for (int i = 0; i < LOD_WORKERS_MAX; i++) {
            g_gens[i] = gen_create(sw->info.generator_name[0] ? sw->info.generator_name : "default",
                                   sw->info.generator_options, sw->info.seed, 0, 0);
            if (g_gens[i] && g_gens[i]->kind != GEN_OVERWORLD && g_gens[i]->kind != GEN_FLAT) { gen_destroy(g_gens[i]); g_gens[i] = NULL; }
        }
        g_have_gen = g_gens[0] != NULL;
    }
    g_workers = LOD_WORKERS_MAX;
    for (int i = 0; i < g_workers; i++) {
        g_wargs[i].index = i;
        sc_thread_start(&g_threads[i], worker_main, &g_wargs[i]);
    }
    log_info("lod: %d workers, %s, %s", g_workers, g_region_dir[0] ? "the save's region files" : "no region files",
             g_have_gen ? "the world generator" : "no generator");
}

static void pool_stop(void) {
    if (!g_pool_ready) return;
    sc_mutex_lock(&g_q_lock);
    g_quit = 1;
    sc_cond_broadcast(&g_q_cond);
    sc_mutex_unlock(&g_q_lock);
    for (int i = 0; i < g_workers; i++) sc_thread_join(&g_threads[i]);
    for (LodJob *j = g_todo, *n; j; j = n) { n = j->next; job_free(j); }
    for (LodJob *j = g_done, *n; j; j = n) { n = j->next; job_free(j); }
    g_todo = g_todo_tail = g_done = NULL;
    g_running = g_inflight = 0;
    for (int i = 0; i < LOD_WORKERS_MAX; i++) { if (g_gens[i]) gen_destroy(g_gens[i]); g_gens[i] = NULL; }
    sc_cond_free(&g_q_cond);
    sc_mutex_free(&g_q_lock);
    g_pool_ready = 0;
}

static void queue_job(LodJob *j) {
    sc_mutex_lock(&g_q_lock);
    j->next = NULL;
    if (g_todo_tail) g_todo_tail->next = j; else g_todo = j;
    g_todo_tail = j;
    g_inflight++;
    sc_cond_signal(&g_q_cond);
    sc_mutex_unlock(&g_q_lock);
}

void lod_reset(void) {
    pool_stop();
    for (int i = 0; i < TILE_BUCKETS; i++) {
        for (LodTile *t = g_tiles[i], *n; t; t = n) { n = t->next; tile_free(t); }
        g_tiles[i] = NULL;
    }
    g_tile_n = 0;
    g_list_ok = 0;
    g_settled = 0;
    if (g_pool && p_del) { GLuint b = g_pool; p_del(1, &b); }
    g_pool = 0;
    g_pool_cap = g_pool_used = 0;
    g_nfree = 0;
    g_origin_set = 0;
    g_world = NULL;
    g_dim = 9999;
    g_lod_fog_far = 0.0f;
    g_cpu_bytes = g_gpu_bytes = 0;
    memset(g_samples, 0, sizeof g_samples);
}

/* ======================================================================== the client's side */
/* the ring a tile at distance d (blocks, centre to camera) wants: cells of 2^level, with 32 blocks of hysteresis
 * around a ring's edge for a tile that has one already */
/* The ring a tile wants: cells of 2^level blocks, by e, the distance (blocks) from the edge of the square of loaded
 * chunks to the tile's nearest point - 1-block cells right against the terrain (when the render distance is 32 or
 * less: past it the ring would be thousands of tiles), each ring 48 * detail * 2^level blocks deep, so the horizon
 * begins at the terrain's own resolution and coarsens away from it. 24 blocks of hysteresis at a ring's edge for a
 * tile that has a level already (cur >= 0). A tile wholly inside the square only stands in for chunks not loaded
 * yet: 8-block cells. */
static int want_level(double e, int inside, int cur) {
    if (inside) return 3;
    int lv = g_options.render_distance > 32 ? 1 : 0;
    while (lv < MAX_LEVEL && e >= 48.0 * g_run.detail * (double)(1 << lv)) lv++;
    if (cur >= 0 && cur != lv && cur <= MAX_LEVEL) {
        double edge = 48.0 * g_run.detail * (double)(1 << (lv < cur ? lv : cur));
        if (fabs(e - edge) < 24.0) return cur;
    }
    return lv;
}

/* the cells of the tile across each edge, at this tile's resolution (-1 where that tile has no data yet) */
static void gather_border(const LodTile *t, int level, int n, int *border) {
    int c = 1 << level;
    for (int e = 0; e < 4; e++) {
        const LodTile *o = tile_find(t->tx + (e == 2 ? -1 : e == 3 ? 1 : 0), t->tz + (e == 0 ? -1 : e == 1 ? 1 : 0));
        for (int i = 0; i < n; i++) {
            int *dst = &border[e * n + i];
            *dst = -1;
            if (!o || !o->h || o->state == T_NEW) continue;
            int oc = LOD_TILE / o->n;
            int lx = e == 2 ? LOD_TILE - 1 : e == 3 ? 0 : i * c + c / 2;
            int lz = e == 0 ? LOD_TILE - 1 : e == 1 ? 0 : i * c + c / 2;
            int v = o->h[(lz / oc) * o->n + lx / oc];
            *dst = v == 0xFFFF ? -1 : v;
        }
    }
}

static void start_mesh(LodTile *t) {
    LodJob *j = xcalloc(1, sizeof *j);
    j->kind = 1;
    j->tile = t;
    j->tx = t->tx; j->tz = t->tz; j->level = t->level; j->n = t->n;
    j->h = xmalloc(sizeof(uint16_t) * (size_t)(t->n * t->n));
    j->rgb = xmalloc(sizeof(uint32_t) * (size_t)(t->n * t->n));
    memcpy(j->h, t->h, sizeof(uint16_t) * (size_t)(t->n * t->n));
    memcpy(j->rgb, t->rgb, sizeof(uint32_t) * (size_t)(t->n * t->n));
    gather_border(t, t->level, t->n, j->border);
    t->state = T_MESHING;
    t->remesh = 0;
    queue_job(j);
}

/* A tile's sampling: what the client holds is read here and now, the rest is the worker's. */
static void start_sample(LodTile *t, World *w) {
    LodJob *j = xcalloc(1, sizeof *j);
    j->kind = 0;
    j->tile = t;
    j->tx = t->tx; j->tz = t->tz; j->level = t->want; j->n = LOD_TILE >> t->want;
    j->ch = xmalloc(sizeof(uint16_t) * TILE_COLS);
    j->crgb = xmalloc(sizeof(uint32_t) * TILE_COLS);
    memset(j->ch, 0xFF, sizeof(uint16_t) * TILE_COLS);
    uint64_t client = 0;
    for (int s = 0; s < 64; s++) {
        Chunk *c = world_get_chunk_if_loaded(w, t->tx * TILE_CHUNKS + (s & 7), t->tz * TILE_CHUNKS + (s >> 3));
        if (c) { sample_client(j, c); client |= 1ull << s; }
    }
    j->need = ~client;
    j->saves_ok = g_run.saves;
    j->generator_ok = g_run.generator && g_have_gen;
    j->lua = g_lod_sampler_hook != NULL;
    for (uint64_t m = client; m; m &= m - 1) g_samples[0]++;
    t->client_mask = client;
    t->level = j->level;
    t->state = T_SAMPLING;
    t->resample = 0;
    queue_job(j);
}

static void finish_job(LodJob *j) {
    g_inflight--;
    g_settled = 0;
    LodTile *t = j->tile;
    if (j->kind == 0) {
        g_cpu_bytes -= t->h ? (long long)t->n * t->n * (long long)(sizeof(uint16_t) + sizeof(uint32_t)) : 0;
        free(t->h);
        free(t->rgb);
        t->h = j->h; t->rgb = j->rgb; t->n = j->n;
        j->h = NULL; j->rgb = NULL;
        g_cpu_bytes += (long long)t->n * t->n * (long long)(sizeof(uint16_t) + sizeof(uint32_t));
        g_samples[1] += j->from_region;
        g_samples[2] += j->from_gen;
        t->lua_pos = 0;
        t->state = j->lua ? T_LUA : T_MESH_WAIT;
        /* the neighbours' walls towards it can be made now */
        for (int e = 0; e < 4; e++) {
            LodTile *o = tile_find(t->tx + (e == 2 ? -1 : e == 3 ? 1 : 0), t->tz + (e == 0 ? -1 : e == 1 ? 1 : 0));
            if (o && o->state == T_READY) o->remesh = 1;
        }
    } else {
        tile_free_mesh(t);
        t->verts = j->nverts;
        t->slots = j->slots;
        memcpy(t->slot_first, j->slot_first, sizeof t->slot_first);
        memcpy(t->slot_count, j->slot_count, sizeof t->slot_count);
        t->hmin = j->hmin; t->hmax = j->hmax;
        t->mesh_level = j->level + 1;
        if (g_vbo == 2 && t->verts) {
            int dx = t->tx * LOD_TILE - g_ox, dz = t->tz * LOD_TILE - g_oz;
            for (int i = 0; i < t->verts; i++) { j->verts[i].x += (float)dx; j->verts[i].z += (float)dz; }
            int at = span_take(t->verts);
            if (at < 0) { pool_grow(t->verts); at = span_take(t->verts); }
            p_bind(LOD_ARRAY_BUFFER, g_pool);
            p_subdata(LOD_ARRAY_BUFFER, (ptrdiff_t)(sizeof(LodVert) * (size_t)at), (ptrdiff_t)(sizeof(LodVert) * (size_t)t->verts), j->verts);
            p_bind(LOD_ARRAY_BUFFER, 0);
            t->pool_at = at;
            g_pool_used += t->verts;
            g_gpu_bytes += (long long)t->verts * (long long)sizeof(LodVert);
        } else if (g_vbo && t->verts) {
            GLuint b;
            p_gen(1, &b);
            p_bind(LOD_ARRAY_BUFFER, b);
            p_data(LOD_ARRAY_BUFFER, (ptrdiff_t)(sizeof(LodVert) * (size_t)t->verts), j->verts, LOD_STATIC_DRAW);
            p_bind(LOD_ARRAY_BUFFER, 0);
            t->vbo = b;
            g_gpu_bytes += (long long)t->verts * (long long)sizeof(LodVert);
        } else if (t->verts) {
            t->cpu = j->verts;
            j->verts = NULL;
            g_cpu_bytes += (long long)t->verts * (long long)sizeof(LodVert);
        }
        t->state = T_READY;
        g_mesh_ms_sum += j->ms;
        g_mesh_ms_n++;
    }
    job_free(j);
}

/* the mod's sampler for the cells nothing filled, a time budget a frame, with the mods' lock if it can be had now */
static void run_lua(LodTile *t, double deadline) {
    if (!g_lod_sampler_hook) { t->state = T_MESH_WAIT; return; }
    if (!mods_lock_try()) return;
    int c = 1 << t->level, n = t->n;
    while (t->lua_pos < n * n && render_now_seconds() < deadline) {
        int i = t->lua_pos++;
        if (t->h[i] != 0xFFFF || !g_lod_sampler_hook) continue;
        int x = t->tx * LOD_TILE + (i % n) * c + c / 2, z = t->tz * LOD_TILE + (i / n) * c + c / 2, h = 0;
        uint32_t rgb = 0;
        if (g_lod_sampler_hook(x, z, c, &h, &rgb)) {
            t->h[i] = (uint16_t)(h < 0 ? 0 : h > 256 ? 256 : h);
            t->rgb[i] = rgb & 0xFFFFFFu;
            g_samples[3]++;
        }
    }
    mods_unlock();
    if (t->lua_pos >= n * n) t->state = T_MESH_WAIT;
}

static double g_far_plane;

int lod_active(void) {
    if (!g_cfg_enabled) {
        if (g_tile_n || g_pool_ready) lod_reset();
        g_lod_fog_far = 0.0f;
        return 0;
    }
    return 1;
}

double lod_far_plane(void) { return g_far_plane; }

typedef struct Want { LodTile *t; float d; } Want;
static int cmp_want(const void *a, const void *b) {
    float x = ((const Want *)a)->d, y = ((const Want *)b)->d;
    return x < y ? -1 : x > y;
}

static void lod_frame_body(World *w, double cam_x, double cam_y, double cam_z);
void lod_frame(World *w, double cam_x, double cam_y, double cam_z) {
    double t0 = render_now_seconds();
    lod_frame_body(w, cam_x, cam_y, cam_z);
    g_frame_s += render_now_seconds() - t0;
    g_frame_n++;
}

static void lod_frame_body(World *w, double cam_x, double cam_y, double cam_z) {
    (void)cam_y;
    if (!w) return;
    LodSettings s;
    lod_get_settings(&s);
    if (!s.enabled) return;
    if (w != g_world || w->dimension != g_dim) { lod_reset(); g_world = w; g_dim = w->dimension; }
    if (s.detail != g_run.detail) for (int i = 0; i < TILE_BUCKETS; i++) for (LodTile *t = g_tiles[i]; t; t = t->next) t->want = -1;
    g_run = s;
    if (!world_dimension_is_surface(w->dimension)) { g_lod_fog_far = 0.0f; g_far_plane = 0.0; return; }
    g_lod_fog_far = (float)s.distance;
    g_far_plane = s.distance * 1.5;
    gl_init();
    int ctile_x = floor_i(cam_x) >> 7, ctile_z = floor_i(cam_z) >> 7;
    if (g_origin_set && (abs(ctile_x * LOD_TILE - g_ox) > 65536 || abs(ctile_z * LOD_TILE - g_oz) > 65536)) {
        World *keep = g_world;      /* float positions lose their sub-block bits that far out: begin again here */
        lod_reset();
        g_world = keep;
        g_dim = w->dimension;
    }
    if (!g_origin_set) { g_ox = ctile_x * LOD_TILE; g_oz = ctile_z * LOD_TILE; g_origin_set = 1; }
    colors_build();
    pool_start(w);
    /* what the workers finished */
    sc_mutex_lock(&g_q_lock);
    LodJob *done = g_done;
    g_done = NULL;
    sc_mutex_unlock(&g_q_lock);
    while (done) { LodJob *n = done->next; finish_job(done); done = n; }

    /* The tiles the distance covers, nearest first: worked out again when the camera's chunk, the distance, the detail or
     * the render distance has changed - at 8192 blocks that is some 13 000 tiles, too many to sort every frame. */
    int ctx = floor_i(cam_x) >> 7, ctz = floor_i(cam_z) >> 7, tr = s.distance / LOD_TILE + 1;
    int rd = g_options.render_distance, ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    static Want *want;
    static int want_cap, nw, l_ccx, l_ccz, l_dist, l_detail, l_rd;
    if (!g_list_ok || ccx != l_ccx || ccz != l_ccz || s.distance != l_dist || s.detail != l_detail || rd != l_rd) {
        g_list_ok = 1;
        g_settled = 0;
        l_ccx = ccx; l_ccz = ccz; l_dist = s.distance; l_detail = s.detail; l_rd = rd;
        g_stamp++;
        nw = 0;
        for (int dz = -tr; dz <= tr; dz++)
            for (int dx = -tr; dx <= tr; dx++) {
                int tx = ctx + dx, tz = ctz + dz;
                double ox = tx * LOD_TILE + LOD_TILE / 2 - cam_x, oz = tz * LOD_TILE + LOD_TILE / 2 - cam_z;
                double d = sqrt(ox * ox + oz * oz);
                if (d > s.distance + LOD_TILE) continue;
                /* every chunk of it inside the render distance: it only stands in for chunks not loaded yet */
                int c0x = tx * TILE_CHUNKS, c0z = tz * TILE_CHUNKS;
                int inside = c0x >= ccx - rd && c0x + TILE_CHUNKS - 1 <= ccx + rd && c0z >= ccz - rd &&
                             c0z + TILE_CHUNKS - 1 <= ccz + rd;
                /* the distance from the loaded square's edge to the tile's nearest point, in blocks */
                double nx = cam_x < tx * LOD_TILE ? tx * LOD_TILE - cam_x : cam_x > (tx + 1) * LOD_TILE ? cam_x - (tx + 1) * LOD_TILE : 0;
                double nz = cam_z < tz * LOD_TILE ? tz * LOD_TILE - cam_z : cam_z > (tz + 1) * LOD_TILE ? cam_z - (tz + 1) * LOD_TILE : 0;
                double e = (nx > nz ? nx : nz) - rd * 16.0;
                if (e < 0) e = 0;
                LodTile *t = tile_find(tx, tz);
                if (!t) {
                    t = xcalloc(1, sizeof *t);
                    t->tx = tx; t->tz = tz;
                    t->pool_at = -1;
                    unsigned hsh = tile_hash(tx, tz);
                    t->next = g_tiles[hsh];
                    g_tiles[hsh] = t;
                    g_tile_n++;
                }
                t->stamp = g_stamp;
                int lv = want_level(e, inside, t->mesh_level || t->state != T_NEW ? t->want : -1);
                t->want = lv;
                if (nw == want_cap) { want_cap = want_cap ? want_cap * 2 : 1024; want = xrealloc(want, sizeof *want * (size_t)want_cap); }
                want[nw].t = t;
                want[nw].d = (float)d;
                nw++;
            }
        qsort(want, (size_t)nw, sizeof *want, cmp_want);
        /* the tiles nothing wants any more */
        for (int i = 0; i < TILE_BUCKETS; i++)
            for (LodTile **pp = &g_tiles[i]; *pp;) {
                LodTile *t = *pp;
                if (t->stamp != g_stamp && t->state != T_SAMPLING && t->state != T_MESHING) { *pp = t->next; tile_free(t); }
                else pp = &t->next;
            }
    }
    double deadline = render_now_seconds() + 0.002;
    /* chunks that have come to the client since a tile near the loaded square was sampled: sample it again (a slice
     * of them a frame) */
    static int rescan;
    if (++rescan % 30 == 0)
        for (int i = 0; i < nw; i++) {
            LodTile *t = want[i].t;
            if (t->state != T_READY || t->resample) continue;
            int c0x = t->tx * TILE_CHUNKS, c0z = t->tz * TILE_CHUNKS;
            if (c0x > ccx + rd + 1 || c0x + TILE_CHUNKS - 1 < ccx - rd - 1 || c0z > ccz + rd + 1 || c0z + TILE_CHUNKS - 1 < ccz - rd - 1)
                continue;
            /* wholly inside the square: drawn only where a chunk is missing, and a chunk that came is the terrain's */
            if (c0x >= ccx - rd && c0x + TILE_CHUNKS - 1 <= ccx + rd && c0z >= ccz - rd && c0z + TILE_CHUNKS - 1 <= ccz + rd)
                continue;
            for (int sl = 0; sl < 64 && !t->resample; sl++)
                if (!(t->client_mask >> sl & 1) && world_get_chunk_if_loaded(w, c0x + (sl & 7), c0z + (sl >> 3))) t->resample = 1;
            if (t->resample) g_settled = 0;
        }
    if (g_settled) return;
    /* the work, nearest first, a few jobs out per worker; the clock asked every 32 tiles */
    int qmax = g_workers * 3, todo = g_inflight > 0, i = 0;
    for (; i < nw; i++) {
        if ((i & 31) == 31 && render_now_seconds() >= deadline) break;
        LodTile *t = want[i].t;
        if (t->state != T_READY || t->resample || t->remesh || t->level != t->want) todo = 1;
        if (t->state == T_LUA) { run_lua(t, deadline); continue; }
        if (t->state == T_MESH_WAIT && g_inflight < qmax) { start_mesh(t); continue; }
        if (t->state == T_SAMPLING || t->state == T_MESHING) continue;
        if (g_inflight >= qmax) continue;
        if (t->state == T_NEW || t->resample || (t->state == T_READY && t->level != t->want)) start_sample(t, w);
        else if (t->state == T_READY && t->remesh) start_mesh(t);
    }
    if (i == nw && !todo) g_settled = 1;
}

/* ======================================================================== drawing */
static GLint *g_first;
static GLsizei *g_count;
static int g_runs_cap;

static void push_run(int *runs, int first, int count) {
    if (*runs && g_first[*runs - 1] + g_count[*runs - 1] == first) { g_count[*runs - 1] += count; return; }
    if (*runs == g_runs_cap) {
        g_runs_cap = g_runs_cap ? g_runs_cap * 2 : 1024;
        g_first = xrealloc(g_first, sizeof(GLint) * (size_t)g_runs_cap);
        g_count = xrealloc(g_count, sizeof(GLsizei) * (size_t)g_runs_cap);
    }
    g_first[*runs] = first;
    g_count[*runs] = count;
    (*runs)++;
}

static void draw_runs(int runs) {
    if (runs == 1) glDrawArrays(GL_TRIANGLES, g_first[0], g_count[0]);
    else if (p_multi) p_multi(GL_TRIANGLES, g_first, g_count, runs);
    else for (int r = 0; r < runs; r++) glDrawArrays(GL_TRIANGLES, g_first[r], g_count[r]);
}

/* the camera's modelview with an offset folded in (glTranslatef without the call) */
static void offset_matrix(const GLfloat cam_m[16], GLfloat out[16], float tx, float ty, float tz) {
    memcpy(out, cam_m, sizeof(GLfloat) * 16);
    for (int k = 0; k < 4; k++) out[12 + k] = cam_m[k] * tx + cam_m[4 + k] * ty + cam_m[8 + k] * tz + cam_m[12 + k];
}

static int lod_draw_body(double cam_x, double cam_y, double cam_z, const void *frustum);
int lod_draw(double cam_x, double cam_y, double cam_z, const void *frustum) {
    double t0 = render_now_seconds();
    int n = lod_draw_body(cam_x, cam_y, cam_z, frustum);
    g_draw_s += render_now_seconds() - t0;
    g_draw_n++;
    return n;
}

static int lod_draw_body(double cam_x, double cam_y, double cam_z, const void *frustum) {
    const Frustum *f = frustum;
    if (!g_tile_n || !world_dimension_is_surface(g_dim)) return 0;
    int rd = g_options.render_distance, ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4, cells = 0;
    int shared = g_vbo == 2 && g_pool;
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    chunks_lightmap_bind(1);
    chunks_lightmap_coords(240 << 16);   /* full sky light, no block light: the lightmap's daylight colour */
    glColor4f(1, 1, 1, 1);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glMatrixMode(GL_MODELVIEW);
    GLfloat cam_m[16], m16[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, cam_m);
    int runs = 0;
    if (shared) {               /* one buffer, one set of pointers, one modelview for every tile */
        offset_matrix(cam_m, m16, (float)(g_ox - cam_x), (float)-cam_y, (float)(g_oz - cam_z));
        glLoadMatrixf(m16);
        p_bind(LOD_ARRAY_BUFFER, g_pool);
        glVertexPointer(3, GL_FLOAT, sizeof(LodVert), (const void *)(uintptr_t)offsetof(LodVert, x));
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(LodVert), (const void *)(uintptr_t)offsetof(LodVert, r));
    }
    for (int i = 0; i < TILE_BUCKETS; i++)
        for (LodTile *t = g_tiles[i]; t; t = t->next) {
            if (!t->verts || !t->mesh_level || (shared && t->pool_at < 0)) continue;
            float x0 = (float)(t->tx * LOD_TILE - cam_x), z0 = (float)(t->tz * LOD_TILE - cam_z);
            float y0 = (float)(t->hmin - 1 - cam_y), y1 = (float)(t->hmax - cam_y);
            if (f && !frustum_box_visible(f, x0, y0, z0, x0 + LOD_TILE, y1, z0 + LOD_TILE)) continue;
            int c0x = t->tx * TILE_CHUNKS, c0z = t->tz * TILE_CHUNKS, base = shared ? t->pool_at : 0;
            int in_reach = !(c0x > ccx + rd + 1 || c0x + TILE_CHUNKS - 1 < ccx - rd - 1 || c0z > ccz + rd + 1 ||
                             c0z + TILE_CHUNKS - 1 < ccz - rd - 1);
            if (!shared) runs = 0;
            int before = runs;
            if (!in_reach) {    /* nothing of it is the chunk renderer's: the whole tile */
                push_run(&runs, base, t->verts);
                cells += t->verts / LOD_FACE_VERTS;
            } else {
                int spl = t->slots == 64 ? 8 : 4, cps = TILE_CHUNKS / spl;
                for (int s = 0; s < t->slots; s++) {
                    if (!t->slot_count[s]) continue;
                    /* leave out what the chunk renderer draws (a 2x2 slot only when it draws all four) */
                    int sx = c0x + (s % spl) * cps, sz = c0z + (s / spl) * cps, covered = 1;
                    for (int k = 0; k < cps * cps && covered; k++) covered = chunks_column_covered(sx + k % cps, sz + k / cps);
                    if (covered) continue;
                    push_run(&runs, base + t->slot_first[s], t->slot_count[s]);
                    cells += t->slot_count[s] / LOD_FACE_VERTS;
                }
            }
            if (shared || runs == before) continue;
            offset_matrix(cam_m, m16, x0, (float)-cam_y, z0);
            glLoadMatrixf(m16);
            if (t->vbo) {
                p_bind(LOD_ARRAY_BUFFER, t->vbo);
                glVertexPointer(3, GL_FLOAT, sizeof(LodVert), (const void *)(uintptr_t)offsetof(LodVert, x));
                glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(LodVert), (const void *)(uintptr_t)offsetof(LodVert, r));
            } else {
                glVertexPointer(3, GL_FLOAT, sizeof(LodVert), &t->cpu->x);
                glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(LodVert), &t->cpu->r);
            }
            draw_runs(runs);
        }
    if (shared && runs) draw_runs(runs);
    glLoadMatrixf(cam_m);
    if (g_vbo) p_bind(LOD_ARRAY_BUFFER, 0);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    chunks_lightmap_bind(0);
    glEnable(GL_TEXTURE_2D);
    g_cells_drawn = cells;
    return cells;
}

void lod_stats(LodStats *out) {
    memset(out, 0, sizeof *out);
    out->tiles = g_tile_n;
    for (int i = 0; i < TILE_BUCKETS; i++)
        for (LodTile *t = g_tiles[i]; t; t = t->next) {
            if (t->mesh_level) out->tiles_meshed++;
            if (t->state != T_READY) out->tiles_pending++;
        }
    out->cells_drawn = g_cells_drawn;
    out->jobs_running = g_running;
    out->gpu_bytes = g_gpu_bytes;
    out->cpu_bytes = g_cpu_bytes;
    out->samples_client = g_samples[0];
    out->samples_region = g_samples[1];
    out->samples_generator = g_samples[2];
    out->samples_lua = g_samples[3];
    out->mesh_ms = g_mesh_ms_n ? g_mesh_ms_sum / g_mesh_ms_n : 0.0;
    out->frame_ms = g_frame_n ? g_frame_s / g_frame_n * 1e3 : 0.0;
    out->draw_ms = g_draw_n ? g_draw_s / g_draw_n * 1e3 : 0.0;
    g_frame_s = g_draw_s = 0.0;   /* since the last asking */
    g_frame_n = g_draw_n = 0;
}
