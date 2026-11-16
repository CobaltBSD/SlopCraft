/* render_entities.c - RenderEntityItem, RenderFallingBlock, RenderTNTPrimed, ItemRenderer (first person hand/item),
 * RenderGlobal.drawBlockDamageTexture and EntityRenderer.renderRainSnow. GL 1.1. */
#include "maps.h"
#include "render_tile.h"
#include "game.h"
#include "gui.h"
#include "render.h"
#include "render_gl.h"
#include "mods.h"
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "blocks_internal.h"
#include "particles.h"
#include "sound.h"
#include "events.h"
#include "options.h"
#include "render_mobs.h"
#include "model_entity_hostile.h"
#include "ultrafps.h"   /* UltraFPS mode: render distances and detail */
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
    glShadeModel(GL_FLAT);              /* RenderHelper.enableStandardItemLighting: shadeModel(7424) */
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
}

/* ItemRenderer.setLightmap: the lightmap at the eye position is a colour, not a grey level (white while the lightmap
 * unit is active, which then gets the coordinates instead) */
static void light_rgb(World *w, double x, double y, double z, float *rgb) {
    rm_light_rgb_at(w, floor_i(x), floor_i(y), floor_i(z), rgb);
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

/* RenderItem.isThereOneNegativeScale */
static int one_negative_scale(const float *d) { return (d[6] < 0.0f) ^ (d[7] < 0.0f) ^ (d[8] < 0.0f); }

static void render_item_model_side(const ItemStack *st, Entity *holder, World *w, int slot, const float *light, int left) {
    const BakedModel *m = item_model_for(st, holder, w);
    if (!m) return;
    /* ItemCameraTransforms.getTransform: the left hand has entries of its own, parsed from the model with a fall
     * back to the right-hand ones. applyTransformSide only negates translate X and rotate Y/Z on top of that; it
     * never mirrors, so block/block.json's firstperson_lefthand [0,225,0] becomes +135 degrees rather than the -45
     * that negating the right-hand entry would give. */
    int xf = !left ? slot
           : slot == XFS_THIRD_PERSON ? XFS_THIRD_PERSON_LEFT
           : slot == XFS_FIRST_PERSON ? XFS_FIRST_PERSON_LEFT : slot;
    glPushMatrix();
    apply_display(m, xf, left);
    /* RenderItem.renderItemModel flips the cull face for a transform with an odd number of negative scales - not
     * for the left hand. Flipping the winding per hand drew the off-hand model back faces only, which reads as a
     * mirrored texture. */
    int flip = m->has_display[xf] && one_negative_scale(m->display[xf]);
    if (flip) glCullFace(GL_FRONT);
    glTranslatef(-0.5f, -0.5f, -0.5f);
    if (m->builtin == 1) {
        render_item_stack_builtin(st, slot);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    } else {
        blockrender_item_model_rgb(m, st->id, st->damage, light);
        if (item_has_effect(st)) render_item_glint(m);
    }
    if (flip) glCullFace(GL_BACK);
    glPopMatrix();
}

static void render_item_model(const ItemStack *st, Entity *holder, World *w, int slot, const float *light) {
    render_item_model_side(st, holder, w, slot, light, 0);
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
    float light[3];
    light_rgb(g->world, e->posX, e->posY + e->eyeHeight, e->posZ, light);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    render_item_model_side(st, e, e->world, 4, light, !right);
    glDisable(GL_BLEND);
    glPopMatrix();
}

/* ------------------------------------------------------------------ RenderEntityItem / RenderFallingBlock /
 * RenderTNTPrimed, registered with the RenderManager (render_mobs.c) so they are drawn in entity-list order with the
 * other entities, get their shadows (0.15 / 0.5 / 0.5) and can be drawn by ParticleItemPickup */

/* RenderEntityItem.doRender */
static void item_entity_render(Entity *e, double x, double y, double z, float yaw, float partial) {
    (void)yaw;
    World *w = e->world ? e->world : g_rm.world;
    const BakedModel *m = item_model_for(&e->item, NULL, w);
    if (!m || stack_empty(&e->item)) return;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glPushMatrix();
    glEnable(GL_NORMALIZE);
    glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    standard_item_lighting(1);
    float age = (float)e->age + partial;
    float bob = mh_sin(age / 10.0f + e->hoverStart) * 0.1f + 0.1f;
    float ground_y = m->has_display[1] ? m->display[1][7] : 1.0f;
    glTranslatef((float)x, (float)y + bob + 0.25f * ground_y, (float)z);
    glRotatef((age / 20.0f + e->hoverStart) * 57.295776f, 0, 1, 0);
    int copies = e->item.count > 48 ? 5 : e->item.count > 32 ? 4 : e->item.count > 16 ? 3 : e->item.count > 1 ? 2 : 1;
    if (g_ultrafps && g_ultra.item_lod) copies = 1;   /* UltraFPS "Dropped Items: Fast": one model for any stack */
    /* random seeded with item id + metadata (187 for an empty stack) */
    JRandom r;
    jr_seed(&r, stack_empty(&e->item) ? 187 : (int64_t)(e->item.id + e->item.damage));
    float gz = m->has_display[1] ? m->display[1][8] : 1.0f;
    /* flat items: the copies are spread 0.09375 * ground scale apart along z, centred on the entity */
    if (!m->gui_3d) glTranslatef(0.0f, 0.0f, -0.09375f * (float)(copies - 1) * 0.5f * gz);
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
        render_item_model(&e->item, NULL, w, 1, g_rm.light);
        glPopMatrix();
        if (!m->gui_3d) glTranslatef(0.0f, 0.0f, 0.09375f * gz);
    }
    glDisable(GL_BLEND);
    glPopMatrix();
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
}

/* RenderFallingBlock.doRender: model blocks only, and not once the same state stands at the entity's block */
static void falling_block_render(Entity *e, double x, double y, double z, float yaw, float partial) {
    (void)yaw; (void)partial;
    World *w = e->world ? e->world : g_rm.world;
    BState s = e->fallTile;
    const Block *b = bs_block(s);
    if (b->cls->render_type(b, s) != RENDER_MODEL) return;
    if (w && world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ)) == s) return;
    int bx = floor_i(e->posX), by = floor_i(e->bb.maxY), bz = floor_i(e->posZ);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glPushMatrix();
    glDisable(GL_LIGHTING);
    /* translate(x - bx - 0.5, y - by, z - bz - 0.5) + the model at its block position = the model at x - 0.5 */
    glTranslatef((float)(x - 0.5), (float)y, (float)(z - 0.5));
    blockrender_model_immediate(s, w, bx, by, bz, w ? world_get_combined_light(w, bx, by, bz, 0) : 0xF000F0, NULL, 1.0f);
    glEnable(GL_LIGHTING);
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
}

/* RenderTNTPrimed.doRender: swells over the last 10 fuse ticks, white flash every other 5 ticks */
static void tnt_render(Entity *e, double x, double y, double z, float yaw, float partial) {
    (void)yaw;
    World *w = e->world ? e->world : g_rm.world;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glPushMatrix();
    glTranslatef((float)x, (float)y + 0.5f, (float)z);
    float fuse = (float)e->fuse - partial + 1.0f;
    if (fuse < 10.0f) {
        float s = clampf(1.0f - fuse / 10.0f, 0.0f, 1.0f);
        s *= s;
        s *= s;
        s = 1.0f + s * 0.3f;
        glScalef(s, s, s);
    }
    float flash = (1.0f - fuse / 100.0f) * 0.8f;
    glRotatef(-90.0f, 0, 1, 0);
    glTranslatef(-0.5f, -0.5f, 0.5f);
    glRotatef(90.0f, 0, 1, 0);   /* BlockModelRenderer.renderModelBrightness */
    BState tnt = block_by_id(ID_TNT)->default_state;
    int light = w ? world_get_combined_light(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0) : 0xF000F0;
    blockrender_model_immediate(tnt, w, 0, 0, 0, light, NULL, 1.0f);
    if (e->fuse / 5 % 2 == 0) {
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_LIGHTING);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_DST_ALPHA);
        glColor4f(1.0f, 1.0f, 1.0f, flash);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-3.0f, -3.0f);
        blockrender_model_immediate(tnt, w, 0, 0, 0, -1, NULL, flash);
        glPolygonOffset(0.0f, 0.0f);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glColor4f(1, 1, 1, 1);
        glDisable(GL_BLEND);
        glEnable(GL_LIGHTING);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    }
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
}

void render_entities_register(void) {
    EntityRenderDef d = {0};
    d.type = "minecraft:item"; d.do_render = item_entity_render; d.shadow_size = 0.15f; d.shadow_opaque = 0.75f;
    render_register(&d);
    memset(&d, 0, sizeof d);
    d.type = "minecraft:falling_block"; d.do_render = falling_block_render; d.shadow_size = 0.5f; d.shadow_opaque = 1.0f;
    render_register(&d);
    memset(&d, 0, sizeof d);
    d.type = "minecraft:tnt"; d.do_render = tnt_render; d.shadow_size = 0.5f; d.shadow_opaque = 1.0f;
    render_register(&d);
}

/* the former separate item / falling block / TNT pass: these now go through render_world_entities */
void render_entities(World *w, Player *p, float partial, const Frustum *f) {
    (void)w; (void)p; (void)partial; (void)f;
}

/* ParticleItemPickup.renderParticle -> RenderManager.renderEntity(item, x, y, z, yaw, partial, false): the collected
 * entity (a detached copy) at camera-relative x/y/z, lit by the particle's brightness; standard item lighting stays on
 * afterwards like vanilla leaves it */
void render_particle_entity(Entity *e, double x, double y, double z, float yaw, float partial, int packed_light, int shadow) {
    rm_lightmap_begin();   /* renderLitParticles runs inside enableLightmap; the coordinates are the particle's */
    rm_set_light_packed(packed_light);
    glEnable(GL_LIGHTING);
    rm_render_entity(e, x, y, z, yaw, partial, shadow);
    g_rm.overlay_active = 0;
    rm_lightmap_end();
}

/* ParticleMobAppearance.renderParticle: a ghost elder guardian (spikes in) in front of the camera, fading in and out
 * with 0.05 + 0.5 sin(pi t), full bright, turning from 60 degrees above to 90 below the view over its 30 ticks */
void render_particle_mob_appearance(World *w, Entity *view, float partial, float f8) {
    static Entity *ghost;
    static World *ghost_world;
    if (!ghost || ghost_world != w) {
        if (ghost) entity_free(ghost);
        const EntityType *t = entity_type_by_name("minecraft:elder_guardian");
        ghost = t ? entity_create(w, t) : NULL;
        ghost_world = w;
        if (!ghost) return;
    }
    ghost->rotationYaw = ghost->rotationYawHead = ghost->prevRotationYaw = ghost->prevRotationYawHead = 0.0f;
    ghost->renderYawOffset = ghost->prevRenderYawOffset = 0.0f;
    ghost->rotationPitch = ghost->prevRotationPitch = 0.0f;
    float f10 = 0.05f + 0.5f * mh_sin(f8 * (float)M_PI);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    rm_fullbright();
    glPushMatrix();
    glTranslatef(0.0f, 1.8f, 0.0f);
    glRotatef(180.0f - view->rotationYaw, 0.0f, 1.0f, 0.0f);
    glRotatef(60.0f - 150.0f * f8 - view->rotationPitch, 1.0f, 0.0f, 0.0f);
    glTranslatef(0.0f, -0.4f, -1.5f);
    glScalef(0.42553192f, 0.42553192f, 0.42553192f);
    float saved_alpha = g_rm.alpha;
    g_rm.alpha = f10;
    g_model_guardian_ghost = 1;
    glDisable(GL_LIGHTING);
    rm_render_entity(ghost, 0.0, 0.0, 0.0, 0.0f, partial, 0);
    g_model_guardian_ghost = 0;
    g_rm.alpha = saved_alpha;
    g_rm.overlay_active = 0;
    glPopMatrix();
    glEnable(GL_DEPTH_TEST);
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
    glTranslatef(s * -1.0f, 3.6f, 3.5f);
    glRotatef(s * 120.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(200.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(s * -135.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(s * 5.6f, 0.0f, 0.0f);
    glDisable(GL_CULL_FACE);
    /* the skin is bound and RenderPlayer.renderRightArm / renderLeftArm draws the arm and its sleeve, with the slim
     * arms of an Alex-type skin */
    float rgb[3];
    light_rgb(g->world, p->e.posX, p->e.posY + p->e.eyeHeight, p->e.posZ, rgb);
    render_player_first_person_arm(p, s > 0.0f, rgb);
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

/* ------------------------------------------------------------------ ItemRenderer's equip state
 * One per client, as EntityRenderer.itemRenderer is: it outlives worlds, dimensions and respawns. The shown stacks
 * (itemStackMainHand / itemStackOffHand) are references in vanilla: kept here as copies that carry the shown
 * object's identity (ItemStack.uid), drawn from the live stack while it is still the same object. */
static float equip_main, equip_main_prev, equip_off, equip_off_prev;
static ItemStack shown_main, shown_off;

/* Objects.equals(shown, held): the same ItemStack object (an empty stack is ItemStack.EMPTY). Forge's
 * ForgeHooksClient.shouldCauseReequipAnimation is its negation for every item that keeps Item's default
 * shouldCauseReequipAnimation (!oldStack.equals(newStack)): empty to empty never, empty to a stack always. */
static int same_stack(const ItemStack *shown, const ItemStack *held) {
    if (stack_empty(shown) || stack_empty(held)) return stack_empty(shown) && stack_empty(held);
    return shown->uid == held->uid;
}

static void set_shown(ItemStack *shown, const ItemStack *held) {   /* itemStackMainHand = itemStack */
    if (same_stack(shown, held) && !stack_empty(held)) return;
    stack_free(shown);
    if (stack_empty(held)) { memset(shown, 0, sizeof *shown); return; }
    *shown = stack_copy(held);
    shown->uid = held->uid;   /* the same object */
}

/* the stack the renderer draws for a hand: the live one while it is the shown object (changed in place, as the
 * reference shows it), else the copy of the shown one */
static const ItemStack *shown_stack(const ItemStack *shown, const ItemStack *held) {
    return !stack_empty(shown) && same_stack(shown, held) ? held : shown;
}

/* ItemRenderer.updateEquippedItem, from EntityRenderer.updateRenderer once a tick while the game runs */
void item_renderer_update_equipped(Player *p) {
    equip_main_prev = equip_main;
    equip_off_prev = equip_off;
    const ItemStack *main = player_held(p), *off = &p->offhand;
    if (player_is_rowing_boat(p)) {
        equip_main = clampf(equip_main - 0.4f, 0.0f, 1.0f);
        equip_off = clampf(equip_off - 0.4f, 0.0f, 1.0f);
    } else {
        float f = player_attack_strength(p, 1.0f);   /* getCooledAttackStrength(1.0F) */
        equip_main += clampf((same_stack(&shown_main, main) ? f * f * f : 0.0f) - equip_main, -0.4f, 0.4f);
        equip_off += clampf((float)(same_stack(&shown_off, off) ? 1 : 0) - equip_off, -0.4f, 0.4f);
    }
    if (equip_main < 0.1f) set_shown(&shown_main, main);
    if (equip_off < 0.1f) set_shown(&shown_off, off);
}

/* ItemRenderer.resetEquippedProgress(hand) */
void item_renderer_reset_equipped(int hand) {
    if (hand == 0) equip_main = 0.0f;
    else equip_off = 0.0f;
}

/* the state, for the tests: hand 0 main / 1 off; *prev the previous tick's progress */
float item_renderer_equipped(int hand, float *prev) {
    if (prev) *prev = hand ? equip_off_prev : equip_main_prev;
    return hand ? equip_off : equip_main;
}

/* EntityRenderer.renderHand's matrices: the hand's projection (getFOVModifier without the setting, the far plane at
 * twice the render distance) and an identity view, each shifted for the eye of a "3D Anaglyph" pass */
static void hand_projection(Game *g, Player *p, float partial) {
    int pass = rw_anaglyph_pass();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    if (g_options.anaglyph) glTranslatef((float)(-(pass * 2 - 1)) * 0.07f, 0.0f, 0.0f);
    float fov = rw_fov(g->world, p, partial, 0);
    double zn = 0.05, zf = g_options.render_distance * 16 * 2.0, top = zn * tan(fov * M_PI / 360.0);
    double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
    glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    if (g_options.anaglyph) glTranslatef((float)(pass * 2 - 1) * 0.1f, 0.0f, 0.0f);
}

void render_hand(Game *g, float partial) {
    Player *p = g->player;
    if (!p) return;
    int first = g_options.third_person_view == 0 && !p->sleeping;
    if (!first) {
        /* EntityRenderer.renderHand posts Forge's RenderHandEvent whatever the view; with no hand to draw it is all
         * that happens (what a handler draws, in the hand's projection) */
        if (!g_rm_hand_hook) return;
        hand_projection(g, p, partial);
        g_rm_hand_hook(-1, partial, 0.0f, 0.0f, 0.0f, NULL);
        return;
    }
    if (g_options.hide_gui || p->game_type == 3) {   /* no hand or item, but EntityRenderer.renderHand still draws the overlays */
        hand_projection(g, p, partial);
        glEnable(GL_DEPTH_TEST);
        if (g_rm_hand_hook) g_rm_hand_hook(-1, partial, 0.0f, 0.0f, 0.0f, NULL);
        render_overlays(g, partial);
        return;
    }
    hand_projection(g, p, partial);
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
    /* ForgeHooksClient.renderFirstPersonHand: RenderHandEvent, which a handler cancels to draw the hand itself */
    if (g_rm_hand_hook && g_rm_hand_hook(-1, partial, 0.0f, 0.0f, 0.0f, NULL)) {
        glPopMatrix();
        glColor4f(1, 1, 1, 1);
        render_overlays(g, partial);
        return;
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
    /* renderItemInFirstPerson(partial): f6 / f8, one per hand */
    float equip = 1.0f - (equip_main_prev + (equip_main - equip_main_prev) * partial);
    float equip_o = 1.0f - (equip_off_prev + (equip_off - equip_off_prev) * partial);
    glEnable(GL_NORMALIZE);
    glEnable(GL_DEPTH_TEST);
    rm_lightmap_begin();   /* EntityRenderer.renderHand: enableLightmap around renderItemInFirstPerson */
    /* itemStackMainHand / itemStackOffHand: what is shown, which lags the held stacks while they re-equip */
    const ItemStack *held = shown_stack(&shown_main, player_held(p));
    const ItemStack *held_off = shown_stack(&shown_off, &p->offhand);
    /* renderItemInFirstPerson(partial): a bow being drawn hides the other hand */
    int draw_main = 1, draw_off = 1;
    if (player_is_hand_active(p)) {
        int ah = player_active_hand(p);
        const ItemStack *active = ah ? &p->offhand : player_held(p);   /* getActiveItemStack */
        if (item_use_action(active) == 4) { draw_main = ah == 0; draw_off = !draw_main; }
    }
    int swing_hand = e->swinging_hand;
    /* ForgeHooksClient.renderSpecificFirstPersonHand: RenderSpecificHandEvent for each hand that is drawn, which a
     * handler cancels to draw that hand's item itself */
    if (draw_main && g_rm_hand_hook && g_rm_hand_hook(0, partial, pitch, swing_hand == 0 ? swing : 0.0f, equip, held)) draw_main = 0;
    if (draw_off && g_rm_hand_hook && g_rm_hand_hook(1, partial, pitch, swing_hand == 1 ? swing : 0.0f, equip_o, held_off)) draw_off = 0;
    if (draw_main) {
        float s = swing_hand == 0 ? swing : 0.0f;
        glPushMatrix();
        if (stack_empty(held)) render_arm(g, p, equip, s);
        else if (maps_stack_is_map(held) && stack_empty(held_off)) render_map_first_person(p, partial, pitch, equip, s, held);
        else if (maps_stack_is_map(held)) render_map_first_person_side(p, equip, g_options.main_hand_right, s, held);
        else render_held_item_first_person(g, p, partial, 0, s, held, equip);
        glPopMatrix();
    }
    if (draw_off && !stack_empty(held_off)) {
        float s = swing_hand == 1 ? swing : 0.0f;
        if (maps_stack_is_map(held_off)) {
            glPushMatrix();
            render_map_first_person_side(p, equip_o, !g_options.main_hand_right, s, held_off);
            glPopMatrix();
        } else {
            render_held_item_first_person(g, p, partial, 1, s, held_off, equip_o);
        }
    }
    rm_lightmap_end();
    standard_item_lighting(0);
    glDisable(GL_NORMALIZE);
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
    render_overlays(g, partial);
}

/* ------------------------------------------------------------------ RenderGlobal.damagedBlocks
 * One DestroyBlockProgress per breaker entity id: the local player (PlayerControllerMP sends its own progress every
 * tick), other players (SPacketBlockBreakAnim) and mobs breaking doors (EntityAIBreakDoor, through
 * ServerWorldEventHandler in single player). Entries older than 400 cloud ticks are dropped every 20 ticks, entries
 * more than 32 blocks from the camera when drawn. Kept in java.util.HashMap<Integer> iteration order (the key's bucket,
 * then insertion order), which is the draw order. */
typedef struct { int breaker, x, y, z, damage, tick, order; } DamagedBlock;
#define MAX_DAMAGED 256
static DamagedBlock damaged[MAX_DAMAGED];
static int damaged_n, damaged_order;
static int cloud_tick_counter;           /* RenderGlobal.cloudTickCounter (updateClouds, once per client tick) */
static World *damaged_world;

static void damaged_remove_at(int i) {
    memmove(&damaged[i], &damaged[i + 1], sizeof damaged[0] * (size_t)(damaged_n - i - 1));
    damaged_n--;
}

static void damaged_check_world(World *w) {
    if (w != damaged_world) { damaged_n = 0; damaged_world = w; }   /* setWorldAndLoadRenderers clears the map */
}

/* RenderGlobal.sendBlockBreakProgress: progress 0..9 creates / moves / updates the breaker's entry, anything else
 * removes it */
static void render_block_break_progress(int breaker, int x, int y, int z, int progress) {
    int i;
    for (i = 0; i < damaged_n; i++) if (damaged[i].breaker == breaker) break;
    if (progress < 0 || progress >= 10) {
        if (i < damaged_n) damaged_remove_at(i);
        return;
    }
    if (i < damaged_n && (damaged[i].x != x || damaged[i].y != y || damaged[i].z != z)) {
        /* a new DestroyBlockProgress for another block: HashMap.put replaces the value but keeps the node's place */
        damaged[i].x = x; damaged[i].y = y; damaged[i].z = z;
    }
    if (i == damaged_n) {
        if (damaged_n == MAX_DAMAGED) return;
        DamagedBlock *d = &damaged[damaged_n++];
        memset(d, 0, sizeof *d);
        d->breaker = breaker; d->x = x; d->y = y; d->z = z;
        d->order = damaged_order++;
    }
    damaged[i].damage = progress;
    damaged[i].tick = cloud_tick_counter;
}

/* NetHooks.block_break_progress: NetHandlerPlayClient.handleBlockBreakAnim */
void render_block_break_hook(Game *g, int breaker, int x, int y, int z, int progress) {
    if (g && g->world) damaged_check_world(g->world);
    render_block_break_progress(breaker, x, y, z, progress);
}

/* WorldServer.sendBlockBreakProgress -> ServerWorldEventHandler: a world the server owns tells its players with
 * SPacketBlockBreakAnim (server_send.c); a world of nobody's (a test's own) shows it to the local player when the
 * block is within 32 blocks of it */
void world_send_block_break_progress(World *w, int breaker, int x, int y, int z, int progress) {
    if (g_block_break_progress_hook && g_block_break_progress_hook(w, breaker, x, y, z, progress)) return;
    Player *p = g_game.player;
    if (!p || p->e.world != w || p->e.id == breaker) return;
    double dx = (double)x - p->e.posX, dy = (double)y - p->e.posY, dz = (double)z - p->e.posZ;
    if (!(dx * dx + dy * dy + dz * dz < 1024.0)) return;
    damaged_check_world(w);
    render_block_break_progress(breaker, x, y, z, progress);
}

/* RenderGlobal.updateClouds: the counter and the 400-tick cleanup every 20 ticks */
void render_damage_tick(void) {
    ++cloud_tick_counter;
    if (cloud_tick_counter % 20 == 0)
        for (int i = 0; i < damaged_n;) {
            if (cloud_tick_counter - damaged[i].tick > 400) damaged_remove_at(i);
            else i++;
        }
}

/* HashMap<Integer, V> iteration: buckets by (h ^ h >>> 16) & (capacity - 1), insertion order within a bucket; the
 * table grows (x2 from 16) when size exceeds 3/4 of it */
static int damaged_cmp_cap;
static int damaged_bucket(int key) { unsigned h = (unsigned)key; h ^= h >> 16; return (int)(h & (unsigned)(damaged_cmp_cap - 1)); }
static int damaged_cmp(const void *a, const void *b) {
    const DamagedBlock *x = a, *y = b;
    int bx = damaged_bucket(x->breaker), by = damaged_bucket(y->breaker);
    if (bx != by) return bx < by ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

/* PlayerControllerMP.onPlayerDamageBlock / resetBlockRemoving: the local player's own entry */
static void damaged_update_local(void) {
    Player *p = g_game.player;
    if (!p || !g_game.world) return;
    damaged_check_world(g_game.world);
    if (p->is_hitting && p->cur_block_damage > 0.0f)
        render_block_break_progress(p->e.id, p->dig_x, p->dig_y, p->dig_z, (int)(p->cur_block_damage * 10.0f) - 1);
    else
        render_block_break_progress(p->e.id, 0, 0, 0, -1);
}

static void damaged_sort(void) {
    int cap = 16;
    while (damaged_n > cap * 3 / 4) cap *= 2;
    damaged_cmp_cap = cap;
    qsort(damaged, (size_t)damaged_n, sizeof damaged[0], damaged_cmp);
}

/* the entries (x, y, z, stage) in HashMap iteration order, for the block entity destroy pass */
int render_damaged_list(int (*out)[4], int max) {
    damaged_update_local();
    damaged_sort();
    int n = damaged_n < max ? damaged_n : max;
    for (int i = 0; i < n; i++) {
        out[i][0] = damaged[i].x; out[i][1] = damaged[i].y; out[i][2] = damaged[i].z; out[i][3] = damaged[i].damage;
    }
    return n;
}

/* RenderGlobal.drawBlockDamageTexture */
void render_block_damage(Game *g, float partial) {
    Player *p = g->player;
    World *w = g->world;
    (void)p;
    damaged_check_world(w);
    damaged_update_local();
    if (!damaged_n) return;
    damaged_sort();
    Entity *e = rw_view_entity(p);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    /* renderWorldPass: blend on, the atlas without mipmaps (setBlurMipmap(false, false)); preRenderDamagedBlocks:
     * DST_COLOR / SRC_COLOR blending, colour (1, 1, 1, 0.5), polygon offset -3, alpha test 0.1 */
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
    glColor4f(1.0f, 1.0f, 1.0f, 0.5f);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-3.0f, -3.0f);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    for (int i = 0; i < damaged_n;) {
        DamagedBlock *d = &damaged[i];
        double dx = (double)d->x - cx, dy = (double)d->y - cy, dz = (double)d->z - cz;
        BState s = world_get_state(w, d->x, d->y, d->z);
        int id = BS_ID(s);
        /* chests, ender chests, signs and skulls show their stage through the block entity renderer */
        if (id == 54 || id == 146 || id == 130 || id == 63 || id == 68 || id == 144) { i++; continue; }
        if (dx * dx + dy * dy + dz * dz > 1024.0) { damaged_remove_at(i); continue; }
        i++;
        if (blk_material(s) == &MAT_AIR) continue;
        char name[64];
        snprintf(name, sizeof name, "blocks/destroy_stage_%d", d->damage);
        int si = models_find_sprite(name);
        if (si < 0) continue;
        glPushMatrix();
        glTranslatef((float)((double)d->x - cx), (float)((double)d->y - cy), (float)((double)d->z - cz));
        BState actual = world_get_actual_state(w, d->x, d->y, d->z);
        blockrender_model_immediate(actual, w, d->x, d->y, d->z, -1, models_sprite(si), 0.5f);
        glPopMatrix();
    }
    glPolygonOffset(0.0f, 0.0f);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    models_restore_atlas_filter();
}

/* ------------------------------------------------------------------ rain and snow */

/* Chunk.getPrecipitationHeight: first block from the top that blocks movement or is liquid, cached per column in
 * Chunk.precipitation_height (world.c resets entries to -999 when a block in the column changes). Unlike the light
 * heightmap this stops at glass, so rain does not fall through glass roofs. */
static int render_precipitation_height(World *w, int x, int z) {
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
        int px = bx + jr_int_diff(&r, 10);
        int pz = bz + jr_int_diff(&r, 10);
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
    /* EntityRenderer.renderRainSnow: WorldProvider.getWeatherRenderer, when there is one, draws instead */
    if (mods_sky_render(w->dimension, MOD_SKY_WEATHER, partial)) return;
    /* no dimension test: renderRainSnow draws wherever the client world's rain strength is above 0 and the biome
     * rains or snows - in the Nether and the End neither ever holds (World.updateWeather needs provider.hasSkyLight,
     * and Hell and Sky have rain disabled), and a mod's dimension rains like vanilla would draw it */
    static int64_t last_tick = -1;
    if (g->player && g->ticks != last_tick) { last_tick = g->ticks; add_rain_particles(g); }
    if (!UF_ON(weather)) return;   /* UltraFPS "Weather: OFF": no rain or snow drawn; the splashes and the sound stay */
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
                if (mode != 0) { if (mode >= 0) rb_end(); mode = 0; tex_bind("textures/environment/rain.png"); rb_begin(GL_QUADS); }
                double off = -((double)((int)g->ticks + x * x * 3121 + x * 45238971 + z * z * 418711 + z * 13761 & 31) + partial) / 32.0 * (3.0 + jr_next_double(&r));
                double ddx = (double)((float)x + 0.5f) - e->posX, ddz = (double)((float)z + 0.5f) - e->posZ;
                float dist = (float)sqrt(ddx * ddx + ddz * ddz) / (float)radius;
                float a = ((1.0f - dist * dist) * 0.5f + 0.5f) * rain;
                uint32_t lm = rw_lightmap_argb(light);
                rb_color4f((float)(lm >> 16 & 255) / 255.0f, (float)(lm >> 8 & 255) / 255.0f, (float)(lm & 255) / 255.0f, a);
                float X = (float)(x - cx), Z = (float)(z - cz), Y0 = (float)(y0 - cy), Y1 = (float)(y1 - cy);
                rb_texcoord2d(0.0, y0 * 0.25 + off); rb_vertex3f(X - (float)dx + 0.5f, Y1, Z - (float)dz + 0.5f);
                rb_texcoord2d(1.0, y0 * 0.25 + off); rb_vertex3f(X + (float)dx + 0.5f, Y1, Z + (float)dz + 0.5f);
                rb_texcoord2d(1.0, y1 * 0.25 + off); rb_vertex3f(X + (float)dx + 0.5f, Y0, Z + (float)dz + 0.5f);
                rb_texcoord2d(0.0, y1 * 0.25 + off); rb_vertex3f(X - (float)dx + 0.5f, Y0, Z - (float)dz + 0.5f);
            } else {
                if (mode != 1) { if (mode >= 0) rb_end(); mode = 1; tex_bind("textures/environment/snow.png"); rb_begin(GL_QUADS); }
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
                rb_color4f((float)(lm >> 16 & 255) / 255.0f, (float)(lm >> 8 & 255) / 255.0f, (float)(lm & 255) / 255.0f, a);
                float X = (float)(x - cx), Z = (float)(z - cz), Y0 = (float)(y0 - cy), Y1 = (float)(y1 - cy);
                rb_texcoord2d(0.0 + du, y0 * 0.25 + off + dv); rb_vertex3f(X - (float)dx + 0.5f, Y1, Z - (float)dz + 0.5f);
                rb_texcoord2d(1.0 + du, y0 * 0.25 + off + dv); rb_vertex3f(X + (float)dx + 0.5f, Y1, Z + (float)dz + 0.5f);
                rb_texcoord2d(1.0 + du, y1 * 0.25 + off + dv); rb_vertex3f(X + (float)dx + 0.5f, Y0, Z + (float)dz + 0.5f);
                rb_texcoord2d(0.0 + du, y1 * 0.25 + off + dv); rb_vertex3f(X - (float)dx + 0.5f, Y0, Z - (float)dz + 0.5f);
            }
        }
    }
    if (mode >= 0) rb_end();
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    glColor4f(1, 1, 1, 1);
}

/* RenderGlobal.renderWorldBorder: the forcefield on each side of the border closer than the render distance, from
 * y 0 to 256, in the colour of its state (EnumBorderStatus: blue standing, green growing, red shrinking), fading in
 * as (1 - distance / renderDistance)^4, its texture scrolling diagonally once every three seconds. Drawn after the
 * weather and before the translucent blocks, as EntityRenderer.renderWorldPass does, additively
 * (SRC_ALPHA, ONE) with the fog the world pass left on. */
void render_world_border(Game *g, float partial) {
    World *w = g->world;
    Entity *e = rw_view_entity(g->player);   /* renderWorldBorder(renderViewEntity, ...): the spectated entity's */
    WorldBorder *b = world_border(w);
    double range = (double)(g_options.render_distance * 16);
    if (e->posX < wb_max_x(b) - range && e->posX > wb_min_x(b) + range && e->posZ < wb_max_z(b) - range &&
        e->posZ > wb_min_z(b) + range)
        return;
    double alpha = pow(1.0 - wb_closest_distance(b, e->posX, e->posZ) / range, 4.0);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    tex_bind("textures/misc/forcefield.png");
    glDepthMask(GL_FALSE);
    int color = wb_status_color(wb_status(b));
    glColor4f((float)(color >> 16 & 255) / 255.0f, (float)(color >> 8 & 255) / 255.0f, (float)(color & 255) / 255.0f, (float)alpha);
    glPolygonOffset(-3.0f, -3.0f);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    float t = (float)((int64_t)(plat_time() * 1000.0) % 3000) / 3000.0f;   /* Minecraft.getSystemTime() % 3000 */
    float top = (float)(256.0 - cy), bottom = (float)(0.0 - cy);
    double min_x = wb_min_x(b), max_x = wb_max_x(b), min_z = wb_min_z(b), max_z = wb_max_z(b);
    rb_begin(GL_QUADS);
    for (int side = 0; side < 4; side++) {
        int along_z = side < 2;                      /* the east and west walls run along z */
        double edge = side == 0 ? max_x : side == 1 ? min_x : side == 2 ? max_z : min_z;
        double eye = along_z ? cx : cz;
        if (side == 0 || side == 2 ? !(eye > edge - range) : !(eye < edge + range)) continue;
        double from = along_z ? fmax((double)floor_i(cz - range), min_z) : fmax((double)floor_i(cx - range), min_x);
        double to = along_z ? fmin(ceil(cz + range), max_z) : fmin(ceil(cx + range), max_x);
        float u = 0.0f;
        for (double p = from; p < to; p += 1.0, u += 0.5f) {
            double len = fmin(1.0, to - p);
            float du = (float)len * 0.5f;
            double p0 = p, p1 = p + len;
            float a0 = along_z ? (float)(edge - cx) : (float)(p0 - cx), b0 = along_z ? (float)(p0 - cz) : (float)(edge - cz);
            float a1 = along_z ? (float)(edge - cx) : (float)(p1 - cx), b1 = along_z ? (float)(p1 - cz) : (float)(edge - cz);
            rb_texcoord2f(t + u, t + 0.0f);       rb_vertex3f(a0, top, b0);
            rb_texcoord2f(t + du + u, t + 0.0f);  rb_vertex3f(a1, top, b1);
            rb_texcoord2f(t + du + u, t + 128.0f); rb_vertex3f(a1, bottom, b1);
            rb_texcoord2f(t + u, t + 128.0f);     rb_vertex3f(a0, bottom, b0);
        }
    }
    rb_end();
    glEnable(GL_CULL_FACE);
    glPolygonOffset(0.0f, 0.0f);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    glDepthMask(GL_TRUE);
}
