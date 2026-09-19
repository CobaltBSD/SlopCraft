/* render_entities.c - RenderEntityItem, RenderFallingBlock, RenderTNTPrimed, ItemRenderer (first person hand/item),
 * RenderGlobal.drawBlockDamageTexture and EntityRenderer.renderRainSnow. GL 1.1. */
#include "maps.h"
#include "render_tile.h"
#include "game.h"
#include "gui.h"
#include "render.h"
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "blocks_internal.h"
#include "particles.h"
#include "sound.h"
#include "events.h"
#include "options.h"
#include <stdlib.h>
#include <string.h>

int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);
int   entity_is_in_opaque_block(Entity *e);                          /* entity.c: Entity.isEntityInsideOpaqueBlock */
int   entity_is_inside_of_material(Entity *e, const Material *m);    /* entity.c: Entity.isInsideOfMaterial */
float world_light_brightness(World *w, int x, int y, int z);         /* World.getLightBrightness */
float gen_biome_temperature_at(int id, int x, int y, int z);
float gen_biome_rainfall(int id);

static void standard_item_lighting(int on) {
    if (!on) { glDisable(GL_LIGHTING); glDisable(GL_LIGHT0); glDisable(GL_LIGHT1); glDisable(GL_COLOR_MATERIAL); return; }
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    float n0 = (float)sqrt(0.04 + 1 + 0.49);
    float l0[4] = {0.2f / n0, 1.0f / n0, -0.7f / n0, 0.0f}, l1[4] = {-0.2f / n0, 1.0f / n0, 0.7f / n0, 0.0f};
    float dif[4] = {0.6f, 0.6f, 0.6f, 1.0f}, zero[4] = {0, 0, 0, 1}, amb[4] = {0.4f, 0.4f, 0.4f, 1.0f};
    glLightfv(GL_LIGHT0, GL_POSITION, l0);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_SPECULAR, zero);
    glLightfv(GL_LIGHT1, GL_POSITION, l1);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT1, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT1, GL_SPECULAR, zero);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
}

static float light_brightness(World *w, double x, double y, double z) {
    int packed = world_get_combined_light(w, floor_i(x), floor_i(y), floor_i(z), 0);
    uint32_t c = rw_lightmap_argb(packed);
    return (float)(((c >> 16 & 255) + (c >> 8 & 255) + (c & 255)) / 3) / 255.0f;
}

static void apply_display(const BakedModel *m, int slot, int left) {
    if (!m->has_display[slot]) return;
    const float *d = m->display[slot];
    float s = left ? -1.0f : 1.0f;
    glTranslatef(s * d[3], d[4], d[5]);
    glRotatef(d[0], 1, 0, 0);
    glRotatef(left ? -d[1] : d[1], 0, 1, 0);
    glRotatef(left ? -d[2] : d[2], 0, 0, 1);
    glScalef(d[6], d[7], d[8]);
}

const BakedModel *item_model_for(const ItemStack *st, Entity *holder, World *world);   /* item_props.c */

int  item_has_effect(const ItemStack *st);          /* render_glint.c */
void render_item_glint(const BakedModel *m);

static void render_item_model_side(const ItemStack *st, Entity *holder, World *w, int slot, float bright, int left) {
    const BakedModel *m = item_model_for(st, holder, w);
    if (!m) return;
    glPushMatrix();
    apply_display(m, slot, left);
    if (left) glFrontFace(GL_CW);
    glTranslatef(-0.5f, -0.5f, -0.5f);
    if (m->builtin == 1) {
        render_item_stack_builtin(st, slot);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    } else {
        blockrender_item_model(m, st->id, st->damage, bright);
        if (item_has_effect(st)) render_item_glint(m);
    }
    if (left) glFrontFace(GL_CCW);
    glPopMatrix();
}

static void render_item_model(const ItemStack *st, Entity *holder, World *w, int slot, float bright) {
    render_item_model_side(st, holder, w, slot, bright, 0);
}

int  item_use_action(const ItemStack *s);        /* item.c: 0 none 1 eat 2 drink 3 block 4 bow */
int  item_use_duration(const ItemStack *s);
int  player_is_hand_active(Player *p);           /* item_use.c */
int  player_active_hand(Player *p);

/* ItemRenderer.renderItemInFirstPerson(player, partial, pitch, hand, swing, stack, equip) for a non-empty stack */
static void render_held_item_first_person(Game *g, Player *p, float partial, int hand, float swing, const ItemStack *st, float equip) {
    int right = hand == 0 ? g_options.main_hand_right : !g_options.main_hand_right;
    float n = right ? 1.0f : -1.0f;
    Entity *e = &p->e;
    glPushMatrix();
    int in_use = p->item_in_use_count;
    if (player_is_hand_active(p) && in_use > 0 && player_active_hand(p) == hand) {
        int action = item_use_action(st);
        if (action == 1 || action == 2) {
            /* transformEatFirstPerson */
            float left_ticks = (float)in_use - partial + 1.0f;
            float frac = left_ticks / (float)item_use_duration(st);
            if (frac < 0.8f) glTranslatef(0.0f, fabsf(mh_cos(left_ticks / 4.0f * (float)M_PI) * 0.1f), 0.0f);
            float k = 1.0f - (float)pow(frac, 27.0);
            glTranslatef(k * 0.6f * n, k * -0.5f, 0.0f);
            glRotatef(n * k * 90.0f, 0.0f, 1.0f, 0.0f);
            glRotatef(k * 10.0f, 1.0f, 0.0f, 0.0f);
            glRotatef(n * k * 30.0f, 0.0f, 0.0f, 1.0f);
        }
        glTranslatef(n * 0.56f, -0.52f + equip * -0.6f, -0.72f);        /* transformSideFirstPerson */
        if (action == 4) {
            glTranslatef(n * -0.2785682f, 0.18344387f, 0.15731531f);
            glRotatef(-13.935f, 1.0f, 0.0f, 0.0f);
            glRotatef(n * 35.3f, 0.0f, 1.0f, 0.0f);
            glRotatef(n * -9.785f, 0.0f, 0.0f, 1.0f);
            float used = (float)item_use_duration(st) - ((float)in_use - partial + 1.0f);
            float pull = used / 20.0f;
            pull = (pull * pull + pull * 2.0f) / 3.0f;
            if (pull > 1.0f) pull = 1.0f;
            if (pull > 0.1f) glTranslatef(0.0f, mh_sin((used - 0.1f) * 1.3f) * (pull - 0.1f) * 0.004f, 0.0f);
            glTranslatef(0.0f, 0.0f, pull * 0.04f);
            glScalef(1.0f, 1.0f, 1.0f + pull * 0.2f);
            glRotatef(n * 45.0f, 0.0f, -1.0f, 0.0f);
        }
    } else {
        float sq = (float)sqrt(swing);
        glTranslatef(n * (-0.4f * mh_sin(sq * (float)M_PI)), 0.2f * mh_sin(sq * ((float)M_PI * 2.0f)), -0.2f * mh_sin(swing * (float)M_PI));
        glTranslatef(n * 0.56f, -0.52f + equip * -0.6f, -0.72f);
        float f2 = mh_sin(swing * swing * (float)M_PI);                    /* transformFirstPerson */
        glRotatef(n * (45.0f + f2 * -20.0f), 0.0f, 1.0f, 0.0f);
        float f3 = mh_sin(sq * (float)M_PI);
        glRotatef(n * f3 * -20.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(f3 * -80.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(n * -45.0f, 0.0f, 1.0f, 0.0f);
    }
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    float bright = light_brightness(g->world, e->posX, e->posY + e->eyeHeight, e->posZ);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    render_item_model_side(st, e, e->world, 4, bright, !right);
    glDisable(GL_BLEND);
    glPopMatrix();
}

void render_entities(World *w, Player *p, float partial, const Frustum *f) {
    Entity *cam = &p->e;
    double cx = cam->lastTickPosX + (cam->posX - cam->lastTickPosX) * partial;
    double cy = cam->lastTickPosY + (cam->posY - cam->lastTickPosY) * partial;
    double cz = cam->lastTickPosZ + (cam->posZ - cam->lastTickPosZ) * partial;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glEnable(GL_NORMALIZE);
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || e->kind == ENT_PLAYER) continue;
        double ex = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial - cx;
        double ey = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial - cy;
        double ez = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial - cz;
        if (ex * ex + ey * ey + ez * ez > 64.0 * 64.0) continue;
        if (!frustum_box_visible(f, (float)ex - 1, (float)ey - 1, (float)ez - 1, (float)ex + 1, (float)ey + 1, (float)ez + 1)) continue;
        float bright = light_brightness(w, e->posX, e->posY + 0.1, e->posZ);
        glPushMatrix();
        glTranslatef((float)ex, (float)ey, (float)ez);
        if (e->kind == ENT_ITEM) {
            const BakedModel *m = item_model_for(&e->item, NULL, w);
            if (!m) { glPopMatrix(); continue; }
            float age = (float)e->age + partial;
            float bob = mh_sin(age / 10.0f + e->hoverStart) * 0.1f + 0.1f;
            float ground_y = m->has_display[1] ? m->display[1][7] : 1.0f;
            glTranslatef(0.0f, bob + 0.25f * ground_y, 0.0f);
            glRotatef((age / 20.0f + e->hoverStart) * 57.295776f, 0, 1, 0);
            int copies = e->item.count > 48 ? 5 : e->item.count > 32 ? 4 : e->item.count > 16 ? 3 : e->item.count > 1 ? 2 : 1;
            /* RenderEntityItem.doRender: random seeded with item id + metadata (187 for an empty stack) */
            JRandom r;
            jr_seed(&r, stack_empty(&e->item) ? 187 : (int64_t)(e->item.id + e->item.damage));
            float gz = m->has_display[1] ? m->display[1][8] : 1.0f;
            /* flat items: the copies are spread 0.09375 * ground scale apart along z, centred on the entity */
            if (!m->gui_3d) glTranslatef(0.0f, 0.0f, -0.09375f * (float)(copies - 1) * 0.5f * gz);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            standard_item_lighting(1);
            for (int k = 0; k < copies; k++) {
                glPushMatrix();
                if (k > 0) {
                    if (m->gui_3d) {
                        float tx = (jr_next_float(&r) * 2.0f - 1.0f) * 0.15f;
                        float ty = (jr_next_float(&r) * 2.0f - 1.0f) * 0.15f;
                        float tz = (jr_next_float(&r) * 2.0f - 1.0f) * 0.15f;
                        glTranslatef(tx, ty, tz);
                    } else {
                        float tx = (jr_next_float(&r) * 2.0f - 1.0f) * 0.15f * 0.5f;
                        float ty = (jr_next_float(&r) * 2.0f - 1.0f) * 0.15f * 0.5f;
                        glTranslatef(tx, ty, 0.0f);
                    }
                }
                render_item_model(&e->item, NULL, w, 1, bright);
                glPopMatrix();
                if (!m->gui_3d) glTranslatef(0.0f, 0.0f, 0.09375f * gz);
            }
            standard_item_lighting(0);
            glDisable(GL_BLEND);
        } else if (e->kind == ENT_FALLING_BLOCK) {
            glTranslatef(-0.5f, 0.0f, -0.5f);
            int bx = floor_i(e->posX), by = floor_i(e->bb.maxY), bz = floor_i(e->posZ);
            blockrender_model_immediate(e->fallTile, w, bx, by, bz, world_get_combined_light(w, bx, by, bz, 0), NULL, 1.0f);
        } else if (e->kind == ENT_TNT) {
            glTranslatef(0.0f, 0.5f, 0.0f);
            float fuse = (float)e->fuse - partial + 1.0f;
            if (fuse < 10.0f) {
                float s = clampf(1.0f - fuse / 10.0f, 0.0f, 1.0f);
                s = 1.0f + s * s * s * s * 0.3f;
                glScalef(s, s, s);
            }
            glRotatef(-90.0f, 0, 1, 0);
            glTranslatef(-0.5f, -0.5f, 0.5f);
            glRotatef(90.0f, 0, 1, 0);
            BState tnt = block_by_id(ID_TNT)->default_state;
            int light = world_get_combined_light(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
            blockrender_model_immediate(tnt, w, 0, 0, 0, light, NULL, 1.0f);
            if (e->fuse / 5 % 2 == 0) {
                glDisable(GL_TEXTURE_2D);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_DST_ALPHA);
                glColor4f(1.0f, 1.0f, 1.0f, (1.0f - (fuse / 100.0f)) * 0.8f);
                glEnable(GL_POLYGON_OFFSET_FILL);
                glPolygonOffset(-3.0f, -3.0f);
                blockrender_model_immediate(tnt, w, 0, 0, 0, -1, NULL, (1.0f - (fuse / 100.0f)) * 0.8f);
                glDisable(GL_POLYGON_OFFSET_FILL);
                glDisable(GL_BLEND);
                glEnable(GL_TEXTURE_2D);
                glColor4f(1, 1, 1, 1);
                glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
            }
        }
        glPopMatrix();
    }
    glDisable(GL_NORMALIZE);
    glColor4f(1, 1, 1, 1);
}

/* ------------------------------------------------------------------ first person (ItemRenderer) */
static void render_arm(Game *g, Player *p, float equip, float swing) {
    const float s = g_options.main_hand_right ? 1.0f : -1.0f;
    float sq = (float)sqrt(swing);
    float a = -0.3f * mh_sin(sq * (float)M_PI), b = 0.4f * mh_sin(sq * ((float)M_PI * 2.0f)), c = -0.4f * mh_sin(swing * (float)M_PI);
    glTranslatef(s * (a + 0.64000005f), b + -0.6f + equip * -0.6f, c + -0.71999997f);
    glRotatef(s * 45.0f, 0.0f, 1.0f, 0.0f);
    float f8 = mh_sin(swing * swing * (float)M_PI), f9 = mh_sin(sq * (float)M_PI);
    glRotatef(s * f9 * 70.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(s * f8 * -20.0f, 0.0f, 0.0f, 1.0f);
    tex_bind("textures/entity/steve.png");
    glTranslatef(s * -1.0f, 3.6f, 3.5f);
    glRotatef(s * 120.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(200.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(s * -135.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(s * 5.6f, 0.0f, 0.0f);
    glDisable(GL_CULL_FACE);
    /* ModelPlayer.bipedRightArm: box (-3,-2,-2) size 4x12x4 at rotation point (-5,2,0), texture offset (40,16), scale 1/16 */
    glScalef(0.0625f, 0.0625f, 0.0625f);
    glTranslatef(s * -5.0f, 2.0f, 0.0f);
    glRotatef(0.1f * 57.295776f * s, 0, 0, 1);   /* ModelBiped arm zangle 0.1 */
    float x0 = s > 0 ? -3.0f : -1.0f, y0 = -2.0f, z0 = -2.0f, x1 = x0 + 4, y1 = y0 + 12, z1 = z0 + 4;
    float tu = 40.0f, tv = 16.0f;
    if (s < 0) { tu = 32.0f; tv = 48.0f; }
    const float k = 1.0f / 64.0f;
    float bright = light_brightness(g->world, p->e.posX, p->e.posY + p->e.eyeHeight, p->e.posZ);
    glColor4f(bright, bright, bright, 1.0f);
    glBegin(GL_QUADS);
    /* ModelBox faces with the ModelRenderer texture layout (dx=4, dy=12, dz=4) */
    float dx = 4, dy = 12, dz = 4;
    #define V(u, v, x, y, z) glTexCoord2f((u) * k, (v) * k), glVertex3f(x, y, z)
    /* east (+x) */ V(tu + dz + dx + dz, tv + dz, x1, y0, z0); V(tu + dz + dx, tv + dz, x1, y0, z1); V(tu + dz + dx, tv + dz + dy, x1, y1, z1); V(tu + dz + dx + dz, tv + dz + dy, x1, y1, z0);
    /* west */ V(tu + dz, tv + dz, x0, y0, z1); V(tu, tv + dz, x0, y0, z0); V(tu, tv + dz + dy, x0, y1, z0); V(tu + dz, tv + dz + dy, x0, y1, z1);
    /* down (y0) */ V(tu + dz + dx, tv, x1, y0, z1); V(tu + dz, tv, x0, y0, z1); V(tu + dz, tv + dz, x0, y0, z0); V(tu + dz + dx, tv + dz, x1, y0, z0);
    /* up (y1) */ V(tu + dz + dx + dx, tv + dz, x1, y1, z0); V(tu + dz + dx, tv + dz, x0, y1, z0); V(tu + dz + dx, tv, x0, y1, z1); V(tu + dz + dx + dx, tv, x1, y1, z1);
    /* north */ V(tu + dz + dx, tv + dz, x1, y0, z0); V(tu + dz, tv + dz, x0, y0, z0); V(tu + dz, tv + dz + dy, x0, y1, z0); V(tu + dz + dx, tv + dz + dy, x1, y1, z0);
    /* south */ V(tu + dz + dx + dz + dx, tv + dz, x0, y0, z1); V(tu + dz + dx + dz, tv + dz, x1, y0, z1); V(tu + dz + dx + dz, tv + dz + dy, x1, y1, z1); V(tu + dz + dx + dz + dx, tv + dz + dy, x0, y1, z1);
    #undef V
    glEnd();
    glEnable(GL_CULL_FACE);
    glColor4f(1, 1, 1, 1);
}

/* ------------------------------------------------------------------ ItemRenderer.renderOverlays
 * Drawn after the hand with the hand's projection and an identity modelview: quads at z = -0.5 cover the screen. */
static void overlay_quad(float x0, float y0, float x1, float y1, float z, float u0, float v0, float u1, float v1) {
    glBegin(GL_QUADS);
    glTexCoord2f(u1, v1); glVertex3f(x0, y0, z);
    glTexCoord2f(u0, v1); glVertex3f(x1, y0, z);
    glTexCoord2f(u0, v0); glVertex3f(x1, y1, z);
    glTexCoord2f(u1, v0); glVertex3f(x0, y1, z);
    glEnd();
}

static void render_overlays(Game *g, float partial) {
    (void)partial;
    Player *p = g->player;
    Entity *e = &p->e;
    World *w = g->world;
    int alpha_was = glIsEnabled(GL_ALPHA_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    if (entity_is_in_opaque_block(e)) {
        /* the block at the feet, replaced by any suffocating block at the 8 eye-level corners (x, y +-0.05, z) */
        BState s = world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
        float eye = e->eyeHeight;
        for (int i = 0; i < 8; i++) {
            double x = e->posX + (double)(((float)((i >> 0) % 2) - 0.5f) * e->width * 0.8f);
            double y = e->posY + (double)(((float)((i >> 1) % 2) - 0.5f) * 0.1f);
            double z = e->posZ + (double)(((float)((i >> 2) % 2) - 0.5f) * e->width * 0.8f);
            BState s2 = world_get_state(w, floor_i(x), floor_i(y + (double)eye), floor_i(z));
            if (blk_causes_suffocation(s2)) s = s2;
        }
        const Block *b = bs_block(s);
        if (b->cls->render_type(b, s) != RENDER_INVISIBLE) {
            /* renderSuffocationOverlay: the block's particle texture at colour 0.1 (blending is off here) */
            const Sprite *sp = models_particle_sprite(s);
            if (!sp) sp = models_missing_sprite();
            glDisable(GL_BLEND);
            glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
            glColor4f(0.1f, 0.1f, 0.1f, 0.5f);
            overlay_quad(-1.0f, -1.0f, 1.0f, 1.0f, -0.5f, sp->u0, sp->v0, sp->u1, sp->v1);
            glColor4f(1, 1, 1, 1);
        }
    }
    if (p->game_type != 3) {
        if (entity_is_inside_of_material(e, &MAT_WATER)) {
            /* renderWaterOverlayTexture: underwater.png repeated 4 times, sliding with yaw and pitch, at half alpha and
             * the brightness at the eyes (Entity.getBrightness) */
            float bright = world_get_chunk_if_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4)
                         ? world_light_brightness(w, floor_i(e->posX), floor_i(e->posY + (double)entity_get_eye_height(e)), floor_i(e->posZ))
                         : 0.0f;
            tex_bind("textures/misc/underwater.png");
            glColor4f(bright, bright, bright, 0.5f);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            float du = -e->rotationYaw / 64.0f, dv = e->rotationPitch / 64.0f;
            overlay_quad(-1.0f, -1.0f, 1.0f, 1.0f, -0.5f, 0.0f + du, 0.0f + dv, 4.0f + du, 4.0f + dv);
            glColor4f(1, 1, 1, 1);
            glDisable(GL_BLEND);
        }
        if (entity_is_burning(e)) {
            /* renderFireInFirstPerson: two fire_layer_1 quads, left and right, turned 10 degrees inwards */
            int si = models_find_sprite("blocks/fire_layer_1");
            const Sprite *sp = si >= 0 ? models_sprite(si) : models_missing_sprite();
            glColor4f(1.0f, 1.0f, 1.0f, 0.9f);
            glDepthFunc(GL_ALWAYS);
            glDepthMask(GL_FALSE);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
            for (int i = 0; i < 2; i++) {
                glPushMatrix();
                glTranslatef((float)(-(i * 2 - 1)) * 0.24f, -0.3f, 0.0f);
                glRotatef((float)(i * 2 - 1) * 10.0f, 0.0f, 1.0f, 0.0f);
                overlay_quad(-0.5f, -0.5f, 0.5f, 0.5f, -0.5f, sp->u0, sp->v0, sp->u1, sp->v1);
                glPopMatrix();
            }
            glColor4f(1, 1, 1, 1);
            glDisable(GL_BLEND);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_LEQUAL);
        }
    }
    if (alpha_was) glEnable(GL_ALPHA_TEST);
}

void render_hand(Game *g, float partial) {
    Player *p = g->player;
    if (!p || g_options.third_person_view != 0 || p->sleeping) return;
    if (g_options.hide_gui || p->game_type == 3) {   /* no hand or item, but EntityRenderer.renderHand still draws the overlays */
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        float fov = rw_fov(g->world, p, partial, 0);
        double zn = 0.05, zf = g_options.render_distance * 16 * 2.0, top = zn * tan(fov * M_PI / 360.0);
        double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
        glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glEnable(GL_DEPTH_TEST);
        render_overlays(g, partial);
        return;
    }
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    {
        float fov = rw_fov(g->world, p, partial, 0);
        double zn = 0.05, zf = g_options.render_distance * 16 * 2.0, top = zn * tan(fov * M_PI / 360.0);
        double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
        glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
    }
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glPushMatrix();
    /* hurt camera + bobbing (same as the world camera) */
    Entity *e = &p->e;
    if (g_options.bob_view) {
        float dw = e->distanceWalkedModified - e->prevDistanceWalkedModified;
        float walked = -(e->distanceWalkedModified + dw * partial);
        float cyaw = p->prev_camera_yaw + (p->camera_yaw - p->prev_camera_yaw) * partial;
        float cp = e->prevCameraPitch + (e->cameraPitch - e->prevCameraPitch) * partial;
        glTranslatef(mh_sin(walked * (float)M_PI) * cyaw * 0.5f, -fabsf(mh_cos(walked * (float)M_PI) * cyaw), 0.0f);
        glRotatef(mh_sin(walked * (float)M_PI) * cyaw * 3.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(fabsf(mh_cos(walked * (float)M_PI - 0.2f) * cyaw) * 5.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(cp, 1.0f, 0.0f, 0.0f);
    }
    /* ItemRenderer.renderItemInFirstPerson: rotateArm + lighting */
    float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    glPushMatrix();
    glRotatef(pitch, 1.0f, 0.0f, 0.0f);
    glRotatef(yaw, 0.0f, 1.0f, 0.0f);
    standard_item_lighting(1);
    glPopMatrix();
    float arm_pitch = p->prev_render_arm_pitch + (p->render_arm_pitch - p->prev_render_arm_pitch) * partial;
    float arm_yaw = p->prev_render_arm_yaw + (p->render_arm_yaw - p->prev_render_arm_yaw) * partial;
    glRotatef((pitch - arm_pitch) * 0.1f, 1.0f, 0.0f, 0.0f);
    glRotatef((yaw - arm_yaw) * 0.1f, 0.0f, 1.0f, 0.0f);
    float swing = e->isSwingInProgress ? ((float)e->swingProgressInt + partial) / 6.0f : 0.0f;
    if (e->isSwingInProgress && swing > 1.0f) swing = 1.0f;
    float equip = 1.0f - (p->prev_equipped_progress + (p->equipped_progress - p->prev_equipped_progress) * partial);
    glEnable(GL_NORMALIZE);
    glEnable(GL_DEPTH_TEST);
    ItemStack *held = player_held(p);
    /* renderItemInFirstPerson(partial): a bow being drawn hides the other hand */
    int draw_main = 1, draw_off = 1;
    if (player_is_hand_active(p)) {
        int ah = player_active_hand(p);
        const ItemStack *active = ah ? &p->offhand : held;
        if (item_use_action(active) == 4) { draw_main = ah == 0; draw_off = !draw_main; }
    }
    int swing_hand = e->swinging_hand;
    if (draw_main) {
        float s = swing_hand == 0 ? swing : 0.0f;
        glPushMatrix();
        if (stack_empty(held)) render_arm(g, p, equip, s);
        else if (held->id == ITEM_FILLED_MAP && stack_empty(&p->offhand)) render_map_first_person(p, partial, pitch, equip, s);
        else if (held->id == ITEM_FILLED_MAP) render_map_first_person_side(p, equip, g_options.main_hand_right, s, held);
        else render_held_item_first_person(g, p, partial, 0, s, held, equip);
        glPopMatrix();
    }
    if (draw_off && !stack_empty(&p->offhand)) {
        float s = swing_hand == 1 ? swing : 0.0f;
        if (p->offhand.id == ITEM_FILLED_MAP) {
            glPushMatrix();
            render_map_first_person_side(p, 0.0f, !g_options.main_hand_right, s, &p->offhand);
            glPopMatrix();
        } else {
            render_held_item_first_person(g, p, partial, 1, s, &p->offhand, 0.0f);
        }
    }
    standard_item_lighting(0);
    glDisable(GL_NORMALIZE);
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
    render_overlays(g, partial);
}

/* ------------------------------------------------------------------ block damage overlay */
void render_block_damage(Game *g, float partial) {
    Player *p = g->player;
    if (!p->is_hitting || p->cur_block_damage <= 0.0f) return;
    int stage = (int)(p->cur_block_damage * 10.0f) - 1;
    if (stage < 0) return;
    if (stage > 9) stage = 9;
    char name[64];
    snprintf(name, sizeof name, "blocks/destroy_stage_%d", stage);
    int si = models_find_sprite(name);
    if (si < 0) return;
    Entity *e = &p->e;
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-3.0f, -3.0f);
    glEnable(GL_ALPHA_TEST);
    glDepthMask(GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glPushMatrix();
    glTranslatef((float)(p->dig_x - cx), (float)(p->dig_y - cy), (float)(p->dig_z - cz));
    glColor4f(1, 1, 1, 0.5f);
    BState s = world_get_actual_state(g->world, p->dig_x, p->dig_y, p->dig_z);
    blockrender_model_immediate(s, g->world, p->dig_x, p->dig_y, p->dig_z, -1, models_sprite(si), 0.5f);
    glPopMatrix();
    glDepthMask(GL_TRUE);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}

/* ------------------------------------------------------------------ rain and snow */

/* Chunk.getPrecipitationHeight: first block from the top that blocks movement or is liquid, cached per column in
 * Chunk.precipitation_height (world.c resets entries to -999 when a block in the column changes). Unlike the light
 * heightmap this stops at glass, so rain does not fall through glass roofs. */
int render_precipitation_height(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return world_get_height(w, x, z);
    int col = (x & 15) | (z & 15) << 4;
    if (c->precipitation_height[col] != -999) return c->precipitation_height[col];
    int top = -1;
    for (int s = CHUNK_SECTIONS - 1; s >= 0; s--) if (c->sections[s]) { top = s * 16; break; }
    int y = top + 15, found = -1;
    while (y > 0 && found == -1) {
        const Material *m = blk_material(world_get_state(w, x, y, z));
        if (!m->blocks_movement && !m->liquid) y--;
        else found = y + 1;
    }
    c->precipitation_height[col] = found;
    return found;
}

/* EntityRenderer.addRainParticles: once per client tick, up to 100 * rain^2 WATER_DROP splashes (SMOKE_NORMAL
 * over lava and magma) on the ground within 10 blocks, and the weather.rain / weather.rain.above ambience. */
static void add_rain_particles(Game *g) {
    static int sound_counter;
    World *w = g->world;
    float f = w->rain_strength;                      /* getRainStrength(1.0f) */
    if (!g_options.fancy_graphics) f /= 2.0f;
    if (f == 0.0f) return;
    JRandom r;
    jr_seed(&r, (int64_t)g->ticks * 312987231LL);
    Entity *e = &g->player->e;
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    double sx = 0, sy = 0, sz = 0;
    int n2 = 0;
    int n3 = (int)(100.0f * f * f);
    if (g_options.particles == 1) n3 >>= 1;
    else if (g_options.particles == 2) n3 = 0;
    for (int i = 0; i < n3; i++) {
        int px = bx + jr_next_int_n(&r, 10) - jr_next_int_n(&r, 10);
        int pz = bz + jr_next_int_n(&r, 10) - jr_next_int_n(&r, 10);
        int py = render_precipitation_height(w, px, pz);
        int biome = world_get_biome(w, px, pz);
        if (py > by + 10 || py < by - 10 || gen_biome_rainfall(biome) <= 0.0f ||
            gen_biome_temperature_at(biome, px, py, pz) < 0.15f) continue;
        double d4 = jr_next_double(&r), d5 = jr_next_double(&r);
        BState s = world_get_state(w, px, py - 1, pz);
        const Block *b = bs_block(s);
        AABB bb = b->cls->bounding_box(b, s, w, px, py - 1, pz);
        if (blk_material(s) == &MAT_LAVA || !strcmp(b->name, "magma")) {
            particles_spawn(w, PT_SMOKE_NORMAL, (double)px + d4, (double)((float)py + 0.1f) - bb.minY, (double)pz + d5, 0, 0, 0, 0);
            continue;
        }
        if (blk_material(s) == &MAT_AIR) continue;
        if (jr_next_int_n(&r, ++n2) == 0) {
            sx = (double)px + d4;
            sy = (double)((float)(py - 1) + 0.1f) + bb.maxY - 1.0;
            sz = (double)pz + d5;
        }
        particles_spawn(w, PT_WATER_DROP, (double)px + d4, (double)((float)(py - 1) + 0.1f) + bb.maxY, (double)pz + d5, 0, 0, 0, 0);
    }
    if (n2 > 0 && jr_next_int_n(&r, 3) < sound_counter++) {
        sound_counter = 0;
        if (sy > (double)(by + 1) && render_precipitation_height(w, bx, bz) > by)
            sound_play_at("weather.rain.above", SC_WEATHER, (float)sx, (float)sy, (float)sz, 0.1f, 0.5f);
        else
            sound_play_at("weather.rain", SC_WEATHER, (float)sx, (float)sy, (float)sz, 0.2f, 1.0f);
    }
}

void render_weather(Game *g, float partial) {
    World *w = g->world;
    if (w->dimension != 0) return;   /* only the overworld updates rain strength (provider.hasSkyLight) */
    static int64_t last_tick = -1;
    if (g->player && g->ticks != last_tick) { last_tick = g->ticks; add_rain_particles(g); }
    float rain = w->prev_rain_strength + (w->rain_strength - w->prev_rain_strength) * partial;
    if (rain <= 0.0f) return;
    static float xc[1024], yc[1024];
    static int init;
    if (!init) {
        for (int i = 0; i < 32; i++)
            for (int j = 0; j < 32; j++) {
                float fx = (float)(j - 16), fz = (float)(i - 16);
                float len = (float)sqrt(fx * fx + fz * fz);
                xc[i << 5 | j] = len ? -fz / len : 0;
                yc[i << 5 | j] = len ? fx / len : 0;
            }
        init = 1;
    }
    Entity *e = &g->player->e;
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    int iy = floor_i(cy);
    int radius = g_options.fancy_graphics ? 10 : 5;
    float ticks = (float)g->ticks + partial;
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.1f);
    glDepthMask(GL_FALSE);
    int mode = -1;
    JRandom r;
    for (int z = ez - radius; z <= ez + radius; z++) {
        for (int x = ex - radius; x <= ex + radius; x++) {
            int idx = (z - ez + 16) * 32 + x - ex + 16;
            double dx = (double)xc[idx] * 0.5, dz = (double)yc[idx] * 0.5;
            int biome = world_get_biome(w, x, z);
            float temp = gen_biome_temperature_at(biome, x, 64, z);
            int snowy = temp < 0.15f;
            if (!snowy && gen_biome_rainfall(biome) <= 0.0f) continue;
            int prec = render_precipitation_height(w, x, z);
            int y0 = ey - radius, y1 = ey + radius;
            if (y0 < prec) y0 = prec;
            if (y1 < prec) y1 = prec;
            int ly = prec < iy ? iy : prec;
            if (y0 == y1) continue;
            jr_seed(&r, (int64_t)(x * x * 3121 + x * 45238971 ^ z * z * 418711 + z * 13761));
            float t = gen_biome_temperature_at(biome, x, y0, z);
            int light = world_get_combined_light(w, x, ly, z, 0);
            if (t >= 0.15f) {
                if (mode != 0) { if (mode >= 0) glEnd(); mode = 0; tex_bind("textures/environment/rain.png"); glBegin(GL_QUADS); }
                double off = -((double)((int)g->ticks + x * x * 3121 + x * 45238971 + z * z * 418711 + z * 13761 & 31) + partial) / 32.0 * (3.0 + jr_next_double(&r));
                double ddx = (double)((float)x + 0.5f) - e->posX, ddz = (double)((float)z + 0.5f) - e->posZ;
                float dist = (float)sqrt(ddx * ddx + ddz * ddz) / (float)radius;
                float a = ((1.0f - dist * dist) * 0.5f + 0.5f) * rain;
                uint32_t lm = rw_lightmap_argb(light);
                glColor4f((float)(lm >> 16 & 255) / 255.0f, (float)(lm >> 8 & 255) / 255.0f, (float)(lm & 255) / 255.0f, a);
                float X = (float)(x - cx), Z = (float)(z - cz), Y0 = (float)(y0 - cy), Y1 = (float)(y1 - cy);
                glTexCoord2d(0.0, y0 * 0.25 + off); glVertex3f(X - (float)dx + 0.5f, Y1, Z - (float)dz + 0.5f);
                glTexCoord2d(1.0, y0 * 0.25 + off); glVertex3f(X + (float)dx + 0.5f, Y1, Z + (float)dz + 0.5f);
                glTexCoord2d(1.0, y1 * 0.25 + off); glVertex3f(X + (float)dx + 0.5f, Y0, Z + (float)dz + 0.5f);
                glTexCoord2d(0.0, y1 * 0.25 + off); glVertex3f(X - (float)dx + 0.5f, Y0, Z - (float)dz + 0.5f);
            } else {
                if (mode != 1) { if (mode >= 0) glEnd(); mode = 1; tex_bind("textures/environment/snow.png"); glBegin(GL_QUADS); }
                double off = -((float)((int)g->ticks & 511) + partial) / 512.0f;
                /* Java evaluates operands left to right; C does not, so sequence the random draws explicitly */
                double r0 = jr_next_double(&r), g0 = jr_next_gaussian(&r);
                double du = r0 + (double)ticks * 0.01 * (double)(float)g0;
                double r1 = jr_next_double(&r), g1 = jr_next_gaussian(&r);
                double dv = r1 + (double)(ticks * (float)g1) * 0.001;
                double ddx = (double)((float)x + 0.5f) - e->posX, ddz = (double)((float)z + 0.5f) - e->posZ;
                float dist = (float)sqrt(ddx * ddx + ddz * ddz) / (float)radius;
                float a = ((1.0f - dist * dist) * 0.3f + 0.5f) * rain;
                int l2 = (light * 3 + 0xF000F0) / 4;
                uint32_t lm = rw_lightmap_argb(l2);
                glColor4f((float)(lm >> 16 & 255) / 255.0f, (float)(lm >> 8 & 255) / 255.0f, (float)(lm & 255) / 255.0f, a);
                float X = (float)(x - cx), Z = (float)(z - cz), Y0 = (float)(y0 - cy), Y1 = (float)(y1 - cy);
                glTexCoord2d(0.0 + du, y0 * 0.25 + off + dv); glVertex3f(X - (float)dx + 0.5f, Y1, Z - (float)dz + 0.5f);
                glTexCoord2d(1.0 + du, y0 * 0.25 + off + dv); glVertex3f(X + (float)dx + 0.5f, Y1, Z + (float)dz + 0.5f);
                glTexCoord2d(1.0 + du, y1 * 0.25 + off + dv); glVertex3f(X + (float)dx + 0.5f, Y0, Z + (float)dz + 0.5f);
                glTexCoord2d(0.0 + du, y1 * 0.25 + off + dv); glVertex3f(X - (float)dx + 0.5f, Y0, Z - (float)dz + 0.5f);
            }
        }
    }
    if (mode >= 0) glEnd();
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    glColor4f(1, 1, 1, 1);
}
