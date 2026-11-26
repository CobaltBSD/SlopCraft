/* entity_ai.c - net.minecraft.entity.ai.EntityAI* tasks, EntityAITarget.isSuitableTarget and
 * RandomPositionGenerator. Task state lives in AITask (entity_internal.h). */
#include "entity_internal.h"
#include "mods.h"   /* Forge's AnimalTameEvent / BabyEntitySpawnEvent (mods agent) */
#include "advancements.h"   /* advancements + statistics hooks */
#include "village.h"
#include "gen_biome.h"      /* Biome.canRain (enableSnow / enableRain) for EntityAIMoveIndoors */
#include "tile_tick.h"      /* TileEntityChest.numPlayersUsing for EntityAIOcelotSit */
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include "enchant.h"

/* ------------------------------------------------------------------ helpers */
static JRandom *RNG(Entity *e) { return &e->rand; }

static int is_player(const Entity *e) { return e && e->kind == ENT_PLAYER; }
static Player *PL(Entity *e) { return is_player(e) ? e->player : NULL; }

/* Entity.isOverWater: handleMaterialAcceleration(bb.grow(0, -20, 0).shrink(0.001), WATER). grow(0,-20,0) inverts the
 * box and AxisAlignedBB re-sorts the corners, so the tested range is maxY-20 .. minY+20 over the entity's footprint
 * (about 20 blocks below and above); any water there counts, and its flow nudges the entity, as in vanilla. */
int entity_is_over_water(Entity *e) {
    double lo = e->bb.maxY - 20.0, hi = e->bb.minY + 20.0;
    if (lo > hi) { double t = lo; lo = hi; hi = t; }
    AABB b = aabb(e->bb.minX + 0.001, lo + 0.001, e->bb.minZ + 0.001, e->bb.maxX - 0.001, hi - 0.001, e->bb.maxZ - 0.001);
    return entity_material_acceleration(e->world, b, &MAT_WATER, e);
}

/* entity_is_type(o, tok) for each '|'-separated name of list (the first 255 characters; empty names are skipped).
 * [simperf] read in place: copying the list and strtok'ing it was most of an avoid-entity task's filter (a wolf asks
 * it of every entity near it, every tick), and strtok's hidden state is shared with the other thread's world. */
static int name_is_one_of(Entity *o, const char *list) {
    if (!o) return 0;
    const char *n = entity_type_name(o);
    if (!strncmp(n, "minecraft:", 10)) n += 10;   /* entity_is_type compares without the namespace */
    size_t nl = strlen(n), total = strlen(list);
    if (total > 255) total = 255;
    for (size_t at = 0; at < total;) {
        const char *p = list + at;
        size_t len = 0;
        while (at + len < total && p[len] != '|') len++;
        at += len + 1;
        if (!len) continue;
        if (len >= 10 && !strncmp(p, "minecraft:", 10)) { p += 10; len -= 10; }
        if (len == nl && !memcmp(p, n, len)) return 1;
    }
    return 0;
}

int ai_type_matches(Entity *o, const char *type_name) {
    if (!type_name) return 1;
    if (!strcmp(type_name, "minecraft:player") || !strcmp(type_name, "player")) return o->kind == ENT_PLAYER;
    if (!strcmp(type_name, "*living")) return entity_is_living(o);
    /* audit: EntityLiving.class (mobs with AI: no players, no armor stands), unlike "*living" = EntityLivingBase */
    if (!strcmp(type_name, "*entity_living") || !strcmp(type_name, "*entityliving")) return o->lv && o->lv->is_mob;
    if (!strcmp(type_name, "*mob")) return o->type && (o->type->flags & ETF_MONSTER);
    if (!strcmp(type_name, "*golem_target")) return o->type && (o->type->flags & ETF_MONSTER) && !entity_is_type(o, "creeper");
    if (!strcmp(type_name, "*animal")) return o->type && (o->type->flags & ETF_ANIMAL);
    if (!strcmp(type_name, "*zombie")) return name_is_one_of(o, "zombie|husk|zombie_villager|zombie_pigman");
    if (!strcmp(type_name, "*skeleton")) return name_is_one_of(o, "skeleton|stray|wither_skeleton");
    if (!strcmp(type_name, "*illager")) return name_is_one_of(o, "vindication_illager|evocation_illager|illusion_illager");
    if (!strcmp(type_name, "*spider")) return name_is_one_of(o, "spider|cave_spider");
    if (!strcmp(type_name, "*horse")) return name_is_one_of(o, "horse|donkey|mule|skeleton_horse|zombie_horse|llama");
    if (!strcmp(type_name, "*llama")) return entity_is_type(o, "llama");
    return name_is_one_of(o, type_name);
}

static int is_spectator(Entity *e) { return PL(e) && PL(e)->game_type == 3; }
static int is_creative_or_spectator(Entity *e) { return PL(e) && (PL(e)->is_creative || PL(e)->game_type == 3); }
static int disable_damage(Entity *e) { return PL(e) && PL(e)->disable_damage; }

/* World.getClosestPlayer(x, y, z, dist, NOT_SPECTATING [&& notRiding(self)]) */
static Entity *closest_player(Entity *self, double dist, int not_riding) {
    World *w = self->world;
    Entity *best = NULL;
    double bd = -1.0;
    for (int i = 0; i < world_player_count(w); i++) {
        Entity *p = world_player_at(w, i);
        if (!is_player(p) || is_spectator(p) || p->isDead) continue;
        if (not_riding) {
            /* audit: EntitySelectors.notRiding(self) walks the player's own riding chain and rejects it when self is
             * one of the entities it (transitively) rides; self riding the player does not exclude it */
            int rides_self = 0;
            for (Entity *r = p->riding; r; r = r->riding) if (r == self) { rides_self = 1; break; }
            if (rides_self) continue;
        }
        double d = entity_dist_sq_xyz(p, self->posX, self->posY, self->posZ);
        if ((dist < 0.0 || d < dist * dist) && (bd == -1.0 || d < bd)) { bd = d; best = p; }
    }
    return best;
}

static float armor_visibility(Entity *p) {
    int n = 0, c = 0;
    for (int s = EQ_FEET; s <= EQ_HEAD; s++) { if (!stack_empty(entity_equipment(p, s))) n++; c++; }
    return c > 0 ? (float)n / (float)c : 0.0f;
}

double follow_range(Entity *e) {
    if (!e->lv || !e->lv->attr[ATTR_FOLLOW_RANGE].registered) return 16.0;
    return entity_attribute(e, ATTR_FOLLOW_RANGE);
}

/* audit: Entity.getDistance(Entity) - float components, float sqrt */
static float entity_distance_f(const Entity *a, const Entity *b) {
    float f = (float)(a->posX - b->posX), g = (float)(a->posY - b->posY), h = (float)(a->posZ - b->posZ);
    return (float)sqrt((double)(f * f + g * g + h * h));
}

/* audit: IEntityOwnable (EntityTameable: wolf, ocelot, parrot). Horses also store an owner UUID in lv->has_owner but
 * AbstractHorse is not IEntityOwnable, so isSuitableTarget / alertOthers must not treat them as owned. */
static int is_tameable(const Entity *e) { return e && e->type && (e->type->flags & ETF_TAMEABLE); }

/* audit: getEntitiesWithinAABB(self.getClass(), ...) matches the exact class and its subclasses
 * (EntityCow <- EntityMooshroom, EntityZombie <- EntityHusk/EntityZombieVillager/EntityPigZombie,
 *  EntitySpider <- EntityCaveSpider, EntityGuardian <- EntityElderGuardian, EntitySlime <- EntityMagmaCube). */
static int same_java_class_or_sub(Entity *o, Entity *self) {
    if (o->type == self->type) return 1;
    if (entity_is_type(self, "cow")) return entity_is_type(o, "mooshroom");
    if (entity_is_type(self, "zombie")) return name_is_one_of(o, "husk|zombie_villager|zombie_pigman");
    if (entity_is_type(self, "spider")) return entity_is_type(o, "cave_spider");
    if (entity_is_type(self, "guardian")) return entity_is_type(o, "elder_guardian");
    if (entity_is_type(self, "slime")) return entity_is_type(o, "magma_cube");
    return 0;
}

/* EntityAITarget.isSuitableTarget (static) */
int ai_is_suitable_target(Entity *self, Entity *t, int include_invincible, int check_sight) {
    if (!t || t == self || !entity_is_alive(t) || !entity_is_living(t)) return 0;
    if (t->world != self->world) return 0;
    const EntityVT *vt = entity_vt(self);
    if (vt->can_attack && !vt->can_attack(self, t)) return 0;
    if (vt->is_on_same_team && vt->is_on_same_team(self, t)) return 0;
    Living *lv = self->lv;
    if (lv && lv->has_owner && is_tameable(self)) {
        if (is_tameable(t) && t->lv && t->lv->has_owner && t->lv->owner_most == lv->owner_most && t->lv->owner_least == lv->owner_least) return 0;
        if (t == tameable_owner(self)) return 0;
    } else if (is_player(t) && !include_invincible && disable_damage(t)) {
        return 0;
    }
    return !check_sight || living_can_see(self, t);
}

static int task_is_suitable(Entity *e, AITask *t, Entity *target, int include_invincible) {
    int check_sight = t->b1, nearby = t->b2;
    if (!ai_is_suitable_target(e, target, include_invincible, check_sight)) return 0;
    if (!living_is_within_home(e, floor_i(target->posX), floor_i(target->posY), floor_i(target->posZ))) return 0;
    if (nearby) {
        if (--t->search_delay <= 0) t->search_status = 0;
        if (t->search_status == 0) {
            t->search_delay = 10 + jr_next_int_n(RNG(e), 5);
            Path *p = nav_path_to_entity(e, target);
            int ok = 0;
            if (p && p->length > 0) {   /* audit: Path.getFinalPathPoint uses pathLength */
                PathPt f = p->pts[p->length - 1];
                int dx = f.x - floor_i(target->posX), dz = f.z - floor_i(target->posZ);
                ok = (double)(dx * dx + dz * dz) <= 2.25;
            }
            path_free(p);
            t->search_status = ok ? 1 : 2;
        }
        if (t->search_status == 2) return 0;
    }
    return 1;
}

/* EntityAITarget.shouldContinueExecuting */
/* audit: EntityAITarget.target is only ever assigned by EntityAIHurtByTarget (the other subclasses keep their pick in
 * their own field), so only HurtByTarget falls back to it; for the rest a cleared attack target ends the task. */
static int target_continue_impl(Entity *e, AITask *t, int use_target_field) {
    Entity *tg = living_attack_target(e);
    if (!tg && use_target_field) tg = t->target;
    if (!tg || !entity_is_alive(tg) || tg->world != e->world) return 0;
    { SbTeam *mine = sb_entity_team(e); if (mine && sb_entity_team(tg) == mine) return 0; }   /* same scoreboard team (commands agent) */
    double d = follow_range(e);
    if (entity_dist_sq(e, tg) > d * d) return 0;
    if (t->b1) {
        if (living_can_see(e, tg)) t->unseen_ticks = 0;
        else if (++t->unseen_ticks > t->unseen_memory) return 0;
    }
    if (disable_damage(tg)) return 0;
    entity_vt(e)->set_attack_target(e, tg);
    return 1;
}
static int target_should_continue(Entity *e, AITask *t) { return target_continue_impl(e, t, 0); }

static void target_start(Entity *e, AITask *t) { (void)e; t->search_status = 0; t->search_delay = 0; t->unseen_ticks = 0; }
static void target_reset(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, NULL); t->target = NULL; }

/* ------------------------------------------------------------------ RandomPositionGenerator */
static int move_above_solid(Entity *e, int *x, int *y, int *z) {
    if (blk_material(world_get_state(e->world, *x, *y, *z))->solid) {
        int by = *y + 1;
        while (by < 256 && blk_material(world_get_state(e->world, *x, by, *z))->solid) by++;
        *y = by;
    }
    return 1;
}

static int generate_random_pos(Entity *e, int xz, int yr, const Vec3d *dir, int avoid_water, Vec3d *out) {
    JRandom *r = RNG(e);
    Living *lv = e->lv;
    int has_home = living_has_home(e);
    int within = 0;
    if (has_home) {
        /* audit: Vec3i.distanceSq(double, double, double) works in doubles (no int overflow far from home) */
        double hx = (double)lv->home_x - (double)floor_i(e->posX), hy = (double)lv->home_y - (double)floor_i(e->posY),
               hz = (double)lv->home_z - (double)floor_i(e->posZ);
        double hd = hx * hx + hy * hy + hz * hz + 4.0;
        double md = (double)(lv->max_home_distance + (float)xz);
        within = hd < md * md;
    }
    int found = 0;
    float best = -99999.0f;
    int bx = 0, by = 0, bz = 0;
    const EntityVT *vt = entity_vt(e);
    for (int i = 0; i < 10; i++) {
        int dx = jr_next_int_n(r, 2 * xz + 1) - xz;
        int dy = jr_next_int_n(r, 2 * yr + 1) - yr;
        int dz = jr_next_int_n(r, 2 * xz + 1) - xz;
        if (dir && (double)dx * dir->x + (double)dz * dir->z < 0.0) continue;
        if (has_home && xz > 1) {
            if (e->posX > (double)lv->home_x) dx -= jr_next_int_n(r, xz / 2); else dx += jr_next_int_n(r, xz / 2);
            if (e->posZ > (double)lv->home_z) dz -= jr_next_int_n(r, xz / 2); else dz += jr_next_int_n(r, xz / 2);
        }
        int x = floor_i((double)dx + e->posX), y = floor_i((double)dy + e->posY), z = floor_i((double)dz + e->posZ);
        if (within && !living_is_within_home(e, x, y, z)) continue;
        if (!nav_can_stand_on(e, x, y, z)) continue;
        if (!avoid_water) {
            move_above_solid(e, &x, &y, &z);
            if (blk_material(world_get_state(e->world, x, y, z)) == &MAT_WATER) continue;
        }
        float wgt = vt->block_path_weight ? vt->block_path_weight(e, x, y, z) : 0.0f;
        if (!(wgt > best)) continue;
        best = wgt;
        bx = dx; by = dy; bz = dz;
        found = 1;
    }
    if (found) *out = v3d((double)bx + e->posX, (double)by + e->posY, (double)bz + e->posZ);
    return found;
}

int rpg_find_random_target(Entity *e, int xz, int y, Vec3d *out) { return generate_random_pos(e, xz, y, NULL, 1, out); }
int rpg_land_pos(Entity *e, int xz, int y, Vec3d *out) { return generate_random_pos(e, xz, y, NULL, 0, out); }
int rpg_towards(Entity *e, int xz, int y, Vec3d target, Vec3d *out) {
    Vec3d d = v3d(target.x - e->posX, target.y - e->posY, target.z - e->posZ);
    return generate_random_pos(e, xz, y, &d, 1, out);
}
int rpg_away_from(Entity *e, int xz, int y, Vec3d from, Vec3d *out) {
    Vec3d d = v3d(e->posX - from.x, e->posY - from.y, e->posZ - from.z);
    return generate_random_pos(e, xz, y, &d, 1, out);
}

/* ------------------------------------------------------------------ swimming */
static int swim_exec(Entity *e, AITask *t) { (void)t; return e->inWater || entity_is_in_lava(e); }
static void swim_update(Entity *e, AITask *t) { (void)t; if (jr_next_float(RNG(e)) < 0.8f) living_set_jumping(e); }
const AITaskClass AI_SWIMMING = {"Swimming", 4, swim_exec, NULL, NULL, NULL, NULL, swim_update};

/* ------------------------------------------------------------------ wander */
/* EntityAIWanderAvoidWater.getPosition */
static int wander_avoid_water_position(Entity *e, float prob, Vec3d *out) {
    if (e->inWater) {
        if (rpg_land_pos(e, 15, 7, out)) return 1;
        return rpg_find_random_target(e, 10, 7, out);
    }
    if (jr_next_float(RNG(e)) >= prob) return rpg_land_pos(e, 10, 7, out);
    return rpg_find_random_target(e, 10, 7, out);
}

static int wander_position(Entity *e, AITask *t, Vec3d *out) {
    if (t->b1) {
        /* audit: f1 0 = default probability 0.001f; f1 < 0 = an explicit 0.0f (EntityBlaze / EntityEnderman pass 0.0f,
         * so nextFloat() >= 0 always picks a land position) */
        float prob = t->f1 > 0.0f ? t->f1 : t->f1 < 0.0f ? 0.0f : 0.001f;
        return wander_avoid_water_position(e, prob, out);
    }
    return rpg_find_random_target(e, 10, 7, out);
}

static int wander_exec(Entity *e, AITask *t) {
    if (!t->state) {
        if (e->lv->idle_time >= 100) return 0;
        if (jr_next_int_n(RNG(e), t->i1 > 0 ? t->i1 : 120) != 0) return 0;
    }
    Vec3d v;
    if (!wander_position(e, t, &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    t->state = 0;
    return 1;
}
static int nav_continue(Entity *e, AITask *t) { (void)t; return !nav_no_path(e); }
static void wander_start(Entity *e, AITask *t) { nav_try_move_to_xyz(e, t->x, t->y, t->z, t->speed); }
const AITaskClass AI_WANDER = {"Wander", 1, wander_exec, nav_continue, NULL, wander_start, NULL, NULL};

/* EntityAIWanderAvoidWaterFlying.getTreePos. audit: BlockPos.getAllInBoxMutable walks x fastest, then y, then z */
static int wander_tree_pos(Entity *e, Vec3d *out) {
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    for (int z = floor_i(e->posZ - 3.0); z <= floor_i(e->posZ + 3.0); z++)
        for (int y = floor_i(e->posY - 6.0); y <= floor_i(e->posY + 6.0); y++)
            for (int x = floor_i(e->posX - 3.0); x <= floor_i(e->posX + 3.0); x++) {
                if (x == ex && y == ey && z == ez) continue;
                const Block *b = bs_block(world_get_state(e->world, x, y - 1, z));
                int leaf = b->id == ID_LEAVES || b->id == ID_LEAVES2 || b->id == ID_LOG || b->id == ID_LOG2;
                if (!leaf || !world_is_air(e->world, x, y, z) || !world_is_air(e->world, x, y + 1, z)) continue;
                *out = v3d(x, y, z);
                return 1;
            }
    return 0;
}

static int wander_fly_position(Entity *e, AITask *t, Vec3d *out) {
    Vec3d v; int have = 0;
    (void)t;
    if (e->inWater || entity_is_over_water(e)) have = rpg_land_pos(e, 15, 15, &v);
    if (jr_next_float(RNG(e)) >= 0.001f) have = wander_tree_pos(e, &v);
    if (have) { *out = v; return 1; }
    /* audit: the fallback is super.getPosition() = EntityAIWanderAvoidWater.getPosition (probability 0.001f),
     * not the plain findRandomTarget(10, 7) */
    return wander_avoid_water_position(e, 0.001f, out);
}

static int wander_fly_exec(Entity *e, AITask *t) {
    if (!t->state) {
        if (e->lv->idle_time >= 100) return 0;
        if (jr_next_int_n(RNG(e), 120) != 0) return 0;
    }
    Vec3d v;
    if (!wander_fly_position(e, t, &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    t->state = 0;
    return 1;
}
const AITaskClass AI_WANDER_FLYING = {"WanderFlying", 1, wander_fly_exec, nav_continue, NULL, wander_start, NULL, NULL};

/* ------------------------------------------------------------------ look idle / watch closest */
static int look_idle_exec(Entity *e, AITask *t) { (void)t; return jr_next_float(RNG(e)) < 0.02f; }
static int look_idle_cont(Entity *e, AITask *t) { (void)e; return t->timer >= 0; }
static void look_idle_start(Entity *e, AITask *t) {
    double d = M_PI * 2.0 * jr_next_double(RNG(e));
    t->x = cos(d); t->z = sin(d);
    t->timer = 20 + jr_next_int_n(RNG(e), 20);
}
static void look_idle_update(Entity *e, AITask *t) {
    t->timer--;
    const EntityVT *vt = entity_vt(e);
    living_look_at(e, e->posX + t->x, e->posY + entity_get_eye_height(e), e->posZ + t->z,
                   (float)(vt->horizontal_face_speed ? vt->horizontal_face_speed(e) : 10), (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
}
const AITaskClass AI_LOOK_IDLE = {"LookIdle", 3, look_idle_exec, look_idle_cont, NULL, look_idle_start, NULL, look_idle_update};

typedef struct { Entity *self; const char *type; } NearCtx;
static int near_filter(Entity *o, void *ctx) {
    NearCtx *c = ctx;
    return o != c->self && ai_type_matches(o, c->type);
}

/* World.findNearestEntityWithinAABB */
static Entity *nearest_in_aabb(Entity *self, const char *type, AABB box) {
    Entity *local[256], **list;
    NearCtx c = {self, type};
    int n;
    list = living_query_all(self->world, self, box, near_filter, &c, local, 256, &n);
    Entity *best = NULL; double bd = 1.7976931348623157E308;
    for (int i = 0; i < n; i++) {
        double d = entity_dist_sq(self, list[i]);
        if (d > bd) continue;
        best = list[i]; bd = d;
    }
    if (list != local) free(list);
    return best;
}

static int watch_exec(Entity *e, AITask *t) {
    float chance = t->f2 > 0.0f ? t->f2 : 0.02f;
    if (jr_next_float(RNG(e)) >= chance) return 0;
    if (living_attack_target(e)) t->target = living_attack_target(e);
    if (t->type_name && (!strcmp(t->type_name, "minecraft:player") || !strcmp(t->type_name, "player")))
        t->target = closest_player(e, t->f1, 1);
    else {
        /* audit: vanilla only ever watches EntityLiving.class (villager, illagers, vex) or a mob class here, never
         * EntityLivingBase, so "*living" means EntityLiving: players and armor stands are not watched */
        const char *type = t->type_name && !strcmp(t->type_name, "*living") ? "*entity_living" : t->type_name;
        t->target = nearest_in_aabb(e, type, aabb_grow(e->bb, t->f1, 3.0, t->f1));
    }
    return t->target != NULL;
}
static int watch_cont(Entity *e, AITask *t) {
    if (!t->target || !entity_is_alive(t->target)) return 0;
    if (entity_dist_sq(e, t->target) > (double)(t->f1 * t->f1)) return 0;
    return t->timer > 0;
}
static void watch_start(Entity *e, AITask *t) { t->timer = 40 + jr_next_int_n(RNG(e), 40); }
static void watch_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; }
static void watch_update(Entity *e, AITask *t) {
    const EntityVT *vt = entity_vt(e);
    living_look_at(e, t->target->posX, t->target->posY + entity_get_eye_height(t->target), t->target->posZ,
                   (float)(vt->horizontal_face_speed ? vt->horizontal_face_speed(e) : 10), (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    t->timer--;
}
const AITaskClass AI_WATCH_CLOSEST = {"WatchClosest", 2, watch_exec, watch_cont, NULL, watch_start, watch_reset, watch_update};

/* ------------------------------------------------------------------ panic */
static int panic_exec(Entity *e, AITask *t) {
    if (t->exec_hook && !t->exec_hook(e, t)) return 0;
    Living *lv = e->lv;
    if (!lv->revenge_target && !entity_is_burning(e)) return 0;
    if (entity_is_burning(e)) {
        int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
        float f = 5 * 5 * 4 * 2;
        int found = 0, fx = 0, fy = 0, fz = 0;
        for (int i = ex - 5; i <= ex + 5; i++)
            for (int j = ey - 4; j <= ey + 4; j++)
                for (int k = ez - 5; k <= ez + 5; k++) {
                    if (blk_material(world_get_state(e->world, i, j, k)) != &MAT_WATER) continue;
                    float d = (float)((i - ex) * (i - ex) + (j - ey) * (j - ey) + (k - ez) * (k - ez));
                    if (!(d < f)) continue;
                    f = d; fx = i; fy = j; fz = k; found = 1;
                }
        if (found) { t->x = fx; t->y = fy; t->z = fz; return 1; }
    }
    Vec3d v;
    if (!rpg_find_random_target(e, 5, 4, &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    return 1;
}
const AITaskClass AI_PANIC = {"Panic", 1, panic_exec, nav_continue, NULL, wander_start, NULL, NULL};

/* ------------------------------------------------------------------ mate */
static int mate_filter(Entity *o, void *ctx) { Entity *self = ctx; return o->type == self->type; }
/* audit: EntityAIMate.mateClass - the animal's own class by default, AbstractHorse.class for horses/donkeys/mules
 * (t->type_name "*horse"), so a horse and a donkey find each other */
static int mate_class_filter(Entity *o, void *ctx) {
    AITask *t = ctx;
    return ai_type_matches(o, t->type_name);
}
static Entity *nearby_mate(Entity *e, AITask *t) {
    Entity *local[128], **list;
    AABB box = aabb_grow(e->bb, 8.0, 8.0, 8.0);
    int n;
    list = t->type_name ? living_query_all(e->world, e, box, mate_class_filter, t, local, 128, &n)
                        : living_query_all(e->world, e, box, mate_filter, e, local, 128, &n);
    double bd = 1.7976931348623157E308;
    Entity *best = NULL;
    const EntityVT *vt = entity_vt(e);
    for (int i = 0; i < n; i++) {
        if (!vt->can_mate_with || !vt->can_mate_with(e, list[i])) continue;
        double d = entity_dist_sq(e, list[i]);
        if (!(d < bd)) continue;
        best = list[i]; bd = d;
    }
    if (list != local) free(list);
    return best;
}
static int mate_exec(Entity *e, AITask *t) {
    if (!animal_is_in_love(e)) return 0;
    t->target = nearby_mate(e, t);
    return t->target != NULL;
}
static int mate_cont(Entity *e, AITask *t) { (void)e; return t->target && entity_is_alive(t->target) && animal_is_in_love(t->target) && t->timer < 60; }
static void mate_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; t->timer = 0; }
static void mate_update(Entity *e, AITask *t) {
    const EntityVT *vt = entity_vt(e);
    living_look_at_entity(e, t->target, 10.0f, (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    nav_try_move_to_entity(e, t->target, t->speed);
    if (++t->timer >= 60 && entity_dist_sq(e, t->target) < 9.0) {
        Entity *mate = t->target;
        Entity *child = vt->create_child ? vt->create_child(e, mate) : NULL;
        /* Forge's BabyEntitySpawnEvent (EntityAIMate.spawnBaby), posted with the child createChild made, even none:
         * cancelled, the two are out of love and nobody is born; otherwise the child born is the one the event ends
         * with - the parents' own, none, or a listener's own (setChild), which it has put in the world already */
        Entity *made = child;
        int spawned = 0;
        int go = mods_event_baby_spawn(e, mate, &child, &spawned);
        if (made && child != made) entity_free(made);
        if (!go) {
            if (spawned && child) entity_set_dead(child);
            else if (made && child == made) entity_free(made);   /* never put in the world: nobody else frees it */
            ageable_set_growing_age(e, 6000);
            ageable_set_growing_age(mate, 6000);
            e->lv->in_love = 0;
            mate->lv->in_love = 0;
            return;
        }
        if (!child) return;
        adv_on_bred(e, mate, child);   /* advancements + stats: bred_animals, animalsBred */
        ageable_set_growing_age(e, 6000);
        ageable_set_growing_age(mate, 6000);
        e->lv->in_love = 0;
        mate->lv->in_love = 0;
        if (!spawned) {   /* a listener's own child was given its age and place before it went into the world */
            ageable_set_growing_age(child, -24000);
            entity_set_location_and_angles(child, e->posX, e->posY, e->posZ, 0.0f, 0.0f);
            world_add_entity(e->world, child);
        }
        JRandom *r = RNG(e);
        /* audit: spawnBaby calls World.spawnParticle on the server world, whose ServerWorldEventHandler drops it: the
         * 7 hearts are never seen in vanilla (the love hearts come from EntityAnimal.onLivingUpdate). Only the RNG
         * draws (3 nextGaussian + 3 nextDouble each) are kept. */
        for (int i = 0; i < 7; i++) {
            jr_next_gaussian(r); jr_next_gaussian(r); jr_next_gaussian(r);
            jr_next_double(r); jr_next_double(r); jr_next_double(r);
        }
        if (gamerule_bool(e->world, "doMobLoot", 1)) entity_spawn_xp_orb(e->world, e->posX, e->posY, e->posZ, jr_next_int_n(r, 7) + 1);
    }
}
const AITaskClass AI_MATE = {"Mate", 3, mate_exec, mate_cont, NULL, NULL, mate_reset, mate_update};

/* ------------------------------------------------------------------ tempt */
static int tempting(AITask *t, const ItemStack *s) {
    if (stack_empty(s)) return 0;
    for (int i = 0; i < t->item_count; i++) if (t->items[i] == s->id) return 1;
    return 0;
}
static int tempt_exec(Entity *e, AITask *t) {
    if (t->timer2 > 0) { t->timer2--; return 0; }
    t->target = closest_player(e, 10.0, 0);
    if (!t->target) return 0;
    return tempting(t, entity_equipment(t->target, EQ_MAINHAND)) || tempting(t, entity_equipment(t->target, EQ_OFFHAND));
}
static int tempt_cont(Entity *e, AITask *t) {
    if (t->b1 && t->target) {
        Entity *p = t->target;
        if (entity_dist_sq(e, p) < 36.0) {
            if (entity_dist_sq_xyz(p, t->tx, t->ty, t->tz) > 0.010000000000000002) return 0;
            if (fabs((double)p->rotationPitch - t->x) > 5.0 || fabs((double)p->rotationYaw - t->z) > 5.0) return 0;
        } else {
            t->tx = p->posX; t->ty = p->posY; t->tz = p->posZ;
        }
        t->x = p->rotationPitch; t->z = p->rotationYaw;
    }
    return tempt_exec(e, t);
}
static void tempt_start(Entity *e, AITask *t) { (void)e; t->tx = t->target->posX; t->ty = t->target->posY; t->tz = t->target->posZ; t->state = 1; }
static void tempt_reset(Entity *e, AITask *t) { t->target = NULL; nav_clear(e); t->timer2 = 100; t->state = 0; }
static void tempt_update(Entity *e, AITask *t) {
    const EntityVT *vt = entity_vt(e);
    living_look_at_entity(e, t->target, (float)((vt->horizontal_face_speed ? vt->horizontal_face_speed(e) : 10) + 20), (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    if (entity_dist_sq(e, t->target) < 6.25) nav_clear(e);
    else nav_try_move_to_entity(e, t->target, t->speed);
}
const AITaskClass AI_TEMPT = {"Tempt", 3, tempt_exec, tempt_cont, NULL, tempt_start, tempt_reset, tempt_update};

/* ------------------------------------------------------------------ follow parent */
/* audit: getEntitiesWithinAABB(childAnimal.getClass()) includes subclasses, so a cow calf also follows adult mooshrooms */
static int fp_filter(Entity *o, void *ctx) { return same_java_class_or_sub(o, (Entity *)ctx); }
static int fp_exec(Entity *e, AITask *t) {
    if (ageable_growing_age(e) >= 0) return 0;
    Entity *local[128], **list;
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, 8.0, 4.0, 8.0), fp_filter, e, local, 128, &n);
    Entity *best = NULL;
    double bd = 1.7976931348623157E308;
    for (int i = 0; i < n; i++) {
        if (ageable_growing_age(list[i]) < 0) continue;
        double d = entity_dist_sq(e, list[i]);
        if (d > bd) continue;
        bd = d; best = list[i];
    }
    if (list != local) free(list);
    if (!best || bd < 9.0) return 0;
    t->target = best;
    return 1;
}
static int fp_cont(Entity *e, AITask *t) {
    if (ageable_growing_age(e) >= 0 || !t->target || !entity_is_alive(t->target)) return 0;
    double d = entity_dist_sq(e, t->target);
    return !(d < 9.0) && !(d > 256.0);
}
static void fp_start(Entity *e, AITask *t) { (void)e; t->timer = 0; }
static void fp_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; }
static void fp_update(Entity *e, AITask *t) {
    if (--t->timer > 0) return;
    t->timer = 10;
    nav_try_move_to_entity(e, t->target, t->speed);
}
const AITaskClass AI_FOLLOW_PARENT = {"FollowParent", 0, fp_exec, fp_cont, NULL, fp_start, fp_reset, fp_update};

/* ------------------------------------------------------------------ eat grass */
static int is_tall_grass(BState s) { return BS_ID(s) == ID_TALLGRASS && block_state_to_legacy(s, &(int){0}) == 1; }
static int eat_exec(Entity *e, AITask *t) {
    (void)t;
    if (jr_next_int_n(RNG(e), entity_vt(e)->is_child(e) ? 50 : 1000) != 0) return 0;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    if (is_tall_grass(world_get_state(e->world, x, y, z))) return 1;
    return BS_ID(world_get_state(e->world, x, y - 1, z)) == ID_GRASS;
}
static void eat_start(Entity *e, AITask *t) {
    t->timer = 40;
    world_set_entity_state(e, 10);   /* audit: EntityAIEatGrass.startExecuting broadcasts status 10 (sheep head-down) */
    nav_clear(e);
}
static void eat_reset(Entity *e, AITask *t) { (void)e; t->timer = 0; }
static int eat_cont(Entity *e, AITask *t) { (void)e; return t->timer > 0; }
static void eat_update(Entity *e, AITask *t) {
    t->timer = t->timer - 1 > 0 ? t->timer - 1 : 0;
    if (t->timer != 4) return;
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    const EntityVT *vt = entity_vt(e);
    if (is_tall_grass(world_get_state(w, x, y, z))) {
        if (gamerule_bool(w, "mobGriefing", 1)) world_destroy_block(w, x, y, z, 0);
        if (vt->eat_grass_bonus) vt->eat_grass_bonus(e);
    } else if (BS_ID(world_get_state(w, x, y - 1, z)) == ID_GRASS) {
        if (gamerule_bool(w, "mobGriefing", 1)) {
            world_play_event(w, NULL, 2001, x, y - 1, z, ID_GRASS);
            world_set_state(w, x, y - 1, z, block_by_id(ID_DIRT)->default_state, 2);
        }
        if (vt->eat_grass_bonus) vt->eat_grass_bonus(e);
    }
}
const AITaskClass AI_EAT_GRASS = {"EatGrass", 7, eat_exec, eat_cont, NULL, eat_start, eat_reset, eat_update};

/* ------------------------------------------------------------------ attack melee */
static double attack_reach_sq(Entity *e, Entity *target) { return (double)(e->width * 2.0f * (e->width * 2.0f) + target->width); }

static int melee_exec(Entity *e, AITask *t) {
    if (t->exec_hook && !t->exec_hook(e, t)) return 0;
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    path_free(t->path);
    t->path = nav_path_to_entity(e, tg);
    if (t->path) return 1;
    /* audit: getAttackReachSqr is the overridable one here too (spider / killer rabbit / polar bear: 4 + target width) */
    double reach = t->f1 > 0.0f ? (double)(t->f1 + tg->width) : attack_reach_sq(e, tg);
    return reach >= entity_dist_sq_xyz(e, tg->posX, tg->bb.minY, tg->posZ);
}
static int melee_cont(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    if (!t->b1) return !nav_no_path(e);
    if (!living_is_within_home(e, floor_i(tg->posX), floor_i(tg->posY), floor_i(tg->posZ))) return 0;
    return !is_creative_or_spectator(tg);
}
static void melee_start(Entity *e, AITask *t) {
    nav_set_path(e, t->path, t->speed);
    t->path = NULL;
    t->timer = 0;
    t->timer3 = 0;
}
static void melee_reset(Entity *e, AITask *t) {
    if (t->reset_hook) t->reset_hook(e, t);
    Entity *tg = living_attack_target(e);
    if (tg && is_creative_or_spectator(tg)) entity_vt(e)->set_attack_target(e, NULL);
    nav_clear(e);
    if (t->b2) zombie_set_arms_raised(e, 0);
}
static void melee_update(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    living_look_at_entity(e, tg, 30.0f, 30.0f);
    double d = entity_dist_sq_xyz(e, tg->posX, tg->bb.minY, tg->posZ);
    t->timer--;
    if ((t->b1 || living_can_see(e, tg)) && t->timer <= 0 &&
        ((t->tx == 0.0 && t->ty == 0.0 && t->tz == 0.0) || entity_dist_sq_xyz(tg, t->tx, t->ty, t->tz) >= 1.0 || jr_next_float(RNG(e)) < 0.05f)) {
        t->tx = tg->posX; t->ty = tg->bb.minY; t->tz = tg->posZ;
        t->timer = 4 + jr_next_int_n(RNG(e), 7);
        if (d > 1024.0) t->timer += 10;
        else if (d > 256.0) t->timer += 5;
        if (!nav_try_move_to_entity(e, tg, t->speed)) t->timer += 15;
    }
    t->timer2 = t->timer2 - 1 > 0 ? t->timer2 - 1 : 0;   /* attackTick */
    double reach = t->f1 > 0.0f ? (double)(t->f1 + tg->width) : attack_reach_sq(e, tg);
    if (t->attack_hook) t->attack_hook(e, t, tg, d);
    else if (d <= reach && t->timer2 <= 0) {
        t->timer2 = 20;
        living_swing_arm(e, 0);
        entity_vt(e)->attack_entity_as_mob(e, tg);
    }
    if (t->b2) {
        /* EntityAIZombieAttack */
        t->timer3++;
        zombie_set_arms_raised(e, t->timer3 >= 5 && t->timer2 < 10);
    }
}
const AITaskClass AI_ATTACK_MELEE = {"AttackMelee", 3, melee_exec, melee_cont, NULL, melee_start, melee_reset, melee_update};

/* ------------------------------------------------------------------ attack ranged */
static int ranged_exec(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg) return 0;
    t->target = tg;
    return 1;
}
static int ranged_cont(Entity *e, AITask *t) { return ranged_exec(e, t) || !nav_no_path(e); }
static void ranged_start(Entity *e, AITask *t) { (void)e; if (t->state == 0) { t->timer = -1; t->state = 1; } }
static void ranged_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; t->timer2 = 0; t->timer = -1; }
static void ranged_update(Entity *e, AITask *t) {
    Entity *tg = t->target;
    if (!tg) return;
    double d = entity_dist_sq_xyz(e, tg->posX, tg->bb.minY, tg->posZ);
    int see = living_can_see(e, tg);
    t->timer2 = see ? t->timer2 + 1 : 0;
    float maxd = t->f1 * t->f1;
    if (d > (double)maxd || t->timer2 < 20) nav_try_move_to_entity(e, tg, t->speed);
    else nav_clear(e);
    living_look_at_entity(e, tg, 30.0f, 30.0f);
    if (--t->timer == 0) {
        if (!see) return;
        float f = (float)sqrt(d) / t->f1;
        float f2 = clampf(f, 0.1f, 1.0f);
        entity_vt(e)->ranged_attack(e, tg, f2);
        t->timer = floor_i(f * (float)(t->i2 - t->i1) + (float)t->i1);
    } else if (t->timer < 0) {
        float f = (float)sqrt(d) / t->f1;
        t->timer = floor_i(f * (float)(t->i2 - t->i1) + (float)t->i1);
    }
}
const AITaskClass AI_ATTACK_RANGED = {"AttackRanged", 3, ranged_exec, ranged_cont, NULL, ranged_start, ranged_reset, ranged_update};

/* ------------------------------------------------------------------ attack ranged bow */
static int bow_in_hand(Entity *e) { const ItemStack *s = entity_equipment(e, EQ_MAINHAND); return !stack_empty(s) && s->id == 261; }
static int bow_exec(Entity *e, AITask *t) { (void)t; return living_attack_target(e) != NULL && bow_in_hand(e); }
static int bow_cont(Entity *e, AITask *t) { return (bow_exec(e, t) || !nav_no_path(e)) && bow_in_hand(e); }
static void bow_start(Entity *e, AITask *t) { (void)t; e->lv->swinging_arms = 1; }
static void bow_reset(Entity *e, AITask *t) { e->lv->swinging_arms = 0; t->timer2 = 0; t->timer = -1; living_reset_active_hand(e); }
static float bow_velocity(int charge) {
    float f = (float)charge / 20.0f;
    f = (f * f + f * 2.0f) / 3.0f;
    if (f > 1.0f) f = 1.0f;
    return f;
}
static void bow_update(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    if (t->state == 0) { t->timer = -1; t->timer3 = -1; t->state = 1; }
    double d = entity_dist_sq_xyz(e, tg->posX, tg->bb.minY, tg->posZ);
    int see = living_can_see(e, tg);
    int had = t->timer2 > 0;
    if (see != had) t->timer2 = 0;
    t->timer2 = see ? t->timer2 + 1 : t->timer2 - 1;
    float maxd = t->f1 * t->f1;
    if (d > (double)maxd || t->timer2 < 20) { nav_try_move_to_entity(e, tg, t->speed); t->timer3 = -1; }
    else { nav_clear(e); t->timer3++; }
    if (t->timer3 >= 20) {
        if ((double)jr_next_float(RNG(e)) < 0.3) t->b1 = !t->b1;     /* strafingClockwise */
        if ((double)jr_next_float(RNG(e)) < 0.3) t->b2 = !t->b2;     /* strafingBackwards */
        t->timer3 = 0;
    }
    if (t->timer3 > -1) {
        if (d > (double)(maxd * 0.75f)) t->b2 = 0;
        else if (d < (double)(maxd * 0.25f)) t->b2 = 1;
        living_strafe(e, t->b2 ? -0.5f : 0.5f, t->b1 ? 0.5f : -0.5f);
        living_face_entity(e, tg, 30.0f, 30.0f);
    } else {
        living_look_at_entity(e, tg, 30.0f, 30.0f);
    }
    if (e->lv->active_hand >= 0) {
        if (!see && t->timer2 < -60) {
            living_reset_active_hand(e);
        } else if (see) {
            int n = living_item_in_use_max_count(e);
            if (n >= 20) {
                living_reset_active_hand(e);
                entity_vt(e)->ranged_attack(e, tg, bow_velocity(n));
                t->timer = t->i1;
            }
        }
    } else if (--t->timer <= 0 && t->timer2 >= -60) {
        living_set_active_hand(e, 0);
    }
}
const AITaskClass AI_ATTACK_RANGED_BOW = {"AttackRangedBow", 3, bow_exec, bow_cont, NULL, bow_start, bow_reset, bow_update};

/* ------------------------------------------------------------------ avoid entity */
typedef struct { Entity *self; AITask *t; } AvoidCtx;
static int avoid_filter(Entity *o, void *ctx) {
    AvoidCtx *c = ctx;
    if (!entity_is_alive(o) || is_spectator(o)) return 0;
    if (!ai_type_matches(o, c->t->type_name)) return 0;
    if (c->t->pred && !c->t->pred(c->self, o)) return 0;
    if (is_player(o) && PL(o)->is_creative) return 0;   /* EntitySelectors.CAN_AI_TARGET */
    const EntityVT *vt = entity_vt(c->self);
    if (vt->is_on_same_team && vt->is_on_same_team(c->self, o)) return 0;
    return living_can_see(c->self, o);
}
static int avoid_exec(Entity *e, AITask *t) {
    Entity *list[64];
    AvoidCtx c = {e, t};
    int n = world_entities_in_aabb(e->world, e, aabb_grow(e->bb, t->f1, 3.0, t->f1), avoid_filter, &c, list, 64);
    if (n <= 0) return 0;
    t->target = list[0];
    Vec3d v;
    if (!rpg_away_from(e, 16, 7, v3d(t->target->posX, t->target->posY, t->target->posZ), &v)) return 0;
    if (entity_dist_sq_xyz(t->target, v.x, v.y, v.z) < entity_dist_sq(t->target, e)) return 0;
    path_free(t->path);
    t->path = nav_path_to_xyz(e, v.x, v.y, v.z);
    return t->path != NULL;
}
static void avoid_start(Entity *e, AITask *t) { nav_set_path(e, t->path, t->speed); t->path = NULL; }
static void avoid_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; }
static void avoid_update(Entity *e, AITask *t) {
    if (!t->target) return;
    nav_set_speed(e, entity_dist_sq(e, t->target) < 49.0 ? t->speed2 : t->speed);
}
const AITaskClass AI_AVOID_ENTITY = {"AvoidEntity", 1, avoid_exec, nav_continue, NULL, avoid_start, avoid_reset, avoid_update};

/* ------------------------------------------------------------------ leap at target */
static int leap_exec(Entity *e, AITask *t) {
    t->target = living_attack_target(e);
    if (!t->target) return 0;
    double d = entity_dist_sq(e, t->target);
    if (d < 4.0 || d > 16.0) return 0;
    if (!e->onGround) return 0;
    return jr_next_int_n(RNG(e), 5) == 0;
}
static int leap_cont(Entity *e, AITask *t) { (void)t; return !e->onGround; }
static void leap_start(Entity *e, AITask *t) {
    double dx = t->target->posX - e->posX, dz = t->target->posZ - e->posZ;
    float f = (float)sqrt(dx * dx + dz * dz);
    if ((double)f >= 1.0E-4) {
        e->motionX += dx / (double)f * 0.5 * (double)0.8f + e->motionX * (double)0.2f;
        e->motionZ += dz / (double)f * 0.5 * (double)0.8f + e->motionZ * (double)0.2f;
    }
    e->motionY = (double)t->f1;
}
const AITaskClass AI_LEAP_AT_TARGET = {"LeapAtTarget", 5, leap_exec, leap_cont, NULL, leap_start, NULL, NULL};

/* ------------------------------------------------------------------ move towards restriction / target */
static int restrict_exec(Entity *e, AITask *t) {
    if (living_is_within_home(e, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ))) return 0;
    Living *lv = e->lv;
    Vec3d v;
    if (!rpg_towards(e, 16, 7, v3d(lv->home_x, lv->home_y, lv->home_z), &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    return 1;
}
const AITaskClass AI_MOVE_TOWARDS_RESTRICTION = {"MoveTowardsRestriction", 1, restrict_exec, nav_continue, NULL, wander_start, NULL, NULL};

static int mtt_exec(Entity *e, AITask *t) {
    t->target = living_attack_target(e);
    if (!t->target) return 0;
    if (entity_dist_sq(t->target, e) > (double)(t->f1 * t->f1)) return 0;
    Vec3d v;
    if (!rpg_towards(e, 16, 7, v3d(t->target->posX, t->target->posY, t->target->posZ), &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    return 1;
}
static int mtt_cont(Entity *e, AITask *t) {
    return !nav_no_path(e) && t->target && entity_is_alive(t->target) && entity_dist_sq(t->target, e) < (double)(t->f1 * t->f1);
}
static void mtt_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; }
const AITaskClass AI_MOVE_TOWARDS_TARGET = {"MoveTowardsTarget", 1, mtt_exec, mtt_cont, NULL, wander_start, mtt_reset, NULL};

/* ------------------------------------------------------------------ flee sun / restrict sun */
static int flee_sun_exec(Entity *e, AITask *t) {
    World *w = e->world;
    if (!world_is_daytime(w)) return 0;
    if (!entity_is_burning(e)) return 0;
    if (!world_can_see_sky(w, floor_i(e->posX), floor_i(e->bb.minY), floor_i(e->posZ))) return 0;
    if (!stack_empty(entity_equipment(e, EQ_HEAD))) return 0;
    const EntityVT *vt = entity_vt(e);
    int bx = floor_i(e->posX), by = floor_i(e->bb.minY), bz = floor_i(e->posZ);
    for (int i = 0; i < 10; i++) {
        int x = bx + jr_next_int_n(RNG(e), 20) - 10, y = by + jr_next_int_n(RNG(e), 6) - 3, z = bz + jr_next_int_n(RNG(e), 20) - 10;
        if (world_can_see_sky(w, x, y, z) || !(vt->block_path_weight(e, x, y, z) < 0.0f)) continue;
        t->x = x; t->y = y; t->z = z;
        return 1;
    }
    return 0;
}
const AITaskClass AI_FLEE_SUN = {"FleeSun", 1, flee_sun_exec, nav_continue, NULL, wander_start, NULL, NULL};

static int rsun_exec(Entity *e, AITask *t) { (void)t; return world_is_daytime(e->world) && stack_empty(entity_equipment(e, EQ_HEAD)); }
static void rsun_start(Entity *e, AITask *t) { (void)t; e->lv->nav.avoid_sun = 1; }
static void rsun_reset(Entity *e, AITask *t) { (void)t; e->lv->nav.avoid_sun = 0; }
const AITaskClass AI_RESTRICT_SUN = {"RestrictSun", 0, rsun_exec, NULL, NULL, rsun_start, rsun_reset, NULL};

/* ------------------------------------------------------------------ hurt by target */
/* EntityAIHurtByTarget. Parameters: i1 = entityCallsForHelp (1), or 2 = EntityPolarBear.AIHurtByTarget (no call for
 * help, but a cub alerts the adults and then drops its own target); type_name2 = excluded reinforcement class (exact).
 * Subclass hooks: exec_hook = extra shouldContinueExecuting pre-check (EntityLlama.AIHurtByTarget: didSpit);
 * attack_hook(o, t, target, 0) = setEntityAttackTarget override for an alerted creature (EntityPigZombie.
 * AIHurtByAggressor: becomeAngryAt; polar bear: adults only). The constructor always passes shouldCheckSight = true. */
static int hbt_exec(Entity *e, AITask *t) {
    t->b1 = 1;   /* audit: super(creature, true) - shouldCheckSight, whatever the mob code left in b1 */
    t->b2 = 0;
    Living *lv = e->lv;
    return lv->revenge_timer != t->timer && lv->revenge_target && task_is_suitable(e, t, lv->revenge_target, 0);
}
static int hbt_cont(Entity *e, AITask *t) {
    if (t->exec_hook && !t->exec_hook(e, t)) return 0;
    return target_continue_impl(e, t, 1);   /* HurtByTarget sets EntityAITarget.target in startExecuting */
}
static int hbt_help_filter(Entity *o, void *ctx) { return same_java_class_or_sub(o, (Entity *)ctx); }
/* EntityAIHurtByTarget.alertOthers */
static void hbt_alert_others(Entity *e, AITask *t) {
    Living *lv = e->lv;
    Entity *rt = lv->revenge_target;
    double d = follow_range(e);
    AABB box = aabb_grow(aabb(e->posX, e->posY, e->posZ, e->posX + 1.0, e->posY + 1.0, e->posZ + 1.0), d, 10.0, d);
    Entity *local[128], **list;
    int n;
    list = living_query_all(e->world, NULL, box, hbt_help_filter, e, local, 128, &n);
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        if (o == e || living_attack_target(o)) continue;
        /* audit: taskOwner instanceof EntityTameable && taskOwner.getOwner() != other.getOwner() (loaded owner entities,
         * so two untamed wolves - both null - still help each other, an untamed wolf does not alert a tamed one) */
        if (is_tameable(e) && tameable_owner(e) != tameable_owner(o)) continue;
        const EntityVT *ovt = entity_vt(o);
        if (ovt->is_on_same_team && rt && ovt->is_on_same_team(o, rt)) continue;
        if (t->type_name2 && ai_type_matches(o, t->type_name2)) continue;
        if (t->attack_hook) t->attack_hook(o, t, rt, 0.0);
        else ovt->set_attack_target(o, rt);
    }
    if (list != local) free(list);
}
static void hbt_start(Entity *e, AITask *t) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    vt->set_attack_target(e, lv->revenge_target);
    t->target = living_attack_target(e);
    t->timer = lv->revenge_timer;
    t->unseen_memory = 300;
    if (t->i1 == 1) hbt_alert_others(e, t);
    target_start(e, t);
    if (t->i1 == 2 && vt->is_child(e)) {
        /* EntityPolarBear.AIHurtByTarget.startExecuting: a cub calls the adults and gives up itself */
        hbt_alert_others(e, t);
        target_reset(e, t);
    }
}
const AITaskClass AI_HURT_BY_TARGET = {"HurtByTarget", 1, hbt_exec, hbt_cont, NULL, hbt_start, target_reset, NULL};

/* ------------------------------------------------------------------ nearest attackable target */
typedef struct { Entity *self; AITask *t; } NatCtx;
static int nat_filter(Entity *o, void *ctx) {
    NatCtx *c = ctx;
    if (!ai_type_matches(o, c->t->type_name)) return 0;
    if (c->t->pred && !c->t->pred(c->self, o)) return 0;
    if (is_spectator(o)) return 0;
    return task_is_suitable(c->self, c->t, o, 0);
}

/* audit: EntityAITarget.getTargetDistance as overridden by NearestAttackableTarget subclasses: f2 is a multiplier
 * (0 = 1.0): EntityPolarBear.AIAttackPlayer 0.5, EntityLlama.AIDefendTarget 0.25 */
static double nat_target_distance(Entity *e, AITask *t) { return follow_range(e) * (t->f2 > 0.0f ? (double)t->f2 : 1.0); }

static Entity *nearest_attackable_player(Entity *e, AITask *t) {
    World *w = e->world;
    double px = e->posX, py = e->posY + entity_get_eye_height(e), pz = e->posZ;
    double max = nat_target_distance(e, t);
    double bd = -1.0;
    Entity *best = NULL;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (!is_player(p) || disable_damage(p) || !entity_is_alive(p) || is_spectator(p)) continue;
        NatCtx c = {e, t};
        if (!nat_filter(p, &c)) continue;
        double d1 = entity_dist_sq_xyz(p, px, p->posY, pz);
        double d2 = max;
        if (entity_is_sneaking(p)) d2 = max * 0.800000011920929;
        if (p->invisible) {
            float f = armor_visibility(p);
            if (f < 0.1f) f = 0.1f;
            d2 *= (double)(0.7f * f);
        }
        const ItemStack *head = entity_equipment(p, EQ_HEAD);
        if (!stack_empty(head) && head->id == 397) {
            int dmg = head->damage;
            /* audit: `taskOwner instanceof EntityZombie` also covers husks, zombie villagers and zombie pigmen;
             * EntitySkeleton is only the plain skeleton (strays / wither skeletons are AbstractSkeleton) */
            if ((entity_is_type(e, "skeleton") && dmg == 0) || (ai_type_matches(e, "*zombie") && dmg == 2) || (entity_is_type(e, "creeper") && dmg == 4)) d2 *= 0.5;
        }
        if ((max < 0.0 || fabs(p->posY - py) < max * max) && (max < 0.0 || d1 < d2 * d2) && (bd == -1.0 || d1 < bd)) {
            bd = d1;
            best = p;
        }
    }
    return best;
}

static int nat_exec(Entity *e, AITask *t) {
    if (t->exec_hook && !t->exec_hook(e, t)) return 0;
    int chance = t->i1 > 0 ? t->i1 : (t->i1 < 0 ? 0 : 10);
    if (chance > 0 && jr_next_int_n(RNG(e), chance) != 0) return 0;
    if (t->type_name && (!strcmp(t->type_name, "minecraft:player") || !strcmp(t->type_name, "player"))) {
        t->target = nearest_attackable_player(e, t);
        return t->target != NULL;
    }
    double d = nat_target_distance(e, t);
    Entity *local[256], **list;
    NatCtx c = {e, t};
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, d, 4.0, d), nat_filter, &c, local, 256, &n);
    Entity *best = n > 0 ? list[0] : NULL;
    double bd = best ? entity_dist_sq(e, best) : 0.0;
    for (int i = 1; i < n; i++) {
        double dd = entity_dist_sq(e, list[i]);
        if (dd < bd) { bd = dd; best = list[i]; }
    }
    if (list != local) free(list);
    if (!best) return 0;
    t->target = best;
    return 1;
}
static void nat_start(Entity *e, AITask *t) {
    entity_vt(e)->set_attack_target(e, t->target);
    target_start(e, t);
}
const AITaskClass AI_NEAREST_ATTACKABLE_TARGET = {"NearestAttackableTarget", 1, nat_exec, target_should_continue, NULL, nat_start, target_reset, NULL};

static int tnt_exec(Entity *e, AITask *t) { return !(e->lv && e->lv->tamed) && nat_exec(e, t); }
const AITaskClass AI_TARGET_NON_TAMED = {"TargetNonTamed", 1, tnt_exec, target_should_continue, NULL, nat_start, target_reset, NULL};

/* EntityAIFindEntityNearestPlayer */
static int fnp_filter(Entity *o, void *ctx) {
    Entity *self = ctx;
    if (!is_player(o) || disable_damage(o)) return 0;
    double d = follow_range(self);
    if (entity_is_sneaking(o)) d *= (double)0.8f;
    if (o->invisible) { float f = armor_visibility(o); if (f < 0.1f) f = 0.1f; d *= (double)(0.7f * f); }
    if ((double)entity_distance_f(o, self) > d) return 0;   /* audit: Entity.getDistance is float */
    return ai_is_suitable_target(self, o, 0, 1);
}
static int fnp_exec(Entity *e, AITask *t) {
    double d = follow_range(e);
    Entity *local[16], **list;
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, d, 4.0, d), fnp_filter, e, local, 16, &n);
    Entity *best = n > 0 ? list[0] : NULL;
    for (int i = 1; i < n; i++) if (entity_dist_sq(e, list[i]) < entity_dist_sq(e, best)) best = list[i];
    if (list != local) free(list);
    if (!best) return 0;
    t->target = best;
    return 1;
}
static int fnp_cont(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg) || disable_damage(tg)) return 0;
    { SbTeam *mine = sb_entity_team(e); if (mine && sb_entity_team(tg) == mine) return 0; }   /* same scoreboard team (commands agent) */
    double d = follow_range(e);
    if (entity_dist_sq(e, tg) > d * d) return 0;
    return !(PL(tg) && PL(tg)->is_creative);
}
static void fnp_start(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, t->target); }
static void fnp_reset(Entity *e, AITask *t) { (void)t; entity_vt(e)->set_attack_target(e, NULL); }
const AITaskClass AI_FIND_NEAREST_PLAYER = {"FindEntityNearestPlayer", 0, fnp_exec, fnp_cont, NULL, fnp_start, fnp_reset, NULL};

typedef struct { Entity *self; const char *type; } FnCtx;
static int fn_filter(Entity *o, void *ctx) {
    FnCtx *c = ctx;
    if (!ai_type_matches(o, c->type) || !entity_is_living(o)) return 0;
    double d = follow_range(c->self);
    if (entity_is_sneaking(o)) d *= (double)0.8f;
    if (o->invisible) return 0;
    if ((double)entity_distance_f(o, c->self) > d) return 0;   /* audit: Entity.getDistance is float */
    return ai_is_suitable_target(c->self, o, 0, 1);
}
static int fn_exec(Entity *e, AITask *t) {
    double d = follow_range(e);
    Entity *local[64], **list;
    FnCtx c = {e, t->type_name};
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, d, 4.0, d), fn_filter, &c, local, 64, &n);
    Entity *best = n > 0 ? list[0] : NULL;
    for (int i = 1; i < n; i++) if (entity_dist_sq(e, list[i]) < entity_dist_sq(e, best)) best = list[i];
    if (list != local) free(list);
    if (!best) return 0;
    t->target = best;
    return 1;
}
/* audit: EntityAIFindEntityNearest.shouldContinueExecuting has no disableDamage / team check (only the creative one) */
static int fn_cont(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    double d = follow_range(e);
    if (entity_dist_sq(e, tg) > d * d) return 0;
    return !(PL(tg) && PL(tg)->is_creative);
}
const AITaskClass AI_FIND_NEAREST = {"FindEntityNearest", 0, fn_exec, fn_cont, NULL, fnp_start, fnp_reset, NULL};

/* ------------------------------------------------------------------ sit / follow owner / owner targets */
static int sit_exec(Entity *e, AITask *t) {
    (void)t;
    Living *lv = e->lv;
    if (!lv->tamed || e->inWater || !e->onGround) return 0;
    Entity *owner = tameable_owner(e);
    if (!owner) return 1;
    if (entity_dist_sq(e, owner) < 144.0 && entity_living(owner)->revenge_target) return 0;
    return lv->ai_sit_flag;
}
static void sit_start(Entity *e, AITask *t) { (void)t; nav_clear(e); e->lv->sitting = 1; }
static void sit_reset(Entity *e, AITask *t) { (void)t; e->lv->sitting = 0; }
const AITaskClass AI_SIT = {"Sit", 5, sit_exec, NULL, NULL, sit_start, sit_reset, NULL};

static int fo_exec(Entity *e, AITask *t) {
    Entity *owner = tameable_owner(e);
    if (!owner || is_spectator(owner) || e->lv->sitting) return 0;
    if (entity_dist_sq(e, owner) < (double)(t->f1 * t->f1)) return 0;
    t->target = owner;
    return 1;
}
static int fo_cont(Entity *e, AITask *t) {
    return !nav_no_path(e) && t->target && entity_dist_sq(e, t->target) > (double)(t->f2 * t->f2) && !e->lv->sitting;
}
static void fo_start(Entity *e, AITask *t) { t->timer = 0; t->fs1 = path_priority(e, PNT_WATER); set_path_priority(e, PNT_WATER, 0.0f); }
static void fo_reset(Entity *e, AITask *t) { t->target = NULL; nav_clear(e); set_path_priority(e, PNT_WATER, t->fs1); }
static void fo_update(Entity *e, AITask *t) {
    Entity *owner = t->target;
    if (!owner) return;
    const EntityVT *vt = entity_vt(e);
    living_look_at_entity(e, owner, 10.0f, (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    if (e->lv->sitting || --t->timer > 0) return;
    t->timer = 10;
    if (nav_try_move_to_entity(e, owner, t->speed)) return;
    if (e->lv->leashed || e->riding) return;
    if (entity_dist_sq(e, owner) < 144.0) return;
    World *w = e->world;
    int x0 = floor_i(owner->posX) - 2, z0 = floor_i(owner->posZ) - 2, y = floor_i(owner->bb.minY);
    for (int i = 0; i <= 4; i++)
        for (int j = 0; j <= 4; j++) {
            if (i >= 1 && j >= 1 && i <= 3 && j <= 3) continue;
            int bx = x0 + i, bz = z0 + j;
            BState below = world_get_state(w, bx, y - 1, bz);
            const Block *b = bs_block(below);
            int ok;
            if (t->b1) ok = (b->cls->is_top_solid(b, below) || b->material == &MAT_LEAVES) && world_is_air(w, bx, y, bz) && world_is_air(w, bx, y + 1, bz);
            /* audit: canEntitySpawn is false only for magma (BlockMagma: entity.isImmuneToFire()); barriers are fine */
            else ok = b->cls->face_shape(b, below, w, bx, y - 1, bz, FACE_DOWN) == SHAPE_SOLID &&
                      (b->id != ID_MAGMA || e->isImmuneToFire) &&
                      world_is_air(w, bx, y, bz) && world_is_air(w, bx, y + 1, bz);
            if (!ok) continue;
            entity_set_location_and_angles(e, (double)((float)bx + 0.5f), (double)y, (double)((float)bz + 0.5f), e->rotationYaw, e->rotationPitch);
            nav_clear(e);
            return;
        }
}
const AITaskClass AI_FOLLOW_OWNER = {"FollowOwner", 3, fo_exec, fo_cont, NULL, fo_start, fo_reset, fo_update};

static int ohbt_exec(Entity *e, AITask *t) {
    if (!e->lv->tamed) return 0;
    Entity *owner = tameable_owner(e);
    if (!owner) return 0;
    Living *ol = entity_living(owner);
    t->target2 = ol->revenge_target;
    const EntityVT *vt = entity_vt(e);
    return ol->revenge_timer != t->timer && task_is_suitable(e, t, t->target2, 0) && vt->should_attack_entity(e, t->target2, owner);
}
static void ohbt_start(Entity *e, AITask *t) {
    entity_vt(e)->set_attack_target(e, t->target2);
    Entity *owner = tameable_owner(e);
    if (owner) t->timer = entity_living(owner)->revenge_timer;
    target_start(e, t);
}
const AITaskClass AI_OWNER_HURT_BY_TARGET = {"OwnerHurtByTarget", 1, ohbt_exec, target_should_continue, NULL, ohbt_start, target_reset, NULL};

static int oht_exec(Entity *e, AITask *t) {
    if (!e->lv->tamed) return 0;
    Entity *owner = tameable_owner(e);
    if (!owner) return 0;
    Living *ol = entity_living(owner);
    t->target2 = ol->last_attacked;
    const EntityVT *vt = entity_vt(e);
    return ol->last_attacked_time != t->timer && task_is_suitable(e, t, t->target2, 0) && vt->should_attack_entity(e, t->target2, owner);
}
static void oht_start(Entity *e, AITask *t) {
    entity_vt(e)->set_attack_target(e, t->target2);
    Entity *owner = tameable_owner(e);
    if (owner) t->timer = entity_living(owner)->last_attacked_time;
    target_start(e, t);
}
const AITaskClass AI_OWNER_HURT_TARGET = {"OwnerHurtTarget", 1, oht_exec, target_should_continue, NULL, oht_start, target_reset, NULL};

/* ------------------------------------------------------------------ beg (wolf) */
static int beg_has_item(Entity *e, Entity *p) {
    const EntityVT *vt = entity_vt(e);
    for (int h = 0; h < 2; h++) {
        const ItemStack *s = entity_equipment(p, h ? EQ_OFFHAND : EQ_MAINHAND);
        if (e->lv->tamed && !stack_empty(s) && s->id == 352) return 1;
        if (vt->is_breeding_item && vt->is_breeding_item(e, s)) return 1;
    }
    return 0;
}
static int beg_exec(Entity *e, AITask *t) {
    t->target = closest_player(e, t->f1, 0);
    return t->target && beg_has_item(e, t->target);
}
static int beg_cont(Entity *e, AITask *t) {
    if (!t->target || !entity_is_alive(t->target)) return 0;
    if (entity_dist_sq(e, t->target) > (double)(t->f1 * t->f1)) return 0;
    return t->timer > 0 && beg_has_item(e, t->target);
}
static void beg_start(Entity *e, AITask *t) { wolf_set_begging(e, 1); t->timer = 40 + jr_next_int_n(RNG(e), 40); }
static void beg_reset(Entity *e, AITask *t) { wolf_set_begging(e, 0); t->target = NULL; }
static void beg_update(Entity *e, AITask *t) {
    const EntityVT *vt = entity_vt(e);
    living_look_at(e, t->target->posX, t->target->posY + entity_get_eye_height(t->target), t->target->posZ, 10.0f,
                   (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    t->timer--;
}
const AITaskClass AI_BEG = {"Beg", 2, beg_exec, beg_cont, NULL, beg_start, beg_reset, beg_update};

/* ------------------------------------------------------------------ doors */
static int is_wood_door_block(World *w, int x, int y, int z) {
    const Block *b = bs_block(world_get_state(w, x, y, z));
    return b->cls->java_name && !strcmp(b->cls->java_name, "BlockDoor") && b->material == &MAT_WOOD;
}

static int door_is_open(World *w, int x, int y, int z) {
    BState s = world_get_actual_state(w, x, y, z);
    return bs_get(s, &PROP_OPEN) == 1;
}

/* BlockDoor.toggleDoor */
static void toggle_door(World *w, int x, int y, int z, int open) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (!b->cls->java_name || strcmp(b->cls->java_name, "BlockDoor")) return;
    int half_lower = bs_get(s, &PROP_HALF_DOOR) == 1;
    int ly = half_lower ? y : y - 1;
    BState lower = half_lower ? s : world_get_state(w, x, ly, z);
    if (BS_ID(lower) != b->id || (bs_get(lower, &PROP_OPEN) == 1) == open) return;
    world_set_state(w, x, ly, z, bs_with(lower, &PROP_OPEN, open ? 1 : 0), 10);
    world_mark_render_dirty(w, x, ly, z, x, y, z);
    int ev = b->material == &MAT_IRON ? (open ? 1005 : 1011) : (open ? 1006 : 1012);
    world_play_event(w, NULL, ev, x, y, z, 0);
}

static int door_interact_exec(Entity *e, AITask *t) {
    if (!e->collidedHorizontally) return 0;
    Navigator *n = &e->lv->nav;
    Path *p = n->path;
    if (!p || path_is_finished(p) || !n->can_enter_doors) return 0;
    int lim = p->index + 2 < p->length ? p->index + 2 : p->length;
    for (int i = 0; i < lim; i++) {
        int x = p->pts[i].x, y = p->pts[i].y + 1, z = p->pts[i].z;
        t->bx = x; t->by = y; t->bz = z;
        if (entity_dist_sq_xyz(e, x, e->posY, z) > 2.25) continue;
        if (is_wood_door_block(e->world, x, y, z)) { t->timer3 = BS_ID(world_get_state(e->world, x, y, z)); return 1; }
    }
    t->bx = floor_i(e->posX); t->by = floor_i(e->posY) + 1; t->bz = floor_i(e->posZ);
    if (!is_wood_door_block(e->world, t->bx, t->by, t->bz)) return 0;
    t->timer3 = BS_ID(world_get_state(e->world, t->bx, t->by, t->bz));   /* audit: doorBlock (oak/spruce/... id) */
    return 1;
}
static int door_interact_cont(Entity *e, AITask *t) { (void)e; return !t->state; }
static void door_interact_start(Entity *e, AITask *t) {
    t->state = 0;
    t->fs1 = (float)((double)((float)t->bx + 0.5f) - e->posX);
    t->fs2 = (float)((double)((float)t->bz + 0.5f) - e->posZ);
}
static void door_interact_update(Entity *e, AITask *t) {
    float f2 = (float)((double)((float)t->bx + 0.5f) - e->posX);
    float f = (float)((double)((float)t->bz + 0.5f) - e->posZ);
    if (t->fs1 * f2 + t->fs2 * f < 0.0f) t->state = 1;
}

static int open_door_cont(Entity *e, AITask *t) { return t->b1 && t->timer > 0 && door_interact_cont(e, t); }
static void open_door_start(Entity *e, AITask *t) {
    /* audit: EntityAIOpenDoor.startExecuting does not call super.startExecuting(), so entityPositionX/Z stay 0 and
     * hasStoppedDoorInteraction stays false: the door is held open for the full 20 ticks (closeDoorTemporisation)
     * instead of being closed as soon as the villager has walked past it */
    t->state = 0;
    t->fs1 = 0.0f; t->fs2 = 0.0f;
    t->timer = 20;
    toggle_door(e->world, t->bx, t->by, t->bz, 1);
}
static void open_door_reset(Entity *e, AITask *t) { if (t->b1) toggle_door(e->world, t->bx, t->by, t->bz, 0); }
static void open_door_update(Entity *e, AITask *t) { t->timer--; door_interact_update(e, t); }
const AITaskClass AI_OPEN_DOOR = {"OpenDoor", 0, door_interact_exec, open_door_cont, NULL, open_door_start, open_door_reset, open_door_update};

static int break_door_exec(Entity *e, AITask *t) {
    if (!door_interact_exec(e, t)) return 0;
    if (!gamerule_bool(e->world, "mobGriefing", 1)) return 0;
    return !door_is_open(e->world, t->bx, t->by, t->bz);
}
static void break_door_start(Entity *e, AITask *t) { door_interact_start(e, t); t->timer = 0; t->timer2 = -1; }
/* EntityAIBreakDoor.resetTask: clear the cracks */
static void break_door_reset(Entity *e, AITask *t) { world_send_block_break_progress(e->world, e->id, t->bx, t->by, t->bz, -1); }
static int break_door_cont(Entity *e, AITask *t) {
    /* audit: Entity.getDistanceSq(BlockPos) measures to the block's corner (no +0.5) */
    double d = entity_dist_sq_xyz(e, (double)t->bx, (double)t->by, (double)t->bz);
    if (t->timer > 240) return 0;
    if (door_is_open(e->world, t->bx, t->by, t->bz)) return 0;
    return d < 4.0;
}
static void break_door_update(Entity *e, AITask *t) {
    door_interact_update(e, t);
    World *w = e->world;
    if (jr_next_int_n(RNG(e), 20) == 0) world_play_event(w, NULL, 1019, t->bx, t->by, t->bz, 0);
    t->timer++;
    int n = (int)((float)t->timer / 240.0f * 10.0f);
    if (n != t->timer2) {
        world_send_block_break_progress(w, e->id, t->bx, t->by, t->bz, n);   /* the door's cracks (render_entities.c) */
        t->timer2 = n;
    }
    if (t->timer == 240 && w->info.difficulty == 3) {
        world_set_air(w, t->bx, t->by, t->bz);
        world_play_event(w, NULL, 1021, t->bx, t->by, t->bz, 0);
        world_play_event(w, NULL, 2001, t->bx, t->by, t->bz, t->timer3 ? t->timer3 : ID_WOODEN_DOOR);   /* audit: getIdFromBlock(doorBlock) */
    }
}
const AITaskClass AI_BREAK_DOOR = {"BreakDoor", 0, break_door_exec, break_door_cont, NULL, break_door_start, break_door_reset, break_door_update};

/* ------------------------------------------------------------------ village tasks */
static int restrict_door_exec(Entity *e, AITask *t) {
    World *w = e->world;
    if (world_is_daytime(w)) return 0;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    Village *v = village_nearest(w, x, y, z, 16);
    if (!v) return 0;
    VillageDoor *d = village_nearest_door(v, x, y, z);
    if (!d) return 0;
    t->path = NULL;
    t->x = (double)(intptr_t)0;
    t->target2 = NULL;
    t->bx = d->x; t->by = d->y; t->bz = d->z;
    t->fs1 = (float)d->ix; t->fs2 = (float)d->iz; t->timer = d->iy;
    t->state = (int)(intptr_t)0;
    t->tx = (double)(uintptr_t)d;   /* door pointer (doors are never freed while the world lives) */
    double dd = (double)((d->ix - x) * (d->ix - x) + (d->iy - y) * (d->iy - y) + (d->iz - z) * (d->iz - z));
    return dd < 2.25;
}
static VillageDoor *task_door(AITask *t) { return (VillageDoor *)(uintptr_t)t->tx; }
static int restrict_door_cont(Entity *e, AITask *t) {
    if (world_is_daytime(e->world)) return 0;
    VillageDoor *d = task_door(t);
    return d && !d->detached && village_door_is_inside_side(d, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
}
static void restrict_door_start(Entity *e, AITask *t) { (void)t; e->lv->nav.can_open_doors = 0; e->lv->nav.can_enter_doors = 0; }
static void restrict_door_reset(Entity *e, AITask *t) { e->lv->nav.can_open_doors = 1; e->lv->nav.can_enter_doors = 1; t->tx = 0; }
static void restrict_door_update(Entity *e, AITask *t) { (void)e; VillageDoor *d = task_door(t); if (d) d->restriction++; }
const AITaskClass AI_RESTRICT_OPEN_DOOR = {"RestrictOpenDoor", 0, restrict_door_exec, restrict_door_cont, NULL, restrict_door_start, restrict_door_reset, restrict_door_update};

static int indoors_exec(Entity *e, AITask *t) {
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    /* audit: `isDaytime() && (!isRaining() || getBiome(pos).canRain()) || !hasSkyLight()` -> give up. isRaining() is
     * rain strength > 0.2; Biome.canRain() is !isSnowyBiome() && enableRain. So by day the task only runs while it
     * rains and the villager stands in a biome where it cannot rain (desert, savanna, mesa, snowy) - vanilla quirk. */
    const GenBiome *bio = biome_get(world_get_biome(w, x, z));
    int can_rain = bio && !bio->snow && bio->rain;
    if ((world_is_daytime(w) && (!((double)w->rain_strength > 0.2) || can_rain)) || !w->has_sky_light) return 0;
    if (jr_next_int_n(RNG(e), 50) != 0) return 0;
    if (t->state && entity_dist_sq_xyz(e, t->bx, e->posY, t->bz) < 4.0) return 0;
    Village *v = village_nearest(w, x, y, z, 14);
    if (!v) return 0;
    VillageDoor *d = village_door_info(v, w, x, y, z);
    t->tx = (double)(uintptr_t)d;
    return d != NULL;
}
static void indoors_start(Entity *e, AITask *t) {
    t->state = 0;
    VillageDoor *d = task_door(t);
    if (!d) return;
    /* audit: Entity.getDistanceSq(BlockPos) measures to the block corner (Vec3i.distanceSq, no +0.5) */
    if (entity_dist_sq_xyz(e, (double)d->ix, (double)d->iy, (double)d->iz) > 256.0) {
        Vec3d v;
        if (rpg_towards(e, 14, 3, v3d((double)d->ix + 0.5, d->iy, (double)d->iz + 0.5), &v)) nav_try_move_to_xyz(e, v.x, v.y, v.z, 1.0);
    } else {
        nav_try_move_to_xyz(e, (double)d->ix + 0.5, d->iy, (double)d->iz + 0.5, 1.0);
    }
}
static void indoors_reset(Entity *e, AITask *t) {
    (void)e;
    VillageDoor *d = task_door(t);
    if (d) { t->bx = d->ix; t->bz = d->iz; t->state = 1; }
    t->tx = 0;
}
const AITaskClass AI_MOVE_INDOORS = {"MoveIndoors", 1, indoors_exec, nav_continue, NULL, indoors_start, indoors_reset, NULL};

/* doorList entry: a hash of the door block position (unsigned arithmetic, no overflow) */
static int mtv_door_key(const VillageDoor *d) {
    return (int)(((unsigned)d->x * 73856093u) ^ ((unsigned)d->y * 19349663u) ^ ((unsigned)d->z * 83492791u));
}
static int mtv_exec(Entity *e, AITask *t) {
    World *w = e->world;
    /* audit: resizeDoorList - the list of visited doors grows in resetTask and loses its oldest entry here once it
     * holds more than 15 (so at most 16 entries) */
    if (t->item_count > 15) { memmove(&t->items[0], &t->items[1], sizeof(int) * (size_t)(t->item_count - 1)); t->item_count--; }
    if (t->b1 && world_is_daytime(w)) return 0;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    Village *v = village_nearest(w, x, y, z, 0);
    if (!v) return 0;
    /* findNearestDoor excluding the doors in doorList (items[]) */
    VillageDoor *best = NULL;
    int bd = 0x7fffffff;
    for (int i = 0; i < v->door_count; i++) {
        VillageDoor *d = v->doors[i];
        int dist = village_door_dist_sq(d, x, y, z);
        if (dist >= bd) continue;
        int visited = 0, key = mtv_door_key(d);
        for (int k = 0; k < t->item_count; k++) if (t->items[k] == key) visited = 1;
        if (visited) continue;
        best = d; bd = dist;
    }
    if (!best) return 0;
    t->tx = (double)(uintptr_t)best;
    Navigator *n = &e->lv->nav;
    /* audit: vanilla saves getEnterDoors() and restores it with setBreakDoors(bl), so afterwards canOpenDoors takes
     * the enterDoors value (a vanilla quirk kept as is) */
    int od = n->can_enter_doors;
    n->can_open_doors = 0;
    path_free(t->path);
    t->path = nav_path_to_pos(e, best->x, best->y, best->z);
    n->can_open_doors = od;
    if (t->path) return 1;
    Vec3d vv;
    if (!rpg_towards(e, 10, 7, v3d(best->x, best->y, best->z), &vv)) return 0;
    n->can_open_doors = 0;
    t->path = nav_path_to_xyz(e, vv.x, vv.y, vv.z);
    n->can_open_doors = od;
    return t->path != NULL;
}
static int mtv_cont(Entity *e, AITask *t) {
    if (nav_no_path(e)) return 0;
    VillageDoor *d = task_door(t);
    if (!d) return 0;
    float f = e->width + 4.0f;
    /* audit: Entity.getDistanceSq(BlockPos) measures to the block corner (no +0.5) */
    return entity_dist_sq_xyz(e, (double)d->x, (double)d->y, (double)d->z) > (double)(f * f);
}
static void mtv_start(Entity *e, AITask *t) { nav_set_path(e, t->path, t->speed); t->path = NULL; }
static void mtv_reset(Entity *e, AITask *t) {
    VillageDoor *d = task_door(t);
    if (d && (nav_no_path(e) || entity_dist_sq_xyz(e, (double)d->x, (double)d->y, (double)d->z) < 16.0)) {
        int cap = (int)(sizeof t->items / sizeof t->items[0]);
        if (t->item_count >= cap) { memmove(&t->items[0], &t->items[1], sizeof(int) * (size_t)(cap - 1)); t->item_count = cap - 1; }
        t->items[t->item_count++] = mtv_door_key(d);
    }
}
const AITaskClass AI_MOVE_THROUGH_VILLAGE = {"MoveThroughVillage", 1, mtv_exec, mtv_cont, NULL, mtv_start, mtv_reset, NULL};

/* ------------------------------------------------------------------ creeper swell */
static int swell_exec(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    return creeper_state(e) > 0 || (tg && entity_dist_sq(e, tg) < 9.0);
}
static void swell_start(Entity *e, AITask *t) { nav_clear(e); t->target = living_attack_target(e); }
static void swell_reset(Entity *e, AITask *t) { (void)e; t->target = NULL; }
static void swell_update(Entity *e, AITask *t) {
    if (!t->target || entity_dist_sq(e, t->target) > 49.0 || !living_can_see(e, t->target)) { creeper_set_state(e, -1); return; }
    creeper_set_state(e, 1);
}
const AITaskClass AI_CREEPER_SWELL = {"CreeperSwell", 1, swell_exec, NULL, NULL, swell_start, swell_reset, swell_update};

/* ------------------------------------------------------------------ ocelot attack / sit */
static int oa_exec(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg) return 0;
    t->target = tg;
    return 1;
}
static int oa_cont(Entity *e, AITask *t) {
    if (!t->target || !entity_is_alive(t->target)) return 0;
    if (entity_dist_sq(e, t->target) > 225.0) return 0;
    return !nav_no_path(e) || oa_exec(e, t);
}
static void oa_reset(Entity *e, AITask *t) { t->target = NULL; nav_clear(e); }
static void oa_update(Entity *e, AITask *t) {
    Entity *tg = t->target;
    living_look_at_entity(e, tg, 30.0f, 30.0f);
    double d = e->width * 2.0f * (e->width * 2.0f);
    double d2 = entity_dist_sq_xyz(e, tg->posX, tg->bb.minY, tg->posZ);
    double speed = 0.8;
    if (d2 > d && d2 < 16.0) speed = 1.33;
    else if (d2 < 225.0) speed = 0.6;
    nav_try_move_to_entity(e, tg, speed);
    t->timer = t->timer - 1 > 0 ? t->timer - 1 : 0;
    if (d2 > d || t->timer > 0) return;
    t->timer = 20;
    entity_vt(e)->attack_entity_as_mob(e, tg);
}
const AITaskClass AI_OCELOT_ATTACK = {"OcelotAttack", 3, oa_exec, oa_cont, NULL, NULL, oa_reset, oa_update};

/* EntityAIMoveToBlock base */
typedef int (*MoveToPred)(Entity *e, AITask *t, int x, int y, int z);
static int mtb_search(Entity *e, AITask *t, int len, MoveToPred pred) {
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    for (int k = 0; k <= 1; k = k > 0 ? -k : 1 - k) {
        for (int i = 0; i < len; i++) {
            for (int j = 0; j <= i; j = j > 0 ? -j : 1 - j) {
                for (int l = j < i && j > -i ? i : 0; l <= i; l = l > 0 ? -l : 1 - l) {
                    int x = bx + j, y = by + k - 1, z = bz + l;
                    if (living_is_within_home(e, x, y, z) && pred(e, t, x, y, z)) { t->bx = x; t->by = y; t->bz = z; return 1; }
                }
            }
        }
        if (k < 0) break;
    }
    return 0;
}

static int ocelot_sit_pred(Entity *e, AITask *t, int x, int y, int z) {
    (void)t;
    World *w = e->world;
    if (!world_is_air(w, x, y + 1, z)) return 0;
    BState s = world_get_state(w, x, y, z);
    int id = BS_ID(s);
    if (id == ID_CHEST) return tile_chest_viewers(w, x, y, z) < 1;   /* audit: TileEntityChest.numPlayersUsing < 1 */
    if (id == ID_LIT_FURNACE) return 1;
    if (id == ID_BED && bs_get(s, &PROP_BED_PART) != 0) return 1;
    return 0;
}
static int os_exec(Entity *e, AITask *t) {
    if (!(e->lv->tamed && !e->lv->sitting)) return 0;
    if (t->timer2 > 0) { t->timer2--; return 0; }
    t->timer2 = 200 + jr_next_int_n(RNG(e), 200);
    return mtb_search(e, t, 8, ocelot_sit_pred);
}
static int os_cont(Entity *e, AITask *t) { return t->timer >= -t->timer3 && t->timer <= 1200 && ocelot_sit_pred(e, t, t->bx, t->by, t->bz); }
static void os_start(Entity *e, AITask *t) {
    nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    t->timer = 0;
    t->timer3 = jr_next_int_n(RNG(e), jr_next_int_n(RNG(e), 1200) + 1200) + 1200;
    e->lv->ai_sit_flag = 0;
}
static void os_reset(Entity *e, AITask *t) { (void)t; e->lv->sitting = 0; }
static void os_update(Entity *e, AITask *t) {
    if (entity_dist_sq_xyz(e, t->bx + 0.5, t->by + 1.5, t->bz + 0.5) > 1.0) {
        t->state = 0;
        if (++t->timer % 40 == 0) nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    } else {
        t->state = 1;
        t->timer--;
    }
    e->lv->ai_sit_flag = 0;
    if (!t->state) e->lv->sitting = 0;
    else if (!e->lv->sitting) e->lv->sitting = 1;
}
const AITaskClass AI_OCELOT_SIT = {"OcelotSit", 5, os_exec, os_cont, NULL, os_start, os_reset, os_update};

/* ------------------------------------------------------------------ iron golem / villager tasks */
static int lav_exec(Entity *e, AITask *t) {
    if (!world_is_daytime(e->world)) return 0;
    if (jr_next_int_n(RNG(e), 8000) != 0) return 0;
    t->target = nearest_in_aabb(e, "villager", aabb_grow(e->bb, 6.0, 2.0, 6.0));
    return t->target != NULL;
}
static int lav_cont(Entity *e, AITask *t) { (void)e; return t->timer > 0; }
static void lav_start(Entity *e, AITask *t) { t->timer = 400; golem_set_holding_rose(e, 1); }
static void lav_reset(Entity *e, AITask *t) { golem_set_holding_rose(e, 0); t->target = NULL; }
static void lav_update(Entity *e, AITask *t) { if (t->target) living_look_at_entity(e, t->target, 30.0f, 30.0f); t->timer--; }
const AITaskClass AI_LOOK_AT_VILLAGER = {"LookAtVillager", 3, lav_exec, lav_cont, NULL, lav_start, lav_reset, lav_update};

static int dv_exec(Entity *e, AITask *t) {
    t->b1 = 0; t->b2 = 1;   /* audit: super(golem, false, true) - no sight check, nearbyOnly (canEasilyReach) */
    Village *v = golem_village(e);
    if (!v) return 0;
    t->target2 = village_nearest_aggressor(v, e);
    if (t->target2 && entity_is_type(t->target2, "creeper")) return 0;
    if (task_is_suitable(e, t, t->target2, 0)) return 1;
    if (jr_next_int_n(RNG(e), 20) == 0) {
        /* Village.getNearestTargetPlayer: the closest player whose reputation in this village is <= -15 */
        t->target2 = village_nearest_target_player(v, e);
        return task_is_suitable(e, t, t->target2, 0);
    }
    return 0;
}
static void dv_start(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, t->target2); target_start(e, t); }
const AITaskClass AI_DEFEND_VILLAGE = {"DefendVillage", 1, dv_exec, target_should_continue, NULL, dv_start, target_reset, NULL};

static int golem_rose_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "villager_golem") && golem_hold_rose_tick(o) > 0; }
static int fg_exec(Entity *e, AITask *t) {
    if (ageable_growing_age(e) >= 0) return 0;
    if (!world_is_daytime(e->world)) return 0;
    Entity *list[8];
    int n = world_entities_in_aabb(e->world, e, aabb_grow(e->bb, 6.0, 2.0, 6.0), golem_rose_filter, NULL, list, 8);
    t->target = n > 0 ? list[0] : NULL;
    return t->target != NULL;
}
static int fg_cont(Entity *e, AITask *t) { (void)e; return t->target && golem_hold_rose_tick(t->target) > 0; }
static void fg_start(Entity *e, AITask *t) { t->timer = jr_next_int_n(RNG(e), 320); t->state = 0; nav_clear(t->target); }
static void fg_reset(Entity *e, AITask *t) { t->target = NULL; nav_clear(e); }
static void fg_update(Entity *e, AITask *t) {
    living_look_at_entity(e, t->target, 30.0f, 30.0f);
    if (golem_hold_rose_tick(t->target) == t->timer) { nav_try_move_to_entity(e, t->target, 0.5); t->state = 1; }
    if (t->state && entity_dist_sq(e, t->target) < 4.0) { golem_set_holding_rose(t->target, 0); nav_clear(e); }
}
const AITaskClass AI_FOLLOW_GOLEM = {"FollowGolem", 3, fg_exec, fg_cont, NULL, fg_start, fg_reset, fg_update};

static int play_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "villager"); }
static int play_exec(Entity *e, AITask *t) {
    if (ageable_growing_age(e) >= 0) return 0;
    if (jr_next_int_n(RNG(e), 400) != 0) return 0;
    Entity *local[64], **list;
    int n;
    list = living_query_all(e->world, NULL, aabb_grow(e->bb, 6.0, 3.0, 6.0), play_filter, NULL, local, 64, &n);
    double bd = 1.7976931348623157E308;
    t->target = NULL;
    for (int i = 0; i < n; i++) {
        Entity *v = list[i];
        if (v == e || villager_is_playing(v) || ageable_growing_age(v) >= 0) continue;
        double d = entity_dist_sq(v, e);
        if (d > bd) continue;
        bd = d; t->target = v;
    }
    if (list != local) free(list);
    Vec3d vv;
    return t->target != NULL || rpg_find_random_target(e, 16, 3, &vv);
}
static int play_cont(Entity *e, AITask *t) { (void)e; return t->timer > 0; }
static void play_start(Entity *e, AITask *t) { if (t->target) villager_set_playing(e, 1); t->timer = 1000; }
static void play_reset(Entity *e, AITask *t) { villager_set_playing(e, 0); t->target = NULL; }
static void play_update(Entity *e, AITask *t) {
    t->timer--;
    if (t->target) {
        if (entity_dist_sq(e, t->target) > 4.0) nav_try_move_to_entity(e, t->target, t->speed);
    } else if (nav_no_path(e)) {
        Vec3d v;
        if (!rpg_find_random_target(e, 16, 3, &v)) return;
        nav_try_move_to_xyz(e, v.x, v.y, v.z, t->speed);
    }
}
const AITaskClass AI_PLAY = {"Play", 1, play_exec, play_cont, NULL, play_start, play_reset, play_update};

static int vm_doors_ok(Village *v) {
    if (!village_is_mating_season(v)) return 0;
    int n = (int)((double)v->door_count * 0.35);
    return v->num_villagers < n;
}
static int vm_exec(Entity *e, AITask *t) {
    if (ageable_growing_age(e) != 0) return 0;
    if (jr_next_int_n(RNG(e), 500) != 0) return 0;
    Village *v = village_nearest(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
    if (!v) return 0;
    t->tx = (double)v->id;   /* the task's village, by id (NULL once removed: it had no doors left) */
    if (!vm_doors_ok(v) || !villager_willing_to_mate(e, 1)) return 0;
    Entity *m = nearest_in_aabb(e, "villager", aabb_grow(e->bb, 8.0, 3.0, 8.0));
    if (!m) return 0;
    t->target = m;
    return ageable_growing_age(m) == 0 && villager_willing_to_mate(m, 1);
}
static void vm_start(Entity *e, AITask *t) { t->timer = 300; villager_set_mating(e, 1); }
static void vm_reset(Entity *e, AITask *t) { t->tx = 0; t->target = NULL; villager_set_mating(e, 0); }
static int vm_cont(Entity *e, AITask *t) {
    Village *v = village_by_id(e->world, (int)t->tx);
    return t->timer >= 0 && v && vm_doors_ok(v) && ageable_growing_age(e) == 0 && villager_willing_to_mate(e, 0);
}
static void vm_update(Entity *e, AITask *t) {
    t->timer--;
    if (!t->target) return;
    living_look_at_entity(e, t->target, 10.0f, 30.0f);
    if (entity_dist_sq(e, t->target) > 2.25) nav_try_move_to_entity(e, t->target, 0.25);
    else if (t->timer == 0 && villager_is_mating(t->target)) {
        Entity *child = villager_create_child(e, t->target);
        ageable_set_growing_age(t->target, 6000);
        ageable_set_growing_age(e, 6000);
        villager_set_willing(t->target, 0);
        villager_set_willing(e, 0);
        /* Forge's EntityAIVillagerMate.giveBirth: BabyEntitySpawnEvent, cancelled or left with no child: none */
        Entity *made = child;
        int spawned = 0;
        int go = mods_event_baby_spawn(e, t->target, &child, &spawned);
        if (made && child != made) entity_free(made);
        if (!go && spawned && child) { entity_set_dead(child); child = NULL; }
        if (go && child) {
            if (!spawned) {
                ageable_set_growing_age(child, -24000);
                entity_set_location_and_angles(child, e->posX, e->posY, e->posZ, 0.0f, 0.0f);
                world_add_entity(e->world, child);
            }
            world_set_entity_state(child, 12);
        } else if (made && child == made) entity_free(made);
    }
    if (jr_next_int_n(RNG(e), 35) == 0) world_set_entity_state(e, 12);
}
const AITaskClass AI_VILLAGER_MATE = {"VillagerMate", 3, vm_exec, vm_cont, NULL, vm_start, vm_reset, vm_update};

/* EntityAIHarvestFarmland */
static int crop_max_age(BState s) {
    int id = BS_ID(s);
    if (id == ID_WHEAT || id == ID_CARROTS || id == ID_POTATOES) return bs_get(s, &PROP_AGE7) >= 7;
    if (id == ID_BEETROOTS) return bs_get(s, &PROP_AGE3) >= 3;
    return 0;
}
static int is_crop(int id) { return id == ID_WHEAT || id == ID_CARROTS || id == ID_POTATOES || id == ID_BEETROOTS; }
static int hf_pred(Entity *e, AITask *t, int x, int y, int z) {
    World *w = e->world;
    if (BS_ID(world_get_state(w, x, y, z)) != ID_FARMLAND) return 0;
    BState up = world_get_state(w, x, y + 1, z);
    if (is_crop(BS_ID(up)) && crop_max_age(up) && t->b1 && (t->state == 0 || t->state < 0)) { t->state = 0; return 1; }
    if (blk_material(up) == &MAT_AIR && t->b2 && (t->state == 1 || t->state < 0)) { t->state = 1; return 1; }
    return 0;
}
static int hf_exec(Entity *e, AITask *t) {
    if (t->timer2 <= 0) {
        if (!gamerule_bool(e->world, "mobGriefing", 1)) return 0;
        t->state = -1;
        t->b2 = villager_has_farm_item(e);
        t->b1 = villager_wants_more_food(e);
    }
    if (t->timer2 > 0) { t->timer2--; return 0; }
    t->timer2 = 200 + jr_next_int_n(RNG(e), 200);
    return mtb_search(e, t, 16, hf_pred);
}
static int hf_cont(Entity *e, AITask *t) { return t->state >= 0 && t->timer >= -t->timer3 && t->timer <= 1200 && hf_pred(e, t, t->bx, t->by, t->bz); }
static void hf_start(Entity *e, AITask *t) {
    nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    t->timer = 0;
    t->timer3 = jr_next_int_n(RNG(e), jr_next_int_n(RNG(e), 1200) + 1200) + 1200;
}
static void hf_update(Entity *e, AITask *t) {
    int above;
    if (entity_dist_sq_xyz(e, t->bx + 0.5, t->by + 1.5, t->bz + 0.5) > 1.0) {
        above = 0;
        if (++t->timer % 40 == 0) nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    } else {
        above = 1;
        t->timer--;
    }
    living_look_at(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, 10.0f, 40.0f);
    if (!above) return;
    World *w = e->world;
    int x = t->bx, y = t->by + 1, z = t->bz;
    BState s = world_get_state(w, x, y, z);
    if (t->state == 0 && is_crop(BS_ID(s)) && crop_max_age(s)) {
        world_destroy_block(w, x, y, z, 1);
    } else if (t->state == 1 && blk_material(s) == &MAT_AIR) {
        int n;
        ItemStack *inv = villager_inventory(e, &n);
        for (int i = 0; i < n; i++) {
            ItemStack *st = &inv[i];
            if (stack_empty(st)) continue;
            int block = st->id == 295 ? ID_WHEAT : st->id == 392 ? ID_POTATOES : st->id == 391 ? ID_CARROTS : st->id == 435 ? ID_BEETROOTS : 0;
            if (!block) continue;
            world_set_state(w, x, y, z, block_by_id(block)->default_state, 3);
            st->count--;
            if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
            break;
        }
    }
    t->state = -1;
    t->timer2 = 10;
}
const AITaskClass AI_HARVEST_FARMLAND = {"HarvestFarmland", 5, hf_exec, hf_cont, NULL, hf_start, NULL, hf_update};

static int tp_exec(Entity *e, AITask *t) {
    (void)t;
    if (!entity_is_alive(e) || e->inWater || !e->onGround || e->velocity_changed) return 0;
    Entity *c = villager_customer(e);
    if (!c) return 0;
    return entity_dist_sq(e, c) <= 16.0;
}
static void tp_start(Entity *e, AITask *t) { (void)t; nav_clear(e); }
static void tp_reset(Entity *e, AITask *t) { (void)t; villager_set_customer(e, NULL); }
const AITaskClass AI_TRADE_PLAYER = {"TradePlayer", 5, tp_exec, NULL, NULL, tp_start, tp_reset, NULL};

static int latp_exec(Entity *e, AITask *t) {
    Entity *c = villager_customer(e);
    if (c) { t->target = c; t->f1 = 8.0f; return 1; }
    return 0;
}
const AITaskClass AI_LOOK_AT_TRADE_PLAYER = {"LookAtTradePlayer", 2, latp_exec, watch_cont, NULL, watch_start, watch_reset, watch_update};

static void vi_start(Entity *e, AITask *t) {
    watch_start(e, t);
    t->timer2 = villager_can_abandon_items(e) && t->target && entity_is_type(t->target, "villager") && villager_wants_more_food(t->target) ? 10 : 0;
}
static void vi_update(Entity *e, AITask *t) {
    watch_update(e, t);
    if (t->timer2 <= 0) return;
    if (--t->timer2 != 0) return;
    int n;
    ItemStack *inv = villager_inventory(e, &n);
    for (int i = 0; i < n; i++) {
        ItemStack *st = &inv[i];
        ItemStack out = {0};
        if (!stack_empty(st)) {
            int id = st->id;
            if ((id == 297 || id == 392 || id == 391 || id == 434) && st->count > 3) {
                int k = st->count / 2;
                st->count -= k;
                out = stack_make(id, k, st->damage);
            } else if (id == 296 && st->count > 5) {
                int k = st->count / 2 / 3 * 3;
                st->count -= k;
                out = stack_make(297, k / 3, 0);
            }
            if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        }
        if (stack_empty(&out)) continue;
        Entity *it = entity_spawn_item(e->world, e->posX, e->posY - (double)0.3f + entity_get_eye_height(e), e->posZ, out);
        float yaw = e->rotationYawHead * RAD, pitch = e->rotationPitch * RAD;
        it->motionX = -mh_sin(yaw) * mh_cos(pitch) * 0.3f;
        it->motionZ = mh_cos(yaw) * mh_cos(pitch) * 0.3f;
        it->motionY = -mh_sin(pitch) * 0.3f + 0.1f;
        it->pickupDelay = 10;
        break;
    }
}
const AITaskClass AI_VILLAGER_INTERACT = {"VillagerInteract", 3, watch_exec, watch_cont, NULL, vi_start, watch_reset, vi_update};

/* ------------------------------------------------------------------ horses */
static int rac_exec(Entity *e, AITask *t) {
    if (horse_is_tame(e) || e->passenger_count == 0) return 0;
    Vec3d v;
    if (!rpg_find_random_target(e, 5, 4, &v)) return 0;
    t->x = v.x; t->y = v.y; t->z = v.z;
    return 1;
}
static int rac_cont(Entity *e, AITask *t) { (void)t; return !horse_is_tame(e) && !nav_no_path(e) && e->passenger_count > 0; }
static void rac_update(Entity *e, AITask *t) {
    (void)t;
    if (horse_is_tame(e) || jr_next_int_n(RNG(e), 50) != 0) return;
    Entity *p = e->passenger_count ? e->passengers[0] : NULL;
    if (!p) return;
    if (is_player(p)) {
        int temper = horse_temper(e), max = horse_max_temper(e);
        if (max > 0 && jr_next_int_n(RNG(e), max) < temper) { horse_set_tamed_by(e, p); return; }
        horse_increase_temper(e, 5);
    }
    entity_remove_passengers(e);
    horse_make_mad(e);
    world_set_entity_state(e, 6);
}
const AITaskClass AI_RUN_AROUND_LIKE_CRAZY = {"RunAroundLikeCrazy", 1, rac_exec, rac_cont, NULL, wander_start, NULL, rac_update};

static int sr_exec(Entity *e, AITask *t) { (void)t; return world_is_any_player_within(e->world, e->posX, e->posY, e->posZ, 10.0); }

/* AbstractHorse.setHorseTamed(true). audit: the tame flag lives in the horse STATUS byte (horse_is_tame), not only in
 * lv->tamed; "horse.tame" is mobs_passive2.c's hook (horse_set_int), which sets it. */
static void sr_set_tamed(Entity *h) {
    entity_set_int(h, "horse.tame", 1);
    h->lv->tamed = 1;
}

/* EntityAISkeletonRiders.createSkeleton: new entity, onInitialSpawn(difficulty of the trap horse's block), placed on
 * the horse, 60 hurt-resistant ticks, persistent, iron helmet if bare-headed, then the main hand and head items get
 * addRandomEnchantment(rng, stack, (int)(5 + clamped * rng.nextInt(18)), false) from the skeleton's own RNG. */
static Entity *sr_create_skeleton(World *w, float clamped, Entity *horse) {
    Entity *sk = entity_create_by_name(w, "skeleton");
    if (!sk) return NULL;
    const EntityVT *vt = entity_vt(sk);
    if (vt->on_initial_spawn) vt->on_initial_spawn(sk, clamped); else living_on_initial_spawn(sk, clamped);
    entity_set_position(sk, horse->posX, horse->posY, horse->posZ);
    sk->hurtResistantTime = 60;
    living_enable_persistence(sk);
    if (stack_empty(living_slot(sk, EQ_HEAD))) living_set_slot(sk, EQ_HEAD, stack_make(306, 1, 0));
    for (int k = 0; k < 2; k++) {
        int slot = k == 0 ? EQ_MAINHAND : EQ_HEAD;
        int level = (int)(5.0f + clamped * (float)jr_next_int_n(&sk->rand, 18));
        ItemStack cur = stack_copy(living_slot(sk, slot));
        living_set_slot(sk, slot, ench_add_random(&sk->rand, cur, level, 0));
    }
    world_add_entity(w, sk);
    return sk;
}

static void sr_update(Entity *e, AITask *t) {
    (void)t;
    World *w = e->world;
    float clamped = difficulty_clamped_at(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
    skeleton_horse_set_trap(e, 0);
    sr_set_tamed(e);
    ageable_set_growing_age(e, 0);
    world_spawn_lightning(w, e->posX, e->posY, e->posZ, 1);
    Entity *sk = sr_create_skeleton(w, clamped, e);
    if (sk) entity_start_riding(sk, e, 0);
    for (int i = 0; i < 3; i++) {
        /* createHorse */
        Entity *h = entity_create_by_name(w, "skeleton_horse");
        if (!h) continue;
        const EntityVT *hvt = entity_vt(h);
        if (hvt->on_initial_spawn) hvt->on_initial_spawn(h, clamped); else living_on_initial_spawn(h, clamped);
        entity_set_position(h, e->posX, e->posY, e->posZ);
        h->hurtResistantTime = 60;
        living_enable_persistence(h);
        sr_set_tamed(h);
        ageable_set_growing_age(h, 0);
        world_add_entity(w, h);
        Entity *s2 = sr_create_skeleton(w, clamped, h);
        if (s2) entity_start_riding(s2, h, 0);
        /* audit: Java evaluates the x gaussian before the z one (C argument order is unspecified) */
        double vx = jr_next_gaussian(RNG(e)) * 0.5;
        double vz = jr_next_gaussian(RNG(e)) * 0.5;
        entity_add_velocity(h, vx, 0.0, vz);
    }
}
const AITaskClass AI_SKELETON_RIDERS = {"SkeletonRiders", 0, sr_exec, NULL, NULL, NULL, NULL, sr_update};

/* ------------------------------------------------------------------ follow mob (parrots) */
static int follow_filter(Entity *o, void *ctx) { Entity *self = ctx; return o->lv && o->lv->is_mob && o->type != self->type && !o->invisible; }
static int follow_exec(Entity *e, AITask *t) {
    Entity *list[16];
    int n = world_entities_in_aabb(e->world, e, aabb_grow(e->bb, t->f2, t->f2, t->f2), follow_filter, e, list, 16);
    if (n <= 0) return 0;
    t->target = list[0];
    return 1;
}
static int follow_cont(Entity *e, AITask *t) { return t->target && !nav_no_path(e) && entity_dist_sq(e, t->target) > (double)(t->f1 * t->f1); }
static void follow_start(Entity *e, AITask *t) { t->timer = 0; t->fs1 = path_priority(e, PNT_WATER); set_path_priority(e, PNT_WATER, 0.0f); }
static void follow_reset(Entity *e, AITask *t) { t->target = NULL; nav_clear(e); set_path_priority(e, PNT_WATER, t->fs1); }
static void follow_update(Entity *e, AITask *t) {
    if (!t->target || e->lv->leashed) return;
    const EntityVT *vt = entity_vt(e);
    living_look_at_entity(e, t->target, 10.0f, (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    if (--t->timer > 0) return;
    t->timer = 10;
    double dx = e->posX - t->target->posX, dy = e->posY - t->target->posY, dz = e->posZ - t->target->posZ;
    double d = dx * dx + dy * dy + dz * dz;
    if (d <= (double)(t->f1 * t->f1)) {
        nav_clear(e);
        Living *tl = t->target->lv;
        if (d <= (double)t->f1 || (tl && tl->look.x == e->posX && tl->look.y == e->posY && tl->look.z == e->posZ)) {
            double ex = t->target->posX - e->posX, ez = t->target->posZ - e->posZ;
            nav_try_move_to_xyz(e, e->posX - ex, e->posY, e->posZ - ez, t->speed);
        }
        return;
    }
    nav_try_move_to_entity(e, t->target, t->speed);
}
const AITaskClass AI_FOLLOW = {"Follow", 3, follow_exec, follow_cont, NULL, follow_start, follow_reset, follow_update};

static int loos_exec(Entity *e, AITask *t) {
    (void)t;
    Entity *owner = tameable_owner(e);
    int ok = owner && !is_spectator(owner) && !(PL(owner) && PL(owner)->is_flying) && !owner->inWater;
    return !e->lv->sitting && ok && parrot_can_sit_on_shoulder(e);
}
static int loos_interruptible(Entity *e, AITask *t) { (void)e; return !t->state; }
static void loos_start(Entity *e, AITask *t) { t->target = tameable_owner(e); t->state = 0; }
static void loos_update(Entity *e, AITask *t) {
    if (t->state || e->lv->sitting || e->lv->leashed || !t->target) return;
    if (aabb_intersects(e->bb, t->target->bb)) t->state = parrot_set_on_shoulder(e, t->target);
}
const AITaskClass AI_LAND_ON_OWNERS_SHOULDER = {"LandOnOwnersShoulder", 0, loos_exec, NULL, loos_interruptible, loos_start, NULL, loos_update};

/* ------------------------------------------------------------------ llama caravan */
static int caravan_leashed(Entity *l, int depth) {
    if (depth > 8) return 0;
    if (!llama_in_caravan(l)) return 0;
    Entity *h = llama_caravan_head(l);
    if (!h) return 0;
    if (h->lv && h->lv->leashed) return 1;
    return caravan_leashed(h, depth + 1);
}
static int llama_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "llama"); }
static int lfc_exec(Entity *e, AITask *t) {
    (void)t;
    if (e->lv->leashed || llama_in_caravan(e)) return 0;
    Entity *local[64], **list;
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, 9.0, 4.0, 9.0), llama_filter, NULL, local, 64, &n);
    Entity *best = NULL;
    double bd = 1.7976931348623157E308;
    for (int i = 0; i < n; i++) {
        Entity *l = list[i];
        if (!llama_in_caravan(l) || llama_has_trail(l)) continue;
        double d = entity_dist_sq(e, l);
        if (d > bd) continue;
        bd = d; best = l;
    }
    if (!best) {
        for (int i = 0; i < n; i++) {
            Entity *l = list[i];
            if (!(l->lv && l->lv->leashed) || llama_has_trail(l)) continue;
            double d = entity_dist_sq(e, l);
            if (d > bd) continue;
            bd = d; best = l;
        }
    }
    if (list != local) free(list);
    if (!best || bd < 4.0) return 0;
    if (!(best->lv && best->lv->leashed) && !caravan_leashed(best, 1)) return 0;
    llama_join_caravan(e, best);
    return 1;
}
static int lfc_cont(Entity *e, AITask *t) {
    Entity *h = llama_caravan_head(e);
    if (!(llama_in_caravan(e) && h && entity_is_alive(h) && caravan_leashed(e, 0))) return 0;
    double d = entity_dist_sq(e, h);
    if (d > 676.0) {
        if (t->speed <= 3.0) { t->speed *= 1.2; t->timer = 40; return 1; }
        if (t->timer == 0) return 0;
    }
    if (t->timer > 0) t->timer--;
    return 1;
}
static void lfc_reset(Entity *e, AITask *t) { llama_leave_caravan(e); t->speed = 2.1; }
static void lfc_update(Entity *e, AITask *t) {
    if (!llama_in_caravan(e)) return;
    Entity *h = llama_caravan_head(e);
    if (!h) return;
    double d = (double)entity_distance_f(e, h);   /* audit: Entity.getDistance is float */
    Vec3d v = v3d(h->posX - e->posX, h->posY - e->posY, h->posZ - e->posZ);
    double len = (double)(float)v3d_len(v);          /* audit: Vec3d.normalize uses MathHelper.sqrt (float) */
    if (len < 1.0E-4) v = v3d(0, 0, 0); else v = v3d(v.x / len, v.y / len, v.z / len);
    v = v3d_scale(v, d - 2.0 > 0.0 ? d - 2.0 : 0.0);
    nav_try_move_to_xyz(e, e->posX + v.x, e->posY + v.y, e->posZ + v.z, t->speed);
}
const AITaskClass AI_LLAMA_FOLLOW_CARAVAN = {"LlamaFollowCaravan", 1, lfc_exec, lfc_cont, NULL, NULL, lfc_reset, lfc_update};

/* ------------------------------------------------------------------ the common task constructors (entity_internal.h) */
AITask *ai_watch_closest(Entity *e, int pri, const char *type, float dist) {
    AITask *t = ai_add(e, pri, &AI_WATCH_CLOSEST);
    t->type_name = type;
    t->f1 = dist;
    return t;
}

AITask *ai_wander_avoid_water(Entity *e, int pri, double speed) {
    AITask *t = ai_add(e, pri, &AI_WANDER);
    t->speed = speed;
    t->b1 = 1;
    return t;
}

AITask *ai_nearest_attackable_target(Entity *e, int pri, const char *type, int sight) {
    AITask *t = ai_add_target(e, pri, &AI_NEAREST_ATTACKABLE_TARGET);
    t->type_name = type;
    t->b1 = sight;
    return t;
}

AITask *ai_hurt_by_target(Entity *e, int pri, int help, const char *excluded) {
    AITask *t = ai_add_target(e, pri, &AI_HURT_BY_TARGET);
    t->i1 = help;
    t->type_name2 = excluded;
    return t;
}
