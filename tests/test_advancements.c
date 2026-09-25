/* test_advancements.c - headless checks for advancements.c / stats.c: loading every advancement from the client jar
 * (count, tree structure, display info, tree layout), trigger matching (inventory_changed, consume_item,
 * player_killed_entity with entity type + distance predicates, placed_block, changed_dimension, location biome),
 * progress JSON round trip + file save / load, statistics naming / merging / formatting and JSON round trip.
 * Uses a throw-away flat world under build/advtest/world (never 1.12.2/saves).
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/advtest
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/advtest/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_advancements.c $(find src -name '*.o' ! -name game.o) \
 *     build/advtest/game_nomain.o -o build/test_advancements.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_advancements.exe ..
 */
#include "../src/advancements.h"
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/gui.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-64s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

static int crit_obtained(const char *adv, const char *crit) {
    Advancement *a = adv_get(adv);
    for (int i = 0; a && i < a->criteria_count; i++)
        if (!strcmp(a->criteria[i].name, crit)) return adv_player_obtained(NULL, a, i, NULL);
    return -1;
}

static void clear_inventory(Player *p) {
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("no default resources under %s (import them with --import-jar)\n", root); return 1; }
    i18n_load("en_us");

    /* ------------------------------------------------------------ registry */
    int n = advancements_init();
    int displays = 0, recipes = 0;
    for (int i = 0; i < n; i++) {
        displays += adv_at(i)->has_display;
        recipes += !strncmp(adv_at(i)->id, "minecraft:recipes/", 18);
    }
    CHECK("advancements loaded from the jar", n == 488, "count %d (display %d, recipes/ %d)", n, displays, recipes);
    CHECK("display advancements", displays == 55, "%d", displays);
    CHECK("root tabs", adv_root_count() == 5, "%d: %s %s %s %s %s", adv_root_count(), adv_root_at(0) ? adv_root_at(0)->id : "-",
          adv_root_at(1) ? adv_root_at(1)->id : "-", adv_root_at(2) ? adv_root_at(2)->id : "-", adv_root_at(3) ? adv_root_at(3)->id : "-",
          adv_root_at(4) ? adv_root_at(4)->id : "-");
    Advancement *story = adv_get("story/root"), *mine = adv_get("minecraft:story/mine_stone");
    CHECK("story/root exists with display", story && story->has_display && !story->parent, "%p", (void *)story);
    CHECK("story/mine_stone parent is story/root", mine && mine->parent == story, "parent %s", mine && mine->parent ? mine->parent->id : "-");
    char title[256], desc[256];
    adv_title(story, title, sizeof title);
    adv_description(story, desc, sizeof desc);
    CHECK("story/root title / description translated", !strcmp(title, "Minecraft") && strlen(desc) > 5, "'%s' / '%s'", title, desc);
    CHECK("story/root icon grass, background stone, no toast / chat",
          story && story->icon.id == 2 && !strcmp(story->background, "textures/gui/advancements/backgrounds/stone.png") &&
              !story->show_toast && !story->announce_to_chat, "icon %d bg %s", story ? story->icon.id : -1, story ? story->background : "");
    int story_children = story ? story->child_count : 0;
    CHECK("story/root children", story_children >= 1, "%d (first %s)", story_children, story_children ? story->children[0]->id : "-");
    Advancement *rts = adv_get("nether/return_to_sender");
    CHECK("nether/return_to_sender: challenge, 50 xp", rts && rts->frame == FRAME_CHALLENGE && rts->reward_experience == 50, "frame %d xp %d",
          rts ? (int)rts->frame : -1, rts ? rts->reward_experience : -1);
    Advancement *diet = adv_get("husbandry/balanced_diet");
    CHECK("husbandry/balanced_diet: 1 requirement per food", diet && diet->criteria_count == diet->requirement_count && diet->criteria_count > 30,
          "criteria %d groups %d", diet ? diet->criteria_count : 0, diet ? diet->requirement_count : 0);
    Advancement *seed = adv_get("husbandry/plant_seed");
    CHECK("husbandry/plant_seed: one OR group of 5", seed && seed->requirement_count == 1 && seed->requirement_len[0] == 5, "%d",
          seed ? seed->requirement_count : -1);
    Advancement *rroot = adv_get("recipes/root");
    CHECK("recipes/root has no display, recipes are its children", rroot && !rroot->has_display && rroot->child_count > 400, "children %d",
          rroot ? rroot->child_count : -1);
    CHECK("tree layout: root at column 0, mine_stone at column 1", story && mine && story->x == 0.0f && mine->x == 1.0f, "root (%g,%g) mine (%g,%g)",
          story ? story->x : -1, story ? story->y : -1, mine ? mine->x : -1, mine ? mine->y : -1);
    int unknown = 0;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < adv_at(i)->criteria_count; k++) unknown += adv_at(i)->criteria[k].trigger == TRIG_UNKNOWN;
    CHECK("every criterion trigger is known", unknown == 0, "%d unknown", unknown);

    /* ------------------------------------------------------------ dates */
    int64_t t0 = 1505725200;   /* 2017-09-18 09:00:00 UTC */
    char date[64];
    adv_format_date(t0, date, sizeof date);
    int64_t t1 = 0;
    CHECK("date format / parse round trip", adv_parse_date(date, &t1) && t1 == t0, "'%s' -> %lld", date, (long long)t1);
    CHECK("date parse with explicit zone", adv_parse_date("2017-09-18 11:00:00 +0200", &t1) && t1 == t0, "%lld", (long long)t1);

    /* ------------------------------------------------------------ a real (throw-away) world + player */
    dir_create("advtest");
    dir_create("advtest/world");
    World *w = world_create("advtest/world", "advtest", 555, 0, "flat");
    if (!w) { printf("could not create advtest/world\n"); return 1; }
    Game *g = &g_game;
    w->game = g;
    g->world = w;
    Player *p = player_create(w);
    g->player = p;
    entity_set_position(&p->e, 0.5, 4.0, 0.5);
    world_get_chunk(w, 0, 0);
    advancements_load(g);
    stats_load(g);

    CHECK("nothing visible before any progress", !adv_is_visible(story), "visible %d", adv_is_visible(story));
    p->main[0] = stack_make(58, 1, 0);   /* crafting table */
    adv_trigger_inventory_changed(p);
    CHECK("inventory_changed: crafting table grants story/root", adv_is_done(story) && crit_obtained("story/root", "crafting_table") == 1,
          "done %d", adv_is_done(story));
    CHECK("story/root and its children become visible", adv_is_visible(story) && adv_is_visible(mine), "%d %d", adv_is_visible(story),
          adv_is_visible(mine));
    CHECK("story/mine_stone not done yet", !adv_is_done(mine), "%d", adv_is_done(mine));
    p->main[5] = stack_make(4, 3, 0);    /* cobblestone */
    adv_trigger_inventory_changed(p);
    CHECK("inventory_changed: cobblestone grants story/mine_stone", adv_is_done(mine), "%d", adv_is_done(mine));
    int unlocked = adv_unlocked_recipe_count();
    CHECK("recipe advancements rewarded recipes", unlocked > 0 && adv_recipe_unlocked("minecraft:stone_pickaxe"), "%d unlocked, stone_pickaxe %d",
          unlocked, adv_recipe_unlocked("stone_pickaxe"));
    int chat_before = g->chat_count;
    /* iron tools: story/iron_tools needs an iron pickaxe */
    p->main[6] = stack_make(257, 1, 0);
    adv_trigger_inventory_changed(p);
    Advancement *iron = adv_get("story/iron_tools");
    CHECK("inventory_changed: iron pickaxe grants story/iron_tools (needs no parent)", iron && adv_is_done(iron), "%d", iron ? adv_is_done(iron) : -1);
    CHECK("chat announcement for a task", g->chat_count > chat_before, "'%s'", g->chat_count ? g->chat[g->chat_count - 1].text : "");
    /* item predicate with durability bounds: nothing in vanilla, check through a damaged pickaxe not matching count>=2 */
    clear_inventory(p);
    adv_trigger_inventory_changed(p);

    /* consume_item */
    ItemStack apple = stack_make(260, 1, 0);
    adv_trigger_consume_item(p, &apple);
    CHECK("consume_item: apple -> balanced_diet.apple", crit_obtained("husbandry/balanced_diet", "apple") == 1, "%d",
          crit_obtained("husbandry/balanced_diet", "apple"));
    CHECK("balanced_diet percent / progress text", adv_percent(diet) > 0.0f && adv_percent(diet) < 0.1f, "%.3f", adv_percent(diet));
    char prog[32];
    adv_progress_text(diet, prog, sizeof prog);
    CHECK("progress text", prog[0] == '1' && prog[1] == '/', "'%s'", prog);

    /* player_killed_entity: entity type + DamageSourcePredicate */
    Entity *zombie = entity_create(w, entity_type_by_name("minecraft:zombie"));
    entity_set_position(zombie, 3.5, 4.0, 0.5);
    DamageSource ds = ds_player(&p->e);
    adv_on_death(zombie, &ds);
    CHECK("player_killed_entity: zombie -> adventure/kill_a_mob", adv_is_done(adv_get("adventure/kill_a_mob")), "%d",
          adv_is_done(adv_get("adventure/kill_a_mob")));
    CHECK("kill_all_mobs zombie criterion", crit_obtained("adventure/kill_all_mobs", "zombie") == 1, "%d",
          crit_obtained("adventure/kill_all_mobs", "zombie"));
    CHECK("stats: mobKills + killEntity.Zombie", stat_get("stat.mobKills") == 1 && stat_get("stat.killEntity.Zombie") == 1, "%d %d",
          stat_get("stat.mobKills"), stat_get("stat.killEntity.Zombie"));
    /* sniper duel: skeleton killed by a projectile at >= 50 blocks horizontal distance */
    Entity *skel = entity_create(w, entity_type_by_name("minecraft:skeleton"));
    entity_set_position(skel, 20.5, 4.0, 0.5);
    Entity *arrow = entity_create(w, entity_type_by_name("minecraft:arrow"));
    DamageSource ads = ds_arrow(arrow, &p->e);
    adv_on_death(skel, &ads);
    CHECK("sniper_duel: 20 blocks is too close", !adv_is_done(adv_get("adventure/sniper_duel")), "%d", adv_is_done(adv_get("adventure/sniper_duel")));
    Entity *skel2 = entity_create(w, entity_type_by_name("minecraft:skeleton"));
    entity_set_position(skel2, 60.5, 4.0, 0.5);
    adv_on_death(skel2, &ads);
    CHECK("sniper_duel: 60 blocks with an arrow", adv_is_done(adv_get("adventure/sniper_duel")), "%d", adv_is_done(adv_get("adventure/sniper_duel")));

    /* placed_block through the item use bracket: wheat seeds on farmland */
    world_set_state(w, 2, 3, 2, block_by_name("farmland")->default_state, 2);
    world_set_air(w, 2, 4, 2);
    p->main[p->current_item] = stack_make(295, 4, 0);
    AdvUseSnapshot snap;
    adv_use_begin(&snap, p, 0, 2, 3, 2, FACE_UP);
    world_set_state(w, 2, 4, 2, block_by_name("wheat")->default_state, 2);   /* what ItemSeeds.onItemUse does */
    p->main[p->current_item].count--;
    adv_use_end(&snap, 1);
    CHECK("placed_block: wheat -> husbandry/plant_seed", adv_is_done(seed), "%d", adv_is_done(seed));
    CHECK("stats: useItem wheat_seeds", stat_get("stat.useItem.minecraft.wheat_seeds") == 1, "%d", stat_get("stat.useItem.minecraft.wheat_seeds"));

    /* changed_dimension */
    adv_trigger_changed_dimension(p, 0, -1);
    CHECK("changed_dimension to the_nether -> story/enter_the_nether", adv_is_done(adv_get("story/enter_the_nether")), "%d",
          adv_is_done(adv_get("story/enter_the_nether")));
    /* location with a biome (adventuring_time); the flat world is plains */
    adv_trigger_location(p);
    CHECK("location: plains -> adventuring_time.plains", crit_obtained("adventure/adventuring_time", "plains") == 1, "%d (biome %d)",
          crit_obtained("adventure/adventuring_time", "plains"), world_get_biome(w, 0, 0));
    /* effects_changed */
    entity_add_potion(&p->e, EFF_SPEED, 200, 0, 0, 1);
    adv_trigger_effects_changed(p);
    CHECK("effects_changed: speed -> nether/all_effects.minecraft:speed? (needs all)", !adv_is_done(adv_get("nether/all_effects")), "%d",
          adv_is_done(adv_get("nether/all_effects")));

    /* ------------------------------------------------------------ progress JSON round trip */
    char *json = adv_progress_to_json();
    int done_before = 0, crit_before = 0;
    for (int i = 0; i < n; i++) {
        done_before += adv_is_done(adv_at(i));
        for (int k = 0; k < adv_at(i)->criteria_count; k++) crit_before += adv_player_obtained(NULL, adv_at(i), k, NULL);
    }
    adv_reset_progress();
    CHECK("reset clears progress", !adv_is_done(story), "%d", adv_is_done(story));
    int applied = adv_progress_from_json(json);
    int done_after = 0, crit_after = 0;
    for (int i = 0; i < n; i++) {
        done_after += adv_is_done(adv_at(i));
        for (int k = 0; k < adv_at(i)->criteria_count; k++) crit_after += adv_player_obtained(NULL, adv_at(i), k, NULL);
    }
    char *json2 = adv_progress_to_json();
    CHECK("progress JSON round trip", done_after == done_before && crit_after == crit_before && !strcmp(json, json2),
          "%d entries, done %d/%d, criteria %d/%d", applied, done_after, done_before, crit_after, crit_before);
    {
        char head[200];
        snprintf(head, sizeof head, "%.180s", json);
        for (char *c = head; *c; c++) if (*c == '\n') *c = '|';
        printf("    json: %s...\n", head);
    }
    free(json2);

    /* file save / load under <world>/advancements/<uuid>.json */
    advancements_save(g);
    char uuid[40], path[512];
    uuid_to_string(p->e.uuid_most, p->e.uuid_least, uuid);
    snprintf(path, sizeof path, "advtest/world/advancements/%s.json", uuid);
    CHECK("advancements file written", file_exists(path), "%s", path);
    adv_reset_progress();
    advancements_load(g);
    char *json3 = adv_progress_to_json();
    CHECK("advancements file load", !strcmp(json, json3), "%zu bytes", strlen(json3));
    free(json3);
    free(json);
    w->read_only = 1;
    adv_reset_progress();
    adv_trigger_inventory_changed(p);   /* nothing in the inventory */
    remove(path);
    advancements_save(g);
    CHECK("read-only worlds are not written", !file_exists(path), "%s", path);
    w->read_only = 0;

    /* ------------------------------------------------------------ statistics */
    stats_reset();
    stat_add(NULL, "stat.walkOneCm", 123456);
    stat_add(NULL, "stat.playOneMinute", 72000);
    stat_add(NULL, "stat.jump", 1234567);
    stat_add(NULL, "stat.damageDealt", 125);
    stat_add_item(NULL, "stat.craftItem.", 280, 4);
    stat_add_mined(NULL, block_by_name("stone")->default_state);
    stat_add_mined(NULL, block_by_name("grass")->default_state);
    stat_add_item(NULL, "stat.breakItem.", 257, 1);
    stat_add_item(NULL, "stat.breakItem.", 280, 1);   /* sticks are not damageable: no stat */
    CHECK("stat names: craftItem stick", stat_get("stat.craftItem.minecraft.stick") == 4, "%d", stat_get("stat.craftItem.minecraft.stick"));
    CHECK("stat names: mineBlock stone", stat_get("stat.mineBlock.minecraft.stone") == 1, "%d", stat_get("stat.mineBlock.minecraft.stone"));
    CHECK("similar blocks: grass counts as dirt", stat_get("stat.mineBlock.minecraft.dirt") == 1 && stat_get("stat.mineBlock.minecraft.grass") == 0,
          "dirt %d grass %d", stat_get("stat.mineBlock.minecraft.dirt"), stat_get("stat.mineBlock.minecraft.grass"));
    CHECK("breakItem only for damageable items", stat_get("stat.breakItem.minecraft.iron_pickaxe") == 1 && stat_get("stat.breakItem.minecraft.stick") == 0,
          "%d", stat_get("stat.breakItem.minecraft.iron_pickaxe"));
    char f1[64], f2[64], f3[64], f4[64], f5[64];
    stat_format("stat.walkOneCm", 123456, f1, sizeof f1);
    stat_format("stat.playOneMinute", 72000, f2, sizeof f2);
    stat_format("stat.jump", 1234567, f3, sizeof f3);
    stat_format("stat.damageDealt", 125, f4, sizeof f4);
    stat_format("stat.sneakTime", 7, f5, sizeof f5);
    CHECK("stat formatting", !strcmp(f1, "1.23 km") && !strcmp(f2, "1.00 h") && !strcmp(f3, "1,234,567") && !strcmp(f4, "12.50") && !strcmp(f5, "0.35 s"),
          "'%s' '%s' '%s' '%s' '%s'", f1, f2, f3, f4, f5);
    char *sj = stats_to_json();
    int entries = stats_count();
    stats_reset();
    int loaded = stats_from_json(sj);
    char *sj2 = stats_to_json();
    CHECK("stats JSON round trip", loaded == entries && !strcmp(sj, sj2) && stat_get("stat.jump") == 1234567, "%d entries: %s", loaded, sj2);
    free(sj2);
    stats_save(g);
    snprintf(path, sizeof path, "advtest/world/stats/%s.json", uuid);
    stats_reset();
    stats_load(g);
    char *sj3 = stats_to_json();
    CHECK("stats file save / load", file_exists(path) && !strcmp(sj, sj3), "%s", path);
    free(sj3);
    free(sj);
    CHECK("stats: object form {\"value\":n} accepted", stats_from_json("{\"stat.deaths\":{\"value\":7}}") == 1 && stat_get("stat.deaths") == 7, "%d",
          stat_get("stat.deaths"));

    printf("\n%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
