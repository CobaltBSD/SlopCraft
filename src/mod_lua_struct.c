/* mod_lua_struct.c - the structures part of the sc.* API (mod_lua_sys.c is the first; mod_lua_struct.lua is the Lua
 * half, which does the bookkeeping): Forge's MapGenStructure family for a Lua mod.
 *
 *   own structures   sc.structures.register: canSpawnStructureAtCoords, getStructureStart and addComponentParts in
 *                    Lua. Each is an IWorldGenerator of its mod: a chunk's share of them is made and built at the end
 *                    of the chunk's populate, where Chunk.populate calls GameRegistry.generateWorld, in one list with
 *                    the Forge mods' generators sorted by weight (mods.c mods_lua_generators) - and the starts are
 *                    kept in <world>/data/<Name>.dat as MapGenStructureData keeps them; /locate answers for them
 *                    (commands.c g_cmd_locate_hook)
 *   replacements     sc.structures.replace: InitMapGenEvent's newGen. A cave, ravine or nether cave carver is the
 *                    mod's function on the chunk primer; one of vanilla's MapGenStructures is answered by the mod -
 *                    generate, generateStructure, getNearestStructurePos, isInsideStructure, isPositionInStructure -
 *                    through gen.c's hooks, which the Forge layer sets too: they are chained, each answers for the
 *                    types it replaced and passes the others on
 *
 * Nothing is installed until a mod asks for it, so a world no mod's structure or replacement is in generates exactly
 * as it does without mods. The primitives below are __sys's (mod_lua_struct.lua calls them); the engine reaches the
 * Lua half through the glue's struct_* functions, always under the bus lock. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "block.h"
#include "commands.h"
#include "game.h"
#include "gen.h"
#include "gen_biome.h"
#include "mods_reg.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include "mod_lua_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void modlua_struct_sys(lua_State *ls);
void modlua_struct_close(void);

static const char K_BOUND = 0;      /* the Random a replaced structure's generateStructure is handed (the generator's) */
#define RAND_MT "sc.struct.random"
#define VIEW_MT "sc.struct.view"
#define CHUNK_MT "sc.struct.chunk"

static World *g_hook_world;         /* the world a generation hook was called for */
static Primer *g_primer;            /* the chunk a replaced carver runs on, while it runs */
static int g_primer_cx, g_primer_cz, g_primer_type;

/* the world of a dimension: the hook's own, else the server's */
static World *world_of(int dim) {
    if (g_hook_world && g_hook_world->dimension == dim) return g_hook_world;
    return modlua_server_world(dim);
}
/* World.getSeed: the same in every dimension */
static int64_t seed_of(int dim) {
    World *w = world_of(dim);
    if (!w) w = world_of(0);
    if (!w) w = g_game.world;
    if (!w) return 0;
    return w->generator ? w->generator->seed : w->info.seed;
}
static World *need_world_of(lua_State *ls, int idx) {
    int dim = (int)luaL_checknumber(ls, idx);
    World *w = world_of(dim);
    if (!w) luaL_error(ls, "dimension %d is not loaded on the server", dim);
    return w;
}

/* ================================================================== java.util.Random */
typedef struct { JRandom r; } SRand;

static JRandom *check_srand(lua_State *ls, int idx) { return &((SRand *)luaL_checkudata(ls, idx, RAND_MT))->r; }
static int l_r_int(lua_State *ls) {
    JRandom *r = check_srand(ls, 1);
    if (lua_isnumber(ls, 2)) {
        int n = (int)lua_tonumber(ls, 2);
        if (n <= 0) return luaL_error(ls, "bound must be positive");
        lua_pushinteger(ls, jr_next_int_n(r, n));
    } else lua_pushinteger(ls, jr_next_int(r));
    return 1;
}
static int l_r_float(lua_State *ls) { lua_pushnumber(ls, jr_next_float(check_srand(ls, 1))); return 1; }
static int l_r_double(lua_State *ls) { lua_pushnumber(ls, jr_next_double(check_srand(ls, 1))); return 1; }
static int l_r_bool(lua_State *ls) { lua_pushboolean(ls, jr_next_bool(check_srand(ls, 1))); return 1; }
static int l_r_long(lua_State *ls) { lua_pushnumber(ls, (lua_Number)jr_next_long(check_srand(ls, 1))); return 1; }
static int l_r_gaussian(lua_State *ls) { lua_pushnumber(ls, jr_next_gaussian(check_srand(ls, 1))); return 1; }
/* a Java long as Lua has it: a number is a double, exact only to 2^53, so a long that must stay exact (a world seed,
 * a nextLong a mod seeds with) crosses as its two halves - hi signed, lo the unsigned low 32 bits */
static void push_long_parts(lua_State *ls, int64_t v) {
    lua_pushnumber(ls, (lua_Number)(int32_t)(uint32_t)((uint64_t)v >> 32));
    lua_pushnumber(ls, (lua_Number)(uint32_t)(uint64_t)v);
}
static int64_t long_arg(lua_State *ls, int idx) {
    if (lua_isnumber(ls, idx + 1))
        return (int64_t)(((uint64_t)(uint32_t)(int32_t)(int64_t)luaL_checknumber(ls, idx) << 32)
                         | (uint32_t)(int64_t)luaL_checknumber(ls, idx + 1));
    return (int64_t)luaL_checknumber(ls, idx);
}
/* random:long_parts(): nextLong() exactly, as hi, lo */
static int l_r_long_parts(lua_State *ls) { push_long_parts(ls, jr_next_long(check_srand(ls, 1))); return 2; }
/* random:set_seed(seed | hi, lo): Random.setSeed */
static int l_r_set_seed(lua_State *ls) { jr_seed(check_srand(ls, 1), long_arg(ls, 2)); return 0; }

static SRand *new_srand(lua_State *ls) {
    SRand *u = lua_newuserdata(ls, sizeof *u);
    memset(u, 0, sizeof *u);
    luaL_getmetatable(ls, RAND_MT);
    lua_setmetatable(ls, -2);
    return u;
}
/* __sys.random_new() */
static int l_random_new(lua_State *ls) { jr_seed(&new_srand(ls)->r, 0); return 1; }

/* MapGenBase.setupChunkSeed(world seed, rand, x, z), as MapGenBase.generate seeds this.rand for each chunk in range */
static void chunk_seed(JRandom *r, int64_t seed, int cx, int cz) {
    jr_seed(r, seed);
    uint64_t a = (uint64_t)jr_next_long(r), b = (uint64_t)jr_next_long(r);
    jr_seed(r, (int64_t)(((uint64_t)(int64_t)cx * a) ^ ((uint64_t)(int64_t)cz * b) ^ (uint64_t)seed));
}
/* __sys.random_chunk(r, dim, cx, cz): this.rand as MapGenStructure.recursiveGenerate (and findNearestStructurePosBy-
 * Spacing) hand it to canSpawnStructureAtCoords - setupChunkSeed, then the nextInt() it draws first */
static int l_random_chunk(lua_State *ls) {
    JRandom *r = check_srand(ls, 1);
    chunk_seed(r, seed_of((int)luaL_checknumber(ls, 2)), (int)luaL_checknumber(ls, 3), (int)luaL_checknumber(ls, 4));
    (void)jr_next_int(r);
    return 0;
}
/* __sys.random_base(r, dim, cx, cz): setupChunkSeed alone (a replaced carver's recursiveGenerate) */
static int l_random_base(lua_State *ls) {
    chunk_seed(check_srand(ls, 1), seed_of((int)luaL_checknumber(ls, 2)), (int)luaL_checknumber(ls, 3), (int)luaL_checknumber(ls, 4));
    return 0;
}
/* __sys.random_fml(r, dim, cx, cz): GameRegistry.generateWorld's Random for an IWorldGenerator of the chunk (note
 * Java's precedence: nextLong() >> 2 + 1 is a shift by three) */
static int l_random_fml(lua_State *ls) {
    JRandom *r = check_srand(ls, 1);
    int64_t seed = seed_of((int)luaL_checknumber(ls, 2));
    int cx = (int)luaL_checknumber(ls, 3), cz = (int)luaL_checknumber(ls, 4);
    jr_seed(r, seed);
    int64_t xs = jr_next_long(r) >> 3, zs = jr_next_long(r) >> 3;
    jr_seed(r, (int64_t)((uint64_t)xs * (uint64_t)(int64_t)cx + (uint64_t)zs * (uint64_t)(int64_t)cz) ^ seed);
    return 0;
}
/* __sys.random_seed(r, dim): rand.setSeed(world.getSeed()), as MapGenBase.generate begins */
static int l_random_seed(lua_State *ls) {
    jr_seed(check_srand(ls, 1), seed_of((int)luaL_checknumber(ls, 2)));
    return 0;
}
/* __sys.seed(dim) -> World.getSeed as a number (exact up to 2^53), then exactly, as hi, lo */
static int l_seed(lua_State *ls) {
    int64_t seed = seed_of((int)luaL_checknumber(ls, 1));
    lua_pushnumber(ls, (lua_Number)seed);
    push_long_parts(ls, seed);
    return 3;
}
/* World.setRandomSeed(x, z, salt) */
static void world_random_seed(JRandom *r, int64_t seed, int x, int z, int salt) {
    jr_seed(r, (int64_t)((uint64_t)(int64_t)x * 341873128712ULL + (uint64_t)(int64_t)z * 132897987541ULL + (uint64_t)seed
                         + (uint64_t)(int64_t)salt));
}
/* __sys.random_world(r, dim, x, z, salt) */
static int l_random_world(lua_State *ls) {
    world_random_seed(check_srand(ls, 1), seed_of((int)luaL_checknumber(ls, 2)), (int)luaL_checknumber(ls, 3),
                      (int)luaL_checknumber(ls, 4), (int)luaL_checknumber(ls, 5));
    return 0;
}
/* __sys.spaced(dim, cx, cz, spacing, separation, salt, averaged) -> the chunk the spacing grid's cell holding (cx, cz)
 * picks: MapGenScatteredFeature / MapGenVillage.canSpawnStructureAtCoords, the averaged form MapGenEndCity's,
 * StructureOceanMonument's and WoodlandMansion's (and findNearestStructurePosBySpacing for both) */
static int l_spaced(lua_State *ls) {
    int64_t seed = seed_of((int)luaL_checknumber(ls, 1));
    int cx = (int)luaL_checknumber(ls, 2), cz = (int)luaL_checknumber(ls, 3);
    int sp = (int)luaL_checknumber(ls, 4), sep = (int)luaL_checknumber(ls, 5), salt = (int)luaL_checknumber(ls, 6);
    int averaged = lua_toboolean(ls, 7);
    JRandom r;
    if (sp <= 0 || sep < 0 || sep >= sp) return luaL_error(ls, "spacing must be positive and larger than separation");
    if (cx < 0) cx -= sp - 1;
    if (cz < 0) cz -= sp - 1;
    int gx = cx / sp, gz = cz / sp;
    world_random_seed(&r, seed, gx, gz, salt);
    gx *= sp;
    gz *= sp;
    if (averaged) {
        gx += (jr_next_int_n(&r, sp - sep) + jr_next_int_n(&r, sp - sep)) / 2;
        gz += (jr_next_int_n(&r, sp - sep) + jr_next_int_n(&r, sp - sep)) / 2;
    } else {
        gx += jr_next_int_n(&r, sp - sep);
        gz += jr_next_int_n(&r, sp - sep);
    }
    lua_pushinteger(ls, gx);
    lua_pushinteger(ls, gz);
    return 2;
}

/* ================================================================== biomes and the world */
static void push_biome_name(lua_State *ls, int id) {
    char buf[160];
    if (id < 0 || id > 255 || !gen_biomes[id].valid) { lua_pushnil(ls); return; }
    if (gen_biome_mod_registry_name(id, buf, sizeof buf)) lua_pushstring(ls, buf);
    else if (gen_biomes[id].lua || strchr(gen_biomes[id].reg_name, ':')) lua_pushstring(ls, gen_biomes[id].reg_name);
    else lua_pushfstring(ls, "minecraft:%s", gen_biomes[id].reg_name);
}
/* __sys.biome(dim, x, z) -> id, registry name: BiomeProvider.getBiome, what the generator makes there (no chunk read) */
static int l_biome(lua_State *ls) {
    World *w = need_world_of(ls, 1);
    int id = w->generator ? gen_biome_at(w->generator, (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3)) : 1;
    lua_pushinteger(ls, id);
    push_biome_name(ls, id);
    return 2;
}
/* __sys.biome_id(name) -> id or nil */
static int l_biome_id(lua_State *ls) {
    if (lua_isnumber(ls, 1)) { lua_pushvalue(ls, 1); return 1; }
    int id = mods_reg_biome_id(luaL_checkstring(ls, 1));
    if (id < 0) return 0;
    lua_pushinteger(ls, id);
    return 1;
}
/* __sys.biomes_viable(dim, x, z, radius, {ids}) -> BiomeProvider.areBiomesViable */
static int l_biomes_viable(lua_State *ls) {
    World *w = need_world_of(ls, 1);
    int x = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3), radius = (int)luaL_checknumber(ls, 4);
    int allowed[256], n = 0;
    luaL_checktype(ls, 5, LUA_TTABLE);
    for (int i = 1; n < 256; i++) {
        lua_rawgeti(ls, 5, i);
        if (!lua_isnumber(ls, -1)) { lua_pop(ls, 1); break; }
        allowed[n++] = (int)lua_tonumber(ls, -1);
        lua_pop(ls, 1);
    }
    if (!w->generator) { lua_pushboolean(ls, 0); return 1; }
    int x0 = (x - radius) >> 2, z0 = (z - radius) >> 2, x1 = (x + radius) >> 2, z1 = (z + radius) >> 2;
    int wd = x1 - x0 + 1, ht = z1 - z0 + 1, ok = 1;
    int *arr = xmalloc(sizeof(int) * (size_t)(wd * ht));
    gen_provider_biomes_for_generation(w->generator, x0, z0, wd, ht, arr);
    for (int i = 0; i < wd * ht && ok; i++) {
        int found = 0;
        for (int k = 0; k < n; k++) if (allowed[k] == arr[i]) { found = 1; break; }
        if (!found) ok = 0;
    }
    free(arr);
    lua_pushboolean(ls, ok);
    return 1;
}
/* __sys.sea_level(dim): World.getSeaLevel */
static int l_sea_level(lua_State *ls) {
    World *w = world_of((int)luaL_checknumber(ls, 1));
    lua_pushinteger(ls, w && w->generator ? gen_sea_level(w->generator) : 63);
    return 1;
}
/* __sys.chunk_generated(dim, cx, cz): World.isChunkGeneratedAt (findUnexplored) */
static int l_chunk_generated(lua_State *ls) {
    World *w = need_world_of(ls, 1);
    int cx = (int)luaL_checknumber(ls, 2), cz = (int)luaL_checknumber(ls, 3);
    char rd[1100];
    int r = world_get_chunk_if_loaded(w, cx, cz) != NULL;
    if (!r && w->dir[0]) {
        if (w->dimension == 0) snprintf(rd, sizeof rd, "%s/region", w->dir);
        else snprintf(rd, sizeof rd, "%s/DIM%d/region", w->dir, w->dimension);
        r = region_chunk_exists(rd, cx, cz);
    }
    lua_pushboolean(ls, r);
    return 1;
}

/* ================================================================== blocks */
/* a block as a legacy state: "name", "name@meta", or {"name", {property = value, ...}}; props_idx: a properties table
 * that follows a plain name (chunk:set's form), 0 for none. The names are kept in a small cache by their text. */
static struct { char name[96]; uint16_t v; } g_cache[16];
static int g_cache_next;

static uint16_t legacy_of(lua_State *ls, int idx, int props_idx) {
    const char *spec, *bad = NULL;
    char base[160];
    int meta = -1, own_props = 0;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (lua_istable(ls, idx)) {
        lua_rawgeti(ls, idx, 1);
        spec = lua_tostring(ls, -1);
        lua_pop(ls, 1);   /* the table keeps the string */
        if (!spec) { luaL_error(ls, "a block is \"name\", \"name@meta\" or {\"name\", {properties}}"); return 0; }
        lua_rawgeti(ls, idx, 2);
        if (lua_istable(ls, -1)) own_props = lua_gettop(ls); else lua_pop(ls, 1);
    } else spec = luaL_checkstring(ls, idx);
    if (!own_props && !props_idx)
        for (int i = 0; i < 16; i++) if (g_cache[i].name[0] && !strcmp(g_cache[i].name, spec)) return g_cache[i].v;
    const char *at = strchr(spec, '@');
    snprintf(base, sizeof base, "%.*s", (int)(at ? (size_t)(at - spec) : strlen(spec)), spec);
    if (at) meta = atoi(at + 1) & 15;
    const Block *b = block_by_name(base);
    if (!b || (b->id == 0 && strcmp(base, "air") && strcmp(base, "minecraft:air"))) { luaL_error(ls, "no such block \"%s\"", base); return 0; }
    uint16_t v;
    if (meta >= 0) v = LEG(b->id, meta);
    else {
        int pidx = own_props ? own_props : props_idx;
        BState s = pidx ? modlua_with_props(ls, b->default_state, pidx, &bad) : b->default_state;
        if (pidx && bad) { luaL_error(ls, "%s has no property or value \"%s\"", base, bad); return 0; }
        int id = 0, m = block_state_to_legacy(s, &id);
        v = LEG(id, m);
    }
    if (own_props) lua_pop(ls, 1);
    else if (!props_idx && strlen(spec) < sizeof g_cache[0].name) {
        snprintf(g_cache[g_cache_next].name, sizeof g_cache[0].name, "%s", spec);
        g_cache[g_cache_next].v = v;
        g_cache_next = (g_cache_next + 1) & 15;
    }
    return v;
}
static void push_legacy(lua_State *ls, uint16_t v) {
    const Block *b = block_by_id(LEG_ID(v));
    if (b && LEG_ID(v)) push_block_name(ls, b); else lua_pushliteral(ls, "minecraft:air");
    lua_pushinteger(ls, LEG_META(v));
}

/* ================================================================== a replaced carver's chunk (the primer) */
#define PIDX(x, y, z) (((x) & 15) << 12 | ((z) & 15) << 8 | ((y) & 255))
static uint16_t *need_primer(lua_State *ls) {
    if (!g_primer) luaL_error(ls, "a chunk is only there while the carver runs");
    return g_primer->data;
}
/* chunk:set(x, y, z, block [, props]) - chunk-local x, z */
static int l_chunk_set(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    uint16_t v = legacy_of(ls, 5, lua_type(ls, 5) == LUA_TSTRING && lua_istable(ls, 6) ? 6 : 0);
    if (x >= 0 && x < 16 && z >= 0 && z < 16 && y >= 0 && y < 256) p[PIDX(x, y, z)] = v;
    return 0;
}
/* chunk:get(x, y, z) -> name, meta */
static int l_chunk_get(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    push_legacy(ls, x >= 0 && x < 16 && z >= 0 && z < 16 && y >= 0 && y < 256 ? p[PIDX(x, y, z)] : 0);
    return 2;
}
/* chunk:fill(x0, y0, z0, x1, y1, z1, block [, props]) */
static int l_chunk_fill(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int a[6];
    for (int i = 0; i < 6; i++) a[i] = (int)luaL_checknumber(ls, 2 + i);
    uint16_t v = legacy_of(ls, 8, lua_type(ls, 8) == LUA_TSTRING && lua_istable(ls, 9) ? 9 : 0);
    for (int x = a[0] < 0 ? 0 : a[0]; x <= a[3] && x < 16; x++)
        for (int z = a[2] < 0 ? 0 : a[2]; z <= a[5] && z < 16; z++)
            for (int y = a[1] < 0 ? 0 : a[1]; y <= a[4] && y < 256; y++) p[PIDX(x, y, z)] = v;
    return 0;
}
/* chunk:height(x, z) -> the highest y with a block, or -1 */
static int l_chunk_height(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2) & 15, z = (int)luaL_checknumber(ls, 3) & 15;
    for (int y = 255; y >= 0; y--) if (p[PIDX(x, y, z)]) { lua_pushinteger(ls, y); return 1; }
    lua_pushinteger(ls, -1);
    return 1;
}
/* chunk:vanilla(): the engine's own carver of this type on the chunk (InitMapGenEvent.getOriginalGen().generate),
 * drawing from that carver's Random as vanilla's would */
static int l_chunk_vanilla(lua_State *ls) {
    need_primer(ls);
    ChunkGenerator *g = g_hook_world ? g_hook_world->generator : NULL;
    if (!g) return 0;
    if (g_primer_type == EVM_CAVE) carve_caves(g, g_primer_cx, g_primer_cz, g_primer);
    else if (g_primer_type == EVM_RAVINE) carve_ravines(g, g_primer_cx, g_primer_cz, g_primer);
    else if (g_primer_type == EVM_NETHER_CAVE) carve_hell_caves(g, g_primer_cx, g_primer_cz, g_primer);
    return 0;
}

/* ================================================================== a piece's view (StructureComponent's helpers) */
enum { FC_NONE = -1, FC_DOWN = 0, FC_UP = 1, FC_NORTH = 2, FC_SOUTH = 3, FC_WEST = 4, FC_EAST = 5 };
typedef struct { int x0, y0, z0, x1, y1, z1; } SBox;
typedef struct {
    World *w;                       /* NULL once the build returned */
    SBox bb;                        /* the piece's box */
    SBox clip;                      /* the box being generated: the chunk's (x << 4) + 8 .. + 15, y 1 .. 512 */
    int facing, mirror, rotation;   /* coordBaseMode, and the Mirror / Rotation setCoordBaseMode derives */
    JRandom *rand;
} View;

static int box_inside(const SBox *b, int x, int y, int z) {
    return x >= b->x0 && x <= b->x1 && y >= b->y0 && y <= b->y1 && z >= b->z0 && z <= b->z1;
}
static int facing_of(const char *s) {
    if (!s) return FC_NONE;
    if (!strcmp(s, "north")) return FC_NORTH;
    if (!strcmp(s, "south")) return FC_SOUTH;
    if (!strcmp(s, "west")) return FC_WEST;
    if (!strcmp(s, "east")) return FC_EAST;
    if (!strcmp(s, "down")) return FC_DOWN;
    if (!strcmp(s, "up")) return FC_UP;
    return -2;
}
static const char *facing_name(int f) {
    static const char *const n[6] = {"down", "up", "north", "south", "west", "east"};
    return f >= 0 && f < 6 ? n[f] : NULL;
}
/* EnumFacing.getHorizontalIndex (S0 W1 N2 E3), the "O" of a component's NBT */
static int facing_hindex(int f) { return f == FC_SOUTH ? 0 : f == FC_WEST ? 1 : f == FC_NORTH ? 2 : f == FC_EAST ? 3 : -1; }
static int facing_from_hindex(int i) { static const int f[4] = {FC_SOUTH, FC_WEST, FC_NORTH, FC_EAST}; return i >= 0 && i < 4 ? f[i] : FC_NONE; }

/* getXWithOffset / getYWithOffset / getZWithOffset: without a facing, the world's own coordinates */
static int vx(const View *v, int x, int z) {
    switch (v->facing) {
    case FC_NORTH: case FC_SOUTH: return v->bb.x0 + x;
    case FC_WEST: return v->bb.x1 - z;
    case FC_EAST: return v->bb.x0 + z;
    default: return x;
    }
}
static int vy(const View *v, int y) { return v->facing == FC_NONE ? y : y + v->bb.y0; }
static int vz(const View *v, int x, int z) {
    switch (v->facing) {
    case FC_NORTH: return v->bb.z1 - z;
    case FC_SOUTH: return v->bb.z0 + z;
    case FC_WEST: case FC_EAST: return v->bb.z0 + x;
    default: return z;
    }
}

static View *check_view(lua_State *ls) {
    View *v = luaL_checkudata(ls, 1, VIEW_MT);
    if (!v->w) luaL_error(ls, "a piece's view is only there while its build runs");
    return v;
}
/* setBlockState: inside the box being generated, mirrored and rotated as the piece faces, flags 2 */
static void vset(View *v, uint16_t s, int x, int y, int z) {
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz)) return;
    gw_set(v->w, wx, wy, wz, structs_piece_state(s, v->mirror, v->rotation), 2);
}
/* getBlockStateFromPos: air outside the box */
static uint16_t vget(View *v, int x, int y, int z) {
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    return box_inside(&v->clip, wx, wy, wz) ? gw_get(v->w, wx, wy, wz) : 0;
}
static void args6(lua_State *ls, int idx, int a[6]) { for (int i = 0; i < 6; i++) a[i] = (int)luaL_checknumber(ls, idx + i); }

/* view:set(x, y, z, block [, props]) */
static int l_v_set(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    vset(v, legacy_of(ls, 5, lua_type(ls, 5) == LUA_TSTRING && lua_istable(ls, 6) ? 6 : 0), x, y, z);
    return 0;
}
/* view:get(x, y, z) -> name, meta */
static int l_v_get(lua_State *ls) {
    View *v = check_view(ls);
    push_legacy(ls, vget(v, (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3), (int)luaL_checknumber(ls, 4)));
    return 2;
}
/* view:fill(x0, y0, z0, x1, y1, z1, boundary [, inside [, existing_only]]): fillWithBlocks */
static int l_v_fill(lua_State *ls) {
    View *v = check_view(ls);
    int a[6];
    args6(ls, 2, a);
    uint16_t outer = legacy_of(ls, 8, 0), inner = lua_isnoneornil(ls, 9) ? outer : legacy_of(ls, 9, 0);
    int existing = lua_toboolean(ls, 10);
    for (int y = a[1]; y <= a[4]; y++)
        for (int x = a[0]; x <= a[3]; x++)
            for (int z = a[2]; z <= a[5]; z++) {
                if (existing && vget(v, x, y, z) == 0) continue;
                vset(v, y == a[1] || y == a[4] || x == a[0] || x == a[3] || z == a[2] || z == a[5] ? outer : inner, x, y, z);
            }
    return 0;
}
/* view:fill_air(x0, y0, z0, x1, y1, z1): fillWithAir */
static int l_v_fill_air(lua_State *ls) {
    View *v = check_view(ls);
    int a[6];
    args6(ls, 2, a);
    for (int y = a[1]; y <= a[4]; y++)
        for (int x = a[0]; x <= a[3]; x++)
            for (int z = a[2]; z <= a[5]; z++) vset(v, 0, x, y, z);
    return 0;
}
/* view:random_fill(chance, x0, y0, z0, x1, y1, z1, boundary [, inside [, existing_only [, sky]]]): generateMaybeBox -
 * a position is skipped when rand.nextFloat() > chance, and with sky > 0 when the sky light above it reaches sky */
static int l_v_random_fill(lua_State *ls) {
    View *v = check_view(ls);
    float chance = (float)luaL_checknumber(ls, 2);
    int a[6];
    args6(ls, 3, a);
    uint16_t outer = legacy_of(ls, 9, 0), inner = lua_isnoneornil(ls, 10) ? outer : legacy_of(ls, 10, 0);
    int existing = lua_toboolean(ls, 11), sky = (int)luaL_optnumber(ls, 12, 0);
    for (int y = a[1]; y <= a[4]; y++)
        for (int x = a[0]; x <= a[3]; x++)
            for (int z = a[2]; z <= a[5]; z++) {
                if (jr_next_float(v->rand) > chance) continue;
                if (existing && vget(v, x, y, z) == 0) continue;
                if (sky > 0) {
                    int wx = vx(v, x, z), wy = vy(v, y + 1), wz = vz(v, x, z);
                    int light = box_inside(&v->clip, wx, wy, wz) ? gw_light_sky(v->w, wx, wy, wz) : 15;
                    if (light >= sky) continue;
                }
                vset(v, y == a[1] || y == a[4] || x == a[0] || x == a[3] || z == a[2] || z == a[5] ? outer : inner, x, y, z);
            }
    return 0;
}
/* view:random_place(chance, x, y, z, block): randomlyPlaceBlock */
static int l_v_random_place(lua_State *ls) {
    View *v = check_view(ls);
    float chance = (float)luaL_checknumber(ls, 2);
    int x = (int)luaL_checknumber(ls, 3), y = (int)luaL_checknumber(ls, 4), z = (int)luaL_checknumber(ls, 5);
    uint16_t s = legacy_of(ls, 6, 0);
    if (jr_next_float(v->rand) < chance) vset(v, s, x, y, z);
    return 0;
}
/* view:rare_fill(x0, y0, z0, x1, y1, z1, block [, existing_only]): randomlyRareFillWithBlocks, the ellipsoid */
static int l_v_rare_fill(lua_State *ls) {
    View *v = check_view(ls);
    int a[6];
    args6(ls, 2, a);
    uint16_t s = legacy_of(ls, 8, 0);
    int existing = lua_toboolean(ls, 9);
    float f = (float)(a[3] - a[0] + 1), f2 = (float)(a[4] - a[1] + 1), f3 = (float)(a[5] - a[2] + 1);
    float f4 = (float)a[0] + f / 2.0f, f5 = (float)a[2] + f3 / 2.0f;
    for (int y = a[1]; y <= a[4]; y++) {
        float f6 = (float)(y - a[1]) / f2;
        for (int x = a[0]; x <= a[3]; x++) {
            float f7 = ((float)x - f4) / (f * 0.5f);
            for (int z = a[2]; z <= a[5]; z++) {
                float f9 = ((float)z - f5) / (f3 * 0.5f);
                if (existing && vget(v, x, y, z) == 0) continue;
                float f8 = f7 * f7 + f6 * f6 + f9 * f9;
                if (f8 <= 1.05f) vset(v, s, x, y, z);
            }
        }
    }
    return 0;
}
/* view:clear_up(x, y, z): clearCurrentPositionBlocksUpwards */
static int l_v_clear_up(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz)) return 0;
    while (!gw_is_air(v->w, wx, wy, wz) && wy < 255) gw_set(v->w, wx, wy++, wz, 0, 2);
    return 0;
}
/* view:fill_down(x, y, z, block): replaceAirAndLiquidDownwards */
static int l_v_fill_down(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    uint16_t s = legacy_of(ls, 5, 0);
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz)) return 0;
    while ((gw_is_air(v->w, wx, wy, wz) || gen_mat_liquid(gw_mat(v->w, wx, wy, wz))) && wy > 1) gw_set(v->w, wx, wy--, wz, s, 2);
    return 0;
}
/* view:chest(x, y, z, loot_table) -> placed: generateChest - a chest facing as BlockChest.correctFacing turns it, its
 * loot table and rand.nextLong() as the seed; nothing where a chest is already */
static int l_v_chest(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    const char *loot = luaL_checkstring(ls, 5);
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz) || gw_id(v->w, wx, wy, wz) == B_CHEST) { lua_pushboolean(ls, 0); return 1; }
    gw_set(v->w, wx, wy, wz, LEG(B_CHEST, structs_chest_meta(v->w, wx, wy, wz)), 2);
    gw_set_loot_table(v->w, wx, wy, wz, loot, jr_next_long(v->rand));
    lua_pushboolean(ls, 1);
    return 1;
}
/* view:dispenser(x, y, z, facing, loot_table) -> placed: createDispenser */
static int l_v_dispenser(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    int f = facing_of(luaL_checkstring(ls, 5));
    const char *loot = luaL_checkstring(ls, 6);
    if (f < 0) return luaL_error(ls, "a facing is down, up, north, south, west or east");
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz) || gw_id(v->w, wx, wy, wz) == 23) { lua_pushboolean(ls, 0); return 1; }
    vset(v, LEG(23, f), x, y, z);
    gw_set_loot_table(v->w, wx, wy, wz, loot, jr_next_long(v->rand));
    lua_pushboolean(ls, 1);
    return 1;
}
/* view:spawner(x, y, z, entity) -> placed: a mob spawner (MobSpawnerBaseLogic.setEntityId) */
static int l_v_spawner(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    const char *ent = luaL_checkstring(ls, 5);
    int wx = vx(v, x, z), wy = vy(v, y), wz = vz(v, x, z);
    if (!box_inside(&v->clip, wx, wy, wz)) { lua_pushboolean(ls, 0); return 1; }
    gw_set(v->w, wx, wy, wz, LEG(52, 0), 2);
    gw_set_spawner_entity(v->w, wx, wy, wz, ent);
    lua_pushboolean(ls, 1);
    return 1;
}
/* view:average_ground_level() -> y or -1: Village.getAverageGroundLevel over the piece's columns in the box being
 * generated (WorldProvider.getAverageGroundLevel - 1 at least) */
static int l_v_average_ground(lua_State *ls) {
    View *v = check_view(ls);
    ChunkGenerator *g = v->w->generator;
    int avg = g && g->world_type == WT_FLAT ? 4 : (g ? g->sea_level : 63) + 1;
    int sum = 0, n = 0;
    for (int z = v->bb.z0; z <= v->bb.z1; z++)
        for (int x = v->bb.x0; x <= v->bb.x1; x++) {
            if (!box_inside(&v->clip, x, 64, z)) continue;
            int t = gw_top_solid_or_liquid(v->w, x, z);
            sum += t > avg - 1 ? t : avg - 1;
            n++;
        }
    lua_pushinteger(ls, n ? sum / n : -1);
    return 1;
}
/* view:liquid() -> isLiquidInStructureBoundingBox: liquid on the faces of the piece's box grown by one, within the
 * box being generated */
static int l_v_liquid(lua_State *ls) {
    View *v = check_view(ls);
    const SBox *b = &v->bb, *c = &v->clip;
    int x0 = b->x0 - 1 > c->x0 ? b->x0 - 1 : c->x0, y0 = b->y0 - 1 > c->y0 ? b->y0 - 1 : c->y0;
    int z0 = b->z0 - 1 > c->z0 ? b->z0 - 1 : c->z0, x1 = b->x1 + 1 < c->x1 ? b->x1 + 1 : c->x1;
    int y1 = b->y1 + 1 < c->y1 ? b->y1 + 1 : c->y1, z1 = b->z1 + 1 < c->z1 ? b->z1 + 1 : c->z1;
    World *w = v->w;
    int r = 0;
    for (int x = x0; x <= x1 && !r; x++)
        for (int z = z0; z <= z1 && !r; z++)
            r = gen_mat_liquid(gw_mat(w, x, y0, z)) || gen_mat_liquid(gw_mat(w, x, y1, z));
    for (int x = x0; x <= x1 && !r; x++)
        for (int y = y0; y <= y1 && !r; y++)
            r = gen_mat_liquid(gw_mat(w, x, y, z0)) || gen_mat_liquid(gw_mat(w, x, y, z1));
    for (int z = z0; z <= z1 && !r; z++)
        for (int y = y0; y <= y1 && !r; y++)
            r = gen_mat_liquid(gw_mat(w, x0, y, z)) || gen_mat_liquid(gw_mat(w, x1, y, z));
    lua_pushboolean(ls, r);
    return 1;
}
/* view:inside(x, y, z): the piece-local position is in the box being generated */
static int l_v_inside(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    lua_pushboolean(ls, box_inside(&v->clip, vx(v, x, z), vy(v, y), vz(v, x, z)));
    return 1;
}
/* view:to_world(x, y, z) -> the world's x, y, z */
static int l_v_to_world(lua_State *ls) {
    View *v = check_view(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    lua_pushinteger(ls, vx(v, x, z));
    lua_pushinteger(ls, vy(v, y));
    lua_pushinteger(ls, vz(v, x, z));
    return 3;
}
/* view:offset(dx, dy, dz): StructureComponent.offset - the piece's box moves (and is saved moved) */
static int l_v_offset(lua_State *ls) {
    View *v = check_view(ls);
    int dx = (int)luaL_checknumber(ls, 2), dy = (int)luaL_checknumber(ls, 3), dz = (int)luaL_checknumber(ls, 4);
    v->bb.x0 += dx; v->bb.x1 += dx; v->bb.y0 += dy; v->bb.y1 += dy; v->bb.z0 += dz; v->bb.z1 += dz;
    return 0;
}

static void push_box(lua_State *ls, const SBox *b) {
    const int a[6] = {b->x0, b->y0, b->z0, b->x1, b->y1, b->z1};
    lua_createtable(ls, 6, 0);
    for (int i = 0; i < 6; i++) { lua_pushinteger(ls, a[i]); lua_rawseti(ls, -2, i + 1); }
}
static int to_box(lua_State *ls, int idx, SBox *b) {
    int a[6];
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (!lua_istable(ls, idx)) return 0;
    for (int i = 0; i < 6; i++) {
        lua_rawgeti(ls, idx, i + 1);
        if (!lua_isnumber(ls, -1)) { lua_pop(ls, 1); return 0; }
        a[i] = (int)lua_tonumber(ls, -1);
        lua_pop(ls, 1);
    }
    b->x0 = a[0]; b->y0 = a[1]; b->z0 = a[2]; b->x1 = a[3]; b->y1 = a[4]; b->z1 = a[5];
    return 1;
}

/* view.random, view.box, view.x, view.z: the fields in its environment table, after the methods */
static int l_v_index(lua_State *ls) {
    lua_pushvalue(ls, 2);
    lua_rawget(ls, lua_upvalueindex(1));
    if (!lua_isnil(ls, -1)) return 1;
    lua_pop(ls, 1);
    lua_getfenv(ls, 1);
    lua_pushvalue(ls, 2);
    lua_rawget(ls, -2);
    return 1;
}

/* __sys.view(dim, piece box, facing, clip box, random, cx, cz) -> the view a piece's build is handed */
static int l_view(lua_State *ls) {
    World *w = need_world_of(ls, 1);
    SBox bb, clip;
    if (!to_box(ls, 2, &bb) || !to_box(ls, 4, &clip)) return luaL_error(ls, "a box is {x0, y0, z0, x1, y1, z1}");
    int f = facing_of(lua_tostring(ls, 3));
    JRandom *r = check_srand(ls, 5);
    View *v = lua_newuserdata(ls, sizeof *v);
    memset(v, 0, sizeof *v);
    v->w = w;
    v->bb = bb;
    v->clip = clip;
    v->facing = f < FC_NORTH ? FC_NONE : f;
    v->rand = r;
    /* StructureComponent.setCoordBaseMode */
    switch (v->facing) {
    case FC_SOUTH: v->mirror = 1; v->rotation = 0; break;     /* LEFT_RIGHT */
    case FC_WEST: v->mirror = 1; v->rotation = 1; break;      /* LEFT_RIGHT, CLOCKWISE_90 */
    case FC_EAST: v->mirror = 0; v->rotation = 1; break;      /* CLOCKWISE_90 */
    default: v->mirror = 0; v->rotation = 0; break;
    }
    luaL_getmetatable(ls, VIEW_MT);
    lua_setmetatable(ls, -2);
    lua_createtable(ls, 0, 4);
    lua_pushvalue(ls, 5); lua_setfield(ls, -2, "random");
    lua_pushvalue(ls, 4); lua_setfield(ls, -2, "box");
    lua_pushvalue(ls, 6); lua_setfield(ls, -2, "x");
    lua_pushvalue(ls, 7); lua_setfield(ls, -2, "z");
    lua_setfenv(ls, -2);
    return 1;
}
/* __sys.view_done(view) -> the piece's box as the build left it; the view stops working */
static int l_view_done(lua_State *ls) {
    View *v = luaL_checkudata(ls, 1, VIEW_MT);
    v->w = NULL;
    v->rand = NULL;
    push_box(ls, &v->bb);
    return 1;
}

/* ================================================================== MapGenStructureData: <dimension>/data/<Name>.dat */

/* __sys.data_path(dim, name) -> the dimension's data/<name>.dat and whether the world is read-only, or nil for a world
 * that has no directory. Forge's MapGenStructure.initializeStructureData keeps the data in World.getPerWorldStorage,
 * whose WorldSpecificSaveHandler puts it under the dimension's own folder (getChunkSaveLocation()/data: <world>/data
 * for the overworld, <world>/DIM<n>/data for another) - not vanilla's world.loadData, shared by every dimension */
static int l_data_path(lua_State *ls) {
    World *w = world_of((int)luaL_checknumber(ls, 1));
    const char *name = luaL_checkstring(ls, 2);
    if (!w || !w->dir[0]) return 0;
    if (w->dimension == 0) lua_pushfstring(ls, "%s/data/%s.dat", w->dir, name);
    else lua_pushfstring(ls, "%s/DIM%d/data/%s.dat", w->dir, w->dimension, name);
    lua_pushboolean(ls, w->read_only);
    return 2;
}

static Nbt *int_array(const char *name, const SBox *b) {
    Nbt *t = nbt_new(TAG_INT_ARRAY, name);
    t->ints = xmalloc(sizeof(int32_t) * 6);
    t->count = 6;
    t->ints[0] = b->x0; t->ints[1] = b->y0; t->ints[2] = b->z0; t->ints[3] = b->x1; t->ints[4] = b->y1; t->ints[5] = b->z1;
    return t;
}
/* the mod's own data (a table at idx) into compound t, past the keys vanilla's own fields take */
static void merge_data(lua_State *ls, int idx, Nbt *t, const char *const *reserved) {
    if (!lua_istable(ls, idx)) return;
    Nbt *d = modlua_to_nbt(ls, idx, "data");
    if (!d) return;
    for (int i = 0; i < d->count; i++) {
        Nbt *c = d->children[i];
        int skip = !c || !c->name;
        for (const char *const *r = reserved; *r && !skip; r++) skip = !strcmp(c->name, *r);
        if (skip) nbt_free(c);
        else nbt_add(t, c);
    }
    d->count = 0;
    nbt_free(d);
}
static const char *const START_KEYS[] = {"id", "ChunkX", "ChunkZ", "BB", "Children", NULL};
static const char *const PIECE_KEYS[] = {"id", "BB", "O", "GD", NULL};

/* StructureComponent.createStructureBaseNBT for the piece table at idx */
static Nbt *piece_nbt(lua_State *ls, int idx) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    SBox b;
    nbt_set_string(t, "id", tstr(ls, idx, "type", "?"));
    lua_getfield(ls, idx, "box");
    if (to_box(ls, -1, &b)) nbt_add(t, int_array("BB", &b));
    lua_pop(ls, 1);
    lua_getfield(ls, idx, "facing");
    nbt_set_int(t, TAG_INT, "O", facing_hindex(facing_of(lua_tostring(ls, -1))));
    lua_pop(ls, 1);
    nbt_set_int(t, TAG_INT, "GD", (int)tnum(ls, idx, "depth", 0));
    lua_getfield(ls, idx, "data");
    merge_data(ls, lua_gettop(ls), t, PIECE_KEYS);   /* writeStructureToNBT */
    lua_pop(ls, 1);
    return t;
}

/* __sys.struct_write(path, starts): MapStorage.saveData of a MapGenStructureData - {data: {Features: {"[x,z]":
 * writeStructureComponentsToNBT}}}, gzipped, written at once as MapStorage writes it; each start {x, z, id, box,
 * pieces, data} */
static int l_struct_write(lua_State *ls) {
    const char *path = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TTABLE);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_add(root, nbt_new(TAG_COMPOUND, "data"));
    Nbt *features = nbt_add(data, nbt_new(TAG_COMPOUND, "Features"));
    for (int i = 1;; i++) {
        lua_rawgeti(ls, 2, i);
        if (!lua_istable(ls, -1)) { lua_pop(ls, 1); break; }
        int s = lua_gettop(ls);
        int cx = (int)tnum(ls, s, "x", 0), cz = (int)tnum(ls, s, "z", 0);
        char key[32];
        SBox b;
        snprintf(key, sizeof key, "[%d,%d]", cx, cz);   /* MapGenStructureData.formatChunkCoords */
        Nbt *t = nbt_new(TAG_COMPOUND, key);
        nbt_set_string(t, "id", tstr(ls, s, "id", "?"));
        nbt_set_int(t, TAG_INT, "ChunkX", cx);
        nbt_set_int(t, TAG_INT, "ChunkZ", cz);
        lua_getfield(ls, s, "box");
        if (to_box(ls, -1, &b)) nbt_add(t, int_array("BB", &b));
        lua_pop(ls, 1);
        Nbt *children = nbt_add(t, nbt_new(TAG_LIST, "Children"));
        children->list_type = TAG_COMPOUND;
        lua_getfield(ls, s, "pieces");
        if (lua_istable(ls, -1)) {
            int pl = lua_gettop(ls);
            for (int k = 1;; k++) {
                lua_rawgeti(ls, pl, k);
                if (!lua_istable(ls, -1)) { lua_pop(ls, 1); break; }
                nbt_add(children, piece_nbt(ls, lua_gettop(ls)));
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        lua_getfield(ls, s, "data");
        merge_data(ls, lua_gettop(ls), t, START_KEYS);   /* StructureStart.writeToNBT */
        lua_pop(ls, 1);
        nbt_add(features, t);
        lua_pop(ls, 1);
    }
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; dir_create_all(dir); }   /* SaveHandler makes <world>/data with the world */
    int ok = nbt_save_gzip(path, root);
    if (!ok) log_warn("structures: could not write %s", path);
    nbt_free(root);
    lua_pushboolean(ls, ok);
    return 1;
}

/* the keys of compound t past the reserved ones, as a table */
static void push_rest(lua_State *ls, const Nbt *t, const char *const *reserved) {
    Nbt tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.type = TAG_COMPOUND;
    tmp.children = xmalloc(sizeof(Nbt *) * (size_t)(t->count + 1));
    for (int i = 0; i < t->count; i++) {
        Nbt *c = t->children[i];
        int skip = !c || !c->name;
        for (const char *const *r = reserved; *r && !skip; r++) skip = !strcmp(c->name, *r);
        if (!skip) tmp.children[tmp.count++] = c;
    }
    modlua_push_nbt(ls, &tmp);
    free(tmp.children);
}
static void push_bb(lua_State *ls, const Nbt *t) {
    Nbt *bb = nbt_get(t, "BB");
    if (bb && bb->type == TAG_INT_ARRAY && bb->count == 6) {
        lua_createtable(ls, 6, 0);
        for (int i = 0; i < 6; i++) { lua_pushinteger(ls, bb->ints[i]); lua_rawseti(ls, -2, i + 1); }
    } else lua_pushnil(ls);
}

/* __sys.struct_read(path) -> the starts in the file (MapGenStructureIO.getStructureStart for each compound of
 * Features with ChunkX and ChunkZ), or nil when there is no file */
static int l_struct_read(lua_State *ls) {
    const char *path = luaL_checkstring(ls, 1);
    if (!file_exists(path)) return 0;
    Nbt *root = nbt_load_gzip(path);
    if (!root) { log_warn("structures: could not read %s", path); return 0; }
    Nbt *data = nbt_get(root, "data");
    Nbt *features = data ? nbt_get(data, "Features") : NULL;
    lua_newtable(ls);
    int n = 0, count = features && features->type == TAG_COMPOUND ? features->count : 0;
    /* initializeStructureData walks Features' keySet: the NBTTagCompound's HashMap, filled in the file's order */
    int32_t *hash = xmalloc(sizeof(int32_t) * (size_t)(count + 1));
    const char **keys = xmalloc(sizeof(char *) * (size_t)(count + 1));
    int *perm = xmalloc(sizeof(int) * (size_t)(count + 1));
    for (int i = 0; i < count; i++) {
        keys[i] = features->children[i] && features->children[i]->name ? features->children[i]->name : "";
        hash[i] = java_string_hash(keys[i]);
    }
    if (count) java_hashmap_order_keys(hash, keys, count, perm);
    for (int pi = 0; pi < count; pi++) {
        const Nbt *t = features->children[perm[pi]];
        if (!t || t->type != TAG_COMPOUND || !nbt_get(t, "ChunkX") || !nbt_get(t, "ChunkZ")) continue;
        lua_createtable(ls, 0, 6);
        lua_pushstring(ls, nbt_string(t, "id", "")); lua_setfield(ls, -2, "id");
        lua_pushinteger(ls, (int)nbt_int(t, "ChunkX", 0)); lua_setfield(ls, -2, "x");
        lua_pushinteger(ls, (int)nbt_int(t, "ChunkZ", 0)); lua_setfield(ls, -2, "z");
        push_bb(ls, t); lua_setfield(ls, -2, "box");
        lua_newtable(ls);
        Nbt *ch = nbt_get(t, "Children");
        for (int k = 0, m = 0; ch && ch->type == TAG_LIST && k < ch->count; k++) {
            const Nbt *p = ch->children[k];
            if (!p || p->type != TAG_COMPOUND) continue;
            lua_createtable(ls, 0, 5);
            lua_pushstring(ls, nbt_string(p, "id", "")); lua_setfield(ls, -2, "type");
            push_bb(ls, p); lua_setfield(ls, -2, "box");
            const char *fn = facing_name(facing_from_hindex((int)nbt_int(p, "O", -1)));
            if (fn) { lua_pushstring(ls, fn); lua_setfield(ls, -2, "facing"); }
            lua_pushinteger(ls, (int)nbt_int(p, "GD", 0)); lua_setfield(ls, -2, "depth");
            push_rest(ls, p, PIECE_KEYS); lua_setfield(ls, -2, "data");
            lua_rawseti(ls, -2, ++m);
        }
        lua_setfield(ls, -2, "pieces");
        push_rest(ls, t, START_KEYS); lua_setfield(ls, -2, "data");
        lua_rawseti(ls, -2, ++n);
    }
    free(hash);
    free(keys);
    free(perm);
    nbt_free(root);
    return 1;
}

/* ================================================================== structureMap's order */
/* __sys.order_new() -> the structure map's key order (gen.h GenStructOrder, fastutil's Long2ObjectOpenHashMap as the
 * vanilla structures' maps are emulated); :put(x, z) as recursiveGenerate / initializeStructureData put a start,
 * :list() -> {x1, z1, x2, z2, ...} in structureMap.values()' order */
#define ORDER_MT "sc.struct.order"
static GenStructOrder **order_check(lua_State *ls) { return (GenStructOrder **)luaL_checkudata(ls, 1, ORDER_MT); }
static int l_order_new(lua_State *ls) {
    GenStructOrder **o = lua_newuserdata(ls, sizeof *o);
    *o = gen_struct_order_new();
    luaL_getmetatable(ls, ORDER_MT);
    lua_setmetatable(ls, -2);
    return 1;
}
static int l_order_put(lua_State *ls) {
    gen_struct_order_put(*order_check(ls), (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3));
    return 0;
}
static int l_order_list(lua_State *ls) {
    GenStructOrder *o = *order_check(ls);
    int n = gen_struct_order_size(o);
    int *xz = xmalloc(sizeof(int) * 2 * (size_t)(n > 0 ? n : 1));
    n = gen_struct_order_list(o, xz, n);
    lua_createtable(ls, n * 2, 0);
    for (int i = 0; i < n * 2; i++) { lua_pushinteger(ls, xz[i]); lua_rawseti(ls, -2, i + 1); }
    free(xz);
    return 1;
}
static int l_order_gc(lua_State *ls) {
    GenStructOrder **o = order_check(ls);
    gen_struct_order_free(*o);
    *o = NULL;
    return 0;
}

/* ================================================================== the engine's way in */

/* the own structures' dimensions, and their weights in each (registerWorldGenerator's modGenerationWeight) */
#define MAX_DIMS 64
#define MAX_WEIGHTS 64
static int g_own_dims[MAX_DIMS], g_own_ndims;
static struct { int dim, weight; } g_own_w[MAX_WEIGHTS];
static int g_own_nw;

/* mods.c: the distinct weights of the own structures in w's dimension, lightest first */
static int gen_weights(const World *w, int *out, int max) {
    int n = 0;
    if (!w || w->is_remote) return 0;
    for (int i = 0; i < g_own_nw; i++) {
        if (g_own_w[i].dim != w->dimension) continue;
        int wt = g_own_w[i].weight, at = n;
        if (n >= max) break;
        while (at > 0 && out[at - 1] > wt) { out[at] = out[at - 1]; at--; }
        out[at] = wt;
        n++;
    }
    return n;
}
/* GameRegistry.generateWorld reaching the own structures of one weight: the chunk's share of them */
static void gen_run(World *w, int cx, int cz, int weight) {
    if (!L || !w) return;
    mods_lock();
    World *prev = g_hook_world;
    g_hook_world = w;
    if (modlua_glue_fn("struct_generate")) {
        lua_pushinteger(L, w->dimension);
        lua_pushinteger(L, cx);
        lua_pushinteger(L, cz);
        lua_pushinteger(L, weight);
        modlua_glue_call(4, 0);
    }
    g_hook_world = prev;
    mods_unlock();
}
/* /locate: the own structure of that name */
static int locate(World *w, const char *name, int x, int z, int *ox, int *oz) {
    int r = -2;
    if (!L || !g_own_ndims || !w) return -2;
    mods_lock();
    World *prev = g_hook_world;
    g_hook_world = w;
    if (modlua_glue_fn("struct_locate")) {
        lua_pushinteger(L, w->dimension);
        lua_pushstring(L, name);
        lua_pushinteger(L, x);
        lua_pushinteger(L, z);
        modlua_glue_call(4, 3);
        r = lua_isnumber(L, -3) ? (int)lua_tonumber(L, -3) : -2;
        if (r == 1 && ox) *ox = (int)lua_tonumber(L, -2);
        if (r == 1 && oz) *oz = (int)lua_tonumber(L, -1);
        lua_pop(L, 3);
    }
    g_hook_world = prev;
    mods_unlock();
    return r;
}

/* __sys.struct_own(dim, weight): the dimension has an own structure of that weight */
static int l_struct_own(lua_State *ls) {
    int dim = (int)luaL_checknumber(ls, 1), weight = (int)luaL_optnumber(ls, 2, 0), have = 0;
    for (int i = 0; i < g_own_nw; i++) if (g_own_w[i].dim == dim && g_own_w[i].weight == weight) have = 1;
    if (!have) {
        if (g_own_nw >= MAX_WEIGHTS) return luaL_error(ls, "structures of too many weights");
        g_own_w[g_own_nw].dim = dim;
        g_own_w[g_own_nw++].weight = weight;
    }
    mods_lua_generators(gen_weights, gen_run);
    g_cmd_locate_hook = locate;
    for (int i = 0; i < g_own_ndims; i++) if (g_own_dims[i] == dim) return 0;
    if (g_own_ndims >= MAX_DIMS) return luaL_error(ls, "structures in too many dimensions");
    g_own_dims[g_own_ndims++] = dim;
    return 0;
}

/* InitMapGenEvent's replacements: per EVM_* type, the dimensions (every one of a generator's kind when none listed) */
#define EVM_COUNT 11
static struct { int on, ndims, dims[16]; } g_rep[EVM_COUNT];
static int g_hooked;
static unsigned (*g_prev_mask)(void);
static unsigned (*g_prev_map_gens)(World *w, int kind);
static void (*g_prev_carve)(World *w, int type, int cx, int cz, Primer *p);
static int (*g_prev_structure)(World *w, int type, int op, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                               int *ox, int *oy, int *oz);

static int rep_mine(const World *w, int type) {
    if (!w || !g_hooked || type < 0 || type >= EVM_COUNT || !g_rep[type].on) return 0;
    if (!g_rep[type].ndims) return 1;
    for (int i = 0; i < g_rep[type].ndims; i++) if (g_rep[type].dims[i] == w->dimension) return 1;
    return 0;
}
/* the InitMapGenEvent types each generator posts: ChunkGeneratorOverworld's, ChunkGeneratorHell's, ChunkGeneratorEnd's */
static int kind_posts(int kind, int type) {
    switch (kind) {
    case GEN_OVERWORLD:
        return type == EVM_CAVE || type == EVM_MINESHAFT || type == EVM_RAVINE || type == EVM_SCATTERED_FEATURE
            || type == EVM_STRONGHOLD || type == EVM_VILLAGE || type == EVM_OCEAN_MONUMENT || type == EVM_WOODLAND_MANSION;
    case GEN_HELL: return type == EVM_NETHER_BRIDGE || type == EVM_NETHER_CAVE;
    case GEN_END: return type == EVM_END_CITY;
    default: return 0;
    }
}

static unsigned my_mask(void) {
    unsigned m = g_prev_mask ? g_prev_mask() : 0;
    return g_hooked ? m | 1u << GEV_INIT_MAPGEN : m;
}
static unsigned my_map_gens(World *w, int kind) {
    unsigned bits = g_prev_map_gens ? g_prev_map_gens(w, kind) : 0;
    for (int t = 0; t < EVM_COUNT; t++) if (kind_posts(kind, t) && rep_mine(w, t)) bits |= 1u << t;
    return bits;
}
static void my_carve(World *w, int type, int cx, int cz, Primer *p) {
    if (!rep_mine(w, type) || !L) { if (g_prev_carve) g_prev_carve(w, type, cx, cz, p); return; }
    mods_lock();
    World *prev = g_hook_world;
    Primer *pp = g_primer;
    int pcx = g_primer_cx, pcz = g_primer_cz, pt = g_primer_type;
    g_hook_world = w;
    g_primer = p;
    g_primer_cx = cx; g_primer_cz = cz; g_primer_type = type;
    if (modlua_glue_fn("struct_carve")) {
        lua_pushinteger(L, w->dimension);
        lua_pushinteger(L, type);
        lua_pushinteger(L, cx);
        lua_pushinteger(L, cz);
        modlua_glue_call(4, 0);
    }
    g_primer = pp;
    g_primer_cx = pcx; g_primer_cz = pcz; g_primer_type = pt;
    g_hook_world = prev;
    mods_unlock();
}
static int my_structure(World *w, int type, int op, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                        int *ox, int *oy, int *oz) {
    int res = 0;
    if (!rep_mine(w, type) || !L) return g_prev_structure ? g_prev_structure(w, type, op, r, cx, cz, x, y, z, flag, ox, oy, oz) : 0;
    mods_lock();
    World *prev = g_hook_world;
    g_hook_world = w;
    if (modlua_glue_fn("struct_op")) {
        SRand *bound = NULL;
        lua_pushinteger(L, w->dimension);
        lua_pushinteger(L, type);
        lua_pushinteger(L, op);
        if (r) {
            /* the generator's Random, handed over and taken back (generateStructure draws from it, as vanilla's) */
            reg_get(&K_BOUND);
            bound = lua_touserdata(L, -1);
            if (bound) bound->r = *r;
        } else lua_pushnil(L);
        lua_pushinteger(L, cx);
        lua_pushinteger(L, cz);
        lua_pushinteger(L, x);
        lua_pushinteger(L, y);
        lua_pushinteger(L, z);
        lua_pushboolean(L, flag);
        modlua_glue_call(10, 4);
        if (bound && r) *r = bound->r;
        res = lua_isnumber(L, -4) ? (int)lua_tonumber(L, -4) : lua_toboolean(L, -4);
        if (ox) *ox = (int)lua_tonumber(L, -3);
        if (oy) *oy = (int)lua_tonumber(L, -2);
        if (oz) *oz = (int)lua_tonumber(L, -1);
        lua_pop(L, 4);
    }
    g_hook_world = prev;
    mods_unlock();
    return res;
}

/* the hooks made ours, what was there kept to pass the rest on to: when the first replacement is registered, and again
 * at "ready" and as a world loads, in case the Forge layer set its own since */
static void chain(void) {
    if (!g_hooked) return;
    if (g_gen_event_mask_hook != my_mask) { g_prev_mask = g_gen_event_mask_hook; g_gen_event_mask_hook = my_mask; }
    if (g_gen_map_gens_hook != my_map_gens) { g_prev_map_gens = g_gen_map_gens_hook; g_gen_map_gens_hook = my_map_gens; }
    if (g_gen_map_gen_carve_hook != my_carve) { g_prev_carve = g_gen_map_gen_carve_hook; g_gen_map_gen_carve_hook = my_carve; }
    if (g_gen_map_gen_structure_hook != my_structure) {
        g_prev_structure = g_gen_map_gen_structure_hook;
        g_gen_map_gen_structure_hook = my_structure;
    }
}
static int l_struct_chain(lua_State *ls) { (void)ls; chain(); return 0; }

/* __sys.struct_replace(type, {dims} | nil) */
static int l_struct_replace(lua_State *ls) {
    int type = (int)luaL_checknumber(ls, 1);
    if (type < 0 || type >= EVM_COUNT) return luaL_error(ls, "no map generator %d", type);
    g_rep[type].on = 1;
    g_rep[type].ndims = 0;
    if (lua_istable(ls, 2))
        for (int i = 1; g_rep[type].ndims < 16; i++) {
            lua_rawgeti(ls, 2, i);
            if (!lua_isnumber(ls, -1)) { lua_pop(ls, 1); break; }
            g_rep[type].dims[g_rep[type].ndims++] = (int)lua_tonumber(ls, -1);
            lua_pop(ls, 1);
        }
    g_hooked = 1;
    chain();
    return 0;
}

/* ================================================================== install */
static void set_fns(lua_State *ls, const luaL_Reg *r) { for (; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); } }

void modlua_struct_sys(lua_State *ls) {
    static const luaL_Reg SYS[] = {
        {"random_new", l_random_new}, {"random_chunk", l_random_chunk}, {"random_base", l_random_base},
        {"random_fml", l_random_fml}, {"random_world", l_random_world}, {"random_seed", l_random_seed}, {"seed", l_seed}, {"spaced", l_spaced},
        {"biome", l_biome}, {"biome_id", l_biome_id}, {"biomes_viable", l_biomes_viable}, {"sea_level", l_sea_level},
        {"chunk_generated", l_chunk_generated}, {"view", l_view}, {"view_done", l_view_done},
        {"data_path", l_data_path}, {"struct_write", l_struct_write}, {"struct_read", l_struct_read},
        {"struct_own", l_struct_own}, {"struct_replace", l_struct_replace}, {"struct_chain", l_struct_chain},
        {"order_new", l_order_new}, {NULL, NULL}};
    static const luaL_Reg ORDER_M[] = {{"put", l_order_put}, {"list", l_order_list}, {NULL, NULL}};
    static const luaL_Reg RAND_M[] = {
        {"int", l_r_int}, {"float", l_r_float}, {"double", l_r_double}, {"bool", l_r_bool}, {"long", l_r_long},
        {"gaussian", l_r_gaussian}, {"long_parts", l_r_long_parts}, {"set_seed", l_r_set_seed}, {NULL, NULL}};
    static const luaL_Reg VIEW_M[] = {
        {"set", l_v_set}, {"get", l_v_get}, {"fill", l_v_fill}, {"fill_air", l_v_fill_air},
        {"random_fill", l_v_random_fill}, {"random_place", l_v_random_place}, {"rare_fill", l_v_rare_fill},
        {"clear_up", l_v_clear_up}, {"fill_down", l_v_fill_down}, {"chest", l_v_chest}, {"dispenser", l_v_dispenser},
        {"spawner", l_v_spawner}, {"average_ground_level", l_v_average_ground}, {"liquid", l_v_liquid},
        {"inside", l_v_inside}, {"to_world", l_v_to_world}, {"offset", l_v_offset}, {NULL, NULL}};
    static const luaL_Reg CHUNK_M[] = {
        {"set", l_chunk_set}, {"get", l_chunk_get}, {"fill", l_chunk_fill}, {"height", l_chunk_height},
        {"vanilla", l_chunk_vanilla}, {NULL, NULL}};

    luaL_newmetatable(ls, RAND_MT);
    lua_newtable(ls); set_fns(ls, RAND_M); lua_setfield(ls, -2, "__index");
    lua_pop(ls, 1);
    luaL_newmetatable(ls, VIEW_MT);
    lua_newtable(ls); set_fns(ls, VIEW_M);
    lua_pushcclosure(ls, l_v_index, 1);
    lua_setfield(ls, -2, "__index");
    lua_pop(ls, 1);
    luaL_newmetatable(ls, CHUNK_MT);
    lua_newtable(ls); set_fns(ls, CHUNK_M); lua_setfield(ls, -2, "__index");
    lua_pop(ls, 1);
    luaL_newmetatable(ls, ORDER_MT);
    lua_newtable(ls); set_fns(ls, ORDER_M); lua_setfield(ls, -2, "__index");
    lua_pushcfunction(ls, l_order_gc); lua_setfield(ls, -2, "__gc");
    lua_pop(ls, 1);

    set_fns(ls, SYS);
    /* __sys.chunk: the one chunk object a replaced carver gets (it works while the carver runs) */
    lua_newuserdata(ls, 1);
    luaL_getmetatable(ls, CHUNK_MT);
    lua_setmetatable(ls, -2);
    lua_setfield(ls, -2, "chunk");
    /* __sys.bound_random: the generator's Random while a replaced structure's generateStructure runs */
    new_srand(ls);
    lua_pushvalue(ls, -1);
    reg_set(&K_BOUND);
    lua_setfield(ls, -2, "bound_random");
}

void modlua_struct_close(void) {
    /* the hooks back as they were where ours are still the ones set; where something chained after ours, they stay
     * and pass everything on (g_hooked is 0) */
    if (g_hooked) {
        if (g_gen_event_mask_hook == my_mask) g_gen_event_mask_hook = g_prev_mask;
        if (g_gen_map_gens_hook == my_map_gens) g_gen_map_gens_hook = g_prev_map_gens;
        if (g_gen_map_gen_carve_hook == my_carve) g_gen_map_gen_carve_hook = g_prev_carve;
        if (g_gen_map_gen_structure_hook == my_structure) g_gen_map_gen_structure_hook = g_prev_structure;
        g_gen_event_mask &= ~(1u << GEV_INIT_MAPGEN);
        gen_events_refresh();
    }
    memset(g_rep, 0, sizeof g_rep);
    g_hooked = 0;
    if (g_own_ndims) {
        mods_lua_generators(NULL, NULL);
        if (g_cmd_locate_hook == locate) g_cmd_locate_hook = NULL;
    }
    g_own_ndims = 0;
    g_own_nw = 0;
    g_hook_world = NULL;
    g_primer = NULL;
    memset(g_cache, 0, sizeof g_cache);
}

#endif /* SC_HAVE_LUA */
