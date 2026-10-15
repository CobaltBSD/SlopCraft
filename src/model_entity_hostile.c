/* model_entity_hostile.c - hostile mob models: ModelCreeper, ModelSpider, ModelEnderman, ModelSlime, ModelMagmaCube,
 * ModelGhast, ModelBlaze, ModelWitch (+ local ModelVillager base), ModelZombieVillager, ModelGuardian, ModelSilverfish,
 * ModelEnderMite, ModelVex, ModelIllager, ModelWither, ModelDragon. Ported 1:1 from the 1.12.2 constructors. */
#include "model_entity_hostile.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#define PI_F ((float)M_PI)
#define DEG2RAD (PI_F / 180.0f)

/* ------------------------------------------------------------------ ModelCreeper */
static void creeper_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelCreeper *m = (ModelCreeper *)mm;
    (void)f3; (void)f6; (void)e;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->leg1->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
    m->leg2->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    m->leg3->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2;
    m->leg4->rx = mh_cos(f * 0.6662f) * 1.4f * f2;
}

static void creeper_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelCreeper *m = (ModelCreeper *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->leg1, f6);
    mp_render(m->leg2, f6);
    mp_render(m->leg3, f6);
    mp_render(m->leg4, f6);
}

Model *mdl_creeper_new(float f) {
    ModelCreeper *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelCreeper", 64, 32);
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -4, -8, -4, 8, 8, 8, f);
    mp_set_rp(m->head, 0, 6, 0);
    m->creeper_armor = mp_new(b, 32, 0);
    mp_add_box(m->creeper_armor, -4, -8, -4, 8, 8, 8, f + 0.5f);
    mp_set_rp(m->creeper_armor, 0, 6, 0);
    m->body = mp_new(b, 16, 16);
    mp_add_box(m->body, -4, 0, -2, 8, 12, 4, f);
    mp_set_rp(m->body, 0, 6, 0);
    m->leg1 = mp_new(b, 0, 16);
    mp_add_box(m->leg1, -2, 0, -2, 4, 6, 4, f);
    mp_set_rp(m->leg1, -2, 18, 4);
    m->leg2 = mp_new(b, 0, 16);
    mp_add_box(m->leg2, -2, 0, -2, 4, 6, 4, f);
    mp_set_rp(m->leg2, 2, 18, 4);
    m->leg3 = mp_new(b, 0, 16);
    mp_add_box(m->leg3, -2, 0, -2, 4, 6, 4, f);
    mp_set_rp(m->leg3, -2, 18, -4);
    m->leg4 = mp_new(b, 0, 16);
    mp_add_box(m->leg4, -2, 0, -2, 4, 6, 4, f);
    mp_set_rp(m->leg4, 2, 18, -4);
    b->render = creeper_render;
    b->set_angles = creeper_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelSpider */
static void spider_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelSpider *m = (ModelSpider *)mm;
    MPart **l = m->legs;
    (void)f3; (void)f6; (void)e;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    l[0]->rz = -0.7853982f;
    l[1]->rz = 0.7853982f;
    l[2]->rz = -0.58119464f;
    l[3]->rz = 0.58119464f;
    l[4]->rz = -0.58119464f;
    l[5]->rz = 0.58119464f;
    l[6]->rz = -0.7853982f;
    l[7]->rz = 0.7853982f;
    l[0]->ry = 0.7853982f;
    l[1]->ry = -0.7853982f;
    l[2]->ry = 0.3926991f;
    l[3]->ry = -0.3926991f;
    l[4]->ry = -0.3926991f;
    l[5]->ry = 0.3926991f;
    l[6]->ry = -0.7853982f;
    l[7]->ry = 0.7853982f;
    float f10 = -(mh_cos(f * 0.6662f * 2.0f + 0.0f) * 0.4f) * f2;
    float f11 = -(mh_cos(f * 0.6662f * 2.0f + PI_F) * 0.4f) * f2;
    float f12 = -(mh_cos(f * 0.6662f * 2.0f + 1.5707964f) * 0.4f) * f2;
    float f13 = -(mh_cos(f * 0.6662f * 2.0f + 4.712389f) * 0.4f) * f2;
    float f14 = fabsf(mh_sin(f * 0.6662f + 0.0f) * 0.4f) * f2;
    float f15 = fabsf(mh_sin(f * 0.6662f + PI_F) * 0.4f) * f2;
    float f16 = fabsf(mh_sin(f * 0.6662f + 1.5707964f) * 0.4f) * f2;
    float f17 = fabsf(mh_sin(f * 0.6662f + 4.712389f) * 0.4f) * f2;
    l[0]->ry += f10; l[1]->ry += -f10;
    l[2]->ry += f11; l[3]->ry += -f11;
    l[4]->ry += f12; l[5]->ry += -f12;
    l[6]->ry += f13; l[7]->ry += -f13;
    l[0]->rz += f14; l[1]->rz += -f14;
    l[2]->rz += f15; l[3]->rz += -f15;
    l[4]->rz += f16; l[5]->rz += -f16;
    l[6]->rz += f17; l[7]->rz += -f17;
}

static void spider_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSpider *m = (ModelSpider *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->neck, f6);
    mp_render(m->body, f6);
    for (int i = 0; i < 8; i++) mp_render(m->legs[i], f6);
}

Model *mdl_spider_new(void) {
    ModelSpider *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelSpider", 64, 32);
    m->head = mp_new(b, 32, 4);
    mp_add_box(m->head, -4, -4, -8, 8, 8, 8, 0.0f);
    mp_set_rp(m->head, 0, 15, -3);
    m->neck = mp_new(b, 0, 0);
    mp_add_box(m->neck, -3, -3, -3, 6, 6, 6, 0.0f);
    mp_set_rp(m->neck, 0, 15, 0);
    m->body = mp_new(b, 0, 12);
    mp_add_box(m->body, -5, -4, -6, 10, 8, 12, 0.0f);
    mp_set_rp(m->body, 0, 15, 9);
    static const float LEG_Z[4] = {2.0f, 1.0f, 0.0f, -1.0f};
    for (int i = 0; i < 8; i++) {
        MPart *p = m->legs[i] = mp_new(b, 18, 0);
        int right = i % 2;   /* spiderLeg2/4/6/8 sit on +x */
        mp_add_box(p, right ? -1.0f : -15.0f, -1, -1, 16, 2, 2, 0.0f);
        mp_set_rp(p, right ? 4.0f : -4.0f, 15, LEG_Z[i / 2]);
    }
    b->render = spider_render;
    b->set_angles = spider_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelEnderman */
static void enderman_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelEnderman *me = (ModelEnderman *)mm;
    ModelBiped *m = &me->b;
    mdl_biped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    m->head->show = 1;
    m->body->rx = 0.0f;
    m->body->rpy = -14.0f;
    m->body->rpz = -0.0f;
    m->right_leg->rx -= 0.0f;
    m->left_leg->rx -= 0.0f;
    m->right_arm->rx = (float)((double)m->right_arm->rx * 0.5);
    m->left_arm->rx = (float)((double)m->left_arm->rx * 0.5);
    m->right_leg->rx = (float)((double)m->right_leg->rx * 0.5);
    m->left_leg->rx = (float)((double)m->left_leg->rx * 0.5);
    if (m->right_arm->rx > 0.4f) m->right_arm->rx = 0.4f;
    if (m->left_arm->rx > 0.4f) m->left_arm->rx = 0.4f;
    if (m->right_arm->rx < -0.4f) m->right_arm->rx = -0.4f;
    if (m->left_arm->rx < -0.4f) m->left_arm->rx = -0.4f;
    if (m->right_leg->rx > 0.4f) m->right_leg->rx = 0.4f;
    if (m->left_leg->rx > 0.4f) m->left_leg->rx = 0.4f;
    if (m->right_leg->rx < -0.4f) m->right_leg->rx = -0.4f;
    if (m->left_leg->rx < -0.4f) m->left_leg->rx = -0.4f;
    if (me->is_carrying) {
        m->right_arm->rx = -0.5f;
        m->left_arm->rx = -0.5f;
        m->right_arm->rz = 0.05f;
        m->left_arm->rz = -0.05f;
    }
    m->right_arm->rpz = 0.0f;
    m->left_arm->rpz = 0.0f;
    m->right_leg->rpz = 0.0f;
    m->left_leg->rpz = 0.0f;
    m->right_leg->rpy = -5.0f;
    m->left_leg->rpy = -5.0f;
    m->head->rpz = -0.0f;
    m->head->rpy = -13.0f;
    m->headwear->rpx = m->head->rpx;
    m->headwear->rpy = m->head->rpy;
    m->headwear->rpz = m->head->rpz;
    m->headwear->rx = m->head->rx;
    m->headwear->ry = m->head->ry;
    m->headwear->rz = m->head->rz;
    if (me->is_attacking) m->head->rpy -= 5.0f;
}

Model *mdl_enderman_new(float f) {
    ModelEnderman *me = xcalloc(1, sizeof *me);
    ModelBiped *m = &me->b;
    mdl_biped_construct(m, "ModelEnderman", 0.0f, -14.0f, 64, 32);
    Model *b = &m->base;
    m->headwear = mp_new(b, 0, 16);
    mp_add_box(m->headwear, -4, -8, -4, 8, 8, 8, f - 0.5f);
    mp_set_rp(m->headwear, 0, -14, 0);
    m->body = mp_new(b, 32, 16);
    mp_add_box(m->body, -4, 0, -2, 8, 12, 4, f);
    mp_set_rp(m->body, 0, -14, 0);
    m->right_arm = mp_new(b, 56, 0);
    mp_add_box(m->right_arm, -1, -2, -1, 2, 30, 2, f);
    mp_set_rp(m->right_arm, -3, -12, 0);
    m->left_arm = mp_new(b, 56, 0);
    m->left_arm->mirror = 1;
    mp_add_box(m->left_arm, -1, -2, -1, 2, 30, 2, f);
    mp_set_rp(m->left_arm, 5, -12, 0);
    m->right_leg = mp_new(b, 56, 0);
    mp_add_box(m->right_leg, -1, 0, -1, 2, 30, 2, f);
    mp_set_rp(m->right_leg, -2, -2, 0);
    m->left_leg = mp_new(b, 56, 0);
    m->left_leg->mirror = 1;
    mp_add_box(m->left_leg, -1, 0, -1, 2, 30, 2, f);
    mp_set_rp(m->left_leg, 2, -2, 0);
    b->set_angles = enderman_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelSlime */
static void slime_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSlime *m = (ModelSlime *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    glTranslatef(0.0f, 0.001f, 0.0f);
    mp_render(m->bodies, f6);
    if (m->right_eye) {
        mp_render(m->right_eye, f6);
        mp_render(m->left_eye, f6);
        mp_render(m->mouth, f6);
    }
}

Model *mdl_slime_new(int n) {
    ModelSlime *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, n > 0 ? "ModelSlime" : "ModelSlimeGel", 64, 32);
    if (n > 0) {
        m->bodies = mp_new(b, 0, n);
        mp_add_box(m->bodies, -3, 17, -3, 6, 6, 6, 0.0f);
        m->right_eye = mp_new(b, 32, 0);
        mp_add_box(m->right_eye, -3.25f, 18, -3.5f, 2, 2, 2, 0.0f);
        m->left_eye = mp_new(b, 32, 4);
        mp_add_box(m->left_eye, 1.25f, 18, -3.5f, 2, 2, 2, 0.0f);
        m->mouth = mp_new(b, 32, 8);
        mp_add_box(m->mouth, 0, 21, -3.5f, 1, 1, 1, 0.0f);
    } else {
        m->bodies = mp_new(b, 0, n);
        mp_add_box(m->bodies, -4, 16, -4, 8, 8, 8, 0.0f);
    }
    b->render = slime_render;
    return b;
}

/* ------------------------------------------------------------------ ModelMagmaCube */
static void magma_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelMagmaCube *m = (ModelMagmaCube *)mm;
    (void)f; (void)f2;
    float prev = ent_float(e, "slime.prev_squish", 0.0f), cur = ent_float(e, "slime.squish", 0.0f);
    float f4 = prev + (cur - prev) * f3;
    if (f4 < 0.0f) f4 = 0.0f;
    for (int i = 0; i < 8; i++) m->segments[i]->rpy = (float)(-(4 - i)) * f4 * 1.7f;
}

static void magma_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelMagmaCube *m = (ModelMagmaCube *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->core, f6);
    for (int i = 0; i < 8; i++) mp_render(m->segments[i], f6);
}

Model *mdl_magma_cube_new(void) {
    ModelMagmaCube *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelMagmaCube", 64, 32);
    for (int i = 0; i < 8; i++) {
        int u = 0, v = i;
        if (i == 2) { u = 24; v = 10; }
        else if (i == 3) { u = 24; v = 19; }
        m->segments[i] = mp_new(b, u, v);
        mp_add_box(m->segments[i], -4, (float)(16 + i), -4, 8, 1, 8, 0.0f);
    }
    m->core = mp_new(b, 0, 16);
    mp_add_box(m->core, -2, 18, -2, 4, 4, 4, 0.0f);
    b->render = magma_render;
    b->living_anims = magma_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelGhast */
static void ghast_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelGhast *m = (ModelGhast *)mm;
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)e;
    for (int i = 0; i < 9; i++) m->tentacles[i]->rx = 0.2f * mh_sin(f3 * 0.3f + (float)i) + 0.4f;
}

static void ghast_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelGhast *m = (ModelGhast *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    glPushMatrix();
    glTranslatef(0.0f, 0.6f, 0.0f);
    mp_render(m->body, f6);
    for (int i = 0; i < 9; i++) mp_render(m->tentacles[i], f6);
    glPopMatrix();
}

Model *mdl_ghast_new(void) {
    ModelGhast *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelGhast", 64, 32);
    m->body = mp_new(b, 0, 0);
    mp_add_box(m->body, -8, -8, -8, 16, 16, 16, 0.0f);
    m->body->rpy += 8.0f;
    JRandom rnd;
    jr_seed(&rnd, 1660);
    for (int i = 0; i < 9; i++) {
        m->tentacles[i] = mp_new(b, 0, 0);
        float fx = (((float)(i % 3) - (float)(i / 3 % 2) * 0.5f + 0.25f) / 2.0f * 2.0f - 1.0f) * 5.0f;
        float fz = ((float)(i / 3) / 2.0f * 2.0f - 1.0f) * 5.0f;
        int len = jr_next_int_n(&rnd, 7) + 8;
        mp_add_box(m->tentacles[i], -1, 0, -1, 2, len, 2, 0.0f);
        m->tentacles[i]->rpx = fx;
        m->tentacles[i]->rpz = fz;
        m->tentacles[i]->rpy = 15.0f;
    }
    b->render = ghast_render;
    b->set_angles = ghast_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelBlaze */
static void blaze_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBlaze *m = (ModelBlaze *)mm;
    (void)f; (void)f2; (void)f6; (void)e;
    int n;
    float f7 = f3 * PI_F * -0.1f;
    for (n = 0; n < 4; n++) {
        m->sticks[n]->rpy = -2.0f + mh_cos(((float)(n * 2) + f3) * 0.25f);
        m->sticks[n]->rpx = mh_cos(f7) * 9.0f;
        m->sticks[n]->rpz = mh_sin(f7) * 9.0f;
        f7 += 1.5707964f;
    }
    f7 = 0.7853982f + f3 * PI_F * 0.03f;
    for (n = 4; n < 8; n++) {
        m->sticks[n]->rpy = 2.0f + mh_cos(((float)(n * 2) + f3) * 0.25f);
        m->sticks[n]->rpx = mh_cos(f7) * 7.0f;
        m->sticks[n]->rpz = mh_sin(f7) * 7.0f;
        f7 += 1.5707964f;
    }
    f7 = 0.47123894f + f3 * PI_F * -0.05f;
    for (n = 8; n < 12; n++) {
        m->sticks[n]->rpy = 11.0f + mh_cos(((float)n * 1.5f + f3) * 0.5f);
        m->sticks[n]->rpx = mh_cos(f7) * 5.0f;
        m->sticks[n]->rpz = mh_sin(f7) * 5.0f;
        f7 += 1.5707964f;
    }
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
}

static void blaze_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBlaze *m = (ModelBlaze *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    for (int i = 0; i < 12; i++) mp_render(m->sticks[i], f6);
}

Model *mdl_blaze_new(void) {
    ModelBlaze *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelBlaze", 64, 32);
    for (int i = 0; i < 12; i++) {
        m->sticks[i] = mp_new(b, 0, 16);
        mp_add_box(m->sticks[i], 0, 0, 0, 2, 8, 2, 0.0f);
    }
    m->head = mp_new(b, 0, 0);
    mp_add_box(m->head, -4, -4, -4, 8, 8, 8, 0.0f);
    b->render = blaze_render;
    b->set_angles = blaze_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelVillager (base for ModelWitch) */
static MPart *sized(Model *b, int u, int v, int tw, int th) { return mp_tex_size(mp_new(b, u, v), tw, th); }

static void villager_construct(ModelVillagerBase *m, const char *name, float f, float f2, int n, int n2) {
    Model *b = &m->base;
    model_init(b, name, 64, 32);
    m->head = sized(b, 0, 0, n, n2);
    mp_set_rp(m->head, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->head, 0, 0), -4, -10, -4, 8, 10, 8, f);
    m->nose = sized(b, 0, 0, n, n2);
    mp_set_rp(m->nose, 0, f2 - 2.0f, 0);
    mp_add_box(mp_tex_offset(m->nose, 24, 0), -1, -1, -6, 2, 4, 2, f);
    mp_add_child(m->head, m->nose);
    m->body = sized(b, 0, 0, n, n2);
    mp_set_rp(m->body, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->body, 16, 20), -4, 0, -3, 8, 12, 6, f);
    mp_add_box(mp_tex_offset(m->body, 0, 38), -4, 0, -3, 8, 18, 6, f + 0.5f);
    m->arms = sized(b, 0, 0, n, n2);
    mp_set_rp(m->arms, 0, 0 + f2 + 2.0f, 0);
    mp_add_box(mp_tex_offset(m->arms, 44, 22), -8, -2, -2, 4, 8, 4, f);
    mp_add_box(mp_tex_offset(m->arms, 44, 22), 4, -2, -2, 4, 8, 4, f);
    mp_add_box(mp_tex_offset(m->arms, 40, 38), -4, 2, -2, 8, 4, 4, f);
    m->right_leg = sized(b, 0, 22, n, n2);
    mp_set_rp(m->right_leg, -2, 12 + f2, 0);
    mp_add_box(m->right_leg, -2, 0, -2, 4, 12, 4, f);
    m->left_leg = sized(b, 0, 22, n, n2);
    m->left_leg->mirror = 1;
    mp_set_rp(m->left_leg, 2, 12 + f2, 0);
    mp_add_box(m->left_leg, -2, 0, -2, 4, 12, 4, f);
}

static void villager_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelVillagerBase *m = (ModelVillagerBase *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->right_leg, f6);
    mp_render(m->left_leg, f6);
    mp_render(m->arms, f6);
}

static void villager_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelVillagerBase *m = (ModelVillagerBase *)mm;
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

/* ------------------------------------------------------------------ ModelWitch */
static void witch_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelWitch *m = (ModelWitch *)mm;
    MPart *nose = m->v.nose;
    villager_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    nose->ox = 0.0f;
    nose->oy = 0.0f;
    nose->oz = 0.0f;
    int id = e ? e->id : 0, ticks = e ? e->ticksExisted : 0;
    float f7 = 0.01f * (float)(id % 10);
    nose->rx = mh_sin((float)ticks * f7) * 4.5f * DEG2RAD;
    nose->ry = 0.0f;
    nose->rz = mh_cos((float)ticks * f7) * 2.5f * DEG2RAD;
    if (m->holding_item) {
        nose->rx = -0.9f;
        nose->oz = -0.09375f;
        nose->oy = 0.1875f;
    }
}

Model *mdl_witch_new(float f) {
    ModelWitch *m = xcalloc(1, sizeof *m);
    villager_construct(&m->v, "ModelWitch", f, 0.0f, 64, 128);
    Model *b = &m->v.base;
    m->mole = sized(b, 0, 0, 64, 128);
    mp_set_rp(m->mole, 0, -2, 0);
    mp_add_box(mp_tex_offset(m->mole, 0, 0), 0, 3, -6.75f, 1, 1, 1, -0.25f);
    mp_add_child(m->v.nose, m->mole);
    m->witch_hat = sized(b, 0, 0, 64, 128);
    mp_set_rp(m->witch_hat, -5.0f, -10.03125f, -5.0f);
    mp_add_box(mp_tex_offset(m->witch_hat, 0, 64), 0, 0, 0, 10, 2, 10, 0.0f);
    mp_add_child(m->v.head, m->witch_hat);
    MPart *h1 = sized(b, 0, 0, 64, 128);
    mp_set_rp(h1, 1.75f, -4.0f, 2.0f);
    mp_add_box(mp_tex_offset(h1, 0, 76), 0, 0, 0, 7, 4, 7, 0.0f);
    h1->rx = -0.05235988f;
    h1->rz = 0.02617994f;
    mp_add_child(m->witch_hat, h1);
    MPart *h2 = sized(b, 0, 0, 64, 128);
    mp_set_rp(h2, 1.75f, -4.0f, 2.0f);
    mp_add_box(mp_tex_offset(h2, 0, 87), 0, 0, 0, 4, 4, 4, 0.0f);
    h2->rx = -0.10471976f;
    h2->rz = 0.05235988f;
    mp_add_child(h1, h2);
    MPart *h3 = sized(b, 0, 0, 64, 128);
    mp_set_rp(h3, 1.75f, -2.0f, 2.0f);
    mp_add_box(mp_tex_offset(h3, 0, 95), 0, 0, 0, 1, 2, 1, 0.25f);
    h3->rx = -0.20943952f;
    h3->rz = 0.10471976f;
    mp_add_child(h2, h3);
    b->render = villager_render;
    b->set_angles = witch_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelZombieVillager */
Model *mdl_zombie_villager_new(float f, float f2, int bl) {
    ModelBiped *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(m, "ModelZombieVillager", f, 0.0f, 64, bl ? 32 : 64);
    Model *b = &m->base;
    if (bl) {
        m->head = mp_new(b, 0, 0);
        mp_add_box(m->head, -4, -10, -4, 8, 8, 8, f);
        mp_set_rp(m->head, 0, 0 + f2, 0);
        m->body = mp_new(b, 16, 16);
        mp_set_rp(m->body, 0, 0 + f2, 0);
        mp_add_box(m->body, -4, 0, -2, 8, 12, 4, f + 0.1f);
        m->right_leg = mp_new(b, 0, 16);
        mp_set_rp(m->right_leg, -2, 12 + f2, 0);
        mp_add_box(m->right_leg, -2, 0, -2, 4, 12, 4, f + 0.1f);
        m->left_leg = mp_new(b, 0, 16);
        m->left_leg->mirror = 1;
        mp_set_rp(m->left_leg, 2, 12 + f2, 0);
        mp_add_box(m->left_leg, -2, 0, -2, 4, 12, 4, f + 0.1f);
    } else {
        m->head = mp_new(b, 0, 0);
        mp_set_rp(m->head, 0, f2, 0);
        mp_add_box(mp_tex_offset(m->head, 0, 0), -4, -10, -4, 8, 10, 8, f);
        mp_add_box(mp_tex_offset(m->head, 24, 0), -1, -3, -6, 2, 4, 2, f);
        m->body = mp_new(b, 16, 20);
        mp_set_rp(m->body, 0, 0 + f2, 0);
        mp_add_box(m->body, -4, 0, -3, 8, 12, 6, f);
        mp_add_box(mp_tex_offset(m->body, 0, 38), -4, 0, -3, 8, 18, 6, f + 0.05f);
        m->right_arm = mp_new(b, 44, 38);
        mp_add_box(m->right_arm, -3, -2, -2, 4, 12, 4, f);
        mp_set_rp(m->right_arm, -5, 2 + f2, 0);
        m->left_arm = mp_new(b, 44, 38);
        m->left_arm->mirror = 1;
        mp_add_box(m->left_arm, -1, -2, -2, 4, 12, 4, f);
        mp_set_rp(m->left_arm, 5, 2 + f2, 0);
        m->right_leg = mp_new(b, 0, 22);
        mp_set_rp(m->right_leg, -2, 12 + f2, 0);
        mp_add_box(m->right_leg, -2, 0, -2, 4, 12, 4, f);
        m->left_leg = mp_new(b, 0, 22);
        m->left_leg->mirror = 1;
        mp_set_rp(m->left_leg, 2, 12 + f2, 0);
        mp_add_box(m->left_leg, -2, 0, -2, 4, 12, 4, f);
    }
    /* ModelZombieVillager.setRotationAngles is identical to ModelZombie's (EntityZombie.isArmsRaised) */
    b->set_angles = mdl_zombie_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelGuardian */
static const float G_RX[12] = {1.75f, 0.25f, 0.0f, 0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 1.25f, 0.75f, 0.0f, 0.0f};
static const float G_RY[12] = {0.0f, 0.0f, 0.0f, 0.0f, 0.25f, 1.75f, 1.25f, 0.75f, 0.0f, 0.0f, 0.0f, 0.0f};
static const float G_RZ[12] = {0.0f, 0.0f, 0.25f, 1.75f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.75f, 1.25f};
static const float G_PX[12] = {0.0f, 0.0f, 8.0f, -8.0f, -8.0f, 8.0f, 8.0f, -8.0f, 0.0f, 0.0f, 8.0f, -8.0f};
static const float G_PY[12] = {-8.0f, -8.0f, -8.0f, -8.0f, 0.0f, 0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 8.0f, 8.0f};
static const float G_PZ[12] = {8.0f, -8.0f, 0.0f, 0.0f, -8.0f, -8.0f, 8.0f, 8.0f, 8.0f, -8.0f, 0.0f, 0.0f};

int g_model_guardian_ghost;

static float guardian_eye_height(const Entity *e) {
    const char *t = ent_type(e);
    if (!strcmp(t, "minecraft:guardian") || !strcmp(t, "minecraft:elder_guardian")) return e->height * 0.5f;
    return e->eyeHeight > 0.0f ? e->eyeHeight : e->height * 0.85f;
}

static void guardian_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelGuardian *m = (ModelGuardian *)mm;
    (void)f; (void)f2; (void)f6;
    float f7 = f3 - (float)(e ? e->ticksExisted : 0);
    m->body->ry = f4 * DEG2RAD;
    m->body->rx = f5 * DEG2RAD;
    float sp = 0.0f, spp = 0.0f, tl = 0.0f, tlp = 0.0f;
    if (e) {
        sp = ent_float(e, "guardian.spikes", 0.0f);
        spp = ent_float(e, "guardian.prev_spikes", sp);
        tl = ent_float(e, "guardian.tail", 0.0f);
        tlp = ent_float(e, "guardian.prev_tail", tl);
    }
    if (g_model_guardian_ghost) sp = spp = 1.0f;   /* EntityElderGuardian.setGhost: clientSideSpikesAnimation(O) = 1 */
    float f8 = (1.0f - (spp + (sp - spp) * f7)) * 0.55f;
    for (int i = 0; i < 12; i++) {
        MPart *s = m->spines[i];
        s->rx = PI_F * G_RX[i];
        s->ry = PI_F * G_RY[i];
        s->rz = PI_F * G_RZ[i];
        float k = 1.0f + mh_cos(f3 * 1.5f + (float)i) * 0.01f - f8;
        s->rpx = G_PX[i] * k;
        s->rpy = 16.0f + G_PY[i] * k;
        s->rpz = G_PZ[i] * k;
    }
    m->eye->rpz = -8.25f;
    Entity *t = m->look_target;
    if (t && e) {
        double tx = t->prevPosX, ty = t->prevPosY + guardian_eye_height(t), tz = t->prevPosZ;
        double ex = e->prevPosX, ey = e->prevPosY + guardian_eye_height(e), ez = e->prevPosZ;
        m->eye->rpy = ty - ey > 0.0 ? 0.0f : 1.0f;
        /* getLook(0): prevRotationPitch / prevRotationYawHead */
        float yaw = e->prevRotationYawHead, pitch = e->prevRotationPitch;
        float c1 = mh_cos(-yaw * 0.017453292f - PI_F), s1 = mh_sin(-yaw * 0.017453292f - PI_F);
        float c2 = -mh_cos(-pitch * 0.017453292f);
        double lx = s1 * c2, lz = c1 * c2;
        double dx = ex - tx, dz = ez - tz;
        double len = sqrt(dx * dx + dz * dz);
        if (len < 1.0E-4) { dx = 0; dz = 0; } else { dx /= len; dz /= len; }
        double cy = cos(1.5707964f), sy = sin(1.5707964f);
        double rx = dx * cy + dz * sy, rz = dz * cy - dx * sy;   /* Vec3d.rotateYaw */
        double d2 = lx * rx + lz * rz;
        m->eye->rpx = (float)sqrt(fabs(d2)) * 2.0f * (float)(d2 > 0 ? 1 : d2 < 0 ? -1 : 0);
    }
    m->eye->show = 1;
    float f9 = tlp + (tl - tlp) * f7;
    m->tail[0]->ry = mh_sin(f9) * PI_F * 0.05f;
    m->tail[1]->ry = mh_sin(f9) * PI_F * 0.1f;
    m->tail[1]->rpx = -1.5f;
    m->tail[1]->rpy = 0.5f;
    m->tail[1]->rpz = 14.0f;
    m->tail[2]->ry = mh_sin(f9) * PI_F * 0.15f;
    m->tail[2]->rpx = 0.5f;
    m->tail[2]->rpy = 0.5f;
    m->tail[2]->rpz = 6.0f;
}

static void guardian_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelGuardian *m = (ModelGuardian *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->body, f6);
}

Model *mdl_guardian_new(void) {
    ModelGuardian *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelGuardian", 64, 64);
    m->body = mp_new(b, 0, 0);
    mp_add_box(mp_tex_offset(m->body, 0, 0), -6, 10, -8, 12, 12, 16, 0.0f);
    mp_add_box(mp_tex_offset(m->body, 0, 28), -8, 10, -6, 2, 12, 12, 0.0f);
    mp_add_box_m(mp_tex_offset(m->body, 0, 28), 6, 10, -6, 2, 12, 12, 0.0f, 1);
    mp_add_box(mp_tex_offset(m->body, 16, 40), -6, 8, -6, 12, 2, 12, 0.0f);
    mp_add_box(mp_tex_offset(m->body, 16, 40), -6, 22, -6, 12, 2, 12, 0.0f);
    for (int i = 0; i < 12; i++) {
        m->spines[i] = mp_new(b, 0, 0);
        mp_add_box(m->spines[i], -1, -4.5f, -1, 2, 9, 2, 0.0f);
        mp_add_child(m->body, m->spines[i]);
    }
    m->eye = mp_new(b, 8, 0);
    mp_add_box(m->eye, -1, 15, 0, 2, 2, 1, 0.0f);
    mp_add_child(m->body, m->eye);
    m->tail[0] = mp_new(b, 40, 0);
    mp_add_box(m->tail[0], -2, 14, 7, 4, 4, 8, 0.0f);
    m->tail[1] = mp_new(b, 0, 54);
    mp_add_box(m->tail[1], 0, 14, 0, 3, 3, 7, 0.0f);
    m->tail[2] = mp_new(b, 0, 0);
    mp_add_box(mp_tex_offset(m->tail[2], 41, 32), 0, 14, 0, 2, 2, 6, 0.0f);
    mp_add_box(mp_tex_offset(m->tail[2], 25, 19), 1, 10.5f, 3, 1, 9, 9, 0.0f);
    mp_add_child(m->body, m->tail[0]);
    mp_add_child(m->tail[0], m->tail[1]);
    mp_add_child(m->tail[1], m->tail[2]);
    b->render = guardian_render;
    b->set_angles = guardian_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelSilverfish */
static const int SF_LEN[7][3] = {{3, 2, 2}, {4, 3, 2}, {6, 4, 3}, {3, 3, 3}, {2, 2, 3}, {2, 1, 2}, {1, 1, 2}};
static const int SF_TEX[7][2] = {{0, 0}, {0, 4}, {0, 9}, {0, 16}, {0, 22}, {11, 0}, {13, 4}};

static void silverfish_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelSilverfish *m = (ModelSilverfish *)mm;
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)e;
    for (int i = 0; i < 7; i++) {
        m->parts[i]->ry = mh_cos(f3 * 0.9f + (float)i * 0.15f * PI_F) * PI_F * 0.05f * (float)(1 + abs(i - 2));
        m->parts[i]->rpx = mh_sin(f3 * 0.9f + (float)i * 0.15f * PI_F) * PI_F * 0.2f * (float)abs(i - 2);
    }
    m->wings[0]->ry = m->parts[2]->ry;
    m->wings[1]->ry = m->parts[4]->ry;
    m->wings[1]->rpx = m->parts[4]->rpx;
    m->wings[2]->ry = m->parts[1]->ry;
    m->wings[2]->rpx = m->parts[1]->rpx;
}

static void silverfish_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSilverfish *m = (ModelSilverfish *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    for (int i = 0; i < 7; i++) mp_render(m->parts[i], f6);
    for (int i = 0; i < 3; i++) mp_render(m->wings[i], f6);
}

Model *mdl_silverfish_new(void) {
    ModelSilverfish *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelSilverfish", 64, 32);
    float zp[7];
    float f = -3.5f;
    for (int i = 0; i < 7; i++) {
        m->parts[i] = mp_new(b, SF_TEX[i][0], SF_TEX[i][1]);
        mp_add_box(m->parts[i], (float)SF_LEN[i][0] * -0.5f, 0, (float)SF_LEN[i][2] * -0.5f, SF_LEN[i][0], SF_LEN[i][1], SF_LEN[i][2], 0.0f);
        mp_set_rp(m->parts[i], 0, (float)(24 - SF_LEN[i][1]), f);
        zp[i] = f;
        if (i >= 6) continue;
        f += (float)(SF_LEN[i][2] + SF_LEN[i + 1][2]) * 0.5f;
    }
    m->wings[0] = mp_new(b, 20, 0);
    mp_add_box(m->wings[0], -5, 0, (float)SF_LEN[2][2] * -0.5f, 10, 8, SF_LEN[2][2], 0.0f);
    mp_set_rp(m->wings[0], 0, 16, zp[2]);
    m->wings[1] = mp_new(b, 20, 11);
    mp_add_box(m->wings[1], -3, 0, (float)SF_LEN[4][2] * -0.5f, 6, 4, SF_LEN[4][2], 0.0f);
    mp_set_rp(m->wings[1], 0, 20, zp[4]);
    m->wings[2] = mp_new(b, 20, 18);
    mp_add_box(m->wings[2], -3, 0, (float)SF_LEN[4][2] * -0.5f, 6, 5, SF_LEN[1][2], 0.0f);
    mp_set_rp(m->wings[2], 0, 19, zp[1]);
    b->render = silverfish_render;
    b->set_angles = silverfish_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelEnderMite */
static const int EM_SIZE[4][3] = {{4, 3, 2}, {6, 4, 5}, {3, 3, 1}, {1, 2, 1}};
static const int EM_TEX[4][2] = {{0, 0}, {0, 5}, {0, 14}, {0, 18}};

static void endermite_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelEnderMite *m = (ModelEnderMite *)mm;
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)e;
    for (int i = 0; i < 4; i++) {
        m->parts[i]->ry = mh_cos(f3 * 0.9f + (float)i * 0.15f * PI_F) * PI_F * 0.01f * (float)(1 + abs(i - 2));
        m->parts[i]->rpx = mh_sin(f3 * 0.9f + (float)i * 0.15f * PI_F) * PI_F * 0.1f * (float)abs(i - 2);
    }
}

static void endermite_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelEnderMite *m = (ModelEnderMite *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    for (int i = 0; i < 4; i++) mp_render(m->parts[i], f6);
}

Model *mdl_endermite_new(void) {
    ModelEnderMite *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelEnderMite", 64, 32);
    float f = -3.5f;
    for (int i = 0; i < 4; i++) {
        m->parts[i] = mp_new(b, EM_TEX[i][0], EM_TEX[i][1]);
        mp_add_box(m->parts[i], (float)EM_SIZE[i][0] * -0.5f, 0, (float)EM_SIZE[i][2] * -0.5f, EM_SIZE[i][0], EM_SIZE[i][1], EM_SIZE[i][2], 0.0f);
        mp_set_rp(m->parts[i], 0, (float)(24 - EM_SIZE[i][1]), f);
        if (i >= 3) continue;
        f += (float)(EM_SIZE[i][2] + EM_SIZE[i + 1][2]) * 0.5f;
    }
    b->render = endermite_render;
    b->set_angles = endermite_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelVex */
static void vex_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelVex *m = (ModelVex *)mm;
    mdl_biped_render(mm, e, f, f2, f3, f4, f5, f6);
    mp_render(m->right_wing, f6);
    mp_render(m->left_wing, f6);
}

static void vex_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelVex *m = (ModelVex *)mm;
    mdl_biped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (e && ent_int(e, "vex.charging", 0)) {
        if (!ent_int(e, "left_handed", 0)) m->b.right_arm->rx = 3.7699115f;
        else m->b.left_arm->rx = 3.7699115f;
    }
    m->b.right_leg->rx += 0.62831855f;
    m->right_wing->rpz = 2.0f;
    m->left_wing->rpz = 2.0f;
    m->right_wing->rpy = 1.0f;
    m->left_wing->rpy = 1.0f;
    m->right_wing->ry = 0.47123894f + mh_cos(f3 * 0.8f) * PI_F * 0.05f;
    m->left_wing->ry = -m->right_wing->ry;
    m->left_wing->rz = -0.47123894f;
    m->left_wing->rx = 0.47123894f;
    m->right_wing->rx = 0.47123894f;
    m->right_wing->rz = 0.47123894f;
}

Model *mdl_vex_new(float f) {
    ModelVex *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(&m->b, "ModelVex", f, 0.0f, 64, 64);
    Model *b = &m->b.base;
    m->b.left_leg->show = 0;
    m->b.headwear->show = 0;
    m->b.right_leg = mp_new(b, 32, 0);
    mp_add_box(m->b.right_leg, -1, -1, -2, 6, 10, 4, 0.0f);
    mp_set_rp(m->b.right_leg, -1.9f, 12, 0);
    m->right_wing = mp_new(b, 0, 32);
    mp_add_box(m->right_wing, -20, 0, 0, 20, 12, 1, 0.0f);
    m->left_wing = mp_new(b, 0, 32);
    m->left_wing->mirror = 1;
    mp_add_box(m->left_wing, 0, 0, 0, 20, 12, 1, 0.0f);
    b->render = vex_render;
    b->set_angles = vex_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelIllager */
IllagerArmPose illager_arm_pose(const Entity *e) {
    if (!e) return ILLAGER_CROSSED;
    const char *t = ent_type(e);
    int spell = ent_int(e, "evoker.spell", 0) > 0;
    int aggressive = ent_int(e, "illager.aggressive", 0) != 0;
    if (!strcmp(t, "minecraft:vindication_illager")) return aggressive ? ILLAGER_ATTACKING : ILLAGER_CROSSED;
    if (!strcmp(t, "minecraft:evocation_illager")) return spell ? ILLAGER_SPELLCASTING : ILLAGER_CROSSED;
    if (!strcmp(t, "minecraft:illusion_illager"))
        return spell ? ILLAGER_SPELLCASTING : aggressive ? ILLAGER_BOW_AND_ARROW : ILLAGER_CROSSED;
    return ILLAGER_CROSSED;
}

static void illager_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelIllager *m = (ModelIllager *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->leg0, f6);
    mp_render(m->leg1, f6);
    if (illager_arm_pose(e) == ILLAGER_CROSSED) {
        mp_render(m->arms, f6);
    } else {
        mp_render(m->right_arm, f6);
        mp_render(m->left_arm, f6);
    }
}

static void illager_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelIllager *m = (ModelIllager *)mm;
    (void)f6;
    m->head->ry = f4 * DEG2RAD;
    m->head->rx = f5 * DEG2RAD;
    m->arms->rpy = 3.0f;
    m->arms->rpz = -1.0f;
    m->arms->rx = -0.75f;
    m->leg0->rx = mh_cos(f * 0.6662f) * 1.4f * f2 * 0.5f;
    m->leg1->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2 * 0.5f;
    m->leg0->ry = 0.0f;
    m->leg1->ry = 0.0f;
    IllagerArmPose pose = illager_arm_pose(e);
    if (pose == ILLAGER_ATTACKING) {
        float sp = mm->swing_progress;
        float f7 = mh_sin(sp * PI_F);
        float f8 = mh_sin((1.0f - (1.0f - sp) * (1.0f - sp)) * PI_F);
        m->right_arm->rz = 0.0f;
        m->left_arm->rz = 0.0f;
        m->right_arm->ry = 0.15707964f;
        m->left_arm->ry = -0.15707964f;
        if (!ent_int(e, "left_handed", 0)) {
            m->right_arm->rx = -1.8849558f + mh_cos(f3 * 0.09f) * 0.15f;
            m->left_arm->rx = -0.0f + mh_cos(f3 * 0.19f) * 0.5f;
            m->right_arm->rx += f7 * 2.2f - f8 * 0.4f;
            m->left_arm->rx += f7 * 1.2f - f8 * 0.4f;
        } else {
            m->right_arm->rx = -0.0f + mh_cos(f3 * 0.19f) * 0.5f;
            m->left_arm->rx = -1.8849558f + mh_cos(f3 * 0.09f) * 0.15f;
            m->right_arm->rx += f7 * 1.2f - f8 * 0.4f;
            m->left_arm->rx += f7 * 2.2f - f8 * 0.4f;
        }
        m->right_arm->rz += mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
        m->left_arm->rz -= mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
        m->right_arm->rx += mh_sin(f3 * 0.067f) * 0.05f;
        m->left_arm->rx -= mh_sin(f3 * 0.067f) * 0.05f;
    } else if (pose == ILLAGER_SPELLCASTING) {
        m->right_arm->rpz = 0.0f;
        m->right_arm->rpx = -5.0f;
        m->left_arm->rpz = 0.0f;
        m->left_arm->rpx = 5.0f;
        m->right_arm->rx = mh_cos(f3 * 0.6662f) * 0.25f;
        m->left_arm->rx = mh_cos(f3 * 0.6662f) * 0.25f;
        m->right_arm->rz = 2.3561945f;
        m->left_arm->rz = -2.3561945f;
        m->right_arm->ry = 0.0f;
        m->left_arm->ry = 0.0f;
    } else if (pose == ILLAGER_BOW_AND_ARROW) {
        m->right_arm->ry = -0.1f + m->head->ry;
        m->right_arm->rx = -1.5707964f + m->head->rx;
        m->left_arm->rx = -0.9424779f + m->head->rx;
        m->left_arm->ry = m->head->ry - 0.4f;
        m->left_arm->rz = 1.5707964f;
    }
}

static void illager_post_render_arm(Model *mm, float scale, int side) {
    ModelIllager *m = (ModelIllager *)mm;
    mp_post_render(side == SIDE_LEFT ? m->left_arm : m->right_arm, scale);
}

Model *mdl_illager_new(float f, float f2, int n, int n2) {
    ModelIllager *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelIllager", 64, 32);
    m->head = sized(b, 0, 0, n, n2);
    mp_set_rp(m->head, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->head, 0, 0), -4, -10, -4, 8, 10, 8, f);
    m->hat = sized(b, 32, 0, n, n2);
    mp_add_box(m->hat, -4, -10, -4, 8, 12, 8, f + 0.45f);
    mp_add_child(m->head, m->hat);
    m->hat->show = 0;
    m->nose = sized(b, 0, 0, n, n2);
    mp_set_rp(m->nose, 0, f2 - 2.0f, 0);
    mp_add_box(mp_tex_offset(m->nose, 24, 0), -1, -1, -6, 2, 4, 2, f);
    mp_add_child(m->head, m->nose);
    m->body = sized(b, 0, 0, n, n2);
    mp_set_rp(m->body, 0, 0 + f2, 0);
    mp_add_box(mp_tex_offset(m->body, 16, 20), -4, 0, -3, 8, 12, 6, f);
    mp_add_box(mp_tex_offset(m->body, 0, 38), -4, 0, -3, 8, 18, 6, f + 0.5f);
    m->arms = sized(b, 0, 0, n, n2);
    mp_set_rp(m->arms, 0, 0 + f2 + 2.0f, 0);
    mp_add_box(mp_tex_offset(m->arms, 44, 22), -8, -2, -2, 4, 8, 4, f);
    MPart *mr = sized(b, 44, 22, n, n2);
    mr->mirror = 1;
    mp_add_box(mr, 4, -2, -2, 4, 8, 4, f);
    mp_add_child(m->arms, mr);
    mp_add_box(mp_tex_offset(m->arms, 40, 38), -4, 2, -2, 8, 4, 4, f);
    m->leg0 = sized(b, 0, 22, n, n2);
    mp_set_rp(m->leg0, -2, 12 + f2, 0);
    mp_add_box(m->leg0, -2, 0, -2, 4, 12, 4, f);
    m->leg1 = sized(b, 0, 22, n, n2);
    m->leg1->mirror = 1;
    mp_set_rp(m->leg1, 2, 12 + f2, 0);
    mp_add_box(m->leg1, -2, 0, -2, 4, 12, 4, f);
    m->right_arm = sized(b, 40, 46, n, n2);
    mp_add_box(m->right_arm, -3, -2, -2, 4, 12, 4, f);
    mp_set_rp(m->right_arm, -5, 2 + f2, 0);
    m->left_arm = sized(b, 40, 46, n, n2);
    m->left_arm->mirror = 1;
    mp_add_box(m->left_arm, -1, -2, -2, 4, 12, 4, f);
    mp_set_rp(m->left_arm, 5, 2 + f2, 0);
    b->render = illager_render;
    b->set_angles = illager_set_angles;
    b->post_render_arm = illager_post_render_arm;
    return b;
}

/* ------------------------------------------------------------------ ModelWither */
static void wither_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelWither *m = (ModelWither *)mm;
    (void)f; (void)f2; (void)f6; (void)e;
    float f7 = mh_cos(f3 * 0.1f);
    m->upper[1]->rx = (0.065f + 0.05f * f7) * PI_F;
    mp_set_rp(m->upper[2], -2.0f, 6.9f + mh_cos(m->upper[1]->rx) * 10.0f, -0.5f + mh_sin(m->upper[1]->rx) * 10.0f);
    m->upper[2]->rx = (0.265f + 0.1f * f7) * PI_F;
    m->heads[0]->ry = f4 * DEG2RAD;
    m->heads[0]->rx = f5 * DEG2RAD;
}

static void wither_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelWither *m = (ModelWither *)mm;
    (void)f; (void)f2; (void)f3;
    static const char *const YAW[2] = {"wither.head_yaw1", "wither.head_yaw2"};
    static const char *const PITCH[2] = {"wither.head_pitch1", "wither.head_pitch2"};
    for (int i = 1; i < 3; i++) {
        m->heads[i]->ry = (ent_float(e, YAW[i - 1], e->renderYawOffset) - e->renderYawOffset) * DEG2RAD;
        m->heads[i]->rx = ent_float(e, PITCH[i - 1], 0.0f) * DEG2RAD;
    }
}

static void wither_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelWither *m = (ModelWither *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    for (int i = 0; i < 3; i++) mp_render(m->heads[i], f6);
    for (int i = 0; i < 3; i++) mp_render(m->upper[i], f6);
}

Model *mdl_wither_new(float f) {
    ModelWither *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelWither", 64, 64);
    m->upper[0] = mp_new(b, 0, 16);
    mp_add_box(m->upper[0], -10, 3.9f, -0.5f, 20, 3, 3, f);
    m->upper[1] = sized(b, 0, 0, 64, 64);
    mp_set_rp(m->upper[1], -2.0f, 6.9f, -0.5f);
    mp_add_box(mp_tex_offset(m->upper[1], 0, 22), 0, 0, 0, 3, 10, 3, f);
    mp_add_box(mp_tex_offset(m->upper[1], 24, 22), -4, 1.5f, 0.5f, 11, 2, 2, f);
    mp_add_box(mp_tex_offset(m->upper[1], 24, 22), -4, 4.0f, 0.5f, 11, 2, 2, f);
    mp_add_box(mp_tex_offset(m->upper[1], 24, 22), -4, 6.5f, 0.5f, 11, 2, 2, f);
    m->upper[2] = mp_new(b, 12, 22);
    mp_add_box(m->upper[2], 0, 0, 0, 3, 6, 3, f);
    m->heads[0] = mp_new(b, 0, 0);
    mp_add_box(m->heads[0], -4, -4, -4, 8, 8, 8, f);
    m->heads[1] = mp_new(b, 32, 0);
    mp_add_box(m->heads[1], -4, -4, -4, 6, 6, 6, f);
    m->heads[1]->rpx = -8.0f;
    m->heads[1]->rpy = 4.0f;
    m->heads[2] = mp_new(b, 32, 0);
    mp_add_box(m->heads[2], -4, -4, -4, 6, 6, 6, f);
    m->heads[2]->rpx = 10.0f;
    m->heads[2]->rpy = 4.0f;
    b->render = wither_render;
    b->set_angles = wither_set_angles;
    b->living_anims = wither_living_anims;
    return b;
}

/* ------------------------------------------------------------------ ModelDragon */
void dragon_movement_offsets(const Entity *e, int n, float partial, double out[3]) {
    /* EntityDragon.getMovementOffsets: the dragon's own ring buffer (filled by its client tick, dragon_fight.c) */
    int dragon_fight_movement_offsets(const Entity *e, int n, float partial, double out[3]);
    if (dragon_fight_movement_offsets(e, n, partial, out)) return;
    /* before its first tick: ring buffer entry k ticks ago ~ current - k * (per-tick delta); getMovementOffsets lerps
     * entries n and n+1 by (1 - f) */
    float health = ent_float(e, "health", 200.0f);
    if (health <= 0.0f) partial = 0.0f;
    double back = (double)n + (1.0 - (double)partial);
    double dyaw = wrap_degrees(e->rotationYaw - e->prevRotationYaw);
    out[0] = (double)e->rotationYaw - back * dyaw;
    out[1] = e->posY - back * (e->posY - e->prevPosY);
    out[2] = 0.0;
}

static float update_rotations(double d) {
    while (d >= 180.0) d -= 360.0;
    while (d < -180.0) d += 360.0;
    return (float)d;
}

static float dragon_head_part_y_offset(const Entity *e, int n, const double *d1, const double *d2) {
    int phase = ent_int(e, "dragon.phase", 0);
    double d;
    if (phase == 3 || phase == 4) {   /* LANDING / TAKEOFF: distance to the end podium (approximate top at y=64) */
        double dx = e->posX - 0.5, dy = e->posY - 64.5, dz = e->posZ - 0.5;
        float f = (float)sqrt(dx * dx + dy * dy + dz * dz) / 4.0f;
        if (f < 1.0f) f = 1.0f;
        d = (float)n / f;
    } else {
        int stationary = phase == 5 || phase == 6 || phase == 7 || phase == 10;
        d = stationary ? (double)n : (n == 6 ? 0.0 : d2[1] - d1[1]);
    }
    return (float)d;
}

static void dragon_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    (void)e; (void)f; (void)f2;
    ((ModelDragon *)mm)->partial = f3;
}

static void dragon_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelDragon *m = (ModelDragon *)mm;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    float pt = m->partial;
    float f7;
    glPushMatrix();
    float prev_anim = ent_float(e, "dragon.prev_animtime", 0.0f), anim = ent_float(e, "dragon.animtime", prev_anim);
    float f8 = prev_anim + (anim - prev_anim) * pt;
    m->jaw->rx = (float)(sin(f8 * (PI_F * 2)) + 1.0) * 0.2f;
    float f9 = (float)(sin(f8 * (PI_F * 2) - 1.0f) + 1.0);
    f9 = (f9 * f9 + f9 * 2.0f) * 0.05f;
    glTranslatef(0.0f, f9 - 2.0f, -3.0f);
    glRotatef(f9 * 2.0f, 1.0f, 0.0f, 0.0f);
    float f10, f11 = 0.0f;
    double d_arr[3], d5[3], d10[3], d2[3], d3[3];
    dragon_movement_offsets(e, 6, pt, d_arr);
    dragon_movement_offsets(e, 5, pt, d5);
    dragon_movement_offsets(e, 10, pt, d10);
    float f13 = update_rotations(d5[0] - d10[0]);
    float f14 = update_rotations(d5[0] + (double)(f13 / 2.0f));
    float f15 = f8 * (PI_F * 2);
    f10 = 20.0f;
    float f16 = -12.0f;
    for (int i = 0; i < 5; i++) {
        dragon_movement_offsets(e, 5 - i, pt, d2);
        f7 = (float)cos((float)i * 0.45f + f15) * 0.15f;
        m->spine->ry = update_rotations(d2[0] - d_arr[0]) * DEG2RAD * 1.5f;
        m->spine->rx = f7 + dragon_head_part_y_offset(e, i, d_arr, d2) * DEG2RAD * 1.5f * 5.0f;
        m->spine->rz = -update_rotations(d2[0] - (double)f14) * DEG2RAD * 1.5f;
        m->spine->rpy = f10;
        m->spine->rpz = f16;
        m->spine->rpx = f11;
        f10 = (float)((double)f10 + sin(m->spine->rx) * 10.0);
        f16 = (float)((double)f16 - cos(m->spine->ry) * cos(m->spine->rx) * 10.0);
        f11 = (float)((double)f11 - sin(m->spine->ry) * cos(m->spine->rx) * 10.0);
        mp_render(m->spine, f6);
    }
    m->head->rpy = f10;
    m->head->rpz = f16;
    m->head->rpx = f11;
    dragon_movement_offsets(e, 0, pt, d3);
    m->head->ry = update_rotations(d3[0] - d_arr[0]) * DEG2RAD;
    m->head->rx = update_rotations(dragon_head_part_y_offset(e, 6, d_arr, d3)) * DEG2RAD * 1.5f * 5.0f;
    m->head->rz = -update_rotations(d3[0] - (double)f14) * DEG2RAD;
    mp_render(m->head, f6);
    glPushMatrix();
    glTranslatef(0.0f, 1.0f, 0.0f);
    glRotatef(-f13 * 1.5f, 0.0f, 0.0f, 1.0f);
    glTranslatef(0.0f, -1.0f, 0.0f);
    m->body->rz = 0.0f;
    mp_render(m->body, f6);
    for (int i = 0; i < 2; i++) {
        glEnable(GL_CULL_FACE);
        f7 = f8 * (PI_F * 2);
        m->wing->rx = 0.125f - (float)cos(f7) * 0.2f;
        m->wing->ry = 0.25f;
        m->wing->rz = (float)(sin(f7) + 0.125) * 0.8f;
        m->wing_tip->rz = -((float)(sin(f7 + 2.0f) + 0.5)) * 0.75f;
        m->rear_leg->rx = 1.0f + f9 * 0.1f;
        m->rear_leg_tip->rx = 0.5f + f9 * 0.1f;
        m->rear_foot->rx = 0.75f + f9 * 0.1f;
        m->front_leg->rx = 1.3f + f9 * 0.1f;
        m->front_leg_tip->rx = -0.5f - f9 * 0.1f;
        m->front_foot->rx = 0.75f + f9 * 0.1f;
        mp_render(m->wing, f6);
        mp_render(m->front_leg, f6);
        mp_render(m->rear_leg, f6);
        glScalef(-1.0f, 1.0f, 1.0f);
        if (i != 0) continue;
        glCullFace(GL_FRONT);
    }
    glPopMatrix();
    glCullFace(GL_BACK);
    glDisable(GL_CULL_FACE);
    float f17 = -((float)sin(f8 * (PI_F * 2))) * 0.0f;
    f15 = f8 * (PI_F * 2);
    f10 = 10.0f;
    f16 = 60.0f;
    f11 = 0.0f;
    dragon_movement_offsets(e, 11, pt, d_arr);
    for (int i = 0; i < 12; i++) {
        dragon_movement_offsets(e, 12 + i, pt, d3);
        f17 = (float)((double)f17 + sin((float)i * 0.45f + f15) * (double)0.05f);
        m->spine->ry = (update_rotations(d3[0] - d_arr[0]) * 1.5f + 180.0f) * DEG2RAD;
        m->spine->rx = f17 + (float)(d3[1] - d_arr[1]) * DEG2RAD * 1.5f * 5.0f;
        m->spine->rz = update_rotations(d3[0] - (double)f14) * DEG2RAD * 1.5f;
        m->spine->rpy = f10;
        m->spine->rpz = f16;
        m->spine->rpx = f11;
        f10 = (float)((double)f10 + sin(m->spine->rx) * 10.0);
        f16 = (float)((double)f16 - cos(m->spine->ry) * cos(m->spine->rx) * 10.0);
        f11 = (float)((double)f11 - sin(m->spine->ry) * cos(m->spine->rx) * 10.0);
        mp_render(m->spine, f6);
    }
    glPopMatrix();
}

/* ModelRenderer(model, name).addBox(boxName, ...): texture offset looked up by "part.box" */
typedef struct { const char *name; int u, v; } DragonTex;
static const DragonTex DRAGON_TEX[] = {
    {"body.body", 0, 0}, {"wing.skin", -56, 88}, {"wingtip.skin", -56, 144}, {"rearleg.main", 0, 0},
    {"rearfoot.main", 112, 0}, {"rearlegtip.main", 196, 0}, {"head.upperhead", 112, 30}, {"wing.bone", 112, 88},
    {"head.upperlip", 176, 44}, {"jaw.jaw", 176, 65}, {"frontleg.main", 112, 104}, {"wingtip.bone", 112, 136},
    {"frontfoot.main", 144, 104}, {"neck.box", 192, 104}, {"frontlegtip.main", 226, 138}, {"body.scale", 220, 53},
    {"head.scale", 0, 0}, {"neck.scale", 48, 0}, {"head.nostril", 112, 0},
};

static void named_box(MPart *p, const char *part, const char *box, float x, float y, float z, int dx, int dy, int dz) {
    char key[48];
    snprintf(key, sizeof key, "%s.%s", part, box);
    for (size_t i = 0; i < sizeof DRAGON_TEX / sizeof DRAGON_TEX[0]; i++)
        if (!strcmp(DRAGON_TEX[i].name, key)) { mp_tex_offset(p, DRAGON_TEX[i].u, DRAGON_TEX[i].v); break; }
    mp_add_box(p, x, y, z, dx, dy, dz, 0.0f);
}

Model *mdl_dragon_new(float f) {
    ModelDragon *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    (void)f;
    model_init(b, "ModelDragon", 256, 256);
    m->head = mp_new(b, 0, 0);
    named_box(m->head, "head", "upperlip", -6, -1, -24, 12, 5, 16);
    named_box(m->head, "head", "upperhead", -8, -8, -10, 16, 16, 16);
    m->head->mirror = 1;
    named_box(m->head, "head", "scale", -5, -12, -4, 2, 4, 6);
    named_box(m->head, "head", "nostril", -5, -3, -22, 2, 2, 4);
    m->head->mirror = 0;
    named_box(m->head, "head", "scale", 3, -12, -4, 2, 4, 6);
    named_box(m->head, "head", "nostril", 3, -3, -22, 2, 2, 4);
    m->jaw = mp_new(b, 0, 0);
    mp_set_rp(m->jaw, 0, 4, -8);
    named_box(m->jaw, "jaw", "jaw", -6, 0, -16, 12, 4, 16);
    mp_add_child(m->head, m->jaw);
    m->spine = mp_new(b, 0, 0);
    named_box(m->spine, "neck", "box", -5, -5, -5, 10, 10, 10);
    named_box(m->spine, "neck", "scale", -1, -9, -3, 2, 4, 6);
    m->body = mp_new(b, 0, 0);
    mp_set_rp(m->body, 0, 4, 8);
    named_box(m->body, "body", "body", -12, 0, -16, 24, 24, 64);
    named_box(m->body, "body", "scale", -1, -6, -10, 2, 6, 12);
    named_box(m->body, "body", "scale", -1, -6, 10, 2, 6, 12);
    named_box(m->body, "body", "scale", -1, -6, 30, 2, 6, 12);
    m->wing = mp_new(b, 0, 0);
    mp_set_rp(m->wing, -12, 5, 2);
    named_box(m->wing, "wing", "bone", -56, -4, -4, 56, 8, 8);
    named_box(m->wing, "wing", "skin", -56, 0, 2, 56, 0, 56);
    m->wing_tip = mp_new(b, 0, 0);
    mp_set_rp(m->wing_tip, -56, 0, 0);
    named_box(m->wing_tip, "wingtip", "bone", -56, -2, -2, 56, 4, 4);
    named_box(m->wing_tip, "wingtip", "skin", -56, 0, 2, 56, 0, 56);
    mp_add_child(m->wing, m->wing_tip);
    m->front_leg = mp_new(b, 0, 0);
    mp_set_rp(m->front_leg, -12, 20, 2);
    named_box(m->front_leg, "frontleg", "main", -4, -4, -4, 8, 24, 8);
    m->front_leg_tip = mp_new(b, 0, 0);
    mp_set_rp(m->front_leg_tip, 0, 20, -1);
    named_box(m->front_leg_tip, "frontlegtip", "main", -3, -1, -3, 6, 24, 6);
    mp_add_child(m->front_leg, m->front_leg_tip);
    m->front_foot = mp_new(b, 0, 0);
    mp_set_rp(m->front_foot, 0, 23, 0);
    named_box(m->front_foot, "frontfoot", "main", -4, 0, -12, 8, 4, 16);
    mp_add_child(m->front_leg_tip, m->front_foot);
    m->rear_leg = mp_new(b, 0, 0);
    mp_set_rp(m->rear_leg, -16, 16, 42);
    named_box(m->rear_leg, "rearleg", "main", -8, -4, -8, 16, 32, 16);
    m->rear_leg_tip = mp_new(b, 0, 0);
    mp_set_rp(m->rear_leg_tip, 0, 32, -4);
    named_box(m->rear_leg_tip, "rearlegtip", "main", -6, -2, 0, 12, 32, 12);
    mp_add_child(m->rear_leg, m->rear_leg_tip);
    m->rear_foot = mp_new(b, 0, 0);
    mp_set_rp(m->rear_foot, 0, 31, 4);
    named_box(m->rear_foot, "rearfoot", "main", -9, 0, -20, 18, 6, 24);
    mp_add_child(m->rear_leg_tip, m->rear_foot);
    b->render = dragon_render;
    b->living_anims = dragon_living_anims;
    return b;
}

/* ------------------------------------------------------------------ registry */
static Model *mk_creeper(void) { return mdl_creeper_new(0.0f); }
static Model *mk_creeper_armor(void) { return mdl_creeper_new(2.0f); }
static Model *mk_spider(void) { return mdl_spider_new(); }
static Model *mk_enderman(void) { return mdl_enderman_new(0.0f); }
static Model *mk_slime(void) { return mdl_slime_new(16); }
static Model *mk_slime_gel(void) { return mdl_slime_new(0); }
static Model *mk_magma(void) { return mdl_magma_cube_new(); }
static Model *mk_ghast(void) { return mdl_ghast_new(); }
static Model *mk_blaze(void) { return mdl_blaze_new(); }
static Model *mk_witch(void) { return mdl_witch_new(0.0f); }
static Model *mk_zvillager(void) { return mdl_zombie_villager_new(0.0f, 0.0f, 0); }
static Model *mk_zvillager_armor(void) { return mdl_zombie_villager_new(1.0f, 0.0f, 1); }
static Model *mk_guardian(void) { return mdl_guardian_new(); }
static Model *mk_silverfish(void) { return mdl_silverfish_new(); }
static Model *mk_endermite(void) { return mdl_endermite_new(); }
static Model *mk_vex(void) { return mdl_vex_new(0.0f); }
static Model *mk_illager(void) { return mdl_illager_new(0.0f, 0.0f, 64, 64); }
static Model *mk_wither(void) { return mdl_wither_new(0.0f); }
static Model *mk_wither_armor(void) { return mdl_wither_new(0.5f); }
static Model *mk_dragon(void) { return mdl_dragon_new(0.0f); }
static Model *mk_zombie_armor(void) { return mdl_zombie_new(1.0f, 1); }
static Model *mk_skeleton_armor(void) { return mdl_skeleton_new(0.25f, 1); }

/* expect_parts = ModelRenderer instances (all constructors add themselves to boxList), expect_boxes = addBox calls,
 * tex = ModelBase.textureWidth/Height (parts created with setTextureSize keep their own sizes) */
static const ModelInfo HOSTILE_MODELS[] = {
    {"ModelCreeper", mk_creeper, 7, 7, 64, 32},
    {"ModelCreeperArmor", mk_creeper_armor, 7, 7, 64, 32},
    {"ModelSpider", mk_spider, 11, 11, 64, 32},
    {"ModelEnderman", mk_enderman, 13, 13, 64, 32},
    {"ModelSlime", mk_slime, 4, 4, 64, 32},
    {"ModelSlimeGel", mk_slime_gel, 1, 1, 64, 32},
    {"ModelMagmaCube", mk_magma, 9, 9, 64, 32},
    {"ModelGhast", mk_ghast, 10, 10, 64, 32},
    {"ModelBlaze", mk_blaze, 13, 13, 64, 32},
    {"ModelWitch", mk_witch, 11, 14, 64, 32},
    {"ModelZombieVillager", mk_zvillager, 13, 15, 64, 64},
    {"ModelZombieVillagerArmor", mk_zvillager_armor, 11, 11, 64, 32},
    {"ModelGuardian", mk_guardian, 17, 22, 64, 64},
    {"ModelSilverfish", mk_silverfish, 10, 10, 64, 32},
    {"ModelEnderMite", mk_endermite, 4, 4, 64, 32},
    {"ModelVex", mk_vex, 10, 10, 64, 64},
    {"ModelIllager", mk_illager, 10, 12, 64, 32},
    {"ModelWither", mk_wither, 6, 9, 64, 64},
    {"ModelWitherArmor", mk_wither_armor, 6, 9, 64, 64},
    {"ModelDragon", mk_dragon, 12, 23, 256, 256},
    {"ModelZombieArmor", mk_zombie_armor, 7, 7, 64, 32},
    {"ModelSkeletonStrayClothing", mk_skeleton_armor, 7, 7, 64, 32},
};

void model_entity_register_hostile(void) {
    model_register_table(HOSTILE_MODELS, (int)(sizeof HOSTILE_MODELS / sizeof HOSTILE_MODELS[0]));
}
