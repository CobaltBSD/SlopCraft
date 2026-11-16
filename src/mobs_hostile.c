/* mobs_hostile.c - EntityZombie (+ EntityHusk, EntityZombieVillager, EntityPigZombie, EntityGiantZombie),
 * AbstractSkeleton (skeleton, stray, wither skeleton), EntityCreeper, EntitySpider / EntityCaveSpider, EntityEnderman,
 * EntitySilverfish, EntityEndermite, EntityWitch, EntityBlaze, EntityGhast, EntitySlime / EntityMagmaCube.
 * Guardians, shulkers, illagers, vex and the bosses are in mobs_hostile2.c. */
#include "entity_internal.h"
#include "mods.h"   /* Forge's EnderTeleportEvent (mods agent) */
#include "advancements.h"   /* advancements hooks */
#include <time.h>

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);

enum { I_IRON_SHOVEL = 256, I_IRON_AXE = 258, I_FLINT_AND_STEEL = 259, I_BOW = 261, I_ARROW = 262, I_IRON_SWORD = 267,
       I_STONE_SWORD = 272, I_GOLD_SWORD = 283, I_GOLDEN_APPLE = 322, I_SKULL = 397, I_RECORD_13 = 2256, I_RECORD_WAIT = 2267,
       I_SPLASH_POTION = 438, I_SPECTRAL_ARROW = 439, I_TIPPED_ARROW = 440 };

#define MONSTER (ETF_LIVING | ETF_AI | ETF_MONSTER)

static JRandom *R(Entity *e) { return &e->rand; }
static float limit_angle(float cur, float target, float max) {
    float f = wrapf(target - cur);
    if (f > max) f = max;
    if (f < -max) f = -max;
    float r = cur + f;
    if (r < 0.0f) r += 360.0f;
    else if (r > 360.0f) r -= 360.0f;
    return r;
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

static void uuid_const(const char *s, int64_t *m, int64_t *l) { uuid_from_string(s, m, l); }

static int is_halloween(void) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    return tm && tm->tm_mon + 1 == 10 && tm->tm_mday == 31;
}

int stack_is_damageable(const ItemStack *s);   /* item.c: ItemStack.isItemStackDamageable */

/* EntityZombie / AbstractSkeleton onLivingUpdate: the helmet-or-burn part once the sun check passed */
static void sun_damage_helmet_or_burn(Entity *e) {
    int burn = 1;
    ItemStack *head = living_slot(e, EQ_HEAD);
    if (!stack_empty(head)) {
        const Item *it = item_by_id(head->id);
        if (it && stack_is_damageable(head)) {   /* audit: honours the Unbreakable tag like isItemStackDamageable */
            head->damage += jr_next_int_n(R(e), 2);
            if (head->damage >= it->max_damage) {
                living_render_broken_item(e, head);
                stack_free(head);
                memset(head, 0, sizeof *head);
            }
        }
        burn = 0;
    }
    if (burn) entity_set_fire(e, 8);
}

/* EntityZombie.onLivingUpdate sun check (sky tested at eye height); callers skip children and husks */
static void zombie_burn_in_daylight(Entity *e) {
    World *w = e->world;
    if (!world_is_daytime(w)) return;
    float f = entity_brightness(e);
    if (!(f > 0.5f && jr_next_float(R(e)) * 30.0f < (f - 0.4f) * 2.0f)) return;
    if (!world_can_see_sky(w, floor_i(e->posX), floor_i(e->posY + (double)entity_get_eye_height(e)), floor_i(e->posZ))) return;
    sun_damage_helmet_or_burn(e);
}

/* AbstractSkeleton.onLivingUpdate sun check: sky tested at Math.round(posY), one block higher when riding a boat */
static void skeleton_burn_in_daylight(Entity *e) {
    World *w = e->world;
    if (!world_is_daytime(w)) return;
    float f = entity_brightness(e);
    int y = floor_i(floor(e->posY + 0.5));
    if (e->riding && entity_is_type(e->riding, "boat")) y++;
    if (!(f > 0.5f && jr_next_float(R(e)) * 30.0f < (f - 0.4f) * 2.0f)) return;
    if (!world_can_see_sky(w, floor_i(e->posX), y, floor_i(e->posZ))) return;
    sun_damage_helmet_or_burn(e);
}

static int top_solid(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->face_shape(b, s, w, x, y, z, FACE_UP) == SHAPE_SOLID;
}

static void copy_name(Entity *to, Entity *from) {
    if (from->custom_name) { free(to->custom_name); to->custom_name = xstrdup(from->custom_name); to->custom_name_visible = from->custom_name_visible; }
}

static int undead_attr(const Entity *e) { (void)e; return CREATURE_UNDEAD; }
static int arthropod_attr(const Entity *e) { (void)e; return CREATURE_ARTHROPOD; }
static void no_fall(Entity *e, float d, float m) { (void)e; (void)d; (void)m; }
static int peaceful_ok(Entity *e) { return e->world->info.difficulty != 0; }
static int not_colliding_no_liquid(Entity *e) {
    if (!world_check_no_entity_collision(e->world, e->bb, e)) return 0;
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, e->bb, &l);
    int empty = l.count == 0;
    free(l.boxes);
    return empty && !world_contains_any_liquid(e->world, e->bb);
}

/* the `getTrueSource() instanceof EntityCreeper && getPowered() && ableToCauseSkullDrop()` test of the skull-dropping
 * onDeath overrides, followed by incrementDroppedSkulls() when it passes (creeper section) */
static int creeper_consume_skull(Entity *src);

/* ================================================================== zombies */
typedef struct {
    int child, arms_raised, can_break_doors;
    int profession;                         /* zombie villager, -1 otherwise */
    int conversion_time;                    /* -1 not converting */
    int converting;                         /* EntityZombieVillager CONVERTING (audit: separate from the timer) */
    int64_t conv_most, conv_least; int has_conv_player;
    int anger, sound_delay;                 /* pigman */
    int64_t hurt_most, hurt_least; int has_hurt_by;
} ZombieData;
#define ZD(e) DATA(e, ZombieData)

static int is_husk(const Entity *e) { return entity_is_type(e, "husk"); }
static int is_zvillager(const Entity *e) { return entity_is_type(e, "zombie_villager"); }
static int is_pigman(const Entity *e) { return entity_is_type(e, "zombie_pigman"); }

void zombie_set_arms_raised(Entity *e, int raised) {
    if (e && e->data && e->type && e->type->vt && e->lv && (entity_is_type(e, "zombie") || is_husk(e) || is_zvillager(e) || is_pigman(e)))
        ZD(e)->arms_raised = raised;
}

static int zombie_is_child(const Entity *e) { return ZD(e)->child; }

static void zombie_set_child(Entity *e, int child) {
    ZombieData *d = ZD(e);
    d->child = child;
    int64_t m, l;
    uuid_const("B9766B59-9566-4402-BC1F-2EE2A276D836", &m, &l);
    living_remove_modifier(e, ATTR_MOVEMENT_SPEED, m, l);
    if (child) living_add_modifier(e, ATTR_MOVEMENT_SPEED, m, l, "Baby speed boost", 0.5, 1, 1);
    float mult = child ? 0.5f : 1.0f;
    float w = e->type->width, h = e->type->height;
    entity_set_size(e, w * mult, h * mult);
}

static void zombie_set_break_doors(Entity *e, int enabled) {
    ZombieData *d = ZD(e);
    if (d->can_break_doors == enabled) return;
    d->can_break_doors = enabled;
    e->lv->nav.can_open_doors = enabled;
    if (enabled) ai_add(e, 1, &AI_BREAK_DOOR);
    else ai_remove(e, &AI_BREAK_DOOR, 0);
}

/* EntityZombie.applyEntityAttributes (the reinforcement chance roll uses the zombie's Random for every subclass) */
static void zombie_attributes(Entity *e) {
    ZombieData *d = ZD(e);
    d->profession = is_zvillager(e) ? 0 : -1;   /* audit: PROFESSION data parameter defaults to 0 */
    d->conversion_time = -1;
    living_set_base(e, ATTR_FOLLOW_RANGE, 35.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.23f);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 3.0);
    living_set_base(e, ATTR_ARMOR, 2.0);
    living_register_attr(e, ATTR_SPAWN_REINFORCEMENTS, jr_next_double(R(e)) * (double)0.1f);
}

static void zombie_construct(Entity *e) {
    zombie_attributes(e);
    ai_add(e, 0, &AI_SWIMMING);
    AITask *t = ai_add(e, 2, &AI_ATTACK_MELEE); t->speed = 1.0; t->b2 = 1;
    ai_add(e, 5, &AI_MOVE_TOWARDS_RESTRICTION)->speed = 1.0;
    wander_avoid(e, 7, 1.0);
    watch(e, 8, "player", 8.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
    ai_add(e, 6, &AI_MOVE_THROUGH_VILLAGE)->speed = 1.0;
    hurt_by(e, 1, 1, "zombie_pigman");
    nat(e, 2, "player", 1);
    nat(e, 3, "villager", 0);
    nat(e, 3, "villager_golem", 1);
}

static void pigman_construct(Entity *e) {
    e->isImmuneToFire = 1;
    zombie_attributes(e);   /* audit: super.applyEntityAttributes consumes rand.nextDouble() before the 0.0 override */
    living_set_base(e, ATTR_SPAWN_REINFORCEMENTS, 0.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.23f);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 5.0);
    ai_add(e, 0, &AI_SWIMMING);
    AITask *t = ai_add(e, 2, &AI_ATTACK_MELEE); t->speed = 1.0; t->b2 = 1;
    ai_add(e, 5, &AI_MOVE_TOWARDS_RESTRICTION)->speed = 1.0;
    wander_avoid(e, 7, 1.0);
    watch(e, 8, "player", 8.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
}

/* EntityPigZombie.setRevengeTarget / becomeAngryAt */
static int pigman_is_angry(Entity *e) { return ZD(e)->anger > 0; }
static void pigman_set_revenge(Entity *e, Entity *target) {
    living_set_revenge_target(e, target);
    if (target) { ZD(e)->hurt_most = target->uuid_most; ZD(e)->hurt_least = target->uuid_least; ZD(e)->has_hurt_by = 1; }
}
static void pigman_become_angry(Entity *e, Entity *target) {
    ZombieData *d = ZD(e);
    d->anger = 400 + jr_next_int_n(R(e), 400);
    d->sound_delay = jr_next_int_n(R(e), 40);
    if (target && entity_is_living(target)) pigman_set_revenge(e, target);   /* audit: virtual call records HurtBy */
}

/* EntityPigZombie.AITargetAggressor: isAngry() && super.shouldExecute() */
static int pigman_target_exec(Entity *e, AITask *t) { (void)t; return pigman_is_angry(e); }

/* EntityPigZombie.AIHurtByAggressor: EntityAIHurtByTarget(this, true) whose setEntityAttackTarget also makes every
 * alerted pigman becomeAngryAt the revenge target (alertOthers lists EntityPigZombie.class only). */
static AITaskClass AI_PIGMAN_HURT_BY;
static int pigman_help_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_type(o, "zombie_pigman"); }
static void pigman_hbt_start(Entity *e, AITask *t) {
    int help = t->i1;
    t->i1 = 0;
    AI_HURT_BY_TARGET.start(e, t);   /* setAttackTarget(revenge), revenge timer, unseen memory, EntityAITarget start */
    t->i1 = help;
    Entity *rt = e->lv->revenge_target;
    if (!help || !rt) return;
    double d = follow_range(e);
    AABB box = aabb_grow(aabb(e->posX, e->posY, e->posZ, e->posX + 1.0, e->posY + 1.0, e->posZ + 1.0), d, 10.0, d);
    Entity *local[128], **list;
    int n;
    list = living_query_all(e->world, NULL, box, pigman_help_filter, NULL, local, 128, &n);
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        if (o == e || living_attack_target(o)) continue;
        const EntityVT *ovt = entity_vt(o);
        if (ovt->is_on_same_team && ovt->is_on_same_team(o, rt)) continue;
        ovt->set_attack_target(o, rt);
        pigman_become_angry(o, rt);
    }
    if (list != local) free(list);
}

static void pigman_setup_ai(Entity *e) {
    if (!AI_PIGMAN_HURT_BY.name) {
        AI_PIGMAN_HURT_BY = AI_HURT_BY_TARGET;
        AI_PIGMAN_HURT_BY.name = "PigZombieHurtByAggressor";
        AI_PIGMAN_HURT_BY.start = pigman_hbt_start;
    }
    ai_add_target(e, 1, &AI_PIGMAN_HURT_BY)->i1 = 1;
    AITask *t = nat(e, 2, "player", 1);
    t->exec_hook = pigman_target_exec;
}

static void pigman_construct_full(Entity *e) { pigman_construct(e); pigman_setup_ai(e); }

static void zombie_update_ai(Entity *e) {
    if (!is_pigman(e)) return;
    ZombieData *d = ZD(e);
    int64_t m, l;
    uuid_const("49455A49-7EC5-45BA-B886-3B90B23A1718", &m, &l);
    if (pigman_is_angry(e)) {
        if (!zombie_is_child(e) && !living_has_modifier(e, ATTR_MOVEMENT_SPEED, m, l))   /* audit: babies get no boost */
            living_add_modifier(e, ATTR_MOVEMENT_SPEED, m, l, "Attacking speed boost", 0.05, 0, 0);
        d->anger--;
    } else if (living_has_modifier(e, ATTR_MOVEMENT_SPEED, m, l)) {
        living_remove_modifier(e, ATTR_MOVEMENT_SPEED, m, l);
    }
    if (d->sound_delay > 0 && --d->sound_delay == 0) {
        float r1 = jr_next_float(R(e));   /* audit: Java evaluates the two nextFloat() calls left to right */
        float r2 = jr_next_float(R(e));
        entity_play_sound(e, "entity.zombie_pig.angry", entity_vt(e)->sound_volume(e) * 2.0f, ((r1 - r2) * 0.2f + 1.0f) * 1.8f);
    }
    if (d->anger > 0 && d->has_hurt_by && !e->lv->revenge_target) {
        /* audit: runs even when the player is not online (revenge target / attackingPlayer become null, recentlyHit is
         * still set to the revenge timer) */
        Entity *p = world_player_by_uuid(e->world, d->hurt_most, d->hurt_least);
        pigman_set_revenge(e, p);
        e->lv->attacking_player = p;
        e->recentlyHit = e->lv->revenge_timer;
    }
}

static void zombie_living_update(Entity *e) {
    /* audit: shouldBurnInDay is only false for husks (pigmen still wear down helmets); no isEntityAlive check */
    if (!zombie_is_child(e) && !is_husk(e)) zombie_burn_in_daylight(e);
    living_on_living_update(e);
}

static void zombie_finish_conversion(Entity *e);

static void zombie_tick(Entity *e) {
    ZombieData *d = ZD(e);
    if (is_zvillager(e) && d->converting) {
        /* EntityZombieVillager.getConversionProgress: (int) casts truncate toward zero */
        int n = 1;
        if (jr_next_float(R(e)) < 0.01f) {
            int beds = 0;
            int x0 = (int)e->posX, y0 = (int)e->posY, z0 = (int)e->posZ;
            for (int x = x0 - 4; x < x0 + 4 && beds < 14; x++)
                for (int y = y0 - 4; y < y0 + 4 && beds < 14; y++)
                    for (int z = z0 - 4; z < z0 + 4 && beds < 14; z++) {
                        int id = BS_ID(world_get_state(e->world, x, y, z));
                        if (id == ID_IRON_BARS || id == ID_BED) {
                            if (jr_next_float(R(e)) < 0.3f) n++;
                            beds++;
                        }
                    }
        }
        d->conversion_time -= n;
        if (d->conversion_time <= 0) { zombie_finish_conversion(e); return; }
    }
    living_tick(e);
}

/* new AttributeModifier(name, -0.05f, 0) on SPAWN_REINFORCEMENTS_CHANCE (a fresh random UUID each time); every
 * charge stays a separate saved modifier (audit: charges past the eighth were merged into one) */
static void zombie_reinforcement_charge(Entity *e, const char *name) {
    const double amount = (double)-0.05f;
    int64_t m, l;
    living_random_uuid(&m, &l);
    living_add_modifier(e, ATTR_SPAWN_REINFORCEMENTS, m, l, name, amount, 0, 1);
}

/* MathHelper.getInt(rand, 7, 40) * MathHelper.getInt(rand, -1, 1), Java's left-to-right evaluation order */
static int zombie_reinforcement_offset(JRandom *r) {
    int a = mh_get_int(r, 7, 40);
    int b = mh_get_int(r, -1, 1);
    return a * b;
}

static int zombie_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (is_pigman(e)) {
        /* EntityPigZombie.attackEntityFrom, then super (EntityZombie) - pigmen use the reinforcement code as well */
        if (entity_invulnerable_to(e, s)) return 0;
        if (s->source && s->source->kind == ENT_PLAYER) pigman_become_angry(e, s->source);
    }
    if (!living_attack_from(e, s, amount)) return 0;
    World *w = e->world;
    Entity *target = living_attack_target(e);
    if (!target && s->source && entity_is_living(s->source)) target = s->source;
    if (target && w->info.difficulty == 3 && (double)jr_next_float(R(e)) < entity_attribute(e, ATTR_SPAWN_REINFORCEMENTS) &&
        gamerule_bool(w, "doMobSpawning", 1)) {
        int i = floor_i(e->posX), j = floor_i(e->posY), k = floor_i(e->posZ);
        /* audit: always new EntityZombie(world), whatever the caller's subclass (husk, zombie villager, pigman) */
        Entity *z = entity_create(w, entity_type_by_name("zombie"));
        for (int l = 0; z && l < 50; l++) {
            int x = i + zombie_reinforcement_offset(R(e));
            int y = j + zombie_reinforcement_offset(R(e));
            int zz = k + zombie_reinforcement_offset(R(e));
            if (!top_solid(w, x, y - 1, zz) || world_light_from_neighbors(w, x, y, zz) >= 10) continue;
            entity_set_position(z, (double)x, (double)y, (double)zz);
            if (world_is_any_player_within(w, x, y, zz, 7.0) || !not_colliding_no_liquid(z)) continue;
            world_add_entity(w, z);
            entity_vt(z)->set_attack_target(z, target);
            entity_after_spawn_init(z);
            zombie_reinforcement_charge(e, "Zombie reinforcement caller charge");
            zombie_reinforcement_charge(z, "Zombie reinforcement callee charge");
            z = NULL;
            break;
        }
        if (z) entity_free(z);
    }
    return 1;
}

static int zombie_attack_as_mob(Entity *e, Entity *target) {
    int ok = living_attack_entity_as_mob(e, target);
    if (!ok) return 0;
    World *w = e->world;
    float f = difficulty_additional_at(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
    if (stack_empty(living_slot(e, EQ_MAINHAND)) && entity_is_burning(e) && jr_next_float(R(e)) < f * 0.3f)
        entity_set_fire(target, 2 * (int)f);
    if (is_husk(e) && stack_empty(living_slot(e, EQ_MAINHAND)) && entity_is_living(target))
        entity_add_potion(target, EFF_HUNGER, 140 * (int)f, 0, 0, 1);
    return ok;
}

static void zombie_equipment(Entity *e, float clamped) {
    /* audit: EntityPigZombie.setEquipmentBasedOnDifficulty does not call super - golden sword only, no armor roll */
    if (is_pigman(e)) { living_set_slot(e, EQ_MAINHAND, stack_make(I_GOLD_SWORD, 1, 0)); return; }
    living_set_equipment_based_on_difficulty(e, clamped);
    if (jr_next_float(R(e)) < (e->world->info.difficulty == 3 ? 0.05f : 0.01f)) {
        int i = jr_next_int_n(R(e), 3);
        living_set_slot(e, EQ_MAINHAND, stack_make(i == 0 ? I_IRON_SWORD : I_IRON_SHOVEL, 1, 0));
    }
}

/* EntitySelectors.IS_STANDALONE on EntityChicken.class */
static int standalone_chicken(Entity *o, void *ctx) {
    (void)ctx;
    return entity_is_type(o, "chicken") && entity_is_alive(o) && !o->passenger_count && !o->riding;
}

/* EntityZombie.onInitialSpawn (+ EntityZombieVillager's profession roll first). group_child: -1 = use the
 * IEntityLivingData of the call (entity_spawn_group: null or an empty pack slot makes a new GroupData that rolls
 * world.rand < 0.05 and is stored for the rest of the pack; a zombie GroupData passes its isChild on; any other kind
 * fails the instanceof and skips the child block), else the isChild of a GroupData made by the caller. */
static void zombie_initial_group(Entity *e, float f, int group_child) {
    World *w = e->world;
    /* before super.onInitialSpawn; Forge's VillagerRegistry.setRandomProfession: any registered profession */
    if (is_zvillager(e)) ZD(e)->profession = jr_next_int_n(&w->rand, g_villager_mod_hooks ? g_villager_mod_hooks->profession_count() : 6);
    living_on_initial_spawn(e, f);
    Living *lv = e->lv;
    lv->can_pick_up_loot = jr_next_float(R(e)) < 0.55f * f;
    int child = group_child;
    if (child < 0) {
        SpawnGroupData *g = entity_spawn_group();
        if (!g || g->kind == SGD_NONE) {
            child = jr_next_float(&w->rand) < 0.05f;
            if (g) { g->kind = SGD_ZOMBIE; g->value = child; }
        } else {
            child = g->kind == SGD_ZOMBIE ? g->value : 0;
        }
    }
    if (child) {
        zombie_set_child(e, 1);
        if ((double)jr_next_float(&w->rand) < 0.05) {
            Entity *list[64];
            AABB box = aabb_grow(e->bb, 5.0, 3.0, 5.0);
            int n = world_entities_in_aabb(w, NULL, box, standalone_chicken, NULL, list, 64);
            if (n > 0) {   /* list.get(0), no age check */
                Entity *c = list[0];
                void chicken_set_jockey(Entity *e, int v);
                chicken_set_jockey(c, 1);
                entity_start_riding(e, c, 0);
            }
        } else if ((double)jr_next_float(&w->rand) < 0.05) {
            Entity *c = entity_create_by_name(w, "chicken");
            if (c) {
                entity_set_location_and_angles(c, e->posX, e->posY, e->posZ, e->rotationYaw, 0.0f);
                entity_after_spawn_init(c);
                void chicken_set_jockey(Entity *e, int v);
                chicken_set_jockey(c, 1);
                world_add_entity(w, c);
                entity_start_riding(e, c, 0);
            }
        }
    }
    zombie_set_break_doors(e, jr_next_float(R(e)) < f * 0.1f);   /* audit: pigmen too (inherited) */
    zombie_equipment(e, f);
    living_set_enchantment_based_on_difficulty(e, f);
    if (stack_empty(living_slot(e, EQ_HEAD)) && is_halloween() && jr_next_float(R(e)) < 0.25f) {
        living_set_slot(e, EQ_HEAD, stack_make(jr_next_float(R(e)) < 0.1f ? ID_LIT_PUMPKIN : ID_PUMPKIN, 1, 0));
        lv->armor_drop[3] = 0.0f;
    }
    /* modifier UUIDs come from living_random_uuid (vanilla: ThreadLocalRandom), amounts from the zombie's Random */
    int64_t um, ul;
    living_random_uuid(&um, &ul);
    living_add_modifier(e, ATTR_KNOCKBACK_RESISTANCE, um, ul, "Random spawn bonus", jr_next_double(R(e)) * (double)0.05f, 0, 1);
    double d = jr_next_double(R(e)) * 1.5 * (double)f;
    if (d > 1.0) { living_random_uuid(&um, &ul); living_add_modifier(e, ATTR_FOLLOW_RANGE, um, ul, "Random zombie-spawn bonus", d, 2, 1); }
    if (jr_next_float(R(e)) < f * 0.05f) {
        double amt = jr_next_double(R(e)) * 0.25 + 0.5;
        living_random_uuid(&um, &ul);
        living_add_modifier(e, ATTR_SPAWN_REINFORCEMENTS, um, ul, "Leader zombie bonus", amt, 0, 1);
        amt = jr_next_double(R(e)) * 3.0 + 1.0;
        living_random_uuid(&um, &ul);
        living_add_modifier(e, ATTR_MAX_HEALTH, um, ul, "Leader zombie bonus", amt, 2, 1);
        zombie_set_break_doors(e, 1);
    }
}

static void zombie_initial(Entity *e, float f) { zombie_initial_group(e, f, -1); }


static int husk_can_spawn(Entity *e) {
    return living_can_spawn_here_default(e) && world_can_see_sky(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
}

void zombie_convert_villager(Entity *villager, Entity *zombie) {
    World *w = villager->world;
    Entity *z = entity_create_by_name(w, "zombie_villager");
    if (!z) return;
    entity_set_location_and_angles(z, villager->posX, villager->posY, villager->posZ, villager->rotationYaw, villager->rotationPitch);
    entity_set_dead(villager);   /* world.removeEntity(villager) */
    /* onInitialSpawn(difficulty at the new zombie, new GroupData(false)): no world.rand child roll, no jockey */
    zombie_initial_group(z, difficulty_clamped_at(w, floor_i(z->posX), floor_i(z->posY), floor_i(z->posZ)), 0);
    ZD(z)->profession = entity_get_int(villager, "villager.profession", 0);
    int child = entity_vt(villager)->is_child(villager);
    zombie_set_child(z, child);
    z->lv->no_ai = villager->lv->no_ai;
    copy_name(z, villager);
    world_add_entity(w, z);
    Entity *at = zombie ? zombie : z;   /* audit: the event is played at the killer's BlockPos */
    world_play_event(w, NULL, 1026, floor_i(at->posX), floor_i(at->posY), floor_i(at->posZ), 0);
}

/* EntityZombie.onKillEntity - inherited unchanged by husks, zombie villagers and pigmen */
static void zombie_on_kill(Entity *e, Entity *victim) {
    int diff = e->world->info.difficulty;
    if ((diff == 2 || diff == 3) && entity_is_type(victim, "villager")) {
        if (diff != 3 && jr_next_bool(R(e))) return;
        zombie_convert_villager(victim, e);
    }
}

/* EntityZombie.onDeath: a charged creeper's skull charge is used up for every subclass, but only the plain zombie
 * has a skull (getSkullDrop is EMPTY for husks, zombie villagers and pigmen) */
static void zombie_on_death(Entity *e, const DamageSource *s) {
    living_on_death(e, s);
    if (creeper_consume_skull(s->source) && entity_is_type(e, "zombie"))
        entity_drop_item(e, stack_make(I_SKULL, 1, 2), 0.0f);
}

/* EntityZombieVillager.getProfession: Math.max(PROFESSION % 6, 0) */
static int zv_profession(const Entity *e) {
    /* Forge's getProfession: any registered profession (a mod's past vanilla's six), vanilla's % 6 without them */
    if (g_villager_mod_hooks) { int p = ZD(e)->profession; return p > 0 && p < g_villager_mod_hooks->profession_count() ? p : 0; }
    int p = ZD(e)->profession % 6;
    return p < 0 ? 0 : p;
}

/* EntityZombieVillager.startConverting */
static void zv_start_converting(Entity *e, int has_player, int64_t most, int64_t least, int ticks, int from_nbt) {
    ZombieData *d = ZD(e);
    d->has_conv_player = has_player;
    if (has_player) { d->conv_most = most; d->conv_least = least; }
    d->conversion_time = ticks;
    d->converting = 1;
    entity_remove_potion(e, EFF_WEAKNESS);
    int amp = e->world->info.difficulty - 1;   /* audit: Math.min(difficulty id - 1, 0), so never above level I */
    if (amp > 0) amp = 0;
    entity_add_potion(e, EFF_STRENGTH, ticks, amp, 0, 1);
    if (from_nbt) return;   /* setEntityState(16) from readEntityFromNBT reaches no client (entity not tracked yet) */
    /* setEntityState(16): each client's handleStatusUpdate plays the cure sound (entity_living.c) */
    world_set_entity_state(e, 16);
}

static int zombie_experience(Entity *e, Entity *player) {
    if (zombie_is_child(e)) e->lv->experience_value = (int)((float)e->lv->experience_value * 2.5f);
    return living_experience_default(e, player);
}

static float zombie_eye(const Entity *e) { return zombie_is_child(e) ? 0.93f : 1.74f; }
static double zombie_y_offset(Entity *e) { return zombie_is_child(e) ? 0.0 : -0.45; }

static int zombie_can_equip(Entity *e, const ItemStack *s) {
    return !(s->id == 344 && zombie_is_child(e) && e->riding);   /* egg */
}

/* zombie villager curing */
static int zombie_interact(Entity *e, Entity *player, int hand) {
    if (!is_zvillager(e)) return 0;
    ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (!stack_empty(st) && st->id == I_GOLDEN_APPLE && st->damage == 0 && entity_potion_amplifier(e, EFF_WEAKNESS) >= 0) {
        if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
        zv_start_converting(e, 1, player->uuid_most, player->uuid_least, jr_next_int_n(R(e), 2401) + 3600, 0);
        return 1;
    }
    return 0;
}

/* EntityZombieVillager.finishConversion */
static void zombie_finish_conversion(Entity *e) {
    World *w = e->world;
    Entity *v = entity_create_by_name(w, "villager");
    if (!v) return;
    entity_set_location_and_angles(v, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch);
    /* audit: setProfession + finalizeMobSpawn(difficulty, null, false) = EntityLiving.onInitialSpawn, then
     * setAdditionalAItasks + populateBuyingList once (no random profession, no second trade tier); no equipment copy */
    living_on_initial_spawn(v, difficulty_clamped_at(w, floor_i(v->posX), floor_i(v->posY), floor_i(v->posZ)));
    villager_set_profession(v, zv_profession(e));
    villager_set_looking_for_home(v);   /* entityVillager.setLookingForHome() */
    if (zombie_is_child(e)) ageable_set_growing_age(v, -24000);
    entity_set_dead(e);   /* world.removeEntity(this) */
    v->lv->no_ai = e->lv->no_ai;
    copy_name(v, e);
    world_add_entity(w, v);
    if (ZD(e)->has_conv_player) adv_on_cured(e, v, ZD(e)->conv_most, ZD(e)->conv_least);   /* advancements: cured_zombie_villager */
    entity_add_potion(v, EFF_NAUSEA, 200, 0, 0, 1);
    world_play_event(w, NULL, 1027, (int)e->posX, (int)e->posY, (int)e->posZ, 0);   /* audit: (int) casts, not floor */
}

static const char *zombie_ambient(Entity *e) {
    if (is_husk(e)) return "entity.husk.ambient";
    if (is_zvillager(e)) return "entity.zombie_villager.ambient";
    if (is_pigman(e)) return "entity.zombie_pig.ambient";
    return "entity.zombie.ambient";
}
static const char *zombie_hurt(Entity *e, const DamageSource *s) {
    (void)s;
    if (is_husk(e)) return "entity.husk.hurt";
    if (is_zvillager(e)) return "entity.zombie_villager.hurt";
    if (is_pigman(e)) return "entity.zombie_pig.hurt";
    return "entity.zombie.hurt";
}
static const char *zombie_death(Entity *e) {
    if (is_husk(e)) return "entity.husk.death";
    if (is_zvillager(e)) return "entity.zombie_villager.death";
    if (is_pigman(e)) return "entity.zombie_pig.death";
    return "entity.zombie.death";
}
static void zombie_step(Entity *e, int x, int y, int z, BState s) {
    (void)x; (void)y; (void)z; (void)s;
    entity_play_sound(e, is_husk(e) ? "entity.husk.step" : is_zvillager(e) ? "entity.zombie_villager.step" : "entity.zombie.step", 0.15f, 1.0f);
}
static const char *zombie_loot(Entity *e) {
    if (is_husk(e)) return "minecraft:entities/husk";
    if (is_zvillager(e)) return "minecraft:entities/zombie_villager";
    if (is_pigman(e)) return "minecraft:entities/zombie_pigman";
    return "minecraft:entities/zombie";
}

static void zombie_read(Entity *e, const Nbt *t) {
    ZombieData *d = ZD(e);
    if (nbt_int(t, "IsBaby", 0)) zombie_set_child(e, 1);
    zombie_set_break_doors(e, nbt_int(t, "CanBreakDoors", 0) != 0);
    if (is_zvillager(e)) {
        d->profession = (int)nbt_int(t, "Profession", 0);
        if (g_villager_mod_hooks && nbt_has(t, "ProfessionName")) {
            int id = g_villager_mod_hooks->profession_id(nbt_string(t, "ProfessionName", ""));
            d->profession = id >= 0 ? id : 0;
        }
        const Nbt *ct = nbt_get(t, "ConversionTime");
        if (ct && ct->type >= TAG_BYTE && ct->type <= TAG_DOUBLE && nbt_int(t, "ConversionTime", -1) > -1) {
            int64_t m = 0, l = 0;
            int has = nbt_get_uuid(t, "ConversionPlayer", &m, &l);
            zv_start_converting(e, has, m, l, (int)nbt_int(t, "ConversionTime", -1), 1);
        }
    }
    if (is_pigman(e)) {
        d->anger = (int16_t)nbt_int(t, "Anger", 0);
        const char *s = nbt_string(t, "HurtBy", "");
        if (s && *s) {
            d->has_hurt_by = uuid_from_string(s, &d->hurt_most, &d->hurt_least);
            if (d->has_hurt_by) {
                Entity *p = world_player_by_uuid(e->world, d->hurt_most, d->hurt_least);
                pigman_set_revenge(e, p);
                if (p) { e->lv->attacking_player = p; e->recentlyHit = e->lv->revenge_timer; }
            }
        }
    }
}

static void zombie_write(Entity *e, Nbt *t) {
    ZombieData *d = ZD(e);
    if (d->child) nbt_set_int(t, TAG_BYTE, "IsBaby", 1);
    else nbt_remove(t, "IsBaby");
    nbt_set_int(t, TAG_BYTE, "CanBreakDoors", d->can_break_doors);
    if (is_zvillager(e)) {
        nbt_set_int(t, TAG_INT, "Profession", zv_profession(e));
        if (g_villager_mod_hooks) {
            const char *pn = g_villager_mod_hooks->profession_name(zv_profession(e));
            if (pn) nbt_set_string(t, "ProfessionName", pn);
        }
        nbt_set_int(t, TAG_INT, "ConversionTime", d->converting ? d->conversion_time : -1);
        if (d->has_conv_player) nbt_set_uuid(t, "ConversionPlayer", d->conv_most, d->conv_least);
    }
    if (is_pigman(e)) {
        nbt_set_int(t, TAG_SHORT, "Anger", (int16_t)d->anger);
        if (d->has_hurt_by) { char buf[40]; uuid_to_string(d->hurt_most, d->hurt_least, buf); nbt_set_string(t, "HurtBy", buf); }
        else nbt_set_string(t, "HurtBy", "");
    }
}

static int zombie_get_int(const Entity *e, const char *k, int *o) {
    ZombieData *d = ZD(e);
    if (!strcmp(k, "zombie.villager_profession")) { *o = is_zvillager(e) ? zv_profession(e) : -1; return 1; }
    if (!strcmp(k, "zombie.arms_raised")) { *o = d->arms_raised; return 1; }
    if (!strcmp(k, "zombie.converting")) { *o = d->converting; return 1; }
    if (!strcmp(k, "zombie.conversion_time")) { *o = d->conversion_time; return 1; }
    if (!strcmp(k, "zombie.break_doors")) { *o = d->can_break_doors; return 1; }
    if (!strcmp(k, "pigman.anger")) { *o = d->anger; return 1; }
    if (!strcmp(k, "zombie.husk")) { *o = is_husk(e); return 1; }
    if (!strcmp(k, "zombie.child")) { *o = d->child; return 1; }
    if (!strcmp(k, "child")) { *o = d->child; return 1; }
    if (!strcmp(k, "swinging_arms")) { *o = d->arms_raised; return 1; }
    return 0;
}

static int pigman_can_spawn(Entity *e) { return peaceful_ok(e); }
static int zombie_interact_pigman(Entity *e, Entity *p, int hand) { (void)e; (void)p; (void)hand; return 0; }

static int zombie_set_int(Entity *e, const char *k, int v) {
    ZombieData *d = ZD(e);
    if (!strcmp(k, "zombie.child") || !strcmp(k, "child")) { if ((v != 0) != d->child) zombie_set_child(e, v != 0); return 1; }
    if (!strcmp(k, "zombie.arms_raised")) { d->arms_raised = v != 0; return 1; }
    if (!strcmp(k, "zombie.converting")) { d->converting = v != 0; return 1; }   /* client-side CONVERTING flag */
    if (!strcmp(k, "zombie.villager_profession")) { if (is_zvillager(e)) d->profession = v; return 1; }
    return 0;
}
#define ZOMBIE_VT_BASE \
    .tick = zombie_tick, .living_update = zombie_living_update, .attack_from = zombie_attack_from, \
    .attack_entity_as_mob = zombie_attack_as_mob, .on_initial_spawn = zombie_initial, .on_kill_entity = zombie_on_kill, \
    .experience = zombie_experience, .eye_height = zombie_eye, .y_offset = zombie_y_offset, .is_child = zombie_is_child, \
    .creature_attribute = undead_attr, .ambient_sound = zombie_ambient, .hurt_sound = zombie_hurt, .death_sound = zombie_death, \
    .step_sound = zombie_step, .loot_table = zombie_loot, .read_nbt = zombie_read, .write_nbt = zombie_write, \
    .get_int = zombie_get_int, .set_int = zombie_set_int, .can_equip_item = zombie_can_equip, .update_ai_tasks = zombie_update_ai, \
    .on_death = zombie_on_death

/* EntityZombieVillager.getSoundPitch: base 2.0 for children (EntityLivingBase uses 1.5) */
static float zv_sound_pitch(Entity *e) {
    float r1 = jr_next_float(R(e));
    float r2 = jr_next_float(R(e));
    return (r1 - r2) * 0.2f + (zombie_is_child(e) ? 2.0f : 1.0f);
}
/* EntityZombieVillager.canDespawn */
static int zv_can_despawn(Entity *e) { return !ZD(e)->converting; }

const EntityVT ZOMBIE_VT = { ZOMBIE_VT_BASE, .construct = zombie_construct };
const EntityVT HUSK_VT = { ZOMBIE_VT_BASE, .construct = zombie_construct, .can_spawn_here = husk_can_spawn };
const EntityVT ZOMBIE_VILLAGER_VT = { ZOMBIE_VT_BASE, .construct = zombie_construct, .process_interact = zombie_interact,
                                      .sound_pitch = zv_sound_pitch, .can_despawn = zv_can_despawn };
const EntityVT PIGMAN_VT = { ZOMBIE_VT_BASE, .construct = pigman_construct_full,
                             .can_spawn_here = pigman_can_spawn, .is_not_colliding = not_colliding_no_liquid,
                             .process_interact = zombie_interact_pigman, .set_revenge_target = pigman_set_revenge };

/* giant */
static void giant_construct(Entity *e) {
    living_set_base(e, ATTR_MAX_HEALTH, 100.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.5);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 50.0);
    e->health = 100.0f;
}
static float giant_eye(const Entity *e) { (void)e; return 10.440001f; }
static float giant_path_weight(Entity *e, int x, int y, int z) { return world_light_brightness(e->world, x, y, z) - 0.5f; }
static const char *giant_loot(Entity *e) { (void)e; return "minecraft:entities/giant"; }
/* audit: EntityGiantZombie extends EntityMob, not EntityZombie - no getCreatureAttribute override (UNDEFINED, so no
 * smite bonus / undead potion rules), no AI tasks */
const EntityVT GIANT_VT = { .construct = giant_construct, .eye_height = giant_eye, .block_path_weight = giant_path_weight,
                            .loot_table = giant_loot };

/* ================================================================== skeletons */
typedef struct { int bow, melee; } SkeletonData;   /* which combat task is in the list (task pointers move) */
#define SKD(e) DATA(e, SkeletonData)

static int is_stray(const Entity *e) { return entity_is_type(e, "stray"); }
static int is_wither_skel(const Entity *e) { return entity_is_type(e, "wither_skeleton"); }

/* AbstractSkeleton.aiAttackOnCollide: EntityAIAttackMelee(this, 1.2, false) whose startExecuting / resetTask also
 * set SWINGING_ARMS true / false */
static AITaskClass AI_SKELETON_MELEE;
static void skeleton_melee_start(Entity *e, AITask *t) { AI_ATTACK_MELEE.start(e, t); e->lv->swinging_arms = 1; }
static void skeleton_melee_reset(Entity *e, AITask *t) { AI_ATTACK_MELEE.reset(e, t); e->lv->swinging_arms = 0; }

/* AbstractSkeleton.setCombatTask */
static void skeleton_set_combat_task(Entity *e) {
    SkeletonData *d = SKD(e);
    if (!AI_SKELETON_MELEE.name) {
        AI_SKELETON_MELEE = AI_ATTACK_MELEE;
        AI_SKELETON_MELEE.name = "SkeletonAttackMelee";
        AI_SKELETON_MELEE.start = skeleton_melee_start;
        AI_SKELETON_MELEE.reset = skeleton_melee_reset;
    }
    ai_remove(e, &AI_SKELETON_MELEE, 0);   /* removeTask(aiAttackOnCollide), then removeTask(aiArrowAttack) */
    ai_remove(e, &AI_ATTACK_RANGED_BOW, 0);
    d->bow = d->melee = 0;
    const ItemStack *st = entity_equipment(e, EQ_MAINHAND);
    if (!stack_empty(st) && st->id == I_BOW) {
        /* EntityAIAttackRangedBow(this, 1.0, 20, 15.0f) + setAttackCooldown(hard ? 20 : 40) */
        AITask *t = ai_add(e, 4, &AI_ATTACK_RANGED_BOW);
        t->speed = 1.0;
        t->i1 = e->world->info.difficulty != 3 ? 40 : 20;
        t->f1 = 15.0f;
        t->timer = -1; t->timer3 = -1; t->state = 1;
        d->bow = 1;
    } else {
        AITask *t = ai_add(e, 4, &AI_SKELETON_MELEE);
        t->speed = 1.2;
        d->melee = 1;
    }
}

static void skeleton_construct(Entity *e) {
    if (is_wither_skel(e)) e->isImmuneToFire = 1;
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 2, &AI_RESTRICT_SUN);
    ai_add(e, 3, &AI_FLEE_SUN)->speed = 1.0;
    AITask *t = ai_add(e, 3, &AI_AVOID_ENTITY); t->type_name = "wolf"; t->f1 = 6.0f; t->speed = 1.0; t->speed2 = 1.2;
    wander_avoid(e, 5, 1.0);
    watch(e, 6, "player", 8.0f);
    ai_add(e, 6, &AI_LOOK_IDLE);
    hurt_by(e, 1, 0, NULL);
    nat(e, 2, "player", 1);
    nat(e, 3, "villager_golem", 1);
    skeleton_set_combat_task(e);
}

static void skeleton_living_update(Entity *e) {
    /* audit: every AbstractSkeleton runs the check (wither skeletons are only saved by isImmuneToFire, their helmets
     * still wear down); no isEntityAlive check */
    skeleton_burn_in_daylight(e);
    living_on_living_update(e);
}

static void skeleton_tick(Entity *e) {
    living_tick(e);
    if (e->riding && e->riding->lv && e->riding->lv->is_mob) {
        e->renderYawOffset = e->riding->renderYawOffset;
    }
}

static void skeleton_initial(Entity *e, float f) {
    living_on_initial_spawn(e, f);
    if (is_wither_skel(e)) {
        /* audit: EntityWitherSkeleton.setEquipmentBasedOnDifficulty (stone sword, no armor roll) and an empty
         * setEnchantmentBasedOnDifficulty */
        living_set_slot(e, EQ_MAINHAND, stack_make(I_STONE_SWORD, 1, 0));
    } else {
        living_set_equipment_based_on_difficulty(e, f);
        living_set_slot(e, EQ_MAINHAND, stack_make(I_BOW, 1, 0));
        living_set_enchantment_based_on_difficulty(e, f);
    }
    skeleton_set_combat_task(e);
    e->lv->can_pick_up_loot = jr_next_float(R(e)) < 0.55f * f;
    if (stack_empty(living_slot(e, EQ_HEAD)) && is_halloween() && jr_next_float(R(e)) < 0.25f) {
        living_set_slot(e, EQ_HEAD, stack_make(jr_next_float(R(e)) < 0.1f ? ID_LIT_PUMPKIN : ID_PUMPKIN, 1, 0));
        e->lv->armor_drop[3] = 0.0f;
    }
    if (is_wither_skel(e)) {
        living_set_base(e, ATTR_ATTACK_DAMAGE, 4.0);
        skeleton_set_combat_task(e);
    }
}

/* AbstractSkeleton.attackEntityWithRangedAttack. getArrow: tipped arrow + setEnchantmentEffectsFromEntity; strays add
 * Slowness 600; wither skeletons set the arrow on fire (100 s). The aim (1.6 velocity, inaccuracy 14 - 4 * difficulty,
 * + horizontal distance * 0.2 upwards) is in projectile_shoot_arrow. */
static void skeleton_ranged(Entity *e, Entity *target, float f) {
    /* EntitySkeleton.getArrow: a spectral arrow in the off hand fires an EntitySpectralArrow (audit: kind 2), a tipped
     * arrow gives the arrow its potion */
    const ItemStack *off = entity_is_type(e, "skeleton") ? entity_equipment(e, EQ_OFFHAND) : NULL;
    int spectral = off && !stack_empty(off) && off->id == I_SPECTRAL_ARROW;
    Entity *arrow = projectile_shoot_arrow(e, target, f, spectral ? 2 : is_stray(e) ? 1 : 0);
    if (arrow && is_wither_skel(e)) entity_set_fire(arrow, 100);
    if (arrow && off && !spectral && !stack_empty(off) && off->id == I_TIPPED_ARROW) arrow_set_from_item(arrow, off);
    entity_play_sound(e, "entity.skeleton.shoot", 1.0f, 1.0f / (jr_next_float(R(e)) * 0.4f + 0.8f));
}

static int skeleton_attack_as_mob(Entity *e, Entity *target) {
    int ok = living_attack_entity_as_mob(e, target);
    if (ok && is_wither_skel(e) && entity_is_living(target)) entity_add_potion(target, EFF_WITHER, 200, 0, 0, 1);
    return ok;
}

/* AbstractSkeleton.setItemStackToSlot: every MAINHAND store on the server re-runs setCombatTask (spawn equipment, item
 * pickup, /replaceitem, the skeleton trap riders); other slots do not (a helmet must not reset a running bow task).
 * audit: was hooked on item pickup only, so /replaceitem kept the old task */
static void skeleton_set_slot_hook(Entity *e, int slot, const ItemStack *st) {
    (void)st;
    if (slot == EQ_MAINHAND && e->world && !e->world->is_remote) skeleton_set_combat_task(e);
}

static void skeleton_read(Entity *e, const Nbt *t) { (void)t; skeleton_set_combat_task(e); }

static float skeleton_eye(const Entity *e) { return is_wither_skel(e) ? 2.1f : 1.74f; }
static double skeleton_y_offset(Entity *e) { (void)e; return -0.6; }
static const char *skeleton_ambient(Entity *e) { return is_stray(e) ? "entity.stray.ambient" : is_wither_skel(e) ? "entity.wither_skeleton.ambient" : "entity.skeleton.ambient"; }
static const char *skeleton_hurt(Entity *e, const DamageSource *s) { (void)s; return is_stray(e) ? "entity.stray.hurt" : is_wither_skel(e) ? "entity.wither_skeleton.hurt" : "entity.skeleton.hurt"; }
static const char *skeleton_death(Entity *e) { return is_stray(e) ? "entity.stray.death" : is_wither_skel(e) ? "entity.wither_skeleton.death" : "entity.skeleton.death"; }
static void skeleton_step(Entity *e, int x, int y, int z, BState s) {
    (void)x; (void)y; (void)z; (void)s;
    entity_play_sound(e, is_stray(e) ? "entity.stray.step" : is_wither_skel(e) ? "entity.wither_skeleton.step" : "entity.skeleton.step", 0.15f, 1.0f);
}
static const char *skeleton_loot(Entity *e) {
    return is_stray(e) ? "minecraft:entities/stray" : is_wither_skel(e) ? "minecraft:entities/wither_skeleton" : "minecraft:entities/skeleton";
}
static int skeleton_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "skeleton.type")) { *o = is_wither_skel(e) ? 1 : is_stray(e) ? 2 : 0; return 1; }
    return 0;
}
static int stray_can_spawn(Entity *e) {
    return living_can_spawn_here_default(e) && world_can_see_sky(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
}
/* EntitySkeleton / EntityWitherSkeleton.onDeath: skull 0 / 1 from a charged creeper. EntityStray has no override
 * (audit: strays used to drop a skeleton skull) */
static void skeleton_on_death(Entity *e, const DamageSource *s) {
    living_on_death(e, s);
    if (is_stray(e)) return;
    if (creeper_consume_skull(s->source)) entity_drop_item(e, stack_make(I_SKULL, 1, is_wither_skel(e) ? 1 : 0), 0.0f);
}

#define SKELETON_VT_BASE \
    .construct = skeleton_construct, .tick = skeleton_tick, .living_update = skeleton_living_update, \
    .on_initial_spawn = skeleton_initial, .ranged_attack = skeleton_ranged, .attack_entity_as_mob = skeleton_attack_as_mob, \
    .on_set_slot = skeleton_set_slot_hook, .read_nbt = skeleton_read, .eye_height = skeleton_eye, \
    .y_offset = skeleton_y_offset, .creature_attribute = undead_attr, .ambient_sound = skeleton_ambient, \
    .hurt_sound = skeleton_hurt, .death_sound = skeleton_death, .step_sound = skeleton_step, .loot_table = skeleton_loot, \
    .get_int = skeleton_get_int, .on_death = skeleton_on_death

const EntityVT SKELETON_VT = { SKELETON_VT_BASE };
const EntityVT STRAY_VT = { SKELETON_VT_BASE, .can_spawn_here = stray_can_spawn };
/* audit: no isPotionApplicable override in 1.12 - wither skeletons can be given Wither (only undead regen/poison
 * immunity applies) */
const EntityVT WITHER_SKELETON_VT = { SKELETON_VT_BASE };

/* ================================================================== creeper */
typedef struct { int state, powered, ignited, last_active, since_ignited, fuse, radius, dropped_skulls; } CreeperData;
#define CRD(e) DATA(e, CreeperData)

int creeper_state(const Entity *e) { return e && e->data && entity_is_type(e, "creeper") ? CRD(e)->state : -1; }
void creeper_set_state(Entity *e, int s) { if (e && e->data && entity_is_type(e, "creeper")) CRD(e)->state = s; }

/* getPowered() && ableToCauseSkullDrop() (droppedSkulls < 1 && doMobLoot), then incrementDroppedSkulls() */
static int creeper_consume_skull(Entity *src) {
    if (!src || !src->data || !entity_is_type(src, "creeper")) return 0;
    CreeperData *d = CRD(src);
    if (!d->powered || d->dropped_skulls >= 1 || !gamerule_bool(src->world, "doMobLoot", 1)) return 0;
    d->dropped_skulls++;
    return 1;
}

static void creeper_construct(Entity *e) {
    CreeperData *d = CRD(e);
    d->state = -1; d->fuse = 30; d->radius = 3;
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 2, &AI_CREEPER_SWELL);
    AITask *t = ai_add(e, 3, &AI_AVOID_ENTITY); t->type_name = "ocelot"; t->f1 = 6.0f; t->speed = 1.0; t->speed2 = 1.2;
    ai_add(e, 4, &AI_ATTACK_MELEE)->speed = 1.0;
    wander_avoid(e, 5, 0.8);
    watch(e, 6, "player", 8.0f);
    ai_add(e, 6, &AI_LOOK_IDLE);
    nat(e, 1, "player", 1);
    hurt_by(e, 2, 0, NULL);
}

static int creeper_max_fall(Entity *e) { return living_attack_target(e) ? 3 + (int)(e->health - 1.0f) : 3; }

static void creeper_fall(Entity *e, float dist, float mult) {
    living_fall_default(e, dist, mult);
    CreeperData *d = CRD(e);
    d->since_ignited = (int)((float)d->since_ignited + dist * 1.5f);
    if (d->since_ignited > d->fuse - 5) d->since_ignited = d->fuse - 5;
}

static void creeper_lingering_cloud(Entity *e) {
    Living *lv = e->lv;
    if (lv->effect_count <= 0) return;
    Entity *area_effect_cloud_create(World *w, double x, double y, double z);
    void area_effect_cloud_setup(Entity *cloud, float radius, float radius_on_use, int wait, int duration, int radius_per_tick_neg);
    void area_effect_cloud_add_effect(Entity *cloud, int potion, int duration, int amplifier, int ambient, int particles);
    Entity *c = area_effect_cloud_create(e->world, e->posX, e->posY, e->posZ);
    if (!c) return;
    area_effect_cloud_setup(c, 2.5f, -0.5f, 10, 0, 1);
    for (int i = 0; i < lv->effect_count; i++) {
        Effect *ef = &lv->effects[i];
        area_effect_cloud_add_effect(c, ef->potion, ef->duration, ef->amplifier, ef->ambient, ef->particles);
    }
    world_add_entity(e->world, c);
}

static void creeper_explode(Entity *e) {
    CreeperData *d = CRD(e);
    int griefing = gamerule_bool(e->world, "mobGriefing", 1);
    float f = d->powered ? 2.0f : 1.0f;
    e->lv->dead = 1;
    world_new_explosion(e->world, e, e->posX, e->posY, e->posZ, (float)d->radius * f, 0, griefing);
    entity_set_dead(e);
    creeper_lingering_cloud(e);
}

/* EntityCreeper.onUpdate before super.onUpdate, both sides: the swell (timeSinceIgnited, read by the renderer's flash
 * and scale) follows the creeper state; 1 when the fuse has run out (explode() is server-only) */
static int creeper_update_fuse(Entity *e) {
    CreeperData *d = CRD(e);
    if (!entity_is_alive(e)) return 0;
    d->last_active = d->since_ignited;
    if (d->ignited) d->state = 1;
    int n = d->state;
    if (n > 0 && d->since_ignited == 0) entity_play_sound(e, "entity.creeper.primed", 1.0f, 0.5f);
    d->since_ignited += n;
    if (d->since_ignited < 0) d->since_ignited = 0;
    if (d->since_ignited >= d->fuse) {
        d->since_ignited = d->fuse;
        return 1;
    }
    return 0;
}

static void creeper_tick(Entity *e) {
    if (creeper_update_fuse(e)) {
        creeper_explode(e);
        return;
    }
    living_tick(e);
}

/* the client half of EntityCreeper.onUpdate: the swell only */
static void creeper_client_tick(Entity *e) { (void)creeper_update_fuse(e); }

static void creeper_on_death(Entity *e, const DamageSource *s) {
    living_on_death(e, s);
    if (!gamerule_bool(e->world, "doMobLoot", 1)) return;
    Entity *src = s->source;
    if (src && entity_is_type(src, "skeleton")) {   /* audit: instanceof EntitySkeleton - strays are not subclasses */
        int id = I_RECORD_13 + jr_next_int_n(R(e), I_RECORD_WAIT - I_RECORD_13 + 1);
        entity_drop_item(e, stack_make(id, 1, 0), 0.0f);
    } else if (src != e && creeper_consume_skull(src)) {
        entity_drop_item(e, stack_make(I_SKULL, 1, 4), 0.0f);
    }
}

static int creeper_attack_as_mob(Entity *e, Entity *t) { (void)e; (void)t; return 1; }

static void creeper_lightning(Entity *e, Entity *bolt) {
    (void)bolt;
    /* audit: super.onStruckByLightning (Entity: 5 lightning damage, ++fire, setFire(8) if that made it 0) */
    entity_attack(e, DMG_LIGHTNING, 5.0f);
    e->fire++;
    if (e->fire == 0) entity_set_fire(e, 8);
    CRD(e)->powered = 1;
}

static int creeper_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (!stack_empty(st) && st->id == I_FLINT_AND_STEEL) {
        world_play_sound(e->world, player, e->posX, e->posY, e->posZ, "item.flintandsteel.use", living_sound_category(e), 1.0f,
                         jr_next_float(R(e)) * 0.4f + 0.8f);
        living_swing_arm(player, hand);
        CRD(e)->ignited = 1;
        stack_damage_item(st, 1, player);
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        return 1;
    }
    return 0;
}

static void creeper_read(Entity *e, const Nbt *t) {
    CreeperData *d = CRD(e);
    d->powered = nbt_int(t, "powered", 0) != 0;
    /* hasKey(name, 99) then getShort / getByte (float / double tags: value converted first, audit: was union garbage) */
    const Nbt *f = nbt_get(t, "Fuse");
    if (f && f->type >= TAG_BYTE && f->type <= TAG_DOUBLE) d->fuse = (int)(int16_t)nbt_int(t, "Fuse", 30);
    const Nbt *r = nbt_get(t, "ExplosionRadius");
    if (r && r->type >= TAG_BYTE && r->type <= TAG_DOUBLE) d->radius = (int)(int8_t)nbt_int(t, "ExplosionRadius", 3);
    if (nbt_int(t, "ignited", 0)) d->ignited = 1;
}
static void creeper_write(Entity *e, Nbt *t) {
    CreeperData *d = CRD(e);
    if (d->powered) nbt_set_int(t, TAG_BYTE, "powered", 1);
    nbt_set_int(t, TAG_SHORT, "Fuse", (int16_t)d->fuse);
    nbt_set_int(t, TAG_BYTE, "ExplosionRadius", (int8_t)d->radius);
    nbt_set_int(t, TAG_BYTE, "ignited", d->ignited);
}
static int creeper_get_int(const Entity *e, const char *k, int *o) {
    CreeperData *d = CRD(e);
    if (!strcmp(k, "creeper.state")) { *o = d->state; return 1; }
    if (!strcmp(k, "creeper.ignited_time")) { *o = d->since_ignited; return 1; }
    if (!strcmp(k, "creeper.last_ignited_time")) { *o = d->last_active; return 1; }
    if (!strcmp(k, "creeper.fuse")) { *o = d->fuse; return 1; }
    if (!strcmp(k, "creeper.powered")) { *o = d->powered; return 1; }
    if (!strcmp(k, "creeper.ignited")) { *o = d->ignited; return 1; }
    if (!strcmp(k, "creeper.skull_drop_ok")) { *o = d->dropped_skulls == 0; return 1; }
    return 0;
}
static const char *creeper_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.creeper.hurt"; }
static const char *creeper_death(Entity *e) { (void)e; return "entity.creeper.death"; }
static const char *creeper_loot(Entity *e) { (void)e; return "minecraft:entities/creeper"; }

static int creeper_set_int(Entity *e, const char *k, int v) {
    CreeperData *d = CRD(e);
    if (!strcmp(k, "creeper.state")) { d->state = v; return 1; }
    if (!strcmp(k, "creeper.powered")) { d->powered = v != 0; return 1; }
    if (!strcmp(k, "creeper.ignited")) { d->ignited = v != 0; return 1; }
    if (!strcmp(k, "creeper.ignited_time")) { d->since_ignited = v; return 1; }
    if (!strcmp(k, "creeper.last_ignited_time")) { d->last_active = v; return 1; }
    return 0;
}
const EntityVT CREEPER_VT = {
    .construct = creeper_construct, .tick = creeper_tick, .client_tick = creeper_client_tick, .max_fall_height = creeper_max_fall,
    .fall = creeper_fall,
    .on_death = creeper_on_death, .attack_entity_as_mob = creeper_attack_as_mob, .on_struck_by_lightning = creeper_lightning,
    .process_interact = creeper_interact, .read_nbt = creeper_read, .write_nbt = creeper_write, .get_int = creeper_get_int, .set_int = creeper_set_int,
    .hurt_sound = creeper_hurt, .death_sound = creeper_death, .loot_table = creeper_loot,
};

/* ================================================================== spiders */
typedef struct { int climbing; } SpiderData;
#define SPD(e) DATA(e, SpiderData)

static int is_cave_spider(const Entity *e) { return entity_is_type(e, "cave_spider"); }

static int spider_attack_cont(Entity *e, AITask *t) {
    float f = entity_brightness(e);
    if (f >= 0.5f && jr_next_int_n(R(e), 100) == 0) {
        entity_vt(e)->set_attack_target(e, NULL);
        return 0;
    }
    return AI_ATTACK_MELEE.should_continue(e, t);
}
static AITaskClass AI_SPIDER_ATTACK;
static int spider_target_exec(Entity *e, AITask *t) { (void)t; return !(entity_brightness(e) >= 0.5f); }

static void spider_construct(Entity *e) {
    if (!AI_SPIDER_ATTACK.name) { AI_SPIDER_ATTACK = AI_ATTACK_MELEE; AI_SPIDER_ATTACK.name = "SpiderAttack"; AI_SPIDER_ATTACK.should_continue = spider_attack_cont; }
    int cave = is_cave_spider(e);
    living_set_base(e, ATTR_MAX_HEALTH, cave ? 12.0 : 16.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.3f);
    e->health = cave ? 12.0f : 16.0f;
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 3, &AI_LEAP_AT_TARGET)->f1 = 0.4f;
    AITask *t = ai_add(e, 4, &AI_SPIDER_ATTACK); t->speed = 1.0; t->b1 = 1;
    t->f1 = 4.0f;
    wander_avoid(e, 5, 0.8);
    watch(e, 6, "player", 8.0f);
    ai_add(e, 6, &AI_LOOK_IDLE);
    hurt_by(e, 1, 0, NULL);
    t = nat(e, 2, "player", 1); t->exec_hook = spider_target_exec;
    t = nat(e, 3, "villager_golem", 1); t->exec_hook = spider_target_exec;
}

static void spider_tick(Entity *e) {
    living_tick(e);
    SPD(e)->climbing = e->collidedHorizontally;   /* setBesideClimbableBlock(collidedHorizontally), unconditional */
}

static int spider_attack_as_mob(Entity *e, Entity *target) {
    int ok = living_attack_entity_as_mob(e, target);
    if (ok && is_cave_spider(e) && entity_is_living(target)) {
        int diff = e->world->info.difficulty, i = 0;
        if (diff == 2) i = 7; else if (diff == 3) i = 15;
        if (i > 0) entity_add_potion(target, EFF_POISON, i * 20, 0, 0, 1);
    }
    return ok;
}

static void spider_initial(Entity *e, float f) {
    living_on_initial_spawn(e, f);
    World *w = e->world;
    if (jr_next_int_n(&w->rand, 100) == 0) {
        Entity *s = entity_create_by_name(w, "skeleton");
        if (s) {
            entity_set_location_and_angles(s, e->posX, e->posY, e->posZ, e->rotationYaw, 0.0f);
            entity_after_spawn_init(s);
            world_add_entity(w, s);
            entity_start_riding(s, e, 0);
        }
    }
    /* EntitySpider.GroupData: made (and the hard-difficulty effect rolled) only when the data is null / an empty pack
     * slot; the rest of a spawner pack gets the same effect */
    SpawnGroupData *g = entity_spawn_group();
    int eff = 0;
    if (!g || g->kind == SGD_NONE) {
        if (w->info.difficulty == 3 && jr_next_float(&w->rand) < 0.1f * f) {
            int i = jr_next_int_n(&w->rand, 5);
            eff = i <= 1 ? EFF_SPEED : i <= 2 ? EFF_STRENGTH : i <= 3 ? EFF_REGENERATION : i <= 4 ? EFF_INVISIBILITY : 0;
        }
        if (g) { g->kind = SGD_SPIDER; g->value = eff; }
    } else if (g->kind == SGD_SPIDER) {
        eff = g->value;
    }
    if (eff) entity_add_potion(e, eff, 0x7FFFFFFF, 0, 0, 1);
}

/* EntityCaveSpider.onInitialSpawn returns the data unchanged: no super (no EntityLiving follow-range / left-handed
 * rolls), no skeleton jockey, no hard-difficulty effect (audit: used the spider's) */
static void cave_spider_initial(Entity *e, float f) { (void)e; (void)f; }

static int spider_potion_ok(Entity *e, int p) { return p != EFF_POISON && living_is_potion_applicable_default(e, p); }
static double spider_mounted(Entity *e) { return (double)(e->height * 0.5f); }
static float spider_eye(const Entity *e) { return is_cave_spider(e) ? 0.45f : 0.65f; }
static const char *spider_ambient(Entity *e) { (void)e; return "entity.spider.ambient"; }
static const char *spider_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.spider.hurt"; }
static const char *spider_death(Entity *e) { (void)e; return "entity.spider.death"; }
static void spider_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; entity_play_sound(e, "entity.spider.step", 0.15f, 1.0f); }
static const char *spider_loot(Entity *e) { return is_cave_spider(e) ? "minecraft:entities/cave_spider" : "minecraft:entities/spider"; }
static int spider_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "spider.climbing")) { *o = SPD(e)->climbing; return 1; }
    return 0;
}

static int spider_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "spider.climbing")) { SPD(e)->climbing = v != 0; return 1; }
    return 0;
}
#define SPIDER_VT_BASE \
    .construct = spider_construct, .tick = spider_tick, .attack_entity_as_mob = spider_attack_as_mob, \
    .is_potion_applicable = spider_potion_ok, .mounted_y_offset = spider_mounted, .eye_height = spider_eye, \
    .creature_attribute = arthropod_attr, .ambient_sound = spider_ambient, .hurt_sound = spider_hurt, .death_sound = spider_death, \
    .step_sound = spider_step, .loot_table = spider_loot, .get_int = spider_get_int, .set_int = spider_set_int, .nav_kind = NAV_CLIMBER
const EntityVT SPIDER_VT = { SPIDER_VT_BASE, .on_initial_spawn = spider_initial };
const EntityVT CAVE_SPIDER_VT = { SPIDER_VT_BASE, .on_initial_spawn = cave_spider_initial };

/* ================================================================== enderman */
typedef struct { BState carried; int screaming, target_change_time, last_creepy_sound; } EndermanData;
#define END(e) DATA(e, EndermanData)

static int enderman_teleport_to(Entity *e, double x, double y, double z) {
    /* Forge's EntityEnderman.teleportTo: EnderTeleportEvent first, whose target is where it goes */
    float dmg = 0.0f;
    if (!mods_event_ender_teleport(e, &x, &y, &z, &dmg)) return 0;
    int ok = living_attempt_teleport(e, x, y, z);
    if (ok) {
        world_play_sound(e->world, NULL, e->prevPosX, e->prevPosY, e->prevPosZ, "entity.endermen.teleport", SC_HOSTILE, 1.0f, 1.0f);
        entity_play_sound(e, "entity.endermen.teleport", 1.0f, 1.0f);
    }
    return ok;
}
static int enderman_teleport_randomly(Entity *e) {
    double x = e->posX + (jr_next_double(R(e)) - 0.5) * 64.0;
    double y = e->posY + (double)(jr_next_int_n(R(e), 64) - 32);
    double z = e->posZ + (jr_next_double(R(e)) - 0.5) * 64.0;
    return enderman_teleport_to(e, x, y, z);
}
/* Vec3d.normalize: vectors shorter than 1.0E-4 become the zero vector */
static void vnorm(double *x, double *y, double *z) {
    double len = sqrt(*x * *x + *y * *y + *z * *z);
    if (len < 1.0E-4) { *x = *y = *z = 0.0; return; }
    *x /= len; *y /= len; *z /= len;
}
static int enderman_teleport_to_entity(Entity *e, Entity *t) {
    double dx = e->posX - t->posX, dy = e->bb.minY + (double)(e->height / 2.0f) - t->posY + (double)entity_get_eye_height(t), dz = e->posZ - t->posZ;
    vnorm(&dx, &dy, &dz);   /* audit: Vec3d.normalize threshold (was len > 0) */
    double x = e->posX + (jr_next_double(R(e)) - 0.5) * 8.0 - dx * 16.0;
    double y = e->posY + (double)(jr_next_int_n(R(e), 16) - 8) - dy * 16.0;
    double z = e->posZ + (jr_next_double(R(e)) - 0.5) * 8.0 - dz * 16.0;
    return enderman_teleport_to(e, x, y, z);
}

static int enderman_should_attack_player(Entity *e, Entity *player) {
    const ItemStack *head = entity_equipment(player, EQ_HEAD);
    if (!stack_empty(head) && head->id == ID_PUMPKIN) return 0;
    Vec3d look = entity_look(player, 1.0f);
    vnorm(&look.x, &look.y, &look.z);
    double vx = e->posX - player->posX, vy = e->bb.minY + (double)entity_get_eye_height(e) - (player->posY + (double)entity_get_eye_height(player)),
           vz = e->posZ - player->posZ;
    double d = sqrt(vx * vx + vy * vy + vz * vz);
    vnorm(&vx, &vy, &vz);   /* audit: a zero-length vector normalizes to 0 and 1 - 0.025/d is then -inf (was: return 0) */
    double dot = look.x * vx + look.y * vy + look.z * vz;
    return dot > 1.0 - 0.025 / d && entity_can_see(player, e);
}

static void enderman_set_target(Entity *e, Entity *t) {
    living_set_attack_target(e, t);
    int64_t m, l;
    uuid_const("020E0DFB-87AE-4653-9556-831010E291A0", &m, &l);
    living_remove_modifier(e, ATTR_MOVEMENT_SPEED, m, l);
    EndermanData *d = END(e);
    if (!t) {
        d->target_change_time = 0;
        d->screaming = 0;
    } else {
        d->target_change_time = e->ticksExisted;
        /* the stare sound is not the server's: notifyDataManagerChange(SCREAMING) plays it on each client that sees
         * the flag go up (World.playSound(x, y, z, ...) is client-only), which is the enderman.screaming set_int
         * below, run by entity_net.c for the metadata entry */
        d->screaming = 1;
        living_add_modifier(e, ATTR_MOVEMENT_SPEED, m, l, "Attacking speed boost", (double)0.15f, 0, 0);
    }
}

/* EntityEnderman.AIFindPlayer (state: target2 = player being stared at, timer = aggroTime, timer2 = teleportTime) */
/* audit: World.getNearestAttackablePlayer(posX, posY, posZ, d, d, null, shouldAttackPlayer): horizontal distance
 * (player.posY), |dy| < d*d, sneaking x0.8f, invisibility x0.7f*armor visibility (was: 3D box search) */
static int efp_exec(Entity *e, AITask *t) {
    double d = follow_range(e);
    World *w = e->world;
    Entity *best = NULL; double bd = -1.0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER || !p->player || p->player->disable_damage || !entity_is_alive(p) || p->player->game_type == 3) continue;
        if (!enderman_should_attack_player(e, p)) continue;
        double d7 = entity_dist_sq_xyz(p, e->posX, p->posY, e->posZ);
        double d8 = d;
        if (entity_is_sneaking(p)) d8 *= (double)0.8f;
        if (p->invisible) {
            int n = 0;
            for (int s = EQ_FEET; s <= EQ_HEAD; s++) if (!stack_empty(entity_equipment(p, s))) n++;
            float f = (float)n / 4.0f;
            if (f < 0.1f) f = 0.1f;
            d8 *= (double)(0.7f * f);
        }
        if (!(d < 0.0) && !(fabs(p->posY - e->posY) < d * d)) continue;
        if (!(d < 0.0) && !(d7 < d8 * d8)) continue;
        if (bd != -1.0 && !(d7 < bd)) continue;
        bd = d7;
        best = p;
    }
    t->target2 = best;
    return best != NULL;
}
static void efp_start(Entity *e, AITask *t) { (void)e; t->timer = 5; t->timer2 = 0; }
static void efp_reset(Entity *e, AITask *t) { t->target2 = NULL; t->target = NULL; enderman_set_target(e, NULL); }
static int efp_cont(Entity *e, AITask *t) {
    if (t->target2) {
        if (!enderman_should_attack_player(e, t->target2)) return 0;
        living_face_entity(e, t->target2, 10.0f, 10.0f);
        return 1;
    }
    /* audit: an aggro'd player keeps the task running while alive, with no range/creative check (Java returns true
     * before super.shouldContinueExecuting); the world check stands in for the player entity being replaced */
    Entity *tg = t->target;
    return tg && entity_is_alive(tg) && tg->world == e->world;
}
static void efp_update(Entity *e, AITask *t) {
    if (t->target2) {
        if (--t->timer <= 0) {
            t->target = t->target2;
            t->target2 = NULL;
            enderman_set_target(e, t->target);
        }
        return;
    }
    Entity *tg = t->target;
    if (!tg) return;
    if (tg->kind == ENT_PLAYER && enderman_should_attack_player(e, tg)) {
        if (entity_dist_sq(tg, e) < 16.0) enderman_teleport_randomly(e);
        t->timer2 = 0;
    } else if (entity_dist_sq(tg, e) > 256.0 && t->timer2++ >= 30 && enderman_teleport_to_entity(e, tg)) {
        t->timer2 = 0;
    }
}
static const AITaskClass AI_ENDERMAN_FIND_PLAYER = {"EndermanFindPlayer", 1, efp_exec, efp_cont, NULL, efp_start, efp_reset, efp_update};

static int enderman_carriable(int id) {
    switch (id) {
    case ID_GRASS: case ID_DIRT: case ID_SAND: case ID_GRAVEL: case ID_YELLOW_FLOWER: case ID_RED_FLOWER: case ID_BROWN_MUSHROOM:
    case ID_RED_MUSHROOM: case ID_TNT: case ID_CACTUS: case ID_CLAY: case ID_PUMPKIN: case ID_MELON_BLOCK: case ID_MYCELIUM:
    case ID_NETHERRACK: return 1;
    default: return 0;
    }
}
static int etake_exec(Entity *e, AITask *t) { (void)t; return END(e)->carried == 0 && gamerule_bool(e->world, "mobGriefing", 1) && jr_next_int_n(R(e), 20) == 0; }
static void etake_update(Entity *e, AITask *t) {
    (void)t;
    World *w = e->world;
    int x = floor_i(e->posX - 2.0 + jr_next_double(R(e)) * 4.0);
    int y = floor_i(e->posY + jr_next_double(R(e)) * 3.0);
    int z = floor_i(e->posZ - 2.0 + jr_next_double(R(e)) * 4.0);
    BState s = world_get_state(w, x, y, z);
    if (!enderman_carriable(BS_ID(s))) return;
    Vec3d from = v3d((double)floor_i(e->posX) + 0.5, (double)y + 0.5, (double)floor_i(e->posZ) + 0.5);
    Vec3d to = v3d((double)x + 0.5, (double)y + 0.5, (double)z + 0.5);
    RayHit h = world_ray_trace(w, from, to, 0, 1, 0);
    if (h.type != HIT_BLOCK || h.x != x || h.y != y || h.z != z) return;
    END(e)->carried = s;
    world_set_air(w, x, y, z);
}
static const AITaskClass AI_ENDERMAN_TAKE = {"EndermanTake", 0, etake_exec, NULL, NULL, NULL, NULL, etake_update};
static int eplace_exec(Entity *e, AITask *t) { (void)t; return END(e)->carried != 0 && gamerule_bool(e->world, "mobGriefing", 1) && jr_next_int_n(R(e), 2000) == 0; }
static void eplace_update(Entity *e, AITask *t) {
    (void)t;
    World *w = e->world;
    int x = floor_i(e->posX - 1.0 + jr_next_double(R(e)) * 2.0);
    int y = floor_i(e->posY + jr_next_double(R(e)) * 2.0);
    int z = floor_i(e->posZ - 1.0 + jr_next_double(R(e)) * 2.0);
    BState at = world_get_state(w, x, y, z), below = world_get_state(w, x, y - 1, z);
    BState c = END(e)->carried;
    const Block *cb = bs_block(c);
    if (blk_material(at) == &MAT_AIR && blk_material(below) != &MAT_AIR && blk_full_cube(below) &&
        (!cb->cls->can_place_at || cb->cls->can_place_at(cb, w, x, y, z))) {
        world_set_state(w, x, y, z, c, 3);
        END(e)->carried = 0;
    }
}
static const AITaskClass AI_ENDERMAN_PLACE = {"EndermanPlace", 0, eplace_exec, NULL, NULL, NULL, NULL, eplace_update};

static int endermite_player_spawned(Entity *self, Entity *o) { (void)self; return entity_get_int(o, "endermite.player_spawned", 0); }

static void enderman_construct(Entity *e) {
    e->stepHeight = 1.0f;
    set_path_priority(e, PNT_WATER, -1.0f);
    living_set_base(e, ATTR_MAX_HEALTH, 40.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.3f);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 7.0);
    living_set_base(e, ATTR_FOLLOW_RANGE, 64.0);
    e->health = 40.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 2, &AI_ATTACK_MELEE)->speed = 1.0;
    AITask *t = wander_avoid(e, 7, 1.0); t->f1 = -1.0f;   /* audit: probability 0.0f (entity_ai.c: f1 < 0 = explicit 0) */
    watch(e, 8, "player", 8.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
    ai_add(e, 10, &AI_ENDERMAN_PLACE);
    ai_add(e, 11, &AI_ENDERMAN_TAKE);
    /* audit: AIFindPlayer is target priority 1 and HurtByTarget 2 (were swapped); the endermite target task is
     * NearestAttackableTarget(this, EntityEndermite, 10, checkSight=true, false, isSpawnedByPlayer) (checkSight was false) */
    ai_add_target(e, 1, &AI_ENDERMAN_FIND_PLAYER);
    hurt_by(e, 2, 0, NULL);
    t = nat(e, 3, "endermite", 1); t->i1 = 10; t->pred = endermite_player_spawned;
}

/* EntityEnderman.onLivingUpdate's world.isRemote part: two portal particles a tick from the copy's own Random, which
 * the server's copy never draws */
static void enderman_client_tick(Entity *e) {
    for (int i = 0; i < 2; i++) {
        double rv0 = jr_next_double(R(e));
        double rv1 = jr_next_double(R(e));
        double rv2 = jr_next_double(R(e));
        double rv3 = jr_next_double(R(e));
        double rv4 = jr_next_double(R(e));
        double rv5 = jr_next_double(R(e));
        world_spawn_particle(e->world, PT_PORTAL, e->posX + (rv0 - 0.5) * (double)e->width,
                             e->posY + rv1 * (double)e->height - 0.25,
                             e->posZ + (rv2 - 0.5) * (double)e->width,
                             (rv3 - 0.5) * 2.0, -rv4, (rv5 - 0.5) * 2.0, 0);
    }
}

static void enderman_living_update(Entity *e) {
    e->isJumping = 0;
    living_on_living_update(e);
}

static void enderman_update_ai(Entity *e) {
    if (entity_is_wet(e)) entity_attack(e, DMG_DROWN, 1.0f);
    World *w = e->world;
    if (world_is_daytime(w) && e->ticksExisted >= END(e)->target_change_time + 600) {
        float f = entity_brightness(e);
        if (f > 0.5f && world_can_see_sky(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ)) &&
            jr_next_float(R(e)) * 30.0f < (f - 0.4f) * 2.0f) {
            enderman_set_target(e, NULL);
            enderman_teleport_randomly(e);
        }
    }
}

/* Entity.isEntityInvulnerable */
static int invulnerable_to(const Entity *e, const DamageSource *s) {
    return entity_invulnerable_to(e, s);
}
/* instanceof EntityDamageSourceIndirect: arrow, thrown, fireball/onFire, indirectMagic, causeIndirectDamage (spit) */
static int ds_is_indirect(const DamageSource *s) {
    switch (s->type) {
    case DMG_ARROW: case DMG_THROWN: case DMG_FIREBALL: case DMG_INDIRECT_MAGIC: case DMG_SPIT: return 1;
    default: return s->immediate && s->source && s->immediate != s->source;
    }
}

static int enderman_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (invulnerable_to(e, s)) return 0;
    /* audit: every EntityDamageSourceIndirect (also splash harming, evoker fangs, spit), not only projectiles */
    if (ds_is_indirect(s)) {
        for (int i = 0; i < 64; i++) if (enderman_teleport_randomly(e)) return 1;
        return 0;
    }
    int ok = living_attack_from(e, s, amount);
    if ((s->flags & DS_UNBLOCKABLE) && jr_next_int_n(R(e), 10) != 0) enderman_teleport_randomly(e);
    return ok;
}

static void enderman_drop_equipment(Entity *e, int recently_hit, int looting) {
    living_drop_equipment(e, recently_hit, looting);
    BState c = END(e)->carried;
    if (c) {
        /* audit: Item.getItemFromBlock + (getHasSubtypes ? getMetaFromState : 0) (was damageDropped, e.g. podzol -> dirt) */
        int id;
        int meta = block_state_to_legacy(c, &id);
        const Item *it = item_from_block(bs_block(c));
        if (!it) return;
        int dmg = it->cls->has_subtypes(it) ? meta : 0;
        entity_drop_item(e, stack_make(it->id, 1, dmg), 0.0f);
    }
}

static void enderman_read(Entity *e, const Nbt *t) {
    const Nbt *c = nbt_get(t, "carried");
    if (!c) { END(e)->carried = 0; return; }
    int id = 0;
    if (c->type == TAG_STRING) {
        const Block *b = block_by_name(c->str);
        id = b ? b->id : 0;
    } else {
        id = (int)(int16_t)c->v.i;
    }
    int meta = (int)(nbt_int(t, "carriedData", 0) & 0xFFFF);
    BState s = id > 0 ? block_state_from_meta(id, meta) : 0;   /* getStateFromMeta(carriedData & 0xFFFF) */
    END(e)->carried = BS_ID(s) == 0 ? 0 : s;
}
static void enderman_write(Entity *e, Nbt *t) {
    BState c = END(e)->carried;
    if (c) {
        int id;
        int meta = block_state_to_legacy(c, &id);
        nbt_set_int(t, TAG_SHORT, "carried", (int16_t)id);
        nbt_set_int(t, TAG_SHORT, "carriedData", (int16_t)meta);
    } else {
        nbt_remove(t, "carried");
        nbt_remove(t, "carriedData");
    }
}
static int enderman_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "enderman.carried_state")) {
        BState c = END(e)->carried;
        if (!c) { *o = 0; return 1; }
        int id; int meta = block_state_to_legacy(c, &id);
        *o = (id << 4) | meta;
        return 1;
    }
    if (!strcmp(k, "enderman.screaming")) { *o = END(e)->screaming; return 1; }
    return 0;
}
static const char *enderman_ambient(Entity *e) { return END(e)->screaming ? "entity.endermen.scream" : "entity.endermen.ambient"; }
static const char *enderman_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.endermen.hurt"; }
static const char *enderman_death(Entity *e) { (void)e; return "entity.endermen.death"; }
static const char *enderman_loot(Entity *e) { (void)e; return "minecraft:entities/enderman"; }
static float enderman_eye(const Entity *e) { (void)e; return 2.55f; }

static int enderman_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "enderman.carried_state")) {
        BState s = v > 0 ? block_state_from_legacy((v >> 4) & 4095, v & 15) : 0;
        END(e)->carried = BS_ID(s) == 0 ? 0 : s;
        return 1;
    }
    if (!strcmp(k, "enderman.screaming")) {
        EndermanData *d = END(e);
        d->screaming = v != 0;
        /* EntityEnderman.notifyDataManagerChange(SCREAMING) on a client: playEndermanSound (400-tick cooldown) */
        if (d->screaming && e->world && e->world->is_remote && e->ticksExisted >= d->last_creepy_sound + 400) {
            d->last_creepy_sound = e->ticksExisted;
            if (!e->silent)
                world_play_sound(e->world, NULL, e->posX, e->posY + (double)entity_get_eye_height(e), e->posZ, "entity.endermen.stare",
                                 SC_HOSTILE, 2.5f, 1.0f);
        }
        return 1;
    }
    return 0;
}
const EntityVT ENDERMAN_VT = {
    .construct = enderman_construct, .living_update = enderman_living_update, .update_ai_tasks = enderman_update_ai,
    .client_tick = enderman_client_tick, .attack_from = enderman_attack_from, .drop_equipment = enderman_drop_equipment, .read_nbt = enderman_read,
    .write_nbt = enderman_write, .get_int = enderman_get_int, .set_int = enderman_set_int, .ambient_sound = enderman_ambient, .hurt_sound = enderman_hurt,
    .death_sound = enderman_death, .loot_table = enderman_loot, .eye_height = enderman_eye, .set_attack_target = enderman_set_target,
};

/* ================================================================== silverfish / endermite */
typedef struct { int lookup_timer; int lifetime, player_spawned; } SilverfishData;
#define SFD(e) DATA(e, SilverfishData)

static int monster_egg_meta_for(BState s) {
    int id = BS_ID(s), meta;
    int dummy; meta = block_state_to_legacy(s, &dummy);
    if (id == ID_STONE && meta == 0) return 0;
    if (id == ID_COBBLESTONE) return 1;
    if (id == ID_STONEBRICK) return 2 + (meta & 3);
    return -1;
}

static int sf_summon_exec(Entity *e, AITask *t) { (void)t; return SFD(e)->lookup_timer > 0; }
static void sf_summon_update(Entity *e, AITask *t) {
    (void)t;
    SilverfishData *d = SFD(e);
    if (--d->lookup_timer > 0) return;
    World *w = e->world;
    JRandom *r = R(e);
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    for (int i = 0; i <= 5 && i >= -5; i = i <= 0 ? 1 - i : 0 - i)
        for (int j = 0; j <= 10 && j >= -10; j = j <= 0 ? 1 - j : 0 - j)
            for (int k = 0; k <= 10 && k >= -10; k = k <= 0 ? 1 - k : 0 - k) {
                int x = bx + j, y = by + i, z = bz + k;
                BState s = world_get_state(w, x, y, z);
                if (BS_ID(s) != 97) continue;
                if (gamerule_bool(w, "mobGriefing", 1)) world_destroy_block(w, x, y, z, 1);
                else {
                    int dummy; int meta = block_state_to_legacy(s, &dummy);
                    BState model = meta == 0 ? block_state_from_legacy(ID_STONE, 0) : meta == 1 ? block_state_from_legacy(ID_COBBLESTONE, 0)
                                                                                              : block_state_from_legacy(ID_STONEBRICK, meta >= 2 ? meta - 2 : 0);
                    world_set_state(w, x, y, z, model, 3);
                }
                if (jr_next_int_n(r, 2)) return;
            }
}
static const AITaskClass AI_SILVERFISH_SUMMON = {"SilverfishSummon", 0, sf_summon_exec, NULL, NULL, NULL, NULL, sf_summon_update};

/* EntitySilverfish.AIHideInStone extends EntityAIWander(this, 1.0, 10): when it does not merge it wanders.
 * audit: the wander fallback was missing. State: b2 = doMerge, timer = facing, (i1, speed) = wander parameters,
 * t->state / x,y,z are the EntityAIWander fields. */
static int sf_hide_exec(Entity *e, AITask *t) {
    if (living_attack_target(e) || !nav_no_path(e)) return 0;
    if (gamerule_bool(e->world, "mobGriefing", 1) && jr_next_int_n(R(e), 10) == 0) {
        t->timer = jr_next_int_n(R(e), 6);   /* EnumFacing.random: D U N S W E */
        int x = floor_i(e->posX), y = floor_i(e->posY + 0.5), z = floor_i(e->posZ);
        static const int off[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        x += off[t->timer][0]; y += off[t->timer][1]; z += off[t->timer][2];
        if (monster_egg_meta_for(world_get_state(e->world, x, y, z)) >= 0) {
            t->bx = x; t->by = y; t->bz = z; t->b2 = 1;
            return 1;
        }
    }
    t->b2 = 0;
    return AI_WANDER.should_execute(e, t);
}
static int sf_hide_cont(Entity *e, AITask *t) { return t->b2 ? 0 : AI_WANDER.should_continue(e, t); }
static void sf_hide_start(Entity *e, AITask *t) {
    if (!t->b2) { AI_WANDER.start(e, t); return; }
    World *w = e->world;
    BState s = world_get_state(w, t->bx, t->by, t->bz);
    int meta = monster_egg_meta_for(s);
    if (meta < 0) return;
    world_set_state(w, t->bx, t->by, t->bz, block_state_from_legacy(97, meta), 3);
    living_spawn_explosion_particles(e);
    entity_set_dead(e);
}
static const AITaskClass AI_SILVERFISH_HIDE = {"SilverfishHide", 1, sf_hide_exec, sf_hide_cont, NULL, sf_hide_start, NULL, NULL};

static void silverfish_construct(Entity *e) {
    int mite = entity_is_type(e, "endermite");
    living_set_base(e, ATTR_MAX_HEALTH, 8.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    living_set_base(e, ATTR_ATTACK_DAMAGE, mite ? 2.0 : 1.0);
    e->health = 8.0f;
    if (mite) {
        e->lv->experience_value = 3;
        ai_add(e, 1, &AI_SWIMMING);
        ai_add(e, 2, &AI_ATTACK_MELEE)->speed = 1.0;
        wander_avoid(e, 3, 1.0);
        watch(e, 7, "player", 8.0f);
        ai_add(e, 8, &AI_LOOK_IDLE);
        hurt_by(e, 1, 1, NULL);
        nat(e, 2, "player", 1);
    } else {
        ai_add(e, 1, &AI_SWIMMING);
        ai_add(e, 3, &AI_SILVERFISH_SUMMON);
        ai_add(e, 4, &AI_ATTACK_MELEE)->speed = 1.0;
        AITask *h = ai_add(e, 5, &AI_SILVERFISH_HIDE); h->speed = 1.0; h->i1 = 10;
        hurt_by(e, 1, 1, NULL);
        nat(e, 2, "player", 1);
    }
}

/* instanceof EntityDamageSource (mob, player, thorns, explosion.player and every indirect source, even without shooter) */
static int ds_is_entity_source(const DamageSource *s) {
    switch (s->type) {
    case DMG_MOB: case DMG_PLAYER: case DMG_THORNS: case DMG_EXPLOSION_PLAYER: return 1;
    default: return ds_is_indirect(s) || s->source != NULL;
    }
}
static int silverfish_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (invulnerable_to(e, s)) return 0;
    /* AISummonSilverfish.notifyHurt (audit: also arrows etc. without a shooter) */
    if ((ds_is_entity_source(s) || s->type == DMG_MAGIC) && SFD(e)->lookup_timer == 0) SFD(e)->lookup_timer = 20;
    return living_attack_from(e, s, amount);
}

/* audit: EntitySilverfish.getBlockPathWeight: 10 above stone, else EntityMob 0.5 - brightness (was missing) */
static float silverfish_path_weight(Entity *e, int x, int y, int z) {
    if (BS_ID(world_get_state(e->world, x, y - 1, z)) == ID_STONE) return 10.0f;
    return living_block_path_weight_default(e, x, y, z);
}

/* EntityMob.getCanSpawnHere for isValidLightLevel() == true (silverfish, endermite, blaze):
 * difficulty, EntityLiving (block below canEntitySpawn: magma only for fire-immune), EntityCreature (path weight >= 0) */
static int monster_can_spawn_any_light(Entity *e) {
    World *w = e->world;
    if (w->info.difficulty == 0) return 0;
    if (BS_ID(world_get_state(w, floor_i(e->posX), floor_i(e->posY) - 1, floor_i(e->posZ))) == 213 && !e->isImmuneToFire) return 0;
    return entity_vt(e)->block_path_weight(e, floor_i(e->posX), floor_i(e->bb.minY), floor_i(e->posZ)) >= 0.0f;
}

static void silverfish_tick(Entity *e) {
    e->renderYawOffset = e->rotationYaw;
    living_tick(e);
}

/* EntityEndermite.onLivingUpdate's world.isRemote branch: two portal particles from the copy's own Random */
static void endermite_client_tick(Entity *e) {
    for (int i = 0; i < 2; i++) {
        double rv0 = jr_next_double(R(e));
        double rv1 = jr_next_double(R(e));
        double rv2 = jr_next_double(R(e));
        double rv3 = jr_next_double(R(e));
        double rv4 = jr_next_double(R(e));
        double rv5 = jr_next_double(R(e));
        world_spawn_particle(e->world, PT_PORTAL, e->posX + (rv0 - 0.5) * (double)e->width,
                             e->posY + rv1 * (double)e->height,
                             e->posZ + (rv2 - 0.5) * (double)e->width,
                             (rv3 - 0.5) * 2.0, -rv4, (rv5 - 0.5) * 2.0, 0);
    }
}

static void endermite_living_update(Entity *e) {
    living_on_living_update(e);
    if (e->isDead) return;
    /* the server's branch: the lifetime (the particles are the client's, endermite_client_tick) */
    if (!e->lv->persistence_required) SFD(e)->lifetime++;
    if (SFD(e)->lifetime >= 2400) entity_set_dead(e);
}

/* audit: isValidLightLevel() is true for both (the default light roll was used); the silverfish ignores creative
 * players (getNearestPlayerNotCreative), the endermite only spectators (getClosestPlayerToEntity) */
static int silverfish_can_spawn(Entity *e) {
    if (!monster_can_spawn_any_light(e)) return 0;
    if (entity_is_type(e, "endermite")) return world_closest_player(e->world, e->posX, e->posY, e->posZ, 5.0, 1) == NULL;
    World *w = e->world;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER || !p->player || p->player->game_type == 3 || p->player->is_creative) continue;   /* CAN_AI_TARGET */
        if (entity_dist_sq_xyz(p, e->posX, e->posY, e->posZ) < 25.0) return 0;
    }
    return 1;
}
static void endermite_read(Entity *e, const Nbt *t) { SFD(e)->lifetime = (int)nbt_int(t, "Lifetime", 0); SFD(e)->player_spawned = nbt_int(t, "PlayerSpawned", 0) != 0; }
static void endermite_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "Lifetime", SFD(e)->lifetime); nbt_set_int(t, TAG_BYTE, "PlayerSpawned", SFD(e)->player_spawned); }
static int endermite_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "endermite.player_spawned")) { *o = SFD(e)->player_spawned; return 1; }
    return 0;
}
void endermite_set_player_spawned(Entity *e, int v) { if (entity_is_type(e, "endermite")) SFD(e)->player_spawned = v; }
static double small_y_offset(Entity *e) { (void)e; return 0.1; }
static float small_eye(const Entity *e) { (void)e; return 0.1f; }
static const char *silverfish_ambient(Entity *e) { return entity_is_type(e, "endermite") ? "entity.endermite.ambient" : "entity.silverfish.ambient"; }
static const char *silverfish_hurt(Entity *e, const DamageSource *s) { (void)s; return entity_is_type(e, "endermite") ? "entity.endermite.hurt" : "entity.silverfish.hurt"; }
static const char *silverfish_death(Entity *e) { return entity_is_type(e, "endermite") ? "entity.endermite.death" : "entity.silverfish.death"; }
static void silverfish_step(Entity *e, int x, int y, int z, BState s) {
    (void)x; (void)y; (void)z; (void)s;
    entity_play_sound(e, entity_is_type(e, "endermite") ? "entity.endermite.step" : "entity.silverfish.step", 0.15f, 1.0f);
}
static const char *silverfish_loot(Entity *e) { return entity_is_type(e, "endermite") ? "minecraft:entities/endermite" : "minecraft:entities/silverfish"; }

const EntityVT SILVERFISH_VT = {
    .construct = silverfish_construct, .tick = silverfish_tick, .attack_from = silverfish_attack_from, .can_spawn_here = silverfish_can_spawn,
    .block_path_weight = silverfish_path_weight, .y_offset = small_y_offset, .eye_height = small_eye, .creature_attribute = arthropod_attr, .ambient_sound = silverfish_ambient,
    .hurt_sound = silverfish_hurt, .death_sound = silverfish_death, .step_sound = silverfish_step, .loot_table = silverfish_loot,
};
const EntityVT ENDERMITE_VT = {
    .construct = silverfish_construct, .tick = silverfish_tick, .living_update = endermite_living_update, .can_spawn_here = silverfish_can_spawn,
    .client_tick = endermite_client_tick, .read_nbt = endermite_read, .write_nbt = endermite_write, .get_int = endermite_get_int,
    .y_offset = small_y_offset, .eye_height = small_eye, .creature_attribute = arthropod_attr, .ambient_sound = silverfish_ambient,
    .hurt_sound = silverfish_hurt, .death_sound = silverfish_death, .step_sound = silverfish_step, .loot_table = silverfish_loot,
};

/* ================================================================== witch */
typedef struct { int drinking, attack_timer; } WitchData;
#define WD(e) DATA(e, WitchData)

static void witch_construct(Entity *e) {
    living_set_base(e, ATTR_MAX_HEALTH, 26.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    e->health = 26.0f;
    ai_add(e, 1, &AI_SWIMMING);
    AITask *t = ai_add(e, 2, &AI_ATTACK_RANGED); t->speed = 1.0; t->i1 = 60; t->i2 = 60; t->f1 = 10.0f;
    wander_avoid(e, 2, 1.0);
    watch(e, 3, "player", 8.0f);
    ai_add(e, 3, &AI_LOOK_IDLE);
    hurt_by(e, 1, 0, NULL);
    nat(e, 2, "player", 1);
}

static ItemStack potion_stack(int id, const char *type) {
    ItemStack s = stack_make(id, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(s.tag, "Potion", type);
    return s;
}

/* getLastDamageSource() != null && isFireDamage(): the source is forgotten 40 ticks after the hit; fire sources are
 * inFire, onFire, lava, hotFloor and fireballs (audit: was inFire/onFire without the 40-tick window) */
static int witch_last_damage_fire(Entity *e) {
    Living *lv = e->lv;
    if (lv->last_damage_stamp == 0 && lv->last_damage_type == 0) return 0;
    if (e->world->info.total_time - lv->last_damage_stamp > 40) return 0;
    switch (lv->last_damage_type) {
    case DMG_IN_FIRE: case DMG_ON_FIRE: case DMG_LAVA: case DMG_HOT_FLOOR: case DMG_FIREBALL: return 1;
    default: return 0;
    }
}

static void witch_living_update(Entity *e) {
    WitchData *d = WD(e);
    int64_t m, l;
    uuid_const("5CD17E52-A79A-43D3-A529-90FDE04B181E", &m, &l);
    if (d->drinking) {
        if (d->attack_timer-- <= 0) {
            d->drinking = 0;
            /* audit: the stack is taken out of the slot before it is emptied (the old code read the freed slot, so the
             * witch never got the effects); every effect goes through addPotionEffect(new PotionEffect(e)) - instant
             * health (duration 1) is then performed by the next updatePotionEffects (PotionHealth.isReady) */
            ItemStack st = stack_copy(living_slot(e, EQ_MAINHAND));
            living_set_slot(e, EQ_MAINHAND, (ItemStack){0});
            if (!stack_empty(&st) && st.id == 373) {
                PotionSpec specs[8];
                int n = potion_effects_from_stack(&st, specs, 8);
                for (int i = 0; i < n; i++)
                    entity_add_potion(e, specs[i].potion, specs[i].duration, specs[i].amplifier, specs[i].ambient, specs[i].particles);
            }
            stack_free(&st);
            living_remove_modifier(e, ATTR_MOVEMENT_SPEED, m, l);
        }
    } else {
        const char *type = NULL;
        if (jr_next_float(R(e)) < 0.15f && entity_is_inside_of_material(e, &MAT_WATER) && entity_potion_amplifier(e, EFF_WATER_BREATHING) < 0) type = "minecraft:water_breathing";
        else if (jr_next_float(R(e)) < 0.15f && (entity_is_burning(e) || witch_last_damage_fire(e)) && entity_potion_amplifier(e, EFF_FIRE_RESISTANCE) < 0) type = "minecraft:fire_resistance";
        else if (jr_next_float(R(e)) < 0.05f && e->health < entity_max_health(e)) type = "minecraft:healing";
        else if (jr_next_float(R(e)) < 0.5f && living_attack_target(e) && entity_potion_amplifier(e, EFF_SPEED) < 0 && entity_dist_sq(living_attack_target(e), e) > 121.0) type = "minecraft:swiftness";
        if (type) {
            living_set_slot(e, EQ_MAINHAND, potion_stack(373, type));
            d->attack_timer = 32;
            d->drinking = 1;
            world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.witch.drink", SC_HOSTILE, 1.0f, 0.8f + jr_next_float(R(e)) * 0.4f);
            living_remove_modifier(e, ATTR_MOVEMENT_SPEED, m, l);
            living_add_modifier(e, ATTR_MOVEMENT_SPEED, m, l, "Drinking speed penalty", -0.25, 0, 0);
        }
    }
    if (jr_next_float(R(e)) < 7.5E-4f) world_set_entity_state(e, 15);
    living_on_living_update(e);
}

static void witch_ranged(Entity *e, Entity *target, float f) {
    (void)f;
    if (WD(e)->drinking) return;
    double dx = target->posX + target->motionX - e->posX;
    double dy = target->posY + (double)entity_get_eye_height(target) - 1.100000023841858 - e->posY;
    double dz = target->posZ + target->motionZ - e->posZ;
    float h = (float)sqrt(dx * dx + dz * dz);
    const char *type = "minecraft:harming";
    if (h >= 8.0f && entity_potion_amplifier(target, EFF_SLOWNESS) < 0) type = "minecraft:slowness";
    else if (target->health >= 8.0f && entity_potion_amplifier(target, EFF_POISON) < 0) type = "minecraft:poison";
    else if (h <= 3.0f && entity_potion_amplifier(target, EFF_WEAKNESS) < 0 && jr_next_float(R(e)) < 0.25f) type = "minecraft:weakness";
    ItemStack st = potion_stack(I_SPLASH_POTION, type);
    Entity *p = throwable_create(e->world, "potion", e);
    if (!p) { stack_free(&st); return; }
    void thrown_set_item(Entity *p, ItemStack st);
    thrown_set_item(p, st);
    p->rotationPitch -= -20.0f;
    projectile_shoot(p, dx, dy + (double)(h * 0.2f), dz, 0.75f, 8.0f);
    world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.witch.throw", SC_HOSTILE, 1.0f, 0.8f + jr_next_float(R(e)) * 0.4f);
    world_add_entity(e->world, p);
}

/* EntityWitch.applyPotionDamageCalculations lives in entity_living.c damage_entity (audit: it was applied to the
 * raw amount in attackEntityFrom, which also lowered lastDamage for hurt resistance) */
static int witch_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "witch.drinking")) { *o = WD(e)->drinking; return 1; } return 0; }
static const char *witch_ambient(Entity *e) { (void)e; return "entity.witch.ambient"; }
static const char *witch_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.witch.hurt"; }
static const char *witch_death(Entity *e) { (void)e; return "entity.witch.death"; }
static const char *witch_loot(Entity *e) { (void)e; return "minecraft:entities/witch"; }
static float witch_eye(const Entity *e) { (void)e; return 1.62f; }

static int witch_set_int(Entity *e, const char *k, int v) { if (!strcmp(k, "witch.drinking")) { WD(e)->drinking = v != 0; return 1; } return 0; }
const EntityVT WITCH_VT = {
    .construct = witch_construct, .living_update = witch_living_update, .ranged_attack = witch_ranged,
    .get_int = witch_get_int, .set_int = witch_set_int, .ambient_sound = witch_ambient, .hurt_sound = witch_hurt, .death_sound = witch_death,
    .loot_table = witch_loot, .eye_height = witch_eye,
};

/* ================================================================== blaze */
typedef struct { float height_offset; int height_offset_time; int on_fire; } BlazeData;
#define BZD(e) DATA(e, BlazeData)

/* EntityBlaze.AIFireballAttack: timer = attackStep, timer2 = attackTime */
static int bfire_exec(Entity *e, AITask *t) { (void)t; Entity *tg = living_attack_target(e); return tg && entity_is_alive(tg); }
static void bfire_start(Entity *e, AITask *t) { (void)e; t->timer = 0; }
static void bfire_reset(Entity *e, AITask *t) { (void)t; BZD(e)->on_fire = 0; }
static void bfire_update(Entity *e, AITask *t) {
    t->timer2--;
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    double d = entity_dist_sq(e, tg);
    if (d < 4.0) {
        if (t->timer2 <= 0) { t->timer2 = 20; entity_vt(e)->attack_entity_as_mob(e, tg); }
        living_move_to(e, tg->posX, tg->posY, tg->posZ, 1.0);
    } else if (d < follow_range(e) * follow_range(e)) {
        double dx = tg->posX - e->posX;
        double dy = tg->bb.minY + (double)(tg->height / 2.0f) - (e->posY + (double)(e->height / 2.0f));
        double dz = tg->posZ - e->posZ;
        if (t->timer2 <= 0) {
            t->timer++;
            if (t->timer == 1) { t->timer2 = 60; BZD(e)->on_fire = 1; }
            else if (t->timer <= 4) t->timer2 = 6;
            else { t->timer2 = 100; t->timer = 0; BZD(e)->on_fire = 0; }
            if (t->timer > 1) {
                float f = (float)sqrt(sqrt(d)) * 0.5f;
                /* audit: BlockPos((int)posX, (int)posY, (int)posZ) truncates toward zero (was floor) */
                world_play_event(e->world, NULL, 1018, (int)e->posX, (int)e->posY, (int)e->posZ, 0);
                Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);
                double rv0 = jr_next_gaussian(R(e));
                double rv1 = jr_next_gaussian(R(e));
                Entity *fb = fireball_create(e->world, "small_fireball", e, dx + rv0 * (double)f, dy,
                                             dz + rv1 * (double)f);
                if (fb) {
                    /* audit: a plain posY assignment - the bounding box stays at the blaze's feet until the fireball's
                     * first onUpdate setPosition (was setPosition) */
                    fb->posY = e->posY + (double)(e->height / 2.0f) + 0.5;
                    world_add_entity(e->world, fb);
                }
            }
        }
        living_look_at_entity(e, tg, 10.0f, 10.0f);
    } else {
        nav_clear(e);
        living_move_to(e, tg->posX, tg->posY, tg->posZ, 1.0);
    }
}
static const AITaskClass AI_BLAZE_FIREBALL = {"BlazeFireballAttack", 3, bfire_exec, NULL, NULL, bfire_start, bfire_reset, bfire_update};

static void blaze_construct(Entity *e) {
    e->isImmuneToFire = 1;
    set_path_priority(e, PNT_WATER, -1.0f);
    set_path_priority(e, PNT_LAVA, 8.0f);
    set_path_priority(e, PNT_DANGER_FIRE, 0.0f);
    set_path_priority(e, PNT_DAMAGE_FIRE, 0.0f);
    e->lv->experience_value = 10;
    living_set_base(e, ATTR_ATTACK_DAMAGE, 6.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.23f);
    living_set_base(e, ATTR_FOLLOW_RANGE, 48.0);
    BZD(e)->height_offset = 0.5f;
    ai_add(e, 4, &AI_BLAZE_FIREBALL);
    ai_add(e, 5, &AI_MOVE_TOWARDS_RESTRICTION)->speed = 1.0;
    AITask *t = wander_avoid(e, 7, 1.0); t->f1 = -1.0f;   /* audit: probability 0.0f (entity_ai.c: f1 < 0 = explicit 0) */
    watch(e, 8, "player", 8.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
    hurt_by(e, 1, 1, NULL);
    nat(e, 2, "player", 1);
}

/* EntityBlaze.onLivingUpdate's world.isRemote part: the burning sound one tick in 24, played by the client itself
 * (WorldClient.playSound, no packet), and two large smoke particles, all from the copy's own Random - the server's
 * copy draws none of it */
static void blaze_client_tick(Entity *e) {
    if (jr_next_int_n(R(e), 24) == 0 && !e->silent) {
        float rv0 = jr_next_float(R(e));
        float rv1 = jr_next_float(R(e));
        world_play_sound(e->world, NULL, e->posX + 0.5, e->posY + 0.5, e->posZ + 0.5, "entity.blaze.burn", SC_HOSTILE,
                         1.0f + rv0, rv1 * 0.7f + 0.3f);
    }
    for (int i = 0; i < 2; i++) {
        double rv0 = jr_next_double(R(e));
        double rv1 = jr_next_double(R(e));
        double rv2 = jr_next_double(R(e));
        world_spawn_particle(e->world, PT_SMOKE_LARGE, e->posX + (rv0 - 0.5) * (double)e->width,
                             e->posY + rv1 * (double)e->height, e->posZ + (rv2 - 0.5) * (double)e->width, 0, 0, 0, 0);
    }
}

static void blaze_living_update(Entity *e) {
    if (!e->onGround && e->motionY < 0.0) e->motionY *= 0.6;
    living_on_living_update(e);
}

static void blaze_update_ai(Entity *e) {
    BlazeData *d = BZD(e);
    if (entity_is_wet(e)) entity_attack(e, DMG_DROWN, 1.0f);
    if (--d->height_offset_time <= 0) {
        d->height_offset_time = 100;
        d->height_offset = 0.5f + (float)jr_next_gaussian(R(e)) * 3.0f;
    }
    Entity *tg = living_attack_target(e);
    if (tg && tg->posY + (double)entity_get_eye_height(tg) > e->posY + (double)entity_get_eye_height(e) + (double)d->height_offset) {
        e->motionY += (0.30000001192092896 - e->motionY) * 0.30000001192092896;
        e->isAirBorne = 1;
    }
}
static int blaze_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "blaze.on_fire") || !strcmp(k, "on_fire")) { *o = BZD(e)->on_fire; return 1; }
    return 0;
}
/* audit: isValidLightLevel() is true, but EntityCreature still needs 0.5 - brightness >= 0 (spawners: Nether light <= 11);
 * the old check accepted any path weight and skipped the block-below test */
static int blaze_can_spawn(Entity *e) { return monster_can_spawn_any_light(e); }
static const char *blaze_ambient(Entity *e) { (void)e; return "entity.blaze.ambient"; }
static const char *blaze_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.blaze.hurt"; }
static const char *blaze_death(Entity *e) { (void)e; return "entity.blaze.death"; }
static const char *blaze_loot(Entity *e) { (void)e; return "minecraft:entities/blaze"; }
static float blaze_eye(const Entity *e) { (void)e; return 1.53f; }

static int blaze_set_int(Entity *e, const char *k, int v) { if (!strcmp(k, "blaze.on_fire")) { BZD(e)->on_fire = v != 0; return 1; } return 0; }
const EntityVT BLAZE_VT = {
    .construct = blaze_construct, .living_update = blaze_living_update, .update_ai_tasks = blaze_update_ai, .fall = no_fall,
    .client_tick = blaze_client_tick, .get_int = blaze_get_int, .set_int = blaze_set_int, .can_spawn_here = blaze_can_spawn, .ambient_sound = blaze_ambient, .hurt_sound = blaze_hurt,
    .death_sound = blaze_death, .loot_table = blaze_loot, .eye_height = blaze_eye,
};

/* ================================================================== ghast */
typedef struct { int attacking, explosion_power, course_cooldown; } GhastData;
#define GHD(e) DATA(e, GhastData)

static int ghast_is_not_colliding_path(Entity *e, double x, double y, double z, double p) {
    double dx = (x - e->posX) / p, dy = (y - e->posY) / p, dz = (z - e->posZ) / p;
    AABB bb = e->bb;
    for (int i = 1; (double)i < p; i++) {
        bb = aabb_offset(bb, dx, dy, dz);
        BoxList l = {0};
        world_get_collision_boxes(e->world, e, bb, &l);
        int n = l.count;
        free(l.boxes);
        if (n) return 0;
    }
    return 1;
}
static void ghast_move_helper(Entity *e) {
    MoveHelper *m = &e->lv->move;
    if (m->action != MOVE_TO) return;
    GhastData *g = GHD(e);
    double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
    double d = dx * dx + dy * dy + dz * dz;
    if (g->course_cooldown-- <= 0) {
        g->course_cooldown += jr_next_int_n(R(e), 5) + 2;
        d = (double)(float)sqrt(d);   /* audit: MathHelper.sqrt returns float */
        if (ghast_is_not_colliding_path(e, m->x, m->y, m->z, d)) {
            e->motionX += dx / d * 0.1;
            e->motionY += dy / d * 0.1;
            e->motionZ += dz / d * 0.1;
        } else {
            m->action = MOVE_WAIT;
        }
    }
}
static int grf_exec(Entity *e, AITask *t) {
    (void)t;
    MoveHelper *m = &e->lv->move;
    if (m->action != MOVE_TO) return 1;
    double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
    double d = dx * dx + dy * dy + dz * dz;
    return d < 1.0 || d > 3600.0;
}
static int grf_cont(Entity *e, AITask *t) { (void)e; (void)t; return 0; }
static void grf_start(Entity *e, AITask *t) {
    (void)t;
    JRandom *r = R(e);
    double x = e->posX + (double)((jr_next_float(r) * 2.0f - 1.0f) * 16.0f);
    double y = e->posY + (double)((jr_next_float(r) * 2.0f - 1.0f) * 16.0f);
    double z = e->posZ + (double)((jr_next_float(r) * 2.0f - 1.0f) * 16.0f);
    living_move_to(e, x, y, z, 1.0);
}
static const AITaskClass AI_GHAST_RANDOM_FLY = {"GhastRandomFly", 1, grf_exec, grf_cont, NULL, grf_start, NULL, NULL};

static int gla_exec(Entity *e, AITask *t) { (void)e; (void)t; return 1; }
static void gla_update(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg) {
        e->rotationYaw = -((float)mh_atan2(e->motionX, e->motionZ)) * 57.295776f;
        e->renderYawOffset = e->rotationYaw;
    } else if (entity_dist_sq(tg, e) < 4096.0) {
        double dx = tg->posX - e->posX, dz = tg->posZ - e->posZ;
        e->rotationYaw = -((float)mh_atan2(dx, dz)) * 57.295776f;
        e->renderYawOffset = e->rotationYaw;
    }
}
static const AITaskClass AI_GHAST_LOOK_AROUND = {"GhastLookAround", 2, gla_exec, NULL, NULL, NULL, NULL, gla_update};

static int gfa_exec(Entity *e, AITask *t) { (void)t; return living_attack_target(e) != NULL; }
static void gfa_start(Entity *e, AITask *t) { (void)e; t->timer = 0; }
static void gfa_reset(Entity *e, AITask *t) { (void)t; GHD(e)->attacking = 0; }
static void gfa_update(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    if (entity_dist_sq(tg, e) < 4096.0 && entity_can_see(e, tg)) {
        World *w = e->world;
        t->timer++;
        if (t->timer == 10) world_play_event(w, NULL, 1015, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
        if (t->timer == 20) {
            Vec3d look = entity_look(e, 1.0f);
            double dx = tg->posX - (e->posX + look.x * 4.0);
            double dy = tg->bb.minY + (double)(tg->height / 2.0f) - (0.5 + e->posY + (double)(e->height / 2.0f));
            double dz = tg->posZ - (e->posZ + look.z * 4.0);
            world_play_event(w, NULL, 1016, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
            Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);
            void fireball_set_explosion_power(Entity *fb, int power);
            Entity *fb = fireball_create(w, "fireball", e, dx, dy, dz);
            if (fb) {
                fireball_set_explosion_power(fb, GHD(e)->explosion_power);
                /* audit: plain field assignments - the box stays at the ghast until the first onUpdate (was setPosition) */
                fb->posX = e->posX + look.x * 4.0;
                fb->posY = e->posY + (double)(e->height / 2.0f) + 0.5;
                fb->posZ = e->posZ + look.z * 4.0;
                world_add_entity(w, fb);
            }
            t->timer = -40;
        }
    } else if (t->timer > 0) {
        t->timer--;
    }
    GHD(e)->attacking = t->timer > 10;
}
static const AITaskClass AI_GHAST_FIREBALL = {"GhastFireballAttack", 0, gfa_exec, NULL, NULL, gfa_start, gfa_reset, gfa_update};

static void ghast_construct(Entity *e) {
    e->isImmuneToFire = 1;
    e->lv->experience_value = 5;
    GHD(e)->explosion_power = 1;
    living_set_base(e, ATTR_MAX_HEALTH, 10.0);
    living_set_base(e, ATTR_FOLLOW_RANGE, 100.0);
    e->health = 10.0f;
    ai_add(e, 5, &AI_GHAST_RANDOM_FLY);
    ai_add(e, 7, &AI_GHAST_LOOK_AROUND);
    ai_add(e, 7, &AI_GHAST_FIREBALL);
    ai_add_target(e, 1, &AI_FIND_NEAREST_PLAYER);
}

static void ghast_tick(Entity *e) {
    living_tick(e);
    if (!e->isDead && e->world->info.difficulty == 0) entity_set_dead(e);
}
static int ghast_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (invulnerable_to(e, s)) return 0;
    /* audit: only a large fireball (not a small one) returned by a player; the result is always true */
    if (s->immediate && entity_is_type(s->immediate, "fireball") && s->source && s->source->kind == ENT_PLAYER) {
        living_attack_from(e, s, 1000.0f);
        return 1;
    }
    return living_attack_from(e, s, amount);
}
/* audit: EntityLiving.getCanSpawnHere only rejects magma below for non-fire-immune mobs, so the ghast (immune) always
 * passes it (the old barrier test is WorldEntitySpawner's job) */
static int ghast_can_spawn(Entity *e) {
    return jr_next_int_n(R(e), 20) == 0 && peaceful_ok(e);
}
static int ghast_max_spawned(Entity *e) { (void)e; return 1; }
static float ghast_volume(Entity *e) { (void)e; return 10.0f; }
static float ghast_eye(const Entity *e) { (void)e; return 2.6f; }
static void ghast_read(Entity *e, const Nbt *t) { if (nbt_has(t, "ExplosionPower")) GHD(e)->explosion_power = (int)nbt_int(t, "ExplosionPower", 1); }
static void ghast_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "ExplosionPower", GHD(e)->explosion_power); }
static int ghast_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "ghast.attacking")) { *o = GHD(e)->attacking; return 1; } return 0; }
static const char *ghast_ambient(Entity *e) { (void)e; return "entity.ghast.ambient"; }
static const char *ghast_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.ghast.hurt"; }
static const char *ghast_death(Entity *e) { (void)e; return "entity.ghast.death"; }
static const char *ghast_loot(Entity *e) { (void)e; return "minecraft:entities/ghast"; }

static int ghast_set_int(Entity *e, const char *k, int v) { if (!strcmp(k, "ghast.attacking")) { GHD(e)->attacking = v != 0; return 1; } return 0; }
const EntityVT GHAST_VT = {
    .construct = ghast_construct, .tick = ghast_tick, .attack_from = ghast_attack_from, .can_spawn_here = ghast_can_spawn,
    .max_spawned_in_chunk = ghast_max_spawned, .sound_volume = ghast_volume, .eye_height = ghast_eye, .read_nbt = ghast_read,
    .write_nbt = ghast_write, .get_int = ghast_get_int, .set_int = ghast_set_int, .ambient_sound = ghast_ambient, .hurt_sound = ghast_hurt,
    .death_sound = ghast_death, .loot_table = ghast_loot, .move_helper = ghast_move_helper, .fall = no_fall,
};

/* ================================================================== slime / magma cube */
typedef struct { int size, was_on_ground; float squish_amount, squish_factor, prev_squish_factor; float yrot; int jump_delay, aggressive; int timer, degrees; } SlimeData;
#define SLD(e) DATA(e, SlimeData)

static int is_magma(const Entity *e) { return entity_is_type(e, "magma_cube"); }

static void slime_set_size(Entity *e, int size, int reset_health) {
    SlimeData *d = SLD(e);
    if (size != d->size) {
        /* EntityDataManager.set -> EntitySlime.notifyDataManagerChange (server and client, only on a real change):
         * the body snaps to the head yaw and a slime in water may splash */
        d->size = size;
        entity_set_size(e, 0.51000005f * (float)size, 0.51000005f * (float)size);
        e->rotationYaw = e->rotationYawHead;
        e->renderYawOffset = e->rotationYawHead;
        if (e->inWater && jr_next_int_n(R(e), 20) == 0) entity_do_water_splash(e);
    }
    d->size = size;
    entity_set_size(e, 0.51000005f * (float)size, 0.51000005f * (float)size);
    entity_set_position(e, e->posX, e->posY, e->posZ);
    living_set_base(e, ATTR_MAX_HEALTH, (double)(size * size));
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)(0.2f + 0.1f * (float)size));
    if (is_magma(e)) living_set_base(e, ATTR_ARMOR, (double)(size * 3));
    if (reset_health) e->health = entity_max_health(e);
    e->lv->experience_value = size;
    e->eyeHeight = entity_get_eye_height(e);
}

static void slime_set_direction(Entity *e, float yaw, int aggressive) { SLD(e)->yrot = yaw; SLD(e)->aggressive = aggressive; }
static void slime_set_speed(Entity *e, double speed) { e->lv->move.speed = speed; e->lv->move.action = MOVE_TO; }
static int slime_jump_delay(Entity *e) { int n = jr_next_int_n(R(e), 20) + 10; return is_magma(e) ? n * 4 : n; }
static int slime_can_damage_player(const Entity *e) { return is_magma(e) || SLD(e)->size > 1; }

static void slime_move_helper(Entity *e) {
    SlimeData *d = SLD(e);
    MoveHelper *m = &e->lv->move;
    e->rotationYaw = limit_angle(e->rotationYaw, d->yrot, 90.0f);
    e->rotationYawHead = e->rotationYaw;
    e->renderYawOffset = e->rotationYaw;
    if (m->action != MOVE_TO) { e->moveForward = 0.0f; return; }
    m->action = MOVE_WAIT;
    float speed = (float)(m->speed * entity_attribute(e, ATTR_MOVEMENT_SPEED));
    if (e->onGround) {
        e->landMovementFactor = speed; e->moveForward = speed;
        if (d->jump_delay-- <= 0) {
            d->jump_delay = slime_jump_delay(e);
            if (d->aggressive) d->jump_delay /= 3;
            living_set_jumping(e);
            const char *snd = is_magma(e) ? "entity.magmacube.jump" : (d->size > 1 ? "entity.slime.jump" : "entity.small_slime.jump");
            entity_play_sound(e, snd, 0.4f * (float)d->size, (jr_float_diff(R(e)) * 0.2f + 1.0f) * 0.8f);
        } else {
            e->moveStrafing = 0.0f;
            e->moveForward = 0.0f;
            e->landMovementFactor = 0.0f;
        }
    } else {
        e->landMovementFactor = speed; e->moveForward = speed;
    }
}

static int sfloat_exec(Entity *e, AITask *t) { (void)t; return entity_is_in_water(e) || entity_is_in_lava(e); }
static void sfloat_update(Entity *e, AITask *t) { (void)t; if (jr_next_float(R(e)) < 0.8f) living_set_jumping(e); slime_set_speed(e, 1.2); }
static const AITaskClass AI_SLIME_FLOAT = {"SlimeFloat", 5, sfloat_exec, NULL, NULL, NULL, NULL, sfloat_update};

static int sattack_exec(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    return !(tg->kind == ENT_PLAYER && tg->player && tg->player->disable_damage);
}
static void sattack_start(Entity *e, AITask *t) { (void)e; t->timer = 300; }
static int sattack_cont(Entity *e, AITask *t) {
    Entity *tg = living_attack_target(e);
    if (!tg || !entity_is_alive(tg)) return 0;
    if (tg->kind == ENT_PLAYER && tg->player && tg->player->disable_damage) return 0;
    return --t->timer > 0;
}
static void sattack_update(Entity *e, AITask *t) {
    (void)t;
    Entity *tg = living_attack_target(e);
    if (!tg) return;
    living_face_entity(e, tg, 10.0f, 10.0f);
    slime_set_direction(e, e->rotationYaw, slime_can_damage_player(e));
}
static const AITaskClass AI_SLIME_ATTACK = {"SlimeAttack", 2, sattack_exec, sattack_cont, NULL, sattack_start, NULL, sattack_update};

static int sface_exec(Entity *e, AITask *t) {
    (void)t;
    return !living_attack_target(e) && (e->onGround || entity_is_in_water(e) || entity_is_in_lava(e) || entity_potion_amplifier(e, EFF_LEVITATION) >= 0);
}
static void sface_update(Entity *e, AITask *t) {
    if (--t->timer <= 0) { t->timer = 40 + jr_next_int_n(R(e), 60); t->timer2 = jr_next_int_n(R(e), 360); }
    slime_set_direction(e, (float)t->timer2, 0);
}
static const AITaskClass AI_SLIME_FACE_RANDOM = {"SlimeFaceRandom", 2, sface_exec, NULL, NULL, NULL, NULL, sface_update};

static int shop_exec(Entity *e, AITask *t) { (void)e; (void)t; return 1; }
static void shop_update(Entity *e, AITask *t) { (void)t; slime_set_speed(e, 1.0); }
static const AITaskClass AI_SLIME_HOP = {"SlimeHop", 5, shop_exec, NULL, NULL, NULL, NULL, shop_update};

static void slime_construct(Entity *e) {
    ai_add(e, 1, &AI_SLIME_FLOAT);
    e->lv->nav.can_swim = 1;   /* audit: AISlimeFloat constructor -> PathNavigateGround.setCanSwim(true) */
    ai_add(e, 2, &AI_SLIME_ATTACK);
    ai_add(e, 3, &AI_SLIME_FACE_RANDOM);
    ai_add(e, 5, &AI_SLIME_HOP);
    ai_add_target(e, 1, &AI_FIND_NEAREST_PLAYER);
    AITask *t = ai_add_target(e, 3, &AI_FIND_NEAREST); t->type_name = "villager_golem";
    if (is_magma(e)) { e->isImmuneToFire = 1; living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.2f); }
    slime_set_size(e, 1, 1);
}

/* EntitySlime.onUpdate around super.onUpdate, both sides: the squish eases toward squishAmount before the move, and
 * landing / leaving the ground sets a new squishAmount after it. Both copies make the landing particles from their
 * own Random; only the client's world draws them (ServerWorldEventHandler.spawnParticle is empty). */
static void slime_squish_before(Entity *e) {
    SlimeData *d = SLD(e);
    d->squish_factor += (d->squish_amount - d->squish_factor) * 0.5f;
    d->prev_squish_factor = d->squish_factor;
}
static void slime_squish_after(Entity *e) {
    SlimeData *d = SLD(e);
    if (e->onGround && !d->was_on_ground) {
        int n = d->size;
        for (int j = 0; j < n * 8; j++) {
            float f = jr_next_float(R(e)) * 6.2831855f, f1 = jr_next_float(R(e)) * 0.5f + 0.5f;
            float fx = mh_sin(f) * (float)n * 0.5f * f1, fz = mh_cos(f) * (float)n * 0.5f * f1;
            world_spawn_particle(e->world, is_magma(e) ? PT_FLAME : PT_SLIME, e->posX + (double)fx, e->bb.minY, e->posZ + (double)fz, 0, 0, 0, 0);
        }
        const char *snd = is_magma(e) ? (n > 1 ? "entity.magmacube.squish" : "entity.small_magmacube.squish")
                                      : (n > 1 ? "entity.slime.squish" : "entity.small_slime.squish");
        entity_play_sound(e, snd, 0.4f * (float)n, (jr_float_diff(R(e)) * 0.2f + 1.0f) / 0.8f);
        d->squish_amount = -0.5f;
    } else if (!e->onGround && d->was_on_ground) {
        d->squish_amount = 1.0f;
    }
    d->was_on_ground = e->onGround;
    d->squish_amount *= is_magma(e) ? 0.9f : 0.6f;   /* alterSquishAmount */
}

static void slime_tick(Entity *e) {
    SlimeData *d = SLD(e);
    /* audit: Java only flags isDead and still runs the rest of this onUpdate (no early returns) */
    if (e->world->info.difficulty == 0 && d->size > 0) e->isDead = 1;
    slime_squish_before(e);
    living_tick(e);
    slime_squish_after(e);
}

/* the client half of EntitySlime.onUpdate (the peaceful despawn is server-only) */
static void slime_client_tick(Entity *e) {
    slime_squish_before(e);
    slime_squish_after(e);
}

static void slime_jump(Entity *e) {
    if (is_magma(e)) {
        e->motionY = (double)(0.42f + (float)SLD(e)->size * 0.1f);
        e->isAirBorne = 1;
    } else {
        e->motionY = (double)0.42f;
        e->isAirBorne = 1;
    }
}

static void slime_deal_damage(Entity *e, Entity *target) {
    int n = SLD(e)->size;
    /* audit: 0.6 * n * (0.6 * n) in double (was float) */
    if (living_can_see(e, target) && entity_dist_sq(e, target) < 0.6 * (double)n * (0.6 * (double)n)) {
        DamageSource s = ds_mob(e);
        float dmg = (float)(is_magma(e) ? n + 2 : n);
        if (entity_attack_from(target, &s, dmg)) {
            entity_play_sound(e, "entity.slime.attack", 1.0f, jr_float_diff(R(e)) * 0.2f + 1.0f);
            if (entity_is_living(target)) combat_apply_thorns(target, e);
        }
    }
}
static void slime_collide_player(Entity *e, Entity *player) {
    if (slime_can_damage_player(e)) slime_deal_damage(e, player);
}
static void slime_apply_collision(Entity *e, Entity *other) {
    entity_apply_entity_collision(e, other);
    if (entity_is_type(other, "villager_golem") && slime_can_damage_player(e)) slime_deal_damage(e, other);
}

static void slime_set_dead(Entity *e) {
    SlimeData *d = SLD(e);
    int i = d->size;
    if (i > 1 && e->health <= 0.0f) {
        int j = 2 + jr_next_int_n(R(e), 3);
        for (int k = 0; k < j; k++) {
            float f = ((float)(k % 2) - 0.5f) * (float)i / 4.0f;
            float f1 = ((float)(k / 2) - 0.5f) * (float)i / 4.0f;
            Entity *s = entity_create(e->world, e->type);
            if (!s) continue;
            /* audit: setCustomNameTag only - the CustomNameVisible flag is not copied (copy_name copied it) */
            if (e->custom_name && e->custom_name[0]) { free(s->custom_name); s->custom_name = xstrdup(e->custom_name); }
            if (e->lv->persistence_required) living_enable_persistence(s);
            slime_set_size(s, i / 2, 1);
            entity_set_location_and_angles(s, e->posX + (double)f, e->posY + 0.5, e->posZ + (double)f1, jr_next_float(R(e)) * 360.0f, 0.0f);
            world_add_entity(e->world, s);
        }
    }
    e->isDead = 1;
}

static void slime_initial(Entity *e, float f) {
    /* audit: the size is rolled before super.onInitialSpawn (follow-range gaussian, left-handed roll); was after */
    int i = jr_next_int_n(R(e), 3);
    if (i < 2 && jr_next_float(R(e)) < 0.5f * f) i++;
    slime_set_size(e, 1 << i, 1);
    living_on_initial_spawn(e, f);
}

static int is_slime_chunk(int64_t seed, int cx, int cz) {
    JRandom r;
    int32_t a = (int32_t)((uint32_t)cx * (uint32_t)cx * (uint32_t)4987142);
    int32_t b = (int32_t)((uint32_t)cx * (uint32_t)5947611);
    int64_t c = (int64_t)(int32_t)((uint32_t)cz * (uint32_t)cz) * 4392871LL;
    int32_t dd = (int32_t)((uint32_t)cz * (uint32_t)389711);
    int64_t s = (int64_t)((uint64_t)seed + (uint64_t)(int64_t)a + (uint64_t)(int64_t)b + (uint64_t)c + (uint64_t)(int64_t)dd) ^ 987234911LL;
    jr_seed(&r, s);
    return jr_next_int_n(&r, 10) == 0;
}

static int slime_can_spawn(Entity *e) {
    World *w = e->world;
    if (is_magma(e)) return peaceful_ok(e);
    /* audit: superflat worlds first reject 3 of 4 attempts (rand.nextInt(4) != 1); the moon factor is
     * MOON_PHASE_FACTORS {1, .75, .5, .25, 0, .25, .5, .75} (the old formula was inverted: 0 at full moon); the
     * super call is EntityLiving.getCanSpawnHere (only magma below rejects a slime), not a barrier test */
    static const float MOON_PHASE_FACTORS[8] = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
    if (!strcmp(w->info.generator_name, "flat") && jr_next_int_n(R(e), 4) != 1) return 0;
    if (w->info.difficulty == 0) return 0;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    int below_ok = BS_ID(world_get_state(w, x, floor_i(e->posY) - 1, z)) != 213 || e->isImmuneToFire;
    int biome = world_get_biome(w, x, z);
    if (biome == 6 && e->posY > 50.0 && e->posY < 70.0 && jr_next_float(R(e)) < 0.5f &&
        jr_next_float(R(e)) < MOON_PHASE_FACTORS[world_get_moon_phase(w)] &&
        world_get_light(w, x, floor_i(e->posY), z, 1) <= jr_next_int_n(R(e), 8))
        return below_ok;
    if (jr_next_int_n(R(e), 10) == 0 && is_slime_chunk(w->info.seed, x >> 4, z >> 4) && e->posY < 40.0)
        return below_ok;
    return 0;
}

static void slime_read(Entity *e, const Nbt *t) {
    int i = (int)nbt_int(t, "Size", 0);
    if (i < 0) i = 0;
    slime_set_size(e, i + 1, 0);
    SLD(e)->was_on_ground = nbt_int(t, "wasOnGround", 0) != 0;
}
static void slime_write(Entity *e, Nbt *t) {
    nbt_set_int(t, TAG_INT, "Size", SLD(e)->size - 1);
    nbt_set_int(t, TAG_BYTE, "wasOnGround", SLD(e)->was_on_ground);
}
static int slime_get_int(const Entity *e, const char *k, int *o) { if (!strcmp(k, "slime.size")) { *o = SLD(e)->size; return 1; } return 0; }
static int slime_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "slime.squish")) { *o = SLD(e)->squish_factor; return 1; }
    if (!strcmp(k, "slime.prev_squish")) { *o = SLD(e)->prev_squish_factor; return 1; }
    return 0;
}
static float slime_eye(const Entity *e) { return 0.625f * e->height; }
static float slime_volume(Entity *e) { return 0.4f * (float)SLD(e)->size; }
static int slime_vface(Entity *e) { (void)e; return 0; }
static const char *slime_hurt(Entity *e, const DamageSource *s) {
    (void)s;
    if (is_magma(e)) return SLD(e)->size > 1 ? "entity.magmacube.hurt" : "entity.small_magmacube.hurt";
    return SLD(e)->size > 1 ? "entity.slime.hurt" : "entity.small_slime.hurt";
}
static const char *slime_death(Entity *e) {
    if (is_magma(e)) return SLD(e)->size > 1 ? "entity.magmacube.death" : "entity.small_magmacube.death";
    return SLD(e)->size > 1 ? "entity.slime.death" : "entity.small_slime.death";
}
static const char *slime_loot(Entity *e) {
    if (is_magma(e)) return SLD(e)->size > 1 ? "minecraft:entities/magma_cube" : "minecraft:empty";
    return SLD(e)->size == 1 ? "minecraft:entities/slime" : "minecraft:empty";
}
static int slime_is_not_colliding(Entity *e) { return is_magma(e) ? not_colliding_no_liquid(e) : living_is_not_colliding_default(e); }
static float slime_path_weight(Entity *e, int x, int y, int z) { (void)e; (void)x; (void)y; (void)z; return 0.0f; }

/* SLIME_SIZE: EntitySlime.notifyDataManagerChange resizes the bounding box (health is server-side) */
static int slime_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "slime.size")) {
        /* EntityDataManager.setEntryValues on a client notifies whatever the value: the yaw snap and the splash roll
         * come with every SLIME_SIZE entry received, the spawn packet's included */
        if (e->world && e->world->is_remote) SLD(e)->size = 0;
        slime_set_size(e, v < 1 ? 1 : v, 0);
        return 1;
    }
    return 0;
}
const EntityVT SLIME_VT = {
    .construct = slime_construct, .tick = slime_tick, .client_tick = slime_client_tick, .jump = slime_jump,
    .collide_with_player = slime_collide_player,
    .apply_collision = slime_apply_collision, .set_dead = slime_set_dead, .on_initial_spawn = slime_initial,
    .can_spawn_here = slime_can_spawn, .read_nbt = slime_read, .write_nbt = slime_write, .get_int = slime_get_int, .set_int = slime_set_int,
    .get_float = slime_get_float, .eye_height = slime_eye, .sound_volume = slime_volume, .vertical_face_speed = slime_vface,
    .hurt_sound = slime_hurt, .death_sound = slime_death, .loot_table = slime_loot, .move_helper = slime_move_helper,
    .is_not_colliding = slime_is_not_colliding, .block_path_weight = slime_path_weight,
};

const EntityVT MAGMA_CUBE_VT = {
    .construct = slime_construct, .tick = slime_tick, .client_tick = slime_client_tick, .jump = slime_jump,
    .collide_with_player = slime_collide_player,
    .apply_collision = slime_apply_collision, .set_dead = slime_set_dead, .on_initial_spawn = slime_initial,
    .can_spawn_here = slime_can_spawn, .read_nbt = slime_read, .write_nbt = slime_write, .get_int = slime_get_int, .set_int = slime_set_int,
    .get_float = slime_get_float, .eye_height = slime_eye, .sound_volume = slime_volume, .vertical_face_speed = slime_vface,
    .hurt_sound = slime_hurt, .death_sound = slime_death, .loot_table = slime_loot, .move_helper = slime_move_helper,
    .is_not_colliding = slime_is_not_colliding, .block_path_weight = slime_path_weight, .fall = no_fall,
};

/* ================================================================== registration */
void mobs_hostile2_register(void (*reg)(const EntityType *t));

void mobs_hostile_register(void (*reg)(const EntityType *t)) {
    const EntityType types[] = {
        {54, "minecraft:zombie", "Zombie", 0.6f, 1.95f, 44975, 7969893, CAT_MONSTER, ENT_OTHER, &ZOMBIE_VT, sizeof(ZombieData), "minecraft:entities/zombie", MONSTER},
        {23, "minecraft:husk", "Husk", 0.6f, 1.95f, 7958625, 15125652, CAT_MONSTER, ENT_OTHER, &HUSK_VT, sizeof(ZombieData), "minecraft:entities/husk", MONSTER},
        {27, "minecraft:zombie_villager", "ZombieVillager", 0.6f, 1.95f, 5651507, 7969893, CAT_MONSTER, ENT_OTHER, &ZOMBIE_VILLAGER_VT, sizeof(ZombieData), "minecraft:entities/zombie_villager", MONSTER},
        {57, "minecraft:zombie_pigman", "PigZombie", 0.6f, 1.95f, 15373203, 5009705, CAT_MONSTER, ENT_OTHER, &PIGMAN_VT, sizeof(ZombieData), "minecraft:entities/zombie_pigman", MONSTER | ETF_IMMUNE_FIRE},
        /* audit: setSize(width * 6.0f, height * 6.0f) on Entity's 0.6f x 1.8f defaults (not the zombie's 1.95f) */
        {53, "minecraft:giant", "Giant", 0.6f * 6.0f, 1.8f * 6.0f, 0, 0, CAT_MONSTER, ENT_OTHER, &GIANT_VT, 0, "minecraft:entities/giant", MONSTER},
        {51, "minecraft:skeleton", "Skeleton", 0.6f, 1.99f, 12698049, 4802889, CAT_MONSTER, ENT_OTHER, &SKELETON_VT, sizeof(SkeletonData), "minecraft:entities/skeleton", MONSTER},
        {6, "minecraft:stray", "Stray", 0.6f, 1.99f, 6387319, 14543594, CAT_MONSTER, ENT_OTHER, &STRAY_VT, sizeof(SkeletonData), "minecraft:entities/stray", MONSTER},
        {5, "minecraft:wither_skeleton", "WitherSkeleton", 0.7f, 2.4f, 1315860, 4672845, CAT_MONSTER, ENT_OTHER, &WITHER_SKELETON_VT, sizeof(SkeletonData), "minecraft:entities/wither_skeleton", MONSTER | ETF_IMMUNE_FIRE},
        {50, "minecraft:creeper", "Creeper", 0.6f, 1.7f, 894731, 0, CAT_MONSTER, ENT_OTHER, &CREEPER_VT, sizeof(CreeperData), "minecraft:entities/creeper", MONSTER},
        {52, "minecraft:spider", "Spider", 1.4f, 0.9f, 3419431, 11013646, CAT_MONSTER, ENT_OTHER, &SPIDER_VT, sizeof(SpiderData), "minecraft:entities/spider", MONSTER},
        {59, "minecraft:cave_spider", "CaveSpider", 0.7f, 0.5f, 803406, 11013646, CAT_MONSTER, ENT_OTHER, &CAVE_SPIDER_VT, sizeof(SpiderData), "minecraft:entities/cave_spider", MONSTER},
        {58, "minecraft:enderman", "Enderman", 0.6f, 2.9f, 1447446, 0, CAT_MONSTER, ENT_OTHER, &ENDERMAN_VT, sizeof(EndermanData), "minecraft:entities/enderman", MONSTER},
        {60, "minecraft:silverfish", "Silverfish", 0.4f, 0.3f, 7237230, 3158064, CAT_MONSTER, ENT_OTHER, &SILVERFISH_VT, sizeof(SilverfishData), "minecraft:entities/silverfish", MONSTER},
        {67, "minecraft:endermite", "Endermite", 0.4f, 0.3f, 1447446, 7237230, CAT_MONSTER, ENT_OTHER, &ENDERMITE_VT, sizeof(SilverfishData), "minecraft:entities/endermite", MONSTER},
        {66, "minecraft:witch", "Witch", 0.6f, 1.95f, 3407872, 5349438, CAT_MONSTER, ENT_OTHER, &WITCH_VT, sizeof(WitchData), "minecraft:entities/witch", MONSTER},
        {61, "minecraft:blaze", "Blaze", 0.6f, 1.8f, 16167425, 16775294, CAT_MONSTER, ENT_OTHER, &BLAZE_VT, sizeof(BlazeData), "minecraft:entities/blaze", MONSTER | ETF_IMMUNE_FIRE},
        {56, "minecraft:ghast", "Ghast", 4.0f, 4.0f, 16382457, 12369084, CAT_MONSTER, ENT_OTHER, &GHAST_VT, sizeof(GhastData), "minecraft:entities/ghast", MONSTER | ETF_FLYING | ETF_IMMUNE_FIRE},
        {55, "minecraft:slime", "Slime", 0.51000005f, 0.51000005f, 5349438, 8306542, CAT_MONSTER, ENT_OTHER, &SLIME_VT, sizeof(SlimeData), "minecraft:entities/slime", MONSTER},
        {62, "minecraft:magma_cube", "LavaSlime", 0.51000005f, 0.51000005f, 3407872, 16579584, CAT_MONSTER, ENT_OTHER, &MAGMA_CUBE_VT, sizeof(SlimeData), "minecraft:entities/magma_cube", MONSTER | ETF_IMMUNE_FIRE},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
    mobs_hostile2_register(reg);
}
