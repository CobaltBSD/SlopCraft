/* render_map.c - MapItemRenderer (128x128 dynamic map textures + map_icons decorations), ItemRenderer's first person
 * map branches (renderMapFirstPerson / renderMapFirstPersonSide / renderArms / renderArmFirstPerson) and the
 * RenderItemFrame map branch. GL 1.1: the lightmap is folded into glColor (rw_lightmap_argb). See maps.h. */
#include "maps.h"
#include "render_mobs.h"
#include "render_world.h"
#include "options.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void (*g_maps_texture_free)(unsigned gl_texture);   /* maps.c */

#define PI_F ((float)M_PI)

static void free_texture(unsigned id) {
    GLuint t = (GLuint)id;
    glDeleteTextures(1, &t);
}

/* MapItemRenderer.Instance.updateMapTexture */
static void map_texture(MapData *d) {
    if (d->gl_texture && d->gl_version == d->version) {
        glBindTexture(GL_TEXTURE_2D, (GLuint)d->gl_texture);
        return;
    }
    uint8_t px[16384 * 4];
    for (int i = 0; i < 16384; i++) {
        int n = d->colors[i];
        uint8_t *o = px + i * 4;
        if (n / 4 == 0) {
            o[0] = o[1] = o[2] = 0;
            o[3] = (uint8_t)(((i + i / 128) & 1) * 8 + 16);
        } else {
            uint32_t c = map_color_argb(n);
            o[0] = (uint8_t)(c >> 16); o[1] = (uint8_t)(c >> 8); o[2] = (uint8_t)c; o[3] = 255;
        }
    }
    if (!d->gl_texture) {
        Texture t = tex_create(px, 128, 128, 0, 0);
        d->gl_texture = t.id;
        g_maps_texture_free = free_texture;
    } else {
        Texture t = {(GLuint)d->gl_texture, 128, 128};
        tex_update(&t, px);
    }
    d->gl_version = d->version;
    glBindTexture(GL_TEXTURE_2D, (GLuint)d->gl_texture);
}

static int rendered_on_frame(int type) {
    return type == MAPDECO_FRAME || type == MAPDECO_TARGET_X || type == MAPDECO_TARGET_POINT ||
           type == MAPDECO_MANSION || type == MAPDECO_MONUMENT;
}

/* MapItemRenderer.Instance.render */
void render_map_draw(MapData *d, int in_frame) {
    if (!d) return;
    map_texture(d);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_ALPHA_TEST);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(0.0f, 128.0f, -0.01f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(128.0f, 128.0f, -0.01f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(128.0f, 0.0f, -0.01f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(0.0f, 0.0f, -0.01f);
    glEnd();
    glEnable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    tex_bind("textures/map/map_icons.png");
    int n = 0;
    for (int i = 0; i < d->deco_count; i++) {
        const MapDecoration *m = &d->decorations[i];
        if (in_frame && !rendered_on_frame(m->type)) continue;
        glPushMatrix();
        glTranslatef((float)m->x / 2.0f + 64.0f, (float)m->y / 2.0f + 64.0f, -0.02f);
        glRotatef((float)(m->rotation * 360) / 16.0f, 0.0f, 0.0f, 1.0f);
        glScalef(4.0f, 4.0f, 3.0f);
        glTranslatef(-0.125f, 0.125f, 0.0f);
        int icon = m->type;
        float u0 = (float)(icon % 4) / 4.0f, v0 = (float)(icon / 4) / 4.0f;
        float u1 = (float)(icon % 4 + 1) / 4.0f, v1 = (float)(icon / 4 + 1) / 4.0f;
        float z = (float)n * -0.001f;
        glBegin(GL_QUADS);
        glTexCoord2f(u0, v0); glVertex3f(-1.0f, 1.0f, z);
        glTexCoord2f(u1, v0); glVertex3f(1.0f, 1.0f, z);
        glTexCoord2f(u1, v1); glVertex3f(1.0f, -1.0f, z);
        glTexCoord2f(u0, v1); glVertex3f(-1.0f, -1.0f, z);
        glEnd();
        glPopMatrix();
        n++;
    }
    if (d->mod_draw) d->mod_draw(d, in_frame);   /* MapDecoration.render: a mod's decorations that draw themselves */
}

int (*g_maps_mod_is_map_hook)(int item_id);
MapData *(*g_maps_mod_data_hook)(World *w, const ItemStack *st);

int maps_stack_is_map(const ItemStack *st) {
    if (stack_empty(st)) return 0;
    if (st->id == ITEM_FILLED_MAP) return 1;
    return g_maps_mod_is_map_hook && g_maps_mod_is_map_hook(st->id);
}

MapData *maps_client_data(World *w, const ItemStack *st) {
    if (!w || stack_empty(st)) return NULL;
    if (st->id == ITEM_FILLED_MAP) return maps_get(w, st->damage);
    return g_maps_mod_data_hook && maps_stack_is_map(st) ? g_maps_mod_data_hook(w, st) : NULL;
}

/* ================================================================== RenderItemFrame (map branch) */
void render_map_in_frame(World *w, const ItemStack *map) {
    if (!w || stack_empty(map)) return;
    MapData *d = maps_client_data(w, map);
    if (!d) return;
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    render_map_draw(d, 1);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
}

/* ================================================================== first person */
/* ItemRenderer.setLightmap: lightmap colour at the eye position */
static void light_color(Player *p, float *rgb) {
    World *w = p->e.world;
    uint32_t c = 0xFFFFFFFFu;
    if (w) {
        int packed = world_get_combined_light(w, floor_i(p->e.posX), floor_i(p->e.posY + p->e.eyeHeight), floor_i(p->e.posZ), 0);
        c = rw_lightmap_argb(packed);
    }
    rgb[0] = (float)(c >> 16 & 255) / 255.0f;
    rgb[1] = (float)(c >> 8 & 255) / 255.0f;
    rgb[2] = (float)(c & 255) / 255.0f;
}

/* RenderPlayer.renderRightArm / renderLeftArm: ModelPlayer arm box (default skin) at scale 1/16 */
static void draw_arm_model(Player *p, int right) {
    const float s = right ? 1.0f : -1.0f;
    float rgb[3];
    light_color(p, rgb);
    tex_bind("textures/entity/steve.png");
    glPushMatrix();
    glScalef(0.0625f, 0.0625f, 0.0625f);
    glTranslatef(s * -5.0f, 2.0f, 0.0f);
    glRotatef(0.1f * 57.295776f * s, 0.0f, 0.0f, 1.0f);   /* setRotationAngles(ageInTicks 0): rotateAngleZ = +-0.1 */
    float x0 = right ? -3.0f : -1.0f, y0 = -2.0f, z0 = -2.0f, x1 = x0 + 4, y1 = y0 + 12, z1 = z0 + 4;
    float tu = right ? 40.0f : 32.0f, tv = right ? 16.0f : 48.0f;
    const float k = 1.0f / 64.0f, dx = 4, dy = 12, dz = 4;
    glColor4f(rgb[0], rgb[1], rgb[2], 1.0f);
    glBegin(GL_QUADS);
    #define V(u, v, x, y, z) glTexCoord2f((u) * k, (v) * k), glVertex3f(x, y, z)
    glNormal3f(1, 0, 0);  V(tu + dz + dx + dz, tv + dz, x1, y0, z0); V(tu + dz + dx, tv + dz, x1, y0, z1); V(tu + dz + dx, tv + dz + dy, x1, y1, z1); V(tu + dz + dx + dz, tv + dz + dy, x1, y1, z0);
    glNormal3f(-1, 0, 0); V(tu + dz, tv + dz, x0, y0, z1); V(tu, tv + dz, x0, y0, z0); V(tu, tv + dz + dy, x0, y1, z0); V(tu + dz, tv + dz + dy, x0, y1, z1);
    glNormal3f(0, -1, 0); V(tu + dz + dx, tv, x1, y0, z1); V(tu + dz, tv, x0, y0, z1); V(tu + dz, tv + dz, x0, y0, z0); V(tu + dz + dx, tv + dz, x1, y0, z0);
    glNormal3f(0, 1, 0);  V(tu + dz + dx + dx, tv + dz, x1, y1, z0); V(tu + dz + dx, tv + dz, x0, y1, z0); V(tu + dz + dx, tv, x0, y1, z1); V(tu + dz + dx + dx, tv, x1, y1, z1);
    glNormal3f(0, 0, -1); V(tu + dz + dx, tv + dz, x1, y0, z0); V(tu + dz, tv + dz, x0, y0, z0); V(tu + dz, tv + dz + dy, x0, y1, z0); V(tu + dz + dx, tv + dz + dy, x1, y1, z0);
    glNormal3f(0, 0, 1);  V(tu + dz + dx + dz + dx, tv + dz, x0, y0, z1); V(tu + dz + dx + dz, tv + dz, x1, y0, z1); V(tu + dz + dx + dz, tv + dz + dy, x1, y1, z1); V(tu + dz + dx + dz + dx, tv + dz + dy, x0, y1, z1);
    #undef V
    glEnd();
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
}

/* ItemRenderer.renderArm(side) */
static void render_arm_side(Player *p, int right) {
    float f = right ? 1.0f : -1.0f;
    glPushMatrix();
    glRotatef(92.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(45.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(f * -41.0f, 0.0f, 0.0f, 1.0f);
    glTranslatef(f * 0.3f, -1.1f, 0.45f);
    draw_arm_model(p, right);
    glPopMatrix();
}

/* ItemRenderer.renderArms */
static void render_arms(Player *p) {
    glDisable(GL_CULL_FACE);
    glPushMatrix();
    glRotatef(90.0f, 0.0f, 1.0f, 0.0f);
    render_arm_side(p, 1);
    render_arm_side(p, 0);
    glPopMatrix();
    glEnable(GL_CULL_FACE);
}

/* ItemRenderer.renderArmFirstPerson(equip, swing, side) */
static void render_arm_first_person(Player *p, float equip, float swing, int right) {
    float f3 = right ? 1.0f : -1.0f;
    float f4 = (float)sqrt(swing);
    float f5 = -0.3f * mh_sin(f4 * PI_F);
    float f6 = 0.4f * mh_sin(f4 * (PI_F * 2.0f));
    float f7 = -0.4f * mh_sin(swing * PI_F);
    glTranslatef(f3 * (f5 + 0.64000005f), f6 + -0.6f + equip * -0.6f, f7 + -0.71999997f);
    glRotatef(f3 * 45.0f, 0.0f, 1.0f, 0.0f);
    float f8 = mh_sin(swing * swing * PI_F);
    float f9 = mh_sin(f4 * PI_F);
    glRotatef(f3 * f9 * 70.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(f3 * f8 * -20.0f, 0.0f, 0.0f, 1.0f);
    glTranslatef(f3 * -1.0f, 3.6f, 3.5f);
    glRotatef(f3 * 120.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(200.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(f3 * -135.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(f3 * 5.6f, 0.0f, 0.0f);
    glDisable(GL_CULL_FACE);
    draw_arm_model(p, right);
    glEnable(GL_CULL_FACE);
}

/* ItemRenderer.renderMapFirstPerson(ItemStack) */
static void render_map_stack(Player *p, const ItemStack *st) {
    float rgb[3];
    light_color(p, rgb);
    glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
    glScalef(0.38f, 0.38f, 0.38f);
    int lighting = glIsEnabled(GL_LIGHTING);
    glDisable(GL_LIGHTING);
    glColor4f(rgb[0], rgb[1], rgb[2], 1.0f);
    tex_bind("textures/map/map_background.png");
    glTranslatef(-0.5f, -0.5f, 0.0f);
    glScalef(0.0078125f, 0.0078125f, 0.0078125f);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-7.0f, 135.0f, 0.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(135.0f, 135.0f, 0.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(135.0f, -7.0f, 0.0f);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-7.0f, -7.0f, 0.0f);
    glEnd();
    MapData *d = p->e.world && !stack_empty(st) ? maps_client_data(p->e.world, st) : NULL;
    if (d) render_map_draw(d, 0);
    if (lighting) glEnable(GL_LIGHTING);
    glColor4f(1, 1, 1, 1);
}

static float map_angle_from_pitch(float pitch) {
    float f = 1.0f - pitch / 45.0f + 0.1f;
    f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    return -mh_cos(f * PI_F) * 0.5f + 0.5f;
}

void render_map_first_person(Player *p, float partial, float pitch, float equip, float swing) {
    (void)partial;
    float f4 = (float)sqrt(swing);
    float f5 = -0.2f * mh_sin(swing * PI_F);
    float f6 = -0.4f * mh_sin(f4 * PI_F);
    glTranslatef(0.0f, -f5 / 2.0f, f6);
    float f7 = map_angle_from_pitch(pitch);
    glTranslatef(0.0f, 0.04f + equip * -1.2f + f7 * -0.5f, -0.72f);
    glRotatef(f7 * -85.0f, 1.0f, 0.0f, 0.0f);
    render_arms(p);
    float f8 = mh_sin(f4 * PI_F);
    glRotatef(f8 * 20.0f, 1.0f, 0.0f, 0.0f);
    glScalef(2.0f, 2.0f, 2.0f);
    render_map_stack(p, player_held(p));
}

void render_map_first_person_side(Player *p, float equip, int right_side, float swing, const ItemStack *map) {
    float f3 = right_side ? 1.0f : -1.0f;
    glTranslatef(f3 * 0.125f, -0.125f, 0.0f);
    glPushMatrix();
    glRotatef(f3 * 10.0f, 0.0f, 0.0f, 1.0f);
    render_arm_first_person(p, equip, swing, right_side);
    glPopMatrix();
    glPushMatrix();
    glTranslatef(f3 * 0.51f, -0.08f + equip * -1.2f, -0.75f);
    float f4 = (float)sqrt(swing);
    float f5 = mh_sin(f4 * PI_F);
    float f6 = -0.5f * f5;
    float f7 = 0.4f * mh_sin(f4 * (PI_F * 2.0f));
    float f8 = -0.3f * mh_sin(swing * PI_F);
    glTranslatef(f3 * f6, f7 - 0.3f * f5, f8);
    glRotatef(f5 * -45.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(f3 * f5 * -30.0f, 0.0f, 1.0f, 0.0f);
    render_map_stack(p, map);
    glPopMatrix();
}
