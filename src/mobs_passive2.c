/* mobs_passive2.c - AbstractHorse family (horse, donkey, mule, skeleton horse, zombie horse), EntityLlama, EntityParrot,
 * EntityBat, EntitySquid, EntityPolarBear, EntityVillager (professions, careers, trades), EntityIronGolem, EntitySnowman. */
#include "entity_internal.h"
#include "mods.h"   /* Forge's AnimalTameEvent / BabyEntitySpawnEvent (mods agent) */
#include "advancements.h"   /* advancements hooks */
#include "village.h"
#include "net.h"      /* CPacketEntityAction OPEN_INVENTORY */
#include "maps.h"     /* explorer maps (EntityVillager.TreasureMapForEmeralds) */
#include "gen.h"      /* World.findNearestStructure */
#include <time.h>
#define ID_HAY_BLOCK_ID 170

static JRandom *R(Entity *e) { return &e->rand; }
static ItemStack *held(Entity *player, int hand) { return living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND); }
static void shrink(Entity *player, ItemStack *st) {
    if (entity_is_creative(player)) return;
    st->count--;
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
}
static AITask *watch(Entity *e, int pri, const char *type, float dist) {
    AITask *t = ai_add(e, pri, &AI_WATCH_CLOSEST);
    t->type_name = type;
    t->f1 = dist;
    return t;
}
static AITask *wander_avoid(Entity *e, int pri, double speed) {
    AITask *t = ai_add(e, pri, &AI_WANDER);
    t->speed = speed;
    t->b1 = 1;
    return t;
}
static int item_id(const char *name) { const Item *it = item_by_name(name); return it ? it->id : 0; }
void player_open_container(Entity *e, World *w, int x, int y, int z, int kind);   /* glue.c */
const char *sound_type_step(SoundTypeId t);
float sound_type_volume(SoundTypeId t);
float sound_type_pitch(SoundTypeId t);

/* ================================================================== AbstractHorse */
enum { HT_HORSE, HT_DONKEY, HT_MULE, HT_ZOMBIE, HT_SKELETON, HT_LLAMA };
enum { HS_TAME = 2, HS_SADDLED = 4, HS_BRED = 8, HS_EATING = 16, HS_REARING = 32, HS_MOUTH = 64 };

typedef struct {
    int htype, status, temper, variant, chested;
    ItemStack items[17];         /* 0 saddle, 1 armor / carpet, 2.. chest */
    int eating_counter, open_mouth_counter, jump_rearing_counter, tail_counter, sprint_counter, gallop_time;
    int horse_jumping, allow_stand_sliding;
    float jump_power, head_lean, prev_head_lean, rearing, prev_rearing, mouth, prev_mouth;
    /* skeleton horse */
    int trap, trap_time;
    /* llama */
    int strength, did_spit, carpet_color;
    int caravan_head_id, caravan_tail_id;
} HorseData;

static HorseData *HD(const Entity *e) { return (HorseData *)e->data; }
static int hflag(const Entity *e, int f) { return (HD(e)->status & f) != 0; }
static void hset(Entity *e, int f, int on) { if (on) HD(e)->status |= f; else HD(e)->status &= ~f; if (f == HS_TAME) e->lv->tamed = on; }

int horse_is_tame(Entity *e) { return e->data && hflag(e, HS_TAME); }
int horse_temper(Entity *e) { return HD(e)->temper; }
int horse_max_temper(Entity *e) { return HD(e)->htype == HT_LLAMA ? 30 : 100; }
void horse_increase_temper(Entity *e, int n) { HD(e)->temper = clampi(HD(e)->temper + n, 0, horse_max_temper(e)); }

static int horse_is_child(const Entity *e) { return e->lv->growing_age < 0; }

static void horse_open_mouth(Entity *e) { HD(e)->open_mouth_counter = 1; hset(e, HS_MOUTH, 1); }
/* Entity.canPassengerSteer: a player controller steers (this world is its user's), anything else steers on the server.
 * audit: was false for mob riders, which froze the rearing counter of skeleton-trap horses. */
static int horse_passenger_steer(Entity *e) {
    Entity *c = e->passenger_count ? e->passengers[0] : NULL;
    return (c && c->kind == ENT_PLAYER) || !e->world->is_remote;
}
static void horse_set_rearing(Entity *e, int on) { if (on) hset(e, HS_EATING, 0); hset(e, HS_REARING, on); }
static void horse_make_rear(Entity *e) { if (horse_passenger_steer(e)) { HD(e)->jump_rearing_counter = 1; horse_set_rearing(e, 1); } }

static const char *horse_angry_sound(Entity *e) {
    horse_open_mouth(e);
    horse_make_rear(e);
    switch (HD(e)->htype) {
    case HT_HORSE: return "entity.horse.angry";
    case HT_DONKEY: case HT_MULE: return "entity.donkey.angry";
    case HT_LLAMA: return "entity.llama.angry";
    default: return NULL;
    }
}

void horse_make_mad(Entity *e) {
    if (HD(e)->htype != HT_LLAMA) horse_make_rear(e);
    const char *s = HD(e)->htype == HT_LLAMA ? "entity.llama.angry" : horse_angry_sound(e);
    if (s) entity_play_sound(e, s, entity_vt(e)->sound_volume(e), living_sound_pitch(e));
}

void horse_set_tamed_by(Entity *e, Entity *player) {
    entity_living(player);
    Living *lv = e->lv;
    lv->owner_most = player->uuid_most; lv->owner_least = player->uuid_least; lv->has_owner = 1;
    hset(e, HS_TAME, 1);
    world_set_entity_state(e, 7);
    adv_on_tamed(e, player);   /* advancements: tame_animal */
}

/* audit: the RNG calls are sequenced explicitly (C leaves the evaluation order of operands unspecified) */
static float modified_max_health(Entity *e) {
    int a = jr_next_int_n(R(e), 8), b = jr_next_int_n(R(e), 9);
    return 15.0f + (float)a + (float)b;
}
static double modified_jump(Entity *e) {
    double a = jr_next_double(R(e)) * 0.2, b = jr_next_double(R(e)) * 0.2, c = jr_next_double(R(e)) * 0.2;
    return (double)0.4f + a + b + c;
}
static double modified_speed(Entity *e) {
    double a = jr_next_double(R(e)) * 0.3, b = jr_next_double(R(e)) * 0.3, c = jr_next_double(R(e)) * 0.3;
    return ((double)0.45f + a + b + c) * 0.25;
}

/* ------------------------------------------------------------------ mob-specific AI task classes (audit)
 * Built on the shared classes of entity_ai.c where a vanilla subclass only overrides part of a task. */
double follow_range(Entity *e);   /* entity_ai.c: FOLLOW_RANGE value (16 when unregistered) */
static int horse_can_mate(Entity *e, Entity *o);

/* EntityAIMate(this, 1.0, AbstractHorse.class): the partner search takes every AbstractHorse in bb.grow(8) and leaves
 * the pairing to canMateWith (horse x donkey -> mule); the shared AI_MATE only looks at the same entity type. */
static int any_horse_filter(Entity *o, void *ctx) { (void)ctx; return o->type && ai_type_matches(o, "*horse"); }
static int horse_mate_exec(Entity *e, AITask *t) {
    if (!animal_is_in_love(e)) return 0;
    Entity *local[128], **list;
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, 8.0, 8.0, 8.0), any_horse_filter, NULL, local, 128, &n);
    double bd = 1.7976931348623157E308;
    Entity *best = NULL;
    for (int i = 0; i < n; i++) {
        if (!horse_can_mate(e, list[i])) continue;
        double d = entity_dist_sq(e, list[i]);
        if (!(d < bd)) continue;
        best = list[i];
        bd = d;
    }
    if (list != local) free(list);
    t->target = best;
    return best != NULL;
}
static int horse_mate_cont(Entity *e, AITask *t) { return AI_MATE.should_continue(e, t); }
static void horse_mate_reset(Entity *e, AITask *t) { AI_MATE.reset(e, t); }
static void horse_mate_update(Entity *e, AITask *t) { AI_MATE.update(e, t); }
static const AITaskClass AI_HORSE_MATE = {"Mate", 3, horse_mate_exec, horse_mate_cont, NULL, NULL, horse_mate_reset, horse_mate_update};

/* EntityAINearestAttackableTarget with a scaled getTargetDistance() (EntityLlama.AIDefendTarget x0.25,
 * EntityPolarBear.AIAttackPlayer x0.5), which also bounds shouldContinueExecuting. Fields: type_name target class,
 * i1 targetChance, b1 checkSight, b2 nearbyOnly, f1 range scale; the found entity is kept in target2 (EntityAITarget's
 * own "target" stays null for this task, so shouldContinueExecuting only looks at the attack target). */
typedef struct { Entity *self; AITask *t; } ScaledCtx;
static int scaled_can_easily_reach(Entity *e, AITask *t, Entity *tg) {
    t->search_delay = 10 + jr_next_int_n(R(e), 5);
    Path *p = nav_path_to_entity(e, tg);
    if (!p) return 0;
    int ok = 0;
    if (p->length > 0) {   /* Path.getFinalPathPoint uses pathLength */
        PathPt f = p->pts[p->length - 1];
        int dx = f.x - floor_i(tg->posX), dz = f.z - floor_i(tg->posZ);
        ok = (double)(dx * dx + dz * dz) <= 2.25;
    }
    path_free(p);
    return ok;
}
static int scaled_is_suitable(Entity *e, AITask *t, Entity *tg) {   /* EntityAITarget.isSuitableTarget(target, false) */
    if (!ai_is_suitable_target(e, tg, 0, t->b1)) return 0;
    if (!living_is_within_home(e, floor_i(tg->posX), floor_i(tg->posY), floor_i(tg->posZ))) return 0;
    if (t->b2) {
        if (--t->search_delay <= 0) t->search_status = 0;
        if (t->search_status == 0) t->search_status = scaled_can_easily_reach(e, t, tg) ? 1 : 2;
        if (t->search_status == 2) return 0;
    }
    return 1;
}
static int scaled_filter(Entity *o, void *ctx) {   /* targetEntitySelector */
    ScaledCtx *c = ctx;
    if (!entity_is_living(o) || !ai_type_matches(o, c->t->type_name) || entity_is_spectator(o)) return 0;
    return scaled_is_suitable(c->self, c->t, o);
}
static int scaled_nat_find(Entity *e, AITask *t) {
    t->target2 = NULL;
    if (t->i1 > 0 && jr_next_int_n(R(e), t->i1) != 0) return 0;
    double d = follow_range(e) * (double)t->f1;
    ScaledCtx c = {e, t};
    if (t->type_name && !strcmp(t->type_name, "player")) {
        /* World.getNearestAttackablePlayer(posX, posY + eyeHeight, posZ, d, d, skull fn (1.0 here), selector) */
        World *w = e->world;
        double px = e->posX, py = e->posY + (double)entity_get_eye_height(e), pz = e->posZ, bd = -1.0;
        Entity *best = NULL;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *p = world_entity_at(w, i);
            if (p->kind != ENT_PLAYER || !p->player) continue;
            if (p->player->disable_damage || !entity_is_alive(p) || entity_is_spectator(p) || !scaled_filter(p, &c)) continue;
            double d7 = entity_dist_sq_xyz(p, px, p->posY, pz), d8 = d;
            if (entity_is_sneaking(p)) d8 *= (double)0.8f;
            if (p->invisible) {
                int worn = 0;
                for (int s = EQ_FEET; s <= EQ_HEAD; s++) if (!stack_empty(entity_equipment(p, s))) worn++;
                float f = (float)worn / 4.0f;
                if (f < 0.1f) f = 0.1f;
                d8 *= (double)(0.7f * f);
            }
            if ((d < 0.0 || fabs(p->posY - py) < d * d) && (d < 0.0 || d7 < d8 * d8) && (bd == -1.0 || d7 < bd)) { bd = d7; best = p; }
        }
        t->target2 = best;
        return best != NULL;
    }
    Entity *local[256], **list;
    int n;
    list = living_query_all(e->world, e, aabb_grow(e->bb, d, 4.0, d), scaled_filter, &c, local, 256, &n);
    Entity *best = n > 0 ? list[0] : NULL;   /* Collections.sort by distance (stable): the first of the nearest */
    double bd = best ? entity_dist_sq(e, best) : 0.0;
    for (int i = 1; i < n; i++) {
        double dd = entity_dist_sq(e, list[i]);
        if (dd < bd) { bd = dd; best = list[i]; }
    }
    if (list != local) free(list);
    if (!best) return 0;
    t->target2 = best;
    return 1;
}
static int scaled_cont(Entity *e, AITask *t) {   /* EntityAITarget.shouldContinueExecuting with the scaled distance */
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg) || tg->world != e->world) return 0;
    double d = follow_range(e) * (double)t->f1;
    if (entity_dist_sq(e, tg) > d * d) return 0;
    if (t->b1) {
        if (living_can_see(e, tg)) t->unseen_ticks = 0;
        else if (++t->unseen_ticks > t->unseen_memory) return 0;
    }
    if (tg->kind == ENT_PLAYER && tg->player && tg->player->disable_damage) return 0;
    entity_vt(e)->set_attack_target(e, tg);
    return 1;
}
static void scaled_start(Entity *e, AITask *t) {
    entity_vt(e)->set_attack_target(e, t->target2);
    t->search_status = 0; t->search_delay = 0; t->unseen_ticks = 0;
}
static void scaled_reset(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, NULL); t->target = NULL; }

static void horse_base_construct(Entity *e, int htype) {
    HorseData *d = HD(e);
    d->htype = htype;
    d->carpet_color = -1;
    ageable_set_size(e, htype == HT_LLAMA ? 0.9f : 1.3964844f, htype == HT_LLAMA ? 1.87f : 1.6f);
    e->stepHeight = 1.0f;
    living_register_attr(e, ATTR_HORSE_JUMP_STRENGTH, 0.7);
    living_set_base(e, ATTR_MAX_HEALTH, 53.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.225f);
    switch (htype) {
    case HT_HORSE:
        living_set_base(e, ATTR_MAX_HEALTH, modified_max_health(e));
        living_set_base(e, ATTR_MOVEMENT_SPEED, modified_speed(e));
        living_set_base(e, ATTR_HORSE_JUMP_STRENGTH, modified_jump(e));
        break;
    case HT_DONKEY: case HT_MULE: case HT_LLAMA:
        living_set_base(e, ATTR_MAX_HEALTH, modified_max_health(e));
        living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.175f);
        living_set_base(e, ATTR_HORSE_JUMP_STRENGTH, 0.5);
        break;
    case HT_ZOMBIE: case HT_SKELETON:
        living_set_base(e, ATTR_MAX_HEALTH, 15.0);
        living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.2f);
        living_set_base(e, ATTR_HORSE_JUMP_STRENGTH, modified_jump(e));
        break;
    }
    e->health = entity_max_health(e);
    if (htype == HT_LLAMA) {
        living_set_base(e, ATTR_FOLLOW_RANGE, 40.0);
        ai_add(e, 0, &AI_SWIMMING);
        ai_add(e, 1, &AI_RUN_AROUND_LIKE_CRAZY)->speed = 1.2;
        ai_add(e, 2, &AI_LLAMA_FOLLOW_CARAVAN)->speed = (double)2.1f;
        AITask *t = ai_add(e, 3, &AI_ATTACK_RANGED); t->speed = 1.25; t->i1 = 40; t->i2 = 40; t->f1 = 20.0f;
        ai_add(e, 3, &AI_PANIC)->speed = 1.2;
        ai_add(e, 4, &AI_MATE)->speed = 1.0;
        ai_add(e, 5, &AI_FOLLOW_PARENT)->speed = 1.0;
        wander_avoid(e, 6, 0.7);
        watch(e, 7, "player", 6.0f);
        ai_add(e, 8, &AI_LOOK_IDLE);
        return;
    }
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 1, &AI_PANIC)->speed = 1.2;
    ai_add(e, 1, &AI_RUN_AROUND_LIKE_CRAZY)->speed = 1.2;
    ai_add(e, 2, &AI_HORSE_MATE)->speed = 1.0;   /* audit: mateClass AbstractHorse (was the same-type AI_MATE) */
    ai_add(e, 4, &AI_FOLLOW_PARENT)->speed = 1.0;
    wander_avoid(e, 6, 0.7);
    watch(e, 7, "player", 6.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
}

static void horse_construct(Entity *e) { horse_base_construct(e, HT_HORSE); }
static void donkey_construct(Entity *e) { horse_base_construct(e, HT_DONKEY); }
static void mule_construct(Entity *e) { horse_base_construct(e, HT_MULE); }
static void zombie_horse_construct(Entity *e) { horse_base_construct(e, HT_ZOMBIE); }
static void skeleton_horse_construct(Entity *e) { horse_base_construct(e, HT_SKELETON); }

static void horse_scale(Entity *e, int child) {
    Living *lv = e->lv;
    float s = child ? 0.5f : 1.0f;
    entity_set_size(e, lv->age_width * s, lv->age_height * s);
}

static void horse_free(Entity *e) { for (int i = 0; i < 17; i++) stack_free(&HD(e)->items[i]); }

static int horse_armor_type(const ItemStack *s) {
    if (stack_empty(s)) return 0;
    if (s->id == 417) return 1;
    if (s->id == 418) return 2;
    if (s->id == 419) return 3;
    return 0;
}

static void horse_update_slots(Entity *e) {
    HorseData *d = HD(e);
    int saddle_ok = d->htype != HT_LLAMA;
    hset(e, HS_SADDLED, !stack_empty(&d->items[0]) && saddle_ok);
    if (d->htype == HT_HORSE) {
        static const int prot[4] = {0, 5, 7, 11};
        int64_t most, least;
        uuid_from_string("556E1665-8B10-40C8-8F9D-CF9B1667F295", &most, &least);
        living_remove_modifier(e, ATTR_ARMOR, most, least);
        int a = horse_armor_type(&d->items[1]);
        if (prot[a]) living_add_modifier(e, ATTR_ARMOR, most, least, "Horse armor bonus", prot[a], 0, 0);
    }
    /* EnumDyeColor.byMetadata maps an out-of-range meta to 0 (white) */
    if (d->htype == HT_LLAMA)
        d->carpet_color = !stack_empty(&d->items[1]) && d->items[1].id == ID_CARPET ? (d->items[1].damage >= 0 && d->items[1].damage < 16 ? d->items[1].damage : 0) : -1;
}

/* AbstractHorse.canBePushed: !isBeingRidden() (audit: no isDead check, the override replaces EntityLivingBase's) */
static int horse_can_be_pushed(const Entity *e) { return e->passenger_count == 0; }

/* getRecursivePassengers().forEach(attackEntityFrom(FALL, n)) (audit: was direct passengers only) */
static void fall_passengers(Entity *e, float n) {
    for (int i = 0; i < e->passenger_count; i++) {
        Entity *p = e->passengers[i];
        entity_attack(p, DMG_FALL, n);
        fall_passengers(p, n);
    }
}

static void horse_fall(Entity *e, float f, float m) {
    HorseData *d = HD(e);
    int n;
    if (d->htype == HT_LLAMA) {
        n = (int)ceil((f * 0.5f - 3.0f) * m);
        if (n <= 0) return;
        if (f >= 6.0f) {
            entity_attack(e, DMG_FALL, (float)n);
            fall_passengers(e, (float)n);
        }
    } else {
        if (f > 1.0f) entity_play_sound(e, "entity.horse.land", 0.4f, 1.0f);
        n = (int)ceil((f * 0.5f - 3.0f) * m);
        if (n <= 0) return;
        entity_attack(e, DMG_FALL, (float)n);
        fall_passengers(e, (float)n);
    }
    BState s = world_get_state(e->world, floor_i(e->posX), floor_i(e->posY - 0.2 - (double)e->prevRotationYaw), floor_i(e->posZ));
    if (blk_material(s) != &MAT_AIR && !e->silent) {
        SoundTypeId t = bs_block(s)->sound;
        entity_play_sound(e, sound_type_step(t), sound_type_volume(t) * 0.5f, sound_type_pitch(t) * 0.75f);
    }
}

static int horse_attack_from(Entity *e, const DamageSource *s, float f) {
    Entity *src = s->source;
    if (e->passenger_count && src) {
        for (int i = 0; i < e->passenger_count; i++) if (e->passengers[i] == src) return 0;
    }
    return living_attack_from(e, s, f);
}

static int horse_movement_blocked(Entity *e);
static const char *horse_ambient(Entity *e) {
    HorseData *d = HD(e);
    if (d->htype != HT_LLAMA) {
        horse_open_mouth(e);
        /* audit: the condition is !isMovementBlocked() (was health > 0 only: a rearing / eating horse re-reared) */
        if (jr_next_int_n(R(e), 10) == 0 && !horse_movement_blocked(e)) horse_make_rear(e);
    }
    switch (d->htype) {
    case HT_HORSE: return "entity.horse.ambient";
    case HT_DONKEY: return "entity.donkey.ambient";
    case HT_MULE: return "entity.mule.ambient";
    case HT_ZOMBIE: return "entity.zombie_horse.ambient";
    case HT_SKELETON: return "entity.skeleton_horse.ambient";
    default: return "entity.llama.ambient";
    }
}
static const char *horse_hurt(Entity *e, const DamageSource *s) {
    (void)s;
    HorseData *d = HD(e);
    if (d->htype != HT_LLAMA) { horse_open_mouth(e); if (jr_next_int_n(R(e), 3) == 0) horse_make_rear(e); }
    switch (d->htype) {
    case HT_HORSE: return "entity.horse.hurt";
    case HT_DONKEY: return "entity.donkey.hurt";
    case HT_MULE: return "entity.mule.hurt";
    case HT_ZOMBIE: return "entity.zombie_horse.hurt";
    case HT_SKELETON: return "entity.skeleton_horse.hurt";
    default: return "entity.llama.hurt";
    }
}
static const char *horse_death(Entity *e) {
    HorseData *d = HD(e);
    if (d->htype != HT_LLAMA) horse_open_mouth(e);
    switch (d->htype) {
    case HT_HORSE: return "entity.horse.death";
    case HT_DONKEY: return "entity.donkey.death";
    case HT_MULE: return "entity.mule.death";
    case HT_ZOMBIE: return "entity.zombie_horse.death";
    case HT_SKELETON: return "entity.skeleton_horse.death";
    default: return "entity.llama.death";
    }
}

static void horse_step(Entity *e, int x, int y, int z, BState s) {
    HorseData *d = HD(e);
    if (d->htype == HT_LLAMA) { entity_play_sound(e, "entity.llama.step", 0.15f, 1.0f); return; }
    const Block *b = bs_block(s);
    if (b->material->liquid) return;
    SoundTypeId t = b->sound;
    if (BS_ID(world_get_state(e->world, x, y + 1, z)) == ID_SNOW_LAYER) t = SOUND_SNOW;
    int can_gallop = d->htype == HT_HORSE || d->htype == HT_ZOMBIE || d->htype == HT_SKELETON;
    if (e->passenger_count && can_gallop) {
        d->gallop_time++;
        if (d->gallop_time > 5 && d->gallop_time % 3 == 0) {
            entity_play_sound(e, "entity.horse.gallop", sound_type_volume(t) * 0.15f, sound_type_pitch(t));
            if (d->htype == HT_HORSE && jr_next_int_n(R(e), 10) == 0) entity_play_sound(e, "entity.horse.breathe", sound_type_volume(t) * 0.6f, sound_type_pitch(t));
        } else if (d->gallop_time <= 5) {
            entity_play_sound(e, "entity.horse.step_wood", sound_type_volume(t) * 0.15f, sound_type_pitch(t));
        }
    } else if (t == SOUND_WOOD) {
        entity_play_sound(e, "entity.horse.step_wood", sound_type_volume(t) * 0.15f, sound_type_pitch(t));
    } else {
        entity_play_sound(e, "entity.horse.step", sound_type_volume(t) * 0.15f, sound_type_pitch(t));
    }
}

static float horse_volume(Entity *e) { (void)e; return 0.8f; }
static int horse_talk(Entity *e) { (void)e; return 400; }
static int horse_max_spawned(Entity *e) { (void)e; return 6; }

static void horse_open_gui(Entity *e, Entity *player) {
    int ridden_by_player = 0;
    for (int i = 0; i < e->passenger_count; i++) if (e->passengers[i] == player) ridden_by_player = 1;
    if ((e->passenger_count == 0 || ridden_by_player) && hflag(e, HS_TAME))
        player_open_container(player, e->world, e->id, 0, 0, GUI_ENTITY_HORSE);
}

/* Minecraft.processKeyBinds: the inventory key while riding an AbstractHorse sends OPEN_INVENTORY, and the server
 * answers with AbstractHorse.openGUI. Returns 0 when e is not an AbstractHorse. */
int horse_open_inventory(Entity *e, Entity *player) {
    static const char *const H[] = {"horse", "donkey", "mule", "skeleton_horse", "zombie_horse", "llama"};
    int horse = 0;
    for (int i = 0; i < 6; i++) if (entity_is_type(e, H[i])) horse = 1;
    if (!horse) return 0;
    /* The trap server.h names: both halves of a split single player live in one process, so net_active() is true
     * for the server's EntityPlayerMP as well.  Testing it here would make NetHandlerPlayServer's OPEN_INVENTORY
     * hand itself back the packet it had just read, for ever, inside one conn_poll.  The acting player's own
     * world is what actually differs: a WorldClient tells the server, a WorldServer opens the window. */
    if (player->world && player->world->is_remote) net_send_entity_action(EA_OPEN_INVENTORY);
    else if (e->data) horse_open_gui(e, player);
    return 1;
}

static void horse_eating_sound(Entity *e) {
    horse_open_mouth(e);
    if (!e->silent) entity_play_sound(e, "entity.horse.eat", 1.0f, 1.0f + (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f);
}

static int horse_handle_eating(Entity *e, Entity *player, ItemStack *st) {
    HorseData *d = HD(e);
    int bl = 0, n = 0, n2 = 0;
    float f = 0.0f;
    int id = st->id;
    if (d->htype == HT_LLAMA) {
        if (id == item_id("wheat")) { n = 10; n2 = 3; f = 2.0f; }
        else if (id == ID_HAY_BLOCK_ID) { n = 90; n2 = 6; f = 10.0f; if (hflag(e, HS_TAME) && e->lv->growing_age == 0) { bl = 1; animal_set_in_love(e, player); } }
    } else {
        if (id == item_id("wheat")) { f = 2.0f; n = 20; n2 = 3; }
        else if (id == item_id("sugar")) { f = 1.0f; n = 30; n2 = 3; }
        else if (id == ID_HAY_BLOCK_ID) { f = 20.0f; n = 180; }
        else if (id == item_id("apple")) { f = 3.0f; n = 60; n2 = 3; }
        else if (id == item_id("golden_carrot")) { f = 4.0f; n = 60; n2 = 5; if (hflag(e, HS_TAME) && e->lv->growing_age == 0 && !animal_is_in_love(e)) { bl = 1; animal_set_in_love(e, player); } }
        else if (id == item_id("golden_apple")) { f = 10.0f; n = 240; n2 = 10; if (hflag(e, HS_TAME) && e->lv->growing_age == 0 && !animal_is_in_love(e)) { bl = 1; animal_set_in_love(e, player); } }
    }
    if (e->health < entity_max_health(e) && f > 0.0f) { living_heal(e, f); bl = 1; }
    if (horse_is_child(e) && n > 0) {
        world_spawn_particle(e->world, PT_VILLAGER_HAPPY, e->posX + (double)(jr_next_float(R(e)) * e->width * 2.0f) - (double)e->width,
                             e->posY + 0.5 + (double)(jr_next_float(R(e)) * e->height), e->posZ + (double)(jr_next_float(R(e)) * e->width * 2.0f) - (double)e->width, 0, 0, 0, 0);
        ageable_age_up(e, n, 0);
        bl = 1;
    }
    if (n2 > 0 && (bl || !hflag(e, HS_TAME)) && d->temper < horse_max_temper(e)) { bl = 1; horse_increase_temper(e, n2); }
    if (bl) {
        if (d->htype == HT_LLAMA) { if (!e->silent) entity_play_sound(e, "entity.llama.eat", 1.0f, 1.0f + (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f); }
        else horse_eating_sound(e);
    }
    return bl;
}

static void horse_mount(Entity *e, Entity *player) {
    player->rotationYaw = e->rotationYaw;
    player->rotationPitch = e->rotationPitch;
    hset(e, HS_EATING, 0);
    horse_set_rearing(e, 0);
    entity_start_riding(player, e, 0);
}

/* ItemStack.interactWithEntity as reached from the horse processInteract paths: only a named name tag does anything
 * there (ItemSaddle only saddles pigs). audit: processInteract now returns 0 at those points so that
 * player_interact_entity (combat.c) applies the tag, instead of making the horse mad / mounting it. */
static int name_tag_applies(const ItemStack *st) {
    if (stack_empty(st) || st->id != 421 || !st->tag) return 0;
    Nbt *disp = nbt_get(st->tag, "display");
    return disp && nbt_string(disp, "Name", NULL) != NULL;
}

static int horse_interact(Entity *e, Entity *player, int hand) {
    HorseData *d = HD(e);
    ItemStack *st = held(player, hand);
    int has = !stack_empty(st);
    if (has && st->id == 383) return animal_process_interact(e, player, hand);
    if (d->htype == HT_ZOMBIE || d->htype == HT_SKELETON) {
        if (!hflag(e, HS_TAME)) return 0;
        if (horse_is_child(e)) return animal_process_interact(e, player, hand);
        if (entity_is_sneaking(player)) { horse_open_gui(e, player); return 1; }
        if (e->passenger_count) return animal_process_interact(e, player, hand);
        if (has && st->id == 329 && !hflag(e, HS_SADDLED)) { horse_open_gui(e, player); return 1; }
        if (has && name_tag_applies(st)) return 0;
        horse_mount(e, player);
        return 1;
    }
    if (d->htype == HT_HORSE) {
        if (!horse_is_child(e)) {
            if (hflag(e, HS_TAME) && entity_is_sneaking(player)) { horse_open_gui(e, player); return 1; }
            if (e->passenger_count) return animal_process_interact(e, player, hand);
        }
        if (has) {
            if (horse_handle_eating(e, player, st)) { shrink(player, st); return 1; }
            if (name_tag_applies(st)) return 0;
            if (!hflag(e, HS_TAME)) { horse_make_mad(e); return 1; }
            int armor = horse_armor_type(st) != 0;
            int saddle = !horse_is_child(e) && !hflag(e, HS_SADDLED) && st->id == 329;
            if (armor || saddle) { horse_open_gui(e, player); return 1; }
        }
        if (horse_is_child(e)) return animal_process_interact(e, player, hand);
        horse_mount(e, player);
        return 1;
    }
    /* AbstractChestHorse (donkey, mule, llama) */
    if (!horse_is_child(e)) {
        if (hflag(e, HS_TAME) && entity_is_sneaking(player)) { horse_open_gui(e, player); return 1; }
        if (e->passenger_count) return animal_process_interact(e, player, hand);
    }
    if (has) {
        int bl = horse_handle_eating(e, player, st);
        if (!bl && !hflag(e, HS_TAME)) {
            if (name_tag_applies(st)) return 0;
            horse_make_mad(e);
            return 1;
        }
        if (!bl && !d->chested && st->id == ID_CHEST) {
            d->chested = 1;
            const char *snd = d->htype == HT_MULE ? "entity.mule.chest" : d->htype == HT_LLAMA ? "entity.llama.chest" : "entity.donkey.chest";
            entity_play_sound(e, snd, 1.0f, (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f);
            bl = 1;
        }
        if (!(bl || horse_is_child(e) || hflag(e, HS_SADDLED) || st->id != 329)) { horse_open_gui(e, player); return 1; }
        if (bl) { shrink(player, st); return 1; }
    }
    if (horse_is_child(e)) return animal_process_interact(e, player, hand);
    if (has && name_tag_applies(st)) return 0;
    /* audit: llamas are mounted too (they only can't be steered: canBeSteered() false); was return 0 */
    horse_mount(e, player);
    return 1;
}

static int horse_movement_blocked(Entity *e) {
    if (HD(e)->htype == HT_LLAMA) return e->health <= 0.0f || hflag(e, HS_EATING);
    return (e->health <= 0.0f && e->passenger_count && hflag(e, HS_SADDLED)) || hflag(e, HS_EATING) || hflag(e, HS_REARING);
}

static void horse_on_death(Entity *e, const DamageSource *s) {
    living_on_death(e, s);
    HorseData *d = HD(e);
    for (int i = 0; i < 17; i++) {
        if (stack_empty(&d->items[i])) continue;
        entity_drop_item(e, d->items[i], 0.0f);
        memset(&d->items[i], 0, sizeof d->items[i]);
    }
    if (d->chested && (d->htype == HT_DONKEY || d->htype == HT_MULE || d->htype == HT_LLAMA)) {
        entity_drop_item(e, stack_make(ID_CHEST, 1, 0), 0.0f);
        d->chested = 0;
    }
}

static void horse_living_update(Entity *e) {
    HorseData *d = HD(e);
    if (jr_next_int_n(R(e), 200) == 0) d->tail_counter = 1;
    living_on_living_update(e);
    if (e->isDead) return;
    if (jr_next_int_n(R(e), 900) == 0 && e->deathTime == 0) living_heal(e, 1.0f);
    if (d->htype != HT_LLAMA) {
        if (!hflag(e, HS_EATING) && e->passenger_count == 0 && jr_next_int_n(R(e), 300) == 0 &&
            BS_ID(world_get_state(e->world, floor_i(e->posX), floor_i(e->posY) - 1, floor_i(e->posZ))) == ID_GRASS)
            hset(e, HS_EATING, 1);
        if (hflag(e, HS_EATING) && ++d->eating_counter > 50) { d->eating_counter = 0; hset(e, HS_EATING, 0); }
    }
    if (d->htype == HT_SKELETON && d->trap && d->trap_time++ >= 18000) entity_set_dead(e);
}

static void horse_update_animation(Entity *e);
static void horse_tick(Entity *e) {
    living_tick(e);
    if (e->isDead) return;
    horse_update_animation(e);
}

/* AbstractHorse.onLivingUpdate on a client: the tail flick roll before super.onLivingUpdate, then nothing (the
 * healing, grass eating and mother following are server-only); then AbstractHorse.onUpdate's animation part */
static void horse_client_tick(Entity *e) {
    if (jr_next_int_n(R(e), 200) == 0) HD(e)->tail_counter = 1;   /* moveTail */
    horse_update_animation(e);
}

/* AbstractHorse.onUpdate after super.onUpdate, both sides: the mouth / rearing / tail / sprint counters and the head
 * lean, rearing and mouth animations the renderer reads */
static void horse_update_animation(Entity *e) {
    HorseData *d = HD(e);
    if (d->open_mouth_counter > 0 && ++d->open_mouth_counter > 30) { d->open_mouth_counter = 0; hset(e, HS_MOUTH, 0); }
    if (horse_passenger_steer(e) && d->jump_rearing_counter > 0 && ++d->jump_rearing_counter > 20) { d->jump_rearing_counter = 0; horse_set_rearing(e, 0); }
    if (d->tail_counter > 0 && ++d->tail_counter > 8) d->tail_counter = 0;
    if (d->sprint_counter > 0 && ++d->sprint_counter > 300) d->sprint_counter = 0;
    d->prev_head_lean = d->head_lean;
    if (hflag(e, HS_EATING)) { d->head_lean += (1.0f - d->head_lean) * 0.4f + 0.05f; if (d->head_lean > 1.0f) d->head_lean = 1.0f; }
    else { d->head_lean += (0.0f - d->head_lean) * 0.4f - 0.05f; if (d->head_lean < 0.0f) d->head_lean = 0.0f; }
    d->prev_rearing = d->rearing;
    if (hflag(e, HS_REARING)) {
        d->prev_head_lean = d->head_lean = 0.0f;
        d->rearing += (1.0f - d->rearing) * 0.4f + 0.05f;
        if (d->rearing > 1.0f) d->rearing = 1.0f;
    } else {
        d->allow_stand_sliding = 0;
        d->rearing += (0.8f * d->rearing * d->rearing * d->rearing - d->rearing) * 0.6f - 0.05f;
        if (d->rearing < 0.0f) d->rearing = 0.0f;
    }
    d->prev_mouth = d->mouth;
    if (hflag(e, HS_MOUTH)) { d->mouth += (1.0f - d->mouth) * 0.7f + 0.05f; if (d->mouth > 1.0f) d->mouth = 1.0f; }
    else { d->mouth += (0.0f - d->mouth) * 0.7f - 0.05f; if (d->mouth < 0.0f) d->mouth = 0.0f; }
}

static void horse_travel(Entity *e, float f, float f2, float f3) {
    HorseData *d = HD(e);
    Entity *rider = e->passenger_count ? e->passengers[0] : NULL;
    int steer = rider && entity_is_living(rider) && d->htype != HT_LLAMA;
    if (!(rider && steer && hflag(e, HS_SADDLED))) {
        e->jumpMovementFactor = 0.02f;
        living_travel(e, f, f2, f3);
        return;
    }
    e->prevRotationYaw = e->rotationYaw = rider->rotationYaw;
    e->rotationPitch = rider->rotationPitch * 0.5f;
    entity_set_rotation(e, e->rotationYaw, e->rotationPitch);
    e->rotationYawHead = e->renderYawOffset = e->rotationYaw;
    f = rider->moveStrafing * 0.5f;
    f3 = rider->moveForward;
    if (f3 <= 0.0f) { f3 *= 0.25f; d->gallop_time = 0; }
    if (e->onGround && d->jump_power == 0.0f && hflag(e, HS_REARING) && !d->allow_stand_sliding) { f = 0.0f; f3 = 0.0f; }
    if (d->jump_power > 0.0f && !d->horse_jumping && e->onGround) {
        e->motionY = entity_attribute(e, ATTR_HORSE_JUMP_STRENGTH) * (double)d->jump_power;
        int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
        if (jb >= 0) e->motionY += (double)((float)(jb + 1) * 0.1f);
        d->horse_jumping = 1;
        e->isAirBorne = 1;
        if (f3 > 0.0f) {
            float s = mh_sin(e->rotationYaw * RAD), c = mh_cos(e->rotationYaw * RAD);
            e->motionX += (double)(-0.4f * s * d->jump_power);
            e->motionZ += (double)(0.4f * c * d->jump_power);
            entity_play_sound(e, "entity.horse.jump", 0.4f, 1.0f);
        }
        d->jump_power = 0.0f;
    }
    e->jumpMovementFactor = e->landMovementFactor * 0.1f;
    e->landMovementFactor = (float)entity_attribute(e, ATTR_MOVEMENT_SPEED);
    living_travel(e, f, f2, f3);
    if (e->onGround) { d->jump_power = 0.0f; d->horse_jumping = 0; }
    e->prevLimbSwingAmount = e->limbSwingAmount;
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    float f6 = (float)sqrt(dx * dx + dz * dz) * 4.0f;
    if (f6 > 1.0f) f6 = 1.0f;
    e->limbSwingAmount += (f6 - e->limbSwingAmount) * 0.4f;
    e->limbSwing += e->limbSwingAmount;
}

/* IJumpingMount.setJumpPower (jump bar 0..100 from the riding player's input) */
void horse_set_jump_power(Entity *e, int n) {
    if (!e->data || !hflag(e, HS_SADDLED)) return;
    HorseData *d = HD(e);
    if (n < 0) n = 0;
    else { d->allow_stand_sliding = 1; horse_make_rear(e); }
    d->jump_power = n >= 90 ? 1.0f : 0.4f + 0.4f * (float)n / 90.0f;
}

/* Entity.getYOffset of a passenger (audit: was -0.35 for players and 0 for everything else, e.g. skeleton riders
 * use AbstractSkeleton.getYOffset -0.6) */
static double passenger_y_offset(Entity *p) {
    if (p->kind == ENT_PLAYER) return -0.35;
    const EntityVT *pvt = p->type ? entity_vt(p) : NULL;
    return pvt && pvt->y_offset ? pvt->y_offset(p) : 0.0;
}

static void horse_update_passenger(Entity *e, Entity *p) {
    HorseData *d = HD(e);
    if (d->htype == HT_LLAMA) {
        if (!entity_is_passenger_of(p, e)) return;
        float c = mh_cos(e->renderYawOffset * RAD), s = mh_sin(e->renderYawOffset * RAD);
        double yoff = passenger_y_offset(p);
        entity_set_position(p, e->posX + (double)(0.3f * s), e->posY + (double)e->height * 0.67 + yoff, e->posZ - (double)(0.3f * c));
        return;
    }
    entity_update_passenger_default(e, p);
    if (p->lv && p->lv->is_mob) e->renderYawOffset = p->renderYawOffset;
    if (d->prev_rearing > 0.0f) {
        float s = mh_sin(e->renderYawOffset * RAD), c = mh_cos(e->renderYawOffset * RAD);
        float f3 = 0.7f * d->prev_rearing, f4 = 0.15f * d->prev_rearing;
        double mounted = entity_vt(e)->mounted_y_offset ? entity_vt(e)->mounted_y_offset(e) : (double)e->height * 0.75;
        double yoff = passenger_y_offset(p);
        entity_set_position(p, e->posX + (double)(f3 * s), e->posY + mounted + yoff + (double)f4, e->posZ - (double)(f3 * c));
        if (p->lv) p->renderYawOffset = e->renderYawOffset;
    }
}

static double horse_mounted(Entity *e) {
    switch (HD(e)->htype) {
    case HT_DONKEY: case HT_MULE: return (double)e->height * 0.75 - 0.25;
    case HT_SKELETON: return (double)e->height * 0.75 - 0.1875;
    case HT_LLAMA: return (double)e->height * 0.67;
    default: return (double)e->height * 0.75;
    }
}
static float horse_eye(const Entity *e) { return e->height; }
static int horse_creature_attr(const Entity *e) { int t = HD(e)->htype; return t == HT_ZOMBIE || t == HT_SKELETON ? CREATURE_UNDEAD : CREATURE_UNDEFINED; }
static int horse_breeding(Entity *e, const ItemStack *s) { (void)e; (void)s; return 0; }
static Entity *first_passenger(Entity *e) { return e->passenger_count ? e->passengers[0] : NULL; }

static int horse_can_mate_self(Entity *e) {
    return e->passenger_count == 0 && !e->riding && hflag(e, HS_TAME) && !horse_is_child(e) && e->health >= entity_max_health(e) && animal_is_in_love(e);
}

static int horse_can_mate(Entity *e, Entity *o) {
    if (o == e || !o->data || !o->type) return 0;
    int t = HD(e)->htype, ot = entity_is_type(o, "horse") ? HT_HORSE : entity_is_type(o, "donkey") ? HT_DONKEY : entity_is_type(o, "llama") ? HT_LLAMA : -1;
    if (t == HT_LLAMA) return ot == HT_LLAMA && horse_can_mate_self(e) && horse_can_mate_self(o);
    if ((t == HT_HORSE || t == HT_DONKEY) && (ot == HT_HORSE || ot == HT_DONKEY)) return horse_can_mate_self(e) && horse_can_mate_self(o);
    return 0;
}

static void set_offspring_attributes(Entity *e, Entity *mate, Entity *child) {
    double d = living_attr_base(e, ATTR_MAX_HEALTH) + living_attr_base(mate, ATTR_MAX_HEALTH) + (double)modified_max_health(e);
    living_set_base(child, ATTR_MAX_HEALTH, d / 3.0);
    double d2 = living_attr_base(e, ATTR_HORSE_JUMP_STRENGTH) + living_attr_base(mate, ATTR_HORSE_JUMP_STRENGTH) + modified_jump(e);
    living_set_base(child, ATTR_HORSE_JUMP_STRENGTH, d2 / 3.0);
    double d3 = living_attr_base(e, ATTR_MOVEMENT_SPEED) + living_attr_base(mate, ATTR_MOVEMENT_SPEED) + modified_speed(e);
    living_set_base(child, ATTR_MOVEMENT_SPEED, d3 / 3.0);
}

static Entity *horse_child(Entity *e, Entity *mate) {
    HorseData *d = HD(e);
    Entity *c;
    if (d->htype == HT_LLAMA) {
        c = entity_create(e->world, e->type);
        set_offspring_attributes(e, mate, c);
        int n = jr_next_int_n(R(e), HD(e)->strength > HD(mate)->strength ? HD(e)->strength : HD(mate)->strength) + 1;
        if (jr_next_float(R(e)) < 0.03f) n++;
        HD(c)->strength = clampi(n, 1, 5);
        HD(c)->variant = jr_next_bool(R(e)) ? d->variant : HD(mate)->variant;
        return c;
    }
    int mate_donkey = entity_is_type(mate, "donkey"), mate_horse = entity_is_type(mate, "horse");
    if (d->htype == HT_HORSE) {
        if (mate_donkey) c = entity_create(e->world, entity_type_by_name("mule"));
        else {
            c = entity_create(e->world, e->type);
            int n = jr_next_int_n(R(e), 9);
            int n2 = n < 4 ? d->variant & 0xFF : (n < 8 ? HD(mate)->variant & 0xFF : jr_next_int_n(R(e), 7));
            int n3 = jr_next_int_n(R(e), 5);
            n2 = n3 < 2 ? (n2 | (d->variant & 0xFF00)) : (n3 < 4 ? (n2 | (HD(mate)->variant & 0xFF00)) : (n2 | ((jr_next_int_n(R(e), 5) << 8) & 0xFF00)));
            HD(c)->variant = n2;
        }
    } else if (d->htype == HT_DONKEY) {
        c = entity_create(e->world, entity_type_by_name(mate_horse ? "mule" : "donkey"));
    } else {
        return NULL;
    }
    set_offspring_attributes(e, mate, c);
    return c;
}

static void horse_initial(Entity *e, float c) {
    living_on_initial_spawn(e, c);
    HorseData *d = HD(e);
    if (jr_next_int_n(R(e), 5) == 0) ageable_set_growing_age(e, -24000);
    /* EntityHorse / EntityLlama GroupData: the first of a spawner pack rolls the variant (base colour for horses)
     * and stores it, the rest of the pack reuse it; null data (summon, egg ...) rolls every time */
    SpawnGroupData *g = entity_spawn_group();
    if (d->htype == HT_HORSE) {
        int n;
        if (g && g->kind == SGD_HORSE) n = g->value;
        else {
            n = jr_next_int_n(R(e), 7);
            if (g) { g->kind = SGD_HORSE; g->value = n; }
        }
        d->variant = n | (jr_next_int_n(R(e), 5) << 8);
    }
    if (d->htype == HT_LLAMA) {
        int n = jr_next_float(R(e)) < 0.04f ? 5 : 3;
        d->strength = clampi(1 + jr_next_int_n(R(e), n), 1, 5);
        if (g && g->kind == SGD_LLAMA) n = g->value;
        else {
            n = jr_next_int_n(R(e), 4);
            if (g) { g->kind = SGD_LLAMA; g->value = n; }
        }
        d->variant = n;
    }
}

static const char *horse_loot(Entity *e) {
    static const char *const t[6] = {"minecraft:entities/horse", "minecraft:entities/donkey", "minecraft:entities/mule",
                                     "minecraft:entities/zombie_horse", "minecraft:entities/skeleton_horse", "minecraft:entities/llama"};
    return t[HD(e)->htype];
}

static void horse_read(Entity *e, const Nbt *t) {
    HorseData *d = HD(e);
    if (d->htype == HT_LLAMA) d->strength = clampi((int)nbt_int(t, "Strength", 0), 1, 5);
    hset(e, HS_EATING, nbt_int(t, "EatingHaystack", 0) != 0);
    hset(e, HS_BRED, nbt_int(t, "Bred", 0) != 0);
    d->temper = (int)nbt_int(t, "Temper", 0);
    hset(e, HS_TAME, nbt_int(t, "Tame", 0) != 0);
    const char *owner = nbt_string(t, "OwnerUUID", NULL);
    if (owner && owner[0] && uuid_from_string(owner, &e->lv->owner_most, &e->lv->owner_least)) e->lv->has_owner = 1;
    Nbt *saddle = nbt_get(t, "SaddleItem");
    if (saddle) { ItemStack s = stack_from_nbt(saddle); if (s.id == 329) { stack_free(&d->items[0]); d->items[0] = s; } else stack_free(&s); }
    if (d->htype == HT_DONKEY || d->htype == HT_MULE || d->htype == HT_LLAMA) {
        d->chested = nbt_int(t, "ChestedHorse", 0) != 0;
        Nbt *items = nbt_get(t, "Items");
        if (d->chested && items && items->type == TAG_LIST) {
            /* getInventorySize(): 17, or 2 + 3 * strength for a llama (audit: llama slots past it were loaded) */
            int size = d->htype == HT_LLAMA ? 2 + 3 * clampi(d->strength, 1, 5) : 17;
            for (int i = 0; i < items->count; i++) {
                int slot = (int)(nbt_int(items->children[i], "Slot", 0) & 0xFF);
                if (slot < 2 || slot >= size) continue;
                stack_free(&d->items[slot]);
                d->items[slot] = stack_from_nbt(items->children[i]);
            }
        }
    }
    if (d->htype == HT_HORSE) {
        d->variant = (int)nbt_int(t, "Variant", 0);
        Nbt *armor = nbt_get(t, "ArmorItem");
        if (armor) { ItemStack s = stack_from_nbt(armor); if (horse_armor_type(&s)) { stack_free(&d->items[1]); d->items[1] = s; } else stack_free(&s); }
    }
    if (d->htype == HT_LLAMA) {
        d->variant = (int)nbt_int(t, "Variant", 0);
        Nbt *decor = nbt_get(t, "DecorItem");
        if (decor) { stack_free(&d->items[1]); d->items[1] = stack_from_nbt(decor); }
    }
    if (d->htype == HT_SKELETON) {
        int trap = nbt_int(t, "SkeletonTrap", 0) != 0;
        skeleton_horse_set_trap(e, trap);
        d->trap_time = (int)nbt_int(t, "SkeletonTrapTime", 0);
    }
    horse_update_slots(e);
}

static void horse_write(Entity *e, Nbt *t) {
    HorseData *d = HD(e);
    nbt_set_int(t, TAG_BYTE, "EatingHaystack", hflag(e, HS_EATING));
    nbt_set_int(t, TAG_BYTE, "Bred", hflag(e, HS_BRED));
    nbt_set_int(t, TAG_INT, "Temper", d->temper);
    nbt_set_int(t, TAG_BYTE, "Tame", hflag(e, HS_TAME));
    if (e->lv->has_owner) { char buf[40]; uuid_to_string(e->lv->owner_most, e->lv->owner_least, buf); nbt_set_string(t, "OwnerUUID", buf); }
    if (!stack_empty(&d->items[0])) nbt_add(t, stack_to_nbt(&d->items[0], "SaddleItem"));
    if (d->htype == HT_DONKEY || d->htype == HT_MULE || d->htype == HT_LLAMA) {
        nbt_set_int(t, TAG_BYTE, "ChestedHorse", d->chested);
        if (d->chested) {
            Nbt *l = nbt_list("Items", TAG_COMPOUND);
            for (int i = 2; i < 17; i++) {
                if (stack_empty(&d->items[i])) continue;
                Nbt *c = stack_to_nbt(&d->items[i], NULL);
                nbt_set_int(c, TAG_BYTE, "Slot", i);
                nbt_add(l, c);
            }
            nbt_add(t, l);
        }
    }
    if (d->htype == HT_HORSE) {
        nbt_set_int(t, TAG_INT, "Variant", d->variant);
        if (!stack_empty(&d->items[1])) nbt_add(t, stack_to_nbt(&d->items[1], "ArmorItem"));
    }
    if (d->htype == HT_LLAMA) {
        nbt_set_int(t, TAG_INT, "Variant", d->variant);
        nbt_set_int(t, TAG_INT, "Strength", d->strength);
        if (!stack_empty(&d->items[1])) nbt_add(t, stack_to_nbt(&d->items[1], "DecorItem"));
    }
    if (d->htype == HT_SKELETON) {
        nbt_set_int(t, TAG_BYTE, "SkeletonTrap", d->trap);
        nbt_set_int(t, TAG_INT, "SkeletonTrapTime", d->trap_time);
    }
}

void skeleton_horse_set_trap(Entity *e, int trap) {
    HorseData *d = HD(e);
    if (trap == d->trap) return;
    d->trap = trap;
    if (trap) ai_add(e, 1, &AI_SKELETON_RIDERS);
    else ai_remove(e, &AI_SKELETON_RIDERS, 0);
}

/* llama caravan / spit */
Entity *llama_caravan_head(Entity *e) { return HD(e)->caravan_head_id ? world_entity_by_id(e->world, HD(e)->caravan_head_id) : NULL; }
int llama_in_caravan(Entity *e) { return llama_caravan_head(e) != NULL; }
/* hasCaravanTrail: caravanTail != null. audit: a tail that died keeps its head's reference (only the tail's own
 * leaveCaravan clears it), so the head takes no new follower; was "tail still in the world". */
int llama_has_trail(Entity *e) { return HD(e)->caravan_tail_id != 0; }
void llama_join_caravan(Entity *e, Entity *head) { HD(e)->caravan_head_id = head->id; HD(head)->caravan_tail_id = e->id; }
void llama_leave_caravan(Entity *e) {
    Entity *h = llama_caravan_head(e);
    if (h) HD(h)->caravan_tail_id = 0;
    HD(e)->caravan_head_id = 0;
}

static void llama_ranged(Entity *e, Entity *target, float f) {
    (void)f;
    Entity *spit = throwable_create(e->world, "llama_spit", e);
    if (!spit) return;
    double dx = target->posX - e->posX;
    double dy = target->bb.minY + (double)(target->height / 3.0f) - spit->posY;
    double dz = target->posZ - e->posZ;
    float h = (float)sqrt(dx * dx + dz * dz) * 0.2f;
    projectile_shoot(spit, dx, dy + (double)h, dz, 1.5f, 10.0f);
    world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.llama.spit", SC_NEUTRAL, 1.0f, 1.0f + (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f);
    world_add_entity(e->world, spit);
    HD(e)->did_spit = 1;
}

/* EntityLlama.AIHurtByTarget(llama, callsHelp false): shouldContinueExecuting stops (and clears didSpit) once the
 * llama has spat, so a hit llama spits back once (AI_HURT_BY_TARGET runs exec_hook as a shouldContinueExecuting
 * pre-check). */
static int llama_hbt_continue_ok(Entity *e, AITask *t) {
    (void)t;
    if (HD(e)->did_spit) { HD(e)->did_spit = 0; return 0; }
    return 1;
}

/* EntityLlama.AIDefendTarget: NearestAttackableTarget<EntityWolf>(16, checkSight false, nearbyOnly true), range
 * x0.25 (10 blocks at follow range 40); the nearest wolf is taken first and a tamed one fails the task; any failure
 * clears the attack target. audit: was the full 40-block range with untamed wolves pre-filtered. */
static int llama_defend_exec(Entity *e, AITask *t) {
    if (scaled_nat_find(e, t) && t->target2 && !(t->target2->lv && t->target2->lv->tamed)) return 1;
    entity_vt(e)->set_attack_target(e, NULL);
    return 0;
}
static const AITaskClass AI_LLAMA_DEFEND_TARGET = {"NearestAttackableTarget", 1, llama_defend_exec, scaled_cont, NULL, scaled_start, scaled_reset, NULL};

static void llama_construct(Entity *e) {
    horse_base_construct(e, HT_LLAMA);
    AITask *t = ai_add_target(e, 1, &AI_HURT_BY_TARGET);
    t->exec_hook = llama_hbt_continue_ok;
    t = ai_add_target(e, 2, &AI_LLAMA_DEFEND_TARGET);
    t->type_name = "wolf"; t->i1 = 16; t->b1 = 0; t->b2 = 1; t->f1 = 0.25f;
}

static int llama_follow_leash_dummy(Entity *e) { (void)e; return 0; }

static int horse_get_int(const Entity *e, const char *k, int *o) {
    HorseData *d = HD(e);
    if (!strncmp(k, "horse.", 6)) {
        k += 6;
        if (!strcmp(k, "variant")) { *o = d->variant; return 1; }
        if (!strcmp(k, "saddled")) { *o = hflag(e, HS_SADDLED); return 1; }
        if (!strcmp(k, "chest")) { *o = d->chested; return 1; }
        if (!strcmp(k, "armor")) { *o = horse_armor_type(&d->items[1]); return 1; }
        if (!strcmp(k, "tame")) { *o = hflag(e, HS_TAME); return 1; }
        if (!strcmp(k, "eating")) { *o = hflag(e, HS_EATING); return 1; }
        if (!strcmp(k, "rearing")) { *o = hflag(e, HS_REARING); return 1; }
        if (!strcmp(k, "type")) { *o = d->htype; return 1; }
        if (!strcmp(k, "tail_counter")) { *o = d->tail_counter; return 1; }   /* ModelHorse: the tail flick */
        return 0;
    }
    if (!strncmp(k, "llama.", 6)) {
        k += 6;
        if (!strcmp(k, "variant")) { *o = clampi(d->variant, 0, 3); return 1; }
        if (!strcmp(k, "strength")) { *o = d->strength; return 1; }
        if (!strcmp(k, "carpet")) { *o = d->carpet_color; return 1; }
        if (!strcmp(k, "chest")) { *o = d->chested; return 1; }
    }
    return 0;
}
static int horse_get_float(const Entity *e, const char *k, float *o) {
    HorseData *d = HD(e);
    if (!strcmp(k, "horse.grass_eat")) { *o = d->head_lean; return 1; }
    if (!strcmp(k, "horse.prev_grass_eat")) { *o = d->prev_head_lean; return 1; }
    if (!strcmp(k, "horse.rear")) { *o = d->rearing; return 1; }
    if (!strcmp(k, "horse.prev_rear")) { *o = d->prev_rearing; return 1; }
    if (!strcmp(k, "horse.mouth")) { *o = d->mouth; return 1; }
    if (!strcmp(k, "horse.prev_mouth")) { *o = d->prev_mouth; return 1; }
    if (!strcmp(k, "horse.jump_power")) { *o = d->jump_power; return 1; }
    return 0;
}
static int horse_can_leash(Entity *e, Entity *p) { (void)p; return horse_creature_attr(e) != CREATURE_UNDEAD; }

#define HORSE_VT_COMMON \

/* client-side (network) state; "horse.status" is the raw AbstractHorse STATUS byte */
static int horse_set_int(Entity *e, const char *k, int v) {
    HorseData *d = HD(e);
    if (!strcmp(k, "horse.status")) { d->status = v & 0xFF; e->lv->tamed = (v & HS_TAME) != 0; return 1; }
    if (!strcmp(k, "horse.eating")) { hset(e, HS_EATING, v != 0); return 1; }
    if (!strcmp(k, "horse.tame")) { hset(e, HS_TAME, v != 0); return 1; }   /* audit: AbstractHorse.setHorseTamed (skeleton trap riders) */
    if (!strcmp(k, "horse.variant") || !strcmp(k, "llama.variant")) { d->variant = v; return 1; }
    if (!strcmp(k, "horse.chest") || !strcmp(k, "llama.chest")) { d->chested = v != 0; return 1; }
    if (!strcmp(k, "horse.armor")) {
        stack_free(&d->items[1]);
        memset(&d->items[1], 0, sizeof d->items[1]);
        if (v >= 1 && v <= 3) d->items[1] = stack_make(416 + v, 1, 0);
        return 1;
    }
    if (!strcmp(k, "llama.strength")) { d->strength = v; return 1; }
    if (!strcmp(k, "llama.carpet")) {
        d->carpet_color = v < 0 || v > 15 ? -1 : v;
        stack_free(&d->items[1]);
        memset(&d->items[1], 0, sizeof d->items[1]);
        if (d->carpet_color >= 0) d->items[1] = stack_make(ID_CARPET, 1, d->carpet_color);
        return 1;
    }
    return 0;
}
static int horse_replace_item(Entity *e, int slot, ItemStack *st);
#define HORSE_BASE(ctor) \
    .construct = ctor, .set_scale_for_age = horse_scale, .free_data = horse_free, .can_be_pushed = horse_can_be_pushed, \
    .fall = horse_fall, .attack_from = horse_attack_from, .ambient_sound = horse_ambient, .hurt_sound = horse_hurt, \
    .death_sound = horse_death, .step_sound = horse_step, .sound_volume = horse_volume, .talk_interval = horse_talk, \
    .max_spawned_in_chunk = horse_max_spawned, .process_interact = horse_interact, .is_movement_blocked = horse_movement_blocked, \
    .on_death = horse_on_death, .living_update = horse_living_update, .tick = horse_tick, .client_tick = horse_client_tick, \
    .travel = horse_travel, \
    .update_passenger = horse_update_passenger, .mounted_y_offset = horse_mounted, .eye_height = horse_eye, \
    .creature_attribute = horse_creature_attr, .is_breeding_item = horse_breeding, .controlling_passenger = first_passenger, \
    .can_mate_with = horse_can_mate, .create_child = horse_child, .on_initial_spawn = horse_initial, .loot_table = horse_loot, \
    .read_nbt = horse_read, .write_nbt = horse_write, .get_int = horse_get_int, .get_float = horse_get_float, .set_int = horse_set_int, .can_be_leashed = horse_can_leash, \
    .replace_item = horse_replace_item

const EntityVT HORSE_VT = {HORSE_BASE(horse_construct)};
const EntityVT DONKEY_VT = {HORSE_BASE(donkey_construct)};
const EntityVT MULE_VT = {HORSE_BASE(mule_construct)};
const EntityVT ZOMBIE_HORSE_VT = {HORSE_BASE(zombie_horse_construct)};
const EntityVT SKELETON_HORSE_VT = {HORSE_BASE(skeleton_horse_construct)};
const EntityVT LLAMA_VT = {HORSE_BASE(llama_construct), .ranged_attack = llama_ranged};

/* ================================================================== parrot */
typedef struct {
    int variant, ride_cooldown; float flap, flap_speed, o_flap_speed, o_flap, flapping;
    int party, has_jukebox, jx, jy, jz;   /* partyParrot, jukeboxPosition */
} ParrotData;
static const int PARROT_ITEMS[] = {295, 362, 361, 435};

static void parrot_construct(Entity *e) {
    ParrotData *d = DATA(e, ParrotData);
    ageable_set_size(e, 0.5f, 0.9f);
    d->flapping = 1.0f;   /* audit: the variant is rolled in onInitialSpawn (parrot_initial), 0 otherwise */
    living_register_attr(e, ATTR_FLYING_SPEED, (double)0.4f);
    living_set_base(e, ATTR_MAX_HEALTH, 6.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.2f);
    e->health = 6.0f;
    Navigator *n = &e->lv->nav;
    n->can_open_doors = 0; n->can_swim = 1; n->can_enter_doors = 1;
    ai_add(e, 0, &AI_PANIC)->speed = 1.25;
    ai_add(e, 0, &AI_SWIMMING);
    watch(e, 1, "player", 8.0f);
    ai_add(e, 2, &AI_SIT);
    AITask *t = ai_add(e, 2, &AI_FOLLOW_OWNER); t->speed = 1.0; t->f1 = 5.0f; t->f2 = 1.0f; t->b1 = 1;
    ai_add(e, 2, &AI_WANDER_FLYING)->speed = 1.0;
    ai_add(e, 3, &AI_LAND_ON_OWNERS_SHOULDER);
    t = ai_add(e, 3, &AI_FOLLOW); t->speed = 1.0; t->f1 = 3.0f; t->f2 = 7.0f;
}

int parrot_can_sit_on_shoulder(Entity *e) { return DATA(e, ParrotData)->ride_cooldown > 100; }

/* EntityShoulderRiding.setEntityOnShoulder: the parrot is serialised into one of the player's shoulder slots and
 * removed from the world (it is recreated by player_spawn_shoulder_entities). */
int parrot_set_on_shoulder(Entity *e, Entity *player) {
    if (!player || player->kind != ENT_PLAYER) return 0;
    Nbt *tag = entity_to_nbt(e, NULL);
    if (!tag) return 0;
    nbt_set_string(tag, "id", entity_type_name(e));
    if (!player_add_shoulder_entity(player, tag)) return 0;   /* takes ownership either way */
    entity_set_dead(e);
    return 1;
}

static void parrot_tick(Entity *e) { DATA(e, ParrotData)->ride_cooldown++; living_tick(e); }

static const char *const MIMIC[][2] = {
    {"blaze", "entity.parrot.imitate.blaze"}, {"cave_spider", "entity.parrot.imitate.spider"}, {"creeper", "entity.parrot.imitate.creeper"},
    {"elder_guardian", "entity.parrot.imitate.elder_guardian"}, {"ender_dragon", "entity.parrot.imitate.enderdragon"},
    {"enderman", "entity.parrot.imitate.enderman"}, {"endermite", "entity.parrot.imitate.endermite"},
    {"evocation_illager", "entity.parrot.imitate.evocation_illager"}, {"ghast", "entity.parrot.imitate.ghast"}, {"husk", "entity.parrot.imitate.husk"},
    {"illusion_illager", "entity.parrot.imitate.illusion_illager"}, {"magma_cube", "entity.parrot.imitate.magmacube"},
    {"zombie_pigman", "entity.parrot.imitate.zombie_pigman"}, {"polar_bear", "entity.parrot.imitate.polar_bear"},
    {"shulker", "entity.parrot.imitate.shulker"}, {"silverfish", "entity.parrot.imitate.silverfish"}, {"skeleton", "entity.parrot.imitate.skeleton"},
    {"slime", "entity.parrot.imitate.slime"}, {"spider", "entity.parrot.imitate.spider"}, {"stray", "entity.parrot.imitate.stray"},
    {"vex", "entity.parrot.imitate.vex"}, {"vindication_illager", "entity.parrot.imitate.vindication_illager"}, {"witch", "entity.parrot.imitate.witch"},
    {"wither", "entity.parrot.imitate.wither"}, {"wither_skeleton", "entity.parrot.imitate.wither_skeleton"}, {"wolf", "entity.parrot.imitate.wolf"},
    {"zombie", "entity.parrot.imitate.zombie"}, {"zombie_villager", "entity.parrot.imitate.zombie_villager"}};

static const char *mimic_sound(const Entity *o) {
    for (size_t i = 0; i < sizeof MIMIC / sizeof MIMIC[0]; i++) if (entity_is_type(o, MIMIC[i][0])) return MIMIC[i][1];
    return NULL;
}
static int mimic_filter(Entity *o, void *ctx) { (void)ctx; return o->lv && o->lv->is_mob && mimic_sound(o) != NULL; }

/* EntityParrot.getPitch(Random) */
static float parrot_pitch(JRandom *r) { float a = jr_next_float(r), b = jr_next_float(r); return (a - b) * 0.2f + 1.0f; }

/* new ArrayList(IMITATION_SOUND_EVENTS.keySet()) order: fastutil Int2ObjectOpenHashMap(32) = 64 slots, slot
 * HashCommon.mix(id) & 63 (mix: h = id * 0x9E3779B9; h ^ h >>> 16) with linear probing, iterated from the top slot
 * down; keys are the EntityList ids. Built once. */
static int g_mimic_order[32], g_mimic_order_n = -1;
static void mimic_build_order(void) {
    int key[64] = {0}, idx[64] = {0};
    for (int i = 0; i < (int)(sizeof MIMIC / sizeof MIMIC[0]); i++) {
        const EntityType *t = entity_type_by_name(MIMIC[i][0]);
        int k = t ? t->legacy_id : 0;
        if (k <= 0) continue;
        uint32_t h = (uint32_t)k * 0x9E3779B9u;
        h ^= h >> 16;
        int pos = (int)(h & 63u);
        while (key[pos] && key[pos] != k) pos = (pos + 1) & 63;
        key[pos] = k;
        idx[pos] = i;
    }
    g_mimic_order_n = 0;
    for (int pos = 63; pos >= 0; pos--) if (key[pos]) g_mimic_order[g_mimic_order_n++] = idx[pos];
}
/* EntityParrot.getAmbientSound(Random): 1 in 1000 is a random imitation. audit: always returned the plain ambient */
static const char *parrot_ambient_for(JRandom *r) {
    if (jr_next_int_n(r, 1000) == 0) {
        if (g_mimic_order_n < 0) mimic_build_order();
        if (g_mimic_order_n > 0) return MIMIC[g_mimic_order[jr_next_int_n(r, g_mimic_order_n)]][1];
    }
    return "entity.parrot.ambient";
}
/* test hook: the i-th entry of the imitation key order (entity name) */
const char *parrot_mimic_key_at(int i) {
    if (g_mimic_order_n < 0) mimic_build_order();
    return i >= 0 && i < g_mimic_order_n ? MIMIC[g_mimic_order[i]][0] : NULL;
}

static int sound_category_of(const Entity *e) { return e->kind == ENT_PLAYER ? SC_PLAYERS : SC_NEUTRAL; }

/* EntityParrot.playMimicSound(world, entity) (world.rand; the sound plays at the entity in its category) */
static int parrot_play_mimic(World *w, Entity *e) {
    if (e->silent || jr_next_int_n(&w->rand, 50) != 0) return 0;
    Entity *local[64], **list;
    int n;
    list = living_query_all(w, NULL, aabb_grow(e->bb, 20.0, 20.0, 20.0), mimic_filter, NULL, local, 64, &n);
    Entity *o = n > 0 ? list[jr_next_int_n(&w->rand, n)] : NULL;   /* rand.nextInt(list.size()) of the whole list */
    if (list != local) free(list);
    if (!o || o->silent) return 0;
    world_play_sound(w, NULL, e->posX, e->posY, e->posZ, mimic_sound(o), sound_category_of(e), 0.7f, parrot_pitch(&w->rand));
    return 1;
}

/* EntityParrot.playAmbientSound(world, entity): EntityPlayer.playShoulderEntityAmbientSound for a parrot on a
 * shoulder (entity = the player) */
void parrot_play_ambient_sound(World *w, Entity *entity) {
    if (entity->silent || parrot_play_mimic(w, entity) || jr_next_int_n(&w->rand, 200) != 0) return;
    const char *snd = parrot_ambient_for(&w->rand);
    float pitch = parrot_pitch(&w->rand);
    world_play_sound(w, NULL, entity->posX, entity->posY, entity->posZ, snd, sound_category_of(entity), 1.0f, pitch);
}

/* RenderGlobal.playRecord -> setPartying(pos, playing) on every EntityLivingBase in AxisAlignedBB(pos).grow(3);
 * only EntityParrot overrides setPartying */
void parrot_set_partying_near(World *w, int x, int y, int z, int playing) {
    Entity *local[128], **list;
    int n;
    list = living_query_all(w, NULL, aabb(x - 3.0, y - 3.0, z - 3.0, x + 4.0, y + 4.0, z + 4.0), NULL, NULL, local, 128, &n);
    for (int i = 0; i < n; i++) {
        if (!entity_is_type(list[i], "parrot") || !list[i]->data) continue;
        ParrotData *d = DATA(list[i], ParrotData);
        d->has_jukebox = 1; d->jx = x; d->jy = y; d->jz = z;
        d->party = playing != 0;
    }
    if (list != local) free(list);
}

/* EntityParrot.onLivingUpdate before super: jukeboxPosition == null || distanceSq(pos) > 12 || not a jukebox any
 * more: stop dancing (the client's own record player sets partying, parrot_set_partying_near) */
static void parrot_check_jukebox(Entity *e) {
    ParrotData *pd = DATA(e, ParrotData);
    if (!pd->has_jukebox) pd->party = 0;
    else {
        double dx = pd->jx - e->posX, dy = pd->jy - e->posY, dz = pd->jz - e->posZ;
        if (dx * dx + dy * dy + dz * dz > 12.0 || BS_ID(world_get_state(e->world, pd->jx, pd->jy, pd->jz)) != ID_JUKEBOX) {
            pd->party = 0;
            pd->has_jukebox = 0;
        }
    }
}

/* EntityParrot.calculateFlapping, both sides */
static void parrot_calc_flap(Entity *e) {
    ParrotData *d = DATA(e, ParrotData);
    d->o_flap = d->flap;
    d->o_flap_speed = d->flap_speed;
    d->flap_speed = (float)((double)d->flap_speed + (double)(e->onGround ? -1 : 4) * 0.3);
    d->flap_speed = clampf(d->flap_speed, 0.0f, 1.0f);
    if (!e->onGround && d->flapping < 1.0f) d->flapping = 1.0f;
    d->flapping = (float)((double)d->flapping * 0.9);
    if (!e->onGround && e->motionY < 0.0) e->motionY *= 0.6;
    d->flap += d->flapping * 2.0f;
}

static void parrot_living_update(Entity *e) {
    parrot_play_mimic(e->world, e);
    parrot_check_jukebox(e);
    living_on_living_update(e);
    parrot_calc_flap(e);
}

/* EntityParrot.onLivingUpdate on a client: playMimicSound plays nothing there (WorldClient.playSound with a null
 * player), the rest is the same */
static void parrot_client_tick(Entity *e) {
    parrot_check_jukebox(e);
    parrot_calc_flap(e);
}

static int parrot_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    Living *lv = e->lv;
    if (!lv->tamed && !stack_empty(st) && (st->id == PARROT_ITEMS[0] || st->id == PARROT_ITEMS[1] || st->id == PARROT_ITEMS[2] || st->id == PARROT_ITEMS[3])) {
        shrink(player, st);
        if (!e->silent) entity_play_sound(e, "entity.parrot.eat", 1.0f, 1.0f + (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f);
        if (e->world->is_remote) return 1;   /* [particles] the taming and its effect are the server's (!world.isRemote) */
        if (jr_next_int_n(R(e), 10) == 0 && mods_event_animal_tame(e, player)) { tameable_set_tamed_by(e, player); tameable_play_tame_effect(e, 1); }
        else tameable_play_tame_effect(e, 0);
        return 1;
    }
    if (!stack_empty(st) && st->id == 357) {
        shrink(player, st);
        entity_add_potion(e, EFF_POISON, 900, 0, 0, 1);
        if (entity_is_creative(player) || !e->invulnerable) { DamageSource s = ds_player(player); entity_attack_from(e, &s, 3.4028235E38f); }
        return 1;
    }
    if (e->onGround && lv->tamed && tameable_owner(e) == player) lv->ai_sit_flag = !lv->sitting;
    return animal_process_interact(e, player, hand);   /* audit: super.processInteract (was return 0) */
}
static void parrot_initial(Entity *e, float c) {
    DATA(e, ParrotData)->variant = jr_next_int_n(R(e), 5);   /* before super.onInitialSpawn */
    living_on_initial_spawn(e, c);
}
/* EntityParrot.collideWithEntity: players are skipped */
static int parrot_collide_with(Entity *e, Entity *o) { (void)e; return o && o->kind == ENT_PLAYER; }

static int parrot_can_spawn(Entity *e) {
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    const Block *b = bs_block(world_get_state(e->world, x, y - 1, z));
    int leaves = b->id == ID_LEAVES || b->id == ID_LEAVES2, log = b->id == ID_LOG || b->id == ID_LOG2;
    return leaves || b->id == ID_GRASS || log || (b->id == 0 && world_get_light(e->world, x, y, z, 0) > 8 && living_can_spawn_here_default(e));
}
static int parrot_attack_as_mob(Entity *e, Entity *t) { DamageSource s = ds_mob(e); return entity_attack_from(t, &s, 3.0f); }
static int parrot_attack_from(Entity *e, const DamageSource *s, float f) {
    /* Entity.isEntityInvulnerable: void damage passes too (audit: OUT_OF_WORLD was missing) */
    if (e->invulnerable && s->type != DMG_OUT_OF_WORLD && !(s->flags & DS_CREATIVE)) return 0;
    e->lv->ai_sit_flag = 0;
    return living_attack_from(e, s, f);
}
static const char *parrot_ambient(Entity *e) { return parrot_ambient_for(R(e)); }
static const char *parrot_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.parrot.hurt"; }
static const char *parrot_death(Entity *e) { (void)e; return "entity.parrot.death"; }
static void parrot_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; entity_play_sound(e, "entity.parrot.step", 0.15f, 1.0f); }
static float parrot_eye(const Entity *e) { return e->height * 0.6f; }
static int parrot_breeding(Entity *e, const ItemStack *s) { (void)e; (void)s; return 0; }
static int parrot_can_mate(Entity *e, Entity *o) { (void)e; (void)o; return 0; }
static void no_fall(Entity *e, float d, float m) { (void)e; (void)d; (void)m; }
static int always_push(const Entity *e) { (void)e; return 1; }   /* EntityParrot.canBePushed: true (audit: was !isDead) */
static void parrot_read(Entity *e, const Nbt *t) { DATA(e, ParrotData)->variant = (int)nbt_int(t, "Variant", 0); }
static void parrot_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "Variant", DATA(e, ParrotData)->variant); }
static const char *parrot_loot(Entity *e) { (void)e; return "minecraft:entities/parrot"; }
static int parrot_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "parrot.variant")) { *o = clampi(DATA(e, ParrotData)->variant, 0, 4); return 1; }
    if (!strcmp(k, "parrot.party")) { *o = DATA(e, ParrotData)->party; return 1; }
    return 0;
}
static int parrot_get_float(const Entity *e, const char *k, float *o) {
    ParrotData *d = DATA(e, ParrotData);
    if (!strcmp(k, "parrot.flap")) { *o = d->flap; return 1; }
    if (!strcmp(k, "parrot.prev_flap")) { *o = d->o_flap; return 1; }
    if (!strcmp(k, "parrot.flap_speed")) { *o = d->flap_speed; return 1; }
    if (!strcmp(k, "parrot.prev_flap_speed")) { *o = d->o_flap_speed; return 1; }
    return 0;
}

static int parrot_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "parrot.variant")) { DATA(e, ParrotData)->variant = v; return 1; }
    return 0;
}
const EntityVT PARROT_VT = {
    .construct = parrot_construct, .tick = parrot_tick, .living_update = parrot_living_update, .client_tick = parrot_client_tick,
    .process_interact = parrot_interact,
    .can_spawn_here = parrot_can_spawn, .attack_entity_as_mob = parrot_attack_as_mob, .attack_from = parrot_attack_from,
    .ambient_sound = parrot_ambient, .hurt_sound = parrot_hurt, .death_sound = parrot_death, .step_sound = parrot_step,
    .eye_height = parrot_eye, .is_breeding_item = parrot_breeding, .can_mate_with = parrot_can_mate, .fall = no_fall,
    .can_be_pushed = always_push, .read_nbt = parrot_read, .write_nbt = parrot_write, .loot_table = parrot_loot,
    .get_int = parrot_get_int, .get_float = parrot_get_float, .set_int = parrot_set_int, .move_helper = living_fly_move_helper, .nav_kind = NAV_FLYING,
    .on_initial_spawn = parrot_initial, .skip_collide_with = parrot_collide_with,
};

/* ================================================================== bat */
typedef struct { int flags, has_spawn, sx, sy, sz; } BatData;

static void bat_construct(Entity *e) {
    entity_set_size(e, 0.5f, 0.9f);
    DATA(e, BatData)->flags = 1;
    living_set_base(e, ATTR_MAX_HEALTH, 6.0);
    e->health = 6.0f;
}
static int bat_hanging(const Entity *e) { return (DATA(e, BatData)->flags & 1) != 0; }
static void bat_set_hanging(Entity *e, int h) { if (h) DATA(e, BatData)->flags |= 1; else DATA(e, BatData)->flags &= ~1; }

static void bat_tick(Entity *e) {
    living_tick(e);
    if (e->isDead) return;
    if (bat_hanging(e)) {
        e->motionX = e->motionY = e->motionZ = 0.0;
        e->posY = (double)floor_i(e->posY) + 1.0 - (double)e->height;
    } else {
        e->motionY *= (double)0.6f;
    }
}

/* World.getNearestPlayerNotCreative(this, 4.0) = getClosestPlayer(.., 4.0, CAN_AI_TARGET): the nearest player that is
 * neither creative nor spectator. audit: took the nearest non-spectator and then rejected it when creative, so a
 * creative player standing closer hid a survival one. */
static int bat_player_near(Entity *e) {
    World *w = e->world;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER || !p->player || entity_is_spectator(p) || entity_is_creative(p)) continue;
        if (entity_dist_sq_xyz(p, e->posX, e->posY, e->posZ) < 16.0) return 1;
    }
    return 0;
}

static void bat_update_ai(Entity *e) {
    BatData *d = DATA(e, BatData);
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    if (bat_hanging(e)) {
        if (blk_is_normal_cube(world_get_state(w, x, y + 1, z))) {
            if (jr_next_int_n(R(e), 200) == 0) e->rotationYawHead = (float)jr_next_int_n(R(e), 360);
            if (bat_player_near(e)) { bat_set_hanging(e, 0); world_play_event(w, NULL, 1025, x, y, z, 0); }
        } else {
            bat_set_hanging(e, 0);
            world_play_event(w, NULL, 1025, x, y, z, 0);
        }
        return;
    }
    if (d->has_spawn && !(world_is_air(w, d->sx, d->sy, d->sz) && d->sy >= 1)) d->has_spawn = 0;
    if (!d->has_spawn || jr_next_int_n(R(e), 30) == 0 ||
        (double)((d->sx - (int)e->posX) * (d->sx - (int)e->posX) + (d->sy - (int)e->posY) * (d->sy - (int)e->posY) + (d->sz - (int)e->posZ) * (d->sz - (int)e->posZ)) < 4.0) {
        int a = jr_next_int_n(R(e), 7), b = jr_next_int_n(R(e), 7);   /* audit: RNG calls sequenced */
        d->sx = (int)e->posX + a - b;
        d->sy = (int)e->posY + jr_next_int_n(R(e), 6) - 2;
        a = jr_next_int_n(R(e), 7); b = jr_next_int_n(R(e), 7);
        d->sz = (int)e->posZ + a - b;
        d->has_spawn = 1;
    }
    double dx = (double)d->sx + 0.5 - e->posX, dy = (double)d->sy + 0.1 - e->posY, dz = (double)d->sz + 0.5 - e->posZ;
    e->motionX += ((dx > 0 ? 1 : dx < 0 ? -1 : 0) * 0.5 - e->motionX) * (double)0.1f;
    e->motionY += ((dy > 0 ? 1 : dy < 0 ? -1 : 0) * (double)0.7f - e->motionY) * (double)0.1f;
    e->motionZ += ((dz > 0 ? 1 : dz < 0 ? -1 : 0) * 0.5 - e->motionZ) * (double)0.1f;
    float yaw = (float)(mh_atan2(e->motionZ, e->motionX) * 57.2957763671875) - 90.0f;
    float dyaw = wrapf(yaw - e->rotationYaw);
    e->moveForward = 0.5f;
    e->rotationYaw += dyaw;
    if (jr_next_int_n(R(e), 100) == 0 && blk_is_normal_cube(world_get_state(w, x, y + 1, z))) bat_set_hanging(e, 1);
}

static int bat_attack_from(Entity *e, const DamageSource *s, float f) {
    /* Entity.isEntityInvulnerable: void damage passes too (audit: OUT_OF_WORLD was missing) */
    if (e->invulnerable && s->type != DMG_OUT_OF_WORLD && !(s->flags & DS_CREATIVE)) return 0;
    if (bat_hanging(e)) bat_set_hanging(e, 0);
    return living_attack_from(e, s, f);
}
static int bat_can_spawn(Entity *e) {
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    if (y >= world_sea_level(e->world)) return 0;
    int n = world_get_light(e->world, x, y, z, 1);
    int n2 = 4;
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm && ((tm->tm_mon + 1 == 10 && tm->tm_mday >= 20) || (tm->tm_mon + 1 == 11 && tm->tm_mday <= 3))) n2 = 7;
    else if (jr_next_bool(R(e))) return 0;
    if (n > jr_next_int_n(R(e), n2)) return 0;
    return living_can_spawn_here_default(e);   /* audit: super.getCanSpawnHere() (EntityLiving: block below) */
}
static float bat_volume(Entity *e) { (void)e; return 0.1f; }
static float bat_pitch(Entity *e) { return ((jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f) * 0.95f; }
static const char *bat_ambient(Entity *e) { return bat_hanging(e) && jr_next_int_n(R(e), 4) != 0 ? NULL : "entity.bat.ambient"; }
static const char *bat_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.bat.hurt"; }
static const char *bat_death(Entity *e) { (void)e; return "entity.bat.death"; }
static int never_push(const Entity *e) { (void)e; return 0; }
static float bat_eye(const Entity *e) { return e->height / 2.0f; }
static void bat_read(Entity *e, const Nbt *t) { DATA(e, BatData)->flags = (int)(nbt_int(t, "BatFlags", 0) & 0xFF); }
static void bat_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_BYTE, "BatFlags", (int8_t)DATA(e, BatData)->flags); }
static const char *bat_loot(Entity *e) { (void)e; return "minecraft:entities/bat"; }
static int bat_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "bat.hanging")) { *o = bat_hanging(e); return 1; } return 0; }
/* EntityBat.collideWithNearbyEntities / collideWithEntity are empty. audit: was an applyEntityCollision override
 * (the bat pushed its neighbours itself and could not be pushed by minecarts) */
static int bat_no_collide(Entity *e, Entity *o) { (void)e; (void)o; return 1; }

static int bat_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "bat.hanging")) { bat_set_hanging(e, v != 0); return 1; }
    return 0;
}
const EntityVT BAT_VT = {
    .construct = bat_construct, .tick = bat_tick, .update_ai_tasks = bat_update_ai, .attack_from = bat_attack_from,
    .can_spawn_here = bat_can_spawn, .sound_volume = bat_volume, .sound_pitch = bat_pitch, .ambient_sound = bat_ambient,
    .hurt_sound = bat_hurt, .death_sound = bat_death, .can_be_pushed = never_push, .fall = no_fall, .eye_height = bat_eye,
    .read_nbt = bat_read, .write_nbt = bat_write, .loot_table = bat_loot, .get_int = bat_get_int, .set_int = bat_set_int, .skip_collide_with = bat_no_collide,
};

/* ================================================================== squid */
typedef struct {
    float pitch, prev_pitch, yaw, prev_yaw, rot, prev_rot, tentacle, last_tentacle;
    float motion_speed, rot_velocity, rotate_speed, vx, vy, vz;
} SquidData;

static int squid_move_exec(Entity *e, AITask *t) { (void)e; (void)t; return 1; }
static void squid_move_update(Entity *e, AITask *t) {
    (void)t;
    SquidData *d = DATA(e, SquidData);
    if (e->lv->idle_time > 100) { d->vx = d->vy = d->vz = 0.0f; }
    else if (jr_next_int_n(R(e), 50) == 0 || !e->inWater || (d->vx == 0.0f && d->vy == 0.0f && d->vz == 0.0f)) {
        float f = jr_next_float(R(e)) * ((float)M_PI * 2.0f);
        d->vx = mh_cos(f) * 0.2f;
        d->vy = -0.1f + jr_next_float(R(e)) * 0.2f;
        d->vz = mh_sin(f) * 0.2f;
    }
}
static const AITaskClass AI_SQUID_MOVE = {"SquidMoveRandom", 0, squid_move_exec, NULL, NULL, NULL, NULL, squid_move_update};

static void squid_construct(Entity *e) {
    SquidData *d = DATA(e, SquidData);
    entity_set_size(e, 0.8f, 0.8f);
    jr_seed(R(e), (int64_t)(1 + e->id));   /* this.rand.setSeed(1 + this.getEntityId()) (id from entity_init) */
    d->rot_velocity = 1.0f / (jr_next_float(R(e)) + 1.0f) * 0.2f;
    living_set_base(e, ATTR_MAX_HEALTH, 10.0);
    e->health = 10.0f;
    ai_add(e, 0, &AI_SQUID_MOVE);
}

/* EntitySquid.onLivingUpdate after super.onLivingUpdate, both sides: the client clamps squidRotation at 2 PI until the
 * server's entity state 19 (squid_handle_status) resets it, and takes its motion from the server instead of the
 * random swim vector */
static void squid_update_animation(Entity *e) {
    SquidData *d = DATA(e, SquidData);
    int remote = e->world && e->world->is_remote;
    d->prev_pitch = d->pitch; d->prev_yaw = d->yaw; d->prev_rot = d->rot; d->last_tentacle = d->tentacle;
    d->rot += d->rot_velocity;
    if ((double)d->rot > M_PI * 2) {
        if (remote) {
            d->rot = (float)M_PI * 2.0f;
        } else {
            d->rot = (float)((double)d->rot - M_PI * 2);
            if (jr_next_int_n(R(e), 10) == 0) d->rot_velocity = 1.0f / (jr_next_float(R(e)) + 1.0f) * 0.2f;
            world_set_entity_state(e, 19);
        }
    }
    if (e->inWater) {
        if (d->rot < (float)M_PI) {
            float f = d->rot / (float)M_PI;
            d->tentacle = mh_sin(f * f * (float)M_PI) * (float)M_PI * 0.25f;
            if ((double)f > 0.75) { d->motion_speed = 1.0f; d->rotate_speed = 1.0f; }
            else d->rotate_speed *= 0.8f;
        } else {
            d->tentacle = 0.0f;
            d->motion_speed *= 0.9f;
            d->rotate_speed *= 0.99f;
        }
        if (!remote) {
            e->motionX = d->vx * d->motion_speed;
            e->motionY = d->vy * d->motion_speed;
            e->motionZ = d->vz * d->motion_speed;
        }
        float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        e->renderYawOffset += (-((float)mh_atan2(e->motionX, e->motionZ)) * 57.295776f - e->renderYawOffset) * 0.1f;
        e->rotationYaw = e->renderYawOffset;
        d->yaw = (float)((double)d->yaw + M_PI * (double)d->rotate_speed * 1.5);
        d->pitch += (-((float)mh_atan2(f, e->motionY)) * 57.295776f - d->pitch) * 0.1f;
    } else {
        d->tentacle = absf(mh_sin(d->rot)) * (float)M_PI * 0.25f;
        if (!remote) {
            e->motionX = 0.0; e->motionZ = 0.0;
            int lev = entity_potion_amplifier(e, EFF_LEVITATION);
            if (lev >= 0) e->motionY += 0.05 * (double)(lev + 1) - e->motionY;
            else if (!e->no_gravity) e->motionY -= 0.08;
            e->motionY *= (double)0.98f;
        }
        d->pitch = (float)((double)d->pitch + (double)(-90.0f - d->pitch) * 0.02);
    }
}

static void squid_living_update(Entity *e) {
    living_on_living_update(e);
    squid_update_animation(e);
}

/* EntitySquid.handleStatusUpdate(19), the server's wrap of squidRotation (from world_set_entity_state) */
void squid_handle_status(Entity *e, int state) {
    if (state == 19 && e->world && e->world->is_remote && entity_is_type(e, "squid") && e->data) DATA(e, SquidData)->rot = 0.0f;
}

static void squid_travel(Entity *e, float s, float v, float f) { (void)s; (void)v; (void)f; entity_move(e, 0, e->motionX, e->motionY, e->motionZ); }
static int squid_can_spawn(Entity *e) { return e->posY > 45.0 && e->posY < (double)world_sea_level(e->world); }
static float squid_eye(const Entity *e) { return e->height * 0.5f; }
static const char *squid_ambient(Entity *e) { (void)e; return "entity.squid.ambient"; }
static const char *squid_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.squid.hurt"; }
static const char *squid_death(Entity *e) { (void)e; return "entity.squid.death"; }
static float squid_volume(Entity *e) { (void)e; return 0.4f; }
static const char *squid_loot(Entity *e) { (void)e; return "minecraft:entities/squid"; }
static int squid_breathe(Entity *e) { (void)e; return 1; }
static int squid_get_float(const Entity *e, const char *k, float *o) {
    SquidData *d = DATA(e, SquidData);
    if (strncmp(k, "squid.", 6)) return 0;
    k += 6;
    if (!strcmp(k, "pitch")) { *o = d->pitch; return 1; }
    if (!strcmp(k, "prev_pitch")) { *o = d->prev_pitch; return 1; }
    if (!strcmp(k, "yaw")) { *o = d->yaw; return 1; }
    if (!strcmp(k, "prev_yaw")) { *o = d->prev_yaw; return 1; }
    if (!strcmp(k, "roll")) { *o = d->rot; return 1; }
    if (!strcmp(k, "prev_roll")) { *o = d->prev_rot; return 1; }
    if (!strcmp(k, "tentacle")) { *o = d->tentacle; return 1; }
    if (!strcmp(k, "prev_tentacle")) { *o = d->last_tentacle; return 1; }
    return 0;
}

const EntityVT SQUID_VT = {
    .construct = squid_construct, .living_update = squid_living_update, .client_tick = squid_update_animation,
    .travel = squid_travel, .can_spawn_here = squid_can_spawn,
    .eye_height = squid_eye, .ambient_sound = squid_ambient, .hurt_sound = squid_hurt, .death_sound = squid_death,
    .sound_volume = squid_volume, .loot_table = squid_loot, .can_breathe_underwater = squid_breathe, .get_float = squid_get_float,
    .nav_kind = NAV_SWIMMER,
};

/* ================================================================== polar bear */
typedef struct { int standing, warning_ticks; float stand, prev_stand; } BearData;

static int bear_is_child(Entity *e) { return e->lv->growing_age < 0; }
static void bear_warning(Entity *e) {
    BearData *d = DATA(e, BearData);
    if (d->warning_ticks <= 0) { entity_play_sound(e, "entity.polar_bear.warning", 1.0f, 1.0f); d->warning_ticks = 40; }
}
static void bear_attack_hook(Entity *e, AITask *t, Entity *tg, double d) {
    BearData *b = DATA(e, BearData);
    double reach = (double)(4.0f + tg->width);   /* getAttackReachSqr: float sum (audit: was a double sum) */
    if (d <= reach && t->timer2 <= 0) {
        t->timer2 = 20;
        entity_vt(e)->attack_entity_as_mob(e, tg);
        b->standing = 0;
    } else if (d <= reach * 2.0) {
        if (t->timer2 <= 0) { b->standing = 0; t->timer2 = 20; }
        if (t->timer2 <= 10) { b->standing = 1; bear_warning(e); }
    } else {
        t->timer2 = 20;
        b->standing = 0;
    }
}
static void bear_melee_reset(Entity *e, AITask *t) { (void)t; DATA(e, BearData)->standing = 0; }
static int bear_panic_exec(Entity *e, AITask *t) { (void)t; return bear_is_child(e) || entity_is_burning(e); }
/* EntityPolarBear.AIAttackPlayer: NearestAttackableTarget<EntityPlayer>(20, checkSight, nearbyOnly), range x0.5
 * (10 blocks); only fires with a cub within bb.grow(8, 4, 8); an adult clears its attack target whenever it fails
 * (a cub just returns false). audit: was the full 20-block range, the cub scan ran before the 1-in-20 roll and a
 * failed roll kept the target. */
static int bear_attack_player_exec(Entity *e, AITask *t) {
    if (bear_is_child(e)) return 0;
    if (scaled_nat_find(e, t)) {
        Entity *local[64], **list;
        int n, cub = 0;
        list = living_query_all(e->world, NULL, aabb_grow(e->bb, 8.0, 4.0, 8.0), NULL, NULL, local, 64, &n);
        for (int i = 0; i < n && !cub; i++) cub = entity_is_type(list[i], "polar_bear") && list[i]->lv->growing_age < 0;
        if (list != local) free(list);
        if (cub) return 1;
    }
    entity_vt(e)->set_attack_target(e, NULL);
    return 0;
}
static const AITaskClass AI_BEAR_ATTACK_PLAYER = {"NearestAttackableTarget", 1, bear_attack_player_exec, scaled_cont, NULL, scaled_start, scaled_reset, NULL};
/* EntityPolarBear.AIHurtByTarget.setEntityAttackTarget: only adult bears take the target a cub calls for */
static void bear_hbt_set_target(Entity *o, AITask *t, Entity *target, double d) {
    (void)t; (void)d;
    if (entity_is_type(o, "polar_bear") && !bear_is_child(o)) entity_vt(o)->set_attack_target(o, target);
}

static void bear_construct(Entity *e) {
    ageable_set_size(e, 1.3f, 1.4f);
    living_set_base(e, ATTR_MAX_HEALTH, 30.0);
    living_set_base(e, ATTR_FOLLOW_RANGE, 20.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    living_register_attr(e, ATTR_ATTACK_DAMAGE, 6.0);
    e->health = 30.0f;
    ai_add(e, 0, &AI_SWIMMING);
    /* f1 4: AIMeleeAttack.getAttackReachSqr = 4 + target width (the attack itself is bear_attack_hook) */
    AITask *t = ai_add(e, 1, &AI_ATTACK_MELEE); t->speed = 1.25; t->b1 = 1; t->f1 = 4.0f; t->attack_hook = bear_attack_hook; t->reset_hook = bear_melee_reset;
    t = ai_add(e, 1, &AI_PANIC); t->speed = 2.0; t->exec_hook = bear_panic_exec;
    ai_add(e, 4, &AI_FOLLOW_PARENT)->speed = 1.25;
    ai_add(e, 5, &AI_WANDER)->speed = 1.0;
    watch(e, 6, "player", 6.0f);
    ai_add(e, 7, &AI_LOOK_IDLE);
    /* i1 2: EntityPolarBear.AIHurtByTarget (no call for help; a hurt cub alerts the adults and drops its target) */
    t = ai_add_target(e, 1, &AI_HURT_BY_TARGET); t->i1 = 2; t->attack_hook = bear_hbt_set_target;
    t = ai_add_target(e, 2, &AI_BEAR_ATTACK_PLAYER); t->type_name = "player"; t->i1 = 20; t->b1 = 1; t->b2 = 1; t->f1 = 0.5f;
}

/* EntityPolarBear.onUpdate after super.onUpdate: the stand animation (vanilla's isRemote branch; the server's copy
 * keeps one too) and the warning sound cooldown */
static void bear_update_stand(Entity *e) {
    BearData *d = DATA(e, BearData);
    d->prev_stand = d->stand;
    d->stand = d->standing ? clampf(d->stand + 1.0f, 0.0f, 6.0f) : clampf(d->stand - 1.0f, 0.0f, 6.0f);
    if (d->warning_ticks > 0) d->warning_ticks--;
}
static void bear_tick(Entity *e) {
    living_tick(e);
    bear_update_stand(e);
}
static int bear_attack_as_mob(Entity *e, Entity *t) {
    DamageSource s = ds_mob(e);
    int ok = entity_attack_from(t, &s, (float)(int)entity_attribute(e, ATTR_ATTACK_DAMAGE));
    if (ok && entity_is_living(t)) combat_apply_thorns(t, e);
    return ok;
}
static const char *bear_ambient(Entity *e) { return bear_is_child(e) ? "entity.polar_bear.baby_ambient" : "entity.polar_bear.ambient"; }
static const char *bear_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.polar_bear.hurt"; }
static const char *bear_death(Entity *e) { (void)e; return "entity.polar_bear.death"; }
static void bear_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; entity_play_sound(e, "entity.polar_bear.step", 0.15f, 1.0f); }
static const char *bear_loot(Entity *e) { (void)e; return "minecraft:entities/polar_bear"; }
static float bear_water(Entity *e) { (void)e; return 0.98f; }
static Entity *bear_child(Entity *e, Entity *m) { (void)m; return entity_create(e->world, e->type); }
static int bear_breeding(Entity *e, const ItemStack *s) { (void)e; (void)s; return 0; }
/* EntityPolarBear.onInitialSpawn does not call super (no follow-range spawn bonus, no left-handed roll). The first
 * bear of a spawner pack stores a GroupData with madeParent = true and stays adult; the later ones are cubs.
 * audit: called EntityLiving.onInitialSpawn. */
static void bear_initial(Entity *e, float c) {
    (void)c;
    SpawnGroupData *g = entity_spawn_group();
    if (g && g->kind == SGD_POLAR_BEAR) {
        if (g->value) ageable_set_growing_age(e, -24000);
    } else if (g) {
        g->kind = SGD_POLAR_BEAR; g->value = 1;
    }
}
static int bear_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "polar_bear.standing")) { *o = DATA(e, BearData)->standing; return 1; } return 0; }
static int bear_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "polar_bear.stand")) { *o = DATA(e, BearData)->stand / 6.0f; return 1; }
    if (!strcmp(k, "polar_bear.prev_stand")) { *o = DATA(e, BearData)->prev_stand / 6.0f; return 1; }
    return 0;
}

static int bear_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "polar_bear.standing")) { DATA(e, BearData)->standing = v != 0; return 1; }
    return 0;
}
const EntityVT POLAR_BEAR_VT = {
    .construct = bear_construct, .tick = bear_tick, .client_tick = bear_update_stand, .attack_entity_as_mob = bear_attack_as_mob,
    .ambient_sound = bear_ambient,
    .hurt_sound = bear_hurt, .death_sound = bear_death, .step_sound = bear_step, .loot_table = bear_loot, .water_slow_down = bear_water,
    .create_child = bear_child, .is_breeding_item = bear_breeding, .on_initial_spawn = bear_initial, .get_int = bear_get_int, .set_int = bear_set_int,
    .get_float = bear_get_float,
};

/* ================================================================== villager */
typedef struct {
    int profession, career, career_level, riches, willing, mating, playing, random_tick_divider, time_until_reset;
    int needs_init, looking_for_home, additional_tasks_set, customer_id;
    int last_buyer; int64_t buyer_most, buyer_least;   /* lastBuyingPlayer (kept as the customer's UUID) */
    ItemStack inventory[8];
    MerchantRecipe *recipes; int recipe_count, recipe_cap, has_recipes;
    int village;      /* Village id (village_by_id) */
} VillagerData;

static VillagerData *VD(const Entity *e) { return (VillagerData *)e->data; }
const VillagerModHooks *g_villager_mod_hooks;
/* audit: EntityVillager.getProfession = Math.max(PROFESSION % 6, 0) (the raw value is what setProfession stored).
 * With Forge's professions registered it is Forge's Math.max(PROFESSION, 0): any registered profession. */
static int villager_prof(const Entity *e) {
    if (g_villager_mod_hooks) {
        int p = VD(e)->profession;
        return p > 0 && p < g_villager_mod_hooks->profession_count() ? p : 0;
    }
    int p = VD(e)->profession % 6;
    return p > 0 ? p : 0;
}
/* VillagerRegistry.setRandomProfession: one of every registered profession (vanilla's rand.nextInt(6) without mods) */
static int random_profession(JRandom *r) {
    int n = g_villager_mod_hooks ? g_villager_mod_hooks->profession_count() : 6;
    return jr_next_int_n(r, n > 0 ? n : 6);
}

/* The Village a villager / golem remembers may have been removed by VillageCollection.tick since the last home check.
 * Vanilla keeps the dead object (changes to it are invisible); here the entity keeps the village id, which resolves to
 * NULL once the village is gone (a freed village's memory can never be mistaken for a new one). */
static Village *live_village(World *w, int id) { return village_by_id(w, id); }

enum { TR_EMERALD_FOR_ITEMS, TR_ITEM_FOR_EMERALDS, TR_ITEM_AND_EMERALD_TO_ITEM, TR_ENCHANTED_ITEM, TR_ENCHANTED_BOOK, TR_TREASURE_MAP };
typedef struct { int prof, career, level, kind; const char *item; int meta, p1, p2; const char *item2; int q1, q2; } TradeDef;

static const TradeDef TRADES[] = {
    /* farmer */
    {0, 1, 1, TR_EMERALD_FOR_ITEMS, "wheat", 0, 18, 22, NULL, 0, 0}, {0, 1, 1, TR_EMERALD_FOR_ITEMS, "potato", 0, 15, 19, NULL, 0, 0},
    {0, 1, 1, TR_EMERALD_FOR_ITEMS, "carrot", 0, 15, 19, NULL, 0, 0}, {0, 1, 1, TR_ITEM_FOR_EMERALDS, "bread", 0, -4, -2, NULL, 0, 0},
    {0, 1, 2, TR_EMERALD_FOR_ITEMS, "pumpkin", 0, 8, 13, NULL, 0, 0}, {0, 1, 2, TR_ITEM_FOR_EMERALDS, "pumpkin_pie", 0, -3, -2, NULL, 0, 0},
    {0, 1, 3, TR_EMERALD_FOR_ITEMS, "melon_block", 0, 7, 12, NULL, 0, 0}, {0, 1, 3, TR_ITEM_FOR_EMERALDS, "apple", 0, -7, -5, NULL, 0, 0},
    {0, 1, 4, TR_ITEM_FOR_EMERALDS, "cookie", 0, -10, -6, NULL, 0, 0}, {0, 1, 4, TR_ITEM_FOR_EMERALDS, "cake", 0, 1, 1, NULL, 0, 0},
    /* fisherman */
    {0, 2, 1, TR_EMERALD_FOR_ITEMS, "string", 0, 15, 20, NULL, 0, 0}, {0, 2, 1, TR_EMERALD_FOR_ITEMS, "coal", 0, 16, 24, NULL, 0, 0},
    {0, 2, 1, TR_ITEM_AND_EMERALD_TO_ITEM, "fish", 0, 6, 6, "cooked_fish", 6, 6},
    {0, 2, 2, TR_ENCHANTED_ITEM, "fishing_rod", 0, 7, 8, NULL, 0, 0},
    /* shepherd */
    {0, 3, 1, TR_EMERALD_FOR_ITEMS, "wool", 0, 16, 22, NULL, 0, 0}, {0, 3, 1, TR_ITEM_FOR_EMERALDS, "shears", 0, 3, 4, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 0, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 1, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 2, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 3, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 4, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 5, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 6, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 7, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 8, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 9, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 10, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 11, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 12, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 13, 1, 2, NULL, 0, 0},
    {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 14, 1, 2, NULL, 0, 0}, {0, 3, 2, TR_ITEM_FOR_EMERALDS, "wool", 15, 1, 2, NULL, 0, 0},
    /* fletcher */
    {0, 4, 1, TR_EMERALD_FOR_ITEMS, "string", 0, 15, 20, NULL, 0, 0}, {0, 4, 1, TR_ITEM_FOR_EMERALDS, "arrow", 0, -12, -8, NULL, 0, 0},
    {0, 4, 2, TR_ITEM_FOR_EMERALDS, "bow", 0, 2, 3, NULL, 0, 0}, {0, 4, 2, TR_ITEM_AND_EMERALD_TO_ITEM, "gravel", 0, 10, 10, "flint", 6, 10},
    /* librarian */
    {1, 1, 1, TR_EMERALD_FOR_ITEMS, "paper", 0, 24, 36, NULL, 0, 0}, {1, 1, 1, TR_ENCHANTED_BOOK, NULL, 0, 0, 0, NULL, 0, 0},
    {1, 1, 2, TR_EMERALD_FOR_ITEMS, "book", 0, 8, 10, NULL, 0, 0}, {1, 1, 2, TR_ITEM_FOR_EMERALDS, "compass", 0, 10, 12, NULL, 0, 0},
    {1, 1, 2, TR_ITEM_FOR_EMERALDS, "bookshelf", 0, 3, 4, NULL, 0, 0},
    {1, 1, 3, TR_EMERALD_FOR_ITEMS, "written_book", 0, 2, 2, NULL, 0, 0}, {1, 1, 3, TR_ITEM_FOR_EMERALDS, "clock", 0, 10, 12, NULL, 0, 0},
    {1, 1, 3, TR_ITEM_FOR_EMERALDS, "glass", 0, -5, -3, NULL, 0, 0},
    {1, 1, 4, TR_ENCHANTED_BOOK, NULL, 0, 0, 0, NULL, 0, 0}, {1, 1, 5, TR_ENCHANTED_BOOK, NULL, 0, 0, 0, NULL, 0, 0},
    {1, 1, 6, TR_ITEM_FOR_EMERALDS, "name_tag", 0, 20, 22, NULL, 0, 0},
    /* cartographer */
    {1, 2, 1, TR_EMERALD_FOR_ITEMS, "paper", 0, 24, 36, NULL, 0, 0}, {1, 2, 2, TR_EMERALD_FOR_ITEMS, "compass", 0, 1, 1, NULL, 0, 0},
    {1, 2, 3, TR_ITEM_FOR_EMERALDS, "map", 0, 7, 11, NULL, 0, 0},
    {1, 2, 4, TR_TREASURE_MAP, "Monument", 0, 12, 20, NULL, 0, 0}, {1, 2, 4, TR_TREASURE_MAP, "Mansion", 0, 16, 28, NULL, 0, 0},
    /* cleric */
    {2, 1, 1, TR_EMERALD_FOR_ITEMS, "rotten_flesh", 0, 36, 40, NULL, 0, 0}, {2, 1, 1, TR_EMERALD_FOR_ITEMS, "gold_ingot", 0, 8, 10, NULL, 0, 0},
    {2, 1, 2, TR_ITEM_FOR_EMERALDS, "redstone", 0, -4, -1, NULL, 0, 0}, {2, 1, 2, TR_ITEM_FOR_EMERALDS, "dye", 4, -2, -1, NULL, 0, 0},
    {2, 1, 3, TR_ITEM_FOR_EMERALDS, "ender_pearl", 0, 4, 7, NULL, 0, 0}, {2, 1, 3, TR_ITEM_FOR_EMERALDS, "glowstone", 0, -3, -1, NULL, 0, 0},
    {2, 1, 4, TR_ITEM_FOR_EMERALDS, "experience_bottle", 0, 3, 11, NULL, 0, 0},
    /* armorer */
    {3, 1, 1, TR_EMERALD_FOR_ITEMS, "coal", 0, 16, 24, NULL, 0, 0}, {3, 1, 1, TR_ITEM_FOR_EMERALDS, "iron_helmet", 0, 4, 6, NULL, 0, 0},
    {3, 1, 2, TR_EMERALD_FOR_ITEMS, "iron_ingot", 0, 7, 9, NULL, 0, 0}, {3, 1, 2, TR_ITEM_FOR_EMERALDS, "iron_chestplate", 0, 10, 14, NULL, 0, 0},
    {3, 1, 3, TR_EMERALD_FOR_ITEMS, "diamond", 0, 3, 4, NULL, 0, 0}, {3, 1, 3, TR_ENCHANTED_ITEM, "diamond_chestplate", 0, 16, 19, NULL, 0, 0},
    {3, 1, 4, TR_ITEM_FOR_EMERALDS, "chainmail_boots", 0, 5, 7, NULL, 0, 0}, {3, 1, 4, TR_ITEM_FOR_EMERALDS, "chainmail_leggings", 0, 9, 11, NULL, 0, 0},
    {3, 1, 4, TR_ITEM_FOR_EMERALDS, "chainmail_helmet", 0, 5, 7, NULL, 0, 0}, {3, 1, 4, TR_ITEM_FOR_EMERALDS, "chainmail_chestplate", 0, 11, 15, NULL, 0, 0},
    /* weapon smith */
    {3, 2, 1, TR_EMERALD_FOR_ITEMS, "coal", 0, 16, 24, NULL, 0, 0}, {3, 2, 1, TR_ITEM_FOR_EMERALDS, "iron_axe", 0, 6, 8, NULL, 0, 0},
    {3, 2, 2, TR_EMERALD_FOR_ITEMS, "iron_ingot", 0, 7, 9, NULL, 0, 0}, {3, 2, 2, TR_ENCHANTED_ITEM, "iron_sword", 0, 9, 10, NULL, 0, 0},
    {3, 2, 3, TR_EMERALD_FOR_ITEMS, "diamond", 0, 3, 4, NULL, 0, 0}, {3, 2, 3, TR_ENCHANTED_ITEM, "diamond_sword", 0, 12, 15, NULL, 0, 0},
    {3, 2, 3, TR_ENCHANTED_ITEM, "diamond_axe", 0, 9, 12, NULL, 0, 0},
    /* tool smith */
    {3, 3, 1, TR_EMERALD_FOR_ITEMS, "coal", 0, 16, 24, NULL, 0, 0}, {3, 3, 1, TR_ENCHANTED_ITEM, "iron_shovel", 0, 5, 7, NULL, 0, 0},
    {3, 3, 2, TR_EMERALD_FOR_ITEMS, "iron_ingot", 0, 7, 9, NULL, 0, 0}, {3, 3, 2, TR_ENCHANTED_ITEM, "iron_pickaxe", 0, 9, 11, NULL, 0, 0},
    {3, 3, 3, TR_EMERALD_FOR_ITEMS, "diamond", 0, 3, 4, NULL, 0, 0}, {3, 3, 3, TR_ENCHANTED_ITEM, "diamond_pickaxe", 0, 12, 15, NULL, 0, 0},
    /* butcher */
    {4, 1, 1, TR_EMERALD_FOR_ITEMS, "porkchop", 0, 14, 18, NULL, 0, 0}, {4, 1, 1, TR_EMERALD_FOR_ITEMS, "chicken", 0, 14, 18, NULL, 0, 0},
    {4, 1, 2, TR_EMERALD_FOR_ITEMS, "coal", 0, 16, 24, NULL, 0, 0}, {4, 1, 2, TR_ITEM_FOR_EMERALDS, "cooked_porkchop", 0, -7, -5, NULL, 0, 0},
    {4, 1, 2, TR_ITEM_FOR_EMERALDS, "cooked_chicken", 0, -8, -6, NULL, 0, 0},
    /* leatherworker */
    {4, 2, 1, TR_EMERALD_FOR_ITEMS, "leather", 0, 9, 12, NULL, 0, 0}, {4, 2, 1, TR_ITEM_FOR_EMERALDS, "leather_leggings", 0, 2, 4, NULL, 0, 0},
    {4, 2, 2, TR_ENCHANTED_ITEM, "leather_chestplate", 0, 7, 12, NULL, 0, 0},
    {4, 2, 3, TR_ITEM_FOR_EMERALDS, "saddle", 0, 8, 10, NULL, 0, 0},
};

static const int CAREER_COUNT[6] = {4, 2, 1, 3, 2, 0};   /* nitwit: ITradeList[0][] -> rand.nextInt(1) + 1 */

static int price(JRandom *r, int a, int b) { return a >= b ? a : a + jr_next_int_n(r, b - a + 1); }

static void add_recipe(VillagerData *d, ItemStack buy1, ItemStack buy2, ItemStack sell) {
    if (d->recipe_count == d->recipe_cap) {
        d->recipe_cap = d->recipe_cap ? d->recipe_cap * 2 : 8;
        d->recipes = xrealloc(d->recipes, sizeof(MerchantRecipe) * (size_t)d->recipe_cap);
    }
    MerchantRecipe *m = &d->recipes[d->recipe_count++];
    m->buy1 = buy1; m->buy2 = buy2; m->sell = sell;
    m->uses = 0; m->max_uses = 7; m->reward_exp = 1;
}

void villager_add_trade(Entity *e, ItemStack buy1, ItemStack buy2, ItemStack sell, int uses, int max_uses, int reward_exp) {
    if (!entity_is_type(e, "villager")) { stack_free(&buy1); stack_free(&buy2); stack_free(&sell); return; }
    VillagerData *d = VD(e);
    add_recipe(d, buy1, buy2, sell);
    MerchantRecipe *m = &d->recipes[d->recipe_count - 1];
    m->uses = uses; m->max_uses = max_uses; m->reward_exp = reward_exp != 0;
}

const char *villager_career_name(int prof, int career) {
    static const char *const CAREERS[6][4] = {
        {"farmer", "fisherman", "shepherd", "fletcher"}, {"librarian", "cartographer", NULL, NULL}, {"cleric", NULL, NULL, NULL},
        {"armor", "weapon", "tool", NULL}, {"butcher", "leather", NULL, NULL}, {"nitwit", NULL, NULL, NULL}};
    if (prof >= 6) return g_villager_mod_hooks && g_villager_mod_hooks->career_name ? g_villager_mod_hooks->career_name(prof, career) : NULL;
    if (prof < 0) return NULL;
    if (prof == 2 || prof == 5) return CAREERS[prof][0];
    return career >= 1 && career <= 4 ? CAREERS[prof][career - 1] : NULL;
}

/* EnchantmentHelper / the Enchantment registry (gui_enchant.c) */
ItemStack ench_add_random(JRandom *r, ItemStack st, int level, int allow_treasure);
int  ench_count(void);
int  ench_id_at(int index);
int  ench_max_level(int id);
int  ench_is_treasure(int id);
void ench_add_to_book(ItemStack *st, int id, int level);

/* World.isChunkGeneratedAt (ChunkProviderServer: loaded, or saved in the region file) for findUnexplored */
static int chunk_generated_at(World *w, int cx, int cz) {
    if (world_get_chunk_if_loaded(w, cx, cz)) return 1;
    if (!w->dir[0]) return 0;
    char rd[1100];
    if (w->dimension == 0) snprintf(rd, sizeof rd, "%s/region", w->dir);
    else snprintf(rd, sizeof rd, "%s/DIM%d/region", w->dir, w->dimension);
    Nbt *root = region_read_chunk(rd, cx, cz);
    if (!root) return 0;
    nbt_free(root);
    return 1;
}

static void populate_buying_list(Entity *e) {
    VillagerData *d = VD(e);
    JRandom *r = R(e);
    int prof = villager_prof(e);
    int mod = prof >= 6;
    int careers = mod ? g_villager_mod_hooks->career_count(prof) : CAREER_COUNT[prof] > 0 ? CAREER_COUNT[prof] : 1;
    if (careers < 1) careers = 1;
    if (d->career == 0 || d->career_level == 0) {
        d->career = jr_next_int_n(r, careers) + 1;
        d->career_level = 1;
    } else {
        d->career_level++;
    }
    d->has_recipes = 1;
    /* Forge's career lists: vanilla's trades, then those mods added (all of a mod profession's are the mod's) */
    if (mod) { g_villager_mod_hooks->trades(e, prof, d->career, d->career_level); return; }
    if (CAREER_COUNT[prof] == 0) { if (g_villager_mod_hooks) g_villager_mod_hooks->trades(e, prof, d->career, d->career_level); return; }
    int emerald = item_id("emerald");
    for (size_t i = 0; i < sizeof TRADES / sizeof TRADES[0]; i++) {
        const TradeDef *t = &TRADES[i];
        if (t->prof != prof || t->career != d->career || t->level != d->career_level) continue;
        const Item *it = t->item ? item_by_name(t->item) : NULL;
        switch (t->kind) {
        case TR_EMERALD_FOR_ITEMS: {
            if (!it) break;
            int n = price(r, t->p1, t->p2);
            add_recipe(d, stack_make(it->id, n, 0), (ItemStack){0}, stack_make(emerald, 1, 0));
            break;
        }
        case TR_ITEM_FOR_EMERALDS: {
            if (!it) break;
            int n = price(r, t->p1, t->p2);
            if (n < 0) add_recipe(d, stack_make(emerald, 1, 0), (ItemStack){0}, stack_make(it->id, -n, t->meta));
            else add_recipe(d, stack_make(emerald, n, 0), (ItemStack){0}, stack_make(it->id, 1, t->meta));
            break;
        }
        case TR_ITEM_AND_EMERALD_TO_ITEM: {
            const Item *it2 = item_by_name(t->item2);
            if (!it || !it2) break;
            int n = price(r, t->p1, t->p2), n2 = price(r, t->q1, t->q2);
            add_recipe(d, stack_make(it->id, n, 0), stack_make(emerald, 1, 0), stack_make(it2->id, n2, 0));
            break;
        }
        case TR_ENCHANTED_ITEM: {
            /* EntityVillager.ListEnchantedItemForEmeralds: the price is rolled first, then the real
             * EnchantmentHelper.addRandomEnchantment at level 5 + nextInt(15) without treasure enchantments. */
            if (!it) break;
            int n = price(r, t->p1, t->p2);
            ItemStack sell = ench_add_random(r, stack_make(it->id, 1, 0), 5 + jr_next_int_n(r, 15), 0);
            add_recipe(d, stack_make(emerald, n, 0), (ItemStack){0}, sell);
            break;
        }
        case TR_ENCHANTED_BOOK: {
            /* EntityVillager.ListEnchantedBookForEmeralds: Enchantment.REGISTRY.getRandomObject (registry order,
             * treasure enchantments included) at a level between its min and max. */
            int k = jr_next_int_n(r, ench_count());
            int eid = ench_id_at(k);
            int lvl = mh_get_int(r, 1, ench_max_level(eid));
            ItemStack book = stack_make(item_id("enchanted_book"), 1, 0);
            ench_add_to_book(&book, eid, lvl);
            int n = 2 + jr_next_int_n(r, 5 + lvl * 10) + 3 * lvl;
            if (ench_is_treasure(eid)) n *= 2;
            if (n > 64) n = 64;
            add_recipe(d, stack_make(item_id("book"), 1, 0), stack_make(emerald, n, 0), book);
            break;
        }
        case TR_TREASURE_MAP: {
            /* EntityVillager.TreasureMapForEmeralds: the price from the villager's Random, then
             * World.findNearestStructure(destination, new BlockPos(villager), findUnexplored = true) (which reseeds
             * World.rand), a scale 2 tracking map centred on it with the biome preview, the "+" target decoration,
             * the LocName filled_map.<destination> and emeralds + a compass as the price; no offer when nothing is
             * found. */
            int n = price(r, t->p1, t->p2);
            World *w = e->world;
            int sx, sz;
            if (!w || w->is_remote || !w->generator ||
                structs_find_nearest_ex(w->generator, w, t->item, floor_i(e->posX), floor_i(e->posZ), 1,
                                        chunk_generated_at, &w->rand, &sx, &sz) <= 0)   /* <= 0: not found (-1 included) */
                break;
            int monument = !strcmp(t->item, "Monument");
            ItemStack map = maps_setup_new_map(w, (double)sx, (double)sz, 2, 1, 1);
            maps_render_biome_preview(w, &map);
            maps_add_target_decoration(&map, sx, sz, "+", monument ? MAPDECO_MONUMENT : MAPDECO_MANSION);
            Nbt *disp = nbt_get(map.tag, "display");
            if (!disp) { disp = nbt_new(TAG_COMPOUND, "display"); nbt_add(map.tag, disp); }
            nbt_set_string(disp, "LocName", monument ? "filled_map.monument" : "filled_map.mansion");
            add_recipe(d, stack_make(emerald, n, 0), stack_make(item_id("compass"), 1, 0), map);
            break;
        }
        }
    }
    /* what mods added to this vanilla career's level (VillagerCareer.addTrade), after vanilla's, as Forge orders them */
    if (g_villager_mod_hooks) g_villager_mod_hooks->trades(e, prof, d->career, d->career_level);
}

MerchantRecipe *villager_get_recipes(Entity *e, int *count) {
    if (!e || !entity_is_type(e, "villager")) { if (count) *count = 0; return NULL; }
    VillagerData *d = VD(e);
    if (!d->has_recipes) populate_buying_list(e);
    if (count) *count = d->recipe_count;
    return d->recipes;
}

void villager_use_recipe(Entity *e, int index) {
    VillagerData *d = VD(e);
    if (index < 0 || index >= d->recipe_count) return;
    MerchantRecipe *m = &d->recipes[index];
    m->uses++;
    Living *lv = e->lv;
    lv->living_sound_time = -entity_vt(e)->talk_interval(e);
    entity_play_sound(e, "entity.villager.yes", entity_vt(e)->sound_volume(e), living_sound_pitch(e));
    int n = 3 + jr_next_int_n(R(e), 4);
    if (m->uses == 1 || jr_next_int_n(R(e), 5) == 0) {
        d->time_until_reset = 40;
        d->needs_init = 1;
        d->willing = 1;
        Entity *cust = villager_customer(e);
        d->last_buyer = cust != NULL;
        if (cust) { d->buyer_most = cust->uuid_most; d->buyer_least = cust->uuid_least; }
        n += 5;
    }
    if (m->buy1.id == item_id("emerald")) d->riches += m->buy1.count;
    if (m->reward_exp) entity_spawn_xp_orb(e->world, e->posX, e->posY + 0.5, e->posZ, n);
}

void villager_set_customer(Entity *e, Entity *player) { if (e && e->data && entity_is_type(e, "villager")) VD(e)->customer_id = player ? player->id : 0; }
Entity *villager_customer(Entity *e) { return VD(e)->customer_id ? world_entity_by_id(e->world, VD(e)->customer_id) : NULL; }
int villager_is_playing(Entity *e) { return VD(e)->playing; }
void villager_set_playing(Entity *e, int v) { VD(e)->playing = v; }
int villager_is_mating(Entity *e) { return VD(e)->mating; }
void villager_set_mating(Entity *e, int v) { VD(e)->mating = v; }
void villager_set_willing(Entity *e, int v) { VD(e)->willing = v; }
ItemStack *villager_inventory(Entity *e, int *count) { *count = 8; return VD(e)->inventory; }

static int has_enough_items(Entity *e, int n) {
    VillagerData *d = VD(e);
    int farmer = villager_prof(e) == 0;
    for (int i = 0; i < 8; i++) {
        ItemStack *s = &d->inventory[i];
        if (stack_empty(s)) continue;
        if ((s->id == 297 && s->count >= 3 * n) || (s->id == 392 && s->count >= 12 * n) || (s->id == 391 && s->count >= 12 * n) || (s->id == 434 && s->count >= 12 * n)) return 1;
        if (farmer && s->id == 296 && s->count >= 9 * n) return 1;
    }
    return 0;
}

int villager_wants_more_food(Entity *e) { return villager_prof(e) == 0 ? !has_enough_items(e, 5) : !has_enough_items(e, 1); }
int villager_can_abandon_items(Entity *e) { return has_enough_items(e, 2); }
int villager_has_farm_item(Entity *e) {
    for (int i = 0; i < 8; i++) {
        ItemStack *s = &VD(e)->inventory[i];
        if (!stack_empty(s) && (s->id == 295 || s->id == 392 || s->id == 391 || s->id == 435)) return 1;
    }
    return 0;
}

int villager_willing_to_mate(Entity *e, int updating) {
    VillagerData *d = VD(e);
    if (!d->willing && updating && has_enough_items(e, 1)) {
        for (int i = 0; i < 8; i++) {
            ItemStack *s = &d->inventory[i];
            int ok = 0;
            if (stack_empty(s)) continue;
            if (s->id == 297 && s->count >= 3) { ok = 1; s->count -= 3; }
            else if ((s->id == 392 || s->id == 391) && s->count >= 12) { ok = 1; s->count -= 12; }
            if (s->count <= 0) { stack_free(s); memset(s, 0, sizeof *s); }
            if (!ok) continue;
            world_set_entity_state(e, 18);
            d->willing = 1;
            break;
        }
    }
    return d->willing;
}

static void villager_set_additional_tasks(Entity *e) {
    VillagerData *d = VD(e);
    if (d->additional_tasks_set) return;
    d->additional_tasks_set = 1;
    if (e->lv->growing_age < 0) ai_add(e, 8, &AI_PLAY)->speed = 0.32;
    else if (villager_prof(e) == 0) ai_add(e, 6, &AI_HARVEST_FARMLAND)->speed = 0.6;
}

static void villager_construct(Entity *e) {
    ageable_set_size(e, 0.6f, 1.95f);
    Living *lv = e->lv;
    lv->nav.can_open_doors = 1;
    lv->can_pick_up_loot = 1;
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.5);
    ai_add(e, 0, &AI_SWIMMING);
    AITask *t = ai_add(e, 1, &AI_AVOID_ENTITY); t->type_name = "*zombie"; t->f1 = 8.0f; t->speed = 0.6; t->speed2 = 0.6;
    t = ai_add(e, 1, &AI_AVOID_ENTITY); t->type_name = "evocation_illager"; t->f1 = 12.0f; t->speed = 0.8; t->speed2 = 0.8;
    t = ai_add(e, 1, &AI_AVOID_ENTITY); t->type_name = "vindication_illager"; t->f1 = 8.0f; t->speed = 0.8; t->speed2 = 0.8;
    t = ai_add(e, 1, &AI_AVOID_ENTITY); t->type_name = "vex"; t->f1 = 8.0f; t->speed = 0.6; t->speed2 = 0.6;
    ai_add(e, 1, &AI_TRADE_PLAYER);
    ai_add(e, 1, &AI_LOOK_AT_TRADE_PLAYER);
    ai_add(e, 2, &AI_MOVE_INDOORS);
    ai_add(e, 3, &AI_RESTRICT_OPEN_DOOR);
    ai_add(e, 4, &AI_OPEN_DOOR)->b1 = 1;
    ai_add(e, 5, &AI_MOVE_TOWARDS_RESTRICTION)->speed = 0.6;
    ai_add(e, 6, &AI_VILLAGER_MATE);
    ai_add(e, 7, &AI_FOLLOW_GOLEM);
    t = ai_add(e, 9, &AI_WATCH_CLOSEST); t->type_name = "player"; t->f1 = 3.0f; t->f2 = 1.0f; t->mutex = 3;
    t = ai_add(e, 9, &AI_VILLAGER_INTERACT); t->type_name = "villager"; t->f1 = 3.0f; t->f2 = 0.02f; t->mutex = 3;
    wander_avoid(e, 9, 0.6);
    t = ai_add(e, 10, &AI_WATCH_CLOSEST); t->type_name = "*entity_living"; t->f1 = 8.0f;
}

static void villager_free(Entity *e) {
    VillagerData *d = VD(e);
    for (int i = 0; i < 8; i++) stack_free(&d->inventory[i]);
    for (int i = 0; i < d->recipe_count; i++) { stack_free(&d->recipes[i].buy1); stack_free(&d->recipes[i].buy2); stack_free(&d->recipes[i].sell); }
    free(d->recipes);
}

static void villager_on_growing_adult(Entity *e) {
    if (villager_prof(e) == 0) ai_add(e, 8, &AI_HARVEST_FARMLAND)->speed = 0.6;
}

static void villager_update_ai(Entity *e) {
    VillagerData *d = VD(e);
    if (--d->random_tick_divider <= 0) {
        int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
        village_add_villager_position(e->world, x, y, z);
        d->random_tick_divider = 70 + jr_next_int_n(R(e), 50);
        Village *v = village_nearest(e->world, x, y, z, 32);
        d->village = v ? v->id : 0;
        if (!v) e->lv->max_home_distance = -1.0f;
        else {
            living_set_home(e, v->cx, v->cy, v->cz, v->radius);
            if (d->looking_for_home) { d->looking_for_home = 0; village_set_default_reputation(v, 5); }
        }
    }
    Village *village = live_village(e->world, d->village);
    if (!villager_customer(e) && d->time_until_reset > 0) {
        if (--d->time_until_reset <= 0) {
            if (d->needs_init) {
                for (int i = 0; i < d->recipe_count; i++)
                    if (d->recipes[i].uses >= d->recipes[i].max_uses) d->recipes[i].max_uses += jr_next_int_n(R(e), 6) + jr_next_int_n(R(e), 6) + 2;
                populate_buying_list(e);
                d->needs_init = 0;
                if (village && d->last_buyer) { world_set_entity_state(e, 14); village_modify_reputation_uuid(village, d->buyer_most, d->buyer_least, 1); }
            }
            entity_add_potion(e, EFF_REGENERATION, 200, 0, 0, 1);
        }
    }
}

/* EntityAgeable.holdingSpawnEggOfClass(stack, EntityVillager.class): a spawn egg whose EntityTag id is a villager */
static int holding_villager_egg(const ItemStack *st) {
    if (stack_empty(st) || st->id != 383 || !st->tag) return 0;
    Nbt *et = nbt_get(st->tag, "EntityTag");
    const char *id = et ? nbt_string(et, "id", NULL) : NULL;
    const EntityType *t = id ? entity_type_by_name(id) : NULL;
    return t && t == entity_type_by_name("villager");
}

static int villager_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    if (!stack_empty(st) && st->id == 421) {
        /* name tag: ItemStack.interactWithEntity, then return true. The player code applies a named tag when this
         * returns 0 (same effect); an unnamed tag does nothing but still consumes the interaction. */
        Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
        return !(disp && nbt_string(disp, "Name", NULL));
    }
    if (!holding_villager_egg(st) && entity_is_alive(e) && !villager_customer(e) && e->lv->growing_age >= 0) {
        VillagerData *d = VD(e);
        if (!d->has_recipes) populate_buying_list(e);
        /* StatList.TALKED_TO_VILLAGER: main hand only, before the GUI and also for an empty list (nitwit) */
        if (hand == 0 && player->player && !e->world->is_remote) stat_add(player->player, "stat.talkedToVillager", 1);
        if (d->recipe_count > 0) {
            villager_set_customer(e, player);
            player_open_container(player, e->world, e->id, 0, 0, GUI_ENTITY_MERCHANT);
            return 1;
        }
        return animal_process_interact(e, player, hand);
    }
    return animal_process_interact(e, player, hand);
}

static void villager_set_revenge(Entity *e, Entity *t) {
    living_set_revenge_target(e, t);
    Village *village = live_village(e->world, VD(e)->village);
    if (village && t) {
        village_add_aggressor(village, t);
        if (t->kind == ENT_PLAYER) {
            village_modify_reputation(village, t, e->lv->growing_age < 0 ? -3 : -1);
            if (entity_is_alive(e)) world_set_entity_state(e, 13);
        }
    }
}

static void villager_on_death(Entity *e, const DamageSource *s) {
    Village *village = live_village(e->world, VD(e)->village);
    if (village) {
        Entity *src = s->source;
        if (src) {
            if (src->kind == ENT_PLAYER) village_modify_reputation(village, src, -2);
            else if (src->type && (src->type->flags & ETF_MONSTER)) village_end_mating_season(village);
        } else if (world_closest_player(e->world, e->posX, e->posY, e->posZ, 16.0, 1)) {
            village_end_mating_season(village);
        }
    }
    living_on_death(e, s);
}

static void villager_initial(Entity *e, float c) {
    living_on_initial_spawn(e, c);
    VD(e)->profession = random_profession(&e->world->rand);
    villager_set_additional_tasks(e);
    populate_buying_list(e);
}

/* EntityVillager.setProfession + finalizeMobSpawn(forceNewCareer = false): used for cured zombie villagers and
 * village structure villagers. The raw value is stored; getProfession() normalises it (villager_prof). */
void villager_set_profession(Entity *e, int profession) {
    if (!entity_is_type(e, "villager")) return;
    VD(e)->profession = profession;
    villager_set_additional_tasks(e);
    populate_buying_list(e);
}

void villager_set_looking_for_home(Entity *e) { if (entity_is_type(e, "villager")) VD(e)->looking_for_home = 1; }

void villager_random_profession(Entity *e) { if (entity_is_type(e, "villager")) VD(e)->profession = random_profession(&e->world->rand); }

Entity *villager_create_child(Entity *e, Entity *mate) {
    (void)mate;
    Entity *c = entity_create(e->world, e->type);
    entity_set_position(c, e->posX, e->posY, e->posZ);
    villager_initial(c, difficulty_clamped_at(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ)));
    return c;
}
static Entity *villager_child_vt(Entity *e, Entity *m) { return villager_create_child(e, m); }

static void villager_lightning(Entity *e, Entity *bolt) {
    (void)bolt;
    if (e->isDead) return;
    Entity *w = entity_create(e->world, entity_type_by_name("witch"));
    entity_set_location_and_angles(w, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch);
    entity_after_spawn_init(w);
    w->lv->no_ai = e->lv->no_ai;
    if (e->custom_name && e->custom_name[0]) { w->custom_name = xstrdup(e->custom_name); w->custom_name_visible = e->custom_name_visible; }
    world_add_entity(e->world, w);
    entity_set_dead(e);
}

/* audit: InventoryBasic.addItem (8 slots, limit 64): one pass over the slots; the first empty slot takes the whole
 * rest, a non-empty slot merges when ItemStack.areItemsEqual (same item and damage, NBT ignored). Returns the count
 * that did not fit; the inventory gets a copy. */
static int villager_add_item(ItemStack inv[8], const ItemStack *in) {
    if (stack_empty(in)) return 0;
    ItemStack c = stack_copy(in);
    for (int i = 0; i < 8; i++) {
        ItemStack *s = &inv[i];
        if (stack_empty(s)) { stack_free(s); *s = c; return 0; }
        if (s->id != c.id || s->damage != c.damage) continue;
        int lim = stack_max_size(s) < 64 ? stack_max_size(s) : 64;
        int n = c.count < lim - s->count ? c.count : lim - s->count;
        if (n <= 0) continue;
        s->count += n; c.count -= n;
        if (c.count <= 0) { stack_free(&c); return 0; }
    }
    int left = c.count;
    stack_free(&c);
    return left;
}

/* EntityVillager.updateEquipmentIfNeeded + canVillagerPickupItem (bread, potato, carrot, wheat, seeds, beetroot,
 * beetroot seeds) */
static void villager_pickup(Entity *e, Entity *item) {
    ItemStack *st = &item->item;
    int id = st->id;
    if (!(id == 297 || id == 392 || id == 391 || id == 296 || id == 295 || id == 434 || id == 435)) return;
    int left = villager_add_item(VD(e)->inventory, st);
    if (left <= 0) entity_set_dead(item);
    else st->count = left;
}

static void villager_read(Entity *e, const Nbt *t) {
    VillagerData *d = VD(e);
    d->profession = (int)nbt_int(t, "Profession", 0);
    if (g_villager_mod_hooks && nbt_has(t, "ProfessionName")) {
        /* Forge: the profession by its registry name (its number follows the installed mods), else a farmer */
        int id = g_villager_mod_hooks->profession_id(nbt_string(t, "ProfessionName", ""));
        d->profession = id >= 0 ? id : 0;
    }
    d->riches = (int)nbt_int(t, "Riches", 0);
    d->career = (int)nbt_int(t, "Career", 0);
    d->career_level = (int)nbt_int(t, "CareerLevel", 0);
    d->willing = nbt_int(t, "Willing", 0) != 0;
    Nbt *offers = nbt_get(t, "Offers");
    if (offers && offers->type != TAG_COMPOUND) offers = NULL;   /* hasKey("Offers", 10) */
    Nbt *rl = offers ? nbt_get(offers, "Recipes") : NULL;
    if (offers) d->has_recipes = 1;
    if (rl && rl->type == TAG_LIST) {
        for (int i = 0; i < rl->count; i++) {
            Nbt *c = rl->children[i];
            /* MerchantRecipe.readFromTags: buyB only as a compound, rewardExp only as a byte tag (else true) */
            Nbt *b1 = nbt_get(c, "buy"), *b2 = nbt_get(c, "buyB"), *s = nbt_get(c, "sell"), *rx = nbt_get(c, "rewardExp");
            if (b2 && b2->type != TAG_COMPOUND) b2 = NULL;
            add_recipe(d, b1 ? stack_from_nbt(b1) : (ItemStack){0}, b2 ? stack_from_nbt(b2) : (ItemStack){0}, s ? stack_from_nbt(s) : (ItemStack){0});
            MerchantRecipe *m = &d->recipes[d->recipe_count - 1];
            m->uses = (int)nbt_int(c, "uses", 0);
            m->max_uses = nbt_has(c, "maxUses") ? (int)nbt_int(c, "maxUses", 7) : 7;
            m->reward_exp = rx && rx->type == TAG_BYTE ? nbt_int(c, "rewardExp", 1) != 0 : 1;
        }
    }
    Nbt *inv = nbt_get(t, "Inventory");
    if (inv && inv->type == TAG_LIST) {
        /* audit: each non-empty stack goes through InventoryBasic.addItem (merging, no Slot keys) */
        for (int i = 0; i < inv->count; i++) {
            ItemStack st = stack_from_nbt(inv->children[i]);
            if (!stack_empty(&st)) villager_add_item(d->inventory, &st);
            stack_free(&st);
        }
    }
    e->lv->can_pick_up_loot = 1;
    villager_set_additional_tasks(e);
}

static void villager_write(Entity *e, Nbt *t) {
    VillagerData *d = VD(e);
    nbt_set_int(t, TAG_INT, "Profession", villager_prof(e));   /* getProfession() */
    if (g_villager_mod_hooks) {
        const char *pn = g_villager_mod_hooks->profession_name(villager_prof(e));
        if (pn) nbt_set_string(t, "ProfessionName", pn);
    }
    nbt_set_int(t, TAG_INT, "Riches", d->riches);
    nbt_set_int(t, TAG_INT, "Career", d->career);
    nbt_set_int(t, TAG_INT, "CareerLevel", d->career_level);
    nbt_set_int(t, TAG_BYTE, "Willing", d->willing);
    if (d->has_recipes) {
        Nbt *offers = nbt_new(TAG_COMPOUND, "Offers");
        Nbt *rl = nbt_list("Recipes", TAG_COMPOUND);
        for (int i = 0; i < d->recipe_count; i++) {
            MerchantRecipe *m = &d->recipes[i];
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_add(c, stack_to_nbt(&m->buy1, "buy"));
            nbt_add(c, stack_to_nbt(&m->sell, "sell"));
            if (!stack_empty(&m->buy2)) nbt_add(c, stack_to_nbt(&m->buy2, "buyB"));
            nbt_set_int(c, TAG_INT, "uses", m->uses);
            nbt_set_int(c, TAG_INT, "maxUses", m->max_uses);
            nbt_set_int(c, TAG_BYTE, "rewardExp", m->reward_exp);
            nbt_add(rl, c);
        }
        nbt_add(offers, rl);
        nbt_add(t, offers);
    }
    Nbt *inv = nbt_list("Inventory", TAG_COMPOUND);
    for (int i = 0; i < 8; i++) if (!stack_empty(&d->inventory[i])) nbt_add(inv, stack_to_nbt(&d->inventory[i], NULL));
    nbt_add(t, inv);
}

static int no_despawn(Entity *e) { (void)e; return 0; }
static const char *villager_ambient(Entity *e) { return villager_customer(e) ? "entity.villager.trading" : "entity.villager.ambient"; }
static const char *villager_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.villager.hurt"; }
static const char *villager_death(Entity *e) { (void)e; return "entity.villager.death"; }
static const char *villager_loot(Entity *e) { (void)e; return "minecraft:entities/villager"; }
static float villager_eye(const Entity *e) { return e->lv && e->lv->growing_age < 0 ? 0.81f : 1.62f; }
static int villager_can_leash(Entity *e, Entity *p) { (void)e; (void)p; return 0; }
static int villager_get_int(const Entity *e, const char *k, int *o) {
    VillagerData *d = VD(e);
    if (!strcmp(k, "villager.profession")) { *o = g_villager_mod_hooks ? villager_prof(e) : d->profession % 6 < 0 ? 0 : d->profession % 6; return 1; }
    if (!strcmp(k, "villager.career")) { *o = d->career; return 1; }
    if (!strcmp(k, "villager.head_shake")) { *o = 0; return 1; }
    return 0;
}

static int villager_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "villager.profession")) { VD(e)->profession = v; return 1; }   /* no trade list rebuild (client) */
    return 0;
}
/* EntityVillager.replaceItemInInventory: the EntityLiving hand / armour slots first, then slots 300..307 of the
 * villager inventory (InventoryBasic.setInventorySlotContents: counts above 64 are cut to 64) */
static int villager_replace_item(Entity *e, int slot, ItemStack *st) {
    if (living_replace_item_default(e, slot, st)) return 1;
    int n = slot - 300;
    if (n < 0 || n >= 8) return 0;
    VillagerData *d = VD(e);
    stack_free(&d->inventory[n]);
    d->inventory[n] = *st;
    if (!stack_empty(&d->inventory[n]) && d->inventory[n].count > 64) d->inventory[n].count = 64;
    return 1;
}

const EntityVT VILLAGER_VT = {
    .construct = villager_construct, .free_data = villager_free, .on_growing_adult = villager_on_growing_adult,
    .update_ai_tasks = villager_update_ai, .process_interact = villager_interact, .set_revenge_target = villager_set_revenge,
    .on_death = villager_on_death, .on_initial_spawn = villager_initial, .create_child = villager_child_vt,
    .on_struck_by_lightning = villager_lightning, .update_equipment_from_item = villager_pickup, .read_nbt = villager_read,
    .write_nbt = villager_write, .can_despawn = no_despawn, .ambient_sound = villager_ambient, .hurt_sound = villager_hurt,
    .death_sound = villager_death, .loot_table = villager_loot, .eye_height = villager_eye, .can_be_leashed = villager_can_leash,
    .get_int = villager_get_int, .set_int = villager_set_int, .replace_item = villager_replace_item,
};

/* ================================================================== iron golem */
typedef struct { int player_created, home_check_timer, attack_timer, hold_rose_tick; int village; } GolemData;   /* village id */

int golem_hold_rose_tick(const Entity *e) { return entity_is_type(e, "villager_golem") ? DATA(e, GolemData)->hold_rose_tick : 0; }
/* EntityIronGolem.setHoldingRose: 400 / 0 plus entity state 11 / 34 for the clients */
void golem_set_holding_rose(Entity *e, int h) {
    if (!entity_is_type(e, "villager_golem")) return;
    DATA(e, GolemData)->hold_rose_tick = h ? 400 : 0;
    world_set_entity_state(e, h ? 11 : 34);
}

static int golem_target_filter(Entity *self, Entity *o) { (void)self; return o->type && (o->type->flags & ETF_MONSTER) && !entity_is_type(o, "creeper") && !o->invisible; }

static void golem_construct(Entity *e) {
    entity_set_size(e, 1.4f, 2.7f);
    living_set_base(e, ATTR_MAX_HEALTH, 100.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    living_set_base(e, ATTR_KNOCKBACK_RESISTANCE, 1.0);
    e->health = 100.0f;
    AITask *t = ai_add(e, 1, &AI_ATTACK_MELEE); t->speed = 1.0; t->b1 = 1;
    t = ai_add(e, 2, &AI_MOVE_TOWARDS_TARGET); t->speed = 0.9; t->f1 = 32.0f;
    t = ai_add(e, 3, &AI_MOVE_THROUGH_VILLAGE); t->speed = 0.6; t->b1 = 1;
    ai_add(e, 4, &AI_MOVE_TOWARDS_RESTRICTION)->speed = 1.0;
    ai_add(e, 5, &AI_LOOK_AT_VILLAGER);
    wander_avoid(e, 6, 0.6);
    watch(e, 7, "player", 6.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
    ai_add_target(e, 1, &AI_DEFEND_VILLAGE);
    ai_add_target(e, 2, &AI_HURT_BY_TARGET);
    t = ai_add_target(e, 3, &AI_NEAREST_ATTACKABLE_TARGET); t->type_name = "*living"; t->i1 = 10; t->b2 = 1; t->pred = golem_target_filter;
}

static void golem_update_ai(Entity *e) {
    GolemData *d = DATA(e, GolemData);
    if (--d->home_check_timer <= 0) {
        d->home_check_timer = 70 + jr_next_int_n(R(e), 50);
        Village *v = village_nearest(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 32);
        d->village = v ? v->id : 0;
        if (!v) e->lv->max_home_distance = -1.0f;
        else living_set_home(e, v->cx, v->cy, v->cz, (int)((float)v->radius * 0.6f));
    }
}

static void golem_apply_collision(Entity *e, Entity *other) {
    /* default applyEntityCollision (other pushes the golem) */
    entity_apply_entity_collision(e, other);
}

/* audit: EntityIronGolem.collideWithEntity: called from collideWithNearbyEntities (inside super.onLivingUpdate) for
 * each pushable neighbour: an IMob that is not a creeper becomes the attack target with chance 1/20 (the rand call
 * only happens for such mobs); the default push follows in entity_living.c */
static void golem_collide_with_entity(Entity *e, Entity *o) {
    if (o->type && (o->type->flags & ETF_MONSTER) && !entity_is_type(o, "creeper") && jr_next_int_n(R(e), 20) == 0)
        entity_vt(e)->set_attack_target(e, o);
}

/* EntityIronGolem.onLivingUpdate after super, both sides: the attack swing and rose timers (entity states 4 / 11 / 34
 * set them on a client). The client half is only this: the running particles come from the server's copy. */
static void golem_count_down(Entity *e) {
    GolemData *d = DATA(e, GolemData);
    if (d->attack_timer > 0) d->attack_timer--;
    if (d->hold_rose_tick > 0) d->hold_rose_tick--;
}

/* EntityIronGolem.onLivingUpdate after super, both sides: the timers, then (one time in five while it moves) a
 * BLOCK_CRACK of the block underfoot from the golem's own Random - drawn by the client's copy (golem_client_tick),
 * nothing from the server's but the Random it uses */
static void golem_step_particles(Entity *e) {
    if (e->motionX * e->motionX + e->motionZ * e->motionZ > 2.500000277905201E-7 && jr_next_int_n(R(e), 5) == 0) {
        int x = floor_i(e->posX), y = floor_i(e->posY - (double)0.2f), z = floor_i(e->posZ);
        BState s = world_get_state(e->world, x, y, z);
        if (blk_material(s) != &MAT_AIR) {
            int id; int meta = block_state_to_legacy(s, &id);
            world_spawn_particle(e->world, PT_BLOCK_CRACK, e->posX + ((double)jr_next_float(R(e)) - 0.5) * (double)e->width, e->bb.minY + 0.1,
                                 e->posZ + ((double)jr_next_float(R(e)) - 0.5) * (double)e->width, 4.0 * ((double)jr_next_float(R(e)) - 0.5), 0.5,
                                 ((double)jr_next_float(R(e)) - 0.5) * 4.0, id | (meta << 12));
        }
    }
}

static void golem_living_update(Entity *e) {
    living_on_living_update(e);
    golem_count_down(e);
    golem_step_particles(e);
}

static void golem_client_tick(Entity *e) {
    golem_count_down(e);
    golem_step_particles(e);
}

static int golem_can_attack(Entity *e, Entity *t) {
    if (DATA(e, GolemData)->player_created && t->kind == ENT_PLAYER) return 0;
    if (entity_is_type(t, "creeper")) return 0;
    return !entity_is_type(t, "ghast");
}

static int golem_attack_as_mob(Entity *e, Entity *t) {
    DATA(e, GolemData)->attack_timer = 10;
    world_set_entity_state(e, 4);
    DamageSource s = ds_mob(e);
    int ok = entity_attack_from(t, &s, (float)(7 + jr_next_int_n(R(e), 15)));
    if (ok) {
        t->motionY += (double)0.4f;
        /* Entity.applyEnchantments: thorns of the target, then applyArthropodEnchantments over the golem's
         * getEquipmentAndArmor (bane of arthropods: slowness IV for 20 + nextInt(10 * level) ticks) */
        if (entity_is_living(t)) combat_apply_thorns(t, e);
        combat_apply_arthropod(e, t);
    }
    entity_play_sound(e, "entity.irongolem.attack", 1.0f, 1.0f);
    return ok;
}

/* EntityIronGolem.getVillage (EntityAIDefendVillage): the village of the last home check, NULL once removed */
Village *golem_village(Entity *e) {
    return e && e->data && entity_is_type(e, "villager_golem") ? live_village(e->world, DATA(e, GolemData)->village) : NULL;
}

static void golem_on_death(Entity *e, const DamageSource *s) {
    GolemData *d = DATA(e, GolemData);
    Village *village = live_village(e->world, d->village);
    if (!d->player_created && e->lv->attacking_player && village) village_modify_reputation(village, e->lv->attacking_player, -5);
    living_on_death(e, s);
}

/* audit: EntityIronGolem.decreaseAirSupply returns the air unchanged (no respiration rand call, never drowns): same
 * observable result as canBreatheUnderwater in EntityLivingBase.onEntityUpdate */
static int golem_no_air_loss(Entity *e) { (void)e; return 1; }
static const char *golem_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.irongolem.hurt"; }
static const char *golem_death(Entity *e) { (void)e; return "entity.irongolem.death"; }
static void golem_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; entity_play_sound(e, "entity.irongolem.step", 1.0f, 1.0f); }
static const char *golem_loot(Entity *e) { (void)e; return "minecraft:entities/iron_golem"; }
static void golem_read(Entity *e, const Nbt *t) { DATA(e, GolemData)->player_created = nbt_int(t, "PlayerCreated", 0) != 0; }
static void golem_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_BYTE, "PlayerCreated", DATA(e, GolemData)->player_created); }
static int golem_get_int(const Entity *e, const char *k, int *o) {
    GolemData *d = DATA(e, GolemData);
    if (!strcmp(k, "iron_golem.attack_timer")) { *o = d->attack_timer; return 1; }
    if (!strcmp(k, "iron_golem.holding_rose")) { *o = d->hold_rose_tick; return 1; }
    if (!strcmp(k, "iron_golem.player_created")) { *o = d->player_created; return 1; }
    return 0;
}
void iron_golem_set_player_created(Entity *e, int v) { if (entity_is_type(e, "villager_golem")) DATA(e, GolemData)->player_created = v; }

static int golem_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "iron_golem.player_created")) { DATA(e, GolemData)->player_created = v != 0; return 1; }
    if (!strcmp(k, "iron_golem.holding_rose")) { DATA(e, GolemData)->hold_rose_tick = v; return 1; }
    if (!strcmp(k, "iron_golem.attack_timer")) { DATA(e, GolemData)->attack_timer = v; return 1; }
    return 0;
}
const EntityVT IRON_GOLEM_VT = {
    .construct = golem_construct, .update_ai_tasks = golem_update_ai, .living_update = golem_living_update,
    .client_tick = golem_client_tick,
    .can_attack = golem_can_attack, .attack_entity_as_mob = golem_attack_as_mob, .on_death = golem_on_death,
    .hurt_sound = golem_hurt, .death_sound = golem_death, .step_sound = golem_step, .loot_table = golem_loot,
    .read_nbt = golem_read, .write_nbt = golem_write, .get_int = golem_get_int, .set_int = golem_set_int, .apply_collision = golem_apply_collision,
    .collide_with_entity = golem_collide_with_entity, .can_breathe_underwater = golem_no_air_loss, .fall = no_fall,
};

/* ================================================================== snow golem */
typedef struct { int pumpkin; } SnowmanData;

static int snowman_target(Entity *self, Entity *o) { (void)self; return o->type && (o->type->flags & ETF_MONSTER); }

static void snowman_construct(Entity *e) {
    entity_set_size(e, 0.7f, 1.9f);
    DATA(e, SnowmanData)->pumpkin = 1;
    living_set_base(e, ATTR_MAX_HEALTH, 4.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.2f);
    e->health = 4.0f;
    AITask *t = ai_add(e, 1, &AI_ATTACK_RANGED); t->speed = 1.25; t->i1 = 20; t->i2 = 20; t->f1 = 10.0f;
    t = wander_avoid(e, 2, 1.0); t->f1 = 1.0000001E-5f;
    watch(e, 3, "player", 6.0f);
    ai_add(e, 4, &AI_LOOK_IDLE);
    t = ai_add_target(e, 1, &AI_NEAREST_ATTACKABLE_TARGET); t->type_name = "*living"; t->i1 = 10; t->b1 = 1; t->pred = snowman_target;
}

float gen_biome_temperature_at(int id, int x, int y, int z);
static void snowman_living_update(Entity *e) {
    living_on_living_update(e);
    if (e->isDead) return;
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    if (entity_is_wet(e)) entity_attack(e, DMG_DROWN, 1.0f);
    if (gen_biome_temperature_at(world_get_biome(w, x, z), x, y, z) > 1.0f) entity_attack(e, DMG_ON_FIRE, 1.0f);
    if (!gamerule_bool(w, "mobGriefing", 1)) return;
    const Block *snow = block_by_id(ID_SNOW_LAYER);
    for (int i = 0; i < 4; i++) {
        int bx = floor_i(e->posX + (double)((float)(i % 2 * 2 - 1) * 0.25f));
        int by = floor_i(e->posY);
        int bz = floor_i(e->posZ + (double)((float)(i / 2 % 2 * 2 - 1) * 0.25f));
        if (blk_material(world_get_state(w, bx, by, bz)) != &MAT_AIR) continue;
        if (!(gen_biome_temperature_at(world_get_biome(w, bx, bz), bx, by, bz) < 0.8f)) continue;
        if (!snow->cls->can_place_at(snow, w, bx, by, bz)) continue;
        world_set_state(w, bx, by, bz, snow->default_state, 3);
    }
}

static void snowman_ranged(Entity *e, Entity *t, float f) {
    (void)f;
    Entity *sb = throwable_create(e->world, "snowball", e);
    if (!sb) return;
    double y = t->posY + (double)entity_get_eye_height(t) - (double)1.1f;
    double dx = t->posX - e->posX, dy = y - sb->posY, dz = t->posZ - e->posZ;
    float h = (float)sqrt(dx * dx + dz * dz) * 0.2f;
    projectile_shoot(sb, dx, dy + (double)h, dz, 1.6f, 12.0f);
    entity_play_sound(e, "entity.snowman.shoot", 1.0f, 1.0f / (jr_next_float(R(e)) * 0.4f + 0.8f));
    world_add_entity(e->world, sb);
}

static int snowman_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    if (!stack_empty(st) && st->id == 359 && DATA(e, SnowmanData)->pumpkin) {
        DATA(e, SnowmanData)->pumpkin = 0;
        stack_damage_item(st, 1, player);
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    }
    return 0;
}
static void snowman_read(Entity *e, const Nbt *t) { if (nbt_has(t, "Pumpkin")) DATA(e, SnowmanData)->pumpkin = nbt_int(t, "Pumpkin", 1) != 0; }
static void snowman_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_BYTE, "Pumpkin", DATA(e, SnowmanData)->pumpkin); }
static const char *snowman_ambient(Entity *e) { (void)e; return "entity.snowman.ambient"; }
static const char *snowman_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.snowman.hurt"; }
static const char *snowman_death(Entity *e) { (void)e; return "entity.snowman.death"; }
static const char *snowman_loot(Entity *e) { (void)e; return "minecraft:entities/snowman"; }
static float snowman_eye(const Entity *e) { (void)e; return 1.7f; }
static int snowman_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "snowman.pumpkin")) { *o = DATA(e, SnowmanData)->pumpkin; return 1; } return 0; }

static int snowman_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "snowman.pumpkin")) { DATA(e, SnowmanData)->pumpkin = v != 0; return 1; }
    return 0;
}
const EntityVT SNOWMAN_VT = {
    .construct = snowman_construct, .living_update = snowman_living_update, .ranged_attack = snowman_ranged,
    .process_interact = snowman_interact, .read_nbt = snowman_read, .write_nbt = snowman_write, .ambient_sound = snowman_ambient,
    .hurt_sound = snowman_hurt, .death_sound = snowman_death, .loot_table = snowman_loot, .eye_height = snowman_eye,
    .get_int = snowman_get_int, .set_int = snowman_set_int, .fall = no_fall,
};

/* ================================================================== registration */
#define ANIMAL (ETF_LIVING | ETF_AI | ETF_ANIMAL | ETF_AGEABLE)
void mobs_passive2_register(void (*reg)(const EntityType *t)) {
    const EntityType types[] = {
        {100, "minecraft:horse", "Horse", 1.3964844f, 1.6f, 12623485, 0xEEE500, CAT_CREATURE, ENT_OTHER, &HORSE_VT, sizeof(HorseData), NULL, ANIMAL},
        {31, "minecraft:donkey", "Donkey", 1.3964844f, 1.6f, 5457209, 8811878, CAT_CREATURE, ENT_OTHER, &DONKEY_VT, sizeof(HorseData), NULL, ANIMAL},
        {32, "minecraft:mule", "Mule", 1.3964844f, 1.6f, 1769984, 5321501, CAT_CREATURE, ENT_OTHER, &MULE_VT, sizeof(HorseData), NULL, ANIMAL},
        {29, "minecraft:zombie_horse", "ZombieHorse", 1.3964844f, 1.6f, 3232308, 9945732, CAT_CREATURE, ENT_OTHER, &ZOMBIE_HORSE_VT, sizeof(HorseData), NULL, ANIMAL},
        {28, "minecraft:skeleton_horse", "SkeletonHorse", 1.3964844f, 1.6f, 6842447, 15066584, CAT_CREATURE, ENT_OTHER, &SKELETON_HORSE_VT, sizeof(HorseData), NULL, ANIMAL},
        {103, "minecraft:llama", "Llama", 0.9f, 1.87f, 12623485, 10051392, CAT_CREATURE, ENT_OTHER, &LLAMA_VT, sizeof(HorseData), NULL, ANIMAL},
        {105, "minecraft:parrot", "Parrot", 0.5f, 0.9f, 894731, 0xFF0000, CAT_CREATURE, ENT_OTHER, &PARROT_VT, sizeof(ParrotData), NULL, ANIMAL | ETF_TAMEABLE | ETF_FLYING},
        {65, "minecraft:bat", "Bat", 0.5f, 0.9f, 4996656, 986895, CAT_AMBIENT, ENT_OTHER, &BAT_VT, sizeof(BatData), NULL, ETF_LIVING | ETF_AI},
        {94, "minecraft:squid", "Squid", 0.8f, 0.8f, 2243405, 7375001, CAT_WATER_CREATURE, ENT_OTHER, &SQUID_VT, sizeof(SquidData), NULL, ETF_LIVING | ETF_AI | ETF_WATER},
        {102, "minecraft:polar_bear", "PolarBear", 1.3f, 1.4f, 0xF2F2F2, 0x959590, CAT_CREATURE, ENT_OTHER, &POLAR_BEAR_VT, sizeof(BearData), NULL, ANIMAL},
        {120, "minecraft:villager", "Villager", 0.6f, 1.95f, 5651507, 12422002, CAT_MISC, ENT_OTHER, &VILLAGER_VT, sizeof(VillagerData), NULL, ETF_LIVING | ETF_AI | ETF_AGEABLE},
        {99, "minecraft:villager_golem", "VillagerGolem", 1.4f, 2.7f, 0, 0, CAT_MISC, ENT_OTHER, &IRON_GOLEM_VT, sizeof(GolemData), NULL, ETF_LIVING | ETF_AI | ETF_GOLEM},
        {97, "minecraft:snowman", "SnowMan", 0.7f, 1.9f, 0, 0, CAT_MISC, ENT_OTHER, &SNOWMAN_VT, sizeof(SnowmanData), NULL, ETF_LIVING | ETF_AI | ETF_GOLEM},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
    (void)llama_follow_leash_dummy;
}

/* ================================================================== horse inventory accessors for the GUI (gui_entity.c)
 * Added for GuiScreenHorseInventory / ContainerHorseInventory. horse_inventory returns the AbstractHorse.horseChest
 * backing array (0 saddle, 1 armor / carpet, 2.. chest) with *size = getInventorySize() and *columns =
 * AbstractChestHorse.getInventoryColumns() (0 without a chest); flags: bit0 canBeSaddled, bit1 wearsArmor, bit2 llama. */
ItemStack *horse_inventory(Entity *e, int *size, int *columns, int *flags) {
    *size = *columns = *flags = 0;
    if (!e || !e->data || !e->type || e->type->vt->get_int != horse_get_int) return NULL;
    HorseData *d = HD(e);
    int chest_horse = d->htype == HT_DONKEY || d->htype == HT_MULE || d->htype == HT_LLAMA;
    if (chest_horse && d->chested) *columns = d->htype == HT_LLAMA ? clampi(d->strength, 1, 5) : 5;
    *size = 2 + *columns * 3;
    *flags = (d->htype != HT_LLAMA ? 1 : 0) | (d->htype == HT_HORSE || d->htype == HT_LLAMA ? 2 : 0) | (d->htype == HT_LLAMA ? 4 : 0);
    return d->items;
}

/* AbstractHorse.onInventoryChanged (+ EntityHorse armor sound / EntityLlama swag sound); old_armor = slot 1 before the change */
void horse_inventory_changed(Entity *e, const ItemStack *old_armor_stack) {
    int size, cols, flags;
    if (!horse_inventory(e, &size, &cols, &flags)) return;
    HorseData *d = HD(e);
    int was_saddled = hflag(e, HS_SADDLED), old_armor = horse_armor_type(old_armor_stack), old_carpet = d->carpet_color;
    horse_update_slots(e);
    if (e->ticksExisted <= 20) return;
    if (!was_saddled && hflag(e, HS_SADDLED)) entity_play_sound(e, "entity.horse.saddle", 0.5f, 1.0f);
    if (d->htype == HT_HORSE && old_armor != horse_armor_type(&d->items[1]) && horse_armor_type(&d->items[1]))
        entity_play_sound(e, "entity.horse.armor", 0.5f, 1.0f);
    if (d->htype == HT_LLAMA && d->carpet_color >= 0 && d->carpet_color != old_carpet)
        entity_play_sound(e, "entity.llama.swag", 0.5f, 1.0f);
}

/* AbstractHorse.replaceItemInInventory (+ AbstractChestHorse's slot 499); no EntityLiving hand / armour slots.
 *   400 saddle: only a saddle (any horse, a llama too); 401: horse armour on a horse, a carpet on a llama (wearsArmor
 *   && isArmor), so neither slot can be emptied this way; 500 + i: chest slot 2 + i while it exists; 499 (donkey, mule,
 *   llama): an empty stack removes the chest, a chest stack adds one, initHorseChest dropping the contents without
 *   drops or sounds. A stored stack goes through ContainerHorseChest (counts above 64 cut, onInventoryChanged). */
static int horse_replace_item(Entity *e, int slot, ItemStack *st) {
    HorseData *d = HD(e);
    int size, cols, flags;
    if (!horse_inventory(e, &size, &cols, &flags)) return 0;
    int chest_horse = d->htype == HT_DONKEY || d->htype == HT_MULE || d->htype == HT_LLAMA;
    if (chest_horse && slot == 499) {
        int add = !d->chested && !stack_empty(st) && st->id == ID_CHEST, remove = d->chested && stack_empty(st);
        if (add || remove) {
            d->chested = add;
            for (int i = 2; i < 17; i++) { stack_free(&d->items[i]); memset(&d->items[i], 0, sizeof d->items[i]); }
            horse_update_slots(e);
            stack_free(st);
            return 1;
        }
    }
    int n = slot - 400;
    if (n >= 0 && n < 2) {
        if (n == 0 && (stack_empty(st) || st->id != 329)) return 0;
        if (n == 1) {
            int wears = d->htype == HT_HORSE || d->htype == HT_LLAMA;
            int armor = d->htype == HT_HORSE ? horse_armor_type(st) != 0 : !stack_empty(st) && st->id == ID_CARPET;
            if (!wears || !armor) return 0;
        }
    } else {
        n = slot - 500 + 2;
        if (n < 2 || n >= size) return 0;
    }
    ItemStack old = d->items[1];
    old.tag = NULL;              /* only the id is looked at */
    stack_free(&d->items[n]);
    d->items[n] = *st;
    if (!stack_empty(&d->items[n]) && d->items[n].count > 64) d->items[n].count = 64;
    horse_inventory_changed(e, &old);   /* the container's markDirty -> onInventoryChanged */
    horse_update_slots(e);
    return 1;
}

/* EntityVillager.verifySellingItem (InventoryMerchant.resetRecipeAndSlots; gui_entity.c) */
void villager_verify_selling_item(Entity *e, const ItemStack *st) {
    if (!e || !e->data || !entity_is_type(e, "villager")) return;
    int talk = entity_vt(e)->talk_interval(e);
    if (e->lv->living_sound_time > -talk + 20) {
        e->lv->living_sound_time = -talk;
        entity_play_sound(e, stack_empty(st) ? "entity.villager.no" : "entity.villager.yes", entity_vt(e)->sound_volume(e), living_sound_pitch(e));
    }
}
