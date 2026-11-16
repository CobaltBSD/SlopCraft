/* model_entity_hostile.h - hostile mob model classes (ports of net.minecraft.client.model.Model*), same conventions
 * as model_entity.h. Registered in the model registry by model_entity_register_hostile(). */
#ifndef SC_MODEL_ENTITY_HOSTILE_H
#define SC_MODEL_ENTITY_HOSTILE_H

#include "model_entity.h"

/* set while ParticleMobAppearance draws its ghost elder guardian (spikes fully in, EntityElderGuardian.setGhost) */
extern int g_model_guardian_ghost;

typedef struct ModelCreeper { Model base; MPart *head, *creeper_armor, *body, *leg1, *leg2, *leg3, *leg4; } ModelCreeper;
Model *mdl_creeper_new(float delta);                    /* ModelCreeper(f) */

typedef struct ModelSpider { Model base; MPart *head, *neck, *body, *legs[8]; } ModelSpider;
Model *mdl_spider_new(void);

typedef struct ModelEnderman { ModelBiped b; int is_carrying, is_attacking; } ModelEnderman;
Model *mdl_enderman_new(float delta);

typedef struct ModelSlime { Model base; MPart *bodies, *right_eye, *left_eye, *mouth; } ModelSlime;
Model *mdl_slime_new(int v);                            /* ModelSlime(16) inner body+face, ModelSlime(0) outer gel */

typedef struct ModelMagmaCube { Model base; MPart *segments[8], *core; } ModelMagmaCube;
Model *mdl_magma_cube_new(void);

typedef struct ModelGhast { Model base; MPart *body, *tentacles[9]; } ModelGhast;
Model *mdl_ghast_new(void);

typedef struct ModelBlaze { Model base; MPart *sticks[12], *head; } ModelBlaze;
Model *mdl_blaze_new(void);

/* ModelVillager base (local copy; the passive agent owns the real ModelVillager) and ModelWitch */
typedef struct ModelVillagerBase { Model base; MPart *head, *body, *arms, *right_leg, *left_leg, *nose; } ModelVillagerBase;
typedef struct ModelWitch { ModelVillagerBase v; int holding_item; MPart *mole, *witch_hat; } ModelWitch;
Model *mdl_witch_new(float delta);

Model *mdl_zombie_villager_new(float delta, float y_off, int armor);   /* ModelZombieVillager(f, f2, bl) (ModelBiped) */

typedef struct ModelGuardian { Model base; MPart *body, *eye, *spines[12], *tail[3]; Entity *look_target; } ModelGuardian;
Model *mdl_guardian_new(void);                          /* set look_target (target or view entity) before rendering */

typedef struct ModelSilverfish { Model base; MPart *parts[7], *wings[3]; } ModelSilverfish;
Model *mdl_silverfish_new(void);
typedef struct ModelEnderMite { Model base; MPart *parts[4]; } ModelEnderMite;
Model *mdl_endermite_new(void);

typedef struct ModelVex { ModelBiped b; MPart *left_wing, *right_wing; } ModelVex;
Model *mdl_vex_new(float delta);

typedef enum { ILLAGER_CROSSED, ILLAGER_ATTACKING, ILLAGER_SPELLCASTING, ILLAGER_BOW_AND_ARROW } IllagerArmPose;
typedef struct ModelIllager { Model base; MPart *head, *hat, *body, *arms, *leg0, *leg1, *nose, *right_arm, *left_arm; } ModelIllager;
Model *mdl_illager_new(float delta, float y_off, int tw, int th);
IllagerArmPose illager_arm_pose(const Entity *e);       /* AbstractIllager.getArmPose by entity type */

typedef struct ModelWither { Model base; MPart *upper[3], *heads[3]; } ModelWither;
Model *mdl_wither_new(float delta);

typedef struct ModelDragon {
    Model base;
    MPart *head, *spine, *jaw, *body, *rear_leg, *front_leg, *rear_leg_tip, *front_leg_tip, *rear_foot, *front_foot, *wing, *wing_tip;
    float partial;
} ModelDragon;
Model *mdl_dragon_new(float delta);
/* EntityDragon.getMovementOffsets approximation (no ring buffer exposed): extrapolates yaw / posY backwards in time */
void dragon_movement_offsets(const Entity *e, int n, float partial, double out[3]);

/* defined in model_entity_hostile.c and used elsewhere (they had no prototype) */
void model_entity_register_hostile(void);

#endif
