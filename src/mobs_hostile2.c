/* mobs_hostile2.c - EntityGuardian / EntityElderGuardian, EntityShulker, EntityVex, EntityEvoker (+ EntityEvokerFangs),
 * EntityVindicator, EntityIllusionIllager (a bow and its two spells), EntityWither and EntityDragon (whose behaviour
 * lives in dragon_fight.c). */
#include "entity_internal.h"
#include "mods.h"   /* Forge's LivingDestroyBlockEvent (mods agent) */
#include "audio.h"
#include "dragon_fight.h"
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include <float.h>

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);
int nbt_has(const Nbt *c, const char *name);

#define DRD(e) DATA(e, DragonData)

#define MONSTER (ETF_LIVING | ETF_AI | ETF_MONSTER)

static JRandom *R(Entity *e) { return &e->rand; }

static AITask *watch(Entity *e, int pri, const char *type, float dist) {
    AITask *t = ai_add(e, pri, &AI_WATCH_CLOSEST);
    t->type_name = type;
    t->f1 = dist;
    return t;
}
static AITask *nat(Entity *e, int pri, const char *type, int sight) {
    AITask *t = ai_add_target(e, pri, &AI_NEAREST_ATTACKABLE_TARGET);
    t->type_name = type;
    t->b1 = sight;
    return t;
}
static AITask *hurt_by(Entity *e, int pri, int help, const char *excluded) {
    AITask *t = ai_add_target(e, pri, &AI_HURT_BY_TARGET);
    t->i1 = help;
    t->type_name2 = excluded;
    return t;
}
static float limit_angle(float cur, float target, float max) {
    float f = wrapf(target - cur);
    if (f > max) f = max;
    if (f < -max) f = -max;
    float r = cur + f;
    if (r < 0.0f) r += 360.0f;
    else if (r > 360.0f) r -= 360.0f;
    return r;
}
static void no_fall(Entity *e, float d, float m) { (void)e; (void)d; (void)m; }
static int illager_attr(const Entity *e) { (void)e; return CREATURE_ILLAGER; }
static int undead_attr(const Entity *e) { (void)e; return CREATURE_UNDEAD; }
/* audit: World.isBlockNormalCube(pos, default) = material.isOpaque() && isFullCube(), `def` for unloaded chunks (not
 * Block.isNormalCube, which also rejects power sources, nor isBlockNormalCube, which accepts glass) */
static int w_normal_cube(World *w, int x, int y, int z, int def) {
    if (y < 0 || y >= 256) return 0;
    if (!world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return def;
    BState s = world_get_state(w, x, y, z);
    return blk_material(s)->opaque && blk_full_cube(s);
}
/* EntitySelectors.NOT_SPECTATING */
static int not_spectating(const Entity *o) { return !(o->kind == ENT_PLAYER && o->player && o->player->game_type == 3); }

/* ================================================================== guardian */
typedef struct {
    int moving, target_id, attack_time;
    float tail, prev_tail, tail_speed, spikes, prev_spikes;
    int touched_ground;
    AITask *wander;
} GuardianData;
#define GD(e) DATA(e, GuardianData)

static int is_elder(const Entity *e) { return entity_is_type(e, "elder_guardian"); }
static int guardian_attack_duration(const Entity *e) { return is_elder(e) ? 60 : 80; }

static int gattack_exec(Entity *e, AITask *t) { (void)t; Entity *tg = living_attack_target(e); return tg && entity_is_alive(tg); }
static int gattack_cont(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    (void)t;
    return is_elder(e) || entity_dist_sq(e, tg) > 9.0;
}
static void gattack_start(Entity *e, AITask *t) {
    t->timer = -10;
    nav_clear(e);
    Entity *tg = living_attack_target(e);
    if (tg) living_look_at_entity(e, tg, 90.0f, 90.0f);
    e->isAirBorne = 1;
}
static void gattack_reset(Entity *e, AITask *t) {
    (void)t;
    GD(e)->target_id = 0;
    GD(e)->attack_time = 0;
    entity_vt(e)->set_attack_target(e, NULL);
    if (GD(e)->wander) GD(e)->wander->state = 1;   /* makeUpdate */
}
static void gattack_update(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    nav_clear(e);
    if (!tg) return;
    living_look_at_entity(e, tg, 90.0f, 90.0f);
    if (!entity_can_see(e, tg)) { entity_vt(e)->set_attack_target(e, NULL); return; }
    t->timer++;
    if (t->timer == 0) {
        GD(e)->target_id = tg->id;
        GD(e)->attack_time = 0;
        world_set_entity_state(e, 21);
    } else if (t->timer >= guardian_attack_duration(e)) {
        float f = 1.0f;
        if (e->world->info.difficulty == 3) f += 2.0f;
        if (is_elder(e)) f += 2.0f;
        DamageSource m = ds_indirect_magic(e, e);
        entity_attack_from(tg, &m, f);
        DamageSource s = ds_mob(e);
        entity_attack_from(tg, &s, (float)entity_attribute(e, ATTR_ATTACK_DAMAGE));
        entity_vt(e)->set_attack_target(e, NULL);
    }
}
static const AITaskClass AI_GUARDIAN_ATTACK = {"GuardianAttack", 3, gattack_exec, gattack_cont, NULL, gattack_start, gattack_reset, gattack_update};

static int guardian_target_pred(Entity *self, Entity *o) {
    return (o->kind == ENT_PLAYER || entity_is_type(o, "squid")) && entity_dist_sq(o, self) > 9.0;
}

static void guardian_construct(Entity *e) {
    int elder = is_elder(e);
    e->lv->experience_value = 10;
    set_path_priority(e, PNT_WATER, 0.0f);
    living_set_base(e, ATTR_ATTACK_DAMAGE, elder ? 8.0 : 6.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, elder ? (double)0.3f : 0.5);
    living_set_base(e, ATTR_FOLLOW_RANGE, 16.0);
    living_set_base(e, ATTR_MAX_HEALTH, elder ? 80.0 : 30.0);
    e->health = elder ? 80.0f : 30.0f;
    if (elder) living_enable_persistence(e);
    ai_add(e, 4, &AI_GUARDIAN_ATTACK);
    AITask *mtr = ai_add(e, 5, &AI_MOVE_TOWARDS_RESTRICTION); mtr->speed = 1.0; mtr->mutex = 3;   /* audit: setMutexBits(3) */
    /* audit: EntityElderGuardian constructor: wander.setExecutionChance(400) */
    AITask *w = ai_add(e, 7, &AI_WANDER); w->speed = 1.0; w->i1 = elder ? 400 : 80; w->mutex = 3;
    GD(e)->wander = w;
    watch(e, 8, "player", 8.0f);
    AITask *t = watch(e, 8, "guardian|elder_guardian", 12.0f); t->f2 = 0.01f;   /* audit: EntityGuardian.class includes elders */
    ai_add(e, 9, &AI_LOOK_IDLE);
    t = nat(e, 1, "*living", 1); t->i1 = 10; t->pred = guardian_target_pred;
    /* audit: constructor tail: clientSideTailAnimationO = clientSideTailAnimation = rand.nextFloat() */
    GD(e)->tail = GD(e)->prev_tail = jr_next_float(R(e));
}

static void guardian_move_helper(Entity *e) {
    MoveHelper *m = &e->lv->move;
    GuardianData *g = GD(e);
    if (m->action != MOVE_TO || nav_no_path(e)) {
        e->landMovementFactor = 0.0f; e->moveForward = 0.0f;
        g->moving = 0;
        return;
    }
    double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
    double d4 = (double)mhf_sqrt(dx * dx + dy * dy + dz * dz);   /* audit: MathHelper.sqrt (float) */
    if (d4 < 1e-6) d4 = 1e-6;
    dy /= d4;
    float yaw = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
    e->rotationYaw = limit_angle(e->rotationYaw, yaw, 90.0f);
    e->renderYawOffset = e->rotationYaw;
    float f2 = (float)(m->speed * entity_attribute(e, ATTR_MOVEMENT_SPEED));
    float cur = e->landMovementFactor;
    cur += (f2 - cur) * 0.125f;
    e->landMovementFactor = cur; e->moveForward = cur;
    double d5 = sin((double)(e->ticksExisted + e->id) * 0.5) * 0.05;
    double c = cos((double)(e->rotationYaw * RAD)), s = sin((double)(e->rotationYaw * RAD));
    e->motionX += d5 * c;
    e->motionZ += d5 * s;
    d5 = sin((double)(e->ticksExisted + e->id) * 0.75) * 0.05;
    e->motionY += d5 * (s + c) * 0.25;
    e->motionY += (double)cur * dy * 0.1;
    LookHelper *lk = &e->lv->look;
    double lx = e->posX + dx / d4 * 2.0, ly = (double)entity_get_eye_height(e) + e->posY + dy / d4, lz = e->posZ + dz / d4 * 2.0;
    double cx = lk->x, cy = lk->y, cz = lk->z;
    if (!lk->looking) { cx = lx; cy = ly; cz = lz; }
    living_look_at(e, cx + (lx - cx) * 0.125, cy + (ly - cy) * 0.125, cz + (lz - cz) * 0.125, 10.0f, 40.0f);
    g->moving = 1;
}

/* GuardianSound (mobs_misc.c) reads hasTargetedEntity and getAttackAnimationScale(0) through these */
int guardian_has_targeted_entity(const Entity *e) { return GD(e)->target_id != 0; }
float guardian_attack_animation_scale(const Entity *e, float partial) {
    return ((float)GD(e)->attack_time + partial) / (float)guardian_attack_duration(e);
}

/* EntityGuardian.onLivingUpdate's world.isRemote block, which only a client's copy runs (guardian_client_tick): the
 * tail and spikes, the flop the client plays itself on land (WorldClient.playSound, no packet), two bubbles behind a
 * moving guardian, and while it has a target the attack time, the look at it and the beam's bubble trail - all from
 * the copy's own Random */
static void guardian_update_animation(Entity *e) {
    GuardianData *g = GD(e);
    g->prev_tail = g->tail;
    if (!e->inWater) {
        g->tail_speed = 2.0f;
        if (e->motionY > 0.0 && g->touched_ground && !e->silent)
            world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, is_elder(e) ? "entity.elder_guardian.flop" : "entity.guardian.flop",
                             living_sound_category(e), 1.0f, 1.0f);
        g->touched_ground = e->motionY < 0.0 && w_normal_cube(e->world, floor_i(e->posX), floor_i(e->posY) - 1, floor_i(e->posZ), 0);
    } else if (g->moving) {
        g->tail_speed = g->tail_speed < 0.5f ? 4.0f : g->tail_speed + (0.5f - g->tail_speed) * 0.1f;
    } else {
        g->tail_speed += (0.125f - g->tail_speed) * 0.2f;
    }
    g->tail += g->tail_speed;
    g->prev_spikes = g->spikes;
    if (!e->inWater) g->spikes = jr_next_float(R(e));
    else if (g->moving) g->spikes += (0.0f - g->spikes) * 0.25f;
    else g->spikes += (1.0f - g->spikes) * 0.06f;
    if (g->moving && e->inWater) {
        Vec3d lk = entity_look(e, 0.0f);
        for (int i = 0; i < 2; i++) {
            double rv0 = jr_next_double(R(e));
            double rv1 = jr_next_double(R(e));
            double rv2 = jr_next_double(R(e));
            world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX + (rv0 - 0.5) * (double)e->width - lk.x * 1.5,
                                 e->posY + rv1 * (double)e->height - lk.y * 1.5,
                                 e->posZ + (rv2 - 0.5) * (double)e->width - lk.z * 1.5, 0.0, 0.0, 0.0, 0);
        }
    }
    if (g->target_id) {
        if (g->attack_time < guardian_attack_duration(e)) g->attack_time++;
        Entity *tg = world_entity_by_id(e->world, g->target_id);
        if (tg && entity_is_living(tg)) {
            /* getLookHelper().setLookPositionWithEntity(target, 90, 90) + onUpdateLook, then the beam's bubble trail */
            living_look_at_entity(e, tg, 90.0f, 90.0f);
            entity_vt(e)->look_helper(e);
            double sc = (double)((float)g->attack_time / (float)guardian_attack_duration(e));   /* getAttackAnimationScale(0) */
            double eye = (double)entity_get_eye_height(e);
            double dx = tg->posX - e->posX, dy = tg->posY + (double)(tg->height * 0.5f) - (e->posY + eye), dz = tg->posZ - e->posZ;
            double dl = sqrt(dx * dx + dy * dy + dz * dz);
            dx /= dl; dy /= dl; dz /= dl;
            double d6 = jr_next_double(R(e));
            while (d6 < dl) {
                d6 += 1.8 - sc + jr_next_double(R(e)) * (1.7 - sc);
                world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX + dx * d6, e->posY + dy * d6 + eye, e->posZ + dz * d6, 0.0, 0.0, 0.0, 0);
            }
        }
    }
}

static void guardian_living_update(Entity *e) {
    /* the animation, the bubbles and the flop are the world.isRemote block: the server's copy skips them */
    if (e->inWater) {
        e->air = 300;
    } else if (e->onGround) {
        e->motionY += 0.5;
        e->motionX += (double)((jr_next_float(R(e)) * 2.0f - 1.0f) * 0.4f);
        e->motionZ += (double)((jr_next_float(R(e)) * 2.0f - 1.0f) * 0.4f);
        e->rotationYaw = jr_next_float(R(e)) * 360.0f;
        e->onGround = 0;
        e->isAirBorne = 1;
    }
    if (GD(e)->target_id) e->rotationYaw = e->rotationYawHead;
    living_on_living_update(e);
}

/* the client half of EntityGuardian.onLivingUpdate: the world.isRemote block above and the facing of the beam's
 * target (rotationYaw = rotationYawHead runs on both sides). The hop on land changes motion only, which the client's
 * copy takes from the server. */
static void guardian_client_tick(Entity *e) {
    guardian_update_animation(e);
    if (GD(e)->target_id) e->rotationYaw = e->rotationYawHead;
}

void server_player_game_state(Entity *e, int reason, float value);   /* server_players.c (SPacketChangeGameState) */

static void guardian_update_ai(Entity *e) {
    if (!is_elder(e)) return;
    if ((e->ticksExisted + e->id) % 1200 != 0) return;
    World *w = e->world;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        /* audit: interactionManager.survivalOrAdventure() (spectators excluded too); world.getPlayers has no alive test */
        if (p->kind != ENT_PLAYER || !p->player || p->player->is_creative || p->player->game_type == 1 || p->player->game_type == 3) continue;
        if (entity_dist_sq(e, p) >= 2500.0) continue;
        if (entity_potion_amplifier(p, EFF_MINING_FATIGUE) >= 2 && entity_potion_duration(p, EFF_MINING_FATIGUE) >= 1200) continue;
        /* SPacketChangeGameState(10) to that player alone: its client's handleChangeGameState makes the MOB_APPEARANCE
         * particle and plays the curse itself (net_client.c) - the server's world neither spawns nor plays them */
        server_player_game_state(p, 10, 0.0f);
        entity_add_potion(p, EFF_MINING_FATIGUE, 6000, 2, 0, 1);
    }
    if (!living_has_home(e)) living_set_home(e, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 16);
}

static void guardian_travel(Entity *e, float strafe, float vertical, float forward) {
    if (entity_is_in_water(e)) {
        entity_move_relative(e, strafe, vertical, forward, 0.1f);
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= (double)0.9f;
        e->motionY *= (double)0.9f;
        e->motionZ *= (double)0.9f;
        if (!GD(e)->moving && !living_attack_target(e)) e->motionY -= 0.005;
    } else {
        living_travel(e, strafe, vertical, forward);
    }
}

static int guardian_attack_from(Entity *e, const DamageSource *s, float amount) {
    GuardianData *g = GD(e);
    if (!g->moving && !(s->flags & (DS_MAGIC | DS_EXPLOSION)) && s->immediate && entity_is_living(s->immediate)) {
        /* audit: DamageSource.causeThornsDamage = EntityDamageSource("thorns").setIsThornsDamage().setMagicDamage() */
        DamageSource th = {DMG_THORNS, "thorns", e, e, DS_THORNS | DS_MAGIC | DS_DIFFICULTY_SCALED, 0.1f};   /* guardian: living, not a player */
        entity_attack_from(s->immediate, &th, 2.0f);
    }
    if (g->wander) g->wander->state = 1;
    return living_attack_from(e, s, amount);
}

static float guardian_path_weight(Entity *e, int x, int y, int z) {
    if (blk_material(world_get_state(e->world, x, y, z)) == &MAT_WATER) return 10.0f + world_light_brightness(e->world, x, y, z) - 0.5f;
    return 0.5f - world_light_brightness(e->world, x, y, z);
}
/* World.canBlockSeeSky: below sea level the column from sea level down is checked with liquids counted as clear, so
 * open water under the ocean surface "sees the sky" (plain canSeeSky stops at the water surface's height map) */
static int can_block_see_sky(World *w, int x, int y, int z) {
    int sea = world_sea_level(w);
    if (y >= sea) return world_can_see_sky(w, x, y, z);
    if (!world_can_see_sky(w, x, sea, z)) return 0;
    for (int yy = sea - 1; yy > y; yy--) {
        BState s = world_get_state(w, x, yy, z);
        if (blk_light_opacity(s) > 0 && !blk_material(s)->liquid) return 0;
    }
    return 1;
}

static int guardian_can_spawn(Entity *e) {
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    /* audit: EntityGuardian.isValidLightLevel() is true; EntityLiving.getCanSpawnHere: the block below must allow the
     * spawn (only magma refuses, and guardians are not fire immune). The sky test is canBlockSeeSky, not canSeeSky:
     * with canSeeSky every spot under water passed and guardians filled the open water of the monument's box. */
    return (jr_next_int_n(R(e), 20) == 0 || !can_block_see_sky(e->world, x, y, z)) && e->world->info.difficulty != 0 &&
           BS_ID(world_get_state(e->world, x, y - 1, z)) != 213 && guardian_path_weight(e, x, floor_i(e->bb.minY), z) >= 0.0f;
}
/* audit: checkNoEntityCollision && getCollisionBoxes(bb).isEmpty() (no liquid test) */
static int guardian_not_colliding(Entity *e) {
    if (!world_check_no_entity_collision(e->world, e->bb, e)) return 0;
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, e->bb, &l);
    int n = l.count;
    free(l.boxes);
    return n == 0;
}
static int guardian_can_breathe(Entity *e) { (void)e; return 1; }
static int guardian_get_int(const Entity *e, const char *k, int *o) {
    GuardianData *g = GD(e);
    if (!strcmp(k, "guardian.elder")) { *o = is_elder(e); return 1; }
    if (!strcmp(k, "guardian.moving")) { *o = g->moving; return 1; }
    if (!strcmp(k, "guardian.target_id")) { *o = g->target_id; return 1; }
    if (!strcmp(k, "guardian.attack_time")) { *o = g->attack_time; return 1; }
    return 0;
}
static int guardian_get_float(const Entity *e, const char *k, float *o) {
    GuardianData *g = GD(e);
    if (!strcmp(k, "guardian.spikes")) { *o = g->spikes; return 1; }
    if (!strcmp(k, "guardian.prev_spikes")) { *o = g->prev_spikes; return 1; }
    if (!strcmp(k, "guardian.tail")) { *o = g->tail; return 1; }
    if (!strcmp(k, "guardian.prev_tail")) { *o = g->prev_tail; return 1; }
    return 0;
}
static float guardian_eye(const Entity *e) { return e->height * 0.5f; }
static int guardian_vface(Entity *e) { (void)e; return 180; }
static int guardian_talk(Entity *e) { (void)e; return 160; }
static const char *guardian_ambient(Entity *e) {
    if (is_elder(e)) return e->inWater ? "entity.elder_guardian.ambient" : "entity.elder_guardian.ambient_land";
    return e->inWater ? "entity.guardian.ambient" : "entity.guardian.ambient_land";
}
static const char *guardian_hurt(Entity *e, const DamageSource *s) {
    (void)s;
    if (is_elder(e)) return e->inWater ? "entity.elder_guardian.hurt" : "entity.elder_guardian.hurt_land";
    return e->inWater ? "entity.guardian.hurt" : "entity.guardian.hurt_land";
}
static const char *guardian_death(Entity *e) {
    if (is_elder(e)) return e->inWater ? "entity.elder_guardian.death" : "entity.elder_guardian.death_land";
    return e->inWater ? "entity.guardian.death" : "entity.guardian.death_land";
}
static const char *guardian_loot(Entity *e) { return is_elder(e) ? "minecraft:entities/elder_guardian" : "minecraft:entities/guardian"; }

static int guardian_set_int(Entity *e, const char *k, int v) {
    GuardianData *g = GD(e);
    if (!strcmp(k, "guardian.moving")) { g->moving = v != 0; return 1; }
    if (!strcmp(k, "guardian.target_id")) { if (v != g->target_id) g->attack_time = 0; g->target_id = v; return 1; }
    return 0;
}
const EntityVT GUARDIAN_VT = {
    .construct = guardian_construct, .living_update = guardian_living_update,
    .client_tick = guardian_client_tick, .update_ai_tasks = guardian_update_ai, .travel = guardian_travel,
    .attack_from = guardian_attack_from, .block_path_weight = guardian_path_weight,
    .can_spawn_here = guardian_can_spawn, .is_not_colliding = guardian_not_colliding, .can_breathe_underwater = guardian_can_breathe,
    .get_int = guardian_get_int, .get_float = guardian_get_float, .set_int = guardian_set_int, .eye_height = guardian_eye, .vertical_face_speed = guardian_vface,
    .talk_interval = guardian_talk, .ambient_sound = guardian_ambient, .hurt_sound = guardian_hurt, .death_sound = guardian_death,
    .loot_table = guardian_loot, .move_helper = guardian_move_helper, .nav_kind = NAV_SWIMMER,
};

/* ================================================================== shulker */
typedef struct {
    int attach_face, peek, color, has_pos, ax, ay, az;
    float peek_amount, prev_peek_amount, client_peek;
    /* client: clientSideTeleportInterpolation and currentAttachmentPosition (getOldAttachPos), which RenderShulker
     * slides the body from for 6 ticks after ATTACHED_BLOCK_POS changes */
    int tp_interp, cur_set, cur_x, cur_y, cur_z;
    int net_x, net_y, net_z;   /* the metadata's block position until "shulker.attach_present" applies it */
} ShulkerData;
#define SHD(e) DATA(e, ShulkerData)

static const int FACE_OFF[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

/* audit: EntityShulker.updateArmorModifier - runs (and plays its sound) on every call, even when the peek value does
 * not change. COVERED_ARMOR_BONUS_MODIFIER is setSaved(false) and only applied here, so a freshly spawned or reloaded
 * closed shulker has no +20 armour until its first close; tryTeleportToNewPosition / setPosition write PEEK_TICK 0
 * directly without touching the modifier. */
static void shulker_set_peek(Entity *e, int peek) {
    int64_t m, l;
    uuid_from_string("7E0292F2-9434-48D5-A29F-9583AF7DF27F", &m, &l);
    living_remove_modifier(e, ATTR_ARMOR, m, l);
    if (peek == 0) {
        living_add_modifier(e, ATTR_ARMOR, m, l, "Covered armor bonus", 20.0, 0, 0);
        entity_play_sound(e, "entity.shulker.close", 1.0f, 1.0f);
    } else {
        entity_play_sound(e, "entity.shulker.open", 1.0f, 1.0f);
    }
    SHD(e)->peek = (int)(int8_t)peek;
}

static void shulker_update_bb(Entity *e) {
    ShulkerData *d = SHD(e);
    double x = e->posX, y = e->posY, z = e->posZ;
    AABB bb = aabb(x - 0.5, y, z - 0.5, x + 0.5, y + 1.0, z + 0.5);
    double d0 = 0.5 - (double)mh_sin((0.5f + d->peek_amount) * (float)M_PI) * 0.5;
    int opp = d->attach_face ^ 1;
    const int *o = FACE_OFF[opp];
    if (o[0] > 0) bb.maxX += d0; else if (o[0] < 0) bb.minX -= d0;
    if (o[1] > 0) bb.maxY += d0; else if (o[1] < 0) bb.minY -= d0;
    if (o[2] > 0) bb.maxZ += d0; else if (o[2] < 0) bb.minZ -= d0;
    e->bb = bb;
    entity_grid_update(e);
}

/* EntityShulker.tryTeleportToNewPosition. audit: no entity-collision test (getCollisionBoxes already lists entity
 * boxes), and the new block and PEEK_TICK 0 are only written to the data (the position follows in onUpdate). The
 * world border test is vanilla's: the shulker's own position (isInsideWorldBorder), not the target's. */
int shulker_try_teleport(Entity *e) {
    World *w = e->world;
    if (e->lv->no_ai || !entity_is_alive(e)) return 1;
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    for (int i = 0; i < 5; i++) {
        int x = bx + 8 - jr_next_int_n(R(e), 17), y = by + 8 - jr_next_int_n(R(e), 17), z = bz + 8 - jr_next_int_n(R(e), 17);
        if (y <= 0 || !world_is_air(w, x, y, z) || !world_inside_border(w, e)) continue;
        AABB box = aabb(x, y, z, x + 1.0, y + 1.0, z + 1.0);
        BoxList l = {0};
        world_get_collision_boxes(w, e, box, &l);
        int n = l.count;
        free(l.boxes);
        if (n) continue;
        ShulkerData *d = SHD(e);
        int found = 0;
        for (int f = 0; f < 6 && !found; f++) {
            if (!w_normal_cube(w, x + FACE_OFF[f][0], y + FACE_OFF[f][1], z + FACE_OFF[f][2], 0)) continue;
            d->attach_face = f;
            found = 1;
        }
        if (!found) continue;
        entity_play_sound(e, "entity.shulker.teleport", 1.0f, 1.0f);
        d->ax = x; d->ay = y; d->az = z; d->has_pos = 1;
        d->peek = 0;
        entity_vt(e)->set_attack_target(e, NULL);
        return 1;
    }
    return 0;
}

static int speek_exec(Entity *e, AITask *t) { (void)t; return !living_attack_target(e) && jr_next_int_n(R(e), 40) == 0; }
static int speek_cont(Entity *e, AITask *t) { return !living_attack_target(e) && --t->timer > 0; }
static void speek_start(Entity *e, AITask *t) { t->timer = 20 * (1 + jr_next_int_n(R(e), 3)); shulker_set_peek(e, 30); }
static void speek_reset(Entity *e, AITask *t) { (void)t; if (!living_attack_target(e)) shulker_set_peek(e, 0); }
static const AITaskClass AI_SHULKER_PEEK = {"ShulkerPeek", 0, speek_exec, speek_cont, NULL, speek_start, speek_reset, NULL};

static int sattack_exec(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    return tg && entity_is_alive(tg) && e->world->info.difficulty != 0;
}
static void sattack_start(Entity *e, AITask *t) { t->timer = 20; shulker_set_peek(e, 100); }
static void sattack_reset(Entity *e, AITask *t) { (void)t; shulker_set_peek(e, 0); }
static void sattack_update(Entity *e, AITask *t) {
    if (e->world->info.difficulty == 0) return;
    t->timer--;
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    living_look_at_entity(e, tg, 180.0f, 180.0f);
    if (entity_dist_sq(e, tg) < 400.0) {
        if (t->timer <= 0) {
            t->timer = 20 + jr_next_int_n(R(e), 10) * 20 / 2;
            Entity *shulker_bullet_create(World *w, Entity *owner, Entity *target, int axis);
            int f = SHD(e)->attach_face;
            Entity *b = shulker_bullet_create(e->world, e, tg, f <= 1 ? 1 : f <= 3 ? 2 : 0);
            if (b) world_add_entity(e->world, b);
            entity_play_sound(e, "entity.shulker.shoot", 2.0f, jr_float_diff(R(e)) * 0.2f + 1.0f);
        }
    } else {
        entity_vt(e)->set_attack_target(e, NULL);
    }
}
static const AITaskClass AI_SHULKER_ATTACK = {"ShulkerAttack", 0, sattack_exec, NULL, NULL, sattack_start, sattack_reset, sattack_update};

/* EntityShulker.AIDefenseAttack: IMob targets, only while the shulker is on a scoreboard team (commands agent:
 * scoreboard.c teams) */
static int shulker_defense_pred(Entity *self, Entity *o) { (void)self; return o->type && (o->type->flags & ETF_MONSTER); }
static int shulker_has_team(Entity *e, AITask *t) { (void)t; return sb_entity_team(e) != NULL; }
/* EntityShulker.AIAttackNearest: not in peaceful (its getTargetableArea override is unused for EntityPlayer) */
static int shulker_not_peaceful(Entity *e, AITask *t) { (void)t; return e->world->info.difficulty != 0; }

static void shulker_construct(Entity *e) {
    ShulkerData *d = SHD(e);
    d->color = 10;   /* audit: COLOR registered as (byte)DEFAULT_COLOR.getMetadata() = PURPLE (10) */
    e->isImmuneToFire = 1;
    e->lv->experience_value = 5;
    living_set_base(e, ATTR_MAX_HEALTH, 30.0);
    e->health = 30.0f;
    e->prevRenderYawOffset = e->renderYawOffset = 180.0f;
    watch(e, 1, "player", 8.0f);
    ai_add(e, 4, &AI_SHULKER_ATTACK)->mutex = 3;   /* audit: AIAttack.setMutexBits(3) */
    ai_add(e, 7, &AI_SHULKER_PEEK);
    ai_add(e, 8, &AI_LOOK_IDLE);
    hurt_by(e, 1, 1, NULL);
    AITask *t = nat(e, 2, "player", 1); t->exec_hook = shulker_not_peaceful;
    t = nat(e, 3, "*living", 1); t->i1 = 10; t->pred = shulker_defense_pred; t->exec_hook = shulker_has_team;
}

/* EntityShulker.onUpdate, both sides: peekAmount moves 0.05 a tick toward the PEEK_TICK value (a client gets that from
 * the metadata and eases its lid the same way) */
static void shulker_ease_peek(ShulkerData *d) {
    float target = (float)d->peek * 0.01f;
    d->prev_peek_amount = d->peek_amount;
    if (d->peek_amount > target) { d->peek_amount -= 0.05f; if (d->peek_amount < target) d->peek_amount = target; }
    else if (d->peek_amount < target) { d->peek_amount += 0.05f; if (d->peek_amount > target) d->peek_amount = target; }
    d->client_peek = d->peek_amount;
}

/* EntityShulker.onUpdate, both sides: an opening shell pushes what it grows into (MoverType.SHULKER), except shulkers
 * and noClip entities. On a client this is what moves the local player out of the way. */
static void shulker_push_entities(Entity *e) {
    ShulkerData *d = SHD(e);
    double dn = 0.5 - (double)mh_sin((0.5f + d->peek_amount) * (float)M_PI) * 0.5;
    double dp = 0.5 - (double)mh_sin((0.5f + d->prev_peek_amount) * (float)M_PI) * 0.5;
    double d3 = dn - dp;
    if (d3 <= 0.0) return;
    const int *o = FACE_OFF[d->attach_face ^ 1];
    Entity *local[64], **list;
    int n;
    list = world_entities_in_aabb_alloc(e->world, e, e->bb, NULL, NULL, local, 64, &n);
    for (int i = 0; i < n; i++) {
        if (entity_is_type(list[i], "shulker") || list[i]->noClip) continue;
        entity_move(list[i], 4 /* MoverType.SHULKER */, (double)o[0] * d3, (double)o[1] * d3, (double)o[2] * d3);
    }
    if (list != local) free(list);
}

/* the client half of EntityShulker.onUpdate (audit: only the lid eased here; the body did not follow the attachment
 * data, the teleport slide and the push of the local player were missing). The attachment checks and teleports are
 * server-only. */
static void shulker_client_tick(Entity *e) {
    ShulkerData *d = SHD(e);
    int have = d->has_pos;
    if (e->riding) {
        have = 0;
        float f = e->riding->rotationYaw;
        e->rotationYaw = fmodf(f, 360.0f); e->rotationPitch = 0.0f;   /* setRotation(f, 0) */
        e->renderYawOffset = e->prevRenderYawOffset = f;
    }
    shulker_ease_peek(d);
    if (!have) return;
    if (d->tp_interp > 0 && d->cur_set) d->tp_interp--;
    else { d->cur_x = d->ax; d->cur_y = d->ay; d->cur_z = d->az; d->cur_set = 1; }
    e->posX = d->ax + 0.5; e->posY = d->ay; e->posZ = d->az + 0.5;
    e->prevPosX = e->lastTickPosX = e->posX;
    e->prevPosY = e->lastTickPosY = e->posY;
    e->prevPosZ = e->lastTickPosZ = e->posZ;
    shulker_update_bb(e);
    shulker_push_entities(e);
}

/* EntityShulker.notifyDataManagerChange(ATTACHED_BLOCK_POS) on a client (entity_net.c, metadata 13): the first
 * position is taken as is, a later one starts the 6-tick slide; the entity jumps to the block (not while riding) */
void shulker_client_set_attached(Entity *e, int present, int x, int y, int z) {
    if (!e || !e->data || !entity_is_type(e, "shulker")) return;
    ShulkerData *d = SHD(e);
    d->has_pos = present;
    if (!present) return;
    d->ax = x; d->ay = y; d->az = z;
    if (e->riding) return;
    if (!d->cur_set) { d->cur_x = x; d->cur_y = y; d->cur_z = z; d->cur_set = 1; }
    else d->tp_interp = 6;
    e->posX = e->prevPosX = e->lastTickPosX = x + 0.5;
    e->posY = e->prevPosY = e->lastTickPosY = y;
    e->posZ = e->prevPosZ = e->lastTickPosZ = z + 0.5;
}

/* EntityShulker.onUpdate after super.onUpdate. audit: the attachment block is a local copy for the whole tick (a
 * teleport only moves the shulker on the next tick), piston heads / moving pistons carry the shulker along, a
 * normal cube on the open side forces a teleport, and opening pushes the entities in the growing box. */
static void shulker_tick(Entity *e) {
    ShulkerData *d = SHD(e);
    /* EntityShulker.setPosition (ticksExisted != 0): an outside move (/tp, dismount, a vehicle carrying it through
     * updatePassenger) re-attaches at the new block and closes the shell without the armour update (audit: a riding
     * shulker was skipped, so one in a minecart stayed open across blocks) */
    if (d->has_pos && e->ticksExisted != 0 &&
        (floor_i(e->posX) != d->ax || floor_i(e->posY) != d->ay || floor_i(e->posZ) != d->az)) {
        d->ax = floor_i(e->posX); d->ay = floor_i(e->posY); d->az = floor_i(e->posZ);
        d->peek = 0;
        e->isAirBorne = 1;
    }
    living_tick(e);
    if (e->isDead) return;
    World *w = e->world;
    if (!d->has_pos) { d->ax = floor_i(e->posX); d->ay = floor_i(e->posY); d->az = floor_i(e->posZ); d->has_pos = 1; }
    int have = 1, bx = d->ax, by = d->ay, bz = d->az;
    if (e->riding) {
        have = 0;
        float f = e->riding->rotationYaw;
        e->rotationYaw = fmodf(f, 360.0f); e->rotationPitch = 0.0f;   /* setRotation(f, 0) */
        e->renderYawOffset = e->prevRenderYawOffset = f;
    } else {
        BState s = world_get_state(w, bx, by, bz);
        if (blk_material(s) != &MAT_AIR) {
            int id = BS_ID(s);
            if (id == ID_PISTON_EXTENSION || id == ID_PISTON_HEAD) {
                int f = bs_get(s, &PROP_FACING);
                if (world_is_air(w, bx + FACE_OFF[f][0], by + FACE_OFF[f][1], bz + FACE_OFF[f][2])) {
                    bx += FACE_OFF[f][0]; by += FACE_OFF[f][1]; bz += FACE_OFF[f][2];
                    d->ax = bx; d->ay = by; d->az = bz;
                } else {
                    shulker_try_teleport(e);
                }
            } else {
                shulker_try_teleport(e);
            }
        }
        const int *o = FACE_OFF[d->attach_face];
        if (!w_normal_cube(w, bx + o[0], by + o[1], bz + o[2], 0)) {
            int found = 0;
            for (int f = 0; f < 6 && !found; f++)
                if (w_normal_cube(w, bx + FACE_OFF[f][0], by + FACE_OFF[f][1], bz + FACE_OFF[f][2], 0)) { d->attach_face = f; found = 1; }
            if (!found) shulker_try_teleport(e);
        }
        o = FACE_OFF[d->attach_face ^ 1];
        if (w_normal_cube(w, bx + o[0], by + o[1], bz + o[2], 0)) shulker_try_teleport(e);
    }
    shulker_ease_peek(d);
    if (!have) return;
    e->posX = bx + 0.5; e->posY = by; e->posZ = bz + 0.5;
    e->prevPosX = e->lastTickPosX = e->posX;
    e->prevPosY = e->lastTickPosY = e->posY;
    e->prevPosZ = e->lastTickPosZ = e->posZ;
    shulker_update_bb(e);
    shulker_push_entities(e);
}

/* EntityShulker.onLivingUpdate tail (motion and yaw pinned after the living update) + onUpdate's riding branch */
static void shulker_living_update(Entity *e) {
    living_on_living_update(e);
    e->motionX = e->motionY = e->motionZ = 0.0;
    e->prevRenderYawOffset = e->renderYawOffset = 180.0f;
    e->rotationYaw = 180.0f;
}

static int shulker_attack_from(Entity *e, const DamageSource *s, float amount) {
    /* isClosed() && getImmediateSource() instanceof EntityArrow (arrows, tipped and spectral arrows) */
    if (SHD(e)->peek == 0 && s->immediate && (s->immediate->kind == ENT_ARROW || entity_is_type(s->immediate, "arrow") ||
                                              entity_is_type(s->immediate, "spectral_arrow"))) return 0;
    if (!living_attack_from(e, s, amount)) return 0;
    if ((double)e->health < (double)entity_max_health(e) * 0.5 && jr_next_int_n(R(e), 4) == 0) shulker_try_teleport(e);
    return 1;
}
static int shulker_solid_box(Entity *e, AABB *out) { if (!entity_is_alive(e)) return 0; *out = e->bb; return 1; }
static void shulker_apply_collision(Entity *e, Entity *o) { (void)e; (void)o; }
static void shulker_initial(Entity *e, float f) {
    living_on_initial_spawn(e, f);
    e->renderYawOffset = e->prevRenderYawOffset = 180.0f;
    e->rotationYawHead = e->prevRotationYawHead = 180.0f;
    e->rotationYaw = e->prevRotationYaw = 180.0f;
}
static void shulker_read(Entity *e, const Nbt *t) {
    ShulkerData *d = SHD(e);
    /* audit: EnumFacing.byIndex(getByte) = VALUES[abs(i % 6)]; a missing Color reads as byte 0 (white); the covered
     * armour modifier is not saved and not re-applied on load */
    int af = (int)(int8_t)nbt_int(t, "AttachFace", 0) % 6;
    d->attach_face = af < 0 ? -af : af;
    d->peek = (int)(int8_t)nbt_int(t, "Peek", 0);
    d->color = (int)(int8_t)nbt_int(t, "Color", 0);
    if (nbt_has(t, "APX")) {
        d->ax = (int)nbt_int(t, "APX", 0); d->ay = (int)nbt_int(t, "APY", 0); d->az = (int)nbt_int(t, "APZ", 0); d->has_pos = 1;
    } else {
        d->has_pos = 0;
    }
    /* peekAmount is not saved: a loaded shulker eases open from 0 like vanilla */
}
static void shulker_write(Entity *e, Nbt *t) {
    ShulkerData *d = SHD(e);
    nbt_set_int(t, TAG_BYTE, "AttachFace", (int8_t)d->attach_face);
    nbt_set_int(t, TAG_BYTE, "Peek", (int8_t)d->peek);
    nbt_set_int(t, TAG_BYTE, "Color", (int8_t)d->color);
    if (d->has_pos) {
        nbt_set_int(t, TAG_INT, "APX", d->ax);
        nbt_set_int(t, TAG_INT, "APY", d->ay);
        nbt_set_int(t, TAG_INT, "APZ", d->az);
    }
}
static int shulker_get_int(const Entity *e, const char *k, int *o) {
    ShulkerData *d = SHD(e);
    if (!strcmp(k, "shulker.color")) { *o = d->color; return 1; }
    if (!strcmp(k, "shulker.attach_face")) { *o = d->attach_face; return 1; }
    if (!strcmp(k, "shulker.peek_tick")) { *o = d->peek; return 1; }   /* PEEK_TICK, what the metadata carries */
    /* ATTACHED_BLOCK_POS (metadata 13) and the client's slide state (RenderShulker.doRender) */
    if (!strcmp(k, "shulker.has_pos")) { *o = d->has_pos; return 1; }
    if (!strcmp(k, "shulker.ax")) { *o = d->ax; return 1; }
    if (!strcmp(k, "shulker.ay")) { *o = d->ay; return 1; }
    if (!strcmp(k, "shulker.az")) { *o = d->az; return 1; }
    if (!strcmp(k, "shulker.tp_interp")) { *o = d->cur_set ? d->tp_interp : 0; return 1; }
    if (!strcmp(k, "shulker.old_x")) { *o = d->cur_x; return 1; }
    if (!strcmp(k, "shulker.old_y")) { *o = d->cur_y; return 1; }
    if (!strcmp(k, "shulker.old_z")) { *o = d->cur_z; return 1; }
    return 0;
}
static int shulker_get_float(const Entity *e, const char *k, float *o) {
    ShulkerData *d = SHD(e);
    if (!strcmp(k, "shulker.peek") || !strcmp(k, "shulker.client_peek")) { *o = d->peek_amount; return 1; }
    if (!strcmp(k, "shulker.prev_peek")) { *o = d->prev_peek_amount; return 1; }
    return 0;
}
/* audit: playLivingSound is skipped while closed (NULL here skips the sound and its pitch roll the same way) */
static const char *shulker_ambient(Entity *e) { return SHD(e)->peek == 0 ? NULL : "entity.shulker.ambient"; }
static const char *shulker_hurt(Entity *e, const DamageSource *s) { (void)s; return SHD(e)->peek == 0 ? "entity.shulker.hurt_closed" : "entity.shulker.hurt"; }
static const char *shulker_death(Entity *e) { (void)e; return "entity.shulker.death"; }
static const char *shulker_loot(Entity *e) { (void)e; return "minecraft:entities/shulker"; }
static float shulker_eye(const Entity *e) { (void)e; return 0.5f; }
static int shulker_vface(Entity *e) { (void)e; return 180; }
static int shulker_hface(Entity *e) { (void)e; return 180; }
static int shulker_can_despawn(Entity *e) { (void)e; return 0; }

/* client: "shulker.peek" is the PEEK_TICK entry (0..100); the lid eases toward it in shulker_client_tick */
static int shulker_set_int(Entity *e, const char *k, int v) {
    ShulkerData *d = SHD(e);
    if (!strcmp(k, "shulker.attach_face")) { d->attach_face = v >= 0 && v < 6 ? v : 0; return 1; }
    if (!strcmp(k, "shulker.color")) { d->color = v; return 1; }
    if (!strcmp(k, "shulker.peek")) { d->peek = (int)(int8_t)v; return 1; }
    /* metadata 13 (entity_net.c): the position, then whether it is present, which notifies */
    if (!strcmp(k, "shulker.attach_x")) { d->net_x = v; return 1; }
    if (!strcmp(k, "shulker.attach_y")) { d->net_y = v; return 1; }
    if (!strcmp(k, "shulker.attach_z")) { d->net_z = v; return 1; }
    if (!strcmp(k, "shulker.attach_present")) { shulker_client_set_attached(e, v != 0, d->net_x, d->net_y, d->net_z); return 1; }
    return 0;
}
const EntityVT SHULKER_VT = {
    .construct = shulker_construct, .tick = shulker_tick, .client_tick = shulker_client_tick, .attack_from = shulker_attack_from,
    .solid_box = shulker_solid_box,
    .living_update = shulker_living_update, .apply_collision = shulker_apply_collision, .on_initial_spawn = shulker_initial,
    .read_nbt = shulker_read, .write_nbt = shulker_write, .get_int = shulker_get_int, .get_float = shulker_get_float, .set_int = shulker_set_int,
    .ambient_sound = shulker_ambient, .hurt_sound = shulker_hurt, .death_sound = shulker_death, .loot_table = shulker_loot,
    .eye_height = shulker_eye, .vertical_face_speed = shulker_vface, .horizontal_face_speed = shulker_hface,
    .can_despawn = shulker_can_despawn, .fall = no_fall,
};

/* ================================================================== vex */
/* owner_*: EntityVex.owner is an object reference that outlives the owner's removal (not saved). The owner is looked
 * up by id while it is in the world; owner_target_id / owner_most / owner_least keep what the dead object still
 * answers once it is gone (its getAttackTarget, frozen since its AI stopped, and its scoreboard entry). */
typedef struct {
    int owner_id; int has_bound, bx, by, bz; int limited, life_ticks; int charging;
    int owner_target_id; int64_t owner_most, owner_least;
} VexData;
#define VXD(e) DATA(e, VexData)

static void vex_move_helper(Entity *e) {
    MoveHelper *m = &e->lv->move;
    if (m->action != MOVE_TO) return;
    double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
    double d3 = (double)mhf_sqrt(dx * dx + dy * dy + dz * dz);   /* audit: MathHelper.sqrt (float) */
    double avg = ((e->bb.maxX - e->bb.minX) + (e->bb.maxY - e->bb.minY) + (e->bb.maxZ - e->bb.minZ)) / 3.0;
    if (d3 < avg) {
        m->action = MOVE_WAIT;
        e->motionX *= 0.5; e->motionY *= 0.5; e->motionZ *= 0.5;
        return;
    }
    e->motionX += dx / d3 * 0.05 * m->speed;
    e->motionY += dy / d3 * 0.05 * m->speed;
    e->motionZ += dz / d3 * 0.05 * m->speed;
    Entity *tg = living_attack_target(e);
    if (!tg) {
        e->rotationYaw = -((float)mh_atan2(e->motionX, e->motionZ)) * 57.295776f;
    } else {
        double tx = tg->posX - e->posX, tz = tg->posZ - e->posZ;
        e->rotationYaw = -((float)mh_atan2(tx, tz)) * 57.295776f;
    }
    e->renderYawOffset = e->rotationYaw;
}

static int vcharge_exec(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    return tg && e->lv->move.action != MOVE_TO && jr_next_int_n(R(e), 7) == 0 && entity_dist_sq(e, tg) > 4.0;
}
static int vcharge_cont(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    return e->lv->move.action == MOVE_TO && VXD(e)->charging && tg && entity_is_alive(tg);
}
static void vcharge_start(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    Vec3d p = entity_eye_pos(tg, 1.0f);
    living_move_to(e, p.x, p.y, p.z, 1.0);
    VXD(e)->charging = 1;
    entity_play_sound(e, "entity.vex.charge", 1.0f, 1.0f);
}
static void vcharge_reset(Entity *e, AITask *t) { (void)t; VXD(e)->charging = 0; }
static void vcharge_update(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    if (aabb_intersects(e->bb, tg->bb)) {
        entity_vt(e)->attack_entity_as_mob(e, tg);
        VXD(e)->charging = 0;
    } else if (entity_dist_sq(e, tg) < 9.0) {
        Vec3d p = entity_eye_pos(tg, 1.0f);
        living_move_to(e, p.x, p.y, p.z, 1.0);
    }
}
static const AITaskClass AI_VEX_CHARGE = {"VexChargeAttack", 1, vcharge_exec, vcharge_cont, NULL, vcharge_start, vcharge_reset, vcharge_update};

static int vrand_exec(Entity *e, AITask *t) { (void)t; return e->lv->move.action != MOVE_TO && jr_next_int_n(R(e), 7) == 0; }
static int vrand_cont(Entity *e, AITask *t) { (void)e; (void)t; return 0; }
static void vrand_update(Entity *e, AITask *t) {
    (void)t;
    VexData *d = VXD(e);
    int x0 = d->has_bound ? d->bx : floor_i(e->posX), y0 = d->has_bound ? d->by : floor_i(e->posY), z0 = d->has_bound ? d->bz : floor_i(e->posZ);
    for (int i = 0; i < 3; i++) {
        int x = x0 + jr_next_int_n(R(e), 15) - 7, y = y0 + jr_next_int_n(R(e), 11) - 5, z = z0 + jr_next_int_n(R(e), 15) - 7;
        if (world_is_air(e->world, x, y, z)) {
            living_move_to(e, x + 0.5, y + 0.5, z + 0.5, 0.25);
            if (!living_attack_target(e)) living_look_at(e, x + 0.5, y + 0.5, z + 0.5, 180.0f, 20.0f);
            break;
        }
    }
}
static const AITaskClass AI_VEX_MOVE_RANDOM = {"VexMoveRandom", 1, vrand_exec, vrand_cont, NULL, NULL, NULL, vrand_update};

/* EntityVex.owner.getAttackTarget(): the live owner's, else what the removed owner still holds (audit: a removed
 * owner was forgotten, so a vex stopped copying its evoker's target once the evoker had died and despawned) */
static Entity *vex_owner_target(Entity *e, int *has_owner) {
    VexData *d = VXD(e);
    Entity *owner = d->owner_id ? world_entity_by_id(e->world, d->owner_id) : NULL;
    *has_owner = d->owner_id != 0;
    if (owner && owner->lv) return living_attack_target(owner);
    return d->owner_id && d->owner_target_id ? world_entity_by_id(e->world, d->owner_target_id) : NULL;
}

/* EntityVex.AICopyOwnerTarget */
static int vcopy_exec(Entity *e, AITask *t) {
    int has_owner;
    Entity *tg = vex_owner_target(e, &has_owner);
    if (!has_owner) return 0;
    if (!tg || !ai_is_suitable_target(e, tg, 0, 0)) return 0;
    t->target = tg;
    return 1;
}
/* audit: EntityAITarget.shouldContinueExecuting / startExecuting / resetTask (checkSight false, follow range, player
 * disableDamage, clears the attack target on reset). EntityAITarget.target stays null for this task, so only the vex's
 * own attack target is followed. */
static int vcopy_cont(Entity *e, AITask *t) { return AI_NEAREST_ATTACKABLE_TARGET.should_continue(e, t); }
static void vcopy_start(Entity *e, AITask *t) { AI_NEAREST_ATTACKABLE_TARGET.start(e, t); t->target = NULL; }
static void vcopy_reset(Entity *e, AITask *t) { AI_NEAREST_ATTACKABLE_TARGET.reset(e, t); }
static const AITaskClass AI_VEX_COPY_OWNER_TARGET = {"VexCopyOwnerTarget", 0, vcopy_exec, vcopy_cont, NULL, vcopy_start, vcopy_reset, NULL};

static void vex_construct(Entity *e) {
    e->isImmuneToFire = 1;
    e->lv->experience_value = 3;
    living_set_base(e, ATTR_MAX_HEALTH, 14.0);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 4.0);
    e->health = 14.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 4, &AI_VEX_CHARGE);
    ai_add(e, 8, &AI_VEX_MOVE_RANDOM);
    AITask *t = watch(e, 9, "player", 3.0f); t->f2 = 1.0f;
    watch(e, 10, "*entity_living", 8.0f);
    hurt_by(e, 1, 1, "vex");   /* audit: EntityAIHurtByTarget(this, true, EntityVex.class) */
    ai_add_target(e, 2, &AI_VEX_COPY_OWNER_TARGET);
    nat(e, 3, "player", 1);
}

static void vex_tick(Entity *e) {
    {   /* keep what the owner object answers for when it leaves the world */
        VexData *d = VXD(e);
        Entity *owner = d->owner_id ? world_entity_by_id(e->world, d->owner_id) : NULL;
        if (owner && owner->lv) {
            Entity *tg = living_attack_target(owner);
            d->owner_target_id = tg ? tg->id : 0;
            d->owner_most = owner->uuid_most; d->owner_least = owner->uuid_least;
        }
    }
    e->noClip = 1;
    living_tick(e);
    e->noClip = 0;
    e->no_gravity = 1;
    VexData *d = VXD(e);
    if (d->limited && --d->life_ticks <= 0) {
        d->life_ticks = 20;
        entity_attack(e, DMG_STARVE, 1.0f);
    }
}
/* audit: EntityVex.onInitialSpawn: iron sword (drop chance 0), setEnchantmentBasedOnDifficulty, then super */
static void vex_initial(Entity *e, float f) {
    living_set_slot(e, EQ_MAINHAND, stack_make(267, 1, 0));
    living_set_drop_chance(e, EQ_MAINHAND, 0.0f);
    living_set_enchantment_based_on_difficulty(e, f);
    living_on_initial_spawn(e, f);
}
/* audit: EntityVex.move calls doBlockCollisions after every move, even the noClip ones of onUpdate (travel is the only
 * move of a vex's tick) */
static void vex_travel(Entity *e, float strafe, float vertical, float forward) {
    living_travel(e, strafe, vertical, forward);
    entity_do_block_collisions(e);
}
static void vex_read(Entity *e, const Nbt *t) {
    VexData *d = VXD(e);
    if (nbt_has(t, "BoundX")) { d->bx = (int)nbt_int(t, "BoundX", 0); d->by = (int)nbt_int(t, "BoundY", 0); d->bz = (int)nbt_int(t, "BoundZ", 0); d->has_bound = 1; }
    if (nbt_has(t, "LifeTicks")) { d->limited = 1; d->life_ticks = (int)nbt_int(t, "LifeTicks", 0); }
}
static void vex_write(Entity *e, Nbt *t) {
    VexData *d = VXD(e);
    if (d->has_bound) { nbt_set_int(t, TAG_INT, "BoundX", d->bx); nbt_set_int(t, TAG_INT, "BoundY", d->by); nbt_set_int(t, TAG_INT, "BoundZ", d->bz); }
    if (d->limited) nbt_set_int(t, TAG_INT, "LifeTicks", d->life_ticks);
}
static int vex_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "vex.charging")) { *o = VXD(e)->charging; return 1; } return 0; }
static const char *vex_ambient(Entity *e) { (void)e; return "entity.vex.ambient"; }
static const char *vex_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.vex.hurt"; }
static const char *vex_death(Entity *e) { (void)e; return "entity.vex.death"; }
static const char *vex_loot(Entity *e) { (void)e; return "minecraft:entities/vex"; }

static int vex_set_int(Entity *e, const char *k, int v) { if (!strcmp(k, "vex.charging")) { VXD(e)->charging = v != 0; return 1; } return 0; }
const EntityVT VEX_VT = {
    .construct = vex_construct, .tick = vex_tick, .on_initial_spawn = vex_initial, .read_nbt = vex_read, .write_nbt = vex_write,
    .get_int = vex_get_int, .set_int = vex_set_int, .ambient_sound = vex_ambient, .hurt_sound = vex_hurt, .death_sound = vex_death, .loot_table = vex_loot,
    .move_helper = vex_move_helper, .travel = vex_travel,
};

void vex_setup(Entity *vex, Entity *owner, int bx, int by, int bz, int life) {
    VexData *d = VXD(vex);
    d->owner_id = owner ? owner->id : 0;
    if (owner) {
        Entity *tg = owner->lv ? living_attack_target(owner) : NULL;
        d->owner_target_id = tg ? tg->id : 0;
        d->owner_most = owner->uuid_most; d->owner_least = owner->uuid_least;
    }
    d->has_bound = 1; d->bx = bx; d->by = by; d->bz = bz;
    d->limited = 1; d->life_ticks = life;
}

/* ================================================================== illagers */
/* EntitySpellcasterIllager.SpellType: 0 none, 1 summon vex, 2 fangs, 3 wololo, 4 disappear (illusioner mirror),
 * 5 blindness (illusioner). ghost_time / ghost[2][4] are EntityIllusionIllager's renderLocations. */
typedef struct {
    int spell_ticks, spell, aggressive, johnny, wololo_sheep_id; int next_spell[6];
    int blindness_last_target;
    int ghost_time; float ghost[2][4][3];
    char seen_name[64];   /* last custom name looked at for EntityVindicator.setCustomNameTag("Johnny") */
} IllagerData;
#define ILD(e) DATA(e, IllagerData)

static int is_evoker(const Entity *e) { return entity_is_type(e, "evocation_illager"); }
static int is_vindicator(const Entity *e) { return entity_is_type(e, "vindication_illager"); }

static int illager_spellcasting(Entity *e) { return ILD(e)->spell_ticks > 0; }

/* AIUseSpell family: i1 = spell id, i2 = warmup, state = casting time, timer3 = interval; timer = warmup countdown */
static int count_vex(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "vex"); }
static int is_blue_sheep(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "sheep") && entity_get_int(o, "sheep.color", 0) == 11; }

static int spell_exec(Entity *e, AITask *t) {
    IllagerData *d = ILD(e);
    int spell = t->i1;
    if (spell == 3) {   /* wololo */
        if (living_attack_target(e) || illager_spellcasting(e) || e->ticksExisted < d->next_spell[3] || !gamerule_bool(e->world, "mobGriefing", 1)) return 0;
        Entity *local[256], **list;   /* audit: the whole list sizes rand.nextInt(list.size()), however long */
        int n;
        list = living_query_all(e->world, e, aabb_grow(e->bb, 16.0, 4.0, 16.0), is_blue_sheep, NULL, local, 256, &n);
        if (n > 0) d->wololo_sheep_id = list[jr_next_int_n(R(e), n)]->id;
        if (list != local) free(list);
        return n > 0;
    }
    if (!living_attack_target(e) || illager_spellcasting(e) || e->ticksExisted < d->next_spell[spell]) return 0;
    if (spell == 1) {
        Entity *list[16];
        int n = world_entities_in_aabb(e->world, e, aabb_grow(e->bb, 16.0, 16.0, 16.0), count_vex, NULL, list, 16);
        return jr_next_int_n(R(e), 8) + 1 > n;
    }
    /* EntityIllusionIllager.AIMirriorSpell: only while not already invisible */
    if (spell == 4) return entity_potion_amplifier(e, EFF_INVISIBILITY) < 0;
    /* EntityIllusionIllager.AIBlindnessSpell: a new target, and only above normal difficulty */
    if (spell == 5) {
        Entity *tg = living_attack_target(e);
        if (tg->id == d->blindness_last_target) return 0;
        return difficulty_additional_at(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ)) > 2.0f;
    }
    return 1;
}
static int spell_cont(Entity *e, AITask *t) {
    if (t->i1 == 3) return ILD(e)->wololo_sheep_id && t->timer > 0;
    return living_attack_target(e) && t->timer > 0;
}
static void spell_start(Entity *e, AITask *t) {
    IllagerData *d = ILD(e);
    t->timer = t->i2;
    d->spell_ticks = t->state;
    d->next_spell[t->i1] = e->ticksExisted + t->timer3;
    static const char *prep[6] = {NULL, "entity.evocation_illager.prepare_summon", "entity.evocation_illager.prepare_attack",
                                  "entity.evocation_illager.prepare_wololo", "entity.illusion_illager.prepare_mirror",
                                  "entity.illusion_illager.prepare_blindness"};
    if (prep[t->i1]) entity_play_sound(e, prep[t->i1], 1.0f, 1.0f);
    d->spell = t->i1;
    if (t->i1 == 5) { Entity *tg = living_attack_target(e); if (tg) d->blindness_last_target = tg->id; }
}
static void spell_reset(Entity *e, AITask *t) { if (t->i1 == 3) { ILD(e)->wololo_sheep_id = 0; } }

static void spawn_fangs(Entity *e, double x, double z, double min_y, double max_y, float yaw, int delay) {
    World *w = e->world;
    int bx = floor_i(x), by = floor_i(max_y), bz = floor_i(z);
    int found = 0;
    double d = 0.0;
    do {
        if (!blk_is_normal_cube(world_get_state(w, bx, by, bz)) && blk_is_normal_cube(world_get_state(w, bx, by - 1, bz))) {
            if (!world_is_air(w, bx, by, bz)) {
                BState s = world_get_state(w, bx, by, bz);
                const Block *b = bs_block(s);
                AABB box;
                if (b->cls->collision_box(b, s, w, bx, by, bz, &box)) d = box.maxY;
            }
            found = 1;
            break;
        }
        by--;
    } while (by >= floor_i(min_y) - 1);
    if (!found) return;
    Entity *evoker_fangs_create(World *w, double x, double y, double z, float yaw, int warmup, Entity *owner);
    Entity *f = evoker_fangs_create(w, x, (double)by + d, z, yaw, delay, e);
    if (f) world_add_entity(w, f);
}

static void spell_update(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (--t->timer != 0) return;
    World *w = e->world;
    IllagerData *d = ILD(e);
    switch (t->i1) {
    case 1:
        for (int i = 0; i < 3; i++) {
            int x = floor_i(e->posX) - 2 + jr_next_int_n(R(e), 5), y = floor_i(e->posY) + 1, z = floor_i(e->posZ) - 2 + jr_next_int_n(R(e), 5);
            Entity *v = entity_create_by_name(w, "vex");
            if (!v) continue;
            entity_set_location_and_angles(v, x + 0.5, y, z + 0.5, 0.0f, 0.0f);   /* audit: moveToBlockPosAndAngles centres */
            entity_after_spawn_init(v);
            vex_setup(v, e, x, y, z, 20 * (30 + jr_next_int_n(R(e), 90)));
            world_add_entity(w, v);
        }
        break;
    case 2:
        if (tg) {
            double min_y = tg->posY < e->posY ? tg->posY : e->posY;
            double max_y = (tg->posY > e->posY ? tg->posY : e->posY) + 1.0;
            float f = (float)mh_atan2(tg->posZ - e->posZ, tg->posX - e->posX);
            if (entity_dist_sq(e, tg) < 9.0) {
                for (int i = 0; i < 5; i++) {
                    float f1 = f + (float)i * (float)M_PI * 0.4f;
                    spawn_fangs(e, e->posX + (double)mh_cos(f1) * 1.5, e->posZ + (double)mh_sin(f1) * 1.5, min_y, max_y, f1, 0);
                }
                for (int i = 0; i < 8; i++) {
                    float f2 = f + (float)i * (float)M_PI * 2.0f / 8.0f + 1.2566371f;
                    spawn_fangs(e, e->posX + (double)mh_cos(f2) * 2.5, e->posZ + (double)mh_sin(f2) * 2.5, min_y, max_y, f2, 3);
                }
            } else {
                for (int l = 0; l < 16; l++) {
                    double d2 = 1.25 * (double)(l + 1);
                    spawn_fangs(e, e->posX + (double)mh_cos(f) * d2, e->posZ + (double)mh_sin(f) * d2, min_y, max_y, f, l);
                }
            }
        }
        break;
    case 3: {
        Entity *sheep = d->wololo_sheep_id ? world_entity_by_id(w, d->wololo_sheep_id) : NULL;
        if (sheep && entity_is_alive(sheep)) {
            void sheep_set_color(Entity *e, int c);
            sheep_set_color(sheep, 14);
        }
        break;
    }
    case 4:   /* AIMirriorSpell.castSpell */
        entity_add_potion(e, EFF_INVISIBILITY, 1200, 0, 0, 1);
        break;
    case 5:   /* AIBlindnessSpell.castSpell */
        if (tg) entity_add_potion(tg, EFF_BLINDNESS, 400, 0, 0, 1);
        break;
    }
    /* EntitySpellcasterIllager.getSpellSound: the evoker has its own, every other illager uses the shared one */
    static const char *snd[6] = {NULL, "entity.evocation_illager.cast_spell", "entity.evocation_illager.cast_spell",
                                 "entity.evocation_illager.cast_spell", "entity.illusion_illager.cast_spell",
                                 "entity.illusion_illager.cast_spell"};
    if (snd[t->i1]) entity_play_sound(e, snd[t->i1], 1.0f, 1.0f);
}
static const AITaskClass AI_EVOKER_SPELL = {"EvokerSpell", 0, spell_exec, spell_cont, NULL, spell_start, spell_reset, spell_update};

/* AICastingApell */
static int casting_exec(Entity *e, AITask *t) { (void)t; return illager_spellcasting(e); }
static void casting_start(Entity *e, AITask *t) { (void)t; nav_clear(e); }
static void casting_reset(Entity *e, AITask *t) { (void)t; ILD(e)->spell = 0; }
/* audit: looks with getHorizontalFaceSpeed() / getVerticalFaceSpeed() (10 / 40); only EntityEvoker.AICastingSpell also
 * looks at its wololo sheep */
static void casting_update(Entity *e, AITask *t) {
    (void)t;
    const EntityVT *vt = entity_vt(e);
    float hs = (float)(vt->horizontal_face_speed ? vt->horizontal_face_speed(e) : 10);
    float vs = (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40);
    Entity *tg = living_attack_target(e);
    if (tg) living_look_at_entity(e, tg, hs, vs);
    else if (is_evoker(e) && ILD(e)->wololo_sheep_id) {
        Entity *s = world_entity_by_id(e->world, ILD(e)->wololo_sheep_id);
        if (s) living_look_at_entity(e, s, hs, vs);
    }
}
static const AITaskClass AI_CASTING_SPELL = {"CastingSpell", 3, casting_exec, NULL, NULL, casting_start, casting_reset, casting_update};

static AITask *add_spell(Entity *e, int pri, int spell, int warmup, int casting, int interval) {
    AITask *t = ai_add(e, pri, &AI_EVOKER_SPELL);
    t->i1 = spell; t->i2 = warmup; t->state = casting; t->timer3 = interval;
    return t;
}

/* EntityVindicator.AIJohnnyAttack: NearestAttackableTarget(EntityLivingBase, chance 0, checkSight, nearbyOnly,
 * JOHNNY_SELECTOR = attackable()) that only runs for Johnny */
static int johnny_exec(Entity *e, AITask *t) { (void)t; return ILD(e)->johnny; }
static int johnny_pred(Entity *self, Entity *o) { (void)self; return !entity_is_type(o, "armor_stand"); }

static void illager_construct(Entity *e) {
    ai_add(e, 0, &AI_SWIMMING);
    if (is_evoker(e)) {
        e->lv->experience_value = 10;
        living_set_base(e, ATTR_MOVEMENT_SPEED, 0.5);
        living_set_base(e, ATTR_FOLLOW_RANGE, 12.0);
        living_set_base(e, ATTR_MAX_HEALTH, 24.0);
        e->health = 24.0f;
        ai_add(e, 1, &AI_CASTING_SPELL);
        AITask *t = ai_add(e, 2, &AI_AVOID_ENTITY); t->type_name = "player"; t->f1 = 8.0f; t->speed = 0.6; t->speed2 = 1.0;
        add_spell(e, 4, 1, 20, 100, 340);
        add_spell(e, 5, 2, 20, 40, 100);
        add_spell(e, 6, 3, 40, 60, 140);
        ai_add(e, 8, &AI_WANDER)->speed = 0.6;
        t = watch(e, 9, "player", 3.0f); t->f2 = 1.0f;
        watch(e, 10, "*entity_living", 8.0f);
        hurt_by(e, 1, 1, "*illager");
        t = nat(e, 2, "player", 1); t->unseen_memory = 300;
        nat(e, 3, "villager", 0)->unseen_memory = 300;
        nat(e, 3, "villager_golem", 0);
    } else if (is_vindicator(e)) {
        e->lv->experience_value = 5;
        living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.35f);
        living_set_base(e, ATTR_FOLLOW_RANGE, 12.0);
        living_set_base(e, ATTR_MAX_HEALTH, 24.0);
        living_set_base(e, ATTR_ATTACK_DAMAGE, 5.0);
        e->health = 24.0f;
        ai_add(e, 4, &AI_ATTACK_MELEE)->speed = 1.0;
        ai_add(e, 8, &AI_WANDER)->speed = 0.6;
        AITask *t = watch(e, 9, "player", 3.0f); t->f2 = 1.0f;
        watch(e, 10, "*entity_living", 8.0f);
        hurt_by(e, 1, 1, "vindication_illager");
        nat(e, 2, "player", 1);
        nat(e, 3, "villager", 1);
        nat(e, 3, "villager_golem", 1);
        t = nat(e, 4, "*living", 1); t->i1 = -1; t->b2 = 1; t->exec_hook = johnny_exec; t->pred = johnny_pred;
    } else {   /* illusioner */
        e->lv->experience_value = 5;
        living_set_base(e, ATTR_MOVEMENT_SPEED, 0.5);
        living_set_base(e, ATTR_FOLLOW_RANGE, 18.0);
        living_set_base(e, ATTR_MAX_HEALTH, 32.0);
        e->health = 32.0f;
        ai_add(e, 1, &AI_CASTING_SPELL);
        add_spell(e, 4, 4, 20, 20, 340);   /* AIMirriorSpell  (disappear) */
        add_spell(e, 5, 5, 20, 20, 180);   /* AIBlindnessSpell */
        AITask *t = ai_add(e, 6, &AI_ATTACK_RANGED_BOW); t->speed = 0.5; t->i1 = 20; t->f1 = 15.0f; t->timer = -1; t->timer3 = -1; t->state = 1;
        ai_add(e, 8, &AI_WANDER)->speed = 0.6;
        t = watch(e, 9, "player", 3.0f); t->f2 = 1.0f;
        watch(e, 10, "*entity_living", 8.0f);
        hurt_by(e, 1, 1, "*illager");
        nat(e, 2, "player", 1)->unseen_memory = 300;
        nat(e, 3, "villager", 0)->unseen_memory = 300;
        nat(e, 3, "villager_golem", 0)->unseen_memory = 300;
    }
}

static void illager_update_ai(Entity *e) {
    IllagerData *d = ILD(e);
    if (is_vindicator(e)) { d->aggressive = living_attack_target(e) != NULL; return; }
    if (d->spell_ticks > 0) d->spell_ticks--;
}

/* EntityVindicator.setCustomNameTag: naming it "Johnny" (name tag, command, NBT) turns Johnny on for good. Name
 * changes are noticed here because the name setters live in other files. */
static void vindicator_check_name(Entity *e) {
    IllagerData *d = ILD(e);
    const char *n = e->custom_name ? e->custom_name : "";
    if (!strncmp(n, d->seen_name, sizeof d->seen_name - 1)) return;
    snprintf(d->seen_name, sizeof d->seen_name, "%s", n);
    if (!strcmp(n, "Johnny")) d->johnny = 1;
}

/* EntityIllusionIllager.onLivingUpdate, its world.isRemote part (illager_client_tick): while invisible the illusioner
 * shuffles four mirror-image offsets every 1200 ticks and whenever it is hit - sixteen clouds and the mirror sound the
 * client plays itself - and lines them all back up on itself at the end of the hurt animation. The server's copy
 * draws none of it. */
static void illusioner_ghost_update(Entity *e) {
    IllagerData *d = ILD(e);
    World *w = e->world;
    if (!e->invisible) return;
    if (--d->ghost_time < 0) d->ghost_time = 0;
    if (e->hurtTime == 1 || e->ticksExisted % 1200 == 0) {
        d->ghost_time = 3;
        for (int i = 0; i < 4; i++) {
            memcpy(d->ghost[0][i], d->ghost[1][i], sizeof d->ghost[0][i]);
            d->ghost[1][i][0] = (-6.0f + (float)jr_next_int_n(R(e), 13)) * 0.5f;
            int v = jr_next_int_n(R(e), 6) - 4;
            d->ghost[1][i][1] = (float)(v > 0 ? v : 0);
            d->ghost[1][i][2] = (-6.0f + (float)jr_next_int_n(R(e), 13)) * 0.5f;
        }
        for (int i = 0; i < 16; i++) {
            double rv0 = jr_next_double(R(e));
            double rv1 = jr_next_double(R(e));
            double rv2 = jr_next_double(R(e));
            world_spawn_particle(w, PT_CLOUD, e->posX + (rv0 - 0.5) * (double)e->width,
                                 e->posY + rv1 * (double)e->height,
                                 e->posZ + (rv2 - 0.5) * (double)e->width, 0.0, 0.0, 0.0, 0);
        }
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.illusion_illager.mirror_move", SC_HOSTILE, 1.0f, 1.0f);
    } else if (e->hurtTime == e->maxHurtTime - 1) {
        d->ghost_time = 3;
        for (int i = 0; i < 4; i++) {
            memcpy(d->ghost[0][i], d->ghost[1][i], sizeof d->ghost[0][i]);
            memset(d->ghost[1][i], 0, sizeof d->ghost[1][i]);
        }
    }
}

/* EntityIllusionIllager.getRenderLocations(partial) */
static float illusioner_render_offset(const Entity *e, int i, int axis) {
    const IllagerData *d = ILD(e);
    if (d->ghost_time <= 0) return d->ghost[1][i][axis];
    double f = pow((double)d->ghost_time / 3.0, 0.25);
    return (float)((double)d->ghost[1][i][axis] * (1.0 - f) + (double)d->ghost[0][i][axis] * f);
}

static void illager_tick(Entity *e) {
    if (is_vindicator(e)) vindicator_check_name(e);
    living_tick(e);
}

/* the client half of the illagers' updates: the illusioner's mirror images (above), then
 * EntitySpellcasterIllager.onUpdate's world.isRemote part, two SPELL_MOB particles in the spell's colour at the
 * hands while the data watcher says it casts */
static void illager_client_tick(Entity *e) {
    if (!is_evoker(e) && !is_vindicator(e)) illusioner_ghost_update(e);
    if (is_vindicator(e) || !illager_spellcasting(e)) return;
    /* audit: SpellType.particleSpeed for all six spell types (DISAPPEAR and BLINDNESS were missing) */
    static const double col[6][3] = {{0.0, 0.0, 0.0}, {0.7, 0.7, 0.8}, {0.4, 0.3, 0.35}, {0.7, 0.5, 0.2}, {0.3, 0.3, 0.8}, {0.1, 0.1, 0.2}};
    int s = ILD(e)->spell >= 0 && ILD(e)->spell < 6 ? ILD(e)->spell : 0;
    float f = e->renderYawOffset * RAD + mh_cos((float)e->ticksExisted * 0.6662f) * 0.25f;
    world_spawn_particle(e->world, PT_SPELL_MOB, e->posX + (double)mh_cos(f) * 0.6, e->posY + 1.8, e->posZ + (double)mh_sin(f) * 0.6,
                         col[s][0], col[s][1], col[s][2], 0);
    world_spawn_particle(e->world, PT_SPELL_MOB, e->posX - (double)mh_cos(f) * 0.6, e->posY + 1.8, e->posZ - (double)mh_sin(f) * 0.6,
                         col[s][0], col[s][1], col[s][2], 0);
}

static void illager_initial(Entity *e, float f) {
    living_on_initial_spawn(e, f);
    if (is_vindicator(e)) {
        /* audit: EntityVindicator.onInitialSpawn: super, iron axe, then setEnchantmentBasedOnDifficulty */
        living_set_slot(e, EQ_MAINHAND, stack_make(258, 1, 0));
        living_set_enchantment_based_on_difficulty(e, f);
    } else if (!is_evoker(e)) {
        living_set_slot(e, EQ_MAINHAND, stack_make(261, 1, 0));
    }
}
static void illager_ranged(Entity *e, Entity *target, float f) {
    projectile_shoot_arrow(e, target, f, 0);
    entity_play_sound(e, "entity.skeleton.shoot", 1.0f, 1.0f / (jr_next_float(R(e)) * 0.4f + 0.8f));
}
/* EntityVindicator / EntityIllusionIllager / EntityEvoker.isOnSameTeam: the scoreboard team, else two ILLAGER-attribute
 * entities that are both on no team; the evoker also asks about a vex's owner (a vex with no owner - summoned, or
 * reloaded - is not on its team). Commands agent: scoreboard.c teams. */
static int illager_same_team(Entity *e, Entity *other) {
    if (!other) return 0;
    if (other == e) return 1;
    if (living_is_on_same_team_default(e, other)) return 1;
    if (is_evoker(e) && entity_is_type(other, "vex")) {
        Entity *owner = VXD(other)->owner_id ? world_entity_by_id(e->world, VXD(other)->owner_id) : NULL;
        if (!owner && VXD(other)->owner_id) {
            /* the owner left the world but the vex still holds it: isOnSameTeam(that evoker) - the same scoreboard
             * team (the entry is its UUID and outlives it), else two illagers both on no team */
            char u[40];
            uuid_to_string(VXD(other)->owner_most, VXD(other)->owner_least, u);
            SbTeam *mine = sb_entity_team(e), *theirs = sb_team_of(u);
            if (mine && mine == theirs) return 1;
            return !mine && !theirs;
        }
        return owner ? illager_same_team(e, owner) : 0;
    }
    if (entity_is_living(other) && entity_vt(other)->creature_attribute && entity_vt(other)->creature_attribute(other) == CREATURE_ILLAGER)
        return !sb_entity_team(e) && !sb_entity_team(other);
    return 0;
}
static void illager_read(Entity *e, const Nbt *t) {
    IllagerData *d = ILD(e);
    if (is_vindicator(e)) {
        /* Entity.readFromNBT sets the custom name (Johnny) before readEntityFromNBT reads the Johnny tag */
        vindicator_check_name(e);
        if (nbt_has(t, "Johnny")) d->johnny = nbt_int(t, "Johnny", 0) != 0;
        return;
    }
    d->spell_ticks = (int)nbt_int(t, "SpellTicks", 0);
}
static void illager_write(Entity *e, Nbt *t) {
    if (is_vindicator(e)) { if (ILD(e)->johnny) nbt_set_int(t, TAG_BYTE, "Johnny", 1); return; }
    nbt_set_int(t, TAG_INT, "SpellTicks", ILD(e)->spell_ticks);
}
static int illager_get_int(const Entity *e, const char *k, int *o) {
    IllagerData *d = ILD(e);
    if (!strcmp(k, "evoker.spell")) { *o = d->spell_ticks > 0 ? d->spell : 0; return 1; }
    if (!strcmp(k, "vindicator.johnny") && is_vindicator(e)) { *o = d->johnny; return 1; }
    if (!strcmp(k, "illager.aggressive")) { *o = is_vindicator(e) ? d->aggressive : e->lv->swinging_arms; return 1; }
    if (!strcmp(k, "illusioner.ghost_time")) { *o = d->ghost_time; return 1; }
    return 0;
}
/* RenderIllusionIllager.getRenderLocations: "illusioner.offset<0..3>_x/_y/_z" */
static int illager_get_float(const Entity *e, const char *k, float *o) {
    /* renderLocations[0] / [1] themselves ("illusioner.old<i>_<axis>" / "new"), for getRenderLocations(partial) */
    if (!strncmp(k, "illusioner.old", 14) || !strncmp(k, "illusioner.new", 14)) {
        int which = k[11] == 'o' ? 0 : 1, i = k[14] - '0';
        if (i < 0 || i > 3 || k[15] != '_' || k[17]) return 0;
        int axis = k[16] == 'x' ? 0 : k[16] == 'y' ? 1 : k[16] == 'z' ? 2 : -1;
        if (axis < 0) return 0;
        *o = ILD(e)->ghost[which][i][axis];
        return 1;
    }
    if (strncmp(k, "illusioner.offset", 17)) return 0;
    int i = k[17] - '0';
    if (i < 0 || i > 3 || k[18] != '_' || k[20]) return 0;
    int axis = k[19] == 'x' ? 0 : k[19] == 'y' ? 1 : k[19] == 'z' ? 2 : -1;
    if (axis < 0) return 0;
    *o = illusioner_render_offset(e, i, axis);
    return 1;
}
static const char *illager_ambient(Entity *e) { return is_evoker(e) ? "entity.evocation_illager.ambient" : is_vindicator(e) ? "entity.vindication_illager.ambient" : "entity.illusion_illager.ambient"; }
static const char *illager_hurt(Entity *e, const DamageSource *s) { (void)s; return is_evoker(e) ? "entity.evocation_illager.hurt" : is_vindicator(e) ? "entity.vindication_illager.hurt" : "entity.illusion_illager.hurt"; }
static const char *illager_death(Entity *e) { return is_evoker(e) ? "entity.evocation_illager.death" : is_vindicator(e) ? "entity.vindication_illager.death" : "entity.illusion_illager.death"; }
static const char *illager_loot(Entity *e) {
    return is_evoker(e) ? "minecraft:entities/evocation_illager" : is_vindicator(e) ? "minecraft:entities/vindication_illager" : "minecraft:empty";
}

static int illager_set_int(Entity *e, const char *k, int v) {
    IllagerData *d = ILD(e);
    if (!strcmp(k, "illager.aggressive")) { d->aggressive = v != 0; e->lv->swinging_arms = v != 0; return 1; }
    if (!strcmp(k, "evoker.spell")) { d->spell = v; d->spell_ticks = v > 0 ? 1 : 0; return 1; }
    return 0;
}
const EntityVT ILLAGER_VT = {
    .construct = illager_construct, .tick = illager_tick, .update_ai_tasks = illager_update_ai, .on_initial_spawn = illager_initial,
    .client_tick = illager_client_tick,
    .ranged_attack = illager_ranged, .is_on_same_team = illager_same_team, .read_nbt = illager_read, .write_nbt = illager_write,
    .get_int = illager_get_int, .get_float = illager_get_float, .set_int = illager_set_int, .creature_attribute = illager_attr,
    .ambient_sound = illager_ambient, .hurt_sound = illager_hurt,
    .death_sound = illager_death, .loot_table = illager_loot,
};

/* ---- evoker fangs (EntityEvokerFangs) */
/* life_ticks: the server's lifeTicks (22, counts down once the warmup is over); client_life: the client copy that
 * counts down from the entity-state-4 event and drives the bite animation (getAnimationProgress) and crit burst */
typedef struct { int warmup, client_attack_started, life_ticks, client_life, sent_spike_event; int owner_id; int64_t owner_most, owner_least; int has_owner; } FangsData;
#define FGD(e) DATA(e, FangsData)

Entity *evoker_fangs_create(World *w, double x, double y, double z, float yaw, int warmup, Entity *owner) {
    Entity *f = entity_create_by_name(w, "evocation_fangs");
    if (!f) return NULL;
    FangsData *d = FGD(f);
    d->warmup = warmup;
    if (owner) { d->owner_id = owner->id; d->owner_most = owner->uuid_most; d->owner_least = owner->uuid_least; d->has_owner = 1; }
    f->rotationYaw = yaw * 57.295776f;
    entity_set_position(f, x, y, z);
    return f;
}
static void fangs_construct(Entity *e) { FGD(e)->life_ticks = FGD(e)->client_life = 22; }
/* EntityEvokerFangs.getCaster: the caster, or the entity with the saved OwnerUUID once it is loaded */
static Entity *fangs_caster(Entity *f) {
    FangsData *d = FGD(f);
    Entity *o = d->owner_id ? world_entity_by_id(f->world, d->owner_id) : NULL;
    if (!o && d->has_owner) {
        o = world_entity_by_uuid(f->world, d->owner_most, d->owner_least);
        if (o && !entity_is_living(o)) o = NULL;
        d->owner_id = o ? o->id : 0;
    }
    return o;
}
static void fangs_damage(Entity *f, Entity *target) {
    Entity *owner = fangs_caster(f);
    if (!entity_is_alive(target) || target->invulnerable || target == owner) return;
    if (!owner) { DamageSource s = ds_generic(DMG_MAGIC); entity_attack_from(target, &s, 6.0f); return; }
    const EntityVT *ovt = entity_vt(owner);
    if (ovt->is_on_same_team && ovt->is_on_same_team(owner, target)) return;
    DamageSource s = ds_indirect_magic(f, owner);
    entity_attack_from(target, &s, 6.0f);
}
static int fangs_living_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o); }
/* EntityEvokerFangs.onUpdate. audit: server lifeTicks 22 -> dead after 23 ticks past the warmup. The server sends
 * entity state 4 once; the handler (attack sound unless silent, clientSideAttackStarted) and the client lifeTicks
 * countdown (crit burst at 14, animation) are the client copy's (net_client.c, entity_net.c -> fangs_set_int). */
/* EntityEvokerFangs.handleStatusUpdate(4): the attack animation starts, attack sound unless silent */
static void fangs_status_4(Entity *e) {
    FGD(e)->client_attack_started = 1;
    if (!e->silent)
        world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.evocation_fangs.attack", SC_HOSTILE, 1.0f,
                         jr_next_float(&e->rand) * 0.2f + 0.85f);
}
static void fangs_client_tick(Entity *e);
static void fangs_tick(Entity *e) {
    entity_base_update(e);
    FangsData *d = FGD(e);
    if (--d->warmup < 0) {
        if (d->warmup == -8) {
            Entity *local[64], **list;
            int n;
            list = living_query_all(e->world, e, aabb_grow(e->bb, 0.2, 0.0, 0.2), fangs_living_filter, NULL, local, 64, &n);
            for (int i = 0; i < n; i++) fangs_damage(e, list[i]);
            if (list != local) free(list);
        }
        if (!d->sent_spike_event) {
            world_set_entity_state(e, 4);   /* -> each client's handleStatusUpdate(4), fangs_status_4 */
            d->sent_spike_event = 1;
        }
        if (--d->life_ticks < 0) entity_set_dead(e);
    }
}
/* the world.isRemote branch of EntityEvokerFangs.onUpdate: lifeTicks countdown once the attack started, crit burst at 14 */
static void fangs_client_tick(Entity *e) {
    FangsData *d = FGD(e);
    if (d->client_attack_started && --d->client_life == 14) {
        for (int i = 0; i < 12; i++) {
            double x = e->posX + (jr_next_double(&e->rand) * 2.0 - 1.0) * (double)e->width * 0.5;
            double y = e->posY + 0.05 + jr_next_double(&e->rand) * 1.0;
            double z = e->posZ + (jr_next_double(&e->rand) * 2.0 - 1.0) * (double)e->width * 0.5;
            double vx = (jr_next_double(&e->rand) * 2.0 - 1.0) * 0.3;
            double vy = 0.3 + jr_next_double(&e->rand) * 0.3;
            double vz = (jr_next_double(&e->rand) * 2.0 - 1.0) * 0.3;
            world_spawn_particle(e->world, PT_CRIT, x, y + 1.0, z, vx, vy, vz, 0);
        }
    }
}
static void fangs_read(Entity *e, const Nbt *t) {
    FangsData *d = FGD(e);
    d->warmup = (int)nbt_int(t, "Warmup", 0);
    d->has_owner = nbt_get_uuid(t, "OwnerUUID", &d->owner_most, &d->owner_least);
    d->owner_id = 0;   /* resolved by UUID on first use (getCaster) */
}
static void fangs_write(Entity *e, Nbt *t) {
    FangsData *d = FGD(e);
    nbt_set_int(t, TAG_INT, "Warmup", d->warmup);
    if (d->has_owner) nbt_set_uuid(t, "OwnerUUID", d->owner_most, d->owner_least);
}
static int fangs_get_int(const Entity *e, const char *k, int *o) {
    FangsData *d = FGD(e);
    if (!strcmp(k, "fangs.lifetime")) { *o = d->client_life; return 1; }   /* client lifeTicks (22 -> 0) */
    if (!strcmp(k, "fangs.client_side_attack_started")) { *o = d->client_attack_started; return 1; }
    return 0;
}
/* client side (entity_net.c): status 4 and the per-tick client countdown of a fangs entity driven by the server */
static int fangs_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "fangs.client_side_attack_started")) { if (v) fangs_status_4(e); else FGD(e)->client_attack_started = 0; return 1; }
    if (!strcmp(k, "fangs.client_tick")) { fangs_client_tick(e); return 1; }
    return 0;
}
const EntityVT FANGS_VT = { .construct = fangs_construct, .tick = fangs_tick, .read_nbt = fangs_read, .write_nbt = fangs_write, .get_int = fangs_get_int,
                            .set_int = fangs_set_int };

/* ================================================================== wither (EntityWither) */
typedef struct {
    int invul;
    int target_ids[3];
    int next_head_update[2], idle_head_updates[2];
    float head_yaw[2], head_pitch[2], prev_head_yaw[2], prev_head_pitch[2];
    int block_break_counter;
} WitherData;
#define WTD(e) DATA(e, WitherData)

void wither_ignite(Entity *e) {
    if (!entity_is_type(e, "wither")) return;
    WTD(e)->invul = 220;
    e->health = entity_max_health(e) / 3.0f;
}

static int wither_do_nothing_exec(Entity *e, AITask *t) { (void)t; return WTD(e)->invul > 0; }
static const AITaskClass AI_WITHER_DO_NOTHING = {"WitherDoNothing", 7, wither_do_nothing_exec, NULL, NULL, NULL, NULL, NULL};

/* EntityWither.NOT_UNDEAD: EntityLivingBase, not UNDEAD, attackable() (armour stands are not) */
static int wither_not_undead(Entity *self, Entity *o) {
    (void)self;
    const EntityVT *vt = entity_vt(o);
    return (!vt->creature_attribute || vt->creature_attribute(o) != CREATURE_UNDEAD) && entity_is_living(o) && (o->lv && (o->lv->is_mob || o->kind == ENT_PLAYER));
}
/* audit: the target task searches EntityLiving.class, so players are never picked by it (only by the hurt-by task and
 * the side heads) */
static int wither_nat_pred(Entity *self, Entity *o) { return o->kind != ENT_PLAYER && o->lv && o->lv->is_mob && wither_not_undead(self, o); }

static void wither_construct(Entity *e) {
    e->isImmuneToFire = 1;
    e->lv->experience_value = 50;
    living_set_base(e, ATTR_MAX_HEALTH, 300.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.6f);
    living_set_base(e, ATTR_FOLLOW_RANGE, 40.0);
    living_set_base(e, ATTR_ARMOR, 4.0);
    e->health = 300.0f;
    e->lv->nav.can_swim = 1;
    ai_add(e, 0, &AI_WITHER_DO_NOTHING);
    ai_add(e, 1, &AI_SWIMMING);   /* audit: was missing */
    AITask *t = ai_add(e, 2, &AI_ATTACK_RANGED); t->speed = 1.0; t->i1 = 40; t->i2 = 40; t->f1 = 20.0f;
    t = ai_add(e, 5, &AI_WANDER); t->speed = 1.0; t->b1 = 1;
    watch(e, 6, "player", 8.0f);
    ai_add(e, 7, &AI_LOOK_IDLE);
    hurt_by(e, 1, 0, NULL);
    t = nat(e, 2, "*living", 0); t->i1 = -1; t->pred = wither_nat_pred;
}

static double wither_head_x(Entity *e, int head) {
    if (head <= 0) return e->posX;
    float f = (e->renderYawOffset + (float)(180 * (head - 1))) * RAD;
    return e->posX + (double)mh_cos(f) * 1.3;
}
static double wither_head_y(Entity *e, int head) { return head <= 0 ? e->posY + 3.0 : e->posY + 2.2; }
static double wither_head_z(Entity *e, int head) {
    if (head <= 0) return e->posZ;
    float f = (e->renderYawOffset + (float)(180 * (head - 1))) * RAD;
    return e->posZ + (double)mh_sin(f) * 1.3;
}

static void wither_launch_skull(Entity *e, int head, double x, double y, double z, int invulnerable) {
    world_play_event(e->world, NULL, 1024, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
    double hx = wither_head_x(e, head), hy = wither_head_y(e, head), hz = wither_head_z(e, head);
    Entity *s = fireball_create(e->world, "wither_skull", e, x - hx, y - hy, z - hz);
    if (!s) return;
    if (invulnerable) { void wither_skull_set_invulnerable(Entity *s, int v); wither_skull_set_invulnerable(s, 1); }
    /* audit: posX/posY/posZ are assigned directly (the box stays at the wither until the skull's first move) */
    s->posX = hx; s->posY = hy; s->posZ = hz;
    world_add_entity(e->world, s);
}
static void wither_launch_at(Entity *e, int head, Entity *t) {
    wither_launch_skull(e, head, t->posX, t->posY + (double)entity_get_eye_height(t) * 0.5, t->posZ,
                        head == 0 && jr_next_float(R(e)) < 0.001f);
}
static void wither_ranged(Entity *e, Entity *target, float f) { (void)f; wither_launch_at(e, 0, target); }

/* EntityWither.rotlerp: clamped step, no wrap to [0, 360) */
static float wither_rotlerp(float cur, float target, float max) {
    float f = wrapf(target - cur);
    if (f > max) f = max;
    if (f < -max) f = -max;
    return cur + f;
}

/* EntityWither.onLivingUpdate after super, both sides: the side heads turn toward their watched targets (the
 * metadata's head target ids on a client) or back to the body (the smoke around the heads: wither_particles) */
static void wither_update_heads(Entity *e) {
    WitherData *d = WTD(e);
    for (int i = 0; i < 2; i++) { d->prev_head_yaw[i] = d->head_yaw[i]; d->prev_head_pitch[i] = d->head_pitch[i]; }
    for (int j = 0; j < 2; j++) {
        Entity *h = d->target_ids[j + 1] ? world_entity_by_id(e->world, d->target_ids[j + 1]) : NULL;
        if (h) {
            double hx = wither_head_x(e, j + 1), hy = wither_head_y(e, j + 1), hz = wither_head_z(e, j + 1);
            double dx = h->posX - hx, dy = h->posY + (double)entity_get_eye_height(h) - hy, dz = h->posZ - hz;
            double dh = (double)mhf_sqrt(dx * dx + dz * dz);
            float fy = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
            float fp = (float)(-(mh_atan2(dy, dh) * 57.2957763671875));
            d->head_pitch[j] = wither_rotlerp(d->head_pitch[j], fp, 40.0f);
            d->head_yaw[j] = wither_rotlerp(d->head_yaw[j], fy, 10.0f);
        } else {
            d->head_yaw[j] = wither_rotlerp(d->head_yaw[j], e->renderYawOffset, 10.0f);
        }
    }
}

static void wither_particles(Entity *e);
static void wither_living_update(Entity *e) {
    WitherData *d = WTD(e);
    e->isInWeb = 0;   /* audit: EntityWither.setInWeb() does nothing */
    e->lv->idle_time = 0;   /* audit: EntityWither.despawnEntity() only resets idleTime (wander never idles out) */
    e->motionY *= (double)0.6f;
    Entity *tg = d->target_ids[0] ? world_entity_by_id(e->world, d->target_ids[0]) : NULL;
    if (tg) {
        if (e->posY < tg->posY || (e->health > entity_max_health(e) / 2.0f && e->posY < tg->posY + 5.0)) {
            if (e->motionY < 0.0) e->motionY = 0.0;
            e->motionY += (0.5 - e->motionY) * (double)0.6f;
        }
        double dx = tg->posX - e->posX, dz = tg->posZ - e->posZ, dd = dx * dx + dz * dz;
        if (dd > 9.0) {
            double dist = (double)mhf_sqrt(dd);   /* audit: MathHelper.sqrt (float) */
            e->motionX += (dx / dist * 0.5 - e->motionX) * (double)0.6f;
            e->motionZ += (dz / dist * 0.5 - e->motionZ) * (double)0.6f;
        }
    }
    if (e->motionX * e->motionX + e->motionZ * e->motionZ > (double)0.05f)
        e->rotationYaw = (float)mh_atan2(e->motionZ, e->motionX) * 57.295776f - 90.0f;
    living_on_living_update(e);
    wither_update_heads(e);
    wither_particles(e);
}

/* EntityWither.onLivingUpdate's tail, on both sides (the server's show nothing but move its Randoms as vanilla's do;
 * the client's copy draws them, wither_client_tick): smoke at each head, gaussian * (double)0.3f; an armoured wither
 * adds SPELL_MOB puffs (world.rand.nextInt(4) == 0), and an invulnerable (charging) one three more */
static void wither_particles(Entity *e) {
    WitherData *d = WTD(e);
    int armored = e->health <= entity_max_health(e) / 2.0f;
    for (int k = 0; k < 3; k++) {
        double hx = wither_head_x(e, k), hy = wither_head_y(e, k), hz = wither_head_z(e, k);
        double rv0 = jr_next_gaussian(R(e));
        double rv1 = jr_next_gaussian(R(e));
        double rv2 = jr_next_gaussian(R(e));
        world_spawn_particle(e->world, PT_SMOKE_NORMAL, hx + rv0 * (double)0.3f, hy + rv1 * (double)0.3f,
                             hz + rv2 * (double)0.3f, 0, 0, 0, 0);
        if (!armored || jr_next_int_n(&e->world->rand, 4) != 0) continue;
        rv0 = jr_next_gaussian(R(e));
        rv1 = jr_next_gaussian(R(e));
        rv2 = jr_next_gaussian(R(e));
        world_spawn_particle(e->world, PT_SPELL_MOB, hx + rv0 * (double)0.3f, hy + rv1 * (double)0.3f,
                             hz + rv2 * (double)0.3f, (double)0.7f, (double)0.7f, 0.5, 0);
    }
    if (d->invul > 0) {
        for (int k = 0; k < 3; k++) {
            double px = e->posX + jr_next_gaussian(R(e));
            double py = e->posY + (double)(jr_next_float(R(e)) * 3.3f);
            double pz = e->posZ + jr_next_gaussian(R(e));
            world_spawn_particle(e->world, PT_SPELL_MOB, px, py, pz, (double)0.7f, (double)0.7f, (double)0.9f, 0);
        }
    }
}

/* the client half of EntityWither.onLivingUpdate: the heads' turn, then the particles */
static void wither_client_tick(Entity *e) {
    wither_update_heads(e);
    wither_particles(e);
}

/* getEntitiesWithinAABB(EntityLivingBase, grow(20, 8, 20), NOT_UNDEAD && NOT_SPECTATING). audit: the list is not
 * pre-filtered by life / sight / creative (the pick loop does that) and is no longer capped at 64 entries. */
static int wither_target_filter(Entity *o, void *ctx) {
    return wither_not_undead((Entity *)ctx, o) && not_spectating(o);
}

static void wither_update_ai(Entity *e) {
    WitherData *d = WTD(e);
    World *w = e->world;
    if (d->invul > 0) {
        int j = d->invul - 1;
        if (j <= 0) {
            world_new_explosion(w, e, e->posX, e->posY + (double)entity_get_eye_height(e), e->posZ, 7.0f, 0, gamerule_bool(w, "mobGriefing", 1));
            world_play_event(w, NULL, 1023, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
        }
        d->invul = j;
        if (e->ticksExisted % 10 == 0) living_heal(e, 10.0f);
        return;
    }
    for (int i = 1; i < 3; i++) {
        if (e->ticksExisted < d->next_head_update[i - 1]) continue;
        d->next_head_update[i - 1] = e->ticksExisted + 10 + jr_next_int_n(R(e), 10);
        int diff = w->info.difficulty;
        if (diff == 2 || diff == 3) {
            int k3 = i - 1;
            int l3 = d->idle_head_updates[k3];
            d->idle_head_updates[k3] = l3 + 1;
            if (l3 > 15) {
                double x = mh_next_double(R(e), e->posX - 10.0, e->posX + 10.0);
                double y = mh_next_double(R(e), e->posY - 5.0, e->posY + 5.0);
                double z = mh_next_double(R(e), e->posZ - 10.0, e->posZ + 10.0);
                wither_launch_skull(e, i + 1, x, y, z, 1);
                d->idle_head_updates[k3] = 0;
            }
        }
        int tid = d->target_ids[i];
        if (tid > 0) {
            Entity *t = world_entity_by_id(w, tid);
            if (t && entity_is_alive(t) && entity_dist_sq(e, t) <= 900.0 && entity_can_see(e, t) &&
                !(t->kind == ENT_PLAYER && t->player && t->player->disable_damage)) {
                wither_launch_at(e, i + 1, t);
                d->next_head_update[i - 1] = e->ticksExisted + 40 + jr_next_int_n(R(e), 20);
                d->idle_head_updates[i - 1] = 0;
            } else {
                d->target_ids[i] = 0;
            }
        } else {
            int cap = world_entity_count(w) + 1;
            Entity **list = malloc(sizeof(Entity *) * (size_t)cap);
            int n = list ? world_entities_in_aabb(w, e, aabb_grow(e->bb, 20.0, 8.0, 20.0), wither_target_filter, e, list, cap) : 0;
            for (int t = 0; t < 10 && n > 0; t++) {
                int k = jr_next_int_n(R(e), n);
                Entity *c = list[k];
                if (c != e && entity_is_alive(c) && entity_can_see(e, c)) {
                    /* a creative / invulnerable player is picked but never watched: the head gives up this update */
                    if (!(c->kind == ENT_PLAYER && c->player && c->player->disable_damage)) d->target_ids[i] = c->id;
                    break;
                }
                memmove(&list[k], &list[k + 1], sizeof(Entity *) * (size_t)(n - k - 1));   /* object.remove(candidate) */
                n--;
            }
            free(list);
        }
    }
    Entity *at = living_attack_target(e);
    d->target_ids[0] = at ? at->id : 0;
    if (d->block_break_counter > 0) {
        d->block_break_counter--;
        if (d->block_break_counter == 0 && gamerule_bool(w, "mobGriefing", 1)) {
            int i1 = floor_i(e->posY), l1 = floor_i(e->posX), i2 = floor_i(e->posZ);
            int flag = 0;
            for (int k2 = -1; k2 <= 1; k2++)
                for (int l2 = -1; l2 <= 1; l2++)
                    for (int j = 0; j <= 3; j++) {
                        int x = l1 + k2, y = i1 + j, z = i2 + l2;
                        BState s = world_get_state(w, x, y, z);
                        int id = BS_ID(s);
                        if (id == 0 || id == ID_BEDROCK || id == ID_END_PORTAL || id == ID_END_PORTAL_FRAME || id == 137 || id == 210 ||
                            id == 211 || id == ID_BARRIER || id == ID_STRUCTURE_BLOCK || id == ID_END_GATEWAY || id == 166 ||
                            id == 217 || id == 36) continue;   /* EntityWither.canDestroyBlock: + structure_void, piston_extension */
                        if (!mods_event_living_destroy_block(e, x, y, z, s)) continue;   /* Forge: LivingDestroyBlockEvent */
                        flag = world_destroy_block(w, x, y, z, 1) || flag;
                    }
            if (flag) world_play_event(w, NULL, 1022, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
        }
    }
    if (e->ticksExisted % 20 == 0) living_heal(e, 1.0f);
}

static int wither_attack_from(Entity *e, const DamageSource *s, float amount) {
    WitherData *d = WTD(e);
    /* audit: isEntityInvulnerable (void damage passes); any EntityWither true source is ignored, not only itself */
    if (entity_invulnerable_to(e, s)) return 0;
    if (s->type == DMG_DROWN || (s->source && entity_is_type(s->source, "wither"))) return 0;
    if (d->invul > 0 && s->type != DMG_OUT_OF_WORLD) return 0;
    if (e->health <= entity_max_health(e) / 2.0f && s->immediate && (s->immediate->kind == ENT_ARROW || entity_is_type(s->immediate, "arrow") || entity_is_type(s->immediate, "spectral_arrow"))) return 0;
    Entity *src = s->source;
    if (src && src->kind != ENT_PLAYER && entity_is_living(src) && entity_vt(src)->creature_attribute &&
        entity_vt(src)->creature_attribute(src) == CREATURE_UNDEAD) return 0;
    if (d->block_break_counter <= 0) d->block_break_counter = 20;
    for (int i = 0; i < 2; i++) d->idle_head_updates[i] += 3;
    return living_attack_from(e, s, amount);
}
static void wither_drop_few(Entity *e, int recently_hit, int looting) {
    (void)recently_hit; (void)looting;
    Entity *it = entity_spawn_item(e->world, e->posX, e->posY, e->posZ, stack_make(399, 1, 0));
    if (it) it->age = -6000;   /* audit: EntityItem.setNoDespawn sets age -6000 (12000 ticks of life) */
}
static int wither_can_despawn(Entity *e) { (void)e; return 0; }
static int wither_potion_ok(Entity *e, int p) { (void)e; (void)p; return 0; }
static void wither_read(Entity *e, const Nbt *t) { WTD(e)->invul = (int)nbt_int(t, "Invul", 0); }
static void wither_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "Invul", WTD(e)->invul); }
static int wither_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "wither.invulnerable")) { *o = WTD(e)->invul; return 1; } return 0; }
static int wither_get_float(const Entity *e, const char *k, float *o) {
    WitherData *d = WTD(e);
    if (!strcmp(k, "wither.head_yaw1")) { *o = d->head_yaw[0]; return 1; }
    if (!strcmp(k, "wither.head_pitch1")) { *o = d->head_pitch[0]; return 1; }
    if (!strcmp(k, "wither.head_yaw2")) { *o = d->head_yaw[1]; return 1; }
    if (!strcmp(k, "wither.head_pitch2")) { *o = d->head_pitch[1]; return 1; }
    return 0;
}
static const char *wither_ambient(Entity *e) { (void)e; return "entity.wither.ambient"; }
static const char *wither_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.wither.hurt"; }
static const char *wither_death(Entity *e) { (void)e; return "entity.wither.death"; }
static float wither_eye(const Entity *e) { (void)e; return 3.5f * 0.85f; }

static int wither_set_int(Entity *e, const char *k, int v) {
    WitherData *d = WTD(e);
    if (!strcmp(k, "wither.invulnerable")) { d->invul = v; return 1; }
    if (!strncmp(k, "wither.target", 13) && k[13] >= '0' && k[13] <= '2' && !k[14]) { d->target_ids[k[13] - '0'] = v; return 1; }
    return 0;
}
const EntityVT WITHER_VT = {
    .construct = wither_construct, .living_update = wither_living_update, .client_tick = wither_client_tick,
    .update_ai_tasks = wither_update_ai,
    .ranged_attack = wither_ranged, .attack_from = wither_attack_from, .drop_few_items = wither_drop_few,
    .can_despawn = wither_can_despawn, .is_potion_applicable = wither_potion_ok, .read_nbt = wither_read, .write_nbt = wither_write,
    .get_int = wither_get_int, .get_float = wither_get_float, .set_int = wither_set_int, .ambient_sound = wither_ambient, .hurt_sound = wither_hurt,
    .death_sound = wither_death, .creature_attribute = undead_attr, .eye_height = wither_eye, .fall = no_fall,
};

/* ================================================================== ender dragon
 * The real EntityDragon (phase manager, body parts, path nodes, crystal healing, death) lives in dragon_fight.c;
 * this is only the EntityList/vtable wiring and the NBT + renderer accessors. */
static void dragon_construct(Entity *e) { dragon_fight_construct(e); }
static void dragon_living_update(Entity *e) { dragon_fight_living_update(e); }
static void dragon_death_update(Entity *e) { dragon_fight_death_update(e); }
/* [player agent] EntityDragon.attackEntityFrom: ray-trace and explosion hits land on the MultiPartEntityPart entities
 * (dragon_fight.c, attackEntityFromPart); what reaches the dragon itself (splash / lingering / arrow potions, evoker
 * fangs, sweeps, the void, a hit on its own id) does nothing, except thorns, which goes to the body part. /kill is
 * onKillCommand: setDead + DragonFightManager.processDragonDeath, no death animation. */
static int dragon_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (s->type == DMG_OUT_OF_WORLD) {
        if (amount == FLT_MAX) {   /* CommandKill (commands.c kill_entity) */
            entity_set_dead(e);
            if (e->world->dimension == 1) dragon_fight_process_dragon_death(e);
        }
        return 0;
    }
    if (s->flags & DS_THORNS) dragon_fight_attack_from(e, s, amount, DPART_BODY);
    return 0;
}
static void dragon_free(Entity *e) { dragon_fight_free_parts(e); }
static void dragon_on_death(Entity *e, const DamageSource *s) { living_on_death(e, s); }
static int dragon_can_despawn(Entity *e) { (void)e; return 0; }
static int dragon_potion_ok(Entity *e, int p) { (void)e; (void)p; return 0; }
static void dragon_read(Entity *e, const Nbt *t) {
    if (nbt_has(t, "DragonPhase")) dragon_fight_set_phase(e, (int)nbt_int(t, "DragonPhase", 0));
}
static void dragon_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "DragonPhase", DRD(e)->phase); }
static int dragon_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "dragon.phase")) { *o = DRD(e)->phase; return 1; }
    if (!strcmp(k, "dragon.death_ticks")) { *o = DRD(e)->death_ticks; return 1; }
    if (!strcmp(k, "dragon.healing_crystal_id")) { *o = DRD(e)->healing_crystal_id; return 1; }
    return 0;
}
static int dragon_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "dragon.animtime")) { *o = DRD(e)->anim_time; return 1; }
    if (!strcmp(k, "dragon.prev_animtime")) { *o = DRD(e)->prev_anim_time; return 1; }
    return 0;
}
static const char *dragon_ambient(Entity *e) { (void)e; return "entity.enderdragon.ambient"; }
static const char *dragon_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.enderdragon.hurt"; }
static float dragon_volume(Entity *e) { (void)e; return 5.0f; }
/* audit: EntityDragon keeps EntityLivingBase.getDeathSound (generic death), heard when it dies while sitting */
static const char *dragon_death_sound(Entity *e) { (void)e; return "entity.generic.death"; }
static void dragon_travel(Entity *e, float s, float v, float f) { (void)e; (void)s; (void)v; (void)f; }
static int dragon_can_be_pushed(const Entity *e) { (void)e; return 0; }
static int dragon_can_be_collided(const Entity *e) { (void)e; return 0; }

static int dragon_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "dragon.phase")) {
        /* client data watcher -> PhaseManager.setPhase: a new phase's initPhase zeroes its counter (PhaseDying.time,
         * PhaseSittingFlaming.flameTicks), which the client's doClientRenderEffects counts with */
        if (DRD(e)->phase != v) DRD(e)->t1 = 0;
        DRD(e)->phase = v;
        return 1;
    }
    return 0;
}
const EntityVT DRAGON_VT = {
    .construct = dragon_construct, .free_data = dragon_free, .parts = dragon_fight_parts,
    .living_update = dragon_living_update, .client_tick = dragon_fight_client_living_update,
    .on_death_update = dragon_death_update,
    .attack_from = dragon_attack_from, .on_death = dragon_on_death, .can_despawn = dragon_can_despawn,
    .is_potion_applicable = dragon_potion_ok, .read_nbt = dragon_read, .write_nbt = dragon_write, .get_int = dragon_get_int,
    .get_float = dragon_get_float, .set_int = dragon_set_int, .ambient_sound = dragon_ambient, .hurt_sound = dragon_hurt, .sound_volume = dragon_volume,
    .death_sound = dragon_death_sound, .travel = dragon_travel, .can_be_pushed = dragon_can_be_pushed,
    .can_be_collided_with = dragon_can_be_collided, .fall = no_fall,
};

/* ================================================================== boss bars */
BossBarInfo entity_boss_bar(World *w, Entity *viewer) {
    BossBarInfo b = {0};
    if (!w || !viewer) return b;
    double best = 0;
    Entity *boss = NULL;
    int all_flags = 0;
    /* audit: a wither's BossInfoServer is shown to the players tracking it (EntityTracker range 80, a square in x / z);
     * the dragon's belongs to the End's DragonFightManager: players within 192 blocks of (0, 128, 0) in the End, and
     * no bar for a dragon anywhere else. Only one bar fits the BossBarInfo API: the nearest boss wins. */
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->type || e->isDead) continue;
        int wither = entity_is_type(e, "wither");
        if (!wither && !entity_is_type(e, "ender_dragon")) continue;
        if (wither) {
            if (fabs(viewer->posX - e->posX) > 80.0 || fabs(viewer->posZ - e->posZ) > 80.0) continue;
        } else {
            double dy = viewer->posY - 128.0;
            if (w->dimension != 1 || viewer->posX * viewer->posX + dy * dy + viewer->posZ * viewer->posZ > 192.0 * 192.0) continue;
        }
        /* EntityWither: setDarkenSky(true); DragonFightManager: setPlayEndBossMusic(true).setCreateFog(true) */
        all_flags |= wither ? 1 : 2 | 4;
        double d = entity_dist_sq(e, viewer);
        if (!boss || d < best) { boss = e; best = d; }
    }
    if (!boss) return b;
    int wither = entity_is_type(boss, "wither");
    b.flags = wither ? 1 : 2 | 4;
    b.all_flags = all_flags;
    /* the wither's bar follows its display name; DragonFightManager names the bar "Ender Dragon" and renames it to the
     * dragon's custom name in dragonUpdate */
    b.name = boss->custom_name && boss->custom_name[0] ? boss->custom_name : (wither ? "Wither" : "Ender Dragon");
    b.percent = boss->health / entity_max_health(boss);
    if (b.percent < 0.0f) b.percent = 0.0f;
    b.color = wither ? 5 : 0;     /* BossInfo.Color: PINK 0, BLUE 1, RED 2, GREEN 3, YELLOW 4, PURPLE 5, WHITE 6 */
    b.overlay = 0;                /* PROGRESS */
    b.visible = 1;
    return b;
}

/* ================================================================== registration */
void mobs_hostile2_register(void (*reg)(const EntityType *t)) {
    /* audit: guardians are EntityMob, not EntityWaterMob: no ETF_WATER (they drop 10 XP, are pushed by water and can
     * be picked up by boats) */
    const EntityType types[] = {
        {68, "minecraft:guardian", "Guardian", 0.85f, 0.85f, 5931634, 15826224, CAT_MONSTER, ENT_OTHER, &GUARDIAN_VT, sizeof(GuardianData), "minecraft:entities/guardian", MONSTER},
        {4, "minecraft:elder_guardian", "ElderGuardian", 1.9975f, 1.9975f, 13552826, 7632531, CAT_MONSTER, ENT_OTHER, &GUARDIAN_VT, sizeof(GuardianData), "minecraft:entities/elder_guardian", MONSTER},
        {69, "minecraft:shulker", "Shulker", 1.0f, 1.0f, 9725844, 5060690, CAT_MONSTER, ENT_OTHER, &SHULKER_VT, sizeof(ShulkerData), "minecraft:entities/shulker", MONSTER | ETF_GOLEM | ETF_IMMUNE_FIRE},
        {35, "minecraft:vex", "Vex", 0.4f, 0.8f, 8032420, 15265265, CAT_MONSTER, ENT_OTHER, &VEX_VT, sizeof(VexData), "minecraft:entities/vex", MONSTER | ETF_IMMUNE_FIRE},
        {34, "minecraft:evocation_illager", "EvocationIllager", 0.6f, 1.95f, 9804699, 1973274, CAT_MONSTER, ENT_OTHER, &ILLAGER_VT, sizeof(IllagerData), "minecraft:entities/evocation_illager", MONSTER},
        {36, "minecraft:vindication_illager", "VindicationIllager", 0.6f, 1.95f, 9804699, 2580065, CAT_MONSTER, ENT_OTHER, &ILLAGER_VT, sizeof(IllagerData), "minecraft:entities/vindication_illager", MONSTER},
        /* EntityList registers no spawn egg for the illusioner (audit: it had colours, so an egg, a creative tab entry
         * and a kill statistic) */
        {37, "minecraft:illusion_illager", "IllusionIllager", 0.6f, 1.95f, 0, 0, CAT_MONSTER, ENT_OTHER, &ILLAGER_VT, sizeof(IllagerData), NULL, MONSTER},
        {33, "minecraft:evocation_fangs", "EvocationFangs", 0.5f, 0.8f, 0, 0, CAT_MISC, ENT_MISC, &FANGS_VT, sizeof(FangsData), NULL, 0},
        {64, "minecraft:wither", "WitherBoss", 0.9f, 3.5f, 0, 0, CAT_MONSTER, ENT_OTHER, &WITHER_VT, sizeof(WitherData), NULL, MONSTER | ETF_BOSS | ETF_IMMUNE_FIRE},
        {63, "minecraft:ender_dragon", "EnderDragon", 16.0f, 8.0f, 0, 0, CAT_MONSTER, ENT_OTHER, &DRAGON_VT, sizeof(DragonData), NULL, MONSTER | ETF_BOSS | ETF_IMMUNE_FIRE | ETF_FLYING},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
}
