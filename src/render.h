/* render.h - world rendering: chunk meshes (RenderGlobal/RenderChunk/ChunkRenderDispatcher/BlockRendererDispatcher/
 * BlockModelRenderer/BlockFluidRenderer/BlockColors) and GL helpers shared by the frame renderer and GUI.
 *
 * GL requirements: OpenGL 1.1 fixed function only (client-side vertex arrays, glDrawArrays, display lists allowed).
 * No VBOs, no shaders, no multitexture. The lightmap (EntityRenderer.updateLightmap) is applied on the CPU:
 * every chunk vertex stores its base colour (tint * AO/shade) and interpolated lightmap coords (sky, block in 0..15
 * float space); colours are recomputed from the current 16x16 lightmap when it changes. */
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
/* Rebuild dirty sections, nearest first, spending at most budget_seconds; also drops meshes out of range. */
void chunks_update(double cam_x, double cam_y, double cam_z, double budget_seconds);
/* Marks sections containing the block range for rebuild (RenderGlobal.markBlocksForUpdate: range grown by 1). */
void chunks_mark_dirty(int x0, int y0, int z0, int x1, int y1, int z1);
/* Current lightmap: 256 entries, index = sky * 16 + block (texel x = block, y = sky), RGB bytes, as EntityRenderer.updateLightmap computes. */
void chunks_set_lightmap(const uint8_t *rgb256);
/* Draws one layer with the atlas bound by the caller. Translucent layer is depth-sorted per section back-to-front
 * and per-quad sorted when the camera moves more than 1 block (RenderChunk.resortTransparency). Returns quads drawn. */
int  chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f);
/* the view entity's eye height: cam_y above is the feet position (the modelview applies -eyeHeight separately),
 * so the back-face group test needs this to know where the eye actually is. Set once per frame before drawing. */
void chunks_set_eye_height(float eye);
typedef struct { int sections_total, sections_visible, sections_built_last, quads; } ChunkStats;
void chunks_stats(ChunkStats *out);

/* Block tint (BlockColors.colorMultiplier) for world blocks; x/y/z used for biome colours. Returns 0xRRGGBB. */
int  block_color_multiplier(BState s, World *w, int x, int y, int z, int tint_index);
/* Item tint (ItemColors) for GUI/item rendering, from id/damage only (no NBT). */
int  item_color_multiplier(int item_id, int damage, int tint_index);
/* ItemColors with the stack's NBT: dyed leather, potion/tipped arrow colours, spawn eggs, firework stars, map colour. */
int  item_stack_color_multiplier(const ItemStack *st, int tint_index);
/* Stash the stack about to be drawn so blockrender_item_model (which only receives id/damage) applies its NBT tints;
 * models_get_item_overridden calls this for every stack whose model it resolves. */
void render_item_tint_context(const ItemStack *st);
int  render_item_tint_lookup(int item_id, int damage, int tint_index);

/* Renders a single block model immediately at the origin with a uniform brightness (item rendering, falling blocks,
 * block breaking overlay uses override sprite). light = packed lightmap coords (sky<<20|block<<4) or -1 for full bright. */
void blockrender_model_immediate(BState s, World *w, int x, int y, int z, int light, const Sprite *override_sprite, float alpha);
void blockrender_item_model(const BakedModel *m, int item_id, int damage, float brightness);

/* binds the enchantment glint texture with squared RGB (render_glint.c), for GL_ONE, GL_ONE blending of texel^2 */
void render_bind_glint_squared(void);

#endif
