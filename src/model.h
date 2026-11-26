/* model.h - block/item model loading and baking (ModelBakery, ModelBlock, FaceBakery, blockstate json incl. multipart)
 * plus the block texture atlas (TextureMap). */
#ifndef SC_MODEL_H
#define SC_MODEL_H

#include <stdint.h>
#include "block.h"
#include "mathx.h"

/* A baked quad in block-local coordinates (0..1 cube space, may exceed for some models). */
typedef struct BakedQuad {
    float pos[4][3];
    float uv[4][2];          /* atlas UVs */
    Facing face;             /* EnumFacing of the quad after rotation (for culling/shading) */
    int8_t tint_index;       /* -1 = none */
    uint8_t shade;           /* apply directional diffuse shading */
    int8_t cull_face;        /* -1 = none, else Facing: skip when that neighbour side is hidden */
    uint16_t sprite;         /* sprite index in the atlas */
    uint8_t has_color;       /* the vertices carry a colour of their own (Forge's UnpackedBakedQuad, a vertex format's
                              * COLOR element: ModelFluid's fluid colour), which the tint and the shading multiply and
                              * whose alpha is the vertex's; 0 for every vanilla quad (white, opaque: drawn as before) */
    uint32_t color[4];       /* ARGB per vertex, when has_color */
} BakedQuad;

typedef struct BakedModel {
    BakedQuad *quads;        /* general (cullface == -1) and face quads all together */
    int quad_count;
    uint8_t ambient_occlusion;
    uint8_t gui_3d;
    uint16_t particle_sprite;
    /* item display transforms (ItemCameraTransforms), in render_mobs.h's XFS_ order: gui, ground, fixed,
     * thirdperson_right, firstperson_right, head, thirdperson_left, firstperson_left */
    float display[8][9];     /* rotation xyz, translation xyz, scale xyz */
    uint8_t has_display[8];
    int builtin;             /* builtin/entity or builtin/generated */
} BakedModel;

/* A variant list with weights (random selection per block position like WeightedBakedModel),
 * or a multipart combination resolved per state. */
typedef struct ModelVariantSet {
    BakedModel **models;
    int *weights;
    int count;
    int total_weight;
} ModelVariantSet;

typedef struct Sprite {
    char name[96];           /* e.g. "blocks/stone" */
    int x, y, w, h;          /* pixels in atlas (w,h = one frame) */
    float u0, v0, u1, v1;
    int frame_count;
    uint8_t *frames;         /* RGBA for all frames (w*h*4*frame_count) if animated, else NULL */
    int *frame_order; int *frame_time; int anim_len; int interpolate;
    int anim_index, anim_tick;
} Sprite;

typedef struct TextureAtlas {
    int width, height, mip_levels;
    uint8_t *pixels;         /* RGBA level 0 */
    Sprite *sprites;
    int sprite_count;
    unsigned int gl_texture;
} TextureAtlas;

extern TextureAtlas g_block_atlas;

/* Loads blockstates for all registered blocks, all referenced models, builds the atlas.
 * Call after blocks_init() and assets_init(). Does not require a GL context; upload separately. */
/* TextureMap.setMipmapLevels: the level feeds the Stitcher's padding, so it must be set before models_init and a
 * change to it needs a fresh stitch, not just another upload. */
void models_set_mipmap_levels(int levels);
int  models_init(void);
/* Requires a GL context, and must follow models_init: the atlas bitmap is released once it has been uploaded. */
void models_upload_atlas(int mipmap_levels);
void models_atlas_no_mipmap(void);                /* setBlurMipmap(false, false) on the atlas (binds it) */
/* TextureUtil.generateMipmapData as the atlas upload runs it: levels[1..levels] newly allocated, levels[0] = lvl0.
 * Exposed for tests/test_integration.c, which compares it with Math.pow on every texel of the atlas. */
uint8_t **models_generate_mips(const uint8_t *lvl0, int w, int h, int levels);
void models_restore_atlas_filter(void);           /* restoreLastBlurMipmap (binds the atlas) */
/* TextureMap.updateAnimations for n client ticks (game.c: the ticks the frame ran), each sprite uploaded once */
void models_tick_animations_n(int n);
/* a mod's own GL may have written into the block atlas texture (src/forge): the animated sprites go up per sprite,
 * not as one rectangle per level from the CPU copy, until the next models_upload_atlas */
void models_atlas_foreign(void);
/* Item model with its "overrides" applied (ItemOverrideList); prop returns the named item property (IItemPropertyGetter)
 * for the stack being drawn, e.g. "pull", "angle", "time". item_props.c provides the getters. */
typedef float (*ItemPropertyFn)(const char *name, void *ctx);
/* ctx, when not NULL, must begin with a `const ItemStack *` (the stack being drawn); its NBT tints (dyed leather,
 * potion colour, ...) are stashed for blockrender_item_model via render_item_tint_context. */
const BakedModel *models_get_item_overridden(int item_id, int damage, ItemPropertyFn prop, void *ctx);
void models_shutdown(void);

/* Model for a block state (after actual_state), selecting the weighted variant using the block position
 * the same way vanilla does (MathHelper.getPositionRandom). Returns NULL for invisible/builtin states.
 * `out` receives up to max quad-list pointers for multipart (each part a BakedModel). Returns part count. */
int  models_get_for_state(BState actual, int x, int y, int z, const BakedModel **out, int max);
/* the state's variant sets themselves, every variant it can pick (render_block.c's buried-block test): part count */
int  models_get_state_sets(BState s, const ModelVariantSet **out, int max);
/* Item model by item registry name and damage ("minecraft:stone" meta 1 => "granite" etc) */
const BakedModel *models_get_item(int item_id, int damage);
/* item model name for (item id, damage): installed by item_models.c (RenderItem.registerItems table) */
void models_set_item_name_resolver(const char *(*fn)(int item_id, int damage));
/* the same for a mod item, asked only when the table above has no answer: installed by mods.c, NULL otherwise */
void models_set_mod_item_name_resolver(const char *(*fn)(int item_id, int damage));
const Sprite *models_sprite(int index);
int  models_find_sprite(const char *name);        /* "blocks/water_still" -> index or -1 */
const Sprite *models_missing_sprite(void);
/* Particle sprite for a state (for breaking particles / digging) */
const Sprite *models_particle_sprite(BState actual);

/* item_models.c */
void item_models_init(void);

#endif
