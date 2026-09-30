/* test_mods.c - headless checks for the Lua modding API (mods.c, mod_lua.c, mod_lua_ext.c): the loader, the
 * manifest, dependency ordering and every way it can fail, the sandbox, the error boundary, the event bus
 * (priorities, cancellation, receive-cancelled, message replacement), the block / item registries, and what Forge
 * has beyond them: block states, block behaviour, coremods, key bindings, named channels, chunk generators,
 * capabilities and models.
 *
 * The mods it loads are written out into build/tmp/modtest/mods by the test itself, so nothing here depends on the
 * example mods in docs/examples/mods and a failure points at this file rather than at one of them. It reads no
 * assets and needs no window, and it runs from the project root rather than from build/ because the mods it
 * writes are addressed relative to the root.
 *
 * This is a test of the Lua API, so it is built with -DSC_HAVE_LUA and linked against LuaJIT. Compiled without
 * either, the whole body below compiles away to a main() that says so and passes - see the #ifndef.
 *
 * Usage: test_mods
 * Build (Git Bash, project root, after make):
 *   clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/game_nomain_mods.o && \
 *     clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include -DSC_HAVE_LUA \
 *     tests/test_mods.c $(ls src/[a-z]*.o src/forge/*.o 2>/dev/null | grep -v game.o) build/game_nomain_mods.o -o build/test_mods.exe \
 *     -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg \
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
    CHECK(mods_count() == 6, "expected 6 mods loaded, got %d", mods_count());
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
            }
            CHECK(biomes[0] == 2 && biomes[1] == 255, "the generator's biomes are %d, %d", biomes[0], biomes[1]);
        }
    }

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
        CHECK(mods_dimension_count() == 1, "expected one mod dimension, got %d", mods_dimension_count());
        dim = mods_dimension_at(0);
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

    mods_shutdown();
    CHECK(!mods_active(), "mods_active() is still set after shutdown");
    CHECK(mods_event_block_break(NULL, NULL, 0, 0, 0, 0) == 1, "the hooks are not inert again after shutdown");

    if (failures) printf("test_mods: %d failure(s)\n", failures);
    else printf("test_mods: all checks passed\n");
    return failures ? 1 : 0;
}

#endif /* SC_HAVE_LUA */
