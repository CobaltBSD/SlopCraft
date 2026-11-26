/* entity_internal.h - the entity system's shared internals: what entity*.c, mobs_*.c, projectiles.c, combat.c,
 * potion.c, loot.c, leash.c, pathfinding.c and spawner.c call of each other (entity.h is the public half). Not
 * private to them in practice: server_internal.h includes it (every server_*.c file), and so does the rest of the
 * simulation that reaches into entities - world.c, the item code (item.c, item_props.c, item_use.c, player.c),
 * commands.c, crafting.c, dispense.c, dimension.c, dragon_fight.c, end_gateway.c, explosion.c, glue.c, tile_tick.c,
 * village.c, stats.c, scoreboard.c, advancements.c, structure_block.c, block_patterns.c, blocks_redstone.c - the
 * client side (game.c, gui.c, net_client.c, net_gui.c, particles.c, and the renderers that ask an entity what it is
 * in or carries: render_entities.c, render_mobs.c, render_world.c) and the mod front ends (mods.c, mods_reg.c,
 * mod_lua*.c, the Forge layer). */
#ifndef SC_ENTITY_INTERNAL_H
#define SC_ENTITY_INTERNAL_H

#include "entity.h"
#include "player.h"
#include "world.h"
#include "events.h"
#include "blocks_internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* the item queries the entity code uses (stack_damage_item, item_use_duration, ...) are item.h's */
int   living_attempt_teleport(Entity *e, double x, double y, double z);
int   potion_is_instant(int p);
int   potion_lookup(const char *n, int *id);   /* 1 and *id: a vanilla or a mod's potion of that name */
double follow_range(Entity *e);

/* ------------------------------------------------------------------ Java helpers */
static inline float mhf_sqrt(double v) { return (float)sqrt(v); }
static inline double atan2d(double y, double x) { return atan2(y, x); }
static inline int jr_int(JRandom *r, int n) { return n <= 0 ? 0 : jr_next_int_n(r, n); }
/* MathHelper.getInt(rand, min, max) */
static inline int mh_get_int(JRandom *r, int lo, int hi) { return lo >= hi ? lo : jr_next_int_n(r, hi - lo + 1) + lo; }
static inline float mh_next_float(JRandom *r, float lo, float hi) { return lo >= hi ? lo : jr_next_float(r) * (hi - lo) + lo; }
static inline double mh_next_double(JRandom *r, double lo, double hi) { return lo >= hi ? lo : jr_next_double(r) * (hi - lo) + lo; }
static inline float wrapf(float v) { return wrap_degrees(v); }
static inline double wrapd(double v) { v = fmod(v, 360.0); if (v >= 180.0) v -= 360.0; if (v < -180.0) v += 360.0; return v; }
static inline float absf(float v) { return v < 0 ? -v : v; }
/* EntityMoveHelper.limitAngle / EntityLookHelper.updateRotation: cur turned towards target by at most max degrees */
static inline float limit_angle(float cur, float target, float max) {
    float d = wrapf(target - cur);
    if (d > max) d = max;
    if (d < -max) d = -max;
    float r = cur + d;
    if (r < 0.0f) r += 360.0f;
    else if (r > 360.0f) r -= 360.0f;
    return r;
}
#define RAD (float)(M_PI / 180.0)

/* ------------------------------------------------------------------ attributes / potions */
typedef struct { int64_t uuid_most, uuid_least; char name[48]; double amount; int op; int saved; } AttrMod;
/* ModifiableAttributeInstance: the modifier list grows without limit (freed with the entity) */
typedef struct { int registered; double base; AttrMod *mods; int mod_count, mod_cap; } Attr;
typedef struct { int potion, duration, amplifier, ambient, particles; } Effect;
#define MAX_EFFECTS 28

const char *attribute_name(int attr);          /* "generic.maxHealth" */
int    attribute_by_name(const char *name);    /* -1 unknown */
void   living_register_attr(Entity *e, int attr, double base);
void   living_set_base(Entity *e, int attr, double base);
double living_attr_base(const Entity *e, int attr);
void   living_add_modifier(Entity *e, int attr, int64_t most, int64_t least, const char *name, double amount, int op, int saved);
void   living_remove_modifier(Entity *e, int attr, int64_t most, int64_t least);
int    living_has_modifier(const Entity *e, int attr, int64_t most, int64_t least);

/* ------------------------------------------------------------------ pathfinding */
typedef enum { PNT_BLOCKED, PNT_OPEN, PNT_WALKABLE, PNT_TRAPDOOR, PNT_FENCE, PNT_LAVA, PNT_WATER, PNT_RAIL,
               PNT_DANGER_FIRE, PNT_DAMAGE_FIRE, PNT_DANGER_CACTUS, PNT_DAMAGE_CACTUS, PNT_DANGER_OTHER,
               PNT_DAMAGE_OTHER, PNT_DOOR_OPEN, PNT_DOOR_WOOD_CLOSED, PNT_DOOR_IRON_CLOSED, PNT_COUNT } PathNodeType;
extern const float PATH_NODE_PRIORITY[PNT_COUNT];

typedef struct { int x, y, z; } PathPt;
/* length may be shortened (sun). refs: further holders of the same object - vanilla's navigators share a Path (a
 * jockey's mount follows its rider's own Path, both advancing its index); path_free drops one holder. */
typedef struct Path { PathPt *pts; int length; int index; int count; int refs; } Path;
Path *path_copy(const Path *p);
Path *path_share(Path *p);   /* one more holder of p (vanilla: the same object reference) */
void  path_free(Path *p);
Vec3d path_vector_at(const Path *p, const Entity *e, int i);   /* getVectorFromIndex */
int   path_is_finished(const Path *p);

enum { NAV_GROUND, NAV_SWIMMER, NAV_CLIMBER, NAV_FLYING };
typedef struct Navigator {
    int kind;
    Path *path;
    double speed;
    int total_ticks, ticks_at_last_pos;
    Vec3d last_pos_check, timeout_node;
    int64_t timeout_timer, last_timeout_check;
    double timeout_limit;
    float max_dist_to_waypoint;
    int try_update_path;
    int64_t last_time_updated;
    int has_target; int tx, ty, tz;
    int can_enter_doors, can_open_doors, can_swim, avoid_sun;
    int climb_has_target; int cx, cy, cz;       /* PathNavigateClimber.targetPosition */
} Navigator;

void  nav_init(Entity *e, int kind);
Path *nav_path_to_pos(Entity *e, int x, int y, int z);           /* getPathToPos (caller owns result) */
Path *nav_path_to_xyz(Entity *e, double x, double y, double z);  /* getPathToXYZ */
Path *nav_path_to_entity(Entity *e, Entity *target);             /* getPathToEntityLiving */
int   nav_set_path(Entity *e, Path *p, double speed);            /* setPath (takes ownership of p) */
int   nav_try_move_to_xyz(Entity *e, double x, double y, double z, double speed);
int   nav_try_move_to_entity(Entity *e, Entity *target, double speed);
void  nav_clear(Entity *e);
int   nav_no_path(const Entity *e);
void  nav_set_speed(Entity *e, double speed);
void  nav_update(Entity *e);                                     /* onUpdateNavigation */
int   nav_can_stand_on(Entity *e, int x, int y, int z);          /* canEntityStandOnPos */
/* NodeProcessor.getPathNodeType(world, x, y, z) for the entity's navigator (walk / swim / fly) */
PathNodeType nav_node_type_at(Entity *e, int x, int y, int z);
float path_priority(const Entity *e, PathNodeType t);
void  set_path_priority(Entity *e, PathNodeType t, float v);

/* ------------------------------------------------------------------ AI */
typedef struct AITask AITask;
typedef struct AITaskClass {
    const char *name;
    int mutex;                                        /* default mutex bits */
    int  (*should_execute)(Entity *e, AITask *t);
    int  (*should_continue)(Entity *e, AITask *t);    /* NULL: should_execute */
    int  (*interruptible)(Entity *e, AITask *t);      /* NULL: 1 */
    void (*start)(Entity *e, AITask *t);
    void (*reset)(Entity *e, AITask *t);
    void (*update)(Entity *e, AITask *t);
} AITaskClass;

typedef int (*AIEntityPred)(Entity *self, Entity *other);
struct AITask {
    const AITaskClass *cls;
    int priority, mutex, using_;
    /* parameters */
    double speed, speed2;
    float f1, f2;
    int i1, i2, b1, b2;
    const char *type_name;          /* class filter ("minecraft:player", "*living", "*monster", ...) */
    const char *type_name2;
    AIEntityPred pred;
    void (*attack_hook)(Entity *e, AITask *t, Entity *target, double dist_sq);   /* melee checkAndPerformAttack override */
    void (*reset_hook)(Entity *e, AITask *t);
    int  (*exec_hook)(Entity *e, AITask *t);                                      /* extra shouldExecute condition */
    int items[16]; int item_count;  /* audit: 16 (was 8) so EntityAIMoveThroughVillage.doorList fits (up to 16) */
    /* state */
    Entity *target, *target2;
    Path *path;
    double x, y, z, tx, ty, tz;
    int timer, timer2, timer3, state;
    float fs1, fs2;
    int search_status, search_delay, unseen_ticks, unseen_memory;
    int bx, by, bz;
};

AITask *ai_add(Entity *e, int priority, const AITaskClass *cls);          /* tasks */
AITask *ai_add_target(Entity *e, int priority, const AITaskClass *cls);   /* targetTasks */
void    ai_clear_tasks(Entity *e, int target_list);
void    ai_remove(Entity *e, const AITaskClass *cls, int target_list);
AITask *ai_find(Entity *e, const AITaskClass *cls, int target_list);
void    ai_tasks_update(Entity *e, int target_list);                      /* EntityAITasks.onUpdateTasks */
void    ai_set_control_flag(Entity *e, int flag, int enabled);
/* the common task constructors (entity_ai.c), named after the vanilla classes; each adds one task, as `new` does */
AITask *ai_watch_closest(Entity *e, int pri, const char *type, float dist);          /* EntityAIWatchClosest */
AITask *ai_wander_avoid_water(Entity *e, int pri, double speed);                     /* EntityAIWanderAvoidWater */
AITask *ai_nearest_attackable_target(Entity *e, int pri, const char *type, int sight);  /* (target) */
AITask *ai_hurt_by_target(Entity *e, int pri, int help, const char *excluded);       /* (target) */

/* task classes (entity_ai.c). Parameters listed as field: meaning */
extern const AITaskClass AI_SWIMMING;          /* - */
extern const AITaskClass AI_WANDER;            /* speed, i1 chance (120), b1 avoid water variant, f1 probability */
extern const AITaskClass AI_WANDER_FLYING;     /* speed (EntityAIWanderAvoidWaterFlying) */
extern const AITaskClass AI_LOOK_IDLE;
extern const AITaskClass AI_WATCH_CLOSEST;     /* type_name, f1 dist, f2 chance(0.02); i1=1 -> mutex 3 (WatchClosest2) */
extern const AITaskClass AI_PANIC;             /* speed */
extern const AITaskClass AI_MATE;              /* speed */
extern const AITaskClass AI_TEMPT;             /* speed, items, b1 scared by movement */
extern const AITaskClass AI_FOLLOW_PARENT;     /* speed */
extern const AITaskClass AI_EAT_GRASS;         /* timer = eating timer */
extern const AITaskClass AI_ATTACK_MELEE;      /* speed, b1 long memory, b2 zombie arms */
extern const AITaskClass AI_ATTACK_RANGED;     /* speed, i1 min interval, i2 max interval, f1 radius */
extern const AITaskClass AI_ATTACK_RANGED_BOW; /* speed, i1 cooldown, f1 max distance */
extern const AITaskClass AI_AVOID_ENTITY;      /* type_name / pred, f1 distance, speed far, speed2 near */
extern const AITaskClass AI_LEAP_AT_TARGET;    /* f1 motion y */
extern const AITaskClass AI_MOVE_TOWARDS_RESTRICTION; /* speed */
extern const AITaskClass AI_MOVE_TOWARDS_TARGET;      /* speed, f1 max distance */
extern const AITaskClass AI_FLEE_SUN;          /* speed */
extern const AITaskClass AI_RESTRICT_SUN;
extern const AITaskClass AI_HURT_BY_TARGET;    /* b1 call for help, type_name excluded reinforcement */
extern const AITaskClass AI_NEAREST_ATTACKABLE_TARGET; /* type_name, i1 chance (10), b1 check sight, b2 nearby only, pred */
extern const AITaskClass AI_TARGET_NON_TAMED;  /* like nearest attackable, only when not tamed */
extern const AITaskClass AI_FIND_NEAREST_PLAYER; /* EntityAIFindEntityNearestPlayer (slimes, ghasts) */
extern const AITaskClass AI_FIND_NEAREST;      /* EntityAIFindEntityNearest: type_name */
extern const AITaskClass AI_SIT;
extern const AITaskClass AI_FOLLOW_OWNER;      /* speed, f1 min dist, f2 max dist, b1 flying variant */
extern const AITaskClass AI_OWNER_HURT_BY_TARGET;
extern const AITaskClass AI_OWNER_HURT_TARGET;
extern const AITaskClass AI_BEG;               /* f1 distance */
extern const AITaskClass AI_OPEN_DOOR;         /* b1 close door */
extern const AITaskClass AI_BREAK_DOOR;
extern const AITaskClass AI_RESTRICT_OPEN_DOOR;
extern const AITaskClass AI_MOVE_INDOORS;
extern const AITaskClass AI_MOVE_THROUGH_VILLAGE; /* speed, b1 nocturnal */
extern const AITaskClass AI_CREEPER_SWELL;
extern const AITaskClass AI_OCELOT_ATTACK;
extern const AITaskClass AI_OCELOT_SIT;        /* speed */
extern const AITaskClass AI_LOOK_AT_VILLAGER;
extern const AITaskClass AI_DEFEND_VILLAGE;
extern const AITaskClass AI_FOLLOW_GOLEM;
extern const AITaskClass AI_PLAY;              /* speed */
extern const AITaskClass AI_VILLAGER_MATE;
extern const AITaskClass AI_HARVEST_FARMLAND;  /* speed */
extern const AITaskClass AI_TRADE_PLAYER;
extern const AITaskClass AI_LOOK_AT_TRADE_PLAYER;
extern const AITaskClass AI_VILLAGER_INTERACT;
extern const AITaskClass AI_RUN_AROUND_LIKE_CRAZY; /* speed */
extern const AITaskClass AI_FOLLOW;            /* EntityAIFollow: speed, f1 stop distance, f2 area */
extern const AITaskClass AI_LAND_ON_OWNERS_SHOULDER;
extern const AITaskClass AI_LLAMA_FOLLOW_CARAVAN; /* speed */
extern const AITaskClass AI_SKELETON_RIDERS;

/* EntityAITarget.isSuitableTarget */
int  ai_is_suitable_target(Entity *self, Entity *target, int include_invincible, int check_sight);
/* RandomPositionGenerator */
int  rpg_find_random_target(Entity *e, int xz, int y, Vec3d *out);
int  rpg_land_pos(Entity *e, int xz, int y, Vec3d *out);
int  rpg_towards(Entity *e, int xz, int y, Vec3d target, Vec3d *out);
int  rpg_away_from(Entity *e, int xz, int y, Vec3d from, Vec3d *out);
/* type filter used by task type_name: "minecraft:player", "*living", "*monster", "*animal", "*mob" (IMob),
 * "*villager_or_player", "*golem_target" (IMob but not creeper), "*undead" ... ; returns 1 if matches */
int  ai_type_matches(Entity *other, const char *type_name);

/* ------------------------------------------------------------------ living state */
enum { MOVE_WAIT, MOVE_TO, MOVE_STRAFE, MOVE_JUMPING };
typedef struct { int action; double x, y, z, speed; float forward, strafe; } MoveHelper;
typedef struct { float dyaw, dpitch; int looking; double x, y, z; } LookHelper;

void living_equipment_change_check(Entity *e);   /* Forge's LivingEquipmentChangeEvent (entity_living.c) */
typedef struct Living {
    Attr attr[ATTR_COUNT];
    Effect effects[MAX_EFFECTS]; int effect_count; int potions_dirty; int potion_color; int potion_ambient;
    ItemStack hands[2], armor[4];
    ItemStack *equip_seen;        /* Forge's LivingEquipmentChangeEvent: the six slots as last seen (mods agent; NULL
                                   * until a listener wants them) */
    float hand_drop[2], armor_drop[4];
    float absorption_amount;
    int max_hurt_resistant_time;
    float last_damage;
    int idle_time, dead, score_value, ticks_since_last_swing;
    Entity *attacking_player, *revenge_target, *last_attacked;
    int revenge_timer, last_attacked_time;
    int arrow_count, arrow_hit_timer;
    int active_hand;           /* HAND_STATES: -1 none */
    unsigned active_uid;       /* activeItemStack by identity (ItemStack.uid of the held stack), 0 = ItemStack.EMPTY */
    int item_in_use_count;
    float moved_distance, prev_moved_distance, on_ground_speed_factor, prev_on_ground_speed_factor;
    int64_t last_damage_stamp; int last_damage_type;
    int fall_flying;           /* EntityLivingBase flag 7 (elytra) */
    int ticks_elytra_flying;
    int was_fall_flying;       /* EntityPlayerSP.wasFallFlying (the local player: starts an ElytraSound) */
    /* EntityLiving */
    int is_mob;                /* has AI (EntityLiving) */
    int no_ai, left_handed, can_pick_up_loot, persistence_required, experience_value, living_sound_time;
    Entity *attack_target;
    char death_loot_table[96]; int64_t death_loot_seed;
    AITask *tasks; int task_count, task_cap, task_tick, tasks_disabled;
    AITask *ttasks; int ttask_count, ttask_cap, ttask_tick, ttasks_disabled;
    MoveHelper move; LookHelper look; int jump_flag;
    int body_rot_counter; float body_prev_head;
    Navigator nav;
    Entity *seen[16]; int seen_count; Entity *unseen[16]; int unseen_count;
    float path_priority[PNT_COUNT]; uint32_t path_priority_set;
    int home_x, home_y, home_z; float max_home_distance;
    int leashed; Nbt *leash_nbt; Entity *leash_holder;   /* leash.c */
    int prev_block[3];         /* EntityLivingBase.prevBlockpos (frost walker) */
    Nbt *shoulder[2];          /* EntityPlayer ShoulderEntityLeft / Right (players only; empty = NULL) */
    /* EntityAgeable / EntityAnimal / EntityTameable */
    int growing_age, forced_age, forced_age_timer; float age_width, age_height;
    int in_love; int64_t love_most, love_least; int has_love_cause;
    int tamed, sitting, ai_sit_flag; int64_t owner_most, owner_least; int has_owner;
    int swinging_arms;
    int custom_move;           /* set by types whose move helper is custom (fly helper etc.) */
    struct CombatTracker *combat;   /* combat.c (lazily allocated), freed with the entity */
    /* EntityPlayer.cooldownTracker (combat.c): item id -> [create, expire) in tracker ticks */
    struct { int item, create, expire; } cooldowns[8]; int cooldown_count, cooldown_ticks;
} Living;

/* per-type virtual methods; any NULL member falls back to the generic behaviour for the type's flags */
struct EntityVT {
    /* Entity */
    void  (*construct)(Entity *e);                                   /* constructor + attributes + AI */
    void  (*tick)(Entity *e);                                        /* onUpdate */
    void  (*read_nbt)(Entity *e, const Nbt *t);                      /* type-specific part of readEntityFromNBT */
    void  (*write_nbt)(Entity *e, Nbt *t);                           /* type-specific part of writeEntityToNBT */
    int   (*attack_from)(Entity *e, const DamageSource *s, float amount);
    int   (*process_interact)(Entity *e, Entity *player, int hand);
    /* applyPlayerInteraction (CPacketUseEntity INTERACT_AT; hit relative to the entity's position): 1 SUCCESS, 0 PASS */
    int   (*apply_player_interaction)(Entity *e, Entity *player, Vec3d hit, int hand);
    void  (*collide_with_player)(Entity *e, Entity *player);
    int   (*can_be_collided_with)(const Entity *e);
    int   (*can_be_pushed)(const Entity *e);
    int   (*collision_box_vs)(Entity *e, Entity *other, AABB *out);  /* getCollisionBox(entity) */
    int   (*solid_box)(Entity *e, AABB *out);                        /* getCollisionBoundingBox */
    void  (*fall)(Entity *e, float dist, float mult);
    float (*eye_height)(const Entity *e);
    int   (*is_invulnerable_to)(Entity *e, const DamageSource *s);
    void  (*apply_collision)(Entity *e, Entity *other);             /* applyEntityCollision */
    /* audit: EntityLivingBase.collideWithEntity override hook, called by collideWithNearbyEntities for each pushable
     * neighbour before the default other.applyEntityCollision(e) (EntityIronGolem) */
    void  (*collide_with_entity)(Entity *e, Entity *other);
    /* audit: collideWithEntity / collideWithNearbyEntities overrides that do nothing: return 1 to skip pushing `other`
     * (EntityParrot: players); called first with other == NULL, return 1 = no collideWithNearbyEntities at all (bat) */
    int   (*skip_collide_with)(Entity *e, Entity *other);
    double (*mounted_y_offset)(Entity *e);
    double (*y_offset)(Entity *e);
    void  (*update_passenger)(Entity *e, Entity *passenger);
    int   (*can_fit_passenger)(Entity *e, Entity *passenger);
    Entity *(*controlling_passenger)(Entity *e);
    void  (*on_struck_by_lightning)(Entity *e, Entity *bolt);
    void  (*on_kill_entity)(Entity *e, Entity *victim);
    int   (*hit_by_entity)(Entity *e, Entity *attacker);             /* 1 cancels a player attack */
    int   (*can_be_attacked_with_item)(const Entity *e);
    void  (*set_dead)(Entity *e);
    void  (*free_data)(Entity *e);
    void  (*forget)(Entity *e, Entity *gone);                        /* clear pointers to a removed entity */
    int   (*get_int)(const Entity *e, const char *key, int *out);   /* 1 if handled */
    int   (*get_float)(const Entity *e, const char *key, float *out);
    const char *(*get_string)(const Entity *e, const char *key);
    const ItemStack *(*display_item)(const Entity *e);
    /* client-side state setters (multiplayer EntityDataManager entries, entity_net.c): same keys as get_int /
     * get_float (see entity.h) plus a few write-only ones; return 1 if handled. set_stack takes ownership on 1. */
    int   (*set_int)(Entity *e, const char *key, int value);
    int   (*set_float)(Entity *e, const char *key, float value);
    int   (*set_stack)(Entity *e, const char *key, ItemStack stack);
    /* the client half of onUpdate / onLivingUpdate: what vanilla's own tick does on a remote world (World.isRemote),
     * mostly the animation state the renderer reads. entity_net_tick_remote runs it on the client's copy as part of
     * the generic client update: for a living entity where EntityLivingBase.onLivingUpdate returns (after the
     * interpolation and limb swing, before the body yaw), for anything else before the client motion. NULL = none. */
    void  (*client_tick)(Entity *e);
    /* EntityLivingBase */
    void  (*living_update)(Entity *e);                               /* onLivingUpdate */
    void  (*update_ai_tasks)(Entity *e);                             /* updateAITasks (after navigation) */
    void  (*on_death)(Entity *e, const DamageSource *s);
    void  (*on_death_update)(Entity *e);
    void  (*drop_loot)(Entity *e, int recently_hit, int looting, const DamageSource *s);
    void  (*drop_few_items)(Entity *e, int recently_hit, int looting);
    void  (*drop_equipment)(Entity *e, int recently_hit, int looting);
    const char *(*loot_table)(Entity *e);
    int   (*experience)(Entity *e, Entity *player);
    const char *(*ambient_sound)(Entity *e);
    const char *(*hurt_sound)(Entity *e, const DamageSource *s);
    const char *(*death_sound)(Entity *e);
    void  (*step_sound)(Entity *e, int x, int y, int z, BState s);
    float (*sound_volume)(Entity *e);
    float (*sound_pitch)(Entity *e);
    int   (*talk_interval)(Entity *e);
    int   (*can_despawn)(Entity *e);
    int   (*can_spawn_here)(Entity *e);
    int   (*is_not_colliding)(Entity *e);
    int   (*max_spawned_in_chunk)(Entity *e);
    float (*block_path_weight)(Entity *e, int x, int y, int z);
    void  (*on_initial_spawn)(Entity *e, float clamped_difficulty);
    int   (*attack_entity_as_mob)(Entity *e, Entity *target);
    void  (*ranged_attack)(Entity *e, Entity *target, float factor);
    void  (*knock_back)(Entity *e, Entity *src, float strength, double dx, double dz);
    int   (*creature_attribute)(const Entity *e);
    int   (*can_breathe_underwater)(Entity *e);
    int   (*is_child)(const Entity *e);
    void  (*jump)(Entity *e);
    float (*jump_motion)(Entity *e);
    void  (*travel)(Entity *e, float strafe, float vertical, float forward);
    int   (*is_potion_applicable)(Entity *e, int potion);
    int   (*vertical_face_speed)(Entity *e);
    int   (*horizontal_face_speed)(Entity *e);
    int   (*can_attack)(Entity *e, Entity *target);                  /* canAttackClass */
    int   (*is_on_same_team)(Entity *e, Entity *other);
    void  (*set_attack_target)(Entity *e, Entity *target);
    void  (*set_revenge_target)(Entity *e, Entity *target);
    int   (*can_equip_item)(Entity *e, const ItemStack *s);
    int   (*is_movement_blocked)(Entity *e);
    int   (*max_fall_height)(Entity *e);
    void  (*handle_jump_water)(Entity *e);
    float (*water_slow_down)(Entity *e);
    void  (*move_helper)(Entity *e);                                 /* custom EntityMoveHelper.onUpdateMoveHelper */
    void  (*look_helper)(Entity *e);
    void  (*jump_helper)(Entity *e);                                 /* EntityJumpHelper.doJump override */
    void  (*body_helper)(Entity *e);
    int   (*can_be_leashed)(Entity *e, Entity *player);
    void  (*update_equipment_from_item)(Entity *e, Entity *item);    /* updateEquipmentIfNeeded */
    /* setItemStackToSlot override, called by living_set_slot after the stack is stored (AbstractSkeleton's combat
     * task switch, EntityArmorStand's equip sound) */
    void  (*on_set_slot)(Entity *e, int slot, const ItemStack *st);
    /* Entity.replaceItemInInventory (/replaceitem entity slot numbers): 1 = stored (ownership of *st taken), 0 = refused;
     * NULL = the EntityLiving default (hand 98 / 99 and armour 100..103) for living entities, refused otherwise */
    int   (*replace_item)(Entity *e, int slot, ItemStack *st);
    void  (*swing_progress)(Entity *e);                              /* updateArmSwingProgress override */
    int   (*arm_swing_end)(Entity *e);
    /* EntityAgeable / EntityAnimal / EntityTameable */
    Entity *(*create_child)(Entity *e, Entity *mate);
    int   (*is_breeding_item)(Entity *e, const ItemStack *s);
    int   (*can_mate_with)(Entity *e, Entity *other);
    void  (*on_growing_adult)(Entity *e);
    void  (*set_scale_for_age)(Entity *e, int child);
    int   (*should_attack_entity)(Entity *e, Entity *target, Entity *owner);
    void  (*eat_grass_bonus)(Entity *e);
    void  (*setup_tamed_ai)(Entity *e);
    int   nav_kind;                                                  /* NAV_* */
    /* Entity.getParts (IEntityMultiPart): the MultiPartEntityPart entities, which are in no world list, are not
     * ticked, saved or tracked on their own, take the ids after their parent's and are found by id and by the
     * entity-excluding box queries (world_entities_in_aabb_parts); NULL / 0 for every other entity */
    int   (*parts)(Entity *e, Entity ***out);
    /* [bodies] a body of several boxes (mod_lua_body.c): every box of it that meets area into out, in place of the one
     * solid_box (which it also has, for the list's count of solid entities); and where a passenger is put as it gets
     * off (after the default placement); NULL for every vanilla type */
    void  (*solid_boxes)(Entity *e, AABB area, BoxList *out);
    void  (*dismount_at)(Entity *e, Entity *passenger);
};

int   entity_parts(Entity *e, Entity ***out);                          /* Entity.getParts: count, 0 for none */
/* World.getEntitiesWithinAABBExcludingEntity / getEntitiesInAABBexcluding: world_entities_in_aabb plus the parts of
 * every entity whose own box meets `box` (Chunk.getEntitiesWithinAABBForEntity), each part tested on its own box */
int   world_entities_in_aabb_parts(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **out, int max);
void  entity_chunk_refile(World *w, Entity *e);   /* World.updateEntityWithOptionalForce's chunk / section step */
Entity *entity_part_parent(const Entity *e);   /* dragon_fight.c: MultiPartEntityPart.parent, NULL for others */

/* dispatch with defaults (entity_types.c resolves NULL members once) */
const EntityVT *entity_vt(const Entity *e);

Living *entity_living(Entity *e);                /* creates the Living block for players */
static inline Living *LV(const Entity *e) { return e->lv; }
#define DATA(e, T) ((T *)(e)->data)

/* class members several mob files share (each file that uses one gets its own copy, as the vtables take the address) */
static inline Entity *entity_first_passenger(Entity *e) { return e->passenger_count ? e->passengers[0] : NULL; }
static inline void entity_no_fall(Entity *e, float dist, float mult) { (void)e; (void)dist; (void)mult; }
static inline int living_undead_attribute(const Entity *e) { (void)e; return CREATURE_UNDEAD; }
/* if (!player.capabilities.isCreativeMode) stack.shrink(1) */
static inline void stack_shrink_unless_creative(Entity *player, ItemStack *st) {
    if (entity_is_creative(player)) return;
    st->count--;
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
}

/* ------------------------------------------------------------------ living core (entity_living.c) */
void  living_construct(Entity *e);               /* EntityLivingBase + EntityLiving base constructor */
void  living_construct_player(Entity *e);
void  living_tick(Entity *e);                    /* EntityLiving.onUpdate (full) */
void  living_update_body(Entity *e);             /* EntityLivingBase.onUpdate's tail: the body yaw (updateDistance) */
void  living_base_update(Entity *e);             /* EntityLivingBase.onEntityUpdate (+ Entity.onEntityUpdate) */
void  living_on_living_update(Entity *e);        /* EntityLiving.onLivingUpdate chain for the type's flags */
void  living_on_living_update_base(Entity *e);   /* EntityLivingBase.onLivingUpdate only */
void  living_update_entity_action_state(Entity *e);
/* World.getEntitiesWithinAABB(..., predicate) with no limit on the answer: the matches go into local when n is
 * enough, else into a heap array the caller frees (when the result is not local). The query is made without the
 * filter, which then runs once per entity. */
Entity **living_query_all(World *w, Entity *except, AABB box, int (*filter)(Entity *, void *), void *ctx, Entity **local,
                          int n, int *count);  /* EntityLiving.updateEntityActionState */
int   living_attack_from(Entity *e, const DamageSource *s, float amount);  /* EntityLivingBase.attackEntityFrom */
void  living_on_death(Entity *e, const DamageSource *s);
void  living_on_death_update(Entity *e);
void  living_drop_loot(Entity *e, int recently_hit, int looting, const DamageSource *s);
void  living_drop_equipment(Entity *e, int recently_hit, int looting);
void  living_knock_back(Entity *e, Entity *src, float strength, double dx, double dz);
int   living_attack_entity_as_mob(Entity *e, Entity *target);   /* EntityMob.attackEntityAsMob */
void  living_set_health(Entity *e, float h);
void  living_heal(Entity *e, float amount);
void  living_swing_arm(Entity *e, int hand);
void  living_update_arm_swing(Entity *e);
void  living_jump(Entity *e);
void  living_travel(Entity *e, float strafe, float vertical, float forward);
/* EnchantmentFrostWalker.freezeNearby, called once per block the entity walks into */
#define ENCH_FROST_WALKER_ID 9
void  living_frost_walk(Entity *e, int bx, int by, int bz);
/* elytra (entity_living.c): flag 7 + ItemElytra wear; the travel branch itself is in entity_travel */
int   elytra_is_usable(const ItemStack *s);
int   living_is_elytra_flying(const Entity *e);
void  living_update_elytra(Entity *e);
void  living_elytra_sound_tick(Entity *e);   /* audit: ElytraSound for the local player */
int   living_try_start_elytra(Entity *e);
void  living_stop_elytra(Entity *e);
void  living_travel_flying(Entity *e, float strafe, float vertical, float forward);   /* EntityFlying.travel */
int   living_total_armor(Entity *e);
ItemStack *living_slot(Entity *e, int slot);     /* EQ_* (players map to their inventory) */
void  living_set_slot(Entity *e, int slot, ItemStack st);  /* takes ownership; setItemStackToSlot incl. on_set_slot */
int   living_replace_item_default(Entity *e, int slot, ItemStack *st);   /* EntityLiving.replaceItemInInventory */
int   living_slot_for_item(const ItemStack *s);  /* EntityLiving.getSlotForItemStack */
void  living_set_equipment_based_on_difficulty(Entity *e, float clamped);
void  living_set_enchantment_based_on_difficulty(Entity *e, float clamped);
void  living_on_initial_spawn(Entity *e, float clamped);   /* EntityLiving.onInitialSpawn */
void  living_random_uuid(int64_t *most, int64_t *least);   /* a fresh modifier UUID (never from the entity's Random) */
void  combat_track_damage(Entity *e, const DamageSource *s, float health, float amount);   /* CombatTracker.trackDamage */
void  combat_tracker_tick(Entity *e);                       /* CombatTracker.reset every 20 ticks */
void  combat_on_death(Entity *e);                           /* snapshot the death message, tamed-pet owner chat */
void  player_disable_shield(Entity *player, int forced);    /* EntityPlayer.disableShield */
/* Adventure mode. player_can_destroy_block: PlayerControllerMP.clickBlock / onPlayerDestroyBlock gate (spectators never,
 * adventure only with a main-hand CanDestroy match). player_can_edit: EntityPlayer.canPlayerEdit(pos, facing, stack) -
 * pos is where the block goes, facing the clicked face; true when allowEdit or CanPlaceOn lists the support block. */
int   player_can_destroy_block(Entity *player, int x, int y, int z);
int   player_can_edit(Entity *player, int x, int y, int z, int face, const ItemStack *st);
int   player_stack_can_destroy(const ItemStack *st, const Block *b);      /* ItemStack.canDestroy */
int   player_stack_can_place_on(const ItemStack *st, const Block *b);     /* ItemStack.canPlaceOn */
void  living_set_attack_target(Entity *e, Entity *target);
Entity *living_attack_target(const Entity *e);
void  living_set_revenge_target(Entity *e, Entity *target);
void  living_set_last_attacked(Entity *e, Entity *target);
void  living_face_entity(Entity *e, Entity *target, float max_yaw, float max_pitch);
void  living_look_at_entity(Entity *e, Entity *target, float dyaw, float dpitch);  /* lookHelper.setLookPositionWithEntity */
void  living_look_at(Entity *e, double x, double y, double z, float dyaw, float dpitch);
void  living_move_to(Entity *e, double x, double y, double z, double speed);        /* moveHelper.setMoveTo */
void  living_strafe(Entity *e, float forward, float strafe);
void  living_set_jumping(Entity *e);                                                /* jumpHelper.setJumping */
/* VT default implementations (for overriding VTs that want to call the base) */
void living_fall_default(Entity *e, float dist, float mult);
float living_block_path_weight_default(Entity *e, int x, int y, int z);
int living_can_spawn_here_default(Entity *e);
int living_is_not_colliding_default(Entity *e);
int living_can_despawn_default(Entity *e);
int living_experience_default(Entity *e, Entity *player);
const char *living_hurt_sound_default(Entity *e, const DamageSource *s);
const char *living_death_sound_default(Entity *e);
int living_talk_interval_default(Entity *e);
int living_creature_attribute_default(const Entity *e);
int living_can_attack_default(Entity *e, Entity *target);
int living_is_on_same_team_default(Entity *e, Entity *other);
int living_can_be_collided_default(const Entity *e);
int living_can_be_pushed_default(const Entity *e);
int animal_is_breeding_item_default(Entity *e, const ItemStack *s);
int animal_can_mate_with_default(Entity *e, Entity *other);
void living_set_scale_for_age_default(Entity *e, int child);
int living_process_interact_default(Entity *e, Entity *player, int hand);
float living_sound_volume_default(Entity *e);
int living_max_spawned_default(Entity *e);
int living_max_fall_height_default(Entity *e);
int living_is_potion_applicable_default(Entity *e, int potion);
int living_should_attack_default(Entity *e, Entity *target, Entity *owner);
void living_update_equipment_default(Entity *e, Entity *item);
void living_look_helper_default(Entity *e);
void living_body_helper_default(Entity *e);
void  living_move_helper_default(Entity *e);
void  living_fly_move_helper(Entity *e);           /* EntityFlyHelper */
int   living_can_see(Entity *e, Entity *other);    /* EntitySenses.canSee */
int   living_is_within_home(Entity *e, int x, int y, int z);
int   living_has_home(Entity *e);
void  living_set_home(Entity *e, int x, int y, int z, int dist);
void  living_write_nbt(Entity *e, Nbt *t);
void  living_read_nbt(Entity *e, const Nbt *t);
void  living_play_living_sound(Entity *e);
void  living_play_hurt_sound(Entity *e, const DamageSource *s);
float living_sound_pitch(Entity *e);
int   living_sound_category(const Entity *e);
void  living_set_active_hand(Entity *e, int hand);
void  living_reset_active_hand(Entity *e);
void  living_update_active_hand(Entity *e);              /* EntityLivingBase.updateActiveHand, both sides */
ItemStack *living_active_stack(Entity *e);               /* getActiveItemStack: NULL for ItemStack.EMPTY */
int   living_item_in_use_max_count(Entity *e);
void  living_enable_persistence(Entity *e);
int   living_is_undead(const Entity *e);
float difficulty_clamped_at(World *w, int x, int y, int z);      /* DifficultyInstance.getClampedAdditionalDifficulty */
float difficulty_additional_at(World *w, int x, int y, int z);   /* getAdditionalDifficulty */
int   world_is_daytime(World *w);
int   world_can_see_sky_at(World *w, int x, int y, int z);
float world_light_brightness(World *w, int x, int y, int z);    /* getLightBrightness */
int   world_light_from_neighbors(World *w, int x, int y, int z);
int   living_is_valid_light_level(Entity *e);                     /* EntityMob.isValidLightLevel */
int   world_contains_any_liquid(World *w, AABB bb);
/* World.checkNoEntityCollision(box, except): 1 if no live entity that preventEntitySpawning intersects (glue.c) */
int   world_check_no_entity_collision(World *w, AABB box, Entity *except);
/* ageable */
void  ageable_set_growing_age(Entity *e, int age);
int   ageable_growing_age(const Entity *e);
void  ageable_age_up(Entity *e, int seconds, int forced);
void  ageable_set_size(Entity *e, float w, float h);   /* EntityAgeable.setSize */
void  animal_set_in_love(Entity *e, Entity *player);
int   animal_is_in_love(const Entity *e);
void  animal_consume_item(Entity *player, ItemStack *s);
int   animal_process_interact(Entity *e, Entity *player, int hand);  /* EntityAnimal/Ageable processInteract */
Entity *tameable_owner(Entity *e);
void  tameable_set_tamed_by(Entity *e, Entity *player);
void  tameable_play_tame_effect(Entity *e, int success);

/* ------------------------------------------------------------------ combat / damage (combat.c) */
DamageSource ds_generic(int type);
DamageSource ds_mob(Entity *mob);
DamageSource ds_player(Entity *player);
DamageSource ds_arrow(Entity *arrow, Entity *shooter);
DamageSource ds_thrown(Entity *projectile, Entity *thrower);
DamageSource ds_fireball(Entity *fireball, Entity *shooter);
DamageSource ds_indirect_magic(Entity *immediate, Entity *source);
DamageSource ds_explosion(Entity *exploder);
float combat_damage_after_absorb(float damage, float armor, float toughness);
float combat_damage_after_magic_absorb(float damage, float modifiers);
int   ench_max_level_held(Entity *e, int id);        /* mainhand (+ offhand for applicable enchantments) */
int   ench_protection_modifier(Entity *e, const DamageSource *s);
float ench_modifier_for_creature(const ItemStack *s, int creature_attribute);
int   ench_fire_time(Entity *e, int ticks);
double ench_blast_reduction(Entity *e, double amount);
void  combat_apply_thorns(Entity *victim, Entity *attacker);
int   ds_is_fire(const DamageSource *s);
int   ds_is_creative_player(const DamageSource *s);                  /* DamageSource.isCreativePlayer */
int   entity_invulnerable_to(const Entity *e, const DamageSource *s); /* Entity.isEntityInvulnerable */
void  entity_add_exhaustion(Entity *e, float f);
void  xp_orb_tick_pickup(Entity *orb, Entity *player);

/* ------------------------------------------------------------------ potion.c */
void  potion_tick_effects(Entity *e);           /* updatePotionEffects */
void  potion_on_new(Entity *e, Effect *ef);
void  potion_apply_instant(Entity *target, int potion, int amplifier, Entity *immediate, Entity *source, double factor);
int   potion_color_of(const Effect *list, int n);
int   potion_type_effects(const char *name, PotionSpec *out, int max);
const char *potion_type_canonical(const char *name, char *out, size_t n);   /* PotionType registry name, "minecraft:empty" if none */
void  potion_splash(Entity *potion_entity, const ItemStack *stack, Entity *hit, int lingering);

/* ------------------------------------------------------------------ loot.c */
typedef struct LootCtx { Entity *looted; Entity *killer; Entity *killer_player; float luck; int looting; } LootCtx;
/* LootTable.generateLootForPools; returns number of stacks written to out (caller frees stacks) */
int   loot_generate(const char *table, JRandom *rand, const LootCtx *ctx, ItemStack *out, int max);
int   loot_table_loads(const char *name);   /* the table loads as a table (not the empty one) */
/* [luasys] Forge's LootFunctionManager.registerFunction / LootConditionManager.registerCondition: a function or a
 * condition of a mod's own, by its name outside the minecraft namespace (loot.c asks; NULL without mods). validate 1:
 * whether the name is one and its JSON deserializes (the table is valid); 0: apply it / test it. */
struct JVal;
extern int (*g_loot_mod_function_hook)(const char *name, const struct JVal *f, ItemStack *st, JRandom *rand,
                                       const LootCtx *ctx, int validate);
extern int (*g_loot_mod_condition_hook)(const char *name, const struct JVal *c, JRandom *rand, const LootCtx *ctx,
                                        int validate);

/* ------------------------------------------------------------------ entity.c internals */
Nbt  *nbt_list(const char *name, TagType t);
Nbt  *nbt_double_list(const char *name, double a, double b, double c);
Nbt  *nbt_float_list(const char *name, float a, float b);
void  nbt_set_uuid(Nbt *c, const char *prefix, int64_t most, int64_t least);   /* <prefix>Most / <prefix>Least */
int   nbt_get_uuid(const Nbt *c, const char *prefix, int64_t *most, int64_t *least);
/* EnchantmentHelper.applyArthropodEnchantments(user, target) (combat.c): bane of arthropods and the mods' own */
void  combat_apply_arthropod(Entity *user, Entity *target);
void  entity_random_uuid(Entity *e);
void  entity_base_update(Entity *e);            /* Entity.onEntityUpdate */
int   entity_is_in_opaque_block(Entity *e);
int   entity_push_out_of_blocks(Entity *e, double x, double y, double z);
int   entity_is_offset_position_in_liquid(Entity *e, double x, double y, double z);
int   entity_is_inside_of_material(Entity *e, const Material *m);
void  entity_do_block_collisions(Entity *e);
void  entity_apply_entity_collision(Entity *e, Entity *other);         /* Entity.applyEntityCollision */
void  entity_update_passenger_default(Entity *vehicle, Entity *passenger);
int   entity_is_passenger_of(const Entity *e, const Entity *vehicle);
Entity *entity_lowest_riding(Entity *e);
int   entity_is_riding_same(Entity *a, Entity *b);
int   entity_is_being_ridden(const Entity *e);
void  entity_set_rotation(Entity *e, float yaw, float pitch);
void  entity_set_render_yaw_offset(Entity *e, float f);            /* Entity.setRenderYawOffset (+ overrides) */
void  entity_do_water_splash(Entity *e);                             /* Entity.doWaterSplashEffect */
void  entity_create_running_particles(Entity *e);                    /* Entity.createRunningParticles */
void  living_client_air_update(Entity *e);       /* EntityLivingBase.onEntityUpdate's air and bubbles, client copy */
void  ageable_client_update(Entity *e);          /* EntityAgeable / EntityAnimal.onLivingUpdate, client copy */
void  living_death_poof(Entity *e);              /* EntityLivingBase.onDeathUpdate's twenty puffs at deathTime 20 */
void  ender_eye_trail(Entity *e);                /* EntityEnderEye.onUpdate's bubbles / portal particle (mobs_misc.c) */
void  throwable_client_impact(Entity *e);        /* EntityThrowable's ray trace + the pearl's particles, client (projectiles.c) */
void  entity_update_item_use(Entity *e, const ItemStack *st, int particles);   /* EntityLivingBase.updateItemUse (item_use.c) */
/* WorldServer.spawnParticle's sender (server_send.c), behind world_server_particles (entity.h) */
extern void (*g_server_particles_hook)(World *w, Entity *only, int type, int long_distance, double x, double y, double z,
                                       int count, double dx, double dy, double dz, double speed, int param);
void  entity_forget_references(World *w, Entity *gone);
struct Player *entity_player(Entity *e);
int   entity_can_be_collided_with(const Entity *e);
int   entity_can_be_pushed(const Entity *e);
Entity *entity_create_by_name(World *w, const char *name);
void  entity_after_spawn_init(Entity *e);       /* called by entity_summon after positioning (onInitialSpawn) */
/* IEntityLivingData: the object onInitialSpawn receives and returns. WorldEntitySpawner keeps one per pack (kind
 * SGD_NONE = null at the start) and passes it to every mob of the pack; every other caller passes null. Only the
 * mob classes that define a GroupData read or fill it (zombie child flag, spider effect, horse / llama variant,
 * polar bear madeParent, rabbit type); a kind that does not match the mob is vanilla's failed instanceof. */
enum { SGD_NONE, SGD_ZOMBIE, SGD_SPIDER, SGD_HORSE, SGD_LLAMA, SGD_POLAR_BEAR, SGD_RABBIT };
typedef struct SpawnGroupData { int kind; int value; } SpawnGroupData;
void  entity_after_spawn_init_group(Entity *e, SpawnGroupData *g);   /* onInitialSpawn(difficulty, g) */
SpawnGroupData *entity_spawn_group(void);      /* g of the onInitialSpawn running now (NULL = null data) */
int   entity_is_entity_mob(const Entity *e);    /* instanceof EntityMob (IMob minus slimes, ghast, shulker, dragon) */
typedef struct TntData { int placer_id; } TntData;   /* EntityTNTPrimed.tntPlacedBy (by id) */
Entity *world_player_by_uuid(World *w, int64_t most, int64_t least);
Entity *world_entity_by_uuid(World *w, int64_t most, int64_t least);
void  world_set_entity_state(Entity *e, int state);                    /* World.setEntityState client effects */
extern ItemStack g_entity_empty_stack;

/* generic vt defaults (entity_types.c / entity_living.c) */
void  entity_generic_tick(Entity *e);
int   entity_generic_attack_from(Entity *e, const DamageSource *s, float amount);

/* mob type tables: each mobs file registers its types */
typedef struct EntityTypeDef { EntityType type; } EntityTypeDef;
void  mobs_passive_register(void (*reg)(const EntityType *t));
void  mobs_hostile_register(void (*reg)(const EntityType *t));
void  mobs_misc_register(void (*reg)(const EntityType *t));
void  projectiles_register(void (*reg)(const EntityType *t));

/* shared between mob files */
void  zombie_convert_villager(Entity *villager, Entity *zombie);        /* villager killed by zombie */
void  villager_set_profession(Entity *e, int profession);
void  villager_set_looking_for_home(Entity *e);   /* audit: EntityVillager.setLookingForHome (zombie villager cure) */
Entity *projectile_shoot_arrow(Entity *shooter, Entity *target, float velocity_factor, int kind);  /* kind 0 normal 1 tipped(slowness stray) 2 spectral */
Entity *arrow_create(World *w, Entity *shooter, int kind);                /* 0 arrow 1 tipped 2 spectral */
void  arrow_set_from_item(Entity *arrow, const ItemStack *st);
void  projectile_shoot(Entity *p, double x, double y, double z, float velocity, float inaccuracy);  /* IProjectile.shoot */
void  projectile_shoot_from(Entity *p, Entity *shooter, float pitch, float yaw, float pitch_offset, float velocity, float inaccuracy);
Entity *throwable_create(World *w, const char *name, Entity *thrower);
Entity *projectile_thrower(Entity *p);                                    /* shooter / thrower / owner, NULL if gone */
int   projectile_fireball_acceleration(Entity *e, double out[3]);        /* EntityFireball.accelerationX/Y/Z; 0: not one */
void  projectile_fireball_set_acceleration(Entity *e, double ax, double ay, double az);   /* the client's constructor */
void  projectile_fireball_client_tick(Entity *e);                        /* EntityFireball.onUpdate on a WorldClient */
int   spawner_can_creature_type_spawn_at(int placement, World *w, int x, int y, int z);  /* 0 ground 1 water 2 air */
/* IChunkGenerator.getPossibleCreatures: the spawn list at a position, structures (swamp hut / ocean monument /
 * nether fortress) overriding the biome's. Returns the number of entries written. */
int   spawner_possible_creatures(World *w, int cat, int x, int y, int z, const char **names, int *weights, int max);
/* [forgegui] the same after WorldEvent.PotentialSpawns (the Forge layer's, then the Lua mods'), with each entry's orig */
int   spawner_potential_spawns(World *w, int cat, int x, int y, int z, const char **names, int *weights, int *origs, int max);
int   world_sea_level(World *w);                 /* World.getSeaLevel (spawner.c) */

/* ------------------------------------------------------------------ MobSpawnerBaseLogic (spawner.c)
 * Shared between TileEntityMobSpawner and EntityMinecartMobSpawner: mob_spawner_read / _write use vanilla's own tag
 * names ("Delay", "SpawnData", "SpawnPotentials", "MinSpawnDelay", ...) directly on the owner's compound. */
typedef struct MobSpawnerLogic {
    int spawn_delay, min_delay, max_delay, spawn_count, max_nearby, activating_range, spawn_range;
    int spawn_weight;              /* weight of the current spawnData (WeightedSpawnerEntity.itemWeight) */
    Nbt *spawn_data;               /* "SpawnData" compound (owned) */
    Nbt *potentials;               /* "SpawnPotentials" list (owned) or NULL */
    double mob_rot, prev_mob_rot;  /* client: mobRotation / prevMobRotation */
    struct Entity *owner;          /* the spawner minecart (broadcastEvent(1) = its entity state 1), NULL for a block */
} MobSpawnerLogic;
void mob_spawner_init(MobSpawnerLogic *s);
void mob_spawner_free(MobSpawnerLogic *s);
void mob_spawner_read(MobSpawnerLogic *s, const Nbt *t, World *w);
void mob_spawner_write(const MobSpawnerLogic *s, Nbt *t);
void mob_spawner_update(MobSpawnerLogic *s, World *w, int bx, int by, int bz);   /* updateSpawner (server side) */
void mob_spawner_client_update(MobSpawnerLogic *s, World *w, int bx, int by, int bz);   /* updateSpawner, isRemote */
void mob_spawner_set_delay_to_min(MobSpawnerLogic *s, World *w, int id);   /* setDelayToMin (entity state / event) */
int   entity_spawn_placement(const EntityType *t);

/* mob-specific hooks used by shared AI tasks (implemented in mobs_*.c) */
int   creeper_state(const Entity *e);
void  creeper_set_state(Entity *e, int s);
void  zombie_set_arms_raised(Entity *e, int raised);
int   golem_hold_rose_tick(const Entity *e);
void  golem_set_holding_rose(Entity *e, int holding);
void  wolf_set_begging(Entity *e, int begging);
Entity *villager_customer(Entity *e);
int   villager_is_playing(Entity *e);
void  villager_set_playing(Entity *e, int v);
int   villager_is_mating(Entity *e);
void  villager_set_mating(Entity *e, int v);
int   villager_willing_to_mate(Entity *e, int updating);
void  villager_set_willing(Entity *e, int v);
int   villager_has_farm_item(Entity *e);
int   villager_wants_more_food(Entity *e);
int   villager_can_abandon_items(Entity *e);
ItemStack *villager_inventory(Entity *e, int *count);
Entity *villager_create_child(Entity *e, Entity *mate);
int   horse_is_tame(Entity *e);
int   horse_temper(Entity *e);
int   horse_max_temper(Entity *e);
void  horse_set_tamed_by(Entity *e, Entity *player);
void  horse_increase_temper(Entity *e, int n);
void  horse_make_mad(Entity *e);
Entity *llama_caravan_head(Entity *e);
int   llama_in_caravan(Entity *e);
int   llama_has_trail(Entity *e);
void  llama_join_caravan(Entity *e, Entity *head);
void  llama_leave_caravan(Entity *e);
/* EntityPlayer shoulder entities (entity.c); index 0 = left, 1 = right */
int   player_add_shoulder_entity(Entity *player, Nbt *tag);      /* takes ownership; 0 if both shoulders are taken */
void  player_spawn_shoulder_entities(Entity *player);            /* drops both back into the world */
void  player_tick_shoulder_entities(Entity *player);             /* ambient sounds + the automatic dismount rules */
int   parrot_can_sit_on_shoulder(Entity *e);
int   parrot_set_on_shoulder(Entity *e, Entity *player);

/* ------------------------------------------------------------------ leashes (leash.c)
 * EntityLiving leash state + EntityCreature.updateLeashedState physics + ItemLead. */
int   leash_is_leashed(const Entity *e);
Entity *leash_get_holder(const Entity *e);
void  leash_set_holder(Entity *e, Entity *holder, int send);        /* EntityLiving.setLeashHolder */
void  leash_clear(Entity *e, int send, int drop_lead);              /* EntityLiving.clearLeashed */
int   leash_can_be_leashed_to(Entity *e, Entity *player);           /* canBeLeashedTo (incl. !getLeashed()) */
void  leash_update_state(Entity *e);                                /* per-tick, called from living_tick */
Nbt  *leash_write_nbt(Entity *e);                                   /* the "Leash" compound, or NULL */
/* EntityLiving.processInitialInteract leash part: unleash from / leash to the player. 1 = handled. */
int   leash_process_interact(Entity *target, Entity *player, int hand);
/* EntityLeashKnot (an EntityHanging in mobs_misc.c) */
Entity *leash_knot_at(World *w, int x, int y, int z);               /* getKnotForPosition */
/* audit: the client's MovingSounds (ITickableSound, repeat with repeatDelay 0), mobs_misc.c. Each is played where
 * vanilla constructs and plays it, from its constructor's fields; the sound engine then runs its update() every
 * tick (SoundManager.updateAllSounds) until it is done or its source is gone. A client world only. */
void moving_sound_minecart(Entity *cart);                         /* WorldClient.spawnEntity: MovingSoundMinecart */
void moving_sound_minecart_riding(Entity *player, Entity *cart);  /* EntityPlayerSP.startRiding */
void moving_sound_elytra(Entity *player);                         /* EntityPlayerSP.notifyDataManagerChange */
void moving_sound_guardian(Entity *guardian);                     /* NetHandlerPlayClient.handleEntityStatus(21) */
Entity *leash_knot_create(World *w, int x, int y, int z);           /* createKnot (spawned + place sound) */
int   leash_knot_interact(Entity *knot, Entity *player);            /* EntityLeashKnot.processInitialInteract */
void  skeleton_horse_set_trap(Entity *e, int trap);
int   entity_is_over_water(Entity *e);
int   entity_material_acceleration(World *w, AABB bb, const Material *m, Entity *e);   /* World.handleMaterialAcceleration */
/* Entity.onEntityUpdate / handleWaterMovement with world.isRemote (entity_net.c): for the entities a client runs the
 * whole onUpdate of (items, experience orbs) */
void  entity_client_base_update(Entity *e);
void  entity_client_water_movement(Entity *e);

/* combat.c */
void combat_tracker_free(struct CombatTracker *t);

/* dimension.c */
void dimension_entity_in_portal(Entity *e, int x, int y, int z);

/* entity.c */
void entity_free_living(Entity *e);   /* attributes, modifiers, combat tracker, shoulder parrots */
const char *fall_sound(SoundTypeId t);
void entity_handle_falling(Entity *e, double dy, int on_ground);   /* EntityPlayerMP.handleFalling */
void entity_spawn_tnt_chain(World *w, double x, double y, double z, Entity *placer);
Entity *entity_tnt_placer(Entity *tnt);

/* glue.c */
RayHit player_ray_trace_liquid(Entity *e, int stop_on_liquid);   /* Item.rayTrace */

/* leash.c */
float leash_distance(const Entity *e, const Entity *h);
Vec3d leash_follow_offset(const Entity *e, const Entity *h, float f);

/* mobs_hostile.c */
void endermite_set_player_spawned(Entity *e, int v);

/* mobs_hostile2.c */
int guardian_has_targeted_entity(const Entity *e);
float guardian_attack_animation_scale(const Entity *e, float partial);
int shulker_try_teleport(Entity *e);
void shulker_client_set_attached(Entity *e, int present, int x, int y, int z);
void vex_setup(Entity *vex, Entity *owner, int bx, int by, int bz, int life);
Entity *evoker_fangs_create(World *w, double x, double y, double z, float yaw, int warmup, Entity *owner);
void wither_ignite(Entity *e);
void mobs_hostile2_register(void (*reg)(const EntityType *t));

/* mobs_misc.c */
void lightning_weather_tick_chunk(World *w, Chunk *c, int raining, int thundering);   /* thunder */
Entity *area_effect_cloud_create(World *w, double x, double y, double z);
void area_effect_cloud_setup(Entity *c, float radius, float radius_on_use, int wait, int duration, int radius_per_tick_mode);
void area_effect_cloud_add_effect(Entity *c, int potion, int duration, int amplifier, int ambient, int particles);
int area_effect_cloud_bottle_breath(World *w, Entity *player);
void area_effect_cloud_set_owner(Entity *c, Entity *owner, int particle);
Entity *area_effect_cloud_from_potion(Entity *pe, const ItemStack *st);
Entity *boat_create(World *w, double x, double y, double z, int type);
int minecart_loot_pending(Entity *e);   /* */   /* gui_enchant.h (pulling in gui.h is not wanted here) */
ItemStack *minecart_inventory(Entity *e, int *count);   /* EntityMinecartContainer's slots (addLoot first) */
void minecart_handle_status(Entity *e, int state);
int minecart_spectator_open(Entity *e, Entity *player);
int hanging_set_position(Entity *e, double x, double y, double z);
void hanging_broken_by_move(Entity *e);
void armor_stand_handle_status(Entity *e, int state);
void firework_status_explode(Entity *e);
Entity *firework_create(World *w, double x, double y, double z, const ItemStack *st);
void ender_eye_move_towards(Entity *e, int x, int y, int z);
int spawn_egg_right_click(World *w, Entity *player, ItemStack *stack);

/* mobs_passive.c */
void pig_set_saddled(Entity *e, int s);
int pig_boost(Entity *e);
void sheep_set_color(Entity *e, int color);
void sheep_handle_status(Entity *e, int state);
void chicken_set_jockey(Entity *e, int j);
void rabbit_on_set_move_to(Entity *e, double *speed);
void rabbit_handle_status(Entity *e, int state);
void wolf_handle_status(Entity *e, int state);

/* mobs_passive2.c */
void horse_set_jump_power(Entity *e, int n);   /* IJumpingMount.setJumpPower */
const char *parrot_mimic_key_at(int i);
void parrot_play_ambient_sound(World *w, Entity *entity);
void parrot_set_partying_near(World *w, int x, int y, int z, int playing);
void squid_handle_status(Entity *e, int state);
void mobs_passive2_register(void (*reg)(const EntityType *t));
ItemStack *horse_inventory(Entity *e, int *size, int *columns, int *flags);
void horse_inventory_changed(Entity *e, const ItemStack *old_armor_stack);
void villager_verify_selling_item(Entity *e, const ItemStack *st);

/* pathfinding.c */
PathNodeType nav_node_type_for_entity(Entity *e, int x, int y, int z);
void nav_on_block_update(World *w, int x, int y, int z, BState old, BState s);

/* projectiles.c */
void arrow_after_move(Entity *e);
void projectile_set_shooter(Entity *e, Entity *shooter);
void pearl_before_change_dimension(Entity *e, int dim);   /* EntityEnderPearl.changeDimension */
void arrow_handle_status(Entity *e, int state);
void thrown_set_item(Entity *p, ItemStack st);
void throwable_handle_status(Entity *e, int state);
Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);
void fireball_set_explosion_power(Entity *fb, int power);
void wither_skull_set_invulnerable(Entity *s, int v);
Entity *shulker_bullet_create(World *w, Entity *owner, Entity *target, int axis);
float fishing_hook_liquid_height(World *w, int x, int y, int z);
void fishing_hook_handle_status(Entity *e, int state);
int ender_eye_launch(World *w, Entity *player);

void spawner_order_chunks(World *w, int *xz, int n);   /* HashSet<ChunkPos> iteration order (spawner.c) */

#endif
