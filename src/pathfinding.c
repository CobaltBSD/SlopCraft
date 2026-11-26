/* pathfinding.c - net.minecraft.pathfinding: PathFinder (A* over PathHeap), PathPoint, Path, WalkNodeProcessor,
 * SwimNodeProcessor, FlyingNodeProcessor and PathNavigate / PathNavigateGround / PathNavigateSwimmer /
 * PathNavigateClimber / PathNavigateFlying. */
#include "entity_internal.h"

const float PATH_NODE_PRIORITY[PNT_COUNT] = {
    -1.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, 8.0f, 0.0f, 8.0f, 16.0f, 8.0f, -1.0f, 8.0f, -1.0f, 0.0f, -1.0f, -1.0f,
};

float path_priority(const Entity *e, PathNodeType t) {
    if (!e->lv) return PATH_NODE_PRIORITY[t];
    return e->lv->path_priority[t];
}

void set_path_priority(Entity *e, PathNodeType t, float v) { entity_living(e)->path_priority[t] = v; }

/* ------------------------------------------------------------------ path */
Path *path_copy(const Path *p) {
    if (!p) return NULL;
    Path *c = xmalloc(sizeof *c);
    *c = *p;
    c->refs = 0;
    c->pts = xmalloc(sizeof(PathPt) * (size_t)(p->count > 0 ? p->count : 1));
    memcpy(c->pts, p->pts, sizeof(PathPt) * (size_t)p->count);
    return c;
}

Path *path_share(Path *p) {
    if (p) p->refs++;
    return p;
}

void path_free(Path *p) {
    if (!p) return;
    if (p->refs > 0) { p->refs--; return; }
    free(p->pts);
    free(p);
}

int path_is_finished(const Path *p) { return p->index >= p->length; }

Vec3d path_vector_at(const Path *p, const Entity *e, int i) {
    double w = (double)((int)(e->width + 1.0f)) * 0.5;
    return v3d((double)p->pts[i].x + w, (double)p->pts[i].y, (double)p->pts[i].z + w);
}

static int path_same(const Path *a, const Path *b) {
    if (!a || !b || a->count != b->count) return 0;
    for (int i = 0; i < a->count; i++)
        if (a->pts[i].x != b->pts[i].x || a->pts[i].y != b->pts[i].y || a->pts[i].z != b->pts[i].z) return 0;
    return 1;
}

/* ------------------------------------------------------------------ path points / heap */
typedef struct PPoint {
    int x, y, z;
    int32_t hash;
    int index;
    float total, to_next, to_target;
    struct PPoint *prev;
    int visited;
    float from_origin, cost, malus;
    PathNodeType type;
    struct PPoint *hnext;
} PPoint;

typedef struct {
    Entity *e;
    World *w;
    int kind;                         /* NAV_* */
    int sx, sy, sz;
    int can_enter_doors, can_open_doors, can_swim;
    PPoint **chunks; int chunk_count; int pool_count, pool_cap;
    PPoint **buckets; int nbuckets;
    PPoint **heap; int heap_count, heap_cap;
} Finder;

static int32_t make_hash(int x, int y, int z) {
    return (int32_t)(((uint32_t)y & 0xFF) | (((uint32_t)x & 0x7FFF) << 8) | (((uint32_t)z & 0x7FFF) << 24) |
                     (x < 0 ? 0x80000000u : 0u) | (z < 0 ? 0x8000u : 0u));
}

static PPoint *pool_alloc(Finder *f) {
    if (f->pool_count == f->pool_cap) {
        if (f->chunk_count >= 64) return NULL;
        f->chunks = xrealloc(f->chunks, sizeof(PPoint *) * (size_t)(f->chunk_count + 1));
        f->chunks[f->chunk_count++] = xmalloc(sizeof(PPoint) * 1024);
        f->pool_count = 0;
        f->pool_cap = 1024;
    }
    return &f->chunks[f->chunk_count - 1][f->pool_count++];
}

static PPoint *open_point(Finder *f, int x, int y, int z) {
    int32_t h = make_hash(x, y, z);
    uint32_t b = ((uint32_t)h * 2654435761u) & (uint32_t)(f->nbuckets - 1);
    /* NodeProcessor.openPoint: pointMap.lookup(PathPoint.makeHash(x, y, z)) - keyed by the hash alone, so a point
     * whose hash collides (same y & 255, x & 0x7FFF, z & 0x7F and signs: 128 blocks apart along z) answers with the
     * point already there, coordinates and all (audit: matched by exact coordinates) */
    for (PPoint *p = f->buckets[b]; p; p = p->hnext)
        if (p->hash == h) return p;
    PPoint *p = pool_alloc(f);
    if (!p) return NULL;
    memset(p, 0, sizeof *p);
    p->x = x; p->y = y; p->z = z; p->hash = h; p->index = -1; p->type = PNT_BLOCKED;
    p->hnext = f->buckets[b];
    f->buckets[b] = p;
    return p;
}

static float dist_manhattan(const PPoint *a, const PPoint *b) {
    return (float)abs(b->x - a->x) + (float)abs(b->y - a->y) + (float)abs(b->z - a->z);
}

static float dist_to(const PPoint *a, const PPoint *b) {
    float dx = (float)(b->x - a->x), dy = (float)(b->y - a->y), dz = (float)(b->z - a->z);
    return (float)sqrt(dx * dx + dy * dy + dz * dz);
}

static void heap_sort_back(Finder *f, int n) {
    PPoint *p = f->heap[n];
    float d = p->to_target;
    while (n > 0) {
        int parent = (n - 1) >> 1;
        PPoint *q = f->heap[parent];
        if (!(d < q->to_target)) break;
        f->heap[n] = q; q->index = n;
        n = parent;
    }
    f->heap[n] = p; p->index = n;
}

static void heap_sort_forward(Finder *f, int n) {
    PPoint *p = f->heap[n];
    float d = p->to_target;
    for (;;) {
        int l = 1 + (n << 1), r = l + 1;
        if (l >= f->heap_count) break;
        PPoint *lp = f->heap[l];
        float ld = lp->to_target;
        PPoint *rp; float rd;
        if (r >= f->heap_count) { rp = NULL; rd = (float)INFINITY; }
        else { rp = f->heap[r]; rd = rp->to_target; }
        if (ld < rd) {
            if (!(ld < d)) break;
            f->heap[n] = lp; lp->index = n; n = l;
            continue;
        }
        if (!(rd < d)) break;
        f->heap[n] = rp; rp->index = n; n = r;
    }
    f->heap[n] = p; p->index = n;
}

static void heap_add(Finder *f, PPoint *p) {
    if (f->heap_count == f->heap_cap) {
        f->heap_cap = f->heap_cap ? f->heap_cap * 2 : 128;
        f->heap = xrealloc(f->heap, sizeof(PPoint *) * (size_t)f->heap_cap);
    }
    f->heap[f->heap_count] = p;
    p->index = f->heap_count;
    heap_sort_back(f, f->heap_count++);
}

static PPoint *heap_dequeue(Finder *f) {
    PPoint *p = f->heap[0];
    f->heap[0] = f->heap[--f->heap_count];
    f->heap[f->heap_count] = NULL;
    if (f->heap_count > 0) heap_sort_forward(f, 0);
    p->index = -1;
    return p;
}

static void heap_change(Finder *f, PPoint *p, float d) {
    float old = p->to_target;
    p->to_target = d;
    if (d < old) heap_sort_back(f, p->index);
    else heap_sort_forward(f, p->index);
}

/* ------------------------------------------------------------------ block classification */
static int is_rail(const Block *b) { return (block_java_kind(b) & BJK_RAIL) != 0; }

static PathNodeType node_type_raw(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    const Material *m = b->material;
    if (m == &MAT_AIR) return PNT_OPEN;
    if (b->id == ID_TRAPDOOR || b->id == ID_IRON_TRAPDOOR || b->id == ID_WATERLILY) return PNT_TRAPDOOR;
    if (b->id == ID_FIRE) return PNT_DAMAGE_FIRE;
    if (b->id == ID_CACTUS) return PNT_DAMAGE_CACTUS;
    unsigned kind = block_java_kind(b);
    if (kind & BJK_DOOR) {
        /* audit: the raw (not actual) state is read. Only the lower half's OPEN changes after placement
         * (BlockDoor.onBlockActivated / neighborChanged) and Block.BLOCK_STATE_IDS loads upper-half metas 8..11 with
         * OPEN=false (block.c legacy table), so the upper half of an open door still reads DOOR_*_CLOSED here. */
        int open = bs_get(s, &PROP_OPEN) == 1;
        if (m == &MAT_WOOD && !open) return PNT_DOOR_WOOD_CLOSED;
        if (m == &MAT_IRON && !open) return PNT_DOOR_IRON_CLOSED;
        if (open) return PNT_DOOR_OPEN;
    }
    if (is_rail(b)) return PNT_RAIL;
    if ((kind & (BJK_FENCE | BJK_WALL)) || ((kind & BJK_FENCE_GATE) && bs_get(s, &PROP_OPEN) != 1)) return PNT_FENCE;
    if (m == &MAT_WATER) return PNT_WATER;
    if (m == &MAT_LAVA) return PNT_LAVA;
    if (b->cls->is_passable(b, w, x, y, z)) return PNT_OPEN;
    return PNT_BLOCKED;
}

static PathNodeType check_neighbors(World *w, int x, int y, int z, PathNodeType t) {
    if (t == PNT_WALKABLE) {
        for (int i = -1; i <= 1; i++)
            for (int j = -1; j <= 1; j++) {
                if (i == 0 && j == 0) continue;
                int id = BS_ID(world_get_state(w, x + i, y, z + j));
                if (id == ID_CACTUS) t = PNT_DANGER_CACTUS;
                else if (id == ID_FIRE) t = PNT_DANGER_FIRE;
            }
    }
    return t;
}

/* WalkNodeProcessor.getPathNodeType(world, x, y, z) */
static PathNodeType walk_node_type(World *w, int x, int y, int z) {
    PathNodeType t = node_type_raw(w, x, y, z);
    if (t == PNT_OPEN && y >= 1) {
        int below_id = BS_ID(world_get_state(w, x, y - 1, z));
        PathNodeType t2 = node_type_raw(w, x, y - 1, z);
        t = (t2 == PNT_WALKABLE || t2 == PNT_OPEN || t2 == PNT_WATER || t2 == PNT_LAVA) ? PNT_OPEN : PNT_WALKABLE;
        if (t2 == PNT_DAMAGE_FIRE || below_id == ID_MAGMA) t = PNT_DAMAGE_FIRE;
        if (t2 == PNT_DAMAGE_CACTUS) t = PNT_DAMAGE_CACTUS;
    }
    return check_neighbors(w, x, y, z, t);
}

static PathNodeType fly_node_type(World *w, int x, int y, int z) {
    PathNodeType t = node_type_raw(w, x, y, z);
    if (t == PNT_OPEN && y >= 1) {
        int below_id = BS_ID(world_get_state(w, x, y - 1, z));
        PathNodeType t2 = node_type_raw(w, x, y - 1, z);
        if (t2 == PNT_DAMAGE_FIRE || below_id == ID_MAGMA || t2 == PNT_LAVA) t = PNT_DAMAGE_FIRE;
        else if (t2 == PNT_DAMAGE_CACTUS) t = PNT_DAMAGE_CACTUS;
        else t = (t2 == PNT_WALKABLE || t2 == PNT_OPEN || t2 == PNT_WATER) ? PNT_OPEN : PNT_WALKABLE;
    }
    return check_neighbors(w, x, y, z, t);
}

/* getPathNodeType(access, x, y, z, entity, sx, sy, sz, canOpenDoors, canEnterDoors) */
static PathNodeType node_type_sized(World *w, Entity *e, int kind, int x, int y, int z, int sx, int sy, int sz, int open_doors, int enter_doors) {
    if (kind == NAV_SWIMMER) return PNT_WATER;
    uint32_t set = 0;
    PathNodeType first = PNT_BLOCKED;
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    for (int i = 0; i < sx; i++)
        for (int j = 0; j < sy; j++)
            for (int k = 0; k < sz; k++) {
                PathNodeType t = kind == NAV_FLYING ? fly_node_type(w, x + i, y + j, z + k) : walk_node_type(w, x + i, y + j, z + k);
                if (t == PNT_DOOR_WOOD_CLOSED && open_doors && enter_doors) t = PNT_WALKABLE;
                if (t == PNT_DOOR_OPEN && !enter_doors) t = PNT_BLOCKED;
                if (t == PNT_RAIL && !is_rail(bs_block(world_get_state(w, ex, ey, ez))) && !is_rail(bs_block(world_get_state(w, ex, ey - 1, ez))))
                    t = PNT_FENCE;
                if (i == 0 && j == 0 && k == 0) first = t;
                set |= 1u << t;
            }
    if (set & (1u << PNT_FENCE)) return PNT_FENCE;
    PathNodeType best = PNT_BLOCKED;
    for (int t = 0; t < PNT_COUNT; t++) {
        if (!(set & (1u << t))) continue;
        if (path_priority(e, (PathNodeType)t) < 0.0f) return (PathNodeType)t;
        if (path_priority(e, (PathNodeType)t) >= path_priority(e, best)) best = (PathNodeType)t;
    }
    if (first == PNT_OPEN && path_priority(e, best) == 0.0f) return PNT_OPEN;
    return best;
}

static PathNodeType f_node_type(Finder *f, int x, int y, int z) {
    return node_type_sized(f->w, f->e, f->kind, x, y, z, f->sx, f->sy, f->sz, f->can_open_doors, f->can_enter_doors);
}

PathNodeType nav_node_type_at(Entity *e, int x, int y, int z) {
    int kind = e->lv ? e->lv->nav.kind : NAV_GROUND;
    if (kind == NAV_SWIMMER) return PNT_WATER;
    if (kind == NAV_FLYING) return fly_node_type(e->world, x, y, z);
    return walk_node_type(e->world, x, y, z);
}

/* NodeProcessor.getPathNodeType(entity, x, y, z) as the path finder sees it: sampled over floor(width + 1) x
 * floor(height + 1) x floor(width + 1) blocks with the navigator's canOpenDoors / canEnterDoors (tests, debugging) */
PathNodeType nav_node_type_for_entity(Entity *e, int x, int y, int z) {
    Living *lv = entity_living(e);
    int kind = lv->nav.kind == NAV_CLIMBER ? NAV_GROUND : lv->nav.kind;
    int s = floor_i(e->width + 1.0f), h = floor_i(e->height + 1.0f);
    return node_type_sized(e->world, e, kind, x, y, z, s, h, s, lv->nav.can_open_doors, lv->nav.can_enter_doors);
}

static double block_max_y(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->bounding_box(b, s, w, x, y, z).maxY;
}

/* World.collidesWithAnyBlock(box) = getCollisionBoxes(null, box, true, list): block boxes only (audit: the old version
 * went through world_get_collision_boxes, which also adds solid entity boxes such as boats and shulkers). */
static int collides_with_any_block(World *w, AABB area) {
    int x0 = floor_i(area.minX) - 1, x1 = ceil_i(area.maxX) + 1;
    int y0 = floor_i(area.minY) - 1, y1 = ceil_i(area.maxY) + 1;
    int z0 = floor_i(area.minZ) - 1, z1 = ceil_i(area.maxZ) + 1;
    BoxList l = {0};
    Entity *saved = g_block_collision_entity;
    g_block_collision_entity = NULL;
    int hit = 0;
    for (int x = x0; x < x1 && !hit; x++)
        for (int z = z0; z < z1 && !hit; z++) {
            int edge_x = x == x0 || x == x1 - 1, edge_z = z == z0 || z == z1 - 1;
            if ((edge_x && edge_z) || !world_is_chunk_loaded(w, x >> 4, z >> 4)) continue;
            for (int y = y0; y < y1; y++) {
                if ((edge_x || edge_z) && y == y1 - 1) continue;
                BState s = world_get_state(w, x, y, z);
                const Block *b = bs_block(s);
                b->cls->add_collision_boxes(b, s, w, x, y, z, area, &l);
                if (l.count > 0) { hit = 1; break; }
            }
        }
    g_block_collision_entity = saved;
    free(l.boxes);
    return hit;
}

/* getStart fallback: the four bounding-box corner positions go into a java.util.HashSet<BlockPos> and are tried in its
 * iteration order: 16 buckets indexed by HashMap.hash(Vec3i.hashCode), insertion order inside a bucket. */
static int java_blockpos_bucket(int x, int y, int z) {
    uint32_t h = ((uint32_t)y + (uint32_t)z * 31u) * 31u + (uint32_t)x;
    h ^= h >> 16;
    return (int)(h & 15u);
}

static PPoint *start_corner_fallback(Finder *f, int y);

/* ------------------------------------------------------------------ WalkNodeProcessor */
static PPoint *walk_start(Finder *f) {
    Entity *e = f->e;
    World *w = f->w;
    int y;
    if (f->can_swim && e->inWater) {
        y = (int)e->bb.minY;
        int x = floor_i(e->posX), z = floor_i(e->posZ);
        int id = BS_ID(world_get_state(w, x, y, z));
        while (id == ID_FLOWING_WATER || id == ID_WATER) { y++; id = BS_ID(world_get_state(w, x, y, z)); }
    } else if (e->onGround || f->kind == NAV_FLYING) {
        y = floor_i(e->bb.minY + 0.5);
    } else {
        int x = floor_i(e->posX), z = floor_i(e->posZ);
        int by = floor_i(e->posY);
        for (;;) {
            BState s = world_get_state(w, x, by, z);
            const Block *b = bs_block(s);
            if (!((b->material == &MAT_AIR || b->cls->is_passable(b, w, x, by, z)) && by > 0)) break;
            by--;
        }
        y = by + 1;
    }
    int bx = floor_i(e->posX), bz = floor_i(e->posZ);
    PathNodeType t = f_node_type(f, bx, y, bz);
    if (path_priority(e, t) < 0.0f) {
        PPoint *p = start_corner_fallback(f, y);
        if (p) return p;
    }
    return open_point(f, bx, y, bz);
}

static PPoint *start_corner_fallback(Finder *f, int y) {
    Entity *e = f->e;
    int cand[4][2] = {{floor_i(e->bb.minX), floor_i(e->bb.minZ)}, {floor_i(e->bb.minX), floor_i(e->bb.maxZ)},
                      {floor_i(e->bb.maxX), floor_i(e->bb.minZ)}, {floor_i(e->bb.maxX), floor_i(e->bb.maxZ)}};
    for (int bucket = 0; bucket < 16; bucket++)
        for (int i = 0; i < 4; i++) {
            if (java_blockpos_bucket(cand[i][0], y, cand[i][1]) != bucket) continue;
            int dup = 0;
            for (int k = 0; k < i; k++) if (cand[k][0] == cand[i][0] && cand[k][1] == cand[i][1]) dup = 1;
            if (dup) continue;
            PathNodeType t2 = f_node_type(f, cand[i][0], y, cand[i][1]);
            if (path_priority(e, t2) >= 0.0f) return open_point(f, cand[i][0], y, cand[i][1]);
        }
    return NULL;
}

static PPoint *get_safe_point(Finder *f, int x, int y, int z, int step, double base_y, Facing dir) {
    Entity *e = f->e;
    World *w = f->w;
    PPoint *p = NULL;
    double d2 = (double)y - (1.0 - block_max_y(w, x, y - 1, z));
    if (d2 - base_y > 1.125) return NULL;
    PathNodeType t = f_node_type(f, x, y, z);
    float pr = path_priority(e, t);
    double half = (double)e->width / 2.0;
    if (pr >= 0.0f) {
        p = open_point(f, x, y, z);
        if (!p) return NULL;
        p->type = t;
        if (pr > p->malus) p->malus = pr;
    }
    if (t == PNT_WALKABLE) return p;
    if (!p && step > 0 && t != PNT_FENCE && t != PNT_TRAPDOOR && (p = get_safe_point(f, x, y + 1, z, step - 1, base_y, dir)) != NULL &&
        (p->type == PNT_OPEN || p->type == PNT_WALKABLE) && e->width < 1.0f) {
        double cx = (double)(x - FACE_DX[dir]) + 0.5, cz = (double)(z - FACE_DZ[dir]) + 0.5;
        AABB box = aabb(cx - half, (double)y + 0.001, cz - half, cx + half, (double)((float)y + e->height), cz + half);
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        AABB bb2 = b->cls->bounding_box(b, s, w, x, y, z);
        AABB box3 = aabb_expand(box, 0.0, bb2.maxY - 0.002, 0.0);
        if (collides_with_any_block(w, box3)) p = NULL;
    }
    if (t == PNT_OPEN) {
        AABB box = aabb((double)x - half + 0.5, (double)y + 0.001, (double)z - half + 0.5, (double)x + half + 0.5,
                        (double)((float)y + e->height), (double)z + half + 0.5);
        if (collides_with_any_block(w, box)) return NULL;
        if (e->width >= 1.0f && f_node_type(f, x, y - 1, z) == PNT_BLOCKED) {
            p = open_point(f, x, y, z);
            if (!p) return NULL;
            p->type = PNT_WALKABLE;
            if (pr > p->malus) p->malus = pr;
            return p;
        }
        int falls = 0;
        const EntityVT *vt = entity_vt(e);
        int max_fall = vt->max_fall_height ? vt->max_fall_height(e) : 3;
        while (y > 0 && t == PNT_OPEN) {
            y--;
            if (falls++ >= max_fall) return NULL;
            t = f_node_type(f, x, y, z);
            pr = path_priority(e, t);
            if (t != PNT_OPEN && pr >= 0.0f) {
                p = open_point(f, x, y, z);
                if (!p) return NULL;
                p->type = t;
                if (pr > p->malus) p->malus = pr;
                break;
            }
            if (pr < 0.0f) return NULL;
        }
    }
    return p;
}

static int walk_options(Finder *f, PPoint **out, PPoint *cur, PPoint *target, float maxd) {
    int n = 0, step = 0;
    PathNodeType above = f_node_type(f, cur->x, cur->y + 1, cur->z);
    if (path_priority(f->e, above) >= 0.0f) {
        float sh = f->e->stepHeight > 1.0f ? f->e->stepHeight : 1.0f;
        step = floor_i(sh);
    }
    double base = (double)cur->y - (1.0 - block_max_y(f->w, cur->x, cur->y - 1, cur->z));
    PPoint *s = get_safe_point(f, cur->x, cur->y, cur->z + 1, step, base, FACE_SOUTH);
    PPoint *wst = get_safe_point(f, cur->x - 1, cur->y, cur->z, step, base, FACE_WEST);
    PPoint *e = get_safe_point(f, cur->x + 1, cur->y, cur->z, step, base, FACE_EAST);
    PPoint *nn = get_safe_point(f, cur->x, cur->y, cur->z - 1, step, base, FACE_NORTH);
    if (s && !s->visited && dist_to(s, target) < maxd) out[n++] = s;
    if (wst && !wst->visited && dist_to(wst, target) < maxd) out[n++] = wst;
    if (e && !e->visited && dist_to(e, target) < maxd) out[n++] = e;
    if (nn && !nn->visited && dist_to(nn, target) < maxd) out[n++] = nn;
    int bn = !nn || nn->type == PNT_OPEN || nn->malus != 0.0f;
    int bs = !s || s->type == PNT_OPEN || s->malus != 0.0f;
    int be = !e || e->type == PNT_OPEN || e->malus != 0.0f;
    int bw = !wst || wst->type == PNT_OPEN || wst->malus != 0.0f;
    PPoint *p;
    if (bn && bw && (p = get_safe_point(f, cur->x - 1, cur->y, cur->z - 1, step, base, FACE_NORTH)) && !p->visited && dist_to(p, target) < maxd) out[n++] = p;
    if (bn && be && (p = get_safe_point(f, cur->x + 1, cur->y, cur->z - 1, step, base, FACE_NORTH)) && !p->visited && dist_to(p, target) < maxd) out[n++] = p;
    if (bs && bw && (p = get_safe_point(f, cur->x - 1, cur->y, cur->z + 1, step, base, FACE_SOUTH)) && !p->visited && dist_to(p, target) < maxd) out[n++] = p;
    if (bs && be && (p = get_safe_point(f, cur->x + 1, cur->y, cur->z + 1, step, base, FACE_SOUTH)) && !p->visited && dist_to(p, target) < maxd) out[n++] = p;
    return n;
}

/* ------------------------------------------------------------------ SwimNodeProcessor */
static PPoint *swim_node(Finder *f, int x, int y, int z) {
    for (int i = x; i < x + f->sx; i++)
        for (int j = y; j < y + f->sy; j++)
            for (int k = z; k < z + f->sz; k++)
                if (blk_material(world_get_state(f->w, i, j, k)) != &MAT_WATER) return NULL;
    return open_point(f, x, y, z);
}

static int swim_options(Finder *f, PPoint **out, PPoint *cur, PPoint *target, float maxd) {
    int n = 0;
    for (int d = 0; d < 6; d++) {
        PPoint *p = swim_node(f, cur->x + FACE_DX[d], cur->y + FACE_DY[d], cur->z + FACE_DZ[d]);
        if (!p || p->visited || !(dist_to(p, target) < maxd)) continue;
        out[n++] = p;
    }
    return n;
}

/* ------------------------------------------------------------------ FlyingNodeProcessor */
static PPoint *fly_open(Finder *f, int x, int y, int z) {
    PPoint *p = NULL;
    PathNodeType t = f_node_type(f, x, y, z);
    float pr = path_priority(f->e, t);
    if (pr >= 0.0f) {
        p = open_point(f, x, y, z);
        if (!p) return NULL;
        p->type = t;
        if (pr > p->malus) p->malus = pr;
        if (t == PNT_WALKABLE) p->malus += 1.0f;
    }
    return p;
}

static int fly_options(Finder *f, PPoint **out, PPoint *cur, PPoint *target, float maxd) {
    int n = 0;
    int x = cur->x, y = cur->y, z = cur->z;
    PPoint *s = fly_open(f, x, y, z + 1), *w = fly_open(f, x - 1, y, z), *e = fly_open(f, x + 1, y, z), *nn = fly_open(f, x, y, z - 1);
    PPoint *up = fly_open(f, x, y + 1, z), *dn = fly_open(f, x, y - 1, z);
#define ADD(p) if ((p) && !(p)->visited && dist_to((p), target) < maxd) out[n++] = (p)
    ADD(s); ADD(w); ADD(e); ADD(nn); ADD(up); ADD(dn);
    int bn = !nn || nn->malus != 0.0f, bs = !s || s->malus != 0.0f, be = !e || e->malus != 0.0f, bw = !w || w->malus != 0.0f;
    int bu = !up || up->malus != 0.0f, bd = !dn || dn->malus != 0.0f;
    PPoint *p;
    if (bn && bw) { p = fly_open(f, x - 1, y, z - 1); ADD(p); }
    if (bn && be) { p = fly_open(f, x + 1, y, z - 1); ADD(p); }
    if (bs && bw) { p = fly_open(f, x - 1, y, z + 1); ADD(p); }
    if (bs && be) { p = fly_open(f, x + 1, y, z + 1); ADD(p); }
    if (bn && bu) { p = fly_open(f, x, y + 1, z - 1); ADD(p); }
    if (bs && bu) { p = fly_open(f, x, y + 1, z + 1); ADD(p); }
    if (be && bu) { p = fly_open(f, x + 1, y + 1, z); ADD(p); }
    if (bw && bu) { p = fly_open(f, x - 1, y + 1, z); ADD(p); }
    if (bn && bd) { p = fly_open(f, x, y - 1, z - 1); ADD(p); }
    if (bs && bd) { p = fly_open(f, x, y - 1, z + 1); ADD(p); }
    if (be && bd) { p = fly_open(f, x + 1, y - 1, z); ADD(p); }
    if (bw && bd) { p = fly_open(f, x - 1, y - 1, z); ADD(p); }
#undef ADD
    return n;
}

/* ------------------------------------------------------------------ PathFinder */
static Path *find_path(Entity *e, double tx, double ty, double tz, float maxd) {
    Living *lv = entity_living(e);
    Finder f;
    memset(&f, 0, sizeof f);
    f.e = e;
    f.w = e->world;
    f.kind = lv->nav.kind == NAV_CLIMBER ? NAV_GROUND : lv->nav.kind;
    f.sx = floor_i(e->width + 1.0f);
    f.sy = floor_i(e->height + 1.0f);
    f.sz = floor_i(e->width + 1.0f);
    f.can_enter_doors = lv->nav.can_enter_doors;
    f.can_open_doors = lv->nav.can_open_doors;
    f.can_swim = lv->nav.can_swim;
    f.nbuckets = 1024;
    f.buckets = xcalloc((size_t)f.nbuckets, sizeof(PPoint *));
    PPoint *start, *target;
    if (f.kind == NAV_SWIMMER) {
        start = open_point(&f, floor_i(e->bb.minX), floor_i(e->bb.minY + 0.5), floor_i(e->bb.minZ));
        target = open_point(&f, floor_i(tx - (double)(e->width / 2.0f)), floor_i(ty + 0.5), floor_i(tz - (double)(e->width / 2.0f)));
    } else {
        start = walk_start(&f);
        target = open_point(&f, floor_i(tx), floor_i(ty), floor_i(tz));
    }
    Path *result = NULL;
    if (start && target) {
        start->total = 0.0f;
        start->to_next = start->to_target = dist_manhattan(start, target);
        heap_add(&f, start);
        PPoint *best = start;
        int iter = 0;
        PPoint *opts[32];
        while (f.heap_count > 0 && ++iter < 200) {
            PPoint *cur = heap_dequeue(&f);
            if (cur == target) { best = target; break; }
            if (dist_manhattan(cur, target) < dist_manhattan(best, target)) best = cur;
            cur->visited = 1;
            int n = f.kind == NAV_SWIMMER ? swim_options(&f, opts, cur, target, maxd)
                  : f.kind == NAV_FLYING ? fly_options(&f, opts, cur, target, maxd)
                  : walk_options(&f, opts, cur, target, maxd);
            for (int i = 0; i < n; i++) {
                PPoint *p = opts[i];
                float d = dist_manhattan(cur, p);
                p->from_origin = cur->from_origin + d;
                p->cost = d + p->malus;
                float total = cur->total + p->cost;
                if (!(p->from_origin < maxd) || (p->index >= 0 && !(total < p->total))) continue;
                p->prev = cur;
                p->total = total;
                p->to_next = dist_manhattan(p, target) + p->malus;
                if (p->index >= 0) heap_change(&f, p, p->total + p->to_next);
                else { p->to_target = p->total + p->to_next; heap_add(&f, p); }
            }
        }
        if (best != start) {
            int len = 1;
            for (PPoint *p = best; p->prev; p = p->prev) len++;
            result = xcalloc(1, sizeof *result);
            result->pts = xmalloc(sizeof(PathPt) * (size_t)len);
            result->count = result->length = len;
            PPoint *p = best;
            for (int i = len - 1; i >= 0; i--) {
                result->pts[i].x = p->x; result->pts[i].y = p->y; result->pts[i].z = p->z;
                p = p->prev;
            }
        }
    }
    for (int i = 0; i < f.chunk_count; i++) free(f.chunks[i]);
    free(f.chunks);
    free(f.buckets);
    free(f.heap);
    return result;
}

/* ------------------------------------------------------------------ PathNavigate */
void nav_init(Entity *e, int kind) {
    Living *lv = entity_living(e);
    Navigator *n = &lv->nav;
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->max_dist_to_waypoint = 0.5f;
    n->can_enter_doors = kind == NAV_GROUND || kind == NAV_CLIMBER || kind == NAV_FLYING;
}

static int can_navigate(Entity *e) {
    Navigator *n = &e->lv->nav;
    switch (n->kind) {
    case NAV_SWIMMER: return e->inWater || entity_is_in_lava(e);
    case NAV_FLYING: return (n->can_swim && (e->inWater || entity_is_in_lava(e))) || !e->riding;
    default: return e->onGround || (n->can_swim && (e->inWater || entity_is_in_lava(e))) || e->riding != NULL;
    }
}

static int pathable_pos_y(Entity *e) {
    Navigator *n = &e->lv->nav;
    if (!e->inWater || !n->can_swim) return (int)(e->bb.minY + 0.5);
    int y = (int)e->bb.minY;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    int id = BS_ID(world_get_state(e->world, x, y, z));
    int c = 0;
    while (id == ID_FLOWING_WATER || id == ID_WATER) {
        id = BS_ID(world_get_state(e->world, x, ++y, z));
        if (++c > 16) return (int)e->bb.minY;
    }
    return y;
}

static Vec3d nav_entity_pos(Entity *e) {
    Navigator *n = &e->lv->nav;
    switch (n->kind) {
    case NAV_SWIMMER: return v3d(e->posX, e->posY + (double)e->height * 0.5, e->posZ);
    case NAV_FLYING: return v3d(e->posX, e->posY, e->posZ);
    default: return v3d(e->posX, (double)pathable_pos_y(e), e->posZ);
    }
}

static float search_range(Entity *e) { return (float)entity_attribute(e, ATTR_FOLLOW_RANGE); }

static Path *path_to_pos_base(Entity *e, int x, int y, int z, int entity_mode, Entity *target) {
    Navigator *n = &e->lv->nav;
    if (!can_navigate(e)) return NULL;
    if (n->path && !path_is_finished(n->path) && n->has_target && n->tx == x && n->ty == y && n->tz == z) return path_copy(n->path);
    n->has_target = 1; n->tx = x; n->ty = y; n->tz = z;
    float r = search_range(e);
    if (entity_mode && target) return find_path(e, target->posX, target->bb.minY, target->posZ, r);
    return find_path(e, (double)((float)x + 0.5f), (double)((float)y + 0.5f), (double)((float)z + 0.5f), r);
}

Path *nav_path_to_pos(Entity *e, int x, int y, int z) {
    Navigator *n = &entity_living(e)->nav;
    World *w = e->world;
    if (n->kind == NAV_CLIMBER) { n->climb_has_target = 1; n->cx = x; n->cy = y; n->cz = z; }
    if (n->kind == NAV_GROUND || n->kind == NAV_CLIMBER) {
        if (blk_material(world_get_state(w, x, y, z)) == &MAT_AIR) {
            int by = y - 1;
            while (by > 0 && blk_material(world_get_state(w, x, by, z)) == &MAT_AIR) by--;
            if (by > 0) return path_to_pos_base(e, x, by + 1, z, 0, NULL);
            while (by < 256 && blk_material(world_get_state(w, x, by, z)) == &MAT_AIR) by++;
            y = by;
        }
        if (blk_material(world_get_state(w, x, y, z))->solid) {
            int by = y + 1;
            while (by < 256 && blk_material(world_get_state(w, x, by, z))->solid) by++;
            return path_to_pos_base(e, x, by, z, 0, NULL);
        }
    }
    return path_to_pos_base(e, x, y, z, 0, NULL);
}

Path *nav_path_to_xyz(Entity *e, double x, double y, double z) { return nav_path_to_pos(e, floor_i(x), floor_i(y), floor_i(z)); }

Path *nav_path_to_entity(Entity *e, Entity *t) {
    Navigator *n = &entity_living(e)->nav;
    int x = floor_i(t->posX), y = floor_i(t->posY), z = floor_i(t->posZ);
    if (n->kind == NAV_SWIMMER) return path_to_pos_base(e, x, y, z, 1, t);
    return nav_path_to_pos(e, x, y, z);
}

static void remove_sunny_path(Entity *e) {
    Navigator *n = &e->lv->nav;
    Path *p = n->path;
    if (!p) return;
    for (int i = 0; i < p->length; i++) {
        PathPt *pt = &p->pts[i];
        if (BS_ID(world_get_state(e->world, pt->x, pt->y, pt->z)) != ID_CAULDRON) continue;
        int oy = pt->y;
        pt->y = oy + 1;
        if (i + 1 < p->length && oy >= p->pts[i + 1].y) p->pts[i + 1].y = oy + 1;
    }
    if ((n->kind == NAV_GROUND || n->kind == NAV_CLIMBER) && n->avoid_sun) {
        if (world_can_see_sky(e->world, floor_i(e->posX), (int)(e->bb.minY + 0.5), floor_i(e->posZ))) return;
        for (int i = 0; i < p->length; i++) {
            if (!world_can_see_sky(e->world, p->pts[i].x, p->pts[i].y, p->pts[i].z)) continue;
            p->length = i - 1;
            return;
        }
    }
}

/* render_world.c's DebugRendererPathfinding feed (--debug-render pathfinding only): each path a navigator takes, with
 * the half-size of its boxes, PathNavigate.maxDistanceToWaypoint for the entity's width */
void (*g_debug_path_hook)(Entity *e, const Path *path, float max_distance);

int nav_set_path(Entity *e, Path *p, double speed) {
    Navigator *n = &entity_living(e)->nav;
    if (!p) { path_free(n->path); n->path = NULL; return 0; }
    if (!path_same(p, n->path)) { path_free(n->path); n->path = p; if (e->world) e->world->nav_path_gen++; }
    else path_free(p);
    remove_sunny_path(e);
    if (n->path->length <= 0) return 0;
    if (g_debug_path_hook) g_debug_path_hook(e, n->path, e->width > 0.75f ? e->width / 2.0f : 0.75f - e->width / 2.0f);
    n->speed = speed;
    n->ticks_at_last_pos = n->total_ticks;
    n->last_pos_check = nav_entity_pos(e);
    return 1;
}

int nav_try_move_to_xyz(Entity *e, double x, double y, double z, double speed) {
    return nav_set_path(e, nav_path_to_xyz(e, x, y, z), speed);
}

int nav_try_move_to_entity(Entity *e, Entity *t, double speed) {
    Navigator *n = &entity_living(e)->nav;
    Path *p = nav_path_to_entity(e, t);
    if (n->kind == NAV_CLIMBER) {
        if (p) return nav_set_path(e, p, speed);
        n->climb_has_target = 1; n->cx = floor_i(t->posX); n->cy = floor_i(t->posY); n->cz = floor_i(t->posZ);
        n->speed = speed;
        return 1;
    }
    return p != NULL && nav_set_path(e, p, speed);
}

void nav_clear(Entity *e) {
    if (!e->lv) return;
    path_free(e->lv->nav.path);
    e->lv->nav.path = NULL;
}

int nav_no_path(const Entity *e) { return !e->lv || !e->lv->nav.path || path_is_finished(e->lv->nav.path); }
void nav_set_speed(Entity *e, double speed) { entity_living(e)->nav.speed = speed; }

int nav_can_stand_on(Entity *e, int x, int y, int z) {
    Navigator *n = &entity_living(e)->nav;
    BState below = world_get_state(e->world, x, y - 1, z);
    const Block *b = bs_block(below);
    switch (n->kind) {
    case NAV_SWIMMER: { BState s = world_get_state(e->world, x, y, z); return !bs_block(s)->cls->is_full_block(bs_block(s), s); }
    case NAV_FLYING: { BState s = world_get_state(e->world, x, y, z); return bs_block(s)->cls->is_top_solid(bs_block(s), s); }
    default: return b->cls->is_full_block(b, below);
    }
}

/* PathNavigateGround.isDirectPathBetweenPoints helpers */
static int is_position_clear(Entity *e, int x, int y, int z, int sx, int sy, int sz, Vec3d from, double dx, double dz) {
    World *w = e->world;
    for (int i = x; i <= x + sx - 1; i++)
        for (int j = y; j <= y + sy - 1; j++)
            for (int k = z; k <= z + sz - 1; k++) {
                double ox = (double)i + 0.5 - from.x, oz = (double)k + 0.5 - from.z;
                if (ox * dx + oz * dz < 0.0) continue;
                const Block *b = bs_block(world_get_state(w, i, j, k));
                if (!b->cls->is_passable(b, w, i, j, k)) return 0;
            }
    return 1;
}

static int is_safe_to_stand_at(Entity *e, int x, int y, int z, int sx, int sy, int sz, Vec3d from, double dx, double dz) {
    int x0 = x - sx / 2, z0 = z - sz / 2;
    if (!is_position_clear(e, x0, y, z0, sx, sy, sz, from, dx, dz)) return 0;
    Navigator *n = &e->lv->nav;
    for (int i = x0; i < x0 + sx; i++)
        for (int k = z0; k < z0 + sz; k++) {
            double ox = (double)i + 0.5 - from.x, oz = (double)k + 0.5 - from.z;
            if (ox * dx + oz * dz < 0.0) continue;
            PathNodeType t = node_type_sized(e->world, e, NAV_GROUND, i, y - 1, k, sx, sy, sz, 1, 1);
            if (t == PNT_WATER || t == PNT_LAVA || t == PNT_OPEN) return 0;
            t = node_type_sized(e->world, e, NAV_GROUND, i, y, k, sx, sy, sz, 1, 1);
            float pr = path_priority(e, t);
            if (pr < 0.0f || pr >= 8.0f) return 0;
            if (t == PNT_DAMAGE_FIRE || t == PNT_DANGER_FIRE || t == PNT_DAMAGE_OTHER) return 0;
        }
    (void)n;
    return 1;
}

static int direct_path_ground(Entity *e, Vec3d a, Vec3d b, int sx, int sy, int sz) {
    int x = floor_i(a.x), z = floor_i(a.z);
    double dx = b.x - a.x, dz = b.z - a.z;
    double d3 = dx * dx + dz * dz;
    if (d3 < 1.0E-8) return 0;
    double inv = 1.0 / sqrt(d3);
    dx *= inv; dz *= inv;
    sx += 2; sz += 2;
    if (!is_safe_to_stand_at(e, x, (int)a.y, z, sx, sy, sz, a, dx, dz)) return 0;
    sx -= 2; sz -= 2;
    double stepx = 1.0 / fabs(dx), stepz = 1.0 / fabs(dz);
    double tx = (double)x - a.x, tz = (double)z - a.z;
    if (dx >= 0.0) tx += 1.0;
    if (dz >= 0.0) tz += 1.0;
    tx /= dx; tz /= dz;
    int sgx = dx < 0.0 ? -1 : 1, sgz = dz < 0.0 ? -1 : 1;
    int ex = floor_i(b.x), ez = floor_i(b.z);
    int rx = ex - x, rz = ez - z;
    while (rx * sgx > 0 || rz * sgz > 0) {
        if (tx < tz) { tx += stepx; x += sgx; rx = ex - x; }
        else { tz += stepz; z += sgz; rz = ez - z; }
        if (!is_safe_to_stand_at(e, x, (int)a.y, z, sx, sy, sz, a, dx, dz)) return 0;
    }
    return 1;
}

static void check_for_stuck(Entity *e, Vec3d pos) {
    Navigator *n = &e->lv->nav;
    if (n->total_ticks - n->ticks_at_last_pos > 100) {
        if (v3d_dist2(pos, n->last_pos_check) < 2.25) nav_clear(e);
        n->ticks_at_last_pos = n->total_ticks;
        n->last_pos_check = pos;
    }
    if (n->path && !path_is_finished(n->path)) {
        PathPt cur = n->path->pts[n->path->index];
        Vec3d cv = v3d(cur.x, cur.y, cur.z);
        int64_t now = util_wall_millis();   /* System.currentTimeMillis (audit: world ticks x 50 ms) */
        if (cv.x == n->timeout_node.x && cv.y == n->timeout_node.y && cv.z == n->timeout_node.z) {
            n->timeout_timer += now - n->last_timeout_check;
        } else {
            n->timeout_node = cv;
            double d = sqrt(v3d_dist2(pos, cv));
            n->timeout_limit = e->landMovementFactor > 0.0f ? d / (double)e->landMovementFactor * 1000.0 : 0.0;
        }
        if (n->timeout_limit > 0.0 && (double)n->timeout_timer > n->timeout_limit * 3.0) {
            n->timeout_node = v3d(0, 0, 0);
            n->timeout_timer = 0;
            n->timeout_limit = 0.0;
            nav_clear(e);
        }
        n->last_timeout_check = now;
    }
}

static void path_follow(Entity *e) {
    Navigator *n = &e->lv->nav;
    Path *p = n->path;
    Vec3d pos = nav_entity_pos(e);
    if (n->kind == NAV_SWIMMER) {
        float ww = e->width * e->width;
        if (v3d_dist2(pos, path_vector_at(p, e, p->index)) < (double)ww) p->index++;
        int hi = p->index + 6 < p->length - 1 ? p->index + 6 : p->length - 1;
        for (int i = hi; i > p->index; i--) {
            Vec3d v = path_vector_at(p, e, i);
            if (v3d_dist2(v, pos) > 36.0) continue;
            RayHit h = world_ray_trace(e->world, pos, v3d(v.x, v.y + (double)e->height * 0.5, v.z), 0, 1, 0);
            if (h.type != HIT_MISS) continue;
            p->index = i;
            break;
        }
        check_for_stuck(e, pos);
        return;
    }
    int end = p->length;
    for (int i = p->index; i < p->length; i++) {
        if ((double)p->pts[i].y == floor(pos.y)) continue;
        end = i;
        break;
    }
    n->max_dist_to_waypoint = e->width > 0.75f ? e->width / 2.0f : 0.75f - e->width / 2.0f;
    PathPt cur = p->pts[p->index];
    if (absf((float)(e->posX - ((double)cur.x + 0.5))) < n->max_dist_to_waypoint && absf((float)(e->posZ - ((double)cur.z + 0.5))) < n->max_dist_to_waypoint &&
        fabs(e->posY - (double)cur.y) < 1.0)
        p->index++;
    int sx = (int)ceil(e->width), sy = (int)ceil(e->height), sz = sx;
    for (int i = end - 1; i >= p->index; i--) {
        int direct;
        Vec3d v = path_vector_at(p, e, i);
        /* PathNavigateFlying.isDirectPathBetweenPoints: false only when the points coincide (d^2 < 1e-8); its voxel walk
         * checks no blocks. audit: was always 1. */
        if (n->kind == NAV_FLYING) direct = !(v3d_dist2(pos, v) < 1.0E-8);
        else direct = direct_path_ground(e, pos, v, sx, sy, sz);
        if (!direct) continue;
        p->index = i;
        break;
    }
    check_for_stuck(e, pos);
}

/* PathNavigate.updatePath */
static void nav_update_path(Entity *e) {
    Navigator *n = &e->lv->nav;
    if (e->world->info.total_time - n->last_time_updated > 20) {
        if (n->has_target) {
            nav_clear(e);
            n->path = nav_path_to_pos(e, n->tx, n->ty, n->tz);
            e->world->nav_path_gen++;
            n->last_time_updated = e->world->info.total_time;
            n->try_update_path = 0;
        }
    } else {
        n->try_update_path = 1;
    }
}

/* one navigator's half of PathWorldListener.notifyBlockUpdate, once the block's collision box is known to change */
static void nav_check_one(Entity *e, int x, int y, int z) {
    if (!e || !e->lv || !e->lv->is_mob) return;
    Navigator *n = &e->lv->nav;
    Path *p = n->path;
    if (n->try_update_path || !p || path_is_finished(p) || p->length == 0) return;
    const PathPt *fp = &p->pts[p->length - 1];
    double dx = (double)x - ((double)fp->x + e->posX) / 2.0, dy = (double)y - ((double)fp->y + e->posY) / 2.0,
           dz = (double)z - ((double)fp->z + e->posZ) / 2.0;
    int left = p->length - p->index;
    if (!(dx * dx + dy * dy + dz * dz < (double)(left * left))) return;
    nav_update_path(e);
}

static void nav_scan_all(World *w, int x, int y, int z) {
    int count = world_entity_count(w);
    for (int i = 0; i < count; i++) nav_check_one(world_entity_at(w, i), x, y, z);
}

typedef struct NavCache NavCache;   /* world.h: World.nav_cache */

/* PathWorldListener.notifyBlockUpdate: called by World.setBlockState (flag 2) for every navigator in the world. */
void nav_on_block_update(World *w, int x, int y, int z, BState old, BState s) {
    const Block *ob = bs_block(old), *nb = bs_block(s);
    AABB a, b;
    int ha = ob->cls->collision_box(ob, old, w, x, y, z, &a), hb = nb->cls->collision_box(nb, s, w, x, y, z, &b);
    /* didBlockChange: getCollisionBoundingBox of the old and new state differ (null counts as a value) */
    if (ha == hb && (!ha || (a.minX == b.minX && a.minY == b.minY && a.minZ == b.minZ && a.maxX == b.maxX && a.maxY == b.maxY &&
                             a.maxZ == b.maxZ)))
        return;
    /* The navigators, in the order of the world's entity list as vanilla's navigations list is in the order they
     * joined, only the mobs among them that have a path at all can pass the test below: a block change is checked
     * against the mobs that had a path when the entity list and the set of paths handed out were last unchanged
     * (NavCache), and the test itself still reads each one's navigator as it is now. Population sets thousands of
     * blocks a chunk with no entity moving and no path handed out in between, and the scan of every entity in the
     * world for each of them was 5 % of the server's thread while travelling; mobs with a path are a few of the
     * entities there are. The candidates are a superset of the entities the scan would have passed, in the same
     * order, so the same navigators update: a path is only ever handed out where nav_path_gen moves, and an entity
     * only joins or leaves the list where entity_gen does. nav_update_path re-paths that one mob and nothing else, so
     * the candidates after it stay what they were; a nested call (none is known) scans as before. */
    NavCache *nc = w->nav_cache;
    if (!nc) nc = w->nav_cache = xcalloc(1, sizeof *nc);
    if (nc->busy) { nav_scan_all(w, x, y, z); return; }
    if (!nc->valid || nc->list_gen != w->entity_gen || nc->path_gen != w->nav_path_gen) {
        int count = world_entity_count(w);
        nc->n = 0;
        for (int i = 0; i < count; i++) {
            Entity *e = world_entity_at(w, i);
            if (!e || !e->lv || !e->lv->is_mob || !e->lv->nav.path) continue;
            if (nc->n == nc->cap) { nc->cap = nc->cap ? nc->cap * 2 : 64; nc->v = xrealloc(nc->v, sizeof *nc->v * (size_t)nc->cap); }
            nc->v[nc->n++] = e;
        }
        nc->valid = 1;
        nc->list_gen = w->entity_gen;
        nc->path_gen = w->nav_path_gen;
    }
    nc->busy = 1;
    for (int i = 0; i < nc->n; i++) nav_check_one(nc->v[i], x, y, z);
    nc->busy = 0;
}

void nav_update(Entity *e) {
    Navigator *n = &e->lv->nav;
    /* PathNavigateClimber.onUpdateNavigation: without a path it neither counts totalTicks nor runs updatePath */
    if (n->kind == NAV_CLIMBER && nav_no_path(e)) {
        if (!n->climb_has_target) return;
        double ww = e->width * e->width;
        double dx = (double)n->cx + 0.5 - e->posX, dy = (double)n->cy + 0.5 - e->posY, dz = (double)n->cz + 0.5 - e->posZ;
        int reached = dx * dx + dy * dy + dz * dz < ww;
        if (!reached && e->posY > (double)n->cy) {
            double dy2 = (double)floor_i(e->posY) + 0.5 - e->posY;
            reached = dx * dx + dy2 * dy2 + dz * dz < ww;
        }
        if (reached) { n->climb_has_target = 0; return; }
        living_move_to(e, n->cx, n->cy, n->cz, n->speed);
        return;
    }
    n->total_ticks++;
    if (n->try_update_path) nav_update_path(e);
    if (nav_no_path(e)) return;
    if (can_navigate(e)) {
        path_follow(e);
    } else if (n->path && n->path->index < n->path->length) {
        Vec3d pos = nav_entity_pos(e);
        Vec3d v = path_vector_at(n->path, e, n->path->index);
        if (n->kind == NAV_FLYING) {
            if (floor_i(e->posX) == floor_i(v.x) && floor_i(e->posY) == floor_i(v.y) && floor_i(e->posZ) == floor_i(v.z)) n->path->index++;
        } else if (pos.y > v.y && !e->onGround && floor_i(pos.x) == floor_i(v.x) && floor_i(pos.z) == floor_i(v.z)) {
            n->path->index++;
        }
    }
    if (nav_no_path(e)) return;
    Vec3d v = path_vector_at(n->path, e, n->path->index);
    if (n->kind != NAV_FLYING) {
        double maxy = block_max_y(e->world, floor_i(v.x), floor_i(v.y) - 1, floor_i(v.z));
        v.y -= 1.0 - maxy;
    }
    living_move_to(e, v.x, v.y, v.z, n->speed);
}
