/* test_mods.c - headless checks for the Lua modding API (mods.c, mod_lua.c, mod_lua_ext.c): the loader, the
 * manifest, dependency ordering and every way it can fail, the sandbox, the error boundary, the event bus
 * (priorities, cancellation, receive-cancelled, message replacement), the block / item registries, and what Forge
 * has beyond them: block states, block behaviour, coremods, key bindings, named channels, chunk generators,
 * capabilities and models.
 *
 * The mods it loads are written out into build/tmp/modtest/mods by the test itself, so a failure points at this file
 * rather than at one of the example mods in docs/examples/mods - all but the last check, which copies
 * docs/examples/mods/examplemod into a fresh game directory to show that being in mods/ is what loads a mod. It reads
 * no assets and needs no window, and it runs from the project root rather than from build/ because the mods it
 * writes are addressed relative to the root.
 *
 * This is a test of the Lua API, so it is built with -DSC_HAVE_LUA and linked against LuaJIT. Compiled without
 * either, the whole body below compiles away to a main() that says so and passes - see the #ifndef.
 *
 * Usage: test_mods
 * Build (Git Bash, project root, after make):
 *   clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/game_nomain_mods.o && \
 *     clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include -DSC_HAVE_LUA \
 *     tests/test_mods.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) build/game_nomain_mods.o -o build/test_mods.exe \
 *     -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg \
 *     -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && ./build/test_mods.exe
 */
#include "../src/mods.h"
#include "../src/block.h"
#include "../src/item.h"
#include "../src/entity.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int item_is_block_item(const Item *it);   /* item.c; not in a header */
int living_slot_for_item(const ItemStack *s);   /* entity_living.c (entity_internal.h) */
static int equipment_slot_for_stack_test(const ItemStack *s) { return living_slot_for_item(s); }
#include "../src/crafting.h"
#include "../src/assets.h"
#include "../src/options.h"
/* commands.c: a mod's command, as the dispatcher calls it */
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);
const char *i18n_fmt(const char *key, ...);   /* gui.c */
static char g_reply[256];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }
#include "../src/commands.h"
#include "../src/stats.h"
#include "../src/world.h"   /* [luaent] a server world for getActualState */
#include "../src/net.h"     /* [luaent] g_stack_share_tag_hook */
#include "../src/gen_biome.h"   /* [luaevents] the terrain events' hooks */
#include "../src/gui.h"         /* [luaevents] HUD_EL_* */
#include "../src/game.h"        /* [luaevents] GSE_* */
#include "../src/gui_screens.h" /* [forgegui] an engine screen's ButtonList */
#include "../src/gui_enchant.h" /* [forgegui3] GuiBeacon's buttons (BeaconView) */
#include "../src/render_mobs.h" /* [luaevents] RenderLivingEvent's hooks */
#include "../src/entity_internal.h"   /* [luaevents] EntityVT */
static void tile_stub_load(void *c, struct World *w, int x, int y, int z, const struct Nbt *t) { (void)c; (void)w; (void)x; (void)y; (void)z; (void)t; }
static void tile_stub_unload(void *c, struct World *w, int x, int y, int z, int r) { (void)c; (void)w; (void)x; (void)y; (void)z; (void)r; }
static struct Nbt *tile_stub_save(void *c, struct World *w, int x, int y, int z) { (void)c; (void)w; (void)x; (void)y; (void)z; return NULL; }
static char g_ore_seen[128];
static void ore_seen(const char *ore, const char *item) { snprintf(g_ore_seen, sizeof g_ore_seen, "%s=%s", ore, item); }

static int failures;
#define CHECK(cond, ...) do { \
        if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } \
    } while (0)

#ifndef SC_HAVE_LUA

int main(void) {
    printf("test_mods: built without LuaJIT (SC_HAVE_LUA undefined); nothing to test\n");
    return 0;
}

#else

#define DIR_ROOT "build/tmp/modtest"

static void write_file(const char *path, const char *text) {
    if (!file_write(path, (const uint8_t *)text, strlen(text)))
        printf("FAIL could not write %s\n", path), failures++;
}

static void write_mod(const char *id, const char *manifest, const char *lua) {
    char dir[256], path[320];
    snprintf(dir, sizeof dir, DIR_ROOT "/mods/%s", id);
    dir_create_all(dir);
    snprintf(path, sizeof path, "%s/mod.json", dir);
    write_file(path, manifest);
    if (!lua) return;
    snprintf(path, sizeof path, "%s/init.lua", dir);
    write_file(path, lua);
}

/* ------------------------------------------------------------------ the mods this test loads */

/* [luaevents] "luaev": the sandbox's per-mod views of what every mod shares, the read-back of event tables a handler
 * filled with nonsense (each of these used to end the process from outside any protected call), the events the Forge
 * layer posted on paths of its own, commands' aliases / completion / client side / checkPermission, the mods' JSON
 * recipes, removal, custom recipes and NBT outputs, a mob's tracking and flags, a dimension's provider fields. What a
 * handler saw is reported back through the probe: gui_key_pre with key 99 is cancelled when ORDER is as expected. */
static const char *LUAEV_LUA =
    "ORDER = ''\n"
    "local on_ = sc.on\n"
    "local function on(name, fn, opt) on_(name, function(e) if ARMED then return fn(e) end end, opt or {priority = 'lowest'}) end\n"
    "if pcall(function() sc.on = nil end) then error('sc.on could be overwritten') end\n"
    "if pcall(function() string.format = nil end) then error('string.format could be overwritten') end\n"
    "if pcall(function() sc.world.get_block = nil end) then error('sc.world could be overwritten') end\n"
    "if pcall(function() table.insert = nil end) then error('table.insert could be overwritten') end\n"
    "rawset(sc, 'luaev_mark', 1)\n"
    "_G.LUAEV_G = 1\n"
    "if LUAEV_G ~= 1 then error('_G is not the mod\\'s own globals') end\n"
    "if getfenv(0).MODID ~= 'luaev' then error('getfenv(0) is not the mod\\'s environment') end\n"
    "if loadstring('return MODID')() ~= 'luaev' then error('a loadstring chunk ran outside the mod\\'s environment') end\n"
    "if pcall(setfenv, 0, {}) then error('setfenv(0) was allowed') end\n"
    "if getmetatable('') ~= false then error('the strings\\' metatable is reachable') end\n"
    "if ('%d'):format(7) ~= '7' then error('string methods broke') end\n"
    "if sc.coremod_mark ~= 'core' then error('a coremod could not replace sc.*: ' .. tostring(sc.coremod_mark)) end\n"
    /* read-back: nonsense where numbers and stacks go, and a metatable whose __index raises */
    "on('living_fall', function(e) e.distance = {}; e.multiplier = 'x'\n"
    "  setmetatable(e, {__index = function() error('boom') end}) end)\n"
    "on('living_drops', function(e) e.drops = { {item = 'minecraft:stone', count = {}}, {item = {}, count = 2}, 'junk',\n"
    "  setmetatable({}, {__index = function() error('boom') end}) } end)\n"
    "on('entity_hurt', function(e) e.amount = {} end)\n"
    "on('use_item_finish', function(e) e.result = {item = 'minecraft:apple', count = 'many', damage = {}} end)\n"
    "on('anvil_update', function(e) e.output = {item = 'minecraft:apple', count = {}}; e.cost = 1e300 end)\n"
    "on('potion_brew_pre', function(e) e.stacks = { {count = {}}, 5 } end)\n"
    /* the new events */
    "on('server_about_to_start', function(e) ORDER = ORDER .. 'A' end)\n"
    "on('server_starting', function(e) ORDER = ORDER .. 'S' end)\n"
    "on('server_start', function(e) ORDER = ORDER .. 'T' end)\n"
    "on('server_stop', function(e) ORDER = ORDER .. 'P' end)\n"
    "on('server_stopped', function(e) ORDER = ORDER .. 'Q' end)\n"
    "on('render_tick', function(e) ORDER = ORDER .. (e.phase == 'start' and 'r' or 'R') end)\n"
    "on('texture_stitch_pre', function(e) ORDER = ORDER .. 't' end)\n"
    "on('color_handler_block', function(e) ORDER = ORDER .. 'c' end)\n"
    "on('model_bake', function(e) ORDER = ORDER .. 'b' end)\n"
    "on('play_sound_source', function(e) if e.sound == 'ui.button.click' then ORDER = ORDER .. 's' end end)\n"
    "on('render_overlay_pre', function(e) if e.element == 'helmet' then e.cancelled = true end end)\n"
    "on('render_living_pre', function(e) e.cancelled = true end)\n"
    "on('render_specials_pre', function(e) e.cancelled = true end)\n"
    "on('render_hand', function(e) e.cancelled = true end)\n"
    "on('fog_colors', function(e) e.red = 0.25 end)\n"
    "on('fog_density', function(e) e.density = 0.5; e.cancelled = true end)\n"
    "on('render_fog', function(e) e['end'] = e['end'] / 2 end)\n"
    "on('camera_setup', function(e) e.roll = 10; e.yaw = e.yaw + 1 end)\n"
    "on('fov_modifier', function(e) e.fov = 30 end)\n"
    "on('gui_draw_pre', function(e) if e.screen == 'inventory' then e.cancelled = true end end)\n"
    "on('gui_init_post', function(e) if e.width == 320 then ORDER = ORDER .. 'i' end end)\n"
    "on('gui_mouse_pre', function(e) if e.button == 1 and e.action == 'press' then e.cancelled = true end end)\n"
    "on_('gui_key_pre', function(e)\n"
    "  if e.key == 97 then ARMED = not ARMED; return end\n"
    "  if e.key == 99 then e.cancelled = (ORDER == e.screen); return end\n"
    "  if e.key == 98 then ORDER = ''; return end\n"
    "  if not ARMED then return end\n"
    "  if e.key == 30 then e.cancelled = true end end)\n"
    "on('populate', function(e) if e.kind == 'lake' then e.result = 'deny' end end)\n"
    "on('decorate', function(e) if e.kind == 'tree' then e.result = 'deny' end end)\n"
    "on('ore_gen', function(e) if e.kind == 'diamond' then e.result = 'deny' end end)\n"
    "on('sapling_grow_tree', function(e) e.result = 'deny' end)\n"
    "on('biome_grass_color', function(e) if e.biome == 1 then e.color = 0xFF0000 end end)\n"
    "on('init_noise_field', function(e) e.field[1] = 42; e.result = 'deny' end)\n"
    "on('potential_spawns', function(e)\n"
    "  local keep = {}\n"
    "  for _, s in ipairs(e.list) do if s.type ~= 'minecraft:zombie' then keep[#keep + 1] = s end end\n"
    "  keep[#keep + 1] = {type = 'minecraft:cow', weight = 7, min = 1, max = 2}\n"
    "  e.list = keep end)\n"
    "on('screenshot', function(e) e.file = 'other.png' end)\n"
    "on('entity_constructing', function(e) if e.entity.type == 'minecraft:pig' then ORDER = ORDER .. 'e' end end)\n"
    /* commands */
    "sc.commands.register { name = 'luaevcmd', aliases = {'lec', 'tp'}, run = function(ctx) LAST_ALIAS = ctx.alias; return true end,\n"
    "  complete = function(ctx) return {'alpha', 'beta', 'albatross'} end }\n"
    "sc.commands.register { name = 'luaevclient', client = true, run = function(ctx) ORDER = ORDER .. 'C' .. ctx.args[1] end }\n"
    "sc.commands.register { name = 'luaevsecret', check_permission = function(ctx) return false end, run = function() end }\n"
    /* recipes */
    "sc.recipes.remove('minecraft:stick')\n"
    "sc.recipes.shapeless { result = 'minecraft:paper', ingredients = {'minecraft:dirt', 'minecraft:gravel'},\n"
    "  nbt = { display = { Name = 'Note' } } }\n"
    "sc.recipes.custom { name = 'bricks',\n"
    "  matches = function(g) local n = 0\n"
    "    for i = 1, g.width * g.height do\n"
    "      if g[i].item == 'minecraft:clay_ball' then n = n + 1 elseif g[i].count > 0 then return false end end\n"
    "    return n == 3 end,\n"
    "  result = function(g) return {item = 'minecraft:brick', count = 5} end,\n"
    "  remaining = function(g) local r = {} for i = 1, g.width * g.height do r[i] = {item = 'minecraft:bowl', count = 1} end return r end }\n"
    "sc.recipes.condition('says', function(json) return json.value == 'yes' end)\n"
    "sc.recipes.factory('pair', function(json, name) sc.recipes.shapeless { result = json.out, ingredients = json.inputs } end)\n"
    /* a mob's EntityRegistry tracking and its flags; a dimension's provider */
    "sc.entities.register { name = 'tracked', base = 'pig', tracking = {range = 99, frequency = 7, velocity = true},\n"
    "  collidable = false, on_fall = function(e, f) return 0 end }\n"
    "LUAEV_DIM = sc.dimensions.register { name = 'skyland', generator = 'flat', moon_phase = 3, celestial_angle = 0.25,\n"
    "  sky_color = function(f) return 1, 0, 0 end, sky_renderer = function(d) end }\n"
    "if sc.dimensions.id('skyland') ~= LUAEV_DIM then error('sc.dimensions.id') end\n";


/* [luagui] "luagui": the screens' button list and ActionPerformedEvent, RenderWorldLastEvent, InitMapGenEvent with a
 * replacement, ForceChunkEvent / UnforceChunkEvent, the screenshot's image, RenderGameOverlayEvent.Text / .Chat /
 * .BossInfo, a client command in Tab completion, PotentialSpawns' identity of a handler's own entry, a dimension's
 * celestial angle and moon phase asked as the world asks, and pairs() over the shared proxies. What a handler saw is
 * reported through the probe: gui_key_pre with key 199 is cancelled when ORDER is the screen name it is given. */
static const char *LUAGUI_LUA =
    "ORDER = ''\n"
    "local n = 0\n"
    "for k, v in pairs(sc) do n = n + 1 end\n"
    "if n < 10 then error('pairs(sc) lists ' .. n .. ' names') end\n"
    "local reg = false\n"
    "for k, v in pairs(sc.blocks) do if k == 'register' and type(v) == 'function' then reg = true end end\n"
    "if not reg then error('pairs(sc.blocks) does not list register') end\n"
    "sc.on('gui_key_pre', function(e)\n"
    "  if e.key == 199 then e.cancelled = (ORDER == e.screen) elseif e.key == 198 then ORDER = ''\n"
    "  elseif e.key == 197 then ORDER = ORDER .. e.screen end end)\n"
    "sc.on('gui_init_pre', function(e)\n"
    "  if e.screen == 'lg_cancel' then e.cancelled = true end\n"
    "  if e.screen == 'lgvc' then ORDER = ORDER .. 'C' .. #e.buttons; e.cancelled = true end\n"
    "  if e.screen == 'lgv' then ORDER = ORDER .. 'P' .. #e.buttons end\n"
    "  if e.screen == 'lg' then ORDER = ORDER .. 'I' .. #e.buttons\n"
    "    e.buttons[#e.buttons + 1] = {id = 9, x = 10, y = 10, width = 50, height = 20, label = 'Gone'} end end)\n"
    "sc.on('gui_init_post', function(e)\n"
    "  if e.screen == 'lgvc' then ORDER = ORDER .. 'D' .. #e.buttons end\n"
    "  if e.screen == 'lgv' then\n"
    "    ORDER = ORDER .. 'Q' .. #e.buttons .. e.buttons[1].label .. (e.buttons[1].vanilla and 'v' or 'm')\n"
    "    e.buttons[1].x = 5; e.buttons[2].label = 'Uno'; table.remove(e.buttons, 3)\n"
    "    table.insert(e.buttons, {id = 50, x = 200, y = 10, width = 20, height = 20, label = 'M'})\n"
    "    table.insert(e.buttons, {id = 51, x = 200, y = 40, width = 20, height = 20, label = 'N'}) end\n"
    "  if e.screen == 'lgo' then\n"
    "    table.insert(e.buttons, {id = 70, x = 10, y = 10, width = 20, height = 20, label = 'M70'})\n"
    "    table.insert(e.buttons, {id = 71, x = 10, y = 10, width = 20, height = 20, label = 'M71'}) end\n"
    "  if e.screen == 'lgq' then\n"
    "    table.insert(e.buttons, {id = 72, x = 10, y = 10, width = 20, height = 20, label = 'M72'}) end\n"
    "  if e.screen == 'lgb' then\n"
    "    ORDER = ORDER .. 'B' .. #e.buttons .. e.buttons[1].id .. e.buttons[2].id\n"
    "    table.insert(e.buttons, {id = 60, x = 300, y = 10, width = 20, height = 20, label = 'M60'}) end\n"
    "  if e.screen == 'lgr' then\n"
    "    ORDER = ORDER .. 'R' .. #e.buttons .. e.buttons[2].label .. (e.buttons[2].vanilla and 'v' or 'm')\n"
    "    e.buttons[2].x = 5; table.remove(e.buttons, 4)\n"
    "    table.insert(e.buttons, {id = 1, x = 200, y = 10, width = 20, height = 20, label = 'M1'}) end\n"
    "  if e.screen == 'lg' then ORDER = ORDER .. 'J' .. #e.buttons\n"
    "    table.insert(e.buttons, {id = 7, x = 10, y = 10, width = 50, height = 20, label = 'Hi'})\n"
    "    table.insert(e.buttons, {id = 8, x = 100, y = 10, label = 'No'}) end end)\n"
    "sc.on('gui_action_pre', function(e)\n"
    "  ORDER = ORDER .. 'a' .. e.button.id .. (e.screen == 'lgv' and (e.button.vanilla and 'v' or 'm') or '')\n"
    "  if e.screen == 'lgq' then ORDER = ORDER .. 'q' .. #e.buttons end\n"
    "  if e.button.id == 8 or (e.screen == 'lgv' and e.button.id == 1) then e.cancelled = true end\n"
    "  if e.button.id == 0 then e.button.label = 'Pressed0' end\n"
    "  if e.button.id == 7 then e.button.label = 'Pressed' end\n"
    "  if e.screen == 'lgr' and (e.button.id == 0 or e.button.id == 5) then e.button = e.buttons[#e.buttons] end\n"
    "  if e.screen == 'lgv' and e.button.id == 51 then e.button = e.buttons[2] end\n"
    "  if e.screen == 'lgb' then ORDER = ORDER .. '/' .. #e.buttons\n"
    "    if e.button.id == 60 then\n"
    "      for _, b in ipairs(e.buttons) do if b.id == 101 then b.x = 250; b.y = 100 end end\n"
    "      e.button = e.buttons[2] end end end)\n"
    "sc.on('gui_action_post', function(e)\n"
    "  ORDER = ORDER .. 'p' .. (e.button and e.button.id or '-') .. (e.buttons[1] and e.buttons[1].label or '') end)\n"
    "sc.on('render_world_last', function(e)\n"
    "  if e.partial == 0.25 and type(e.context) == 'table' and e.draw == nil then ORDER = ORDER .. 'w' end end)\n"
    "sc.on('init_map_gen', function(e)\n"
    "  ORDER = ORDER .. e.kind:sub(1, 1)\n"
    "  if e.kind == 'ravine' then e.new_gen = {generate = function(chunk, ctx) end} end end)\n"
    "sc.on('force_chunk', function(e) ORDER = ORDER .. 'F' .. e.chunk_x .. e.chunk_z .. e.ticket.mod end)\n"
    "sc.on('unforce_chunk', function(e) ORDER = ORDER .. 'U' .. e.dimension end)\n"
    "sc.on('screenshot', function(e)\n"
    "  if not e.image then return end\n"
    "  ORDER = ORDER .. 'S' .. e.image.width .. string.format('%x', e.image:get(0, 0))\n"
    "  e.image:set(1, 1, 0x00FF00)\n"
    "  if pcall(e.image.get, e.image, 5, 5) then ORDER = ORDER .. '!' end end)\n"
    "sc.on('render_overlay_pre', function(e)\n"
    "  if e.element == 'text' then table.insert(e.left, 'luagui'); e.right[1] = false\n"
    "  elseif e.element == 'chat' then e.pos_y = e.pos_y - 10; e.pos_x = 3\n"
    "  elseif e.element == 'bossinfo' then\n"
    "    e.increment = 30\n"
    "    if e.boss_info.name == 'hidden' then e.cancelled = true end\n"
    "    ORDER = ORDER .. 'B' .. e.boss_info.color .. e.y end end)\n"
    "sc.commands.register { name = 'luaguic', client = true, run = function() end,\n"
    "  complete = function(ctx) return {'one', 'two', 'other'} end }\n"
    "local MINE = {type = 'minecraft:sheep', weight = 3, min = 1, max = 1}\n"
    "sc.on('potential_spawns', function(e)\n"
    "  if e.x ~= 777 then return end\n"
    "  table.insert(e.list, MINE)\n"
    "  table.insert(e.list, {type = 'minecraft:pig', weight = 3, min = 1, max = 1}) end)\n"
    "LG_DIM = sc.dimensions.register { name = 'clock', generator = 'flat',\n"
    "  celestial_angle = function(t, p) return (t + p) / 1000 end, moon_phase = function(t) return t / 100 end }\n";

/* "alpha" registers a block and an item, and checks the sandbox from inside Lua: an error here fails the mod, and
 * the test then sees it in the failed list rather than the loaded one. */
static const char *ALPHA_LUA =
    "if io ~= nil then error('io is reachable') end\n"
    "if package ~= nil then error('package is reachable') end\n"
    "if require ~= nil then error('require is reachable') end\n"
    "if dofile ~= nil then error('dofile is reachable') end\n"
    "if loadfile ~= nil then error('loadfile is reachable') end\n"
    "if debug ~= nil then error('debug is reachable') end\n"
    "if os.execute ~= nil then error('os.execute is reachable') end\n"
    "if os.remove ~= nil then error('os.remove is reachable') end\n"
    "if os.time == nil then error('os.time was removed, which it should not be') end\n"
    "if pcall(function() return require('ffi') end) then error('the ffi is reachable') end\n"
    "if MODID ~= 'alpha' then error('MODID is ' .. tostring(MODID)) end\n"
    "ALPHA_PRIVATE = 42\n"
    "sc.creative.tab { name = 'alpha', display_name = 'Alpha Tab', icon = 'alpha:test_block' }\n"
    "sc.blocks.register {\n"
    "  name = 'test_block', display_name = 'Test Block', texture = 'test_block',\n"
    "  hardness = 2.5, resistance = 12.0, light = 7, sound = 'metal', material = 'iron',\n"
    "}\n"
    /* the three creative cases: the mod's own tab by default (test_block above, which names no tab), a vanilla
       tab by name, and "none" - Forge's own default, which keeps an item out of creative altogether */
    "sc.items.register { name = 'test_item', display_name = 'Test Item', max_stack = 16,\n"
    "                    creative_tab = 'tools' }\n"
    "sc.items.register { name = 'hidden_item', display_name = 'Hidden Item', creative_tab = 'none' }\n"
    "sc.on('block_break', function(e) if e.block == 'minecraft:bedrock' then e.cancelled = true end end,\n"
    "      { priority = 'highest' })\n"
    "sc.on('chat', function(e) e.message = e.message .. ' (alpha)' end)\n"
    "sc.on('ready', function() READY_RAN = true end)\n";

/* "gamma" uses the three registries added after blocks and items: an entity, a dimension and a screen. It also
 * proves the two rules that are easy to get wrong - that a dimension with no id is given one rather than being
 * refused as "that is the overworld", and that the id it was given is what the call returns. */
static const char *GAMMA_LUA =
    "sc.entities.register {\n"
    "  name = 'test_golem', display_name = 'Test Golem', base = 'villager_golem',\n"
    "  model = 'villager_golem', category = 'creature',\n"
    "  width = 1.4, height = 2.7, health = 60, speed = 0.28, attack_damage = 9,\n"
    "}\n"
    "GAMMA_DIM = sc.dimensions.register {\n"
    "  name = 'test_flats', display_name = 'Test Flats', generator = 'flat',\n"
    "  flat_preset = '3;minecraft:bedrock,2*minecraft:stone;2', sky_color = 0xB87333,\n"
    "}\n"
    "if GAMMA_DIM == 0 then error('a dimension with no id was given the overworld') end\n"
    "sc.gui.register { name = 'test_screen', title = 'Test Screen', rows = 3,\n"
    "                  on_click = function() end }\n"
    /* registration is preInit only, exactly as the block and item registries are */
    "sc.on('ready', function()\n"
    "  local ok = pcall(function() sc.entities.register { name = 'too_late', base = 'pig' } end)\n"
    "  if ok then error('an entity was registered after loading') end\n"
    "end)\n";

/* "delta" uses the rest of the API: recipes over the ore dictionary, smelting, configuration, commands, the
 * scheduler, and two events whose listeners change what happens (the hurt amount, a vetoed command). */
static const char *DELTA_LUA =
    "sc.oredict.register('ingotTest', 'alpha:test_item')\n"
    "sc.recipes.shaped { result = 'minecraft:diamond', count = 2, pattern = {'II', 'S '},\n"
    "                    key = { I = 'ore:ingotTest', S = 'minecraft:stick' } }\n"
    "sc.recipes.shapeless { result = 'minecraft:emerald',\n"
    "                       ingredients = {'alpha:test_item', 'minecraft:stick', 'minecraft:stick'} }\n"
    "sc.recipes.smelting { input = 'alpha:test_item', output = 'minecraft:nether_star', count = 3, xp = 0.5 }\n"
    "if pcall(function() sc.recipes.shaped { result = 'minecraft:stone', pattern = {'AB'},\n"
    "                                        key = { A = 'minecraft:stick' } } end) then\n"
    "  error('a pattern letter without a key was accepted')\n"
    "end\n"
    "local ores = sc.oredict.get('ingotTest')\n"
    "if #ores ~= 1 or ores[1] ~= 'alpha:test_item' then error('sc.oredict.get') end\n"
    "if sc.oredict.names('alpha:test_item')[1] ~= 'ingotTest' then error('sc.oredict.names') end\n"
    "if sc.config.get('answer', 42) ~= 42 then error('sc.config.get default') end\n"
    "sc.config.set('greeting', 'hi')\n"
    "sc.config.save()\n"
    "FIRED = 0\n"
    "sc.commands.register { name = 'delta', usage = '/delta', run = function(ctx)\n"
    "  if ctx.args[1] == 'state' then return 'fired=' .. FIRED end\n"
    "  if ctx.args[1] == 'fail' then return false end\n"
    "  ctx.reply('hello ' .. ctx.sender)\n"
    "end }\n"
    "sc.commands.register { name = 'delta_op', permission = 3, run = function(ctx) return 'op' end }\n"
    "sc.schedule(3, function() FIRED = FIRED + 1 end)\n"
    "sc.on('entity_hurt', function(e) if e.damage_type == 'magic' then e.amount = e.amount * 2 end end)\n"
    "sc.on('command', function(e) if e.command:find('^forbidden') then e.cancelled = true end end)\n"
    /* Forge's bus both ways: a later listener that takes cancelled events may un-cancel one, and a chat message is
       one object that each listener sees as the ones before it left it */
    "sc.on('command', function(e) if e.command:find('^forbidden but') then e.cancelled = false end end,\n"
    "      { priority = 'low', receive_cancelled = true })\n"
    "sc.on('chat', function(e) e.message = e.message .. ' (delta)' end, { priority = 'low' })\n"
    "if pcall(function() sc.worldgen.ore { block = 'alpha:test_block', min_y = 50, max_y = 10 } end) then\n"
    "  error('an empty ore range was accepted')\n"
    "end\n"
    "sc.worldgen.ore { block = 'alpha:test_block', min_y = 5, max_y = 40, veins = 4, size = 6 }\n";

/* "beta" depends on alpha and must load after it; it also proves one mod cannot see another's globals. */
static const char *BETA_LUA =
    "if ALPHA_PRIVATE ~= nil then error(\"alpha's globals are visible\") end\n"
    "if sc == nil then error('sc is not visible') end\n"
    "BETA_LOADED = true\n";

/* "badtab" names a creative tab that does not exist: an unknown tab has to fail the mod at its own line rather
 * than leave an item that quietly appears nowhere. */
static const char *BADTAB_LUA =
    "sc.items.register { name = 'lost', creative_tab = 'nosuchtab' }\n";

/* "broken" raises while loading. It must be reported, and it must not stop the others. */
static const char *BROKEN_LUA = "local t = nil\nreturn t.field\n";

/* "thrower" loads cleanly and then raises inside a handler: the error boundary must disable it and leave the rest
 * of the bus working. */
static const char *THROWER_LUA =
    "sc.on('tick', function(e) error('boom') end, { priority = 'lowest' })\n";

/* "epsilon" is the parity API: a block with properties and behaviour, a tile entity type, a key binding, a
 * channel, a chunk generator, a capability and a model - and a coremod (core.lua) that rewrites its init.lua. */
static const char *EPSILON_CORE =
    "sc.coremod_mark = 'core'\n"   /* [luaevents] a coremod may replace sc.* for every mod (ch. 19) */
    "sc.core.transform(function(modid, file, src)\n"
    "  if modid ~= 'epsilon' then return src end\n"
    "  return (src:gsub('PATCHED = false', 'PATCHED = true'))\n"
    "end)\n";

static const char *EPSILON_LUA =
    "PATCHED = false\n"
    "if pcall(function() sc.core.transform(function(m, f, s) return s end) end) then\n"
    "  error('sc.core was open to an ordinary entry point')\n"
    "end\n"
    "sc.blocks.register {\n"
    "  name = 'lamp', texture = 'lamp', creative_tab = 'none',\n"
    "  properties = { facing = 'horizontal', lit = 'bool' },\n"
    "  default = { facing = 'east', lit = false },\n"
    "  textures = { ['lit=true'] = 'lamp_on' },\n"
    "  on_place = function(ctx) return { facing = 'west' } end,\n"
    "  on_activate = function(ctx) return true end,\n"
    "  power = 7,\n"
    "}\n"
    "if pcall(function() sc.blocks.register { name = 'toomany', properties = { a = 5, b = 4 } } end) then\n"
    "  error('a block with 20 states was accepted')\n"
    "end\n"
    "if pcall(function() sc.blocks.register { name = 'baddefault', properties = { lit = 'bool' }, default = { lit = 'maybe' } } end) then\n"
    "  error('a default naming a value the property lacks was accepted')\n"
    "end\n"
    "sc.tiles.register { id = 'box', blocks = { 'epsilon:lamp' }, tick = function(t) end }\n"
    "KEY = sc.keys.register { name = 'key.epsilon.test', category = 'key.categories.epsilon', key = 'J' }\n"
    "CH = sc.net.channel('eps_ch')\n"
    "CH:on(function(msg) end)\n"
    "sc.worldgen.generator('slab', { generate = function(chunk)\n"
    "  chunk:fill(0, 0, 0, 15, 3, 15, 'minecraft:stone')\n"
    "  chunk:set(1, 4, 2, 'epsilon:lamp', { lit = true, facing = 'north' })\n"
    "  chunk:set(2, 4, 2, 'minecraft:stone@3')\n"
    "  chunk:set(3, 4, 2, { 'epsilon:lamp', { lit = true, facing = 'north' } })\n"
    "  chunk:set(4, 4, 2, 'minecraft:stone', { nope = 1 })\n"
    "  chunk:biome(0, 0, 2)\n"
    "end })\n"
    "sc.capabilities.register { name = 'mana', default = { points = 5, nested = { a = 1 } } }\n"
    "local cube = sc.models.cube { from = {0, 0, 0}, to = {16, 8, 16}, texture = 'blocks/epsilon/lamp' }\n"
    "CUBE_QUADS = #cube\n"
    "CUBE_UP_Y = cube[2].vertices[2]\n"
    "sc.commands.register { name = 'eps', run = function(ctx)\n"
    "  local what = ctx.args[1]\n"
    "  if what == 'core' then return tostring(PATCHED) end\n"
    "  if what == 'key' then return tostring(KEY:code()) end\n"
    "  if what == 'cube' then return CUBE_QUADS .. ' ' .. CUBE_UP_Y end\n"
    "  if what == 'mana' then\n"
    "    local a = sc.capabilities.get('epsilon:mana', 'world', 0)\n"
    "    a.points = a.points + 1\n"
    "    a.nested.a = a.nested.a + 10\n"
    "    local b = sc.capabilities.get('epsilon:mana', 'world', 1)\n"
    "    return a.points .. ' ' .. b.points .. ' ' .. b.nested.a .. ' ' .. tostring(sc.capabilities.has('epsilon:mana', 'world', 2))\n"
    "  end\n"
    "  return false\n"
    "end }\n";

/* "rfour" (r4): the Forge hooks a Lua mod reaches through the bus since the Forge layer got them - ChunkDataEvent.Load and
 * Save (a counter written into the chunk's compound and read back), RegistryEvent.MissingMappings (a remap, an ignore,
 * and getMappings against getAllMappings), BabyEntitySpawnEvent's child (replaced by an id) and Item.getEntityLifespan
 * (a number and a function) */
static const char *RFOUR_LUA =
    "sc.items.register { name = 'short_lived', entity_lifespan = 1234, creative_tab = 'none' }\n"
    "sc.items.register { name = 'counted', creative_tab = 'none', entity_lifespan = function(e)\n"
    "  return 100 + e.stack.count * 10 + e.dimension end }\n"
    "sc.items.register { name = 'new_item', creative_tab = 'none' }\n"
    "LOADED = 'none'\n"
    "sc.on('chunk_data_save', function(e)\n"
    "  local t = e.data.rfour or { saves = 0 }\n"
    "  t.saves = t.saves + 1\n"
    "  t.where = e.chunk_x .. ',' .. e.chunk_z\n"
    "  e.data.rfour = t\n"
    "  e.data.rfour_gone = nil\n"
    "end)\n"
    "sc.on('chunk_data_load', function(e)\n"
    "  local t = e.data.rfour\n"
    "  local level = e.data.Level\n"
    "  LOADED = (t and (t.saves .. '@' .. t.where) or 'nothing') .. (level and (' x=' .. level.xPos) or '')\n"
    "end)\n"
    "MISSING = ''\n"
    "sc.on('missing_mappings', function(e)\n"
    "  MISSING = MISSING .. e.registry .. ':' .. #e.all_mappings .. '/' .. #e.mappings .. ';'\n"
    "  for _, m in ipairs(e.mappings) do\n"
    "    if m.name == 'rfour:old_item' then m.action = 'remap'; m.target = 'rfour:new_item' end\n"
    "    if m.name == 'rfour:old_potion' then m.action = 'ignore' end\n"
    "  end\n"
    "end)\n"
    "BABY = ''\n"
    "sc.on('baby_spawn', function(e)\n"
    "  BABY = (e.child and e.child.id or -1) .. '<' .. (e.mate and e.mate.id or -1)\n"
    "  if e.child and e.child.id == 901 then e.child = 902\n"
    "  elseif e.child and e.child.id == 903 then e.child = nil end\n"
    "end)\n"
    "sc.commands.register { name = 'rfour', run = function(ctx) return LOADED .. '|' .. MISSING .. '|' .. BABY end }\n";

/* "zeta" is the rest of Forge's surface for Lua: items of Forge's kinds (ItemPickaxe, ItemSword, ItemArmor, ItemFood,
 * a damageable plain item with a repair material) */
static const char *ZETA_LUA =
    "sc.items.register { name = 'pick', creative_tab = 'none', tool = { type = 'pickaxe', level = 3, efficiency = 9, damage = 4 },\n"
    "                    durability = 777, repair = 'minecraft:diamond' }\n"
    "sc.items.register { name = 'blade', creative_tab = 'none', tool = { type = 'sword', damage = 5 }, on_use = function(e) return false end }\n"
    "sc.items.register { name = 'cap', creative_tab = 'none', armor = { slot = 'head', points = 4, toughness = 1.5, texture = 'zinc' } }\n"
    "sc.items.register { name = 'pie', creative_tab = 'none', food = { hunger = 7, saturation = 0.6, always_edible = true, ticks = 16 } }\n"
    "sc.items.register { name = 'charm', creative_tab = 'none', durability = 50, enchantability = 22 }\n"
    "if pcall(function() sc.items.register { name = 'both', tool = { type = 'axe' }, food = {} } end) then\n"
    "  error('an item of two kinds was accepted')\n"
    "end\n"
    "if pcall(function() sc.items.register { name = 'badslot', armor = { slot = 'tail' } } end) then\n"
    "  error('an armour slot that does not exist was accepted')\n"
    "end\n"
    "sc.on('living_fall', function(e) e.distance = e.distance * 2; e.multiplier = 0.5 end)\n"
    "sc.on('living_drops', function(e)\n"
    "  if e.drops[1] and e.drops[1].item == 'minecraft:dirt' then table.remove(e.drops, 1) end\n"
    "  table.insert(e.drops, { item = 'minecraft:diamond', count = 2 })\n"
    "end)\n"
    "sc.on('harvest_drops', function(e) e.chance = 0.5; e.drops = { { item = 'minecraft:emerald', count = 3 } } end)\n"
    "sc.on('crop_grow_pre', function(e) e.result = 'deny' end)\n"
    "sc.on('check_spawn', function(e) if e.entity_type == 'minecraft:creeper' then e.result = 'allow' end end)\n"
    "sc.on('player_sleep', function(e) e.result = 'not_safe' end)\n"
    "sc.on('ender_teleport', function(e) e.target_y = e.target_y + 10; e.damage = 0 end)\n"
    "sc.on('living_heal', function(e) if e.amount > 100 then e.cancelled = true end end)\n"
    "sc.on('note_play', function(e) e.note = 24; e.instrument = 3 end)\n"
    "sc.on('equipment_change', function(e) LAST_EQUIP = e.slot .. '=' .. (e.to and e.to.item or '') end)\n"
    "sc.on('living_knockback', function(e) e.strength = 0; e.ratio_x = 1 end)\n"
    "sc.on('block_click', function(e) e.deny_item = true end)\n"
    "sc.on('item_expire', function(e) e.extra_life = 100; e.cancelled = true end)\n"
    "sc.on('potion_applicable', function(e) if e.effect == 'minecraft:poison' then e.result = 'deny' end end)\n"
    "sc.on('potion_remove', function(e) if e.effect == 'minecraft:speed' and e.amplifier == 2 then e.cancelled = true end end)\n"
    "sc.commands.register { name = 'zeta', run = function(ctx) return tostring(LAST_EQUIP) end }\n"
    /* a mob with a subclass's own onLivingUpdate, processInteract, attackEntityFrom and getLootTable */
    "sc.entities.register { name = 'imp', base = 'zombie', loot_table = 'entities/imp',\n"
    "  on_tick = function(e) IMP_TICKS = (IMP_TICKS or 0) + 1 end,\n"
    "  on_interact = function(e, player, hand) IMP_HAND = hand; return true end,\n"
    "  on_hurt = function(e, src, amount) if src.damage_type == 'fall' then return false end end }\n"
    "if pcall(function() sc.entities.register { name = 'badimp', on_tick = 5 } end) then\n"
    "  error('an on_tick that is not a function was accepted')\n"
    "end\n"
    "sc.commands.register { name = 'imp', run = function(ctx) return tostring(IMP_TICKS) .. ',' .. tostring(IMP_HAND) end }\n";

/* "luaent" reaches a block's shape and its states past the metadata, a comparator, and capabilities on item stacks
 * [luaent]: a pipe whose boxes follow its (unstored) connections, a block of 32 states over 8 metadata values, a door-
 * like block with its own getMetaFromState / getStateFromMeta, and a stack capability that is synced and one that is
 * not. "luaent_bad" asks for 32 states with nothing to say which are stored, which is refused. */
static const char *LUAENT_LUA =
    "sc.blocks.register {\n"
    "  name = 'pipe', opaque = false, creative_tab = 'none',\n"
    "  properties = { north = 'bool', south = 'bool', powered = 'bool' },\n"
    "  actual = { 'north', 'south' },\n"
    "  bounding_box = function(s)\n"
    "    local b = { 0.25, 0.25, 0.25, 0.75, 0.75, 0.75 }\n"
    "    if s.north == 'true' then b[3] = 0 end\n"
    "    if s.south == 'true' then b[6] = 1 end\n"
    "    return b\n"
    "  end,\n"
    "  collision_boxes = function(s)\n"
    "    local l = { { 0.25, 0.25, 0.25, 0.75, 0.75, 0.75 } }\n"
    "    if s.north == 'true' then l[#l + 1] = { 0.25, 0.25, 0, 0.75, 0.75, 0.25 } end\n"
    "    return l\n"
    "  end,\n"
    "  face_shape = { default = 'undefined', up = 'center_small' },\n"
    "  light_opacity = 3,\n"
    "  comparator = 7,\n"
    "  actual_state = function(ctx) return { north = true, south = ctx.y > 64 } end,\n"
    "}\n"
    "sc.blocks.register { name = 'wide', creative_tab = 'none', properties = { a = 'bool', b = 'bool', c = 'bool', d = 'bool', e = 'bool' },\n"
    "                     actual = { 'd', 'e' } }\n"
    "local F = { north = 0, south = 1, west = 2, east = 3 }\n"
    "local N = { 'north', 'south', 'west', 'east' }\n"
    "sc.blocks.register {\n"
    "  name = 'mapped', creative_tab = 'none', properties = { facing = 'horizontal', half = { 'lower', 'upper' }, open = 'bool', hinge = { 'left', 'right' } },\n"
    "  to_meta = function(s) return F[s.facing] + (s.half == 'upper' and 4 or 0) + (s.open == 'true' and 8 or 0) end,\n"
    "  from_meta = function(m) return { facing = N[m % 4 + 1], half = (m >= 4 and m < 8 or m >= 12) and 'upper' or 'lower',\n"
    "                                   open = m >= 8 } end,\n"
    "}\n"
    "sc.items.register { name = 'battery', creative_tab = 'none' }\n"
    "sc.capabilities.register { name = 'charge', items = { 'battery' }, default = { stored = 0 }, sync = true }\n"
    "sc.capabilities.register { name = 'secret', items = { 'battery' }, default = { k = 1 } }\n";
static const char *LUAENT_BAD_LUA =
    "sc.blocks.register { name = 'too_many', properties = { a = 'bool', b = 'bool', c = 'bool', d = 'bool', e = 'bool' } }\n";

static void build_tree(void) {
    dir_create_all(DIR_ROOT "/mods");
    write_mod("alpha", "{\"id\":\"alpha\",\"name\":\"Alpha\",\"version\":\"1.2.3\"}", ALPHA_LUA);
    write_mod("beta", "{\"id\":\"beta\",\"version\":\"0.1\",\"dependencies\":[\"alpha\",\"absent?\"]}", BETA_LUA);
    write_mod("gamma", "{\"id\":\"gamma\",\"version\":\"1\"}", GAMMA_LUA);
    write_mod("delta", "{\"id\":\"delta\",\"version\":\"1\",\"dependencies\":[\"alpha\"]}", DELTA_LUA);
    write_mod("broken", "{\"id\":\"broken\",\"version\":\"1\"}", BROKEN_LUA);
    write_mod("badtab", "{\"id\":\"badtab\",\"version\":\"1\"}", BADTAB_LUA);
    write_mod("thrower", "{\"id\":\"thrower\",\"version\":\"1\"}", THROWER_LUA);
    write_mod("epsilon", "{\"id\":\"epsilon\",\"version\":\"1\",\"coremod\":\"core.lua\"}", EPSILON_LUA);
    write_file(DIR_ROOT "/mods/epsilon/core.lua", EPSILON_CORE);
    write_mod("zeta", "{\"id\":\"zeta\",\"version\":\"1\"}", ZETA_LUA);
    write_mod("rfour", "{\"id\":\"rfour\",\"version\":\"1\"}", RFOUR_LUA);
    /* [luaevents] with JSON recipes in its assets (assets/<modid>/recipes: a Lua mod's own namespace) */
    write_mod("luaev", "{\"id\":\"luaev\",\"version\":\"1\"}", LUAEV_LUA);
    write_mod("luagui", "{\"id\":\"luagui\",\"version\":\"1\"}", LUAGUI_LUA);   /* [luagui] */
    dir_create_all(DIR_ROOT "/mods/luaev/assets/recipes/sub");
    write_file(DIR_ROOT "/mods/luaev/assets/recipes/_constants.json",
               "[{\"name\": \"GRAVELLY\", \"ingredient\": [{\"item\": \"minecraft:gravel\"}, {\"item\": \"minecraft:sand\", \"data\": 0}]}]");
    write_file(DIR_ROOT "/mods/luaev/assets/recipes/flint_shaped.json",
               "{\"type\": \"forge:ore_shaped\", \"conditions\": [{\"type\": \"forge:mod_loaded\", \"modid\": \"alpha\"}],"
               " \"pattern\": [\"GG\", \"G \"], \"key\": {\"G\": {\"item\": \"#GRAVELLY\"}},"
               " \"result\": {\"item\": \"minecraft:flint\", \"count\": 3, \"nbt\": \"{display:{Name:\\\"Shard\\\"}}\"}}");
    write_file(DIR_ROOT "/mods/luaev/assets/recipes/never.json",
               "{\"type\": \"minecraft:crafting_shapeless\", \"conditions\": [{\"type\": \"forge:mod_loaded\", \"modid\": \"nosuchmod\"}],"
               " \"ingredients\": [{\"item\": \"minecraft:dirt\"}], \"result\": {\"item\": \"minecraft:diamond\"}}");
    write_file(DIR_ROOT "/mods/luaev/assets/recipes/sub/own.json",
               "{\"type\": \"luaev:pair\", \"conditions\": [{\"type\": \"says\", \"value\": \"yes\"}],"
               " \"out\": \"minecraft:slime_ball\", \"inputs\": [\"minecraft:clay_ball\", \"minecraft:dirt\"]}");
    write_file(DIR_ROOT "/mods/luaev/assets/recipes/bad.json", "{\"type\": \"minecraft:crafting_shaped\", \"pattern\": 5}");
    write_mod("luaent", "{\"id\":\"luaent\",\"version\":\"2.1\",\"acceptable_remote_versions\":\"[2.0,3.0)\"}", LUAENT_LUA);
    write_mod("luaent_bad", "{\"id\":\"luaent_bad\",\"version\":\"1\"}", LUAENT_BAD_LUA);
    /* a required dependency that is not installed */
    write_mod("orphan", "{\"id\":\"orphan\",\"version\":\"1\",\"dependencies\":[\"nosuchmod\"]}", "\n");
    /* a two-mod cycle */
    write_mod("ring_a", "{\"id\":\"ring_a\",\"version\":\"1\",\"dependencies\":[\"ring_b\"]}", "\n");
    write_mod("ring_b", "{\"id\":\"ring_b\",\"version\":\"1\",\"dependencies\":[\"ring_a\"]}", "\n");
    /* no manifest at all */
    dir_create_all(DIR_ROOT "/mods/nomanifest");
    write_file(DIR_ROOT "/mods/nomanifest/init.lua", "\n");
    /* a manifest that is not usable */
    write_mod("badid", "{\"id\":\"Bad Id!\",\"version\":\"1\"}", "\n");
    /* a manifest naming an entry point that is not there */
    write_mod("noentry", "{\"id\":\"noentry\",\"version\":\"1\",\"entry\":\"absent.lua\"}", NULL);
}

/* ------------------------------------------------------------------ the bus, from C */

static char g_order[64];
static void note(char c) {
    size_t n = strlen(g_order);
    if (n + 1 < sizeof g_order) { g_order[n] = c; g_order[n + 1] = 0; }
}
static void l_high(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; note('H'); }
static void l_normal(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; note('N'); }
static void l_low(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; note('L'); }
static void l_cancel(void *ctx, ModEvent *ev) { (void)ctx; note('C'); ev->cancelled = 1; }
static void l_after(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; note('A'); }
static void l_after_cancelled(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; note('c'); }
static void l_chat_line(void *ctx, ModEvent *ev) {
    char buf[128];
    (void)ctx;
    snprintf(buf, sizeof buf, "{\"text\":\"[%s] %s\"}", ev->s0, ev->s1);
    free(ev->component);
    ev->component = xstrdup(buf);
}

static int loaded(const char *id) {
    for (int i = 0; i < mods_count(); i++) if (!strcmp(mods_id_at(i), id)) return 1;
    return 0;
}
static int load_index(const char *id) {
    for (int i = 0; i < mods_count(); i++) if (!strcmp(mods_id_at(i), id)) return i;
    return -1;
}
static const char *failed_reason(const char *id) {
    for (int i = 0; i < mods_failed_count(); i++) {
        const char *why = NULL;
        const char *got = mods_failed_at(i, &why);
        if (got && !strcmp(got, id)) return why ? why : "";
    }
    return NULL;
}

/* ------------------------------------------------------------------ [luaevents] */

/* the probe: luaev's gui_key_pre handler cancels key 99 when its ORDER is the screen name it is given */
static int probe_set(const char *expect) { return mods_event_gui_screen(expect, GSE_KEY, 99, 0, 0, 0.0f, 0, 0, 0); }

/* [forgegui] an engine screen with buttons of its own, as gui_menus.c's keep theirs */
typedef struct { ButtonList buttons; int inits, acted; } LgvData;
static void lgv_init(Screen *s, Game *g) {
    LgvData *d = s->data;
    (void)g;
    d->inits++;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, 10, 10, 50, 20, "Zero");
    bl_add(&d->buttons, 1, 10, 40, 50, 20, "One");
    bl_add(&d->buttons, 2, 10, 70, 50, 20, "Two");
}
static void lgv_act(Screen *s, Game *g, Button *b) {
    LgvData *d = s->data;
    (void)g;
    d->acted = 100 + b->id;
    char mark[16];   /* [forgegui3] actionPerformed's place among the events: "A<id>" in ORDER */
    snprintf(mark, sizeof mark, "A%d", b->id);
    mods_event_gui_screen(mark, GSE_KEY, 197, 0, 0, 0.0f, 0, 0, 0);
}
static void lgv_mouse(Screen *s, Game *g, int x, int y, int button) {
    LgvData *d = s->data;
    (void)g;
    bl_press(&d->buttons, x, y, button, lgv_act);
}
static const ScreenClass LGV_CLASS = {"lgv", lgv_init, NULL, NULL, NULL, lgv_mouse, NULL, NULL, NULL, NULL, 0, NULL};
static const ScreenClass LGVC_CLASS = {"lgvc", lgv_init, NULL, NULL, NULL, lgv_mouse, NULL, NULL, NULL, NULL, 0, NULL};

/* [forgegui4] a screen whose own buttons overlap, under the mods' two (luagui puts them there) */
static void lgo_init(Screen *s, Game *g) {
    LgvData *d = s->data;
    (void)g;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, 10, 10, 50, 20, "O0");
    bl_add(&d->buttons, 1, 10, 10, 50, 20, "O1");
    bl_add(&d->buttons, 2, 10, 40, 50, 20, "O2");
}
static const ScreenClass LGO_CLASS = {"lgo", lgo_init, NULL, NULL, NULL, lgv_mouse, NULL, NULL, NULL, NULL, 0, NULL};
/* ... and one whose mouseClicked returns before super.mouseClicked (as GuiChat's for a chat component it handled) */
static void lgo_consumed(Screen *s, Game *g, int x, int y, int button) { (void)s; (void)g; (void)x; (void)y; (void)button; screen_press_consumed(); }
static const ScreenClass LGOX_CLASS = {"lgo", lgo_init, NULL, NULL, NULL, lgo_consumed, NULL, NULL, NULL, NULL, 0, NULL};
/* [forgegui5] the same buttons, the first of which puts another screen up (lgq2): Forge's loop goes on over the old
 * screen's buttonList */
static const ScreenClass LGQ2_CLASS = {"lgq2", lgo_init, NULL, NULL, NULL, lgv_mouse, NULL, NULL, NULL, NULL, 0, NULL};
static void lgq_act(Screen *s, Game *g, Button *b) {
    if (b->id == 0) game_display_screen(g, screen_new(&LGQ2_CLASS, xcalloc(1, sizeof(LgvData))));
    lgv_act(s, g, b);
}
static void lgq_mouse(Screen *s, Game *g, int x, int y, int button) {
    LgvData *d = s->data;
    (void)g;
    bl_press(&d->buttons, x, y, button, lgq_act);
}
static const ScreenClass LGQ_CLASS = {"lgq", lgo_init, NULL, NULL, NULL, lgq_mouse, NULL, NULL, NULL, NULL, 0, NULL};

/* [forgegui2] a screen with a ButtonList and buttons kept elsewhere (as gui_options.c's sliders, a container's
 * recipe-book button): both in its buttonList, the ButtonList's first */
typedef struct { ButtonList bl; Button own[3]; int acted; char acted_label[32]; const Button *acted_on; } LgrData;
static void lgr_init(Screen *s, Game *g) {
    LgrData *d = s->data;
    (void)g;
    bl_clear(&d->bl);
    bl_add(&d->bl, 5, 10, 100, 50, 20, "Five");
    for (int i = 0; i < 3; i++) {
        char label[8];
        snprintf(label, sizeof label, "R%d", i);
        button_init(&d->own[i], i, 10, 10 + 30 * i, 50, 20, label);
        screen_button_ref(&d->own[i]);
    }
}
static void lgr_act(LgrData *d, const Button *b) {
    d->acted = 100 + b->id;
    d->acted_on = b;
    snprintf(d->acted_label, sizeof d->acted_label, "%s", b->label);
}
static void lgr_act_on(Screen *s, Game *g, Button *b) { (void)g; lgr_act(s->data, b); }
static void lgr_mouse(Screen *s, Game *g, int x, int y, int button) {
    LgrData *d = s->data;
    Button *own[3] = {&d->own[0], &d->own[1], &d->own[2]};
    (void)g;
    if (bl_press(&d->bl, x, y, button, lgr_act_on) == 2 || button != MOUSE_LEFT) return;
    screen_buttons_click(own, 3, x, y, lgr_act_on);   /* the ones kept elsewhere, then [forgegui3] the mods' */
}
static const ScreenClass LGR_CLASS = {"lgr", lgr_init, NULL, NULL, NULL, lgr_mouse, NULL, NULL, NULL, NULL, 0, NULL};

/* [forgegui3] GuiBeacon's buttons (gui_enchant.h BeaconView, as the local and the server's beacon screens keep them):
 * confirm and cancel from initGui, the power buttons from updateScreen, pressed through mouseClicked's loop */
typedef struct { BeaconView v; int r; } LgbData;
static void lgb_init(Screen *s, Game *g) { LgbData *d = s->data; (void)g; beacon_view_init(&d->v, 10, 20); }
static void lgb_tick(Screen *s, Game *g) { LgbData *d = s->data; (void)g; beacon_view_tick(&d->v, 1); }
static void lgb_mouse(Screen *s, Game *g, int x, int y, int button) {
    LgbData *d = s->data;
    (void)g;
    d->r = button == MOUSE_LEFT ? beacon_view_click(&d->v, x, y, 1, NULL) : -1;
}
static const ScreenClass LGB_CLASS = {"lgb", lgb_init, NULL, lgb_tick, NULL, lgb_mouse, NULL, NULL, NULL, NULL, 0, NULL};

/* [luagui] */
static int lg_probe(const char *expect) { return mods_event_gui_screen(expect, GSE_KEY, 199, 0, 0, 0.0f, 0, 0, 0); }
static void lg_reset(void) { mods_event_gui_screen("x", GSE_KEY, 198, 0, 0, 0.0f, 0, 0, 0); }

static void luagui_checks(void) {
    CHECK(loaded("luagui"), "luagui did not load: %s", failed_reason("luagui") ? failed_reason("luagui") : "no reason recorded");
    if (!loaded("luagui")) return;
    /* 1. InitGuiEvent as setWorldAndResolution posts it: Pre with the list as it stands (it may cancel initGui), then
     *    [forgegui] the list cleared - a button added in Pre goes with it - and Post; a press on each of Post's
     *    buttons: ActionPerformedEvent.Pre (cancelled for 8), the click, .Post; a screen closed has no buttons */
    lg_reset();
    CHECK(mods_event_gui_init("lg_cancel", 0, 320, 240) == 0, "gui_init_pre's cancel was not honoured");
    CHECK(mods_event_gui_init("lg", 0, 320, 240) == 1 && mods_event_gui_init("lg", 1, 320, 240) == 1, "gui_init");
    CHECK(lg_probe("I0J0"), "InitGuiEvent: Pre with an empty list, Post with it cleared (Pre's button gone)");
    {
        unsigned serial = 1;
        CHECK(mods_gui_buttons_press("lg", 15, 15, &serial) == 1 && serial == 0, "the press on the mod's button 7");
        mods_event_gui_action("lg", 1, &serial);
        CHECK(mods_gui_buttons_press("lg", 110, 15, &serial) == 0, "a cancelled Pre (button 8)");
        CHECK(mods_gui_buttons_press("lg", 400, 15, &serial) == -1, "a press on no button");
    }
    CHECK(lg_probe("I0J0a7p7Presseda8"), "ActionPerformedEvent: the presses on the mods' buttons");
    mods_event_gui_init("lg", 0, 320, 240);
    CHECK(lg_probe("I0J0a7p7Presseda8I2"), "InitGuiEvent.Pre again: not the list as it stood");
    mods_event_gui_screen("lg", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
    {
        unsigned serial;
        CHECK(mods_gui_buttons_press("lg", 15, 15, &serial) == -1, "a closed screen's button was pressed");
    }
    CHECK(lg_probe("I0J0a7p7Presseda8I2"), "a closed screen's buttons were pressed");

    /* 2. RenderWorldLastEvent outside a recording pass (no draw object), and its context */
    lg_reset();
    {
        ModEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MOD_EV_RENDER_WORLD_LAST;
        ev.f0 = 0.25f;
        mods_fire(&ev);
        CHECK(lg_probe("w"), "render_world_last");
    }

    /* 3. InitMapGenEvent: one per map generator, in ChunkGeneratorOverworld's order; the ravine replaced from the
     *    handler (the structures API) in that dimension only */
    lg_reset();
    {
        World *w = xcalloc(1, sizeof *w);
        w->dimension = 0;
        CHECK(g_mods_init_map_gen_hook != NULL, "no InitMapGenEvent hook");
        if (g_mods_init_map_gen_hook) g_mods_init_map_gen_hook(w, GEN_OVERWORLD);
        CHECK(lg_probe("csvmsrow"), "init_map_gen's types (cave, stronghold, village, mineshaft, scattered_feature, "
              "ravine, ocean_monument, woodland_mansion)");
        unsigned bits = g_gen_map_gens_hook ? g_gen_map_gens_hook(w, GEN_OVERWORLD) : 0;
        CHECK(bits & (1u << EVM_RAVINE), "the handler's new_gen did not replace the ravine (bits %x)", bits);
        w->dimension = 7;
        bits = g_gen_map_gens_hook ? g_gen_map_gens_hook(w, GEN_OVERWORLD) : 0;
        CHECK(!(bits & (1u << EVM_RAVINE)), "the ravine was replaced in another dimension too");
        lg_reset();
        if (g_mods_init_map_gen_hook) g_mods_init_map_gen_hook(w, GEN_HELL);
        CHECK(lg_probe("nn"), "init_map_gen for the Nether: nether_bridge, nether_cave");
        free(w);
    }

    /* 4. ForceChunkEvent / UnforceChunkEvent (a Forge mod's ticket: its mod and type) */
    lg_reset();
    mods_event_chunk_force(1, NULL, 0, 3, 4, "somemod", -2, 0);
    mods_event_chunk_force(0, NULL, -1, 3, 4, "somemod", -2, 0);
    CHECK(lg_probe("F34somemodU-1"), "force_chunk / unforce_chunk");

    /* 5. the screenshot's pixels: read, changed in place, out of bounds refused */
    lg_reset();
    {
        uint8_t px[2 * 2 * 4] = {0x12, 0x34, 0x56, 255, 0, 0, 0, 255, 0, 0, 0, 255, 9, 9, 9, 255};
        char *file = NULL, *msg = NULL;
        mods_event_screenshot_image("shot.png", px, 2, 2, &file, &msg);
        free(file); free(msg);
        CHECK(lg_probe("S2ff123456"), "screenshot: the image's width and pixel (0, 0)");
        CHECK(px[12] == 0 && px[13] == 255 && px[14] == 0 && px[15] == 255, "screenshot: set(1, 1) did not change the pixels");
    }

    /* 6. RenderGameOverlayEvent.Text's lists, Chat's corner, BossInfo per bar */
    lg_reset();
    {
        ModHudInfo h;
        memset(&h, 0, sizeof h);
        h.left = xcalloc(1, sizeof *h.left); h.left[0] = xstrdup("first"); h.nleft = 1;
        h.right = xcalloc(1, sizeof *h.right); h.right[0] = xstrdup("demo"); h.nright = 1;
        CHECK(mods_event_render_overlay_ex(HUD_EL_TEXT, 0, 0.5f, 320, 240, &h) == 1, "the Text event was cancelled");
        CHECK(h.nleft == 2 && h.left[1] && !strcmp(h.left[1], "luagui") && h.nright == 1 && !h.right[0],
              "the Text event's lists: %d left, %d right", h.nleft, h.nright);
        mods_hud_info_free(&h);
        memset(&h, 0, sizeof h);
        h.pos_y = 240 - 48;
        mods_event_render_overlay_ex(HUD_EL_CHAT, 0, 0.5f, 320, 240, &h);
        CHECK(h.pos_x == 3 && h.pos_y == 182, "Chat: the corner %d, %d", h.pos_x, h.pos_y);
        memset(&h, 0, sizeof h);
        h.boss_name = "hidden"; h.boss_color = 2; h.boss_y = 12; h.boss_increment = 19;
        CHECK(mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, 0.5f, 320, 240, &h) == 0 && h.boss_increment == 30,
              "BossInfo: not cancelled, or the increment %d", h.boss_increment);
        CHECK(lg_probe("Bred12"), "BossInfo: the bar's colour and y");
    }

    /* 6b. [forgegui] the Forge layer's BossInfo answer for a bar (Draw.bossAnswers, after its HUD pass) is the next
     *     frame's: a bar of that uuid starts cancelled with its increment; another bar does not; the frame's bars
     *     are what mods_boss_bars hands the layer */
    lg_reset();
    {
        ModHudInfo h;
        ModBossBar bars[4];
        memset(&h, 0, sizeof h);
        mods_event_render_overlay_ex(HUD_EL_BOSSHEALTH, 0, 0.5f, 320, 240, NULL);
        h.boss_name = "wither"; h.boss_color = 2; h.boss_y = 12; h.boss_increment = 19; h.boss_uuid[15] = 7; h.boss_fog = 1;
        mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, 0.5f, 320, 240, &h);
        int n = mods_boss_bars(bars, 4);
        CHECK(n == 1 && !strcmp(bars[0].name, "wither") && bars[0].color == 2 && bars[0].uuid[15] == 7 && bars[0].flags == 4,
              "the frame's bars for the Forge layer: %d", n);
        int answer[2] = {1, 25};
        mods_boss_answers(answer, 1);
        mods_event_render_overlay_ex(HUD_EL_BOSSHEALTH, 0, 0.5f, 320, 240, NULL);
        h.boss_increment = 19;
        CHECK(mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, 0.5f, 320, 240, &h) == 0, "the Forge layer's cancel of the bar");
        h.boss_uuid[15] = 8;
        h.boss_increment = 19;
        CHECK(mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, 0.5f, 320, 240, &h) == 1 && h.boss_increment == 30,
              "another bar: cancelled, or the increment %d", h.boss_increment);
        h.boss_uuid[15] = 7;
        answer[0] = 0;
        mods_boss_answers(answer, 1);   /* (answers for this frame's first bar, uuid 7) */
        mods_event_render_overlay_ex(HUD_EL_BOSSHEALTH, 0, 0.5f, 320, 240, NULL);
        h.boss_increment = 19;
        mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, 0.5f, 320, 240, &h);
        CHECK(lg_probe("Bred12Bred12Bred12"), "BossInfo: the Lua handlers' bars");
        mods_boss_answers(answer, 0);
    }

    /* 7. ClientCommandHandler.autoComplete: the client commands' names, then a command's arguments, grey */
    {
        char out[64][64];
        int n = g_mods_client_complete_hook ? g_mods_client_complete_hook("luagui", out, 64) : 0;
        CHECK(n == 1 && !strcmp(out[0], "\xC2\xA7" "7/luaguic\xC2\xA7r"), "client completion of the name: %d (%s)", n, n ? out[0] : "-");
        n = g_mods_client_complete_hook ? g_mods_client_complete_hook("luaguic o", out, 64) : 0;
        CHECK(n == 2 && !strcmp(out[0], "\xC2\xA7" "7one\xC2\xA7r") && !strcmp(out[1], "\xC2\xA7" "7other\xC2\xA7r"),
              "client completion of the argument: %d", n);
        n = g_mods_client_complete_hook ? g_mods_client_complete_hook("luaevcmd ", out, 64) : 0;
        CHECK(n == 0, "a server command was completed as a client one");
    }

    /* 8. PotentialSpawns: a handler's own entry keeps its identity from one posting to the next (the same table: the
     *    same number), a table made anew each time does not */
    {
        ModSpawnEntry e[8];
        int orig[8], o1 = 0, o2 = 0, f1 = 0, f2 = 0;
        for (int pass = 0; pass < 2 && g_mods_potential_spawns_hook; pass++) {
            memset(e, 0, sizeof e);
            e[0].name = "zombie"; e[0].weight = 100; e[0].min = 4; e[0].max = 4; e[0].placement = -1; orig[0] = 0;
            int n = g_mods_potential_spawns_hook(NULL, 0, 777, 64, 0, e, orig, 1, 8);
            CHECK(n == 3 && orig[0] == 0 && orig[1] <= -2 && orig[2] <= -2, "potential_spawns: %d entries", n);
            if (pass == 0) { o1 = orig[1]; f1 = orig[2]; } else { o2 = orig[1]; f2 = orig[2]; }
        }
        CHECK(o1 == o2 && f1 != f2 && o1 != f1, "a handler's entries' identity: %d %d, %d %d", o1, o2, f1, f2);
    }

    /* 9. calculateCelestialAngle(worldTime, partial) and getMoonPhase(worldTime) asked when the world asks */
    {
        thread_guard_set_client();
        World *w = xcalloc(1, sizeof *w);
        w->dimension = mods_dimension_id_of("luagui:clock");
        w->is_remote = 1;
        w->info.world_time = 300;
        float a = world_get_celestial_angle(w, 0.5f);
        CHECK(a > 0.30049f && a < 0.30051f, "celestial_angle(300, 0.5) is %f", (double)a);
        a = world_get_celestial_angle(w, 0.25f);
        CHECK(a > 0.30024f && a < 0.30026f, "celestial_angle(300, 0.25) is %f (the partial ticks)", (double)a);
        CHECK(world_get_moon_phase(w) == 3, "moon_phase(300) is %d", world_get_moon_phase(w));
        free(w);
    }

    /* 10. [forgegui] an engine screen's own buttons in GuiScreen.buttonList: InitGuiEvent.Pre before initGui (the list
     *     as it stands: empty for a new screen), Post after it with the screen's buttons first, which a handler moves,
     *     relabels and removes (the screen's ButtonList follows); ActionPerformedEvent for the screen's own button
     *     before the screen acts on it (Pre cancelled: no action) and Post after; a removed one is not pressed; a
     *     mod's button after them; a cancelled Pre keeps initGui from running and the list from being cleared */
    lg_reset();
    {
        LgvData *d = xcalloc(1, sizeof *d);
        Screen *s = screen_new(&LGV_CLASS, d);
        Screen *was = g_game.screen;
        g_game.screen = s;
        game_resize(&g_game, 640, 480);
        CHECK(d->inits == 1 && s->buttons == &d->buttons, "initGui ran %d times; the screen's list %s recorded", d->inits,
              s->buttons == &d->buttons ? "was" : "was not");
        CHECK(lg_probe("P0Q3Zerov"), "InitGuiEvent around initGui with the screen's buttons");
        CHECK(d->buttons.n == 3 && d->buttons.b[0].x == 5 && !strcmp(d->buttons.b[1].label, "Uno") && d->buttons.b[2].removed &&
              d->buttons.b[2].id == 2, "the handler's changes to the screen's buttons");
        ScreenButton own[8];
        CHECK(screen_buttons_get(s, own, 8) == 2, "a removed button is still in the list");
        game_screen_mouse_down(&g_game, 7, 15, MOUSE_LEFT);
        CHECK(d->acted == 100 && !strcmp(d->buttons.b[0].label, "Pressed0"), "the screen acted on %d", d->acted);
        d->acted = 0;
        game_screen_mouse_down(&g_game, 15, 45, MOUSE_LEFT);
        game_screen_mouse_down(&g_game, 15, 75, MOUSE_LEFT);
        CHECK(d->acted == 0, "a cancelled or removed button was acted on (%d)", d->acted);
        game_screen_mouse_down(&g_game, 205, 15, MOUSE_LEFT);
        CHECK(d->acted == 150, "[forgegui3] the mod's button's press did not reach the screen's actionPerformed (%d)", d->acted);
        d->acted = 0;
        game_screen_mouse_down(&g_game, 205, 45, MOUSE_LEFT);
        CHECK(d->acted == 101, "[forgegui3] setButton(the screen's own) for a mod's button: the screen acted on %d", d->acted);
        CHECK(lg_probe("P0Q3Zerova0vA0p0Pressed0a1va50mA50p50Pressed0a51mA1p1Pressed0"),
              "ActionPerformedEvent for the screen's own buttons and the mods': Pre, the screen's action, Post");
        lg_reset();
        s->cls = &LGVC_CLASS;
        game_resize(&g_game, 640, 480);
        CHECK(d->inits == 1, "a cancelled InitGuiEvent.Pre let initGui run");
        CHECK(lg_probe("C4D4"), "a cancelled Pre: the list not cleared");
        mods_event_gui_screen("lgvc", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
        g_game.screen = was;
        free(d);
        free(s);
    }

    /* 10b. [forgegui2] buttons a screen keeps outside its ButtonList (an options screen's sliders, the recipe-book
     *      button) are in its buttonList after the ButtonList's: moved and removed by a handler; ActionPerformedEvent
     *      for them; a handler's setButton to a mod's button hands the screen that button (a stand-in of its id and
     *      label: vanilla's actionPerformed acts on its id), from a button kept elsewhere and from the ButtonList's,
     *      and its Post is the mod's button's */
    lg_reset();
    {
        LgrData *d = xcalloc(1, sizeof *d);
        Screen *s = screen_new(&LGR_CLASS, d);
        Screen *was = g_game.screen;
        g_game.screen = s;
        game_resize(&g_game, 640, 480);
        CHECK(s->nrefs == 3 && s->buttons == &d->bl, "the buttons kept elsewhere: %d registered", s->nrefs);
        CHECK(d->own[0].x == 5 && d->own[2].removed && !d->own[1].removed, "the handler's changes to them");
        ScreenButton own[8];
        CHECK(screen_buttons_get(s, own, 8) == 3 && own[0].id == 5 && own[1].id == 0 && own[2].id == 1,
              "the list: the ButtonList's, then the others, the removed one left out");
        game_screen_mouse_down(&g_game, 7, 15, MOUSE_LEFT);
        CHECK(d->acted == 101 && !strcmp(d->acted_label, "M1") && d->acted_on != &d->own[1],
              "setButton(the mod's button) from a button kept elsewhere: the screen acted on %d %s", d->acted, d->acted_label);
        d->acted = 0;
        game_screen_mouse_down(&g_game, 15, 75, MOUSE_LEFT);
        CHECK(d->acted == 0, "a removed button kept elsewhere was pressed (%d)", d->acted);
        game_screen_mouse_down(&g_game, 15, 105, MOUSE_LEFT);
        CHECK(d->acted == 101 && !strcmp(d->acted_label, "M1"),
              "setButton(the mod's button) from the ButtonList's: the screen acted on %d %s", d->acted, d->acted_label);
        CHECK(lg_probe("R4R0va0p1Fivea5p1Five"), "ActionPerformedEvent for the buttons kept elsewhere and setButton");
        d->acted = 0;
        game_screen_mouse_down(&g_game, 205, 15, MOUSE_LEFT);
        CHECK(d->acted == 101 && !strcmp(d->acted_label, "M1"), "[forgegui3] the mod's button past the ones kept "
              "elsewhere: the screen acted on %d %s", d->acted, d->acted_label);
        mods_event_gui_screen("lgr", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
        g_game.screen = was;
        free(d);
        free(s);
    }

    /* 10c. [forgegui3] GuiBeacon's buttons in its buttonList as vanilla's initGui and updateScreen add them: confirm
     *      (-1) and cancel (-2) in InitGuiEvent.Post, the power buttons (100 on) from the first updateScreen; a mod's
     *      button's Pre moving a power button and setButton to cancel (the screen cancels); the moved one pressed
     *      where it was moved to (the power chosen: buttonList.clear(), the mod's button gone, the buttons made
     *      again); cancel pressed */
    lg_reset();
    {
        LgbData *d = xcalloc(1, sizeof *d);
        Screen *s = screen_new(&LGB_CLASS, d);
        Screen *was = g_game.screen;
        ScreenButton own[16];
        g_game.screen = s;
        d->v.levels = 4;
        d->v.primary = EFF_SPEED;
        game_resize(&g_game, 640, 480);
        CHECK(screen_buttons_get(s, own, 16) == 2 && own[0].id == -1 && own[0].x == 174 && own[0].y == 127 &&
              !own[0].enabled && own[1].id == -2, "GuiBeacon.initGui's buttons");
        s->cls->tick(s, &g_game);
        int n = screen_buttons_get(s, own, 16), ids = n == 9;
        for (int i = 2; i < n && ids; i++) ids = own[i].id == 100 + i - 2;
        CHECK(ids && own[0].enabled && own[2].x == 63 && own[2].y == 42 && own[2].w == 22,
              "GuiBeacon.updateScreen's power buttons: %d buttons", n);
        game_screen_mouse_down(&g_game, 305, 15, MOUSE_LEFT);
        CHECK(d->r == BEACON_BTN_CANCEL, "setButton(cancel) for the mod's button: the beacon did %d", d->r);
        n = screen_buttons_get(s, own, 16);
        CHECK(n == 9 && own[3].id == 101 && own[3].x == 250 && own[3].y == 100 && d->v.btn[3].b.x == 250,
              "the power button the handler moved");
        game_screen_mouse_down(&g_game, 255, 105, MOUSE_LEFT);
        CHECK(d->r == BEACON_BTN_POWER && d->v.primary == EFF_HASTE, "the moved power button: %d, primary %d", d->r,
              d->v.primary);
        n = screen_buttons_get(s, own, 16);
        CHECK(n == 9 && own[3].id == 101 && own[3].x == 10 + 76 + 24 - 23, "the buttons made again: %d", n);
        game_screen_mouse_down(&g_game, 305, 15, MOUSE_LEFT);
        CHECK(d->r == -1, "the mod's button outlived buttonList.clear() (%d)", d->r);
        game_screen_mouse_down(&g_game, 201, 128, MOUSE_LEFT);
        CHECK(d->r == BEACON_BTN_CANCEL, "cancel: %d", d->r);
        CHECK(lg_probe("B2-1-2a60/10p-2a101/10p-a-2/9p-2"), "the beacon's ActionPerformedEvents");
        mods_event_gui_screen("lgb", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
        g_game.screen = was;
        free(d);
        free(s);
    }

    /* 10d. [forgegui4] Forge's GuiScreen.mouseClicked hands every button of buttonList the press is on to
     *      actionPerformed, in the list's order: two of the screen's own over each other, then the mods' two over
     *      them - each its Pre, the screen's action, its Post */
    lg_reset();
    {
        LgvData *d = xcalloc(1, sizeof *d);
        Screen *s = screen_new(&LGO_CLASS, d);
        Screen *was = g_game.screen;
        g_game.screen = s;
        game_resize(&g_game, 640, 480);
        game_screen_mouse_down(&g_game, 15, 15, MOUSE_LEFT);
        CHECK(d->acted == 171, "the last button the press was on: the screen acted on %d", d->acted);
        CHECK(lg_probe("a0A0p0Pressed0a1A1p1Pressed0a70A70p70Pressed0a71A71p71Pressed0"),
              "every button under the press, own and mod alike: Pre, actionPerformed, Post in the list's order");
        lg_reset();
        game_screen_mouse_down(&g_game, 15, 45, MOUSE_LEFT);
        CHECK(lg_probe("a2A2p2Pressed0"), "a press on one button alone");
        lg_reset();
        s->cls = &LGOX_CLASS;
        d->acted = 0;
        game_screen_mouse_down(&g_game, 15, 15, MOUSE_LEFT);
        CHECK(lg_probe("") && d->acted == 0, "a screen's mouseClicked that returned before super.mouseClicked: the mods' "
              "buttons were pressed (%d)", d->acted);
        mods_event_gui_screen("lgo", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
        g_game.screen = was;
        free(d);
        free(s);
    }

    /* 10e. [forgegui5] an action that puts another screen up does not end the loop: the old screen's further buttons
     *      under the press - its own and a mod's - get Pre with the old screen (its name, its list with the mod's
     *      button as it was) and its actionPerformed; no Post for any (the old screen is not mc.currentScreen) */
    lg_reset();
    {
        LgvData *d = xcalloc(1, sizeof *d);
        Screen *s = screen_new(&LGQ_CLASS, d);
        Screen *was = g_game.screen;
        g_game.screen = s;
        game_resize(&g_game, 640, 480);
        lg_reset();
        game_screen_mouse_down(&g_game, 15, 15, MOUSE_LEFT);
        Screen *now = g_game.screen;
        CHECK(now && now != s && !strcmp(now->cls->name, "lgq2"), "the first button's action put lgq2 up (%s)",
              now ? now->cls->name : "none");
        CHECK(d->acted == 172, "the old screen acted on every button under the press, the mod's last (%d)", d->acted);
        CHECK(lg_probe("a0q4A0a1q4A1a72q4A72"), "the loop went on over the old screen: Pre with its name and list, its "
              "action, no Post");
        if (now && now != s) {
            mods_event_gui_screen("lgq2", GSE_CLOSE, 0, 0, 0, 0.0f, 320, 240, 0);
            free(now->data);
            free(now);
        }
        g_game.screen = was;
        free(d);
    }
}

static void luaevents_checks(void) {
    mods_event_gui_screen("arm", GSE_KEY, 97, 0, 0, 0.0f, 0, 0, 0);   /* luaev's handlers act from here */
    /* 1. a handler that filled its event with nonsense: the game goes on, the event keeps its own values where the
     *    handler's are no values, and the mod is not disabled for it (nothing it did raised: the probe below answers) */
    Entity *pig = entity_create(NULL, entity_type_by_name("pig"));
    CHECK(pig != NULL, "no pig");
    if (pig) {
        float dist = 3.0f, mult = 1.0f;
        mods_event_living_fall(pig, &dist, &mult);
        CHECK(dist == dist && mult == mult, "living_fall: nonsense read back as %f %f", (double)dist, (double)mult);
        ItemStack *drops = xcalloc(1, sizeof *drops);
        int n = 1;
        drops[0] = stack_make(item_by_name("minecraft:dirt")->id, 1, 0);
        mods_event_living_drops(pig, "generic", NULL, 0, 0, &drops, &n);
        CHECK(n == 1 && drops[0].id == item_by_name("minecraft:stone")->id && drops[0].count == 1,
              "living_drops: %d stacks read back (want the one stone, its nonsense count as 1)", n);
        for (int i = 0; i < n; i++) stack_free(&drops[i]);
        free(drops);
        ItemStack it = stack_make(item_by_name("minecraft:apple")->id, 1, 0), res = stack_make(item_by_name("minecraft:bowl")->id, 1, 0);
        mods_event_use_item_finish(pig, &it, &res);
        CHECK(res.id == item_by_name("minecraft:apple")->id && res.count == 1,
              "use_item_finish: a result with a nonsense count read back as %d x %d", res.id, res.count);
        stack_free(&res);
        ItemStack out = stack_make(0, 0, 0);
        int cost = 5, mcost = 0;
        mods_event_anvil_update(&it, &it, "x", 5, &out, &cost, &mcost);
        CHECK(cost == 2147483647, "anvil_update: cost 1e300 read back as %d (want a clamped int)", cost);
        stack_free(&out);
        ItemStack slots[5];
        for (int i = 0; i < 5; i++) slots[i] = stack_make(0, 0, 0);
        mods_event_potion_brew_pre(NULL, 0, 0, 0, slots, 5);
        for (int i = 0; i < 5; i++) stack_free(&slots[i]);
        float amount = 4.0f;
        mods_event_entity_hurt(pig, "generic", NULL, &amount);
        CHECK(amount == 4.0f, "entity_hurt: amount = {} read back as %f", (double)amount);
    }

    mods_event_gui_screen("reset", GSE_KEY, 98, 0, 0, 0.0f, 0, 0, 0);   /* the probe's ORDER from here */

    /* 2. the FML server lifecycle in order, the render tick around the frame */
    mods_event_server(1, "world");
    mods_event_server(0, "world");
    mods_event_render_tick(0, 0.5f);
    mods_event_render_tick(1, 0.5f);
    CHECK(probe_set("ASTPQrR"), "the lifecycle / render tick events did not come in order (AboutToStart, Starting, "
          "Started, Stopping, Stopped, render start, end)");
    mods_event_models(0);
    mods_event_models(2);
    CHECK(probe_set("ASTPQrRtcb"), "TextureStitchEvent.Pre / ColorHandlerEvent / ModelBakeEvent");

    /* 3. the HUD, the screens, the fog, the camera */
    CHECK(mods_event_render_overlay(HUD_EL_HELMET, 0, 0.5f, 320, 240) == 0, "render_overlay_pre(helmet) was not cancelled");
    CHECK(mods_event_render_overlay(HUD_EL_HOTBAR, 0, 0.5f, 320, 240) == 1, "render_overlay_pre(hotbar) was cancelled");
    CHECK(mods_event_gui_draw_pre("inventory", 1, 2, 0.5f) == 0, "gui_draw_pre(inventory) was not cancelled");
    CHECK(mods_event_gui_draw_pre("chat", 1, 2, 0.5f) == 1, "gui_draw_pre(chat) was cancelled");
    CHECK(mods_event_gui_screen("chat", GSE_KEY, 30, 0, 0, 0.0f, 320, 240, 0) == 1, "gui_key_pre did not take key 30");
    CHECK(mods_event_gui_screen("chat", GSE_KEY, 31, 0, 0, 0.0f, 320, 240, 0) == 0, "gui_key_pre took key 31");
    CHECK(mods_event_gui_screen("chat", GSE_MOUSE, 5, 5, 1, 0.0f, 320, 240, 0) == 1, "gui_mouse_pre did not take button 1");
    mods_event_gui_init("chat", 1, 320, 240);   /* [luagui] InitGuiEvent.Post, after initGui (game.c screen_init) */
    CHECK(probe_set("ASTPQrRtcbi"), "gui_init_post with the screen's size");
    {
        float r = 1, g = 1, b = 1, st = 10, en = 100;
        mods_event_fog_colors(0.5f, &r, &g, &b);
        CHECK(r == 0.25f && g == 1.0f, "fog_colors: %f %f", (double)r, (double)g);
        CHECK(mods_event_fog_density(0.5f, -1.0f) == 0.5f, "fog_density: a cancelled event's density is not used");
        CHECK(mods_event_render_fog(0, 100.0f, 0.5f, &st, &en) && en == 50.0f, "render_fog: end %f", (double)en);
        float yaw = 0, pitch = 0, roll = 0;
        CHECK(g_rw_camera_hook != NULL && g_rw_fov_hook != NULL, "the camera hooks were not installed");
        if (g_rw_camera_hook) g_rw_camera_hook(0.5f, &yaw, &pitch, &roll);
        CHECK(yaw == 1.0f && roll == 10.0f, "camera_setup: yaw %f roll %f", (double)yaw, (double)roll);
        CHECK(g_rw_fov_hook && g_rw_fov_hook(0.5f, 70.0f) == 30.0f, "fov_modifier");
    }
    CHECK(g_rm_render_event_hook && g_rm_render_event_hook(NULL, 0, 0, 1, 2, 3, 0.5f) == 1, "render_living_pre was not cancelled");
    CHECK(g_rm_render_event_hook && g_rm_render_event_hook(NULL, 0, 2, 1, 2, 3, 0.5f) == 1, "render_specials_pre was not cancelled");
    CHECK(g_rm_render_event_hook && g_rm_render_event_hook(NULL, 1, 1, 1, 2, 3, 0.5f) == 0, "a Post answered cancelled");
    CHECK(g_rm_hand_hook && g_rm_hand_hook(-1, 0.5f, 0, 0, 0, NULL) == 1, "render_hand was not cancelled");

    /* 4. the terrain events: the mask has them, a DENY is a no */
    {
        unsigned m = g_gen_event_mask_hook ? g_gen_event_mask_hook() : 0;
        CHECK((m & (1u << GEV_POPULATE)) && (m & (1u << GEV_DECORATE)) && (m & (1u << GEV_GRASS_COLOR)),
              "the terrain event mask %x lacks the Lua mods' events", m);
        CHECK(g_gen_event_hook(GEV_POPULATE, EVP_LAKE, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0) == 0, "populate(lake) not denied");
        CHECK(g_gen_event_hook(GEV_POPULATE, EVP_DUNGEON, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0) == 1, "populate(dungeon) denied");
        CHECK(g_gen_event_hook(GEV_DECORATE, EVD_TREE, NULL, NULL, 0, 0, 3, 64, 4, 1, 0, 0) == 0, "decorate(tree) not denied");
        CHECK(g_gen_event_hook(GEV_ORE, EVO_DIAMOND, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0) == 0, "ore_gen(diamond) not denied");
        CHECK(g_gen_event_hook(GEV_ORE, EVO_COAL, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0) == 1, "ore_gen(coal) denied");
        CHECK(g_gen_event_hook(GEV_SAPLING, 0, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0) == 0, "sapling_grow_tree not denied");
        CHECK(g_biome_color_hook(GEV_GRASS_COLOR, 1, 0x123456) == 0xFF0000, "biome_grass_color of plains");
        CHECK(g_biome_color_hook(GEV_GRASS_COLOR, 2, 0x123456) == 0x123456, "biome_grass_color of a desert changed");
        double field[4] = {0, 0, 0, 0};
        CHECK(g_gen_init_noise_field_hook(NULL, field, 4, 0, 0, 0, 1, 4, 1) == 1 && field[0] == 42.0,
              "init_noise_field: denied %f", field[0]);
    }

    /* 5. PotentialSpawns: a listener's list, its own entries not in the generator's (orig <= -2: [luagui] its table's) */
    {
        ModSpawnEntry e[8];
        int orig[8];
        memset(e, 0, sizeof e);
        e[0].name = "zombie"; e[0].weight = 100; e[0].min = 4; e[0].max = 4; e[0].placement = -1; orig[0] = 0;
        e[1].name = "skeleton"; e[1].weight = 100; e[1].min = 4; e[1].max = 4; e[1].placement = -1; orig[1] = 1;
        int n = g_mods_potential_spawns_hook ? g_mods_potential_spawns_hook(NULL, 0, 0, 64, 0, e, orig, 2, 8) : -2;
        CHECK(n == 2 && strstr(e[0].name, "skeleton") && orig[0] == 1 && strstr(e[1].name, "cow") && orig[1] <= -2 &&
              e[1].weight == 7, "potential_spawns: %d entries (%s %d, %s %d)", n, n > 0 ? e[0].name : "-", n > 0 ? orig[0] : 0,
              n > 1 ? e[1].name : "-", n > 1 ? orig[1] : 0);
    }

    /* 6. a screenshot's file; a mob made */
    {
        char *file = NULL, *msg = NULL;
        CHECK(mods_event_screenshot("shot.png", &file, &msg) == 1 && file && !strcmp(file, "other.png"),
              "screenshot: file %s", file ? file : "(none)");
        free(file); free(msg);
        Entity *pig2 = entity_create(NULL, entity_type_by_name("pig"));
        CHECK(probe_set("ASTPQrRtcbie"), "entity_constructing for a pig");
        if (pig2) entity_free(pig2);
    }

    /* 7. commands: an alias, the completions, checkPermission, a client command */
    {
        char *args[1] = {"x"};
        char out[64][64];
        CHECK(g_mods_command_hook("lec", "tester", NULL, NULL, 4, 1, args, reply, NULL) == 1, "the alias /lec did not run");
        CHECK(g_mods_command_hook("tp", "tester", NULL, NULL, 4, 1, args, reply, NULL) == -1,
              "an alias a vanilla command has was taken from it (CommandHandler leaves it to its owner)");
        int n = g_mods_command_names_hook ? g_mods_command_names_hook("tester", NULL, NULL, 4, "luaev", out, 64) : 0;
        int cmd = 0, secret = 0;
        for (int i = 0; i < n; i++) { cmd |= !strcmp(out[i], "luaevcmd"); secret |= !strcmp(out[i], "luaevsecret"); }
        CHECK(cmd && !secret, "command names: luaevcmd %d, luaevsecret (checkPermission false) %d", cmd, secret);
        char *a2[1] = {"al"};
        n = g_mods_command_complete_hook ? g_mods_command_complete_hook("luaevcmd", "tester", NULL, NULL, 4, 1, a2, out, 64) : 0;
        CHECK(n == 3, "complete gave %d candidates", n);
        g_reply[0] = 0;
        CHECK(g_mods_command_hook("luaevsecret", "tester", NULL, NULL, 4, 0, NULL, reply, NULL) == 0 && g_reply[0],
              "checkPermission false still ran the command");
        CHECK(g_mods_client_command_hook && g_mods_client_command_hook("luaevclient Z") == 1, "the client command was not taken");
        CHECK(g_mods_client_command_hook("luaevcmd x") == 0, "a server command was taken as a client one");
        CHECK(probe_set("ASTPQrRtcbieCZ"), "the client command did not run with its argument");
    }

    /* 8. recipes: removal, an NBT output, a custom IRecipe, the JSON ones with conditions, constants and a factory */
    {
        ItemStack grid[9], res;
        int planks = item_by_name("minecraft:planks")->id;
        for (int i = 0; i < 9; i++) grid[i] = stack_make(0, 0, 0);
        grid[0] = stack_make(planks, 1, 0); grid[3] = stack_make(planks, 1, 0);
        int k = crafting_find(grid, 3, 3, &res);
        CHECK(k < 0 || res.id != item_by_name("minecraft:stick")->id, "the removed stick recipe still matches");
        stack_free(&res);
        for (int i = 0; i < 9; i++) grid[i] = stack_make(0, 0, 0);
        grid[0] = stack_make(item_by_name("minecraft:dirt")->id, 1, 0);
        grid[1] = stack_make(item_by_name("minecraft:gravel")->id, 1, 0);
        crafting_find(grid, 3, 3, &res);
        CHECK(res.id == item_by_name("minecraft:paper")->id && res.tag && nbt_get(res.tag, "display"),
              "the shapeless recipe's NBT output: %d, tag %p", res.id, (void *)res.tag);
        stack_free(&res);
        for (int i = 0; i < 9; i++) grid[i] = stack_make(0, 0, 0);
        for (int i = 0; i < 3; i++) grid[i] = stack_make(item_by_name("minecraft:clay_ball")->id, 1, 0);
        crafting_find(grid, 3, 3, &res);
        CHECK(res.id == item_by_name("minecraft:brick")->id && res.count == 5, "the custom recipe: %d x %d", res.id, res.count);
        stack_free(&res);
        ItemStack rem[9];
        crafting_remaining(grid, 3, 3, rem);
        CHECK(rem[0].id == item_by_name("minecraft:bowl")->id, "the custom recipe's remaining items");
        for (int i = 0; i < 9; i++) stack_free(&rem[i]);
        for (int i = 0; i < 9; i++) grid[i] = stack_make(0, 0, 0);
        grid[0] = stack_make(item_by_name("minecraft:sand")->id, 1, 0);
        grid[1] = stack_make(item_by_name("minecraft:gravel")->id, 1, 0);
        grid[3] = stack_make(item_by_name("minecraft:gravel")->id, 1, 0);
        crafting_find(grid, 3, 3, &res);
        CHECK(res.id == item_by_name("minecraft:flint")->id && res.count == 3 && res.tag,
              "the mod's JSON forge:ore_shaped recipe (constants, mod_loaded, nbt): %d x %d", res.id, res.count);
        stack_free(&res);
        for (int i = 0; i < 9; i++) grid[i] = stack_make(0, 0, 0);
        grid[0] = stack_make(item_by_name("minecraft:dirt")->id, 1, 0);
        crafting_find(grid, 3, 3, &res);
        CHECK(res.id != item_by_name("minecraft:diamond")->id, "a JSON recipe whose condition failed was loaded");
        stack_free(&res);
        grid[1] = stack_make(item_by_name("minecraft:clay_ball")->id, 1, 0);
        crafting_find(grid, 3, 3, &res);
        CHECK(res.id == item_by_name("minecraft:slime_ball")->id, "a JSON recipe of the mod's own type (sc.recipes.factory)");
        stack_free(&res);
    }

    if (pig) entity_free(pig);
    mods_event_gui_screen("disarm", GSE_KEY, 97, 0, 0, 0.0f, 0, 0, 0);

    /* 9. a mob's tracking and flags; a dimension's provider and its number in a world */
    {
        const EntityType *t = entity_type_by_name("luaev:tracked");
        int r = 0, f = 0, v = 0;
        CHECK(t && g_mods_entity_tracking_hook && g_mods_entity_tracking_hook(t, &r, &f, &v) && r == 99 && f == 7 && v == 1,
              "tracking: %d %d %d", r, f, v);
        Entity *te = t ? entity_create(NULL, t) : NULL;
        CHECK(te && t->vt && t->vt->can_be_collided_with && !t->vt->can_be_collided_with(te),
              "collidable = false: the type's canBeCollidedWith is not false");
        if (te) entity_free(te);
        int dim = mods_dimension_id_of("luaev:skyland");
        CHECK(dim != MOD_DIM_NONE, "no luaev:skyland");
        CHECK(g_world_mod_dimension_hook(dim, WORLD_DIM_MOON) == 3, "moon_phase 3");
        CHECK(g_world_mod_dimension_hook(dim, WORLD_DIM_CELESTIAL) == 250000, "celestial_angle 0.25");
        CHECK(mods_sky_hooks_count() >= 1, "the Lua sky front end was not registered");
        /* the world says skyland is 40, and the gamma dimension 41 */
        Nbt *root = nbt_new(TAG_COMPOUND, "");
        Nbt *forge = nbt_add(root, nbt_new(TAG_COMPOUND, "Forge"));
        Nbt *dd = nbt_add(forge, nbt_new(TAG_COMPOUND, "DimensionData"));
        Nbt *list = nbt_add(dd, nbt_new(TAG_LIST, "SlopCraftLuaDimensions"));
        list->list_type = TAG_COMPOUND;
        Nbt *e1 = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e1, "K", "luaev:skyland"); nbt_set_int(e1, TAG_INT, "V", 40);
        Nbt *e2 = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e2, "K", "gamma:test_flats"); nbt_set_int(e2, TAG_INT, "V", 41);
        mods_dimensions_world_open(root);
        CHECK(mods_dimension_id_of("luaev:skyland") == 40, "skyland is %d in the world, not 40", mods_dimension_id_of("luaev:skyland"));
        CHECK(mods_dimension_id_of("gamma:test_flats") == 41, "test_flats is %d, not 41", mods_dimension_id_of("gamma:test_flats"));
        nbt_free(root);
        Nbt *saved = nbt_new(TAG_COMPOUND, "");
        if (g_world_fml_write_hook) g_world_fml_write_hook(saved);
        const Nbt *sl = nbt_get(nbt_get(nbt_get(saved, "Forge"), "DimensionData"), "SlopCraftLuaDimensions");
        int seen = 0;
        for (int i = 0; sl && i < sl->count; i++)
            seen |= !strcmp(nbt_string(sl->children[i], "K", ""), "luaev:skyland") && nbt_int(sl->children[i], "V", 0) == 40;
        CHECK(seen, "level.dat's Forge.DimensionData does not keep luaev:skyland at 40");
        CHECK(nbt_get(nbt_get(nbt_get(saved, "Forge"), "DimensionData"), "UsedIDs"), "no Forge UsedIDs");
        nbt_free(saved);
        /* a Forge mod registering 40 by number takes it, and the Lua dimension that was given it moves aside */
        ModDimensionDef fd;
        const char *err = NULL;
        memset(&fd, 0, sizeof fd);
        snprintf(fd.mod, sizeof fd.mod, "forgemod");
        snprintf(fd.name, sizeof fd.name, "forge_dim");
        fd.id = 40;
        fd.java = 1;
        CHECK(mods_queue_dimension(&fd, &err), "a Forge dimension at 40 was refused: %s", err ? err : "");
        CHECK(mods_dimension_id_of("luaev:skyland") != 40 && mods_dimension_id_of("luaev:skyland") >= 2,
              "skyland stayed at %d under a Forge registration of it", mods_dimension_id_of("luaev:skyland"));
    }
}

/* ------------------------------------------------------------------ the mods folder decides */

#define DIR_FOLDER "build/tmp/modtest_folder"

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

/* a jar of stored entries (names[i], texts[i]): enough of the zip format for a file the loader lists */
static void write_jar(const char *path, const char *const *names, const char *const *texts, int n) {
    Buf b = {0}, cd = {0};
    uint8_t h[46];
    for (int i = 0; i < n; i++) {
        uint32_t len = (uint32_t)strlen(texts[i]), crc = crc32_update(0, (const uint8_t *)texts[i], len);
        unsigned nl = (unsigned)strlen(names[i]);
        uint32_t off = (uint32_t)b.len;
        memset(h, 0, sizeof h);
        put32(h, 0x04034b50); put16(h + 4, 20);
        put32(h + 14, crc); put32(h + 18, len); put32(h + 22, len); put16(h + 26, nl);
        buf_push(&b, h, 30);
        buf_push(&b, names[i], nl);
        buf_push(&b, texts[i], len);
        memset(h, 0, sizeof h);
        put32(h, 0x02014b50); put16(h + 4, 20); put16(h + 6, 20);
        put32(h + 16, crc); put32(h + 20, len); put32(h + 24, len); put16(h + 28, nl); put32(h + 42, off);
        buf_push(&cd, h, 46);
        buf_push(&cd, names[i], nl);
    }
    uint32_t cd_off = (uint32_t)b.len, cd_len = (uint32_t)cd.len;
    buf_push(&b, cd.data, cd.len);
    memset(h, 0, sizeof h);
    put32(h, 0x06054b50); put16(h + 8, (unsigned)n); put16(h + 10, (unsigned)n); put32(h + 12, cd_len); put32(h + 16, cd_off);
    buf_push(&b, h, 22);
    if (!file_write(path, b.data, b.len)) printf("FAIL could not write %s\n", path), failures++;
    buf_free(&b);
    buf_free(&cd);
}

/* a directory copied as a player copies a mod's folder: every file, every subdirectory */
typedef struct { const char *from, *to; int files; } TreeCopy;
static void tree_copy_cb(void *ctx, const char *name, int is_dir) {
    TreeCopy *t = ctx;
    char from[512], to[512];
    if (name[0] == '.') return;
    snprintf(from, sizeof from, "%s/%s", t->from, name);
    snprintf(to, sizeof to, "%s/%s", t->to, name);
    if (is_dir) {
        TreeCopy sub = {from, to, 0};
        dir_create_all(to);
        dir_list(from, tree_copy_cb, &sub);
        t->files += sub.files;
    } else {
        size_t len = 0;
        uint8_t *data = file_read(from, &len);
        if (data && file_write(to, data, len)) t->files++;
        else printf("FAIL could not copy %s to %s\n", from, to), failures++;
        free(data);
    }
}
static int tree_copy(const char *from, const char *to) {
    TreeCopy t = {from, to, 0};
    dir_create_all(to);
    dir_list(from, tree_copy_cb, &t);
    return t.files;
}

/* Whether a mod loads is whether it is in <gamedir>/mods, and nothing else: an example copied into a fresh game
 * directory loads with no command-line switch and no config file, a jar there is handed to the Forge layer, and the
 * mod removed from the folder is gone on the next start. Runs last: it loads another game directory. */
static void folder_checks(void) {
    const char *const jar_names[] = {"META-INF/MANIFEST.MF", "mcmod.info"};
    const char *const jar_texts[] = {"Manifest-Version: 1.0\n", "[{\"modid\":\"somejar\",\"version\":\"1\"}]"};
    char config[256];
    dir_delete_tree(DIR_FOLDER);
    dir_create_all(DIR_FOLDER "/game/mods");
    CHECK(tree_copy("docs/examples/mods/examplemod", DIR_FOLDER "/game/mods/examplemod") >= 2,
          "could not copy docs/examples/mods/examplemod into a fresh game directory");
    write_jar(DIR_FOLDER "/game/mods/somejar.jar", jar_names, jar_texts, 2);
    snprintf(config, sizeof config, "%s", DIR_FOLDER "/game/config");
    CHECK(!file_exists(config), "the fresh game directory has a config directory");

    mods_init(DIR_FOLDER "/game");
    CHECK(loaded("examplemod") && !failed_reason("examplemod"),
          "the example mod copied into a fresh game directory did not load: %s",
          failed_reason("examplemod") ? failed_reason("examplemod") : "(not listed)");
    CHECK(mods_active(), "a game directory with a mod in it left the mod API inactive");
    {
        int seen = 0;
        for (int i = 0; i < mods_jar_count(); i++) seen += mods_jar_at(i) && !strcmp(mods_jar_at(i), "somejar.jar");
        CHECK(seen == 1, "the jar in mods/ was not handed to the Forge layer (%d)", seen);
    }
    mods_shutdown();

    /* config/fmlModState.properties (Loader.disableRequestedMods): modid=false switches a Lua mod off - DISABLED,
     * not loaded, not failed - and a mod that requires it fails for it; Properties rules: comments, ':' and white
     * space as separators, a key given twice keeps its last value, only "true" (any case) is true */
    CHECK(tree_copy("docs/examples/mods/copper_tools", DIR_FOLDER "/game/mods/copper_tools") >= 2,
          "could not copy docs/examples/mods/copper_tools into the game directory");
    dir_create_all(DIR_FOLDER "/game/config");
    {
        static const char states[] = "# FML mod states\n! a comment too\nexamplemod=true\n  somejar : false\n"
                                     "examplemod   false\nnosuchmod=false\n";
        CHECK(file_write(DIR_FOLDER "/game/config/fmlModState.properties", states, sizeof states - 1),
              "could not write config/fmlModState.properties");
    }
    mods_init(DIR_FOLDER "/game");
    CHECK(!loaded("examplemod") && !failed_reason("examplemod"), "examplemod=false did not switch the mod off cleanly");
    {
        const char *name = NULL;
        int off = 0;
        for (int i = 0; i < mods_off_count(); i++) off += !strcmp(mods_off_at(i, &name, NULL), "examplemod");
        CHECK(off == 1 && mods_off_count() == 1, "examplemod not listed once as disabled (%d of %d)", off, mods_off_count());
    }
    CHECK(!loaded("copper_tools") && failed_reason("copper_tools") && strstr(failed_reason("copper_tools"), "disabled"),
          "copper_tools, which requires the disabled examplemod, did not fail for it: %s",
          failed_reason("copper_tools") ? failed_reason("copper_tools") : "(not listed)");
    mods_shutdown();
    /* the last value wins: blockguard (which registers nothing, so it can load again in this process) switched off
     * and then on; examplemod and copper_tools, which loaded or registered earlier in this process, stay off */
    CHECK(tree_copy("docs/examples/mods/blockguard", DIR_FOLDER "/game/mods/blockguard") >= 2,
          "could not copy docs/examples/mods/blockguard into the game directory");
    {
        static const char states[] = "examplemod=false\ncopper_tools:false\nblockguard=false\nblockguard = TRUE\n";
        CHECK(file_write(DIR_FOLDER "/game/config/fmlModState.properties", states, sizeof states - 1),
              "could not rewrite config/fmlModState.properties");
    }
    mods_init(DIR_FOLDER "/game");
    CHECK(loaded("blockguard") && !loaded("examplemod") && !loaded("copper_tools") && mods_off_count() == 2,
          "blockguard = TRUE (the last value) did not load it, or the others are not off (%d off)", mods_off_count());
    mods_shutdown();
    CHECK(dir_delete_tree(DIR_FOLDER "/game/config"), "could not remove the config directory");
    CHECK(dir_delete_tree(DIR_FOLDER "/game/mods/copper_tools"), "could not remove copper_tools");
    CHECK(dir_delete_tree(DIR_FOLDER "/game/mods/blockguard"), "could not remove blockguard");

    /* taken out of the folder: not loaded, and nothing remembers it */
    CHECK(dir_delete_tree(DIR_FOLDER "/game/mods/examplemod"), "could not remove the example from the game directory");
    mods_init(DIR_FOLDER "/game");
    CHECK(!loaded("examplemod") && !failed_reason("examplemod"), "the example removed from mods/ still loaded");
    CHECK(mods_count() == 0, "%d Lua mods loaded from a mods folder with none in it", mods_count());
    mods_shutdown();
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    /* 1. with no mod loaded the bus is inert, which is what "vanilla is bit-identical" rests on */
    CHECK(!mods_active(), "mods_active() is set before any mod was loaded");
    {
        ModEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MOD_EV_BLOCK_BREAK;
        ev.cancellable = 1;
        CHECK(mods_fire(&ev) == 1, "mods_fire with no mods did not say \"go ahead\"");
        CHECK(mods_event_block_break(NULL, NULL, 0, 0, 0, 0) == 1, "block_break hook is not inert with no mods");
        CHECK(mods_event_block_place(NULL, NULL, 0, 0, 0, 0) == 1, "block_place hook is not inert with no mods");
        CHECK(mods_event_chat("a", "b", NULL) == 1, "chat hook is not inert with no mods");
    }
    /* The creative menu with no mods: no items and no tabs, so gui_inventory.c's loops over the mod list walk
     * nothing and its page count stays 1 - the twelve vanilla tabs on one page, exactly as before any of this.
     * This is the no-mods half of the parity bar; the other half is that no vanilla entry moved (check 4). */
    {
        const ModCreative *mc = mods_creative();
        CHECK(mc != NULL, "mods_creative() returned NULL");
        CHECK(mc && mc->item_count == 0, "%d mod items in creative before any mod loaded", mc ? mc->item_count : -1);
        CHECK(mc && mc->tab_count == 0, "%d mod creative tabs before any mod loaded", mc ? mc->tab_count : -1);
    }

    build_tree();
    mods_init(DIR_ROOT);

    /* 2. what loaded, and in what order */
    CHECK(mods_active(), "no mod loaded");
    CHECK(loaded("alpha"), "alpha did not load (its sandbox checks may have raised: %s)",
          failed_reason("alpha") ? failed_reason("alpha") : "no reason recorded");
    CHECK(loaded("beta"), "beta did not load");
    CHECK(loaded("thrower"), "thrower did not load");
    CHECK(!loaded("broken"), "a mod that raises while loading was treated as loaded");
    CHECK(!loaded("badtab"), "a mod naming a creative tab that does not exist was treated as loaded");
    CHECK(loaded("gamma"), "gamma did not load");
    CHECK(loaded("delta"), "delta did not load: %s", failed_reason("delta") ? failed_reason("delta") : "no reason recorded");
    CHECK(loaded("epsilon"), "epsilon did not load: %s", failed_reason("epsilon") ? failed_reason("epsilon") : "no reason recorded");
    CHECK(loaded("zeta"), "zeta did not load: %s", failed_reason("zeta") ? failed_reason("zeta") : "no reason recorded");
    CHECK(loaded("luaent"), "luaent did not load: %s", failed_reason("luaent") ? failed_reason("luaent") : "no reason recorded");
    CHECK(failed_reason("luaent_bad") && strstr(failed_reason("luaent_bad"), "16 states"),
          "a block of 32 states with no metadata mapping was not refused: \"%s\"",
          failed_reason("luaent_bad") ? failed_reason("luaent_bad") : "(loaded)");
    CHECK(loaded("rfour"), "rfour did not load: %s", failed_reason("rfour") ? failed_reason("rfour") : "no reason recorded");
    CHECK(loaded("luaev"), "luaev did not load: %s", failed_reason("luaev") ? failed_reason("luaev") : "no reason recorded");
    CHECK(loaded("luagui"), "luagui did not load: %s", failed_reason("luagui") ? failed_reason("luagui") : "no reason recorded");
    CHECK(mods_count() == 11, "expected 11 mods loaded, got %d", mods_count());
    CHECK(load_index("alpha") < load_index("beta"), "beta loaded before the alpha it depends on");
    {
        const char *v = mods_version_at(load_index("alpha"));
        CHECK(v && !strcmp(v, "1.2.3"), "alpha's version is \"%s\", expected 1.2.3", v ? v : "(null)");
    }

    /* 3. every way a mod can fail to load is reported, by name, with a reason */
    CHECK(failed_reason("broken") != NULL, "the mod that raised while loading was not reported");
    CHECK(failed_reason("broken") && strstr(failed_reason("broken"), "init.lua"),
          "the load error does not name the file and line: \"%s\"",
          failed_reason("broken") ? failed_reason("broken") : "(none)");
    CHECK(failed_reason("orphan") != NULL, "a missing required dependency was not reported");
    CHECK(failed_reason("orphan") && strstr(failed_reason("orphan"), "nosuchmod"),
          "the missing-dependency message does not name it: \"%s\"", failed_reason("orphan"));
    CHECK(failed_reason("ring_a") != NULL && failed_reason("ring_b") != NULL, "a dependency cycle was not reported");
    CHECK(failed_reason("nomanifest") != NULL, "a directory with no mod.json was not reported");
    CHECK(failed_reason("badid") != NULL, "a mod.json with an unusable id was not reported");
    CHECK(failed_reason("noentry") != NULL, "a missing entry point was not reported");
    CHECK(failed_reason("badtab") && strstr(failed_reason("badtab"), "creative tab"),
          "an unknown creative tab was not reported as one: \"%s\"",
          failed_reason("badtab") ? failed_reason("badtab") : "(none)");

    /* 4. the registries. blocks_init and item_init are where the queued registrations become real objects. */
    blocks_init();
    item_init();
    {
        const Block *b = block_by_name("alpha:test_block");
        CHECK(b != NULL, "the mod block is not in the block registry");
        if (b) {
            CHECK(b->id >= MOD_BLOCK_ID_FIRST, "mod block id %d is inside vanilla's range", b->id);
            CHECK(b->hardness > 2.49f && b->hardness < 2.51f, "hardness is %f, expected 2.5", (double)b->hardness);
            CHECK(b->light_value == 7, "light value is %d, expected 7", b->light_value);
            CHECK(b->material == &MAT_IRON, "material is not iron");
            CHECK(b->state_count == 1, "a mod block has %d states, expected 1", b->state_count);
            /* the block's item form places it, like any vanilla ItemBlock */
            {
                const Item *bi = item_from_block(b);
                CHECK(bi && bi->id >= MOD_ITEM_ID_FIRST, "the block's item form is missing or inside vanilla's range");
                CHECK(bi && item_is_block_item(bi), "the block's item form is not an ItemBlock");
                CHECK(bi && bi->block == b, "the block item does not point back at its block");
            }
        }
        {
            const Item *it = item_by_name("alpha:test_item");
            CHECK(it != NULL, "the mod item is not in the item registry");
            CHECK(it && it->id >= MOD_ITEM_ID_FIRST, "mod item id is inside vanilla's range");
            CHECK(it && it->max_stack == 16, "max_stack is %d, expected 16", it ? it->max_stack : -1);
        }
        /* and nothing vanilla moved */
        CHECK(block_by_name("stone") && block_by_name("stone")->id == 1, "vanilla stone is no longer block 1");
        CHECK(item_by_name("minecraft:diamond") && item_by_name("minecraft:diamond")->id == 264,
              "vanilla diamond is no longer item 264");
        CHECK(item_by_name("alpha:nosuchitem") == NULL, "an unknown mod item resolved to something");
        /* Forge's item kinds, from Lua: each is the engine's tool, weapon, armour or food of those numbers */
        {
            const Item *pick = item_by_name("zeta:pick"), *blade = item_by_name("zeta:blade");
            const Item *cap = item_by_name("zeta:cap"), *pie = item_by_name("zeta:pie"), *charm = item_by_name("zeta:charm");
            CHECK(pick && pick->kind == ITEM_TOOL && pick->tool_level == 3 && pick->efficiency > 8.9f && pick->max_damage == 777
                  && pick->max_stack == 1, "zeta:pick is not a level 3 pickaxe of 777 uses");
            if (pick) {
                ItemStack s = stack_make(pick->id, 1, 0), d = stack_make(264, 1, 0), g = stack_make(266, 1, 0);
                ItemAttrMod m[8];
                int n = stack_attribute_modifiers(&s, EQ_MAINHAND, m, 8), dmg = -1;
                /* HashMultimap order: attack speed comes before attack damage */
                for (int k = 0; k < n; k++) if (!strcmp(m[k].attr, "generic.attackDamage")) dmg = k;
                CHECK(n == 2 && dmg >= 0 && m[dmg].amount > 4.99 && m[dmg].amount < 5.01,
                      "zeta:pick's main hand modifiers are wrong (%d)", n);
                CHECK(stack_destroy_speed(&s, BS_MAKE(1, 0)) > 8.9f, "zeta:pick does not mine stone at its efficiency");
                CHECK(stack_can_harvest(&s, BS_MAKE(49, 0)), "a level 3 pickaxe cannot harvest obsidian");
                CHECK(item_mod_repairable(&s, &d) == 1 && item_mod_repairable(&s, &g) == 0, "zeta:pick's repair material");
            }
            CHECK(blade && blade->kind == ITEM_TOOL && blade->attack_damage > 7.99f && blade->attack_damage < 8.01f,
                  "zeta:blade is not a sword of 8 attack damage");
            CHECK(cap && cap->kind == ITEM_ARMOR && cap->armor_slot == 3 && cap->armor_amount == 4,
                  "zeta:cap is not a helmet of 4 points");
            CHECK(cap && item_armor_texture(cap) && !strcmp(item_armor_texture(cap), "zeta:zinc"), "zeta:cap's texture");
            if (cap) {
                ItemStack s = stack_make(cap->id, 1, 0);
                CHECK(equipment_slot_for_stack_test(&s) == EQ_HEAD, "zeta:cap is not worn on the head");
            }
            CHECK(pie && pie->kind == ITEM_FOOD && pie->food_amount == 7 && item_eat_ticks(pie) == 16, "zeta:pie's food values");
            CHECK(charm && charm->max_damage == 50, "zeta:charm's durability is %d", charm ? charm->max_damage : -1);
            CHECK(item_by_name("zeta:both") == NULL, "an item of two kinds was registered");
        }
        /* the rest of Forge's game events, through the Lua handlers zeta registered */
        {
            static Entity fake;
            static World fake_world;
            memset(&fake, 0, sizeof fake);
            fake.kind = ENT_OTHER;
            float dist = 4.0f, mult = 1.0f;
            CHECK(mods_event_living_fall(&fake, &dist, &mult) == 1 && dist > 7.99f && dist < 8.01f && mult > 0.49f && mult < 0.51f,
                  "living_fall's distance and multiplier came back as %f, %f", (double)dist, (double)mult);
            ItemStack *drops = xcalloc(2, sizeof *drops);
            int nd = 2;
            drops[0] = stack_make(3, 1, 0);
            drops[1] = stack_make(4, 5, 0);
            CHECK(mods_event_living_drops(&fake, "player", NULL, 0, 1, &drops, &nd) == 1, "living_drops was cancelled");
            CHECK(nd == 2 && drops && drops[0].id == 4 && drops[0].count == 5 && drops[1].id == 264 && drops[1].count == 2,
                  "living_drops' list came back wrong (%d stacks)", nd);
            for (int i = 0; i < nd; i++) stack_free(&drops[i]);
            free(drops);
            drops = xcalloc(1, sizeof *drops);
            nd = 1;
            drops[0] = stack_make(4, 1, 0);
            float chance = 1.0f;
            mods_event_harvest_drops(&fake_world, 1, 2, 3, 0, NULL, 0, 0, &chance, &drops, &nd);
            CHECK(nd == 1 && drops[0].id == 388 && drops[0].count == 3 && chance > 0.49f && chance < 0.51f,
                  "harvest_drops came back as %d stacks at chance %f", nd, (double)chance);
            for (int i = 0; i < nd; i++) stack_free(&drops[i]);
            free(drops);
            CHECK(mods_event_crop_grow_pre(&fake_world, 0, 0, 0, 0) == -1, "crop_grow_pre's DENY did not come back");
            CHECK(mods_event_player_sleep(&fake, 0, 64, 0) == 6, "player_sleep's NOT_SAFE did not come back");
            double tx = 1, ty = 2, tz = 3;
            float dmg = 5.0f;
            CHECK(mods_event_ender_teleport(&fake, &tx, &ty, &tz, &dmg) == 1 && ty > 11.9 && ty < 12.1 && dmg == 0.0f,
                  "ender_teleport's target / damage came back as %f / %f", ty, (double)dmg);
            float heal = 500.0f;
            CHECK(mods_event_living_heal(&fake, &heal) == 0, "a living_heal handler's cancellation did not hold");
            int instrument = 0, note = 1;
            CHECK(mods_event_note_play(&fake_world, 0, 0, 0, 0, &instrument, &note) == 1 && note == 24 && instrument == 3,
                  "note_play's note / instrument came back as %d / %d", note, instrument);
            float strength = 0.4f;
            double rx = 0.0, rz = 0.5;
            CHECK(mods_event_living_knockback(&fake, NULL, &strength, &rx, &rz) == 1 && strength == 0.0f && rx > 0.99,
                  "living_knockback's strength / ratio came back as %f / %f", (double)strength, rx);
            int deny = 0;
            CHECK(mods_event_block_click(&fake_world, &fake, 0, 0, 0, 1, &deny) == 1 && deny == 2,
                  "block_click's useItem DENY came back as %d", deny);
            fake.kind = ENT_ITEM;
            int extra = 6000;
            CHECK(mods_event_item_expire(&fake, &extra) == 0 && extra == 100, "item_expire came back as %d", extra);
            fake.kind = ENT_OTHER;
            ItemStack from = {0}, to = stack_make(276, 1, 0);
            mods_event_equipment_change(&fake, EQ_MAINHAND, &from, &to);
            g_reply[0] = 0;
            if (g_mods_command_hook) g_mods_command_hook("zeta", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL);
            CHECK(!strcmp(g_reply, "mainhand=minecraft:diamond_sword"), "equipment_change was seen as \"%s\"", g_reply);
            CHECK(mods_event_potion_applicable(&fake, EFF_POISON, 0, 100) == -1, "potion_applicable's DENY did not come back");
            CHECK(mods_event_potion_applicable(&fake, EFF_SPEED, 0, 100) == 0, "potion_applicable decided an effect it left alone");
            CHECK(mods_event_potion_remove(&fake, EFF_SPEED, 100, 2) == 0 && mods_event_potion_remove(&fake, EFF_SPEED, 100, 1) == 1,
                  "potion_remove's cancellation came back wrong");
            CHECK(!mods_listened(MOD_EV_CHUNK_LOAD), "an event nobody listens to is listened");
        }
        /* a Lua mob type's own behaviour, through the engine's hooks for a scripted entity */
        {
            const EntityType *imp = entity_type_by_name("zeta:imp");
            CHECK(imp && (imp->flags & ETF_SCRIPTED), "zeta:imp is not a scripted type");
            CHECK(imp && imp->loot_table && !strcmp(imp->loot_table, "zeta:entities/imp"), "zeta:imp's loot table is %s",
                  imp && imp->loot_table ? imp->loot_table : "(none)");
            CHECK(entity_type_by_name("gamma:test_golem") && !(entity_type_by_name("gamma:test_golem")->flags & ETF_SCRIPTED),
                  "a Lua mob with no behaviour of its own is scripted");
            if (imp && g_mods_entity_tick_hook && g_mods_entity_interact_hook && g_mods_entity_attack_from_hook) {
                static Entity ie, pe;
                static World iw;
                memset(&ie, 0, sizeof ie);
                memset(&pe, 0, sizeof pe);
                memset(&iw, 0, sizeof iw);
                ie.type = imp;
                ie.kind = ENT_OTHER;
                ie.world = &iw;
                pe.kind = ENT_OTHER;
                g_mods_entity_tick_hook(&ie);
                g_mods_entity_tick_hook(&ie);
                CHECK(g_mods_entity_interact_hook(&ie, &pe, 1) == 1, "zeta:imp's on_interact did not take the click");
                DamageSource fall = {0}, hit = {0};
                int r = 7;
                fall.name = "fall";
                hit.name = "generic";
                CHECK(g_mods_entity_attack_from_hook(&ie, &fall, 3.0f, &r) == 1 && r == 0, "zeta:imp's on_hurt did not refuse the fall");
                CHECK(g_mods_entity_attack_from_hook(&ie, &hit, 3.0f, &r) == 0, "zeta:imp's on_hurt decided a hit it left alone");
                iw.is_remote = 1;
                g_mods_entity_tick_hook(&ie);   /* the client's copy: on_tick is the server's */
                g_reply[0] = 0;
                if (g_mods_command_hook) g_mods_command_hook("imp", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL);
                CHECK(!strcmp(g_reply, "2,off_hand"), "zeta:imp's callbacks were seen as \"%s\"", g_reply);
            }
        }
        CHECK(item_by_name("nosuchmod:test_item") == NULL, "an item resolved under the wrong mod namespace");

        /* ItemStack.writeToNBT / Block.REGISTRY.getNameForObject write a ResourceLocation, "<namespace>:<path>".
         * A mod's registry name already carries its namespace, so only vanilla's bare ones take "minecraft:" -
         * putting it in front of every name wrote "minecraft:alpha:test_item" into playerdata and the chunk, an
         * id no vanilla or Forge client can resolve (and which /testfor and /give could not match either). */
        {
            const Item *mi = item_by_name("alpha:test_item");
            const Item *vi = item_by_name("minecraft:diamond");
            if (mi && vi) {
                ItemStack ms = stack_make(mi->id, 1, 0), vs = stack_make(vi->id, 1, 0);
                Nbt *mn = stack_to_nbt(&ms, NULL), *vn = stack_to_nbt(&vs, NULL);
                const char *mid = nbt_string(mn, "id", "?"), *vid = nbt_string(vn, "id", "?");
                CHECK(!strcmp(mid, "alpha:test_item"), "a mod item's NBT id is \"%s\"", mid);
                CHECK(!strcmp(vid, "minecraft:diamond"), "a vanilla item's NBT id is \"%s\"", vid);
                nbt_free(mn); nbt_free(vn);
                stack_free(&ms); stack_free(&vs);
            }
            const Block *mb = block_by_name("alpha:test_block");
            if (mb) {
                char bs[256];
                bs_to_string(mb->default_state, bs, sizeof bs);
                CHECK(!strncmp(bs, "alpha:test_block", 16), "a mod block state prints as \"%s\"", bs);
            }
        }
    }

    /* 4a. block states and behaviour: epsilon:lamp's two properties are eight states, each a metadata value */
    {
        const Block *b = block_by_name("epsilon:lamp");
        const ModBlockDef *d = b ? mods_block_def(b->id) : NULL;
        CHECK(b != NULL, "the block with properties was not registered");
        if (b) {
            char s[256];
            CHECK(b->state_count == 8, "the lamp has %d states, expected 8", b->state_count);
            CHECK(b->prop_count == 2 && !strcmp(b->props[0]->name, "facing") && !strcmp(b->props[1]->name, "lit"),
                  "the lamp's properties are not facing and lit, sorted");
            bs_to_string(b->default_state, s, sizeof s);
            CHECK(!strcmp(s, "epsilon:lamp[facing=east,lit=false]"), "the default state is %s", s);
            for (int m = 0; m < 16; m++) {
                BState st = block_state_from_legacy(b->id, m);
                int id = 0, back = block_state_to_legacy(st, &id);
                if (m < 8) CHECK(BS_INDEX(st) == m && back == m, "meta %d is state %d and back %d", m, BS_INDEX(st), back);
            }
            BState lit = bs_parse("epsilon:lamp[facing=west,lit=true]");
            CHECK(BS_ID(lit) == b->id, "a state of the lamp does not parse");
            CHECK(d && (d->callbacks & (MOD_BCB_PLACEMENT | MOD_BCB_ACTIVATED | MOD_BCB_POWER)) == (MOD_BCB_PLACEMENT | MOD_BCB_ACTIVATED | MOD_BCB_POWER),
                  "the lamp's behaviour bits are %x", d ? d->callbacks : 0);
            CHECK(d && !(d->callbacks & MOD_BCB_TICK), "the lamp claims an on_tick it does not have");
            CHECK(b->cls->can_provide_power(b, b->default_state), "a block with power does not provide power");
        }
        CHECK(block_by_name("epsilon:toomany") == NULL, "the block with 20 states was registered");
        /* the blockstate nobody wrote: every variant, turned for facing, the lit ones with their own model */
        {
            size_t len = 0;
            char *j = (char *)assets_load("minecraft", "blockstates/epsilon/lamp.json", &len);
            CHECK(j && strstr(j, "\"facing=east,lit=false\":{\"model\":\"epsilon/lamp\",\"y\":90}"),
                  "the generated blockstate is %s", j ? j : "(missing)");
            CHECK(j && strstr(j, "\"facing=north,lit=true\":{\"model\":\"epsilon/lamp__lamp_on\"}"),
                  "the lit variant has no model of its own: %s", j ? j : "(missing)");
            free(j);
            j = (char *)assets_load("minecraft", "models/block/epsilon/lamp__lamp_on.json", &len);
            CHECK(j && strstr(j, "blocks/epsilon/lamp_on"), "the per-variant model is %s", j ? j : "(missing)");
            free(j);
        }
    }

    /* 4a'. a block's tile entities belong to the front end that claimed them first: a second one naming the same
     * block (a Lua tile entity listing a Forge mod's machine) is refused rather than taking the tiles over */
    {
        const Block *b = block_by_name("alpha:test_block");
        ModTileProvider tp;
        memset(&tp, 0, sizeof tp);
        tp.load = tile_stub_load;
        tp.unload = tile_stub_unload;
        tp.save = tile_stub_save;
        int first = mods_tile_provider(&tp), second = mods_tile_provider(&tp);
        CHECK(b && first >= 0 && second >= 0, "no block or no room for two tile providers");
        if (b && first >= 0 && second >= 0) {
            mods_tile_block(b->id, 1, first);
            mods_tile_block(b->id, 1, second);
            CHECK(mods_tile_state_provider(b->default_state) == first, "a second front end took over the block's tiles (%d)",
                  mods_tile_state_provider(b->default_state));
        }
    }

    /* 4b. the creative menu. This is what the registries are for as far as a player is concerned: an item that
     * is registered but on no tab cannot be found in creative and cannot be obtained at all in survival, which
     * is how "the mod loaded but its items are not in the game" happens. mods_creative() is what
     * gui_inventory.c draws the extra tabs and their contents from. */
    {
        const ModCreative *mc = mods_creative();
        const Block *ab = block_by_name("alpha:test_block");
        const Item *block_item = ab ? item_from_block(ab) : NULL;
        const Item *test_item = item_by_name("alpha:test_item");
        const Item *hidden = item_by_name("alpha:hidden_item");
        int block_tab = -99, item_tab = -99, hidden_seen = 0;
        CHECK(mc->tab_count == 1, "expected one mod creative tab, got %d", mc->tab_count);
        if (mc->tab_count == 1) {
            CHECK(!strcmp(mc->tabs[0].id, "alpha"), "the mod tab id is \"%s\", expected alpha", mc->tabs[0].id);
            CHECK(!strcmp(mc->tabs[0].label, "Alpha Tab"), "the mod tab label is \"%s\"", mc->tabs[0].label);
            CHECK(block_item && mc->tabs[0].icon_item == block_item->id,
                  "the mod tab icon is item %d, expected the block item it named", mc->tabs[0].icon_item);
        }
        for (int i = 0; i < mc->item_count; i++) {
            if (block_item && mc->items[i].item_id == block_item->id) block_tab = mc->items[i].tab;
            if (test_item && mc->items[i].item_id == test_item->id) item_tab = mc->items[i].tab;
            if (hidden && mc->items[i].item_id == hidden->id) hidden_seen = 1;
        }
        /* no creative_tab given: the mod's own tab, which is MOD_TAB_FIRST + 0 here */
        CHECK(block_tab == MOD_TAB_FIRST, "the mod block is on creative tab %d, expected the mod's own (%d)",
              block_tab, MOD_TAB_FIRST);
        /* creative_tab = "tools": vanilla's tools tab, which is index 8 */
        CHECK(item_tab == 8, "the mod item is on creative tab %d, expected vanilla's tools (8)", item_tab);
        CHECK(mods_creative_vanilla_tab("tools") == 8, "\"tools\" does not resolve to vanilla tab 8");
        CHECK(mods_creative_vanilla_tab("hotbar") == -1, "\"hotbar\" is not an item tab and must not resolve");
        CHECK(mods_creative_vanilla_tab("nosuchtab") == -1, "an unknown tab name resolved");
        /* creative_tab = "none": registered, obtainable with /give, and in no tab - Forge's own default */
        CHECK(hidden != NULL, "the creative_tab = \"none\" item was not registered at all");
        CHECK(!hidden_seen, "an item with creative_tab = \"none\" is in the creative list");
        CHECK(mc->item_count == 2, "expected 2 mod items in creative, got %d", mc->item_count);
    }

    /* 5. the Lua side of the bus, using the handlers the mods themselves registered at load time - so this also
     * proves that sc.on wired a real listener into the C bus. Done before the C-only checks below, which clear
     * the listener table. alpha appends to every chat message and cancels a bedrock break at the highest
     * priority; thrower raises inside its tick handler. */
    {
        char *out = NULL;
        CHECK(mods_event_chat("Steve", "hello", &out) == 1, "alpha cancelled a chat message it should not have");
        CHECK(out && strstr(out, "hello (alpha) (delta)"), "the Lua chat handlers did not each rewrite the message the one "
              "before left (got \"%s\")", out ? out : "(no replacement)");
        CHECK(out && strstr(out, "(alpha)"), "the Lua chat handler did not replace the message (got \"%s\")",
              out ? out : "(no replacement)");
        free(out);
    }
    {
        BState bedrock = block_by_name("bedrock")->default_state;
        BState stone = block_by_name("stone")->default_state;
        CHECK(mods_event_block_break(NULL, NULL, 1, 2, 3, bedrock) == 0,
              "the Lua handler did not cancel a bedrock break");
        CHECK(mods_event_block_break(NULL, NULL, 1, 2, 3, stone) == 1,
              "the Lua handler cancelled a stone break it should have let through");
    }

    /* 6. the error boundary. thrower raises every tick; it must be named once, disabled, and the rest of the bus
     * must keep running - which is what the alpha chat handler below proves after three ticks. */
    mods_event_tick(0);
    mods_event_tick(1);
    mods_event_tick(0);
    {
        char *out = NULL;
        CHECK(mods_event_chat("Steve", "still here", &out) == 1, "the bus stopped after a handler raised");
        CHECK(out && strstr(out, "(alpha)"), "a raising handler in one mod silenced another mod's handler");
        free(out);
    }

    /* 6b. the rest of the API, through what delta registered while it loaded */
    {
        const Item *ti = item_by_name("alpha:test_item"), *stick = item_by_name("minecraft:stick");
        ItemStack grid[9], out;
        memset(grid, 0, sizeof grid);
        CHECK(ti && stick, "the items the recipes use are missing");
        if (ti && stick) {
            /* shaped, 2x2 in the corner of a 3x3 grid, with the ore name standing for alpha:test_item */
            grid[0] = stack_make(ti->id, 1, 0);
            grid[1] = stack_make(ti->id, 1, 0);
            grid[3] = stack_make(stick->id, 1, 0);
            CHECK(crafting_find(grid, 3, 3, &out) >= 0, "the mod's shaped recipe does not match");
            CHECK(out.id == item_by_name("minecraft:diamond")->id && out.count == 2,
                  "the shaped recipe made item %d x%d, expected 2 diamonds", out.id, out.count);
            stack_free(&out);
            for (int i = 0; i < 9; i++) stack_free(&grid[i]);
            memset(grid, 0, sizeof grid);
            /* shapeless, anywhere in the grid */
            grid[8] = stack_make(ti->id, 1, 0);
            grid[2] = stack_make(stick->id, 1, 0);
            grid[4] = stack_make(stick->id, 1, 0);
            CHECK(crafting_find(grid, 3, 3, &out) >= 0 && out.id == item_by_name("minecraft:emerald")->id,
                  "the mod's shapeless recipe does not make an emerald (got %d)", out.id);
            stack_free(&out);
            for (int i = 0; i < 9; i++) stack_free(&grid[i]);
            /* smelting, with its own count and experience */
            {
                ItemStack in = stack_make(ti->id, 1, 0), r = furnace_smelting_result(&in);
                CHECK(r.id == item_by_name("minecraft:nether_star")->id && r.count == 3,
                      "smelting the mod item made %d x%d", r.id, r.count);
                CHECK(furnace_smelting_xp(&r) > 0.49f && furnace_smelting_xp(&r) < 0.51f, "the smelting xp is %f",
                      (double)furnace_smelting_xp(&r));
                stack_free(&in);
                stack_free(&r);
            }
        }
    }
    /* 6b''. each mod recipe on its own, as the Forge layer's IRecipe stand-in for it asks (forge_ext.c
     * n_lua_recipe_craft): the definition as added, and that one recipe against a grid */
    {
        const Item *ti = item_by_name("alpha:test_item"), *stick = item_by_name("minecraft:stick");
        int shaped_i = -1, shapeless_i = -1, shaped, w, h, n, count;
        const char *res;
        const char *const *cells;
        for (int i = 0; crafting_mod_recipe_at(i, &shaped, &w, &h, &n, &res, &count, &cells); i++) {
            if (shaped && !strcmp(res, "minecraft:diamond") && w == 2 && h == 2 && n == 4 && count == 2 &&
                !strcmp(cells[0], "ore:ingotTest") && !strcmp(cells[2], "minecraft:stick") && !strcmp(cells[3], ""))
                shaped_i = i;
            if (!shaped && !strcmp(res, "minecraft:emerald") && n == 3) shapeless_i = i;
        }
        CHECK(shaped_i >= 0 && shapeless_i >= 0, "delta's recipes as added: shaped %d, shapeless %d", shaped_i, shapeless_i);
        if (ti && stick && shaped_i >= 0 && shapeless_i >= 0) {
            ItemStack grid[4], out;
            memset(grid, 0, sizeof grid);
            grid[0] = stack_make(ti->id, 1, 0);           /* a 2x2 grid: the shaped one, not the shapeless one */
            grid[1] = stack_make(ti->id, 1, 0);
            grid[2] = stack_make(stick->id, 1, 0);
            CHECK(crafting_mod_recipe_match(shaped_i, grid, 2, 2, &out) && out.id == item_by_name("minecraft:diamond")->id &&
                  out.count == 2, "the shaped recipe on its own made %d x%d", out.id, out.count);
            stack_free(&out);
            CHECK(!crafting_mod_recipe_match(shapeless_i, grid, 2, 2, &out) && stack_empty(&out),
                  "the shapeless recipe matched the shaped one's grid");
            for (int i = 0; i < 4; i++) stack_free(&grid[i]);
        }
    }
    /* 6b'. the two front ends share the ore dictionary: an entry made after the recipes were built (the Forge layer
     * hands over Forge's OreDictionary - IndustrialCraft's copper ingot - once its mods have loaded, after the Lua
     * ones) is taken by a recipe that names the ore, as Forge's OreIngredient reads the live list; and the layer is
     * told of every new entry, for the other direction */
    {
        const Item *gold = item_by_name("minecraft:gold_ingot"), *stick = item_by_name("minecraft:stick");
        ItemStack grid[9], out;
        memset(grid, 0, sizeof grid);
        g_ore_seen[0] = 0;
        g_oredict_added_hook = ore_seen;
        oredict_register("ingotTest", "minecraft:gold_ingot");
        g_oredict_added_hook = NULL;
        CHECK(!strcmp(g_ore_seen, "ingotTest=minecraft:gold_ingot"), "the ore dictionary hook saw \"%s\"", g_ore_seen);
        CHECK(oredict_count("ingotTest") == 2, "ingotTest has %d entries", oredict_count("ingotTest"));
        if (gold && stick) {
            grid[0] = stack_make(gold->id, 1, 0);
            grid[1] = stack_make(gold->id, 1, 0);
            grid[3] = stack_make(stick->id, 1, 0);
            CHECK(crafting_find(grid, 3, 3, &out) >= 0 && out.id == item_by_name("minecraft:diamond")->id,
                  "a recipe built before the ore entry does not take the item registered under it later (got %d)", out.id);
            stack_free(&out);
            for (int i = 0; i < 9; i++) stack_free(&grid[i]);
        }
    }
    /* who has a command of a name: vanilla's (and the engine's own), a Lua mod's, nobody's - the Forge layer asks,
     * and says so when a Forge mod's command of the same name would hide a Lua mod's */
    {
        const char *o = commands_owner("give");
        CHECK(o && !strcmp(o, "minecraft"), "/give belongs to \"%s\"", o ? o : "(nobody)");
        o = commands_owner("delta_op");
        CHECK(o && !strcmp(o, "delta"), "/delta_op belongs to \"%s\"", o ? o : "(nobody)");
        CHECK(commands_owner("nosuchcommand") == NULL, "an unknown command has an owner");
    }
    {
        size_t len = 0;
        char *cfg = (char *)file_read(DIR_ROOT "/config/delta.cfg", &len);
        CHECK(cfg && strstr(cfg, "answer=42") && strstr(cfg, "greeting=hi"), "delta.cfg is \"%s\"", cfg ? cfg : "(missing)");
        free(cfg);
    }
    {
        char *state[1] = {"state"}, *fail[1] = {"fail"};
        g_reply[0] = 0;
        CHECK(g_mods_command_hook && g_mods_command_hook("delta", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL) == 1,
              "the mod command did not run");
        CHECK(!strcmp(g_reply, "hello Tester"), "the mod command replied \"%s\"", g_reply);
        g_mods_command_hook("delta", "Tester", NULL, NULL, 0, 1, state, reply, NULL);
        CHECK(!strcmp(g_reply, "fired=0"), "the scheduled task ran early (%s)", g_reply);
        mods_event_tick(1);
        mods_event_tick(1);
        g_mods_command_hook("delta", "Tester", NULL, NULL, 0, 1, state, reply, NULL);
        CHECK(!strcmp(g_reply, "fired=1"), "the task scheduled three ticks ahead did not run once (%s)", g_reply);
        char want[600];
        g_reply[0] = 0;
        CHECK(g_mods_command_hook("delta", "Tester", NULL, NULL, 0, 1, fail, reply, NULL) == 0,
              "a command that returned false succeeded");
        /* WrongUsageException(getUsage()): "Usage: /delta" in red, not silence */
        snprintf(want, sizeof want, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.usage", "/delta"));
        CHECK(!strcmp(g_reply, want), "a failed command said \"%s\", not its usage \"%s\"", g_reply, want);
        g_reply[0] = 0;
        CHECK(g_mods_command_hook("delta_op", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL) == 0,
              "a command needing permission 3 ran at permission 0");
        snprintf(want, sizeof want, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.permission"));
        CHECK(!strcmp(g_reply, want), "a refused command said \"%s\", not \"%s\"", g_reply, want);
        CHECK(g_mods_command_hook("delta_op", "Tester", NULL, NULL, 4, 0, NULL, reply, NULL) == 1 && !strcmp(g_reply, "op"),
              "a command needing permission 3 did not run at permission 4");
        CHECK(g_mods_command_hook("nosuchcommand", "Tester", NULL, NULL, 4, 0, NULL, reply, NULL) == -1,
              "an unknown command was claimed by a mod");
    }
    {
        float a = 3.0f, b = 3.0f;
        CHECK(mods_event_entity_hurt(NULL, "magic", NULL, &a) == 1 && a > 5.99f && a < 6.01f,
              "the hurt listener did not double magic damage (%f)", (double)a);
        CHECK(mods_event_entity_hurt(NULL, "generic", NULL, &b) == 1 && b > 2.99f && b < 3.01f,
              "the hurt listener changed generic damage (%f)", (double)b);
        CHECK(mods_event_command("Tester", "forbidden thing") == 0, "a vetoed command went ahead");
        CHECK(mods_event_command("Tester", "say hi") == 1, "an ordinary command was vetoed");
        CHECK(mods_event_command("Tester", "forbidden but allowed") == 1,
              "a listener that receives cancelled events could not un-cancel one");
    }

    /* 6c. the parity API from outside Lua: the coremod, a key, a channel, a chunk generator, capabilities, models */
    {
        char *core[1] = {"core"}, *key[1] = {"key"}, *cube[1] = {"cube"}, *mana[1] = {"mana"};
        g_mods_command_hook("eps", "Tester", NULL, NULL, 4, 1, core, reply, NULL);
        CHECK(!strcmp(g_reply, "true"), "the coremod's transformer did not rewrite epsilon's source (%s)", g_reply);
        g_mods_command_hook("eps", "Tester", NULL, NULL, 4, 1, key, reply, NULL);
        CHECK(!strcmp(g_reply, "36"), "the key binding for J has code %s, expected 36", g_reply);
        {
            /* the same name from the other front end: a binding of its own (with a warning), not epsilon's handle;
             * the same front end again: the same one */
            int lua = -1;
            for (int i = 0; i < g_options.key_count; i++) if (!strcmp(g_options.keys[i].name, "key.epsilon.test")) { lua = i; break; }
            int forge = mods_key_register("key.epsilon.test", "key.categories.misc", 37, "forge");
            int again = mods_key_register("key.epsilon.test", "key.categories.misc", 38, "forge");
            int lua_again = mods_key_register("key.epsilon.test", "key.categories.epsilon", 36, "lua:epsilon");
            CHECK(lua >= 0 && forge >= 0 && forge != lua, "a Forge binding named like a Lua one got handle %d (Lua's %d)", forge, lua);
            CHECK(again == forge, "the same Forge binding registered again got handle %d, not %d", again, forge);
            CHECK(lua_again == lua, "epsilon's binding registered again got handle %d, not %d", lua_again, lua);
            CHECK(mods_key_code(forge) == 37 && mods_key_code(lua) == 36, "the two bindings share a key code (%d, %d)",
                  mods_key_code(forge), mods_key_code(lua));
            int jump = -1;
            for (int i = 0; i < g_options.key_count; i++) if (!strcmp(g_options.keys[i].name, "key.jump")) { jump = i; break; }
            int vanilla = mods_key_register("key.jump", "key.categories.movement", 57, "lua:epsilon");
            CHECK(vanilla >= 0 && vanilla != jump, "a mod's binding named key.jump got vanilla's handle %d", vanilla);
        }
        g_mods_command_hook("eps", "Tester", NULL, NULL, 4, 1, cube, reply, NULL);
        CHECK(!strcmp(g_reply, "6 0.5"), "sc.models.cube made \"%s\", expected six quads, the top at y 0.5", g_reply);
        g_mods_command_hook("eps", "Tester", NULL, NULL, 4, 1, mana, reply, NULL);
        CHECK(!strcmp(g_reply, "6 5 1 false"), "the capabilities answered \"%s\", expected \"6 5 1 false\" "
              "(each owner its own copy of the default)", g_reply);
        CHECK(mods_channel_is_open("eps_ch"), "sc.net.channel did not open its channel");
        {
            static uint16_t primer[65536];
            uint8_t biomes[256];
            const Block *lamp = block_by_name("epsilon:lamp");
            memset(primer, 0, sizeof primer);
            memset(biomes, 255, sizeof biomes);
            CHECK(mods_chunk_generate("epsilon:slab", NULL, 0, 0, primer, biomes) == 1, "the Lua chunk generator did not run");
            CHECK(primer[(5 << 12) | (5 << 8) | 3] == (1 << 4), "the generator's fill left %d at 5,3,5", primer[(5 << 12) | (5 << 8) | 3]);
            CHECK(primer[(5 << 12) | (5 << 8) | 4] == 0, "the generator filled above y 3");
            if (lamp) {
                int id = 0, meta = block_state_to_legacy(bs_parse("epsilon:lamp[facing=north,lit=true]"), &id);
                CHECK(primer[(1 << 12) | (2 << 8) | 4] == ((id << 4) | meta), "chunk:set with properties wrote %d, expected %d",
                      primer[(1 << 12) | (2 << 8) | 4], (id << 4) | meta);
                /* the block spellings a replaced carver's chunk takes too (one binding): {name, {properties}} */
                CHECK(primer[(3 << 12) | (2 << 8) | 4] == ((id << 4) | meta), "chunk:set {name, properties} wrote %d, expected %d",
                      primer[(3 << 12) | (2 << 8) | 4], (id << 4) | meta);
            }
            CHECK(primer[(2 << 12) | (2 << 8) | 4] == ((1 << 4) | 3), "chunk:set \"name@meta\" wrote %d, expected %d",
                  primer[(2 << 12) | (2 << 8) | 4], (1 << 4) | 3);
            /* a generator's chunk passes over a property the block does not have, as it always did */
            CHECK(primer[(4 << 12) | (2 << 8) | 4] == (1 << 4), "chunk:set with an unknown property wrote %d, expected stone",
                  primer[(4 << 12) | (2 << 8) | 4]);
            CHECK(biomes[0] == 2 && biomes[1] == 255, "the generator's biomes are %d, %d", biomes[0], biomes[1]);
        }
    }

    /* r4: the Lua mods' side of the Forge layer's newest hooks */
    {
        /* Item.getEntityLifespan: a number, and the mod's function of the stack and the world */
        const Item *sl = item_by_name("rfour:short_lived"), *ct = item_by_name("rfour:counted");
        static World lw;
        memset(&lw, 0, sizeof lw);
        lw.dimension = -1;
        CHECK(sl && ct, "rfour's items are not registered");
        if (sl && ct) {
            ItemStack a = stack_make(sl->id, 1, 0), b = stack_make(ct->id, 3, 0), v = stack_make(1, 1, 0);
            CHECK(item_entity_lifespan(&a, &lw) == 1234, "entity_lifespan = 1234 gave %d", item_entity_lifespan(&a, &lw));
            CHECK(item_entity_lifespan(&b, &lw) == 100 + 30 - 1, "the entity_lifespan function gave %d", item_entity_lifespan(&b, &lw));
            CHECK(item_entity_lifespan(&v, &lw) == 6000, "a vanilla item's lifespan is %d", item_entity_lifespan(&v, &lw));
        }
        /* ChunkDataEvent: Save adds to the compound (twice: the counter goes up), Load reads it back */
        static World cw;
        memset(&cw, 0, sizeof cw);
        CHECK(g_mods_chunk_data_hook != NULL, "no chunk data hook");
        if (g_mods_chunk_data_hook) {
            Nbt *root = nbt_new(TAG_COMPOUND, "");
            Nbt *level = nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
            nbt_set_int(level, TAG_INT, "xPos", 5);
            nbt_set_int(root, TAG_INT, "rfour_gone", 1);
            g_mods_chunk_data_hook(&cw, 5, -7, root, 1);
            g_mods_chunk_data_hook(&cw, 5, -7, root, 1);
            const Nbt *rf = nbt_get(root, "rfour");
            CHECK(rf && nbt_int(rf, "saves", 0) == 2 && !strcmp(nbt_string(rf, "where", ""), "5,-7"),
                  "the save handler's data is not in the compound (saves %d)", rf ? (int)nbt_int(rf, "saves", 0) : -1);
            CHECK(!nbt_get(root, "rfour_gone"), "e.data.key = nil did not remove the key");
            /* through the bytes a region file holds */
            size_t len = 0;
            uint8_t *bytes = nbt_serialize(root, &len);
            Nbt *back = bytes ? nbt_parse(bytes, len) : NULL;
            free(bytes);
            CHECK(back != NULL, "the compound did not survive serialisation");
            if (back) g_mods_chunk_data_hook(&cw, 5, -7, back, 0);
            g_reply[0] = 0;
            if (g_mods_command_hook) g_mods_command_hook("rfour", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL);
            CHECK(!strncmp(g_reply, "2@5,-7 x=5|", 11), "the load handler read \"%s\"", g_reply);
            nbt_free(back);
            nbt_free(root);
            /* a client's world is not AnvilChunkLoader's: no event */
            cw.is_remote = 1;
            Nbt *r2 = nbt_new(TAG_COMPOUND, "");
            g_mods_chunk_data_hook(&cw, 0, 0, r2, 1);
            CHECK(!nbt_get(r2, "rfour"), "a client's chunk went through ChunkDataEvent.Save");
            nbt_free(r2);
        }
        /* RegistryEvent.MissingMappings: a registry at a time, getMappings the mod's own */
        CHECK(g_mods_missing_hook != NULL, "no missing mappings hook");
        if (g_mods_missing_hook) {
            WorldMissing m;
            memset(&m, 0, sizeof m);
            m.cap = 8;
            m.e = calloc(8, sizeof m.e[0]);
            const char *regs[4] = {"minecraft:items", "minecraft:items", "minecraft:potions", "minecraft:items"};
            const char *names[4] = {"rfour:old_item", "other:thing", "rfour:old_potion", "rfour:unanswered"};
            for (int i = 0; i < 4; i++) {
                snprintf(m.e[i].registry, sizeof m.e[i].registry, "%s", regs[i]);
                snprintf(m.e[i].name, sizeof m.e[i].name, "%s", names[i]);
                m.e[i].id = 4000 + i;
            }
            m.count = 4;
            g_mods_missing_hook(&m);
            CHECK(m.e[0].action == MISSING_REMAP && !strcmp(m.e[0].target, "rfour:new_item"), "the remap came back as %d %s",
                  m.e[0].action, m.e[0].target);
            CHECK(m.e[1].action == MISSING_DEFAULT && m.e[3].action == MISSING_DEFAULT, "an entry nobody answered changed");
            CHECK(m.e[2].action == MISSING_IGNORE, "the potion's ignore came back as %d", m.e[2].action);
            CHECK(world_missing_defaulted(&m) == 2, "%d entries left to ask about", world_missing_defaulted(&m));
            g_reply[0] = 0;
            if (g_mods_command_hook) g_mods_command_hook("rfour", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL);
            CHECK(strstr(g_reply, "|minecraft:items:3/2;minecraft:potions:1/1;|") != NULL, "the events were seen as \"%s\"", g_reply);
            free(m.e);
        }
        /* BabyEntitySpawnEvent: the child it was made with, another one by its id, or none */
        static Entity pa, pb, kid;
        memset(&pa, 0, sizeof pa); memset(&pb, 0, sizeof pb); memset(&kid, 0, sizeof kid);
        pa.id = 11; pb.id = 12; kid.id = 900;
        pa.kind = pb.kind = kid.kind = ENT_OTHER;
        Entity *child = &kid;
        int spawned = 0;
        CHECK(mods_event_baby_spawn(&pa, &pb, &child, &spawned) == 1 && child == &kid && !spawned,
              "a child the handler left alone changed");
        g_reply[0] = 0;
        if (g_mods_command_hook) g_mods_command_hook("rfour", "Tester", NULL, NULL, 0, 0, NULL, reply, NULL);
        CHECK(strstr(g_reply, "|900<12") != NULL, "baby_spawn saw \"%s\"", g_reply);
        kid.id = 903;
        child = &kid;
        mods_event_baby_spawn(&pa, &pb, &child, &spawned);
        CHECK(child == NULL, "e.child = nil left a child");
        kid.id = 901;
        child = &kid;
        mods_event_baby_spawn(&pa, &pb, &child, &spawned);
        CHECK(child == NULL && !spawned, "a child id that names no entity in the world was taken (%p)", (void *)child);
    }

    luaevents_checks();   /* [luaevents] before the Lua registrations go */
    luagui_checks();      /* [luagui] */

    /* 7. the bus from C: priority order, and a cancelled event stops at the first listener that did not ask for
     * cancelled events. This clears the Lua registrations, so it comes last. */
    mods_listeners_clear();
    mods_listen(MOD_EV_PLAYER_JOIN, MOD_PRIO_LOW, 0, l_low, NULL);
    mods_listen(MOD_EV_PLAYER_JOIN, MOD_PRIO_HIGHEST, 0, l_high, NULL);
    mods_listen(MOD_EV_PLAYER_JOIN, MOD_PRIO_NORMAL, 0, l_normal, NULL);
    g_order[0] = 0;
    mods_event_player_join("Steve");
    CHECK(!strcmp(g_order, "HNL"), "listeners ran in order \"%s\", expected HNL", g_order);

    mods_listeners_clear();
    mods_listen(MOD_EV_BLOCK_BREAK, MOD_PRIO_HIGH, 0, l_cancel, NULL);
    mods_listen(MOD_EV_BLOCK_BREAK, MOD_PRIO_NORMAL, 0, l_after, NULL);
    mods_listen(MOD_EV_BLOCK_BREAK, MOD_PRIO_LOW, 1, l_after_cancelled, NULL);
    g_order[0] = 0;
    CHECK(mods_event_block_break(NULL, NULL, 1, 2, 3, 0) == 0, "a cancelled break event reported \"go ahead\"");
    CHECK(!strcmp(g_order, "Cc"), "cancellation delivered \"%s\", expected Cc "
                                 "(the normal listener must be skipped, the opted-in one must still run)", g_order);

    /* an event that is not cancellable ignores a listener that sets cancelled */
    mods_listeners_clear();
    mods_listen(MOD_EV_TICK, MOD_PRIO_NORMAL, 0, l_cancel, NULL);
    {
        ModEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MOD_EV_TICK;
        CHECK(mods_fire(&ev) == 1, "a non-cancellable event was cancelled");
    }

    /* a chat listener that replaces the whole line (Forge's ServerChatEvent.setComponent, forge_ext.c) hands it
     * back through mods_event_chat_ex; mods_event_chat drops it */
    mods_listeners_clear();
    mods_listen(MOD_EV_CHAT, MOD_PRIO_NORMAL, 0, l_chat_line, NULL);
    {
        char *text = NULL, *line = NULL;
        CHECK(mods_event_chat_ex("Steve", "hello", &text, &line) == 1, "a chat event with a new line was cancelled");
        CHECK(line && !strcmp(line, "{\"text\":\"[Steve] hello\"}"), "the replaced line came back as %s", line ? line : "(null)");
        CHECK(text == NULL, "a replaced line also gave a replaced text");
        free(line);
        free(text);
        CHECK(mods_event_chat("Steve", "hello", &text) == 1 && text == NULL, "mods_event_chat returned a text");
    }

    /* ---- the entity, dimension and screen registries ---- */
    {
        const EntityType *t = entity_type_by_name("gamma:test_golem");
        const EntityType *base = entity_type_by_name("villager_golem");
        const ModDimensionDef *dim;
        const ModGuiDef *gui;
        CHECK(t != NULL, "the mod entity type is not in EntityList");
        if (t && base) {
            CHECK(t->legacy_id >= MOD_ENTITY_ID_FIRST, "a mod entity took a legacy id below %d (%d)",
                  MOD_ENTITY_ID_FIRST, t->legacy_id);
            CHECK(t->legacy_id != base->legacy_id, "the mod entity took its base type's legacy id");
            CHECK(t->width > 1.39f && t->width < 1.41f, "the mod entity's width is %f", (double)t->width);
            CHECK(t->vt == base->vt || t->vt != NULL, "the mod entity has no virtual table");
            /* the vanilla type it inherits from must be untouched */
            CHECK(base->width > 1.39f && base->width < 1.41f, "the base type's own width moved");
        }
        /* the ids handed out start above the three vanilla dimensions */
        /* gamma's, and [luaevents] luaev's skyland */
        CHECK(mods_dimension_count() >= 2, "expected two mod dimensions (and a Forge one), got %d", mods_dimension_count());
        dim = NULL;
        for (int i = 0; i < mods_dimension_count(); i++) if (!strcmp(mods_dimension_at(i)->mod, "gamma")) dim = mods_dimension_at(i);
        CHECK(dim != NULL && dim->id >= MOD_DIM_ID_FIRST, "a mod dimension took id %d", dim ? dim->id : -999);
        if (dim) {
            CHECK(mods_dimension_by_id(dim->id) == dim, "a mod dimension is not found by its id");
            CHECK(dim->generator == MOD_GEN_FLAT, "the dimension's generator is %d", dim->generator);
            CHECK(mods_dimension_by_id(0) == NULL, "the overworld came back as a mod dimension");
        }
        gui = mods_gui_find("gamma", "test_screen");
        CHECK(gui != NULL, "the mod screen is not registered");
        if (gui) {
            CHECK(gui->rows == 3, "the screen has %d rows", gui->rows);
            CHECK(gui->has_click, "the screen's on_click was not recorded");
            CHECK(mods_gui_at(gui->index) == gui, "the screen is not found by its index");
        }
    }

    /* [luaent] a block's shape, its states past the metadata, its comparator; stack capabilities; the handshake list */
    {
        const Block *pipe = block_by_name("luaent:pipe"), *wide = block_by_name("luaent:wide"), *mapped = block_by_name("luaent:mapped");
        CHECK(pipe && pipe->state_count == 8, "luaent:pipe has %d states, expected 8", pipe ? pipe->state_count : -1);
        if (pipe && pipe->state_count == 8) {
            /* properties by name: north, powered, south - the last varies fastest */
            BState plain = BS_MAKE(pipe->id, 0), north = BS_MAKE(pipe->id, 4), powered = BS_MAKE(pipe->id, 2);
            const BlockClass *c = pipe->cls;
            AABB bb = c->bounding_box(pipe, north, NULL, 0, 0, 0);
            CHECK(bb.minZ == 0.0 && bb.maxZ == 0.75 && bb.minX == 0.25, "the pipe's north box is %f..%f", bb.minZ, bb.maxZ);
            bb = c->bounding_box(pipe, plain, NULL, 0, 0, 0);
            CHECK(bb.minZ == 0.25, "the pipe's plain box starts at %f", bb.minZ);
            BoxList l = {0};
            c->add_collision_boxes(pipe, north, NULL, 10, 20, 30, aabb(0, 0, 0, 100, 100, 100), &l);
            CHECK(l.count == 2 && l.boxes[1].minZ == 30.0 && l.boxes[1].maxZ == 30.25,
                  "the pipe's north collision boxes: %d", l.count);
            free(l.boxes);
            memset(&l, 0, sizeof l);
            c->add_collision_boxes(pipe, plain, NULL, 10, 20, 30, aabb(0, 0, 0, 100, 100, 100), &l);
            CHECK(l.count == 1, "the pipe's plain collision boxes: %d", l.count);
            free(l.boxes);
            CHECK(!c->is_full_cube(pipe, plain) && !c->is_opaque_cube(pipe, plain), "the pipe is a full / opaque cube");
            CHECK(c->light_opacity(pipe, plain) == 3, "the pipe's light opacity is %d", c->light_opacity(pipe, plain));
            CHECK(c->face_shape(pipe, plain, NULL, 0, 0, 0, FACE_UP) == SHAPE_CENTER_SMALL &&
                  c->face_shape(pipe, plain, NULL, 0, 0, 0, FACE_NORTH) == SHAPE_UNDEFINED, "the pipe's face shapes");
            /* the metadata stores only powered */
            CHECK(c->meta_from_state(pipe, powered) == 1 && c->meta_from_state(pipe, north) == 0,
                  "the pipe's metadata: %d %d", c->meta_from_state(pipe, powered), c->meta_from_state(pipe, north));
            CHECK(c->state_from_meta(pipe, 1) == powered && c->state_from_meta(pipe, 0) == plain, "the pipe's states from metadata");
            CHECK(block_state_from_legacy(pipe->id, 1) == powered, "the chunk's state for the pipe's metadata 1");
            CHECK(c->has_comparator_output(pipe, plain) && c->comparator_output(pipe, plain, NULL, 0, 0, 0) == 7,
                  "the pipe's comparator output");
            /* getActualState, in a server world: asked of the mod each time */
            static World sw;
            memset(&sw, 0, sizeof sw);
            BState a = c->actual_state(pipe, powered, &sw, 1, 70, 1);
            CHECK(a == BS_MAKE(pipe->id, 2 + 4 + 1), "the pipe's actual state is index %d", BS_INDEX(a));
            a = c->actual_state(pipe, plain, &sw, 1, 10, 1);
            CHECK(a == north, "the pipe's actual state below 64 is index %d", BS_INDEX(a));
        }
        CHECK(wide && wide->state_count == 32, "luaent:wide has %d states", wide ? wide->state_count : -1);
        if (wide && wide->state_count == 32) {
            /* a=1 b=0 c=1 d=1 e=0: index 16 + 4 + 2 = 22; stored a, b, c -> metadata 5 */
            BState s = BS_MAKE(wide->id, 22);
            CHECK(wide->cls->meta_from_state(wide, s) == 5, "luaent:wide's metadata is %d", wide->cls->meta_from_state(wide, s));
            BState back = block_state_from_legacy(wide->id, 5);
            CHECK(BS_INDEX(back) == 20, "luaent:wide's chunk state for metadata 5 is index %d (unstored false)", BS_INDEX(back));
        }
        CHECK(mapped && mapped->state_count == 32, "luaent:mapped has %d states", mapped ? mapped->state_count : -1);
        if (mapped && mapped->state_count == 32) {
            /* facing (north south west east), half, hinge, open: east=3, upper, right, open -> to_meta 3 + 4 + 8 = 15 */
            BState s = BS_MAKE(mapped->id, 3 * 8 + 1 * 4 + 1 * 2 + 1);
            CHECK(mapped->cls->meta_from_state(mapped, s) == 15, "luaent:mapped's to_meta: %d", mapped->cls->meta_from_state(mapped, s));
            BState f = mapped->cls->state_from_meta(mapped, 6);   /* west, upper, closed, hinge at its default */
            CHECK(BS_INDEX(f) == 2 * 8 + 1 * 4, "luaent:mapped's from_meta(6) is index %d", BS_INDEX(f));
        }
        /* item stack capabilities: in the stack's tag while it lives, "ForgeCaps" beside it saved, and only the synced
         * ones over the wire */
        const Item *bat = item_by_name("luaent:battery");
        CHECK(bat != NULL, "luaent:battery is not registered");
        if (bat) {
            ItemStack st = stack_make(bat->id, 1, 0);
            char err[128];
            st.tag = commands_parse_snbt("{ForgeCaps:{\"luaent:charge\":{stored:5},\"luaent:secret\":{k:2}},display:{Name:\"B\"}}",
                                         err, sizeof err);
            Nbt *saved = stack_to_nbt(&st, NULL);
            const Nbt *fc = nbt_get(saved, "ForgeCaps"), *tag = nbt_get(saved, "tag");
            CHECK(fc && nbt_get(fc, "luaent:charge") && tag && !nbt_get(tag, "ForgeCaps"),
                  "a stack's capabilities are not saved as ForgeCaps beside its tag");
            ItemStack back = stack_from_nbt(saved);
            const Nbt *bc = back.tag ? nbt_get(back.tag, "ForgeCaps") : NULL;
            CHECK(bc && nbt_get(bc, "luaent:secret"), "a saved stack's ForgeCaps did not come back");
            CHECK(g_stack_share_tag_hook != NULL, "no share tag hook");
            if (g_stack_share_tag_hook) {
                Nbt *share = g_stack_share_tag_hook(&st);
                const Nbt *sc = share ? nbt_get(share, "ForgeCaps") : NULL;
                CHECK(sc && nbt_get(sc, "luaent:charge") && !nbt_get(sc, "luaent:secret") && nbt_get(share, "display"),
                      "the share tag keeps the wrong capabilities");
                nbt_free(share);
            }
            nbt_free(saved);
            stack_free(&back);
            stack_free(&st);
        }
        /* the Lua mods as FML's handshake presents them, and FML's version check over them */
        ModHandshakeEntry list[32];
        int n = mods_handshake_entries(list, 32), found = -1;
        for (int i = 0; i < n; i++) if (!strcmp(list[i].id, "luaent")) found = i;
        CHECK(found >= 0 && !strcmp(list[found].version, "2.1"), "luaent is not in the handshake list as 2.1");
        CHECK(mods_handshake_accepts("luaent", "2.5", 0) && !mods_handshake_accepts("luaent", "3.0", 0) &&
              !mods_handshake_accepts("luaent", NULL, 0), "luaent's acceptable remote versions [2.0,3.0)");
        CHECK(mods_handshake_accepts("alpha", "1.2.3", 1) && !mods_handshake_accepts("alpha", "1.2.4", 1),
              "an exact version is not what alpha accepts");
        char why[512];
        CHECK(mods_handshake_check(list, n, 1, why, sizeof why) == NULL, "a mod list matching ours was rejected: %s", why);
        CHECK(mods_handshake_check(list, 1, 1, why, sizeof why) != NULL && strstr(why, "missing"),
              "a short mod list was not rejected: %s", why);
    }

    /* the statistics a Forge mod's EntityPlayer.addStat / takeStat and StatisticsManagerServer reach (stats.c, the
     * forge stubs sweep): addStat counts, unlockAchievement sets, takeStat zeroes, readStat reads - here the local
     * player's table (p NULL), which is the one these calls use for a player no server serves */
    {
        const char *st = "stat.useItem.minecraft.apple";
        int was = stat_get_player(NULL, st);
        stat_add(NULL, st, 5);
        CHECK(stat_get_player(NULL, st) == was + 5, "stat_add then stat_get_player: %d", stat_get_player(NULL, st));
        stat_set_player(NULL, st, 42);
        CHECK(stat_get_player(NULL, st) == 42 && stat_get(st) == 42, "stat_set_player: %d", stat_get_player(NULL, st));
        stat_take(NULL, st);
        CHECK(stat_get_player(NULL, st) == 0, "stat_take left %d", stat_get_player(NULL, st));
        CHECK(stat_get_player(NULL, "stat.useItem.minecraft.never_counted") == 0, "a stat never counted reads non-zero");
    }

    mods_shutdown();
    CHECK(!mods_active(), "mods_active() is still set after shutdown");
    CHECK(mods_event_block_break(NULL, NULL, 0, 0, 0, 0) == 1, "the hooks are not inert again after shutdown");

    folder_checks();

    if (failures) printf("test_mods: %d failure(s)\n", failures);
    else printf("test_mods: all checks passed\n");
    return failures ? 1 : 0;
}

#endif /* SC_HAVE_LUA */
