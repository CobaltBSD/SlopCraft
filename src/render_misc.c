/* render_misc.c - renderers for non-mob entities (net.minecraft.client.renderer.entity, 1.12.2):
 * RenderArrow/TippedArrow/SpectralArrow, RenderSnowball family (+RenderPotion), RenderFireball, RenderDragonFireball,
 * RenderWitherSkull, RenderShulkerBullet, RenderLlamaSpit, RenderXPOrb, RenderPainting, RenderItemFrame, RenderBoat,
 * RenderMinecart/TntMinecart/MinecartMobSpawner, RenderArmorStand, RenderLightningBolt, RenderLeashKnot,
 * RenderEnderCrystal, RenderEvokerFangs, RenderFish, RenderAreaEffectCloud. GL 1.1 fixed function. */
#include "render_mobs.h"
#include "maps.h"
#include "model_entity_misc.h"
#include "render_tile.h"
#include "model_entity_tile.h"
#include "options.h"
#include "model.h"
#include "world.h"
#include "blocks_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

void render_item_stack_builtin(const ItemStack *st, int transform_slot) __attribute__((weak));
void render_tile_skull(float x, float y, float z, int facing, float rotation, int skull_type, const Nbt *owner, float anim) __attribute__((weak));
void render_map_in_frame(World *w, const ItemStack *map);   /* render_map.c */

#define PI_F ((float)M_PI)

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static float rot_lerp(float f, float f2, float f3) {
    float f4 = f2 - f;
    while (f4 < -180.0f) f4 += 360.0f;
    while (f4 >= 180.0f) f4 -= 360.0f;
    return f + f3 * f4;
}

static void reg_simple(const char *type, void (*fn)(Entity *, double, double, double, float, float), float shadow, float opaque) {
    EntityRenderDef d = {0};
    d.type = type;
    d.do_render = fn;
    d.shadow_size = shadow;
    d.shadow_opaque = opaque;
    render_register(&d);
}

/* billboard used by RenderFireball / RenderXPOrb / RenderFish / RenderDragonFireball */
static void billboard_rotate(void) {
    glRotatef(180.0f - g_rm.player_view_y, 0.0f, 1.0f, 0.0f);
    glRotatef((float)(g_options.third_person_view == 2 ? -1 : 1) * -g_rm.player_view_x, 1.0f, 0.0f, 0.0f);
}

static void bind_atlas(void) { glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture); }

/* ================================================================== RenderArrow */
static void arrow_render(Entity *e, double d, double d2, double d3, float yaw, float f2) {
    const char *type = ent_type(e);
    if (!strcmp(type, "minecraft:spectral_arrow") || ent_int(e, "arrow.spectral", 0)) rm_bind("textures/entity/projectiles/spectral_arrow.png");
    else if (ent_int(e, "arrow.color", -1) > 0) rm_bind("textures/entity/projectiles/tipped_arrow.png");
    else rm_bind("textures/entity/projectiles/arrow.png");
    (void)yaw;
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPushMatrix();
    glDisable(GL_LIGHTING);
    glTranslatef((float)d, (float)d2, (float)d3);
    glRotatef(e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * f2 - 90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f2, 0.0f, 0.0f, 1.0f);
    float f12 = (float)ent_int(e, "arrow.shake", 0) - f2;
    if (f12 > 0.0f) glRotatef(-mh_sin(f12 * 3.0f) * f12, 0.0f, 0.0f, 1.0f);
    glRotatef(45.0f, 1.0f, 0.0f, 0.0f);
    glScalef(0.05625f, 0.05625f, 0.05625f);
    glTranslatef(-4.0f, 0.0f, 0.0f);
    glNormal3f(0.05625f, 0.0f, 0.0f);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.15625f); glVertex3f(-7.0f, -2.0f, -2.0f);
    glTexCoord2f(0.15625f, 0.15625f); glVertex3f(-7.0f, -2.0f, 2.0f);
    glTexCoord2f(0.15625f, 0.3125f); glVertex3f(-7.0f, 2.0f, 2.0f);
    glTexCoord2f(0.0f, 0.3125f); glVertex3f(-7.0f, 2.0f, -2.0f);
    glEnd();
    glNormal3f(-0.05625f, 0.0f, 0.0f);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.15625f); glVertex3f(-7.0f, 2.0f, -2.0f);
    glTexCoord2f(0.15625f, 0.15625f); glVertex3f(-7.0f, 2.0f, 2.0f);
    glTexCoord2f(0.15625f, 0.3125f); glVertex3f(-7.0f, -2.0f, 2.0f);
    glTexCoord2f(0.0f, 0.3125f); glVertex3f(-7.0f, -2.0f, -2.0f);
    glEnd();
    for (int i = 0; i < 4; i++) {
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glNormal3f(0.0f, 0.0f, 0.05625f);
        glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex3f(-8.0f, -2.0f, 0.0f);
        glTexCoord2f(0.5f, 0.0f); glVertex3f(8.0f, -2.0f, 0.0f);
        glTexCoord2f(0.5f, 0.15625f); glVertex3f(8.0f, 2.0f, 0.0f);
        glTexCoord2f(0.0f, 0.15625f); glVertex3f(-8.0f, 2.0f, 0.0f);
        glEnd();
    }
    glEnable(GL_LIGHTING);
    glPopMatrix();
}

/* ================================================================== RenderSnowball / RenderPotion */
static const ItemStack *thrown_stack(Entity *e, int def_id, int def_damage, ItemStack *tmp) {
    const ItemStack *s = ent_display_item(e);
    if (!stack_empty(s)) return s;
    int id = ent_int(e, "thrown.item_id", def_id);
    if (id <= 0) id = def_id;
    tmp->id = (int16_t)id;
    tmp->count = 1;
    tmp->damage = (int16_t)ent_int(e, "thrown.item_damage", def_damage);
    tmp->tag = NULL;
    return tmp;
}

static void snowball_render_item(Entity *e, double d, double d2, double d3, int item_id, int damage) {
    ItemStack tmp = {0, 0, 0, NULL, 0, 0};
    const ItemStack *st = thrown_stack(e, item_id, damage, &tmp);
    glPushMatrix();
    glTranslatef((float)d, (float)d2, (float)d3);
    glRotatef(-g_rm.player_view_y, 0.0f, 1.0f, 0.0f);
    glRotatef((float)(g_options.third_person_view == 2 ? -1 : 1) * g_rm.player_view_x, 1.0f, 0.0f, 0.0f);
    glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
    bind_atlas();
    rm_render_item(e, st, XFS_GROUND, 0);
    glPopMatrix();
}

/* Items: SNOWBALL 332, EGG 344, ENDER_PEARL 368, ENDER_EYE 381, EXPERIENCE_BOTTLE 384, FIREWORKS 401, SPLASH_POTION 438 */
static void snowball_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 332, 0); }
static void egg_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 344, 0); }
static void pearl_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 368, 0); }
static void eye_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 381, 0); }
static void xp_bottle_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 384, 0); }
static void potion_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 438, 0); }
static void fireworks_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; snowball_render_item(e, d, d2, d3, 401, 0); }

/* ================================================================== RenderFireball / RenderDragonFireball */
static void fireball_quad(float u0, float u1, float v0, float v1) {
    glBegin(GL_QUADS);
    glNormal3f(0.0f, 1.0f, 0.0f);
    glTexCoord2f(u0, v1); glVertex3f(-0.5f, -0.25f, 0.0f);
    glTexCoord2f(u1, v1); glVertex3f(0.5f, -0.25f, 0.0f);
    glTexCoord2f(u1, v0); glVertex3f(0.5f, 0.75f, 0.0f);
    glTexCoord2f(u0, v0); glVertex3f(-0.5f, 0.75f, 0.0f);
    glEnd();
}

static void fireball_do(Entity *e, double d, double d2, double d3, float scale) {
    (void)e;
    const BakedModel *m = models_get_item(385, 0);   /* Items.FIRE_CHARGE particle icon (items/fireball) */
    const Sprite *sp = m ? models_sprite(m->particle_sprite) : NULL;
    if (!sp) { int si = models_find_sprite("items/fireball"); sp = si >= 0 ? models_sprite(si) : NULL; }
    if (!sp) return;
    glPushMatrix();
    bind_atlas();
    glTranslatef((float)d, (float)d2, (float)d3);
    glScalef(scale, scale, scale);
    billboard_rotate();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    fireball_quad(sp->u0, sp->u1, sp->v0, sp->v1);
    glPopMatrix();
}

static void fireball_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; fireball_do(e, d, d2, d3, 2.0f); }
static void small_fireball_render(Entity *e, double d, double d2, double d3, float f, float p) { (void)f; (void)p; fireball_do(e, d, d2, d3, 0.5f); }

static void dragon_fireball_render(Entity *e, double d, double d2, double d3, float f, float p) {
    (void)e; (void)f; (void)p;
    glPushMatrix();
    rm_bind("textures/entity/enderdragon/dragon_fireball.png");
    glTranslatef((float)d, (float)d2, (float)d3);
    glScalef(2.0f, 2.0f, 2.0f);
    billboard_rotate();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    fireball_quad(0.0f, 1.0f, 0.0f, 1.0f);
    glPopMatrix();
}

/* ================================================================== RenderWitherSkull */
static void wither_skull_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    /* RenderWitherSkull's own new ModelSkeletonHead(): texture offset (0, 35) on a 64x64 texture, not the skull
     * block renderer's (0, 0, 64x32) */
    static Model *m;
    if (!m) m = mdl_skeleton_head_new(0, 35, 64, 64);
    if (!m) return;
    glPushMatrix();
    glDisable(GL_CULL_FACE);
    float f3 = rot_lerp(e->prevRotationYaw, e->rotationYaw, f2);
    float f4 = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f2;
    glTranslatef((float)d, (float)d2, (float)d3);
    glScalef(-1.0f, -1.0f, 1.0f);
    glEnable(GL_ALPHA_TEST);
    int inv = ent_int(e, "wither_skull.invulnerable", 0);
    rm_bind(inv ? "textures/entity/wither/wither_invulnerable.png" : "textures/entity/wither/wither.png");
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(m, e, 0.0f, 0.0f, 0.0f, f3, f4, 0.0625f);
    glEnable(GL_CULL_FACE);
    glPopMatrix();
}

/* ================================================================== RenderShulkerBullet */
static Model *g_shulker_bullet;

static void shulker_bullet_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    if (!g_shulker_bullet) return;
    glPushMatrix();
    float f3 = rot_lerp(e->prevRotationYaw, e->rotationYaw, f2);
    float f4 = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f2;
    float f5 = (float)e->ticksExisted + f2;
    glTranslatef((float)d, (float)d2 + 0.15f, (float)d3);
    glRotatef(mh_sin(f5 * 0.1f) * 180.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(mh_cos(f5 * 0.1f) * 180.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(mh_sin(f5 * 0.15f) * 360.0f, 0.0f, 0.0f, 1.0f);
    glScalef(-1.0f, -1.0f, 1.0f);
    rm_bind("textures/entity/shulker/spark.png");
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_shulker_bullet, e, 0.0f, 0.0f, 0.0f, f3, f4, 0.03125f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    rm_color(1.0f, 1.0f, 1.0f, 0.5f);
    glScalef(1.5f, 1.5f, 1.5f);
    model_render(g_shulker_bullet, e, 0.0f, 0.0f, 0.0f, f3, f4, 0.03125f);
    glDisable(GL_BLEND);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

/* ================================================================== RenderLlamaSpit */
static Model *g_llama_spit;

static void llama_spit_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    if (!g_llama_spit) return;
    glPushMatrix();
    glTranslatef((float)d, (float)d2 + 0.15f, (float)d3);
    glRotatef(e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * f2 - 90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f2, 0.0f, 0.0f, 1.0f);
    rm_bind("textures/entity/llama/spit.png");
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_llama_spit, e, f2, 0.0f, -0.1f, 0.0f, 0.0f, 0.0625f);
    glPopMatrix();
}

/* ================================================================== RenderXPOrb */
/* EntityXPOrb.getTextureByXP */
static int xp_icon_for_value(int v) {
    static const int T[] = {2477, 1237, 617, 307, 149, 73, 37, 17, 7, 3};
    for (int i = 0; i < 10; i++) if (v >= T[i]) return 10 - i;
    return 0;
}

static void xp_orb_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    glPushMatrix();
    glTranslatef((float)d, (float)d2, (float)d3);
    rm_bind("textures/entity/experience_orb.png");
    int n = ent_int(e, "xp_orb.icon", -1);
    if (n < 0) n = xp_icon_for_value(ent_int(e, "xp_orb.value", 1));
    n = clampi(n, 0, 10);
    float f3 = (float)(n % 4 * 16 + 0) / 64.0f;
    float f4 = (float)(n % 4 * 16 + 16) / 64.0f;
    float f5 = (float)(n / 4 * 16 + 0) / 64.0f;
    float f6 = (float)(n / 4 * 16 + 16) / 64.0f;
    /* EntityXPOrb.getBrightnessForRender: block light + 0.5 * 15 * 16, capped at 240 */
    int packed = rm_entity_light(e);
    int j = (packed & 255) + 120;
    if (j > 240) j = 240;
    rm_set_light_packed(j | (packed >> 16 & 255) << 16);
    float f11 = ((float)ent_int(e, "xp_orb.age", e->ticksExisted) + f2) / 2.0f;
    int r = (int)((mh_sin(f11 + 0.0f) + 1.0f) * 0.5f * 255.0f);
    int b = (int)((mh_sin(f11 + 4.1887903f) + 1.0f) * 0.1f * 255.0f);
    glTranslatef(0.0f, 0.1f, 0.0f);
    billboard_rotate();
    glScalef(0.3f, 0.3f, 0.3f);
    rm_color((float)r / 255.0f, 1.0f, (float)b / 255.0f, 128.0f / 255.0f);
    glBegin(GL_QUADS);
    glNormal3f(0.0f, 1.0f, 0.0f);
    glTexCoord2f(f3, f6); glVertex3f(-0.5f, -0.25f, 0.0f);
    glTexCoord2f(f4, f6); glVertex3f(0.5f, -0.25f, 0.0f);
    glTexCoord2f(f4, f5); glVertex3f(0.5f, 0.75f, 0.0f);
    glTexCoord2f(f3, f5); glVertex3f(-0.5f, 0.75f, 0.0f);
    glEnd();
    glDisable(GL_BLEND);
    rm_set_light_packed(packed);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

/* ================================================================== hanging entities */
static const int FACE_XOFF[6] = {0, 0, 0, 0, -1, 1};
static const int FACE_ZOFF[6] = {0, 0, -1, 1, 0, 0};

/* EntityHanging.facingDirection: "hanging.facing" (Facing) or EnumFacing.byHorizontalIndex(yaw / 90) */
static int hanging_facing(Entity *e) {
    int f = ent_int(e, "hanging.facing", -1);
    if (f >= FACE_NORTH && f <= FACE_EAST) return f;
    static const int H[4] = {FACE_SOUTH, FACE_WEST, FACE_NORTH, FACE_EAST};
    return H[floor_i((double)e->rotationYaw / 90.0 + 0.5) & 3];
}

typedef struct { const char *name; int w, h, u, v; } PaintingArt;
static const PaintingArt ARTS[] = {
    {"Kebab", 16, 16, 0, 0}, {"Aztec", 16, 16, 16, 0}, {"Alban", 16, 16, 32, 0}, {"Aztec2", 16, 16, 48, 0},
    {"Bomb", 16, 16, 64, 0}, {"Plant", 16, 16, 80, 0}, {"Wasteland", 16, 16, 96, 0}, {"Pool", 32, 16, 0, 32},
    {"Courbet", 32, 16, 32, 32}, {"Sea", 32, 16, 64, 32}, {"Sunset", 32, 16, 96, 32}, {"Creebet", 32, 16, 128, 32},
    {"Wanderer", 16, 32, 0, 64}, {"Graham", 16, 32, 16, 64}, {"Match", 32, 32, 0, 128}, {"Bust", 32, 32, 32, 128},
    {"Stage", 32, 32, 64, 128}, {"Void", 32, 32, 96, 128}, {"SkullAndRoses", 32, 32, 128, 128},
    {"Wither", 32, 32, 160, 128}, {"Fighters", 64, 32, 0, 96}, {"Pointer", 64, 64, 0, 192},
    {"Pigscene", 64, 64, 64, 192}, {"BurningSkull", 64, 64, 128, 192}, {"Skeleton", 64, 48, 192, 64},
    {"DonkeyKong", 64, 48, 192, 112},
};

static const PaintingArt *painting_art(Entity *e) {
    const char *name = ent_string(e, "painting.art");
    if (name)
        for (size_t i = 0; i < sizeof ARTS / sizeof ARTS[0]; i++)
            if (!strcmp(ARTS[i].name, name)) return &ARTS[i];
    return &ARTS[0];
}

/* RenderPainting.setLightmap */
static void painting_light(Entity *e, int facing, float f, float f2) {
    World *w = g_rm.world ? g_rm.world : e->world;
    int n = floor_i(e->posX), n2 = floor_i(e->posY + (double)(f2 / 16.0f)), n3 = floor_i(e->posZ);
    if (facing == FACE_NORTH) n = floor_i(e->posX + (double)(f / 16.0f));
    if (facing == FACE_WEST) n3 = floor_i(e->posZ - (double)(f / 16.0f));
    if (facing == FACE_SOUTH) n = floor_i(e->posX - (double)(f / 16.0f));
    if (facing == FACE_EAST) n3 = floor_i(e->posZ + (double)(f / 16.0f));
    if (w && world_is_chunk_loaded(w, n >> 4, n3 >> 4)) rm_set_light_packed(world_get_combined_light(w, n, n2, n3, 0));
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

static void pv(float x, float y, float z, float u, float v) { glTexCoord2f(u, v); glVertex3f(x, y, z); }

static void painting_render(Entity *e, double d, double d2, double d3, float yaw, float partial) {
    (void)partial;
    const PaintingArt *art = painting_art(e);
    int facing = hanging_facing(e);
    int packed = rm_entity_light(e);
    glPushMatrix();
    glTranslated(d, d2, d3);
    glRotatef(180.0f - yaw, 0.0f, 1.0f, 0.0f);
    rm_bind("textures/painting/paintings_kristoffer_zetterstrand.png");
    glScalef(0.0625f, 0.0625f, 0.0625f);
    int n = art->w, n2 = art->h, n3 = art->u, n4 = art->v;
    float f = (float)(-n) / 2.0f, f2 = (float)(-n2) / 2.0f;
    for (int i = 0; i < n / 16; i++) {
        for (int j = 0; j < n2 / 16; j++) {
            float f16 = f + (float)((i + 1) * 16), f17 = f + (float)(i * 16);
            float f18 = f2 + (float)((j + 1) * 16), f19 = f2 + (float)(j * 16);
            painting_light(e, facing, (f16 + f17) / 2.0f, (f18 + f19) / 2.0f);
            float f20 = (float)(n3 + n - i * 16) / 256.0f, f21 = (float)(n3 + n - (i + 1) * 16) / 256.0f;
            float f22 = (float)(n4 + n2 - j * 16) / 256.0f, f23 = (float)(n4 + n2 - (j + 1) * 16) / 256.0f;
            glBegin(GL_QUADS);
            glNormal3f(0.0f, 0.0f, -1.0f);
            pv(f16, f19, -0.5f, f21, f22); pv(f17, f19, -0.5f, f20, f22); pv(f17, f18, -0.5f, f20, f23); pv(f16, f18, -0.5f, f21, f23);
            glNormal3f(0.0f, 0.0f, 1.0f);
            pv(f16, f18, 0.5f, 0.75f, 0.0f); pv(f17, f18, 0.5f, 0.8125f, 0.0f); pv(f17, f19, 0.5f, 0.8125f, 0.0625f); pv(f16, f19, 0.5f, 0.75f, 0.0625f);
            glNormal3f(0.0f, 1.0f, 0.0f);
            pv(f16, f18, -0.5f, 0.75f, 0.001953125f); pv(f17, f18, -0.5f, 0.8125f, 0.001953125f); pv(f17, f18, 0.5f, 0.8125f, 0.001953125f); pv(f16, f18, 0.5f, 0.75f, 0.001953125f);
            glNormal3f(0.0f, -1.0f, 0.0f);
            pv(f16, f19, 0.5f, 0.75f, 0.001953125f); pv(f17, f19, 0.5f, 0.8125f, 0.001953125f); pv(f17, f19, -0.5f, 0.8125f, 0.001953125f); pv(f16, f19, -0.5f, 0.75f, 0.001953125f);
            glNormal3f(-1.0f, 0.0f, 0.0f);
            pv(f16, f18, 0.5f, 0.751953125f, 0.0f); pv(f16, f19, 0.5f, 0.751953125f, 0.0625f); pv(f16, f19, -0.5f, 0.751953125f, 0.0625f); pv(f16, f18, -0.5f, 0.751953125f, 0.0f);
            glNormal3f(1.0f, 0.0f, 0.0f);
            pv(f17, f18, -0.5f, 0.751953125f, 0.0f); pv(f17, f19, -0.5f, 0.751953125f, 0.0625f); pv(f17, f19, 0.5f, 0.751953125f, 0.0625f); pv(f17, f18, 0.5f, 0.751953125f, 0.0f);
            glEnd();
        }
    }
    rm_set_light_packed(packed);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

/* ---- block model element drawing (item_frame.json / item_frame_map.json, BlockPart + FaceBakery, no rotation) ---- */
typedef struct { float uv[4]; } FaceUV;
typedef struct { float from[3], to[3]; const FaceUV *faces[6]; } ModelElem;   /* faces by Facing, NULL = absent */

/* EnumFaceDirection vertex tables: index 0 = min, 1 = max per axis; UV of vertex i: (u0|u1, v0|v1) per BlockFaceUV */
static void elem_face(const ModelElem *el, int face) {
    const FaceUV *fu = el->faces[face];
    if (!fu) return;
    static const signed char V[6][4][3] = {
        {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}},   /* DOWN */
        {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},   /* UP */
        {{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}},   /* NORTH */
        {{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}},   /* SOUTH */
        {{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}},   /* WEST */
        {{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}},   /* EAST */
    };
    static const int UI[4] = {0, 0, 2, 2}, VI[4] = {1, 3, 3, 1};
    static const float N[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    glNormal3f(N[face][0], N[face][1], N[face][2]);
    for (int i = 0; i < 4; i++) {
        float x = (V[face][i][0] ? el->to[0] : el->from[0]) / 16.0f;
        float y = (V[face][i][1] ? el->to[1] : el->from[1]) / 16.0f;
        float z = (V[face][i][2] ? el->to[2] : el->from[2]) / 16.0f;
        glTexCoord2f(fu->uv[UI[i]] / 16.0f, fu->uv[VI[i]] / 16.0f);
        glVertex3f(x, y, z);
    }
}

/* item_frame.json */
static const FaceUV IF_BACK = {{3, 3, 13, 13}};
static const FaceUV IF_B_DOWN = {{2, 0, 14, 1}}, IF_B_UP = {{2, 15, 14, 16}}, IF_B_NS = {{2, 13, 14, 14}}, IF_B_W = {{15, 13, 16, 14}}, IF_B_E = {{0, 13, 1, 14}};
static const FaceUV IF_T_NS = {{2, 2, 14, 3}}, IF_T_W = {{15, 2, 16, 3}}, IF_T_E = {{0, 2, 1, 3}};
static const FaceUV IF_L_N = {{13, 3, 14, 13}}, IF_L_S = {{2, 3, 3, 13}}, IF_L_W = {{15, 3, 16, 13}}, IF_L_E = {{0, 3, 1, 13}};
static const ModelElem IF_ELEMS[5] = {
    {{3, 3, 15.5f}, {13, 13, 16}, {NULL, NULL, &IF_BACK, &IF_BACK, NULL, NULL}},
    {{2, 2, 15}, {14, 3, 16}, {&IF_B_DOWN, &IF_B_UP, &IF_B_NS, &IF_B_NS, &IF_B_W, &IF_B_E}},
    {{2, 13, 15}, {14, 14, 16}, {&IF_B_DOWN, &IF_B_UP, &IF_T_NS, &IF_T_NS, &IF_T_W, &IF_T_E}},
    {{2, 3, 15}, {3, 13, 16}, {NULL, NULL, &IF_L_N, &IF_L_S, &IF_L_W, &IF_L_E}},
    {{13, 3, 15}, {14, 13, 16}, {NULL, NULL, &IF_L_S, &IF_L_N, &IF_L_W, &IF_L_E}},
};
/* item_frame_map.json */
static const FaceUV IM_BACK = {{1, 1, 15, 15}};
static const FaceUV IM_B_DOWN = {{0, 0, 16, 1}}, IM_B_UP = {{0, 15, 16, 16}}, IM_B_W = {{15, 15, 16, 16}}, IM_B_E = {{0, 15, 1, 16}};
static const FaceUV IM_T_NS = {{0, 0, 16, 1}}, IM_T_W = {{15, 0, 16, 1}}, IM_T_E = {{0, 0, 1, 1}};
static const FaceUV IM_L_N = {{15, 1, 16, 15}}, IM_L_S = {{0, 1, 1, 15}};
static const ModelElem IM_ELEMS[5] = {
    {{1, 1, 15.001f}, {15, 15, 16}, {NULL, NULL, &IM_BACK, &IM_BACK, NULL, NULL}},
    {{0, 0, 15.001f}, {16, 1, 16}, {&IM_B_DOWN, &IM_B_UP, &IM_B_UP, &IM_B_UP, &IM_B_W, &IM_B_E}},
    {{0, 15, 15.001f}, {16, 16, 16}, {&IM_B_DOWN, &IM_B_UP, &IM_T_NS, &IM_T_NS, &IM_T_W, &IM_T_E}},
    {{0, 1, 15.001f}, {1, 15, 16}, {NULL, NULL, &IM_L_N, &IM_L_S, &IM_L_N, &IM_L_S}},
    {{15, 1, 15.001f}, {16, 15, 16}, {NULL, NULL, &IM_L_S, &IM_L_N, &IM_L_N, &IM_L_S}},
};

static void item_frame_model(int map) {
    const ModelElem *els = map ? IM_ELEMS : IF_ELEMS;
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    rm_bind("textures/blocks/itemframe_background.png");
    glBegin(GL_QUADS);
    for (int f = 0; f < 6; f++) elem_face(&els[0], f);
    glEnd();
    rm_bind("textures/blocks/planks_birch.png");
    glBegin(GL_QUADS);
    for (int i = 1; i < 5; i++)
        for (int f = 0; f < 6; f++) elem_face(&els[i], f);
    glEnd();
}

static void item_frame_render(Entity *e, double d, double d2, double d3, float yaw, float partial) {
    (void)yaw; (void)partial;
    int facing = hanging_facing(e);
    /* EntityHanging.hangingPosition: pos = hang + 0.5 - facing * 0.46875 (item frames have no width offset) */
    int hx = ent_int(e, "hanging.x", floor_i(e->posX + FACE_XOFF[facing] * 0.46875));
    int hy = ent_int(e, "hanging.y", floor_i(e->posY));
    int hz = ent_int(e, "hanging.z", floor_i(e->posZ + FACE_ZOFF[facing] * 0.46875));
    const ItemStack *st = ent_display_item(e);
    int is_map = maps_stack_is_map(st);
    glPushMatrix();
    double d4 = (double)hx - e->posX + d, d5 = (double)hy - e->posY + d2, d6 = (double)hz - e->posZ + d3;
    glTranslated(d4 + 0.5, d5 + 0.5, d6 + 0.5);
    glRotatef(180.0f - e->rotationYaw, 0.0f, 1.0f, 0.0f);
    glPushMatrix();
    glTranslatef(-0.5f, -0.5f, -0.5f);
    item_frame_model(is_map);
    glPopMatrix();
    glTranslatef(0.0f, 0.0f, 0.4375f);
    if (!stack_empty(st)) {
        glPushMatrix();
        int rot = ent_int(e, "item_frame.rotation", 0);
        int n = is_map ? rot % 4 * 2 : rot;
        glRotatef((float)n * 360.0f / 8.0f, 0.0f, 0.0f, 1.0f);
        if (is_map) {
            /* MapItemRenderer.renderMap(mapData, true) (render_map.c); the frame model provides the background */
            glDisable(GL_LIGHTING);
            glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
            glScalef(0.0078125f, 0.0078125f, 0.0078125f);
            glTranslatef(-64.0f, -64.0f, 0.0f);
            glTranslatef(0.0f, 0.0f, -1.0f);
            render_map_in_frame(g_rm.world ? g_rm.world : e->world, st);
            glEnable(GL_LIGHTING);
        } else {
            glScalef(0.5f, 0.5f, 0.5f);
            rm_render_item(e, st, XFS_FIXED, 0);
        }
        glPopMatrix();
    }
    glPopMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

static int item_frame_can_render_name(Entity *e) { (void)e; return 0; }

/* ================================================================== RenderLeashKnot */
static Model *g_leash_knot;

static void leash_knot_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f; (void)f2;
    if (!g_leash_knot) return;
    glPushMatrix();
    glDisable(GL_CULL_FACE);
    glTranslatef((float)d, (float)d2, (float)d3);
    glScalef(-1.0f, -1.0f, 1.0f);
    glEnable(GL_ALPHA_TEST);
    rm_bind("textures/entity/lead_knot.png");
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_leash_knot, e, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0625f);
    glEnable(GL_CULL_FACE);
    glPopMatrix();
}

/* ================================================================== RenderBoat */
static Model *g_boat;

static void boat_setup(Entity *e, double d, double d2, double d3, float f, float f2) {
    glTranslatef((float)d, (float)d2 + 0.375f, (float)d3);
    glRotatef(180.0f - f, 0.0f, 1.0f, 0.0f);
    float f3 = (float)ent_int(e, "boat.time_since_hit", 0) - f2;
    float f4 = ent_float(e, "boat.damage", 0.0f) - f2;
    if (f4 < 0.0f) f4 = 0.0f;
    if (f3 > 0.0f) glRotatef(mh_sin(f3) * f3 * f4 / 10.0f * (float)ent_int(e, "boat.forward_direction", 1), 1.0f, 0.0f, 0.0f);
    glScalef(-1.0f, -1.0f, 1.0f);
}

static void boat_bind(Entity *e) {
    static const char *const TEX[6] = {"textures/entity/boat/boat_oak.png", "textures/entity/boat/boat_spruce.png",
        "textures/entity/boat/boat_birch.png", "textures/entity/boat/boat_jungle.png",
        "textures/entity/boat/boat_acacia.png", "textures/entity/boat/boat_darkoak.png"};
    rm_bind(TEX[clampi(ent_int(e, "boat.type", 0), 0, 5)]);
}

static void boat_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    if (!g_boat) return;
    glPushMatrix();
    boat_setup(e, d, d2, d3, f, f2);
    boat_bind(e);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_boat, e, f2, 0.0f, -0.1f, 0.0f, 0.0f, 0.0625f);
    glPopMatrix();
    /* Render.renderMultipass (RenderGlobal draws it after the entity pass; water is drawn later here too) */
    glPushMatrix();
    boat_setup(e, d, d2, d3, f, f2);
    mdl_boat_render_multipass(g_boat, e, f2, 0.0f, -0.1f, 0.0f, 0.0f, 0.0625f);
    glPopMatrix();
}

/* ================================================================== RenderMinecart */
static Model *g_minecart;

enum { CART_EMPTY, CART_CHEST, CART_FURNACE, CART_TNT, CART_SPAWNER, CART_HOPPER, CART_COMMAND };

static int minecart_type(Entity *e) {
    const char *t = ent_type(e);
    int def = CART_EMPTY;
    if (!strcmp(t, "minecraft:chest_minecart")) def = CART_CHEST;
    else if (!strcmp(t, "minecraft:furnace_minecart")) def = CART_FURNACE;
    else if (!strcmp(t, "minecraft:tnt_minecart")) def = CART_TNT;
    else if (!strcmp(t, "minecraft:spawner_minecart")) def = CART_SPAWNER;
    else if (!strcmp(t, "minecraft:hopper_minecart")) def = CART_HOPPER;
    else if (!strcmp(t, "minecraft:commandblock_minecart")) def = CART_COMMAND;
    return ent_int(e, "minecart.type", def);
}

/* EntityMinecart.getDisplayTile (legacy id/meta) + getDisplayTileOffset */
static int minecart_display(Entity *e, int type, int *offset) {
    int custom = ent_int(e, "minecart.custom_display", 0);
    int legacy = ent_int(e, "minecart.display_state", 0);
    if (custom || legacy != 0) {
        *offset = ent_int(e, "minecart.display_offset", 6);
        return legacy;
    }
    *offset = type == CART_CHEST ? 8 : type == CART_HOPPER ? 1 : 6;
    switch (type) {
    case CART_CHEST: return 54 << 4 | 2;
    case CART_FURNACE: return (ent_int(e, "minecart.powered", 0) ? 62 : 61) << 4 | 2;
    case CART_TNT: return 46 << 4;
    case CART_SPAWNER: return 52 << 4;
    case CART_HOPPER: return 154 << 4;
    case CART_COMMAND: return 137 << 4;
    default: return 0;
    }
}

static const int RAIL_MATRIX[10][2][3] = {
    {{0, 0, -1}, {0, 0, 1}}, {{-1, 0, 0}, {1, 0, 0}}, {{-1, -1, 0}, {1, 0, 0}}, {{-1, 0, 0}, {1, -1, 0}},
    {{0, 0, -1}, {0, -1, 1}}, {{0, -1, -1}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}}, {{0, 0, 1}, {-1, 0, 0}},
    {{0, 0, -1}, {-1, 0, 0}}, {{0, 0, -1}, {1, 0, 0}}};

/* BlockRailBase.isRailBlock + shape metadata (-1 when not a rail) */
static int rail_shape(World *w, int x, int y, int z) {
    if (!w || y < 0 || y > 255 || !world_is_chunk_loaded(w, x >> 4, z >> 4)) return -1;
    int id;
    int meta = block_state_to_legacy(world_get_state(w, x, y, z), &id);
    if (id == 66) return meta <= 9 ? meta : -1;
    if (id == 27 || id == 28 || id == 157) return (meta & 7) <= 5 ? meta & 7 : -1;
    return -1;
}

static int minecart_get_pos(World *w, double d, double d2, double d3, double *out) {
    int n3 = floor_i(d), n2 = floor_i(d2), n = floor_i(d3);
    if (rail_shape(w, n3, n2 - 1, n) >= 0) n2--;
    int s = rail_shape(w, n3, n2, n);
    if (s < 0) return 0;
    const int (*m)[3] = RAIL_MATRIX[s];
    double d5 = (double)n3 + 0.5 + (double)m[0][0] * 0.5, d6 = (double)n2 + 0.0625 + (double)m[0][1] * 0.5, d7 = (double)n + 0.5 + (double)m[0][2] * 0.5;
    double d8 = (double)n3 + 0.5 + (double)m[1][0] * 0.5, d9 = (double)n2 + 0.0625 + (double)m[1][1] * 0.5, d10 = (double)n + 0.5 + (double)m[1][2] * 0.5;
    double d11 = d8 - d5, d12 = (d9 - d6) * 2.0, d13 = d10 - d7, d4;
    if (d11 == 0.0) d4 = d3 - (double)n;
    else if (d13 == 0.0) d4 = d - (double)n3;
    else d4 = ((d - d5) * d11 + (d3 - d7) * d13) * 2.0;
    d = d5 + d11 * d4;
    d2 = d6 + d12 * d4;
    d3 = d7 + d13 * d4;
    if (d12 < 0.0) d2 += 1.0;
    if (d12 > 0.0) d2 += 0.5;
    out[0] = d; out[1] = d2; out[2] = d3;
    return 1;
}

static int minecart_get_pos_offset(World *w, double d, double d2, double d3, double d4, double *out) {
    int n3 = floor_i(d), n2 = floor_i(d2), n = floor_i(d3);
    if (rail_shape(w, n3, n2 - 1, n) >= 0) n2--;
    int s = rail_shape(w, n3, n2, n);
    if (s < 0) return 0;
    d2 = n2;
    if (s >= 2 && s <= 5) d2 = n2 + 1;
    const int (*m)[3] = RAIL_MATRIX[s];
    double d5 = m[1][0] - m[0][0], d6 = m[1][2] - m[0][2];
    double d7 = sqrt(d5 * d5 + d6 * d6);
    d5 /= d7; d6 /= d7;
    d += d5 * d4;
    d3 += d6 * d4;
    if (m[0][1] != 0 && floor_i(d) - n3 == m[0][0] && floor_i(d3) - n == m[0][2]) d2 += (double)m[0][1];
    else if (m[1][1] != 0 && floor_i(d) - n3 == m[1][0] && floor_i(d3) - n == m[1][2]) d2 += (double)m[1][1];
    return minecart_get_pos(w, d, d2, d3, out);
}

/* BlockRendererDispatcher.renderBlockBrightness (MODEL: rotate 90 + baked quads; ENTITYBLOCK_ANIMATED: chest item) */
void render_block_brightness_state(BState st, int packed_light, float alpha);
static void render_block_brightness(BState st, int packed_light, float alpha) { render_block_brightness_state(st, packed_light, alpha); }

void render_block_brightness_state(BState st, int packed_light, float alpha) {
    const Block *b = bs_block(st);
    int rt = b->cls->render_type(b, st);
    glPushMatrix();
    glRotatef(90.0f, 0.0f, 1.0f, 0.0f);
    if (rt == RENDER_MODEL) {
        bind_atlas();
        glDisable(GL_LIGHTING);
        blockrender_model_immediate(st, NULL, 0, 0, 0, packed_light, NULL, alpha);
        glEnable(GL_LIGHTING);
    } else if (rt != RENDER_INVISIBLE && render_item_stack_builtin) {
        ItemStack s = stack_make(BS_ID(st), 1, 0);
        rm_color(1.0f, 1.0f, 1.0f, 1.0f);
        render_item_stack_builtin(&s, XFS_FIXED);
    }
    glPopMatrix();
}

static void minecart_contents(Entity *e, int type, float partial, BState st, int light) {
    int fuse = type == CART_TNT ? ent_int(e, "minecart.fuse", -1) : -1;
    glPushMatrix();
    if (type == CART_TNT && fuse > -1 && (float)fuse - partial + 1.0f < 10.0f) {
        float f2 = clampf(1.0f - ((float)fuse - partial + 1.0f) / 10.0f, 0.0f, 1.0f);
        f2 *= f2;
        f2 *= f2;
        float f3 = 1.0f + f2 * 0.3f;
        glScalef(f3, f3, f3);
    }
    render_block_brightness(st, light, 1.0f);
    if (type == CART_TNT && fuse > -1 && fuse / 5 % 2 == 0) {
        float a = (1.0f - ((float)fuse - partial + 1.0f) / 100.0f) * 0.8f;
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_LIGHTING);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_DST_ALPHA);
        glColor4f(1.0f, 1.0f, 1.0f, a);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-3.0f, -3.0f);
        render_block_brightness(block_by_id(46)->default_state, -1, a);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);
        glEnable(GL_LIGHTING);
        glEnable(GL_TEXTURE_2D);
    }
    glPopMatrix();
}

static void minecart_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    if (!g_minecart) return;
    World *w = g_rm.world ? g_rm.world : e->world;
    glPushMatrix();
    rm_bind("textures/entity/minecart.png");
    uint64_t l = (uint64_t)(int64_t)e->id * 493286711ULL;
    l = l * l * 4392167121ULL + l * 98761ULL;
    float f3 = (((float)((int64_t)l >> 16 & 7) + 0.5f) / 8.0f - 0.5f) * 0.004f;
    float f4 = (((float)((int64_t)l >> 20 & 7) + 0.5f) / 8.0f - 0.5f) * 0.004f;
    float f5 = (((float)((int64_t)l >> 24 & 7) + 0.5f) / 8.0f - 0.5f) * 0.004f;
    glTranslatef(f3, f4, f5);
    double d4 = e->lastTickPosX + (e->posX - e->lastTickPosX) * (double)f2;
    double d5 = e->lastTickPosY + (e->posY - e->lastTickPosY) * (double)f2;
    double d6 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * (double)f2;
    float f6 = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * f2;
    double v[3], a[3], b[3];
    if (minecart_get_pos(w, d4, d5, d6, v)) {
        if (!minecart_get_pos_offset(w, d4, d5, d6, 0.3, a)) memcpy(a, v, sizeof a);
        if (!minecart_get_pos_offset(w, d4, d5, d6, -0.3, b)) memcpy(b, v, sizeof b);
        d += v[0] - d4;
        d2 += (a[1] + b[1]) / 2.0 - d5;
        d3 += v[2] - d6;
        double dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
        double len = sqrt(dx * dx + dy * dy + dz * dz);
        if (len != 0.0) {
            dx /= len; dy /= len; dz /= len;
            f = (float)(atan2(dz, dx) * 180.0 / M_PI);
            f6 = (float)(atan(dy) * 73.0);
        }
    }
    glTranslatef((float)d, (float)d2 + 0.375f, (float)d3);
    glRotatef(180.0f - f, 0.0f, 1.0f, 0.0f);
    glRotatef(-f6, 0.0f, 0.0f, 1.0f);
    float f7 = (float)ent_int(e, "minecart.rolling_amplitude", 0) - f2;
    float f8 = ent_float(e, "minecart.damage", 0.0f) - f2;
    if (f8 < 0.0f) f8 = 0.0f;
    if (f7 > 0.0f) glRotatef(mh_sin(f7) * f7 * f8 / 10.0f * (float)ent_int(e, "minecart.rolling_direction", 1), 1.0f, 0.0f, 0.0f);
    int type = minecart_type(e);
    int offset = 6;
    int legacy = minecart_display(e, type, &offset);
    BState st = legacy ? block_state_from_legacy(legacy >> 4 & 4095, legacy & 15) : BS_AIR;
    const Block *blk = bs_block(st);
    if (legacy && blk->cls->render_type(blk, st) != RENDER_INVISIBLE) {
        glPushMatrix();
        glScalef(0.75f, 0.75f, 0.75f);
        glTranslatef(-0.5f, (float)(offset - 8) / 16.0f, 0.5f);
        minecart_contents(e, type, f2, st, rm_entity_light(e));
        glPopMatrix();
        rm_color(1.0f, 1.0f, 1.0f, 1.0f);
        rm_bind("textures/entity/minecart.png");
    }
    glScalef(-1.0f, -1.0f, 1.0f);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_minecart, e, 0.0f, 0.0f, -0.1f, 0.0f, 0.0f, 0.0625f);
    glPopMatrix();
}

/* ================================================================== RenderArmorStand */
static void armor_stand_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)partial;
    /* RenderLivingBase: mainModel.isChild = entity.isChild() (EntityArmorStand.isChild == isSmall) */
    r->model->is_child = ent_int(e, "armor_stand.small", 0) != 0;
}

static void armor_stand_apply_rotations(LivingRenderer *r, Entity *e, float age, float yaw, float partial) {
    (void)r; (void)age;
    glRotatef(180.0f - yaw, 0.0f, 1.0f, 0.0f);
    int last_hit = ent_int(e, "armor_stand.last_hit", -1000000);
    World *w = g_rm.world ? g_rm.world : e->world;
    if (w) {
        float f4 = (float)(w->info.total_time - (int64_t)last_hit) + partial;
        if (f4 < 5.0f) glRotatef(mh_sin(f4 / 1.5f * PI_F) * 3.0f, 0.0f, 1.0f, 0.0f);
    }
}

/* LayerCustomHead with the armor stand's isChild (small) */
static void armor_stand_custom_head(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f2; (void)f3; (void)f4; (void)f5; (void)f6;
    MPart *head = data;
    const ItemStack *st = ent_equipment(e, 5);
    if (stack_empty(st)) return;
    int is_armor_helmet = st->id >= 298 && st->id <= 317 && (st->id - 298) % 4 == 0;
    glPushMatrix();
    if (entity_is_sneaking(e)) glTranslatef(0.0f, 0.2f, 0.0f);
    if (r->model->is_child) {
        glTranslatef(0.0f, 0.5f * f7, 0.0f);
        glScalef(0.7f, 0.7f, 0.7f);
        glTranslatef(0.0f, 16.0f * f7, 0.0f);
    }
    mp_post_render(head, 0.0625f);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    if (st->id == 397) {
        glScalef(1.1875f, -1.1875f, -1.1875f);
        const Nbt *owner = st->tag ? nbt_get(st->tag, "SkullOwner") : NULL;
        if (render_tile_skull) render_tile_skull(-0.5f, 0.0f, -0.5f, FACE_UP, 180.0f, st->damage, owner, f);
    } else if (!is_armor_helmet) {
        glTranslatef(0.0f, -0.25f, 0.0f);
        glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        glScalef(0.625f, -0.625f, -0.625f);
        rm_render_item(e, st, XFS_HEAD, 0);
    }
    glPopMatrix();
}

static void register_armor_stand(void) {
    Model *m = mdl_armor_stand_new(0.0f);
    LivingRenderer *r = rl_new(m, 0.0f, "textures/entity/armorstand/wood.png");
    r->is_render_living = 0;
    r->pre_render = armor_stand_pre_render;
    r->apply_rotations = armor_stand_apply_rotations;
    rl_add_layer(r, layer_biped_armor, 0, armor_layer_data(mdl_armor_stand_armor_new(0.5f), mdl_armor_stand_armor_new(1.0f)));
    rl_add_layer(r, layer_held_item, 0, NULL);
    rl_add_layer(r, layer_elytra, 0, NULL);
    rl_add_layer(r, armor_stand_custom_head, 0, ((ModelBiped *)m)->head);
    EntityRenderDef d = {0};
    d.type = "minecraft:armor_stand";
    d.living = r;
    render_register(&d);
}

/* ================================================================== RenderLightningBolt */
static void lightning_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f; (void)f2;
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    double da[8], db[8], d4 = 0.0, d5 = 0.0;
    int64_t seed = (int64_t)ent_int(e, "lightning.seed", 0);
    JRandom random;
    jr_seed(&random, seed);
    for (int i = 7; i >= 0; i--) {
        da[i] = d4;
        db[i] = d5;
        d4 += (double)(jr_next_int_n(&random, 11) - 5);
        d5 += (double)(jr_next_int_n(&random, 11) - 5);
    }
    glColor4f(0.45f, 0.45f, 0.5f, 0.3f);
    for (int i = 0; i < 4; i++) {
        JRandom r2;
        jr_seed(&r2, seed);
        for (int j = 0; j < 3; j++) {
            int n = 7, n2 = 0;
            if (j > 0) n = 7 - j;
            if (j > 0) n2 = n - 2;
            double d6 = da[n] - d4, d7 = db[n] - d5;
            for (int k = n; k >= n2; k--) {
                double d8 = d6, d9 = d7;
                if (j == 0) {
                    d6 += (double)(jr_next_int_n(&r2, 11) - 5);
                    d7 += (double)(jr_next_int_n(&r2, 11) - 5);
                } else {
                    d6 += (double)(jr_next_int_n(&r2, 31) - 15);
                    d7 += (double)(jr_next_int_n(&r2, 31) - 15);
                }
                double d10 = 0.1 + (double)i * 0.2;
                if (j == 0) d10 *= (double)k * 0.1 + 1.0;
                double d11 = 0.1 + (double)i * 0.2;
                if (j == 0) d11 *= (double)(k - 1) * 0.1 + 1.0;
                glBegin(GL_TRIANGLE_STRIP);
                for (int i2 = 0; i2 < 5; i2++) {
                    double d12 = d + 0.5 - d10, d13 = d3 + 0.5 - d10;
                    if (i2 == 1 || i2 == 2) d12 += d10 * 2.0;
                    if (i2 == 2 || i2 == 3) d13 += d10 * 2.0;
                    double d14 = d + 0.5 - d11, d15 = d3 + 0.5 - d11;
                    if (i2 == 1 || i2 == 2) d14 += d11 * 2.0;
                    if (i2 == 2 || i2 == 3) d15 += d11 * 2.0;
                    glVertex3d(d14 + d6, d2 + (double)(k * 16), d15 + d7);
                    glVertex3d(d12 + d8, d2 + (double)((k + 1) * 16), d13 + d9);
                }
                glEnd();
            }
        }
    }
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_BLEND);
    glEnable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

/* weather effects are rendered without frustum/distance culling */
static int always_render(Entity *e, const Frustum *f, double x, double y, double z) {
    (void)e; (void)f; (void)x; (void)y; (void)z;
    return 1;
}

/* ================================================================== RenderEnderCrystal */
static Model *g_crystal, *g_crystal_nobase;

static int crystal_beam(Entity *e, int *bx, int *by, int *bz) {
    if (!ent_int(e, "end_crystal.has_beam", 0)) return 0;
    *bx = ent_int(e, "end_crystal.beam_x", 0);
    *by = ent_int(e, "end_crystal.beam_y", 0);
    *bz = ent_int(e, "end_crystal.beam_z", 0);
    return 1;
}

/* RenderDragon.renderCrystalBeams */
static void render_crystal_beams(double d, double d2, double d3, float f, double d4, double d5, double d6, int n, double d7, double d8, double d9) {
    float f2 = (float)(d7 - d4), f3 = (float)(d8 - 1.0 - d5), f4 = (float)(d9 - d6);
    float f5 = (float)sqrt(f2 * f2 + f4 * f4);
    float f6 = (float)sqrt(f2 * f2 + f3 * f3 + f4 * f4);
    glPushMatrix();
    glTranslatef((float)d, (float)d2 + 2.0f, (float)d3);
    glRotatef((float)(-atan2(f4, f2)) * 57.295776f - 90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef((float)(-atan2(f5, f3)) * 57.295776f - 90.0f, 1.0f, 0.0f, 0.0f);
    rm_lighting(0);
    glDisable(GL_CULL_FACE);
    glShadeModel(GL_SMOOTH);
    float f7 = 0.0f - ((float)n + f) * 0.01f;
    float f8 = f6 / 32.0f - ((float)n + f) * 0.01f;
    glBegin(GL_TRIANGLE_STRIP);
    for (int i = 0; i <= 8; i++) {
        float f9 = mh_sin((float)(i % 8) * (PI_F * 2) / 8.0f) * 0.75f;
        float f10 = mh_cos((float)(i % 8) * (PI_F * 2) / 8.0f) * 0.75f;
        float f11 = (float)(i % 8) / 8.0f;
        glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
        glTexCoord2f(f11, f7); glVertex3f(f9 * 0.2f, f10 * 0.2f, 0.0f);
        glColor4f(g_rm.light[0], g_rm.light[1], g_rm.light[2], 1.0f);
        glTexCoord2f(f11, f8); glVertex3f(f9, f10, f6);
    }
    glEnd();
    glEnable(GL_CULL_FACE);
    glShadeModel(GL_FLAT);
    rm_lighting(1);
    glPopMatrix();
}

static void ender_crystal_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    if (!g_crystal || !g_crystal_nobase) return;
    int inner = ent_int(e, "end_crystal.inner_rotation", e->ticksExisted);
    float f3 = (float)inner + f2;
    glPushMatrix();
    glTranslatef((float)d, (float)d2, (float)d3);
    rm_bind("textures/entity/endercrystal/endercrystal.png");
    float f4 = mh_sin(f3 * 0.2f) / 2.0f + 0.5f;
    f4 = f4 * f4 + f4;
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(ent_int(e, "end_crystal.show_bottom", 1) ? g_crystal : g_crystal_nobase, e, 0.0f, f3 * 3.0f, f4 * 0.2f, 0.0f, 0.0f, 0.0625f);
    glPopMatrix();
    int bx, by, bz;
    if (crystal_beam(e, &bx, &by, &bz)) {
        rm_bind("textures/entity/endercrystal/endercrystal_beam.png");
        float f5 = (float)bx + 0.5f, f6 = (float)by + 0.5f, f7 = (float)bz + 0.5f;
        double d4 = (double)f5 - e->posX, d5 = (double)f6 - e->posY, d6 = (double)f7 - e->posZ;
        render_crystal_beams(d + d4, d2 - 0.3 + (double)(f4 * 0.4f) + d5, d3 + d6, f2, f5, f6, f7, inner, e->posX, e->posY, e->posZ);
    }
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

static int crystal_should_render(Entity *e, const Frustum *fr, double cx, double cy, double cz) {
    int bx, by, bz;
    if (crystal_beam(e, &bx, &by, &bz)) return 1;
    /* Render.shouldRender (render distance weight 1) */
    AABB bb = e->bb;
    double edge = ((bb.maxX - bb.minX) + (bb.maxY - bb.minY) + (bb.maxZ - bb.minZ)) / 3.0;
    if (edge != edge) edge = 1.0;
    double dx = e->posX - cx, dy = e->posY - cy, dz = e->posZ - cz, lim = edge * 64.0 * clampd((double)g_options.render_distance / 8.0, 1.0, 2.5);
    if (!(dx * dx + dy * dy + dz * dz < lim * lim)) return 0;
    bb = aabb_grow(bb, 0.5, 0.5, 0.5);
    return frustum_box_visible(fr, (float)(bb.minX - cx), (float)(bb.minY - cy), (float)(bb.minZ - cz),
                               (float)(bb.maxX - cx), (float)(bb.maxY - cy), (float)(bb.maxZ - cz));
}

/* ================================================================== RenderEvokerFangs */
static Model *g_fangs;

static void evoker_fangs_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    if (!g_fangs) return;
    /* EntityEvokerFangs.getAnimationProgress */
    float f3;
    if (!ent_int(e, "fangs.client_side_attack_started", 0)) f3 = 0.0f;
    else {
        int n = ent_int(e, "fangs.lifetime", 0) - 2;
        f3 = n <= 0 ? 1.0f : 1.0f - ((float)n - f2) / 20.0f;
    }
    if (f3 == 0.0f) return;
    float f4 = 2.0f;
    if (f3 > 0.9f) f4 = (float)((double)f4 * ((1.0 - (double)f3) / (double)0.1f));
    glPushMatrix();
    glDisable(GL_CULL_FACE);
    glEnable(GL_ALPHA_TEST);
    rm_bind("textures/entity/illager/fangs.png");
    glTranslatef((float)d, (float)d2, (float)d3);
    glRotatef(90.0f - e->rotationYaw, 0.0f, 1.0f, 0.0f);
    glScalef(-f4, -f4, f4);
    glTranslatef(0.0f, -0.626f, 0.0f);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    model_render(g_fangs, e, f3, 0.0f, 0.0f, e->rotationYaw, e->rotationPitch, 0.03125f);
    glPopMatrix();
    glEnable(GL_CULL_FACE);
}

/* ================================================================== RenderFish */
static Entity *fish_owner(Entity *e) {
    int id = ent_int(e, "fishing_hook.owner_id", -1);
    if (id < 0) return NULL;
    if (g_rm.viewer && g_rm.viewer->e.id == id) return &g_rm.viewer->e;
    World *w = g_rm.world ? g_rm.world : e->world;
    Entity *o = w ? world_entity_by_id(w, id) : NULL;
    return o && o->kind == ENT_PLAYER ? o : NULL;
}

static void fish_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)f;
    Entity *pl = fish_owner(e);
    if (!pl) return;
    glPushMatrix();
    glTranslatef((float)d, (float)d2, (float)d3);
    glScalef(0.5f, 0.5f, 0.5f);
    rm_bind("textures/particle/particles.png");
    billboard_rotate();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glBegin(GL_QUADS);
    glNormal3f(0.0f, 1.0f, 0.0f);
    glTexCoord2f(0.0625f, 0.1875f); glVertex3f(-0.5f, -0.5f, 0.0f);
    glTexCoord2f(0.125f, 0.1875f); glVertex3f(0.5f, -0.5f, 0.0f);
    glTexCoord2f(0.125f, 0.125f); glVertex3f(0.5f, 0.5f, 0.0f);
    glTexCoord2f(0.0625f, 0.125f); glVertex3f(-0.5f, 0.5f, 0.0f);
    glEnd();
    glPopMatrix();
    int n2 = g_options.main_hand_right ? 1 : -1;
    const ItemStack *held = ent_equipment(pl, 0);
    if (stack_empty(held) || held->id != 346) n2 = -n2;
    float f10 = rl_swing_progress(pl, f2);
    float f11 = mh_sin((float)sqrt(f10) * PI_F);
    float f12 = (pl->prevRenderYawOffset + (pl->renderYawOffset - pl->prevRenderYawOffset) * f2) * (PI_F / 180.0f);
    double d8 = mh_sin(f12), d9 = mh_cos(f12), d10 = (double)n2 * 0.35;
    double d7, d6, d5, d4;
    if (g_options.third_person_view > 0 || !g_rm.viewer || pl != &g_rm.viewer->e) {
        d7 = pl->prevPosX + (pl->posX - pl->prevPosX) * (double)f2 - d9 * d10 - d8 * 0.8;
        d6 = pl->prevPosY + (double)pl->eyeHeight + (pl->posY - pl->prevPosY) * (double)f2 - 0.45;
        d5 = pl->prevPosZ + (pl->posZ - pl->prevPosZ) * (double)f2 - d8 * d10 + d9 * 0.8;
        d4 = entity_is_sneaking(pl) ? -0.1875 : 0.0;
    } else {
        double f13 = (double)options_fov_degrees(&g_options) / 100.0;
        double vx = (double)n2 * -0.36 * f13, vy = -0.045 * f13, vz = 0.4;
        /* Vec3d.rotatePitch / rotateYaw */
        #define ROT_PITCH(a) do { double c = cos(a), s = sin(a), ny = vy * c + vz * s, nz = vz * c - vy * s; vy = ny; vz = nz; } while (0)
        #define ROT_YAW(a) do { double c = cos(a), s = sin(a), nx = vx * c + vz * s, nz = vz * c - vx * s; vx = nx; vz = nz; } while (0)
        ROT_PITCH(-(pl->prevRotationPitch + (pl->rotationPitch - pl->prevRotationPitch) * f2) * (PI_F / 180.0f));
        ROT_YAW(-(pl->prevRotationYaw + (pl->rotationYaw - pl->prevRotationYaw) * f2) * (PI_F / 180.0f));
        ROT_YAW(f11 * 0.5f);
        ROT_PITCH(-f11 * 0.7f);
        #undef ROT_PITCH
        #undef ROT_YAW
        d7 = pl->prevPosX + (pl->posX - pl->prevPosX) * (double)f2 + vx;
        d6 = pl->prevPosY + (pl->posY - pl->prevPosY) * (double)f2 + vy;
        d5 = pl->prevPosZ + (pl->posZ - pl->prevPosZ) * (double)f2 + vz;
        d4 = pl->eyeHeight;
    }
    double d12 = e->prevPosX + (e->posX - e->prevPosX) * (double)f2;
    double d13 = e->prevPosY + (e->posY - e->prevPosY) * (double)f2 + 0.25;
    double d14 = e->prevPosZ + (e->posZ - e->prevPosZ) * (double)f2;
    double d15 = (float)(d7 - d12), d16 = (double)(float)(d6 - d13) + d4, d17 = (float)(d5 - d14);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
    glBegin(GL_LINE_STRIP);
    for (int i = 0; i <= 16; i++) {
        float f14 = (float)i / 16.0f;
        glVertex3d(d + d15 * (double)f14, d2 + d16 * (double)(f14 * f14 + f14) * 0.5 + 0.25, d3 + d17 * (double)f14);
    }
    glEnd();
    glEnable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

/* ================================================================== RenderAreaEffectCloud */
static void nothing_render(Entity *e, double d, double d2, double d3, float f, float f2) {
    (void)e; (void)d; (void)d2; (void)d3; (void)f; (void)f2;
}

/* ================================================================== registration */
void render_entities_register(void);   /* render_entities.c: items, falling blocks, primed TNT */

void render_misc_register(void) {
    render_entities_register();
    g_shulker_bullet = model_get("ModelShulkerBullet");
    g_llama_spit = model_get("ModelLlamaSpit");
    g_leash_knot = model_get("ModelLeashKnot");
    g_boat = model_get("ModelBoat");
    g_minecart = model_get("ModelMinecart");
    g_crystal = model_get("ModelEnderCrystal");
    g_crystal_nobase = model_get("ModelEnderCrystalNoBase");
    g_fangs = model_get("ModelEvokerFangs");

    reg_simple("minecraft:arrow", arrow_render, 0.0f, 0.0f);
    reg_simple("minecraft:spectral_arrow", arrow_render, 0.0f, 0.0f);
    reg_simple("minecraft:snowball", snowball_render, 0.0f, 0.0f);
    reg_simple("minecraft:egg", egg_render, 0.0f, 0.0f);
    reg_simple("minecraft:ender_pearl", pearl_render, 0.0f, 0.0f);
    reg_simple("minecraft:eye_of_ender_signal", eye_render, 0.0f, 0.0f);
    reg_simple("minecraft:potion", potion_render, 0.0f, 0.0f);
    reg_simple("minecraft:xp_bottle", xp_bottle_render, 0.0f, 0.0f);
    reg_simple("minecraft:fireworks_rocket", fireworks_render, 0.0f, 0.0f);
    reg_simple("minecraft:fireball", fireball_render, 0.0f, 0.0f);
    reg_simple("minecraft:small_fireball", small_fireball_render, 0.0f, 0.0f);
    reg_simple("minecraft:dragon_fireball", dragon_fireball_render, 0.0f, 0.0f);
    reg_simple("minecraft:wither_skull", wither_skull_render, 0.0f, 0.0f);
    reg_simple("minecraft:shulker_bullet", shulker_bullet_render, 0.0f, 0.0f);
    reg_simple("minecraft:llama_spit", llama_spit_render, 0.0f, 0.0f);
    reg_simple("minecraft:xp_orb", xp_orb_render, 0.15f, 0.75f);
    reg_simple("minecraft:painting", painting_render, 0.0f, 0.0f);
    {
        EntityRenderDef d = {0};
        d.type = "minecraft:item_frame";
        d.do_render = item_frame_render;
        d.can_render_name = item_frame_can_render_name;
        render_register(&d);
    }
    reg_simple("minecraft:leash_knot", leash_knot_render, 0.0f, 0.0f);
    reg_simple("minecraft:boat", boat_render, 0.5f, 0.0f);
    reg_simple("minecraft:minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:chest_minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:furnace_minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:tnt_minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:spawner_minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:hopper_minecart", minecart_render, 0.5f, 0.0f);
    reg_simple("minecraft:commandblock_minecart", minecart_render, 0.5f, 0.0f);
    register_armor_stand();
    {
        EntityRenderDef d = {0};
        d.do_render = lightning_render;
        d.should_render = always_render;
        d.type = "minecraft:lightning_bolt";
        render_register(&d);
        d.type = "minecraft:lightning";
        render_register(&d);
    }
    {
        EntityRenderDef d = {0};
        d.type = "minecraft:ender_crystal";
        d.do_render = ender_crystal_render;
        d.shadow_size = 0.5f;
        d.should_render = crystal_should_render;
        render_register(&d);
    }
    reg_simple("minecraft:evocation_fangs", evoker_fangs_render, 0.0f, 0.0f);
    reg_simple("minecraft:fishing_bobber", fish_render, 0.0f, 0.0f);
    reg_simple("minecraft:area_effect_cloud", nothing_render, 0.0f, 0.0f);
    (void)lerpf;
}
