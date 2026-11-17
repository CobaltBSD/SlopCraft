/* gen.c - world generation entry points (gen.h): generator creation per WorldType / dimension, the
 * BiomeProvider, Chunk.populate(IChunkProvider, IChunkGenerator) semantics, WorldServer.createSpawnPosition and the
 * World block access helpers used by the populators (Minecraft 1.12.2). */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include "mods.h"   /* ModDimensionDef: types only, reached through the hook below */
#include <math.h>
#include <stdlib.h>
#include <string.h>

void section_recalc_refs(ChunkSection *s);
/* entity.h hooks (declared here so the generator does not depend on the entity headers) */
struct Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession);
struct Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world);
int entity_spawn_template(World *w, const Nbt *tag, float yaw);

/* ------------------------------------------------------------------ creation */
/* Everything the generator initialises lazily, forced now, on the thread that creates the generator. A worker must
 * never be the first caller of one of these: they are all "check a flag, then fill a table", which is exactly the
 * shape that two threads corrupt. gen_create is the natural place, since it runs on the game thread and every
 * generator - including a worker's own instance - is made there. */
static void light_luts_init(void);
void datafix_prewarm(void);       /* datafix.c */

void gen_prewarm(void) {
    gen_biomes_init();      /* the biome registry (gen_biome.c) */
    gen_noise_prewarm();    /* NoiseGeneratorSimplex's shared constants (gen_noise.c) */
    light_luts_init();      /* the opacity / light-value tables used by the light sweep */
    datafix_prewarm();      /* DataFixesManager.createFixer, which the structure templates go through */
}

/* mods.h: NULL in a program with no mod loader, which is every test that generates terrain - so a build with no
 * mods goes down exactly the branches it went down before any of this existed. */
const ModDimensionDef *(*g_mods_dimension_by_id_hook)(int id);
void (*g_mods_populate_hook)(struct World *w, int cx, int cz);

ChunkGenerator *gen_create(const char *generator_name, const char *options, int64_t seed, int dimension, int map_features) {
    gen_prewarm();
    ChunkGenerator *g = xcalloc(1, sizeof *g);
    const char *name = generator_name ? generator_name : "default";
    g->create_name = xstrdup(name);
    g->create_dimension = dimension;
    g->seed = seed;
    g->dimension = dimension;
    g->map_features = map_features != 0;
    g->options = xstrdup(options ? options : "");
    g->single_biome = -1;
    g->sea_level = 63;
    biome_surface_init(g);          /* this generator's own Biome.topBlock / fillerBlock (gen_biome.c) */
    g->spawn_y = 64;
    gen_settings_parse(&g->deco_settings, g->options);

    if (!strcmp(name, "flat")) g->world_type = WT_FLAT;
    else if (!strcmp(name, "largeBiomes")) g->world_type = WT_LARGE_BIOMES;
    else if (!strcmp(name, "amplified")) g->world_type = WT_AMPLIFIED;
    else if (!strcmp(name, "customized")) g->world_type = WT_CUSTOMIZED;
    else if (!strcmp(name, "default_1_1")) g->world_type = WT_DEFAULT_1_1;
    else if (!strcmp(name, "debug_all_block_states")) g->world_type = WT_DEBUG;
    else g->world_type = WT_DEFAULT;

    /* A mod dimension (mods.h) picks one of the generators below rather than bringing one of its own, the way a
     * Forge WorldProvider names a ChunkGenerator rather than writing one. Its own generatorOptions replace the
     * world's for the flat generator, which is how a mod gets a layer stack of its own. */
    int single = -1;      /* a mod dimension's overworld generator over one biome (BiomeProviderSingle) */
    if (dimension >= MOD_DIM_ID_FIRST && g_mods_dimension_by_id_hook) {
        const ModDimensionDef *md = g_mods_dimension_by_id_hook(dimension);
        if (md && md->generator == MOD_GEN_OVERWORLD && md->biome > 0) single = md->biome;
        if (md) {
            switch (md->generator) {
            case MOD_GEN_NETHER: dimension = -1; break;
            case MOD_GEN_END:    dimension = 1; break;
            case MOD_GEN_FLAT:
                g->world_type = WT_FLAT;
                if (md->flat_preset[0]) { free((void *)g->options); g->options = xstrdup(md->flat_preset); }
                break;
            case MOD_GEN_CUSTOM:
                /* a mod's own generator: the chunks are the mod's, the biome is the dimension's single one */
                g->kind = GEN_MOD;
                g->mod_generator = xstrdup(md->generator_id);
                g->single_biome = md->biome > 0 ? md->biome : BIOME_PLAINS;
                return g;
            default:             g->world_type = WT_DEFAULT; break;
            }
        }
    }

    if (dimension == -1) {
        g->kind = GEN_HELL;
        g->single_biome = BIOME_HELL;
        hell_init(g);
    } else if (dimension == 1) {
        g->kind = GEN_END;
        g->single_biome = BIOME_SKY;
        end_init(g);
    } else if (g->world_type == WT_FLAT) {
        g->kind = GEN_FLAT;
        g->single_biome = flat_biome(g->options);
        flat_init(g);
    } else if (g->world_type == WT_DEBUG) {
        g->kind = GEN_DEBUG;
        g->single_biome = BIOME_PLAINS;
    } else {
        g->kind = GEN_OVERWORLD;
        GenSettings bs;
        int have = 0;
        if (g->world_type == WT_CUSTOMIZED && g->options[0]) {
            gen_settings_parse(&bs, g->options);
            have = 1;
        }
        g->layers = layers_create(seed, g->world_type, have ? bs.biomeSize : 4, have ? bs.riverSize : 4, have ? bs.fixedBiome : -1);
        overworld_init(g);
        structs_init(g);
        if (single >= 0) g->single_biome = single;
    }
    return g;
}

void gen_destroy(ChunkGenerator *g) {
    if (!g) return;
    gen_pool_free(g);           /* its workers read nothing of this instance, but they are its to stop */
    free(g->create_name);
    free(g->mod_generator);
    biome_surface_free(g);
    if (g->kind == GEN_OVERWORLD) structs_free(g);
    if (g->kind == GEN_FLAT) flat_free(g);
    if (g->kind == GEN_HELL) hell_free(g);
    if (g->kind == GEN_END) end_free(g);
    layers_destroy(g->layers);
    free(g->options);
    free(g);
}

/* ------------------------------------------------------------------ biome provider */
int gen_provider_biome(ChunkGenerator *g, int x, int z) {
    if (g->single_biome >= 0 || !g->layers) return g->single_biome >= 0 ? g->single_biome : BIOME_PLAINS;
    return layers_biome_at(g->layers, x, z);
}

void gen_provider_biomes_for_generation(ChunkGenerator *g, int x, int z, int w, int h, int *out) {
    if (g->single_biome >= 0 || !g->layers) {
        for (int i = 0; i < w * h; i++) out[i] = g->single_biome >= 0 ? g->single_biome : BIOME_PLAINS;
        return;
    }
    layers_get_gen(g->layers, x, z, w, h, out);
    for (int i = 0; i < w * h; i++) if (!biome_valid(out[i])) out[i] = BIOME_PLAINS;
}

void gen_provider_biomes(ChunkGenerator *g, int x, int z, int w, int h, int *out) {
    if (g->single_biome >= 0 || !g->layers) {
        for (int i = 0; i < w * h; i++) out[i] = g->single_biome >= 0 ? g->single_biome : BIOME_PLAINS;
        return;
    }
    if (w == 16 && h == 16 && (x & 15) == 0 && (z & 15) == 0) {
        for (int j = 0; j < 16; j++)
            for (int i = 0; i < 16; i++) out[i + j * 16] = layers_biome_at(g->layers, x + i, z + j);
        return;
    }
    layers_get_index(g->layers, x, z, w, h, out);
    for (int i = 0; i < w * h; i++) if (!biome_valid(out[i])) out[i] = BIOME_PLAINS;
}

int gen_biome_at(ChunkGenerator *g, int x, int z) { return gen_provider_biome(g, x, z); }

/* ------------------------------------------------------------------ chunk construction */
Chunk *gen_chunk_from_primer(const Primer *p, int cx, int cz) {
    Chunk *c = xcalloc(1, sizeof *c);
    c->cx = cx;
    c->cz = cz;
    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
        ChunkSection *s = NULL;
        for (int x = 0; x < 16; x++)
            for (int z = 0; z < 16; z++) {
                const uint16_t *col = &p->data[(x << 12) | (z << 8)];
                for (int y = sy << 4; y < (sy << 4) + 16; y++) {
                    uint16_t v = col[y];
                    if (!v) continue;
                    if (!s) {
                        s = xcalloc(1, sizeof *s);
                        s->y_base = sy << 4;
                    }
                    s->blocks[((y & 15) << 8) | (z << 4) | x] = v;
                }
            }
        if (s) {
            section_recalc_refs(s);
            c->sections[sy] = s;
        }
    }
    for (int i = 0; i < 256; i++) c->precipitation_height[i] = -999;
    memset(c->biomes, 0xFF, sizeof c->biomes);
    c->queued_light_checks = 4096;      /* Chunk.queuedLightChecks: nothing queued until resetRelightChecks */
    return c;
}

/* ChunkGeneratorDebug.ALL_VALID_STATES: every registered block in id order (Block.REGISTRY iteration), each with
 * BlockStateContainer.getValidStates() = Cartesian product of its name-sorted properties, last property fastest.
 * Our registry indexes states the same way except that booleans are stored false,true where PropertyBool lists
 * true,false, so boolean digits are flipped. States that differ only in properties outside the metadata collapse
 * to the same stored block, exactly as they do in a vanilla chunk once getActualState recomputes them. */
static uint16_t *debug_states;
static int debug_count, debug_grid_w, debug_grid_h;

static void debug_states_init(void) {
    if (debug_states || BLOCK_COUNT_MAX <= 0) return;
    int total = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) if (BLOCKS[id]) total += BLOCKS[id]->state_count;
    if (total <= 0) return;
    debug_states = xmalloc(sizeof(uint16_t) * (size_t)total);
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        for (int t = 0; t < b->state_count; t++) {
            int rem = t, idx = 0;
            for (int k = b->prop_count - 1; k >= 0; k--) {
                const Property *pr = b->props[k];
                int digit = rem % pr->count;
                rem /= pr->count;
                if (pr->count == 2 && pr->values && !strcmp(pr->values[0], "false")) digit = 1 - digit;
                idx += digit * b->prop_stride[k];
            }
            int bid;
            int meta = block_state_to_legacy(BS_MAKE(id, idx), &bid);
            debug_states[debug_count++] = LEG(bid, meta);
        }
    }
    debug_grid_w = (int)ceilf(sqrtf((float)debug_count));             /* MathHelper.ceil(MathHelper.sqrt(n)) */
    debug_grid_h = (int)ceilf((float)debug_count / (float)debug_grid_w);
}

/* ChunkGeneratorDebug.getBlockStateFor */
static uint16_t debug_state_for(int x, int z) {
    if (x > 0 && z > 0 && x % 2 != 0 && z % 2 != 0) {
        x /= 2;
        z /= 2;
        if (x <= debug_grid_w && z <= debug_grid_h) {
            int i = abs(x * debug_grid_w + z);
            if (i < debug_count) return debug_states[i];
        }
    }
    return 0;
}

static Chunk *debug_generate(ChunkGenerator *g, int cx, int cz) {
    /* ChunkGeneratorDebug.generateChunk: barrier floor at y=60, the state grid at y=70, no population */
    (void)g;
    debug_states_init();
    Primer *p = xcalloc(1, sizeof *p);
    for (int x = 0; x < 16; x++)
        for (int z = 0; z < 16; z++) {
            primer_set(p, x, 60, z, LEG(B_BARRIER, 0));
            if (debug_states) primer_set(p, x, 70, z, debug_state_for(cx * 16 + x, cz * 16 + z));
        }
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    memset(c->biomes, BIOME_PLAINS, sizeof c->biomes);
    free(p);
    return c;
}

/* mods.h: a mod's chunk generator (MOD_GEN_CUSTOM); NULL without the mod layer */
int  (*g_mods_chunk_generate_hook)(const char *name, struct World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes);
void (*g_mods_chunk_populate_hook)(const char *name, struct World *w, int cx, int cz);

/* IChunkGenerator.generateChunk for a mod's generator: its primer, turned into a chunk as any generator's is */
static Chunk *mod_generate(ChunkGenerator *g, World *w, int cx, int cz) {
    Primer *p = xcalloc(1, sizeof *p);
    uint8_t biomes[256];
    memset(biomes, 255, sizeof biomes);
    if (g_mods_chunk_generate_hook) g_mods_chunk_generate_hook(g->mod_generator, w, cx, cz, p->data, biomes);
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    free(p);
    for (int i = 0; i < 256; i++) c->biomes[i] = biomes[i] != 255 ? biomes[i] : (uint8_t)g->single_biome;
    c->biomes_ready = 1;
    return c;
}

/* ------------------------------------------------------------------ Forge's terrain events (gen_biome.h) */
volatile unsigned g_gen_event_mask;
unsigned (*g_gen_event_mask_hook)(void);
int (*g_gen_event_hook)(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                        int a0, int a1);
int (*g_gen_replace_biome_blocks_hook)(struct World *w, int cx, int cz, Primer *p);
int (*g_gen_init_noise_field_hook)(struct World *w, double *field, int n, int x, int y, int z, int sx, int sy, int sz);
unsigned (*g_gen_map_gens_hook)(struct World *w, int kind);
void (*g_gen_map_gen_carve_hook)(struct World *w, int type, int cx, int cz, Primer *p);
int (*g_gen_map_gen_structure_hook)(struct World *w, int type, int op, JRandom *r, int cx, int cz, int x, int y, int z,
                                    int flag, int *ox, int *oy, int *oz);
int g_gen_fix_vanilla_cascading;

void gen_events_refresh(void) { if (g_gen_event_mask_hook) g_gen_event_mask = g_gen_event_mask_hook(); }

/* whether g's terrain must be generated on the thread that asks, with its World: a Forge handler for an event posted
 * from generateChunk itself, or a map generator a handler replaced (gen_pool.c's workers generate with no World) */
int gen_events_need_inline(ChunkGenerator *g) {
    return (g_gen_event_mask & (1u << GEV_REPLACE_BIOME_BLOCKS | 1u << GEV_INIT_NOISE_FIELD)) || (g && g->java_map_gens);
}

int gen_generate_structures_at(ChunkGenerator *g, struct World *w, struct Chunk *c) {
    return g && c && g->kind == GEN_OVERWORLD && overworld_generate_structures(g, w, c, c->cx, c->cz);
}

int gen_sapling_grow_tree_event(struct World *w, JRandom *r, int x, int y, int z) {
    if (!g_gen_event_hook || !w || w->is_remote) return 1;
    gen_events_refresh();
    return gen_ev(GEV_SAPLING, 0, w, r, x >> 4, z >> 4, x, y, z, 0);
}

int gen_event_post(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag, int a0, int a1) {
    if (!g_gen_event_hook || !w || w->is_remote) return 1;
    return g_gen_event_hook(ev, type, w, r, cx, cz, x, y, z, flag, a0, a1);
}

/* InitMapGenEvent, which Forge posts from the constructor of the overworld's, the Nether's and the End's generators:
 * asked the first time the generator is used with its world, which is after every mod has registered its handlers */
void (*g_mods_init_map_gen_hook)(struct World *w, int kind);

unsigned gen_map_gens(ChunkGenerator *g, struct World *w) {
    if (!g || g->map_gens_asked || !w || w->is_remote) return g ? g->java_map_gens : 0;
    g->map_gens_asked = 1;
    if (g->kind != GEN_OVERWORLD && g->kind != GEN_HELL && g->kind != GEN_END) return 0;
    /* [luagui] the Lua mods' InitMapGenEvent: a handler's replacement (the structures API) chains its hooks onto the
     * ones asked below */
    if (g_mods_init_map_gen_hook) g_mods_init_map_gen_hook(w, g->kind);
    if (!g_gen_map_gens_hook) return 0;
    gen_events_refresh();
    if (g_gen_event_mask & (1u << GEV_INIT_MAPGEN)) g->java_map_gens = g_gen_map_gens_hook(w, g->kind);
    return g->java_map_gens;
}

struct Chunk *gen_generate_chunk(ChunkGenerator *g, struct World *w, int cx, int cz) {
    if (w && !w->is_remote) g->world = w;
    gen_events_refresh();
    gen_map_gens(g, w);
    /* a worker generates with no World, so Forge's generation-time events (InitNoiseField, ReplaceBiomeBlocks, a
     * replaced carver) would not be posted for its chunk: while a handler wants any of them, generate here */
    Chunk *c = g->pool && !gen_events_need_inline(g) ? gen_pool_take(g, cx, cz) : NULL;
    return c ? c : gen_generate_chunk_direct(g, w, cx, cz);
}

struct Chunk *gen_generate_chunk_direct(ChunkGenerator *g, struct World *w, int cx, int cz) {
    switch (g->kind) {
    case GEN_MOD: return mod_generate(g, w, cx, cz);
    case GEN_OVERWORLD: return overworld_generate(g, w, cx, cz);
    case GEN_FLAT: return flat_generate(g, w, cx, cz);
    case GEN_HELL: return hell_generate(g, w, cx, cz);
    case GEN_END: return end_generate(g, w, cx, cz);
    default: return debug_generate(g, cx, cz);
    }
}

/* ------------------------------------------------------------------ population */
/* World.checkLight(pos): false only when the 17-block area is not loaded */
static int check_light_ret(World *w, int x, int y, int z) {
    if (!gw_is_area_loaded(w, x - 17, y - 17, z - 17, x + 17, y + 17, z + 17)) return 0;
    world_check_light(w, x, y, z);
    return 1;
}

/* gen_light_opacity / gen_light_value by legacy id, so the column sweep below reads a table instead of two switches
 * per block */
static uint8_t g_opacity_lut[4096], g_light_lut[4096];
static int g_light_luts_ready, g_light_luts_blocks;
static void light_luts_init(void) {
    /* built again when blocks were registered since (a mod's, which the tables answer for as well) */
    if (g_light_luts_ready && g_light_luts_blocks == BLOCK_COUNT_MAX) return;
    g_light_luts_blocks = BLOCK_COUNT_MAX;
    for (int id = 0; id < 4096; id++) {
        g_opacity_lut[id] = (uint8_t)gen_light_opacity(id);
        g_light_lut[id] = (uint8_t)gen_light_value(id);
    }
    g_light_luts_ready = 1;
}

/* Chunk.checkLight(int x, int z). World.checkLight(pos) fails only when the 17-block area around pos is not loaded,
 * and for a y inside the world that area's loaded state does not depend on y, so it is tested once per column rather
 * than per block: the first check a column makes fails exactly when that one test does. Retried every tick on the
 * chunks at the edge of the loaded area (Chunk.onTick), this sweep was 12 ms a tick at render distance 24. */
static int chunk_check_light_column(ChunkGenerator *g, World *w, Chunk *c, int lx, int lz) {
    light_luts_init();
    int top = 0;
    for (int i = CHUNK_SECTIONS - 1; i >= 0; i--) if (c->sections[i]) { top = c->sections[i]->y_base; break; }
    int seen = 0, solid_below_sea = 0;
    int wx = (c->cx << 4) + lx, wz = (c->cz << 4) + lz;
    int area = -1;   /* the column's 17-block area: -1 not tested yet, 0 not loaded, 1 loaded */
    int y;
    const int col = (lz << 4) | lx;
    for (y = top + 16 - 1; y > g->sea_level || (y > 0 && !solid_below_sea); --y) {
        const ChunkSection *s = (unsigned)y < 256u ? c->sections[y >> 4] : NULL;
        int op = s ? g_opacity_lut[LEG_ID(s->blocks[((y & 15) << 8) | col])] : 0;
        if (op == 255 && y < g->sea_level) solid_below_sea = 1;
        if (!seen && op > 0) { seen = 1; continue; }
        if (!seen || op != 0) continue;
        if (area < 0) area = gw_is_area_loaded(w, wx - 17, y - 17, wz - 17, wx + 17, y + 17, wz + 17);
        if (!area) return 0;
        world_check_light(w, wx, y, wz);
    }
    /* Chunk.checkLight's second loop restarts from mutableBlockPos.getY(), the last Y the first loop actually
     * visited - one above where the C loop variable ends up. */
    for (++y; y > 0; --y) {
        const ChunkSection *s = (unsigned)y < 256u ? c->sections[y >> 4] : NULL;
        if (!s) { y &= ~15; continue; }   /* an empty section emits no light: on to the top of the one below */
        if (g_light_lut[LEG_ID(s->blocks[((y & 15) << 8) | col])] > 0) check_light_ret(w, wx, y, wz);
    }
    return 1;
}

/* Chunk.checkLight(): the column sweep, checkLightSide on the four neighbours, then setSkylightUpdated */
static void chunk_check_light(ChunkGenerator *g, World *w, Chunk *c) {
    if (!w->has_sky_light) return;
    int bx = c->cx << 4, bz = c->cz << 4;
    if (!gw_is_area_loaded(w, bx - 1, 0, bz - 1, bx + 16, g->sea_level, bz + 16)) {
        c->light_populated = 0;
        return;
    }
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            if (!chunk_check_light_column(g, w, c, i, j)) {
                c->light_populated = 0;
                return;
            }
    /* neighbours' checkLightSide: N (z-1) sees our south? no: each neighbour checks its side facing us */
    static const int ncx[4] = {0, 1, 0, -1}, ncz[4] = {-1, 0, 1, 0};
    static const int side_x[4] = {-1, 0, -1, 15}, side_z[4] = {15, -1, 0, -1};
    for (int k = 0; k < 4; k++) {
        Chunk *n = world_get_chunk(w, c->cx + ncx[k], c->cz + ncz[k]);
        if (!n || !n->terrain_populated) continue;
        for (int i = 0; i < 16; i++) {
            int lx = side_x[k] >= 0 ? side_x[k] : i;
            int lz = side_z[k] >= 0 ? side_z[k] : i;
            chunk_check_light_column(g, w, n, lx, lz);
        }
    }
    /* setSkylightUpdated: every column flagged and recheckGaps(false) run at once. checkLight(x, z) above stops at
     * the first full-opacity block below sea level, so the air under a ravine wall or a low overhang is reached only
     * here, through the height difference to the neighbouring column. */
    world_chunk_set_skylight_updated(w, c);
}

/* Chunk.checkLight(): marks the chunk populated and lit, then clears light_populated again if the sweep could not
 * finish. Exported so WorldServer.updateBlocks -> Chunk.onTick can retry it on a chunk whose light never completed
 * (checkLight gives up whenever the surrounding area is not loaded, which is routine during cascading population;
 * without the retry the gap - a spring under an overhang, say - stays wrong for the life of the world). */
int gen_chunk_check_light(ChunkGenerator *g, World *w, Chunk *c) {
    c->terrain_populated = 1;
    c->light_populated = 1;
    chunk_check_light(g, w, c);
    return c->light_populated;
}

/* ChunkGenerator*.populate itself (IChunkGenerator.populate, which a mod may also call): the generator's decoration of
 * the chunk, without Chunk.populate's bookkeeping - the populated flag, the light pass, GameRegistry.generateWorld */
void gen_populate_raw(ChunkGenerator *g, World *w, int cx, int cz) {
    gen_events_refresh();
    switch (g->kind) {
    case GEN_OVERWORLD: overworld_populate(g, w, cx, cz); break;
    case GEN_FLAT: flat_populate(g, w, cx, cz); break;
    case GEN_HELL: hell_populate(g, w, cx, cz); break;
    case GEN_END: end_populate(g, w, cx, cz); break;
    case GEN_MOD: if (g_mods_chunk_populate_hook) g_mods_chunk_populate_hook(g->mod_generator, w, cx, cz); break;
    default: break;
    }
}

/* The populates in progress on this thread, outermost first: Forge's Chunk.populating (which it keeps to log
 * cascading worldgen) as a stack, so that a front end can also ask whether a chunk's population has finished. A
 * populate reads the chunks around it, and reading a chunk that is not loaded loads or generates it, whose load can
 * populate another chunk in turn: vanilla does exactly that, recursively, and so does this. Only a cascade deeper
 * than any a feature confined to its 2x2 chunks can cause is cut short: its populate is queued and run once the
 * outermost populate has returned, instead of recursing until the stack gives out. */
#define POPULATE_DEPTH_MAX 32
typedef struct { World *w; int cx, cz; } PopulateEntry;
static PopulateEntry g_populating[POPULATE_DEPTH_MAX];
static int g_populating_depth;
static PopulateEntry *g_populate_deferred;
static int g_populate_deferred_count, g_populate_deferred_cap;
void (*g_gen_cascade_hook)(struct World *w, int cx, int cz, int populating_cx, int populating_cz);

int gen_populate_depth(void) { return g_populating_depth; }

int gen_chunk_populating(struct World *w, int cx, int cz) {
    for (int i = 0; i < g_populating_depth; i++)
        if (g_populating[i].w == w && g_populating[i].cx == cx && g_populating[i].cz == cz) return 1;
    return 0;
}

static void populate_chunk_now(ChunkGenerator *g, World *w, Chunk *c);

/* Chunk.populate(IChunkGenerator), with Forge's cascade bookkeeping around it */
static void populate_chunk(ChunkGenerator *g, World *w, Chunk *c) {
    /* Forge: "<mod> loaded a new chunk <pos> in dimension <dim> while populating chunk <pos>, causing cascading
     * worldgen lag" - on entry, before the populated test, as Forge's Chunk.populate(IChunkGenerator) logs it; at
     * warn when a mod's code asked for the chunk and at debug for vanilla's own (MC-114332). The front end knows
     * which mod is on the stack. */
    if (g_populating_depth > 0 && g_gen_cascade_hook) {
        const PopulateEntry *p = &g_populating[g_populating_depth - 1];
        g_gen_cascade_hook(w, c->cx, c->cz, p->cx, p->cz);
    }
    if (g_populating_depth >= POPULATE_DEPTH_MAX) {
        if (c->terrain_populated) return;
        for (int i = 0; i < g_populate_deferred_count; i++)
            if (g_populate_deferred[i].w == w && g_populate_deferred[i].cx == c->cx && g_populate_deferred[i].cz == c->cz) return;
        if (g_populate_deferred_count == g_populate_deferred_cap) {
            g_populate_deferred_cap = g_populate_deferred_cap ? g_populate_deferred_cap * 2 : 16;
            g_populate_deferred = xrealloc(g_populate_deferred, sizeof *g_populate_deferred * (size_t)g_populate_deferred_cap);
        }
        g_populate_deferred[g_populate_deferred_count++] = (PopulateEntry){w, c->cx, c->cz};
        log_warn("world generation cascaded %d populates deep at chunk %d,%d of dimension %d: that chunk is populated "
                 "once the outermost populate is done", POPULATE_DEPTH_MAX, c->cx, c->cz, w->dimension);
        return;
    }
    g_populating[g_populating_depth++] = (PopulateEntry){w, c->cx, c->cz};
    populate_chunk_now(g, w, c);
    g_populating_depth--;
    /* the outermost populate is over: the ones a runaway cascade put off, in the order they were asked for */
    while (g_populating_depth == 0 && g_populate_deferred_count > 0) {
        PopulateEntry d = g_populate_deferred[0];
        memmove(g_populate_deferred, g_populate_deferred + 1, sizeof *g_populate_deferred * (size_t)--g_populate_deferred_count);
        Chunk *dc = world_get_chunk_if_loaded(d.w, d.cx, d.cz);
        if (dc && !dc->terrain_populated && d.w->generator) populate_chunk(d.w->generator, d.w, dc);
    }
}

static void populate_chunk_now(ChunkGenerator *g, World *w, Chunk *c) {
    if (c->terrain_populated) {
        if (g->kind == GEN_OVERWORLD && overworld_generate_structures(g, w, c, c->cx, c->cz)) c->is_modified = 1;
        return;
    }
    /* Chunk.checkLight(): marks populated first (so re-entrant loads never populate twice). When it cannot finish
     * it leaves light_populated clear and WorldServer.updateBlocks -> Chunk.onTick retries it every tick. */
    gen_chunk_check_light(g, w, c);
    int cx = c->cx, cz = c->cz;
    gen_populate_raw(g, w, cx, cz);
    /* GameRegistry.generateWorld: a mod's world generators, after vanilla's (a Forge mod's IWorldGenerator runs
     * at the end of populate in the same way); NULL, and nothing, without mods */
    if (g_mods_populate_hook) g_mods_populate_hook(w, cx, cz);
    Chunk *again = world_get_chunk_if_loaded(w, cx, cz);
    if (again) again->is_modified = 1;
}

/* The structure-map half of ChunkGenerator*.generateChunk, split out so gen_generate_chunk stays a pure function of
 * (seed, cx, cz) and can run on a worker. Vanilla runs it inside generateChunk, between the carvers and the primer
 * becoming a Chunk; it takes the primer and ignores it, so only its place in the sequence of structure-map
 * mutations matters, and world_get_chunk keeps that: warm first, then generate, then insert. */
void gen_warm_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {
    if (!g || !g->structs || !g->map_features) return;
    structs_generate(g, w, cx, cz, NULL);
}

/* ChunkGeneratorOverworld/Flat/Hell/End.recreateStructures: every MapGenStructure.generate(world, x, z, null) */
void gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {
    if (!g || !g->structs) return;
    if (g->kind == GEN_END) return;                          /* ChunkGeneratorEnd.recreateStructures is empty */
    if (g->kind != GEN_HELL && !g->map_features) return;     /* the nether recreates fortresses unconditionally */
    structs_generate(g, w, cx, cz, NULL);
}

/* gen.h: before each of the populates below when none is in progress around it */
void (*g_gen_between_populates_hook)(void);

static void populate_step(ChunkGenerator *g, World *w, Chunk *c) {
    if (g_gen_between_populates_hook && g_populating_depth == 0 && g_populate_deferred_count == 0 && !c->terrain_populated)
        g_gen_between_populates_hook();
    populate_chunk(g, w, c);
}

void gen_populate_around(ChunkGenerator *g, struct World *w, int cx, int cz) {
    Chunk *self = world_get_chunk_if_loaded(w, cx, cz);
    if (!self) return;
    Chunk *north = world_get_chunk_if_loaded(w, cx, cz - 1);
    Chunk *east = world_get_chunk_if_loaded(w, cx + 1, cz);
    Chunk *south = world_get_chunk_if_loaded(w, cx, cz + 1);
    Chunk *west = world_get_chunk_if_loaded(w, cx - 1, cz);
    if (east && south && world_get_chunk_if_loaded(w, cx + 1, cz + 1)) populate_step(g, w, self);
    if (west && south && world_get_chunk_if_loaded(w, cx - 1, cz + 1)) populate_step(g, w, west);
    if (north && east && world_get_chunk_if_loaded(w, cx + 1, cz - 1)) populate_step(g, w, north);
    if (north && west) {
        Chunk *nw = world_get_chunk_if_loaded(w, cx - 1, cz - 1);
        if (nw) populate_step(g, w, nw);
    }
}

/* ------------------------------------------------------------------ spawn */
static int can_coordinate_be_spawn(ChunkGenerator *g, World *w, int x, int z) {
    int b = gw_biome(w, x, z);
    if (b == BIOME_VOID) return 1;
    int y = g->sea_level;
    while (!gw_is_air(w, x, y + 1, z)) y++;
    return gw_id(w, x, y, z) == B_GRASS;
}

void gen_find_spawn(ChunkGenerator *g, struct World *w, int *ox, int *oy, int *oz) {
    if (g->kind == GEN_HELL || g->kind == GEN_END) {
        /* WorldProvider.canRespawnHere() == false: BlockPos.ORIGIN.up(getAverageGroundLevel()) */
        *ox = 0; *oy = g->sea_level + 1; *oz = 0;
        return;
    }
    if (g->kind == GEN_DEBUG) {
        *ox = 0; *oy = 1; *oz = 0;
        return;
    }
    if (g->kind == GEN_MOD) {
        /* a mod's generator: WorldServer.createSpawnPosition's biome and grass search is the overworld's, and a
         * generator of any other shape (islands, caves) would search a thousand columns for grass at sea level */
        *ox = 0; *oy = g->sea_level + 1; *oz = 0;
        g->spawn_x = 0; g->spawn_y = g->sea_level + 1; g->spawn_z = 0;
        return;
    }
    /* BiomeProvider.allowedBiomes: forest, plains, taiga, taiga hills, forest hills, jungle, jungle hills, with
     * BiomeManager.addSpawnBiome / removeSpawnBiome's changes */
    int allowed[128];
    int nallowed = biome_manager_spawn_list(allowed, 128);
    JRandom rand;
    jr_seed(&rand, g->seed);
    int x = 8, z = 8, found = 0;
    int avg = g->kind == GEN_FLAT ? 4 : g->sea_level + 1;
    if (g->single_biome >= 0) {
        int ok = 0;
        for (int i = 0; i < nallowed; i++) if (allowed[i] == g->single_biome) ok = 1;
        if (ok) {
            x = 0 - 256 + gr_int(&rand, 513);
            z = 0 - 256 + gr_int(&rand, 513);
            found = 1;
        }
    } else {
        /* BiomeProvider.findBiomePosition(0, 0, 256, list, random) */
        int x0 = (0 - 256) >> 2, z0 = (0 - 256) >> 2, x1 = (0 + 256) >> 2, z1 = (0 + 256) >> 2;
        int wd = x1 - x0 + 1, ht = z1 - z0 + 1;
        int *arr = xmalloc(sizeof(int) * (size_t)(wd * ht));
        layers_get_gen(g->layers, x0, z0, wd, ht, arr);
        int n = 0;
        for (int i = 0; i < wd * ht; i++) {
            int bx = (x0 + i % wd) << 2, bz = (z0 + i / wd) << 2;
            int ok = 0;
            for (int k = 0; k < nallowed; k++) if (allowed[k] == arr[i]) ok = 1;
            if (!ok) continue;
            if (found && gr_int(&rand, n + 1) != 0) continue;
            x = bx;
            z = bz;
            found = 1;
            ++n;
        }
        free(arr);
    }
    if (!found) log_warn("Unable to find spawn biome");
    int tries = 0;
    while (!can_coordinate_be_spawn(g, w, x, z)) {
        int a = gr_int(&rand, 64), b = gr_int(&rand, 64);
        x += a - b;
        a = gr_int(&rand, 64); b = gr_int(&rand, 64);
        z += a - b;
        if (++tries == 1000) break;
    }
    g->spawn_x = x;
    g->spawn_y = avg;
    g->spawn_z = z;
    *ox = x;
    *oy = avg;
    *oz = z;
}

/* ------------------------------------------------------------------ world access for populators */
uint16_t gw_get(World *w, int x, int y, int z) {
    if (y < 0 || y >= 256) return 0;
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c) return 0;
    ChunkSection *s = c->sections[y >> 4];
    if (!s) return 0;
    return s->blocks[((y & 15) << 8) | ((z & 15) << 4) | (x & 15)];
}

void gw_set(World *w, int x, int y, int z, uint16_t v, int flags) {
    if (y < 0 || y >= 256) return;
    world_set_state(w, x, y, z, v ? block_state_from_legacy(LEG_ID(v), LEG_META(v)) : BS_AIR, flags);
}

/* Tile entity compound for a generated block. Tile entities live as NBT compounds in Chunk.tile_entities_nbt (the
 * same list tileentity.c reads), so generation writes them directly and stays independent of the block registry. */
static Nbt *gw_tile(World *w, int x, int y, int z, const char *te_id) {
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c) return NULL;
    if (!c->tile_entities_nbt) {
        c->tile_entities_nbt = nbt_new(TAG_LIST, "TileEntities");
        c->tile_entities_nbt->list_type = TAG_COMPOUND;
    }
    Nbt *l = c->tile_entities_nbt;
    for (int i = 0; i < l->count; i++) {
        Nbt *t = l->children[i];
        if (nbt_int(t, "x", 0) == x && nbt_int(t, "y", -1) == y && nbt_int(t, "z", 0) == z) return t;
    }
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(t, "id", te_id);
    nbt_set_int(t, TAG_INT, "x", x);
    nbt_set_int(t, TAG_INT, "y", y);
    nbt_set_int(t, TAG_INT, "z", z);
    nbt_add(l, t);
    c->te_gen++;   /* [simperf] tile_list_changed (tileentity.c, which the generator does not link) */
    c->is_modified = 1;
    return t;
}

/* deep copy through the serializer (nbt_clone lives in item.c, which the generator does not link against) */
Nbt *gw_nbt_clone(const Nbt *t) {
    size_t len = 0;
    uint8_t *raw = nbt_serialize(t, &len);
    if (!raw) return NULL;
    Nbt *c = nbt_parse(raw, len);
    free(raw);
    return c;
}

int gw_has_tile(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c || !c->tile_entities_nbt) return 0;
    Nbt *l = c->tile_entities_nbt;
    for (int i = 0; i < l->count; i++) {
        Nbt *t = l->children[i];
        if (nbt_int(t, "x", 0) == x && nbt_int(t, "y", -1) == y && nbt_int(t, "z", 0) == z) return 1;
    }
    return 0;
}

/* Template.addBlocksToWorld: tileEntity.readFromNBT(blockInfo.tileentityData with x/y/z replaced) */
void gw_set_tile_nbt(World *w, int x, int y, int z, const Nbt *data) {
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c || !data) return;
    Nbt *t = gw_nbt_clone(data);
    if (!t) return;
    free(t->name);
    t->name = NULL;
    nbt_set_int(t, TAG_INT, "x", x);
    nbt_set_int(t, TAG_INT, "y", y);
    nbt_set_int(t, TAG_INT, "z", z);
    if (!c->tile_entities_nbt) {
        c->tile_entities_nbt = nbt_new(TAG_LIST, "TileEntities");
        c->tile_entities_nbt->list_type = TAG_COMPOUND;
    }
    Nbt *l = c->tile_entities_nbt;
    for (int i = 0; i < l->count; i++) {
        Nbt *o = l->children[i];
        if (nbt_int(o, "x", 0) == x && nbt_int(o, "y", -1) == y && nbt_int(o, "z", 0) == z) {
            t->v.i = o->v.i;   /* [blocks] the same TileEntity read from the data: it keeps its tick order */
            nbt_free(o);
            l->children[i] = t;
            c->te_gen++;   /* [simperf] tile_list_changed */
            c->is_modified = 1;
            return;
        }
    }
    nbt_add(l, t);
    c->te_gen++;   /* [simperf] tile_list_changed */
    c->is_modified = 1;
}

/* TileEntityLockableLoot.setLootTable(table, seed): only when the block at x,y,z carries a lootable tile entity
 * (the `tileEntity instanceof TileEntityChest/Dispenser` checks). Written exactly like checkLootAndWrite:
 * "LootTable" always, "LootTableSeed" only when non-zero. The caller has already drawn the seed. */
void gw_set_loot_table(World *w, int x, int y, int z, const char *table, int64_t seed) {
    int id = gw_id(w, x, y, z);
    const char *te = id == B_CHEST || id == 146 ? "minecraft:chest" : id == 23 ? "minecraft:dispenser" : NULL;
    if (!te) return;
    Nbt *t = gw_tile(w, x, y, z, te);
    if (!t) return;
    nbt_set_string(t, "LootTable", table);
    if (seed != 0) nbt_set_int(t, TAG_LONG, "LootTableSeed", seed);
}

/* MobSpawnerBaseLogic.setEntityId(name) on a freshly generated spawner: SpawnData {id:name}, everything else default. */
void tile_spawner_mark_new(Nbt *t);   /* tileentity.c: [adv] its potentialSpawns is empty until it is read from NBT */
void gw_set_spawner_entity(World *w, int x, int y, int z, const char *entity) {
    if (gw_id(w, x, y, z) != B_MOB_SPAWNER) return;
    Nbt *t = gw_tile(w, x, y, z, "minecraft:mob_spawner");
    if (!t) return;
    tile_spawner_mark_new(t);
    /* [blocks] the new TileEntityMobSpawner's writeToNBT: spawnDelay 20 and the constructor's defaults (a spawner read
     * without Delay would start at 0), SpawnPotentials = [spawnData with weight 1] */
    nbt_set_int(t, TAG_SHORT, "Delay", 20);
    nbt_set_int(t, TAG_SHORT, "MinSpawnDelay", 200);
    nbt_set_int(t, TAG_SHORT, "MaxSpawnDelay", 800);
    nbt_set_int(t, TAG_SHORT, "SpawnCount", 4);
    nbt_set_int(t, TAG_SHORT, "MaxNearbyEntities", 6);
    nbt_set_int(t, TAG_SHORT, "RequiredPlayerRange", 16);
    nbt_set_int(t, TAG_SHORT, "SpawnRange", 4);
    Nbt *sd = nbt_new(TAG_COMPOUND, "SpawnData");
    nbt_set_string(sd, "id", entity);
    nbt_add(t, sd);
    Nbt *pots = nbt_add(t, nbt_new(TAG_LIST, "SpawnPotentials"));
    pots->list_type = TAG_COMPOUND;
    Nbt *pe = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(nbt_add(pe, nbt_new(TAG_COMPOUND, "Entity")), "id", entity);
    nbt_set_int(pe, TAG_INT, "Weight", 1);
    nbt_add(pots, pe);
}

/* Structure entities (villagers, witch, elder guardians, evokers, shulkers ...): entity.h's structure-mob hook
 * handles construction, onInitialSpawn, persistence and profession. None of this touches the populate Random. */
void gw_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession) {
    entity_spawn_structure_mob(w, name, x, y, z, profession);
}

/* Entities that need more than a position (minecart chests with a loot table, the end-ship elytra item frame):
 * built as their save-file compound and loaded like AnvilChunkLoader.readWorldEntity. Takes ownership of tag. */
void gw_spawn_entity_nbt(World *w, Nbt *tag) {
    entity_create_from_nbt(w, tag, 1);
    nbt_free(tag);
}

/* Template.addEntitiesToWorld: the template's compound (Pos, UUID and, for a hanging entity, TileX/Y/Z and Facing
 * already transformed), created without passengers, then given the transformed yaw. Takes ownership of tag. */
void gw_spawn_template_entity(World *w, Nbt *tag, float yaw) {
    entity_spawn_template(w, tag, yaw);
    nbt_free(tag);
}

int gw_height(World *w, int x, int z) { return world_get_height(w, x, z); }

static int top_filled_segment(const Chunk *c) {
    for (int i = CHUNK_SECTIONS - 1; i >= 0; i--) if (c->sections[i]) return c->sections[i]->y_base;
    return 0;
}

static inline uint16_t chunk_raw(const Chunk *c, int x, int y, int z) {
    if (y < 0 || y >= 256) return 0;
    const ChunkSection *s = c->sections[y >> 4];
    return s ? s->blocks[((y & 15) << 8) | ((z & 15) << 4) | (x & 15)] : 0;
}

int gw_top_solid_or_liquid(World *w, int x, int z) {
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c) return 0;
    int y = top_filled_segment(c) + 16;
    while (y >= 0) {
        GenMaterial m = gen_material(LEG_ID(chunk_raw(c, x, y - 1, z)));
        if (gen_mat_blocks_movement(m) && m != M_LEAVES) break;
        y--;
    }
    return y;
}

int gw_precipitation_height(World *w, int x, int z) {
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c) return -1;
    int y = top_filled_segment(c) + 15;
    while (y > 0) {
        GenMaterial m = gen_material(LEG_ID(chunk_raw(c, x, y, z)));
        if (!gen_mat_blocks_movement(m) && !gen_mat_liquid(m)) y--;
        else return y + 1;
    }
    return -1;
}

int gw_light_block(World *w, int x, int y, int z) { return world_get_light_for(w, LIGHT_BLOCK, x, y, z); }
int gw_light_sky(World *w, int x, int y, int z) { return world_get_light_for(w, LIGHT_SKY, x, y, z); }

void (*gw_notify_neighbors_fn)(World *w, int x, int y, int z, int block_id);
void (*gw_tile_mark_dirty_fn)(World *w, int x, int y, int z);
void (*gw_immediate_tick_fn)(World *w, int x, int y, int z, int block_id, JRandom *rand);

/* World.getLight(pos), which BlockMushroom.canBlockStay asks: Chunk.getLightSubtracted(pos, 0) of the chunk, loaded
 * (or generated) first. Not the larger of the two getLightFor: an empty section reads 15 under a sky and 0 without
 * one whatever is above it (getLightFor answers it from canSeeSky, which the Nether's roof top passes), and below it
 * the sky light only counts in a dimension that has one. */
int gw_light(World *w, int x, int y, int z) {
    if (y < 0) return 0;
    if (y >= 256) y = 255;
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    if (!c) return 0;
    if (!c->sections[y >> 4]) return w->has_sky_light ? 15 : 0;
    int sky = w->has_sky_light ? world_get_light_for(w, LIGHT_SKY, x, y, z) : 0;
    int blk = world_get_light_for(w, LIGHT_BLOCK, x, y, z);
    return blk > sky ? blk : sky;
}

/* World.getBiome as a mod asks it: the chunk's biome whatever registered it - a mod dimension's chunks hold the mod's
 * biomes (Twilight Forest's), which gw_biome, answering for the engine's own generators, reads as plains */
int gw_biome_any(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) {
        int b = c->biomes[((z & 15) << 4) | (x & 15)];
        if (b != 255 && gen_biome_is_mod(b)) return b;
    }
    return gw_biome(w, x, z);
}

int gw_biome(World *w, int x, int z) {
    ChunkGenerator *g = w->generator;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) {
        int i = ((z & 15) << 4) | (x & 15);
        int b = c->biomes[i];
        if (b == 255) {
            b = g ? gen_provider_biome(g, x, z) : BIOME_PLAINS;
            c->biomes[i] = (uint8_t)b;
        }
        return biome_valid(b) ? b : BIOME_PLAINS;
    }
    return g ? gen_provider_biome(g, x, z) : BIOME_PLAINS;
}

/* World.getSeaLevel: 63 unless the generator set it (ChunkGeneratorOverworld's customized seaLevel, the flat
 * generator's layer height) */
int gen_sea_level(const ChunkGenerator *g) { return g ? g->sea_level : 63; }

int gw_is_chunk_loaded(World *w, int cx, int cz) { return world_get_chunk_if_loaded(w, cx, cz) != NULL; }

int gw_is_area_loaded(World *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    if (y1 < 0 || y0 > 255) return 0;
    for (int cx = x0 >> 4; cx <= x1 >> 4; cx++)
        for (int cz = z0 >> 4; cz <= z1 >> 4; cz++)
            if (!world_get_chunk_if_loaded(w, cx, cz)) return 0;
    return 1;
}

/* World.canBlockFreeze(pos, noWaterAdj) */
int gw_can_block_freeze(World *w, int x, int y, int z, int no_water_adj) {
    int b = gw_biome(w, x, z);
    if (biome_temperature_pos(b, x, y, z) >= 0.15f) return 0;
    if (y >= 0 && y < 256 && gw_light_block(w, x, y, z) < 10) {
        uint16_t s = gw_get(w, x, y, z);
        if ((LEG_ID(s) == B_WATER || LEG_ID(s) == B_FLOWING_WATER) && LEG_META(s) == 0) {
            if (!no_water_adj) return 1;
            int surrounded = gw_mat(w, x - 1, y, z) == M_WATER && gw_mat(w, x + 1, y, z) == M_WATER &&
                             gw_mat(w, x, y, z - 1) == M_WATER && gw_mat(w, x, y, z + 1) == M_WATER;
            if (!surrounded) return 1;
        }
    }
    return 0;
}

/* World.canSnowAt(pos, checkLight) incl. BlockSnow.canPlaceBlockAt */
int gw_can_snow_at(World *w, int x, int y, int z, int check_light) {
    int b = gw_biome(w, x, z);
    if (biome_temperature_pos(b, x, y, z) >= 0.15f) return 0;
    if (!check_light) return 1;
    if (!(y >= 0 && y < 256 && gw_light_block(w, x, y, z) < 10)) return 0;
    if (gw_get(w, x, y, z) != 0) return 0;
    uint16_t below = gw_get(w, x, y - 1, z);
    int id = LEG_ID(below);
    if (id == B_ICE || id == B_PACKED_ICE || id == B_BARRIER) return 0;
    if (gen_face_up_solid(id, LEG_META(below))) return 1;
    if (gen_material(id) == M_LEAVES) return 1;
    return id == B_SNOW_LAYER && LEG_META(below) == 7;
}
