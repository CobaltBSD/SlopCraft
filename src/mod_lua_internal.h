/* mod_lua_internal.h - what the parts of the Lua runtime share (mod_lua.c, mod_lua_ext.c and the mod_lua_*.c files
 * they open): the one Lua state, the running mod and world, the error boundary and the argument helpers. They are
 * one runtime split in several files (the sc.* API grew past what one file reads well), so these keep the names
 * mod_lua.c always had and are renamed here to the ml_ prefix the linker sees. Only those files include this, after
 * <lua.h>. */
#ifndef SC_MOD_LUA_INTERNAL_H
#define SC_MOD_LUA_INTERNAL_H

#include <lua.h>
#include <lauxlib.h>
#include "mathx.h"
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
#define run_as          ml_run_as
#define full_name       ml_full_name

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
/* [luaevents] raw, never-raising reads of a table a mod handed back (mod_lua.c) */
double modlua_rnum(lua_State *ls, int t, const char *k, double def);
int  modlua_rint(lua_State *ls, int t, const char *k, int def);
const char *modlua_rstr(lua_State *ls, int t, const char *k, const char *def);
int  modlua_rbool(lua_State *ls, int t, const char *k, int def);
struct World *need_world(lua_State *ls);
struct World *arg_world(lua_State *ls, int idx);
struct World *world_for(int dim);
void push_entity(lua_State *ls, struct Entity *e);
void push_block_name(lua_State *ls, const struct Block *b);
void push_item_name(lua_State *ls, const struct Item *it);
struct Player *arg_player(lua_State *ls, int idx, struct ServerPlayer **spo);

/* the functions of r into the table on the stack's top (luaL_register's with no library name) */
static inline void set_fns(lua_State *ls, const luaL_Reg *r) {
    for (; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); }
}
/* fn, a function of the sc.* API, called on the nargs values on the stack's top as a Lua call would (a frame
 * of its own), nres results left. A part that extends a function of another part (sc.gui.open, sc.capabilities.*,
 * sc.entities.register) is the one function registered and calls the other's this way, past what it adds. */
static inline void modlua_call_c(lua_State *ls, lua_CFunction fn, int nargs, int nres) {
    lua_pushcfunction(ls, fn);
    lua_insert(ls, -nargs - 1);
    lua_call(ls, nargs, nres);
}
/* the functions those extend: mod_lua.c's sc.gui.open / sc.gui.register / sc.entities.register, mod_lua_ext.c's
 * sc.capabilities.register / get / has / remove */
int modlua_l_gui_open(lua_State *ls);
int modlua_l_gui_register(lua_State *ls);
int modlua_l_entity_register(lua_State *ls);
int modlua_l_cap_register(lua_State *ls);
int modlua_l_cap_get(lua_State *ls);
int modlua_l_cap_has(lua_State *ls);
int modlua_l_cap_remove(lua_State *ls);
/* and what is registered for them: mod_lua_ent.c's (a server window, an item stack capability) and
 * mod_lua_mob.c's (a model and AI) */
int modlua_ent_l_gui_open(lua_State *ls);
int modlua_ent_l_gui_register(lua_State *ls);
int modlua_ent_l_cap_register(lua_State *ls);
int modlua_ent_l_cap_get(lua_State *ls);
int modlua_ent_l_cap_has(lua_State *ls);
int modlua_ent_l_cap_remove(lua_State *ls);
int modlua_mob_l_entity_register(lua_State *ls);

/* mod_lua_ext.c: fn and nargs arguments on the stack, run as mod in world w (nres results left on success, nothing on
 * failure); "name" in the running mod's namespace unless it has one; a JSON value as a Lua value (null, and
 * anything nested deeper than max_depth, as nil) */
struct JVal;
int  run_as(const char *mod, struct World *w, int nargs, int nres);
void full_name(lua_State *ls, const char *name, char *out, size_t cap);
void modlua_push_jval(lua_State *ls, const struct JVal *v, int max_depth);

/* mod_lua_struct.c: a chunk primer (ChunkPrimer's legacy states, index x << 12 | z << 8 | y) as Lua has it -
 * one binding for a mod's chunk generator (mod_lua_ext.c) and a replaced carver (mod_lua_struct.c). data is the primer
 * while the mod's function runs and NULL otherwise, when the methods raise absent. modlua_primer_methods puts set, get,
 * fill and height, bound to p, into the table on the stack's top. A block is "name", "name@meta" or {"name",
 * {property = value}}, or a name followed by a properties table; lenient (the generator's, which always read blocks
 * so) passes over a property or value the block does not have, and reads a block with no id yet as air */
typedef struct { uint16_t *data; const char *absent; int lenient; } ModLuaPrimer;
void modlua_primer_methods(lua_State *ls, ModLuaPrimer *p);
uint16_t modlua_legacy_of(lua_State *ls, int idx, int props_idx, int lenient);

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
void modlua_push_nbt(lua_State *ls, const struct Nbt *t);
struct Nbt *modlua_to_nbt(lua_State *ls, int idx, const char *name);
void modlua_push_props(lua_State *ls, uint32_t s);
uint32_t modlua_with_props(lua_State *ls, uint32_t base, int idx, const char **bad);
void modlua_push_block_ctx(struct World *w, int x, int y, int z, uint32_t s);
int  modlua_block_field(const ModBlockDef *d, const char *field);
const char *modlua_tile_def(const char *id);
void modlua_tile_root_fields(const char *id);       /* [luasys] its record has the Lua side's fields at the root */
void modlua_tile_root_load(const struct Nbt *tag);  /* the tile on the stack's top reads them from its record */
int  modlua_tile_get_obj(struct World *w, int x, int y, int z);
struct World *modlua_tile_world(lua_State *ls, int idx);
void modlua_tile_pos(lua_State *ls, int idx, int *x, int *y, int *z);
void modlua_push_tile_mt(void);
int  modlua_draw_into(const char *mod, ModDrawList *out, float partial);   /* [luaevents] a dimension's renderer */
/* [luagui] mod_lua_ext.c: the world pass's draw object while it is being recorded (RenderWorldLastEvent), else nil */
void modlua_push_world_draw(float partial);
/* [luagui] mod_lua.c: __sys.ticket_event(ticket, dim, cx, cz, force) - ForceChunkEvent / UnforceChunkEvent */
int  modlua_l_ticket_event(lua_State *ls);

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
/* [luaevents] the flush raised: the mod whose capability table it was writing back (NULL: none known); what was
 * left to write is dropped */
const char *modlua_ent_flush_failed(void);
/* [luaevents] mod_lua.c: disable a mod for an error of its (logged once); call a mod's callback as that mod's code */
void modlua_mark_broken(const char *mod, const char *err);
int  modlua_call_as(const char *mod, int nargs, int nres);
void modlua_ent_world_closed(struct World *w);   /* its tiles' inventories go */
void modlua_ent_push_held(struct Entity *player, struct World *w, int hand);   /* a stack reference: the held stack */   /* the outermost call into Lua returned (mod_lua.c protected_call) */

/* mod_lua_portal.c: sc.portals and sc.regions (portal.h), and the portal_cross event's source */
void modlua_portal_open(void);
void modlua_portal_close(void);

/* [luasys] mod_lua_sys.c: Forge's systems past its registries and events - colour handlers, chunk capabilities, chunk
 * loading tickets, fake players, data fixers, a mod's own registries, loot, fluids, screens and structures */
void modlua_sys_open(void);
/* mod_lua_view.c: sc.view and sc.lod */
void modlua_view_open(void);
void modlua_view_close(void);
void modlua_sys_close(void);
void modlua_sys_lifecycle(const char *phase);
/* [luasys] for the other parts (mod_lua_fluid.c, mod_lua_gui.c, mod_lua_struct.c): the glue's functions (the table
 * the .lua halves return and add to) - modlua_glue_fn pushes one by name (0 and nothing pushed when there is none),
 * modlua_glue_call calls it (errors logged, nres nils on failure); an NBT view (sc.nbt) of a compound, valid until
 * modlua_nbt_views_expire; a stack as {item, count, damage, tag} and back; a java.util.Random for a callback (spent
 * with the views); the server's world of a dimension (NULL when not loaded) */
struct ItemStack;

int  modlua_glue_fn(const char *name);
int  modlua_glue_call(int nargs, int nres);
void modlua_nbt_views_expire(void);
void modlua_push_stack(lua_State *ls, const struct ItemStack *s);
struct ItemStack modlua_to_stack(lua_State *ls, int idx);
struct World *modlua_server_world(int dim);
/* mod_lua_sys.c: the one java.util.Random userdata ("sc.sys.random", and "sc.struct.random" for the same
 * metatable) - modlua_new_random pushes a Random of the holder's own (all zero: jr_seed it), modlua_check_random is the Random of the
 * one at idx (an error when it was a callback's and the callback returned). A Java long crosses as two numbers, hi
 * (signed) and lo (the unsigned low 32 bits), since a Lua number is exact only to 2^53: modlua_long_arg reads hi, lo -
 * or one number - at idx (0 when there is none) */
JRandom *modlua_new_random(lua_State *ls);
JRandom *modlua_check_random(lua_State *ls, int idx);
int64_t modlua_long_arg(lua_State *ls, int idx);
void modlua_push_long_parts(lua_State *ls, int64_t v);

/* [luagui] for mod_lua_gui.c: a tile entity's inventory (mod_lua_ent.c; the bus lock held) - its stacks or NULL,
 * isItemValidForSlot, markDirty; and mod_lua_ext.c's draw object for a screen's layers - modlua_draw_begin pushes one
 * that records into out (in the scaled screen's coordinates, as a HUD callback's) and returns the list that was being
 * recorded, which modlua_draw_end puts back */
struct ItemStack *modlua_ent_inv(struct World *w, int x, int y, int z, int *size, int *limit);
int  modlua_ent_inv_valid(struct World *w, int x, int y, int z, int slot, const struct ItemStack *st);
void modlua_ent_inv_changed(struct World *w, int x, int y, int z);
ModDrawList *modlua_draw_begin(ModDrawList *out, float partial, int width, int height);
void modlua_draw_end(ModDrawList *prev);

/* mod_lua_ext.c */
int modlua_core_phase_open(void);

/* mod_lua_mob.c */
void modlua_mob_open(void);
void modlua_mob_lifecycle(const char *phase);
void modlua_mob_close(void);

/* [bodies] mod_lua_body.c: sc.bodies (entities with a full orientation, oriented boxes, meshes, seats, a rider's camera
 * and controls, per-tick state sync), sc.world.collision_boxes / liquids / entity_boxes, sc.entities.push and
 * sc.physics (mod_lua_body.lua) */
void modlua_body_open(void);
void modlua_body_lifecycle(const char *phase);
void modlua_body_close(void);

/* mod_lua_fluid.c, mod_lua_gui.c, mod_lua_struct.c: their primitives added to __sys (the table on the stack's top) by
 * modlua_sys_open, and their state dropped when the mods go */
void modlua_fluid_sys(lua_State *ls);
void modlua_gui_sys(lua_State *ls);
void modlua_struct_sys(lua_State *ls);
void modlua_fluid_close(void);
void modlua_gui_close(void);
void modlua_struct_close(void);
/* a screen's layer as its glue draws it, recorded into out (what c_draw replays; test_luasys.c reads it) */
void modlua_gui_record(int handle, int layer, int mx, int my, float partial, int width, int height, ModDrawList *out);

#endif
