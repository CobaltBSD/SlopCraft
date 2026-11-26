/* entity.c - Entity base (net.minecraft.entity.Entity): movement and collision, the world entity list and its
 * queries, entity NBT (Entity.writeToNBT / readFromNBT with lossless merging into the loaded compound), chunk
 * entity load/save, World.updateEntities, EntityRenderer.getMouseOver entity ray tracing, the simple world entities
 * (items, falling blocks, primed TNT) and the renderer accessor dispatch. */
#include "mods.h"          /* the mod event bus: inert with no mod loaded */
#include "entity_internal.h"
#include "village.h"
#include "options.h"   /* render distance = the integrated server's view distance (EntityTracker) */
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include "platform.h"     /* plat_time: System.nanoTime for Random() */
#include "gen_biome.h"
#include "server_internal.h"
#include "tile_tick.h"

/* One 16x16 column of the spatial index: the entities whose bounding box centre lies in it, in no particular order. */
typedef struct { int cx, cz; Entity **items; int count, cap; } EGridCell;

typedef struct EntityList {
    Entity **items; int count, cap; int next_id;
    Entity **by_id; int id_cap;      /* open addressing on id */
    /* Spatial index over items, the role of vanilla's per-chunk entity lists (Chunk.entityLists), which
     * World.getEntitiesWithinAABBExcluding and getCollisionBoxes walk instead of the whole loadedEntityList. Without it
     * every entity move and every AI search scanned every loaded entity: O(n^2) a tick, 20 ms at render distance 24.
     * Queries return exactly what the linear scan did, in list order (sorted by list_seq): a cell is filed from the
     * live bb and re-filed whenever bb is rewritten (entity_grid_update), and the query box is widened by the largest
     * half-width any filed entity has had, so every box that can intersect is in a visited cell. */
    EGridCell *cells; int ncells, cells_cap;
    int *cell_hash; int cell_hash_cap;   /* open addressing on (cx, cz): cell index + 1, 0 empty */
    double max_half;
    Entity **players; int nplayers, players_cap, players_dirty;   /* the ENT_PLAYER entries, in list order */
    int nsolid;   /* the listed entities whose type gives other movers a box (solid_join) */
} EntityList;

/* Entity list order (the tie-break the grid query sorts by). Bumped from both threads once the server has one,
 * so the increment is atomic for the same reason the entity id counter's is. */
#if defined(__GNUC__) || defined(__clang__)
#define SC_NEXT_LIST_SEQ() ((unsigned)sc_sync_add_and_fetch(&g_list_seq, 1))
#else
#define SC_NEXT_LIST_SEQ() (++g_list_seq)
#endif
static volatile unsigned g_list_seq;

static uint32_t eg_hash(int cx, int cz) {
    uint32_t h = (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u;
    return h ^ (h >> 15);
}

static void eg_hash_rebuild(EntityList *l, int cap) {
    free(l->cell_hash);
    l->cell_hash = xcalloc((size_t)cap, sizeof(int));
    l->cell_hash_cap = cap;
    for (int i = 0; i < l->ncells; i++) {
        uint32_t k = eg_hash(l->cells[i].cx, l->cells[i].cz) & (uint32_t)(cap - 1);
        while (l->cell_hash[k]) k = (k + 1) & (uint32_t)(cap - 1);
        l->cell_hash[k] = i + 1;
    }
}

static int eg_find_cell(const EntityList *l, int cx, int cz) {
    if (!l->cell_hash_cap) return -1;
    uint32_t k = eg_hash(cx, cz) & (uint32_t)(l->cell_hash_cap - 1);
    for (int idx; (idx = l->cell_hash[k]) != 0; k = (k + 1) & (uint32_t)(l->cell_hash_cap - 1))
        if (l->cells[idx - 1].cx == cx && l->cells[idx - 1].cz == cz) return idx - 1;
    return -1;
}

static int eg_is_filed(const EntityList *l, const Entity *e) {
    int c = e->grid_cell - 1;
    return c >= 0 && c < l->ncells && e->grid_slot >= 0 && e->grid_slot < l->cells[c].count && l->cells[c].items[e->grid_slot] == e;
}

static void eg_cell_of(const Entity *e, int *cx, int *cz, double *half) {
    double x = (e->bb.minX + e->bb.maxX) * 0.5, z = (e->bb.minZ + e->bb.maxZ) * 0.5;
    /* a non-finite box never intersects anything; park it in cell (0, 0) */
    if (!(x > -3.0e7 && x < 3.0e7)) x = 0.0;
    if (!(z > -3.0e7 && z < 3.0e7)) z = 0.0;
    *cx = floor_i(x) >> 4;
    *cz = floor_i(z) >> 4;
    double hx = (e->bb.maxX - e->bb.minX) * 0.5, hz = (e->bb.maxZ - e->bb.minZ) * 0.5;
    double h = hx > hz ? hx : hz;
    *half = h >= 0.0 && h < 3.0e7 ? h : 0.0;
}

static void eg_unfile(EntityList *l, Entity *e) {
    if (!eg_is_filed(l, e)) { e->grid_cell = 0; return; }
    EGridCell *c = &l->cells[e->grid_cell - 1];
    Entity *last = c->items[--c->count];
    if (last != e) { c->items[e->grid_slot] = last; last->grid_slot = e->grid_slot; }
    e->grid_cell = 0;
}

static void eg_file_all(EntityList *l);

static void eg_grow(EntityList *l, int cap) {
    l->cells_cap = cap;
    l->cells = xrealloc(l->cells, sizeof(EGridCell) * (size_t)cap);
    eg_hash_rebuild(l, cap * 2);
}

static void eg_file(EntityList *l, Entity *e) {
    int cx, cz;
    double half;
    eg_cell_of(e, &cx, &cz, &half);
    if (half > l->max_half) l->max_half = half;
    int ci = eg_find_cell(l, cx, cz);
    if (ci < 0) {
        if (l->ncells == l->cells_cap) {
            /* full: drop the empty cells first (entities that walked away leave them behind), grow if that is not enough */
            int used = 0;
            for (int i = 0; i < l->ncells; i++) used += l->cells[i].count > 0;
            if (used * 2 > l->cells_cap || l->cells_cap == 0) {
                eg_grow(l, l->cells_cap ? l->cells_cap * 2 : 256);
            } else {
                eg_file_all(l);   /* compacts, then files everything in the list, e included if it is listed */
                if (eg_is_filed(l, e)) return;
            }
        }
        ci = l->ncells++;
        EGridCell *c = &l->cells[ci];
        c->cx = cx; c->cz = cz; c->items = NULL; c->count = c->cap = 0;
        uint32_t k = eg_hash(cx, cz) & (uint32_t)(l->cell_hash_cap - 1);
        while (l->cell_hash[k]) k = (k + 1) & (uint32_t)(l->cell_hash_cap - 1);
        l->cell_hash[k] = ci + 1;
    }
    EGridCell *c = &l->cells[ci];
    if (c->count == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 8;
        c->items = xrealloc(c->items, sizeof(Entity *) * (size_t)c->cap);
    }
    e->grid_cell = ci + 1;
    e->grid_slot = c->count;
    c->items[c->count++] = e;
}

/* Rebuilds the index from the list: the empty cells go, every listed entity is filed from its current bb. */
static void eg_file_all(EntityList *l) {
    for (int i = 0; i < l->ncells; i++) free(l->cells[i].items);
    l->ncells = 0;
    /* room for one cell per entity and one more, so no eg_file below needs to compact again */
    int cap = l->cells_cap ? l->cells_cap : 256;
    while (cap < l->count + 1) cap *= 2;
    if (cap != l->cells_cap) eg_grow(l, cap);
    memset(l->cell_hash, 0, sizeof(int) * (size_t)l->cell_hash_cap);
    for (int i = 0; i < l->count; i++) l->items[i]->grid_cell = 0;
    for (int i = 0; i < l->count; i++) eg_file(l, l->items[i]);
}

/* Called wherever an entity's bb is rewritten (set position / size, move, the hanging and shulker boxes). */
void entity_grid_update(Entity *e) {
    World *w = e->world;
    if (!w || !w->entities) return;
    EntityList *l = w->entities;
    if (!eg_is_filed(l, e)) return;   /* not in this world's list (being created, a detached copy, a display entity) */
    int cx, cz;
    double half;
    eg_cell_of(e, &cx, &cz, &half);
    if (half > l->max_half) l->max_half = half;
    const EGridCell *c = &l->cells[e->grid_cell - 1];
    if (c->cx == cx && c->cz == cz) return;
    eg_unfile(l, e);
    eg_file(l, e);
}

static int seq_cmp(const void *a, const void *b) {
    unsigned x = (*(Entity *const *)a)->list_seq, y = (*(Entity *const *)b)->list_seq;
    return x < y ? -1 : x > y;
}

/* [player agent] World.getEntitiesWithinAABB / getEntitiesInAABBexcluding: the chunks floor((minX - 2) / 16) ..
 * ceil((maxX + 2) / 16) - 1 (x outer, z inner), in each the sections floor((minY - 2) / 16) .. floor((maxY + 2) / 16)
 * clamped to 0..15 bottom up, in each the entities in the order they were filed - an entity is found by the section
 * its position put it in, not by its box (so a very large one is missed where vanilla misses it) */
static int chunk_order_cmp(const void *a, const void *b) {
    const Entity *x = *(Entity *const *)a, *y = *(Entity *const *)b;
    if (x->chunk_x != y->chunk_x) return x->chunk_x < y->chunk_x ? -1 : 1;
    if (x->chunk_z != y->chunk_z) return x->chunk_z < y->chunk_z ? -1 : 1;
    if (x->chunk_y != y->chunk_y) return x->chunk_y < y->chunk_y ? -1 : 1;
    return x->chunk_seq < y->chunk_seq ? -1 : x->chunk_seq > y->chunk_seq;
}
static int vanilla_chunk_order(Entity **v, int n, AABB box) {
    int cx0 = floor_i((box.minX - 2.0) / 16.0), cx1 = ceil_i((box.maxX + 2.0) / 16.0);
    int cz0 = floor_i((box.minZ - 2.0) / 16.0), cz1 = ceil_i((box.maxZ + 2.0) / 16.0);
    int sy0 = floor_i((box.minY - 2.0) / 16.0), sy1 = floor_i((box.maxY + 2.0) / 16.0);
    sy0 = sy0 < 0 ? 0 : sy0 > 15 ? 15 : sy0;
    sy1 = sy1 < 0 ? 0 : sy1 > 15 ? 15 : sy1;
    int m = 0;
    for (int i = 0; i < n; i++) {
        Entity *e = v[i];
        if (e->chunk_x < cx0 || e->chunk_x >= cx1 || e->chunk_z < cz0 || e->chunk_z >= cz1) continue;
        if (e->chunk_y < sy0 || e->chunk_y > sy1) continue;
        /* lightning bolts are World.weatherEffects, in no chunk list */
        if (e->kind == ENT_MISC && e->type && (e->type->flags & ETF_NO_SAVE) && entity_is_type(e, "lightning_bolt")) continue;
        v[m++] = e;
    }
    if (m > 1) qsort(v, (size_t)m, sizeof(Entity *), chunk_order_cmp);
    return m;
}

/* Chunk.addEntity: chunkCoordX / Y / Z from the position (Y clamped to the 16 sections) and the end of that section's
 * list */
static volatile unsigned g_chunk_seq;
static void entity_file_in_chunk(Entity *e) {
    int sy = floor_i(e->posY / 16.0);
    e->chunk_x = floor_i(e->posX / 16.0);
    e->chunk_z = floor_i(e->posZ / 16.0);
    e->chunk_y = sy < 0 ? 0 : sy > 15 ? 15 : sy;
#if defined(__GNUC__) || defined(__clang__)
    e->chunk_seq = (unsigned)sc_sync_add_and_fetch(&g_chunk_seq, 1);
#else
    e->chunk_seq = ++g_chunk_seq;
#endif
}

/* World.updateEntityWithOptionalForce's chunk step: when the position's chunk or (unclamped) section differs from the
 * filed one and the new chunk is loaded, the entity is taken out and filed again at the end of the new section */
static void entity_refile_in_chunk(World *w, Entity *e) {
    int ncx = floor_i(e->posX / 16.0), ncz = floor_i(e->posZ / 16.0), ny = floor_i(e->posY / 16.0);
    if (ncx == e->chunk_x && ncz == e->chunk_z && ny == e->chunk_y) return;
    if (world_get_chunk_if_loaded(w, ncx, ncz)) entity_file_in_chunk(e);
}

/* The listed entities (dead ones included) whose bb intersects box, in list order, into a scratch array that stays
 * valid until the next query. */
/* The query scratch buffer. Thread-local: once the integrated server has a thread of its own (server.h), the
 * client is querying its WorldClient's grid while the server queries its WorldServer's, and one shared buffer
 * means each hands back the other's entities - which is a dangling pointer as soon as one of them is freed. */
static SC_THREAD_LOCAL Entity **g_eg_buf;
static SC_THREAD_LOCAL int g_eg_cap;

typedef struct { ItemStack st; double x, y, z, mx, my, mz; int delay, has_motion; } DropCapture;
static SC_THREAD_LOCAL DropCapture *t_cap;   /* entity_drops_capture_begin */
static SC_THREAD_LOCAL int t_cap_n, t_cap_cap;

/* entity_move_impl's collision box lists, this thread's (entity_thread_exit frees them) */
static SC_THREAD_LOCAL BoxList t_move_lists[2];
static SC_THREAD_LOCAL int t_move_lists_busy;

void entity_thread_exit(void) {   /* world.h */
    free(t_move_lists[0].boxes);
    free(t_move_lists[1].boxes);
    memset(t_move_lists, 0, sizeof t_move_lists);
    free(g_eg_buf);
    g_eg_buf = NULL;
    g_eg_cap = 0;
    free(t_cap);
    t_cap = NULL;
    t_cap_n = t_cap_cap = 0;
}
static void eg_push(Entity *e, int *n) {
    if (*n == g_eg_cap) {
        g_eg_cap = g_eg_cap ? g_eg_cap * 2 : 256;
        g_eg_buf = xrealloc(g_eg_buf, sizeof(Entity *) * (size_t)g_eg_cap);
    }
    g_eg_buf[(*n)++] = e;
}
static int eg_query(EntityList *l, AABB box, Entity ***out) {
    int n = 0;
    *out = NULL;
    double r = l->max_half + 1e-7;
    double x0 = box.minX - r, x1 = box.maxX + r, z0 = box.minZ - r, z1 = box.maxZ + r;
    double span = (x1 - x0) * (1.0 / 16.0) + 2.0, spanz = (z1 - z0) * (1.0 / 16.0) + 2.0;
    /* A box wider than the populated cells (a command selector's whole-world volume) is cheaper as the plain scan.
     * So is one near the world's edge: eg_cell_of parks centres past 3e7 in cell (0, 0), and such an entity can only
     * reach a box inside 2.9e7 with a half-width of 1e6, which makes every query take this branch. */
    if (!(span * spanz <= (double)l->ncells + 16.0) || !(x0 > -2.9e7 && x1 < 2.9e7 && z0 > -2.9e7 && z1 < 2.9e7)) {
        for (int i = 0; i < l->count; i++) if (aabb_intersects(l->items[i]->bb, box)) eg_push(l->items[i], &n);
        *out = g_eg_buf;
        return vanilla_chunk_order(g_eg_buf, n, box);
    }
    int cx0 = floor_i(x0) >> 4, cx1 = floor_i(x1) >> 4, cz0 = floor_i(z0) >> 4, cz1 = floor_i(z1) >> 4;
    for (int cx = cx0; cx <= cx1; cx++)
        for (int cz = cz0; cz <= cz1; cz++) {
            int ci = eg_find_cell(l, cx, cz);
            if (ci < 0) continue;
            const EGridCell *c = &l->cells[ci];
            for (int i = 0; i < c->count; i++) if (aabb_intersects(c->items[i]->bb, box)) eg_push(c->items[i], &n);
        }
    /* The hits into list order, as the linear scan above finds them, was a sort that cannot change the answer:
     * vanilla_chunk_order sorts them again by chunk_order_cmp, whose last key, chunk_seq, is a different number for
     * every filing (an atomic counter), so the order it gives is the same whatever order it is handed. SC_EGRID_ONESORT=0
     * sorts twice as before; SC_EGRID_CHECK=1 compares every answer with the linear scan's. */
    static int onesort = -1;
    if (onesort < 0) {
        const char *e = getenv("SC_EGRID_ONESORT");
        onesort = !(e && *e && atoi(e) == 0);
    }
    if (n > 1 && !onesort) qsort(g_eg_buf, (size_t)n, sizeof(Entity *), seq_cmp);
    *out = g_eg_buf;
    return vanilla_chunk_order(g_eg_buf, n, box);
}

/* SC_EGRID_CHECK=1: every query is compared with the linear scan it replaces (a debugging aid for the index). */
static void eg_check(EntityList *l, AABB box, Entity **got, int n) {
    static int on = -1;
    if (on < 0) on = getenv("SC_EGRID_CHECK") != NULL;
    if (!on) return;
    Entity **want = xmalloc(sizeof(Entity *) * (size_t)(l->count + 1));
    int m = 0, bad = 0;
    for (int i = 0; i < l->count; i++) if (aabb_intersects(l->items[i]->bb, box)) want[m++] = l->items[i];
    m = vanilla_chunk_order(want, m, box);
    for (int i = 0; i < m && !bad; i++) bad = i >= n || got[i] != want[i];
    free(want);
    if (bad || m != n) log_warn("entity grid: query mismatch (%d from the index)", n);
}

/* eg_query into the caller's array (or a malloc'd one when it does not fit; free it when it is not `local`), for
 * callers that run code during the walk that may query again */
static Entity **eg_query_copy(EntityList *l, AABB box, Entity **local, int local_cap, int *n) {
    Entity **cand;
    int nc = eg_query(l, box, &cand);
    eg_check(l, box, cand, nc);
    Entity **c = nc <= local_cap ? local : xmalloc(sizeof(Entity *) * (size_t)nc);
    if (nc) memcpy(c, cand, sizeof(Entity *) * (size_t)nc);
    *n = nc;
    return c;
}

static void players_refresh(EntityList *l) {
    if (!l->players_dirty) return;
    l->players_dirty = 0;
    l->nplayers = 0;
    for (int i = 0; i < l->count; i++) {
        if (l->items[i]->kind != ENT_PLAYER) continue;
        if (l->nplayers == l->players_cap) {
            l->players_cap = l->players_cap ? l->players_cap * 2 : 8;
            l->players = xrealloc(l->players, sizeof(Entity *) * (size_t)l->players_cap);
        }
        l->players[l->nplayers++] = l->items[i];
    }
}

/* World.playerEntities: the player entries of the entity list, in list order */
int world_player_count(World *w) {
    if (!w || !w->entities) return 0;
    players_refresh(w->entities);
    return w->entities->nplayers;
}
Entity *world_player_at(World *w, int i) { return w->entities->players[i]; }

/* The list's count of entities that can add a box to another's move (entity_collect_collision_boxes: a boat, a
 * shulker, a minecart, a mod entity with a solid box). A type's solid_box is fixed when the type is registered (a
 * Forge entity's own table is a copy of its type's), and an entity's type when it is made, so what an entity counted
 * as on joining is what it counts as on leaving; leaving clears the mark, so a count can only err high. */
static void solid_join(EntityList *l, Entity *e) {
    e->list_solid = e->type && entity_vt(e)->solid_box != NULL;
    l->nsolid += e->list_solid;
}
static void solid_leave(EntityList *l, Entity *e) {
    l->nsolid -= e->list_solid;
    e->list_solid = 0;
}

EventHooks g_event_hooks;
ItemStack g_entity_empty_stack;
/* Entity.nextEntityID: the Entity constructor (entity_init) hands out the id from one counter shared by every world
 * (ids start at 1 here because 0 means "none" in several accessors). EntitySquid seeds its Random with 1 + id. */
/* Entity.nextEntityID. Two threads hand out ids once single player runs split with a server thread (server.h):
 * the server for its own entities, the client for the ones a spawn packet tells it about (which are then given
 * the server's id by world_add_entity_id, but the counter has moved either way). One increment, atomic where the
 * compiler has the builtin; the sequence is unchanged for a single-threaded run, so nothing in the parity hashes
 * moves. */
#if defined(__GNUC__) || defined(__clang__)
#define SC_NEXT_ENTITY_ID() sc_sync_add_and_fetch(&g_next_entity_id, 1)
#else
#define SC_NEXT_ENTITY_ID() (++g_next_entity_id)
#endif
static volatile int g_next_entity_id;

/* vanilla's parts of a multi-part entity take the ids after their parent's, as their constructors run in its */
void entity_reserve_ids(int n) { while (n-- > 0) (void)SC_NEXT_ENTITY_ID(); }

/* Entity.getParts */
int entity_parts(Entity *e, Entity ***out) {
    if (!e || !e->type || e->kind == ENT_PLAYER) return 0;
    const EntityVT *vt = entity_vt(e);
    return vt->parts ? vt->parts(e, out) : 0;
}

/* a multi-part entity joining a world: its parts are in that world, numbered after it (WorldServer.onEntityAdded
 * registers them by id; NetHandlerPlayClient.handleSpawnMob shifts the client's part ids by the server's id) */
static void parts_join(World *w, Entity *e) {
    Entity **parts;
    int n = entity_parts(e, &parts);
    for (int i = 0; i < n; i++) { parts[i]->world = w; parts[i]->id = e->id + 1 + i; }
}

static EntityList *elist(World *w) {
    if (!w->entities) w->entities = xcalloc(1, sizeof(EntityList));
    return w->entities;
}

/* ------------------------------------------------------------------ id index */
static void id_insert(EntityList *l, Entity *e) {
    if ((l->count + 1) * 2 > l->id_cap) {
        int ncap = l->id_cap ? l->id_cap * 2 : 256;
        Entity **n = xcalloc((size_t)ncap, sizeof(Entity *));
        for (int i = 0; i < l->id_cap; i++) {
            Entity *o = l->by_id[i];
            if (!o || o == (Entity *)l) continue;
            uint32_t k = ((uint32_t)o->id * 2654435761u) & (uint32_t)(ncap - 1);
            while (n[k]) k = (k + 1) & (uint32_t)(ncap - 1);
            n[k] = o;
        }
        free(l->by_id);
        l->by_id = n;
        l->id_cap = ncap;
    }
    uint32_t k = ((uint32_t)e->id * 2654435761u) & (uint32_t)(l->id_cap - 1);
    while (l->by_id[k] && l->by_id[k] != (Entity *)l) k = (k + 1) & (uint32_t)(l->id_cap - 1);
    l->by_id[k] = e;
}

static void id_remove(EntityList *l, Entity *e) {
    if (!l->id_cap) return;
    uint32_t k = ((uint32_t)e->id * 2654435761u) & (uint32_t)(l->id_cap - 1);
    while (l->by_id[k]) {
        if (l->by_id[k] == e) { l->by_id[k] = (Entity *)l; return; }   /* tombstone */
        k = (k + 1) & (uint32_t)(l->id_cap - 1);
    }
}

static Entity *id_lookup(EntityList *l, int id) {
    uint32_t k = ((uint32_t)id * 2654435761u) & (uint32_t)(l->id_cap - 1);
    for (int n = 0; n < l->id_cap && l->by_id[k]; n++) {
        Entity *e = l->by_id[k];
        if (e != (Entity *)l && e->id == id) return e;
        k = (k + 1) & (uint32_t)(l->id_cap - 1);
    }
    return NULL;
}

/* World.getEntityByID: the entities of the world and the parts of its multi-part entities, whose ids follow their
 * parent's (WorldServer.onEntityAdded adds them to entitiesById; the client numbers them from the spawn packet) */
static SC_THREAD_LOCAL Entity *g_pending_entity;   /* [fgmisc] world_entity_pending */
void world_entity_pending(Entity *e) { g_pending_entity = e; }

Entity *world_entity_by_id(World *w, int id) {
    if (g_pending_entity && g_pending_entity->world == w && g_pending_entity->id == id) return g_pending_entity;
    if (!w || !w->entities || !w->entities->id_cap) return NULL;
    EntityList *l = w->entities;
    Entity *e = id_lookup(l, id);
    if (e) return e;
    for (int k = 1; k <= 8; k++) {
        Entity *p = id_lookup(l, id - k), **parts;
        if (!p) continue;
        int n = entity_parts(p, &parts);
        if (k <= n && parts[k - 1]->id == id) return parts[k - 1];
    }
    return NULL;
}

static void id_rebuild(EntityList *l) {
    memset(l->by_id, 0, sizeof(Entity *) * (size_t)l->id_cap);
    int c = l->count; l->count = 0;
    for (int i = 0; i < c; i++) { id_insert(l, l->items[i]); l->count++; }
}

/* ------------------------------------------------------------------ list */
int world_entity_count(World *w) { return w->entities ? w->entities->count : 0; }
Entity *world_entity_at(World *w, int i) { return w->entities->items[i]; }

Entity *world_add_entity(World *w, Entity *e) {
    EntityList *l = elist(w);
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->items = xrealloc(l->items, sizeof(Entity *) * (size_t)l->cap);
    }
    if (!e->id) e->id = SC_NEXT_ENTITY_ID();   /* normally already set by entity_init (Entity.nextEntityID) */
    e->world = w;
    parts_join(w, e);
    entity_file_in_chunk(e);   /* Chunk.addEntity: chunkCoordX / Y / Z */
    id_insert(l, e);
    l->items[l->count++] = e;
    e->list_seq = SC_NEXT_LIST_SEQ();
    solid_join(l, e);
    eg_unfile(l, e);
    eg_file(l, e);
    l->players_dirty = 1;
    w->entity_gen++;   /* (every change to the list: pathfinding.c's candidates) */
    /* EntityJoinWorldEvent, on the logical server: a cancelled entity is removed before it ever ticks */
    if (!w->is_remote && !mods_event_entity_spawn(w, e)) entity_set_dead(e);
    /* World.onEntityAdded -> ServerWorldEventHandler.onEntityAdded -> EntityTracker.track, for a server's world */
    if (!w->is_remote && !e->isDead) sv_track_entity_added(w, e);
    return e;
}

/* multiplayer: the server's entity id instead of a local one (ids of a remote world all come from the server) */
Entity *world_add_entity_id(World *w, Entity *e, int id) {
    EntityList *l = elist(w);
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->items = xrealloc(l->items, sizeof(Entity *) * (size_t)l->cap);
    }
    e->id = id;
    e->world = w;
    parts_join(w, e);
    entity_file_in_chunk(e);
    id_insert(l, e);
    l->items[l->count++] = e;
    e->list_seq = SC_NEXT_LIST_SEQ();
    solid_join(l, e);
    eg_unfile(l, e);
    eg_file(l, e);
    l->players_dirty = 1;
    w->entity_gen++;
    /* a server moving a player between its worlds keeps the id; the new world's tracker takes it on (onEntityAdded) */
    if (!w->is_remote && !e->isDead) sv_track_entity_added(w, e);
    return e;
}

Player *entity_player(Entity *e) { return e && e->kind == ENT_PLAYER ? e->player : NULL; }

/* Clears every pointer other entities hold to `gone` (targets, riders, AI task state). */
volatile unsigned g_entity_riding_epoch;

/* what one other entity o holds of gone, cleared (entity_forget_references' loop body) */
static void forget_in(Entity *o, Entity *gone) {
    if (o->riding == gone) { o->riding = NULL; entity_riding_changed(); }
    for (int k = 0; k < o->passenger_count; k++) {
        if (o->passengers[k] != gone) continue;
        memmove(&o->passengers[k], &o->passengers[k + 1], sizeof(Entity *) * (size_t)(o->passenger_count - k - 1));
        o->passenger_count--; k--;
        entity_riding_changed();
    }
    Living *lv = o->lv;
    if (lv) {
        if (lv->attacking_player == gone) lv->attacking_player = NULL;
        if (lv->revenge_target == gone) lv->revenge_target = NULL;
        if (lv->last_attacked == gone) lv->last_attacked = NULL;
        if (lv->attack_target == gone) lv->attack_target = NULL;
        if (lv->leash_holder == gone) leash_clear(o, 1, 1);
        for (int k = 0; k < lv->seen_count; k++) if (lv->seen[k] == gone) lv->seen[k] = NULL;
        for (int k = 0; k < lv->unseen_count; k++) if (lv->unseen[k] == gone) lv->unseen[k] = NULL;
        for (int k = 0; k < lv->task_count; k++) {
            AITask *t = &lv->tasks[k];
            if (t->target == gone || t->target2 == gone) {
                if (t->using_) { t->using_ = 0; if (t->target == gone) t->target = NULL; if (t->target2 == gone) t->target2 = NULL; if (t->cls->reset) t->cls->reset(o, t); }
                if (t->target == gone) t->target = NULL;
                if (t->target2 == gone) t->target2 = NULL;
            }
        }
        for (int k = 0; k < lv->ttask_count; k++) {
            AITask *t = &lv->ttasks[k];
            if (t->target == gone || t->target2 == gone) {
                if (t->using_) { t->using_ = 0; if (t->target == gone) t->target = NULL; if (t->target2 == gone) t->target2 = NULL; if (t->cls->reset) t->cls->reset(o, t); }
                if (t->target == gone) t->target = NULL;
                if (t->target2 == gone) t->target2 = NULL;
            }
        }
    }
    const EntityVT *vt = o->type || o->kind == ENT_PLAYER ? entity_vt(o) : NULL;
    if (vt && vt->forget) vt->forget(o, gone);
}

/* what entity_forget_references does for gone itself before the other entities: its parts first (a multi-part
 * entity's parts go with it: nothing may keep pointing at them either), then World.onEntityRemoved - the EntityTracker
 * keeps an Entity * per entry and this is the last moment it is valid, the caller frees it next (server.h) - and the
 * villages' aggressors */
void entity_forget_references(World *w, Entity *gone) {
    if (!w || !w->entities) return;
    Entity **parts;
    int np = entity_parts(gone, &parts);
    for (int k = 0; k < np; k++) entity_forget_references(w, parts[k]);
    sv_track_entity_removed(w, gone);
    villages_forget_entity(w, gone);
    EntityList *l = w->entities;
    for (int i = 0; i < l->count; i++) {
        Entity *o = l->items[i];
        if (o == gone) continue;
        forget_in(o, gone);
    }
}

/* [simperf] entity_forget_references(w, gone[i]) for i = 0..n-1, as those n calls in a row do it - the same calls of
 * forget_in, the tracker and the villages, in the same order - in O(n + entities) instead of O(n * entities): the
 * world's entities are looked at once, against a set of the gone ones (and their parts), and only those that hold one
 * of them are visited for each. The others' visits did nothing: forget_in changes an entity only where it holds the
 * gone one, and what a visit runs (an AI task's resetTask, leash_clear's lead drop) changes that entity's own state,
 * never makes another entity point at a removed one, which are out of the world's list by now. vt->forget is not
 * readable from outside, so an entity whose type has one (the firework rocket) is always visited. */
static int forget_set_has(const Entity *const *set, unsigned mask, const Entity *p) {
    for (unsigned h = (unsigned)((((uintptr_t)p >> 4) * 2654435761u) & mask); set[h]; h = (h + 1) & mask)
        if (set[h] == p) return 1;
    return 0;
}
static int forget_holds(const Entity *o, const Entity *const *set, unsigned mask) {
#define HELD(p) ((p) && forget_set_has(set, mask, (p)))
    if (HELD(o->riding)) return 1;
    for (int k = 0; k < o->passenger_count; k++) if (HELD(o->passengers[k])) return 1;
    const Living *lv = o->lv;
    if (lv) {
        if (HELD(lv->attacking_player) || HELD(lv->revenge_target) || HELD(lv->last_attacked) || HELD(lv->attack_target) ||
            HELD(lv->leash_holder))
            return 1;
        for (int k = 0; k < lv->seen_count; k++) if (HELD(lv->seen[k])) return 1;
        for (int k = 0; k < lv->unseen_count; k++) if (HELD(lv->unseen[k])) return 1;
        for (int k = 0; k < lv->task_count; k++) if (HELD(lv->tasks[k].target) || HELD(lv->tasks[k].target2)) return 1;
        for (int k = 0; k < lv->ttask_count; k++) if (HELD(lv->ttasks[k].target) || HELD(lv->ttasks[k].target2)) return 1;
    }
#undef HELD
    const EntityVT *vt = o->type || o->kind == ENT_PLAYER ? entity_vt((Entity *)o) : NULL;
    return vt && vt->forget;
}

static void forget_expand(Entity *gone, Entity ***v, int *n, int *cap) {
    Entity **parts;
    int np = entity_parts(gone, &parts);
    for (int k = 0; k < np; k++) forget_expand(parts[k], v, n, cap);
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 64; *v = xrealloc(*v, sizeof **v * (size_t)*cap); }
    (*v)[(*n)++] = gone;
}

static void forget_references_batch(World *w, Entity **gone, int n) {
    if (!w || !w->entities || n <= 0) return;
    if (n == 1) { entity_forget_references(w, gone[0]); return; }
    Entity **g = NULL;   /* the order entity_forget_references meets them in: each one's parts, then itself */
    int ng = 0, gcap = 0;
    for (int i = 0; i < n; i++) forget_expand(gone[i], &g, &ng, &gcap);
    int scap = 16;
    while (scap < ng * 2) scap *= 2;
    const Entity **set = xcalloc((size_t)scap, sizeof *set);
    for (int i = 0; i < ng; i++) {
        unsigned h = (unsigned)((((uintptr_t)g[i] >> 4) * 2654435761u) & (unsigned)(scap - 1));
        while (set[h] && set[h] != g[i]) h = (h + 1) & (unsigned)(scap - 1);
        set[h] = g[i];
    }
    EntityList *l = w->entities;
    Entity **holders = NULL;
    int nh = 0;
    for (int i = 0; i < l->count; i++) {
        Entity *o = l->items[i];
        if (!forget_holds(o, set, (unsigned)scap - 1)) continue;
        if (!holders) holders = xmalloc(sizeof *holders * (size_t)l->count);
        holders[nh++] = o;
    }
    for (int i = 0; i < ng; i++) {
        sv_track_entity_removed(w, g[i]);
        villages_forget_entity(w, g[i]);
        for (int k = 0; k < nh; k++) if (holders[k] != g[i]) forget_in(holders[k], g[i]);
    }
    free(holders);
    free(set);
    free(g);
}

void world_remove_entity_ptr(World *w, Entity *e) {
    if (!w || !w->entities) return;
    EntityList *l = w->entities;
    for (int i = 0; i < l->count; i++) {
        if (l->items[i] != e) continue;
        id_remove(l, e);
        eg_unfile(l, e);
        solid_leave(l, e);
        l->players_dirty = 1;
        w->entity_gen++;
        memmove(&l->items[i], &l->items[i + 1], sizeof(Entity *) * (size_t)(l->count - i - 1));
        l->count--;
        entity_forget_references(w, e);
        if (e->riding) entity_dismount(e);
        return;
    }
}

/* The EntityLivingBase part of an entity (also used by player_free: the local Player owns one too) */
void entity_free_living(Entity *e) {
    Living *lv = e->lv;
    if (lv) {
        for (int i = 0; i < 2; i++) stack_free(&lv->hands[i]);
        for (int i = 0; i < 4; i++) stack_free(&lv->armor[i]);
        for (int i = 0; i < lv->task_count; i++) path_free(lv->tasks[i].path);
        for (int i = 0; i < lv->ttask_count; i++) path_free(lv->ttasks[i].path);
        free(lv->tasks); free(lv->ttasks);
        path_free(lv->nav.path);
        nbt_free(lv->leash_nbt);
        nbt_free(lv->shoulder[0]);
        nbt_free(lv->shoulder[1]);
        if (lv->equip_seen) { for (int i = 0; i < 6; i++) stack_free(&lv->equip_seen[i]); free(lv->equip_seen); }
        void combat_tracker_free(struct CombatTracker *t);   /* combat.c */
        combat_tracker_free(lv->combat);
        for (int i = 0; i < ATTR_COUNT; i++) free(lv->attr[i].mods);
        free(lv);
        e->lv = NULL;
    }
}

void entity_free(Entity *e) {
    if (!e || (e->kind == ENT_PLAYER && e->player)) return;   /* network players (no Player) are plain entities */
    if (e->riding) entity_dismount(e);
    while (e->passenger_count > 0) {
        Entity *p = e->passengers[e->passenger_count - 1];
        if (p->riding == e) entity_dismount(p);
        else { e->passenger_count--; entity_riding_changed(); }
    }
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->free_data) vt->free_data(e);
    }
    stack_free(&e->item);
    free(e->passengers);
    entity_free_living(e);
    nbt_free(e->raw_nbt);
    free(e->custom_name);
    free(e->item_owner);
    free(e->item_thrower);
    free(e->data);
    free(e->forge);
    free(e);
}

void world_remove_dead_entities(World *w) {
    EntityList *l = elist(w);
    int any = 0;
    for (int i = 0; i < l->count; i++) if (l->items[i]->isDead && !l->items[i]->player) { any = 1; break; }
    if (!any) return;
    for (int i = 0; i < l->count; i++) {
        Entity *e = l->items[i];
        if (!e->isDead || e->player) continue;
        if (e->riding) entity_dismount(e);
        entity_remove_passengers(e);
    }
    int j = 0;
    Entity **dead = NULL; int nd = 0, dcap = 0;
    for (int i = 0; i < l->count; i++) {
        Entity *e = l->items[i];
        if (e->isDead && !e->player) {
            if (nd == dcap) { dcap = dcap ? dcap * 2 : 64; dead = xrealloc(dead, sizeof(Entity *) * (size_t)dcap); }
            dead[nd++] = e;
            eg_unfile(l, e);
            solid_leave(l, e);
            l->players_dirty = 1;
            w->entity_gen++;
            continue;
        }
        l->items[j++] = e;
    }
    l->count = j;
    forget_references_batch(w, dead, nd);   /* [simperf] entity_forget_references of each, in this order */
    for (int i = 0; i < nd; i++) entity_free(dead[i]);
    free(dead);
    id_rebuild(l);
}

/* [player agent] one dead entity out of the world now (World.updateEntities' removeEntity + onEntityRemoved); its
 * index in the list, or INT_MAX when it was not removed */
static int remove_dead_now(World *w, Entity *e, int hint) {
    EntityList *l = elist(w);
    int at = -1;   /* [simperf] hint: where the caller just had it (an entity is in the list once) */
    if (hint >= 0 && hint < l->count && l->items[hint] == e) at = hint;
    else for (int i = 0; i < l->count; i++) if (l->items[i] == e) { at = i; break; }
    if (at < 0 || e->player) return 0x7fffffff;
    if (e->riding) entity_dismount(e);
    entity_remove_passengers(e);
    id_remove(l, e);
    eg_unfile(l, e);
    solid_leave(l, e);
    l->players_dirty = 1;
    w->entity_gen++;
    memmove(&l->items[at], &l->items[at + 1], sizeof(Entity *) * (size_t)(l->count - at - 1));
    l->count--;
    entity_forget_references(w, e);
    entity_free(e);
    return at;
}

/* the same chunk step for the entities of a client world (WorldClient.updateEntities) */
void entity_chunk_refile(World *w, Entity *e) { entity_refile_in_chunk(w, e); }

void world_free_entities(World *w) {
    if (!w->entities) {   /* a world nobody has been in (the End of a session in the overworld) still has villages */
        villages_free(w);
        return;
    }
    w->entity_gen++;
    EntityList *l = w->entities;
    for (int i = 0; i < l->count; i++) {
        Entity *e = l->items[i];
        if (!e->player) { entity_free(e); continue; }
        e->riding = NULL; e->passenger_count = 0;
        e->list_solid = 0;
        entity_riding_changed();
        if (e->lv) { e->lv->attacking_player = e->lv->revenge_target = e->lv->last_attacked = e->lv->attack_target = NULL; }
        e->grid_cell = 0;
    }
    for (int i = 0; i < l->ncells; i++) free(l->cells[i].items);
    free(l->cells);
    free(l->cell_hash);
    free(l->players);
    free(l->items);
    free(l->by_id);
    free(l);
    w->entities = NULL;
    villages_free(w);
}

int world_count_entities_in_aabb(World *w, AABB box, int players_only) {
    if (!w->entities) return 0;
    int n = 0;
    if (players_only) {
        for (int i = 0; i < world_player_count(w); i++) {
            Entity *e = world_player_at(w, i);
            if (!e->isDead && aabb_intersects(e->bb, box)) n++;
        }
        return n;
    }
    Entity **cand;
    int nc = eg_query(w->entities, box, &cand);
    eg_check(w->entities, box, cand, nc);
    for (int i = 0; i < nc; i++) n += !cand[i]->isDead;
    return n;
}

int world_entities_in_aabb(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **out, int max) {
    if (!w || !w->entities) return 0;
    int n = 0;
    Entity *local[64];
    int nc;
    Entity **c = eg_query_copy(w->entities, box, local, 64, &nc);
    for (int i = 0; i < nc && n < max; i++) {
        Entity *e = c[i];
        if (e == except || e->isDead) continue;
        if (filter && !filter(e, ctx)) continue;
        out[n++] = e;
    }
    if (c != local) free(c);
    return n;
}

/* world_entities_in_aabb without a cap: every match, into local when it fits, else a malloc'd array the caller frees
 * when it is not local - for the callers whose result depends on the whole of vanilla's list (its size, an RNG bound,
 * each entity acted on) */
Entity **world_entities_in_aabb_alloc(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **local,
                                      int local_cap, int *count) {
    *count = 0;
    if (!w || !w->entities) return local;
    int nc;
    Entity **c = eg_query_copy(w->entities, box, local, local_cap, &nc);
    int n = 0;
    for (int i = 0; i < nc; i++) {
        Entity *e = c[i];
        if (e == except || e->isDead) continue;
        if (filter && !filter(e, ctx)) continue;
        c[n++] = e;
    }
    *count = n;
    return c;
}

/* World.getEntitiesWithinAABB as Chunk's lists answer it, dead entities included (they stay filed until World.
 * updateEntities reaches them): every match, in chunk order, into local when it fits, else a malloc'd array the caller
 * frees when it is not local. The filter must not query again. */
Entity **world_entities_in_aabb_all(World *w, AABB box, EntityFilter filter, void *ctx, Entity **local, int local_cap,
                                    int *count) {
    *count = 0;
    if (!w || !w->entities) return local;
    int nc;
    Entity **c = eg_query_copy(w->entities, box, local, local_cap, &nc);
    int n = 0;
    for (int i = 0; i < nc; i++) if (!filter || filter(c[i], ctx)) c[n++] = c[i];
    *count = n;
    return c;
}

int world_entities_in_aabb_parts(World *w, Entity *except, AABB box, EntityFilter filter, void *ctx, Entity **out, int max) {
    if (!w || !w->entities) return 0;
    int n = 0;
    Entity *local[64];
    int nc;
    Entity **c = eg_query_copy(w->entities, box, local, 64, &nc);
    for (int i = 0; i < nc && n < max; i++) {
        Entity *e = c[i], **parts;
        if (e->isDead) continue;
        if (e != except && (!filter || filter(e, ctx))) out[n++] = e;
        if (!aabb_intersects(e->bb, box)) continue;   /* the parts are only looked at when the parent's box meets it */
        int np = entity_parts(e, &parts);
        for (int k = 0; k < np && n < max; k++) {
            Entity *p = parts[k];
            if (p == except || p->isDead || !aabb_intersects(p->bb, box)) continue;
            if (filter && !filter(p, ctx)) continue;
            out[n++] = p;
        }
    }
    if (c != local) free(c);
    return n;
}

Entity *world_closest_player(World *w, double x, double y, double z, double max_dist, int exclude_spectators) {
    Entity *best = NULL;
    double bd = -1.0;
    for (int i = 0; i < world_player_count(w); i++) {
        Entity *e = world_player_at(w, i);
        if (e->kind != ENT_PLAYER || !e->player) continue;
        if (exclude_spectators && e->player->game_type == 3) continue;
        double d = entity_dist_sq_xyz(e, x, y, z);
        if ((max_dist < 0.0 || d < max_dist * max_dist) && (bd == -1.0 || d < bd)) { bd = d; best = e; }
    }
    return best;
}

int world_is_any_player_within(World *w, double x, double y, double z, double range) {
    for (int i = 0; i < world_player_count(w); i++) {
        Entity *e = world_player_at(w, i);
        if (e->kind != ENT_PLAYER || !e->player || e->player->game_type == 3) continue;
        double d = entity_dist_sq_xyz(e, x, y, z);
        if (range < 0.0 || d < range * range) return 1;
    }
    return 0;
}

Entity *world_player_by_uuid(World *w, int64_t most, int64_t least) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_PLAYER) continue;
        entity_living(e);
        if (e->uuid_most == most && e->uuid_least == least) return e;
    }
    return NULL;
}

Entity *world_entity_by_uuid(World *w, int64_t most, int64_t least) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER) entity_living(e);
        if (e->uuid_most == most && e->uuid_least == least && !e->isDead) return e;
    }
    return NULL;
}

/* entity solid boxes (boats, shulkers, minecarts vs other entities) */
void entity_collect_collision_boxes(World *w, Entity *except, AABB area, BoxList *out) {
    /* World.getCollisionBoxes(entity, box) adds entity boxes only for a non-null entity (audit: particle moves and
     * the spawn egg's getYOffset, which pass null, hit boats and shulkers) */
    if (!w || !w->entities || !except) return;
    /* Nothing listed has a solid box and the mover has no box against others (collision_box_vs: a boat's, a
     * minecart's): no candidate can add a box, and the query has no other effect, so it is not made. SC_COLLIDE_SKIP=0
     * always queries; SC_COLLIDE_CHECK=1 queries where it would skip and logs a box that turns up. */
    static int skip_on = -1, check = -1;
    if (skip_on < 0) {
        const char *s = getenv("SC_COLLIDE_SKIP");
        check = getenv("SC_COLLIDE_CHECK") != NULL;
        skip_on = !(s && *s && atoi(s) == 0);
    }
    int skippable = w->entities->nsolid <= 0 && !(except->type && entity_vt(except)->collision_box_vs);
    if (skippable && skip_on && !check) return;
    int before = out->count;
    AABB grown = aabb_grow(area, 0.25, 0.25, 0.25);
    Entity *local[64];
    int nc;
    Entity **cand = eg_query_copy(w->entities, grown, local, 64, &nc);
    for (int i = 0; i < nc; i++) {
        Entity *o = cand[i];
        if (o == except || o->isDead || !o->type) continue;
        const EntityVT *vt = entity_vt(o);
        AABB b;
        if (except && entity_is_riding_same(except, o)) continue;
        if (vt->solid_boxes) vt->solid_boxes(o, area, out);   /* [bodies] */
        else if (vt->solid_box && vt->solid_box(o, &b) && aabb_intersects(b, area)) boxlist_add(out, b);
        if (except && except->type && entity_vt(except)->collision_box_vs && entity_vt(except)->collision_box_vs(except, o, &b) &&
            aabb_intersects(b, area))
            boxlist_add(out, b);
    }
    if (cand != local) free(cand);
    if (skippable && check && out->count != before)
        log_warn("SC_COLLIDE_CHECK: the entity half gave %d box(es) where it would be skipped", out->count - before);
}

/* ------------------------------------------------------------------ hooks for blocks */
void world_play_sound(World *w, Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch) {
    if (g_event_hooks.play_sound) g_event_hooks.play_sound(g_event_hooks.ctx, w, except, x, y, z, sound, category, volume, pitch);
}

void world_play_event(World *w, Entity *except, int type, int x, int y, int z, int data) {
    if (g_event_hooks.play_event) g_event_hooks.play_event(g_event_hooks.ctx, w, except, type, x, y, z, data);
}

/* World.spawnParticle: every IWorldEventListener of the world. On a WorldClient that is RenderGlobal (game.c's hook),
 * which draws it; on a WorldServer it is ServerWorldEventHandler, whose spawnParticle is empty - a server world's
 * generic particle shows nothing anywhere (server_send.c, sv_event_particle). What players see of a server's
 * particles comes from world_server_particles, below; everything else their own client world spawns. */
void world_spawn_particle(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    if (g_event_hooks.spawn_particle) g_event_hooks.spawn_particle(g_event_hooks.ctx, w, type, x, y, z, vx, vy, vz, param);
}

/* WorldServer.spawnParticle(type, [longDistance,] x, y, z, count, dx, dy, dz, speed, args): one SPacketParticles to
 * every player of the world within reach of it (WorldServer.sendPacketWithinDistance, server_send.c); each client's
 * NetHandlerPlayClient.handleParticles spawns count particles at gaussian offsets from its own avRandomizer, or one
 * moving by speed * (dx, dy, dz) when count is 0. Nothing is simulated here and no Random is drawn from: a world
 * nobody serves (a client's, a test's own) has no players to send to, as only a WorldServer has the method. */
void (*g_server_particles_hook)(World *w, Entity *only, int type, int long_distance, double x, double y, double z, int count,
                                double dx, double dy, double dz, double speed, int param);
void world_server_particles(World *w, int type, double x, double y, double z, int count, double dx, double dy, double dz,
                            double speed, int param) {
    world_server_particles_ex(w, NULL, type, 0, x, y, z, count, dx, dy, dz, speed, param);
}

/* the long-distance form, and WorldServer.spawnParticle(EntityPlayerMP, ...) when only is a player: that one alone
 * (a Forge mod's calls; vanilla's own are the plain form above and /particle) */
void world_server_particles_ex(World *w, Entity *only, int type, int long_distance, double x, double y, double z, int count,
                               double dx, double dy, double dz, double speed, int param) {
    if (g_server_particles_hook && w && !w->is_remote)
        g_server_particles_hook(w, only, type, long_distance, x, y, z, count, dx, dy, dz, speed, param);
}

/* WorldServer.setEntityState: SPacketEntityStatus to everyone tracking the entity, and to the entity itself when it
 * is a player. The server installs the hook (server_send.c); on a client world, or with no server, it does nothing -
 * the client acts on the packet (entity_net.c, entity_net_living_status). */
void (*g_entity_status_hook)(Entity *e, int status);
void (*g_critical_hit_hook)(Entity *attacker, Entity *target, int magic);
void entity_status_broadcast(Entity *e, int status) {
    if (g_entity_status_hook && e && e->world && !e->world->is_remote) g_entity_status_hook(e, status);
}

/* Entity.playSound, and EntityPlayer's override of it. Entity.playSound is world.playSound(null, ...): on the
 * server everyone near hears it, and on a client world it plays nothing at all (WorldClient.playSound ignores a
 * null player) - the server's copy is the one heard. EntityPlayer.playSound is world.playSound(this, ...): the local
 * player's own client plays it, and the server sends it to everyone else. Playing the client's copy of an ordinary
 * entity's sound as well made a mob hit by the player squeal twice. */
void entity_play_sound(Entity *e, const char *sound, float volume, float pitch) {
    if (!sound || e->silent || !e->world) return;
    int cat = SC_NEUTRAL;
    if (e->kind == ENT_PLAYER) cat = SC_PLAYERS;
    else if (e->lv) cat = living_sound_category(e);
    if (e->kind == ENT_PLAYER) {
        if (e->world->is_remote && !e->player) return;        /* another player's copy on this client */
        world_play_sound(e->world, e, e->posX, e->posY, e->posZ, sound, cat, volume, pitch);
        return;
    }
    if (e->world->is_remote) return;
    world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, sound, cat, volume, pitch);
}

/* ------------------------------------------------------------------ base entity */
void entity_init(Entity *e, World *w, EntityKind kind) {
    memset(e, 0, sizeof *e);
    e->id = SC_NEXT_ENTITY_ID();
    e->kind = kind;
    e->world = w;
    e->width = 0.6f;
    e->height = 1.8f;
    e->nextStepDistance = 1;
    e->nextFlap = 1.0f;
    e->fire = -1;
    e->air = 300;
    e->health = 20.0f;
    e->jumpMovementFactor = 0.02f;
    e->movementSpeedAttr = 0.1;
    e->dimension = w ? w->dimension : 0;
    /* Entity.rand = new Random(): Random() seeds itself with seedUniquifier() ^ System.nanoTime(), the uniquifier
     * starting at 8682522807148012 and multiplied by 181783497276652981 on every call. Never World.rand, so creating
     * an entity does not shift the world's random sequence; and never the same from run to run, since the entity's
     * UUID (getRandomUUID(rand)) is drawn from it - a fixed sequence handed a world's new entities the UUIDs of the
     * ones it saved the last time. */
    jr_seed(&e->rand, java_new_random_seed());
    entity_set_position(e, 0, 0, 0);
}

/* the seed new Random() takes: seedUniquifier() ^ System.nanoTime() */
int64_t java_new_random_seed(void) {
    static volatile int64_t uniquifier = 8682522807148012LL;
    int64_t u = (int64_t)((uint64_t)uniquifier * 181783497276652981ULL);
    uniquifier = u;
    return u ^ (int64_t)(plat_time() * 1.0e9);
}

void entity_set_size(Entity *e, float w, float h) {
    if (w != e->width || h != e->height) {
        float old = e->width;
        e->width = w;
        e->height = h;
        if (e->width < old) {
            double d = (double)w / 2.0;
            e->bb = aabb(e->posX - d, e->posY, e->posZ - d, e->posX + d, e->posY + e->height, e->posZ + d);
            entity_grid_update(e);
            return;
        }
        AABB b = e->bb;
        e->bb = aabb(b.minX, b.minY, b.minZ, b.minX + e->width, b.minY + e->height, b.minZ + e->width);
        entity_grid_update(e);
        /* a grown entity is pushed back towards -X/-Z by the width it gained (skipped before its first update) */
        if (e->width > old && e->ticksExisted > 0 && e->world && !e->world->is_remote)
            entity_move(e, 0, (double)(old - e->width), 0.0, (double)(old - e->width));
    }
}


void entity_set_position(Entity *e, double x, double y, double z) {
    /* [player agent] EntityHanging.setPosition: the hanging block becomes the one at (x, y, z) and the box follows it
     * (so /summon and /tp place an item frame or painting where they say) */
    if (e->kind == ENT_HANGING && e->type && e->data && hanging_set_position(e, x, y, z)) return;
    e->posX = x; e->posY = y; e->posZ = z;
    float f = e->width / 2.0f;
    e->bb = aabb(x - f, y, z - f, x + f, y + e->height, z + f);
    entity_grid_update(e);
}

void entity_set_rotation(Entity *e, float yaw, float pitch) {
    e->rotationYaw = fmodf(yaw, 360.0f);
    e->rotationPitch = fmodf(pitch, 360.0f);
}

/* Entity.setRenderYawOffset: a no-op for non-living entities, EntityLivingBase stores renderYawOffset, and
 * EntitySilverfish / EntityEndermite also turn their body (rotationYaw = f) */
void entity_set_render_yaw_offset(Entity *e, float f) {
    if (!e->lv) return;
    if (entity_is_type(e, "silverfish") || entity_is_type(e, "endermite")) e->rotationYaw = f;
    e->renderYawOffset = f;
}

/* Entity.setLocationAndAngles: position, prevPos and lastTickPos, the rotation (not prevRotation), setPosition */
void entity_set_location_and_angles(Entity *e, double x, double y, double z, float yaw, float pitch) {
    e->posX = e->prevPosX = e->lastTickPosX = x;
    e->posY = e->prevPosY = e->lastTickPosY = y;
    e->posZ = e->prevPosZ = e->lastTickPosZ = z;
    e->rotationYaw = yaw;
    e->rotationPitch = pitch;
    entity_set_position(e, x, y, z);
}

static void reset_position_to_bb(Entity *e) {
    e->posX = (e->bb.minX + e->bb.maxX) / 2.0;
    e->posY = e->bb.minY;
    e->posZ = (e->bb.minZ + e->bb.maxZ) / 2.0;
    entity_grid_update(e);
}

int entity_is_sneaking(const Entity *e) {
    /* EntityPlayerSP.isSneaking: its own movement input. Everybody else - an EntityPlayerMP, whose flag 1 is set by
     * CPacketEntityAction / CPacketInput, and another player on a client, from its metadata - is Entity.isSneaking */
    if (e->kind == ENT_PLAYER && e->player && !e->player->is_mp) return e->player->input.sneak && !e->player->sleeping;
    return e->sneaking;
}

int entity_is_creative(const Entity *e) { return e && e->kind == ENT_PLAYER && e->player && e->player->is_creative; }
int entity_is_spectator(const Entity *e) { return e && e->kind == ENT_PLAYER && e->player && e->player->game_type == 3; }

void entity_set_motion_y(Entity *e, double my) { e->motionY = my; }
void entity_add_velocity(Entity *e, double x, double y, double z) { e->motionX += x; e->motionY += y; e->motionZ += z; e->isAirBorne = 1; }
void entity_set_fire(Entity *e, int seconds) {
    int t = seconds * 20;
    if (e->lv || e->kind == ENT_PLAYER) t = ench_fire_time(e, t);
    if (e->fire < t) e->fire = t;
}
void entity_extinguish(Entity *e) { e->fire = 0; }
int  entity_is_burning(const Entity *e) {
    /* audit: EntityBlaze.isBurning -> isCharged (ON_FIRE bit, set while the fireball volley charges) */
    if (e->type && entity_is_type(e, "blaze")) return entity_get_int(e, "blaze.on_fire", 0) != 0;
    if (e->isImmuneToFire) return 0;
    /* Entity.isBurning: fire > 0 || world.isRemote && getFlag(0) - the local player's flag is the server's */
    return e->fire > 0 || (e->fire_flag && e->world && e->world->is_remote);
}
void entity_set_in_web(Entity *e) {
    /* audit: EntitySpider.setInWeb is empty (spiders and cave spiders ignore cobwebs) */
    if (e->type && (entity_is_type(e, "spider") || entity_is_type(e, "cave_spider"))) return;
    e->isInWeb = 1; e->fallDistance = 0.0f;
}
/* Entity.setPortal (dimension.c): the cooldown, the record of the portal the Teleporter reads on the far side, and
 * the inPortal flag - the player's in its PortalState, every other entity's here (Entity.getMaxInPortalTime() is 1
 * for non-players, entity_update_portal). */
void entity_set_portal(Entity *e, int x, int y, int z) { dimension_entity_in_portal(e, x, y, z); }

/* Entity.getPortalCooldown: 300 for everything except EntityPlayer (10) */
int entity_portal_cooldown(const Entity *e) { return e->kind == ENT_PLAYER ? 10 : 300; }


/* Entity.onUpdate portal part for non-players */
static void entity_update_portal(Entity *e) {
    if (e->kind == ENT_PLAYER) return;
    if (!e->in_portal) {
        if (e->portal_counter > 0) e->portal_counter -= 4;
        if (e->portal_counter < 0) e->portal_counter = 0;
        return;
    }
    /* getMaxInPortalTime() == 1: travel on the second tick spent in the portal; a ridden entity never travels */
    int travel = !e->riding && e->portal_counter++ >= 1;
    e->in_portal = 0;
    if (travel) {
        e->portal_counter = 1;
        e->portal_cooldown = entity_portal_cooldown(e);
        entity_change_dimension(e, e->world->dimension == -1 ? 0 : -1);
    }
}

int entity_is_living(const Entity *e) { return e && (e->kind == ENT_PLAYER || e->lv != NULL); }

int entity_is_alive(const Entity *e) {
    if (!e || e->isDead) return 0;
    if (e->kind == ENT_PLAYER) return e->health > 0.0f && !(e->player && e->player->dead);
    if (e->lv) return e->health > 0.0f;
    return 1;
}

double entity_dist_sq(const Entity *a, const Entity *b) {
    double dx = a->posX - b->posX, dy = a->posY - b->posY, dz = a->posZ - b->posZ;
    return dx * dx + dy * dy + dz * dz;
}
double entity_dist_sq_xyz(const Entity *e, double x, double y, double z) {
    double dx = e->posX - x, dy = e->posY - y, dz = e->posZ - z;
    return dx * dx + dy * dy + dz * dz;
}

Facing entity_horizontal_facing(const Entity *e) {
    int i = floor_i((double)(e->rotationYaw * 4.0f / 360.0f) + 0.5) & 3;
    return HORIZONTAL[i];
}

Facing entity_direction_from_living(int x, int y, int z, const Entity *p) {
    if (fabs(p->posX - (double)((float)x + 0.5f)) < 2.0 && fabs(p->posZ - (double)((float)z + 0.5f)) < 2.0) {
        double eye = p->posY + (double)p->eyeHeight;
        if (eye - (double)y > 2.0) return FACE_UP;
        if ((double)y - eye > 0.0) return FACE_DOWN;
    }
    return FACE_OPPOSITE[entity_horizontal_facing(p)];
}

float entity_get_eye_height(const Entity *e) {
    if (e->kind == ENT_PLAYER) return e->eyeHeight;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->eye_height) return vt->eye_height(e);
    }
    return e->height * 0.85f;
}

Vec3d entity_eye_pos(const Entity *e, float partial) {
    double eye = (double)(e->kind == ENT_PLAYER ? e->eyeHeight : entity_get_eye_height(e));
    if (partial == 1.0f) return v3d(e->posX, e->posY + eye, e->posZ);
    return v3d(e->prevPosX + (e->posX - e->prevPosX) * partial, e->prevPosY + (e->posY - e->prevPosY) * partial + eye,
               e->prevPosZ + (e->posZ - e->prevPosZ) * partial);
}

static Vec3d vector_for_rotation(float pitch, float yaw) {
    float f = mh_cos(-yaw * 0.017453292f - (float)M_PI);
    float f1 = mh_sin(-yaw * 0.017453292f - (float)M_PI);
    float f2 = -mh_cos(-pitch * 0.017453292f);
    float f3 = mh_sin(-pitch * 0.017453292f);
    return v3d((double)(f1 * f2), (double)f3, (double)(f * f2));
}

Vec3d entity_look(const Entity *e, float partial) {
    if (partial == 1.0f) return vector_for_rotation(e->rotationPitch, e->rotationYaw);
    float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    return vector_for_rotation(pitch, yaw);
}

/* World.handleMaterialAcceleration */
static int is_pushed_by_water(const Entity *e) {
    if (!e) return 0;
    if (e->kind == ENT_PLAYER) return !(e->player && e->player->is_flying);
    if (e->type && (e->type->flags & ETF_WATER)) return 0;
    return 1;
}

static int handle_material_acceleration(World *w, AABB bb, const Material *m, Entity *e) {
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    int found = 0;
    Vec3d flow = v3d(0, 0, 0);
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++)
            for (int z = z0; z < z1; z++) {
                BState s = world_get_state(w, x, y, z);
                const Block *b = bs_block(s);
                if (b->material != m) continue;
                int level = bs_has(s, &PROP_LEVEL15) ? bs_get(s, &PROP_LEVEL15) : 0;
                double h = (double)((float)(y + 1) - liquid_height_percent(level));
                if ((double)y1 < h) continue;
                found = 1;
                /* Block.modifyAcceleration: BlockLiquid's flow (vanilla's liquids and a mod's subclass of it), a Forge
                 * fluid's own (BlockFluidBase: getFlowVector), nothing for any other block of the material */
                if (b->flags & BF_MOD_FLUID) {
                    double v[3];
                    if (g_forge_fluid_hook && g_forge_fluid_hook(1, b, w, x, y, z, v)) flow = v3d_add(flow, v3d(v[0], v[1], v[2]));
                } else if (b->cls->render_type(b, s) == RENDER_LIQUID) {
                    flow = liquid_modify_acceleration(w, x, y, z, e, flow);
                }
            }
    if (v3d_len(flow) > 0.0 && is_pushed_by_water(e)) {
        double len = v3d_len(flow);
        flow = v3d_scale(flow, 1.0 / len);
        e->motionX += flow.x * 0.014;
        e->motionY += flow.y * 0.014;
        e->motionZ += flow.z * 0.014;
    }
    return found;
}

int entity_material_acceleration(World *w, AABB bb, const Material *m, Entity *e) {
    return handle_material_acceleration(w, bb, m, e);
}

/* instanceof EntityMob: every IMob type except slime, magma cube (EntityLiving), ghast (EntityFlying), shulker
 * (EntityGolem) and the ender dragon (EntityLiving) */
int entity_is_entity_mob(const Entity *e) {
    if (!e->type || !(e->type->flags & ETF_MONSTER)) return 0;
    return !(entity_is_type(e, "slime") || entity_is_type(e, "magma_cube") || entity_is_type(e, "ghast") ||
             entity_is_type(e, "shulker") || entity_is_type(e, "ender_dragon"));
}

/* audit: only EntityMob overrides getSwimSound / getSplashSound (hostile.*); the IMob-but-not-EntityMob slime,
 * magma cube and ghast keep the Entity defaults (generic.*) */
static int hostile_swim_sounds(const Entity *e) {
    if (!e->type || !(e->type->flags & ETF_MONSTER)) return 0;
    return !entity_is_type(e, "slime") && !entity_is_type(e, "magma_cube") && !entity_is_type(e, "ghast");
}

/* Entity.createRunningParticles: a BLOCK_CRACK of the block under the feet, kicked back against the motion. Both
 * sides run it (spawnRunningParticles while sprinting, EntityRabbit.handleStatusUpdate(1)) from the entity's own
 * Random; only a client's world draws it. */
void entity_create_running_particles(Entity *e) {
    int x = floor_i(e->posX), y = floor_i(e->posY - 0.2f), z = floor_i(e->posZ);
    BState s = world_get_state(e->world, x, y, z);
    if (bs_block(s)->cls->render_type(bs_block(s), s) == RENDER_INVISIBLE) return;
    int sid; int meta = block_state_to_legacy(s, &sid);
    float rv0 = jr_next_float(&e->rand);
    float rv1 = jr_next_float(&e->rand);
    world_spawn_particle(e->world, PT_BLOCK_CRACK, e->posX + ((double)rv0 - 0.5) * (double)e->width, e->bb.minY + 0.1,
                         e->posZ + ((double)rv1 - 0.5) * (double)e->width, -e->motionX * 4.0, 1.5, -e->motionZ * 4.0,
                         sid | (meta << 12));
}

/* Entity.doWaterSplashEffect: volume from the controlling passenger's motion when ridden (x0.9) */
void entity_do_water_splash(Entity *e) {
    Entity *drv = e->passenger_count > 0 ? entity_controlling_passenger(e) : NULL;
    Entity *m = drv ? drv : e;
    float f = (float)sqrt(m->motionX * m->motionX * 0.20000000298023224 + m->motionY * m->motionY + m->motionZ * m->motionZ * 0.20000000298023224) * (drv ? 0.9f : 0.2f);
    if (f > 1.0f) f = 1.0f;
    const char *snd = e->kind == ENT_PLAYER ? "entity.player.splash"
                    : hostile_swim_sounds(e) ? "entity.hostile.splash" : "entity.generic.splash";
    entity_play_sound(e, snd, f, 1.0f + jr_float_diff(&e->rand) * 0.4f);
    float fy = (float)floor_i(e->bb.minY);
    for (int i = 0; (float)i < 1.0f + e->width * 20.0f; i++) {
        float a = (jr_next_float(&e->rand) * 2.0f - 1.0f) * e->width;
        float b = (jr_next_float(&e->rand) * 2.0f - 1.0f) * e->width;
        world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX + a, fy + 1.0f, e->posZ + b, e->motionX, e->motionY - jr_next_float(&e->rand) * 0.2f, e->motionZ, 0);
    }
    for (int i = 0; (float)i < 1.0f + e->width * 20.0f; i++) {
        float a = (jr_next_float(&e->rand) * 2.0f - 1.0f) * e->width;
        float b = (jr_next_float(&e->rand) * 2.0f - 1.0f) * e->width;
        world_spawn_particle(e->world, PT_WATER_SPLASH, e->posX + a, fy + 1.0f, e->posZ + b, e->motionX, e->motionY, e->motionZ, 0);
    }
}

int entity_handle_water_movement(Entity *e) {
    /* EntityXPOrb.handleWaterMovement: only the flow push (inWater stays false) */
    if (e->kind == ENT_XP_ORB) return handle_material_acceleration(e->world, e->bb, &MAT_WATER, e);
    /* EntityItem.handleWaterMovement: the whole box, a splash on entering, no fall distance or fire reset (audit: the
     * generic handler was used) */
    if (e->kind == ENT_ITEM) {
        if (handle_material_acceleration(e->world, e->bb, &MAT_WATER, e)) {
            if (!e->inWater && (e->ticksExisted > 1 || e->first_update_done)) entity_do_water_splash(e);
            e->inWater = 1;
        } else {
            e->inWater = 0;
        }
        return e->inWater;
    }
    if (e->riding && e->riding->type && e->riding->kind == ENT_VEHICLE && entity_is_type(e->riding, "boat")) {
        e->inWater = 0;
        return 0;
    }
    AABB bb = aabb_grow(e->bb, 0.0, -0.4f, 0.0);
    bb = aabb_grow(bb, -0.001, -0.001, -0.001);
    if (handle_material_acceleration(e->world, bb, &MAT_WATER, e)) {
        if (!e->inWater && (e->ticksExisted > 1 || e->first_update_done)) entity_do_water_splash(e);   /* !firstUpdate */
        e->fallDistance = 0.0f;
        e->inWater = 1;
        e->fire = 0;
    } else {
        e->inWater = 0;
    }
    return e->inWater;
}

int entity_is_in_water(Entity *e) { return e->inWater; }

int entity_is_in_lava(Entity *e) {
    return world_is_material_in_bb(e->world, aabb_grow(e->bb, -0.1f, -0.4f, -0.1f), &MAT_LAVA);
}

int entity_is_wet(Entity *e) {
    if (e->inWater) return 1;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    return world_is_raining_at(e->world, x, floor_i(e->posY), z) || world_is_raining_at(e->world, x, floor_i(e->posY + e->height), z);
}

int entity_is_on_ladder(Entity *e) {
    if (e->kind == ENT_PLAYER && e->player && e->player->game_type == 3) return 0;
    if (e->type && (e->type->flags & ETF_FLYING)) return 0;
    /* audit: EntitySpider.isOnLadder returns isBesideClimbableBlock() only (ladders / vines alone do not count) */
    if (e->type && (entity_is_type(e, "spider") || entity_is_type(e, "cave_spider"))) return entity_get_int(e, "spider.climbing", 0) != 0;
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    BState s = world_get_state(e->world, x, y, z);
    int id = BS_ID(s);
    if (id == ID_LADDER || id == ID_VINE) return 1;
    if (id == ID_TRAPDOOR || id == ID_IRON_TRAPDOOR) {
        /* EntityLivingBase.canGoThroughtTrapDoorOnLadder */
        if (bs_get(s, &PROP_OPEN) == 1) {
            BState below = world_get_state(e->world, x, y - 1, z);
            if (BS_ID(below) == ID_LADDER && bs_get(below, &PROP_HFACING) == bs_get(s, &PROP_HFACING)) return 1;
        }
    }
    return 0;
}

int entity_is_offset_position_in_liquid(Entity *e, double x, double y, double z) {
    AABB bb = aabb_offset(e->bb, x, y, z);
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, bb, &l);
    int empty = l.count == 0;
    free(l.boxes);
    if (!empty) return 0;
    /* !world.containsAnyLiquid(bb) */
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    for (int i = x0; i < x1; i++)
        for (int j = y0; j < y1; j++)
            for (int k = z0; k < z1; k++)
                if (blk_material(world_get_state(e->world, i, j, k))->liquid) return 0;
    return 1;
}

int world_contains_any_liquid(World *w, AABB bb) {
    int x0 = floor_i(bb.minX), x1 = ceil_i(bb.maxX), y0 = floor_i(bb.minY), y1 = ceil_i(bb.maxY);
    int z0 = floor_i(bb.minZ), z1 = ceil_i(bb.maxZ);
    for (int i = x0; i < x1; i++)
        for (int j = y0; j < y1; j++)
            for (int k = z0; k < z1; k++)
                if (blk_material(world_get_state(w, i, j, k))->liquid) return 1;
    return 0;
}

void entity_move_relative(Entity *e, float strafe, float up, float forward, float friction) {
    float f = strafe * strafe + up * up + forward * forward;
    if (f < 1.0E-4f) return;
    f = (float)sqrt(f);
    if (f < 1.0f) f = 1.0f;
    f = friction / f;
    strafe *= f; up *= f; forward *= f;
    float s = mh_sin(e->rotationYaw * ((float)M_PI / 180.0f));
    float c = mh_cos(e->rotationYaw * ((float)M_PI / 180.0f));
    e->motionX += (double)(strafe * c - forward * s);
    e->motionY += (double)up;
    e->motionZ += (double)(forward * c + strafe * s);
}

void entity_fall(Entity *e, float dist, float mult) {
    if (e->kind == ENT_PLAYER) {
        Player *p = e->player;
        if (p->allow_flying) { mods_event_flyable_fall(e, dist, mult); return; }   /* Forge's PlayerFlyableFallEvent */
        /* EntityPlayer.fall -> EntityLivingBase.fall: Forge's LivingFallEvent first */
        if (!mods_event_living_fall(e, &dist, &mult)) return;
        if (e->passenger_count) for (int i = 0; i < e->passenger_count; i++) entity_fall(e->passengers[i], dist, mult);
        int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
        float f3 = jb < 0 ? 0.0f : (float)(jb + 1);
        int dmg = (int)ceil((dist - 3.0f - f3) * mult);
        if (dmg > 0) {
            entity_play_sound(e, dmg > 4 ? "entity.player.big_fall" : "entity.player.small_fall", 1.0f, 1.0f);   /* EntityPlayer.playSound: the player hears its own client's */
            entity_attack(e, DMG_FALL, (float)dmg);
            BState s = world_get_state(e->world, floor_i(e->posX), floor_i(e->posY - 0.2f), floor_i(e->posZ));
            if (blk_material(s) != &MAT_AIR) {
                SoundTypeId t = bs_block(s)->sound;
                const char *fall_sound(SoundTypeId t);
                entity_play_sound(e, fall_sound(t), sound_type_volume(t) * 0.5f, sound_type_pitch(t) * 0.75f);
            }
        }
        return;
    }
    if (!e->type) return;
    const EntityVT *vt = entity_vt(e);
    if (vt->fall) vt->fall(e, dist, mult);
}

const char *fall_sound(SoundTypeId t) {
    static const char *const names[SOUND_COUNT] = {
        "block.wood.fall", "block.gravel.fall", "block.grass.fall", "block.stone.fall", "block.metal.fall", "block.glass.fall",
        "block.cloth.fall", "block.sand.fall", "block.snow.fall", "block.ladder.fall", "block.anvil.fall", "block.slime.fall"};
    return (int)t >= 0 && t < SOUND_COUNT ? names[t] : "block.stone.fall";
}

/* EntityPlayerMP.handleFalling plus the Entity.updateFallState it ends with.  Entity.move does this inline, on
 * the block under the entity with the step down onto a fence, wall or fence gate below an air block; a player the
 * server serves never goes through move(), because its movement arrives as packets, so the server runs this over
 * the position the packet set.  dy is the change in posY the packet made. */
void entity_handle_falling(Entity *e, double dy, int on_ground) {
    World *w = e ? e->world : NULL;
    if (!w) return;
    int bx = floor_i(e->posX), by = floor_i(e->posY - (double)0.2f), bz = floor_i(e->posZ);
    BState below = world_get_state(w, bx, by, bz);
    if (blk_material(below) == &MAT_AIR) {
        BState b2 = world_get_state(w, bx, by - 1, bz);
        const char *jn = bs_block(b2)->cls->java_name;
        if (jn && (!strcmp(jn, "BlockFence") || !strcmp(jn, "BlockWall") || !strcmp(jn, "BlockFenceGate"))) { below = b2; by--; }
    }
    const Block *b = bs_block(below);
    /* EntityLivingBase.updateFallState: the landing dust puff over a solid block */
    if (!w->is_remote && e->fallDistance > 3.0f && on_ground && b->material != &MAT_AIR) {
        float f = (float)ceil(e->fallDistance - 3.0f);
        double d0 = (double)(0.2f + f / 15.0f);
        if (d0 > 2.5) d0 = 2.5;
        int n = (int)(150.0 * d0), sid, meta = block_state_to_legacy(below, &sid);
        /* ((WorldServer)world).spawnParticle(BLOCK_DUST, pos, n, 0, 0, 0, 0.15f, stateId): one packet, spread by each
         * client from its own Random - nothing drawn from World.rand here */
        world_server_particles(w, PT_BLOCK_DUST, e->posX, e->posY, e->posZ, n, 0.0, 0.0, 0.0, (double)0.15f, sid | (meta << 12));
    }
    if (on_ground) {
        if (e->fallDistance > 0.0f) b->cls->on_fallen_upon(b, w, bx, by, bz, e, e->fallDistance);
        e->fallDistance = 0.0f;
    } else if (dy < 0.0) {
        e->fallDistance = (float)((double)e->fallDistance - dy);
    }
}

void entity_do_block_collisions(Entity *e) {
    AABB bb = e->bb;
    int x0 = floor_i(bb.minX + 0.001), y0 = floor_i(bb.minY + 0.001), z0 = floor_i(bb.minZ + 0.001);
    int x1 = floor_i(bb.maxX - 0.001), y1 = floor_i(bb.maxY - 0.001), z1 = floor_i(bb.maxZ - 0.001);
    if (!world_is_area_loaded(e->world, x0, y0, z0, x1, y1, z1)) return;
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++) {
                BState s = world_get_state(e->world, x, y, z);
                const Block *b = bs_block(s);
                b->cls->on_entity_collision(b, e->world, x, y, z, s, e);
                if (e->isDead) return;
            }
}

static void collide_axis(const BoxList *l, AABB *bb, double *d, int axis) {
    for (int i = 0; i < l->count; i++) {
        if (axis == 0) *d = aabb_calc_x_offset(l->boxes[i], *bb, *d);
        else if (axis == 1) *d = aabb_calc_y_offset(l->boxes[i], *bb, *d);
        else *d = aabb_calc_z_offset(l->boxes[i], *bb, *d);
    }
}

static int collisions_empty(Entity *e, AABB bb) {
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, bb, &l);
    int empty = l.count == 0;
    free(l.boxes);
    return empty;
}

static double sneak_step(double d) { return d < 0.05 && d >= -0.05 ? 0.0 : (d > 0.0 ? d - 0.05 : d + 0.05); }

static void play_step_sound(Entity *e, int x, int y, int z, const Block *b);

static int can_trigger_walking(const Entity *e) {
    if (e->kind == ENT_PLAYER) return 1;
    if (!e->lv) return 0;
    if (e->type && (entity_is_type(e, "bat") || entity_is_type(e, "armor_stand"))) return 0;
    /* audit: EntitySilverfish / EntityEndermite.canTriggerWalking -> false (no step sounds, no onEntityWalk) */
    if (e->type && (entity_is_type(e, "silverfish") || entity_is_type(e, "endermite"))) return 0;
    /* audit: EntitySquid.canTriggerWalking -> false (no generic swim sounds) */
    if (e->type && entity_is_type(e, "squid")) return 0;
    /* audit: EntityGuardian (+ elder) / EntityShulker.canTriggerWalking -> false */
    if (e->type && (entity_is_type(e, "guardian") || entity_is_type(e, "elder_guardian") || entity_is_type(e, "shulker"))) return 0;
    return 1;
}

static void entity_move_impl(Entity *e, int move_type, double dx, double dy, double dz);

/* portal.h: an entity's move ended where a portal may have taken it (portal.c), and the gravity multiplier of the
 * region it is in; both NULL until the first portal or region of the process */
void (*g_portal_move_hook)(Entity *e, double x0, double y0, double z0);
double (*g_portal_gravity_hook)(Entity *e);

void entity_move(Entity *e, int move_type, double dx, double dy, double dz) {
    /* [blocks] EntityHanging.move: a painting, item frame or leash knot never moves - a server-side move by anything
     * (a piston's moving block, a shulker box lid) breaks it, dropping what it drops (mobs_misc.c) */
    if (e->kind == ENT_HANGING) {
        void hanging_broken_by_move(Entity *e);
        if (e->world && !e->world->is_remote && !e->isDead && dx * dx + dy * dy + dz * dz > 0.0) hanging_broken_by_move(e);
        return;
    }
    /* EntityPlayerSP.move: updateAutoJump with how far the move took the local player (the only Player of a
     * client world) */
    double px = e->posX, py = e->posY, pz = e->posZ;
    if (e->player && e->world && e->world->is_remote) {
        double x0 = e->posX, z0 = e->posZ;
        entity_move_impl(e, move_type, dx, dy, dz);
        player_update_auto_jump(e->player, (float)(e->posX - x0), (float)(e->posZ - z0));
        if (g_portal_move_hook) g_portal_move_hook(e, px, py, pz);
        return;
    }
    entity_move_impl(e, move_type, dx, dy, dz);
    if (g_portal_move_hook) g_portal_move_hook(e, px, py, pz);
    /* EntityArrow.move: an arrow stuck in the ground takes the block it was moved into (a piston pushing it) */
    if (e->kind == ENT_ARROW) arrow_after_move(e);
}

static void entity_move_impl(Entity *e, int move_type, double dx, double dy, double dz) {
    /* audit: EntityShulker.move(MoverType.SHULKER_BOX = 3) teleports instead of moving (mobs_hostile2.c) */
    if (move_type == 3 && e->type && entity_is_type(e, "shulker")) {
        int shulker_try_teleport(Entity *e);
        shulker_try_teleport(e);
        return;
    }
    if (e->noClip) {
        e->bb = aabb_offset(e->bb, dx, dy, dz);
        reset_position_to_bb(e);
        return;
    }
    /* audit: MoverType.PISTON (2) - one axis per call, the running per-tick sum clamped to +-0.51 per axis */
    if (move_type == 2) {
        int64_t now = e->world->info.total_time;
        if (now != e->piston_deltas_time) {
            e->piston_deltas[0] = e->piston_deltas[1] = e->piston_deltas[2] = 0.0;
            e->piston_deltas_time = now;
        }
        double *mv = dx != 0.0 ? &dx : dy != 0.0 ? &dy : dz != 0.0 ? &dz : NULL;
        if (!mv) return;
        int axis = mv == &dx ? 0 : mv == &dy ? 1 : 2;
        double sum = *mv + e->piston_deltas[axis];
        sum = sum < -0.51 ? -0.51 : sum > 0.51 ? 0.51 : sum;
        *mv = sum - e->piston_deltas[axis];
        e->piston_deltas[axis] = sum;
        if (fabs(*mv) <= (double)1.0E-5f) return;
    }
    World *w = e->world;
    double ox = e->posX, oy = e->posY, oz = e->posZ;
    if (e->isInWeb) {
        e->isInWeb = 0;
        dx *= 0.25; dy *= (double)0.05f; dz *= 0.25;
        e->motionX = e->motionY = e->motionZ = 0.0;
    }
    double odx = dx, ody = dy, odz = dz;
    /* only MoverType.SELF / PLAYER moves stop at edges (audit: pistons and shulker boxes did too) */
    if ((move_type == 0 || move_type == 1) && e->onGround && entity_is_sneaking(e) && e->kind == ENT_PLAYER) {
        while (dx != 0.0 && collisions_empty(e, aabb_offset(e->bb, dx, -e->stepHeight, 0.0))) { dx = sneak_step(dx); odx = dx; }
        while (dz != 0.0 && collisions_empty(e, aabb_offset(e->bb, 0.0, -e->stepHeight, dz))) { dz = sneak_step(dz); odz = dz; }
        while (dx != 0.0 && dz != 0.0 && collisions_empty(e, aabb_offset(e->bb, dx, -e->stepHeight, dz))) {
            dx = sneak_step(dx); odx = dx;
            dz = sneak_step(dz); odz = dz;
        }
    }
    /* the two box lists come from this thread's pair, kept from move to move instead of grown from nothing and
     * freed every time (a move that runs inside another's gathering - none does - would take fresh ones) */
    int own_lists = !t_move_lists_busy;
    BoxList fresh[2] = {{0}, {0}};
    BoxList *lists = own_lists ? t_move_lists : fresh;
    t_move_lists_busy = 1;
    BoxList *list = &lists[0];
    list->count = 0;
    world_get_collision_boxes(w, e, aabb_expand(e->bb, dx, dy, dz), list);
    AABB start = e->bb;
    if (dy != 0.0) { collide_axis(list, &e->bb, &dy, 1); e->bb = aabb_offset(e->bb, 0.0, dy, 0.0); }
    if (dx != 0.0) { collide_axis(list, &e->bb, &dx, 0); if (dx != 0.0) e->bb = aabb_offset(e->bb, dx, 0.0, 0.0); }
    if (dz != 0.0) { collide_axis(list, &e->bb, &dz, 2); if (dz != 0.0) e->bb = aabb_offset(e->bb, 0.0, 0.0, dz); }
    int grounded = e->onGround || (ody != dy && ody < 0.0);
    if (e->stepHeight > 0.0f && grounded && (odx != dx || odz != dz)) {
        double sx = dx, sy = dy, sz = dz;
        AABB after = e->bb;
        e->bb = start;
        dx = odx; dy = e->stepHeight; dz = odz;
        BoxList *l2 = &lists[1];
        l2->count = 0;
        world_get_collision_boxes(w, e, aabb_expand(e->bb, dx, dy, dz), l2);
        AABB b2 = e->bb;
        AABB b3 = aabb_expand(b2, dx, 0.0, dz);
        double up1 = dy;
        collide_axis(l2, &b3, &up1, 1);
        b2 = aabb_offset(b2, 0.0, up1, 0.0);
        double x1 = dx; collide_axis(l2, &b2, &x1, 0); b2 = aabb_offset(b2, x1, 0.0, 0.0);
        double z1 = dz; collide_axis(l2, &b2, &z1, 2); b2 = aabb_offset(b2, 0.0, 0.0, z1);
        AABB b4 = e->bb;
        double up2 = dy; collide_axis(l2, &b4, &up2, 1); b4 = aabb_offset(b4, 0.0, up2, 0.0);
        double x2 = dx; collide_axis(l2, &b4, &x2, 0); b4 = aabb_offset(b4, x2, 0.0, 0.0);
        double z2 = dz; collide_axis(l2, &b4, &z2, 2); b4 = aabb_offset(b4, 0.0, 0.0, z2);
        if (x1 * x1 + z1 * z1 > x2 * x2 + z2 * z2) { dx = x1; dz = z1; dy = -up1; e->bb = b2; }
        else { dx = x2; dz = z2; dy = -up2; e->bb = b4; }
        collide_axis(l2, &e->bb, &dy, 1);
        e->bb = aabb_offset(e->bb, 0.0, dy, 0.0);
        if (sx * sx + sz * sz >= dx * dx + dz * dz) { dx = sx; dy = sy; dz = sz; e->bb = after; }
    }
    if (own_lists) t_move_lists_busy = 0;
    else { free(fresh[0].boxes); free(fresh[1].boxes); }
    reset_position_to_bb(e);
    e->collidedHorizontally = odx != dx || odz != dz;
    e->collidedVertically = ody != dy;
    e->onGround = e->collidedVertically && ody < 0.0;
    /* portal.h: where gravity pulls upwards, what stops a move up is the ground */
    if (g_portal_gravity_hook && e->collidedVertically && ody > 0.0 && g_portal_gravity_hook(e) < 0.0) e->onGround = 1;
    e->collided = e->collidedHorizontally || e->collidedVertically;
    int bx = floor_i(e->posX), by = floor_i(e->posY - (double)0.2f), bz = floor_i(e->posZ);
    BState below = world_get_state(w, bx, by, bz);
    if (blk_material(below) == &MAT_AIR) {
        BState b2 = world_get_state(w, bx, by - 1, bz);
        const char *jn = bs_block(b2)->cls->java_name;
        if (jn && (!strcmp(jn, "BlockFence") || !strcmp(jn, "BlockWall") || !strcmp(jn, "BlockFenceGate"))) { below = b2; by--; }
    }
    const Block *bb_block = bs_block(below);
    /* updateFallState (EntityLivingBase first refreshes water state; EntityFlying ignores falls). EntityPlayerMP
     * overrides it with nothing: its falls are handleFalling's, from the movement packets (entity_handle_falling) */
    int flying = (e->type && (e->type->flags & ETF_FLYING)) || (e->kind == ENT_PLAYER && e->player && e->player->is_mp);
    if ((e->kind == ENT_PLAYER || e->lv) && !e->inWater && !(e->kind == ENT_PLAYER && e->player && e->player->is_mp))
        entity_handle_water_movement(e);
    /* EntityLivingBase.updateFallState: landing dust puff, 150 * min(0.2 + ceil(fall - 3) / 15, 2.5) particles */
    if (!flying && (e->kind == ENT_PLAYER || e->lv) && !w->is_remote && e->fallDistance > 3.0f && e->onGround && bb_block->material != &MAT_AIR) {
        float f = (float)ceil(e->fallDistance - 3.0f);
        double d0 = (double)(0.2f + f / 15.0f);
        if (d0 > 2.5) d0 = 2.5;
        int n = (int)(150.0 * d0), sid, meta = block_state_to_legacy(below, &sid);
        /* ((WorldServer)world).spawnParticle(BLOCK_DUST, pos, n, 0, 0, 0, 0.15f, stateId): one packet, spread by each
         * client from its own Random - nothing drawn from World.rand here */
        world_server_particles(w, PT_BLOCK_DUST, e->posX, e->posY, e->posZ, n, 0.0, 0.0, 0.0, (double)0.15f, sid | (meta << 12));
    }
    if (!flying) {
        if (e->onGround) {
            if (e->fallDistance > 0.0f) bb_block->cls->on_fallen_upon(bb_block, w, bx, by, bz, e, e->fallDistance);
            e->fallDistance = 0.0f;
        } else if (dy < 0.0) {
            e->fallDistance = (float)((double)e->fallDistance - dy);
        }
    }
    if (odx != dx) e->motionX = 0.0;
    if (odz != dz) e->motionZ = 0.0;
    if (ody != dy) bb_block->cls->on_landed(bb_block, w, e);
    if (can_trigger_walking(e) && !(e->onGround && entity_is_sneaking(e) && e->kind == ENT_PLAYER) && !e->riding) {
        double mx = e->posX - ox, my = e->posY - oy, mz = e->posZ - oz;
        if (bb_block->id != ID_LADDER) my = 0.0;
        if (e->onGround) bb_block->cls->on_entity_walk(bb_block, w, bx, by, bz, e);
        e->distanceWalkedModified = (float)((double)e->distanceWalkedModified + (double)(float)sqrt(mx * mx + mz * mz) * 0.6);
        e->distanceWalkedOnStepModified = (float)((double)e->distanceWalkedOnStepModified + (double)(float)sqrt(mx * mx + my * my + mz * mz) * 0.6);
        if (e->distanceWalkedOnStepModified > (float)e->nextStepDistance && bb_block->material != &MAT_AIR) {
            e->nextStepDistance = (int)e->distanceWalkedOnStepModified + 1;
            if (e->inWater) {
                Entity *drv = e->passenger_count > 0 ? entity_controlling_passenger(e) : NULL;
                Entity *m = drv ? drv : e;
                float f = (float)sqrt(m->motionX * m->motionX * (double)0.2f + m->motionY * m->motionY + m->motionZ * m->motionZ * (double)0.2f) * (drv ? 0.4f : 0.35f);
                if (f > 1.0f) f = 1.0f;
                const char *swim = e->kind == ENT_PLAYER ? "entity.player.swim" : hostile_swim_sounds(e) ? "entity.hostile.swim" : "entity.generic.swim";
                if (e->kind == ENT_PLAYER)
                    world_play_sound(w, NULL, e->posX, e->posY, e->posZ, swim, SC_PLAYERS, f, 1.0f + jr_float_diff(&w->rand) * 0.4f);
                else
                    entity_play_sound(e, swim, f, 1.0f + jr_float_diff(&e->rand) * 0.4f);
            } else {
                play_step_sound(e, bx, by, bz, bb_block);
            }
        } else if (e->distanceWalkedOnStepModified > e->nextFlap && bb_block->material == &MAT_AIR && entity_is_type(e, "parrot")) {
            /* makeFlySound / playFlySound: only EntityParrot overrides them */
            entity_play_sound(e, "entity.parrot.fly", 0.15f, 1.0f);
            e->nextFlap = e->distanceWalkedOnStepModified + entity_get_float(e, "parrot.flap_speed", 0.0f) / 2.0f;
        }
    }
    entity_do_block_collisions(e);
    if (e->isDead) return;
    /* Entity.move: isWet (water or rain at the feet / head) for every entity (audit: players only counted water);
     * isBurning excludes fire-immune entities */
    int wet = entity_is_wet(e);
    if (world_is_flammable_within(w, aabb_grow(e->bb, -0.001, -0.001, -0.001))) {
        if (!e->isImmuneToFire) entity_attack(e, DMG_IN_FIRE, 1.0f);   /* Entity.dealFireDamage(1) */
        if (!wet) {
            e->fire++;
            if (e->fire == 0) entity_set_fire(e, 8);
        }
    } else if (e->fire <= 0) {
        e->fire = e->kind == ENT_PLAYER ? -20 : -1;
    }
    if (wet && !e->isImmuneToFire && e->fire > 0) {
        /* Entity.playSound with the entity's own Random (audit: players drew from World.rand) */
        entity_play_sound(e, "entity.generic.extinguish_fire", 0.7f, 1.6f + jr_float_diff(&e->rand) * 0.4f);
        e->fire = e->kind == ENT_PLAYER ? -20 : -1;
    }
}

static void play_step_sound(Entity *e, int x, int y, int z, const Block *b) {
    if (e->type && e->lv) {
        const EntityVT *vt = entity_vt(e);
        if (vt->step_sound) { vt->step_sound(e, x, y, z, world_get_state(e->world, x, y, z)); return; }
    }
    SoundTypeId t = b->sound;
    if (BS_ID(world_get_state(e->world, x, y + 1, z)) == ID_SNOW_LAYER) {
        t = SOUND_SNOW;
    } else if (b->material->liquid) {
        return;
    }
    if (e->kind == ENT_PLAYER)
        world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, sound_type_step(t), SC_PLAYERS, sound_type_volume(t) * 0.15f, sound_type_pitch(t));
    else
        entity_play_sound(e, sound_type_step(t), sound_type_volume(t) * 0.15f, sound_type_pitch(t));
}

/* EntityLivingBase.travel (+ EntityPlayer.travel flying wrapper handled by player.c) */
void entity_travel(Entity *e, float strafe, float vertical, float forward) {
    if (e->kind == ENT_PLAYER && e->player && e->lv) living_elytra_sound_tick(e);   /* audit: ElytraSound */
    World *w = e->world;
    int flying = e->kind == ENT_PLAYER && e->player && e->player->is_flying;
    if (flying && e->lv) e->lv->fall_flying = 0;   /* EntityPlayer.travel: creative flight cancels flag 7 */
    if (e->inWater && !flying) {
        double oy = e->posY;
        float slow = 0.8f, speed = 0.02f;
        if (e->lv && e->type) {
            const EntityVT *vt = entity_vt(e);
            if (vt->water_slow_down) slow = vt->water_slow_down(e);
        }
        float ds = (float)ench_max_level_armor(e, 8);
        if (ds > 3.0f) ds = 3.0f;
        if (!e->onGround) ds *= 0.5f;
        if (ds > 0.0f) {
            slow += (0.54600006f - slow) * ds / 3.0f;
            speed += (entity_ai_move_speed(e) - speed) * ds / 3.0f;
        }
        entity_move_relative(e, strafe, vertical, forward, speed);
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= (double)slow;
        e->motionY *= (double)0.8f;
        e->motionZ *= (double)slow;
        if (!e->no_gravity) e->motionY -= 0.02;
        if (e->collidedHorizontally && entity_is_offset_position_in_liquid(e, e->motionX, e->motionY + (double)0.6f - e->posY + oy, e->motionZ))
            e->motionY = (double)0.3f;
    } else if (entity_is_in_lava(e) && !flying) {
        double oy = e->posY;
        entity_move_relative(e, strafe, vertical, forward, 0.02f);
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= 0.5; e->motionY *= 0.5; e->motionZ *= 0.5;
        if (!e->no_gravity) e->motionY -= 0.02;
        if (e->collidedHorizontally && entity_is_offset_position_in_liquid(e, e->motionX, e->motionY + (double)0.6f - e->posY + oy, e->motionZ))
            e->motionY = (double)0.3f;
    } else if (e->lv && e->lv->fall_flying) {
        /* EntityLivingBase.travel elytra branch */
        if (e->motionY > -0.5) e->fallDistance = 1.0f;
        Vec3d look = entity_look(e, 1.0f);
        float f8 = e->rotationPitch * 0.017453292f;
        double d6 = sqrt(look.x * look.x + look.z * look.z);
        double d7 = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        double d8 = v3d_len(look);
        float f9 = mh_cos(f8);   /* MathHelper.cos: the 65536-entry table */
        f9 = (float)((double)f9 * ((double)f9 * (1.0 < d8 / 0.4 ? 1.0 : d8 / 0.4)));
        e->motionY += -0.08 + (double)f9 * 0.06;
        double d5;
        if (e->motionY < 0.0 && d6 > 0.0) {
            d5 = e->motionY * -0.1 * (double)f9;
            e->motionY += d5;
            e->motionX += look.x * d5 / d6;
            e->motionZ += look.z * d5 / d6;
        }
        if (f8 < 0.0f) {
            d5 = d7 * (double)(-mh_sin(f8)) * 0.04;
            e->motionY += d5 * 3.2;
            e->motionX -= look.x * d5 / d6;
            e->motionZ -= look.z * d5 / d6;
        }
        if (d6 > 0.0) {
            e->motionX += (look.x / d6 * d7 - e->motionX) * 0.1;
            e->motionZ += (look.z / d6 * d7 - e->motionZ) * 0.1;
        }
        e->motionX *= (double)0.99f;
        e->motionY *= (double)0.98f;
        e->motionZ *= (double)0.99f;
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        if (e->collidedHorizontally && !w->is_remote) {
            double now = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
            float hit = (float)((d7 - now) * 10.0 - 3.0);
            if (hit > 0.0f) {
                world_play_sound(w, NULL, e->posX, e->posY, e->posZ,
                                 (int)hit > 4 ? "entity.player.big_fall" : "entity.player.small_fall", SC_PLAYERS, 1.0f, 1.0f);
                entity_attack(e, DMG_FLY_INTO_WALL, hit);
            }
        }
        if (e->onGround && !w->is_remote) e->lv->fall_flying = 0;
    } else {
        float slip = 0.91f;
        if (e->onGround) slip = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY - 1.0), floor_i(e->posZ)))->slipperiness * 0.91f;
        float f = 0.16277136f / (slip * slip * slip);
        float friction = e->onGround ? entity_ai_move_speed(e) * f : e->jumpMovementFactor;
        entity_move_relative(e, strafe, vertical, forward, friction);
        slip = 0.91f;
        if (e->onGround) slip = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY - 1.0), floor_i(e->posZ)))->slipperiness * 0.91f;
        if (entity_is_on_ladder(e)) {
            e->motionX = clampd(e->motionX, (double)-0.15f, (double)0.15f);
            e->motionZ = clampd(e->motionZ, (double)-0.15f, (double)0.15f);
            e->fallDistance = 0.0f;
            if (e->motionY < -0.15) e->motionY = -0.15;
            if (entity_is_sneaking(e) && e->kind == ENT_PLAYER && e->motionY < 0.0) e->motionY = 0.0;
        }
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        if (e->collidedHorizontally && entity_is_on_ladder(e)) e->motionY = 0.2;
        int lev = (e->lv || e->kind == ENT_PLAYER) ? entity_potion_amplifier(e, EFF_LEVITATION) : -1;
        if (lev >= 0) {
            e->motionY += (0.05 * (double)(lev + 1) - e->motionY) * 0.2;
        } else {
            Chunk *c = world_get_chunk_if_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4);
            if (!w->is_remote || (c && c->loaded)) {
                if (!e->no_gravity) e->motionY -= g_portal_gravity_hook ? 0.08 * g_portal_gravity_hook(e) : 0.08;
            }
            else e->motionY = e->posY > 0.0 ? -0.1 : 0.0;
        }
        e->motionY *= (double)0.98f;
        e->motionX *= (double)slip;
        e->motionZ *= (double)slip;
    }
    e->prevLimbSwingAmount = e->limbSwingAmount;
    double ddx = e->posX - e->prevPosX, ddz = e->posZ - e->prevPosZ;
    double ddy = e->type && (e->type->flags & ETF_FLYING) ? e->posY - e->prevPosY : 0.0;
    float limb = (float)sqrt(ddx * ddx + ddy * ddy + ddz * ddz) * 4.0f;
    if (limb > 1.0f) limb = 1.0f;
    e->limbSwingAmount += (limb - e->limbSwingAmount) * 0.4f;
    e->limbSwing += e->limbSwingAmount;
}

int entity_attack(Entity *e, int source, float amount) {
    DamageSource s = ds_generic(source);
    return entity_attack_from(e, &s, amount);
}

void entity_heal(Entity *e, float amount) {
    if (e->kind == ENT_PLAYER) {
        float max = entity_max_health(e);
        if (!mods_event_living_heal(e, &amount) || amount <= 0.0f) return;   /* EntityLivingBase.heal: Forge's event */
        if (e->health > 0.0f) e->health = clampf(e->health + amount, 0.0f, max);
        return;
    }
    if (e->lv) living_heal(e, amount);
}

/* Entity.isEntityInsideOpaqueBlock */
int entity_is_in_opaque_block(Entity *e) {
    if (e->noClip) return 0;
    float eye = entity_get_eye_height(e);
    int lx = 0x7fffffff, ly = 0, lz = 0;
    for (int i = 0; i < 8; i++) {
        int y = floor_i(e->posY + (double)(((float)((i >> 0) % 2) - 0.5f) * 0.1f) + (double)eye);
        int x = floor_i(e->posX + (double)(((float)((i >> 1) % 2) - 0.5f) * e->width * 0.8f));
        int z = floor_i(e->posZ + (double)(((float)((i >> 2) % 2) - 0.5f) * e->width * 0.8f));
        if (lx == x && ly == y && lz == z) continue;
        lx = x; ly = y; lz = z;
        if (blk_causes_suffocation(world_get_state(e->world, x, y, z))) return 1;
    }
    return 0;
}

/* Entity.isInsideOfMaterial */
int entity_is_inside_of_material(Entity *e, const Material *m) {
    if (e->riding && entity_is_type(e->riding, "boat")) return 0;
    double eye = e->posY + (double)entity_get_eye_height(e);
    int x = floor_i(e->posX), y = floor_i(eye), z = floor_i(e->posZ);
    BState s = world_get_state(e->world, x, y, z);
    if (blk_material(s) != m) return 0;
    const Block *b = bs_block(s);
    /* Forge's ForgeHooks.isInsideOfMaterial: a Forge fluid is as full as its getFilledPercentage says (negative: it
     * hangs from the top of its block), any other block of the material that is no BlockLiquid is full */
    if (b->flags & BF_MOD_FLUID) {
        double filled = 1.0;
        if (g_forge_fluid_hook) g_forge_fluid_hook(0, b, e->world, x, y, z, &filled);
        return filled < 0 ? eye > (double)y + (filled + 1.0) : eye < (double)y + filled;
    }
    if (b->cls->render_type(b, s) != RENDER_LIQUID) return eye < (double)(y + 1);
    float f = liquid_height_percent(b->cls->meta_from_state(b, s)) - 0.11111111f;
    return eye < (double)((float)(y + 1) - f);
}

/* Entity.pushOutOfBlocks */
int entity_push_out_of_blocks(Entity *e, double x, double y, double z) {
    int bx = floor_i(x), by = floor_i(y), bz = floor_i(z);
    double fx = x - bx, fy = y - by, fz = z - bz;
    BoxList l = {0};
    world_get_collision_boxes(e->world, NULL, e->bb, &l);
    /* collidesWithAnyBlock ignores entities */
    int any = l.count > 0;
    free(l.boxes);
    if (!any) return 0;
    World *w = e->world;
    Facing dir = FACE_UP;
    double best = 1.0e308;
#define FULL(xx, yy, zz) blk_is_block_normal_cube(world_get_state(w, xx, yy, zz))
    if (!FULL(bx - 1, by, bz) && fx < best) { best = fx; dir = FACE_WEST; }
    if (!FULL(bx + 1, by, bz) && 1.0 - fx < best) { best = 1.0 - fx; dir = FACE_EAST; }
    if (!FULL(bx, by, bz - 1) && fz < best) { best = fz; dir = FACE_NORTH; }
    if (!FULL(bx, by, bz + 1) && 1.0 - fz < best) { best = 1.0 - fz; dir = FACE_SOUTH; }
    if (!FULL(bx, by + 1, bz) && 1.0 - fy < best) { best = 1.0 - fy; dir = FACE_UP; }
#undef FULL
    float f = jr_next_float(&e->rand) * 0.2f + 0.1f;
    float off = (float)(FACE_DX[dir] + FACE_DY[dir] + FACE_DZ[dir]);
    if (FACE_DX[dir]) { e->motionX = off * f; e->motionY *= 0.75; e->motionZ *= 0.75; }
    else if (FACE_DY[dir]) { e->motionX *= 0.75; e->motionY = off * f; e->motionZ *= 0.75; }
    else { e->motionX *= 0.75; e->motionY *= 0.75; e->motionZ = off * f; }
    return 1;
}

/* Entity.onEntityUpdate (non-player) */
void entity_base_update(Entity *e) {
    if (e->riding && e->riding->isDead) entity_dismount(e);
    if (e->ride_cooldown > 0) e->ride_cooldown--;
    e->prevDistanceWalkedModified = e->distanceWalkedModified;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationPitch = e->rotationPitch; e->prevRotationYaw = e->rotationYaw;
    entity_update_portal(e);
    if (e->portal_cooldown > 0) e->portal_cooldown--;   /* decrementTimeUntilPortal runs after the portal block */
    if (e->sprinting && !e->inWater) entity_create_running_particles(e);   /* spawnRunningParticles */
    entity_handle_water_movement(e);
    if (e->fire > 0) {
        if (e->isImmuneToFire) {
            e->fire -= 4;
            if (e->fire < 0) e->fire = 0;
        } else {
            if (e->fire % 20 == 0) entity_attack(e, DMG_ON_FIRE, 1.0f);
            e->fire--;
        }
    }
    if (entity_is_in_lava(e)) {
        if (!e->isImmuneToFire) {
            entity_attack(e, DMG_LAVA, 4.0f);
            entity_set_fire(e, 15);
        }
        e->fallDistance *= 0.5f;
    }
    if (e->posY < -64.0) {
        if (e->lv) entity_attack(e, DMG_OUT_OF_WORLD, 4.0f);
        else entity_set_dead(e);
    }
    e->first_update_done = 1;   /* Entity.firstUpdate = false */
}

void entity_set_dead(Entity *e) {
    if (!e) return;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->set_dead) { vt->set_dead(e); sb_entity_removed(e); return; }
    }
    e->isDead = 1;
    sb_entity_removed(e);   /* ServerWorldEventHandler.onEntityRemoved -> Scoreboard.removeEntity (commands agent) */
}

/* Entity.applyEntityCollision */
void entity_apply_entity_collision(Entity *e, Entity *other) {
    if (entity_is_riding_same(e, other)) return;
    if (other->noClip || e->noClip) return;
    double dx = other->posX - e->posX, dz = other->posZ - e->posZ;
    double d = fabs(dx) > fabs(dz) ? fabs(dx) : fabs(dz);
    if (d >= (double)0.01f) {
        d = (double)(float)sqrt(d);
        dx /= d; dz /= d;
        double inv = 1.0 / d;
        if (inv > 1.0) inv = 1.0;
        dx *= inv; dz *= inv;
        dx *= (double)0.05f; dz *= (double)0.05f;
        dx *= (double)(1.0f - (float)e->entityCollisionReduction);
        dz *= (double)(1.0f - (float)e->entityCollisionReduction);
        if (!entity_is_being_ridden(e)) entity_add_velocity(e, -dx, 0.0, -dz);
        if (!entity_is_being_ridden(other)) entity_add_velocity(other, dx, 0.0, dz);
    }
}

int entity_can_be_collided_with(const Entity *e) {
    if (e->kind == ENT_PLAYER) return !(e->player && e->player->game_type == 3);
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->can_be_collided_with) return vt->can_be_collided_with(e);
    }
    return e->lv != NULL && !e->isDead;
}

int entity_can_be_pushed(const Entity *e) {
    if (e->kind == ENT_PLAYER) return !(e->player && e->player->game_type == 3) && !e->isDead;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->can_be_pushed) return vt->can_be_pushed(e);
    }
    return e->lv != NULL && !e->isDead;
}

/* ------------------------------------------------------------------ riding */
int entity_is_being_ridden(const Entity *e) { return e->passenger_count > 0; }

int entity_is_passenger_of(const Entity *e, const Entity *vehicle) {
    for (int i = 0; i < vehicle->passenger_count; i++) if (vehicle->passengers[i] == e) return 1;
    return 0;
}

Entity *entity_lowest_riding(Entity *e) {
    Entity *x = e;
    int guard = 0;
    while (x->riding && guard++ < 16) x = x->riding;
    return x;
}

int entity_is_riding_same(Entity *a, Entity *b) { return entity_lowest_riding(a) == entity_lowest_riding(b); }

Entity *entity_controlling_passenger(Entity *e) {
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->controlling_passenger) return vt->controlling_passenger(e);
    }
    return e->passenger_count ? e->passengers[0] : NULL;
}

int entity_start_riding(Entity *e, Entity *vehicle, int force) {
    for (Entity *x = vehicle; x; x = x->riding) if (x == e) return 0;
    /* ForgeEventFactory.canMountEntity(this, entityIn, true): EntityMountEvent; cancelled, the rider is put back
     * where it was and does not mount */
    if (!mods_event_entity_mount(e, vehicle, 1)) {
        entity_set_position(e, e->prevPosX, e->prevPosY, e->prevPosZ);
        return 0;
    }
    if (!force) {
        if (e->ride_cooldown > 0) return 0;
        const EntityVT *vt = vehicle->type ? entity_vt(vehicle) : NULL;
        int fits = vehicle->passenger_count < 1;
        if (vt && vt->can_fit_passenger) fits = vt->can_fit_passenger(vehicle, e);
        if (!fits) return 0;
    }
    if (e->riding) entity_dismount(e);
    if (vehicle->passenger_count == vehicle->passenger_cap) {
        vehicle->passenger_cap = vehicle->passenger_cap ? vehicle->passenger_cap * 2 : 4;
        vehicle->passengers = xrealloc(vehicle->passengers, sizeof(Entity *) * (size_t)vehicle->passenger_cap);
    }
    e->riding = vehicle;
    entity_riding_changed();
    if (e->kind == ENT_PLAYER && !(vehicle->passenger_count && vehicle->passengers[0]->kind == ENT_PLAYER)) {
        memmove(&vehicle->passengers[1], &vehicle->passengers[0], sizeof(Entity *) * (size_t)vehicle->passenger_count);
        vehicle->passengers[0] = e;
    } else {
        vehicle->passengers[vehicle->passenger_count] = e;
    }
    vehicle->passenger_count++;
    if (e->lv && e->lv->leashed) leash_clear(e, 1, 1);   /* EntityLiving.startRiding */
    return 1;
}

void entity_dismount(Entity *e) {
    Entity *v = e->riding;
    if (!v) return;
    /* Entity.dismountRidingEntity: ForgeEventFactory.canMountEntity(this, ridingEntity, false). A cancelled one keeps
     * the rider on - unless either of them is going (an entity leaving the world must let go of the other) */
    if (!e->isDead && !v->isDead && !mods_event_entity_mount(e, v, 0)) {
        entity_set_position(e, e->prevPosX, e->prevPosY, e->prevPosZ);
        return;
    }
    e->riding = NULL;
    entity_riding_changed();
    for (int i = 0; i < v->passenger_count; i++) {
        if (v->passengers[i] != e) continue;
        memmove(&v->passengers[i], &v->passengers[i + 1], sizeof(Entity *) * (size_t)(v->passenger_count - i - 1));
        v->passenger_count--;
        break;
    }
    v->ride_cooldown = 60;
    if (e->kind == ENT_PLAYER) e->ride_cooldown = 0;
    /* EntityLivingBase.dismountRidingEntity -> dismountEntity */
    if (e->kind == ENT_PLAYER || e->lv) {
        if (entity_is_type(v, "boat") || (v->type && (entity_is_type(v, "horse") || entity_is_type(v, "donkey") || entity_is_type(v, "mule") ||
                                                       entity_is_type(v, "skeleton_horse") || entity_is_type(v, "zombie_horse") || entity_is_type(v, "llama")))) {
            double d = (double)(e->width / 2.0f + v->width / 2.0f) + 0.4;
            float off = entity_is_type(v, "boat") ? 0.0f : 1.5707964f * -1.0f;
            float f2 = -mh_sin(-e->rotationYaw * RAD - (float)M_PI + off);
            float f3 = -mh_cos(-e->rotationYaw * RAD - (float)M_PI + off);
            double d2 = fabs(f2) > fabs(f3) ? d / fabs(f2) : d / fabs(f3);
            double x = e->posX + f2 * d2, z = e->posZ + f3 * d2;
            entity_set_position(e, x, v->posY + v->height + 0.001, z);
            if (!world_collides_with_any(e->world, NULL, e->bb)) return;
            entity_set_position(e, x, v->posY + v->height + 1.001, z);
            if (!world_collides_with_any(e->world, NULL, e->bb)) return;
            entity_set_position(e, v->posX, v->posY + e->height + 0.001, v->posZ);
            return;
        }
        entity_set_position(e, v->posX, v->bb.minY + v->height, v->posZ);
        if (v->type && entity_vt(v)->dismount_at) entity_vt(v)->dismount_at(v, e);   /* [bodies] */
    }
}

void entity_remove_passengers(Entity *e) {
    for (int i = e->passenger_count - 1; i >= 0; i--) if (e->passengers[i]) entity_dismount(e->passengers[i]);
    e->passenger_count = 0;
    entity_riding_changed();
}

void entity_update_passenger_default(Entity *vehicle, Entity *passenger) {
    if (!entity_is_passenger_of(passenger, vehicle)) return;
    double mounted = (double)vehicle->height * 0.75, yoff = 0.0;
    if (vehicle->type) {
        const EntityVT *vt = entity_vt(vehicle);
        if (vt->mounted_y_offset) mounted = vt->mounted_y_offset(vehicle);
    }
    if (passenger->kind == ENT_PLAYER) yoff = -0.35;
    else if (passenger->type) {
        const EntityVT *pvt = entity_vt(passenger);
        if (pvt->y_offset) yoff = pvt->y_offset(passenger);
    }
    entity_set_position(passenger, vehicle->posX, vehicle->posY + mounted + yoff, vehicle->posZ);
}

static void update_passenger(Entity *vehicle, Entity *passenger) {
    if (vehicle->type) {
        const EntityVT *vt = entity_vt(vehicle);
        if (vt->update_passenger) { vt->update_passenger(vehicle, passenger); return; }
    }
    entity_update_passenger_default(vehicle, passenger);
}

/* EntityPlayer.updateRidden subset for the local player */
void entity_player_update_ridden(Entity *player) {
    Entity *v = player->riding;
    if (!v) return;
    Player *p = player->player;
    if (v->isDead) { entity_dismount(player); return; }
    if (p && p->input.sneak) {
        entity_dismount(player);
        p->e.sneaking = 0;
        return;
    }
    player->prevPosX = player->posX; player->prevPosY = player->posY; player->prevPosZ = player->posZ;
    player->motionX = player->motionY = player->motionZ = 0.0;
    player->fallDistance = 0.0f;
    update_passenger(v, player);
    player->onGround = 0;
}

/* ------------------------------------------------------------------ misc world helpers */
float world_light_brightness(World *w, int x, int y, int z) {
    int l = world_get_light(w, x, y, z, 1);
    float base = w->dimension == -1 ? 0.1f : 0.0f;
    float f1 = 1.0f - (float)l / 15.0f;
    return (1.0f - f1) / (f1 * 3.0f + 1.0f) * (1.0f - base) + base;
}

int world_light_from_neighbors(World *w, int x, int y, int z) { return world_get_light(w, x, y, z, 1); }

float entity_brightness(Entity *e) {
    /* audit: EntityBlaze / EntityMagmaCube.getBrightness -> 1.0f (EntityMob idle-time bump, spawn checks) */
    if (e->type && (entity_is_type(e, "blaze") || entity_is_type(e, "magma_cube"))) return 1.0f;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    if (!world_is_chunk_loaded(e->world, x >> 4, z >> 4)) return 0.0f;
    return world_light_brightness(e->world, x, floor_i(e->posY + entity_get_eye_height(e)), z);
}

/* EntityLivingBase.canEntityBeSeen */
int entity_can_see(Entity *e, Entity *other) {
    Vec3d a = v3d(e->posX, e->posY + entity_get_eye_height(e), e->posZ);
    Vec3d b = v3d(other->posX, other->posY + entity_get_eye_height(other), other->posZ);
    return world_ray_trace(e->world, a, b, 0, 1, 0).type == HIT_MISS;
}

/* gamerule_bool, gamerule_int_value: world.c (the root World's rules, parsed as GameRules.Value) */

int world_is_daytime(World *w) { return w->skylight_subtracted < 4; }

int world_can_see_sky_at(World *w, int x, int y, int z) { return world_can_see_sky(w, x, y, z); }

/* World.isRainingAt */
int world_is_raining_at(World *w, int x, int y, int z) {
    if (!((double)w->rain_strength > 0.2)) return 0;   /* World.isRaining: (double) > 0.2 */
    if (!w->has_sky_light || w->dimension != 0) return 0;
    if (!world_can_see_sky(w, x, y, z)) return 0;
    if (world_get_top_solid_or_liquid(w, x, z) > y) return 0;
    int biome = world_get_biome(w, x, z);
    if (gen_biome_temperature_at(biome, x, y, z) < 0.15f) return 0;   /* snow */
    /* Biome.canRain: deserts / savannas / mesas / nether / end have rain disabled (rainfall 0) */
    return gen_biome_rainfall(biome) > 0.0f;
}

/* ------------------------------------------------------------------ uuid / nbt helpers */
void entity_random_uuid(Entity *e) {
    /* MathHelper.getRandomUUID(rand): version 4 */
    int64_t most = jr_next_long(&e->rand), least = jr_next_long(&e->rand);
    most = (int64_t)(((uint64_t)most & ~0xF000ULL) | 0x4000ULL);
    least = (int64_t)(((uint64_t)least & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL);
    e->uuid_most = most; e->uuid_least = least;
}

Nbt *nbt_list(const char *name, TagType t) { Nbt *l = nbt_new(TAG_LIST, name); l->list_type = t; return l; }

Nbt *nbt_double_list(const char *name, double a, double b, double c) {
    Nbt *l = nbt_list(name, TAG_DOUBLE);
    double v[3] = {a, b, c};
    for (int i = 0; i < 3; i++) { Nbt *d = nbt_new(TAG_DOUBLE, NULL); d->v.d = v[i]; nbt_add(l, d); }
    return l;
}

Nbt *nbt_float_list(const char *name, float a, float b) {
    Nbt *l = nbt_list(name, TAG_FLOAT);
    float v[2] = {a, b};
    for (int i = 0; i < 2; i++) { Nbt *d = nbt_new(TAG_FLOAT, NULL); d->v.d = v[i]; nbt_add(l, d); }
    return l;
}

void nbt_set_uuid(Nbt *c, const char *prefix, int64_t most, int64_t least) {
    char k[64];
    snprintf(k, sizeof k, "%sMost", prefix); nbt_set_int(c, TAG_LONG, k, most);
    snprintf(k, sizeof k, "%sLeast", prefix); nbt_set_int(c, TAG_LONG, k, least);
}

int nbt_get_uuid(const Nbt *c, const char *prefix, int64_t *most, int64_t *least) {
    char k1[64], k2[64];
    snprintf(k1, sizeof k1, "%sMost", prefix);
    snprintf(k2, sizeof k2, "%sLeast", prefix);
    Nbt *a = nbt_get(c, k1), *b = nbt_get(c, k2);
    if (!a || !b || a->type != TAG_LONG || b->type != TAG_LONG) return 0;
    *most = a->v.i; *least = b->v.i;
    return 1;
}

/* ------------------------------------------------------------------ NBT merge (keeps unknown data and key order) */
static const char *const REMOVABLE_KEYS[] = {
    "CustomName", "CustomNameVisible", "Silent", "NoGravity", "Glowing", "Passengers", "ActiveEffects", "DeathLootTable",
    "DeathLootTableSeed", "NoAI", "LoveCauseMost", "LoveCauseLeast", "Leash", "ArmorItem", "SaddleItem", "DecorItem",
    "Item", "Potion", "CustomPotionEffects", "ConversionPlayerMost", "ConversionPlayerLeast", "HurtByMost", "HurtByLeast",
    "carried", "carriedData", "Owner", "Thrower", "Offers", "Modifiers", "BoundX", "BoundY", "BoundZ",
    "OwnerUUIDMost", "OwnerUUIDLeast", "Explosion", "FireworksItem", "BeamTarget", "Target", "Steer", "APX", "APY", "APZ",
    "DisplayState", "DisplayOffset", "CustomDisplayTile",
    /* EntityMinecartContainer.addLoot drops the pending table once it is rolled, and writeEntityToNBT then writes
     * Items instead; without these the merge would keep the loaded LootTable and the cart would look unlooted again
     * after every save. */
    "LootTable", "LootTableSeed", NULL};

static int is_removable(const char *name) {
    for (int i = 0; REMOVABLE_KEYS[i]; i++) if (!strcmp(REMOVABLE_KEYS[i], name)) return 1;
    return 0;
}

static void nbt_merge(Nbt *dst, const Nbt *src);

static const char *list_key_name(const char *list_name) {
    if (!list_name) return NULL;
    if (!strcmp(list_name, "Attributes")) return "Name";
    if (!strcmp(list_name, "Modifiers")) return "UUIDMost";
    if (!strcmp(list_name, "ActiveEffects")) return "Id";
    return NULL;
}

static int list_elem_key_eq(const Nbt *a, const Nbt *b, const char *key) {
    Nbt *x = nbt_get(a, key), *y = nbt_get(b, key);
    if (!x || !y || x->type != y->type) return 0;
    if (x->type == TAG_STRING) return !strcmp(x->str ? x->str : "", y->str ? y->str : "");
    if (!strcmp(key, "UUIDMost")) {
        Nbt *x2 = nbt_get(a, "UUIDLeast"), *y2 = nbt_get(b, "UUIDLeast");
        return x->v.i == y->v.i && x2 && y2 && x2->v.i == y2->v.i;
    }
    return x->v.i == y->v.i;
}

static void nbt_replace_value(Nbt *dst, const Nbt *src) {
    /* same type scalar / array: overwrite in place */
    dst->v = src->v;
    if (src->type == TAG_STRING) { free(dst->str); dst->str = xstrdup(src->str ? src->str : ""); }
    if (src->type == TAG_BYTE_ARRAY) { free(dst->bytes); dst->bytes = xmalloc((size_t)src->count + 1); memcpy(dst->bytes, src->bytes, (size_t)src->count); dst->count = src->count; }
    if (src->type == TAG_INT_ARRAY) { free(dst->ints); dst->ints = xmalloc(sizeof(int32_t) * ((size_t)src->count + 1)); memcpy(dst->ints, src->ints, sizeof(int32_t) * (size_t)src->count); dst->count = src->count; }
    if (src->type == TAG_LONG_ARRAY) { free(dst->longs); dst->longs = xmalloc(sizeof(int64_t) * ((size_t)src->count + 1)); memcpy(dst->longs, src->longs, sizeof(int64_t) * (size_t)src->count); dst->count = src->count; }
}

static void nbt_merge_list(Nbt *dst, const Nbt *src) {
    const char *key = list_key_name(dst->name);
    if (key && src->count && dst->count && src->list_type == TAG_COMPOUND && dst->list_type == TAG_COMPOUND) {
        Nbt **out = NULL; int n = 0;
        char *used = xcalloc((size_t)src->count + 1, 1);
        for (int i = 0; i < dst->count; i++) {
            Nbt *d = dst->children[i];
            int match = -1;
            for (int j = 0; j < src->count; j++) if (!used[j] && list_elem_key_eq(d, src->children[j], key)) { match = j; break; }
            if (match >= 0) {
                used[match] = 1;
                nbt_merge(d, src->children[match]);
                out = xrealloc(out, sizeof(Nbt *) * (size_t)(n + 1)); out[n++] = d;
            } else if (!strcmp(dst->name, "Attributes") && attribute_by_name(nbt_string(d, "Name", "")) < 0) {
                out = xrealloc(out, sizeof(Nbt *) * (size_t)(n + 1)); out[n++] = d;   /* unknown attribute: keep */
            } else {
                nbt_free(d);
            }
        }
        for (int j = 0; j < src->count; j++) {
            if (used[j]) continue;
            out = xrealloc(out, sizeof(Nbt *) * (size_t)(n + 1));
            out[n++] = nbt_clone(src->children[j]);
        }
        free(used);
        free(dst->children);
        dst->children = out;
        dst->count = n;
        return;
    }
    if (dst->count == src->count && (dst->count == 0 || dst->list_type == src->list_type)) {
        for (int i = 0; i < dst->count; i++) {
            Nbt *d = dst->children[i];
            const Nbt *s = src->children[i];
            if (d->type != s->type) { nbt_free(d); dst->children[i] = nbt_clone(s); free(dst->children[i]->name); dst->children[i]->name = NULL; continue; }
            if (s->type == TAG_COMPOUND) nbt_merge(d, s);
            else if (s->type == TAG_LIST) nbt_merge_list(d, s);
            else nbt_replace_value(d, s);
        }
        if (dst->count == 0) dst->list_type = src->list_type;
        return;
    }
    /* replace wholesale */
    for (int i = 0; i < dst->count; i++) nbt_free(dst->children[i]);
    free(dst->children);
    dst->children = NULL;
    dst->count = 0;
    dst->list_type = src->list_type;
    for (int i = 0; i < src->count; i++) {
        Nbt *c = nbt_clone(src->children[i]);
        nbt_add(dst, c);
    }
}

static void nbt_merge(Nbt *dst, const Nbt *src) {
    for (int i = 0; i < src->count; i++) {
        const Nbt *s = src->children[i];
        if (!s->name) continue;
        Nbt *d = nbt_get(dst, s->name);
        if (!d || d->type != s->type) { nbt_add(dst, nbt_clone(s)); continue; }
        if (s->type == TAG_COMPOUND) nbt_merge(d, s);
        else if (s->type == TAG_LIST) nbt_merge_list(d, s);
        else nbt_replace_value(d, s);
    }
    for (int i = 0; i < dst->count; i++) {
        const char *n = dst->children[i]->name;
        if (n && is_removable(n) && !nbt_get(src, n)) { nbt_remove(dst, n); i--; }
    }
}

/* ------------------------------------------------------------------ entity creation */
void (*g_mods_entity_created_hook)(Entity *e);
void (*g_mods_entity_tick_hook)(Entity *e);
void (*g_mods_entity_client_tick_hook)(Entity *e);
void (*g_mods_entity_status_hook)(Entity *e, int status);
void (*g_mods_entity_track_hook)(Entity *e, Entity *player, int add);
void (*g_mods_player_release_hook)(Entity *player);
void (*g_mods_entity_save_hook)(Entity *e, struct Nbt *out);
int (*g_mods_entity_interact_hook)(Entity *e, Entity *player, int hand);
int (*g_mods_entity_attack_hook)(Entity *e, Entity *attacker, float amount);
int (*g_mods_entity_attack_from_hook)(Entity *e, const DamageSource *s, float amount, int *result);
int (*g_mods_entity_fall_hook)(Entity *e, double dy, int on_ground, float *fall);
int (*g_mods_entity_tracking_hook)(const EntityType *t, int *range, int *freq, int *velocity);
const char *(*g_mods_entity_base_hook)(const EntityType *t);

const char *entity_type_base_name(const EntityType *t) {
    return t && t->legacy_id >= 300 && g_mods_entity_base_hook ? g_mods_entity_base_hook(t) : NULL;
}

Entity *entity_create(World *w, const EntityType *t) {
    if (!t) return NULL;
    Entity *e = xmalloc(sizeof *e);
    entity_init(e, w, t->kind);
    e->type = t;
    if (t->data_size) e->data = xcalloc(1, t->data_size);
    e->prevent_spawning = t->kind == ENT_OTHER || t->kind == ENT_VEHICLE || t->kind == ENT_HANGING;
    e->isImmuneToFire = (t->flags & ETF_IMMUNE_FIRE) != 0;
    entity_set_size(e, t->width, t->height);
    entity_random_uuid(e);
    if (t->flags & ETF_LIVING) living_construct(e);
    const EntityVT *vt = entity_vt(e);
    if (vt->construct) vt->construct(e);
    e->eyeHeight = entity_get_eye_height(e);
    /* mods.h: a mod type's own attributes, after the base type's constructor has set the base's.
     * NULL unless a mod is loaded, exactly like g_mods_blocks_hook and for the same linking reason. */
    if (g_mods_entity_created_hook) g_mods_entity_created_hook(e);
    return e;
}

Entity *entity_create_by_name(World *w, const char *name) {
    const EntityType *t = entity_type_by_name(name);
    return t && !(t->flags & ETF_UNKNOWN) ? entity_create(w, t) : NULL;
}

/* The IEntityLivingData argument of the onInitialSpawn call in progress. Nested spawns made from inside one
 * (zombie chicken jockeys, spider jockey skeletons) pass null, so the pointer is saved and restored around each call. */
static SC_THREAD_LOCAL SpawnGroupData *g_spawn_group;
SpawnGroupData *entity_spawn_group(void) { return g_spawn_group; }

void entity_after_spawn_init_group(Entity *e, SpawnGroupData *g) {
    if (!e->lv || !e->lv->is_mob) return;
    const EntityVT *vt = entity_vt(e);
    float clamped = difficulty_clamped_at(e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
    SpawnGroupData *saved = g_spawn_group;
    g_spawn_group = g;
    if (vt->on_initial_spawn) vt->on_initial_spawn(e, clamped);
    else living_on_initial_spawn(e, clamped);
    g_spawn_group = saved;
}

void entity_after_spawn_init(Entity *e) { entity_after_spawn_init_group(e, NULL); }

Entity *entity_summon_nbt(World *w, const char *name, double x, double y, double z, const Nbt *tag) {
    const EntityType *t = entity_type_by_name(name);
    if (!t || (t->flags & ETF_UNKNOWN)) return NULL;
    Entity *e = NULL;
    if (tag && tag->count > 0) {
        Nbt *c = nbt_clone(tag);
        free(c->name); c->name = NULL;
        nbt_set_string(c, "id", t->name);
        nbt_add(c, nbt_double_list("Pos", x, y, z));
        e = entity_create_from_nbt(w, c, 1);
        nbt_free(c);
        if (e) entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
        return e;
    }
    e = entity_create(w, t);
    entity_set_location_and_angles(e, x, y, z, jr_next_float(&w->rand) * 360.0f, 0.0f);
    if (e->lv) { e->rotationYawHead = e->renderYawOffset = e->rotationYaw; }
    entity_after_spawn_init(e);
    world_add_entity(w, e);
    return e;
}

/* AnvilChunkLoader.readWorldEntityPos(compound, world, x, y, z, true): readFromNBT, placed with the compound's
 * rotation, into the world, then its passengers the same way, each riding it */
static Entity *read_world_entity_pos(World *w, const Nbt *c, double x, double y, double z) {
    Entity *e = entity_create_from_nbt(w, c, 0);
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
    world_add_entity(w, e);
    Nbt *pl = nbt_get(c, "Passengers");
    for (int i = 0; pl && pl->type == TAG_LIST && i < pl->count; i++) {
        Entity *p = read_world_entity_pos(w, pl->children[i], x, y, z);
        if (p) entity_start_riding(p, e, 1);
    }
    return e;
}

/* CommandSummon.execute: the entity is always made from a compound - {id} plus the command's tag - by
 * readWorldEntityPos, placed again, and only when no tag was given does an EntityLiving get onInitialSpawn, after it
 * is in the world. So a summoned entity's readEntityFromNBT always runs (a Forge mod's included: Twilight Forest's
 * lich reads ShieldStrength 0 from a compound that has none) and nothing draws a random yaw. */
Entity *entity_summon_command(World *w, const char *name, double x, double y, double z, const Nbt *tag) {
    const EntityType *t = entity_type_by_name(name);
    if (!t || (t->flags & ETF_UNKNOWN)) return NULL;
    Nbt *c = tag ? nbt_clone(tag) : nbt_new(TAG_COMPOUND, NULL);
    free(c->name); c->name = NULL;
    nbt_set_string(c, "id", t->name);
    Entity *e = read_world_entity_pos(w, c, x, y, z);
    nbt_free(c);
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
    if (!tag) entity_after_spawn_init(e);
    return e;
}

Entity *entity_summon(World *w, const char *name, double x, double y, double z) {
    return entity_summon_nbt(w, name, x, y, z, NULL);
}

Entity *world_spawn_mob_at(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_summon(w, name, x, y, z);
    if (e && e->lv) living_enable_persistence(e);
    return e;
}

/* ------------------------------------------------------------------ entity NBT */
static Nbt *entity_write_fresh(Entity *e) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    nbt_add(t, nbt_double_list("Pos", e->posX, e->posY, e->posZ));
    nbt_add(t, nbt_double_list("Motion", e->motionX, e->motionY, e->motionZ));
    nbt_add(t, nbt_float_list("Rotation", e->rotationYaw, e->rotationPitch));
    nbt_set_double(t, TAG_FLOAT, "FallDistance", e->fallDistance);
    nbt_set_int(t, TAG_SHORT, "Fire", (int16_t)e->fire);
    nbt_set_int(t, TAG_SHORT, "Air", (int16_t)e->air);
    nbt_set_int(t, TAG_BYTE, "OnGround", e->onGround ? 1 : 0);
    nbt_set_int(t, TAG_INT, "Dimension", e->dimension);
    nbt_set_int(t, TAG_BYTE, "Invulnerable", e->invulnerable ? 1 : 0);
    nbt_set_int(t, TAG_INT, "PortalCooldown", e->portal_cooldown);
    nbt_set_uuid(t, "UUID", e->uuid_most, e->uuid_least);
    if (e->custom_name && e->custom_name[0]) nbt_set_string(t, "CustomName", e->custom_name);
    if (e->custom_name_visible) nbt_set_int(t, TAG_BYTE, "CustomNameVisible", 1);
    if (e->silent) nbt_set_int(t, TAG_BYTE, "Silent", 1);
    if (e->no_gravity) nbt_set_int(t, TAG_BYTE, "NoGravity", 1);
    if (e->glowing) nbt_set_int(t, TAG_BYTE, "Glowing", 1);
    if (e->lv) living_write_nbt(e, t);
    const EntityVT *vt = entity_vt(e);
    if (vt->write_nbt) vt->write_nbt(e, t);
    if (e->passenger_count) {
        Nbt *pl = nbt_list("Passengers", TAG_COMPOUND);
        for (int i = 0; i < e->passenger_count; i++) {
            Nbt *pc = e->passengers[i]->kind == ENT_PLAYER ? NULL : entity_to_nbt(e->passengers[i], NULL);
            if (pc) nbt_add(pl, pc);
        }
        if (pl->count) nbt_add(t, pl); else nbt_free(pl);
    }
    return t;
}

Nbt *entity_to_nbt(Entity *e, const char *name) {
    if (!e->type || e->kind == ENT_PLAYER || e->isDead) return NULL;
    if (e->type->flags & ETF_NO_SAVE) return NULL;
    if (e->type->flags & ETF_UNKNOWN) {
        if (!e->raw_nbt) return NULL;
        Nbt *c = nbt_clone(e->raw_nbt);
        free(c->name); c->name = name ? xstrdup(name) : NULL;
        return c;
    }
    Nbt *fresh = entity_write_fresh(e);
    Nbt *out;
    if (e->raw_nbt) {
        out = nbt_clone(e->raw_nbt);
        /* "id" first like vanilla writeToNBTOptional */
        nbt_merge(out, fresh);
        nbt_free(fresh);
    } else {
        out = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(out, "id", e->type->name);
        for (int i = 0; i < fresh->count; i++) { nbt_add(out, fresh->children[i]); }
        free(fresh->children); fresh->children = NULL; fresh->count = 0;
        nbt_free(fresh);
    }
    /* a Forge entity's own fields (writeEntityToNBT) */
    if ((e->type->flags & (ETF_SCRIPTED | ETF_SIM)) && g_mods_entity_save_hook) g_mods_entity_save_hook(e, out);
    free(out->name); out->name = name ? xstrdup(name) : NULL;
    return out;
}

/* NBTTagList.getDoubleAt / getFloatAt of compound.getTagList(key, type): an element of that type, or 0 */
static double nbt_list_at(const Nbt *l, int i, TagType type) {
    if (!l || l->type != TAG_LIST || i < 0 || i >= l->count || l->children[i]->type != type) return 0.0;
    return l->children[i]->v.d;
}

static void entity_read_base(Entity *e, const Nbt *t) {
    Nbt *pos = nbt_get(t, "Pos"), *mot = nbt_get(t, "Motion"), *rot = nbt_get(t, "Rotation");
    /* Entity.readFromNBT reads all three lists unconditionally: what a compound leaves out (a summoned entity's
     * {id} alone) is 0, whatever the constructor set (EntityLivingBase's random yaw) */
    e->motionX = nbt_list_at(mot, 0, TAG_DOUBLE); e->motionY = nbt_list_at(mot, 1, TAG_DOUBLE); e->motionZ = nbt_list_at(mot, 2, TAG_DOUBLE);
    if (fabs(e->motionX) > 10.0) e->motionX = 0.0;
    if (fabs(e->motionY) > 10.0) e->motionY = 0.0;
    if (fabs(e->motionZ) > 10.0) e->motionZ = 0.0;
    e->posX = nbt_list_at(pos, 0, TAG_DOUBLE); e->posY = nbt_list_at(pos, 1, TAG_DOUBLE); e->posZ = nbt_list_at(pos, 2, TAG_DOUBLE);
    e->lastTickPosX = e->prevPosX = e->posX;
    e->lastTickPosY = e->prevPosY = e->posY;
    e->lastTickPosZ = e->prevPosZ = e->posZ;
    e->rotationYaw = (float)nbt_list_at(rot, 0, TAG_FLOAT);
    e->rotationPitch = (float)nbt_list_at(rot, 1, TAG_FLOAT);
    e->prevRotationYaw = e->rotationYaw;
    e->prevRotationPitch = e->rotationPitch;
    e->rotationYawHead = e->prevRotationYawHead = e->rotationYaw;
    e->renderYawOffset = e->prevRenderYawOffset = e->rotationYaw;
    e->fallDistance = nbt_float(t, "FallDistance", 0.0f);
    e->fire = (int16_t)nbt_int(t, "Fire", 0);
    e->air = (int16_t)nbt_int(t, "Air", 0);
    e->onGround = nbt_int(t, "OnGround", 0) != 0;
    if (nbt_has(t, "Dimension")) e->dimension = (int)nbt_int(t, "Dimension", 0);
    e->invulnerable = nbt_int(t, "Invulnerable", 0) != 0;
    e->portal_cooldown = (int)nbt_int(t, "PortalCooldown", 0);
    int64_t m, l;
    if (nbt_get_uuid(t, "UUID", &m, &l)) { e->uuid_most = m; e->uuid_least = l; }
    entity_set_position(e, e->posX, e->posY, e->posZ);
    entity_set_rotation(e, e->rotationYaw, e->rotationPitch);
    const char *cn = nbt_string(t, "CustomName", NULL);
    Nbt *cnt = nbt_get(t, "CustomName");
    if (cn && cnt && cnt->type == TAG_STRING) { free(e->custom_name); e->custom_name = xstrdup(cn); }
    e->custom_name_visible = nbt_int(t, "CustomNameVisible", 0) != 0;
    e->silent = nbt_int(t, "Silent", 0) != 0;
    e->no_gravity = nbt_int(t, "NoGravity", 0) != 0;
    e->glowing = nbt_int(t, "Glowing", 0) != 0;
}

/* [items] Entity.readFromNBT on a live entity (CommandEntityData): the reads entity_create_from_nbt makes, onto e
 * itself, so it keeps its runtime id, its riders and its AI state; Passengers is not read (readFromNBT never does) */
void entity_read_nbt_live(Entity *e, const Nbt *tag) {
    if (!e || !tag || tag->type != TAG_COMPOUND || !e->type) return;
    nbt_free(e->raw_nbt);
    e->raw_nbt = nbt_clone(tag);
    free(e->raw_nbt->name); e->raw_nbt->name = NULL;
    nbt_set_string(e->raw_nbt, "id", entity_type_name(e));
    nbt_remove(e->raw_nbt, "Passengers");
    entity_read_base(e, tag);
    if (!(e->type->flags & ETF_UNKNOWN)) {
        const EntityVT *vt = entity_vt(e);
        if (e->lv) living_read_nbt(e, tag);
        if (vt->read_nbt) vt->read_nbt(e, tag);
        entity_set_position(e, e->posX, e->posY, e->posZ);
        e->eyeHeight = entity_get_eye_height(e);
    }
}

Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world) {
    if (!tag || tag->type != TAG_COMPOUND) return NULL;
    const char *id = nbt_string(tag, "id", NULL);
    const EntityType *t = id ? entity_type_by_resource(id) : NULL;   /* EntityList.createEntityFromNBT */
    if (!t || (t->flags & ETF_UNKNOWN)) {
        /* an id no entity is registered under (a mod's, with the mod gone): null, so AnvilChunkLoader.readWorldEntity
         * leaves it - and its passengers - out of the world, and the chunk's next save drops them */
        log_warn("Skipping Entity with id %s", id ? id : "");
        return NULL;
    }
    Entity *e = entity_create(w, t);
    e->raw_nbt = nbt_clone(tag);
    free(e->raw_nbt->name); e->raw_nbt->name = NULL;
    /* passengers are stored inside the vehicle's compound only */
    nbt_remove(e->raw_nbt, "Passengers");
    entity_read_base(e, tag);
    if (!(t->flags & ETF_UNKNOWN)) {
        const EntityVT *vt = entity_vt(e);
        if (e->lv) living_read_nbt(e, tag);
        if (vt->read_nbt) vt->read_nbt(e, tag);
        entity_set_position(e, e->posX, e->posY, e->posZ);   /* shouldSetPosAfterLoading */
        e->eyeHeight = entity_get_eye_height(e);
    }
    if (add_to_world) world_add_entity(w, e);
    Nbt *pl = nbt_get(tag, "Passengers");
    if (pl && pl->type == TAG_LIST && add_to_world) {
        for (int i = 0; i < pl->count; i++) {
            Entity *p = entity_create_from_nbt(w, pl->children[i], 1);
            if (p) entity_start_riding(p, e, 1);
        }
    }
    return e;
}

/* [worldgen] Template.addEntitiesToWorld for one entity: EntityList.createEntityFromNBT (which reads no passengers and
 * gives null for an unknown id), then setLocationAndAngles - the position is the compound's own Pos, and rotationYaw
 * becomes yaw while prevRotationYaw, rotationYawHead and renderYawOffset keep what readFromNBT gave them - and
 * World.spawnEntity. Returns 1 when the entity was spawned. */
int entity_spawn_template(World *w, const Nbt *tag, float yaw) {
    Entity *e = entity_create_from_nbt(w, tag, 0);
    if (!e) return 0;
    if (e->type && (e->type->flags & ETF_UNKNOWN)) { entity_free(e); return 0; }
    e->rotationYaw = yaw;
    world_add_entity(w, e);
    return 1;
}

/* ------------------------------------------------------------------ chunk integration */
/* the chunk whose entity list holds e (vanilla keeps a loaded entity in the chunk it was read from until it ticks) */
static int entity_in_chunk(const Entity *e, int cx, int cz) {
    return e->chunk_x == cx && e->chunk_z == cz;
}

void entities_load_chunk(World *w, Chunk *c) {
    if (!c || !c->entities_nbt) return;
    Nbt *list = c->entities_nbt;
    c->entities_nbt = NULL;
    if (list->type == TAG_LIST) {
        for (int i = 0; i < list->count; i++) {
            Entity *e = entity_create_from_nbt(w, list->children[i], 1);
            if (e && (e->chunk_x != c->cx || e->chunk_z != c->cz)) { e->chunk_x = c->cx; e->chunk_z = c->cz; }
        }
    }
    nbt_free(list);
}

/* Rebuilds c->entities_nbt from the world's live entities, for AnvilChunkLoader.writeChunkToNBT (which walks
 * Chunk.getEntityLists(), AnvilChunkLoader.java:252).
 *
 * In vanilla the entities belong to the chunk: Chunk.onUnload (Chunk.java:593) hands them to World.unloadEntities,
 * which takes them out of the world but leaves Chunk.entityLists holding them, so the save that
 * ChunkProviderServer.tick makes straight afterwards (ChunkProviderServer.java:180-182) still writes them out.
 * Here the list is derived from the world's entity list instead, so once the live entities are gone there is
 * nothing left to derive it from and a second save would replace a good snapshot with an empty list. Three paths
 * save a chunk twice over exactly that boundary:
 *   world_unload_chunk   entities_unload_chunk snapshots and removes them, then chunk_save runs again;
 *   world_close          world_save_all, then world_free_entities, then world_close -> world_save_all again
 *                        (server_net.c sv_uninstall_world, dimension.c on a dimension change);
 * and without the guard below no entity survived any of them. */
void entities_save_chunk(World *w, Chunk *c) {
    if (!c) return;
    if (c->entities_detached || !w->entities) return;   /* keep the snapshot; there is nothing live to rebuild from */
    Nbt *list = nbt_list("Entities", TAG_COMPOUND);
    EntityList *l = w->entities;
    for (int i = 0; i < l->count; i++) {
        Entity *e = l->items[i];
        if (!e->type || e->riding || e->isDead || !entity_in_chunk(e, c->cx, c->cz)) continue;
        Nbt *n = entity_to_nbt(e, NULL);
        if (n) nbt_add(list, n);
    }
    nbt_free(c->entities_nbt);
    c->entities_nbt = list;
}

void entities_unload_chunk(World *w, Chunk *c) {
    if (!c) return;
    entities_save_chunk(w, c);
    /* Chunk.onUnload: from here on the chunk's own record is the only one there is, so a later save must not try to
     * rebuild it from a world the entities have just left (see entities_save_chunk). */
    c->entities_detached = 1;
    if (!w->entities) return;
    EntityList *l = w->entities;
    int any = 0;
    for (int i = 0; i < l->count; i++) {
        Entity *e = l->items[i];
        if (e->kind == ENT_PLAYER || !e->type) continue;
        Entity *root = entity_lowest_riding(e);
        if (root->kind == ENT_PLAYER || !entity_in_chunk(root, c->cx, c->cz)) continue;
        e->isDead = 1;
        any = 1;
    }
    if (any) {
        c->is_modified = 1;
        world_remove_dead_entities(w);
    }
}

/* ------------------------------------------------------------------ world tick */

/* EntityCreature, for EntityLiving.updateRidden: the living mobs that are not are the ambient, water, slime and flying
 * ones and the dragon (as leash.c's test) */
static int ridden_by_creature_class(const Entity *e) {
    static const char *not_creature[] = {"bat", "squid", "slime", "magma_cube", "ghast", "ender_dragon"};
    if (!e->lv || !e->lv->is_mob) return 0;
    for (size_t i = 0; i < sizeof not_creature / sizeof not_creature[0]; i++)
        if (entity_is_type(e, not_creature[i])) return 0;
    return 1;
}

/* World.updateEntityWithOptionalForce(e, true) */
static void tick_one(World *w, Entity *e) {
    /* WorldServer.updateEntityWithOptionalForce: a dedicated server with spawn-animals / spawn-npcs off removes the
     * animals and water mobs / villagers it updates (spawner.c) [mobs agent] */
    if (spawner_server_rejects_entity(w, e)) entity_set_dead(e);
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    if (!world_is_area_loaded(w, x - 32, 0, z - 32, x + 32, 0, z + 32)) return;
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    e->prevRotationYaw = e->rotationYaw; e->prevRotationPitch = e->rotationPitch;
    e->ticksExisted++;
    e->in_tick = 1;
    if (e->riding) {
        /* Entity.updateRidden */
        Entity *v = e->riding;
        if (v->isDead) { entity_dismount(e); }
        else {
            e->motionX = e->motionY = e->motionZ = 0.0;
            entity_vt(e)->tick(e);
            if (e->riding) update_passenger(e->riding, e);
            if (e->lv) {
                /* EntityLivingBase.updateRidden's tail: no limb swing and no fall distance while riding */
                e->lv->prev_on_ground_speed_factor = e->lv->on_ground_speed_factor;
                e->lv->on_ground_speed_factor = 0.0f;
                e->fallDistance = 0.0f;
                /* EntityLiving.updateRidden: riding an EntityCreature, the body turns with it */
                if (e->lv->is_mob && e->riding && ridden_by_creature_class(e->riding)) e->renderYawOffset = e->riding->renderYawOffset;
            }
        }
    } else {
        entity_vt(e)->tick(e);
    }
    if (e->type && (e->type->flags & ETF_SCRIPTED) && g_mods_entity_tick_hook && !e->isDead) g_mods_entity_tick_hook(e);
    e->in_tick = 0;
    /* a NaN or infinite position or rotation goes back to where the entity was at the start of the tick */
    if (isnan(e->posX) || isinf(e->posX)) e->posX = e->lastTickPosX;
    if (isnan(e->posY) || isinf(e->posY)) e->posY = e->lastTickPosY;
    if (isnan(e->posZ) || isinf(e->posZ)) e->posZ = e->lastTickPosZ;
    if (isnan(e->rotationPitch) || isinf(e->rotationPitch)) e->rotationPitch = e->prevRotationPitch;
    if (isnan(e->rotationYaw) || isinf(e->rotationYaw)) e->rotationYaw = e->prevRotationYaw;
    for (int i = 0; i < e->passenger_count; i++) {
        Entity *p = e->passengers[i];
        if (p->kind == ENT_PLAYER) continue;
        if (p->riding != e) {
            memmove(&e->passengers[i], &e->passengers[i + 1], sizeof(Entity *) * (size_t)(e->passenger_count - i - 1));
            e->passenger_count--; i--;
            entity_riding_changed();
            continue;
        }
        if (p->isDead) { entity_dismount(p); i--; continue; }
        tick_one(w, p);
    }
    {
        /* World.updateEntityWithOptionalForce: move to the chunk list of the new position when that chunk is loaded */
        entity_refile_in_chunk(w, e);
    }
    if (!e->isDead && e->type && !(e->type->flags & (ETF_NO_SAVE | ETF_UNKNOWN))) {
        Chunk *c = world_get_chunk_if_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4);
        if (c && e->lv) c->is_modified = 1;
    }
}

/* ------------------------------------------------------------------ EntityTracker (integrated server -> local client)
 * The single-player client only sees what the in-process server's EntityTracker sends it. EntityTracker.track gives each
 * class a range (the first matching instanceof), capped by PlayerList.getEntityViewDistance() = view distance * 16 - 16,
 * and EntityTrackerEntry.updatePlayerEntity starts tracking an entity once it is inside that range on both horizontal
 * axes (a square, EntityTrackerEntry.isVisibleTo) and its chunk is watched by the player (or it forces its spawn: leash
 * knots), and stops as soon as it leaves the range. The test runs when the entity was just added, when it moved more
 * than 4 blocks since its last test, or when the player did (EntityTracker.tick). Lightning is not tracked: it is sent
 * once to players within 512 blocks (WorldServer.addWeatherEffect). Entities the tracker does not know are never sent.
 * Only drawing depends on it here (entity_client_tracked); the single entity copy is the server's. */
static int tracking_range(const Entity *e) {
    if (e->kind == ENT_PLAYER) return 512;
    if (!e->type || (e->type->flags & ETF_UNKNOWN)) return 0;
    static const struct { const char *n; int r; } T[] = {
        {"fishing_bobber", 64}, {"arrow", 64}, {"spectral_arrow", 64}, {"small_fireball", 64}, {"fireball", 64},
        {"wither_skull", 64}, {"dragon_fireball", 64}, {"snowball", 64}, {"llama_spit", 64}, {"ender_pearl", 64},
        {"eye_of_ender_signal", 64}, {"egg", 64}, {"potion", 64}, {"xp_bottle", 64}, {"fireworks_rocket", 64}, {"item", 64},
        {"minecart", 80}, {"chest_minecart", 80}, {"furnace_minecart", 80}, {"tnt_minecart", 80}, {"hopper_minecart", 80},
        {"spawner_minecart", 80}, {"commandblock_minecart", 80}, {"boat", 80}, {"squid", 64}, {"wither", 80},
        {"shulker_bullet", 80}, {"bat", 80}, {"ender_dragon", 160}, {"tnt", 160}, {"falling_block", 160},
        {"painting", 160}, {"item_frame", 160}, {"leash_knot", 160}, {"armor_stand", 160}, {"xp_orb", 160},
        {"area_effect_cloud", 160}, {"ender_crystal", 256}, {"evocation_fangs", 160},
    };
    if (e->type->flags & ETF_JAVA) {
        int r = 0, f = 0, v = 0;
        return g_mods_entity_tracking_hook && g_mods_entity_tracking_hook(e->type, &r, &f, &v) ? r : 64;
    }
    if (e->type->legacy_id >= 300 && g_mods_entity_tracking_hook) {   /* [luaevents] a Lua type's tracking = {...} */
        int r = 0, f = 0, v = 0;
        if (g_mods_entity_tracking_hook(e->type, &r, &f, &v)) return r;
    }
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (entity_is_type(e, T[i].n) || (entity_type_base_name(e->type) && !strcmp(entity_type_base_name(e->type), T[i].n))) return T[i].r;
    return (e->type->flags & ETF_LIVING) ? 80 : 0;   /* IAnimals: every other mob */
}

static void tracker_update(Entity *e, Entity *pl, int view) {
    int range = tracking_range(e), max = view * 16 - 16;
    if (range > max) range = max;
    double dx = pl->posX - e->posX, dz = pl->posZ - e->posZ;
    int visible = range > 0 && dx >= -range && dx <= range && dz >= -range && dz <= range;
    if (visible && e->tracked == 0) {
        int pcx = floor_i(pl->posX) >> 4, pcz = floor_i(pl->posZ) >> 4;
        int watched = abs(e->chunk_x - pcx) <= view && abs(e->chunk_z - pcz) <= view && world_is_chunk_loaded(e->world, e->chunk_x, e->chunk_z);
        if (watched || entity_is_type(e, "leash_knot")) e->tracked = 1;
    } else if (!visible && e->tracked) {
        e->tracked = 0;
    }
}

/* EntityTracker.tick for the local player (after the entity updates, like MinecraftServer.updateTimeLightAndEntities) */
static void tracker_tick(World *w) {
    Entity *pl = NULL;
    for (int i = 0; i < world_entity_count(w) && !pl; i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER && e->player) pl = e;
    }
    if (!pl) return;
    int view = g_options.render_distance;   /* IntegratedServer: PlayerList.setViewDistance(renderDistanceChunks) */
    if (view < 2) view = 2;
    int player_moved = !pl->track_init || (pl->posX - pl->track_x) * (pl->posX - pl->track_x) + (pl->posY - pl->track_y) *
                       (pl->posY - pl->track_y) + (pl->posZ - pl->track_z) * (pl->posZ - pl->track_z) > 16.0;
    if (player_moved) { pl->track_init = 1; pl->track_x = pl->posX; pl->track_y = pl->posY; pl->track_z = pl->posZ; }
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e == pl || e->isDead) continue;
        if (entity_is_type(e, "lightning_bolt")) {       /* sendToAllNearExcept(512) at spawn */
            if (!e->track_init) {
                double dx = pl->posX - e->posX, dy = pl->posY - e->posY, dz = pl->posZ - e->posZ;
                e->tracked = dx * dx + dy * dy + dz * dz < 512.0 * 512.0;
                e->track_init = 1;
            }
            continue;
        }
        double mx = e->posX - e->track_x, my = e->posY - e->track_y, mz = e->posZ - e->track_z;
        int moved = !e->track_init || mx * mx + my * my + mz * mz > 16.0;
        if (moved) { e->track_init = 1; e->track_x = e->posX; e->track_y = e->posY; e->track_z = e->posZ; }
        if (moved || player_moved) tracker_update(e, pl, view);
    }
}

int entity_client_tracked(const Entity *e) {
    if (!e || !e->world || e->world->is_remote || e->kind == ENT_PLAYER) return 1;
    return e->tracked == 1;
}

/* EntityLivingBase.onItemPickup: SPacketCollectItem to the players tracking the collected entity. The client
 * (NetHandlerPlayClient.handleCollectItem) plays the pickup sound at the entity with its own Random (orbs: 0.1,
 * (a - b) * 0.35 + 0.9; items and arrows: 0.2, (a - b) * 1.4 + 2.0), flies the ParticleItemPickup to the collector and
 * removes the entity from its world, so an item the server keeps (a villager's partial pickup) stays invisible until
 * the tracker sends it again. audit: the sound was played at the collector from World.rand, and mobs made none */
void entity_on_item_pickup(Entity *collector, Entity *item, int amount) {
    static JRandom av;
    static int init;
    if (!init) { jr_seed(&av, 0x5DEECE66DLL ^ 424242LL); init = 1; }
    if (!collector || !item || item->isDead || !item->world || item->world->is_remote) return;
    /* a world the server owns: SPacketCollectItem to the players tracking the item is all vanilla does - each
     * client, single player's own included, plays the sound and flies the ParticleItemPickup itself (net_client.c,
     * handleCollectItem). Only a world nobody serves makes the effects in place, for its single-player tracker. */
    if (sv_entity_collect(collector, item, amount)) { item->tracked = 2; return; }
    if (!entity_client_tracked(item)) return;
    World *w = item->world;
    if (item->kind == ENT_XP_ORB)
        world_play_sound(w, NULL, item->posX, item->posY, item->posZ, "entity.experience_orb.pickup", SC_PLAYERS, 0.1f,
                         jr_float_diff(&av) * 0.35f + 0.9f);
    else
        world_play_sound(w, NULL, item->posX, item->posY, item->posZ, "entity.item.pickup", SC_PLAYERS, 0.2f,
                         jr_float_diff(&av) * 1.4f + 2.0f);
    /* ParticleItemPickup (particles.c): vx = collector id, param = the packet's amount */
    world_spawn_particle(w, PT_ITEM_TAKE, item->posX, item->posY, item->posZ, (double)collector->id, 0, 0, amount);
    item->tracked = 2;
}

/* a world nobody serves (tests, tools): natural spawning and the villages at the start of the entity pass. The
 * server's worlds run them at WorldServer.tick's own places (sv_tick_world) and call world_update_entities. */
void world_tick_entities(World *w) {
    if (w->is_remote) { entity_net_tick_remote(w); return; }   /* client world: server-driven entities (entity_net.c) */
    world_spawn_tick(w);
    village_tick(w);
    world_update_entities(w);
}

/* WorldServer.updateEntities */
void world_update_entities(World *w) {
    if (w->is_remote) { entity_net_tick_remote(w); return; }
    /* the spatial index follows every bb write through entity_grid_update; this pass only guards against a write
     * that bypassed it (it costs one cell compare per entity) */
    for (int i = 0; i < world_entity_count(w); i++) entity_grid_update(world_entity_at(w, i));
    /* World.updateEntities: the weather effects (lightning bolts) tick before every other entity (audit: they ticked in
     * entity-list order) */
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER || !e->type || !entity_is_type(e, "lightning_bolt")) continue;
        if (!e->isDead) tick_one(w, e);
        if (e->isDead && remove_dead_now(w, e, i) <= i) i--;   /* [player agent] weatherEffects.remove(i--) */
    }
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER || !e->type || entity_is_type(e, "lightning_bolt")) continue;
        if (e->riding) {
            if (!e->riding->isDead && entity_is_passenger_of(e, e->riding)) continue;
            entity_dismount(e);
        }
        if (!e->isDead) tick_one(w, e);
        if (e->posY < -64.0 && !e->lv) e->isDead = 1;
        /* [player agent] World.updateEntities removes a dead entity right after its own turn: one killed by an
         * entity later in the list stays (dead) in the lists until the next tick reaches it - it still counts for
         * the spawn caps that run first */
        if (e->isDead && remove_dead_now(w, e, i) <= i) i--;
    }
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_PLAYER || !e->player || e->isDead) continue;
        entity_player_tick_extras(e->player);
        entity_refile_in_chunk(w, e);   /* [player agent] the player's own updateEntityWithOptionalForce */
    }
    tracker_tick(w);
}

/* ------------------------------------------------------------------ ray tracing (EntityRenderer.getMouseOver) */
static int ray_filter(Entity *e, void *ctx) {
    (void)ctx;
    if (e->kind == ENT_PLAYER && e->player && e->player->game_type == 3) return 0;
    return entity_can_be_collided_with(e);
}

Entity *world_ray_trace_entities(World *w, Entity *viewer, Vec3d from, Vec3d to, double reach, Vec3d *hit, double *dist) {
    Vec3d dir = v3d_sub(to, from);
    double len = v3d_len(dir);
    if (len <= 0.0) return NULL;
    AABB area = aabb_grow(aabb_expand(viewer->bb, dir.x, dir.y, dir.z), 1.0, 1.0, 1.0);
    Entity *cand[512];
    int n = world_entities_in_aabb_parts(w, viewer, area, ray_filter, NULL, cand, 512);   /* the dragon's parts too */
    Entity *pointed = NULL;
    Vec3d pv = from;
    double d3 = reach;
    for (int i = 0; i < n; i++) {
        Entity *o = cand[i];
        AABB box = o->bb;   /* getCollisionBorderSize() == 0 in 1.12 */
        Vec3d hv; Facing f;
        int hitb = aabb_intercept(box, from, to, &hv, &f);
        int contains = from.x > box.minX && from.x < box.maxX && from.y > box.minY && from.y < box.maxY && from.z > box.minZ && from.z < box.maxZ;
        if (contains) {
            if (!(d3 >= 0.0)) continue;
            pointed = o;
            pv = hitb ? hv : from;
            d3 = 0.0;
            continue;
        }
        if (!hitb) continue;
        double d4 = sqrt(v3d_dist2(from, hv));
        if (!(d4 < d3) && d3 != 0.0) continue;
        if (entity_lowest_riding(o) == entity_lowest_riding(viewer)) {
            if (d3 != 0.0) continue;
            pointed = o;
            pv = hv;
            continue;
        }
        pointed = o;
        pv = hv;
        d3 = d4;
    }
    if (!pointed) return NULL;
    if (hit) *hit = pv;
    if (dist) *dist = d3;
    return pointed;
}

/* ------------------------------------------------------------------ item entities (EntityItem) */
/* java.lang.Math.random(): one shared Random that is NOT the world's, so drawing from it never shifts the world RNG
 * stream (EntityItem's constructor, WorldEntitySpawner and BlockLiquid all use it). Vanilla's is a new Random(),
 * seeded from the clock (seedUniquifier ^ System.nanoTime): the client's and the dedicated server's main() seed this
 * one the same way (java_math_random_seed), so the stream differs from one start to the next; a test binary, which
 * has no main() of theirs, keeps the fixed seed below and with it a repeatable stream. */
static volatile int64_t g_math_seed = 8682522807148012LL & ((1LL << 48) - 1);   /* setSeed's scramble undone */
void java_math_random_seed(int64_t seed) { g_math_seed = (seed ^ 0x5DEECE66DLL) & ((1LL << 48) - 1); }
static int32_t math_random_next(int bits) {
    /* Random.next: compareAndSet on the seed, so the integrated server's thread and the client's both draw from it
     * without a lock and without tearing it */
    int64_t old, nx;
    do {
        old = g_math_seed;
        nx = (int64_t)(((uint64_t)old * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1));
#if defined(__GNUC__) || defined(__clang__)
    } while (!sc_sync_bool_compare_and_swap(&g_math_seed, old, nx));
#else
    } while ((g_math_seed = nx, 0));
#endif
    return (int32_t)((uint64_t)nx >> (48 - bits));
}
double java_math_random(void) {
    int64_t hi = (int64_t)math_random_next(26) << 27;   /* nextDouble, the 26 bits first */
    return (double)(hi + math_random_next(27)) * (1.0 / (double)(1LL << 53));
}

Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack) {
    Entity *e = entity_create(w, entity_type_by_name("minecraft:item"));
    entity_set_position(e, x, y, z);
    e->item = stack;
    e->health = 5.0f;
    /* [fgmisc] Forge's EntityItem(World, x, y, z, ItemStack): lifespan = getEntityLifespan(stack, world), which the
     * age is held against (6000 for every vanilla item, so item_extra_life stays 0) */
    if (w && !w->is_remote) e->item_extra_life = item_entity_lifespan(&stack, w) - 6000;
    /* EntityItem(World, x, y, z) uses Math.random(), not world.rand */
    e->hoverStart = (float)(java_math_random() * M_PI * 2.0);
    e->rotationYaw = (float)(java_math_random() * 360.0);
    e->motionX = (double)((float)(java_math_random() * (double)0.2f - (double)0.1f));
    e->motionY = 0.2;
    e->motionZ = (double)((float)(java_math_random() * (double)0.2f - (double)0.1f));
    e->pickupDelay = 10;
    e->prevPosX = e->lastTickPosX = x;
    e->prevPosY = e->lastTickPosY = y;
    e->prevPosZ = e->lastTickPosZ = z;
    return world_add_entity(w, e);
}

void entity_item_set_owner(Entity *e, const char *name) {
    if (!e) return;
    free(e->item_owner);
    e->item_owner = name ? xstrdup(name) : NULL;
}

void entity_item_set_thrower(Entity *e, const char *name) {
    if (!e) return;
    free(e->item_thrower);
    e->item_thrower = name ? xstrdup(name) : NULL;
}

void world_spawn_item(World *w, double x, double y, double z, ItemStack stack) {
    if (stack_empty(&stack)) return;
    Entity *e = entity_spawn_item(w, x, y, z, stack);
    e->pickupDelay = 10;
}

/* Forge's EntityLivingBase.captureDrops: while an entity's death drops are collected for LivingDropsEvent /
 * PlayerDropsEvent, what it drops is kept - with where and how it would have flown - and spawned once the
 * event's listeners have had them. Per thread: the client's and the server's worlds die apart. */
static SC_THREAD_LOCAL Entity *t_cap_owner;   /* t_cap and its counts are above, beside the other thread scratch */

void entity_drops_capture_begin(Entity *e) {
    t_cap_owner = e;
    t_cap_n = 0;
}

int entity_drops_capturing(const Entity *e) { return e && t_cap_owner == e; }

void entity_drops_capture_add(Entity *e, ItemStack st, double x, double y, double z, int has_motion, double mx,
                              double my, double mz, int delay) {
    (void)e;
    if (t_cap_n == t_cap_cap) {
        t_cap_cap = t_cap_cap ? t_cap_cap * 2 : 16;
        t_cap = xrealloc(t_cap, sizeof *t_cap * (size_t)t_cap_cap);
    }
    DropCapture *c = &t_cap[t_cap_n++];
    c->st = st;
    c->x = x; c->y = y; c->z = z;
    c->mx = mx; c->my = my; c->mz = mz;
    c->has_motion = has_motion;
    c->delay = delay;
}

void entity_drops_capture_end(Entity *e, const char *damage_type, Entity *source, int looting, int recently_hit) {
    int ncap = t_cap_n, n = ncap;
    t_cap_owner = NULL;
    t_cap_n = 0;
    if (!e || !e->world) { for (int i = 0; i < ncap; i++) stack_free(&t_cap[i].st); return; }
    DropCapture *cap = ncap ? xmalloc(sizeof *cap * (size_t)ncap) : NULL;
    if (ncap) memcpy(cap, t_cap, sizeof *cap * (size_t)ncap);
    ItemStack *drops = ncap ? xmalloc(sizeof *drops * (size_t)ncap) : NULL;
    for (int i = 0; i < ncap; i++) drops[i] = cap[i].st;          /* the list takes the stacks over */
    if (mods_event_living_drops(e, damage_type, source, looting, recently_hit, &drops, &n)) {
        /* each one left goes into the world where the one in its place would have, a new one at the entity */
        for (int i = 0; i < n; i++) {
            if (stack_empty(&drops[i])) { stack_free(&drops[i]); continue; }
            const DropCapture *c = i < ncap ? &cap[i] : NULL;
            Entity *it = entity_spawn_item(e->world, c ? c->x : e->posX, c ? c->y : e->posY, c ? c->z : e->posZ, drops[i]);
            if (!it) continue;
            it->pickupDelay = c ? c->delay : 10;
            if (c && c->has_motion) { it->motionX = c->mx; it->motionY = c->my; it->motionZ = c->mz; }
        }
    } else {
        for (int i = 0; i < n; i++) stack_free(&drops[i]);
    }
    free(drops);
    free(cap);
}

void entity_drop_item(Entity *e, ItemStack stack, float y_offset) {
    if (stack_empty(&stack)) { stack_free(&stack); return; }
    if (entity_drops_capturing(e)) {
        entity_drops_capture_add(e, stack, e->posX, e->posY + (double)y_offset, e->posZ, 0, 0.0, 0.0, 0.0, 10);
        return;
    }
    Entity *it = entity_spawn_item(e->world, e->posX, e->posY + (double)y_offset, e->posZ, stack);
    it->pickupDelay = 10;
}

/* EntityItem.combineItems(other): this stack joins the other one; when the other is smaller it tries the reverse
 * (audit: the reverse direction was missing, so a larger stack never absorbed a smaller neighbour) */
static int item_combine(Entity *e, Entity *o) {
    if (o == e || !entity_is_alive(o) || !entity_is_alive(e)) return 0;
    if (e->pickupDelay == 32767 || o->pickupDelay == 32767 || e->age == -32768 || o->age == -32768) return 0;
    if (!stack_can_merge(&o->item, &e->item)) return 0;
    if (o->item.count < e->item.count) return item_combine(o, e);
    if (o->item.count + e->item.count > stack_max_size(&o->item)) return 0;
    o->item.count += e->item.count;
    o->pickupDelay = e->pickupDelay > o->pickupDelay ? e->pickupDelay : o->pickupDelay;
    o->age = e->age < o->age ? e->age : o->age;
    entity_set_dead(e);
    return 1;
}

static int item_filter_any(Entity *o, void *ctx) { (void)ctx; return o->kind == ENT_ITEM; }

/* EntityItem.searchForOtherItemsNearby: every EntityItem in the box grown by 0.5 horizontally (itself included) */
static void item_merge_nearby(Entity *e) {
    Entity *local[256], **list;
    int n;
    list = world_entities_in_aabb_alloc(e->world, NULL, aabb_grow(e->bb, 0.5, 0.0, 0.5), item_filter_any, NULL, local, 256, &n);
    for (int i = 0; i < n; i++) item_combine(e, list[i]);
    if (list != local) free(list);
}

/* EntityItem.onUpdate (audit: Entity.onUpdate ran after the movement instead of first, the lava bounce drew from
 * World.rand, the merge was one-sided and the generic water handler was used) */
static void tick_item(Entity *e) {
    World *w = e->world;
    if (stack_empty(&e->item)) { entity_set_dead(e); return; }
    entity_base_update(e);   /* super.onUpdate(): Entity.onEntityUpdate (water, fire, lava, void) */
    if (e->pickupDelay > 0 && e->pickupDelay != 32767) e->pickupDelay--;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    double mx0 = e->motionX, my0 = e->motionY, mz0 = e->motionZ;
    if (!e->no_gravity) e->motionY -= g_portal_gravity_hook ? (double)0.04f * g_portal_gravity_hook(e) : (double)0.04f;
    e->noClip = w->is_remote ? 0 : entity_push_out_of_blocks(e, e->posX, (e->bb.minY + e->bb.maxY) / 2.0, e->posZ);
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    int moved = (int)e->prevPosX != (int)e->posX || (int)e->prevPosY != (int)e->posY || (int)e->prevPosZ != (int)e->posZ;
    if (moved || e->ticksExisted % 25 == 0) {
        if (blk_material(world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ))) == &MAT_LAVA) {
            e->motionY = (double)0.2f;
            e->motionX = (double)(jr_float_diff(&e->rand) * 0.2f);
            e->motionZ = (double)(jr_float_diff(&e->rand) * 0.2f);
            entity_play_sound(e, "entity.generic.burn", 0.4f, 2.0f + jr_next_float(&e->rand) * 0.4f);
        }
        if (!w->is_remote) item_merge_nearby(e);
    }
    float slip = 0.98f;
    if (e->onGround) slip = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY) - 1, floor_i(e->posZ)))->slipperiness * 0.98f;
    e->motionX *= (double)slip;
    e->motionY *= (double)0.98f;
    e->motionZ *= (double)slip;
    if (e->onGround) e->motionY *= -0.5;
    if (e->age != -32768) e->age++;
    entity_handle_water_movement(e);
    double dx = e->motionX - mx0, dy = e->motionY - my0, dz = e->motionZ - mz0;
    if (!w->is_remote && dx * dx + dy * dy + dz * dz > 0.01) e->isAirBorne = 1;
    if (!w->is_remote && e->age >= 6000 + e->item_extra_life) {
        /* ForgeEventFactory.onItemExpire: an ItemExpireEvent a listener cancels gives the item its extraLife more */
        int extra = 6000;
        if (!stack_empty(&e->item) && !mods_event_item_expire(e, &extra)) e->item_extra_life += extra;
        else entity_set_dead(e);
    }
}

/* EntityItem.attackEntityFrom (health is an int: (int)((float)health - f)) */
static int item_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (e->world && e->world->is_remote) return 0;   /* EntityItem.attackEntityFrom: server only */
    if (entity_invulnerable_to(e, s)) return 0;
    if (!stack_empty(&e->item) && e->item.id == 399 && (s->flags & DS_EXPLOSION)) return 0;   /* nether star */
    e->velocity_changed = 1;
    e->health = (float)(int)(e->health - amount);
    if (e->health <= 0.0f) entity_set_dead(e);
    return 0;
}

static void item_collide_with_player(Entity *e, Entity *player) {
    if (player->player) player_try_pickup(player->player, e);
}

static void item_read(Entity *e, const Nbt *t) {
    e->health = (float)(int16_t)nbt_int(t, "Health", 0);
    e->age = (int16_t)nbt_int(t, "Age", 0);
    if (nbt_has(t, "PickupDelay")) e->pickupDelay = (int16_t)nbt_int(t, "PickupDelay", 0);
    if (nbt_has(t, "Owner")) entity_item_set_owner(e, nbt_string(t, "Owner", ""));
    if (nbt_has(t, "Thrower")) entity_item_set_thrower(e, nbt_string(t, "Thrower", ""));
    /* Forge's EntityItem.lifespan, saved when an ItemExpireEvent (or a Forge save) made it other than 6000 */
    if (nbt_has(t, "Lifespan")) e->item_extra_life = (int)nbt_int(t, "Lifespan", 6000) - 6000;
    Nbt *it = nbt_get(t, "Item");
    stack_free(&e->item);
    e->item = it ? stack_from_nbt(it) : (ItemStack){0};
    if (stack_empty(&e->item)) entity_set_dead(e);
}

/* EntityItem.writeEntityToNBT (audit: Owner / Thrower were not written and so were dropped on save) */
static void item_write(Entity *e, Nbt *t) {
    nbt_set_int(t, TAG_SHORT, "Health", (int16_t)(int)e->health);
    nbt_set_int(t, TAG_SHORT, "Age", (int16_t)e->age);
    nbt_set_int(t, TAG_SHORT, "PickupDelay", (int16_t)e->pickupDelay);
    if (e->item_thrower) nbt_set_string(t, "Thrower", e->item_thrower);
    if (e->item_owner) nbt_set_string(t, "Owner", e->item_owner);
    /* Forge writes "Lifespan" always; vanilla never does, so only a lifespan a mod changed is written */
    if (e->item_extra_life) nbt_set_int(t, TAG_INT, "Lifespan", 6000 + e->item_extra_life);
    if (!stack_empty(&e->item)) nbt_add(t, stack_to_nbt(&e->item, "Item"));
}

static int item_get_int(const Entity *e, const char *key, int *out) {
    if (!strcmp(key, "item.age")) { *out = e->age; return 1; }
    return 0;
}
static int item_get_float(const Entity *e, const char *key, float *out) {
    if (!strcmp(key, "item.hover_start")) { *out = e->hoverStart; return 1; }
    return 0;
}
static const ItemStack *item_display(const Entity *e) { return &e->item; }
static int never(const Entity *e) { (void)e; return 0; }

const EntityVT ITEM_VT = {
    .tick = tick_item, .read_nbt = item_read, .write_nbt = item_write, .attack_from = item_attack_from,
    .collide_with_player = item_collide_with_player, .can_be_collided_with = never, .can_be_pushed = never,
    .get_int = item_get_int, .get_float = item_get_float, .display_item = item_display,
};

/* ------------------------------------------------------------------ falling blocks (EntityFallingBlock) */
typedef struct { int drop_item, hurt_entities, fall_hurt_max, dont_set_block; float fall_hurt_amount; Nbt *tile_data; } FallingData;

void entity_spawn_falling_block(World *w, double x, double y, double z, BState s) {
    Entity *e = entity_create(w, entity_type_by_name("minecraft:falling_block"));
    entity_set_position(e, x, y + (double)((1.0f - e->height) / 2.0f), z);
    e->fallTile = s;
    e->prevPosX = x; e->prevPosY = y; e->prevPosZ = z;
    if (BS_ID(s) == ID_ANVIL) DATA(e, FallingData)->hurt_entities = 1;
    world_add_entity(w, e);
}

static void falling_construct(Entity *e) {
    FallingData *d = DATA(e, FallingData);
    d->drop_item = 1;
    d->fall_hurt_max = 40;
    d->fall_hurt_amount = 2.0f;
}

/* BlockFalling.canFallThrough */
static int falling_can_fall_through(BState s) {
    const Material *m = blk_material(s);
    return BS_ID(s) == ID_FIRE || m == &MAT_AIR || m == &MAT_WATER || m == &MAT_LAVA;
}

/* EntityFallingBlock.onUpdate (audit: ported line by line - 0.04f gravity, 0.98f drag after the landing logic, the
 * canFallThrough re-check that keeps the block falling, concrete powder hardening in water incl. the fast-fall ray
 * trace, World.mayPlace(block, pos, true, UP) on the block material, TileEntityData merge, BlockFalling.onEndFalling /
 * onBroken, and the dropped item is the block itself via entityDropItem) */
static void tick_falling_block(Entity *e) {
    World *w = e->world;
    const Block *b = bs_block(e->fallTile);
    if (b->material == &MAT_AIR) { e->isDead = 1; return; }
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    if (e->fuse++ == 0) {
        int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
        if (BS_ID(world_get_state(w, x, y, z)) == b->id) world_set_air(w, x, y, z);
        else { e->isDead = 1; return; }
    }
    if (!e->no_gravity) e->motionY -= (double)0.04f;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    FallingData *d = DATA(e, FallingData);
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    int powder = b->id == ID_CONCRETE_POWDER;
    int in_water = powder && blk_material(world_get_state(w, x, y, z)) == &MAT_WATER;
    double v2 = e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ;
    if (powder && v2 > 1.0) {
        RayHit h = world_ray_trace(w, v3d(e->prevPosX, e->prevPosY, e->prevPosZ), v3d(e->posX, e->posY, e->posZ), 1, 0, 0);
        if (h.type != HIT_MISS && blk_material(world_get_state(w, h.x, h.y, h.z)) == &MAT_WATER) {
            x = h.x; y = h.y; z = h.z;
            in_water = 1;
        }
    }
    if (e->onGround || in_water) {
        BState here = world_get_state(w, x, y, z);
        if (!in_water && falling_can_fall_through(world_get_state(w, floor_i(e->posX), floor_i(e->posY - (double)0.01f), floor_i(e->posZ)))) {
            e->onGround = 0;
            return;
        }
        e->motionX *= (double)0.7f; e->motionZ *= (double)0.7f; e->motionY *= -0.5;
        if (BS_ID(here) != ID_PISTON_EXTENSION) {
            e->isDead = 1;
            if (!d->dont_set_block) {
                /* World.mayPlace(block, pos, skipCollisionCheck = true, UP, null) */
                const Material *hm = blk_material(here);
                int may = (hm == &MAT_CIRCUITS && b->id == ID_ANVIL) ||
                          (hm->replaceable && b->cls->can_place_on_side(b, w, x, y, z, FACE_UP));
                if (may && (in_water || !falling_can_fall_through(world_get_state(w, x, y - 1, z))) &&
                    world_set_state(w, x, y, z, e->fallTile, 3)) {
                    block_falling_on_end(w, x, y, z, e->fallTile, here);
                    if (d->tile_data) {
                        Nbt *te = tile_get(w, x, y, z);
                        if (te) {
                            for (int i = 0; i < d->tile_data->count; i++) {
                                const Nbt *c = d->tile_data->children[i];
                                if (!c->name || !strcmp(c->name, "x") || !strcmp(c->name, "y") || !strcmp(c->name, "z")) continue;
                                nbt_remove(te, c->name);
                                nbt_add(te, nbt_clone(c));
                            }
                        }
                    }
                } else if (d->drop_item && gamerule_bool(w, "doEntityDrops", 1)) {
                    entity_drop_item(e, stack_make(b->id, 1, b->cls->damage_dropped(b, e->fallTile)), 0.0f);
                }
            } else {
                block_falling_on_broken(w, x, y, z, e->fallTile);
            }
        }
    } else if ((e->fuse > 100 && (y < 1 || y > 256)) || e->fuse > 600) {
        if (d->drop_item && gamerule_bool(w, "doEntityDrops", 1))
            entity_drop_item(e, stack_make(b->id, 1, b->cls->damage_dropped(b, e->fallTile)), 0.0f);
        e->isDead = 1;
    }
    e->motionX *= (double)0.98f; e->motionY *= (double)0.98f; e->motionZ *= (double)0.98f;
}

static void falling_fall(Entity *e, float dist, float mult) {
    (void)mult;
    FallingData *d = DATA(e, FallingData);
    int n = (int)ceil(dist - 1.0f);
    if (!d->hurt_entities || n <= 0) return;
    int anvil = BS_ID(e->fallTile) == ID_ANVIL;
    Entity *local[64], **list;
    int c;
    list = world_entities_in_aabb_alloc(e->world, e, e->bb, NULL, NULL, local, 64, &c);
    int dmg = floor_i((float)n * d->fall_hurt_amount);
    if (dmg > d->fall_hurt_max) dmg = d->fall_hurt_max;
    for (int i = 0; i < c; i++) entity_attack(list[i], anvil ? DMG_ANVIL : DMG_FALLING_BLOCK, (float)dmg);
    if (list != local) free(list);
    if (anvil && (double)jr_next_float(&e->rand) < (double)0.05f + (double)n * 0.05) {
        int meta = block_state_to_legacy(e->fallTile, &(int){0});
        int dmgv = (meta >> 2) + 1;
        if (dmgv > 2) d->dont_set_block = 1;
        else e->fallTile = block_state_from_meta(ID_ANVIL, (meta & 3) | (dmgv << 2));
    }
}

static void falling_read(Entity *e, const Nbt *t) {
    FallingData *d = DATA(e, FallingData);
    int meta = (int)(nbt_int(t, "Data", 0) & 0xFF);
    const Block *b = NULL;
    Nbt *bn = nbt_get(t, "Block");
    if (bn && bn->type == TAG_STRING) b = block_by_name(bn->str);
    else if (nbt_has(t, "TileID")) b = block_by_id((int)nbt_int(t, "TileID", 0));
    else b = block_by_id((int)(nbt_int(t, "Tile", 0) & 0xFF));
    e->fuse = (int)nbt_int(t, "Time", 0);
    /* audit: Block.getStateFromMeta; an air / unknown block becomes Blocks.SAND.getDefaultState() (meta ignored) */
    if (!b || b->material == &MAT_AIR) { b = block_by_id(ID_SAND); meta = 0; }
    e->fallTile = block_state_from_meta(b->id, meta);
    if (nbt_has(t, "HurtEntities")) {
        d->hurt_entities = nbt_int(t, "HurtEntities", 0) != 0;
        d->fall_hurt_amount = nbt_float(t, "FallHurtAmount", 0.0f);
        d->fall_hurt_max = (int)nbt_int(t, "FallHurtMax", 0);
    } else if (b->id == ID_ANVIL) {
        d->hurt_entities = 1;
    }
    if (nbt_has(t, "DropItem")) d->drop_item = nbt_int(t, "DropItem", 0) != 0;
    const Nbt *ted = nbt_get(t, "TileEntityData");
    if (ted && ted->type == TAG_COMPOUND) {
        nbt_free(d->tile_data);
        d->tile_data = nbt_clone(ted);
    }
}

static void falling_write(Entity *e, Nbt *t) {
    FallingData *d = DATA(e, FallingData);
    const Block *b = bs_block(e->fallTile);
    char name[128];
    /* Block.REGISTRY.getNameForObject(block).toString(): a mod block carries its own namespace */
    snprintf(name, sizeof name, strchr(b->name, ':') ? "%s" : "minecraft:%s", b->name);
    nbt_set_string(t, "Block", name);
    nbt_set_int(t, TAG_BYTE, "Data", (int8_t)b->cls->meta_from_state(b, e->fallTile));
    nbt_set_int(t, TAG_INT, "Time", e->fuse);
    nbt_set_int(t, TAG_BYTE, "DropItem", d->drop_item);
    nbt_set_int(t, TAG_BYTE, "HurtEntities", d->hurt_entities);
    nbt_set_double(t, TAG_FLOAT, "FallHurtAmount", d->fall_hurt_amount);
    nbt_set_int(t, TAG_INT, "FallHurtMax", d->fall_hurt_max);
    if (d->tile_data) {
        Nbt *c = nbt_clone(d->tile_data);
        free(c->name); c->name = xstrdup("TileEntityData");
        nbt_add(t, c);
    }
}

static void falling_free(Entity *e) { nbt_free(DATA(e, FallingData)->tile_data); DATA(e, FallingData)->tile_data = NULL; }

static int falling_get_int(const Entity *e, const char *key, int *out) {
    if (!strcmp(key, "falling_block.state")) { int id; int meta = block_state_to_legacy(e->fallTile, &id); *out = id << 4 | meta; return 1; }
    return 0;
}
static int falling_collidable(const Entity *e) { return !e->isDead; }

const EntityVT FALLING_BLOCK_VT = {
    .construct = falling_construct, .tick = tick_falling_block, .read_nbt = falling_read, .write_nbt = falling_write,
    .fall = falling_fall, .get_int = falling_get_int, .can_be_collided_with = falling_collidable, .can_be_pushed = never,
    .free_data = falling_free,
};

/* ------------------------------------------------------------------ primed TNT */
/* EntityTNTPrimed(world, x, y, z, placer): the launch angle from Math.random (audit: World.rand), fuse 80, and the
 * placer (an EntityLivingBase) kept for Explosion.getExplosivePlacedBy: its kills are credited ("was blown up by") */
static Entity *tnt_create(World *w, double x, double y, double z, Entity *placer) {
    Entity *e = entity_create(w, entity_type_by_name("minecraft:tnt"));
    entity_set_position(e, x, y, z);
    float f = (float)(java_math_random() * 6.2831854820251465);
    e->motionX = (double)(-((float)sin(f)) * 0.02f);
    e->motionY = (double)0.2f;
    e->motionZ = (double)(-((float)cos(f)) * 0.02f);
    e->fuse = 80;
    e->prevPosX = x; e->prevPosY = y; e->prevPosZ = z;
    if (placer && entity_is_living(placer) && e->data) ((TntData *)e->data)->placer_id = placer->id;
    return e;
}

/* BlockTNT.explode / the dispenser: primed with the placer, plus the primed sound */
void entity_spawn_tnt(World *w, double x, double y, double z, Entity *igniter) {
    Entity *e = tnt_create(w, x, y, z, igniter);
    world_add_entity(w, e);
    world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.tnt.primed", SC_BLOCKS, 1.0f, 1.0f);
}

/* BlockTNT.onExplosionDestroy: the explosion's placer, fuse nextInt(80 / 4) + 80 / 8 from World.rand, no sound */
void entity_spawn_tnt_chain(World *w, double x, double y, double z, Entity *placer) {
    Entity *e = tnt_create(w, (double)(float)x, y, (double)(float)z, placer);
    e->fuse = (int16_t)(jr_next_int_n(&w->rand, e->fuse / 4) + e->fuse / 8);
    world_add_entity(w, e);
}

/* EntityTNTPrimed.getTntPlacedBy (NULL once the placer left the world) */
Entity *entity_tnt_placer(Entity *tnt) {
    if (!tnt || tnt->kind != ENT_TNT || !tnt->data || !tnt->world) return NULL;
    int id = ((TntData *)tnt->data)->placer_id;
    return id ? world_entity_by_id(tnt->world, id) : NULL;
}

static void tick_tnt(Entity *e) {
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    if (!e->no_gravity) e->motionY -= (double)0.04f;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    e->motionX *= (double)0.98f; e->motionY *= (double)0.98f; e->motionZ *= (double)0.98f;
    if (e->onGround) { e->motionX *= (double)0.7f; e->motionZ *= (double)0.7f; e->motionY *= -0.5; }
    if (--e->fuse <= 0) {
        e->isDead = 1;
        world_explode(e->world, e, e->posX, e->posY + (double)(e->height / 16.0f), e->posZ, 4.0f, 0, 1);
    } else {
        entity_handle_water_movement(e);
        world_spawn_particle(e->world, PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0.0, 0.0, 0.0, 0);
    }
}

static void tnt_read(Entity *e, const Nbt *t) { e->fuse = (int16_t)nbt_int(t, "Fuse", 0); }
static void tnt_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_SHORT, "Fuse", (int16_t)e->fuse); }
static int tnt_get_int(const Entity *e, const char *key, int *out) {
    if (!strcmp(key, "tnt.fuse")) { *out = e->fuse; return 1; }
    return 0;
}
static float tnt_eye(const Entity *e) { (void)e; return 0.0f; }

const EntityVT TNT_VT = {
    .tick = tick_tnt, .read_nbt = tnt_read, .write_nbt = tnt_write, .get_int = tnt_get_int,
    .can_be_collided_with = falling_collidable, .can_be_pushed = never, .eye_height = tnt_eye,
};

/* unknown entity ids: static, saved verbatim */
static void unknown_tick(Entity *e) { (void)e; }
const EntityVT UNKNOWN_VT = { .tick = unknown_tick, .can_be_collided_with = never, .can_be_pushed = never };

/* ------------------------------------------------------------------ accessors */
/* The keys are all different, so only the ones with the key's first letter are compared: the renderers ask several
 * of these per entity per frame, most of them keys this list does not have */
static int generic_get_int(const Entity *e, const char *key, int *out) {
    const Living *lv = e->lv;
    switch (key[0]) {
    case 'o': if (!strcmp(key, "on_fire")) { *out = entity_is_burning(e); return 1; } return 0;
    case 'r': if (!strcmp(key, "riding")) { *out = e->riding != NULL; return 1; } return 0;
    case 'i':
        if (!strcmp(key, "invisible")) { *out = e->invisible; return 1; }
        if (lv && !strcmp(key, "item_use_count")) { *out = lv->item_in_use_count; return 1; }
        return 0;
    case 'g':
        if (!strcmp(key, "glowing")) { *out = e->glowing || (lv && entity_potion_amplifier(e, EFF_GLOWING) >= 0); return 1; }
        return 0;
    case 'c':
        if (!strcmp(key, "custom_name_visible")) { *out = e->custom_name_visible; return 1; }
        if (!lv) return 0;
        if (!strcmp(key, "child")) { *out = entity_vt(e)->is_child ? entity_vt(e)->is_child(e) : lv->growing_age < 0; return 1; }
        if (!strcmp(key, "can_pick_up_loot")) { *out = lv->can_pick_up_loot; return 1; }   /* EntitySelectors.ArmoredMob */
        return 0;
    case 's':
        if (!strcmp(key, "sneaking")) { *out = entity_is_sneaking(e); return 1; }
        if (!lv) return 0;
        if (!strcmp(key, "swinging_arms")) { *out = lv->swinging_arms; return 1; }
        if (!strcmp(key, "sitting")) { *out = lv->sitting; return 1; }
        return 0;
    }
    if (!lv) return 0;
    switch (key[0]) {
    case 'a':
        if (!strcmp(key, "age")) { *out = lv->growing_age; return 1; }
        if (!strcmp(key, "arrows_in")) { *out = lv->arrow_count; return 1; }
        if (!strcmp(key, "active_hand")) { *out = lv->active_hand; return 1; }
        return 0;
    case 'l':
        if (!strcmp(key, "left_handed")) { *out = lv->left_handed; return 1; }
        /* RenderLiving.renderLeash */
        if (!strcmp(key, "leash.leashed")) { *out = lv->leashed && lv->leash_holder != NULL; return 1; }
        if (!strcmp(key, "leash.holder_id")) { *out = lv->leash_holder ? lv->leash_holder->id : 0; return 1; }
        if (!strcmp(key, "leash.knot")) { *out = lv->leash_holder && lv->leash_holder->kind == ENT_HANGING; return 1; }
        return 0;
    case 'h': if (!strcmp(key, "hand_active")) { *out = lv->active_hand >= 0; return 1; } return 0;
    case 'e': if (!strcmp(key, "elytra_flying")) { *out = lv->fall_flying; return 1; } return 0;
    case 't':
        if (!strcmp(key, "ticks_elytra_flying")) { *out = lv->ticks_elytra_flying; return 1; }
        if (!strcmp(key, "tamed")) { *out = lv->tamed; return 1; }
        return 0;
    }
    return 0;
}

/* Leash anchor for the renderer: the holder's position (a knot's is its block centre, a player's is offset by
 * vanilla's own hand offset in RenderLiving, which the renderer applies itself). */
static int generic_get_float(const Entity *e, const char *key, float *out) {
    const Living *lv = e->lv;
    if (!lv || !lv->leash_holder || strncmp(key, "leash.", 6)) return 0;
    const Entity *h = lv->leash_holder;
    if (!strcmp(key, "leash.x")) { *out = (float)h->posX; return 1; }
    if (!strcmp(key, "leash.y")) { *out = (float)h->posY; return 1; }
    if (!strcmp(key, "leash.z")) { *out = (float)h->posZ; return 1; }
    return 0;
}

int entity_get_int(const Entity *e, const char *key, int def) {
    if (!e || !key) return def;
    int v;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->get_int && vt->get_int(e, key, &v)) return v;
    }
    if (generic_get_int(e, key, &v)) return v;
    return def;
}

float entity_get_float(const Entity *e, const char *key, float def) {
    if (!e || !key) return def;
    float v;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->get_float && vt->get_float(e, key, &v)) return v;
    }
    if (!strcmp(key, "health")) return e->health;
    if (!strcmp(key, "max_health")) return entity_max_health(e);
    if (generic_get_float(e, key, &v)) return v;
    return def;
}

const char *entity_get_string(const Entity *e, const char *key, const char *def) {
    if (!e || !key) return def;
    if (!strcmp(key, "custom_name")) return e->custom_name ? e->custom_name : def;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->get_string) { const char *s = vt->get_string(e, key); if (s) return s; }
    }
    if (!strcmp(key, "owner_uuid") && e->lv && e->lv->has_owner) {
        static SC_THREAD_LOCAL char buf[40];
        uuid_format(e->lv->owner_most, e->lv->owner_least, buf);
        return buf;
    }
    return def;
}

const ItemStack *entity_equipment(const Entity *e, int slot) {
    if (!e || slot < 0 || slot > 5) return &g_entity_empty_stack;
    if (e->kind == ENT_PLAYER && e->player) {
        Player *p = e->player;
        switch (slot) {
        case EQ_MAINHAND: return &p->main[p->current_item];
        case EQ_OFFHAND: return &p->offhand;
        default: return &p->armor[slot - 2];
        }
    }
    if (!e->lv) return &g_entity_empty_stack;
    if (slot < 2) return &e->lv->hands[slot];
    return &e->lv->armor[slot - 2];
}

const ItemStack *entity_display_item(const Entity *e) {
    if (!e) return &g_entity_empty_stack;
    if (e->type) {
        const EntityVT *vt = entity_vt(e);
        if (vt->display_item) return vt->display_item(e);
    }
    return &g_entity_empty_stack;
}

/* ================================================================== shoulder entities (EntityPlayer)
 * A parrot that lands on a player is removed from the world and stored as an NBT compound in one of the player's two
 * shoulder slots ("ShoulderEntityLeft" / "ShoulderEntityRight" in the player compound). It is recreated on the next
 * fall, swim, ride, creative flight or hit. player.c only has to round-trip the two tags (see entity.h). */

int player_add_shoulder_entity(Entity *player, Nbt *tag) {
    Living *lv = entity_living(player);
    if (!lv || !tag) { nbt_free(tag); return 0; }
    /* EntityPlayer.addShoulderEntity */
    if (player->riding || !player->onGround || entity_is_in_water(player)) { nbt_free(tag); return 0; }
    for (int i = 0; i < 2; i++) {
        if (lv->shoulder[i]) continue;
        lv->shoulder[i] = tag;
        return 1;
    }
    nbt_free(tag);
    return 0;
}

static void spawn_one_shoulder(Entity *player, Nbt *tag) {
    if (!tag || player->world->is_remote) return;
    Entity *e = entity_create_from_nbt(player->world, tag, 0);
    if (!e) return;
    if (e->lv && (e->type->flags & ETF_TAMEABLE)) {
        e->lv->owner_most = player->uuid_most;
        e->lv->owner_least = player->uuid_least;
        e->lv->has_owner = 1;
        e->lv->tamed = 1;
    }
    entity_set_position(e, player->posX, player->posY + (double)0.7f, player->posZ);
    world_add_entity(player->world, e);
}

void player_spawn_shoulder_entities(Entity *player) {
    Living *lv = player->lv;
    if (!lv) return;
    for (int i = 0; i < 2; i++) {
        if (!lv->shoulder[i]) continue;
        spawn_one_shoulder(player, lv->shoulder[i]);
        nbt_free(lv->shoulder[i]);
        lv->shoulder[i] = NULL;
    }
}

void player_tick_shoulder_entities(Entity *player) {
    Living *lv = player->lv;
    if (!lv) return;
    /* playShoulderEntityAmbientSound for each shoulder */
    for (int i = 0; i < 2; i++) {
        Nbt *t = lv->shoulder[i];
        if (!t || nbt_int(t, "Silent", 0)) continue;
        const char *id = nbt_string(t, "id", "");
        if (strcmp(id, "minecraft:parrot")) continue;
        /* audit: EntityParrot.playAmbientSound(world, player) (mimic 1/50, else 1/200 ambient, world.rand, PLAYERS) */
        extern void parrot_play_ambient_sound(World *w, Entity *entity);   /* mobs_passive2.c */
        parrot_play_ambient_sound(player->world, player);
    }
    int creative_flying = player->player && player->player->is_flying;
    if ((!player->world->is_remote && (player->fallDistance > 0.5f || entity_is_in_water(player) || player->riding)) || creative_flying)
        player_spawn_shoulder_entities(player);
}

void entity_player_read_shoulders(Entity *player, const Nbt *tag) {
    Living *lv = entity_living(player);
    if (!lv || !tag) return;
    static const char *names[2] = {"ShoulderEntityLeft", "ShoulderEntityRight"};
    for (int i = 0; i < 2; i++) {
        nbt_free(lv->shoulder[i]);
        lv->shoulder[i] = NULL;
        const Nbt *c = nbt_get(tag, names[i]);
        if (c && c->type == TAG_COMPOUND && c->count) lv->shoulder[i] = nbt_clone(c);
    }
}

void entity_player_write_shoulders(const Entity *player, Nbt *tag) {
    const Living *lv = player->lv;
    if (!lv || !tag) return;
    static const char *names[2] = {"ShoulderEntityLeft", "ShoulderEntityRight"};
    for (int i = 0; i < 2; i++) {
        if (!lv->shoulder[i]) continue;
        Nbt *c = nbt_clone(lv->shoulder[i]);
        free(c->name);
        c->name = xstrdup(names[i]);
        nbt_add(tag, c);
    }
}

const Nbt *entity_player_shoulder(const Entity *player, int right) {
    return player->lv ? player->lv->shoulder[right ? 1 : 0] : NULL;
}
