/* render_chunks.c - chunk section meshes (RenderGlobal / ViewFrustum / RenderChunk / ChunkRenderDispatcher in 1.12.2)
 * for fixed-function OpenGL: per 16^3 section and RenderLayer a client-side interleaved T2F_C4UB_V3F array (positions
 * relative to the section origin) plus per-vertex base colour and lightmap coordinates. With GL 1.3 multitexture the
 * lightmap is a texture on unit 1 as in vanilla; without it the colours are recomputed on the CPU when the lightmap
 * changes. Every layer is uploaded into per-region vertex buffers (see the arena section) - the opaque ones once
 * per rebuild, the translucent one again whenever its back-to-front sort is redone, as vanilla's
 * RESORT_TRANSPARENCY task does; without vertex buffers everything is drawn from client arrays.
 *
 * Meshes are built on a pool of chunk batcher threads, as vanilla's ChunkRenderDispatcher does; chunks_update is
 * RenderGlobal.updateChunks and only collects finished work and queues more. A worker reads the live world through
 * a WorldChunkView (the ChunkCache equivalent) and touches nothing the game thread can resize or free - see the
 * batcher section below for what that costs and why each part of it is needed.
 *
 * Coordinate convention for chunks_draw_layer: the caller's modelview must contain only the camera rotation (camera at
 * the origin, like vanilla's RenderGlobal); each section is drawn with glTranslatef(origin - camera). The Frustum
 * passed in must therefore be built (frustum_from_gl) with that same camera-relative modelview.
 *
 * Internal exports:
 *   const uint8_t *chunks_lightmap_table(void);
 *   int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
 *   int chunks_debug_vertex(int layer, int index, float out[10]);   x,y,z,u,v,r,g,b,sky,blk of the last debug build
 *   int chunks_debug_resort(int cx, int sy, int cz, double cam_x, double cam_y, double cam_z);
 */
#include "render.h"
#include "blocks_internal.h"
#include "platform.h"   /* plat_gl_proc for the vertex buffer entry points */
#include "options.h"
#include "ultrafps.h"   /* UltraFPS: builder threads, uploads per frame, biome blend, mesh copies */
#include "render_gl.h"   /* UltraFPS: the GLSL terrain program and its vertex */
#include "render_shader.h"   /* gl_caps: which of the entry points below the GL really has */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#include <time.h>       /* clock_gettime(CLOCK_THREAD_CPUTIME_ID) for SC_MESHLOG */
#endif

/* ---- keep in sync with render_util.c / render_block.c ---- */
typedef struct RVAttr { float sky, blk; uint8_t r, g, b, a; } RVAttr;
typedef struct RMesh { Vertex *v; RVAttr *a; int count, cap; } RMesh;

void   rmesh_reserve(RMesh *m, int extra);
void   rmesh_free(RMesh *m);
void   lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]);
double render_now_seconds(void);
int    blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
int    blockrender_block_hidden(World *w, BState stored, int x, int y, int z, BState *memo, int *memo_ok);
void   blockrender_reset_cache(void);
void   render_colors_set_biome_blend(int enabled);

const uint8_t *chunks_lightmap_table(void);
int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
int chunks_debug_vertex(int layer, int index, float out[10]);

/* ======================================================================== state */

/* Quads of a layer grouped by the face they belong to (Facing order, 6 = not axis aligned), so a group whose faces
 * all point away from the camera is never submitted. plane_min/plane_max are the group's face coordinates relative
 * to the section origin. */
typedef struct FaceGroup { int start, count; float plane_min, plane_max; } FaceGroup;

/* The modelview puts the camera at the view entity's FEET and applies -eyeHeight itself (rw_setup_camera), so the
 * cam_y handed to chunks_draw_layer is the feet position - right for the per-section translate, but the face-group
 * test has to ask what the EYE can see. Without this the up-faces between the feet and the eye (the floor you are
 * standing on, and every block top up to eye height) are culled as if they were edge-on. */
static float g_eye_height;
void chunks_set_eye_height(float eye) { g_eye_height = eye; }

typedef struct Section {
    uint8_t built, dirty;
    uint8_t queued;        /* a build for this section is in the batcher's queue or running */
    RMesh layer[LAYER_COUNT];
    FaceGroup group[LAYER_COUNT][7];
    int lm_rev[LAYER_COUNT];
    /* RenderChunk's uploaded geometry: where the layer's vertices sit in its region's vertex buffer (see the arena
     * section). Every layer is uploaded, the translucent one included: when its sort is redone (resort_translucent)
     * its range is rewritten, which is what vanilla's RESORT_TRANSPARENCY task does. */
    int arena_off[LAYER_COUNT], arena_cnt[LAYER_COUNT];
    uint8_t vbo_ok[LAYER_COUNT];       /* uploaded and current */
    uint64_t vis;          /* SetVisibility: bit (from * 6 + to) set when faces connect through the section */
    int frame;             /* last BFS frame that reached this section */
    int walked;            /* the walk (g_walk_no) that put it in renderInfos */
    int walk_idx;          /* and its place in renderInfos */
} Section;

/* ARB_vertex_buffer_object, resolved at run time. Without it every visible section re-specifies its vertex array
 * from client memory each frame (about 7 MB a frame of solid geometry at render distance 16) and the driver copies
 * all of it again; with it the geometry is uploaded once when the section is rebuilt. Vanilla does the same when
 * OpenGlHelper.useVbo() is on, and falls back to client arrays when it is not. */
#define SC_ARRAY_BUFFER 0x8892
#define SC_STATIC_DRAW  0x88E4
typedef void (APIENTRY *PFNGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNDeleteBuffers)(GLsizei, const GLuint *);
typedef void (APIENTRY *PFNBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void (APIENTRY *PFNBufferSubData)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
typedef void (APIENTRY *PFNActiveTexture)(GLenum);
static PFNGenBuffers p_gen_buffers;
static PFNDeleteBuffers p_delete_buffers;
static PFNBindBuffer p_bind_buffer;
static PFNBufferData p_buffer_data;
static PFNBufferSubData p_buffer_sub_data;
static PFNActiveTexture p_active_texture, p_client_active_texture;
typedef void (APIENTRY *PFNMultiDrawArrays)(GLenum, const GLint *, const GLsizei *, GLsizei);
static PFNMultiDrawArrays p_multi_draw_arrays;   /* GL 1.4; one call per section instead of one per facing */
typedef void (APIENTRY *PFNCopyBufferSubData)(GLenum, GLenum, ptrdiff_t, ptrdiff_t, ptrdiff_t);
static PFNCopyBufferSubData p_copy_buffer_sub_data;   /* GL 3.1: growing a region buffer without re-uploading it */
#define SC_COPY_READ_BUFFER 0x8F36
static int g_vbo_ok;

/* The lightmap as a texture on unit 1, as vanilla does (EntityRenderer.lightmapTexture, OpenGlHelper.lightmapTexUnit,
 * texture matrix scale 1/256 + translate 8): each vertex carries (sky, block) as texture coordinates and GL_LINEAR
 * filtering does exactly the bilinear lookup lightmap_sample does on the CPU. Without it every lightmap change -
 * the sky drifting, torch flicker - recoloured and re-uploaded every visible section on the game thread, a 20-80 ms
 * frame at render distance 16-32 several times a second. Only when GL 1.3 multitexture is missing does that CPU path
 * remain. The vertex buffer of a section then holds its Vertex array followed by its RVAttr array (base colour and
 * lightmap coordinates). */
#define SC_TEXTURE0 0x84C0
#define SC_TEXTURE1 0x84C1
#define SC_CLAMP_TO_EDGE 0x812F
static int g_mt;                /* lightmap texture path active */
static GLuint g_lm_tex;
static uint8_t g_lm_exact[768]; /* the lightmap as last set, without the CPU path's change threshold */
static int g_lm_tex_dirty = 1;

static void vbo_init(void) {
    static int tried;
    if (tried) return;
    tried = 1;
    /* each entry point only where the version or the extension string promises it: a non-NULL pointer is no proof
     * (GLX hands out stubs for any name) */
    const GlCaps *caps = gl_caps();
    int v = caps->version;
    p_active_texture = (PFNActiveTexture)gl_proc_checked(v >= 13, "glActiveTexture", caps->multitexture, "glActiveTextureARB");
    p_client_active_texture = (PFNActiveTexture)gl_proc_checked(v >= 13, "glClientActiveTexture", caps->multitexture,
                                                                "glClientActiveTextureARB");
    if (!getenv("SC_NO_MULTIDRAW"))
        p_multi_draw_arrays = (PFNMultiDrawArrays)gl_proc_checked(v >= 14, "glMultiDrawArrays", caps->multi_draw,
                                                                  "glMultiDrawArraysEXT");
    /* ARB_copy_buffer names its entry point without a suffix */
    p_copy_buffer_sub_data = (PFNCopyBufferSubData)gl_proc_checked(caps->copy_buffer, "glCopyBufferSubData", 0, NULL);
    g_mt = p_active_texture && p_client_active_texture && getenv("SC_NO_LIGHTMAP_TEX") == NULL;
    log_info("chunks: lightmap %s", g_mt ? "texture on unit 1" : "applied on the CPU");
    if (!g_options.use_vbo) { log_info("chunks: vertex buffers disabled by useVbo"); return; }
    p_gen_buffers = (PFNGenBuffers)gl_proc_checked(v >= 15, "glGenBuffers", caps->vbo_arb, "glGenBuffersARB");
    p_delete_buffers = (PFNDeleteBuffers)gl_proc_checked(v >= 15, "glDeleteBuffers", caps->vbo_arb, "glDeleteBuffersARB");
    p_bind_buffer = (PFNBindBuffer)gl_proc_checked(v >= 15, "glBindBuffer", caps->vbo_arb, "glBindBufferARB");
    p_buffer_data = (PFNBufferData)gl_proc_checked(v >= 15, "glBufferData", caps->vbo_arb, "glBufferDataARB");
    p_buffer_sub_data = (PFNBufferSubData)gl_proc_checked(v >= 15, "glBufferSubData", caps->vbo_arb, "glBufferSubDataARB");
    g_vbo_ok = p_gen_buffers && p_delete_buffers && p_bind_buffer && p_buffer_data && p_buffer_sub_data;
    log_info("chunks: vertex buffers %s", g_vbo_ok ? "enabled" : "unavailable, using client arrays");
    /* UltraFPS (ultrafps.h): the region buffers hold 16-byte vertices drawn by a GLSL program where the GL has one
     * (render_terrain_glsl.c). It reads the lightmap texture, so only on the multitexture path. Decided once: the
     * buffers are in one format or the other for the whole session. */
    if (g_vbo_ok && g_mt) tsh_init(g_ultrafps);
}

/* Uploads the lightmap texture if it changed: texel (s, t) = (sky, block), so a vertex's RVAttr {sky, blk} is
 * directly its unit-1 texture coordinate. */
static void lightmap_tex_update(void) {
    if (!g_mt || !g_lm_tex_dirty) return;
    uint8_t img[768];
    for (int b = 0; b < 16; b++)
        for (int s = 0; s < 16; s++) memcpy(&img[(b * 16 + s) * 3], &g_lm_exact[(s * 16 + b) * 3], 3);
    p_active_texture(SC_TEXTURE1);
    if (!g_lm_tex) {
        glGenTextures(1, &g_lm_tex);
        glBindTexture(GL_TEXTURE_2D, g_lm_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, SC_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, SC_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, img);
    } else {
        glBindTexture(GL_TEXTURE_2D, g_lm_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGB, GL_UNSIGNED_BYTE, img);
    }
    p_active_texture(SC_TEXTURE0);
    g_lm_tex_dirty = 0;
}

/* OpenGlHelper.setActiveTexture(lightmapTexUnit) + enableLightmap: unit 1 modulates by the lightmap, its texture
 * matrix maps the 0..240 coordinates onto texel centres. */
static void lightmap_enable(int on) {
    p_active_texture(SC_TEXTURE1);
    if (on) {
        glBindTexture(GL_TEXTURE_2D, g_lm_tex);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glMatrixMode(GL_TEXTURE);
        glLoadIdentity();
        glScalef(1.0f / 256.0f, 1.0f / 256.0f, 1.0f / 256.0f);
        glTranslatef(8.0f, 8.0f, 8.0f);
        glMatrixMode(GL_MODELVIEW);
        glEnable(GL_TEXTURE_2D);
    } else {
        glDisable(GL_TEXTURE_2D);
        glMatrixMode(GL_TEXTURE);
        glLoadIdentity();
        glMatrixMode(GL_MODELVIEW);
    }
    p_active_texture(SC_TEXTURE0);
}

/* EntityRenderer.enableLightmap / disableLightmap for what is drawn outside the terrain layers - entities, block
 * entities, the hand - with OpenGlHelper.setLightmapTextureCoords per object. Lit models must take the lightmap
 * after GL lighting, as vanilla's texture unit does: folding it into glColor instead puts it before the lighting
 * sum is clamped, which leaves a face lit by both lights (the top of a mob, sum 1.37) brighter than vanilla wherever
 * the lightmap is below 1. Only with multitexture; without it callers fold the colour in as before. */
typedef void (APIENTRY *PFNMultiTexCoord2f)(GLenum, GLfloat, GLfloat);
static PFNMultiTexCoord2f p_multi_tex_coord2f;

int chunks_lightmap_tex(void) {
    vbo_init();
    if (!p_multi_tex_coord2f && g_mt)
        p_multi_tex_coord2f = (PFNMultiTexCoord2f)plat_gl_proc("glMultiTexCoord2f");
    return g_mt && p_multi_tex_coord2f != NULL;
}

void chunks_lightmap_bind(int on) {
    if (!chunks_lightmap_tex()) return;
    if (on) lightmap_tex_update();
    lightmap_enable(on);
}

/* the unit-1 coordinates of a packed light value (sky << 20 | block << 4); the texture is stored (sky, block) */
void chunks_lightmap_coords(int packed) {
    if (!chunks_lightmap_tex()) return;
    p_multi_tex_coord2f(SC_TEXTURE1, (float)((packed >> 16) & 0xFFFF), (float)(packed & 0xFFFF));
}

/* the unit-1 texture switched on or off without touching its matrix (RenderLivingBase.setScoreTeamColor) */
void chunks_lightmap_texturing(int on) {
    if (!chunks_lightmap_tex()) return;
    p_active_texture(SC_TEXTURE1);
    if (on) glEnable(GL_TEXTURE_2D); else glDisable(GL_TEXTURE_2D);
    p_active_texture(SC_TEXTURE0);
}

static int g_uploads_frame;     /* instrumentation */
static int g_frontier_ccx, g_frontier_ccz;   /* the camera column of the last chunks_update, for chunks_frontier */

struct Region;
typedef struct Column {
    int cx, cz;
    Section sec[CHUNK_SECTIONS];
    int in_flight;          /* builds queued or running for this column: it must not be freed while non-zero */
    /* What chunks_update's scan for sections to rebuild would find here, without reading the sections. A Section
     * is a few hundred bytes, so the scan's sixteen-per-column walk over every column in range reads tens of
     * megabytes a frame at render distance 32 to answer "nothing" nearly every time. todo has a bit for each
     * section the scan would take - not queued, and either unbuilt or dirty - and qmask a bit for each section
     * with a build in flight, which the scan skips whatever the world says. A column with an empty todo whose
     * queued sections cover everything Chunk.dirty_sections marks has nothing for the scan. The two are kept in
     * step by col_mark at the four places built, dirty or queued change on a live column. */
    uint16_t todo, qmask;
    struct Region *rgn;     /* the 8x8-column region whose vertex buffers hold this column's opaque layers */
    struct Column *next;
} Column;

static void col_mark(Column *c, int sy) {
    const Section *s = &c->sec[sy];
    uint16_t bit = (uint16_t)(1u << sy);
    if (s->queued) c->qmask |= bit; else c->qmask = (uint16_t)(c->qmask & ~bit);
    if (!s->queued && (!s->built || s->dirty)) c->todo |= bit; else c->todo = (uint16_t)(c->todo & ~bit);
}

/* SC_REBUILD_ALL=1 goes back to taking every section inside the render distance as a rebuild candidate, rather
 * than only the ones the visibility walk reached, so the two can be measured out of one binary. */
static int rebuild_walk_only(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_REBUILD_ALL"); on = !(e && atoi(e)); }
    return on;
}

/* SC_MESH_FILL=1 meshes the sections the visibility walk never reached as well, with whatever the frontier is not
 * using, so that turning the camera has less to build. Off by default, and measured: see the performance chapter's
 * list of things that did not pay. */
static int mesh_fill_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_MESH_FILL"); on = e ? atoi(e) : 0; }
    return on;
}

/* SC_COLMASK=0 makes the scan read the sections as it did before, so the two can be measured out of one binary. */
static int col_mask_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_COLMASK"); on = e ? atoi(e) : 1; }
    return on;
}

/* ======================================================================== chunk batcher (ChunkRenderDispatcher)
 * Vanilla builds section meshes on "Chunk Batcher" threads and leaves the game thread only the GL upload; building
 * on the game thread is what makes walking into new terrain stutter. The build reads the world exactly as vanilla's
 * RenderChunk does, through what ChunkCache gives it: live Chunk objects, no copy and no lock. Vanilla can do that
 * because the garbage collector keeps a Chunk alive while a worker holds it and because a torn read of one block is
 * only ever a momentarily wrong-looking quad; here the lifetime half is explicit (world_chunk_render_ref pins the
 * 3x3 columns a build reads, and world.c holds an unload over until the last build finishes) and the tearing half
 * is the same accepted race as vanilla's. The mesh itself is built into the job's own buffers and swapped into the
 * Section by the game thread, so drawing never sees a half-built section. */
#ifdef _WIN32
typedef CRITICAL_SECTION Mutex;
typedef CONDITION_VARIABLE Cond;
static void mutex_init(Mutex *m) { InitializeCriticalSection(m); }
static void mutex_lock(Mutex *m) { EnterCriticalSection(m); }
static void mutex_unlock(Mutex *m) { LeaveCriticalSection(m); }
static void cond_init(Cond *c) { InitializeConditionVariable(c); }
static void cond_wait(Cond *c, Mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
static void cond_broadcast(Cond *c) { WakeAllConditionVariable(c); }
#else
typedef pthread_mutex_t Mutex;
typedef pthread_cond_t Cond;
static void mutex_init(Mutex *m) { pthread_mutex_init(m, NULL); }
static void mutex_lock(Mutex *m) { pthread_mutex_lock(m); }
static void mutex_unlock(Mutex *m) { pthread_mutex_unlock(m); }
static void cond_init(Cond *c) { pthread_cond_init(c, NULL); }
static void cond_wait(Cond *c, Mutex *m) { pthread_cond_wait(c, m); }
static void cond_broadcast(Cond *c) { pthread_cond_broadcast(c); }
#endif

typedef struct BuildJob {
    int cx, sy, cz;
    double cam_x, cam_y, cam_z;
    Chunk *refs[9];             /* the 3x3 columns the build reads, pinned for its lifetime */
    Section out;                /* staging: only the mesh, groups and vis are filled in */
    int quads;
    struct BuildJob *next;
} BuildJob;

#define MAX_WORKERS 8
static Mutex g_q_lock;
static Cond g_q_cond;
static BuildJob *g_todo_head, *g_todo_tail;   /* game thread -> workers, nearest first */
static BuildJob *g_done_head, *g_done_tail;   /* workers -> game thread */
static int g_todo_count, g_running;
static int g_workers, g_pool_quit, g_pool_ready;
#ifdef _WIN32
static HANDLE g_worker_handles[MAX_WORKERS];   /* for pool_drain's priority boost */
static int g_low_priority;                    /* the batcher threads run below the game thread's priority */
#endif
static void pool_start(void);
static void pool_drain(void);
static void pool_cancel_queued(void);

/* SC_MESHLOG=1: the CPU time the batcher threads spend in build_section, logged every 1000 sections - the measure
 * the meshing optimisations in the manual's performance chapter are given in. Thread CPU time, not wall time, so
 * that other work on the machine does not count. Windows only offers it at full resolution as a cycle count. */
static int g_meshlog = -1;
static uint64_t g_mesh_ticks, g_mesh_sections, g_mesh_quads;
static uint64_t thread_cpu_ticks(void) {
#ifdef _WIN32
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return c;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
#endif
}
static void meshlog_report(void) {
    if (!g_mesh_sections) return;
#ifdef _WIN32
    log_info("chunks: %llu sections meshed, %.1f kcycles CPU each, %.1f quads each", (unsigned long long)g_mesh_sections,
             (double)g_mesh_ticks / (double)g_mesh_sections / 1e3, (double)g_mesh_quads / (double)g_mesh_sections);
#else
    log_info("chunks: %llu sections meshed, %.1f us CPU each, %.1f quads each", (unsigned long long)g_mesh_sections,
             (double)g_mesh_ticks / (double)g_mesh_sections / 1e3, (double)g_mesh_quads / (double)g_mesh_sections);
#endif
}
static void meshlog_add(uint64_t ticks, int quads) {   /* under g_q_lock */
    g_mesh_ticks += ticks;
    g_mesh_quads += (uint64_t)quads;
    if (++g_mesh_sections % 1000 == 0) meshlog_report();
}

#define COL_BUCKETS 4096

static World *g_w;
static RenderSettings g_set = {8, 2, 1, 4, 1};
static Column *g_cols[COL_BUCKETS];
static uint8_t g_lightmap[768];
static int g_lm_rev = 1;
static uint8_t *g_lut;          /* (blk * 241 + sky) * 3, for integer coords, built lazily per revision */
static int g_lut_rev;
static double g_sort_x = -1e30, g_sort_y = -1e30, g_sort_z = -1e30;
static ChunkStats g_stats;
static int g_chunks_updated;   /* RenderChunk.renderChunksUpdated: sections rebuilt, read and reset once a second */
static ChunkTiming g_timing;
void chunks_timing(ChunkTiming *out) { if (out) *out = g_timing; }
/* RenderGlobal.displayListEntitiesDirty: the visibility walk is rerun only when this is set or the camera moved
 * or turned (see chunks_draw_layer) */
static int g_walk_dirty = 1;
static void recolour(RMesh *m);
/* RenderGlobal.renderInfos: the sections the last walk reached, in walk order (s is NULL for a start section whose
 * column has no mesh yet), and per layer the indices of those that have geometry in it */
struct Column;
typedef struct Walk { Section *s; struct Column *col; int cx, sy, cz; uint8_t dirs; int8_t from; } Walk;
static Walk *g_walk;
static int g_walk_cap, g_walk_n, g_frame_no;
static int g_walk_no;          /* counts the walks: Section.walked == g_walk_no means "in the current renderInfos" */
static int *g_list[LAYER_COUNT], g_list_cap[LAYER_COUNT], g_list_n[LAYER_COUNT];

static uint32_t col_hash(int cx, int cz) { return ((uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u) & (COL_BUCKETS - 1); }

static Column *col_find(int cx, int cz) {
    for (Column *c = g_cols[col_hash(cx, cz)]; c; c = c->next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}


/* ======================================================================== vertex buffer arenas
 * Vanilla's VboRenderList binds each RenderChunk's buffer, re-specifies the four vertex pointers and pushes a
 * translation for every chunk and layer. With a thousand and more sections in view (render distance 16-32) that
 * per-section state change, not the geometry, is what the frame costs: the driver revalidates everything at the
 * next draw call. Measured on the RX 590 at render distance 16: 1.9 ms of terrain submission a frame, of which
 * about half follows the matrix change and nearly all the rest the buffer and pointer change; with neither it
 * is 0.2 ms. So the opaque layers of all sections in an 8x8-column region share one vertex buffer per layer, with
 * positions relative to the region's corner: a region is one matrix, one bind, one set of pointers and one
 * glMultiDrawArrays over the visible face groups of all its visible sections. The pixels are the same.
 *
 * Each buffer is sub-allocated first-fit from a free list; when nothing fits it grows on the GPU (arena_repack), or,
 * when it is mostly free space, is reallocated and the live sections re-uploaded packed from their CPU copies.
 * Vertices are interleaved as GpuVertex: the lightmap
 * texture path stores the unlit base colour and the lightmap coordinates, the CPU-lightmap path the lit colour. */
typedef struct GpuVertex { float u, v; uint8_t r, g, b, a; float x, y, z; float sky, blk; } GpuVertex;
typedef struct Span { int start, count; } Span;
typedef struct Arena { GLuint buf; int cap, live; Span *free; int nfree, free_cap; } Arena;
#define REGION_SHIFT 3
#define REGION_COLS (1 << REGION_SHIFT)
#define RGN_BUCKETS 256
typedef struct Region {
    int rx, rz, refs;                   /* refs: columns in the region */
    Arena ar[LAYER_COUNT];
    int slot_frame[LAYER_COUNT], slot[LAYER_COUNT];   /* scratch for grouping the draw lists by region */
    struct Region *next;
} Region;
static Region *g_rgns[RGN_BUCKETS];
static GpuVertex *g_stage;
static int g_stage_cap;
static TerrainVertex16 *g_stage16;   /* UltraFPS: the same staged in the GLSL program's format */
static int g_stage16_cap;

/* the size of one vertex in the region buffers: GpuVertex, or TerrainVertex16 under the UltraFPS program */
static size_t gv_size(void) { return tsh_active() ? sizeof(TerrainVertex16) : sizeof(GpuVertex); }

static uint32_t rgn_hash(int rx, int rz) { return ((uint32_t)rx * 0x9E3779B1u ^ (uint32_t)rz * 0x85EBCA77u) & (RGN_BUCKETS - 1); }

static Region *region_get(int cx, int cz) {
    int rx = cx >> REGION_SHIFT, rz = cz >> REGION_SHIFT;
    uint32_t h = rgn_hash(rx, rz);
    for (Region *r = g_rgns[h]; r; r = r->next)
        if (r->rx == rx && r->rz == rz) { r->refs++; return r; }
    Region *r = xcalloc(1, sizeof *r);
    r->rx = rx; r->rz = rz; r->refs = 1;
    r->next = g_rgns[h];
    g_rgns[h] = r;
    return r;
}

static void region_release(Region *r) {
    if (!r || --r->refs > 0) return;
    for (Region **pp = &g_rgns[rgn_hash(r->rx, r->rz)]; *pp; pp = &(*pp)->next)
        if (*pp == r) { *pp = r->next; break; }
    for (int l = 0; l < LAYER_COUNT; l++) {
        if (r->ar[l].buf && p_delete_buffers) p_delete_buffers(1, &r->ar[l].buf);
        free(r->ar[l].free);
    }
    free(r);
}

static int span_alloc(Arena *a, int need) {
    for (int i = 0; i < a->nfree; i++) {
        Span *sp = &a->free[i];
        if (sp->count < need) continue;
        int at = sp->start;
        sp->start += need;
        sp->count -= need;
        if (sp->count == 0) { memmove(sp, sp + 1, sizeof(Span) * (size_t)(a->nfree - i - 1)); a->nfree--; }
        a->live += need;
        return at;
    }
    return -1;
}

/* Returns a span to the free list, merging it with its neighbours; live is the caller's to adjust. */
static void span_insert(Arena *a, int start, int count) {
    int i = 0;
    while (i < a->nfree && a->free[i].start < start) i++;
    int merge_prev = i > 0 && a->free[i - 1].start + a->free[i - 1].count == start;
    int merge_next = i < a->nfree && start + count == a->free[i].start;
    if (merge_prev && merge_next) {
        a->free[i - 1].count += count + a->free[i].count;
        memmove(&a->free[i], &a->free[i + 1], sizeof(Span) * (size_t)(a->nfree - i - 1));
        a->nfree--;
    } else if (merge_prev) {
        a->free[i - 1].count += count;
    } else if (merge_next) {
        a->free[i].start = start;
        a->free[i].count += count;
    } else {
        if (a->nfree == a->free_cap) {
            a->free_cap = a->free_cap ? a->free_cap * 2 : 16;
            a->free = xrealloc(a->free, sizeof(Span) * (size_t)a->free_cap);
        }
        memmove(&a->free[i + 1], &a->free[i], sizeof(Span) * (size_t)(a->nfree - i));
        a->free[i].start = start;
        a->free[i].count = count;
        a->nfree++;
    }
}

/* Writes a section layer's vertices, moved to region-relative positions, at its place in the bound buffer. */
static void arena_write(const Column *c, int sy, int l) {
    const Section *s = &c->sec[sy];
    const RMesh *m = &s->layer[l];
    int n = m->count;
    float dx = (float)((c->cx - (c->rgn->rx << REGION_SHIFT)) * 16), dy = (float)(sy * 16);
    float dz = (float)((c->cz - (c->rgn->rz << REGION_SHIFT)) * 16);
    if (tsh_active()) {     /* UltraFPS: the 16-byte vertex (the program only runs with the lightmap texture) */
        if (n > g_stage16_cap) { g_stage16_cap = n + n / 2; g_stage16 = xrealloc(g_stage16, sizeof(TerrainVertex16) * (size_t)g_stage16_cap); }
        for (int i = 0; i < n; i++) {
            const Vertex *v = &m->v[i];
            const RVAttr *a = &m->a[i];
            tsh_pack(&g_stage16[i], v->x + dx, v->y + dy, v->z + dz, v->u, v->v, &a->r, a->sky, a->blk);
        }
        p_buffer_sub_data(SC_ARRAY_BUFFER, (ptrdiff_t)(sizeof(TerrainVertex16) * (size_t)s->arena_off[l]),
                          (ptrdiff_t)(sizeof(TerrainVertex16) * (size_t)n), g_stage16);
        g_uploads_frame++;
        return;
    }
    if (n > g_stage_cap) { g_stage_cap = n + n / 2; g_stage = xrealloc(g_stage, sizeof(GpuVertex) * (size_t)g_stage_cap); }
    for (int i = 0; i < n; i++) {
        const Vertex *v = &m->v[i];
        const RVAttr *a = &m->a[i];
        GpuVertex *o = &g_stage[i];
        o->u = v->u; o->v = v->v;
        if (g_mt) { o->r = a->r; o->g = a->g; o->b = a->b; o->a = a->a; }
        else { o->r = v->r; o->g = v->g; o->b = v->b; o->a = v->a; }
        o->x = v->x + dx; o->y = v->y + dy; o->z = v->z + dz;
        o->sky = a->sky; o->blk = a->blk;
    }
    p_buffer_sub_data(SC_ARRAY_BUFFER, (ptrdiff_t)(sizeof(GpuVertex) * (size_t)s->arena_off[l]),
                      (ptrdiff_t)(sizeof(GpuVertex) * (size_t)n), g_stage);
    g_uploads_frame++;
}

static Column *col_find(int cx, int cz);

/* Reallocates a region's buffer for a layer with room for `extra` more vertices and re-uploads its live sections
 * packed from the start. */
static void arena_repack(Region *r, int l, int extra) {
    Arena *a = &r->ar[l];
    g_timing.repacks++;
    int cap = a->cap * 2;
    if (cap < a->live + extra + extra / 2) cap = a->live + extra + extra / 2;
    if (cap < 16384) cap = 16384;
    if (a->buf && a->live * 2 >= a->cap && p_copy_buffer_sub_data) {
        /* mostly full: grow it on the GPU (glCopyBufferSubData), keeping every section where it is. Re-uploading
         * the region from the CPU instead cost up to 10 ms in one frame while terrain streamed in. */
        if (cap < a->cap + extra) cap = a->cap + extra;
        GLuint nb;
        p_gen_buffers(1, &nb);
        p_bind_buffer(SC_ARRAY_BUFFER, nb);
        p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(gv_size() * (size_t)cap), NULL, SC_STATIC_DRAW);
        p_bind_buffer(SC_COPY_READ_BUFFER, a->buf);
        p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER, 0, 0, (ptrdiff_t)(gv_size() * (size_t)a->cap));
        p_bind_buffer(SC_COPY_READ_BUFFER, 0);
        p_delete_buffers(1, &a->buf);
        a->buf = nb;
        int old = a->cap;
        a->cap = cap;
        span_insert(a, old, cap - old);
        return;
    }
    if (a->buf && p_copy_buffer_sub_data && !ultra_keep_mesh_copies()) {
        /* UltraFPS with the mesh copies dropped (mesh_drop_cpu): there is nothing on the CPU to re-upload from, so
         * the live sections are packed on the GPU instead, each copied from the old buffer to its new place */
        GLuint nb;
        p_gen_buffers(1, &nb);
        p_bind_buffer(SC_ARRAY_BUFFER, nb);
        p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(sizeof(GpuVertex) * (size_t)cap), NULL, SC_STATIC_DRAW);
        p_bind_buffer(SC_COPY_READ_BUFFER, a->buf);
        int at = 0;
        for (int x = 0; x < REGION_COLS; x++)
            for (int z = 0; z < REGION_COLS; z++) {
                Column *c = col_find((r->rx << REGION_SHIFT) + x, (r->rz << REGION_SHIFT) + z);
                if (!c || c->rgn != r) continue;
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                    Section *s = &c->sec[sy];
                    if (s->arena_cnt[l] == 0) continue;
                    p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER,
                                           (ptrdiff_t)(sizeof(GpuVertex) * (size_t)s->arena_off[l]),
                                           (ptrdiff_t)(sizeof(GpuVertex) * (size_t)at),
                                           (ptrdiff_t)(sizeof(GpuVertex) * (size_t)s->arena_cnt[l]));
                    s->arena_off[l] = at;
                    at += s->arena_cnt[l];
                }
            }
        p_bind_buffer(SC_COPY_READ_BUFFER, 0);
        p_delete_buffers(1, &a->buf);
        a->buf = nb;
        a->cap = cap;
        a->live = at;
        a->nfree = 0;
        span_insert(a, at, cap - at);
        return;
    }
    /* empty, or fragmented to less than half live: pack the live sections from the start */
    g_timing.repacks_cpu++;
    if (!a->buf) p_gen_buffers(1, &a->buf);
    p_bind_buffer(SC_ARRAY_BUFFER, a->buf);
    p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(gv_size() * (size_t)cap), NULL, SC_STATIC_DRAW);
    a->cap = cap;
    int at = 0;
    for (int x = 0; x < REGION_COLS; x++)
        for (int z = 0; z < REGION_COLS; z++) {
            Column *c = col_find((r->rx << REGION_SHIFT) + x, (r->rz << REGION_SHIFT) + z);
            if (!c || c->rgn != r) continue;
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                Section *s = &c->sec[sy];
                if (s->arena_cnt[l] == 0) continue;
                s->arena_off[l] = at;
                at += s->arena_cnt[l];
                arena_write(c, sy, l);
            }
        }
    a->live = at;
    a->nfree = 0;
    span_insert(a, at, cap - at);
}

/* The translucent layer in its region's vertex buffer, which is what vanilla does and the default here. 0 puts it
 * back on the client-array path it used before - one glInterleavedArrays and one draw per section, every frame -
 * so the two can be measured against each other out of one binary, as the manual's performance chapter does.
 * SC_TRANSVBO forces it. */
static int translucent_vbo(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_TRANSVBO"); on = e ? atoi(e) : 1; }
    return on;
}

static void section_release(Column *c, int sy, int l) {
    Section *s = &c->sec[sy];
    if (s->arena_cnt[l]) {
        span_insert(&c->rgn->ar[l], s->arena_off[l], s->arena_cnt[l]);
        c->rgn->ar[l].live -= s->arena_cnt[l];
    }
    s->arena_cnt[l] = 0;
    s->vbo_ok[l] = 0;
}

/* ChunkRenderDispatcher.uploadVertexBuffer for one layer of a section. */
static void section_upload(Column *c, int sy, int l) {
    Section *s = &c->sec[sy];
    int n = s->layer[l].count;
    if (!g_vbo_ok || (l == LAYER_TRANSLUCENT && !translucent_vbo())) { s->vbo_ok[l] = 0; return; }
    Arena *a = &c->rgn->ar[l];
    if (s->arena_cnt[l] != n) {
        section_release(c, sy, l);
        if (n == 0) return;
        int at = span_alloc(a, n);
        if (at < 0) {
            arena_repack(c->rgn, l, n);
            at = span_alloc(a, n);
        }
        s->arena_off[l] = at;
        s->arena_cnt[l] = n;
    }
    if (n == 0) return;
    p_bind_buffer(SC_ARRAY_BUFFER, a->buf);
    arena_write(c, sy, l);
    s->vbo_ok[l] = 1;
}

/* UltraFPS (mesh_copies off): once an opaque layer is in its region's vertex buffer, the CPU copy is only needed to
 * re-upload it - which the lightmap texture path never does (the colours on the GPU are the unlit base colours) and
 * arena_repack then does on the GPU. So the copy is freed and only its vertex count kept; the next rebuild of the
 * section brings a new mesh as always. The translucent layer keeps its copy: its sort is redone on the CPU. */
static void mesh_drop_cpu(Section *s, int l) {
    if (ultra_keep_mesh_copies() || l == LAYER_TRANSLUCENT || !g_mt || !p_copy_buffer_sub_data || !s->vbo_ok[l]) return;
    RMesh *m = &s->layer[l];
    free(m->v);
    free(m->a);
    m->v = NULL;
    m->a = NULL;
    m->cap = 0;
}

static Column *col_get(int cx, int cz) {
    Column *c = col_find(cx, cz);
    if (c) return c;
    c = xcalloc(1, sizeof *c);
    c->cx = cx; c->cz = cz;
    c->todo = 0xFFFFu;              /* nothing is built yet, so every section is a candidate */
    c->rgn = region_get(cx, cz);
    uint32_t h = col_hash(cx, cz);
    c->next = g_cols[h];
    g_cols[h] = c;
    return c;
}

/* The column the walk may step into at (cx, cz), created if this is the first time anything has asked for it.
 * Vanilla has no equivalent question: ViewFrustum allocates a RenderChunk for every position inside the render
 * distance up front, so getRenderChunkOffset always hands setupTerrain something to enter, uncompiled or not.
 * Here a Column came into existence only when one of its sections was queued for a build - so a loaded chunk that
 * had not been meshed yet was a hole the walk could not cross, and the walk would stop at the frontier of what had
 * been meshed and report a world that had stopped growing. A column is still not made for a chunk that is not
 * loaded: there is nothing to draw there and the drop pass would delete it again on the next frame. */
static Column *col_reach(int cx, int cz) {
    Column *c = col_find(cx, cz);
    if (c) return c;
    if (!g_w || !world_get_chunk_if_loaded(g_w, cx, cz)) return NULL;
    return col_get(cx, cz);
}

static void col_free(Column *c) {
    for (int s = 0; s < CHUNK_SECTIONS; s++) {
        for (int l = 0; l < LAYER_COUNT; l++) section_release(c, s, l);
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&c->sec[s].layer[l]);
    }
    region_release(c->rgn);
    free(c);
}

static void default_lightmap(void) {
    for (int b = 0; b < 16; b++)
        for (int s = 0; s < 16; s++) {
            int v = (b > s ? b : s) * 17;
            uint8_t *p = &g_lightmap[(b * 16 + s) * 3];
            p[0] = p[1] = p[2] = (uint8_t)v;
        }
}

const uint8_t *chunks_lightmap_table(void) { return g_lightmap; }

static void apply_settings(const RenderSettings *s) {
    if (s) g_set = *s;
    g_leaves_fancy = g_set.fancy_graphics ? 1 : 0;
    render_colors_set_biome_blend(g_set.biome_blend && UF_ON(biome_blend));   /* UltraFPS "Biome Blend" */
    blockrender_reset_cache();
}

/* BlockLeaves.getRenderLayer depends on the graphics setting */
static RenderLayer block_layer(const Block *b) {
    if (b->id == ID_LEAVES || b->id == ID_LEAVES2 || (b->flags & BF_LEAVES)) return g_leaves_fancy ? LAYER_CUTOUT_MIPPED : LAYER_SOLID;
    return b->layer;
}

void chunks_init(World *w, const RenderSettings *s) {
    thread_guard_client_only("chunks_init");
    chunks_shutdown();
    g_w = w;
    if (w) w->rendered = 1;   /* world.c: this World's unloaded chunks wait for the workers before they are freed */
    default_lightmap();
    memcpy(g_lm_exact, g_lightmap, sizeof g_lm_exact);
    g_lm_tex_dirty = 1;
    g_lm_rev++;
    apply_settings(s);
}

static void light_set_clear(void);   /* RenderGlobal.setLightUpdates, below */

/* mods_models.c: what the mods resolved per position for the world that stops being drawn (and the models it outlived),
 * dropped once no batcher thread can be reading them. NULL until a mod gives a position a model. */
void (*g_chunks_world_released_hook)(void);
/* mods_models.c: a section is about to be built, for whatever reason (a block change, a light change through
 * chunks_light_tick, a renderer reload or a settings change, its chunk's arrival) - on this, the client's thread, so
 * a mod's colour handlers that read the world are asked here what Forge's chunk-render workers ask them during
 * RenderChunk.rebuildChunk (BlockModelRenderer -> BlockColors.colorMultiplier). NULL without such a handler. */
void (*g_chunks_section_build_hook)(World *w, int cx, int sy, int cz);

void chunks_shutdown(void) {
    thread_guard_client_only("chunks_shutdown");
    /* Nothing may still be reading the world or a column: take back what the batcher has not started, wait for what
     * it has, and throw away what it produced. */
    pool_cancel_queued();
    pool_drain();
    if (g_chunks_world_released_hook) g_chunks_world_released_hook();
    if (g_meshlog > 0) meshlog_report();
    if (g_w) g_w->rendered = 0;
    for (BuildJob *j = g_done_head; j;) {
        BuildJob *n = j->next;
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&j->out.layer[l]);
        for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
        free(j);
        j = n;
    }
    g_done_head = g_done_tail = NULL;
    world_free_unreferenced_chunks();   /* drained above: no worker can be holding or traversing a chunk */
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column *c = g_cols[i];
        while (c) { Column *n = c->next; col_free(c); c = n; }
        g_cols[i] = NULL;
    }
    g_walk_dirty = 1;
    g_walk_n = 0;
    memset(g_list_n, 0, sizeof g_list_n);
    free(g_lut); g_lut = NULL; g_lut_rev = 0;
    g_sort_x = g_sort_y = g_sort_z = -1e30;
    memset(&g_stats, 0, sizeof g_stats);
    light_set_clear();   /* RenderGlobal.setWorldAndLoadRenderers: a new RenderGlobal state */
    g_w = NULL;
}

/* Before a resource reload: the batcher threads read the atlas's sprites and the baked models while they mesh, and a
 * reload frees and rebuilds them, so the builds running finish first. What they made is uploaded as usual and then
 * built again with the new resources (chunks_settings_changed marks every section after the reload) - which is also
 * why the builds still waiting in the queue are taken back rather than waited for: they would be thrown away. */
void chunks_quiesce(void) {
    thread_guard_client_only("chunks_quiesce");
    pool_cancel_queued();
    pool_drain();
}

void chunks_settings_changed(const RenderSettings *s) {
    /* the batcher threads read g_set, the leaves and biome-blend flags and the block renderer's sprite cache while
     * they mesh: they stop first, as for a reload, and every section is built again below anyway */
    thread_guard_client_only("chunks_settings_changed");
    pool_cancel_queued();
    pool_drain();
    apply_settings(s);
    for (int i = 0; i < COL_BUCKETS; i++)
        for (Column *c = g_cols[i]; c; c = c->next)
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) { c->sec[sy].dirty = 1; col_mark(c, sy); }
}

void chunks_mark_dirty(int x0, int y0, int z0, int x1, int y1, int z1) {
    thread_guard_client_only("chunks_mark_dirty");
    x0 -= 1; y0 -= 1; z0 -= 1; x1 += 1; y1 += 1; z1 += 1;
    int sy0 = clampi(y0 >> 4, 0, CHUNK_SECTIONS - 1), sy1 = clampi(y1 >> 4, 0, CHUNK_SECTIONS - 1);
    if (y1 < 0 || y0 > 255) return;
    for (int cx = x0 >> 4; cx <= x1 >> 4; cx++)
        for (int cz = z0 >> 4; cz <= z1 >> 4; cz++) {
            Column *c = col_find(cx, cz);
            /* No column here yet: the walk could not enter this position, and world_get_chunk marks a whole chunk
             * through here the moment it is loaded, so this is also where "a chunk arrived" reaches the renderer.
             * The walk has to run again to find out whether it can get there now - and it is the only thing that
             * can, since with nothing built and no column there is no candidate to rebuild either, and the walk
             * reruns on candidates. Without this, a teleport that unloads the whole world leaves the eye's own
             * position column-less on the one frame the walk runs, and then nothing ever asks it again. */
            if (!c) { g_walk_dirty = 1; continue; }
            for (int sy = sy0; sy <= sy1; sy++) { c->sec[sy].dirty = 1; col_mark(c, sy); }
        }
}

/* RenderGlobal.setLightUpdates: notifyLightSet only remembers the position (a HashSet of BlockPos); updateClouds,
 * once a client tick, marks every remembered one for a re-render (markBlocksForUpdate(x - 1 .. x + 1), which is
 * chunks_mark_dirty of the block itself) and empties the set - but only while a render builder is free and no
 * section is waiting to be built. The F3 screen's "L:" is the set's size. Client thread only. */
static int64_t *g_light_set;
static int g_light_cap, g_light_n;

static int64_t light_key(int x, int y, int z) {   /* BlockPos.toLong's packing */
    return (int64_t)(((uint64_t)(uint32_t)x & 0x3FFFFFFu) << 38 | ((uint64_t)(uint32_t)y & 0xFFFu) << 26 |
                     ((uint64_t)(uint32_t)z & 0x3FFFFFFu));
}
static unsigned light_slot(int64_t k, int cap) {
    uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ull;
    return (unsigned)(h >> 32) & (unsigned)(cap - 1);
}
static void light_insert(int64_t *tab, int cap, int64_t k) {
    unsigned i = light_slot(k, cap);
    while (tab[i] != INT64_MIN && tab[i] != k) i = (i + 1) & (unsigned)(cap - 1);
    tab[i] = k;
}

void chunks_light_set(int x, int y, int z) {
    thread_guard_client_only("chunks_light_set");
    if ((g_light_n + 1) * 2 > g_light_cap) {
        int cap = g_light_cap ? g_light_cap * 2 : 256;
        int64_t *tab = xmalloc(sizeof *tab * (size_t)cap);
        for (int i = 0; i < cap; i++) tab[i] = INT64_MIN;
        for (int i = 0; i < g_light_cap; i++) if (g_light_set[i] != INT64_MIN) light_insert(tab, cap, g_light_set[i]);
        free(g_light_set);
        g_light_set = tab;
        g_light_cap = cap;
    }
    int64_t k = light_key(x, y, z);
    unsigned i = light_slot(k, g_light_cap);
    while (g_light_set[i] != INT64_MIN) {
        if (g_light_set[i] == k) return;   /* already in the set */
        i = (i + 1) & (unsigned)(g_light_cap - 1);
    }
    g_light_set[i] = k;
    g_light_n++;
}

int chunks_light_pending(void) { return g_light_n; }

void chunks_light_tick(void) {
    thread_guard_client_only("chunks_light_tick");
    if (!g_light_n) return;
    int pending, uploads, free_builders, threads;
    chunks_dispatch_info(&pending, &uploads, &free_builders, &threads);
    /* !renderDispatcher.hasNoFreeRenderBuilders() && chunksToUpdate.isEmpty() (single-threaded, the client thread
     * itself is the builder) */
    if ((threads > 0 && free_builders <= 0) || pending > 0) return;
    for (int i = 0; i < g_light_cap; i++) {
        int64_t k = g_light_set[i];
        if (k == INT64_MIN) continue;
        g_light_set[i] = INT64_MIN;
        int x = (int)(k >> 38), y = (int)((int64_t)((uint64_t)k << 26) >> 52), z = (int)((int64_t)((uint64_t)k << 38) >> 38);
        chunks_mark_dirty(x, y, z, x, y, z);
    }
    g_light_n = 0;
}

static void light_set_clear(void) {
    free(g_light_set);
    g_light_set = NULL;
    g_light_cap = g_light_n = 0;
}

void chunks_set_lightmap(const uint8_t *rgb256) {
    vbo_init();
    if (memcmp(g_lm_exact, rgb256, sizeof g_lm_exact)) { memcpy(g_lm_exact, rgb256, sizeof g_lm_exact); g_lm_tex_dirty = 1; }
    if (g_mt) {
        /* the texture is exact and costs nothing to change; blocks drawn immediately (render_block.c) read
         * g_lightmap and get the same colours as the terrain */
        memcpy(g_lightmap, rgb256, sizeof g_lightmap);
        return;
    }
    if (!memcmp(g_lightmap, rgb256, sizeof g_lightmap)) return;
    /* A new lightmap recolours every visible section's vertices on the CPU (vanilla just re-uploads a texture), and
     * the sky light drifts by a fraction of a level most ticks. Ignore changes below one step against the lightmap
     * currently applied, so dawn and dusk do not rebuild colours every frame; the error stays under 3/255. */
    int max_delta = 0;
    for (size_t i = 0; i < sizeof g_lightmap; i++) {
        int d = (int)g_lightmap[i] - (int)rgb256[i];
        if (d < 0) d = -d;
        if (d > max_delta) max_delta = d;
    }
    if (max_delta < 3) return;
    memcpy(g_lightmap, rgb256, sizeof g_lightmap);
    g_lm_rev++;
}

/* ======================================================================== translucency sort */

/* BufferBuilder.sortVertexData: quads sorted by squared distance of their centre from the camera, farthest first
 * (stable, like Arrays.sort on Integer[]). cam is relative to the section origin. */
/* key and index travel together so the comparator needs no global: sort_quads runs on the batcher threads */
typedef struct { float key; int idx; } QuadSort;
static int cmp_quad_desc(const void *a, const void *b) {
    const QuadSort *qa = a, *qb = b;
    if (qb->key < qa->key) return -1;
    if (qb->key > qa->key) return 1;
    return qa->idx - qb->idx;   /* stable */
}

/* [simperf] scratch for sort_quads and group_mesh, kept per thread (they run on the batcher threads, and sort_quads
 * on the game thread too) instead of four to six mallocs per layer of every section built: grows, never shrinks */
static __thread void *t_rc_scratch[4];
static __thread size_t t_rc_scratch_cap[4];
static void *rc_scratch(int k, size_t n) {
    if (n > t_rc_scratch_cap[k]) {
        free(t_rc_scratch[k]);
        t_rc_scratch_cap[k] = n + n / 2;
        t_rc_scratch[k] = xmalloc(t_rc_scratch_cap[k]);
    }
    return t_rc_scratch[k];
}

static void sort_quads(RMesh *m, float cx, float cy, float cz) {
    int n = m->count / 4;
    if (n < 2) return;
    QuadSort *q = rc_scratch(0, sizeof(QuadSort) * (size_t)n);
    for (int i = 0; i < n; i++) {
        const Vertex *v = &m->v[i * 4];
        float x = (v[0].x + v[1].x + v[2].x + v[3].x) * 0.25f - cx;
        float y = (v[0].y + v[1].y + v[2].y + v[3].y) * 0.25f - cy;
        float z = (v[0].z + v[1].z + v[2].z + v[3].z) * 0.25f - cz;
        q[i].key = x * x + y * y + z * z;
        q[i].idx = i;
    }
    qsort(q, (size_t)n, sizeof(QuadSort), cmp_quad_desc);
    /* the quads in sorted order, back into the mesh's own arrays from a copy of them */
    Vertex *sv = rc_scratch(1, sizeof(Vertex) * (size_t)n * 4);
    RVAttr *sa = rc_scratch(2, sizeof(RVAttr) * (size_t)n * 4);
    memcpy(sv, m->v, sizeof(Vertex) * (size_t)n * 4);
    memcpy(sa, m->a, sizeof(RVAttr) * (size_t)n * 4);
    for (int i = 0; i < n; i++) {
        memcpy(&m->v[i * 4], &sv[q[i].idx * 4], sizeof(Vertex) * 4);
        memcpy(&m->a[i * 4], &sa[q[i].idx * 4], sizeof(RVAttr) * 4);
    }
}

/* ======================================================================== building */

static void mesh_shrink(RMesh *m) {
    if (m->count == 0) { rmesh_free(m); return; }
    if (m->cap > m->count + m->count / 2 + 64) {
        m->v = xrealloc(m->v, sizeof(Vertex) * (size_t)m->count);
        m->a = xrealloc(m->a, sizeof(RVAttr) * (size_t)m->count);
        m->cap = m->count;
    }
}

/* VisGraph.computeVisibility: flood fill the non-opaque cells of a section and record which faces each connected
 * region touches. Fewer than 256 opaque blocks means everything is visible (like vanilla). */
static uint64_t compute_visibility(const ChunkSection *cs) {
    const uint64_t ALL = (1ULL << 36) - 1;
    if (!cs || cs->block_ref_count < 256) return ALL;
    uint8_t opaque[4096];       /* automatic, not shared scratch: this runs on the batcher threads */
    int opaque_count = 0;
    for (int i = 0; i < 4096; i++) {
        uint16_t raw = cs->blocks[i];
        int o = 0;
        if (raw >> 4) {
            BState st = block_state_from_legacy(raw >> 4, raw & 15);
            o = blk_opaque(st);
        }
        opaque[i] = (uint8_t)o;
        opaque_count += o;
    }
    if (opaque_count < 256) return ALL;
    uint8_t seen[4096];
    uint16_t queue[4096];
    memset(seen, 0, sizeof seen);
    uint64_t vis = 0;
    for (int start = 0; start < 4096; start++) {
        int sx = start & 15, sz = start >> 4 & 15, sy = start >> 8 & 15;
        int edge = sx == 0 || sx == 15 || sy == 0 || sy == 15 || sz == 0 || sz == 15;
        if (!edge || opaque[start] || seen[start]) continue;
        int head = 0, tail = 0, faces = 0;
        queue[tail++] = (uint16_t)start;
        seen[start] = 1;
        while (head < tail) {
            int c = queue[head++];
            int x = c & 15, z = c >> 4 & 15, y = c >> 8 & 15;
            if (y == 0) faces |= 1 << FACE_DOWN;
            if (y == 15) faces |= 1 << FACE_UP;
            if (z == 0) faces |= 1 << FACE_NORTH;
            if (z == 15) faces |= 1 << FACE_SOUTH;
            if (x == 0) faces |= 1 << FACE_WEST;
            if (x == 15) faces |= 1 << FACE_EAST;
            for (int f = 0; f < 6; f++) {
                int nx = x + FACE_DX[f], ny = y + FACE_DY[f], nz = z + FACE_DZ[f];
                if (nx < 0 || ny < 0 || nz < 0 || nx > 15 || ny > 15 || nz > 15) continue;
                int n = (ny << 8) | (nz << 4) | nx;
                if (seen[n] || opaque[n]) continue;
                seen[n] = 1;
                queue[tail++] = (uint16_t)n;
            }
        }
        for (int a = 0; a < 6; a++)
            if (faces >> a & 1)
                for (int b = 0; b < 6; b++)
                    if (faces >> b & 1) vis |= 1ULL << (a * 6 + b);
    }
    return vis;
}

/* Facing of an axis-aligned quad from its winding (front faces are counter-clockwise), or 6 when the quad is not
 * flat on an axis (cross models, stairs' slanted faces, fluids). plane receives the face coordinate. */
static int quad_facing(const Vertex *q, float *plane) {
    float ax = q[1].x - q[0].x, ay = q[1].y - q[0].y, az = q[1].z - q[0].z;
    float bx = q[2].x - q[0].x, by = q[2].y - q[0].y, bz = q[2].z - q[0].z;
    float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    const float eps = 1e-6f;
    if (fabsf(ny) < eps && fabsf(nz) < eps && fabsf(nx) > eps &&
        q[0].x == q[1].x && q[0].x == q[2].x && q[0].x == q[3].x) { *plane = q[0].x; return nx > 0 ? FACE_EAST : FACE_WEST; }
    if (fabsf(nx) < eps && fabsf(nz) < eps && fabsf(ny) > eps &&
        q[0].y == q[1].y && q[0].y == q[2].y && q[0].y == q[3].y) { *plane = q[0].y; return ny > 0 ? FACE_UP : FACE_DOWN; }
    if (fabsf(nx) < eps && fabsf(ny) < eps && fabsf(nz) > eps &&
        q[0].z == q[1].z && q[0].z == q[2].z && q[0].z == q[3].z) { *plane = q[0].z; return nz > 0 ? FACE_SOUTH : FACE_NORTH; }
    return 6;
}

/* Reorders the mesh so each facing's quads are contiguous and records the groups. */
static void group_mesh(RMesh *m, FaceGroup *groups, int enabled) {
    memset(groups, 0, sizeof(FaceGroup) * 7);
    int nq = m->count / 4;
    if (!enabled || nq == 0) {
        groups[6].start = 0;
        groups[6].count = m->count;
        return;
    }
    /* the thread's own scratch (rc_scratch), not a shared buffer: this runs on the batcher threads */
    uint8_t *face = rc_scratch(3, (size_t)nq);
    float *plane = rc_scratch(0, sizeof(float) * (size_t)nq);
    int counts[7] = {0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < nq; i++) {
        face[i] = (uint8_t)quad_facing(&m->v[i * 4], &plane[i]);
        counts[face[i]]++;
    }
    int at = 0;
    for (int g = 0; g < 7; g++) {
        groups[g].start = at * 4;
        groups[g].count = counts[g] * 4;
        groups[g].plane_min = 1e30f;
        groups[g].plane_max = -1e30f;
        at += counts[g];
    }
    Vertex *nv = xmalloc(sizeof(Vertex) * (size_t)m->count);
    RVAttr *na = xmalloc(sizeof(RVAttr) * (size_t)m->count);
    int at_g[7];
    for (int g = 0; g < 7; g++) at_g[g] = groups[g].start;
    for (int i = 0; i < nq; i++) {
        int g = face[i];
        memcpy(nv + at_g[g], m->v + i * 4, sizeof(Vertex) * 4);
        memcpy(na + at_g[g], m->a + i * 4, sizeof(RVAttr) * 4);
        at_g[g] += 4;
        if (g < 6) {
            if (plane[i] < groups[g].plane_min) groups[g].plane_min = plane[i];
            if (plane[i] > groups[g].plane_max) groups[g].plane_max = plane[i];
        }
    }
    free(m->v);
    free(m->a);
    m->v = nv;
    m->a = na;
    m->cap = m->count;      /* the regrouped arrays are exactly count long (and keep the mesh no bigger than that) */
}

/* RenderChunk.rebuildChunk for one section. Returns total quads. */
static int build_section(World *w, Section *sec, Chunk *ch, int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    for (int l = 0; l < LAYER_COUNT; l++) { sec->layer[l].count = 0; sec->lm_rev[l] = 0; sec->vbo_ok[l] = 0; }
    ChunkSection *cs = ch ? ch->sections[sy] : NULL;
    int ox = cx * 16, oy = sy * 16, oz = cz * 16;
    int smooth = g_set.smooth_lighting > 0;
    if (cs && cs->block_ref_count > 0) {
        /* the section and the two blocks around it, read once (world.h, WorldSectionCache); one per thread */
        static __thread WorldSectionCache *tls_cache;
        if (!tls_cache) tls_cache = xmalloc(sizeof *tls_cache);
        world_section_cache_begin(w, tls_cache, ox - 2, oy - 2, oz - 2);
        BState hidden_memo = (BState)-1;
        int hidden_ok = 0;
        for (int lz = 0; lz < 16; lz++)          /* BlockPos.getAllInBoxMutable order: x fastest, then y, then z */
            for (int ly = 0; ly < 16; ly++)
                for (int lx = 0; lx < 16; lx++) {
                    uint16_t raw = cs->blocks[(ly << 8) | (lz << 4) | lx];
                    if ((raw >> 4) == 0) continue;
                    BState s = block_state_from_legacy(raw >> 4, raw & 15);
                    const Block *b = bs_block(s);
                    /* BlockRendererDispatcher.renderBlock: getRenderType() is asked of the state being rendered */
                    if (b->cls->render_type(b, s) == RENDER_INVISIBLE) continue;
                    /* a plain model buried in opaque cubes draws nothing (blockrender_block_hidden) */
                    const uint8_t *op = &tls_cache->opaque[((ly + 2) * WORLD_SCACHE_N + lz + 2) * WORLD_SCACHE_N + lx + 2];
                    if (op[-1] & op[1] & op[-WORLD_SCACHE_N] & op[WORLD_SCACHE_N] &
                        op[-WORLD_SCACHE_N * WORLD_SCACHE_N] & op[WORLD_SCACHE_N * WORLD_SCACHE_N] &&
                        blockrender_block_hidden(w, s, ox + lx, oy + ly, oz + lz, &hidden_memo, &hidden_ok))
                        continue;
                    blockrender_block(w, s, ox + lx, oy + ly, oz + lz, &sec->layer[block_layer(b)],
                                      (float)ox, (float)oy, (float)oz, smooth);
                }
        world_section_cache_end();
    }
    int quads = 0;
    for (int l = 0; l < LAYER_COUNT; l++) {
        RMesh *m = &sec->layer[l];
        m->count -= m->count % 4;
        if (l == LAYER_TRANSLUCENT && m->count)
            sort_quads(m, (float)(cam_x - ox), (float)(cam_y - oy), (float)(cam_z - oz));
        mesh_shrink(m);
        /* the translucent layer is re-sorted by distance as the camera moves, so it stays one group */
        static int facegroups = -1;   /* getenv here would run for every section and layer of every rebuild */
        if (facegroups < 0) facegroups = getenv("SC_NO_FACEGROUPS") == NULL;
        group_mesh(m, sec->group[l], l != LAYER_TRANSLUCENT && facegroups);
        quads += m->count / 4;
    }
    sec->vis = compute_visibility(cs);
    sec->built = 1;
    sec->dirty = 0;
    /* Chunk.dirty_sections is the game thread's: it is cleared where the build is started, not here, so a change
     * that lands while a batcher thread is working still queues another pass. */
    return quads;
}

/* ---- the batcher's threads ---- */

static int cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

#ifdef _WIN32
static DWORD WINAPI batcher_main(LPVOID arg)
#else
static void *batcher_main(void *arg)
#endif
{
    (void)arg;
    for (;;) {
        mutex_lock(&g_q_lock);
        while (!g_todo_head && !g_pool_quit) cond_wait(&g_q_cond, &g_q_lock);
        if (g_pool_quit) { mutex_unlock(&g_q_lock); break; }
        BuildJob *j = g_todo_head;
        g_todo_head = j->next;
        if (!g_todo_head) g_todo_tail = NULL;
        g_todo_count--;
        g_running++;
        mutex_unlock(&g_q_lock);

        j->next = NULL;
        /* Everything below reads the world through this ChunkCache and never touches the chunk hash. */
        WorldChunkView view;
        view.cx0 = j->cx - 1;
        view.cz0 = j->cz - 1;
        memcpy(view.c, j->refs, sizeof view.c);
        world_chunk_view_begin(&view);
        uint64_t mt0 = g_meshlog > 0 ? thread_cpu_ticks() : 0;
        j->quads = build_section(g_w, &j->out, j->refs[4], j->cx, j->sy, j->cz, j->cam_x, j->cam_y, j->cam_z);
        uint64_t mt1 = g_meshlog > 0 ? thread_cpu_ticks() : 0;
        world_chunk_view_end();

        mutex_lock(&g_q_lock);
        if (g_meshlog > 0) meshlog_add(mt1 - mt0, j->quads);
        if (g_done_tail) g_done_tail->next = j; else g_done_head = j;
        g_done_tail = j;
        g_running--;
        cond_broadcast(&g_q_cond);
        mutex_unlock(&g_q_lock);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static void pool_start(void) {
    if (g_pool_ready) return;
    if (g_meshlog < 0) g_meshlog = getenv("SC_MESHLOG") != NULL;   /* read here, before any worker exists */
    mutex_init(&g_q_lock);
    cond_init(&g_q_cond);
    g_pool_ready = 1;
    /* Vanilla takes clamp(availableProcessors, 1, maxMemory-derived cap) batcher threads, typically one per core.
     * One fewer than the cores here, capped, so the game thread and the chunk writer keep a core of their own. */
    int n = cpu_count() - 1;
    if (n < 1) n = 1;
    n = ultra_builder_threads(n);   /* UltraFPS "Chunk Builders" */
    if (n > MAX_WORKERS) n = MAX_WORKERS;
    for (int i = 0; i < n; i++) {
#ifdef _WIN32
        HANDLE h = CreateThread(NULL, 0, batcher_main, NULL, 0, NULL);
        if (!h) break;
        /* Below the game thread, so a busy batcher cannot take its core for a scheduler quantum (15+ ms on Windows)
         * in the middle of a frame; the builds still get every cycle the game thread leaves idle. */
        g_low_priority = !getenv("SC_BATCHER_NORMAL_PRIORITY");
        if (g_low_priority) SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
        g_worker_handles[g_workers] = h;
#else
        pthread_t t;
        if (pthread_create(&t, NULL, batcher_main, NULL) != 0) break;
        pthread_detach(t);
#endif
        g_workers++;
    }
    log_info("chunks: %d chunk batcher thread(s)", g_workers);
}

/* Takes back the builds no batcher thread has started yet: their sections are left as they were, marked for a
 * rebuild, and their columns unpinned. For the two callers that are about to throw the results away (a resource
 * reload rebuilds every section, a renderer shutdown frees them all), waiting for a queue of builds - which the
 * batcher threads, below the game thread's priority, may take seconds to get through on a busy machine - buys
 * nothing. Game thread only. */
static void pool_cancel_queued(void) {
    if (!g_pool_ready) return;
    mutex_lock(&g_q_lock);
    BuildJob *j = g_todo_head;
    g_todo_head = g_todo_tail = NULL;
    g_todo_count = 0;
    mutex_unlock(&g_q_lock);
    while (j) {
        BuildJob *n = j->next;
        Column *col = col_find(j->cx, j->cz);
        if (col) {
            Section *s = &col->sec[j->sy];
            s->queued = 0;
            s->dirty = 1;                   /* the build job_new promised it never happened */
            col_mark(col, j->sy);
            col->in_flight--;
        }
        for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
        free(j);
        j = n;
    }
}

/* Waits for everything queued and running to finish and hands the results back, so nothing is left holding a chunk
 * or a column. The caller drains g_done_head afterwards. */
static void pool_drain(void) {
    if (!g_pool_ready) return;
    mutex_lock(&g_q_lock);
    int busy = g_todo_head || g_running;
    mutex_unlock(&g_q_lock);
    if (!busy) return;
#ifdef _WIN32
    /* The game thread is about to wait for threads that run below its priority. On a machine whose cores are busy
     * with something else at normal priority they get no time at all until Windows' starvation boost, every few
     * seconds, lets them finish - so a reload or a world's unload waited seconds for one build. For the wait they
     * run at the game thread's priority. */
    if (g_low_priority)
        for (int i = 0; i < g_workers; i++) SetThreadPriority(g_worker_handles[i], THREAD_PRIORITY_NORMAL);
#endif
    mutex_lock(&g_q_lock);
    while (g_todo_head || g_running) cond_wait(&g_q_cond, &g_q_lock);
    mutex_unlock(&g_q_lock);
#ifdef _WIN32
    if (g_low_priority)
        for (int i = 0; i < g_workers; i++) SetThreadPriority(g_worker_handles[i], THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

static Section g_debug_sec;

int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]) {
    World *saved = g_w;
    g_w = w;
    Chunk *ch = world_get_chunk_if_loaded(w, cx, cz);
    int total = build_section(w, &g_debug_sec, ch, cx, sy, cz, cx * 16 + 8.0, sy * 16 + 8.0, cz * 16 + 8.0);
    for (int l = 0; l < LAYER_COUNT; l++) if (layer_quad_counts) layer_quad_counts[l] = g_debug_sec.layer[l].count / 4;
    g_w = saved;
    return total;
}

int chunks_debug_vertex(int layer, int index, float out[10]) {
    if (layer < 0 || layer >= LAYER_COUNT) return 0;
    const RMesh *m = &g_debug_sec.layer[layer];
    if (index < 0 || index >= m->count) return 0;
    const Vertex *v = &m->v[index];
    const RVAttr *a = &m->a[index];
    out[0] = v->x; out[1] = v->y; out[2] = v->z; out[3] = v->u; out[4] = v->v;
    out[5] = a->r; out[6] = a->g; out[7] = a->b; out[8] = a->sky; out[9] = a->blk;
    return 1;
}

/* Face group of the last debug build: start/count are vertex indices, plane the face coordinate range. */
int chunks_debug_group(int layer, int face, int *start, int *count, float *plane_min, float *plane_max) {
    if (layer < 0 || layer >= LAYER_COUNT || face < 0 || face > 6) return 0;
    const FaceGroup *g = &g_debug_sec.group[layer][face];
    *start = g->start;
    *count = g->count;
    *plane_min = g->plane_min;
    *plane_max = g->plane_max;
    return 1;
}

typedef struct Cand { int cx, sy, cz; double d2; } Cand;
static int cmp_cand(const void *a, const void *b) {
    double da = ((const Cand *)a)->d2, db = ((const Cand *)b)->d2;
    return da < db ? -1 : da > db ? 1 : 0;
}

/* ChunkRenderWorker.processTask: a section more than 24 blocks from the player (its centre against
 * new BlockPos(mc.player), squared distance over 576) is only compiled once the four chunks beside its column are
 * there (isChunkExisting: not the empty chunk); nearer ones are compiled whatever is loaded around them, an unloaded
 * neighbour reading as air through the ChunkCache. g_player_block is the player's block, set by chunks_update. */
static int g_player_block[3];

static int section_neighbours_ok(World *w, int cx, int sy, int cz) {
    double dx = (double)(cx * 16 + 8 - g_player_block[0]), dy = (double)(sy * 16 + 8 - g_player_block[1]),
           dz = (double)(cz * 16 + 8 - g_player_block[2]);
    if (dx * dx + dy * dy + dz * dz <= 576.0) return 1;
    return world_get_chunk_if_loaded(w, cx - 1, cz) && world_get_chunk_if_loaded(w, cx, cz - 1) &&
           world_get_chunk_if_loaded(w, cx + 1, cz) && world_get_chunk_if_loaded(w, cx, cz + 1);
}

/* SC_EDITLAG: the latency of a block edit, measured where the player sees it - the frame that swaps in the rebuilt
 * mesh of the section the edit landed in. A break or a place is not "done" when the block changes; it is done when
 * the picture changes, and between the two sit the batcher queue and the once-a-frame collect step, so this is the
 * only place the number can be read off. */
static int g_edit_on = -1;
static double g_edit_t0;
static int g_edit_cx, g_edit_sy, g_edit_cz, g_edit_pending;

void chunks_note_edit(int x, int y, int z) {
    if (g_edit_on < 0) g_edit_on = getenv("SC_EDITLAG") != NULL;
    if (!g_edit_on || y < 0 || y >= 256) return;
    g_edit_t0 = render_now_seconds();
    g_edit_cx = x >> 4; g_edit_sy = y >> 4; g_edit_cz = z >> 4;
    g_edit_pending = 1;
}

static void edit_built(int cx, int sy, int cz) {
    if (!g_edit_pending || cx != g_edit_cx || sy != g_edit_sy || cz != g_edit_cz) return;
    g_edit_pending = 0;
    log_info("editlag: section %d,%d,%d rebuilt %.2f ms after the block changed", cx, sy, cz,
             (render_now_seconds() - g_edit_t0) * 1e3);
}

/* swaps one finished build into its section and uploads it (ChunkRenderDispatcher.uploadChunk) */
static void collect_one(BuildJob *j) {
    Column *col = col_find(j->cx, j->cz);
    if (col) {
        Section *s = &col->sec[j->sy];
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&s->layer[l]);
        int off[LAYER_COUNT], cnt[LAYER_COUNT];   /* the arena places are kept, and reused when the size fits */
        memcpy(off, s->arena_off, sizeof off);
        memcpy(cnt, s->arena_cnt, sizeof cnt);
        int frame = s->frame, walked = s->walked, walk_idx = s->walk_idx;
        uint8_t dirty = s->dirty;           /* a block changed while the batcher was working on this section */
        *s = j->out;                        /* meshes, face groups, vis, built = 1, dirty = 0 */
        memcpy(s->arena_off, off, sizeof off);
        memcpy(s->arena_cnt, cnt, sizeof cnt);
        s->frame = frame;
        s->walked = walked;
        s->walk_idx = walk_idx;
        s->dirty = dirty;
        s->queued = 0;
        col_mark(col, j->sy);
        col->in_flight--;
        /* ChunkRenderDispatcher.uploadChunk: the upload is part of this time-limited step, not of drawing */
        for (int l = 0; l < LAYER_COUNT; l++) {
            if (!g_mt && s->layer[l].count) { recolour(&s->layer[l]); s->lm_rev[l] = g_lm_rev; }
            section_upload(col, j->sy, l);
            mesh_drop_cpu(s, l);
        }
        g_walk_dirty = 1;                   /* RenderGlobal: displayListEntitiesDirty |= runChunkUploads */
        if (g_edit_pending) edit_built(j->cx, j->sy, j->cz);
    } else {
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&j->out.layer[l]);
    }
    for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
    free(j);
}

/* RenderGlobal.updateChunks' first half, ChunkRenderDispatcher.runChunkUploads: take the meshes the batcher threads
 * finished and swap them into their sections. Returns how many were taken. */
static int collect_built(double budget_seconds, double t0) {
    int taken = 0;
    for (;;) {
        mutex_lock(&g_q_lock);
        BuildJob *j = g_done_head;
        if (j) {
            g_done_head = j->next;
            if (!g_done_head) g_done_tail = NULL;
        }
        mutex_unlock(&g_q_lock);
        if (!j) break;
        collect_one(j);
        taken++;
        /* UltraFPS "Chunk Updates": a fixed count a frame instead of vanilla's time budget */
        if (ultra_chunk_uploads() > 0) { if (taken >= ultra_chunk_uploads()) break; }
        else if (render_now_seconds() - t0 > budget_seconds) break;
    }
    return taken;
}

/* a build job for a section, its 3x3 columns pinned and the section marked as in flight (the caller queues it or
 * runs it) */
static BuildJob *job_new(Chunk *ch, Column *col, int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    if (g_chunks_section_build_hook) g_chunks_section_build_hook(g_w, cx, sy, cz);   /* before anything reads its tints */
    BuildJob *j = xcalloc(1, sizeof *j);
    j->cx = cx; j->sy = sy; j->cz = cz;
    /* the build's translucency sort is RenderChunk.rebuildChunk(f, f2, f3), whose f2 is posY + getEyeHeight();
     * the eye height is folded in here rather than read on the batcher thread, which the game thread owns */
    j->cam_x = cam_x; j->cam_y = cam_y + g_eye_height; j->cam_z = cam_z;
    /* ChunkCache over the 3x3 columns the build can read (BlockModelRenderer looks one block outside the
     * section for ambient occlusion and light), pinned so an unload cannot free them under the worker */
    for (int dz = -1, k = 0; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++, k++) {
            j->refs[k] = world_get_chunk_if_loaded(g_w, cx + dx, cz + dz);
            world_ensure_biomes(g_w, j->refs[k]);   /* the generator is the game thread's alone */
            world_chunk_render_ref(j->refs[k], 1);
        }
    Section *s = &col->sec[sy];
    s->queued = 1;
    s->dirty = 0;
    col_mark(col, sy);
    ch->dirty_sections[sy] = 0;    /* the build starts from the world as it is now */
    col->in_flight++;
    return j;
}

/* RenderGlobal.setupTerrain's "rebuildNear": every section of renderInfos that needs an update and whose centre is
 * within sqrt(768) blocks of the eye is compiled at once on this thread (ChunkRenderDispatcher.updateChunkNow) and
 * is on screen this frame - a block the player breaks or places is never drawn a frame late. The rest go to the
 * batcher threads as before. */
static int rebuild_near(double cam_x, double cam_y, double cam_z) {
    if (getenv("SC_NO_BUILD_NOW")) return 0;
    double ex = (double)floor_i(cam_x), ey = (double)floor_i(cam_y + g_eye_height), ez = (double)floor_i(cam_z);
    int built = 0;
    for (int i = 0; i < g_walk_n; i++) {
        int cx = g_walk[i].cx, sy = g_walk[i].sy, cz = g_walk[i].cz;
        double dx = cx * 16 + 8 - ex, dy = sy * 16 + 8 - ey, dz = cz * 16 + 8 - ez;
        if (dx * dx + dy * dy + dz * dz >= 768.0) continue;
        Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
        if (!ch) continue;
        Column *col = col_get(cx, cz);
        Section *sec = &col->sec[sy];
        if (sec->queued) continue;    /* a build already in flight: its result comes back through runChunkUploads */
        if (sec->built && !sec->dirty && !ch->dirty_sections[sy]) continue;
        if (!section_neighbours_ok(g_w, cx, sy, cz)) continue;
        BuildJob *j = job_new(ch, col, cx, sy, cz, cam_x, cam_y, cam_z);
        WorldChunkView view;
        view.cx0 = cx - 1;
        view.cz0 = cz - 1;
        memcpy(view.c, j->refs, sizeof view.c);
        world_chunk_view_begin(&view);
        j->quads = build_section(g_w, &j->out, j->refs[4], cx, sy, cz, j->cam_x, j->cam_y, j->cam_z);
        world_chunk_view_end();
        collect_one(j);
        built++;
    }
    return built;
}

void chunks_frontier(int *no_column, int *unbuilt, int *in_flight, int *queue_depth) {
    int nocol = 0, unb = 0, infl = 0;
    if (g_w) {
        int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
        int ccx = g_frontier_ccx, ccz = g_frontier_ccz;
        for (int dz = -r; dz <= r; dz++)
            for (int dx = -r; dx <= r; dx++) {
                if (!world_get_chunk_if_loaded(g_w, ccx + dx, ccz + dz)) continue;
                Column *c = col_find(ccx + dx, ccz + dz);
                if (!c) { nocol++; continue; }
                infl += c->in_flight;
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++) if (!c->sec[sy].built) unb++;
            }
    }
    mutex_lock(&g_q_lock);
    int depth = g_todo_count;
    mutex_unlock(&g_q_lock);
    if (no_column) *no_column = nocol;
    if (unbuilt) *unbuilt = unb;
    if (in_flight) *in_flight = infl;
    if (queue_depth) *queue_depth = depth;
}

void chunks_update(double cam_x, double cam_y, double cam_z, double budget_seconds) {
    if (!g_w) return;
    pool_start();
    vbo_init();
    g_uploads_frame = 0;
    g_timing.repacks = g_timing.repacks_cpu = 0;
    double t0 = render_now_seconds();
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    g_frontier_ccx = ccx; g_frontier_ccz = ccz;

    g_player_block[0] = floor_i(cam_x); g_player_block[1] = floor_i(cam_y); g_player_block[2] = floor_i(cam_z);
    int taken = collect_built(budget_seconds, t0);
    taken += rebuild_near(cam_x, cam_y, cam_z);
    double tu1 = render_now_seconds();

    /* Chunks that were unloaded cannot be freed while a batcher thread might be walking the chunk hash, so they
     * wait for a moment when nothing is queued and nothing is running. That happens on its own within a frame or
     * two; if a long run of travel keeps the queue busy, stop and wait for it rather than let the list grow. */
    mutex_lock(&g_q_lock);
    int idle = !g_todo_head && !g_running;
    mutex_unlock(&g_q_lock);
    if (!idle && world_pending_free_count() > 256) { pool_drain(); idle = 1; }
    if (idle) world_free_unreferenced_chunks();
    double tu1b = render_now_seconds();

    /* drop meshes out of range; a column with a build in flight keeps its mesh until the result comes back */
    double drop_ms = 0.0;
    int dropped = 0;
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column **pp = &g_cols[i];
        while (*pp) {
            Column *c = *pp;
            if (!c->in_flight &&
                (abs(c->cx - ccx) > r + 1 || abs(c->cz - ccz) > r + 1 || !world_get_chunk_if_loaded(g_w, c->cx, c->cz))) {
                *pp = c->next;
                double td = render_now_seconds();
                col_free(c);
                drop_ms += render_now_seconds() - td;
                dropped++;
                g_walk_dirty = 1;               /* the last walk may point into this column */
                continue;
            }
            pp = &c->next;
        }
    }
    /* The "C:" denominator is ViewFrustum.renderChunks.length - every slot the view frustum's array holds, which
     * is fixed by the render distance alone ((2r+1)^2 columns of 16 sections) and does not move as terrain loads.
     * Vanilla's own F3 line reads "C: 17/67600" at render distance 32, and 65*65*16 is 67600. */
    g_stats.sections_total = (2 * r + 1) * (2 * r + 1) * CHUNK_SECTIONS;
    double tu2 = render_now_seconds();

    static Cand *cands;
    static int cand_cap;
    int nc = 0, nc_walk = 0;   /* candidates in all, and the ones the visibility walk asked for */
    /* nothing can be queued while the batcher's queue is full: the scan for sections to rebuild is skipped.
     * Vanilla's ChunkRenderDispatcher holds an ArrayBlockingQueue of 100; a few per worker is kept here because the
     * list is sorted once a frame and the camera keeps moving, so a deep queue spends its time on sections the
     * player has already left. */
    int queue_max = g_workers * 4 + 4;
    mutex_lock(&g_q_lock);
    int queue_full = g_todo_count >= queue_max;
    mutex_unlock(&g_q_lock);
    if (!queue_full && rebuild_walk_only()) {
        /* setupTerrain's own second loop: "for (ContainerLocalRenderInformation info : this.renderInfos) if
         * (renderchunk.needsUpdate()) this.chunksToUpdate.add(renderchunk)". Vanilla never builds a section the
         * visibility walk did not reach, and the walk reaches exactly one ring past what has been built, so the
         * frontier advances a ring at a time and nothing behind a wall or outside the frustum is ever meshed.
         * Taking every section in range instead - which is what this did - is 67600 section builds at render
         * distance 32 where vanilla does some 2700, and they are not free work done early: they are ahead of the
         * frontier in the same queue, so the view finishes later for having done them.
         *
         * The walk's Section pointers are not used here. The column drop pass above can have freed a column since
         * the walk ran, so the column is looked up again by coordinate and a walk entry whose column has gone is
         * simply skipped; the next walk will not produce it. */
        for (int i = 0; i < g_walk_n; i++) {
            int cx = g_walk[i].cx, sy = g_walk[i].sy, cz = g_walk[i].cz;
            Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
            if (!ch) continue;
            Column *col = col_find(cx, cz);
            if (!col) continue;
            Section *sec = &col->sec[sy];
            if (sec->queued) continue;
            if (sec->built && !sec->dirty && !ch->dirty_sections[sy]) continue;
            if (!section_neighbours_ok(g_w, cx, sy, cz)) continue;
            if (nc == cand_cap) { cand_cap = cand_cap ? cand_cap * 2 : 1024; cands = xrealloc(cands, sizeof(Cand) * (size_t)cand_cap); }
            double ex = cx * 16 + 8.0 - cam_x, ey = sy * 16 + 8.0 - cam_y, ez = cz * 16 + 8.0 - cam_z;
            cands[nc].cx = cx; cands[nc].sy = sy; cands[nc].cz = cz; cands[nc].d2 = ex * ex + ey * ey + ez * ez;
            nc++;
        }
        nc_walk = nc;
    }
    /* The in-range scan: every candidate in the render distance rather than only the ones the walk reached. It is
     * what SC_REBUILD_ALL=1 restores, and what SC_MESH_FILL=1 adds behind the frontier once the walk has asked for
     * nothing. Neither is the default: the first is what made a finished view take four times as long, and the
     * second costs a quarter of the settled frame rate for as long as it runs (see the manual's performance chapter). */
    if (!queue_full && (!rebuild_walk_only() || (nc == 0 && mesh_fill_on()))) {
    for (int dz = queue_full ? r + 1 : -r; dz <= r; dz++)
        for (int dx = -r; dx <= r; dx++) {
            int cx = ccx + dx, cz = ccz + dz;
            Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
            if (!ch) continue;
            Column *col = col_find(cx, cz);
            if (col && col_mask_on()) {
                uint16_t chd = 0;
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++)
                    if (ch->dirty_sections[sy]) chd = (uint16_t)(chd | 1u << sy);
                /* Every section here would hit one of the two `continue`s below: nothing to take, and no reason
                 * to read sixteen Sections to find that out. */
                if (!col->todo && !(chd & (uint16_t)~col->qmask)) continue;
            }
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                Section *s = col ? &col->sec[sy] : NULL;
                if (s && s->queued) continue;
                if (s && s->built && !s->dirty && !ch->dirty_sections[sy]) continue;
                if (!section_neighbours_ok(g_w, cx, sy, cz)) continue;
                if (nc == cand_cap) { cand_cap = cand_cap ? cand_cap * 2 : 1024; cands = xrealloc(cands, sizeof(Cand) * (size_t)cand_cap); }
                double ex = cx * 16 + 8.0 - cam_x, ey = sy * 16 + 8.0 - cam_y, ez = cz * 16 + 8.0 - cam_z;
                cands[nc].cx = cx; cands[nc].sy = sy; cands[nc].cz = cz; cands[nc].d2 = ex * ex + ey * ey + ez * ez;
                nc++;
            }
        }
    }
    if (!rebuild_walk_only()) nc_walk = nc;
    if (nc > 1) qsort(cands, (size_t)nc, sizeof(Cand), cmp_cand);
    double tu3 = render_now_seconds();

    /* Queue the nearest candidates for the batcher. The queue is kept shallow - a few jobs per thread - because it
     * is sorted once here and the camera keeps moving: a deep queue would spend its time building sections the
     * player has already walked away from. Anything not queued this frame is picked up on a later one. */
    int queued = 0;
    for (int i = 0; i < nc; i++) {
        mutex_lock(&g_q_lock);
        int depth = g_todo_count;
        mutex_unlock(&g_q_lock);
        if (depth >= queue_max) break;

        Chunk *ch = world_get_chunk_if_loaded(g_w, cands[i].cx, cands[i].cz);
        if (!ch) continue;
        Column *col = col_get(cands[i].cx, cands[i].cz);
        Section *s = &col->sec[cands[i].sy];
        if (s->queued) continue;

        BuildJob *j = job_new(ch, col, cands[i].cx, cands[i].sy, cands[i].cz, cam_x, cam_y, cam_z);

        mutex_lock(&g_q_lock);
        if (g_todo_tail) g_todo_tail->next = j; else g_todo_head = j;
        g_todo_tail = j;
        g_todo_count++;
        cond_broadcast(&g_q_cond);
        mutex_unlock(&g_q_lock);
        queued++;
    }
    (void)queued;
    g_stats.sections_built_last = taken;
    g_chunks_updated += taken;
    g_timing.update = render_now_seconds() - t0;
    g_timing.u_collect = tu1 - t0; g_timing.u_free = tu1b - tu1; g_timing.u_cols = tu2 - tu1b; g_timing.u_scan = tu3 - tu2;
    g_timing.u_drop = drop_ms; g_timing.dropped = dropped;
    g_timing.u_queue = render_now_seconds() - tu3;
    g_timing.walk = g_timing.list = g_timing.draw = 0;
    g_timing.runs = g_timing.regions = 0;
    g_timing.uploads = g_uploads_frame;
    /* setupTerrain: displayListEntitiesDirty while chunksToUpdate is not empty. Only the walk's own candidates
     * count - vanilla has no others - or the fill below would rerun the walk every frame for sections it will
     * never reach. */
    if (nc_walk > 0 || queue_full) g_walk_dirty = 1;
}

/* ======================================================================== drawing */

static void build_lut(void) {
    if (g_lut && g_lut_rev == g_lm_rev) return;
    if (!g_lut) g_lut = xmalloc(241 * 241 * 3);
    for (int b = 0; b <= 240; b++)
        for (int s = 0; s <= 240; s++) lightmap_sample(g_lightmap, (float)s, (float)b, &g_lut[(b * 241 + s) * 3]);
    g_lut_rev = g_lm_rev;
}

static void recolour(RMesh *m) {
    build_lut();
    for (int i = 0; i < m->count; i++) {
        const RVAttr *a = &m->a[i];
        Vertex *v = &m->v[i];
        uint8_t tmp[3];
        const uint8_t *lm;
        int si = (int)a->sky, bi = (int)a->blk;
        if ((float)si == a->sky && (float)bi == a->blk && si >= 0 && si <= 240 && bi >= 0 && bi <= 240) {
            lm = &g_lut[(bi * 241 + si) * 3];
        } else {
            lightmap_sample(g_lightmap, a->sky, a->blk, tmp);
            lm = tmp;
        }
        v->r = (uint8_t)((a->r * lm[0] + 127) / 255);
        v->g = (uint8_t)((a->g * lm[1] + 127) / 255);
        v->b = (uint8_t)((a->b * lm[2] + 127) / 255);
        v->a = a->a;
    }
}

/* ---- RenderGlobal.setupTerrain ---- */

/* what setupTerrain takes from the view entity besides its position: EntityPlayer.isSpectator() and
 * RenderGlobal.getViewVector (the look vector, reversed in the front third-person view) */
static int g_view_spectator;
static float g_view_look[3];
void chunks_set_view(int spectator, float look_x, float look_y, float look_z) {
    g_view_spectator = spectator;
    g_view_look[0] = look_x; g_view_look[1] = look_y; g_view_look[2] = look_z;
}

/* CompiledChunk.isVisible. A section with no mesh yet is CompiledChunk.DUMMY, which answers false: the walk reaches
 * it but goes no further through it. */
static int section_passes(const Section *s, int from, int to) {
    return s && s->built && (s->vis >> (from * 6 + to) & 1);
}

/* RenderGlobal.getVisibleFacings: VisGraph of the section holding the eye, flood-filled from the eye's own cell
 * (which is entered even when it is opaque, as VisGraph.floodFill does). Returns a Facing bit mask. */
static int visible_facings(int x, int y, int z) {
    Chunk *ch = world_get_chunk_if_loaded(g_w, x >> 4, z >> 4);
    const ChunkSection *cs = ch && y >= 0 && y < 256 ? ch->sections[y >> 4] : NULL;
    uint8_t filled[4096];       /* opaque or visited */
    if (cs && cs->block_ref_count > 0) {
        for (int i = 0; i < 4096; i++) {
            uint16_t raw = cs->blocks[i];
            filled[i] = (uint8_t)((raw >> 4) ? blk_opaque(block_state_from_legacy(raw >> 4, raw & 15)) : 0);
        }
    } else {
        memset(filled, 0, sizeof filled);
    }
    uint16_t queue[4096];
    int head = 0, tail = 0, faces = 0;
    int start = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    queue[tail++] = (uint16_t)start;
    filled[start] = 1;
    while (head < tail) {
        int c = queue[head++];
        int cx = c & 15, cz = c >> 4 & 15, cy = c >> 8 & 15;
        if (cx == 0) faces |= 1 << FACE_WEST; else if (cx == 15) faces |= 1 << FACE_EAST;
        if (cy == 0) faces |= 1 << FACE_DOWN; else if (cy == 15) faces |= 1 << FACE_UP;
        if (cz == 0) faces |= 1 << FACE_NORTH; else if (cz == 15) faces |= 1 << FACE_SOUTH;
        for (int f = 0; f < 6; f++) {
            int nx = cx + FACE_DX[f], ny = cy + FACE_DY[f], nz = cz + FACE_DZ[f];
            if (nx < 0 || ny < 0 || nz < 0 || nx > 15 || ny > 15 || nz > 15) continue;
            int n = (ny << 8) | (nz << 4) | nx;
            if (filled[n]) continue;
            filled[n] = 1;
            queue[tail++] = (uint16_t)n;
        }
    }
    return faces;
}

/* EnumFacing.getFacingFromVector: the facing with the largest dot product, first wins, NORTH if none is positive */
static int facing_from_vector(float x, float y, float z) {
    int best = FACE_NORTH;
    float bd = -3.4e38f;
    for (int f = 0; f < 6; f++) {
        float d = x * (float)FACE_DX[f] + y * (float)FACE_DY[f] + z * (float)FACE_DZ[f];
        if (d > bd) { bd = d; best = f; }
    }
    return best;
}

static void walk_push(Column *c, int cx, int sy, int cz, int dirs, int from) {
    if (g_walk_n == g_walk_cap) {
        g_walk_cap = g_walk_cap ? g_walk_cap * 2 : 4096;
        g_walk = xrealloc(g_walk, sizeof *g_walk * (size_t)g_walk_cap);
    }
    Walk *w = &g_walk[g_walk_n++];
    w->s = c ? &c->sec[sy] : NULL;
    if (c) { c->sec[sy].walked = g_walk_no; c->sec[sy].walk_idx = g_walk_n - 1; }
    w->col = c;
    w->cx = cx; w->sy = sy; w->cz = cz; w->dirs = (uint8_t)dirs; w->from = (int8_t)from;
}

static int section_in_frustum(const Frustum *f, int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    if (!f) return 1;
    float x0 = (float)(cx * 16 - cam_x), y0 = (float)(sy * 16 - cam_y), z0 = (float)(cz * 16 - cam_z);
    return frustum_box_visible(f, x0, y0, z0, x0 + 16.0f, y0 + 16.0f, z0 + 16.0f);
}

/* The opaque layers' draw lists grouped by region, regions in the order the walk first reached them and sections
 * in walk order within each: g_rg_idx[l][g_rg_start[l][i] .. g_rg_start[l][i + 1]) are region g_rg[l][i]'s. */
static Region **g_rg[LAYER_COUNT];
static int *g_rg_start[LAYER_COUNT], *g_rg_idx[LAYER_COUNT], g_rg_n[LAYER_COUNT], g_rg_cap[LAYER_COUNT], g_rg_idx_cap[LAYER_COUNT];

/* ---- draw batching ----------------------------------------------------------------------------------------
 * The back-facing quad groups (see the grouping section) were built for a software rasteriser, where every quad
 * not submitted is fill not paid for. On a hardware driver the balance is the other way round: the groups split
 * what would be one contiguous range per section into three or four, and the whole of a render distance 24 frame
 * is then some five thousand draws inside one glMultiDrawArrays call per region - about a microsecond each in
 * the AMD driver, which measured out as most of the frame's CPU render time.
 *
 * 0 submits every visible group as its own range, which is what the OpenGL 1.1 and software paths want. 1, the
 * default when the driver has vertex buffers and glMultiDrawArrays, bridges a culled group when the bridge is
 * small against the run it joins (push_visible_groups). 2 bridges every gap inside a section, which is the same
 * as submitting the section whole; it was measured and is worse (see the manual's performance chapter), and it
 * is kept only because the comparison is worth being able to repeat. SC_DRAWBATCH forces the mode. */
static int draw_batching(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SC_DRAWBATCH");
        on = e ? atoi(e) : (g_vbo_ok && p_multi_draw_arrays != NULL);
    }
    return on;
}

static int g_sort_layer;
static int cmp_arena_off(const void *a, const void *b) {
    const Section *sa = g_walk[*(const int *)a].s, *sb = g_walk[*(const int *)b].s;
    int x = sa ? sa->arena_off[g_sort_layer] : -1;   /* a start section with no mesh yet sorts first */
    int y = sb ? sb->arena_off[g_sort_layer] : -1;
    return x < y ? -1 : x > y;
}

static void group_by_region(int l) {
    int n = g_list_n[l];
    if (g_rg_idx_cap[l] < n) { g_rg_idx_cap[l] = n + 1024; g_rg_idx[l] = xrealloc(g_rg_idx[l], sizeof(int) * (size_t)g_rg_idx_cap[l]); }
    if (!g_rg_cap[l]) {
        g_rg_cap[l] = 256;
        g_rg[l] = xmalloc(sizeof(Region *) * (size_t)g_rg_cap[l]);
        g_rg_start[l] = xmalloc(sizeof(int) * (size_t)(g_rg_cap[l] + 1));
    }
    int nr = 0;
    for (int i = 0; i < n; i++) {
        Region *r = g_walk[g_list[l][i]].col->rgn;
        if (r->slot_frame[l] != g_frame_no) {
            r->slot_frame[l] = g_frame_no;
            if (nr + 1 >= g_rg_cap[l]) {
                g_rg_cap[l] = g_rg_cap[l] ? g_rg_cap[l] * 2 : 256;
                g_rg[l] = xrealloc(g_rg[l], sizeof(Region *) * (size_t)g_rg_cap[l]);
                g_rg_start[l] = xrealloc(g_rg_start[l], sizeof(int) * (size_t)(g_rg_cap[l] + 1));
            }
            r->slot[l] = nr;
            g_rg[l][nr] = r;
            g_rg_start[l][nr] = 0;
            nr++;
        }
        g_rg_start[l][r->slot[l]]++;
    }
    int at = 0;
    for (int i = 0; i < nr; i++) { int c = g_rg_start[l][i]; g_rg_start[l][i] = at; at += c; }
    g_rg_start[l][nr] = at;
    for (int i = 0; i < n; i++) {
        Region *r = g_walk[g_list[l][i]].col->rgn;
        g_rg_idx[l][g_rg_start[l][r->slot[l]]++] = g_list[l][i];
    }
    for (int i = nr; i > 0; i--) g_rg_start[l][i] = g_rg_start[l][i - 1];   /* the fill moved each start to the end */
    g_rg_start[l][0] = 0;
    g_rg_n[l] = nr;
    /* Within a region the sections are then put in the order their geometry sits in the region's vertex buffer,
     * so that neighbouring sections' runs coalesce into one glMultiDrawArrays entry instead of one each (see
     * draw_batching below). The opaque layers are depth tested and never blended, so their draw order does not
     * affect a single pixel; only the early-z benefit of drawing front to back is given up, and only inside one
     * 128-block region. The translucent layer, which does depend on order, is not grouped by region at all. */
    if (draw_batching()) {
        g_sort_layer = l;
        for (int i = 0; i < nr; i++)
            qsort(g_rg_idx[l] + g_rg_start[l][i], (size_t)(g_rg_start[l][i + 1] - g_rg_start[l][i]),
                  sizeof(int), cmp_arena_off);
    }
}

/* The per-layer draw lists in walk order (renderBlockLayer iterates renderInfos; the translucent layer backwards),
 * and, in the same pass, RenderGlobal.getRenderedChunks - the F3 overlay's "C:" numerator, which this returns.
 *
 * getRenderedChunks counts the renderInfos entries whose CompiledChunk is neither DUMMY (a section the walk
 * reached that has not been built) nor isEmpty() (no geometry in any of the four layers). It is therefore the
 * UNION over the layers, not the length of the largest single layer's list: a section holding nothing but water
 * is empty in the solid layer and vanilla counts it. Taking the largest layer's list instead - what this client
 * did until now - undercuts the count by 7-10 % in an overworld with any water or glass in it.
 *
 * Counting it here costs nothing, because the loop already reads every layer's count of every walked section, and
 * here is also the only place vanilla's answer can change: anything that could change it - a section compiled,
 * uploaded or dropped, or the view moved - sets g_walk_dirty and brings the frame back through setup_terrain,
 * exactly as displayListEntitiesDirty makes vanilla rebuild renderInfos. Walking the sections once and filling the
 * four lists together also touches each Section once instead of four times, which is why this is not laid out per
 * layer; the lists come out in the same order either way. */
static int build_draw_lists(void) {
    int n[LAYER_COUNT] = {0}, drawn = 0;
    for (int i = 0; i < g_walk_n; i++) {
        const Section *s = g_walk[i].s;
        if (!s) continue;
        int any = 0;
        for (int l = 0; l < LAYER_COUNT; l++) {
            if (s->layer[l].count == 0) continue;
            any = 1;
            if (n[l] == g_list_cap[l]) {
                g_list_cap[l] = g_list_cap[l] ? g_list_cap[l] * 2 : 1024;
                g_list[l] = xrealloc(g_list[l], sizeof(int) * (size_t)g_list_cap[l]);
            }
            g_list[l][n[l]++] = i;
        }
        if (any && s->built) drawn++;          /* != CompiledChunk.DUMMY && !isEmpty() */
    }
    for (int l = 0; l < LAYER_COUNT; l++) g_list_n[l] = n[l];
    return drawn;
}

/* tests: build_draw_lists over a renderInfos list made to order, returning what the "C:" numerator would be.
 * layers[i] is a bitmask of the layers section i has geometry in, or -1 for a section the walk reached that has
 * not been built yet (CompiledChunk.DUMMY). The region bucketing is not run: these sections have no column. */
int chunks_debug_rendered_sections(const int *layers, int n) {
    static Section *secs;
    static int cap;
    if (n <= 0) return 0;
    if (cap < n) { cap = n; secs = xrealloc(secs, sizeof(Section) * (size_t)cap); }
    memset(secs, 0, sizeof(Section) * (size_t)n);
    g_walk_n = 0;
    for (int i = 0; i < n; i++) walk_push(NULL, 0, 0, 0, 0, -1);
    for (int i = 0; i < n; i++) {
        g_walk[i].s = &secs[i];
        if (layers[i] < 0) continue;
        secs[i].built = 1;
        for (int l = 0; l < LAYER_COUNT; l++)
            if (layers[i] >> l & 1) secs[i].layer[l].count = 4;
    }
    int r = build_draw_lists();
    g_walk_n = 0;
    for (int l = 0; l < LAYER_COUNT; l++) g_list_n[l] = 0;
    return r;
}

/* The breadth-first walk of RenderGlobal.setupTerrain, step for step:
 *  - it starts from the section holding the EYE (getRenderChunk(eyePos)); above or below the world it starts from
 *    every section of the top or bottom row inside the frustum instead;
 *  - getVisibleFacings floods the eye's section from the eye's cell; if that reaches exactly one face and it is the
 *    one behind the view direction, it is dropped; if no face is left, only the eye's section is drawn - unless the
 *    viewer is a spectator, who always walks;
 *  - a spectator whose eye is inside an opaque cube walks with renderChunksMany off: no direction or VisGraph
 *    gating at all, so everything in the frustum is drawn (this is what keeps tunnels and caves steady while
 *    clipping through rock);
 *  - otherwise a section is left only through a face its VisGraph connects to the face it was entered by, never
 *    back towards a direction already taken, only into sections not yet reached this walk (marked before the
 *    frustum test, like setFrameIndex) and only into sections inside the frustum;
 *  - the distance limit is measured from the FEET's section (blockPos in setupTerrain). */
static void setup_terrain(double cam_x, double cam_y, double cam_z, const Frustum *f) {
    static int occlusion = -1;
    if (occlusion < 0) occlusion = getenv("SC_NO_OCCLUSION") == NULL;
    g_frame_no++;
    g_walk_no++;
    g_walk_n = 0;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
    int many = occlusion;       /* Minecraft.renderChunksMany */
    int expand = 1;
    if (ey < 0 || ey >= 256) {
        int sy = ey > 0 ? 15 : 0;
        for (int dx = -r; dx <= r; dx++)
            for (int dz = -r; dz <= r; dz++) {
                Column *c = col_reach(ccx + dx, ccz + dz);
                if (!c || !section_in_frustum(f, ccx + dx, sy, ccz + dz, cam_x, cam_y, cam_z)) continue;
                c->sec[sy].frame = g_frame_no;
                walk_push(c, ccx + dx, sy, ccz + dz, 0, -1);
            }
    } else {
        Column *sc = col_reach(ex >> 4, ez >> 4);
        int faces = visible_facings(ex, ey, ez);
        if (faces && !(faces & (faces - 1))) {
            int behind = FACE_OPPOSITE[facing_from_vector(g_view_look[0], g_view_look[1], g_view_look[2])];
            faces &= ~(1 << behind);
        }
        if (faces || g_view_spectator) {
            if (g_view_spectator && blk_opaque(world_get_state(g_w, ex, ey, ez))) many = 0;
            if (sc) sc->sec[ey >> 4].frame = g_frame_no;
        } else {
            expand = 0;         /* renderInfos gets the eye's section alone */
        }
        walk_push(sc, ex >> 4, ey >> 4, ez >> 4, 0, -1);
    }
    for (int head = 0; expand && head < g_walk_n; head++) {
        Walk cur = g_walk[head];
        for (int face = 0; face < 6; face++) {
            if (many && (cur.dirs >> FACE_OPPOSITE[face] & 1)) continue;
            if (many && cur.from >= 0 && !section_passes(cur.s, FACE_OPPOSITE[cur.from], face)) continue;
            int nx = cur.cx + FACE_DX[face], ny = cur.sy + FACE_DY[face], nz = cur.cz + FACE_DZ[face];
            if (ny < 0 || ny >= CHUNK_SECTIONS || abs(nx - ccx) > r || abs(nz - ccz) > r) continue;
            Column *nc = col_reach(nx, nz);
            if (!nc) continue;
            Section *ns = &nc->sec[ny];
            if (ns->frame == g_frame_no) continue;
            ns->frame = g_frame_no;
            if (!section_in_frustum(f, nx, ny, nz, cam_x, cam_y, cam_z)) continue;
            walk_push(nc, nx, ny, nz, cur.dirs | 1 << face, face);
        }
    }
    g_stats.sections_visible = build_draw_lists();
    for (int l = 0; l < LAYER_COUNT; l++)
        if (l != LAYER_TRANSLUCENT) group_by_region(l);
    /* An entry with no column is a position whose chunk was not loaded when the walk reached it - vanilla cannot
     * have one, since ViewFrustum allocates a RenderChunk for every position up front. It contributes no rebuild
     * candidate, so it cannot make the walk run again the way an unbuilt section does; say so here instead. */
    int reached_without_column = 0;
    for (int i = 0; i < g_walk_n && !reached_without_column; i++) reached_without_column = g_walk[i].col == NULL;
    g_walk_dirty = reached_without_column;
}

/* RenderGlobal.renderEntities iterates renderInfos: the entities of a section the last walk reached, and the block
 * entities of the compiled ones (CompiledChunk.getTileEntities is filled when the section is built). in_walk 0 asks
 * only whether the section has been built at all - the global block entity renderers (setTileEntities). */
/* the section's place in renderInfos, -1 when the last walk did not reach it */
int chunks_section_walk_index(int cx, int sy, int cz) {
    if (sy < 0 || sy >= CHUNK_SECTIONS || g_walk_no == 0) return -1;
    Column *c = col_find(cx, cz);
    return c && c->sec[sy].walked == g_walk_no ? c->sec[sy].walk_idx : -1;
}

int chunks_section_rendered(int cx, int sy, int cz, int in_walk, int compiled) {
    if (sy < 0 || sy >= CHUNK_SECTIONS) return 0;
    Column *c = col_find(cx, cz);
    if (!c) return 0;
    const Section *s = &c->sec[sy];
    if (in_walk && (g_walk_no == 0 || s->walked != g_walk_no)) return 0;
    return !compiled || s->built;
}

/* tests: mesh everything in range of a camera and then run the visibility walk over it, with no GL, no window and
 * no frustum, returning what the F3 "C:" numerator would be (RenderGlobal.getRenderedChunks).
 *
 * What it is for. A section becomes passable to the walk because it is BUILT - section_passes reads
 * Section.built and the VisGraph bitset beside it, and nothing else. It must never become passable because its
 * geometry reached the GPU, because on the OpenGL 1.1 path and in the headless build (src/gl_null.c) there is no
 * vertex buffer to reach: g_vbo_ok is 0, section_upload returns without doing anything and vbo_ok stays 0
 * forever. A walk that waited on an upload would stop dead at the frontier of the sections it had already drawn,
 * queue nothing further, and settle at a fixed fraction of the world - silently, since a world that has stopped
 * growing looks exactly like a world that has finished. This runs the whole loop in the state those two paths are
 * in and says how far the walk got, so that failure is a test failure and not a benchmark mystery.
 *
 * max_passes bounds the settle; the batcher is a thread pool, so the loop waits for it to go idle. */
/* tests: run frames from this camera until nothing more is built, and say how many sections were built in all.
 * One pass is one frame, and the two halves have to alternate exactly as a frame does: the walk decides what may
 * be rebuilt (chunks_update's candidate scan is setupTerrain's renderInfos loop), so a loop that only called
 * chunks_update would find nothing to do for ever. No frustum: section_in_frustum(NULL) takes every section. */
int chunks_debug_settle(double cam_x, double cam_y, double cam_z, int max_passes) {
    int idle = 0, total = 0;
    chunks_take_updated_count();               /* start the pass counter from zero */
    for (int i = 0; i < max_passes; i++) {
        g_walk_dirty = 1;
        setup_terrain(cam_x, cam_y, cam_z, NULL);
        chunks_update(cam_x, cam_y, cam_z, 1.0);   /* queues what the walk reached */
        pool_drain();
        chunks_update(cam_x, cam_y, cam_z, 1.0);   /* takes those back, and queues the fill */
        pool_drain();
        chunks_update(cam_x, cam_y, cam_z, 1.0);   /* and takes the fill back too */
        int got = chunks_take_updated_count();
        total += got;
        if (got == 0) { if (++idle >= 4) break; }
        else idle = 0;
    }
    return total;
}

int chunks_debug_walk_reach(double cam_x, double cam_y, double cam_z, int spectator, int max_passes) {
    chunks_set_view(spectator, 0.0f, 0.0f, -1.0f);
    chunks_debug_settle(cam_x, cam_y, cam_z, max_passes);
    g_walk_dirty = 1;
    setup_terrain(cam_x, cam_y, cam_z, NULL);
    return g_stats.sections_visible;
}

/* RenderGlobal.renderBlockLayer's translucent case. When the camera has moved more than one block from where the
 * layer was last sorted, the first 15 sections of renderInfos that have translucent geometry - renderInfos is
 * ordered nearest first, so those are the nearest 15 - are sorted back to front again. Vanilla hands each to
 * ChunkRenderDispatcher.updateTransparencyLater, which runs RenderChunk.resortTransparency on a batcher thread
 * (BufferBuilder.sortVertexData over the state CompiledChunk kept) and uploads the result into the section's
 * vertex buffer. Here the sort runs in place on the game thread; clearing vbo_ok is the upload, which the caller
 * does before it builds the draw list. Standing still nothing is sorted and nothing is uploaded, which is the
 * whole point: the layer is then drawn out of the region buffers like the opaque ones.
 *
 * Returns how many sections were re-sorted. */
static int resort_translucent(double cam_x, double cam_y, double cam_z) {
    double dx = cam_x - g_sort_x, dy = cam_y - g_sort_y, dz = cam_z - g_sort_z;
    if (dx * dx + dy * dy + dz * dz <= 1.0) return 0;
    g_sort_x = cam_x; g_sort_y = cam_y; g_sort_z = cam_z;
    const int *list = g_list[LAYER_TRANSLUCENT];
    int nv = g_list_n[LAYER_TRANSLUCENT], n = 0;
    for (int i = 0; i < nv && i < 15; i++) {
        const Walk *w = &g_walk[list[i]];
        /* ChunkRenderWorker: the sort is given getRenderViewEntity()'s posX, posY + getEyeHeight(), posZ - the
         * EYE, where the "moved more than a block" test above is on posY, the feet. cam_y is the feet here too
         * (the modelview wants it), so the eye height has to be added back for the sort and only for the sort. */
        sort_quads(&w->s->layer[LAYER_TRANSLUCENT], (float)(cam_x - w->cx * 16),
                   (float)(cam_y + g_eye_height - w->sy * 16), (float)(cam_z - w->cz * 16));
        w->s->vbo_ok[LAYER_TRANSLUCENT] = 0;   /* the uploaded copy is in the old order */
        n++;
    }
    return n;
}

/* tests: run resort_translucent - threshold, order and all - over a renderInfos list holding nothing but the
 * section chunks_debug_build_section last built, placed at (cx, sy, cz). Returns what it returned. */
int chunks_debug_resort(int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    static Column dummy;
    dummy.cx = cx; dummy.cz = cz;
    g_walk_n = 0;
    walk_push(&dummy, cx, sy, cz, 0, -1);
    g_walk[0].s = &g_debug_sec;
    if (g_list_cap[LAYER_TRANSLUCENT] < 1) {
        g_list_cap[LAYER_TRANSLUCENT] = 1;
        g_list[LAYER_TRANSLUCENT] = xrealloc(g_list[LAYER_TRANSLUCENT], sizeof(int));
    }
    g_list[LAYER_TRANSLUCENT][0] = 0;
    g_list_n[LAYER_TRANSLUCENT] = 1;
    return resort_translucent(cam_x, cam_y, cam_z);
}

/* The face groups of a section layer that can be seen from the camera (positions relative to the section origin),
 * appended as vertex ranges starting at base; ranges adjacent in the buffer are merged. Returns quads added. */
static GLint *g_first;
static GLsizei *g_count;
static int g_runs, g_runs_cap;
static void push_new_run(int start, int count) {
    if (g_runs == g_runs_cap) {
        g_runs_cap = g_runs_cap ? g_runs_cap * 2 : 1024;
        g_first = xrealloc(g_first, sizeof(GLint) * (size_t)g_runs_cap);
        g_count = xrealloc(g_count, sizeof(GLsizei) * (size_t)g_runs_cap);
    }
    g_first[g_runs] = start;
    g_count[g_runs] = count;
    g_runs++;
}

/* The per-facing skip. A group holds the quads of one facing; plane_min/plane_max bound their face coordinates
 * relative to the section origin. A quad of facing f at coordinate p is front-facing exactly when the eye is on
 * f's side of p - a DOWN face is seen only from below it, an EAST face only from east of it - so the whole group
 * faces away exactly when the eye is on the back side of the extreme of the range. Every quad the test rejects is
 * therefore back-facing, and with GL_CULL_FACE on and glCullFace/glFrontFace at their defaults (GL_BACK, GL_CCW,
 * never changed anywhere in the terrain path) a back-facing quad rasterises nothing. The test can only ever skip
 * quads the GPU would have discarded: it is a saving, not a visibility decision, and it has no vanilla
 * counterpart because vanilla submits the whole layer of a section and lets GL_CULL_FACE do this.
 *
 * Group 6 is the quads that are not flat on an axis (cross models, fluid tops, slanted faces); it has no plane
 * and is never skipped.
 *
 * The eye, not the camera: chunks_draw_layer is handed the view entity's feet (the modelview wants them) and adds
 * g_eye_height back for this test only. */
static int group_faces_away(const FaceGroup *g, int face, float rx, float ry_eye, float rz) {
    switch (face) {
    case FACE_DOWN:  return ry_eye >= g->plane_max;
    case FACE_UP:    return ry_eye <= g->plane_min;
    case FACE_NORTH: return rz >= g->plane_max;
    case FACE_SOUTH: return rz <= g->plane_min;
    case FACE_WEST:  return rx >= g->plane_max;
    case FACE_EAST:  return rx <= g->plane_min;
    default:         return 0;
    }
}

/* tests: group_faces_away for the layer/face of the section chunks_debug_build_section last built. */
int chunks_debug_group_faces_away(int layer, int face, float rx, float ry_eye, float rz) {
    if (layer < 0 || layer >= LAYER_COUNT || face < 0 || face > 6) return 0;
    return group_faces_away(&g_debug_sec.group[layer][face], face, rx, ry_eye, rz);
}

/* SC_CULLCHECK=1: audit the skip on the live scene, because "every quad it skips is back-facing" is a claim about
 * the group bookkeeping and not only about the inequality. Every quad of every rejected group is re-classified
 * from its own four vertices and tested against the eye on its own plane; one that faces the eye is a miss, and a
 * miss is a pixel the skip could have cost. Also counted: quads whose facing does not match the group they were
 * sorted into. Logged once a second, and the run's totals at exit. Off unless the variable is set - it walks
 * every skipped quad of every visible section, which is several hundred thousand a frame. */
static long long g_cc_skipped, g_cc_front, g_cc_misfiled, g_cc_frames;
static int g_cullcheck = -1;          /* a plain global: the skip loop tests it for every group it rejects */
static int cullcheck_on(void) {
    if (g_cullcheck < 0) g_cullcheck = getenv("SC_CULLCHECK") != NULL;
    return g_cullcheck;
}
/* A pass of its own, run beside the submission and never from inside it. Putting the audit in the skip loop cost
 * 3 % of the frame rate at render distance 16 even with SC_CULLCHECK unset, because the compiler inlined it and
 * the loop grew from 150 to 230 instructions; the loop below is the one that runs sixteen thousand times a frame,
 * and it has to stay the size it was. */
static void cullcheck_section(const Section *s, int layer, float rx, float ry_eye, float rz) {
    const RMesh *m = &s->layer[layer];
    for (int g = 0; g < 6; g++) {
        const FaceGroup *gr = &s->group[layer][g];
        if (gr->count == 0 || !group_faces_away(gr, g, rx, ry_eye, rz)) continue;
        if (!m->v || gr->start + gr->count > m->count) continue;
        for (int i = gr->start; i + 3 < gr->start + gr->count; i += 4) {
            float p = 0.0f;
            int f = quad_facing(&m->v[i], &p);
            g_cc_skipped++;
            if (f != g) { g_cc_misfiled++; continue; }
            int front = 0;
            switch (f) {
            case FACE_DOWN:  front = ry_eye < p; break;
            case FACE_UP:    front = ry_eye > p; break;
            case FACE_NORTH: front = rz < p; break;
            case FACE_SOUTH: front = rz > p; break;
            case FACE_WEST:  front = rx < p; break;
            case FACE_EAST:  front = rx > p; break;
            default: break;
            }
            if (front) g_cc_front++;
        }
    }
}
static void cullcheck_report(void) {
    if (!cullcheck_on()) return;
    log_info("cullcheck: %lld frames, %lld quads skipped by the per-facing test, %lld of them facing the eye, "
             "%lld filed under the wrong facing", g_cc_frames, g_cc_skipped, g_cc_front, g_cc_misfiled);
}

/* Submit the section's visible quad groups, bridging the culled ones between them when the bridge is cheap.
 *
 * Two costs pull against each other. Every separate range is a draw inside the region's glMultiDrawArrays, and a
 * draw costs about a microsecond in this driver however small it is; every quad bridged over is a quad the GPU
 * transforms and then discards, because a culled group is by definition facing away and GL_CULL_FACE is on
 * throughout terrain drawing. Submitting each section whole - the extreme of one draw and every quad - was
 * measured: at render distance 24 it is worth +18 % of the frame rate, and at 16 it costs 29 %, because 1.7x the
 * quads is more than the GPU there has to spare. So a gap is bridged only while it is small against the run it
 * would join: at most a quarter of it, or 256 vertices, whichever is larger. That keeps the quads submitted
 * within a few per cent of the strict per-group total and still collapses the common section, whose groups are
 * separated by nothing much.
 *
 * Bridging is only ever done inside one section. A gap between sections is another section's geometry - one the
 * visibility walk did not reach - and drawing that would put geometry on screen that vanilla does not draw.
 * Exact contiguity across sections still merges, because that skips nothing.
 *
 * Why a bridge cannot change a pixel: the groups are visited in buffer order, so the gap between the run built so
 * far and the group about to be added holds exactly the groups in between - and those were all rejected by
 * group_faces_away, which only rejects back-facing ones (audited: SC_CULLCHECK). Merging two ranges also leaves
 * the order of everything in them alone, because glMultiDrawArrays is defined as the same sequence of
 * glDrawArrays. So a bridge adds back faces the GPU discards and reorders nothing. */
static int push_visible_groups(const Section *s, int layer, float rx, float ry_eye, float rz, int base, int bridge) {
    const FaceGroup *gr = s->group[layer];
    int quads = 0;
    int first_run = g_runs;         /* runs before this one are other sections': never bridge into them */
    for (int g = 0; g < 7; g++) {
        if (gr[g].count == 0) continue;
        if (group_faces_away(&gr[g], g, rx, ry_eye, rz)) continue;
        int start = base + gr[g].start;
        if (g_runs) {
            int end = g_first[g_runs - 1] + g_count[g_runs - 1];
            int gap = start - end;
            int budget = 0;
            if (bridge && g_runs > first_run)
                budget = bridge >= 2 ? INT_MAX : (g_count[g_runs - 1] / 4 > 256 ? g_count[g_runs - 1] / 4 : 256);
            if (gap >= 0 && gap <= budget) {
                g_count[g_runs - 1] += gap + gr[g].count;
                quads += (gap + gr[g].count) / 4;
                continue;
            }
        }
        push_new_run(start, gr[g].count);
        quads += gr[g].count / 4;
    }
    return quads;
}

static void draw_runs(void) {
    g_timing.runs += g_runs;
    g_timing.regions++;
    if (g_runs == 1) glDrawArrays(GL_QUADS, g_first[0], g_count[0]);
    else if (p_multi_draw_arrays) p_multi_draw_arrays(GL_QUADS, g_first, g_count, g_runs);
    else for (int i = 0; i < g_runs; i++) glDrawArrays(GL_QUADS, g_first[i], g_count[i]);
}

/* the camera rotation with a translation folded in: what glTranslatef would leave on the modelview */
static void translated(const GLfloat cam_m[16], GLfloat out[16], float tx, float ty, float tz) {
    memcpy(out, cam_m, sizeof(GLfloat) * 16);
    for (int i = 0; i < 4; i++) out[12 + i] = cam_m[i] * tx + cam_m[4 + i] * ty + cam_m[8 + i] * tz + cam_m[12 + i];
}

/* The client arrays a layer is drawn from, and the lightmap on unit 1 with its own coordinate array. */
static void layer_arrays(int on) {
    if (on) {
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        if (g_mt) {
            lightmap_tex_update();
            lightmap_enable(1);
            p_client_active_texture(SC_TEXTURE1);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            p_client_active_texture(SC_TEXTURE0);
        }
        return;
    }
    if (g_mt) {
        p_client_active_texture(SC_TEXTURE1);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        p_client_active_texture(SC_TEXTURE0);
        lightmap_enable(0);
    }
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static int g_tsh_layer;   /* the layer being drawn goes through the UltraFPS program (render_terrain_glsl.c) */

/* One matrix, one bind, one set of pointers and one multi-draw for the runs collected in a region's buffer. */
static void draw_region_runs(const Region *r, int layer, const GLfloat cam_m[16], double cam_x, double cam_y, double cam_z) {
    GLfloat m16[16];
    translated(cam_m, m16, (float)((r->rx << REGION_SHIFT) * 16 - cam_x), (float)-cam_y,
               (float)((r->rz << REGION_SHIFT) * 16 - cam_z));
    glLoadMatrixf(m16);
    p_bind_buffer(SC_ARRAY_BUFFER, r->ar[layer].buf);
    if (g_tsh_layer) { tsh_pointers(); draw_runs(); return; }   /* UltraFPS: the GLSL program's attributes */
    glTexCoordPointer(2, GL_FLOAT, sizeof(GpuVertex), (const void *)offsetof(GpuVertex, u));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(GpuVertex), (const void *)offsetof(GpuVertex, r));
    glVertexPointer(3, GL_FLOAT, sizeof(GpuVertex), (const void *)offsetof(GpuVertex, x));
    if (g_mt) {
        p_client_active_texture(SC_TEXTURE1);
        glTexCoordPointer(2, GL_FLOAT, sizeof(GpuVertex), (const void *)offsetof(GpuVertex, sky));
        p_client_active_texture(SC_TEXTURE0);
    }
    draw_runs();
}

int chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f) {
    if ((int)layer < 0 || layer >= LAYER_COUNT) return 0;
    vbo_init();
    cullcheck_on();                 /* resolve SC_CULLCHECK before the first group is skipped */
    double tm0 = render_now_seconds();
    /* setupTerrain runs once a frame, before the solid layer; its walk only when displayListEntitiesDirty - the
     * view moved or turned, or sections were uploaded, dropped or are waiting to be built */
    static double last_cam[3] = {1e300, 1e300, 1e300};
    static Frustum last_fr;
    static float last_look[3], last_eye;
    static int last_spec = -1;
    if (layer == LAYER_SOLID || g_frame_no == 0) {
        Frustum none;
        memset(&none, 0, sizeof none);
        const Frustum *fk = f ? f : &none;
        if (g_walk_dirty || cam_x != last_cam[0] || cam_y != last_cam[1] || cam_z != last_cam[2] ||
            memcmp(fk, &last_fr, sizeof last_fr) || memcmp(g_view_look, last_look, sizeof last_look) ||
            g_eye_height != last_eye || g_view_spectator != last_spec) {
            last_cam[0] = cam_x; last_cam[1] = cam_y; last_cam[2] = cam_z;
            last_fr = *fk;
            memcpy(last_look, g_view_look, sizeof last_look);
            last_eye = g_eye_height;
            last_spec = g_view_spectator;
            setup_terrain(cam_x, cam_y, cam_z, f);
            g_timing.walks++;
        }
    }
    double tm1 = render_now_seconds();
    g_timing.walk += tm1 - tm0;
    const int *list = g_list[layer];
    int nv = g_list_n[layer];
    int back_to_front = layer == LAYER_TRANSLUCENT;

    if (back_to_front) resort_translucent(cam_x, cam_y, cam_z);
    double tm2 = render_now_seconds();
    g_timing.list += tm2 - tm1;

    int quads = 0;
    /* UltraFPS: every path below that draws from the region buffers goes through the program instead of the client
     * arrays; the per-section client-array path (SC_TRANSVBO=0) reads the CPU meshes and stays fixed-function */
    g_tsh_layer = tsh_active() && (!back_to_front || translucent_vbo());
    if (g_tsh_layer) {
        lightmap_tex_update();
        lightmap_enable(1);          /* the program samples unit 1 */
        /* the alpha test render_world sets around each layer (RenderGlobal.renderBlockLayer's callers): none for
         * SOLID, GREATER 0.5 for the two cutout layers, GREATER 0.1 for TRANSLUCENT */
        tsh_begin(layer == LAYER_SOLID ? -1.0f : layer == LAYER_TRANSLUCENT ? 0.1f : 0.5f);
    } else {
        layer_arrays(1);
    }
    float eye = (float)g_eye_height;
    int batched = back_to_front ? 0 : draw_batching();
    GLfloat cam_m[16], m16[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, cam_m);
    if (g_vbo_ok && back_to_front && translucent_vbo()) {
        /* The translucent layer out of the region buffers. Its order is visible, so it cannot be grouped by
         * region the way the opaque layers are: the sections have to be submitted in the walk's reverse order,
         * farthest first. What can still be saved is the state change - a run of consecutive sections that
         * happen to share a region is one matrix, one bind, one set of pointers and one glMultiDrawArrays, and
         * that draws exactly the same ranges in exactly the same order, because glMultiDrawArrays is defined as
         * the same sequence of glDrawArrays.
         *
         * The uploads are done first, in a pass of their own: section_upload can call arena_repack, which moves
         * every section of the region's buffer, and that would invalidate ranges already collected. */
        for (int k = 0; k < nv; k++) {
            const Walk *w = &g_walk[list[k]];
            Section *s = w->s;
            if (!g_mt && s->lm_rev[layer] != g_lm_rev) {
                recolour(&s->layer[layer]);
                s->lm_rev[layer] = g_lm_rev;
                s->vbo_ok[layer] = 0;        /* the uploaded copy holds the old colours */
            }
            if (!s->vbo_ok[layer]) section_upload(w->col, w->sy, layer);
        }
        const Region *cur = NULL;
        g_runs = 0;
        for (int k = nv - 1; k >= 0; k--) {
            const Walk *w = &g_walk[list[k]];
            Section *s = w->s;
            if (!s->vbo_ok[layer]) continue;
            if (w->col->rgn != cur) {
                if (cur && g_runs) draw_region_runs(cur, layer, cam_m, cam_x, cam_y, cam_z);
                cur = w->col->rgn;
                g_runs = 0;
            }
            float rx = (float)(cam_x - w->cx * 16), ry = (float)(cam_y - w->sy * 16), rz = (float)(cam_z - w->cz * 16);
            quads += push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer], 0);
            if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
        }
        if (cur && g_runs) draw_region_runs(cur, layer, cam_m, cam_x, cam_y, cam_z);
        p_bind_buffer(SC_ARRAY_BUFFER, 0);   /* leave client-array state as the rest of the renderer expects */
    } else if (g_vbo_ok && !back_to_front) {
        /* one matrix, one buffer, one set of pointers and one multi-draw per region (see the arena section) */
        for (int ri = 0; ri < g_rg_n[layer]; ri++) {
            Region *r = g_rg[layer][ri];
            g_runs = 0;
            for (int k = g_rg_start[layer][ri]; k < g_rg_start[layer][ri + 1]; k++) {
                const Walk *w = &g_walk[g_rg_idx[layer][k]];
                Section *s = w->s;
                if (!g_mt && s->lm_rev[layer] != g_lm_rev) {
                    recolour(&s->layer[layer]);
                    s->lm_rev[layer] = g_lm_rev;
                    s->vbo_ok[layer] = 0;    /* the uploaded copy holds the old colours */
                }
                if (!s->vbo_ok[layer]) section_upload(w->col, w->sy, layer);
                if (!s->vbo_ok[layer]) continue;
                float rx = (float)(cam_x - w->cx * 16), ry = (float)(cam_y - w->sy * 16), rz = (float)(cam_z - w->cz * 16);
                quads += push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer], batched);
                if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
            }
            if (!g_runs) continue;
            draw_region_runs(r, layer, cam_m, cam_x, cam_y, cam_z);
        }
        p_bind_buffer(SC_ARRAY_BUFFER, 0);   /* leave client-array state as the rest of the renderer expects */
    } else {
        /* client arrays, one section at a time: the translucent layer (re-sorted on the CPU) and drivers without
         * vertex buffers */
        for (int k = 0; k < nv; k++) {
            const Walk *w = &g_walk[list[back_to_front ? nv - 1 - k : k]];
            Section *s = w->s;
            RMesh *m = &s->layer[layer];
            float rx = (float)(cam_x - w->cx * 16), ry = (float)(cam_y - w->sy * 16), rz = (float)(cam_z - w->cz * 16);
            g_runs = 0;
            int q = push_visible_groups(s, layer, rx, ry + eye, rz, 0, 0);
            if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
            if (!g_runs) continue;
            quads += q;
            if (!g_mt && s->lm_rev[layer] != g_lm_rev) {
                recolour(m);
                s->lm_rev[layer] = g_lm_rev;
            }
            translated(cam_m, m16, -rx, -ry, -rz);
            glLoadMatrixf(m16);
            if (g_mt) {
                glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &m->v->u);
                glVertexPointer(3, GL_FLOAT, sizeof(Vertex), &m->v->x);
                glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(RVAttr), &m->a->r);
                p_client_active_texture(SC_TEXTURE1);
                glTexCoordPointer(2, GL_FLOAT, sizeof(RVAttr), &m->a->sky);
                p_client_active_texture(SC_TEXTURE0);
            } else {
                glInterleavedArrays(GL_T2F_C4UB_V3F, 0, m->v);
            }
            draw_runs();
        }
    }
    glLoadMatrixf(cam_m);
    if (g_tsh_layer) {
        tsh_end();
        lightmap_enable(0);
        g_tsh_layer = 0;
    } else {
        layer_arrays(0);
    }
    g_timing.draw += render_now_seconds() - tm2;
    g_timing.uploads = g_uploads_frame;

    if (layer == LAYER_SOLID) {
        g_stats.quads = 0;                   /* sections_visible is the walk's, set in build_draw_lists */
        if (cullcheck_on()) {
            static double cc_next;
            double now = render_now_seconds();
            g_cc_frames++;
            if (now >= cc_next) { cc_next = now + 1.0; cullcheck_report(); }
        }
    }
    g_stats.quads += quads;
    return quads;
}

void chunks_stats(ChunkStats *out) { if (out) *out = g_stats; }

/* The "mem" script op's breakdown (UltraFPS measurements): bytes the section meshes hold on the CPU per layer, the
 * bytes of vertices in the region buffers (all layers) and the bytes those buffers were allocated with. Walks every
 * column and region, so only an instrument. */
void chunks_mesh_bytes(long long cpu[LAYER_COUNT], long long *gpu_vertices, long long *gpu_allocated) {
    for (int l = 0; l < LAYER_COUNT; l++) cpu[l] = 0;
    *gpu_vertices = *gpu_allocated = 0;
    for (int h = 0; h < RGN_BUCKETS; h++)
        for (Region *r = g_rgns[h]; r; r = r->next)
            for (int l = 0; l < LAYER_COUNT; l++)
                if (r->ar[l].buf) *gpu_allocated += (long long)r->ar[l].cap * (long long)sizeof(GpuVertex);
    for (int h = 0; h < COL_BUCKETS; h++)
        for (Column *c = g_cols[h]; c; c = c->next)
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++)
                for (int l = 0; l < LAYER_COUNT; l++) {
                    const RMesh *m = &c->sec[sy].layer[l];
                    if (m->v) cpu[l] += (long long)m->cap * (long long)(sizeof(Vertex) + sizeof(RVAttr));
                    *gpu_vertices += (long long)c->sec[sy].arena_cnt[l] * (long long)sizeof(GpuVertex);
                }
}

int chunks_take_updated_count(void) { int n = g_chunks_updated; g_chunks_updated = 0; return n; }

/* [gui] ChunkRenderDispatcher.getDebugInfo for the F3 screen: the builds waiting (queueChunkUpdates), the finished
 * ones waiting to be uploaded (queueChunkUploads) and the idle builders (queueFreeRenderBuilders); threads 0 means
 * the single-threaded form */
void chunks_dispatch_info(int *pending, int *uploads, int *free_builders, int *threads) {
    int up = 0;
    mutex_lock(&g_q_lock);
    for (BuildJob *j = g_done_head; j; j = j->next) up++;
    *pending = g_todo_count;
    *uploads = up;
    *free_builders = g_workers - g_running;
    *threads = g_workers;
    mutex_unlock(&g_q_lock);
}
