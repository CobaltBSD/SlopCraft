/* mod_lua_internal.h - what mod_lua.c shares with mod_lua_ext.c: the one Lua state, the running mod and world, the
 * error boundary and the argument helpers. Both files are the same runtime split in two (the sc.* API grew past
 * what one file reads well), so these keep the names mod_lua.c always had and are renamed here to the ml_ prefix
 * the linker sees. Only these two files include this, after <lua.h>. */
#ifndef SC_MOD_LUA_INTERNAL_H
#define SC_MOD_LUA_INTERNAL_H

#include <lua.h>
#include "mods.h"

struct World;
struct Entity;
struct Block;
struct Item;
struct Player;
struct ServerPlayer;

#define L               ml_L
#define g_cur_mod       ml_cur_mod_name
#define g_loading       ml_loading
#define g_cur_world     ml_cur_world
#define reg_get         ml_reg_get
#define reg_set         ml_reg_set
#define protected_call  ml_protected_call
#define mod_is_broken   ml_mod_is_broken
#define cur_mod         ml_cur_mod
#define tstr            ml_tstr
#define tnum            ml_tnum
#define tbool           ml_tbool
#define need_world      ml_need_world
#define arg_world       ml_arg_world
#define world_for       ml_world_for
#define push_entity     ml_push_entity
#define push_block_name ml_push_block_name
#define push_item_name  ml_push_item_name
#define arg_player      ml_arg_player

extern lua_State *L;
extern char g_cur_mod[64];            /* the mod whose code is running */
extern int g_loading;                 /* a mod's entry point is running: registration is open */
extern struct World *g_cur_world;     /* the world of the event being handled, or NULL */

void reg_get(const char *key);
void reg_set(const char *key);
int  protected_call(int nargs, int nres, const char *mod);
int  mod_is_broken(const char *mod);
const char *cur_mod(lua_State *ls);
const char *tstr(lua_State *ls, int t, const char *k, const char *def);
double tnum(lua_State *ls, int t, const char *k, double def);
int  tbool(lua_State *ls, int t, const char *k, int def);
struct World *need_world(lua_State *ls);
struct World *arg_world(lua_State *ls, int idx);
struct World *world_for(int dim);
void push_entity(lua_State *ls, struct Entity *e);
void push_block_name(lua_State *ls, const struct Block *b);
void push_item_name(lua_State *ls, const struct Item *it);
struct Player *arg_player(lua_State *ls, int idx, struct ServerPlayer **spo);

/* mod_lua_ext.c: the rest of the API (tile entities, block states and behaviour, capabilities, key bindings,
 * drawing, named channels, chunk generators, coremods), put into sc.* by modlua_open */
void modlua_ext_open(void);
void modlua_ext_close(void);
void modlua_ext_lifecycle(const char *phase);
/* sc.blocks.register's extra fields into d (properties, their default, per-variant textures, behaviour); an error
 * message or NULL. modlua_ext_block_store keeps the block's functions once it is queued. */
const char *modlua_ext_block_def(lua_State *ls, int t, ModBlockDef *d);
void modlua_ext_block_store(lua_State *ls, int t, const char *mod, const char *name);

/* [luaent] mod_lua_ext.c's helpers, for mod_lua_ent.c (the third part of the API) */
struct Nbt;
int  modlua_run_as(const char *mod, struct World *w, int nargs, int nres);
void modlua_push_nbt(lua_State *ls, const struct Nbt *t);
struct Nbt *modlua_to_nbt(lua_State *ls, int idx, const char *name);
void modlua_push_props(lua_State *ls, uint32_t s);
uint32_t modlua_with_props(lua_State *ls, uint32_t base, int idx, const char **bad);
void modlua_push_block_ctx(struct World *w, int x, int y, int z, uint32_t s);
int  modlua_block_field(const ModBlockDef *d, const char *field);
const char *modlua_tile_def(const char *id);
int  modlua_tile_get_obj(struct World *w, int x, int y, int z);
struct World *modlua_tile_world(lua_State *ls, int idx);
void modlua_tile_pos(lua_State *ls, int idx, int *x, int *y, int *z);
void modlua_push_tile_mt(void);
void modlua_ctx_entity(struct Entity *e, const char *field);

/* [luaent] mod_lua_ent.c: block shapes and states past the metadata, tile inventories and mod containers, item stack
 * capabilities, mobs' AI tasks and models built in code */
void modlua_ent_open(ModBlockHooks *bh);
void modlua_ent_close(void);
void modlua_ent_lifecycle(const char *phase);
const char *modlua_ent_block_def(lua_State *ls, int t, ModBlockDef *d);
void modlua_ent_push_extended(uint32_t s, struct World *w, int x, int y, int z);
void modlua_ent_tile_load(struct World *w, int x, int y, int z, const char *tile_id, const struct Nbt *tag);
void modlua_ent_tile_unload(struct World *w, int x, int y, int z, int removed);
void modlua_ent_tile_save(struct World *w, int x, int y, int z, struct Nbt *record);
void modlua_ent_tile_provider(ModTileProvider *p);
void modlua_ent_flush(void);
void modlua_ent_world_closed(struct World *w);   /* its tiles' inventories go */
void modlua_ent_push_held(struct Entity *player, struct World *w, int hand);   /* a stack reference: the held stack */   /* the outermost call into Lua returned (mod_lua.c protected_call) */

#endif
