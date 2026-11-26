/* model_entity_misc.c - ModelBoat, ModelMinecart, ModelArmorStand(+Armor), ModelLeashKnot, ModelEnderCrystal,
 * ModelShulkerBullet, ModelLlamaSpit, ModelEvokerFangs (net.minecraft.client.model, 1.12.2) and their registry table. */
#include "model_entity_misc.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "gl_include.h"   /* <GL/gl.h>, without <windows.h> */

#define PI_F ((float)M_PI)
#define DEG2RAD (PI_F / 180.0f)

static double clamped_lerp(double lo, double hi, double slide) {
    if (slide < 0.0) return lo;
    if (slide > 1.0) return hi;
    return lo + (hi - lo) * slide;
}

/* ------------------------------------------------------------------ ModelBoat */
static MPart *boat_make_paddle(Model *m, int left) {
    MPart *p = mp_tex_size(mp_new(m, 62, left ? 0 : 20), 128, 64);
    mp_add_box(p, -1.0f, 0.0f, -5.0f, 2, 2, 18, 0.0f);
    mp_add_box(p, left ? -1.001f : 0.001f, -3.0f, 8.0f, 1, 6, 7, 0.0f);
    return p;
}

/* EntityBoat.getRowingTime */
static float boat_rowing_time(Entity *e, int side, float partial) {
    if (!e) return 0.0f;
    if (!ent_int(e, side == 0 ? "boat.paddle_left_moving" : "boat.paddle_right_moving", 0)) return 0.0f;
    float pos = ent_float(e, side == 0 ? "boat.paddle_left" : "boat.paddle_right", 0.0f);
    return (float)clamped_lerp((double)pos - (double)0.3926991f, pos, partial);
}

static void boat_render_paddle(ModelBoat *m, Entity *e, int n, float scale, float partial) {
    float f3 = boat_rowing_time(e, n, partial);
    MPart *p = m->paddles[n];
    p->rx = (float)clamped_lerp(-1.0471975803375244, -0.2617993950843811, (mh_sin(-f3) + 1.0f) / 2.0f);
    p->ry = (float)clamped_lerp(-0.7853981852531433, 0.7853981852531433, (mh_sin(-f3 + 1.0f) + 1.0f) / 2.0f);
    if (n == 1) p->ry = PI_F - p->ry;
    mp_render(p, scale);
}

static void boat_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBoat *m = (ModelBoat *)mm;
    mb_rotate(90.0f, 0.0f, 1.0f, 0.0f);
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    for (int i = 0; i < 5; i++) mp_render(m->sides[i], f6);
    boat_render_paddle(m, e, 0, f6, f);
    boat_render_paddle(m, e, 1, f6, f);
}

void mdl_boat_render_multipass(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBoat *m = (ModelBoat *)mm;
    (void)e; (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    mb_rotate(90.0f, 0.0f, 1.0f, 0.0f);
    mb_flush(); glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    mp_render(m->no_water, f6);
    mb_flush(); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

Model *mdl_boat_new(void) {
    ModelBoat *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelBoat", 64, 32);
    m->sides[0] = mp_tex_size(mp_new(b, 0, 0), 128, 64);
    m->sides[1] = mp_tex_size(mp_new(b, 0, 19), 128, 64);
    m->sides[2] = mp_tex_size(mp_new(b, 0, 27), 128, 64);
    m->sides[3] = mp_tex_size(mp_new(b, 0, 35), 128, 64);
    m->sides[4] = mp_tex_size(mp_new(b, 0, 43), 128, 64);
    mp_add_box(m->sides[0], -14.0f, -9.0f, -3.0f, 28, 16, 3, 0.0f);
    mp_set_rp(m->sides[0], 0.0f, 3.0f, 1.0f);
    mp_add_box(m->sides[1], -13.0f, -7.0f, -1.0f, 18, 6, 2, 0.0f);
    mp_set_rp(m->sides[1], -15.0f, 4.0f, 4.0f);
    mp_add_box(m->sides[2], -8.0f, -7.0f, -1.0f, 16, 6, 2, 0.0f);
    mp_set_rp(m->sides[2], 15.0f, 4.0f, 0.0f);
    mp_add_box(m->sides[3], -14.0f, -7.0f, -1.0f, 28, 6, 2, 0.0f);
    mp_set_rp(m->sides[3], 0.0f, 4.0f, -9.0f);
    mp_add_box(m->sides[4], -14.0f, -7.0f, -1.0f, 28, 6, 2, 0.0f);
    mp_set_rp(m->sides[4], 0.0f, 4.0f, 9.0f);
    m->sides[0]->rx = 1.5707964f;
    m->sides[1]->ry = 4.712389f;
    m->sides[2]->ry = 1.5707964f;
    m->sides[3]->ry = PI_F;
    m->paddles[0] = boat_make_paddle(b, 1);
    mp_set_rp(m->paddles[0], 3.0f, -5.0f, 9.0f);
    m->paddles[1] = boat_make_paddle(b, 0);
    mp_set_rp(m->paddles[1], 3.0f, -5.0f, -9.0f);
    m->paddles[1]->ry = PI_F;
    m->paddles[0]->rz = 0.19634955f;
    m->paddles[1]->rz = 0.19634955f;
    m->no_water = mp_tex_size(mp_new(b, 0, 0), 128, 64);
    mp_add_box(m->no_water, -14.0f, -9.0f, -3.0f, 28, 16, 3, 0.0f);
    mp_set_rp(m->no_water, 0.0f, -3.0f, 1.0f);
    m->no_water->rx = 1.5707964f;
    b->render = boat_render;
    return b;
}

/* ------------------------------------------------------------------ ModelMinecart */
static void minecart_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelMinecart *m = (ModelMinecart *)mm;
    (void)e; (void)f; (void)f2; (void)f4; (void)f5;
    m->sides[5]->rpy = 4.0f - f3;
    for (int i = 0; i < 6; i++) mp_render(m->sides[i], f6);
}

Model *mdl_minecart_new(void) {
    ModelMinecart *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelMinecart", 64, 32);
    m->sides[0] = mp_new(b, 0, 10);
    m->sides[1] = mp_new(b, 0, 0);
    m->sides[2] = mp_new(b, 0, 0);
    m->sides[3] = mp_new(b, 0, 0);
    m->sides[4] = mp_new(b, 0, 0);
    m->sides[5] = mp_new(b, 44, 10);
    mp_add_box(m->sides[0], -10.0f, -8.0f, -1.0f, 20, 16, 2, 0.0f);
    mp_set_rp(m->sides[0], 0.0f, 4.0f, 0.0f);
    mp_add_box(m->sides[5], -9.0f, -7.0f, -1.0f, 18, 14, 1, 0.0f);
    mp_set_rp(m->sides[5], 0.0f, 4.0f, 0.0f);
    mp_add_box(m->sides[1], -8.0f, -9.0f, -1.0f, 16, 8, 2, 0.0f);
    mp_set_rp(m->sides[1], -9.0f, 4.0f, 0.0f);
    mp_add_box(m->sides[2], -8.0f, -9.0f, -1.0f, 16, 8, 2, 0.0f);
    mp_set_rp(m->sides[2], 9.0f, 4.0f, 0.0f);
    mp_add_box(m->sides[3], -8.0f, -9.0f, -1.0f, 16, 8, 2, 0.0f);
    mp_set_rp(m->sides[3], 0.0f, 4.0f, -7.0f);
    mp_add_box(m->sides[4], -8.0f, -9.0f, -1.0f, 16, 8, 2, 0.0f);
    mp_set_rp(m->sides[4], 0.0f, 4.0f, 7.0f);
    m->sides[0]->rx = 1.5707964f;
    m->sides[1]->ry = 4.712389f;
    m->sides[2]->ry = 1.5707964f;
    m->sides[3]->ry = PI_F;
    m->sides[5]->rx = -1.5707964f;
    b->render = minecart_render;
    return b;
}

/* ------------------------------------------------------------------ ModelArmorStandArmor / ModelArmorStand */
static int is_armor_stand(const Entity *e) { return e && !strcmp(ent_type(e), "minecraft:armor_stand"); }

/* EntityArmorStand rotations (DEFAULT_*_ROTATION when the key is absent) */
static void stand_rot(const Entity *e, const char *part, float dx, float dy, float dz, MPart *p) {
    char k[64];
    snprintf(k, sizeof k, "armor_stand.%s.x", part); p->rx = DEG2RAD * ent_float(e, k, dx);
    snprintf(k, sizeof k, "armor_stand.%s.y", part); p->ry = DEG2RAD * ent_float(e, k, dy);
    snprintf(k, sizeof k, "armor_stand.%s.z", part); p->rz = DEG2RAD * ent_float(e, k, dz);
}

static void armor_stand_armor_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBiped *m = (ModelBiped *)mm;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6;
    if (!is_armor_stand(e)) return;
    stand_rot(e, "head", 0.0f, 0.0f, 0.0f, m->head);
    mp_set_rp(m->head, 0.0f, 1.0f, 0.0f);
    stand_rot(e, "body", 0.0f, 0.0f, 0.0f, m->body);
    stand_rot(e, "left_arm", -10.0f, 0.0f, -10.0f, m->left_arm);
    stand_rot(e, "right_arm", -15.0f, 0.0f, 10.0f, m->right_arm);
    stand_rot(e, "left_leg", -1.0f, 0.0f, -1.0f, m->left_leg);
    mp_set_rp(m->left_leg, 1.9f, 11.0f, 0.0f);
    stand_rot(e, "right_leg", 1.0f, 0.0f, 1.0f, m->right_leg);
    mp_set_rp(m->right_leg, -1.9f, 11.0f, 0.0f);
    mp_copy_angles(m->head, m->headwear);
}

Model *mdl_armor_stand_armor_new(float f) {
    ModelBiped *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(m, "ModelArmorStandArmor", f, 0.0f, 64, 32);
    m->base.set_angles = armor_stand_armor_set_angles;
    return &m->base;
}

static void armor_stand_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelArmorStand *m = (ModelArmorStand *)mm;
    armor_stand_armor_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (!is_armor_stand(e)) return;
    int arms = ent_int(e, "armor_stand.show_arms", 0) != 0;
    m->b.left_arm->show = (unsigned char)arms;
    m->b.right_arm->show = (unsigned char)arms;
    m->stand_base->show = (unsigned char)(ent_int(e, "armor_stand.no_baseplate", 0) == 0);
    mp_set_rp(m->b.left_leg, 1.9f, 12.0f, 0.0f);
    mp_set_rp(m->b.right_leg, -1.9f, 12.0f, 0.0f);
    stand_rot(e, "body", 0.0f, 0.0f, 0.0f, m->stand_right_side);
    stand_rot(e, "body", 0.0f, 0.0f, 0.0f, m->stand_left_side);
    stand_rot(e, "body", 0.0f, 0.0f, 0.0f, m->stand_waist);
    m->stand_base->rx = 0.0f;
    m->stand_base->ry = DEG2RAD * -e->rotationYaw;
    m->stand_base->rz = 0.0f;
}

static void armor_stand_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelArmorStand *m = (ModelArmorStand *)mm;
    mdl_biped_render(mm, e, f, f2, f3, f4, f5, f6);
    mb_push();
    if (mm->is_child) {
        mb_scale(0.5f, 0.5f, 0.5f);
        mb_translate(0.0f, 24.0f * f6, 0.0f);
    } else if (e && entity_is_sneaking(e)) {
        mb_translate(0.0f, 0.2f, 0.0f);
    }
    mp_render(m->stand_right_side, f6);
    mp_render(m->stand_left_side, f6);
    mp_render(m->stand_waist, f6);
    mp_render(m->stand_base, f6);
    mb_pop();
}

static void armor_stand_post_render_arm(Model *mm, float f, int side) {
    MPart *arm = mdl_biped_arm((ModelBiped *)mm, side);
    unsigned char shown = arm->show;
    arm->show = 1;
    mdl_biped_post_render_arm(mm, f, side);
    arm->show = shown;
}

Model *mdl_armor_stand_new(float f) {
    ModelArmorStand *m = xcalloc(1, sizeof *m);
    ModelBiped *bp = &m->b;
    mdl_biped_construct(bp, "ModelArmorStand", f, 0.0f, 64, 64);
    Model *b = &bp->base;
    bp->head = mp_new(b, 0, 0);
    mp_add_box(bp->head, -1.0f, -7.0f, -1.0f, 2, 7, 2, f);
    mp_set_rp(bp->head, 0.0f, 0.0f, 0.0f);
    bp->body = mp_new(b, 0, 26);
    mp_add_box(bp->body, -6.0f, 0.0f, -1.5f, 12, 3, 3, f);
    mp_set_rp(bp->body, 0.0f, 0.0f, 0.0f);
    bp->right_arm = mp_new(b, 24, 0);
    mp_add_box(bp->right_arm, -2.0f, -2.0f, -1.0f, 2, 12, 2, f);
    mp_set_rp(bp->right_arm, -5.0f, 2.0f, 0.0f);
    bp->left_arm = mp_new(b, 32, 16);
    bp->left_arm->mirror = 1;
    mp_add_box(bp->left_arm, 0.0f, -2.0f, -1.0f, 2, 12, 2, f);
    mp_set_rp(bp->left_arm, 5.0f, 2.0f, 0.0f);
    bp->right_leg = mp_new(b, 8, 0);
    mp_add_box(bp->right_leg, -1.0f, 0.0f, -1.0f, 2, 11, 2, f);
    mp_set_rp(bp->right_leg, -1.9f, 12.0f, 0.0f);
    bp->left_leg = mp_new(b, 40, 16);
    bp->left_leg->mirror = 1;
    mp_add_box(bp->left_leg, -1.0f, 0.0f, -1.0f, 2, 11, 2, f);
    mp_set_rp(bp->left_leg, 1.9f, 12.0f, 0.0f);
    m->stand_right_side = mp_new(b, 16, 0);
    mp_add_box(m->stand_right_side, -3.0f, 3.0f, -1.0f, 2, 7, 2, f);
    mp_set_rp(m->stand_right_side, 0.0f, 0.0f, 0.0f);
    m->stand_right_side->show = 1;
    m->stand_left_side = mp_new(b, 48, 16);
    mp_add_box(m->stand_left_side, 1.0f, 3.0f, -1.0f, 2, 7, 2, f);
    mp_set_rp(m->stand_left_side, 0.0f, 0.0f, 0.0f);
    m->stand_waist = mp_new(b, 0, 48);
    mp_add_box(m->stand_waist, -4.0f, 10.0f, -1.0f, 8, 2, 2, f);
    mp_set_rp(m->stand_waist, 0.0f, 0.0f, 0.0f);
    m->stand_base = mp_new(b, 0, 32);
    mp_add_box(m->stand_base, -6.0f, 11.0f, -6.0f, 12, 1, 12, f);
    mp_set_rp(m->stand_base, 0.0f, 12.0f, 0.0f);
    bp->headwear->show = 0;
    b->set_angles = armor_stand_set_angles;
    b->render = armor_stand_render;
    b->post_render_arm = armor_stand_post_render_arm;
    return b;
}

/* ------------------------------------------------------------------ ModelLeashKnot */
static void leash_knot_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelLeashKnot *m = (ModelLeashKnot *)mm;
    (void)f; (void)f2; (void)f3; (void)f6; (void)e;
    m->knot->ry = f4 * DEG2RAD;
    m->knot->rx = f5 * DEG2RAD;
}

static void leash_knot_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(((ModelLeashKnot *)mm)->knot, f6);
}

Model *mdl_leash_knot_new(int u, int v, int tw, int th) {
    ModelLeashKnot *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelLeashKnot", tw, th);
    m->knot = mp_new(&m->base, u, v);
    mp_add_box(m->knot, -3.0f, -6.0f, -3.0f, 6, 8, 6, 0.0f);
    mp_set_rp(m->knot, 0.0f, 0.0f, 0.0f);
    m->base.render = leash_knot_render;
    m->base.set_angles = leash_knot_set_angles;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelEnderCrystal */
static void ender_crystal_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelEnderCrystal *m = (ModelEnderCrystal *)mm;
    (void)e; (void)f; (void)f4; (void)f5;
    mb_push();
    mb_scale(2.0f, 2.0f, 2.0f);
    mb_translate(0.0f, -0.5f, 0.0f);
    if (m->base_part) mp_render(m->base_part, f6);
    mb_rotate(f2, 0.0f, 1.0f, 0.0f);
    mb_translate(0.0f, 0.8f + f3, 0.0f);
    mb_rotate(60.0f, 0.7071f, 0.0f, 0.7071f);
    mp_render(m->glass, f6);
    mb_scale(0.875f, 0.875f, 0.875f);
    mb_rotate(60.0f, 0.7071f, 0.0f, 0.7071f);
    mb_rotate(f2, 0.0f, 1.0f, 0.0f);
    mp_render(m->glass, f6);
    mb_scale(0.875f, 0.875f, 0.875f);
    mb_rotate(60.0f, 0.7071f, 0.0f, 0.7071f);
    mb_rotate(f2, 0.0f, 1.0f, 0.0f);
    mp_render(m->cube, f6);
    mb_pop();
}

Model *mdl_ender_crystal_new(float f, int with_base) {
    ModelEnderCrystal *m = xcalloc(1, sizeof *m);
    (void)f;
    model_init(&m->base, with_base ? "ModelEnderCrystal" : "ModelEnderCrystalNoBase", 64, 32);
    m->glass = mp_new(&m->base, 0, 0);
    mp_add_box(mp_tex_offset(m->glass, 0, 0), -4.0f, -4.0f, -4.0f, 8, 8, 8, 0.0f);
    m->cube = mp_new(&m->base, 0, 0);
    mp_add_box(mp_tex_offset(m->cube, 32, 0), -4.0f, -4.0f, -4.0f, 8, 8, 8, 0.0f);
    if (with_base) {
        m->base_part = mp_new(&m->base, 0, 0);
        mp_add_box(mp_tex_offset(m->base_part, 0, 16), -6.0f, 0.0f, -6.0f, 12, 4, 12, 0.0f);
    }
    m->base.render = ender_crystal_render;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelShulkerBullet */
static void shulker_bullet_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelShulkerBullet *m = (ModelShulkerBullet *)mm;
    (void)f; (void)f2; (void)f3; (void)f6; (void)e;
    m->renderer->ry = f4 * DEG2RAD;
    m->renderer->rx = f5 * DEG2RAD;
}

static void shulker_bullet_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(((ModelShulkerBullet *)mm)->renderer, f6);
}

Model *mdl_shulker_bullet_new(void) {
    ModelShulkerBullet *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelShulkerBullet", 64, 32);
    m->renderer = mp_new(&m->base, 0, 0);
    mp_add_box(mp_tex_offset(m->renderer, 0, 0), -4.0f, -4.0f, -1.0f, 8, 8, 2, 0.0f);
    mp_add_box(mp_tex_offset(m->renderer, 0, 10), -1.0f, -4.0f, -4.0f, 2, 8, 8, 0.0f);
    mp_add_box(mp_tex_offset(m->renderer, 20, 0), -4.0f, -1.0f, -4.0f, 8, 2, 8, 0.0f);
    mp_set_rp(m->renderer, 0.0f, 0.0f, 0.0f);
    m->base.render = shulker_bullet_render;
    m->base.set_angles = shulker_bullet_set_angles;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelLlamaSpit */
static void llama_spit_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(((ModelLlamaSpit *)mm)->main, f6);
}

Model *mdl_llama_spit_new(float f) {
    ModelLlamaSpit *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelLlamaSpit", 64, 32);
    MPart *p = m->main = mp_new(&m->base, 0, 0);
    mp_add_box(mp_tex_offset(p, 0, 0), -4.0f, 0.0f, 0.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 0.0f, -4.0f, 0.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 0.0f, 0.0f, -4.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 0.0f, 0.0f, 0.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 2.0f, 0.0f, 0.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 0.0f, 2.0f, 0.0f, 2, 2, 2, f);
    mp_add_box(mp_tex_offset(p, 0, 0), 0.0f, 0.0f, 2.0f, 2, 2, 2, f);
    mp_set_rp(p, 0.0f, 0.0f, 0.0f);
    m->base.render = llama_spit_render;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelEvokerFangs */
static void evoker_fangs_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelEvokerFangs *m = (ModelEvokerFangs *)mm;
    (void)e; (void)f2; (void)f3; (void)f4; (void)f5;
    float f7 = f * 2.0f;
    if (f7 > 1.0f) f7 = 1.0f;
    f7 = 1.0f - f7 * f7 * f7;
    m->upper_jaw->rz = PI_F - f7 * 0.35f * PI_F;
    m->lower_jaw->rz = PI_F + f7 * 0.35f * PI_F;
    m->lower_jaw->ry = PI_F;
    float f8 = (f + mh_sin(f * 2.7f)) * 0.6f * 12.0f;
    m->upper_jaw->rpy = 24.0f - f8;
    m->lower_jaw->rpy = m->upper_jaw->rpy;
    m->base_part->rpy = m->upper_jaw->rpy;
    mp_render(m->base_part, f6);
    mp_render(m->upper_jaw, f6);
    mp_render(m->lower_jaw, f6);
}

Model *mdl_evoker_fangs_new(void) {
    ModelEvokerFangs *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelEvokerFangs", 64, 32);
    m->base_part = mp_new(b, 0, 0);
    mp_set_rp(m->base_part, -5.0f, 22.0f, -5.0f);
    mp_add_box(m->base_part, 0.0f, 0.0f, 0.0f, 10, 12, 10, 0.0f);
    m->upper_jaw = mp_new(b, 40, 0);
    mp_set_rp(m->upper_jaw, 1.5f, 22.0f, -4.0f);
    mp_add_box(m->upper_jaw, 0.0f, 0.0f, 0.0f, 4, 14, 8, 0.0f);
    m->lower_jaw = mp_new(b, 40, 0);
    mp_set_rp(m->lower_jaw, -1.5f, 22.0f, 4.0f);
    mp_add_box(m->lower_jaw, 0.0f, 0.0f, 0.0f, 4, 14, 8, 0.0f);
    b->render = evoker_fangs_render;
    return b;
}

/* ------------------------------------------------------------------ registry */
static Model *mk_boat(void) { return mdl_boat_new(); }
static Model *mk_minecart(void) { return mdl_minecart_new(); }
static Model *mk_armor_stand(void) { return mdl_armor_stand_new(0.0f); }
static Model *mk_armor_stand_armor(void) { return mdl_armor_stand_armor_new(0.0f); }
static Model *mk_leash_knot(void) { return mdl_leash_knot_new(0, 0, 32, 32); }
static Model *mk_ender_crystal(void) { return mdl_ender_crystal_new(0.0f, 1); }
static Model *mk_ender_crystal_nobase(void) { return mdl_ender_crystal_new(0.0f, 0); }
static Model *mk_shulker_bullet(void) { return mdl_shulker_bullet_new(); }
static Model *mk_llama_spit(void) { return mdl_llama_spit_new(0.0f); }
static Model *mk_evoker_fangs(void) { return mdl_evoker_fangs_new(); }

/* expect_parts = ModelRenderer objects in boxList, expect_boxes = addBox calls; tex = ModelBase textureWidth/Height
 * (ModelBoat keeps the 64x32 ModelBase default: its parts call setTextureSize(128, 64) themselves).
 * ModelArmorStand: ModelBiped's 7 parts + 6 replaced biped parts + 4 stand parts. */
static const ModelInfo MISC_MODELS[] = {
    {"ModelBoat", mk_boat, 8, 10, 64, 32},
    {"ModelMinecart", mk_minecart, 6, 6, 64, 32},
    {"ModelArmorStand", mk_armor_stand, 17, 17, 64, 64},
    {"ModelArmorStandArmor", mk_armor_stand_armor, 7, 7, 64, 32},
    {"ModelLeashKnot", mk_leash_knot, 1, 1, 32, 32},
    {"ModelEnderCrystal", mk_ender_crystal, 3, 3, 64, 32},
    {"ModelEnderCrystalNoBase", mk_ender_crystal_nobase, 2, 2, 64, 32},
    {"ModelShulkerBullet", mk_shulker_bullet, 1, 3, 64, 32},
    {"ModelLlamaSpit", mk_llama_spit, 1, 7, 64, 32},
    {"ModelEvokerFangs", mk_evoker_fangs, 3, 3, 64, 32},
};

void model_entity_register_misc(void) {
    model_register_table(MISC_MODELS, (int)(sizeof MISC_MODELS / sizeof MISC_MODELS[0]));
}
