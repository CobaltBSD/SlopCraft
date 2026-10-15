/* gen_layer.c - GenLayer biome stack (GenLayer.initializeAllBiomeGenerators and every GenLayer* class) of
 * Minecraft 1.12.2. The object graph (including the never-seeded river zoom pair feeding GenLayerHills) is
 * reproduced exactly; IntCache is replaced by a bump arena that is reset at each top-level request. */
#include "gen_biome.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

typedef enum {
    L_ISLAND, L_ZOOM, L_FUZZY_ZOOM, L_ADD_ISLAND, L_REMOVE_OCEAN, L_ADD_SNOW, L_EDGE_COOL_WARM, L_EDGE_HEAT_ICE,
    L_EDGE_SPECIAL, L_ADD_MUSHROOM, L_DEEP_OCEAN, L_RIVER_INIT, L_BIOME, L_BIOME_EDGE, L_HILLS, L_RIVER, L_SMOOTH,
    L_RARE, L_SHORE, L_RIVER_MIX, L_VORONOI
} LayerType;

typedef struct Layer {
    LayerType type;
    int64_t base_seed, world_seed, chunk_seed;
    struct Layer *parent, *parent2; /* parent2: GenLayerHills.riverLayer / GenLayerRiverMix.riverPatternGeneratorChain */
} Layer;

#define MAX_LAYERS 64

typedef struct ArenaBlock { struct ArenaBlock *next; size_t cap, used; int data[]; } ArenaBlock;

struct LayerStack {
    Layer nodes[MAX_LAYERS];
    int count;
    Layer *gen_biomes, *index_layer;
    int world_type, fixed_biome;
    ArenaBlock *arena;
    /* BiomeCache */
    struct { int valid, cx, cz; uint8_t b[256]; } cache[1024];
};

static const int64_t LCG_M = 6364136223846793005LL;
static const int64_t LCG_A = 1442695040888963407LL;
static inline int64_t lcg(int64_t s) { return jl_mul(s, jl_add(jl_mul(s, LCG_M), LCG_A)); }

static Layer *new_layer(LayerStack *s, LayerType t, int64_t seed, Layer *parent) {
    if (s->count >= MAX_LAYERS) fatal("gen_layer: too many layers");
    Layer *l = &s->nodes[s->count++];
    memset(l, 0, sizeof *l);
    l->type = t;
    l->parent = parent;
    int64_t b = seed;
    b = lcg(b); b = jl_add(b, seed);
    b = lcg(b); b = jl_add(b, seed);
    b = lcg(b); b = jl_add(b, seed);
    l->base_seed = b;
    return l;
}

static void init_world_seed(Layer *l, int64_t seed) {
    if (l->type == L_RIVER_MIX) {
        init_world_seed(l->parent, seed);
        init_world_seed(l->parent2, seed);
    }
    l->world_seed = seed;
    if (l->parent && l->type != L_RIVER_MIX) init_world_seed(l->parent, seed);
    int64_t w = l->world_seed;
    w = lcg(w); w = jl_add(w, l->base_seed);
    w = lcg(w); w = jl_add(w, l->base_seed);
    w = lcg(w); w = jl_add(w, l->base_seed);
    l->world_seed = w;
}

static inline void init_chunk_seed(Layer *l, int64_t x, int64_t z) {
    int64_t c = l->world_seed;
    c = lcg(c); c = jl_add(c, x);
    c = lcg(c); c = jl_add(c, z);
    c = lcg(c); c = jl_add(c, x);
    c = lcg(c); c = jl_add(c, z);
    l->chunk_seed = c;
}

static inline int next_int(Layer *l, int n) {
    int r = (int)((l->chunk_seed >> 24) % (int64_t)n);
    if (r < 0) r += n;
    l->chunk_seed = lcg(l->chunk_seed);
    l->chunk_seed = jl_add(l->chunk_seed, l->world_seed);
    return r;
}

/* ------------------------------------------------------------------ arena (IntCache) */
static int *arena_get(LayerStack *s, int n) {
    size_t need = (size_t)(n > 0 ? n : 1);
    ArenaBlock *b = s->arena;
    if (!b || b->cap - b->used < need) {
        size_t cap = need > 65536 ? need : 65536;
        ArenaBlock *nb = xmalloc(sizeof *nb + cap * sizeof(int));
        nb->cap = cap;
        nb->used = 0;
        nb->next = b;
        s->arena = nb;
        b = nb;
    }
    int *p = b->data + b->used;
    b->used += need;
    return p;
}

static void arena_reset(LayerStack *s) {
    ArenaBlock *b = s->arena;
    if (!b) return;
    ArenaBlock *n = b->next;
    b->next = NULL;
    b->used = 0;
    while (n) { ArenaBlock *t = n->next; free(n); n = t; }
}

/* ------------------------------------------------------------------ helpers */
static int get_biome_or_null(int id) { return biome_valid(id); }

static int select_mode_or_random(Layer *l, int a, int b, int c, int d) {
    if (b == c && c == d) return b;
    if (a == b && a == c) return a;
    if (a == b && a == d) return a;
    if (a == c && a == d) return a;
    if (a == b && c != d) return a;
    if (a == c && b != d) return a;
    if (a == d && b != c) return a;
    if (b == c && a != d) return b;
    if (b == d && a != c) return b;
    if (c == d && a != b) return c;
    int arr[4] = {a, b, c, d};
    return arr[next_int(l, 4)];
}

static int *get_ints(LayerStack *s, Layer *l, int x, int z, int w, int h);

static int *layer_island(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            out[j + i * w] = next_int(l, 10) == 0 ? 1 : 0;
        }
    if (x > -w && x <= 0 && z > -h && z <= 0) out[-x + -z * w] = 1;
    return out;
}

static int *layer_zoom(LayerStack *s, Layer *l, int x, int z, int w, int h, int fuzzy) {
    int px = x >> 1, pz = z >> 1;
    int pw = (w >> 1) + 2, ph = (h >> 1) + 2;
    int *in = get_ints(s, l->parent, px, pz, pw, ph);
    int tw = (pw - 1) << 1, th = (ph - 1) << 1;
    int *tmp = arena_get(s, tw * th);
    for (int i = 0; i < ph - 1; i++) {
        int idx = (i << 1) * tw;
        int a = in[0 + (i + 0) * pw];
        int b = in[0 + (i + 1) * pw];
        for (int j = 0; j < pw - 1; j++) {
            init_chunk_seed(l, ji_shl(j + px, 1), ji_shl(i + pz, 1));
            int c = in[j + 1 + (i + 0) * pw];
            int d = in[j + 1 + (i + 1) * pw];
            tmp[idx] = a;
            {
                int arr2[2] = {a, b};
                tmp[idx++ + tw] = arr2[next_int(l, 2)];
            }
            {
                int arr2[2] = {a, c};
                tmp[idx] = arr2[next_int(l, 2)];
            }
            if (fuzzy) {
                int arr4[4] = {a, c, b, d};
                tmp[idx++ + tw] = arr4[next_int(l, 4)];
            } else {
                tmp[idx++ + tw] = select_mode_or_random(l, a, c, b, d);
            }
            a = c;
            b = d;
        }
    }
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++) memcpy(out + i * w, tmp + (i + (z & 1)) * tw + (x & 1), sizeof(int) * (size_t)w);
    return out;
}

static int *layer_add_island(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int a = in[j + 0 + (i + 0) * pw];
            int b = in[j + 2 + (i + 0) * pw];
            int c = in[j + 0 + (i + 2) * pw];
            int d = in[j + 2 + (i + 2) * pw];
            int k = in[j + 1 + (i + 1) * pw];
            init_chunk_seed(l, x + j, z + i);
            if (k == 0 && (a != 0 || b != 0 || c != 0 || d != 0)) {
                int n = 1, v = 1;
                if (a != 0 && next_int(l, n++) == 0) v = a;
                if (b != 0 && next_int(l, n++) == 0) v = b;
                if (c != 0 && next_int(l, n++) == 0) v = c;
                if (d != 0 && next_int(l, n++) == 0) v = d;
                if (next_int(l, 3) == 0) out[j + i * w] = v;
                else if (v == 4) out[j + i * w] = 4;
                else out[j + i * w] = 0;
            } else if (k > 0 && (a == 0 || b == 0 || c == 0 || d == 0)) {
                if (next_int(l, 5) == 0) out[j + i * w] = k == 4 ? 4 : 0;
                else out[j + i * w] = k;
            } else {
                out[j + i * w] = k;
            }
        }
    return out;
}

static int *layer_remove_ocean(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int n = in[j + 1 + (i + 1 - 1) * pw];
            int e = in[j + 1 + 1 + (i + 1) * pw];
            int wv = in[j + 1 - 1 + (i + 1) * pw];
            int sv = in[j + 1 + (i + 1 + 1) * pw];
            int k = in[j + 1 + (i + 1) * pw];
            out[j + i * w] = k;
            init_chunk_seed(l, x + j, z + i);
            if (k == 0 && n == 0 && e == 0 && wv == 0 && sv == 0 && next_int(l, 2) == 0) out[j + i * w] = 1;
        }
    return out;
}

static int *layer_add_snow(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int k = in[j + 1 + (i + 1) * pw];
            init_chunk_seed(l, x + j, z + i);
            if (k == 0) {
                out[j + i * w] = 0;
            } else {
                int r = next_int(l, 6);
                out[j + i * w] = r == 0 ? 4 : r <= 1 ? 3 : 1;
            }
        }
    return out;
}

static int *layer_edge_cool_warm(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + 1 + (i + 1) * pw];
            if (k == 1) {
                int a = in[j + 1 + (i + 1 - 1) * pw];
                int b = in[j + 1 + 1 + (i + 1) * pw];
                int c = in[j + 1 - 1 + (i + 1) * pw];
                int d = in[j + 1 + (i + 1 + 1) * pw];
                int cold = a == 3 || b == 3 || c == 3 || d == 3;
                int ice = a == 4 || b == 4 || c == 4 || d == 4;
                if (cold || ice) k = 2;
            }
            out[j + i * w] = k;
        }
    return out;
}

static int *layer_edge_heat_ice(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int k = in[j + 1 + (i + 1) * pw];
            if (k == 4) {
                int a = in[j + 1 + (i + 1 - 1) * pw];
                int b = in[j + 1 + 1 + (i + 1) * pw];
                int c = in[j + 1 - 1 + (i + 1) * pw];
                int d = in[j + 1 + (i + 1 + 1) * pw];
                int warm = a == 2 || b == 2 || c == 2 || d == 2;
                int hot = a == 1 || b == 1 || c == 1 || d == 1;
                if (hot || warm) k = 3;
            }
            out[j + i * w] = k;
        }
    return out;
}

static int *layer_edge_special(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int *in = get_ints(s, l->parent, x, z, w, h);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + i * w];
            if (k != 0 && next_int(l, 13) == 0) k |= ((1 + next_int(l, 15)) << 8) & 0xF00;
            out[j + i * w] = k;
        }
    return out;
}

static int *layer_add_mushroom(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int a = in[j + 0 + (i + 0) * pw];
            int b = in[j + 2 + (i + 0) * pw];
            int c = in[j + 0 + (i + 2) * pw];
            int d = in[j + 2 + (i + 2) * pw];
            int k = in[j + 1 + (i + 1) * pw];
            init_chunk_seed(l, x + j, z + i);
            out[j + i * w] = (k == 0 && a == 0 && b == 0 && c == 0 && d == 0 && next_int(l, 100) == 0) ? BIOME_MUSHROOM_ISLAND : k;
        }
    return out;
}

static int *layer_deep_ocean(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int a = in[j + 1 + (i + 1 - 1) * pw];
            int b = in[j + 1 + 1 + (i + 1) * pw];
            int c = in[j + 1 - 1 + (i + 1) * pw];
            int d = in[j + 1 + (i + 1 + 1) * pw];
            int k = in[j + 1 + (i + 1) * pw];
            int n = 0;
            if (a == 0) n++;
            if (b == 0) n++;
            if (c == 0) n++;
            if (d == 0) n++;
            out[j + i * w] = (k == 0 && n > 3) ? BIOME_DEEP_OCEAN : k;
        }
    return out;
}

static int *layer_river_init(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int *in = get_ints(s, l->parent, x, z, w, h);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            out[j + i * w] = in[j + i * w] > 0 ? next_int(l, 299999) + 2 : 0;
        }
    return out;
}

/* Forge's GenLayerBiome lists: for each BiomeManager.BiomeType, BiomeManager.getBiomes(type), and for DESERT then
 * GenLayerBiome's own desert 30, savanna 20, plains 10 - or, in a default_1_1 world, those cleared for six of 10 each */
typedef struct { int n, total, modded, id[80], weight[80]; } WeightedList;

static void weighted_list(LayerStack *s, int type, WeightedList *wl) {
    wl->n = 0;
    for (int i = 0; i < biome_manager_count(type) && wl->n < 72; i++) {
        wl->id[wl->n] = biome_manager_at(type, i, &wl->weight[wl->n]);
        wl->n++;
    }
    if (type == BMT_DESERT) {
        static const int D[3][2] = {{BIOME_DESERT, 30}, {BIOME_SAVANNA, 20}, {BIOME_PLAINS, 10}};
        static const int D11[6] = {BIOME_DESERT, BIOME_FOREST, BIOME_EXTREME_HILLS, BIOME_SWAMPLAND, BIOME_PLAINS, BIOME_TAIGA};
        if (s->world_type == 4) {
            wl->n = 0;
            for (int i = 0; i < 6; i++) { wl->id[wl->n] = D11[i]; wl->weight[wl->n++] = 10; }
        } else {
            for (int i = 0; i < 3; i++) { wl->id[wl->n] = D[i][0]; wl->weight[wl->n++] = D[i][1]; }
        }
    }
    wl->total = 0;
    for (int i = 0; i < wl->n; i++) wl->total += wl->weight[i];
    wl->modded = biome_manager_modded(type);
}

/* GenLayerBiome.getWeightedBiomeEntry: a list nobody changed draws nextInt(total / 10) * 10, which over Forge's
 * entries is exactly vanilla's array draw; a changed one nextInt(total). WeightedRandom.getRandomItem then walks
 * the list. */
static int weighted_biome(Layer *l, const WeightedList *wl) {
    if (wl->total <= 0) return BIOME_PLAINS;
    int weight = wl->modded ? next_int(l, wl->total) : next_int(l, wl->total / 10) * 10;
    for (int i = 0; i < wl->n; i++) {
        weight -= wl->weight[i];
        if (weight < 0) return wl->id[i];
    }
    return BIOME_PLAINS;
}

static int *layer_biome(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    static const int warm_default[6] = {BIOME_DESERT, BIOME_DESERT, BIOME_DESERT, BIOME_SAVANNA, BIOME_SAVANNA, BIOME_PLAINS};
    static const int warm_11[6] = {BIOME_DESERT, BIOME_FOREST, BIOME_EXTREME_HILLS, BIOME_SWAMPLAND, BIOME_PLAINS, BIOME_TAIGA};
    static const int medium[6] = {BIOME_FOREST, BIOME_ROOFED_FOREST, BIOME_EXTREME_HILLS, BIOME_PLAINS, BIOME_BIRCH_FOREST, BIOME_SWAMPLAND};
    static const int cold[4] = {BIOME_FOREST, BIOME_EXTREME_HILLS, BIOME_TAIGA, BIOME_PLAINS};
    static const int icy[4] = {BIOME_ICE_PLAINS, BIOME_ICE_PLAINS, BIOME_ICE_PLAINS, BIOME_COLD_TAIGA};
    const int *warm = s->world_type == 4 ? warm_11 : warm_default;
    int fixed = s->world_type == 4 ? -1 : s->fixed_biome;
    int *in = get_ints(s, l->parent, x, z, w, h);
    int *out = arena_get(s, w * h);
    /* a mod's addition to BiomeManager: Forge's weighted lists (identical draws for the lists it left alone) */
    int forge = 0;
    WeightedList wls[BMT_COUNT];
    for (int t = 0; t < BMT_COUNT; t++) forge |= biome_manager_modded(t);
    if (forge) for (int t = 0; t < BMT_COUNT; t++) weighted_list(s, t, &wls[t]);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + i * w];
            int special = (k & 0xF00) >> 8;
            k &= (int)0xFFFFF0FF;
            int *o = &out[j + i * w];
            if (fixed >= 0) { *o = fixed; continue; }
            if (biome_is_oceanic(k)) { *o = k; continue; }
            if (k == BIOME_MUSHROOM_ISLAND) { *o = k; continue; }
            if (k == 1) {
                if (special > 0) *o = next_int(l, 3) == 0 ? BIOME_MESA_CLEAR_ROCK : BIOME_MESA_ROCK;
                else *o = forge ? weighted_biome(l, &wls[BMT_DESERT]) : warm[next_int(l, 6)];
                continue;
            }
            if (k == 2) {
                if (special > 0) *o = BIOME_JUNGLE;
                else *o = forge ? weighted_biome(l, &wls[BMT_WARM]) : medium[next_int(l, 6)];
                continue;
            }
            if (k == 3) {
                if (special > 0) *o = BIOME_REDWOOD_TAIGA;
                else *o = forge ? weighted_biome(l, &wls[BMT_COOL]) : cold[next_int(l, 4)];
                continue;
            }
            *o = k == 4 ? (forge ? weighted_biome(l, &wls[BMT_ICY]) : icy[next_int(l, 4)]) : BIOME_MUSHROOM_ISLAND;
        }
    return out;
}

static int can_be_neighbors(int a, int b) {
    if (biome_equal_or_mesa_plateau(a, b)) return 1;
    if (get_biome_or_null(a) && get_biome_or_null(b)) {
        int ta = biome_temp_category(a), tb = biome_temp_category(b);
        return ta == tb || ta == TEMP_MEDIUM || tb == TEMP_MEDIUM;
    }
    return 0;
}

static int *layer_biome_edge(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + 1 + (i + 1) * pw];
            int n = in[j + 1 + (i + 1 - 1) * pw];
            int e = in[j + 1 + 1 + (i + 1) * pw];
            int wv = in[j + 1 - 1 + (i + 1) * pw];
            int sv = in[j + 1 + (i + 1 + 1) * pw];
            int *o = &out[j + i * w];
            /* replaceBiomeEdgeIfNecessary(EXTREME_HILLS -> EXTREME_HILLS_EDGE) */
            if (biome_equal_or_mesa_plateau(k, BIOME_EXTREME_HILLS)) {
                int t = BIOME_EXTREME_HILLS;
                *o = (!can_be_neighbors(n, t) || !can_be_neighbors(e, t) || !can_be_neighbors(wv, t) || !can_be_neighbors(sv, t))
                         ? BIOME_EXTREME_HILLS_EDGE : k;
                continue;
            }
            {
                static const int pairs[3][2] = {{BIOME_MESA_ROCK, BIOME_MESA}, {BIOME_MESA_CLEAR_ROCK, BIOME_MESA}, {BIOME_REDWOOD_TAIGA, BIOME_TAIGA}};
                int done = 0;
                for (int p = 0; p < 3; p++) {
                    int t = pairs[p][0];
                    if (k == t) {
                        *o = (!biome_equal_or_mesa_plateau(n, t) || !biome_equal_or_mesa_plateau(e, t) ||
                              !biome_equal_or_mesa_plateau(wv, t) || !biome_equal_or_mesa_plateau(sv, t)) ? pairs[p][1] : k;
                        done = 1;
                        break;
                    }
                }
                if (done) continue;
            }
            if (k == BIOME_DESERT) {
                if (n == BIOME_ICE_PLAINS || e == BIOME_ICE_PLAINS || wv == BIOME_ICE_PLAINS || sv == BIOME_ICE_PLAINS)
                    *o = BIOME_EXTREME_HILLS_WITH_TREES;
                else *o = k;
                continue;
            }
            if (k == BIOME_SWAMPLAND) {
                if (n == BIOME_DESERT || e == BIOME_DESERT || wv == BIOME_DESERT || sv == BIOME_DESERT ||
                    n == BIOME_COLD_TAIGA || e == BIOME_COLD_TAIGA || wv == BIOME_COLD_TAIGA || sv == BIOME_COLD_TAIGA ||
                    n == BIOME_ICE_PLAINS || e == BIOME_ICE_PLAINS || wv == BIOME_ICE_PLAINS || sv == BIOME_ICE_PLAINS) {
                    *o = BIOME_PLAINS;
                    continue;
                }
                if (n == BIOME_JUNGLE || sv == BIOME_JUNGLE || e == BIOME_JUNGLE || wv == BIOME_JUNGLE) {
                    *o = BIOME_JUNGLE_EDGE;
                    continue;
                }
                *o = k;
                continue;
            }
            *o = k;
        }
    return out;
}

static int biome_id_or_minus1(int id) { return biome_valid(id) ? id : -1; }
static int mutation_for(int id) { return biome_valid(id) ? gen_biomes[id].mutation : -1; }

static int *layer_hills(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *riv = get_ints(s, l->parent2, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + 1 + (i + 1) * pw];
            int r = riv[j + 1 + (i + 1) * pw];
            int rv = (int)((uint32_t)r - 2u); /* (r - 2) with Java overflow */
            int hills_flag = rv % 29 == 0;
            int is_mut = biome_valid(k) && gen_biomes[k].mutation_base >= 0;
            int *o = &out[j + i * w];
            if (k != 0 && r >= 2 && rv % 29 == 1 && !is_mut) {
                int m = mutation_for(k);
                *o = m < 0 ? k : m;
                continue;
            }
            if (next_int(l, 3) == 0 || hills_flag) {
                int b = biome_id_or_minus1(k);
                int hb = b;
                if (b == BIOME_DESERT) hb = BIOME_DESERT_HILLS;
                else if (b == BIOME_FOREST) hb = BIOME_FOREST_HILLS;
                else if (b == BIOME_BIRCH_FOREST) hb = BIOME_BIRCH_FOREST_HILLS;
                else if (b == BIOME_ROOFED_FOREST) hb = BIOME_PLAINS;
                else if (b == BIOME_TAIGA) hb = BIOME_TAIGA_HILLS;
                else if (b == BIOME_REDWOOD_TAIGA) hb = BIOME_REDWOOD_TAIGA_HILLS;
                else if (b == BIOME_COLD_TAIGA) hb = BIOME_COLD_TAIGA_HILLS;
                else if (b == BIOME_PLAINS) hb = next_int(l, 3) == 0 ? BIOME_FOREST_HILLS : BIOME_FOREST;
                else if (b == BIOME_ICE_PLAINS) hb = BIOME_ICE_MOUNTAINS;
                else if (b == BIOME_JUNGLE) hb = BIOME_JUNGLE_HILLS;
                else if (b == BIOME_OCEAN) hb = BIOME_DEEP_OCEAN;
                else if (b == BIOME_EXTREME_HILLS) hb = BIOME_EXTREME_HILLS_WITH_TREES;
                else if (b == BIOME_SAVANNA) hb = BIOME_SAVANNA_PLATEAU;
                else if (biome_equal_or_mesa_plateau(k, BIOME_MESA_ROCK)) hb = BIOME_MESA;
                else if (b == BIOME_DEEP_OCEAN && next_int(l, 3) == 0) hb = next_int(l, 2) == 0 ? BIOME_PLAINS : BIOME_FOREST;
                int n7 = hb;
                if (hills_flag && n7 != k) {
                    int m = mutation_for(hb);
                    n7 = m < 0 ? k : m;
                }
                if (n7 == k) {
                    *o = k;
                    continue;
                }
                int a = in[j + 1 + (i + 0) * pw];
                int bb = in[j + 2 + (i + 1) * pw];
                int c = in[j + 0 + (i + 1) * pw];
                int d = in[j + 1 + (i + 2) * pw];
                int cnt = 0;
                if (biome_equal_or_mesa_plateau(a, k)) cnt++;
                if (biome_equal_or_mesa_plateau(bb, k)) cnt++;
                if (biome_equal_or_mesa_plateau(c, k)) cnt++;
                if (biome_equal_or_mesa_plateau(d, k)) cnt++;
                *o = cnt >= 3 ? n7 : k;
                continue;
            }
            *o = k;
        }
    return out;
}

static inline int river_filter(int v) { return v >= 2 ? 2 + (v & 1) : v; }

static int *layer_river(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int a = river_filter(in[j + 0 + (i + 1) * pw]);
            int b = river_filter(in[j + 2 + (i + 1) * pw]);
            int c = river_filter(in[j + 1 + (i + 0) * pw]);
            int d = river_filter(in[j + 1 + (i + 2) * pw]);
            int k = river_filter(in[j + 1 + (i + 1) * pw]);
            out[j + i * w] = (k != a || k != c || k != b || k != d) ? BIOME_RIVER : -1;
        }
    return out;
}

static int *layer_smooth(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int a = in[j + 0 + (i + 1) * pw];
            int b = in[j + 2 + (i + 1) * pw];
            int c = in[j + 1 + (i + 0) * pw];
            int d = in[j + 1 + (i + 2) * pw];
            int k = in[j + 1 + (i + 1) * pw];
            if (a == b && c == d) {
                init_chunk_seed(l, x + j, z + i);
                k = next_int(l, 2) == 0 ? a : c;
            } else {
                if (a == b) k = a;
                if (c == d) k = c;
            }
            out[j + i * w] = k;
        }
    return out;
}

static int *layer_rare(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + 1 + (i + 1) * pw];
            if (next_int(l, 57) == 0 && k == BIOME_PLAINS) out[j + i * w] = BIOME_MUTATED_PLAINS;
            else out[j + i * w] = k;
        }
    return out;
}

/* getBiomeClass() == BiomeJungle.class: vanilla's jungles, not a mod's biome extending the class (isMesa below is an
 * instanceof, which one is) */
static int is_jungle_class(int id) { return biome_valid(id) && gen_biomes[id].cls == BC_JUNGLE && !gen_biomes[id].lua; }
static int jungle_compatible(int id) {
    if (is_jungle_class(id)) return 1;
    return id == BIOME_JUNGLE_EDGE || id == BIOME_JUNGLE || id == BIOME_JUNGLE_HILLS || id == BIOME_FOREST || id == BIOME_TAIGA ||
           biome_is_oceanic(id);
}
static int is_mesa(int id) { return biome_valid(id) && gen_biomes[id].cls == BC_MESA; }

static int *layer_shore(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int pw = w + 2;
    int *in = get_ints(s, l->parent, x - 1, z - 1, w + 2, h + 2);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            init_chunk_seed(l, x + j, z + i);
            int k = in[j + 1 + (i + 1) * pw];
            int n = in[j + 1 + (i + 1 - 1) * pw];
            int e = in[j + 1 + 1 + (i + 1) * pw];
            int wv = in[j + 1 - 1 + (i + 1) * pw];
            int sv = in[j + 1 + (i + 1 + 1) * pw];
            int *o = &out[j + i * w];
            if (k == BIOME_MUSHROOM_ISLAND) {
                *o = (n == BIOME_OCEAN || e == BIOME_OCEAN || wv == BIOME_OCEAN || sv == BIOME_OCEAN) ? BIOME_MUSHROOM_ISLAND_SHORE : k;
                continue;
            }
            if (is_jungle_class(k)) {
                if (!(jungle_compatible(n) && jungle_compatible(e) && jungle_compatible(wv) && jungle_compatible(sv))) *o = BIOME_JUNGLE_EDGE;
                else if (biome_is_oceanic(n) || biome_is_oceanic(e) || biome_is_oceanic(wv) || biome_is_oceanic(sv)) *o = BIOME_BEACH;
                else *o = k;
                continue;
            }
            if (k == BIOME_EXTREME_HILLS || k == BIOME_EXTREME_HILLS_WITH_TREES || k == BIOME_EXTREME_HILLS_EDGE) {
                if (biome_is_oceanic(k)) *o = k;
                else *o = (biome_is_oceanic(n) || biome_is_oceanic(e) || biome_is_oceanic(wv) || biome_is_oceanic(sv)) ? BIOME_STONE_BEACH : k;
                continue;
            }
            if (biome_valid(k) && gen_biomes[k].snow) {
                if (biome_is_oceanic(k)) *o = k;
                else *o = (biome_is_oceanic(n) || biome_is_oceanic(e) || biome_is_oceanic(wv) || biome_is_oceanic(sv)) ? BIOME_COLD_BEACH : k;
                continue;
            }
            if (k == BIOME_MESA || k == BIOME_MESA_ROCK) {
                if (biome_is_oceanic(n) || biome_is_oceanic(e) || biome_is_oceanic(wv) || biome_is_oceanic(sv)) *o = k;
                else if (!(is_mesa(n) && is_mesa(e) && is_mesa(wv) && is_mesa(sv))) *o = BIOME_DESERT;
                else *o = k;
                continue;
            }
            if (k != BIOME_OCEAN && k != BIOME_DEEP_OCEAN && k != BIOME_RIVER && k != BIOME_SWAMPLAND) {
                *o = (biome_is_oceanic(n) || biome_is_oceanic(e) || biome_is_oceanic(wv) || biome_is_oceanic(sv)) ? BIOME_BEACH : k;
                continue;
            }
            *o = k;
        }
    return out;
}

static int *layer_river_mix(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    int *bio = get_ints(s, l->parent, x, z, w, h);
    int *riv = get_ints(s, l->parent2, x, z, w, h);
    int *out = arena_get(s, w * h);
    for (int i = 0; i < w * h; i++) {
        if (bio[i] == BIOME_OCEAN || bio[i] == BIOME_DEEP_OCEAN) { out[i] = bio[i]; continue; }
        if (riv[i] == BIOME_RIVER) {
            if (bio[i] == BIOME_ICE_PLAINS) out[i] = BIOME_FROZEN_RIVER;
            else if (bio[i] == BIOME_MUSHROOM_ISLAND || bio[i] == BIOME_MUSHROOM_ISLAND_SHORE) out[i] = BIOME_MUSHROOM_ISLAND_SHORE;
            else out[i] = riv[i] & 255;
            continue;
        }
        out[i] = bio[i];
    }
    return out;
}

static int *layer_voronoi(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    x -= 2;
    z -= 2;
    int px = x >> 2, pz = z >> 2;
    int pw = (w >> 2) + 2, ph = (h >> 2) + 2;
    int *in = get_ints(s, l->parent, px, pz, pw, ph);
    int tw = (pw - 1) << 2, th = (ph - 1) << 2;
    int *tmp = arena_get(s, tw * th);
    for (int i = 0; i < ph - 1; i++) {
        int a = in[0 + (i + 0) * pw];
        int b = in[0 + (i + 1) * pw];
        for (int j = 0; j < pw - 1; j++) {
            init_chunk_seed(l, ji_shl(j + px, 2), ji_shl(i + pz, 2));
            double d2 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6;
            double d3 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6;
            init_chunk_seed(l, ji_shl(j + px + 1, 2), ji_shl(i + pz, 2));
            double d4 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6 + 4.0;
            double d5 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6;
            init_chunk_seed(l, ji_shl(j + px, 2), ji_shl(i + pz + 1, 2));
            double d6 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6;
            double d7 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6 + 4.0;
            init_chunk_seed(l, ji_shl(j + px + 1, 2), ji_shl(i + pz + 1, 2));
            double d8 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6 + 4.0;
            double d9 = ((double)next_int(l, 1024) / 1024.0 - 0.5) * 3.6 + 4.0;
            int c = in[j + 1 + (i + 0) * pw] & 255;
            int d = in[j + 1 + (i + 1) * pw] & 255;
            for (int jj = 0; jj < 4; jj++) {
                int idx = ((i << 2) + jj) * tw + (j << 2);
                for (int kk = 0; kk < 4; kk++) {
                    double e10 = ((double)jj - d3) * ((double)jj - d3) + ((double)kk - d2) * ((double)kk - d2);
                    double e11 = ((double)jj - d5) * ((double)jj - d5) + ((double)kk - d4) * ((double)kk - d4);
                    double e12 = ((double)jj - d7) * ((double)jj - d7) + ((double)kk - d6) * ((double)kk - d6);
                    double e13 = ((double)jj - d9) * ((double)jj - d9) + ((double)kk - d8) * ((double)kk - d8);
                    tmp[idx++] = (e10 < e11 && e10 < e12 && e10 < e13) ? a
                               : (e11 < e10 && e11 < e12 && e11 < e13) ? c
                               : (e12 < e10 && e12 < e11 && e12 < e13) ? b : d;
                }
            }
            a = c;
            b = d;
        }
    }
    int *out = arena_get(s, w * h);
    for (int i = 0; i < h; i++) memcpy(out + i * w, tmp + (i + (z & 3)) * tw + (x & 3), sizeof(int) * (size_t)w);
    return out;
}

static int *get_ints(LayerStack *s, Layer *l, int x, int z, int w, int h) {
    switch (l->type) {
    case L_ISLAND: return layer_island(s, l, x, z, w, h);
    case L_ZOOM: return layer_zoom(s, l, x, z, w, h, 0);
    case L_FUZZY_ZOOM: return layer_zoom(s, l, x, z, w, h, 1);
    case L_ADD_ISLAND: return layer_add_island(s, l, x, z, w, h);
    case L_REMOVE_OCEAN: return layer_remove_ocean(s, l, x, z, w, h);
    case L_ADD_SNOW: return layer_add_snow(s, l, x, z, w, h);
    case L_EDGE_COOL_WARM: return layer_edge_cool_warm(s, l, x, z, w, h);
    case L_EDGE_HEAT_ICE: return layer_edge_heat_ice(s, l, x, z, w, h);
    case L_EDGE_SPECIAL: return layer_edge_special(s, l, x, z, w, h);
    case L_ADD_MUSHROOM: return layer_add_mushroom(s, l, x, z, w, h);
    case L_DEEP_OCEAN: return layer_deep_ocean(s, l, x, z, w, h);
    case L_RIVER_INIT: return layer_river_init(s, l, x, z, w, h);
    case L_BIOME: return layer_biome(s, l, x, z, w, h);
    case L_BIOME_EDGE: return layer_biome_edge(s, l, x, z, w, h);
    case L_HILLS: return layer_hills(s, l, x, z, w, h);
    case L_RIVER: return layer_river(s, l, x, z, w, h);
    case L_SMOOTH: return layer_smooth(s, l, x, z, w, h);
    case L_RARE: return layer_rare(s, l, x, z, w, h);
    case L_SHORE: return layer_shore(s, l, x, z, w, h);
    case L_RIVER_MIX: return layer_river_mix(s, l, x, z, w, h);
    case L_VORONOI: return layer_voronoi(s, l, x, z, w, h);
    }
    return arena_get(s, w * h);
}

static Layer *magnify(LayerStack *s, int64_t seed, Layer *l, int n) {
    for (int i = 0; i < n; i++) l = new_layer(s, L_ZOOM, seed + i, l);
    return l;
}

LayerStack *layers_create(int64_t seed, int world_type, int biome_size, int river_size, int fixed_biome) {
    gen_biomes_init();
    LayerStack *s = xcalloc(1, sizeof *s);
    s->world_type = world_type;
    s->fixed_biome = world_type == 3 ? fixed_biome : -1;
    Layer *g = new_layer(s, L_ISLAND, 1, NULL);
    g = new_layer(s, L_FUZZY_ZOOM, 2000, g);
    g = new_layer(s, L_ADD_ISLAND, 1, g);
    g = new_layer(s, L_ZOOM, 2001, g);
    g = new_layer(s, L_ADD_ISLAND, 2, g);
    g = new_layer(s, L_ADD_ISLAND, 50, g);
    g = new_layer(s, L_ADD_ISLAND, 70, g);
    g = new_layer(s, L_REMOVE_OCEAN, 2, g);
    g = new_layer(s, L_ADD_SNOW, 2, g);
    g = new_layer(s, L_ADD_ISLAND, 3, g);
    g = new_layer(s, L_EDGE_COOL_WARM, 2, g);
    g = new_layer(s, L_EDGE_HEAT_ICE, 2, g);
    g = new_layer(s, L_EDGE_SPECIAL, 3, g);
    g = new_layer(s, L_ZOOM, 2002, g);
    g = new_layer(s, L_ZOOM, 2003, g);
    g = new_layer(s, L_ADD_ISLAND, 4, g);
    g = new_layer(s, L_ADD_MUSHROOM, 5, g);
    g = new_layer(s, L_DEEP_OCEAN, 4, g);
    g = magnify(s, 1000, g, 0);
    int bsize = 4, rsize = 4;
    if (world_type == 3) { bsize = biome_size; rsize = river_size; }
    if (world_type == 1) bsize = 6;
    Layer *riv = magnify(s, 1000, g, 0);
    riv = new_layer(s, L_RIVER_INIT, 100, riv);
    Layer *bio = new_layer(s, L_BIOME, 200, g);
    bio = magnify(s, 1000, bio, 2);
    bio = new_layer(s, L_BIOME_EDGE, 1000, bio);
    Layer *riv_hills = magnify(s, 1000, riv, 2);
    bio = new_layer(s, L_HILLS, 1000, bio);
    bio->parent2 = riv_hills;
    riv = magnify(s, 1000, riv, 2);
    riv = magnify(s, 1000, riv, rsize);
    riv = new_layer(s, L_RIVER, 1, riv);
    riv = new_layer(s, L_SMOOTH, 1000, riv);
    bio = new_layer(s, L_RARE, 1001, bio);
    for (int i = 0; i < bsize; i++) {
        bio = new_layer(s, L_ZOOM, 1000 + i, bio);
        if (i == 0) bio = new_layer(s, L_ADD_ISLAND, 3, bio);
        if (i == 1 || bsize == 1) bio = new_layer(s, L_SHORE, 1000, bio);
    }
    bio = new_layer(s, L_SMOOTH, 1000, bio);
    Layer *mix = new_layer(s, L_RIVER_MIX, 100, bio);
    mix->parent2 = riv;
    Layer *vor = new_layer(s, L_VORONOI, 10, mix);
    init_world_seed(mix, seed);
    init_world_seed(vor, seed);
    s->gen_biomes = mix;
    s->index_layer = vor;
    return s;
}

void layers_destroy(LayerStack *s) {
    if (!s) return;
    ArenaBlock *b = s->arena;
    while (b) { ArenaBlock *n = b->next; free(b); b = n; }
    free(s);
}

void layers_get_gen(LayerStack *s, int x, int z, int w, int h, int *out) {
    arena_reset(s);
    int *r = get_ints(s, s->gen_biomes, x, z, w, h);
    memcpy(out, r, sizeof(int) * (size_t)w * (size_t)h);
    arena_reset(s);
}

void layers_get_index(LayerStack *s, int x, int z, int w, int h, int *out) {
    arena_reset(s);
    int *r = get_ints(s, s->index_layer, x, z, w, h);
    memcpy(out, r, sizeof(int) * (size_t)w * (size_t)h);
    arena_reset(s);
}

int layers_biome_at(LayerStack *s, int x, int z) {
    int cx = x >> 4, cz = z >> 4;
    uint32_t hsh = ((uint32_t)cx * 0x9E3779B1u) ^ ((uint32_t)cz * 0x85EBCA77u);
    hsh = (hsh ^ (hsh >> 15)) & 1023u;
    if (!s->cache[hsh].valid || s->cache[hsh].cx != cx || s->cache[hsh].cz != cz) {
        int tmp[256];
        layers_get_index(s, cx << 4, cz << 4, 16, 16, tmp);
        for (int i = 0; i < 256; i++) s->cache[hsh].b[i] = (uint8_t)(biome_valid(tmp[i]) ? tmp[i] : BIOME_PLAINS);
        s->cache[hsh].valid = 1;
        s->cache[hsh].cx = cx;
        s->cache[hsh].cz = cz;
    }
    return s->cache[hsh].b[(x & 15) | ((z & 15) << 4)];
}
