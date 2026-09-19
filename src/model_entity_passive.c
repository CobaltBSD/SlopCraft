/* model_entity_passive.c - passive mob models: ModelQuadruped (+ Pig, Cow, Sheep1/2, Llama, PolarBear), ModelChicken,
 * ModelWolf, ModelOcelot, ModelRabbit, ModelHorse, ModelParrot, ModelBat, ModelSquid, ModelVillager, ModelIronGolem,
 * ModelSnowMan. 1:1 ports of the 1.12.2 constructors / render / setRotationAngles / setLivingAnimations. */
#include "model_entity_passive.h"
#include "mathx.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#define PI_F ((float)M_PI)
#define DEG2RAD (PI_F / 180)

static float fmaxf2(float a, float b) { return a > b ? a : b; }

/* ------------------------------------------------------------------ ModelQuadruped */
void mdl_quadruped_construct(ModelQuadruped *m, const char *name, int n, float f) {
    model_init(&m->base, name, 64, 32);
    m->child_y_offset = 8.0f;
    m->child_z_offset = 4.0f;
    m->head = mp_new(&m->base, 0, 0);
    mp_add_box(m->head, -4, -4, -8, 8, 8, 8, f);
    mp_set_rp(m->head, 0, (float)(18 - n), -6);
    m->body = mp_new(&m->base, 28, 8);
    mp_add_box(m->body, -5, -10, -7, 10, 16, 8, f);
    mp_set_rp(m->body, 0, (float)(17 - n), 2);
    m->leg1 = mp_new(&m->base, 0, 16);
    mp_add_box(m->leg1, -2, 0, -2, 4, n, 4, f);
    mp_set_rp(m->leg1, -3, (float)(24 - n), 7);
    m->leg2 = mp_new(&m->base, 0, 16);
    mp_add_box(m->leg2, -2, 0, -2, 4, n, 4, f);
    mp_set_rp(m->leg2, 3, (float)(24 - n), 7);
    m->leg3 = mp_new(&m->base, 0, 16);
    mp_add_box(m->leg3, -2, 0, -2, 4, n, 4, f);
    mp_set_rp(m->leg3, -3, (float)(24 - n), -5);
    m->leg4 = mp_new(&m->base, 0, 16);
    mp_add_box(m->leg4, -2, 0, -2, 4, n, 4, f);
    mp_set_rp(m->leg4, 3, (float)(24 - n), -5);
    m->base.render = mdl_quadruped_render;
    m->base.set_angles = mdl_quadruped_set_angles;
}

void mdl_quadruped_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glTranslatef(0.0f, m->child_y_offset * f6, m->child_z_offset * f6);
        mp_render(m->head, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.5f, 0.5f, 0.5f);
        glTranslatef(0.0f, 24.0f * f6, 0.0f);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
        glPopMatrix();
    } else {
        mp_render(m->head, f6);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
    }
}

void mdl_quadruped_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    (void)f3; (void)f6; (void)e;
    m->head->rx = f5 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    m->body->rx = 1.5707964f;
    m->leg1->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
    m->leg2->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    m->leg3->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    m->leg4->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
}

Model *mdl_quadruped_new(int n, float f) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    mdl_quadruped_construct(m, "ModelQuadruped", n, f);
    return &m->base;
}

/* ModelPig */
Model *mdl_pig_new(float f) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    mdl_quadruped_construct(m, "ModelPig", 6, f);
    mp_add_box(mp_tex_offset(m->head, 16, 16), -2, 0, -9, 4, 3, 1, f);
    m->child_y_offset = 4.0f;
    return &m->base;
}

/* ModelCow */
Model *mdl_cow_new(void) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    mdl_quadruped_construct(m, "ModelCow", 12, 0.0f);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -4, -4, -6, 8, 8, 6, 0.0f);
    mp_set_rp(m->head, 0, 4, -8);
    mp_add_box(mp_tex_offset(m->head, 22, 0), -5, -5, -4, 1, 3, 1, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 22, 0), 4, -5, -4, 1, 3, 1, 0.0f);
    m->body = mp_new(b, 18, 4);
    mp_add_box(m->body, -6, -10, -7, 12, 18, 10, 0.0f);
    mp_set_rp(m->body, 0, 5, 2);
    mp_add_box(mp_tex_offset(m->body, 52, 0), -2, 2, -8, 4, 6, 1, 0.0f);
    m->leg1->rpx -= 1.0f;
    m->leg2->rpx += 1.0f;
    m->leg3->rpx -= 1.0f;
    m->leg4->rpx += 1.0f;
    m->leg3->rpz -= 1.0f;
    m->leg4->rpz -= 1.0f;
    m->child_z_offset += 2.0f;
    return b;
}

/* ModelSheep1 / ModelSheep2 (EntitySheep.getHeadRotationPointY / getHeadRotationAngleX) */
static float sheep_head_point_y(Entity *e, float f) {
    int t = ent_int(e, "sheep.head_rotation_timer", 0);
    if (t <= 0) return 0.0f;
    if (t >= 4 && t <= 36) return 1.0f;
    if (t < 4) return ((float)t - f) / 4.0f;
    return -((float)(t - 40) - f) / 4.0f;
}

static float sheep_head_angle_x(Entity *e, float f) {
    int t = ent_int(e, "sheep.head_rotation_timer", 0);
    if (t > 4 && t <= 36) {
        float f2 = ((float)(t - 4) - f) / 32.0f;
        return 0.62831855f + 0.21991149f * mh_sin(f2 * 28.7f);
    }
    if (t > 0) return 0.62831855f;
    return e->rotationPitch * DEG2RAD;
}

static void sheep_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    (void)f; (void)f2;
    if (!e) return;
    m->head->rpy = 6.0f + sheep_head_point_y(e, f3) * 9.0f;
    m->head_angle_x = sheep_head_angle_x(e, f3);
}

static void sheep_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    mdl_quadruped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    m->head->rx = m->head_angle_x;
}

Model *mdl_sheep1_new(void) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    mdl_quadruped_construct(m, "ModelSheep1", 12, 0.0f);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -3, -4, -4, 6, 6, 6, 0.6f);
    mp_set_rp(m->head, 0, 6, -8);
    m->body = mp_new(b, 28, 8);
    mp_add_box(m->body, -4, -10, -7, 8, 16, 6, 1.75f);
    mp_set_rp(m->body, 0, 5, 2);
    m->leg1 = mp_new(b, 0, 16);
    mp_add_box(m->leg1, -2, 0, -2, 4, 6, 4, 0.5f);
    mp_set_rp(m->leg1, -3, 12, 7);
    m->leg2 = mp_new(b, 0, 16);
    mp_add_box(m->leg2, -2, 0, -2, 4, 6, 4, 0.5f);
    mp_set_rp(m->leg2, 3, 12, 7);
    m->leg3 = mp_new(b, 0, 16);
    mp_add_box(m->leg3, -2, 0, -2, 4, 6, 4, 0.5f);
    mp_set_rp(m->leg3, -3, 12, -5);
    m->leg4 = mp_new(b, 0, 16);
    mp_add_box(m->leg4, -2, 0, -2, 4, 6, 4, 0.5f);
    mp_set_rp(m->leg4, 3, 12, -5);
    b->living_anims = sheep_living_anims;
    b->set_angles = sheep_set_angles;
    return b;
}

Model *mdl_sheep2_new(void) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    mdl_quadruped_construct(m, "ModelSheep2", 12, 0.0f);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -3, -4, -6, 6, 6, 8, 0.0f);
    mp_set_rp(m->head, 0, 6, -8);
    m->body = mp_new(b, 28, 8);
    mp_add_box(m->body, -4, -10, -7, 8, 16, 6, 0.0f);
    mp_set_rp(m->body, 0, 5, 2);
    b->living_anims = sheep_living_anims;
    b->set_angles = sheep_set_angles;
    return b;
}

/* ModelLlama (extends ModelQuadruped; chests stored in Model.user) */
typedef struct ModelLlama { ModelQuadruped q; MPart *chest1, *chest2; } ModelLlama;

static void llama_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelLlama *m = (ModelLlama *)mm;
    int chest = e && !ent_is_child(e) && ent_int(e, "llama.chest", 0);
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glScalef(0.71428573f, 0.64935064f, 0.7936508f);
        glTranslatef(0.0f, 21.0f * f6, 0.22f);
        mp_render(m->q.head, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.625f, 0.45454544f, 0.45454544f);
        glTranslatef(0.0f, 33.0f * f6, 0.0f);
        mp_render(m->q.body, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.45454544f, 0.41322312f, 0.45454544f);
        glTranslatef(0.0f, 33.0f * f6, 0.0f);
        mp_render(m->q.leg1, f6);
        mp_render(m->q.leg2, f6);
        mp_render(m->q.leg3, f6);
        mp_render(m->q.leg4, f6);
        glPopMatrix();
    } else {
        mp_render(m->q.head, f6);
        mp_render(m->q.body, f6);
        mp_render(m->q.leg1, f6);
        mp_render(m->q.leg2, f6);
        mp_render(m->q.leg3, f6);
        mp_render(m->q.leg4, f6);
    }
    if (chest) {
        mp_render(m->chest1, f6);
        mp_render(m->chest2, f6);
    }
}

Model *mdl_llama_new(float f) {
    ModelLlama *m = xcalloc(1, sizeof *m);
    Model *b = &m->q.base;
    mdl_quadruped_construct(&m->q, "ModelLlama", 15, f);
    b->tex_w = 128;
    b->tex_h = 64;
    m->q.head = mp_new(b, 0, 0);
    mp_add_box(m->q.head, -2, -14, -10, 4, 4, 9, f);
    mp_set_rp(m->q.head, 0, 7, -6);
    mp_add_box(mp_tex_offset(m->q.head, 0, 14), -4, -16, -6, 8, 18, 6, f);
    mp_add_box(mp_tex_offset(m->q.head, 17, 0), -4, -19, -4, 3, 3, 2, f);
    mp_add_box(mp_tex_offset(m->q.head, 17, 0), 1, -19, -4, 3, 3, 2, f);
    m->q.body = mp_new(b, 29, 0);
    mp_add_box(m->q.body, -6, -10, -7, 12, 18, 10, f);
    mp_set_rp(m->q.body, 0, 5, 2);
    m->chest1 = mp_new(b, 45, 28);
    mp_add_box(m->chest1, -3, 0, 0, 8, 8, 3, f);
    mp_set_rp(m->chest1, -8.5f, 3, 3);
    m->chest1->ry = 1.5707964f;
    m->chest2 = mp_new(b, 45, 41);
    mp_add_box(m->chest2, -3, 0, 0, 8, 8, 3, f);
    mp_set_rp(m->chest2, 5.5f, 3, 3);
    m->chest2->ry = 1.5707964f;
    m->q.leg1 = mp_new(b, 29, 29);
    mp_add_box(m->q.leg1, -2, 0, -2, 4, 14, 4, f);
    mp_set_rp(m->q.leg1, -2.5f, 10, 6);
    m->q.leg2 = mp_new(b, 29, 29);
    mp_add_box(m->q.leg2, -2, 0, -2, 4, 14, 4, f);
    mp_set_rp(m->q.leg2, 2.5f, 10, 6);
    m->q.leg3 = mp_new(b, 29, 29);
    mp_add_box(m->q.leg3, -2, 0, -2, 4, 14, 4, f);
    mp_set_rp(m->q.leg3, -2.5f, 10, -4);
    m->q.leg4 = mp_new(b, 29, 29);
    mp_add_box(m->q.leg4, -2, 0, -2, 4, 14, 4, f);
    mp_set_rp(m->q.leg4, 2.5f, 10, -4);
    m->q.leg1->rpx -= 1.0f;
    m->q.leg2->rpx += 1.0f;
    m->q.leg3->rpx -= 1.0f;
    m->q.leg4->rpx += 1.0f;
    m->q.leg3->rpz -= 1.0f;
    m->q.leg4->rpz -= 1.0f;
    m->q.child_z_offset += 2.0f;
    b->render = llama_render;
    return b;
}

/* ModelPolarBear */
static void polar_bear_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        m->child_y_offset = 16.0f;
        m->child_z_offset = 4.0f;
        glPushMatrix();
        glScalef(0.6666667f, 0.6666667f, 0.6666667f);
        glTranslatef(0.0f, m->child_y_offset * f6, m->child_z_offset * f6);
        mp_render(m->head, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.5f, 0.5f, 0.5f);
        glTranslatef(0.0f, 24.0f * f6, 0.0f);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
        glPopMatrix();
    } else {
        mp_render(m->head, f6);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
    }
}

static void polar_bear_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelQuadruped *m = (ModelQuadruped *)mm;
    mdl_quadruped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    float f7 = f3 - (float)(e ? e->ticksExisted : 0);
    float prev = e ? ent_float(e, "polar_bear.prev_stand", 0.0f) : 0.0f, cur = e ? ent_float(e, "polar_bear.stand", 0.0f) : 0.0f;
    float f8 = (prev + (cur - prev) * f7) / 6.0f;
    f8 *= f8;
    float f9 = 1.0f - f8;
    m->body->rx = 1.5707964f - f8 * PI_F * 0.35f;
    m->body->rpy = 9.0f * f9 + 11.0f * f8;
    m->leg3->rpy = 14.0f * f9 + -6.0f * f8;
    m->leg3->rpz = -8.0f * f9 + -4.0f * f8;
    m->leg3->rx -= f8 * PI_F * 0.45f;
    m->leg4->rpy = m->leg3->rpy;
    m->leg4->rpz = m->leg3->rpz;
    m->leg4->rx -= f8 * PI_F * 0.45f;
    m->head->rpy = 10.0f * f9 + -12.0f * f8;
    m->head->rpz = -16.0f * f9 + -3.0f * f8;
    m->head->rx += f8 * PI_F * 0.15f;
}

Model *mdl_polar_bear_new(void) {
    ModelQuadruped *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    mdl_quadruped_construct(m, "ModelPolarBear", 12, 0.0f);
    b->tex_w = 128;
    b->tex_h = 64;
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -3.5f, -3, -3, 7, 7, 7, 0.0f);
    mp_set_rp(m->head, 0, 10, -16);
    mp_add_box(mp_tex_offset(m->head, 0, 44), -2.5f, 1, -6, 5, 3, 3, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 26, 0), -4.5f, -4, -1, 2, 2, 1, 0.0f);
    mp_tex_offset(m->head, 26, 0)->mirror = 1;
    mp_add_box(m->head, 2.5f, -4, -1, 2, 2, 1, 0.0f);
    m->body = mp_new(b, 0, 0);
    mp_add_box(mp_tex_offset(m->body, 0, 19), -5, -13, -7, 14, 14, 11, 0.0f);
    mp_add_box(mp_tex_offset(m->body, 39, 0), -4, -25, -7, 12, 12, 10, 0.0f);
    mp_set_rp(m->body, -2, 9, 12);
    m->leg1 = mp_new(b, 50, 22);
    mp_add_box(m->leg1, -2, 0, -2, 4, 10, 8, 0.0f);
    mp_set_rp(m->leg1, -3.5f, 14, 6);
    m->leg2 = mp_new(b, 50, 22);
    mp_add_box(m->leg2, -2, 0, -2, 4, 10, 8, 0.0f);
    mp_set_rp(m->leg2, 3.5f, 14, 6);
    m->leg3 = mp_new(b, 50, 40);
    mp_add_box(m->leg3, -2, 0, -2, 4, 10, 6, 0.0f);
    mp_set_rp(m->leg3, -2.5f, 14, -7);
    m->leg4 = mp_new(b, 50, 40);
    mp_add_box(m->leg4, -2, 0, -2, 4, 10, 6, 0.0f);
    mp_set_rp(m->leg4, 2.5f, 14, -7);
    m->leg1->rpx -= 1.0f;
    m->leg2->rpx += 1.0f;
    m->leg3->rpx -= 1.0f;
    m->leg4->rpx += 1.0f;
    m->leg3->rpz -= 1.0f;
    m->leg4->rpz -= 1.0f;
    m->child_z_offset += 2.0f;
    b->render = polar_bear_render;
    b->set_angles = polar_bear_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelChicken */
static void chicken_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelChicken *m = (ModelChicken *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glTranslatef(0.0f, 5.0f * f6, 2.0f * f6);
        mp_render(m->head, f6);
        mp_render(m->bill, f6);
        mp_render(m->chin, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.5f, 0.5f, 0.5f);
        glTranslatef(0.0f, 24.0f * f6, 0.0f);
        mp_render(m->body, f6);
        mp_render(m->right_leg, f6);
        mp_render(m->left_leg, f6);
        mp_render(m->right_wing, f6);
        mp_render(m->left_wing, f6);
        glPopMatrix();
    } else {
        mp_render(m->head, f6);
        mp_render(m->bill, f6);
        mp_render(m->chin, f6);
        mp_render(m->body, f6);
        mp_render(m->right_leg, f6);
        mp_render(m->left_leg, f6);
        mp_render(m->right_wing, f6);
        mp_render(m->left_wing, f6);
    }
}

static void chicken_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelChicken *m = (ModelChicken *)mm;
    (void)f6; (void)e;
    m->head->rx = f5 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    m->bill->rx = m->head->rx;
    m->bill->ry = m->head->ry;
    m->chin->rx = m->head->rx;
    m->chin->ry = m->head->ry;
    m->body->rx = 1.5707964f;
    m->right_leg->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
    m->left_leg->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    m->right_wing->rz = f3;
    m->left_wing->rz = -f3;
}

Model *mdl_chicken_new(void) {
    ModelChicken *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelChicken", 64, 32);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -2, -6, -2, 4, 6, 3, 0.0f);
    mp_set_rp(m->head, 0, 15, -4);
    m->bill = mp_new(b, 14, 0);
    mp_add_box(m->bill, -2, -4, -4, 4, 2, 2, 0.0f);
    mp_set_rp(m->bill, 0, 15, -4);
    m->chin = mp_new(b, 14, 4);
    mp_add_box(m->chin, -1, -2, -3, 2, 2, 2, 0.0f);
    mp_set_rp(m->chin, 0, 15, -4);
    m->body = mp_new(b, 0, 9);
    mp_add_box(m->body, -3, -4, -3, 6, 8, 6, 0.0f);
    mp_set_rp(m->body, 0, 16, 0);
    m->right_leg = mp_new(b, 26, 0);
    mp_add_box(m->right_leg, -1, 0, -3, 3, 5, 3, 0.0f);
    mp_set_rp(m->right_leg, -2, 19, 1);
    m->left_leg = mp_new(b, 26, 0);
    mp_add_box(m->left_leg, -1, 0, -3, 3, 5, 3, 0.0f);
    mp_set_rp(m->left_leg, 1, 19, 1);
    m->right_wing = mp_new(b, 24, 13);
    mp_add_box(m->right_wing, 0, 0, -3, 1, 4, 6, 0.0f);
    mp_set_rp(m->right_wing, -4, 13, 0);
    m->left_wing = mp_new(b, 24, 13);
    mp_add_box(m->left_wing, -1, 0, -3, 1, 4, 6, 0.0f);
    mp_set_rp(m->left_wing, 4, 13, 0);
    b->render = chicken_render;
    b->set_angles = chicken_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelWolf */
static void wolf_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelWolf *m = (ModelWolf *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glTranslatef(0.0f, 5.0f * f6, 2.0f * f6);
        mp_render_with_rotation(m->head, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.5f, 0.5f, 0.5f);
        glTranslatef(0.0f, 24.0f * f6, 0.0f);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
        mp_render_with_rotation(m->tail, f6);
        mp_render(m->mane, f6);
        glPopMatrix();
    } else {
        mp_render_with_rotation(m->head, f6);
        mp_render(m->body, f6);
        mp_render(m->leg1, f6);
        mp_render(m->leg2, f6);
        mp_render(m->leg3, f6);
        mp_render(m->leg4, f6);
        mp_render_with_rotation(m->tail, f6);
        mp_render(m->mane, f6);
    }
}

/* EntityWolf.getShakeAngle */
static float wolf_shake_angle(Entity *e, float f, float f2) {
    float prev = ent_float(e, "wolf.prev_shake", 0.0f), cur = ent_float(e, "wolf.shake", 0.0f);
    float f3 = (prev + (cur - prev) * f + f2) / 1.8f;
    if (f3 < 0.0f) f3 = 0.0f;
    else if (f3 > 1.0f) f3 = 1.0f;
    return mh_sin(f3 * PI_F) * mh_sin(f3 * PI_F * 11.0f) * 0.15f * PI_F;
}

static void wolf_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelWolf *m = (ModelWolf *)mm;
    if (!e) return;
    int angry = ent_int(e, "wolf.angry", 0);
    int sitting = ent_int(e, "wolf.sitting", ent_int(e, "sitting", 0));
    m->tail->ry = angry ? 0.0f : mh_cos(f * 0.6662f) * 1.4f * f2;
    if (sitting) {
        mp_set_rp(m->mane, -1, 16, -3);
        m->mane->rx = 1.2566371f;
        m->mane->ry = 0.0f;
        mp_set_rp(m->body, 0, 18, 0);
        m->body->rx = 0.7853982f;
        mp_set_rp(m->tail, -1, 21, 6);
        mp_set_rp(m->leg1, -2.5f, 22, 2);
        m->leg1->rx = 4.712389f;
        mp_set_rp(m->leg2, 0.5f, 22, 2);
        m->leg2->rx = 4.712389f;
        m->leg3->rx = 5.811947f;
        mp_set_rp(m->leg3, -2.49f, 17, -4);
        m->leg4->rx = 5.811947f;
        mp_set_rp(m->leg4, 0.51f, 17, -4);
    } else {
        mp_set_rp(m->body, 0, 14, 2);
        m->body->rx = 1.5707964f;
        mp_set_rp(m->mane, -1, 14, -3);
        m->mane->rx = m->body->rx;
        mp_set_rp(m->tail, -1, 12, 8);
        mp_set_rp(m->leg1, -2.5f, 16, 7);
        mp_set_rp(m->leg2, 0.5f, 16, 7);
        mp_set_rp(m->leg3, -2.5f, 16, -4);
        mp_set_rp(m->leg4, 0.5f, 16, -4);
        m->leg1->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
        m->leg2->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
        m->leg3->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
        m->leg4->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
    }
    float bprev = ent_float(e, "wolf.prev_begging_head_angle", 0.0f), bcur = ent_float(e, "wolf.begging_head_angle", 0.0f);
    float interested = (bprev + (bcur - bprev) * f3) * 0.15f * PI_F;
    m->head->rz = interested + wolf_shake_angle(e, f3, 0.0f);
    m->mane->rz = wolf_shake_angle(e, f3, -0.08f);
    m->body->rz = wolf_shake_angle(e, f3, -0.16f);
    m->tail->rz = wolf_shake_angle(e, f3, -0.2f);
}

static void wolf_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelWolf *m = (ModelWolf *)mm;
    (void)f; (void)f2; (void)f6; (void)e;
    m->head->rx = f5 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    m->tail->rx = f3;
}

Model *mdl_wolf_new(void) {
    ModelWolf *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelWolf", 64, 32);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -2, -3, -2, 6, 6, 4, 0.0f);
    mp_set_rp(m->head, -1, 13.5f, -7);
    m->body = mp_new(b, 18, 14);
    mp_add_box(m->body, -3, -2, -3, 6, 9, 6, 0.0f);
    mp_set_rp(m->body, 0, 14, 2);
    m->mane = mp_new(b, 21, 0);
    mp_add_box(m->mane, -3, -3, -3, 8, 6, 7, 0.0f);
    mp_set_rp(m->mane, -1, 14, 2);
    m->leg1 = mp_new(b, 0, 18);
    mp_add_box(m->leg1, 0, 0, -1, 2, 8, 2, 0.0f);
    mp_set_rp(m->leg1, -2.5f, 16, 7);
    m->leg2 = mp_new(b, 0, 18);
    mp_add_box(m->leg2, 0, 0, -1, 2, 8, 2, 0.0f);
    mp_set_rp(m->leg2, 0.5f, 16, 7);
    m->leg3 = mp_new(b, 0, 18);
    mp_add_box(m->leg3, 0, 0, -1, 2, 8, 2, 0.0f);
    mp_set_rp(m->leg3, -2.5f, 16, -4);
    m->leg4 = mp_new(b, 0, 18);
    mp_add_box(m->leg4, 0, 0, -1, 2, 8, 2, 0.0f);
    mp_set_rp(m->leg4, 0.5f, 16, -4);
    m->tail = mp_new(b, 9, 18);
    mp_add_box(m->tail, 0, 0, -1, 2, 8, 2, 0.0f);
    mp_set_rp(m->tail, -1, 12, 8);
    mp_add_box(mp_tex_offset(m->head, 16, 14), -2, -5, 0, 2, 2, 1, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 16, 14), 2, -5, 0, 2, 2, 1, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 0, 10), -0.5f, 0, -5, 3, 3, 4, 0.0f);
    b->render = wolf_render;
    b->set_angles = wolf_set_angles;
    b->living_anims = wolf_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelOcelot */
static void ocelot_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelOcelot *m = (ModelOcelot *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glScalef(0.75f, 0.75f, 0.75f);
        glTranslatef(0.0f, 10.0f * f6, 4.0f * f6);
        mp_render(m->head, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.5f, 0.5f, 0.5f);
        glTranslatef(0.0f, 24.0f * f6, 0.0f);
        mp_render(m->body, f6);
        mp_render(m->back_left_leg, f6);
        mp_render(m->back_right_leg, f6);
        mp_render(m->front_left_leg, f6);
        mp_render(m->front_right_leg, f6);
        mp_render(m->tail, f6);
        mp_render(m->tail2, f6);
        glPopMatrix();
    } else {
        mp_render(m->head, f6);
        mp_render(m->body, f6);
        mp_render(m->tail, f6);
        mp_render(m->tail2, f6);
        mp_render(m->back_left_leg, f6);
        mp_render(m->back_right_leg, f6);
        mp_render(m->front_left_leg, f6);
        mp_render(m->front_right_leg, f6);
    }
}

static void ocelot_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelOcelot *m = (ModelOcelot *)mm;
    (void)f3; (void)f6; (void)e;
    m->head->rx = f5 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    if (m->state == 3) return;
    m->body->rx = 1.5707964f;
    if (m->state == 2) {
        m->back_left_leg->rx = mh_cos(f * 0.6662f) * f2;
        m->back_right_leg->rx = mh_cos(f * 0.6662f + 0.3f) * f2;
        m->front_left_leg->rx = mh_cos(f * 0.6662f + PI_F + 0.3f) * f2;
        m->front_right_leg->rx = mh_cos(f * 0.6662f + PI_F) * f2;
        m->tail2->rx = 1.7278761f + 0.31415927f * mh_cos(f) * f2;
    } else {
        m->back_left_leg->rx = mh_cos(f * 0.6662f) * f2;
        m->back_right_leg->rx = mh_cos(f * 0.6662f + PI_F) * f2;
        m->front_left_leg->rx = mh_cos(f * 0.6662f + PI_F) * f2;
        m->front_right_leg->rx = mh_cos(f * 0.6662f) * f2;
        m->tail2->rx = m->state == 1 ? 1.7278761f + 0.7853982f * mh_cos(f) * f2 : 1.7278761f + 0.47123894f * mh_cos(f) * f2;
    }
}

static void ocelot_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelOcelot *m = (ModelOcelot *)mm;
    (void)f; (void)f2; (void)f3;
    m->body->rpy = 12.0f; m->body->rpz = -10.0f;
    m->head->rpy = 15.0f; m->head->rpz = -9.0f;
    m->tail->rpy = 15.0f; m->tail->rpz = 8.0f;
    m->tail2->rpy = 20.0f; m->tail2->rpz = 14.0f;
    m->front_left_leg->rpy = 13.8f; m->front_left_leg->rpz = -5.0f;
    m->front_right_leg->rpy = 13.8f; m->front_right_leg->rpz = -5.0f;
    m->back_left_leg->rpy = 18.0f; m->back_left_leg->rpz = 5.0f;
    m->back_right_leg->rpy = 18.0f; m->back_right_leg->rpz = 5.0f;
    m->tail->rx = 0.9f;
    if (!e) { m->state = 1; return; }
    if (entity_is_sneaking(e)) {
        m->body->rpy += 1.0f;
        m->head->rpy += 2.0f;
        m->tail->rpy += 1.0f;
        m->tail2->rpy += -4.0f;
        m->tail2->rpz += 2.0f;
        m->tail->rx = 1.5707964f;
        m->tail2->rx = 1.5707964f;
        m->state = 0;
    } else if (e->sprinting) {
        m->tail2->rpy = m->tail->rpy;
        m->tail2->rpz += 2.0f;
        m->tail->rx = 1.5707964f;
        m->tail2->rx = 1.5707964f;
        m->state = 2;
    } else if (ent_int(e, "cat.sitting", ent_int(e, "sitting", 0))) {
        m->body->rx = 0.7853982f;
        m->body->rpy += -4.0f;
        m->body->rpz += 5.0f;
        m->head->rpy += -3.3f;
        m->head->rpz += 1.0f;
        m->tail->rpy += 8.0f;
        m->tail->rpz += -2.0f;
        m->tail2->rpy += 2.0f;
        m->tail2->rpz += -0.8f;
        m->tail->rx = 1.7278761f;
        m->tail2->rx = 2.670354f;
        m->front_left_leg->rx = -0.15707964f;
        m->front_left_leg->rpy = 15.8f;
        m->front_left_leg->rpz = -7.0f;
        m->front_right_leg->rx = -0.15707964f;
        m->front_right_leg->rpy = 15.8f;
        m->front_right_leg->rpz = -7.0f;
        m->back_left_leg->rx = -1.5707964f;
        m->back_left_leg->rpy = 21.0f;
        m->back_left_leg->rpz = 1.0f;
        m->back_right_leg->rx = -1.5707964f;
        m->back_right_leg->rpy = 21.0f;
        m->back_right_leg->rpz = 1.0f;
        m->state = 3;
    } else {
        m->state = 1;
    }
}

Model *mdl_ocelot_new(void) {
    ModelOcelot *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelOcelot", 64, 32);
    m->state = 1;
    /* setTextureOffset("head.main", 0, 0) / "head.nose" 0,24 / "head.ear1" 0,10 / "head.ear2" 6,10 */
    m->head = mp_new(b, 0, 0);
    mp_add_box(mp_tex_offset(m->head, 0, 0), -2.5f, -2, -3, 5, 4, 5, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 0, 24), -1.5f, 0, -4, 3, 2, 2, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 0, 10), -2, -3, 0, 1, 1, 2, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 6, 10), 1, -3, 0, 1, 1, 2, 0.0f);
    mp_set_rp(m->head, 0, 15, -9);
    m->body = mp_new(b, 20, 0);
    mp_add_box(m->body, -2, 3, -8, 4, 16, 6, 0.0f);
    mp_set_rp(m->body, 0, 12, -10);
    m->tail = mp_new(b, 0, 15);
    mp_add_box(m->tail, -0.5f, 0, 0, 1, 8, 1, 0.0f);
    m->tail->rx = 0.9f;
    mp_set_rp(m->tail, 0, 15, 8);
    m->tail2 = mp_new(b, 4, 15);
    mp_add_box(m->tail2, -0.5f, 0, 0, 1, 8, 1, 0.0f);
    mp_set_rp(m->tail2, 0, 20, 14);
    m->back_left_leg = mp_new(b, 8, 13);
    mp_add_box(m->back_left_leg, -1, 0, 1, 2, 6, 2, 0.0f);
    mp_set_rp(m->back_left_leg, 1.1f, 18, 5);
    m->back_right_leg = mp_new(b, 8, 13);
    mp_add_box(m->back_right_leg, -1, 0, 1, 2, 6, 2, 0.0f);
    mp_set_rp(m->back_right_leg, -1.1f, 18, 5);
    m->front_left_leg = mp_new(b, 40, 0);
    mp_add_box(m->front_left_leg, -1, 0, 0, 2, 10, 2, 0.0f);
    mp_set_rp(m->front_left_leg, 1.2f, 13.8f, -5);
    m->front_right_leg = mp_new(b, 40, 0);
    mp_add_box(m->front_right_leg, -1, 0, 0, 2, 10, 2, 0.0f);
    mp_set_rp(m->front_right_leg, -1.2f, 13.8f, -5);
    b->render = ocelot_render;
    b->set_angles = ocelot_set_angles;
    b->living_anims = ocelot_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelRabbit */
static void rabbit_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelRabbit *m = (ModelRabbit *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (mm->is_child) {
        glPushMatrix();
        glScalef(0.56666666f, 0.56666666f, 0.56666666f);
        glTranslatef(0.0f, 22.0f * f6, 2.0f * f6);
        mp_render(m->head, f6);
        mp_render(m->left_ear, f6);
        mp_render(m->right_ear, f6);
        mp_render(m->nose, f6);
        glPopMatrix();
        glPushMatrix();
        glScalef(0.4f, 0.4f, 0.4f);
        glTranslatef(0.0f, 36.0f * f6, 0.0f);
        mp_render(m->left_foot, f6);
        mp_render(m->right_foot, f6);
        mp_render(m->left_thigh, f6);
        mp_render(m->right_thigh, f6);
        mp_render(m->body, f6);
        mp_render(m->left_arm, f6);
        mp_render(m->right_arm, f6);
        mp_render(m->tail, f6);
        glPopMatrix();
    } else {
        glPushMatrix();
        glScalef(0.6f, 0.6f, 0.6f);
        glTranslatef(0.0f, 16.0f * f6, 0.0f);
        mp_render(m->left_foot, f6);
        mp_render(m->right_foot, f6);
        mp_render(m->left_thigh, f6);
        mp_render(m->right_thigh, f6);
        mp_render(m->body, f6);
        mp_render(m->left_arm, f6);
        mp_render(m->right_arm, f6);
        mp_render(m->head, f6);
        mp_render(m->right_ear, f6);
        mp_render(m->left_ear, f6);
        mp_render(m->tail, f6);
        mp_render(m->nose, f6);
        glPopMatrix();
    }
}

/* EntityRabbit.getJumpCompletion */
static float rabbit_jump_completion(Entity *e, float f) {
    int dur = ent_int(e, "rabbit.jump_duration", 0);
    if (dur == 0) return 0.0f;
    return ((float)ent_int(e, "rabbit.jump_ticks", 0) + f) / (float)dur;
}

static void rabbit_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelRabbit *m = (ModelRabbit *)mm;
    (void)f; (void)f2; (void)f6;
    float f7 = f3 - (float)(e ? e->ticksExisted : 0);
    m->nose->rx = f5 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->right_ear->rx = f5 * DEG2RAD;
    m->left_ear->rx = f5 * DEG2RAD;
    m->nose->ry = f4 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    m->right_ear->ry = m->nose->ry - 0.2617994f;
    m->left_ear->ry = m->nose->ry + 0.2617994f;
    m->jump_rotation = e ? mh_sin(rabbit_jump_completion(e, f7) * PI_F) : 0.0f;
    m->left_thigh->rx = (m->jump_rotation * 50.0f - 21.0f) * DEG2RAD;
    m->right_thigh->rx = (m->jump_rotation * 50.0f - 21.0f) * DEG2RAD;
    m->left_foot->rx = m->jump_rotation * 50.0f * DEG2RAD;
    m->right_foot->rx = m->jump_rotation * 50.0f * DEG2RAD;
    m->left_arm->rx = (m->jump_rotation * -40.0f - 11.0f) * DEG2RAD;
    m->right_arm->rx = (m->jump_rotation * -40.0f - 11.0f) * DEG2RAD;
}

static void rabbit_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelRabbit *m = (ModelRabbit *)mm;
    (void)f; (void)f2;
    if (e) m->jump_rotation = mh_sin(rabbit_jump_completion(e, f3) * PI_F);
}

static MPart *rabbit_part(Model *b, int u, int v, float x, float y, float z, int dx, int dy, int dz, float rpx, float rpy, float rpz, float rx, float ry) {
    MPart *p = mp_new(b, u, v);
    mp_add_box(p, x, y, z, dx, dy, dz, 0.0f);
    mp_set_rp(p, rpx, rpy, rpz);
    p->mirror = 1;           /* set after addBox in the Java constructor: boxes are not mirrored */
    p->rx = rx; p->ry = ry; p->rz = 0.0f;
    return p;
}

Model *mdl_rabbit_new(void) {
    ModelRabbit *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelRabbit", 64, 32);
    m->left_foot = rabbit_part(b, 26, 24, -1, 5.5f, -3.7f, 2, 1, 7, 3, 17.5f, 3.7f, 0.0f, 0.0f);
    m->right_foot = rabbit_part(b, 8, 24, -1, 5.5f, -3.7f, 2, 1, 7, -3, 17.5f, 3.7f, 0.0f, 0.0f);
    m->left_thigh = rabbit_part(b, 30, 15, -1, 0, 0, 2, 4, 5, 3, 17.5f, 3.7f, -0.34906584f, 0.0f);
    m->right_thigh = rabbit_part(b, 16, 15, -1, 0, 0, 2, 4, 5, -3, 17.5f, 3.7f, -0.34906584f, 0.0f);
    m->body = rabbit_part(b, 0, 0, -3, -2, -10, 6, 5, 10, 0, 19, 8, -0.34906584f, 0.0f);
    m->left_arm = rabbit_part(b, 8, 15, -1, 0, -1, 2, 7, 2, 3, 17, -1, -0.17453292f, 0.0f);
    m->right_arm = rabbit_part(b, 0, 15, -1, 0, -1, 2, 7, 2, -3, 17, -1, -0.17453292f, 0.0f);
    m->head = rabbit_part(b, 32, 0, -2.5f, -4, -5, 5, 4, 5, 0, 16, -1, 0.0f, 0.0f);
    m->right_ear = rabbit_part(b, 52, 0, -2.5f, -9, -1, 2, 5, 1, 0, 16, -1, 0.0f, -0.2617994f);
    m->left_ear = rabbit_part(b, 58, 0, 0.5f, -9, -1, 2, 5, 1, 0, 16, -1, 0.0f, 0.2617994f);
    m->tail = rabbit_part(b, 52, 6, -1.5f, -1.5f, 0, 3, 3, 2, 0, 20, 7, -0.3490659f, 0.0f);
    m->nose = rabbit_part(b, 32, 9, -0.5f, -2.5f, -5.5f, 1, 1, 1, 0, 16, -1, 0.0f, 0.0f);
    b->render = rabbit_render;
    b->set_angles = rabbit_set_angles;
    b->living_anims = rabbit_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelHorse (1.12) */
static int horse_is_chest_type(Entity *e) {
    const char *t = ent_type(e);
    return !strcmp(t, "minecraft:donkey") || !strcmp(t, "minecraft:mule") || !strcmp(t, "minecraft:llama");
}

static void horse_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelHorse *m = (ModelHorse *)mm;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    float f7 = e ? ent_float(e, "horse.prev_grass_eat", ent_float(e, "horse.grass_eat", 0.0f)) : 0.0f;
    int bl = e ? ent_is_child(e) : 0;
    int bl2 = !bl && e && ent_int(e, "horse.saddled", 0);
    int bl3 = e && horse_is_chest_type(e);
    int bl4 = !bl && bl3 && ent_int(e, "horse.chest", 0);
    float f8 = 0.5f;   /* AbstractHorse.getHorseSize */
    int bl5 = e && ent_int(e, "horse.ridden", 0);
    if (bl2) {
        mp_render(m->face_ropes, f6);
        mp_render(m->saddle_bottom, f6);
        mp_render(m->saddle_front, f6);
        mp_render(m->saddle_back, f6);
        mp_render(m->left_saddle_rope, f6);
        mp_render(m->left_saddle_metal, f6);
        mp_render(m->right_saddle_rope, f6);
        mp_render(m->right_saddle_metal, f6);
        mp_render(m->left_face_metal, f6);
        mp_render(m->right_face_metal, f6);
        if (bl5) {
            mp_render(m->left_rein, f6);
            mp_render(m->right_rein, f6);
        }
    }
    if (bl) {
        glPushMatrix();
        glScalef(f8, 0.5f + f8 * 0.5f, f8);
        glTranslatef(0.0f, 0.95f * (1.0f - f8), 0.0f);
    }
    mp_render(m->back_left_leg, f6);
    mp_render(m->back_left_shin, f6);
    mp_render(m->back_left_hoof, f6);
    mp_render(m->back_right_leg, f6);
    mp_render(m->back_right_shin, f6);
    mp_render(m->back_right_hoof, f6);
    mp_render(m->front_left_leg, f6);
    mp_render(m->front_left_shin, f6);
    mp_render(m->front_left_hoof, f6);
    mp_render(m->front_right_leg, f6);
    mp_render(m->front_right_shin, f6);
    mp_render(m->front_right_hoof, f6);
    if (bl) {
        glPopMatrix();
        glPushMatrix();
        glScalef(f8, f8, f8);
        glTranslatef(0.0f, 1.35f * (1.0f - f8), 0.0f);
    }
    mp_render(m->body, f6);
    mp_render(m->tail_base, f6);
    mp_render(m->tail_middle, f6);
    mp_render(m->tail_tip, f6);
    mp_render(m->neck, f6);
    mp_render(m->mane, f6);
    if (bl) {
        glPopMatrix();
        glPushMatrix();
        float f9 = 0.5f + f8 * f8 * 0.5f;
        glScalef(f9, f9, f9);
        if (f7 <= 0.0f) glTranslatef(0.0f, 1.35f * (1.0f - f8), 0.0f);
        else glTranslatef(0.0f, 0.9f * (1.0f - f8) * f7 + 1.35f * (1.0f - f8) * (1.0f - f7), 0.15f * (1.0f - f8) * f7);
    }
    if (bl3) {
        mp_render(m->mule_left_ear, f6);
        mp_render(m->mule_right_ear, f6);
    } else {
        mp_render(m->horse_left_ear, f6);
        mp_render(m->horse_right_ear, f6);
    }
    mp_render(m->head, f6);
    if (bl) glPopMatrix();
    if (bl4) {
        mp_render(m->mule_left_chest, f6);
        mp_render(m->mule_right_chest, f6);
    }
}

static float horse_update_rotation(float f, float f2, float f3) {
    float f4 = f2 - f;
    while (f4 < -180.0f) f4 += 360.0f;
    while (f4 >= 180.0f) f4 -= 360.0f;
    return f + f3 * f4;
}

static float lerp_key(Entity *e, const char *prev, const char *cur, float p) {
    float c = ent_float(e, cur, 0.0f);
    float pr = ent_float(e, prev, c);
    return pr + (c - pr) * p;
}

static void horse_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelHorse *m = (ModelHorse *)mm;
    if (!e) return;
    float f4 = horse_update_rotation(e->prevRenderYawOffset, e->renderYawOffset, f3);
    float f5 = horse_update_rotation(e->prevRotationYawHead, e->rotationYawHead, f3);
    float f6 = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f3;
    float f7 = f5 - f4;
    float f8 = f6 * DEG2RAD;
    if (f7 > 20.0f) f7 = 20.0f;
    if (f7 < -20.0f) f7 = -20.0f;
    if (f2 > 0.2f) f8 += mh_cos(f * 0.4f) * 0.15f * f2;
    float f9 = lerp_key(e, "horse.prev_grass_eat", "horse.grass_eat", f3);
    float f10 = lerp_key(e, "horse.prev_rear", "horse.rear", f3);
    float f11 = 1.0f - f10;
    float f12 = lerp_key(e, "horse.prev_mouth", "horse.mouth", f3);
    int bl = ent_int(e, "horse.tail_counter", 0) != 0;
    int bl2 = ent_int(e, "horse.saddled", 0);
    int bl3 = ent_int(e, "horse.ridden", 0);
    float f13 = (float)e->ticksExisted + f3;
    float f14 = mh_cos(f * 0.6662f + PI_F);
    float f15 = f14 * 0.8f * f2;
    m->head->rpy = 4.0f;
    m->head->rpz = -10.0f;
    m->tail_base->rpy = 3.0f;
    m->tail_middle->rpz = 14.0f;
    m->mule_right_chest->rpy = 3.0f;
    m->mule_right_chest->rpz = 10.0f;
    m->body->rx = 0.0f;
    m->head->rx = 0.5235988f + f8;
    m->head->ry = f7 * DEG2RAD;
    float mx = 1.0f - fmaxf2(f10, f9);
    m->head->rx = f10 * (0.2617994f + f8) + f9 * 2.1816616f + mx * m->head->rx;
    m->head->ry = f10 * f7 * DEG2RAD + mx * m->head->ry;
    m->head->rpy = f10 * -6.0f + f9 * 11.0f + mx * m->head->rpy;
    m->head->rpz = f10 * -1.0f + f9 * -10.0f + mx * m->head->rpz;
    m->tail_base->rpy = f10 * 9.0f + f11 * m->tail_base->rpy;
    m->tail_middle->rpz = f10 * 18.0f + f11 * m->tail_middle->rpz;
    m->mule_right_chest->rpy = f10 * 5.5f + f11 * m->mule_right_chest->rpy;
    m->mule_right_chest->rpz = f10 * 15.0f + f11 * m->mule_right_chest->rpz;
    m->body->rx = f10 * -0.7853982f + f11 * m->body->rx;
    m->horse_left_ear->rpy = m->head->rpy;
    m->horse_right_ear->rpy = m->head->rpy;
    m->mule_left_ear->rpy = m->head->rpy;
    m->mule_right_ear->rpy = m->head->rpy;
    m->neck->rpy = m->head->rpy;
    m->upper_mouth->rpy = 0.02f;
    m->lower_mouth->rpy = 0.0f;
    m->mane->rpy = m->head->rpy;
    m->horse_left_ear->rpz = m->head->rpz;
    m->horse_right_ear->rpz = m->head->rpz;
    m->mule_left_ear->rpz = m->head->rpz;
    m->mule_right_ear->rpz = m->head->rpz;
    m->neck->rpz = m->head->rpz;
    m->upper_mouth->rpz = 0.02f - f12;
    m->lower_mouth->rpz = f12;
    m->mane->rpz = m->head->rpz;
    m->horse_left_ear->rx = m->head->rx;
    m->horse_right_ear->rx = m->head->rx;
    m->mule_left_ear->rx = m->head->rx;
    m->mule_right_ear->rx = m->head->rx;
    m->neck->rx = m->head->rx;
    m->upper_mouth->rx = -0.09424778f * f12;
    m->lower_mouth->rx = 0.15707964f * f12;
    m->mane->rx = m->head->rx;
    m->horse_left_ear->ry = m->head->ry;
    m->horse_right_ear->ry = m->head->ry;
    m->mule_left_ear->ry = m->head->ry;
    m->mule_right_ear->ry = m->head->ry;
    m->neck->ry = m->head->ry;
    m->upper_mouth->ry = 0.0f;
    m->lower_mouth->ry = 0.0f;
    m->mane->ry = m->head->ry;
    m->mule_left_chest->rx = f15 / 5.0f;
    m->mule_right_chest->rx = -f15 / 5.0f;
    float f16 = 0.2617994f * f10;
    float f17 = mh_cos(f13 * 0.6f + PI_F);
    m->front_left_leg->rpy = -2.0f * f10 + 9.0f * f11;
    m->front_left_leg->rpz = -2.0f * f10 + -8.0f * f11;
    m->front_right_leg->rpy = m->front_left_leg->rpy;
    m->front_right_leg->rpz = m->front_left_leg->rpz;
    m->back_left_shin->rpy = m->back_left_leg->rpy + mh_sin(1.5707964f + f16 + f11 * -f14 * 0.5f * f2) * 7.0f;
    m->back_left_shin->rpz = m->back_left_leg->rpz + mh_cos(-1.5707964f + f16 + f11 * -f14 * 0.5f * f2) * 7.0f;
    m->back_right_shin->rpy = m->back_right_leg->rpy + mh_sin(1.5707964f + f16 + f11 * f14 * 0.5f * f2) * 7.0f;
    m->back_right_shin->rpz = m->back_right_leg->rpz + mh_cos(-1.5707964f + f16 + f11 * f14 * 0.5f * f2) * 7.0f;
    float f18 = (-1.0471976f + f17) * f10 + f15 * f11;
    float f19 = (-1.0471976f - f17) * f10 + -f15 * f11;
    m->front_left_shin->rpy = m->front_left_leg->rpy + mh_sin(1.5707964f + f18) * 7.0f;
    m->front_left_shin->rpz = m->front_left_leg->rpz + mh_cos(-1.5707964f + f18) * 7.0f;
    m->front_right_shin->rpy = m->front_right_leg->rpy + mh_sin(1.5707964f + f19) * 7.0f;
    m->front_right_shin->rpz = m->front_right_leg->rpz + mh_cos(-1.5707964f + f19) * 7.0f;
    m->back_left_leg->rx = f16 + -f14 * 0.5f * f2 * f11;
    m->back_left_hoof->rx = m->back_left_shin->rx = -0.08726646f * f10 + (-f14 * 0.5f * f2 - fmaxf2(0.0f, f14 * 0.5f * f2)) * f11;
    m->back_right_leg->rx = f16 + f14 * 0.5f * f2 * f11;
    m->back_right_hoof->rx = m->back_right_shin->rx = -0.08726646f * f10 + (f14 * 0.5f * f2 - fmaxf2(0.0f, -f14 * 0.5f * f2)) * f11;
    m->front_left_leg->rx = f18;
    m->front_left_hoof->rx = m->front_left_shin->rx = (m->front_left_leg->rx + PI_F * fmaxf2(0.0f, 0.2f + f17 * 0.2f)) * f10 + (f15 + fmaxf2(0.0f, f14 * 0.5f * f2)) * f11;
    m->front_right_leg->rx = f19;
    m->front_right_hoof->rx = m->front_right_shin->rx = (m->front_right_leg->rx + PI_F * fmaxf2(0.0f, 0.2f - f17 * 0.2f)) * f10 + (-f15 + fmaxf2(0.0f, -f14 * 0.5f * f2)) * f11;
    m->back_left_hoof->rpy = m->back_left_shin->rpy;
    m->back_left_hoof->rpz = m->back_left_shin->rpz;
    m->back_right_hoof->rpy = m->back_right_shin->rpy;
    m->back_right_hoof->rpz = m->back_right_shin->rpz;
    m->front_left_hoof->rpy = m->front_left_shin->rpy;
    m->front_left_hoof->rpz = m->front_left_shin->rpz;
    m->front_right_hoof->rpy = m->front_right_shin->rpy;
    m->front_right_hoof->rpz = m->front_right_shin->rpz;
    if (bl2) {
        m->saddle_bottom->rpy = f10 * 0.5f + f11 * 2.0f;
        m->saddle_bottom->rpz = f10 * 11.0f + f11 * 2.0f;
        m->saddle_front->rpy = m->saddle_bottom->rpy;
        m->saddle_back->rpy = m->saddle_bottom->rpy;
        m->left_saddle_rope->rpy = m->saddle_bottom->rpy;
        m->right_saddle_rope->rpy = m->saddle_bottom->rpy;
        m->left_saddle_metal->rpy = m->saddle_bottom->rpy;
        m->right_saddle_metal->rpy = m->saddle_bottom->rpy;
        m->mule_left_chest->rpy = m->mule_right_chest->rpy;
        m->saddle_front->rpz = m->saddle_bottom->rpz;
        m->saddle_back->rpz = m->saddle_bottom->rpz;
        m->left_saddle_rope->rpz = m->saddle_bottom->rpz;
        m->right_saddle_rope->rpz = m->saddle_bottom->rpz;
        m->left_saddle_metal->rpz = m->saddle_bottom->rpz;
        m->right_saddle_metal->rpz = m->saddle_bottom->rpz;
        m->mule_left_chest->rpz = m->mule_right_chest->rpz;
        m->saddle_bottom->rx = m->body->rx;
        m->saddle_front->rx = m->body->rx;
        m->saddle_back->rx = m->body->rx;
        m->left_rein->rpy = m->head->rpy;
        m->right_rein->rpy = m->head->rpy;
        m->face_ropes->rpy = m->head->rpy;
        m->left_face_metal->rpy = m->head->rpy;
        m->right_face_metal->rpy = m->head->rpy;
        m->left_rein->rpz = m->head->rpz;
        m->right_rein->rpz = m->head->rpz;
        m->face_ropes->rpz = m->head->rpz;
        m->left_face_metal->rpz = m->head->rpz;
        m->right_face_metal->rpz = m->head->rpz;
        m->left_rein->rx = f8;
        m->right_rein->rx = f8;
        m->face_ropes->rx = m->head->rx;
        m->left_face_metal->rx = m->head->rx;
        m->right_face_metal->rx = m->head->rx;
        m->face_ropes->ry = m->head->ry;
        m->left_face_metal->ry = m->head->ry;
        m->left_rein->ry = m->head->ry;
        m->right_face_metal->ry = m->head->ry;
        m->right_rein->ry = m->head->ry;
        if (bl3) {
            m->left_saddle_rope->rx = -1.0471976f;
            m->left_saddle_metal->rx = -1.0471976f;
            m->right_saddle_rope->rx = -1.0471976f;
            m->right_saddle_metal->rx = -1.0471976f;
            m->left_saddle_rope->rz = 0.0f;
            m->left_saddle_metal->rz = 0.0f;
            m->right_saddle_rope->rz = 0.0f;
            m->right_saddle_metal->rz = 0.0f;
        } else {
            m->left_saddle_rope->rx = f15 / 3.0f;
            m->left_saddle_metal->rx = f15 / 3.0f;
            m->right_saddle_rope->rx = f15 / 3.0f;
            m->right_saddle_metal->rx = f15 / 3.0f;
            m->left_saddle_rope->rz = f15 / 5.0f;
            m->left_saddle_metal->rz = f15 / 5.0f;
            m->right_saddle_rope->rz = -f15 / 5.0f;
            m->right_saddle_metal->rz = -f15 / 5.0f;
        }
    }
    f16 = -1.3089969f + f2 * 1.5f;
    if (f16 > 0.0f) f16 = 0.0f;
    if (bl) {
        m->tail_base->ry = mh_cos(f13 * 0.7f);
        f16 = 0.0f;
    } else {
        m->tail_base->ry = 0.0f;
    }
    m->tail_middle->ry = m->tail_base->ry;
    m->tail_tip->ry = m->tail_base->ry;
    m->tail_middle->rpy = m->tail_base->rpy;
    m->tail_tip->rpy = m->tail_base->rpy;
    m->tail_middle->rpz = m->tail_base->rpz;
    m->tail_tip->rpz = m->tail_base->rpz;
    m->tail_base->rx = f16;
    m->tail_middle->rx = f16;
    m->tail_tip->rx = -0.2617994f + f16;
}

static MPart *hp(Model *b, int u, int v, float x, float y, float z, int dx, int dy, int dz, float rpx, float rpy, float rpz) {
    MPart *p = mp_new(b, u, v);
    mp_add_box(p, x, y, z, dx, dy, dz, 0.0f);
    mp_set_rp(p, rpx, rpy, rpz);
    return p;
}

Model *mdl_horse_new(void) {
    ModelHorse *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelHorse", 64, 32);
    b->tex_w = 128;
    b->tex_h = 128;
    m->body = hp(b, 0, 34, -5, -8, -19, 10, 10, 24, 0, 11, 9);
    m->tail_base = hp(b, 44, 0, -1, -1, 0, 2, 2, 3, 0, 3, 14);
    m->tail_base->rx = -1.134464f;
    m->tail_middle = hp(b, 38, 7, -1.5f, -2, 3, 3, 4, 7, 0, 3, 14);
    m->tail_middle->rx = -1.134464f;
    m->tail_tip = hp(b, 24, 3, -1.5f, -4.5f, 9, 3, 4, 7, 0, 3, 14);
    m->tail_tip->rx = -1.3962634f;
    m->back_left_leg = hp(b, 78, 29, -2.5f, -2, -2.5f, 4, 9, 5, 4, 9, 11);
    m->back_left_shin = hp(b, 78, 43, -2, 0, -1.5f, 3, 5, 3, 4, 16, 11);
    m->back_left_hoof = hp(b, 78, 51, -2.5f, 5.1f, -2, 4, 3, 4, 4, 16, 11);
    m->back_right_leg = hp(b, 96, 29, -1.5f, -2, -2.5f, 4, 9, 5, -4, 9, 11);
    m->back_right_shin = hp(b, 96, 43, -1, 0, -1.5f, 3, 5, 3, -4, 16, 11);
    m->back_right_hoof = hp(b, 96, 51, -1.5f, 5.1f, -2, 4, 3, 4, -4, 16, 11);
    m->front_left_leg = hp(b, 44, 29, -1.9f, -1, -2.1f, 3, 8, 4, 4, 9, -8);
    m->front_left_shin = hp(b, 44, 41, -1.9f, 0, -1.6f, 3, 5, 3, 4, 16, -8);
    m->front_left_hoof = hp(b, 44, 51, -2.4f, 5.1f, -2.1f, 4, 3, 4, 4, 16, -8);
    m->front_right_leg = hp(b, 60, 29, -1.1f, -1, -2.1f, 3, 8, 4, -4, 9, -8);
    m->front_right_shin = hp(b, 60, 41, -1.1f, 0, -1.6f, 3, 5, 3, -4, 16, -8);
    m->front_right_hoof = hp(b, 60, 51, -1.6f, 5.1f, -2.1f, 4, 3, 4, -4, 16, -8);
    m->head = hp(b, 0, 0, -2.5f, -10, -1.5f, 5, 5, 7, 0, 4, -10);
    m->head->rx = 0.5235988f;
    m->upper_mouth = hp(b, 24, 18, -2, -10, -7, 4, 3, 6, 0, 3.95f, -10);
    m->upper_mouth->rx = 0.5235988f;
    m->lower_mouth = hp(b, 24, 27, -2, -7, -6.5f, 4, 2, 5, 0, 4, -10);
    m->lower_mouth->rx = 0.5235988f;
    mp_add_child(m->head, m->upper_mouth);
    mp_add_child(m->head, m->lower_mouth);
    m->horse_left_ear = hp(b, 0, 0, 0.45f, -12, 4, 2, 3, 1, 0, 4, -10);
    m->horse_left_ear->rx = 0.5235988f;
    m->horse_right_ear = hp(b, 0, 0, -2.45f, -12, 4, 2, 3, 1, 0, 4, -10);
    m->horse_right_ear->rx = 0.5235988f;
    m->mule_left_ear = hp(b, 0, 12, -2, -16, 4, 2, 7, 1, 0, 4, -10);
    m->mule_left_ear->rx = 0.5235988f;
    m->mule_left_ear->rz = 0.2617994f;
    m->mule_right_ear = hp(b, 0, 12, 0, -16, 4, 2, 7, 1, 0, 4, -10);
    m->mule_right_ear->rx = 0.5235988f;
    m->mule_right_ear->rz = -0.2617994f;
    m->neck = hp(b, 0, 12, -2.05f, -9.8f, -2, 4, 14, 8, 0, 4, -10);
    m->neck->rx = 0.5235988f;
    m->mule_left_chest = hp(b, 0, 34, -3, 0, 0, 8, 8, 3, -7.5f, 3, 10);
    m->mule_left_chest->ry = 1.5707964f;
    m->mule_right_chest = hp(b, 0, 47, -3, 0, 0, 8, 8, 3, 4.5f, 3, 10);
    m->mule_right_chest->ry = 1.5707964f;
    m->saddle_bottom = hp(b, 80, 0, -5, 0, -3, 10, 1, 8, 0, 2, 2);
    m->saddle_front = hp(b, 106, 9, -1.5f, -1, -3, 3, 1, 2, 0, 2, 2);
    m->saddle_back = hp(b, 80, 9, -4, -1, 3, 8, 1, 2, 0, 2, 2);
    m->left_saddle_metal = hp(b, 74, 0, -0.5f, 6, -1, 1, 2, 2, 5, 3, 2);
    m->left_saddle_rope = hp(b, 70, 0, -0.5f, 0, -0.5f, 1, 6, 1, 5, 3, 2);
    m->right_saddle_metal = hp(b, 74, 4, -0.5f, 6, -1, 1, 2, 2, -5, 3, 2);
    m->right_saddle_rope = hp(b, 80, 0, -0.5f, 0, -0.5f, 1, 6, 1, -5, 3, 2);
    m->left_face_metal = hp(b, 74, 13, 1.5f, -8, -4, 1, 2, 2, 0, 4, -10);
    m->left_face_metal->rx = 0.5235988f;
    m->right_face_metal = hp(b, 74, 13, -2.5f, -8, -4, 1, 2, 2, 0, 4, -10);
    m->right_face_metal->rx = 0.5235988f;
    m->left_rein = hp(b, 44, 10, 2.6f, -6, -6, 0, 3, 16, 0, 4, -10);
    m->right_rein = hp(b, 44, 5, -2.6f, -6, -6, 0, 3, 16, 0, 4, -10);
    m->mane = hp(b, 58, 0, -1, -11.5f, 5, 2, 16, 4, 0, 4, -10);
    m->mane->rx = 0.5235988f;
    m->face_ropes = mp_new(b, 80, 12);
    mp_add_box(m->face_ropes, -2.5f, -10.1f, -7, 5, 5, 12, 0.2f);
    mp_set_rp(m->face_ropes, 0, 4, -10);
    m->face_ropes->rx = 0.5235988f;
    b->render = horse_render;
    b->living_anims = horse_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelParrot */
static void parrot_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelParrot *m = (ModelParrot *)mm;
    (void)e; (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    mp_render(m->body, f6);
    mp_render(m->wing_left, f6);
    mp_render(m->wing_right, f6);
    mp_render(m->tail, f6);
    mp_render(m->head, f6);
    mp_render(m->leg_left, f6);
    mp_render(m->leg_right, f6);
}

static void parrot_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelParrot *m = (ModelParrot *)mm;
    (void)f6;
    float f7 = f3 * 0.3f;
    m->head->rx = f5 * DEG2RAD;
    m->head->ry = f4 * DEG2RAD;
    m->head->rz = 0.0f;
    m->head->rpx = 0.0f;
    m->body->rpx = 0.0f;
    m->tail->rpx = 0.0f;
    m->wing_right->rpx = -1.5f;
    m->wing_left->rpx = 1.5f;
    if (m->state != PARROT_FLYING) {
        if (m->state == PARROT_SITTING) return;
        if (m->state == PARROT_PARTY) {
            float t = (float)(e ? e->ticksExisted : 0);
            float f8 = mh_cos(t), f9 = mh_sin(t);
            m->head->rpx = f8;
            m->head->rpy = 15.69f + f9;
            m->head->rx = 0.0f;
            m->head->ry = 0.0f;
            m->head->rz = mh_sin(t) * 0.4f;
            m->body->rpx = f8;
            m->body->rpy = 16.5f + f9;
            m->wing_left->rz = -0.0873f - f3;
            m->wing_left->rpx = 1.5f + f8;
            m->wing_left->rpy = 16.94f + f9;
            m->wing_right->rz = 0.0873f + f3;
            m->wing_right->rpx = -1.5f + f8;
            m->wing_right->rpy = 16.94f + f9;
            m->tail->rpx = f8;
            m->tail->rpy = 21.07f + f9;
            return;
        }
        m->leg_left->rx += mh_cos(f * 0.6662f) * 1.4f * f2;
        m->leg_right->rx += mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    }
    m->head->rpy = 15.69f + f7;
    m->tail->rx = 1.015f + mh_cos(f * 0.6662f) * 0.3f * f2;
    m->tail->rpy = 21.07f + f7;
    m->body->rpy = 16.5f + f7;
    m->wing_left->rz = -0.0873f - f3;
    m->wing_left->rpy = 16.94f + f7;
    m->wing_right->rz = 0.0873f + f3;
    m->wing_right->rpy = 16.94f + f7;
    m->leg_left->rpy = 22.0f + f7;
    m->leg_right->rpy = 22.0f + f7;
}

static void parrot_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelParrot *m = (ModelParrot *)mm;
    (void)f; (void)f2; (void)f3;
    m->feather->rx = -0.2214f;
    m->body->rx = 0.4937f;
    m->wing_left->rx = -0.6981f;
    m->wing_left->ry = -PI_F;
    m->wing_right->rx = -0.6981f;
    m->wing_right->ry = -PI_F;
    m->leg_left->rx = -0.0299f;
    m->leg_right->rx = -0.0299f;
    m->leg_left->rpy = 22.0f;
    m->leg_right->rpy = 22.0f;
    if (!e || strcmp(ent_type(e), "minecraft:parrot")) return;
    if (ent_int(e, "parrot.party", 0)) {
        m->leg_left->rz = -0.34906584f;
        m->leg_right->rz = 0.34906584f;
        m->state = PARROT_PARTY;
        return;
    }
    if (ent_int(e, "sitting", 0)) {
        m->head->rpy = 17.59f;
        m->tail->rx = 1.5388988f;
        m->tail->rpy = 22.97f;
        m->body->rpy = 18.4f;
        m->wing_left->rz = -0.0873f;
        m->wing_left->rpy = 18.84f;
        m->wing_right->rz = 0.0873f;
        m->wing_right->rpy = 18.84f;
        m->leg_left->rpy += 1.9f;
        m->leg_right->rpy += 1.9f;
        m->leg_left->rx += 1.5707964f;
        m->leg_right->rx += 1.5707964f;
        m->state = PARROT_SITTING;
    } else if (ent_int(e, "parrot.flying", !e->onGround)) {
        m->leg_left->rx += 0.6981317f;
        m->leg_right->rx += 0.6981317f;
        m->state = PARROT_FLYING;
    } else {
        m->state = PARROT_STANDING;
    }
    m->leg_left->rz = 0.0f;
    m->leg_right->rz = 0.0f;
}

Model *mdl_parrot_new(void) {
    ModelParrot *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelParrot", 64, 32);
    m->state = PARROT_STANDING;
    b->tex_w = 32;
    b->tex_h = 32;
    m->body = hp(b, 2, 8, -1.5f, 0, -1.5f, 3, 6, 3, 0, 16.5f, -3);
    m->tail = hp(b, 22, 1, -1.5f, -1, -1, 3, 4, 1, 0, 21.07f, 1.16f);
    m->wing_left = hp(b, 19, 8, -0.5f, 0, -1.5f, 1, 5, 3, 1.5f, 16.94f, -2.76f);
    m->wing_right = hp(b, 19, 8, -0.5f, 0, -1.5f, 1, 5, 3, -1.5f, 16.94f, -2.76f);
    m->head = hp(b, 2, 2, -1, -1.5f, -1, 2, 3, 2, 0, 15.69f, -2.76f);
    m->head2 = hp(b, 10, 0, -1, -0.5f, -2, 2, 1, 4, 0, -2, -1);
    mp_add_child(m->head, m->head2);
    m->beak1 = hp(b, 11, 7, -0.5f, -1, -0.5f, 1, 2, 1, 0, -0.5f, -1.5f);
    mp_add_child(m->head, m->beak1);
    m->beak2 = hp(b, 16, 7, -0.5f, 0, -0.5f, 1, 2, 1, 0, -1.75f, -2.45f);
    mp_add_child(m->head, m->beak2);
    m->feather = hp(b, 2, 18, 0, -4, -2, 0, 5, 4, 0, -2.15f, 0.15f);
    mp_add_child(m->head, m->feather);
    m->leg_left = hp(b, 14, 18, -0.5f, 0, -0.5f, 1, 2, 1, 1, 22, -1.05f);
    m->leg_right = hp(b, 14, 18, -0.5f, 0, -0.5f, 1, 2, 1, -1, 22, -1.05f);
    b->render = parrot_render;
    b->set_angles = parrot_set_angles;
    b->living_anims = parrot_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelBat */
static void bat_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBat *m = (ModelBat *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
}

static void bat_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBat *m = (ModelBat *)mm;
    (void)f; (void)f2; (void)f6;
    if (e && ent_int(e, "bat.hanging", 0)) {
        m->head->rx = f5 * DEG2RAD;
        m->head->ry = PI_F - f4 * DEG2RAD;
        m->head->rz = PI_F;
        mp_set_rp(m->head, 0, -2, 0);
        mp_set_rp(m->right_wing, -3, 0, 3);
        mp_set_rp(m->left_wing, 3, 0, 3);
        m->body->rx = PI_F;
        m->right_wing->rx = -0.15707964f;
        m->right_wing->ry = -1.2566371f;
        m->outer_right_wing->ry = -1.7278761f;
        m->left_wing->rx = m->right_wing->rx;
        m->left_wing->ry = -m->right_wing->ry;
        m->outer_left_wing->ry = -m->outer_right_wing->ry;
    } else {
        m->head->rx = f5 * DEG2RAD;
        m->head->ry = f4 * DEG2RAD;
        m->head->rz = 0.0f;
        mp_set_rp(m->head, 0, 0, 0);
        mp_set_rp(m->right_wing, 0, 0, 0);
        mp_set_rp(m->left_wing, 0, 0, 0);
        m->body->rx = 0.7853982f + mh_cos(f3 * 0.1f) * 0.15f;
        m->body->ry = 0.0f;
        m->right_wing->ry = mh_cos(f3 * 1.3f) * PI_F * 0.25f;
        m->left_wing->ry = -m->right_wing->ry;
        m->outer_right_wing->ry = m->right_wing->ry * 0.5f;
        m->outer_left_wing->ry = -m->right_wing->ry * 0.5f;
    }
}

Model *mdl_bat_new(void) {
    ModelBat *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelBat", 64, 32);
    b->tex_w = 64;
    b->tex_h = 64;
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -3, -3, -3, 6, 6, 6, 0.0f);
    MPart *ear = mp_new(b, 24, 0);
    mp_add_box(ear, -4, -6, -2, 3, 4, 1, 0.0f);
    mp_add_child(m->head, ear);
    MPart *ear2 = mp_new(b, 24, 0);
    ear2->mirror = 1;
    mp_add_box(ear2, 1, -6, -2, 3, 4, 1, 0.0f);
    mp_add_child(m->head, ear2);
    m->body = mp_new(b, 0, 16);
    mp_add_box(m->body, -3, 4, -3, 6, 12, 6, 0.0f);
    mp_add_box(mp_tex_offset(m->body, 0, 34), -5, 16, 0, 10, 6, 1, 0.0f);
    m->right_wing = mp_new(b, 42, 0);
    mp_add_box(m->right_wing, -12, 1, 1.5f, 10, 16, 1, 0.0f);
    m->outer_right_wing = mp_new(b, 24, 16);
    mp_set_rp(m->outer_right_wing, -12, 1, 1.5f);
    mp_add_box(m->outer_right_wing, -8, 1, 0, 8, 12, 1, 0.0f);
    m->left_wing = mp_new(b, 42, 0);
    m->left_wing->mirror = 1;
    mp_add_box(m->left_wing, 2, 1, 1.5f, 10, 16, 1, 0.0f);
    m->outer_left_wing = mp_new(b, 24, 16);
    m->outer_left_wing->mirror = 1;
    mp_set_rp(m->outer_left_wing, 12, 1, 1.5f);
    mp_add_box(m->outer_left_wing, 0, 1, 0, 8, 12, 1, 0.0f);
    mp_add_child(m->body, m->right_wing);
    mp_add_child(m->body, m->left_wing);
    mp_add_child(m->right_wing, m->outer_right_wing);
    mp_add_child(m->left_wing, m->outer_left_wing);
    b->render = bat_render;
    b->set_angles = bat_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelSquid */
static void squid_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelSquid *m = (ModelSquid *)mm;
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)e;
    for (int i = 0; i < 8; i++) m->tentacles[i]->rx = f3;
}

static void squid_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSquid *m = (ModelSquid *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->body, f6);
    for (int i = 0; i < 8; i++) mp_render(m->tentacles[i], f6);
}

Model *mdl_squid_new(void) {
    ModelSquid *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelSquid", 64, 32);
    m->body = mp_new(b, 0, 0);
    mp_add_box(m->body, -6, -8, -6, 12, 16, 12, 0.0f);
    m->body->rpy += 8.0f;
    for (int i = 0; i < 8; i++) {
        MPart *t = m->tentacles[i] = mp_new(b, 48, 0);
        double d = (double)i * M_PI * 2.0 / 8.0;
        float f = (float)cos(d) * 5.0f;
        float f2 = (float)sin(d) * 5.0f;
        mp_add_box(t, -1, 0, -1, 2, 18, 2, 0.0f);
        t->rpx = f;
        t->rpz = f2;
        t->rpy = 15.0f;
        d = (double)i * M_PI * -2.0 / 8.0 + 1.5707963267948966;
        t->ry = (float)d;
    }
    b->render = squid_render;
    b->set_angles = squid_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelVillager */
void mdl_villager_construct(ModelVillager *m, const char *name, float f, float f2, int n, int n2) {
    Model *b = &m->base;
    model_init(b, name, 64, 32);
    m->head = mp_tex_size(mp_new(b, 0, 0), n, n2);
    mp_set_rp(m->head, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->head, 0, 0), -4, -10, -4, 8, 10, 8, f);
    m->nose = mp_tex_size(mp_new(b, 0, 0), n, n2);
    mp_set_rp(m->nose, 0, f2 - 2.0f, 0);
    mp_add_box(mp_tex_offset(m->nose, 24, 0), -1, -1, -6, 2, 4, 2, f);
    mp_add_child(m->head, m->nose);
    m->body = mp_tex_size(mp_new(b, 0, 0), n, n2);
    mp_set_rp(m->body, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->body, 16, 20), -4, 0, -3, 8, 12, 6, f);
    mp_add_box(mp_tex_offset(m->body, 0, 38), -4, 0, -3, 8, 18, 6, f + 0.5f);
    m->arms = mp_tex_size(mp_new(b, 0, 0), n, n2);
    mp_set_rp(m->arms, 0, 0 + f2 + 2.0f, 0);
    mp_add_box(mp_tex_offset(m->arms, 44, 22), -8, -2, -2, 4, 8, 4, f);
    mp_add_box(mp_tex_offset(m->arms, 44, 22), 4, -2, -2, 4, 8, 4, f);
    mp_add_box(mp_tex_offset(m->arms, 40, 38), -4, 2, -2, 8, 4, 4, f);
    m->right_leg = mp_tex_size(mp_new(b, 0, 22), n, n2);
    mp_set_rp(m->right_leg, -2, 12 + f2, 0);
    mp_add_box(m->right_leg, -2, 0, -2, 4, 12, 4, f);
    m->left_leg = mp_tex_size(mp_new(b, 0, 22), n, n2);
    m->left_leg->mirror = 1;
    mp_set_rp(m->left_leg, 2, 12 + f2, 0);
    mp_add_box(m->left_leg, -2, 0, -2, 4, 12, 4, f);
    b->render = mdl_villager_render;
    b->set_angles = mdl_villager_set_angles;
}

void mdl_villager_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelVillager *m = (ModelVillager *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->right_leg, f6);
    mp_render(m->left_leg, f6);
    mp_render(m->arms, f6);
}

void mdl_villager_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelVillager *m = (ModelVillager *)mm;
    (void)f3; (void)f6; (void)e;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->arms->rpy = 3.0f;
    m->arms->rpz = -1.0f;
    m->arms->rx = -0.75f;
    m->right_leg->rx = mh_cos(f * 0.6662f) * 1.4f * f2 * 0.5f;
    m->left_leg->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2 * 0.5f;
    m->right_leg->ry = 0.0f;
    m->left_leg->ry = 0.0f;
}

Model *mdl_villager_new(float f, float f2, int n, int n2) {
    ModelVillager *m = xcalloc(1, sizeof *m);
    mdl_villager_construct(m, "ModelVillager", f, f2, n, n2);
    return &m->base;
}

/* ------------------------------------------------------------------ ModelIronGolem */
static float triangle_wave(float f, float f2) {
    return (fabsf(fmodf(f, f2) - f2 * 0.5f) - f2 * 0.25f) / (f2 * 0.25f);
}

static void iron_golem_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelIronGolem *m = (ModelIronGolem *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->left_leg, f6);
    mp_render(m->right_leg, f6);
    mp_render(m->right_arm, f6);
    mp_render(m->left_arm, f6);
}

static void iron_golem_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelIronGolem *m = (ModelIronGolem *)mm;
    (void)f3; (void)f6; (void)e;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->left_leg->rx = -1.5f * triangle_wave(f, 13.0f) * f2;
    m->right_leg->rx = 1.5f * triangle_wave(f, 13.0f) * f2;
    m->left_leg->ry = 0.0f;
    m->right_leg->ry = 0.0f;
}

static void iron_golem_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelIronGolem *m = (ModelIronGolem *)mm;
    int n = e ? ent_int(e, "iron_golem.attack_timer", 0) : 0;
    if (n > 0) {
        m->right_arm->rx = -2.0f + 1.5f * triangle_wave((float)n - f3, 10.0f);
        m->left_arm->rx = -2.0f + 1.5f * triangle_wave((float)n - f3, 10.0f);
    } else {
        int n2 = e ? ent_int(e, "iron_golem.holding_rose", 0) : 0;
        if (n2 > 0) {
            m->right_arm->rx = -0.8f + 0.025f * triangle_wave((float)n2, 70.0f);
            m->left_arm->rx = 0.0f;
        } else {
            m->right_arm->rx = (-0.2f + 1.5f * triangle_wave(f, 13.0f)) * f2;
            m->left_arm->rx = (-0.2f - 1.5f * triangle_wave(f, 13.0f)) * f2;
        }
    }
}

Model *mdl_iron_golem_new(float f, float f2) {
    ModelIronGolem *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelIronGolem", 64, 32);
    m->head = mp_tex_size(mp_new(b, 0, 0), 128, 128);
    mp_set_rp(m->head, 0, 0 + f2, -2);
    mp_add_box(mp_tex_offset(m->head, 0, 0), -4, -12, -5.5f, 8, 10, 8, f);
    mp_add_box(mp_tex_offset(m->head, 24, 0), -1, -5, -7.5f, 2, 4, 2, f);
    m->body = mp_tex_size(mp_new(b, 0, 0), 128, 128);
    mp_set_rp(m->body, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->body, 0, 40), -9, -2, -6, 18, 12, 11, f);
    mp_add_box(mp_tex_offset(m->body, 0, 70), -4.5f, 10, -3, 9, 5, 6, f + 0.5f);
    m->right_arm = mp_tex_size(mp_new(b, 0, 0), 128, 128);
    mp_set_rp(m->right_arm, 0, -7, 0);
    mp_add_box(mp_tex_offset(m->right_arm, 60, 21), -13, -2.5f, -3, 4, 30, 6, f);
    m->left_arm = mp_tex_size(mp_new(b, 0, 0), 128, 128);
    mp_set_rp(m->left_arm, 0, -7, 0);
    mp_add_box(mp_tex_offset(m->left_arm, 60, 58), 9, -2.5f, -3, 4, 30, 6, f);
    m->left_leg = mp_tex_size(mp_new(b, 0, 22), 128, 128);
    mp_set_rp(m->left_leg, -4, 18 + f2, 0);
    mp_add_box(mp_tex_offset(m->left_leg, 37, 0), -3.5f, -3, -3, 6, 16, 5, f);
    m->right_leg = mp_tex_size(mp_new(b, 0, 22), 128, 128);
    m->right_leg->mirror = 1;
    mp_tex_offset(m->right_leg, 60, 0);
    mp_set_rp(m->right_leg, 5, 18 + f2, 0);
    mp_add_box(m->right_leg, -3.5f, -3, -3, 6, 16, 5, f);
    b->render = iron_golem_render;
    b->set_angles = iron_golem_set_angles;
    b->living_anims = iron_golem_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelSnowMan */
static void snowman_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelSnowMan *m = (ModelSnowMan *)mm;
    (void)f; (void)f2; (void)f3; (void)f6; (void)e;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->body->ry = f4 * DEG2RAD * 0.25f;
    float f7 = mh_sin(m->body->ry);
    float f8 = mh_cos(m->body->ry);
    m->right_hand->rz = 1.0f;
    m->left_hand->rz = -1.0f;
    m->right_hand->ry = 0.0f + m->body->ry;
    m->left_hand->ry = PI_F + m->body->ry;
    m->right_hand->rpx = f8 * 5.0f;
    m->right_hand->rpz = -f7 * 5.0f;
    m->left_hand->rpx = -f8 * 5.0f;
    m->left_hand->rpz = f7 * 5.0f;
}

static void snowman_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSnowMan *m = (ModelSnowMan *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->body, f6);
    mp_render(m->bottom_body, f6);
    mp_render(m->head, f6);
    mp_render(m->right_hand, f6);
    mp_render(m->left_hand, f6);
}

Model *mdl_snowman_new(void) {
    ModelSnowMan *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelSnowMan", 64, 32);
    m->head = mp_tex_size(mp_new(b, 0, 0), 64, 64);
    mp_add_box(m->head, -4, -8, -4, 8, 8, 8, -0.5f);
    mp_set_rp(m->head, 0, 4, 0);
    m->right_hand = mp_tex_size(mp_new(b, 32, 0), 64, 64);
    mp_add_box(m->right_hand, -1, 0, -1, 12, 2, 2, -0.5f);
    mp_set_rp(m->right_hand, 0, 6, 0);
    m->left_hand = mp_tex_size(mp_new(b, 32, 0), 64, 64);
    mp_add_box(m->left_hand, -1, 0, -1, 12, 2, 2, -0.5f);
    mp_set_rp(m->left_hand, 0, 6, 0);
    m->body = mp_tex_size(mp_new(b, 0, 16), 64, 64);
    mp_add_box(m->body, -5, -10, -5, 10, 10, 10, -0.5f);
    mp_set_rp(m->body, 0, 13, 0);
    m->bottom_body = mp_tex_size(mp_new(b, 0, 36), 64, 64);
    mp_add_box(m->bottom_body, -6, -12, -6, 12, 12, 12, -0.5f);
    mp_set_rp(m->bottom_body, 0, 24, 0);
    b->render = snowman_render;
    b->set_angles = snowman_set_angles;
    return b;
}

/* ------------------------------------------------------------------ registry */
static Model *mk_quadruped(void) { return mdl_quadruped_new(12, 0.0f); }
static Model *mk_pig(void) { return mdl_pig_new(0.0f); }
static Model *mk_llama(void) { return mdl_llama_new(0.0f); }
static Model *mk_villager(void) { return mdl_villager_new(0.0f, 0.0f, 64, 64); }
static Model *mk_iron_golem(void) { return mdl_iron_golem_new(0.0f, -7.0f); }

/* {key, factory, ModelRenderers in boxList, ModelBox count, ModelBase.textureWidth, textureHeight} */
static const ModelInfo PASSIVE_MODELS[] = {
    {"ModelQuadruped", mk_quadruped, 6, 6, 64, 32},
    {"ModelPig", mk_pig, 6, 7, 64, 32},
    {"ModelCow", mdl_cow_new, 8, 11, 64, 32},
    {"ModelSheep1", mdl_sheep1_new, 12, 12, 64, 32},
    {"ModelSheep2", mdl_sheep2_new, 8, 8, 64, 32},
    {"ModelChicken", mdl_chicken_new, 8, 8, 64, 32},
    {"ModelWolf", mdl_wolf_new, 8, 11, 64, 32},
    {"ModelOcelot", mdl_ocelot_new, 8, 11, 64, 32},
    {"ModelRabbit", mdl_rabbit_new, 12, 12, 64, 32},
    {"ModelHorse", mdl_horse_new, 39, 39, 128, 128},
    {"ModelLlama", mk_llama, 14, 17, 128, 64},
    {"ModelParrot", mdl_parrot_new, 11, 11, 32, 32},
    {"ModelBat", mdl_bat_new, 8, 9, 64, 64},
    {"ModelSquid", mdl_squid_new, 9, 9, 64, 32},
    {"ModelPolarBear", mdl_polar_bear_new, 12, 16, 128, 64},
    {"ModelVillager", mk_villager, 6, 9, 64, 32},
    {"ModelIronGolem", mk_iron_golem, 6, 8, 64, 32},
    {"ModelSnowMan", mdl_snowman_new, 5, 5, 64, 32},
};

void model_entity_register_passive(void) {
    model_register_table(PASSIVE_MODELS, (int)(sizeof PASSIVE_MODELS / sizeof PASSIVE_MODELS[0]));
}
