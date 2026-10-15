/* render_mobs_hostile.c - renderers for hostile / monster mobs: RenderZombie (+ husk, giant, pigman, zombie villager),
 * RenderSkeleton (+ stray, wither skeleton), RenderCreeper, RenderSpider / RenderCaveSpider, RenderEnderman,
 * RenderSlime, RenderMagmaCube, RenderGhast, RenderBlaze, RenderWitch, RenderGuardian / RenderElderGuardian,
 * RenderShulker, RenderSilverfish, RenderEndermite, RenderVex, RenderVindicator / RenderEvoker /
 * RenderIllusionIllager, RenderWither, RenderDragon and their layers. GL 1.1 fixed function. */
#include "render_mobs.h"
#include "model_entity_hostile.h"
#include "blocks_internal.h"
#include "options.h"
#include "model.h"
#include "ultrafps.h"   /* UltraFPS mode: render distances and detail */
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------------ shared helpers */
static void reg(const char *type, LivingRenderer *r) {
    EntityRenderDef d = {0};
    d.type = type;
    d.living = r;
    render_register(&d);
}

/* RenderBiped: LayerCustomHead(bipedHead), LayerElytra, LayerHeldItem */
static LivingRenderer *biped_renderer(Model *m, float shadow, const char *tex) {
    LivingRenderer *r = rl_new(m, shadow, tex);
    rl_add_layer(r, layer_custom_head, 0, ((ModelBiped *)m)->head);
    rl_add_layer(r, layer_elytra, 0, NULL);
    rl_add_layer(r, layer_held_item, 0, NULL);
    return r;
}

static void transform_held_biped(LivingRenderer *r) { (void)r; glTranslatef(0.0f, 0.1875f, 0.0f); }

/* EntityRenderer.setupFogColor(true/false): black fog for glowing layers */
static float g_saved_fog[4];
static void fog_black(int on) {
    if (on) {
        static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        glGetFloatv(GL_FOG_COLOR, g_saved_fog);
        glFogfv(GL_FOG_COLOR, black);
    } else {
        glFogfv(GL_FOG_COLOR, g_saved_fog);
    }
}

/* lightmap save / restore around OpenGlHelper.setLightmapTextureCoords(61680, 0) ... setLightmap(entity) */
static void light_save(float s[3]) { memcpy(s, g_rm.light, sizeof g_rm.light); }
static void light_restore(const float s[3]) { memcpy(g_rm.light, s, sizeof g_rm.light); }

static Entity *entity_by_id(int id) {
    if (id == 0 || !g_rm.world) return NULL;
    int n = world_entity_count(g_rm.world);
    for (int i = 0; i < n; i++) {
        Entity *e = world_entity_at(g_rm.world, i);
        if (e && e->id == id && !e->isDead && !e->removed) return e;
    }
    return NULL;
}

/* Render.shouldRender (local copy of the default rule, for renderers that extend it) */
static int should_render_base(Entity *e, const Frustum *f, double cx, double cy, double cz) {
    double weight = clampd((double)g_options.render_distance / 8.0, 1.0, 2.5);
    AABB bb = e->bb;
    double edge = ((bb.maxX - bb.minX) + (bb.maxY - bb.minY) + (bb.maxZ - bb.minZ)) / 3.0;
    if (edge != edge) edge = 1.0;
    double dx = e->posX - cx, dy = e->posY - cy, dz = e->posZ - cz;
    double d2 = edge * 64.0 * weight;
    if (!(dx * dx + dy * dy + dz * dz < d2 * d2)) return 0;
    bb = aabb_grow(bb, 0.5, 0.5, 0.5);
    if (edge == 0.0) bb = aabb(e->posX - 2.0, e->posY - 2.0, e->posZ - 2.0, e->posX + 2.0, e->posY + 2.0, e->posZ + 2.0);
    return frustum_box_visible(f, (float)(bb.minX - cx), (float)(bb.minY - cy), (float)(bb.minZ - cz),
                               (float)(bb.maxX - cx), (float)(bb.maxY - cy), (float)(bb.maxZ - cz));
}

/* do_render wrapper for entities whose getBrightnessForRender is 15728880 (blaze, magma cube, vex, wither) */
static void fullbright_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    rm_fullbright();
    rl_do_render(r, e, x, y, z, yaw, partial);
}

/* ================================================================== zombies */
static LivingRenderer *g_husk_renderer, *g_zombie_villager_renderer, *g_stray_renderer, *g_wither_skeleton_renderer;

static void zombie_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    /* legacy single-type zombies (sim may report husk / villager variants through keys) */
    if (ent_int(e, "zombie.husk", 0) && g_husk_renderer) { rl_do_render(g_husk_renderer, e, x, y, z, yaw, partial); return; }
    if (ent_int(e, "zombie.villager_profession", -1) >= 0 && g_zombie_villager_renderer) {
        rl_do_render(g_zombie_villager_renderer, e, x, y, z, yaw, partial);
        return;
    }
    rl_do_render(r, e, x, y, z, yaw, partial);
}

static LivingRenderer *zombie_renderer(const char *tex) {
    LivingRenderer *r = biped_renderer(mdl_zombie_new(0.0f, 0), 0.5f, tex);
    rl_add_layer(r, layer_biped_armor, 0, armor_layer_data(mdl_zombie_new(0.5f, 1), mdl_zombie_new(1.0f, 1)));
    r->transform_held_item = transform_held_biped;
    return r;
}

static void husk_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(1.0625f, 1.0625f, 1.0625f);
}

static void giant_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(6.0f, 6.0f, 6.0f);
}

static const char *zombie_villager_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    switch (ent_int(e, "zombie.villager_profession", -1)) {
    case 0: return "textures/entity/zombie_villager/zombie_farmer.png";
    case 1: return "textures/entity/zombie_villager/zombie_librarian.png";
    case 2: return "textures/entity/zombie_villager/zombie_priest.png";
    case 3: return "textures/entity/zombie_villager/zombie_smith.png";
    case 4: return "textures/entity/zombie_villager/zombie_butcher.png";
    default: {
        /* a Forge mod's profession: the zombie skin its VillagerProfession names */
        int p = ent_int(e, "zombie.villager_profession", -1);
        const char *s = p >= 6 && g_villager_mod_hooks && g_villager_mod_hooks->zombie_skin ? g_villager_mod_hooks->zombie_skin(p) : NULL;
        return s ? s : "textures/entity/zombie_villager/zombie_villager.png";
    }
    }
}

static void zombie_villager_apply_rotations(LivingRenderer *r, Entity *e, float age, float yaw, float partial) {
    if (ent_int(e, "zombie.converting", 0))
        yaw += (float)(cos((double)e->ticksExisted * 3.25) * M_PI * 0.25);
    rl_apply_rotations_default(r, e, age, yaw, partial);
}

static void register_zombies(void) {
    LivingRenderer *r = zombie_renderer("textures/entity/zombie/zombie.png");
    r->do_render = zombie_do_render;
    reg("minecraft:zombie", r);

    g_husk_renderer = zombie_renderer("textures/entity/zombie/husk.png");
    g_husk_renderer->pre_render = husk_pre_render;
    reg("minecraft:husk", g_husk_renderer);

    reg("minecraft:zombie_pigman", zombie_renderer("textures/entity/zombie_pigman.png"));

    /* RenderGiantZombie(scale 6): RenderLiving + LayerHeldItem + LayerBipedArmor */
    LivingRenderer *g = rl_new(mdl_zombie_new(0.0f, 0), 0.5f * 6.0f, "textures/entity/zombie/zombie.png");
    rl_add_layer(g, layer_held_item, 0, NULL);
    rl_add_layer(g, layer_biped_armor, 0, armor_layer_data(mdl_zombie_new(0.5f, 1), mdl_zombie_new(1.0f, 1)));
    g->pre_render = giant_pre_render;
    g->transform_held_item = transform_held_biped;
    reg("minecraft:giant", g);

    /* RenderZombieVillager + LayerVillagerArmor */
    LivingRenderer *zv = biped_renderer(mdl_zombie_villager_new(0.0f, 0.0f, 0), 0.5f, NULL);
    rl_add_layer(zv, layer_biped_armor, 0, armor_layer_data(mdl_zombie_villager_new(0.5f, 0.0f, 1), mdl_zombie_villager_new(1.0f, 0.0f, 1)));
    zv->get_texture = zombie_villager_texture;
    zv->apply_rotations = zombie_villager_apply_rotations;
    zv->transform_held_item = transform_held_biped;
    g_zombie_villager_renderer = zv;
    reg("minecraft:zombie_villager", zv);
}

/* ================================================================== skeletons */
static void skeleton_transform_held(LivingRenderer *r) { (void)r; glTranslatef(0.09375f, 0.1875f, 0.0f); }

static void skeleton_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    int t = ent_int(e, "skeleton.type", 0);
    if (t == 1 && g_wither_skeleton_renderer) r = g_wither_skeleton_renderer;
    else if (t == 2 && g_stray_renderer) r = g_stray_renderer;
    rl_do_render(r, e, x, y, z, yaw, partial);
}

static LivingRenderer *skeleton_renderer(const char *tex) {
    LivingRenderer *r = biped_renderer(mdl_skeleton_new(0.0f, 0), 0.5f, tex);
    rl_add_layer(r, layer_held_item, 0, NULL);   /* RenderSkeleton adds a second LayerHeldItem (vanilla quirk) */
    rl_add_layer(r, layer_biped_armor, 0, armor_layer_data(mdl_skeleton_new(0.5f, 1), mdl_skeleton_new(1.0f, 1)));
    r->transform_held_item = skeleton_transform_held;
    return r;
}

/* LayerStrayClothing (combines textures) */
static void layer_stray_clothing(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    Model *m = data;
    model_copy_attributes(m, r->model);
    model_living_anims(m, e, f, f2, f3);
    rm_color(1, 1, 1, 1);
    rm_bind("textures/entity/skeleton/stray_overlay.png");
    rm_model_render(m, e, f, f2, f4, f5, f6, f7);
}

static void wither_skeleton_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(1.2f, 1.2f, 1.2f);
}

static void register_skeletons(void) {
    LivingRenderer *r = skeleton_renderer("textures/entity/skeleton/skeleton.png");
    r->do_render = skeleton_do_render;
    reg("minecraft:skeleton", r);

    g_stray_renderer = skeleton_renderer("textures/entity/skeleton/stray.png");
    rl_add_layer(g_stray_renderer, layer_stray_clothing, 1, mdl_skeleton_new(0.25f, 1));
    reg("minecraft:stray", g_stray_renderer);

    g_wither_skeleton_renderer = skeleton_renderer("textures/entity/skeleton/wither_skeleton.png");
    g_wither_skeleton_renderer->pre_render = wither_skeleton_pre_render;
    reg("minecraft:wither_skeleton", g_wither_skeleton_renderer);
}

/* ================================================================== creeper */
static float creeper_flash_intensity(Entity *e, float partial) {
    int last = ent_int(e, "creeper.last_ignited_time", 0), cur = ent_int(e, "creeper.ignited_time", 0);
    int fuse = ent_int(e, "creeper.fuse", 30);
    if (fuse - 2 == 0) return 0.0f;
    return ((float)last + (float)(cur - last) * partial) / (float)(fuse - 2);
}

static void creeper_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r;
    float f2 = creeper_flash_intensity(e, partial);
    float f3 = 1.0f + mh_sin(f2 * 100.0f) * f2 * 0.01f;
    f2 = clampf(f2, 0.0f, 1.0f);
    f2 *= f2;
    f2 *= f2;
    float f4 = (1.0f + f2 * 0.4f) * f3;
    float f5 = (1.0f + f2 * 0.1f) / f3;
    glScalef(f4, f5, f4);
}

static int creeper_color_multiplier(LivingRenderer *r, Entity *e, float brightness, float partial) {
    (void)r; (void)brightness;
    float f3 = creeper_flash_intensity(e, partial);
    if ((int)(f3 * 10.0f) % 2 == 0) return 0;
    int n = (int)(f3 * 0.2f * 255.0f);
    n = clampi(n, 0, 255);
    return (int)((unsigned)n << 24 | 0x30FFFFFFu);
}

/* shared by LayerCreeperCharge and LayerWitherAura: scrolling additive energy swirl */
static void energy_swirl(LivingRenderer *r, Entity *e, Model *m, const char *tex, float tu, float tv,
                         float f, float f2, float f3, float f4, float f5, float f6, float f7) {
    (void)r;
    int invisible = e->invisible;
    glDepthMask(invisible ? GL_FALSE : GL_TRUE);
    rm_bind(tex);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glTranslatef(tu, tv, 0.0f);
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_BLEND);
    rm_color(0.5f, 0.5f, 0.5f, 1.0f);
    glDisable(GL_LIGHTING);
    glBlendFunc(GL_ONE, GL_ONE);
    fog_black(1);
    model_render(m, e, f, f2, f4, f5, f6, f7);
    fog_black(0);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_LIGHTING);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_TRUE);
    (void)f3;
}

static void layer_creeper_charge(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    if (!ent_int(e, "creeper.powered", 0)) return;
    Model *m = data;
    model_copy_attributes(m, r->model);
    float f8 = (float)e->ticksExisted + f3;
    energy_swirl(r, e, m, "textures/entity/creeper/creeper_armor.png", f8 * 0.01f, f8 * 0.01f, f, f2, f3, f4, f5, f6, f7);
}

static void register_creeper(void) {
    LivingRenderer *r = rl_new(mdl_creeper_new(0.0f), 0.5f, "textures/entity/creeper/creeper.png");
    r->pre_render = creeper_pre_render;
    r->color_multiplier = creeper_color_multiplier;
    rl_add_layer(r, layer_creeper_charge, 0, mdl_creeper_new(2.0f));
    reg("minecraft:creeper", r);
}

/* ================================================================== spiders */
/* LayerSpiderEyes / LayerEndermanEyes / LayerEnderDragonEyes: additive fullbright re-render of the main model */
static void glowing_eyes(LivingRenderer *r, Entity *e, const char *tex, int depth_equal, float f, float f2, float f4, float f5, float f6, float f7) {
    float saved[3];
    rm_bind(tex);
    glEnable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glBlendFunc(GL_ONE, GL_ONE);
    if (depth_equal) glDepthFunc(GL_EQUAL);
    glDepthMask(e->invisible ? GL_FALSE : GL_TRUE);
    light_save(saved);
    rm_fullbright();
    rm_color(1, 1, 1, 1);
    fog_black(1);
    model_render(r->model, e, f, f2, f4, f5, f6, f7);
    fog_black(0);
    light_restore(saved);
    rm_color(1, 1, 1, 1);
    glDepthMask(GL_TRUE);
    if (depth_equal) glDepthFunc(GL_LEQUAL);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_ALPHA_TEST);
}

static void layer_spider_eyes(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3; (void)data;
    glowing_eyes(r, e, "textures/entity/spider_eyes.png", 0, f, f2, f4, f5, f6, f7);
}

static void cave_spider_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.7f, 0.7f, 0.7f);
}

static void register_spiders(void) {
    LivingRenderer *r = rl_new(mdl_spider_new(), 1.0f, "textures/entity/spider/spider.png");
    r->death_max_rotation = 180.0f;
    rl_add_layer(r, layer_spider_eyes, 0, NULL);
    reg("minecraft:spider", r);

    LivingRenderer *c = rl_new(mdl_spider_new(), 1.0f * 0.7f, "textures/entity/spider/cave_spider.png");
    c->death_max_rotation = 180.0f;
    c->pre_render = cave_spider_pre_render;
    rl_add_layer(c, layer_spider_eyes, 0, NULL);
    reg("minecraft:cave_spider", c);
}

/* ================================================================== enderman */
static JRandom g_enderman_rnd;

static void enderman_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    ModelEnderman *m = (ModelEnderman *)r->model;
    int scream = ent_int(e, "enderman.screaming", 0);
    m->is_carrying = ent_int(e, "enderman.carried_state", 0) != 0;
    m->is_attacking = scream;
    if (scream) {
        x += jr_next_gaussian(&g_enderman_rnd) * 0.02;
        z += jr_next_gaussian(&g_enderman_rnd) * 0.02;
    }
    rl_do_render(r, e, x, y, z, yaw, partial);
}

static void layer_enderman_eyes(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3; (void)data;
    glowing_eyes(r, e, "textures/entity/enderman/enderman_eyes.png", 0, f, f2, f4, f5, f6, f7);
}

static void layer_held_block(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)r; (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    int v = ent_int(e, "enderman.carried_state", 0);
    if (v == 0) return;
    BState st = block_state_from_legacy(v >> 4, v & 15);
    glEnable(GL_NORMALIZE);
    glPushMatrix();
    glTranslatef(0.0f, 0.6875f, -0.75f);
    glRotatef(20.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(45.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(0.25f, 0.1875f, 0.25f);
    glScalef(-0.5f, -0.5f, 0.5f);
    glColor4f(1, 1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glDisable(GL_LIGHTING);   /* baked face shade + lightmap in the vertex colours */
    blockrender_model_immediate(st, NULL, 0, 0, 0, rm_entity_light(e), NULL, 1.0f);
    glEnable(GL_LIGHTING);
    glPopMatrix();
    rm_color(1, 1, 1, 1);
}

static void register_enderman(void) {
    jr_seed(&g_enderman_rnd, 0x5DEECE66DLL);
    LivingRenderer *r = rl_new(mdl_enderman_new(0.0f), 0.5f, "textures/entity/enderman/enderman.png");
    r->do_render = enderman_do_render;
    rl_add_layer(r, layer_enderman_eyes, 0, NULL);
    rl_add_layer(r, layer_held_block, 0, NULL);
    reg("minecraft:enderman", r);
}

/* ================================================================== slimes */
static int slime_size(Entity *e) { return ent_int(e, "slime.size", 1); }

static float slime_squish(Entity *e, float partial) {
    float prev = ent_float(e, "slime.prev_squish", 0.0f), cur = ent_float(e, "slime.squish", 0.0f);
    return prev + (cur - prev) * partial;
}

static void slime_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    r->shadow_size = 0.25f * (float)slime_size(e);
    rl_do_render(r, e, x, y, z, yaw, partial);
}

static void slime_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r;
    glScalef(0.999f, 0.999f, 0.999f);
    float f3 = (float)slime_size(e);
    float f4 = slime_squish(e, partial) / (f3 * 0.5f + 1.0f);
    float f5 = 1.0f / (f4 + 1.0f);
    glScalef(f5 * f3, 1.0f / f5 * f3, f5 * f3);
}

static void layer_slime_gel(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3;
    if (e->invisible) return;
    Model *m = data;
    rm_color(1, 1, 1, 1);
    glEnable(GL_NORMALIZE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    model_copy_attributes(m, r->model);
    rm_model_render(m, e, f, f2, f4, f5, f6, f7);
    glDisable(GL_BLEND);
}

static void magma_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r;
    int n = slime_size(e);
    float f2 = slime_squish(e, partial) / ((float)n * 0.5f + 1.0f);
    float f3 = 1.0f / (f2 + 1.0f);
    glScalef(f3 * (float)n, 1.0f / f3 * (float)n, f3 * (float)n);
}

static void magma_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    r->shadow_size = 0.25f;   /* RenderMagmaCube keeps the constructor shadow (no size scaling) */
    fullbright_do_render(r, e, x, y, z, yaw, partial);
}

static void register_slimes(void) {
    LivingRenderer *r = rl_new(mdl_slime_new(16), 0.25f, "textures/entity/slime/slime.png");
    r->do_render = slime_do_render;
    r->pre_render = slime_pre_render;
    rl_add_layer(r, layer_slime_gel, 1, mdl_slime_new(0));
    reg("minecraft:slime", r);

    LivingRenderer *m = rl_new(mdl_magma_cube_new(), 0.25f, "textures/entity/slime/magmacube.png");
    m->pre_render = magma_pre_render;
    m->do_render = magma_do_render;
    reg("minecraft:magma_cube", m);
}

/* ================================================================== ghast / blaze */
static const char *ghast_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    return ent_int(e, "ghast.attacking", 0) ? "textures/entity/ghast/ghast_shooting.png" : "textures/entity/ghast/ghast.png";
}

static void ghast_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(4.5f, 4.5f, 4.5f);
    rm_color(1, 1, 1, 1);
}

static void register_ghast_blaze(void) {
    LivingRenderer *g = rl_new(mdl_ghast_new(), 0.5f, NULL);
    g->get_texture = ghast_texture;
    g->pre_render = ghast_pre_render;
    reg("minecraft:ghast", g);

    LivingRenderer *b = rl_new(mdl_blaze_new(), 0.5f, "textures/entity/blaze.png");
    b->do_render = fullbright_do_render;
    reg("minecraft:blaze", b);
}

/* ================================================================== witch */
static void witch_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    ((ModelWitch *)r->model)->holding_item = !stack_empty(ent_equipment(e, 0));
    rl_do_render(r, e, x, y, z, yaw, partial);
}

static void witch_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.9375f, 0.9375f, 0.9375f);
}

static int item_is_full3d(int id) {
    return (id >= 256 && id <= 258) || (id >= 267 && id <= 280) || (id >= 283 && id <= 286) || (id >= 290 && id <= 294) ||
           id == 346 || id == 352 || id == 369 || id == 398;
}

static int block_item_entityblock_animated(int id) {
    if (id <= 0 || id >= 256) return 0;
    BState st = block_state_from_legacy(id, 0);
    const Block *b = bs_block(st);
    return b && b->cls && b->cls->render_type(b, st) == RENDER_ENTITYBLOCK_ANIMATED;
}

static void layer_held_item_witch(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    const ItemStack *st = ent_equipment(e, 0);
    if (stack_empty(st)) return;
    ModelWitch *m = (ModelWitch *)r->model;
    rm_color(1, 1, 1, 1);
    glPushMatrix();
    if (r->model->is_child) {
        glTranslatef(0.0f, 0.625f, 0.0f);
        glRotatef(-20.0f, -1.0f, 0.0f, 0.0f);
        glScalef(0.5f, 0.5f, 0.5f);
    }
    mp_post_render(m->v.nose, 0.0625f);
    glTranslatef(-0.0625f, 0.53125f, 0.21875f);
    int id = st->id;
    if (block_item_entityblock_animated(id)) {
        glTranslatef(0.0f, 0.0625f, -0.25f);
        glRotatef(30.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(-5.0f, 0.0f, 1.0f, 0.0f);
        glScalef(0.375f, -0.375f, 0.375f);
    } else if (id == 261) {
        glTranslatef(0.0f, 0.125f, -0.125f);
        glRotatef(-45.0f, 0.0f, 1.0f, 0.0f);
        glScalef(0.625f, -0.625f, 0.625f);
        glRotatef(-100.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(-20.0f, 0.0f, 1.0f, 0.0f);
    } else if (item_is_full3d(id)) {
        if (id == 346 || id == 398) {   /* shouldRotateAroundWhenRendering */
            glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
            glTranslatef(0.0f, -0.0625f, 0.0f);
        }
        if (r->transform_held_item) r->transform_held_item(r);
        glTranslatef(0.0625f, -0.125f, 0.0f);
        glScalef(0.625f, -0.625f, 0.625f);
    } else {
        glTranslatef(0.1875f, 0.1875f, 0.0f);
        glScalef(0.875f, 0.875f, 0.875f);
        glRotatef(-20.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(-60.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(-30.0f, 0.0f, 0.0f, 1.0f);
    }
    glRotatef(-15.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(40.0f, 0.0f, 0.0f, 1.0f);
    rm_render_item(e, st, XFS_THIRD_PERSON, 0);
    glPopMatrix();
}

static void register_witch(void) {
    LivingRenderer *r = rl_new(mdl_witch_new(0.0f), 0.5f, "textures/entity/witch.png");
    r->do_render = witch_do_render;
    r->pre_render = witch_pre_render;
    r->transform_held_item = transform_held_biped;
    rl_add_layer(r, layer_held_item_witch, 0, NULL);
    reg("minecraft:witch", r);
}

/* ================================================================== guardians */
typedef struct { int elder; } GuardianInfo;

static Vec3d living_pos(Entity *e, double y_add, float partial) {
    return v3d(e->lastTickPosX + (e->posX - e->lastTickPosX) * (double)partial,
               y_add + e->lastTickPosY + (e->posY - e->lastTickPosY) * (double)partial,
               e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * (double)partial);
}

static int guardian_should_render(Entity *e, const Frustum *f, double cx, double cy, double cz) {
    if (should_render_base(e, f, cx, cy, cz)) return 1;
    Entity *t = entity_by_id(ent_int(e, "guardian.target_id", 0));
    if (!t) return 0;
    Vec3d a = living_pos(t, (double)t->height * 0.5, 1.0f), b = living_pos(e, e->height * 0.5f, 1.0f);
    double x0 = a.x < b.x ? a.x : b.x, x1 = a.x < b.x ? b.x : a.x;
    double y0 = a.y < b.y ? a.y : b.y, y1 = a.y < b.y ? b.y : a.y;
    double z0 = a.z < b.z ? a.z : b.z, z1 = a.z < b.z ? b.z : a.z;
    return frustum_box_visible(f, (float)(x0 - cx), (float)(y0 - cy), (float)(z0 - cz), (float)(x1 - cx), (float)(y1 - cy), (float)(z1 - cz));
}

static void guardian_elder_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(2.35f, 2.35f, 2.35f);
}

static void guardian_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    GuardianInfo *gi = r->data;
    Entity *target = entity_by_id(ent_int(e, "guardian.target_id", 0));
    ((ModelGuardian *)r->model)->look_target = target ? target : g_rm.view_entity;
    rl_do_render(r, e, x, y, z, yaw, partial);
    if (!target) return;
    float f3 = ((float)ent_int(e, "guardian.attack_time", 0) + partial) / (float)(gi->elder ? 60 : 80);
    rm_bind("textures/entity/guardian_beam.png");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    float f5 = (float)(g_rm.world ? g_rm.world->info.total_time : 0) + partial;
    float f6 = (float)fmod(f5 * 0.5f, 1.0f);
    float f7 = e->height * 0.5f;
    glPushMatrix();
    glTranslatef((float)x, (float)y + f7, (float)z);
    Vec3d a = living_pos(target, (double)target->height * 0.5, partial);
    Vec3d b = living_pos(e, f7, partial);
    double vx = a.x - b.x, vy = a.y - b.y, vz = a.z - b.z;
    double len = sqrt(vx * vx + vy * vy + vz * vz);
    double d4 = len + 1.0;
    if (len < 1.0E-4) { vx = vy = vz = 0.0; } else { vx /= len; vy /= len; vz /= len; }
    float f8 = (float)acos(vy);
    float f9 = (float)atan2(vz, vx);
    glRotatef((1.5707964f + -f9) * 57.295776f, 0.0f, 1.0f, 0.0f);
    glRotatef(f8 * 57.295776f, 1.0f, 0.0f, 0.0f);
    double d5 = (double)f5 * 0.05 * -1.5;
    float f10 = f3 * f3;
    int n = 64 + (int)(f10 * 191.0f), n2 = 32 + (int)(f10 * 191.0f), n3 = 128 - (int)(f10 * 64.0f);
    double d8 = cos(d5 + 2.356194490192345) * 0.282, d9 = sin(d5 + 2.356194490192345) * 0.282;
    double d10 = cos(d5 + 0.7853981633974483) * 0.282, d11 = sin(d5 + 0.7853981633974483) * 0.282;
    double d12 = cos(d5 + 3.9269908169872414) * 0.282, d13 = sin(d5 + 3.9269908169872414) * 0.282;
    double d14 = cos(d5 + 5.497787143782138) * 0.282, d15 = sin(d5 + 5.497787143782138) * 0.282;
    double d16 = cos(d5 + M_PI) * 0.2, d17 = sin(d5 + M_PI) * 0.2;
    double d18 = cos(d5) * 0.2, d19 = sin(d5) * 0.2;
    double d20 = cos(d5 + 1.5707963267948966) * 0.2, d21 = sin(d5 + 1.5707963267948966) * 0.2;
    double d22 = cos(d5 + 4.71238898038469) * 0.2, d23 = sin(d5 + 4.71238898038469) * 0.2;
    double d24 = d4;
    double d27 = -1.0f + f6;
    double d28 = d4 * 2.5 + d27;
    double d29 = e->ticksExisted % 2 == 0 ? 0.5 : 0.0;
    glColor4ub((GLubyte)n, (GLubyte)n2, (GLubyte)n3, 255);
    glBegin(GL_QUADS);
    glTexCoord2d(0.4999, d28); glVertex3d(d16, d24, d17);
    glTexCoord2d(0.4999, d27); glVertex3d(d16, 0.0, d17);
    glTexCoord2d(0.0, d27); glVertex3d(d18, 0.0, d19);
    glTexCoord2d(0.0, d28); glVertex3d(d18, d24, d19);
    glTexCoord2d(0.4999, d28); glVertex3d(d20, d24, d21);
    glTexCoord2d(0.4999, d27); glVertex3d(d20, 0.0, d21);
    glTexCoord2d(0.0, d27); glVertex3d(d22, 0.0, d23);
    glTexCoord2d(0.0, d28); glVertex3d(d22, d24, d23);
    glTexCoord2d(0.5, d29 + 0.5); glVertex3d(d8, d24, d9);
    glTexCoord2d(1.0, d29 + 0.5); glVertex3d(d10, d24, d11);
    glTexCoord2d(1.0, d29); glVertex3d(d14, d24, d15);
    glTexCoord2d(0.5, d29); glVertex3d(d12, d24, d13);
    glEnd();
    glPopMatrix();
    glEnable(GL_LIGHTING);
    glColor4f(1, 1, 1, 1);
}

static void register_guardians(void) {
    static GuardianInfo normal = {0}, elder = {1};
    EntityRenderDef d = {0};
    LivingRenderer *r = rl_new(mdl_guardian_new(), 0.5f, "textures/entity/guardian.png");
    r->do_render = guardian_do_render;
    r->data = &normal;
    d.type = "minecraft:guardian";
    d.living = r;
    d.should_render = guardian_should_render;
    render_register(&d);

    LivingRenderer *er = rl_new(mdl_guardian_new(), 0.5f, "textures/entity/guardian_elder.png");
    er->do_render = guardian_do_render;
    er->pre_render = guardian_elder_pre_render;
    er->data = &elder;
    d.type = "minecraft:elder_guardian";
    d.living = er;
    render_register(&d);
}

/* ================================================================== shulker */
static const char *const SHULKER_TEX[16] = {
    "textures/entity/shulker/shulker_white.png", "textures/entity/shulker/shulker_orange.png",
    "textures/entity/shulker/shulker_magenta.png", "textures/entity/shulker/shulker_light_blue.png",
    "textures/entity/shulker/shulker_yellow.png", "textures/entity/shulker/shulker_lime.png",
    "textures/entity/shulker/shulker_pink.png", "textures/entity/shulker/shulker_gray.png",
    "textures/entity/shulker/shulker_silver.png", "textures/entity/shulker/shulker_cyan.png",
    "textures/entity/shulker/shulker_purple.png", "textures/entity/shulker/shulker_blue.png",
    "textures/entity/shulker/shulker_brown.png", "textures/entity/shulker/shulker_green.png",
    "textures/entity/shulker/shulker_red.png", "textures/entity/shulker/shulker_black.png",
};

static const char *shulker_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    /* getColor() is EnumDyeColor.byMetadata(COLOR), and byMetadata maps everything outside 0..15 to index 0, white.
     * The purple default belongs to entityInit (shulker_construct sets it), not here: a shulker whose Color really
     * is out of range is white in vanilla. */
    int c = ent_int(e, "shulker.color", 0);
    if (c < 0 || c > 15) c = 0;
    return SHULKER_TEX[c];
}

static void shulker_apply_rotations(LivingRenderer *r, Entity *e, float age, float yaw, float partial) {
    rl_apply_rotations_default(r, e, age, yaw, partial);
    switch (ent_int(e, "shulker.attach_face", FACE_DOWN)) {
    case FACE_EAST:
        glTranslatef(0.5f, 0.5f, 0.0f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
        break;
    case FACE_WEST:
        glTranslatef(-0.5f, 0.5f, 0.0f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(-90.0f, 0.0f, 0.0f, 1.0f);
        break;
    case FACE_NORTH:
        glTranslatef(0.0f, 0.5f, -0.5f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        break;
    case FACE_SOUTH:
        glTranslatef(0.0f, 0.5f, 0.5f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
        break;
    case FACE_UP:
        glTranslatef(0.0f, 1.0f, 0.0f);
        glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
        break;
    default: break;
    }
}

static void shulker_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.999f, 0.999f, 0.999f);
}

/* RenderShulker.HeadLayer */
static void layer_shulker_head(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f3; (void)f4; (void)data;
    glPushMatrix();
    switch (ent_int(e, "shulker.attach_face", FACE_DOWN)) {
    case FACE_EAST:
        glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glTranslatef(1.0f, -1.0f, 0.0f);
        glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        break;
    case FACE_WEST:
        glRotatef(-90.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glTranslatef(-1.0f, -1.0f, 0.0f);
        glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        break;
    case FACE_NORTH:
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glTranslatef(0.0f, -1.0f, -1.0f);
        break;
    case FACE_SOUTH:
        glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glTranslatef(0.0f, -1.0f, 1.0f);
        break;
    case FACE_UP:
        glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
        glTranslatef(0.0f, -2.0f, 0.0f);
        break;
    default: break;
    }
    MPart *head = ((ModelShulker *)r->model)->head;
    head->ry = f5 * ((float)M_PI / 180.0f);
    head->rx = f6 * ((float)M_PI / 180.0f);
    rm_bind(shulker_texture(r, e));
    rm_part_render(head, f7);
    glPopMatrix();
}

/* RenderShulker.doRender: for the 6 ticks after a teleport (clientSideTeleportInterpolation) the body is drawn moved
 * back toward getOldAttachPos by ((n - partial) / 6)^2 of the jump (audit: the slide was missing) */
static void shulker_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    int n = ent_int(e, "shulker.tp_interp", 0);
    if (n > 0 && ent_int(e, "shulker.has_pos", 0)) {
        double f = (double)((float)n - partial) / 6.0;
        f *= f;
        double dx = (double)(ent_int(e, "shulker.ax", 0) - ent_int(e, "shulker.old_x", 0)) * f;
        double dy = (double)(ent_int(e, "shulker.ay", 0) - ent_int(e, "shulker.old_y", 0)) * f;
        double dz = (double)(ent_int(e, "shulker.az", 0) - ent_int(e, "shulker.old_z", 0)) * f;
        rl_do_render(r, e, x - dx, y - dy, z - dz, yaw, partial);
    } else {
        rl_do_render(r, e, x, y, z, yaw, partial);
    }
}

/* RenderShulker.shouldRender: Render.shouldRender, or while sliding the box between the old and the new block */
static int shulker_should_render(Entity *e, const Frustum *f, double cx, double cy, double cz) {
    AABB bb = e->bb;
    double edge = ((bb.maxX - bb.minX) + (bb.maxY - bb.minY) + (bb.maxZ - bb.minZ)) / 3.0;
    if (edge != edge) edge = 1.0;
    double weight = ultra_entity_weight(clampd((double)g_options.render_distance / 8.0, 1.0, 2.5));   /* Entity.renderDistanceWeight (UltraFPS: scaled) */
    double dx = e->posX - cx, dy = e->posY - cy, dz = e->posZ - cz, d2 = edge * 64.0 * weight;
    if (dx * dx + dy * dy + dz * dz < d2 * d2) {   /* isInRangeToRender3d, then the camera test (ignoreFrustumCheck off) */
        bb = aabb_grow(bb, 0.5, 0.5, 0.5);
        if (edge == 0.0) bb = aabb(e->posX - 2.0, e->posY - 2.0, e->posZ - 2.0, e->posX + 2.0, e->posY + 2.0, e->posZ + 2.0);
        if (frustum_box_visible(f, (float)(bb.minX - cx), (float)(bb.minY - cy), (float)(bb.minZ - cz),
                                (float)(bb.maxX - cx), (float)(bb.maxY - cy), (float)(bb.maxZ - cz))) return 1;
    }
    if (ent_int(e, "shulker.tp_interp", 0) > 0 && ent_int(e, "shulker.has_pos", 0)) {
        /* new AxisAlignedBB(old attach pos, attach pos): the box between the two block corners */
        double ox = ent_int(e, "shulker.old_x", 0), oy = ent_int(e, "shulker.old_y", 0), oz = ent_int(e, "shulker.old_z", 0);
        double ax = ent_int(e, "shulker.ax", 0), ay = ent_int(e, "shulker.ay", 0), az = ent_int(e, "shulker.az", 0);
        AABB b = aabb(fmin(ox, ax), fmin(oy, ay), fmin(oz, az), fmax(ox, ax), fmax(oy, ay), fmax(oz, az));
        if (frustum_box_visible(f, (float)(b.minX - cx), (float)(b.minY - cy), (float)(b.minZ - cz),
                                (float)(b.maxX - cx), (float)(b.maxY - cy), (float)(b.maxZ - cz))) return 1;
    }
    return 0;
}

static void register_shulker(void) {
    LivingRenderer *r = rl_new(mdl_shulker_new(), 0.0f, NULL);
    r->get_texture = shulker_texture;
    r->apply_rotations = shulker_apply_rotations;
    r->pre_render = shulker_pre_render;
    r->do_render = shulker_do_render;
    rl_add_layer(r, layer_shulker_head, 0, NULL);
    EntityRenderDef d = {0};
    d.type = "minecraft:shulker";
    d.living = r;
    d.should_render = shulker_should_render;
    render_register(&d);
}

/* ================================================================== silverfish / endermite / vex */
static const char *vex_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    return ent_int(e, "vex.charging", 0) ? "textures/entity/illager/vex_charging.png" : "textures/entity/illager/vex.png";
}

static void vex_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.4f, 0.4f, 0.4f);
}

static void register_small(void) {
    LivingRenderer *s = rl_new(mdl_silverfish_new(), 0.3f, "textures/entity/silverfish.png");
    s->death_max_rotation = 180.0f;
    reg("minecraft:silverfish", s);

    LivingRenderer *m = rl_new(mdl_endermite_new(), 0.3f, "textures/entity/endermite.png");
    m->death_max_rotation = 180.0f;
    reg("minecraft:endermite", m);

    LivingRenderer *v = biped_renderer(mdl_vex_new(0.0f), 0.3f, NULL);
    v->get_texture = vex_texture;
    v->pre_render = vex_pre_render;
    v->do_render = fullbright_do_render;
    v->transform_held_item = transform_held_biped;
    reg("minecraft:vex", v);
}

/* ================================================================== illagers */
static void illager_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r; (void)e; (void)partial;
    glScalef(0.9375f, 0.9375f, 0.9375f);
}

/* LayerHeldItem subclasses: translateToHand = ModelIllager.getArm(side).postRender (model post_render_arm) */
static void layer_held_item_illager(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    const char *t = ent_type(e);
    int spell = ent_int(e, "evoker.spell", 0) > 0, aggressive = ent_int(e, "illager.aggressive", 0) != 0;
    int show;
    if (!strcmp(t, "minecraft:vindication_illager")) show = aggressive;
    else if (!strcmp(t, "minecraft:evocation_illager")) show = spell;
    else show = spell || aggressive;
    if (show) layer_held_item(r, e, f, f2, f3, f4, f5, f6, f7, data);
}

/* RenderIllusionIllager.isVisible = true: render even while invisible */
static void illusioner_render_model(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    rl_bind_texture(r, e);
    rm_model_render(r->model, e, f, f2, f3, f4, f5, f6);
}

static void illusioner_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    if (!e->invisible) { rl_do_render(r, e, x, y, z, yaw, partial); return; }
    /* getRenderLocations(partialTicks): renderLocations[1] while ghostTime is 0, else blended towards [0] by
     * ((ghostTime - partial) / 3) ^ 0.25 (the simulation's "illusioner.ghost_time" / "old" / "new", default 0) */
    float f3 = (float)e->ticksExisted + partial;
    int ghost = ent_int(e, "illusioner.ghost_time", 0);
    double blend = ghost > 0 ? pow((double)(((float)ghost - partial) / 3.0f), 0.25) : 0.0;
    for (int i = 0; i < 4; i++) {
        double off[3];
        for (int a = 0; a < 3; a++) {
            char ko[40], kn[40];
            snprintf(ko, sizeof ko, "illusioner.old%d_%c", i, "xyz"[a]);
            snprintf(kn, sizeof kn, "illusioner.new%d_%c", i, "xyz"[a]);
            double n = ent_float(e, kn, 0.0f), o = ent_float(e, ko, 0.0f);
            off[a] = ghost > 0 ? n * (1.0 - blend) + o * blend : n;
        }
        rl_do_render(r, e, x + off[0] + (double)mh_cos((float)i + f3 * 0.5f) * 0.025,
                     y + off[1] + (double)mh_cos((float)i + f3 * 0.75f) * 0.0125,
                     z + off[2] + (double)mh_cos((float)i + f3 * 0.7f) * 0.025, yaw, partial);
    }
}

static void register_illagers(void) {
    LivingRenderer *v = rl_new(mdl_illager_new(0.0f, 0.0f, 64, 64), 0.5f, "textures/entity/illager/vindicator.png");
    v->pre_render = illager_pre_render;
    rl_add_layer(v, layer_held_item_illager, 0, NULL);
    reg("minecraft:vindication_illager", v);

    LivingRenderer *ev = rl_new(mdl_illager_new(0.0f, 0.0f, 64, 64), 0.5f, "textures/entity/illager/evoker.png");
    ev->pre_render = illager_pre_render;
    rl_add_layer(ev, layer_held_item_illager, 0, NULL);
    reg("minecraft:evocation_illager", ev);

    LivingRenderer *il = rl_new(mdl_illager_new(0.0f, 0.0f, 64, 64), 0.5f, "textures/entity/illager/illusionist.png");
    il->pre_render = illager_pre_render;
    il->render_model = illusioner_render_model;
    il->do_render = illusioner_do_render;
    rl_add_layer(il, layer_held_item_illager, 0, NULL);
    ((ModelIllager *)il->model)->hat->show = 1;
    reg("minecraft:illusion_illager", il);
}

/* ================================================================== wither */
static int wither_invul_time(Entity *e) { return ent_int(e, "wither.invulnerable", 0); }

static const char *wither_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    int n = wither_invul_time(e);
    if (n <= 0 || (n <= 80 && n / 5 % 2 == 1)) return "textures/entity/wither/wither.png";
    return "textures/entity/wither/wither_invulnerable.png";
}

static void wither_pre_render(LivingRenderer *r, Entity *e, float partial) {
    (void)r;
    float f2 = 2.0f;
    int n = wither_invul_time(e);
    if (n > 0) f2 -= ((float)n - partial) / 220.0f * 0.5f;
    glScalef(f2, f2, f2);
}

static void layer_wither_aura(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    float maxh = ent_float(e, "max_health", 300.0f);
    if (!(ent_float(e, "health", maxh) <= maxh / 2.0f)) return;   /* EntityWither.isArmored */
    Model *m = data;
    float f8 = (float)e->ticksExisted + f3;
    model_living_anims(m, e, f, f2, f3);
    model_copy_attributes(m, r->model);
    energy_swirl(r, e, m, "textures/entity/wither/wither_armor.png", mh_cos(f8 * 0.02f) * 3.0f, f8 * 0.01f, f, f2, f3, f4, f5, f6, f7);
}

static void register_wither(void) {
    LivingRenderer *r = rl_new(mdl_wither_new(0.0f), 1.0f, NULL);
    r->get_texture = wither_texture;
    r->pre_render = wither_pre_render;
    r->do_render = fullbright_do_render;
    rl_add_layer(r, layer_wither_aura, 0, mdl_wither_new(0.5f));
    reg("minecraft:wither", r);
}

/* ================================================================== ender dragon */
static void dragon_apply_rotations(LivingRenderer *r, Entity *e, float age, float yaw, float partial) {
    (void)age; (void)yaw;
    double o7[3], o5[3], o10[3];
    dragon_movement_offsets(e, 7, partial, o7);
    dragon_movement_offsets(e, 5, partial, o5);
    dragon_movement_offsets(e, 10, partial, o10);
    float f4 = (float)o7[0];
    float f5 = (float)(o5[1] - o10[1]);
    glRotatef(-f4, 0.0f, 1.0f, 0.0f);
    glRotatef(f5 * 10.0f, 1.0f, 0.0f, 0.0f);
    glTranslatef(0.0f, 0.0f, 1.0f);
    if (e->deathTime > 0) {
        float f6 = ((float)e->deathTime + partial - 1.0f) / 20.0f * 1.6f;
        f6 = (float)sqrt(f6);
        if (f6 > 1.0f) f6 = 1.0f;
        glRotatef(f6 * (r->death_max_rotation != 0.0f ? r->death_max_rotation : 90.0f), 0.0f, 0.0f, 1.0f);
    }
}

static void dragon_render_model(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    int death_ticks = ent_int(e, "dragon.death_ticks", 0);
    if (death_ticks > 0) {
        float f7 = (float)death_ticks / 200.0f;
        glDepthFunc(GL_LEQUAL);
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, f7);
        rm_bind("textures/entity/enderdragon/dragon_exploding.png");
        model_render(r->model, e, f, f2, f3, f4, f5, f6);
        glAlphaFunc(GL_GREATER, 0.1f);
        glDepthFunc(GL_EQUAL);
    }
    rl_bind_texture(r, e);
    /* the hurt red pass (RenderDragon's own and setBrightness') is done by rm_model_render */
    rm_model_render(r->model, e, f, f2, f3, f4, f5, f6);
    glDepthFunc(GL_LEQUAL);
}

static void layer_dragon_eyes(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3; (void)data;
    glowing_eyes(r, e, "textures/entity/enderdragon/dragon_eyes.png", 1, f, f2, f4, f5, f6, f7);
}

static void layer_dragon_death(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)r; (void)f; (void)f2; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    int death_ticks = ent_int(e, "dragon.death_ticks", 0);
    if (death_ticks <= 0) return;
    rm_lighting(0);
    float f8 = ((float)death_ticks + f3) / 200.0f;
    float f9 = 0.0f;
    if (f8 > 0.8f) f9 = (f8 - 0.8f) / 0.2f;
    JRandom rnd;
    jr_seed(&rnd, 432);
    glDisable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glPushMatrix();
    glTranslatef(0.0f, -1.0f, -2.0f);
    for (int n = 0; (float)n < (f8 + f8 * f8) / 2.0f * 60.0f; n++) {
        glRotatef(jr_next_float(&rnd) * 360.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(jr_next_float(&rnd) * 360.0f, 0.0f, 1.0f, 0.0f);
        glRotatef(jr_next_float(&rnd) * 360.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(jr_next_float(&rnd) * 360.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(jr_next_float(&rnd) * 360.0f, 0.0f, 1.0f, 0.0f);
        glRotatef(jr_next_float(&rnd) * 360.0f + f8 * 90.0f, 0.0f, 0.0f, 1.0f);
        float f10 = jr_next_float(&rnd) * 20.0f + 5.0f + f9 * 10.0f;
        float f11 = jr_next_float(&rnd) * 2.0f + 1.0f + f9 * 2.0f;
        glBegin(GL_TRIANGLE_FAN);
        glColor4ub(255, 255, 255, (GLubyte)(int)(255.0f * (1.0f - f9)));
        glVertex3d(0.0, 0.0, 0.0);
        glColor4ub(255, 0, 255, 0);
        glVertex3d(-0.866 * (double)f11, f10, -0.5f * f11);
        glVertex3d(0.866 * (double)f11, f10, -0.5f * f11);
        glVertex3d(0.0, f10, 1.0f * f11);
        glVertex3d(-0.866 * (double)f11, f10, -0.5f * f11);
        glEnd();
    }
    glPopMatrix();
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    rm_lighting(1);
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
        float f9 = mh_sin((float)(i % 8) * ((float)M_PI * 2.0f) / 8.0f) * 0.75f;
        float f10 = mh_cos((float)(i % 8) * ((float)M_PI * 2.0f) / 8.0f) * 0.75f;
        float f11 = (float)(i % 8) / 8.0f;
        glColor4ub(0, 0, 0, 255);
        glTexCoord2f(f11, f7);
        glVertex3f(f9 * 0.2f, f10 * 0.2f, 0.0f);
        glColor4ub(255, 255, 255, 255);
        glTexCoord2f(f11, f8);
        glVertex3f(f9, f10, f6);
    }
    glEnd();
    glEnable(GL_CULL_FACE);
    rm_lighting(1);
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
}

static void dragon_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    rl_do_render(r, e, x, y, z, yaw, partial);
    Entity *c = entity_by_id(ent_int(e, "dragon.healing_crystal_id", 0));
    if (!c) return;
    rm_bind("textures/entity/endercrystal/endercrystal_beam.png");
    float f3 = mh_sin(((float)c->ticksExisted + partial) * 0.2f) / 2.0f + 0.5f;
    f3 = (f3 * f3 + f3) * 0.2f;
    float ip = 1.0f - partial;
    render_crystal_beams(x, y, z, partial, e->posX + (e->prevPosX - e->posX) * (double)ip, e->posY + (e->prevPosY - e->posY) * (double)ip,
                         e->posZ + (e->prevPosZ - e->posZ) * (double)ip, e->ticksExisted, c->posX, (double)f3 + c->posY, c->posZ);
}

static void register_dragon(void) {
    LivingRenderer *r = rl_new(mdl_dragon_new(0.0f), 0.5f, "textures/entity/enderdragon/dragon.png");
    r->apply_rotations = dragon_apply_rotations;
    r->render_model = dragon_render_model;
    r->do_render = dragon_do_render;
    rl_add_layer(r, layer_dragon_eyes, 0, NULL);
    rl_add_layer(r, layer_dragon_death, 0, NULL);
    reg("minecraft:ender_dragon", r);
}

/* ================================================================== registration */
void render_mobs_register_hostile(void) {
    register_zombies();
    register_skeletons();
    register_creeper();
    register_spiders();
    register_enderman();
    register_slimes();
    register_ghast_blaze();
    register_witch();
    register_guardians();
    register_shulker();
    register_small();
    register_illagers();
    register_wither();
    register_dragon();
}
