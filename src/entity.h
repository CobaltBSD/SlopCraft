/* entity.h - entities: net.minecraft.entity.Entity / EntityLivingBase / EntityLiving and the EntityList registry, plus
 * the world-facing entity API (spawning, chunk load/save, ray tracing, combat, interaction, accessors for rendering).
 *
 * Implementation files (all owned by the entity system):
 *   entity.c         Entity base physics (move/travel), entity list, items / falling blocks / TNT, chunk NBT IO,
 *                    world entity tick, queries, ray tracing, generic accessors
 *   entity_types.c   EntityList registry (legacy ids, names, sizes, egg colours, categories, vtables)
 *   entity_living.c  EntityLivingBase + EntityLiving (attributes, potions, equipment, damage, death, drops,
 *                    despawning, body/look/move/jump helpers, AI task runner)
 *   entity_ai.c      EntityAI* tasks, RandomPositionGenerator, target selection
 *   pathfinding.c    PathFinder / WalkNodeProcessor / SwimNodeProcessor / FlyingNodeProcessor / PathNavigate*
 *   combat.c         DamageSource, CombatRules, EnchantmentHelper subset, EntityPlayer attack / interact, XP
 *   potion.c         Potion registry, PotionEffect, PotionType ("minecraft:strong_healing"), food / drink effects
 *   loot.c           loot table JSON evaluator (assets/minecraft/loot_tables)
 *   mobs_passive.c   pig, cow, mooshroom, sheep, chicken, rabbit, wolf, ocelot
 *   mobs_passive2.c  horses / donkey / mule / zombie + skeleton horse, llama, parrot, bat, squid, polar bear,
 *                    villager (careers, trades), iron golem, snow golem
 *   mobs_hostile.c   zombie family, skeleton family, creeper, spiders, enderman, silverfish, endermite, witch,
 *                    blaze, ghast, slime, magma cube
 *   mobs_hostile2.c  guardians, shulker, vex, illagers + evoker fangs, wither and ender dragon (dragon_fight.c), boss bars
 *   mobs_misc.c      XP orbs, boats, minecarts, hanging entities, armor stand, lightning, area effect clouds,
 *                    fireworks, end crystal, eye of ender, item-on-block entity placement
 *   village.c        villages (door scan, golem spawning, reputation, zombie sieges), saved in data/villages.dat
 *   leash.c          leashes (EntityLiving leash state, EntityCreature leash physics, EntityLeashKnot, ItemLead)
 *   projectiles.c    arrows, throwables, fireballs, potions, llama spit, shulker bullets, fishing hook, bow
 *   spawner.c        WorldEntitySpawner (natural spawning, world-gen spawning), biome spawn lists
 *
 * Renderer contract: entity_type_name() + the generic fields of struct Entity + entity_get_int/float/string and
 * entity_equipment (key list at the bottom of this file). */
#ifndef SC_ENTITY_H
#define SC_ENTITY_H

#include "mathx.h"
#include "block.h"
#include "item.h"
#include "util.h"

/* ENT_OTHER is used by block code as "EntityLivingBase that is not a player" and stays that way:
 * every living mob / armor stand has kind ENT_OTHER. The kinds after it are non-living. */
typedef enum {
    ENT_PLAYER, ENT_ITEM, ENT_XP_ORB, ENT_FALLING_BLOCK, ENT_TNT, ENT_ARROW, ENT_OTHER,
    ENT_PROJECTILE,   /* throwables, fireballs, spit, bullets, fishing hook, fireworks */
    ENT_VEHICLE,      /* boats, minecarts */
    ENT_HANGING,      /* paintings, item frames, leash knots */
    ENT_MISC          /* lightning, end crystals, eye of ender, evoker fangs, area effect clouds, unknown ids */
} EntityKind;
#define ENT_LIVING ENT_OTHER

/* EnumCreatureType */
enum { CAT_MONSTER, CAT_CREATURE, CAT_AMBIENT, CAT_WATER_CREATURE, CAT_MISC };
/* EnumCreatureAttribute */
enum { CREATURE_UNDEFINED, CREATURE_UNDEAD, CREATURE_ARTHROPOD, CREATURE_ILLAGER };
/* EntityEquipmentSlot as used by entity_equipment: 0 mainhand 1 offhand 2 feet 3 legs 4 chest 5 head */
enum { EQ_MAINHAND, EQ_OFFHAND, EQ_FEET, EQ_LEGS, EQ_CHEST, EQ_HEAD };

/* damage source ids beyond events.h DMG_* (0..18) */
enum { DMG_MOB = 19, DMG_PLAYER = 20, DMG_ARROW = 21, DMG_THROWN = 22, DMG_FIREBALL = 23, DMG_INDIRECT_MAGIC = 24,
       DMG_THORNS = 25, DMG_DRAGON_BREATH = 26, DMG_FIREWORKS = 27, DMG_EXPLOSION_PLAYER = 28, DMG_SPIT = 29,
       DMG_WITHER_SKULL = 30, DMG_STARVE_ALIAS = 6 };
/* DamageSource flags */
enum { DS_PROJECTILE = 1, DS_FIRE = 2, DS_EXPLOSION = 4, DS_MAGIC = 8, DS_UNBLOCKABLE = 16, DS_ABSOLUTE = 32,
       DS_CREATIVE = 64, DS_DIFFICULTY_SCALED = 128, DS_THORNS = 256 };

typedef struct DamageSource {
    int type;                 /* DMG_* */
    const char *name;         /* vanilla damageType ("mob", "arrow", "inFire", ...) */
    struct Entity *immediate; /* getImmediateSource (arrow / mob) */
    struct Entity *source;    /* getTrueSource (shooter / mob / player) */
    unsigned flags;
    float hunger;             /* hungerDamage (exhaustion) */
} DamageSource;

typedef struct EntityType EntityType;
typedef struct EntityVT EntityVT;
struct Living;

struct Entity {
    EntityKind kind;
    int id;
    World *world;
    double posX, posY, posZ, prevPosX, prevPosY, prevPosZ, lastTickPosX, lastTickPosY, lastTickPosZ;
    double motionX, motionY, motionZ;
    float rotationYaw, rotationPitch, prevRotationYaw, prevRotationPitch;
    AABB bb;
    float width, height, eyeHeight, stepHeight;
    int onGround, collidedHorizontally, collidedVertically, collided;
    int isInWeb, inWater, inLava_cached, noClip, isDead, isAirBorne, isImmuneToFire;
    float fallDistance, distanceWalkedModified, prevDistanceWalkedModified, distanceWalkedOnStepModified;
    int nextStepDistance;
    float nextFlap;
    int ticksExisted, fire, hurtResistantTime;
    unsigned char fire_flag;    /* the local player on a remote world: the server's ON_FIRE flag (Entity.getFlag(0)) */
    int sneaking, sprinting, invisible;
    double entityCollisionReduction;
    int air;
    int dimension;
    int removed;
    double piston_deltas[3];     /* Entity.pistonDeltas (x, y, z) for MoverType.PISTON moves (entity_move type 2) */
    int64_t piston_deltas_time;   /* Entity.pistonDeltasGameTime */
    /* living */
    float health, prevHealth;
    int hurtTime, maxHurtTime, deathTime, recentlyHit;
    float attackedAtYaw;
    float moveStrafing, moveVertical, moveForward, randomYawVelocity;
    int isJumping, jumpTicks;
    float jumpMovementFactor, landMovementFactor;
    float renderYawOffset, prevRenderYawOffset, rotationYawHead, prevRotationYawHead;
    float limbSwing, limbSwingAmount, prevLimbSwingAmount;
    float swingProgress, prevSwingProgress;
    int swingProgressInt, isSwingInProgress;
    float cameraPitch, prevCameraPitch;
    double movementSpeedAttr;
    int absorption;
    /* item / falling block payloads */
    ItemStack item;
    int pickupDelay, age;
    int item_extra_life;          /* EntityItem.lifespan past 6000: what Forge's ItemExpireEvent added (mods agent) */
    float hoverStart;
    BState fallTile;
    int fuse;
    struct Player *player; /* non-NULL for ENT_PLAYER */
    char *item_owner, *item_thrower;   /* EntityItem.owner / thrower (player names, NULL = none) */

    /* ---- entity system extension (all zero for entities created the old way) ---- */
    const EntityType *type;       /* NULL only for players */
    int64_t uuid_most, uuid_least;
    JRandom rand;                 /* Entity.rand */
    Nbt *raw_nbt;                 /* NBT the entity was loaded from (merged on save; verbatim for unknown ids) */
    char *custom_name;
    int custom_name_visible, silent, no_gravity, glowing, invulnerable, portal_cooldown;
    int ride_cooldown;
    int in_portal, portal_counter;   /* Entity.inPortal / portalCounter (non-players; the player's live in dimension.c) */
    /* Entity.lastPortalPos / lastPortalVec / teleportDirection, every entity's: where Entity.setPortal (dimension.c)
     * last saw it go into a nether portal on the server, read back by Teleporter.placeInExistingPortal on the far
     * side. have_last_portal 0 is vanilla's null. */
    int last_portal_x, last_portal_y, last_portal_z, have_last_portal;
    double portal_vec_x, portal_vec_y;
    int teleport_direction;          /* Facing: the portal pattern's forwards */
    struct Entity *riding;
    struct Entity **passengers;     /* Entity.riddenByEntities: as many as NBT / commands give it (malloc'd) */
    int passenger_count, passenger_cap;
    int prevent_spawning;         /* preventEntitySpawning */
    int velocity_changed;
    int swinging_hand;            /* EnumHand of the current swing */
    float prevSwingProgressUnused;
    struct Living *lv;            /* EntityLivingBase state; players get one lazily (entity_living()) */
    void *data;                   /* per-type state, type->data_size bytes */
    int chunk_x, chunk_z;         /* chunk the entity was last saved into / tracked in */
    /* the world entity list's spatial index (entity.c): the column cell holding the centre of bb, the slot in it, and
     * the list position (a counter handed out on add; list order is add order) that query results are sorted by */
    int grid_cell, grid_slot;
    unsigned list_seq;
    int list_solid;               /* counted in its list's solid-box count (entity.c, entity_collect_collision_boxes) */
    int in_tick;
    /* EntityTrackerEntry for the local player (entity.c): 0 not sent, 1 sent to the client, 2 still tracked by the server
     * but removed on the client by an SPacketCollectItem (a partly picked-up item stays invisible until it is re-sent);
     * where it was last tested */
    int tracked, track_init;
    double track_x, track_y, track_z;
    int first_update_done;        /* !Entity.firstUpdate: set at the end of the first entity_base_update */
    int outside_border;           /* Entity.isOutsideBorder (World.getCollisionBoxes keeps it; not saved) */
    void *forge;                  /* src/forge/forge_sim.inc: a Forge mod's simulated entity's own state (freed with it) */
    const void *own_vt;           /* an EntityVT of this entity's own, over its type's: a vanilla kind a Forge mod's
                                   * unregistered subclass simulates (forge_sim.inc); NULL for every other entity */

    /* ---- multiplayer client state (entity_net.c) ---- */
    int64_t server_pos_x, server_pos_y, server_pos_z;   /* Entity.serverPosX.. (EntityTracker fixed point, x * 4096) */
    int interp_steps;             /* newPosRotationIncrements / otherPlayerMPPosRotationIncrements / lerpSteps / turnProgress */
    double interp_x, interp_y, interp_z;
    float interp_yaw, interp_pitch;

    /* ---- rendering (rnd): a player's client-side look (render_player.c, skins.c) ---- */
    int model_parts;              /* PLAYER_MODEL_FLAG (metadata 13), valid once model_parts_set */
    int model_parts_set;
    int cape_tick;                /* the ticksExisted EntityPlayer.updateCape last ran for */
    double chasing[3], prev_chasing[3];          /* chasingPosX/Y/Z, prevChasingPosX/Y/Z */
    float cape_camera_yaw, cape_prev_camera_yaw; /* EntityOtherPlayerMP.cameraYaw for another player */
    /* [player agent] Chunk.entityLists: the section the entity is filed in (chunkCoordY, 0..15) and its place in that
     * section's list (a counter handed out by Chunk.addEntity; re-filing appends at the end) - the order
     * World.getEntitiesWithinAABB returns entities in */
    int chunk_y;
    unsigned chunk_seq;
};

/* ------------------------------------------------------------------ registry (entity_types.c) */
struct EntityType {
    int legacy_id;              /* EntityList numeric id (-1 for none) */
    const char *name;           /* "minecraft:zombie" */
    const char *old_name;       /* "Zombie" (1.10 names / translation key entity.<old_name>.name) */
    float width, height;
    int egg_primary, egg_secondary;   /* 0/0 if no spawn egg */
    int category;               /* CAT_* (natural spawning cap bucket), CAT_MISC for non-mobs */
    EntityKind kind;
    const EntityVT *vt;
    size_t data_size;
    const char *loot_table;     /* default "minecraft:entities/zombie" or NULL */
    int flags;                  /* ETF_* */
};
enum { ETF_LIVING = 1, ETF_AI = 2, ETF_MONSTER = 4, ETF_ANIMAL = 8, ETF_AGEABLE = 16, ETF_TAMEABLE = 32,
       ETF_FLYING = 64, ETF_WATER = 128, ETF_IMMUNE_FIRE = 256, ETF_BOSS = 512, ETF_NO_SAVE = 1024,
       ETF_UNKNOWN = 2048, ETF_GOLEM = 4096, ETF_PROJECTILE = 8192,
       ETF_SCRIPTED = 16384 /* a mod type with behaviour of its own on top of its base: g_mods_entity_tick_hook */,
       ETF_JAVA = 32768,    /* a mod type with no vanilla base (a Forge Entity subclass of its own): its front end
                             * ticks it on both sides (g_mods_entity_tick_hook), saves it and draws it */
       ETF_SIM = 65536,     /* a Forge mod's class simulates it (src/forge/forge_sim.inc): its type's virtual methods
                             * are the Java object's, its tick included; the engine keeps its world state */
       ETF_BODY = 131072    /* a Lua mod's body (mod_lua_body.c, sc.bodies): no vanilla base, a full orientation,
                             * moved and synced by its own front end; only clients with the mods are sent it */ };

void entity_types_init(void);                             /* idempotent; called lazily by every lookup */
const EntityType *entity_type_by_name(const char *name);  /* "minecraft:zombie", "zombie" or "Zombie" */
const EntityType *entity_type_by_resource(const char *id); /* EntityList by ResourceLocation only (NBT "id", eggs) */
const EntityType *entity_type_by_legacy_id(int id);
int  entity_type_count(void);
/* mods.h: append a mod type after the vanilla ones, starting from base's virtual methods (NULL = generic
 * defaults). NULL when the table is full or the name is already taken. */
const EntityType *entity_type_register_mod(const EntityType *def, const EntityType *base);
/* mods.h: called at the end of entity_create so a mod type can apply its own attributes. NULL with no mods. */
extern void (*g_mods_entity_created_hook)(Entity *e);
/* mods.h: after an ETF_SCRIPTED entity's own tick - a Forge entity's onUpdate / onLivingUpdate override runs here,
 * on top of the base type's behaviour. NULL with no mods. */
extern void (*g_mods_entity_tick_hook)(Entity *e);
/* a scripted type's own saved data, merged into the compound entity_to_nbt writes (Entity.writeEntityToNBT) */
extern void (*g_mods_entity_save_hook)(Entity *e, struct Nbt *out);
/* a client's copy of an ETF_SIM entity, after the engine's own client tick of it (its Java's client half), and a
 * status the server sent for any entity (SPacketEntityStatus: a sim's handleStatusUpdate). NULL with no mods. */
extern void (*g_mods_entity_client_tick_hook)(Entity *e);
extern void (*g_mods_entity_status_hook)(Entity *e, int status);
/* the server's player let go of the use key (CPacketPlayerDigging RELEASE_USE_ITEM): EntityLivingBase.stopActiveHand
 * of a front end that keeps the use of its own items (a Forge bow). NULL with no mods. */
extern void (*g_mods_player_release_hook)(Entity *player);
/* the server's tracker starts (add 1) or stops sending e to a player: Entity.addTrackingPlayer / removeTrackingPlayer */
extern void (*g_mods_entity_track_hook)(Entity *e, Entity *player, int add);
/* a player's right click on a scripted entity (processInitialInteract) and its hit on an ETF_JAVA one
 * (attackEntityFrom): 1 when the front end handled it */
extern int (*g_mods_entity_interact_hook)(Entity *e, Entity *player, int hand);
extern int (*g_mods_entity_attack_hook)(Entity *e, Entity *attacker, float amount);
/* Entity.attackEntityFrom of a mod's entity that has its own (every ETF_JAVA one, a scripted one whose class
 * overrides it): 1 when the front end ran it, with its result in *result */
extern int (*g_mods_entity_attack_from_hook)(Entity *e, const DamageSource *s, float amount, int *result);
/* Entity.updateFallState of a scripted entity whose class overrides it: 1 when the front end ran it, the fall
 * distance it left in *fall */
extern int (*g_mods_entity_fall_hook)(Entity *e, double dy, int on_ground, float *fall);
/* EntityTracker range / update frequency / velocity updates of an ETF_JAVA type (its Forge registration); 0 = none */
extern int (*g_mods_entity_tracking_hook)(const EntityType *t, int *range, int *freq, int *velocity);
/* a mod type: the vanilla type it behaves as ("boat", "zombie"), without namespace; NULL for vanilla's own types and
 * for ETF_JAVA ones */
const char *entity_type_base_name(const EntityType *t);
extern const char *(*g_mods_entity_base_hook)(const EntityType *t);
const EntityType *entity_type_at(int i);
const char *entity_type_name(const Entity *e);            /* "minecraft:player" for players, never NULL */
int  entity_is_type(const Entity *e, const char *name);   /* name without namespace allowed */
/* entity_is_type with a string literal (most of its few hundred callers, many per entity per tick) goes through a
 * cache at each call site: the answer for the last types asked about there, keyed by the EntityType, so a repeat
 * costs a load and a compare instead of the name compares. Same answer as the function, which anything else (a
 * name in a variable, a player, a type-less or unknown-type entity) still gets. entity_types.c. */
int  entity_is_type_cached(const Entity *e, const char *name, uintptr_t cache[8]);
#if defined(__GNUC__) || defined(__clang__)
#define entity_is_type(e, name) (__builtin_constant_p(name) \
    ? __extension__({ static uintptr_t ist_cache_[8]; entity_is_type_cached((e), (name), ist_cache_); }) \
    : (entity_is_type)((e), (name)))
#endif

/* ------------------------------------------------------------------ creation / list */
Entity *entity_create(World *w, const EntityType *t);     /* constructed (attributes, AI), not in the world */
Entity *world_add_entity(World *w, Entity *e);            /* World.spawnEntity (assigns id) */
Entity *world_add_entity_id(World *w, Entity *e, int id); /* WorldClient.addEntityToWorld (server-assigned id) */
void    entity_reserve_ids(int n);                        /* Entity.nextEntityID += n (a multi-part entity's parts) */
void    world_remove_entity_ptr(World *w, Entity *e);     /* detach without freeing (dimension change) */
void    entity_set_dead(Entity *e);                       /* Entity.setDead */
void    entity_free(Entity *e);                           /* frees a non-player entity not in any list */
int     world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);
/* EntityTracker: 1 when the integrated server has sent e to the local client (always 1 in a remote world and for
 * players); renderers skip entities that are not tracked (range by class, capped by the view distance) */
int     entity_client_tracked(const Entity *e);
Entity *world_entity_by_id(World *w, int id);
/* [fgmisc] an entity made but not yet added to its world that a mod's event names (BabyEntitySpawnEvent's child):
 * world_entity_by_id finds it by its id, on this thread, until it is set to NULL again */
void world_entity_pending(Entity *e);
void entity_status_broadcast(Entity *e, int status);          /* WorldServer.setEntityState (entity.c) */
extern void (*g_entity_status_hook)(Entity *e, int status);
/* EntityPlayerMP.onCriticalHit / onEnchantmentCritical: SPacketAnimation(target, 4 or 5) to everyone tracking
 * the attacker and the attacker itself (installed by the integrated/dedicated server) */
extern void (*g_critical_hit_hook)(Entity *attacker, Entity *target, int magic);
void    world_remove_dead_entities(World *w);
void    world_free_entities(World *w);                    /* frees all non-player entities */
/* /summon: creates, positions, runs onInitialSpawn (mob equipment etc.) and adds. NULL for unknown names. */
Entity *entity_summon(World *w, const char *name, double x, double y, double z);
/* Same, with optional NBT data tag merged before spawning (like /summon <id> x y z {..}). */
Entity *entity_summon_nbt(World *w, const char *name, double x, double y, double z, const Nbt *tag);
/* CommandSummon: {id} plus the tag through readFromNBT; onInitialSpawn only without a tag */
Entity *entity_summon_command(World *w, const char *name, double x, double y, double z, const Nbt *tag);

/* ------------------------------------------------------------------ chunk integration (entity.c)
 * entities_load_chunk: creates live entities from c->entities_nbt (then frees it and sets it NULL).
 * entities_save_chunk: rebuilds c->entities_nbt from the live entities positioned in the chunk.
 * entities_unload_chunk: save + remove (and free) those entities. */
struct Chunk;
void entities_load_chunk(World *w, struct Chunk *c);
void entities_save_chunk(World *w, struct Chunk *c);
void entities_unload_chunk(World *w, struct Chunk *c);
void entity_read_nbt_live(Entity *e, const Nbt *tag);   /* Entity.readFromNBT on a live entity (CommandEntityData) */
Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world); /* AnvilChunkLoader.readWorldEntity */
int     entity_spawn_template(World *w, const Nbt *tag, float yaw);   /* [worldgen] Template.addEntitiesToWorld */
Nbt    *entity_to_nbt(Entity *e, const char *name);      /* writeToNBTOptional incl. id + passengers; NULL if not saved */

/* ------------------------------------------------------------------ ticking */
void world_tick_entities(World *w);    /* natural spawning, lightning, all entity updates, pickups, removal */
void world_update_entities(World *w);  /* WorldServer.updateEntities alone (the server runs spawning / villages itself) */
int  spawner_server_rejects_entity(World *w, Entity *e);   /* spawn-animals / spawn-npcs off on a dedicated server */
void world_spawn_tick(World *w);       /* WorldEntitySpawner.findChunksForSpawning (also called by the above) */
/* WorldEntitySpawner.performWorldGenSpawning for chunk (cx, cz) using the biome creature list; rand = gen rand */
void entity_world_gen_spawning(World *w, int biome, int cx, int cz, JRandom *rand);
/* Structure spawns for gen_structures.c: spawns a persistent mob with onInitialSpawn at the position.
 * name e.g. "villager" (profession -1 random), "witch", "guardian", "elder_guardian", "vindicator", "evoker",
 * "zombie_villager", "blaze" etc. Returns the entity (already in the world). */
Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession);

/* ------------------------------------------------------------------ generic entity behaviour (entity.c) */
void   entity_init(Entity *e, World *w, EntityKind kind);
void   entity_set_position(Entity *e, double x, double y, double z);
void   entity_set_location_and_angles(Entity *e, double x, double y, double z, float yaw, float pitch);
void   entity_set_size(Entity *e, float w, float h);
void   entity_move(Entity *e, int move_type, double x, double y, double z);  /* Entity.move(MoverType.SELF...) */
/* portal.h's hooks in the movement code (portal.c sets them with the first portal or region of the process, NULL
 * before): a move's end (entity.c), the gravity multiplier where an entity is, the client's copy of an entity the
 * server moved (entity_net.c) */
extern void (*g_portal_move_hook)(Entity *e, double x0, double y0, double z0);
extern double (*g_portal_gravity_hook)(Entity *e);
extern void (*g_portal_remote_move_hook)(Entity *e, double x, double y, double z);
void   entity_travel(Entity *e, float strafe, float vertical, float forward); /* EntityLivingBase.travel */
void   entity_move_relative(Entity *e, float strafe, float up, float forward, float friction);
void   entity_fall(Entity *e, float dist, float damage_multiplier);
void   entity_set_motion_y(Entity *e, double my);
Facing entity_horizontal_facing(const Entity *e);
int    entity_is_sneaking(const Entity *e);
Vec3d  entity_eye_pos(const Entity *e, float partial);
Vec3d  entity_look(const Entity *e, float partial);
float  entity_get_eye_height(const Entity *e);
int    entity_handle_water_movement(Entity *e);
int    entity_is_in_water(Entity *e);
int    entity_is_in_lava(Entity *e);
int    entity_is_wet(Entity *e);                     /* water or rain */
int    entity_is_on_ladder(Entity *e);
void   entity_set_portal(Entity *e, int x, int y, int z);   /* Entity.setPortal -> dimension_entity_in_portal */
int    entity_portal_cooldown(const Entity *e);             /* Entity.getPortalCooldown (300 / 10 for players) */
/* Entity.changeDimension for mobs, items and vehicles: the entity system tracks inPortal / portalCounter itself and
 * calls entity_change_dimension(e, dim) (glue.c) as soon as a non-player has stood in a nether portal for one tick,
 * as the end-portal block does. On a server world that is the server's sv_entity_change_dimension (server_players.c):
 * every dimension is open there, and a copy of the entity is spawned in the destination WorldServer. */
int    entity_attack(Entity *e, int damage_source, float amount);         /* DamageSource by DMG_* id */
int    entity_attack_from(Entity *e, const DamageSource *src, float amount); /* attackEntityFrom */
void   entity_heal(Entity *e, float amount);
int    entity_is_creative(const Entity *e);
int    entity_is_spectator(const Entity *e);
void   entity_add_velocity(Entity *e, double x, double y, double z);
void   entity_set_fire(Entity *e, int seconds);
void   entity_extinguish(Entity *e);
int    entity_is_burning(const Entity *e);
int    entity_is_alive(const Entity *e);             /* isEntityAlive */
int    entity_is_living(const Entity *e);            /* instanceof EntityLivingBase */
double entity_dist_sq(const Entity *a, const Entity *b);
double entity_dist_sq_xyz(const Entity *e, double x, double y, double z);
float  entity_brightness(Entity *e);                  /* getBrightness */
int    entity_can_see(Entity *e, Entity *other);      /* canEntityBeSeen */
void   entity_play_sound(Entity *e, const char *sound, float volume, float pitch);
void   entity_drop_item(Entity *e, ItemStack stack, float y_offset);  /* entityDropItem (takes ownership) */
/* EntityLivingBase.captureDrops for Forge's LivingDropsEvent / PlayerDropsEvent: between begin and end what the
 * entity drops is collected (with its spawn position, motion and pickup delay when the caller gives them), then
 * offered to the event and what is left spawned */
void   entity_drops_capture_begin(Entity *e);
int    entity_drops_capturing(const Entity *e);
void   entity_drops_capture_add(Entity *e, ItemStack st, double x, double y, double z, int has_motion, double mx,
                                double my, double mz, int delay);
void   entity_drops_capture_end(Entity *e, const char *damage_type, Entity *source, int looting, int recently_hit);
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack);
/* EntityItem.setOwner (only that player may pick it up until 10 s before it despawns; CommandGive's leftovers) and
 * setThrower (EntityPlayer.dropItem with traceItem: the Q key); both saved as "Owner" / "Thrower". NULL clears. */
void    entity_item_set_owner(Entity *item, const char *name);
void    entity_item_set_thrower(Entity *item, const char *name);
/* EntityLivingBase.onItemPickup(item / arrow / XP orb, amount): the SPacketCollectItem the local client gets while it
 * tracks the collected entity - the pickup sound at the entity (client Random) and the ParticleItemPickup flying to
 * the collector. Call before the collected entity is marked dead. */
void    entity_on_item_pickup(Entity *collector, Entity *collected, int amount);
/* Facing that a placer looks toward for piston-like placement (EnumFacing.getDirectionFromEntityLiving) */
Facing entity_direction_from_living(int x, int y, int z, const Entity *placer);
/* riding */
int    entity_start_riding(Entity *e, Entity *vehicle, int force);
void   entity_dismount(Entity *e);
/* Counts every change to any entity's riding or passengers, in any world: what a reader of them may keep while it
 * stays the same (the Forge layer's views, Entity.sc_riding, read it through shared memory instead of asking). */
extern volatile unsigned g_entity_riding_epoch;
#define entity_riding_changed() ((void)sc_atomic_add_fetch(&g_entity_riding_epoch, 1u, SC_ATOMIC_RELAXED))
/* Entity.turn tail: ridingEntity.applyOrientationToEntity(this) (a boat keeps its rider within 105 degrees); call
 * after the mouse turned a riding player */
void   entity_apply_orientation(Entity *vehicle, Entity *passenger);
/* the inventory key while riding: AbstractHorse.openGUI (or OPEN_INVENTORY to a server); 0 if not an AbstractHorse */
int    horse_open_inventory(Entity *horse, Entity *player);
void   entity_remove_passengers(Entity *e);
Entity *entity_controlling_passenger(Entity *e);
/* Riding players: player.c must skip its own movement while p->e.riding != NULL and call this instead
 * (EntityPlayer.updateRidden: resets motion, applies the vehicle's position, sneaking dismounts). */
void   entity_player_update_ridden(Entity *player);

/* ---- shoulder parrots (EntityPlayer ShoulderEntityLeft / ShoulderEntityRight) ----
 * A tamed parrot that lands on the player is stored as an NBT compound in one of two shoulder slots and taken out of
 * the world; it is put back on the next fall / swim / ride / creative flight / hit. All of that is handled on this
 * side (the tick from entity_player_tick_extras, the dismount-on-hit from the damage path). player.c only has to
 * round-trip the two tags with the rest of the player compound:
 *     after loading the player compound:    entity_player_read_shoulders(&p->e, player_tag);
 *     while writing the player compound:    entity_player_write_shoulders(&p->e, player_tag);
 * A renderer that draws the parrot on the shoulder reads entity_player_shoulder(&p->e, right) and can create the
 * model from the compound's "id" / "Variant" entries. */
void entity_player_read_shoulders(Entity *player, const Nbt *tag);
void entity_player_write_shoulders(const Entity *player, Nbt *tag);
const Nbt *entity_player_shoulder(const Entity *player, int right);   /* NULL when that shoulder is free */

/* ---- elytra (entity_living.c / entity.c travel; EntityLivingBase flag 7) ----
 * EntityPlayerSP.onLivingUpdate (player.c) sends CPacketEntityAction START_FALL_FLYING on a fresh jump press while
 * falling with a usable elytra; the server (server_play.c, processEntityAction) sets the flag, which reaches the
 * client's own player through its metadata (entity_net.c) like every other entity's. While it is on, entity_travel's
 * elytra branch does the whole movement and ends the flight on landing (server side). The durability (every 20
 * ticks of entity_count_elytra_ticks), the fly-into-wall damage and the flag itself are the server's. */
int  entity_try_start_elytra(Entity *player);   /* 1 = flight started (conditions checked inside) */
int  entity_is_elytra_flying(const Entity *e);
void entity_stop_elytra(Entity *e);
void entity_count_elytra_ticks(Entity *e);       /* EntityLivingBase.onUpdate: ticksElytraFlying (players) */
void entity_player_update_size(Entity *player);  /* EntityPlayer.updateSize: the 0.6 x 0.6 gliding box */
/* ItemFirework.onItemRightClick while elytra flying: spawns a boosting rocket. 1 = SUCCESS (shrink the stack). */
int  entity_firework_boost(World *w, Entity *player, const ItemStack *stack);

/* entity collision boxes intersecting area (World.getCollisionBoxes entity part: boats, shulkers), excluding except */
void   entity_collect_collision_boxes(World *w, Entity *except, AABB area, BoxList *out);

/* ------------------------------------------------------------------ queries */
typedef int (*EntityFilter)(Entity *e, void *ctx);
/* World.getEntitiesWithinAABBExcludingEntity with an optional filter; returns count written (<= max) */
int     world_entities_in_aabb(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **out, int max);
/* world_entities_in_aabb with no cap: the matches go into local when they fit, else into a malloc'd array; the result
 * is that array (free it when it is not local) */
Entity **world_entities_in_aabb_alloc(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **local,
                                      int local_cap, int *count);
/* World.getEntitiesWithinAABB with dead entities still filed (killed this tick), unbounded: the matches go into local
 * when they fit, else into a malloc'd array; the result is that array (free it when it is not local) */
Entity **world_entities_in_aabb_all(World *w, AABB box, EntityFilter filter, void *ctx, Entity **local, int local_cap,
                                    int *count);
/* World.getClosestPlayer (max_dist < 0: unlimited); spectators excluded when exclude_spectators */
Entity *world_closest_player(World *w, double x, double y, double z, double max_dist, int exclude_spectators);
int     world_is_any_player_within(World *w, double x, double y, double z, double range);
int     world_count_entities_in_aabb(World *w, AABB box, int players_only);
/* World.playerEntities: the ENT_PLAYER entries of the entity list, in list order */
int     world_player_count(World *w);
Entity *world_player_at(World *w, int i);
/* Re-files e in its world's spatial index after its bb was rewritten directly (entity_set_position, entity_move and
 * entity_set_size already do this). */
void    entity_grid_update(Entity *e);

/* EntityRenderer.getMouseOver entity part: the closest entity (canBeCollidedWith, not a passenger/vehicle of viewer)
 * whose bounding box grown by getCollisionBorderSize intersects from->to within reach. hit receives the point. */
/* EntityRenderer.getMouseOver's entity half: the entity the ray from..to points at nearer than reach (0 when the ray
 * starts inside one), *hit where, *dist the distance it was taken at; the caller makes vanilla's 3 block check */
Entity *world_ray_trace_entities(World *w, Entity *viewer, Vec3d from, Vec3d to, double reach, Vec3d *hit, double *dist);

/* ------------------------------------------------------------------ combat / interaction (combat.c) */
struct Player;
void  player_attack_entity(struct Player *p, Entity *target);          /* attackTargetEntityWithCurrentItem */
/* CombatTracker.getDeathMessage, translated and formatted (plain text), e.g. "Steve was slain by Zombie". Valid after
 * death (snapshot taken when the entity died) and while alive (message the current damage history would give). */
void  entity_death_message(Entity *e, char *out, size_t n);
char *entity_death_message_json(Entity *e);              /* CombatTracker.getDeathMessage's ITextComponent (malloc'd) */
void  entity_display_name(Entity *e, char *out, size_t n);            /* Entity.getDisplayName, plain text */
void  combat_set_player_name(const char *name);                       /* local player's name in messages (default: net username / "Player") */
const char *entity_player_name(const Entity *player);                 /* EntityPlayer.getName */
void  combat_clear_death_message(Entity *e);                          /* call on respawn */
/* EntityPlayer.getCooldownTracker (CooldownTracker): ender pearl 20, chorus fruit 20, shield 100 after an axe hit.
 * Ticked by entity_player_tick_extras. fraction = remaining share of the cooldown (1 -> 0), as Item's "cooldown" property. */
int   player_cooldown_active(Entity *player, int item_id);                       /* hasCooldown */
float player_cooldown_fraction(Entity *player, int item_id, float partial);      /* getCooldown(item, partialTicks) */
void  player_cooldown_set(Entity *player, int item_id, int ticks);               /* setCooldown */
void  player_cooldown_remove(Entity *player, int item_id);                       /* removeCooldown */
/* EntityLivingBase.renderBrokenItemStack: entity.item.break (0.8, 0.8..1.2) + 5 item-crack particles from the eyes.
 * ItemStack.damageItem calls it when the stack breaks - hook: in stack_damage_item, just before `s->count--`. */
void  living_render_broken_item(Entity *e, const ItemStack *st);
/* EntityPlayer.interactOn (+ ItemStack.interactWithEntity for name tags / saddles / shears / dyes / leads).
 * hand 0 main, 1 off. Returns 1 SUCCESS, 0 PASS. */
int   player_interact_entity(struct Player *p, Entity *target, int hand);
/* the same without Forge's PlayerInteractEvent.EntityInteract, for a caller that posted it already */
int   player_interact_entity_ex(struct Player *p, Entity *target, int hand, int post_event);
/* Entity.applyPlayerInteraction (CPacketUseEntity INTERACT_AT; hit relative to the target's position): PASS (0) for
 * everything but the armour stand, whose equipment swap it is (SUCCESS 1, without the swap on the client or for a
 * spectator). */
int   player_apply_entity_interaction(struct Player *p, Entity *target, Vec3d hit, int hand);
float player_attack_strength(struct Player *p, float partial);        /* getCooledAttackStrength (crosshair meter) */
void  player_reset_attack_cooldown(struct Player *p);                 /* call on a missed left click */
void  player_add_experience(struct Player *p, int amount);            /* EntityPlayer.addExperience */
int   player_xp_bar_cap(const struct Player *p);
void  player_add_exhaustion(struct Player *p, float f);
/* Called once per tick for each player by world_tick_entities: potion effects, attack cooldown counter, item / XP /
 * arrow pickup, mob collisions (onCollideWithPlayer). Exposed for callers that tick players elsewhere. */
void  entity_player_tick_extras(struct Player *p);
void  entity_player_tick_client(struct Player *p);   /* the client's own player: cooldowns and effect timers count down */

/* GUI kinds opened through g_client_hooks.open_container by entities; x = entity id, y = z = 0 */
enum { GUI_ENTITY_MERCHANT = 100, GUI_ENTITY_HORSE = 101, GUI_ENTITY_MINECART_CHEST = 102,
       GUI_ENTITY_MINECART_HOPPER = 103 };
/* 104 = the command block minecart editor (GUI_ENTITY_MINECART_COMMAND_BLOCK, defined in gui_containers.c) */
/* EntityMinecartCommandBlock's CommandBlockBaseLogic as the NBT compound the cart saves (Command, LastOutput,
 * TrackOutput, SuccessCount, CustomName, UpdateLastExecution, LastExecution), for the command minecart editor to read
 * and edit in place. Created empty on first use; NULL when e is not a command block minecart. */
Nbt  *minecart_command_nbt(Entity *e);

/* Villager trading data model (EntityVillager / MerchantRecipe / MerchantRecipeList) */
typedef struct MerchantRecipe {
    ItemStack buy1, buy2, sell;
    int uses, max_uses, reward_exp;
} MerchantRecipe;
/* Returns the recipe list (creating the initial careers' trades on first use); count via *count. */
MerchantRecipe *villager_get_recipes(Entity *villager, int *count);
/* MerchantRecipe use (EntityVillager.useRecipe): increments uses, may unlock the next career level. */
void  villager_use_recipe(Entity *villager, int index);
void  villager_set_customer(Entity *villager, Entity *player);        /* NULL when the GUI closes */
/* Villager professions past vanilla's six - a Forge mod's (VillagerRegistry) - and the trades mods add to any career,
 * as Forge's EntityVillager has them (src/forge/forge_ext.c). NULL: vanilla's six professions only. */
typedef struct VillagerModHooks {
    int  (*profession_count)(void);                    /* every registered profession, vanilla's six first */
    int  (*career_count)(int profession);              /* careers of a profession past vanilla's */
    /* the trades the mods give a villager at (profession, career 1.., level 1..), appended to its list after vanilla's
     * own (all of them for a mod's profession), drawing from the villager's Random as Forge's list does */
    void (*trades)(Entity *villager, int profession, int career, int level);
    const char *(*career_name)(int profession, int career);   /* "electricengineer": entity.Villager.<name> */
    const char *(*skin)(int profession);                      /* a mod profession's skin (the mod layer's path) */
    const char *(*zombie_skin)(int profession);               /* and its zombie villager's */
    const char *(*profession_name)(int profession);           /* Forge's "ProfessionName" ("minecraft:farmer") */
    int  (*profession_id)(const char *name);                  /* -1 when no profession has that name */
} VillagerModHooks;
extern const VillagerModHooks *g_villager_mod_hooks;
/* the Forge layer's professions, beside the Lua mods' (mods_reg.c dispatches between them) */
void  villager_set_forge_hooks(const VillagerModHooks *h);
/* a trade the hooks add: MerchantRecipe's buy, second buy (may be empty), sell, uses, max uses, reward exp */
void  villager_add_trade(Entity *villager, ItemStack buy1, ItemStack buy2, ItemStack sell, int uses, int max_uses, int reward_exp);
/* EntityVillager's career name of a profession and career (1..), vanilla's or a mod's; NULL for none */
const char *villager_career_name(int profession, int career);

/* ------------------------------------------------------------------ items (projectiles.c / mobs_misc.c) */
/* ItemBow.onPlayerStoppedUsing */
void  entity_player_release_bow(Entity *player, ItemStack *bow, int charge_ticks);

/* EntityLiving.setDropChance for slot EQ_*: > 1.0 keeps the item and stops the mob swapping it (dispensed armor) */
void  living_set_drop_chance(Entity *e, int slot, float chance);
/* ItemFood.onFoodEaten per-item effects (golden apples, pufferfish, spider eye, rotten flesh, raw chicken,
 * poisonous potato, chorus fruit). Food level / saturation are applied by the caller. */
void  entity_food_effects(Entity *player, const ItemStack *food);
/* ItemPotion.onItemUseFinish effects (Potion + CustomPotionEffects); milk bucket (335) clears effects */
void  entity_potion_drink(Entity *player, const ItemStack *potion);
/* Right-click in air for entity-spawning items: snowball, egg, ender pearl, experience bottle, splash / lingering
 * potion, fishing rod, boats (ray traced placement), firework rocket while gliding (ItemFirework), ender eye.
 * Returns 1 SUCCESS, 0 PASS, -1 FAIL; shrinks the stack like vanilla (not in creative). */
int   entity_item_right_click(World *w, Entity *player, ItemStack *stack, int hand);
/* ItemStack.onItemUse against a block for entity-spawning items: spawn eggs, minecarts on rails, paintings,
 * item frames, armor stands, end crystals, firework rockets. Returns 1 SUCCESS, 0 PASS, -1 FAIL. */
int   entity_item_use_on_block(World *w, Entity *player, ItemStack *stack, int hand, int x, int y, int z, Facing face,
                               float hx, float hy, float hz);

/* ------------------------------------------------------------------ potions (potion.c) */
enum { EFF_SPEED = 1, EFF_SLOWNESS, EFF_HASTE, EFF_MINING_FATIGUE, EFF_STRENGTH, EFF_INSTANT_HEALTH, EFF_INSTANT_DAMAGE,
       EFF_JUMP_BOOST, EFF_NAUSEA, EFF_REGENERATION, EFF_RESISTANCE, EFF_FIRE_RESISTANCE, EFF_WATER_BREATHING,
       EFF_INVISIBILITY, EFF_BLINDNESS, EFF_NIGHT_VISION, EFF_HUNGER, EFF_WEAKNESS, EFF_POISON, EFF_WITHER,
       EFF_HEALTH_BOOST, EFF_ABSORPTION, EFF_SATURATION, EFF_GLOWING, EFF_LEVITATION, EFF_LUCK, EFF_UNLUCK,
       EFF_COUNT };
void  entity_add_potion(Entity *e, int potion, int duration, int amplifier, int ambient, int show_particles);
int   entity_potion_amplifier(const Entity *e, int potion);    /* -1 when not active */
int   entity_potion_duration(const Entity *e, int potion);     /* 0 when not active */
void  entity_remove_potion(Entity *e, int potion);
void  entity_clear_potions(Entity *e);
const char *potion_name(int potion);                           /* "effect.moveSpeed" */
const char *potion_short_name(int potion);                     /* "speed"; NULL for a mod's */
void  potion_remove_active(Entity *e, int potion);             /* removeActivePotionEffect: no Forge event */
int   potion_liquid_color(int potion);
int   potion_is_bad(int potion);
/* PotionUtils: effects of an item stack (Potion type + CustomPotionEffects); returns count written */
typedef struct { int potion, duration, amplifier, ambient, particles; } PotionSpec;
int   potion_effects_from_stack(const ItemStack *s, PotionSpec *out, int max);
/* Read-only view of a living entity's active effects (EntityLivingBase.getActivePotionEffects), in storage order;
 * entity_living.c. entity_effect_at returns 0 (and leaves *out alone) when i is out of range or e is not living. */
int   entity_effect_count(const Entity *e);
int   entity_effect_at(const Entity *e, int i, PotionSpec *out);
int   entity_potion_ambient(const Entity *e, int potion);      /* PotionEffect.getIsAmbient (beacon); -1 when not active */
float entity_absorption(const Entity *e);                      /* getAbsorptionAmount; 0 for non-living entities */
int   potion_color_from_stack(const ItemStack *s);
/* A mod's own potion: an id past vanilla's (EFF_COUNT) and below 256, its number in Forge's potion registry. The
 * engine keeps it on an entity as it keeps vanilla's - the countdown, the packets to the client, saving - and asks
 * the mod layer what it is and what it does (potion.c; the Forge layer sets the hooks). */
typedef struct ModPotionHooks {
    int  (*known)(int potion);
    int  (*by_name)(const char *name);                      /* "twilightforest:frosted" -> its id; -1: none */
    const char *(*key)(int potion);                         /* Potion.getName: the translation key */
    int  (*color)(int potion);                              /* getLiquidColor */
    int  (*bad)(int potion);                                /* isBadEffect */
    int  (*beneficial)(int potion);                         /* isBeneficial */
    int  (*instant)(int potion);                            /* isInstant */
    int  (*icon)(int potion);                               /* getStatusIconIndex, -1 when !hasStatusIcon */
    int  (*ready)(int potion, int duration, int amplifier); /* isReady */
    void (*perform)(Entity *e, int potion, int amplifier);  /* performEffect */
    void (*attributes)(Entity *e, int potion, int amplifier, int apply);   /* apply / removeAttributesModifiers */
    /* renderHUDEffect (inventory 0) / renderInventoryEffect (1) at x, y */
    void (*draw)(int potion, int duration, int amplifier, int ambient, int x, int y, float alpha, int inventory);
    /* affectEntity(source, indirectSource, entity, amplifier, health) of an instant potion; NULL: performEffect */
    void (*affect)(Entity *source, Entity *indirect, Entity *target, int potion, int amplifier, double health);
    const char *(*name)(int potion);                        /* r4: its registry name ("twilightforest:frosted") */
} ModPotionHooks;
extern const ModPotionHooks *g_mod_potion_hooks;
/* a front end's potions (the Lua mods', a Forge layer's): g_mod_potion_hooks asks each for the ids it holds */
void  potion_add_mod_hooks(const ModPotionHooks *h);
void  potion_remove_mod_hooks(const ModPotionHooks *h);
int   potion_is_mod(int potion);                                /* a mod potion's id the hooks know */
int   potion_is_valid(int potion);                              /* vanilla's or a mod's */
const char *potion_mod_registry_name(int potion);               /* r4: a mod potion's registry name, NULL for none */

/* ------------------------------------------------------------------ attributes */
enum { ATTR_MAX_HEALTH, ATTR_FOLLOW_RANGE, ATTR_KNOCKBACK_RESISTANCE, ATTR_MOVEMENT_SPEED, ATTR_FLYING_SPEED,
       ATTR_ATTACK_DAMAGE, ATTR_ATTACK_SPEED, ATTR_ARMOR, ATTR_ARMOR_TOUGHNESS, ATTR_LUCK,
       ATTR_SPAWN_REINFORCEMENTS, ATTR_HORSE_JUMP_STRENGTH,
       ATTR_REACH_DISTANCE,   /* [fgmisc] Forge's EntityPlayer.REACH_DISTANCE: a player has it only while a mod is loaded */
       ATTR_COUNT };
/* [fgmisc] EntityPlayer.REACH_DISTANCE's value (generic.reachDistance, 5.0 and what mods' modifiers make of it), which
 * Forge's PlayerControllerMP, PlayerInteractionManager, NetHandlerPlayServer and Item.rayTrace read: 5.0 for a player
 * without it, as vanilla's fixed distances are */
double player_reach_distance(const Entity *e);
double entity_attribute(const Entity *e, int attr);         /* getAttributeValue (0 if not registered) */
float  entity_ai_move_speed(const Entity *e);               /* EntityLivingBase / EntityPlayer.getAIMoveSpeed */
int64_t java_new_random_seed(void);                        /* new Random()'s seed: seedUniquifier ^ nanoTime */
double entity_attribute_base(const Entity *e, int attr);    /* getBaseValue (0 if not registered) */
float  entity_max_health(const Entity *e);

/* ------------------------------------------------------------------ XP orbs */
Entity *entity_spawn_xp_orb(World *w, double x, double y, double z, int value);
int     xp_orb_split(int value);                              /* EntityXPOrb.getXPSplit */

/* ------------------------------------------------------------------ boss bars */
/* flags: BossInfo darkenSky 1, playEndBossMusic 2, createFog 4 of the bar; all_flags: the same ORed over every bar
 * shown to the viewer (GuiBossOverlay.shouldDarkenSky / shouldPlayEndBossMusic / shouldCreateFog) */
typedef struct { const char *name; float percent; int color; int overlay; int visible; int flags, all_flags; } BossBarInfo;
/* Boss bar of the nearest wither / ender dragon shown to viewer (visible = 0 when none). */
BossBarInfo entity_boss_bar(World *w, Entity *viewer);

/* ------------------------------------------------------------------ spawning helpers used by blocks */
void   world_spawn_item(World *w, double x, double y, double z, ItemStack stack);  /* Block.spawnAsEntity */
void   world_play_sound(World *w, Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch);
void   world_play_event(World *w, Entity *except, int type, int x, int y, int z, int data);
/* World.spawnParticle: drawn by a client's world only (a server's ServerWorldEventHandler.spawnParticle is empty) */
void   world_spawn_particle(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param);
/* java.lang.Math.random()'s shared Random, Random.setSeed on it (entity.c; main() seeds it from the clock, as new Random()) */
void   java_math_random_seed(int64_t seed);
/* WorldServer.spawnParticle(type, x, y, z, count, dx, dy, dz, speed, param): one SPacketParticles to each player in
 * range (entity.c, server_send.c); nothing on a world no server owns */
void   world_server_particles(World *w, int type, double x, double y, double z, int count, double dx, double dy, double dz,
                              double speed, int param);
/* the same with longDistance, or to one player only (WorldServer.spawnParticle(EntityPlayerMP, ...)) */
void   world_server_particles_ex(World *w, Entity *only, int type, int long_distance, double x, double y, double z, int count,
                                 double dx, double dy, double dz, double speed, int param);
void   entity_spawn_falling_block(World *w, double x, double y, double z, BState s);
void   entity_spawn_tnt(World *w, double x, double y, double z, Entity *igniter);
/* Silverfish from monster egg blocks, golems from pumpkin patterns: spawns "minecraft:<name>" (persistent). */
Entity *world_spawn_mob_at(World *w, const char *name, double x, double y, double z);
/* EntityLightningBolt (effect_only: no fire / damage) */
Entity *world_spawn_lightning(World *w, double x, double y, double z, int effect_only);

/* ------------------------------------------------------------------ renderer accessors
 * entity_get_int / entity_get_float / entity_get_string return def for unknown keys or other entity types.
 * Supported keys (type, meaning):
 *  generic:  "age" int (EntityAgeable growing age, <0 child), "child" int, "on_fire" int, "sneaking" int,
 *            "riding" int, "invisible" int, "glowing" int, "arrows_in" int (arrow count stuck in entity),
 *            "custom_name_visible" int, "left_handed" int, "hand_active" int, "active_hand" int,
 *            "item_use_count" int, "swinging_arms" int (skeleton/illager aiming), "sitting" int, "tamed" int,
 *            "can_pick_up_loot" int (EntityLiving.canPickUpLoot), "elytra_flying" int (EntityLivingBase flag 7),
 *            "health" float, "max_health" float
 *  leash:    "leash.leashed" int (draw a lead from this mob), "leash.holder_id" int (holder entity id, 0 none),
 *            "leash.knot" int (holder is an EntityLeashKnot on a fence), "leash.x"/"leash.y"/"leash.z" float
 *            (the holder's position = the lead's far anchor; RenderLiving adds its own hand offset for players)
 *  string:   "custom_name", "painting.art" (e.g. "Kebab"), "owner_uuid"
 *  sheep:    "sheep.color" int 0-15, "sheep.sheared" int, "sheep.head_rotation_timer" int (eat grass timer 0-40)
 *  wolf:     "wolf.angry", "wolf.tamed", "wolf.sitting", "wolf.collar" int dye, "wolf.begging" int,
 *            "wolf.begging_head_angle" float, "wolf.prev_begging_head_angle" float, "wolf.shake" float
 *            (timeWolfIsShaking), "wolf.prev_shake" float, "wolf.wet" int, "wolf.tail_rotation" float
 *  ocelot:   "cat.type" int (0 wild ocelot, 1 black, 2 red, 3 siamese), "cat.sitting" int
 *  horse:    "horse.variant" int (color | marking<<8), "horse.saddled", "horse.chest", "horse.armor" int
 *            (0 none 1 iron 2 gold 3 diamond), "horse.tame", "horse.eating", "horse.rearing", "horse.mouth_open"
 *            float "horse.grass_eat"/"horse.prev_grass_eat"/"horse.rear"/"horse.prev_rear"/"horse.mouth"/
 *            "horse.prev_mouth", "horse.type" int (0 horse 1 donkey 2 mule 3 zombie 4 skeleton), "horse.tail_counter" int
 *  llama:    "llama.variant" int 0-3, "llama.strength" int, "llama.carpet" int (-1 none, dye color), "llama.chest"
 *  villager: "villager.profession" int, "villager.career" int, "villager.head_shake" int
 *  zombie:   "zombie.villager_profession" int (-1 not a villager), "zombie.arms_raised" int, "zombie.converting"
 *            int, "zombie.husk" int, "zombie.child" int
 *  creeper:  "creeper.state" int (-1 idle, 1 swelling), "creeper.ignited_time" int, "creeper.last_ignited_time" int,
 *            "creeper.fuse" int (fuseTime), "creeper.powered" int, "creeper.ignited" int
 *  slime:    "slime.size" int, "slime.squish" float, "slime.prev_squish" float
 *  enderman: "enderman.carried_state" int (legacy id<<4|meta, 0 none), "enderman.screaming" int
 *  spider:   "spider.climbing" int
 *  rabbit:   "rabbit.type" int (0 brown..5 salt&pepper, 99 killer), "rabbit.jump_ticks"/"rabbit.jump_duration" int
 *  parrot:   "parrot.variant" int, "parrot.flap" float, "parrot.prev_flap" float, "parrot.flap_speed" float,
 *            "parrot.prev_flap_speed" float, "parrot.party" int
 *  shulker:  "shulker.color" int (16 = default purple), "shulker.peek" float, "shulker.prev_peek" float,
 *            "shulker.attach_face" int (Facing), "shulker.client_peek" float, "shulker.peek_tick" int (PEEK_TICK 0..100)
 *  guardian: "guardian.elder" int, "guardian.spikes" float (tail animation), "guardian.prev_spikes" float,
 *            "guardian.moving" int, "guardian.target_id" int (beam target entity id, 0 none),
 *            "guardian.attack_time" int, "guardian.tail" float, "guardian.prev_tail" float
 *  bat:      "bat.hanging" int
 *  chicken:  "chicken.wing_rotation" float, "chicken.prev_wing_rotation" float, "chicken.dest_pos" float,
 *            "chicken.prev_dest_pos" float, "chicken.wing_speed" float
 *  pig:      "pig.saddled" int
 *  skeleton: "skeleton.type" int (0 normal, 1 wither, 2 stray)
 *  ghast:    "ghast.attacking" int
 *  blaze:    "blaze.on_fire" int
 *  polar bear: "polar_bear.standing" int, "polar_bear.stand" float, "polar_bear.prev_stand" float
 *  vex:      "vex.charging" int
 *  illager:  "evoker.spell" int (0 none 1 summon vex 2 fangs 3 wololo), "illager.aggressive" int
 *  iron golem: "iron_golem.attack_timer" int, "iron_golem.holding_rose" int (holdRoseTick), "iron_golem.player_created"
 *  snow golem: "snowman.pumpkin" int
 *  squid:    "squid.pitch"/"squid.prev_pitch"/"squid.yaw"/"squid.prev_yaw"/"squid.roll"/"squid.prev_roll"/
 *            "squid.tentacle"/"squid.prev_tentacle" float
 *  witch:    "witch.drinking" int
 *  wither:   "wither.invulnerable" int, "wither.head_yaw1"/"wither.head_pitch1"/"wither.head_yaw2"/"wither.head_pitch2" float
 *  dragon:   "dragon.phase" int, "dragon.animtime" float, "dragon.prev_animtime" float, "dragon.death_ticks" int
 *  armor stand: "armor_stand.small", "armor_stand.show_arms", "armor_stand.no_baseplate", "armor_stand.marker" int,
 *            pose floats "armor_stand.<part>.<x|y|z>" with part head/body/left_arm/right_arm/left_leg/right_leg (degrees),
 *            "armor_stand.last_hit" int (punchCooldown, world time of the last hit)
 *  item frame: "item_frame.rotation" int, "hanging.facing" int (Facing), "hanging.x/y/z" int (hanging position)
 *  painting: "painting.art" string, "painting.width"/"painting.height" int (pixels), "painting.u"/"painting.v" int
 *            (texel offset in paintings_kristoffer_zetterstrand.png)
 *  endermite: "endermite.player_spawned" int
 *  arrow:    "arrow.in_ground" int, "arrow.critical" int, "arrow.shake" int, "arrow.color" int (tipped, -1 none),
 *            "arrow.spectral" int
 *  xp orb:   "xp_orb.value" int, "xp_orb.age" int, "xp_orb.icon" int (EntityXPOrb.getXpValue icon index 0-10)
 *  minecart: "minecart.type" int (0 empty 1 chest 2 furnace 3 tnt 4 spawner 5 hopper 6 command), "minecart.display_state"
 *            int (legacy id<<4|meta, 0 default), "minecart.display_offset" int, "minecart.custom_display" int,
 *            "minecart.rolling_amplitude" int, "minecart.rolling_direction" int, "minecart.damage" float,
 *            "firework.boosted_id" int (the elytra flier a rocket is pushing, 0 none),
 *            "minecart.fuse" int (tnt, -1 unlit), "minecart.powered" int (furnace)
 *  boat:     "boat.type" int (0 oak..5 dark oak), "boat.paddle_left" float, "boat.paddle_right" float (paddle
 *            rotation), "boat.paddle_left_moving"/"boat.paddle_right_moving" int, "boat.time_since_hit" int,
 *            "boat.forward_direction" int, "boat.damage" float, "boat.rocking" float
 *  item:     "item.age" int, "item.hover_start" float
 *  falling block: "falling_block.state" int (legacy id<<4|meta)
 *  tnt:      "tnt.fuse" int
 *  firework: "firework.life" int, "firework.lifetime" int
 *  end crystal: "end_crystal.show_bottom" int, "end_crystal.inner_rotation" int
 *  lightning: "lightning.seed" int (boltVertex), "lightning.state" int
 *  fishing hook: "fishing_hook.owner_id" int, "fishing_hook.state" int (0 flying 1 hooked 2 bobbing),
 *            "fishing_hook.caught_delay"/"fishing_hook.catchable_delay"/"fishing_hook.catchable" int (bite timing),
 *            "fishing_hook.lure" int
 *  illusioner: "illusioner.offset<0..3>_x/_y/_z" float (mirror-image offsets, getRenderLocations)
 *  llama spit / potion / snowball / egg / ender pearl: "thrown.item_id" int, "thrown.item_damage" int
 *  evoker fangs: "fangs.lifetime" int (animation tick), "fangs.client_side_attack_started" int
 *  shulker bullet: none extra
 *  wither skull: "wither_skull.invulnerable" int
 */
/* ------------------------------------------------------------------ multiplayer client (entity_net.c)
 * Entities of a remote world (World.is_remote) are driven by the server: packets create them, set their
 * EntityDataManager values and move them; entity_net_tick_remote runs the client-side update only (position /
 * rotation interpolation, limb swing, body yaw, arm swing, hurt / death timers, simple item / projectile motion).
 * No AI, pathfinding, damage or block interaction runs for them. */
/* SPacketSpawnMob: EntityList numeric id (mob ids only, e.g. 54 zombie; only living types are created). Spawn object
 * types (SPacketSpawnObject) use a different id space and are mapped by name in net_client.c; object_data is unused. */
Entity *entity_create_by_legacy_id(World *w, int type_id, int object_data);
/* One EntityDataManager entry (1.12.2 DataParameter index + DataSerializers id, raw value bytes). Unknown indices,
 * mismatching serializer types and malformed values are ignored. */
void  entity_apply_metadata(Entity *e, int index, int type, const uint8_t *data, size_t len);
/* SPacketEntityEquipment: slot = EQ_* (EntityEquipmentSlot ordinal); takes ownership of stack */
void  entity_set_equipment(Entity *e, int slot, ItemStack stack);
/* Entity.replaceItemInInventory for a non-player entity (/replaceitem entity): slot is the command's slot number (98 / 99
 * hands, 100..103 armour, 300..307 villager inventory, 400 saddle, 401 horse armour / llama carpet, 499 chest, 500..514
 * chest slots). Returns 1 and takes ownership of st when stored, 0 (st untouched) when the entity refuses it. */
int   entity_replace_item_in_inventory(Entity *e, int slot, ItemStack st);
/* inverse of entity_get_int / entity_get_float for the keys a type supports; 1 if handled. set_stack takes ownership
 * on success (e.g. "item_frame.item", "firework.item", "thrown.item"). */
int   entity_set_int(Entity *e, const char *key, int value);
int   entity_set_float(Entity *e, const char *key, float value);
int   entity_set_stack(Entity *e, const char *key, ItemStack stack);
/* EntityTracker.updateServerPosition (absolute spawn / teleport position) */
void  entity_net_set_server_pos(Entity *e, double x, double y, double z);
/* NetHandlerPlayClient.handleEntityMovement: fixed-point (1/4096) deltas, angles in degrees */
void  entity_net_move_relative(Entity *e, int dx, int dy, int dz, int rotating, float yaw, float pitch, int on_ground);
/* NetHandlerPlayClient.handleEntityTeleport */
void  entity_net_teleport(Entity *e, double x, double y, double z, float yaw, float pitch, int on_ground);
/* Entity.setPositionAndRotationDirect (per-class interpolation step counts) */
void  entity_net_set_position_direct(Entity *e, double x, double y, double z, float yaw, float pitch, int increments);
/* hanging entity placement: block position, horizontal facing index (S=0 W=1 N=2 E=3), painting motive or NULL */
void  entity_net_init_hanging(Entity *e, int x, int y, int z, int facing, const char *motive);
/* WorldClient.updateEntities for every entity except the local player (e->player != NULL); removes dead ones */
void  entity_net_tick_remote(World *w);

int   entity_get_int(const Entity *e, const char *key, int def);
float entity_get_float(const Entity *e, const char *key, float def);
const char *entity_get_string(const Entity *e, const char *key, const char *def);
const ItemStack *entity_equipment(const Entity *e, int slot); /* never NULL (empty stack) */
/* Item carried / displayed by non-living entities (item frame item, thrown item icon, firework): never NULL */
const ItemStack *entity_display_item(const Entity *e);

/* entity.c */
void entity_set_in_web(Entity *e);
/* java.lang.Math.random(): a shared stream separate from every World.rand */
double java_math_random(void);
int   world_is_raining_at(World *w, int x, int y, int z);   /* World.isRainingAt */

/* glue.c */
void entity_change_dimension(Entity *e, int dim);   /* Entity.changeDimension */

/* the entity system's parts the block code calls */
void  living_spawn_explosion_particles(Entity *e);   /* EntityLiving.spawnExplosionParticle (entity_living.c) */
int   ench_level(const ItemStack *s, int id);        /* EnchantmentHelper.getEnchantmentLevel (combat.c) */
int   ench_max_level_armor(Entity *e, int id);       /* the same, the highest over the armor slots */
/* ItemLead.attachToFence: moves every mob the player is holding onto a knot at the fence. 1 = any moved (leash.c) */
int   leash_attach_to_fence(Entity *player, World *w, int x, int y, int z);

#endif
