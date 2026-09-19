/* test_commands.c - headless checks for the command system (commands.c): JsonToNBT / NBT toString, EntitySelector over
 * a hand-built entity set in an in-memory flat world (dir "" = nothing is written), CommandBase number / coordinate /
 * block-state parsing and the vanilla chat output (translation keys, red errors, usage wrapping) of the commands.
 * Usage: test_commands [root]   (root = directory containing assets; default "..")
 * Build (Git Bash, project root, after ./build.sh):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_commands.c $(ls build/obj/[a-z]*.o | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_commands.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 && (cd build && ./test_commands.exe ..) */
#include "../src/commands.h"
#include "../src/gui.h"
#include "../src/entity.h"
#include "../src/assets.h"
#include "../src/advancements.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-64s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

#define RED "\xC2\xA7" "c"
static Game *G;

static const char *last(void) { return G->chat_count ? G->chat[G->chat_count - 1].text : ""; }
static const char *line_back(int k) { return G->chat_count > k ? G->chat[G->chat_count - 1 - k].text : ""; }
/* runs a command and returns the last chat line (or "" when nothing was printed) */
static const char *run(const char *cmd) {
    G->chat_count = 0;                 /* the HUD chat keeps at most 100 lines */
    commands_execute(G, cmd);
    return G->chat_count ? last() : "";
}

/* ------------------------------------------------------------------ NBT */
static void test_snbt(void) {
    char err[256], buf[512];
    Nbt *t = commands_parse_snbt("{a:1b,b:2s,c:3,d:4L,e:1.5f,f:2.5d,g:3.5,h:\"x y\",i:[1,2],j:[I;1,2],k:[B;1b],l:{m:true},n:abc,o:1e5}", err, sizeof err);
    CHECK("JsonToNBT parses every tag type", t != NULL, "%s", err);
    if (t) {
        commands_nbt_to_string(t, buf, sizeof buf);
        CHECK("NBTTagCompound.toString", !strcmp(buf, "{a:1b,b:2s,c:3,d:4L,e:1.5f,f:2.5d,g:3.5d,h:\"x y\",i:[1,2],j:[I;1,2],k:[B;1B],l:{m:1b},n:\"abc\",o:\"1e5\"}"), "%s", buf);
        nbt_free(t);
    }
    t = commands_parse_snbt("{a:1", err, sizeof err);
    CHECK("missing brace -> Expected '}' but got '<EOF>'", !t && !strcmp(err, "Expected '}' but got '<EOF>' at: {a:1<--[HERE]"), "%s", err);
    t = commands_parse_snbt("{a:[1,2b]}", err, sizeof err);
    CHECK("mixed list -> Unable to insert", !t && !strcmp(err, "Unable to insert TAG_Byte into ListTag of type TAG_Int at: {a:[1,2b<--[HERE]"), "%s", err);
    t = commands_parse_snbt("{a:1} x", err, sizeof err);
    CHECK("trailing data", !t && strstr(err, "Trailing data found") == err, "%s", err);
    t = commands_parse_snbt("{:1}", err, sizeof err);
    CHECK("empty key", !t && strstr(err, "Expected non-empty key") == err, "%s", err);
    t = commands_parse_snbt("{a:300b}", err, sizeof err);
    CHECK("out of range byte stays a string", t && nbt_get(t, "a")->type == TAG_STRING, "");
    nbt_free(t);
    t = commands_parse_snbt("{\"q k\":\"a\\\"b\"}", err, sizeof err);
    commands_nbt_to_string(t, buf, sizeof buf);
    CHECK("quoted key and escape round trip", t && !strcmp(buf, "{\"q k\":\"a\\\"b\"}"), "%s", buf);
    nbt_free(t);
}

/* ------------------------------------------------------------------ world */
static Entity *zombie, *zombie2, *pig, *pig2;

static World *make_world(void) {
    World *w = world_create("", "cmdtest", 42, 1, "flat");
    for (int cx = -3; cx <= 3; cx++)
        for (int cz = -3; cz <= 3; cz++) world_get_chunk(w, cx, cz);
    for (int x = -40; x < 40; x++)
        for (int z = -40; z < 40; z++)
            for (int y = 4; y < 40; y++)
                if (!world_is_air(w, x, y, z)) world_set_air(w, x, y, z);
    for (int i = world_entity_count(w) - 1; i >= 0; i--) entity_set_dead(world_entity_at(w, i));
    world_remove_dead_entities(w);
    w->info.allow_commands = 1;
    return w;
}

static Entity *spawn(World *w, const char *name, double x, double y, double z, float yaw) {
    Entity *e = entity_summon(w, name, x, y, z);
    if (e) { entity_set_location_and_angles(e, x, y, z, yaw, 0.0f); e->rotationYawHead = yaw; }
    return e;
}

static int sel(const char *s, Entity **out) { return commands_match_entities(G, NULL, s, out, 64); }

static void test_selectors(void) {
    World *w = G->world;
    Player *p = G->player;
    entity_set_location_and_angles(&p->e, 0.5, 4.0, 0.5, 0.0f, 0.0f);
    zombie = spawn(w, "zombie", 3.5, 4, 0.5, 90.0f);     /* 3 blocks away */
    zombie2 = spawn(w, "zombie", 10.5, 4, 0.5, -90.0f);  /* 10 blocks */
    pig = spawn(w, "pig", -6.5, 4, 0.5, 180.0f);         /* 7 blocks */
    pig2 = spawn(w, "pig", 0.5, 4, 20.5, 45.0f);         /* 20 blocks */
    free(zombie2->custom_name);
    zombie2->custom_name = xstrdup("Bob");
    Nbt *tags = nbt_new(TAG_LIST, "Tags");
    Nbt *tg = nbt_new(TAG_STRING, NULL);
    free(tg->str);
    tg->str = xstrdup("marked");
    nbt_add(tags, tg);
    if (!pig->raw_nbt) pig->raw_nbt = nbt_new(TAG_COMPOUND, NULL);
    nbt_add(pig->raw_nbt, tags);
    CHECK("four mobs spawned", zombie && zombie2 && pig && pig2, "");

    Entity *o[64];
    int n;
    n = sel("@p", o);
    CHECK("@p = the player", n == 1 && o[0] == &p->e, "n=%d", n);
    n = sel("@a", o);
    CHECK("@a = the player", n == 1 && o[0] == &p->e, "n=%d", n);
    n = sel("@s", o);
    CHECK("@s = sender", n == 1 && o[0] == &p->e, "n=%d", n);
    n = sel("@e", o);
    CHECK("@e sorted by distance", n == 5 && o[0] == &p->e && o[1] == zombie && o[2] == pig && o[3] == zombie2 && o[4] == pig2, "n=%d", n);
    n = sel("@e[type=zombie]", o);
    CHECK("@e[type=zombie]", n == 2 && o[0] == zombie && o[1] == zombie2, "n=%d", n);
    n = sel("@e[type=!zombie]", o);
    CHECK("@e[type=!zombie] (player + pigs)", n == 3 && o[0] == &p->e && o[1] == pig && o[2] == pig2, "n=%d", n);
    n = sel("@e[type=minecraft:pig]", o);
    CHECK("@e[type=minecraft:pig]", n == 2, "n=%d", n);
    n = sel("@e[type=Pig]", o);
    CHECK("type is a lowercased ResourceLocation", n == 2, "n=%d", n);
    G->chat_count = 0;
    int before = G->chat_count;
    n = sel("@e[type=foo]", o);
    CHECK("invalid type -> no match + red message", n == 0 && G->chat_count == before + 1 && !strcmp(last(), RED "Entity type 'minecraft:foo' is invalid"), "%s", last());
    n = sel("@e[r=5]", o);
    CHECK("@e[r=5]", n == 2 && o[0] == &p->e && o[1] == zombie, "n=%d", n);
    n = sel("@e[rm=5,r=12]", o);
    CHECK("@e[rm=5,r=12]", n == 2 && o[0] == pig && o[1] == zombie2, "n=%d", n);
    n = sel("@e[r=2.5]", o);
    CHECK("non-integer r is ignored (MathHelper.getInt)", n == 5, "n=%d", n);
    n = sel("@e[c=2]", o);
    CHECK("@e[c=2] nearest two", n == 2 && o[0] == &p->e && o[1] == zombie, "n=%d", n);
    n = sel("@e[c=-1]", o);
    CHECK("@e[c=-1] farthest", n == 1 && o[0] == pig2, "n=%d", n);
    n = sel("@e[type=zombie,c=1]", o);
    CHECK("@e[type=zombie,c=1]", n == 1 && o[0] == zombie, "n=%d", n);
    n = sel("@e[name=Bob]", o);
    CHECK("@e[name=Bob] (custom name)", n == 1 && o[0] == zombie2, "n=%d", n);
    n = sel("@e[name=!Bob,type=zombie]", o);
    CHECK("@e[name=!Bob,type=zombie]", n == 1 && o[0] == zombie, "n=%d", n);
    n = sel("@e[name=Pig]", o);
    CHECK("@e[name=Pig] (translated entity name)", n == 2, "n=%d", n);
    n = sel("@e[tag=marked]", o);
    CHECK("@e[tag=marked]", n == 1 && o[0] == pig, "n=%d", n);
    n = sel("@e[tag=!marked]", o);
    CHECK("@e[tag=!marked]", n == 4, "n=%d", n);
    n = sel("@e[tag=]", o);
    CHECK("@e[tag=] (no tags)", n == 4, "n=%d", n);
    n = sel("@e[tag=!]", o);
    CHECK("@e[tag=!] (any tag)", n == 1 && o[0] == pig, "n=%d", n);
    n = sel("@e[x=10,y=4,z=0,dx=1,dy=1,dz=1]", o);
    CHECK("@e[x,y,z,dx,dy,dz] volume", n == 1 && o[0] == zombie2, "n=%d", n);
    n = sel("@e[x=-7,y=4,z=0,r=1]", o);
    CHECK("@e[x=-7,z=0,r=1] (x/z centred +0.5)", n == 1 && o[0] == pig, "n=%d", n);
    n = sel("@e[rym=80,ry=100]", o);
    CHECK("@e[rym=80,ry=100] yaw", n == 1 && o[0] == zombie, "n=%d", n);
    n = sel("@e[rym=170,ry=-170]", o);
    CHECK("@e[rym=170,ry=-170] wraps around 180", n == 1 && o[0] == pig, "n=%d", n);
    n = sel("@e[rxm=10]", o);
    CHECK("@e[rxm=10] pitch (nobody looks down)", n == 0, "n=%d", n);
    n = sel("@a[m=1]", o);
    CHECK("@a[m=1] creative player", n == (p->game_type == 1), "n=%d gt=%d", n, p->game_type);
    n = sel("@a[m=!sp]", o);
    CHECK("@a[m=!sp]", n == 1, "n=%d", n);
    n = sel("@e[m=0,type=zombie]", o);
    CHECK("m= only matches players", n == 0, "n=%d", n);
    p->xp_level = 7;
    n = sel("@a[lm=5,l=7]", o);
    CHECK("@a[lm=5,l=7]", n == 1, "n=%d", n);
    n = sel("@a[lm=8]", o);
    CHECK("@a[lm=8]", n == 0, "n=%d", n);
    n = sel("@a[score_kills_min=1]", o);
    CHECK("score_ without an objective matches nobody", n == 0, "n=%d", n);
    n = sel("@e[team=,type=pig]", o);
    CHECK("@e[team=] (no team) on living entities", n == 2, "n=%d", n);
    n = sel("@e[team=red]", o);
    CHECK("@e[team=red]", n == 0, "n=%d", n);
    n = sel("@r", o);
    CHECK("@r picks one player", n == 1 && o[0] == &p->e, "n=%d", n);
    n = sel("@r[type=pig]", o);
    CHECK("@r[type=pig] picks one pig", n == 1 && (o[0] == pig || o[0] == pig2), "n=%d", n);
    n = sel("@r[type=pig,c=5]", o);
    CHECK("@r[type=pig,c=5] shuffled pigs", n == 2, "n=%d", n);
    n = sel("@e[foo=1]", o);
    CHECK("invalid argument -> selector_argument", n == -1, "n=%d", n);
    n = sel("@e[]", o);
    CHECK("@e[] = @e", n == 5, "n=%d", n);
    n = sel("@q", o);
    CHECK("@q is not a selector", n == 0, "n=%d", n);
    n = commands_match_entities(G, pig, "@s[type=pig]", o, 64);
    CHECK("@s with another sender", n == 1 && o[0] == pig, "n=%d", n);
    n = commands_match_entities(G, pig, "@p", o, 64);
    CHECK("@p relative to the sender position", n == 1 && o[0] == &p->e, "n=%d", n);
    n = commands_match_entities(G, pig, "@e[c=1]", o, 64);
    CHECK("sender first when c=1 and it matches", n == 1 && o[0] == pig, "n=%d", n);
    run("/execute @e[type=pig] ~ ~ ~ tp ~ ~ ~");   /* no-op, just exercises expansion */
    CHECK("selector argument error message", !strcmp(run("/kill @e[bad=1]"), RED "Invalid selector argument: 'bad=1'"), "%s", last());
}

/* ------------------------------------------------------------------ commands */
static void test_commands(void) {
    World *w = G->world;
    Player *p = G->player;
    char msg[512];

    CHECK("unknown command", !strcmp(run("/foo"), RED "Unknown command. Try /help for a list of commands"), "%s", last());
    CHECK("usage error", !strcmp(run("/give"), RED "Usage: /give <player> <item> [amount] [data] [dataTag]"), "%s", last());

    /* gamemode */
    player_set_game_type(p, 0);
    CHECK("/gamemode 1", !strcmp(run("/gamemode 1"), "Your game mode has been updated to Creative Mode") && p->game_type == 1, "%s", last());
    CHECK("/gamemode 9 -> tooBig", !strcmp(run("gamemode 9"), RED "The number you have entered (9) is too big, it must be at most 3"), "%s", last());
    CHECK("/gamemode x -> invalid", !strcmp(run("gamemode x"), RED "'x' is not a valid number"), "%s", last());
    CHECK("/gamemode sp Player", !strcmp(run("gamemode sp Player"), "Your game mode has been updated to Spectator Mode") && p->game_type == 3, "%s", last());
    CHECK("/gamemode c Nobody", !strcmp(run("gamemode c Nobody"), RED "Player 'Nobody' cannot be found"), "%s", last());
    run("gamemode creative");

    /* time / weather / difficulty / gamerule */
    CHECK("/time set day", !strcmp(run("time set day"), "Set the time to 1000") && w->info.world_time == 1000, "%s", last());
    run("time add 500");
    CHECK("/time query daytime", !strcmp(run("time query daytime"), "Time is 1500") && commands_last_stat(4) == 1500, "%s", last());
    CHECK("/time set -1", !strcmp(run("time set -1"), RED "The number you have entered (-1) is too small, it must be at least 0"), "%s", last());
    CHECK("/time foo", !strcmp(run("time foo"), RED "Usage: /time <set|add|query> <value>"), "%s", last());
    CHECK("/weather rain 100", !strcmp(run("weather rain 100"), "Changing to rainy weather") && w->info.raining && w->info.rain_time == 2000, "%s", last());
    CHECK("/weather clear", !strcmp(run("weather clear"), "Changing to clear weather") && !w->info.raining, "%s", last());
    run("toggledownfall");
    CHECK("/toggledownfall", w->info.raining == 1 && !strcmp(last(), "Toggled downfall"), "%s", last());
    CHECK("/difficulty hard", !strcmp(run("difficulty h"), "Set game difficulty to Hard") && w->info.difficulty == 3, "%s", last());
    CHECK("/gamerule keepInventory true", !strcmp(run("gamerule keepInventory true"), "Game rule keepInventory has been updated to true"), "%s", last());
    CHECK("/gamerule keepInventory (query)", !strcmp(run("gamerule keepInventory"), "keepInventory = true") && commands_last_stat(4) == 1, "%s", last());
    CHECK("/gamerule keepInventory maybe", !strcmp(run("gamerule keepInventory maybe"), RED "'maybe' is not true or false"), "%s", last());
    CHECK("/gamerule nope", !strcmp(run("gamerule nope"), RED "No game rule called 'nope' is available"), "%s", last());
    run("gamerule myRule hello world");
    CHECK("custom gamerule with spaces", !strcmp(run("gamerule myRule"), "myRule = hello world"), "%s", last());
    run("gamerule");
    CHECK("/gamerule lists (joinNiceString)", strstr(last(), "announceAdvancements, commandBlockOutput,") == last() && strstr(last(), " and spectatorsGenerateChunks"), "%.60s", last());
    CHECK("/seed", !strcmp(run("seed"), "Seed: 42"), "%s", last());

    /* give / clear / xp / effect / enchant / replaceitem */
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    p->current_item = 0;
    CHECK("/give Player stone 5", !strcmp(run("give Player stone 5"), "Given [Stone] * 5 to Player") && p->main[0].id == 1 && p->main[0].count == 5, "%s", last());
    CHECK("/give Player stone 65 -> tooBig", !strcmp(run("give Player stone 65"), RED "The number you have entered (65) is too big, it must be at most 64"), "%s", last());
    CHECK("/give Player nothing", !strcmp(run("give @p nothing"), RED "There is no such item with name minecraft:nothing"), "%s", last());
    CHECK("/give with tag error", strstr(run("give @p stone 1 0 {a:"), RED "Data tag parsing failed: Expected value at: {a:<--[HERE]") != NULL, "%s", last());
    run("give @p diamond_sword 1 0 {display:{Name:\"Blade\"}}");
    CHECK("/give with dataTag", p->main[1].id == 276 && p->main[1].tag && !strcmp(last(), "Given [Blade] * 1 to Player"), "%s", last());
    CHECK("/clear Player stone -1 0 (testing)", !strcmp(run("clear Player stone -1 0"), "Player has 5 items that match the criteria") && p->main[0].count == 5, "%s", last());
    CHECK("/clear Player stone -1 2", !strcmp(run("clear Player stone -1 2"), "Cleared the inventory of Player, removing 2 items") && p->main[0].count == 3, "%s", last());
    CHECK("/clear Player dirt", !strcmp(run("clear Player dirt"), RED "Could not clear the inventory of Player, no items to remove"), "%s", last());
    p->current_item = 1;
    CHECK("/enchant Player sharpness 3", !strcmp(run("enchant Player sharpness 3"), "Enchanting succeeded"), "%s", last());
    CHECK("/enchant twice -> cantCombine", !strcmp(run("enchant Player 16 2"), RED "Sharpness II can't be combined with Sharpness III"), "%s", last());
    CHECK("/enchant level too big", !strcmp(run("enchant Player sharpness 9"), RED "The number you have entered (9) is too big, it must be at most 5"), "%s", last());
    CHECK("/enchant unknown", !strcmp(run("enchant Player foo"), RED "There is no such enchantment with ID foo"), "%s", last());
    p->current_item = 5;
    CHECK("/enchant without item", !strcmp(run("enchant Player sharpness"), RED "The target doesn't hold an item"), "%s", last());
    p->current_item = 0;
    CHECK("/enchant stone -> cantEnchant", !strcmp(run("enchant Player sharpness"), RED "The selected enchantment can't be added to the target item"), "%s", last());
    p->xp_level = 0;
    CHECK("/xp 5L", !strcmp(run("xp 5L"), "Given 5 levels to Player") && p->xp_level == 5, "%s", last());
    CHECK("/xp -2L", !strcmp(run("xp -2L Player"), "Taken 2 levels from Player") && p->xp_level == 3, "%s", last());
    CHECK("/xp -1", !strcmp(run("xp -1"), RED "Cannot give player negative experience points"), "%s", last());
    CHECK("/effect Player speed 10 1", !strcmp(run("effect Player speed 10 1"), "Given Speed (ID 1) * 1 to Player for 10 seconds") && entity_potion_amplifier(&p->e, EFF_SPEED) == 1, "%s", last());
    CHECK("/effect Player 99", !strcmp(run("effect Player 99"), RED "There is no such mob effect with ID 99"), "%s", last());
    CHECK("/effect Player speed 0 (remove)", !strcmp(run("effect Player speed 0"), "Took Speed from Player") && entity_potion_amplifier(&p->e, EFF_SPEED) < 0, "%s", last());
    CHECK("/effect Player clear (none)", !strcmp(run("effect Player clear"), RED "Couldn't take any effects from Player as they do not have any"), "%s", last());
    CHECK("/replaceitem entity Player slot.hotbar.8 apple 3", !strcmp(run("replaceitem entity Player slot.hotbar.8 apple 3"), "Replaced slot slot.hotbar.8 with 3 * [Apple]") && p->main[8].id == 260 && p->main[8].count == 3, "%s", last());
    CHECK("/replaceitem slot.armor.feet diamond_helmet -> failed", !strcmp(run("replaceitem entity @p slot.armor.feet diamond_helmet"), RED "Could not replace slot slot.armor.feet with 1 * [Diamond Helmet]"), "%s", last());
    CHECK("/replaceitem bad slot", !strcmp(run("replaceitem entity @p slot.nope apple"), RED "'slot.nope' is not a valid parameter"), "%s", last());
    run("replaceitem entity @e[type=zombie,c=1] slot.armor.head stone");
    CHECK("/replaceitem on a mob (any item fits the head)", entity_equipment(zombie, EQ_HEAD)->id == 1, "%s", last());

    /* blocks: setblock / fill / clone / testforblock / testforblocks / blockdata */
    CHECK("/setblock 5 4 5 stone", !strcmp(run("setblock 5 4 5 stone"), "Block placed") && BS_ID(world_get_state(w, 5, 4, 5)) == 1 && commands_last_stat(1) == 1, "%s", last());
    CHECK("/setblock same -> noChange", !strcmp(run("setblock 5 4 5 stone"), RED "The block couldn't be placed"), "%s", last());
    CHECK("/setblock keep", !strcmp(run("setblock 5 4 5 dirt 0 keep"), RED "The block couldn't be placed"), "%s", last());
    CHECK("/setblock y 300", !strcmp(run("setblock 5 300 5 stone"), RED "The number you have entered (300.00) is too big, it must be at most 256"), "%s", last());
    CHECK("/setblock stone 16 -> tooBig", !strcmp(run("setblock 5 4 5 stone 16"), RED "The number you have entered (16) is too big, it must be at most 15"), "%s", last());
    CHECK("/setblock bad state", !strcmp(run("setblock 5 4 5 stone color=red"), RED "'color=red' is not a state for block minecraft:stone"), "%s", last());
    run("setblock 6 4 5 wool color=red");
    CHECK("/setblock with state name", world_get_state(w, 6, 4, 5) == block_state_from_legacy(35, 14), "state %u", world_get_state(w, 6, 4, 5));
    run("setblock 7 4 5 stone 1");
    CHECK("/setblock with data value", world_get_state(w, 7, 4, 5) == block_state_from_legacy(1, 1), "");
    CHECK("/setblock unknown block", !strcmp(run("setblock 7 4 5 nope"), RED "There is no such block with name minecraft:nope"), "%s", last());
    entity_set_location_and_angles(&p->e, 0.5, 4.0, 0.5, 0.0f, 0.0f);
    run("setblock ~2 ~ ~ glass");
    CHECK("/setblock relative ~", BS_ID(world_get_state(w, 2, 4, 0)) == 20, "");
    CHECK("/fill 10 4 10 12 6 12 stone", !strcmp(run("fill 10 4 10 12 6 12 stone"), "27 blocks filled") && commands_last_stat(1) == 27, "%s", last());
    CHECK("/fill hollow counts only the shell", !strcmp(run("fill 10 4 10 12 6 12 glass 0 hollow"), "26 blocks filled") && world_is_air(w, 11, 5, 11), "%s", last());
    CHECK("/fill replace filter", !strcmp(run("fill 10 4 10 12 6 12 dirt 0 replace glass"), "26 blocks filled"), "%s", last());
    CHECK("/fill outline on unchanged shell -> failed", !strcmp(run("fill 10 4 10 12 6 12 dirt 0 outline"), RED "No blocks filled"), "%s", last());
    CHECK("/fill too big", !strcmp(run("fill 0 4 0 40 40 40 stone"), RED "Too many blocks in the specified area (62197 > 32768)"), "%s", last());
    CHECK("/testforblock", !strcmp(run("testforblock 10 4 10 dirt"), "Successfully found the block at 10, 4, 10"), "%s", last());
    CHECK("/testforblock wrong block", !strcmp(run("testforblock 10 4 10 stone"), RED "The block at 10, 4, 10 is Dirt (expected: Stone)"), "%s", last());
    CHECK("/testforblock wrong data", !strcmp(run("testforblock 10 4 10 dirt 2"), RED "The block at 10, 4, 10 had the data value of 0 (expected: 2)"), "%s", last());
    CHECK("/clone", !strcmp(run("clone 10 4 10 12 6 12 20 4 20"), "27 blocks cloned") && BS_ID(world_get_state(w, 20, 4, 20)) == 3 && world_is_air(w, 21, 5, 21), "%s", last());
    CHECK("/testforblocks equal", !strcmp(run("testforblocks 10 4 10 12 6 12 20 4 20"), "27 blocks compared"), "%s", last());
    run("setblock 21 5 21 stone");
    CHECK("/testforblocks different", !strcmp(run("testforblocks 10 4 10 12 6 12 20 4 20"), RED "Source and destination are not identical"), "%s", last());
    CHECK("/clone overlap", !strcmp(run("clone 10 4 10 12 6 12 11 4 11"), RED "Source and destination can not overlap"), "%s", last());
    CHECK("/clone masked move", !strcmp(run("clone 10 4 10 12 6 12 30 4 30 masked move"), "26 blocks cloned") && world_is_air(w, 10, 4, 10) && BS_ID(world_get_state(w, 30, 4, 30)) == 3, "%s", last());
    run("setblock 0 4 5 chest");
    CHECK("/blockdata on a chest", strstr(run("blockdata 0 4 5 {CustomName:\"Box\"}"), "Block data updated to: {") == last() && strstr(last(), "CustomName:\"Box\""), "%s", last());
    CHECK("/blockdata unchanged", strstr(run("blockdata 0 4 5 {CustomName:\"Box\"}"), RED "The data tag did not change: {") == last(), "%s", last());
    CHECK("/blockdata not a tile", !strcmp(run("blockdata 5 4 5 {a:1}"), RED "The target block is not a data holder block"), "%s", last());
    CHECK("/replaceitem block chest", !strcmp(run("replaceitem block 0 4 5 slot.container.3 diamond 2"), "Replaced slot slot.container.3 with 2 * [Diamond]"), "%s", last());
    CHECK("/testforblock chest with NBT", !strcmp(run("testforblock 0 4 5 chest -1 {Items:[{Slot:3b,id:\"minecraft:diamond\"}]}"), "Successfully found the block at 0, 4, 5"), "%s", last());
    CHECK("/testforblock NBT mismatch", !strcmp(run("testforblock 0 4 5 chest * {Items:[{Slot:4b}]}"), RED "The block at 0, 4, 5 did not have the required NBT keys"), "%s", last());

    /* entities: summon / tp / teleport / kill / entitydata / testfor / execute */
    CHECK("/summon cow with NBT", !strcmp(run("summon cow 2 4 8 {CustomName:\"Bessie\",Tags:[\"moo\"]}"), "Object successfully summoned"), "%s", last());
    Entity *o[64];
    int n = sel("@e[tag=moo]", o);
    CHECK("summoned cow has name and tag", n == 1 && o[0]->custom_name && !strcmp(o[0]->custom_name, "Bessie") && o[0]->posX == 2.5, "n=%d", n);
    Entity *cow = n == 1 ? o[0] : NULL;
    CHECK("/summon nope", !strcmp(run("summon nope"), RED "Unable to summon object"), "%s", last());
    CHECK("/summon player", !strcmp(run("summon player"), RED "Unable to summon object"), "%s", last());
    CHECK("/summon out of world", !strcmp(run("summon pig 5000 4 5000"), RED "Cannot summon the object out of the world"), "%s", last());
    CHECK("/summon bad tag", strstr(run("summon pig ~ ~ ~ {a:b"), RED "Data tag parsing failed: ") == last(), "%s", last());
    CHECK("/tp 5 10 5", !strcmp(run("tp 5 10 5"), "Teleported Player to 5.5, 10.0, 5.5") && p->e.posX == 5.5 && p->e.posY == 10.0, "%s", last());
    CHECK("/tp ~1 ~ ~-1 90 ~", !strcmp(run("tp ~1 ~ ~-1 90 ~"), "Teleported Player to 6.5, 10.0, 4.5") && p->e.rotationYaw == 90.0f, "%s", last());
    CHECK("/tp @e[tag=moo] 3 4 3", !strcmp(run("tp @e[tag=moo] 3 4 3"), "Teleported Bessie to 3.5, 4.0, 3.5") && cow && cow->posZ == 3.5, "%s", last());
    CHECK("/tp Player Bessie by UUID-less name fails", !strcmp(run("tp Player Bessie"), RED "Entity 'Bessie' cannot be found"), "%s", last());
    CHECK("/tp Player @e[tag=moo]", !strcmp(run("tp Player @e[tag=moo]"), "Teleported Player to Bessie") && p->e.posX == 3.5, "%s", last());
    CHECK("/teleport @e[tag=moo] ~ ~5 ~", !strcmp(run("teleport @e[tag=moo] ~ ~5 ~"), "Teleported Bessie to 3.5, 9.0, 3.5"), "%s", last());
    CHECK("/tp y out of range", !strcmp(run("tp 0 5000 0"), RED "The number you have entered (5000.00) is too big, it must be at most 4096"), "%s", last());
    if (cow) {
        char uuid[64], cmd[160];
        snprintf(uuid, sizeof uuid, "%08x-%04x-%04x-%04x-%012llx", (unsigned)((uint64_t)cow->uuid_most >> 32), (unsigned)((uint64_t)cow->uuid_most >> 16 & 0xFFFF),
                 (unsigned)((uint64_t)cow->uuid_most & 0xFFFF), (unsigned)((uint64_t)cow->uuid_least >> 48), (unsigned long long)((uint64_t)cow->uuid_least & 0xFFFFFFFFFFFFULL));
        snprintf(cmd, sizeof cmd, "testfor %s", uuid);
        CHECK("/testfor <uuid>", !strcmp(run(cmd), "Found Bessie"), "%s", last());
    }
    CHECK("/testfor bad uuid", !strcmp(run("testfor 1-2-3-4-zz"), RED "The entity UUID '1-2-3-4-zz' is in an invalid format"), "%s", last());
    CHECK("/testfor with NBT", !strcmp(run("testfor @e[tag=moo] {CustomName:\"Bessie\"}"), "Found Bessie"), "%s", last());
    CHECK("/testfor NBT mismatch", !strcmp(run("testfor @e[tag=moo] {CustomName:\"X\"}"), RED "Bessie did not match the required data structure"), "%s", last());
    CHECK("/entitydata rename", strstr(run("entitydata @e[tag=moo] {CustomName:\"Daisy\"}"), "Entity data updated to: {") == last(), "%s", last());
    n = sel("@e[tag=moo]", o);
    CHECK("entitydata kept UUID and tag, new name", n == 1 && o[0]->custom_name && !strcmp(o[0]->custom_name, "Daisy") && cow && o[0]->uuid_most == cow->uuid_most, "n=%d", n);
    CHECK("/entitydata on the player", !strcmp(run("entitydata @p {a:1}"), RED "Player is a player and cannot be changed"), "%s", last());
    G->chat_count = 0;
    CHECK("/kill @e[type=zombie] (two invocations)", commands_execute(G, "kill @e[type=zombie]") && commands_last_success() == 2 && !strcmp(last(), "Killed Bob"), "%s", last());
    CHECK("/kill @e[type=zombie] afterwards", !strcmp(run("kill @e[type=zombie]"), RED "Selector '@e[type=zombie]' found nothing"), "%s", last());
    run("setblock 0 4 20 dirt");
    G->chat_count = 0;
    commands_execute(G, "execute @e[type=pig] ~ ~ ~ setblock ~ ~2 ~ gold_block");
    CHECK("/execute @e[type=pig] runs per pig at its position", commands_last_success() == 2 && BS_ID(world_get_state(w, -7, 6, 0)) == 41 && BS_ID(world_get_state(w, 0, 6, 20)) == 41, "n=%d", commands_last_success());
    CHECK("/execute detect", !strcmp(run("execute @p ~ ~ ~ detect 0 4 20 dirt 0 say found"), "[Player] found"), "%s", last());
    CHECK("/execute detect fails", !strcmp(run("execute @p ~ ~ ~ detect 0 4 20 stone * say found"), RED "Failed to execute 'detect' as Player"), "%s", last());
    CHECK("/execute with a failing command", !strcmp(run("execute @p ~ ~ ~ setblock 0 4 20 dirt"), RED "Failed to execute 'setblock 0 4 20 dirt' as Player"), "%s", line_back(0));
    CHECK("  ... preceded by the inner error", !strcmp(line_back(1), RED "The block couldn't be placed"), "%s", line_back(1));

    /* chat commands */
    CHECK("/say with selector expansion", !strcmp(run("say hi @e[type=pig]"), "[Player] hi Pig and Pig"), "%s", last());
    CHECK("/say @e[type=zombie] -> notFound", !strcmp(run("say @e[type=zombie]"), RED "Selector '@e[type=zombie]' found nothing"), "%s", last());
    CHECK("/me waves", !strcmp(run("me waves @p"), "* Player waves @p"), "%s", last());
    CHECK("/tell Player hi -> sameTarget", !strcmp(run("tell Player hi"), RED "You can't send a private message to yourself!"), "%s", last());
    CHECK("/msg alias", !strcmp(run("msg Player hi"), RED "You can't send a private message to yourself!"), "%s", last());
    CHECK("/tellraw", !strcmp(run("tellraw @p {\"text\":\"raw\"}"), "raw\xC2\xA7" "r"), "%s", last());   /* getFormattedText ends every component with a reset */
    CHECK("/tellraw bad json", !strcmp(run("tellraw @p hello"), RED "Invalid json: malformed JSON at line 1 column 1 path $"), "%s", last());
    CHECK("/tellraw {} ", !strcmp(run("tellraw @p {}"), RED "Invalid json: "), "%s", last());
    CHECK("/title actionbar", !strcmp(run("title @p actionbar {\"text\":\"bar\"}"), "Title command successfully executed") && !strcmp(G->title_overlay, "bar"), "%s", G->title_overlay);
    CHECK("/title @p times", !strcmp(run("title @p times"), RED "Usage: /title <player> times <fadeIn> <stay> <fadeOut>"), "%s", last());
    CHECK("/help 1 header", strstr(run("help"), "Tip: Use the <tab> key") != NULL && strstr(line_back(8), "--- Showing help page 1 of 7") != NULL, "%s", line_back(8));
    CHECK("/help give", !strcmp(run("help give"), RED "Usage: /give <player> <item> [amount] [data] [dataTag]"), "%s", last());
    CHECK("/help 99", !strcmp(run("help 99"), RED "The number you have entered (99) is too big, it must be at most 7"), "%s", last());
    CHECK("/help nope", !strcmp(run("help nope"), RED "Unknown command. Try /help for a list of commands"), "%s", last());

    /* spawn points, world border, stats, locate, particle, playsound, function, recipes, advancements */
    CHECK("/spawnpoint Player 1 5 1", !strcmp(run("spawnpoint Player 1 5 1"), "Set Player's spawn point to (1, 5, 1)") && p->spawn_x == 1 && p->spawn_forced, "%s", last());
    CHECK("/spawnpoint Player 1", !strcmp(run("spawnpoint Player 1"), RED "Usage: /spawnpoint [player] [<x> <y> <z>]"), "%s", last());
    CHECK("/setworldspawn 2 5 2", !strcmp(run("setworldspawn 2 5 2"), "Set the world spawn point to (2, 5, 2)") && w->info.spawn_x == 2, "%s", last());
    CHECK("/worldborder set 100", !strcmp(run("worldborder set 100"), "Set world border to 100.0 blocks wide (from 60000000.0 blocks)"), "%s", last());
    CHECK("/worldborder get", !strcmp(run("worldborder get"), "World border is currently 100 blocks wide") && commands_last_stat(4) == 100, "%s", last());
    CHECK("/worldborder add -50 10", !strcmp(run("worldborder add -50 10"), "Shrinking world border to 50.0 blocks wide (down from 100.0 blocks) over 10 seconds"), "%s", last());
    CHECK("/worldborder center 5 5", !strcmp(run("worldborder center 5 5"), "Set world border center to 5.5, 5.5"), "%s", last());
    CHECK("/worldborder damage amount 1", !strcmp(run("worldborder damage amount 1"), "Set world border damage amount to 1.00 per block (from 0.20 per block)"), "%s", last());
    CHECK("/stats entity @e[type=pig,c=1] set", !strcmp(run("stats entity @e[type=pig,c=1] set SuccessCount Player obj"), "Storing SuccessCount stats in obj on Player"), "%s", last());
    CHECK("/stats bad type", !strcmp(run("stats entity @p set Foo a b"), RED "Invalid parameters"), "%s", last());
    CHECK("/stats block not a sign", !strcmp(run("stats block 0 4 5 clear SuccessCount"), RED "Block at 0, 4, 5 can not track stats"), "%s", last());
    const char *loc = run("locate Nope");
    CHECK("/locate Nope", !strcmp(loc, RED "Unable to locate any Nope feature"), "%s", loc);
    CHECK("/particle", !strcmp(run("particle flame ~ ~ ~ 0 0 0 0 10"), "Playing effect flame for 10 times"), "%s", last());
    CHECK("/particle unknown", !strcmp(run("particle fire ~ ~ ~ 0 0 0 0"), RED "Unknown effect name (fire)"), "%s", last());
    CHECK("/playsound", !strcmp(run("playsound block.note.harp master @p"), "Played sound 'block.note.harp' to Player"), "%s", last());
    CHECK("/playsound too far", !strcmp(run("playsound block.note.harp master @p 1000 4 0"), RED "Player Player is too far away to hear the sound"), "%s", last());
    CHECK("/playsound bad source", !strcmp(run("playsound x nope @p"), RED "Source nope is unknown"), "%s", last());
    CHECK("/stopsound", !strcmp(run("stopsound @p"), "Stopped all sounds for Player"), "%s", last());
    CHECK("/function unknown", !strcmp(run("function foo:bar"), RED "Unknown function 'foo:bar'"), "%s", last());
    CHECK("/trigger", !strcmp(run("trigger t set 1"), RED "Invalid trigger name t"), "%s", last());
    CHECK("/recipe give Player minecraft:stick", !strcmp(run("recipe give Player stick"), "Successfully given Player the recipe for Stick") && adv_recipe_unlocked("minecraft:stick"), "%s", last());
    CHECK("/recipe give again", !strcmp(run("recipe give Player stick"), RED "Player Player already has a recipe for Stick"), "%s", last());
    CHECK("/recipe unknown", !strcmp(run("recipe give Player nope"), RED "nope is an unknown recipe"), "%s", last());
    CHECK("/advancement grant only story/root", !strcmp(run("advancement grant Player only minecraft:story/root"), "Granted the entire advancement 'minecraft:story/root' to Player"), "%s", last());
    CHECK("/advancement test", !strcmp(run("advancement test Player minecraft:story/root"), "Player Player has completed advancement 'minecraft:story/root'"), "%s", last());
    CHECK("/advancement grant again -> failed", !strcmp(run("advancement grant Player only minecraft:story/root"), RED "Couldn't grant the advancement 'minecraft:story/root' to Player because they already have it"), "%s", last());
    CHECK("/advancement revoke only", !strcmp(run("advancement revoke Player only minecraft:story/root"), "Revoked the entire advancement 'minecraft:story/root' from Player"), "%s", last());
    CHECK("/advancement grant bad mode", !strcmp(run("advancement grant Player foo"), RED "/advancement grant <player> <only|until|from|through|everything>"), "%s", last());
    CHECK("/advancement unknown", !strcmp(run("advancement test Player nope"), RED "No advancement was found by the name 'nope'"), "%s", last());
    CHECK("/spreadplayers", strstr(run("spreadplayers 0 0 2 20 false @e[type=pig]"), "(Average distance between players is ") == last(), "%s", last());
    CHECK("  ... success line", strstr(line_back(1), "Successfully spread 2 player(s) around 0.5, 0.5") == line_back(1), "%s", line_back(1));
    CHECK("/defaultgamemode adventure", !strcmp(run("defaultgamemode adventure"), "The world's default game mode is now Adventure Mode") && w->info.game_type == 2, "%s", last());
    CHECK("/debug stop before start", !strcmp(run("debug stop"), RED "Can't stop profiling when we haven't started yet!"), "%s", last());
    CHECK("/reload", !strcmp(run("reload"), "Successfully reloaded loot tables, advancements and functions"), "%s", last());
    CHECK("/kill (self) in creative", !strcmp(run("kill"), "Killed Player"), "%s", last());
    snprintf(msg, sizeof msg, "%s", last());

    /* sendCommandFeedback false silences success messages but not errors */
    run("gamerule sendCommandFeedback false");
    G->chat_count = 0;
    int before = G->chat_count;
    commands_execute(G, "time set 0");
    CHECK("sendCommandFeedback=false hides success", G->chat_count == before, "");
    CHECK("  ... but not errors", !strcmp(run("time set x"), RED "'x' is not a valid number"), "%s", last());
    run("gamerule sendCommandFeedback true");

    /* permissions: a world without cheats */
    w->info.allow_commands = 0;
    CHECK("no cheats: /time -> permission", !strcmp(run("time set 0"), RED "You do not have permission to use this command"), "%s", last());
    CHECK("no cheats: /seed still works", !strcmp(run("seed"), "Seed: 42"), "%s", last());
    CHECK("no cheats: selectors match nothing", !strcmp(run("me hi"), "* Player hi"), "%s", last());
    w->info.allow_commands = 1;
}

static void test_tab(void) {
    char out[64][64];
    int n = commands_tab_complete(G, "/gam", out, 64);
    CHECK("tab /gam", n == 2 && !strcmp(out[0], "/gamemode") && !strcmp(out[1], "/gamerule"), "n=%d %s", n, n ? out[0] : "");
    n = commands_tab_complete(G, "/gamemode c", out, 64);
    CHECK("tab /gamemode c", n == 1 && !strcmp(out[0], "creative"), "n=%d", n);
    n = commands_tab_complete(G, "/give Pl", out, 64);
    CHECK("tab /give Pl", n == 1 && !strcmp(out[0], "Player"), "n=%d", n);
    n = commands_tab_complete(G, "/give Player diamond_sw", out, 64);
    CHECK("tab item by ResourceLocation path", n == 1 && !strcmp(out[0], "minecraft:diamond_sword"), "n=%d %s", n, n ? out[0] : "");
    n = commands_tab_complete(G, "/setblock ", out, 64);
    CHECK("tab coordinate without a target block", n == 1 && !strcmp(out[0], "~"), "n=%d", n);
    n = commands_tab_complete(G, "/effect Player minecraft:spe", out, 64);
    CHECK("tab effect", n == 1 && !strcmp(out[0], "minecraft:speed"), "n=%d", n);
    n = commands_tab_complete(G, "hello Pl", out, 64);
    CHECK("tab in plain chat -> player names", n == 1 && !strcmp(out[0], "Player"), "n=%d", n);
    n = commands_tab_complete_at(G, "gi", 1, NULL, out, 64);
    CHECK("tab with hasTargetBlock: command without '/'", n == 1 && !strcmp(out[0], "give"), "n=%d %s", n, n ? out[0] : "");

    /* GuiChat + ChatTabCompleter: the completed command keeps its '/' (the TextField is ChatData's first member) */
    Screen *s = screen_chat("/tim");
    s->width = 320; s->height = 240;
    s->cls->init(s, G);
    const TextField *tf = (const TextField *)s->data;
    s->cls->key(s, G, KEY_TAB, 0);
    CHECK("chat: /tim + Tab -> /time", !strcmp(tf->text, "/time"), "'%s'", tf->text);
    textfield_set((TextField *)tf, "/ga");
    G->chat_count = 0;
    s->cls->key(s, G, KEY_TAB, 0);
    int ok1 = !strcmp(tf->text, "/game") && G->chat_count == 0;
    s->cls->key(s, G, KEY_TAB, 0);
    int ok2 = !strcmp(tf->text, "/gamemode");
    s->cls->key(s, G, KEY_TAB, 0);
    int ok3 = !strcmp(tf->text, "/gamerule");
    CHECK("chat: /ga + Tab x3 -> /game, /gamemode, /gamerule", ok1 && ok2 && ok3, "'%s' %d %d %d", tf->text, ok1, ok2, ok3);
    CHECK("chat: the candidate list is one replaced chat line", G->chat_count == 1 && !strcmp(last(), "/gamemode, /gamerule"),
          "%d '%s'", G->chat_count, last());
    s->cls->close(s, G);
    free(s);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    i18n_load("en_us");
    entity_types_init();
    commands_init();
    test_snbt();
    G = &g_game;
    World *w = make_world();
    G->world = w;
    w->game = G;
    G->player = player_create(w);
    player_set_game_type(G->player, 1);
    test_selectors();
    test_commands();
    test_tab();
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
