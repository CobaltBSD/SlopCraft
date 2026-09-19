/* village.h - villages (village.c): VillageCollection / Village / VillageDoorInfo, runtime only. */
#ifndef SC_VILLAGE_H
#define SC_VILLAGE_H

#include "entity.h"

typedef struct VillageDoor {
    int x, y, z;
    Facing inside;
    int ix, iy, iz;          /* insideBlock */
    int last_activity, detached, restriction;
} VillageDoor;

/* One Village.playerReputation entry. Vanilla keys the map by player name and saves {UUID, S} through the profile
 * cache; here an entry remembers both the UUID (from the player entity, or the saved "UUID") and the name (from the
 * player entity, or an old-format "Name" entry), and matches a player by UUID first, then by name. */
typedef struct VillageRep { char name[40]; int64_t most, least; int has_uuid; int s; } VillageRep;

typedef struct Village {
    VillageDoor **doors; int door_count;
    int hx, hy, hz;          /* centerHelper */
    int cx, cy, cz, radius;
    int last_add, tick, num_villagers, no_breed_ticks, num_golems;
    Entity *aggressors[16]; int aggr_time[16]; int aggr_count;
    int id;                  /* unique per process: entities remember their village by id (village_by_id) */
    VillageRep *reps; int rep_count;   /* Village.playerReputation */
} Village;

void village_tick(World *w);                                         /* VillageCollection.tick */
void villages_free(World *w);                                        /* saves, then frees */
/* VillageCollection is a WorldSavedData: <world>/data/villages<dimension suffix>.dat. Loading happens lazily on the
 * first village call for a world; villages_save is called by villages_free and may be called from world_save_all. */
void villages_save(World *w);
void village_add_villager_position(World *w, int x, int y, int z);
Village *village_nearest(World *w, int x, int y, int z, int radius);
Village *village_at(World *w, int index);
VillageDoor *village_door_info(Village *v, World *w, int x, int y, int z);   /* getDoorInfo */
VillageDoor *village_nearest_door(Village *v, int x, int y, int z);
VillageDoor *village_existing_door(Village *v, int x, int y, int z);
int  village_door_dist_sq(const VillageDoor *d, int x, int y, int z);
int  village_door_is_inside_side(const VillageDoor *d, int x, int y, int z);
void village_add_aggressor(Village *v, Entity *e);
Entity *village_nearest_aggressor(Village *v, Entity *e);
int  village_reputation(Village *v, Entity *player);                    /* getPlayerReputation (0 if unknown) */
int  village_modify_reputation(Village *v, Entity *player, int delta);  /* modifyPlayerReputation: clamp -30..10 */
int  village_modify_reputation_uuid(Village *v, int64_t most, int64_t least, int delta);   /* by a remembered player */
int  village_reputation_too_low(Village *v, Entity *player);            /* isPlayerReputationTooLow: <= -15 */
void village_set_default_reputation(Village *v, int delta);             /* setDefaultPlayerReputation: every entry */
Entity *village_nearest_target_player(Village *v, Entity *e);          /* getNearestTargetPlayer */
Village *village_by_id(World *w, int id);                               /* NULL once the village was removed */
int  village_is_mating_season(const Village *v);
void village_end_mating_season(Village *v);
void villages_forget_entity(World *w, Entity *gone);

#endif
