/* model_entity.h - entity/tile entity models: ports of net.minecraft.client.model.ModelBase / ModelRenderer / ModelBox /
 * TexturedQuad plus every model class (as C structs with render / setRotationAngles / setLivingAnimations functions).
 *
 * Conventions (mirroring the Java classes 1:1):
 *   - A ModelRenderer is an MPart allocated with mp_new(model, u, v) (== new ModelRenderer(model, u, v)); it takes the
 *     model's current tex_w/tex_h at creation time exactly like the Java constructor.
 *   - mp_add_box(p, x, y, z, dx, dy, dz, delta) == addBox(x, y, z, dx, dy, dz, delta) using p->mirror;
 *     mp_add_box_m(..., mirror) == the boolean overload.
 *   - Quads are compiled into one GL display list per MPart on first render (ModelRenderer.compileDisplayList),
 *     positions scaled by the scale passed to the first render call (always 0.0625 in vanilla).
 *   - Angles are radians, rotation points and offsets in model pixels (offset in blocks, as in Java).
 *   - A model's render/set_angles/living_anims function pointers are the virtual methods; "super" calls are plain
 *     function calls to the parent implementation (e.g. mdl_biped_set_angles).
 */
#ifndef SC_MODEL_ENTITY_H
#define SC_MODEL_ENTITY_H

#include "entity.h"

typedef struct MQuad { float p[4][3]; float uv[4][2]; float n[3]; } MQuad;

typedef struct MPart {
    float rpx, rpy, rpz;          /* rotationPoint */
    float rx, ry, rz;             /* rotateAngle */
    float ox, oy, oz;             /* offset */
    float tex_w, tex_h;           /* textureWidth/Height */
    int tex_u, tex_v;             /* textureOffsetX/Y */
    unsigned char mirror, show, hidden, compiled;
    unsigned char scale_set;      /* UltraFPS Batched Models: list_scale holds the first render's scale */
    float list_scale;             /* the scale the display list was (or, batched, would have been) compiled with */
    int box_count;
    float *box_bounds;            /* 6 floats per box: posX1, posY1, posZ1, posX2, posY2, posZ2 (ModelBox, without delta) */
    MQuad *quads; int quad_count, quad_cap;
    struct MPart **children; int child_count, child_cap;
    unsigned int list;
    int pv_first, pv_count, pv_cap;   /* the quads' vertices in the shared part buffer (model_entity.c, "partvbo") */
    float *vnormals;              /* [bodies] a normal per vertex (12 floats a quad) in place of each quad's own, for a
                                   * mesh shaded smooth (mod_lua_body.c); NULL for every vanilla part */
} MPart;

typedef struct Model Model;
struct Model {
    const char *name;             /* Java class name, e.g. "ModelZombie" */
    MPart **parts; int part_count, part_cap;   /* boxList (construction order) */
    int tex_w, tex_h;             /* textureWidth/Height (defaults 64x32) */
    float swing_progress;
    int is_riding, is_child;
    int is_biped;                 /* ModelBiped-derived: the struct starts with ModelBiped */
    /* virtual methods (NULL = ModelBase no-op) */
    void (*render)(Model *m, Entity *e, float limb_swing, float limb_amount, float age, float head_yaw, float head_pitch, float scale);
    void (*set_angles)(Model *m, float limb_swing, float limb_amount, float age, float head_yaw, float head_pitch, float scale, Entity *e);
    void (*living_anims)(Model *m, Entity *e, float limb_swing, float limb_amount, float partial);
    void (*post_render_arm)(Model *m, float scale, int side);  /* ModelBiped.postRenderArm; side 0 right, 1 left */
    void *user;                   /* free for renderer use */
};

/* ---- ModelBase / ModelRenderer core ---- */
void   model_init(Model *m, const char *name, int tex_w, int tex_h);  /* sets ModelBase defaults (isChild=true like Java) */
MPart *mp_new(Model *m, int u, int v);                                /* new ModelRenderer(m, u, v) */
MPart *mp_new_detached(Model *m, int u, int v);                       /* not added to boxList (for parts Java makes outside) */
MPart *mp_tex_offset(MPart *p, int u, int v);                         /* setTextureOffset */
MPart *mp_tex_size(MPart *p, int w, int h);                           /* setTextureSize */
MPart *mp_add_box(MPart *p, float x, float y, float z, int dx, int dy, int dz, float delta);
MPart *mp_add_box_m(MPart *p, float x, float y, float z, int dx, int dy, int dz, float delta, int mirror);
void   mp_set_rp(MPart *p, float x, float y, float z);                /* setRotationPoint */
void   mp_add_child(MPart *p, MPart *child);
void   mp_render(MPart *p, float scale);                              /* ModelRenderer.render */
void   mp_render_with_rotation(MPart *p, float scale);                /* renderWithRotation */
void   mp_post_render(MPart *p, float scale);                         /* postRender */
void   mp_copy_angles(const MPart *src, MPart *dst);                  /* ModelBase.copyModelAngles */
/* Around a run of mp_render calls with nothing but matrix calls between them (a block entity's parts, the first
 * person arm and its sleeve): the parts' shared buffer ("partvbo", model_entity.c) is set up once for the run, as
 * model_render does for a model's own parts. Nests; only parts may be drawn inside. */
void   mp_group_begin(void);
void   mp_group_end(void);

/* UltraFPS "Batched Models" (ultrafps.h). Without it (and always in normal mode) a part is vanilla's ModelRenderer: a
 * display list compiled on first use, drawn with glCallList under the matrix calls render() makes. With it, every
 * part a model's render draws - and the parts of an mp_render called on its own - is transformed on the CPU by the
 * same matrices and collected into one array, drawn with a single glDrawArrays when the render returns (or before any
 * other GL call made in the middle of one). The model files therefore make their matrix calls through these, which are
 * the GL calls themselves unless a batch is collecting; mb_flush goes before any other GL call inside a render. */
void mb_push(void);
void mb_pop(void);
void mb_translate(float x, float y, float z);
void mb_rotate(float deg, float x, float y, float z);
void mb_scale(float x, float y, float z);
void mb_flush(void);
void   model_copy_attributes(Model *dst, const Model *src);          /* setModelAttributes (incl. ModelBiped fields) */
void   model_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void   model_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e);
void   model_living_anims(Model *m, Entity *e, float f, float f2, float partial);
int    model_box_count(const Model *m);                               /* total ModelBox count over boxList */
int    model_quad_count(const Model *m);

/* Registry of built models by key, so tests can enumerate them: model_get("ModelZombie") builds on first use. */
typedef Model *(*ModelFactory)(void);
typedef struct ModelInfo { const char *key; ModelFactory make; int expect_parts; int expect_boxes; int tex_w, tex_h; } ModelInfo;
Model *model_get(const char *key);
int    model_info_count(void);
const ModelInfo *model_info_at(int i);
void   model_register_table(const ModelInfo *table, int count);      /* group files add their own tables */

/* ---- entity accessors provided by the simulation agent (weak: may be absent; see model_entity.c fallbacks) ---- */
const char *ent_type(const Entity *e);                                /* entity_type_name or kind fallback */
int   ent_int(const Entity *e, const char *key, int def);
float ent_float(const Entity *e, const char *key, float def);
const ItemStack *ent_equipment(const Entity *e, int slot);            /* 0 main 1 off 2 feet 3 legs 4 chest 5 head; never NULL */
const char *ent_string(const Entity *e, const char *key);             /* NULL when unavailable (e.g. "custom_name") */
int   ent_is_child(const Entity *e);                                   /* "child" key */
const ItemStack *ent_display_item(const Entity *e);                   /* entity_display_item (item frame, thrown items); never NULL */

/* =============================== model classes =============================== */
typedef enum { ARM_EMPTY, ARM_ITEM, ARM_BLOCK, ARM_BOW_AND_ARROW } ArmPose;
enum { SIDE_RIGHT = 0, SIDE_LEFT = 1 };

typedef struct ModelBiped {
    Model base;
    MPart *head, *headwear, *body, *right_arm, *left_arm, *right_leg, *left_leg;
    ArmPose left_arm_pose, right_arm_pose;
    int is_sneak;
    int main_hand_left;           /* getMainHand(entity) == LEFT (set by renderer before set_angles) */
} ModelBiped;

void mdl_biped_construct(ModelBiped *m, const char *name, float delta, float y_off, int tw, int th);
Model *mdl_biped_new(float delta, float y_off, int tw, int th);
void mdl_biped_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void mdl_biped_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e);
void mdl_biped_post_render_arm(Model *m, float scale, int side);
void mdl_biped_set_visible(ModelBiped *m, int visible);
MPart *mdl_biped_arm(ModelBiped *m, int side);

typedef struct ModelPlayer {
    ModelBiped b;
    MPart *left_armwear, *right_armwear, *left_legwear, *right_legwear, *body_wear, *cape, *deadmau5;
    int small_arms;
} ModelPlayer;
Model *mdl_player_new(float delta, int small_arms);
void mdl_player_set_visible(ModelPlayer *m, int visible);

Model *mdl_zombie_new(float delta, int armor);          /* ModelZombie(f, bl) */
void   mdl_zombie_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e);
Model *mdl_skeleton_new(float delta, int armor);        /* ModelSkeleton(f, bl) */
Model *mdl_elytra_new(void);

typedef struct ModelShulker { Model base_model; MPart *base, *lid, *head; } ModelShulker;
Model *mdl_shulker_new(void);                           /* ModelShulker (entity + shulker box tile entity) */

/* armor models used by LayerBipedArmor-like layers are separate Model instances of the same class */

#endif
