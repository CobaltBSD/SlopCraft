/* dragon_fight.h - the End dragon fight: net.minecraft.world.end.DragonFightManager / DragonSpawnManager,
 * net.minecraft.entity.boss.EntityDragon and its net.minecraft.entity.boss.dragon.phase.* phases,
 * net.minecraft.world.gen.feature.WorldGenEndPodium / WorldGenSpikes / WorldGenEndGateway, and
 * net.minecraft.tileentity.TileEntityEndGateway.teleportEntity.
 *
 * Implementation: dragon_fight.c (manager, phases, dragon update) and end_gateway.c (gateway teleport +
 * WorldGenEndGateway / WorldGenEndIsland). mobs_hostile2.c owns the EntityDragon registration and calls into
 * this file; the DragonData block below is the dragon's EntityType data. */
#ifndef SC_DRAGON_FIGHT_H
#define SC_DRAGON_FIGHT_H

#include "entity.h"

/* PhaseList ids, in registration order (the value saved as "DragonPhase" and sent in the PHASE data watcher) */
enum { DP_HOLDING_PATTERN = 0, DP_STRAFE_PLAYER = 1, DP_LANDING_APPROACH = 2, DP_LANDING = 3, DP_TAKEOFF = 4,
       DP_SITTING_FLAMING = 5, DP_SITTING_SCANNING = 6, DP_SITTING_ATTACKING = 7, DP_CHARGING_PLAYER = 8,
       DP_DYING = 9, DP_HOVER = 10, DP_COUNT = 11 };

/* EntityDragon.dragonPartArray order */
enum { DPART_HEAD, DPART_NECK, DPART_BODY, DPART_TAIL1, DPART_TAIL2, DPART_TAIL3, DPART_WING1, DPART_WING2,
       DPART_COUNT };

/* the position and size onLivingUpdate gives a MultiPartEntityPart (the part entity itself is DragonData.part_ent,
 * moved to the same place every tick) */
typedef struct { double x, y, z, prev_x, prev_y, prev_z; float w, h; } DragonPart;

/* EntityDragon.findPath result (at most the 24 ring nodes plus one appended target node) */
typedef struct { int len, index; int x[26], y[26], z[26]; } DragonPath;

typedef struct DragonData {
    /* ---- fields the renderer / NBT code in mobs_hostile2.c reads ---- */
    int phase;                       /* DP_* */
    float anim_time, prev_anim_time;
    int death_ticks;
    /* ---- EntityDragon ---- */
    double ring_buffer[64][3];
    int ring_index;                  /* -1 until the first tick */
    int slowed;
    int growl_time;
    int sitting_damage;              /* sittingDamageReceived */
    int healing_crystal_id;          /* healingEnderCrystal (0 = none) */
    DragonPart parts[DPART_COUNT];
    int parts_ready;
    Entity *part_ent[DPART_COUNT];   /* dragonPartArray: the MultiPartEntityPart entities (head, neck, body, tail x3,
                                      * wing x2), ids dragon + 1 .. dragon + 8, owned by the dragon */
    /* PathPoint[24] / neighbors[24] (initPathPoints) */
    int pp_ready;
    int pp[24][3];
    /* ---- phase state (PhaseManager keeps one object per phase; initPhase resets everything below except the
     * three fields marked persistent) ---- */
    int has_target;
    double tx, ty, tz;               /* IPhase.getTargetLocation */
    int has_path;
    DragonPath path;
    int t1;                          /* fireballCharge / flameTicks / scanningTime / attackingTicks /
                                      * timeSinceCharge / PhaseDying.time */
    int first_tick;                  /* PhaseTakeoff.firstTick */
    int attack_target_id;            /* PhaseStrafePlayer.attackTarget */
    int holding_clockwise;           /* persistent: PhaseHoldingPattern.clockwise */
    int strafe_clockwise;            /* persistent: PhaseStrafePlayer.holdingPatternClockwise */
    int flame_count;                 /* persistent: PhaseSittingFlaming.flameCount */
    int cloud_id;                    /* PhaseSittingFlaming.areaEffectCloud */
} DragonData;

/* ------------------------------------------------------------------ EntityDragon (called from mobs_hostile2.c) */
void dragon_fight_construct(Entity *e);                 /* EntityDragon(World) tail */
void dragon_fight_living_update(Entity *e);             /* EntityDragon.onLivingUpdate */
void dragon_fight_client_living_update(Entity *e);      /* the same on a client (EntityVT.client_tick) */
/* EntityDragon.getMovementOffsets (the ring buffer of past yaw / y): 0 until the dragon has ticked once */
int  dragon_fight_movement_offsets(const Entity *e, int n, float partial, double out[3]);
void dragon_fight_death_update(Entity *e);              /* EntityDragon.onDeathUpdate */
/* EntityDragon.attackEntityFromPart(dragonPartArray[part], source, damage): 1 when the part took the hit */
int  dragon_fight_attack_from(Entity *e, const DamageSource *s, float amount, int part);
int  dragon_fight_parts(Entity *e, Entity ***out);      /* EntityDragon.getParts */
void dragon_fight_free_parts(Entity *e);                /* the parts go with the dragon */
Entity *entity_part_parent(const Entity *e);            /* MultiPartEntityPart.parent, NULL for any other entity */
void dragon_fight_set_phase(Entity *e, int phase);      /* PhaseManager.setPhase */
int  dragon_fight_phase_is_stationary(int phase);

/* ------------------------------------------------------------------ DragonFightManager (world level) */
struct World;
/* Called once per world tick from tile_entities_tick(). No-op outside the End / for remote worlds. */
void dragon_fight_tick(struct World *w);
/* Writes the manager state into level.dat (Data/DimensionData/1/DragonFight). Called automatically whenever the
 * state changes; exposed so world saving can force a flush. */
void dragon_fight_save(struct World *w);
void dragon_fight_free(struct World *w);                /* forget the manager for a world being closed */
/* EntityEnderCrystal.onCrystalDestroyed -> DragonFightManager.onCrystalDestroyed. Safe to call for any crystal;
 * the manager also detects destroyed crystals on its own, so this hook is optional. */
void dragon_fight_on_crystal_destroyed(Entity *crystal, const DamageSource *s);
/* DragonFightManager.processDragonDeath (called from the dragon's death update) */
void dragon_fight_process_dragon_death(Entity *dragon);
int  dragon_fight_alive_crystals(struct World *w);      /* getNumAliveCrystals */
int  dragon_fight_previously_killed(struct World *w);   /* hasPreviouslyKilledDragon */
/* DragonFightManager.respawnDragon: called when an end crystal is placed on the exit portal. */
void dragon_fight_try_respawn(struct World *w);

/* Snapshot of the manager (creating it from level.dat if this is the first look at the world). Returns 0 outside
 * the End. Used by the tests and for debugging. */
typedef struct {
    int dragon_killed, previously_killed, respawning;
    int has_exit_portal, exit_x, exit_y, exit_z;
    int gateway_count, gateways[20];
    int has_dragon_uuid;
    int64_t dragon_most, dragon_least;
    int alive_crystals;
} DragonFightState;
int dragon_fight_get_state(struct World *w, DragonFightState *out);

/* BiomeEndDecorator.getSpikesForWorld: fills up to 10 spikes; returns the count (0 outside the End). */
typedef struct { int x, z, radius, height, guarded; } EndSpike;
int  end_spikes_for_world(struct World *w, EndSpike out[10]);
/* WorldGenSpikes.generate with a crystal (used by the respawn sequence; invulnerable + beam target optional) */
void end_spike_generate(struct World *w, const EndSpike *s, int crystal_invulnerable, const int beam_target[3]);
/* Spawns the pillar top crystals of a freshly generated End (the chunk decorator cannot create entities). */
void end_spike_crystals_ensure(struct World *w);
/* WorldGenEndPodium.generate at (x, y, z); active places the END_PORTAL blocks, otherwise air. */
void end_podium_generate(struct World *w, int x, int y, int z, int active);

/* ------------------------------------------------------------------ end gateways (end_gateway.c) */
/* WorldGenEndGateway.generate (5x5x5 bedrock frame with an END_GATEWAY in the middle). */
void end_gateway_generate(struct World *w, int x, int y, int z);
/* Same, and marks the tile entity so it teleports exactly to (ex, ey, ez) (TileEntityEndGateway.setExactPosition). */
void end_gateway_generate_exact(struct World *w, int x, int y, int z, int ex, int ey, int ez);
/* TileEntityEndGateway.teleportEntity: teleports the first entity standing in the gateway block, generating the
 * far-island exit portal on first use. Returns 1 when an entity was teleported. Called from tile_tick.c. */
int  end_gateway_teleport(struct World *w, int x, int y, int z, int *cooldown);
/* TileEntityEndGateway.teleportEntity(e) for the gateway at (x, y, z): ender pearls hitting a gateway teleport their
 * thrower through it. Does nothing (returns 0) while the gateway cools down. */
int  end_gateway_teleport_entity(struct World *w, int x, int y, int z, struct Entity *e);

#endif
