/* test_commands.c - headless checks for the command system (commands.c): JsonToNBT / NBT toString, EntitySelector over
 * a hand-built entity set in an in-memory flat world (dir "" = nothing is written), CommandBase number / coordinate /
 * block-state parsing and the vanilla chat output (translation keys, red errors, usage wrapping) of the commands.
 * Usage: test_commands [root]   (root = directory containing assets; default "..")
 * Build (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_commands.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_commands.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && (cd build && ./test_commands.exe ..) */
#include "../src/commands.h"
#include "../src/gui.h"
#include "../src/entity.h"
#include "../src/assets.h"
#include "../src/advancements.h"
#include "../src/scoreboard.h"
#include "../src/net.h"
#include "../src/server.h"
#include "../src/stats.h"
#include "../src/entity_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

void loot_set_world_dir(const char *save_dir);   /* loot.c */
/* removes the scratch save of test_scoreboard_save */
static void delete_tree(const char *path) {
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char full[1024];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", path, e->d_name);
            if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) delete_tree(full);
            else remove(full);
        }
        closedir(d);
    }
    rmdir(path);
}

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
    CHECK("/give with dataTag", p->main[1].id == 276 && p->main[1].tag && !strcmp(last(), "Given \xC2\xA7" "f[\xC2\xA7" "f\xC2\xA7" "oBlade\xC2\xA7r\xC2\xA7" "f]\xC2\xA7r * 1 to Player"), "%s", last());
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
    /* CommandFill converts the replace predicate inside its loop, at the first block of the replaced kind: an area
     * without one never reads it ("No blocks filled"), one with one fails on it */
    run("fill 36 4 36 38 4 36 stone");
    CHECK("/fill replace: a bad predicate is not read without a block to test",
          !strcmp(run("fill 36 4 36 38 4 36 dirt 0 replace glass nope=1"), RED "No blocks filled"), "%s", last());
    run("setblock 38 4 36 glass");
    CHECK("/fill replace: a bad predicate fails at the first block of that kind",
          strstr(run("fill 36 4 36 38 4 36 dirt 0 replace glass nope=1"), "nope=1") && BS_ID(world_get_state(w, 38, 4, 36)) == 20,
          "%s", last());
    CHECK("/fill outline on unchanged shell -> failed", !strcmp(run("fill 10 4 10 12 6 12 dirt 0 outline"), RED "No blocks filled"), "%s", last());
    CHECK("/fill too big", !strcmp(run("fill 0 4 0 40 40 40 stone"), RED "Too many blocks in the specified area (62197 > 32768)"), "%s", last());
    CHECK("/testforblock", !strcmp(run("testforblock 10 4 10 dirt"), "Successfully found the block at 10, 4, 10"), "%s", last());
    CHECK("/testforblock wrong block", !strcmp(run("testforblock 10 4 10 stone"), RED "The block at 10, 4, 10 is Dirt (expected: Stone)"), "%s", last());
    CHECK("/testforblock wrong data", !strcmp(run("testforblock 10 4 10 dirt 2"), RED "The block at 10, 4, 10 had the data value of 0 (expected: 2)"), "%s", last());
    /* Block.getLocalizedName (Block.java:749) is the block's own tile.<key>.name, not its item's - a block with no
     * ItemBlock (Item.getItemFromBlock -> Items.AIR) must not be named "Air" here - except in the thirteen classes
     * that override it with a key of their own, and except where the language file has no such key at all, which
     * I18n.translateToLocal leaves untranslated. */
    CHECK("/testforblock names a block with no item", !strcmp(run("testforblock 10 4 10 cauldron"), RED "The block at 10, 4, 10 is Dirt (expected: Cauldron)"), "%s", last());
    CHECK("/testforblock names a repeater (BlockRedstoneRepeater override)", !strcmp(run("testforblock 10 4 10 unpowered_repeater"), RED "The block at 10, 4, 10 is Dirt (expected: Redstone Repeater)"), "%s", last());
    CHECK("/testforblock names an iron door (BlockDoor override)", !strcmp(run("testforblock 10 4 10 iron_door"), RED "The block at 10, 4, 10 is Dirt (expected: Iron Door)"), "%s", last());
    CHECK("/testforblock names stone (BlockStone override)", !strcmp(run("testforblock 10 4 10 stone"), RED "The block at 10, 4, 10 is Dirt (expected: Stone)"), "%s", last());
    CHECK("/testforblock leaves a key the language file lacks alone", !strcmp(run("testforblock 10 4 10 bed"), RED "The block at 10, 4, 10 is Dirt (expected: tile.bed.name)"), "%s", last());
    CHECK("/clone", !strcmp(run("clone 10 4 10 12 6 12 20 4 20"), "27 blocks cloned") && BS_ID(world_get_state(w, 20, 4, 20)) == 3 && world_is_air(w, 21, 5, 21), "%s", last());
    CHECK("/testforblocks equal", !strcmp(run("testforblocks 10 4 10 12 6 12 20 4 20"), "27 blocks compared"), "%s", last());
    run("setblock 21 5 21 stone");
    CHECK("/testforblocks different", !strcmp(run("testforblocks 10 4 10 12 6 12 20 4 20"), RED "Source and destination are not identical"), "%s", last());
    CHECK("/clone overlap", !strcmp(run("clone 10 4 10 12 6 12 11 4 11"), RED "Source and destination can not overlap"), "%s", last());
    CHECK("/clone masked move", !strcmp(run("clone 10 4 10 12 6 12 30 4 30 masked move"), "26 blocks cloned") && world_is_air(w, 10, 4, 10) && BS_ID(world_get_state(w, 30, 4, 30)) == 3, "%s", last());
    {
        /* CommandClone copies the source box's pending ticks through WorldServer.getPendingBlockUpdates, whose own
         * test leaves out x >= maxX and z >= maxZ: a tick on the box's last x (or z) column stays behind */
        run("fill 40 4 40 42 4 42 stone");
        world_schedule_update(w, 41, 4, 41, block_by_id(1), 30, 0);
        world_schedule_update(w, 42, 4, 41, block_by_id(1), 30, 0);
        world_schedule_update(w, 41, 4, 42, block_by_id(1), 30, 0);
        run("clone 40 4 40 42 4 42 50 4 50");
        int inner = 0, edge_x = 0, edge_z = 0;
        for (int i = 0; i < w->tick_count; i++) {
            const ScheduledTick *t = &w->ticks[i];
            if (t->y != 4) continue;
            if (t->x == 51 && t->z == 51) inner++;
            if (t->x == 52 && t->z == 51) edge_x++;
            if (t->x == 51 && t->z == 52) edge_z++;
        }
        CHECK("/clone copies pending ticks, but not the max-x / max-z column's", inner == 1 && edge_x == 0 && edge_z == 0,
              "%d %d %d", inner, edge_x, edge_z);
        /* and schedules them again in the list's order: pendingTickListEntriesTreeSet's (NextTickListEntry.compareTo:
         * time, priority, tickEntryID), not the order they were scheduled in - the copies' new tickEntryIDs follow it */
        run("fill 44 4 44 46 4 46 stone");
        world_schedule_update(w, 44, 4, 44, block_by_id(1), 30, 0);    /* A: last in TreeSet order */
        world_schedule_update(w, 45, 4, 44, block_by_id(1), 10, 0);    /* B: second */
        world_schedule_update(w, 44, 4, 45, block_by_id(1), 10, -1);   /* C: first (same time, lower priority) */
        run("clone 44 4 44 46 4 46 56 4 56");
        int64_t oa = -1, ob = -1, oc = -1;
        for (int i = 0; i < w->tick_count; i++) {
            const ScheduledTick *t = &w->ticks[i];
            if (t->y != 4) continue;
            if (t->x == 56 && t->z == 56) oa = t->order;
            if (t->x == 57 && t->z == 56) ob = t->order;
            if (t->x == 56 && t->z == 57) oc = t->order;
        }
        CHECK("/clone re-schedules the pending ticks in TreeSet order", oa >= 0 && ob >= 0 && oc >= 0 && oc < ob && ob < oa,
              "C %lld B %lld A %lld", (long long)oc, (long long)ob, (long long)oa);
    }
    run("setblock 0 4 5 chest");
    CHECK("/blockdata on a chest", strstr(run("blockdata 0 4 5 {CustomName:\"Box\"}"), "Block data updated to: {") == last() && strstr(last(), "CustomName:\"Box\""), "%s", last());
    CHECK("/blockdata unchanged", strstr(run("blockdata 0 4 5 {CustomName:\"Box\"}"), RED "The data tag did not change: {") == last(), "%s", last());
    {
        /* CommandBlockBaseLogic.sendMessage: LastOutput is "[HH:mm:ss] " with the message component as its sibling */
        char lo[1024];
        commands_run_logic(w, NULL, 0.5, 4.5, 0.5, "testforblock 0 4 5 stone", lo, sizeof lo);
        CHECK("LastOutput keeps the translation component (red, its arguments)",
              !strncmp(lo, "{\"extra\":[{\"color\":\"red\",\"translate\":\"commands.testforblock.failed.tile\",\"with\":[\"0\",\"4\",\"5\",", 87) &&
              strstr(lo, "],\"text\":\"[") != NULL, "%s", lo);
    }
    /* TileEntityChest.writeToNBT lists Lock "" and an empty Items list, in NBTTagCompound's HashMap order */
    CHECK("/blockdata prints writeToNBT", !strcmp(run("blockdata 0 4 5 {CustomName:\"Crate\"}"),
          "Block data updated to: {CustomName:\"Crate\",x:0,y:4,z:5,Items:[],id:\"minecraft:chest\",Lock:\"\"}"), "%s", last());
    CHECK("/blockdata restating a default is no change", strstr(run("blockdata 0 4 5 {Lock:\"\",Items:[]}"), RED "The data tag did not change: {") == last(), "%s", last());
    CHECK("/testforblock template naming a default field", !strcmp(run("testforblock 0 4 5 chest -1 {Lock:\"\"}"), "Successfully found the block at 0, 4, 5"), "%s", last());
    run("setblock 1 4 5 noteblock");
    CHECK("/blockdata noteblock clamps the note (readFromNBT)", !strcmp(run("blockdata 1 4 5 {note:40b}"),
          "Block data updated to: {note:40b,powered:0b,x:1,y:4,z:5,id:\"minecraft:noteblock\"}") &&
          strstr(run("blockdata 1 4 5 {note:24b}"), RED "The data tag did not change") == last(), "%s", last());
    CHECK("/blockdata not a tile", !strcmp(run("blockdata 5 4 5 {a:1}"), RED "The target block is not a data holder block"), "%s", last());
    CHECK("/replaceitem block chest", !strcmp(run("replaceitem block 0 4 5 slot.container.3 diamond 2"), "Replaced slot slot.container.3 with 2 * [Diamond]"), "%s", last());
    CHECK("/testforblock chest with NBT", !strcmp(run("testforblock 0 4 5 chest -1 {Items:[{Slot:3b,id:\"minecraft:diamond\"}]}"), "Successfully found the block at 0, 4, 5"), "%s", last());
    CHECK("/testforblock NBT mismatch", !strcmp(run("testforblock 0 4 5 chest * {Items:[{Slot:4b}]}"), RED "The block at 0, 4, 5 did not have the required NBT keys"), "%s", last());
    /* [items] TileEntityBeacon is an IInventory of one slot (the payment): setInventorySlotContents takes any item at
     * any count (isItemValidForSlot is the GUI slot's business), a slot past it is ignored but still reported, and
     * neither the save nor the update tag carries it */
    {
        Nbt *tile_get(World *w, int x, int y, int z);                              /* tileentity.c */
        void tile_items_load(const Nbt *tile, ItemStack *slots, int count);        /* crafting.c */
        void tile_prepare_save(Nbt *list);                                         /* tileentity.c */
        Nbt *sv_tile_update_tag(const Nbt *te);                                    /* server_chunks.c */
        run("setblock 3 4 5 beacon");
        CHECK("/replaceitem block beacon: 64 emeralds", !strcmp(run("replaceitem block 3 4 5 slot.container.0 emerald 64"),
              "Replaced slot slot.container.0 with 64 * [Emerald]"), "%s", last());
        Nbt *bt = tile_get(w, 3, 4, 5);
        ItemStack pay = {0};
        if (bt) tile_items_load(bt, &pay, 1);
        CHECK("the beacon's payment holds all 64", pay.id == 388 && pay.count == 64, "%d x%d", pay.id, pay.count);
        stack_free(&pay);
        CHECK("/replaceitem block beacon: a sword is not refused", !strcmp(run("replaceitem block 3 4 5 slot.container.0 diamond_sword"),
              "Replaced slot slot.container.0 with 1 * [Diamond Sword]"), "%s", last());
        CHECK("/replaceitem block beacon: slot 1 is ignored, still reported", !strcmp(run("replaceitem block 3 4 5 slot.container.1 dirt"),
              "Replaced slot slot.container.1 with 1 * [Dirt]"), "%s", last());
        memset(&pay, 0, sizeof pay);
        if (bt) tile_items_load(bt, &pay, 1);
        CHECK("the payment is the sword", pay.id == 276 && pay.count == 1, "%d x%d", pay.id, pay.count);
        stack_free(&pay);
        Nbt *list = nbt_new(TAG_LIST, "TileEntities");
        list->list_type = TAG_COMPOUND;
        if (bt) nbt_add(list, nbt_clone(bt));
        tile_prepare_save(list);
        Nbt *upd = bt ? sv_tile_update_tag(bt) : NULL;
        CHECK("beacon: the payment is neither saved nor sent", bt && list->count == 1 && !nbt_get(list->children[0], "Items") && upd &&
              !nbt_get(upd, "Items"), "save %d update %d", bt && list->count ? nbt_get(list->children[0], "Items") != NULL : -1,
              upd ? nbt_get(upd, "Items") != NULL : -1);
        nbt_free(list);
        nbt_free(upd);
        /* TileEntityLockableLoot.setInventorySlotContents: fillWithLoot(null) first */
        run("setblock 4 4 5 chest 0 replace {LootTable:\"minecraft:chests/simple_dungeon\",LootTableSeed:5L}");
        run("replaceitem block 4 4 5 slot.container.0 stone");
        Nbt *ct = tile_get(w, 4, 4, 5);
        CHECK("/replaceitem on a loot chest rolls its loot first", ct && !nbt_get(ct, "LootTable") && nbt_get(ct, "Items") &&
              nbt_get(ct, "Items")->count > 1, "items %d", ct && nbt_get(ct, "Items") ? nbt_get(ct, "Items")->count : -1);
    }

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
    CHECK("entitydata reads into the same entity (readFromNBT: same runtime id)", n == 1 && o[0] == cow && !cow->isDead, "");
    /* CommandEntityData merges the tag as given: setUniqueId(old) touches only the field, readFromNBT(merged) then
     * takes the tag's UUIDMost / UUIDLeast (1.12's way of giving an entity a chosen UUID) */
    int64_t was_most = cow ? cow->uuid_most : 0, was_least = cow ? cow->uuid_least : 0;
    run("entitydata @e[tag=moo] {UUIDMost:5L,UUIDLeast:7L,Silent:1b}");
    CHECK("entitydata changes the UUID as vanilla's readFromNBT does", cow && cow->uuid_most == 5 && cow->uuid_least == 7 && cow->silent, "");
    CHECK("entitydata with only the UUID is a change, not \"did not change\"",
          strstr(run("entitydata @e[tag=moo] {UUIDMost:8L,UUIDLeast:9L}"), "Entity data updated to: {") == last(), "%s", last());
    if (cow) { cow->uuid_most = was_most; cow->uuid_least = was_least; }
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
    /* Gson's own messages and paths; text after the first value is not read; a getAsString on an object is no
     * JsonParseException */
    CHECK("/tellraw path in the message", !strcmp(run("tellraw @p {\"a\":x}"), RED "Invalid json: malformed JSON at line 1 column 6 path $.a"), "%s", last());
    CHECK("/tellraw trailing comma", !strcmp(run("tellraw @p {\"text\":\"a\",}"), RED "Invalid json: Expected name at line 1 column 14 path $.text"), "%s", last());
    CHECK("/tellraw unterminated array", !strcmp(run("tellraw @p [\"a\" \"b\"]"), RED "Invalid json: Unterminated array at line 1 column 7 path $[1]"), "%s", last());
    CHECK("/tellraw text after the value is ignored", !strcmp(run("tellraw @p {\"text\":\"hi\"} junk"), "hi\xC2\xA7" "r"), "%s", last());
    CHECK("/tellraw text that is an object", !strcmp(run("tellraw @p {\"text\":{}}"), RED "An unknown error occurred while attempting to perform this command"), "%s", last());
    CHECK("/title actionbar", !strcmp(run("title @p actionbar {\"text\":\"bar\"}"), "Title command successfully executed") && !strcmp(G->title_overlay, "bar"), "%s", G->title_overlay);
    CHECK("/title @p times", !strcmp(run("title @p times"), RED "Usage: /title <player> times <fadeIn> <stay> <fadeOut>"), "%s", last());
    CHECK("/help 1 header (50 commands: 8 pages)", strstr(run("help"), "Tip: Use the <tab> key") != NULL && strstr(line_back(8), "--- Showing help page 1 of 8") != NULL, "%s", line_back(8));
    CHECK("/help give", !strcmp(run("help give"), RED "Usage: /give <player> <item> [amount] [data] [dataTag]"), "%s", last());
    CHECK("/help 99", !strcmp(run("help 99"), RED "The number you have entered (99) is too big, it must be at most 8"), "%s", last());
    /* CommandPublishLocalServer: single player is already running an IntegratedServer (server.h), and shareToLAN
     * only opens its listening socket on a free port. Running it twice reports the port that is already open, and
     * the server is stopped again so the rest of the suite is not listening on a socket. */
    {
        char err[256] = "", first[256];
        WorldSettings pws = {0};
        pws.seed = 42;
        pws.game_type = 1;
        pws.allow_commands = 1;
        pws.generator = "flat";
        pws.generator_options = "";
        Game pg;
        memset(&pg, 0, sizeof pg);
        snprintf(pg.game_dir, sizeof pg.game_dir, "build/cmdtest");
        int started = server_start_split(&pg, "build/cmdtest/pubworld", "pub", &pws, err, sizeof err) == 0;
        CHECK("publish: the integrated server is running", started, "%s", err);
        if (started) {
            snprintf(first, sizeof first, "%s", run("publish"));
            CHECK("/publish opens the integrated server's socket",
                  strstr(first, "Local game hosted on port ") != NULL && g_server.port != 0, "%s", first);
            CHECK("/publish again reports the same port", !strcmp(run("publish"), first), "%s", last());
            server_stop();
            CHECK("/publish then server_stop", !server_is_running(), "%d", server_is_running());
        }
    }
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
    CHECK("/recipe dynamic -> unsupported", !strcmp(run("recipe give Player armordye"), RED "armordye is an unsupported recipe"), "%s", last());
    CHECK("/recipe take one", !strcmp(run("recipe take Player stick"), "Successfully removed the recipe for Stick from Player") && !adv_recipe_unlocked("minecraft:stick"), "%s", last());
    CHECK("/recipe take again", !strcmp(run("recipe take Player stick"), RED "Player Player doesn't have the recipe for Stick"), "%s", last());
    run("recipe give Player *");
    CHECK("/recipe take *", !strcmp(run("recipe take Player *"), "Successfully taken all recipes from Player") && adv_unlocked_recipe_count() == 0, "%d", adv_unlocked_recipe_count());
    run("recipe give Player stick");
    /* give: rarity colour and italic display names in the message; the fake item */
    run("give Player golden_apple 1 1");
    CHECK("/give rarity colour (epic)", !strcmp(last(), "Given \xC2\xA7" "d[\xC2\xA7" "dGolden Apple\xC2\xA7r\xC2\xA7" "d]\xC2\xA7r * 1 to Player"), "%s", last());
    run("give Player stone 1 0 {display:{Name:\"Rock\"}}");
    CHECK("/give renamed item is italic", !strcmp(last(), "Given \xC2\xA7" "f[\xC2\xA7" "f\xC2\xA7" "oRock\xC2\xA7r\xC2\xA7" "f]\xC2\xA7r * 1 to Player"), "%s", last());
    /* /help from a command block: "Searge says" */
    {
        char out[512];
        commands_run_logic(w, NULL, 0.5, 4.5, 0.5, "help", out, sizeof out);
        CHECK("/help in a command block -> Searge says", strstr(out, "Searge says: ") != NULL, "%s", out);
    }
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

/* ------------------------------------------------------------------ scoreboard (scoreboard.c + CommandScoreboard) */
#define GREEN "\xC2\xA7" "2"
static int score_of(const char *entry, const char *obj) {
    SbObjective *o = sb_objective(obj);
    return o && sb_has_score(entry, o) ? sb_score(entry, o)->value : -999;
}
static void uuid_of(const Entity *e, char *out) {
    snprintf(out, 40, "%08x-%04x-%04x-%04x-%012llx", (unsigned)((uint64_t)e->uuid_most >> 32), (unsigned)((uint64_t)e->uuid_most >> 16 & 0xFFFF),
             (unsigned)((uint64_t)e->uuid_most & 0xFFFF), (unsigned)((uint64_t)e->uuid_least >> 48), (unsigned long long)((uint64_t)e->uuid_least & 0xFFFFFFFFFFFFULL));
}

static void test_scoreboard(void) {
    World *w = G->world;
    Player *p = G->player;
    p->dead = 0;
    p->e.health = 20.0f;
    player_set_game_type(p, 1);
    entity_set_location_and_angles(&p->e, 0.5, 4.0, 0.5, 0.0f, 0.0f);
    Entity *pa = spawn(w, "pig", 2.5, 4, 0.5, 0.0f);
    Entity *pb = spawn(w, "pig", -2.5, 4, 0.5, 0.0f);
    char ua[40], ub[40], cmd[256];
    uuid_of(pa, ua);
    uuid_of(pb, ub);

    /* objectives */
    CHECK("/scoreboard usage", !strcmp(run("scoreboard"), RED "Usage: /scoreboard <objectives|players|teams> ..."), "%s", last());
    CHECK("objectives list empty", !strcmp(run("scoreboard objectives list"), RED "There are no objectives on the scoreboard"), "%s", last());
    CHECK("objectives add with display name", !strcmp(run("scoreboard objectives add kills totalKillCount Mob Kills"), "Added new objective 'kills' successfully"), "%s", last());
    CHECK("objectives add existing", !strcmp(run("scoreboard objectives add kills dummy"), RED "An objective with the name 'kills' already exists"), "%s", last());
    CHECK("objectives add bad criteria (WrongUsageException with argument)", !strcmp(run("scoreboard objectives add x nope"), RED "Usage: Invalid objective criteria type 'nope'"), "%s", last());
    CHECK("objectives add too long", !strcmp(run("scoreboard objectives add abcdefghijklmnopq dummy"), RED "The name 'abcdefghijklmnopq' is too long for an objective, it can be at most 16 characters long"), "%s", last());
    run("scoreboard objectives add hp health");
    run("scoreboard objectives add trig trigger");
    run("scoreboard objectives add deaths deathCount");
    run("scoreboard objectives add jumps stat.jump");
    CHECK("stat criteria and health render type", sb_objective("jumps") && sb_objective("hp") && sb_objective("hp")->render == SB_HEARTS, "");
    run("scoreboard objectives list");
    CHECK("objectives list count (dark green)", !strcmp(line_back(5), GREEN "Showing 5 objective(s) on scoreboard:"), "%s", line_back(5));
    CHECK("objectives list in HashMap order", !strcmp(line_back(4), "- kills: displays as 'Mob Kills' and is type 'totalKillCount'") &&
          strstr(line_back(3), "- hp:") == line_back(3) && strstr(line_back(2), "- jumps:") == line_back(2) &&
          strstr(line_back(1), "- trig:") == line_back(1) && strstr(line_back(0), "- deaths:") == line_back(0), "%s | %s", line_back(3), line_back(0));
    CHECK("setdisplay sidebar", !strcmp(run("scoreboard objectives setdisplay sidebar kills"), "Set the display objective in slot 'sidebar' to 'kills'") && sb_display_slot(1) == sb_objective("kills"), "%s", last());
    CHECK("setdisplay sidebar.team.RED (friendly name)", !strcmp(run("scoreboard objectives setdisplay sidebar.team.RED kills"), "Set the display objective in slot 'sidebar.team.red' to 'kills'"), "%s", last());
    CHECK("setdisplay clear", !strcmp(run("scoreboard objectives setdisplay sidebar.team.red"), "Cleared objective display slot 'sidebar.team.red'"), "%s", last());
    CHECK("setdisplay bad slot", !strcmp(run("scoreboard objectives setdisplay foo kills"), RED "No such display slot 'foo'"), "%s", last());
    CHECK("setdisplay unknown objective first", !strcmp(run("scoreboard objectives setdisplay foo nope"), RED "No objective was found by the name 'nope'"), "%s", last());
    run("scoreboard objectives setdisplay list hp");

    /* players */
    CHECK("players set", !strcmp(run("scoreboard players set Player kills 5"), "Set score of kills for player Player to 5"), "%s", last());
    CHECK("players add", !strcmp(run("scoreboard players add Player kills 2"), "Set score of kills for player Player to 7"), "%s", last());
    CHECK("players remove", !strcmp(run("scoreboard players remove Player kills 1"), "Set score of kills for player Player to 6"), "%s", last());
    CHECK("players add negative", !strcmp(run("scoreboard players add Player kills -1"), RED "The number you have entered (-1) is too small, it must be at least 0"), "%s", last());
    CHECK("players set read-only", !strcmp(run("scoreboard players set Player hp 3"), RED "The objective 'hp' is read-only and cannot be set"), "%s", last());
    snprintf(cmd, sizeof cmd, "scoreboard players set %s kills 1 {Health:10f}", ua);
    run(cmd);
    CHECK("players set with a matching dataTag (the pig's UUID holds the score)", score_of(ua, "kills") == 1 && strstr(last(), ua), "%s", last());
    snprintf(cmd, sizeof cmd, "scoreboard players set %s kills 3 {Health:1f}", ub);
    CHECK("players set dataTag mismatch", strstr(run(cmd), RED "The dataTag does not match for ") == last(), "%s", last());
    CHECK("players set fake holder", !strcmp(run("scoreboard players set #fake kills 9"), "Set score of kills for player #fake to 9"), "%s", last());
    run("scoreboard players list");
    CHECK("players list count", !strcmp(line_back(1), GREEN "Showing 3 tracked players on the scoreboard:") && strstr(last(), "Player") && strstr(last(), "#fake") && strstr(last(), " and "), "%s | %s", line_back(1), last());
    run("scoreboard players list Player");
    CHECK("players list <name>", !strcmp(line_back(1), GREEN "Showing 1 tracked objective(s) for Player:") && !strcmp(last(), "- Mob Kills: 6 (kills)"), "%s | %s", line_back(1), last());
    CHECK("players list nobody", !strcmp(run("scoreboard players list Nobody"), RED "Player Nobody has no scores recorded"), "%s", last());
    CHECK("players test in range", !strcmp(run("scoreboard players test Player kills 5 10"), "Score 6 is in range 5 to 10"), "%s", last());
    CHECK("players test open max", !strcmp(run("scoreboard players test Player kills 7"), RED "Score 6 is NOT in range 7 to 2147483647"), "%s", last());
    CHECK("players test * *", !strcmp(run("scoreboard players test Player kills * *"), "Score 6 is in range -2147483648 to 2147483647"), "%s", last());
    CHECK("players test missing", !strcmp(run("scoreboard players test Nobody kills 1"), RED "No kills score for Nobody found"), "%s", last());
    CHECK("players operation *=", !strcmp(run("scoreboard players operation Player kills *= Player kills"), "Operation applied successfully") && score_of("Player", "kills") == 36, "%d", score_of("Player", "kills"));
    run("scoreboard players set #zero kills 0");
    run("scoreboard players operation Player kills /= #zero kills");
    CHECK("players operation /= 0 leaves the score", score_of("Player", "kills") == 36, "%d", score_of("Player", "kills"));
    run("scoreboard players operation Player kills >< #fake kills");
    CHECK("players operation >< swaps", score_of("Player", "kills") == 9 && score_of("#fake", "kills") == 36, "");
    CHECK("players operation invalid", !strcmp(run("scoreboard players operation Player kills ^= #fake kills"), RED "Invalid operation ^="), "%s", last());
    CHECK("players operation missing source", !strcmp(run("scoreboard players operation Player kills += Nobody kills"), RED "No kills score for Nobody found"), "%s", last());
    CHECK("players reset one objective", !strcmp(run("scoreboard players reset #zero kills"), "Reset score kills of player #zero") && score_of("#zero", "kills") == -999, "%s", last());
    /* user wildcard: once per score holder, AffectedEntities = successes */
    G->chat_count = 0;
    commands_execute(G, "scoreboard players add * kills 1");
    CHECK("players add * (every holder)", commands_last_success() == 1 && commands_last_stat(2) == 3 && score_of("Player", "kills") == 10 && score_of("#fake", "kills") == 37, "n=%d aff=%d", commands_last_success(), commands_last_stat(2));
    CHECK("two wildcards", !strcmp(run("scoreboard players operation * kills += * kills"), RED "Only one user wildcard allowed"), "%s", last());

    /* trigger */
    CHECK("trigger without a score", !strcmp(run("trigger trig set 1"), RED "Invalid trigger name trig"), "%s", last());
    run("scoreboard players set Player trig 0");
    CHECK("trigger set (creative: success message)", !strcmp(run("trigger trig set 5"), "Trigger trig changed with set 5") && score_of("Player", "trig") == 5, "%s", last());
    CHECK("trigger locked afterwards", !strcmp(run("trigger trig add 1"), RED "Trigger trig is not enabled"), "%s", last());
    CHECK("players enable", !strcmp(run("scoreboard players enable Player trig"), "Enabled trigger trig for Player"), "%s", last());
    CHECK("trigger add", !strcmp(run("trigger trig add 2"), "Trigger trig changed with add 2") && score_of("Player", "trig") == 7, "%s", last());
    run("scoreboard players enable Player trig");
    CHECK("trigger bad mode", !strcmp(run("trigger trig mul 2"), RED "Invalid trigger mode mul"), "%s", last());
    CHECK("enable on a non-trigger", !strcmp(run("scoreboard players enable Player kills"), RED "Objective kills is not a trigger"), "%s", last());
    CHECK("trigger on a dummy objective", !strcmp(run("trigger kills set 1"), RED "Invalid trigger name kills"), "%s", last());

    /* tags */
    CHECK("players tag add", !strcmp(run("scoreboard players tag Player add red"), "Tag red added"), "%s", last());
    run("scoreboard players tag Player add blue");
    run("scoreboard players tag Player list");
    CHECK("players tag list (HashSet order)", !strcmp(line_back(1), GREEN "Tags on entity Player are:") && !strcmp(last(), "red and blue"), "%s | %s", line_back(1), last());
    CHECK("players tag remove missing", !strcmp(run("scoreboard players tag Player remove green"), RED "Entity didn't have the green tag"), "%s", last());
    Entity *o[64];
    CHECK("@a[tag=blue] finds the tagged player", commands_match_entities(G, NULL, "@a[tag=blue]", o, 64) == 1, "");
    run("scoreboard players tag Player remove red");
    run("scoreboard players tag Player remove blue");

    /* teams */
    CHECK("teams add", !strcmp(run("scoreboard teams add red Red Team"), "Added new team 'red' successfully") && !strcmp(sb_team("red")->display, "Red Team"), "%s", last());
    run("scoreboard teams add blue");
    CHECK("teams add existing", !strcmp(run("scoreboard teams add red"), RED "A team with the name 'red' already exists"), "%s", last());
    CHECK("teams join self", !strcmp(run("scoreboard teams join red"), "Added 1 player(s) to team red: Player") && sb_team_of("Player") == sb_team("red"), "%s", last());
    snprintf(cmd, sizeof cmd, "scoreboard teams join red %s %s", ua, ub);
    run(cmd);
    CHECK("teams join pigs by UUID", sb_team_of(ua) == sb_team("red") && sb_team_of(ub) == sb_team("red") && strstr(last(), "Added 2 player(s) to team red: "), "%s", last());
    CHECK("teams join unknown team", strstr(run("scoreboard teams join nope Player"), RED "Could not add 1 player(s) to team nope: Player") == last(), "%s", last());
    run("scoreboard teams list");
    CHECK("teams list", !strcmp(line_back(2), GREEN "Showing 2 teams on the scoreboard:") && !strcmp(line_back(1), "- red: 'Red Team' has 3 players") && !strcmp(last(), "- blue: 'blue' has 0 players"), "%s | %s", line_back(1), last());
    CHECK("teams list empty team", !strcmp(run("scoreboard teams list blue"), RED "Team blue has no players"), "%s", last());
    CHECK("teams option color", !strcmp(run("scoreboard teams option red color red"), "Set option color for team red to red") && !strcmp(sb_team("red")->prefix, "\xC2\xA7" "c"), "%s", last());
    CHECK("teams option color bold", !strcmp(run("scoreboard teams option red color bold"),
          RED "Usage: Valid values for option color are: black, dark_blue, dark_green, dark_aqua, dark_red, dark_purple, gold, gray, dark_gray, blue, green, aqua, red, light_purple, yellow, white and reset"), "%s", last());
    CHECK("teams option collisionRule without value (HashMap order)", !strcmp(run("scoreboard teams option red collisionRule"),
          RED "Usage: Valid values for option collisionrule are: always, pushOwnTeam, never and pushOtherTeams"), "%s", last());
    CHECK("teams option nametagVisibility", !strcmp(run("scoreboard teams option red nametagVisibility hideForOwnTeam"), "Set option nametagvisibility for team red to hideForOwnTeam") && sb_team("red")->nametag == SB_HIDE_OWN, "%s", last());
    CHECK("teams option unknown team", !strcmp(run("scoreboard teams option nope color red"), RED "No team was found by the name 'nope'"), "%s", last());
    /* CommandKill and CommandEntityData name the entity by getDisplayName: the team's prefix and suffix around it */
    CHECK("/entitydata on a player names it by its display name",
          !strcmp(run("entitydata @p {a:1}"), RED "\xC2\xA7" "cPlayer\xC2\xA7r\xC2\xA7r is a player and cannot be changed"), "%s", last());
    run("summon armor_stand ~ ~ ~ {CustomName:\"Bess\"}");
    CHECK("teams join an armor stand", strstr(run("scoreboard teams join red @e[type=armor_stand,name=Bess]"), "Added 1") == last(), "%s", last());
    CHECK("/kill names the entity by its display name",
          !strcmp(run("kill @e[type=armor_stand,name=Bess]"), "Killed \xC2\xA7" "cBess\xC2\xA7r\xC2\xA7r"), "%s", last());

    /* selectors with teams and scores */
    CHECK("@a[team=red]", commands_match_entities(G, NULL, "@a[team=red]", o, 64) == 1, "");
    CHECK("@e[type=pig,team=red]", commands_match_entities(G, NULL, "@e[type=pig,team=red]", o, 64) == 2, "");
    CHECK("@e[type=pig,team=!red] (the older pigs)", commands_match_entities(G, NULL, "@e[type=pig,team=!red]", o, 64) == 2, "");
    CHECK("@a[score_kills_min=10]", commands_match_entities(G, NULL, "@a[score_kills_min=10]", o, 64) == 1, "");
    CHECK("@a[score_kills=9]", commands_match_entities(G, NULL, "@a[score_kills=9]", o, 64) == 0, "");
    CHECK("@e[score_kills_min=2,score_kills=2] (pig a)", commands_match_entities(G, NULL, "@e[score_kills_min=2,score_kills=2]", o, 64) == 1 && o[0] == pa, "");

    /* teams: same team, friendly fire, collision, display names */
    CHECK("isOnSameTeam: pig and pig on red", living_is_on_same_team_default(pa, pb), "");
    CHECK("isOnSameTeam: player and pig on red", sb_entity_same_team(&p->e, pa), "");
    CHECK("canAttackPlayer: own team with friendly fire on", sb_can_attack_player(&p->e, &p->e), "");
    run("scoreboard teams option red friendlyfire false");
    CHECK("canAttackPlayer: own team without friendly fire", !sb_can_attack_player(&p->e, &p->e), "");
    run("scoreboard teams option red friendlyfire true");
    CHECK("collision: default rule pushes", sb_collision_ok(pa, pb), "");
    run("scoreboard teams option red collisionRule pushOtherTeams");
    CHECK("collision: pushOtherTeams still pushes team mates", sb_collision_ok(pa, pb) && sb_collision_ok(pa, &p->e), "");
    run("scoreboard teams option red collisionRule pushOwnTeam");
    CHECK("collision: pushOwnTeam ignores team mates", !sb_collision_ok(pa, pb), "");
    run("scoreboard teams option red collisionRule never");
    CHECK("collision: never", !sb_collision_ok(pa, &p->e), "");
    run("scoreboard teams option red collisionRule always");
    CHECK("/say with a team-formatted display name", !strcmp(run("say hi"), "[\xC2\xA7" "cPlayer\xC2\xA7r\xC2\xA7r] hi"), "%s", last());
    run("scoreboard teams option red deathMessageVisibility never");
    CHECK("death message hidden by the team rule", !sb_death_message_shown(&p->e), "");
    run("scoreboard teams option red deathMessageVisibility always");
    CHECK("death message shown with always", sb_death_message_shown(&p->e), "");

    /* criteria: kills (+ teamkill), deaths, stats, health */
    run("scoreboard objectives add tk teamkill.red");
    run("scoreboard players set Player kills 0");
    Entity *z = spawn(w, "zombie", 1.5, 4, 1.5, 0.0f);
    char uz[40];
    uuid_of(z, uz);
    snprintf(cmd, sizeof cmd, "scoreboard teams join red %s", uz);
    run(cmd);
    run("scoreboard objectives add kbt killedByTeam.red");
    DamageSource ds = ds_player(&p->e);
    entity_attack_from(z, &ds, 1000.0f);
    CHECK("totalKillCount: player kills a zombie", score_of("Player", "kills") == 1, "%d", score_of("Player", "kills"));
    CHECK("teamkill.red: the zombie was on red", score_of("Player", "tk") == 1, "%d", score_of("Player", "tk"));
    CHECK("killedByTeam.red: the zombie's UUID scored", score_of(uz, "kbt") == 1, "%d", score_of(uz, "kbt"));
    entity_set_dead(z);                            /* the end of the death animation */
    CHECK("Scoreboard.removeEntity: the dead zombie loses scores and team", score_of(uz, "kbt") == -999 && !sb_team_of(uz), "%d", score_of(uz, "kbt"));
    stats_on_jump(p);
    stats_on_jump(p);
    CHECK("stat.jump criteria", score_of("Player", "jumps") == 2, "%d", score_of("Player", "jumps"));
    p->e.health = 13.5f;
    commands_tick(G);
    CHECK("health criteria (ceil)", score_of("Player", "hp") == 14, "%d", score_of("Player", "hp"));
    p->e.hurtResistantTime = 0;                  /* the /kill of test_commands is still within the hurt resistance */
    run("kill");
    CHECK("deathCount", score_of("Player", "deaths") == 1, "%d", score_of("Player", "deaths"));
    p->dead = 0;
    p->e.health = 20.0f;

    /* EntityPlayerMP.onDeath -> getAttackingEntity().awardKillScore: a player killed by a player counts the killer's
     * totalKillCount and playerKillCount, teamkill.<victim's colour> for the killer, killedByTeam.<killer's colour>
     * for the victim, and the victim's deathCount */
    run("scoreboard objectives add pk playerKillCount");
    run("scoreboard players set Player kills 0");
    run("scoreboard players set Player tk 0");
    Player *victim = player_create(w);
    victim->e.custom_name = xstrdup("Victim");
    entity_set_position(&victim->e, 2.5, 4, 2.5);
    run("scoreboard teams join red Victim");
    DamageSource pds = ds_player(&p->e);
    entity_attack_from(&victim->e, &pds, 1000.0f);
    CHECK("PvP: the killer's totalKillCount and playerKillCount", score_of("Player", "kills") == 1 && score_of("Player", "pk") == 1,
          "kills %d pk %d", score_of("Player", "kills"), score_of("Player", "pk"));
    CHECK("PvP: teamkill.red for the killer, killedByTeam.red and deathCount for the victim",
          score_of("Player", "tk") == 1 && score_of("Victim", "kbt") == 1 && score_of("Victim", "deaths") == 1,
          "tk %d kbt %d deaths %d", score_of("Player", "tk"), score_of("Victim", "kbt"), score_of("Victim", "deaths"));
    run("scoreboard teams leave Victim");
    run("scoreboard players reset Victim");
    run("scoreboard objectives remove pk");
    /* not freed: the killer's combat state (last attacked entity) still points at it, as a dead player's would */

    /* CommandResultStats: /stats updates an existing score */
    run("scoreboard objectives add q dummy");
    run("stats entity Player set QueryResult Player q");
    run("time set 1234");
    run("time query daytime");
    CHECK("stats without a score does nothing", score_of("Player", "q") == -999, "%d", score_of("Player", "q"));
    run("scoreboard players set Player q 0");
    run("time query daytime");
    CHECK("stats QueryResult -> score", score_of("Player", "q") == 1234, "%d", score_of("Player", "q"));
    run("stats entity Player set SuccessCount @e[type=pig,team=red,c=1] q");
    snprintf(cmd, sizeof cmd, "scoreboard players set %s q 5", ua);
    run(cmd);
    run("gamerule keepInventory");
    CHECK("stats name resolved as a selector (pig a's UUID)", score_of(ua, "q") == 1, "%d", score_of(ua, "q"));
    run("stats entity Player clear SuccessCount");
    run("stats entity Player clear QueryResult");

    /* the client mirror */
    sb_sync_client();
    const NetObjective *side = net_sidebar_objective();
    CHECK("client mirror: sidebar objective", side && !strcmp(side->name, "kills") && !strcmp(side->display, "Mob Kills"), "%s", side ? side->name : "(none)");
    const NetScore *rows[15];
    int nr = net_sidebar_rows(rows, 15);
    CHECK("client mirror: '#' holders are hidden from the sidebar", nr == 2, "n=%d", nr);
    const NetTeam *nt = net_team_of("Player");
    CHECK("client mirror: teams", nt && !strcmp(nt->name, "red") && nt->color == 12, "");
    char dec[128];
    CHECK("client decoration of a pig on red", !strcmp(sb_client_decorate(pa, "Pig", dec, sizeof dec), "\xC2\xA7" "cPig\xC2\xA7r"), "%s", dec);
    run("scoreboard teams option red color blue");
    run("scoreboard objectives setdisplay sidebar.team.blue hp");
    sb_sync_client();
    side = net_sidebar_objective();
    CHECK("sidebar.team.<colour> wins for the player's team", side && !strcmp(side->name, "hp"), "%s", side ? side->name : "(none)");
    /* the client copy has no fixed limits: 40 teams and 300 scores all arrive */
    for (int i = 0; i < 40; i++) { char c[96]; snprintf(c, sizeof c, "scoreboard teams add many%d", i); run(c); }
    run("scoreboard objectives add manyobj dummy");
    run("scoreboard objectives setdisplay belowName manyobj");
    for (int i = 0; i < 300; i++) { char c[96]; snprintf(c, sizeof c, "scoreboard players set #f%d manyobj %d", i, i); run(c); }
    sb_sync_client();
    int teams_seen = 0, scores_seen = 0;
    for (int i = 0; i < g_net.team_cap; i++) teams_seen += g_net.teams[i].used && !strncmp(g_net.teams[i].name, "many", 4);
    for (int i = 0; i < g_net.score_cap; i++) scores_seen += g_net.scores[i].used && !strcmp(g_net.scores[i].objective, "manyobj");
    CHECK("client mirror: 40 extra teams and 300 scores", teams_seen == 40 && scores_seen == 300, "%d %d", teams_seen, scores_seen);
    for (int i = 0; i < 40; i++) { char c[96]; snprintf(c, sizeof c, "scoreboard teams remove many%d", i); run(c); }
    run("scoreboard objectives remove manyobj");
    sb_sync_client();

    /* tellraw / title: TextComponentUtils.processComponent */
    run("scoreboard players set Player q 77");
    CHECK("tellraw score component (\"*\" = the target)", !strcmp(run("tellraw @p {\"score\":{\"name\":\"*\",\"objective\":\"q\"}}"), "77\xC2\xA7r"), "%s", last());
    CHECK("tellraw score component with a selector", !strcmp(run("tellraw @p [\"v=\",{\"score\":{\"name\":\"@p\",\"objective\":\"q\"}}]"), "v=\xC2\xA7r" "77\xC2\xA7r"), "%s", last());
    CHECK("tellraw score without a score -> empty", !strcmp(run("tellraw @p [\"v=\",{\"score\":{\"name\":\"Nobody\",\"objective\":\"q\"}}]"), "v=\xC2\xA7r"), "%s", last());
    CHECK("tellraw score selector matching two -> notFound", !strcmp(run("tellraw @p {\"score\":{\"name\":\"@e[type=pig]\",\"objective\":\"q\"}}"), RED "Selector '@e[type=pig]' found nothing"), "%s", last());
    CHECK("tellraw selector component", strstr(run("tellraw @p {\"selector\":\"@e[type=pig,team=red]\"}"), "Pig\xC2\xA7r\xC2\xA7r and ") != NULL, "%s", last());

    /* removal and cleanup */
    CHECK("teams leave", !strcmp(run("scoreboard teams leave Player"), "Removed 1 player(s) from their teams: Player") && !sb_team_of("Player"), "%s", last());
    CHECK("teams leave again", !strcmp(run("scoreboard teams leave Player"), RED "Could not remove 1 player(s) from their teams: Player"), "%s", last());
    CHECK("teams empty", !strcmp(run("scoreboard teams empty red"), "Removed all 2 player(s) from team red"), "%s", last());
    CHECK("teams remove", !strcmp(run("scoreboard teams remove blue"), "Removed team blue") && !sb_team("blue"), "%s", last());
    CHECK("objectives remove", !strcmp(run("scoreboard objectives remove kills"), "Removed objective 'kills' successfully") && !sb_objective("kills") && !sb_display_slot(1), "%s", last());
    run("scoreboard players list #fake");
    CHECK("holders keep their empty score map (getObjectiveNames)", !strcmp(last(), RED "Player #fake has no scores recorded"), "%s", last());
    entity_set_dead(pa);
    entity_set_dead(pb);
    world_remove_dead_entities(w);
}

/* ScoreboardSaveData round trip through <world>/data/scoreboard.dat in a scratch save */
static void test_scoreboard_save(void) {
    World *old = G->world;
    World *w = world_create("sbtest_tmp", "sbtest", 7, 1, "flat");
    if (!w) { CHECK("scratch world", 0, ""); return; }
    G->world = w;
    w->game = G;
    run("scoreboard objectives add k totalKillCount Kills");
    run("scoreboard objectives setdisplay sidebar k");
    run("scoreboard players set Player k 42");
    run("scoreboard players set Player k 42");
    run("scoreboard teams add t Team T");
    run("scoreboard teams option t color gold");
    run("scoreboard teams option t nametagVisibility never");
    run("scoreboard teams join t Player");
    sb_close();
    Nbt *root = nbt_load_gzip("sbtest_tmp/data/scoreboard.dat");
    const Nbt *d = root ? nbt_get(root, "data") : NULL;
    const Nbt *objs = d ? nbt_get(d, "Objectives") : NULL, *teams = d ? nbt_get(d, "Teams") : NULL;
    CHECK("scoreboard.dat: data{Objectives, PlayerScores, Teams, DisplaySlots}", objs && objs->count == 1 && nbt_get(d, "PlayerScores") &&
          teams && teams->count == 1 && !strcmp(nbt_string(nbt_get(d, "DisplaySlots"), "slot_1", ""), "k"), "");
    if (objs && objs->count)
        CHECK("scoreboard.dat: objective keys", !strcmp(nbt_string(objs->children[0], "CriteriaName", ""), "totalKillCount") &&
              !strcmp(nbt_string(objs->children[0], "DisplayName", ""), "Kills") && !strcmp(nbt_string(objs->children[0], "RenderType", ""), "integer"), "");
    if (teams && teams->count)
        CHECK("scoreboard.dat: team keys", !strcmp(nbt_string(teams->children[0], "TeamColor", ""), "gold") &&
              !strcmp(nbt_string(teams->children[0], "NameTagVisibility", ""), "never") && nbt_int(teams->children[0], "AllowFriendlyFire", 0) == 1 &&
              !strcmp(nbt_string(teams->children[0], "CollisionRule", ""), "always"), "");
    nbt_free(root);
    CHECK("reloaded from disk", score_of("Player", "k") == 42 && sb_team_of("Player") && sb_team_of("Player")->nametag == SB_NEVER &&
          sb_display_slot(1) == sb_objective("k"), "%d", score_of("Player", "k"));
    /* EntityHasScore (loot condition entity_scores) through a world loot table */
    dir_create("sbtest_tmp/data/loot_tables");
    dir_create("sbtest_tmp/data/loot_tables/test");
    const char *table = "{\"pools\":[{\"rolls\":1,\"conditions\":[{\"condition\":\"entity_scores\",\"entity\":\"this\","
                        "\"scores\":{\"k\":{\"min\":40,\"max\":45}}}],\"entries\":[{\"type\":\"item\",\"name\":\"minecraft:diamond\"}]}]}";
    file_write("sbtest_tmp/data/loot_tables/test/scored.json", (const uint8_t *)table, strlen(table));
    loot_set_world_dir("sbtest_tmp");
    JRandom r;
    jr_seed(&r, 1);
    LootCtx ctx = {&G->player->e, NULL, NULL, 0.0f, 0};
    ItemStack out[4];
    int n = loot_generate("test:scored", &r, &ctx, out, 4);
    CHECK("entity_scores: 42 in 40..45 -> diamond", n == 1 && out[0].id == 264, "n=%d", n);
    for (int i = 0; i < n; i++) stack_free(&out[i]);
    run("scoreboard players set Player k 46");
    n = loot_generate("test:scored", &r, &ctx, out, 4);
    CHECK("entity_scores: 46 not in range -> nothing", n == 0, "n=%d", n);
    for (int i = 0; i < n; i++) stack_free(&out[i]);
    run("scoreboard players reset Player k");
    n = loot_generate("test:scored", &r, &ctx, out, 4);
    CHECK("entity_scores: no score -> nothing", n == 0, "n=%d", n);
    for (int i = 0; i < n; i++) stack_free(&out[i]);
    loot_set_world_dir("");
    sb_close();
    world_close(w);
    delete_tree("sbtest_tmp");
    G->world = old;
    sb_clear();
}

static void test_tab(void) {
    char out[64][64];
    int n = commands_tab_complete(G, "/scoreboard objectives add x deathC", out, 64);
    CHECK("tab scoreboard criteria", n == 1 && !strcmp(out[0], "deathCount"), "n=%d", n);
    n = commands_tab_complete(G, "/scoreboard teams option t collisionRule ", out, 64);
    CHECK("tab collision rules (HashMap order)", n == 4 && !strcmp(out[0], "always") && !strcmp(out[1], "pushOwnTeam") && !strcmp(out[2], "never"), "n=%d", n);
    n = commands_tab_complete(G, "/scoreboard objectives setdisplay sidebar.team.dark_r", out, 64);
    CHECK("tab display slots", n == 1 && !strcmp(out[0], "sidebar.team.dark_red"), "n=%d", n);
    n = commands_tab_complete(G, "/playsound block.note.har", out, 64);
    CHECK("tab playsound event (ResourceLocation path)", n == 1 && !strcmp(out[0], "minecraft:block.note.harp"), "n=%d %s", n, n ? out[0] : "");
    n = commands_tab_complete(G, "/stopsound @p master entity.pig.amb", out, 64);
    CHECK("tab stopsound event", n == 1 && !strcmp(out[0], "minecraft:entity.pig.ambient"), "n=%d", n);
    n = commands_tab_complete(G, "/playsound x ", out, 64);
    CHECK("tab sound categories (HashMap order)", n == 10 && !strcmp(out[0], "voice") && !strcmp(out[9], "player"), "n=%d %s", n, n ? out[0] : "");
    n = commands_tab_complete(G, "/sc", out, 64);
    CHECK("tab /sc -> /scoreboard", n == 1 && !strcmp(out[0], "/scoreboard"), "n=%d", n);
    n = commands_tab_complete(G, "/t", out, 64);
    CHECK("tab command names in commandMap (HashMap) order", n == 11 && !strcmp(out[0], "/tellraw") && !strcmp(out[1], "/tell") && !strcmp(out[10], "/tp"), "n=%d %s", n, n ? out[0] : "");
    n = commands_tab_complete(G, "/gam", out, 64);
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
    test_scoreboard();
    test_scoreboard_save();
    test_tab();
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
