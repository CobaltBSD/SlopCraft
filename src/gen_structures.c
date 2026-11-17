/* gen_structures.c - MapGenStructure family of Minecraft 1.12.2: mineshafts, villages, strongholds, scattered
 * features (desert/jungle temples, witch huts, igloos), ocean monuments, woodland mansions, nether fortresses and
 * end cities, plus the StructureComponent / StructureBoundingBox / Template framework they share.
 *
 * Structure starts are kept per generator in an emulation of fastutil's Long2ObjectOpenHashMap so that
 * generateStructure() visits intersecting starts in the same order as vanilla (the populate Random is shared).
 * Chests, dispensers and spawners get their tile entity data (LootTable/LootTableSeed, SpawnData id) written into
 * the chunk's tile entity list, template blocks keep their stored tile entity NBT, and structure entities
 * (villagers, witches, elder guardians, illagers, shulkers, the elytra frame, minecart chests, template entities)
 * are handed to the entity hooks through gen.c; none of that changes the populate Random draws. */
#include "gen_biome.h"
#include "world.h"
#include "block.h"
#include "util.h"
#include "datafix.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

typedef struct World W;

/* ================================================================== facings / rotation / mirror */
enum { F_DOWN = 0, F_UP = 1, F_NORTH = 2, F_SOUTH = 3, F_WEST = 4, F_EAST = 5, F_NONE = -1 };
enum { MIRROR_NONE = 0, MIRROR_LEFT_RIGHT = 1, MIRROR_FRONT_BACK = 2 };
enum { ROT_NONE = 0, ROT_CW90 = 1, ROT_CW180 = 2, ROT_CCW90 = 3 }; /* Rotation.values() order */

static const int FDX[6] = {0, 0, 0, 0, -1, 1}, FDY[6] = {-1, 1, 0, 0, 0, 0}, FDZ[6] = {0, 0, -1, 1, 0, 0};
/* EnumFacing.Plane.HORIZONTAL order */
static const int HPLANE[4] = {F_NORTH, F_EAST, F_SOUTH, F_WEST};

static inline int fac_opposite(int f) { static const int o[6] = {1, 0, 3, 2, 5, 4}; return f < 0 ? f : o[f]; }
static inline int fac_rotate_y(int f) { static const int r[6] = {0, 1, F_EAST, F_WEST, F_NORTH, F_SOUTH}; return f < 0 ? f : r[f]; }
static inline int fac_rotate_y_ccw(int f) { static const int r[6] = {0, 1, F_WEST, F_EAST, F_SOUTH, F_NORTH}; return f < 0 ? f : r[f]; }
static inline int fac_axis_z(int f) { return f == F_NORTH || f == F_SOUTH; }
static inline int fac_axis_x(int f) { return f == F_WEST || f == F_EAST; }
/* EnumFacing.getHorizontalIndex: S0 W1 N2 E3 */
static inline int fac_hindex(int f) { static const int h[6] = {-1, -1, 2, 0, 1, 3}; return f < 0 ? -1 : h[f]; }
static inline int fac_from_hindex(int i) { static const int f[4] = {F_SOUTH, F_WEST, F_NORTH, F_EAST}; return f[i & 3]; }

static int rot_facing(int f, int rot) {
    if (f < 2) return f;
    switch (rot) {
    case ROT_CW90: return fac_rotate_y(f);
    case ROT_CW180: return fac_opposite(f);
    case ROT_CCW90: return fac_rotate_y_ccw(f);
    default: return f;
    }
}
static int mirror_facing(int f, int mirror) {
    if (mirror == MIRROR_LEFT_RIGHT && fac_axis_z(f)) return fac_opposite(f);
    if (mirror == MIRROR_FRONT_BACK && fac_axis_x(f)) return fac_opposite(f);
    return f;
}
/* Rotation.add */
static inline int rot_add(int a, int b) { return (a + b) & 3; }

/* ================================================================== legacy block state transforms
 * (IBlockState.withMirror / withRotation for the blocks structures place) */
static int stairs_id(int id) {
    switch (id) {
    case 53: case 67: case 108: case 109: case 114: case 128: case 134: case 135: case 136: case 156: case 163: case 164:
    case 180: case 203:
        return 1;
    default: return 0;
    }
}

/* facing <-> meta helpers for the common encodings */
static const int STAIRS_F[4] = {F_EAST, F_WEST, F_SOUTH, F_NORTH};
static int stairs_meta_of(int f) { return f == F_EAST ? 0 : f == F_WEST ? 1 : f == F_SOUTH ? 2 : 3; }
static const int TORCH_F[6] = {F_UP, F_EAST, F_WEST, F_SOUTH, F_NORTH, F_UP}; /* meta 0 unused */
static int torch_meta_of(int f) { return f == F_EAST ? 1 : f == F_WEST ? 2 : f == F_SOUTH ? 3 : f == F_NORTH ? 4 : 5; }
static int trapdoor_f(int m) { static const int f[4] = {F_NORTH, F_SOUTH, F_WEST, F_EAST}; return f[m & 3]; }
static int trapdoor_meta_of(int f) { return f == F_NORTH ? 0 : f == F_SOUTH ? 1 : f == F_WEST ? 2 : 3; }
/* lever: 0 down_x,1 east,2 west,3 south,4 north,5 up_z,6 up_x,7 down_z */
/* rails: 0 NS,1 EW,2 asc E,3 asc W,4 asc N,5 asc S,6 SE,7 SW,8 NW,9 NE */

static int rail_rotate(int shape, int rot) {
    static const int cw90[10] = {1, 0, 5, 4, 2, 3, 7, 8, 9, 6};
    static const int ccw90[10] = {1, 0, 4, 5, 3, 2, 9, 6, 7, 8};
    static const int cw180[10] = {1, 0, 3, 2, 5, 4, 8, 9, 6, 7}; /* straight shapes fall through to CCW90 in vanilla */
    if (shape < 0 || shape > 9) return shape;
    switch (rot) {
    case ROT_CW90: return cw90[shape];
    case ROT_CW180: return cw180[shape];
    case ROT_CCW90: return ccw90[shape];
    default: return shape;
    }
}
static int rail_mirror(int shape, int mirror) {
    if (mirror == MIRROR_LEFT_RIGHT) {
        static const int lr[10] = {0, 1, 2, 3, 5, 4, 9, 8, 7, 6};
        return lr[shape];
    }
    if (mirror == MIRROR_FRONT_BACK) {
        static const int fb[10] = {0, 1, 3, 2, 4, 5, 7, 6, 9, 8};
        return fb[shape];
    }
    return shape;
}

static uint16_t leg_rotate(uint16_t v, int rot) {
    if (rot == ROT_NONE || v == 0) return v;
    int id = LEG_ID(v), m = LEG_META(v);
    if (stairs_id(id)) return LEG(id, (m & 12) | stairs_meta_of(rot_facing(STAIRS_F[m & 3], rot)));
    switch (id) {
    case B_TORCH: case 75: case B_REDSTONE_TORCH:
        if (m >= 1 && m <= 4) return LEG(id, torch_meta_of(rot_facing(TORCH_F[m], rot)));
        return v;
    case B_LADDER: case B_WALL_SIGN: case B_CHEST: case 146: case B_FURNACE: case B_LIT_FURNACE: case 130: case 177:
        if ((m & 7) >= 2 && (m & 7) <= 5) return LEG(id, (m & ~7) | rot_facing(m & 7, rot));
        return v;
    case 23: case 158: case B_HOPPER: case 29: case 33: case 34: case B_END_ROD: case 218:
        return LEG(id, (m & 8) | rot_facing(m & 7, rot));
    case B_PUMPKIN: case B_LIT_PUMPKIN: case B_END_PORTAL_FRAME: case B_TRIPWIRE_HOOK: case 93: case 94: case 149: case 150:
    case 145: case B_COCOA: case B_BED: case B_FENCE_GATE: case 183: case 184: case 185: case 186: case 187:
        return LEG(id, (m & ~3) | fac_hindex(rot_facing(fac_from_hindex(m & 3), rot)));
    case B_WOODEN_DOOR: case B_IRON_DOOR: case 193: case 194: case 195: case 196: case 197:
        if (m & 8) return v;
        /* lower half stores facing.rotateY().getHorizontalIndex() */
        return LEG(id, (m & ~3) | fac_hindex(rot_facing(fac_from_hindex(m & 3), rot)));
    case B_TRAPDOOR: case 167:
        return LEG(id, (m & ~3) | trapdoor_meta_of(rot_facing(trapdoor_f(m), rot)));
    case B_LEVER: {
        int o = m & 7, p = m & 8;
        if (o >= 1 && o <= 4) return LEG(id, p | torch_meta_of(rot_facing(TORCH_F[o], rot)));
        if (rot == ROT_CW90 || rot == ROT_CCW90) {
            static const int sw[8] = {7, 1, 2, 3, 4, 6, 5, 0};
            return LEG(id, p | sw[o]);
        }
        return v;
    }
    case B_STONE_BUTTON: case 143: {
        int o = m & 7, p = m & 8;
        if (o >= 1 && o <= 4) return LEG(id, p | torch_meta_of(rot_facing(TORCH_F[o], rot)));
        return v;
    }
    case B_RAIL:
        return LEG(id, rail_rotate(m, rot));
    case B_GOLDEN_RAIL: case 28: case 157:
        return LEG(id, (m & 8) | rail_rotate(m & 7, rot));
    case B_VINE: {
        /* bits S1 W2 N4 E8 */
        int n = m & 4, e = m & 8, s = m & 1, w = m & 2, out = 0;
        int dirs[4] = {F_NORTH, F_EAST, F_SOUTH, F_WEST}, set[4] = {n != 0, e != 0, s != 0, w != 0};
        for (int i = 0; i < 4; i++) {
            if (!set[i]) continue;
            int f = rot_facing(dirs[i], rot);
            out |= f == F_SOUTH ? 1 : f == F_WEST ? 2 : f == F_NORTH ? 4 : 8;
        }
        return LEG(id, out);
    }
    case B_LOG: case B_LOG2: case B_HAY_BLOCK: case B_BONE_BLOCK: case B_PURPUR_PILLAR:
        if (rot == ROT_CW90 || rot == ROT_CCW90) {
            int axis = m & 12;
            if (axis == 4) axis = 8;
            else if (axis == 8) axis = 4;
            return LEG(id, (m & 3) | axis);
        }
        return v;
    case B_QUARTZ_BLOCK:
        if ((rot == ROT_CW90 || rot == ROT_CCW90) && (m == 3 || m == 4)) return LEG(id, m == 3 ? 4 : 3);
        return v;
    case B_STANDING_SIGN: case 176:
        return LEG(id, (m + rot * 4) & 15);
    case 219: case 220: case 221: case 222: case 223: case 224: case 225: case 226: case 227: case 228: case 229: case 230:
    case 231: case 232: case 233: case 234:
        return LEG(id, rot_facing(m & 7, rot));
    default:
        if (id >= 235 && id <= 250) return LEG(id, fac_hindex(rot_facing(fac_from_hindex(m & 3), rot)));
        return v;
    }
}

static uint16_t leg_mirror(uint16_t v, int mirror) {
    if (mirror == MIRROR_NONE || v == 0) return v;
    int id = LEG_ID(v), m = LEG_META(v);
    if (stairs_id(id)) return LEG(id, (m & 12) | stairs_meta_of(mirror_facing(STAIRS_F[m & 3], mirror)));
    switch (id) {
    case B_TORCH: case 75: case B_REDSTONE_TORCH:
        if (m >= 1 && m <= 4) return LEG(id, torch_meta_of(mirror_facing(TORCH_F[m], mirror)));
        return v;
    case B_LADDER: case B_WALL_SIGN: case B_CHEST: case 146: case B_FURNACE: case B_LIT_FURNACE: case 130: case 177:
        if ((m & 7) >= 2 && (m & 7) <= 5) return LEG(id, (m & ~7) | mirror_facing(m & 7, mirror));
        return v;
    case 23: case 158: case B_HOPPER: case 29: case 33: case 34: case B_END_ROD: case 218:
        return LEG(id, (m & 8) | mirror_facing(m & 7, mirror));
    /* not the anvil (145): BlockAnvil overrides withRotation but not withMirror, so a mirrored template keeps its
     * anvils' facing (the mansion's 1x2_a3) */
    case B_PUMPKIN: case B_LIT_PUMPKIN: case B_END_PORTAL_FRAME: case B_TRIPWIRE_HOOK: case 93: case 94: case 149: case 150:
    case B_COCOA: case B_BED: case B_FENCE_GATE: case 183: case 184: case 185: case 186: case 187:
        return LEG(id, (m & ~3) | fac_hindex(mirror_facing(fac_from_hindex(m & 3), mirror)));
    case B_WOODEN_DOOR: case B_IRON_DOOR: case 193: case 194: case 195: case 196: case 197:
        if (m & 8) return LEG(id, m ^ 1); /* upper half: HINGE cycles */
        /* lower half stores facing.rotateY(); the mirror applies to the real facing */
        return LEG(id, (m & ~3) | fac_hindex(fac_rotate_y(mirror_facing(fac_rotate_y_ccw(fac_from_hindex(m & 3)), mirror))));
    case B_TRAPDOOR: case 167:
        return LEG(id, (m & ~3) | trapdoor_meta_of(mirror_facing(trapdoor_f(m), mirror)));
    case B_LEVER: case B_STONE_BUTTON: case 143: {
        int o = m & 7;
        if (o >= 1 && o <= 4) return LEG(id, (m & 8) | torch_meta_of(mirror_facing(TORCH_F[o], mirror)));
        return v;
    }
    case B_RAIL:
        return LEG(id, rail_mirror(m, mirror));
    case B_GOLDEN_RAIL: case 28: case 157:
        return LEG(id, (m & 8) | rail_mirror(m & 7, mirror));
    case B_VINE:
        if (mirror == MIRROR_LEFT_RIGHT) return LEG(id, (m & 10) | ((m & 1) ? 4 : 0) | ((m & 4) ? 1 : 0));
        return LEG(id, (m & 5) | ((m & 2) ? 8 : 0) | ((m & 8) ? 2 : 0));
    case B_STANDING_SIGN: case 176:
        if (mirror == MIRROR_LEFT_RIGHT) return LEG(id, (8 - m) & 15);
        return LEG(id, (16 - m) & 15);
    case 219: case 220: case 221: case 222: case 223: case 224: case 225: case 226: case 227: case 228: case 229: case 230:
    case 231: case 232: case 233: case 234:
        return LEG(id, mirror_facing(m & 7, mirror));
    default:
        if (id >= 235 && id <= 250) return LEG(id, fac_hindex(mirror_facing(fac_from_hindex(m & 3), mirror)));
        return v;
    }
}

/* ================================================================== bounding boxes */
typedef struct { int x0, y0, z0, x1, y1, z1; } SBB;

static inline SBB sbb(int x0, int y0, int z0, int x1, int y1, int z1) { SBB b = {x0, y0, z0, x1, y1, z1}; return b; }
static inline SBB sbb_empty(void) { return sbb(INT32_MAX, INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN, INT32_MIN); }
static inline SBB sbb_xz(int x0, int z0, int x1, int z1) { return sbb(x0, 1, z0, x1, 512, z1); }
static inline int sbb_intersects(const SBB *a, const SBB *b) {
    return a->x1 >= b->x0 && a->x0 <= b->x1 && a->z1 >= b->z0 && a->z0 <= b->z1 && a->y1 >= b->y0 && a->y0 <= b->y1;
}
static inline int sbb_intersects_xz(const SBB *a, int x0, int z0, int x1, int z1) {
    return a->x1 >= x0 && a->x0 <= x1 && a->z1 >= z0 && a->z0 <= z1;
}
static inline void sbb_expand(SBB *a, const SBB *b) {
    if (b->x0 < a->x0) a->x0 = b->x0;
    if (b->y0 < a->y0) a->y0 = b->y0;
    if (b->z0 < a->z0) a->z0 = b->z0;
    if (b->x1 > a->x1) a->x1 = b->x1;
    if (b->y1 > a->y1) a->y1 = b->y1;
    if (b->z1 > a->z1) a->z1 = b->z1;
}
static inline void sbb_offset(SBB *a, int x, int y, int z) { a->x0 += x; a->y0 += y; a->z0 += z; a->x1 += x; a->y1 += y; a->z1 += z; }
static inline int sbb_inside(const SBB *a, int x, int y, int z) {
    return x >= a->x0 && x <= a->x1 && z >= a->z0 && z <= a->z1 && y >= a->y0 && y <= a->y1;
}
static inline int sbb_xsize(const SBB *a) { return a->x1 - a->x0 + 1; }
static inline int sbb_ysize(const SBB *a) { return a->y1 - a->y0 + 1; }
static inline int sbb_zsize(const SBB *a) { return a->z1 - a->z0 + 1; }

/* StructureBoundingBox.getComponentToAddBoundingBox */
static SBB sbb_component(int x, int y, int z, int ox, int oy, int oz, int sx, int sy, int sz, int facing) {
    switch (facing) {
    case F_NORTH: return sbb(x + ox, y + oy, z - sz + 1 + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + oz);
    case F_SOUTH: return sbb(x + ox, y + oy, z + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + sz - 1 + oz);
    case F_WEST: return sbb(x - sz + 1 + oz, y + oy, z + ox, x + oz, y + sy - 1 + oy, z + sx - 1 + ox);
    case F_EAST: return sbb(x + oz, y + oy, z + ox, x + sz - 1 + oz, y + sy - 1 + oy, z + sx - 1 + ox);
    default: return sbb(x + ox, y + oy, z + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + sz - 1 + oz);
    }
}

/* ================================================================== pieces */
typedef struct Piece {
    int kind;
    SBB bb;
    int facing, mirror, rotation;   /* coordBaseMode (F_NONE for null) and the derived Mirror / Rotation */
    int depth;                      /* componentType */
    int v[32];                      /* per-kind fields */
    SBB *boxes;                     /* per-kind box list (mineshaft room connections, ...) */
    int nboxes, capboxes;
    void *extra;                    /* per-kind heap data, free()d with the piece */
    int64_t tpl_x, tpl_y, tpl_z;    /* template pieces: templatePosition */
} Piece;

typedef struct { Piece **items; int count, cap; } PieceList;

static void plist_add(PieceList *l, Piece *p) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = xrealloc(l->items, sizeof(Piece *) * (size_t)l->cap);
    }
    l->items[l->count++] = p;
}
static Piece *plist_remove_at(PieceList *l, int i) {
    Piece *p = l->items[i];
    memmove(l->items + i, l->items + i + 1, sizeof(Piece *) * (size_t)(l->count - i - 1));
    l->count--;
    return p;
}
static void piece_free(Piece *p) {
    if (!p) return;
    free(p->boxes);
    free(p->extra);
    free(p);
}
static void plist_free(PieceList *l, int free_items) {
    if (free_items)
        for (int i = 0; i < l->count; i++) piece_free(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}
static void piece_add_box(Piece *p, SBB b) {
    if (p->nboxes == p->capboxes) {
        p->capboxes = p->capboxes ? p->capboxes * 2 : 8;
        p->boxes = xrealloc(p->boxes, sizeof(SBB) * (size_t)p->capboxes);
    }
    p->boxes[p->nboxes++] = b;
}

/* StructureComponent.setCoordBaseMode */
static void piece_set_facing(Piece *p, int f) {
    p->facing = f;
    switch (f) {
    case F_SOUTH: p->mirror = MIRROR_LEFT_RIGHT; p->rotation = ROT_NONE; break;
    case F_WEST: p->mirror = MIRROR_LEFT_RIGHT; p->rotation = ROT_CW90; break;
    case F_EAST: p->mirror = MIRROR_NONE; p->rotation = ROT_CW90; break;
    default: p->mirror = MIRROR_NONE; p->rotation = ROT_NONE; break;
    }
}

static Piece *piece_new(int kind, int depth) {
    Piece *p = xcalloc(1, sizeof *p);
    p->kind = kind;
    p->depth = depth;
    piece_set_facing(p, F_NONE);
    return p;
}

static Piece *find_intersecting(const PieceList *l, const SBB *b) {
    for (int i = 0; i < l->count; i++)
        if (sbb_intersects(&l->items[i]->bb, b)) return l->items[i];
    return NULL;
}

static int px(const Piece *p, int x, int z) {
    switch (p->facing) {
    case F_NORTH: case F_SOUTH: return p->bb.x0 + x;
    case F_WEST: return p->bb.x1 - z;
    case F_EAST: return p->bb.x0 + z;
    default: return x;
    }
}
static int py(const Piece *p, int y) { return p->facing == F_NONE ? y : y + p->bb.y0; }
static int pz(const Piece *p, int x, int z) {
    switch (p->facing) {
    case F_NORTH: return p->bb.z1 - z;
    case F_SOUTH: return p->bb.z0 + z;
    case F_WEST: case F_EAST: return p->bb.z0 + x;
    default: return z;
    }
}

static void pset(W *w, const Piece *p, uint16_t v, int x, int y, int z, const SBB *clip) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz)) return;
    if (p->mirror != MIRROR_NONE) v = leg_mirror(v, p->mirror);
    if (p->rotation != ROT_NONE) v = leg_rotate(v, p->rotation);
    gw_set(w, wx, wy, wz, v, 2);
}
static uint16_t pget(W *w, const Piece *p, int x, int y, int z, const SBB *clip) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz)) return 0;
    return gw_get(w, wx, wy, wz);
}
static int psky(W *w, const Piece *p, int x, int y, int z, const SBB *clip) {
    int wx = px(p, x, z), wy = py(p, y + 1), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz)) return 15;
    return gw_light_sky(w, wx, wy, wz);
}
static void pfill_air(W *w, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) pset(w, p, 0, x, y, z, clip);
}
static void pfill(W *w, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1, uint16_t outer, uint16_t inner,
                  int existing_only) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) {
                if (existing_only && pget(w, p, x, y, z, clip) == 0) continue;
                if (y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1) pset(w, p, outer, x, y, z, clip);
                else pset(w, p, inner, x, y, z, clip);
            }
}
typedef uint16_t (*BlockSelector)(void *ctx, JRandom *rand, int x, int y, int z, int edge);
static void pfill_random(W *w, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1, int existing_only,
                         JRandom *rand, BlockSelector sel, void *ctx) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) {
                if (existing_only && pget(w, p, x, y, z, clip) == 0) continue;
                uint16_t v = sel(ctx, rand, x, y, z, y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1);
                pset(w, p, v, x, y, z, clip);
            }
}
static void pmaybe_box(W *w, const Piece *p, const SBB *clip, JRandom *rand, float chance, int x0, int y0, int z0, int x1, int y1, int z1,
                       uint16_t outer, uint16_t inner, int existing_only, int sky_limit) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) {
                if (gr_float(rand) > chance) continue;
                if (existing_only && pget(w, p, x, y, z, clip) == 0) continue;
                if (sky_limit > 0 && psky(w, p, x, y, z, clip) >= sky_limit) continue;
                if (y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1) pset(w, p, outer, x, y, z, clip);
                else pset(w, p, inner, x, y, z, clip);
            }
}
static void prandom_place(W *w, const Piece *p, const SBB *clip, JRandom *rand, float chance, int x, int y, int z, uint16_t v) {
    if (gr_float(rand) < chance) pset(w, p, v, x, y, z, clip);
}
static void prare_fill(W *w, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1, uint16_t v, int existing_only) {
    float f = (float)(x1 - x0 + 1), f2 = (float)(y1 - y0 + 1), f3 = (float)(z1 - z0 + 1);
    float f4 = (float)x0 + f / 2.0f, f5 = (float)z0 + f3 / 2.0f;
    for (int y = y0; y <= y1; y++) {
        float f6 = (float)(y - y0) / f2;
        for (int x = x0; x <= x1; x++) {
            float f7 = ((float)x - f4) / (f * 0.5f);
            for (int z = z0; z <= z1; z++) {
                float f9 = ((float)z - f5) / (f3 * 0.5f);
                if (existing_only && pget(w, p, x, y, z, clip) == 0) continue;
                float f8 = f7 * f7 + f6 * f6 + f9 * f9;
                if (!(f8 <= 1.05f)) continue;
                pset(w, p, v, x, y, z, clip);
            }
        }
    }
}
static void pclear_up(W *w, const Piece *p, int x, int y, int z, const SBB *clip) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz)) return;
    while (!gw_is_air(w, wx, wy, wz) && wy < 255) {
        gw_set(w, wx, wy, wz, 0, 2);
        wy++;
    }
}
static void preplace_down(W *w, const Piece *p, uint16_t v, int x, int y, int z, const SBB *clip) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz)) return;
    while ((gw_is_air(w, wx, wy, wz) || gen_mat_liquid(gw_mat(w, wx, wy, wz))) && wy > 1) {
        gw_set(w, wx, wy, wz, v, 2);
        --wy;
    }
}
static int liquid_in_bb(W *w, const Piece *p, const SBB *clip) {
    int x0 = p->bb.x0 - 1 > clip->x0 ? p->bb.x0 - 1 : clip->x0;
    int y0 = p->bb.y0 - 1 > clip->y0 ? p->bb.y0 - 1 : clip->y0;
    int z0 = p->bb.z0 - 1 > clip->z0 ? p->bb.z0 - 1 : clip->z0;
    int x1 = p->bb.x1 + 1 < clip->x1 ? p->bb.x1 + 1 : clip->x1;
    int y1 = p->bb.y1 + 1 < clip->y1 ? p->bb.y1 + 1 : clip->y1;
    int z1 = p->bb.z1 + 1 < clip->z1 ? p->bb.z1 + 1 : clip->z1;
    for (int x = x0; x <= x1; x++)
        for (int z = z0; z <= z1; z++) {
            if (gen_mat_liquid(gw_mat(w, x, y0, z))) return 1;
            if (gen_mat_liquid(gw_mat(w, x, y1, z))) return 1;
        }
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++) {
            if (gen_mat_liquid(gw_mat(w, x, y, z0))) return 1;
            if (gen_mat_liquid(gw_mat(w, x, y, z1))) return 1;
        }
    for (int z = z0; z <= z1; z++)
        for (int y = y0; y <= y1; y++) {
            if (gen_mat_liquid(gw_mat(w, x0, y, z))) return 1;
            if (gen_mat_liquid(gw_mat(w, x1, y, z))) return 1;
        }
    return 0;
}

/* Block.fullBlock table shared with gen_features.c semantics (IBlockState.isFullBlock) */
static int s_full_block(int id) {
    switch (id) {
    case 0: case 6: case 8: case 9: case 10: case 11: case 20: case 26: case 27: case 28: case 30: case 31: case 32:
    case 34: case 36: case 37: case 38: case 39: case 40: case 44: case 50: case 51: case 52: case 53: case 54: case 55:
    case 59: case 60: case 63: case 64: case 65: case 66: case 67: case 68: case 69: case 70: case 71: case 72: case 75:
    case 76: case 77: case 78: case 79: case 81: case 83: case 85: case 90: case 92: case 93: case 94: case 95: case 96:
    case 101: case 102: case 104: case 105: case 106: case 107: case 108: case 109: case 111: case 113: case 114:
    case 115: case 116: case 117: case 118: case 119: case 120: case 122: case 126: case 127: case 128: case 130:
    case 131: case 132: case 134: case 135: case 136: case 138: case 139: case 140: case 141: case 142: case 143:
    case 144: case 145: case 146: case 147: case 148: case 149: case 150: case 151: case 154: case 156: case 157:
    case 160: case 163: case 164: case 165: case 166: case 167: case 171: case 175: case 176: case 177: case 178:
    case 180: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191:
    case 192: case 193: case 194: case 195: case 196: case 197: case 198: case 199: case 200: case 203: case 205:
    case 207: case 208: case 209: case 212: case 217:
        return 0;
    default:
        return !(id >= 219 && id <= 234);
    }
}

/* BlockChest.correctFacing -> chest meta */
static int chest_correct_meta(W *w, int x, int y, int z) {
    int facing = -1, many = 0;
    for (int i = 0; i < 4; i++) {
        int f = HPLANE[i];
        int id = gw_id(w, x + FDX[f], y, z + FDZ[f]);
        if (id == B_CHEST) return F_NORTH;
        if (!s_full_block(id)) continue;
        if (facing < 0 && !many) { facing = f; continue; }
        facing = -1;
        many = 1;
        break;
    }
    if (facing >= 0) return fac_opposite(facing);
    int f = F_NORTH;
    if (s_full_block(gw_id(w, x + FDX[f], y, z + FDZ[f]))) f = fac_opposite(f);
    if (s_full_block(gw_id(w, x + FDX[f], y, z + FDZ[f]))) f = fac_rotate_y(f);
    if (s_full_block(gw_id(w, x + FDX[f], y, z + FDZ[f]))) f = fac_opposite(f);
    return f;
}

/* [luastruct] for a Lua mod's StructureComponent (mod_lua_struct.c): setBlockState's withMirror then withRotation
 * (mirror 0 NONE, 1 LEFT_RIGHT, 2 FRONT_BACK; rotation 0 NONE, 1 CW90, 2 CW180, 3 CCW90), and generateChest's
 * BlockChest.correctFacing as the chest's metadata */
uint16_t structs_piece_state(uint16_t v, int mirror, int rotation) {
    if (mirror != MIRROR_NONE) v = leg_mirror(v, mirror);
    if (rotation != ROT_NONE) v = leg_rotate(v, rotation);
    return v;
}
int structs_chest_meta(W *w, int x, int y, int z) { return chest_correct_meta(w, x, y, z); }

/* StructureComponent.generateChest(world, bb, rand, BlockPos, loot, state) ; state 0 = correctFacing */
static int pchest_at(W *w, const SBB *clip, JRandom *rand, int x, int y, int z, uint16_t state, const char *loot) {
    if (!sbb_inside(clip, x, y, z) || gw_id(w, x, y, z) == B_CHEST) return 0;
    if (!state) state = LEG(B_CHEST, chest_correct_meta(w, x, y, z));
    gw_set(w, x, y, z, state, 2);
    gw_set_loot_table(w, x, y, z, loot, gr_long(rand)); /* TileEntityChest.setLootTable(loot, random.nextLong()) */
    return 1;
}
static int pchest(W *w, const Piece *p, const SBB *clip, JRandom *rand, int x, int y, int z, const char *loot) {
    return pchest_at(w, clip, rand, px(p, x, z), py(p, y), pz(p, x, z), 0, loot);
}
/* StructureComponent.createDispenser */
static int pdispenser(W *w, const Piece *p, const SBB *clip, JRandom *rand, int x, int y, int z, int facing, const char *loot) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (!sbb_inside(clip, wx, wy, wz) || gw_id(w, wx, wy, wz) == 23) return 0;
    pset(w, p, LEG(23, facing), x, y, z, clip);
    gw_set_loot_table(w, wx, wy, wz, loot, gr_long(rand));
    return 1;
}
/* StructureComponent.generateDoor (door block id: 64 oak, 71 iron, ...) */
static void pdoor(W *w, const Piece *p, const SBB *clip, int x, int y, int z, int facing, int door_id) {
    pset(w, p, LEG(door_id, fac_hindex(fac_rotate_y(facing))), x, y, z, clip);
    pset(w, p, LEG(door_id, 8), x, y + 1, z, clip);
}

/* ================================================================== structure starts */
enum { ST_MINESHAFT, ST_VILLAGE, ST_STRONGHOLD, ST_TEMPLE, ST_MONUMENT, ST_MANSION, ST_FORTRESS, ST_ENDCITY, ST_COUNT };

typedef struct Start {
    int type;
    int cx, cz;
    SBB bb;
    PieceList pieces;
    int sizeable;                   /* isSizeableStructure() */
    int created;                    /* StartMonument.wasCreated */
    int64_t *processed;             /* StartMonument.processed chunk keys */
    int nprocessed, capprocessed;
    int v[8];
} Start;

static void start_update_bb(Start *s) {
    s->bb = sbb_empty();
    for (int i = 0; i < s->pieces.count; i++) sbb_expand(&s->bb, &s->pieces.items[i]->bb);
}
static void start_offset_all(Start *s, int dx, int dy, int dz);
/* StructureStart.markAvailableHeight */
static void start_mark_available_height(Start *s, int sea_level, JRandom *rand, int n) {
    int n2 = sea_level - n;
    int n3 = sbb_ysize(&s->bb) + 1;
    if (n3 < n2) n3 += gr_int(rand, n2 - n3);
    int dy = n3 - s->bb.y1;
    start_offset_all(s, 0, dy, 0);
}
/* StructureStart.setRandomHeight */
static void start_set_random_height(Start *s, JRandom *rand, int lo, int hi) {
    int n3 = hi - lo + 1 - sbb_ysize(&s->bb);
    int n4 = n3 > 1 ? lo + gr_int(rand, n3) : lo;
    int dy = n4 - s->bb.y0;
    start_offset_all(s, 0, dy, 0);
}
static void piece_offset(Piece *p, int dx, int dy, int dz) {
    sbb_offset(&p->bb, dx, dy, dz);
    for (int i = 0; i < p->nboxes; i++) sbb_offset(&p->boxes[i], dx, dy, dz);
    p->tpl_x += dx;
    p->tpl_y += dy;
    p->tpl_z += dz;
}
static void start_offset_all(Start *s, int dx, int dy, int dz) {
    sbb_offset(&s->bb, dx, dy, dz);
    for (int i = 0; i < s->pieces.count; i++) piece_offset(s->pieces.items[i], dx, dy, dz);
}
static void start_free(Start *s) {
    if (!s) return;
    plist_free(&s->pieces, 1);
    free(s->processed);
    free(s);
}

/* ---- fastutil Long2ObjectOpenHashMap<StructureStart> (expected 1024, load factor 0.75) ---- */
typedef struct {
    int64_t *key;
    Start **val;
    int n, mask, size, max_fill;
    int has_null;
    Start *null_val;
} LongMap;

static int64_t fu_mix(int64_t x) {
    uint64_t h = (uint64_t)x * 0x9E3779B97F4A7C15ULL;
    h ^= h >> 32;
    return (int64_t)(h ^ (h >> 16));
}
static int fu_next_pow2(int64_t x) {
    int64_t p = 1;
    while (p < x) p <<= 1;
    return (int)p;
}
static int fu_array_size(int expected, float f) {
    int64_t s = (int64_t)ceil((double)((float)expected / f));
    int n = fu_next_pow2(s);
    return n < 2 ? 2 : n;
}
static int fu_max_fill(int n, float f) {
    int m = (int)ceil((double)((float)n * f));
    return m < n - 1 ? m : n - 1;
}
static void lmap_init(LongMap *m) {
    memset(m, 0, sizeof *m);
    m->n = fu_array_size(1024, 0.75f);
    m->mask = m->n - 1;
    m->max_fill = fu_max_fill(m->n, 0.75f);
    m->key = xcalloc((size_t)m->n + 1, sizeof(int64_t));
    m->val = xcalloc((size_t)m->n + 1, sizeof(Start *));
}
static void lmap_rehash(LongMap *m, int newn) {
    int newmask = newn - 1;
    int64_t *nk = xcalloc((size_t)newn + 1, sizeof(int64_t));
    Start **nv = xcalloc((size_t)newn + 1, sizeof(Start *));
    int i = m->n;
    for (int j = m->size - (m->has_null ? 1 : 0); j-- != 0;) {
        while (m->key[--i] == 0);
        int pos = (int)(fu_mix(m->key[i]) & newmask);
        while (nk[pos] != 0) pos = (pos + 1) & newmask;
        nk[pos] = m->key[i];
        nv[pos] = m->val[i];
    }
    free(m->key);
    free(m->val);
    m->key = nk;
    m->val = nv;
    m->n = newn;
    m->mask = newmask;
    m->max_fill = fu_max_fill(newn, 0.75f);
}
static int lmap_contains(const LongMap *m, int64_t k) {
    if (k == 0) return m->has_null;
    int pos = (int)(fu_mix(k) & m->mask);
    while (m->key[pos] != 0) {
        if (m->key[pos] == k) return 1;
        pos = (pos + 1) & m->mask;
    }
    return 0;
}
static void lmap_put(LongMap *m, int64_t k, Start *v) {
    if (k == 0) {
        if (m->has_null) { m->null_val = v; return; }
        m->has_null = 1;
        m->null_val = v;
    } else {
        int pos = (int)(fu_mix(k) & m->mask);
        while (m->key[pos] != 0) {
            if (m->key[pos] == k) { m->val[pos] = v; return; }
            pos = (pos + 1) & m->mask;
        }
        m->key[pos] = k;
        m->val[pos] = v;
    }
    if (m->size++ >= m->max_fill) lmap_rehash(m, fu_array_size(m->size + 1, 0.75f));
}
/* values() iteration: null key first, then slots from high to low index */
typedef struct { const LongMap *m; int pos, null_pending, remaining; } LMapIter;
static LMapIter lmap_iter(const LongMap *m) { LMapIter it = {m, m->n, m->has_null, m->size}; return it; }
static Start *lmap_next(LMapIter *it) {
    if (it->remaining <= 0) return NULL;
    it->remaining--;
    if (it->null_pending) { it->null_pending = 0; return it->m->null_val; }
    while (--it->pos >= 0)
        if (it->m->key[it->pos] != 0) return it->m->val[it->pos];
    return NULL;
}
static void lmap_free(LongMap *m) {
    for (int i = 0; i < m->n; i++) if (m->key[i]) start_free(m->val[i]);
    if (m->has_null) start_free(m->null_val);
    free(m->key);
    free(m->val);
    memset(m, 0, sizeof *m);
}
static inline int64_t chunk_key(int cx, int cz) { return (int64_t)(((uint64_t)(uint32_t)cx) | ((uint64_t)(uint32_t)cz << 32)); }

/* [luastruct] the same map for a mod's own MapGenStructure (mod_lua_struct.lua keeps the starts; this keeps where
 * structureMap would hold their keys): put in the order recursiveGenerate puts them, read back in values() order */
struct GenStructOrder { LongMap map; };
static Start g_order_mark;   /* every value: only the keys are wanted */
GenStructOrder *gen_struct_order_new(void) {
    GenStructOrder *o = xcalloc(1, sizeof *o);
    lmap_init(&o->map);
    return o;
}
void gen_struct_order_put(GenStructOrder *o, int cx, int cz) { if (o) lmap_put(&o->map, chunk_key(cx, cz), &g_order_mark); }
int gen_struct_order_size(const GenStructOrder *o) { return o ? o->map.size : 0; }
/* the keys in structureMap.values()' order, as x, z pairs: the null key (chunk 0, 0) first, then the slots from the
 * top down (lmap_next); returns how many */
int gen_struct_order_list(const GenStructOrder *o, int *xz, int max) {
    int n = 0;
    if (!o) return 0;
    if (o->map.has_null && n < max) { xz[n * 2] = 0; xz[n * 2 + 1] = 0; n++; }
    for (int pos = o->map.n; --pos >= 0 && n < max;)
        if (o->map.key[pos] != 0) {
            xz[n * 2] = (int)(int32_t)(uint32_t)((uint64_t)o->map.key[pos] & 0xFFFFFFFFu);
            xz[n * 2 + 1] = (int)(int32_t)(uint32_t)((uint64_t)o->map.key[pos] >> 32);
            n++;
        }
    return n;
}
void gen_struct_order_free(GenStructOrder *o) {
    if (!o) return;
    free(o->map.key);
    free(o->map.val);
    free(o);
}

/* ---- MapGenStructure instances ---- */
typedef struct MapGenS {
    int type, enabled;              /* enabled: the generator generates and populates this structure */
    int exists;                     /* the generator owns this MapGenStructure, so it answers getNearestStructurePos /
                                     * isInsideStructure (vanilla's overworld keeps all six even when its settings turn
                                     * one off; its flat generator has only the ones the preset names, and none with
                                     * structures off) */
    int world_set;                  /* MapGenBase.world != null: set by generate, and by getNearestStructurePos of the
                                     * types that assign it */
    JRandom rand;                   /* MapGenBase.rand */
    LongMap map;                    /* structureMap */
    /* parameters */
    int distance, size;             /* village */
    int temple_distance;            /* scattered features */
    double mineshaft_chance;
    double sh_distance;             /* stronghold */
    int sh_count, sh_spread, sh_ran;
    int *sh_cx, *sh_cz;
    int spacing, separation;        /* monument */
    struct SData *sdata;            /* MapGenStructureData (gen_structures_io.inc); NULL until initializeStructureData */
} MapGenS;
typedef struct SData SData;

struct StructGen {
    MapGenS gens[ST_COUNT];
    int order[ST_COUNT], norder;    /* generate / generateStructure order */
};

typedef struct {
    ChunkGenerator *g;
    W *w;
    MapGenS *m;
} SCtx;

/* World.setRandomSeed(x, z, salt) */
static void world_set_random_seed(JRandom *r, int64_t seed, int x, int z, int salt) {
    int64_t s = jl_add(jl_add(jl_add(jl_mul((int64_t)x, 341873128712LL), jl_mul((int64_t)z, 132897987541LL)), seed), (int64_t)salt);
    jr_seed(r, s);
}

/* BiomeProvider.areBiomesViable(x, z, radius, list) */
static int biomes_viable(ChunkGenerator *g, int x, int z, int radius, const int *allowed, int nallowed) {
    int x0 = (x - radius) >> 2, z0 = (z - radius) >> 2, x1 = (x + radius) >> 2, z1 = (z + radius) >> 2;
    int wd = x1 - x0 + 1, ht = z1 - z0 + 1;
    int stackbuf[1024];
    int *arr = wd * ht <= 1024 ? stackbuf : xmalloc(sizeof(int) * (size_t)(wd * ht));
    gen_provider_biomes_for_generation(g, x0, z0, wd, ht, arr);
    int ok = 1;
    for (int i = 0; i < wd * ht && ok; i++) {
        int found = 0;
        for (int k = 0; k < nallowed; k++) if (allowed[k] == arr[i]) { found = 1; break; }
        if (!found) ok = 0;
    }
    if (arr != stackbuf) free(arr);
    return ok;
}

/* BiomeProvider.findBiomePosition; returns 1 and writes block x/z when found */
static int find_biome_position(ChunkGenerator *g, int x, int z, int radius, const int *allowed, int nallowed, JRandom *rand, int *ox, int *oz) {
    if (g->single_biome >= 0) {
        int ok = 0;
        for (int k = 0; k < nallowed; k++) if (allowed[k] == g->single_biome) ok = 1;
        if (!ok) return 0;
        int a = gr_int(rand, radius * 2 + 1);
        int b = gr_int(rand, radius * 2 + 1);
        *ox = x - radius + a;
        *oz = z - radius + b;
        return 1;
    }
    int x0 = (x - radius) >> 2, z0 = (z - radius) >> 2, x1 = (x + radius) >> 2, z1 = (z + radius) >> 2;
    int wd = x1 - x0 + 1, ht = z1 - z0 + 1;
    int *arr = xmalloc(sizeof(int) * (size_t)(wd * ht));
    layers_get_gen(g->layers, x0, z0, wd, ht, arr);
    int found = 0, n = 0;
    for (int i = 0; i < wd * ht; i++) {
        int ok = 0;
        for (int k = 0; k < nallowed; k++) if (allowed[k] == arr[i]) { ok = 1; break; }
        if (!ok) continue;
        if (found && gr_int(rand, n + 1) != 0) continue;
        *ox = (x0 + i % wd) << 2;
        *oz = (z0 + i / wd) << 2;
        found = 1;
        ++n;
    }
    free(arr);
    return found;
}

/* Math.round(double) (JDK 8) */
static int64_t java_round(double a) {
    uint64_t bits;
    memcpy(&bits, &a, sizeof bits);
    int64_t biased_exp = (int64_t)((bits & 0x7FF0000000000000ULL) >> 52);
    int64_t shift = (53 - 2 + 1023) - biased_exp;   /* SIGNIFICAND_WIDTH - 2 + EXP_BIAS */
    if ((shift & -64) == 0) {
        int64_t r = (int64_t)((bits & 0x000FFFFFFFFFFFFFULL) | 0x0010000000000000ULL);
        if ((int64_t)bits < 0) r = -r;
        return ((r >> shift) + 1) >> 1;
    }
    return jd2l(a);
}

/* ChunkPrimer.findGroundBlockIdx, with vanilla's indexing: it starts from (x << 12 | z << 8) + 256 - 1 and adds y,
 * so it scans the next column along z (z + 1; past z 15 that is x + 1, z 0) one block lower and answers that
 * column's top block + 1. MapGenEndCity.getYPosForStructure and WoodlandMansion.Start place their starts with it
 * (and drop the start below 60), so the bug is part of where vanilla's End cities and mansions stand. */
static int primer_ground(const Primer *p, int x, int z) {
    int base = ((x << 12) | (z << 8)) + 256 - 1;
    for (int y = 255; y >= 0; y--)
        if (base + y < 65536 && p->data[base + y] != 0) return y;
    return 0;
}

/* ================================================================== templates (Template / PlacementSettings) */
typedef struct {
    int x, y, z;
    uint16_t state;
    int is_structure_block_data;    /* STRUCTURE_BLOCK in DATA mode */
    char *data;                     /* its "metadata" string */
    Nbt *te;                        /* BlockInfo.tileentityData */
} TplBlock;

typedef struct {                    /* Template.EntityInfo */
    double px, py, pz;
    int bx, by, bz;
    Nbt *nbt;
} TplEntity;

typedef struct Template {
    char name[96];
    int loaded;
    int sx, sy, sz;
    TplBlock *blocks;
    int count;
    TplEntity *ents;
    int nents;
} Template;

typedef struct {
    int mirror, rotation;
    int ignore_entities;
    int replaced_block;             /* -1 none */
    int has_bb;
    SBB bb;
    int ignore_structure_block;
    float integrity;
    JRandom *random;                /* setRandom */
    int has_seed;
    int64_t seed;
} Placement;

static Placement placement_default(void) {
    Placement p;
    memset(&p, 0, sizeof p);
    p.replaced_block = -1;
    p.ignore_structure_block = 1;
    p.integrity = 1.0f;
    return p;
}

uint8_t *assets_load(const char *ns, const char *path, size_t *len);

static Template *template_get(W *w, const char *name, int server);   /* TemplateManager.getTemplate */

/* Template.transformedBlockPos */
static void tpl_transform(int x, int y, int z, int mirror, int rotation, int *ox, int *oy, int *oz) {
    switch (mirror) {
    case MIRROR_LEFT_RIGHT: z = -z; break;
    case MIRROR_FRONT_BACK: x = -x; break;
    default: break;
    }
    *oy = y;
    switch (rotation) {
    case ROT_CW180: *ox = -x; *oz = -z; return;
    case ROT_CCW90: *ox = z; *oz = -x; return;
    case ROT_CW90: *ox = -z; *oz = x; return;
    default: *ox = x; *oz = z; return;
    }
}

/* Template.getZeroPositionWithTransform. The bytecode decrements both sizes first, whatever the mirror (iinc 3, -1;
 * iinc 4, -1); a decompiler shows the decrement inside the mirror tests, which put a rotated fossil or mansion room
 * one block off. */
static void tpl_zero_pos(int x, int y, int z, int mirror, int rotation, int sx, int sz, int *ox, int *oy, int *oz) {
    int n = sx - 1, n2 = sz - 1;
    int n3 = mirror == MIRROR_FRONT_BACK ? n : 0;
    int n4 = mirror == MIRROR_LEFT_RIGHT ? n2 : 0;
    *oy = y;
    switch (rotation) {
    case ROT_CW90: *ox = x + n2 - n4; *oz = z + n3; return;
    case ROT_CW180: *ox = x + n - n3; *oz = z + n2 - n4; return;
    case ROT_CCW90: *ox = x + n4; *oz = z + n - n3; return;
    default: *ox = x + n3; *oz = z + n4; return;
    }
}

/* PlacementSettings.getRandom(pos) -> fills *tmp when a fresh Random is needed */
static JRandom *placement_random(const Placement *ps, int x, int z, JRandom *tmp) {
    if (ps->random) return ps->random;
    if (ps->has_seed) {
        jr_seed(tmp, ps->seed == 0 ? 0 : ps->seed);
        return tmp;
    }
    int64_t s = jl_add(jl_add((int64_t)ji_add(ji_mul(ji_mul(x, x), 4987142), ji_mul(x, 5947611)),
                              jl_mul((int64_t)ji_mul(z, z), 4392871LL)),
                       (int64_t)ji_mul(z, 389711)) ^ 0x3AD8025FLL;
    jr_seed(tmp, s);
    return tmp;
}

/* Template.transformedVec3d */
static void tpl_transform_vec(double x, double y, double z, int mirror, int rotation, double *ox, double *oy, double *oz) {
    switch (mirror) {
    case MIRROR_LEFT_RIGHT: z = 1.0 - z; break;
    case MIRROR_FRONT_BACK: x = 1.0 - x; break;
    default: break;
    }
    *oy = y;
    switch (rotation) {
    case ROT_CW180: *ox = 1.0 - x; *oz = 1.0 - z; return;
    case ROT_CCW90: *ox = z; *oz = 1.0 - x; return;
    case ROT_CW90: *ox = 1.0 - z; *oz = x; return;
    default: *ox = x; *oz = z; return;
    }
}

static Nbt *nbt_num(TagType t, double v) {
    Nbt *n = nbt_new(t, NULL);
    if (t == TAG_FLOAT || t == TAG_DOUBLE) n->v.d = v;
    else n->v.i = (int64_t)v;
    return n;
}

static Nbt *nbt_pos_list(double x, double y, double z) {
    Nbt *pos = nbt_new(TAG_LIST, "Pos");
    pos->list_type = TAG_DOUBLE;
    nbt_add(pos, nbt_num(TAG_DOUBLE, x));
    nbt_add(pos, nbt_num(TAG_DOUBLE, y));
    nbt_add(pos, nbt_num(TAG_DOUBLE, z));
    return pos;
}


/* UUID.randomUUID() for a template entity: version 4 from a generator of its own (never the world's or the
 * populate Random), one per thread */
static void tpl_random_uuid(int64_t *most, int64_t *least) {
    static __thread JRandom r;
    static __thread int seeded;
    if (!seeded) {
        jr_seed(&r, (int64_t)time(NULL) ^ (int64_t)(intptr_t)&r ^ 0x5DEECE66DLL);
        seeded = 1;
    }
    *most = (int64_t)(((uint64_t)jr_next_long(&r) & ~0xF000ULL) | 0x4000ULL);
    *least = (int64_t)(((uint64_t)jr_next_long(&r) & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL);
}

/* EnumFacing horizontal indices (EnumFacing.byHorizontalIndex: SOUTH 0, WEST 1, NORTH 2, EAST 3) turned by a
 * Rotation as EntityHanging.getRotatedYaw turns facingDirection: CLOCKWISE_90 is rotateY, COUNTERCLOCKWISE_90
 * rotateYCCW, CLOCKWISE_180 getOpposite */
static int hfacing_rotate(int h, int rotation) {
    switch (rotation) {
    case ROT_CW90: return (h + 1) & 3;
    case ROT_CW180: return (h + 2) & 3;
    case ROT_CCW90: return (h + 3) & 3;
    default: return h;
    }
}

/* Template.addEntitiesToWorld: every stored entity inside the box, its compound given the transformed Pos and a
 * random UUID, created (EntityList.createEntityFromNBT), then setLocationAndAngles with
 *   yaw = getMirroredYaw(mirror) + (rotationYaw - getRotatedYaw(rotation))
 * where rotationYaw is the value readFromNBT left (Rotation[0] % 360). EntityHanging overrides both getters: they
 * turn facingDirection (mirror.toRotation(facing), then the rotation) and add 90 for COUNTERCLOCKWISE_90 and 270 for
 * CLOCKWISE_90; its setPosition makes the hanging position the block the transformed Pos is in. A leash knot has no
 * facing, so Mirror.toRotation throws there and the entities after it are not placed. */
static void template_add_entities(W *w, const Template *t, int x, int y, int z, const Placement *ps) {
    for (int i = 0; i < t->nents; i++) {
        const TplEntity *e = &t->ents[i];
        int bx, by, bz;
        tpl_transform(e->bx, e->by, e->bz, ps->mirror, ps->rotation, &bx, &by, &bz);
        if (ps->has_bb && !sbb_inside(&ps->bb, bx + x, by + y, bz + z)) continue;
        Nbt *tag = gw_nbt_clone(e->nbt);
        if (!tag) continue;
        double vx, vy, vz;
        tpl_transform_vec(e->px, e->py, e->pz, ps->mirror, ps->rotation, &vx, &vy, &vz);
        vx += x; vy += y; vz += z;
        Nbt *pos = nbt_new(TAG_LIST, "Pos");
        pos->list_type = TAG_DOUBLE;
        nbt_add(pos, nbt_num(TAG_DOUBLE, vx));
        nbt_add(pos, nbt_num(TAG_DOUBLE, vy));
        nbt_add(pos, nbt_num(TAG_DOUBLE, vz));
        nbt_add(tag, pos);
        int64_t most, least;
        tpl_random_uuid(&most, &least);
        nbt_set_int(tag, TAG_LONG, "UUIDMost", most);
        nbt_set_int(tag, TAG_LONG, "UUIDLeast", least);
        const char *id = nbt_string(tag, "id", "");
        if (!strncmp(id, "minecraft:", 10)) id += 10;
        if (!strcmp(id, "leash_knot")) { nbt_free(tag); return; }
        float f;
        if (!strcmp(id, "item_frame") || !strcmp(id, "painting")) {
            /* readEntityFromNBT: updateFacingWithBoundingBox(byHorizontalIndex(Facing)) sets rotationYaw = index * 90 */
            int h = (int)(int8_t)nbt_int(tag, "Facing", 0) % 4;
            if (h < 0) h = -h;
            float ry0 = (float)(h * 90);
            float wy = wrap_degrees(ry0);
            static const float HANG_ADD[4] = {0.0f, 270.0f, 180.0f, 90.0f};   /* NONE, CW90, CW180, CCW90 */
            /* Mirror.toRotation(facing): CLOCKWISE_180 for LEFT_RIGHT on the z axis (north / south) and FRONT_BACK
             * on the x axis (west / east) */
            int mrot = (ps->mirror == MIRROR_LEFT_RIGHT && (h == 0 || h == 2)) ||
                       (ps->mirror == MIRROR_FRONT_BACK && (h == 1 || h == 3)) ? ROT_CW180 : ROT_NONE;
            h = hfacing_rotate(h, mrot);
            float my = wy + HANG_ADD[mrot];
            h = hfacing_rotate(h, ps->rotation);
            float rr = wy + HANG_ADD[ps->rotation];
            f = my + (ry0 - rr);
            nbt_set_int(tag, TAG_BYTE, "Facing", h);
            nbt_set_int(tag, TAG_INT, "TileX", mh_floor(vx));   /* EntityHanging.setPosition: new BlockPos(x, y, z) */
            nbt_set_int(tag, TAG_INT, "TileY", mh_floor(vy));
            nbt_set_int(tag, TAG_INT, "TileZ", mh_floor(vz));
        } else {
            /* Entity.readFromNBT: setRotation(Rotation[0], Rotation[1]) keeps yaw % 360 */
            const Nbt *rot = nbt_get(tag, "Rotation");
            float yaw = rot && rot->type == TAG_LIST && rot->count >= 1 ? (float)rot->children[0]->v.d : 0.0f;
            float r0 = fmodf(yaw, 360.0f);
            float wy = wrap_degrees(r0);
            float my = ps->mirror == MIRROR_LEFT_RIGHT ? -wy : ps->mirror == MIRROR_FRONT_BACK ? 180.0f - wy : wy;
            float ry = wy + (ps->rotation == ROT_CW180 ? 180.0f : ps->rotation == ROT_CCW90 ? 270.0f : ps->rotation == ROT_CW90 ? 90.0f : 0.0f);
            f = my + (r0 - ry);
        }
        gw_spawn_template_entity(w, tag, f);
    }
}

/* Template.addBlocksToWorld(world, pos, BlockRotationProcessor(pos, settings), settings, flags) */
static void template_place(W *w, const Template *t, int x, int y, int z, const Placement *ps, int flags) {
    if (!t || !t->loaded || (t->count == 0 && (ps->ignore_entities || t->nents == 0)) || t->sx < 1 || t->sy < 1 || t->sz < 1) return;
    JRandom tmp;
    JRandom *r = placement_random(ps, x, z, &tmp);
    for (int i = 0; i < t->count; i++) {
        const TplBlock *b = &t->blocks[i];
        int tx, ty, tz;
        tpl_transform(b->x, b->y, b->z, ps->mirror, ps->rotation, &tx, &ty, &tz);
        tx += x; ty += y; tz += z;
        if (!(ps->integrity >= 1.0f || gr_float(r) <= ps->integrity)) continue;
        int id = LEG_ID(b->state);
        if (ps->replaced_block >= 0 && ps->replaced_block == id) continue;
        if (ps->ignore_structure_block && id == 255) continue;
        if (ps->has_bb && !sbb_inside(&ps->bb, tx, ty, tz)) continue;
        uint16_t v = leg_rotate(leg_mirror(b->state, ps->mirror), ps->rotation);
        if (b->te) {
            /* an existing tile entity is swapped out through a BARRIER, so setBlockState then always reports a
             * change; otherwise the data is only applied when the state actually changed */
            int changed = gw_has_tile(w, tx, ty, tz) || gw_get(w, tx, ty, tz) != v;
            gw_set(w, tx, ty, tz, v, flags);
            if (changed && LEG_ID(v) == 144 && (LEG_META(v) & 7) == 1) {
                /* TileEntitySkull.mirror / .rotate on a floor skull (the end ship's dragon head): Rot is 0..15 */
                Nbt *te = gw_nbt_clone(b->te);
                if (te) {
                    int rot = (int)nbt_int(te, "Rot", 0) & 15;
                    int half = rot > 8 ? rot - 16 : rot;
                    if (ps->mirror == MIRROR_FRONT_BACK) rot = (16 - half) % 16;
                    else if (ps->mirror == MIRROR_LEFT_RIGHT) rot = (8 - half + 16) % 16;
                    rot = ps->rotation == ROT_CW180 ? (rot + 8) % 16 : ps->rotation == ROT_CCW90 ? (rot + 12) % 16
                        : ps->rotation == ROT_CW90 ? (rot + 4) % 16 : rot;
                    nbt_set_int(te, TAG_BYTE, "Rot", rot);
                    gw_set_tile_nbt(w, tx, ty, tz, te);
                    nbt_free(te);
                }
            } else if (changed) {
                gw_set_tile_nbt(w, tx, ty, tz, b->te);
            }
        } else {
            gw_set(w, tx, ty, tz, v, flags);
        }
    }
    /* the second pass: notifyNeighborsRespectDebug(pos, block, false) at every template block in the box but the
     * replaced block's - with no integrity draw and structure blocks included - once all are placed, and
     * TileEntity.markDirty where the block came with tile entity data and a tile entity stands there. A mansion
     * room's mushrooms come off here when the room is too bright for them (BlockBush.checkAndDropBlock). Then the
     * entities. */
    if (gw_notify_neighbors_fn)
        for (int i = 0; i < t->count; i++) {
            const TplBlock *b = &t->blocks[i];
            int id = LEG_ID(b->state);
            if (ps->replaced_block >= 0 && ps->replaced_block == id) continue;
            int tx, ty, tz;
            tpl_transform(b->x, b->y, b->z, ps->mirror, ps->rotation, &tx, &ty, &tz);
            tx += x; ty += y; tz += z;
            if (ps->has_bb && !sbb_inside(&ps->bb, tx, ty, tz)) continue;
            gw_notify_neighbors_fn(w, tx, ty, tz, id);
            if (b->te && gw_tile_mark_dirty_fn) gw_tile_mark_dirty_fn(w, tx, ty, tz);   /* [blocks] */
        }
    if (!ps->ignore_entities) template_add_entities(w, t, x, y, z, ps);
}

/* Template.getDataBlocks: calls fn for each DATA structure block inside the placement box */
typedef void (*DataMarkerFn)(void *ctx, const char *marker, int x, int y, int z);
static void template_data_blocks(const Template *t, int x, int y, int z, const Placement *ps, DataMarkerFn fn, void *ctx) {
    if (!t || !t->loaded) return;
    for (int i = 0; i < t->count; i++) {
        const TplBlock *b = &t->blocks[i];
        if (!b->is_structure_block_data) continue;
        int tx, ty, tz;
        tpl_transform(b->x, b->y, b->z, ps->mirror, ps->rotation, &tx, &ty, &tz);
        tx += x; ty += y; tz += z;
        if (ps->has_bb && !sbb_inside(&ps->bb, tx, ty, tz)) continue;
        fn(ctx, b->data ? b->data : "", tx, ty, tz);
    }
}

/* ---- data markers (Template.getDataBlocks returns a java.util.HashMap<BlockPos, String>) ---- */
typedef struct {
    int x, y, z;
    int bucket;
    const char *marker;
} WmMarker;
typedef struct {
    WmMarker *items;
    int count, cap;
} WmMarkerList;

static void wm_marker_cb(void *ctx, const char *marker, int x, int y, int z) {
    WmMarkerList *ml = ctx;
    if (ml->count == ml->cap) {
        ml->cap = ml->cap ? ml->cap * 2 : 16;
        ml->items = xrealloc(ml->items, sizeof(WmMarker) * (size_t)ml->cap);
    }
    WmMarker *m = &ml->items[ml->count++];
    m->x = x;
    m->y = y;
    m->z = z;
    m->marker = marker;
    m->bucket = 0;
}

static int wm_pos_hash_spread(const WmMarker *m) {
    int32_t h = ji_add(ji_mul(ji_add(m->y, ji_mul(m->z, 31)), 31), m->x); /* Vec3i.hashCode */
    return (int32_t)((uint32_t)h ^ ((uint32_t)h >> 16));                 /* HashMap.hash */
}

/* Reorders markers into HashMap iteration order (positions are distinct, so every put is an insertion). */
static void wm_hashmap_order(WmMarkerList *ml) {
    int n = ml->count;
    if (n <= 1) return;
    int *spread = xmalloc(sizeof(int) * (size_t)n);
    for (int i = 0; i < n; i++) spread[i] = wm_pos_hash_spread(&ml->items[i]);
    int cap = 16, thr = 12;
    for (int i = 0; i < n; i++) {
        /* putVal: a bin that reaches 9 nodes triggers treeifyBin, which resizes while the table is < 64 */
        int bin = 0;
        for (int k = 0; k < i; k++)
            if ((spread[k] & (cap - 1)) == (spread[i] & (cap - 1))) bin++;
        if (bin >= 8 && cap < 64) {
            cap <<= 1;
            thr = (int)((float)cap * 0.75f);
        }
        if (i + 1 > thr) {
            cap <<= 1;
            thr = (int)((float)cap * 0.75f);
        }
    }
    for (int i = 0; i < n; i++) ml->items[i].bucket = spread[i] & (cap - 1);
    free(spread);
    /* stable insertion sort by bucket (bins keep insertion order across resizes) */
    for (int i = 1; i < n; i++) {
        WmMarker t = ml->items[i];
        int j = i - 1;
        while (j >= 0 && ml->items[j].bucket > t.bucket) {
            ml->items[j + 1] = ml->items[j];
            j--;
        }
        ml->items[j + 1] = t;
    }
}

/* Template.getDataBlocks returns a HashMap<BlockPos, String>: handle the markers in its iteration order */
static void template_data_blocks_hashed(const Template *t, int x, int y, int z, const Placement *ps, DataMarkerFn fn, void *ctx) {
    WmMarkerList ml = {0};
    template_data_blocks(t, x, y, z, ps, wm_marker_cb, &ml);
    wm_hashmap_order(&ml);
    for (int i = 0; i < ml.count; i++) fn(ctx, ml.items[i].marker, ml.items[i].x, ml.items[i].y, ml.items[i].z);
    free(ml.items);
}

/* Template.transformedSize */
static void tpl_transformed_size(const Template *t, int rotation, int *sx, int *sy, int *sz) {
    if (rotation == ROT_CW90 || rotation == ROT_CCW90) { *sx = t->sz; *sy = t->sy; *sz = t->sx; }
    else { *sx = t->sx; *sy = t->sy; *sz = t->sz; }
}

/* NBTUtil.readBlockState -> legacy value via the block registry (templates only) */
static uint16_t tpl_state_from_nbt(const Nbt *entry) {
    const char *name = nbt_string(entry, "Name", "minecraft:air");
    char buf[512];
    int len = snprintf(buf, sizeof buf, "%s", name);
    const Nbt *props = nbt_get(entry, "Properties");
    if (props && props->type == TAG_COMPOUND && props->count > 0) {
        len += snprintf(buf + len, sizeof buf - (size_t)len, "[");
        for (int i = 0; i < props->count && len < (int)sizeof buf - 2; i++) {
            const Nbt *pr = props->children[i];
            len += snprintf(buf + len, sizeof buf - (size_t)len, "%s%s=%s", i ? "," : "", pr->name ? pr->name : "", pr->str ? pr->str : "");
        }
        if (len < (int)sizeof buf - 1) len += snprintf(buf + len, sizeof buf - (size_t)len, "]");
    }
    BState s = bs_parse(buf);
    if (s == BS_AIR) {
        int id = gen_block_id_from_name(name);
        return id > 0 ? LEG(id, 0) : 0;
    }
    int id;
    int meta = block_state_to_legacy(s, &id);
    return LEG(id, meta);
}

/* Template.read: size, palette, blocks (with the DATA structure block markers) and entities of a template compound */
static void template_parse(Template *t, const Nbt *root) {
    const Nbt *size = nbt_get(root, "size");
    if (size && size->type == TAG_LIST && size->count == 3) {
        t->sx = (int)size->children[0]->v.i;
        t->sy = (int)size->children[1]->v.i;
        t->sz = (int)size->children[2]->v.i;
    }
    const Nbt *palette = nbt_get(root, "palette");
    int npal = palette && palette->type == TAG_LIST ? palette->count : 0;
    uint16_t *pal = xcalloc((size_t)(npal ? npal : 1), sizeof(uint16_t));
    for (int i = 0; i < npal; i++) pal[i] = tpl_state_from_nbt(palette->children[i]);
    const Nbt *blocks = nbt_get(root, "blocks");
    if (blocks && blocks->type == TAG_LIST) {
        t->blocks = xcalloc((size_t)(blocks->count ? blocks->count : 1), sizeof(TplBlock));
        for (int i = 0; i < blocks->count; i++) {
            const Nbt *b = blocks->children[i];
            const Nbt *pos = nbt_get(b, "pos");
            TplBlock *tb = &t->blocks[t->count++];
            if (pos && pos->type == TAG_LIST && pos->count == 3) {
                tb->x = (int)pos->children[0]->v.i;
                tb->y = (int)pos->children[1]->v.i;
                tb->z = (int)pos->children[2]->v.i;
            }
            int si = (int)nbt_int(b, "state", 0);
            tb->state = si >= 0 && si < npal ? pal[si] : 0;
            const Nbt *te = nbt_get(b, "nbt");
            if (te && LEG_ID(tb->state) == 255 && !strcmp(nbt_string(te, "mode", ""), "DATA")) {
                tb->is_structure_block_data = 1;
                tb->data = xstrdup(nbt_string(te, "metadata", ""));
            }
            if (te && te->type == TAG_COMPOUND) tb->te = gw_nbt_clone(te);
        }
    }
    const Nbt *ents = nbt_get(root, "entities");
    if (ents && ents->type == TAG_LIST && ents->count > 0) {
        t->ents = xcalloc((size_t)ents->count, sizeof(TplEntity));
        for (int i = 0; i < ents->count; i++) {
            const Nbt *e = ents->children[i];
            const Nbt *pos = nbt_get(e, "pos"), *bp = nbt_get(e, "blockPos"), *data = nbt_get(e, "nbt");
            if (!data || data->type != TAG_COMPOUND) continue; /* entries without "nbt" are dropped */
            TplEntity *te = &t->ents[t->nents++];
            if (pos && pos->type == TAG_LIST && pos->count == 3) {
                te->px = pos->children[0]->v.d;
                te->py = pos->children[1]->v.d;
                te->pz = pos->children[2]->v.d;
            }
            if (bp && bp->type == TAG_LIST && bp->count == 3) {
                te->bx = (int)bp->children[0]->v.i;
                te->by = (int)bp->children[1]->v.i;
                te->bz = (int)bp->children[2]->v.i;
            }
            te->nbt = gw_nbt_clone(data);
        }
    }
    free(pal);
    t->loaded = 1;
}

static void template_release(Template *t) {
    for (int i = 0; i < t->count; i++) { free(t->blocks[i].data); nbt_free(t->blocks[i].te); }
    for (int i = 0; i < t->nents; i++) nbt_free(t->ents[i].nbt);
    free(t->blocks);
    free(t->ents);
    memset(t, 0, sizeof *t);
}

/* TileEntityStructure.load: Template.read(root) then addBlocksToWorldChunk(world, pos, PlacementSettings with the
 * tile's mirror / rotation / ignoreEntities, no chunk box, no replaced block, structure blocks placed, and below full
 * integrity setIntegrity + setSeed). Mirror and rotation are the vanilla enum ordinals. */
int gen_template_place_nbt(World *w, const Nbt *root, int x, int y, int z, int mirror, int rotation, int ignore_entities,
                           float integrity, int64_t seed) {
    if (!w || !root) return 0;
    Template t;
    memset(&t, 0, sizeof t);
    template_parse(&t, root);
    Placement ps = placement_default();
    ps.mirror = mirror >= 0 && mirror <= 2 ? mirror : MIRROR_NONE;
    ps.rotation = rotation >= 0 && rotation <= 3 ? rotation : ROT_NONE;
    ps.ignore_entities = ignore_entities;
    ps.ignore_structure_block = 0;
    if (integrity < 1.0f) {
        ps.integrity = integrity < 0.0f ? 0.0f : integrity;
        ps.has_seed = 1;
        ps.seed = seed;
    }
    template_place(w, &t, x, y, z, &ps, 2);
    template_release(&t);
    return 1;
}

/* ================================================================== TemplateManager
 * One per save, like SaveHandler.getStructureTemplateManager (every dimension of a save shares it), and shared with
 * the structure blocks (structure_block.c, through gen_templates_*): a template saved by a structure block is what
 * the generator places from then on, and one the generator cached is what a structure block loads. The map is keyed
 * by the resource path alone, as vanilla's is. Entries are never moved (the generator holds a Template while it
 * places it) and live until another save is bound. Server thread only. */
typedef struct {
    char path[160];
    Nbt *root;              /* the fixed compound (an empty Template's when nothing could be read) */
    Template t;             /* Template.read of root; t.loaded is 0 for the empty stand-in */
} TmEntry;
static TmEntry **tm_entries;
static int tm_count;
static char tm_dir[1100];

static void tm_bind(W *w) {
    if (!w || !strcmp(tm_dir, w->dir)) return;      /* no world (tests, /locate without one): the current save */
    for (int i = 0; i < tm_count; i++) {
        template_release(&tm_entries[i]->t);
        nbt_free(tm_entries[i]->root);
        free(tm_entries[i]);
    }
    free(tm_entries);
    tm_entries = NULL;
    tm_count = 0;
    snprintf(tm_dir, sizeof tm_dir, "%s", w->dir);
}

/* ResourceLocation(name): "namespace:path", minecraft when there is no namespace; both lower-cased */
static void tm_location(const char *name, char *ns, size_t nn, char *path, size_t pn) {
    const char *colon = strchr(name, ':');
    if (colon && colon - name > 1) snprintf(ns, nn, "%.*s", (int)(colon - name), name);
    else snprintf(ns, nn, "minecraft");
    snprintf(path, pn, "%s", colon ? colon + 1 : name);
    for (char *p = ns; *p; p++) *p = (char)tolower((unsigned char)*p);
    for (char *p = path; *p; p++) *p = (char)tolower((unsigned char)*p);
}

static TmEntry *tm_find(const char *path) {
    for (int i = 0; i < tm_count; i++) if (!strcmp(tm_entries[i]->path, path)) return tm_entries[i];
    return NULL;
}

static TmEntry *tm_store(const char *path, Nbt *root, int parse) {
    TmEntry *e = tm_find(path);
    if (!e) {
        tm_entries = xrealloc(tm_entries, sizeof *tm_entries * (size_t)(tm_count + 1));
        e = tm_entries[tm_count++] = xcalloc(1, sizeof *e);
        snprintf(e->path, sizeof e->path, "%s", path);
    } else {
        template_release(&e->t);
        if (e->root != root) nbt_free(e->root);
    }
    e->root = root;
    snprintf(e->t.name, sizeof e->t.name, "%s", path);
    if (parse) template_parse(&e->t, root);
    return e;
}

/* Template.writeToNBT of a new Template() */
static Nbt *tm_empty_root(void) {
    Nbt *t = nbt_new(TAG_COMPOUND, "");
    const char *lists[3] = {"palette", "blocks", "entities"};
    for (int i = 0; i < 3; i++) {
        Nbt *l = nbt_new(TAG_LIST, lists[i]);
        l->list_type = TAG_COMPOUND;
        nbt_add(t, l);
    }
    Nbt *size = nbt_new(TAG_LIST, "size");
    size->list_type = TAG_INT;
    for (int i = 0; i < 3; i++) nbt_add(size, nbt_new(TAG_INT, NULL));
    nbt_add(t, size);
    nbt_set_string(t, "author", "?");
    nbt_set_int(t, TAG_INT, "DataVersion", 1343);
    return t;
}

/* TemplateManager.readTemplateFromStream: CompressedStreamTools.readCompressed, DataVersion 500 when there is no
 * numeric one, then fixer.process(FixTypes.STRUCTURE); a read or fixer exception makes the read fail (NULL) */
static Nbt *tm_read_gzip(const uint8_t *gz, size_t len) {
    size_t rawlen = 0;
    uint8_t *raw = gzip_decompress(gz, len, &rawlen);
    if (!raw) return NULL;
    Nbt *root = nbt_parse(raw, rawlen);
    free(raw);
    if (!root) return NULL;
    const Nbt *dv = nbt_get(root, "DataVersion");
    if (!dv || dv->type < TAG_BYTE || dv->type > TAG_DOUBLE) nbt_set_int(root, TAG_INT, "DataVersion", 500);
    if (!datafix_process(DF_STRUCTURE, root)) { nbt_free(root); return NULL; }
    return root;
}

/* TemplateManager.readTemplateFromJar: /assets/<namespace>/structures/<path>.nbt on the class path */
static Nbt *tm_read_jar(const char *ns, const char *path) {
    char res[200];
    snprintf(res, sizeof res, "structures/%s.nbt", path);
    size_t len = 0;
    uint8_t *gz = assets_load(ns, res, &len);
    if (!gz) return NULL;
    Nbt *root = tm_read_gzip(gz, len);
    free(gz);
    return root;
}

/* TemplateManager.get(server, id): the cached template, else readTemplate - <world>/structures/<path>.nbt when that
 * file exists (and nothing else if it cannot be read), the jar otherwise - or, with a null server (the end city and
 * mansion pieces pass one), readTemplateFromJar only. Nothing is cached when the read fails. */
static TmEntry *tm_get(W *w, const char *name, int server) {
    tm_bind(w);
    char ns[64], path[160];
    tm_location(name, ns, sizeof ns, path, sizeof path);
    TmEntry *e = tm_find(path);
    if (e) return e;
    Nbt *root = NULL;
    char file[1400];
    file[0] = 0;
    if (server && w && w->dir[0]) snprintf(file, sizeof file, "%s/structures/%s.nbt", w->dir, path);
    if (file[0] && file_exists(file)) {
        size_t len = 0;
        uint8_t *gz = file_read(file, &len);
        if (gz) { root = tm_read_gzip(gz, len); free(gz); }
        if (!root) return NULL;
    } else {
        root = tm_read_jar(ns, path);
    }
    /* r4: the numbers in it (an item's enchantments, a mob's effects) are the world's: to the engine's (world.c) */
    if (root) world_regids_template_translate(w, root, 0);
    return root ? tm_store(path, root, 1) : NULL;
}

/* TemplateManager.getTemplate: get, or a new empty Template stored under the path */
static Template *template_get(W *w, const char *name, int server) {
    TmEntry *e = tm_get(w, name, server);
    if (!e) {
        char ns[64], path[160];
        tm_location(name, ns, sizeof ns, path, sizeof path);
        e = tm_store(path, tm_empty_root(), 0);
    }
    return &e->t;
}

const Nbt *gen_templates_get(World *w, const char *name) {
    TmEntry *e = tm_get(w, name, 1);
    return e ? e->root : NULL;
}

void gen_templates_put(World *w, const char *name, Nbt *root) {
    tm_bind(w);
    char ns[64], path[160];
    tm_location(name, ns, sizeof ns, path, sizeof path);
    tm_store(path, root, 1);
}

void gen_templates_remove(World *w, const char *name) {
    tm_bind(w);
    char ns[64], path[160];
    tm_location(name, ns, sizeof ns, path, sizeof path);
    for (int i = 0; i < tm_count; i++) {
        if (strcmp(tm_entries[i]->path, path)) continue;
        template_release(&tm_entries[i]->t);
        nbt_free(tm_entries[i]->root);
        free(tm_entries[i]);
        tm_entries[i] = tm_entries[--tm_count];
        return;
    }
}

/* ================================================================== family interfaces */
/* Each family provides: <family>_create_start (called by getStructureStart) and <family>_parts
 * (addComponentParts for its piece kinds). Piece kind ranges: mineshaft 100, temple 200, village 300,
 * stronghold 400, monument 500, fortress 600, end city 700, mansion 800. */
static Start *start_new(int type, int cx, int cz) {
    Start *s = xcalloc(1, sizeof *s);
    s->type = type;
    s->cx = cx;
    s->cz = cz;
    s->sizeable = 1;
    s->created = 1;
    s->bb = sbb_empty();
    return s;
}

static Start *mineshaft_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int mineshaft_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *temple_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int temple_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *village_create_start(SCtx *c, JRandom *rand, int cx, int cz, int size);
static int village_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *stronghold_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int stronghold_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *monument_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int monument_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *fortress_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int fortress_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *endcity_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int endcity_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static Start *mansion_create_start(SCtx *c, JRandom *rand, int cx, int cz);
static int mansion_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip);
static void mansion_post_generate(SCtx *c, Start *s, const SBB *clip);

static int piece_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    switch (p->kind / 100) {
    case 1: return mineshaft_parts(c, s, p, rand, clip);
    case 2: return temple_parts(c, s, p, rand, clip);
    case 3: return village_parts(c, s, p, rand, clip);
    case 4: return stronghold_parts(c, s, p, rand, clip);
    case 5: return monument_parts(c, s, p, rand, clip);
    case 6: return fortress_parts(c, s, p, rand, clip);
    case 7: return endcity_parts(c, s, p, rand, clip);
    case 8: return mansion_parts(c, s, p, rand, clip);
    default: return 1;
    }
}

/* StructureStart.generateStructure */
static void start_generate(SCtx *c, Start *s, JRandom *rand, const SBB *clip) {
    if (s->type == ST_MONUMENT && !s->created) {
        plist_free(&s->pieces, 1);
        Start *fresh = monument_create_start(c, rand, s->cx, s->cz);
        s->pieces = fresh->pieces;
        s->bb = fresh->bb;
        s->created = 1;
        fresh->pieces.items = NULL;
        fresh->pieces.count = fresh->pieces.cap = 0;
        start_free(fresh);
    }
    for (int i = 0; i < s->pieces.count;) {
        Piece *p = s->pieces.items[i];
        if (sbb_intersects(&p->bb, clip) && !piece_parts(c, s, p, rand, clip)) {
            piece_free(plist_remove_at(&s->pieces, i));
            continue;
        }
        i++;
    }
    if (s->type == ST_MANSION) mansion_post_generate(c, s, clip);
}

/* ================================================================== MapGenStructure */
/* MapGenVillage.VILLAGE_SPAWN_BIOMES (plains, desert, savanna, taiga) is gen_biome.c's biome_manager_village_list */
static const int TEMPLE_BIOMES[] = {BIOME_DESERT, BIOME_DESERT_HILLS, BIOME_JUNGLE, BIOME_JUNGLE_HILLS, BIOME_SWAMPLAND, BIOME_ICE_PLAINS, BIOME_COLD_TAIGA};
static const int MONUMENT_WATER_BIOMES[] = {BIOME_OCEAN, BIOME_DEEP_OCEAN, BIOME_RIVER, BIOME_FROZEN_OCEAN, BIOME_FROZEN_RIVER};
static const int MONUMENT_SPAWN_BIOMES[] = {BIOME_DEEP_OCEAN};
static const int MANSION_BIOMES[] = {BIOME_ROOFED_FOREST, BIOME_MUTATED_ROOFED_FOREST};

/* World.getBiome for structure code (loaded chunk biome array, else the provider) */
static int s_biome(SCtx *c, int x, int z) {
    return c->w ? gw_biome(c->w, x, z) : gen_provider_biome(c->g, x, z);
}

/* MapGenStronghold.generatePositions */
/* MapGenStructureData persistence (gen_structures_io.inc, included at the end of this file) */
static void sd_init(SCtx *c);                   /* MapGenStructure.initializeStructureData */
static void sd_set_start(MapGenS *m, Start *s); /* MapGenStructure.setStructureStart */
static void sd_free(MapGenS *m);

static void stronghold_positions(SCtx *c) {
    MapGenS *m = c->m;
    sd_init(c);                     /* generatePositions: initializeStructureData(this.world) */
    int n = 0;
    LMapIter it = lmap_iter(&m->map);
    for (Start *s; (s = lmap_next(&it));) {
        if (n >= m->sh_count) continue;
        m->sh_cx[n] = s->cx;
        m->sh_cz[n] = s->cz;
        n++;
    }
    /* MapGenStronghold.generatePositions as Forge has it: every biome of Biome.REGISTRY above sea level that
     * BiomeManager.strongHoldBiomesBlackList does not hold, then the strongHoldBiomes a mod added */
    int allowed[256];
    int nallowed = 0;
    for (int i = 0; i < 256; i++)
        if (gen_biomes[i].valid && gen_biomes[i].base_height > 0.0f && biome_manager_stronghold_allowed(i) != 0)
            allowed[nallowed++] = i;
    for (int i = 0; i < 256; i++)
        if (gen_biomes[i].valid && !(gen_biomes[i].base_height > 0.0f) && biome_manager_stronghold_allowed(i) > 0)
            allowed[nallowed++] = i;
    JRandom r;
    jr_seed(&r, c->g->seed);
    double d = gr_double(&r) * M_PI * 2.0;
    int n2 = 0, n3 = 0;
    int n4 = m->map.size;
    int spread = m->sh_spread;
    if (n4 < m->sh_count) {
        for (int i = 0; i < m->sh_count; i++) {
            double d2 = 4.0 * m->sh_distance + m->sh_distance * (double)n2 * 6.0 + (gr_double(&r) - 0.5) * (m->sh_distance * 2.5);
            int n5 = (int)java_round(cos(d) * d2);
            int n6 = (int)java_round(sin(d) * d2);
            int bx, bz;
            if (find_biome_position(c->g, (n5 << 4) + 8, (n6 << 4) + 8, 112, allowed, nallowed, &r, &bx, &bz)) {
                n5 = bx >> 4;
                n6 = bz >> 4;
            }
            if (i >= n4) {
                m->sh_cx[i] = n5;
                m->sh_cz[i] = n6;
            }
            d += M_PI * 2 / (double)spread;
            if (++n3 != spread) continue;
            n3 = 0;
            spread += 2 * spread / (++n2 + 1);
            spread = spread < m->sh_count - i ? spread : m->sh_count - i;
            d += gr_double(&r) * M_PI * 2.0;
        }
    }
    m->sh_spread = spread;
}

static int end_city_y(ChunkGenerator *g, int cx, int cz);

/* canSpawnStructureAtCoords (MapGenBase.rand already reseeded and advanced by the caller) */
static int can_spawn(SCtx *c, int cx, int cz) {
    MapGenS *m = c->m;
    JRandom r;
    switch (m->type) {
    case ST_MINESHAFT: {
        double d = gr_double(&m->rand);
        if (!(d < m->mineshaft_chance)) return 0;
        int a = cx < 0 ? -cx : cx, b = cz < 0 ? -cz : cz;
        return gr_int(&m->rand, 80) < (a > b ? a : b);
    }
    case ST_VILLAGE: {
        int x = cx, z = cz;
        if (x < 0) x -= m->distance - 1;
        if (z < 0) z -= m->distance - 1;
        int gx = x / m->distance, gz = z / m->distance;
        world_set_random_seed(&r, c->g->seed, gx, gz, 10387312);
        gx *= m->distance;
        gz *= m->distance;
        gx += gr_int(&r, m->distance - 8);
        if (cx != gx) return 0;
        gz += gr_int(&r, m->distance - 8);
        if (cz != gz) return 0;
        {
            /* MapGenVillage.VILLAGE_SPAWN_BIOMES, with BiomeManager.addVillageBiome / removeVillageBiome's changes */
            int vb[128], nvb = biome_manager_village_list(vb, 128);
            return biomes_viable(c->g, cx * 16 + 8, cz * 16 + 8, 0, vb, nvb);
        }
    }
    case ST_TEMPLE: {
        int x = cx, z = cz;
        if (x < 0) x -= m->temple_distance - 1;
        if (z < 0) z -= m->temple_distance - 1;
        int gx = x / m->temple_distance, gz = z / m->temple_distance;
        world_set_random_seed(&r, c->g->seed, gx, gz, 14357617);
        gx *= m->temple_distance;
        gz *= m->temple_distance;
        gx += gr_int(&r, m->temple_distance - 8);
        if (cx != gx) return 0;
        gz += gr_int(&r, m->temple_distance - 8);
        if (cz != gz) return 0;
        int b = gen_provider_biome(c->g, cx * 16 + 8, cz * 16 + 8);
        for (int i = 0; i < 7; i++) if (TEMPLE_BIOMES[i] == b) return 1;
        return 0;
    }
    case ST_STRONGHOLD:
        if (!m->sh_ran) {
            stronghold_positions(c);
            m->sh_ran = 1;
        }
        for (int i = 0; i < m->sh_count; i++)
            if (cx == m->sh_cx[i] && cz == m->sh_cz[i]) return 1;
        return 0;
    case ST_MONUMENT: {
        int x = cx, z = cz;
        if (x < 0) x -= m->spacing - 1;
        if (z < 0) z -= m->spacing - 1;
        int gx = x / m->spacing, gz = z / m->spacing;
        world_set_random_seed(&r, c->g->seed, gx, gz, 10387313);
        gx *= m->spacing;
        gz *= m->spacing;
        int a = gr_int(&r, m->spacing - m->separation);
        int b = gr_int(&r, m->spacing - m->separation);
        gx += (a + b) / 2;
        if (cx != gx) return 0;
        a = gr_int(&r, m->spacing - m->separation);
        b = gr_int(&r, m->spacing - m->separation);
        gz += (a + b) / 2;
        if (cz != gz) return 0;
        if (!biomes_viable(c->g, cx * 16 + 8, cz * 16 + 8, 16, MONUMENT_SPAWN_BIOMES, 1)) return 0;
        return biomes_viable(c->g, cx * 16 + 8, cz * 16 + 8, 29, MONUMENT_WATER_BIOMES, 5);
    }
    case ST_MANSION: {
        int x = cx, z = cz;
        if (x < 0) x -= 79;
        if (z < 0) z -= 79;
        int gx = x / 80, gz = z / 80;
        world_set_random_seed(&r, c->g->seed, gx, gz, 10387319);
        gx *= 80;
        gz *= 80;
        int a = gr_int(&r, 60), b = gr_int(&r, 60);
        gx += (a + b) / 2;
        if (cx != gx) return 0;
        a = gr_int(&r, 60);
        b = gr_int(&r, 60);
        gz += (a + b) / 2;
        if (cz != gz) return 0;
        return biomes_viable(c->g, cx * 16 + 8, cz * 16 + 8, 32, MANSION_BIOMES, 2);
    }
    case ST_FORTRESS: {
        int rx = cx >> 4, rz = cz >> 4;
        jr_seed(&m->rand, (int64_t)(rx ^ ji_shl(rz, 4)) ^ c->g->seed);
        (void)gr_next(&m->rand);
        if (gr_int(&m->rand, 3) != 0) return 0;
        if (cx != (rx << 4) + 4 + gr_int(&m->rand, 8)) return 0;
        return cz == (rz << 4) + 4 + gr_int(&m->rand, 8);
    }
    case ST_ENDCITY: {
        int x = cx, z = cz;
        if (x < 0) x -= 19;
        if (z < 0) z -= 19;
        int gx = x / 20, gz = z / 20;
        world_set_random_seed(&r, c->g->seed, gx, gz, 10387313);
        gx *= 20;
        gz *= 20;
        int a = gr_int(&r, 9), b = gr_int(&r, 9);
        gx += (a + b) / 2;
        if (cx != gx) return 0;
        a = gr_int(&r, 9);
        b = gr_int(&r, 9);
        gz += (a + b) / 2;
        if (cz != gz) return 0;
        if (!end_is_island_chunk(c->g, cx, cz)) return 0;
        return end_city_y(c->g, cx, cz) >= 60;
    }
    default:
        return 0;
    }
}

static Start *create_start(SCtx *c, int cx, int cz) {
    MapGenS *m = c->m;
    switch (m->type) {
    case ST_MINESHAFT: return mineshaft_create_start(c, &m->rand, cx, cz);
    case ST_VILLAGE: return village_create_start(c, &m->rand, cx, cz, m->size);
    case ST_TEMPLE: return temple_create_start(c, &m->rand, cx, cz);
    case ST_STRONGHOLD: return stronghold_create_start(c, &m->rand, cx, cz);
    case ST_MONUMENT: return monument_create_start(c, &m->rand, cx, cz);
    case ST_MANSION: return mansion_create_start(c, &m->rand, cx, cz);
    case ST_FORTRESS: return fortress_create_start(c, &m->rand, cx, cz);
    case ST_ENDCITY: return endcity_create_start(c, &m->rand, cx, cz);
    default: return NULL;
    }
}

/* MapGenBase.generate + MapGenStructure.recursiveGenerate */
static void mapgen_structure_generate(SCtx *c, int cx, int cz) {
    MapGenS *m = c->m;
    const int range = 8;
    m->world_set = 1;               /* MapGenBase.generate: this.world = worldIn */
    sd_init(c);                     /* recursiveGenerate: initializeStructureData(world) (touches no Random) */
    jr_seed(&m->rand, c->g->seed);
    int64_t l1 = gr_long(&m->rand);
    int64_t l2 = gr_long(&m->rand);
    for (int i = cx - range; i <= cx + range; ++i)
        for (int j = cz - range; j <= cz + range; ++j) {
            int64_t a = jl_mul((int64_t)i, l1), b = jl_mul((int64_t)j, l2);
            jr_seed(&m->rand, a ^ b ^ c->g->seed);
            int64_t key = chunk_key(i, j);
            if (lmap_contains(&m->map, key)) continue;
            (void)gr_next(&m->rand);
            if (can_spawn(c, i, j)) {
                Start *s = create_start(c, i, j);
                if (s) {
                    lmap_put(&m->map, key, s);
                    if (s->sizeable) sd_set_start(m, s);
                }
            }
        }
}

/* MapGenStructure.generateStructure */
static int mapgen_structure_populate(SCtx *c, JRandom *rand, int cx, int cz) {
    MapGenS *m = c->m;
    int x = (cx << 4) + 8, z = (cz << 4) + 8;
    int placed = 0;
    sd_init(c);
    LMapIter it = lmap_iter(&m->map);
    for (Start *s; (s = lmap_next(&it));) {
        if (!s->sizeable) continue;
        if (s->type == ST_MONUMENT) {
            int64_t key = chunk_key(cx, cz), seen = 0;
            for (int i = 0; i < s->nprocessed; i++) if (s->processed[i] == key) { seen = 1; break; }
            if (seen) continue;
        }
        if (!sbb_intersects_xz(&s->bb, x, z, x + 15, z + 15)) continue;
        SBB clip = sbb_xz(x, z, x + 15, z + 15);
        start_generate(c, s, rand, &clip);
        if (s->type == ST_MONUMENT) {
            if (s->nprocessed == s->capprocessed) {
                s->capprocessed = s->capprocessed ? s->capprocessed * 2 : 16;
                s->processed = xrealloc(s->processed, sizeof(int64_t) * (size_t)s->capprocessed);
            }
            s->processed[s->nprocessed++] = chunk_key(cx, cz);
        }
        placed = 1;
        sd_set_start(m, s);
    }
    return placed;
}

/* ---- public entry points used by the chunk generators ---- */
int flat_features(ChunkGenerator *g, int *village, int *temple, int *mineshaft, int *stronghold, int *monument);
int flat_structure_param(ChunkGenerator *g, const char *feature, const char *key, char *out, int outlen);

/* MathHelper.getInt(String, default, min) / getDouble(String, default, min) */
static int param_int(const char *s, int def, int min) {
    if (!s) return def;
    char *e;
    long v = strtol(s, &e, 10);
    if (!*s || *e) return def;
    return (int)v < min ? min : (int)v;
}
static double param_double(const char *s, double def, double min) {
    if (!s) return def;
    char *e;
    double v = strtod(s, &e);
    if (!*s || *e) return def;
    return v < min ? min : v;
}

void structs_init(ChunkGenerator *g) {
    StructGen *sg = xcalloc(1, sizeof *sg);
    g->structs = sg;
    for (int i = 0; i < ST_COUNT; i++) {
        MapGenS *m = &sg->gens[i];
        m->type = i;
        lmap_init(&m->map);
        m->distance = 32;
        m->temple_distance = 32;
        m->mineshaft_chance = 0.004;
        m->sh_distance = 32.0;
        m->sh_count = 128;
        m->sh_spread = 3;
        m->spacing = 32;
        m->separation = 5;
    }
    char buf[64];
    if (g->kind == GEN_OVERWORLD) {
        const GenSettings *st = &g->settings;
        sg->gens[ST_MINESHAFT].enabled = st->useMineShafts;
        sg->gens[ST_VILLAGE].enabled = st->useVillages;
        sg->gens[ST_STRONGHOLD].enabled = st->useStrongholds;
        sg->gens[ST_TEMPLE].enabled = st->useTemples;
        sg->gens[ST_MONUMENT].enabled = st->useMonuments;
        sg->gens[ST_MANSION].enabled = st->useMansions;
        /* ChunkGeneratorOverworld builds all six MapGenStructures whatever the settings say; useVillages etc. only
         * decide whether they generate (getNearestStructurePos / isInsideStructure check mapFeaturesEnabled only) */
        for (int i = ST_MINESHAFT; i <= ST_MANSION; i++) sg->gens[i].exists = 1;
        static const int order[] = {ST_MINESHAFT, ST_VILLAGE, ST_STRONGHOLD, ST_TEMPLE, ST_MONUMENT, ST_MANSION};
        memcpy(sg->order, order, sizeof order);
        sg->norder = 6;
    } else if (g->kind == GEN_FLAT) {
        int v, t, mi, s, mo;
        flat_features(g, &v, &t, &mi, &s, &mo);
        sg->gens[ST_VILLAGE].enabled = v;
        sg->gens[ST_TEMPLE].enabled = t;
        sg->gens[ST_MINESHAFT].enabled = mi;
        sg->gens[ST_STRONGHOLD].enabled = s;
        sg->gens[ST_MONUMENT].enabled = mo;
        /* ChunkGeneratorFlat puts a MapGenStructure in structureGenerators only when generateStructures is set */
        for (int i = ST_MINESHAFT; i <= ST_MONUMENT; i++) sg->gens[i].exists = sg->gens[i].enabled && g->map_features;
        /* ChunkGeneratorFlat.structureGenerators is a HashMap: iteration order Monument, Temple, Village,
         * Mineshaft, Stronghold */
        static const int order[] = {ST_MONUMENT, ST_TEMPLE, ST_VILLAGE, ST_MINESHAFT, ST_STRONGHOLD};
        memcpy(sg->order, order, sizeof order);
        sg->norder = 5;
        MapGenS *m;
        m = &sg->gens[ST_VILLAGE];
        m->size = 1; /* "size" defaults to "1" when absent */
        if (flat_structure_param(g, "village", "size", buf, sizeof buf)) m->size = param_int(buf, 0, 0);
        if (flat_structure_param(g, "village", "distance", buf, sizeof buf)) m->distance = param_int(buf, 32, 9);
        m = &sg->gens[ST_TEMPLE];
        if (flat_structure_param(g, "biome_1", "distance", buf, sizeof buf)) m->temple_distance = param_int(buf, 32, 9);
        m = &sg->gens[ST_MINESHAFT];
        if (flat_structure_param(g, "mineshaft", "chance", buf, sizeof buf)) m->mineshaft_chance = param_double(buf, 0.004, -1e300);
        m = &sg->gens[ST_STRONGHOLD];
        if (flat_structure_param(g, "stronghold", "distance", buf, sizeof buf)) m->sh_distance = param_double(buf, 32.0, 1.0);
        if (flat_structure_param(g, "stronghold", "count", buf, sizeof buf)) m->sh_count = param_int(buf, 128, 1);
        if (flat_structure_param(g, "stronghold", "spread", buf, sizeof buf)) m->sh_spread = param_int(buf, 3, 1);
        m = &sg->gens[ST_MONUMENT];
        if (flat_structure_param(g, "oceanmonument", "spacing", buf, sizeof buf)) m->spacing = param_int(buf, 32, 1);
        if (flat_structure_param(g, "oceanmonument", "separation", buf, sizeof buf)) m->separation = param_int(buf, 5, 1);
    } else if (g->kind == GEN_HELL) {
        sg->gens[ST_FORTRESS].enabled = sg->gens[ST_FORTRESS].exists = 1;
        sg->order[0] = ST_FORTRESS;
        sg->norder = 1;
    } else if (g->kind == GEN_END) {
        sg->gens[ST_ENDCITY].enabled = sg->gens[ST_ENDCITY].exists = 1;
        sg->order[0] = ST_ENDCITY;
        sg->norder = 1;
    }
    MapGenS *sh = &sg->gens[ST_STRONGHOLD];
    sh->sh_cx = xcalloc((size_t)sh->sh_count, sizeof(int));
    sh->sh_cz = xcalloc((size_t)sh->sh_count, sizeof(int));
}

void structs_free(ChunkGenerator *g) {
    StructGen *sg = g->structs;
    if (!sg) return;
    for (int i = 0; i < ST_COUNT; i++) {
        sd_free(&sg->gens[i]);
        lmap_free(&sg->gens[i].map);
        free(sg->gens[i].sh_cx);
        free(sg->gens[i].sh_cz);
    }
    free(sg);
    g->structs = NULL;
}

/* InitMapGenEvent (gen.c gen_map_gens): a structure a Forge handler replaced is the mod's MapGenStructure's to
 * generate and to answer for (g_gen_map_gen_structure_hook); the engine's own of that type is left alone */
static const int ST_MAP_GEN[ST_COUNT] = {EVM_MINESHAFT, EVM_VILLAGE, EVM_STRONGHOLD, EVM_SCATTERED_FEATURE,
                                         EVM_OCEAN_MONUMENT, EVM_WOODLAND_MANSION, EVM_NETHER_BRIDGE, EVM_END_CITY};
static int st_modded(ChunkGenerator *g, W *w, int type) {
    return w && g_gen_map_gen_structure_hook && (gen_map_gens(g, w) & (1u << ST_MAP_GEN[type]));
}
static int st_modded_op(W *w, int type, int op, JRandom *rand, int cx, int cz, int x, int y, int z, int flag, int *ox, int *oz) {
    int dx = 0, dy = 0, dz = 0;
    int r = g_gen_map_gen_structure_hook(w, ST_MAP_GEN[type], op, rand, cx, cz, x, y, z, flag, &dx, &dy, &dz);
    if (ox) *ox = dx;
    if (oz) *oz = dz;
    return r;
}

void structs_generate(ChunkGenerator *g, W *w, int cx, int cz, Primer *p) {
    (void)p;
    StructGen *sg = g->structs;
    if (!sg) return;
    for (int k = 0; k < sg->norder; k++) {
        MapGenS *m = &sg->gens[sg->order[k]];
        if (!m->enabled) continue;
        if (st_modded(g, w, m->type)) { st_modded_op(w, m->type, 0, NULL, cx, cz, 0, 0, 0, 0, NULL, NULL); continue; }
        SCtx c = {g, w, m};
        mapgen_structure_generate(&c, cx, cz);
    }
}

int structs_generate_structure(ChunkGenerator *g, W *w, JRandom *rand, int cx, int cz) {
    StructGen *sg = g->structs;
    if (!sg) return 0;
    int village = 0;
    for (int k = 0; k < sg->norder; k++) {
        MapGenS *m = &sg->gens[sg->order[k]];
        if (!m->enabled) continue;
        SCtx c = {g, w, m};
        int r = st_modded(g, w, m->type) ? st_modded_op(w, m->type, 1, rand, cx, cz, 0, 0, 0, 0, NULL, NULL)
                                          : mapgen_structure_populate(&c, rand, cx, cz);
        if (m->type == ST_VILLAGE) village |= r;
    }
    return village;
}

int structs_generate_monument(ChunkGenerator *g, W *w, JRandom *rand, int cx, int cz) {
    StructGen *sg = g->structs;
    if (!sg || !sg->gens[ST_MONUMENT].enabled) return 0;
    if (st_modded(g, w, ST_MONUMENT)) return st_modded_op(w, ST_MONUMENT, 1, rand, cx, cz, 0, 0, 0, 0, NULL, NULL);
    SCtx c = {g, w, &sg->gens[ST_MONUMENT]};
    return mapgen_structure_populate(&c, rand, cx, cz);
}

/* ---- World.findNearestStructure / IChunkGenerator.getNearestStructurePos (added for /locate and the eye of
 * ender; findUnexplored is always false, as in ItemEnderEye and CommandLocate) ---- */
static int struct_type_by_name(const char *name) {
    static const struct { const char *n; int t; } names[] = {
        {"Stronghold", ST_STRONGHOLD}, {"Mansion", ST_MANSION}, {"Monument", ST_MONUMENT}, {"Village", ST_VILLAGE},
        {"Mineshaft", ST_MINESHAFT}, {"Temple", ST_TEMPLE}, {"Fortress", ST_FORTRESS}, {"EndCity", ST_ENDCITY},
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(name, names[i].n)) return names[i].t;
    return -1;
}

/* [entities] findUnexplored and the World.rand side effect (added for EntityVillager.TreasureMapForEmeralds): with
 * unexplored set, a candidate whose chunk World.isChunkGeneratedAt (the generated callback) is skipped; world_rand,
 * when given, is left the way vanilla's World.setRandomSeed calls leave World.rand (the last candidate's cell, reseeded
 * again by canSpawnStructureAtCoords and advanced by its offset draws). NULL = /locate's behaviour here. */
typedef struct { int unexplored; int (*generated)(W *w, int cx, int cz); JRandom *world_rand; } FindOpts;

/* MapGenStructure.findNearestStructurePosBySpacing (spacing, separation, salt, averaged offsets, 100 rings) */
static int find_nearest_by_spacing(SCtx *c, int x, int z, int spacing, int separation, int salt, int averaged,
                                   const FindOpts *o, int *out_x, int *out_z) {
    int n5 = x >> 4, n6 = z >> 4, found = 0, last_cx = 0, last_cz = 0;
    for (int i = 0; i <= 100 && !found; i++) {
        for (int j = -i; j <= i && !found; j++) {
            int edge_j = j == -i || j == i;
            for (int k = -i; k <= i; k++) {
                int edge_k = k == -i || k == i;
                if (!edge_j && !edge_k) continue;
                int n7 = n5 + spacing * j, n8 = n6 + spacing * k;
                if (n7 < 0) n7 -= spacing - 1;
                if (n8 < 0) n8 -= spacing - 1;
                int n9 = n7 / spacing, n10 = n8 / spacing;
                last_cx = n9; last_cz = n10;
                JRandom r;
                world_set_random_seed(&r, c->g->seed, n9, n10, salt);
                n9 *= spacing;
                n10 *= spacing;
                if (averaged) {
                    n9 += (gr_int(&r, spacing - separation) + gr_int(&r, spacing - separation)) / 2;
                    n10 += (gr_int(&r, spacing - separation) + gr_int(&r, spacing - separation)) / 2;
                } else {
                    n9 += gr_int(&r, spacing - separation);
                    n10 += gr_int(&r, spacing - separation);
                }
                if (can_spawn(c, n9, n10)) {
                    if (o && o->unexplored && o->generated && o->generated(c->w, n9, n10)) continue;   /* explored */
                    *out_x = (n9 << 4) + 8; *out_z = (n10 << 4) + 8;
                    found = 1;
                    break;
                }
                if (i == 0) break;
            }
            if (i == 0) break;
        }
    }
    if (o && o->world_rand) {
        world_set_random_seed(o->world_rand, c->g->seed, last_cx, last_cz, salt);
        for (int n = 0; n < (averaged ? 4 : 2); n++) (void)gr_int(o->world_rand, spacing - separation);
    }
    return found;
}

/* MapGenMineshaft / MapGenNetherBridge.getNearestStructurePos: a plain outward chunk scan (1000 rings); with
 * findUnexplored a candidate whose chunk World.isChunkGeneratedAt is passed over */
static int find_nearest_by_chunk(SCtx *c, int x, int z, int seed_rand, const FindOpts *o, int *out_x, int *out_z) {
    int n2 = x >> 4, n3 = z >> 4;
    for (int i = 0; i <= 1000; i++)
        for (int j = -i; j <= i; j++) {
            int edge_j = j == -i || j == i;
            for (int k = -i; k <= i; k++) {
                int edge_k = k == -i || k == i;
                if (!edge_j && !edge_k) continue;
                int n4 = n2 + j, n5 = n3 + k;
                if (seed_rand) {
                    jr_seed(&c->m->rand, (int64_t)(n4 ^ n5) ^ c->g->seed);
                    (void)gr_next(&c->m->rand);
                }
                if (!can_spawn(c, n4, n5)) continue;
                if (o && o->unexplored && o->generated && o->generated(c->w, n4, n5)) continue;
                *out_x = (n4 << 4) + 8; *out_z = (n5 << 4) + 8;
                return 1;
            }
        }
    return 0;
}

/* The IChunkGenerator's MapGenStructure for a lookup by name (getNearestStructurePos, isInsideStructure): NULL when
 * the generator has none. ChunkGeneratorOverworld answers only with mapFeaturesEnabled, but then for every type
 * whatever its use* setting; ChunkGeneratorFlat only for the structures its preset names, and only with structures
 * on; the Nether and the End always, for their one type. */
static MapGenS *lookup_gen(ChunkGenerator *g, const char *name, int *type_out) {
    StructGen *sg = g ? g->structs : NULL;
    if (!sg || !name) return NULL;
    if (g->kind == GEN_OVERWORLD && !g->map_features) return NULL;   /* ChunkGeneratorOverworld.mapFeaturesEnabled */
    int type = struct_type_by_name(name);
    if (type < 0 || !sg->gens[type].exists) return NULL;
    if (type_out) *type_out = type;
    return &sg->gens[type];
}

/* 1 found, 0 none, -1 where vanilla's lookup throws: MapGenStronghold.generatePositions and
 * MapGenNetherBridge.canSpawnStructureAtCoords read this.world, which is still null for a structure the generator
 * never generated (useStrongholds false; a Nether with structures off before any of its chunks was read from disk).
 * CommandLocate then reports commands.generic.exception, and ItemEnderEye's server half stops there. */
static int find_nearest(ChunkGenerator *g, W *w, const char *name, int x, int z, const FindOpts *o, int *out_x, int *out_z) {
    int type = -1;
    MapGenS *m = lookup_gen(g, name, &type);
    if (!m || !out_x || !out_z) return 0;
    if (st_modded(g, w, type))
        return st_modded_op(w, type, 2, NULL, 0, 0, x, 64, z, o && o->unexplored, out_x, out_z);
    switch (type) {     /* the getNearestStructurePos overrides that begin with this.world = worldIn */
    case ST_VILLAGE: case ST_TEMPLE: case ST_MONUMENT: case ST_MANSION: case ST_ENDCITY:
        m->world_set = 1;
        break;
    case ST_STRONGHOLD:
        if (!m->sh_ran && !m->world_set) return -1;
        break;
    case ST_FORTRESS:
        if (!m->world_set) return -1;
        break;
    default: break;
    }
    SCtx c = {g, w, m};
    switch (type) {
    case ST_STRONGHOLD: {
        /* MapGenStronghold.getNearestStructurePos: the closest of the precomputed ring positions. The y of the
         * candidates (32) is the same for all of them, so it does not change which one is nearest. */
        if (!m->sh_ran) { stronghold_positions(&c); m->sh_ran = 1; }
        int best = -1;
        double bd = 0.0;
        for (int i = 0; i < m->sh_count; i++) {
            double dx = (double)((m->sh_cx[i] << 4) + 8) - (double)x;
            double dz = (double)((m->sh_cz[i] << 4) + 8) - (double)z;
            double d = dx * dx + dz * dz;
            if (best < 0 || d < bd) { best = i; bd = d; }
        }
        if (best < 0) return 0;
        *out_x = (m->sh_cx[best] << 4) + 8;
        *out_z = (m->sh_cz[best] << 4) + 8;
        return 1;
    }
    case ST_MINESHAFT: return find_nearest_by_chunk(&c, x, z, 1, o, out_x, out_z);
    case ST_FORTRESS: return find_nearest_by_chunk(&c, x, z, 0, o, out_x, out_z);
    case ST_VILLAGE: return find_nearest_by_spacing(&c, x, z, m->distance, 8, 10387312, 0, o, out_x, out_z);
    case ST_TEMPLE: return find_nearest_by_spacing(&c, x, z, m->temple_distance, 8, 14357617, 0, o, out_x, out_z);
    case ST_MONUMENT: return find_nearest_by_spacing(&c, x, z, m->spacing, m->separation, 10387313, 1, o, out_x, out_z);
    case ST_MANSION: return find_nearest_by_spacing(&c, x, z, 80, 20, 10387319, 1, o, out_x, out_z);
    case ST_ENDCITY: return find_nearest_by_spacing(&c, x, z, 20, 11, 10387313, 1, o, out_x, out_z);
    default: return 0;
    }
}

int structs_find_nearest(ChunkGenerator *g, W *w, const char *name, int x, int z, int *out_x, int *out_z) {
    return find_nearest(g, w, name, x, z, NULL, out_x, out_z);
}

/* MapGenStructure.getStructureAt: the first start in the structure map whose box and one of whose components contain
 * the position. A lookup over the starts already in the map - unlike getNearestStructurePos, which scans outwards
 * over chunk coordinates and is what /locate and the eye of ender use. It does not initializeStructureData. */
static Start *structure_at(MapGenS *m, int x, int y, int z) {
    LMapIter it = lmap_iter(&m->map);
    for (Start *s; (s = lmap_next(&it));) {
        if (!s->sizeable || !sbb_inside(&s->bb, x, y, z)) continue;
        for (int i = 0; i < s->pieces.count; i++)
            if (sbb_inside(&s->pieces.items[i]->bb, x, y, z)) return s;
    }
    return NULL;
}

/* MapGenStructure.isPositionInStructure(world, pos): initializeStructureData(world), then any sizeable start whose
 * own box contains the position (its components are not consulted) */
static int position_in(ChunkGenerator *g, W *w, MapGenS *m, int x, int y, int z) {
    SCtx c = {g, w, m};
    sd_init(&c);
    LMapIter it = lmap_iter(&m->map);
    for (Start *s; (s = lmap_next(&it));)
        if (s->sizeable && sbb_inside(&s->bb, x, y, z)) return 1;
    return 0;
}

/* MapGenStructure.isInsideStructure(pos): false while this.world is null, else initializeStructureData(this.world)
 * and getStructureAt */
static int inside_structure(ChunkGenerator *g, W *w, MapGenS *m, int x, int y, int z) {
    if (!m->world_set) return 0;
    SCtx c = {g, w, m};
    sd_init(&c);
    return structure_at(m, x, y, z) != NULL;
}

int structs_position_in_structure(ChunkGenerator *g, W *w, const char *name, int x, int y, int z) {
    int type = struct_type_by_name(name);
    StructGen *sg = g ? g->structs : NULL;
    if (type < 0 || !sg || !sg->gens[type].exists) return 0;
    if (st_modded(g, w, type)) return st_modded_op(w, type, 4, NULL, x >> 4, z >> 4, x, y, z, 0, NULL, NULL);
    return position_in(g, w, &sg->gens[type], x, y, z);
}

/* IChunkGenerator.isInsideStructure (ChunkProviderServer.isInsideStructure; the advancements' location "feature") */
int structs_inside_structure(ChunkGenerator *g, W *w, const char *name, int x, int y, int z) {
    int type = -1;
    MapGenS *m = lookup_gen(g, name, &type);
    if (!m) return 0;
    if (st_modded(g, w, type)) return st_modded_op(w, type, 3, NULL, x >> 4, z >> 4, x, y, z, 0, NULL, NULL);
    return inside_structure(g, w, m, x, y, z);
}


int structs_find_nearest_ex(ChunkGenerator *g, W *w, const char *name, int x, int z, int unexplored,
                            int (*generated)(W *w, int cx, int cz), JRandom *world_rand, int *out_x, int *out_z) {
    FindOpts o = {unexplored, generated, world_rand};
    return find_nearest(g, w, name, x, z, &o, out_x, out_z);
}

/* MapGenEndCity.getYPosForStructure */
struct Chunk *end_generate(ChunkGenerator *g, W *w, int cx, int cz);
static int end_city_y(ChunkGenerator *g, int cx, int cz) {
    JRandom r;
    jr_seed(&r, (int64_t)ji_add(cx, ji_mul(cz, 10387313)));
    int rot = gr_int(&r, 4);
    int dx = 5, dz = 5;
    if (rot == ROT_CW90) dx = -5;
    else if (rot == ROT_CW180) { dx = -5; dz = -5; }
    else if (rot == ROT_CCW90) dz = -5;
    Primer *p = xcalloc(1, sizeof *p);
    end_fill_primer(g, cx, cz, p);
    int a = primer_ground(p, 7, 7), b = primer_ground(p, 7, 7 + dz), c2 = primer_ground(p, 7 + dx, 7), d = primer_ground(p, 7 + dx, 7 + dz);
    free(p);
    int m1 = a < b ? a : b, m2 = c2 < d ? c2 : d;
    return m1 < m2 ? m1 : m2;
}

/* ================================================================== mineshafts (StructureMineshaftPieces) */
enum { PK_MS_ROOM = 100, PK_MS_CORRIDOR = 101, PK_MS_CROSS = 102, PK_MS_STAIRS = 103 };
#define MS_TYPE(p) ((p)->v[0])

static uint16_t ms_planks(const Piece *p) { return MS_TYPE(p) ? LEG(B_PLANKS, 5) : LEG(B_PLANKS, 0); }
static uint16_t ms_fence(const Piece *p) { return MS_TYPE(p) ? LEG(B_DARK_OAK_FENCE, 0) : LEG(B_FENCE, 0); }

static Piece *ms_generate_and_add(Piece *start, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth);

static void ms_build(Piece *p, Piece *start, PieceList *list, JRandom *rand) {
    int n = p->depth;
    switch (p->kind) {
    case PK_MS_STAIRS:
        switch (p->facing) {
        case F_SOUTH: ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0, p->bb.z1 + 1, F_SOUTH, n); break;
        case F_WEST: ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z0, F_WEST, n); break;
        case F_EAST: ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z0, F_EAST, n); break;
        case F_NONE: break;
        default: ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0, p->bb.z0 - 1, F_NORTH, n); break;
        }
        break;
    case PK_MS_CROSS:
        switch (p->v[1]) {
        case F_SOUTH:
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z1 + 1, F_SOUTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z0 + 1, F_WEST, n);
            ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z0 + 1, F_EAST, n);
            break;
        case F_WEST:
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z0 - 1, F_NORTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z1 + 1, F_SOUTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z0 + 1, F_WEST, n);
            break;
        case F_EAST:
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z0 - 1, F_NORTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z1 + 1, F_SOUTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z0 + 1, F_EAST, n);
            break;
        default:
            ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0, p->bb.z0 - 1, F_NORTH, n);
            ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z0 + 1, F_WEST, n);
            ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z0 + 1, F_EAST, n);
            break;
        }
        if (p->v[2]) {
            if (gr_bool(rand)) ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0 + 3 + 1, p->bb.z0 - 1, F_NORTH, n);
            if (gr_bool(rand)) ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0 + 3 + 1, p->bb.z0 + 1, F_WEST, n);
            if (gr_bool(rand)) ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0 + 3 + 1, p->bb.z0 + 1, F_EAST, n);
            if (gr_bool(rand)) ms_generate_and_add(start, list, rand, p->bb.x0 + 1, p->bb.y0 + 3 + 1, p->bb.z1 + 1, F_SOUTH, n);
        }
        break;
    case PK_MS_CORRIDOR: {
        int n2 = gr_int(rand, 4);
        int f = p->facing;
        if (f != F_NONE) {
            switch (f) {
            case F_SOUTH:
                if (n2 <= 1) ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z1 + 1, f, n);
                else if (n2 == 2) ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z1 - 3, F_WEST, n);
                else ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z1 - 3, F_EAST, n);
                break;
            case F_WEST:
                if (n2 <= 1) ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0, f, n);
                else if (n2 == 2) ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0 - 1, F_NORTH, n);
                else ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z1 + 1, F_SOUTH, n);
                break;
            case F_EAST:
                if (n2 <= 1) ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0, f, n);
                else if (n2 == 2) ms_generate_and_add(start, list, rand, p->bb.x1 - 3, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0 - 1, F_NORTH, n);
                else ms_generate_and_add(start, list, rand, p->bb.x1 - 3, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z1 + 1, F_SOUTH, n);
                break;
            default:
                if (n2 <= 1) ms_generate_and_add(start, list, rand, p->bb.x0, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0 - 1, f, n);
                else if (n2 == 2) ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0, F_WEST, n);
                else ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0 - 1 + gr_int(rand, 3), p->bb.z0, F_EAST, n);
                break;
            }
        }
        if (n >= 8) break;
        if (f == F_NORTH || f == F_SOUTH) {
            for (int z = p->bb.z0 + 3; z + 3 <= p->bb.z1; z += 5) {
                int r = gr_int(rand, 5);
                if (r == 0) ms_generate_and_add(start, list, rand, p->bb.x0 - 1, p->bb.y0, z, F_WEST, n + 1);
                else if (r == 1) ms_generate_and_add(start, list, rand, p->bb.x1 + 1, p->bb.y0, z, F_EAST, n + 1);
            }
        } else {
            for (int x = p->bb.x0 + 3; x + 3 <= p->bb.x1; x += 5) {
                int r = gr_int(rand, 5);
                if (r == 0) ms_generate_and_add(start, list, rand, x, p->bb.y0, p->bb.z0 - 1, F_NORTH, n + 1);
                else if (r == 1) ms_generate_and_add(start, list, rand, x, p->bb.y0, p->bb.z1 + 1, F_SOUTH, n + 1);
            }
        }
        break;
    }
    case PK_MS_ROOM: {
        int n3 = sbb_ysize(&p->bb) - 3 - 1;
        if (n3 <= 0) n3 = 1;
        for (int i = 0; i < sbb_xsize(&p->bb);) {
            i += gr_int(rand, sbb_xsize(&p->bb));
            if (!(i + 3 <= sbb_xsize(&p->bb))) break;
            int y = p->bb.y0 + gr_int(rand, n3) + 1;
            Piece *q = ms_generate_and_add(start, list, rand, p->bb.x0 + i, y, p->bb.z0 - 1, F_NORTH, n);
            if (q) piece_add_box(p, sbb(q->bb.x0, q->bb.y0, p->bb.z0, q->bb.x1, q->bb.y1, p->bb.z0 + 1));
            i += 4;
        }
        for (int i = 0; i < sbb_xsize(&p->bb);) {
            i += gr_int(rand, sbb_xsize(&p->bb));
            if (!(i + 3 <= sbb_xsize(&p->bb))) break;
            int y = p->bb.y0 + gr_int(rand, n3) + 1;
            Piece *q = ms_generate_and_add(start, list, rand, p->bb.x0 + i, y, p->bb.z1 + 1, F_SOUTH, n);
            if (q) piece_add_box(p, sbb(q->bb.x0, q->bb.y0, p->bb.z1 - 1, q->bb.x1, q->bb.y1, p->bb.z1));
            i += 4;
        }
        for (int i = 0; i < sbb_zsize(&p->bb);) {
            i += gr_int(rand, sbb_zsize(&p->bb));
            if (!(i + 3 <= sbb_zsize(&p->bb))) break;
            int y = p->bb.y0 + gr_int(rand, n3) + 1;
            Piece *q = ms_generate_and_add(start, list, rand, p->bb.x0 - 1, y, p->bb.z0 + i, F_WEST, n);
            if (q) piece_add_box(p, sbb(p->bb.x0, q->bb.y0, q->bb.z0, p->bb.x0 + 1, q->bb.y1, q->bb.z1));
            i += 4;
        }
        for (int i = 0; i < sbb_zsize(&p->bb);) {
            i += gr_int(rand, sbb_zsize(&p->bb));
            if (!(i + 3 <= sbb_zsize(&p->bb))) break;
            int y = p->bb.y0 + gr_int(rand, n3) + 1;
            Piece *q = ms_generate_and_add(start, list, rand, p->bb.x1 + 1, y, p->bb.z0 + i, F_EAST, n);
            if (q) piece_add_box(p, sbb(p->bb.x1 - 1, q->bb.y0, q->bb.z0, p->bb.x1, q->bb.y1, q->bb.z1));
            i += 4;
        }
        break;
    }
    default:
        break;
    }
}

static Piece *ms_create_random(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth, int type) {
    int r = gr_int(rand, 100);
    if (r >= 80) {
        /* Cross.findCrossing */
        SBB b = sbb(x, y, z, x, y + 2, z);
        if (gr_int(rand, 4) == 0) b.y1 += 4;
        switch (facing) {
        case F_SOUTH: b.x0 = x - 1; b.x1 = x + 3; b.z1 = z + 3 + 1; break;
        case F_WEST: b.x0 = x - 4; b.z0 = z - 1; b.z1 = z + 3; break;
        case F_EAST: b.x1 = x + 3 + 1; b.z0 = z - 1; b.z1 = z + 3; break;
        default: b.x0 = x - 1; b.x1 = x + 3; b.z0 = z - 4; break;
        }
        if (find_intersecting(list, &b)) return NULL;
        Piece *p = piece_new(PK_MS_CROSS, depth);
        MS_TYPE(p) = type;
        p->v[1] = facing;
        p->bb = b;
        p->v[2] = sbb_ysize(&b) > 3;
        return p;
    } else if (r >= 70) {
        /* Stairs.findStairs */
        SBB b = sbb(x, y - 5, z, x, y + 2, z);
        switch (facing) {
        case F_SOUTH: b.x1 = x + 2; b.z1 = z + 8; break;
        case F_WEST: b.x0 = x - 8; b.z1 = z + 2; break;
        case F_EAST: b.x1 = x + 8; b.z1 = z + 2; break;
        default: b.x1 = x + 2; b.z0 = z - 8; break;
        }
        if (find_intersecting(list, &b)) return NULL;
        Piece *p = piece_new(PK_MS_STAIRS, depth);
        MS_TYPE(p) = type;
        piece_set_facing(p, facing);
        p->bb = b;
        return p;
    } else {
        /* Corridor.findCorridorSize */
        SBB b = sbb(x, y, z, x, y + 2, z);
        int n4;
        for (n4 = gr_int(rand, 3) + 2; n4 > 0; --n4) {
            int n5 = n4 * 5;
            switch (facing) {
            case F_SOUTH: b.x1 = x + 2; b.z1 = z + (n5 - 1); break;
            case F_WEST: b.x0 = x - (n5 - 1); b.z1 = z + 2; break;
            case F_EAST: b.x1 = x + (n5 - 1); b.z1 = z + 2; break;
            default: b.x1 = x + 2; b.z0 = z - (n5 - 1); break;
            }
            if (!find_intersecting(list, &b)) break;
        }
        if (n4 <= 0) return NULL;
        Piece *p = piece_new(PK_MS_CORRIDOR, depth);
        MS_TYPE(p) = type;
        piece_set_facing(p, facing);
        p->bb = b;
        p->v[1] = gr_int(rand, 3) == 0;
        p->v[2] = !p->v[1] && gr_int(rand, 23) == 0;
        p->v[4] = fac_axis_z(facing) ? sbb_zsize(&b) / 5 : sbb_xsize(&b) / 5;
        return p;
    }
}

static Piece *ms_generate_and_add(Piece *start, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    if (depth > 8) return NULL;
    if (abs(x - start->bb.x0) > 80 || abs(z - start->bb.z0) > 80) return NULL;
    Piece *p = ms_create_random(list, rand, x, y, z, facing, depth + 1, MS_TYPE(start));
    if (p) {
        plist_add(list, p);
        ms_build(p, start, list, rand);
    }
    return p;
}

static Start *mineshaft_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    int biome = s_biome(c, (cx << 4) + 8, (cz << 4) + 8);
    int type = biome_valid(biome) && gen_biomes[biome].cls == BC_MESA ? 1 : 0;
    Start *s = start_new(ST_MINESHAFT, cx, cz);
    Piece *room = piece_new(PK_MS_ROOM, 0);
    MS_TYPE(room) = type;
    {
        int bx = (cx << 4) + 2, bz = (cz << 4) + 2;
        int a = gr_int(rand, 6);
        int b = gr_int(rand, 6);
        int d = gr_int(rand, 6);
        room->bb = sbb(bx, 50, bz, bx + 7 + a, 54 + b, bz + 7 + d);
    }
    plist_add(&s->pieces, room);
    ms_build(room, room, &s->pieces, rand);
    start_update_bb(s);
    if (type == 1) {
        int dy = c->g->sea_level - s->bb.y1 + sbb_ysize(&s->bb) / 2 - -5;
        start_offset_all(s, 0, dy, 0);
    } else {
        start_mark_available_height(s, c->g->sea_level, rand, 10);
    }
    return s;
}

static int ms_supporting_box(W *w, const Piece *p, const SBB *clip, int x0, int x1, int y, int z) {
    for (int x = x0; x <= x1; x++)
        if (pget(w, p, x, y + 1, z, clip) == 0) return 0;
    return 1;
}

static void ms_cobweb(W *w, const Piece *p, const SBB *clip, JRandom *rand, float chance, int x, int y, int z) {
    if (psky(w, p, x, y, z, clip) < 8) prandom_place(w, p, clip, rand, chance, x, y, z, LEG(B_WEB, 0));
}

static int ms_rail_chest(W *w, const Piece *p, const SBB *clip, JRandom *rand, int x, int y, int z) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (sbb_inside(clip, wx, wy, wz) && gw_get(w, wx, wy, wz) == 0 && gw_get(w, wx, wy - 1, wz) != 0) {
        int shape = gr_bool(rand) ? 0 : 1;
        pset(w, p, LEG(B_RAIL, shape), x, y, z, clip);
        /* new EntityMinecartChest(world, x + 0.5f, y + 0.5f, z + 0.5f).setLootTable(ABANDONED_MINESHAFT, nextLong()) */
        int64_t seed = gr_long(rand);
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(tag, "id", "minecraft:chest_minecart");
        nbt_add(tag, nbt_pos_list((double)((float)wx + 0.5f), (double)((float)wy + 0.5f), (double)((float)wz + 0.5f)));
        nbt_set_string(tag, "LootTable", "minecraft:chests/abandoned_mineshaft");
        if (seed != 0) nbt_set_int(tag, TAG_LONG, "LootTableSeed", seed);
        gw_spawn_entity_nbt(w, tag);
        return 1;
    }
    return 0;
}

static int mineshaft_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    W *w = c->w;
    if (liquid_in_bb(w, p, clip)) return 0;
    switch (p->kind) {
    case PK_MS_STAIRS:
        pfill(w, p, clip, 0, 5, 0, 2, 7, 1, 0, 0, 0);
        pfill(w, p, clip, 0, 0, 7, 2, 2, 8, 0, 0, 0);
        for (int i = 0; i < 5; i++) pfill(w, p, clip, 0, 5 - i - (i < 4 ? 1 : 0), 2 + i, 2, 7 - i, 2 + i, 0, 0, 0);
        return 1;
    case PK_MS_CROSS: {
        const SBB *b = &p->bb;
        uint16_t planks = ms_planks(p);
        if (p->v[2]) {
            pfill(w, p, clip, b->x0 + 1, b->y0, b->z0, b->x1 - 1, b->y0 + 3 - 1, b->z1, 0, 0, 0);
            pfill(w, p, clip, b->x0, b->y0, b->z0 + 1, b->x1, b->y0 + 3 - 1, b->z1 - 1, 0, 0, 0);
            pfill(w, p, clip, b->x0 + 1, b->y1 - 2, b->z0, b->x1 - 1, b->y1, b->z1, 0, 0, 0);
            pfill(w, p, clip, b->x0, b->y1 - 2, b->z0 + 1, b->x1, b->y1, b->z1 - 1, 0, 0, 0);
            pfill(w, p, clip, b->x0 + 1, b->y0 + 3, b->z0 + 1, b->x1 - 1, b->y0 + 3, b->z1 - 1, 0, 0, 0);
        } else {
            pfill(w, p, clip, b->x0 + 1, b->y0, b->z0, b->x1 - 1, b->y1, b->z1, 0, 0, 0);
            pfill(w, p, clip, b->x0, b->y0, b->z0 + 1, b->x1, b->y1, b->z1 - 1, 0, 0, 0);
        }
        int cols[4][2] = {{b->x0 + 1, b->z0 + 1}, {b->x0 + 1, b->z1 - 1}, {b->x1 - 1, b->z0 + 1}, {b->x1 - 1, b->z1 - 1}};
        for (int i = 0; i < 4; i++) {
            if (pget(w, p, cols[i][0], b->y1 + 1, cols[i][1], clip) != 0)
                pfill(w, p, clip, cols[i][0], b->y0, cols[i][1], cols[i][0], b->y1, cols[i][1], planks, 0, 0);
        }
        for (int x = b->x0; x <= b->x1; x++)
            for (int z = b->z0; z <= b->z1; z++) {
                if (pget(w, p, x, b->y0 - 1, z, clip) != 0 || psky(w, p, x, b->y0 - 1, z, clip) >= 8) continue;
                pset(w, p, planks, x, b->y0 - 1, z, clip);
            }
        return 1;
    }
    case PK_MS_CORRIDOR: {
        int sections = p->v[4];
        int len = sections * 5 - 1;
        uint16_t planks = ms_planks(p);
        pfill(w, p, clip, 0, 0, 0, 2, 1, len, 0, 0, 0);
        pmaybe_box(w, p, clip, rand, 0.8f, 0, 2, 0, 2, 2, len, 0, 0, 0, 0);
        if (p->v[2]) pmaybe_box(w, p, clip, rand, 0.6f, 0, 0, 0, 2, 1, len, LEG(B_WEB, 0), 0, 0, 8);
        for (int i = 0; i < sections; i++) {
            int z = 2 + i * 5;
            /* placeSupport(0, 0, z, 2, 2) */
            if (ms_supporting_box(w, p, clip, 0, 2, 2, z)) {
                uint16_t fence = ms_fence(p);
                pfill(w, p, clip, 0, 0, z, 0, 2 - 1, z, fence, 0, 0);
                pfill(w, p, clip, 2, 0, z, 2, 2 - 1, z, fence, 0, 0);
                if (gr_int(rand, 4) == 0) {
                    pfill(w, p, clip, 0, 2, z, 0, 2, z, planks, 0, 0);
                    pfill(w, p, clip, 2, 2, z, 2, 2, z, planks, 0, 0);
                } else {
                    pfill(w, p, clip, 0, 2, z, 2, 2, z, planks, 0, 0);
                    prandom_place(w, p, clip, rand, 0.05f, 1, 2, z - 1, LEG(B_TORCH, 4));
                    prandom_place(w, p, clip, rand, 0.05f, 1, 2, z + 1, LEG(B_TORCH, 3));
                }
            }
            ms_cobweb(w, p, clip, rand, 0.1f, 0, 2, z - 1);
            ms_cobweb(w, p, clip, rand, 0.1f, 2, 2, z - 1);
            ms_cobweb(w, p, clip, rand, 0.1f, 0, 2, z + 1);
            ms_cobweb(w, p, clip, rand, 0.1f, 2, 2, z + 1);
            ms_cobweb(w, p, clip, rand, 0.05f, 0, 2, z - 2);
            ms_cobweb(w, p, clip, rand, 0.05f, 2, 2, z - 2);
            ms_cobweb(w, p, clip, rand, 0.05f, 0, 2, z + 2);
            ms_cobweb(w, p, clip, rand, 0.05f, 2, 2, z + 2);
            if (gr_int(rand, 100) == 0) ms_rail_chest(w, p, clip, rand, 2, 0, z - 1);
            if (gr_int(rand, 100) == 0) ms_rail_chest(w, p, clip, rand, 0, 0, z + 1);
            if (!p->v[2] || p->v[3]) continue;
            int sy = py(p, 0);
            int zz = z - 1 + gr_int(rand, 3);
            int sx = px(p, 1, zz), sz = pz(p, 1, zz);
            if (!sbb_inside(clip, sx, sy, sz) || psky(w, p, 1, 0, zz, clip) >= 8) continue;
            p->v[3] = 1;
            gw_set(w, sx, sy, sz, LEG(B_MOB_SPAWNER, 0), 2);
            gw_set_spawner_entity(w, sx, sy, sz, "minecraft:cave_spider");
        }
        for (int x = 0; x <= 2; x++)
            for (int z = 0; z <= len; z++) {
                if (pget(w, p, x, -1, z, clip) != 0 || psky(w, p, x, -1, z, clip) >= 8) continue;
                pset(w, p, planks, x, -1, z, clip);
            }
        if (p->v[1]) {
            uint16_t rail = LEG(B_RAIL, 0);
            for (int z = 0; z <= len; z++) {
                uint16_t below = pget(w, p, 1, -1, z, clip);
                if (below == 0 || !s_full_block(LEG_ID(below))) continue;
                float f = psky(w, p, 1, 0, z, clip) > 8 ? 0.9f : 0.7f;
                prandom_place(w, p, clip, rand, f, 1, 0, z, rail);
            }
        }
        return 1;
    }
    case PK_MS_ROOM: {
        const SBB *b = &p->bb;
        pfill(w, p, clip, b->x0, b->y0, b->z0, b->x1, b->y0, b->z1, LEG(B_DIRT, 0), 0, 1);
        pfill(w, p, clip, b->x0, b->y0 + 1, b->z0, b->x1, b->y0 + 3 < b->y1 ? b->y0 + 3 : b->y1, b->z1, 0, 0, 0);
        for (int i = 0; i < p->nboxes; i++) {
            const SBB *r = &p->boxes[i];
            pfill(w, p, clip, r->x0, r->y1 - 2, r->z0, r->x1, r->y1, r->z1, 0, 0, 0);
        }
        prare_fill(w, p, clip, b->x0, b->y0 + 4, b->z0, b->x1, b->y1, b->z1, 0, 0);
        return 1;
    }
    default:
        return 1;
    }
}

/* ================================================================== WorldGenFossils (template based) */
void gen_fossil(W *w, int64_t seed, int bx, int bz) {
    static const char *const SPINES_SKULLS[8] = {"spine_01", "spine_02", "spine_03", "spine_04", "skull_01", "skull_02", "skull_03", "skull_04"};
    int cx = bx >> 4, cz = bz >> 4;
    JRandom r;
    int64_t s = jl_add(jl_add(jl_add(jl_add(seed, (int64_t)ji_mul(ji_mul(cx, cx), 4987142)), (int64_t)ji_mul(cx, 5947611)),
                              jl_mul((int64_t)ji_mul(cz, cz), 4392871LL)),
                       (int64_t)ji_mul(cz, 389711)) ^ 987234911LL;
    jr_seed(&r, s);
    int rotation = gr_int(&r, 4);
    int idx = gr_int(&r, 8);
    char name[64], name_coal[64];
    snprintf(name, sizeof name, "fossils/fossil_%s", SPINES_SKULLS[idx]);
    snprintf(name_coal, sizeof name_coal, "fossils/fossil_%s_coal", SPINES_SKULLS[idx]);
    /* WorldGenFossils: templateManager.getTemplate(world.getMinecraftServer(), ...) - the save's own first */
    Template *t = template_get(w, name, 1);
    Template *t2 = template_get(w, name_coal, 1);
    if (!t || !t->loaded || !t2) return; /* structure templates unavailable (no game jar) */
    Placement ps = placement_default();
    ps.rotation = rotation;
    ps.has_bb = 1;
    ps.bb = sbb(cx << 4, 0, cz << 4, (cx << 4) + 15, 256, (cz << 4) + 15);
    ps.random = &r;
    int sx, sy, sz;
    tpl_transformed_size(t, rotation, &sx, &sy, &sz);
    int n3 = gr_int(&r, 16 - sx);
    int n4 = gr_int(&r, 16 - sz);
    int n5 = 256;
    for (int i = 0; i < sx; i++)
        for (int j = 0; j < sx; j++) {
            int h = gw_height(w, bx + i + n3, bz + j + n4);
            if (h < n5) n5 = h;
        }
    int y = n5 - 15 - gr_int(&r, 10);
    if (y < 10) y = 10;
    int zx, zy, zz;
    tpl_zero_pos(bx + n3, y, bz + n4, MIRROR_NONE, rotation, t->sx, t->sz, &zx, &zy, &zz);
    ps.integrity = 0.9f;
    template_place(w, t, zx, zy, zz, &ps, 20);
    ps.integrity = 0.1f;
    template_place(w, t2, zx, zy, zz, &ps, 20);
}

#define HAVE_FORTRESS
/* ================================================================== nether fortresses (MapGenNetherBridge.Start / StructureNetherBridgePieces) */
enum {
    PK_NB_START = 600, PK_NB_CROSSING3 = 601, PK_NB_CROSSING = 602, PK_NB_STAIRS = 603, PK_NB_THRONE = 604,
    PK_NB_ENTRANCE = 605, PK_NB_STRAIGHT = 606, PK_NB_CORRIDOR5 = 607, PK_NB_CROSSING2 = 608, PK_NB_CORRIDOR2 = 609,
    PK_NB_CORRIDOR = 610, PK_NB_CORRIDOR3 = 611, PK_NB_CORRIDOR4 = 612, PK_NB_STALK_ROOM = 613, PK_NB_END = 614
};

/* PieceWeight tables: indices 0..5 = PRIMARY_COMPONENTS, 6..12 = SECONDARY_COMPONENTS (declaration order) */
typedef struct { int kind, weight, max, allow_in_row; } NbWeight;
static const NbWeight NB_WEIGHTS[13] = {
    {PK_NB_STRAIGHT, 30, 0, 1}, {PK_NB_CROSSING3, 10, 4, 0}, {PK_NB_CROSSING, 10, 4, 0}, {PK_NB_STAIRS, 10, 3, 0},
    {PK_NB_THRONE, 5, 2, 0}, {PK_NB_ENTRANCE, 5, 1, 0},
    {PK_NB_CORRIDOR5, 25, 0, 1}, {PK_NB_CROSSING2, 15, 5, 0}, {PK_NB_CORRIDOR2, 5, 10, 0}, {PK_NB_CORRIDOR, 5, 10, 0},
    {PK_NB_CORRIDOR3, 10, 3, 1}, {PK_NB_CORRIDOR4, 7, 2, 0}, {PK_NB_STALK_ROOM, 5, 2, 0}};
/* Start piece fields: placeCount per weight, membership in primaryWeights/secondaryWeights, lastPlaced */
#define NB_COUNT(st, i) ((st)->v[(i)])
#define NB_PRESENT(st, i) ((st)->v[13 + (i)])
#define NB_LAST(st) ((st)->v[26])

#define NB_BRICK LEG(B_NETHER_BRICK, 0)
#define NB_FENCE LEG(B_NETHER_BRICK_FENCE, 0)

typedef struct {
    Piece *start;
    PieceList *list;      /* StructureStart.components */
    PieceList pending;    /* Start.pendingChildren */
} NbBuild;

/* Piece.isAboveGround + findIntersecting */
static int nb_box_ok(const PieceList *list, const SBB *b) { return b->y0 > 10 && !find_intersecting(list, b); }

/* <Kind>.createPiece */
static Piece *nb_create(int kind, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    SBB b;
    switch (kind) {
    case PK_NB_STRAIGHT: b = sbb_component(x, y, z, -1, -3, 0, 5, 10, 19, facing); break;
    case PK_NB_CROSSING3: b = sbb_component(x, y, z, -8, -3, 0, 19, 10, 19, facing); break;
    case PK_NB_CROSSING: b = sbb_component(x, y, z, -2, 0, 0, 7, 9, 7, facing); break;
    case PK_NB_STAIRS: b = sbb_component(x, y, z, -2, 0, 0, 7, 11, 7, facing); break;
    case PK_NB_THRONE: b = sbb_component(x, y, z, -2, 0, 0, 7, 8, 9, facing); break;
    case PK_NB_ENTRANCE: b = sbb_component(x, y, z, -5, -3, 0, 13, 14, 13, facing); break;
    case PK_NB_CORRIDOR5: case PK_NB_CROSSING2: case PK_NB_CORRIDOR2: case PK_NB_CORRIDOR:
        b = sbb_component(x, y, z, -1, 0, 0, 5, 7, 5, facing); break;
    case PK_NB_CORRIDOR3: b = sbb_component(x, y, z, -1, -7, 0, 5, 14, 10, facing); break;
    case PK_NB_CORRIDOR4: b = sbb_component(x, y, z, -3, 0, 0, 9, 7, 9, facing); break;
    case PK_NB_STALK_ROOM: b = sbb_component(x, y, z, -5, -3, 0, 13, 14, 13, facing); break;
    case PK_NB_END: b = sbb_component(x, y, z, -1, -3, 0, 5, 10, 8, facing); break;
    default: return NULL;
    }
    if (!nb_box_ok(list, &b)) return NULL;
    Piece *p = piece_new(kind, depth);
    piece_set_facing(p, facing);
    p->bb = b;
    if (kind == PK_NB_CORRIDOR || kind == PK_NB_CORRIDOR2) p->v[0] = gr_int(rand, 3) == 0; /* chest */
    else if (kind == PK_NB_END) p->v[0] = gr_next(rand);                                   /* fillSeed */
    return p;
}

/* Piece.getTotalWeight */
static int nb_total_weight(const Piece *st, int lo, int hi) {
    int any = 0, n = 0;
    for (int i = lo; i < hi; i++) {
        if (!NB_PRESENT(st, i)) continue;
        if (NB_WEIGHTS[i].max > 0 && NB_COUNT(st, i) < NB_WEIGHTS[i].max) any = 1;
        n += NB_WEIGHTS[i].weight;
    }
    return any ? n : -1;
}

/* Piece.generatePiece */
static Piece *nb_generate_piece(NbBuild *bd, int secondary, JRandom *rand, int x, int y, int z, int facing, int depth) {
    Piece *st = bd->start;
    int lo = secondary ? 6 : 0, hi = secondary ? 13 : 6;
    int total = nb_total_weight(st, lo, hi);
    int ok = total > 0 && depth <= 30;
    int tries = 0;
    while (tries < 5 && ok) {
        ++tries;
        int n7 = gr_int(rand, total);
        for (int i = lo; i < hi; i++) {
            if (!NB_PRESENT(st, i)) continue;
            if ((n7 -= NB_WEIGHTS[i].weight) >= 0) continue;
            int do_place = NB_WEIGHTS[i].max == 0 || NB_COUNT(st, i) < NB_WEIGHTS[i].max;
            if (!do_place || (i == NB_LAST(st) && !NB_WEIGHTS[i].allow_in_row)) goto next_try;
            Piece *p = nb_create(NB_WEIGHTS[i].kind, bd->list, rand, x, y, z, facing, depth);
            if (!p) continue;
            NB_COUNT(st, i)++;
            NB_LAST(st) = i;
            if (!(NB_WEIGHTS[i].max == 0 || NB_COUNT(st, i) < NB_WEIGHTS[i].max)) NB_PRESENT(st, i) = 0;
            return p;
        }
    next_try:;
    }
    return nb_create(PK_NB_END, bd->list, rand, x, y, z, facing, depth);
}

/* Piece.generateAndAddPiece */
static void nb_generate_and_add(NbBuild *bd, JRandom *rand, int x, int y, int z, int facing, int depth, int secondary) {
    Piece *st = bd->start;
    if (abs(x - st->bb.x0) > 112 || abs(z - st->bb.z0) > 112) {
        /* End.createPiece result is returned but never added to the component list */
        piece_free(nb_create(PK_NB_END, bd->list, rand, x, y, z, facing, depth));
        return;
    }
    Piece *p = nb_generate_piece(bd, secondary, rand, x, y, z, facing, depth + 1);
    if (p) {
        plist_add(bd->list, p);
        plist_add(&bd->pending, p);
    }
}

/* Piece.getNextComponentNormal / X / Z */
static void nb_next_normal(NbBuild *bd, const Piece *p, JRandom *rand, int n, int n2, int sec) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: nb_generate_and_add(bd, rand, b->x0 + n, b->y0 + n2, b->z0 - 1, F_NORTH, p->depth, sec); break;
    case F_SOUTH: nb_generate_and_add(bd, rand, b->x0 + n, b->y0 + n2, b->z1 + 1, F_SOUTH, p->depth, sec); break;
    case F_WEST: nb_generate_and_add(bd, rand, b->x0 - 1, b->y0 + n2, b->z0 + n, F_WEST, p->depth, sec); break;
    case F_EAST: nb_generate_and_add(bd, rand, b->x1 + 1, b->y0 + n2, b->z0 + n, F_EAST, p->depth, sec); break;
    default: break;
    }
}
static void nb_next_x(NbBuild *bd, const Piece *p, JRandom *rand, int n, int n2, int sec) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: case F_SOUTH: nb_generate_and_add(bd, rand, b->x0 - 1, b->y0 + n, b->z0 + n2, F_WEST, p->depth, sec); break;
    case F_WEST: case F_EAST: nb_generate_and_add(bd, rand, b->x0 + n2, b->y0 + n, b->z0 - 1, F_NORTH, p->depth, sec); break;
    default: break;
    }
}
static void nb_next_z(NbBuild *bd, const Piece *p, JRandom *rand, int n, int n2, int sec) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: case F_SOUTH: nb_generate_and_add(bd, rand, b->x1 + 1, b->y0 + n, b->z0 + n2, F_EAST, p->depth, sec); break;
    case F_WEST: case F_EAST: nb_generate_and_add(bd, rand, b->x0 + n2, b->y0 + n, b->z1 + 1, F_SOUTH, p->depth, sec); break;
    default: break;
    }
}

/* buildComponent */
static void nb_build(NbBuild *bd, Piece *p, JRandom *rand) {
    switch (p->kind) {
    case PK_NB_START: case PK_NB_CROSSING3:
        nb_next_normal(bd, p, rand, 8, 3, 0);
        nb_next_x(bd, p, rand, 3, 8, 0);
        nb_next_z(bd, p, rand, 3, 8, 0);
        break;
    case PK_NB_CROSSING:
        nb_next_normal(bd, p, rand, 2, 0, 0);
        nb_next_x(bd, p, rand, 0, 2, 0);
        nb_next_z(bd, p, rand, 0, 2, 0);
        break;
    case PK_NB_STAIRS: nb_next_z(bd, p, rand, 6, 2, 0); break;
    case PK_NB_ENTRANCE: nb_next_normal(bd, p, rand, 5, 3, 1); break;
    case PK_NB_STRAIGHT: nb_next_normal(bd, p, rand, 1, 3, 0); break;
    case PK_NB_CORRIDOR5: case PK_NB_CORRIDOR3: nb_next_normal(bd, p, rand, 1, 0, 1); break;
    case PK_NB_CROSSING2:
        nb_next_normal(bd, p, rand, 1, 0, 1);
        nb_next_x(bd, p, rand, 0, 1, 1);
        nb_next_z(bd, p, rand, 0, 1, 1);
        break;
    case PK_NB_CORRIDOR2: nb_next_z(bd, p, rand, 0, 1, 1); break;
    case PK_NB_CORRIDOR: nb_next_x(bd, p, rand, 0, 1, 1); break;
    case PK_NB_CORRIDOR4: {
        int n = 1;
        if (p->facing == F_WEST || p->facing == F_NORTH) n = 5;
        int a = gr_int(rand, 8) > 0;
        nb_next_x(bd, p, rand, 0, n, a);
        int b = gr_int(rand, 8) > 0;
        nb_next_z(bd, p, rand, 0, n, b);
        break;
    }
    case PK_NB_STALK_ROOM:
        nb_next_normal(bd, p, rand, 5, 3, 1);
        nb_next_normal(bd, p, rand, 5, 11, 1);
        break;
    default: break; /* Throne, End */
    }
}

/* MapGenNetherBridge.Start */
static Start *fortress_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    (void)c;
    Start *s = start_new(ST_FORTRESS, cx, cz);
    int bx = ji_add(ji_mul(cx, 16), 2), bz = ji_add(ji_mul(cz, 16), 2);
    /* StructureNetherBridgePieces.Start(random, x, z) -> Crossing3(random, x, z) */
    Piece *st = piece_new(PK_NB_START, 0);
    piece_set_facing(st, HPLANE[gr_int(rand, 4)]);
    st->bb = sbb(bx, 64, bz, bx + 19 - 1, 73, bz + 19 - 1);
    for (int i = 0; i < 13; i++) {
        NB_COUNT(st, i) = 0;
        NB_PRESENT(st, i) = 1;
    }
    NB_LAST(st) = -1;
    plist_add(&s->pieces, st);
    NbBuild bd;
    memset(&bd, 0, sizeof bd);
    bd.start = st;
    bd.list = &s->pieces;
    nb_build(&bd, st, rand);
    while (bd.pending.count > 0) {
        int i = gr_int(rand, bd.pending.count);
        Piece *q = plist_remove_at(&bd.pending, i);
        nb_build(&bd, q, rand);
    }
    plist_free(&bd.pending, 0);
    start_update_bb(s);
    start_set_random_height(s, rand, 48, 70);
    return s;
}

/* ---- addComponentParts ---- */
#define NB_F(x0, y0, z0, x1, y1, z1, o, in) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, o, in, 0)
#define NB_FB(x0, y0, z0, x1, y1, z1) NB_F(x0, y0, z0, x1, y1, z1, NB_BRICK, NB_BRICK)
#define NB_FF(x0, y0, z0, x1, y1, z1) NB_F(x0, y0, z0, x1, y1, z1, NB_FENCE, NB_FENCE)
#define NB_FA(x0, y0, z0, x1, y1, z1) NB_F(x0, y0, z0, x1, y1, z1, 0, 0)
#define NB_S(v, x, y, z) pset(w, p, v, x, y, z, clip)
#define NB_R(x, y, z) preplace_down(w, p, NB_BRICK, x, y, z, clip)

/* shared shell of Entrance / NetherStalkRoom */
static void nb_room_top(W *w, const Piece *p, const SBB *clip, int entrance) {
    NB_FB(0, 3, 0, 12, 4, 12);
    NB_FA(0, 5, 0, 12, 13, 12);
    NB_FB(0, 5, 0, 1, 12, 12);
    NB_FB(11, 5, 0, 12, 12, 12);
    NB_FB(2, 5, 11, 4, 12, 12);
    NB_FB(8, 5, 11, 10, 12, 12);
    NB_FB(5, 9, 11, 7, 12, 12);
    NB_FB(2, 5, 0, 4, 12, 1);
    NB_FB(8, 5, 0, 10, 12, 1);
    NB_FB(5, 9, 0, 7, 12, 1);
    NB_FB(2, 11, 2, 10, 12, 10);
    if (entrance) NB_FF(5, 8, 0, 7, 8, 0);
    for (int n = 1; n <= 11; n += 2) {
        NB_FF(n, 10, 0, n, 11, 0);
        NB_FF(n, 10, 12, n, 11, 12);
        NB_FF(0, 10, n, 0, 11, n);
        NB_FF(12, 10, n, 12, 11, n);
        NB_S(NB_BRICK, n, 13, 0);
        NB_S(NB_BRICK, n, 13, 12);
        NB_S(NB_BRICK, 0, 13, n);
        NB_S(NB_BRICK, 12, 13, n);
        NB_S(NB_FENCE, n + 1, 13, 0);
        NB_S(NB_FENCE, n + 1, 13, 12);
        NB_S(NB_FENCE, 0, 13, n + 1);
        NB_S(NB_FENCE, 12, 13, n + 1);
    }
    NB_S(NB_FENCE, 0, 13, 0);
    NB_S(NB_FENCE, 0, 13, 12);
    NB_S(NB_FENCE, 0, 13, 0);
    NB_S(NB_FENCE, 12, 13, 0);
    for (int n = 3; n <= 9; n += 2) {
        NB_FF(1, 7, n, 1, 8, n);
        NB_FF(11, 7, n, 11, 8, n);
    }
}
static void nb_room_bottom(W *w, const Piece *p, const SBB *clip) {
    NB_FB(4, 2, 0, 8, 2, 12);
    NB_FB(0, 2, 4, 12, 2, 8);
    NB_FB(4, 0, 0, 8, 1, 3);
    NB_FB(4, 0, 9, 8, 1, 12);
    NB_FB(0, 0, 4, 3, 1, 8);
    NB_FB(9, 0, 4, 12, 1, 8);
    for (int a = 4; a <= 8; ++a)
        for (int b = 0; b <= 2; ++b) {
            NB_R(a, -1, b);
            NB_R(a, -1, 12 - b);
        }
    for (int a = 0; a <= 2; ++a)
        for (int b = 4; b <= 8; ++b) {
            NB_R(a, -1, b);
            NB_R(12 - a, -1, b);
        }
}

static int fortress_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    W *w = c->w;
    switch (p->kind) {
    case PK_NB_CORRIDOR4:
        NB_FB(0, 0, 0, 8, 1, 8);
        NB_FA(0, 2, 0, 8, 5, 8);
        NB_FB(0, 6, 0, 8, 6, 5);
        NB_FB(0, 2, 0, 2, 5, 0);
        NB_FB(6, 2, 0, 8, 5, 0);
        NB_FF(1, 3, 0, 1, 4, 0);
        NB_FF(7, 3, 0, 7, 4, 0);
        NB_FB(0, 2, 4, 8, 2, 8);
        NB_FA(1, 1, 4, 2, 2, 4);
        NB_FA(6, 1, 4, 7, 2, 4);
        NB_FF(0, 3, 8, 8, 3, 8);
        NB_FF(0, 3, 6, 0, 3, 7);
        NB_FF(8, 3, 6, 8, 3, 7);
        NB_FB(0, 3, 4, 0, 5, 5);
        NB_FB(8, 3, 4, 8, 5, 5);
        NB_FB(1, 3, 5, 2, 5, 5);
        NB_FB(6, 3, 5, 7, 5, 5);
        NB_FF(1, 4, 5, 1, 5, 5);
        NB_FF(7, 4, 5, 7, 5, 5);
        for (int i = 0; i <= 5; ++i)
            for (int j = 0; j <= 8; ++j) NB_R(j, -1, i);
        return 1;
    case PK_NB_CORRIDOR3: {
        uint16_t stairs = LEG(B_NETHER_BRICK_STAIRS, 2); /* facing SOUTH */
        for (int i = 0; i <= 9; ++i) {
            int n = 7 - i > 1 ? 7 - i : 1;
            int m = n + 5 > 14 - i ? n + 5 : 14 - i;
            int n2 = m < 13 ? m : 13;
            int n3 = i;
            NB_FB(0, 0, n3, 4, n, n3);
            NB_FA(1, n + 1, n3, 3, n2 - 1, n3);
            if (i <= 6) {
                NB_S(stairs, 1, n + 1, n3);
                NB_S(stairs, 2, n + 1, n3);
                NB_S(stairs, 3, n + 1, n3);
            }
            NB_FB(0, n2, n3, 4, n2, n3);
            NB_FB(0, n + 1, n3, 0, n2 - 1, n3);
            NB_FB(4, n + 1, n3, 4, n2 - 1, n3);
            if ((i & 1) == 0) {
                NB_FF(0, n + 2, n3, 0, n + 3, n3);
                NB_FF(4, n + 2, n3, 4, n + 3, n3);
            }
            for (int j = 0; j <= 4; ++j) NB_R(j, -1, n3);
        }
        return 1;
    }
    case PK_NB_CORRIDOR:
        NB_FB(0, 0, 0, 4, 1, 4);
        NB_FA(0, 2, 0, 4, 5, 4);
        NB_FB(4, 2, 0, 4, 5, 4);
        NB_FF(4, 3, 1, 4, 4, 1);
        NB_FF(4, 3, 3, 4, 4, 3);
        NB_FB(0, 2, 0, 0, 5, 0);
        NB_FB(0, 2, 4, 3, 5, 4);
        NB_F(1, 3, 4, 1, 4, 4, NB_FENCE, NB_BRICK);
        NB_F(3, 3, 4, 3, 4, 4, NB_FENCE, NB_BRICK);
        if (p->v[0] && sbb_inside(clip, px(p, 3, 3), py(p, 2), pz(p, 3, 3))) {
            p->v[0] = 0;
            pchest(w, p, clip, rand, 3, 2, 3, "minecraft:chests/nether_bridge");
        }
        NB_FB(0, 6, 0, 4, 6, 4);
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 4; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_CORRIDOR2:
        NB_FB(0, 0, 0, 4, 1, 4);
        NB_FA(0, 2, 0, 4, 5, 4);
        NB_FB(0, 2, 0, 0, 5, 4);
        NB_FF(0, 3, 1, 0, 4, 1);
        NB_FF(0, 3, 3, 0, 4, 3);
        NB_FB(4, 2, 0, 4, 5, 0);
        NB_FB(1, 2, 4, 4, 5, 4);
        NB_F(1, 3, 4, 1, 4, 4, NB_FENCE, NB_BRICK);
        NB_F(3, 3, 4, 3, 4, 4, NB_FENCE, NB_BRICK);
        if (p->v[0] && sbb_inside(clip, px(p, 1, 3), py(p, 2), pz(p, 1, 3))) {
            p->v[0] = 0;
            pchest(w, p, clip, rand, 1, 2, 3, "minecraft:chests/nether_bridge");
        }
        NB_FB(0, 6, 0, 4, 6, 4);
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 4; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_CROSSING2:
        NB_FB(0, 0, 0, 4, 1, 4);
        NB_FA(0, 2, 0, 4, 5, 4);
        NB_FB(0, 2, 0, 0, 5, 0);
        NB_FB(4, 2, 0, 4, 5, 0);
        NB_FB(0, 2, 4, 0, 5, 4);
        NB_FB(4, 2, 4, 4, 5, 4);
        NB_FB(0, 6, 0, 4, 6, 4);
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 4; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_CORRIDOR5:
        NB_FB(0, 0, 0, 4, 1, 4);
        NB_FA(0, 2, 0, 4, 5, 4);
        NB_FB(0, 2, 0, 0, 5, 4);
        NB_FB(4, 2, 0, 4, 5, 4);
        NB_FF(0, 3, 1, 0, 4, 1);
        NB_FF(0, 3, 3, 0, 4, 3);
        NB_FF(4, 3, 1, 4, 4, 1);
        NB_FF(4, 3, 3, 4, 4, 3);
        NB_FB(0, 6, 0, 4, 6, 4);
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 4; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_STALK_ROOM: {
        nb_room_top(w, p, clip, 0);
        uint16_t st_n = LEG(B_NETHER_BRICK_STAIRS, 3), st_e = LEG(B_NETHER_BRICK_STAIRS, 0), st_w = LEG(B_NETHER_BRICK_STAIRS, 1);
        for (int n3 = 0; n3 <= 6; ++n3) {
            int n5 = n3 + 4;
            for (int n2 = 5; n2 <= 7; ++n2) NB_S(st_n, n2, 5 + n3, n5);
            if (n5 >= 5 && n5 <= 8) NB_FB(5, 5, n5, 7, n3 + 4, n5);
            else if (n5 >= 9 && n5 <= 10) NB_FB(5, 8, n5, 7, n3 + 4, n5);
            if (n3 < 1) continue;
            NB_FA(5, 6 + n3, n5, 7, 9 + n3, n5);
        }
        for (int n3 = 5; n3 <= 7; ++n3) NB_S(st_n, n3, 12, 11);
        NB_FF(5, 6, 7, 5, 7, 7);
        NB_FF(7, 6, 7, 7, 7, 7);
        NB_FA(5, 13, 12, 7, 13, 12);
        NB_FB(2, 5, 2, 3, 5, 3);
        NB_FB(2, 5, 9, 3, 5, 10);
        NB_FB(2, 5, 4, 2, 5, 8);
        NB_FB(9, 5, 2, 10, 5, 3);
        NB_FB(9, 5, 9, 10, 5, 10);
        NB_FB(10, 5, 4, 10, 5, 8);
        NB_S(st_w, 4, 5, 2);
        NB_S(st_w, 4, 5, 3);
        NB_S(st_w, 4, 5, 9);
        NB_S(st_w, 4, 5, 10);
        NB_S(st_e, 8, 5, 2);
        NB_S(st_e, 8, 5, 3);
        NB_S(st_e, 8, 5, 9);
        NB_S(st_e, 8, 5, 10);
        NB_F(3, 4, 4, 4, 4, 8, LEG(B_SOUL_SAND, 0), LEG(B_SOUL_SAND, 0));
        NB_F(8, 4, 4, 9, 4, 8, LEG(B_SOUL_SAND, 0), LEG(B_SOUL_SAND, 0));
        NB_F(3, 5, 4, 4, 5, 8, LEG(B_NETHER_WART, 0), LEG(B_NETHER_WART, 0));
        NB_F(8, 5, 4, 9, 5, 8, LEG(B_NETHER_WART, 0), LEG(B_NETHER_WART, 0));
        nb_room_bottom(w, p, clip);
        return 1;
    }
    case PK_NB_ENTRANCE: {
        nb_room_top(w, p, clip, 1);
        nb_room_bottom(w, p, clip);
        NB_FB(5, 5, 5, 7, 5, 7);
        NB_FA(6, 1, 6, 6, 4, 6);
        NB_S(NB_BRICK, 6, 0, 6);
        uint16_t lava = LEG(B_FLOWING_LAVA, 0);
        NB_S(lava, 6, 5, 6);
        int wx = px(p, 6, 6), wy = py(p, 5), wz = pz(p, 6, 6);
        if (sbb_inside(clip, wx, wy, wz)) gw_immediate_liquid_tick(w, wx, wy, wz, B_FLOWING_LAVA, rand);
        return 1;
    }
    case PK_NB_THRONE: {
        NB_FA(0, 2, 0, 6, 7, 7);
        NB_FB(1, 0, 0, 5, 1, 7);
        NB_FB(1, 2, 1, 5, 2, 7);
        NB_FB(1, 3, 2, 5, 3, 7);
        NB_FB(1, 4, 3, 5, 4, 7);
        NB_FB(1, 2, 0, 1, 4, 2);
        NB_FB(5, 2, 0, 5, 4, 2);
        NB_FB(1, 5, 2, 1, 5, 3);
        NB_FB(5, 5, 2, 5, 5, 3);
        NB_FB(0, 5, 3, 0, 5, 8);
        NB_FB(6, 5, 3, 6, 5, 8);
        NB_FB(1, 5, 8, 5, 5, 8);
        NB_S(NB_FENCE, 1, 6, 3);
        NB_S(NB_FENCE, 5, 6, 3);
        NB_FF(0, 6, 3, 0, 6, 8);
        NB_FF(6, 6, 3, 6, 6, 8);
        NB_FF(1, 6, 8, 5, 7, 8);
        NB_FF(2, 8, 8, 4, 8, 8);
        if (!p->v[0]) {
            int wx = px(p, 3, 5), wy = py(p, 5), wz = pz(p, 3, 5);
            if (sbb_inside(clip, wx, wy, wz)) {
                p->v[0] = 1;
                gw_set(w, wx, wy, wz, LEG(B_MOB_SPAWNER, 0), 2);
                gw_set_spawner_entity(w, wx, wy, wz, "minecraft:blaze");
            }
        }
        for (int i = 0; i <= 6; ++i)
            for (int j = 0; j <= 6; ++j) NB_R(i, -1, j);
        return 1;
    }
    case PK_NB_STAIRS:
        NB_FB(0, 0, 0, 6, 1, 6);
        NB_FA(0, 2, 0, 6, 10, 6);
        NB_FB(0, 2, 0, 1, 8, 0);
        NB_FB(5, 2, 0, 6, 8, 0);
        NB_FB(0, 2, 1, 0, 8, 6);
        NB_FB(6, 2, 1, 6, 8, 6);
        NB_FB(1, 2, 6, 5, 8, 6);
        NB_FF(0, 3, 2, 0, 5, 4);
        NB_FF(6, 3, 2, 6, 5, 2);
        NB_FF(6, 3, 4, 6, 5, 4);
        NB_S(NB_BRICK, 5, 2, 5);
        NB_FB(4, 2, 5, 4, 3, 5);
        NB_FB(3, 2, 5, 3, 4, 5);
        NB_FB(2, 2, 5, 2, 5, 5);
        NB_FB(1, 2, 5, 1, 6, 5);
        NB_FB(1, 7, 1, 5, 7, 4);
        NB_FA(6, 8, 2, 6, 8, 4);
        NB_FB(2, 6, 0, 4, 8, 0);
        NB_FF(2, 5, 0, 4, 5, 0);
        for (int i = 0; i <= 6; ++i)
            for (int j = 0; j <= 6; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_CROSSING:
        NB_FB(0, 0, 0, 6, 1, 6);
        NB_FA(0, 2, 0, 6, 7, 6);
        NB_FB(0, 2, 0, 1, 6, 0);
        NB_FB(0, 2, 6, 1, 6, 6);
        NB_FB(5, 2, 0, 6, 6, 0);
        NB_FB(5, 2, 6, 6, 6, 6);
        NB_FB(0, 2, 0, 0, 6, 1);
        NB_FB(0, 2, 5, 0, 6, 6);
        NB_FB(6, 2, 0, 6, 6, 1);
        NB_FB(6, 2, 5, 6, 6, 6);
        NB_FB(2, 6, 0, 4, 6, 0);
        NB_FF(2, 5, 0, 4, 5, 0);
        NB_FB(2, 6, 6, 4, 6, 6);
        NB_FF(2, 5, 6, 4, 5, 6);
        NB_FB(0, 6, 2, 0, 6, 4);
        NB_FF(0, 5, 2, 0, 5, 4);
        NB_FB(6, 6, 2, 6, 6, 4);
        NB_FF(6, 5, 2, 6, 5, 4);
        for (int i = 0; i <= 6; ++i)
            for (int j = 0; j <= 6; ++j) NB_R(i, -1, j);
        return 1;
    case PK_NB_START: case PK_NB_CROSSING3:
        NB_FB(7, 3, 0, 11, 4, 18);
        NB_FB(0, 3, 7, 18, 4, 11);
        NB_FA(8, 5, 0, 10, 7, 18);
        NB_FA(0, 5, 8, 18, 7, 10);
        NB_FB(7, 5, 0, 7, 5, 7);
        NB_FB(7, 5, 11, 7, 5, 18);
        NB_FB(11, 5, 0, 11, 5, 7);
        NB_FB(11, 5, 11, 11, 5, 18);
        NB_FB(0, 5, 7, 7, 5, 7);
        NB_FB(11, 5, 7, 18, 5, 7);
        NB_FB(0, 5, 11, 7, 5, 11);
        NB_FB(11, 5, 11, 18, 5, 11);
        NB_FB(7, 2, 0, 11, 2, 5);
        NB_FB(7, 2, 13, 11, 2, 18);
        NB_FB(7, 0, 0, 11, 1, 3);
        NB_FB(7, 0, 15, 11, 1, 18);
        for (int a = 7; a <= 11; ++a)
            for (int b = 0; b <= 2; ++b) {
                NB_R(a, -1, b);
                NB_R(a, -1, 18 - b);
            }
        NB_FB(0, 2, 7, 5, 2, 11);
        NB_FB(13, 2, 7, 18, 2, 11);
        NB_FB(0, 0, 7, 3, 1, 11);
        NB_FB(15, 0, 7, 18, 1, 11);
        for (int a = 0; a <= 2; ++a)
            for (int b = 7; b <= 11; ++b) {
                NB_R(a, -1, b);
                NB_R(18 - a, -1, b);
            }
        return 1;
    case PK_NB_END: {
        JRandom r2;
        jr_seed(&r2, (int64_t)p->v[0]);
        for (int n3 = 0; n3 <= 4; ++n3)
            for (int n2 = 3; n2 <= 4; ++n2) {
                int n = gr_int(&r2, 8);
                NB_FB(n3, n2, 0, n3, n2, n);
            }
        int k = gr_int(&r2, 8);
        NB_FB(0, 5, 0, 0, 5, k);
        k = gr_int(&r2, 8);
        NB_FB(4, 5, 0, 4, 5, k);
        for (int n3 = 0; n3 <= 4; ++n3) {
            int n2 = gr_int(&r2, 5);
            NB_FB(n3, 2, 0, n3, 2, n2);
        }
        for (int n3 = 0; n3 <= 4; ++n3)
            for (int n2 = 0; n2 <= 1; ++n2) {
                int n = gr_int(&r2, 3);
                NB_FB(n3, n2, 0, n3, n2, n);
            }
        return 1;
    }
    case PK_NB_STRAIGHT:
        NB_FB(0, 3, 0, 4, 4, 18);
        NB_FA(1, 5, 0, 3, 7, 18);
        NB_FB(0, 5, 0, 0, 5, 18);
        NB_FB(4, 5, 0, 4, 5, 18);
        NB_FB(0, 2, 0, 4, 2, 5);
        NB_FB(0, 2, 13, 4, 2, 18);
        NB_FB(0, 0, 0, 4, 1, 3);
        NB_FB(0, 0, 15, 4, 1, 18);
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 2; ++j) {
                NB_R(i, -1, j);
                NB_R(i, -1, 18 - j);
            }
        NB_FF(0, 1, 1, 0, 4, 1);
        NB_FF(0, 3, 4, 0, 4, 4);
        NB_FF(0, 3, 14, 0, 4, 14);
        NB_FF(0, 1, 17, 0, 4, 17);
        NB_FF(4, 1, 1, 4, 4, 1);
        NB_FF(4, 3, 4, 4, 4, 4);
        NB_FF(4, 3, 14, 4, 4, 14);
        NB_FF(4, 1, 17, 4, 4, 17);
        return 1;
    default:
        return 1;
    }
}

#undef NB_F
#undef NB_FB
#undef NB_FF
#undef NB_FA
#undef NB_S
#undef NB_R

#define HAVE_STRONGHOLD
/* ================================================================== strongholds (MapGenStronghold.Start + StructureStrongholdPieces) */
enum {
    PK_SH_STAIRS2 = 400, PK_SH_STAIRS = 401, PK_SH_STRAIGHT = 402, PK_SH_PRISON = 403, PK_SH_LEFT_TURN = 404,
    PK_SH_RIGHT_TURN = 405, PK_SH_ROOM_CROSSING = 406, PK_SH_STAIRS_STRAIGHT = 407, PK_SH_CROSSING = 408,
    PK_SH_CHEST_CORRIDOR = 409, PK_SH_LIBRARY = 410, PK_SH_PORTAL_ROOM = 411, PK_SH_CORRIDOR = 412
};
/* Stronghold.Door */
enum { SH_DOOR_OPENING = 0, SH_DOOR_WOOD = 1, SH_DOOR_GRATES = 2, SH_DOOR_IRON = 3 };

#define SH_DOOR(p) ((p)->v[0])      /* entryDoor */
#define SH_B1(p) ((p)->v[1])        /* Straight.expandsX / Crossing.leftLow / Library.isLargeRoom */
#define SH_B2(p) ((p)->v[2])        /* Straight.expandsZ / Crossing.leftHigh */
#define SH_B3(p) ((p)->v[3])        /* Crossing.rightLow */
#define SH_B4(p) ((p)->v[4])        /* Crossing.rightHigh */
#define SH_DONE(p) ((p)->v[5])      /* PortalRoom.hasSpawner / ChestCorridor.hasMadeChest */
#define SH_STEPS(p) ((p)->v[6])     /* Corridor.steps */
#define SH_SOURCE(p) ((p)->v[7])    /* Stairs.source */
#define SH_ROOM_TYPE(p) ((p)->v[8]) /* RoomCrossing.roomType */
#define SH_LAST_PLACED(p) ((p)->v[9]) /* Stairs2.lastPlaced (PieceWeight index, -1 = null) */

/* ---- PieceWeight (static PIECE_WEIGHTS, shared mutable instancesSpawned) ---- */
enum {
    SH_W_STRAIGHT, SH_W_PRISON, SH_W_LEFT_TURN, SH_W_RIGHT_TURN, SH_W_ROOM_CROSSING, SH_W_STAIRS_STRAIGHT, SH_W_STAIRS,
    SH_W_CROSSING, SH_W_CHEST_CORRIDOR, SH_W_LIBRARY, SH_W_PORTAL_ROOM, SH_W_COUNT
};
typedef struct { int weight, limit, spawned; } ShPieceWeight;
static ShPieceWeight sh_piece_weights[SH_W_COUNT] = {
    {40, 0, 0}, {5, 5, 0}, {20, 0, 0}, {20, 0, 0}, {10, 6, 0}, {5, 5, 0}, {5, 5, 0}, {5, 4, 0}, {5, 4, 0}, {10, 2, 0}, {20, 1, 0}
};
/* static structurePieceList (ArrayList of PieceWeight), strongComponentType, totalWeight */
static int sh_piece_list[SH_W_COUNT];
static int sh_piece_list_count;
static int sh_strong_component_type = -1; /* -1 = null, else SH_W_* class */
static int sh_total_weight;

/* StructureStrongholdPieces.prepareStructurePieces */
static void sh_prepare_structure_pieces(void) {
    sh_piece_list_count = 0;
    for (int i = 0; i < SH_W_COUNT; i++) {
        sh_piece_weights[i].spawned = 0;
        sh_piece_list[sh_piece_list_count++] = i;
    }
    sh_strong_component_type = -1;
}

/* canAddStructurePieces */
static int sh_can_add_structure_pieces(void) {
    int bl = 0;
    sh_total_weight = 0;
    for (int i = 0; i < sh_piece_list_count; i++) {
        const ShPieceWeight *pw = &sh_piece_weights[sh_piece_list[i]];
        if (pw->limit > 0 && pw->spawned < pw->limit) bl = 1;
        sh_total_weight += pw->weight;
    }
    return bl;
}

static int sh_can_spawn_more_of_type(int idx, int n) {
    const ShPieceWeight *pw = &sh_piece_weights[idx];
    int base = pw->limit == 0 || pw->spawned < pw->limit;
    if (idx == SH_W_LIBRARY) return base && n > 4;
    if (idx == SH_W_PORTAL_ROOM) return base && n > 5;
    return base;
}
static int sh_can_spawn_more(int idx) {
    const ShPieceWeight *pw = &sh_piece_weights[idx];
    return pw->limit == 0 || pw->spawned < pw->limit;
}
static void sh_piece_list_remove(int idx) {
    for (int i = 0; i < sh_piece_list_count; i++) {
        if (sh_piece_list[i] != idx) continue;
        memmove(sh_piece_list + i, sh_piece_list + i + 1, sizeof(int) * (size_t)(sh_piece_list_count - i - 1));
        sh_piece_list_count--;
        return;
    }
}

/* construction context (Start constructor): components list, the Stairs2 start piece and its pendingChildren */
typedef struct {
    PieceList *list;
    Piece *stairs2;
    PieceList pending;
    int portal_room;                /* stairs2.strongholdPortalRoom != null */
} ShBuild;

/* Stronghold.getRandomDoor */
static int sh_random_door(JRandom *rand) {
    switch (gr_int(rand, 5)) {
    case 2: return SH_DOOR_WOOD;
    case 3: return SH_DOOR_GRATES;
    case 4: return SH_DOOR_IRON;
    default: return SH_DOOR_OPENING;
    }
}

/* Stronghold.canStrongholdGoDeeper */
static int sh_can_go_deeper(const SBB *b) { return b->y0 > 10; }

static Piece *sh_piece_new(int kind, int depth, int facing, SBB bb) {
    Piece *p = piece_new(kind, depth);
    piece_set_facing(p, facing);
    p->bb = bb;
    SH_LAST_PLACED(p) = -1;
    return p;
}

/* ---- createPiece factories ---- */
static Piece *sh_create_simple(PieceList *list, JRandom *rand, int kind, int x, int y, int z, int facing, int depth, int ox, int oy, int oz,
                               int sx, int sy, int sz) {
    SBB b = sbb_component(x, y, z, ox, oy, oz, sx, sy, sz, facing);
    if (!sh_can_go_deeper(&b) || find_intersecting(list, &b)) return NULL;
    Piece *p = sh_piece_new(kind, depth, facing, b);
    SH_DOOR(p) = sh_random_door(rand);
    return p;
}

static Piece *sh_create_straight(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    Piece *p = sh_create_simple(list, rand, PK_SH_STRAIGHT, x, y, z, facing, depth, -1, -1, 0, 5, 5, 7);
    if (!p) return NULL;
    SH_B1(p) = gr_int(rand, 2) == 0;
    SH_B2(p) = gr_int(rand, 2) == 0;
    return p;
}
static Piece *sh_create_prison(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    return sh_create_simple(list, rand, PK_SH_PRISON, x, y, z, facing, depth, -1, -1, 0, 9, 5, 11);
}
/* LeftTurn.createPiece (RightTurn.createPiece resolves to the inherited static LeftTurn.createPiece, which
 * constructs a LeftTurn: vanilla 1.12.2 never creates RightTurn pieces) */
static Piece *sh_create_left_turn(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    return sh_create_simple(list, rand, PK_SH_LEFT_TURN, x, y, z, facing, depth, -1, -1, 0, 5, 5, 5);
}
static Piece *sh_create_room_crossing(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    Piece *p = sh_create_simple(list, rand, PK_SH_ROOM_CROSSING, x, y, z, facing, depth, -4, -1, 0, 11, 7, 11);
    if (!p) return NULL;
    SH_ROOM_TYPE(p) = gr_int(rand, 5);
    return p;
}
static Piece *sh_create_stairs_straight(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    return sh_create_simple(list, rand, PK_SH_STAIRS_STRAIGHT, x, y, z, facing, depth, -1, -7, 0, 5, 11, 8);
}
static Piece *sh_create_stairs(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    Piece *p = sh_create_simple(list, rand, PK_SH_STAIRS, x, y, z, facing, depth, -1, -7, 0, 5, 11, 5);
    if (p) SH_SOURCE(p) = 0;
    return p;
}
static Piece *sh_create_crossing(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    Piece *p = sh_create_simple(list, rand, PK_SH_CROSSING, x, y, z, facing, depth, -4, -3, 0, 10, 9, 11);
    if (!p) return NULL;
    SH_B1(p) = gr_bool(rand);
    SH_B2(p) = gr_bool(rand);
    SH_B3(p) = gr_bool(rand);
    SH_B4(p) = gr_int(rand, 3) > 0;
    return p;
}
static Piece *sh_create_chest_corridor(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    return sh_create_simple(list, rand, PK_SH_CHEST_CORRIDOR, x, y, z, facing, depth, -1, -1, 0, 5, 5, 7);
}
static Piece *sh_create_library(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    SBB b = sbb_component(x, y, z, -4, -1, 0, 14, 11, 15, facing);
    if (!(sh_can_go_deeper(&b) && find_intersecting(list, &b) == NULL)) {
        b = sbb_component(x, y, z, -4, -1, 0, 14, 6, 15, facing);
        if (!(sh_can_go_deeper(&b) && find_intersecting(list, &b) == NULL)) return NULL;
    }
    Piece *p = sh_piece_new(PK_SH_LIBRARY, depth, facing, b);
    SH_DOOR(p) = sh_random_door(rand);
    SH_B1(p) = sbb_ysize(&b) > 6;
    return p;
}
static Piece *sh_create_portal_room(PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    (void)rand;
    SBB b = sbb_component(x, y, z, -4, -1, 0, 11, 8, 16, facing);
    if (!sh_can_go_deeper(&b) || find_intersecting(list, &b)) return NULL;
    return sh_piece_new(PK_SH_PORTAL_ROOM, depth, facing, b);
}

/* findAndCreatePieceFactory */
static Piece *sh_find_and_create(int cls, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    switch (cls) {
    case SH_W_STRAIGHT: return sh_create_straight(list, rand, x, y, z, facing, depth);
    case SH_W_PRISON: return sh_create_prison(list, rand, x, y, z, facing, depth);
    case SH_W_LEFT_TURN: return sh_create_left_turn(list, rand, x, y, z, facing, depth);
    case SH_W_RIGHT_TURN: return sh_create_left_turn(list, rand, x, y, z, facing, depth);
    case SH_W_ROOM_CROSSING: return sh_create_room_crossing(list, rand, x, y, z, facing, depth);
    case SH_W_STAIRS_STRAIGHT: return sh_create_stairs_straight(list, rand, x, y, z, facing, depth);
    case SH_W_STAIRS: return sh_create_stairs(list, rand, x, y, z, facing, depth);
    case SH_W_CROSSING: return sh_create_crossing(list, rand, x, y, z, facing, depth);
    case SH_W_CHEST_CORRIDOR: return sh_create_chest_corridor(list, rand, x, y, z, facing, depth);
    case SH_W_LIBRARY: return sh_create_library(list, rand, x, y, z, facing, depth);
    case SH_W_PORTAL_ROOM: return sh_create_portal_room(list, rand, x, y, z, facing, depth);
    default: return NULL;
    }
}

/* Corridor.findPieceBox; returns 1 and writes *out when a box was found */
static int sh_corridor_find_box(PieceList *list, int x, int y, int z, int facing, SBB *out) {
    SBB b = sbb_component(x, y, z, -1, -1, 0, 5, 5, 4, facing);
    Piece *q = find_intersecting(list, &b);
    if (!q) return 0;
    if (q->bb.y0 == b.y0) {
        for (int i = 3; i >= 1; --i) {
            b = sbb_component(x, y, z, -1, -1, 0, 5, 5, i - 1, facing);
            if (sbb_intersects(&q->bb, &b)) continue;
            *out = sbb_component(x, y, z, -1, -1, 0, 5, 5, i, facing);
            return 1;
        }
    }
    return 0;
}

/* generatePieceFromSmallDoor */
static Piece *sh_piece_from_small_door(ShBuild *bc, JRandom *rand, int x, int y, int z, int facing, int depth) {
    if (!sh_can_add_structure_pieces()) return NULL;
    if (sh_strong_component_type >= 0) {
        Piece *p = sh_find_and_create(sh_strong_component_type, bc->list, rand, x, y, z, facing, depth);
        sh_strong_component_type = -1;
        if (p) return p;
    }
    int n5 = 0;
    while (n5 < 5) {
        ++n5;
        int n6 = gr_int(rand, sh_total_weight);
        for (int i = 0; i < sh_piece_list_count; i++) {
            int idx = sh_piece_list[i];
            if ((n6 -= sh_piece_weights[idx].weight) >= 0) continue;
            if (!sh_can_spawn_more_of_type(idx, depth) || idx == SH_LAST_PLACED(bc->stairs2)) break; /* continue block0 */
            Piece *p = sh_find_and_create(idx, bc->list, rand, x, y, z, facing, depth);
            if (!p) continue;
            ++sh_piece_weights[idx].spawned;
            SH_LAST_PLACED(bc->stairs2) = idx;
            if (!sh_can_spawn_more(idx)) sh_piece_list_remove(idx);
            return p;
        }
    }
    SBB b;
    if (sh_corridor_find_box(bc->list, x, y, z, facing, &b) && b.y0 > 1) {
        Piece *p = sh_piece_new(PK_SH_CORRIDOR, depth, facing, b);
        SH_STEPS(p) = fac_axis_z(facing) ? sbb_zsize(&b) : sbb_xsize(&b);
        return p;
    }
    return NULL;
}

/* generateAndAddPiece */
static Piece *sh_generate_and_add(ShBuild *bc, JRandom *rand, int x, int y, int z, int facing, int depth) {
    if (depth > 50) return NULL;
    if (abs(x - bc->stairs2->bb.x0) > 112 || abs(z - bc->stairs2->bb.z0) > 112) return NULL;
    Piece *p = sh_piece_from_small_door(bc, rand, x, y, z, facing, depth + 1);
    if (p) {
        plist_add(bc->list, p);
        plist_add(&bc->pending, p);
    }
    return p;
}

/* Stronghold.getNextComponentNormal / X / Z */
static void sh_next_normal(ShBuild *bc, Piece *p, JRandom *rand, int n, int n2) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: sh_generate_and_add(bc, rand, b->x0 + n, b->y0 + n2, b->z0 - 1, p->facing, p->depth); break;
    case F_SOUTH: sh_generate_and_add(bc, rand, b->x0 + n, b->y0 + n2, b->z1 + 1, p->facing, p->depth); break;
    case F_WEST: sh_generate_and_add(bc, rand, b->x0 - 1, b->y0 + n2, b->z0 + n, p->facing, p->depth); break;
    case F_EAST: sh_generate_and_add(bc, rand, b->x1 + 1, b->y0 + n2, b->z0 + n, p->facing, p->depth); break;
    default: break;
    }
}
static void sh_next_x(ShBuild *bc, Piece *p, JRandom *rand, int n, int n2) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: case F_SOUTH: sh_generate_and_add(bc, rand, b->x0 - 1, b->y0 + n, b->z0 + n2, F_WEST, p->depth); break;
    case F_WEST: case F_EAST: sh_generate_and_add(bc, rand, b->x0 + n2, b->y0 + n, b->z0 - 1, F_NORTH, p->depth); break;
    default: break;
    }
}
static void sh_next_z(ShBuild *bc, Piece *p, JRandom *rand, int n, int n2) {
    const SBB *b = &p->bb;
    switch (p->facing) {
    case F_NORTH: case F_SOUTH: sh_generate_and_add(bc, rand, b->x1 + 1, b->y0 + n, b->z0 + n2, F_EAST, p->depth); break;
    case F_WEST: case F_EAST: sh_generate_and_add(bc, rand, b->x0 + n2, b->y0 + n, b->z1 + 1, F_SOUTH, p->depth); break;
    default: break;
    }
}

/* buildComponent(stairs2, components, random) */
static void sh_build(ShBuild *bc, Piece *p, JRandom *rand) {
    switch (p->kind) {
    case PK_SH_STAIRS2:
    case PK_SH_STAIRS:
        if (SH_SOURCE(p)) sh_strong_component_type = SH_W_CROSSING;
        sh_next_normal(bc, p, rand, 1, 1);
        break;
    case PK_SH_STRAIGHT:
        sh_next_normal(bc, p, rand, 1, 1);
        if (SH_B1(p)) sh_next_x(bc, p, rand, 1, 2);
        if (SH_B2(p)) sh_next_z(bc, p, rand, 1, 2);
        break;
    case PK_SH_PRISON:
    case PK_SH_STAIRS_STRAIGHT:
    case PK_SH_CHEST_CORRIDOR:
        sh_next_normal(bc, p, rand, 1, 1);
        break;
    case PK_SH_LEFT_TURN:
        if (p->facing == F_NORTH || p->facing == F_EAST) sh_next_x(bc, p, rand, 1, 1);
        else sh_next_z(bc, p, rand, 1, 1);
        break;
    case PK_SH_RIGHT_TURN:
        if (p->facing == F_NORTH || p->facing == F_EAST) sh_next_z(bc, p, rand, 1, 1);
        else sh_next_x(bc, p, rand, 1, 1);
        break;
    case PK_SH_ROOM_CROSSING:
        sh_next_normal(bc, p, rand, 4, 1);
        sh_next_x(bc, p, rand, 1, 4);
        sh_next_z(bc, p, rand, 1, 4);
        break;
    case PK_SH_CROSSING: {
        int n = 3, n2 = 5;
        if (p->facing == F_WEST || p->facing == F_NORTH) {
            n = 8 - n;
            n2 = 8 - n2;
        }
        sh_next_normal(bc, p, rand, 5, 1);
        if (SH_B1(p)) sh_next_x(bc, p, rand, n, 1);
        if (SH_B2(p)) sh_next_x(bc, p, rand, n2, 7);
        if (SH_B3(p)) sh_next_z(bc, p, rand, n, 1);
        if (SH_B4(p)) sh_next_z(bc, p, rand, n2, 7);
        break;
    }
    case PK_SH_PORTAL_ROOM:
        bc->portal_room = 1;
        break;
    default: /* Library, Corridor: StructureComponent.buildComponent no-op */
        break;
    }
}

/* MapGenStronghold.Start constructor */
static Start *sh_start_once(SCtx *c, JRandom *rand, int cx, int cz, int *portal_room) {
    Start *s = start_new(ST_STRONGHOLD, cx, cz);
    sh_prepare_structure_pieces();
    /* Stairs2(0, random, (cx << 4) + 2, (cz << 4) + 2) */
    int bx = (cx << 4) + 2, bz = (cz << 4) + 2;
    int facing = HPLANE[gr_int(rand, 4)];
    Piece *st = sh_piece_new(PK_SH_STAIRS2, 0, facing, sbb(bx, 64, bz, bx + 5 - 1, 74, bz + 5 - 1));
    SH_SOURCE(st) = 1;
    SH_DOOR(st) = SH_DOOR_OPENING;
    plist_add(&s->pieces, st);
    ShBuild bc;
    memset(&bc, 0, sizeof bc);
    bc.list = &s->pieces;
    bc.stairs2 = st;
    sh_build(&bc, st, rand);
    while (bc.pending.count > 0) {
        int n3 = gr_int(rand, bc.pending.count);
        Piece *p = plist_remove_at(&bc.pending, n3);
        sh_build(&bc, p, rand);
    }
    plist_free(&bc.pending, 0);
    start_update_bb(s);
    start_mark_available_height(s, c->g->sea_level, rand, 10);
    *portal_room = bc.portal_room;
    return s;
}

/* MapGenStronghold.getStructureStart */
static Start *stronghold_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    int portal = 0;
    Start *s = sh_start_once(c, rand, cx, cz, &portal);
    while (s->pieces.count == 0 || !portal) {
        start_free(s);
        s = sh_start_once(c, rand, cx, cz, &portal);
    }
    return s;
}

/* ---- addComponentParts ---- */
/* StructureStrongholdPieces.Stones */
static uint16_t sh_stones(void *ctx, JRandom *rand, int x, int y, int z, int edge) {
    (void)ctx; (void)x; (void)y; (void)z;
    if (!edge) return 0;
    float f = gr_float(rand);
    if (f < 0.2f) return LEG(B_STONEBRICK, 2);
    if (f < 0.5f) return LEG(B_STONEBRICK, 1);
    if (f < 0.55f) return LEG(B_MONSTER_EGG, 2);
    return LEG(B_STONEBRICK, 0);
}

#define SH_RFILL(x0, y0, z0, x1, y1, z1, ex) pfill_random(w, p, clip, x0, y0, z0, x1, y1, z1, ex, rand, sh_stones, NULL)
#define SH_FILL(x0, y0, z0, x1, y1, z1, v) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, v, v, 0)
#define SH_SET(v, x, y, z) pset(w, p, v, x, y, z, clip)

/* Stronghold.placeDoor */
static void sh_place_door(W *w, const Piece *p, const SBB *clip, int door, int n, int n2, int n3) {
    const uint16_t brick = LEG(B_STONEBRICK, 0), bars = LEG(B_IRON_BARS, 0);
    switch (door) {
    case SH_DOOR_OPENING:
        pfill(w, p, clip, n, n2, n3, n + 3 - 1, n2 + 3 - 1, n3, 0, 0, 0);
        break;
    case SH_DOOR_WOOD:
        SH_SET(brick, n, n2, n3);
        SH_SET(brick, n, n2 + 1, n3);
        SH_SET(brick, n, n2 + 2, n3);
        SH_SET(brick, n + 1, n2 + 2, n3);
        SH_SET(brick, n + 2, n2 + 2, n3);
        SH_SET(brick, n + 2, n2 + 1, n3);
        SH_SET(brick, n + 2, n2, n3);
        SH_SET(LEG(B_WOODEN_DOOR, 3), n + 1, n2, n3); /* default facing NORTH: rotateY() = EAST -> 3 */
        SH_SET(LEG(B_WOODEN_DOOR, 8), n + 1, n2 + 1, n3);
        break;
    case SH_DOOR_GRATES:
        SH_SET(0, n + 1, n2, n3);
        SH_SET(0, n + 1, n2 + 1, n3);
        SH_SET(bars, n, n2, n3);
        SH_SET(bars, n, n2 + 1, n3);
        SH_SET(bars, n, n2 + 2, n3);
        SH_SET(bars, n + 1, n2 + 2, n3);
        SH_SET(bars, n + 2, n2 + 2, n3);
        SH_SET(bars, n + 2, n2 + 1, n3);
        SH_SET(bars, n + 2, n2, n3);
        break;
    case SH_DOOR_IRON:
        SH_SET(brick, n, n2, n3);
        SH_SET(brick, n, n2 + 1, n3);
        SH_SET(brick, n, n2 + 2, n3);
        SH_SET(brick, n + 1, n2 + 2, n3);
        SH_SET(brick, n + 2, n2 + 2, n3);
        SH_SET(brick, n + 2, n2 + 1, n3);
        SH_SET(brick, n + 2, n2, n3);
        SH_SET(LEG(B_IRON_DOOR, 3), n + 1, n2, n3);
        SH_SET(LEG(B_IRON_DOOR, 8), n + 1, n2 + 1, n3);
        SH_SET(LEG(B_STONE_BUTTON, 4), n + 2, n2 + 1, n3 + 1); /* NORTH */
        SH_SET(LEG(B_STONE_BUTTON, 3), n + 2, n2 + 1, n3 - 1); /* SOUTH */
        break;
    default:
        break;
    }
}

static int stronghold_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    W *w = c->w;
    const uint16_t brick = LEG(B_STONEBRICK, 0), slab = LEG(B_STONE_SLAB, 0), bars = LEG(B_IRON_BARS, 0);
    switch (p->kind) {
    case PK_SH_PORTAL_ROOM: {
        SH_RFILL(0, 0, 0, 10, 7, 15, 0);
        sh_place_door(w, p, clip, SH_DOOR_GRATES, 4, 1, 0);
        int n2 = 6;
        SH_RFILL(1, n2, 1, 1, n2, 14, 0);
        SH_RFILL(9, n2, 1, 9, n2, 14, 0);
        SH_RFILL(2, n2, 1, 8, n2, 2, 0);
        SH_RFILL(2, n2, 14, 8, n2, 14, 0);
        SH_RFILL(1, 1, 1, 2, 1, 4, 0);
        SH_RFILL(8, 1, 1, 9, 1, 4, 0);
        SH_FILL(1, 1, 1, 1, 1, 3, LEG(B_FLOWING_LAVA, 0));
        SH_FILL(9, 1, 1, 9, 1, 3, LEG(B_FLOWING_LAVA, 0));
        SH_RFILL(3, 1, 8, 7, 1, 12, 0);
        SH_FILL(4, 1, 9, 6, 1, 11, LEG(B_FLOWING_LAVA, 0));
        for (int n = 3; n < 14; n += 2) {
            SH_FILL(0, 3, n, 0, 4, n, bars);
            SH_FILL(10, 3, n, 10, 4, n, bars);
        }
        for (int n = 2; n < 9; n += 2) SH_FILL(n, 3, 15, n, 4, 15, bars);
        const uint16_t stairs = LEG(B_STONE_BRICK_STAIRS, 3); /* facing NORTH */
        SH_RFILL(4, 1, 5, 6, 1, 7, 0);
        SH_RFILL(4, 2, 6, 6, 2, 7, 0);
        SH_RFILL(4, 3, 7, 6, 3, 7, 0);
        for (int i = 4; i <= 6; ++i) {
            SH_SET(stairs, i, 1, 4);
            SH_SET(stairs, i, 2, 5);
            SH_SET(stairs, i, 3, 6);
        }
        /* end portal frame meta = horizontal index (S0 W1 N2 E3) | eye 4 */
        const int fn = 2, fs = 0, fe = 3, fw = 1;
        int all = 1;
        int eye[12];
        for (int i = 0; i < 12; ++i) {
            eye[i] = gr_float(rand) > 0.9f;
            all &= eye[i];
        }
#define SH_FRAME(f, i) LEG(B_END_PORTAL_FRAME, (f) | (eye[i] ? 4 : 0))
        SH_SET(SH_FRAME(fn, 0), 4, 3, 8);
        SH_SET(SH_FRAME(fn, 1), 5, 3, 8);
        SH_SET(SH_FRAME(fn, 2), 6, 3, 8);
        SH_SET(SH_FRAME(fs, 3), 4, 3, 12);
        SH_SET(SH_FRAME(fs, 4), 5, 3, 12);
        SH_SET(SH_FRAME(fs, 5), 6, 3, 12);
        SH_SET(SH_FRAME(fe, 6), 3, 3, 9);
        SH_SET(SH_FRAME(fe, 7), 3, 3, 10);
        SH_SET(SH_FRAME(fe, 8), 3, 3, 11);
        SH_SET(SH_FRAME(fw, 9), 7, 3, 9);
        SH_SET(SH_FRAME(fw, 10), 7, 3, 10);
        SH_SET(SH_FRAME(fw, 11), 7, 3, 11);
#undef SH_FRAME
        if (all) {
            const uint16_t portal = LEG(B_END_PORTAL, 0);
            SH_SET(portal, 4, 3, 9);
            SH_SET(portal, 5, 3, 9);
            SH_SET(portal, 6, 3, 9);
            SH_SET(portal, 4, 3, 10);
            SH_SET(portal, 5, 3, 10);
            SH_SET(portal, 6, 3, 10);
            SH_SET(portal, 4, 3, 11);
            SH_SET(portal, 5, 3, 11);
            SH_SET(portal, 6, 3, 11);
        }
        if (!SH_DONE(p)) {
            int wy = py(p, 3), wx = px(p, 5, 6), wz = pz(p, 5, 6);
            if (sbb_inside(clip, wx, wy, wz)) {
                SH_DONE(p) = 1;
                gw_set(w, wx, wy, wz, LEG(B_MOB_SPAWNER, 0), 2);
                gw_set_spawner_entity(w, wx, wy, wz, "minecraft:silverfish");
            }
        }
        return 1;
    }
    case PK_SH_CROSSING:
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 9, 8, 10, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 4, 3, 0);
        if (SH_B1(p)) SH_FILL(0, 3, 1, 0, 5, 3, 0);
        if (SH_B3(p)) SH_FILL(9, 3, 1, 9, 5, 3, 0);
        if (SH_B2(p)) SH_FILL(0, 5, 7, 0, 7, 9, 0);
        if (SH_B4(p)) SH_FILL(9, 5, 7, 9, 7, 9, 0);
        SH_FILL(5, 1, 10, 7, 3, 10, 0);
        SH_RFILL(1, 2, 1, 8, 2, 6, 0);
        SH_RFILL(4, 1, 5, 4, 4, 9, 0);
        SH_RFILL(8, 1, 5, 8, 4, 9, 0);
        SH_RFILL(1, 4, 7, 3, 4, 9, 0);
        SH_RFILL(1, 3, 5, 3, 3, 6, 0);
        SH_FILL(1, 3, 4, 3, 3, 4, slab);
        SH_FILL(1, 4, 6, 3, 4, 6, slab);
        SH_RFILL(5, 1, 7, 7, 1, 8, 0);
        SH_FILL(5, 1, 9, 7, 1, 9, slab);
        SH_FILL(5, 2, 7, 7, 2, 7, slab);
        SH_FILL(4, 5, 7, 4, 5, 9, slab);
        SH_FILL(8, 5, 7, 8, 5, 9, slab);
        SH_FILL(5, 5, 7, 7, 5, 9, LEG(B_DOUBLE_STONE_SLAB, 0));
        SH_SET(LEG(B_TORCH, 3), 6, 5, 6); /* SOUTH */
        return 1;
    case PK_SH_LIBRARY: {
        if (liquid_in_bb(w, p, clip)) return 0;
        int large = SH_B1(p);
        int n2 = large ? 11 : 6;
        const uint16_t planks = LEG(B_PLANKS, 0), shelf = LEG(B_BOOKSHELF, 0), fence = LEG(B_FENCE, 0);
        SH_RFILL(0, 0, 0, 13, n2 - 1, 14, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 4, 1, 0);
        pmaybe_box(w, p, clip, rand, 0.07f, 2, 1, 1, 11, 4, 13, LEG(B_WEB, 0), LEG(B_WEB, 0), 0, 0);
        for (int n = 1; n <= 13; ++n) {
            if ((n - 1) % 4 == 0) {
                SH_FILL(1, 1, n, 1, 4, n, planks);
                SH_FILL(12, 1, n, 12, 4, n, planks);
                SH_SET(LEG(B_TORCH, 1), 2, 3, n);  /* EAST */
                SH_SET(LEG(B_TORCH, 2), 11, 3, n); /* WEST */
                if (!large) continue;
                SH_FILL(1, 6, n, 1, 9, n, planks);
                SH_FILL(12, 6, n, 12, 9, n, planks);
                continue;
            }
            SH_FILL(1, 1, n, 1, 4, n, shelf);
            SH_FILL(12, 1, n, 12, 4, n, shelf);
            if (!large) continue;
            SH_FILL(1, 6, n, 1, 9, n, shelf);
            SH_FILL(12, 6, n, 12, 9, n, shelf);
        }
        for (int n = 3; n < 12; n += 2) {
            SH_FILL(3, 1, n, 4, 3, n, shelf);
            SH_FILL(6, 1, n, 7, 3, n, shelf);
            SH_FILL(9, 1, n, 10, 3, n, shelf);
        }
        if (large) {
            SH_FILL(1, 5, 1, 3, 5, 13, planks);
            SH_FILL(10, 5, 1, 12, 5, 13, planks);
            SH_FILL(4, 5, 1, 9, 5, 2, planks);
            SH_FILL(4, 5, 12, 9, 5, 13, planks);
            SH_SET(planks, 9, 5, 11);
            SH_SET(planks, 8, 5, 11);
            SH_SET(planks, 9, 5, 10);
            SH_FILL(3, 6, 2, 3, 6, 12, fence);
            SH_FILL(10, 6, 2, 10, 6, 10, fence);
            SH_FILL(4, 6, 2, 9, 6, 2, fence);
            SH_FILL(4, 6, 12, 8, 6, 12, fence);
            SH_SET(fence, 9, 6, 11);
            SH_SET(fence, 8, 6, 11);
            SH_SET(fence, 9, 6, 10);
            const uint16_t ladder = LEG(B_LADDER, 3); /* SOUTH */
            for (int y = 1; y <= 7; y++) SH_SET(ladder, 10, y, 13);
            SH_SET(fence, 6, 9, 7);
            SH_SET(fence, 7, 9, 7);
            SH_SET(fence, 6, 8, 7);
            SH_SET(fence, 7, 8, 7);
            SH_SET(fence, 6, 7, 7);
            SH_SET(fence, 7, 7, 7);
            SH_SET(fence, 5, 7, 7);
            SH_SET(fence, 8, 7, 7);
            SH_SET(fence, 6, 7, 6);
            SH_SET(fence, 6, 7, 8);
            SH_SET(fence, 7, 7, 6);
            SH_SET(fence, 7, 7, 8);
            const uint16_t torch = LEG(B_TORCH, 5); /* UP */
            SH_SET(torch, 5, 8, 7);
            SH_SET(torch, 8, 8, 7);
            SH_SET(torch, 6, 8, 6);
            SH_SET(torch, 6, 8, 8);
            SH_SET(torch, 7, 8, 6);
            SH_SET(torch, 7, 8, 8);
        }
        pchest(w, p, clip, rand, 3, 3, 5, "minecraft:chests/stronghold_library");
        if (large) {
            SH_SET(0, 12, 9, 1);
            pchest(w, p, clip, rand, 12, 8, 1, "minecraft:chests/stronghold_library");
        }
        return 1;
    }
    case PK_SH_PRISON:
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 8, 4, 10, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 1, 0);
        SH_FILL(1, 1, 10, 3, 3, 10, 0);
        SH_RFILL(4, 1, 1, 4, 3, 1, 0);
        SH_RFILL(4, 1, 3, 4, 3, 3, 0);
        SH_RFILL(4, 1, 7, 4, 3, 7, 0);
        SH_RFILL(4, 1, 9, 4, 3, 9, 0);
        SH_FILL(4, 1, 4, 4, 3, 6, bars);
        SH_FILL(5, 1, 5, 7, 3, 5, bars);
        SH_SET(bars, 4, 3, 2);
        SH_SET(bars, 4, 3, 8);
        /* iron door facing WEST: lower meta WEST.rotateY() = NORTH -> 2; upper hinge left -> 8 */
        SH_SET(LEG(B_IRON_DOOR, 2), 4, 1, 2);
        SH_SET(LEG(B_IRON_DOOR, 8), 4, 2, 2);
        SH_SET(LEG(B_IRON_DOOR, 2), 4, 1, 8);
        SH_SET(LEG(B_IRON_DOOR, 8), 4, 2, 8);
        return 1;
    case PK_SH_ROOM_CROSSING:
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 10, 6, 10, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 4, 1, 0);
        SH_FILL(4, 1, 10, 6, 3, 10, 0);
        SH_FILL(0, 1, 4, 0, 3, 6, 0);
        SH_FILL(10, 1, 4, 10, 3, 6, 0);
        switch (SH_ROOM_TYPE(p)) {
        case 0:
            SH_SET(brick, 5, 1, 5);
            SH_SET(brick, 5, 2, 5);
            SH_SET(brick, 5, 3, 5);
            SH_SET(LEG(B_TORCH, 2), 4, 3, 5); /* WEST */
            SH_SET(LEG(B_TORCH, 1), 6, 3, 5); /* EAST */
            SH_SET(LEG(B_TORCH, 3), 5, 3, 4); /* SOUTH */
            SH_SET(LEG(B_TORCH, 4), 5, 3, 6); /* NORTH */
            SH_SET(slab, 4, 1, 4);
            SH_SET(slab, 4, 1, 5);
            SH_SET(slab, 4, 1, 6);
            SH_SET(slab, 6, 1, 4);
            SH_SET(slab, 6, 1, 5);
            SH_SET(slab, 6, 1, 6);
            SH_SET(slab, 5, 1, 4);
            SH_SET(slab, 5, 1, 6);
            break;
        case 1:
            for (int i = 0; i < 5; ++i) {
                SH_SET(brick, 3, 1, 3 + i);
                SH_SET(brick, 7, 1, 3 + i);
                SH_SET(brick, 3 + i, 1, 3);
                SH_SET(brick, 3 + i, 1, 7);
            }
            SH_SET(brick, 5, 1, 5);
            SH_SET(brick, 5, 2, 5);
            SH_SET(brick, 5, 3, 5);
            SH_SET(LEG(B_FLOWING_WATER, 0), 5, 4, 5);
            break;
        case 2: {
            const uint16_t cobble = LEG(B_COBBLESTONE, 0), planks = LEG(B_PLANKS, 0);
            for (int n = 1; n <= 9; ++n) {
                SH_SET(cobble, 1, 3, n);
                SH_SET(cobble, 9, 3, n);
            }
            for (int n = 1; n <= 9; ++n) {
                SH_SET(cobble, n, 3, 1);
                SH_SET(cobble, n, 3, 9);
            }
            SH_SET(cobble, 5, 1, 4);
            SH_SET(cobble, 5, 1, 6);
            SH_SET(cobble, 5, 3, 4);
            SH_SET(cobble, 5, 3, 6);
            SH_SET(cobble, 4, 1, 5);
            SH_SET(cobble, 6, 1, 5);
            SH_SET(cobble, 4, 3, 5);
            SH_SET(cobble, 6, 3, 5);
            for (int n = 1; n <= 3; ++n) {
                SH_SET(cobble, 4, n, 4);
                SH_SET(cobble, 6, n, 4);
                SH_SET(cobble, 4, n, 6);
                SH_SET(cobble, 6, n, 6);
            }
            SH_SET(LEG(B_TORCH, 5), 5, 3, 5); /* default: UP */
            for (int n = 2; n <= 8; ++n) {
                SH_SET(planks, 2, 3, n);
                SH_SET(planks, 3, 3, n);
                if (n <= 3 || n >= 7) {
                    SH_SET(planks, 4, 3, n);
                    SH_SET(planks, 5, 3, n);
                    SH_SET(planks, 6, 3, n);
                }
                SH_SET(planks, 7, 3, n);
                SH_SET(planks, 8, 3, n);
            }
            const uint16_t ladder = LEG(B_LADDER, 4); /* WEST */
            SH_SET(ladder, 9, 1, 3);
            SH_SET(ladder, 9, 2, 3);
            SH_SET(ladder, 9, 3, 3);
            pchest(w, p, clip, rand, 3, 4, 8, "minecraft:chests/stronghold_crossing");
            break;
        }
        default:
            break;
        }
        return 1;
    case PK_SH_RIGHT_TURN:
    case PK_SH_LEFT_TURN: {
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 4, 4, 4, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 1, 0);
        int ne = p->facing == F_NORTH || p->facing == F_EAST;
        if (p->kind == PK_SH_RIGHT_TURN) ne = !ne;
        if (ne) SH_FILL(0, 1, 1, 0, 3, 3, 0);
        else SH_FILL(4, 1, 1, 4, 3, 3, 0);
        return 1;
    }
    case PK_SH_STAIRS_STRAIGHT: {
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 4, 10, 7, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 7, 0);
        sh_place_door(w, p, clip, SH_DOOR_OPENING, 1, 1, 7);
        const uint16_t stairs = LEG(B_STONE_STAIRS, 2); /* SOUTH */
        for (int i = 0; i < 6; ++i) {
            SH_SET(stairs, 1, 6 - i, 1 + i);
            SH_SET(stairs, 2, 6 - i, 1 + i);
            SH_SET(stairs, 3, 6 - i, 1 + i);
            if (i >= 5) continue;
            SH_SET(brick, 1, 5 - i, 1 + i);
            SH_SET(brick, 2, 5 - i, 1 + i);
            SH_SET(brick, 3, 5 - i, 1 + i);
        }
        return 1;
    }
    case PK_SH_CHEST_CORRIDOR: {
        if (liquid_in_bb(w, p, clip)) return 0;
        const uint16_t sbslab = LEG(B_STONE_SLAB, 5); /* SMOOTHBRICK */
        SH_RFILL(0, 0, 0, 4, 4, 6, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 1, 0);
        sh_place_door(w, p, clip, SH_DOOR_OPENING, 1, 1, 6);
        SH_FILL(3, 1, 2, 3, 1, 4, brick);
        SH_SET(sbslab, 3, 1, 1);
        SH_SET(sbslab, 3, 1, 5);
        SH_SET(sbslab, 3, 2, 2);
        SH_SET(sbslab, 3, 2, 4);
        for (int i = 2; i <= 4; ++i) SH_SET(sbslab, 2, 1, i);
        if (!SH_DONE(p) && sbb_inside(clip, px(p, 3, 3), py(p, 2), pz(p, 3, 3))) {
            SH_DONE(p) = 1;
            pchest(w, p, clip, rand, 3, 2, 3, "minecraft:chests/stronghold_corridor");
        }
        return 1;
    }
    case PK_SH_STRAIGHT:
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 4, 4, 6, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 1, 0);
        sh_place_door(w, p, clip, SH_DOOR_OPENING, 1, 1, 6);
        prandom_place(w, p, clip, rand, 0.1f, 1, 2, 1, LEG(B_TORCH, 1)); /* EAST */
        prandom_place(w, p, clip, rand, 0.1f, 3, 2, 1, LEG(B_TORCH, 2)); /* WEST */
        prandom_place(w, p, clip, rand, 0.1f, 1, 2, 5, LEG(B_TORCH, 1));
        prandom_place(w, p, clip, rand, 0.1f, 3, 2, 5, LEG(B_TORCH, 2));
        if (SH_B1(p)) SH_FILL(0, 1, 2, 0, 3, 4, 0);
        if (SH_B2(p)) SH_FILL(4, 1, 2, 4, 3, 4, 0);
        return 1;
    case PK_SH_STAIRS2:
    case PK_SH_STAIRS:
        if (liquid_in_bb(w, p, clip)) return 0;
        SH_RFILL(0, 0, 0, 4, 10, 4, 1);
        sh_place_door(w, p, clip, SH_DOOR(p), 1, 7, 0);
        sh_place_door(w, p, clip, SH_DOOR_OPENING, 1, 1, 4);
        SH_SET(brick, 2, 6, 1);
        SH_SET(brick, 1, 5, 1);
        SH_SET(slab, 1, 6, 1);
        SH_SET(brick, 1, 5, 2);
        SH_SET(brick, 1, 4, 3);
        SH_SET(slab, 1, 5, 3);
        SH_SET(brick, 2, 4, 3);
        SH_SET(brick, 3, 3, 3);
        SH_SET(slab, 3, 4, 3);
        SH_SET(brick, 3, 3, 2);
        SH_SET(brick, 3, 2, 1);
        SH_SET(slab, 3, 3, 1);
        SH_SET(brick, 2, 2, 1);
        SH_SET(brick, 1, 1, 1);
        SH_SET(slab, 1, 2, 1);
        SH_SET(brick, 1, 1, 2);
        SH_SET(slab, 1, 1, 3);
        return 1;
    case PK_SH_CORRIDOR:
        if (liquid_in_bb(w, p, clip)) return 0;
        for (int i = 0; i < SH_STEPS(p); ++i) {
            SH_SET(brick, 0, 0, i);
            SH_SET(brick, 1, 0, i);
            SH_SET(brick, 2, 0, i);
            SH_SET(brick, 3, 0, i);
            SH_SET(brick, 4, 0, i);
            for (int j = 1; j <= 3; ++j) {
                SH_SET(brick, 0, j, i);
                SH_SET(0, 1, j, i);
                SH_SET(0, 2, j, i);
                SH_SET(0, 3, j, i);
                SH_SET(brick, 4, j, i);
            }
            SH_SET(brick, 0, 4, i);
            SH_SET(brick, 1, 4, i);
            SH_SET(brick, 2, 4, i);
            SH_SET(brick, 3, 4, i);
            SH_SET(brick, 4, 4, i);
        }
        return 1;
    default:
        return 1;
    }
}
#undef SH_RFILL
#undef SH_FILL
#undef SH_SET

#define HAVE_VILLAGE
/* ================================================================== villages (MapGenVillage.Start, StructureVillagePieces) */
enum {
    PK_VIL_START = 300,  /* StructureVillagePieces.Start (extends Well) */
    PK_VIL_PATH = 301,   /* Path (the only Road) */
    PK_VIL_TORCH = 302,
    PK_VIL_HOUSE4 = 303, /* House4Garden */
    PK_VIL_CHURCH = 304,
    PK_VIL_HOUSE1 = 305,
    PK_VIL_WOODHUT = 306,
    PK_VIL_HALL = 307,
    PK_VIL_FIELD1 = 308,
    PK_VIL_FIELD2 = 309,
    PK_VIL_HOUSE2 = 310,
    PK_VIL_HOUSE3 = 311
};
/* Village fields */
#define VIL_GROUND(p) ((p)->v[0])   /* averageGroundLvl */
#define VIL_TYPE(p) ((p)->v[1])     /* structureType: 0 plains, 1 desert, 2 savanna, 3 taiga */
#define VIL_ZOMBIE(p) ((p)->v[2])   /* isZombieInfested */
/* per-kind fields: v[4..] */
#define VIL_LENGTH(p) ((p)->v[4])   /* Path.length */
#define VIL_TALL(p) ((p)->v[4])     /* WoodHut.isTallHouse */
#define VIL_TABLE(p) ((p)->v[5])    /* WoodHut.tablePosition */
#define VIL_TERRACE(p) ((p)->v[4])  /* House4Garden.isRoofAccessible */
#define VIL_CHEST(p) ((p)->v[4])    /* House2.hasMadeChest */
#define VIL_CROP(p, i) ((p)->v[4 + (i)]) /* Field1/Field2 cropTypeA..D (block ids) */

#define VIL_B_BEETROOTS 207

typedef struct {
    int kind, weight, spawned, limit;
} VilWeight;

typedef struct {
    Piece *start;
    int terrain;                    /* Start.terrainType */
    VilWeight store[9];
    VilWeight *list[9];             /* structureVillageWeightedPieceList */
    int nlist;
    VilWeight *last;                /* lastPlaced */
    PieceList roads, houses;        /* pendingRoads / pendingHouses */
} VilCtx;

/* MathHelper.getInt(Random, min, max) */
static int vil_get_int(JRandom *rand, int lo, int hi) {
    if (lo >= hi) return lo;
    return gr_int(rand, hi - lo + 1) + lo;
}

static int vil_can_spawn_more(const VilWeight *pw) { return pw->limit == 0 || pw->spawned < pw->limit; }

/* Village(Start, componentType) + setCoordBaseMode + boundingBox */
static Piece *vil_piece_new(const VilCtx *vc, int kind, int depth, int facing, SBB bb) {
    Piece *p = piece_new(kind, depth);
    VIL_GROUND(p) = -1;
    if (vc && vc->start) {
        VIL_TYPE(p) = VIL_TYPE(vc->start);
        VIL_ZOMBIE(p) = VIL_ZOMBIE(vc->start);
    }
    piece_set_facing(p, facing);
    p->bb = bb;
    return p;
}

/* Field1/Field2.getRandomCropType */
static int vil_random_crop(JRandom *rand) {
    switch (gr_int(rand, 10)) {
    case 0: case 1: return B_CARROTS;
    case 2: case 3: return B_POTATOES;
    case 4: return VIL_B_BEETROOTS;
    default: return B_WHEAT;
    }
}
static int vil_crop_max_age(int id) { return id == VIL_B_BEETROOTS ? 3 : 7; }

/* <Piece>.createPiece */
static Piece *vil_create_piece(VilCtx *vc, int kind, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    int sx, sy, sz, deeper = 1;
    switch (kind) {
    case PK_VIL_HOUSE4: sx = 5; sy = 6; sz = 5; deeper = 0; break;
    case PK_VIL_CHURCH: sx = 5; sy = 12; sz = 9; break;
    case PK_VIL_HOUSE1: sx = 9; sy = 9; sz = 6; break;
    case PK_VIL_WOODHUT: sx = 4; sy = 6; sz = 5; break;
    case PK_VIL_HALL: sx = 9; sy = 7; sz = 11; break;
    case PK_VIL_FIELD1: sx = 13; sy = 4; sz = 9; break;
    case PK_VIL_FIELD2: sx = 7; sy = 4; sz = 9; break;
    case PK_VIL_HOUSE2: sx = 10; sy = 6; sz = 7; break;
    case PK_VIL_HOUSE3: sx = 9; sy = 7; sz = 12; break;
    default: return NULL;
    }
    SBB b = sbb_component(x, y, z, 0, 0, 0, sx, sy, sz, facing);
    if (deeper && !(b.y0 > 10)) return NULL; /* canVillageGoDeeper */
    if (find_intersecting(list, &b)) return NULL;
    Piece *p = vil_piece_new(vc, kind, depth, facing, b);
    switch (kind) {
    case PK_VIL_HOUSE4:
        VIL_TERRACE(p) = gr_bool(rand);
        break;
    case PK_VIL_WOODHUT:
        VIL_TALL(p) = gr_bool(rand);
        VIL_TABLE(p) = gr_int(rand, 3);
        break;
    case PK_VIL_FIELD1:
        for (int i = 0; i < 4; i++) VIL_CROP(p, i) = vil_random_crop(rand);
        break;
    case PK_VIL_FIELD2:
        for (int i = 0; i < 2; i++) VIL_CROP(p, i) = vil_random_crop(rand);
        break;
    default:
        break;
    }
    return p;
}

/* StructureVillagePieces.generateComponent */
static Piece *vil_generate_component(VilCtx *vc, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    /* updatePieceWeight */
    int total = 0, any = 0;
    for (int i = 0; i < vc->nlist; i++) {
        const VilWeight *pw = vc->list[i];
        if (pw->limit > 0 && pw->spawned < pw->limit) any = 1;
        total += pw->weight;
    }
    int n5 = any ? total : -1;
    if (n5 <= 0) return NULL;
    int tries = 0;
    while (tries < 5) {
        ++tries;
        int n7 = gr_int(rand, n5);
        for (int i = 0; i < vc->nlist; i++) {
            VilWeight *pw = vc->list[i];
            if ((n7 -= pw->weight) >= 0) continue;
            if (!vil_can_spawn_more(pw) || (pw == vc->last && vc->nlist > 1)) break; /* continue block0 */
            Piece *v = vil_create_piece(vc, pw->kind, list, rand, x, y, z, facing, depth);
            if (!v) continue;
            ++pw->spawned;
            vc->last = pw;
            if (!vil_can_spawn_more(pw)) {
                memmove(vc->list + i, vc->list + i + 1, sizeof(VilWeight *) * (size_t)(vc->nlist - i - 1));
                vc->nlist--;
            }
            return v;
        }
    }
    /* Torch.findPieceBox */
    SBB b = sbb_component(x, y, z, 0, 0, 0, 3, 4, 2, facing);
    if (find_intersecting(list, &b)) return NULL;
    return vil_piece_new(vc, PK_VIL_TORCH, depth, facing, b);
}

/* StructureVillagePieces.generateAndAddComponent */
static Piece *vil_add_component(VilCtx *vc, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    if (depth > 50) return NULL;
    if (abs(x - vc->start->bb.x0) > 112 || abs(z - vc->start->bb.z0) > 112) return NULL;
    Piece *v = vil_generate_component(vc, list, rand, x, y, z, facing, depth + 1);
    if (v) {
        plist_add(list, v);
        plist_add(&vc->houses, v);
    }
    return v;
}

/* StructureVillagePieces.generateAndAddRoadPiece */
static Piece *vil_add_road(VilCtx *vc, PieceList *list, JRandom *rand, int x, int y, int z, int facing, int depth) {
    if (depth > 3 + vc->terrain) return NULL;
    if (abs(x - vc->start->bb.x0) > 112 || abs(z - vc->start->bb.z0) > 112) return NULL;
    /* Path.findPieceBox */
    int found = 0;
    SBB b = sbb_empty();
    for (int i = 7 * vil_get_int(rand, 3, 5); i >= 7; i -= 7) {
        b = sbb_component(x, y, z, 0, 0, 0, 3, 3, i, facing);
        if (find_intersecting(list, &b)) continue;
        found = 1;
        break;
    }
    if (found && b.y0 > 10) {
        Piece *p = vil_piece_new(vc, PK_VIL_PATH, depth, facing, b);
        int xs = sbb_xsize(&b), zs = sbb_zsize(&b);
        VIL_LENGTH(p) = xs > zs ? xs : zs;
        plist_add(list, p);
        plist_add(&vc->roads, p);
        return p;
    }
    return NULL;
}

/* Village.getNextComponentNN / getNextComponentPP */
static Piece *vil_next_nn(VilCtx *vc, Piece *p, PieceList *list, JRandom *rand, int n, int n2) {
    switch (p->facing) {
    case F_NONE: return NULL;
    case F_WEST: case F_EAST:
        return vil_add_component(vc, list, rand, p->bb.x0 + n2, p->bb.y0 + n, p->bb.z0 - 1, F_NORTH, p->depth);
    default:
        return vil_add_component(vc, list, rand, p->bb.x0 - 1, p->bb.y0 + n, p->bb.z0 + n2, F_WEST, p->depth);
    }
}
static Piece *vil_next_pp(VilCtx *vc, Piece *p, PieceList *list, JRandom *rand, int n, int n2) {
    switch (p->facing) {
    case F_NONE: return NULL;
    case F_WEST: case F_EAST:
        return vil_add_component(vc, list, rand, p->bb.x0 + n2, p->bb.y0 + n, p->bb.z1 + 1, F_SOUTH, p->depth);
    default:
        return vil_add_component(vc, list, rand, p->bb.x1 + 1, p->bb.y0 + n, p->bb.z0 + n2, F_EAST, p->depth);
    }
}

/* buildComponent */
static void vil_build(VilCtx *vc, Piece *p, PieceList *list, JRandom *rand) {
    switch (p->kind) {
    case PK_VIL_START: /* Well.buildComponent */
        vil_add_road(vc, list, rand, p->bb.x0 - 1, p->bb.y1 - 4, p->bb.z0 + 1, F_WEST, p->depth);
        vil_add_road(vc, list, rand, p->bb.x1 + 1, p->bb.y1 - 4, p->bb.z0 + 1, F_EAST, p->depth);
        vil_add_road(vc, list, rand, p->bb.x0 + 1, p->bb.y1 - 4, p->bb.z0 - 1, F_NORTH, p->depth);
        vil_add_road(vc, list, rand, p->bb.x0 + 1, p->bb.y1 - 4, p->bb.z1 + 1, F_SOUTH, p->depth);
        break;
    case PK_VIL_PATH: {
        int bl = 0, n;
        for (n = gr_int(rand, 5); n < VIL_LENGTH(p) - 8; n += 2 + gr_int(rand, 5)) {
            Piece *o = vil_next_nn(vc, p, list, rand, 0, n);
            if (!o) continue;
            int xs = sbb_xsize(&o->bb), zs = sbb_zsize(&o->bb);
            n += xs > zs ? xs : zs;
            bl = 1;
        }
        for (n = gr_int(rand, 5); n < VIL_LENGTH(p) - 8; n += 2 + gr_int(rand, 5)) {
            Piece *o = vil_next_pp(vc, p, list, rand, 0, n);
            if (!o) continue;
            int xs = sbb_xsize(&o->bb), zs = sbb_zsize(&o->bb);
            n += xs > zs ? xs : zs;
            bl = 1;
        }
        int f = p->facing;
        if (bl && gr_int(rand, 3) > 0 && f != F_NONE) {
            switch (f) {
            case F_SOUTH: vil_add_road(vc, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z1 - 2, F_WEST, p->depth); break;
            case F_WEST: vil_add_road(vc, list, rand, p->bb.x0, p->bb.y0, p->bb.z0 - 1, F_NORTH, p->depth); break;
            case F_EAST: vil_add_road(vc, list, rand, p->bb.x1 - 2, p->bb.y0, p->bb.z0 - 1, F_NORTH, p->depth); break;
            default: vil_add_road(vc, list, rand, p->bb.x0 - 1, p->bb.y0, p->bb.z0, F_WEST, p->depth); break;
            }
        }
        if (bl && gr_int(rand, 3) > 0 && f != F_NONE) {
            switch (f) {
            case F_SOUTH: vil_add_road(vc, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z1 - 2, F_EAST, p->depth); break;
            case F_WEST: vil_add_road(vc, list, rand, p->bb.x0, p->bb.y0, p->bb.z1 + 1, F_SOUTH, p->depth); break;
            case F_EAST: vil_add_road(vc, list, rand, p->bb.x1 - 2, p->bb.y0, p->bb.z1 + 1, F_SOUTH, p->depth); break;
            default: vil_add_road(vc, list, rand, p->bb.x1 + 1, p->bb.y0, p->bb.z0, F_EAST, p->depth); break;
            }
        }
        break;
    }
    default: /* StructureComponent.buildComponent: nothing */
        break;
    }
}

/* MapGenVillage.Start(world, rand, cx, cz, size) */
static Start *village_create_start(SCtx *c, JRandom *rand, int cx, int cz, int size) {
    Start *s = start_new(ST_VILLAGE, cx, cz);
    VilCtx vc;
    memset(&vc, 0, sizeof vc);
    vc.terrain = size;
    /* getStructureVillageWeightedPieceList */
    {
        static const int kinds[9] = {PK_VIL_HOUSE4, PK_VIL_CHURCH, PK_VIL_HOUSE1, PK_VIL_WOODHUT, PK_VIL_HALL,
                                     PK_VIL_FIELD1, PK_VIL_FIELD2, PK_VIL_HOUSE2, PK_VIL_HOUSE3};
        static const int weights[9] = {4, 20, 20, 3, 15, 3, 3, 15, 8};
        int lo[9] = {2 + size, 0 + size, 0 + size, 2 + size, 0 + size, 1 + size, 2 + size, 0, 0 + size};
        int hi[9] = {4 + size * 2, 1 + size, 2 + size, 5 + size * 3, 2 + size, 4 + size, 4 + size * 2, 1 + size, 3 + size * 2};
        for (int i = 0; i < 9; i++) {
            vc.store[i].kind = kinds[i];
            vc.store[i].weight = weights[i];
            vc.store[i].spawned = 0;
            vc.store[i].limit = vil_get_int(rand, lo[i], hi[i]);
        }
        for (int i = 0; i < 9; i++)
            if (vc.store[i].limit != 0) vc.list[vc.nlist++] = &vc.store[i];
    }
    /* StructureVillagePieces.Start: Well(null, 0, rand, x, z) then biome type and zombie flag */
    int bx = (cx << 4) + 2, bz = (cz << 4) + 2;
    int fi = gr_int(rand, 4);
    Piece *st = vil_piece_new(NULL, PK_VIL_START, 0, HPLANE[fi], sbb(bx, 64, bz, bx + 6 - 1, 78, bz + 6 - 1));
    {
        int biome = gen_provider_biome(c->g, bx, bz);
        int type = 0;
        if (biome_valid(biome)) {
            BiomeClass cls = gen_biomes[biome].cls;
            if (cls == BC_DESERT) type = 1;
            else if (cls == BC_SAVANNA || cls == BC_SAVANNA_MUTATED) type = 2;
            else if (cls == BC_TAIGA) type = 3;
        }
        VIL_TYPE(st) = type;
    }
    VIL_ZOMBIE(st) = gr_int(rand, 50) == 0;
    vc.start = st;
    plist_add(&s->pieces, st);
    vil_build(&vc, st, &s->pieces, rand);
    while (vc.roads.count > 0 || vc.houses.count > 0) {
        if (vc.roads.count == 0) {
            int n4 = gr_int(rand, vc.houses.count);
            Piece *o = plist_remove_at(&vc.houses, n4);
            vil_build(&vc, o, &s->pieces, rand);
            continue;
        }
        int n4 = gr_int(rand, vc.roads.count);
        Piece *o = plist_remove_at(&vc.roads, n4);
        vil_build(&vc, o, &s->pieces, rand);
    }
    start_update_bb(s);
    int n = 0;
    for (int i = 0; i < s->pieces.count; i++)
        if (s->pieces.items[i]->kind != PK_VIL_PATH) ++n;
    s->sizeable = n > 2;
    plist_free(&vc.roads, 0);
    plist_free(&vc.houses, 0);
    return s;
}

/* ---------------------------------------------------------------- addComponentParts helpers */
/* Village.getBiomeSpecificBlockState */
static uint16_t vil_bs(const Piece *p, uint16_t v) {
    int id = LEG_ID(v), m = LEG_META(v);
    switch (VIL_TYPE(p)) {
    case 1:
        if (id == B_LOG || id == B_LOG2) return LEG(B_SANDSTONE, 0);
        if (id == B_COBBLESTONE) return LEG(B_SANDSTONE, 0);
        if (id == B_PLANKS) return LEG(B_SANDSTONE, 2);
        if (id == B_OAK_STAIRS) return LEG(B_SANDSTONE_STAIRS, m & 3);
        if (id == B_STONE_STAIRS) return LEG(B_SANDSTONE_STAIRS, m & 3);
        if (id == B_GRAVEL) return LEG(B_SANDSTONE, 0);
        break;
    case 3:
        if (id == B_LOG || id == B_LOG2) return LEG(B_LOG, 1 | (m & 12));
        if (id == B_PLANKS) return LEG(B_PLANKS, 1);
        if (id == B_OAK_STAIRS) return LEG(B_SPRUCE_STAIRS, m & 3);
        if (id == B_FENCE) return LEG(B_SPRUCE_FENCE, 0);
        break;
    case 2:
        if (id == B_LOG || id == B_LOG2) return LEG(B_LOG2, 0 | (m & 12));
        if (id == B_PLANKS) return LEG(B_PLANKS, 4);
        if (id == B_OAK_STAIRS) return LEG(B_ACACIA_STAIRS, m & 3);
        if (id == B_COBBLESTONE) return LEG(B_LOG2, 0);
        if (id == B_FENCE) return LEG(B_ACACIA_FENCE, 0);
        break;
    default:
        break;
    }
    return v;
}

/* Village.getAverageGroundLevel */
static int vil_average_ground(SCtx *c, const Piece *p, const SBB *clip) {
    int n = 0, n2 = 0;
    int avg = c->g->world_type == WT_FLAT ? 4 : c->g->sea_level + 1; /* WorldProvider.getAverageGroundLevel */
    for (int z = p->bb.z0; z <= p->bb.z1; ++z)
        for (int x = p->bb.x0; x <= p->bb.x1; ++x) {
            if (!sbb_inside(clip, x, 64, z)) continue;
            int t = gw_top_solid_or_liquid(c->w, x, z);
            n += t > avg - 1 ? t : avg - 1;
            ++n2;
        }
    if (n2 == 0) return -1;
    return n / n2;
}

/* common prelude; returns 0 when addComponentParts returns true early */
static int vil_ground(SCtx *c, Piece *p, const SBB *clip, int dy) {
    if (VIL_GROUND(p) < 0) {
        VIL_GROUND(p) = vil_average_ground(c, p, clip);
        if (VIL_GROUND(p) < 0) return 0;
        sbb_offset(&p->bb, 0, VIL_GROUND(p) - p->bb.y1 + dy, 0);
    }
    return 1;
}

static void vil_torch(W *w, const Piece *p, const SBB *clip, int facing, int x, int y, int z) {
    if (!VIL_ZOMBIE(p)) pset(w, p, LEG(B_TORCH, torch_meta_of(facing)), x, y, z, clip);
}
static void vil_door(W *w, const Piece *p, const SBB *clip, int x, int y, int z) {
    if (VIL_ZOMBIE(p)) return;
    int id = VIL_TYPE(p) == 2 ? B_ACACIA_DOOR : VIL_TYPE(p) == 3 ? B_SPRUCE_DOOR : B_WOODEN_DOOR;
    pdoor(w, p, clip, x, y, z, F_NORTH, id);
}
/* Village.replaceAirAndLiquidDownwards (applies the biome state) */
static void vil_down(W *w, const Piece *p, uint16_t v, int x, int y, int z, const SBB *clip) {
    preplace_down(w, p, vil_bs(p, v), x, y, z, clip);
}
static int vil_is_air(uint16_t v) { return gen_material(LEG_ID(v)) == M_AIR; }
/* the "front step" block shared by most houses */
static void vil_step(W *w, const Piece *p, const SBB *clip, int x, uint16_t stairs) {
    if (vil_is_air(pget(w, p, x, 0, -1, clip)) && !vil_is_air(pget(w, p, x, -1, -1, clip))) {
        pset(w, p, stairs, x, 0, -1, clip);
        if (LEG_ID(pget(w, p, x, -1, -1, clip)) == B_GRASS_PATH) pset(w, p, LEG(B_GRASS, 0), x, -1, -1, clip);
    }
}

#define VIL_VCOUNT(p) ((p)->v[30])  /* Village.villagersSpawned ("VCount") */
enum { VIL_PROF_DEFAULT = -1, VIL_PROF_HALL = -2 };
/* Village.spawnVillagers(bb, x, y, z, count) + chooseProfession: prof is the piece's fixed profession
 * (House2 3, House1 1, Church 2), VIL_PROF_HALL (butcher for the first, then random) or VIL_PROF_DEFAULT.
 * Uses world.rand only, never the populate Random. */
static void vil_spawn_villagers(SCtx *c, Piece *p, const SBB *clip, int x, int y, int z, int count, int prof) {
    W *w = c->w;
    for (int i = VIL_VCOUNT(p); i < count; ++i) {
        int wx = px(p, x + i, z), wy = py(p, y), wz = pz(p, x + i, z);
        if (!sbb_inside(clip, wx, wy, wz)) break;
        ++VIL_VCOUNT(p);
        int base = VIL_ZOMBIE(p) ? 0 : jr_next_int_n(&w->rand, 6); /* world.rand.nextInt(6) for EntityVillager */
        int chosen = prof >= 0 ? prof : prof == VIL_PROF_HALL && i == 0 ? 4 : base;
        gw_spawn_structure_mob(w, VIL_ZOMBIE(p) ? "zombie_villager" : "villager", (double)wx + 0.5, (double)wy, (double)wz + 0.5, chosen);
    }
}

#define VIL_F(x0, y0, z0, x1, y1, z1, v) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, v, v, 0)
#define VIL_S(v, x, y, z) pset(w, p, v, x, y, z, clip)
#define VIL_AIR 0
#define VIL_PANE LEG(B_GLASS_PANE, 0)
#define VIL_PLATE LEG(B_WOODEN_PRESSURE_PLATE, 0)
#define VIL_STAIRS(id, f) LEG(id, stairs_meta_of(f))

static int vil_parts_path(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    uint16_t path = vil_bs(p, LEG(B_GRASS_PATH, 0));
    uint16_t planks = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t gravel = vil_bs(p, LEG(B_GRAVEL, 0));
    uint16_t cobble = vil_bs(p, LEG(B_COBBLESTONE, 0));
    int sea = c->g->sea_level;
    for (int x = p->bb.x0; x <= p->bb.x1; ++x) {
        for (int z = p->bb.z0; z <= p->bb.z1; ++z) {
            if (!sbb_inside(clip, x, 64, z)) continue;
            int y = gw_top_solid_or_liquid(w, x, z) - 1;
            if (y < sea) y = sea - 1;
            while (y >= sea - 1) {
                uint16_t v = gw_get(w, x, y, z);
                int id = LEG_ID(v);
                if (id == B_GRASS && gw_is_air(w, x, y + 1, z)) {
                    gw_set(w, x, y, z, path, 2);
                    break;
                }
                if (gen_mat_liquid(gen_material(id))) {
                    gw_set(w, x, y, z, planks, 2);
                    break;
                }
                if (id == B_SAND || id == B_SANDSTONE || id == B_RED_SANDSTONE) {
                    gw_set(w, x, y, z, gravel, 2);
                    gw_set(w, x, y - 1, z, cobble, 2);
                    break;
                }
                --y;
            }
        }
    }
    return 1;
}

static int vil_parts_well(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 3)) return 1;
    uint16_t cob = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t fence = vil_bs(p, LEG(B_FENCE, 0));
    pfill(w, p, clip, 1, 0, 1, 4, 12, 4, cob, LEG(B_FLOWING_WATER, 0), 0);
    VIL_S(VIL_AIR, 2, 12, 2);
    VIL_S(VIL_AIR, 3, 12, 2);
    VIL_S(VIL_AIR, 2, 12, 3);
    VIL_S(VIL_AIR, 3, 12, 3);
    VIL_S(fence, 1, 13, 1);
    VIL_S(fence, 1, 14, 1);
    VIL_S(fence, 4, 13, 1);
    VIL_S(fence, 4, 14, 1);
    VIL_S(fence, 1, 13, 4);
    VIL_S(fence, 1, 14, 4);
    VIL_S(fence, 4, 13, 4);
    VIL_S(fence, 4, 14, 4);
    VIL_F(1, 15, 1, 4, 15, 4, cob);
    for (int i = 0; i <= 5; ++i)
        for (int j = 0; j <= 5; ++j) {
            if (j != 0 && j != 5 && i != 0 && i != 5) continue;
            VIL_S(cob, j, 11, i);
            pclear_up(w, p, j, 12, i, clip);
        }
    return 1;
}

static int vil_parts_torch(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 4 - 1)) return 1;
    uint16_t fence = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(0, 0, 0, 2, 3, 1, VIL_AIR);
    VIL_S(fence, 1, 0, 0);
    VIL_S(fence, 1, 1, 0);
    VIL_S(fence, 1, 2, 0);
    VIL_S(LEG(B_WOOL, 15), 1, 3, 0); /* getStateFromMeta(EnumDyeColor.WHITE.getDyeDamage() == 15) -> black wool */
    vil_torch(w, p, clip, F_EAST, 2, 3, 0);
    vil_torch(w, p, clip, F_NORTH, 1, 3, 1);
    vil_torch(w, p, clip, F_WEST, 0, 3, 0);
    vil_torch(w, p, clip, F_SOUTH, 1, 3, -1);
    return 1;
}

static int vil_parts_field(SCtx *c, Piece *p, JRandom *rand, const SBB *clip, int big) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 4 - 1)) return 1;
    uint16_t log = vil_bs(p, LEG(B_LOG, 0));
    uint16_t farm = LEG(B_FARMLAND, 0), water = LEG(B_WATER, 0);
    int ncrops = big ? 4 : 2, xmax = big ? 12 : 6;
    VIL_F(0, 1, 0, xmax, 4, 8, VIL_AIR);
    VIL_F(1, 0, 1, 2, 0, 7, farm);
    VIL_F(4, 0, 1, 5, 0, 7, farm);
    if (big) {
        VIL_F(7, 0, 1, 8, 0, 7, farm);
        VIL_F(10, 0, 1, 11, 0, 7, farm);
        VIL_F(0, 0, 0, 0, 0, 8, log);
        VIL_F(6, 0, 0, 6, 0, 8, log);
        VIL_F(12, 0, 0, 12, 0, 8, log);
        VIL_F(1, 0, 0, 11, 0, 0, log);
        VIL_F(1, 0, 8, 11, 0, 8, log);
        VIL_F(3, 0, 1, 3, 0, 7, water);
        VIL_F(9, 0, 1, 9, 0, 7, water);
    } else {
        VIL_F(0, 0, 0, 0, 0, 8, log);
        VIL_F(6, 0, 0, 6, 0, 8, log);
        VIL_F(1, 0, 0, 5, 0, 0, log);
        VIL_F(1, 0, 8, 5, 0, 8, log);
        VIL_F(3, 0, 1, 3, 0, 7, water);
    }
    for (int z = 1; z <= 7; ++z) {
        for (int k = 0; k < ncrops; k++) {
            int crop = VIL_CROP(p, k);
            int mx = vil_crop_max_age(crop);
            int mn = mx / 3;
            int a = vil_get_int(rand, mn, mx);
            VIL_S(LEG(crop, a), 1 + 3 * k, 1, z);
            int b = vil_get_int(rand, mn, mx);
            VIL_S(LEG(crop, b), 2 + 3 * k, 1, z);
        }
    }
    for (int z = 0; z < 9; ++z)
        for (int x = 0; x <= xmax; ++x) {
            pclear_up(w, p, x, 4, z, clip);
            vil_down(w, p, LEG(B_DIRT, 0), x, -1, z, clip);
        }
    return 1;
}

static int vil_parts_house2(SCtx *c, Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 6 - 1)) return 1;
    uint16_t s1 = LEG(B_COBBLESTONE, 0);
    uint16_t s2 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_NORTH));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_WEST));
    uint16_t s4 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s5 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_NORTH));
    uint16_t s6 = vil_bs(p, LEG(B_LOG, 0));
    uint16_t s7 = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(0, 1, 0, 9, 4, 6, VIL_AIR);
    VIL_F(0, 0, 0, 9, 0, 6, s1);
    VIL_F(0, 4, 0, 9, 4, 6, s1);
    VIL_F(0, 5, 0, 9, 5, 6, LEG(B_STONE_SLAB, 0));
    VIL_F(1, 5, 1, 8, 5, 5, VIL_AIR);
    VIL_F(1, 1, 0, 2, 3, 0, s4);
    VIL_F(0, 1, 0, 0, 4, 0, s6);
    VIL_F(3, 1, 0, 3, 4, 0, s6);
    VIL_F(0, 1, 6, 0, 4, 6, s6);
    VIL_S(s4, 3, 3, 1);
    VIL_F(3, 1, 2, 3, 3, 2, s4);
    VIL_F(4, 1, 3, 5, 3, 3, s4);
    VIL_F(0, 1, 1, 0, 3, 5, s4);
    VIL_F(1, 1, 6, 5, 3, 6, s4);
    VIL_F(5, 1, 0, 5, 3, 0, s7);
    VIL_F(9, 1, 0, 9, 3, 0, s7);
    VIL_F(6, 1, 4, 9, 4, 6, s1);
    VIL_S(LEG(B_FLOWING_LAVA, 0), 7, 1, 5);
    VIL_S(LEG(B_FLOWING_LAVA, 0), 8, 1, 5);
    VIL_S(LEG(B_IRON_BARS, 0), 9, 2, 5);
    VIL_S(LEG(B_IRON_BARS, 0), 9, 2, 4);
    VIL_F(7, 2, 4, 8, 2, 5, VIL_AIR);
    VIL_S(s1, 6, 1, 3);
    VIL_S(LEG(B_FURNACE, F_NORTH), 6, 2, 3);
    VIL_S(LEG(B_FURNACE, F_NORTH), 6, 3, 3);
    VIL_S(LEG(B_DOUBLE_STONE_SLAB, 0), 8, 1, 1);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 0, 2, 4);
    VIL_S(VIL_PANE, 2, 2, 6);
    VIL_S(VIL_PANE, 4, 2, 6);
    VIL_S(s7, 2, 1, 4);
    VIL_S(VIL_PLATE, 2, 2, 4);
    VIL_S(s4, 1, 1, 5);
    VIL_S(s2, 2, 1, 5);
    VIL_S(s3, 1, 1, 4);
    if (!VIL_CHEST(p) && sbb_inside(clip, px(p, 5, 5), py(p, 1), pz(p, 5, 5))) {
        VIL_CHEST(p) = 1;
        pchest(w, p, clip, rand, 5, 1, 5, "minecraft:chests/village_blacksmith");
    }
    for (int n = 6; n <= 8; ++n) {
        if (!vil_is_air(pget(w, p, n, 0, -1, clip)) || vil_is_air(pget(w, p, n, -1, -1, clip))) continue;
        VIL_S(s5, n, 0, -1);
        if (LEG_ID(pget(w, p, n, -1, -1, clip)) != B_GRASS_PATH) continue;
        VIL_S(LEG(B_GRASS, 0), n, -1, -1);
    }
    for (int z = 0; z < 7; ++z)
        for (int x = 0; x < 10; ++x) {
            pclear_up(w, p, x, 6, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 7, 1, 1, 1, 3);
    return 1;
}

static int vil_parts_house3(SCtx *c, Piece *p, JRandom *rand, const SBB *clip) {
    (void)rand;
    W *w = c->w;
    if (!vil_ground(c, p, clip, 7 - 1)) return 1;
    uint16_t s1 = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t s2 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_NORTH));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_SOUTH));
    uint16_t s4 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_EAST));
    uint16_t s5 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_WEST));
    uint16_t s6 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s7 = vil_bs(p, LEG(B_LOG, 0));
    VIL_F(1, 1, 1, 7, 4, 4, VIL_AIR);
    VIL_F(2, 1, 6, 8, 4, 10, VIL_AIR);
    VIL_F(2, 0, 5, 8, 0, 10, s6);
    VIL_F(1, 0, 1, 7, 0, 4, s6);
    VIL_F(0, 0, 0, 0, 3, 5, s1);
    VIL_F(8, 0, 0, 8, 3, 10, s1);
    VIL_F(1, 0, 0, 7, 2, 0, s1);
    VIL_F(1, 0, 5, 2, 1, 5, s1);
    VIL_F(2, 0, 6, 2, 3, 10, s1);
    VIL_F(3, 0, 10, 7, 3, 10, s1);
    VIL_F(1, 2, 0, 7, 3, 0, s6);
    VIL_F(1, 2, 5, 2, 3, 5, s6);
    VIL_F(0, 4, 1, 8, 4, 1, s6);
    VIL_F(0, 4, 4, 3, 4, 4, s6);
    VIL_F(0, 5, 2, 8, 5, 3, s6);
    VIL_S(s6, 0, 4, 2);
    VIL_S(s6, 0, 4, 3);
    VIL_S(s6, 8, 4, 2);
    VIL_S(s6, 8, 4, 3);
    VIL_S(s6, 8, 4, 4);
    uint16_t s8 = s2, s9 = s3, s10 = s5, s11 = s4;
    for (int n2 = -1; n2 <= 2; ++n2)
        for (int n = 0; n <= 8; ++n) {
            VIL_S(s8, n, 4 + n2, n2);
            if ((n2 <= -1 && n > 1) || (n2 <= 0 && n > 3) || (n2 <= 1 && n > 4 && n < 6)) continue;
            VIL_S(s9, n, 4 + n2, 5 - n2);
        }
    VIL_F(3, 4, 5, 3, 4, 10, s6);
    VIL_F(7, 4, 2, 7, 4, 10, s6);
    VIL_F(4, 5, 4, 4, 5, 10, s6);
    VIL_F(6, 5, 4, 6, 5, 10, s6);
    VIL_F(5, 6, 3, 5, 6, 10, s6);
    for (int n2 = 4; n2 >= 1; --n2) {
        VIL_S(s6, n2, 2 + n2, 7 - n2);
        for (int n = 8 - n2; n <= 10; ++n) VIL_S(s11, n2, 2 + n2, n);
    }
    VIL_S(s6, 6, 6, 3);
    VIL_S(s6, 7, 5, 4);
    VIL_S(s10, 6, 6, 4);
    for (int n2 = 6; n2 <= 8; ++n2)
        for (int n = 5; n <= 10; ++n) VIL_S(s10, n2, 12 - n2, n);
    VIL_S(s7, 0, 2, 1);
    VIL_S(s7, 0, 2, 4);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 0, 2, 3);
    VIL_S(s7, 4, 2, 0);
    VIL_S(VIL_PANE, 5, 2, 0);
    VIL_S(s7, 6, 2, 0);
    VIL_S(s7, 8, 2, 1);
    VIL_S(VIL_PANE, 8, 2, 2);
    VIL_S(VIL_PANE, 8, 2, 3);
    VIL_S(s7, 8, 2, 4);
    VIL_S(s6, 8, 2, 5);
    VIL_S(s7, 8, 2, 6);
    VIL_S(VIL_PANE, 8, 2, 7);
    VIL_S(VIL_PANE, 8, 2, 8);
    VIL_S(s7, 8, 2, 9);
    VIL_S(s7, 2, 2, 6);
    VIL_S(VIL_PANE, 2, 2, 7);
    VIL_S(VIL_PANE, 2, 2, 8);
    VIL_S(s7, 2, 2, 9);
    VIL_S(s7, 4, 4, 10);
    VIL_S(VIL_PANE, 5, 4, 10);
    VIL_S(s7, 6, 4, 10);
    VIL_S(s6, 5, 5, 10);
    VIL_S(VIL_AIR, 2, 1, 0);
    VIL_S(VIL_AIR, 2, 2, 0);
    vil_torch(w, p, clip, F_NORTH, 2, 3, 1);
    vil_door(w, p, clip, 2, 1, 0);
    VIL_F(1, 0, -1, 3, 2, -1, VIL_AIR);
    vil_step(w, p, clip, 2, s8);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 9; ++x) {
            pclear_up(w, p, x, 7, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    for (int z = 5; z < 11; ++z)
        for (int x = 2; x < 9; ++x) {
            pclear_up(w, p, x, 7, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 4, 1, 2, 2, VIL_PROF_DEFAULT);
    return 1;
}

static int vil_parts_hall(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 7 - 1)) return 1;
    uint16_t s1 = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t s2 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_NORTH));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_SOUTH));
    uint16_t s4 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_WEST));
    uint16_t s5 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s6 = vil_bs(p, LEG(B_LOG, 0));
    uint16_t s7 = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(1, 1, 1, 7, 4, 4, VIL_AIR);
    VIL_F(2, 1, 6, 8, 4, 10, VIL_AIR);
    VIL_F(2, 0, 6, 8, 0, 10, LEG(B_DIRT, 0));
    VIL_S(s1, 6, 0, 6);
    VIL_F(2, 1, 6, 2, 1, 10, s7);
    VIL_F(8, 1, 6, 8, 1, 10, s7);
    VIL_F(3, 1, 10, 7, 1, 10, s7);
    VIL_F(1, 0, 1, 7, 0, 4, s5);
    VIL_F(0, 0, 0, 0, 3, 5, s1);
    VIL_F(8, 0, 0, 8, 3, 5, s1);
    VIL_F(1, 0, 0, 7, 1, 0, s1);
    VIL_F(1, 0, 5, 7, 1, 5, s1);
    VIL_F(1, 2, 0, 7, 3, 0, s5);
    VIL_F(1, 2, 5, 7, 3, 5, s5);
    VIL_F(0, 4, 1, 8, 4, 1, s5);
    VIL_F(0, 4, 4, 8, 4, 4, s5);
    VIL_F(0, 5, 2, 8, 5, 3, s5);
    VIL_S(s5, 0, 4, 2);
    VIL_S(s5, 0, 4, 3);
    VIL_S(s5, 8, 4, 2);
    VIL_S(s5, 8, 4, 3);
    uint16_t s8 = s2, s9 = s3, s10 = s4;
    for (int n2 = -1; n2 <= 2; ++n2)
        for (int n = 0; n <= 8; ++n) {
            VIL_S(s8, n, 4 + n2, n2);
            VIL_S(s9, n, 4 + n2, 5 - n2);
        }
    VIL_S(s6, 0, 2, 1);
    VIL_S(s6, 0, 2, 4);
    VIL_S(s6, 8, 2, 1);
    VIL_S(s6, 8, 2, 4);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 0, 2, 3);
    VIL_S(VIL_PANE, 8, 2, 2);
    VIL_S(VIL_PANE, 8, 2, 3);
    VIL_S(VIL_PANE, 2, 2, 5);
    VIL_S(VIL_PANE, 3, 2, 5);
    VIL_S(VIL_PANE, 5, 2, 0);
    VIL_S(VIL_PANE, 6, 2, 5);
    VIL_S(s7, 2, 1, 3);
    VIL_S(VIL_PLATE, 2, 2, 3);
    VIL_S(s5, 1, 1, 4);
    VIL_S(s8, 2, 1, 4);
    VIL_S(s10, 1, 1, 3);
    VIL_F(5, 0, 1, 7, 0, 3, LEG(B_DOUBLE_STONE_SLAB, 0));
    VIL_S(LEG(B_DOUBLE_STONE_SLAB, 0), 6, 1, 1);
    VIL_S(LEG(B_DOUBLE_STONE_SLAB, 0), 6, 1, 2);
    VIL_S(VIL_AIR, 2, 1, 0);
    VIL_S(VIL_AIR, 2, 2, 0);
    vil_torch(w, p, clip, F_NORTH, 2, 3, 1);
    vil_door(w, p, clip, 2, 1, 0);
    vil_step(w, p, clip, 2, s8);
    VIL_S(VIL_AIR, 6, 1, 5);
    VIL_S(VIL_AIR, 6, 2, 5);
    vil_torch(w, p, clip, F_SOUTH, 6, 3, 4);
    vil_door(w, p, clip, 6, 1, 5);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 9; ++x) {
            pclear_up(w, p, x, 7, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 4, 1, 2, 2, VIL_PROF_HALL);
    return 1;
}

static int vil_parts_woodhut(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 6 - 1)) return 1;
    uint16_t s1 = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t s2 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_NORTH));
    uint16_t s4 = vil_bs(p, LEG(B_LOG, 0));
    uint16_t s5 = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(1, 1, 1, 3, 5, 4, VIL_AIR);
    VIL_F(0, 0, 0, 3, 0, 4, s1);
    VIL_F(1, 0, 1, 2, 0, 3, LEG(B_DIRT, 0));
    if (VIL_TALL(p)) VIL_F(1, 4, 1, 2, 4, 3, s4);
    else VIL_F(1, 5, 1, 2, 5, 3, s4);
    VIL_S(s4, 1, 4, 0);
    VIL_S(s4, 2, 4, 0);
    VIL_S(s4, 1, 4, 4);
    VIL_S(s4, 2, 4, 4);
    VIL_S(s4, 0, 4, 1);
    VIL_S(s4, 0, 4, 2);
    VIL_S(s4, 0, 4, 3);
    VIL_S(s4, 3, 4, 1);
    VIL_S(s4, 3, 4, 2);
    VIL_S(s4, 3, 4, 3);
    VIL_F(0, 1, 0, 0, 3, 0, s4);
    VIL_F(3, 1, 0, 3, 3, 0, s4);
    VIL_F(0, 1, 4, 0, 3, 4, s4);
    VIL_F(3, 1, 4, 3, 3, 4, s4);
    VIL_F(0, 1, 1, 0, 3, 3, s2);
    VIL_F(3, 1, 1, 3, 3, 3, s2);
    VIL_F(1, 1, 0, 2, 3, 0, s2);
    VIL_F(1, 1, 4, 2, 3, 4, s2);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 3, 2, 2);
    if (VIL_TABLE(p) > 0) {
        VIL_S(s5, VIL_TABLE(p), 1, 3);
        VIL_S(VIL_PLATE, VIL_TABLE(p), 2, 3);
    }
    VIL_S(VIL_AIR, 1, 1, 0);
    VIL_S(VIL_AIR, 1, 2, 0);
    vil_door(w, p, clip, 1, 1, 0);
    vil_step(w, p, clip, 1, s3);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 4; ++x) {
            pclear_up(w, p, x, 6, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 1, 1, 2, 1, VIL_PROF_DEFAULT);
    return 1;
}

static int vil_parts_house1(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 9 - 1)) return 1;
    uint16_t s1 = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t s2 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_NORTH));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_SOUTH));
    uint16_t s4 = vil_bs(p, VIL_STAIRS(B_OAK_STAIRS, F_EAST));
    uint16_t s5 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s6 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_NORTH));
    uint16_t s7 = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(1, 1, 1, 7, 5, 4, VIL_AIR);
    VIL_F(0, 0, 0, 8, 0, 5, s1);
    VIL_F(0, 5, 0, 8, 5, 5, s1);
    VIL_F(0, 6, 1, 8, 6, 4, s1);
    VIL_F(0, 7, 2, 8, 7, 3, s1);
    for (int i = -1; i <= 2; ++i)
        for (int n = 0; n <= 8; ++n) {
            VIL_S(s2, n, 6 + i, i);
            VIL_S(s3, n, 6 + i, 5 - i);
        }
    VIL_F(0, 1, 0, 0, 1, 5, s1);
    VIL_F(1, 1, 5, 8, 1, 5, s1);
    VIL_F(8, 1, 0, 8, 1, 4, s1);
    VIL_F(2, 1, 0, 7, 1, 0, s1);
    VIL_F(0, 2, 0, 0, 4, 0, s1);
    VIL_F(0, 2, 5, 0, 4, 5, s1);
    VIL_F(8, 2, 5, 8, 4, 5, s1);
    VIL_F(8, 2, 0, 8, 4, 0, s1);
    VIL_F(0, 2, 1, 0, 4, 4, s5);
    VIL_F(1, 2, 5, 7, 4, 5, s5);
    VIL_F(8, 2, 1, 8, 4, 4, s5);
    VIL_F(1, 2, 0, 7, 4, 0, s5);
    VIL_S(VIL_PANE, 4, 2, 0);
    VIL_S(VIL_PANE, 5, 2, 0);
    VIL_S(VIL_PANE, 6, 2, 0);
    VIL_S(VIL_PANE, 4, 3, 0);
    VIL_S(VIL_PANE, 5, 3, 0);
    VIL_S(VIL_PANE, 6, 3, 0);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 0, 2, 3);
    VIL_S(VIL_PANE, 0, 3, 2);
    VIL_S(VIL_PANE, 0, 3, 3);
    VIL_S(VIL_PANE, 8, 2, 2);
    VIL_S(VIL_PANE, 8, 2, 3);
    VIL_S(VIL_PANE, 8, 3, 2);
    VIL_S(VIL_PANE, 8, 3, 3);
    VIL_S(VIL_PANE, 2, 2, 5);
    VIL_S(VIL_PANE, 3, 2, 5);
    VIL_S(VIL_PANE, 5, 2, 5);
    VIL_S(VIL_PANE, 6, 2, 5);
    VIL_F(1, 4, 1, 7, 4, 1, s5);
    VIL_F(1, 4, 4, 7, 4, 4, s5);
    VIL_F(1, 3, 4, 7, 3, 4, LEG(B_BOOKSHELF, 0));
    VIL_S(s5, 7, 1, 4);
    VIL_S(s4, 7, 1, 3);
    uint16_t s8 = s2;
    VIL_S(s8, 6, 1, 4);
    VIL_S(s8, 5, 1, 4);
    VIL_S(s8, 4, 1, 4);
    VIL_S(s8, 3, 1, 4);
    VIL_S(s7, 6, 1, 3);
    VIL_S(VIL_PLATE, 6, 2, 3);
    VIL_S(s7, 4, 1, 3);
    VIL_S(VIL_PLATE, 4, 2, 3);
    VIL_S(LEG(B_CRAFTING_TABLE, 0), 7, 1, 1);
    VIL_S(VIL_AIR, 1, 1, 0);
    VIL_S(VIL_AIR, 1, 2, 0);
    vil_door(w, p, clip, 1, 1, 0);
    vil_step(w, p, clip, 1, s6);
    for (int z = 0; z < 6; ++z)
        for (int x = 0; x < 9; ++x) {
            pclear_up(w, p, x, 9, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 2, 1, 2, 1, 1);
    return 1;
}

static int vil_parts_church(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 12 - 1)) return 1;
    uint16_t s1 = LEG(B_COBBLESTONE, 0);
    uint16_t s2 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_NORTH));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_WEST));
    uint16_t s4 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_EAST));
    VIL_F(1, 1, 1, 3, 3, 7, VIL_AIR);
    VIL_F(1, 5, 1, 3, 9, 3, VIL_AIR);
    VIL_F(1, 0, 0, 3, 0, 8, s1);
    VIL_F(1, 1, 0, 3, 10, 0, s1);
    VIL_F(0, 1, 1, 0, 10, 3, s1);
    VIL_F(4, 1, 1, 4, 10, 3, s1);
    VIL_F(0, 0, 4, 0, 4, 7, s1);
    VIL_F(4, 0, 4, 4, 4, 7, s1);
    VIL_F(1, 1, 8, 3, 4, 8, s1);
    VIL_F(1, 5, 4, 3, 10, 4, s1);
    VIL_F(1, 5, 5, 3, 5, 7, s1);
    VIL_F(0, 9, 0, 4, 9, 4, s1);
    VIL_F(0, 4, 0, 4, 4, 4, s1);
    VIL_S(s1, 0, 11, 2);
    VIL_S(s1, 4, 11, 2);
    VIL_S(s1, 2, 11, 0);
    VIL_S(s1, 2, 11, 4);
    VIL_S(s1, 1, 1, 6);
    VIL_S(s1, 1, 1, 7);
    VIL_S(s1, 2, 1, 7);
    VIL_S(s1, 3, 1, 6);
    VIL_S(s1, 3, 1, 7);
    VIL_S(s2, 1, 1, 5);
    VIL_S(s2, 2, 1, 6);
    VIL_S(s2, 3, 1, 5);
    VIL_S(s3, 1, 2, 7);
    VIL_S(s4, 3, 2, 7);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 0, 3, 2);
    VIL_S(VIL_PANE, 4, 2, 2);
    VIL_S(VIL_PANE, 4, 3, 2);
    VIL_S(VIL_PANE, 0, 6, 2);
    VIL_S(VIL_PANE, 0, 7, 2);
    VIL_S(VIL_PANE, 4, 6, 2);
    VIL_S(VIL_PANE, 4, 7, 2);
    VIL_S(VIL_PANE, 2, 6, 0);
    VIL_S(VIL_PANE, 2, 7, 0);
    VIL_S(VIL_PANE, 2, 6, 4);
    VIL_S(VIL_PANE, 2, 7, 4);
    VIL_S(VIL_PANE, 0, 3, 6);
    VIL_S(VIL_PANE, 4, 3, 6);
    VIL_S(VIL_PANE, 2, 3, 8);
    vil_torch(w, p, clip, F_SOUTH, 2, 4, 7);
    vil_torch(w, p, clip, F_EAST, 1, 4, 6);
    vil_torch(w, p, clip, F_WEST, 3, 4, 6);
    vil_torch(w, p, clip, F_NORTH, 2, 4, 5);
    uint16_t ladder = LEG(B_LADDER, F_WEST);
    for (int n = 1; n <= 9; ++n) VIL_S(ladder, 3, n, 3);
    VIL_S(VIL_AIR, 2, 1, 0);
    VIL_S(VIL_AIR, 2, 2, 0);
    vil_door(w, p, clip, 2, 1, 0);
    vil_step(w, p, clip, 2, s2);
    for (int z = 0; z < 9; ++z)
        for (int x = 0; x < 5; ++x) {
            pclear_up(w, p, x, 12, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 2, 1, 2, 1, 2);
    return 1;
}

static int vil_parts_house4(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!vil_ground(c, p, clip, 6 - 1)) return 1;
    uint16_t s1 = vil_bs(p, LEG(B_COBBLESTONE, 0));
    uint16_t s2 = vil_bs(p, LEG(B_PLANKS, 0));
    uint16_t s3 = vil_bs(p, VIL_STAIRS(B_STONE_STAIRS, F_NORTH));
    uint16_t s4 = vil_bs(p, LEG(B_LOG, 0));
    uint16_t s5 = vil_bs(p, LEG(B_FENCE, 0));
    VIL_F(0, 0, 0, 4, 0, 4, s1);
    VIL_F(0, 4, 0, 4, 4, 4, s4);
    VIL_F(1, 4, 1, 3, 4, 3, s2);
    VIL_S(s1, 0, 1, 0);
    VIL_S(s1, 0, 2, 0);
    VIL_S(s1, 0, 3, 0);
    VIL_S(s1, 4, 1, 0);
    VIL_S(s1, 4, 2, 0);
    VIL_S(s1, 4, 3, 0);
    VIL_S(s1, 0, 1, 4);
    VIL_S(s1, 0, 2, 4);
    VIL_S(s1, 0, 3, 4);
    VIL_S(s1, 4, 1, 4);
    VIL_S(s1, 4, 2, 4);
    VIL_S(s1, 4, 3, 4);
    VIL_F(0, 1, 1, 0, 3, 3, s2);
    VIL_F(4, 1, 1, 4, 3, 3, s2);
    VIL_F(1, 1, 4, 3, 3, 4, s2);
    VIL_S(VIL_PANE, 0, 2, 2);
    VIL_S(VIL_PANE, 2, 2, 4);
    VIL_S(VIL_PANE, 4, 2, 2);
    VIL_S(s2, 1, 1, 0);
    VIL_S(s2, 1, 2, 0);
    VIL_S(s2, 1, 3, 0);
    VIL_S(s2, 2, 3, 0);
    VIL_S(s2, 3, 3, 0);
    VIL_S(s2, 3, 2, 0);
    VIL_S(s2, 3, 1, 0);
    vil_step(w, p, clip, 2, s3);
    VIL_F(1, 1, 1, 3, 3, 3, VIL_AIR);
    if (VIL_TERRACE(p)) {
        VIL_S(s5, 0, 5, 0);
        VIL_S(s5, 1, 5, 0);
        VIL_S(s5, 2, 5, 0);
        VIL_S(s5, 3, 5, 0);
        VIL_S(s5, 4, 5, 0);
        VIL_S(s5, 0, 5, 4);
        VIL_S(s5, 1, 5, 4);
        VIL_S(s5, 2, 5, 4);
        VIL_S(s5, 3, 5, 4);
        VIL_S(s5, 4, 5, 4);
        VIL_S(s5, 4, 5, 1);
        VIL_S(s5, 4, 5, 2);
        VIL_S(s5, 4, 5, 3);
        VIL_S(s5, 0, 5, 1);
        VIL_S(s5, 0, 5, 2);
        VIL_S(s5, 0, 5, 3);
    }
    if (VIL_TERRACE(p)) {
        uint16_t ladder = LEG(B_LADDER, F_SOUTH);
        VIL_S(ladder, 3, 1, 3);
        VIL_S(ladder, 3, 2, 3);
        VIL_S(ladder, 3, 3, 3);
        VIL_S(ladder, 3, 4, 3);
    }
    vil_torch(w, p, clip, F_NORTH, 2, 3, 1);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) {
            pclear_up(w, p, x, 6, z, clip);
            vil_down(w, p, s1, x, -1, z, clip);
        }
    vil_spawn_villagers(c, p, clip, 1, 1, 2, 1, VIL_PROF_DEFAULT);
    return 1;
}

#undef VIL_F
#undef VIL_S
#undef VIL_AIR
#undef VIL_PANE
#undef VIL_PLATE
#undef VIL_STAIRS

static int village_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    switch (p->kind) {
    case PK_VIL_START: return vil_parts_well(c, p, clip);
    case PK_VIL_PATH: return vil_parts_path(c, p, clip);
    case PK_VIL_TORCH: return vil_parts_torch(c, p, clip);
    case PK_VIL_HOUSE4: return vil_parts_house4(c, p, clip);
    case PK_VIL_CHURCH: return vil_parts_church(c, p, clip);
    case PK_VIL_HOUSE1: return vil_parts_house1(c, p, clip);
    case PK_VIL_WOODHUT: return vil_parts_woodhut(c, p, clip);
    case PK_VIL_HALL: return vil_parts_hall(c, p, clip);
    case PK_VIL_FIELD1: return vil_parts_field(c, p, rand, clip, 1);
    case PK_VIL_FIELD2: return vil_parts_field(c, p, rand, clip, 0);
    case PK_VIL_HOUSE2: return vil_parts_house2(c, p, rand, clip);
    case PK_VIL_HOUSE3: return vil_parts_house3(c, p, rand, clip);
    default: return 1;
    }
}

#define HAVE_TEMPLE
/* ================================================================== scattered features (MapGenScatteredFeature.Start,
 * ComponentScatteredFeaturePieces: DesertPyramid, JunglePyramid, SwampHut, Igloo) */
enum { PK_TP_DESERT = 200, PK_TP_JUNGLE = 201, PK_TP_SWAMP = 202, PK_TP_IGLOO = 203 };

/* MapGenScatteredFeature.isSwampHut: the scattered feature at this position whose first component is a SwampHut */
/* MapGenScatteredFeature.isSwampHut: getStructureAt, and the start's first component is a SwampHut */
int structs_is_swamp_hut(ChunkGenerator *g, W *w, int x, int y, int z) {
    StructGen *sg = g ? g->structs : NULL;
    if (!sg || !sg->gens[ST_TEMPLE].exists) return 0;
    if (st_modded(g, w, ST_TEMPLE)) return st_modded_op(w, ST_TEMPLE, 5, NULL, x >> 4, z >> 4, x, y, z, 0, NULL, NULL);
    Start *s = structure_at(&sg->gens[ST_TEMPLE], x, y, z);
    return s && s->pieces.count > 0 && s->pieces.items[0]->kind == PK_TP_SWAMP;
}

/* The structure half of IChunkGenerator.getPossibleCreatures for EnumCreatureType.MONSTER: which list replaces the
 * biome's. ChunkGeneratorOverworld (with mapFeaturesEnabled): a swamp hut's witches (isSwampHut, whatever useTemples
 * says), then with useMonuments an ocean monument's guardians (isPositionInStructure). ChunkGeneratorHell: a
 * fortress's list inside a fortress component (isInsideStructure), or inside the fortress's box
 * (isPositionInStructure) over nether brick. The flat, End and debug generators only ever use the biome's. */
int structs_possible_creatures(ChunkGenerator *g, W *w, int x, int y, int z) {
    StructGen *sg = g ? g->structs : NULL;
    if (!sg) return STRUCT_MOBS_NONE;
    if (g->kind == GEN_OVERWORLD) {
        if (!g->map_features) return STRUCT_MOBS_NONE;
        if (structs_is_swamp_hut(g, w, x, y, z)) return STRUCT_MOBS_SWAMP_HUT;
        if (g->settings.useMonuments && structs_position_in_structure(g, w, "Monument", x, y, z)) return STRUCT_MOBS_MONUMENT;
        return STRUCT_MOBS_NONE;
    }
    if (g->kind == GEN_HELL) {
        if (structs_inside_structure(g, w, "Fortress", x, y, z)) return STRUCT_MOBS_FORTRESS;
        if (structs_position_in_structure(g, w, "Fortress", x, y, z) && w && LEG_ID(gw_get(w, x, y - 1, z)) == B_NETHER_BRICK)
            return STRUCT_MOBS_FORTRESS;
    }
    return STRUCT_MOBS_NONE;
}
/* Feature fields */
#define TP_HPOS(p) ((p)->v[0])
#define TP_WIDTH(p) ((p)->v[1])
#define TP_HEIGHT(p) ((p)->v[2])
#define TP_DEPTH(p) ((p)->v[3])
/* v[4..7]: DesertPyramid.hasPlacedChest[0..3]; JunglePyramid placedMainChest, placedHiddenChest, placedTrap1,
 * placedTrap2; SwampHut hasWitch (v[4]) */

/* ComponentScatteredFeaturePieces.Feature(Random, x, y, z, width, height, depth) */
static Piece *tp_feature_new(int kind, JRandom *rand, int x, int y, int z, int wd, int ht, int dp) {
    Piece *p = piece_new(kind, 0);
    TP_WIDTH(p) = wd;
    TP_HEIGHT(p) = ht;
    TP_DEPTH(p) = dp;
    TP_HPOS(p) = -1;
    piece_set_facing(p, HPLANE[gr_int(rand, 4)]); /* EnumFacing.Plane.HORIZONTAL.random(random) */
    if (fac_axis_z(p->facing)) p->bb = sbb(x, y, z, x + wd - 1, y + ht - 1, z + dp - 1);
    else p->bb = sbb(x, y, z, x + dp - 1, y + ht - 1, z + wd - 1);
    return p;
}

/* Feature.offsetToAverageGroundLevel */
static int tp_offset_ground(SCtx *c, Piece *p, const SBB *clip, int dy) {
    if (TP_HPOS(p) >= 0) return 1;
    /* WorldProvider.getAverageGroundLevel (overworld): FLAT -> 4, else seaLevel + 1 */
    int avg = c->g->world_type == WT_FLAT ? 4 : c->g->sea_level + 1;
    int sum = 0, cnt = 0;
    for (int z = p->bb.z0; z <= p->bb.z1; ++z)
        for (int x = p->bb.x0; x <= p->bb.x1; ++x) {
            if (!sbb_inside(clip, x, 64, z)) continue;
            int top = gw_top_solid_or_liquid(c->w, x, z);
            sum += top > avg ? top : avg;
            ++cnt;
        }
    if (cnt == 0) return 0;
    TP_HPOS(p) = sum / cnt;
    sbb_offset(&p->bb, 0, TP_HPOS(p) - p->bb.y0 + dy, 0);
    return 1;
}

static Start *temple_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    int bx = ji_mul(cx, 16), bz = ji_mul(cz, 16);
    int biome = s_biome(c, bx + 8, bz + 8);
    Start *s = start_new(ST_TEMPLE, cx, cz);
    Piece *p = NULL;
    if (biome == BIOME_JUNGLE || biome == BIOME_JUNGLE_HILLS) p = tp_feature_new(PK_TP_JUNGLE, rand, bx, 64, bz, 12, 10, 15);
    else if (biome == BIOME_SWAMPLAND) p = tp_feature_new(PK_TP_SWAMP, rand, bx, 64, bz, 7, 7, 9);
    else if (biome == BIOME_DESERT || biome == BIOME_DESERT_HILLS) p = tp_feature_new(PK_TP_DESERT, rand, bx, 64, bz, 21, 15, 21);
    else if (biome == BIOME_ICE_PLAINS || biome == BIOME_COLD_TAIGA) p = tp_feature_new(PK_TP_IGLOO, rand, bx, 64, bz, 7, 5, 8);
    if (p) plist_add(&s->pieces, p);
    start_update_bb(s);
    return s;
}

/* ---- DesertPyramid ---- */
static int tp_desert(SCtx *c, Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    const int WD = TP_WIDTH(p), DP = TP_DEPTH(p);
    const uint16_t SS = LEG(B_SANDSTONE, 0), SM = LEG(B_SANDSTONE, 2), CH = LEG(B_SANDSTONE, 1), AIR = 0;
    const uint16_t ST_N = LEG(B_SANDSTONE_STAIRS, 3), ST_S = LEG(B_SANDSTONE_STAIRS, 2), ST_E = LEG(B_SANDSTONE_STAIRS, 0),
                   ST_W = LEG(B_SANDSTONE_STAIRS, 1);
    const uint16_t OR = LEG(B_STAINED_HARDENED_CLAY, 1), BL = LEG(B_STAINED_HARDENED_CLAY, 11); /* ~dyeDamage & 15 */
#define F(x0, y0, z0, x1, y1, z1, o, i) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, o, i, 0)
#define S(v, x, y, z) pset(w, p, v, x, y, z, clip)
    int n;
    F(0, -4, 0, WD - 1, 0, DP - 1, SS, SS);
    for (n = 1; n <= 9; ++n) {
        F(n, n, n, WD - 1 - n, n, DP - 1 - n, SS, SS);
        F(n + 1, n, n + 1, WD - 2 - n, n, DP - 2 - n, AIR, AIR);
    }
    for (n = 0; n < WD; ++n)
        for (int i = 0; i < DP; ++i) preplace_down(w, p, SS, n, -5, i, clip);
    F(0, 0, 0, 4, 9, 4, SS, AIR);
    F(1, 10, 1, 3, 10, 3, SS, SS);
    S(ST_N, 2, 10, 0);
    S(ST_S, 2, 10, 4);
    S(ST_E, 0, 10, 2);
    S(ST_W, 4, 10, 2);
    F(WD - 5, 0, 0, WD - 1, 9, 4, SS, AIR);
    F(WD - 4, 10, 1, WD - 2, 10, 3, SS, SS);
    S(ST_N, WD - 3, 10, 0);
    S(ST_S, WD - 3, 10, 4);
    S(ST_E, WD - 5, 10, 2);
    S(ST_W, WD - 1, 10, 2);
    F(8, 0, 0, 12, 4, 4, SS, AIR);
    F(9, 1, 0, 11, 3, 4, AIR, AIR);
    S(SM, 9, 1, 1);
    S(SM, 9, 2, 1);
    S(SM, 9, 3, 1);
    S(SM, 10, 3, 1);
    S(SM, 11, 3, 1);
    S(SM, 11, 2, 1);
    S(SM, 11, 1, 1);
    F(4, 1, 1, 8, 3, 3, SS, AIR);
    F(4, 1, 2, 8, 2, 2, AIR, AIR);
    F(12, 1, 1, 16, 3, 3, SS, AIR);
    F(12, 1, 2, 16, 2, 2, AIR, AIR);
    F(5, 4, 5, WD - 6, 4, DP - 6, SS, SS);
    F(9, 4, 9, 11, 4, 11, AIR, AIR);
    F(8, 1, 8, 8, 3, 8, SM, SM);
    F(12, 1, 8, 12, 3, 8, SM, SM);
    F(8, 1, 12, 8, 3, 12, SM, SM);
    F(12, 1, 12, 12, 3, 12, SM, SM);
    F(1, 1, 5, 4, 4, 11, SS, SS);
    F(WD - 5, 1, 5, WD - 2, 4, 11, SS, SS);
    F(6, 7, 9, 6, 7, 11, SS, SS);
    F(WD - 7, 7, 9, WD - 7, 7, 11, SS, SS);
    F(5, 5, 9, 5, 7, 11, SM, SM);
    F(WD - 6, 5, 9, WD - 6, 7, 11, SM, SM);
    S(AIR, 5, 5, 10);
    S(AIR, 5, 6, 10);
    S(AIR, 6, 6, 10);
    S(AIR, WD - 6, 5, 10);
    S(AIR, WD - 6, 6, 10);
    S(AIR, WD - 7, 6, 10);
    F(2, 4, 4, 2, 6, 4, AIR, AIR);
    F(WD - 3, 4, 4, WD - 3, 6, 4, AIR, AIR);
    S(ST_N, 2, 4, 5);
    S(ST_N, 2, 3, 4);
    S(ST_N, WD - 3, 4, 5);
    S(ST_N, WD - 3, 3, 4);
    F(1, 1, 3, 2, 2, 3, SS, SS);
    F(WD - 3, 1, 3, WD - 2, 2, 3, SS, SS);
    S(SS, 1, 1, 2);
    S(SS, WD - 2, 1, 2);
    S(LEG(B_STONE_SLAB, 1), 1, 2, 2);
    S(LEG(B_STONE_SLAB, 1), WD - 2, 2, 2);
    S(ST_W, 2, 1, 2);
    S(ST_E, WD - 3, 1, 2);
    F(4, 3, 5, 4, 3, 18, SS, SS);
    F(WD - 5, 3, 5, WD - 5, 3, 17, SS, SS);
    F(3, 1, 5, 4, 2, 16, AIR, AIR);
    F(WD - 6, 1, 5, WD - 5, 2, 16, AIR, AIR);
    for (n = 5; n <= 17; n += 2) {
        S(SM, 4, 1, n);
        S(CH, 4, 2, n);
        S(SM, WD - 5, 1, n);
        S(CH, WD - 5, 2, n);
    }
    S(OR, 10, 0, 7);
    S(OR, 10, 0, 8);
    S(OR, 9, 0, 9);
    S(OR, 11, 0, 9);
    S(OR, 8, 0, 10);
    S(OR, 12, 0, 10);
    S(OR, 7, 0, 10);
    S(OR, 13, 0, 10);
    S(OR, 9, 0, 11);
    S(OR, 11, 0, 11);
    S(OR, 10, 0, 12);
    S(OR, 10, 0, 13);
    S(BL, 10, 0, 10);
    for (n = 0; n <= WD - 1; n += WD - 1) {
        S(SM, n, 2, 1);
        S(OR, n, 2, 2);
        S(SM, n, 2, 3);
        S(SM, n, 3, 1);
        S(OR, n, 3, 2);
        S(SM, n, 3, 3);
        S(OR, n, 4, 1);
        S(CH, n, 4, 2);
        S(OR, n, 4, 3);
        S(SM, n, 5, 1);
        S(OR, n, 5, 2);
        S(SM, n, 5, 3);
        S(OR, n, 6, 1);
        S(CH, n, 6, 2);
        S(OR, n, 6, 3);
        S(OR, n, 7, 1);
        S(OR, n, 7, 2);
        S(OR, n, 7, 3);
        S(SM, n, 8, 1);
        S(SM, n, 8, 2);
        S(SM, n, 8, 3);
    }
    for (n = 2; n <= WD - 3; n += WD - 3 - 2) {
        S(SM, n - 1, 2, 0);
        S(OR, n, 2, 0);
        S(SM, n + 1, 2, 0);
        S(SM, n - 1, 3, 0);
        S(OR, n, 3, 0);
        S(SM, n + 1, 3, 0);
        S(OR, n - 1, 4, 0);
        S(CH, n, 4, 0);
        S(OR, n + 1, 4, 0);
        S(SM, n - 1, 5, 0);
        S(OR, n, 5, 0);
        S(SM, n + 1, 5, 0);
        S(OR, n - 1, 6, 0);
        S(CH, n, 6, 0);
        S(OR, n + 1, 6, 0);
        S(OR, n - 1, 7, 0);
        S(OR, n, 7, 0);
        S(OR, n + 1, 7, 0);
        S(SM, n - 1, 8, 0);
        S(SM, n, 8, 0);
        S(SM, n + 1, 8, 0);
    }
    F(8, 4, 0, 12, 6, 0, SM, SM);
    S(AIR, 8, 6, 0);
    S(AIR, 12, 6, 0);
    S(OR, 9, 5, 0);
    S(CH, 10, 5, 0);
    S(OR, 11, 5, 0);
    F(8, -14, 8, 12, -11, 12, SM, SM);
    F(8, -10, 8, 12, -10, 12, CH, CH);
    F(8, -9, 8, 12, -9, 12, SM, SM);
    F(8, -8, 8, 12, -1, 12, SS, SS);
    F(9, -11, 9, 11, -1, 11, AIR, AIR);
    S(LEG(B_STONE_PRESSURE_PLATE, 0), 10, -11, 10);
    F(9, -13, 9, 11, -13, 11, LEG(46, 0), AIR); /* TNT */
    S(AIR, 8, -11, 10);
    S(AIR, 8, -10, 10);
    S(CH, 7, -10, 10);
    S(SM, 7, -11, 10);
    S(AIR, 12, -11, 10);
    S(AIR, 12, -10, 10);
    S(CH, 13, -10, 10);
    S(SM, 13, -11, 10);
    S(AIR, 10, -11, 8);
    S(AIR, 10, -10, 8);
    S(CH, 10, -10, 7);
    S(SM, 10, -11, 7);
    S(AIR, 10, -11, 12);
    S(AIR, 10, -10, 12);
    S(CH, 10, -10, 13);
    S(SM, 10, -11, 13);
    /* EnumFacing.Plane.HORIZONTAL: N E S W */
    for (int k = 0; k < 4; k++) {
        int f = HPLANE[k], hi = fac_hindex(f);
        if (p->v[4 + hi]) continue;
        int dx = FDX[f] * 2, dz = FDZ[f] * 2;
        p->v[4 + hi] = pchest(w, p, clip, rand, 10 + dx, -11, 10 + dz, "minecraft:chests/desert_pyramid");
    }
#undef F
#undef S
    return 1;
}

/* ---- JunglePyramid ---- */
static uint16_t tp_stones(void *ctx, JRandom *rand, int x, int y, int z, int edge) {
    (void)ctx; (void)x; (void)y; (void)z; (void)edge;
    return gr_float(rand) < 0.4f ? LEG(B_COBBLESTONE, 0) : LEG(B_MOSSY_COBBLESTONE, 0);
}

static int tp_jungle(SCtx *c, Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    if (!tp_offset_ground(c, p, clip, 0)) return 0;
    const int WD = TP_WIDTH(p), DP = TP_DEPTH(p);
#define R(x0, y0, z0, x1, y1, z1) pfill_random(w, p, clip, x0, y0, z0, x1, y1, z1, 0, rand, tp_stones, NULL)
#define A(x0, y0, z0, x1, y1, z1) pfill_air(w, p, clip, x0, y0, z0, x1, y1, z1)
#define S(v, x, y, z) pset(w, p, v, x, y, z, clip)
    const uint16_t MOSSY = LEG(B_MOSSY_COBBLESTONE, 0), WIRE = LEG(B_REDSTONE_WIRE, 0);
    int n;
    R(0, -4, 0, WD - 1, 0, DP - 1);
    R(2, 1, 2, 9, 2, 2);
    R(2, 1, 12, 9, 2, 12);
    R(2, 1, 3, 2, 2, 11);
    R(9, 1, 3, 9, 2, 11);
    R(1, 3, 1, 10, 6, 1);
    R(1, 3, 13, 10, 6, 13);
    R(1, 3, 2, 1, 6, 12);
    R(10, 3, 2, 10, 6, 12);
    R(2, 3, 2, 9, 3, 12);
    R(2, 6, 2, 9, 6, 12);
    R(3, 7, 3, 8, 7, 11);
    R(4, 8, 4, 7, 8, 10);
    A(3, 1, 3, 8, 2, 11);
    A(4, 3, 6, 7, 3, 9);
    A(2, 4, 2, 9, 5, 12);
    A(4, 6, 5, 7, 6, 9);
    A(5, 7, 6, 6, 7, 8);
    A(5, 1, 2, 6, 2, 2);
    A(5, 2, 12, 6, 2, 12);
    A(5, 5, 1, 6, 5, 1);
    A(5, 5, 13, 6, 5, 13);
    S(0, 1, 5, 5);
    S(0, 10, 5, 5);
    S(0, 1, 5, 9);
    S(0, 10, 5, 9);
    for (n = 0; n <= 14; n += 14) {
        R(2, 4, n, 2, 5, n);
        R(4, 4, n, 4, 5, n);
        R(7, 4, n, 7, 5, n);
        R(9, 4, n, 9, 5, n);
    }
    R(5, 6, 0, 6, 6, 0);
    for (n = 0; n <= 11; n += 11) {
        for (int i = 2; i <= 12; i += 2) R(n, 4, i, n, 5, i);
        R(n, 6, 5, n, 6, 5);
        R(n, 6, 9, n, 6, 9);
    }
    R(2, 7, 2, 2, 9, 2);
    R(9, 7, 2, 9, 9, 2);
    R(2, 7, 12, 2, 9, 12);
    R(9, 7, 12, 9, 9, 12);
    R(4, 9, 4, 4, 9, 4);
    R(7, 9, 4, 7, 9, 4);
    R(4, 9, 10, 4, 9, 10);
    R(7, 9, 10, 7, 9, 10);
    R(5, 9, 7, 6, 9, 7);
    const uint16_t ST_E = LEG(B_STONE_STAIRS, 0), ST_W = LEG(B_STONE_STAIRS, 1), ST_S = LEG(B_STONE_STAIRS, 2),
                   ST_N = LEG(B_STONE_STAIRS, 3);
    S(ST_N, 5, 9, 6);
    S(ST_N, 6, 9, 6);
    S(ST_S, 5, 9, 8);
    S(ST_S, 6, 9, 8);
    S(ST_N, 4, 0, 0);
    S(ST_N, 5, 0, 0);
    S(ST_N, 6, 0, 0);
    S(ST_N, 7, 0, 0);
    S(ST_N, 4, 1, 8);
    S(ST_N, 4, 2, 9);
    S(ST_N, 4, 3, 10);
    S(ST_N, 7, 1, 8);
    S(ST_N, 7, 2, 9);
    S(ST_N, 7, 3, 10);
    R(4, 1, 9, 4, 1, 9);
    R(7, 1, 9, 7, 1, 9);
    R(4, 1, 10, 7, 2, 10);
    R(5, 4, 5, 6, 4, 5);
    S(ST_E, 4, 4, 5);
    S(ST_W, 7, 4, 5);
    for (n = 0; n < 4; ++n) {
        S(ST_S, 5, 0 - n, 6 + n);
        S(ST_S, 6, 0 - n, 6 + n);
        A(5, 0 - n, 7 + n, 6, 0 - n, 9 + n);
    }
    A(1, -3, 12, 10, -1, 13);
    A(1, -3, 1, 3, -1, 13);
    A(1, -3, 1, 9, -1, 5);
    for (n = 1; n <= 13; n += 2) R(1, -3, n, 1, -2, n);
    for (n = 2; n <= 12; n += 2) R(1, -1, n, 3, -1, n);
    R(2, -2, 1, 5, -2, 1);
    R(7, -2, 1, 9, -2, 1);
    R(6, -3, 1, 6, -3, 1);
    R(6, -1, 1, 6, -1, 1);
    /* tripwire hook meta = horizontalIndex | 4 (attached); tripwire attached = 4 */
    S(LEG(B_TRIPWIRE_HOOK, 3 | 4), 1, -3, 8);
    S(LEG(B_TRIPWIRE_HOOK, 1 | 4), 4, -3, 8);
    S(LEG(B_TRIPWIRE, 4), 2, -3, 8);
    S(LEG(B_TRIPWIRE, 4), 3, -3, 8);
    S(WIRE, 5, -3, 7);
    S(WIRE, 5, -3, 6);
    S(WIRE, 5, -3, 5);
    S(WIRE, 5, -3, 4);
    S(WIRE, 5, -3, 3);
    S(WIRE, 5, -3, 2);
    S(WIRE, 5, -3, 1);
    S(WIRE, 4, -3, 1);
    S(MOSSY, 3, -3, 1);
    if (!p->v[6]) p->v[6] = pdispenser(w, p, clip, rand, 3, -2, 1, F_NORTH, "minecraft:chests/jungle_temple_dispenser");
    S(LEG(B_VINE, 1), 3, -2, 2); /* SOUTH */
    S(LEG(B_TRIPWIRE_HOOK, 2 | 4), 7, -3, 1);
    S(LEG(B_TRIPWIRE_HOOK, 0 | 4), 7, -3, 5);
    S(LEG(B_TRIPWIRE, 4), 7, -3, 2);
    S(LEG(B_TRIPWIRE, 4), 7, -3, 3);
    S(LEG(B_TRIPWIRE, 4), 7, -3, 4);
    S(WIRE, 8, -3, 6);
    S(WIRE, 9, -3, 6);
    S(WIRE, 9, -3, 5);
    S(MOSSY, 9, -3, 4);
    S(WIRE, 9, -2, 4);
    if (!p->v[7]) p->v[7] = pdispenser(w, p, clip, rand, 9, -2, 3, F_WEST, "minecraft:chests/jungle_temple_dispenser");
    S(LEG(B_VINE, 8), 8, -1, 3); /* EAST */
    S(LEG(B_VINE, 8), 8, -2, 3);
    if (!p->v[4]) p->v[4] = pchest(w, p, clip, rand, 8, -3, 3, "minecraft:chests/jungle_temple");
    S(MOSSY, 9, -3, 2);
    S(MOSSY, 8, -3, 1);
    S(MOSSY, 4, -3, 5);
    S(MOSSY, 5, -2, 5);
    S(MOSSY, 5, -1, 5);
    S(MOSSY, 6, -3, 5);
    S(MOSSY, 7, -2, 5);
    S(MOSSY, 7, -1, 5);
    S(MOSSY, 8, -3, 5);
    R(9, -1, 1, 9, -1, 5);
    A(8, -3, 8, 10, -1, 10);
    S(LEG(B_STONEBRICK, 3), 8, -2, 11);
    S(LEG(B_STONEBRICK, 3), 9, -2, 11);
    S(LEG(B_STONEBRICK, 3), 10, -2, 11);
    S(LEG(B_LEVER, 4), 8, -2, 12); /* EnumOrientation.NORTH */
    S(LEG(B_LEVER, 4), 9, -2, 12);
    S(LEG(B_LEVER, 4), 10, -2, 12);
    R(8, -3, 8, 8, -3, 10);
    R(10, -3, 8, 10, -3, 10);
    S(MOSSY, 10, -2, 9);
    S(WIRE, 8, -2, 9);
    S(WIRE, 8, -2, 10);
    S(WIRE, 10, -1, 9);
    S(LEG(29, F_UP), 9, -2, 8);    /* sticky piston */
    S(LEG(29, F_WEST), 10, -2, 8);
    S(LEG(29, F_WEST), 10, -1, 8);
    S(LEG(93, 2), 10, -2, 10);     /* unpowered repeater NORTH, delay 1 */
    if (!p->v[5]) p->v[5] = pchest(w, p, clip, rand, 9, -3, 10, "minecraft:chests/jungle_temple");
#undef R
#undef A
#undef S
    return 1;
}

/* ---- SwampHut ---- */
static int tp_swamp(SCtx *c, Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!tp_offset_ground(c, p, clip, 0)) return 0;
#define F(x0, y0, z0, x1, y1, z1, v) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, v, v, 0)
#define S(v, x, y, z) pset(w, p, v, x, y, z, clip)
    const uint16_t PL = LEG(B_PLANKS, 1), LOG = LEG(B_LOG, 0), FENCE = LEG(B_FENCE, 0);
    F(1, 1, 1, 5, 1, 7, PL);
    F(1, 4, 2, 5, 4, 7, PL);
    F(2, 1, 0, 4, 1, 0, PL);
    F(2, 2, 2, 3, 3, 2, PL);
    F(1, 2, 3, 1, 3, 6, PL);
    F(5, 2, 3, 5, 3, 6, PL);
    F(2, 2, 7, 4, 3, 7, PL);
    F(1, 0, 2, 1, 3, 2, LOG);
    F(5, 0, 2, 5, 3, 2, LOG);
    F(1, 0, 7, 1, 3, 7, LOG);
    F(5, 0, 7, 5, 3, 7, LOG);
    S(FENCE, 2, 3, 2);
    S(FENCE, 3, 3, 7);
    S(0, 1, 3, 4);
    S(0, 5, 3, 4);
    S(0, 5, 3, 5);
    S(LEG(B_FLOWER_POT, 0), 1, 3, 5); /* CONTENTS is not stored in the meta (LEGACY_DATA stays 0) */
    S(LEG(B_CRAFTING_TABLE, 0), 3, 2, 6);
    S(LEG(B_CAULDRON, 0), 4, 2, 6);
    S(FENCE, 1, 2, 1);
    S(FENCE, 5, 2, 1);
    const uint16_t SN = LEG(B_SPRUCE_STAIRS, 3), SE = LEG(B_SPRUCE_STAIRS, 0), SW = LEG(B_SPRUCE_STAIRS, 1),
                   SS = LEG(B_SPRUCE_STAIRS, 2);
    F(0, 4, 1, 6, 4, 1, SN);
    F(0, 4, 2, 0, 4, 7, SE);
    F(6, 4, 2, 6, 4, 7, SW);
    F(0, 4, 8, 6, 4, 8, SS);
    for (int z = 2; z <= 7; z += 5)
        for (int x = 1; x <= 5; x += 4) preplace_down(w, p, LOG, x, -1, z, clip);
    if (!p->v[4] && sbb_inside(clip, px(p, 2, 5), py(p, 2), pz(p, 2, 5))) {
        p->v[4] = 1; /* EntityWitch, persistent */
        gw_spawn_structure_mob(c->w, "witch", (double)px(p, 2, 5) + 0.5, (double)py(p, 2), (double)pz(p, 2, 5) + 0.5, -1);
    }
#undef F
#undef S
    return 1;
}

/* ---- Igloo ---- */
typedef struct { W *w; JRandom *rand; } TpIglooCtx;

static void tp_igloo_marker(void *ctx, const char *marker, int x, int y, int z) {
    TpIglooCtx *ic = ctx;
    if (strcmp(marker, "chest") != 0) return;
    gw_set(ic->w, x, y, z, 0, 3);
    int id = gw_id(ic->w, x, y - 1, z);
    if (id == B_CHEST || id == 146) gw_set_loot_table(ic->w, x, y - 1, z, "minecraft:chests/igloo_chest", gr_long(ic->rand));
}

static int tp_igloo(SCtx *c, Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    if (!tp_offset_ground(c, p, clip, -1)) return 0;
    int bx = p->bb.x0, by = p->bb.y0, bz = p->bb.z0;
    Placement ps = placement_default();
    ps.rotation = gr_int(rand, 4);
    ps.replaced_block = B_STRUCTURE_VOID;
    /* setBoundingBox(piece box) is discarded: Template.addBlocksToWorldChunk calls setBoundingBoxFromChunk() with a
     * null chunk, which sets the bounding box to null for this and every later use of these settings. */
    ps.has_bb = 0;
    Template *top = template_get(w, "igloo/igloo_top", 1);     /* getTemplate(world.getMinecraftServer(), ...) */
    template_place(w, top, bx, by, bz, &ps, 2);
    if (gr_double(rand) < 0.5) {
        Template *mid = template_get(w, "igloo/igloo_middle", 1);
        Template *bot = template_get(w, "igloo/igloo_bottom", 1);
        int n = gr_int(rand, 8) + 4;
        int ax, ay, az, qx, qy, qz;
        tpl_transform(1, 2, 1, ps.mirror, ps.rotation, &qx, &qy, &qz);
        for (int i = 0; i < n; ++i) {
            tpl_transform(3, -1 - i * 3, 5, ps.mirror, ps.rotation, &ax, &ay, &az);
            template_place(w, mid, bx + (ax - qx), by + (ay - qy), bz + (az - qz), &ps, 2);
        }
        tpl_transform(3, -1 - n * 3, 5, ps.mirror, ps.rotation, &ax, &ay, &az);
        tpl_transform(3, 5, 7, ps.mirror, ps.rotation, &qx, &qy, &qz);
        int x2 = bx + (ax - qx), y2 = by + (ay - qy), z2 = bz + (az - qz);
        template_place(w, bot, x2, y2, z2, &ps, 2);
        TpIglooCtx ic = {w, rand};
        template_data_blocks_hashed(bot, x2, y2, z2, &ps, tp_igloo_marker, &ic);
    } else {
        int ax, ay, az;
        tpl_transform(3, 0, 5, ps.mirror, ps.rotation, &ax, &ay, &az);
        gw_set(w, bx + ax, by + ay, bz + az, LEG(B_SNOW, 0), 3);
    }
    return 1;
}

static int temple_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    switch (p->kind) {
    case PK_TP_DESERT: return tp_desert(c, p, rand, clip);
    case PK_TP_JUNGLE: return tp_jungle(c, p, rand, clip);
    case PK_TP_SWAMP: return tp_swamp(c, p, clip);
    case PK_TP_IGLOO: return tp_igloo(c, p, rand, clip);
    default: return 1;
    }
}

#define HAVE_ENDCITY
/* ================================================================== end cities (MapGenEndCity.Start, StructureEndCityPieces) */
enum { PK_EC_TEMPLATE = 700 };
/* CityTemplate fields: v[0] template name index, v[1] rotation, v[2] overwrite; p->depth = componentType;
 * p->tpl_* = templatePosition (kept in sync with the bounding box by piece_offset) */
#define EC_NAME(p) ((p)->v[0])
#define EC_ROT(p) ((p)->v[1])
#define EC_OW(p) ((p)->v[2])

enum {
    EC_BASE_FLOOR, EC_BASE_ROOF, EC_SECOND_FLOOR, EC_SECOND_FLOOR_2, EC_SECOND_ROOF, EC_THIRD_FLOOR, EC_THIRD_FLOOR_C,
    EC_THIRD_ROOF, EC_TOWER_BASE, EC_TOWER_PIECE, EC_TOWER_TOP, EC_BRIDGE_END, EC_BRIDGE_PIECE, EC_BRIDGE_STEEP_STAIRS,
    EC_BRIDGE_GENTLE_STAIRS, EC_SHIP, EC_FAT_TOWER_BASE, EC_FAT_TOWER_MIDDLE, EC_FAT_TOWER_TOP, EC_NAME_COUNT
};
static const char *const EC_NAMES[EC_NAME_COUNT] = {
    "endcity/base_floor", "endcity/base_roof", "endcity/second_floor", "endcity/second_floor_2", "endcity/second_roof",
    "endcity/third_floor", "endcity/third_floor_c", "endcity/third_roof", "endcity/tower_base", "endcity/tower_piece",
    "endcity/tower_top", "endcity/bridge_end", "endcity/bridge_piece", "endcity/bridge_steep_stairs",
    "endcity/bridge_gentle_stairs", "endcity/ship", "endcity/fat_tower_base", "endcity/fat_tower_middle",
    "endcity/fat_tower_top"};

enum { EC_GEN_HOUSE_TOWER, EC_GEN_TOWER, EC_GEN_TOWER_BRIDGE, EC_GEN_FAT_TOWER };

/* generator state (TOWER_BRIDGE_GENERATOR.shipCreated, reset by startHouseTower via init()) */
typedef struct { int ship_created; } EcState;

/* CityTemplate(manager, name, pos, rotation, overwrite) -> StructureComponentTemplate.setup */
static Piece *ec_template_new(int name, int64_t x, int64_t y, int64_t z, int rot, int overwrite) {
    Piece *p = piece_new(PK_EC_TEMPLATE, 0);
    EC_NAME(p) = name;
    EC_ROT(p) = rot;
    EC_OW(p) = overwrite;
    piece_set_facing(p, F_NORTH);
    p->tpl_x = x;
    p->tpl_y = y;
    p->tpl_z = z;
    /* setBoundingBoxFromTemplate (mirror is always NONE for end city pieces) */
    Template *t = template_get(NULL, EC_NAMES[name], 0);   /* getTemplate(null, ...): the cache, else the jar */
    int sx = 0, sy = 0, sz = 0;
    if (t) tpl_transformed_size(t, rot, &sx, &sy, &sz);
    SBB b = sbb(0, 0, 0, sx, sy - 1, sz);
    switch (rot) {
    case ROT_CW90: sbb_offset(&b, -sx, 0, 0); break;
    case ROT_CCW90: sbb_offset(&b, 0, 0, -sz); break;
    case ROT_CW180: sbb_offset(&b, -sx, 0, -sz); break;
    default: break;
    }
    sbb_offset(&b, (int)x, (int)y, (int)z);
    p->bb = b;
    return p;
}

/* StructureEndCityPieces.addHelper(list, addPiece(manager, parent, pos, name, rotation, overwrite)) */
static Piece *ec_add(PieceList *list, const Piece *parent, int ox, int oy, int oz, int name, int rot, int overwrite) {
    Piece *q = ec_template_new(name, parent->tpl_x, parent->tpl_y, parent->tpl_z, rot, overwrite);
    int dx, dy, dz;
    /* calculateConnectedPos(parent.settings, pos, child.settings, ORIGIN) = transform(pos) - transform(ORIGIN) */
    tpl_transform(ox, oy, oz, MIRROR_NONE, EC_ROT(parent), &dx, &dy, &dz);
    piece_offset(q, dx, dy, dz);
    plist_add(list, q);
    return q;
}

static int ec_generate(EcState *st, int gen, int n, Piece *parent, const int *off, PieceList *list, JRandom *rand);

/* StructureEndCityPieces.recursiveChildren */
static int ec_recursive(EcState *st, int gen, int n, Piece *parent, const int *off, PieceList *list, JRandom *rand) {
    if (n > 8) return 0;
    PieceList local = {0};
    if (ec_generate(st, gen, n, parent, off, &local, rand)) {
        int bl = 0;
        int n2 = gr_next(rand);
        for (int i = 0; i < local.count; i++) {
            Piece *q = local.items[i];
            q->depth = n2;
            Piece *hit = find_intersecting(list, &q->bb);
            if (hit == NULL || hit->depth == parent->depth) continue;
            bl = 1;
            break;
        }
        if (!bl) {
            for (int i = 0; i < local.count; i++) plist_add(list, local.items[i]);
            plist_free(&local, 0);
            return 1;
        }
    }
    plist_free(&local, 1);
    return 0;
}

static const int EC_TOWER_BRIDGES[4][4] = { /* rotation, x, y, z */
    {ROT_NONE, 1, -1, 0}, {ROT_CW90, 6, -1, 1}, {ROT_CCW90, 0, -1, 5}, {ROT_CW180, 5, -1, 6}};
static const int EC_FAT_TOWER_BRIDGES[4][4] = {
    {ROT_NONE, 4, -1, 0}, {ROT_CW90, 12, -1, 4}, {ROT_CCW90, 0, -1, 8}, {ROT_CW180, 8, -1, 12}};

static int ec_generate(EcState *st, int gen, int n, Piece *parent, const int *off, PieceList *list, JRandom *rand) {
    int rot = EC_ROT(parent);
    switch (gen) {
    case EC_GEN_HOUSE_TOWER: {
        if (n > 8) return 0;
        Piece *t2 = ec_add(list, parent, off[0], off[1], off[2], EC_BASE_FLOOR, rot, 1);
        int n2 = gr_int(rand, 3);
        if (n2 == 0) {
            t2 = ec_add(list, t2, -1, 4, -1, EC_BASE_ROOF, rot, 1);
        } else if (n2 == 1) {
            t2 = ec_add(list, t2, -1, 0, -1, EC_SECOND_FLOOR_2, rot, 0);
            t2 = ec_add(list, t2, -1, 8, -1, EC_SECOND_ROOF, rot, 0);
            ec_recursive(st, EC_GEN_TOWER, n + 1, t2, NULL, list, rand);
        } else if (n2 == 2) {
            t2 = ec_add(list, t2, -1, 0, -1, EC_SECOND_FLOOR_2, rot, 0);
            t2 = ec_add(list, t2, -1, 4, -1, EC_THIRD_FLOOR_C, rot, 0);
            t2 = ec_add(list, t2, -1, 8, -1, EC_THIRD_ROOF, rot, 1);
            ec_recursive(st, EC_GEN_TOWER, n + 1, t2, NULL, list, rand);
        }
        return 1;
    }
    case EC_GEN_TOWER: {
        Piece *t2 = parent;
        int a = gr_int(rand, 2);
        int b = gr_int(rand, 2);
        t2 = ec_add(list, t2, 3 + a, -3, 3 + b, EC_TOWER_BASE, rot, 1);
        t2 = ec_add(list, t2, 0, 7, 0, EC_TOWER_PIECE, rot, 1);
        Piece *t3 = gr_int(rand, 3) == 0 ? t2 : NULL;
        int n2 = 1 + gr_int(rand, 3);
        for (int i = 0; i < n2; ++i) {
            t2 = ec_add(list, t2, 0, 4, 0, EC_TOWER_PIECE, rot, 1);
            if (i >= n2 - 1 || !gr_bool(rand)) continue;
            t3 = t2;
        }
        if (t3 != NULL) {
            for (int k = 0; k < 4; k++) {
                if (!gr_bool(rand)) continue;
                const int *tb = EC_TOWER_BRIDGES[k];
                Piece *t4 = ec_add(list, t3, tb[1], tb[2], tb[3], EC_BRIDGE_END, rot_add(rot, tb[0]), 1);
                ec_recursive(st, EC_GEN_TOWER_BRIDGE, n + 1, t4, NULL, list, rand);
            }
            t2 = ec_add(list, t2, -1, 4, -1, EC_TOWER_TOP, rot, 1);
        } else if (n == 7) {
            t2 = ec_add(list, t2, -1, 4, -1, EC_TOWER_TOP, rot, 1);
        } else {
            return ec_recursive(st, EC_GEN_FAT_TOWER, n + 1, t2, NULL, list, rand);
        }
        return 1;
    }
    case EC_GEN_TOWER_BRIDGE: {
        int n2 = gr_int(rand, 4) + 1;
        Piece *t2 = ec_add(list, parent, 0, 0, -4, EC_BRIDGE_PIECE, rot, 1);
        t2->depth = -1;
        int n3 = 0;
        for (int i = 0; i < n2; ++i) {
            if (gr_bool(rand)) {
                t2 = ec_add(list, t2, 0, n3, -4, EC_BRIDGE_PIECE, rot, 1);
                n3 = 0;
                continue;
            }
            if (gr_bool(rand)) t2 = ec_add(list, t2, 0, n3, -4, EC_BRIDGE_STEEP_STAIRS, rot, 1);
            else t2 = ec_add(list, t2, 0, n3, -8, EC_BRIDGE_GENTLE_STAIRS, rot, 1);
            n3 = 4;
        }
        if (st->ship_created || gr_int(rand, 10 - n) != 0) {
            int hoff[3] = {-3, n3 + 1, -11};
            if (!ec_recursive(st, EC_GEN_HOUSE_TOWER, n + 1, t2, hoff, list, rand)) return 0;
        } else {
            int a = gr_int(rand, 8);
            int b = gr_int(rand, 10);
            ec_add(list, t2, -8 + a, n3, -70 + b, EC_SHIP, rot, 1);
            st->ship_created = 1;
        }
        t2 = ec_add(list, t2, 4, n3, 0, EC_BRIDGE_END, rot_add(rot, ROT_CW180), 1);
        t2->depth = -1;
        return 1;
    }
    case EC_GEN_FAT_TOWER: {
        Piece *t2 = ec_add(list, parent, -3, 4, -3, EC_FAT_TOWER_BASE, rot, 1);
        t2 = ec_add(list, t2, 0, 4, 0, EC_FAT_TOWER_MIDDLE, rot, 1);
        for (int i = 0; i < 2 && gr_int(rand, 3) != 0; ++i) {
            t2 = ec_add(list, t2, 0, 8, 0, EC_FAT_TOWER_MIDDLE, rot, 1);
            for (int k = 0; k < 4; k++) {
                if (!gr_bool(rand)) continue;
                const int *tb = EC_FAT_TOWER_BRIDGES[k];
                Piece *t3 = ec_add(list, t2, tb[1], tb[2], tb[3], EC_BRIDGE_END, rot_add(rot, tb[0]), 1);
                ec_recursive(st, EC_GEN_TOWER_BRIDGE, n + 1, t3, NULL, list, rand);
            }
        }
        t2 = ec_add(list, t2, -2, 8, -2, EC_FAT_TOWER_TOP, rot, 1);
        return 1;
    }
    default:
        return 0;
    }
}

/* MapGenEndCity.Start.create */
static Start *endcity_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    Start *s = start_new(ST_ENDCITY, cx, cz);
    JRandom r2;
    jr_seed(&r2, (int64_t)ji_add(cx, ji_mul(cz, 10387313)));
    int rot = gr_int(&r2, 4);
    int y = end_city_y(c->g, cx, cz);
    if (y < 60) {
        s->sizeable = 0;
        return s;
    }
    int bx = ji_add(ji_mul(cx, 16), 8), bz = ji_add(ji_mul(cz, 16), 8);
    /* StructureEndCityPieces.startHouseTower */
    EcState st = {0};
    PieceList *list = &s->pieces;
    Piece *t = ec_template_new(EC_BASE_FLOOR, bx, y, bz, rot, 1);
    plist_add(list, t);
    t = ec_add(list, t, -1, 0, -1, EC_SECOND_FLOOR, rot, 0);
    t = ec_add(list, t, -1, 4, -1, EC_THIRD_FLOOR, rot, 0);
    t = ec_add(list, t, -1, 8, -1, EC_THIRD_ROOF, rot, 1);
    ec_recursive(&st, EC_GEN_TOWER, 1, t, NULL, list, rand);
    start_update_bb(s);
    s->sizeable = 1;
    return s;
}

typedef struct { W *w; JRandom *rand; const SBB *clip; int rot; } EcMarkerCtx;

/* CityTemplate.handleDataMarker */
static void ec_marker(void *ctx, const char *marker, int x, int y, int z) {
    EcMarkerCtx *mc = ctx;
    if (!strncmp(marker, "Chest", 5)) {
        if (sbb_inside(mc->clip, x, y - 1, z)) {
            int id = gw_id(mc->w, x, y - 1, z);
            if (id == B_CHEST || id == 146) gw_set_loot_table(mc->w, x, y - 1, z, "minecraft:chests/end_city_treasure", gr_long(mc->rand));
        }
    } else if (!strncmp(marker, "Sentry", 6)) {
        /* new EntityShulker; setPosition(x + 0.5, y + 0.5, z + 0.5); setAttachmentPos(pos) -- no onInitialSpawn */
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(tag, "id", "minecraft:shulker");
        nbt_add(tag, nbt_pos_list((double)x + 0.5, (double)y + 0.5, (double)z + 0.5));
        nbt_set_int(tag, TAG_INT, "APX", x);
        nbt_set_int(tag, TAG_INT, "APY", y);
        nbt_set_int(tag, TAG_INT, "APZ", z);
        nbt_set_int(tag, TAG_BYTE, "AttachFace", 0);
        /* Vanilla builds this one with new EntityShulker(world) and never reads it from NBT, so COLOR keeps the
         * value entityInit registered: DEFAULT_COLOR = EnumDyeColor.PURPLE, metadata 10. Spawning it through NBT
         * here instead means readEntityFromNBT runs, and a missing "Color" reads as 0 - a white shulker. */
        nbt_set_int(tag, TAG_BYTE, "Color", 10);
        gw_spawn_entity_nbt(mc->w, tag);
    } else if (!strncmp(marker, "Elytra", 6)) {
        /* new EntityItemFrame(world, pos, rotation.rotate(SOUTH)) holding an elytra */
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(tag, "id", "minecraft:item_frame");
        nbt_add(tag, nbt_pos_list((double)x + 0.5, (double)y + 0.5, (double)z + 0.5));
        nbt_set_int(tag, TAG_INT, "TileX", x);
        nbt_set_int(tag, TAG_INT, "TileY", y);
        nbt_set_int(tag, TAG_INT, "TileZ", z);
        nbt_set_int(tag, TAG_BYTE, "Facing", mc->rot & 3); /* SOUTH (0) rotated: NONE 0, CW90 WEST 1, CW180 NORTH 2, CCW90 EAST 3 */
        Nbt *item = nbt_new(TAG_COMPOUND, "Item");
        nbt_set_string(item, "id", "minecraft:elytra");
        nbt_set_int(item, TAG_BYTE, "Count", 1);
        nbt_set_int(item, TAG_SHORT, "Damage", 0);
        nbt_add(tag, item);
        nbt_set_int(tag, TAG_BYTE, "ItemRotation", 0);
        nbt_set_double(tag, TAG_FLOAT, "ItemDropChance", 1.0);
        gw_spawn_entity_nbt(mc->w, tag);
    }
}


static int endcity_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    if (p->kind != PK_EC_TEMPLATE) return 1;
    /* StructureComponentTemplate.addComponentParts */
    Template *t = template_get(c->w, EC_NAMES[EC_NAME(p)], 0);
    Placement ps = placement_default();
    ps.ignore_entities = 1;
    ps.replaced_block = EC_OW(p) ? -1 : B_AIR; /* OVERWRITE: none; INSERT: Blocks.AIR */
    ps.rotation = EC_ROT(p);
    ps.has_bb = 1;
    ps.bb = *clip;
    int x = (int)p->tpl_x, y = (int)p->tpl_y, z = (int)p->tpl_z;
    template_place(c->w, t, x, y, z, &ps, 18);
    EcMarkerCtx mc = {c->w, rand, clip, EC_ROT(p)};
    template_data_blocks_hashed(t, x, y, z, &ps, ec_marker, &mc);
    return 1;
}

#define HAVE_MONUMENT
/* ================================================================== ocean monuments (StructureOceanMonument.StartMonument,
 * StructureOceanMonumentPieces). The MonumentBuilding is the only component of the start (as in vanilla); its
 * childPieces live in the building's extra block (MonChildren) and are generated from the building's
 * addComponentParts. RoomDefinition data a room reads at generation time is captured at construction in v[]:
 *   v[0] = mainDesign (SimpleRoom / WingRoom), v[1] = roomDefinition.index,
 *   v[2..5] = room slots: bits 0-5 hasOpening[facing], bits 6-11 connections[facing] != null. */
enum {
    PK_MON_BUILDING = 500, PK_MON_ENTRY = 501, PK_MON_CORE = 502, PK_MON_DXY = 503, PK_MON_DYZ = 504, PK_MON_DZ = 505,
    PK_MON_DX = 506, PK_MON_DY = 507, PK_MON_SIMPLE_TOP = 508, PK_MON_SIMPLE = 509, PK_MON_WING = 510, PK_MON_PENTHOUSE = 511
};

#define MON_ROUGH LEG(B_PRISMARINE, 0)
#define MON_BRICKS LEG(B_PRISMARINE, 1)
#define MON_DARK LEG(B_PRISMARINE, 2)
#define MON_DOT MON_BRICKS
#define MON_LANTERN LEG(B_SEA_LANTERN, 0)
#define MON_WATER LEG(B_WATER, 0)

typedef struct {
    int count;
    Piece items[];
} MonChildren;

/* ---- RoomDefinition graph ---- */
#define MON_NROOMS 78 /* 0..74 grid, 75 = index 1003 (top), 76 = 1001 (left wing), 77 = 1002 (right wing) */
typedef struct {
    int exists;
    int index;
    int conn[6];
    int open[6];
    int claimed, is_source;
    int scan;
} MonRoom;

static inline int mon_room_index(int x, int y, int z) { return y * 25 + z * 5 + x; }

static void mon_set_connection(MonRoom *r, int a, int f, int b) {
    r[a].conn[f] = b;
    r[b].conn[fac_opposite(f)] = a;
}
static void mon_update_openings(MonRoom *r, int a) {
    for (int i = 0; i < 6; i++) r[a].open[i] = r[a].conn[i] >= 0;
}
static int mon_find_source(MonRoom *r, int a, int n) {
    if (r[a].is_source) return 1;
    r[a].scan = n;
    for (int i = 0; i < 6; i++) {
        int c = r[a].conn[i];
        if (c < 0 || !r[a].open[i] || r[c].scan == n || !mon_find_source(r, c, n)) continue;
        return 1;
    }
    return 0;
}
static int mon_room_mask(const MonRoom *r, int a) {
    if (a < 0) return 0;
    int m = 0;
    for (int i = 0; i < 6; i++) {
        if (r[a].open[i]) m |= 1 << i;
        if (r[a].conn[i] >= 0) m |= 1 << (6 + i);
    }
    return m;
}
#define MON_OPEN(m, f) (((m) >> (f)) & 1)
#define MON_HASCONN(m, f) (((m) >> (6 + (f))) & 1)

/* MonumentBuilding.generateRoomGraph: fills r and the returned list (shuffled grid rooms + 1003, 1001, 1002) */
static int mon_generate_room_graph(MonRoom *r, JRandom *rand, int *list, int *core_out) {
    for (int i = 0; i < MON_NROOMS; i++) {
        memset(&r[i], 0, sizeof r[i]);
        for (int f = 0; f < 6; f++) r[i].conn[f] = -1;
    }
    for (int x = 0; x < 5; x++)
        for (int z = 0; z < 4; z++) {
            int k = mon_room_index(x, 0, z);
            r[k].exists = 1;
            r[k].index = k;
        }
    for (int x = 0; x < 5; x++)
        for (int z = 0; z < 4; z++) {
            int k = mon_room_index(x, 1, z);
            r[k].exists = 1;
            r[k].index = k;
        }
    for (int x = 1; x < 4; x++)
        for (int z = 0; z < 2; z++) {
            int k = mon_room_index(x, 2, z);
            r[k].exists = 1;
            r[k].index = k;
        }
    int source = mon_room_index(2, 0, 0);
    for (int x = 0; x < 5; x++)
        for (int z = 0; z < 5; z++)
            for (int y = 0; y < 3; y++) {
                int k = mon_room_index(x, y, z);
                if (!r[k].exists) continue;
                for (int f = 0; f < 6; f++) {
                    int nx = x + FDX[f], ny = y + FDY[f], nz = z + FDZ[f];
                    if (nx < 0 || nx >= 5 || nz < 0 || nz >= 5 || ny < 0 || ny >= 3) continue;
                    int k2 = mon_room_index(nx, ny, nz);
                    if (!r[k2].exists) continue;
                    if (nz == z) mon_set_connection(r, k, f, k2);
                    else mon_set_connection(r, k, fac_opposite(f), k2);
                }
            }
    const int top = 75, left = 76, right = 77;
    r[top].exists = r[left].exists = r[right].exists = 1;
    r[top].index = 1003;
    r[left].index = 1001;
    r[right].index = 1002;
    mon_set_connection(r, mon_room_index(2, 2, 0), F_UP, top);
    mon_set_connection(r, mon_room_index(0, 1, 0), F_SOUTH, left);
    mon_set_connection(r, mon_room_index(4, 1, 0), F_SOUTH, right);
    r[top].claimed = r[left].claimed = r[right].claimed = 1;
    r[source].is_source = 1;
    int core = mon_room_index(gr_int(rand, 4), 0, 2);
    *core_out = core;
    r[core].claimed = 1;
    int ce = r[core].conn[F_EAST], cn = r[core].conn[F_NORTH], cu = r[core].conn[F_UP];
    r[ce].claimed = 1;
    r[cn].claimed = 1;
    r[r[ce].conn[F_NORTH]].claimed = 1;
    r[cu].claimed = 1;
    r[r[ce].conn[F_UP]].claimed = 1;
    r[r[cn].conn[F_UP]].claimed = 1;
    r[r[r[ce].conn[F_NORTH]].conn[F_UP]].claimed = 1;
    int n = 0;
    for (int i = 0; i < 75; i++) {
        if (!r[i].exists) continue;
        mon_update_openings(r, i);
        list[n++] = i;
    }
    mon_update_openings(r, top);
    /* Collections.shuffle(list, random) */
    for (int i = n; i > 1; i--) {
        int j = gr_int(rand, i);
        int t = list[i - 1];
        list[i - 1] = list[j];
        list[j] = t;
    }
    int n9 = 1;
    for (int li = 0; li < n; li++) {
        int a = list[li];
        int n10 = 0;
        for (int n3 = 0; n10 < 2 && n3 < 5; ++n3) {
            int f = gr_int(rand, 6);
            if (!r[a].open[f]) continue;
            int o = fac_opposite(f);
            int b = r[a].conn[f];
            r[a].open[f] = 0;
            r[b].open[o] = 0;
            int ok = mon_find_source(r, a, n9++);
            if (ok) ok = mon_find_source(r, b, n9++);
            if (ok) {
                ++n10;
                continue;
            }
            r[a].open[f] = 1;
            r[b].open[o] = 1;
        }
    }
    list[n++] = top;
    list[n++] = left;
    list[n++] = right;
    return n;
}

/* Piece(int, EnumFacing, RoomDefinition, sx, sy, sz) */
static void mon_room_piece(Piece *c, int kind, int facing, const MonRoom *r, int room, int sx, int sy, int sz) {
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->depth = 1;
    piece_set_facing(c, facing);
    int idx = r[room].index;
    int x = idx % 5, z = idx / 5 % 5, y = idx / 25;
    if (facing == F_NORTH || facing == F_SOUTH) c->bb = sbb(0, 0, 0, sx * 8 - 1, sy * 4 - 1, sz * 8 - 1);
    else c->bb = sbb(0, 0, 0, sz * 8 - 1, sy * 4 - 1, sx * 8 - 1);
    switch (facing) {
    case F_NORTH: sbb_offset(&c->bb, x * 8, y * 4, -(z + sz) * 8 + 1); break;
    case F_SOUTH: sbb_offset(&c->bb, x * 8, y * 4, z * 8); break;
    case F_WEST: sbb_offset(&c->bb, -(z + sz) * 8 + 1, y * 4, x * 8); break;
    default: sbb_offset(&c->bb, z * 8, y * 4, x * 8); break;
    }
    c->v[1] = idx;
    c->v[2] = mon_room_mask(r, room);
}

/* Piece(EnumFacing, StructureBoundingBox) */
static void mon_box_piece(Piece *c, int kind, int facing, SBB bb) {
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->depth = 1;
    piece_set_facing(c, facing);
    c->bb = bb;
}

/* StructureBoundingBox.createProper */
static SBB mon_proper(int x0, int y0, int z0, int x1, int y1, int z1) {
    return sbb(x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, z0 < z1 ? z0 : z1, x0 > x1 ? x0 : x1, y0 > y1 ? y0 : y1, z0 > z1 ? z0 : z1);
}

#define MON_MAX_CHILDREN 96

/* MonumentBuilding(Random, x, z, facing) */
static Piece *mon_building_new(JRandom *rand, int bx, int bz, int facing) {
    Piece *p = piece_new(PK_MON_BUILDING, 0);
    piece_set_facing(p, facing);
    p->bb = sbb(bx, 39, bz, bx + 58 - 1, 61, bz + 58 - 1);
    MonRoom r[MON_NROOMS];
    int list[MON_NROOMS];
    int core;
    int nlist = mon_generate_room_graph(r, rand, list, &core);
    int source = mon_room_index(2, 0, 0);
    MonChildren *ch = xcalloc(1, sizeof(MonChildren) + sizeof(Piece) * MON_MAX_CHILDREN);
    Piece *kids = ch->items;
    int nk = 0;
    r[source].claimed = 1;
    mon_room_piece(&kids[nk++], PK_MON_ENTRY, facing, r, source, 1, 1, 1);
    mon_room_piece(&kids[nk++], PK_MON_CORE, facing, r, core, 2, 2, 2);
    for (int li = 0; li < nlist; li++) {
        int a = list[li];
        if (r[a].claimed || r[a].index >= 75) continue;
        Piece *c = &kids[nk];
        /* XYDoubleRoomFitHelper */
        if (r[a].open[F_EAST] && !r[r[a].conn[F_EAST]].claimed && r[a].open[F_UP] && !r[r[a].conn[F_UP]].claimed &&
            r[r[a].conn[F_EAST]].open[F_UP] && !r[r[r[a].conn[F_EAST]].conn[F_UP]].claimed) {
            int e = r[a].conn[F_EAST], u = r[a].conn[F_UP], eu = r[e].conn[F_UP];
            r[a].claimed = 1;
            r[e].claimed = 1;
            r[u].claimed = 1;
            r[eu].claimed = 1;
            mon_room_piece(c, PK_MON_DXY, facing, r, a, 2, 2, 1);
            c->v[3] = mon_room_mask(r, e);
            c->v[4] = mon_room_mask(r, u);
            c->v[5] = mon_room_mask(r, eu);
            nk++;
            continue;
        }
        /* YZDoubleRoomFitHelper */
        if (r[a].open[F_NORTH] && !r[r[a].conn[F_NORTH]].claimed && r[a].open[F_UP] && !r[r[a].conn[F_UP]].claimed &&
            r[r[a].conn[F_NORTH]].open[F_UP] && !r[r[r[a].conn[F_NORTH]].conn[F_UP]].claimed) {
            int nn = r[a].conn[F_NORTH], u = r[a].conn[F_UP], nu = r[nn].conn[F_UP];
            r[a].claimed = 1;
            r[nn].claimed = 1;
            r[u].claimed = 1;
            r[nu].claimed = 1;
            mon_room_piece(c, PK_MON_DYZ, facing, r, a, 1, 2, 2);
            c->v[3] = mon_room_mask(r, nn);
            c->v[4] = mon_room_mask(r, nu);
            c->v[5] = mon_room_mask(r, u);
            nk++;
            continue;
        }
        /* ZDoubleRoomFitHelper */
        if (r[a].open[F_NORTH] && !r[r[a].conn[F_NORTH]].claimed) {
            int a2 = a;
            if (!r[a].open[F_NORTH] || r[r[a].conn[F_NORTH]].claimed) a2 = r[a].conn[F_SOUTH];
            r[a2].claimed = 1;
            r[r[a2].conn[F_NORTH]].claimed = 1;
            mon_room_piece(c, PK_MON_DZ, facing, r, a2, 1, 1, 2);
            c->v[3] = mon_room_mask(r, r[a2].conn[F_NORTH]);
            nk++;
            continue;
        }
        /* XDoubleRoomFitHelper */
        if (r[a].open[F_EAST] && !r[r[a].conn[F_EAST]].claimed) {
            r[a].claimed = 1;
            r[r[a].conn[F_EAST]].claimed = 1;
            mon_room_piece(c, PK_MON_DX, facing, r, a, 2, 1, 1);
            c->v[3] = mon_room_mask(r, r[a].conn[F_EAST]);
            nk++;
            continue;
        }
        /* YDoubleRoomFitHelper */
        if (r[a].open[F_UP] && !r[r[a].conn[F_UP]].claimed) {
            r[a].claimed = 1;
            r[r[a].conn[F_UP]].claimed = 1;
            mon_room_piece(c, PK_MON_DY, facing, r, a, 1, 2, 1);
            c->v[3] = mon_room_mask(r, r[a].conn[F_UP]);
            nk++;
            continue;
        }
        /* FitSimpleRoomTopHelper */
        if (!r[a].open[F_WEST] && !r[a].open[F_EAST] && !r[a].open[F_NORTH] && !r[a].open[F_SOUTH] && !r[a].open[F_UP]) {
            r[a].claimed = 1;
            mon_room_piece(c, PK_MON_SIMPLE_TOP, facing, r, a, 1, 1, 1);
            nk++;
            continue;
        }
        /* FitSimpleRoomHelper */
        r[a].claimed = 1;
        mon_room_piece(c, PK_MON_SIMPLE, facing, r, a, 1, 1, 1);
        c->v[0] = gr_int(rand, 3);
        nk++;
    }
    int oy = p->bb.y0;
    int ox = px(p, 9, 22), oz = pz(p, 9, 22);
    for (int i = 0; i < nk; i++) sbb_offset(&kids[i].bb, ox, oy, oz);
    SBB b1 = mon_proper(px(p, 1, 1), py(p, 1), pz(p, 1, 1), px(p, 23, 21), py(p, 8), pz(p, 23, 21));
    SBB b2 = mon_proper(px(p, 34, 1), py(p, 1), pz(p, 34, 1), px(p, 56, 21), py(p, 8), pz(p, 56, 21));
    SBB b3 = mon_proper(px(p, 22, 22), py(p, 13), pz(p, 22, 22), px(p, 35, 35), py(p, 17), pz(p, 35, 35));
    int n6 = gr_next(rand);
    mon_box_piece(&kids[nk], PK_MON_WING, facing, b1);
    kids[nk++].v[0] = n6 & 1;
    n6 = ji_add(n6, 1);
    mon_box_piece(&kids[nk], PK_MON_WING, facing, b2);
    kids[nk++].v[0] = n6 & 1;
    mon_box_piece(&kids[nk], PK_MON_PENTHOUSE, facing, b3);
    nk++;
    ch->count = nk;
    p->extra = ch;
    return p;
}

/* StartMonument.create */
static Start *monument_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    int64_t seed = c->g->seed;
    jr_seed(rand, seed);
    int64_t l = gr_long(rand);
    int64_t l2 = gr_long(rand);
    int64_t l3 = jl_mul((int64_t)cx, l);
    int64_t l4 = jl_mul((int64_t)cz, l2);
    jr_seed(rand, l3 ^ l4 ^ seed);
    int bx = cx * 16 + 8 - 29, bz = cz * 16 + 8 - 29;
    int facing = HPLANE[gr_int(rand, 4)];
    Start *s = start_new(ST_MONUMENT, cx, cz);
    plist_add(&s->pieces, mon_building_new(rand, bx, bz, facing));
    start_update_bb(s);
    s->created = 1;
    return s;
}

/* ---- Piece helpers ---- */
#define MON_F(x0, y0, z0, x1, y1, z1, st) pfill(w, p, clip, x0, y0, z0, x1, y1, z1, st, st, 0)
#define MON_S(st, x, y, z) pset(w, p, st, x, y, z, clip)
#define MON_WB(x0, y0, z0, x1, y1, z1) mon_water_box(c, p, clip, x0, y0, z0, x1, y1, z1)
#define MON_FILLONLY(x0, y0, z0, x1, y1, z1, st) mon_box_fill_only(w, p, clip, x0, y0, z0, x1, y1, z1, st)

/* Piece.generateWaterBox (bl == false at every call site) */
static void mon_water_box(SCtx *c, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1) {
    W *w = c->w;
    int sea = c->g->sea_level;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) {
                if (py(p, y) >= sea) pset(w, p, 0, x, y, z, clip);
                else pset(w, p, MON_WATER, x, y, z, clip);
            }
}

/* Piece.generateBoxOnFillOnly */
static void mon_box_fill_only(W *w, const Piece *p, const SBB *clip, int x0, int y0, int z0, int x1, int y1, int z1, uint16_t st) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            for (int z = z0; z <= z1; z++) {
                if (pget(w, p, x, y, z, clip) != MON_WATER) continue;
                pset(w, p, st, x, y, z, clip);
            }
}

/* Piece.generateDefaultFloor */
static void mon_default_floor(W *w, const Piece *p, const SBB *clip, int n, int n2, int bl) {
    if (bl) {
        MON_F(n + 0, 0, n2 + 0, n + 2, 0, n2 + 8 - 1, MON_ROUGH);
        MON_F(n + 5, 0, n2 + 0, n + 8 - 1, 0, n2 + 8 - 1, MON_ROUGH);
        MON_F(n + 3, 0, n2 + 0, n + 4, 0, n2 + 2, MON_ROUGH);
        MON_F(n + 3, 0, n2 + 5, n + 4, 0, n2 + 8 - 1, MON_ROUGH);
        MON_F(n + 3, 0, n2 + 2, n + 4, 0, n2 + 2, MON_BRICKS);
        MON_F(n + 3, 0, n2 + 5, n + 4, 0, n2 + 5, MON_BRICKS);
        MON_F(n + 2, 0, n2 + 3, n + 2, 0, n2 + 4, MON_BRICKS);
        MON_F(n + 5, 0, n2 + 3, n + 5, 0, n2 + 4, MON_BRICKS);
    } else {
        MON_F(n + 0, 0, n2 + 0, n + 8 - 1, 0, n2 + 8 - 1, MON_ROUGH);
    }
}

/* Piece.doesChunkIntersect */
static int mon_chunk_intersects(const Piece *p, const SBB *clip, int x0, int z0, int x1, int z1) {
    int a = px(p, x0, z0), b = pz(p, x0, z0), cc = px(p, x1, z1), d = pz(p, x1, z1);
    return sbb_intersects_xz(clip, a < cc ? a : cc, b < d ? b : d, a > cc ? a : cc, b > d ? b : d);
}

/* ---- MonumentBuilding ---- */
static void mon_gen_wing(SCtx *c, const Piece *p, const SBB *clip, int bl, int n) {
    W *w = c->w;
    if (!mon_chunk_intersects(p, clip, n, 0, n + 23, 20)) return;
    MON_F(n + 0, 0, 0, n + 24, 0, 20, MON_ROUGH);
    MON_WB(n + 0, 1, 0, n + 24, 10, 20);
    for (int k = 0; k < 4; ++k) {
        MON_F(n + k, k + 1, k, n + k, k + 1, 20, MON_BRICKS);
        MON_F(n + k + 7, k + 5, k + 7, n + k + 7, k + 5, 20, MON_BRICKS);
        MON_F(n + 17 - k, k + 5, k + 7, n + 17 - k, k + 5, 20, MON_BRICKS);
        MON_F(n + 24 - k, k + 1, k, n + 24 - k, k + 1, 20, MON_BRICKS);
        MON_F(n + k + 1, k + 1, k, n + 23 - k, k + 1, k, MON_BRICKS);
        MON_F(n + k + 8, k + 5, k + 7, n + 16 - k, k + 5, k + 7, MON_BRICKS);
    }
    MON_F(n + 4, 4, 4, n + 6, 4, 20, MON_ROUGH);
    MON_F(n + 7, 4, 4, n + 17, 4, 6, MON_ROUGH);
    MON_F(n + 18, 4, 4, n + 20, 4, 20, MON_ROUGH);
    MON_F(n + 11, 8, 11, n + 13, 8, 20, MON_ROUGH);
    MON_S(MON_DOT, n + 12, 9, 12);
    MON_S(MON_DOT, n + 12, 9, 15);
    MON_S(MON_DOT, n + 12, 9, 18);
    int n4 = n + (bl ? 19 : 5);
    int n5 = n + (bl ? 5 : 19);
    for (int k = 20; k >= 5; k -= 3) MON_S(MON_DOT, n4, 5, k);
    for (int k = 19; k >= 7; k -= 3) MON_S(MON_DOT, n5, 5, k);
    for (int k = 0; k < 4; ++k) {
        int n6 = bl ? n + (24 - (17 - k * 3)) : n + 17 - k * 3;
        MON_S(MON_DOT, n6, 5, 5);
    }
    MON_S(MON_DOT, n5, 5, 5);
    MON_F(n + 11, 1, 12, n + 13, 7, 12, MON_ROUGH);
    MON_F(n + 12, 1, 11, n + 12, 7, 13, MON_ROUGH);
}

static void mon_gen_entrance_archs(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!mon_chunk_intersects(p, clip, 22, 5, 35, 17)) return;
    MON_WB(25, 0, 0, 32, 8, 20);
    for (int i = 0; i < 4; ++i) {
        MON_F(24, 2, 5 + i * 4, 24, 4, 5 + i * 4, MON_BRICKS);
        MON_F(22, 4, 5 + i * 4, 23, 4, 5 + i * 4, MON_BRICKS);
        MON_S(MON_BRICKS, 25, 5, 5 + i * 4);
        MON_S(MON_BRICKS, 26, 6, 5 + i * 4);
        MON_S(MON_LANTERN, 26, 5, 5 + i * 4);
        MON_F(33, 2, 5 + i * 4, 33, 4, 5 + i * 4, MON_BRICKS);
        MON_F(34, 4, 5 + i * 4, 35, 4, 5 + i * 4, MON_BRICKS);
        MON_S(MON_BRICKS, 32, 5, 5 + i * 4);
        MON_S(MON_BRICKS, 31, 6, 5 + i * 4);
        MON_S(MON_LANTERN, 31, 5, 5 + i * 4);
        MON_F(27, 6, 5 + i * 4, 30, 6, 5 + i * 4, MON_ROUGH);
    }
}

static void mon_gen_entrance_wall(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!mon_chunk_intersects(p, clip, 15, 20, 42, 21)) return;
    MON_F(15, 0, 21, 42, 0, 21, MON_ROUGH);
    MON_WB(26, 1, 21, 31, 3, 21);
    MON_F(21, 12, 21, 36, 12, 21, MON_ROUGH);
    MON_F(17, 11, 21, 40, 11, 21, MON_ROUGH);
    MON_F(16, 10, 21, 41, 10, 21, MON_ROUGH);
    MON_F(15, 7, 21, 42, 9, 21, MON_ROUGH);
    MON_F(16, 6, 21, 41, 6, 21, MON_ROUGH);
    MON_F(17, 5, 21, 40, 5, 21, MON_ROUGH);
    MON_F(21, 4, 21, 36, 4, 21, MON_ROUGH);
    MON_F(22, 3, 21, 26, 3, 21, MON_ROUGH);
    MON_F(31, 3, 21, 35, 3, 21, MON_ROUGH);
    MON_F(23, 2, 21, 25, 2, 21, MON_ROUGH);
    MON_F(32, 2, 21, 34, 2, 21, MON_ROUGH);
    MON_F(28, 4, 20, 29, 4, 21, MON_BRICKS);
    MON_S(MON_BRICKS, 27, 3, 21);
    MON_S(MON_BRICKS, 30, 3, 21);
    MON_S(MON_BRICKS, 26, 2, 21);
    MON_S(MON_BRICKS, 31, 2, 21);
    MON_S(MON_BRICKS, 25, 1, 21);
    MON_S(MON_BRICKS, 32, 1, 21);
    for (int n = 0; n < 7; ++n) {
        MON_S(MON_DARK, 28 - n, 6 + n, 21);
        MON_S(MON_DARK, 29 + n, 6 + n, 21);
    }
    for (int n = 0; n < 4; ++n) {
        MON_S(MON_DARK, 28 - n, 9 + n, 21);
        MON_S(MON_DARK, 29 + n, 9 + n, 21);
    }
    MON_S(MON_DARK, 28, 12, 21);
    MON_S(MON_DARK, 29, 12, 21);
    for (int n = 0; n < 3; ++n) {
        MON_S(MON_DARK, 22 - n * 2, 8, 21);
        MON_S(MON_DARK, 22 - n * 2, 9, 21);
        MON_S(MON_DARK, 35 + n * 2, 8, 21);
        MON_S(MON_DARK, 35 + n * 2, 9, 21);
    }
    MON_WB(15, 13, 21, 42, 15, 21);
    MON_WB(15, 1, 21, 15, 6, 21);
    MON_WB(16, 1, 21, 16, 5, 21);
    MON_WB(17, 1, 21, 20, 4, 21);
    MON_WB(21, 1, 21, 21, 3, 21);
    MON_WB(22, 1, 21, 22, 2, 21);
    MON_WB(23, 1, 21, 24, 1, 21);
    MON_WB(42, 1, 21, 42, 6, 21);
    MON_WB(41, 1, 21, 41, 5, 21);
    MON_WB(37, 1, 21, 40, 4, 21);
    MON_WB(36, 1, 21, 36, 3, 21);
    MON_WB(33, 1, 21, 34, 1, 21);
    MON_WB(35, 1, 21, 35, 2, 21);
}

static void mon_gen_roof(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    if (!mon_chunk_intersects(p, clip, 21, 21, 36, 36)) return;
    MON_F(21, 0, 22, 36, 0, 36, MON_ROUGH);
    MON_WB(21, 1, 22, 36, 23, 36);
    for (int i = 0; i < 4; ++i) {
        MON_F(21 + i, 13 + i, 21 + i, 36 - i, 13 + i, 21 + i, MON_BRICKS);
        MON_F(21 + i, 13 + i, 36 - i, 36 - i, 13 + i, 36 - i, MON_BRICKS);
        MON_F(21 + i, 13 + i, 22 + i, 21 + i, 13 + i, 35 - i, MON_BRICKS);
        MON_F(36 - i, 13 + i, 22 + i, 36 - i, 13 + i, 35 - i, MON_BRICKS);
    }
    MON_F(25, 16, 25, 32, 16, 32, MON_ROUGH);
    MON_F(25, 17, 25, 25, 19, 25, MON_BRICKS);
    MON_F(32, 17, 25, 32, 19, 25, MON_BRICKS);
    MON_F(25, 17, 32, 25, 19, 32, MON_BRICKS);
    MON_F(32, 17, 32, 32, 19, 32, MON_BRICKS);
    MON_S(MON_BRICKS, 26, 20, 26);
    MON_S(MON_BRICKS, 27, 21, 27);
    MON_S(MON_LANTERN, 27, 20, 27);
    MON_S(MON_BRICKS, 26, 20, 31);
    MON_S(MON_BRICKS, 27, 21, 30);
    MON_S(MON_LANTERN, 27, 20, 30);
    MON_S(MON_BRICKS, 31, 20, 31);
    MON_S(MON_BRICKS, 30, 21, 30);
    MON_S(MON_LANTERN, 30, 20, 30);
    MON_S(MON_BRICKS, 31, 20, 26);
    MON_S(MON_BRICKS, 30, 21, 27);
    MON_S(MON_LANTERN, 30, 20, 27);
    MON_F(28, 21, 27, 29, 21, 27, MON_ROUGH);
    MON_F(27, 21, 28, 27, 21, 29, MON_ROUGH);
    MON_F(28, 21, 30, 29, 21, 30, MON_ROUGH);
    MON_F(30, 21, 28, 30, 21, 29, MON_ROUGH);
}

static void mon_gen_lower_wall(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    if (mon_chunk_intersects(p, clip, 0, 21, 6, 58)) {
        MON_F(0, 0, 21, 6, 0, 57, MON_ROUGH);
        MON_WB(0, 1, 21, 6, 7, 57);
        MON_F(4, 4, 21, 6, 4, 53, MON_ROUGH);
        for (n = 0; n < 4; ++n) MON_F(n, n + 1, 21, n, n + 1, 57 - n, MON_BRICKS);
        for (n = 23; n < 53; n += 3) MON_S(MON_DOT, 5, 5, n);
        MON_S(MON_DOT, 5, 5, 52);
        for (n = 0; n < 4; ++n) MON_F(n, n + 1, 21, n, n + 1, 57 - n, MON_BRICKS);
        MON_F(4, 1, 52, 6, 3, 52, MON_ROUGH);
        MON_F(5, 1, 51, 5, 3, 53, MON_ROUGH);
    }
    if (mon_chunk_intersects(p, clip, 51, 21, 58, 58)) {
        MON_F(51, 0, 21, 57, 0, 57, MON_ROUGH);
        MON_WB(51, 1, 21, 57, 7, 57);
        MON_F(51, 4, 21, 53, 4, 53, MON_ROUGH);
        for (n = 0; n < 4; ++n) MON_F(57 - n, n + 1, 21, 57 - n, n + 1, 57 - n, MON_BRICKS);
        for (n = 23; n < 53; n += 3) MON_S(MON_DOT, 52, 5, n);
        MON_S(MON_DOT, 52, 5, 52);
        MON_F(51, 1, 52, 53, 3, 52, MON_ROUGH);
        MON_F(52, 1, 51, 52, 3, 53, MON_ROUGH);
    }
    if (mon_chunk_intersects(p, clip, 0, 51, 57, 57)) {
        MON_F(7, 0, 51, 50, 0, 57, MON_ROUGH);
        MON_WB(7, 1, 51, 50, 10, 57);
        for (n = 0; n < 4; ++n) MON_F(n + 1, n + 1, 57 - n, 56 - n, n + 1, 57 - n, MON_BRICKS);
    }
}

static void mon_gen_middle_wall(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    if (mon_chunk_intersects(p, clip, 7, 21, 13, 50)) {
        MON_F(7, 0, 21, 13, 0, 50, MON_ROUGH);
        MON_WB(7, 1, 21, 13, 10, 50);
        MON_F(11, 8, 21, 13, 8, 53, MON_ROUGH);
        for (n = 0; n < 4; ++n) MON_F(n + 7, n + 5, 21, n + 7, n + 5, 54, MON_BRICKS);
        for (n = 21; n <= 45; n += 3) MON_S(MON_DOT, 12, 9, n);
    }
    if (mon_chunk_intersects(p, clip, 44, 21, 50, 54)) {
        MON_F(44, 0, 21, 50, 0, 50, MON_ROUGH);
        MON_WB(44, 1, 21, 50, 10, 50);
        MON_F(44, 8, 21, 46, 8, 53, MON_ROUGH);
        for (n = 0; n < 4; ++n) MON_F(50 - n, n + 5, 21, 50 - n, n + 5, 54, MON_BRICKS);
        for (n = 21; n <= 45; n += 3) MON_S(MON_DOT, 45, 9, n);
    }
    if (mon_chunk_intersects(p, clip, 8, 44, 49, 54)) {
        MON_F(14, 0, 44, 43, 0, 50, MON_ROUGH);
        MON_WB(14, 1, 44, 43, 10, 50);
        for (n = 12; n <= 45; n += 3) {
            MON_S(MON_DOT, n, 9, 45);
            MON_S(MON_DOT, n, 9, 52);
            if (n != 12 && n != 18 && n != 24 && n != 33 && n != 39 && n != 45) continue;
            MON_S(MON_DOT, n, 9, 47);
            MON_S(MON_DOT, n, 9, 50);
            MON_S(MON_DOT, n, 10, 45);
            MON_S(MON_DOT, n, 10, 46);
            MON_S(MON_DOT, n, 10, 51);
            MON_S(MON_DOT, n, 10, 52);
            MON_S(MON_DOT, n, 11, 47);
            MON_S(MON_DOT, n, 11, 50);
            MON_S(MON_DOT, n, 12, 48);
            MON_S(MON_DOT, n, 12, 49);
        }
        for (n = 0; n < 3; ++n) MON_F(8 + n, 5 + n, 54, 49 - n, 5 + n, 54, MON_ROUGH);
        MON_F(11, 8, 54, 46, 8, 54, MON_BRICKS);
        MON_F(14, 8, 44, 43, 8, 53, MON_ROUGH);
    }
}

static void mon_gen_upper_wall(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    if (mon_chunk_intersects(p, clip, 14, 21, 20, 43)) {
        MON_F(14, 0, 21, 20, 0, 43, MON_ROUGH);
        MON_WB(14, 1, 22, 20, 14, 43);
        MON_F(18, 12, 22, 20, 12, 39, MON_ROUGH);
        MON_F(18, 12, 21, 20, 12, 21, MON_BRICKS);
        for (n = 0; n < 4; ++n) MON_F(n + 14, n + 9, 21, n + 14, n + 9, 43 - n, MON_BRICKS);
        for (n = 23; n <= 39; n += 3) MON_S(MON_DOT, 19, 13, n);
    }
    if (mon_chunk_intersects(p, clip, 37, 21, 43, 43)) {
        MON_F(37, 0, 21, 43, 0, 43, MON_ROUGH);
        MON_WB(37, 1, 22, 43, 14, 43);
        MON_F(37, 12, 22, 39, 12, 39, MON_ROUGH);
        MON_F(37, 12, 21, 39, 12, 21, MON_BRICKS);
        for (n = 0; n < 4; ++n) MON_F(43 - n, n + 9, 21, 43 - n, n + 9, 43 - n, MON_BRICKS);
        for (n = 23; n <= 39; n += 3) MON_S(MON_DOT, 38, 13, n);
    }
    if (mon_chunk_intersects(p, clip, 15, 37, 42, 43)) {
        MON_F(21, 0, 37, 36, 0, 43, MON_ROUGH);
        MON_WB(21, 1, 37, 36, 14, 43);
        MON_F(21, 12, 37, 36, 12, 39, MON_ROUGH);
        for (n = 0; n < 4; ++n) MON_F(15 + n, n + 9, 43 - n, 42 - n, n + 9, 43 - n, MON_BRICKS);
        for (n = 21; n <= 36; n += 3) MON_S(MON_DOT, n, 13, 38);
    }
}

/* ---- child rooms ---- */
/* StructureOceanMonumentPieces.Piece.spawnElder: spawned by whichever chunk's population covers the spot */
static void mon_spawn_elder(SCtx *c, const Piece *p, const SBB *clip, int x, int y, int z) {
    int wx = px(p, x, z), wy = py(p, y), wz = pz(p, x, z);
    if (sbb_inside(clip, wx, wy, wz)) gw_spawn_structure_mob(c->w, "elder_guardian", (double)wx + 0.5, (double)wy, (double)wz + 0.5, -1);
}

static void mon_penthouse(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    MON_F(2, -1, 2, 11, -1, 11, MON_BRICKS);
    MON_F(0, -1, 0, 1, -1, 11, MON_ROUGH);
    MON_F(12, -1, 0, 13, -1, 11, MON_ROUGH);
    MON_F(2, -1, 0, 11, -1, 1, MON_ROUGH);
    MON_F(2, -1, 12, 11, -1, 13, MON_ROUGH);
    MON_F(0, 0, 0, 0, 0, 13, MON_BRICKS);
    MON_F(13, 0, 0, 13, 0, 13, MON_BRICKS);
    MON_F(1, 0, 0, 12, 0, 0, MON_BRICKS);
    MON_F(1, 0, 13, 12, 0, 13, MON_BRICKS);
    for (n = 2; n <= 11; n += 3) {
        MON_S(MON_LANTERN, 0, 0, n);
        MON_S(MON_LANTERN, 13, 0, n);
        MON_S(MON_LANTERN, n, 0, 0);
    }
    MON_F(2, 0, 3, 4, 0, 9, MON_BRICKS);
    MON_F(9, 0, 3, 11, 0, 9, MON_BRICKS);
    MON_F(4, 0, 9, 9, 0, 11, MON_BRICKS);
    MON_S(MON_BRICKS, 5, 0, 8);
    MON_S(MON_BRICKS, 8, 0, 8);
    MON_S(MON_BRICKS, 10, 0, 10);
    MON_S(MON_BRICKS, 3, 0, 10);
    MON_F(3, 0, 3, 3, 0, 7, MON_DARK);
    MON_F(10, 0, 3, 10, 0, 7, MON_DARK);
    MON_F(6, 0, 10, 7, 0, 10, MON_DARK);
    n = 3;
    for (int i = 0; i < 2; ++i) {
        for (int j = 2; j <= 8; j += 3) MON_F(n, 0, j, n, 2, j, MON_BRICKS);
        n = 10;
    }
    MON_F(5, 0, 10, 5, 2, 10, MON_BRICKS);
    MON_F(8, 0, 10, 8, 2, 10, MON_BRICKS);
    MON_F(6, -1, 7, 7, -1, 8, MON_DARK);
    MON_WB(6, -1, 3, 7, -1, 4);
    mon_spawn_elder(c, p, clip, 6, 1, 6);
}

static void mon_wing_room(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    if (p->v[0] == 0) {
        for (n = 0; n < 4; ++n) MON_F(10 - n, 3 - n, 20 - n, 12 + n, 3 - n, 20, MON_BRICKS);
        MON_F(7, 0, 6, 15, 0, 16, MON_BRICKS);
        MON_F(6, 0, 6, 6, 3, 20, MON_BRICKS);
        MON_F(16, 0, 6, 16, 3, 20, MON_BRICKS);
        MON_F(7, 1, 7, 7, 1, 20, MON_BRICKS);
        MON_F(15, 1, 7, 15, 1, 20, MON_BRICKS);
        MON_F(7, 1, 6, 9, 3, 6, MON_BRICKS);
        MON_F(13, 1, 6, 15, 3, 6, MON_BRICKS);
        MON_F(8, 1, 7, 9, 1, 7, MON_BRICKS);
        MON_F(13, 1, 7, 14, 1, 7, MON_BRICKS);
        MON_F(9, 0, 5, 13, 0, 5, MON_BRICKS);
        MON_F(10, 0, 7, 12, 0, 7, MON_DARK);
        MON_F(8, 0, 10, 8, 0, 12, MON_DARK);
        MON_F(14, 0, 10, 14, 0, 12, MON_DARK);
        for (n = 18; n >= 7; n -= 3) {
            MON_S(MON_LANTERN, 6, 3, n);
            MON_S(MON_LANTERN, 16, 3, n);
        }
        MON_S(MON_LANTERN, 10, 0, 10);
        MON_S(MON_LANTERN, 12, 0, 10);
        MON_S(MON_LANTERN, 10, 0, 12);
        MON_S(MON_LANTERN, 12, 0, 12);
        MON_S(MON_LANTERN, 8, 3, 6);
        MON_S(MON_LANTERN, 14, 3, 6);
        MON_S(MON_BRICKS, 4, 2, 4);
        MON_S(MON_LANTERN, 4, 1, 4);
        MON_S(MON_BRICKS, 4, 0, 4);
        MON_S(MON_BRICKS, 18, 2, 4);
        MON_S(MON_LANTERN, 18, 1, 4);
        MON_S(MON_BRICKS, 18, 0, 4);
        MON_S(MON_BRICKS, 4, 2, 18);
        MON_S(MON_LANTERN, 4, 1, 18);
        MON_S(MON_BRICKS, 4, 0, 18);
        MON_S(MON_BRICKS, 18, 2, 18);
        MON_S(MON_LANTERN, 18, 1, 18);
        MON_S(MON_BRICKS, 18, 0, 18);
        MON_S(MON_BRICKS, 9, 7, 20);
        MON_S(MON_BRICKS, 13, 7, 20);
        MON_F(6, 0, 21, 7, 4, 21, MON_BRICKS);
        MON_F(15, 0, 21, 16, 4, 21, MON_BRICKS);
        mon_spawn_elder(c, p, clip, 11, 2, 16);
    } else if (p->v[0] == 1) {
        MON_F(9, 3, 18, 13, 3, 20, MON_BRICKS);
        MON_F(9, 0, 18, 9, 2, 18, MON_BRICKS);
        MON_F(13, 0, 18, 13, 2, 18, MON_BRICKS);
        int n2 = 9;
        for (n = 0; n < 2; ++n) {
            MON_S(MON_BRICKS, n2, 6, 20);
            MON_S(MON_LANTERN, n2, 5, 20);
            MON_S(MON_BRICKS, n2, 4, 20);
            n2 = 13;
        }
        MON_F(7, 3, 7, 15, 3, 14, MON_BRICKS);
        n2 = 10;
        for (n = 0; n < 2; ++n) {
            MON_F(n2, 0, 10, n2, 6, 10, MON_BRICKS);
            MON_F(n2, 0, 12, n2, 6, 12, MON_BRICKS);
            MON_S(MON_LANTERN, n2, 0, 10);
            MON_S(MON_LANTERN, n2, 0, 12);
            MON_S(MON_LANTERN, n2, 4, 10);
            MON_S(MON_LANTERN, n2, 4, 12);
            n2 = 12;
        }
        n2 = 8;
        for (n = 0; n < 2; ++n) {
            MON_F(n2, 0, 7, n2, 2, 7, MON_BRICKS);
            MON_F(n2, 0, 14, n2, 2, 14, MON_BRICKS);
            n2 = 14;
        }
        MON_F(8, 3, 8, 8, 3, 13, MON_DARK);
        MON_F(14, 3, 8, 14, 3, 13, MON_DARK);
        mon_spawn_elder(c, p, clip, 11, 5, 13);
    }
}

static void mon_core_room(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    MON_FILLONLY(1, 8, 0, 14, 8, 14, MON_ROUGH);
    uint16_t st = MON_BRICKS;
    MON_F(0, 7, 0, 0, 7, 15, st);
    MON_F(15, 7, 0, 15, 7, 15, st);
    MON_F(1, 7, 0, 15, 7, 0, st);
    MON_F(1, 7, 15, 14, 7, 15, st);
    for (n = 1; n <= 6; ++n) {
        st = MON_BRICKS;
        if (n == 2 || n == 6) st = MON_ROUGH;
        for (int i = 0; i <= 15; i += 15) {
            MON_F(i, n, 0, i, n, 1, st);
            MON_F(i, n, 6, i, n, 9, st);
            MON_F(i, n, 14, i, n, 15, st);
        }
        MON_F(1, n, 0, 1, n, 0, st);
        MON_F(6, n, 0, 9, n, 0, st);
        MON_F(14, n, 0, 14, n, 0, st);
        MON_F(1, n, 15, 14, n, 15, st);
    }
    MON_F(6, 3, 6, 9, 6, 9, MON_DARK);
    MON_F(7, 4, 7, 8, 5, 8, LEG(41, 0));
    for (n = 3; n <= 6; n += 3)
        for (int i = 6; i <= 9; i += 3) {
            MON_S(MON_LANTERN, i, n, 6);
            MON_S(MON_LANTERN, i, n, 9);
        }
    MON_F(5, 1, 6, 5, 2, 6, MON_BRICKS);
    MON_F(5, 1, 9, 5, 2, 9, MON_BRICKS);
    MON_F(10, 1, 6, 10, 2, 6, MON_BRICKS);
    MON_F(10, 1, 9, 10, 2, 9, MON_BRICKS);
    MON_F(6, 1, 5, 6, 2, 5, MON_BRICKS);
    MON_F(9, 1, 5, 9, 2, 5, MON_BRICKS);
    MON_F(6, 1, 10, 6, 2, 10, MON_BRICKS);
    MON_F(9, 1, 10, 9, 2, 10, MON_BRICKS);
    MON_F(5, 2, 5, 5, 6, 5, MON_BRICKS);
    MON_F(5, 2, 10, 5, 6, 10, MON_BRICKS);
    MON_F(10, 2, 5, 10, 6, 5, MON_BRICKS);
    MON_F(10, 2, 10, 10, 6, 10, MON_BRICKS);
    MON_F(5, 7, 1, 5, 7, 6, MON_BRICKS);
    MON_F(10, 7, 1, 10, 7, 6, MON_BRICKS);
    MON_F(5, 7, 9, 5, 7, 14, MON_BRICKS);
    MON_F(10, 7, 9, 10, 7, 14, MON_BRICKS);
    MON_F(1, 7, 5, 6, 7, 5, MON_BRICKS);
    MON_F(1, 7, 10, 6, 7, 10, MON_BRICKS);
    MON_F(9, 7, 5, 14, 7, 5, MON_BRICKS);
    MON_F(9, 7, 10, 14, 7, 10, MON_BRICKS);
    MON_F(2, 1, 2, 2, 1, 3, MON_BRICKS);
    MON_F(3, 1, 2, 3, 1, 2, MON_BRICKS);
    MON_F(13, 1, 2, 13, 1, 3, MON_BRICKS);
    MON_F(12, 1, 2, 12, 1, 2, MON_BRICKS);
    MON_F(2, 1, 12, 2, 1, 13, MON_BRICKS);
    MON_F(3, 1, 13, 3, 1, 13, MON_BRICKS);
    MON_F(13, 1, 12, 13, 1, 13, MON_BRICKS);
    MON_F(12, 1, 13, 12, 1, 13, MON_BRICKS);
}

static void mon_double_yz(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int n;
    uint16_t st;
    int r2 = p->v[2], r1 = p->v[3], r3 = p->v[4], r4 = p->v[5]; /* self, north, north.up, self.up */
    if (p->v[1] / 25 > 0) {
        mon_default_floor(w, p, clip, 0, 8, MON_OPEN(r1, F_DOWN));
        mon_default_floor(w, p, clip, 0, 0, MON_OPEN(r2, F_DOWN));
    }
    if (!MON_HASCONN(r4, F_UP)) MON_FILLONLY(1, 8, 1, 6, 8, 7, MON_ROUGH);
    if (!MON_HASCONN(r3, F_UP)) MON_FILLONLY(1, 8, 8, 6, 8, 14, MON_ROUGH);
    for (n = 1; n <= 7; ++n) {
        st = MON_BRICKS;
        if (n == 2 || n == 6) st = MON_ROUGH;
        MON_F(0, n, 0, 0, n, 15, st);
        MON_F(7, n, 0, 7, n, 15, st);
        MON_F(1, n, 0, 6, n, 0, st);
        MON_F(1, n, 15, 6, n, 15, st);
    }
    for (n = 1; n <= 7; ++n) {
        st = MON_DARK;
        if (n == 2 || n == 6) st = MON_LANTERN;
        MON_F(3, n, 7, 4, n, 8, st);
    }
    if (MON_OPEN(r2, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
    if (MON_OPEN(r2, F_EAST)) MON_WB(7, 1, 3, 7, 2, 4);
    if (MON_OPEN(r2, F_WEST)) MON_WB(0, 1, 3, 0, 2, 4);
    if (MON_OPEN(r1, F_NORTH)) MON_WB(3, 1, 15, 4, 2, 15);
    if (MON_OPEN(r1, F_WEST)) MON_WB(0, 1, 11, 0, 2, 12);
    if (MON_OPEN(r1, F_EAST)) MON_WB(7, 1, 11, 7, 2, 12);
    if (MON_OPEN(r4, F_SOUTH)) MON_WB(3, 5, 0, 4, 6, 0);
    if (MON_OPEN(r4, F_EAST)) {
        MON_WB(7, 5, 3, 7, 6, 4);
        MON_F(5, 4, 2, 6, 4, 5, MON_BRICKS);
        MON_F(6, 1, 2, 6, 3, 2, MON_BRICKS);
        MON_F(6, 1, 5, 6, 3, 5, MON_BRICKS);
    }
    if (MON_OPEN(r4, F_WEST)) {
        MON_WB(0, 5, 3, 0, 6, 4);
        MON_F(1, 4, 2, 2, 4, 5, MON_BRICKS);
        MON_F(1, 1, 2, 1, 3, 2, MON_BRICKS);
        MON_F(1, 1, 5, 1, 3, 5, MON_BRICKS);
    }
    if (MON_OPEN(r3, F_NORTH)) MON_WB(3, 5, 15, 4, 6, 15);
    if (MON_OPEN(r3, F_WEST)) {
        MON_WB(0, 5, 11, 0, 6, 12);
        MON_F(1, 4, 10, 2, 4, 13, MON_BRICKS);
        MON_F(1, 1, 10, 1, 3, 10, MON_BRICKS);
        MON_F(1, 1, 13, 1, 3, 13, MON_BRICKS);
    }
    if (MON_OPEN(r3, F_EAST)) {
        MON_WB(7, 5, 11, 7, 6, 12);
        MON_F(5, 4, 10, 6, 4, 13, MON_BRICKS);
        MON_F(6, 1, 10, 6, 3, 10, MON_BRICKS);
        MON_F(6, 1, 13, 6, 3, 13, MON_BRICKS);
    }
}

static void mon_double_xy(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int r2 = p->v[2], r1 = p->v[3], r3 = p->v[4], r4 = p->v[5]; /* self, east, self.up, east.up */
    if (p->v[1] / 25 > 0) {
        mon_default_floor(w, p, clip, 8, 0, MON_OPEN(r1, F_DOWN));
        mon_default_floor(w, p, clip, 0, 0, MON_OPEN(r2, F_DOWN));
    }
    if (!MON_HASCONN(r3, F_UP)) MON_FILLONLY(1, 8, 1, 7, 8, 6, MON_ROUGH);
    if (!MON_HASCONN(r4, F_UP)) MON_FILLONLY(8, 8, 1, 14, 8, 6, MON_ROUGH);
    for (int i = 1; i <= 7; ++i) {
        uint16_t st = MON_BRICKS;
        if (i == 2 || i == 6) st = MON_ROUGH;
        MON_F(0, i, 0, 0, i, 7, st);
        MON_F(15, i, 0, 15, i, 7, st);
        MON_F(1, i, 0, 15, i, 0, st);
        MON_F(1, i, 7, 14, i, 7, st);
    }
    MON_F(2, 1, 3, 2, 7, 4, MON_BRICKS);
    MON_F(3, 1, 2, 4, 7, 2, MON_BRICKS);
    MON_F(3, 1, 5, 4, 7, 5, MON_BRICKS);
    MON_F(13, 1, 3, 13, 7, 4, MON_BRICKS);
    MON_F(11, 1, 2, 12, 7, 2, MON_BRICKS);
    MON_F(11, 1, 5, 12, 7, 5, MON_BRICKS);
    MON_F(5, 1, 3, 5, 3, 4, MON_BRICKS);
    MON_F(10, 1, 3, 10, 3, 4, MON_BRICKS);
    MON_F(5, 7, 2, 10, 7, 5, MON_BRICKS);
    MON_F(5, 5, 2, 5, 7, 2, MON_BRICKS);
    MON_F(10, 5, 2, 10, 7, 2, MON_BRICKS);
    MON_F(5, 5, 5, 5, 7, 5, MON_BRICKS);
    MON_F(10, 5, 5, 10, 7, 5, MON_BRICKS);
    MON_S(MON_BRICKS, 6, 6, 2);
    MON_S(MON_BRICKS, 9, 6, 2);
    MON_S(MON_BRICKS, 6, 6, 5);
    MON_S(MON_BRICKS, 9, 6, 5);
    MON_F(5, 4, 3, 6, 4, 4, MON_BRICKS);
    MON_F(9, 4, 3, 10, 4, 4, MON_BRICKS);
    MON_S(MON_LANTERN, 5, 4, 2);
    MON_S(MON_LANTERN, 5, 4, 5);
    MON_S(MON_LANTERN, 10, 4, 2);
    MON_S(MON_LANTERN, 10, 4, 5);
    if (MON_OPEN(r2, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
    if (MON_OPEN(r2, F_NORTH)) MON_WB(3, 1, 7, 4, 2, 7);
    if (MON_OPEN(r2, F_WEST)) MON_WB(0, 1, 3, 0, 2, 4);
    if (MON_OPEN(r1, F_SOUTH)) MON_WB(11, 1, 0, 12, 2, 0);
    if (MON_OPEN(r1, F_NORTH)) MON_WB(11, 1, 7, 12, 2, 7);
    if (MON_OPEN(r1, F_EAST)) MON_WB(15, 1, 3, 15, 2, 4);
    if (MON_OPEN(r3, F_SOUTH)) MON_WB(3, 5, 0, 4, 6, 0);
    if (MON_OPEN(r3, F_NORTH)) MON_WB(3, 5, 7, 4, 6, 7);
    if (MON_OPEN(r3, F_WEST)) MON_WB(0, 5, 3, 0, 6, 4);
    if (MON_OPEN(r4, F_SOUTH)) MON_WB(11, 5, 0, 12, 6, 0);
    if (MON_OPEN(r4, F_NORTH)) MON_WB(11, 5, 7, 12, 6, 7);
    if (MON_OPEN(r4, F_EAST)) MON_WB(15, 5, 3, 15, 6, 4);
}

static void mon_double_z(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int r2 = p->v[2], r1 = p->v[3]; /* self, north */
    if (p->v[1] / 25 > 0) {
        mon_default_floor(w, p, clip, 0, 8, MON_OPEN(r1, F_DOWN));
        mon_default_floor(w, p, clip, 0, 0, MON_OPEN(r2, F_DOWN));
    }
    if (!MON_HASCONN(r2, F_UP)) MON_FILLONLY(1, 4, 1, 6, 4, 7, MON_ROUGH);
    if (!MON_HASCONN(r1, F_UP)) MON_FILLONLY(1, 4, 8, 6, 4, 14, MON_ROUGH);
    MON_F(0, 3, 0, 0, 3, 15, MON_BRICKS);
    MON_F(7, 3, 0, 7, 3, 15, MON_BRICKS);
    MON_F(1, 3, 0, 7, 3, 0, MON_BRICKS);
    MON_F(1, 3, 15, 6, 3, 15, MON_BRICKS);
    MON_F(0, 2, 0, 0, 2, 15, MON_ROUGH);
    MON_F(7, 2, 0, 7, 2, 15, MON_ROUGH);
    MON_F(1, 2, 0, 7, 2, 0, MON_ROUGH);
    MON_F(1, 2, 15, 6, 2, 15, MON_ROUGH);
    MON_F(0, 1, 0, 0, 1, 15, MON_BRICKS);
    MON_F(7, 1, 0, 7, 1, 15, MON_BRICKS);
    MON_F(1, 1, 0, 7, 1, 0, MON_BRICKS);
    MON_F(1, 1, 15, 6, 1, 15, MON_BRICKS);
    MON_F(1, 1, 1, 1, 1, 2, MON_BRICKS);
    MON_F(6, 1, 1, 6, 1, 2, MON_BRICKS);
    MON_F(1, 3, 1, 1, 3, 2, MON_BRICKS);
    MON_F(6, 3, 1, 6, 3, 2, MON_BRICKS);
    MON_F(1, 1, 13, 1, 1, 14, MON_BRICKS);
    MON_F(6, 1, 13, 6, 1, 14, MON_BRICKS);
    MON_F(1, 3, 13, 1, 3, 14, MON_BRICKS);
    MON_F(6, 3, 13, 6, 3, 14, MON_BRICKS);
    MON_F(2, 1, 6, 2, 3, 6, MON_BRICKS);
    MON_F(5, 1, 6, 5, 3, 6, MON_BRICKS);
    MON_F(2, 1, 9, 2, 3, 9, MON_BRICKS);
    MON_F(5, 1, 9, 5, 3, 9, MON_BRICKS);
    MON_F(3, 2, 6, 4, 2, 6, MON_BRICKS);
    MON_F(3, 2, 9, 4, 2, 9, MON_BRICKS);
    MON_F(2, 2, 7, 2, 2, 8, MON_BRICKS);
    MON_F(5, 2, 7, 5, 2, 8, MON_BRICKS);
    MON_S(MON_LANTERN, 2, 2, 5);
    MON_S(MON_LANTERN, 5, 2, 5);
    MON_S(MON_LANTERN, 2, 2, 10);
    MON_S(MON_LANTERN, 5, 2, 10);
    MON_S(MON_BRICKS, 2, 3, 5);
    MON_S(MON_BRICKS, 5, 3, 5);
    MON_S(MON_BRICKS, 2, 3, 10);
    MON_S(MON_BRICKS, 5, 3, 10);
    if (MON_OPEN(r2, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
    if (MON_OPEN(r2, F_EAST)) MON_WB(7, 1, 3, 7, 2, 4);
    if (MON_OPEN(r2, F_WEST)) MON_WB(0, 1, 3, 0, 2, 4);
    if (MON_OPEN(r1, F_NORTH)) MON_WB(3, 1, 15, 4, 2, 15);
    if (MON_OPEN(r1, F_WEST)) MON_WB(0, 1, 11, 0, 2, 12);
    if (MON_OPEN(r1, F_EAST)) MON_WB(7, 1, 11, 7, 2, 12);
}

static void mon_double_x(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int r2 = p->v[2], r1 = p->v[3]; /* self, east */
    if (p->v[1] / 25 > 0) {
        mon_default_floor(w, p, clip, 8, 0, MON_OPEN(r1, F_DOWN));
        mon_default_floor(w, p, clip, 0, 0, MON_OPEN(r2, F_DOWN));
    }
    if (!MON_HASCONN(r2, F_UP)) MON_FILLONLY(1, 4, 1, 7, 4, 6, MON_ROUGH);
    if (!MON_HASCONN(r1, F_UP)) MON_FILLONLY(8, 4, 1, 14, 4, 6, MON_ROUGH);
    MON_F(0, 3, 0, 0, 3, 7, MON_BRICKS);
    MON_F(15, 3, 0, 15, 3, 7, MON_BRICKS);
    MON_F(1, 3, 0, 15, 3, 0, MON_BRICKS);
    MON_F(1, 3, 7, 14, 3, 7, MON_BRICKS);
    MON_F(0, 2, 0, 0, 2, 7, MON_ROUGH);
    MON_F(15, 2, 0, 15, 2, 7, MON_ROUGH);
    MON_F(1, 2, 0, 15, 2, 0, MON_ROUGH);
    MON_F(1, 2, 7, 14, 2, 7, MON_ROUGH);
    MON_F(0, 1, 0, 0, 1, 7, MON_BRICKS);
    MON_F(15, 1, 0, 15, 1, 7, MON_BRICKS);
    MON_F(1, 1, 0, 15, 1, 0, MON_BRICKS);
    MON_F(1, 1, 7, 14, 1, 7, MON_BRICKS);
    MON_F(5, 1, 0, 10, 1, 4, MON_BRICKS);
    MON_F(6, 2, 0, 9, 2, 3, MON_ROUGH);
    MON_F(5, 3, 0, 10, 3, 4, MON_BRICKS);
    MON_S(MON_LANTERN, 6, 2, 3);
    MON_S(MON_LANTERN, 9, 2, 3);
    if (MON_OPEN(r2, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
    if (MON_OPEN(r2, F_NORTH)) MON_WB(3, 1, 7, 4, 2, 7);
    if (MON_OPEN(r2, F_WEST)) MON_WB(0, 1, 3, 0, 2, 4);
    if (MON_OPEN(r1, F_SOUTH)) MON_WB(11, 1, 0, 12, 2, 0);
    if (MON_OPEN(r1, F_NORTH)) MON_WB(11, 1, 7, 12, 2, 7);
    if (MON_OPEN(r1, F_EAST)) MON_WB(15, 1, 3, 15, 2, 4);
}

static void mon_double_y(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int self = p->v[2], up = p->v[3];
    if (p->v[1] / 25 > 0) mon_default_floor(w, p, clip, 0, 0, MON_OPEN(self, F_DOWN));
    if (!MON_HASCONN(up, F_UP)) MON_FILLONLY(1, 8, 1, 6, 8, 6, MON_ROUGH);
    MON_F(0, 4, 0, 0, 4, 7, MON_BRICKS);
    MON_F(7, 4, 0, 7, 4, 7, MON_BRICKS);
    MON_F(1, 4, 0, 6, 4, 0, MON_BRICKS);
    MON_F(1, 4, 7, 6, 4, 7, MON_BRICKS);
    MON_F(2, 4, 1, 2, 4, 2, MON_BRICKS);
    MON_F(1, 4, 2, 1, 4, 2, MON_BRICKS);
    MON_F(5, 4, 1, 5, 4, 2, MON_BRICKS);
    MON_F(6, 4, 2, 6, 4, 2, MON_BRICKS);
    MON_F(2, 4, 5, 2, 4, 6, MON_BRICKS);
    MON_F(1, 4, 5, 1, 4, 5, MON_BRICKS);
    MON_F(5, 4, 5, 5, 4, 6, MON_BRICKS);
    MON_F(6, 4, 5, 6, 4, 5, MON_BRICKS);
    int rd = self;
    for (int i = 1; i <= 5; i += 4) {
        int n = 0;
        if (MON_OPEN(rd, F_SOUTH)) {
            MON_F(2, i, n, 2, i + 2, n, MON_BRICKS);
            MON_F(5, i, n, 5, i + 2, n, MON_BRICKS);
            MON_F(3, i + 2, n, 4, i + 2, n, MON_BRICKS);
        } else {
            MON_F(0, i, n, 7, i + 2, n, MON_BRICKS);
            MON_F(0, i + 1, n, 7, i + 1, n, MON_ROUGH);
        }
        n = 7;
        if (MON_OPEN(rd, F_NORTH)) {
            MON_F(2, i, n, 2, i + 2, n, MON_BRICKS);
            MON_F(5, i, n, 5, i + 2, n, MON_BRICKS);
            MON_F(3, i + 2, n, 4, i + 2, n, MON_BRICKS);
        } else {
            MON_F(0, i, n, 7, i + 2, n, MON_BRICKS);
            MON_F(0, i + 1, n, 7, i + 1, n, MON_ROUGH);
        }
        int n2 = 0;
        if (MON_OPEN(rd, F_WEST)) {
            MON_F(n2, i, 2, n2, i + 2, 2, MON_BRICKS);
            MON_F(n2, i, 5, n2, i + 2, 5, MON_BRICKS);
            MON_F(n2, i + 2, 3, n2, i + 2, 4, MON_BRICKS);
        } else {
            MON_F(n2, i, 0, n2, i + 2, 7, MON_BRICKS);
            MON_F(n2, i + 1, 0, n2, i + 1, 7, MON_ROUGH);
        }
        n2 = 7;
        if (MON_OPEN(rd, F_EAST)) {
            MON_F(n2, i, 2, n2, i + 2, 2, MON_BRICKS);
            MON_F(n2, i, 5, n2, i + 2, 5, MON_BRICKS);
            MON_F(n2, i + 2, 3, n2, i + 2, 4, MON_BRICKS);
        } else {
            MON_F(n2, i, 0, n2, i + 2, 7, MON_BRICKS);
            MON_F(n2, i + 1, 0, n2, i + 1, 7, MON_ROUGH);
        }
        rd = up;
    }
}

static void mon_simple_top(SCtx *c, const Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    int self = p->v[2];
    if (p->v[1] / 25 > 0) mon_default_floor(w, p, clip, 0, 0, MON_OPEN(self, F_DOWN));
    if (!MON_HASCONN(self, F_UP)) MON_FILLONLY(1, 4, 1, 6, 4, 6, MON_ROUGH);
    for (int i = 1; i <= 6; ++i)
        for (int j = 1; j <= 6; ++j) {
            if (gr_int(rand, 3) == 0) continue;
            int n = 2 + (gr_int(rand, 4) == 0 ? 0 : 1);
            MON_F(i, n, j, i, 3, j, LEG(B_SPONGE, 1));
        }
    MON_F(0, 1, 0, 0, 1, 7, MON_BRICKS);
    MON_F(7, 1, 0, 7, 1, 7, MON_BRICKS);
    MON_F(1, 1, 0, 6, 1, 0, MON_BRICKS);
    MON_F(1, 1, 7, 6, 1, 7, MON_BRICKS);
    MON_F(0, 2, 0, 0, 2, 7, MON_DARK);
    MON_F(7, 2, 0, 7, 2, 7, MON_DARK);
    MON_F(1, 2, 0, 6, 2, 0, MON_DARK);
    MON_F(1, 2, 7, 6, 2, 7, MON_DARK);
    MON_F(0, 3, 0, 0, 3, 7, MON_BRICKS);
    MON_F(7, 3, 0, 7, 3, 7, MON_BRICKS);
    MON_F(1, 3, 0, 6, 3, 0, MON_BRICKS);
    MON_F(1, 3, 7, 6, 3, 7, MON_BRICKS);
    MON_F(0, 1, 3, 0, 2, 4, MON_DARK);
    MON_F(7, 1, 3, 7, 2, 4, MON_DARK);
    MON_F(3, 1, 0, 4, 2, 0, MON_DARK);
    MON_F(3, 1, 7, 4, 2, 7, MON_DARK);
    if (MON_OPEN(self, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
}

static void mon_simple(SCtx *c, const Piece *p, JRandom *rand, const SBB *clip) {
    W *w = c->w;
    int self = p->v[2], design = p->v[0];
    if (p->v[1] / 25 > 0) mon_default_floor(w, p, clip, 0, 0, MON_OPEN(self, F_DOWN));
    if (!MON_HASCONN(self, F_UP)) MON_FILLONLY(1, 4, 1, 6, 4, 6, MON_ROUGH);
    int bl = 0;
    if (design != 0 && gr_bool(rand) && !MON_OPEN(self, F_DOWN) && !MON_OPEN(self, F_UP)) {
        int cnt = 0;
        for (int i = 0; i < 6; i++) cnt += MON_OPEN(self, i);
        bl = cnt > 1;
    }
    if (design == 0) {
        MON_F(0, 1, 0, 2, 1, 2, MON_BRICKS);
        MON_F(0, 3, 0, 2, 3, 2, MON_BRICKS);
        MON_F(0, 2, 0, 0, 2, 2, MON_ROUGH);
        MON_F(1, 2, 0, 2, 2, 0, MON_ROUGH);
        MON_S(MON_LANTERN, 1, 2, 1);
        MON_F(5, 1, 0, 7, 1, 2, MON_BRICKS);
        MON_F(5, 3, 0, 7, 3, 2, MON_BRICKS);
        MON_F(7, 2, 0, 7, 2, 2, MON_ROUGH);
        MON_F(5, 2, 0, 6, 2, 0, MON_ROUGH);
        MON_S(MON_LANTERN, 6, 2, 1);
        MON_F(0, 1, 5, 2, 1, 7, MON_BRICKS);
        MON_F(0, 3, 5, 2, 3, 7, MON_BRICKS);
        MON_F(0, 2, 5, 0, 2, 7, MON_ROUGH);
        MON_F(1, 2, 7, 2, 2, 7, MON_ROUGH);
        MON_S(MON_LANTERN, 1, 2, 6);
        MON_F(5, 1, 5, 7, 1, 7, MON_BRICKS);
        MON_F(5, 3, 5, 7, 3, 7, MON_BRICKS);
        MON_F(7, 2, 5, 7, 2, 7, MON_ROUGH);
        MON_F(5, 2, 7, 6, 2, 7, MON_ROUGH);
        MON_S(MON_LANTERN, 6, 2, 6);
        if (MON_OPEN(self, F_SOUTH)) {
            MON_F(3, 3, 0, 4, 3, 0, MON_BRICKS);
        } else {
            MON_F(3, 3, 0, 4, 3, 1, MON_BRICKS);
            MON_F(3, 2, 0, 4, 2, 0, MON_ROUGH);
            MON_F(3, 1, 0, 4, 1, 1, MON_BRICKS);
        }
        if (MON_OPEN(self, F_NORTH)) {
            MON_F(3, 3, 7, 4, 3, 7, MON_BRICKS);
        } else {
            MON_F(3, 3, 6, 4, 3, 7, MON_BRICKS);
            MON_F(3, 2, 7, 4, 2, 7, MON_ROUGH);
            MON_F(3, 1, 6, 4, 1, 7, MON_BRICKS);
        }
        if (MON_OPEN(self, F_WEST)) {
            MON_F(0, 3, 3, 0, 3, 4, MON_BRICKS);
        } else {
            MON_F(0, 3, 3, 1, 3, 4, MON_BRICKS);
            MON_F(0, 2, 3, 0, 2, 4, MON_ROUGH);
            MON_F(0, 1, 3, 1, 1, 4, MON_BRICKS);
        }
        if (MON_OPEN(self, F_EAST)) {
            MON_F(7, 3, 3, 7, 3, 4, MON_BRICKS);
        } else {
            MON_F(6, 3, 3, 7, 3, 4, MON_BRICKS);
            MON_F(7, 2, 3, 7, 2, 4, MON_ROUGH);
            MON_F(6, 1, 3, 7, 1, 4, MON_BRICKS);
        }
    } else if (design == 1) {
        MON_F(2, 1, 2, 2, 3, 2, MON_BRICKS);
        MON_F(2, 1, 5, 2, 3, 5, MON_BRICKS);
        MON_F(5, 1, 5, 5, 3, 5, MON_BRICKS);
        MON_F(5, 1, 2, 5, 3, 2, MON_BRICKS);
        MON_S(MON_LANTERN, 2, 2, 2);
        MON_S(MON_LANTERN, 2, 2, 5);
        MON_S(MON_LANTERN, 5, 2, 5);
        MON_S(MON_LANTERN, 5, 2, 2);
        MON_F(0, 1, 0, 1, 3, 0, MON_BRICKS);
        MON_F(0, 1, 1, 0, 3, 1, MON_BRICKS);
        MON_F(0, 1, 7, 1, 3, 7, MON_BRICKS);
        MON_F(0, 1, 6, 0, 3, 6, MON_BRICKS);
        MON_F(6, 1, 7, 7, 3, 7, MON_BRICKS);
        MON_F(7, 1, 6, 7, 3, 6, MON_BRICKS);
        MON_F(6, 1, 0, 7, 3, 0, MON_BRICKS);
        MON_F(7, 1, 1, 7, 3, 1, MON_BRICKS);
        MON_S(MON_ROUGH, 1, 2, 0);
        MON_S(MON_ROUGH, 0, 2, 1);
        MON_S(MON_ROUGH, 1, 2, 7);
        MON_S(MON_ROUGH, 0, 2, 6);
        MON_S(MON_ROUGH, 6, 2, 7);
        MON_S(MON_ROUGH, 7, 2, 6);
        MON_S(MON_ROUGH, 6, 2, 0);
        MON_S(MON_ROUGH, 7, 2, 1);
        if (!MON_OPEN(self, F_SOUTH)) {
            MON_F(1, 3, 0, 6, 3, 0, MON_BRICKS);
            MON_F(1, 2, 0, 6, 2, 0, MON_ROUGH);
            MON_F(1, 1, 0, 6, 1, 0, MON_BRICKS);
        }
        if (!MON_OPEN(self, F_NORTH)) {
            MON_F(1, 3, 7, 6, 3, 7, MON_BRICKS);
            MON_F(1, 2, 7, 6, 2, 7, MON_ROUGH);
            MON_F(1, 1, 7, 6, 1, 7, MON_BRICKS);
        }
        if (!MON_OPEN(self, F_WEST)) {
            MON_F(0, 3, 1, 0, 3, 6, MON_BRICKS);
            MON_F(0, 2, 1, 0, 2, 6, MON_ROUGH);
            MON_F(0, 1, 1, 0, 1, 6, MON_BRICKS);
        }
        if (!MON_OPEN(self, F_EAST)) {
            MON_F(7, 3, 1, 7, 3, 6, MON_BRICKS);
            MON_F(7, 2, 1, 7, 2, 6, MON_ROUGH);
            MON_F(7, 1, 1, 7, 1, 6, MON_BRICKS);
        }
    } else if (design == 2) {
        MON_F(0, 1, 0, 0, 1, 7, MON_BRICKS);
        MON_F(7, 1, 0, 7, 1, 7, MON_BRICKS);
        MON_F(1, 1, 0, 6, 1, 0, MON_BRICKS);
        MON_F(1, 1, 7, 6, 1, 7, MON_BRICKS);
        MON_F(0, 2, 0, 0, 2, 7, MON_DARK);
        MON_F(7, 2, 0, 7, 2, 7, MON_DARK);
        MON_F(1, 2, 0, 6, 2, 0, MON_DARK);
        MON_F(1, 2, 7, 6, 2, 7, MON_DARK);
        MON_F(0, 3, 0, 0, 3, 7, MON_BRICKS);
        MON_F(7, 3, 0, 7, 3, 7, MON_BRICKS);
        MON_F(1, 3, 0, 6, 3, 0, MON_BRICKS);
        MON_F(1, 3, 7, 6, 3, 7, MON_BRICKS);
        MON_F(0, 1, 3, 0, 2, 4, MON_DARK);
        MON_F(7, 1, 3, 7, 2, 4, MON_DARK);
        MON_F(3, 1, 0, 4, 2, 0, MON_DARK);
        MON_F(3, 1, 7, 4, 2, 7, MON_DARK);
        if (MON_OPEN(self, F_SOUTH)) MON_WB(3, 1, 0, 4, 2, 0);
        if (MON_OPEN(self, F_NORTH)) MON_WB(3, 1, 7, 4, 2, 7);
        if (MON_OPEN(self, F_WEST)) MON_WB(0, 1, 3, 0, 2, 4);
        if (MON_OPEN(self, F_EAST)) MON_WB(7, 1, 3, 7, 2, 4);
    }
    if (bl) {
        MON_F(3, 1, 3, 4, 1, 4, MON_BRICKS);
        MON_F(3, 2, 3, 4, 2, 4, MON_ROUGH);
        MON_F(3, 3, 3, 4, 3, 4, MON_BRICKS);
    }
}

static void mon_entry(SCtx *c, const Piece *p, const SBB *clip) {
    W *w = c->w;
    int self = p->v[2];
    MON_F(0, 3, 0, 2, 3, 7, MON_BRICKS);
    MON_F(5, 3, 0, 7, 3, 7, MON_BRICKS);
    MON_F(0, 2, 0, 1, 2, 7, MON_BRICKS);
    MON_F(6, 2, 0, 7, 2, 7, MON_BRICKS);
    MON_F(0, 1, 0, 0, 1, 7, MON_BRICKS);
    MON_F(7, 1, 0, 7, 1, 7, MON_BRICKS);
    MON_F(0, 1, 7, 7, 3, 7, MON_BRICKS);
    MON_F(1, 1, 0, 2, 3, 0, MON_BRICKS);
    MON_F(5, 1, 0, 6, 3, 0, MON_BRICKS);
    if (MON_OPEN(self, F_NORTH)) MON_WB(3, 1, 7, 4, 2, 7);
    if (MON_OPEN(self, F_WEST)) MON_WB(0, 1, 3, 1, 2, 4);
    if (MON_OPEN(self, F_EAST)) MON_WB(6, 1, 3, 7, 2, 4);
}

static void mon_child_parts(SCtx *c, const Piece *p, JRandom *rand, const SBB *clip) {
    switch (p->kind) {
    case PK_MON_ENTRY: mon_entry(c, p, clip); break;
    case PK_MON_CORE: mon_core_room(c, p, clip); break;
    case PK_MON_DXY: mon_double_xy(c, p, clip); break;
    case PK_MON_DYZ: mon_double_yz(c, p, clip); break;
    case PK_MON_DZ: mon_double_z(c, p, clip); break;
    case PK_MON_DX: mon_double_x(c, p, clip); break;
    case PK_MON_DY: mon_double_y(c, p, clip); break;
    case PK_MON_SIMPLE_TOP: mon_simple_top(c, p, rand, clip); break;
    case PK_MON_SIMPLE: mon_simple(c, p, rand, clip); break;
    case PK_MON_WING: mon_wing_room(c, p, clip); break;
    case PK_MON_PENTHOUSE: mon_penthouse(c, p, clip); break;
    default: break;
    }
}

/* MonumentBuilding.addComponentParts */
static int monument_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    if (p->kind != PK_MON_BUILDING) {
        mon_child_parts(c, p, rand, clip);
        return 1;
    }
    W *w = c->w;
    int sea = c->g->sea_level;
    int n2 = (sea > 64 ? sea : 64) - p->bb.y0;
    MON_WB(0, 0, 0, 58, n2, 58);
    mon_gen_wing(c, p, clip, 0, 0);
    mon_gen_wing(c, p, clip, 1, 33);
    mon_gen_entrance_archs(c, p, clip);
    mon_gen_entrance_wall(c, p, clip);
    mon_gen_roof(c, p, clip);
    mon_gen_lower_wall(c, p, clip);
    mon_gen_middle_wall(c, p, clip);
    mon_gen_upper_wall(c, p, clip);
    for (int n = 0; n < 7; ++n) {
        int n3 = 0;
        while (n3 < 7) {
            if (n3 == 0 && n == 3) n3 = 6;
            int n4 = n * 9, n5 = n3 * 9;
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j) {
                    MON_S(MON_BRICKS, n4 + i, 0, n5 + j);
                    preplace_down(w, p, MON_BRICKS, n4 + i, -1, n5 + j, clip);
                }
            if (n == 0 || n == 6) {
                ++n3;
                continue;
            }
            n3 += 6;
        }
    }
    for (int n = 0; n < 5; ++n) {
        MON_WB(-1 - n, 0 + n * 2, -1 - n, -1 - n, 23, 58 + n);
        MON_WB(58 + n, 0 + n * 2, -1 - n, 58 + n, 23, 58 + n);
        MON_WB(0 - n, 0 + n * 2, -1 - n, 57 + n, 23, -1 - n);
        MON_WB(0 - n, 0 + n * 2, 58 + n, 57 + n, 23, 58 + n);
    }
    MonChildren *ch = p->extra;
    if (ch)
        for (int i = 0; i < ch->count; i++) {
            const Piece *k = &ch->items[i];
            if (!sbb_intersects(&k->bb, clip)) continue;
            mon_child_parts(c, k, rand, clip);
        }
    return 1;
}

#undef MON_F
#undef MON_S
#undef MON_WB
#undef MON_FILLONLY

#define HAVE_MANSION
/* ================================================================== woodland mansions (WoodlandMansion.Start, WoodlandMansionPieces)
 * Note: the CFR decompile of Placer.traverseOuterWalls folds the straight step into a short-circuit condition; the
 * bytecode always advances both coordinates, which is what is implemented here. */
enum { PK_WM_TEMPLATE = 800 };

/* ---- SimpleGrid ---- */
#define WM_GW 11
typedef struct {
    int g[WM_GW][WM_GW];            /* grid[x][y] */
    int width, height, outside;
} WmSimpleGrid;

static void wm_sg_init(WmSimpleGrid *s, int w, int h, int outside) {
    memset(s, 0, sizeof *s);
    s->width = w;
    s->height = h;
    s->outside = outside;
}
static void wm_sg_set(WmSimpleGrid *s, int x, int y, int v) {
    if (x >= 0 && x < s->width && y >= 0 && y < s->height) s->g[x][y] = v;
}
static void wm_sg_fill(WmSimpleGrid *s, int x0, int y0, int x1, int y1, int v) {
    for (int i = y0; i <= y1; ++i)
        for (int j = x0; j <= x1; ++j) wm_sg_set(s, j, i, v);
}
static int wm_sg_get(const WmSimpleGrid *s, int x, int y) {
    if (x >= 0 && x < s->width && y >= 0 && y < s->height) return s->g[x][y];
    return s->outside;
}
static void wm_sg_set_if(WmSimpleGrid *s, int x, int y, int expect, int v) {
    if (wm_sg_get(s, x, y) == expect) wm_sg_set(s, x, y, v);
}
static int wm_sg_edges_to(const WmSimpleGrid *s, int x, int y, int v) {
    return wm_sg_get(s, x - 1, y) == v || wm_sg_get(s, x + 1, y) == v || wm_sg_get(s, x, y + 1) == v || wm_sg_get(s, x, y - 1) == v;
}

/* ---- Grid ---- */
typedef struct {
    JRandom *random;
    WmSimpleGrid base, third;
    WmSimpleGrid rooms[3];
    int entrance_x, entrance_y;
} WmGrid;

static int wm_is_house(const WmSimpleGrid *s, int x, int y) {
    int v = wm_sg_get(s, x, y);
    return v == 1 || v == 2 || v == 3 || v == 4;
}
static int wm_is_room_id(const WmGrid *g, int x, int y, int floor, int id) {
    return (wm_sg_get(&g->rooms[floor], x, y) & 0xFFFF) == id;
}
/* get1x2RoomDirection: F_NONE for null */
static int wm_1x2_dir(const WmGrid *g, int x, int y, int floor, int id) {
    for (int i = 0; i < 4; i++) {
        int f = HPLANE[i];
        if (wm_is_room_id(g, x + FDX[f], y + FDZ[f], floor, id)) return f;
    }
    return F_NONE;
}

static void wm_recursive_corridor(WmGrid *g, WmSimpleGrid *s, int x, int y, int f, int depth) {
    if (depth <= 0) return;
    wm_sg_set(s, x, y, 1);
    wm_sg_set_if(s, x + FDX[f], y + FDZ[f], 0, 1);
    for (int i = 0; i < 8; ++i) {
        int f2 = fac_from_hindex(gr_int(g->random, 4));
        if (f2 == fac_opposite(f)) continue;
        if (f2 == F_EAST && gr_bool(g->random)) continue;
        int n4 = x + FDX[f], n5 = y + FDZ[f];
        if (wm_sg_get(s, n4 + FDX[f2], n5 + FDZ[f2]) != 0 || wm_sg_get(s, n4 + FDX[f2] * 2, n5 + FDZ[f2] * 2) != 0) continue;
        wm_recursive_corridor(g, s, x + FDX[f] + FDX[f2], y + FDZ[f] + FDZ[f2], f2, depth - 1);
        break;
    }
    int f3 = fac_rotate_y(f), f4 = fac_rotate_y_ccw(f);
    wm_sg_set_if(s, x + FDX[f3], y + FDZ[f3], 0, 2);
    wm_sg_set_if(s, x + FDX[f4], y + FDZ[f4], 0, 2);
    wm_sg_set_if(s, x + FDX[f] + FDX[f3], y + FDZ[f] + FDZ[f3], 0, 2);
    wm_sg_set_if(s, x + FDX[f] + FDX[f4], y + FDZ[f] + FDZ[f4], 0, 2);
    wm_sg_set_if(s, x + FDX[f] * 2, y + FDZ[f] * 2, 0, 2);
    wm_sg_set_if(s, x + FDX[f3] * 2, y + FDZ[f3] * 2, 0, 2);
    wm_sg_set_if(s, x + FDX[f4] * 2, y + FDZ[f4] * 2, 0, 2);
}

static int wm_clean_edges(WmSimpleGrid *s) {
    int changed = 0;
    for (int i = 0; i < s->height; ++i)
        for (int j = 0; j < s->width; ++j) {
            if (wm_sg_get(s, j, i) != 0) continue;
            int n = 0;
            n += wm_is_house(s, j + 1, i);
            n += wm_is_house(s, j - 1, i);
            n += wm_is_house(s, j, i + 1);
            n += wm_is_house(s, j, i - 1);
            if (n >= 3) {
                wm_sg_set(s, j, i, 2);
                changed = 1;
                continue;
            }
            if (n != 2) continue;
            int n2 = 0;
            n2 += wm_is_house(s, j + 1, i + 1);
            n2 += wm_is_house(s, j - 1, i + 1);
            n2 += wm_is_house(s, j + 1, i - 1);
            n2 += wm_is_house(s, j - 1, i - 1);
            if (n2 > 1) continue;
            wm_sg_set(s, j, i, 2);
            changed = 1;
        }
    return changed;
}

static void wm_setup_third_floor(WmGrid *g) {
    int tx[WM_GW * WM_GW], ty[WM_GW * WM_GW], nt = 0;
    WmSimpleGrid *s = &g->rooms[1];
    for (int i = 0; i < g->third.height; ++i)
        for (int j = 0; j < g->third.width; ++j) {
            int v = wm_sg_get(s, j, i);
            if ((v & 0xF0000) != 131072 || (v & 0x200000) != 0x200000) continue;
            tx[nt] = j;
            ty[nt] = i;
            nt++;
        }
    if (nt == 0) {
        wm_sg_fill(&g->third, 0, 0, g->third.width, g->third.height, 5);
        return;
    }
    int k = gr_int(g->random, nt);
    int fx = tx[k], fy = ty[k];
    int n2 = wm_sg_get(s, fx, fy);
    wm_sg_set(s, fx, fy, n2 | 0x400000);
    int f = wm_1x2_dir(g, fx, fy, 1, n2 & 0xFFFF);
    int n = fx + (f >= 0 ? FDX[f] : 0); /* null would NPE in vanilla; unreachable for a 1x2 room */
    int n4 = fy + (f >= 0 ? FDZ[f] : 0);
    for (int i = 0; i < g->third.height; ++i)
        for (int j = 0; j < g->third.width; ++j) {
            if (!wm_is_house(&g->base, j, i)) {
                wm_sg_set(&g->third, j, i, 5);
                continue;
            }
            if (j == fx && i == fy) {
                wm_sg_set(&g->third, j, i, 3);
                continue;
            }
            if (j != n || i != n4) continue;
            wm_sg_set(&g->third, j, i, 3);
            wm_sg_set(&g->rooms[2], j, i, 0x800000);
        }
    int dirs[4], nd = 0;
    for (int i = 0; i < 4; i++) {
        int f2 = HPLANE[i];
        if (wm_sg_get(&g->third, n + FDX[f2], n4 + FDZ[f2]) != 0) continue;
        dirs[nd++] = f2;
    }
    if (nd == 0) {
        wm_sg_fill(&g->third, 0, 0, g->third.width, g->third.height, 5);
        wm_sg_set(s, fx, fy, n2);
        return;
    }
    int f3 = dirs[gr_int(g->random, nd)];
    wm_recursive_corridor(g, &g->third, n + FDX[f3], n4 + FDZ[f3], f3, 4);
    while (wm_clean_edges(&g->third)) {}
}

static void wm_identify_rooms(WmGrid *g, const WmSimpleGrid *s, WmSimpleGrid *s2) {
    int lx[WM_GW * WM_GW], ly[WM_GW * WM_GW], nl = 0;
    for (int n = 0; n < s->height; ++n)
        for (int i = 0; i < s->width; ++i) {
            if (wm_sg_get(s, i, n) != 2) continue;
            lx[nl] = i;
            ly[nl] = n;
            nl++;
        }
    /* Collections.shuffle(list, random) */
    for (int i = nl; i > 1; i--) {
        int j = gr_int(g->random, i);
        int t = lx[i - 1]; lx[i - 1] = lx[j]; lx[j] = t;
        t = ly[i - 1]; ly[i - 1] = ly[j]; ly[j] = t;
    }
    int id = 10;
    for (int k = 0; k < nl; k++) {
        int n3 = lx[k], n2 = ly[k];
        if (wm_sg_get(s2, n3, n2) != 0) continue;
        int n4 = n3, n5 = n3, n6 = n2, n7 = n2;
        int n8 = 65536;
        if (wm_sg_get(s2, n3 + 1, n2) == 0 && wm_sg_get(s2, n3, n2 + 1) == 0 && wm_sg_get(s2, n3 + 1, n2 + 1) == 0 &&
            wm_sg_get(s, n3 + 1, n2) == 2 && wm_sg_get(s, n3, n2 + 1) == 2 && wm_sg_get(s, n3 + 1, n2 + 1) == 2) {
            ++n5;
            ++n7;
            n8 = 262144;
        } else if (wm_sg_get(s2, n3 - 1, n2) == 0 && wm_sg_get(s2, n3, n2 + 1) == 0 && wm_sg_get(s2, n3 - 1, n2 + 1) == 0 &&
                   wm_sg_get(s, n3 - 1, n2) == 2 && wm_sg_get(s, n3, n2 + 1) == 2 && wm_sg_get(s, n3 - 1, n2 + 1) == 2) {
            --n4;
            ++n7;
            n8 = 262144;
        } else if (wm_sg_get(s2, n3 - 1, n2) == 0 && wm_sg_get(s2, n3, n2 - 1) == 0 && wm_sg_get(s2, n3 - 1, n2 - 1) == 0 &&
                   wm_sg_get(s, n3 - 1, n2) == 2 && wm_sg_get(s, n3, n2 - 1) == 2 && wm_sg_get(s, n3 - 1, n2 - 1) == 2) {
            --n4;
            --n6;
            n8 = 262144;
        } else if (wm_sg_get(s2, n3 + 1, n2) == 0 && wm_sg_get(s, n3 + 1, n2) == 2) {
            ++n5;
            n8 = 131072;
        } else if (wm_sg_get(s2, n3, n2 + 1) == 0 && wm_sg_get(s, n3, n2 + 1) == 2) {
            ++n7;
            n8 = 131072;
        } else if (wm_sg_get(s2, n3 - 1, n2) == 0 && wm_sg_get(s, n3 - 1, n2) == 2) {
            --n4;
            n8 = 131072;
        } else if (wm_sg_get(s2, n3, n2 - 1) == 0 && wm_sg_get(s, n3, n2 - 1) == 2) {
            --n6;
            n8 = 131072;
        }
        int n9 = gr_bool(g->random) ? n4 : n5;
        int n10 = gr_bool(g->random) ? n6 : n7;
        int n11 = 0x200000;
        if (!wm_sg_edges_to(s, n9, n10, 1)) {
            n9 = n9 == n4 ? n5 : n4;
            n10 = n10 == n6 ? n7 : n6;
            if (!wm_sg_edges_to(s, n9, n10, 1)) {
                n10 = n10 == n6 ? n7 : n6;
                if (!wm_sg_edges_to(s, n9, n10, 1)) {
                    n9 = n9 == n4 ? n5 : n4;
                    n10 = n10 == n6 ? n7 : n6;
                    if (!wm_sg_edges_to(s, n9, n10, 1)) {
                        n11 = 0;
                        n9 = n4;
                        n10 = n6;
                    }
                }
            }
        }
        for (int i = n6; i <= n7; ++i)
            for (int j = n4; j <= n5; ++j) {
                if (j == n9 && i == n10) wm_sg_set(s2, j, i, 0x100000 | n11 | n8 | id);
                else wm_sg_set(s2, j, i, n8 | id);
            }
        ++id;
    }
}

static void wm_grid_init(WmGrid *g, JRandom *random) {
    g->random = random;
    g->entrance_x = 7;
    g->entrance_y = 4;
    int ex = g->entrance_x, ey = g->entrance_y;
    WmSimpleGrid *b = &g->base;
    wm_sg_init(b, 11, 11, 5);
    wm_sg_fill(b, ex, ey, ex + 1, ey + 1, 3);
    wm_sg_fill(b, ex - 1, ey, ex - 1, ey + 1, 2);
    wm_sg_fill(b, ex + 2, ey - 2, ex + 3, ey + 3, 5);
    wm_sg_fill(b, ex + 1, ey - 2, ex + 1, ey - 1, 1);
    wm_sg_fill(b, ex + 1, ey + 2, ex + 1, ey + 3, 1);
    wm_sg_set(b, ex - 1, ey - 1, 1);
    wm_sg_set(b, ex - 1, ey + 2, 1);
    wm_sg_fill(b, 0, 0, 11, 1, 5);
    wm_sg_fill(b, 0, 9, 11, 11, 5);
    wm_recursive_corridor(g, b, ex, ey - 2, F_WEST, 6);
    wm_recursive_corridor(g, b, ex, ey + 3, F_WEST, 6);
    wm_recursive_corridor(g, b, ex - 2, ey - 1, F_WEST, 3);
    wm_recursive_corridor(g, b, ex - 2, ey + 2, F_WEST, 3);
    while (wm_clean_edges(b)) {}
    wm_sg_init(&g->rooms[0], 11, 11, 5);
    wm_sg_init(&g->rooms[1], 11, 11, 5);
    wm_sg_init(&g->rooms[2], 11, 11, 5);
    wm_identify_rooms(g, b, &g->rooms[0]);
    wm_identify_rooms(g, b, &g->rooms[1]);
    wm_sg_fill(&g->rooms[0], ex + 1, ey, ex + 1, ey + 1, 0x800000);
    wm_sg_fill(&g->rooms[1], ex + 1, ey, ex + 1, ey + 1, 0x800000);
    wm_sg_init(&g->third, b->width, b->height, 5);
    wm_setup_third_floor(g);
    wm_identify_rooms(g, &g->third, &g->rooms[2]);
}

/* ---- positions ---- */
typedef struct { int x, y, z; } WmPos;

static WmPos wm_off(WmPos p, int f, int n) {
    p.x += FDX[f] * n;
    p.y += FDY[f] * n;
    p.z += FDZ[f] * n;
    return p;
}
static WmPos wm_up(WmPos p, int n) { p.y += n; return p; }
/* Rotation.rotate(EnumFacing) */
static int wm_rf(int rot, int f) { return rot_facing(f, rot); }

/* ---- MansionTemplate ---- */
static void wm_add_template(PieceList *list, const char *name, WmPos pos, int rot, int mirror) {
    Piece *p = piece_new(PK_WM_TEMPLATE, 0);
    size_t len = strlen(name);
    char *nm = xmalloc(len + 1);
    memcpy(nm, name, len + 1);
    p->extra = nm;
    p->v[0] = rot;
    p->v[1] = mirror;
    p->tpl_x = pos.x;
    p->tpl_y = pos.y;
    p->tpl_z = pos.z;
    piece_set_facing(p, F_NORTH); /* StructureComponentTemplate.setup */
    char path[128];
    snprintf(path, sizeof path, "mansion/%s", name);
    Template *t = template_get(NULL, path, 0);   /* WoodlandMansionPieces: getTemplate(null, ...) */
    /* setBoundingBoxFromTemplate */
    int sx = 0, sy = 0, sz = 0;
    if (t) tpl_transformed_size(t, rot, &sx, &sy, &sz);
    SBB bb = sbb(0, 0, 0, sx, sy - 1, sz);
    switch (rot) {
    case ROT_CW90: sbb_offset(&bb, -sx, 0, 0); break;
    case ROT_CCW90: sbb_offset(&bb, 0, 0, -sz); break;
    case ROT_CW180: sbb_offset(&bb, -sx, 0, -sz); break;
    default: break;
    }
    if (mirror == MIRROR_FRONT_BACK) {
        WmPos o = {0, 0, 0};
        if (rot == ROT_CW90 || rot == ROT_CCW90) o = wm_off(o, wm_rf(rot, F_WEST), sz);
        else if (rot == ROT_CW180) o = wm_off(o, F_EAST, sx);
        else o = wm_off(o, F_WEST, sx);
        sbb_offset(&bb, o.x, 0, o.z);
    } else if (mirror == MIRROR_LEFT_RIGHT) {
        WmPos o = {0, 0, 0};
        if (rot == ROT_CW90 || rot == ROT_CCW90) o = wm_off(o, wm_rf(rot, F_NORTH), sx);
        else if (rot == ROT_CW180) o = wm_off(o, F_SOUTH, sz);
        else o = wm_off(o, F_NORTH, sz);
        sbb_offset(&bb, o.x, 0, o.z);
    }
    sbb_offset(&bb, pos.x, pos.y, pos.z);
    p->bb = bb;
    plist_add(list, p);
}

/* ---- Placer ---- */
typedef struct {
    PieceList *list;
    JRandom *random;
    int start_x, start_y;
} WmPlacer;

typedef struct {
    int rotation;
    WmPos position;
    const char *wall_type;
} WmPlacementData;

enum { WM_FLOOR1 = 0, WM_FLOOR2 = 1, WM_FLOOR3 = 2 };

static void wm_room_1x1(JRandom *r, int floor, char *buf, size_t n) {
    if (floor == WM_FLOOR1) snprintf(buf, n, "1x1_a%d", gr_int(r, 5) + 1);
    else snprintf(buf, n, "1x1_b%d", gr_int(r, 4) + 1);
}
static void wm_room_1x1_secret(JRandom *r, int floor, char *buf, size_t n) {
    (void)floor;
    snprintf(buf, n, "1x1_as%d", gr_int(r, 4) + 1);
}
static void wm_room_1x2_side(JRandom *r, int floor, int stairs, char *buf, size_t n) {
    if (floor == WM_FLOOR1) snprintf(buf, n, "1x2_a%d", gr_int(r, 9) + 1);
    else if (stairs) snprintf(buf, n, "1x2_c_stairs");
    else snprintf(buf, n, "1x2_c%d", gr_int(r, 4) + 1);
}
static void wm_room_1x2_front(JRandom *r, int floor, int stairs, char *buf, size_t n) {
    if (floor == WM_FLOOR1) snprintf(buf, n, "1x2_b%d", gr_int(r, 5) + 1);
    else if (stairs) snprintf(buf, n, "1x2_d_stairs");
    else snprintf(buf, n, "1x2_d%d", gr_int(r, 5) + 1);
}
static void wm_room_1x2_secret(JRandom *r, int floor, char *buf, size_t n) {
    if (floor == WM_FLOOR1) snprintf(buf, n, "1x2_s%d", gr_int(r, 2) + 1);
    else snprintf(buf, n, "1x2_se%d", gr_int(r, 1) + 1);
}
static void wm_room_2x2(JRandom *r, int floor, char *buf, size_t n) {
    if (floor == WM_FLOOR1) snprintf(buf, n, "2x2_a%d", gr_int(r, 4) + 1);
    else snprintf(buf, n, "2x2_b%d", gr_int(r, 5) + 1);
}

static void wm_entrance(WmPlacer *pl, WmPlacementData *pd) {
    int f = wm_rf(pd->rotation, F_WEST);
    wm_add_template(pl->list, "entrance", wm_off(pd->position, f, 9), pd->rotation, MIRROR_NONE);
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_SOUTH), 16);
}
static void wm_wall_piece(WmPlacer *pl, WmPlacementData *pd) {
    wm_add_template(pl->list, pd->wall_type, wm_off(pd->position, wm_rf(pd->rotation, F_EAST), 7), pd->rotation, MIRROR_NONE);
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_SOUTH), 8);
}
static void wm_turn(WmPlacer *pl, WmPlacementData *pd) {
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_SOUTH), -1);
    wm_add_template(pl->list, "wall_corner", pd->position, pd->rotation, MIRROR_NONE);
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_SOUTH), -7);
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_WEST), -6);
    pd->rotation = rot_add(pd->rotation, ROT_CW90);
}
static void wm_inner_turn(WmPlacementData *pd) {
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_SOUTH), 6);
    pd->position = wm_off(pd->position, wm_rf(pd->rotation, F_EAST), 8);
    pd->rotation = rot_add(pd->rotation, ROT_CCW90);
}

static void wm_traverse_outer_walls(WmPlacer *pl, WmPlacementData *pd, const WmSimpleGrid *s, int f, int x, int y, int ex, int ey) {
    int n5 = x, n6 = y, f0 = f;
    do {
        if (!wm_is_house(s, n5 + FDX[f], n6 + FDZ[f])) {
            wm_turn(pl, pd);
            f = fac_rotate_y(f);
            if (n5 == ex && n6 == ey && f0 == f) continue;
            wm_wall_piece(pl, pd);
            continue;
        }
        int fc = fac_rotate_y_ccw(f);
        if (wm_is_house(s, n5 + FDX[f], n6 + FDZ[f]) && wm_is_house(s, n5 + FDX[f] + FDX[fc], n6 + FDZ[f] + FDZ[fc])) {
            wm_inner_turn(pd);
            n5 += FDX[f];
            n6 += FDZ[f];
            f = fc;
            continue;
        }
        n5 += FDX[f];
        n6 += FDZ[f];
        if (n5 == ex && n6 == ey && f0 == f) continue;
        wm_wall_piece(pl, pd);
    } while (n5 != ex || n6 != ey || f0 != f);
}

static WmPos wm_cell(const WmPlacer *pl, WmPos base, int rot, int x, int y, int east_extra) {
    base = wm_off(base, wm_rf(rot, F_SOUTH), 8 + (y - pl->start_y) * 8);
    return wm_off(base, wm_rf(rot, F_EAST), east_extra + (x - pl->start_x) * 8);
}

static void wm_create_roof(WmPlacer *pl, WmPos bp, int rot, const WmSimpleGrid *s, const WmSimpleGrid *s2) {
    PieceList *l = pl->list;
    int E = wm_rf(rot, F_EAST), S = wm_rf(rot, F_SOUTH), W = wm_rf(rot, F_WEST), N = wm_rf(rot, F_NORTH);
    for (int n2 = 0; n2 < s->height; ++n2)
        for (int n = 0; n < s->width; ++n) {
            WmPos p3 = wm_cell(pl, bp, rot, n, n2, 0);
            int bl = s2 != NULL && wm_is_house(s2, n, n2);
            if (!wm_is_house(s, n, n2) || bl) continue;
            wm_add_template(l, "roof", wm_up(p3, 3), rot, MIRROR_NONE);
            if (!wm_is_house(s, n + 1, n2)) wm_add_template(l, "roof_front", wm_off(p3, E, 6), rot, MIRROR_NONE);
            if (!wm_is_house(s, n - 1, n2))
                wm_add_template(l, "roof_front", wm_off(wm_off(p3, E, 0), S, 7), rot_add(rot, ROT_CW180), MIRROR_NONE);
            if (!wm_is_house(s, n, n2 - 1)) wm_add_template(l, "roof_front", wm_off(p3, W, 1), rot_add(rot, ROT_CCW90), MIRROR_NONE);
            if (wm_is_house(s, n, n2 + 1)) continue;
            wm_add_template(l, "roof_front", wm_off(wm_off(p3, E, 6), S, 6), rot_add(rot, ROT_CW90), MIRROR_NONE);
        }
    if (s2 != NULL) {
        for (int n2 = 0; n2 < s->height; ++n2)
            for (int n = 0; n < s->width; ++n) {
                WmPos p3 = wm_cell(pl, bp, rot, n, n2, 0);
                int bl = wm_is_house(s2, n, n2);
                if (!wm_is_house(s, n, n2) || !bl) continue;
                if (!wm_is_house(s, n + 1, n2)) wm_add_template(l, "small_wall", wm_off(p3, E, 7), rot, MIRROR_NONE);
                if (!wm_is_house(s, n - 1, n2))
                    wm_add_template(l, "small_wall", wm_off(wm_off(p3, W, 1), S, 6), rot_add(rot, ROT_CW180), MIRROR_NONE);
                if (!wm_is_house(s, n, n2 - 1))
                    wm_add_template(l, "small_wall", wm_off(wm_off(p3, W, 0), N, 1), rot_add(rot, ROT_CCW90), MIRROR_NONE);
                if (!wm_is_house(s, n, n2 + 1))
                    wm_add_template(l, "small_wall", wm_off(wm_off(p3, E, 6), S, 7), rot_add(rot, ROT_CW90), MIRROR_NONE);
                if (!wm_is_house(s, n + 1, n2)) {
                    if (!wm_is_house(s, n, n2 - 1))
                        wm_add_template(l, "small_wall_corner", wm_off(wm_off(p3, E, 7), N, 2), rot, MIRROR_NONE);
                    if (!wm_is_house(s, n, n2 + 1))
                        wm_add_template(l, "small_wall_corner", wm_off(wm_off(p3, E, 8), S, 7), rot_add(rot, ROT_CW90), MIRROR_NONE);
                }
                if (wm_is_house(s, n - 1, n2)) continue;
                if (!wm_is_house(s, n, n2 - 1))
                    wm_add_template(l, "small_wall_corner", wm_off(wm_off(p3, W, 2), N, 1), rot_add(rot, ROT_CCW90), MIRROR_NONE);
                if (wm_is_house(s, n, n2 + 1)) continue;
                wm_add_template(l, "small_wall_corner", wm_off(wm_off(p3, W, 1), S, 8), rot_add(rot, ROT_CW180), MIRROR_NONE);
            }
    }
    for (int n2 = 0; n2 < s->height; ++n2)
        for (int n = 0; n < s->width; ++n) {
            WmPos p3 = wm_cell(pl, bp, rot, n, n2, 0);
            int bl = s2 != NULL && wm_is_house(s2, n, n2);
            if (!wm_is_house(s, n, n2) || bl) continue;
            if (!wm_is_house(s, n + 1, n2)) {
                WmPos p2 = wm_off(p3, E, 6);
                if (!wm_is_house(s, n, n2 + 1)) wm_add_template(l, "roof_corner", wm_off(p2, S, 6), rot, MIRROR_NONE);
                else if (wm_is_house(s, n + 1, n2 + 1)) wm_add_template(l, "roof_inner_corner", wm_off(p2, S, 5), rot, MIRROR_NONE);
                if (!wm_is_house(s, n, n2 - 1)) wm_add_template(l, "roof_corner", p2, rot_add(rot, ROT_CCW90), MIRROR_NONE);
                else if (wm_is_house(s, n + 1, n2 - 1))
                    wm_add_template(l, "roof_inner_corner", wm_off(wm_off(p3, E, 9), N, 2), rot_add(rot, ROT_CW90), MIRROR_NONE);
            }
            if (wm_is_house(s, n - 1, n2)) continue;
            WmPos p2 = wm_off(wm_off(p3, E, 0), S, 0);
            if (!wm_is_house(s, n, n2 + 1)) wm_add_template(l, "roof_corner", wm_off(p2, S, 6), rot_add(rot, ROT_CW90), MIRROR_NONE);
            else if (wm_is_house(s, n - 1, n2 + 1))
                wm_add_template(l, "roof_inner_corner", wm_off(wm_off(p2, S, 8), W, 3), rot_add(rot, ROT_CCW90), MIRROR_NONE);
            if (!wm_is_house(s, n, n2 - 1)) {
                wm_add_template(l, "roof_corner", p2, rot_add(rot, ROT_CW180), MIRROR_NONE);
                continue;
            }
            if (!wm_is_house(s, n - 1, n2 - 1)) continue;
            wm_add_template(l, "roof_inner_corner", wm_off(p2, S, 1), rot_add(rot, ROT_CW180), MIRROR_NONE);
        }
}

/* BlockPos.rotate(Rotation) */
static WmPos wm_pos_rotate(WmPos p, int rot) {
    WmPos o = p;
    switch (rot) {
    case ROT_CW90: o.x = -p.z; o.z = p.x; break;
    case ROT_CW180: o.x = -p.x; o.z = -p.z; break;
    case ROT_CCW90: o.x = p.z; o.z = -p.x; break;
    default: break;
    }
    return o;
}

static void wm_add_room_1x1(WmPlacer *pl, WmPos bp, int rot, int f, int floor) {
    char name[32];
    int rot2 = ROT_NONE;
    wm_room_1x1(pl->random, floor, name, sizeof name);
    if (f != F_EAST) {
        if (f == F_NORTH) rot2 = rot_add(rot2, ROT_CCW90);
        else if (f == F_WEST) rot2 = rot_add(rot2, ROT_CW180);
        else if (f == F_SOUTH) rot2 = rot_add(rot2, ROT_CW90);
        else wm_room_1x1_secret(pl->random, floor, name, sizeof name);
    }
    int zx, zy, zz;
    tpl_zero_pos(1, 0, 0, MIRROR_NONE, rot2, 7, 7, &zx, &zy, &zz);
    rot2 = rot_add(rot2, rot);
    WmPos b2 = {zx, zy, zz};
    b2 = wm_pos_rotate(b2, rot);
    WmPos b3 = {bp.x + b2.x, bp.y, bp.z + b2.z};
    wm_add_template(pl->list, name, b3, rot2, MIRROR_NONE);
}

static void wm_add_room_1x2(WmPlacer *pl, WmPos bp, int rot, int f, int f2, int floor, int stairs) {
    char name[32];
    int E = wm_rf(rot, F_EAST), S = wm_rf(rot, F_SOUTH), W = wm_rf(rot, F_WEST), N = wm_rf(rot, F_NORTH);
    PieceList *l = pl->list;
    JRandom *r = pl->random;
    if (f2 == F_EAST && f == F_SOUTH) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 1), rot, MIRROR_NONE);
    } else if (f2 == F_EAST && f == F_NORTH) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 1), S, 6), rot, MIRROR_LEFT_RIGHT);
    } else if (f2 == F_WEST && f == F_NORTH) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 7), S, 6), rot_add(rot, ROT_CW180), MIRROR_NONE);
    } else if (f2 == F_WEST && f == F_SOUTH) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 7), rot, MIRROR_FRONT_BACK);
    } else if (f2 == F_SOUTH && f == F_EAST) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 1), rot_add(rot, ROT_CW90), MIRROR_LEFT_RIGHT);
    } else if (f2 == F_SOUTH && f == F_WEST) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 7), rot_add(rot, ROT_CW90), MIRROR_NONE);
    } else if (f2 == F_NORTH && f == F_WEST) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 7), S, 6), rot_add(rot, ROT_CW90), MIRROR_FRONT_BACK);
    } else if (f2 == F_NORTH && f == F_EAST) {
        wm_room_1x2_side(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 1), S, 6), rot_add(rot, ROT_CCW90), MIRROR_NONE);
    } else if (f2 == F_SOUTH && f == F_NORTH) {
        wm_room_1x2_front(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 1), N, 8), rot, MIRROR_NONE);
    } else if (f2 == F_NORTH && f == F_SOUTH) {
        wm_room_1x2_front(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 7), S, 14), rot_add(rot, ROT_CW180), MIRROR_NONE);
    } else if (f2 == F_WEST && f == F_EAST) {
        wm_room_1x2_front(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 15), rot_add(rot, ROT_CW90), MIRROR_NONE);
    } else if (f2 == F_EAST && f == F_WEST) {
        wm_room_1x2_front(r, floor, stairs, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, W, 7), S, 6), rot_add(rot, ROT_CCW90), MIRROR_NONE);
    } else if (f2 == F_UP && f == F_EAST) {
        wm_room_1x2_secret(r, floor, name, sizeof name);
        wm_add_template(l, name, wm_off(bp, E, 15), rot_add(rot, ROT_CW90), MIRROR_NONE);
    } else if (f2 == F_UP && f == F_SOUTH) {
        wm_room_1x2_secret(r, floor, name, sizeof name);
        wm_add_template(l, name, wm_off(wm_off(bp, E, 1), N, 0), rot, MIRROR_NONE);
    }
}

static void wm_add_room_2x2(WmPlacer *pl, WmPos bp, int rot, int f, int f2, int floor) {
    int n = 0, n2 = 0, rot2 = rot, mirror = MIRROR_NONE;
    if (f2 == F_EAST && f == F_SOUTH) {
        n = -7;
    } else if (f2 == F_EAST && f == F_NORTH) {
        n = -7; n2 = 6; mirror = MIRROR_LEFT_RIGHT;
    } else if (f2 == F_NORTH && f == F_EAST) {
        n = 1; n2 = 14; rot2 = rot_add(rot, ROT_CCW90);
    } else if (f2 == F_NORTH && f == F_WEST) {
        n = 7; n2 = 14; rot2 = rot_add(rot, ROT_CCW90); mirror = MIRROR_LEFT_RIGHT;
    } else if (f2 == F_SOUTH && f == F_WEST) {
        n = 7; n2 = -8; rot2 = rot_add(rot, ROT_CW90);
    } else if (f2 == F_SOUTH && f == F_EAST) {
        n = 1; n2 = -8; rot2 = rot_add(rot, ROT_CW90); mirror = MIRROR_LEFT_RIGHT;
    } else if (f2 == F_WEST && f == F_NORTH) {
        n = 15; n2 = 6; rot2 = rot_add(rot, ROT_CW180);
    } else if (f2 == F_WEST && f == F_SOUTH) {
        n = 15; mirror = MIRROR_FRONT_BACK;
    }
    WmPos b2 = wm_off(wm_off(bp, wm_rf(rot, F_EAST), n), wm_rf(rot, F_SOUTH), n2);
    char name[32];
    wm_room_2x2(pl->random, floor, name, sizeof name);
    wm_add_template(pl->list, name, b2, rot2, mirror);
}

static void wm_add_room_2x2_secret(WmPlacer *pl, WmPos bp, int rot) {
    wm_add_template(pl->list, "2x2_s1", wm_off(bp, wm_rf(rot, F_EAST), 1), rot, MIRROR_NONE);
}

static void wm_create_mansion(WmPlacer *pl, WmPos bp, int rotation, WmGrid *grid) {
    PieceList *l = pl->list;
    WmPlacementData pd, pd2, pd3;
    pd.position = bp;
    pd.rotation = rotation;
    pd.wall_type = "wall_flat";
    wm_entrance(pl, &pd);
    pd2.position = wm_up(pd.position, 8);
    pd2.rotation = pd.rotation;
    pd2.wall_type = "wall_window";
    const WmSimpleGrid *sg = &grid->base, *sg2 = &grid->third;
    pl->start_x = grid->entrance_x + 1;
    pl->start_y = grid->entrance_y + 1;
    int n2 = grid->entrance_x + 1, n3 = grid->entrance_y;
    wm_traverse_outer_walls(pl, &pd, sg, F_SOUTH, pl->start_x, pl->start_y, n2, n3);
    wm_traverse_outer_walls(pl, &pd2, sg, F_SOUTH, pl->start_x, pl->start_y, n2, n3);
    pd3.position = wm_up(pd.position, 19);
    pd3.rotation = pd.rotation;
    pd3.wall_type = "wall_window";
    int bl = 0;
    for (int i = 0; i < sg2->height && !bl; ++i)
        for (int n = sg2->width - 1; n >= 0 && !bl; --n) {
            if (!wm_is_house(sg2, n, i)) continue;
            pd3.position = wm_off(pd3.position, wm_rf(rotation, F_SOUTH), 8 + (i - pl->start_y) * 8);
            pd3.position = wm_off(pd3.position, wm_rf(rotation, F_EAST), (n - pl->start_x) * 8);
            wm_wall_piece(pl, &pd3);
            wm_traverse_outer_walls(pl, &pd3, sg2, F_SOUTH, n, i, n, i);
            bl = 1;
        }
    wm_create_roof(pl, wm_up(bp, 16), rotation, sg, sg2);
    wm_create_roof(pl, wm_up(bp, 27), rotation, sg2, NULL);

    int E = wm_rf(rotation, F_EAST), S = wm_rf(rotation, F_SOUTH), W = wm_rf(rotation, F_WEST), N = wm_rf(rotation, F_NORTH);
    for (int n = 0; n < 3; ++n) {
        WmPos bp2 = wm_up(bp, 8 * n + (n == 2 ? 3 : 0));
        const WmSimpleGrid *s3 = &grid->rooms[n];
        const WmSimpleGrid *s4 = n == 2 ? sg2 : sg;
        const char *carpet_s = n == 0 ? "carpet_south" : "carpet_south_2";
        const char *carpet_w = n == 0 ? "carpet_west" : "carpet_west_2";
        for (int i = 0; i < s4->height; ++i)
            for (int j = 0; j < s4->width; ++j) {
                if (wm_sg_get(s4, j, i) != 1) continue;
                WmPos o = wm_cell(pl, bp2, rotation, j, i, 0);
                wm_add_template(l, "corridor_floor", o, rotation, MIRROR_NONE);
                if (wm_sg_get(s4, j, i - 1) == 1 || (wm_sg_get(s3, j, i - 1) & 0x800000) == 0x800000)
                    wm_add_template(l, "carpet_north", wm_up(wm_off(o, E, 1), 1), rotation, MIRROR_NONE);
                if (wm_sg_get(s4, j + 1, i) == 1 || (wm_sg_get(s3, j + 1, i) & 0x800000) == 0x800000)
                    wm_add_template(l, "carpet_east", wm_up(wm_off(wm_off(o, S, 1), E, 5), 1), rotation, MIRROR_NONE);
                if (wm_sg_get(s4, j, i + 1) == 1 || (wm_sg_get(s3, j, i + 1) & 0x800000) == 0x800000)
                    wm_add_template(l, carpet_s, wm_off(wm_off(o, S, 5), W, 1), rotation, MIRROR_NONE);
                if (wm_sg_get(s4, j - 1, i) != 1 && (wm_sg_get(s3, j - 1, i) & 0x800000) != 0x800000) continue;
                wm_add_template(l, carpet_w, wm_off(wm_off(o, W, 1), N, 1), rotation, MIRROR_NONE);
            }
        const char *wall = n == 0 ? "indoors_wall" : "indoors_wall_2";
        const char *door = n == 0 ? "indoors_door" : "indoors_door_2";
        for (int i = 0; i < s4->height; ++i)
            for (int j = 0; j < s4->width; ++j) {
                int bl2 = n == 2 && wm_sg_get(s4, j, i) == 3;
                if (wm_sg_get(s4, j, i) != 2 && !bl2) continue;
                int n4 = wm_sg_get(s3, j, i);
                int n5 = n4 & 0xF0000;
                int n6 = n4 & 0xFFFF;
                bl2 = bl2 && (n4 & 0x800000) == 0x800000;
                int doors[4], nd = 0;
                if ((n4 & 0x200000) == 0x200000) {
                    for (int k = 0; k < 4; k++) {
                        int f = HPLANE[k];
                        if (wm_sg_get(s4, j + FDX[f], i + FDZ[f]) != 1) continue;
                        doors[nd++] = f;
                    }
                }
                int o2 = F_NONE;
                if (nd > 0) o2 = doors[gr_int(pl->random, nd)];
                else if ((n4 & 0x100000) == 0x100000) o2 = F_UP;
                WmPos p3 = wm_cell(pl, bp2, rotation, j, i, -1);
                if (wm_is_house(s4, j - 1, i) && !wm_is_room_id(grid, j - 1, i, n, n6))
                    wm_add_template(l, o2 == F_WEST ? door : wall, p3, rotation, MIRROR_NONE);
                if (wm_sg_get(s4, j + 1, i) == 1 && !bl2)
                    wm_add_template(l, o2 == F_EAST ? door : wall, wm_off(p3, E, 8), rotation, MIRROR_NONE);
                if (wm_is_house(s4, j, i + 1) && !wm_is_room_id(grid, j, i + 1, n, n6))
                    wm_add_template(l, o2 == F_SOUTH ? door : wall, wm_off(wm_off(p3, S, 7), E, 7), rot_add(rotation, ROT_CW90), MIRROR_NONE);
                if (wm_sg_get(s4, j, i - 1) == 1 && !bl2)
                    wm_add_template(l, o2 == F_NORTH ? door : wall, wm_off(wm_off(p3, N, 1), E, 7), rot_add(rotation, ROT_CW90), MIRROR_NONE);
                if (n5 == 65536) {
                    wm_add_room_1x1(pl, p3, rotation, o2, n);
                    continue;
                }
                if (n5 == 131072 && o2 != F_NONE) {
                    int f = wm_1x2_dir(grid, j, i, n, n6);
                    int stairs = (n4 & 0x400000) == 0x400000;
                    wm_add_room_1x2(pl, p3, rotation, f, o2, n, stairs);
                    continue;
                }
                if (n5 == 262144 && o2 != F_NONE && o2 != F_UP) {
                    int f = fac_rotate_y(o2);
                    if (!wm_is_room_id(grid, j + FDX[f], i + FDZ[f], n, n6)) f = fac_opposite(f);
                    wm_add_room_2x2(pl, p3, rotation, f, o2, n);
                    continue;
                }
                if (n5 != 262144 || o2 != F_UP) continue;
                wm_add_room_2x2_secret(pl, p3, rotation);
            }
    }
}

/* ---- WoodlandMansion.Start ---- */
static Start *mansion_create_start(SCtx *c, JRandom *rand, int cx, int cz) {
    Start *s = start_new(ST_MANSION, cx, cz);
    int rotation = gr_int(rand, 4);
    Primer *pr = xcalloc(1, sizeof *pr);
    overworld_fill_primer(c->g, cx, cz, pr);
    int n3 = 5, n4 = 5;
    if (rotation == ROT_CW90) n3 = -5;
    else if (rotation == ROT_CW180) { n3 = -5; n4 = -5; }
    else if (rotation == ROT_CCW90) n4 = -5;
    int n5 = primer_ground(pr, 7, 7);
    int n6 = primer_ground(pr, 7, 7 + n4);
    int n7 = primer_ground(pr, 7 + n3, 7);
    int n8 = primer_ground(pr, 7 + n3, 7 + n4);
    free(pr);
    int a = n5 < n6 ? n5 : n6, b = n7 < n8 ? n7 : n8;
    int n9 = a < b ? a : b;
    if (n9 < 60) {
        s->sizeable = 0;
        return s;
    }
    WmPos bp = {cx * 16 + 8, n9 + 1, cz * 16 + 8};
    WmGrid *grid = xcalloc(1, sizeof *grid);
    wm_grid_init(grid, rand);
    WmPlacer pl = {&s->pieces, rand, 0, 0};
    wm_create_mansion(&pl, bp, rotation, grid);
    free(grid);
    start_update_bb(s);
    s->sizeable = 1;
    return s;
}


/* MansionTemplate.addComponentParts (StructureComponentTemplate) + handleDataMarker */
static int mansion_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) {
    (void)s;
    if (p->kind != PK_WM_TEMPLATE || !p->extra) return 1;
    W *w = c->w;
    char path[128];
    snprintf(path, sizeof path, "mansion/%s", (const char *)p->extra);
    Template *t = template_get(c->w, path, 0);   /* WoodlandMansionPieces: getTemplate(null, ...) */
    int rot = p->v[0], mirror = p->v[1];
    Placement ps = placement_default();
    ps.ignore_entities = 1;
    ps.rotation = rot;
    ps.mirror = mirror;
    ps.has_bb = 1;
    ps.bb = *clip;
    int tx = (int)p->tpl_x, ty = (int)p->tpl_y, tz = (int)p->tpl_z;
    if (!t) return 1;
    template_place(w, t, tx, ty, tz, &ps, 18);
    WmMarkerList ml = {NULL, 0, 0};
    template_data_blocks(t, tx, ty, tz, &ps, wm_marker_cb, &ml);
    wm_hashmap_order(&ml);
    for (int i = 0; i < ml.count; i++) {
        const WmMarker *m = &ml.items[i];
        const char *str = m->marker;
        if (!strncmp(str, "Chest", 5)) {
            int f = F_NORTH; /* BlockChest default FACING */
            if (!strcmp(str, "ChestWest")) f = rot_facing(F_WEST, rot);
            else if (!strcmp(str, "ChestEast")) f = rot_facing(F_EAST, rot);
            else if (!strcmp(str, "ChestSouth")) f = rot_facing(F_SOUTH, rot);
            else if (!strcmp(str, "ChestNorth")) f = rot_facing(F_NORTH, rot);
            pchest_at(w, clip, rand, m->x, m->y, m->z, LEG(B_CHEST, f), "minecraft:chests/woodland_mansion");
        } else if (!strcmp(str, "Mage") || !strcmp(str, "Warrior")) {
            /* persistent EntityEvoker / EntityVindicator at moveToBlockPosAndAngles(pos); world.rand only */
            gw_spawn_structure_mob(w, str[0] == 'M' ? "evocation_illager" : "vindication_illager", (double)m->x + 0.5, (double)m->y,
                                   (double)m->z + 0.5, -1);
            gw_set(w, m->x, m->y, m->z, 0, 2);
        }
    }
    free(ml.items);
    return 1;
}

/* WoodlandMansion.Start.generateStructure, after super.generateStructure */
static void mansion_post_generate(SCtx *c, Start *s, const SBB *clip) {
    W *w = c->w;
    int n = s->bb.y0;
    for (int i = clip->x0; i <= clip->x1; ++i)
        for (int j = clip->z0; j <= clip->z1; ++j) {
            if (gw_is_air(w, i, n, j) || !sbb_inside(&s->bb, i, n, j)) continue;
            int inside = 0;
            for (int k = 0; k < s->pieces.count; k++)
                if (sbb_inside(&s->pieces.items[k]->bb, i, n, j)) { inside = 1; break; }
            if (!inside) continue;
            for (int k = n - 1; k > 1 && (gw_is_air(w, i, k, j) || gen_mat_liquid(gw_mat(w, i, k, j))); --k)
                gw_set(w, i, k, j, LEG(B_COBBLESTONE, 0), 2);
        }
}

/*@@FAMILIES@@*/

/* ================================================================== family stubs (replaced by the implementations above) */
#ifndef HAVE_TEMPLE
static Start *temple_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; return start_new(ST_TEMPLE, cx, cz); }
static int temple_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_VILLAGE
static Start *village_create_start(SCtx *c, JRandom *rand, int cx, int cz, int size) { (void)c; (void)rand; (void)size; Start *s = start_new(ST_VILLAGE, cx, cz); s->sizeable = 0; return s; }
static int village_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_STRONGHOLD
static Start *stronghold_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; return start_new(ST_STRONGHOLD, cx, cz); }
static int stronghold_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_MONUMENT
static Start *monument_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; return start_new(ST_MONUMENT, cx, cz); }
static int monument_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_FORTRESS
static Start *fortress_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; return start_new(ST_FORTRESS, cx, cz); }
static int fortress_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_ENDCITY
static Start *endcity_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; Start *s = start_new(ST_ENDCITY, cx, cz); s->sizeable = 0; return s; }
static int endcity_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
#endif
#ifndef HAVE_MANSION
static Start *mansion_create_start(SCtx *c, JRandom *rand, int cx, int cz) { (void)c; (void)rand; Start *s = start_new(ST_MANSION, cx, cz); s->sizeable = 0; return s; }
static int mansion_parts(SCtx *c, Start *s, Piece *p, JRandom *rand, const SBB *clip) { (void)c; (void)s; (void)p; (void)rand; (void)clip; return 1; }
static void mansion_post_generate(SCtx *c, Start *s, const SBB *clip) { (void)c; (void)s; (void)clip; }
#endif

/* MapGenStructureData / MapGenStructureIO (needs every family above) */
#include "gen_structures_io.inc"
