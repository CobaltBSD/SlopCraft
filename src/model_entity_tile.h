/* model_entity_tile.h - tile entity / builtin item models: ModelChest, ModelLargeChest, ModelSign, ModelBanner,
 * ModelSkeletonHead, ModelHumanoidHead, ModelDragonHead, ModelBook, ModelShield, ModelBed (net.minecraft.client.model).
 * Registered with model_entity_register_tile(). Field names follow the Java classes. */
#ifndef SC_MODEL_ENTITY_TILE_H
#define SC_MODEL_ENTITY_TILE_H

#include "model_entity.h"

typedef struct ModelChest { Model base; MPart *lid, *below, *knob; } ModelChest;   /* chestLid / chestBelow / chestKnob */
Model *mdl_chest_new(void);
Model *mdl_large_chest_new(void);
void   mdl_chest_render_all(ModelChest *m);                                          /* ModelChest.renderAll */

typedef struct ModelSign { Model base; MPart *board, *stick; } ModelSign;
Model *mdl_sign_new(void);
void   mdl_sign_render(ModelSign *m);                                                /* renderSign */

typedef struct ModelBanner { Model base; MPart *slate, *stand, *top; } ModelBanner;
Model *mdl_banner_new(void);
void   mdl_banner_render(ModelBanner *m);                                            /* renderBanner */

/* ModelSkeletonHead(u, v, tw, th); ModelHumanoidHead adds the 0.25 overlay "head" (hat) part.
 * render(entity, f, f2, f3, f4 = yaw deg, f5 = pitch deg, scale) via Model.render */
typedef struct ModelSkeletonHead { Model base; MPart *head, *overlay; } ModelSkeletonHead;
Model *mdl_skeleton_head_new(int u, int v, int tw, int th);
Model *mdl_humanoid_head_new(void);

typedef struct ModelDragonHead { Model base; MPart *head, *jaw; } ModelDragonHead;
Model *mdl_dragon_head_new(float f);   /* render: f = animation ticks, f4 = yaw */

typedef struct ModelBook {
    Model base;
    MPart *cover_right, *cover_left, *pages_right, *pages_left, *flipping_page_right, *flipping_page_left, *book_spine;
} ModelBook;
Model *mdl_book_new(void);             /* render(null, ticks, flipRight, flipLeft, spread, 0, scale) */

typedef struct ModelShield { Model base; MPart *plate, *handle; } ModelShield;
Model *mdl_shield_new(void);
void   mdl_shield_render(ModelShield *m);

typedef struct ModelBed { Model base; MPart *head_piece, *foot_piece, *legs[4]; } ModelBed;
Model *mdl_bed_new(void);
void   mdl_bed_render(ModelBed *m);
void   mdl_bed_prepare_piece(ModelBed *m, int head);

void model_entity_register_tile(void);

#endif
