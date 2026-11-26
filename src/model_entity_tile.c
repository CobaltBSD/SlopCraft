/* model_entity_tile.c - tile entity models (see model_entity_tile.h). 1:1 ports of the 1.12.2 constructors. */
#include "model_entity_tile.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "gl_include.h"   /* <GL/gl.h>, without <windows.h> */

#define PI_F ((float)M_PI)

/* ------------------------------------------------------------------ ModelChest / ModelLargeChest */
static void chest_parts(ModelChest *m, int tw, float lid_w, float knob_x) {
    Model *b = &m->base;
    m->lid = mp_tex_size(mp_new(b, 0, 0), tw, 64);
    mp_add_box(m->lid, 0.0f, -5.0f, -14.0f, (int)lid_w, 5, 14, 0.0f);
    mp_set_rp(m->lid, 1.0f, 7.0f, 15.0f);
    m->knob = mp_tex_size(mp_new(b, 0, 0), tw, 64);
    mp_add_box(m->knob, -1.0f, -2.0f, -15.0f, 2, 4, 1, 0.0f);
    mp_set_rp(m->knob, knob_x, 7.0f, 15.0f);
    m->below = mp_tex_size(mp_new(b, 0, 19), tw, 64);
    mp_add_box(m->below, 0.0f, 0.0f, 0.0f, (int)lid_w, 10, 14, 0.0f);
    mp_set_rp(m->below, 1.0f, 6.0f, 1.0f);
}

Model *mdl_chest_new(void) {
    ModelChest *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelChest", 64, 32);
    chest_parts(m, 64, 14, 8.0f);
    return &m->base;
}

Model *mdl_large_chest_new(void) {
    ModelChest *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelLargeChest", 64, 32);
    chest_parts(m, 64, 14, 8.0f);        /* super() constructor parts stay in boxList */
    chest_parts(m, 128, 30, 16.0f);
    return &m->base;
}

void mdl_chest_render_all(ModelChest *m) {
    m->knob->rx = m->lid->rx;
    mp_group_begin();
    mp_render(m->lid, 0.0625f);
    mp_render(m->knob, 0.0625f);
    mp_render(m->below, 0.0625f);
    mp_group_end();
}

/* ------------------------------------------------------------------ ModelSign */
Model *mdl_sign_new(void) {
    ModelSign *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelSign", 64, 32);
    m->board = mp_new(&m->base, 0, 0);
    mp_add_box(m->board, -12.0f, -14.0f, -1.0f, 24, 12, 2, 0.0f);
    m->stick = mp_new(&m->base, 0, 14);
    mp_add_box(m->stick, -1.0f, -2.0f, -1.0f, 2, 14, 2, 0.0f);
    return &m->base;
}

void mdl_sign_render(ModelSign *m) {
    mp_group_begin();
    mp_render(m->board, 0.0625f);
    mp_render(m->stick, 0.0625f);
    mp_group_end();
}

/* ------------------------------------------------------------------ ModelBanner */
Model *mdl_banner_new(void) {
    ModelBanner *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelBanner", 64, 64);
    m->slate = mp_new(&m->base, 0, 0);
    mp_add_box(m->slate, -10.0f, 0.0f, -2.0f, 20, 40, 1, 0.0f);
    m->stand = mp_new(&m->base, 44, 0);
    mp_add_box(m->stand, -1.0f, -30.0f, -1.0f, 2, 42, 2, 0.0f);
    m->top = mp_new(&m->base, 0, 42);
    mp_add_box(m->top, -10.0f, -32.0f, -1.0f, 20, 2, 2, 0.0f);
    return &m->base;
}

void mdl_banner_render(ModelBanner *m) {
    m->slate->rpy = -32.0f;
    mp_group_begin();
    mp_render(m->slate, 0.0625f);
    mp_render(m->stand, 0.0625f);
    mp_render(m->top, 0.0625f);
    mp_group_end();
}

/* ------------------------------------------------------------------ ModelSkeletonHead / ModelHumanoidHead */
static void skull_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelSkeletonHead *m = (ModelSkeletonHead *)mm;
    m->head->ry = f4 * (PI_F / 180);
    m->head->rx = f5 * (PI_F / 180);
    if (m->overlay) {
        m->overlay->ry = m->head->ry;
        m->overlay->rx = m->head->rx;
    }
}

static void skull_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelSkeletonHead *m = (ModelSkeletonHead *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->head, f6);
    if (m->overlay) mp_render(m->overlay, f6);
}

static ModelSkeletonHead *skull_construct(const char *name, int u, int v, int tw, int th) {
    ModelSkeletonHead *m = xcalloc(1, sizeof *m);
    model_init(&m->base, name, tw, th);
    m->head = mp_new(&m->base, u, v);
    mp_add_box(m->head, -4.0f, -8.0f, -4.0f, 8, 8, 8, 0.0f);
    mp_set_rp(m->head, 0.0f, 0.0f, 0.0f);
    m->base.render = skull_render;
    m->base.set_angles = skull_set_angles;
    return m;
}

Model *mdl_skeleton_head_new(int u, int v, int tw, int th) {
    return &skull_construct("ModelSkeletonHead", u, v, tw, th)->base;
}

Model *mdl_humanoid_head_new(void) {
    ModelSkeletonHead *m = skull_construct("ModelHumanoidHead", 0, 0, 64, 64);
    m->overlay = mp_new(&m->base, 32, 0);
    mp_add_box(m->overlay, -4.0f, -8.0f, -4.0f, 8, 8, 8, 0.25f);
    mp_set_rp(m->overlay, 0.0f, 0.0f, 0.0f);
    return &m->base;
}

/* ------------------------------------------------------------------ ModelDragonHead */
static void dragon_head_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelDragonHead *m = (ModelDragonHead *)mm;
    m->jaw->rx = (float)(sin((double)(f * PI_F * 0.2f)) + 1.0) * 0.2f;
    m->head->ry = f4 * (PI_F / 180);
    m->head->rx = f5 * (PI_F / 180);
    mb_translate(0.0f, -0.374375f, 0.0f);
    mb_scale(0.75f, 0.75f, 0.75f);
    mp_render(m->head, f6);
}

Model *mdl_dragon_head_new(float f) {
    (void)f;
    ModelDragonHead *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelDragonHead", 256, 256);
    /* ModelRenderer(this, "head") + addBox("part", ...) with the setTextureOffset("head.part") table */
    m->head = mp_new(b, 0, 0);
    mp_add_box(mp_tex_offset(m->head, 176, 44), -6.0f, -1.0f, -24.0f, 12, 5, 16, 0.0f);   /* upperlip */
    mp_add_box(mp_tex_offset(m->head, 112, 30), -8.0f, -8.0f, -10.0f, 16, 16, 16, 0.0f);  /* upperhead */
    m->head->mirror = 1;
    mp_add_box(mp_tex_offset(m->head, 0, 0), -5.0f, -12.0f, -4.0f, 2, 4, 6, 0.0f);        /* scale */
    mp_add_box(mp_tex_offset(m->head, 112, 0), -5.0f, -3.0f, -22.0f, 2, 2, 4, 0.0f);      /* nostril */
    m->head->mirror = 0;
    mp_add_box(mp_tex_offset(m->head, 0, 0), 3.0f, -12.0f, -4.0f, 2, 4, 6, 0.0f);
    mp_add_box(mp_tex_offset(m->head, 112, 0), 3.0f, -3.0f, -22.0f, 2, 2, 4, 0.0f);
    m->jaw = mp_new(b, 0, 0);
    mp_set_rp(m->jaw, 0.0f, 4.0f, -8.0f);
    mp_add_box(mp_tex_offset(m->jaw, 176, 65), -6.0f, 0.0f, -16.0f, 12, 4, 16, 0.0f);     /* jaw */
    mp_add_child(m->head, m->jaw);
    b->render = dragon_head_render;
    return b;
}

/* ------------------------------------------------------------------ ModelBook */
static void book_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBook *m = (ModelBook *)mm;
    float f7 = (mh_sin(f * 0.02f) * 0.1f + 1.25f) * f4;
    m->cover_right->ry = PI_F + f7;
    m->cover_left->ry = -f7;
    m->pages_right->ry = f7;
    m->pages_left->ry = -f7;
    m->flipping_page_right->ry = f7 - f7 * 2.0f * f2;
    m->flipping_page_left->ry = f7 - f7 * 2.0f * f3;
    m->pages_right->rpx = mh_sin(f7);
    m->pages_left->rpx = mh_sin(f7);
    m->flipping_page_right->rpx = mh_sin(f7);
    m->flipping_page_left->rpx = mh_sin(f7);
}

static void book_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBook *m = (ModelBook *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_render(m->cover_right, f6);
    mp_render(m->cover_left, f6);
    mp_render(m->book_spine, f6);
    mp_render(m->pages_right, f6);
    mp_render(m->pages_left, f6);
    mp_render(m->flipping_page_right, f6);
    mp_render(m->flipping_page_left, f6);
}

Model *mdl_book_new(void) {
    ModelBook *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelBook", 64, 32);
    /* field initializers run first (coverRight, coverLeft, bookSpine), then the constructor body */
    m->cover_right = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 0, 0), -6.0f, -5.0f, 0.0f, 6, 10, 0, 0.0f);
    m->cover_left = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 16, 0), 0.0f, -5.0f, 0.0f, 6, 10, 0, 0.0f);
    m->book_spine = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 12, 0), -1.0f, -5.0f, 0.0f, 2, 10, 0, 0.0f);
    m->pages_right = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 0, 10), 0.0f, -4.0f, -0.99f, 5, 8, 1, 0.0f);
    m->pages_left = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 12, 10), 0.0f, -4.0f, -0.01f, 5, 8, 1, 0.0f);
    m->flipping_page_right = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 24, 10), 0.0f, -4.0f, 0.0f, 5, 8, 0, 0.0f);
    m->flipping_page_left = mp_add_box(mp_tex_offset(mp_new(b, 0, 0), 24, 10), 0.0f, -4.0f, 0.0f, 5, 8, 0, 0.0f);
    mp_set_rp(m->cover_right, 0.0f, 0.0f, -1.0f);
    mp_set_rp(m->cover_left, 0.0f, 0.0f, 1.0f);
    m->book_spine->ry = 1.5707964f;
    b->render = book_render;
    b->set_angles = book_set_angles;
    return b;
}

/* ------------------------------------------------------------------ ModelShield */
Model *mdl_shield_new(void) {
    ModelShield *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelShield", 64, 64);
    m->plate = mp_new(&m->base, 0, 0);
    mp_add_box(m->plate, -6.0f, -11.0f, -2.0f, 12, 22, 1, 0.0f);
    m->handle = mp_new(&m->base, 26, 0);
    mp_add_box(m->handle, -1.0f, -3.0f, -1.0f, 2, 6, 6, 0.0f);
    return &m->base;
}

void mdl_shield_render(ModelShield *m) {
    mp_group_begin();
    mp_render(m->plate, 0.0625f);
    mp_render(m->handle, 0.0625f);
    mp_group_end();
}

/* ------------------------------------------------------------------ ModelBed (model version 51) */
Model *mdl_bed_new(void) {
    ModelBed *m = xcalloc(1, sizeof *m);
    Model *b = &m->base;
    model_init(b, "ModelBed", 64, 64);
    m->head_piece = mp_new(b, 0, 0);
    mp_add_box(m->head_piece, 0.0f, 0.0f, 0.0f, 16, 16, 6, 0.0f);
    m->foot_piece = mp_new(b, 0, 22);
    mp_add_box(m->foot_piece, 0.0f, 0.0f, 0.0f, 16, 16, 6, 0.0f);
    m->legs[0] = mp_new(b, 50, 0);
    m->legs[1] = mp_new(b, 50, 6);
    m->legs[2] = mp_new(b, 50, 12);
    m->legs[3] = mp_new(b, 50, 18);
    mp_add_box(m->legs[0], 0.0f, 6.0f, -16.0f, 3, 3, 3, 0.0f);
    mp_add_box(m->legs[1], 0.0f, 6.0f, 0.0f, 3, 3, 3, 0.0f);
    mp_add_box(m->legs[2], -16.0f, 6.0f, -16.0f, 3, 3, 3, 0.0f);
    mp_add_box(m->legs[3], -16.0f, 6.0f, 0.0f, 3, 3, 3, 0.0f);
    for (int i = 0; i < 4; i++) m->legs[i]->rx = 1.5707964f;
    m->legs[0]->rz = 0.0f;
    m->legs[1]->rz = 1.5707964f;
    m->legs[2]->rz = 4.712389f;
    m->legs[3]->rz = PI_F;
    return b;
}

void mdl_bed_render(ModelBed *m) {
    mp_group_begin();
    mp_render(m->head_piece, 0.0625f);
    mp_render(m->foot_piece, 0.0625f);
    for (int i = 0; i < 4; i++) mp_render(m->legs[i], 0.0625f);
    mp_group_end();
}

void mdl_bed_prepare_piece(ModelBed *m, int head) {
    m->head_piece->show = (unsigned char)(head != 0);
    m->foot_piece->show = (unsigned char)(head == 0);
    m->legs[0]->show = (unsigned char)(head == 0);
    m->legs[1]->show = (unsigned char)(head != 0);
    m->legs[2]->show = (unsigned char)(head == 0);
    m->legs[3]->show = (unsigned char)(head != 0);
}

/* ------------------------------------------------------------------ registry */
static Model *mk_chest(void) { return mdl_chest_new(); }
static Model *mk_large_chest(void) { return mdl_large_chest_new(); }
static Model *mk_sign(void) { return mdl_sign_new(); }
static Model *mk_banner(void) { return mdl_banner_new(); }
static Model *mk_skull_mob(void) { return mdl_skeleton_head_new(0, 0, 64, 32); }
static Model *mk_skull_default(void) { return mdl_skeleton_head_new(0, 35, 64, 64); }
static Model *mk_humanoid_head(void) { return mdl_humanoid_head_new(); }
static Model *mk_dragon_head(void) { return mdl_dragon_head_new(0.0f); }
static Model *mk_book(void) { return mdl_book_new(); }
static Model *mk_shield(void) { return mdl_shield_new(); }
static Model *mk_bed(void) { return mdl_bed_new(); }

/* expect_parts = ModelRenderers in boxList, expect_boxes = addBox calls, texture = ModelBase textureWidth/Height */
static const ModelInfo TILE_MODELS[] = {
    {"ModelChest", mk_chest, 3, 3, 64, 32},
    {"ModelLargeChest", mk_large_chest, 6, 6, 64, 32},       /* ModelChest() parts + 3 replacements */
    {"ModelSign", mk_sign, 2, 2, 64, 32},
    {"ModelBanner", mk_banner, 3, 3, 64, 64},
    {"ModelSkeletonHead", mk_skull_mob, 1, 1, 64, 32},        /* new ModelSkeletonHead(0, 0, 64, 32) (skull renderer) */
    {"ModelSkeletonHead_64", mk_skull_default, 1, 1, 64, 64}, /* new ModelSkeletonHead() = (0, 35, 64, 64) */
    {"ModelHumanoidHead", mk_humanoid_head, 2, 2, 64, 64},
    {"ModelDragonHead", mk_dragon_head, 2, 7, 256, 256},
    {"ModelBook", mk_book, 7, 7, 64, 32},
    {"ModelShield", mk_shield, 2, 2, 64, 64},
    {"ModelBed", mk_bed, 6, 6, 64, 64},
};

void model_entity_register_tile(void) {
    model_register_table(TILE_MODELS, (int)(sizeof TILE_MODELS / sizeof TILE_MODELS[0]));
}
