/* model_entity_passive.h - passive / neutral mob models (ports of net.minecraft.client.model.ModelQuadruped, ModelPig,
 * ModelCow, ModelSheep1/2, ModelChicken, ModelWolf, ModelOcelot, ModelRabbit, ModelHorse, ModelLlama, ModelParrot,
 * ModelBat, ModelSquid, ModelPolarBear, ModelVillager, ModelIronGolem, ModelSnowMan). Same conventions as
 * model_entity.h. Entity state is read through the renderer accessor keys listed in entity.h. */
#ifndef SC_MODEL_ENTITY_PASSIVE_H
#define SC_MODEL_ENTITY_PASSIVE_H

#include "model_entity.h"

typedef struct ModelQuadruped {
    Model base;
    MPart *head, *body, *leg1, *leg2, *leg3, *leg4;
    float child_y_offset, child_z_offset;
    float head_angle_x;            /* ModelSheep1/2.headRotationAngleX */
} ModelQuadruped;

void   mdl_quadruped_construct(ModelQuadruped *m, const char *name, int n, float delta);
void   mdl_quadruped_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void   mdl_quadruped_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e);
Model *mdl_quadruped_new(int n, float delta);
Model *mdl_pig_new(float delta);
Model *mdl_cow_new(void);
Model *mdl_sheep1_new(void);
Model *mdl_sheep2_new(void);
Model *mdl_llama_new(float delta);
Model *mdl_polar_bear_new(void);

typedef struct ModelChicken { Model base; MPart *head, *body, *right_leg, *left_leg, *right_wing, *left_wing, *bill, *chin; } ModelChicken;
Model *mdl_chicken_new(void);

typedef struct ModelWolf { Model base; MPart *head, *body, *leg1, *leg2, *leg3, *leg4, *tail, *mane; } ModelWolf;
Model *mdl_wolf_new(void);

typedef struct ModelOcelot {
    Model base;
    MPart *back_left_leg, *back_right_leg, *front_left_leg, *front_right_leg, *tail, *tail2, *head, *body;
    int state;
} ModelOcelot;
Model *mdl_ocelot_new(void);

typedef struct ModelRabbit {
    Model base;
    MPart *left_foot, *right_foot, *left_thigh, *right_thigh, *body, *left_arm, *right_arm, *head, *right_ear, *left_ear, *tail, *nose;
    float jump_rotation;
} ModelRabbit;
Model *mdl_rabbit_new(void);

typedef struct ModelHorse {
    Model base;
    MPart *head, *upper_mouth, *lower_mouth, *horse_left_ear, *horse_right_ear, *mule_left_ear, *mule_right_ear, *neck,
          *face_ropes, *mane, *body, *tail_base, *tail_middle, *tail_tip,
          *back_left_leg, *back_left_shin, *back_left_hoof, *back_right_leg, *back_right_shin, *back_right_hoof,
          *front_left_leg, *front_left_shin, *front_left_hoof, *front_right_leg, *front_right_shin, *front_right_hoof,
          *mule_left_chest, *mule_right_chest, *saddle_bottom, *saddle_front, *saddle_back,
          *left_saddle_rope, *left_saddle_metal, *right_saddle_rope, *right_saddle_metal,
          *left_face_metal, *right_face_metal, *left_rein, *right_rein;
} ModelHorse;
Model *mdl_horse_new(void);

typedef struct ModelParrot {
    Model base;
    MPart *body, *tail, *wing_left, *wing_right, *head, *head2, *beak1, *beak2, *feather, *leg_left, *leg_right;
    int state;                     /* PARROT_* */
} ModelParrot;
enum { PARROT_FLYING, PARROT_STANDING, PARROT_SITTING, PARROT_PARTY };
Model *mdl_parrot_new(void);

typedef struct ModelBat { Model base; MPart *head, *body, *right_wing, *left_wing, *outer_right_wing, *outer_left_wing; } ModelBat;
Model *mdl_bat_new(void);

typedef struct ModelSquid { Model base; MPart *body, *tentacles[8]; } ModelSquid;
Model *mdl_squid_new(void);

typedef struct ModelVillager { Model base; MPart *head, *body, *arms, *right_leg, *left_leg, *nose; } ModelVillager;
void   mdl_villager_construct(ModelVillager *m, const char *name, float delta, float y_off, int tw, int th);
void   mdl_villager_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void   mdl_villager_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e);
Model *mdl_villager_new(float delta, float y_off, int tw, int th);   /* ModelVillager(f) == (f, 0, 64, 64) */

typedef struct ModelIronGolem { Model base; MPart *head, *body, *right_arm, *left_arm, *left_leg, *right_leg; } ModelIronGolem;
Model *mdl_iron_golem_new(float delta, float y_off);                 /* ModelIronGolem() == (0, -7) */

typedef struct ModelSnowMan { Model base; MPart *body, *bottom_body, *head, *right_hand, *left_hand; } ModelSnowMan;
Model *mdl_snowman_new(void);

void model_entity_register_passive(void);

#endif
