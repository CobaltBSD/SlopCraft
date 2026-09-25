/* test_mods.c - headless checks for the Lua modding API (mods.c, mod_lua.c): the loader, the manifest, dependency
 * ordering and every way it can fail, the sandbox, the error boundary, the event bus (priorities, cancellation,
 * receive-cancelled, message replacement) and the block / item registries.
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

static void build_tree(void) {
    dir_create_all(DIR_ROOT "/mods");
    write_mod("alpha", "{\"id\":\"alpha\",\"name\":\"Alpha\",\"version\":\"1.2.3\"}", ALPHA_LUA);
    write_mod("beta", "{\"id\":\"beta\",\"version\":\"0.1\",\"dependencies\":[\"alpha\",\"absent?\"]}", BETA_LUA);
    write_mod("gamma", "{\"id\":\"gamma\",\"version\":\"1\"}", GAMMA_LUA);
    write_mod("broken", "{\"id\":\"broken\",\"version\":\"1\"}", BROKEN_LUA);
    write_mod("badtab", "{\"id\":\"badtab\",\"version\":\"1\"}", BADTAB_LUA);
    write_mod("thrower", "{\"id\":\"thrower\",\"version\":\"1\"}", THROWER_LUA);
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
    CHECK(mods_count() == 4, "expected 4 mods loaded, got %d", mods_count());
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
