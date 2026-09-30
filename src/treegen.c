/* treegen.c - tree and huge mushroom generators (net.minecraft.world.gen.feature.WorldGenTrees, WorldGenBigTree,
 * WorldGenBirchTree, WorldGenTaiga2, WorldGenHugeTrees/WorldGenMegaPineTree/WorldGenMegaJungle, WorldGenSavannaTree,
 * WorldGenCanopyTree, WorldGenBigMushroom).
 *
 * Public API:
 *   int treegen_generate(World *w, JRandom *rand, int x, int y, int z, int kind, int wood_variant, int notify,
 *                        int param1, int param2);
 * kind (TREEGEN_*):
 *   0 OAK          WorldGenTrees: wood_variant = log/leaf variant 0..5 (oak,spruce,birch,jungle,acacia,dark_oak),
 *                  param1 = minTreeHeight (0 -> 4), param2 = vinesGrow
 *   1 BIG_OAK      WorldGenBigTree
 *   2 BIRCH        WorldGenBirchTree: param1 = useExtraRandomHeight
 *   3 SPRUCE       WorldGenTaiga2
 *   4 MEGA_PINE    WorldGenMegaPineTree: param1 = useBaseHeight
 *   5 MEGA_JUNGLE  WorldGenMegaJungle: wood_variant, param1 = baseHeight, param2 = extraRandomHeight
 *   6 SAVANNA      WorldGenSavannaTree
 *   7 CANOPY       WorldGenCanopyTree
 *   8 HUGE_MUSHROOM WorldGenBigMushroom: wood_variant 0 = brown, 1 = red, -1 = random
 * notify: setBlockAndNotifyAdequately flags (1 -> 3, 0 -> 2). Returns 1 if the feature was placed. */
#include "blocks_internal.h"
#include <math.h>
#include <stdlib.h>

enum { TREEGEN_OAK, TREEGEN_BIG_OAK, TREEGEN_BIRCH, TREEGEN_SPRUCE, TREEGEN_MEGA_PINE, TREEGEN_MEGA_JUNGLE,
       TREEGEN_SAVANNA, TREEGEN_CANOPY, TREEGEN_HUGE_MUSHROOM };

int treegen_generate(World *w, JRandom *rand, int x, int y, int z, int kind, int wood_variant, int notify, int param1, int param2);

typedef struct { World *w; JRandom *r; int flags; } Gen;

static const Facing PLANE_H[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};

static BState st_at(Gen *g, int x, int y, int z) { return world_get_state(g->w, x, y, z); }
static int id_at(Gen *g, int x, int y, int z) { return BS_ID(world_get_state(g->w, x, y, z)); }
static const Material *mat_at(Gen *g, int x, int y, int z) { return blk_material(world_get_state(g->w, x, y, z)); }
static int air_or_leaves(const Material *m) { return m == &MAT_AIR || m == &MAT_LEAVES; }
static int full_block_at(Gen *g, int x, int y, int z) {
    BState s = st_at(g, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->is_full_block(b, s);
}
static void set_block(Gen *g, int x, int y, int z, BState s) { world_set_state(g->w, x, y, z, s, g->flags); }
static int floor_f(float f) { int i = (int)f; return f < (float)i ? i - 1 : i; }

static BState with_named(BState s, const char *name, int v) {
    const Block *b = bs_block(s);
    for (int i = 0; i < b->prop_count; i++)
        if (!strcmp(b->props[i]->name, name)) return bs_with(s, b->props[i], v);
    return s;
}

/* Blocks.LOG / LOG2 with the planks variant (axis y) and LEAVES / LEAVES2 with check_decay=false */
static BState log_state(int variant) {
    BState s = variant < 4 ? block_by_id(ID_LOG)->default_state : block_by_id(ID_LOG2)->default_state;
    return with_named(with_named(s, "variant", variant < 4 ? variant : variant - 4), "axis", 1);
}
static BState leaves_state(int variant) {
    BState s = variant < 4 ? block_by_id(ID_LEAVES)->default_state : block_by_id(ID_LEAVES2)->default_state;
    return with_named(with_named(s, "variant", variant < 4 ? variant : variant - 4), "check_decay", 0);
}
static BState vine_state(Facing f) {
    const Property *p = f == FACE_NORTH ? &PROP_NORTH : f == FACE_SOUTH ? &PROP_SOUTH : f == FACE_WEST ? &PROP_WEST : &PROP_EAST;
    return bs_with(block_by_id(ID_VINE)->default_state, p, 1);
}

/* WorldGenAbstractTree.isReplaceable: canGrowInto, and Forge's isAir / isLeaves (the material, here) / isWood */
static int can_grow_into(const Block *b) {
    const Material *m = b->material;
    return m == &MAT_AIR || m == &MAT_LEAVES || b->id == ID_GRASS || b->id == ID_DIRT || b->id == ID_LOG ||
           b->id == ID_LOG2 || b->id == ID_SAPLING || b->id == ID_VINE || (b->flags & BF_WOOD);
}
static int can_grow_into_at(Gen *g, int x, int y, int z) { return can_grow_into(bs_block(st_at(g, x, y, z))); }
static void set_dirt_at(Gen *g, int x, int y, int z) {
    if (id_at(g, x, y, z) != ID_DIRT) set_block(g, x, y, z, block_by_id(ID_DIRT)->default_state);
}

/* Shared "space check" used by WorldGenTrees / Birch / Savanna */
static int check_space_simple(Gen *g, int x, int y, int z, int h) {
    int ok = 1;
    for (int j = y; j <= y + 1 + h; j++) {
        int k = 1;
        if (j == y) k = 0;
        if (j >= y + 1 + h - 2) k = 2;
        for (int l = x - k; l <= x + k && ok; l++)
            for (int m = z - k; m <= z + k && ok; m++) {
                if (j >= 0 && j < 256) { if (!can_grow_into_at(g, l, j, m)) ok = 0; }
                else ok = 0;
            }
    }
    return ok;
}

/* ------------------------------------------------------------------ WorldGenTrees */
static void add_vine(Gen *g, int x, int y, int z, Facing side) { set_block(g, x, y, z, vine_state(side)); }
static void add_hanging_vine(Gen *g, int x, int y, int z, Facing side) {
    add_vine(g, x, y, z, side);
    y--;
    for (int i = 4; mat_at(g, x, y, z) == &MAT_AIR && i > 0; i--) {
        add_vine(g, x, y, z, side);
        y--;
    }
}

static int gen_trees(Gen *g, int x, int y, int z, int min_h, int variant, int vines) {
    JRandom *r = g->r;
    BState wood = log_state(variant), leaves = leaves_state(variant);
    int h = jr_next_int_n(r, 3) + min_h;
    if (y < 1 || y + h + 1 > 256) return 0;
    if (!check_space_simple(g, x, y, z, h)) return 0;
    int below = id_at(g, x, y - 1, z);
    if ((below != ID_GRASS && below != ID_DIRT && below != ID_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(g, x, y - 1, z);
    for (int j = y - 3 + h; j <= y + h; j++) {
        int dy = j - (y + h), rad = 1 - dy / 2;
        for (int l = x - rad; l <= x + rad; l++) {
            int dx = l - x;
            for (int m = z - rad; m <= z + rad; m++) {
                int dz = m - z;
                if (abs(dx) == rad && abs(dz) == rad && (jr_next_int_n(r, 2) == 0 || dy == 0)) continue;
                const Material *mt = mat_at(g, l, j, m);
                if (mt != &MAT_AIR && mt != &MAT_LEAVES && mt != &MAT_VINE) continue;
                set_block(g, l, j, m, leaves);
            }
        }
    }
    for (int i = 0; i < h; i++) {
        const Material *mt = mat_at(g, x, y + i, z);
        if (mt != &MAT_AIR && mt != &MAT_LEAVES && mt != &MAT_VINE) continue;
        set_block(g, x, y + i, z, wood);
        if (!vines || i <= 0) continue;
        if (jr_next_int_n(r, 3) > 0 && world_is_air(g->w, x - 1, y + i, z)) add_vine(g, x - 1, y + i, z, FACE_EAST);
        if (jr_next_int_n(r, 3) > 0 && world_is_air(g->w, x + 1, y + i, z)) add_vine(g, x + 1, y + i, z, FACE_WEST);
        if (jr_next_int_n(r, 3) > 0 && world_is_air(g->w, x, y + i, z - 1)) add_vine(g, x, y + i, z - 1, FACE_SOUTH);
        if (jr_next_int_n(r, 3) > 0 && world_is_air(g->w, x, y + i, z + 1)) add_vine(g, x, y + i, z + 1, FACE_NORTH);
    }
    if (vines) {
        for (int j = y - 3 + h; j <= y + h; j++) {
            int dy = j - (y + h), rad = 2 - dy / 2;
            for (int l = x - rad; l <= x + rad; l++)
                for (int m = z - rad; m <= z + rad; m++) {
                    if (mat_at(g, l, j, m) != &MAT_LEAVES) continue;
                    if (jr_next_int_n(r, 4) == 0 && mat_at(g, l - 1, j, m) == &MAT_AIR) add_hanging_vine(g, l - 1, j, m, FACE_EAST);
                    if (jr_next_int_n(r, 4) == 0 && mat_at(g, l + 1, j, m) == &MAT_AIR) add_hanging_vine(g, l + 1, j, m, FACE_WEST);
                    if (jr_next_int_n(r, 4) == 0 && mat_at(g, l, j, m - 1) == &MAT_AIR) add_hanging_vine(g, l, j, m - 1, FACE_SOUTH);
                    if (jr_next_int_n(r, 4) == 0 && mat_at(g, l, j, m + 1) == &MAT_AIR) add_hanging_vine(g, l, j, m + 1, FACE_NORTH);
                }
        }
        if (jr_next_int_n(r, 5) == 0 && h > 5) {
            for (int n = 0; n < 2; n++)
                for (int k = 0; k < 4; k++) {
                    Facing f = PLANE_H[k];
                    if (jr_next_int_n(r, 4 - n) != 0) continue;
                    Facing o = FACE_OPPOSITE[f];
                    int age = jr_next_int_n(r, 3);
                    BState cocoa = with_named(block_by_id(ID_COCOA)->default_state, "age", age);
                    cocoa = bs_with(cocoa, &PROP_HFACING, face_to_hf(f));
                    set_block(g, x + FACE_DX[o], y + h - 5 + n, z + FACE_DZ[o], cocoa);
                }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ WorldGenBigTree */
typedef struct { int x, y, z, base; } Foliage;
typedef struct {
    Gen *g;
    JRandom rand;
    int bx, by, bz;
    int height_limit, height, leaf_distance_limit, height_limit_limit;
    double height_attenuation, branch_slope, scale_width, leaf_density;
    Foliage *fol;
    int nfol, capfol;
} BigTree;

static int bt_greatest(int dx, int dy, int dz) {
    int a = abs(dx), b = abs(dy), c = abs(dz);
    if (c > a && c > b) return c;
    if (b > a) return b;
    return a;
}

/* BlockPos.add(double...) of 0.5f + i * f */
static int bt_step(int base, int i, float f) { return floor_i((double)base + (double)(0.5f + (float)i * f)); }

static int bt_check_line(BigTree *t, int x0, int y0, int z0, int x1, int y1, int z1) {
    int dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    int n = bt_greatest(dx, dy, dz);
    if (n == 0) return -1;
    float fx = (float)dx / (float)n, fy = (float)dy / (float)n, fz = (float)dz / (float)n;
    for (int i = 0; i <= n; i++)
        if (!can_grow_into_at(t->g, bt_step(x0, i, fx), bt_step(y0, i, fy), bt_step(z0, i, fz))) return i;
    return -1;
}

static float bt_layer_size(BigTree *t, int n) {
    if ((float)n < (float)t->height_limit * 0.3f) return -1.0f;
    float f = (float)t->height_limit / 2.0f, f2 = f - (float)n;
    float f3 = (float)sqrt((double)(f * f - f2 * f2));
    if (f2 == 0.0f) f3 = f;
    else if (fabsf(f2) >= f) return 0.0f;
    return f3 * 0.5f;
}

static float bt_leaf_size(BigTree *t, int n) {
    if (n < 0 || n >= t->leaf_distance_limit) return -1.0f;
    if (n == 0 || n == t->leaf_distance_limit - 1) return 2.0f;
    return 3.0f;
}

static void bt_add_foliage(BigTree *t, int x, int y, int z, int base) {
    if (t->nfol == t->capfol) {
        t->capfol = t->capfol ? t->capfol * 2 : 16;
        t->fol = xrealloc(t->fol, sizeof(Foliage) * (size_t)t->capfol);
    }
    Foliage f = {x, y, z, base};
    t->fol[t->nfol++] = f;
}

static void bt_leaf_node_list(BigTree *t) {
    JRandom *r = &t->rand;
    t->height = (int)((double)t->height_limit * t->height_attenuation);
    if (t->height >= t->height_limit) t->height = t->height_limit - 1;
    int per_layer = (int)(1.382 + pow(t->leaf_density * (double)t->height_limit / 13.0, 2.0));
    if (per_layer < 1) per_layer = 1;
    int top = t->by + t->height;
    bt_add_foliage(t, t->bx, t->by + t->height, t->bz, top);
    for (int n = t->height_limit - t->leaf_distance_limit; n >= 0; n--) {
        float f = bt_layer_size(t, n);
        if (f < 0.0f) continue;
        for (int i = 0; i < per_layer; i++) {
            double d3 = t->scale_width * (double)f * ((double)jr_next_float(r) + 0.328);
            double d2 = (double)(jr_next_float(r) * 2.0f) * M_PI;
            double d4 = d3 * sin(d2) + 0.5;
            double d = d3 * cos(d2) + 0.5;
            int px = floor_i((double)t->bx + d4), py = floor_i((double)t->by + (double)(n - 1)), pz = floor_i((double)t->bz + d);
            if (bt_check_line(t, px, py, pz, px, py + t->leaf_distance_limit, pz) != -1) continue;
            int dx = t->bx - px, dz = t->bz - pz;
            double d5 = (double)py - sqrt((double)(dx * dx + dz * dz)) * t->branch_slope;
            int base = d5 > (double)top ? top : (int)d5;
            if (bt_check_line(t, t->bx, base, t->bz, px, py, pz) != -1) continue;
            bt_add_foliage(t, px, py, pz, base);
        }
    }
}

static void bt_cross_section(BigTree *t, int x, int y, int z, float f, BState s) {
    int n = (int)((double)f + 0.618);
    for (int i = -n; i <= n; i++)
        for (int j = -n; j <= n; j++) {
            if (!(pow((double)abs(i) + 0.5, 2.0) + pow((double)abs(j) + 0.5, 2.0) <= (double)(f * f))) continue;
            if (!air_or_leaves(mat_at(t->g, x + i, y, z + j))) continue;
            set_block(t->g, x + i, y, z + j, s);
        }
}

static void bt_limb(BigTree *t, int x0, int y0, int z0, int x1, int y1, int z1) {
    int dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    int n = bt_greatest(dx, dy, dz);
    if (n == 0) return; /* never reached by vanilla callers (would divide by zero) */
    float fx = (float)dx / (float)n, fy = (float)dy / (float)n, fz = (float)dz / (float)n;
    BState log = block_by_id(ID_LOG)->default_state;
    for (int i = 0; i <= n; i++) {
        int px = bt_step(x0, i, fx), py = bt_step(y0, i, fy), pz = bt_step(z0, i, fz);
        int ax = abs(px - x0), az = abs(pz - z0), m = ax > az ? ax : az, axis = 1;
        if (m > 0) {
            if (ax == m) axis = 0;
            else if (az == m) axis = 2;
        }
        set_block(t->g, px, py, pz, with_named(log, "axis", axis));
    }
}

static int gen_big_tree(Gen *g, int x, int y, int z) {
    BigTree t;
    memset(&t, 0, sizeof t);
    t.g = g;
    t.bx = x; t.by = y; t.bz = z;
    t.height_attenuation = 0.618; t.branch_slope = 0.381; t.scale_width = 1.0; t.leaf_density = 1.0;
    t.height_limit_limit = 12; t.leaf_distance_limit = 4;
    jr_seed(&t.rand, jr_next_long(g->r));
    if (t.height_limit == 0) t.height_limit = 5 + jr_next_int_n(&t.rand, t.height_limit_limit);
    /* validTreeLocation */
    int below = id_at(g, x, y - 1, z);
    if (below != ID_DIRT && below != ID_GRASS && below != ID_FARMLAND) return 0;
    int n = bt_check_line(&t, x, y, z, x, y + t.height_limit - 1, z);
    if (n != -1) {
        if (n < 6) return 0;
        t.height_limit = n;
    }
    bt_leaf_node_list(&t);
    BState leaves = with_named(block_by_id(ID_LEAVES)->default_state, "check_decay", 0);
    for (int i = 0; i < t.nfol; i++)
        for (int k = 0; k < t.leaf_distance_limit; k++)
            bt_cross_section(&t, t.fol[i].x, t.fol[i].y + k, t.fol[i].z, bt_leaf_size(&t, k), leaves);
    bt_limb(&t, x, y, z, x, y + t.height, z); /* trunkSize == 1 */
    for (int i = 0; i < t.nfol; i++) {
        Foliage *f = &t.fol[i];
        if ((x == f->x && f->base == f->y && z == f->z) || !((double)(f->base - y) >= (double)t.height_limit * 0.2)) continue;
        bt_limb(&t, x, f->base, z, f->x, f->y, f->z);
    }
    free(t.fol);
    return 1;
}

/* ------------------------------------------------------------------ WorldGenBirchTree */
static int gen_birch(Gen *g, int x, int y, int z, int extra) {
    JRandom *r = g->r;
    BState wood = log_state(2), leaves = leaves_state(2);
    int h = jr_next_int_n(r, 3) + 5;
    if (extra) h += jr_next_int_n(r, 7);
    if (y < 1 || y + h + 1 > 256) return 0;
    if (!check_space_simple(g, x, y, z, h)) return 0;
    int below = id_at(g, x, y - 1, z);
    if ((below != ID_GRASS && below != ID_DIRT && below != ID_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(g, x, y - 1, z);
    for (int j = y - 3 + h; j <= y + h; j++) {
        int dy = j - (y + h), rad = 1 - dy / 2;
        for (int l = x - rad; l <= x + rad; l++) {
            int dx = l - x;
            for (int m = z - rad; m <= z + rad; m++) {
                int dz = m - z;
                if (abs(dx) == rad && abs(dz) == rad && (jr_next_int_n(r, 2) == 0 || dy == 0)) continue;
                if (!air_or_leaves(mat_at(g, l, j, m))) continue;
                set_block(g, l, j, m, leaves);
            }
        }
    }
    for (int i = 0; i < h; i++)
        if (air_or_leaves(mat_at(g, x, y + i, z))) set_block(g, x, y + i, z, wood);
    return 1;
}

/* ------------------------------------------------------------------ WorldGenTaiga2 */
static int gen_taiga2(Gen *g, int x, int y, int z) {
    JRandom *r = g->r;
    BState trunk = log_state(1), leaf = leaves_state(1);
    int h = jr_next_int_n(r, 4) + 6;
    int bare = 1 + jr_next_int_n(r, 2);
    int leafy = h - bare;
    int max_rad = 2 + jr_next_int_n(r, 2);
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int j = y; j <= y + 1 + h && ok; j++) {
        int k = j - y < bare ? 0 : max_rad;
        for (int l = x - k; l <= x + k && ok; l++)
            for (int m = z - k; m <= z + k && ok; m++) {
                if (j >= 0 && j < 256) { if (!air_or_leaves(mat_at(g, l, j, m))) ok = 0; }
                else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = id_at(g, x, y - 1, z);
    if ((below != ID_GRASS && below != ID_DIRT && below != ID_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(g, x, y - 1, z);
    int rad = jr_next_int_n(r, 2), lim = 1, next = 0;
    for (int n = 0; n <= leafy; n++) {
        int j = y + h - n;
        for (int l = x - rad; l <= x + rad; l++) {
            int dx = l - x;
            for (int m = z - rad; m <= z + rad; m++) {
                int dz = m - z;
                if ((abs(dx) == rad && abs(dz) == rad && rad > 0) || full_block_at(g, l, j, m)) continue;
                set_block(g, l, j, m, leaf);
            }
        }
        if (rad >= lim) {
            rad = next;
            next = 1;
            if (++lim > max_rad) lim = max_rad;
            continue;
        }
        rad++;
    }
    int cut = jr_next_int_n(r, 3);
    for (int i = 0; i < h - cut; i++)
        if (air_or_leaves(mat_at(g, x, y + i, z))) set_block(g, x, y + i, z, trunk);
    return 1;
}

/* ------------------------------------------------------------------ WorldGenHugeTrees */
typedef struct { int base_height, extra_height; BState wood, leaves; } HugeTree;

static int ht_height(HugeTree *t, JRandom *r) {
    int n = jr_next_int_n(r, 3) + t->base_height;
    if (t->extra_height > 1) n += jr_next_int_n(r, t->extra_height);
    return n;
}

static int ht_ensure_growable(Gen *g, int x, int y, int z, int h) {
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = 0; i <= 1 + h; i++) {
        int k = 2;
        if (i == 0) k = 1;
        else if (i >= 1 + h - 2) k = 2;
        for (int j = -k; j <= k && ok; j++)
            for (int l = -k; l <= k && ok; l++)
                if (!(y + i >= 0 && y + i < 256 && can_grow_into_at(g, x + j, y + i, z + l))) ok = 0;
    }
    if (!ok) return 0;
    int below = id_at(g, x, y - 1, z);
    if ((below != ID_GRASS && below != ID_DIRT) || y < 2) return 0;
    set_dirt_at(g, x, y - 1, z);
    set_dirt_at(g, x + 1, y - 1, z);
    set_dirt_at(g, x, y - 1, z + 1);
    set_dirt_at(g, x + 1, y - 1, z + 1);
    return 1;
}

static void ht_leaves_strict(Gen *g, HugeTree *t, int x, int y, int z, int n) {
    int n2 = n * n;
    for (int i = -n; i <= n + 1; i++)
        for (int j = -n; j <= n + 1; j++) {
            int i1 = i - 1, j1 = j - 1;
            if (i * i + j * j > n2 && i1 * i1 + j1 * j1 > n2 && i * i + j1 * j1 > n2 && i1 * i1 + j * j > n2) continue;
            if (!air_or_leaves(mat_at(g, x + i, y, z + j))) continue;
            set_block(g, x + i, y, z + j, t->leaves);
        }
}

static void ht_leaves(Gen *g, HugeTree *t, int x, int y, int z, int n) {
    int n2 = n * n;
    for (int i = -n; i <= n; i++)
        for (int j = -n; j <= n; j++) {
            if (i * i + j * j > n2) continue;
            if (!air_or_leaves(mat_at(g, x + i, y, z + j))) continue;
            set_block(g, x + i, y, z + j, t->leaves);
        }
}

static int gen_mega_pine(Gen *g, int x, int y, int z, int use_base_height) {
    JRandom *r = g->r;
    HugeTree t = {13, 15, log_state(1), leaves_state(1)};
    int h = ht_height(&t, r);
    if (!ht_ensure_growable(g, x, y, z, h)) return 0;
    /* createCrown(x, z, y + h, 0) */
    int top = y + h;
    int depth = jr_next_int_n(r, 5) + (use_base_height ? t.base_height : 3);
    int prev = 0;
    for (int i = top - depth; i <= top; i++) {
        int d = top - i;
        int rad = floor_f((float)d / (float)depth * 3.5f);
        ht_leaves_strict(g, &t, x, i, z, rad + ((d > 0 && rad == prev && (i & 1) == 0) ? 1 : 0));
        prev = rad;
    }
    for (int i = 0; i < h; i++) {
        if (air_or_leaves(mat_at(g, x, y + i, z))) set_block(g, x, y + i, z, t.wood);
        if (i >= h - 1) continue;
        if (air_or_leaves(mat_at(g, x + 1, y + i, z))) set_block(g, x + 1, y + i, z, t.wood);
        if (air_or_leaves(mat_at(g, x + 1, y + i, z + 1))) set_block(g, x + 1, y + i, z + 1, t.wood);
        if (air_or_leaves(mat_at(g, x, y + i, z + 1))) set_block(g, x, y + i, z + 1, t.wood);
    }
    return 1;
}

static void mj_place_vine(Gen *g, int x, int y, int z, Facing side) {
    if (jr_next_int_n(g->r, 3) > 0 && world_is_air(g->w, x, y, z)) set_block(g, x, y, z, vine_state(side));
}

static int gen_mega_jungle(Gen *g, int x, int y, int z, int variant, int base, int extra) {
    JRandom *r = g->r;
    HugeTree t = {base, extra, log_state(variant), leaves_state(variant)};
    int h = ht_height(&t, r);
    if (!ht_ensure_growable(g, x, y, z, h)) return 0;
    for (int i = -2; i <= 0; i++) ht_leaves_strict(g, &t, x, y + h + i, z, 2 + 1 - i);
    for (int i = y + h - 2 - jr_next_int_n(r, 4); i > y + h / 2; i -= 2 + jr_next_int_n(r, 4)) {
        float f = jr_next_float(r) * ((float)M_PI * 2.0f);
        int bx = x + (int)(0.5f + mh_cos(f) * 4.0f), bz = z + (int)(0.5f + mh_sin(f) * 4.0f);
        for (int k = 0; k < 5; k++) {
            bx = x + (int)(1.5f + mh_cos(f) * (float)k);
            bz = z + (int)(1.5f + mh_sin(f) * (float)k);
            set_block(g, bx, i - 3 + k / 2, bz, t.wood);
        }
        int n2 = 1 + jr_next_int_n(r, 2);
        for (int j = i - n2; j <= i; j++) ht_leaves(g, &t, bx, j, bz, 1 - (j - i));
    }
    for (int i = 0; i < h; i++) {
        int yy = y + i;
        if (can_grow_into_at(g, x, yy, z)) {
            set_block(g, x, yy, z, t.wood);
            if (i > 0) { mj_place_vine(g, x - 1, yy, z, FACE_EAST); mj_place_vine(g, x, yy, z - 1, FACE_SOUTH); }
        }
        if (i >= h - 1) continue;
        if (can_grow_into_at(g, x + 1, yy, z)) {
            set_block(g, x + 1, yy, z, t.wood);
            if (i > 0) { mj_place_vine(g, x + 2, yy, z, FACE_WEST); mj_place_vine(g, x + 1, yy, z - 1, FACE_SOUTH); }
        }
        if (can_grow_into_at(g, x + 1, yy, z + 1)) {
            set_block(g, x + 1, yy, z + 1, t.wood);
            if (i > 0) { mj_place_vine(g, x + 2, yy, z + 1, FACE_WEST); mj_place_vine(g, x + 1, yy, z + 2, FACE_NORTH); }
        }
        if (!can_grow_into_at(g, x, yy, z + 1)) continue;
        set_block(g, x, yy, z + 1, t.wood);
        if (i <= 0) continue;
        mj_place_vine(g, x - 1, yy, z + 1, FACE_EAST);
        mj_place_vine(g, x, yy, z + 2, FACE_NORTH);
    }
    return 1;
}

/* ------------------------------------------------------------------ WorldGenSavannaTree */
static void sv_leaf(Gen *g, int x, int y, int z, BState leaf) {
    if (air_or_leaves(mat_at(g, x, y, z))) set_block(g, x, y, z, leaf);
}

static int gen_savanna(Gen *g, int x, int y, int z) {
    JRandom *r = g->r;
    BState trunk = log_state(4), leaf = leaves_state(4);
    int a = jr_next_int_n(r, 3);
    int h = a + jr_next_int_n(r, 3) + 5;
    if (y < 1 || y + h + 1 > 256) return 0;
    if (!check_space_simple(g, x, y, z, h)) return 0;
    int below = id_at(g, x, y - 1, z);
    if ((below != ID_GRASS && below != ID_DIRT) || y >= 256 - h - 1) return 0;
    set_dirt_at(g, x, y - 1, z);
    Facing dir = PLANE_H[jr_next_int_n(r, 4)];
    int bend = h - jr_next_int_n(r, 4) - 1;
    int lean = 3 - jr_next_int_n(r, 3);
    int cx = x, cz = z, top = 0;
    for (int i = 0; i < h; i++) {
        int yy = y + i;
        if (i >= bend && lean > 0) { cx += FACE_DX[dir]; cz += FACE_DZ[dir]; lean--; }
        if (!air_or_leaves(mat_at(g, cx, yy, cz))) continue;
        set_block(g, cx, yy, cz, trunk);
        top = yy;
    }
    for (int i = -3; i <= 3; i++)
        for (int j = -3; j <= 3; j++)
            if (!(abs(i) == 3 && abs(j) == 3)) sv_leaf(g, cx + i, top, cz + j, leaf);
    for (int i = -1; i <= 1; i++)
        for (int j = -1; j <= 1; j++) sv_leaf(g, cx + i, top + 1, cz + j, leaf);
    sv_leaf(g, cx + 2, top + 1, cz, leaf);
    sv_leaf(g, cx - 2, top + 1, cz, leaf);
    sv_leaf(g, cx, top + 1, cz + 2, leaf);
    sv_leaf(g, cx, top + 1, cz - 2, leaf);
    cx = x; cz = z;
    Facing dir2 = PLANE_H[jr_next_int_n(r, 4)];
    if (dir2 != dir) {
        int start = bend - jr_next_int_n(r, 2) - 1;
        int len = 1 + jr_next_int_n(r, 3);
        top = 0;
        for (int i = start; i < h && len > 0; i++, len--) {
            if (i < 1) continue;
            int yy = y + i;
            cx += FACE_DX[dir2];
            cz += FACE_DZ[dir2];
            if (!air_or_leaves(mat_at(g, cx, yy, cz))) continue;
            set_block(g, cx, yy, cz, trunk);
            top = yy;
        }
        if (top > 0) {
            for (int i = -2; i <= 2; i++)
                for (int j = -2; j <= 2; j++)
                    if (!(abs(i) == 2 && abs(j) == 2)) sv_leaf(g, cx + i, top, cz + j, leaf);
            for (int i = -1; i <= 1; i++)
                for (int j = -1; j <= 1; j++) sv_leaf(g, cx + i, top + 1, cz + j, leaf);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ WorldGenCanopyTree */
static void cp_log(Gen *g, int x, int y, int z, BState log) {
    if (can_grow_into_at(g, x, y, z)) set_block(g, x, y, z, log);
}
static void cp_leaf(Gen *g, int x, int y, int z, BState leaf) {
    if (mat_at(g, x, y, z) == &MAT_AIR) set_block(g, x, y, z, leaf);
}

static int gen_canopy(Gen *g, int x, int y, int z) {
    JRandom *r = g->r;
    BState log = log_state(5), leaf = leaves_state(5);
    int a = jr_next_int_n(r, 3);
    int h = a + jr_next_int_n(r, 2) + 6;
    if (y < 1 || y + h + 1 >= 256) return 0;
    int below = id_at(g, x, y - 1, z);
    if (below != ID_GRASS && below != ID_DIRT) return 0;
    /* placeTreeOfHeight */
    for (int i = 0; i <= h + 1; i++) {
        int k = 1;
        if (i == 0) k = 0;
        if (i >= h - 1) k = 2;
        for (int j = -k; j <= k; j++)
            for (int l = -k; l <= k; l++)
                if (!can_grow_into_at(g, x + j, y + i, z + l)) return 0;
    }
    set_dirt_at(g, x, y - 1, z);
    set_dirt_at(g, x + 1, y - 1, z);
    set_dirt_at(g, x, y - 1, z + 1);
    set_dirt_at(g, x + 1, y - 1, z + 1);
    Facing dir = PLANE_H[jr_next_int_n(r, 4)];
    int bend = h - jr_next_int_n(r, 4);
    int lean = 2 - jr_next_int_n(r, 3);
    int cx = x, cz = z, top = y + h - 1;
    for (int i = 0; i < h; i++) {
        if (i >= bend && lean > 0) { cx += FACE_DX[dir]; cz += FACE_DZ[dir]; lean--; }
        int yy = y + i;
        if (!air_or_leaves(mat_at(g, cx, yy, cz))) continue;
        cp_log(g, cx, yy, cz, log);
        cp_log(g, cx + 1, yy, cz, log);
        cp_log(g, cx, yy, cz + 1, log);
        cp_log(g, cx + 1, yy, cz + 1, log);
    }
    for (int i = -2; i <= 0; i++)
        for (int j = -2; j <= 0; j++) {
            int dy = -1;
            cp_leaf(g, cx + i, top + dy, cz + j, leaf);
            cp_leaf(g, 1 + cx - i, top + dy, cz + j, leaf);
            cp_leaf(g, cx + i, top + dy, 1 + cz - j, leaf);
            cp_leaf(g, 1 + cx - i, top + dy, 1 + cz - j, leaf);
            if ((i <= -2 && j <= -1) || (i == -1 && j == -2)) continue;
            dy = 1;
            cp_leaf(g, cx + i, top + dy, cz + j, leaf);
            cp_leaf(g, 1 + cx - i, top + dy, cz + j, leaf);
            cp_leaf(g, cx + i, top + dy, 1 + cz - j, leaf);
            cp_leaf(g, 1 + cx - i, top + dy, 1 + cz - j, leaf);
        }
    if (jr_next_bool(r)) {
        cp_leaf(g, cx, top + 2, cz, leaf);
        cp_leaf(g, cx + 1, top + 2, cz, leaf);
        cp_leaf(g, cx + 1, top + 2, cz + 1, leaf);
        cp_leaf(g, cx, top + 2, cz + 1, leaf);
    }
    for (int i = -3; i <= 4; i++)
        for (int j = -3; j <= 4; j++) {
            if ((i == -3 && j == -3) || (i == -3 && j == 4) || (i == 4 && j == -3) || (i == 4 && j == 4) ||
                (abs(i) >= 3 && abs(j) >= 3)) continue;
            cp_leaf(g, cx + i, top, cz + j, leaf);
        }
    for (int i = -1; i <= 2; i++)
        for (int j = -1; j <= 2; j++) {
            if ((i >= 0 && i <= 1 && j >= 0 && j <= 1) || jr_next_int_n(r, 3) > 0) continue;
            int len = jr_next_int_n(r, 3) + 2;
            for (int k = 0; k < len; k++) cp_log(g, x + i, top - k - 1, z + j, log);
            for (int k = -1; k <= 1; k++)
                for (int l = -1; l <= 1; l++) cp_leaf(g, cx + i + k, top, cz + j + l, leaf);
            for (int k = -2; k <= 2; k++)
                for (int l = -2; l <= 2; l++)
                    if (!(abs(k) == 2 && abs(l) == 2)) cp_leaf(g, cx + i + k, top - 1, cz + j + l, leaf);
        }
    return 1;
}

/* ------------------------------------------------------------------ WorldGenBigMushroom */
/* BlockHugeMushroom.EnumType ordinal indices */
enum { HM_NORTH_WEST, HM_NORTH, HM_NORTH_EAST, HM_WEST, HM_CENTER, HM_EAST, HM_SOUTH_WEST, HM_SOUTH, HM_SOUTH_EAST,
       HM_STEM, HM_ALL_INSIDE, HM_ALL_OUTSIDE, HM_ALL_STEM };
static const int HM_BY_META[16] = {HM_ALL_INSIDE, HM_NORTH_WEST, HM_NORTH, HM_NORTH_EAST, HM_WEST, HM_CENTER, HM_EAST,
                                   HM_SOUTH_WEST, HM_SOUTH, HM_SOUTH_EAST, HM_STEM, HM_ALL_INSIDE, HM_ALL_INSIDE,
                                   HM_ALL_INSIDE, HM_ALL_OUTSIDE, HM_ALL_STEM};

static int gen_big_mushroom(Gen *g, int x, int y, int z, int type) {
    JRandom *r = g->r;
    int red;
    if (type < 0) red = !jr_next_bool(r);
    else red = type == 1;
    const Block *blk = block_by_id(red ? 100 : 99);
    int h = jr_next_int_n(r, 3) + 4;
    if (jr_next_int_n(r, 12) == 0) h *= 2;
    int ok = 1;
    if (y < 1 || y + h + 1 >= 256) return 0;
    for (int j = y; j <= y + 1 + h; j++) {
        int k = 3;
        if (j <= y + 3) k = 0;
        for (int l = x - k; l <= x + k && ok; l++)
            for (int m = z - k; m <= z + k && ok; m++) {
                if (j >= 0 && j < 256) { if (!air_or_leaves(mat_at(g, l, j, m))) ok = 0; }
                else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = id_at(g, x, y - 1, z);
    if (below != ID_DIRT && below != ID_GRASS && below != ID_MYCELIUM) return 0;
    int start = y + h;
    if (red) start = y + h - 3;
    for (int j = start; j <= y + h; j++) {
        int rad = 1;
        if (j < y + h) rad++;
        if (!red) rad = 3;
        int x0 = x - rad, x1 = x + rad, z0 = z - rad, z1 = z + rad;
        for (int l = x0; l <= x1; l++)
            for (int m = z0; m <= z1; m++) {
                int meta = 5;
                if (l == x0) meta--;
                else if (l == x1) meta++;
                if (m == z0) meta -= 3;
                else if (m == z1) meta += 3;
                int v = HM_BY_META[meta];
                if (!red || j < y + h) {
                    if ((l == x0 || l == x1) && (m == z0 || m == z1)) continue;
                    if (l == x - (rad - 1) && m == z0) v = HM_NORTH_WEST;
                    if (l == x0 && m == z - (rad - 1)) v = HM_NORTH_WEST;
                    if (l == x + (rad - 1) && m == z0) v = HM_NORTH_EAST;
                    if (l == x1 && m == z - (rad - 1)) v = HM_NORTH_EAST;
                    if (l == x - (rad - 1) && m == z1) v = HM_SOUTH_WEST;
                    if (l == x0 && m == z + (rad - 1)) v = HM_SOUTH_WEST;
                    if (l == x + (rad - 1) && m == z1) v = HM_SOUTH_EAST;
                    if (l == x1 && m == z + (rad - 1)) v = HM_SOUTH_EAST;
                }
                if (v == HM_CENTER && j < y + h) v = HM_ALL_INSIDE;
                if ((y < y + h - 1 && v == HM_ALL_INSIDE) || full_block_at(g, l, j, m)) continue;
                set_block(g, l, j, m, with_named(blk->default_state, "variant", v));
            }
    }
    for (int i = 0; i < h; i++)
        if (!full_block_at(g, x, y + i, z)) set_block(g, x, y + i, z, with_named(blk->default_state, "variant", HM_STEM));
    return 1;
}

/* ------------------------------------------------------------------ entry point */
int treegen_generate(World *w, JRandom *rand, int x, int y, int z, int kind, int wood_variant, int notify, int param1, int param2) {
    Gen g = {w, rand, notify ? 3 : 2};
    switch (kind) {
    case TREEGEN_OAK: return gen_trees(&g, x, y, z, param1 > 0 ? param1 : 4, wood_variant, param2);
    case TREEGEN_BIG_OAK: return gen_big_tree(&g, x, y, z);
    case TREEGEN_BIRCH: return gen_birch(&g, x, y, z, param1);
    case TREEGEN_SPRUCE: return gen_taiga2(&g, x, y, z);
    case TREEGEN_MEGA_PINE: return gen_mega_pine(&g, x, y, z, param1);
    case TREEGEN_MEGA_JUNGLE: return gen_mega_jungle(&g, x, y, z, wood_variant, param1, param2);
    case TREEGEN_SAVANNA: return gen_savanna(&g, x, y, z);
    case TREEGEN_CANOPY: return gen_canopy(&g, x, y, z);
    case TREEGEN_HUGE_MUSHROOM: return gen_big_mushroom(&g, x, y, z, wood_variant);
    }
    return 0;
}
