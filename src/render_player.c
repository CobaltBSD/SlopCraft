/* render_player.c - RenderPlayer (ModelPlayer, default and slim, with LayerBipedArmor, LayerHeldItem, LayerArrow,
 * LayerDeadmau5Head, LayerCape, LayerCustomHead, LayerElytra and LayerEntityOnShoulder), RenderPlayer.renderRightArm /
 * renderLeftArm for the first-person hand, and GuiInventory.drawEntityOnScreen. Skins come from skins.c: the player
 * list entry's textures when the launcher's cache holds them, else DefaultPlayerSkin for the UUID (Steve, or Alex
 * with the slim arms for half of all UUIDs). */
#include "render_mobs.h"
#include "options.h"
#include "item.h"
#include "model_entity_passive.h"
#include "net.h"               /* another player's bed (SPacketUseBed) */
#include "skins.h"
#include <string.h>
#include <math.h>

int item_use_action(const ItemStack *s);

static LivingRenderer *g_player_renderer;     /* RenderManager.playerRenderer, skinMap "default" */
static LivingRenderer *g_slim_renderer;       /* skinMap "slim": new RenderPlayer(renderManager, true) */

#define wearing(e, part) skins_wearing(e, part)
enum { PART_CAPE = SKIN_PART_CAPE, PART_JACKET = SKIN_PART_JACKET, PART_LEFT_SLEEVE = SKIN_PART_LEFT_SLEEVE,
       PART_RIGHT_SLEEVE = SKIN_PART_RIGHT_SLEEVE, PART_LEFT_PANTS = SKIN_PART_LEFT_PANTS,
       PART_RIGHT_PANTS = SKIN_PART_RIGHT_PANTS, PART_HAT = SKIN_PART_HAT };

/* RenderPlayer.setModelVisibilities */
static void set_model_visibilities(LivingRenderer *r, Entity *e) {
    ModelPlayer *mp = (ModelPlayer *)r->model;
    Player *p = e->player;
    int spectator = p ? p->game_type == 3 : entity_is_spectator(e);
    if (spectator) {
        mdl_player_set_visible(mp, 0);
        mp->b.head->show = 1;
        mp->b.headwear->show = 1;
        return;
    }
    mdl_player_set_visible(mp, 1);
    mp->b.headwear->show = (unsigned char)wearing(e, PART_HAT);
    mp->body_wear->show = (unsigned char)wearing(e, PART_JACKET);
    mp->left_legwear->show = (unsigned char)wearing(e, PART_LEFT_PANTS);
    mp->right_legwear->show = (unsigned char)wearing(e, PART_RIGHT_PANTS);
    mp->left_armwear->show = (unsigned char)wearing(e, PART_LEFT_SLEEVE);
    mp->right_armwear->show = (unsigned char)wearing(e, PART_RIGHT_SLEEVE);
    mp->b.is_sneak = entity_is_sneaking(e);
    const ItemStack *main = ent_equipment(e, 0), *off = ent_equipment(e, 1);
    ArmPose a = ARM_EMPTY, a2 = ARM_EMPTY;
    int in_use = p ? p->item_in_use_count > 0 : ent_int(e, "hand_active", 0);
    if (!stack_empty(main)) {
        a = ARM_ITEM;
        if (in_use) {
            int act = item_use_action(main);
            if (act == 3) a = ARM_BLOCK;
            else if (act == 4) a = ARM_BOW_AND_ARROW;
        }
    }
    if (!stack_empty(off)) {
        a2 = ARM_ITEM;
        if (in_use && item_use_action(off) == 3) a2 = ARM_BLOCK;
    }
    if (!rm_main_hand_left(e)) {   /* getPrimaryHand() == RIGHT */
        mp->b.right_arm_pose = a;
        mp->b.left_arm_pose = a2;
    } else {
        mp->b.right_arm_pose = a2;
        mp->b.left_arm_pose = a;
    }
}

/* EntityPlayer.isPlayerSleeping for any player: the local / server player's own state, or another player's from
 * SPacketUseBed (net_client.c); *bx..*bz get the bed (EntityPlayer.bedLocation) */
static int player_sleeping_in(Entity *e, int *bx, int *by, int *bz) {
    Player *p = e->player;
    if (p) {
        if (!p->sleeping || p->dead) return 0;
        *bx = p->bed_x; *by = p->bed_y; *bz = p->bed_z;
        return 1;
    }
    return e->health > 0.0f && net_player_entity_bed(e, bx, by, bz);
}

/* the bed's facing (Facing), -1 when the block is not a bed */
static int bed_facing(Entity *e, int bx, int by, int bz) {
    World *w = e->world ? e->world : g_rm.world;
    BState bs = w ? world_get_state(w, bx, by, bz) : 0;
    return w && BS_ID(bs) == 26 ? bs_get(bs, &PROP_HFACING) + 2 : -1;
}

static void player_do_render_as(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    double d4 = y;
    if (entity_is_sneaking(e)) d4 -= 0.125;
    /* RenderPlayer.renderLivingAt: a sleeping player is drawn at its renderOffset (EntityPlayer.setRenderOffsetFor-
     * Sleep: 1.8 blocks back from the head end of the bed) */
    int bx, by, bz;
    if (player_sleeping_in(e, &bx, &by, &bz)) {
        int f = bed_facing(e, bx, by, bz);
        if (f >= 0) { x += -1.8 * (double)FACE_DX[f]; z += -1.8 * (double)FACE_DZ[f]; }
    }
    set_model_visibilities(r, e);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);   /* GlStateManager.Profile.PLAYER_SKIN */
    rl_do_render(r, e, x, d4, z, yaw, partial);
    glDisable(GL_BLEND);
}

/* RenderManager.getEntityRenderObject: AbstractClientPlayer.getSkinType picks the "default" or the "slim" renderer;
 * Forge's RenderPlayer.doRender posts RenderPlayerEvent.Pre before it all (a handler may cancel the drawing) and
 * RenderPlayerEvent.Post after */
static void player_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    PlayerSkin sk;
    if (g_rm_render_event_hook && g_rm_render_event_hook(e, 1, 0, x, y, z, partial)) return;
    skins_for_entity(e, &sk);
    player_do_render_as(sk.slim && g_slim_renderer ? g_slim_renderer : r, e, x, y, z, yaw, partial);
    if (g_rm_render_event_hook) g_rm_render_event_hook(e, 1, 1, x, y, z, partial);
}

static void player_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.9375f, 0.9375f, 0.9375f);
}

static void player_apply_rotations(LivingRenderer *r, Entity *e, float age, float yaw, float partial) {
    int bx, by, bz;
    if (player_sleeping_in(e, &bx, &by, &bz)) {
        /* EntityPlayer.getBedOrientationInDegrees */
        float bed = 0.0f;
        switch (bed_facing(e, bx, by, bz)) {
        case FACE_SOUTH: bed = 90.0f; break;
        case FACE_WEST: bed = 0.0f; break;
        case FACE_NORTH: bed = 270.0f; break;
        case FACE_EAST: bed = 180.0f; break;
        default: break;
        }
        glRotatef(bed, 0.0f, 1.0f, 0.0f);
        glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(270.0f, 0.0f, 1.0f, 0.0f);
        return;
    }
    rl_apply_rotations_default(r, e, age, yaw, partial);
    if (entity_is_elytra_flying(e)) {
        /* RenderPlayer.applyRotations while gliding: the body pitched along the look (eased in over the first ten
         * ticks of flight), then turned from the look towards the direction of travel */
        float f4 = (float)entity_get_int(e, "ticks_elytra_flying", 0) + partial;
        float f5 = clampf(f4 * f4 / 100.0f, 0.0f, 1.0f);
        glRotatef(f5 * (-90.0f - e->rotationPitch), 1.0f, 0.0f, 0.0f);
        Vec3d look = entity_look(e, partial);
        double d = e->motionX * e->motionX + e->motionZ * e->motionZ;
        double d2 = look.x * look.x + look.z * look.z;
        if (d > 0.0 && d2 > 0.0) {
            double d3 = (e->motionX * look.x + e->motionZ * look.z) / (sqrt(d) * sqrt(d2));
            double d4 = e->motionX * look.z - e->motionZ * look.x;
            double sign = d4 > 0.0 ? 1.0 : d4 < 0.0 ? -1.0 : 0.0;   /* Math.signum */
            glRotatef((float)(sign * acos(d3)) * 180.0f / (float)M_PI, 0.0f, 1.0f, 0.0f);
        }
    }
}

/* LayerArrow: arrows stuck in the player, placed on random model boxes (java.util.Random seeded by entity id) */
static void layer_arrow(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    int n = ent_int(e, "arrows_in", 0);
    if (n <= 0) return;
    const EntityRenderDef *d = render_lookup("minecraft:arrow");
    if (!d || !d->do_render) return;
    Model *m = r->model;
    if (m->part_count <= 0) return;
    static Entity arrow;
    memset(&arrow, 0, sizeof arrow);
    arrow.kind = ENT_ARROW;
    arrow.world = e->world;
    arrow.posX = e->posX; arrow.posY = e->posY; arrow.posZ = e->posZ;
    arrow.width = arrow.height = 0.5f;
    JRandom rnd;
    jr_seed(&rnd, (int64_t)e->id);
    rm_lighting(0);
    for (int i = 0; i < n; i++) {
        glPushMatrix();
        MPart *p = m->parts[jr_next_int_n(&rnd, m->part_count)];
        if (p->box_count <= 0) { glPopMatrix(); continue; }
        const float *b = p->box_bounds + 6 * jr_next_int_n(&rnd, p->box_count);
        mp_post_render(p, 0.0625f);
        float f8 = jr_next_float(&rnd), f9 = jr_next_float(&rnd), f10 = jr_next_float(&rnd);
        glTranslatef((b[0] + (b[3] - b[0]) * f8) / 16.0f, (b[1] + (b[4] - b[1]) * f9) / 16.0f, (b[2] + (b[5] - b[2]) * f10) / 16.0f);
        f8 = f8 * 2.0f - 1.0f;
        f9 = f9 * 2.0f - 1.0f;
        f10 = f10 * 2.0f - 1.0f;
        f8 *= -1.0f;
        f10 *= -1.0f;
        float f14 = (float)sqrt(f8 * f8 + f10 * f10);
        f9 *= -1.0f;
        arrow.rotationYaw = arrow.prevRotationYaw = (float)(atan2(f8, f10) * 57.2957763671875);
        arrow.rotationPitch = arrow.prevRotationPitch = (float)(atan2(f9, f14) * 57.2957763671875);
        d->do_render(&arrow, 0.0, 0.0, 0.0, 0.0f, partial);
        glPopMatrix();
    }
    rm_lighting(1);
}

/* LayerDeadmau5Head: the two ears, for a player named deadmau5 (hasSkin is true for anyone with a player list
 * entry: NetworkPlayerInfo.getLocationSkin falls back to the default skin, never null) */
static void layer_deadmau5(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)data;
    const char *name = net_player_entity_name(e);
    if (!name || strcmp(name, "deadmau5") || e->invisible) return;
    PlayerSkin sk;
    skins_for_entity(e, &sk);
    if (!sk.has_info) return;
    ModelPlayer *mp = (ModelPlayer *)r->model;
    rm_bind(sk.skin);
    for (int i = 0; i < 2; i++) {
        float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial -
                    (e->prevRenderYawOffset + (e->renderYawOffset - e->prevRenderYawOffset) * partial);
        float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
        glPushMatrix();
        glRotatef(yaw, 0.0f, 1.0f, 0.0f);
        glRotatef(pitch, 1.0f, 0.0f, 0.0f);
        glTranslatef(0.375f * (float)(i * 2 - 1), 0.0f, 0.0f);
        glTranslatef(0.0f, -0.375f, 0.0f);
        glRotatef(-pitch, 1.0f, 0.0f, 0.0f);
        glRotatef(-yaw, 0.0f, 1.0f, 0.0f);
        glScalef(1.3333334f, 1.3333334f, 1.3333334f);
        /* ModelPlayer.renderDeadmau5Head: the head's angles, rotation point at the origin */
        mp_copy_angles(mp->b.head, mp->deadmau5);
        mp->deadmau5->rpx = 0.0f;
        mp->deadmau5->rpy = 0.0f;
        rm_part_render(mp->deadmau5, f7);
        glPopMatrix();
    }
}

/* EntityPlayer.updateCape, once a tick, and EntityOtherPlayerMP's cameraYaw for another player (the local player's
 * is the player's own); run from the renderer when the entity's tick count has moved on */
static void cape_tick(Entity *e) {
    if (e->cape_tick == e->ticksExisted) return;
    e->cape_tick = e->ticksExisted;
    double pos[3] = {e->posX, e->posY, e->posZ};
    for (int i = 0; i < 3; i++) {
        e->prev_chasing[i] = e->chasing[i];
        double d = pos[i] - e->chasing[i];
        if (d > 10.0 || d < -10.0) e->prev_chasing[i] = e->chasing[i] = pos[i];
        e->chasing[i] += d * 0.25;
    }
    if (!e->player) {
        e->cape_prev_camera_yaw = e->cape_camera_yaw;
        float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        if (f > 0.1f) f = 0.1f;
        if (!e->onGround || e->health <= 0.0f) f = 0.0f;
        e->cape_camera_yaw += (f - e->cape_camera_yaw) * 0.4f;
    }
}

/* LayerCape */
static void layer_cape(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)data;
    cape_tick(e);
    PlayerSkin sk;
    skins_for_entity(e, &sk);
    if (!sk.has_info || e->invisible || !wearing(e, PART_CAPE) || !sk.cape) return;
    const ItemStack *chest = ent_equipment(e, 4);
    if (!stack_empty(chest) && chest->id == 443) return;   /* an elytra takes the cape's place */
    ModelPlayer *mp = (ModelPlayer *)r->model;
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    rm_bind(sk.cape);
    glPushMatrix();
    glTranslatef(0.0f, 0.0f, 0.125f);
    double cx = e->prev_chasing[0], cy = e->prev_chasing[1], cz = e->prev_chasing[2];
    double nx = e->chasing[0], ny = e->chasing[1], nz = e->chasing[2];
    double d0 = cx + (nx - cx) * (double)partial - (e->prevPosX + (e->posX - e->prevPosX) * (double)partial);
    double d1 = cy + (ny - cy) * (double)partial - (e->prevPosY + (e->posY - e->prevPosY) * (double)partial);
    double d2 = cz + (nz - cz) * (double)partial - (e->prevPosZ + (e->posZ - e->prevPosZ) * (double)partial);
    float fy = e->prevRenderYawOffset + (e->renderYawOffset - e->prevRenderYawOffset) * partial;
    double d3 = (double)mh_sin(fy * 0.017453292f);
    double d4 = (double)(-mh_cos(fy * 0.017453292f));
    float f1 = (float)d1 * 10.0f;
    f1 = clampf(f1, -6.0f, 32.0f);
    float fa = (float)(d0 * d3 + d2 * d4) * 100.0f;
    float fb = (float)(d0 * d4 - d2 * d3) * 100.0f;
    if (fa < 0.0f) fa = 0.0f;
    float ccy, pcy;
    if (e->player) { ccy = e->player->camera_yaw; pcy = e->player->prev_camera_yaw; }
    else { ccy = e->cape_camera_yaw; pcy = e->cape_prev_camera_yaw; }
    float fc = pcy + (ccy - pcy) * partial;
    f1 += mh_sin((e->prevDistanceWalkedModified + (e->distanceWalkedModified - e->prevDistanceWalkedModified) * partial) * 6.0f) * 32.0f * fc;
    if (entity_is_sneaking(e)) f1 += 25.0f;
    glRotatef(6.0f + fa / 2.0f + f1, 1.0f, 0.0f, 0.0f);
    glRotatef(fb / 2.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(-fb / 2.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
    rm_part_render(mp->cape, f7);   /* ModelPlayer.renderCape */
    glPopMatrix();
}

/* LayerElytra's texture for a player: its elytra texture, else its cape when worn, else the plain elytra */
const char *render_player_elytra_texture(Entity *e) {
    PlayerSkin sk;
    skins_for_entity(e, &sk);
    if (sk.has_info && sk.elytra) return sk.elytra;
    if (sk.has_info && sk.cape && wearing(e, PART_CAPE)) return sk.cape;
    return NULL;
}

/* LayerEntityOnShoulder: a parrot sitting on a shoulder slot, drawn with its own ModelParrot (state STANDING, since
 * the holder is not an EntityParrot) 0.4 to the side and 1.5 (1.3 sneaking) above the model origin, age 0. */
static void layer_entity_on_shoulder(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float f7, void *data) {
    (void)r; (void)f4; (void)data;
    static Model *models[2];
    static const char *const T[5] = {"textures/entity/parrot/parrot_red_blue.png", "textures/entity/parrot/parrot_blue.png",
                                     "textures/entity/parrot/parrot_green.png", "textures/entity/parrot/parrot_yellow_blue.png",
                                     "textures/entity/parrot/parrot_grey.png"};
    for (int side = 0; side < 2; side++) {               /* left first, like doRenderLayer */
        const Nbt *tag = entity_player_shoulder(e, side);
        if (!tag) continue;
        const char *id = nbt_string(tag, "id", "");
        if (strcmp(id, "minecraft:parrot") && strcmp(id, "parrot")) continue;   /* only parrots have a shoulder model */
        if (!models[side]) models[side] = mdl_parrot_new();
        Model *m = models[side];
        int variant = (int)nbt_int(tag, "Variant", 0);
        tex_bind(T[variant >= 0 && variant < 5 ? variant : 0]);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        glPushMatrix();
        glTranslatef(side == 0 ? 0.4f : -0.4f, entity_is_sneaking(e) ? -1.3f : -1.5f, 0.0f);
        if (m->living_anims) m->living_anims(m, e, f, f2, partial);
        if (m->set_angles) m->set_angles(m, f, f2, 0.0f, f5, f6, f7, e);
        if (m->render) m->render(m, e, f, f2, 0.0f, f5, f6, f7);
        glPopMatrix();
    }
}

/* AbstractClientPlayer.getLocationSkin */
static const char *player_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    PlayerSkin sk;
    skins_for_entity(e, &sk);
    return sk.skin;
}

static LivingRenderer *make_renderer(int slim) {
    Model *m = mdl_player_new(0.0f, slim);
    LivingRenderer *r = rl_new(m, 0.5f, "textures/entity/steve.png");
    r->is_render_living = 0;
    r->get_texture = player_texture;
    r->do_render = slim ? player_do_render_as : player_do_render;
    r->pre_render = player_pre_render;
    r->apply_rotations = player_apply_rotations;
    rl_add_layer(r, layer_biped_armor, 0, armor_layer_data(mdl_biped_new(0.5f, 0.0f, 64, 32), mdl_biped_new(1.0f, 0.0f, 64, 32)));
    rl_add_layer(r, layer_held_item, 0, NULL);
    rl_add_layer(r, layer_arrow, 0, NULL);
    rl_add_layer(r, layer_deadmau5, 0, NULL);
    rl_add_layer(r, layer_cape, 0, NULL);
    rl_add_layer(r, layer_custom_head, 0, ((ModelBiped *)m)->head);
    rl_add_layer(r, layer_elytra, 0, NULL);
    rl_add_layer(r, layer_entity_on_shoulder, 0, NULL);
    return r;
}

void render_player_register(void) {
    g_player_renderer = make_renderer(0);
    g_slim_renderer = make_renderer(1);
    EntityRenderDef d = {0};
    d.type = "minecraft:player";
    d.living = g_player_renderer;
    render_register(&d);
}

/* ItemRenderer.renderArmFirstPerson's tail: the skin bound, then RenderPlayer.renderRightArm / renderLeftArm - the
 * arm and its sleeve layer, swing and sneak cleared, the arm's X rotation zeroed. light is the lightmap colour (white
 * with the lightmap unit). */
void render_player_first_person_arm(Player *p, int right, const float light[3]) {
    render_mobs_init();
    if (!p || !g_player_renderer) return;
    Entity *e = &p->e;
    PlayerSkin sk;
    skins_for_entity(e, &sk);
    LivingRenderer *r = sk.slim && g_slim_renderer ? g_slim_renderer : g_player_renderer;
    ModelPlayer *mp = (ModelPlayer *)r->model;
    tex_bind(sk.skin);
    glColor4f(light[0], light[1], light[2], 1.0f);
    set_model_visibilities(r, e);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    r->model->swing_progress = 0.0f;
    mp->b.is_sneak = 0;
    model_set_angles(r->model, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0625f, e);
    MPart *arm = right ? mp->b.right_arm : mp->b.left_arm, *wear = right ? mp->right_armwear : mp->left_armwear;
    arm->rx = 0.0f;
    mp_render(arm, 0.0625f);
    wear->rx = 0.0f;
    mp_render(wear, 0.0625f);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}

/* GuiInventory.drawEntityOnScreen(x, y, scale, mouseX, mouseY, player) - mouse_x/y are already
 * (posX + 51 - oldMouseX, posY + 75 - 50 - oldMouseY) as in GuiInventory.drawScreen */
void render_player_inventory_preview(Player *p, int x, int y, int scale, float mouse_x, float mouse_y) {
    render_mobs_init();
    if (!p || !g_player_renderer) return;
    Entity *e = &p->e;
    RenderMgr saved = g_rm;
    g_rm.world = e->world;
    g_rm.view_entity = e;
    g_rm.viewer = p;
    g_rm.in_gui = 1;
    g_rm.render_shadow = 0;
    g_rm.overlay_active = 0;
    g_rm.lm_unit = 0;
    g_rm.outline = 0;
    g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_COLOR_MATERIAL);
    glPushMatrix();
    glTranslatef((float)x, (float)y, 50.0f);
    glScalef((float)-scale, (float)scale, (float)scale);
    glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
    float f3 = e->renderYawOffset, f4 = e->rotationYaw, f5 = e->rotationPitch, f6 = e->prevRotationYawHead, f7 = e->rotationYawHead;
    float pr = e->prevRenderYawOffset, py = e->prevRotationYaw, pp = e->prevRotationPitch;
    glRotatef(135.0f, 0.0f, 1.0f, 0.0f);
    rm_lighting(1);
    glRotatef(-135.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(-((float)atan(mouse_y / 40.0f)) * 20.0f, 1.0f, 0.0f, 0.0f);
    e->renderYawOffset = (float)atan(mouse_x / 40.0f) * 20.0f;
    e->rotationYaw = (float)atan(mouse_x / 40.0f) * 40.0f;
    e->rotationPitch = -((float)atan(mouse_y / 40.0f)) * 20.0f;
    e->rotationYawHead = e->rotationYaw;
    e->prevRotationYawHead = e->rotationYaw;
    /* renderEntity(..., partial 1.0): prev values do not matter at partial 1 except where interpolation uses them */
    e->prevRenderYawOffset = e->renderYawOffset;
    e->prevRotationYaw = e->rotationYaw;
    e->prevRotationPitch = e->rotationPitch;
    g_rm.player_view_y = 180.0f;
    glEnable(GL_NORMALIZE);
    rm_render_entity(e, 0.0, 0.0, 0.0, 0.0f, 1.0f, 0);
    glDisable(GL_NORMALIZE);
    e->renderYawOffset = f3; e->rotationYaw = f4; e->rotationPitch = f5; e->prevRotationYawHead = f6; e->rotationYawHead = f7;
    e->prevRenderYawOffset = pr; e->prevRotationYaw = py; e->prevRotationPitch = pp;
    glPopMatrix();
    rm_lighting(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
    g_rm = saved;
}
