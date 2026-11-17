/* mod_lua_sys.c - the fourth part of the sc.* API (mod_lua.c, mod_lua_ext.c and mod_lua_ent.c are the others): Forge's
 * systems past its registries and events, on the engine layers the Forge layer uses.
 *
 *   colours          sc.colors.block / item: IBlockColor / IItemColor, asked at bake time per state and per item
 *                    (mods_models_block_tint / mods_models_item_tint) and per position on the client when the
 *                    handler reads the world (mods_models_position_tints)
 *   chunk capabilities  sc.capabilities.get(name, "chunk", cx, cz [, dim]): Forge's capabilities on a Chunk, saved
 *                    in the chunk's ForgeCaps
 *   chunk loading    sc.chunks: ForgeChunkManager - tickets, forced chunks (World.forced, server_chunks.c), the
 *                    mods' LoadingCallbacks when a world loads, forcedchunks.dat and config/forgeChunkLoading.cfg
 *   fake players     sc.fake_players: FakePlayerFactory - a player that is in no world's entity list, which places,
 *                    breaks and uses items for a machine
 *   data fixers      sc.datafixers: CompoundDataFixer.init / ModFixs.registerFix on the engine's fixer (datafix.c),
 *                    the data handed to a fix as an NBT view (sc.nbt)
 *   registries       sc.registries: RegistryBuilder / IForgeRegistry for a mod's own registries, their numbers kept
 *                    in level.dat's FML/Registries and sent to the clients
 *   loot             sc.loot: LootTableList.register, LootFunctionManager / LootConditionManager's functions and
 *                    conditions of a mod's own (loot.c), LootTableLoadEvent's pool and entry edits, generating a table
 *   fluids, screens and structures are in mod_lua_fluid.c, mod_lua_gui.c and mod_lua_struct.c.
 *
 * Most of the API is Lua (mod_lua_sys.lua, compiled in as mod_lua_sys_lua.inc): it is bookkeeping over what is here,
 * the primitives that reach the engine, which it gets as the table __sys. The engine calls into it through the
 * functions that file returns (K_GLUE), always under the bus lock. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "block.h"
#include "datafix.h"
#include "entity.h"
#include "mods_reg.h"
#include "entity_internal.h"
#include "game.h"
#include "item.h"
#include "platform.h"
#include "player.h"
#include "server.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

World *sv_world(int dim);                  /* server_net.c */
int server_is_running(void);

static const char K_GLUE = 0;     /* what mod_lua_sys.lua returned: the engine's way in */
static const char K_SYS = 0;      /* __sys */
static const char K_NBT_MT = 0;

/* ================================================================== the glue */

/* glue function `name` pushed; 0 (and nothing pushed) when there is none */
static int glue_fn(const char *name) {
    if (!L) return 0;
    reg_get(&K_GLUE);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return 0; }
    lua_getfield(L, -1, name);
    lua_remove(L, -2);
    if (lua_isfunction(L, -1)) return 1;
    lua_pop(L, 1);
    return 0;
}

/* the function and nargs arguments on the stack: called, nres results left (nils on failure) */
static int glue_call(int nargs, int nres) {
    if (lua_pcall(L, nargs, nres, 0) == 0) return 1;
    log_warn("mods: %s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "an error in the systems API");
    lua_pop(L, 1);
    for (int i = 0; i < nres; i++) lua_pushnil(L);
    return 0;
}

/* __sys.call(mod, dim | nil, fn, ...): fn run as mod (its errors are its own: mod_lua.c's boundary), in that world;
 * true and two results, or false */
static int l_call(lua_State *ls) {
    const char *mod = luaL_checkstring(ls, 1);
    World *w = lua_isnumber(ls, 2) ? world_for((int)lua_tonumber(ls, 2)) : g_cur_world;
    int nargs = lua_gettop(ls) - 3;
    char m[64];
    luaL_checktype(ls, 3, LUA_TFUNCTION);
    snprintf(m, sizeof m, "%s", mod);
    lua_remove(ls, 1);
    lua_remove(ls, 1);   /* fn, args */
    if (!modlua_run_as(m, w, nargs, 2)) { lua_pushboolean(ls, 0); return 1; }
    lua_pushboolean(ls, 1);
    lua_insert(ls, -3);
    return 3;
}

static int l_log(lua_State *ls) { log_info("%s", luaL_checkstring(ls, 1)); return 0; }
static int l_warn(lua_State *ls) { log_warn("%s", luaL_checkstring(ls, 1)); return 0; }
static int l_cur_mod(lua_State *ls) { lua_pushstring(ls, cur_mod(ls)); return 1; }
static int l_loading(lua_State *ls) { lua_pushboolean(ls, g_loading); return 1; }
static int l_game_dir(lua_State *ls) { lua_pushstring(ls, mods_game_dir() ? mods_game_dir() : "."); return 1; }

/* the dimension of the event being handled, and whether its world is the client's */
static int l_cur_world(lua_State *ls) {
    if (!g_cur_world) return 0;
    lua_pushinteger(ls, g_cur_world->dimension);
    lua_pushboolean(ls, g_cur_world->is_remote);
    return 2;
}

/* the server's world of a dimension, NULL when it is not loaded */
static World *server_world(int dim) {
    World *w = server_is_running() ? sv_world(dim) : NULL;
    if (!w && g_game.world && !g_game.world->is_remote && g_game.world->dimension == dim) w = g_game.world;
    return w;
}

static int l_world_loaded(lua_State *ls) { lua_pushboolean(ls, server_world((int)luaL_checknumber(ls, 1)) != NULL); return 1; }

/* WorldServer.getChunkSaveLocation: the world's directory, or its DIM<n> */
static void chunk_dir(const World *w, char *out, size_t n) {
    if (!w || !w->dir[0]) { out[0] = 0; return; }
    if (w->dimension == 0) snprintf(out, n, "%s", w->dir);
    else snprintf(out, n, "%s/DIM%d", w->dir, w->dimension);
}

static int l_mods(lua_State *ls) {
    lua_createtable(ls, mods_count(), 0);
    for (int i = 0; i < mods_count(); i++) { lua_pushstring(ls, mods_id_at(i)); lua_rawseti(ls, -2, i + 1); }
    return 1;
}

/* UUID.nameUUIDFromBytes(name) as 32 hex digits: a fake player's profile id when the mod gives none */
void sv_md5(const uint8_t *p, size_t n, uint8_t out[16]);
static int l_name_uuid(lua_State *ls) {
    size_t n;
    const char *s = luaL_checklstring(ls, 1, &n);
    uint8_t d[16];
    char hex[33];
    sv_md5((const uint8_t *)s, n, d);
    d[6] = (uint8_t)((d[6] & 0x0F) | 0x30);
    d[8] = (uint8_t)((d[8] & 0x3F) | 0x80);
    for (int i = 0; i < 16; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
    lua_pushstring(ls, hex);
    return 1;
}

static int l_mod_loaded(lua_State *ls) {
    const char *id = luaL_checkstring(ls, 1);
    for (int i = 0; i < mods_count(); i++) if (!strcmp(mods_id_at(i), id)) { lua_pushboolean(ls, 1); return 1; }
    lua_pushboolean(ls, 0);
    return 1;
}

/* ================================================================== NBT files
 * __sys.nbt_read(path, gzip) -> the compound as a table (mod_lua_ext.c's conversion), nil when there is none;
 * __sys.nbt_write(path, table, gzip) */
static Nbt *read_file(const char *path, int gzip) {
    if (gzip) return nbt_load_gzip(path);
    size_t len = 0;
    uint8_t *d = file_read(path, &len);
    Nbt *t = d ? nbt_parse(d, len) : NULL;
    free(d);
    return t;
}

static int write_file(const char *path, const Nbt *t, int gzip) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/')) { *strrchr(dir, '/') = 0; dir_create_all(dir); }
    if (gzip) return nbt_save_gzip(path, t);
    size_t len = 0;
    uint8_t *d = nbt_serialize(t, &len);
    int ok = d && file_write(path, d, len);
    free(d);
    return ok;
}

static int l_nbt_read(lua_State *ls) {
    Nbt *t = read_file(luaL_checkstring(ls, 1), lua_toboolean(ls, 2));
    if (!t) return 0;
    modlua_push_nbt(ls, t);
    nbt_free(t);
    return 1;
}

static int l_nbt_write(lua_State *ls) {
    luaL_checktype(ls, 2, LUA_TTABLE);
    Nbt *t = modlua_to_nbt(ls, 2, "");
    int ok = t && write_file(luaL_checkstring(ls, 1), t, lua_toboolean(ls, 3));
    nbt_free(t);
    lua_pushboolean(ls, ok);
    return 1;
}

/* ================================================================== sc.nbt: a view of a compound in the engine's hands
 * A data fixer's tag, a chunk's: typed (an int stays an int, a list a list), reached by key, and valid only while the
 * call it was handed to lasts (a view kept past it raises). */
typedef struct { Nbt *n; unsigned gen; } NbtView;
static unsigned g_nbt_gen = 1;

static const char *const TAG_NAMES[] = {"end", "byte", "short", "int", "long", "float", "double", "byte_array",
                                        "string", "list", "compound", "int_array", "long_array", NULL};

static void push_view(lua_State *ls, Nbt *n) {
    NbtView *v = lua_newuserdata(ls, sizeof *v);
    v->n = n;
    v->gen = g_nbt_gen;
    reg_get(&K_NBT_MT);
    lua_setmetatable(ls, -2);
}

static Nbt *check_view(lua_State *ls, int idx) {
    NbtView *v = lua_touserdata(ls, idx);
    if (!v || !lua_getmetatable(ls, idx)) luaL_error(ls, "an NBT view expected");
    reg_get(&K_NBT_MT);
    if (!lua_rawequal(ls, -1, -2)) luaL_error(ls, "an NBT view expected");
    lua_pop(ls, 2);
    if (v->gen != g_nbt_gen || !v->n) luaL_error(ls, "this NBT view is no longer valid (it lives as long as the call it was given to)");
    return v->n;
}

/* a compound's child by name, a list's by 1-based index */
static Nbt **child_slot(lua_State *ls, Nbt *n, int idx) {
    if (n->type == TAG_LIST) {
        int i = (int)luaL_checknumber(ls, idx);
        return i >= 1 && i <= n->count ? &n->children[i - 1] : NULL;
    }
    if (n->type != TAG_COMPOUND) return NULL;
    const char *k = luaL_checkstring(ls, idx);
    for (int i = 0; i < n->count; i++) if (n->children[i]->name && !strcmp(n->children[i]->name, k)) return &n->children[i];
    return NULL;
}

static void push_value(lua_State *ls, Nbt *c) {
    switch (c->type) {
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: lua_pushinteger(ls, (lua_Integer)c->v.i); break;
    case TAG_LONG: lua_pushnumber(ls, (lua_Number)c->v.i); break;
    case TAG_FLOAT: case TAG_DOUBLE: lua_pushnumber(ls, c->v.d); break;
    case TAG_STRING: lua_pushstring(ls, c->str ? c->str : ""); break;
    case TAG_BYTE_ARRAY: lua_createtable(ls, c->count, 0); for (int i = 0; i < c->count; i++) { lua_pushinteger(ls, (int8_t)c->bytes[i]); lua_rawseti(ls, -2, i + 1); } break;
    case TAG_INT_ARRAY: lua_createtable(ls, c->count, 0); for (int i = 0; i < c->count; i++) { lua_pushinteger(ls, c->ints[i]); lua_rawseti(ls, -2, i + 1); } break;
    case TAG_LONG_ARRAY: lua_createtable(ls, c->count, 0); for (int i = 0; i < c->count; i++) { lua_pushnumber(ls, (lua_Number)c->longs[i]); lua_rawseti(ls, -2, i + 1); } break;
    case TAG_LIST: case TAG_COMPOUND: push_view(ls, c); break;
    default: lua_pushnil(ls); break;
    }
}

static int tag_type_of(const char *s) {
    for (int i = 1; TAG_NAMES[i]; i++) if (!strcmp(TAG_NAMES[i], s)) return i;
    return -1;
}

/* a new tag of the value at idx: type by name, or what the value is (a whole number an int, any other a double, a
 * boolean a byte, a string a string, a table a compound or, 1..n, a list) */
static Nbt *make_tag(lua_State *ls, int idx, int type, const char *name) {
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (type < 0) {
        switch (lua_type(ls, idx)) {
        case LUA_TBOOLEAN: type = TAG_BYTE; break;
        case LUA_TNUMBER: { double d = lua_tonumber(ls, idx); type = d == floor(d) && fabs(d) < 2147483648.0 ? TAG_INT : TAG_DOUBLE; break; }
        case LUA_TSTRING: type = TAG_STRING; break;
        case LUA_TTABLE: return modlua_to_nbt(ls, idx, name);
        case LUA_TUSERDATA: {
            Nbt *src = check_view(ls, idx);
            size_t len = 0;
            uint8_t *d = nbt_serialize(src, &len);   /* a copy of another view's tag */
            Nbt *c = d ? nbt_parse(d, len) : NULL;
            free(d);
            if (c) { free(c->name); c->name = name ? xstrdup(name) : NULL; }
            return c;
        }
        default: luaL_error(ls, "NBT cannot hold a %s", luaL_typename(ls, idx));
        }
    }
    Nbt *t = nbt_new((TagType)type, name);
    switch (type) {
    case TAG_BYTE: t->v.i = lua_isboolean(ls, idx) ? lua_toboolean(ls, idx) : (int8_t)(int64_t)luaL_checknumber(ls, idx); break;
    case TAG_SHORT: t->v.i = (int16_t)(int64_t)luaL_checknumber(ls, idx); break;
    case TAG_INT: t->v.i = (int32_t)(int64_t)luaL_checknumber(ls, idx); break;
    case TAG_LONG: t->v.i = (int64_t)luaL_checknumber(ls, idx); break;
    case TAG_FLOAT: t->v.d = (float)luaL_checknumber(ls, idx); break;
    case TAG_DOUBLE: t->v.d = luaL_checknumber(ls, idx); break;
    case TAG_STRING: t->str = xstrdup(luaL_checkstring(ls, idx)); break;
    case TAG_COMPOUND: break;
    case TAG_LIST: t->list_type = TAG_END; break;
    case TAG_BYTE_ARRAY: case TAG_INT_ARRAY: case TAG_LONG_ARRAY: {
        luaL_checktype(ls, idx, LUA_TTABLE);
        int n = (int)lua_objlen(ls, idx);
        t->count = n;
        if (type == TAG_BYTE_ARRAY) t->bytes = xcalloc((size_t)n + 1, 1);
        else if (type == TAG_INT_ARRAY) t->ints = xcalloc((size_t)n + 1, sizeof *t->ints);
        else t->longs = xcalloc((size_t)n + 1, sizeof *t->longs);
        for (int i = 0; i < n; i++) {
            lua_rawgeti(ls, idx, i + 1);
            double d = lua_tonumber(ls, -1);
            lua_pop(ls, 1);
            if (type == TAG_BYTE_ARRAY) t->bytes[i] = (uint8_t)(int8_t)(int64_t)d;
            else if (type == TAG_INT_ARRAY) t->ints[i] = (int32_t)(int64_t)d;
            else t->longs[i] = (int64_t)d;
        }
        break;
    }
    default: nbt_free(t); luaL_error(ls, "no NBT type %d", type);
    }
    return t;
}

/* view:get(key) - a number, a string, an array's numbers, or a view of a compound or a list; nil when absent */
static int l_nbt_get(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    Nbt **s = child_slot(ls, n, 2);
    if (!s) return 0;
    push_value(ls, *s);
    return 1;
}

/* view:set(key, value [, type]) on a compound; view:set(i, value [, type]) replaces a list's element */
static int l_nbt_set(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    int type = lua_isstring(ls, 4) ? tag_type_of(lua_tostring(ls, 4)) : -1;
    if (lua_isstring(ls, 4) && type < 0) return luaL_error(ls, "no NBT type \"%s\"", lua_tostring(ls, 4));
    if (n->type == TAG_LIST) {
        Nbt **s = child_slot(ls, n, 2);
        if (!s) return luaL_error(ls, "no element %d in the list", (int)lua_tonumber(ls, 2));
        Nbt *t = make_tag(ls, 3, type, NULL);
        if (t->type != n->list_type) { nbt_free(t); return luaL_error(ls, "a list of %s takes no %s", TAG_NAMES[n->list_type], TAG_NAMES[t->type]); }
        nbt_free(*s);
        *s = t;
        return 0;
    }
    if (n->type != TAG_COMPOUND) return luaL_error(ls, "not a compound");
    const char *k = luaL_checkstring(ls, 2);
    if (lua_isnil(ls, 3)) { nbt_remove(n, k); return 0; }
    Nbt *t = make_tag(ls, 3, type, k);
    nbt_remove(n, k);
    nbt_add(n, t);
    return 0;
}

static int l_nbt_type(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    if (lua_isnoneornil(ls, 2)) { lua_pushstring(ls, TAG_NAMES[n->type]); return 1; }
    Nbt **s = child_slot(ls, n, 2);
    if (!s) return 0;
    lua_pushstring(ls, TAG_NAMES[(*s)->type]);
    return 1;
}

static int l_nbt_has(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    Nbt **s = child_slot(ls, n, 2);
    if (s && lua_isstring(ls, 3)) { lua_pushboolean(ls, (int)(*s)->type == tag_type_of(lua_tostring(ls, 3))); return 1; }
    lua_pushboolean(ls, s != NULL);
    return 1;
}

static int l_nbt_keys(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    lua_createtable(ls, n->count, 0);
    for (int i = 0, k = 0; n->type == TAG_COMPOUND && i < n->count; i++)
        if (n->children[i]->name) { lua_pushstring(ls, n->children[i]->name); lua_rawseti(ls, -2, ++k); }
    return 1;
}

static int l_nbt_remove(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    if (n->type == TAG_LIST) {
        int i = (int)luaL_checknumber(ls, 2);
        if (i < 1 || i > n->count) return 0;
        nbt_free(n->children[i - 1]);
        memmove(&n->children[i - 1], &n->children[i], sizeof(Nbt *) * (size_t)(n->count - i));
        n->count--;
        return 0;
    }
    nbt_remove(n, luaL_checkstring(ls, 2));
    return 0;
}

/* view:compound(key) / view:list(key [, element type]): the child, made when it is not there */
static int child_of_kind(lua_State *ls, TagType kind) {
    Nbt *n = check_view(ls, 1);
    if (n->type != TAG_COMPOUND) return luaL_error(ls, "not a compound");
    const char *k = luaL_checkstring(ls, 2);
    Nbt *c = nbt_get(n, k);
    if (!c || c->type != kind) {
        nbt_remove(n, k);
        c = nbt_add(n, nbt_new(kind, k));
        if (kind == TAG_LIST) c->list_type = lua_isstring(ls, 3) && tag_type_of(lua_tostring(ls, 3)) > 0 ? (TagType)tag_type_of(lua_tostring(ls, 3)) : TAG_END;
    }
    push_view(ls, c);
    return 1;
}
static int l_nbt_compound(lua_State *ls) { return child_of_kind(ls, TAG_COMPOUND); }
static int l_nbt_list(lua_State *ls) { return child_of_kind(ls, TAG_LIST); }

/* list:append(value [, type]): the element, a view when it is a compound or a list */
static int l_nbt_append(lua_State *ls) {
    Nbt *n = check_view(ls, 1);
    if (n->type != TAG_LIST) return luaL_error(ls, "not a list");
    int type = lua_isstring(ls, 3) ? tag_type_of(lua_tostring(ls, 3)) : -1;
    Nbt *t = lua_isnoneornil(ls, 2) ? nbt_new(TAG_COMPOUND, NULL) : make_tag(ls, 2, type, NULL);
    free(t->name);
    t->name = NULL;
    if (n->count && n->list_type != TAG_END && t->type != n->list_type) {
        nbt_free(t);
        return luaL_error(ls, "a list of %s takes no %s", TAG_NAMES[n->list_type], TAG_NAMES[t->type]);
    }
    n->list_type = t->type;
    nbt_add(n, t);
    push_value(ls, t);
    return 1;
}

static int l_nbt_len(lua_State *ls) { Nbt *n = check_view(ls, 1); lua_pushinteger(ls, n->count); return 1; }

/* view:table(): a plain copy (mod_lua_ext.c's conversion: types are not kept) */
static int l_nbt_table(lua_State *ls) { modlua_push_nbt(ls, check_view(ls, 1)); return 1; }

static int l_nbt_index(lua_State *ls) {
    /* methods first, then the keys: a key named like a method is reached with :get */
    lua_getmetatable(ls, 1);
    lua_getfield(ls, -1, "methods");
    lua_pushvalue(ls, 2);
    lua_rawget(ls, -2);
    if (!lua_isnil(ls, -1)) return 1;
    lua_pop(ls, 3);
    return l_nbt_get(ls);
}

static int l_nbt_newindex(lua_State *ls) {
    lua_settop(ls, 3);
    return l_nbt_set(ls);
}

/* __sys.nbt_assign(view, compound): the view's compound becomes a copy of the other (a view, or a table as sc.nbt.new
 * takes one) - IFixableData.fixTagCompound handing back a compound of its own, whose data the next fix gets */
static int l_nbt_assign(lua_State *ls) {
    Nbt *dst = check_view(ls, 1), *src;
    if (lua_istable(ls, 2)) src = modlua_to_nbt(ls, 2, "");
    else {
        Nbt *from = check_view(ls, 2);
        if (from == dst) return 0;
        size_t len = 0;
        uint8_t *raw = nbt_serialize(from, &len);
        src = raw ? nbt_parse(raw, len) : NULL;
        free(raw);
    }
    if (!src || src->type != TAG_COMPOUND || dst->type != TAG_COMPOUND) { nbt_free(src); return luaL_error(ls, "a compound expected"); }
    for (int i = 0; i < dst->count; i++) nbt_free(dst->children[i]);
    free(dst->children);
    dst->children = src->children;
    dst->count = src->count;
    src->children = NULL;
    src->count = 0;
    nbt_free(src);
    return 0;
}

/* sc.nbt.new(): a compound of the mod's own, valid until the call that made it returns */
static Nbt *g_scratch[16];
static int g_scratch_n;
static int l_nbt_new(lua_State *ls) {
    Nbt *t = nbt_new(TAG_COMPOUND, "");
    if (lua_istable(ls, 1)) { nbt_free(t); t = modlua_to_nbt(ls, 1, ""); }
    if (g_scratch_n == 16) { nbt_free(g_scratch[0]); memmove(g_scratch, g_scratch + 1, sizeof g_scratch[0] * 15); g_scratch_n--; }
    g_scratch[g_scratch_n++] = t;
    push_view(ls, t);
    return 1;
}

/* every view handed out so far stops working */
static void views_expire(void) {
    g_nbt_gen++;
    for (int i = 0; i < g_scratch_n; i++) nbt_free(g_scratch[i]);
    g_scratch_n = 0;
}

/* ================================================================== a java.util.Random for the mods' callbacks */
typedef struct { JRandom *r; JRandom own; unsigned gen; } RandRef;

static JRandom *check_rand(lua_State *ls) {
    RandRef *r = luaL_checkudata(ls, 1, "sc.sys.random");
    if (r->r != &r->own && r->gen != g_nbt_gen) luaL_error(ls, "this Random is no longer valid");
    return r->r;
}
static int l_r_int(lua_State *ls) {
    JRandom *r = check_rand(ls);
    if (lua_isnumber(ls, 2)) { int n = (int)lua_tonumber(ls, 2); if (n <= 0) return luaL_error(ls, "bound must be positive"); lua_pushinteger(ls, jr_next_int_n(r, n)); }
    else lua_pushinteger(ls, jr_next_int(r));
    return 1;
}
static int l_r_float(lua_State *ls) { lua_pushnumber(ls, jr_next_float(check_rand(ls))); return 1; }
static int l_r_double(lua_State *ls) { lua_pushnumber(ls, jr_next_double(check_rand(ls))); return 1; }
static int l_r_bool(lua_State *ls) { lua_pushboolean(ls, jr_next_bool(check_rand(ls))); return 1; }
static int l_r_long(lua_State *ls) { lua_pushnumber(ls, (lua_Number)jr_next_long(check_rand(ls))); return 1; }
static int l_r_gaussian(lua_State *ls) { lua_pushnumber(ls, jr_next_gaussian(check_rand(ls))); return 1; }
/* a long a Lua number cannot hold exactly (past 2^53) crosses as hi (signed), lo (the unsigned low 32 bits) */
static int64_t long_arg(lua_State *ls, int idx) {
    if (lua_isnumber(ls, idx + 1))
        return (int64_t)(((uint64_t)(uint32_t)(int32_t)(int64_t)luaL_checknumber(ls, idx) << 32)
                         | (uint32_t)(int64_t)luaL_checknumber(ls, idx + 1));
    return (int64_t)luaL_optnumber(ls, idx, 0);
}
/* random:long_parts(): nextLong() exactly, as hi, lo */
static int l_r_long_parts(lua_State *ls) {
    uint64_t v = (uint64_t)jr_next_long(check_rand(ls));
    lua_pushnumber(ls, (lua_Number)(int32_t)(uint32_t)(v >> 32));
    lua_pushnumber(ls, (lua_Number)(uint32_t)v);
    return 2;
}
/* random:set_seed(seed | hi, lo): Random.setSeed */
static int l_r_set_seed(lua_State *ls) { JRandom *r = check_rand(ls); jr_seed(r, long_arg(ls, 2)); return 0; }

static void push_rand(lua_State *ls, JRandom *r) {
    RandRef *u = lua_newuserdata(ls, sizeof *u);
    memset(u, 0, sizeof *u);
    u->r = r;
    u->gen = g_nbt_gen;
    luaL_getmetatable(ls, "sc.sys.random");
    lua_setmetatable(ls, -2);
}

/* __sys.random(seed | hi, lo): a Random of the mod's own, seeded as new Random(seed) */
static int l_new_random(lua_State *ls) {
    RandRef *u = lua_newuserdata(ls, sizeof *u);
    memset(u, 0, sizeof *u);
    u->r = &u->own;
    jr_seed(&u->own, long_arg(ls, 1));
    luaL_getmetatable(ls, "sc.sys.random");
    lua_setmetatable(ls, -2);
    return 1;
}

/* ================================================================== stacks */
static void push_stack(lua_State *ls, const ItemStack *s) {
    lua_createtable(ls, 0, 3);
    const Item *it = stack_empty(s) ? NULL : item_by_id(s->id);
    if (it) push_item_name(ls, it); else lua_pushliteral(ls, "minecraft:air");
    lua_setfield(ls, -2, "item");
    lua_pushinteger(ls, stack_empty(s) ? 0 : s->count); lua_setfield(ls, -2, "count");
    lua_pushinteger(ls, s->damage); lua_setfield(ls, -2, "damage");
    if (s->tag) { modlua_push_nbt(ls, s->tag); lua_setfield(ls, -2, "tag"); }
}

/* {item, count, damage [, tag]} or "mod:item@damage" -> a stack (empty for nothing that is an item) */
static ItemStack to_stack(lua_State *ls, int idx) {
    char name[160];
    int count = 1, damage = 0;
    const Item *it;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (lua_isstring(ls, idx)) {
        const char *spec = lua_tostring(ls, idx), *at = strchr(spec, '@');
        snprintf(name, sizeof name, "%.*s", (int)(at ? (size_t)(at - spec) : strlen(spec)), spec);
        if (at) damage = atoi(at + 1);
    } else if (lua_istable(ls, idx)) {
        snprintf(name, sizeof name, "%s", tstr(ls, idx, "item", "minecraft:air"));
        count = (int)tnum(ls, idx, "count", 1);
        damage = (int)tnum(ls, idx, "damage", 0);
    } else return stack_make(0, 0, 0);
    if (!(it = item_by_name(name)) || count <= 0) return stack_make(0, 0, 0);
    ItemStack s = stack_make(it->id, count, damage);
    if (lua_istable(ls, idx)) {
        lua_getfield(ls, idx, "tag");
        if (lua_istable(ls, -1)) s.tag = modlua_to_nbt(ls, -1, "tag");
        lua_pop(ls, 1);
    }
    return s;
}

/* ================================================================== colours (IBlockColor / IItemColor) */

static uint8_t g_positional[4096];   /* block ids whose colour handler reads the world: resolved per position */
static int g_colors_hooked;

static void colors_bake(void *ctx) {
    (void)ctx;
    mods_lock();
    if (glue_fn("colors_bake")) glue_call(0, 0);
    mods_unlock();
}

/* a position of a block whose handler reads the world, in the client's world: its four tints */
static void colors_resolve(void *ctx, World *w, int x, int y, int z) {
    (void)ctx;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (!b || b->id <= 0 || b->id >= 4096 || !g_positional[b->id]) return;
    s = b->cls->actual_state(b, s, w, x, y, z);
    mods_lock();
    if (glue_fn("colors_resolve")) {
        int32_t t[4];
        push_block_name(L, b);
        modlua_push_props(L, s);
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, x); lua_setfield(L, -2, "x");
        lua_pushinteger(L, y); lua_setfield(L, -2, "y");
        lua_pushinteger(L, z); lua_setfield(L, -2, "z");
        lua_pushinteger(L, w->dimension); lua_setfield(L, -2, "dimension");
        lua_pushinteger(L, world_get_biome(w, x, z)); lua_setfield(L, -2, "biome");
        if (glue_call(3, 4)) {
            for (int i = 0; i < 4; i++) t[i] = lua_isnumber(L, -4 + i) ? (int32_t)(int64_t)lua_tonumber(L, -4 + i) : -1;
            mods_models_position_tints(x, y, z, t);
        }
        lua_pop(L, 4);
    }
    mods_unlock();
}

/* IItemColor.colorMultiplier(stack, tintIndex) as RenderItem asks it, for every stack drawn: the whole stack, its NBT
 * too (render_colors.c item_stack_color_multiplier); the bake-time answers per damage value stay for the callers that
 * know only the item and its damage */
extern int (*g_mods_item_stack_color_hook)(const ItemStack *st, int tint, int *out);
static uint8_t g_item_stack_colors[32000];

static int item_stack_color(const ItemStack *st, int tint, int *out) {
    if (!L || !st || st->id <= 0 || st->id >= 32000 || !g_item_stack_colors[st->id] || tint < 0 || tint > 3) return 0;
    int r = 0;
    mods_lock();
    if (glue_fn("colors_item_stack")) {
        push_stack(L, st);
        lua_pushinteger(L, tint);
        if (glue_call(2, 1) && lua_isnumber(L, -1)) { *out = (int)(int64_t)lua_tonumber(L, -1); r = 1; }
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}
/* __sys.item_stack_colors(id): the item's handler is asked per stack as it is drawn */
static int l_item_stack_colors(lua_State *ls) {
    int id = (int)luaL_checknumber(ls, 1);
    if (id > 0 && id < 32000) g_item_stack_colors[id] = 1;
    g_mods_item_stack_color_hook = item_stack_color;
    return 0;
}

/* __sys.colors_hook(): the bake and resolve hooks, once */
static int l_colors_hook(lua_State *ls) {
    (void)ls;
    if (g_colors_hooked) return 0;
    ModModelHooks h;
    memset(&h, 0, sizeof h);
    h.bake = colors_bake;
    h.resolve = colors_resolve;
    mods_models_hooks(&h);
    g_colors_hooked = 1;
    return 0;
}

/* __sys.block_states(name) -> id, {{meta = m, state = props}, ...}: the block's metadata values that are states */
static int l_block_states(lua_State *ls) {
    const Block *b = block_by_name(luaL_checkstring(ls, 1));
    if (!b || b->id <= 0) return 0;
    lua_pushinteger(ls, b->id);
    lua_newtable(ls);
    for (int m = 0, k = 0; m < 16; m++) {
        BState s = b->cls->state_from_meta(b, m);
        if (b->cls->meta_from_state(b, s) != m) continue;
        lua_createtable(ls, 0, 2);
        lua_pushinteger(ls, m); lua_setfield(ls, -2, "meta");
        modlua_push_props(ls, s); lua_setfield(ls, -2, "state");
        lua_rawseti(ls, -2, ++k);
    }
    return 2;
}

/* __sys.item_info(name) -> id, has_subtypes */
static int l_item_info(lua_State *ls) {
    const Item *it = item_by_name(luaL_checkstring(ls, 1));
    if (!it) return 0;
    lua_pushinteger(ls, it->id);
    lua_pushboolean(ls, it->has_subtypes);
    return 2;
}

static int l_tint_block(lua_State *ls) {
    mods_models_block_tint((int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3),
                           (int)(int64_t)luaL_checknumber(ls, 4));
    return 0;
}
static int l_tint_item(lua_State *ls) {
    mods_models_item_tint((int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3),
                          (int)(int64_t)luaL_checknumber(ls, 4));
    return 0;
}

/* __sys.color_of(kind, name, meta, tint) -> BlockColors.colorMultiplier(state, null, null, tint) (kind 0, the state of
 * the metadata value) / ItemColors.colorMultiplier of a stack of the item and damage with no tag (1): -1 for none */
int block_color_multiplier_raw(BState s, World *w, int x, int y, int z, int tint_index);   /* render.h */
int item_color_multiplier_raw(int item_id, int damage, int tint_index);
static int l_color_of(lua_State *ls) {
    int kind = (int)luaL_checknumber(ls, 1), meta = (int)luaL_optnumber(ls, 3, 0), tint = (int)luaL_optnumber(ls, 4, 0);
    const char *name = luaL_checkstring(ls, 2);
    if (kind == 0) {
        const Block *b = block_by_name(name);
        if (!b || b->id <= 0) return 0;
        lua_pushinteger(ls, block_color_multiplier_raw(b->cls->state_from_meta(b, meta & 15), NULL, 0, 0, 0, tint));
    } else {
        const Item *it = item_by_name(name);
        if (!it) return 0;
        lua_pushinteger(ls, item_color_multiplier_raw(it->id, meta, tint));
    }
    return 1;
}

/* __sys.color_handler(kind, id): a Lua mod's handler is the block's (0) or item's (1) now, vanilla's replaced */
static int l_color_handler(lua_State *ls) {
    mods_models_color_handler((int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2), MODS_COLOR_LUA);
    return 0;
}

/* __sys.positional(block_id): its colours follow the position - every metadata value is resolved per position on the
 * client, and the block keeps its own model */
static int l_positional(lua_State *ls) {
    int id = (int)luaL_checknumber(ls, 1);
    if (id <= 0 || id >= 4096) return 0;
    g_positional[id] = 1;
    mods_models_block_positional(id);
    return 0;
}

/* ================================================================== chunk capabilities: ForgeCaps in the chunk */
static int g_chunk_caps_on;

static void chunk_caps_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (!L || !ev->w || ev->w->is_remote) return;
    if (ev->type == MOD_EV_CHUNK_UNLOAD) {
        if (!glue_fn("chunk_caps_unload")) return;
        lua_pushinteger(L, ev->w->dimension); lua_pushinteger(L, ev->x); lua_pushinteger(L, ev->z);
        glue_call(3, 0);
        return;
    }
    Nbt *root = ev->data, *lvl = root ? nbt_get(root, "Level") : NULL;
    if (!lvl || lvl->type != TAG_COMPOUND) return;
    if (ev->type == MOD_EV_CHUNK_DATA_LOAD) {
        Nbt *caps = nbt_get(lvl, "ForgeCaps");
        if (!caps || caps->type != TAG_COMPOUND || !glue_fn("chunk_caps_load")) return;
        lua_pushinteger(L, ev->w->dimension); lua_pushinteger(L, ev->x); lua_pushinteger(L, ev->z);
        modlua_push_nbt(L, caps);
        glue_call(4, 0);
    } else if (ev->type == MOD_EV_CHUNK_DATA_SAVE) {
        if (!glue_fn("chunk_caps_save")) return;
        lua_pushinteger(L, ev->w->dimension); lua_pushinteger(L, ev->x); lua_pushinteger(L, ev->z);
        glue_call(3, 1);
        if (lua_istable(L, -1)) {
            /* beside what another front end (the Forge layer's chunk capabilities) put there */
            Nbt *caps = nbt_get(lvl, "ForgeCaps");
            if (!caps || caps->type != TAG_COMPOUND) { nbt_remove(lvl, "ForgeCaps"); caps = nbt_add(lvl, nbt_new(TAG_COMPOUND, "ForgeCaps")); }
            lua_pushnil(L);
            while (lua_next(L, -2)) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                    Nbt *c = modlua_to_nbt(L, -1, lua_tostring(L, -2));
                    if (c) { nbt_remove(caps, c->name); nbt_add(caps, c); }
                }
                lua_pop(L, 1);
            }
            if (!caps->count) nbt_remove(lvl, "ForgeCaps");
        }
        lua_pop(L, 1);
    }
}

static int l_chunk_caps_listen(lua_State *ls) {
    (void)ls;
    if (g_chunk_caps_on) return 0;
    g_chunk_caps_on = 1;
    mods_listen(MOD_EV_CHUNK_DATA_LOAD, MOD_PRIO_HIGHEST, 1, chunk_caps_listener, NULL);
    mods_listen(MOD_EV_CHUNK_DATA_SAVE, MOD_PRIO_LOWEST, 1, chunk_caps_listener, NULL);
    mods_listen(MOD_EV_CHUNK_UNLOAD, MOD_PRIO_LOWEST, 1, chunk_caps_listener, NULL);
    return 0;
}

/* ================================================================== chunk loading (ForgeChunkManager) */

/* __sys.force(dim, cx, cz, on): World.forced, and the chunk loaded now when it is forced on the server's thread */
static int l_force(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    int cx = (int)luaL_checknumber(ls, 2), cz = (int)luaL_checknumber(ls, 3), on = lua_toboolean(ls, 4);
    if (!w) return 0;
    world_force_chunk(w, cx, cz, on);
    if (on && !world_chunk_generating(w, cx, cz)) world_get_chunk(w, cx, cz);
    return 0;
}

static int l_forced(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    lua_pushboolean(ls, w && world_chunk_forced(w, (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3)));
    return 1;
}

/* an entity's persistent id as 32 hex digits, and back */
static void uuid_hex(const Entity *e, char out[33]) {
    snprintf(out, 33, "%016llx%016llx", (unsigned long long)e->uuid_most, (unsigned long long)e->uuid_least);
}
static int hex_uuid(const char *s, int64_t *most, int64_t *least) {
    unsigned long long a = 0, b = 0;
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 32; i++) {
        int c = s[i], v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        if (i < 16) a = a << 4 | (unsigned)v; else b = b << 4 | (unsigned)v;
    }
    *most = (int64_t)a;
    *least = (int64_t)b;
    return 1;
}

/* __sys.entity_info(dim, id) -> uuid hex, chunk x, chunk z */
static int l_entity_info(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    Entity *e = w ? world_entity_by_id(w, (int)luaL_checknumber(ls, 2)) : NULL;
    char hex[33];
    if (!e || e->isDead) return 0;
    uuid_hex(e, hex);
    lua_pushstring(ls, hex);
    lua_pushinteger(ls, (int)floor(e->posX / 16.0));
    lua_pushinteger(ls, (int)floor(e->posZ / 16.0));
    return 3;
}

/* __sys.entity_by_uuid(dim, hex [, cx, cz]) -> id: the chunk loaded first when it is given */
static int l_entity_by_uuid(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    int64_t most, least;
    if (!w || !hex_uuid(luaL_checkstring(ls, 2), &most, &least)) return 0;
    if (lua_isnumber(ls, 3) && lua_isnumber(ls, 4)) world_get_chunk(w, (int)lua_tonumber(ls, 3), (int)lua_tonumber(ls, 4));
    Entity *e = world_entity_by_uuid(w, most, least);
    if (!e || e->isDead) return 0;
    lua_pushinteger(ls, e->id);
    return 1;
}

static int l_entity_alive(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    Entity *e = w ? world_entity_by_id(w, (int)luaL_checknumber(ls, 2)) : NULL;
    lua_pushboolean(ls, e && !e->isDead);
    return 1;
}

/* forcedchunks.dat (ForgeChunkManager.loadWorld / saveWorld), uncompressed, in the world's chunk directory.
 * __sys.forced_read(dim) -> {{owner, tickets = {{type, depth, mod, player, data, cx, cz, uuid}}}} */
static int l_forced_read(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    char dir[1100], path[1200];
    chunk_dir(w, dir, sizeof dir);
    if (!dir[0]) return 0;
    snprintf(path, sizeof path, "%s/forcedchunks.dat", dir);
    Nbt *root = file_exists(path) ? read_file(path, 0) : NULL;
    if (!root) return 0;
    Nbt *list = nbt_get(root, "TicketList");
    lua_newtable(ls);
    for (int i = 0, k = 0; list && list->type == TAG_LIST && i < list->count; i++) {
        Nbt *h = list->children[i];
        if (h->type != TAG_COMPOUND) continue;
        lua_createtable(ls, 0, 2);
        lua_pushstring(ls, nbt_string(h, "Owner", "")); lua_setfield(ls, -2, "owner");
        Nbt *ts = nbt_get(h, "Tickets");
        lua_newtable(ls);
        for (int j = 0, n = 0; ts && ts->type == TAG_LIST && j < ts->count; j++) {
            Nbt *t = ts->children[j];
            if (t->type != TAG_COMPOUND) continue;
            lua_newtable(ls);
            lua_pushinteger(ls, (int)nbt_int(t, "Type", 0)); lua_setfield(ls, -2, "type");
            lua_pushinteger(ls, (int)nbt_int(t, "ChunkListDepth", 0)); lua_setfield(ls, -2, "depth");
            if (nbt_get(t, "ModId")) { lua_pushstring(ls, nbt_string(t, "ModId", "")); lua_setfield(ls, -2, "mod"); }
            if (nbt_get(t, "Player")) { lua_pushstring(ls, nbt_string(t, "Player", "")); lua_setfield(ls, -2, "player"); }
            Nbt *md = nbt_get(t, "ModData");
            if (md && md->type == TAG_COMPOUND) { modlua_push_nbt(ls, md); lua_setfield(ls, -2, "data"); }
            if (nbt_int(t, "Type", 0) == 1) {
                char hex[33];
                snprintf(hex, sizeof hex, "%016llx%016llx", (unsigned long long)nbt_int(t, "PersistentIDMSB", 0),
                         (unsigned long long)nbt_int(t, "PersistentIDLSB", 0));
                lua_pushstring(ls, hex); lua_setfield(ls, -2, "uuid");
                lua_pushinteger(ls, (int)nbt_int(t, "chunkX", 0)); lua_setfield(ls, -2, "cx");
                lua_pushinteger(ls, (int)nbt_int(t, "chunkZ", 0)); lua_setfield(ls, -2, "cz");
            }
            lua_rawseti(ls, -2, ++n);
        }
        lua_setfield(ls, -2, "tickets");
        lua_rawseti(ls, -2, ++k);
    }
    nbt_free(root);
    return 1;
}

/* __sys.forced_write(dim, holders, lua_mods): the Lua mods' tickets (holders as forced_read gives them) written into
 * forcedchunks.dat in Forge's layout, beside what the file holds of every other owner (the Forge layer's mods; a
 * player ticket under "forge" stays when its ModId is not a Lua mod's).
 *
 * The Forge layer's ForgeChunkManager.saveWorld is Forge's own: it writes the whole file from its own tickets, on
 * vanilla's file IO thread, whenever that thread gets to it - after this write or before it. So what the Lua mods
 * wrote last is kept per world ({Holders, Owners}) and the layer hands the file back once its write is done
 * (g_mods_forced_merge_hook, from slopcraft.forge.ChunkLoading), which puts the Lua mods' holders back in: the file
 * ends up with both front ends' tickets whichever writes last, as the Lua side keeps the layer's. */
#define FORCED_MAX 64
static struct { char dir[1100]; Nbt *lua; } g_forced[FORCED_MAX];   /* by the world's chunk directory */
static int g_forced_n;
/* the file and g_forced are the server thread's and vanilla's file IO thread's (the hook): a lock of their own, not
 * mods_lock, which the server thread holds while the layer waits for that thread at a world's unload */
static volatile int g_forced_spin;
static void forced_lock(void) { while (__sync_lock_test_and_set(&g_forced_spin, 1)) plat_sleep_ms(1); }
static void forced_unlock(void) { __sync_lock_release(&g_forced_spin); }

static int forced_owner(const Nbt *lua, const char *mod) {
    const Nbt *o = nbt_get(lua, "Owners");
    for (int i = 0; o && i < o->count; i++) if (o->children[i]->str && !strcmp(o->children[i]->str, mod)) return 1;
    return 0;
}

/* the file as it is, its Lua owners' entries replaced by lua's Holders */
static int forced_merge(World *w, const Nbt *lua) {
    char dir[1100], path[1200];
    chunk_dir(w, dir, sizeof dir);
    if (!dir[0] || w->read_only) return 0;
    snprintf(path, sizeof path, "%s/forcedchunks.dat", dir);
    Nbt *old = file_exists(path) ? read_file(path, 0) : NULL;
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *list = nbt_add(root, nbt_new(TAG_LIST, "TicketList"));
    list->list_type = TAG_COMPOUND;
    Nbt *ol = old ? nbt_get(old, "TicketList") : NULL;
    for (int i = 0; ol && ol->type == TAG_LIST && i < ol->count; i++) {
        Nbt *h = ol->children[i];
        const char *owner = nbt_string(h, "Owner", "");
        if (h->type != TAG_COMPOUND || forced_owner(lua, owner)) continue;
        if (!strcmp(owner, "forge")) {
            Nbt *ts = nbt_get(h, "Tickets");
            for (int j = ts && ts->type == TAG_LIST ? ts->count - 1 : -1; j >= 0; j--)
                if (forced_owner(lua, nbt_string(ts->children[j], "ModId", ""))) {
                    nbt_free(ts->children[j]);
                    memmove(&ts->children[j], &ts->children[j + 1], sizeof(Nbt *) * (size_t)(ts->count - j - 1));
                    ts->count--;
                }
        }
        ol->children[i] = NULL;   /* moved */
        free(h->name);
        h->name = NULL;
        nbt_add(list, h);
    }
    if (ol) {   /* the moved ones are not the old tree's any more */
        int k = 0;
        for (int i = 0; i < ol->count; i++) if (ol->children[i]) ol->children[k++] = ol->children[i];
        ol->count = k;
    }
    nbt_free(old);
    const Nbt *hs = nbt_get(lua, "Holders");
    for (int i = 0; hs && i < hs->count; i++) {
        const char *owner = nbt_string(hs->children[i], "Owner", "");
        Nbt *h = NULL;
        for (int k = 0; k < list->count && !h; k++) if (!strcmp(nbt_string(list->children[k], "Owner", ""), owner)) h = list->children[k];
        if (!h) {
            h = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
            nbt_set_string(h, "Owner", owner);
        }
        Nbt *ts = nbt_get(h, "Tickets");
        if (!ts || ts->type != TAG_LIST) { nbt_remove(h, "Tickets"); ts = nbt_add(h, nbt_new(TAG_LIST, "Tickets")); }
        ts->list_type = TAG_COMPOUND;
        const Nbt *from = nbt_get(hs->children[i], "Tickets");
        for (int j = 0; from && j < from->count; j++) nbt_add(ts, nbt_clone(from->children[j]));
    }
    int ok = write_file(path, root, 0);
    nbt_free(root);
    return ok;
}

/* mods.h g_mods_forced_merge_hook: the Forge layer wrote forcedchunks.dat; the Lua mods' last tickets go back in */
static void forced_merge_hook(World *w) {
    char dir[1100];
    chunk_dir(w, dir, sizeof dir);
    if (!dir[0]) return;
    forced_lock();
    for (int i = 0; i < g_forced_n; i++)
        if (!strcmp(g_forced[i].dir, dir)) { forced_merge(w, g_forced[i].lua); break; }
    forced_unlock();
}

static int l_forced_write(lua_State *ls) {
    World *w = server_world((int)luaL_checknumber(ls, 1));
    luaL_checktype(ls, 2, LUA_TTABLE);
    luaL_checktype(ls, 3, LUA_TTABLE);
    if (!w) return 0;
    Nbt *lua = nbt_new(TAG_COMPOUND, "");
    Nbt *owners = nbt_add(lua, nbt_new(TAG_LIST, "Owners"));
    owners->list_type = TAG_STRING;
    lua_pushnil(ls);
    while (lua_next(ls, 3)) {
        if (lua_type(ls, -2) == LUA_TSTRING && lua_toboolean(ls, -1)) {
            Nbt *o = nbt_new(TAG_STRING, NULL);
            o->str = strdup(lua_tostring(ls, -2));
            nbt_add(owners, o);
        }
        lua_pop(ls, 1);
    }
    Nbt *list = nbt_add(lua, nbt_new(TAG_LIST, "Holders"));
    list->list_type = TAG_COMPOUND;
    for (int i = 1; i <= (int)lua_objlen(ls, 2); i++) {
        lua_rawgeti(ls, 2, i);
        Nbt *h = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(h, "Owner", tstr(ls, -1, "owner", ""));
        Nbt *ts = nbt_add(h, nbt_new(TAG_LIST, "Tickets"));
        ts->list_type = TAG_COMPOUND;
        lua_getfield(ls, -1, "tickets");
        for (int j = 1; lua_istable(ls, -1) && j <= (int)lua_objlen(ls, -1); j++) {
            lua_rawgeti(ls, -1, j);
            int type = (int)tnum(ls, -1, "type", 0);
            Nbt *t = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_int(t, TAG_BYTE, "Type", type);
            nbt_set_int(t, TAG_BYTE, "ChunkListDepth", (int)tnum(ls, -1, "depth", 0));
            const char *player = tstr(ls, -1, "player", NULL);
            if (player) { nbt_set_string(t, "ModId", tstr(ls, -1, "mod", "")); nbt_set_string(t, "Player", player); }
            lua_getfield(ls, -1, "data");
            if (lua_istable(ls, -1)) { Nbt *md = modlua_to_nbt(ls, -1, "ModData"); if (md) nbt_add(t, md); }
            lua_pop(ls, 1);
            int64_t most, least;
            if (type == 1) {
                /* an entity ticket is written only with its entity (saveWorld: tick.entity != null) */
                if (hex_uuid(tstr(ls, -1, "uuid", ""), &most, &least)) {
                    nbt_set_int(t, TAG_INT, "chunkX", (int)tnum(ls, -1, "cx", 0));
                    nbt_set_int(t, TAG_INT, "chunkZ", (int)tnum(ls, -1, "cz", 0));
                    nbt_set_int(t, TAG_LONG, "PersistentIDMSB", most);
                    nbt_set_int(t, TAG_LONG, "PersistentIDLSB", least);
                    nbt_add(ts, t);
                } else nbt_free(t);
            } else nbt_add(ts, t);
            lua_pop(ls, 1);
        }
        lua_pop(ls, 2);
    }
    /* kept for the Forge layer's write (forced_merge_hook) */
    char dir[1100];
    chunk_dir(w, dir, sizeof dir);
    forced_lock();
    int k = 0;
    while (k < g_forced_n && strcmp(g_forced[k].dir, dir)) k++;
    if (k == g_forced_n && g_forced_n < FORCED_MAX) snprintf(g_forced[g_forced_n++].dir, sizeof g_forced[0].dir, "%s", dir);
    if (k < g_forced_n) { nbt_free(g_forced[k].lua); g_forced[k].lua = nbt_clone(lua); }
    g_mods_forced_merge_hook = forced_merge_hook;
    int ok = forced_merge(w, lua);
    forced_unlock();
    nbt_free(lua);
    lua_pushboolean(ls, ok);
    return 1;
}

static void world_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (!L || !ev->w || ev->w->is_remote) return;
    if (!glue_fn("world_event")) return;
    lua_pushinteger(L, ev->w->dimension);
    lua_pushstring(L, ev->type == MOD_EV_WORLD_LOAD ? "load" : ev->type == MOD_EV_WORLD_SAVE ? "save" : "unload");
    glue_call(2, 0);
}

/* the bus events the glue keeps up with: a player joining the server (a mod registry's numbers go to it), the
 * client leaving one (they go back to the game's), the server stopping */
static void bus_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (!L || !glue_fn("bus")) return;
    lua_pushstring(L, ev->type == MOD_EV_PLAYER_JOIN ? "player_join" : ev->type == MOD_EV_CLIENT_DISCONNECT ? "client_disconnect" : "server_stop");
    if (ev->s0) lua_pushstring(L, ev->s0); else lua_pushnil(L);
    glue_call(2, 0);
}

/* ================================================================== fake players (FakePlayerFactory) */
typedef struct { Player *p; int dim; int dead; } FakeRef;
#define MAX_FAKES 256
static FakeRef *g_fakes[MAX_FAKES];
static int g_fake_count;

int modlua_is_fake_player(const Entity *e) {
    for (int i = 0; i < g_fake_count; i++) if (g_fakes[i] && !g_fakes[i]->dead && &g_fakes[i]->p->e == e) return 1;
    return 0;
}

/* EntityPlayerMP's constructor as FakePlayer makes it: in the world, not in its entity list */
static Player *fake_new(World *w, const char *name, int64_t most, int64_t least) {
    Player *p = xcalloc(1, sizeof *p);
    entity_init(&p->e, w, ENT_PLAYER);
    p->e.player = p;
    p->e.uuid_most = most;
    p->e.uuid_least = least;
    p->e.width = 0.6f;
    p->e.height = 1.8f;
    p->e.eyeHeight = 1.62f;
    p->e.health = 20.0f;
    p->walk_speed = 0.1f;
    p->fly_speed = 0.05f;
    p->allow_edit = 1;
    p->food.food_level = 20;
    p->food.saturation = 5.0f;
    p->e.custom_name = xstrdup(name);
    p->dig_y = -1;
    return p;
}

static FakeRef *check_fake(lua_State *ls) {
    FakeRef **u = luaL_checkudata(ls, 1, "sc.sys.fakeplayer");
    if (!*u || (*u)->dead) luaL_error(ls, "this fake player went with its world");
    if (!server_world((*u)->dim)) luaL_error(ls, "the fake player's world is not loaded");
    return *u;
}

/* __sys.fake_player(dim, name, uuid hex) -> the player (one per world and profile, as FakePlayerFactory caches) */
static int l_fake_player(lua_State *ls) {
    int dim = (int)luaL_checknumber(ls, 1);
    const char *name = luaL_checkstring(ls, 2);
    int64_t most, least;
    World *w = server_world(dim);
    if (!w) return luaL_error(ls, "dimension %d is not loaded on the server", dim);
    if (!hex_uuid(luaL_checkstring(ls, 3), &most, &least)) return luaL_error(ls, "a UUID of 32 hex digits");
    FakeRef *f = NULL;
    for (int i = 0; i < g_fake_count && !f; i++)
        if (g_fakes[i] && !g_fakes[i]->dead && g_fakes[i]->dim == dim && g_fakes[i]->p->e.uuid_most == most && g_fakes[i]->p->e.uuid_least == least)
            f = g_fakes[i];
    if (!f) {
        if (g_fake_count == MAX_FAKES) return luaL_error(ls, "too many fake players");
        f = xcalloc(1, sizeof *f);
        f->dim = dim;
        f->p = fake_new(w, name, most, least);
        g_fakes[g_fake_count++] = f;
    }
    FakeRef **u = lua_newuserdata(ls, sizeof *u);
    *u = f;
    luaL_getmetatable(ls, "sc.sys.fakeplayer");
    lua_setmetatable(ls, -2);
    return 1;
}

/* FakePlayerFactory.unloadWorld: a world's fake players go with it */
static void fakes_world_gone(World *w) {
    for (int i = 0; i < g_fake_count; i++) {
        FakeRef *f = g_fakes[i];
        if (!f || f->dead || f->p->e.world != w) continue;
        f->dead = 1;
        player_free(f->p);
        f->p = NULL;
    }
}

static void fakes_free_all(void) {
    for (int i = 0; i < g_fake_count; i++) {
        if (g_fakes[i] && !g_fakes[i]->dead && g_fakes[i]->p) player_free(g_fakes[i]->p);
        free(g_fakes[i]);
        g_fakes[i] = NULL;
    }
    g_fake_count = 0;
}

static void fake_world_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (ev->w && ev->type == MOD_EV_WORLD_UNLOAD) fakes_world_gone(ev->w);
}

static int l_fp_name(lua_State *ls) { lua_pushstring(ls, check_fake(ls)->p->e.custom_name); return 1; }
static int l_fp_uuid(lua_State *ls) { char hex[33]; uuid_hex(&check_fake(ls)->p->e, hex); lua_pushstring(ls, hex); return 1; }
static int l_fp_dimension(lua_State *ls) { lua_pushinteger(ls, check_fake(ls)->dim); return 1; }

/* fp:set_position(x, y, z [, yaw, pitch]): where it stands and looks (a machine faces the block it works on) */
static int l_fp_set_position(lua_State *ls) {
    Player *p = check_fake(ls)->p;
    Entity *e = &p->e;
    e->posX = e->prevPosX = e->lastTickPosX = luaL_checknumber(ls, 2);
    e->posY = e->prevPosY = e->lastTickPosY = luaL_checknumber(ls, 3);
    e->posZ = e->prevPosZ = e->lastTickPosZ = luaL_checknumber(ls, 4);
    e->rotationYaw = e->prevRotationYaw = (float)luaL_optnumber(ls, 5, e->rotationYaw);
    e->rotationPitch = e->prevRotationPitch = (float)luaL_optnumber(ls, 6, e->rotationPitch);
    e->rotationYawHead = e->rotationYaw;
    entity_set_position(e, e->posX, e->posY, e->posZ);
    return 0;
}

static int l_fp_position(lua_State *ls) {
    Entity *e = &check_fake(ls)->p->e;
    lua_pushnumber(ls, e->posX); lua_pushnumber(ls, e->posY); lua_pushnumber(ls, e->posZ);
    lua_pushnumber(ls, e->rotationYaw); lua_pushnumber(ls, e->rotationPitch);
    return 5;
}

static ItemStack *fp_slot(lua_State *ls, Player *p, int idx) {
    if (lua_isstring(ls, idx) && !strcmp(lua_tostring(ls, idx), "off_hand")) return &p->offhand;
    int s = (int)luaL_optnumber(ls, idx, p->current_item);
    if (s < 0 || s >= INV_MAIN) luaL_error(ls, "slot %d is not in the inventory (0..35)", s);
    return &p->main[s];
}

/* fp:set_item(stack [, slot | "off_hand"]), fp:item([slot]): its inventory; the held slot is 0 unless select()ed */
static int l_fp_set_item(lua_State *ls) {
    Player *p = check_fake(ls)->p;
    ItemStack *s = fp_slot(ls, p, 3);
    stack_free(s);
    *s = to_stack(ls, 2);
    return 0;
}
static int l_fp_item(lua_State *ls) {
    Player *p = check_fake(ls)->p;
    ItemStack *s = fp_slot(ls, p, 2);
    if (stack_empty(s)) return 0;
    push_stack(ls, s);
    return 1;
}
static int l_fp_select(lua_State *ls) {
    Player *p = check_fake(ls)->p;
    int s = (int)luaL_checknumber(ls, 2);
    if (s < 0 || s > 8) return luaL_error(ls, "a hotbar slot is 0..8");
    p->current_item = s;
    return 0;
}

/* fp:take_all(): everything in its inventory, which is then empty (what a machine collects after a use) */
static int l_fp_take_all(lua_State *ls) {
    Player *p = check_fake(ls)->p;
    lua_newtable(ls);
    int n = 0;
    for (int i = 0; i < INV_MAIN; i++) if (!stack_empty(&p->main[i])) { push_stack(ls, &p->main[i]); lua_rawseti(ls, -2, ++n); stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    if (!stack_empty(&p->offhand)) { push_stack(ls, &p->offhand); lua_rawseti(ls, -2, ++n); stack_free(&p->offhand); memset(&p->offhand, 0, sizeof p->offhand); }
    return 1;
}

static int face_arg(lua_State *ls, int idx) {
    static const char *const F[6] = {"down", "up", "north", "south", "west", "east"};
    if (lua_isnumber(ls, idx)) return (int)lua_tonumber(ls, idx) & 7;
    const char *s = luaL_optstring(ls, idx, "up");
    for (int i = 0; i < 6; i++) if (!strcmp(F[i], s)) return i;
    return luaL_error(ls, "a face is down, up, north, south, west or east");
}

/* fp:use_on(x, y, z [, face [, hand [, hx, hy, hz]]]): PlayerInteractionManager.processRightClickBlock with the held
 * item - places a block, uses a hoe, opens nothing for itself; true when something happened */
static int l_fp_use_on(lua_State *ls) {
    FakeRef *f = check_fake(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    int face = face_arg(ls, 5);
    int hand = lua_isstring(ls, 6) && !strcmp(lua_tostring(ls, 6), "off_hand");
    Vec3d hit = v3d(x + luaL_optnumber(ls, 7, 0.5), y + luaL_optnumber(ls, 8, 0.5), z + luaL_optnumber(ls, 9, 0.5));
    lua_pushboolean(ls, player_use_item_on_block(f->p, x, y, z, (Facing)face, hit, hand));
    return 1;
}

/* fp:use_item([hand]): processRightClick - the held item's onItemRightClick */
static int l_fp_use_item(lua_State *ls) {
    FakeRef *f = check_fake(ls);
    lua_pushboolean(ls, player_use_item(f->p, lua_isstring(ls, 2) && !strcmp(lua_tostring(ls, 2), "off_hand")));
    return 1;
}

/* fp:break_block(x, y, z): PlayerInteractionManager.tryHarvestBlock - the break event, the drops in the world, the
 * held tool worn; true when the block went */
static int l_fp_break(lua_State *ls) {
    FakeRef *f = check_fake(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    lua_pushboolean(ls, player_destroy_block(f->p, x, y, z));
    return 1;
}

/* fp:attack(entity id): attackTargetEntityWithCurrentItem; fp:interact(entity id [, hand]): interactOn */
static int l_fp_attack(lua_State *ls) {
    FakeRef *f = check_fake(ls);
    Entity *t = world_entity_by_id(f->p->e.world, (int)luaL_checknumber(ls, 2));
    if (!t) return luaL_error(ls, "no entity %d", (int)lua_tonumber(ls, 2));
    player_attack_entity(f->p, t);
    return 0;
}
static int l_fp_interact(lua_State *ls) {
    FakeRef *f = check_fake(ls);
    Entity *t = world_entity_by_id(f->p->e.world, (int)luaL_checknumber(ls, 2));
    if (!t) return luaL_error(ls, "no entity %d", (int)lua_tonumber(ls, 2));
    lua_pushboolean(ls, player_interact_entity(f->p, t, lua_isstring(ls, 3) && !strcmp(lua_tostring(ls, 3), "off_hand")));
    return 1;
}

static int l_fp_set_sneaking(lua_State *ls) { check_fake(ls)->p->e.sneaking = lua_toboolean(ls, 2); return 0; }

/* ================================================================== data fixers */

static const char *const DF_NAMES[DF_TYPE_COUNT] = {"level", "player", "chunk", "block_entity", "entity", "item_instance",
                                                   "options", "structure"};

/* the engine's call for a Lua mod's fixes (datafix.h DfModFixFn): the glue runs the mod's fixes newer than ver */
static Nbt *lua_fix(void *ctx, const char *mod, DfType type, Nbt *tag, int ver) {
    (void)ctx;
    if (!L) return tag;
    mods_lock();
    if (glue_fn("datafix")) {
        lua_pushstring(L, mod);
        lua_pushstring(L, DF_NAMES[type]);
        lua_pushinteger(L, ver);
        push_view(L, tag);
        /* a fix that raised an error: the exception leaves CompoundDataFixer.process and the load fails */
        if (glue_call(4, 1) && lua_toboolean(L, -1) == 0 && !lua_isnil(L, -1)) datafix_fail();
        lua_pop(L, 1);
        views_expire();
    }
    mods_unlock();
    return tag;
}

/* __sys.datafix_init(mod, version) */
static int l_datafix_init(lua_State *ls) {
    const char *err = NULL;
    if (!datafix_mod_init(luaL_checkstring(ls, 1), (int)luaL_checknumber(ls, 2), lua_fix, NULL, &err))
        return luaL_error(ls, "sc.datafixers: %s", err ? err : "refused");
    return 0;
}

static int df_type_of(lua_State *ls, int idx) {
    const char *n = luaL_checkstring(ls, idx);
    for (int i = 0; i < DF_TYPE_COUNT; i++) if (!strcmp(DF_NAMES[i], n)) return i;
    return luaL_error(ls, "no fix type \"%s\" (level, player, chunk, block_entity, entity, item_instance, structure)", n);
}

/* a mod walker (datafix.h DfModWalkFn): the glue runs the mods' walkers of the type over the compound */
static void lua_walk(void *ctx, DfType type, Nbt *tag) {
    (void)ctx;
    if (!L) return;
    mods_lock();
    if (glue_fn("datawalk")) {
        unsigned gen = g_nbt_gen;
        lua_pushstring(L, DF_NAMES[type]);
        push_view(L, tag);
        lua_pushinteger(L, datafix_data_version("minecraft"));   /* IDataWalker.process's version: the data's */
        if (glue_call(3, 1) && lua_toboolean(L, -1) == 0 && !lua_isnil(L, -1)) datafix_fail();
        lua_pop(L, 1);
        if (g_nbt_gen == gen) views_expire();
    }
    mods_unlock();
}

/* __sys.datafix_walker(type): the glue's walkers of the type are called (once per type) */
static int l_datafix_walker(lua_State *ls) {
    static uint8_t on[DF_TYPE_COUNT];
    int t = df_type_of(ls, 1);
    if (!on[t]) { on[t] = 1; datafix_mod_walker((DfType)t, lua_walk, NULL); }
    return 0;
}

/* __sys.datafix_nested(type, view): the fixer carried into a compound a walker found */
static int l_datafix_nested(lua_State *ls) {
    int t = df_type_of(ls, 1);
    Nbt *n = check_view(ls, 2);
    unsigned gen = g_nbt_gen;
    int ok = datafix_process_nested((DfType)t, n);
    g_nbt_gen = gen;   /* the nested fixes' views went; the caller's stay */
    lua_pushboolean(ls, ok);
    return 1;
}

/* __sys.datafix_data_version(mod): IDataFixerData.getVersion - the data's version for the mod, while fixing */
static int l_datafix_data_version(lua_State *ls) {
    lua_pushinteger(ls, datafix_data_version(luaL_checkstring(ls, 1)));
    return 1;
}

static int l_datafix_types(lua_State *ls) {
    lua_createtable(ls, DF_TYPE_COUNT, 0);
    for (int i = 0; i < DF_TYPE_COUNT; i++) { lua_pushstring(ls, DF_NAMES[i]); lua_rawseti(ls, -2, i + 1); }
    return 1;
}

/* ================================================================== a mod's own registries in a world (FML/Registries) */
static int g_regids_on;

/* level.dat's FML/Registries as the world opens: the glue's registries take the world's numbers */
static void regids_build(const Nbt *root, const char *dir) {
    (void)dir;
    if (!L) return;
    const Nbt *fml = root ? nbt_get(root, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    mods_lock();
    if (glue_fn("registries_world")) {
        lua_newtable(L);
        for (int i = 0; regs && regs->type == TAG_COMPOUND && i < regs->count; i++) {
            const Nbt *r = regs->children[i], *ids = nbt_get(r, "ids");
            if (!r->name || !ids || ids->type != TAG_LIST) continue;
            lua_newtable(L);
            for (int k = 0; k < ids->count; k++) {
                const char *key = nbt_string(ids->children[k], "K", NULL);
                if (!key) continue;
                lua_pushinteger(L, (int)nbt_int(ids->children[k], "V", -1));
                lua_setfield(L, -2, key);
            }
            lua_setfield(L, -2, r->name);
        }
        glue_call(1, 0);
    }
    mods_unlock();
}

/* FMLContainer.getDataForWriting: each of the glue's persistent registries as {ids, aliases, overrides, dummied,
 * blocked}, ids sorted by name */
static int cmp_k(const void *a, const void *b) {
    return strcmp(nbt_string(*(Nbt *const *)a, "K", ""), nbt_string(*(Nbt *const *)b, "K", ""));
}

static void regids_write(Nbt *regs) {
    if (!L || !regs) return;
    mods_lock();
    if (glue_fn("registries_save")) {
        glue_call(0, 1);
        lua_pushnil(L);
        while (lua_istable(L, -2) && lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                const char *name = lua_tostring(L, -2);
                nbt_remove(regs, name);
                Nbt *r = nbt_add(regs, nbt_new(TAG_COMPOUND, name));
                Nbt *ids = nbt_add(r, nbt_new(TAG_LIST, "ids"));
                ids->list_type = TAG_COMPOUND;
                lua_pushnil(L);
                while (lua_next(L, -2)) {
                    if (lua_type(L, -2) == LUA_TSTRING && lua_isnumber(L, -1)) {
                        Nbt *e = nbt_add(ids, nbt_new(TAG_COMPOUND, NULL));
                        nbt_set_string(e, "K", lua_tostring(L, -2));
                        nbt_set_int(e, TAG_INT, "V", (int)lua_tonumber(L, -1));
                    }
                    lua_pop(L, 1);
                }
                if (ids->count > 1) qsort(ids->children, (size_t)ids->count, sizeof ids->children[0], cmp_k);
                static const char *const MORE[3] = {"aliases", "overrides", "dummied"};
                for (int i = 0; i < 3; i++) {
                    Nbt *l = nbt_add(r, nbt_new(TAG_LIST, MORE[i]));
                    l->list_type = i == 2 ? TAG_STRING : TAG_COMPOUND;
                }
                nbt_add(r, nbt_new(TAG_INT_ARRAY, "blocked"));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    mods_unlock();
}

static int l_regids_hook(lua_State *ls) {
    (void)ls;
    if (g_regids_on) return 0;
    g_regids_on = 1;
    mods_reg_custom_hooks(regids_build, regids_write);
    return 0;
}

/* ================================================================== loot (loot.c's hooks) */
static int g_loot_on;

static void push_jval(lua_State *ls, const JVal *v, int depth) {
    if (!v || depth > 32) { lua_pushnil(ls); return; }
    switch (v->type) {
    case J_BOOL: lua_pushboolean(ls, v->boolean); break;
    case J_NUM: lua_pushnumber(ls, v->num); break;
    case J_STR: lua_pushstring(ls, v->str ? v->str : ""); break;
    case J_ARR:
        lua_createtable(ls, v->count, 0);
        for (int i = 0; i < v->count; i++) { push_jval(ls, v->items[i], depth + 1); lua_rawseti(ls, -2, i + 1); }
        break;
    case J_OBJ:
        lua_createtable(ls, 0, v->count);
        for (int i = 0; i < v->count; i++) if (v->keys[i]) { push_jval(ls, v->items[i], depth + 1); lua_setfield(ls, -2, v->keys[i]); }
        break;
    default: lua_pushnil(ls); break;
    }
}

static void push_loot_ctx(lua_State *ls, const LootCtx *c) {
    lua_createtable(ls, 0, 5);
    if (c) {
        if (c->looted) { lua_pushinteger(ls, c->looted->id); lua_setfield(ls, -2, "looted"); }
        if (c->killer) { lua_pushinteger(ls, c->killer->id); lua_setfield(ls, -2, "killer"); }
        if (c->killer_player) { lua_pushstring(ls, entity_player_name(c->killer_player)); lua_setfield(ls, -2, "killer_player"); }
        lua_pushnumber(ls, c->luck); lua_setfield(ls, -2, "luck");
        World *w = c->looted ? c->looted->world : c->killer ? c->killer->world : NULL;
        if (w) { lua_pushinteger(ls, w->dimension); lua_setfield(ls, -2, "dimension"); }
    }
}

/* loot.c: a function of a mod's own (validate: is it one, and are its parameters right) */
static int loot_function(const char *name, const JVal *f, ItemStack *st, JRandom *rand, const LootCtx *ctx, int validate) {
    int r = 0;
    if (!L) return 0;
    mods_lock();
    if (glue_fn("loot_function")) {
        lua_pushstring(L, name);
        push_jval(L, f, 0);
        if (validate) { glue_call(2, 1); r = lua_toboolean(L, -1); }
        else {
            push_stack(L, st);
            push_rand(L, rand);
            push_loot_ctx(L, ctx);
            glue_call(5, 1);
            if (lua_istable(L, -1) || lua_isstring(L, -1)) { ItemStack n = to_stack(L, -1); stack_free(st); *st = n; }
            r = 1;
            g_nbt_gen++;   /* the Random handed out is spent */
        }
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static int loot_condition(const char *name, const JVal *c, JRandom *rand, const LootCtx *ctx, int validate) {
    int r = 0;
    if (!L) return 0;
    mods_lock();
    if (glue_fn("loot_condition")) {
        lua_pushstring(L, name);
        push_jval(L, c, 0);
        if (validate) glue_call(2, 1);
        else {
            push_rand(L, rand);
            push_loot_ctx(L, ctx);
            glue_call(4, 1);
            g_nbt_gen++;
        }
        r = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static int l_loot_hook(lua_State *ls) {
    (void)ls;
    if (g_loot_on) return 0;
    g_loot_on = 1;
    g_loot_mod_function_hook = loot_function;
    g_loot_mod_condition_hook = loot_condition;
    return 0;
}

/* __sys.loot_generate(table, ctx {looted, killer, luck, dimension}, seed | nil) -> stacks */
static int l_loot_generate(lua_State *ls) {
    const char *table = luaL_checkstring(ls, 1);
    LootCtx c;
    JRandom r;
    ItemStack out[128];
    memset(&c, 0, sizeof c);
    World *w = server_world(lua_istable(ls, 2) ? (int)tnum(ls, 2, "dimension", 0) : 0);
    if (lua_istable(ls, 2) && w) {
        int looted = (int)tnum(ls, 2, "looted", -1), killer = (int)tnum(ls, 2, "killer", -1);
        c.looted = looted >= 0 ? world_entity_by_id(w, looted) : NULL;
        c.killer = killer >= 0 ? world_entity_by_id(w, killer) : NULL;
        if (c.killer && c.killer->kind == ENT_PLAYER) c.killer_player = c.killer;
        c.luck = (float)tnum(ls, 2, "luck", 0);
    }
    jr_seed(&r, lua_isnumber(ls, 3) ? (int64_t)lua_tonumber(ls, 3) : (int64_t)util_wall_millis());
    int n = loot_generate(table, &r, &c, out, 128);
    lua_createtable(ls, n, 0);
    for (int i = 0; i < n; i++) { push_stack(ls, &out[i]); lua_rawseti(ls, -2, i + 1); stack_free(&out[i]); }
    return 1;
}

/* __sys.resource_set_order(names) -> the names (namespace:path) in the order a HashSet<ResourceLocation> they were added
 * to in turn iterates them: ResourceLocation.hashCode is 31 * namespace.hashCode() + path.hashCode(), and two in one
 * tree bin compare by namespace, then path (compareTo) */
static int l_resource_set_order(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    int n = (int)lua_objlen(ls, 1);
    int32_t *hash = xmalloc(sizeof(int32_t) * (size_t)(n + 1));
    const char **keys = xmalloc(sizeof(char *) * (size_t)(n + 1));
    int *perm = xmalloc(sizeof(int) * (size_t)(n + 1));
    char **cmp = xmalloc(sizeof(char *) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) {
        lua_rawgeti(ls, 1, i + 1);
        keys[i] = lua_tostring(ls, -1);   /* still in the table: it stays valid */
        lua_pop(ls, 1);
        if (!keys[i]) keys[i] = "";
        const char *colon = strchr(keys[i], ':');
        char ns[128] = "minecraft";
        const char *path = keys[i];
        if (colon) { snprintf(ns, sizeof ns, "%.*s", (int)(colon - keys[i]), keys[i]); path = colon + 1; }
        hash[i] = (int32_t)((uint32_t)java_string_hash(ns) * 31u + (uint32_t)java_string_hash(path));
        /* compared as namespace, then path: a separator below every character a namespace may hold */
        size_t ln = strlen(ns), lp = strlen(path);
        cmp[i] = xmalloc(ln + lp + 2);
        memcpy(cmp[i], ns, ln);
        cmp[i][ln] = 1;
        memcpy(cmp[i] + ln + 1, path, lp + 1);
    }
    if (n) java_hashmap_order_keys(hash, (const char *const *)cmp, n, perm);
    lua_createtable(ls, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(ls, keys[perm[i]]); lua_rawseti(ls, -2, i + 1); }
    for (int i = 0; i < n; i++) free(cmp[i]);
    free(cmp);
    free(hash);
    free(keys);
    free(perm);
    return 1;
}

static int l_loot_loads(lua_State *ls) { lua_pushboolean(ls, loot_table_loads(luaL_checkstring(ls, 1))); return 1; }

/* ================================================================== what the other parts share (mod_lua_internal.h) */
int  modlua_glue_fn(const char *name) { return glue_fn(name); }
int  modlua_glue_call(int nargs, int nres) { return glue_call(nargs, nres); }
void modlua_push_nbt_view(lua_State *ls, Nbt *n) { push_view(ls, n); }
Nbt *modlua_check_nbt_view(lua_State *ls, int idx) { return check_view(ls, idx); }
void modlua_nbt_views_expire(void) { views_expire(); }
void modlua_push_stack(lua_State *ls, const ItemStack *s) { push_stack(ls, s); }
ItemStack modlua_to_stack(lua_State *ls, int idx) { return to_stack(ls, idx); }
void modlua_push_random(lua_State *ls, void *jrandom) { push_rand(ls, (JRandom *)jrandom); }
World *modlua_server_world(int dim) { return server_world(dim); }

/* ================================================================== install */

#include "mod_lua_sys_lua.inc"   /* MOD_LUA_SYS_LUA, MOD_LUA_FLUID_LUA, MOD_LUA_GUI_LUA, MOD_LUA_STRUCT_LUA: the .lua files */

/* one of the other parts, run with the glue's table (at the top of the stack), to which it adds */
static void load_part(const char *src, size_t len, const char *name) {
    if (luaL_loadbuffer(L, src, len, name) != 0) { log_warn("mods: %s", lua_tostring(L, -1)); lua_pop(L, 1); return; }
    lua_pushvalue(L, -2);
    if (lua_pcall(L, 1, 0, 0) != 0) { log_warn("mods: %s", lua_tostring(L, -1)); lua_pop(L, 1); }
}

static void set_fns(lua_State *ls, const luaL_Reg *r) { for (; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); } }

/* mod_lua_fluid.c, mod_lua_gui.c, mod_lua_struct.c add their primitives to __sys (at the top of the stack) */
void modlua_fluid_sys(lua_State *ls);
void modlua_gui_sys(lua_State *ls);
void modlua_struct_sys(lua_State *ls);
void modlua_fluid_close(void);
void modlua_gui_close(void);
void modlua_struct_close(void);

void modlua_sys_open(void) {
    static const luaL_Reg SYS[] = {
        {"call", l_call}, {"log", l_log}, {"warn", l_warn}, {"cur_mod", l_cur_mod}, {"loading", l_loading},
        {"game_dir", l_game_dir}, {"cur_world", l_cur_world}, {"world_loaded", l_world_loaded}, {"mod_loaded", l_mod_loaded},
        {"nbt_read", l_nbt_read}, {"nbt_write", l_nbt_write}, {"nbt_new", l_nbt_new}, {"random", l_new_random},
        {"colors_hook", l_colors_hook}, {"block_states", l_block_states}, {"item_info", l_item_info},
        {"tint_block", l_tint_block}, {"tint_item", l_tint_item}, {"positional", l_positional},
        {"color_handler", l_color_handler}, {"color_of", l_color_of},
        {"item_stack_colors", l_item_stack_colors},
        {"chunk_caps_listen", l_chunk_caps_listen},
        {"force", l_force}, {"forced", l_forced}, {"entity_info", l_entity_info}, {"entity_by_uuid", l_entity_by_uuid},
        {"entity_alive", l_entity_alive}, {"forced_read", l_forced_read}, {"forced_write", l_forced_write},
        {"fake_player", l_fake_player}, {"ticket_event", modlua_l_ticket_event},   /* [luagui] mod_lua.c */
        {"datafix_init", l_datafix_init}, {"datafix_types", l_datafix_types}, {"datafix_walker", l_datafix_walker},
        {"datafix_nested", l_datafix_nested}, {"datafix_data_version", l_datafix_data_version}, {"mods", l_mods}, {"name_uuid", l_name_uuid},
        {"regids_hook", l_regids_hook},
        {"loot_hook", l_loot_hook}, {"loot_generate", l_loot_generate}, {"loot_loads", l_loot_loads},
        {"resource_set_order", l_resource_set_order}, {"nbt_assign", l_nbt_assign},
        {NULL, NULL}};
    static const luaL_Reg NBT_M[] = {
        {"get", l_nbt_get}, {"set", l_nbt_set}, {"type", l_nbt_type}, {"has", l_nbt_has}, {"keys", l_nbt_keys},
        {"remove", l_nbt_remove}, {"compound", l_nbt_compound}, {"list", l_nbt_list}, {"append", l_nbt_append},
        {"len", l_nbt_len}, {"table", l_nbt_table}, {NULL, NULL}};
    static const luaL_Reg FAKE_M[] = {
        {"name", l_fp_name}, {"uuid", l_fp_uuid}, {"dimension", l_fp_dimension}, {"set_position", l_fp_set_position},
        {"position", l_fp_position}, {"set_item", l_fp_set_item}, {"item", l_fp_item}, {"select", l_fp_select},
        {"take_all", l_fp_take_all}, {"use_on", l_fp_use_on}, {"use_item", l_fp_use_item}, {"break_block", l_fp_break},
        {"attack", l_fp_attack}, {"interact", l_fp_interact}, {"set_sneaking", l_fp_set_sneaking}, {NULL, NULL}};
    static const luaL_Reg RAND_M[] = {
        {"int", l_r_int}, {"float", l_r_float}, {"double", l_r_double}, {"bool", l_r_bool}, {"long", l_r_long},
        {"gaussian", l_r_gaussian}, {"long_parts", l_r_long_parts}, {"set_seed", l_r_set_seed}, {NULL, NULL}};

    /* the NBT view's metatable: methods, then keys (l_nbt_index) */
    lua_newtable(L);
    lua_newtable(L); set_fns(L, NBT_M); lua_setfield(L, -2, "methods");
    lua_pushcfunction(L, l_nbt_index); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_nbt_newindex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, l_nbt_len); lua_setfield(L, -2, "__len");
    reg_set(&K_NBT_MT);
    luaL_newmetatable(L, "sc.sys.fakeplayer");
    lua_newtable(L); set_fns(L, FAKE_M); lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
    luaL_newmetatable(L, "sc.sys.random");
    lua_newtable(L); set_fns(L, RAND_M); lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    lua_newtable(L);
    set_fns(L, SYS);
    modlua_fluid_sys(L);
    modlua_gui_sys(L);
    modlua_struct_sys(L);
    lua_pushvalue(L, -1);
    reg_set(&K_SYS);
    /* the glue: mod_lua_sys.lua(__sys, sc) returns the engine's way in */
    if (luaL_loadbuffer(L, MOD_LUA_SYS_LUA, sizeof MOD_LUA_SYS_LUA - 1, "=mod_lua_sys.lua") != 0) {
        log_warn("mods: mod_lua_sys.lua: %s", lua_tostring(L, -1));
        lua_pop(L, 2);
        return;
    }
    lua_insert(L, -2);
    lua_getglobal(L, "sc");
    if (lua_pcall(L, 2, 1, 0) != 0) {
        log_warn("mods: mod_lua_sys.lua: %s", lua_tostring(L, -1));
        lua_pop(L, 1);
        return;
    }
    load_part(MOD_LUA_FLUID_LUA, sizeof MOD_LUA_FLUID_LUA - 1, "=mod_lua_fluid.lua");
    load_part(MOD_LUA_GUI_LUA, sizeof MOD_LUA_GUI_LUA - 1, "=mod_lua_gui.lua");
    load_part(MOD_LUA_STRUCT_LUA, sizeof MOD_LUA_STRUCT_LUA - 1, "=mod_lua_struct.lua");
    reg_set(&K_GLUE);
    mods_listen(MOD_EV_WORLD_LOAD, MOD_PRIO_HIGH, 1, world_listener, NULL);
    mods_listen(MOD_EV_WORLD_SAVE, MOD_PRIO_LOW, 1, world_listener, NULL);
    mods_listen(MOD_EV_WORLD_UNLOAD, MOD_PRIO_LOW, 1, world_listener, NULL);
    mods_listen(MOD_EV_WORLD_UNLOAD, MOD_PRIO_LOWEST, 1, fake_world_listener, NULL);
    mods_listen(MOD_EV_PLAYER_JOIN, MOD_PRIO_HIGHEST, 1, bus_listener, NULL);
    mods_listen(MOD_EV_CLIENT_DISCONNECT, MOD_PRIO_LOWEST, 1, bus_listener, NULL);
    mods_listen(MOD_EV_SERVER_STOP, MOD_PRIO_LOWEST, 1, bus_listener, NULL);
}

void modlua_sys_lifecycle(const char *phase) {
    if (!glue_fn("lifecycle")) return;
    lua_pushstring(L, phase);
    glue_call(1, 0);
}

void modlua_sys_close(void) {
    if (L && glue_fn("close")) glue_call(0, 0);
    fakes_free_all();
    datafix_mod_clear();
    g_mods_forced_merge_hook = NULL;
    for (int i = 0; i < g_forced_n; i++) nbt_free(g_forced[i].lua);
    g_forced_n = 0;
    if (g_loot_on) { g_loot_mod_function_hook = NULL; g_loot_mod_condition_hook = NULL; }
    if (g_regids_on) mods_reg_custom_hooks(NULL, NULL);
    memset(g_positional, 0, sizeof g_positional);
    memset(g_item_stack_colors, 0, sizeof g_item_stack_colors);
    if (g_mods_item_stack_color_hook == item_stack_color) g_mods_item_stack_color_hook = NULL;
    mods_models_color_handlers_drop(MODS_COLOR_LUA);
    g_colors_hooked = g_chunk_caps_on = g_regids_on = g_loot_on = 0;
    views_expire();
    modlua_fluid_close();
    modlua_gui_close();
    modlua_struct_close();
}

#endif /* SC_HAVE_LUA */
