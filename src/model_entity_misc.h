/* model_entity_misc.h - models of non-mob entities: ports of net.minecraft.client.model.ModelBoat, ModelMinecart,
 * ModelArmorStand, ModelArmorStandArmor, ModelLeashKnot, ModelEnderCrystal, ModelShulkerBullet, ModelLlamaSpit and
 * ModelEvokerFangs. Registered in the model registry by model_entity_register_misc(). */
#ifndef SC_MODEL_ENTITY_MISC_H
#define SC_MODEL_ENTITY_MISC_H

#include "model_entity.h"

/* ModelBoat: render() reads "boat.paddle_left/right" + "boat.paddle_left_moving/right_moving" through the entity
 * (EntityBoat.getRowingTime with f = partial ticks, passed as limb_swing like RenderBoat does). */
typedef struct ModelBoat { Model base; MPart *sides[5], *paddles[2], *no_water; } ModelBoat;
Model *mdl_boat_new(void);
void   mdl_boat_render_multipass(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale); /* IMultipassModel */

typedef struct ModelMinecart { Model base; MPart *sides[7]; } ModelMinecart;
Model *mdl_minecart_new(void);

/* ModelArmorStandArmor(f) extends ModelBiped (64x32); poses from "armor_stand.<part>.<x|y|z>" (degrees) */
Model *mdl_armor_stand_armor_new(float delta);
typedef struct ModelArmorStand { ModelBiped b; MPart *stand_right_side, *stand_left_side, *stand_waist, *stand_base; } ModelArmorStand;
Model *mdl_armor_stand_new(float delta);

typedef struct ModelLeashKnot { Model base; MPart *knot; } ModelLeashKnot;
Model *mdl_leash_knot_new(int u, int v, int tw, int th);

typedef struct ModelEnderCrystal { Model base; MPart *cube, *glass, *base_part; } ModelEnderCrystal;
Model *mdl_ender_crystal_new(float delta, int with_base);

typedef struct ModelShulkerBullet { Model base; MPart *renderer; } ModelShulkerBullet;
Model *mdl_shulker_bullet_new(void);

typedef struct ModelLlamaSpit { Model base; MPart *main; } ModelLlamaSpit;
Model *mdl_llama_spit_new(float delta);

typedef struct ModelEvokerFangs { Model base; MPart *base_part, *upper_jaw, *lower_jaw; } ModelEvokerFangs;
Model *mdl_evoker_fangs_new(void);

void model_entity_register_misc(void);

#endif
