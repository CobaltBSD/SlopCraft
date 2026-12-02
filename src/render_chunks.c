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
 * The internal exports (chunks_lightmap_table for render_block.c, the chunks_debug_* entry points for the tests) are
 * declared in render.h, and so is what this file uses of render_util.c and render_block.c (RMesh and the section
 * mesher).
 */
#include "render.h"
#include "blocks_internal.h"
#include "platform.h"   /* plat_gl_proc for the vertex buffer entry points */
#include "options.h"
#include "ultrafps.h"   /* UltraFPS: builder threads, uploads per frame, biome blend, mesh copies */
#include "memprofile.h" /* the memory profile: mesh copies (low), the prefetch and the parked columns (high) */
#include "render_gl.h"   /* UltraFPS: the GLSL terrain program and its vertex */
#include "render_shader.h"   /* gl_caps: which of the entry points below the GL really has */
#include "sc_thread.h"  /* the chunk batcher's threads, queue lock and condition variable */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#ifndef _WIN32
#include <time.h>       /* clock_gettime(CLOCK_THREAD_CPUTIME_ID) for SC_MESHLOG */
#endif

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

/* The fields are in the order the per-frame passes read them, not in the order they were added: the visibility
 * walk touches some 20 000 sections a walk at render distance 32, once each (walk_settle: renderInfos' place, and
 * the copies walk_capture takes of built, vis, the layer counts and arena offsets), so those sit together in the
 * first lines of the struct's 600-odd bytes instead of at either end of it. */
typedef struct Section {
    uint8_t built, dirty;
    uint8_t queued;        /* a build for this section is in the batcher's queue or running */
    uint8_t vbo_ok[LAYER_COUNT];       /* uploaded and current */
    uint8_t lite;          /* built with the far ring's reduced detail (g_far_lite): rebuilt in full near the camera */
    uint64_t vis;          /* SetVisibility: bit (from * 6 + to) set when faces connect through the section */
    int walked;            /* the walk (g_walk_no) that put it in renderInfos */
    int walk_idx;          /* and its place in renderInfos */
    RMesh layer[LAYER_COUNT];
    /* RenderChunk's uploaded geometry: where the layer's vertices sit in its region's vertex buffer (see the arena
     * section). Every layer is uploaded, the translucent one included: when its sort is redone (resort_translucent)
     * its range is rewritten, which is what vanilla's RESORT_TRANSPARENCY task does. */
    int arena_off[LAYER_COUNT], arena_cnt[LAYER_COUNT];
    FaceGroup group[LAYER_COUNT][7];
    int lm_rev[LAYER_COUNT];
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
/* the shared vertex buffer of the region arenas ("onebuffer", see the arena section) */
static int g_pool_on;                /* the arenas are ranges of g_pool_buf */
static int g_pool_draw = 1;          /* the "onebuffer" switch: one bind and one set of pointers a layer */
static GLuint g_pool_buf;
static GLuint g_ptr_buf;             /* the buffer the terrain's vertex pointers were last set into, 0 none */

/* The region buffers' vertex format (see the arena section), decided once in vbo_init: the buffers are in one format
 * for the whole session. GV_16 is UltraFPS's TerrainVertex16 (the GLSL program), GV_28 GpuVertex, GV_32 the
 * float-light GpuVertex32 that SC_VERTEX28=0 keeps for the comparison. */
enum { GV_32, GV_28, GV_16 };
static int g_gv_fmt = GV_28;
/* the batcher threads write the region buffers' vertices (mesh_pack) instead of the game thread converting them in
 * arena_write: GV_28 and GV_16 with the lightmap texture (the colours are then the unlit ones, which the build
 * already has), and region buffers to put them in */
static int g_gv_direct;
static size_t gv_size(void);
/* the staging ring the batcher threads write finished meshes into (see ring_alloc), persistently mapped */
#define RING_BYTES ((size_t)32 << 20)
static GLuint g_ring_buf;
static uint8_t *g_ring_map;
/* GL 4.4: buffer storage mapped for good, and fences (persist_init) - for the staging ring */
#define SC_MAP_WRITE_BIT 0x0002
#define SC_MAP_PERSISTENT_BIT 0x0040
#define SC_MAP_COHERENT_BIT 0x0080
#define SC_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define SC_SYNC_FLUSH_COMMANDS_BIT 0x0001
#define SC_ALREADY_SIGNALED 0x911A
#define SC_CONDITION_SATISFIED 0x911C
typedef struct ScSync *ScSync;  /* GLsync */
typedef void (APIENTRY *PFNBufferStorage)(GLenum, ptrdiff_t, const void *, GLbitfield);
typedef void *(APIENTRY *PFNMapBufferRange)(GLenum, ptrdiff_t, ptrdiff_t, GLbitfield);
typedef ScSync (APIENTRY *PFNFenceSync)(GLenum, GLbitfield);
typedef GLenum (APIENTRY *PFNClientWaitSync)(ScSync, GLbitfield, uint64_t);
typedef void (APIENTRY *PFNDeleteSync)(ScSync);
static PFNBufferStorage p_buffer_storage;
static PFNMapBufferRange p_map_buffer_range;
static PFNFenceSync p_fence_sync;
static PFNClientWaitSync p_client_wait_sync;
static PFNDeleteSync p_delete_sync;
static int g_persist_ok;        /* the GL 4.4 entry points above (also the staging ring's) */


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
    p_active_texture = (PFNActiveTexture)(uintptr_t)gl_proc_checked(v >= 13, "glActiveTexture", caps->multitexture, "glActiveTextureARB");
    p_client_active_texture = (PFNActiveTexture)(uintptr_t)gl_proc_checked(v >= 13, "glClientActiveTexture", caps->multitexture,
                                                                "glClientActiveTextureARB");
    if (!getenv("SC_NO_MULTIDRAW"))
        p_multi_draw_arrays = (PFNMultiDrawArrays)(uintptr_t)gl_proc_checked(v >= 14, "glMultiDrawArrays", caps->multi_draw,
                                                                  "glMultiDrawArraysEXT");
    /* ARB_copy_buffer names its entry point without a suffix */
    p_copy_buffer_sub_data = (PFNCopyBufferSubData)(uintptr_t)gl_proc_checked(caps->copy_buffer, "glCopyBufferSubData", 0, NULL);
    g_mt = p_active_texture && p_client_active_texture && getenv("SC_NO_LIGHTMAP_TEX") == NULL;
    log_info("chunks: lightmap %s", g_mt ? "texture on unit 1" : "applied on the CPU");
    if (!g_options.use_vbo) { log_info("chunks: vertex buffers disabled by useVbo"); return; }
    p_gen_buffers = (PFNGenBuffers)(uintptr_t)gl_proc_checked(v >= 15, "glGenBuffers", caps->vbo_arb, "glGenBuffersARB");
    p_delete_buffers = (PFNDeleteBuffers)(uintptr_t)gl_proc_checked(v >= 15, "glDeleteBuffers", caps->vbo_arb, "glDeleteBuffersARB");
    p_bind_buffer = (PFNBindBuffer)(uintptr_t)gl_proc_checked(v >= 15, "glBindBuffer", caps->vbo_arb, "glBindBufferARB");
    p_buffer_data = (PFNBufferData)(uintptr_t)gl_proc_checked(v >= 15, "glBufferData", caps->vbo_arb, "glBufferDataARB");
    p_buffer_sub_data = (PFNBufferSubData)(uintptr_t)gl_proc_checked(v >= 15, "glBufferSubData", caps->vbo_arb, "glBufferSubDataARB");
    g_vbo_ok = p_gen_buffers && p_delete_buffers && p_bind_buffer && p_buffer_data && p_buffer_sub_data;
    log_info("chunks: vertex buffers %s", g_vbo_ok ? "enabled" : "unavailable, using client arrays");
    /* UltraFPS (ultrafps.h): the region buffers hold 16-byte vertices drawn by a GLSL program where the GL has one
     * (render_terrain_glsl.c). It reads the lightmap texture, so only on the multitexture path. Decided once: the
     * buffers are in one format or the other for the whole session. */
    if (g_vbo_ok && g_mt) tsh_init(g_ultrafps);
    /* the region buffers' vertex (see the arena section): vanilla's 28-byte BLOCK vertex, written by the batcher
     * threads; SC_VERTEX28=0 keeps the 32-byte one with the light coordinates as floats, converted on this thread as
     * before, so that the two can be measured out of one binary */
    const char *e28 = getenv("SC_VERTEX28");
    g_gv_fmt = tsh_active() ? GV_16 : e28 && !atoi(e28) ? GV_32 : GV_28;
    g_gv_direct = g_vbo_ok && g_mt && g_gv_fmt != GV_32;
    /* the shared buffer (see "onebuffer" in the arena section): it grows by glCopyBufferSubData */
    const char *e1 = getenv("SC_ONEBUFFER");
    g_pool_on = g_vbo_ok && p_copy_buffer_sub_data && !(e1 && !atoi(e1));
    if (g_pool_on) glx_register("onebuffer", &g_pool_draw);
    if (g_vbo_ok)
        log_info("chunks: %d-byte vertices, %s", (int)gv_size(),
                 g_gv_direct ? "written by the batcher threads" : "converted on the upload");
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
        p_multi_tex_coord2f = (PFNMultiTexCoord2f)(uintptr_t)plat_gl_proc("glMultiTexCoord2f");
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
static int g_update_no;         /* counts chunks_update calls (Column.update_no) */
static int g_frontier_ccx, g_frontier_ccz;   /* the camera column of the last chunks_update, for chunks_frontier */

struct Region;
/* Everything but the sections comes first, so that a hash chain walk (col_find) and the once-a-frame passes over
 * every column read one cache line of a Column rather than both ends of ten kilobytes. */
typedef struct Column {
    int cx, cz;
    struct Column *next;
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
    /* the drop pass's answer to "is its chunk still loaded", for the candidate scan right after it in the same
     * chunks_update (update_no): nothing loads or unloads a chunk in between, so asking the world again would
     * only be a second hash look-up per column a frame */
    Chunk *chunk_now;
    int update_no;
    /* the world's chunk_set_epoch when chunk_now was last looked up (0: not looked up). The world changes the epoch
     * whenever a chunk goes into its table or out of it, so while it is unchanged the look-up would find the same
     * chunk (or none) again: the drop pass takes chunk_now instead of asking (SC_CHUNKUPD=0 asks every frame) */
    uint64_t chunk_epoch;
    /* the memory profile's parked columns (high): a column that left the view, kept with its meshes for a return,
     * oldest first; park_bytes is what it holds, counted when it was parked */
    struct Column *park_prev, *park_next;
    long long park_bytes;
    /* the far walk (a render distance past FAR_NEAR, which only a mod's maximum allows): the sections of this column
     * the last finished walk reached (fw_mask) and the walk under way has reached so far (fw_next), and the column's
     * places in the two walks' column lists, plus one (0: not in it) */
    uint16_t fw_mask, fw_next;
    int fw_cur1, fw_nxt1;
    double fw_seen;             /* when a far walk that reached it began (far_sweep frees what none has for a while) */
    Section sec[CHUNK_SECTIONS];
} Column;

static unsigned g_sec_gen;      /* changed whenever a live section's built, dirty or queued may have (col_mark) */
static void col_mark(Column *c, int sy) {
    const Section *s = &c->sec[sy];
    g_sec_gen++;
    uint16_t bit = (uint16_t)(1u << sy);
    if (s->queued) c->qmask |= bit; else c->qmask = (uint16_t)(c->qmask & ~bit);
    if (!s->queued && (!s->built || s->dirty)) c->todo |= bit; else c->todo = (uint16_t)(c->todo & ~bit);
}

/* The far ring (render_lod.h). Past FAR_NEAR chunks - vanilla's own maximum, so only with a mod's larger one - the
 * per-frame visibility walk below stops, and the sections beyond it are reached by the far walk instead (see "the far
 * walk" further down): the same rules, without the frustum, spread over frames. g_fw_stamp invalidates the far walk's
 * column cache whenever a column goes; g_fw_dirty asks for a new walk once the one under way is done. */
#define FAR_NEAR 32
static int g_far_on;                    /* the render distance is past FAR_NEAR (chunks_update) */
static int g_fw_stamp = 1, g_fw_dirty = 1, g_fw_built;
/* The far ring's detail (chunks_set_far_detail, a mod's sc.view.set_far_detail): 0 full, as near; 1 reduced - leaves
 * as fast graphics draws them and no plants (the cross-shaped and other non-cube models of the plant and vine
 * materials: grass, flowers, crops, saplings, vines), which at 500 blocks and more are a pixel or less and the larger
 * part of a forest's quads. Only sections outside the near square are ever built so; one that comes inside it is built
 * again in full (walk_settle). g_far_lite_want is what was asked, taken in by chunks_update. */
static int g_far_lite, g_far_lite_want;
static struct Column **g_fwn_cols, **g_fwc_cols;   /* the columns the walk under way / the last finished one reached */
static int g_fwn_n, g_fwn_cap, g_fwc_n, g_fwc_cap;
/* the last finished walk's columns grouped by region (fw_finish), for the far pass: g_frg_idx[start .. start + count)
 * index g_fwc_cols; sy0..sy1 bound the sections reached */
typedef struct FarRgn { struct Region *r; int start, count, sy0, sy1; } FarRgn;
static FarRgn *g_frg;
static int g_frg_n, g_frg_cap, *g_frg_idx, g_frg_idx_cap;
static int g_fw_running;                /* a far walk is under way */
static int g_draw_far;                  /* chunks_draw_far: chunks_draw_layer draws the far walk's sections */
static int g_far_drawn, g_far_quads;    /* the far pass's sections with geometry in the frustum, and its quads */
static void far_clear(void);
static void far_update(double cam_x, double cam_y, double cam_z);
static int fw_queue(double cam_x, double cam_y, double cam_z, int queue_max);
static void far_sweep(void);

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
typedef struct BuildJob {
    int cx, sy, cz;
    double cam_x, cam_y, cam_z;
    Chunk *refs[9];             /* the 3x3 columns the build reads, pinned for its lifetime */
    Section out;                /* staging: only the mesh, groups and vis are filled in */
    int quads;
    int prefetch;               /* queued by the prefetch walk (memory profile: high), not by renderInfos */
    int far_walk;               /* queued by the far walk (fw_queue), not by renderInfos */
    int lite;                   /* meshed with the far ring's reduced detail (g_far_lite) */
    void *gpu[LAYER_COUNT];     /* each layer in the region buffers' format, packed by the batcher (g_gv_direct) */
    int ring_rec;               /* gpu[] are in the staging ring under this record (ring_alloc), or -1: malloc'd */
    struct BuildJob *next;
} BuildJob;
static void job_free(BuildJob *j);

#define MAX_WORKERS 8
static ScMutex g_q_lock;
static ScCond g_q_cond;
static BuildJob *g_todo_head, *g_todo_tail;   /* game thread -> workers, nearest first */
static BuildJob *g_done_head, *g_done_tail;   /* workers -> game thread */
static int g_todo_count, g_running;
static int g_workers, g_pool_quit, g_pool_ready;
#ifdef _WIN32
static ScThread g_worker_handles[MAX_WORKERS]; /* for pool_drain's priority boost */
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

/* The column table: 4096 buckets, which is what render distance 32 - vanilla's whole range - needs. A mod's larger
 * maximum grows it with the distance (col_table_fit, chunks_update) so that a chain stays a column or two long: at 128
 * there are some 66 000 columns. The parked table (memory profile: high) grows with it. */
#define COL_BUCKETS_MIN 4096
static struct Column *g_cols_min[COL_BUCKETS_MIN], *g_parked_min[COL_BUCKETS_MIN];
static unsigned g_col_buckets = COL_BUCKETS_MIN;
#define COL_BUCKETS ((int)g_col_buckets)

static World *g_w;
static RenderSettings g_set = {8, 2, 1, 4, 1};
static Column **g_cols = g_cols_min;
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
/* built, layers, vis and arena_off are the Section's own, copied when the walk expands the entry (walk_settle): the
 * walk, the draw lists and the region sort read them from here, in order, rather than going back to a Section a
 * few hundred bytes wide - one of tens of megabytes of them at render distance 32 - three more times. Nothing
 * changes a Section while setup_terrain runs, which is everything that reads the copies. */
typedef struct Walk {
    Section *s; struct Column *col; int cx, sy, cz; uint8_t dirs; int8_t from;
    uint8_t built, layers;          /* layers: bit l set when layer l has geometry */
    uint64_t vis;
    int arena_off[LAYER_COUNT];
} Walk;
static Walk *g_walk;
static int g_walk_cap, g_walk_n, g_frame_no;
static int g_walk_no;          /* counts the walks: Section.walked == g_walk_no means "in the current renderInfos" */
static int g_walk_ccx, g_walk_ccz, g_walk_r;   /* the camera column and render distance the last walk used */
static int *g_list[LAYER_COUNT], g_list_cap[LAYER_COUNT], g_list_n[LAYER_COUNT];
/* portal views (render_portal.c; the section before setup_terrain): one is drawing while g_pv_depth > 0, its walk
 * starting from g_pv_seed; what they reached unbuilt waits in g_pv_cand for chunks_update */
static int g_pv_depth;                 /* > 0 while a portal view draws */
#define PV_SEEDS 64
static int g_pv_seed[PV_SEEDS][3], g_pv_seeds;
#define PV_CANDS 128
static int g_pv_cand[PV_CANDS][3], g_pv_cand_n;
static double g_pv_seen;               /* when the portal view's walk under way began (Column.fw_seen, in the far ring) */

static uint32_t col_hash_raw(int cx, int cz) { return (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u; }
static uint32_t col_hash(int cx, int cz) { return col_hash_raw(cx, cz) & (g_col_buckets - 1); }

static Column *col_find(int cx, int cz) {
    for (Column *c = g_cols[col_hash(cx, cz)]; c; c = c->next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

/* The memory profile's parked columns (memprofile.h, high): columns the drop pass took out of the view, kept whole -
 * meshes, vis and their places in the region buffers - in a table of their own that nothing but col_get and the
 * region repack looks in, oldest first in a list for the eviction. See col_park below. */
static Column **g_parked = g_parked_min;
static Column *g_park_old, *g_park_new;
static int g_parked_n;
static long long g_parked_bytes;

static Column *park_find(int cx, int cz) {
    for (Column *c = g_parked[col_hash(cx, cz)]; c; c = c->next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

/* The tables made larger for render distance r (only ever larger; never called at 32 or less, where 4096 holds). */
static void col_table_fit(int r) {
    unsigned want = COL_BUCKETS_MIN;
    while (want < (unsigned)((2 * r + 3) * (2 * r + 3)) / 2u) want <<= 1;
    if (want <= g_col_buckets) return;
    Column **nc = xcalloc(want, sizeof *nc), **np = xcalloc(want, sizeof *np);
    for (unsigned i = 0; i < g_col_buckets; i++) {
        for (Column *c = g_cols[i], *n; c; c = n) {
            n = c->next;
            uint32_t h = col_hash_raw(c->cx, c->cz) & (want - 1);
            c->next = nc[h];
            nc[h] = c;
        }
        for (Column *c = g_parked[i], *n; c; c = n) {
            n = c->next;
            uint32_t h = col_hash_raw(c->cx, c->cz) & (want - 1);
            c->next = np[h];
            np[h] = c;
        }
    }
    if (g_cols != g_cols_min) free(g_cols);
    if (g_parked != g_parked_min) free(g_parked);
    g_cols = nc;
    g_parked = np;
    g_col_buckets = want;
    log_info("chunks: the column table has %u buckets for render distance %d", want, r);
}

/* every column with vertices in a region buffer, parked ones included: what a repack has to move */
static Column *col_find_any(int cx, int cz) {
    Column *c = col_find(cx, cz);
    return c ? c : g_parked_n ? park_find(cx, cz) : NULL;
}

/* The prefetch walk's state (memory profile: high; see prefetch_queue). g_pf_on 0 means "start again on the next
 * frame that has nothing else to build". */
typedef struct PfEntry { int cx, cz; int8_t sy, from; uint8_t dirs; } PfEntry;
typedef struct PfCand { int cx, cz, sy; } PfCand;
static PfEntry *g_pf;
static int g_pf_n, g_pf_cap, g_pf_head;
static PfCand *g_pf_cand;
static int g_pf_cand_n, g_pf_cand_cap, g_pf_cand_pos;
static int g_pf_on, g_pf_ccx, g_pf_ccz, g_pf_esy, g_pf_r;
static int g_pf_built;          /* sections built (by anything) since the walk began: what a new walk could pass */
static int g_pf_inflight;       /* prefetch builds queued or running (job_new to collect_one / pool_cancel_queued) */
static int g_pf_starved;        /* the prefetch stopped for want of memory with sections left to build */
static int g_pf_stamp = 1;      /* the column cache below is valid for this stamp; bumped when a column goes */
static void pf_reset(void) { g_pf_on = 0; g_pf_stamp++; g_pf_starved = 0; }
static int prefetch_queue(double cam_x, double cam_y, double cam_z, int queue_max);


/* ======================================================================== vertex buffer arenas
 * Vanilla's VboRenderList binds each RenderChunk's buffer, re-specifies the four vertex pointers and pushes a
 * translation for every chunk and layer. With a thousand and more sections in view (render distance 16-32) that
 * per-section state change, not the geometry, is what the frame costs: the driver revalidates everything at the
 * next draw call. Measured on the test GPU at render distance 16: 1.9 ms of terrain submission a frame, of which
 * about half follows the matrix change and nearly all the rest the buffer and pointer change; with neither it
 * is 0.2 ms. So the opaque layers of all sections in an 8x8-column region share one vertex buffer per layer, with
 * positions relative to the region's corner: a region is one matrix, one bind, one set of pointers and one
 * glMultiDrawArrays over the visible face groups of all its visible sections. The pixels are the same.
 *
 * Each buffer is sub-allocated first-fit from a free list; when nothing fits it grows on the GPU (arena_repack), or,
 * when it is mostly free space, is reallocated and the live sections re-uploaded packed from their CPU copies.
 *
 * Vertices are interleaved as GpuVertex, which is vanilla's own DefaultVertexFormats.BLOCK: three float positions,
 * four colour bytes, two float atlas coordinates and the lightmap coordinates as two shorts (TEX_2S) - 28 bytes.
 * The lightmap texture path stores the unlit base colour, the CPU-lightmap path the lit colour. The light
 * coordinates are integers in 0..240 however they were computed (render_block.c truncates the packed light, as
 * BlockModelRenderer does), and glTexCoordPointer(GL_SHORT) hands GL exactly those integers as floats, so unit 1
 * samples at the very coordinates the 32-byte float form (GpuVertex32, kept behind SC_VERTEX28=0 for the
 * comparison) gave it. On that path the batcher threads write the region-relative vertices themselves (mesh_pack,
 * BuildJob.gpu), so uploading a section is one glBufferSubData of what they made and no conversion pass is left on
 * the game thread. */
typedef struct GpuVertex { float x, y, z; uint8_t r, g, b, a; float u, v; int16_t sky, blk; } GpuVertex;
typedef struct GpuVertex32 { float u, v; uint8_t r, g, b, a; float x, y, z; float sky, blk; } GpuVertex32;
typedef struct Span { int start, count; } Span;
/* buf: the region's own buffer; with the shared buffer (g_pool_on) none, and the arena is the range [base, base + cap)
 * of g_pool_buf instead. cap > 0 when there is one. */
typedef struct Arena { GLuint buf; int base, cap, live; Span *free; int nfree, free_cap; } Arena;
#define REGION_SHIFT 3
#define REGION_COLS (1 << REGION_SHIFT)
#define RGN_BUCKETS 256
typedef struct Region {
    int rx, rz, refs;                   /* refs: columns in the region */
    Arena ar[LAYER_COUNT];
    int slot_frame[LAYER_COUNT], slot[LAYER_COUNT];   /* scratch for grouping the draw lists by region */
    /* a section of this layer has had its CPU copy dropped (mesh_drop_cpu), so a repack has to move the vertices
     * on the GPU: set for good, since the profile can change while such sections are still in the buffer */
    uint8_t copies_dropped[LAYER_COUNT];
    /* the far pass: the region's place in g_frg plus one (0: none), and the walk that grouped it */
    int fw_slot1, fw_group;
    struct Region *next;
} Region;
static Region *g_rgns[RGN_BUCKETS];
/* ---- the shared buffer ("onebuffer")
 * Every region's arena of every layer as a range of one buffer object. A region draw then needs no buffer bind and
 * no new vertex pointers: the pointers are set once a layer, and each range is addressed by its place in the shared
 * buffer (the base vertex of draw_runs_tri, the first vertex of glMultiDrawArrays). The vertices, the per-region
 * modelview and the ranges' order are what they were, so the pixels are; what goes is the 4.2 kcycles of driver
 * validation a new buffer and its pointers cost at each region draw (the performance chapter). The shared buffer is
 * sub-allocated with the arenas' own span lists (g_pool), in units of a vertex, and grows on the GPU by
 * glCopyBufferSubData (GL 3.1) - without that the regions keep buffers of their own, as before. Decided once, as the
 * buffers are laid out one way for the session: SC_ONEBUFFER=0 keeps the per-region buffers. With the shared
 * buffer, the "onebuffer" switch (SC_GLOFF=onebuffer, "glpath onebuffer 0") draws each region with the bind and the
 * pointers as before, at the region's offset, for a comparison inside one process. */
static Arena g_pool;                 /* the free ranges of g_pool_buf (buf, base unused) */
static void *g_stage;                /* a section's vertices in the region buffers' format, for the game thread */
static size_t g_stage_cap;


/* the size of one vertex in the region buffers */
static size_t gv_size(void) {
    return g_gv_fmt == GV_16 ? sizeof(TerrainVertex16) : g_gv_fmt == GV_28 ? sizeof(GpuVertex) : sizeof(GpuVertex32);
}

/* A section layer's vertices in the region buffers' format, moved to region-relative positions: on the batcher
 * threads for a finished build (g_gv_direct), on the game thread for everything else (a repack from the CPU copies,
 * a translucent re-sort, the CPU lightmap path). The same arithmetic either way, so the bytes are the same. lit: the
 * colour is the CPU path's lit one in Vertex rather than the base colour in RVAttr. */
static void mesh_pack(const RMesh *m, int cx, int sy, int cz, int lit, void *out) {
    int n = m->count;
    float dx = (float)((cx - ((cx >> REGION_SHIFT) << REGION_SHIFT)) * 16), dy = (float)(sy * 16);
    float dz = (float)((cz - ((cz >> REGION_SHIFT) << REGION_SHIFT)) * 16);
    if (g_gv_fmt == GV_16) {     /* UltraFPS: the 16-byte vertex (the program only runs with the lightmap texture) */
        TerrainVertex16 *o = out;
        for (int i = 0; i < n; i++) {
            const Vertex *v = &m->v[i];
            const RVAttr *a = &m->a[i];
            const uint8_t rgba[4] = {a->r, a->g, a->b, a->a};
            tsh_pack(&o[i], v->x + dx, v->y + dy, v->z + dz, v->u, v->v, rgba, a->sky, a->blk);
        }
    } else if (g_gv_fmt == GV_28) {
        GpuVertex *o = out;
        for (int i = 0; i < n; i++, o++) {
            const Vertex *v = &m->v[i];
            const RVAttr *a = &m->a[i];
            o->x = v->x + dx; o->y = v->y + dy; o->z = v->z + dz;
            if (lit) { o->r = v->r; o->g = v->g; o->b = v->b; o->a = v->a; }
            else { o->r = a->r; o->g = a->g; o->b = a->b; o->a = a->a; }
            o->u = v->u; o->v = v->v;
            /* BufferBuilder.lightmap's (short): the coordinates are whole numbers (see GpuVertex) */
            o->sky = (int16_t)(int)a->sky; o->blk = (int16_t)(int)a->blk;
        }
    } else {
        GpuVertex32 *o = out;
        for (int i = 0; i < n; i++, o++) {
            const Vertex *v = &m->v[i];
            const RVAttr *a = &m->a[i];
            o->u = v->u; o->v = v->v;
            if (lit) { o->r = v->r; o->g = v->g; o->b = v->b; o->a = v->a; }
            else { o->r = a->r; o->g = a->g; o->b = a->b; o->a = a->a; }
            o->x = v->x + dx; o->y = v->y + dy; o->z = v->z + dz;
            o->sky = a->sky; o->blk = a->blk;
        }
    }
}

/* What the section meshes hold, CPU copies and region-buffer vertices together, for every live and parked column:
 * kept as they change (collect_one, mesh_drop_cpu, col_free) so the high memory profile's prefetch can stop at its
 * budget without walking every column to find out where it stands. */
static long long g_mesh_bytes;
static long long sec_bytes(const Section *s) {
    long long n = 0;
    for (int l = 0; l < LAYER_COUNT; l++) {
        if (s->layer[l].v) n += (long long)s->layer[l].cap * (long long)(sizeof(Vertex) + sizeof(RVAttr));
        n += (long long)s->arena_cnt[l] * (long long)gv_size();
    }
    return n;
}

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

static void pool_free(int start, int count);
static void region_release(Region *r) {
    if (!r || --r->refs > 0) return;
    if (r->fw_slot1 > 0 && r->fw_slot1 <= g_frg_n && g_frg[r->fw_slot1 - 1].r == r) g_frg[r->fw_slot1 - 1].r = NULL;
    for (Region **pp = &g_rgns[rgn_hash(r->rx, r->rz)]; *pp; pp = &(*pp)->next)
        if (*pp == r) { *pp = r->next; break; }
    for (int l = 0; l < LAYER_COUNT; l++) {
        if (g_pool_on) { if (r->ar[l].cap) pool_free(r->ar[l].base, r->ar[l].cap); }
        else if (r->ar[l].buf && p_delete_buffers) p_delete_buffers(1, &r->ar[l].buf);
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

/* The shared buffer's ranges (see "onebuffer" above), in vertices. pool_alloc grows the buffer on the GPU when no
 * free range fits - every range keeps its place, so nothing that points into it moves; only the buffer's name
 * changes, and with it any vertex pointers set into the old one (g_ptr_buf). */
/* Past 512 MB it grows by half rather than doubling, and a growth the driver refuses (GL_OUT_OF_MEMORY: render
 * distances past 32, a mod's, make the buffer that large) is undone: the old buffer stays, with every range in it, and
 * pool_alloc answers -1 - the section that asked is not drawn until it is built again, where the doubling used to
 * leave the whole terrain in a buffer without storage, every block of the world gone at once. Returns 0 then. */
static int g_pool_refused;
static int pool_grow(int need) {
    size_t vs = gv_size();
    int cap = (size_t)g_pool.cap * vs >= (512u << 20) ? g_pool.cap + g_pool.cap / 2 : g_pool.cap * 2;
    if (cap < g_pool.cap + need + need / 2) cap = g_pool.cap + need + need / 2;
    if (cap < (1 << 20)) cap = 1 << 20;          /* 28 MB of 28-byte vertices to start with */
    if (g_pool_refused && cap >= g_pool_refused) return 0;   /* the driver refused this much already */
    while (glGetError() != GL_NO_ERROR) {}       /* only this allocation's answer below */
    GLuint nb;
    p_gen_buffers(1, &nb);
    p_bind_buffer(SC_ARRAY_BUFFER, nb);
    p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(vs * (size_t)cap), NULL, SC_STATIC_DRAW);
    if (glGetError() == GL_OUT_OF_MEMORY) {
        p_bind_buffer(SC_ARRAY_BUFFER, 0);
        p_delete_buffers(1, &nb);
        g_pool_refused = cap;
        g_ptr_buf = 0;
        log_warn("chunks: the driver refused %.0f MB for the terrain's vertices; sections past %.0f MB are left undrawn",
                 vs * (double)cap / 1048576.0, vs * (double)g_pool.cap / 1048576.0);
        return 0;
    }
    if (g_pool_buf) {
        p_bind_buffer(SC_COPY_READ_BUFFER, g_pool_buf);
        p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER, 0, 0, (ptrdiff_t)(vs * (size_t)g_pool.cap));
        p_bind_buffer(SC_COPY_READ_BUFFER, 0);
        p_delete_buffers(1, &g_pool_buf);
    }
    g_pool_buf = nb;
    int old = g_pool.cap;
    g_pool.cap = cap;
    span_insert(&g_pool, old, cap - old);
    g_ptr_buf = 0;
    g_timing.repacks++;
    return 1;
}
static int pool_alloc(int need) {
    int at = span_alloc(&g_pool, need);
    if (at < 0 && pool_grow(need)) at = span_alloc(&g_pool, need);
    return at;
}
static void pool_free(int start, int count) {
    span_insert(&g_pool, start, count);
    g_pool.live -= count;
}
/* the buffer an arena's vertices are in, and where its range starts in it */
static GLuint arena_buf(const Arena *a) { return g_pool_on ? g_pool_buf : a->buf; }
static int arena_base(const Arena *a) { return g_pool_on ? a->base : 0; }

/* Counts every change to where a section's vertices are in its region's buffer, or to whether they are there: an
 * upload, a release, a repack, a new pool place, a rebuilt section swapped in, a recolour. The opaque layers' ranges
 * collected for one frame (chunks_draw_layer's run cache) are the next frame's while this, the walk and the eye are
 * what they were. */
static unsigned g_rc_gen;

/* Writes a section layer's vertices, moved to region-relative positions, at its place in the bound buffer: the ones
 * a batcher thread already packed (mesh_pack) when there are some, else packed here from the CPU copy. */
static void arena_write(const Column *c, int sy, int l, const void *packed) {
    const Section *s = &c->sec[sy];
    const RMesh *m = &s->layer[l];
    int n = m->count;
    size_t vs = gv_size();
    int base = arena_base(&c->rgn->ar[l]);
    double t0 = render_now_seconds();
    if (!packed) {
        if ((size_t)n * vs > g_stage_cap) { g_stage_cap = (size_t)n * vs * 3 / 2; g_stage = xrealloc(g_stage, g_stage_cap); }
        mesh_pack(m, c->cx, sy, c->cz, !g_mt, g_stage);
        packed = g_stage;
    }
    const uint8_t *pb = packed;
    if (g_ring_map && pb >= g_ring_map && pb < g_ring_map + RING_BYTES) {
        /* in the staging ring (ring_alloc): the GPU copies it from there, and this thread copies nothing */
        p_bind_buffer(SC_COPY_READ_BUFFER, g_ring_buf);
        p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER, (ptrdiff_t)(pb - g_ring_map),
                               (ptrdiff_t)(vs * (size_t)(base + s->arena_off[l])), (ptrdiff_t)(vs * (size_t)n));
        p_bind_buffer(SC_COPY_READ_BUFFER, 0);
    } else {
        p_buffer_sub_data(SC_ARRAY_BUFFER, (ptrdiff_t)(vs * (size_t)(base + s->arena_off[l])), (ptrdiff_t)(vs * (size_t)n),
                          packed);
    }
    g_uploads_frame++;
    g_timing.u_upload += render_now_seconds() - t0;
}

static Column *col_find(int cx, int cz);

static uint8_t *ring_alloc(size_t bytes, int *rec);
static void ring_done(int rec, int copied);
static void ring_frame(void);
static void ring_init(void);

/* Reallocates a region's buffer for a layer with room for `extra` more vertices and re-uploads its live sections
 * packed from the start. */
static void arena_repack(Region *r, int l, int extra) {
    Arena *a = &r->ar[l];
    g_timing.repacks++;
    g_rc_gen++;
    int cap = a->cap * 2;
    if (cap < a->live + extra + extra / 2) cap = a->live + extra + extra / 2;
    if (cap < 16384) cap = 16384;
    if (a->cap && a->live * 2 >= a->cap && p_copy_buffer_sub_data) {
        /* mostly full: grow it on the GPU (glCopyBufferSubData), keeping every section where it is. Re-uploading
         * the region from the CPU instead cost up to 10 ms in one frame while terrain streamed in. */
        if (cap < a->cap + extra) cap = a->cap + extra;
        if (g_pool_on) {                /* a larger range of the shared buffer, the old one copied to its start */
            size_t vs = gv_size();
            int nbase = pool_alloc(cap);
            if (nbase < 0) { g_timing.repacks--; return; }   /* refused (pool_grow): nothing moved */
            p_bind_buffer(SC_ARRAY_BUFFER, g_pool_buf);
            p_bind_buffer(SC_COPY_READ_BUFFER, g_pool_buf);
            p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER, (ptrdiff_t)(vs * (size_t)a->base),
                                   (ptrdiff_t)(vs * (size_t)nbase), (ptrdiff_t)(vs * (size_t)a->cap));
            p_bind_buffer(SC_COPY_READ_BUFFER, 0);
            pool_free(a->base, a->cap);
            a->base = nbase;
            int old = a->cap;
            a->cap = cap;
            span_insert(a, old, cap - old);
            return;
        }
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
    if (a->cap && p_copy_buffer_sub_data && r->copies_dropped[l]) {
        /* the mesh copies dropped (mesh_drop_cpu: the default, and UltraFPS unless it keeps them): there is nothing
         * on the CPU to re-upload from, so the live sections are packed on the GPU instead, each copied from the old
         * buffer to its new place. (The sizes are gv_size()'s, as everywhere else in the arenas: this path used
         * GpuVertex's, which is not the UltraFPS program's 16-byte vertex.) */
        size_t vs = gv_size();
        GLuint nb = 0;
        int obase = a->base, nbase = 0;
        if (g_pool_on) {                /* a new range of the shared buffer, the old one given back after */
            nbase = pool_alloc(cap);
            if (nbase < 0) { g_timing.repacks--; return; }   /* refused (pool_grow): nothing moved */
            p_bind_buffer(SC_ARRAY_BUFFER, g_pool_buf);
            p_bind_buffer(SC_COPY_READ_BUFFER, g_pool_buf);
        } else {
            p_gen_buffers(1, &nb);
            p_bind_buffer(SC_ARRAY_BUFFER, nb);
            p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(vs * (size_t)cap), NULL, SC_STATIC_DRAW);
            p_bind_buffer(SC_COPY_READ_BUFFER, a->buf);
        }
        int at = 0;
        for (int x = 0; x < REGION_COLS; x++)
            for (int z = 0; z < REGION_COLS; z++) {
                Column *c = col_find_any((r->rx << REGION_SHIFT) + x, (r->rz << REGION_SHIFT) + z);
                if (!c || c->rgn != r) continue;
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                    Section *s = &c->sec[sy];
                    if (s->arena_cnt[l] == 0) continue;
                    p_copy_buffer_sub_data(SC_COPY_READ_BUFFER, SC_ARRAY_BUFFER,
                                           (ptrdiff_t)(vs * (size_t)(obase + s->arena_off[l])),
                                           (ptrdiff_t)(vs * (size_t)(nbase + at)),
                                           (ptrdiff_t)(vs * (size_t)s->arena_cnt[l]));
                    s->arena_off[l] = at;
                    at += s->arena_cnt[l];
                }
            }
        p_bind_buffer(SC_COPY_READ_BUFFER, 0);
        if (g_pool_on) {
            pool_free(obase, a->cap);
            a->base = nbase;
        } else {
            p_delete_buffers(1, &a->buf);
            a->buf = nb;
        }
        a->cap = cap;
        a->live = at;
        a->nfree = 0;
        span_insert(a, at, cap - at);
        return;
    }
    /* empty, or fragmented to less than half live: pack the live sections from the start */
    g_timing.repacks_cpu++;
    if (g_pool_on) {
        int nbase = pool_alloc(cap);    /* the new range before the old is given back */
        if (nbase < 0) { g_timing.repacks--; g_timing.repacks_cpu--; return; }   /* refused: nothing moved */
        if (a->cap) pool_free(a->base, a->cap);
        a->base = nbase;
        p_bind_buffer(SC_ARRAY_BUFFER, g_pool_buf);
    } else {
        if (!a->buf) p_gen_buffers(1, &a->buf);
        p_bind_buffer(SC_ARRAY_BUFFER, a->buf);
        p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)(gv_size() * (size_t)cap), NULL, SC_STATIC_DRAW);
    }
    a->cap = cap;
    int at = 0;
    for (int x = 0; x < REGION_COLS; x++)
        for (int z = 0; z < REGION_COLS; z++) {
            Column *c = col_find_any((r->rx << REGION_SHIFT) + x, (r->rz << REGION_SHIFT) + z);
            if (!c || c->rgn != r) continue;
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                Section *s = &c->sec[sy];
                if (s->arena_cnt[l] == 0) continue;
                s->arena_off[l] = at;
                at += s->arena_cnt[l];
                arena_write(c, sy, l, NULL);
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
    if (s->arena_cnt[l] || s->vbo_ok[l]) g_rc_gen++;
    if (s->arena_cnt[l]) {
        span_insert(&c->rgn->ar[l], s->arena_off[l], s->arena_cnt[l]);
        c->rgn->ar[l].live -= s->arena_cnt[l];
    }
    s->arena_cnt[l] = 0;
    s->vbo_ok[l] = 0;
}

/* ChunkRenderDispatcher.uploadVertexBuffer for one layer of a section. */
static void section_upload(Column *c, int sy, int l, const void *packed) {
    Section *s = &c->sec[sy];
    int n = s->layer[l].count;
    if (!g_vbo_ok || (l == LAYER_TRANSLUCENT && !translucent_vbo())) { if (s->vbo_ok[l]) g_rc_gen++; s->vbo_ok[l] = 0; return; }
    Arena *a = &c->rgn->ar[l];
    if (s->arena_cnt[l] != n) {
        section_release(c, sy, l);
        if (n == 0) return;
        int at = span_alloc(a, n);
        if (at < 0) {
            arena_repack(c->rgn, l, n);
            at = span_alloc(a, n);
        }
        if (at < 0) { s->vbo_ok[l] = 0; return; }   /* no room the driver would give (pool_grow): not drawn */
        s->arena_off[l] = at;
        s->arena_cnt[l] = n;
    }
    if (n == 0) return;
    g_rc_gen++;
    p_bind_buffer(SC_ARRAY_BUFFER, arena_buf(a));
    arena_write(c, sy, l, packed);
    s->vbo_ok[l] = 1;
}

/* Normal mode, and UltraFPS unless its mesh_copies keeps them (and even then in the low memory profile): once an opaque
 * layer is in its region's vertex buffer, the CPU copy is only needed to re-upload it - which the lightmap texture
 * path never does (the colours on the GPU are the unlit base colours) and arena_repack then does on the GPU. So the
 * copy is freed and only its vertex count kept; the next rebuild of the section brings a new mesh as always. The
 * translucent layer keeps its copy: its sort is redone on the CPU. */
static void mesh_drop_cpu(Column *c, Section *s, int l) {
    if ((ultra_keep_mesh_copies() && memp_keep_mesh_copies()) || l == LAYER_TRANSLUCENT || !g_mt ||
        !p_copy_buffer_sub_data || !s->vbo_ok[l])
        return;
    RMesh *m = &s->layer[l];
    if (!m->v) return;
    g_mesh_bytes -= (long long)m->cap * (long long)(sizeof(Vertex) + sizeof(RVAttr));
    free(m->v);
    free(m->a);
    m->v = NULL;
    m->a = NULL;
    m->cap = 0;
    c->rgn->copies_dropped[l] = 1;
}

static Column *park_take(int cx, int cz);
static unsigned g_col_gen;      /* changed whenever a column is made, freed, parked or comes back from the parked list */
static Column *col_get(int cx, int cz) {
    Column *c = col_find(cx, cz);
    if (c) return c;
    g_col_gen++;
    if (g_parked_n && (c = park_take(cx, cz)) != NULL) {   /* a parked column comes back as it was */
        uint32_t h = col_hash(cx, cz);
        c->next = g_cols[h];
        g_cols[h] = c;
        return c;
    }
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

static long long col_bytes(const Column *c);

/* a column that is freed or parked leaves the far walk's lists and its column cache (both hold its address) */
static void col_far_forget(Column *c) {
    if (c->fw_cur1 > 0 && c->fw_cur1 <= g_fwc_n && g_fwc_cols[c->fw_cur1 - 1] == c) g_fwc_cols[c->fw_cur1 - 1] = NULL;
    if (c->fw_nxt1 > 0 && c->fw_nxt1 <= g_fwn_n && g_fwn_cols[c->fw_nxt1 - 1] == c) g_fwn_cols[c->fw_nxt1 - 1] = NULL;
    c->fw_cur1 = c->fw_nxt1 = 0;
    c->fw_mask = c->fw_next = 0;
    g_fw_stamp++;
}

static void col_free(Column *c) {
    g_col_gen++;
    if (g_far_on || c->fw_cur1 || c->fw_nxt1) col_far_forget(c);
    g_mesh_bytes -= col_bytes(c);
    for (int s = 0; s < CHUNK_SECTIONS; s++) {
        for (int l = 0; l < LAYER_COUNT; l++) section_release(c, s, l);
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&c->sec[s].layer[l]);
    }
    region_release(c->rgn);
    free(c);
}

/* ---- the parked columns (memory profile: high) ----
 * A column the drop pass takes out of the view - its chunk unloaded, or the camera moved more than a column past the
 * render distance - is freed at once in the other profiles, and a return to the place meshes it again from nothing,
 * section by section as the frontier reaches it, after the server has sent the chunk again. Parked, it keeps its
 * meshes and its places in the region buffers, and col_get hands it back the moment the walk reaches its position
 * again, which is the moment the chunk is loaded again (col_reach makes no column for a chunk that is not). Every
 * section that was built comes back built and marked dirty: it is drawn at once from what it was, and rebuilt from
 * the world as it is now through the ordinary queue, so the picture once that has run is exactly the one a fresh
 * column gives - what parking buys is that the place is not empty in the meantime. It is the same thing vanilla
 * shows while a RenderChunk is rebuilt after a block change: the old mesh until the new one is uploaded.
 *
 * The parked table has no size of its own: it keeps every column the session has meshed for as long as the machine
 * has memory to spare (memp_cache_room), and gives the oldest back first when it has less - whatever took it. It is
 * emptied by anything that would make the old meshes wrong rather than just old: a settings change or a resource
 * reload (chunks_settings_changed), and a new world (chunks_shutdown). Eviction frees a few columns a frame, more the
 * further over it is, which also keeps the frees of a row of columns off any one frame. */
static long long col_bytes(const Column *c) {
    long long n = 0;
    for (int s = 0; s < CHUNK_SECTIONS; s++) n += sec_bytes(&c->sec[s]);
    return n;
}

static int col_any_built(const Column *c) {
    for (int s = 0; s < CHUNK_SECTIONS; s++) if (c->sec[s].built) return 1;
    return 0;
}

/* the column is already out of g_cols */
static void col_park(Column *c) {
    g_col_gen++;
    if (g_far_on || c->fw_cur1 || c->fw_nxt1) col_far_forget(c);
    uint32_t h = col_hash(c->cx, c->cz);
    c->next = g_parked[h];
    g_parked[h] = c;
    c->park_prev = g_park_new;
    c->park_next = NULL;
    if (g_park_new) g_park_new->park_next = c; else g_park_old = c;
    g_park_new = c;
    c->park_bytes = col_bytes(c);
    g_parked_n++;
    g_parked_bytes += c->park_bytes;
}

static void park_unlink(Column *c) {
    for (Column **pp = &g_parked[col_hash(c->cx, c->cz)]; *pp; pp = &(*pp)->next)
        if (*pp == c) { *pp = c->next; break; }
    if (c->park_prev) c->park_prev->park_next = c->park_next; else g_park_old = c->park_next;
    if (c->park_next) c->park_next->park_prev = c->park_prev; else g_park_new = c->park_prev;
    c->next = c->park_prev = c->park_next = NULL;
    g_parked_n--;
    g_parked_bytes -= c->park_bytes;
}

static Column *park_take(int cx, int cz) {
    Column *c = park_find(cx, cz);
    if (!c) return NULL;
    park_unlink(c);
    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
        if (c->sec[sy].built) c->sec[sy].dirty = 1;   /* drawn as it was, rebuilt from the world as it is */
        col_mark(c, sy);
    }
    c->chunk_now = NULL;
    c->chunk_epoch = 0;
    c->update_no = 0;
    return c;
}

/* The GPU's free memory where the driver says (GL_NVX_gpu_memory_info's current available video memory,
 * GL_ATI_meminfo's free VBO memory; -1 elsewhere, and on the software and null GLs), read at most twice a second on
 * this, the GL thread. Between two readings the meshes' own growth is taken off it, as memp_cache_room does. */
#define SC_GPU_AVAILABLE_VIDMEM_NVX 0x9049
#define SC_VBO_FREE_MEMORY_ATI 0x87FB
static long long g_gpu_free = -1, g_gpu_mesh_at;
static long long gpu_free_bytes(void) {
    static int kind = -1;
    static double at;
    if (kind < 0) {
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        kind = !ext ? 0 : strstr(ext, "GL_NVX_gpu_memory_info") ? 1 : strstr(ext, "GL_ATI_meminfo") ? 2 : 0;
    }
    if (!kind) return -1;
    double now = render_now_seconds();
    if (at == 0.0 || now - at >= 0.5) {
        GLint q[4] = {0, 0, 0, 0};
        glGetIntegerv(kind == 1 ? SC_GPU_AVAILABLE_VIDMEM_NVX : SC_VBO_FREE_MEMORY_ATI, q);   /* KB */
        g_gpu_free = q[0] > 0 ? (long long)q[0] * 1024 : -1;
        g_gpu_mesh_at = g_mesh_bytes;
        at = now;
    }
    return g_gpu_free < 0 ? -1 : g_gpu_free - (g_mesh_bytes - g_gpu_mesh_at);
}

/* What the section meshes may grow by, or must give back (memprofile.h, memp_cache_room): the machine's memory, and
 * on a GPU with memory of its own that memory too - the region buffers live there, and a driver that runs out of it
 * pages them over the bus, which costs more than meshing again. 256 MB of the GPU's is left free, and as much again
 * is the band in which the meshes hold. */
static long long mesh_room(void) {
    long long room = memp_cache_room(MEMP_CACHE_MESHES, g_mesh_bytes);
    if (memp_get() != MEMP_HIGH) return room;
    long long g = gpu_free_bytes();
    if (g < 0) return room;
    long long spare = g - (256LL << 20), groom = spare < 0 ? spare : spare > 256LL << 20 ? spare - (256LL << 20) : 0;
    return groom < room ? groom : room;
}

long long chunks_gpu_free(void) { return memp_get() == MEMP_HIGH ? gpu_free_bytes() : -1; }

/* frees the oldest parked columns while the meshes are `want` bytes or more short of what the machine can spare
 * (mesh_room), at most `most` of them */
static void park_evict(int most, long long want) {
    long long room = mesh_room();
    while (g_park_old && most-- > 0 && room < want) {
        Column *c = g_park_old;
        long long b = col_bytes(c);
        park_unlink(c);
        col_free(c);
        room += b;
    }
}

static void park_flush(void) {
    while (g_park_old) {
        Column *c = g_park_old;
        park_unlink(c);
        col_free(c);
    }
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
    if (b->id == ID_LEAVES || b->id == ID_LEAVES2 || (b->flags & BF_LEAVES)) return leaves_fancy_now() ? LAYER_CUTOUT_MIPPED : LAYER_SOLID;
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
        for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
        job_free(j);
        j = n;
    }
    g_done_head = g_done_tail = NULL;
    world_free_unreferenced_chunks();   /* drained above: no worker can be holding or traversing a chunk */
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column *c = g_cols[i];
        while (c) { Column *n = c->next; col_free(c); c = n; }
        g_cols[i] = NULL;
    }
    park_flush();
    pf_reset();
    far_clear();
    g_mesh_bytes = 0;   /* nothing is left to hold any */
    g_pf_inflight = 0;  /* and no build is in flight */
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
    park_flush();   /* parked meshes made with the old settings or the old atlas would be wrong, not just old */
    pf_reset();
    g_fw_running = 0;   /* the far walk starts again from the eye (its result is still drawn until it is done) */
    g_fw_dirty = 1;
}

void chunks_parked(int *columns, long long *bytes) {
    if (columns) *columns = g_parked_n;
    if (bytes) *bytes = g_parked_bytes;
}

/* memprofile.h: a change of profile in the settings screen. Low drops the CPU copies the live columns hold now
 * rather than as each section is next rebuilt; anything but high frees the parked columns. Leaving low brings the
 * copies back one rebuild at a time (a region whose copies went keeps repacking on the GPU, which is as correct). */
void chunks_memory_profile_changed(void) {
    thread_guard_client_only("chunks_memory_profile_changed");
    if (!memp_park_columns()) park_flush();
    pf_reset();
    if (!memp_keep_mesh_copies())
        for (int i = 0; i < COL_BUCKETS; i++)
            for (Column *c = g_cols[i]; c; c = c->next)
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++)
                    for (int l = 0; l < LAYER_COUNT; l++)
                        if (!c->sec[sy].queued) mesh_drop_cpu(c, &c->sec[sy], l);
    memp_heap_trim_soon();
}

void chunks_mark_dirty(int x0, int y0, int z0, int x1, int y1, int z1) {
    thread_guard_client_only("chunks_mark_dirty");
    g_fw_dirty = 1;   /* the far walk looks again once the one under way is done (far ring only) */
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
static SC_THREAD_LOCAL void *t_rc_scratch[4];
static SC_THREAD_LOCAL size_t t_rc_scratch_cap[4];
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
    int lite = g_leaves_lite_any && t_leaves_lite;   /* the far ring's reduced detail (batcher_main sets it) */
    ChunkSection *cs = ch ? ch->sections[sy] : NULL;
    int ox = cx * 16, oy = sy * 16, oz = cz * 16;
    int smooth = g_set.smooth_lighting > 0;
    if (cs && cs->block_ref_count > 0) {
        /* the section and the two blocks around it, read once (world.h, WorldSectionCache); one per thread */
        static SC_THREAD_LOCAL WorldSectionCache *tls_cache;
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
                    if (lite && (b->material == &MAT_PLANTS || b->material == &MAT_VINE) && !blk_full_cube(s)) continue;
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
    sec->lite = (uint8_t)lite;
    /* Chunk.dirty_sections is the game thread's: it is cleared where the build is started, not here, so a change
     * that lands while a batcher thread is working still queues another pass. */
    return quads;
}

/* ---- the staging ring ----------------------------------------------------------------------------------------
 * Where the GL has buffer storage (GL 4.4: glBufferStorage, a mapping that stays, fences), the batcher threads write
 * a finished build's vertices (mesh_pack) straight into a buffer object of 32 MB that is mapped for good, and the
 * game thread's upload is a glCopyBufferSubData from there into the section's place in its region buffer: the GPU
 * moves the bytes, and the game thread neither converts them nor hands the driver a copy to take (glBufferSubData).
 * The bytes are the same; vanilla's upload budget still counts sections, as before.
 *
 * Space is handed out in order around the ring (ring_alloc, under its own lock, on the batcher threads) and given
 * back in the same order: a record is free once its build was thrown away, or once it was copied (collect_one) and
 * the fence chunks_update puts after that frame's copies has passed - the GPU has read it. A build that finds the
 * ring full, or more records out than the table holds, takes the heap as before, so a full ring costs nothing but
 * the copy it would have saved. The switch "stagering" (SC_GLOFF=stagering) turns it off for new builds. */
#define RING_RECS 4096
typedef struct RingRec { long long start, end; int state, frame; } RingRec;   /* state: 0 out, 1 copied, 2 done */
static ScMutex g_ring_lock;
static int g_ring_on = 1;
static RingRec g_ring_rec[RING_RECS];
static int g_ring_rh, g_ring_rt;          /* records: next to hand out, oldest not yet free (both count up) */
static long long g_ring_head, g_ring_tail; /* bytes: next to hand out, oldest not yet free (both count up) */
static int g_ring_frame, g_ring_copied;   /* chunks_update's count; the frame copied something */
#define RING_FENCES 8
static ScSync g_ring_fence[RING_FENCES];
static int g_ring_fence_frame[RING_FENCES], g_ring_nf, g_ring_done_frame = -1;

/* glBufferStorage, glMapBufferRange and the fences, where the GL is 4.4 (or has ARB_buffer_storage and ARB_sync) */
static void persist_init(void) {
    const GlCaps *caps = gl_caps();
    int v = caps->version;
    int storage = v >= 44 || gl_has_extension("GL_ARB_buffer_storage");
    int sync = v >= 32 || gl_has_extension("GL_ARB_sync");
    int map = v >= 30 || gl_has_extension("GL_ARB_map_buffer_range");
    if (!g_vbo_ok || !storage || !sync || !map) return;
    p_buffer_storage = (PFNBufferStorage)(uintptr_t)plat_gl_proc("glBufferStorage");
    p_map_buffer_range = (PFNMapBufferRange)(uintptr_t)plat_gl_proc("glMapBufferRange");
    p_fence_sync = (PFNFenceSync)(uintptr_t)plat_gl_proc("glFenceSync");
    p_client_wait_sync = (PFNClientWaitSync)(uintptr_t)plat_gl_proc("glClientWaitSync");
    p_delete_sync = (PFNDeleteSync)(uintptr_t)plat_gl_proc("glDeleteSync");
    g_persist_ok = p_buffer_storage && p_map_buffer_range && p_fence_sync && p_client_wait_sync && p_delete_sync &&
                   p_copy_buffer_sub_data;
}

static void ring_init(void) {
    if (!g_persist_ok || !g_gv_direct) return;
    p_gen_buffers(1, &g_ring_buf);
    p_bind_buffer(SC_COPY_READ_BUFFER, g_ring_buf);
    p_buffer_storage(SC_COPY_READ_BUFFER, (ptrdiff_t)RING_BYTES, NULL,
                     SC_MAP_WRITE_BIT | SC_MAP_PERSISTENT_BIT | SC_MAP_COHERENT_BIT);
    uint8_t *map = p_map_buffer_range(SC_COPY_READ_BUFFER, 0, (ptrdiff_t)RING_BYTES,
                                      SC_MAP_WRITE_BIT | SC_MAP_PERSISTENT_BIT | SC_MAP_COHERENT_BIT);
    p_bind_buffer(SC_COPY_READ_BUFFER, 0);
    if (!map) { p_delete_buffers(1, &g_ring_buf); g_ring_buf = 0; return; }
    glx_register("stagering", &g_ring_on);
    g_ring_map = map;   /* last: the batcher threads read it to decide whether there is a ring */
    log_info("chunks: meshes staged by the batcher threads in a persistently mapped %d MB ring", (int)(RING_BYTES >> 20));
}

/* batcher threads: `bytes` of the ring, or NULL; *rec is the record to hand back (ring_done), -1 with NULL */
static uint8_t *ring_alloc(size_t bytes, int *rec) {
    *rec = -1;
    if (!g_ring_map || !g_ring_on || bytes > RING_BYTES / 4) return NULL;
    sc_mutex_lock(&g_ring_lock);
    uint8_t *p = NULL;
    long long start = g_ring_head;
    size_t off = (size_t)(start % (long long)RING_BYTES);
    if (off + bytes > RING_BYTES) start += (long long)(RING_BYTES - off);   /* never across the end */
    if (g_ring_rh - g_ring_rt < RING_RECS && start + (long long)bytes - g_ring_tail <= (long long)RING_BYTES) {
        RingRec *r = &g_ring_rec[g_ring_rh % RING_RECS];
        r->start = start; r->end = start + (long long)bytes; r->state = 0; r->frame = 0;
        *rec = g_ring_rh++;
        g_ring_head = r->end;
        p = g_ring_map + (size_t)(start % (long long)RING_BYTES);
    }
    sc_mutex_unlock(&g_ring_lock);
    return p;
}

/* game thread: a record's bytes were copied this frame (copied 1), or are not wanted (0) */
static void ring_done(int rec, int copied) {
    sc_mutex_lock(&g_ring_lock);
    RingRec *r = &g_ring_rec[rec % RING_RECS];
    if (r->state == 0) {
        r->state = copied ? 1 : 2;
        r->frame = g_ring_frame;
    }
    sc_mutex_unlock(&g_ring_lock);
    if (copied) g_ring_copied = 1;
}

/* game thread, once a frame (chunks_update): a fence after the last frame's copies, and the records whose copies
 * have been done given back, oldest first */
static void ring_frame(void) {
    if (!g_ring_map) return;
    if (g_ring_copied) {
        if (g_ring_nf == RING_FENCES) {   /* the GPU is that far behind: wait for the oldest */
            p_client_wait_sync(g_ring_fence[0], SC_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
        }
        if (g_ring_nf < RING_FENCES) {
            g_ring_fence[g_ring_nf] = p_fence_sync(SC_SYNC_GPU_COMMANDS_COMPLETE, 0);
            g_ring_fence_frame[g_ring_nf++] = g_ring_frame;
        }
        g_ring_copied = 0;
    }
    while (g_ring_nf) {
        GLenum st = p_client_wait_sync(g_ring_fence[0], 0, 0);
        if (st != SC_ALREADY_SIGNALED && st != SC_CONDITION_SATISFIED) break;
        p_delete_sync(g_ring_fence[0]);
        g_ring_done_frame = g_ring_fence_frame[0];
        memmove(g_ring_fence, g_ring_fence + 1, sizeof g_ring_fence[0] * (size_t)(g_ring_nf - 1));
        memmove(g_ring_fence_frame, g_ring_fence_frame + 1, sizeof g_ring_fence_frame[0] * (size_t)(g_ring_nf - 1));
        g_ring_nf--;
    }
    g_ring_frame++;
    sc_mutex_lock(&g_ring_lock);
    while (g_ring_rt < g_ring_rh) {
        const RingRec *r = &g_ring_rec[g_ring_rt % RING_RECS];
        if (r->state == 0 || (r->state == 1 && r->frame > g_ring_done_frame)) break;
        g_ring_rt++;
    }
    g_ring_tail = g_ring_rt < g_ring_rh ? g_ring_rec[g_ring_rt % RING_RECS].start : g_ring_head;
    sc_mutex_unlock(&g_ring_lock);
}

/* The finished build's layers in the region buffers' format (mesh_pack), on the batcher thread that built them, so
 * that collect_one's upload is a glBufferSubData of these and nothing more. g_gv_direct and the format are decided
 * in vbo_init, before the first build is queued, and never change. */
static void job_pack(BuildJob *j) {
    j->ring_rec = -1;
    if (!g_gv_direct) return;
    size_t at[LAYER_COUNT], total = 0, vs = gv_size();
    for (int l = 0; l < LAYER_COUNT; l++) {
        const RMesh *m = &j->out.layer[l];
        at[l] = total;
        if (m->count && (l != LAYER_TRANSLUCENT || translucent_vbo())) total += vs * (size_t)m->count;
    }
    if (!total) return;
    /* the staging ring where there is one with room; the heap otherwise */
    uint8_t *ring = ring_alloc(total, &j->ring_rec);
    for (int l = 0; l < LAYER_COUNT; l++) {
        const RMesh *m = &j->out.layer[l];
        if (!m->count || (l == LAYER_TRANSLUCENT && !translucent_vbo())) continue;
        j->gpu[l] = ring ? ring + at[l] : xmalloc(vs * (size_t)m->count);
        mesh_pack(m, j->cx, j->sy, j->cz, 0, j->gpu[l]);
    }
}

static void job_free(BuildJob *j) {
    for (int l = 0; l < LAYER_COUNT; l++) {
        rmesh_free(&j->out.layer[l]);
        if (j->ring_rec < 0) free(j->gpu[l]);
    }
    if (j->ring_rec >= 0) ring_done(j->ring_rec, 0);   /* not copied (or copied and noted): its place comes back */
    free(j);
}

/* ---- the batcher's threads ---- */

static void batcher_main(void *arg) {
    (void)arg;
    for (;;) {
        sc_mutex_lock(&g_q_lock);
        while (!g_todo_head && !g_pool_quit) sc_cond_wait(&g_q_cond, &g_q_lock);
        if (g_pool_quit) { sc_mutex_unlock(&g_q_lock); break; }
        BuildJob *j = g_todo_head;
        g_todo_head = j->next;
        if (!g_todo_head) g_todo_tail = NULL;
        g_todo_count--;
        g_running++;
        sc_mutex_unlock(&g_q_lock);

        j->next = NULL;
        /* Everything below reads the world through this ChunkCache and never touches the chunk hash. */
        WorldChunkView view;
        view.cx0 = j->cx - 1;
        view.cz0 = j->cz - 1;
        memcpy(view.c, j->refs, sizeof view.c);
        world_chunk_view_begin(&view);
        uint64_t mt0 = g_meshlog > 0 ? thread_cpu_ticks() : 0;
        t_leaves_lite = j->lite;
        j->quads = build_section(g_w, &j->out, j->refs[4], j->cx, j->sy, j->cz, j->cam_x, j->cam_y, j->cam_z);
        t_leaves_lite = 0;
        uint64_t mt1 = g_meshlog > 0 ? thread_cpu_ticks() : 0;
        world_chunk_view_end();
        job_pack(j);

        sc_mutex_lock(&g_q_lock);
        if (g_meshlog > 0) meshlog_add(mt1 - mt0, j->quads);
        if (g_done_tail) g_done_tail->next = j; else g_done_head = j;
        g_done_tail = j;
        g_running--;
        sc_cond_broadcast(&g_q_cond);
        sc_mutex_unlock(&g_q_lock);
    }
}

static void pool_start(void) {
    if (g_pool_ready) return;
    if (g_meshlog < 0) g_meshlog = getenv("SC_MESHLOG") != NULL;   /* read here, before any worker exists */
    sc_mutex_init(&g_q_lock);
    sc_mutex_init(&g_ring_lock);      /* before ring_init can hand the batcher threads a ring */
    sc_cond_init(&g_q_cond);
    g_pool_ready = 1;
    /* Vanilla takes clamp(availableProcessors, 1, maxMemory-derived cap) batcher threads, typically one per core.
     * One fewer than the cores here, capped, so the game thread and the chunk writer keep a core of their own. */
    int n = sc_cpu_count() - 1;
    if (n < 1) n = 1;
    n = ultra_builder_threads(n);   /* UltraFPS "Chunk Builders" */
    if (n > MAX_WORKERS) n = MAX_WORKERS;
    for (int i = 0; i < n; i++) {
        ScThread t;
        if (!sc_thread_start(&t, batcher_main, NULL)) break;
#ifdef _WIN32
        /* Below the game thread, so a busy batcher cannot take its core for a scheduler quantum (15+ ms on Windows)
         * in the middle of a frame; the builds still get every cycle the game thread leaves idle. That is the game
         * thread above normal and the batchers at normal (util.h, thread_priority_raised); in the earlier scheme
         * (SC_THREAD_PRIORITY=0) the batchers below normal, unless SC_BATCHER_NORMAL_PRIORITY is set. The handle is
         * kept (the threads run for the rest of the process) for pool_drain to raise lowered ones while it waits. */
        g_low_priority = !thread_priority_raised() && !getenv("SC_BATCHER_NORMAL_PRIORITY");
        if (g_low_priority) SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
        g_worker_handles[g_workers] = t;
#else
        sc_thread_detach(&t);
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
    sc_mutex_lock(&g_q_lock);
    BuildJob *j = g_todo_head;
    g_todo_head = g_todo_tail = NULL;
    g_todo_count = 0;
    sc_mutex_unlock(&g_q_lock);
    while (j) {
        BuildJob *n = j->next;
        Column *col = col_find(j->cx, j->cz);
        if (j->prefetch) g_pf_inflight--;
        if (col) {
            Section *s = &col->sec[j->sy];
            s->queued = 0;
            s->dirty = 1;                   /* the build job_new promised it never happened */
            col_mark(col, j->sy);
            col->in_flight--;
        }
        for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
        job_free(j);
        j = n;
    }
}

/* Waits for everything queued and running to finish and hands the results back, so nothing is left holding a chunk
 * or a column. The caller drains g_done_head afterwards. */
static void pool_drain(void) {
    if (!g_pool_ready) return;
    sc_mutex_lock(&g_q_lock);
    int busy = g_todo_head || g_running;
    sc_mutex_unlock(&g_q_lock);
    if (!busy) return;
#ifdef _WIN32
    /* The game thread is about to wait for threads that run below its priority. On a machine whose cores are busy
     * with something else at normal priority they get no time at all until Windows' starvation boost, every few
     * seconds, lets them finish - so a reload or a world's unload waited seconds for one build. For the wait they
     * run at the game thread's priority. */
    if (g_low_priority)
        for (int i = 0; i < g_workers; i++) SetThreadPriority(g_worker_handles[i], THREAD_PRIORITY_NORMAL);
#endif
    sc_mutex_lock(&g_q_lock);
    while (g_todo_head || g_running) sc_cond_wait(&g_q_cond, &g_q_lock);
    sc_mutex_unlock(&g_q_lock);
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

typedef struct Cand { int cx, sy, cz; double d2; int walk_idx; } Cand;
static int cmp_cand_walk(const void *a, const void *b) {
    int x = ((const Cand *)a)->walk_idx, y = ((const Cand *)b)->walk_idx;
    return x < y ? -1 : x > y;
}
static int cmp_cand(const void *a, const void *b) {
    double da = ((const Cand *)a)->d2, db = ((const Cand *)b)->d2;
    return da < db ? -1 : da > db ? 1 : 0;
}

/* The last walk's sections by column, for chunks_update's candidate scan: one WalkCol for every column the walk
 * reached, in the order it first reached them, with a bit for each of its sections in renderInfos and, beside it,
 * each one's place there. setupTerrain's rebuild loop runs over renderInfos every frame and finds nothing nearly
 * every time; asked section by section that is two hash look-ups and a Section read per entry - some 20 000 of
 * them at render distance 32, a millisecond a frame. Asked column by column it is two look-ups and a mask test per
 * column, and only the sections the column's masks put forward are read at all (see chunks_update).
 *
 * Built on demand, from g_walk itself, the first time it is asked for after the walk changed - so it can never
 * describe a different renderInfos from the one the scan would otherwise have read. Returns 0, and the scan reads
 * renderInfos entry by entry as before, if the walk holds anything the grouping cannot represent exactly (an entry
 * outside the walk's own window, or the same section twice). */
typedef struct WalkCol { int cx, cz; uint16_t mask; } WalkCol;
static WalkCol *g_wc;
static int *g_wc_idx;                       /* [k * 16 + sy]: the walk index of g_wc[k]'s section sy */
static int g_wc_n, g_wc_cap;
static int *g_wc_slot, *g_wc_stamp, g_wc_cells, g_wc_gen;   /* per cell of the window: its WalkCol, when stamped */
static int g_wc_walk_no = -1, g_wc_walk_n = -1, g_wc_ok;

static int walk_columns(void) {
    if (g_wc_walk_no == g_walk_no && g_wc_walk_n == g_walk_n) return g_wc_ok;
    g_wc_walk_no = g_walk_no;
    g_wc_walk_n = g_walk_n;
    g_wc_n = 0;
    g_wc_ok = 0;
    if (g_walk_r <= 0) return 0;
    int side = 2 * g_walk_r + 1;
    if (side * side > g_wc_cells) {
        free(g_wc_slot);
        free(g_wc_stamp);
        g_wc_cells = side * side;
        g_wc_slot = xmalloc(sizeof(int) * (size_t)g_wc_cells);
        g_wc_stamp = xcalloc((size_t)g_wc_cells, sizeof(int));
        g_wc_gen = 0;
    }
    g_wc_gen++;
    for (int i = 0; i < g_walk_n; i++) {
        const Walk *w = &g_walk[i];
        int dx = w->cx - g_walk_ccx + g_walk_r, dz = w->cz - g_walk_ccz + g_walk_r;
        if (dx < 0 || dz < 0 || dx >= side || dz >= side || w->sy < 0 || w->sy >= CHUNK_SECTIONS) return 0;
        int cell = dz * side + dx;
        if (g_wc_stamp[cell] != g_wc_gen) {
            g_wc_stamp[cell] = g_wc_gen;
            if (g_wc_n == g_wc_cap) {
                g_wc_cap = g_wc_cap ? g_wc_cap * 2 : 1024;
                g_wc = xrealloc(g_wc, sizeof *g_wc * (size_t)g_wc_cap);
                g_wc_idx = xrealloc(g_wc_idx, sizeof(int) * CHUNK_SECTIONS * (size_t)g_wc_cap);
            }
            g_wc_slot[cell] = g_wc_n;
            g_wc[g_wc_n].cx = w->cx;
            g_wc[g_wc_n].cz = w->cz;
            g_wc[g_wc_n].mask = 0;
            g_wc_n++;
        }
        int k = g_wc_slot[cell];
        uint16_t bit = (uint16_t)(1u << w->sy);
        if (g_wc[k].mask & bit) return 0;
        g_wc[k].mask = (uint16_t)(g_wc[k].mask | bit);
        g_wc_idx[k * CHUNK_SECTIONS + w->sy] = i;
    }
    g_wc_ok = 1;
    return 1;
}

/* ChunkRenderWorker.processTask: a section more than 24 blocks from the player (its centre against
 * new BlockPos(mc.player), squared distance over 576) is only compiled once the four chunks beside its column are
 * there (isChunkExisting: not the empty chunk); nearer ones are compiled whatever is loaded around them, an unloaded
 * neighbour reading as air through the ChunkCache. g_player_block is the player's block, set by chunks_update. */
static int g_player_block[3];
/* what chunks_update's walk scan last ran with, and whether it found nothing */
static int g_scan_none, g_scan_walk_no, g_scan_walk_n, g_scan_block[3];
static unsigned g_scan_col_gen, g_scan_sec_gen;
static uint64_t g_scan_epoch;
static uint32_t g_scan_dirty;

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
    if (j->prefetch) g_pf_inflight--;
    if (col) {
        Section *s = &col->sec[j->sy];
        long long before = sec_bytes(s);
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&s->layer[l]);
        int off[LAYER_COUNT], cnt[LAYER_COUNT];   /* the arena places are kept, and reused when the size fits */
        memcpy(off, s->arena_off, sizeof off);
        memcpy(cnt, s->arena_cnt, sizeof cnt);
        int walked = s->walked, walk_idx = s->walk_idx;
        uint8_t dirty = s->dirty;           /* a block changed while the batcher was working on this section */
        *s = j->out;                        /* meshes, face groups, vis, built = 1, dirty = 0 */
        g_rc_gen++;
        memcpy(s->arena_off, off, sizeof off);
        memcpy(s->arena_cnt, cnt, sizeof cnt);
        s->walked = walked;
        s->walk_idx = walk_idx;
        s->dirty = dirty;
        s->queued = 0;
        col_mark(col, j->sy);
        col->in_flight--;
        /* ChunkRenderDispatcher.uploadChunk: the upload is part of this time-limited step, not of drawing */
        for (int l = 0; l < LAYER_COUNT; l++) {
            if (!g_mt && s->layer[l].count) { recolour(&s->layer[l]); s->lm_rev[l] = g_lm_rev; }
            section_upload(col, j->sy, l, j->gpu[l]);
        }
        memset(j->out.layer, 0, sizeof j->out.layer);   /* the meshes are the section's now */
        if (j->ring_rec >= 0) {             /* copied: its ring space comes back once the GPU has done it */
            ring_done(j->ring_rec, 1);
            j->ring_rec = -1;
            memset(j->gpu, 0, sizeof j->gpu);
        }
        g_mesh_bytes += sec_bytes(s) - before;
        for (int l = 0; l < LAYER_COUNT; l++) mesh_drop_cpu(col, s, l);   /* which takes off what it frees */
        /* RenderGlobal: displayListEntitiesDirty |= runChunkUploads. A prefetched section the last walk did not reach
         * cannot change what the walk reaches - the walk only enters a section through ones it reached - so it does
         * not run the walk again: a walk a frame for every prefetched section is what made SC_MESH_FILL cost a
         * quarter of the frame rate. */
        if ((!j->prefetch && !j->far_walk) || s->walked == g_walk_no) g_walk_dirty = 1;
        g_pf_built++;
        g_fw_built++;                       /* the far walk can pass through it now */
        if (g_edit_pending) edit_built(j->cx, j->sy, j->cz);
    }
    for (int i = 0; i < 9; i++) world_chunk_render_ref(j->refs[i], -1);
    job_free(j);
}

/* RenderGlobal.updateChunks' first half, ChunkRenderDispatcher.runChunkUploads: take the meshes the batcher threads
 * finished and swap them into their sections. Returns how many were taken. */
static int collect_built(double budget_seconds, double t0) {
    int taken = 0;
    for (;;) {
        sc_mutex_lock(&g_q_lock);
        BuildJob *j = g_done_head;
        if (j) {
            g_done_head = j->next;
            if (!g_done_head) g_done_tail = NULL;
        }
        sc_mutex_unlock(&g_q_lock);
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
    j->ring_rec = -1;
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
/* The drop pass's chunks as a window around the camera's column: g_cg[(cz - z0) * side + (cx - x0)] is the chunk
 * of the column there, NULL where there is no column (or its chunk is gone, and the column with it). Valid while the
 * world's chunk set and the set of columns are both what they were at the drop pass (chunks_column_chunk) */
static Chunk **g_cg;
static int g_cg_cap, g_cg_side, g_cg_cx0, g_cg_cz0;
/* the last drop pass that ran (chunks_update), and what it ran with */
static int g_dp_no, g_dp_ccx, g_dp_ccz, g_dp_r, g_dp_held;
static uint64_t g_dp_epoch, g_dp_uepoch;
static unsigned g_dp_col_gen;
static uint64_t g_cg_epoch;
static unsigned g_cg_col_gen;

Chunk *chunks_column_chunk(const World *w, int cx, int cz, int *known) {
    *known = 0;
    if (!g_w || w != g_w || !g_cg_epoch || g_cg_epoch != g_w->chunk_set_epoch || g_cg_col_gen != g_col_gen) return NULL;
    int gx = cx - g_cg_cx0, gz = cz - g_cg_cz0;
    if (gx < 0 || gz < 0 || gx >= g_cg_side || gz >= g_cg_side) return NULL;
    *known = 1;
    return g_cg[gz * g_cg_side + gx];
}

/* SC_CHUNKUPD=0: chunks_update as it was before its shortcuts (the drop pass's cached chunk look-up and window, the
 * near list of rebuild_near), for measuring them out of one binary */
static int chunkupd_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_CHUNKUPD"); on = !(e && atoi(e) == 0); }
    return on;
}

/* rebuild_near's distance test depends on nothing but the walk entry and the eye's block, so the entries that pass
 * it are kept as a list, in renderInfos order, until the walk or that block changes: standing still, the loop over
 * every entry of renderInfos (a few thousand) becomes one over the dozen or so near the eye, with the same tests on
 * the same entries in the same order */
static int *g_near, g_near_n, g_near_cap, g_near_walk_no = -1, g_near_walk_n = -1;
static double g_near_e[3];

static int rebuild_near(double cam_x, double cam_y, double cam_z) {
    static int off = -1; if (off < 0) off = getenv("SC_NO_BUILD_NOW") != NULL; if (off) return 0;   /* getenv once */
    double ex = (double)floor_i(cam_x), ey = (double)floor_i(cam_y + g_eye_height), ez = (double)floor_i(cam_z);
    int built = 0;
    int listed = chunkupd_on();
    if (listed && (g_near_walk_no != g_walk_no || g_near_walk_n != g_walk_n || g_near_e[0] != ex || g_near_e[1] != ey ||
                   g_near_e[2] != ez)) {
        g_near_walk_no = g_walk_no; g_near_walk_n = g_walk_n;
        g_near_e[0] = ex; g_near_e[1] = ey; g_near_e[2] = ez;
        g_near_n = 0;
        for (int i = 0; i < g_walk_n; i++) {
            double dx = g_walk[i].cx * 16 + 8 - ex, dy = g_walk[i].sy * 16 + 8 - ey, dz = g_walk[i].cz * 16 + 8 - ez;
            if (dx * dx + dy * dy + dz * dz >= 768.0) continue;
            if (g_near_n == g_near_cap) { g_near_cap = g_near_cap ? g_near_cap * 2 : 64; g_near = xrealloc(g_near, sizeof(int) * (size_t)g_near_cap); }
            g_near[g_near_n++] = i;
        }
    }
    int n = listed ? g_near_n : g_walk_n;
    for (int k = 0; k < n; k++) {
        int i = listed ? g_near[k] : k;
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
    sc_mutex_lock(&g_q_lock);
    int depth = g_todo_count;
    sc_mutex_unlock(&g_q_lock);
    if (no_column) *no_column = nocol;
    if (unbuilt) *unbuilt = unb;
    if (in_flight) *in_flight = infl;
    if (queue_depth) *queue_depth = depth;
}

void chunks_update(double cam_x, double cam_y, double cam_z, double budget_seconds) {
    if (!g_w) return;
    pool_start();
    vbo_init();
    ring_frame();                   /* the staging ring's fences, once a frame */
    g_uploads_frame = 0;
    g_update_no++;
    g_timing.repacks = g_timing.repacks_cpu = 0;
    g_timing.u_upload = 0.0;
    double t0 = render_now_seconds();
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    g_frontier_ccx = ccx; g_frontier_ccz = ccz;
    if (r > FAR_NEAR) col_table_fit(r);  /* a mod's render distance past 32 (render_lod.h) */
    if (g_far_on != (r > FAR_NEAR)) { g_far_on = r > FAR_NEAR; far_clear(); }
    if (g_far_lite != g_far_lite_want) {   /* the far ring's detail changed: its sections are built again */
        g_far_lite = g_far_lite_want;
        if (g_far_lite) g_leaves_lite_any = 1;
        for (int i = 0; i < COL_BUCKETS; i++)
            for (Column *c = g_cols[i]; c; c = c->next)
                if (abs(c->cx - ccx) > FAR_NEAR || abs(c->cz - ccz) > FAR_NEAR)
                    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) { c->sec[sy].dirty = 1; col_mark(c, sy); }
        g_fw_dirty = 1;
    }

    g_player_block[0] = floor_i(cam_x); g_player_block[1] = floor_i(cam_y); g_player_block[2] = floor_i(cam_z);
    int taken = collect_built(budget_seconds, t0);
    taken += rebuild_near(cam_x, cam_y, cam_z);
    double tu1 = render_now_seconds();

    /* Chunks that were unloaded cannot be freed while a batcher thread might be walking the chunk hash, so they
     * wait for a moment when nothing is queued and nothing is running. That happens on its own within a frame or
     * two; if a long run of travel keeps the queue busy, stop and wait for it rather than let the list grow. */
    sc_mutex_lock(&g_q_lock);
    int idle = !g_todo_head && !g_running;
    sc_mutex_unlock(&g_q_lock);
    if (!idle && world_pending_free_count() > 256) { pool_drain(); idle = 1; }
    if (idle) world_free_unreferenced_chunks();
    double tu1b = render_now_seconds();

    /* drop meshes out of range; a column with a build in flight keeps its mesh until the result comes back */
    double drop_ms = 0.0;
    int dropped = 0;
    uint64_t epoch = chunkupd_on() ? g_w->chunk_set_epoch : 0;
    /* The pass finds exactly what it found last time while the camera's column and the distance are the same, the
     * world's chunk set is (epoch) and so is the set of columns (g_col_gen), and the last pass held no column back for
     * a build in flight: then every column it kept was in range with its chunk loaded, they still are, and the same
     * chunks would be looked up for them. So it is not run: the columns keep the chunk_now, update_no and the window
     * (g_cg) that pass gave them, and g_dp_no says which pass that was. A build queued since only adds to a column's
     * in_flight, which keeps a column, never drops one. (Part of the SC_CHUNKUPD=0 shortcuts.) */
    int dp_skip = epoch && g_dp_no && epoch == g_dp_epoch && g_col_gen == g_dp_col_gen && ccx == g_dp_ccx &&
                  ccz == g_dp_ccz && r == g_dp_r && !g_dp_held;
    /* The far ring: with tens of thousands of columns and chunks arriving every frame, the pass above would run every
     * frame. But a chunk arriving or a column being made cannot drop a column - only a chunk leaving, the camera's
     * column moving or the distance changing can, and a column held back for a build may go next time - so only those
     * run it; and a column's chunk_now then holds while no chunk has left the world (chunk_unload_epoch), so the pass
     * that does run asks the world only about the columns whose chunk may have gone. */
    uint64_t vepoch = epoch;
    if (g_far_on && epoch) {
        vepoch = g_w->chunk_unload_epoch ? g_w->chunk_unload_epoch : 1;
        if (!dp_skip && g_dp_no && vepoch == g_dp_uepoch && ccx == g_dp_ccx && ccz == g_dp_ccz && r == g_dp_r && !g_dp_held)
            dp_skip = 1;
    }
    if (!dp_skip) {
        int held = 0;
        if (epoch) {
            int side = 2 * (r + 1) + 1;
            if (side * side > g_cg_cap) { g_cg_cap = side * side; g_cg = xrealloc(g_cg, sizeof(Chunk *) * (size_t)g_cg_cap); }
            memset(g_cg, 0, sizeof(Chunk *) * (size_t)(side * side));
            g_cg_side = side; g_cg_cx0 = ccx - (r + 1); g_cg_cz0 = ccz - (r + 1);
        }
        g_cg_epoch = 0;
        for (int i = 0; i < COL_BUCKETS; i++) {
            Column **pp = &g_cols[i];
            while (*pp) {
                Column *c = *pp;
                Chunk *ch = NULL;
                held |= c->in_flight;
                if (!c->in_flight &&
                    (abs(c->cx - ccx) > r + 1 || abs(c->cz - ccz) > r + 1 ||
                     !(ch = epoch && c->chunk_epoch == vepoch ? c->chunk_now : world_get_chunk_if_loaded(g_w, c->cx, c->cz)))) {
                    *pp = c->next;
                    double td = render_now_seconds();
                    if (memp_park_columns() && col_any_built(c)) col_park(c);   /* memory profile: high */
                    else col_free(c);
                    drop_ms += render_now_seconds() - td;
                    dropped++;
                    g_walk_dirty = 1;               /* the last walk may point into this column */
                    continue;
                }
                c->chunk_now = ch;                  /* NULL: in flight, not asked */
                c->chunk_epoch = ch ? vepoch : 0;
                c->update_no = g_update_no;
                if (epoch) {
                    int gx = c->cx - g_cg_cx0, gz = c->cz - g_cg_cz0;
                    if (gx >= 0 && gz >= 0 && gx < g_cg_side && gz < g_cg_side)
                        g_cg[gz * g_cg_side + gx] = ch ? ch : world_get_chunk_if_loaded(g_w, c->cx, c->cz);
                }
                pp = &c->next;
            }
        }
        if (epoch) { g_cg_epoch = epoch; g_cg_col_gen = g_col_gen; }
        g_dp_no = g_update_no;
        g_dp_epoch = epoch; g_dp_col_gen = g_col_gen; g_dp_ccx = ccx; g_dp_ccz = ccz; g_dp_r = r; g_dp_held = held != 0;
        g_dp_uepoch = vepoch;
    }
    if (dropped) {
        g_pf_stamp++;                           /* the prefetch walk's column cache may point at one of them */
        memp_heap_trim_soon();                  /* memory profile: low */
    }
    if (g_parked_n) {
        /* Under pressure: a few columns a frame, more the further short, at some 200 KB a column. And when the
         * prefetch stopped for want of memory with sections still to build, the oldest parked columns make room for
         * it - the directions the camera can turn to now are worth more than a place the player left. */
        long long room = mesh_room();
        if (room < 0) park_evict(-room / 16 > 64LL * (200 << 10) ? 64 : 8 + (int)(-room / 16 / (200 << 10)), 0);
        else if (g_pf_starved) park_evict(8, 1);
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
    sc_mutex_lock(&g_q_lock);
    int queue_full = g_todo_count >= queue_max;
    sc_mutex_unlock(&g_q_lock);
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
         * simply skipped; the next walk will not produce it.
         *
         * The scan goes column by column (walk_columns). A section can only pass the two tests below if its bit is
         * in the column's todo (not queued, and unbuilt or dirty) or the world has marked it dirty and it is not
         * queued (qmask) - the same conjunction the in-range scan's column skip relies on - so only the sections
         * those masks put forward are read, and the tests themselves are then made exactly as before. The
         * candidates come out grouped by column; put back into renderInfos order they are the very list the
         * entry-by-entry loop builds, and so is what the distance sort makes of it. SC_COLMASK=0 restores that
         * loop. */
        /* The scan below found nothing last time, and nothing it reads has changed since: the walk (renderInfos), the
         * columns (g_col_gen), the sections' built, dirty and queued (g_sec_gen: col_mark is called wherever they
         * change), the chunks' dirty_sections (World.render_dirty_gen: bumped wherever one is set), the world's chunk
         * set (the neighbour test) and the player's block (its distance test). Then it would find nothing again: it is
         * not run. Most frames of a settled view are that - the scan's only finds are the sections at the edge of the
         * loaded world, which fail the neighbour test every frame. (Part of the SC_CHUNKUPD=0 shortcuts.) */
        uint64_t sepoch = g_w->chunk_set_epoch;
        int scan_skip = chunkupd_on() && g_scan_none && g_scan_walk_no == g_walk_no && g_scan_walk_n == g_walk_n &&
                        g_scan_col_gen == g_col_gen && g_scan_sec_gen == g_sec_gen && g_scan_epoch == sepoch &&
                        g_scan_dirty == g_w->render_dirty_gen && !memcmp(g_scan_block, g_player_block, sizeof g_scan_block);
        if (scan_skip) {
            /* nc stays 0 */
        } else if (col_mask_on() && walk_columns()) {
            for (int k = 0; k < g_wc_n; k++) {
                int cx = g_wc[k].cx, cz = g_wc[k].cz;
                Column *col = col_find(cx, cz);
                if (!col) continue;
                Chunk *ch = col->update_no == g_dp_no && col->chunk_now ? col->chunk_now
                                                                            : world_get_chunk_if_loaded(g_w, cx, cz);
                if (!ch) continue;
                uint16_t chd = 0;
                for (int sy = 0; sy < CHUNK_SECTIONS; sy++)
                    if (ch->dirty_sections[sy]) chd = (uint16_t)(chd | 1u << sy);
                unsigned take = g_wc[k].mask & (unsigned)(col->todo | (chd & (uint16_t)~col->qmask));
                while (take) {
                    int sy = sc_ctz(take);
                    take &= take - 1;
                    Section *sec = &col->sec[sy];
                    if (sec->queued) continue;
                    if (sec->built && !sec->dirty && !ch->dirty_sections[sy]) continue;
                    if (!section_neighbours_ok(g_w, cx, sy, cz)) continue;
                    if (nc == cand_cap) { cand_cap = cand_cap ? cand_cap * 2 : 1024; cands = xrealloc(cands, sizeof(Cand) * (size_t)cand_cap); }
                    double ex = cx * 16 + 8.0 - cam_x, ey = sy * 16 + 8.0 - cam_y, ez = cz * 16 + 8.0 - cam_z;
                    cands[nc].cx = cx; cands[nc].sy = sy; cands[nc].cz = cz; cands[nc].d2 = ex * ex + ey * ey + ez * ez;
                    cands[nc].walk_idx = g_wc_idx[k * CHUNK_SECTIONS + sy];
                    nc++;
                }
            }
            if (nc > 1) qsort(cands, (size_t)nc, sizeof(Cand), cmp_cand_walk);   /* walk indices are distinct */
            g_scan_none = nc == 0;
            g_scan_walk_no = g_walk_no; g_scan_walk_n = g_walk_n; g_scan_col_gen = g_col_gen; g_scan_sec_gen = g_sec_gen;
            g_scan_epoch = sepoch; g_scan_dirty = g_w->render_dirty_gen;
            memcpy(g_scan_block, g_player_block, sizeof g_scan_block);
        } else {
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
                cands[nc].walk_idx = i;
                nc++;
            }
        }
        nc_walk = nc;
    }
    /* what the portal views of the last frame reached unbuilt (chunks_portal_view), behind the walk's own */
    if (!queue_full && g_pv_cand_n) {
        for (int k = 0; k < g_pv_cand_n; k++) {
            int cx = g_pv_cand[k][0], sy = g_pv_cand[k][1], cz = g_pv_cand[k][2];
            Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
            Column *col = ch ? col_find(cx, cz) : NULL;
            if (!col) continue;
            Section *sec = &col->sec[sy];
            if (sec->queued || (sec->built && !sec->dirty && !sec->lite && !ch->dirty_sections[sy])) continue;
            if (!section_neighbours_ok(g_w, cx, sy, cz)) continue;
            if (nc == cand_cap) { cand_cap = cand_cap ? cand_cap * 2 : 1024; cands = xrealloc(cands, sizeof(Cand) * (size_t)cand_cap); }
            double ex = cx * 16 + 8.0 - cam_x, ey = sy * 16 + 8.0 - cam_y, ez = cz * 16 + 8.0 - cam_z;
            cands[nc].cx = cx; cands[nc].sy = sy; cands[nc].cz = cz; cands[nc].d2 = ex * ex + ey * ey + ez * ez;
            cands[nc].walk_idx = 1 << 30;
            nc++;
        }
    }
    g_pv_cand_n = 0;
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
        sc_mutex_lock(&g_q_lock);
        int depth = g_todo_count;
        sc_mutex_unlock(&g_q_lock);
        if (depth >= queue_max) break;

        Chunk *ch = world_get_chunk_if_loaded(g_w, cands[i].cx, cands[i].cz);
        if (!ch) continue;
        Column *col = col_get(cands[i].cx, cands[i].cz);
        Section *s = &col->sec[cands[i].sy];
        if (s->queued) continue;

        BuildJob *j = job_new(ch, col, cands[i].cx, cands[i].sy, cands[i].cz, cam_x, cam_y, cam_z);

        sc_mutex_lock(&g_q_lock);
        if (g_todo_tail) g_todo_tail->next = j; else g_todo_head = j;
        g_todo_tail = j;
        g_todo_count++;
        sc_cond_broadcast(&g_q_cond);
        sc_mutex_unlock(&g_q_lock);
        queued++;
    }
    /* memory profile: high - what the walk has not asked for, while it asks for nothing (the far walk is that already
     * past FAR_NEAR, for every direction: no prefetch walk beside it) */
    if (!queue_full && nc == 0 && rebuild_walk_only() && memp_mesh_prefetch() && !g_far_on)
        queued += prefetch_queue(cam_x, cam_y, cam_z, queue_max);
    /* the far ring: the far walk's slice of this frame, and its candidates in whatever room the queue has left */
    double tfar = 0.0;
    if (g_far_on) {
        tfar = render_now_seconds();
        far_update(cam_x, cam_y, cam_z);
        if (!queue_full) queued += fw_queue(cam_x, cam_y, cam_z, queue_max);
        tfar = render_now_seconds() - tfar;
    }
    (void)queued;
    g_stats.sections_built_last = taken;
    g_chunks_updated += taken;
    g_timing.update = render_now_seconds() - t0;
    g_timing.u_collect = tu1 - t0; g_timing.u_free = tu1b - tu1; g_timing.u_cols = tu2 - tu1b; g_timing.u_scan = tu3 - tu2;
    g_timing.u_drop = drop_ms; g_timing.dropped = dropped;
    g_timing.u_queue = render_now_seconds() - tu3;
    g_timing.walk = g_timing.list = g_timing.draw = 0;
    g_timing.walk += tfar;                  /* the far walk's slice counts as walking */
    g_timing.runs = g_timing.regions = 0;
    g_timing.uploads = g_uploads_frame;
    /* setupTerrain: displayListEntitiesDirty while chunksToUpdate is not empty. Only the walk's own candidates
     * count - vanilla has no others - or the fill below would rerun the walk every frame for sections it will
     * never reach. */
    if (nc_walk > 0 || queue_full) g_walk_dirty = 1;
    gpt_mark("update");   /* SC_GPUTIME: RenderGlobal.updateChunks, apart from the walk and the draws ("terrain") */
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
 * it but goes no further through it. Read from the walk entry's copies of the Section (walk_capture). */
static int section_passes(const Walk *w, int from, int to) {
    return w->s && w->built && (w->vis >> (from * 6 + to) & 1);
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

/* the Walk's copies of its Section (see Walk); a start section with no column has none: not built, no geometry */
static void walk_capture(Walk *w) {
    const Section *s = w->s;
    w->built = s && s->built;
    w->vis = s ? s->vis : 0;
    w->layers = 0;
    for (int l = 0; l < LAYER_COUNT; l++) {
        if (s && s->layer[l].count) w->layers = (uint8_t)(w->layers | 1u << l);
        w->arena_off[l] = s ? s->arena_off[l] : -1;
    }
}

static void walk_push(Column *c, int cx, int sy, int cz, int dirs, int from) {
    if (g_walk_n == g_walk_cap) {
        g_walk_cap = g_walk_cap ? g_walk_cap * 2 : 4096;
        g_walk = xrealloc(g_walk, sizeof *g_walk * (size_t)g_walk_cap);
    }
    Walk *w = &g_walk[g_walk_n++];
    w->s = c ? &c->sec[sy] : NULL;
    w->col = c;
    w->cx = cx; w->sy = sy; w->cz = cz; w->dirs = (uint8_t)dirs; w->from = (int8_t)from;
    /* The Section is not read here but when the walk comes to expand this entry (walk_settle), thousands of
     * entries later: asked for now, its first lines have arrived by then instead of being waited for. */
    if (w->s) {
        sc_prefetch(w->s, 1);
        sc_prefetch((const char *)w->s + 64, 1);
        sc_prefetch((const char *)w->s + 128, 1);
    }
}

/* An entry's Section joins renderInfos: its place there, and the copies the rest of the walk reads. setup_terrain
 * does this for every entry before anything reads either - the walk itself as it expands the entry, and only
 * after that the draw lists, the region sort and RenderGlobal.renderEntities' look-ups. */
static void walk_settle(Walk *w, int idx) {
    if (w->s && !g_pv_depth) {   /* a portal view's walk leaves the main walk's marks alone */
        w->s->walked = g_walk_no;
        w->s->walk_idx = idx;
        if (w->s->lite && !w->s->dirty) { w->s->dirty = 1; col_mark(w->col, w->sy); }   /* the far ring's: in full now */
    } else if (w->s && g_far_on) {
        w->col->fw_seen = g_pv_seen;   /* in the far ring no far walk may reach it: far_sweep keeps what a view shows */
    }
    walk_capture(w);
}

/* frustum_box_visible (render_util.c) operation for operation, so the answer is bit for bit the same; a copy only
 * so that the walk's innermost test - made for every section the walk steps into - is not a call into another
 * translation unit. */
static inline int section_box_visible(const Frustum *f, float x0, float y0, float z0, float x1, float y1, float z1) {
    for (int i = 0; i < 6; i++) {
        const float *p = f->p[i];
        float x = p[0] >= 0.0f ? x1 : x0, y = p[1] >= 0.0f ? y1 : y0, z = p[2] >= 0.0f ? z1 : z0;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) return 0;
    }
    return 1;
}

static int section_in_frustum(const Frustum *f, int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    if (!f) return 1;
    float x0 = (float)(cx * 16 - cam_x), y0 = (float)(sy * 16 - cam_y), z0 = (float)(cz * 16 - cam_z);
    return section_box_visible(f, x0, y0, z0, x0 + 16.0f, y0 + 16.0f, z0 + 16.0f);
}

/* The opaque layers' draw lists grouped by region, regions in the order the walk first reached them and sections
 * in walk order within each: g_rg_idx[l][g_rg_start[l][i] .. g_rg_start[l][i + 1]) are region g_rg[l][i]'s. */
static Region **g_rg[LAYER_COUNT];
static int *g_rg_start[LAYER_COUNT], *g_rg_idx[LAYER_COUNT], g_rg_n[LAYER_COUNT], g_rg_cap[LAYER_COUNT], g_rg_idx_cap[LAYER_COUNT];
/* What the opaque layers' draw loop reads of each entry, in g_rg_idx's order: the walk entries' first fields copied
 * out, so that the loop reads them in sequence instead of one renderInfos entry at a random place for each section
 * (it runs every frame; the grouping only when the walk does). The same values, read in the same order. */
typedef struct DrawEnt { Section *s; struct Column *col; int cx, sy, cz; } DrawEnt;
static DrawEnt *g_rg_ent[LAYER_COUNT];
static int g_rg_ent_cap[LAYER_COUNT];

/* ---- draw batching ----------------------------------------------------------------------------------------
 * The back-facing quad groups (see the grouping section) were built for a software rasteriser, where every quad
 * not submitted is fill not paid for. On a hardware driver the balance is the other way round: the groups split
 * what would be one contiguous range per section into three or four, and the whole of a render distance 24 frame
 * is then some five thousand draws inside one glMultiDrawArrays call per region - about a microsecond each in
 * the test machine's driver, which measured out as most of the frame's CPU render time.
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

/* A draw list entry with its sort key beside it: the comparison reads the pair it is handed instead of going
 * through renderInfos to a Section for every comparison of the sort. The key is the arena offset, and a start
 * section with no mesh yet sorts first. qsort's permutation depends only on what the comparisons answer, and
 * these answer exactly what comparing the Sections' offsets did, so the order is the same. */
typedef struct ArenaKey { int key, idx; } ArenaKey;
static int cmp_arena_key(const void *a, const void *b) {
    int x = ((const ArenaKey *)a)->key, y = ((const ArenaKey *)b)->key;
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
        static ArenaKey *keys;
        static int keys_cap;
        if (keys_cap < n) { keys_cap = n + 1024; keys = xrealloc(keys, sizeof *keys * (size_t)keys_cap); }
        for (int i = 0; i < n; i++) {
            keys[i].key = g_walk[g_rg_idx[l][i]].arena_off[l];   /* walk_capture: -1 with no Section */
            keys[i].idx = g_rg_idx[l][i];
        }
        for (int i = 0; i < nr; i++)
            qsort(keys + g_rg_start[l][i], (size_t)(g_rg_start[l][i + 1] - g_rg_start[l][i]), sizeof *keys,
                  cmp_arena_key);
        for (int i = 0; i < n; i++) g_rg_idx[l][i] = keys[i].idx;
    }
    if (g_rg_ent_cap[l] < n) { g_rg_ent_cap[l] = n + 1024; g_rg_ent[l] = xrealloc(g_rg_ent[l], sizeof(DrawEnt) * (size_t)g_rg_ent_cap[l]); }
    for (int i = 0; i < n; i++) {
        const Walk *w = &g_walk[g_rg_idx[l][i]];
        DrawEnt *d = &g_rg_ent[l][i];
        d->s = w->s; d->col = w->col; d->cx = w->cx; d->sy = w->sy; d->cz = w->cz;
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
        const Walk *w = &g_walk[i];
        if (!w->s) continue;
        int any = 0;
        for (int l = 0; l < LAYER_COUNT; l++) {
            if (!(w->layers >> l & 1)) continue;    /* s->layer[l].count == 0 */
            any = 1;
            if (n[l] == g_list_cap[l]) {
                g_list_cap[l] = g_list_cap[l] ? g_list_cap[l] * 2 : 1024;
                g_list[l] = xrealloc(g_list[l], sizeof(int) * (size_t)g_list_cap[l]);
            }
            g_list[l][n[l]++] = i;
        }
        if (any && w->built) drawn++;          /* != CompiledChunk.DUMMY && !isEmpty() */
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
    for (int i = 0; i < n; i++) walk_capture(&g_walk[i]);   /* as the walk would have reached them */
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
/* ======================================================================== portal views (render_portal.c)
 * The view through a seamless portal is the world drawn from another camera, inside the portal's outline, before the
 * frame's own view (render_portal.c; the manual's rendering chapter, "Portals"). It needs a renderInfos of its own:
 * the walk from the remote camera, which may stand inside a wall behind the exit, so it starts from the sections the
 * exit lies in instead of the eye's, and it does without the VisGraph (renderChunksMany off), since what the exit
 * opens onto need not connect to anything the remote eye's section connects to. That walk must not disturb the main
 * view's: everything a walk leaves behind - renderInfos, the draw lists, the region grouping - is swapped out while
 * a portal view is on (chunks_portal_view) and back afterwards, so the main view's walk, its cache in
 * chunks_draw_layer and chunks_update's rebuild scan see exactly what they saw before. The walk does not mark the
 * Sections either (Section.walked stays the main walk's). What a portal view reached unbuilt is handed to the next
 * chunks_update as extra candidates (g_pv_cand), behind the main walk's own. Nothing here runs without a portal. */
typedef struct WalkSlot {
    Walk *walk; int walk_cap, walk_n, walk_no, ccx, ccz, r, dirty, visible;
    int *list[LAYER_COUNT], list_cap[LAYER_COUNT], list_n[LAYER_COUNT];
    Region **rg[LAYER_COUNT];
    int *rg_start[LAYER_COUNT], *rg_idx[LAYER_COUNT], rg_n[LAYER_COUNT], rg_cap[LAYER_COUNT], rg_idx_cap[LAYER_COUNT];
    DrawEnt *rg_ent[LAYER_COUNT];
    int rg_ent_cap[LAYER_COUNT];
} WalkSlot;
static WalkSlot g_ws_main, g_ws_portal = {.walk_no = -2000000000};

static void ws_save(WalkSlot *w) {
    w->walk = g_walk; w->walk_cap = g_walk_cap; w->walk_n = g_walk_n; w->walk_no = g_walk_no;
    w->ccx = g_walk_ccx; w->ccz = g_walk_ccz; w->r = g_walk_r; w->dirty = g_walk_dirty; w->visible = g_stats.sections_visible;
    for (int l = 0; l < LAYER_COUNT; l++) {
        w->list[l] = g_list[l]; w->list_cap[l] = g_list_cap[l]; w->list_n[l] = g_list_n[l];
        w->rg[l] = g_rg[l]; w->rg_start[l] = g_rg_start[l]; w->rg_idx[l] = g_rg_idx[l]; w->rg_n[l] = g_rg_n[l];
        w->rg_cap[l] = g_rg_cap[l]; w->rg_idx_cap[l] = g_rg_idx_cap[l]; w->rg_ent[l] = g_rg_ent[l]; w->rg_ent_cap[l] = g_rg_ent_cap[l];
    }
}
static void ws_load(const WalkSlot *w) {
    g_walk = w->walk; g_walk_cap = w->walk_cap; g_walk_n = w->walk_n; g_walk_no = w->walk_no;
    g_walk_ccx = w->ccx; g_walk_ccz = w->ccz; g_walk_r = w->r; g_walk_dirty = w->dirty; g_stats.sections_visible = w->visible;
    for (int l = 0; l < LAYER_COUNT; l++) {
        g_list[l] = w->list[l]; g_list_cap[l] = w->list_cap[l]; g_list_n[l] = w->list_n[l];
        g_rg[l] = w->rg[l]; g_rg_start[l] = w->rg_start[l]; g_rg_idx[l] = w->rg_idx[l]; g_rg_n[l] = w->rg_n[l];
        g_rg_cap[l] = w->rg_cap[l]; g_rg_idx_cap[l] = w->rg_idx_cap[l]; g_rg_ent[l] = w->rg_ent[l]; g_rg_ent_cap[l] = w->rg_ent_cap[l];
    }
}

void chunks_portal_view(const int (*seeds)[3], int n) {
    if (n > 0) {
        if (g_pv_depth++ == 0) { ws_save(&g_ws_main); ws_load(&g_ws_portal); }
        if (n > PV_SEEDS) n = PV_SEEDS;
        memcpy(g_pv_seed, seeds, sizeof g_pv_seed[0] * (size_t)n);
        g_pv_seeds = n;
    } else if (g_pv_depth > 0 && --g_pv_depth == 0) {
        ws_save(&g_ws_portal);
        ws_load(&g_ws_main);
        g_pv_seeds = 0;
    }
}

int chunks_portal_view_active(void) { return g_pv_depth > 0; }

/* the end of a portal view's walk: what it reached unbuilt or dirty, for chunks_update */
static void pv_collect(void) {
    for (int i = 0; i < g_walk_n && g_pv_cand_n < PV_CANDS; i++) {
        const Walk *w = &g_walk[i];
        if (w->s && w->s->built && !w->s->dirty && !w->s->lite) {   /* (lite: the far ring's, in full this near) */
            Chunk *ch = world_get_chunk_if_loaded(g_w, w->cx, w->cz);
            if (!ch || !ch->dirty_sections[w->sy]) continue;   /* built, and the world has not changed it since */
        }
        /* what cannot be built yet (the edge of the loaded chunks) takes no place from what can */
        if (!section_neighbours_ok(g_w, w->cx, w->sy, w->cz)) continue;
        int k = 0;
        while (k < g_pv_cand_n && !(g_pv_cand[k][0] == w->cx && g_pv_cand[k][1] == w->sy && g_pv_cand[k][2] == w->cz)) k++;
        if (k < g_pv_cand_n) continue;
        g_pv_cand[k][0] = w->cx; g_pv_cand[k][1] = w->sy; g_pv_cand[k][2] = w->cz;
        g_pv_cand_n++;
    }
}

static void setup_terrain(double cam_x, double cam_y, double cam_z, const Frustum *f) {
    static int occlusion = -1;
    if (occlusion < 0) occlusion = getenv("SC_NO_OCCLUSION") == NULL;
    g_frame_no++;
    g_walk_no++;
    g_walk_n = 0;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    if (r > FAR_NEAR) r = FAR_NEAR;   /* a mod's render distance past 32: the far walk has the rest (far ring) */
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
    g_walk_ccx = ccx; g_walk_ccz = ccz; g_walk_r = r;
    int many = occlusion;       /* Minecraft.renderChunksMany */
    int expand = 1;
    /* The columns the walk steps into, looked up once per walk per column instead of once per step (six a
     * section, each a hash chain walk) - ViewFrustum's array, built as the walk reaches it. col_reach cannot
     * answer differently twice in one walk: nothing loads, unloads or frees a column while it runs.
     *
     * RenderChunk.setFrameIndex, the "reached this walk" mark, is a bit per position of the same window rather
     * than a field of the Section: the walk asks it of every neighbour of every section it reaches, and a field in
     * a Section is a cache miss each time at render distance 32, where it was the largest single cost of the walk.
     * A position is marked under exactly the conditions the Section used to be (it has a column, and before the
     * frustum test), so the walk takes exactly the same steps. */
    static Column **grid_col;
    static int *grid_stamp, grid_cells;
    static uint64_t *seen;
    int side = 2 * r + 1;
    if (side * side > grid_cells) {
        free(grid_col);
        free(grid_stamp);
        free(seen);
        grid_cells = side * side;
        grid_col = xmalloc(sizeof *grid_col * (size_t)grid_cells);
        grid_stamp = xcalloc((size_t)grid_cells, sizeof *grid_stamp);   /* g_walk_no is never 0 here */
        seen = xmalloc(sizeof *seen * (size_t)(grid_cells * CHUNK_SECTIONS / 64 + 1));
    }
    memset(seen, 0, sizeof *seen * (size_t)(side * side * CHUNK_SECTIONS / 64 + 1));
#define SEEN_BIT(cell, sy) ((unsigned)(cell) * CHUNK_SECTIONS + (unsigned)(sy))
#define SEEN_TEST(b) (seen[(b) >> 6] >> ((b) & 63) & 1)
#define SEEN_SET(b) (seen[(b) >> 6] |= 1ull << ((b) & 63))
    if (g_pv_depth > 0) {
        /* a portal view: from the sections the exit lies in, every section in the frustum they lead to */
        many = 0;
        if (g_far_on) g_pv_seen = render_now_seconds();
        for (int k = 0; k < g_pv_seeds; k++) {
            int sx = g_pv_seed[k][0], sy = g_pv_seed[k][1], sz = g_pv_seed[k][2];
            if (sy < 0 || sy >= CHUNK_SECTIONS || abs(sx - ccx) > r || abs(sz - ccz) > r) continue;
            int cell = (sz - ccz + r) * side + (sx - ccx + r);
            if (SEEN_TEST(SEEN_BIT(cell, sy))) continue;
            Column *c = col_reach(sx, sz);
            if (!c) continue;
            SEEN_SET(SEEN_BIT(cell, sy));
            walk_push(c, sx, sy, sz, 0, -1);
        }
    } else if (ey < 0 || ey >= 256) {
        int sy = ey > 0 ? 15 : 0;
        for (int dx = -r; dx <= r; dx++)
            for (int dz = -r; dz <= r; dz++) {
                Column *c = col_reach(ccx + dx, ccz + dz);
                if (!c || !section_in_frustum(f, ccx + dx, sy, ccz + dz, cam_x, cam_y, cam_z)) continue;
                SEEN_SET(SEEN_BIT((dz + r) * side + (dx + r), sy));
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
            if (sc) SEEN_SET(SEEN_BIT(((ez >> 4) - ccz + r) * side + ((ex >> 4) - ccx + r), ey >> 4));
        } else {
            expand = 0;         /* renderInfos gets the eye's section alone */
        }
        walk_push(sc, ex >> 4, ey >> 4, ez >> 4, 0, -1);
    }
    int head = 0;
    for (; expand && head < g_walk_n; head++) {
        walk_settle(&g_walk[head], head);
        Walk cur = g_walk[head];
        for (int face = 0; face < 6; face++) {
            if (many && (cur.dirs >> FACE_OPPOSITE[face] & 1)) continue;
            if (many && cur.from >= 0 && !section_passes(&cur, FACE_OPPOSITE[cur.from], face)) continue;
            int nx = cur.cx + FACE_DX[face], ny = cur.sy + FACE_DY[face], nz = cur.cz + FACE_DZ[face];
            if (ny < 0 || ny >= CHUNK_SECTIONS || abs(nx - ccx) > r || abs(nz - ccz) > r) continue;
            int cell = (nz - ccz + r) * side + (nx - ccx + r);
            if (grid_stamp[cell] != g_walk_no) {
                grid_stamp[cell] = g_walk_no;
                grid_col[cell] = col_reach(nx, nz);
            }
            Column *nc = grid_col[cell];
            if (!nc) continue;
            unsigned bit = SEEN_BIT(cell, ny);
            if (SEEN_TEST(bit)) continue;
            SEEN_SET(bit);
            if (!section_in_frustum(f, nx, ny, nz, cam_x, cam_y, cam_z)) continue;
            walk_push(nc, nx, ny, nz, cur.dirs | 1 << face, face);
        }
    }
#undef SEEN_BIT
#undef SEEN_TEST
#undef SEEN_SET
    for (; head < g_walk_n; head++) walk_settle(&g_walk[head], head);   /* the eye's section alone (expand 0) */
    if (g_pv_depth > 0) pv_collect();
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

/* ======================================================================== the prefetch walk (memory profile: high)
 * The rebuild set is renderInfos (chunks_update), as in vanilla: a section the visibility walk has not reached is
 * not meshed, and the walk is clipped to the frustum, so a fast turn brings unmeshed sections into view - a fifth of
 * the frame on the worst instantaneous 45 degree snap at render distance 32, gone some tenths of a second later
 * (the manual's performance chapter, "What it costs: the camera turned quickly"). This is the same walk with the
 * frustum left out: from the eye's section through the sections whose VisGraph connects the faces it came in and
 * goes out by, under renderChunksMany's rules - exactly what the real walk would reach once the camera has turned
 * there, and nothing behind a wall that no direction of the camera would reach. Whatever it finds unbuilt is queued
 * behind the real walk's work, on frames when the real walk asks for nothing, so the view in front is never
 * delayed by it.
 *
 * It changes nothing that is drawn: the real walk, the draw lists, the translucent order and the F3 counts are
 * computed exactly as before, and a section the prefetch built is only drawn when the real walk reaches it. What
 * changes is that when it does reach it, it is already built - so the turn shows the world rather than the sky.
 *
 * SC_MESH_FILL (above) tried the cruder version of this and was taken out of the default for what it cost: every
 * finished build ran the walk again, and the fill scanned every section in range each frame. Here a prefetched
 * section the real walk did not reach does not set displayListEntitiesDirty (collect_one), and the walk is spread
 * over frames - PF_STEPS entries a frame, resumed where it stopped - and run again only when what it could pass
 * through has changed: the camera's section moved, or something was built since it began. */
#define PF_STEPS 2048
static Column **g_pf_grid;              /* col_reach per position of the window, valid while its stamp matches */
static int *g_pf_grid_stamp;
static uint64_t *g_pf_seen;             /* reached this walk: a bit per position and section, as setup_terrain's */
static int g_pf_cells, g_pf_started;    /* the window's size; the chunks_update the walk began on */

static void pf_push(int cx, int sy, int cz, int dirs, int from) {
    if (g_pf_n == g_pf_cap) {
        g_pf_cap = g_pf_cap ? g_pf_cap * 2 : 4096;
        g_pf = xrealloc(g_pf, sizeof *g_pf * (size_t)g_pf_cap);
    }
    PfEntry *e = &g_pf[g_pf_n++];
    e->cx = cx; e->cz = cz; e->sy = (int8_t)sy; e->from = (int8_t)from; e->dirs = (uint8_t)dirs;
}

static Column *pf_column(int cell, int cx, int cz) {
    if (g_pf_grid_stamp[cell] != g_pf_stamp) {
        g_pf_grid_stamp[cell] = g_pf_stamp;
        g_pf_grid[cell] = col_reach(cx, cz);
    }
    return g_pf_grid[cell];
}

static void pf_start(double cam_x, double cam_y, double cam_z) {
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance, side = 2 * r + 1;
    if (side * side > g_pf_cells) {
        free(g_pf_grid);
        free(g_pf_grid_stamp);
        free(g_pf_seen);
        g_pf_cells = side * side;
        g_pf_grid = xmalloc(sizeof *g_pf_grid * (size_t)g_pf_cells);
        g_pf_grid_stamp = xcalloc((size_t)g_pf_cells, sizeof *g_pf_grid_stamp);
        g_pf_seen = xmalloc(sizeof *g_pf_seen * (size_t)(g_pf_cells * CHUNK_SECTIONS / 64 + 1));
    }
    memset(g_pf_seen, 0, sizeof *g_pf_seen * (size_t)(side * side * CHUNK_SECTIONS / 64 + 1));
    g_pf_stamp++;
    g_pf_n = g_pf_head = 0;
    g_pf_cand_n = g_pf_cand_pos = 0;
    g_pf_built = 0;
    g_pf_on = 1;
    g_pf_started = g_update_no;
    int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
    g_pf_ccx = ex >> 4; g_pf_ccz = ez >> 4; g_pf_esy = ey >> 4; g_pf_r = r;
    /* above or below the world the real walk starts from every column at once and is not clipped by much; and an
     * eye shut in on every side has only its own section, whichever way it looks */
    if (ey < 0 || ey >= 256) return;
    if (!visible_facings(ex, ey, ez) && !g_view_spectator) return;
    int cell = r * side + r;
    if (!pf_column(cell, g_pf_ccx, g_pf_ccz)) return;
    unsigned bit = (unsigned)cell * CHUNK_SECTIONS + (unsigned)g_pf_esy;
    g_pf_seen[bit >> 6] |= 1ull << (bit & 63);
    pf_push(g_pf_ccx, g_pf_esy, g_pf_ccz, 0, -1);
}

/* setup_terrain's loop without the frustum, `steps` entries of it */
static void pf_expand(int steps) {
    int r = g_pf_r, side = 2 * r + 1;
    while (g_pf_head < g_pf_n && steps-- > 0) {
        PfEntry cur = g_pf[g_pf_head++];
        int cell = (cur.cz - g_pf_ccz + r) * side + (cur.cx - g_pf_ccx + r);
        Column *c = pf_column(cell, cur.cx, cur.cz);
        if (!c) continue;
        const Section *s = &c->sec[cur.sy];
        if (!s->queued && (!s->built || s->dirty)) {
            if (g_pf_cand_n == g_pf_cand_cap) {
                g_pf_cand_cap = g_pf_cand_cap ? g_pf_cand_cap * 2 : 1024;
                g_pf_cand = xrealloc(g_pf_cand, sizeof *g_pf_cand * (size_t)g_pf_cand_cap);
            }
            PfCand *pc = &g_pf_cand[g_pf_cand_n++];
            pc->cx = cur.cx; pc->cz = cur.cz; pc->sy = cur.sy;
        }
        if (cur.from >= 0 && !s->built) continue;   /* CompiledChunk.DUMMY: reached, not passed */
        for (int face = 0; face < 6; face++) {
            if (cur.dirs >> FACE_OPPOSITE[face] & 1) continue;
            if (cur.from >= 0 && !(s->vis >> (FACE_OPPOSITE[cur.from] * 6 + face) & 1)) continue;
            int nx = cur.cx + FACE_DX[face], ny = cur.sy + FACE_DY[face], nz = cur.cz + FACE_DZ[face];
            if (ny < 0 || ny >= CHUNK_SECTIONS || abs(nx - g_pf_ccx) > r || abs(nz - g_pf_ccz) > r) continue;
            int ncell = (nz - g_pf_ccz + r) * side + (nx - g_pf_ccx + r);
            if (!pf_column(ncell, nx, nz)) continue;
            unsigned bit = (unsigned)ncell * CHUNK_SECTIONS + (unsigned)ny;
            if (g_pf_seen[bit >> 6] >> (bit & 63) & 1) continue;
            g_pf_seen[bit >> 6] |= 1ull << (bit & 63);
            pf_push(nx, ny, nz, cur.dirs | 1 << face, face);
        }
    }
}

/* chunks_update, on a frame the real walk asked for nothing: the walk's next steps, and its candidates into the
 * batcher queue as far as there is room. Returns how many were queued. */
static int prefetch_queue(double cam_x, double cam_y, double cam_z, int queue_max) {
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
    int done = g_pf_head >= g_pf_n && g_pf_cand_pos >= g_pf_cand_n;
    if (!g_pf_on || ex >> 4 != g_pf_ccx || ez >> 4 != g_pf_ccz || ey >> 4 != g_pf_esy || r != g_pf_r ||
        (done && g_pf_built > 0 && g_update_no - g_pf_started >= 30))
        pf_start(cam_x, cam_y, cam_z);
    else if (done)
        return 0;
    pf_expand(PF_STEPS);
    int queued = 0;
    /* At most one prefetch build in flight for each batcher thread but one, so that the prefetch never has the whole
     * pool: what the real walk asks for next finds a thread free, and the rest of the machine keeps a core */
    int most = g_workers > 1 ? g_workers - 1 : 1;
    g_pf_starved = 0;
    while (g_pf_cand_pos < g_pf_cand_n && g_pf_inflight < most) {
        if (mesh_room() <= 0) { g_pf_starved = 1; break; }   /* memprofile.h */
        sc_mutex_lock(&g_q_lock);
        int depth = g_todo_count;
        sc_mutex_unlock(&g_q_lock);
        if (depth >= queue_max) break;
        const PfCand *pc = &g_pf_cand[g_pf_cand_pos++];
        Chunk *ch = world_get_chunk_if_loaded(g_w, pc->cx, pc->cz);
        Column *col = ch ? col_find(pc->cx, pc->cz) : NULL;
        if (!col) continue;
        Section *s = &col->sec[pc->sy];
        if (s->queued || (s->built && !s->dirty && !ch->dirty_sections[pc->sy])) continue;
        if (!section_neighbours_ok(g_w, pc->cx, pc->sy, pc->cz)) continue;
        BuildJob *j = job_new(ch, col, pc->cx, pc->sy, pc->cz, cam_x, cam_y, cam_z);
        j->prefetch = 1;
        g_pf_inflight++;
        sc_mutex_lock(&g_q_lock);
        if (g_todo_tail) g_todo_tail->next = j; else g_todo_head = j;
        g_todo_tail = j;
        g_todo_count++;
        sc_cond_broadcast(&g_q_cond);
        sc_mutex_unlock(&g_q_lock);
        queued++;
    }
    return queued;
}

/* ======================================================================== the far walk (render distance past FAR_NEAR)
 * Vanilla's walk (setup_terrain) runs on every frame the view moves, and at render distance 32 it already reaches some
 * twenty thousand sections. Past 32 it grows with the square of the distance - a quarter of a million sections at
 * 128 - and a walk that long on every frame would be the frame. So when a mod's maximum lets the distance past
 * FAR_NEAR, the per-frame walk stops at FAR_NEAR, and inside it everything is exactly as at 32 (renderInfos, the
 * rebuild candidates, the sections whose entities and block entities are drawn); the sections beyond are reached by
 * this walk instead: the same breadth-first walk under renderChunksMany's rules - out of a section only through a face
 * its VisGraph connects to the face it came in by, never back towards a direction already taken - from the eye's
 * section over the whole render distance, but without the frustum, and spread over frames: g_fw_budget seconds of it
 * a frame, resumed where it stopped. When it is done, the columns and sections it reached replace the last walk's as
 * what the far pass draws (fw_finish), and it starts again when the eye's section has moved, something it could pass
 * through has been built, or a chunk has arrived or changed (g_fw_dirty) - not before, so a still view costs nothing.
 *
 * Without the frustum it reaches what any direction of the camera can see, which is what keeps the far ring drawn
 * while the camera turns: a frustum walk spread over frames would always describe a view the camera has left. The
 * frustum is applied when drawing instead, region by region and section by section (far_draw).
 *
 * Two things differ from the per-frame walk, both because the walk takes frames. A section that is not built yet is
 * passed as a built one is when its chunk holds nothing there - no blocks at all, so its CompiledChunk will connect
 * every face to every other; passing it early only changes how soon - or the walk would cross the air above the
 * terrain one section per walk. And its unbuilt sections with blocks in them are the far ring's rebuild candidates, in
 * the walk's order (nearest first), queued behind the per-frame walk's own (fw_queue). */
static PfEntry *g_fw;
static int g_fw_n, g_fw_cap, g_fw_head;
static uint64_t *g_fw_seen;             /* reached this walk: a bit per position and section */
static Column **g_fw_grid;              /* col_reach per position of the window, valid while its stamp is g_fw_stamp */
static int *g_fw_grid_stamp;
static Chunk **g_fw_gchunk;             /* the chunk per position, valid while the world's chunk set is unchanged */
static uint64_t *g_fw_gepoch;
static int g_fw_cells;
static int g_fw_ccx, g_fw_ccz, g_fw_esy, g_fw_r;
static PfCand *g_fw_cand;
static int g_fw_cand_n, g_fw_cand_cap, g_fw_cand_pos;
static int g_fw_walks, g_fw_group_no, g_fw_last_entries;
static double g_fw_walk_s, g_fw_last_s;
static double g_fw_budget = 0.0015;     /* seconds of walking a frame */
/* The far walk's view cone: the eye and the look direction it started from, and the cosine of the half angle it keeps
 * to - the field of view's half diagonal (chunks_set_far_cone) and FW_CONE_MARGIN more, so that a turn of the camera
 * of up to that much is drawn from what is already built. The high memory profile walks every direction instead (the
 * cosine -2 keeps everything). A new walk starts when the camera has turned FW_TURN degrees from where this one began. */
#define FW_CONE_MARGIN 25.0
#define FW_TURN 10.0
static float g_fw_look[3];
static double g_fw_ex, g_fw_ey, g_fw_ez, g_fw_cone_cos = -2.0, g_fw_t_start;
static float g_far_half_diag = 50.0f;   /* degrees: game.c sets it from the field of view and the window's shape */
void chunks_set_far_cone(float half_diagonal_degrees) { g_far_half_diag = half_diagonal_degrees; }

/* whether the section's centre is inside the cone, widened by the section's own angular radius */
static int fw_in_cone(int cx, int sy, int cz) {
    if (g_fw_cone_cos < -1.0) return 1;
    double dx = cx * 16 + 8 - g_fw_ex, dy = sy * 16 + 8 - g_fw_ey, dz = cz * 16 + 8 - g_fw_ez;
    double len = sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 28.0) return 1;
    double c = (dx * g_fw_look[0] + dy * g_fw_look[1] + dz * g_fw_look[2]) / len;
    if (c >= g_fw_cone_cos) return 1;
    /* the section's radius (8 sqrt 3) seen from len away, added to the cone's half angle */
    double a = acos(g_fw_cone_cos < 1.0 ? g_fw_cone_cos : 1.0) + asin(13.86 / len);
    return a >= M_PI || c >= cos(a);
}

static void fw_push(int cx, int sy, int cz, int dirs, int from) {
    if (g_fw_n == g_fw_cap) {
        g_fw_cap = g_fw_cap ? g_fw_cap * 2 : 65536;
        g_fw = xrealloc(g_fw, sizeof *g_fw * (size_t)g_fw_cap);
    }
    PfEntry *e = &g_fw[g_fw_n++];
    e->cx = cx; e->cz = cz; e->sy = (int8_t)sy; e->from = (int8_t)from; e->dirs = (uint8_t)dirs;
}

static Column *fw_column(int cell, int cx, int cz) {
    if (g_fw_grid_stamp[cell] != g_fw_stamp) {
        g_fw_grid_stamp[cell] = g_fw_stamp;
        g_fw_grid[cell] = col_reach(cx, cz);
    }
    return g_fw_grid[cell];
}

static Chunk *fw_chunk(int cell, int cx, int cz) {
    uint64_t e = g_w->chunk_set_epoch + 1;   /* + 1: a world that never changed (epoch 0) is still looked up once */
    if (g_fw_gepoch[cell] != e) {
        g_fw_gepoch[cell] = e;
        g_fw_gchunk[cell] = world_get_chunk_if_loaded(g_w, cx, cz);
    }
    return g_fw_gchunk[cell];
}

/* the walk under way's columns go back to having reached nothing */
static void fw_reset_next(void) {
    for (int i = 0; i < g_fwn_n; i++)
        if (g_fwn_cols[i]) { g_fwn_cols[i]->fw_next = 0; g_fwn_cols[i]->fw_nxt1 = 0; }
    g_fwn_n = 0;
}

/* Nothing of the far ring is drawn any more: the render distance came back to FAR_NEAR or below, or the world went. */
static void far_clear(void) {
    fw_reset_next();
    for (int i = 0; i < g_fwc_n; i++)
        if (g_fwc_cols[i]) { g_fwc_cols[i]->fw_mask = 0; g_fwc_cols[i]->fw_cur1 = 0; }
    g_fwc_n = 0;
    for (int i = 0; i < g_frg_n; i++) if (g_frg[i].r) g_frg[i].r->fw_slot1 = 0;
    g_frg_n = 0;
    g_fw_running = 0;
    g_fw_dirty = 1;
    g_far_drawn = g_far_quads = 0;
    g_fw_stamp++;
}

static void fw_start(double cam_x, double cam_y, double cam_z) {
    int r = g_set.render_distance, side = 2 * r + 1;
    if (side * side > g_fw_cells) {
        free(g_fw_grid); free(g_fw_grid_stamp); free(g_fw_gchunk); free(g_fw_gepoch); free(g_fw_seen);
        g_fw_cells = side * side;
        g_fw_grid = xmalloc(sizeof *g_fw_grid * (size_t)g_fw_cells);
        g_fw_grid_stamp = xcalloc((size_t)g_fw_cells, sizeof *g_fw_grid_stamp);
        g_fw_gchunk = xmalloc(sizeof *g_fw_gchunk * (size_t)g_fw_cells);
        g_fw_gepoch = xcalloc((size_t)g_fw_cells, sizeof *g_fw_gepoch);
        g_fw_seen = xmalloc(sizeof *g_fw_seen * (size_t)(g_fw_cells * CHUNK_SECTIONS / 64 + 1));
    }
    memset(g_fw_seen, 0, sizeof *g_fw_seen * (size_t)(side * side * CHUNK_SECTIONS / 64 + 1));
    memset(g_fw_gepoch, 0, sizeof *g_fw_gepoch * (size_t)(side * side));   /* the cells mean other positions now */
    g_fw_stamp++;
    g_fw_n = g_fw_head = 0;
    g_fw_cand_n = g_fw_cand_pos = 0;
    g_fw_built = 0;
    g_fw_dirty = 0;
    g_fw_walk_s = 0.0;
    fw_reset_next();
    g_fw_running = 1;
    int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
    g_fw_ccx = ex >> 4; g_fw_ccz = ez >> 4; g_fw_esy = ey >> 4; g_fw_r = r;
    g_fw_ex = cam_x; g_fw_ey = cam_y + g_eye_height; g_fw_ez = cam_z;
    memcpy(g_fw_look, g_view_look, sizeof g_fw_look);
    double ll = sqrt((double)g_fw_look[0] * g_fw_look[0] + (double)g_fw_look[1] * g_fw_look[1] + (double)g_fw_look[2] * g_fw_look[2]);
    if (ll > 1e-6) for (int i = 0; i < 3; i++) g_fw_look[i] = (float)(g_fw_look[i] / ll);
    double half = g_far_half_diag + FW_CONE_MARGIN;
    g_fw_cone_cos = memp_get() == MEMP_HIGH || ll <= 1e-6 || half >= 180.0 ? -2.0 : cos(half * M_PI / 180.0);
    g_fw_t_start = render_now_seconds();
    if (ey < 0 || ey >= 256) {          /* above or below the world: every column's top or bottom section, as vanilla */
        int sy = ey > 0 ? 15 : 0;
        for (int dz = -r; dz <= r; dz++)
            for (int dx = -r; dx <= r; dx++) {
                unsigned bit = (unsigned)((dz + r) * side + (dx + r)) * CHUNK_SECTIONS + (unsigned)sy;
                g_fw_seen[bit >> 6] |= 1ull << (bit & 63);
                fw_push(g_fw_ccx + dx, sy, g_fw_ccz + dz, 0, -1);
            }
        return;
    }
    /* an eye shut in on every side sees its own section and nothing far */
    if (!visible_facings(ex, ey, ez) && !g_view_spectator) return;
    unsigned bit = (unsigned)(r * side + r) * CHUNK_SECTIONS + (unsigned)g_fw_esy;
    g_fw_seen[bit >> 6] |= 1ull << (bit & 63);
    fw_push(g_fw_ccx, g_fw_esy, g_fw_ccz, 0, -1);
}

/* After a far walk: the columns of the far ring that no walk has reached for a while are freed - meshes, region-buffer
 * space and the column itself - since the camera has turned away from them or something now hides them. How long is
 * the memory profile's (memprofile.h): low two seconds, balanced sixty (two once the driver refused to grow the
 * shared buffer, so that the ranges come back to the near terrain); high walks every direction and keeps
 * everything while the machine has memory to spare (mesh_room) - short of it, what no walk reached for two seconds.
 * A column that is reached again is made again and meshed again from its chunk, which the client still holds. Inside
 * the near square nothing is freed: the per-frame walk's rules hold there, as at 32. */
static int g_fw_freed;
static void far_sweep(void) {
    int prof = memp_get();
    double now = render_now_seconds(), keep = prof == MEMP_LOW || g_pool_refused ? 2.0 : 60.0;
    long long room = prof == MEMP_HIGH ? mesh_room() : 0;
    if (prof == MEMP_HIGH && room >= 0 && !g_pool_refused) return;   /* once the driver refused (pool_grow), as low */
    int ccx = g_frontier_ccx, ccz = g_frontier_ccz, nr = FAR_NEAR, freed = 0;   /* the camera's column now */
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column **pp = &g_cols[i];
        while (*pp) {
            Column *c = *pp;
            int go = !c->in_flight && !c->fw_mask && (abs(c->cx - ccx) > nr || abs(c->cz - ccz) > nr) &&
                     (prof == MEMP_HIGH ? room < 0 && now - c->fw_seen > 2.0 : now - c->fw_seen > keep);
            if (!go) { pp = &c->next; continue; }
            *pp = c->next;
            if (prof == MEMP_HIGH) room += col_bytes(c);
            col_free(c);
            freed++;
        }
    }
    if (freed) {
        g_fw_freed += freed;
        g_walk_dirty = 1;
        g_pf_stamp++;
        memp_heap_trim_soon();
    }
}

/* The walk done: its columns become the far pass's, grouped by region. */
static void fw_finish(void) {
    for (int i = 0; i < g_fwc_n; i++)
        if (g_fwc_cols[i]) { g_fwc_cols[i]->fw_mask = 0; g_fwc_cols[i]->fw_cur1 = 0; }
    Column **t = g_fwc_cols; g_fwc_cols = g_fwn_cols; g_fwn_cols = t;
    int tc = g_fwc_cap; g_fwc_cap = g_fwn_cap; g_fwn_cap = tc;
    g_fwc_n = g_fwn_n;
    g_fwn_n = 0;
    for (int i = 0; i < g_fwc_n; i++) {
        Column *c = g_fwc_cols[i];
        if (!c) continue;
        c->fw_mask = c->fw_next;
        c->fw_next = 0;
        c->fw_nxt1 = 0;
        c->fw_cur1 = i + 1;
    }
    for (int i = 0; i < g_frg_n; i++) if (g_frg[i].r) g_frg[i].r->fw_slot1 = 0;
    g_frg_n = 0;
    g_fw_group_no++;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < g_fwc_n; i++) {
            Column *c = g_fwc_cols[i];
            if (!c || !c->fw_mask) continue;
            Region *r = c->rgn;
            if (pass == 0) {
                if (r->fw_group != g_fw_group_no) {
                    r->fw_group = g_fw_group_no;
                    if (g_frg_n == g_frg_cap) {
                        g_frg_cap = g_frg_cap ? g_frg_cap * 2 : 256;
                        g_frg = xrealloc(g_frg, sizeof *g_frg * (size_t)g_frg_cap);
                    }
                    FarRgn *nf = &g_frg[g_frg_n];
                    nf->r = r; nf->start = nf->count = 0; nf->sy0 = CHUNK_SECTIONS - 1; nf->sy1 = 0;
                    r->fw_slot1 = ++g_frg_n;
                }
                FarRgn *fr = &g_frg[r->fw_slot1 - 1];
                fr->count++;
                int lo = sc_ctz(c->fw_mask), hi = lo;
                for (int sy = CHUNK_SECTIONS - 1; sy > lo; sy--) if (c->fw_mask >> sy & 1) { hi = sy; break; }
                if (lo < fr->sy0) fr->sy0 = lo;
                if (hi > fr->sy1) fr->sy1 = hi;
            } else {
                FarRgn *fr = &g_frg[r->fw_slot1 - 1];
                g_frg_idx[fr->start + fr->count++] = i;
            }
        }
        if (pass == 0) {
            int at = 0;
            for (int i = 0; i < g_frg_n; i++) { g_frg[i].start = at; at += g_frg[i].count; g_frg[i].count = 0; }
            if (g_frg_idx_cap < at) { g_frg_idx_cap = at + 1024; g_frg_idx = xrealloc(g_frg_idx, sizeof(int) * (size_t)g_frg_idx_cap); }
        }
    }
    g_fw_running = 0;
    g_fw_walks++;
    g_fw_last_entries = g_fw_n;
    far_sweep();
}

/* setup_terrain's loop without the frustum, until the deadline or the end */
static void fw_expand(double deadline) {
    int r = g_fw_r, side = 2 * r + 1, steps = 0;
    while (g_fw_head < g_fw_n) {
        if ((++steps & 1023) == 0 && render_now_seconds() > deadline) return;
        PfEntry cur = g_fw[g_fw_head++];
        int cell = (cur.cz - g_fw_ccz + r) * side + (cur.cx - g_fw_ccx + r);
        Column *c = fw_column(cell, cur.cx, cur.cz);
        if (!c) continue;
        Chunk *ch = fw_chunk(cell, cur.cx, cur.cz);
        if (!ch) continue;
        const Section *s = &c->sec[cur.sy];
        uint16_t bit = (uint16_t)(1u << cur.sy);
        c->fw_seen = g_fw_t_start;
        if (!(c->fw_next & bit)) {
            if (!c->fw_nxt1) {
                if (g_fwn_n == g_fwn_cap) {
                    g_fwn_cap = g_fwn_cap ? g_fwn_cap * 2 : 4096;
                    g_fwn_cols = xrealloc(g_fwn_cols, sizeof *g_fwn_cols * (size_t)g_fwn_cap);
                }
                g_fwn_cols[g_fwn_n++] = c;
                c->fw_nxt1 = g_fwn_n;
            }
            c->fw_next = (uint16_t)(c->fw_next | bit);
        }
        const ChunkSection *cs = ch->sections[cur.sy];
        int empty = !cs || cs->block_ref_count == 0;
        if (!empty && !s->queued && (!s->built || s->dirty || ch->dirty_sections[cur.sy])) {
            if (g_fw_cand_n == g_fw_cand_cap) {
                g_fw_cand_cap = g_fw_cand_cap ? g_fw_cand_cap * 2 : 4096;
                g_fw_cand = xrealloc(g_fw_cand, sizeof *g_fw_cand * (size_t)g_fw_cand_cap);
            }
            PfCand *pc = &g_fw_cand[g_fw_cand_n++];
            pc->cx = cur.cx; pc->cz = cur.cz; pc->sy = cur.sy;
        }
        uint64_t vis = ~0ull;           /* the start section's is not asked; an empty one connects everything */
        if (s->built) vis = s->vis;
        else if (!empty && cur.from >= 0) continue;   /* CompiledChunk.DUMMY: reached, not passed */
        for (int face = 0; face < 6; face++) {
            if (cur.dirs >> FACE_OPPOSITE[face] & 1) continue;
            if (cur.from >= 0 && !(vis >> (FACE_OPPOSITE[cur.from] * 6 + face) & 1)) continue;
            int nx = cur.cx + FACE_DX[face], ny = cur.sy + FACE_DY[face], nz = cur.cz + FACE_DZ[face];
            if (ny < 0 || ny >= CHUNK_SECTIONS || abs(nx - g_fw_ccx) > r || abs(nz - g_fw_ccz) > r) continue;
            int ncell = (nz - g_fw_ccz + r) * side + (nx - g_fw_ccx + r);
            unsigned nb = (unsigned)ncell * CHUNK_SECTIONS + (unsigned)ny;
            if (g_fw_seen[nb >> 6] >> (nb & 63) & 1) continue;
            if (!fw_in_cone(nx, ny, nz)) continue;   /* before the column: none is made for a place out of view */
            if (!fw_column(ncell, nx, nz)) continue;
            g_fw_seen[nb >> 6] |= 1ull << (nb & 63);
            fw_push(nx, ny, nz, cur.dirs | 1 << face, face);
        }
    }
    fw_finish();
}

/* chunks_update, once a frame in the far ring: a walk is started when there is reason to, and walked for its slice */
static void far_update(double cam_x, double cam_y, double cam_z) {
    if (!g_w) return;
    double t0 = render_now_seconds();
    if (!g_fw_running) {
        int ex = floor_i(cam_x), ey = floor_i(cam_y + g_eye_height), ez = floor_i(cam_z);
        double dot = (double)g_view_look[0] * g_fw_look[0] + (double)g_view_look[1] * g_fw_look[1] +
                     (double)g_view_look[2] * g_fw_look[2];
        double ll = sqrt((double)g_view_look[0] * g_view_look[0] + (double)g_view_look[1] * g_view_look[1] +
                         (double)g_view_look[2] * g_view_look[2]);
        int turned = g_fw_cone_cos >= -1.0 && ll > 1e-6 && dot / ll < cos(FW_TURN * M_PI / 180.0);
        if (g_fw_dirty || g_fw_built > 0 || turned || ex >> 4 != g_fw_ccx || ez >> 4 != g_fw_ccz ||
            ey >> 4 != g_fw_esy || g_set.render_distance != g_fw_r || (g_fw_cone_cos < -1.0) != (memp_get() == MEMP_HIGH))
            fw_start(cam_x, cam_y, cam_z);
    }
    if (!g_fw_running) return;
    fw_expand(t0 + g_fw_budget);
    g_fw_walk_s += render_now_seconds() - t0;
    if (!g_fw_running) g_fw_last_s = g_fw_walk_s;
}

/* The far walk's candidates into the batcher queue, in the walk's order, as far as there is room. A candidate that
 * cannot be built yet (its neighbours are not loaded) is left for the next walk. Returns how many were queued. */
static int fw_queue(double cam_x, double cam_y, double cam_z, int queue_max) {
    int queued = 0;
    while (g_fw_cand_pos < g_fw_cand_n) {
        sc_mutex_lock(&g_q_lock);
        int depth = g_todo_count;
        sc_mutex_unlock(&g_q_lock);
        if (depth >= queue_max) break;
        const PfCand *pc = &g_fw_cand[g_fw_cand_pos++];
        Chunk *ch = world_get_chunk_if_loaded(g_w, pc->cx, pc->cz);
        Column *col = ch ? col_find(pc->cx, pc->cz) : NULL;
        if (!col) continue;
        Section *s = &col->sec[pc->sy];
        if (s->queued || (s->built && !s->dirty && !ch->dirty_sections[pc->sy])) continue;
        if (!section_neighbours_ok(g_w, pc->cx, pc->sy, pc->cz)) { g_fw_dirty = 1; continue; }
        BuildJob *j = job_new(ch, col, pc->cx, pc->sy, pc->cz, cam_x, cam_y, cam_z);
        j->far_walk = 1;
        int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
        j->lite = g_far_lite && (abs(pc->cx - ccx) > FAR_NEAR || abs(pc->cz - ccz) > FAR_NEAR);
        sc_mutex_lock(&g_q_lock);
        if (g_todo_tail) g_todo_tail->next = j; else g_todo_head = j;
        g_todo_tail = j;
        g_todo_count++;
        sc_cond_broadcast(&g_q_cond);
        sc_mutex_unlock(&g_q_lock);
        queued++;
    }
    return queued;
}

int chunks_far_active(void) { return g_far_on && g_w != NULL; }
void chunks_set_far_detail(int reduced) { g_far_lite_want = reduced != 0; }
int  chunks_far_detail(void) { return g_far_lite_want; }

void chunks_far_stats(ChunksFarStats *out) {
    memset(out, 0, sizeof *out);
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    out->near_radius = r > FAR_NEAR ? FAR_NEAR : r;
    if (!g_far_on) return;
    for (int i = 0; i < g_fwc_n; i++) {
        const Column *c = g_fwc_cols[i];
        if (!c) continue;
        out->far_columns++;
        for (unsigned m = c->fw_mask; m; m &= m - 1) out->far_sections++;
    }
    /* every column, near and far: what the meshes hold where (an instrument: walks every column) */
    int ccx = g_frontier_ccx, ccz = g_frontier_ccz;
    for (int i = 0; i < COL_BUCKETS; i++)
        for (const Column *c = g_cols[i]; c; c = c->next) {
            int fr = abs(c->cx - ccx) > FAR_NEAR || abs(c->cz - ccz) > FAR_NEAR;
            out->columns[fr]++;
            Chunk *sch = fr ? world_get_chunk_if_loaded(g_w, c->cx, c->cz) : NULL;
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                const Section *s = &c->sec[sy];
                if (!s->built) continue;
                out->built[fr]++;
                if (sch && sy * 16 + 16 <= sch->height_map_min) {
                    out->buried++;
                    for (int l = 0; l < LAYER_COUNT; l++) out->buried_bytes += (long long)s->arena_cnt[l] * (long long)gv_size();
                }
                out->lite += s->lite;
                for (int l = 0; l < LAYER_COUNT; l++) out->vertex_bytes[fr] += (long long)s->arena_cnt[l] * (long long)gv_size();
            }
        }
    out->far_drawn = g_far_drawn;
    out->walk_ms = g_fw_last_s * 1e3;
    out->walks = g_fw_walks;
    out->walk_entries = g_fw_last_entries;
    out->freed = g_fw_freed;
}

/* render_lod.c: whether the column is the chunk renderer's, so that the horizon leaves it out. Inside the square the
 * per-frame walk covers (FAR_NEAR, or the whole render distance up to 32) that is every loaded chunk, built or not:
 * a section the walk has not built is one it cannot see - behind the camera, behind a hill - and the horizon's cell,
 * coarser and as high as its highest columns, drawn there in its stead showed through and over the terrain (the
 * "floating" tops and the tall columns of the horizon inside the loaded land). Past FAR_NEAR, where the far walk
 * frees what it has not reached for a while, a column is the renderer's once its topmost section with blocks is
 * built, so that the horizon fills what was freed until it is meshed again. */
int chunks_column_covered(int cx, int cz) {
    if (!g_w) return 0;
    Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
    if (!ch) return 0;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    int dx = abs(cx - g_frontier_ccx), dz = abs(cz - g_frontier_ccz);
    if (dx > r || dz > r) return 0;
    if (dx <= FAR_NEAR && dz <= FAR_NEAR) return 1;
    const Column *c = col_find(cx, cz);
    if (!c) return 0;
    for (int sy = CHUNK_SECTIONS - 1; sy >= 0; sy--) {
        const ChunkSection *cs = ch->sections[sy];
        if (!cs || cs->block_ref_count == 0) continue;
        return c->sec[sy].built;
    }
    return 1;   /* nothing but air: the renderer draws all there is */
}

/* RenderGlobal.renderEntities iterates renderInfos: the entities of a section the last walk reached, and the block
 * entities of the compiled ones (CompiledChunk.getTileEntities is filled when the section is built). in_walk 0 asks
 * only whether the section has been built at all - the global block entity renderers (setTileEntities). */
/* the section's place in renderInfos, -1 when the last walk did not reach it */
int chunks_section_walk_index(int cx, int sy, int cz) {
    if (sy < 0 || sy >= CHUNK_SECTIONS || g_walk_no == 0) return -1;
    Column *c = col_find(cx, cz);
    if (g_pv_depth > 0) return c ? 0 : -1;   /* a portal view: the frustum alone decides (its walk marks nothing) */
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

int chunks_debug_portal_walk(const int (*seeds)[3], int n, double cam_x, double cam_y, double cam_z) {
    if (n <= 0) return 0;
    chunks_portal_view(seeds, n);
    setup_terrain(cam_x, cam_y, cam_z, NULL);
    int reach = g_stats.sections_visible;
    chunks_portal_view(NULL, 0);
    return reach;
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

/* ---- terrain as indexed triangles ---------------------------------------------------------------------------
 * GL_QUADS is not something the GPU draws: the driver turns every quad into two triangles, and for a quad list in a
 * buffer object it does so at the draw, every frame (the performance chapter's "a display list of quads is compiled
 * once by this driver; a buffer of quads is converted at every draw"). Here the region buffers' ranges can instead
 * be drawn as GL_TRIANGLES through one static index buffer shared by every range - quad q is vertices 4q .. 4q+3,
 * so the index pattern is the same for every quad and glMultiDrawElementsBaseVertex (GL 3.2 or
 * ARB_draw_elements_base_vertex) moves it to each range's first vertex.
 *
 * Which diagonal a quad is split along is the driver's choice and is not specified - and it is visible, since the
 * colour (ambient occlusion) and the light coordinates are interpolated across the two triangles, and a fluid
 * surface whose corners are at different heights is not even flat. So the split is not assumed: at start-up
 * (qt_probe) a few quads with four distinct colours each and a different w at every corner are drawn as GL_QUADS
 * into an off-screen 64x64 framebuffer, read back, and drawn again as indexed triangles with each of the candidate
 * patterns through the very call the terrain uses; the first pattern whose picture is the quads' to the last bit is
 * taken. If none is (a driver that rasterises quads natively, or anything else), the terrain stays GL_QUADS. The
 * switch "quadtri" (SC_GLOFF=quadtri, or "glpath quadtri 0" mid-run) goes back to the quads.
 *
 * Measured (the manual's performance chapter): nothing standing still, where the driver evidently keeps what it made
 * of the same ranges; a few per cent of the frame while the camera turns and the ranges change every frame. */
#define SC_ELEMENT_ARRAY_BUFFER 0x8893
#define SC_FRAMEBUFFER 0x8D40
#define SC_COLOR_ATTACHMENT0 0x8CE0
#define SC_FRAMEBUFFER_COMPLETE 0x8CD5
#define SC_FRAMEBUFFER_BINDING 0x8CA6
#define QT_QUADS 16384          /* quads in the shared index buffer: 65536 vertices, all a 16-bit index reaches */
typedef void (APIENTRY *PFNMultiDrawElementsBaseVertex)(GLenum, const GLsizei *, GLenum, const void *const *, GLsizei,
                                                        const GLint *);
static PFNMultiDrawElementsBaseVertex p_multi_draw_elements_bv;
static GLuint g_qt_ibo;
static int g_qt_on = 1;         /* the "quadtri" switch */
static int g_qt_pattern = -1;   /* the probe's match in QT_PATTERNS, -1 none (or not probed) */
static int g_qt_layer;          /* the layer being drawn goes through draw_runs_tri */
static GLsizei *g_qt_cnt;
static const void **g_qt_off;
static GLint *g_qt_base;
static int g_qt_cap;
/* the two triangles of quad 0-1-2-3, both counter-clockwise like the quad: the split along 0-2 and along 1-3, each
 * with its triangles' vertices in two rotations (which a driver's own conversion might use) */
static const uint8_t QT_PATTERNS[4][6] = {{0, 1, 2, 0, 2, 3}, {0, 1, 2, 2, 3, 0}, {0, 1, 3, 1, 2, 3}, {1, 2, 3, 3, 0, 1}};

static void qt_fill_ibo(int pattern) {
    uint16_t *ix = xmalloc(sizeof(uint16_t) * 6 * QT_QUADS);
    for (int q = 0; q < QT_QUADS; q++)
        for (int k = 0; k < 6; k++) ix[q * 6 + k] = (uint16_t)(q * 4 + QT_PATTERNS[pattern][k]);
    p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, g_qt_ibo);
    p_buffer_data(SC_ELEMENT_ARRAY_BUFFER, (ptrdiff_t)(sizeof(uint16_t) * 6 * QT_QUADS), ix, SC_STATIC_DRAW);
    p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, 0);
    free(ix);
}

/* glMultiDrawElementsBaseVertex over the runs: each run's quads from the shared pattern, based at its first vertex
 * (a run longer than the index buffer goes as several draws, one after the other, which is the same sequence) */
static void draw_runs_tri(void) {
    int n = 0;
    for (int i = 0; i < g_runs; i++) {
        int first = g_first[i], cnt = g_count[i];
        while (cnt > 0) {
            int c = cnt > QT_QUADS * 4 ? QT_QUADS * 4 : cnt;
            if (n == g_qt_cap) {
                g_qt_cap = g_qt_cap ? g_qt_cap * 2 : 1024;
                g_qt_cnt = xrealloc(g_qt_cnt, sizeof *g_qt_cnt * (size_t)g_qt_cap);
                g_qt_off = xrealloc(g_qt_off, sizeof *g_qt_off * (size_t)g_qt_cap);
                g_qt_base = xrealloc(g_qt_base, sizeof *g_qt_base * (size_t)g_qt_cap);
            }
            g_qt_cnt[n] = c / 4 * 6;
            g_qt_off[n] = NULL;
            g_qt_base[n] = first;
            n++;
            first += c;
            cnt -= c;
        }
    }
    p_multi_draw_elements_bv(GL_TRIANGLES, g_qt_cnt, GL_UNSIGNED_SHORT, g_qt_off, n, g_qt_base);
}

typedef void (APIENTRY *PFNGenFramebuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNBindFramebuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum (APIENTRY *PFNCheckFramebufferStatus)(GLenum);

/* The start-up probe (see above). Everything it touches is saved and put back; it draws into its own framebuffer. */
static void qt_probe(void) {
    const GlCaps *caps = gl_caps();
    int v = caps->version;
    if (!g_vbo_ok || !p_multi_draw_arrays || v < 30) return;    /* framebuffer objects: GL 3.0 */
    p_multi_draw_elements_bv = (PFNMultiDrawElementsBaseVertex)(uintptr_t)gl_proc_checked(
        v >= 32, "glMultiDrawElementsBaseVertex", gl_has_extension("GL_ARB_draw_elements_base_vertex"),
        "glMultiDrawElementsBaseVertex");
    PFNGenFramebuffers gen_fb = (PFNGenFramebuffers)(uintptr_t)plat_gl_proc("glGenFramebuffers");
    PFNGenFramebuffers del_fb = (PFNGenFramebuffers)(uintptr_t)plat_gl_proc("glDeleteFramebuffers");
    PFNBindFramebuffer bind_fb = (PFNBindFramebuffer)(uintptr_t)plat_gl_proc("glBindFramebuffer");
    PFNFramebufferTexture2D fb_tex = (PFNFramebufferTexture2D)(uintptr_t)plat_gl_proc("glFramebufferTexture2D");
    PFNCheckFramebufferStatus fb_status = (PFNCheckFramebufferStatus)(uintptr_t)plat_gl_proc("glCheckFramebufferStatus");
    if (!p_multi_draw_elements_bv || !gen_fb || !del_fb || !bind_fb || !fb_tex || !fb_status) {
        log_info("chunks: terrain drawn as GL_QUADS (no glMultiDrawElementsBaseVertex)");
        return;
    }
    enum { S = 64 };
    /* x, y, z, w and a colour per corner: three quads, the last one a range of its own starting at vertex 8 */
    typedef struct { float x, y, z, w; uint8_t r, g, b, a; } PV;
    static const float corner[12][3] = {
        {-0.9f, -0.8f, 1.0f}, {0.7f, -0.95f, 1.7f}, {0.85f, 0.6f, 0.6f}, {-0.6f, 0.9f, 1.3f},
        {-0.95f, 0.1f, 0.8f}, {-0.1f, -0.3f, 1.1f}, {0.2f, 0.95f, 2.1f}, {-0.7f, 0.7f, 0.7f},
        {0.05f, -0.9f, 1.5f}, {0.95f, -0.2f, 0.5f}, {0.6f, 0.8f, 1.0f}, {0.1f, 0.2f, 1.9f}};
    static const uint8_t col[12][4] = {
        {250, 10, 40, 255}, {20, 240, 60, 255}, {30, 50, 230, 255}, {200, 190, 10, 255},
        {5, 120, 250, 255}, {240, 240, 240, 255}, {90, 0, 30, 255}, {130, 200, 70, 255},
        {255, 128, 0, 255}, {0, 64, 128, 255}, {177, 33, 222, 255}, {60, 255, 190, 255}};
    PV pv[12];
    for (int i = 0; i < 12; i++) {
        float w = corner[i][2];
        pv[i].x = corner[i][0] * w; pv[i].y = corner[i][1] * w; pv[i].z = 0.25f * w; pv[i].w = w;
        memcpy(&pv[i].r, col[i], 4);
    }
    GLint prev_fb = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(SC_FRAMEBUFFER_BINDING, &prev_fb);
    glGetIntegerv(0x8894 /* GL_ARRAY_BUFFER_BINDING */, &prev_ab);
    glGetIntegerv(0x8895 /* GL_ELEMENT_ARRAY_BUFFER_BINDING */, &prev_eb);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
    GLuint tex = 0, fb = 0, vb = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gen_fb(1, &fb);
    bind_fb(SC_FRAMEBUFFER, fb);
    fb_tex(SC_FRAMEBUFFER, SC_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    int ok = fb_status(SC_FRAMEBUFFER) == SC_FRAMEBUFFER_COMPLETE;
    uint8_t *ref = xmalloc(S * S * 4), *got = xmalloc(S * S * 4);
    if (ok) {
        glViewport(0, 0, S, S);
        glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST);
        glDisable(GL_FOG); glDisable(GL_LIGHTING); glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glShadeModel(GL_SMOOTH);                   /* as terrain is drawn (game.c) */
        for (int u = 1; u >= 0; u--) {
            if (p_active_texture) p_active_texture(SC_TEXTURE0 + (GLenum)u);
            if (p_client_active_texture) p_client_active_texture(SC_TEXTURE0 + (GLenum)u);
            glDisable(GL_TEXTURE_2D);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            if (!p_active_texture) break;
        }
        glDisableClientState(GL_NORMAL_ARRAY);
        p_gen_buffers(1, &vb);
        p_bind_buffer(SC_ARRAY_BUFFER, vb);
        p_buffer_data(SC_ARRAY_BUFFER, (ptrdiff_t)sizeof pv, pv, SC_STATIC_DRAW);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(4, GL_FLOAT, sizeof(PV), (const void *)offsetof(PV, x));
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(PV), (const void *)offsetof(PV, r));
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        GLint first[2] = {0, 8};
        GLsizei count[2] = {8, 4};
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        p_multi_draw_arrays(GL_QUADS, first, count, 2);
        glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, ref);
        if (!g_qt_ibo) p_gen_buffers(1, &g_qt_ibo);
        for (int p = 0; p < 4 && g_qt_pattern < 0; p++) {
            qt_fill_ibo(p);
            p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, g_qt_ibo);
            g_runs = 0;
            push_new_run(0, 8);
            push_new_run(8, 4);
            glClear(GL_COLOR_BUFFER_BIT);
            draw_runs_tri();
            g_runs = 0;
            p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, 0);
            glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, got);
            if (!memcmp(ref, got, S * S * 4)) g_qt_pattern = p;
        }
        p_bind_buffer(SC_ARRAY_BUFFER, 0);
        p_delete_buffers(1, &vb);
    }
    bind_fb(SC_FRAMEBUFFER, (GLuint)prev_fb);
    del_fb(1, &fb);
    glDeleteTextures(1, &tex);
    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glMatrixMode(GL_MODELVIEW); glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
    p_bind_buffer(SC_ARRAY_BUFFER, (GLuint)prev_ab);
    p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, (GLuint)prev_eb);
    free(ref);
    free(got);
    /* SC_QUADTRI_PATTERN=n draws with QT_PATTERNS[n] whatever the probe found: only to show, on the screen, what
     * the wrong diagonal costs (with "glpath quadtri 0" beside it) */
    const char *force = getenv("SC_QUADTRI_PATTERN");
    if (force && ok) {
        g_qt_pattern = atoi(force) & 3;
        log_warn("chunks: SC_QUADTRI_PATTERN: the triangle split is forced, the picture is not this driver's GL_QUADS");
    }
    if (g_qt_pattern >= 0) {
        qt_fill_ibo(g_qt_pattern);
        glx_register("quadtri", &g_qt_on);
        log_info("chunks: terrain drawn as indexed triangles, quad 0-1-2-3 as %d-%d-%d %d-%d-%d (the start-up probe's "
                 "match for this driver's GL_QUADS)", QT_PATTERNS[g_qt_pattern][0], QT_PATTERNS[g_qt_pattern][1],
                 QT_PATTERNS[g_qt_pattern][2], QT_PATTERNS[g_qt_pattern][3], QT_PATTERNS[g_qt_pattern][4],
                 QT_PATTERNS[g_qt_pattern][5]);
    } else {
        log_info("chunks: terrain drawn as GL_QUADS (%s)", ok ? "no triangle split drew the probe's quads exactly"
                                                              : "the probe's framebuffer was incomplete");
    }
}

static void draw_runs(void) {
    g_timing.runs += g_runs;
    g_timing.regions++;
    if (g_qt_layer) { draw_runs_tri(); return; }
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

/* The vertex pointers into the bound buffer, its vertices starting `at` bytes in. */
#define TP(type, field) ((const void *)(uintptr_t)(at + offsetof(type, field)))
static void terrain_pointers(size_t at) {
    if (g_tsh_layer) { tsh_pointers(); return; }   /* UltraFPS: the GLSL program's attributes (from offset 0) */
    if (g_gv_fmt == GV_28) {
        glTexCoordPointer(2, GL_FLOAT, sizeof(GpuVertex), TP(GpuVertex, u));
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(GpuVertex), TP(GpuVertex, r));
        glVertexPointer(3, GL_FLOAT, sizeof(GpuVertex), TP(GpuVertex, x));
        if (g_mt) {
            p_client_active_texture(SC_TEXTURE1);
            glTexCoordPointer(2, GL_SHORT, sizeof(GpuVertex), TP(GpuVertex, sky));
            p_client_active_texture(SC_TEXTURE0);
        }
    } else {
        glTexCoordPointer(2, GL_FLOAT, sizeof(GpuVertex32), TP(GpuVertex32, u));
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(GpuVertex32), TP(GpuVertex32, r));
        glVertexPointer(3, GL_FLOAT, sizeof(GpuVertex32), TP(GpuVertex32, x));
        if (g_mt) {
            p_client_active_texture(SC_TEXTURE1);
            glTexCoordPointer(2, GL_FLOAT, sizeof(GpuVertex32), TP(GpuVertex32, sky));
            p_client_active_texture(SC_TEXTURE0);
        }
    }
}
#undef TP

/* Whether the ranges collected for a region's draw are numbered from the start of the shared buffer (one set of
 * pointers for every region: "onebuffer") rather than from the start of the region's own vertices; the UltraFPS
 * program's pointers always start at the buffer's start. The value to add to a section's arena_off. */
static int run_base(const Region *r, int layer) {
    return g_pool_on && (g_pool_draw || g_tsh_layer) ? r->ar[layer].base : 0;
}

/* One matrix and one multi-draw for the runs collected in a region's vertices - and, unless they are in the shared
 * buffer and its pointers are set already, one bind and one set of pointers. */
static void draw_region_runs(const Region *r, int layer, const GLfloat cam_m[16], double cam_x, double cam_y, double cam_z) {
    GLfloat m16[16];
    translated(cam_m, m16, (float)((r->rx << REGION_SHIFT) * 16 - cam_x), (float)-cam_y,
               (float)((r->rz << REGION_SHIFT) * 16 - cam_z));
    glLoadMatrixf(m16);
    const Arena *a = &r->ar[layer];
    if (g_pool_on && (g_pool_draw || g_tsh_layer)) {
        if (g_ptr_buf != g_pool_buf) {
            p_bind_buffer(SC_ARRAY_BUFFER, g_pool_buf);
            terrain_pointers(0);
            g_ptr_buf = g_pool_buf;
        }
    } else {
        p_bind_buffer(SC_ARRAY_BUFFER, arena_buf(a));
        terrain_pointers(gv_size() * (size_t)arena_base(a));
        g_ptr_buf = 0;
    }
    draw_runs();
}

/* ---- the translucent layer, grouped by region where that cannot change a pixel ----------------------------------
 * The translucent sections are drawn back to front, as vanilla draws them, and a section's ranges live in its
 * region's buffer, so every change of region between two consecutive sections is a matrix, a buffer, its pointers and
 * one more multi-draw - some 10 000 cycles of this kind of driver's validation each (the performance chapter), and with
 * water in view most consecutive sections are in different regions. But the order of two draws only shows where they
 * both touch a pixel: the layer is drawn with depth writes off (each fragment is tested against the opaque depth and
 * blended, nothing it does changes what another fragment of the layer sees except the colour it blends over), so two
 * sections whose pixels cannot meet may be drawn in either order and every pixel comes out the same. So each
 * section's screen rectangle is taken - its box grown by a block on every side (a model may reach a block past its
 * own), all eight corners through this frame's modelview and projection in double, grown by two pixels (more than
 * any difference between this arithmetic and the GPU's), and the whole screen for a box reaching behind the eye -
 * and, going through the sections back to front, a later section of the region being drawn is pulled forward to join
 * it when its rectangle meets none of the sections it would be moved ahead of. Every pair of sections whose rectangles
 * meet keeps its order, so every pixel sees the same fragments in the same order. Only while depth writes are off
 * ("tlgroup", SC_GLOFF=tlgroup draws them as before). */
typedef struct TlEntry { const Region *rgn; float x0, y0, x1, y1; int r0, r1; uint8_t done; } TlEntry;
static TlEntry *g_tl;
static int g_tl_cap;
static GLint *g_tl_first;
static GLsizei *g_tl_count;
static int g_tl_runs_cap;
static int g_tl_on = -1;
static int tl_reorder_on(void) {
    if (g_tl_on < 0) glx_register("tlgroup", &g_tl_on);
    if (!g_tl_on) return 0;
    GLboolean mask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
    return mask == GL_FALSE;
}
#define TL_LOOKAHEAD 48

static int draw_translucent_grouped(const int *list, int nv, int layer, const GLfloat cam_m[16], double cam_x,
                                    double cam_y, double cam_z, float eye) {
    GLfloat pm[16];
    GLint vp[4];
    glGetFloatv(GL_PROJECTION_MATRIX, pm);
    glGetIntegerv(GL_VIEWPORT, vp);
    double mvp[16];   /* projection x modelview, column-major as GL keeps both */
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            double acc = 0.0;
            for (int k = 0; k < 4; k++) acc += (double)pm[k * 4 + r] * (double)cam_m[c * 4 + k];
            mvp[c * 4 + r] = acc;
        }
    int ne = 0, nr = 0, quads = 0;
    if (nv > g_tl_cap) { g_tl_cap = nv + 64; g_tl = xrealloc(g_tl, sizeof *g_tl * (size_t)g_tl_cap); }
    for (int k = nv - 1; k >= 0; k--) {
        const Walk *w = &g_walk[list[k]];
        Section *s = w->s;
        if (!s->vbo_ok[layer]) continue;
        float rx = (float)(cam_x - w->cx * 16), ry = (float)(cam_y - w->sy * 16), rz = (float)(cam_z - w->cz * 16);
        g_runs = 0;
        quads += push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer] + run_base(w->col->rgn, layer), 0);
        if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
        if (!g_runs) continue;
        if (nr + g_runs > g_tl_runs_cap) {
            g_tl_runs_cap = (nr + g_runs) * 2 + 256;
            g_tl_first = xrealloc(g_tl_first, sizeof(GLint) * (size_t)g_tl_runs_cap);
            g_tl_count = xrealloc(g_tl_count, sizeof(GLsizei) * (size_t)g_tl_runs_cap);
        }
        TlEntry *e = &g_tl[ne++];
        e->rgn = w->col->rgn;
        e->r0 = nr;
        memcpy(g_tl_first + nr, g_first, sizeof(GLint) * (size_t)g_runs);
        memcpy(g_tl_count + nr, g_count, sizeof(GLsizei) * (size_t)g_runs);
        nr += g_runs;
        e->r1 = nr;
        e->done = 0;
        /* the screen rectangle (window pixels) of the section's box grown by a block */
        double bx = w->cx * 16 - 1.0 - cam_x, by = w->sy * 16 - 1.0 - cam_y, bz = w->cz * 16 - 1.0 - cam_z;
        double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
        int behind = 0;
        for (int c = 0; c < 8 && !behind; c++) {
            double px = bx + (c & 1 ? 18.0 : 0.0), py = by + (c & 2 ? 18.0 : 0.0), pz = bz + (c & 4 ? 18.0 : 0.0);
            double cw = mvp[3] * px + mvp[7] * py + mvp[11] * pz + mvp[15];
            if (!(cw > 1e-3)) { behind = 1; break; }
            double sx = (mvp[0] * px + mvp[4] * py + mvp[8] * pz + mvp[12]) / cw;
            double sy = (mvp[1] * px + mvp[5] * py + mvp[9] * pz + mvp[13]) / cw;
            sx = vp[0] + (sx * 0.5 + 0.5) * vp[2];
            sy = vp[1] + (sy * 0.5 + 0.5) * vp[3];
            if (sx < x0) x0 = sx;
            if (sx > x1) x1 = sx;
            if (sy < y0) y0 = sy;
            if (sy > y1) y1 = sy;
        }
        if (behind || !(x1 - x0 < 1e7) || !(y1 - y0 < 1e7)) { x0 = y0 = -1e30; x1 = y1 = 1e30; }
        else { x0 -= 2.0; y0 -= 2.0; x1 += 2.0; y1 += 2.0; }
        e->x0 = (float)x0; e->y0 = (float)y0; e->x1 = (float)x1; e->y1 = (float)y1;
    }
    /* back to front, each region's sections pulled forward while nothing they would pass can share a pixel */
    for (int h = 0; h < ne; h++) {
        TlEntry *head = &g_tl[h];
        if (head->done) continue;
        head->done = 1;
        const Region *cur = head->rgn;
        g_runs = 0;
        for (int i = head->r0; i < head->r1; i++) {
            int st = g_tl_first[i], cn = g_tl_count[i];
            if (g_runs && g_first[g_runs - 1] + g_count[g_runs - 1] == st) g_count[g_runs - 1] += cn;
            else push_new_run(st, cn);
        }
        /* the sections passed over so far, which a pulled section must not meet: their bounding box first, then
         * each of them */
        int pass0 = h + 1, np = 0;
        float ux0 = 1e30f, uy0 = 1e30f, ux1 = -1e30f, uy1 = -1e30f;
        for (int j = h + 1; j < ne && np < TL_LOOKAHEAD; j++) {
            TlEntry *e = &g_tl[j];
            if (e->done) continue;
            int ok = 0;
            if (e->rgn == cur) {
                ok = e->x1 < ux0 || e->x0 > ux1 || e->y1 < uy0 || e->y0 > uy1;
                if (!ok) {
                    ok = 1;
                    for (int q = pass0; q < j && ok; q++) {
                        const TlEntry *b = &g_tl[q];
                        if (b->done) continue;
                        if (!(e->x1 < b->x0 || e->x0 > b->x1 || e->y1 < b->y0 || e->y0 > b->y1)) ok = 0;
                    }
                }
            }
            if (ok) {
                e->done = 1;
                for (int i = e->r0; i < e->r1; i++) {
                    int st = g_tl_first[i], cn = g_tl_count[i];
                    if (g_runs && g_first[g_runs - 1] + g_count[g_runs - 1] == st) g_count[g_runs - 1] += cn;
                    else push_new_run(st, cn);
                }
                continue;
            }
            np++;   /* passed over: later ones must not meet it */
            if (e->x0 < ux0) ux0 = e->x0;
            if (e->y0 < uy0) uy0 = e->y0;
            if (e->x1 > ux1) ux1 = e->x1;
            if (e->y1 > uy1) uy1 = e->y1;
            if (ux0 <= -1e29f && uy0 <= -1e29f && ux1 >= 1e29f && uy1 >= 1e29f) break;   /* a whole-screen section */
        }
        if (g_runs) draw_region_runs(cur, layer, cam_m, cam_x, cam_y, cam_z);
    }
    g_runs = 0;
    return quads;
}

/* ======================================================================== the far pass (render distance past FAR_NEAR)
 * The far walk's sections outside the per-frame walk's square, through the state chunks_draw_layer has set up for the
 * layer: region by region - each region's box against the frustum, then each section's - and in a region every visible
 * section's face groups into one multi-draw, as the opaque layers' near path does. The translucent layer goes region by
 * region from the farthest region in; inside a region its sections are in no particular order (water at that distance
 * is one surface, and depth writes are off). Drawn in a pass of its own before the near terrain (render_far_pass in
 * game.c), with a projection whose near plane is far enough out to give the depth buffer the precision a horizon two
 * thousand blocks away needs; the near terrain is then drawn over it after a depth clear, and since every far section
 * is outside the square the near walk covers, which holds the camera, nothing near can be behind anything far. */
typedef struct FarVis { int slot; float d2; } FarVis;
static FarVis *g_fv;
static int g_fv_cap;
static int cmp_farvis_desc(const void *a, const void *b) {
    float x = ((const FarVis *)a)->d2, y = ((const FarVis *)b)->d2;
    return x > y ? -1 : x < y;
}

static int far_draw(RenderLayer layer, const GLfloat cam_m[16], double cam_x, double cam_y, double cam_z,
                    const Frustum *f, int batched) {
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4, nr = FAR_NEAR;
    float eye = g_eye_height;
    int nv = 0, quads = 0, drawn = 0;
    if (g_fv_cap < g_frg_n) { g_fv_cap = g_frg_n + 256; g_fv = xrealloc(g_fv, sizeof *g_fv * (size_t)g_fv_cap); }
    for (int i = 0; i < g_frg_n; i++) {
        const FarRgn *fr = &g_frg[i];
        if (!fr->r) continue;
        int x0 = fr->r->rx << REGION_SHIFT, z0 = fr->r->rz << REGION_SHIFT;
        if (x0 >= ccx - nr && x0 + REGION_COLS - 1 <= ccx + nr && z0 >= ccz - nr && z0 + REGION_COLS - 1 <= ccz + nr)
            continue;                   /* wholly inside the near walk's square */
        float bx = (float)(x0 * 16 - cam_x), bz = (float)(z0 * 16 - cam_z);
        float by0 = (float)(fr->sy0 * 16 - cam_y), by1 = (float)((fr->sy1 + 1) * 16 - cam_y);
        if (f && !section_box_visible(f, bx, by0, bz, bx + REGION_COLS * 16.0f, by1, bz + REGION_COLS * 16.0f)) continue;
        double dx = x0 * 16 + REGION_COLS * 8 - cam_x, dz = z0 * 16 + REGION_COLS * 8 - cam_z;
        g_fv[nv].slot = i;
        g_fv[nv].d2 = (float)(dx * dx + dz * dz);
        nv++;
    }
    if (layer == LAYER_TRANSLUCENT && nv > 1) qsort(g_fv, (size_t)nv, sizeof *g_fv, cmp_farvis_desc);
    int vbo = g_vbo_ok && (layer != LAYER_TRANSLUCENT || translucent_vbo());
    GLfloat m16[16];
    for (int v = 0; v < nv; v++) {
        const FarRgn *fr = &g_frg[g_fv[v].slot];
        Region *r = fr->r;
        g_runs = 0;
        int rbase = vbo ? run_base(r, layer) : 0, rquads = 0, rdrawn = 0;
        for (int k = fr->start; k < fr->start + fr->count; k++) {
            Column *c = g_fwc_cols[g_frg_idx[k]];
            if (!c || c->rgn != r) continue;
            if (abs(c->cx - ccx) <= nr && abs(c->cz - ccz) <= nr) continue;   /* the near walk draws it */
            for (unsigned m = c->fw_mask; m; m &= m - 1) {
                int sy = sc_ctz(m);
                Section *s = &c->sec[sy];
                if (!s->layer[layer].count) continue;
                if (f && !section_in_frustum(f, c->cx, sy, c->cz, cam_x, cam_y, cam_z)) continue;
                rdrawn++;
                float rx = (float)(cam_x - c->cx * 16), ry = (float)(cam_y - sy * 16), rz = (float)(cam_z - c->cz * 16);
                if (!g_mt && s->lm_rev[layer] != g_lm_rev && s->layer[layer].v) {
                    recolour(&s->layer[layer]);
                    s->lm_rev[layer] = g_lm_rev;
                    s->vbo_ok[layer] = 0;    /* the uploaded copy holds the old colours */
                    g_rc_gen++;
                }
                if (vbo) {
                    if (!s->vbo_ok[layer]) {
                        int repacks = g_timing.repacks;
                        section_upload(c, sy, layer, NULL);
                        if (g_timing.repacks != repacks) {
                            /* the region moved in its buffer: what was collected is stale, the region starts over */
                            g_runs = 0;
                            quads -= rquads;
                            rquads = 0;
                            rdrawn = 0;
                            rbase = run_base(r, layer);
                            k = fr->start - 1;
                            break;
                        }
                    }
                    if (!s->vbo_ok[layer]) continue;
                    int q = push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer] + rbase, batched);
                    quads += q;
                    rquads += q;
                } else {
                    RMesh *mesh = &s->layer[layer];
                    if (!mesh->v) continue;
                    g_runs = 0;
                    int q = push_visible_groups(s, layer, rx, ry + eye, rz, 0, 0);
                    if (!g_runs) continue;
                    quads += q;
                    translated(cam_m, m16, -rx, -ry, -rz);
                    glLoadMatrixf(m16);
                    if (g_mt) {
                        glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &mesh->v->u);
                        glVertexPointer(3, GL_FLOAT, sizeof(Vertex), &mesh->v->x);
                        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(RVAttr), &mesh->a->r);
                        p_client_active_texture(SC_TEXTURE1);
                        glTexCoordPointer(2, GL_FLOAT, sizeof(RVAttr), &mesh->a->sky);
                        p_client_active_texture(SC_TEXTURE0);
                    } else {
                        glInterleavedArrays(GL_T2F_C4UB_V3F, 0, mesh->v);
                    }
                    draw_runs();
                    g_runs = 0;
                }
            }
        }
        drawn += rdrawn;
        if (vbo && g_runs) draw_region_runs(r, layer, cam_m, cam_x, cam_y, cam_z);
    }
    if (layer == LAYER_SOLID) { g_far_drawn = drawn; g_far_quads = 0; }
    g_far_quads += quads;
    return quads;
}

/* ---- the opaque layers' ranges, kept while nothing they depend on changes ------------------------------------
 * What chunks_draw_layer hands the driver for an opaque layer - per region, the vertex ranges of its sections'
 * visible face groups - is a function of the draw lists (the walk: g_walk_no, g_walk_n), of where each section's
 * vertices are (g_rc_gen), of the eye's position (group_faces_away and nothing else reads it; the direction of the
 * view only enters through the walk) and of the bridging mode. Standing still in a world that is not being rebuilt
 * none of them changes, and collecting the ranges again - a visit to every listed Section, a few thousand of them
 * spread over memory - gives the arrays it gave the frame before. They are kept per layer and handed to the same
 * draw_region_runs in the same order; a frame in which anything was uploaded, repacked or swapped in while they
 * were collected keeps nothing. Not with the per-vertex lightmap (the sections are recoloured in the loop), not in
 * a portal's view (its walk is another slot's), not under SC_CULLCHECK. "runcache" (SC_GLOFF=runcache, or "glpath
 * runcache 0") collects them every frame as before. */
typedef struct RunCache {
    int valid, walk_no, walk_n, batched, nrg, n, cap, rg_cap;
    unsigned gen;
    double cam[3];
    float eye;
    int *rg_off, *rg_base, *rg_quads;   /* per region: its first run (nrg + 1 entries), run_base, quads */
    GLint *first;
    GLsizei *count;
} RunCache;
static RunCache g_rc[LAYER_COUNT];
static int g_rc_on = -1;

static void rc_region(RunCache *rc, int ri, int rbase, int rquads) {
    if (rc->n + g_runs > rc->cap) {
        rc->cap = (rc->n + g_runs) * 2 + 1024;
        rc->first = xrealloc(rc->first, sizeof(GLint) * (size_t)rc->cap);
        rc->count = xrealloc(rc->count, sizeof(GLsizei) * (size_t)rc->cap);
    }
    if (g_runs) {
        memcpy(rc->first + rc->n, g_first, sizeof(GLint) * (size_t)g_runs);
        memcpy(rc->count + rc->n, g_count, sizeof(GLsizei) * (size_t)g_runs);
    }
    rc->n += g_runs;
    rc->rg_off[ri + 1] = rc->n;
    rc->rg_base[ri] = rbase;
    rc->rg_quads[ri] = rquads;
}

/* render_lod.h: the far pass's layer */
int chunks_draw_far(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f) {
    if (!g_far_on || !g_frg_n || (int)layer < 0 || layer >= LAYER_COUNT) return 0;
    g_draw_far = 1;
    int q = chunks_draw_layer(layer, cam_x, cam_y, cam_z, f);
    g_draw_far = 0;
    return q;
}

int chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f) {
    if ((int)layer < 0 || layer >= LAYER_COUNT) return 0;
    vbo_init();
    cullcheck_on();                 /* resolve SC_CULLCHECK before the first group is skipped */
    static int probed;
    if (!probed) {
        probed = 1;
        qt_probe();                 /* which triangles this driver's GL_QUADS are (see draw_runs_tri) */
        persist_init();             /* and the staging ring, where the GL has buffer storage */
        ring_init();
    }
    double tm0 = render_now_seconds();
    /* setupTerrain runs once a frame, before the solid layer; its walk only when displayListEntitiesDirty - the
     * view moved or turned, or sections were uploaded, dropped or are waiting to be built */
    static double last_cam[3] = {1e300, 1e300, 1e300};
    static Frustum last_fr;
    static float last_look[3], last_eye;
    static int last_spec = -1;
    if (g_pv_depth > 0 && !g_draw_far) {
        if (layer == LAYER_SOLID) setup_terrain(cam_x, cam_y, cam_z, f);
    } else if (!g_draw_far && (layer == LAYER_SOLID || g_frame_no == 0)) {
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

    if (back_to_front && !g_draw_far && !g_pv_depth) resort_translucent(cam_x, cam_y, cam_z);   /* a portal view keeps the main order */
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
    /* the region buffers' ranges as indexed triangles (draw_runs_tri); the client-array path stays GL_QUADS */
    g_qt_layer = g_vbo_ok && g_qt_pattern >= 0 && g_qt_on && (!back_to_front || translucent_vbo());
    if (g_qt_layer) p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, g_qt_ibo);
    if (g_draw_far) {
        quads += far_draw(layer, cam_m, cam_x, cam_y, cam_z, f, batched);   /* the far pass (render_lod.h) */
        if (g_vbo_ok) p_bind_buffer(SC_ARRAY_BUFFER, 0);
    } else if (g_vbo_ok && back_to_front && translucent_vbo()) {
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
                g_rc_gen++;
            }
            if (!s->vbo_ok[layer]) section_upload(w->col, w->sy, layer, NULL);
        }
        if (tl_reorder_on()) {
            quads += draw_translucent_grouped(list, nv, layer, cam_m, cam_x, cam_y, cam_z, eye);
        } else {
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
                quads += push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer] + run_base(cur, layer), 0);
                if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
            }
            if (cur && g_runs) draw_region_runs(cur, layer, cam_m, cam_x, cam_y, cam_z);
        }
        p_bind_buffer(SC_ARRAY_BUFFER, 0);   /* leave client-array state as the rest of the renderer expects */
    } else if (g_vbo_ok && !back_to_front) {
        /* one matrix, one buffer, one set of pointers and one multi-draw per region (see the arena section) */
        int kend = g_rg_n[layer] ? g_rg_start[layer][g_rg_n[layer]] : 0;
        if (g_rc_on < 0) glx_register("runcache", &g_rc_on);
        RunCache *rc = &g_rc[layer];
        int nrg = g_rg_n[layer];
        int rc_use = g_rc_on && g_mt && !g_pv_depth && g_cullcheck <= 0;
        int rc_hit = rc_use && rc->valid && rc->walk_no == g_walk_no && rc->walk_n == g_walk_n && rc->gen == g_rc_gen &&
                     rc->batched == batched && rc->nrg == nrg && rc->eye == eye && rc->cam[0] == cam_x &&
                     rc->cam[1] == cam_y && rc->cam[2] == cam_z;
        for (int ri = 0; rc_hit && ri < nrg; ri++)
            if (run_base(g_rg[layer][ri], layer) != rc->rg_base[ri]) rc_hit = 0;
        if (rc_hit) {
            for (int ri = 0; ri < nrg; ri++) {
                int n = rc->rg_off[ri + 1] - rc->rg_off[ri];
                if (!n) continue;
                if (n > g_runs_cap) {
                    g_runs_cap = n + 1024;
                    g_first = xrealloc(g_first, sizeof(GLint) * (size_t)g_runs_cap);
                    g_count = xrealloc(g_count, sizeof(GLsizei) * (size_t)g_runs_cap);
                }
                memcpy(g_first, rc->first + rc->rg_off[ri], sizeof(GLint) * (size_t)n);
                memcpy(g_count, rc->count + rc->rg_off[ri], sizeof(GLsizei) * (size_t)n);
                g_runs = n;
                quads += rc->rg_quads[ri];
                draw_region_runs(g_rg[layer][ri], layer, cam_m, cam_x, cam_y, cam_z);
            }
            nrg = 0;                /* the loop below has nothing left to do */
        }
        unsigned rc_gen0 = g_rc_gen;
        rc->valid = rc_hit;
        if (rc_use && !rc_hit) {
            if (rc->rg_cap < nrg + 1) {
                rc->rg_cap = nrg + 65;
                rc->rg_off = xrealloc(rc->rg_off, sizeof(int) * (size_t)rc->rg_cap);
                rc->rg_base = xrealloc(rc->rg_base, sizeof(int) * (size_t)rc->rg_cap);
                rc->rg_quads = xrealloc(rc->rg_quads, sizeof(int) * (size_t)rc->rg_cap);
            }
            rc->n = 0;
            rc->rg_off[0] = 0;
        }
        for (int ri = 0; ri < nrg; ri++) {
            Region *r = g_rg[layer][ri];
            g_runs = 0;
            int rbase = run_base(r, layer), rquads = 0;
            for (int k = g_rg_start[layer][ri]; k < g_rg_start[layer][ri + 1]; k++) {
                /* The sections come in buffer order, which is no order in memory: ask for the ones a few places
                 * ahead (flags and face groups) while this one is submitted. Only a hint; it changes nothing. */
                if (k + 6 < kend) {
                    const Section *ps = g_rg_ent[layer][k + 6].s;
                    sc_prefetch(ps);
                    sc_prefetch(&ps->group[layer][0]);
                    sc_prefetch(&ps->group[layer][4]);
                }
                const DrawEnt *w = &g_rg_ent[layer][k];
                Section *s = w->s;
                if (!g_mt && s->lm_rev[layer] != g_lm_rev) {
                    recolour(&s->layer[layer]);
                    s->lm_rev[layer] = g_lm_rev;
                    s->vbo_ok[layer] = 0;    /* the uploaded copy holds the old colours */
                    g_rc_gen++;
                }
                if (!s->vbo_ok[layer]) {
                    int repacks = g_timing.repacks;
                    section_upload(w->col, w->sy, layer, NULL);
                    if (g_timing.repacks != repacks) {
                        /* the upload repacked the region (arena_repack), which can move its range and every section
                         * in it: the ranges collected so far are stale, so the region is collected again */
                        g_runs = 0;
                        quads -= rquads;
                        rquads = 0;
                        rbase = run_base(r, layer);
                        k = g_rg_start[layer][ri] - 1;
                        continue;
                    }
                }
                if (!s->vbo_ok[layer]) continue;
                float rx = (float)(cam_x - w->cx * 16), ry = (float)(cam_y - w->sy * 16), rz = (float)(cam_z - w->cz * 16);
                int q = push_visible_groups(s, layer, rx, ry + eye, rz, s->arena_off[layer] + rbase, batched);
                quads += q;
                rquads += q;
                if (g_cullcheck > 0) cullcheck_section(s, layer, rx, ry + eye, rz);
            }
            if (rc_use) rc_region(rc, ri, rbase, rquads);
            if (!g_runs) continue;
            draw_region_runs(r, layer, cam_m, cam_x, cam_y, cam_z);
        }
        if (rc_use && !rc_hit && g_rc_gen == rc_gen0) {   /* nothing moved while they were collected: next frame's too */
            rc->valid = 1;
            rc->walk_no = g_walk_no; rc->walk_n = g_walk_n; rc->gen = g_rc_gen; rc->batched = batched;
            rc->nrg = g_rg_n[layer]; rc->eye = eye;
            rc->cam[0] = cam_x; rc->cam[1] = cam_y; rc->cam[2] = cam_z;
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
    if (g_qt_layer) { p_bind_buffer(SC_ELEMENT_ARRAY_BUFFER, 0); g_qt_layer = 0; }
    g_ptr_buf = 0;                  /* the rest of the renderer sets pointers of its own */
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

    if (g_draw_far) return quads;           /* the far pass counts its own (far_draw) */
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

void chunks_stats(ChunkStats *out) {
    if (!out) return;
    *out = g_stats;
    if (g_far_on) { out->sections_visible += g_far_drawn; out->quads += g_far_quads; }   /* the far pass's */
}

/* The "mem" script op's breakdown (UltraFPS measurements): bytes the section meshes hold on the CPU per layer, the
 * bytes of vertices in the region buffers (all layers) and the bytes those buffers were allocated with. Walks every
 * column and region, so only an instrument. */
void chunks_mesh_bytes(long long cpu[LAYER_COUNT], long long *gpu_vertices, long long *gpu_allocated) {
    for (int l = 0; l < LAYER_COUNT; l++) cpu[l] = 0;
    *gpu_vertices = *gpu_allocated = 0;
    for (int h = 0; h < RGN_BUCKETS; h++)
        for (Region *r = g_rgns[h]; r; r = r->next)
            for (int l = 0; l < LAYER_COUNT; l++)
                *gpu_allocated += (long long)r->ar[l].cap * (long long)gv_size();
    for (int h = 0; h < 2 * COL_BUCKETS; h++)   /* the live columns, then the parked ones */
        for (Column *c = h < COL_BUCKETS ? g_cols[h] : g_parked[h - COL_BUCKETS]; c; c = c->next)
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++)
                for (int l = 0; l < LAYER_COUNT; l++) {
                    const RMesh *m = &c->sec[sy].layer[l];
                    if (m->v) cpu[l] += (long long)m->cap * (long long)(sizeof(Vertex) + sizeof(RVAttr));
                    *gpu_vertices += (long long)c->sec[sy].arena_cnt[l] * (long long)gv_size();
                }
}

int chunks_take_updated_count(void) { int n = g_chunks_updated; g_chunks_updated = 0; return n; }

int chunks_builds_pending(void) {
    if (!g_pool_ready) return 0;
    sc_mutex_lock(&g_q_lock);
    int n = g_todo_count + g_running;
    sc_mutex_unlock(&g_q_lock);
    /* and the high profile's prefetch walk, until it has nothing left to queue (or no memory to queue it with) */
    if (memp_mesh_prefetch() && g_pf_on && !g_pf_starved && (g_pf_head < g_pf_n || g_pf_cand_pos < g_pf_cand_n)) n++;
    return n;
}

/* [gui] ChunkRenderDispatcher.getDebugInfo for the F3 screen: the builds waiting (queueChunkUpdates), the finished
 * ones waiting to be uploaded (queueChunkUploads) and the idle builders (queueFreeRenderBuilders); threads 0 means
 * the single-threaded form */
void chunks_dispatch_info(int *pending, int *uploads, int *free_builders, int *threads) {
    int up = 0;
    sc_mutex_lock(&g_q_lock);
    for (BuildJob *j = g_done_head; j; j = j->next) up++;
    *pending = g_todo_count;
    *uploads = up;
    *free_builders = g_workers - g_running;
    *threads = g_workers;
    sc_mutex_unlock(&g_q_lock);
}
