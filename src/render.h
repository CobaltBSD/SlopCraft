/* render.h - world rendering: chunk meshes (RenderGlobal/RenderChunk/ChunkRenderDispatcher/BlockRendererDispatcher/
 * BlockModelRenderer/BlockFluidRenderer/BlockColors) and GL helpers shared by the frame renderer and GUI.
 *
 * GL requirements: OpenGL 1.1 fixed function (client-side vertex arrays, glDrawArrays, display lists allowed), no
 * shaders. The chunk renderer alone uses vertex buffers (1.5), multitexture (1.3) and glMultiDrawArrays (1.4) when
 * the driver has them and falls back to 1.1 without. Every chunk vertex stores its base colour (tint * AO/shade) and
 * interpolated lightmap coords (sky, block); terrain samples the lightmap (EntityRenderer.updateLightmap) as a
 * texture on unit 1, or without multitexture recomputes vertex colours on the CPU when it changes. */
#ifndef SC_RENDER_H
#define SC_RENDER_H

#include <stdint.h>
#include "block.h"
#include "world.h"
#include "model.h"

#include "gl_include.h"   /* <GL/gl.h>, without <windows.h> */

/* Interleaved vertex used by all immediate geometry. Upload via glInterleavedArrays(GL_T2F_C4UB_V3F, ...). */
typedef struct { float u, v; uint8_t r, g, b, a; float x, y, z; } Vertex;

typedef struct VertexBuf { Vertex *v; int count, cap; } VertexBuf;
void vb_clear(VertexBuf *b);
void vb_push(VertexBuf *b, float x, float y, float z, float u, float v, uint32_t argb);
void vb_draw(const VertexBuf *b, GLenum mode);   /* GL_QUADS / GL_TRIANGLES / GL_LINES */

/* ---------------- section meshes: the internals render_util.c, render_block.c and render_chunks.c share ---------------- */
/* one layer of a chunk section's CPU mesh: the vertices and, per vertex, the lightmap coordinates and the base colour
 * the lightmap is applied to */
typedef struct RVAttr { float sky, blk; uint8_t r, g, b, a; } RVAttr;
typedef struct RMesh { Vertex *v; RVAttr *a; int count, cap; } RMesh;
/* render_util.c */
void   rmesh_reserve(RMesh *m, int extra);
void   rmesh_push(RMesh *m, float x, float y, float z, float u, float v,
                  uint8_t r, uint8_t g, uint8_t b, uint8_t a, float sky, float blk);
void   rmesh_free(RMesh *m);
void   lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]);
double render_now_seconds(void);                                       /* a monotonic clock, in seconds */
int    render_packed_light(World *w, BState s, int x, int y, int z);   /* Block.getPackedLightmapCoords */
/* the same, the mesh build's section cache read directly (NULL: through the world calls); g_mesh_direct is
 * SC_MESHDIRECT (0: the mesher's reads go through world_get_state / world_get_light_for, the measuring arm) */
int    render_packed_light_sc(const WorldSectionCache *sc, World *w, BState s, int x, int y, int z);
extern int g_mesh_direct;
/* render_block.c: BlockRendererDispatcher.renderBlock into a section mesh */
int    blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
int    blockrender_block_hidden(World *w, BState stored, int x, int y, int z, BState *memo, int *memo_ok);
void   blockrender_reset_cache(void);

/* 6 planes (a,b,c,d) with a*x+b*y+c*z+d >= 0 inside; built from the current GL projection*modelview */
typedef struct { float p[6][4]; } Frustum;
void frustum_from_gl(Frustum *f);
int  frustum_box_visible(const Frustum *f, float x0, float y0, float z0, float x1, float y1, float z1);

/* ---------------- chunk renderer (render_chunks.c) ---------------- */
typedef struct RenderSettings {
    int render_distance;     /* chunks */
    int smooth_lighting;     /* ambientOcclusion option: 0 off, 1 min, 2 max (both >0 use AO like vanilla) */
    int fancy_graphics;      /* affects leaves layer/opacity and fluid face culling like vanilla */
    int mipmap_levels;
    int biome_blend;         /* BiomeColorHelper 3x3 averaging (always on in vanilla) */
} RenderSettings;

void chunks_init(World *w, const RenderSettings *s);
void chunks_shutdown(void);
void chunks_settings_changed(const RenderSettings *s);         /* rebuild everything */
void chunks_quiesce(void);                                    /* wait for the batcher threads (a resource reload) */
/* Rebuild dirty sections, nearest first, spending at most budget_seconds; also drops meshes out of range. */
void chunks_update(double cam_x, double cam_y, double cam_z, double budget_seconds);
/* Marks sections containing the block range for rebuild (RenderGlobal.markBlocksForUpdate: range grown by 1). */
void chunks_mark_dirty(int x0, int y0, int z0, int x1, int y1, int z1);
void chunks_light_set(int x, int y, int z);   /* RenderGlobal.notifyLightSet: remembered until chunks_light_tick */
void chunks_light_tick(void);                 /* RenderGlobal.updateClouds' setLightUpdates pass */
int  chunks_light_pending(void);              /* setLightUpdates.size(), the F3 "L:" */
/* Current lightmap: 256 entries, index = sky * 16 + block (texel x = block, y = sky), RGB bytes, as EntityRenderer.updateLightmap computes. */
void chunks_set_lightmap(const uint8_t *rgb256);
/* The same lightmap as a texture on unit 1 for entities, block entities and the hand (EntityRenderer.enableLightmap
 * + OpenGlHelper.setLightmapTextureCoords). chunks_lightmap_tex is 0 without multitexture; the others are then no-ops. */
int  chunks_lightmap_tex(void);
void chunks_lightmap_bind(int on);
void chunks_lightmap_coords(int packed);       /* sky << 20 | block << 4 */
void chunks_lightmap_texturing(int on);
/* whether a section is in the last visibility walk (renderInfos) and/or built; see render_chunks.c */
int  chunks_section_rendered(int cx, int sy, int cz, int in_walk, int compiled);
int  chunks_section_walk_index(int cx, int sy, int cz);     /* place in renderInfos, -1 when not reached */
/* the chunk of the column at (cx, cz) of w (the world the renderer draws) as this frame's drop pass found it, for a
 * pass that only cares about chunks the renderer has a column for (a section without a column is never rendered):
 * *known = 0 when the answer is not known (outside the window, no drop pass yet, or a chunk or column came or went
 * since) - then ask the world */
Chunk *chunks_column_chunk(const World *w, int cx, int cz, int *known);
/* Draws one layer with the atlas bound by the caller. Translucent layer is depth-sorted per section back-to-front
 * and per-quad sorted when the camera moves more than 1 block (RenderChunk.resortTransparency). Returns quads drawn. */
int  chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f);
/* the view entity's eye height: cam_y above is the feet position (the modelview applies -eyeHeight separately),
 * so the back-face group test needs this to know where the eye actually is. Set once per frame before drawing. */
void chunks_set_eye_height(float eye);
/* setupTerrain's other inputs: EntityPlayer.isSpectator() of the local player and RenderGlobal.getViewVector. */
void chunks_set_view(int spectator, float look_x, float look_y, float look_z);
/* render_portal.c: a portal view's walk starts from these n sections (cx, sy, cz: where the exit is) with no occlusion
 * culling, and is kept apart from the main view's; n = 0 ends that view (views nest: the main walk is back when the
 * outermost ends). What such a view reached unbuilt is queued by the next chunks_update. */
void chunks_portal_view(const int (*seeds)[3], int n);
int  chunks_portal_view_active(void);
/* render_portal.c: a portal view's frustum, its side planes through the remote eye and the exit (portal.h) */
extern void (*g_portal_frustum_hook)(Frustum *f);
typedef struct { int sections_total, sections_visible, sections_built_last, quads; } ChunkStats;
void chunks_stats(ChunkStats *out);
/* the section meshes' CPU bytes per layer, and the bytes of vertices in the region buffers and allocated for them
 * (the "mem" script op) */
void chunks_mesh_bytes(long long cpu[LAYER_COUNT], long long *gpu_vertices, long long *gpu_allocated);
/* the memory profile (memprofile.h): the parked columns (high) - how many, and the bytes counted when they were
 * parked; and what a change of profile does at once (the parked columns go unless it is high, the CPU mesh copies
 * when it is low, the prefetch walk starts again) */
void chunks_parked(int *columns, long long *bytes);
/* section builds queued or running on the batcher threads, and the high profile's prefetch walk while it has sections
 * left to queue (0 when the renderer has nothing to do) */
int chunks_builds_pending(void);
/* the GPU's free memory as the high profile reads it (GL_NVX_gpu_memory_info, GL_ATI_meminfo), -1 where the driver
 * does not say or the profile is not high; the GL thread only */
long long chunks_gpu_free(void);
void chunks_memory_profile_changed(void);
/* SC_STREAMLOG's frontier diagnosis: over the render-distance square, how many loaded chunks have no Column at all
 * (the walk stops dead at those), how many of their sections are unbuilt, how many have a build in flight, and how
 * deep the batcher queue is. A world that has stopped growing short of its final section count is one of these
 * four; which one says whose fault it is. Walks the square, so only an instrument. */
void chunks_frontier(int *no_column, int *unbuilt, int *in_flight, int *queue_depth);
/* SC_EDITLAG=1: the local player has just broken or placed the block at (x, y, z). The next rebuild of the section
 * that holds it is timed from here and logged, which is how long that edit took to appear. Nothing but the log
 * depends on it, and with SC_EDITLAG unset it returns on its first line. */
void chunks_note_edit(int x, int y, int z);
/* RenderChunk.renderChunksUpdated: sections rebuilt since the last call, which resets it (Minecraft.debug, 1/s) */
int  chunks_take_updated_count(void);
void chunks_dispatch_info(int *pending, int *uploads, int *free_builders, int *threads);   /* [gui] the F3 pC / pU / aB */
/* Frame-timing instrumentation (SC_FRAMELOG): seconds spent in the last frame in chunks_update (collect + queue),
 * the visibility walk, list building/sorting, and GL submission (all layers), plus the walks run so far. */
typedef struct { double update, walk, list, draw; int walks, uploads; double u_collect, u_free, u_cols, u_scan, u_queue;
                 double u_drop; int dropped, repacks, repacks_cpu;
                 /* draw_runs: the vertex ranges submitted and the regions bound over all four layers of a frame.
                  * How many ranges one region's buffer breaks into says how densely the sections being drawn sit in
                  * it, which is what a glMultiDrawArrays costs beyond its vertices. */
                 int runs, regions;
                 /* u_upload: the time in the region buffers' uploads themselves (arena_write: packing on this thread
                  * where it still packs, glBufferSubData or the staging ring's copy), wherever in the frame they ran */
                 double u_upload; } ChunkTiming;
    /* u_drop/dropped: the col_free half of u_cols. repacks/repacks_cpu: arena_repack calls this frame, and how
     * many of them took the re-upload-from-the-CPU path rather than glCopyBufferSubData. */
void chunks_timing(ChunkTiming *out);

/* The far ring (render_lod.h): a render distance past 32, which only a mod's maximum allows. chunks_far_active says the
 * renderer is in it (the per-frame walk stops at 32 and the far walk has the rest); chunks_draw_far draws one layer of
 * the far walk's sections outside the near square, in the far pass, with the caller's projection and the layer's GL
 * state as for chunks_draw_layer; chunks_column_covered is whether the chunk renderer draws that column (its topmost
 * section with blocks is built), for the horizon; chunks_far_stats are the far ring's figures (sc.view.stats). */
int  chunks_far_active(void);
int  chunks_draw_far(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f);
int  chunks_column_covered(int cx, int cz);
typedef struct ChunksFarStats {
    int near_radius;           /* the per-frame walk's radius: the render distance, at most 32 */
    int far_columns, far_sections;   /* what the last finished far walk reached */
    int far_drawn;             /* its sections with geometry drawn in the last far pass */
    int walks, walk_entries;   /* far walks finished, and the last one's length in sections */
    double walk_ms;            /* the last one's time, all its slices together */
    int freed;                 /* far columns freed so far for being out of the walks' reach (far_sweep) */
    /* [0] inside the near square, [1] the far ring: render columns, built sections, their region-buffer bytes; and
     * the far ring's sections built with reduced detail */
    int columns[2], built[2], lite, buried;   /* buried: far sections wholly below their column's lowest surface */
    long long buried_bytes;
    long long vertex_bytes[2];
} ChunksFarStats;
void chunks_far_stats(ChunksFarStats *out);
/* the far walk's view cone: the field of view's half diagonal in degrees (game.c, each frame of the far pass) */
void chunks_set_far_cone(float half_diagonal_degrees);
/* the far ring's detail: 0 full (the default), 1 reduced - fast-graphics leaves and no plants past 32 chunks (any
 * thread: chunks_update takes it in and builds the far ring again) */
void chunks_set_far_detail(int reduced);
int  chunks_far_detail(void);

/* Block tint (BlockColors.colorMultiplier) for world blocks; x/y/z used for biome colours. Returns 0xRRGGBB. */
int  block_color_multiplier(BState s, World *w, int x, int y, int z, int tint_index);
/* BiomeColorHelper's 3x3 average on or off (UltraFPS "Biome Blend"; render_chunks.c sets it with the settings) */
void render_colors_set_biome_blend(int enabled);
/* Item tint (ItemColors) for GUI/item rendering, from id/damage only (no NBT). */
int  item_color_multiplier(int item_id, int damage, int tint_index);
/* [luasys] BlockColors / ItemColors.colorMultiplier as a mod asks them: 0xRRGGBB, or -1 where no handler answers */
int  block_color_multiplier_raw(BState s, World *w, int x, int y, int z, int tint_index);
int  item_color_multiplier_raw(int item_id, int damage, int tint_index);
/* vanilla's own ItemColors handlers, whoever has the item now: 0xRRGGBB, or -1 untinted (the Forge layer's map) */
int  item_color_vanilla_raw(int item_id, int damage, int tint_index);
int  item_stack_color_vanilla(const ItemStack *st, int tint_index);
/* ItemColors with the stack's NBT: dyed leather, potion/tipped arrow colours, spawn eggs, firework stars, map colour. */
int  item_stack_color_multiplier(const ItemStack *st, int tint_index);
/* Stash the stack about to be drawn so blockrender_item_model (which only receives id/damage) applies its NBT tints;
 * models_get_item_overridden calls this for every stack whose model it resolves. */
void render_item_tint_context(const ItemStack *st);
int  render_item_tint_lookup(int item_id, int damage, int tint_index);
/* [luasys] a mod's IItemColor asked with the whole stack as it is drawn (render_colors.c): 1 and *out when it answers */
extern int (*g_mods_item_stack_color_hook)(const struct ItemStack *st, int tint, int *out);

/* Renders a single block model immediately at the origin with a uniform brightness (item rendering, falling blocks,
 * block breaking overlay uses override sprite). light = packed lightmap coords (sky<<20|block<<4) or -1 for full bright. */
void blockrender_model_immediate(BState s, World *w, int x, int y, int z, int light, const Sprite *override_sprite, float alpha);
void blockrender_item_model(const BakedModel *m, int item_id, int damage, float brightness);
void blockrender_item_model_rgb(const BakedModel *m, int item_id, int damage, const float light[3]);

/* binds the enchantment glint texture with squared RGB (render_glint.c), for GL_ONE, GL_ONE blending of texel^2 */
void render_bind_glint_squared(void);
/* binds the glint and sets its blend: GL_SRC_COLOR, GL_ONE where the driver has it (returns 0), else the squared
 * texture with GL_ONE, GL_ONE (returns 1: the caller squares its colour) */
int  render_glint_begin(void);

/* item_props.c */
const BakedModel *item_model_for(const ItemStack *st, Entity *holder, World *world);

/* render_chunks.c */
const uint8_t *chunks_lightmap_table(void);   /* the lightmap chunks_set_lightmap was last given */
/* tests: builds one section on this thread; chunks_debug_vertex: x,y,z,u,v,r,g,b,sky,blk of its vertices */
int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
int chunks_debug_vertex(int layer, int index, float out[10]);
int chunks_debug_group(int layer, int face, int *start, int *count, float *plane_min, float *plane_max);
int chunks_debug_rendered_sections(const int *layers, int n);
int chunks_debug_settle(double cam_x, double cam_y, double cam_z, int max_passes);
int chunks_debug_walk_reach(double cam_x, double cam_y, double cam_z, int spectator, int max_passes);
/* tests: one portal view's walk (chunks_portal_view around setup_terrain, as a remote pass's solid layer runs it), with
 * no frustum; returns the sections with geometry it reached */
int chunks_debug_portal_walk(const int (*seeds)[3], int n, double cam_x, double cam_y, double cam_z);
int chunks_debug_resort(int cx, int sy, int cz, double cam_x, double cam_y, double cam_z);
int chunks_debug_group_faces_away(int layer, int face, float rx, float ry_eye, float rz);

/* render_entities.c */
void render_entities_register(void);   /* items, falling blocks, primed TNT */
void render_particle_entity(Entity *e, double x, double y, double z, float yaw, float partial, int packed_light, int shadow);
void render_particle_mob_appearance(World *w, Entity *view, float partial, float f8);
void item_renderer_reset_equipped(int hand);   /* ItemRenderer.resetEquippedProgress */
float item_renderer_equipped(int hand, float *prev);
void render_damage_tick(void);   /* RenderGlobal.updateClouds (damaged block cleanup) */
int render_damaged_list(int (*out)[4], int max);   /* RenderGlobal.damagedBlocks */

/* render_glint.c */
int item_has_effect(const ItemStack *st);
void render_item_glint(const BakedModel *m);

#endif
