/* mod_lua_reg.c - the third part of the sc.* API (mod_lua.c, mod_lua_ext.c): Forge's registries past blocks, items,
 * mobs and dimensions, and its files beyond one, in the shape a Lua mod uses. The registries themselves are the
 * engine's (mods_reg.c); this is the Lua half - each definition read from the mod's table, and each method a Forge
 * mod overrides (Potion.performEffect, Enchantment.calcDamageByCreature, Biome.decorate, ITradeList, ...) run as the
 * mod's function when the engine asks.
 *
 *   sc.potions       register (Potion: colour, bad / beneficial, instant, icon, attribute modifiers, isReady,
 *                    performEffect, affectEntity), type (PotionType), id
 *   sc.brewing       mix (PotionHelper.addMix), container (addContainerRecipe), recipe (BrewingRecipeRegistry)
 *   sc.enchantments  register (Enchantment: type, rarity, slots, levels, enchantability, compatibility, treasure,
 *                    curse, and the effect methods), level, max_level, list, id
 *   sc.villagers     profession (VillagerProfession with its careers and their trades), trade (VillagerCareer.addTrade)
 *   sc.sounds        register (SoundEvent), play (SoundHandler.playSound on the client)
 *   sc.biomes        register (Biome with BiomeProperties and its decorator), add_to_generation / remove_from_generation
 *                    (BiomeManager.addBiome / removeBiome), spawn / village / stronghold biomes, add_spawn /
 *                    remove_spawn (EntityRegistry), types / has_type / with_type / add_types (BiomeDictionary), id
 *   sc.advancements  trigger (CriteriaTriggers.register: a trigger of the mod's own), fire (its trigger(player)),
 *                    condition (an advancement condition type, _factories.json), grant / revoke / done
 *   sc.config.open   Forge's Configuration over any file under config/
 *
 * Everything the engine calls in here takes the bus lock (mods_lock) first, as the rest of the Lua side does. */
#include "mods.h"
#include "mods_reg.h"
#include "util.h"

#ifndef SC_HAVE_LUA

int   modlua_reg_potion_ready(const char *full, int duration, int amplifier) { (void)full; (void)duration; (void)amplifier; return -1; }
void  modlua_reg_potion_perform(const char *full, struct Entity *e, int amplifier) { (void)full; (void)e; (void)amplifier; }
void  modlua_reg_potion_affect(const char *full, struct Entity *s, struct Entity *i, struct Entity *t, int a, double h) {
    (void)full; (void)s; (void)i; (void)t; (void)a; (void)h;
}
int   modlua_reg_ench_level_fn(const char *full, const char *which, int level, int dflt) { (void)full; (void)which; (void)level; return dflt; }
int   modlua_reg_ench_stack_fn(const char *full, const char *which, const struct ItemStack *st, int dflt) { (void)full; (void)which; (void)st; return dflt; }
int   modlua_reg_ench_other_fn(const char *full, const char *other, int dflt) { (void)full; (void)other; return dflt; }
int   modlua_reg_ench_item_fn(const char *full, const char *item, int dflt) { (void)full; (void)item; return dflt; }
float modlua_reg_ench_damage_fn(const char *full, int level, int attr, float dflt) { (void)full; (void)level; (void)attr; return dflt; }
int   modlua_reg_ench_protection_fn(const char *full, int level, const struct DamageSource *s, int dflt) { (void)full; (void)level; (void)s; return dflt; }
void  modlua_reg_ench_effect_fn(const char *full, const char *which, struct Entity *a, struct Entity *b, int level) {
    (void)full; (void)which; (void)a; (void)b; (void)level;
}
void  modlua_reg_trade_fn(int handle, struct Entity *villager, JRandom *r) { (void)handle; (void)villager; (void)r; }
int   modlua_reg_biome_decorate(const char *full, struct World *w, JRandom *r, int bx, int bz) { (void)full; (void)w; (void)r; (void)bx; (void)bz; return 0; }
int   modlua_reg_biome_tree(const char *full, JRandom *r) { (void)full; (void)r; return -1; }
int   modlua_reg_adv_condition(const char *type, const char *json) { (void)type; (void)json; return -1; }
int   modlua_reg_adv_trigger_known(const char *name) { (void)name; return -1; }

#else

#include "advancements.h"
#include "block.h"
#include "entity.h"
#include "entity_internal.h"
#include "game.h"
#include "gen_biome.h"
#include "gui_enchant.h"
#include "item.h"
#include "player.h"
#include "net.h"
#include "server.h"
#include "sound.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int server_is_running(void);

static const char K_POTIONS = 0;     /* "mod:name" -> {ready, perform, affect, mod} */
static const char K_ENCHS = 0;       /* "mod:name" -> the definition's functions and mod */
static const char K_TRADES = 0;      /* handle -> {fn, mod} */
static const char K_BIOMES = 0;      /* "mod:name" -> {decorate, tree, mod} */
static const char K_TRIGGERS = 0;    /* "mod:name" -> {test, mod} */
static const char K_CONDITIONS = 0;  /* "mod:name" -> {test, mod} */
static const char K_RANDOM_MT = 0;
static int g_trade_handles;

/* fn and nargs arguments on the stack: runs as mod, in world w; nres results left on success, nothing on failure */
static int run_as(const char *mod, World *w, int nargs, int nres) {
    char saved_mod[64];
    World *saved_w = g_cur_world;
    int ok;
    if (mod_is_broken(mod)) { lua_pop(L, nargs + 1); return 0; }
    snprintf(saved_mod, sizeof saved_mod, "%s", g_cur_mod);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod);
    g_cur_world = w;
    ok = protected_call(nargs, nres, mod);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", saved_mod);
    g_cur_world = saved_w;
    return ok;
}

/* "name" in the running mod's namespace unless it has one */
static void full_name(lua_State *ls, const char *name, char *out, size_t cap) {
    if (strchr(name, ':')) snprintf(out, cap, "%s", name);
    else snprintf(out, cap, "%s:%s", cur_mod(ls), name);
}

/* a registry entry's callback table under the lock: pushes the function `which` of key in reg, with the entry's mod
 * in *mod. 0 (nothing pushed, the lock released) when there is none. The caller unlocks after its call. */
static int callback_begin(const char *reg, const char *key, const char *which, char *mod, size_t modn) {
    mods_lock();
    if (!L) { mods_unlock(); return 0; }
    reg_get(reg);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); mods_unlock(); return 0; }
    lua_getfield(L, -1, "mod");
    snprintf(mod, modn, "%s", lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    lua_getfield(L, -1, which);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1) || mod_is_broken(mod)) { lua_pop(L, 1); mods_unlock(); return 0; }
    return 1;
}

/* ================================================================== java.util.Random handed to a mod's code
 * A mod's ITradeList, decorate and getRandomTreeFeature draw from the very Random vanilla's code would - the
 * villager's, the decorator's - so the draws come in Forge's order. The object is only good during that call. */
static JRandom *random_of(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "__r");
    JRandom *r = lua_touserdata(ls, -1);
    lua_pop(ls, 1);
    if (!r) luaL_error(ls, "this Random was handed to a call that has returned");
    return r;
}
static int l_rand_int(lua_State *ls) {
    JRandom *r = random_of(ls);
    if (lua_isnoneornil(ls, 2)) { lua_pushinteger(ls, jr_next_int(r)); return 1; }
    int n = (int)luaL_checknumber(ls, 2);
    if (n <= 0) return luaL_error(ls, "bound must be positive");
    lua_pushinteger(ls, jr_next_int_n(r, n));
    return 1;
}
static int l_rand_float(lua_State *ls) { lua_pushnumber(ls, jr_next_float(random_of(ls))); return 1; }
static int l_rand_double(lua_State *ls) { lua_pushnumber(ls, jr_next_double(random_of(ls))); return 1; }
static int l_rand_bool(lua_State *ls) { lua_pushboolean(ls, jr_next_bool(random_of(ls))); return 1; }
static int l_rand_gaussian(lua_State *ls) { lua_pushnumber(ls, jr_next_gaussian(random_of(ls))); return 1; }

/* pushes a Random over r; random_end(index) makes it unusable */
static void push_random(JRandom *r) {
    lua_createtable(L, 0, 1);
    lua_pushlightuserdata(L, r);
    lua_setfield(L, -2, "__r");
    reg_get(&K_RANDOM_MT);
    lua_setmetatable(L, -2);
}
static void random_end(int idx) {
    lua_pushnil(L);
    lua_setfield(L, idx, "__r");
}

/* ================================================================== values crossing */
static void push_stack(lua_State *ls, const ItemStack *s) {
    if (stack_empty(s) || !item_by_id(s->id)) { lua_pushnil(ls); return; }
    lua_createtable(ls, 0, 4);
    push_item_name(ls, item_by_id(s->id)); lua_setfield(ls, -2, "item");
    lua_pushinteger(ls, s->count); lua_setfield(ls, -2, "count");
    lua_pushinteger(ls, s->damage); lua_setfield(ls, -2, "damage");
    if (s->tag && nbt_get(s->tag, "Potion")) { lua_pushstring(ls, nbt_string(s->tag, "Potion", "")); lua_setfield(ls, -2, "potion"); }
}

static void push_damage_source(lua_State *ls, const DamageSource *s) {
    lua_createtable(ls, 0, 10);
    lua_pushstring(ls, s && s->name ? s->name : "generic"); lua_setfield(ls, -2, "damage_type");
    if (!s) return;
    lua_pushboolean(ls, (s->flags & DS_FIRE) != 0); lua_setfield(ls, -2, "fire");
    lua_pushboolean(ls, (s->flags & DS_EXPLOSION) != 0); lua_setfield(ls, -2, "explosion");
    lua_pushboolean(ls, (s->flags & DS_PROJECTILE) != 0); lua_setfield(ls, -2, "projectile");
    lua_pushboolean(ls, (s->flags & DS_MAGIC) != 0); lua_setfield(ls, -2, "magic");
    lua_pushboolean(ls, (s->flags & DS_UNBLOCKABLE) != 0); lua_setfield(ls, -2, "unblockable");
    lua_pushboolean(ls, (s->flags & DS_ABSOLUTE) != 0); lua_setfield(ls, -2, "absolute");
    lua_pushboolean(ls, (s->flags & DS_CREATIVE) != 0); lua_setfield(ls, -2, "creative");
    if (s->source) { push_entity(ls, s->source); lua_setfield(ls, -2, "source"); }
    if (s->immediate) { push_entity(ls, s->immediate); lua_setfield(ls, -2, "immediate"); }
}

static const char *const CREATURE_NAMES[4] = {"undefined", "undead", "arthropod", "illager"};

/* a JSON value as a Lua value (an advancement's conditions, a condition's own object) */
static void push_json(lua_State *ls, const JVal *v, int depth) {
    if (!v || depth > 32) { lua_pushnil(ls); return; }
    switch (v->type) {
    case J_NULL: lua_pushnil(ls); break;
    case J_BOOL: lua_pushboolean(ls, v->boolean); break;
    case J_NUM: lua_pushnumber(ls, v->num); break;
    case J_STR: lua_pushstring(ls, v->str ? v->str : ""); break;
    case J_ARR:
        lua_createtable(ls, v->count, 0);
        for (int i = 0; i < v->count; i++) { push_json(ls, v->items[i], depth + 1); lua_rawseti(ls, -2, i + 1); }
        break;
    case J_OBJ:
        lua_createtable(ls, 0, v->count);
        for (int i = 0; i < v->count; i++) { push_json(ls, v->items[i], depth + 1); lua_setfield(ls, -2, v->keys[i]); }
        break;
    default: lua_pushnil(ls); break;
    }
}

/* an entity id argument at idx, in the optional dimension at dim_idx */
static Entity *arg_entity_id(lua_State *ls, int idx, int dim_idx) {
    World *w = arg_world(ls, dim_idx);
    int id = (int)luaL_checknumber(ls, idx);
    Entity *e = world_entity_by_id(w, id);
    if (!e) luaL_error(ls, "no entity %d in dimension %d", id, w->dimension);
    return e;
}

static const char *const SLOT_NAMES[6] = {"mainhand", "offhand", "feet", "legs", "chest", "head"};
static int slot_index(const char *s) {
    for (int i = 0; i < 6; i++) if (s && !strcmp(SLOT_NAMES[i], s)) return i;
    return -1;
}

/* ================================================================== sc.potions */
/* sc.potions.register { name, display_name, color, bad, beneficial, instant, icon / icon_index, attributes,
 * ready, perform, affect } -> "mod:name" */
static int l_potion_register(lua_State *ls) {
    ModPotionDef d;
    const char *err = NULL;
    if (!g_loading) return luaL_error(ls, "potions can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    snprintf(d.key, sizeof d.key, "%s", tstr(ls, 1, "key", ""));
    d.color = (int)tnum(ls, 1, "color", 0xFFFFFF) & 0xFFFFFF;
    d.bad = tbool(ls, 1, "bad", 0);
    d.beneficial = tbool(ls, 1, "beneficial", !d.bad);
    d.instant = tbool(ls, 1, "instant", 0);
    d.icon_index = (int)tnum(ls, 1, "icon_index", -1);
    /* an icon of the mod's own: assets/textures/<icon>.png, the 18x18 at icon_u / icon_v */
    const char *icon = tstr(ls, 1, "icon", "");
    if (icon[0]) {
        if (strchr(icon, ':')) {
            char ns[64];
            const char *c = strchr(icon, ':');
            snprintf(ns, sizeof ns, "%.*s", (int)(c - icon), icon);
            snprintf(d.icon, sizeof d.icon, "textures/%s/%s.png", ns, c + 1);
        } else snprintf(d.icon, sizeof d.icon, "textures/%s/%s.png", d.mod, icon);
    }
    d.icon_u = (int)tnum(ls, 1, "icon_u", 0);
    d.icon_v = (int)tnum(ls, 1, "icon_v", 0);
    d.icon_size = (int)tnum(ls, 1, "icon_size", 256);
    lua_getfield(ls, 1, "attributes");
    if (lua_istable(ls, -1)) {
        int at = lua_gettop(ls);
        for (int i = 1; i <= (int)lua_objlen(ls, at) && d.attr_count < 8; i++) {
            lua_rawgeti(ls, at, i);
            if (!lua_istable(ls, -1)) return luaL_error(ls, "attributes are tables {attribute, uuid, amount, operation}");
            int t = lua_gettop(ls);
            ModPotionAttr *a = &d.attrs[d.attr_count++];
            const char *an = tstr(ls, t, "attribute", "");
            a->attr = attribute_by_name(an);
            if (a->attr < 0) return luaL_error(ls, "unknown attribute \"%s\"", an);
            snprintf(a->uuid, sizeof a->uuid, "%s", tstr(ls, t, "uuid", ""));
            int64_t most, least;
            if (!uuid_from_string(a->uuid, &most, &least)) return luaL_error(ls, "attribute modifier uuid \"%s\" is not a UUID", a->uuid);
            a->amount = tnum(ls, t, "amount", 0.0);
            a->op = (int)tnum(ls, t, "operation", 0);
            if (a->op < 0 || a->op > 2) return luaL_error(ls, "an attribute modifier's operation is 0, 1 or 2");
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    static const char *const FNS[3] = {"ready", "perform", "affect"};
    int has[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        lua_getfield(ls, 1, FNS[i]);
        if (!lua_isnil(ls, -1) && !lua_isfunction(ls, -1)) return luaL_error(ls, "%s must be a function", FNS[i]);
        has[i] = lua_isfunction(ls, -1);
        lua_pop(ls, 1);
    }
    d.has_ready = has[0]; d.has_perform = has[1]; d.has_affect = has[2];
    /* getCurativeItems: what cures it when drunk or used (milk unless the mod gives a list) */
    lua_getfield(ls, 1, "curative_items");
    if (lua_istable(ls, -1)) {
        d.curative_set = 1;
        for (int i = 1; i <= (int)lua_objlen(ls, -1) && d.curative_count < 8; i++) {
            lua_rawgeti(ls, -1, i);
            if (lua_isstring(ls, -1)) snprintf(d.curative[d.curative_count++], sizeof d.curative[0], "%s", lua_tostring(ls, -1));
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    if (!mods_reg_potion(&d, &err)) return luaL_error(ls, "%s", err);
    reg_get(&K_POTIONS);
    lua_createtable(ls, 0, 4);
    for (int i = 0; i < 3; i++) { lua_getfield(ls, 1, FNS[i]); lua_setfield(ls, -2, FNS[i]); }
    lua_pushstring(ls, d.mod); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, d.full);
    lua_pop(ls, 1);
    lua_pushstring(ls, d.full);
    return 1;
}

/* sc.potions.id(name) -> Potion.getIdFromPotion, nil for none */
static int l_potion_id(lua_State *ls) {
    const char *n = luaL_checkstring(ls, 1);
    char full[160];
    int id;
    snprintf(full, sizeof full, "%s%s", strchr(n, ':') ? "" : "minecraft:", n);
    if (!potion_lookup(full, &id)) lua_pushnil(ls);
    else lua_pushinteger(ls, id);
    return 1;
}

/* an effect name ("minecraft:speed", "speed", "mod:name") as its number, -1 */
static int effect_id(const char *n) {
    char full[160];
    int id;
    snprintf(full, sizeof full, "%s%s", strchr(n, ':') ? "" : "minecraft:", n);
    return potion_lookup(full, &id) ? id : -1;
}

/* sc.potions.type { name, base, display_name, effects = {{effect, duration, amplifier, ambient, particles}, ...} } */
static int l_potion_type(lua_State *ls) {
    ModPotionTypeDef d;
    const char *err = NULL;
    if (!g_loading) return luaL_error(ls, "potion types can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.base, sizeof d.base, "%s", tstr(ls, 1, "base", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    lua_getfield(ls, 1, "effects");
    if (lua_istable(ls, -1)) {
        int et = lua_gettop(ls);
        for (int i = 1; i <= (int)lua_objlen(ls, et) && d.effect_count < 8; i++) {
            lua_rawgeti(ls, et, i);
            if (!lua_istable(ls, -1)) return luaL_error(ls, "effects are tables {effect, duration, amplifier}");
            int t = lua_gettop(ls);
            const char *en;
            lua_rawgeti(ls, t, 1);
            en = lua_isstring(ls, -1) ? lua_tostring(ls, -1) : tstr(ls, t, "effect", "");
            int id = effect_id(en);
            lua_pop(ls, 1);
            if (id < 0) return luaL_error(ls, "no effect \"%s\" (register it first)", en);
            lua_rawgeti(ls, t, 2);
            int dur = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : (int)tnum(ls, t, "duration", 0);
            lua_pop(ls, 1);
            lua_rawgeti(ls, t, 3);
            int amp = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : (int)tnum(ls, t, "amplifier", 0);
            lua_pop(ls, 1);
            d.effects[d.effect_count].potion = id;
            d.effects[d.effect_count].duration = dur;
            d.effects[d.effect_count].amplifier = amp;
            d.effects[d.effect_count].ambient = tbool(ls, t, "ambient", 0);
            d.effects[d.effect_count].particles = tbool(ls, t, "particles", 1);
            d.effect_count++;
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    if (!mods_reg_potion_type(&d, &err)) return luaL_error(ls, "%s", err);
    lua_pushstring(ls, d.full);
    return 1;
}

/* ================================================================== sc.brewing */
static const char *type_arg(lua_State *ls, int idx, char *buf, size_t n) {
    const char *s = luaL_checkstring(ls, idx);
    if (strchr(s, ':')) return s;
    snprintf(buf, n, "minecraft:%s", s);
    return buf;
}
static int l_brew_mix(lua_State *ls) {
    char a[160], b[160];
    const char *err = NULL;
    if (!mods_reg_brew_mix(type_arg(ls, 1, a, sizeof a), luaL_checkstring(ls, 2), type_arg(ls, 3, b, sizeof b), &err))
        return luaL_error(ls, "%s", err);
    return 0;
}
static int l_brew_container(lua_State *ls) {
    const char *err = NULL;
    if (!mods_reg_brew_container(luaL_checkstring(ls, 1), luaL_checkstring(ls, 2), luaL_checkstring(ls, 3), &err))
        return luaL_error(ls, "%s", err);
    return 0;
}
/* sc.brewing.recipe { input, ingredient, output, count, damage, potion }: the names are resolved when the stand first
 * asks, once every item exists */
static int l_brew_recipe(lua_State *ls) {
    const char *err = NULL;
    luaL_checktype(ls, 1, LUA_TTABLE);
    if (!mods_reg_brew_recipe(tstr(ls, 1, "input", ""), tstr(ls, 1, "ingredient", ""), tstr(ls, 1, "output", ""),
                              (int)tnum(ls, 1, "count", 1), (int)tnum(ls, 1, "damage", 0), tstr(ls, 1, "potion", ""), &err))
        return luaL_error(ls, "%s", err);
    return 0;
}

/* ================================================================== sc.enchantments */
static const char *const ENCH_FNS[] = {"min_enchantability", "max_enchantability", "can_apply", "can_apply_at_table",
                                       "compatible", "type", "damage_bonus", "protection", "on_entity_damaged",
                                       "on_user_hurt"};
#define N_ENCH_FNS ((int)(sizeof ENCH_FNS / sizeof ENCH_FNS[0]))

/* a {base, per_level} table for an enchantability that is a line in the level */
static int read_line(lua_State *ls, int t, const char *k, int *base, int *per) {
    lua_getfield(ls, t, k);
    int ok = lua_istable(ls, -1);
    if (ok) {
        *base = (int)tnum(ls, lua_gettop(ls), "base", 1);
        *per = (int)tnum(ls, lua_gettop(ls), "per_level", 0);
    }
    lua_pop(ls, 1);
    return ok;
}

static int l_ench_register(lua_State *ls) {
    ModEnchDef d;
    const char *err = NULL;
    int fn[N_ENCH_FNS];
    if (!g_loading) return luaL_error(ls, "enchantments can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    snprintf(d.key, sizeof d.key, "%s", tstr(ls, 1, "key", ""));
    for (int i = 0; i < N_ENCH_FNS; i++) {
        lua_getfield(ls, 1, ENCH_FNS[i]);
        fn[i] = lua_isfunction(ls, -1);
        lua_pop(ls, 1);
    }
    /* Enchantment.Rarity */
    const char *rar = tstr(ls, 1, "rarity", "common");
    if (!strcmp(rar, "common")) d.weight = 10;
    else if (!strcmp(rar, "uncommon")) d.weight = 5;
    else if (!strcmp(rar, "rare")) d.weight = 2;
    else if (!strcmp(rar, "very_rare")) d.weight = 1;
    else return luaL_error(ls, "rarity is common, uncommon, rare or very_rare");
    /* EnumEnchantmentType, or EnumHelper.addEnchantmentType's predicate */
    if (fn[5]) d.type = MOD_ENCH_CUSTOM_TYPE, d.has_type_fn = 1;
    else {
        const char *ty = tstr(ls, 1, "type", "all");
        d.type = ench_type_by_name(ty);
        if (d.type < 0) return luaL_error(ls, "unknown enchantment type \"%s\"", ty);
    }
    lua_getfield(ls, 1, "slots");
    if (lua_istable(ls, -1)) {
        for (int i = 1; i <= (int)lua_objlen(ls, -1); i++) {
            lua_rawgeti(ls, -1, i);
            int s = slot_index(lua_tostring(ls, -1));
            lua_pop(ls, 1);
            if (s < 0) return luaL_error(ls, "slots are mainhand, offhand, feet, legs, chest, head");
            d.slots |= 1 << s;
        }
    } else d.slots = 1 << EQ_MAINHAND;
    lua_pop(ls, 1);
    d.min_level = (int)tnum(ls, 1, "min_level", 1);
    d.max_level = (int)tnum(ls, 1, "max_level", 1);
    if (!fn[0] && read_line(ls, 1, "min_enchantability", &d.min_base, &d.min_per_level)) {}
    else { d.min_base = 11; d.min_per_level = 10; }   /* Enchantment's 1 + level * 10 */
    if (!fn[1] && read_line(ls, 1, "max_enchantability", &d.max_base, &d.max_per_level)) d.max_set = 1;
    d.has_min = fn[0]; d.has_max = fn[1];
    d.has_can_apply = fn[2]; d.has_can_apply_table = fn[3]; d.has_compatible = fn[4];
    d.has_damage_bonus = fn[6]; d.has_protection = fn[7]; d.has_on_damaged = fn[8]; d.has_on_user_hurt = fn[9];
    d.treasure = tbool(ls, 1, "treasure", 0);
    d.curse = tbool(ls, 1, "curse", 0);
    d.allowed_on_books = tbool(ls, 1, "allowed_on_books", 1);
    lua_getfield(ls, 1, "incompatible");
    if (lua_istable(ls, -1)) {
        for (int i = 1; i <= (int)lua_objlen(ls, -1) && d.incompatible_count < 16; i++) {
            lua_rawgeti(ls, -1, i);
            const char *o = lua_tostring(ls, -1);
            if (o) snprintf(d.incompatible[d.incompatible_count++], sizeof d.incompatible[0], "%s%s", strchr(o, ':') ? "" : "minecraft:", o);
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    if (!mods_reg_ench(&d, &err)) return luaL_error(ls, "%s", err);
    reg_get(&K_ENCHS);
    lua_createtable(ls, 0, N_ENCH_FNS + 1);
    for (int i = 0; i < N_ENCH_FNS; i++) if (fn[i]) { lua_getfield(ls, 1, ENCH_FNS[i]); lua_setfield(ls, -2, ENCH_FNS[i]); }
    lua_pushstring(ls, d.mod); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, d.full);
    lua_pop(ls, 1);
    lua_pushstring(ls, d.full);
    return 1;
}

static int ench_arg(lua_State *ls, int idx) {
    int id = ench_lookup(luaL_checkstring(ls, idx));
    if (id < 0) luaL_error(ls, "no enchantment \"%s\"", lua_tostring(ls, idx));
    return id;
}

/* EnchantmentHelper.getEnchantmentLevel(ench, stack): the first entry for it */
static int stack_ench_level(const ItemStack *st, int id) {
    EnchData d[64];
    int n = ench_get_enchantments(st, d, 64);
    for (int i = 0; i < n; i++) if (d[i].id == id) return d[i].level;
    return 0;
}

/* sc.enchantments.level(ench, entity id, slot [, dim]) */
static int l_ench_level(lua_State *ls) {
    int id = ench_arg(ls, 1);
    Entity *e = arg_entity_id(ls, 2, 4);
    int slot = slot_index(luaL_optstring(ls, 3, "mainhand"));
    if (slot < 0) return luaL_error(ls, "slots are mainhand, offhand, feet, legs, chest, head");
    lua_pushinteger(ls, stack_ench_level(entity_equipment(e, slot), id));
    return 1;
}

/* sc.enchantments.max_level(ench, entity id [, dim]): getMaxEnchantmentLevel over the enchantment's slots */
static int l_ench_max_level(lua_State *ls) {
    int id = ench_arg(ls, 1);
    Entity *e = arg_entity_id(ls, 2, 3);
    const ModEnchDef *m = mods_reg_ench_by_id(id);
    int best = 0;
    for (int s = 0; s < 6; s++) {
        if (m && !(m->slots & (1 << s))) continue;
        int l = stack_ench_level(entity_equipment(e, s), id);
        if (l > best) best = l;
    }
    lua_pushinteger(ls, best);
    return 1;
}

/* sc.enchantments.list(entity id, slot [, dim]) -> {[name] = level} (EnchantmentHelper.getEnchantments) */
static int l_ench_list(lua_State *ls) {
    Entity *e = arg_entity_id(ls, 1, 3);
    int slot = slot_index(luaL_optstring(ls, 2, "mainhand"));
    if (slot < 0) return luaL_error(ls, "slots are mainhand, offhand, feet, legs, chest, head");
    EnchData d[64];
    int n = ench_get_enchantments(entity_equipment(e, slot), d, 64);
    lua_createtable(ls, 0, n);
    for (int i = 0; i < n; i++) {
        const char *rn = ench_registry_name(d[i].id);
        char key[200];
        snprintf(key, sizeof key, "%s%s", strchr(rn, ':') ? "" : "minecraft:", rn);
        lua_pushinteger(ls, d[i].level);
        lua_setfield(ls, -2, key);
    }
    return 1;
}

static int l_ench_id(lua_State *ls) {
    int id = ench_lookup(luaL_checkstring(ls, 1));
    if (id < 0) lua_pushnil(ls);
    else lua_pushinteger(ls, id);
    return 1;
}

/* ================================================================== sc.villagers */
static const char *const TRADE_KINDS[] = {NULL, "emerald_for", "sell", "buy", "enchanted", "enchanted_book", "buy1"};

/* a {min, max} PriceInfo (or a number) at field k */
static void price_info(lua_State *ls, int t, const char *k, int *a, int *b, int da, int db) {
    lua_getfield(ls, t, k);
    if (lua_isnumber(ls, -1)) *a = *b = (int)lua_tonumber(ls, -1);
    else if (lua_istable(ls, -1)) {
        lua_rawgeti(ls, -1, 1); *a = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : da; lua_pop(ls, 1);
        lua_rawgeti(ls, -1, 2); *b = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : *a; lua_pop(ls, 1);
    } else { *a = da; *b = db; }
    lua_pop(ls, 1);
}

/* one trade at stack index idx (a table of one of vanilla's ITradeList shapes, or a function) into t */
static void read_trade(lua_State *ls, int idx, ModTradeDef *t) {
    if (lua_isfunction(ls, idx)) {
        t->kind = MOD_TRADE_FN;
        t->handle = ++g_trade_handles;
        reg_get(&K_TRADES);
        lua_createtable(ls, 0, 2);
        lua_pushvalue(ls, idx); lua_setfield(ls, -2, "fn");
        lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
        lua_rawseti(ls, -2, t->handle);
        lua_pop(ls, 1);
        return;
    }
    if (!lua_istable(ls, idx)) { luaL_error(ls, "a trade is a table or a function"); return; }
    /* which of the shapes: a fixed recipe (buy1) first, then a bought item with an emerald (buy, with sell), then the
     * single-item ones, the plain sell last since buy's shape has a sell too */
    static const int ORDER[] = {MOD_TRADE_FIXED, MOD_TRADE_ITEM_AND_EMERALD, MOD_TRADE_EMERALD_FOR_ITEMS,
                                MOD_TRADE_ENCHANTED_ITEM, MOD_TRADE_ENCHANTED_BOOK, MOD_TRADE_ITEM_FOR_EMERALDS};
    t->kind = -1;
    for (int i = 0; i < (int)(sizeof ORDER / sizeof ORDER[0]) && t->kind < 0; i++) {
        lua_getfield(ls, idx, TRADE_KINDS[ORDER[i]]);
        if (!lua_isnil(ls, -1)) t->kind = ORDER[i];
        lua_pop(ls, 1);
    }
    switch (t->kind) {
    case MOD_TRADE_EMERALD_FOR_ITEMS:             /* EntityVillager.EmeraldForItems */
        snprintf(t->item, sizeof t->item, "%s", tstr(ls, idx, "emerald_for", ""));
        price_info(ls, idx, "price", &t->p1, &t->p2, 1, 1);
        break;
    case MOD_TRADE_ITEM_FOR_EMERALDS:             /* ListItemForEmeralds */
        snprintf(t->item, sizeof t->item, "%s", tstr(ls, idx, "sell", ""));
        price_info(ls, idx, "price", &t->p1, &t->p2, 1, 1);
        break;
    case MOD_TRADE_ITEM_AND_EMERALD:              /* ItemAndEmeraldToItem */
        snprintf(t->item, sizeof t->item, "%s", tstr(ls, idx, "buy", ""));
        snprintf(t->item2, sizeof t->item2, "%s", tstr(ls, idx, "sell", ""));
        price_info(ls, idx, "buy_count", &t->p1, &t->p2, 1, 1);
        price_info(ls, idx, "sell_count", &t->q1, &t->q2, 1, 1);
        break;
    case MOD_TRADE_ENCHANTED_ITEM:                /* ListEnchantedItemForEmeralds */
        snprintf(t->item, sizeof t->item, "%s", tstr(ls, idx, "enchanted", ""));
        price_info(ls, idx, "price", &t->p1, &t->p2, 1, 1);
        break;
    case MOD_TRADE_ENCHANTED_BOOK: break;         /* ListEnchantedBookForEmeralds */
    case MOD_TRADE_FIXED:                         /* a MerchantRecipe as it stands */
        snprintf(t->buy1, sizeof t->buy1, "%s", tstr(ls, idx, "buy1", ""));
        snprintf(t->buy2, sizeof t->buy2, "%s", tstr(ls, idx, "buy2", ""));
        snprintf(t->sell, sizeof t->sell, "%s", tstr(ls, idx, "sell", ""));
        t->max_uses = (int)tnum(ls, idx, "max_uses", 7);
        break;
    default:
        luaL_error(ls, "a trade is {emerald_for, price}, {sell, price}, {buy, buy_count, sell, sell_count}, "
                       "{enchanted, price}, {enchanted_book = true}, {buy1, buy2, sell, max_uses} or a function");
    }
}

/* a career's trades table {[level] = {trade, ...}} at idx for (profession, career) */
static void read_trades(lua_State *ls, int idx, const char *prof, const char *career) {
    if (!lua_istable(ls, idx)) return;
    for (int level = 1; level <= 32; level++) {
        lua_rawgeti(ls, idx, level);
        int lt = lua_gettop(ls);
        for (int i = 1; lua_istable(ls, lt) && i <= (int)lua_objlen(ls, lt); i++) {
            ModTradeDef t;
            const char *err = NULL;
            memset(&t, 0, sizeof t);
            snprintf(t.profession, sizeof t.profession, "%s", prof);
            snprintf(t.career, sizeof t.career, "%s", career);
            t.level = level;
            lua_rawgeti(ls, lt, i);
            read_trade(ls, lua_gettop(ls), &t);
            lua_pop(ls, 1);
            if (!mods_reg_trade(&t, &err)) luaL_error(ls, "%s", err);
        }
        lua_pop(ls, 1);
    }
}

/* sc.villagers.profession { name, skin, zombie_skin, careers = {{name, display_name, trades = {[level] = {...}}}} } */
static int l_vill_profession(lua_State *ls) {
    ModProfessionDef d;
    const char *err = NULL;
    if (!g_loading) return luaL_error(ls, "professions can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    const char *skin = tstr(ls, 1, "skin", ""), *zs = tstr(ls, 1, "zombie_skin", "");
    if (skin[0]) snprintf(d.skin, sizeof d.skin, "textures/%s/%s.png", d.mod, skin);
    if (zs[0]) snprintf(d.zombie_skin, sizeof d.zombie_skin, "textures/%s/%s.png", d.mod, zs);
    lua_getfield(ls, 1, "careers");
    int ct = lua_gettop(ls);
    if (!lua_istable(ls, ct)) return luaL_error(ls, "a profession has careers = {{name = ...}, ...}");
    for (int i = 1; i <= (int)lua_objlen(ls, ct) && d.career_count < 16; i++) {
        lua_rawgeti(ls, ct, i);
        int t = lua_gettop(ls);
        snprintf(d.careers[d.career_count], sizeof d.careers[0], "%s", tstr(ls, t, "name", ""));
        snprintf(d.career_display[d.career_count], sizeof d.career_display[0], "%s", tstr(ls, t, "display_name", ""));
        if (!d.careers[d.career_count][0]) return luaL_error(ls, "a career needs a name");
        d.career_count++;
        lua_pop(ls, 1);
    }
    if (!mods_reg_profession(&d, &err)) return luaL_error(ls, "%s", err);
    for (int i = 1; i <= (int)lua_objlen(ls, ct); i++) {
        lua_rawgeti(ls, ct, i);
        lua_getfield(ls, -1, "trades");
        read_trades(ls, lua_gettop(ls), d.full, d.careers[i - 1]);
        lua_pop(ls, 2);
    }
    lua_pop(ls, 1);
    lua_pushstring(ls, d.full);
    return 1;
}

/* sc.villagers.trade(profession, career, level, trade): VillagerCareer.addTrade, on any profession's career */
static int l_vill_trade(lua_State *ls) {
    ModTradeDef t;
    const char *err = NULL;
    memset(&t, 0, sizeof t);
    const char *p = luaL_checkstring(ls, 1);
    snprintf(t.profession, sizeof t.profession, "%s%s", strchr(p, ':') ? "" : "minecraft:", p);
    snprintf(t.career, sizeof t.career, "%s", luaL_checkstring(ls, 2));
    t.level = (int)luaL_checknumber(ls, 3);
    read_trade(ls, 4, &t);
    if (!mods_reg_trade(&t, &err)) return luaL_error(ls, "%s", err);
    return 0;
}

/* ================================================================== sc.sounds */
static int l_sound_register(lua_State *ls) {
    char full[160];
    const char *err = NULL;
    full_name(ls, luaL_checkstring(ls, 1), full, sizeof full);
    if (mods_reg_sound(full, &err) < 0) return luaL_error(ls, "%s", err);
    lua_pushstring(ls, full);
    return 1;
}

/* sc.sounds.play(name [, {volume, pitch, category, x, y, z}]): SoundHandler.playSound on the client - at the listener
 * (PositionedSoundRecord.getMasterRecord) or at a place */
static int l_sound_play(lua_State *ls) {
    char full[160];
    full_name(ls, luaL_checkstring(ls, 1), full, sizeof full);
    /* SoundHandler is the client's (a Forge mod calling it from the server's side fails as this does) */
    if (g_server.thread && net_thread_is_current(g_server.thread))
        return luaL_error(ls, "sc.sounds.play is the client's: the server plays a sound with sc.world.play_sound");
    float vol = 1.0f, pitch = 1.0f;
    int cat = SC_MASTER, at = 0;
    double x = 0, y = 0, z = 0;
    if (lua_istable(ls, 2)) {
        vol = (float)tnum(ls, 2, "volume", 1.0);
        pitch = (float)tnum(ls, 2, "pitch", 1.0);
        lua_getfield(ls, 2, "x"); at = lua_isnumber(ls, -1); lua_pop(ls, 1);
        x = tnum(ls, 2, "x", 0); y = tnum(ls, 2, "y", 0); z = tnum(ls, 2, "z", 0);
        static const char *const CATS[] = {"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice"};
        const char *c = tstr(ls, 2, "category", at ? "block" : "master");
        cat = -1;
        for (int i = 0; i < 10; i++) if (!strcmp(CATS[i], c)) cat = i;
        if (cat < 0) return luaL_error(ls, "unknown sound category \"%s\"", c);
    }
    if (!at && g_game.player) { x = g_game.player->e.posX; y = g_game.player->e.posY; z = g_game.player->e.posZ; }
    sound_play_at(full, cat, (float)x, (float)y, (float)z, vol, pitch);
    return 0;
}

/* ================================================================== sc.biomes */
static int biome_arg(lua_State *ls, int idx) {
    const char *n = luaL_checkstring(ls, idx);
    int id = mods_reg_biome_id(n);
    if (id < 0) luaL_error(ls, "no biome \"%s\"", n);
    return id;
}

static const char *const CATEGORIES[4] = {"monster", "creature", "ambient", "water"};
static int category_arg(const char *s) {
    for (int i = 0; i < 4; i++) if (s && !strcmp(CATEGORIES[i], s)) return i == 3 ? CAT_WATER_CREATURE : i;
    if (s && !strcmp(s, "water_creature")) return CAT_WATER_CREATURE;
    return -1;
}

/* a block name ("minecraft:sand", "minecraft:stone@1") as the legacy (id << 4 | meta) a biome's top block is */
static uint16_t legacy_block(lua_State *ls, const char *spec) {
    char name[160];
    int meta = 0;
    snprintf(name, sizeof name, "%s", spec);
    char *at = strchr(name, '@');
    if (at) { *at = 0; meta = atoi(at + 1); }
    const Block *b = block_by_name(strncmp(name, "minecraft:", 10) ? name : name + 10);
    if (!b) b = block_by_name(name);
    if (!b) { luaL_error(ls, "no block \"%s\"", spec); return 0; }
    return (uint16_t)((b->id << 4) | (meta & 15));
}

static int type_bits(lua_State *ls, int idx, uint64_t *out) {
    *out = 0;
    if (!lua_istable(ls, idx)) return 0;
    for (int i = 1; i <= (int)lua_objlen(ls, idx); i++) {
        lua_rawgeti(ls, idx, i);
        int t = mods_reg_biome_type_index(lua_tostring(ls, -1));
        lua_pop(ls, 1);
        if (t < 0) return luaL_error(ls, "too many biome types");
        *out |= (uint64_t)1 << t;
    }
    return 1;
}

static const char *const BM_TYPES[BMT_COUNT] = {"desert", "warm", "cool", "icy"};
static int ci_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}
static int bm_type(lua_State *ls, const char *s) {
    for (int i = 0; i < BMT_COUNT; i++) if (s && ci_eq(BM_TYPES[i], s)) return i;
    return luaL_error(ls, "BiomeManager types are desert, warm, cool and icy");
}

static int l_biome_register(lua_State *ls) {
    ModBiomeDef d;
    const char *err = NULL;
    if (!g_loading) return luaL_error(ls, "biomes can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    snprintf(d.base, sizeof d.base, "%s", tstr(ls, 1, "base", ""));
    /* BiomeProperties' defaults */
    d.base_height = (float)tnum(ls, 1, "base_height", 0.1);
    d.height_variation = (float)tnum(ls, 1, "height_variation", 0.2);
    d.temperature = (float)tnum(ls, 1, "temperature", 0.5);
    d.rainfall = (float)tnum(ls, 1, "rainfall", 0.5);
    d.water_color = (int)tnum(ls, 1, "water_color", 0xFFFFFF);
    d.snow = tbool(ls, 1, "snow", 0);
    d.rain = tbool(ls, 1, "rain", 1);
    d.grass_color = (int)tnum(ls, 1, "grass_color", -1);
    d.foliage_color = (int)tnum(ls, 1, "foliage_color", -1);
    d.sky_color = (int)tnum(ls, 1, "sky_color", -1);
    const char *top = tstr(ls, 1, "top_block", ""), *fill = tstr(ls, 1, "filler_block", "");
    if (top[0]) d.top_block = legacy_block(ls, top);
    if (fill[0]) d.filler_block = legacy_block(ls, fill);
    snprintf(d.mutation_of, sizeof d.mutation_of, "%s", tstr(ls, 1, "mutation_of", ""));
    d.spawning_chance = (float)tnum(ls, 1, "spawning_chance", -1.0);
    /* BiomeDecorator */
    d.trees = d.flowers = d.grass = d.dead_bush = d.mushrooms = d.reeds = d.cacti = -1;
    d.gravel = d.sand = d.clay = d.big_mushrooms = d.waterlily = -1;
    d.extra_tree_chance = -1.0f;
    lua_getfield(ls, 1, "decorator");
    if (lua_istable(ls, -1)) {
        int t = lua_gettop(ls);
        d.trees = (int)tnum(ls, t, "trees", -1);
        d.flowers = (int)tnum(ls, t, "flowers", -1);
        d.grass = (int)tnum(ls, t, "grass", -1);
        d.dead_bush = (int)tnum(ls, t, "dead_bushes", -1);
        d.mushrooms = (int)tnum(ls, t, "mushrooms", -1);
        d.reeds = (int)tnum(ls, t, "reeds", -1);
        d.cacti = (int)tnum(ls, t, "cacti", -1);
        d.gravel = (int)tnum(ls, t, "gravel", -1);
        d.sand = (int)tnum(ls, t, "sand", -1);
        d.clay = (int)tnum(ls, t, "clay", -1);
        d.big_mushrooms = (int)tnum(ls, t, "big_mushrooms", -1);
        d.waterlily = (int)tnum(ls, t, "waterlilies", -1);
        d.extra_tree_chance = (float)tnum(ls, t, "extra_tree_chance", -1.0);
    }
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "types");
    type_bits(ls, lua_gettop(ls), &d.types);
    lua_pop(ls, 1);
    /* spawns = {creature = {{entity, weight, min, max}, ...}, ...}: the categories it names replace its class's */
    lua_getfield(ls, 1, "spawns");
    if (lua_istable(ls, -1)) {
        int st = lua_gettop(ls);
        static const char *const SC[4] = {"monster", "creature", "ambient", "water"};
        for (int c = 0; c < 4; c++) {
            lua_getfield(ls, st, SC[c]);
            int lt = lua_gettop(ls);
            if (lua_istable(ls, lt)) {
                int cat = category_arg(SC[c]);
                d.spawn_set[cat] = 1;
                for (int i = 1; i <= (int)lua_objlen(ls, lt) && d.spawn_count < 32; i++) {
                    lua_rawgeti(ls, lt, i);
                    int et = lua_gettop(ls);
                    ModBiomeSpawn *s = &d.spawns[d.spawn_count++];
                    s->category = cat;
                    lua_rawgeti(ls, et, 1); snprintf(s->entity, sizeof s->entity, "%s", lua_isstring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
                    lua_rawgeti(ls, et, 2); s->weight = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : 1; lua_pop(ls, 1);
                    lua_rawgeti(ls, et, 3); s->min = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : 1; lua_pop(ls, 1);
                    lua_rawgeti(ls, et, 4); s->max = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : s->min; lua_pop(ls, 1);
                    if (!s->entity[0]) return luaL_error(ls, "a spawn entry is {entity, weight, min, max}");
                    lua_pop(ls, 1);
                }
            }
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "decorate"); d.has_decorate = lua_isfunction(ls, -1); lua_pop(ls, 1);
    lua_getfield(ls, 1, "tree"); d.has_tree = lua_isfunction(ls, -1); lua_pop(ls, 1);
    if (!mods_reg_biome(&d, &err)) return luaL_error(ls, "%s", err);
    /* BiomeManager: generation = {{"warm", 10}, ...}, spawn_biome, village, stronghold, ocean */
    lua_getfield(ls, 1, "generation");
    if (lua_istable(ls, -1)) {
        int gt = lua_gettop(ls);
        for (int i = 1; i <= (int)lua_objlen(ls, gt); i++) {
            lua_rawgeti(ls, gt, i);
            lua_rawgeti(ls, -1, 1);
            int ty = bm_type(ls, lua_tostring(ls, -1));
            lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 2);
            int w = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : 10;
            lua_pop(ls, 2);
            biome_manager_add(ty, d.id, w);
        }
    }
    lua_pop(ls, 1);
    if (tbool(ls, 1, "spawn_biome", 0)) biome_manager_spawn(d.id, 1);
    if (tbool(ls, 1, "village", 0)) biome_manager_village(d.id, 1);
    lua_getfield(ls, 1, "stronghold");
    if (lua_isboolean(ls, -1)) biome_manager_stronghold(d.id, lua_toboolean(ls, -1));
    lua_pop(ls, 1);
    if (tbool(ls, 1, "ocean", 0)) biome_manager_ocean(d.id);
    reg_get(&K_BIOMES);
    lua_createtable(ls, 0, 3);
    lua_getfield(ls, 1, "decorate"); lua_setfield(ls, -2, "decorate");
    lua_getfield(ls, 1, "tree"); lua_setfield(ls, -2, "tree");
    lua_pushstring(ls, d.mod); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, d.full);
    lua_pop(ls, 1);
    lua_pushstring(ls, d.full);
    return 1;
}

static int l_biome_id(lua_State *ls) {
    int id = mods_reg_biome_id(luaL_checkstring(ls, 1));
    if (id < 0) lua_pushnil(ls);
    else lua_pushinteger(ls, id);
    return 1;
}

static int l_biome_gen_add(lua_State *ls) {
    if (!g_loading) return luaL_error(ls, "BiomeManager's lists can only be changed while the mod loads");
    biome_manager_add(bm_type(ls, luaL_checkstring(ls, 1)), biome_arg(ls, 2), (int)luaL_optnumber(ls, 3, 10));
    return 0;
}
static int l_biome_gen_remove(lua_State *ls) {
    if (!g_loading) return luaL_error(ls, "BiomeManager's lists can only be changed while the mod loads");
    lua_pushboolean(ls, biome_manager_remove(bm_type(ls, luaL_checkstring(ls, 1)), biome_arg(ls, 2)));
    return 1;
}
static int l_biome_spawn_biome(lua_State *ls) { biome_manager_spawn(biome_arg(ls, 1), lua_isnoneornil(ls, 2) || lua_toboolean(ls, 2)); return 0; }
static int l_biome_village(lua_State *ls) { biome_manager_village(biome_arg(ls, 1), lua_isnoneornil(ls, 2) || lua_toboolean(ls, 2)); return 0; }
static int l_biome_stronghold(lua_State *ls) { biome_manager_stronghold(biome_arg(ls, 1), lua_isnoneornil(ls, 2) || lua_toboolean(ls, 2)); return 0; }

/* the biome argument of add_spawn / remove_spawn: one name or a list of them */
static int biome_list(lua_State *ls, int idx, int *out, int max) {
    int n = 0;
    if (lua_istable(ls, idx)) {
        for (int i = 1; i <= (int)lua_objlen(ls, idx) && n < max; i++) {
            lua_rawgeti(ls, idx, i);
            out[n++] = biome_arg(ls, lua_gettop(ls));
            lua_pop(ls, 1);
        }
    } else out[n++] = biome_arg(ls, idx);
    return n;
}

/* sc.biomes.add_spawn(biomes, category, entity, weight, min, max): EntityRegistry.addSpawn */
static int l_biome_add_spawn(lua_State *ls) {
    int ids[256], n = biome_list(ls, 1, ids, 256);
    int cat = category_arg(luaL_checkstring(ls, 2));
    if (cat < 0) return luaL_error(ls, "categories are monster, creature, ambient and water");
    const char *ent = luaL_checkstring(ls, 3);
    for (int i = 0; i < n; i++)
        mods_reg_biome_add_spawn(ids[i], cat, ent, (int)luaL_checknumber(ls, 4), (int)luaL_checknumber(ls, 5), (int)luaL_checknumber(ls, 6));
    return 0;
}
static int l_biome_remove_spawn(lua_State *ls) {
    int ids[256], n = biome_list(ls, 1, ids, 256);
    int cat = category_arg(luaL_checkstring(ls, 2));
    if (cat < 0) return luaL_error(ls, "categories are monster, creature, ambient and water");
    for (int i = 0; i < n; i++) mods_reg_biome_remove_spawn(ids[i], cat, luaL_checkstring(ls, 3));
    return 0;
}

static void push_types(lua_State *ls, uint64_t t) {
    int n = 0;
    lua_newtable(ls);
    for (int i = 0; i < 64; i++) if (t & ((uint64_t)1 << i)) { lua_pushstring(ls, mods_reg_biome_type_name(i)); lua_rawseti(ls, -2, ++n); }
}
static int l_biome_types(lua_State *ls) { push_types(ls, mods_reg_biome_types(biome_arg(ls, 1))); return 1; }
static int l_biome_has_type(lua_State *ls) {
    int b = biome_arg(ls, 1), t = mods_reg_biome_type_index(luaL_checkstring(ls, 2));
    lua_pushboolean(ls, t >= 0 && (mods_reg_biome_types(b) & ((uint64_t)1 << t)) != 0);
    return 1;
}
static int l_biome_add_types(lua_State *ls) {
    uint64_t bits;
    int b = biome_arg(ls, 1);
    luaL_checktype(ls, 2, LUA_TTABLE);
    type_bits(ls, 2, &bits);
    mods_reg_biome_add_types(b, bits);
    return 0;
}
/* BiomeDictionary.getBiomes(type): every biome whose types hold it (only those its getTypes was asked of, or that
 * were given types, as Forge's sets are filled) - here every biome of the game's registry */
static int l_biome_with_type(lua_State *ls) {
    int t = mods_reg_biome_type_index(luaL_checkstring(ls, 1)), n = 0;
    lua_newtable(ls);
    gen_biomes_init();
    for (int b = 0; t >= 0 && b < 256; b++) {
        if (!biome_valid(b) || !(mods_reg_biome_types(b) & ((uint64_t)1 << t))) continue;
        const char *rn = gen_biomes[b].reg_name;
        if (strchr(rn, ':')) lua_pushstring(ls, rn);
        else lua_pushfstring(ls, "minecraft:%s", rn);
        lua_rawseti(ls, -2, ++n);
    }
    return 1;
}

/* ================================================================== sc.advancements */
static int l_adv_trigger(lua_State *ls) {
    char full[160];
    if (!g_loading) return luaL_error(ls, "triggers can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    full_name(ls, tstr(ls, 1, "name", ""), full, sizeof full);
    lua_getfield(ls, 1, "test");
    if (!lua_isfunction(ls, -1)) return luaL_error(ls, "a trigger has test = function(conditions, data, player)");
    lua_pop(ls, 1);
    reg_get(&K_TRIGGERS);
    lua_createtable(ls, 0, 2);
    lua_getfield(ls, 1, "test"); lua_setfield(ls, -2, "test");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, full);
    lua_pop(ls, 1);
    lua_pushstring(ls, full);
    return 1;
}

static int l_adv_condition(lua_State *ls) {
    char full[160];
    if (!g_loading) return luaL_error(ls, "conditions can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    full_name(ls, tstr(ls, 1, "name", ""), full, sizeof full);
    lua_getfield(ls, 1, "test");
    if (!lua_isfunction(ls, -1)) return luaL_error(ls, "a condition has test = function(json)");
    lua_pop(ls, 1);
    reg_get(&K_CONDITIONS);
    lua_createtable(ls, 0, 2);
    lua_getfield(ls, 1, "test"); lua_setfield(ls, -2, "test");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, full);
    lua_pop(ls, 1);
    lua_pushstring(ls, full);
    return 1;
}

/* a player the server serves, by name */
static Player *served_player(lua_State *ls, int idx) {
    ServerPlayer *sp = NULL;
    Player *p = arg_player(ls, idx, &sp);
    if (!sp) luaL_error(ls, "\"%s\" is not a player of a running server", lua_tostring(ls, idx));
    return p;
}

static Advancement *adv_arg(lua_State *ls, int idx) {
    Advancement *a = adv_get(luaL_checkstring(ls, idx));
    if (!a) luaL_error(ls, "no advancement \"%s\"", lua_tostring(ls, idx));
    return a;
}

/* ICriterionTrigger.trigger(player, data): each criterion of the trigger the player has not got yet is tested with
 * the mod's test(conditions, data, player), and granted when it passes */
static int l_adv_fire(lua_State *ls) {
    Player *p = served_player(ls, 1);
    char full[160];
    full_name(ls, luaL_checkstring(ls, 2), full, sizeof full);
    reg_get(&K_TRIGGERS);
    lua_getfield(ls, -1, full);
    lua_remove(ls, -2);
    if (!lua_istable(ls, -1)) return luaL_error(ls, "no trigger \"%s\"", full);
    int tt = lua_gettop(ls);
    lua_getfield(ls, tt, "mod");
    char mod[64];
    snprintf(mod, sizeof mod, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "");
    lua_pop(ls, 1);
    int granted = 0;
    for (int i = 0; i < adv_count(); i++) {
        Advancement *a = adv_at(i);
        for (int k = 0; a && k < a->criteria_count; k++) {
            AdvCriterion *c = &a->criteria[k];
            if (!c->mod_trigger || strcmp(c->mod_trigger, full) || adv_player_obtained(p, a, k, NULL)) continue;
            JVal *cj = json_parse(c->mod_conditions ? c->mod_conditions : "{}");
            lua_getfield(ls, tt, "test");
            push_json(ls, cj, 0);
            json_free(cj);
            lua_pushvalue(ls, 3);
            push_entity(ls, &p->e);
            int pass = 0;
            if (run_as(mod, p->e.world, 3, 1)) { pass = lua_toboolean(ls, -1); lua_pop(ls, 1); }
            if (pass && adv_grant(p, a, c->name)) granted++;
        }
    }
    lua_pop(ls, 1);
    lua_pushinteger(ls, granted);
    return 1;
}

static int l_adv_grant(lua_State *ls) {
    Player *p = served_player(ls, 1);
    Advancement *a = adv_arg(ls, 2);
    int n = 0;
    if (!lua_isnoneornil(ls, 3)) n = adv_grant(p, a, luaL_checkstring(ls, 3));
    else for (int k = 0; k < a->criteria_count; k++) n += adv_grant(p, a, a->criteria[k].name);
    lua_pushboolean(ls, n > 0);
    return 1;
}
static int l_adv_revoke(lua_State *ls) {
    Player *p = served_player(ls, 1);
    Advancement *a = adv_arg(ls, 2);
    int n = 0;
    if (!lua_isnoneornil(ls, 3)) n = adv_revoke(p, a, luaL_checkstring(ls, 3));
    else for (int k = 0; k < a->criteria_count; k++) n += adv_revoke(p, a, a->criteria[k].name);
    lua_pushboolean(ls, n > 0);
    return 1;
}
static int l_adv_done(lua_State *ls) {
    Player *p = served_player(ls, 1);
    lua_pushboolean(ls, adv_player_is_done(p, adv_arg(ls, 2)));
    return 1;
}

/* ================================================================== sc.config.open: Forge's Configuration
 * A file under config/ in Forge's format: categories (nested by "." in a name), each property typed (I, D, B, S),
 * a list between < and >, comments kept, written as Configuration.save writes it - categories and their properties
 * by name, four spaces per level. get_int / get_bool / get_string / get_float / get_list are Configuration's
 * getInt ... getStringList (a comment with Forge's [range: ..., default: ...] added, the value clamped), get is its
 * plain get(category, key, default, comment). */
typedef struct CfgProp { char *name, *comment; char type; int list; char *value; char **items; int item_count; } CfgProp;
typedef struct CfgCat { char *name; char *comment; CfgProp *props; int prop_count; struct CfgCat **kids; int kid_count; struct CfgCat *parent; } CfgCat;
typedef struct Cfg { char path[1200]; char rel[512]; CfgCat root; int changed; struct Cfg *next; } Cfg;
static Cfg *g_cfgs;

static CfgCat *cfg_child(CfgCat *c, const char *name, int create) {
    for (int i = 0; i < c->kid_count; i++) if (!strcmp(c->kids[i]->name, name)) return c->kids[i];
    if (!create) return NULL;
    CfgCat *k = xcalloc(1, sizeof *k);
    k->name = xstrdup(name);
    k->parent = c;
    c->kids = xrealloc(c->kids, sizeof *c->kids * (size_t)(c->kid_count + 1));
    c->kids[c->kid_count++] = k;
    return k;
}
/* Configuration.getCategory("a.b"): b inside a */
static CfgCat *cfg_cat(Cfg *f, const char *path, int create) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s", path);
    CfgCat *c = &f->root;
    for (char *p = buf, *dot; c && p; p = dot ? dot + 1 : NULL) {
        dot = strchr(p, '.');
        if (dot) *dot = 0;
        c = cfg_child(c, p, create);
    }
    return c;
}
static CfgProp *cfg_prop(CfgCat *c, const char *name) {
    for (int i = 0; c && i < c->prop_count; i++) if (!strcmp(c->props[i].name, name)) return &c->props[i];
    return NULL;
}
static CfgProp *cfg_add_prop(CfgCat *c, const char *name, char type) {
    c->props = xrealloc(c->props, sizeof *c->props * (size_t)(c->prop_count + 1));
    CfgProp *p = &c->props[c->prop_count++];
    memset(p, 0, sizeof *p);
    p->name = xstrdup(name);
    p->type = type;
    return p;
}
static void cfg_prop_free(CfgProp *p) {
    free(p->name); free(p->comment); free(p->value);
    for (int i = 0; i < p->item_count; i++) free(p->items[i]);
    free(p->items);
}
static void cfg_cat_free(CfgCat *c, int self) {
    for (int i = 0; i < c->prop_count; i++) cfg_prop_free(&c->props[i]);
    free(c->props);
    for (int i = 0; i < c->kid_count; i++) cfg_cat_free(c->kids[i], 1);
    free(c->kids);
    free(c->name);
    free(c->comment);
    if (self) free(c);
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    return s;
}
/* a name as written: "quoted" when it holds what an unquoted one cannot */
static void unquote(char *s) {
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') { memmove(s, s + 1, n - 2); s[n - 2] = 0; }
}

/* Configuration.load */
static void cfg_parse(Cfg *f, char *text) {
    CfgCat *cur = &f->root;
    CfgProp *list = NULL;
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *s = trim(line);
        if (list) {
            if (s[0] == '>') { list = NULL; continue; }
            list->items = xrealloc(list->items, sizeof *list->items * (size_t)(list->item_count + 1));
            list->items[list->item_count++] = xstrdup(s);
            continue;
        }
        if (!s[0] || s[0] == '#' || s[0] == '~') continue;
        size_t n = strlen(s);
        if (s[n - 1] == '{') {
            s[n - 1] = 0;
            char *name = trim(s);
            unquote(name);
            cur = cfg_child(cur, name, 1);
            continue;
        }
        if (!strcmp(s, "}")) { if (cur->parent) cur = cur->parent; continue; }
        if (n > 2 && s[1] == ':' && cur != &f->root) {
            char type = s[0];
            char *rest = s + 2, *eq = strchr(rest, '=');
            if (eq) {
                *eq = 0;
                char *name = trim(rest);
                unquote(name);
                CfgProp *p = cfg_prop(cur, name);
                if (!p) p = cfg_add_prop(cur, name, type);
                free(p->value);
                p->value = xstrdup(eq + 1);
                continue;
            }
            size_t rl = strlen(rest);
            if (rl && rest[rl - 1] == '<') {
                rest[rl - 1] = 0;
                char *name = trim(rest);
                unquote(name);
                CfgProp *p = cfg_prop(cur, name);
                if (!p) p = cfg_add_prop(cur, name, type);
                p->list = 1;
                list = p;
            }
        }
    }
}

static void buf_add(char **b, size_t *len, size_t *cap, const char *s) {
    size_t n = strlen(s);
    if (*len + n + 1 > *cap) { *cap = (*len + n + 1) * 2; *b = xrealloc(*b, *cap); }
    memcpy(*b + *len, s, n + 1);
    *len += n;
}
static void pad(char **b, size_t *len, size_t *cap, int indent) { for (int i = 0; i < indent; i++) buf_add(b, len, cap, "    "); }
static int plain_name(const char *s) {
    for (; *s; s++) if (!(isalnum((unsigned char)*s) || *s == '.' || *s == '-' || *s == '_')) return 0;
    return 1;
}
static void put_name(char **b, size_t *len, size_t *cap, const char *s) {
    if (plain_name(s)) buf_add(b, len, cap, s);
    else { buf_add(b, len, cap, "\""); buf_add(b, len, cap, s); buf_add(b, len, cap, "\""); }
}
static int cmp_prop(const void *a, const void *b) { return strcmp(((const CfgProp *)a)->name, ((const CfgProp *)b)->name); }
static int cmp_cat(const void *a, const void *b) { return strcmp((*(CfgCat *const *)a)->name, (*(CfgCat *const *)b)->name); }

static void comment_lines(char **b, size_t *len, size_t *cap, int indent, const char *text) {
    const char *p = text;
    while (p) {
        const char *nl = strchr(p, '\n');
        char line[1024];
        snprintf(line, sizeof line, "%.*s", nl ? (int)(nl - p) : (int)strlen(p), p);
        size_t ll = strlen(line);
        if (ll && line[ll - 1] == '\r') line[ll - 1] = 0;
        pad(b, len, cap, indent);
        buf_add(b, len, cap, "# ");
        buf_add(b, len, cap, line);
        buf_add(b, len, cap, "\n");
        p = nl ? nl + 1 : NULL;
    }
}

/* ConfigCategory.write */
static void cfg_write_cat(CfgCat *c, int indent, char **b, size_t *len, size_t *cap) {
    static const char SEP[] = "##########################################################################################################";
    if (c->comment && c->comment[0]) {
        pad(b, len, cap, indent); buf_add(b, len, cap, SEP); buf_add(b, len, cap, "\n");
        pad(b, len, cap, indent); buf_add(b, len, cap, "# "); buf_add(b, len, cap, c->name); buf_add(b, len, cap, "\n");
        pad(b, len, cap, indent);
        buf_add(b, len, cap, "#--------------------------------------------------------------------------------------------------------#\n");
        comment_lines(b, len, cap, indent, c->comment);
        pad(b, len, cap, indent); buf_add(b, len, cap, SEP); buf_add(b, len, cap, "\n\n");
    }
    pad(b, len, cap, indent);
    put_name(b, len, cap, c->name);
    buf_add(b, len, cap, " {\n");
    if (c->prop_count > 1) qsort(c->props, (size_t)c->prop_count, sizeof *c->props, cmp_prop);
    for (int i = 0; i < c->prop_count; i++) {
        CfgProp *p = &c->props[i];
        char t[3] = {p->type, ':', 0};
        if (p->comment && p->comment[0]) {
            if (i != 0) buf_add(b, len, cap, "\n");
            comment_lines(b, len, cap, indent + 1, p->comment);
        }
        pad(b, len, cap, indent + 1);
        buf_add(b, len, cap, t);
        put_name(b, len, cap, p->name);
        if (p->list) {
            buf_add(b, len, cap, " <\n");
            for (int k = 0; k < p->item_count; k++) { pad(b, len, cap, indent + 2); buf_add(b, len, cap, p->items[k]); buf_add(b, len, cap, "\n"); }
            pad(b, len, cap, indent + 1);
            buf_add(b, len, cap, " >\n");
        } else {
            buf_add(b, len, cap, "=");
            buf_add(b, len, cap, p->value ? p->value : "");
            buf_add(b, len, cap, "\n");
        }
    }
    if (c->kid_count > 0) buf_add(b, len, cap, "\n");
    for (int i = 0; i < c->kid_count; i++) cfg_write_cat(c->kids[i], indent + 1, b, len, cap);
    pad(b, len, cap, indent);
    buf_add(b, len, cap, "}\n\n");
}

/* Configuration.save: "# Configuration file", then every top-level category by name */
static int cfg_save(Cfg *f) {
    char *b = NULL;
    size_t len = 0, cap = 0;
    buf_add(&b, &len, &cap, "# Configuration file\n\n");
    if (f->root.kid_count > 1) qsort(f->root.kids, (size_t)f->root.kid_count, sizeof *f->root.kids, cmp_cat);
    for (int i = 0; i < f->root.kid_count; i++) cfg_write_cat(f->root.kids[i], 0, &b, &len, &cap);
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", f->path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; dir_create_all(dir); }
    int ok = file_write(f->path, (const uint8_t *)b, len);
    free(b);
    if (ok) f->changed = 0;
    return ok;
}

static Cfg *cfg_of(lua_State *ls) {
    Cfg **ud = luaL_checkudata(ls, 1, "sc.config");
    if (!*ud) luaL_error(ls, "this configuration is closed");
    return *ud;
}

/* Configuration.get(category, key, default[, comment][, type]): the property, made with the default and marked
 * changed when it was not there, its value converted back to the default's type when it does not parse */
static CfgProp *cfg_get(lua_State *ls, Cfg *f, const char *cat, const char *key, char type, const char *dflt,
                        const char *comment, int list) {
    CfgCat *c = cfg_cat(f, cat, 1);
    CfgProp *p = cfg_prop(c, key);
    if (!p) {
        p = cfg_add_prop(c, key, type);
        p->list = list;
        if (!list) p->value = xstrdup(dflt);
        f->changed = 1;
    }
    p->type = type;
    if (comment) { free(p->comment); p->comment = xstrdup(comment); }
    (void)ls;
    return p;
}

static int is_int(const char *s) {
    char *e;
    if (!s || !*s) return 0;
    long long v = strtoll(s, &e, 10);
    return !*e && v >= -2147483648LL && v <= 2147483647LL;
}
static int is_double(const char *s) { char *e; if (!s || !*s) return 0; strtod(s, &e); return !*e; }
static int is_bool(const char *s) { return s && (ci_eq(s, "true") || ci_eq(s, "false")); }

/* cfg:get(category, key, default [, comment]) */
static int l_cfg_get(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    const char *cat = luaL_checkstring(ls, 2), *key = luaL_checkstring(ls, 3);
    const char *comment = luaL_optstring(ls, 5, NULL);
    char d[64];
    switch (lua_type(ls, 4)) {
    case LUA_TBOOLEAN: {
        CfgProp *p = cfg_get(ls, f, cat, key, 'B', lua_toboolean(ls, 4) ? "true" : "false", comment, 0);
        if (!is_bool(p->value)) { free(p->value); p->value = xstrdup(lua_toboolean(ls, 4) ? "true" : "false"); }
        lua_pushboolean(ls, ci_eq(p->value, "true"));
        return 1;
    }
    case LUA_TNUMBER: {
        double v = lua_tonumber(ls, 4);
        int whole = v == floor(v) && fabs(v) < 2147483648.0;
        if (whole) snprintf(d, sizeof d, "%d", (int)v); else snprintf(d, sizeof d, "%.17g", v);
        CfgProp *p = cfg_get(ls, f, cat, key, whole ? 'I' : 'D', d, comment, 0);
        if (!(whole ? is_int(p->value) : is_double(p->value))) { free(p->value); p->value = xstrdup(d); }
        lua_pushnumber(ls, strtod(p->value, NULL));
        return 1;
    }
    case LUA_TTABLE: {
        CfgProp *p = cfg_get(ls, f, cat, key, 'S', "", comment, 1);
        if (!p->items && !p->item_count && f->changed) {
            for (int i = 1; i <= (int)lua_objlen(ls, 4); i++) {
                lua_rawgeti(ls, 4, i);
                p->items = xrealloc(p->items, sizeof *p->items * (size_t)(p->item_count + 1));
                p->items[p->item_count++] = xstrdup(lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "");
                lua_pop(ls, 1);
            }
        }
        lua_createtable(ls, p->item_count, 0);
        for (int i = 0; i < p->item_count; i++) { lua_pushstring(ls, p->items[i]); lua_rawseti(ls, -2, i + 1); }
        return 1;
    }
    default: {
        CfgProp *p = cfg_get(ls, f, cat, key, 'S', luaL_checkstring(ls, 4), comment, 0);
        lua_pushstring(ls, p->value);
        return 1;
    }
    }
}

/* the typed getters: Configuration.getInt / getFloat (clamped to the range), getBoolean, getString, getStringList,
 * each with Forge's comment suffix */
static int l_cfg_get_int(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    int dv = (int)luaL_checknumber(ls, 4), lo = (int)luaL_optnumber(ls, 5, -2147483648.0), hi = (int)luaL_optnumber(ls, 6, 2147483647.0);
    char d[32], com[1200];
    snprintf(d, sizeof d, "%d", dv);
    snprintf(com, sizeof com, "%s [range: %d ~ %d, default: %d]", luaL_optstring(ls, 7, ""), lo, hi, dv);
    CfgProp *p = cfg_get(ls, f, luaL_checkstring(ls, 2), luaL_checkstring(ls, 3), 'I', d, com, 0);
    int v = is_int(p->value) ? atoi(p->value) : dv;
    lua_pushinteger(ls, v < lo ? lo : v > hi ? hi : v);
    return 1;
}
static int l_cfg_get_float(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    double dv = luaL_checknumber(ls, 4), lo = luaL_optnumber(ls, 5, -3.4028234663852886e38), hi = luaL_optnumber(ls, 6, 3.4028234663852886e38);
    char d[64], com[1200];
    snprintf(d, sizeof d, "%g", dv);
    snprintf(com, sizeof com, "%s [range: %g ~ %g, default: %g]", luaL_optstring(ls, 7, ""), lo, hi, dv);
    CfgProp *p = cfg_get(ls, f, luaL_checkstring(ls, 2), luaL_checkstring(ls, 3), 'S', d, com, 0);
    double v = is_double(p->value) ? strtod(p->value, NULL) : dv;
    lua_pushnumber(ls, v < lo ? lo : v > hi ? hi : v);
    return 1;
}
static int l_cfg_get_bool(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    int dv = lua_toboolean(ls, 4);
    char com[1200];
    snprintf(com, sizeof com, "%s [default: %s]", luaL_optstring(ls, 5, ""), dv ? "true" : "false");
    CfgProp *p = cfg_get(ls, f, luaL_checkstring(ls, 2), luaL_checkstring(ls, 3), 'B', dv ? "true" : "false", com, 0);
    lua_pushboolean(ls, is_bool(p->value) ? ci_eq(p->value, "true") : dv);
    return 1;
}
static int l_cfg_get_string(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    const char *dv = luaL_checkstring(ls, 4);
    char com[1200];
    snprintf(com, sizeof com, "%s [default: %s]", luaL_optstring(ls, 5, ""), dv);
    CfgProp *p = cfg_get(ls, f, luaL_checkstring(ls, 2), luaL_checkstring(ls, 3), 'S', dv, com, 0);
    lua_pushstring(ls, p->value);
    return 1;
}
static int l_cfg_get_list(lua_State *ls) {
    luaL_checktype(ls, 4, LUA_TTABLE);
    lua_settop(ls, 5);
    return l_cfg_get(ls);
}

/* cfg:set(category, key, value): Property.set, the file marked changed */
static int l_cfg_set(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    CfgCat *c = cfg_cat(f, luaL_checkstring(ls, 2), 1);
    const char *key = luaL_checkstring(ls, 3);
    CfgProp *p = cfg_prop(c, key);
    char v[64];
    if (lua_istable(ls, 4)) {
        if (!p) p = cfg_add_prop(c, key, 'S');
        for (int i = 0; i < p->item_count; i++) free(p->items[i]);
        p->item_count = 0;
        p->list = 1;
        for (int i = 1; i <= (int)lua_objlen(ls, 4); i++) {
            lua_rawgeti(ls, 4, i);
            p->items = xrealloc(p->items, sizeof *p->items * (size_t)(p->item_count + 1));
            p->items[p->item_count++] = xstrdup(lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "");
            lua_pop(ls, 1);
        }
    } else {
        char type = lua_isboolean(ls, 4) ? 'B' : lua_isnumber(ls, 4) ? 'D' : 'S';
        const char *s;
        if (lua_isboolean(ls, 4)) s = lua_toboolean(ls, 4) ? "true" : "false";
        else if (lua_isnumber(ls, 4)) {
            double d = lua_tonumber(ls, 4);
            if (d == floor(d) && fabs(d) < 2147483648.0) { snprintf(v, sizeof v, "%d", (int)d); type = 'I'; }
            else snprintf(v, sizeof v, "%.17g", d);
            s = v;
        } else s = luaL_checkstring(ls, 4);
        if (!p) p = cfg_add_prop(c, key, type);
        free(p->value);
        p->value = xstrdup(s);
    }
    f->changed = 1;
    return 0;
}
static int l_cfg_has(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    CfgCat *c = cfg_cat(f, luaL_checkstring(ls, 2), 0);
    lua_pushboolean(ls, lua_isnoneornil(ls, 3) ? c != NULL : cfg_prop(c, luaL_checkstring(ls, 3)) != NULL);
    return 1;
}
static int l_cfg_remove(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    CfgCat *c = cfg_cat(f, luaL_checkstring(ls, 2), 0);
    const char *key = luaL_checkstring(ls, 3);
    for (int i = 0; c && i < c->prop_count; i++) {
        if (strcmp(c->props[i].name, key)) continue;
        cfg_prop_free(&c->props[i]);
        memmove(&c->props[i], &c->props[i + 1], sizeof *c->props * (size_t)(c->prop_count - i - 1));
        c->prop_count--;
        f->changed = 1;
        break;
    }
    return 0;
}
static int l_cfg_comment(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    CfgCat *c = cfg_cat(f, luaL_checkstring(ls, 2), 1);
    free(c->comment);
    c->comment = xstrdup(luaL_checkstring(ls, 3));
    return 0;
}
static void push_names(lua_State *ls, CfgCat *c, int cats) {
    lua_newtable(ls);
    for (int i = 0; c && i < (cats ? c->kid_count : c->prop_count); i++) {
        lua_pushstring(ls, cats ? c->kids[i]->name : c->props[i].name);
        lua_rawseti(ls, -2, i + 1);
    }
}
static int l_cfg_categories(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    push_names(ls, lua_isnoneornil(ls, 2) ? &f->root : cfg_cat(f, luaL_checkstring(ls, 2), 0), 1);
    return 1;
}
static int l_cfg_keys(lua_State *ls) {
    Cfg *f = cfg_of(ls);
    push_names(ls, cfg_cat(f, luaL_checkstring(ls, 2), 0), 0);
    return 1;
}
static int l_cfg_save(lua_State *ls) { lua_pushboolean(ls, cfg_save(cfg_of(ls))); return 1; }
static int l_cfg_changed(lua_State *ls) { lua_pushboolean(ls, cfg_of(ls)->changed); return 1; }
static int l_cfg_path(lua_State *ls) { lua_pushstring(ls, cfg_of(ls)->rel); return 1; }

/* sc.config.open(path): a Configuration over <gamedir>/config/<path> - any file under config/, read now if it is
 * there (new Configuration(file) loads it); the same object for the same file */
static int l_cfg_open(lua_State *ls) {
    const char *rel = luaL_checkstring(ls, 1);
    if (!rel[0] || rel[0] == '/' || rel[0] == '\\' || strstr(rel, "..") || strchr(rel, ':') || strchr(rel, '\\'))
        return luaL_error(ls, "a configuration file is a relative path under config/ (\"%s\")", rel);
    Cfg *f;
    for (f = g_cfgs; f && strcmp(f->rel, rel); f = f->next) {}
    if (!f) {
        f = xcalloc(1, sizeof *f);
        snprintf(f->rel, sizeof f->rel, "%s", rel);
        snprintf(f->path, sizeof f->path, "%s/config/%s", mods_game_dir(), rel);
        size_t len = 0;
        uint8_t *t = file_read(f->path, &len);
        if (t) {
            char *s = xmalloc(len + 1);
            memcpy(s, t, len);
            s[len] = 0;
            free(t);
            cfg_parse(f, s);
            free(s);
        }
        f->next = g_cfgs;
        g_cfgs = f;
    }
    Cfg **ud = lua_newuserdata(ls, sizeof *ud);
    *ud = f;
    luaL_getmetatable(ls, "sc.config");
    lua_setmetatable(ls, -2);
    return 1;
}

static void cfgs_free(void) {
    while (g_cfgs) {
        Cfg *n = g_cfgs->next;
        cfg_cat_free(&g_cfgs->root, 0);
        free(g_cfgs);
        g_cfgs = n;
    }
}

/* ================================================================== the engine's calls */
int modlua_reg_potion_ready(const char *full, int duration, int amplifier) {
    char mod[64];
    int r = -1;
    if (!callback_begin(&K_POTIONS, full, "ready", mod, sizeof mod)) return -1;
    lua_pushinteger(L, duration);
    lua_pushinteger(L, amplifier);
    if (run_as(mod, g_cur_world, 2, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

void modlua_reg_potion_perform(const char *full, Entity *e, int amplifier) {
    char mod[64];
    if (!callback_begin(&K_POTIONS, full, "perform", mod, sizeof mod)) return;
    push_entity(L, e);
    lua_pushinteger(L, amplifier);
    run_as(mod, e ? e->world : NULL, 2, 0);
    mods_unlock();
}

void modlua_reg_potion_affect(const char *full, Entity *source, Entity *indirect, Entity *target, int amplifier, double health) {
    char mod[64];
    if (!callback_begin(&K_POTIONS, full, "affect", mod, sizeof mod)) return;
    push_entity(L, source);
    push_entity(L, indirect);
    push_entity(L, target);
    lua_pushinteger(L, amplifier);
    lua_pushnumber(L, health);
    run_as(mod, target ? target->world : NULL, 5, 0);
    mods_unlock();
}

int modlua_reg_ench_level_fn(const char *full, const char *which, int level, int dflt) {
    char mod[64];
    int r = dflt;
    if (!callback_begin(&K_ENCHS, full, which, mod, sizeof mod)) return dflt;
    lua_pushinteger(L, level);
    if (run_as(mod, g_cur_world, 1, 1)) { if (lua_isnumber(L, -1)) r = (int)lua_tonumber(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

int modlua_reg_ench_stack_fn(const char *full, const char *which, const ItemStack *st, int dflt) {
    char mod[64];
    int r = dflt;
    if (!callback_begin(&K_ENCHS, full, which, mod, sizeof mod)) return dflt;
    push_stack(L, st);
    lua_pushboolean(L, dflt);
    if (run_as(mod, g_cur_world, 2, 1)) { if (!lua_isnil(L, -1)) r = lua_toboolean(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

int modlua_reg_ench_other_fn(const char *full, const char *other, int dflt) {
    char mod[64];
    int r = dflt;
    if (!callback_begin(&K_ENCHS, full, "compatible", mod, sizeof mod)) return dflt;
    lua_pushstring(L, other);
    lua_pushboolean(L, dflt);
    if (run_as(mod, g_cur_world, 2, 1)) { if (!lua_isnil(L, -1)) r = lua_toboolean(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

int modlua_reg_ench_item_fn(const char *full, const char *item, int dflt) {
    char mod[64];
    int r = dflt;
    if (!callback_begin(&K_ENCHS, full, "type", mod, sizeof mod)) return dflt;
    lua_pushstring(L, item);
    if (run_as(mod, g_cur_world, 1, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

float modlua_reg_ench_damage_fn(const char *full, int level, int attr, float dflt) {
    char mod[64];
    float r = dflt;
    if (!callback_begin(&K_ENCHS, full, "damage_bonus", mod, sizeof mod)) return dflt;
    lua_pushinteger(L, level);
    lua_pushstring(L, attr >= 0 && attr < 4 ? CREATURE_NAMES[attr] : "undefined");
    if (run_as(mod, g_cur_world, 2, 1)) { if (lua_isnumber(L, -1)) r = (float)lua_tonumber(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

int modlua_reg_ench_protection_fn(const char *full, int level, const DamageSource *s, int dflt) {
    char mod[64];
    int r = dflt;
    if (!callback_begin(&K_ENCHS, full, "protection", mod, sizeof mod)) return dflt;
    lua_pushinteger(L, level);
    push_damage_source(L, s);
    if (run_as(mod, g_cur_world, 2, 1)) { if (lua_isnumber(L, -1)) r = (int)lua_tonumber(L, -1); lua_pop(L, 1); }
    mods_unlock();
    return r;
}

void modlua_reg_ench_effect_fn(const char *full, const char *which, Entity *a, Entity *b, int level) {
    char mod[64];
    if (!callback_begin(&K_ENCHS, full, which, mod, sizeof mod)) return;
    push_entity(L, a);
    push_entity(L, b);
    lua_pushinteger(L, level);
    run_as(mod, a ? a->world : NULL, 3, 0);
    mods_unlock();
}

/* an offer a mod's trade function returned: {buy = stack or "spec", buy2, sell, max_uses, uses, reward_exp} */
static ItemStack offer_stack(int t, const char *k) {
    ItemStack s = stack_make(0, 0, 0);
    lua_pushstring(L, k);             /* [luaevents] raw, and nothing below raises: the offers are the mod's tables */
    lua_rawget(L, t);
    if (lua_isstring(L, -1)) {
        char name[160];
        int meta = 0, count = 1;
        snprintf(name, sizeof name, "%s", lua_tostring(L, -1));
        char *hash = strchr(name, '#');
        if (hash) { *hash = 0; count = atoi(hash + 1); }
        char *at = strchr(name, '@');
        if (at) { *at = 0; meta = atoi(at + 1); }
        const Item *it = item_by_name(name);
        if (it) s = stack_make(it->id, count, meta);
    } else if (lua_istable(L, -1)) {
        int st = lua_gettop(L);
        const char *n = modlua_rstr(L, st, "item", "");
        const Item *it = n[0] ? item_by_name(n) : NULL;
        if (it) s = stack_make(it->id, modlua_rint(L, st, "count", 1), modlua_rint(L, st, "damage", 0));
        const char *pt = modlua_rstr(L, st, "potion", "");
        if (it && pt[0]) { s.tag = nbt_new(TAG_COMPOUND, "tag"); nbt_set_string(s.tag, "Potion", pt); }
    }
    lua_pop(L, 1);
    return s;
}

/* ITradeList.addMerchantRecipe(merchant, list, random): the mod's function gets the villager and its Random and
 * returns the offers it adds */
void modlua_reg_trade_fn(int handle, Entity *villager, JRandom *r) {
    char mod[64];
    mods_lock();
    if (!L) { mods_unlock(); return; }
    reg_get(&K_TRADES);
    lua_rawgeti(L, -1, handle);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); mods_unlock(); return; }
    lua_getfield(L, -1, "mod");
    snprintf(mod, sizeof mod, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    lua_getfield(L, -1, "fn");
    lua_remove(L, -2);
    push_entity(L, villager);
    push_random(r);
    int ri = lua_gettop(L);
    lua_pushvalue(L, ri);
    lua_insert(L, ri - 2);              /* keep a reference below the call to end it after */
    if (run_as(mod, villager ? villager->world : NULL, 2, 1)) {
        int t = lua_gettop(L);
        for (int i = 1; lua_istable(L, t) && i <= (int)lua_objlen(L, t); i++) {
            lua_rawgeti(L, t, i);
            int o = lua_gettop(L);
            if (lua_istable(L, o)) {
                ItemStack a = offer_stack(o, "buy"), b = offer_stack(o, "buy2"), c = offer_stack(o, "sell");
                if (!stack_empty(&a) && !stack_empty(&c))
                    villager_add_trade(villager, a, b, c, modlua_rint(L, o, "uses", 0), modlua_rint(L, o, "max_uses", 7),
                                       modlua_rbool(L, o, "reward_exp", 1));
                else { stack_free(&a); stack_free(&b); stack_free(&c); }
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    random_end(lua_gettop(L));
    lua_pop(L, 1);
    mods_unlock();
}

/* Biome.decorate's mod half: decorate(ctx) with ctx.x, ctx.z (the chunk's corner), ctx.random (the decorator's
 * Random), ctx.dimension; sc.world.* reach the world being populated */
int modlua_reg_biome_decorate(const char *full, World *w, JRandom *r, int bx, int bz) {
    char mod[64];
    if (!callback_begin(&K_BIOMES, full, "decorate", mod, sizeof mod)) return 0;
    lua_createtable(L, 0, 5);
    int ct = lua_gettop(L);
    lua_pushinteger(L, bx); lua_setfield(L, ct, "x");
    lua_pushinteger(L, bz); lua_setfield(L, ct, "z");
    lua_pushinteger(L, w ? w->dimension : 0); lua_setfield(L, ct, "dimension");
    lua_pushstring(L, full); lua_setfield(L, ct, "biome");
    push_random(r);
    int ri = lua_gettop(L);
    lua_pushvalue(L, ri);
    lua_setfield(L, ct, "random");
    lua_pushvalue(L, ct);
    lua_insert(L, ct - 1);            /* fn ctx ... -> ctx fn ctx random */
    lua_pop(L, 1);
    int ok = run_as(mod, w, 1, 0);
    /* the ctx left below the call: its Random is done with */
    lua_getfield(L, -1, "random");
    random_end(lua_gettop(L));
    lua_pop(L, 2);
    mods_unlock();
    return ok;
}

/* getRandomTreeFeature: tree(random) returns a vanilla tree's name */
int modlua_reg_biome_tree(const char *full, JRandom *r) {
    static const char *const TREES[] = {"oak", "big_oak", "birch", "super_birch", "pine", "spruce", "swamp",
                                        "jungle_shrub", "mega_jungle", "mega_pine", "mega_spruce", "savanna", "roofed",
                                        "jungle"};
    char mod[64];
    int kind = -1;
    if (!callback_begin(&K_BIOMES, full, "tree", mod, sizeof mod)) return -1;
    push_random(r);
    lua_pushvalue(L, -1);
    lua_insert(L, -3);                /* random fn random */
    if (run_as(mod, g_cur_world, 1, 1)) {
        const char *s = lua_tostring(L, -1);
        for (int i = 0; s && i < (int)(sizeof TREES / sizeof TREES[0]); i++) if (!strcmp(TREES[i], s)) kind = i;
        if (s && kind < 0) log_warn("mods: %s's tree() named \"%s\", which is no tree (oak, big_oak, birch, ...)", mod, s);
        lua_pop(L, 1);
    }
    random_end(lua_gettop(L));
    lua_pop(L, 1);
    mods_unlock();
    return kind;
}

/* a condition type of a mod's own in an advancement's "conditions": 1 met, 0 not, -1 no such type */
int modlua_reg_adv_condition(const char *type, const char *json) {
    char mod[64];
    int r = -1;
    if (!callback_begin(&K_CONDITIONS, type, "test", mod, sizeof mod)) return -1;
    JVal *j = json_parse(json ? json : "{}");
    push_json(L, j, 0);
    json_free(j);
    if (run_as(mod, g_cur_world, 1, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
    else r = 0;
    mods_unlock();
    return r;
}

/* CriteriaTriggers.get: 1 a Lua mod registered the trigger, 0 a Lua mod's namespace with no such trigger (the
 * advancement does not parse), -1 not a Lua mod's namespace */
int modlua_reg_adv_trigger_known(const char *name) {
    const char *c = name ? strchr(name, ':') : NULL;
    int lua_ns = 0, known = 0;
    if (!c) return -1;
    for (int i = 0; i < mods_count(); i++) if (!strncmp(mods_id_at(i), name, (size_t)(c - name)) && !mods_id_at(i)[c - name]) lua_ns = 1;
    if (!lua_ns) return -1;
    mods_lock();
    if (L) {
        reg_get(&K_TRIGGERS);
        lua_getfield(L, -1, name);
        known = lua_istable(L, -1);
        lua_pop(L, 2);
    }
    mods_unlock();
    return known;
}

/* ================================================================== sc.* */
void modlua_reg_open(void) {
    static const char *const KEYS[] = {&K_POTIONS, &K_ENCHS, &K_TRADES, &K_BIOMES, &K_TRIGGERS, &K_CONDITIONS};
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) { lua_newtable(L); reg_set(KEYS[i]); }
    g_trade_handles = 0;
    /* the Random's methods */
    lua_createtable(L, 0, 1);
    lua_createtable(L, 0, 5);
    lua_pushcfunction(L, l_rand_int); lua_setfield(L, -2, "next_int");
    lua_pushcfunction(L, l_rand_float); lua_setfield(L, -2, "next_float");
    lua_pushcfunction(L, l_rand_double); lua_setfield(L, -2, "next_double");
    lua_pushcfunction(L, l_rand_bool); lua_setfield(L, -2, "next_boolean");
    lua_pushcfunction(L, l_rand_gaussian); lua_setfield(L, -2, "next_gaussian");
    lua_setfield(L, -2, "__index");
    reg_set(&K_RANDOM_MT);
    /* a Configuration's methods */
    luaL_newmetatable(L, "sc.config");
    lua_createtable(L, 0, 16);
    static const luaL_Reg CFG[] = {
        {"get", l_cfg_get}, {"get_int", l_cfg_get_int}, {"get_float", l_cfg_get_float}, {"get_bool", l_cfg_get_bool},
        {"get_string", l_cfg_get_string}, {"get_list", l_cfg_get_list}, {"set", l_cfg_set}, {"has", l_cfg_has},
        {"remove", l_cfg_remove}, {"comment", l_cfg_comment}, {"categories", l_cfg_categories}, {"keys", l_cfg_keys},
        {"save", l_cfg_save}, {"has_changed", l_cfg_changed}, {"path", l_cfg_path}, {NULL, NULL}};
    for (const luaL_Reg *r = CFG; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    lua_getglobal(L, "sc");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    lua_newtable(L);
    lua_pushcfunction(L, l_potion_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_potion_type); lua_setfield(L, -2, "type");
    lua_pushcfunction(L, l_potion_id); lua_setfield(L, -2, "id");
    lua_setfield(L, -2, "potions");
    lua_newtable(L);
    lua_pushcfunction(L, l_brew_mix); lua_setfield(L, -2, "mix");
    lua_pushcfunction(L, l_brew_container); lua_setfield(L, -2, "container");
    lua_pushcfunction(L, l_brew_recipe); lua_setfield(L, -2, "recipe");
    lua_setfield(L, -2, "brewing");
    lua_newtable(L);
    lua_pushcfunction(L, l_ench_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_ench_level); lua_setfield(L, -2, "level");
    lua_pushcfunction(L, l_ench_max_level); lua_setfield(L, -2, "max_level");
    lua_pushcfunction(L, l_ench_list); lua_setfield(L, -2, "list");
    lua_pushcfunction(L, l_ench_id); lua_setfield(L, -2, "id");
    lua_setfield(L, -2, "enchantments");
    lua_newtable(L);
    lua_pushcfunction(L, l_vill_profession); lua_setfield(L, -2, "profession");
    lua_pushcfunction(L, l_vill_trade); lua_setfield(L, -2, "trade");
    lua_setfield(L, -2, "villagers");
    lua_newtable(L);
    lua_pushcfunction(L, l_sound_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_sound_play); lua_setfield(L, -2, "play");
    lua_setfield(L, -2, "sounds");
    lua_newtable(L);
    lua_pushcfunction(L, l_biome_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_biome_id); lua_setfield(L, -2, "id");
    lua_pushcfunction(L, l_biome_gen_add); lua_setfield(L, -2, "add_to_generation");
    lua_pushcfunction(L, l_biome_gen_remove); lua_setfield(L, -2, "remove_from_generation");
    lua_pushcfunction(L, l_biome_spawn_biome); lua_setfield(L, -2, "spawn_biome");
    lua_pushcfunction(L, l_biome_village); lua_setfield(L, -2, "village_biome");
    lua_pushcfunction(L, l_biome_stronghold); lua_setfield(L, -2, "stronghold_biome");
    lua_pushcfunction(L, l_biome_add_spawn); lua_setfield(L, -2, "add_spawn");
    lua_pushcfunction(L, l_biome_remove_spawn); lua_setfield(L, -2, "remove_spawn");
    lua_pushcfunction(L, l_biome_types); lua_setfield(L, -2, "types");
    lua_pushcfunction(L, l_biome_has_type); lua_setfield(L, -2, "has_type");
    lua_pushcfunction(L, l_biome_with_type); lua_setfield(L, -2, "with_type");
    lua_pushcfunction(L, l_biome_add_types); lua_setfield(L, -2, "add_types");
    lua_setfield(L, -2, "biomes");
    lua_newtable(L);
    lua_pushcfunction(L, l_adv_trigger); lua_setfield(L, -2, "trigger");
    lua_pushcfunction(L, l_adv_fire); lua_setfield(L, -2, "fire");
    lua_pushcfunction(L, l_adv_condition); lua_setfield(L, -2, "condition");
    lua_pushcfunction(L, l_adv_grant); lua_setfield(L, -2, "grant");
    lua_pushcfunction(L, l_adv_revoke); lua_setfield(L, -2, "revoke");
    lua_pushcfunction(L, l_adv_done); lua_setfield(L, -2, "done");
    lua_setfield(L, -2, "advancements");
    lua_getfield(L, -1, "config");
    if (lua_istable(L, -1)) { lua_pushcfunction(L, l_cfg_open); lua_setfield(L, -2, "open"); }
    lua_pop(L, 2);
}

void modlua_reg_close(void) { cfgs_free(); }

#endif /* SC_HAVE_LUA */
