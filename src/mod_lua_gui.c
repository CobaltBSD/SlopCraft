/* mod_lua_gui.c - the C half of the Lua API's screens past vanilla's shapes (mod_lua_gui.lua): Forge's IGuiHandler,
 * Container and GuiContainer, and a GuiScreen of the mod's own.
 *
 * A Lua container is a GUI_FORGE window of the server (server_window.c), as a Forge mod's Container is, with hooks of
 * its own (SvForgeWindowHooks: each window keeps the set it was opened with): its slots in the mod's layout, the
 * mod's own ones backed by the tile entity's inventory at the position (mod_lua_ent.c) or by the mod's functions,
 * Slot's isItemValid / getSlotStackLimit / canTakeStack / onTake, Container.transferStackInSlot, canInteractWith,
 * enchantItem (the buttons: CPacketEnchantItem) and detectAndSendChanges' window properties (updateProgressBar on the
 * client). The client is told with FML's OpenGui message, as for a Forge mod; its screen (net_gui.c's Forge container
 * screen, again with hooks of its own) draws the mod's background, buttons and text through the API's draw objects
 * (mod_lua_ext.c), recorded and replayed in the frame. A plain screen is net_gui.c's Forge screen the same way.
 *
 * Everything here that runs Lua takes the bus lock (mods_lock). */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "game.h"
#include "gui.h"
#include "gui_container.h"
#include "entity.h"
#include "item.h"
#include "net.h"
#include "player.h"
#include "server.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void modlua_gui_sys(lua_State *ls);
void modlua_gui_close(void);
/* a screen's layer as its glue draws it, recorded into out (what c_draw replays; test_luasys.c reads it) */
void modlua_gui_record(int handle, int layer, int mx, int my, float partial, int width, int height, ModDrawList *out);
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* item.c */
void sound_play_ui(const char *name, float pitch);               /* game.c */
void sv_window_close(ServerPlayer *sp, int send);                /* server_window.c */

/* ================================================================== the server's windows */
#define MAX_LUA_WINDOWS 256
typedef struct LuaWin {
    int used, handle;
    ServerPlayer *sp;
    int window_id;
    int dim, x, y, z, has_pos;
    int own;                       /* the mod's own slots */
    int inv_slot[MAX_SLOTS];       /* per own ordinal: the slot of the tile's inventory, -1 the mod's functions */
    int data_n, data_last[64], data_sent;
} LuaWin;
static LuaWin g_wins[MAX_LUA_WINDOWS];
static int g_next_handle = 1;

static LuaWin *win_of(int handle) {
    for (int i = 0; i < MAX_LUA_WINDOWS; i++) if (g_wins[i].used && g_wins[i].handle == handle) return &g_wins[i];
    return NULL;
}

static World *win_world(const LuaWin *lw) { return modlua_server_world(lw->dim); }

/* the tile entity's stacks when the window's slots are backed by one */
static ItemStack *win_inv(const LuaWin *lw, int *size) {
    if (!lw->has_pos) return NULL;
    return modlua_ent_inv(win_world(lw), lw->x, lw->y, lw->z, size, NULL);
}

static int same_stack(const ItemStack *a, const ItemStack *b) {
    if (stack_empty(a) && stack_empty(b)) return 1;
    if (stack_empty(a) || stack_empty(b)) return 0;
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

/* Container.detectAndSendChanges' half for the mod's ints (IContainerListener.sendWindowProperty): the glue's data
 * of the window, each that changed since it was last sent */
static void win_send_data(LuaWin *lw) {
    if (!modlua_glue_fn("gui_data")) return;
    lua_pushinteger(L, lw->handle);
    modlua_glue_call(1, 1);
    if (lua_istable(L, -1)) {
        int n = (int)lua_objlen(L, -1);
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) {
            lua_rawgeti(L, -1, i + 1);
            int v = (int)lua_tonumber(L, -1);
            lua_pop(L, 1);
            if (!lw->data_sent || i >= lw->data_n || v != lw->data_last[i]) {
                lw->data_last[i] = v;
                if (lw->sp) sv_window_property(lw->sp, lw->window_id, i, v);
            }
        }
        lw->data_n = n;
        lw->data_sent = 1;
    }
    lua_pop(L, 1);
}

static void w_load(int handle, ItemStack *mirror, int n, int tick) {
    LuaWin *lw = win_of(handle);
    int size = 0;
    if (!lw) return;
    mods_lock();
    ItemStack *inv = win_inv(lw, &size);
    for (int k = 0; k < n && k < lw->own; k++) {
        int s = lw->inv_slot[k];
        stack_free(&mirror[k]);
        mirror[k] = stack_make(0, 0, 0);
        if (s >= 0) { if (inv && s < size && !stack_empty(&inv[s])) mirror[k] = stack_copy(&inv[s]); }
        else if (modlua_glue_fn("gui_get")) {
            lua_pushinteger(L, handle);
            lua_pushinteger(L, k);
            modlua_glue_call(2, 1);
            if (!lua_isnil(L, -1)) mirror[k] = modlua_to_stack(L, -1);
            lua_pop(L, 1);
        }
    }
    if (tick) win_send_data(lw);
    mods_unlock();
}

static void w_store(int handle, ItemStack *mirror, int n) {
    LuaWin *lw = win_of(handle);
    int size = 0, changed = 0;
    if (!lw) return;
    mods_lock();
    ItemStack *inv = win_inv(lw, &size);
    for (int k = 0; k < n && k < lw->own; k++) {
        int s = lw->inv_slot[k];
        if (s >= 0) {
            if (!inv || s >= size || same_stack(&inv[s], &mirror[k])) continue;
            stack_free(&inv[s]);
            inv[s] = stack_empty(&mirror[k]) ? stack_make(0, 0, 0) : stack_copy(&mirror[k]);
            changed = 1;
        } else if (modlua_glue_fn("gui_set")) {
            lua_pushinteger(L, handle);
            lua_pushinteger(L, k);
            if (stack_empty(&mirror[k])) lua_pushnil(L); else modlua_push_stack(L, &mirror[k]);
            modlua_glue_call(3, 0);
        }
    }
    if (changed) modlua_ent_inv_changed(win_world(lw), lw->x, lw->y, lw->z);   /* IInventory.markDirty */
    mods_unlock();
}

/* the glue's answer about one of the window's (or the client screen's) own slots */
static int slot_question(const char *fn, int handle, int ordinal, const ItemStack *st, int dflt) {
    int r = dflt;
    mods_lock();
    if (modlua_glue_fn(fn)) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, ordinal);
        if (st && !stack_empty(st)) modlua_push_stack(L, st); else lua_pushnil(L);
        modlua_glue_call(3, 1);
        if (lua_isboolean(L, -1)) r = lua_toboolean(L, -1);
        else if (lua_isnumber(L, -1)) r = (int)lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static int w_valid(int handle, int ordinal, const ItemStack *st) {
    LuaWin *lw = win_of(handle);
    if (!lw) return 1;
    if (!slot_question("gui_valid", handle, ordinal, st, 1)) return 0;
    /* and the tile's own isItemValidForSlot, as a Slot over its IInventory asks */
    if (ordinal < lw->own && lw->inv_slot[ordinal] >= 0 && lw->has_pos)
        return modlua_ent_inv_valid(win_world(lw), lw->x, lw->y, lw->z, lw->inv_slot[ordinal], st);
    return 1;
}

static int w_limit(int handle, int ordinal) {
    LuaWin *lw = win_of(handle);
    int limit = 64;
    if (lw && lw->has_pos) modlua_ent_inv(win_world(lw), lw->x, lw->y, lw->z, NULL, &limit);
    return slot_question("gui_limit", handle, ordinal, NULL, limit > 0 ? limit : 64);
}

static int w_can_take(int handle, int ordinal) { return slot_question("gui_can_take", handle, ordinal, NULL, 1); }

/* Container.canInteractWith: a tile's isUsableByPlayer (the player within 8 blocks of the block's middle, in its
 * world), and what the mod says */
static int w_can_interact(int handle) {
    LuaWin *lw = win_of(handle);
    if (!lw || !lw->sp || !lw->sp->p) return 0;
    if (lw->has_pos) {
        Entity *e = &lw->sp->p->e;
        double dx = e->posX - (lw->x + 0.5), dy = e->posY - (lw->y + 0.5), dz = e->posZ - (lw->z + 0.5);
        if (e->world != win_world(lw) || dx * dx + dy * dy + dz * dz > 64.0) return 0;
    }
    int r = 1;
    mods_lock();
    if (modlua_glue_fn("gui_usable")) {
        lua_pushinteger(L, handle);
        modlua_glue_call(1, 1);
        r = lua_isnil(L, -1) || lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static void w_closed(int handle) {
    LuaWin *lw = win_of(handle);
    mods_lock();
    if (modlua_glue_fn("gui_closed")) {
        lua_pushinteger(L, handle);
        lua_pushboolean(L, 0);
        modlua_glue_call(2, 0);
    }
    mods_unlock();
    if (lw) memset(lw, 0, sizeof *lw);
}

/* Container.transferStackInSlot: the glue names the ranges of the container's slots the stack may go into, in
 * order (mergeItemStack each, [start, stop), reverse); nil is the default rule (the Forge window's: own <-> player) */
static int transfer_by_glue(int handle, Container *c, int index, ItemStack *ret) {
    int ranges[16][3], nr = 0, none = 1;
    mods_lock();
    if (modlua_glue_fn("gui_transfer")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, index);
        lua_pushinteger(L, c->count);
        modlua_glue_call(3, 1);
        none = !lua_istable(L, -1);
        for (int i = 1; !none && i <= (int)lua_objlen(L, -1) && nr < 16; i++) {
            lua_rawgeti(L, -1, i);
            if (lua_istable(L, -1)) {
                for (int k = 0; k < 3; k++) {
                    lua_rawgeti(L, -1, k + 1);
                    ranges[nr][k] = k == 2 ? lua_toboolean(L, -1) : (int)lua_tonumber(L, -1);
                    lua_pop(L, 1);
                }
                nr++;
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    mods_unlock();
    if (none) return 0;
    *ret = stack_make(0, 0, 0);
    if (index < 0 || index >= c->count || !c->slots[index].st || stack_empty(c->slots[index].st)) return 1;
    ItemStack *st = c->slots[index].st;
    ItemStack before = stack_copy(st);
    int merged = 0;
    for (int i = 0; i < nr && !merged; i++) {
        int a = ranges[i][0] < 0 ? 0 : ranges[i][0], b = ranges[i][1] > c->count ? c->count : ranges[i][1];
        if (a < b) merged = container_merge(c, st, a, b, ranges[i][2]);
    }
    if (!merged) { stack_free(&before); return 1; }
    int left = stack_empty(st) ? 0 : st->count;
    if (!left) { stack_free(st); *st = stack_make(0, 0, 0); }
    if (c->changed) c->changed(c, index);
    c->dirty = 1;
    if (left == before.count) { stack_free(&before); return 1; }
    if (c->on_take) c->on_take(c, index, &before);
    *ret = before;
    return 1;
}

static void w_taken(int handle, int ordinal, const ItemStack *taken) {
    mods_lock();
    if (modlua_glue_fn("gui_taken")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, ordinal);
        if (taken && !stack_empty(taken)) modlua_push_stack(L, taken); else lua_pushnil(L);
        modlua_glue_call(3, 0);
    }
    mods_unlock();
}

static int w_button(int handle, int id) {
    int r = 0;
    mods_lock();
    if (modlua_glue_fn("gui_button")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, id);
        modlua_glue_call(2, 1);
        r = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static const SvForgeWindowHooks LUA_WINDOW_HOOKS = {
    .valid = w_valid, .limit = w_limit, .can_interact = w_can_interact, .closed = w_closed, .can_take = w_can_take,
    .load = w_load, .store = w_store, .transfer = transfer_by_glue, .taken = w_taken, .button = w_button,
};

/* __sys.gui_handle(): a new handle for a window or a client screen */
static int l_gui_handle(lua_State *ls) { lua_pushinteger(ls, g_next_handle++); return 1; }

/* __sys.gui_open_window(handle, player, mod, gui id, dim, x, y, z (nil for nowhere), layout {code, ...},
 * inv_slots {slot | -1, ...}) -> window id: FMLNetworkHandler.openGui for an EntityPlayerMP; 0 when not opened */
static int l_gui_open_window(lua_State *ls) {
    int handle = (int)luaL_checknumber(ls, 1);
    ServerPlayer *sp = sv_player_by_name(luaL_checkstring(ls, 2));
    const char *mod = luaL_checkstring(ls, 3);
    int gui = (int)luaL_checknumber(ls, 4), dim = (int)luaL_checknumber(ls, 5);
    int has_pos = lua_isnumber(ls, 6) && lua_isnumber(ls, 7) && lua_isnumber(ls, 8);
    int layout[MAX_SLOTS], n;
    luaL_checktype(ls, 9, LUA_TTABLE);
    luaL_checktype(ls, 10, LUA_TTABLE);
    if (!sp || !sp->p) return luaL_error(ls, "no player called \"%s\" on the server", lua_tostring(ls, 2));
    n = (int)lua_objlen(ls, 9);
    if (n <= 0 || n > MAX_SLOTS) return luaL_error(ls, "a container has 1 to %d slots", MAX_SLOTS);
    LuaWin *lw = NULL;
    for (int i = 0; i < MAX_LUA_WINDOWS && !lw; i++) if (!g_wins[i].used) lw = &g_wins[i];
    if (!lw) return luaL_error(ls, "too many open mod windows");
    memset(lw, 0, sizeof *lw);
    lw->used = 1;
    lw->handle = handle;
    lw->sp = sp;
    lw->dim = dim;
    lw->has_pos = has_pos;
    if (has_pos) { lw->x = (int)lua_tonumber(ls, 6); lw->y = (int)lua_tonumber(ls, 7); lw->z = (int)lua_tonumber(ls, 8); }
    for (int i = 0; i < n; i++) {
        lua_rawgeti(ls, 9, i + 1);
        layout[i] = (int)lua_tonumber(ls, -1);
        lua_pop(ls, 1);
        if (layout[i] >= lw->own) lw->own = layout[i] + 1;
    }
    for (int k = 0; k < lw->own && k < MAX_SLOTS; k++) {
        lua_rawgeti(ls, 10, k + 1);
        lw->inv_slot[k] = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : -1;
        lua_pop(ls, 1);
    }
    int id = sv_window_open_forge_hooks(sp, &LUA_WINDOW_HOOKS, handle, mod, gui, lw->x, lw->y, lw->z, layout, n);
    if (id <= 0) { memset(lw, 0, sizeof *lw); lua_pushinteger(ls, 0); return 1; }
    lw->window_id = id;
    lua_pushinteger(ls, id);
    return 1;
}

/* __sys.gui_close_window(player): EntityPlayer.closeScreen */
static int l_gui_close_window(lua_State *ls) {
    ServerPlayer *sp = sv_player_by_name(luaL_checkstring(ls, 1));
    if (sp) sv_window_close(sp, 1);
    return 0;
}

/* __sys.gui_send_data(handle): detectAndSendChanges' properties now (the server's tick does it anyway) */
static int l_gui_send_data(lua_State *ls) {
    LuaWin *lw = win_of((int)luaL_checknumber(ls, 1));
    if (lw) win_send_data(lw);
    return 0;
}

/* ================================================================== the client's screens */
#define MAX_LUA_SCREENS 16
typedef struct LuaScreen { int used, handle, window_id, container; ModDrawList list; } LuaScreen;
static LuaScreen g_screens[MAX_LUA_SCREENS];

static LuaScreen *screen_of(int handle) {
    for (int i = 0; i < MAX_LUA_SCREENS; i++) if (g_screens[i].used && g_screens[i].handle == handle) return &g_screens[i];
    return NULL;
}

static LuaScreen *screen_slot(int handle, int window_id, int container) {
    LuaScreen *s = screen_of(handle);
    for (int i = 0; i < MAX_LUA_SCREENS && !s; i++) if (!g_screens[i].used) s = &g_screens[i];
    if (!s) return NULL;
    if (!s->used) mods_draw_init(&s->list);
    s->used = 1;
    s->handle = handle;
    s->window_id = window_id;
    s->container = container;
    return s;
}

/* GuiContainer.drawGuiContainerBackgroundLayer (layer 0, with the buttons), drawGuiContainerForegroundLayer (1, at
 * guiLeft / guiTop) and the rest of drawScreen (2): the glue records into the screen's list, replayed at once */
void modlua_gui_record(int handle, int layer, int mx, int my, float partial, int width, int height, ModDrawList *out) {
    mods_draw_clear(out);
    mods_lock();
    if (modlua_glue_fn("gui_draw")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, layer);
        lua_pushinteger(L, mx);
        lua_pushinteger(L, my);
        ModDrawList *prev = modlua_draw_begin(out, partial, width, height);
        modlua_glue_call(5, 0);
        modlua_draw_end(prev);
    }
    mods_unlock();
}

static void c_draw(int handle, int layer, int mx, int my, float partial) {
    LuaScreen *s = screen_of(handle);
    if (!s) return;
    modlua_gui_record(handle, layer, mx, my, partial, g_game.scaled_width, g_game.scaled_height, &s->list);
    if (s->list.nops) mods_draw_replay(&s->list);
}

static int c_mouse(int handle, int x, int y, int button, int down) {
    int r = 0;
    mods_lock();
    if (modlua_glue_fn("gui_mouse")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, x);
        lua_pushinteger(L, y);
        lua_pushinteger(L, button);
        lua_pushboolean(L, down);
        modlua_glue_call(5, 1);
        r = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static int c_key(int handle, uint32_t chr, int key) {
    int r = 0;
    mods_lock();
    if (modlua_glue_fn("gui_key")) {
        char u[8] = {0};
        lua_pushinteger(L, handle);
        if (chr >= 32 && chr < 0x80) u[0] = (char)chr;
        else if (chr >= 0x80 && chr < 0x800) { u[0] = (char)(0xC0 | chr >> 6); u[1] = (char)(0x80 | (chr & 0x3F)); }
        else if (chr >= 0x800 && chr < 0x10000) {
            u[0] = (char)(0xE0 | chr >> 12); u[1] = (char)(0x80 | (chr >> 6 & 0x3F)); u[2] = (char)(0x80 | (chr & 0x3F));
        }
        lua_pushstring(L, u);
        lua_pushinteger(L, key);
        modlua_glue_call(3, 1);
        r = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    return r;
}

static void c_tick(int handle) {
    mods_lock();
    if (modlua_glue_fn("gui_client_tick")) { lua_pushinteger(L, handle); modlua_glue_call(1, 0); }
    mods_unlock();
}
static void c_resize(int handle, int w, int h) {
    mods_lock();
    if (modlua_glue_fn("gui_resize")) {
        lua_pushinteger(L, handle); lua_pushinteger(L, w); lua_pushinteger(L, h);
        modlua_glue_call(3, 0);
    }
    mods_unlock();
}
static void c_closed(int handle) {
    LuaScreen *s = screen_of(handle);
    mods_lock();
    if (modlua_glue_fn("gui_closed")) { lua_pushinteger(L, handle); lua_pushboolean(L, 1); modlua_glue_call(2, 0); }
    mods_unlock();
    if (s) { mods_draw_free(&s->list); memset(s, 0, sizeof *s); }
}
static void c_wheel(int handle, int x, int y, int notches) {
    mods_lock();
    if (modlua_glue_fn("gui_wheel")) {
        lua_pushinteger(L, handle); lua_pushinteger(L, x); lua_pushinteger(L, y); lua_pushinteger(L, notches);
        modlua_glue_call(4, 0);
    }
    mods_unlock();
}
static int c_pauses(int handle) { return slot_question("gui_pauses", handle, 0, NULL, 1); }
/* GuiScreen.mouseClickMove */
static void c_drag(int handle, int x, int y, int button) {
    mods_lock();
    if (modlua_glue_fn("gui_drag")) {
        lua_pushinteger(L, handle); lua_pushinteger(L, x); lua_pushinteger(L, y); lua_pushinteger(L, button);
        modlua_glue_call(4, 0);
    }
    mods_unlock();
}

/* GuiContainer.renderHoveredToolTip of the mod's container (def.tooltip): true - it drew its own through the draw
 * object (replayed now) or none; a list of lines - renderToolTip with those (getItemToolTip's answer); nil - vanilla's */
static int c_tooltip(int handle, int index, const ItemStack *st, int mx, int my) {
    LuaScreen *s = screen_of(handle);
    int r = 0;
    const char *lines[32];
    int n = 0;
    if (!s) return 0;
    mods_draw_clear(&s->list);
    mods_lock();
    if (modlua_glue_fn("gui_tooltip")) {
        lua_pushinteger(L, handle);
        lua_pushinteger(L, index);
        if (st && !stack_empty(st)) modlua_push_stack(L, st); else lua_pushnil(L);
        lua_pushinteger(L, mx);
        lua_pushinteger(L, my);
        ModDrawList *prev = modlua_draw_begin(&s->list, 0.0f, g_game.scaled_width, g_game.scaled_height);
        modlua_glue_call(6, 1);
        modlua_draw_end(prev);
        if (lua_istable(L, -1)) {
            static char keep[32][256];
            for (int i = 1; i <= (int)lua_objlen(L, -1) && n < 32; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1)) { snprintf(keep[n], sizeof keep[n], "%s", lua_tostring(L, -1)); lines[n] = keep[n]; n++; }
                lua_pop(L, 1);
            }
            r = 1;
        } else r = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    mods_unlock();
    if (s->list.nops) mods_draw_replay(&s->list);
    if (n) gui_draw_tooltip(&g_game, lines, n, mx, my);
    return r;
}

/* the client's prediction of a click, by the server's rules (Slot.isItemValid / getSlotStackLimit / canTakeStack) */
static int c_slot_rule(int handle, int index, int op, const ItemStack *st) {
    if (op == 0) return slot_question("gui_valid", handle, index, st, 1);
    if (op == 1) return slot_question("gui_limit", handle, index, NULL, 64);
    return slot_question("gui_can_take", handle, index, NULL, 1);
}

static const NetForgeGuiHooks LUA_SCREEN_HOOKS = {
    .draw = c_draw, .mouse = c_mouse, .key = c_key, .tick = c_tick, .resize = c_resize, .closed = c_closed,
    .wheel = c_wheel, .pauses = c_pauses, .slot_rule = c_slot_rule, .transfer = transfer_by_glue, .tooltip = c_tooltip,
    .drag = c_drag,
};

/* FML's OpenGui for a Lua mod (the server's OpenGui message): the glue's client side of the container - its size and
 * slots - as net_gui.c's Forge container screen; any other mod's goes on to the Forge layer */
static void (*g_prev_open_gui)(Game *g, int window_id, const char *mod, int gui_id, int x, int y, int z);
static void lua_open_gui(Game *g, int window_id, const char *mod, int gui_id, int x, int y, int z) {
    int handled = 0;
    if (L) {
        mods_lock();
        if (modlua_glue_fn("gui_client_open")) {
            lua_pushinteger(L, window_id);
            lua_pushstring(L, mod);
            lua_pushinteger(L, gui_id);
            lua_pushinteger(L, x); lua_pushinteger(L, y); lua_pushinteger(L, z);
            modlua_glue_call(6, 4);
            if (lua_isnumber(L, -4) && lua_istable(L, -1)) {
                int handle = (int)lua_tonumber(L, -4), xs = (int)lua_tonumber(L, -3), ys = (int)lua_tonumber(L, -2);
                int n = (int)lua_objlen(L, -1) / 3, lay[MAX_SLOTS * 3];
                if (n > MAX_SLOTS) n = MAX_SLOTS;
                for (int i = 0; i < n * 3; i++) { lua_rawgeti(L, -1, i + 1); lay[i] = (int)lua_tonumber(L, -1); lua_pop(L, 1); }
                handled = 1;
                Screen *s = screen_slot(handle, window_id, 1)
                          ? net_gui_forge_container_hooks(g, window_id, handle, xs, ys, lay, n, &LUA_SCREEN_HOOKS) : NULL;
                if (s) game_display_screen(g, s);
            }
            lua_pop(L, 4);
        }
        mods_unlock();
    }
    if (!handled && g_prev_open_gui) g_prev_open_gui(g, window_id, mod, gui_id, x, y, z);
}

/* SPacketWindowProperty: Container.updateProgressBar of the open Lua container */
static void (*g_prev_window_property)(Game *g, int window_id, int property, int value);
static void lua_window_property(Game *g, int window_id, int property, int value) {
    if (g_prev_window_property) g_prev_window_property(g, window_id, property, value);
    for (int i = 0; i < MAX_LUA_SCREENS; i++) {
        LuaScreen *s = &g_screens[i];
        if (!s->used || !s->container || s->window_id != window_id) continue;
        mods_lock();
        if (modlua_glue_fn("gui_property")) {
            lua_pushinteger(L, s->handle); lua_pushinteger(L, property); lua_pushinteger(L, value);
            modlua_glue_call(3, 0);
        }
        mods_unlock();
    }
}

/* the client's two hooks, in front of whatever is there (the Forge layer may install its own after the Lua state
 * opens: asked again whenever the glue wants them) */
static int l_gui_hook(lua_State *ls) {
    (void)ls;
    if (g_net_forge_open_gui != lua_open_gui) { g_prev_open_gui = g_net_forge_open_gui; g_net_forge_open_gui = lua_open_gui; }
    if (g_net_hooks.window_property != lua_window_property) {
        g_prev_window_property = g_net_hooks.window_property;
        g_net_hooks.window_property = lua_window_property;
    }
    return 0;
}

/* __sys.gui_show(handle): Minecraft.displayGuiScreen with a screen of the mod's own */
static int l_gui_show(lua_State *ls) {
    int handle = (int)luaL_checknumber(ls, 1);
    if (!screen_slot(handle, 0, 0)) return luaL_error(ls, "too many mod screens open");
    Screen *s = net_gui_forge_screen_hooks(&g_game, handle, &LUA_SCREEN_HOOKS);
    if (s) game_display_screen(&g_game, s);
    lua_pushboolean(ls, s != NULL);
    return 1;
}

/* __sys.gui_hide(): mc.displayGuiScreen(null) */
static int l_gui_hide(lua_State *ls) { (void)ls; game_display_screen(&g_game, NULL); return 0; }

/* __sys.gui_button_press(window, id): CPacketEnchantItem (PlayerControllerMP.sendEnchantPacket) */
static int l_gui_button_press(lua_State *ls) {
    net_send_enchant_item((int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2));
    return 0;
}

static int l_gui_text_width(lua_State *ls) { lua_pushinteger(ls, font_width(luaL_checkstring(ls, 1))); return 1; }
static int l_gui_click_sound(lua_State *ls) { (void)ls; sound_play_ui("ui.button.click", 1.0f); return 0; }

void modlua_gui_sys(lua_State *ls) {
    static const luaL_Reg F[] = {
        {"gui_handle", l_gui_handle}, {"gui_open_window", l_gui_open_window}, {"gui_close_window", l_gui_close_window},
        {"gui_send_data", l_gui_send_data}, {"gui_hook", l_gui_hook}, {"gui_show", l_gui_show}, {"gui_hide", l_gui_hide},
        {"gui_button_press", l_gui_button_press}, {"gui_text_width", l_gui_text_width},
        {"gui_click_sound", l_gui_click_sound}, {NULL, NULL}};
    for (const luaL_Reg *r = F; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); }
}

void modlua_gui_close(void) {
    if (g_net_forge_open_gui == lua_open_gui) g_net_forge_open_gui = g_prev_open_gui;
    if (g_net_hooks.window_property == lua_window_property) g_net_hooks.window_property = g_prev_window_property;
    g_prev_open_gui = NULL;
    g_prev_window_property = NULL;
    memset(g_wins, 0, sizeof g_wins);
    for (int i = 0; i < MAX_LUA_SCREENS; i++) if (g_screens[i].used) mods_draw_free(&g_screens[i].list);
    memset(g_screens, 0, sizeof g_screens);
    g_next_handle = 1;
}


#endif /* SC_HAVE_LUA */
