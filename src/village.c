/* village.c - net.minecraft.village.VillageCollection / Village / VillageDoorInfo (door scanning around villagers,
 * village centre / radius, door info for villager AI, aggressors, player reputation, iron golem spawning).
 * VillageCollection is a WorldSavedData stored in <world>/data/villages<dimension suffix>.dat; it is loaded lazily
 * for a world and written back by villages_save / villages_free. */
#include "entity_internal.h"
#include "village.h"

/* the server's PlayerProfileCache (server_props.c, misc sweep) */
int server_profile_by_uuid(const char *uuid, char *name, size_t n);
int server_profile_by_name(const char *name, char uuid[37]);

typedef struct VillageCollection {
    World *world;
    int positions[65][3]; int pos_count;
    VillageDoor **new_doors; int new_count, new_cap;
    Village **villages; int village_count, village_cap;
    Village **detached; int detached_count, detached_cap;   /* removed villages still reachable by id */
    VillageDoor **all_doors; int all_count, all_cap;     /* every door ever allocated (freed with the collection) */
    int tick;
    int loaded;
    /* VillageSiege (runtime only, like vanilla) */
    int siege_state, siege_setup, siege_count, siege_next_spawn, siege_x, siege_y, siege_z;
    Village *siege_village;
} VillageCollection;

static int g_next_village_id;

static Village *village_new(void) {
    Village *v = xcalloc(1, sizeof *v);
    v->id = ++g_next_village_id;
    return v;
}

static void village_free(Village *v) {
    free(v->doors);
    free(v->reps);
    free(v->aggr);
    free(v);
}

static void villages_load(VillageCollection *c);
static VillageDoor *door_alloc(VillageCollection *c);
static void village_siege_tick(VillageCollection *c);

/* World.villageCollection: each World its own (the overworld, the Nether, the End and any mod dimension), made and
 * read from its villages*.dat when first asked for, freed with the World's entities (villages_free) */
static VillageCollection *col_for(World *w) {
    if (w->villages) return w->villages;
    VillageCollection *c = xcalloc(1, sizeof *c);
    c->world = w;
    c->siege_state = -1;   /* VillageSiege.siegeState */
    w->villages = c;
    villages_load(c);
    return c;
}

static void col_free(VillageCollection *c) {
    for (int k = 0; k < c->all_count; k++) free(c->all_doors[k]);
    for (int k = 0; k < c->village_count; k++) village_free(c->villages[k]);
    for (int k = 0; k < c->detached_count; k++) village_free(c->detached[k]);
    free(c->all_doors); free(c->new_doors); free(c->villages); free(c->detached);
    memset(c, 0, sizeof *c);
}

void villages_free(World *w) {
    VillageCollection *c = w ? w->villages : NULL;
    if (!c) return;
    villages_save(w);
    col_free(c);
    free(c);
    w->villages = NULL;
}

static VillageDoor *door_alloc(VillageCollection *c) {
    VillageDoor *d = xcalloc(1, sizeof *d);
    if (c->all_count == c->all_cap) { c->all_cap = c->all_cap ? c->all_cap * 2 : 64; c->all_doors = xrealloc(c->all_doors, sizeof(VillageDoor *) * (size_t)c->all_cap); }
    c->all_doors[c->all_count++] = d;
    return d;
}

/* ------------------------------------------------------------------ WorldSavedData (villages.dat) */
static void villages_path(const World *w, char *out, size_t n) {
    const char *suffix = w->dimension == -1 ? "_nether" : w->dimension == 1 ? "_end" : "";
    snprintf(out, n, "%s/data/villages%s.dat", w->dir, suffix);
}

/* Village.readVillageDataFromNBT */
static void village_read_nbt(VillageCollection *c, Village *v, const Nbt *t) {
    v->num_villagers = (int)nbt_int(t, "PopSize", 0);
    v->radius = (int)nbt_int(t, "Radius", 0);
    v->num_golems = (int)nbt_int(t, "Golems", 0);
    v->last_add = (int)nbt_int(t, "Stable", 0);
    v->tick = (int)nbt_int(t, "Tick", 0);
    v->no_breed_ticks = (int)nbt_int(t, "MTick", 0);
    v->cx = (int)nbt_int(t, "CX", 0); v->cy = (int)nbt_int(t, "CY", 0); v->cz = (int)nbt_int(t, "CZ", 0);
    v->hx = (int)nbt_int(t, "ACX", 0); v->hy = (int)nbt_int(t, "ACY", 0); v->hz = (int)nbt_int(t, "ACZ", 0);
    const Nbt *doors = nbt_get(t, "Doors");
    for (int i = 0; doors && i < doors->count; i++) {
        const Nbt *dt = doors->children[i];
        VillageDoor *d = door_alloc(c);
        d->x = (int)nbt_int(dt, "X", 0); d->y = (int)nbt_int(dt, "Y", 0); d->z = (int)nbt_int(dt, "Z", 0);
        int idx = (int)nbt_int(dt, "IDX", 0), idz = (int)nbt_int(dt, "IDZ", 0);
        /* VillageDoorInfo(pos, insideOffsetX, insideOffsetZ, ts): insideBlock = pos + (idx * 2, 0, idz * 2) */
        /* VillageDoorInfo.getFaceDirection: x<0 WEST, x>0 EAST, z<0 NORTH, otherwise SOUTH */
        d->inside = idx < 0 ? FACE_WEST : idx > 0 ? FACE_EAST : idz < 0 ? FACE_NORTH : FACE_SOUTH;
        d->ix = d->x + idx * 2; d->iy = d->y; d->iz = d->z + idz * 2;
        d->last_activity = (int)nbt_int(dt, "TS", 0);
        v->doors = xrealloc(v->doors, sizeof(VillageDoor *) * (size_t)(v->door_count + 1));
        v->doors[v->door_count++] = d;
    }
    /* "Players": {UUID, S}, resolved to a name through the server's profile cache (usercache.json), an entry whose
     * UUID the cache does not know being dropped, or the pre-1.8 {Name, S}. (misc sweep: the cache is server.h's) */
    const Nbt *players = nbt_get(t, "Players");
    for (int i = 0; players && players->type == TAG_LIST && i < players->count; i++) {
        const Nbt *pt = players->children[i];
        if (pt->type != TAG_COMPOUND) continue;
        VillageRep r;
        memset(&r, 0, sizeof r);
        if (nbt_has(pt, "UUID")) {
            const char *uuid = nbt_string(pt, "UUID", NULL);
            if (!uuid || !uuid_from_string(uuid, &r.most, &r.least)) continue;
            int known = server_profile_by_uuid(uuid, r.name, sizeof r.name);   /* getProfileByUUID */
            if (known == 0) continue;
            if (known < 0) {
                /* no server (World.getMinecraftServer() == null): vanilla reads the entry's "Name", which a UUID
                 * entry does not have; the UUID is kept here instead */
                Entity *pl = c->world ? world_player_by_uuid(c->world, r.most, r.least) : NULL;
                if (pl) entity_display_name(pl, r.name, sizeof r.name);
            }
            r.has_uuid = 1;
        } else {
            snprintf(r.name, sizeof r.name, "%s", nbt_string(pt, "Name", ""));
        }
        r.s = (int)nbt_int(pt, "S", 0);
        v->reps = xrealloc(v->reps, sizeof(VillageRep) * (size_t)(v->rep_count + 1));
        v->reps[v->rep_count++] = r;
    }
}

/* Village.writeVillageDataToNBT */
static Nbt *village_write_nbt(VillageCollection *c, const Village *v) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(t, TAG_INT, "PopSize", v->num_villagers);
    nbt_set_int(t, TAG_INT, "Radius", v->radius);
    nbt_set_int(t, TAG_INT, "Golems", v->num_golems);
    nbt_set_int(t, TAG_INT, "Stable", v->last_add);
    nbt_set_int(t, TAG_INT, "Tick", v->tick);
    nbt_set_int(t, TAG_INT, "MTick", v->no_breed_ticks);
    nbt_set_int(t, TAG_INT, "CX", v->cx); nbt_set_int(t, TAG_INT, "CY", v->cy); nbt_set_int(t, TAG_INT, "CZ", v->cz);
    nbt_set_int(t, TAG_INT, "ACX", v->hx); nbt_set_int(t, TAG_INT, "ACY", v->hy); nbt_set_int(t, TAG_INT, "ACZ", v->hz);
    Nbt *doors = nbt_list("Doors", TAG_COMPOUND);
    for (int i = 0; i < v->door_count; i++) {
        const VillageDoor *d = v->doors[i];
        Nbt *dt = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(dt, TAG_INT, "X", d->x);
        nbt_set_int(dt, TAG_INT, "Y", d->y);
        nbt_set_int(dt, TAG_INT, "Z", d->z);
        nbt_set_int(dt, TAG_INT, "IDX", FACE_DX[d->inside]);
        nbt_set_int(dt, TAG_INT, "IDZ", FACE_DZ[d->inside]);
        nbt_set_int(dt, TAG_INT, "TS", d->last_activity);
        nbt_add(doors, dt);
    }
    nbt_add(t, doors);
    /* every entry whose player has a UUID (getGameProfileForUsername == null entries are skipped): the profile
     * cache's, which an offline server always has (misc sweep) */
    Nbt *pl = nbt_list("Players", TAG_COMPOUND);
    for (int i = 0; i < v->rep_count; i++) {
        const VillageRep *r = &v->reps[i];
        int64_t most = r->most, least = r->least;
        int known = r->has_uuid;
        char cached[37];
        if (!known && r->name[0] && !strstr(r->name, "\xC2\xA7") && server_profile_by_name(r->name, cached) > 0 &&
            uuid_from_string(cached, &most, &least))
            known = 1;   /* a name only (an old {Name, S} entry): its profile */
        for (int k = 0; !known && c->world && k < world_entity_count(c->world); k++) {
            Entity *e = world_entity_at(c->world, k);
            char name[40];
            if (e->kind != ENT_PLAYER) continue;
            entity_display_name(e, name, sizeof name);
            if (strcmp(name, r->name)) continue;
            most = e->uuid_most; least = e->uuid_least; known = 1;
        }
        if (!known) continue;
        char uuid[40];
        uuid_to_string(most, least, uuid);
        Nbt *pt = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(pt, "UUID", uuid);
        nbt_set_int(pt, TAG_INT, "S", r->s);
        nbt_add(pl, pt);
    }
    nbt_add(t, pl);
    return t;
}

static void villages_load(VillageCollection *c) {
    World *w = c->world;
    c->loaded = 1;
    if (!w || !w->dir[0] || w->is_remote) return;
    char path[1200];
    villages_path(w, path, sizeof path);
    Nbt *root = nbt_load_gzip(path);
    if (!root) return;
    const Nbt *data = nbt_get(root, "data");
    if (data) {
        c->tick = (int)nbt_int(data, "Tick", 0);
        const Nbt *list = nbt_get(data, "Villages");
        for (int i = 0; list && i < list->count; i++) {
            Village *v = village_new();
            village_read_nbt(c, v, list->children[i]);
            if (c->village_count == c->village_cap) {
                c->village_cap = c->village_cap ? c->village_cap * 2 : 8;
                c->villages = xrealloc(c->villages, sizeof(Village *) * (size_t)c->village_cap);
            }
            c->villages[c->village_count++] = v;
        }
    }
    nbt_free(root);
}

void villages_save(World *w) {
    VillageCollection *c = w ? w->villages : NULL;
    if (!c || !w->dir[0] || w->read_only || w->is_remote) return;
    char path[1200], dir[1100];
    snprintf(dir, sizeof dir, "%s/data", w->dir);
    dir_create(dir);
    villages_path(w, path, sizeof path);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_new(TAG_COMPOUND, "data");
    nbt_set_int(data, TAG_INT, "Tick", c->tick);
    Nbt *list = nbt_list("Villages", TAG_COMPOUND);
    for (int i = 0; i < c->village_count; i++) nbt_add(list, village_write_nbt(c, c->villages[i]));
    nbt_add(data, list);
    nbt_add(root, data);
    if (!nbt_save_gzip(path, root)) log_warn("villages: could not write %s", path);
    nbt_free(root);
}

static int is_wood_door(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->java_name && !strcmp(b->cls->java_name, "BlockDoor") && b->material == &MAT_WOOD;
}

static double dist_sq(int ax, int ay, int az, int bx, int by, int bz) {
    double dx = ax - bx, dy = ay - by, dz = az - bz;
    return dx * dx + dy * dy + dz * dz;
}

int village_door_dist_sq(const VillageDoor *d, int x, int y, int z) { return (int)dist_sq(d->x, d->y, d->z, x, y, z); }

void village_add_villager_position(World *w, int x, int y, int z) {
    VillageCollection *c = col_for(w);
    if (c->pos_count > 64) return;
    for (int i = 0; i < c->pos_count; i++) if (c->positions[i][0] == x && c->positions[i][1] == y && c->positions[i][2] == z) return;
    c->positions[c->pos_count][0] = x; c->positions[c->pos_count][1] = y; c->positions[c->pos_count][2] = z;
    c->pos_count++;
}

Village *village_nearest(World *w, int x, int y, int z, int radius) {
    VillageCollection *c = col_for(w);
    Village *best = NULL;
    double bd = 3.4028234663852886E38;
    for (int i = 0; i < c->village_count; i++) {
        Village *v = c->villages[i];
        double d = dist_sq(v->cx, v->cy, v->cz, x, y, z);
        float f = (float)(radius + v->radius);
        if (d >= bd || d > (double)(f * f)) continue;
        best = v; bd = d;
    }
    return best;
}

static void update_radius_center(Village *v) {
    if (v->door_count == 0) { v->cx = v->cy = v->cz = 0; v->radius = 0; return; }
    v->cx = v->hx / v->door_count; v->cy = v->hy / v->door_count; v->cz = v->hz / v->door_count;
    int m = 0;
    for (int i = 0; i < v->door_count; i++) {
        int d = village_door_dist_sq(v->doors[i], v->cx, v->cy, v->cz);
        if (d > m) m = d;
    }
    int r = (int)sqrt((double)m) + 1;
    v->radius = r > 32 ? r : 32;
}

static void village_add_door(Village *v, VillageDoor *d) {
    v->doors = xrealloc(v->doors, sizeof(VillageDoor *) * (size_t)(v->door_count + 1));
    v->doors[v->door_count++] = d;
    v->hx += d->x; v->hy += d->y; v->hz += d->z;
    update_radius_center(v);
    v->last_add = d->last_activity;
}

VillageDoor *village_existing_door(Village *v, int x, int y, int z) {
    if (dist_sq(v->cx, v->cy, v->cz, x, y, z) > (double)(v->radius * v->radius)) return NULL;
    for (int i = 0; i < v->door_count; i++) {
        VillageDoor *d = v->doors[i];
        if (d->x == x && d->z == z && abs(d->y - y) <= 1) return d;
    }
    return NULL;
}

static int count_sky(World *w, int x, int y, int z, Facing f, int limit) {
    int n = 0;
    for (int i = 1; i <= 5; i++) {
        if (!world_can_see_sky(w, x + FACE_DX[f] * i, y, z + FACE_DZ[f] * i)) continue;
        if (++n >= limit) return n;
    }
    return n;
}

static Facing door_facing(World *w, int x, int y, int z) {
    BState s = world_get_actual_state(w, x, y, z);
    int hf = bs_get(s, &PROP_HFACING);
    return hf >= 0 ? (Facing)(hf + 2) : FACE_NORTH;
}

static void add_doors_around(VillageCollection *c, int px, int py, int pz) {
    World *w = c->world;
    for (int i = -16; i < 16; i++)
        for (int j = -4; j < 4; j++)
            for (int k = -16; k < 16; k++) {
                int x = px + i, y = py + j, z = pz + k;
                if (!is_wood_door(w, x, y, z)) continue;
                VillageDoor *found = NULL;
                for (int n = 0; n < c->new_count && !found; n++) {
                    VillageDoor *d = c->new_doors[n];
                    if (d->x == x && d->z == z && abs(d->y - y) <= 1) found = d;
                }
                for (int n = 0; n < c->village_count && !found; n++) found = village_existing_door(c->villages[n], x, y, z);
                if (found) { found->last_activity = c->tick; continue; }
                Facing f = door_facing(w, x, y, z), o = FACE_OPPOSITE[f];
                int a = count_sky(w, x, y, z, f, 5);
                int b = count_sky(w, x, y, z, o, a + 1);
                if (a == b) continue;
                VillageDoor *d = xcalloc(1, sizeof *d);
                d->x = x; d->y = y; d->z = z;
                d->inside = a < b ? f : o;
                d->ix = x + FACE_DX[d->inside] * 2; d->iy = y; d->iz = z + FACE_DZ[d->inside] * 2;
                d->last_activity = c->tick;
                if (c->new_count == c->new_cap) { c->new_cap = c->new_cap ? c->new_cap * 2 : 16; c->new_doors = xrealloc(c->new_doors, sizeof(VillageDoor *) * (size_t)c->new_cap); }
                c->new_doors[c->new_count++] = d;
                if (c->all_count == c->all_cap) { c->all_cap = c->all_cap ? c->all_cap * 2 : 64; c->all_doors = xrealloc(c->all_doors, sizeof(VillageDoor *) * (size_t)c->all_cap); }
                c->all_doors[c->all_count++] = d;
            }
}

static void village_tick_one(VillageCollection *c, Village *v) {
    World *w = c->world;
    v->tick = c->tick;
    int reset = jr_next_int_n(&w->rand, 50) == 0, changed = 0;
    for (int i = 0; i < v->door_count; i++) {
        VillageDoor *d = v->doors[i];
        if (reset) d->restriction = 0;
        if (is_wood_door(w, d->x, d->y, d->z) && abs(c->tick - d->last_activity) <= 1200) continue;
        v->hx -= d->x; v->hy -= d->y; v->hz -= d->z;
        d->detached = 1;
        memmove(&v->doors[i], &v->doors[i + 1], sizeof(VillageDoor *) * (size_t)(v->door_count - i - 1));
        v->door_count--; i--;
        changed = 1;
    }
    if (changed) update_radius_center(v);
    for (int i = 0; i < v->aggr_count; i++) {
        if (!v->aggr[i].gone && entity_is_alive(v->aggr[i].e) && abs(c->tick - v->aggr[i].time) <= 300) continue;
        memmove(&v->aggr[i], &v->aggr[i + 1], sizeof *v->aggr * (size_t)(v->aggr_count - i - 1));
        v->aggr_count--; i--;
    }
    if (c->tick % 20 == 0) {
        Entity *local[256], **list;   /* every villager counts, however many (audit: 256 entities at most) */
        AABB box = aabb(v->cx - v->radius, v->cy - 4, v->cz - v->radius, v->cx + v->radius, v->cy + 4, v->cz + v->radius);
        int n, k = 0;
        list = living_query_all(w, NULL, box, NULL, NULL, local, 256, &n);
        for (int i = 0; i < n; i++) if (entity_is_type(list[i], "villager")) k++;
        if (list != local) free(list);
        v->num_villagers = k;
        if (k == 0) v->rep_count = 0;   /* playerReputation.clear() */
    }
    if (c->tick % 30 == 0) {
        Entity *local[256], **list;
        AABB box = aabb(v->cx - v->radius, v->cy - 4, v->cz - v->radius, v->cx + v->radius, v->cy + 4, v->cz + v->radius);
        int n, k = 0;
        list = living_query_all(w, NULL, box, NULL, NULL, local, 256, &n);
        for (int i = 0; i < n; i++) if (entity_is_type(list[i], "villager_golem")) k++;
        if (list != local) free(list);
        v->num_golems = k;
    }
    if (v->num_golems < v->num_villagers / 10 && v->door_count > 20 && jr_next_int_n(&w->rand, 7000) == 0) {
        for (int i = 0; i < 10; i++) {
            int x = v->cx + jr_next_int_n(&w->rand, 16) - 8, y = v->cy + jr_next_int_n(&w->rand, 6) - 3, z = v->cz + jr_next_int_n(&w->rand, 16) - 8;
            if (!(dist_sq(v->cx, v->cy, v->cz, x, y, z) < (double)(v->radius * v->radius))) continue;
            BState below = world_get_state(w, x, y - 1, z);
            if (!bs_block(below)->cls->is_top_solid(bs_block(below), below)) continue;
            int clear = 1;
            for (int a = x - 1; a < x + 1 && clear; a++)
                for (int b = y; b < y + 4 && clear; b++)
                    for (int d = z - 1; d < z + 1 && clear; d++)
                        if (blk_is_normal_cube(world_get_state(w, a, b, d))) clear = 0;
            if (!clear) continue;
            Entity *g = entity_create(w, entity_type_by_name("villager_golem"));
            if (g) { entity_set_position(g, x, y, z); world_add_entity(w, g); v->num_golems++; }
            break;
        }
    }
}

void village_tick(World *w) {
    VillageCollection *c = col_for(w);
    c->tick++;
    for (int i = 0; i < c->village_count; i++) village_tick_one(c, c->villages[i]);
    for (int i = 0; i < c->village_count; i++) {
        if (c->villages[i]->door_count > 0) continue;
        /* audit: the removed village was freed, so golems / villagers / the siege holding it saw none; vanilla keeps
         * using the dead object (no longer ticked: its aggressors and reputations freeze) */
        if (c->detached_count == c->detached_cap) {
            c->detached_cap = c->detached_cap ? c->detached_cap * 2 : 4;
            c->detached = xrealloc(c->detached, sizeof(Village *) * (size_t)c->detached_cap);
        }
        c->villages[i]->detached = 1;
        c->detached[c->detached_count++] = c->villages[i];
        memmove(&c->villages[i], &c->villages[i + 1], sizeof(Village *) * (size_t)(c->village_count - i - 1));
        c->village_count--; i--;
    }
    if (c->pos_count > 0) {
        int px = c->positions[0][0], py = c->positions[0][1], pz = c->positions[0][2];
        memmove(&c->positions[0], &c->positions[1], sizeof(c->positions[0]) * (size_t)(c->pos_count - 1));
        c->pos_count--;
        add_doors_around(c, px, py, pz);
    }
    for (int i = 0; i < c->new_count; i++) {
        VillageDoor *d = c->new_doors[i];
        Village *v = village_nearest(w, d->x, d->y, d->z, 32);
        if (!v) {
            v = village_new();
            if (c->village_count == c->village_cap) { c->village_cap = c->village_cap ? c->village_cap * 2 : 8; c->villages = xrealloc(c->villages, sizeof(Village *) * (size_t)c->village_cap); }
            c->villages[c->village_count++] = v;
        }
        village_add_door(v, d);
    }
    c->new_count = 0;
    village_siege_tick(c);   /* WorldServer.tick: the collection tick is immediately followed by the siege tick */
}

VillageDoor *village_nearest_door(Village *v, int x, int y, int z) {
    VillageDoor *best = NULL;
    int bd = 0x7fffffff;
    for (int i = 0; i < v->door_count; i++) {
        int d = village_door_dist_sq(v->doors[i], x, y, z);
        if (d >= bd) continue;
        best = v->doors[i]; bd = d;
    }
    return best;
}

static int passable(World *w, int x, int y, int z) {
    const Block *b = bs_block(world_get_state(w, x, y, z));
    return b->cls->is_passable(b, w, x, y, z);
}

VillageDoor *village_door_info(Village *v, World *w, int x, int y, int z) {
    VillageDoor *best = NULL;
    int bd = 0x7fffffff;
    for (int i = 0; i < v->door_count; i++) {
        VillageDoor *d = v->doors[i];
        int n = village_door_dist_sq(d, x, y, z);
        n = n > 256 ? n * 1000 : d->restriction;
        int dx = FACE_DX[d->inside], dz = FACE_DZ[d->inside];
        if (n >= bd || !passable(w, d->x + dx, d->y, d->z + dz) || !passable(w, d->x - dx, d->y, d->z - dz) ||
            !passable(w, d->x + dx, d->y + 1, d->z + dz) || !passable(w, d->x - dx, d->y + 1, d->z - dz))
            continue;
        best = d; bd = n;
    }
    return best;
}

int village_door_is_inside_side(const VillageDoor *d, int x, int y, int z) {
    (void)y;
    int a = x - d->x, b = z - d->y;   /* vanilla compares z against the door's Y */
    return a * FACE_DX[d->inside] + b * FACE_DZ[d->inside] >= 0;
}

/* Village.addOrRenewAgressor (audit: at most 16 were remembered) */
void village_add_aggressor(Village *v, Entity *e) {
    for (int i = 0; i < v->aggr_count; i++) if (!v->aggr[i].gone && v->aggr[i].e == e) { v->aggr[i].time = v->tick; return; }
    if (v->aggr_count == v->aggr_cap) {
        v->aggr_cap = v->aggr_cap ? v->aggr_cap * 2 : 8;
        v->aggr = xrealloc(v->aggr, sizeof *v->aggr * (size_t)v->aggr_cap);
    }
    memset(&v->aggr[v->aggr_count], 0, sizeof *v->aggr);
    v->aggr[v->aggr_count].e = e;
    v->aggr[v->aggr_count++].time = v->tick;
}

/* Village.findNearestVillageAggressor (the last of equally near ones). A gone aggressor of a detached village can be
 * the nearest; NULL is returned for it, which EntityAIDefendVillage treats exactly like the unsuitable dead entity. */
Entity *village_nearest_aggressor(Village *v, Entity *e) {
    double bd = 1.7976931348623157E308;
    int best = -1;
    for (int i = 0; i < v->aggr_count; i++) {
        const struct VillageAggressor *a = &v->aggr[i];
        double d = a->gone ? (a->x - e->posX) * (a->x - e->posX) + (a->y - e->posY) * (a->y - e->posY) + (a->z - e->posZ) * (a->z - e->posZ)
                           : entity_dist_sq(a->e, e);
        if (d > bd) continue;
        best = i; bd = d;
    }
    return best < 0 || v->aggr[best].gone ? NULL : v->aggr[best].e;
}

/* ------------------------------------------------------------------ Village.playerReputation */
static VillageRep *rep_add(Village *v) {
    v->reps = xrealloc(v->reps, sizeof(VillageRep) * (size_t)(v->rep_count + 1));
    VillageRep *r = &v->reps[v->rep_count++];
    memset(r, 0, sizeof *r);
    return r;
}

static int rep_matches(const VillageRep *r, Entity *p, const char *name) {
    return r->has_uuid ? (r->most == p->uuid_most && r->least == p->uuid_least) : !strcmp(r->name, name);
}

static VillageRep *rep_find(Village *v, Entity *player, int create) {
    if (!v || !player || player->kind != ENT_PLAYER) return NULL;
    char name[40];
    entity_display_name(player, name, sizeof name);
    VillageRep *r = NULL;
    for (int i = 0; i < v->rep_count && !r; i++) if (rep_matches(&v->reps[i], player, name)) r = &v->reps[i];
    if (!r && !create) return NULL;
    if (!r) r = rep_add(v);
    snprintf(r->name, sizeof r->name, "%s", name);
    r->most = player->uuid_most; r->least = player->uuid_least; r->has_uuid = 1;
    return r;
}

static int rep_modify(VillageRep *r, int delta) {
    int n = r->s + delta;
    r->s = n < -30 ? -30 : n > 10 ? 10 : n;   /* MathHelper.clamp(old + n, -30, 10) */
    return r->s;
}

int village_reputation(Village *v, Entity *player) {
    VillageRep *r = rep_find(v, player, 0);
    return r ? r->s : 0;
}

int village_modify_reputation(Village *v, Entity *player, int delta) {
    VillageRep *r = rep_find(v, player, 1);
    return r ? rep_modify(r, delta) : 0;
}

/* EntityVillager.lastBuyingPlayer is a name that outlives the customer; the villager keeps the buyer's UUID */
int village_modify_reputation_uuid(Village *v, int64_t most, int64_t least, int delta) {
    if (!v) return 0;
    for (int i = 0; i < v->rep_count; i++)
        if (v->reps[i].has_uuid && v->reps[i].most == most && v->reps[i].least == least) return rep_modify(&v->reps[i], delta);
    VillageRep *r = rep_add(v);
    r->most = most; r->least = least; r->has_uuid = 1;
    return rep_modify(r, delta);
}

int village_reputation_too_low(Village *v, Entity *player) { return village_reputation(v, player) <= -15; }

void village_set_default_reputation(Village *v, int delta) {
    for (int i = 0; v && i < v->rep_count; i++) rep_modify(&v->reps[i], delta);
}

/* Village.getNearestTargetPlayer: the closest online player whose reputation is too low */
Entity *village_nearest_target_player(Village *v, Entity *e) {
    double bd = 1.7976931348623157E308;
    Entity *best = NULL;
    for (int i = 0; v && i < v->rep_count; i++) {
        if (v->reps[i].s > -15) continue;
        for (int k = 0; k < world_entity_count(e->world); k++) {
            Entity *p = world_entity_at(e->world, k);
            if (p->kind != ENT_PLAYER) continue;
            char name[40];
            entity_display_name(p, name, sizeof name);
            if (!rep_matches(&v->reps[i], p, name)) continue;
            double d = entity_dist_sq(p, e);
            if (d <= bd) { best = p; bd = d; }
            break;
        }
    }
    return best;
}

Village *village_by_id(World *w, int id) {
    if (!id) return NULL;
    VillageCollection *c = col_for(w);
    for (int i = 0; i < c->village_count; i++) if (c->villages[i]->id == id) return c->villages[i];
    for (int i = 0; i < c->detached_count; i++) if (c->detached[i]->id == id) return c->detached[i];
    return NULL;
}

int village_is_mating_season(const Village *v) { return v->no_breed_ticks == 0 || v->tick - v->no_breed_ticks >= 3600; }
void village_end_mating_season(Village *v) { v->no_breed_ticks = v->tick; }

/* An entity leaves the world: live villages drop it (their next tick would, as it is no longer alive); a detached
 * village keeps it as a gone entry at its last position */
void villages_forget_entity(World *w, Entity *gone) {
    VillageCollection *c = col_for(w);
    for (int i = 0; i < c->village_count; i++) {
        Village *v = c->villages[i];
        for (int k = 0; k < v->aggr_count; k++) {
            if (v->aggr[k].gone || v->aggr[k].e != gone) continue;
            memmove(&v->aggr[k], &v->aggr[k + 1], sizeof *v->aggr * (size_t)(v->aggr_count - k - 1));
            v->aggr_count--; k--;
        }
    }
    for (int i = 0; i < c->detached_count; i++) {
        Village *v = c->detached[i];
        for (int k = 0; k < v->aggr_count; k++) {
            if (v->aggr[k].gone || v->aggr[k].e != gone) continue;
            v->aggr[k].gone = 1;
            v->aggr[k].e = NULL;
            v->aggr[k].x = gone->posX; v->aggr[k].y = gone->posY; v->aggr[k].z = gone->posZ;
        }
    }
}

Village *village_at(World *w, int index) {
    VillageCollection *c = col_for(w);
    return index >= 0 && index < c->village_count ? c->villages[index] : NULL;
}

/* ================================================================== VillageSiege
 * Once per night (a 1-in-10 roll made in the narrow celestial-angle window just after 0.5) 20 zombies are spawned on
 * the rim of a village with at least 10 doors, 20 villagers and a settled door list, two ticks apart. */
static int village_pos_within_radius(const Village *v, int x, int y, int z) {
    return dist_sq(v->cx, v->cy, v->cz, x, y, z) < (double)(v->radius * v->radius);
}

static int siege_find_spawn_pos(VillageCollection *c, Village *v, int bx, int by, int bz, int *ox, int *oy, int *oz) {
    World *w = c->world;
    for (int i = 0; i < 10; i++) {
        int x = bx + jr_next_int_n(&w->rand, 16) - 8;
        int y = by + jr_next_int_n(&w->rand, 6) - 3;
        int z = bz + jr_next_int_n(&w->rand, 16) - 8;
        if (!village_pos_within_radius(v, x, y, z)) continue;
        if (!spawner_can_creature_type_spawn_at(0, w, x, y, z)) continue;
        *ox = x; *oy = y; *oz = z;
        return 1;
    }
    return 0;
}

static int siege_try_setup(VillageCollection *c) {
    World *w = c->world;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER || entity_is_spectator(p)) continue;
        Village *v = village_nearest(w, floor_i(p->posX), floor_i(p->posY), floor_i(p->posZ), 1);
        if (!v || v->door_count < 10 || v->tick - v->last_add < 20 || v->num_villagers < 20) continue;
        float f = (float)v->radius;
        int blocked = 0;
        for (int k = 0; k < 10; k++) {
            float f2 = jr_next_float(&w->rand) * (float)(M_PI * 2.0);
            c->siege_x = v->cx + (int)((double)(mh_cos(f2) * f) * 0.9);
            c->siege_y = v->cy;
            c->siege_z = v->cz + (int)((double)(mh_sin(f2) * f) * 0.9);
            blocked = 0;
            for (int j = 0; j < c->village_count; j++) {
                if (c->villages[j] == v) continue;
                if (!village_pos_within_radius(c->villages[j], c->siege_x, c->siege_y, c->siege_z)) continue;
                blocked = 1;
                break;
            }
            if (!blocked) break;
        }
        if (blocked) return 0;
        int x, y, z;
        if (!siege_find_spawn_pos(c, v, c->siege_x, c->siege_y, c->siege_z, &x, &y, &z)) continue;
        c->siege_village = v;
        c->siege_next_spawn = 0;
        c->siege_count = 20;
        return 1;
    }
    return 0;
}

static void siege_spawn_zombie(VillageCollection *c) {
    World *w = c->world;
    Village *v = c->siege_village;
    int x, y, z;
    if (!v || !siege_find_spawn_pos(c, v, c->siege_x, c->siege_y, c->siege_z, &x, &y, &z)) return;
    Entity *e = entity_create(w, entity_type_by_name("zombie"));
    if (!e) return;
    /* VillageSiege.spawnZombie: onInitialSpawn runs on the new zombie still at (0, 0, 0) (regional difficulty there, the
     * chicken-jockey search around the origin), before the yaw roll and the placement (audit: was after, at the spot) */
    entity_after_spawn_init(e);
    entity_set_location_and_angles(e, x, y, z, jr_next_float(&w->rand) * 360.0f, 0.0f);
    world_add_entity(w, e);
    living_set_home(e, v->cx, v->cy, v->cz, v->radius);
}

static void village_siege_tick(VillageCollection *c) {
    World *w = c->world;
    if (world_is_daytime(w)) { c->siege_state = 0; return; }
    if (c->siege_state == 2) return;
    if (c->siege_state == 0) {
        float f = world_get_celestial_angle(w, 0.0f);
        if ((double)f < 0.5 || (double)f > 0.501) return;
        c->siege_state = jr_next_int_n(&w->rand, 10) == 0 ? 1 : 2;
        c->siege_setup = 0;
        if (c->siege_state == 2) return;
    }
    if (c->siege_state == -1) return;
    if (!c->siege_setup) {
        if (!siege_try_setup(c)) return;
        c->siege_setup = 1;
    }
    if (c->siege_next_spawn > 0) { c->siege_next_spawn--; return; }
    c->siege_next_spawn = 2;
    if (c->siege_count > 0) { siege_spawn_zombie(c); c->siege_count--; }
    else c->siege_state = 2;
}
