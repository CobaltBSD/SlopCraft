/* render_player.c - RenderPlayer (ModelPlayer + LayerBipedArmor, LayerHeldItem, LayerCustomHead, LayerElytra) and
 * GuiInventory.drawEntityOnScreen. Skins: DefaultPlayerSkin without a UUID -> steve. */
#include "render_mobs.h"
#include "options.h"
#include "item.h"
#include "model_entity_passive.h"
#include "net.h"               /* another player's bed (SPacketUseBed) */
#include <string.h>
#include <math.h>

int item_use_action(const ItemStack *s);

static LivingRenderer *g_player_renderer;

/* RenderPlayer.setModelVisibilities */
static void set_model_visibilities(LivingRenderer *r, Entity *e) {
    ModelPlayer *mp = (ModelPlayer *)r->model;
    Player *p = e->player;
    if (p && p->game_type == 3) {
        mdl_player_set_visible(mp, 0);
        mp->b.head->show = 1;
        mp->b.headwear->show = 1;
        return;
    }
    mdl_player_set_visible(mp, 1);
    mp->cape->show = 0;
    mp->deadmau5->show = 0;
    mp->b.is_sneak = entity_is_sneaking(e);
    const ItemStack *main = ent_equipment(e, 0), *off = ent_equipment(e, 1);
    ArmPose a = ARM_EMPTY, a2 = ARM_EMPTY;
    int in_use = p ? p->item_in_use_count > 0 : 0;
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
    if (e->kind != ENT_PLAYER || g_options.main_hand_right) {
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

static void player_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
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

static const char *player_texture(LivingRenderer *r, Entity *e) {
    (void)r; (void)e;
    return "textures/entity/steve.png";
}

void render_player_register(void) {
    Model *m = mdl_player_new(0.0f, 0);
    LivingRenderer *r = rl_new(m, 0.5f, "textures/entity/steve.png");
    r->is_render_living = 0;
    r->get_texture = player_texture;
    r->do_render = player_do_render;
    r->pre_render = player_pre_render;
    r->apply_rotations = player_apply_rotations;
    rl_add_layer(r, layer_biped_armor, 0, armor_layer_data(mdl_biped_new(0.5f, 0.0f, 64, 32), mdl_biped_new(1.0f, 0.0f, 64, 32)));
    rl_add_layer(r, layer_held_item, 0, NULL);
    rl_add_layer(r, layer_arrow, 0, NULL);
    rl_add_layer(r, layer_custom_head, 0, ((ModelBiped *)m)->head);
    rl_add_layer(r, layer_elytra, 0, NULL);
    rl_add_layer(r, layer_entity_on_shoulder, 0, NULL);
    g_player_renderer = r;
    EntityRenderDef d = {0};
    d.type = "minecraft:player";
    d.living = r;
    render_register(&d);
}

void render_mobs_init(void);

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
