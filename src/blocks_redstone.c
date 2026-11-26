/* blocks_redstone.c - redstone components and mechanisms: wire, repeaters, comparators, torches, levers, buttons,
 * pressure plates, tripwire, daylight detectors, lamps, TNT, note block, pistons, rails, dispenser/dropper,
 * hopper, observer, command blocks.
 * Ported from net.minecraft.block.* (1.12.2) and the BlockModelShapes state mappers. */
#include "blocks_internal.h"
#include "mods.h"   /* Forge's NoteBlockEvent.Play (mods agent) */
#include "dispense.h"
#include "events.h"
#include "player.h"
#include "tile_tick.h"
#include "entity_internal.h"
#include "stats.h"
#include "ultrafps.h"   /* Turbo Redstone */
#include <stdlib.h>
#include <string.h>

/* Items.* ids (Item.registerItems) */
enum { ITEM_NONE = -1, ITEM_FLINT_AND_STEEL = 259, ITEM_STRING = 287, ITEM_REDSTONE = 331, ITEM_REPEATER = 356,
       ITEM_FIRE_CHARGE = 385, ITEM_COMPARATOR = 404 };
enum { ID_END_GATEWAY_ = 209, ID_STAINED_GLASS_ = 95, ID_ACTIVATOR_RAIL = 157, ID_GOLDEN_RAIL = 27, ID_DETECTOR_RAIL = 28,
       ID_DISPENSER = 23, ID_DROPPER = 158, ID_NOTEBLOCK = 25, ID_COMMAND_BLOCK = 137, ID_REPEATING_COMMAND_BLOCK = 210,
       ID_CHAIN_COMMAND_BLOCK = 211, ID_LIGHT_WEIGHTED_PLATE = 147, ID_HEAVY_WEIGHTED_PLATE = 148,
       ID_STONE_PRESSURE_PLATE = 70, ID_WOODEN_PRESSURE_PLATE = 72, ID_ENCHANTING_TABLE_ = 116, ID_ENDER_CHEST_ = 130,
       ID_MOB_SPAWNER_ = 52, ID_STRUCTURE_BLOCK_ = 255, ID_END_PORTAL_ = 119 };

/* ------------------------------------------------------------------ local properties */
static const char *const V_BOOL_[] = {"false", "true"};
static const char *const V_TORCH_FACING[] = {"up", "north", "south", "west", "east"};
static const char *const V_HOPPER_FACING[] = {"down", "north", "south", "west", "east"};
static const char *const V_CMP_MODE[] = {"compare", "subtract"};
static const char *const V_LEVER_FACING[] = {"down_x", "east", "west", "south", "north", "up_z", "up_x", "down_z"};
static const char *const V_PISTON_TYPE[] = {"normal", "sticky"};
static const Property PROP_TORCH_FACING = {"facing", 5, V_TORCH_FACING};   /* index = Facing - 1 */
static const Property PROP_HOPPER_FACING = {"facing", 5, V_HOPPER_FACING}; /* down, then Facing - 1 */
static const Property PROP_CMP_MODE = {"mode", 2, V_CMP_MODE};
static const Property PROP_LEVER_FACING = {"facing", 8, V_LEVER_FACING};
static const Property PROP_PISTON_TYPE = {"type", 2, V_PISTON_TYPE};
static const Property PROP_CONDITIONAL = {"conditional", 2, V_BOOL_};
static const Property *const IGNORE_POWER[] = {&PROP_POWER15, NULL};
static const Property *const IGNORE_TRIGGERED[] = {&PROP_TRIGGERED, NULL};
static const Property *const IGNORE_ENABLED[] = {&PROP_ENABLED, NULL};
static const Property *const IGNORE_EXPLODE[] = {&PROP_EXPLODE, NULL};
static const Property *const IGNORE_TRIPWIRE[] = {&PROP_DISARMED, &PROP_POWERED, NULL};

/* ------------------------------------------------------------------ helpers */
static int item_none(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ITEM_NONE; }
static void no_random_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) { UNUSED(b, w, x, y, z, s, r); }

static int can_provide_power(BState s) { const Block *b = bs_block(s); return b->cls->can_provide_power(b, s); }
static int is_top_solid(BState s) { const Block *b = bs_block(s); return b->cls->is_top_solid(b, s); }
static FaceShape face_shape_at(World *w, int x, int y, int z, Facing side) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->face_shape(b, s, w, x, y, z, side);
}
static int has_comparator_output(BState s) { const Block *b = bs_block(s); return b->cls->has_comparator_output(b, s); }
static int comparator_output_at(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    int v = b->cls->comparator_output(b, s, w, x, y, z);
    return v < 0 ? 0 : v;
}
static Facing get_hf(BState s) { return hf_to_face(bs_get(s, &PROP_HFACING)); }
static int axis_of(Facing f) { return f <= FACE_UP ? 1 : f <= FACE_SOUTH ? 2 : 0; } /* 0=x 1=y 2=z */
static Facing placer_facing(Entity *placer) { return placer ? entity_horizontal_facing(placer) : FACE_NORTH; }
static int player_allow_edit(Entity *p) { return !p || !p->player || p->player->allow_edit; }
static void set_air(World *w, int x, int y, int z) { world_set_state(w, x, y, z, BS_AIR, SET_DEFAULT); }
static void drop_and_remove(const Block *b, World *w, int x, int y, int z, BState s) {
    block_drop_as_item(b, w, x, y, z, s, 0);
    set_air(w, x, y, z);
}
static void notify_at(World *w, int x, int y, int z, const Block *b) { world_notify_neighbors(w, x, y, z, b, 0); }
static void notify_around(World *w, int x, int y, int z, const Block *b) {
    for (int f = 0; f < 6; f++) notify_at(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], b);
}
/* World.notifyNeighborsOfStateExcept */
static void notify_except(World *w, int x, int y, int z, const Block *b, Facing skip) {
    static const Facing order[6] = {FACE_WEST, FACE_EAST, FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH};
    for (int i = 0; i < 6; i++) {
        Facing f = order[i];
        if (f != skip) world_neighbor_changed(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], b, x, y, z);
    }
}
static void play_at(World *w, Entity *except, int x, int y, int z, const char *sound, float vol, float pitch) {
    world_play_sound(w, except, x + 0.5, y + 0.5, z + 0.5, sound, SC_BLOCKS, vol, pitch);
}
/* Block.isExceptBlockForAttachWithPiston */
static int except_attach_piston(const Block *b) {
    return block_is_exception_for_attaching(b) || b->id == ID_PISTON || b->id == ID_STICKY_PISTON || b->id == ID_PISTON_HEAD;
}
/* Block.canPlaceBlockAt default */
static int mat_replaceable_at(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y, z))->replaceable; }
/* WorldServer.isBlockTickPending: only an entry of the batch tickUpdates is running that has not ticked yet (an entry
 * due on a later tick is not "pending"; updateBlockTick then finds it and adds nothing). Block.isEqualTo (powered /
 * unpowered diodes, lit / unlit torches) is applied by world.c. */
static int tick_pending(World *w, int x, int y, int z, const Block *b) { return world_is_block_tick_pending(w, x, y, z, b); }
/* WorldServer.updateBlockTick: entries equal by Block.isEqualTo are not added twice (world.c) */
static void schedule(World *w, int x, int y, int z, const Block *b, int delay, int priority) {
    world_schedule_update(w, x, y, z, b, delay, priority);
}
static int is_wire(BState s) { return BS_ID(s) == ID_REDSTONE_WIRE; }
static int is_repeater(BState s) { return BS_ID(s) == ID_UNPOWERED_REPEATER || BS_ID(s) == ID_POWERED_REPEATER; }
static int is_comparator_state(BState s) { return BS_ID(s) == ID_UNPOWERED_COMPARATOR || BS_ID(s) == ID_POWERED_COMPARATOR; }
static int is_diode(BState s) { return is_repeater(s) || is_comparator_state(s); } /* BlockRedstoneDiode.isDiode */

/* ================================================================== BlockRedstoneWire */
enum { ATTACH_UP = 0, ATTACH_SIDE = 1, ATTACH_NONE = 2 };
static SC_THREAD_LOCAL int wire_can_provide = 1;   /* BlockRedstoneWire.canProvidePower (instance field), per thread */

static int wire_can_connect_to(BState s, int facing) { /* facing -1 = null */
    int id = BS_ID(s);
    if (id == ID_REDSTONE_WIRE) return 1;
    if (is_repeater(s)) {
        Facing f = get_hf(s);
        return (int)f == facing || (int)FACE_OPPOSITE[f] == facing;
    }
    if (id == ID_OBSERVER) return facing == bs_get(s, &PROP_FACING);
    return can_provide_power(s) && facing >= 0;
}
static int wire_can_connect_up(BState s) { return wire_can_connect_to(s, -1); }

static int wire_attach(World *w, int x, int y, int z, Facing f) {
    int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
    BState ns = world_get_state(w, nx, y, nz);
    if (wire_can_connect_to(ns, (int)f) || (!blk_is_normal_cube(ns) && wire_can_connect_up(world_get_state(w, nx, y - 1, nz))))
        return ATTACH_SIDE;
    if (!blk_is_normal_cube(world_get_state(w, x, y + 1, z))) {
        int solid = is_top_solid(ns) || BS_ID(ns) == ID_GLOWSTONE;
        if (solid && wire_can_connect_up(world_get_state(w, nx, y + 1, nz)))
            return blk_is_block_normal_cube(ns) ? ATTACH_UP : ATTACH_SIDE;
    }
    return ATTACH_NONE;
}
static BState wire_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b);
    s = bs_with(s, &PROP_WIRE_W, wire_attach(w, x, y, z, FACE_WEST));
    s = bs_with(s, &PROP_WIRE_E, wire_attach(w, x, y, z, FACE_EAST));
    s = bs_with(s, &PROP_WIRE_N, wire_attach(w, x, y, z, FACE_NORTH));
    s = bs_with(s, &PROP_WIRE_S, wire_attach(w, x, y, z, FACE_SOUTH));
    return s;
}
static AABB wire_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    s = wire_actual(b, s, w, x, y, z);
    int n = bs_get(s, &PROP_WIRE_N) != ATTACH_NONE, e = bs_get(s, &PROP_WIRE_E) != ATTACH_NONE;
    int so = bs_get(s, &PROP_WIRE_S) != ATTACH_NONE, we = bs_get(s, &PROP_WIRE_W) != ATTACH_NONE;
    int idx = 0;
    if (n || (so && !n && !e && !we)) idx |= 1 << 2;
    if (e || (we && !n && !e && !so)) idx |= 1 << 3;
    if (so || (n && !e && !so && !we)) idx |= 1 << 0;
    if (we || (e && !n && !so && !we)) idx |= 1 << 1; /* vanilla's "!bl" repeats the west check */
    double x0 = (idx & 2) ? 0.0 : 0.1875, x1 = (idx & 8) ? 1.0 : 0.8125;
    double z0 = (idx & 4) ? 0.0 : 0.1875, z1 = (idx & 1) ? 1.0 : 0.8125;
    return aabb(x0, 0.0, z0, x1, 0.0625, z1);
}
static int wire_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    BState d = world_get_state(w, x, y - 1, z);
    return is_top_solid(d) || BS_ID(d) == ID_GLOWSTONE;
}

/* blocksNeedingUpdate: a java.util.HashSet<BlockPos>. It never holds more than 7 entries, so its table stays at
 * 16 buckets; iteration is bucket order, insertion order within a bucket. */
typedef struct { int x, y, z; } IPos;
static SC_THREAD_LOCAL IPos wire_upd[8];   /* per thread, as wire_can_provide */
static SC_THREAD_LOCAL int wire_upd_n;
static void wire_upd_add(int x, int y, int z) {
    for (int i = 0; i < wire_upd_n; i++)
        if (wire_upd[i].x == x && wire_upd[i].y == y && wire_upd[i].z == z) return;
    if (wire_upd_n < 8) { wire_upd[wire_upd_n].x = x; wire_upd[wire_upd_n].y = y; wire_upd[wire_upd_n].z = z; wire_upd_n++; }
}
static int java_pos_bucket(IPos p) {
    uint32_t h = ((uint32_t)p.y + (uint32_t)p.z * 31u) * 31u + (uint32_t)p.x;
    h ^= h >> 16;
    return (int)(h & 15u);
}
static int wire_max_strength(World *w, int x, int y, int z, int n) {
    BState s = world_get_state(w, x, y, z);
    if (!is_wire(s)) return n;
    int p = bs_get(s, &PROP_POWER15);
    return p > n ? p : n;
}
static BState wire_calculate(const Block *b, World *w, int x, int y, int z, int sx, int sy, int sz, BState s) {
    UNUSED(b);
    BState orig = s;
    int old = bs_get(orig, &PROP_POWER15);
    int n2 = wire_max_strength(w, sx, sy, sz, 0);
    wire_can_provide = 0;
    int n3 = world_get_indirect_power(w, x, y, z);
    wire_can_provide = 1;
    if (n3 > 0 && n3 > n2 - 1) n2 = n3;
    int n4 = 0;
    static const Facing hz[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[hz[i]], nz = z + FACE_DZ[hz[i]];
        int other = nx != sx || nz != sz;
        if (other) n4 = wire_max_strength(w, nx, y, nz, n4);
        if (blk_is_normal_cube(world_get_state(w, nx, y, nz)) && !blk_is_normal_cube(world_get_state(w, x, y + 1, z))) {
            if (!other || y < sy) continue;
            n4 = wire_max_strength(w, nx, y + 1, nz, n4);
            continue;
        }
        if (blk_is_normal_cube(world_get_state(w, nx, y, nz)) || !other || y > sy) continue;
        n4 = wire_max_strength(w, nx, y - 1, nz, n4);
    }
    n2 = n4 > n2 ? n4 - 1 : (n2 > 0 ? n2 - 1 : 0);
    if (n3 > n2 - 1) n2 = n3;
    if (old != n2) {
        s = bs_with(s, &PROP_POWER15, n2);
        if (world_get_state(w, x, y, z) == orig) world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT);
        wire_upd_add(x, y, z);
        for (int f = 0; f < 6; f++) wire_upd_add(x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
    }
    return s;
}
static BState wire_update_surrounding(const Block *b, World *w, int x, int y, int z, BState s) {
    s = wire_calculate(b, w, x, y, z, x, y, z, s);
    IPos list[8];
    int n = 0;
    for (int bucket = 0; bucket < 16; bucket++)
        for (int i = 0; i < wire_upd_n; i++)
            if (java_pos_bucket(wire_upd[i]) == bucket) list[n++] = wire_upd[i];
    wire_upd_n = 0;
    for (int i = 0; i < n; i++) notify_at(w, list[i].x, list[i].y, list[i].z, b);
    return s;
}
static void wire_notify_wire_neighbors(const Block *b, World *w, int x, int y, int z) {
    if (BS_ID(world_get_state(w, x, y, z)) != b->id) return;
    notify_at(w, x, y, z, b);
    notify_around(w, x, y, z, b);
}
static void wire_post_notify(const Block *b, World *w, int x, int y, int z) {
    static const Facing hz[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) wire_notify_wire_neighbors(b, w, x + FACE_DX[hz[i]], y, z + FACE_DZ[hz[i]]);
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[hz[i]], nz = z + FACE_DZ[hz[i]];
        if (blk_is_normal_cube(world_get_state(w, nx, y, nz))) wire_notify_wire_neighbors(b, w, nx, y + 1, nz);
        else wire_notify_wire_neighbors(b, w, nx, y - 1, nz);
    }
}
/* ---- UltraFPS "Turbo Redstone" (ultrafps.h; the integrated server only, off by default).
 *
 * Vanilla recomputes one wire at a time: a wire whose power changes lowers or raises itself by at most one level per
 * recomputation (BlockRedstoneWire.calculateCurrentChanges), sets its state and notifies the neighbours of itself and
 * of its six neighbours, and every wire among those recomputes in turn - a recursion as deep as the wire is long that
 * revisits each wire many times while power drains away (a 32 x 32 sheet switched off goes through tens of thousands
 * of recomputations, each a dozen block reads). Its result does not depend on that order: a wire's power at rest is
 * max(the power it receives from components and powered blocks, the highest power among the wires it connects to
 * minus 1), and since the step down is 1 that system has exactly one solution (the highest wire above its own input
 * would need a higher neighbour). So:
 *
 *   - a wire told of a change first checks whether its power already is that solution for its neighbourhood
 *     (wire_target); if so nothing happens - as in vanilla, where such a wire changes nothing and notifies nobody;
 *   - otherwise the whole connected wire network around it (every wire one block away horizontally, at its level or
 *     one up or down, transitively; at most TURBO_MAX wires, beyond which vanilla's recursion runs instead) is
 *     solved at once: each wire's own input read once, then the levels relaxed to the fixed point;
 *   - the wires whose power changed are set (flag 2, as vanilla's setBlockState(.., 2)), and then each changed wire
 *     and its six neighbours are notified once (World.notifyNeighborsOfStateChange, as vanilla does per change), in
 *     the network's discovery order; a wire of the network told of that finds itself at rest and stops there.
 *
 * What differs from vanilla is only the transient: the levels wires pass through on their way (each changed wire
 * goes straight to its final power), how many neighbour updates are sent and in what order. A component that reacts
 * to updates rather than to levels - an observer, a piston's update order, a repeater or comparator that schedules a
 * tick on an intermediate level, a BUD - can therefore behave differently; the levels wires come to rest at are
 * vanilla's. */
enum { TURBO_MAX = 8192 };
typedef struct { int x, y, z; } TPos;
typedef struct {
    TPos *pos;
    int *slot;            /* open addressing: index + 1, 0 = empty */
    int n, cap, slots;
} TurboNet;

static unsigned turbo_hash(int x, int y, int z) {
    return ((unsigned)x * 73856093u) ^ ((unsigned)y * 19349663u) ^ ((unsigned)z * 83492791u);
}
static int turbo_find(const TurboNet *t, int x, int y, int z) {
    for (unsigned h = turbo_hash(x, y, z) & (unsigned)(t->slots - 1);; h = (h + 1) & (unsigned)(t->slots - 1)) {
        int i = t->slot[h] - 1;
        if (i < 0) return -1;
        if (t->pos[i].x == x && t->pos[i].y == y && t->pos[i].z == z) return i;
    }
}
static int turbo_add(TurboNet *t, int x, int y, int z) {   /* the index, new or old; -1 when the network is full */
    unsigned h = turbo_hash(x, y, z) & (unsigned)(t->slots - 1);
    for (;; h = (h + 1) & (unsigned)(t->slots - 1)) {
        int i = t->slot[h] - 1;
        if (i < 0) break;
        if (t->pos[i].x == x && t->pos[i].y == y && t->pos[i].z == z) return i;
    }
    if (t->n >= t->cap) return -1;
    t->pos[t->n] = (TPos){x, y, z};
    t->slot[h] = ++t->n;
    return t->n - 1;
}

/* The wires a wire at x, y, z takes power from: calculateCurrentChanges' reads with the wire itself as the source
 * (as updateSurroundingRedstone calls it) - beside it, and one up over a full block when the block above the wire
 * is not one, or one down past a block that is not a full block. */
static int wire_reads(World *w, int x, int y, int z, TPos out[4]) {
    static const Facing hz[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    int n = 0, above_normal = -1;
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[hz[i]], nz = z + FACE_DZ[hz[i]];
        BState ns = world_get_state(w, nx, y, nz);
        if (is_wire(ns)) out[n++] = (TPos){nx, y, nz};   /* and then, as vanilla, below it too: no full block */
        if (blk_is_normal_cube(ns)) {
            if (above_normal < 0) above_normal = blk_is_normal_cube(world_get_state(w, x, y + 1, z));
            if (!above_normal && is_wire(world_get_state(w, nx, y + 1, nz))) out[n++] = (TPos){nx, y + 1, nz};
        } else if (is_wire(world_get_state(w, nx, y - 1, nz))) {
            out[n++] = (TPos){nx, y - 1, nz};
        }
    }
    return n;
}
/* the power a wire receives from everything but wires (canProvidePower false, as calculateCurrentChanges reads it) */
static int wire_input(World *w, int x, int y, int z) {
    wire_can_provide = 0;
    int p = world_get_indirect_power(w, x, y, z);
    wire_can_provide = 1;
    return p;
}
/* the power the wire at x, y, z has at rest, given its neighbours' present levels */
static int wire_target(World *w, int x, int y, int z) {
    int t = wire_input(w, x, y, z);
    TPos r[4];
    int n = wire_reads(w, x, y, z, r);
    for (int i = 0; i < n; i++) {
        int p = bs_get(world_get_state(w, r[i].x, r[i].y, r[i].z), &PROP_POWER15) - 1;
        if (p > t) t = p;
    }
    return t;
}

/* the network solve; 0 when it is larger than TURBO_MAX (the caller then runs vanilla's update) */
static int wire_turbo_network(const Block *b, World *w, int x0, int y0, int z0) {
    TurboNet t;
    t.cap = TURBO_MAX;
    t.slots = 2 * TURBO_MAX;
    t.n = 0;
    t.pos = xmalloc(sizeof(TPos) * (size_t)t.cap);
    t.slot = xcalloc((size_t)t.slots, sizeof(int));
    int ok = 1;
    turbo_add(&t, x0, y0, z0);
    static const Facing hz[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < t.n && ok; i++) {   /* breadth first: every wire that can connect, whatever blocks it */
        TPos p = t.pos[i];
        for (int d = 0; d < 4 && ok; d++)
            for (int dy = -1; dy <= 1; dy++) {
                int nx = p.x + FACE_DX[hz[d]], ny = p.y + dy, nz = p.z + FACE_DZ[hz[d]];
                if (ny < 0 || ny > 255 || !is_wire(world_get_state(w, nx, ny, nz))) continue;
                if (turbo_add(&t, nx, ny, nz) < 0) { ok = 0; break; }
            }
    }
    if (!ok) { free(t.pos); free(t.slot); return 0; }
    int n = t.n;
    int *in = xmalloc(sizeof(int) * (size_t)n * 7);
    int *old = in + n, *lvl = in + 2 * n, *rd = in + 3 * n;   /* rd: four reads a wire, -1 none */
    for (int i = 0; i < n; i++) {
        TPos p = t.pos[i];
        old[i] = bs_get(world_get_state(w, p.x, p.y, p.z), &PROP_POWER15);
        lvl[i] = in[i] = wire_input(w, p.x, p.y, p.z);
        TPos r[4];
        int k = wire_reads(w, p.x, p.y, p.z, r);
        for (int j = 0; j < 4; j++) rd[i * 4 + j] = j < k ? turbo_find(&t, r[j].x, r[j].y, r[j].z) : -1;
    }
    /* from every wire's own input upwards to the least (and only) fixed point: each round carries power at least one
     * wire further along every path, and a path is at most 15 levels long */
    for (int changed = 1, round = 0; changed && round < 64; round++) {
        changed = 0;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < 4; j++) {
                int k = rd[i * 4 + j];
                if (k >= 0 && lvl[k] - 1 > lvl[i]) { lvl[i] = lvl[k] - 1; changed = 1; }
            }
    }
    /* the changed wires, set; then each one and its six neighbours notified once */
    TurboNet u;
    u.cap = 7 * n;
    u.slots = 1;
    while (u.slots < 2 * u.cap) u.slots <<= 1;
    u.n = 0;
    u.pos = xmalloc(sizeof(TPos) * (size_t)u.cap);
    u.slot = xcalloc((size_t)u.slots, sizeof(int));
    for (int i = 0; i < n; i++) {
        if (lvl[i] == old[i]) continue;
        TPos p = t.pos[i];
        BState cur = world_get_state(w, p.x, p.y, p.z);
        if (!is_wire(cur)) continue;
        world_set_state(w, p.x, p.y, p.z, bs_with(cur, &PROP_POWER15, lvl[i]), SET_SEND_TO_CLIENT);
        turbo_add(&u, p.x, p.y, p.z);
        for (int f = 0; f < 6; f++) turbo_add(&u, p.x + FACE_DX[f], p.y + FACE_DY[f], p.z + FACE_DZ[f]);
    }
    free(in);
    free(t.pos);
    free(t.slot);
    for (int i = 0; i < u.n; i++) notify_at(w, u.pos[i].x, u.pos[i].y, u.pos[i].z, b);
    free(u.pos);
    free(u.slot);
    return 1;
}

/* updateSurroundingRedstone under Turbo Redstone: nothing when the wire is at rest, else the network's solve */
static void wire_turbo_update(const Block *b, World *w, int x, int y, int z, BState s) {
    BState cur = world_get_state(w, x, y, z);
    if (!is_wire(cur)) return;
    if (wire_target(w, x, y, z) == bs_get(cur, &PROP_POWER15)) return;
    if (!wire_turbo_network(b, w, x, y, z)) wire_update_surrounding(b, w, x, y, z, s);
}
static int wire_turbo(World *w) { return !w->is_remote && ultra_sim_turbo_wire(); }

static void wire_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (w->is_remote) return;
    if (wire_turbo(w)) wire_turbo_update(b, w, x, y, z, s);
    else wire_update_surrounding(b, w, x, y, z, s);
    notify_at(w, x, y + 1, z, b);
    notify_at(w, x, y - 1, z, b);
    wire_post_notify(b, w, x, y, z);
}
static void wire_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (w->is_remote) return;
    notify_around(w, x, y, z, b);
    /* Turbo Redstone: the wire is gone, so there is nothing of its own to recompute; the wires it fed hear of it
     * from the notifications around it and solve their network */
    if (!wire_turbo(w)) wire_update_surrounding(b, w, x, y, z, s);
    wire_post_notify(b, w, x, y, z);
}
static void wire_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (w->is_remote) return;
    if (!wire_can_place(b, w, x, y, z)) drop_and_remove(b, w, x, y, z, s);
    else if (wire_turbo(w)) wire_turbo_update(b, w, x, y, z, s);
    else wire_update_surrounding(b, w, x, y, z, s);
}
static int wire_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ITEM_REDSTONE; }
static int wire_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ITEM_REDSTONE; }
static int wire_power_source_at(World *w, int x, int y, int z, Facing f) {
    int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
    BState ns = world_get_state(w, nx, y, nz);
    int normal = blk_is_normal_cube(ns);
    int up_normal = blk_is_normal_cube(world_get_state(w, x, y + 1, z));
    if (!up_normal && normal && wire_can_connect_up(world_get_state(w, nx, y + 1, nz))) return 1;
    if (wire_can_connect_to(ns, (int)f)) return 1;
    if (BS_ID(ns) == ID_POWERED_REPEATER && get_hf(ns) == f) return 1;
    return !normal && wire_can_connect_up(world_get_state(w, nx, y - 1, nz));
}
static int wire_weak(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b);
    if (!wire_can_provide) return 0;
    int n = bs_get(s, &PROP_POWER15);
    if (n == 0) return 0;
    if (side == FACE_UP) return n;
    int set = 0;
    static const Facing hz[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) if (wire_power_source_at(w, x, y, z, hz[i])) set |= 1 << hz[i];
    if (axis_of(side) != 1 && set == 0) return n;
    if ((set & (1 << side)) && !(set & (1 << facing_rotate_y_ccw(side))) && !(set & (1 << facing_rotate_y(side)))) return n;
    return 0;
}
static int wire_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (!wire_can_provide) return 0;
    return wire_weak(b, s, w, x, y, z, side);
}
static int wire_provides(const Block *b, BState s) { UNUSED(b, s); return wire_can_provide; }
static void wire_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b);
    int n = bs_get(s, &PROP_POWER15);
    if (n == 0) return;
    double px = x + 0.5 + ((double)jr_next_float(r) - 0.5) * 0.2;
    double py = (double)((float)y + 0.0625f);
    double pz = z + 0.5 + ((double)jr_next_float(r) - 0.5) * 0.2;
    float f = (float)n / 15.0f;
    float f2 = f * 0.6f + 0.4f;
    float f3 = f * f * 0.7f - 0.5f; if (f3 < 0.0f) f3 = 0.0f;
    float f4 = f * f * 0.6f - 0.7f; if (f4 < 0.0f) f4 = 0.0f;
    world_spawn_particle(w, PT_REDSTONE, px, py, pz, (double)f2, (double)f3, (double)f4, 0);
}
static BState wire_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_POWER15, meta & 15); }
static int wire_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_POWER15); }
static int wire_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, IGNORE_POWER, variant, vlen);
    return 1;
}

static const BlockClass REDSTONE_WIRE = {
    .java_name = "BlockRedstoneWire",
    .state_from_meta = wire_from_meta,
    .meta_from_state = wire_meta,
    .actual_state = wire_actual,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = wire_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .model_location = wire_model,
    .can_place_at = wire_can_place,
    .on_block_added = wire_added,
    .break_block = wire_break,
    .neighbor_changed = wire_neighbor,
    .random_display_tick = wire_display,
    .weak_power = wire_weak,
    .strong_power = wire_strong,
    .can_provide_power = wire_provides,
    .item_dropped = wire_item,
    .pick_item = wire_pick,
};

/* ================================================================== BlockRedstoneDiode (repeater / comparator)
 * b->data_int = isRepeaterPowered */
static int diode_is_comparator(const Block *b) { return b->id == ID_UNPOWERED_COMPARATOR || b->id == ID_POWERED_COMPARATOR; }
static BState diode_powered_state(const Block *b, BState s) {
    return BS_MAKE(diode_is_comparator(b) ? ID_POWERED_COMPARATOR : ID_POWERED_REPEATER, BS_INDEX(s));
}
static BState diode_unpowered_state(const Block *b, BState s) {
    return BS_MAKE(diode_is_comparator(b) ? ID_UNPOWERED_COMPARATOR : ID_UNPOWERED_REPEATER, BS_INDEX(s));
}
static int diode_delay(const Block *b, BState s) {
    return diode_is_comparator(b) ? 2 : (bs_get(s, &PROP_DELAY) + 1) * 2;
}

/* Tile-entity NBT fields (tileentity.c keeps tile entities as compounds in Chunk.tile_entities_nbt, so these are
 * written to the save exactly like TileEntity.writeToNBT would). */
static int tile_int_field(World *w, int x, int y, int z, const char *name, int def) {
    Nbt *t = tile_get(w, x, y, z);
    return t && nbt_get(t, name) ? (int)nbt_int(t, name, def) : def;
}
static void tile_set_int_field(World *w, int x, int y, int z, int tag_type, const char *name, int v) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;
    if (nbt_get(t, name) && nbt_int(t, name, 0) == v) return;
    nbt_set_int(t, tag_type, name, v);
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;   /* TileEntity.markDirty */
}
/* findItemFrame's getEntitiesWithinAABB(EntityItemFrame.class, box, frame facing the comparator's way): item frames only,
 * so no other entity in the block space can crowd one out */
static int item_frame_facing(Entity *e, void *ctx) {
    return entity_is_type(e, "item_frame") && entity_get_int(e, "hanging.facing", -1) == *(const int *)ctx;
}
/* TileEntityComparator.outputSignal, NBT "OutputSignal" (int). A missing tile entity reads as 0. */
static int cmp_get(World *w, int x, int y, int z) { return tile_int_field(w, x, y, z, "OutputSignal", 0); }
static void cmp_set(World *w, int x, int y, int z, int signal) { tile_set_int_field(w, x, y, z, TAG_INT, "OutputSignal", signal); }
/* BlockRedstoneComparator.breakBlock: world.removeTileEntity before notifyNeighbors, so a neighbour that asks the new
 * block for its output in that notify reads 0 (a fresh TileEntityComparator), not the old signal */
static void cmp_remove(World *w, int x, int y, int z) { tile_remove(w, x, y, z); }

static int diode_is_powered(const Block *b, BState s) {
    if (diode_is_comparator(b)) return b->data_int || bs_get(s, &PROP_POWERED) == 1;
    return b->data_int;
}
static int diode_alternate_input(const Block *b, BState s) {
    return diode_is_comparator(b) ? can_provide_power(s) : is_diode(s);
}
static int diode_power_on_side(const Block *b, World *w, int x, int y, int z, Facing f) {
    BState s = world_get_state(w, x, y, z);
    if (!diode_alternate_input(b, s)) return 0;
    if (BS_ID(s) == ID_REDSTONE_BLOCK) return 15;
    if (is_wire(s)) return bs_get(s, &PROP_POWER15);
    return world_get_strong_power(w, x, y, z, f);
}
static int diode_power_on_sides(const Block *b, World *w, int x, int y, int z, BState s) {
    Facing f = get_hf(s), r = facing_rotate_y(f), l = facing_rotate_y_ccw(f);
    int a = diode_power_on_side(b, w, x + FACE_DX[r], y, z + FACE_DZ[r], r);
    int c = diode_power_on_side(b, w, x + FACE_DX[l], y, z + FACE_DZ[l], l);
    return a > c ? a : c;
}
static int diode_locked(const Block *b, World *w, int x, int y, int z, BState s) {
    return diode_is_comparator(b) ? 0 : diode_power_on_sides(b, w, x, y, z, s) > 0;
}
static int diode_base_input(World *w, int x, int y, int z, BState s) {
    Facing f = get_hf(s);
    int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
    int n = world_get_redstone_power(w, nx, y, nz, f);
    if (n >= 15) return n;
    BState ns = world_get_state(w, nx, y, nz);
    int wp = is_wire(ns) ? bs_get(ns, &PROP_POWER15) : 0;
    return n > wp ? n : wp;
}
static int diode_input(const Block *b, World *w, int x, int y, int z, BState s) {
    int n = diode_base_input(w, x, y, z, s);
    if (!diode_is_comparator(b)) return n;
    Facing f = get_hf(s);
    int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
    BState ns = world_get_state(w, nx, y, nz);
    if (has_comparator_output(ns)) {
        n = comparator_output_at(w, nx, y, nz);
    } else if (n < 15 && blk_is_normal_cube(ns)) {
        nx += FACE_DX[f]; nz += FACE_DZ[f];
        ns = world_get_state(w, nx, y, nz);
        if (has_comparator_output(ns)) n = comparator_output_at(w, nx, y, nz);
        else if (blk_material(ns) == &MAT_AIR) {
            /* BlockRedstoneComparator.findItemFrame: exactly one item frame in that block space facing the same way;
             * EntityItemFrame.getAnalogOutput = empty ? 0 : rotation % 8 + 1 */
            Entity *list[2];
            int facing = (int)f;
            int found = world_entities_in_aabb(w, NULL, aabb(nx, y, nz, nx + 1, y + 1, nz + 1), item_frame_facing, &facing, list, 2);
            if (found == 1)
                n = stack_empty(entity_display_item(list[0])) ? 0 : entity_get_int(list[0], "item_frame.rotation", 0) % 8 + 1;
        }
    }
    return n;
}
static int diode_should_be_powered(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!diode_is_comparator(b)) return diode_input(b, w, x, y, z, s) > 0;
    int n = diode_input(b, w, x, y, z, s);
    if (n >= 15) return 1;
    if (n == 0) return 0;
    int n2 = diode_power_on_sides(b, w, x, y, z, s);
    if (n2 == 0) return 1;
    return n >= n2;
}
static int comparator_calc_output(const Block *b, World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_CMP_MODE) == 1) {
        int v = diode_input(b, w, x, y, z, s) - diode_power_on_sides(b, w, x, y, z, s);
        return v > 0 ? v : 0;
    }
    return diode_input(b, w, x, y, z, s);
}
static int diode_facing_towards_diode(World *w, int x, int y, int z, BState s) {
    Facing f = FACE_OPPOSITE[get_hf(s)];
    BState ns = world_get_state(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    if (is_diode(ns)) return get_hf(ns) != f;
    return 0;
}
static void diode_notify_neighbors(const Block *b, World *w, int x, int y, int z, BState s) {
    Facing f = get_hf(s), o = FACE_OPPOSITE[f];
    int nx = x + FACE_DX[o], nz = z + FACE_DZ[o];
    world_neighbor_changed(w, nx, y, nz, b, x, y, z);
    notify_except(w, nx, y, nz, b, f);
}
static void comparator_state_change(const Block *b, World *w, int x, int y, int z, BState s) {
    int n = comparator_calc_output(b, w, x, y, z, s);
    int old = 0;
    old = cmp_get(w, x, y, z);
    cmp_set(w, x, y, z, n);
    if (old != n || bs_get(s, &PROP_CMP_MODE) == 0) {
        int should = diode_should_be_powered(b, w, x, y, z, s);
        int is = diode_is_powered(b, s);
        if (is && !should) world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 0), SET_SEND_TO_CLIENT);
        else if (!is && should) world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 1), SET_SEND_TO_CLIENT);
        diode_notify_neighbors(b, w, x, y, z, s);
    }
}
static void diode_update_state(const Block *b, World *w, int x, int y, int z, BState s) {
    if (diode_is_comparator(b)) {
        if (tick_pending(w, x, y, z, b)) return;
        int n2 = comparator_calc_output(b, w, x, y, z, s);
        int n = cmp_get(w, x, y, z);
        if (n2 != n || diode_is_powered(b, s) != diode_should_be_powered(b, w, x, y, z, s))
            schedule(w, x, y, z, b, 2, diode_facing_towards_diode(w, x, y, z, s) ? -1 : 0);
        return;
    }
    if (diode_locked(b, w, x, y, z, s)) return;
    int should = diode_should_be_powered(b, w, x, y, z, s);
    if (b->data_int != should && !tick_pending(w, x, y, z, b)) {
        int prio = -1;
        if (diode_facing_towards_diode(w, x, y, z, s)) prio = -3;
        else if (b->data_int) prio = -2;
        schedule(w, x, y, z, b, diode_delay(b, s), prio);
    }
}
static void diode_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (diode_is_comparator(b)) {
        if (b->data_int) world_set_state(w, x, y, z, bs_with(diode_unpowered_state(b, s), &PROP_POWERED, 1), SET_NO_RERENDER);
        comparator_state_change(b, w, x, y, z, s);
        return;
    }
    if (diode_locked(b, w, x, y, z, s)) return;
    int should = diode_should_be_powered(b, w, x, y, z, s);
    if (b->data_int && !should) {
        world_set_state(w, x, y, z, diode_unpowered_state(b, s), SET_SEND_TO_CLIENT);
    } else if (!b->data_int) {
        world_set_state(w, x, y, z, diode_powered_state(b, s), SET_SEND_TO_CLIENT);
        if (!should) {
            BState p = diode_powered_state(b, s);
            schedule(w, x, y, z, bs_block(p), diode_delay(b, s), -1);
        }
    }
}
static AABB diode_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0, 0, 0, 1, 0.125, 1); }
static int diode_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    return is_top_solid(world_get_state(w, x, y - 1, z)) && mat_replaceable_at(w, x, y, z);
}
static int diode_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(b, s, w, x, y, z); return axis_of(side) != 1; }
static int diode_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (!diode_is_powered(b, s)) return 0;
    if (get_hf(s) != side) return 0;
    return diode_is_comparator(b) ? cmp_get(w, x, y, z) : 15;
}
static void diode_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (is_top_solid(world_get_state(w, x, y - 1, z))) { diode_update_state(b, w, x, y, z, s); return; }
    drop_and_remove(b, w, x, y, z, s);
    notify_around(w, x, y, z, b);
}
static BState diode_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, face, hx, hy, hz, meta);
    BState s = bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_OPPOSITE[placer_facing(placer)]));
    if (diode_is_comparator(b)) s = bs_with(bs_with(s, &PROP_POWERED, 0), &PROP_CMP_MODE, 0);
    return s;
}
static void diode_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(placer, st);
    if (diode_should_be_powered(b, w, x, y, z, s)) world_schedule_update(w, x, y, z, b, 1, 0);
}
static void diode_added(const Block *b, World *w, int x, int y, int z, BState s) {
    diode_notify_neighbors(b, w, x, y, z, s);
    if (diode_is_comparator(b)) cmp_set(w, x, y, z, 0);   /* setTileEntity(new TileEntityComparator()) */
}
static void diode_player_destroy(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    if (b->data_int) notify_around(w, x, y, z, b);
}
static void diode_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (diode_is_comparator(b)) cmp_remove(w, x, y, z);
    diode_notify_neighbors(b, w, x, y, z, s);
}
static FaceShape diode_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, s, w, x, y, z);
    return side == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}

/* ---- BlockRedstoneRepeater */
static BState repeater_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    return bs_with(s, &PROP_LOCKED, diode_locked(b, w, x, y, z, s));
}
static int repeater_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(b, hand, face, hx, hy, hz);
    if (!player_allow_edit(player)) return 0;
    world_set_state(w, x, y, z, bs_cycle(s, &PROP_DELAY), SET_DEFAULT);
    return 1;
}
static int repeater_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ITEM_REPEATER; }
static int repeater_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ITEM_REPEATER; }
static void repeater_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (!b->data_int) return;
    Facing f = get_hf(s);
    double px = (double)((float)x + 0.5f) + (double)(jr_next_float(r) - 0.5f) * 0.2;
    double py = (double)((float)y + 0.4f) + (double)(jr_next_float(r) - 0.5f) * 0.2;
    double pz = (double)((float)z + 0.5f) + (double)(jr_next_float(r) - 0.5f) * 0.2;
    float k = -5.0f;
    if (jr_next_bool(r)) k = (float)((bs_get(s, &PROP_DELAY) + 1) * 2 - 1);
    k /= 16.0f;
    double dx = (double)(k * (float)FACE_DX[f]), dz = (double)(k * (float)FACE_DZ[f]);
    world_spawn_particle(w, PT_REDSTONE, px + dx, py, pz + dz, 0, 0, 0, 0);
}
static BState repeater_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta));
    return bs_with(bs_with(s, &PROP_LOCKED, 0), &PROP_DELAY, (meta >> 2) & 3);
}
static int repeater_meta(const Block *b, BState s) { UNUSED(b); return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) | (bs_get(s, &PROP_DELAY) << 2); }

static const BlockClass REPEATER = {
    .java_name = "BlockRedstoneRepeater",
    .state_from_meta = repeater_from_meta,
    .meta_from_state = repeater_meta,
    .actual_state = repeater_actual,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = diode_bb,
    .should_side_render = diode_side,
    .face_shape = diode_face_shape,
    .can_place_at = diode_can_place,
    .state_for_placement = diode_placement,
    .on_placed_by = diode_placed_by,
    .on_activated = repeater_activated,
    .on_block_added = diode_added,
    .break_block = diode_break,
    .on_player_destroy = diode_player_destroy,
    .neighbor_changed = diode_neighbor,
    .update_tick = diode_update_tick,
    .random_tick = no_random_tick,
    .random_display_tick = repeater_display,
    .weak_power = diode_power,
    .strong_power = diode_power,
    .can_provide_power = blk_ret_true,
    .item_dropped = repeater_item,
    .pick_item = repeater_pick,
};

/* ---- BlockRedstoneComparator */
static int comparator_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(hand, face, hx, hy, hz);
    if (!player_allow_edit(player)) return 0;
    s = bs_cycle(s, &PROP_CMP_MODE);
    float pitch = bs_get(s, &PROP_CMP_MODE) == 1 ? 0.55f : 0.5f;
    play_at(w, player, x, y, z, "block.comparator.click", 0.3f, pitch);
    world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT);
    comparator_state_change(b, w, x, y, z, s);
    return 1;
}
static int comparator_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ITEM_COMPARATOR; }
static int comparator_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ITEM_COMPARATOR; }
static BState comparator_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta));
    return bs_with(bs_with(s, &PROP_POWERED, (meta & 8) != 0), &PROP_CMP_MODE, (meta & 4) != 0);
}
static int comparator_meta(const Block *b, BState s) {
    UNUSED(b);
    return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0) | (bs_get(s, &PROP_CMP_MODE) == 1 ? 4 : 0);
}
/* TileEntity.receiveClientEvent default: false */
static int comparator_event(const Block *b, BState s, World *w, int x, int y, int z, int id, int param) { UNUSED(b, s, w, x, y, z, id, param); return 0; }

static const BlockClass COMPARATOR = {
    .java_name = "BlockRedstoneComparator",
    .state_from_meta = comparator_from_meta,
    .meta_from_state = comparator_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = diode_bb,
    .should_side_render = diode_side,
    .face_shape = diode_face_shape,
    .can_place_at = diode_can_place,
    .state_for_placement = diode_placement,
    .on_placed_by = diode_placed_by,
    .on_activated = comparator_activated,
    .on_block_added = diode_added,
    .break_block = diode_break,
    .on_player_destroy = diode_player_destroy,
    .neighbor_changed = diode_neighbor,
    .update_tick = diode_update_tick,
    .random_tick = no_random_tick,
    .weak_power = diode_power,
    .strong_power = diode_power,
    .can_provide_power = blk_ret_true,
    .item_dropped = comparator_item,
    .pick_item = comparator_pick,
    .event_received = comparator_event,
};

/* ================================================================== BlockTorch */
static Facing torch_facing(BState s) { return (Facing)(bs_get(s, &PROP_TORCH_FACING) + 1); }
static BState torch_with(BState s, Facing f) { return bs_with(s, &PROP_TORCH_FACING, (int)f - 1); }
static int is_fence_id(int id) { return id == ID_FENCE || id == ID_NETHER_BRICK_FENCE || (id >= 188 && id <= 192); }
static int torch_can_place_on(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    int id = BS_ID(s);
    int bad = id == ID_END_GATEWAY_ || id == ID_LIT_PUMPKIN;
    if (is_top_solid(s)) return !bad;
    int ok = is_fence_id(id) || id == ID_GLASS || id == ID_COBBLESTONE_WALL || id == ID_STAINED_GLASS_;
    return ok && !bad;
}
static int torch_can_place_facing(World *w, int x, int y, int z, Facing f) {
    Facing o = FACE_OPPOSITE[f];
    int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
    const Block *nb = bs_block(world_get_state(w, nx, ny, nz));
    FaceShape shape = face_shape_at(w, nx, ny, nz, f);
    if (f == FACE_UP && torch_can_place_on(w, nx, ny, nz)) return 1;
    if (f == FACE_UP || f == FACE_DOWN) return 0;
    return !except_attach_piston(nb) && shape == SHAPE_SOLID;
}
static AABB torch_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (torch_facing(s)) {
    case FACE_EAST: return aabb(0.0, (double)0.2f, (double)0.35f, (double)0.3f, (double)0.8f, (double)0.65f);
    case FACE_WEST: return aabb((double)0.7f, (double)0.2f, (double)0.35f, 1.0, (double)0.8f, (double)0.65f);
    case FACE_SOUTH: return aabb((double)0.35f, (double)0.2f, 0.0, (double)0.65f, (double)0.8f, (double)0.3f);
    case FACE_NORTH: return aabb((double)0.35f, (double)0.2f, (double)0.7f, (double)0.65f, (double)0.8f, 1.0);
    default: return aabb((double)0.4f, 0.0, (double)0.4f, (double)0.6f, (double)0.6f, (double)0.6f);
    }
}
static int torch_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    static const Facing allowed[5] = {FACE_UP, FACE_NORTH, FACE_SOUTH, FACE_WEST, FACE_EAST};
    for (int i = 0; i < 5; i++) if (torch_can_place_facing(w, x, y, z, allowed[i])) return 1;
    return 0;
}
static BState torch_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(hx, hy, hz, meta, placer);
    if (torch_can_place_facing(w, x, y, z, face)) return torch_with(b->default_state, face);
    static const Facing hzs[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) if (torch_can_place_facing(w, x, y, z, hzs[i])) return torch_with(b->default_state, hzs[i]);
    return b->default_state;
}
static int torch_check_for_drop(const Block *b, World *w, int x, int y, int z, BState s) {
    if (BS_ID(s) == b->id && torch_can_place_facing(w, x, y, z, torch_facing(s))) return 1;
    if (BS_ID(world_get_state(w, x, y, z)) == b->id) drop_and_remove(b, w, x, y, z, s);
    return 0;
}
/* BlockTorch.onNeighborChangeInternal: returns 1 if the torch was (or already had been) removed */
static int torch_neighbor_internal(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!torch_check_for_drop(b, w, x, y, z, s)) return 1;
    Facing f = torch_facing(s), o = FACE_OPPOSITE[f];
    int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
    int drop = 0;
    if (axis_of(f) != 1 && face_shape_at(w, nx, ny, nz, f) != SHAPE_SOLID) drop = 1;
    else if (axis_of(f) == 1 && !torch_can_place_on(w, nx, ny, nz)) drop = 1;
    if (drop) { drop_and_remove(b, w, x, y, z, s); return 1; }
    return 0;
}
static void torch_added(const Block *b, World *w, int x, int y, int z, BState s) { torch_check_for_drop(b, w, x, y, z, s); }
static void torch_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    torch_neighbor_internal(b, w, x, y, z, s);
}
static void torch_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, r);
    Facing f = torch_facing(s);
    double px = x + 0.5, py = y + 0.7, pz = z + 0.5;
    if (axis_of(f) != 1) {
        Facing o = FACE_OPPOSITE[f];
        world_spawn_particle(w, PT_SMOKE_NORMAL, px + 0.27 * FACE_DX[o], py + 0.22, pz + 0.27 * FACE_DZ[o], 0, 0, 0, 0);
        world_spawn_particle(w, PT_FLAME, px + 0.27 * FACE_DX[o], py + 0.22, pz + 0.27 * FACE_DZ[o], 0, 0, 0, 0);
    } else {
        world_spawn_particle(w, PT_SMOKE_NORMAL, px, py, pz, 0, 0, 0, 0);
        world_spawn_particle(w, PT_FLAME, px, py, pz, 0, 0, 0, 0);
    }
}
static BState torch_from_meta(const Block *b, int meta) {
    switch (meta) {
    case 1: return torch_with(b->default_state, FACE_EAST);
    case 2: return torch_with(b->default_state, FACE_WEST);
    case 3: return torch_with(b->default_state, FACE_SOUTH);
    case 4: return torch_with(b->default_state, FACE_NORTH);
    default: return torch_with(b->default_state, FACE_UP);
    }
}
static int torch_meta(const Block *b, BState s) {
    UNUSED(b);
    switch (torch_facing(s)) {
    case FACE_EAST: return 1;
    case FACE_WEST: return 2;
    case FACE_SOUTH: return 3;
    case FACE_NORTH: return 4;
    default: return 5;
    }
}

static const BlockClass TORCH = {
    .java_name = "BlockTorch",
    .state_from_meta = torch_from_meta,
    .meta_from_state = torch_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = torch_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .can_place_at = torch_can_place,
    .state_for_placement = torch_placement,
    .on_block_added = torch_added,
    .neighbor_changed = torch_neighbor,
    .random_display_tick = torch_display,
};

/* ================================================================== BlockRedstoneTorch (b->data_int = isOn) */
typedef struct { int x, y, z; int64_t time; } Toggle;
typedef struct { World *w; Toggle *items; int count, cap; } ToggleList;
static ToggleList *toggle_lists;
static int toggle_list_count;
static ToggleList *toggles_get(World *w, int create) {
    for (int i = 0; i < toggle_list_count; i++) if (toggle_lists[i].w == w) return &toggle_lists[i];
    if (!create) return NULL;
    toggle_lists = xrealloc(toggle_lists, sizeof *toggle_lists * (size_t)(toggle_list_count + 1));
    ToggleList *l = &toggle_lists[toggle_list_count++];
    memset(l, 0, sizeof *l);
    l->w = w;
    return l;
}
static int rtorch_burned_out(World *w, int x, int y, int z, int add) {
    ToggleList *l = toggles_get(w, 1);
    if (add) {
        if (l->count == l->cap) { l->cap = l->cap ? l->cap * 2 : 16; l->items = xrealloc(l->items, sizeof(Toggle) * (size_t)l->cap); }
        Toggle t = {x, y, z, w->info.total_time};
        l->items[l->count++] = t;
    }
    int n = 0;
    for (int i = 0; i < l->count; i++) {
        Toggle *t = &l->items[i];
        if (t->x != x || t->y != y || t->z != z) continue;
        if (++n >= 8) return 1;
    }
    return 0;
}
static int rtorch_tick_rate(const Block *b, World *w) { UNUSED(b, w); return 2; }
static void rtorch_added(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(s); if (b->data_int) notify_around(w, x, y, z, b); }
static void rtorch_break(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(s); if (b->data_int) notify_around(w, x, y, z, b); }
static int rtorch_weak(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(w, x, y, z);
    return b->data_int && torch_facing(s) != side ? 15 : 0;
}
static int rtorch_should_be_off(World *w, int x, int y, int z, BState s) {
    Facing o = FACE_OPPOSITE[torch_facing(s)];
    return world_is_side_powered(w, x + FACE_DX[o], y + FACE_DY[o], z + FACE_DZ[o], o);
}
static void rtorch_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    int off = rtorch_should_be_off(w, x, y, z, s);
    ToggleList *l = toggles_get(w, 0);
    while (l && l->count > 0 && w->info.total_time - l->items[0].time > 60LL) {
        memmove(l->items, l->items + 1, sizeof(Toggle) * (size_t)(l->count - 1));
        l->count--;
    }
    if (b->data_int) {
        if (off) {
            world_set_state(w, x, y, z, torch_with(block_by_id(ID_UNLIT_REDSTONE_TORCH)->default_state, torch_facing(s)), SET_DEFAULT);
            if (rtorch_burned_out(w, x, y, z, 1)) {
                float r1 = jr_next_float(&w->rand), r2 = jr_next_float(&w->rand);   /* Java's left-to-right order */
                float pitch = 2.6f + (r1 - r2) * 0.8f;
                play_at(w, NULL, x, y, z, "block.redstone_torch.burnout", 0.5f, pitch);
                for (int i = 0; i < 5; i++) {
                    double px = x + jr_next_double(r) * 0.6 + 0.2;
                    double py = y + jr_next_double(r) * 0.6 + 0.2;
                    double pz = z + jr_next_double(r) * 0.6 + 0.2;
                    world_spawn_particle(w, PT_SMOKE_NORMAL, px, py, pz, 0, 0, 0, 0);
                }
                schedule(w, x, y, z, bs_block(world_get_state(w, x, y, z)), 160, 0);
            }
        }
    } else if (!off && !rtorch_burned_out(w, x, y, z, 0)) {
        world_set_state(w, x, y, z, torch_with(block_by_id(ID_REDSTONE_TORCH)->default_state, torch_facing(s)), SET_DEFAULT);
    }
}
static void rtorch_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (torch_neighbor_internal(b, w, x, y, z, s)) return;
    if (b->data_int == rtorch_should_be_off(w, x, y, z, s)) schedule(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static int rtorch_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_DOWN ? rtorch_weak(b, s, w, x, y, z, side) : 0;
}
static int rtorch_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ID_REDSTONE_TORCH; }
static int rtorch_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ID_REDSTONE_TORCH; }
static void rtorch_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (!b->data_int) return;
    double px = x + 0.5 + (jr_next_double(r) - 0.5) * 0.2;
    double py = y + 0.7 + (jr_next_double(r) - 0.5) * 0.2;
    double pz = z + 0.5 + (jr_next_double(r) - 0.5) * 0.2;
    Facing f = torch_facing(s);
    if (axis_of(f) != 1) {
        Facing o = FACE_OPPOSITE[f];
        px += 0.27 * FACE_DX[o];
        py += 0.22;
        pz += 0.27 * FACE_DZ[o];
    }
    world_spawn_particle(w, PT_REDSTONE, px, py, pz, 0, 0, 0, 0);
}

static const BlockClass REDSTONE_TORCH = {
    .java_name = "BlockRedstoneTorch",
    .state_from_meta = torch_from_meta,
    .meta_from_state = torch_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = torch_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .can_place_at = torch_can_place,
    .state_for_placement = torch_placement,
    .on_block_added = rtorch_added,
    .break_block = rtorch_break,
    .neighbor_changed = rtorch_neighbor,
    .update_tick = rtorch_tick,
    .random_tick = no_random_tick,
    .random_display_tick = rtorch_display,
    .tick_rate = rtorch_tick_rate,
    .weak_power = rtorch_weak,
    .strong_power = rtorch_strong,
    .can_provide_power = blk_ret_true,
    .item_dropped = rtorch_item,
    .pick_item = rtorch_pick,
};

/* ================================================================== BlockRedstoneLight (b->data_int = isOn) */
static void lamp_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    if (w->is_remote) return;
    if (b->data_int && !world_is_block_powered(w, x, y, z))
        world_set_state(w, x, y, z, block_by_id(ID_REDSTONE_LAMP)->default_state, SET_SEND_TO_CLIENT);
    else if (!b->data_int && world_is_block_powered(w, x, y, z))
        world_set_state(w, x, y, z, block_by_id(ID_LIT_REDSTONE_LAMP)->default_state, SET_SEND_TO_CLIENT);
}
static void lamp_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(s, from, fx, fy, fz);
    if (w->is_remote) return;
    if (b->data_int && !world_is_block_powered(w, x, y, z))
        world_schedule_update(w, x, y, z, b, 4, 0);
    else if (!b->data_int && world_is_block_powered(w, x, y, z))
        world_set_state(w, x, y, z, block_by_id(ID_LIT_REDSTONE_LAMP)->default_state, SET_SEND_TO_CLIENT);
}
static void lamp_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(s, r);
    if (w->is_remote) return;
    if (b->data_int && !world_is_block_powered(w, x, y, z))
        world_set_state(w, x, y, z, block_by_id(ID_REDSTONE_LAMP)->default_state, SET_SEND_TO_CLIENT);
}
static int lamp_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ID_REDSTONE_LAMP; }
static int lamp_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ID_REDSTONE_LAMP; }

static const BlockClass REDSTONE_LIGHT = {
    .java_name = "BlockRedstoneLight",
    .on_block_added = lamp_added,
    .neighbor_changed = lamp_neighbor,
    .update_tick = lamp_tick,
    .item_dropped = lamp_item,
    .pick_item = lamp_pick,
};

/* ================================================================== BlockButton (b->data_int = wooden) */
/* BlockButton.canPlaceBlock */
static int button_can_place_facing(World *w, int x, int y, int z, Facing f) {
    Facing o = FACE_OPPOSITE[f];
    int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
    const Block *nb = bs_block(world_get_state(w, nx, ny, nz));
    int solid = face_shape_at(w, nx, ny, nz, f) == SHAPE_SOLID;
    if (f == FACE_UP) return nb->id == ID_HOPPER || (!block_is_exception_for_attaching(nb) && solid);
    return !except_attach_piston(nb) && solid;
}
static int button_can_place_side(const Block *b, World *w, int x, int y, int z, Facing side) { UNUSED(b); return button_can_place_facing(w, x, y, z, side); }
static int button_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    for (int f = 0; f < 6; f++) if (button_can_place_facing(w, x, y, z, (Facing)f)) return 1;
    return 0;
}
static int button_tick_rate(const Block *b, World *w) { UNUSED(w); return b->data_int ? 30 : 20; }
static BState button_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(hx, hy, hz, meta, placer);
    Facing f = button_can_place_facing(w, x, y, z, face) ? face : FACE_DOWN;
    return bs_with(bs_with(b->default_state, &PROP_FACING, f), &PROP_POWERED, 0);
}
static void button_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!button_can_place(b, w, x, y, z)) { drop_and_remove(b, w, x, y, z, s); return; }
    if (!button_can_place_facing(w, x, y, z, (Facing)bs_get(s, &PROP_FACING))) drop_and_remove(b, w, x, y, z, s);
}
static AABB button_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    int on = bs_get(s, &PROP_POWERED) == 1;
    double d = on ? 0.0625 : 0.125;
    switch ((Facing)bs_get(s, &PROP_FACING)) {
    case FACE_EAST: return aabb(0.0, 0.375, 0.3125, d, 0.625, 0.6875);
    case FACE_WEST: return aabb(1.0 - d, 0.375, 0.3125, 1.0, 0.625, 0.6875);
    case FACE_SOUTH: return aabb(0.3125, 0.375, 0.0, 0.6875, 0.625, d);
    case FACE_UP: return aabb(0.3125, 0.0, 0.375, 0.6875, d, 0.625);
    case FACE_DOWN: return aabb(0.3125, 1.0 - d, 0.375, 0.6875, 1.0, 0.625);
    default: return aabb(0.3125, 0.375, 1.0 - d, 0.6875, 0.625, 1.0);
    }
}
static void button_click_sound(const Block *b, Entity *player, World *w, int x, int y, int z) {
    play_at(w, player, x, y, z, b->data_int ? "block.wood_button.click_on" : "block.stone_button.click_on", 0.3f, 0.6f);
}
static void button_release_sound(const Block *b, World *w, int x, int y, int z) {
    play_at(w, NULL, x, y, z, b->data_int ? "block.wood_button.click_off" : "block.stone_button.click_off", 0.3f, 0.5f);
}
static void attach_notify(const Block *b, World *w, int x, int y, int z, Facing f) {
    notify_at(w, x, y, z, b);
    Facing o = FACE_OPPOSITE[f];
    notify_at(w, x + FACE_DX[o], y + FACE_DY[o], z + FACE_DZ[o], b);
}
static int button_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(hand, face, hx, hy, hz);
    if (bs_get(s, &PROP_POWERED) == 1) return 1;
    world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 1), SET_DEFAULT);
    world_mark_render_dirty(w, x, y, z, x, y, z);
    button_click_sound(b, player, w, x, y, z);
    attach_notify(b, w, x, y, z, (Facing)bs_get(s, &PROP_FACING));
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
    return 1;
}
static void button_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_POWERED) == 1) attach_notify(b, w, x, y, z, (Facing)bs_get(s, &PROP_FACING));
}
static int button_weak(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(b, w, x, y, z, side); return bs_get(s, &PROP_POWERED) == 1 ? 15 : 0; }
static int button_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_POWERED) == 1 && bs_get(s, &PROP_FACING) == (int)side ? 15 : 0;
}
/* World.getEntitiesWithinAABB for the blocks that sense entities (wooden buttons, detector rails, the plates; the
 * tripwire counts its own): Chunk's entity lists keep an entity killed during this tick - an item a hopper took, a
 * cart a player broke - until World.updateEntities reaches it, so a dead entity is still found, as it is here until
 * world_remove_dead_entities. Every entity whose box meets the box and that the filter takes, in the chunk and
 * section order vanilla's list comes back in (a detector rail's comparator reads list.get(0)); the result is local or
 * a malloc'd array, freed with block_entities_done. */
static Entity **block_entities_in_aabb(World *w, AABB box, EntityFilter filter, void *ctx, Entity **local, int cap,
                                       int *n) {
    return world_entities_in_aabb_all(w, box, filter, ctx, local, cap, n);
}
static void block_entities_done(Entity **list, Entity **local) { if (list != local) free(list); }

/* BlockButton.checkPressed: world.getEntitiesWithinAABB(EntityArrow.class, boundingBox.offset(pos)).
 * Arrow / tipped arrow / spectral arrow all have kind ENT_ARROW. */
static int is_arrow_entity(Entity *e, void *ctx) { UNUSED(ctx); return e->kind == ENT_ARROW; }
static void button_check_pressed(const Block *b, World *w, int x, int y, int z, BState s) {
    AABB box = b->cls->bounding_box(b, s, w, x, y, z);
    Entity *local[8];
    int n;
    Entity **list = block_entities_in_aabb(w, aabb_offset(box, x, y, z), is_arrow_entity, NULL, local, 8, &n);
    block_entities_done(list, local);
    int arrows = n > 0;
    int powered = bs_get(s, &PROP_POWERED) == 1;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    if (arrows && !powered) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 1), SET_DEFAULT);
        attach_notify(b, w, x, y, z, f);
        world_mark_render_dirty(w, x, y, z, x, y, z);
        button_click_sound(b, NULL, w, x, y, z);
    }
    if (!arrows && powered) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 0), SET_DEFAULT);
        attach_notify(b, w, x, y, z, f);
        world_mark_render_dirty(w, x, y, z, x, y, z);
        button_release_sound(b, w, x, y, z);
    }
    if (arrows) world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void button_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (w->is_remote) return;
    if (bs_get(s, &PROP_POWERED) != 1) return;
    if (b->data_int) {
        button_check_pressed(b, w, x, y, z, s);
    } else {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 0), SET_DEFAULT);
        attach_notify(b, w, x, y, z, (Facing)bs_get(s, &PROP_FACING));
        button_release_sound(b, w, x, y, z);
        world_mark_render_dirty(w, x, y, z, x, y, z);
    }
}
static void button_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(e);
    if (w->is_remote || !b->data_int || bs_get(s, &PROP_POWERED) == 1) return;
    button_check_pressed(b, w, x, y, z, s);
}
static BState button_from_meta(const Block *b, int meta) {
    static const Facing map[8] = {FACE_DOWN, FACE_EAST, FACE_WEST, FACE_SOUTH, FACE_NORTH, FACE_UP, FACE_UP, FACE_UP};
    return bs_with(bs_with(b->default_state, &PROP_FACING, map[meta & 7]), &PROP_POWERED, (meta & 8) != 0);
}
static int button_meta(const Block *b, BState s) {
    UNUSED(b);
    static const int map[6] = {0, 5, 4, 3, 2, 1}; /* indexed by Facing */
    return map[bs_get(s, &PROP_FACING)] | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0);
}

#define BUTTON_COMMON \
    .state_from_meta = button_from_meta, \
    .meta_from_state = button_meta, \
    .is_opaque_cube = blk_ret_false, \
    .is_full_cube = blk_ret_false, \
    .bounding_box = button_bb, \
    .collision_box = blk_no_collision, \
    .face_shape = blk_shape_undefined, \
    .can_place_at = button_can_place, \
    .can_place_on_side = button_can_place_side, \
    .state_for_placement = button_placement, \
    .on_activated = button_activated, \
    .break_block = button_break, \
    .neighbor_changed = button_neighbor, \
    .update_tick = button_tick, \
    .random_tick = no_random_tick, \
    .tick_rate = button_tick_rate, \
    .on_entity_collision = button_collision, \
    .weak_power = button_weak, \
    .strong_power = button_strong, \
    .can_provide_power = blk_ret_true

static const BlockClass BUTTON_STONE = { .java_name = "BlockButtonStone", BUTTON_COMMON };
static const BlockClass BUTTON_WOOD = { .java_name = "BlockButtonWood", BUTTON_COMMON };

/* ================================================================== BlockLever */
static const Facing LEVER_FACE[8] = {FACE_DOWN, FACE_EAST, FACE_WEST, FACE_SOUTH, FACE_NORTH, FACE_UP, FACE_UP, FACE_DOWN};
enum { LO_DOWN_X, LO_EAST, LO_WEST, LO_SOUTH, LO_NORTH, LO_UP_Z, LO_UP_X, LO_DOWN_Z };
static Facing lever_facing(BState s) { return LEVER_FACE[bs_get(s, &PROP_LEVER_FACING)]; }
/* EnumOrientation.forFacings */
static int lever_orientation(Facing f, Facing entity) {
    int x_axis = axis_of(entity) == 0;
    switch (f) {
    case FACE_DOWN: return x_axis ? LO_DOWN_X : LO_DOWN_Z;
    case FACE_UP: return x_axis ? LO_UP_X : LO_UP_Z;
    case FACE_NORTH: return LO_NORTH;
    case FACE_SOUTH: return LO_SOUTH;
    case FACE_WEST: return LO_WEST;
    default: return LO_EAST;
    }
}
static BState lever_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(hx, hy, hz, meta);
    BState s = bs_with(b->default_state, &PROP_POWERED, 0);
    Facing pf = placer_facing(placer);
    if (button_can_place_facing(w, x, y, z, face)) return bs_with(s, &PROP_LEVER_FACING, lever_orientation(face, pf));
    static const Facing hzs[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++)
        if (hzs[i] != face && button_can_place_facing(w, x, y, z, hzs[i])) return bs_with(s, &PROP_LEVER_FACING, lever_orientation(hzs[i], pf));
    if (is_top_solid(world_get_state(w, x, y - 1, z))) return bs_with(s, &PROP_LEVER_FACING, lever_orientation(FACE_UP, pf));
    return s;
}
static void lever_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!button_can_place(b, w, x, y, z)) { drop_and_remove(b, w, x, y, z, s); return; }
    if (!button_can_place_facing(w, x, y, z, lever_facing(s))) drop_and_remove(b, w, x, y, z, s);
}
static AABB lever_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (bs_get(s, &PROP_LEVER_FACING)) {
    case LO_WEST: return aabb(0.625, (double)0.2f, 0.3125, 1.0, (double)0.8f, 0.6875);
    case LO_SOUTH: return aabb(0.3125, (double)0.2f, 0.0, 0.6875, (double)0.8f, 0.375);
    case LO_NORTH: return aabb(0.3125, (double)0.2f, 0.625, 0.6875, (double)0.8f, 1.0);
    case LO_UP_Z: case LO_UP_X: return aabb(0.25, 0.0, 0.25, 0.75, (double)0.6f, 0.75);
    case LO_DOWN_X: case LO_DOWN_Z: return aabb(0.25, (double)0.4f, 0.25, 0.75, 1.0, 0.75);
    default: return aabb(0.0, (double)0.2f, 0.3125, 0.375, (double)0.8f, 0.6875);
    }
}
static int lever_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(player, hand, face, hx, hy, hz);
    if (w->is_remote) return 1;
    s = bs_cycle(s, &PROP_POWERED);
    world_set_state(w, x, y, z, s, SET_DEFAULT);
    play_at(w, NULL, x, y, z, "block.lever.click", 0.3f, bs_get(s, &PROP_POWERED) == 1 ? 0.6f : 0.5f);
    attach_notify(b, w, x, y, z, lever_facing(s));
    return 1;
}
static void lever_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_POWERED) == 1) attach_notify(b, w, x, y, z, lever_facing(s));
}
static int lever_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_POWERED) == 1 && lever_facing(s) == side ? 15 : 0;
}
static BState lever_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_LEVER_FACING, meta & 7), &PROP_POWERED, (meta & 8) != 0);
}
static int lever_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_LEVER_FACING) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0); }

static const BlockClass LEVER = {
    .java_name = "BlockLever",
    .state_from_meta = lever_from_meta,
    .meta_from_state = lever_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = lever_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .can_place_at = button_can_place,
    .can_place_on_side = button_can_place_side,
    .state_for_placement = lever_placement,
    .on_activated = lever_activated,
    .break_block = lever_break,
    .neighbor_changed = lever_neighbor,
    .weak_power = button_weak,
    .strong_power = lever_strong,
    .can_provide_power = blk_ret_true,
};

/* ================================================================== BlockBasePressurePlate
 * b->data_int: 0 wooden (EVERYTHING), 1 stone (MOBS), else weighted max weight (15 / 150) */
static int plate_weighted(const Block *b) { return b->data_int > 1; }
static int plate_strength(const Block *b, BState s) {
    return plate_weighted(b) ? bs_get(s, &PROP_POWER15) : (bs_get(s, &PROP_POWERED) == 1 ? 15 : 0);
}
static BState plate_set_strength(const Block *b, BState s, int n) {
    return plate_weighted(b) ? bs_with(s, &PROP_POWER15, n) : bs_with(s, &PROP_POWERED, n > 0);
}
static AABB plate_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(w, x, y, z);
    return plate_strength(b, s) > 0 ? aabb(0.0625, 0.0, 0.0625, 0.9375, 0.03125, 0.9375) : aabb(0.0625, 0.0, 0.0625, 0.9375, 0.0625, 0.9375);
}
static int plate_tick_rate(const Block *b, World *w) { UNUSED(w); return plate_weighted(b) ? 10 : 20; }
static int passable_true(const Block *b, World *w, int x, int y, int z) { UNUSED(b, w, x, y, z); return 1; }
static int plate_can_be_placed_on(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    return is_top_solid(s) || is_fence_id(BS_ID(s));
}
static int plate_can_place(const Block *b, World *w, int x, int y, int z) { UNUSED(b); return plate_can_be_placed_on(w, x, y - 1, z); }
static void plate_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!plate_can_be_placed_on(w, x, y - 1, z)) drop_and_remove(b, w, x, y, z, s);
}
/* EntitySelectors.NOT_SPECTATING, used by every World.getEntitiesWithinAABB* overload the plates and the
 * tripwire call. */
static int plate_not_spectating(const Entity *e) {
    return !(e->kind == ENT_PLAYER && e->player && e->player->game_type == 3);
}
/* Entity.doesEntityNotTriggerPressurePlate(): false for everything except EntityBat
 * (net/minecraft/entity/passive/EntityBat.java:173). */
static int entity_triggers_plate(Entity *e) { return !entity_is_type(e, "bat"); }

/* World.getEntitiesWithinAABB(EntityLivingBase.class | Entity.class, box) /
 * getEntitiesWithinAABBExcludingEntity(null, box), counted rather than collected.
 * living_only selects the EntityLivingBase overload; check_plate applies doesEntityNotTriggerPressurePlate. */
typedef struct { int living_only, check_plate; } PlateFilter;
static int plate_filter(Entity *e, void *ctx) {
    const PlateFilter *f = ctx;
    if (!plate_not_spectating(e)) return 0;   /* a dead entity still counts: see block_entities_in_aabb */
    if (f->living_only && e->kind != ENT_PLAYER && e->kind != ENT_LIVING) return 0;
    return !f->check_plate || entity_triggers_plate(e);
}
static int count_plate_entities(World *w, AABB box, int living_only, int check_plate, int stop_at) {
    PlateFilter f = {living_only, check_plate};
    Entity *local[64];
    int n;
    block_entities_done(block_entities_in_aabb(w, box, plate_filter, &f, local, 64, &n), local);
    return n < stop_at ? n : stop_at;
}

static int plate_compute(const Block *b, World *w, int x, int y, int z) {
    AABB box = aabb(x + 0.125, y, z + 0.125, x + 0.875, y + 0.25, z + 0.875);
    if (plate_weighted(b)) {
        /* BlockPressurePlateWeighted counts every entity and does not consult
         * doesEntityNotTriggerPressurePlate, so a bat does add to the weight. */
        int n = count_plate_entities(w, box, 0, 0, b->data_int);
        if (n > 0) {
            float f = (float)n / (float)b->data_int;
            float v = f * 15.0f;
            int i = (int)v;
            return v > (float)i ? i + 1 : i; /* MathHelper.ceil */
        }
        return 0;
    }
    /* Sensitivity.MOBS is EntityLivingBase (players and every living mob), Sensitivity.EVERYTHING is any entity. */
    return count_plate_entities(w, box, b->data_int == 1, 1, 1) > 0 ? 15 : 0;
}
static void plate_sound(const Block *b, World *w, int x, int y, int z, int on) {
    if (plate_weighted(b)) play_at(w, NULL, x, y, z, on ? "block.metal_pressureplate.click_on" : "block.metal_pressureplate.click_off", 0.3f, on ? 0.90000004f : 0.75f);
    else if (b->material == &MAT_WOOD) play_at(w, NULL, x, y, z, on ? "block.wood_pressureplate.click_on" : "block.wood_pressureplate.click_off", 0.3f, on ? 0.8f : 0.7f);
    else play_at(w, NULL, x, y, z, on ? "block.stone_pressureplate.click_on" : "block.stone_pressureplate.click_off", 0.3f, on ? 0.6f : 0.5f);
}
static void plate_update_neighbors(const Block *b, World *w, int x, int y, int z) {
    notify_at(w, x, y, z, b);
    notify_at(w, x, y - 1, z, b);
}
static void plate_update_state(const Block *b, World *w, int x, int y, int z, BState s, int n) {
    int n2 = plate_compute(b, w, x, y, z);
    int was = n > 0, now = n2 > 0;
    if (n != n2) {
        s = plate_set_strength(b, s, n2);
        world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT);
        plate_update_neighbors(b, w, x, y, z);
        world_mark_render_dirty(w, x, y, z, x, y, z);
    }
    if (!now && was) plate_sound(b, w, x, y, z, 0);
    else if (now && !was) plate_sound(b, w, x, y, z, 1);
    if (now) world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void plate_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (w->is_remote) return;
    int n = plate_strength(b, s);
    if (n > 0) plate_update_state(b, w, x, y, z, s, n);
}
static void plate_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(e);
    if (w->is_remote) return;
    int n = plate_strength(b, s);
    if (n == 0) plate_update_state(b, w, x, y, z, s, n);
}
static void plate_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (plate_strength(b, s) > 0) plate_update_neighbors(b, w, x, y, z);
}
static int plate_weak(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(w, x, y, z, side); return plate_strength(b, s); }
static int plate_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(w, x, y, z); return side == FACE_UP ? plate_strength(b, s) : 0; }
static BState plate_from_meta(const Block *b, int meta) {
    if (plate_weighted(b)) return bs_with(b->default_state, &PROP_POWER15, meta & 15);
    return bs_with(b->default_state, &PROP_POWERED, meta == 1);
}
static int plate_meta(const Block *b, BState s) {
    if (plate_weighted(b)) return bs_get(s, &PROP_POWER15);
    return bs_get(s, &PROP_POWERED) == 1 ? 1 : 0;
}

#define PLATE_COMMON \
    .state_from_meta = plate_from_meta, \
    .meta_from_state = plate_meta, \
    .is_opaque_cube = blk_ret_false, \
    .is_full_cube = blk_ret_false, \
    .bounding_box = plate_bb, \
    .collision_box = blk_no_collision, \
    .face_shape = blk_shape_undefined, \
    .is_passable = passable_true, \
    .can_place_at = plate_can_place, \
    .break_block = plate_break, \
    .neighbor_changed = plate_neighbor, \
    .update_tick = plate_tick, \
    .random_tick = no_random_tick, \
    .tick_rate = plate_tick_rate, \
    .on_entity_collision = plate_collision, \
    .weak_power = plate_weak, \
    .strong_power = plate_strong, \
    .can_provide_power = blk_ret_true

static const BlockClass PRESSURE_PLATE = { .java_name = "BlockPressurePlate", PLATE_COMMON };
static const BlockClass PRESSURE_PLATE_WEIGHTED = { .java_name = "BlockPressurePlateWeighted", PLATE_COMMON };

/* ================================================================== BlockTripWireHook */
static int hook_can_place_side(const Block *b, World *w, int x, int y, int z, Facing side) {
    UNUSED(b);
    Facing o = FACE_OPPOSITE[side];
    int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
    BState ns = world_get_state(w, nx, ny, nz);
    int except = except_attach_piston(bs_block(ns));
    return !except && axis_of(side) != 1 && face_shape_at(w, nx, ny, nz, side) == SHAPE_SOLID && !can_provide_power(ns);
}
static int hook_can_place(const Block *b, World *w, int x, int y, int z) {
    static const Facing hzs[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    for (int i = 0; i < 4; i++) if (hook_can_place_side(b, w, x, y, z, hzs[i])) return 1;
    return 0;
}
static AABB hook_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (get_hf(s)) {
    case FACE_WEST: return aabb(0.625, 0.0, 0.3125, 1.0, 0.625, 0.6875);
    case FACE_SOUTH: return aabb(0.3125, 0.0, 0.0, 0.6875, 0.625, 0.375);
    case FACE_NORTH: return aabb(0.3125, 0.0, 0.625, 0.6875, 0.625, 1.0);
    default: return aabb(0.0, 0.0, 0.3125, 0.375, 0.625, 0.6875);
    }
}
static BState hook_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, hx, hy, hz, meta, placer);
    BState s = bs_with(bs_with(b->default_state, &PROP_POWERED, 0), &PROP_ATTACHED, 0);
    if (axis_of(face) != 1) s = bs_with(s, &PROP_HFACING, face_to_hf(face));
    return s;
}
static void hook_play_sound(World *w, int x, int y, int z, int attached, int powered, int was_attached, int was_powered) {
    if (powered && !was_powered) play_at(w, NULL, x, y, z, "block.tripwire.click_on", 0.4f, 0.6f);
    else if (!powered && was_powered) play_at(w, NULL, x, y, z, "block.tripwire.click_off", 0.4f, 0.5f);
    else if (attached && !was_attached) play_at(w, NULL, x, y, z, "block.tripwire.attach", 0.4f, 0.7f);
    else if (!attached && was_attached) play_at(w, NULL, x, y, z, "block.tripwire.detach", 0.4f, 1.2f / (jr_next_float(&w->rand) * 0.2f + 0.9f));
}
/* BlockTripWireHook.calculateState; other_idx/other_state = the tripwire being updated (-1 / has_other 0 for none) */
static void hook_calculate(const Block *b, World *w, int x, int y, int z, BState s, int removing, int notify, int other_idx, BState other_state, int has_other) {
    Facing f = get_hf(s);
    int was_attached = bs_get(s, &PROP_ATTACHED) == 1, was_powered = bs_get(s, &PROP_POWERED) == 1;
    int attached = !removing, powered = 0, far = 0;
    BState states[42];
    int valid[42] = {0};
    for (int i = 1; i < 42; i++) {
        int px = x + FACE_DX[f] * i, pz = z + FACE_DZ[f] * i;
        BState o = world_get_state(w, px, y, pz);
        if (BS_ID(o) == ID_TRIPWIRE_HOOK) {
            if (get_hf(o) == FACE_OPPOSITE[f]) far = i;
            break;
        }
        if (BS_ID(o) == ID_TRIPWIRE || i == other_idx) {
            if (i == other_idx && has_other) o = other_state;
            int armed = bs_get(o, &PROP_DISARMED) == 0;
            int opow = bs_get(o, &PROP_POWERED) == 1;
            powered |= armed && opow;
            states[i] = o; valid[i] = 1;
            if (i != other_idx) continue;
            world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
            attached &= armed;
            continue;
        }
        valid[i] = 0;
        attached = 0;
    }
    attached &= far > 1;
    powered &= attached;
    BState ns = bs_with(bs_with(b->default_state, &PROP_ATTACHED, attached), &PROP_POWERED, powered);
    if (far > 0) {
        int px = x + FACE_DX[f] * far, pz = z + FACE_DZ[f] * far;
        Facing o = FACE_OPPOSITE[f];
        world_set_state(w, px, y, pz, bs_with(ns, &PROP_HFACING, face_to_hf(o)), SET_DEFAULT);
        attach_notify(b, w, px, y, pz, o);
        hook_play_sound(w, px, y, pz, attached, powered, was_attached, was_powered);
    }
    hook_play_sound(w, x, y, z, attached, powered, was_attached, was_powered);
    if (!removing) {
        world_set_state(w, x, y, z, bs_with(ns, &PROP_HFACING, face_to_hf(f)), SET_DEFAULT);
        if (notify) attach_notify(b, w, x, y, z, f);
    }
    if (was_attached != attached) {
        for (int i = 1; i < far; i++) {
            int px = x + FACE_DX[f] * i, pz = z + FACE_DZ[f] * i;
            if (!valid[i] || blk_material(world_get_state(w, px, y, pz)) == &MAT_AIR) continue;
            world_set_state(w, px, y, pz, bs_with(states[i], &PROP_ATTACHED, attached), SET_DEFAULT);
        }
    }
}
static void hook_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(placer, st);
    hook_calculate(b, w, x, y, z, s, 0, 0, -1, 0, 0);
}
static void hook_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(fx, fy, fz);
    if (from == b) return;
    if (!hook_can_place(b, w, x, y, z)) { drop_and_remove(b, w, x, y, z, s); return; }
    if (!hook_can_place_side(b, w, x, y, z, get_hf(s))) drop_and_remove(b, w, x, y, z, s);
}
static void hook_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    hook_calculate(b, w, x, y, z, s, 0, 1, -1, 0, 0);
}
static void hook_break(const Block *b, World *w, int x, int y, int z, BState s) {
    int att = bs_get(s, &PROP_ATTACHED) == 1, pow = bs_get(s, &PROP_POWERED) == 1;
    if (att || pow) hook_calculate(b, w, x, y, z, s, 1, 0, -1, 0, 0);
    if (pow) attach_notify(b, w, x, y, z, get_hf(s));
}
static int hook_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_POWERED) == 1 && get_hf(s) == side ? 15 : 0;
}
static BState hook_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta & 3));
    return bs_with(bs_with(s, &PROP_POWERED, (meta & 8) != 0), &PROP_ATTACHED, (meta & 4) != 0);
}
static int hook_meta(const Block *b, BState s) {
    UNUSED(b);
    return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0) | (bs_get(s, &PROP_ATTACHED) == 1 ? 4 : 0);
}

static const BlockClass TRIPWIRE_HOOK = {
    .java_name = "BlockTripWireHook",
    .state_from_meta = hook_from_meta,
    .meta_from_state = hook_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = hook_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .can_place_at = hook_can_place,
    .can_place_on_side = hook_can_place_side,
    .state_for_placement = hook_placement,
    .on_placed_by = hook_placed_by,
    .break_block = hook_break,
    .neighbor_changed = hook_neighbor,
    .update_tick = hook_tick,
    .random_tick = no_random_tick,
    .weak_power = button_weak,
    .strong_power = hook_strong,
    .can_provide_power = blk_ret_true,
};

/* ================================================================== BlockTripWire */
enum { ITEM_SHEARS = 359 };
static int tripwire_connected(World *w, int x, int y, int z, Facing f) {
    BState o = world_get_state(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    if (BS_ID(o) == ID_TRIPWIRE_HOOK) return get_hf(o) == FACE_OPPOSITE[f];
    return BS_ID(o) == ID_TRIPWIRE;
}
static BState tripwire_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b);
    s = bs_with(s, &PROP_NORTH, tripwire_connected(w, x, y, z, FACE_NORTH));
    s = bs_with(s, &PROP_EAST, tripwire_connected(w, x, y, z, FACE_EAST));
    s = bs_with(s, &PROP_SOUTH, tripwire_connected(w, x, y, z, FACE_SOUTH));
    return bs_with(s, &PROP_WEST, tripwire_connected(w, x, y, z, FACE_WEST));
}
static AABB tripwire_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_ATTACHED) != 1 ? aabb(0, 0, 0, 1, 0.5, 1) : aabb(0, 0.0625, 0, 1, 0.15625, 1);
}
static int tripwire_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ITEM_STRING; }
static int tripwire_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ITEM_STRING; }
static void tripwire_notify_hook(World *w, int x, int y, int z, BState s) {
    static const Facing dirs[2] = {FACE_SOUTH, FACE_WEST};
    const Block *hook = block_by_id(ID_TRIPWIRE_HOOK);
    for (int d = 0; d < 2; d++) {
        Facing f = dirs[d];
        for (int i = 1; i < 42; i++) {
            int px = x + FACE_DX[f] * i, pz = z + FACE_DZ[f] * i;
            BState o = world_get_state(w, px, y, pz);
            if (BS_ID(o) == ID_TRIPWIRE_HOOK) {
                if (get_hf(o) == FACE_OPPOSITE[f]) hook_calculate(hook, w, px, y, pz, o, 0, 1, i, s, 1);
                break;
            }
            if (BS_ID(o) != ID_TRIPWIRE) break;
        }
    }
}
static void tripwire_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    world_set_state(w, x, y, z, s, SET_DEFAULT);
    tripwire_notify_hook(w, x, y, z, s);
}
static void tripwire_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    tripwire_notify_hook(w, x, y, z, bs_with(s, &PROP_POWERED, 1));
}
static void tripwire_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *player) {
    UNUSED(b);
    if (w->is_remote || !player || !player->player) return;
    ItemStack *held = player_held(player->player);
    if (!stack_empty(held) && held->id == ITEM_SHEARS) world_set_state(w, x, y, z, bs_with(s, &PROP_DISARMED, 1), SET_NO_RERENDER);
}
static void tripwire_update_state(const Block *b, World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    int was = bs_get(s, &PROP_POWERED) == 1;
    AABB box = aabb_offset(b->cls->bounding_box(b, s, w, x, y, z), x, y, z);
    int now = count_plate_entities(w, box, 0, 1, 1) > 0;
    if (now != was) {
        s = bs_with(s, &PROP_POWERED, now);
        world_set_state(w, x, y, z, s, SET_DEFAULT);
        tripwire_notify_hook(w, x, y, z, s);
    }
    if (now) world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void tripwire_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(e);
    if (w->is_remote || bs_get(s, &PROP_POWERED) == 1) return;
    tripwire_update_state(b, w, x, y, z);
}
static void tripwire_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(s, r);
    if (w->is_remote) return;
    if (bs_get(world_get_state(w, x, y, z), &PROP_POWERED) != 1) return;
    tripwire_update_state(b, w, x, y, z);
}
static BState tripwire_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_POWERED, (meta & 1) != 0);
    return bs_with(bs_with(s, &PROP_ATTACHED, (meta & 4) != 0), &PROP_DISARMED, (meta & 8) != 0);
}
static int tripwire_meta(const Block *b, BState s) {
    UNUSED(b);
    return (bs_get(s, &PROP_POWERED) == 1 ? 1 : 0) | (bs_get(s, &PROP_ATTACHED) == 1 ? 4 : 0) | (bs_get(s, &PROP_DISARMED) == 1 ? 8 : 0);
}
static int tripwire_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, IGNORE_TRIPWIRE, variant, vlen);
    return 1;
}

static const BlockClass TRIPWIRE = {
    .java_name = "BlockTripWire",
    .state_from_meta = tripwire_from_meta,
    .meta_from_state = tripwire_meta,
    .actual_state = tripwire_actual,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .bounding_box = tripwire_bb,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .model_location = tripwire_model,
    .on_block_added = tripwire_added,
    .break_block = tripwire_break,
    .on_harvested = tripwire_harvested,
    .update_tick = tripwire_tick,
    .random_tick = no_random_tick,
    .on_entity_collision = tripwire_collision,
    .item_dropped = tripwire_item,
    .pick_item = tripwire_pick,
};

/* ================================================================== BlockNote
 * TileEntityNote.note / previousRedstoneState live in the tile NBT ("note" byte, "powered" bool). */
static const char *const NOTE_INSTRUMENTS[10] = {"harp", "basedrum", "snare", "hat", "bass", "flute", "bell", "guitar", "chime", "xylophone"};
enum { ID_GOLD_BLOCK_ = 41, ID_PACKED_ICE_ = 174, ID_BONE_BLOCK_ = 216 };
static void note_trigger(World *w, int x, int y, int z, int note) {
    if (blk_material(world_get_state(w, x, y + 1, z)) != &MAT_AIR) return;
    BState below = world_get_state(w, x, y - 1, z);
    const Material *m = blk_material(below);
    int n = 0;
    if (m == &MAT_ROCK) n = 1;
    if (m == &MAT_SAND) n = 2;
    if (m == &MAT_GLASS) n = 3;
    if (m == &MAT_WOOD) n = 4;
    int id = BS_ID(below);
    if (id == ID_CLAY) n = 5;
    if (id == ID_GOLD_BLOCK_) n = 6;
    if (id == ID_WOOL) n = 7;
    if (id == ID_PACKED_ICE_) n = 8;
    if (id == ID_BONE_BLOCK_) n = 9;
    world_add_block_event(w, x, y, z, block_by_id(ID_NOTEBLOCK), n, note);
}
/* TileEntityNote.note: NBT byte "note", clamped to 0..24 by readFromNBT. */
static int note_pitch(World *w, int x, int y, int z) {
    int n = (int8_t)tile_int_field(w, x, y, z, "note", 0);
    return n < 0 ? 0 : n > 24 ? 24 : n;
}
static void note_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b, s, from, fx, fy, fz);
    int powered = world_is_block_powered(w, x, y, z);
    if (!tile_get_or_create(w, x, y, z)) return;          /* te instanceof TileEntityNote */
    if (tile_int_field(w, x, y, z, "powered", 0) != powered) {   /* previousRedstoneState, NBT bool "powered" */
        if (powered) note_trigger(w, x, y, z, note_pitch(w, x, y, z));
        tile_set_int_field(w, x, y, z, TAG_BYTE, "powered", powered);
    }
}
static void note_stat(Entity *e, const char *name) { if (e && e->kind == ENT_PLAYER && e->player) stat_add(e->player, name, 1); }
static int note_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(b, s, player, hand, face, hx, hy, hz);
    if (w->is_remote) return 1;
    if (!tile_get_or_create(w, x, y, z)) return 1;
    int n = (note_pitch(w, x, y, z) + 1) % 25;            /* TileEntityNote.changePitch */
    tile_set_int_field(w, x, y, z, TAG_BYTE, "note", n);
    note_trigger(w, x, y, z, n);
    note_stat(player, "stat.noteblockTuned");
    return 1;
}
static void note_clicked(const Block *b, World *w, int x, int y, int z, Entity *player) {
    UNUSED(b);
    if (w->is_remote) return;
    if (!tile_get_or_create(w, x, y, z)) return;
    note_trigger(w, x, y, z, note_pitch(w, x, y, z));
    note_stat(player, "stat.noteblockPlayed");
}
static int note_event(const Block *b, BState s, World *w, int x, int y, int z, int id, int param) {
    UNUSED(b, s);
    /* Forge's BlockNote.eventReceived starts with NoteBlockEvent.Play, which may silence it or change its
     * instrument and note */
    if (!mods_event_note_play(w, x, y, z, s, &id, &param)) return 0;
    float pitch = (float)pow(2.0, (double)(param - 12) / 12.0);
    char sound[64];
    snprintf(sound, sizeof sound, "block.note.%s", NOTE_INSTRUMENTS[id < 0 || id >= 10 ? 0 : id]);
    /* BlockNote.eventReceived runs on both sides: World.playSound(null, ...) is heard from the server's (a WorldClient
     * plays nothing), World.spawnParticle only from the client's (ServerWorldEventHandler.spawnParticle is empty) */
    if (!w->is_remote) world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, sound, SC_RECORDS, 3.0f, pitch);
    else world_spawn_particle(w, PT_NOTE, x + 0.5, y + 1.2, z + 0.5, (double)param / 24.0, 0.0, 0.0, 0);
    return 1;
}
static void note_break(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(b, w, x, y, z, s); /* world.c drops the tile */ }

static const BlockClass NOTE = {
    .java_name = "BlockNote",
    .on_activated = note_activated,
    .on_clicked = note_clicked,
    .break_block = note_break,
    .neighbor_changed = note_neighbor,
    .event_received = note_event,
};

/* ================================================================== BlockTNT */
static void tnt_explode(World *w, int x, int y, int z, BState s, Entity *igniter) {
    if (w->is_remote) return;
    if (bs_get(s, &PROP_EXPLODE) != 1) return;
    double px = (double)((float)x + 0.5f), py = (double)y, pz = (double)((float)z + 0.5f);
    entity_spawn_tnt(w, px, py, pz, igniter);   /* [entities] plays the primed sound itself (it was heard twice) */
}
static void tnt_player_destroy(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(b); tnt_explode(w, x, y, z, s, NULL); }
static void tnt_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    if (world_is_block_powered(w, x, y, z)) {
        tnt_explode(w, x, y, z, bs_with(s, &PROP_EXPLODE, 1), NULL);
        set_air(w, x, y, z);
    }
}
static void tnt_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    tnt_added(b, w, x, y, z, s);
}
static int tnt_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(b, face, hx, hy, hz);
    if (!player || !player->player) return 0;
    ItemStack *st = hand == 1 ? &player->player->offhand : player_held(player->player);
    if (stack_empty(st) || (st->id != ITEM_FLINT_AND_STEEL && st->id != ITEM_FIRE_CHARGE)) return 0;
    tnt_explode(w, x, y, z, bs_with(s, &PROP_EXPLODE, 1), player);
    world_set_state(w, x, y, z, BS_AIR, SET_NOTIFY_NEIGHBORS | SET_SEND_TO_CLIENT | SET_RERENDER_MAIN);
    if (st->id == ITEM_FLINT_AND_STEEL) {
        stack_damage_item(st, 1, player);   /* ItemStack.damageItem(1, player): unbreaking, creative, breaking */
    } else if (!entity_is_creative(player)) {
        st->count--;
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    }
    return 1;
}
static void tnt_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(b, s);
    /* EntityArrow.isBurning: the TNT is primed with the arrow's shooter as igniter (EntityArrow.shootingEntity) */
    if (!w->is_remote && e && e->kind == ENT_ARROW && !e->isImmuneToFire && e->fire > 0) {
        tnt_explode(w, x, y, z, bs_with(world_get_state(w, x, y, z), &PROP_EXPLODE, 1), projectile_thrower(e));
        set_air(w, x, y, z);
    }
}
static BState tnt_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_EXPLODE, (meta & 1) != 0); }
static int tnt_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_EXPLODE) == 1 ? 1 : 0; }
static int tnt_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, IGNORE_EXPLODE, variant, vlen);
    return 1;
}

static const BlockClass TNT = {
    .java_name = "BlockTNT",
    .state_from_meta = tnt_from_meta,
    .meta_from_state = tnt_meta,
    .model_location = tnt_model,
    .on_activated = tnt_activated,
    .on_block_added = tnt_added,
    .on_player_destroy = tnt_player_destroy,
    .neighbor_changed = tnt_neighbor,
    .on_entity_collision = tnt_collision,
};

/* ================================================================== BlockObserver */
static void observer_update_front(const Block *b, World *w, int x, int y, int z, BState s) {
    Facing f = (Facing)bs_get(s, &PROP_FACING), o = FACE_OPPOSITE[f];
    int nx = x + FACE_DX[o], ny = y + FACE_DY[o], nz = z + FACE_DZ[o];
    world_neighbor_changed(w, nx, ny, nz, b, x, y, z);
    notify_except(w, nx, ny, nz, b, f);
}
static void observer_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (bs_get(s, &PROP_POWERED) == 1) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 0), SET_SEND_TO_CLIENT);
    } else {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, 1), SET_SEND_TO_CLIENT);
        world_schedule_update(w, x, y, z, b, 2, 0);
    }
    observer_update_front(b, w, x, y, z, s);
}
static void observer_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b, s, w, x, y, z, from, fx, fy, fz);
}
static void observer_start_signal(const Block *b, World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_POWERED) == 1) return;
    if (!world_is_update_scheduled(w, x, y, z, b)) world_schedule_update(w, x, y, z, b, 2, 0);
}
/* BlockObserver.observedNeighborChanged, called by world.c */
void block_observer_notify(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz) {
    UNUSED(changed);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->id != ID_OBSERVER || w->is_remote) return;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    if (x + FACE_DX[f] == fx && y + FACE_DY[f] == fy && z + FACE_DZ[f] == fz) observer_start_signal(b, w, x, y, z, s);
}
static int observer_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_POWERED) == 1 && bs_get(s, &PROP_FACING) == (int)side ? 15 : 0;
}
static void observer_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (w->is_remote) return;
    if (bs_get(s, &PROP_POWERED) == 1) observer_tick(b, w, x, y, z, s, &w->rand);
    observer_start_signal(b, w, x, y, z, s);
}
static void observer_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_POWERED) == 1 && world_is_update_scheduled(w, x, y, z, b))
        observer_update_front(b, w, x, y, z, bs_with(s, &PROP_POWERED, 0));
}
static BState observer_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, face, hx, hy, hz, meta);
    Facing f = placer ? entity_direction_from_living(x, y, z, placer) : FACE_NORTH;
    return bs_with(b->default_state, &PROP_FACING, FACE_OPPOSITE[f]);
}
static int observer_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0); }
/* vanilla getStateFromMeta ignores POWERED */
static BState observer_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_FACING, (meta & 7) % 6); }

static const BlockClass OBSERVER = {
    .java_name = "BlockObserver",
    .state_from_meta = observer_from_meta,
    .meta_from_state = observer_meta,
    .state_for_placement = observer_placement,
    .on_block_added = observer_added,
    .break_block = observer_break,
    .neighbor_changed = observer_neighbor,
    .update_tick = observer_tick,
    .weak_power = observer_power,
    .strong_power = observer_power,
    .can_provide_power = blk_ret_true,
};

/* ================================================================== BlockDaylightDetector (b->data_int = inverted) */
/* BlockDaylightDetector.updatePower. Vanilla calls this from TileEntityDaylightDetector.update() every 20 ticks
 * (totalWorldTime % 20 == 0); exported so the tile-entity ticker can drive it. */
void daylight_detector_update_power(World *w, int x, int y, int z) {
    if (!w->has_sky_light) return;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->id != ID_DAYLIGHT_DETECTOR && b->id != ID_DAYLIGHT_DETECTOR_INVERTED) return;
    int n = world_get_light_for(w, LIGHT_SKY, x, y, z) - w->skylight_subtracted;
    float f = world_get_celestial_angle(w, 1.0f) * ((float)M_PI * 2.0f);
    if (b->data_int) n = 15 - n;
    if (n > 0 && !b->data_int) {
        float f2 = f < (float)M_PI ? 0.0f : (float)M_PI * 2.0f;
        f += (f2 - f) * 0.2f;
        n = (int)floor((double)((float)n * mh_cos(f) + 0.5f)); /* Math.round(float) */
    }
    n = clampi(n, 0, 15);
    if (bs_get(s, &PROP_POWER15) != n) world_set_state(w, x, y, z, bs_with(s, &PROP_POWER15, n), SET_DEFAULT);
}
static AABB daylight_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0, 0, 0, 1, 0.375, 1); }
static int daylight_weak(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(b, w, x, y, z, side); return bs_get(s, &PROP_POWER15); }
static int daylight_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(hand, face, hx, hy, hz);
    if (!player || !player_allow_edit(player)) return 0;
    if (w->is_remote) return 1;
    int other = b->data_int ? ID_DAYLIGHT_DETECTOR : ID_DAYLIGHT_DETECTOR_INVERTED;
    world_set_state(w, x, y, z, bs_with(block_by_id(other)->default_state, &PROP_POWER15, bs_get(s, &PROP_POWER15)), SET_NO_RERENDER);
    daylight_detector_update_power(w, x, y, z);
    return 1;
}
static int daylight_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ID_DAYLIGHT_DETECTOR; }
static int daylight_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ID_DAYLIGHT_DETECTOR; }
static RenderType render_model(const Block *b, BState s) { UNUSED(b, s); return RENDER_MODEL; }
static FaceShape down_solid_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, s, w, x, y, z);
    return side == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}
static BState power_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_POWER15, meta & 15); }
static int power_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_POWER15); }

static const BlockClass DAYLIGHT_DETECTOR = {
    .java_name = "BlockDaylightDetector",
    .state_from_meta = power_from_meta,
    .meta_from_state = power_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .render_type = render_model,
    .bounding_box = daylight_bb,
    .face_shape = down_solid_shape,
    .on_activated = daylight_activated,
    .weak_power = daylight_weak,
    .can_provide_power = blk_ret_true,
    .item_dropped = daylight_item,
    .pick_item = daylight_pick,
};

/* ================================================================== BlockHopper */
static Facing hopper_facing(BState s) { int i = bs_get(s, &PROP_HOPPER_FACING); return i == 0 ? FACE_DOWN : (Facing)(i + 1); }
static BState hopper_with(BState s, Facing f) { return bs_with(s, &PROP_HOPPER_FACING, f == FACE_DOWN || f == FACE_UP ? 0 : (int)f - 1); }
static void hopper_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    UNUSED(b, s, w);
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0, 0.0, 0.0, 1.0, 0.625, 1.0));
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0, 0.0, 0.0, 0.125, 1.0, 1.0));
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.875, 0.0, 0.0, 1.0, 1.0, 1.0));
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0, 0.0, 0.0, 1.0, 1.0, 0.125));
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0, 0.0, 0.875, 1.0, 1.0, 1.0));
}
static BState hopper_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, hx, hy, hz, meta, placer);
    Facing f = FACE_OPPOSITE[face];
    if (f == FACE_UP) f = FACE_DOWN;
    return bs_with(hopper_with(b->default_state, f), &PROP_ENABLED, 1);
}
static void hopper_update_state(World *w, int x, int y, int z, BState s) {
    int enabled = !world_is_block_powered(w, x, y, z);
    if (enabled != bs_get(s, &PROP_ENABLED)) world_set_state(w, x, y, z, bs_with(s, &PROP_ENABLED, enabled), SET_NO_RERENDER);
}
static void hopper_added(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(b); hopper_update_state(w, x, y, z, s); }
static void hopper_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b, from, fx, fy, fz);
    hopper_update_state(w, x, y, z, s);
}
/* BlockHopper / BlockDispenser.onBlockActivated: displayGUIChest (GuiKind 7 hopper, 8 dispenser / dropper) */
static int container_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(s, hand, face, hx, hy, hz);
    if (w->is_remote) return 1;
    if (player && tile_try_open(w, x, y, z, player)) player_open_container(player, w, x, y, z, b->id == ID_HOPPER ? 7 : 8);
    return 1;
}
static int side_true(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { UNUSED(b, s, w, x, y, z, side); return 1; }
/* BlockHopper / BlockDispenser .breakBlock: drop the inventory and update comparators */
static void container_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    tile_drop_inventory(w, x, y, z);
    world_update_comparator_output(w, x, y, z, b);
}
static int container_comparator(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, s);
    int v = tile_comparator_output(w, x, y, z);
    return v < 0 ? 0 : v;
}
static FaceShape hopper_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, s, w, x, y, z);
    return side == FACE_UP ? SHAPE_BOWL : SHAPE_UNDEFINED;
}
static BState hopper_from_meta(const Block *b, int meta) {
    Facing f = (Facing)((meta & 7) % 6);
    return bs_with(hopper_with(b->default_state, f), &PROP_ENABLED, (meta & 8) != 8);
}
static int hopper_meta(const Block *b, BState s) { UNUSED(b); return (int)hopper_facing(s) | (bs_get(s, &PROP_ENABLED) == 1 ? 0 : 8); }
static int hopper_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, IGNORE_ENABLED, variant, vlen);
    return 1;
}

static const BlockClass HOPPER = {
    .java_name = "BlockHopper",
    .state_from_meta = hopper_from_meta,
    .meta_from_state = hopper_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .is_top_solid = blk_ret_true,
    .render_type = render_model,
    .add_collision_boxes = hopper_add_boxes,
    .should_side_render = side_true,
    .face_shape = hopper_face_shape,
    .model_location = hopper_model,
    .state_for_placement = hopper_placement,
    .on_activated = container_activated,
    .on_block_added = hopper_added,
    .break_block = container_break,
    .neighbor_changed = hopper_neighbor,
    .has_comparator_output = blk_ret_true,
    .comparator_output = container_comparator,
};

/* ================================================================== BlockDispenser / BlockDropper */
static int dispenser_tick_rate(const Block *b, World *w) { UNUSED(b, w); return 4; }
static int is_full_block_state(BState s) { const Block *b = bs_block(s); return b->cls->is_full_block(b, s); }
static void dispenser_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    if (w->is_remote) return;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    int n = is_full_block_state(world_get_state(w, x, y, z - 1));
    int so = is_full_block_state(world_get_state(w, x, y, z + 1));
    if (f == FACE_NORTH && n && !so) f = FACE_SOUTH;
    else if (f == FACE_SOUTH && so && !n) f = FACE_NORTH;
    else {
        int we = is_full_block_state(world_get_state(w, x - 1, y, z));
        int ea = is_full_block_state(world_get_state(w, x + 1, y, z));
        if (f == FACE_WEST && we && !ea) f = FACE_EAST;
        else if (f == FACE_EAST && ea && !we) f = FACE_WEST;
    }
    world_set_state(w, x, y, z, bs_with(bs_with(s, &PROP_FACING, f), &PROP_TRIGGERED, 0), SET_SEND_TO_CLIENT);
}
static void dispenser_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    int powered = world_is_block_powered(w, x, y, z) || world_is_block_powered(w, x, y + 1, z);
    int triggered = bs_get(s, &PROP_TRIGGERED) == 1;
    if (powered && !triggered) {
        world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
        world_set_state(w, x, y, z, bs_with(s, &PROP_TRIGGERED, 1), SET_NO_RERENDER);
    } else if (!powered && triggered) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_TRIGGERED, 0), SET_NO_RERENDER);
    }
}
/* BlockDispenser.updateTick / BlockDropper.updateTick -> dispense (dispense.c holds TileEntityDispenser and
 * the IBehaviorDispenseItem registry). */
static void dispenser_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(s, r);
    if (w->is_remote) return;
    block_dispense(w, x, y, z, b->id == ID_DROPPER);
}
static BState dispenser_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, face, hx, hy, hz, meta);
    Facing f = placer ? entity_direction_from_living(x, y, z, placer) : FACE_NORTH;
    return bs_with(bs_with(b->default_state, &PROP_FACING, f), &PROP_TRIGGERED, 0);
}
static void dispenser_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(b, st);
    if (!placer) return;
    world_set_state(w, x, y, z, bs_with(s, &PROP_FACING, entity_direction_from_living(x, y, z, placer)), SET_SEND_TO_CLIENT);
}
static BState facing6_from_meta_trig(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_FACING, (meta & 7) % 6), &PROP_TRIGGERED, (meta & 8) != 0);
}
static int facing6_meta_trig(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_TRIGGERED) == 1 ? 8 : 0); }
static int dispenser_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, IGNORE_TRIGGERED, variant, vlen);
    return 1;
}

#define DISPENSER_COMMON \
    .state_from_meta = facing6_from_meta_trig, \
    .meta_from_state = facing6_meta_trig, \
    .render_type = render_model, \
    .model_location = dispenser_model, \
    .state_for_placement = dispenser_placement, \
    .on_placed_by = dispenser_placed_by, \
    .on_activated = container_activated, \
    .on_block_added = dispenser_added, \
    .break_block = container_break, \
    .neighbor_changed = dispenser_neighbor, \
    .update_tick = dispenser_tick, \
    .tick_rate = dispenser_tick_rate, \
    .has_comparator_output = blk_ret_true, \
    .comparator_output = container_comparator

static const BlockClass DISPENSER = { .java_name = "BlockDispenser", DISPENSER_COMMON };
static const BlockClass DROPPER = { .java_name = "BlockDropper", DISPENSER_COMMON };

/* ================================================================== BlockCommandBlock + TileEntityCommandBlock
 * Tile NBT (CommandBlockBaseLogic / TileEntityCommandBlock.writeToNBT): Command, SuccessCount, CustomName,
 * TrackOutput, LastOutput, UpdateLastExecution, LastExecution, powered, conditionMet, auto.
 * Mode by block: command_block REDSTONE, repeating_command_block AUTO, chain_command_block SEQUENCE. */
enum { ID_CHAIN_COMMAND_BLOCK_ = 211 };
enum { CMD_SEQUENCE, CMD_AUTO, CMD_REDSTONE };

/* Runs one command for a command block (the server's ICommandManager.executeCommand with the block as sender);
 * returns the success count and may write the output text (LastOutput JSON) into out. Registered by the owner of
 * the command system; NULL = no command manager, every trigger reports 0 successes. */
int (*g_command_block_hook)(World *w, int x, int y, int z, const char *command, char *out, int out_len);

static int is_command_block_id(int id) { return id == ID_COMMAND_BLOCK || id == ID_REPEATING_COMMAND_BLOCK || id == ID_CHAIN_COMMAND_BLOCK_; }
static int cmd_mode(World *w, int x, int y, int z) {
    int id = BS_ID(world_get_state(w, x, y, z));
    return id == ID_REPEATING_COMMAND_BLOCK ? CMD_AUTO : id == ID_CHAIN_COMMAND_BLOCK_ ? CMD_SEQUENCE : CMD_REDSTONE;
}
static int cmd_flag(World *w, int x, int y, int z, const char *name) { return tile_int_field(w, x, y, z, name, 0) != 0; }
static void cmd_set_flag(World *w, int x, int y, int z, const char *name, int v) { tile_set_int_field(w, x, y, z, TAG_BYTE, name, v != 0); }
static int cmd_success(World *w, int x, int y, int z) { return tile_int_field(w, x, y, z, "SuccessCount", 0); }
static void cmd_set_success(World *w, int x, int y, int z, int n) { tile_set_int_field(w, x, y, z, TAG_INT, "SuccessCount", n); }
static int cmd_conditional(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    return is_command_block_id(BS_ID(s)) && bs_get(s, &PROP_CONDITIONAL) == 1;
}
/* TileEntityCommandBlock.setConditionMet */
static int cmd_set_condition_met(World *w, int x, int y, int z) {
    int met = 1;
    if (cmd_conditional(w, x, y, z)) {
        Facing o = FACE_OPPOSITE[bs_get(world_get_state(w, x, y, z), &PROP_FACING)];
        int bx = x + FACE_DX[o], by = y + FACE_DY[o], bz = z + FACE_DZ[o];
        met = is_command_block_id(BS_ID(world_get_state(w, bx, by, bz))) && cmd_success(w, bx, by, bz) > 0;
    }
    cmd_set_flag(w, x, y, z, "conditionMet", met);
    return met;
}
/* CommandBlockBaseLogic.trigger, on the tile's NBT (readFromNBT / writeToNBT folded in): lastExecution is the saved
 * LastExecution only while UpdateLastExecution is set (else -1), and a second trigger in the same world tick does
 * nothing. "Searge" (any case) answers #itzlipofutzli with SuccessCount 1 and leaves LastExecution alone. Otherwise
 * lastOutput is cleared, the whole stored command runs (no length limit), SuccessCount is its result and, while
 * TrackOutput, the last message it sent becomes LastOutput; LastExecution is the world time, written only when
 * UpdateLastExecution is set and it is above 0. LastOutput is only written while TrackOutput is set. */
static int cmd_trigger(World *w, int x, int y, int z) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t || w->is_remote) return 0;
    int64_t now = w->info.total_time;
    int update_last = nbt_get(t, "UpdateLastExecution") ? nbt_int(t, "UpdateLastExecution", 1) != 0 : 1;
    int64_t last = update_last && nbt_get(t, "LastExecution") ? nbt_int(t, "LastExecution", -1) : -1;
    if (now == last) return 0;
    int track = nbt_int(t, "TrackOutput", 1) != 0;
    char *cmd = xstrdup(nbt_string(t, "Command", ""));
    static const char searge[] = "searge";
    int is_searge = strlen(cmd) == 6;
    for (int i = 0; is_searge && i < 6; i++) if ((cmd[i] | 0x20) != searge[i]) is_searge = 0;   /* equalsIgnoreCase */
    if (is_searge) {
        free(cmd);
        if (track) nbt_set_string(t, "LastOutput", "{\"text\":\"#itzlipofutzli\"}");
        nbt_set_int(t, TAG_INT, "SuccessCount", 1);
        Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
        if (c) c->is_modified = 1;
        return 1;
    }
    nbt_remove(t, "LastOutput");   /* this.lastOutput = null */
    int n = 0;
    if (g_command_block_hook) {
        char out[1024] = "";
        n = g_command_block_hook(w, x, y, z, cmd, out, (int)sizeof out);
        t = tile_get(w, x, y, z);   /* the command may have changed the world */
        if (!t) { free(cmd); return 1; }
        if (out[0] && track) nbt_set_string(t, "LastOutput", out);
    }
    free(cmd);
    nbt_set_int(t, TAG_INT, "SuccessCount", n);
    if (update_last && now > 0) nbt_set_int(t, TAG_LONG, "LastExecution", now);
    else nbt_remove(t, "LastExecution");
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
    return 1;
}
/* BlockCommandBlock.executeChain: chain command blocks in front, following each one's facing */
static void cmd_execute_chain(World *w, int x, int y, int z, Facing f) {
    int n = gamerule_int(w, "maxCommandChainLength", 65536);   /* GameRules.getInt */
    while (n-- > 0) {
        x += FACE_DX[f]; y += FACE_DY[f]; z += FACE_DZ[f];
        BState s = world_get_state(w, x, y, z);
        if (BS_ID(s) != ID_CHAIN_COMMAND_BLOCK_ || !tile_get_or_create(w, x, y, z)) break;
        if (cmd_flag(w, x, y, z, "powered") || cmd_flag(w, x, y, z, "auto")) {
            if (cmd_set_condition_met(w, x, y, z)) {
                if (!cmd_trigger(w, x, y, z)) break;
                world_update_comparator_output(w, x, y, z, bs_block(s));
            } else if (cmd_conditional(w, x, y, z)) {
                cmd_set_success(w, x, y, z, 0);
            }
        }
        f = (Facing)bs_get(s, &PROP_FACING);
    }
}
/* BlockCommandBlock.execute */
static void cmd_execute(World *w, int x, int y, int z, BState s) {
    Nbt *t = tile_get(w, x, y, z);
    const char *c = t ? nbt_string(t, "Command", "") : "";
    if (c && c[0]) cmd_trigger(w, x, y, z);
    else cmd_set_success(w, x, y, z, 0);
    cmd_execute_chain(w, x, y, z, (Facing)bs_get(s, &PROP_FACING));
}
static int command_tick_rate(const Block *b, World *w) { UNUSED(b, w); return 1; }
static void command_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(s, from, fx, fy, fz);
    if (w->is_remote || !tile_get_or_create(w, x, y, z)) return;
    int p = world_is_block_powered(w, x, y, z), was = cmd_flag(w, x, y, z, "powered");
    cmd_set_flag(w, x, y, z, "powered", p);
    if (was || cmd_flag(w, x, y, z, "auto") || cmd_mode(w, x, y, z) == CMD_SEQUENCE) return;
    if (p) {
        cmd_set_condition_met(w, x, y, z);
        world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
    }
}
static void command_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (w->is_remote || !tile_get_or_create(w, x, y, z)) return;
    int mode = cmd_mode(w, x, y, z), met = cmd_flag(w, x, y, z, "conditionMet");
    if (mode == CMD_AUTO) {
        cmd_set_condition_met(w, x, y, z);
        if (met) cmd_execute(w, x, y, z, s);
        else if (cmd_conditional(w, x, y, z)) cmd_set_success(w, x, y, z, 0);
        if (cmd_flag(w, x, y, z, "powered") || cmd_flag(w, x, y, z, "auto"))
            world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
    } else if (mode == CMD_REDSTONE) {
        if (met) cmd_execute(w, x, y, z, s);
        else if (cmd_conditional(w, x, y, z)) cmd_set_success(w, x, y, z, 0);
    }
    world_update_comparator_output(w, x, y, z, b);
}
/* BlockCommandBlock.onBlockPlacedBy (name / TrackOutput / auto are copied by tileentity.c tile_entity_apply_item);
 * a chain block takes its powered flag now, and an auto block that is not a chain block starts ticking
 * (TileEntityCommandBlock.setAuto, as reached through readFromNBT for a BlockEntityTag). */
static void command_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(s, placer, st);
    if (w->is_remote || !tile_get_or_create(w, x, y, z)) return;
    int mode = cmd_mode(w, x, y, z);
    if (mode == CMD_SEQUENCE) cmd_set_flag(w, x, y, z, "powered", world_is_block_powered(w, x, y, z));
    else if (cmd_flag(w, x, y, z, "auto") && !cmd_flag(w, x, y, z, "powered")) {
        cmd_set_condition_met(w, x, y, z);
        world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
    }
}
static int command_comparator(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s); return cmd_success(w, x, y, z); }
/* onBlockActivated: EntityPlayer.canUseCommandBlock (creative + op level 2) opens GuiCommandBlock */
enum { GUI_COMMAND_BLOCK_ = 30 };
static int command_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(b, s, hand, face, hx, hy, hz);
    if (!player || !player_can_use_command_block(player) || !tile_get_or_create(w, x, y, z)) return 0;
    /* displayGuiCommandBlock: the client's EntityPlayerSP opens GuiCommandBlock, the server's EntityPlayerMP sends the
     * tile entity (server_window.c) */
    player_open_container(player, w, x, y, z, GUI_COMMAND_BLOCK_);
    return 1;
}
static int quantity_zero(const Block *b, BState s, int fortune, JRandom *r) { UNUSED(b, s, fortune, r); return 0; }
static BState command_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_FACING, (meta & 7) % 6), &PROP_CONDITIONAL, (meta & 8) != 0);
}
static int command_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_CONDITIONAL) == 1 ? 8 : 0); }
static BState command_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, face, hx, hy, hz, meta);
    Facing f = placer ? entity_direction_from_living(x, y, z, placer) : FACE_NORTH;
    return bs_with(bs_with(b->default_state, &PROP_FACING, f), &PROP_CONDITIONAL, 0);
}

static const BlockClass COMMAND_BLOCK = {
    .java_name = "BlockCommandBlock",
    .state_from_meta = command_from_meta,
    .meta_from_state = command_meta,
    .render_type = render_model,
    .state_for_placement = command_placement,
    .on_activated = command_activated,
    .on_placed_by = command_placed_by,
    .neighbor_changed = command_neighbor,
    .update_tick = command_tick,
    .tick_rate = command_tick_rate,
    .quantity_dropped = quantity_zero,
    .has_comparator_output = blk_ret_true,
    .comparator_output = command_comparator,
};

/* ================================================================== pistons
 * BlockPistonBase / BlockPistonExtension / BlockPistonMoving with BlockPistonStructureHelper and TileEntityPiston
 * (moving blocks animate over two tile ticks, push and launch entities, and can be dropped by short pulses). */
enum { PUSH_NORMAL = 0, PUSH_DESTROY = 1, PUSH_BLOCK = 2, PUSH_IGNORE = 3, PUSH_ONLY = 4 };
static int is_rail_id(int id) { return id == ID_RAIL || id == ID_GOLDEN_RAIL || id == ID_DETECTOR_RAIL || id == ID_ACTIVATOR_RAIL; }
/* Block.getPushReaction with the vanilla overrides */
static int push_reaction(BState s) {
    int id = BS_ID(s);
    if (id == ID_BED || id == ID_WOODEN_DOOR || id == ID_IRON_DOOR || (id >= 193 && id <= 197) ||
        id == ID_STONE_PRESSURE_PLATE || id == ID_WOODEN_PRESSURE_PLATE || id == ID_LIGHT_WEIGHTED_PLATE ||
        id == ID_HEAVY_WEIGHTED_PLATE || (id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX) || id == 217 /* structure_void */)
        return PUSH_DESTROY;
    if (id == ID_END_ROD || id == ID_ICE || id == ID_FROSTED_ICE || is_rail_id(id)) return PUSH_NORMAL;
    if (id >= 235 && id <= 250) return PUSH_ONLY; /* glazed terracotta */
    return blk_material(s)->push_reaction;
}
static int is_piston_base_id(int id) { return id == ID_PISTON || id == ID_STICKY_PISTON; }
/* BlockPistonBase.canPush */
static int piston_can_push(BState s, World *w, int x, int y, int z, Facing dir, int destroy_ok, Facing dir2) {
    const Block *b = bs_block(s);
    if (b->id == ID_OBSIDIAN) return 0;
    if (!wb_contains_block(world_border(w), x, z)) return 0;   /* nothing outside the world border moves */
    if (y < 0 || (dir == FACE_DOWN && y == 0)) return 0;
    if (y > WORLD_HEIGHT - 1 || (dir == FACE_UP && y == WORLD_HEIGHT - 1)) return 0;
    if (is_piston_base_id(b->id)) {
        if (bs_get(s, &PROP_EXTENDED) == 1) return 0;
    } else {
        if (b->cls->block_hardness(b, s, w, x, y, z) == -1.0f) return 0;
        switch (push_reaction(s)) {
        case PUSH_BLOCK: return 0;
        case PUSH_DESTROY: return destroy_ok;
        case PUSH_ONLY: return dir == dir2;
        default: break;
        }
    }
    return !(b->flags & BF_HAS_TILE_ENTITY);
}

/* ---- BlockPistonStructureHelper */
#define PISTON_MAX_DESTROY 128
typedef struct {
    World *w;
    int px, py, pz;          /* piston */
    int bx, by, bz;          /* blockToMove */
    Facing dir;              /* moveDirection */
    IPos move[16]; int nmove;
    IPos destroy[PISTON_MAX_DESTROY]; int ndestroy;
} PistonHelper;
static void ph_init(PistonHelper *h, World *w, int x, int y, int z, Facing f, int extending) {
    memset(h, 0, sizeof *h);
    h->w = w; h->px = x; h->py = y; h->pz = z;
    if (extending) { h->dir = f; h->bx = x + FACE_DX[f]; h->by = y + FACE_DY[f]; h->bz = z + FACE_DZ[f]; }
    else { h->dir = FACE_OPPOSITE[f]; h->bx = x + 2 * FACE_DX[f]; h->by = y + 2 * FACE_DY[f]; h->bz = z + 2 * FACE_DZ[f]; }
}
static int ph_index_of(PistonHelper *h, int x, int y, int z) {
    for (int i = 0; i < h->nmove; i++) if (h->move[i].x == x && h->move[i].y == y && h->move[i].z == z) return i;
    return -1;
}
static void ph_add_move(PistonHelper *h, int x, int y, int z) {
    if (h->nmove < 16) { IPos p = {x, y, z}; h->move[h->nmove++] = p; }
}
static void ph_add_destroy(PistonHelper *h, int x, int y, int z) {
    if (h->ndestroy < PISTON_MAX_DESTROY) { IPos p = {x, y, z}; h->destroy[h->ndestroy++] = p; }
}
static int ph_is_piston(PistonHelper *h, int x, int y, int z) { return x == h->px && y == h->py && z == h->pz; }
static void ph_reorder(PistonHelper *h, int n, int n2) {
    IPos tmp[16];
    int k = 0, size = h->nmove;
    for (int i = 0; i < n2; i++) tmp[k++] = h->move[i];
    for (int i = size - n; i < size; i++) tmp[k++] = h->move[i];
    for (int i = n2; i < size - n; i++) tmp[k++] = h->move[i];
    memcpy(h->move, tmp, sizeof(IPos) * (size_t)k);
}
static int ph_branch(PistonHelper *h, IPos p);
static int ph_line(PistonHelper *h, int x, int y, int z, Facing dir) {
    World *w = h->w;
    BState s = world_get_state(w, x, y, z);
    if (blk_material(s) == &MAT_AIR) return 1;
    if (!piston_can_push(s, w, x, y, z, h->dir, 0, dir)) return 1;
    if (ph_is_piston(h, x, y, z)) return 1;
    if (ph_index_of(h, x, y, z) >= 0) return 1;
    int n2 = 1;
    if (n2 + h->nmove > 12) return 0;
    Facing back = FACE_OPPOSITE[h->dir];
    while (BS_ID(s) == ID_SLIME) {
        int qx = x + FACE_DX[back] * n2, qy = y + FACE_DY[back] * n2, qz = z + FACE_DZ[back] * n2;
        s = world_get_state(w, qx, qy, qz);
        if (blk_material(s) == &MAT_AIR || !piston_can_push(s, w, qx, qy, qz, h->dir, 0, back) || ph_is_piston(h, qx, qy, qz)) break;
        if (++n2 + h->nmove > 12) return 0;
    }
    int n3 = 0;
    for (int n = n2 - 1; n >= 0; --n) {
        ph_add_move(h, x + FACE_DX[back] * n, y + FACE_DY[back] * n, z + FACE_DZ[back] * n);
        ++n3;
    }
    for (int n = 1;; ++n) {
        int qx = x + FACE_DX[h->dir] * n, qy = y + FACE_DY[h->dir] * n, qz = z + FACE_DZ[h->dir] * n;
        int n4 = ph_index_of(h, qx, qy, qz);
        if (n4 > -1) {
            ph_reorder(h, n3, n4);
            for (int i = 0; i <= n4 + n3; ++i) {
                IPos p4 = h->move[i];
                if (BS_ID(world_get_state(w, p4.x, p4.y, p4.z)) == ID_SLIME && !ph_branch(h, p4)) return 0;
            }
            return 1;
        }
        s = world_get_state(w, qx, qy, qz);
        if (blk_material(s) == &MAT_AIR) return 1;
        if (!piston_can_push(s, w, qx, qy, qz, h->dir, 1, h->dir) || ph_is_piston(h, qx, qy, qz)) return 0;
        if (push_reaction(s) == PUSH_DESTROY) { ph_add_destroy(h, qx, qy, qz); return 1; }
        if (h->nmove >= 12) return 0;
        ph_add_move(h, qx, qy, qz);
        ++n3;
    }
}
static int ph_branch(PistonHelper *h, IPos p) {
    for (int f = 0; f < 6; f++) {
        if (axis_of((Facing)f) == axis_of(h->dir)) continue;
        if (!ph_line(h, p.x + FACE_DX[f], p.y + FACE_DY[f], p.z + FACE_DZ[f], (Facing)f)) return 0;
    }
    return 1;
}
static int ph_can_move(PistonHelper *h) {
    h->nmove = 0; h->ndestroy = 0;
    BState s = world_get_state(h->w, h->bx, h->by, h->bz);
    if (!piston_can_push(s, h->w, h->bx, h->by, h->bz, h->dir, 0, h->dir)) {
        if (push_reaction(s) == PUSH_DESTROY) { ph_add_destroy(h, h->bx, h->by, h->bz); return 1; }
        return 0;
    }
    if (!ph_line(h, h->bx, h->by, h->bz, h->dir)) return 0;
    for (int i = 0; i < h->nmove; i++) {
        IPos p = h->move[i];
        if (BS_ID(world_get_state(h->w, p.x, p.y, p.z)) == ID_SLIME && !ph_branch(h, p)) return 0;
    }
    return 1;
}

/* ---- TileEntityPiston
 * Lives as the tile NBT of a piston_extension: blockId / blockData (pistonState), facing, progress (lastProgress),
 * extending, source (shouldHeadBeRendered). progress / lastProgress are kept in memory by tile_tick.c; the update runs
 * from tile_entities_tick, so a moved block becomes real on the second tile tick after the block event (0 -> 0.5 -> 1
 * -> placed), and entities in the way are pushed. */
enum { MOVER_PISTON = 2 };   /* MoverType.PISTON ordinal (SELF, PLAYER, PISTON, SHULKER_BOX, SHULKER) */

/* TileEntityPiston.MOVING_ENTITY: the direction of the push in progress, so the moving block itself does not stop
 * the entity it is pushing (addCollissionAABBs). -1 = none. A ThreadLocal in vanilla too: the integrated server and the
 * client both run piston tile updates at once. */
static SC_THREAD_LOCAL int g_piston_moving_dir = -1;

typedef struct { BState state; Facing facing; int extending, source; float progress, last; } PistonTile;

/* BlockPistonMoving.getTilePistonAt */
extern SC_THREAD_LOCAL int g_collision_state_is_actual;   /* blocks_shapes.c: addCollisionBoxToList's isActualState */
static int piston_tile_get(World *w, int x, int y, int z, PistonTile *pt) {
    if (BS_ID(world_get_state(w, x, y, z)) != ID_PISTON_EXTENSION) return 0;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return 0;
    const char *id = nbt_string(t, "id", "");
    if (strcmp(id, "minecraft:piston") != 0 && strcmp(id, "Piston") != 0) return 0;
    /* TileEntityPiston.pistonState: the actual state doMove captured (fence arms, stair shape), kept while the tile
     * lives; a tile read from NBT has the metadata state (readFromNBT) */
    if (!tile_piston_actual(w, x, y, z, &pt->state))
        pt->state = block_state_from_meta((int)nbt_int(t, "blockId", 0), (int)nbt_int(t, "blockData", 0));
    int f = (int)(nbt_int(t, "facing", 0) % 6);
    pt->facing = (Facing)(f < 0 ? -f : f);                                  /* EnumFacing.byIndex */
    pt->extending = nbt_int(t, "extending", 0) != 0;
    pt->source = nbt_int(t, "source", 0) != 0;
    tile_piston_progress(w, x, y, z, &pt->last, &pt->progress);
    return 1;
}
/* BlockPistonMoving.createTilePiston + World.setTileEntity */
static void piston_tile_create(World *w, int x, int y, int z, BState state, Facing f, int extending, int source) {
    tile_remove(w, x, y, z);
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;
    int id, meta = block_state_to_legacy(state, &id);
    nbt_set_int(t, TAG_INT, "blockId", id);
    nbt_set_int(t, TAG_INT, "blockData", meta);
    nbt_set_int(t, TAG_INT, "facing", (int)f);
    nbt_set_double(t, TAG_FLOAT, "progress", 0.0);
    nbt_set_int(t, TAG_BYTE, "extending", extending != 0);
    nbt_set_int(t, TAG_BYTE, "source", source != 0);
    tile_piston_set_progress(w, x, y, z, 0.0f, 0.0f);
    tile_piston_set_actual(w, x, y, z, state);
}
static float pt_extended_progress(const PistonTile *pt, float p) { return pt->extending ? p - 1.0f : 1.0f - p; }
/* getCollisionRelatedBlockState */
static BState pt_collision_state(const PistonTile *pt) {
    if (!pt->extending && pt->source)
        return bs_with(bs_with(block_by_id(ID_PISTON_HEAD)->default_state, &PROP_PISTON_TYPE, BS_ID(pt->state) == ID_STICKY_PISTON),
                       &PROP_FACING, bs_get(pt->state, &PROP_FACING));
    return pt->state;
}
static AABB aabb_union2(AABB a, AABB b) {
    return aabb(a.minX < b.minX ? a.minX : b.minX, a.minY < b.minY ? a.minY : b.minY, a.minZ < b.minZ ? a.minZ : b.minZ,
                a.maxX > b.maxX ? a.maxX : b.maxX, a.maxY > b.maxY ? a.maxY : b.maxY, a.maxZ > b.maxZ ? a.maxZ : b.maxZ);
}
/* TileEntityPiston.getAABB(world, pos, progress): local coordinates */
static AABB pt_aabb_at(World *w, int x, int y, int z, const PistonTile *pt, float p) {
    float f = pt_extended_progress(pt, p);
    BState s = pt_collision_state(pt);
    const Block *b = bs_block(s);
    AABB box = b->cls->bounding_box(b, s, w, x, y, z);
    return aabb_offset(box, (double)(f * (float)FACE_DX[pt->facing]), (double)(f * (float)FACE_DY[pt->facing]),
                       (double)(f * (float)FACE_DZ[pt->facing]));
}
static AABB pt_aabb(World *w, int x, int y, int z, const PistonTile *pt) {
    return aabb_union2(pt_aabb_at(w, x, y, z, pt, pt->progress), pt_aabb_at(w, x, y, z, pt, pt->last));
}

static double pt_movement(AABB a, Facing f, AABB b) {   /* getMovement / getDeltaX|Y|Z */
    int pos = FACE_DX[f] + FACE_DY[f] + FACE_DZ[f] > 0;
    if (FACE_DX[f]) return pos ? a.maxX - b.minX : b.maxX - a.minX;
    if (FACE_DZ[f]) return pos ? a.maxZ - b.minZ : b.maxZ - a.minZ;
    return pos ? a.maxY - b.minY : b.maxY - a.minY;
}
static AABB pt_movement_area(AABB a, Facing f, double d) {   /* getMovementArea */
    double d2 = d * (double)(FACE_DX[f] + FACE_DY[f] + FACE_DZ[f]);
    double lo = d2 < 0.0 ? d2 : 0.0, hi = d2 > 0.0 ? d2 : 0.0;
    switch (f) {
    case FACE_WEST: return aabb(a.minX + lo, a.minY, a.minZ, a.minX + hi, a.maxY, a.maxZ);
    case FACE_EAST: return aabb(a.maxX + lo, a.minY, a.minZ, a.maxX + hi, a.maxY, a.maxZ);
    case FACE_DOWN: return aabb(a.minX, a.minY + lo, a.minZ, a.maxX, a.minY + hi, a.maxZ);
    case FACE_NORTH: return aabb(a.minX, a.minY, a.minZ + lo, a.maxX, a.maxY, a.minZ + hi);
    case FACE_SOUTH: return aabb(a.minX, a.minY, a.maxZ + lo, a.maxX, a.maxY, a.maxZ + hi);
    default: return aabb(a.minX, a.maxY + lo, a.minZ, a.maxX, a.maxY + hi, a.maxZ);
    }
}
/* World.getEntitiesWithinAABBExcludingEntity's EntitySelectors.NOT_SPECTATING, and Entity.getPushReaction() !=
 * IGNORE: an area effect cloud and a marker armour stand (whose preventEntitySpawning is off) stay where they are */
static int pt_pushable(Entity *e, void *ctx) {
    UNUSED(ctx);
    if (e->kind == ENT_PLAYER && entity_is_spectator(e)) return 0;
    if (entity_is_type(e, "area_effect_cloud")) return 0;
    return !(entity_is_type(e, "armor_stand") && !e->prevent_spawning);
}
static void pt_entity_move(Entity *e, Facing dir, double d, Facing along) {
    g_piston_moving_dir = (int)dir;
    entity_move(e, MOVER_PISTON, d * FACE_DX[along], d * FACE_DY[along], d * FACE_DZ[along]);
    g_piston_moving_dir = -1;
}
/* fixEntityWithinPistonBase */
static void pt_fix_within_base(int x, int y, int z, Entity *e, Facing dir, double d) {
    AABB eb = e->bb, full = aabb(x, y, z, x + 1, y + 1, z + 1);
    if (!aabb_intersects(eb, full)) return;
    Facing o = FACE_OPPOSITE[dir];
    AABB in = aabb(eb.minX > full.minX ? eb.minX : full.minX, eb.minY > full.minY ? eb.minY : full.minY,
                   eb.minZ > full.minZ ? eb.minZ : full.minZ, eb.maxX < full.maxX ? eb.maxX : full.maxX,
                   eb.maxY < full.maxY ? eb.maxY : full.maxY, eb.maxZ < full.maxZ ? eb.maxZ : full.maxZ);
    double d3 = pt_movement(full, o, eb) + 0.01, d2 = pt_movement(full, o, in) + 0.01;
    if (fabs(d3 - d2) < 0.01) {
        d3 = (d3 < d ? d3 : d) + 0.01;
        pt_entity_move(e, dir, d3, o);
    }
}
/* pt_move_entities' entity list, per thread (freed by blocks_redstone_thread_exit when the thread ends) */
static SC_THREAD_LOCAL Entity **t_push_ents;
static SC_THREAD_LOCAL int t_push_cap;

void blocks_redstone_thread_exit(void) {   /* world.h */
    free(t_push_ents);
    t_push_ents = NULL;
    t_push_cap = 0;
}

/* TileEntityPiston.moveCollidedEntities(f) */
static void pt_move_entities(World *w, int x, int y, int z, const PistonTile *pt, float fnew) {
    Facing dir = pt->extending ? pt->facing : FACE_OPPOSITE[pt->facing];
    double d = (double)(fnew - pt->progress);
    BState cs = pt_collision_state(pt);
    const Block *cb = bs_block(cs);
    BoxList list = {0};
    g_collision_state_is_actual = 1;                    /* addCollisionBoxToList(..., true) at BlockPos.ORIGIN */
    cb->cls->add_collision_boxes(cb, cs, w, 0, 0, 0, aabb(0, 0, 0, 1, 1, 1), &list);
    g_collision_state_is_actual = 0;
    if (list.count == 0) { free(list.boxes); return; }
    AABB mm = aabb(0, 0, 0, 1, 1, 1);                          /* getMinMaxPiecesAABB */
    for (int i = 0; i < list.count; i++) mm = aabb_union2(mm, list.boxes[i]);
    double ep = (double)pt_extended_progress(pt, pt->progress);   /* moveByPositionAndProgress */
    double ox = x + ep * FACE_DX[pt->facing], oy = y + ep * FACE_DY[pt->facing], oz = z + ep * FACE_DZ[pt->facing];
    AABB moved = aabb_offset(mm, ox, oy, oz);
    AABB area = aabb_union2(pt_movement_area(moved, dir, d), moved);
    Entity **ents = t_push_ents;   /* per thread: the client's and the integrated server's tile ticks run at once */
    int cap = t_push_cap;
    if (!cap) { cap = 128; ents = xmalloc(sizeof *ents * (size_t)cap); }
    int n;
    while ((n = world_entities_in_aabb(w, NULL, area, pt_pushable, NULL, ents, cap)) == cap) {   /* every one of them */
        cap *= 2;
        ents = xrealloc(ents, sizeof *ents * (size_t)cap);
    }
    t_push_ents = ents;
    t_push_cap = cap;
    int slime = BS_ID(pt->state) == ID_SLIME;
    for (int i = 0; i < n; i++) {
        Entity *e = ents[i];
        if (slime) {
            if (FACE_DX[dir]) e->motionX = FACE_DX[dir];
            else if (FACE_DY[dir]) e->motionY = FACE_DY[dir];
            else e->motionZ = FACE_DZ[dir];
        }
        double d2 = 0.0;
        for (int j = 0; j < list.count; j++) {
            AABB a3 = pt_movement_area(aabb_offset(list.boxes[j], ox, oy, oz), dir, d);
            if (!aabb_intersects(a3, e->bb)) continue;
            double m = pt_movement(a3, dir, e->bb);
            if (m > d2) d2 = m;
            if (d2 >= d) break;
        }
        if (d2 <= 0.0) continue;
        d2 = (d2 < d ? d2 : d) + 0.01;
        pt_entity_move(e, dir, d2, dir);
        if (pt->extending || !pt->source) continue;
        pt_fix_within_base(x, y, z, e, dir, d);
    }
    free(list.boxes);
}
/* TileEntityPiston.clearPistonTileEntity */
static void piston_clear_tile(World *w, int x, int y, int z) {
    PistonTile pt;
    if (!piston_tile_get(w, x, y, z, &pt) || !(pt.last < 1.0f)) return;
    tile_remove(w, x, y, z);
    if (BS_ID(world_get_state(w, x, y, z)) == ID_PISTON_EXTENSION) {
        world_set_state(w, x, y, z, pt.state, SET_DEFAULT);
        world_neighbor_changed(w, x, y, z, bs_block(pt.state), x, y, z);
    }
}
/* TileEntityPiston.update */
void block_piston_tile_update(World *w, int x, int y, int z) {
    PistonTile pt;
    if (!piston_tile_get(w, x, y, z, &pt)) return;
    pt.last = pt.progress;
    if (pt.last >= 1.0f) {
        tile_remove(w, x, y, z);
        if (BS_ID(world_get_state(w, x, y, z)) == ID_PISTON_EXTENSION) {
            world_set_state(w, x, y, z, pt.state, SET_DEFAULT);
            /* (misc sweep) a client's copy puts the block down too; the neighbour updates that follow do nothing
             * on a client in vanilla (every neighborChanged it can reach tests isRemote), and are not run there */
            if (!w->is_remote) world_neighbor_changed(w, x, y, z, bs_block(pt.state), x, y, z);
        }
        return;
    }
    tile_piston_set_progress(w, x, y, z, pt.last, pt.progress);
    float f = pt.progress + 0.5f;
    pt_move_entities(w, x, y, z, &pt, f);
    tile_piston_set_progress(w, x, y, z, pt.last, f >= 1.0f ? 1.0f : f);
}

/* ---- BlockPistonBase (b->data_int = isSticky) */
static BState moving_state(Facing f, int sticky) {
    return bs_with(bs_with(block_by_id(ID_PISTON_EXTENSION)->default_state, &PROP_FACING, f), &PROP_PISTON_TYPE, sticky);
}
static int piston_should_extend(World *w, int x, int y, int z, Facing facing) {
    for (int f = 0; f < 6; f++)
        if (f != (int)facing && world_is_side_powered(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], (Facing)f)) return 1;
    if (world_is_side_powered(w, x, y, z, FACE_DOWN)) return 1;
    for (int f = 0; f < 6; f++)
        if (f != FACE_DOWN && world_is_side_powered(w, x + FACE_DX[f], y + 1 + FACE_DY[f], z + FACE_DZ[f], (Facing)f)) return 1;
    return 0;
}
static void piston_check_for_move(const Block *b, World *w, int x, int y, int z, BState s) {
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    int should = piston_should_extend(w, x, y, z, f);
    int extended = bs_get(s, &PROP_EXTENDED) == 1;
    if (should && !extended) {
        PistonHelper h;
        ph_init(&h, w, x, y, z, f, 1);
        if (ph_can_move(&h)) world_add_block_event(w, x, y, z, b, 0, (int)f);
    } else if (!should && extended) {
        world_add_block_event(w, x, y, z, b, 1, (int)f);
    }
}
static int piston_do_move(const Block *b, World *w, int x, int y, int z, Facing f, int extending) {
    if (!extending) set_air(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
    PistonHelper *h = xmalloc(sizeof *h);
    ph_init(h, w, x, y, z, f, extending);
    if (!ph_can_move(h)) { free(h); return 0; }
    BState actual[16];
    for (int i = 0; i < h->nmove; i++) actual[i] = world_get_actual_state(w, h->move[i].x, h->move[i].y, h->move[i].z);
    int n3 = h->nmove + h->ndestroy;
    BState *removed = xmalloc(sizeof(BState) * (size_t)(n3 ? n3 : 1));
    Facing dir2 = extending ? f : FACE_OPPOSITE[f];
    for (int i = h->ndestroy - 1; i >= 0; --i) {
        IPos p = h->destroy[i];
        BState st = world_get_state(w, p.x, p.y, p.z);
        block_drop_as_item(bs_block(st), w, p.x, p.y, p.z, st, 0);
        world_set_state(w, p.x, p.y, p.z, BS_AIR, SET_NO_RERENDER);
        removed[--n3] = st;
    }
    BState moving_plain = bs_with(block_by_id(ID_PISTON_EXTENSION)->default_state, &PROP_FACING, f);
    for (int i = h->nmove - 1; i >= 0; --i) {
        IPos p = h->move[i];
        BState st = world_get_state(w, p.x, p.y, p.z);
        world_set_state(w, p.x, p.y, p.z, BS_AIR, SET_SEND_TO_CLIENT);
        int dx = p.x + FACE_DX[dir2], dy = p.y + FACE_DY[dir2], dz = p.z + FACE_DZ[dir2];
        world_set_state(w, dx, dy, dz, moving_plain, SET_NO_RERENDER);
        piston_tile_create(w, dx, dy, dz, actual[i], f, extending, 0);
        removed[--n3] = st;
    }
    int hx = x + FACE_DX[f], hy = y + FACE_DY[f], hz = z + FACE_DZ[f];
    if (extending) {
        BState head = bs_with(bs_with(block_by_id(ID_PISTON_HEAD)->default_state, &PROP_FACING, f), &PROP_PISTON_TYPE, b->data_int);
        world_set_state(w, hx, hy, hz, moving_state(f, b->data_int), SET_NO_RERENDER);
        piston_tile_create(w, hx, hy, hz, head, f, 1, 1);
    }
    for (int i = h->ndestroy - 1; i >= 0; --i) notify_at(w, h->destroy[i].x, h->destroy[i].y, h->destroy[i].z, bs_block(removed[n3++]));
    for (int i = h->nmove - 1; i >= 0; --i) notify_at(w, h->move[i].x, h->move[i].y, h->move[i].z, bs_block(removed[n3++]));
    if (extending) notify_at(w, hx, hy, hz, block_by_id(ID_PISTON_HEAD));
    free(removed);
    free(h);
    return 1;
}
/* BlockPistonBase.eventReceived. Events raised while it runs (the head or a moved block notifying another piston)
 * are queued by world_add_block_event and run by world_send_queued_block_events after the current batch. */
static int piston_event(const Block *b, BState s, World *w, int x, int y, int z, int id, int param) {
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    if (!w->is_remote) {
        int should = piston_should_extend(w, x, y, z, f);
        if (should && id == 1) { world_set_state(w, x, y, z, bs_with(s, &PROP_EXTENDED, 1), SET_SEND_TO_CLIENT); return 0; }
        if (!should && id == 0) return 0;
    }
    if (id == 0) {
        if (!piston_do_move(b, w, x, y, z, f, 1)) return 0;
        world_set_state(w, x, y, z, bs_with(s, &PROP_EXTENDED, 1), SET_DEFAULT);
        /* World.playSound(null, ...): the server's reaches every client; on a WorldClient it plays nothing */
        float pitch = jr_next_float(&w->rand) * 0.25f + 0.6f;
        if (!w->is_remote) play_at(w, NULL, x, y, z, "block.piston.extend", 0.5f, pitch);
        return 1;
    }
    if (id != 1) return 1;
    /* a head that is still sliding out is finished first (short pulses) */
    piston_clear_tile(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
    world_set_state(w, x, y, z, moving_state(f, b->data_int), SET_DEFAULT);
    piston_tile_create(w, x, y, z, b->cls->state_from_meta(b, param), f, 0, 1);
    if (b->data_int) {
        int qx = x + 2 * FACE_DX[f], qy = y + 2 * FACE_DY[f], qz = z + 2 * FACE_DZ[f];
        BState s2 = world_get_state(w, qx, qy, qz);
        int dropped = 0;
        PistonTile pt;
        /* a block this piston is still pushing out is dropped in place instead of being pulled back (block dropping) */
        if (BS_ID(s2) == ID_PISTON_EXTENSION && piston_tile_get(w, qx, qy, qz, &pt) && pt.facing == f && pt.extending) {
            piston_clear_tile(w, qx, qy, qz);
            dropped = 1;
        }
        if (!dropped && blk_material(s2) != &MAT_AIR && piston_can_push(s2, w, qx, qy, qz, FACE_OPPOSITE[f], 0, f) &&
            (push_reaction(s2) == PUSH_NORMAL || is_piston_base_id(BS_ID(s2))))
            piston_do_move(b, w, x, y, z, f, 0);
    } else {
        set_air(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
    }
    float pitch = jr_next_float(&w->rand) * 0.15f + 0.6f;
    if (!w->is_remote) play_at(w, NULL, x, y, z, "block.piston.contract", 0.5f, pitch);
    return 1;
}
static AABB piston_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    if (bs_get(s, &PROP_EXTENDED) != 1) return aabb(0, 0, 0, 1, 1, 1);
    switch ((Facing)bs_get(s, &PROP_FACING)) {
    case FACE_DOWN: return aabb(0.0, 0.25, 0.0, 1.0, 1.0, 1.0);
    case FACE_NORTH: return aabb(0.0, 0.0, 0.25, 1.0, 1.0, 1.0);
    case FACE_SOUTH: return aabb(0.0, 0.0, 0.0, 1.0, 1.0, 0.75);
    case FACE_WEST: return aabb(0.25, 0.0, 0.0, 1.0, 1.0, 1.0);
    case FACE_EAST: return aabb(0.0, 0.0, 0.0, 0.75, 1.0, 1.0);
    default: return aabb(0.0, 0.0, 0.0, 1.0, 0.75, 1.0);
    }
}
static int piston_top_solid(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_EXTENDED) != 1 || bs_get(s, &PROP_FACING) == FACE_DOWN; }
static void piston_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(st);
    if (placer) world_set_state(w, x, y, z, bs_with(s, &PROP_FACING, entity_direction_from_living(x, y, z, placer)), SET_SEND_TO_CLIENT);
    if (!w->is_remote) piston_check_for_move(b, w, x, y, z, s);
}
static void piston_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!w->is_remote) piston_check_for_move(b, w, x, y, z, s);
}
static void piston_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!w->is_remote) piston_check_for_move(b, w, x, y, z, s); /* getTileEntity(pos) is always null here */
}
static BState piston_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, face, hx, hy, hz, meta);
    Facing f = placer ? entity_direction_from_living(x, y, z, placer) : FACE_NORTH;
    return bs_with(bs_with(b->default_state, &PROP_FACING, f), &PROP_EXTENDED, 0);
}
static int facing_from_meta_nullable(int meta) { int n = meta & 7; return n > 5 ? 0 : n; } /* vanilla: null -> exception */
static BState piston_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_FACING, facing_from_meta_nullable(meta)), &PROP_EXTENDED, (meta & 8) != 0);
}
static int piston_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_EXTENDED) == 1 ? 8 : 0); }
static FaceShape piston_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    s = b->cls->actual_state(b, s, w, x, y, z);
    if (bs_get(s, &PROP_FACING) == (int)FACE_OPPOSITE[side] || bs_get(s, &PROP_EXTENDED) != 1) return SHAPE_SOLID;
    return SHAPE_UNDEFINED;
}

static const BlockClass PISTON_BASE = {
    .java_name = "BlockPistonBase",
    .state_from_meta = piston_from_meta,
    .meta_from_state = piston_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .is_top_solid = piston_top_solid,
    .bounding_box = piston_bb,
    .face_shape = piston_face_shape,
    .state_for_placement = piston_placement,
    .on_placed_by = piston_placed_by,
    .on_block_added = piston_added,
    .neighbor_changed = piston_neighbor,
    .event_received = piston_event,
};

/* ---- BlockPistonExtension (piston_head) */
static AABB head_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch ((Facing)bs_get(s, &PROP_FACING)) {
    case FACE_UP: return aabb(0.0, 0.75, 0.0, 1.0, 1.0, 1.0);
    case FACE_NORTH: return aabb(0.0, 0.0, 0.0, 1.0, 1.0, 0.25);
    case FACE_SOUTH: return aabb(0.0, 0.0, 0.75, 1.0, 1.0, 1.0);
    case FACE_WEST: return aabb(0.0, 0.0, 0.0, 0.25, 1.0, 1.0);
    case FACE_EAST: return aabb(0.75, 0.0, 0.0, 1.0, 1.0, 1.0);
    default: return aabb(0.0, 0.0, 0.0, 1.0, 0.25, 1.0);
    }
}
static AABB head_arm(BState s) {
    int sh = bs_get(s, &PROP_SHORT) == 1;
    switch ((Facing)bs_get(s, &PROP_FACING)) {
    case FACE_UP: return sh ? aabb(0.375, 0.0, 0.375, 0.625, 0.75, 0.625) : aabb(0.375, -0.25, 0.375, 0.625, 0.75, 0.625);
    case FACE_NORTH: return sh ? aabb(0.375, 0.375, 0.25, 0.625, 0.625, 1.0) : aabb(0.375, 0.375, 0.25, 0.625, 0.625, 1.25);
    case FACE_SOUTH: return sh ? aabb(0.375, 0.375, 0.0, 0.625, 0.625, 0.75) : aabb(0.375, 0.375, -0.25, 0.625, 0.625, 0.75);
    case FACE_WEST: return sh ? aabb(0.25, 0.375, 0.375, 1.0, 0.625, 0.625) : aabb(0.25, 0.375, 0.375, 1.25, 0.625, 0.625);
    case FACE_EAST: return sh ? aabb(0.0, 0.375, 0.375, 0.75, 0.625, 0.625) : aabb(-0.25, 0.375, 0.375, 0.75, 0.625, 0.625);
    default: return sh ? aabb(0.375, 0.25, 0.375, 0.625, 1.0, 0.625) : aabb(0.375, 0.25, 0.375, 0.625, 1.25, 0.625);
    }
}
static void head_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    block_add_box_if_intersects(x, y, z, mask, out, head_bb(b, s, w, x, y, z));
    block_add_box_if_intersects(x, y, z, mask, out, head_arm(s));
}
static int head_top_solid(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) == FACE_UP; }
static void head_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *player) {
    UNUSED(b);
    Facing o = FACE_OPPOSITE[bs_get(s, &PROP_FACING)];
    int bx = x + FACE_DX[o], by = y + FACE_DY[o], bz = z + FACE_DZ[o];
    if (player && entity_is_creative(player) && is_piston_base_id(BS_ID(world_get_state(w, bx, by, bz)))) set_air(w, bx, by, bz);
}
static void head_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    Facing o = FACE_OPPOSITE[bs_get(s, &PROP_FACING)];
    int bx = x + FACE_DX[o], by = y + FACE_DY[o], bz = z + FACE_DZ[o];
    BState bs = world_get_state(w, bx, by, bz);
    if (is_piston_base_id(BS_ID(bs)) && bs_get(bs, &PROP_EXTENDED) == 1) drop_and_remove(bs_block(bs), w, bx, by, bz, bs);
}
static int place_false(const Block *b, World *w, int x, int y, int z) { UNUSED(b, w, x, y, z); return 0; }
static int place_side_false(const Block *b, World *w, int x, int y, int z, Facing side) { UNUSED(b, w, x, y, z, side); return 0; }
static void head_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b);
    Facing o = FACE_OPPOSITE[bs_get(s, &PROP_FACING)];
    int bx = x + FACE_DX[o], by = y + FACE_DY[o], bz = z + FACE_DZ[o];
    BState bs = world_get_state(w, bx, by, bz);
    if (is_piston_base_id(BS_ID(bs))) {
        const Block *pb = bs_block(bs);
        pb->cls->neighbor_changed(pb, bs, w, bx, by, bz, from, fx, fy, fz);
    } else {
        set_air(w, x, y, z);
    }
}
static int head_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    UNUSED(b, w, x, y, z);
    *damage = 0;
    return bs_get(s, &PROP_PISTON_TYPE) == 1 ? ID_STICKY_PISTON : ID_PISTON;
}
static BState head_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_FACING, facing_from_meta_nullable(meta)), &PROP_PISTON_TYPE, (meta & 8) != 0);
}
static int head_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_PISTON_TYPE) == 1 ? 8 : 0); }
static FaceShape head_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_FACING) == (int)side ? SHAPE_SOLID : SHAPE_UNDEFINED;
}

static const BlockClass PISTON_EXTENSION = {
    .java_name = "BlockPistonExtension",
    .state_from_meta = head_from_meta,
    .meta_from_state = head_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .is_top_solid = head_top_solid,
    .bounding_box = head_bb,
    .add_collision_boxes = head_add_boxes,
    .should_side_render = side_true,
    .face_shape = head_face_shape,
    .can_place_at = place_false,
    .can_place_on_side = place_side_false,
    .on_harvested = head_harvested,
    .break_block = head_break,
    .neighbor_changed = head_neighbor,
    .quantity_dropped = quantity_zero,
    .pick_item = head_pick,
};

/* ---- BlockPistonMoving (piston_extension), backed by the TileEntityPiston above */
static AABB moving_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, s);
    PistonTile pt;
    return piston_tile_get(w, x, y, z, &pt) ? pt_aabb(w, x, y, z, &pt) : aabb(0, 0, 0, 1, 1, 1);
}
static int moving_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    UNUSED(b, s);
    PistonTile pt;
    if (!piston_tile_get(w, x, y, z, &pt)) return 0;
    *out = pt_aabb(w, x, y, z, &pt);
    return 1;
}
/* BlockPistonMoving.addCollisionBoxToList -> TileEntityPiston.addCollissionAABBs */
static void moving_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    UNUSED(b, s);
    PistonTile pt;
    if (!piston_tile_get(w, x, y, z, &pt)) return;
    if (!pt.extending && pt.source) {
        BState base = bs_with(pt.state, &PROP_EXTENDED, 1);
        const Block *bb = bs_block(base);
        bb->cls->add_collision_boxes(bb, base, w, x, y, z, mask, out);
    }
    if (pt.progress < 1.0f && g_piston_moving_dir == (int)(pt.extending ? pt.facing : FACE_OPPOSITE[pt.facing])) return;
    int n = out->count;
    BState st = pt.state;
    if (pt.source) {
        int short_arm = pt.extending != (1.0f - pt.progress < 0.25f);
        st = bs_with(bs_with(block_by_id(ID_PISTON_HEAD)->default_state, &PROP_FACING, pt.facing), &PROP_SHORT, short_arm);
    }
    float f = pt_extended_progress(&pt, pt.progress);
    double dx = (double)((float)FACE_DX[pt.facing] * f), dy = (double)((float)FACE_DY[pt.facing] * f),
           dz = (double)((float)FACE_DZ[pt.facing] * f);
    const Block *sb = bs_block(st);
    g_collision_state_is_actual = 1;                    /* addCollisionBoxToList(..., true) */
    sb->cls->add_collision_boxes(sb, st, w, x, y, z, aabb_offset(mask, -dx, -dy, -dz), out);
    g_collision_state_is_actual = 0;
    for (int i = n; i < out->count; i++) out->boxes[i] = aabb_offset(out->boxes[i], dx, dy, dz);
}
/* BlockPistonMoving.dropBlockAsItemWithChance: the moving block drops what it carries (explosions) */
void block_piston_moving_drop(World *w, int x, int y, int z) {
    PistonTile pt;
    if (w->is_remote || !piston_tile_get(w, x, y, z, &pt)) return;
    block_drop_as_item(bs_block(pt.state), w, x, y, z, pt.state, 0);
}
static int model_builtin(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    UNUSED(b, s, file, flen, variant, vlen);
    return 0;
}
static void moving_player_destroy(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    Facing o = FACE_OPPOSITE[bs_get(s, &PROP_FACING)];
    int bx = x + FACE_DX[o], by = y + FACE_DY[o], bz = z + FACE_DZ[o];
    BState bs = world_get_state(w, bx, by, bz);
    if (is_piston_base_id(BS_ID(bs)) && bs_get(bs, &PROP_EXTENDED) == 1) set_air(w, bx, by, bz);
}
static int moving_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(b, s, player, hand, face, hx, hy, hz);
    if (!w->is_remote && !tile_get(w, x, y, z)) { set_air(w, x, y, z); return 1; }   /* only a tile-less leftover */
    return 0;
}
static int moving_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ITEM_NONE; }
static int collide_check_false(const Block *b, BState s, int liquid) { UNUSED(b, s, liquid); return 0; } /* collisionRayTrace -> null */

static const BlockClass PISTON_MOVING = {
    .java_name = "BlockPistonMoving",
    .state_from_meta = head_from_meta,
    .meta_from_state = head_meta,
    .is_opaque_cube = blk_ret_false,
    .is_full_cube = blk_ret_false,
    .render_type = blk_render_invisible,
    .bounding_box = moving_bb,
    .collision_box = moving_collision,
    .add_collision_boxes = moving_add_boxes,
    .face_shape = blk_shape_undefined,
    .can_collide_check = collide_check_false,
    .model_location = model_builtin,
    .can_place_at = place_false,
    .can_place_on_side = place_side_false,
    .on_activated = moving_activated,
    .on_player_destroy = moving_player_destroy,
    .item_dropped = item_none,
    .pick_item = moving_pick,
};

/* ================================================================== rails (BlockRailBase + Rail helper) */
enum { RS_NORTH_SOUTH, RS_EAST_WEST, RS_ASC_EAST, RS_ASC_WEST, RS_ASC_NORTH, RS_ASC_SOUTH, RS_SOUTH_EAST, RS_SOUTH_WEST,
       RS_NORTH_WEST, RS_NORTH_EAST };
static const Property *rail_shape_prop(int id) { return id == ID_RAIL ? &PROP_RAIL_SHAPE : &PROP_RAIL_SHAPE_STRAIGHT; }
static int rail_shape(BState s) { return bs_get(s, rail_shape_prop(BS_ID(s))); }
static int rail_ascending(int shape) { return shape >= RS_ASC_EAST && shape <= RS_ASC_SOUTH; }
static int rail_at(World *w, int x, int y, int z) { return is_rail_id(BS_ID(world_get_state(w, x, y, z))); }

typedef struct {
    World *w;
    int x, y, z;
    BState state;
    int straight;             /* BlockRailBase.isPowered */
    IPos conn[8]; int nconn;
} Rail;
static void rail_update_connected(Rail *r, int shape) {
    int x = r->x, y = r->y, z = r->z;
    IPos a = {x, y, z}, c = {x, y, z};
    switch (shape) {
    case RS_NORTH_SOUTH: a.z--; c.z++; break;
    case RS_EAST_WEST: a.x--; c.x++; break;
    case RS_ASC_EAST: a.x--; c.x++; c.y++; break;
    case RS_ASC_WEST: a.x--; a.y++; c.x++; break;
    case RS_ASC_NORTH: a.z--; a.y++; c.z++; break;
    case RS_ASC_SOUTH: a.z--; c.z++; c.y++; break;
    case RS_SOUTH_EAST: a.x++; c.z++; break;
    case RS_SOUTH_WEST: a.x--; c.z++; break;
    case RS_NORTH_WEST: a.x--; c.z--; break;
    default: a.x++; c.z--; break; /* NORTH_EAST */
    }
    r->nconn = 0;
    r->conn[r->nconn++] = a;
    r->conn[r->nconn++] = c;
}
static void rail_init(Rail *r, World *w, int x, int y, int z, BState s) {
    r->w = w; r->x = x; r->y = y; r->z = z; r->state = s;
    r->straight = BS_ID(s) != ID_RAIL;
    rail_update_connected(r, rail_shape(s));
}
static int rail_find_at(World *w, int x, int y, int z, Rail *out) {
    for (int dy = 0; dy < 3; dy++) {
        int yy = dy == 0 ? y : dy == 1 ? y + 1 : y - 1;
        BState s = world_get_state(w, x, yy, z);
        if (is_rail_id(BS_ID(s))) { rail_init(out, w, x, yy, z, s); return 1; }
    }
    return 0;
}
static int rail_is_connected_to(Rail *r, int x, int z) {
    for (int i = 0; i < r->nconn; i++) if (r->conn[i].x == x && r->conn[i].z == z) return 1;
    return 0;
}
static void rail_remove_soft(Rail *r) {
    for (int i = 0; i < r->nconn; i++) {
        Rail o;
        if (!rail_find_at(r->w, r->conn[i].x, r->conn[i].y, r->conn[i].z, &o) || !rail_is_connected_to(&o, r->x, r->z)) {
            memmove(r->conn + i, r->conn + i + 1, sizeof(IPos) * (size_t)(r->nconn - i - 1));
            r->nconn--;
            i--;
            continue;
        }
        IPos p = {o.x, o.y, o.z};
        r->conn[i] = p;
    }
}
static int rail_has_rail_at(World *w, int x, int y, int z) { return rail_at(w, x, y, z) || rail_at(w, x, y + 1, z) || rail_at(w, x, y - 1, z); }
static int rail_count_adjacent(Rail *r) {
    static const Facing hzs[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
    int n = 0;
    for (int i = 0; i < 4; i++) if (rail_has_rail_at(r->w, r->x + FACE_DX[hzs[i]], r->y, r->z + FACE_DZ[hzs[i]])) n++;
    return n;
}
static int rail_can_connect_to(Rail *r, Rail *o) { return rail_is_connected_to(r, o->x, o->z) || r->nconn != 2; }
static int rail_fix_ascending(World *w, int x, int y, int z, int shape) {
    if (shape == RS_NORTH_SOUTH) {
        if (rail_at(w, x, y + 1, z - 1)) shape = RS_ASC_NORTH;
        if (rail_at(w, x, y + 1, z + 1)) shape = RS_ASC_SOUTH;
    }
    if (shape == RS_EAST_WEST) {
        if (rail_at(w, x + 1, y + 1, z)) shape = RS_ASC_EAST;
        if (rail_at(w, x - 1, y + 1, z)) shape = RS_ASC_WEST;
    }
    return shape;
}
static void rail_connect_to(Rail *r, Rail *o) {
    if (r->nconn < 8) { IPos p = {o->x, o->y, o->z}; r->conn[r->nconn++] = p; }
    int n = rail_is_connected_to(r, r->x, r->z - 1), s = rail_is_connected_to(r, r->x, r->z + 1);
    int we = rail_is_connected_to(r, r->x - 1, r->z), e = rail_is_connected_to(r, r->x + 1, r->z);
    int shape = -1;
    if (n || s) shape = RS_NORTH_SOUTH;
    if (we || e) shape = RS_EAST_WEST;
    if (!r->straight) {
        if (s && e && !n && !we) shape = RS_SOUTH_EAST;
        if (s && we && !n && !e) shape = RS_SOUTH_WEST;
        if (n && we && !s && !e) shape = RS_NORTH_WEST;
        if (n && e && !s && !we) shape = RS_NORTH_EAST;
    }
    shape = rail_fix_ascending(r->w, r->x, r->y, r->z, shape);
    if (shape < 0) shape = RS_NORTH_SOUTH;
    r->state = bs_with(r->state, rail_shape_prop(BS_ID(r->state)), shape);
    world_set_state(r->w, r->x, r->y, r->z, r->state, SET_DEFAULT);
}
static int rail_has_neighbor_rail(Rail *r, int x, int y, int z) {
    Rail o;
    if (!rail_find_at(r->w, x, y, z, &o)) return 0;
    rail_remove_soft(&o);
    return rail_can_connect_to(&o, r);
}
static void rail_place(Rail *r, int powered, int initial) {
    World *w = r->w;
    int x = r->x, y = r->y, z = r->z;
    int n = rail_has_neighbor_rail(r, x, y, z - 1);
    int s = rail_has_neighbor_rail(r, x, y, z + 1);
    int we = rail_has_neighbor_rail(r, x - 1, y, z);
    int e = rail_has_neighbor_rail(r, x + 1, y, z);
    int shape = -1;
    if ((n || s) && !we && !e) shape = RS_NORTH_SOUTH;
    if ((we || e) && !n && !s) shape = RS_EAST_WEST;
    if (!r->straight) {
        if (s && e && !n && !we) shape = RS_SOUTH_EAST;
        if (s && we && !n && !e) shape = RS_SOUTH_WEST;
        if (n && we && !s && !e) shape = RS_NORTH_WEST;
        if (n && e && !s && !we) shape = RS_NORTH_EAST;
    }
    if (shape < 0) {
        if (n || s) shape = RS_NORTH_SOUTH;
        if (we || e) shape = RS_EAST_WEST;
        if (!r->straight) {
            if (powered) {
                if (s && e) shape = RS_SOUTH_EAST;
                if (we && s) shape = RS_SOUTH_WEST;
                if (e && n) shape = RS_NORTH_EAST;
                if (n && we) shape = RS_NORTH_WEST;
            } else {
                if (n && we) shape = RS_NORTH_WEST;
                if (e && n) shape = RS_NORTH_EAST;
                if (we && s) shape = RS_SOUTH_WEST;
                if (s && e) shape = RS_SOUTH_EAST;
            }
        }
    }
    shape = rail_fix_ascending(w, x, y, z, shape);
    if (shape < 0) shape = RS_NORTH_SOUTH;
    rail_update_connected(r, shape);
    r->state = bs_with(r->state, rail_shape_prop(BS_ID(r->state)), shape);
    if (initial || world_get_state(w, x, y, z) != r->state) {
        world_set_state(w, x, y, z, r->state, SET_DEFAULT);
        for (int i = 0; i < r->nconn; i++) {
            Rail o;
            if (!rail_find_at(w, r->conn[i].x, r->conn[i].y, r->conn[i].z, &o)) continue;
            rail_remove_soft(&o);
            if (!rail_can_connect_to(&o, r)) continue;
            rail_connect_to(&o, r);
        }
    }
}
static BState rail_update_dir(World *w, int x, int y, int z, BState s, int initial) {
    if (w->is_remote) return s;
    Rail r;
    rail_init(&r, w, x, y, z, s);
    rail_place(&r, world_is_block_powered(w, x, y, z), initial);
    return r.state;
}
static AABB rail_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(w, x, y, z);
    if (BS_ID(s) == b->id && rail_ascending(rail_shape(s))) return aabb(0, 0, 0, 1, 0.5, 1);
    return aabb(0, 0, 0, 1, 0.125, 1);
}
static int rail_can_place(const Block *b, World *w, int x, int y, int z) { UNUSED(b); return is_top_solid(world_get_state(w, x, y - 1, z)); }

/* BlockRailPowered.findPoweredRailSignal / isSameRailWithPower */
static int powered_rail_same_with_power(const Block *b, World *w, int x, int y, int z, int dir, int depth, int shape);
static int powered_rail_find_signal(const Block *b, World *w, int x, int y, int z, BState s, int dir, int depth) {
    if (depth >= 8) return 0;
    int down = 1;
    int shape = rail_shape(s);
    switch (shape) {
    case RS_NORTH_SOUTH: if (dir) z++; else z--; break;
    case RS_EAST_WEST: if (dir) x--; else x++; break;
    case RS_ASC_EAST: if (dir) x--; else { x++; y++; down = 0; } shape = RS_EAST_WEST; break;
    case RS_ASC_WEST: if (dir) { x--; y++; down = 0; } else x++; shape = RS_EAST_WEST; break;
    case RS_ASC_NORTH: if (dir) z++; else { z--; y++; down = 0; } shape = RS_NORTH_SOUTH; break;
    case RS_ASC_SOUTH: if (dir) { z++; y++; down = 0; } else z--; shape = RS_NORTH_SOUTH; break;
    default: break;
    }
    if (powered_rail_same_with_power(b, w, x, y, z, dir, depth, shape)) return 1;
    return down && powered_rail_same_with_power(b, w, x, y - 1, z, dir, depth, shape);
}
static int powered_rail_same_with_power(const Block *b, World *w, int x, int y, int z, int dir, int depth, int shape) {
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != b->id) return 0;
    int s2 = rail_shape(s);
    if (shape == RS_EAST_WEST && (s2 == RS_NORTH_SOUTH || s2 == RS_ASC_NORTH || s2 == RS_ASC_SOUTH)) return 0;
    if (shape == RS_NORTH_SOUTH && (s2 == RS_EAST_WEST || s2 == RS_ASC_EAST || s2 == RS_ASC_WEST)) return 0;
    if (bs_get(s, &PROP_POWERED) == 1) {
        if (world_is_block_powered(w, x, y, z)) return 1;
        return powered_rail_find_signal(b, w, x, y, z, s, dir, depth + 1);
    }
    return 0;
}
static void rail_update_state(const Block *b, BState s, World *w, int x, int y, int z, const Block *from) {
    if (b->id == ID_RAIL) {
        Rail r;
        rail_init(&r, w, x, y, z, s);
        if (from->cls->can_provide_power(from, from->default_state) && rail_count_adjacent(&r) == 3)
            rail_update_dir(w, x, y, z, s, 0);
    } else if (b->id == ID_GOLDEN_RAIL || b->id == ID_ACTIVATOR_RAIL) {
        int was = bs_get(s, &PROP_POWERED) == 1;
        int now = world_is_block_powered(w, x, y, z) || powered_rail_find_signal(b, w, x, y, z, s, 1, 0) ||
                  powered_rail_find_signal(b, w, x, y, z, s, 0, 0);
        if (now != was) {
            world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, now), SET_DEFAULT);
            notify_at(w, x, y - 1, z, b);
            if (rail_ascending(rail_shape(s))) notify_at(w, x, y + 1, z, b);
        }
    }
}
static void rail_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(fx, fy, fz);
    if (w->is_remote) return;
    int shape = rail_shape(s);
    int drop = 0;
    if (!is_top_solid(world_get_state(w, x, y - 1, z))) drop = 1;
    if (shape == RS_ASC_EAST && !is_top_solid(world_get_state(w, x + 1, y, z))) drop = 1;
    else if (shape == RS_ASC_WEST && !is_top_solid(world_get_state(w, x - 1, y, z))) drop = 1;
    else if (shape == RS_ASC_NORTH && !is_top_solid(world_get_state(w, x, y, z - 1))) drop = 1;
    else if (shape == RS_ASC_SOUTH && !is_top_solid(world_get_state(w, x, y, z + 1))) drop = 1;
    if (drop && !world_is_air(w, x, y, z)) drop_and_remove(b, w, x, y, z, s);
    else rail_update_state(b, s, w, x, y, z, from);
}
static void detector_update_powered(const Block *b, World *w, int x, int y, int z, BState s);
static void rail_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!w->is_remote) {
        BState ns = rail_update_dir(w, x, y, z, s, 1);
        if (b->id != ID_RAIL) {
            const Block *nb = bs_block(ns);
            nb->cls->neighbor_changed(nb, ns, w, x, y, z, b, x, y, z);
        }
    }
    if (b->id == ID_DETECTOR_RAIL) detector_update_powered(b, w, x, y, z, s);
}
static void rail_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (rail_ascending(rail_shape(s))) notify_at(w, x, y + 1, z, b);
    if (b->id != ID_RAIL) {
        notify_at(w, x, y, z, b);
        notify_at(w, x, y - 1, z, b);
    }
}
static BState rail_from_meta(const Block *b, int meta) {
    const Property *p = rail_shape_prop(b->id);
    if (b->id == ID_RAIL) return bs_with(b->default_state, p, meta < 10 ? meta : 0);
    int shape = meta & 7;
    if (shape >= 6) shape = 0; /* vanilla: IllegalArgumentException */
    return bs_with(bs_with(b->default_state, p, shape), &PROP_POWERED, (meta & 8) != 0);
}
static int rail_meta(const Block *b, BState s) {
    if (b->id == ID_RAIL) return rail_shape(s);
    return rail_shape(s) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0);
}

#define RAIL_COMMON \
    .state_from_meta = rail_from_meta, \
    .meta_from_state = rail_meta, \
    .is_opaque_cube = blk_ret_false, \
    .is_full_cube = blk_ret_false, \
    .bounding_box = rail_bb, \
    .collision_box = blk_no_collision, \
    .face_shape = blk_shape_undefined, \
    .can_place_at = rail_can_place, \
    .on_block_added = rail_added, \
    .break_block = rail_break, \
    .neighbor_changed = rail_neighbor

static const BlockClass RAIL = { .java_name = "BlockRail", RAIL_COMMON };
static const BlockClass RAIL_POWERED = { .java_name = "BlockRailPowered", RAIL_COMMON };

/* ---- BlockRailDetector: powered while a minecart (EntityMinecart, any kind) is in getDectectionBox, the block inset
 * by 0.2 on the sides and the top */
static int detector_tick_rate(const Block *b, World *w) { UNUSED(b, w); return 20; }
static int is_minecart(Entity *e, void *ctx) {
    UNUSED(ctx);
    const char *n = e->kind == ENT_VEHICLE ? entity_type_name(e) : NULL;
    return n && strstr(n, "minecart") != NULL;
}
static AABB detector_box(int x, int y, int z) {
    return aabb((double)((float)x + 0.2f), (double)y, (double)((float)z + 0.2f),
                (double)((float)(x + 1) - 0.2f), (double)((float)(y + 1) - 0.2f), (double)((float)(z + 1) - 0.2f));
}
static void detector_update_connected(World *w, int x, int y, int z, BState s) {
    Rail r;
    rail_init(&r, w, x, y, z, s);
    for (int i = 0; i < r.nconn; i++) {
        IPos p = r.conn[i];
        BState ps = world_get_state(w, p.x, p.y, p.z);
        const Block *pb = bs_block(ps);
        pb->cls->neighbor_changed(pb, ps, w, p.x, p.y, p.z, pb, x, y, z);
    }
}
static void detector_update_powered(const Block *b, World *w, int x, int y, int z, BState s) {
    int was = bs_get(s, &PROP_POWERED) == 1;
    Entity *local[8];
    int n;
    block_entities_done(block_entities_in_aabb(w, detector_box(x, y, z), is_minecart, NULL, local, 8, &n), local);
    int now = n > 0;
    if (now != was) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_POWERED, now), SET_DEFAULT);
        detector_update_connected(w, x, y, z, s);
        notify_at(w, x, y, z, b);
        notify_at(w, x, y - 1, z, b);
        world_mark_render_dirty(w, x, y, z, x, y, z);
    }
    if (now) world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
    world_update_comparator_output(w, x, y, z, b);
}
static void detector_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(e);
    if (w->is_remote || bs_get(s, &PROP_POWERED) == 1) return;
    detector_update_powered(b, w, x, y, z, s);
}
static void detector_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(r);
    if (w->is_remote || bs_get(s, &PROP_POWERED) != 1) return;
    detector_update_powered(b, w, x, y, z, s);
}
/* getComparatorInputOverride: while powered, a command block minecart's SuccessCount, else the fill level of a minecart
 * with an inventory (Container.calcRedstoneFromInventory), else 0 - each of the first one findMinecarts lists */
static int detector_comparator_of(Entity **carts, int n);
static int detector_comparator(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b);
    if (bs_get(s, &PROP_POWERED) != 1) return 0;
    Entity *local[64];
    int n;
    Entity **carts = block_entities_in_aabb(w, detector_box(x, y, z), is_minecart, NULL, local, 64, &n);
    int r = detector_comparator_of(carts, n);
    block_entities_done(carts, local);
    return r;
}
static int detector_comparator_of(Entity **carts, int n) {
    for (int i = 0; i < n; i++) {
        if (!strstr(entity_type_name(carts[i]), "commandblock_minecart")) continue;
        Nbt *logic = minecart_command_nbt(carts[i]);
        return logic ? (int)nbt_int(logic, "SuccessCount", 0) : 0;
    }
    for (int i = 0; i < n; i++) {
        if (!entity_is_alive(carts[i])) continue;   /* EntitySelectors.HAS_INVENTORY */
        int count = 0;
        const char *name = entity_type_name(carts[i]);
        if (!strstr(name, "chest_minecart") && !strstr(name, "hopper_minecart")) continue;
        ItemStack *items = minecart_inventory(carts[i], &count);
        if (!items || count <= 0) return 0;
        int filled = 0;
        float f = 0.0f;
        for (int k = 0; k < count; k++) {
            if (stack_empty(&items[k])) continue;
            int lim = stack_max_size(&items[k]) < 64 ? stack_max_size(&items[k]) : 64;
            f += (float)items[k].count / (float)lim;
            filled++;
        }
        f /= (float)count;
        return floor_i((double)(f * 14.0f)) + (filled > 0 ? 1 : 0);
    }
    return 0;
}
static int detector_strong(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_POWERED) == 1 && side == FACE_UP ? 15 : 0;
}

static const BlockClass RAIL_DETECTOR = {
    .java_name = "BlockRailDetector",
    RAIL_COMMON,
    .update_tick = detector_tick,
    .random_tick = no_random_tick,
    .tick_rate = detector_tick_rate,
    .on_entity_collision = detector_collision,
    .weak_power = button_weak,
    .strong_power = detector_strong,
    .can_provide_power = blk_ret_true,
    .has_comparator_output = blk_ret_true,
    .comparator_output = detector_comparator,
};

/* ================================================================== registration */
static Block *reg(int id, const char *name, const BlockClass *cls, const Material *mat, int n, const Property *a,
                  const Property *b2, const Property *c) {
    switch (n) {
    case 0: return block_register(id, name, cls, mat, 0);
    case 1: return block_register(id, name, cls, mat, 1, a);
    case 2: return block_register(id, name, cls, mat, 2, a, b2);
    default: return block_register(id, name, cls, mat, 3, a, b2, c);
    }
}

extern void (*g_blocks_world_closed_hook)(World *w);   /* world.c */
static void blocks_redstone_forget_world(World *w);
void blocks_register_redstone(void) {
    g_blocks_world_closed_hook = blocks_redstone_forget_world;
    Block *b;

    /* 23 dispenser */
    b = reg(ID_DISPENSER, "dispenser", &DISPENSER, &MAT_ROCK, 2, &PROP_FACING, &PROP_TRIGGERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_TRIGGERED, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 3.5f);
    b->sound = SOUND_STONE;
    b->translation_key = "dispenser";

    /* 25 noteblock */
    b = reg(ID_NOTEBLOCK, "noteblock", &NOTE, &MAT_WOOD, 0, NULL, NULL, NULL);
    b->flags |= BF_HAS_TILE_ENTITY;
    b->sound = SOUND_WOOD;
    block_set_hardness(b, 0.8f);
    b->translation_key = "musicBlock";

    /* 27 golden_rail, 28 detector_rail */
    b = reg(ID_GOLDEN_RAIL, "golden_rail", &RAIL_POWERED, &MAT_CIRCUITS, 2, &PROP_RAIL_SHAPE_STRAIGHT, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_RAIL_SHAPE_STRAIGHT, RS_NORTH_SOUTH), &PROP_POWERED, 0);
    block_set_hardness(b, 0.7f);
    b->sound = SOUND_METAL;
    b->translation_key = "goldenRail";
    b->layer = LAYER_CUTOUT;

    b = reg(ID_DETECTOR_RAIL, "detector_rail", &RAIL_DETECTOR, &MAT_CIRCUITS, 2, &PROP_RAIL_SHAPE_STRAIGHT, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_POWERED, 0), &PROP_RAIL_SHAPE_STRAIGHT, RS_NORTH_SOUTH);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.7f);
    b->sound = SOUND_METAL;
    b->translation_key = "detectorRail";
    b->layer = LAYER_CUTOUT;

    /* 29 sticky_piston, 33 piston, 34 piston_head, 36 piston_extension */
    b = reg(ID_STICKY_PISTON, "sticky_piston", &PISTON_BASE, &MAT_PISTON, 2, &PROP_FACING, &PROP_EXTENDED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_EXTENDED, 0);
    b->data_int = 1;
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.5f);
    b->translation_key = "pistonStickyBase";

    b = reg(ID_PISTON, "piston", &PISTON_BASE, &MAT_PISTON, 2, &PROP_FACING, &PROP_EXTENDED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_EXTENDED, 0);
    b->data_int = 0;
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.5f);
    b->translation_key = "pistonBase";

    b = reg(ID_PISTON_HEAD, "piston_head", &PISTON_EXTENSION, &MAT_PISTON, 3, &PROP_FACING, &PROP_PISTON_TYPE, &PROP_SHORT);
    b->default_state = bs_with(bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_PISTON_TYPE, 0), &PROP_SHORT, 0);
    b->item_id = ITEM_NONE;
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.5f);
    b->translation_key = "pistonBase";

    b = reg(ID_PISTON_EXTENSION, "piston_extension", &PISTON_MOVING, &MAT_PISTON, 2, &PROP_FACING, &PROP_PISTON_TYPE, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_PISTON_TYPE, 0);
    b->item_id = ITEM_NONE;
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, -1.0f);

    /* 46 tnt */
    b = reg(ID_TNT, "tnt", &TNT, &MAT_TNT, 1, &PROP_EXPLODE, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_EXPLODE, 0);
    block_set_hardness(b, 0.0f);
    b->sound = SOUND_PLANT;
    b->translation_key = "tnt";

    /* 50 torch */
    b = reg(ID_TORCH, "torch", &TORCH, &MAT_CIRCUITS, 1, &PROP_TORCH_FACING, NULL, NULL);
    b->default_state = torch_with(b->default_state, FACE_UP);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.0f);
    block_set_light_level(b, 0.9375f);
    b->sound = SOUND_WOOD;
    b->translation_key = "torch";
    b->layer = LAYER_CUTOUT;

    /* 55 redstone_wire */
    b = block_register(ID_REDSTONE_WIRE, "redstone_wire", &REDSTONE_WIRE, &MAT_CIRCUITS, 5, &PROP_WIRE_N, &PROP_WIRE_E,
                       &PROP_WIRE_S, &PROP_WIRE_W, &PROP_POWER15);
    BState s = bs_with(bs_with(b->default_state, &PROP_WIRE_N, ATTACH_NONE), &PROP_WIRE_E, ATTACH_NONE);
    s = bs_with(bs_with(s, &PROP_WIRE_S, ATTACH_NONE), &PROP_WIRE_W, ATTACH_NONE);
    b->default_state = bs_with(s, &PROP_POWER15, 0);
    b->item_id = ITEM_NONE;
    block_set_hardness(b, 0.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "redstoneDust";
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;

    /* 66 rail */
    b = reg(ID_RAIL, "rail", &RAIL, &MAT_CIRCUITS, 1, &PROP_RAIL_SHAPE, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_RAIL_SHAPE, RS_NORTH_SOUTH);
    block_set_hardness(b, 0.7f);
    b->sound = SOUND_METAL;
    b->translation_key = "rail";
    b->layer = LAYER_CUTOUT;

    /* 69 lever */
    b = reg(ID_LEVER, "lever", &LEVER, &MAT_CIRCUITS, 2, &PROP_LEVER_FACING, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_LEVER_FACING, LO_NORTH), &PROP_POWERED, 0);
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "lever";

    /* 70 stone_pressure_plate, 72 wooden_pressure_plate */
    b = reg(ID_STONE_PRESSURE_PLATE, "stone_pressure_plate", &PRESSURE_PLATE, &MAT_ROCK, 1, &PROP_POWERED, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_POWERED, 0);
    b->data_int = 1;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_STONE;
    b->translation_key = "pressurePlateStone";

    b = reg(ID_WOODEN_PRESSURE_PLATE, "wooden_pressure_plate", &PRESSURE_PLATE, &MAT_WOOD, 1, &PROP_POWERED, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_POWERED, 0);
    b->data_int = 0;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "pressurePlateWood";

    /* 75 unlit_redstone_torch, 76 redstone_torch */
    b = reg(ID_UNLIT_REDSTONE_TORCH, "unlit_redstone_torch", &REDSTONE_TORCH, &MAT_CIRCUITS, 1, &PROP_TORCH_FACING, NULL, NULL);
    b->default_state = torch_with(b->default_state, FACE_UP);
    b->data_int = 0;
    b->item_id = ITEM_NONE;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "notGate";
    b->layer = LAYER_CUTOUT;

    b = reg(ID_REDSTONE_TORCH, "redstone_torch", &REDSTONE_TORCH, &MAT_CIRCUITS, 1, &PROP_TORCH_FACING, NULL, NULL);
    b->default_state = torch_with(b->default_state, FACE_UP);
    b->data_int = 1;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.0f);
    block_set_light_level(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "notGate";
    b->layer = LAYER_CUTOUT;

    /* 77 stone_button, 143 wooden_button */
    b = reg(ID_STONE_BUTTON, "stone_button", &BUTTON_STONE, &MAT_CIRCUITS, 2, &PROP_FACING, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_POWERED, 0);
    b->data_int = 0;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_STONE;
    b->translation_key = "button";

    b = reg(ID_WOODEN_BUTTON, "wooden_button", &BUTTON_WOOD, &MAT_CIRCUITS, 2, &PROP_FACING, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_POWERED, 0);
    b->data_int = 1;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "button";

    /* 93 unpowered_repeater, 94 powered_repeater */
    for (int powered = 0; powered < 2; powered++) {
        b = reg(powered ? ID_POWERED_REPEATER : ID_UNPOWERED_REPEATER, powered ? "powered_repeater" : "unpowered_repeater",
                &REPEATER, &MAT_CIRCUITS, 3, &PROP_HFACING, &PROP_DELAY, &PROP_LOCKED);
        b->default_state = bs_with(bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_NORTH)), &PROP_DELAY, 0), &PROP_LOCKED, 0);
        b->data_int = powered;
        b->item_id = ITEM_NONE;
        block_set_hardness(b, 0.0f);
        b->sound = SOUND_WOOD;
        b->translation_key = "diode";
        b->flags |= BF_NO_STATS;
        b->layer = LAYER_CUTOUT;
    }

    /* 123 redstone_lamp, 124 lit_redstone_lamp */
    b = reg(ID_REDSTONE_LAMP, "redstone_lamp", &REDSTONE_LIGHT, &MAT_REDSTONE_LIGHT, 0, NULL, NULL, NULL);
    b->data_int = 0;
    block_set_hardness(b, 0.3f);
    b->sound = SOUND_GLASS;
    b->translation_key = "redstoneLight";

    b = reg(ID_LIT_REDSTONE_LAMP, "lit_redstone_lamp", &REDSTONE_LIGHT, &MAT_REDSTONE_LIGHT, 0, NULL, NULL, NULL);
    b->data_int = 1;
    b->item_id = ITEM_NONE;
    block_set_light_level(b, 1.0f);
    block_set_hardness(b, 0.3f);
    b->sound = SOUND_GLASS;
    b->translation_key = "redstoneLight";

    /* 131 tripwire_hook, 132 tripwire */
    b = reg(ID_TRIPWIRE_HOOK, "tripwire_hook", &TRIPWIRE_HOOK, &MAT_CIRCUITS, 3, &PROP_HFACING, &PROP_POWERED, &PROP_ATTACHED);
    b->default_state = bs_with(bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_NORTH)), &PROP_POWERED, 0), &PROP_ATTACHED, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    b->translation_key = "tripWireSource";
    b->layer = LAYER_CUTOUT_MIPPED;

    b = block_register(ID_TRIPWIRE, "tripwire", &TRIPWIRE, &MAT_CIRCUITS, 7, &PROP_POWERED, &PROP_ATTACHED, &PROP_DISARMED,
                       &PROP_NORTH, &PROP_EAST, &PROP_WEST, &PROP_SOUTH);
    b->default_state = BS_MAKE(b->id, 0); /* all false */
    b->item_id = ITEM_NONE;
    b->flags |= BF_TICKS_RANDOMLY;
    b->translation_key = "tripWire";
    b->layer = LAYER_TRANSLUCENT;

    /* 137 command_block, 210 repeating_command_block, 211 chain_command_block */
    static const struct { int id; const char *name, *key; } CMD[3] = {
        {ID_COMMAND_BLOCK, "command_block", "commandBlock"},
        {ID_REPEATING_COMMAND_BLOCK, "repeating_command_block", "repeatingCommandBlock"},
        {ID_CHAIN_COMMAND_BLOCK, "chain_command_block", "chainCommandBlock"},
    };
    for (int i = 0; i < 3; i++) {
        b = reg(CMD[i].id, CMD[i].name, &COMMAND_BLOCK, &MAT_IRON, 2, &PROP_FACING, &PROP_CONDITIONAL, NULL);
        b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_CONDITIONAL, 0);
        b->flags |= BF_HAS_TILE_ENTITY;
        B_UNBREAKABLE(b);
        block_set_resistance(b, 6000000.0f);
        b->translation_key = CMD[i].key;
    }

    /* 147 light_weighted_pressure_plate, 148 heavy_weighted_pressure_plate */
    b = reg(ID_LIGHT_WEIGHTED_PLATE, "light_weighted_pressure_plate", &PRESSURE_PLATE_WEIGHTED, &MAT_IRON, 1, &PROP_POWER15, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_POWER15, 0);
    b->data_int = 15;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "weightedPlate_light";

    b = reg(ID_HEAVY_WEIGHTED_PLATE, "heavy_weighted_pressure_plate", &PRESSURE_PLATE_WEIGHTED, &MAT_IRON, 1, &PROP_POWER15, NULL, NULL);
    b->default_state = bs_with(b->default_state, &PROP_POWER15, 0);
    b->data_int = 150;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "weightedPlate_heavy";

    /* 149 unpowered_comparator, 150 powered_comparator */
    for (int powered = 0; powered < 2; powered++) {
        b = reg(powered ? ID_POWERED_COMPARATOR : ID_UNPOWERED_COMPARATOR, powered ? "powered_comparator" : "unpowered_comparator",
                &COMPARATOR, &MAT_CIRCUITS, 3, &PROP_HFACING, &PROP_POWERED, &PROP_CMP_MODE);
        b->default_state = bs_with(bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_NORTH)), &PROP_POWERED, 0), &PROP_CMP_MODE, 0);
        b->data_int = powered;
        b->item_id = ITEM_NONE;
        b->flags |= BF_HAS_TILE_ENTITY;
        block_set_hardness(b, 0.0f);
        if (powered) block_set_light_level(b, 0.625f);
        b->sound = SOUND_WOOD;
        b->translation_key = "comparator";
        b->flags |= BF_NO_STATS;
        b->layer = LAYER_CUTOUT;
    }

    /* 151 daylight_detector, 178 daylight_detector_inverted */
    for (int inverted = 0; inverted < 2; inverted++) {
        b = reg(inverted ? ID_DAYLIGHT_DETECTOR_INVERTED : ID_DAYLIGHT_DETECTOR, inverted ? "daylight_detector_inverted" : "daylight_detector",
                &DAYLIGHT_DETECTOR, &MAT_WOOD, 1, &PROP_POWER15, NULL, NULL);
        b->default_state = bs_with(b->default_state, &PROP_POWER15, 0);
        b->data_int = inverted;
        if (inverted) b->item_id = ITEM_NONE;
        b->flags |= BF_HAS_TILE_ENTITY;
        block_set_hardness(b, 0.2f);
        b->sound = SOUND_WOOD;
        b->translation_key = "daylightDetector";
    }

    /* 154 hopper */
    b = reg(ID_HOPPER, "hopper", &HOPPER, &MAT_IRON, 2, &PROP_HOPPER_FACING, &PROP_ENABLED, NULL);
    b->default_state = bs_with(hopper_with(b->default_state, FACE_DOWN), &PROP_ENABLED, 1);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 3.0f);
    block_set_resistance(b, 8.0f);
    b->sound = SOUND_METAL;
    b->translation_key = "hopper";
    b->layer = LAYER_CUTOUT_MIPPED;

    /* 157 activator_rail */
    b = reg(ID_ACTIVATOR_RAIL, "activator_rail", &RAIL_POWERED, &MAT_CIRCUITS, 2, &PROP_RAIL_SHAPE_STRAIGHT, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_RAIL_SHAPE_STRAIGHT, RS_NORTH_SOUTH), &PROP_POWERED, 0);
    block_set_hardness(b, 0.7f);
    b->sound = SOUND_METAL;
    b->translation_key = "activatorRail";
    b->layer = LAYER_CUTOUT;

    /* 158 dropper */
    b = reg(ID_DROPPER, "dropper", &DROPPER, &MAT_ROCK, 2, &PROP_FACING, &PROP_TRIGGERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_TRIGGERED, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 3.5f);
    b->sound = SOUND_STONE;
    b->translation_key = "dropper";

    /* 218 observer */
    b = reg(ID_OBSERVER, "observer", &OBSERVER, &MAT_ROCK, 2, &PROP_FACING, &PROP_POWERED, NULL);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_SOUTH), &PROP_POWERED, 0);
    block_set_hardness(b, 3.0f);
    b->translation_key = "observer";
}

/* Clears the per-world data kept in this file (redstone torch burnout lists) and in tile_tick.c, when a World is closed
 * (world.c g_blocks_world_closed_hook): vanilla's maps are keyed by the World object, so a World allocated later at the
 * same address must start empty. */
static void blocks_redstone_forget_world(World *w) {
    ToggleList *l = toggles_get(w, 0);
    if (l) { free(l->items); l->items = NULL; l->count = l->cap = 0; }
    tile_tick_forget_world(w);
}
