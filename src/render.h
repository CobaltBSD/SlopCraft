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

#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

/* Interleaved vertex used by all immediate geometry. Upload via glInterleavedArrays(GL_T2F_C4UB_V3F, ...). */
typedef struct { float u, v; uint8_t r, g, b, a; float x, y, z; } Vertex;

typedef struct VertexBuf { Vertex *v; int count, cap; } VertexBuf;
void vb_clear(VertexBuf *b);
void vb_push(VertexBuf *b, float x, float y, float z, float u, float v, uint32_t argb);
void vb_draw(const VertexBuf *b, GLenum mode);   /* GL_QUADS / GL_TRIANGLES / GL_LINES */
void vb_free(VertexBuf *b);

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
/* Draws one layer with the atlas bound by the caller. Translucent layer is depth-sorted per section back-to-front
 * and per-quad sorted when the camera moves more than 1 block (RenderChunk.resortTransparency). Returns quads drawn. */
int  chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f);
/* the view entity's eye height: cam_y above is the feet position (the modelview applies -eyeHeight separately),
 * so the back-face group test needs this to know where the eye actually is. Set once per frame before drawing. */
void chunks_set_eye_height(float eye);
/* setupTerrain's other inputs: EntityPlayer.isSpectator() of the local player and RenderGlobal.getViewVector. */
void chunks_set_view(int spectator, float look_x, float look_y, float look_z);
typedef struct { int sections_total, sections_visible, sections_built_last, quads; } ChunkStats;
void chunks_stats(ChunkStats *out);
/* the section meshes' CPU bytes per layer, and the bytes of vertices in the region buffers and allocated for them
 * (the "mem" script op) */
void chunks_mesh_bytes(long long cpu[LAYER_COUNT], long long *gpu_vertices, long long *gpu_allocated);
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
                 int runs, regions; } ChunkTiming;
    /* u_drop/dropped: the col_free half of u_cols. repacks/repacks_cpu: arena_repack calls this frame, and how
     * many of them took the re-upload-from-the-CPU path rather than glCopyBufferSubData. */
void chunks_timing(ChunkTiming *out);

/* Block tint (BlockColors.colorMultiplier) for world blocks; x/y/z used for biome colours. Returns 0xRRGGBB. */
int  block_color_multiplier(BState s, World *w, int x, int y, int z, int tint_index);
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
int chunks_debug_group(int layer, int face, int *start, int *count, float *plane_min, float *plane_max);
int chunks_debug_rendered_sections(const int *layers, int n);
int chunks_debug_settle(double cam_x, double cam_y, double cam_z, int max_passes);
int chunks_debug_walk_reach(double cam_x, double cam_y, double cam_z, int spectator, int max_passes);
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
