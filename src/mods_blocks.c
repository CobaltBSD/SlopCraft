/* mods_blocks.c - a mod block beyond a full cube and beyond its 16 metadata values (mods.h, "a mod block's shape"):
 * the engine's half of what a Forge block overrides for its shape - getBoundingBox, getCollisionBoundingBox,
 * addCollisionBoxToList, getSelectedBoundingBox, isFullCube, isOpaqueCube, getLightOpacity, getBlockFaceShape,
 * isPassable - and for its states - getActualState over the properties the chunk does not store, and the
 * comparator's getComparatorInputOverride. Both front ends can fill a ModBlockDef's shapes; the Lua API does
 * (sc.blocks.register's bounding_box, collision_boxes, ...).
 *
 * SHAPES are per state index and worked out when the block is registered, so asking for one is an array read on
 * whatever thread asks: the server's entities moving, the client's player predicting its own movement, the chunk
 * mesher on its workers. Where vanilla's code asks a block for a box with the world in hand, the block's state is its
 * actual state first - which is what a Forge block whose shape follows its neighbours (BlockFence.addCollisionBoxToList,
 * BlockFence.getBoundingBox) does by hand.
 *
 * ACTUAL STATES. getActualState is the front end's code, and it reads the world. In a server world it is asked every
 * time, as Forge asks it, on the server's thread (or under the bus lock wherever the server's worlds are reached). The
 * client world's is read by the chunk mesher on its own threads, which never call a mod (mods.h, THREADING), so there
 * it is asked on the client's thread wherever the world changes - the block or one of its 26 neighbours, its tile
 * entity's data, its chunk arriving (mods_models.c's world hooks, the same points a dynamic model is resolved at) -
 * and what it answered is kept per position, guarded by the stored state it was answered for; every reader of the
 * client world reads that. */
#include "mods.h"
#include "block.h"
#include "net.h"
#include "util.h"
#include "world.h"

#include <stdlib.h>
#include <string.h>

/* what mods.c's class had before these were put in it: a block without shapes is answered as it was */
static AABB (*prev_bounding_box)(const Block *b, BState s, World *w, int x, int y, int z);
static int (*prev_collision_box)(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
static void (*prev_add_collision_boxes)(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out);
static AABB (*prev_selected_box)(const Block *b, BState s, World *w, int x, int y, int z);
static int (*prev_is_full_cube)(const Block *b, BState s);
static int (*prev_is_opaque_cube)(const Block *b, BState s);
static int (*prev_light_opacity)(const Block *b, BState s);
static FaceShape (*prev_face_shape)(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
static int (*prev_is_passable)(const Block *b, World *w, int x, int y, int z);
static BState (*prev_actual_state)(const Block *b, BState s, World *w, int x, int y, int z);
static int (*prev_has_comparator)(const Block *b, BState s);
static int (*prev_comparator)(const Block *b, BState s, World *w, int x, int y, int z);

static uint8_t g_has_actual[4096];    /* block ids whose getActualState is a front end's */
static int g_any_actual;

#define DEF(b) ((const ModBlockDef *)(b)->data)

static const ModBlockShapes *shapes_of(const Block *b) { return b->data ? DEF(b)->shapes : NULL; }
static int state_of(const Block *b, BState s, const ModBlockShapes *sh) {
    int i = BS_INDEX(s);
    (void)b;
    return i < sh->states ? i : 0;
}
static AABB box6(const double *v) { return aabb(v[0], v[1], v[2], v[3], v[4], v[5]); }

ModBlockShapes *mods_shapes_new(int states, int boxes) {
    ModBlockShapes *s = xcalloc(1, sizeof *s);
    s->states = states;
    s->bbox = xcalloc((size_t)states, sizeof *s->bbox);
    s->sel = xcalloc((size_t)states, sizeof *s->sel);
    s->cbox = xcalloc((size_t)states, sizeof *s->cbox);
    s->col_first = xcalloc((size_t)states + 1, sizeof *s->col_first);
    s->col = xcalloc(boxes > 0 ? (size_t)boxes : 1, sizeof *s->col);
    s->flags = xcalloc((size_t)states, 1);
    s->opacity = xcalloc((size_t)states, 1);
    s->faces = xcalloc((size_t)states, sizeof *s->faces);
    return s;
}

void mods_shapes_free(ModBlockShapes *s) {
    if (!s) return;
    free(s->bbox); free(s->sel); free(s->cbox); free(s->col_first); free(s->col);
    free(s->flags); free(s->opacity); free(s->faces);
    free(s);
}

/* ================================================================== actual states */

/* the client world's answers: open addressing under one lock (the mesher's threads read while the client's thread
 * writes); an entry is the position, the stored state it was answered for and the answer */
typedef struct ActualEntry { int x, y, z, dim, used; BState stored, actual; } ActualEntry;
static ActualEntry *g_act;
static int g_act_cap, g_act_count;
static NetMutex *g_act_lock;

static uint32_t act_hash(int x, int y, int z, int dim) {
    return (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u ^ (uint32_t)dim * 2654435761u;
}

/* g_act_lock held */
static ActualEntry *act_find(int x, int y, int z, int dim, int create) {
    if (!g_act_cap) {
        if (!create) return NULL;
        g_act_cap = 1024;
        g_act = xcalloc((size_t)g_act_cap, sizeof *g_act);
    }
    if (create && (g_act_count + 1) * 2 > g_act_cap) {
        ActualEntry *old = g_act;
        int oc = g_act_cap;
        g_act_cap *= 2;
        g_act = xcalloc((size_t)g_act_cap, sizeof *g_act);
        g_act_count = 0;
        for (int i = 0; i < oc; i++) {
            if (!old[i].used) continue;
            ActualEntry *n = act_find(old[i].x, old[i].y, old[i].z, old[i].dim, 1);
            n->stored = old[i].stored;
            n->actual = old[i].actual;
        }
        free(old);
    }
    uint32_t h = act_hash(x, y, z, dim) & (uint32_t)(g_act_cap - 1);
    for (;;) {
        ActualEntry *e = &g_act[h];
        if (!e->used) {
            if (!create) return NULL;
            e->used = 1; e->x = x; e->y = y; e->z = z; e->dim = dim;
            g_act_count++;
            return e;
        }
        if (e->x == x && e->y == y && e->z == z && e->dim == dim) return e;
        h = (h + 1) & (uint32_t)(g_act_cap - 1);
    }
}

/* the front end's getActualState, asked now (the caller is on the thread that owns w) */
static BState ask_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    const ModBlockHooks *h = mods_block_hooks_for(b, MOD_BCB_ACTUAL);
    BState r;
    if (!h || !h->actual) return s;
    mods_lock();
    r = h->actual(h->ctx, DEF(b), w, x, y, z, s);
    mods_unlock();
    return r && BS_ID(r) == b->id ? r : s;
}

static BState mod_actual_state(const Block *b, BState s, World *w, int x, int y, int z) {
    if (!w || BS_ID(s) >= 4096 || !g_has_actual[BS_ID(s)]) return prev_actual_state(b, s, w, x, y, z);
    if (!w->is_remote) return ask_actual(b, s, w, x, y, z);
    BState r = s;
    if (g_act_lock) {
        net_mutex_lock(g_act_lock);
        ActualEntry *e = act_find(x, y, z, w->dimension, 0);
        if (e && e->stored == s) r = e->actual;
        net_mutex_unlock(g_act_lock);
    }
    return r;
}

/* the client's thread: ask again at x,y,z, keep the answer */
static void resolve_at(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) >= 4096 || !g_has_actual[BS_ID(s)]) return;
    BState a = ask_actual(bs_block(s), s, w, x, y, z);
    if (!g_act_lock) g_act_lock = net_mutex_new();
    net_mutex_lock(g_act_lock);
    ActualEntry *e = act_find(x, y, z, w->dimension, 1);
    int changed = e->stored != s || e->actual != a;
    e->stored = s;
    e->actual = a;
    net_mutex_unlock(g_act_lock);
    /* a change the block's own update did not cover (its tile entity's data, a neighbour two away): draw it again */
    if (changed) world_mark_render_dirty(w, x, y, z, x, y, z);
}

void mods_blocks_touch(World *w, int x, int y, int z) {
    if (!g_any_actual || !w || !w->is_remote) return;
    for (int dx = -1; dx <= 1; dx++)
        for (int dy = -1; dy <= 1; dy++)
            for (int dz = -1; dz <= 1; dz++)
                if (y + dy >= 0 && y + dy <= 255) resolve_at(w, x + dx, y + dy, z + dz);
}

void mods_blocks_chunk(World *w, Chunk *c) {
    if (!g_any_actual || !w || !w->is_remote || !c) return;
    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
        ChunkSection *s = c->sections[sy];
        if (!s || !s->block_ref_count) continue;
        for (int i = 0; i < 4096; i++) {
            int id = s->blocks[i] >> 4;
            if (id && id < 4096 && g_has_actual[id])
                resolve_at(w, c->cx * 16 + (i & 15), sy * 16 + (i >> 8), c->cz * 16 + ((i >> 4) & 15));
        }
    }
}

void mods_blocks_clear(void) {
    if (g_act_lock) net_mutex_lock(g_act_lock);
    free(g_act);
    g_act = NULL;
    g_act_cap = g_act_count = 0;
    if (g_act_lock) net_mutex_unlock(g_act_lock);
    memset(g_has_actual, 0, sizeof g_has_actual);
    g_any_actual = 0;
}

/* ================================================================== shapes */

static BState actual_for(const Block *b, BState s, World *w, int x, int y, int z) {
    return w && g_has_actual[b->id & 4095] ? mod_actual_state(b, s, w, x, y, z) : s;
}

static AABB mod_bounding_box(const Block *b, BState s, World *w, int x, int y, int z) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh) return prev_bounding_box(b, s, w, x, y, z);
    return box6(sh->bbox[state_of(b, actual_for(b, s, w, x, y, z), sh)]);
}

static int mod_collision_box(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh) return prev_collision_box(b, s, w, x, y, z, out);
    int i = state_of(b, actual_for(b, s, w, x, y, z), sh);
    if (sh->flags[i] & MSH_NO_CBOX) return 0;
    *out = box6(sh->cbox[i]);
    return 1;
}

/* addCollisionBoxToList(state, world, pos, entityBox, list, entity, isActualState): each box offset to the position,
 * kept when it meets the entity's box */
static void mod_add_collision_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh) { prev_add_collision_boxes(b, s, w, x, y, z, mask, out); return; }
    int i = state_of(b, actual_for(b, s, w, x, y, z), sh);
    for (int k = sh->col_first[i]; k < sh->col_first[i + 1]; k++) block_add_box_if_intersects(x, y, z, mask, out, box6(sh->col[k]));
}

static AABB mod_selected_box(const Block *b, BState s, World *w, int x, int y, int z) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh) return prev_selected_box(b, s, w, x, y, z);
    return box6(sh->sel[state_of(b, actual_for(b, s, w, x, y, z), sh)]);
}

static int mod_is_full_cube(const Block *b, BState s) {
    const ModBlockShapes *sh = shapes_of(b);
    return sh ? (sh->flags[state_of(b, s, sh)] & MSH_FULL_CUBE) != 0 : prev_is_full_cube(b, s);
}

static int mod_is_opaque_cube(const Block *b, BState s) {
    const ModBlockShapes *sh = shapes_of(b);
    return sh ? (sh->flags[state_of(b, s, sh)] & MSH_OPAQUE) != 0 : prev_is_opaque_cube(b, s);
}

static int mod_light_opacity(const Block *b, BState s) {
    const ModBlockShapes *sh = shapes_of(b);
    return sh ? sh->opacity[state_of(b, s, sh)] : prev_light_opacity(b, s);
}

static FaceShape mod_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh || side < 0 || side > 5) return prev_face_shape(b, s, w, x, y, z, side);
    return (FaceShape)sh->faces[state_of(b, actual_for(b, s, w, x, y, z), sh)][side];
}

/* Block.isPassable(world, pos): a shape that says so (a plant, a carpet-like layer), else !material.blocksMovement */
static int mod_is_passable(const Block *b, World *w, int x, int y, int z) {
    const ModBlockShapes *sh = shapes_of(b);
    if (!sh || !w) return prev_is_passable(b, w, x, y, z);
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != b->id) return prev_is_passable(b, w, x, y, z);
    int f = sh->flags[state_of(b, actual_for(b, s, w, x, y, z), sh)];
    if (f & MSH_PASS_DEFAULT) return prev_is_passable(b, w, x, y, z);
    return (f & MSH_PASSABLE) != 0;
}

/* ================================================================== comparators */

static int mod_has_comparator(const Block *b, BState s) {
    if (b->data && (DEF(b)->callbacks & MOD_BCB_COMPARATOR)) return 1;
    return prev_has_comparator(b, s);
}

static int mod_comparator(const Block *b, BState s, World *w, int x, int y, int z) {
    const ModBlockHooks *h = mods_block_hooks_for(b, MOD_BCB_COMPARATOR);
    int r;
    if (!h || !h->comparator) return prev_comparator(b, s, w, x, y, z);
    mods_lock();
    r = h->comparator(h->ctx, DEF(b), w, x, y, z, s);
    mods_unlock();
    return r < 0 ? 0 : r > 15 ? 15 : r;
}

/* ================================================================== the class, and a block as it is registered */

void mods_blocks_class(BlockClass *c) {
    const BlockClass *base = &BLOCK_BASE;
#define KEEP(field, name) do { prev_##name = c->field ? c->field : base->field; c->field = mod_##name; } while (0)
    KEEP(bounding_box, bounding_box);
    KEEP(collision_box, collision_box);
    KEEP(add_collision_boxes, add_collision_boxes);
    KEEP(selected_box, selected_box);
    KEEP(is_full_cube, is_full_cube);
    KEEP(is_opaque_cube, is_opaque_cube);
    KEEP(light_opacity, light_opacity);
    KEEP(face_shape, face_shape);
    KEEP(is_passable, is_passable);
    KEEP(actual_state, actual_state);
    KEEP(has_comparator_output, has_comparator);
    KEEP(comparator_output, comparator);
#undef KEEP
}

/* the Block constructor's fullBlock and lightOpacity, of the default state, now that the block has its shapes; and
 * whether its getActualState is a front end's */
void mods_blocks_settle(Block *b) {
    const ModBlockDef *d = b ? DEF(b) : NULL;
    if (!d) return;
    if (d->callbacks & MOD_BCB_ACTUAL) {
        g_has_actual[b->id & 4095] = 1;
        g_any_actual = 1;
        /* the client world's answers follow its changes: mods_models.c's hooks call mods_blocks_touch / _chunk */
        g_mods_models_touch_hook = mods_models_touch;
        g_mods_models_chunk_hook = mods_models_chunk;
    }
    if (d->shapes) {
        const ModBlockShapes *sh = d->shapes;
        int i = state_of(b, b->default_state, sh);
        if (sh->flags[i] & MSH_OPAQUE) b->flags |= BF_FULL_BLOCK;
        else b->flags &= ~(uint32_t)BF_FULL_BLOCK;
        b->light_opacity = sh->opacity[i];
    }
}

/* ================================================================== a state space, before the block exists */

static int space_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

int mods_state_space(const char *props, ModStateSpace *out) {
    /* parse into unsorted rows first, then sort the rows by name as block_set_properties does (qsort by strcmp) */
    struct Row { char name[32]; int count; char value[16][32]; } rows[10];
    int n = 0, total = 1;
    const char *p = props ? props : "";
    memset(out, 0, sizeof *out);
    while (*p) {
        const char *semi = strchr(p, ';'), *eq = strchr(p, '=');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        if (!eq || eq >= p + len || n == 10 || (size_t)(eq - p) >= 32) return 0;
        memset(&rows[n], 0, sizeof rows[n]);
        memcpy(rows[n].name, p, (size_t)(eq - p));
        for (const char *v = eq + 1; v < p + len;) {
            const char *bar = memchr(v, '|', (size_t)(p + len - v));
            size_t vl = bar ? (size_t)(bar - v) : (size_t)(p + len - v);
            if (rows[n].count == 16 || vl >= 32) return 0;
            memcpy(rows[n].value[rows[n].count++], v, vl);
            v += vl + (bar ? 1 : 0);
        }
        total *= rows[n].count;
        if (total > 0xFFFF || rows[n].count < 1) return 0;
        n++;
        p += len;
        if (*p == ';') p++;
    }
    qsort(rows, (size_t)n, sizeof rows[0], space_cmp);   /* name is the first member */
    out->n = n;
    int stride = 1;
    for (int i = n - 1; i >= 0; i--) {
        memcpy(out->name[i], rows[i].name, 32);
        out->count[i] = rows[i].count;
        memcpy(out->value[i], rows[i].value, sizeof rows[i].value);
        out->stride[i] = stride;
        stride *= rows[i].count;
    }
    return total;
}
