/* test_advancements.c - headless checks for advancements.c / stats.c: loading every advancement from the client jar
 * (count, tree structure, display info, tree layout), trigger matching (inventory_changed, consume_item,
 * player_killed_entity with entity type + distance predicates, placed_block, changed_dimension, location biome),
 * progress JSON round trip + file save / load, statistics naming / merging / formatting and JSON round trip.
 * Uses a throw-away flat world under build/advtest/world (never the user's saves).
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/advtest
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/advtest/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_advancements.c $(find src -name '*.o' ! -name game.o) \
 *     build/advtest/game_nomain.o -o build/test_advancements.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_advancements.exe ..
 */
#include "../src/advancements.h"
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/gui.h"
#include "../src/crafting.h"   /* crafting_result_allowed */
#include "../src/commands.h"   /* /reload */
#include "../src/container.h"  /* the inventory's crafting grid (SlotCrafting) */
#include "../src/stats.h"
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

/* the same lines in any order. PlayerAdvancements.load sorts the advancements by their first criterion date (to the
 * second), so a progress map whose grants straddled a second boundary out of map order comes back reordered - vanilla
 * does the same - and a byte comparison of the first round trip failed now and then on the clock alone. */
static int line_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static char **split_sorted(const char *s, int *n) {
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    memcpy(copy, s, len + 1);
    int cap = 1;
    for (const char *c = s; *c; c++) cap += *c == '\n';
    char **v = malloc(sizeof(char *) * ((size_t)cap + 1));
    *n = 0;
    for (char *tok = strtok(copy, "\n"); tok; tok = strtok(NULL, "\n")) v[(*n)++] = tok;
    qsort(v, (size_t)*n, sizeof(char *), line_cmp);
    v[*n] = copy;   /* freed by the caller through v[n] */
    return v;
}
static int same_lines(const char *a, const char *b) {
    int na, nb, same;
    char **va = split_sorted(a, &na), **vb = split_sorted(b, &nb);
    same = na == nb;
    for (int i = 0; same && i < na; i++) same = !strcmp(va[i], vb[i]);
    free(va[na]); free(vb[nb]); free(va); free(vb);
    return same;
}

static void clear_inventory(Player *p) {
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("no default resources under %s (download them with --fetch-assets)\n", root); return 1; }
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
    dir_delete_tree("advtest/world");   /* a fresh world each run: an earlier run's files (its own advancements) stay out */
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
    /* the kill is getAttackingEntity's (a player's hit sets attackingPlayer) */
    entity_living(zombie)->attacking_player = &p->e;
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
    entity_living(skel)->attacking_player = &p->e;
    adv_on_death(skel, &ads);
    CHECK("sniper_duel: 20 blocks is too close", !adv_is_done(adv_get("adventure/sniper_duel")), "%d", adv_is_done(adv_get("adventure/sniper_duel")));
    Entity *skel2 = entity_create(w, entity_type_by_name("minecraft:skeleton"));
    entity_set_position(skel2, 60.5, 4.0, 0.5);
    entity_living(skel2)->attacking_player = &p->e;
    adv_on_death(skel2, &ads);
    {
        /* getAttackingEntity, not the damage source: a zombie the player knocked off a cliff (fall damage, no
         * source) is still the player's kill; one nobody hit is nobody's */
        int before = stat_get("stat.mobKills");
        Entity *z2 = entity_create(w, entity_type_by_name("minecraft:zombie"));
        entity_set_position(z2, 5.5, 4.0, 0.5);
        DamageSource fall = {DMG_FALL, "fall", NULL, NULL, 0, 0.0f};
        adv_on_death(z2, &fall);
        int none = stat_get("stat.mobKills") - before;
        entity_living(z2)->attacking_player = &p->e;
        adv_on_death(z2, &fall);
        int one = stat_get("stat.mobKills") - before;
        CHECK("kills: getAttackingEntity's, whatever killed it", none == 0 && one == 1, "%d %d", none, one);
        entity_free(z2);
    }
    CHECK("sniper_duel: 60 blocks with an arrow", adv_is_done(adv_get("adventure/sniper_duel")), "%d", adv_is_done(adv_get("adventure/sniper_duel")));

    /* placed_block from ItemSeeds.onItemUse itself (item.c), and stat.useItem from ItemStack.onItemUse's SUCCESS */
    world_set_state(w, 2, 3, 2, block_by_name("farmland")->default_state, 2);
    world_set_air(w, 2, 4, 2);
    p->main[p->current_item] = stack_make(295, 4, 0);
    int used_r = player_use_item_on_block_ex(p, 2, 3, 2, FACE_UP, v3d(2.5, 4.0, 2.5), 0, 1);
    CHECK("placed_block: wheat -> husbandry/plant_seed", used_r && adv_is_done(seed), "%d %d", used_r, adv_is_done(seed));
    CHECK("stats: useItem wheat_seeds", stat_get("stat.useItem.minecraft.wheat_seeds") == 1, "%d", stat_get("stat.useItem.minecraft.wheat_seeds"));
    used_r = player_use_item_on_block_ex(p, 2, 4, 2, FACE_UP, v3d(2.5, 5.0, 2.5), 0, 1);   /* seeds on the crop: FAIL */
    CHECK("stats: a failed onItemUse counts nothing", !used_r && stat_get("stat.useItem.minecraft.wheat_seeds") == 1, "%d %d", used_r,
          stat_get("stat.useItem.minecraft.wheat_seeds"));

    /* ------------------------------------------------------------ stat.useItem at vanilla's own call points */
    {
        ItemStack *hand = &p->main[p->current_item];
        #define USE_STAT(name) stat_get("stat.useItem.minecraft." name)
        #define HOLD(id, n, dmg) do { stack_free(hand); *hand = stack_make(id, n, dmg); } while (0)
        p->e.rotationYaw = 0.0f; p->e.rotationPitch = 0.0f;
        /* the throwables count every throw (ItemSnowball after the shrink); creative counts too */
        HOLD(332, 4, 0);
        player_use_item(p, 0);
        CHECK("useItem: a thrown snowball", USE_STAT("snowball") == 1 && hand->count == 3, "%d count %d", USE_STAT("snowball"), hand->count);
        p->is_creative = 1;
        player_use_item(p, 0);
        p->is_creative = 0;
        CHECK("useItem: creative throws count too", USE_STAT("snowball") == 2 && hand->count == 3, "%d count %d", USE_STAT("snowball"), hand->count);
        /* ItemFishingRod: the cast counts, the retraction does not */
        HOLD(346, 1, 0);
        player_use_item(p, 0);
        int cast = USE_STAT("fishing_rod");
        player_use_item(p, 0);
        CHECK("useItem: fishing rod cast 1, retraction 0", cast == 1 && USE_STAT("fishing_rod") == 1, "%d %d", cast, USE_STAT("fishing_rod"));
        /* ItemCarrotOnAStick: counted when it does NOT boost a pig (it answers PASS then) */
        HOLD(398, 1, 0);
        player_use_item(p, 0);
        CHECK("useItem: carrot on a stick off a pig", USE_STAT("carrot_on_a_stick") == 1, "%d", USE_STAT("carrot_on_a_stick"));
        /* ItemEmptyMap: counted only when maps are left over (the last map returns the filled one first) */
        HOLD(395, 2, 0);
        player_use_item(p, 0);
        int maps1 = USE_STAT("map");
        player_use_item(p, 0);
        CHECK("useItem: empty map 1 of 2 counts, the last does not", maps1 == 1 && USE_STAT("map") == 1 && hand->id == 358, "%d %d held %d",
              maps1, USE_STAT("map"), hand->id);
        for (int i = 0; i < INV_MAIN; i++) if (p->main[i].id == 358) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
        /* ItemBucket: filling counts the empty bucket, emptying the full one; ItemGlassBottle counts its filling */
        world_set_state(w, 0, 3, 0, block_by_name("water")->default_state, 2);
        p->e.rotationPitch = 90.0f;
        HOLD(325, 1, 0);
        player_use_item(p, 0);
        CHECK("useItem: a bucket filled with water", USE_STAT("bucket") == 1 && hand->id == 326, "%d held %d", USE_STAT("bucket"), hand->id);
        player_use_item(p, 0);
        CHECK("useItem: the water bucket emptied", USE_STAT("water_bucket") == 1 && hand->id == 325, "%d held %d", USE_STAT("water_bucket"), hand->id);
        HOLD(374, 2, 0);
        player_use_item(p, 0);
        CHECK("useItem: a glass bottle filled", USE_STAT("glass_bottle") == 1, "%d", USE_STAT("glass_bottle"));
        for (int i = 0; i < INV_MAIN; i++) if (p->main[i].id == 373) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
        HOLD(325, 1, 0);
        p->e.rotationPitch = -90.0f;   /* nothing in reach: PASS, nothing counted */
        player_use_item(p, 0);
        CHECK("useItem: a bucket with nothing hit", USE_STAT("bucket") == 1, "%d", USE_STAT("bucket"));
        p->e.rotationPitch = 0.0f;
        /* ItemFood / ItemPotion / ItemBucketMilk count in onItemUseFinish; a shield's use never does */
        p->food.food_level = 10;
        HOLD(260, 2, 0);
        player_use_item(p, 0);
        int begun = USE_STAT("apple");
        player_item_use_finished(p);
        CHECK("useItem: an apple counts when eaten, not when begun", begun == 0 && USE_STAT("apple") == 1 && hand->count == 1, "%d %d count %d",
              begun, USE_STAT("apple"), hand->count);
        HOLD(442, 1, 0);
        player_use_item(p, 0);
        player_item_use_finished(p);
        CHECK("useItem: a shield finished counts nothing", USE_STAT("shield") == 0, "%d", USE_STAT("shield"));
        /* ItemBow.onPlayerStoppedUsing: a shot counts, a short draw does not */
        HOLD(261, 1, 0);
        p->main[20] = stack_make(262, 8, 0);
        entity_player_release_bow(&p->e, hand, 2);
        int short_draw = USE_STAT("bow");
        entity_player_release_bow(&p->e, hand, 20);
        CHECK("useItem: bow 0 for a short draw, 1 for a shot", short_draw == 0 && USE_STAT("bow") == 1 && p->main[20].count == 7, "%d %d arrows %d",
              short_draw, USE_STAT("bow"), p->main[20].count);
        stack_free(&p->main[20]); memset(&p->main[20], 0, sizeof p->main[20]);
        /* a sword in the air counts nothing (it has no use of its own) */
        HOLD(267, 1, 0);
        player_use_item(p, 0);
        CHECK("useItem: a sword right-clicked in the air", USE_STAT("iron_sword") == 0, "%d", USE_STAT("iron_sword"));
        /* ItemMonsterPlacer: onItemUse succeeds (counted) even when the egg names nothing to spawn; on a spawner it
         * sets the spawner's entity; aimed at a liquid (onItemRightClick) it spawns the mob there */
        world_set_air(w, 4, 4, 4);
        HOLD(383, 3, 0);
        player_use_item_on_block_ex(p, 4, 3, 4, FACE_UP, v3d(4.5, 4.0, 4.5), 0, 1);
        CHECK("useItem: an egg without an id still succeeds and is kept", USE_STAT("spawn_egg") == 1 && hand->count == 3, "%d count %d",
              USE_STAT("spawn_egg"), hand->count);
        hand->tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(nbt_add(hand->tag, nbt_new(TAG_COMPOUND, "EntityTag")), "id", "Zombie");
        world_set_state(w, 6, 3, 6, block_by_name("mob_spawner")->default_state, 3);
        Nbt *tile_get_or_create(World *w, int x, int y, int z);   /* tileentity.c */
        Nbt *te = tile_get_or_create(w, 6, 3, 6);
        player_use_item_on_block_ex(p, 6, 3, 6, FACE_UP, v3d(6.5, 4.0, 6.5), 0, 1);
        const Nbt *sd = te ? nbt_get(te, "SpawnData") : NULL, *pots = te ? nbt_get(te, "SpawnPotentials") : NULL;
        const Nbt *pe = pots && pots->count == 1 ? nbt_get(pots->children[0], "Entity") : NULL;
        CHECK("spawn egg on a spawner: SpawnData id minecraft:zombie", sd && !strcmp(nbt_string(sd, "id", ""), "minecraft:zombie") &&
              pe && !strcmp(nbt_string(pe, "id", ""), "minecraft:zombie") && hand->count == 2 && USE_STAT("spawn_egg") == 2,
              "%s / %s count %d stat %d", sd ? nbt_string(sd, "id", "") : "-", pe ? nbt_string(pe, "id", "") : "-", hand->count, USE_STAT("spawn_egg"));
        world_set_state(w, 0, 3, 0, block_by_name("water")->default_state, 2);
        p->e.rotationPitch = 90.0f;
        int zombies_before = 0, zombies_after = 0;
        for (int i = 0; i < world_entity_count(w); i++) zombies_before += entity_is_type(world_entity_at(w, i), "zombie") && !world_entity_at(w, i)->isDead;
        player_use_item(p, 0);
        Entity *spawned = NULL;
        for (int i = 0; i < world_entity_count(w); i++)
            if (entity_is_type(world_entity_at(w, i), "zombie") && !world_entity_at(w, i)->isDead) { zombies_after++; spawned = world_entity_at(w, i); }
        CHECK("spawn egg aimed at water spawns the mob in it", zombies_after == zombies_before + 1 && spawned && spawned->posY == 3.5 &&
              hand->count == 1 && USE_STAT("spawn_egg") == 3, "%d -> %d y %.2f count %d stat %d", zombies_before, zombies_after,
              spawned ? spawned->posY : -1.0, hand->count, USE_STAT("spawn_egg"));
        p->e.rotationPitch = 0.0f;
        /* the client's world counts nothing (EntityPlayerSP.addStat) */
        w->is_remote = 1;
        stat_use_item(&p->e, 332);
        w->is_remote = 0;
        CHECK("useItem: nothing counted on a client's world", USE_STAT("snowball") == 2, "%d", USE_STAT("snowball"));
        stack_free(hand); memset(hand, 0, sizeof *hand);
        #undef USE_STAT
        #undef HOLD
    }

    /* [adv] MobSpawnerBaseLogic.setEntityId across resetTimer and a read from NBT: an egg writes into spawnData only,
     * which is a potential's own object after resetTimer (the egg's mob stays), an object of its own after
     * readFromNBT (resetTimer picks the old potential again), and the only potential while potentialSpawns is empty */
    {
        void tile_entities_tick(World *w);
        Nbt *tile_get_or_create(World *w, int x, int y, int z);
        ItemStack *hand = &p->main[p->current_item];
        world_set_state(w, 8, 3, 8, block_by_name("mob_spawner")->default_state, 3);
        Nbt *t = tile_get_or_create(w, 8, 3, 8);
        #define EGG(name) do { stack_free(hand); *hand = stack_make(383, 1, 0); hand->tag = nbt_new(TAG_COMPOUND, "tag"); \
            nbt_set_string(nbt_add(hand->tag, nbt_new(TAG_COMPOUND, "EntityTag")), "id", name); \
            player_use_item_on_block_ex(p, 8, 3, 8, FACE_UP, v3d(8.5, 4.0, 8.5), 0, 1); } while (0)
        #define SD_ID() nbt_string(nbt_get(t, "SpawnData"), "id", "-")
        #define POT_ID(k) (nbt_get(t, "SpawnPotentials") && nbt_get(t, "SpawnPotentials")->count > (k) ? \
            nbt_string(nbt_get(nbt_get(t, "SpawnPotentials")->children[k], "Entity"), "id", "-") : "-")
        #define RESET_TIMER() do { nbt_set_int(t, TAG_SHORT, "Delay", 0); tile_entities_tick(w); } while (0)
        nbt_set_int(t, TAG_SHORT, "MaxNearbyEntities", 0);   /* every update ends in resetTimer and spawns nothing */
        EGG("minecraft:zombie");
        RESET_TIMER();
        CHECK("spawner: a new spawner keeps the egg's mob past resetTimer", !strcmp(SD_ID(), "minecraft:zombie") &&
              !strcmp(POT_ID(0), "minecraft:zombie") && nbt_int(t, "Delay", 0) >= 200, "%s / %s delay %d", SD_ID(), POT_ID(0),
              (int)nbt_int(t, "Delay", 0));
        /* as a chunk read it back: SpawnPotentials [skeleton], SpawnData skeleton (an object of its own) */
        nbt_set_string(nbt_get(t, "SpawnData"), "id", "minecraft:skeleton");
        nbt_set_string(nbt_get(nbt_get(t, "SpawnPotentials")->children[0], "Entity"), "id", "minecraft:skeleton");
        t->list_type = TAG_END;
        EGG("minecraft:creeper");
        int own = !strcmp(SD_ID(), "minecraft:creeper") && !strcmp(POT_ID(0), "minecraft:skeleton");
        RESET_TIMER();
        CHECK("spawner: an egg after a read changes SpawnData only, resetTimer goes back", own && !strcmp(SD_ID(), "minecraft:skeleton"),
              "own %d, now %s / %s", own, SD_ID(), POT_ID(0));
        EGG("minecraft:spider");
        int entry = !strcmp(SD_ID(), "minecraft:spider") && !strcmp(POT_ID(0), "minecraft:spider");
        RESET_TIMER();
        CHECK("spawner: an egg after resetTimer changes the picked potential too", entry && !strcmp(SD_ID(), "minecraft:spider"),
              "entry %d, now %s / %s", entry, SD_ID(), POT_ID(0));
        /* read back without SpawnData: readFromNBT picks a potential, which the egg then changes along */
        nbt_remove(t, "SpawnData");
        t->list_type = TAG_END;
        RESET_TIMER();
        EGG("minecraft:witch");
        CHECK("spawner: read without SpawnData, the picked potential changes with the egg", !strcmp(SD_ID(), "minecraft:witch") &&
              !strcmp(POT_ID(0), "minecraft:witch"), "%s / %s", SD_ID(), POT_ID(0));
        #undef EGG
        #undef SD_ID
        #undef POT_ID
        #undef RESET_TIMER
        stack_free(hand); memset(hand, 0, sizeof *hand);
        world_set_air(w, 8, 3, 8);
    }

    /* Container.slotChangedCraftingGrid on the server: doLimitedCrafting gives a non-dynamic recipe's result only when
     * the player's recipe book has it; a dynamic recipe (a repair) is always made; without the rule, everything */
    {
        ItemStack grid[9];
        memset(grid, 0, sizeof grid);
        grid[0] = stack_make(1, 1, 0);
        grid[1] = stack_make(1, 1, 0);                     /* two stone side by side: stone_pressure_plate */
        int had = adv_player_recipe_unlocked(p, "minecraft:stone_pressure_plate");
        int off = crafting_result_allowed(grid, 3, 3, w, p);
        gamerule_set(w, "doLimitedCrafting", "true");
        int locked = crafting_result_allowed(grid, 3, 3, w, p);
        adv_trigger_recipe_unlocked(p, "minecraft:stone_pressure_plate");
        int unlocked = crafting_result_allowed(grid, 3, 3, w, p);
        stack_free(&grid[0]); stack_free(&grid[1]);
        grid[0] = stack_make(257, 1, 200);
        grid[1] = stack_make(257, 1, 200);                 /* RecipeRepairItem */
        int repair = crafting_result_allowed(grid, 3, 3, w, p);
        gamerule_set(w, "doLimitedCrafting", "false");
        stack_free(&grid[0]); stack_free(&grid[1]);
        CHECK("doLimitedCrafting: rule off / locked / unlocked / dynamic", !had && off == 1 && locked == 0 && unlocked == 1 && repair == 1,
              "had %d off %d locked %d unlocked %d repair %d", had, off, locked, unlocked, repair);
    }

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
    CHECK("progress JSON round trip", done_after == done_before && crit_after == crit_before && same_lines(json, json2),
          "%d entries, done %d/%d, criteria %d/%d", applied, done_after, done_before, crit_after, crit_before);
    {
        char head[200];
        snprintf(head, sizeof head, "%.180s", json);
        for (char *c = head; *c; c++) if (*c == '\n') *c = '|';
        printf("    json: %s...\n", head);
    }

    /* file save / load under <world>/advancements/<uuid>.json: the progress is in load order now, so exactly */
    advancements_save(g);
    char uuid[40], path[512];
    uuid_format(p->e.uuid_most, p->e.uuid_least, uuid);
    snprintf(path, sizeof path, "advtest/world/advancements/%s.json", uuid);
    CHECK("advancements file written", file_exists(path), "%s", path);
    adv_reset_progress();
    advancements_load(g);
    char *json3 = adv_progress_to_json();
    CHECK("advancements file load", !strcmp(json2, json3), "%zu bytes", strlen(json3));
    free(json3);
    free(json2);
    free(json);
    w->read_only = 1;
    adv_reset_progress();
    adv_trigger_inventory_changed(p);   /* nothing in the inventory */
    remove(path);
    advancements_save(g);
    CHECK("read-only worlds are not written", !file_exists(path), "%s", path);
    w->read_only = 0;

    /* ------------------------------------------------------------ [adv] a world's own advancements (AdvancementManager
     * with <world>/data/advancements): custom ones, an override of a built-in id, broken and empty files, a file with
     * no namespace, the HashMap order, /reload, and CONSUME_ITEM after ItemPotion's shrink */
    {
        static const char *const FILES[][2] = {
            {"advtest/world/data/advancements/advtest/drink.json",
             "{\"criteria\": {\"bottle\": {\"trigger\": \"minecraft:consume_item\", \"conditions\": {\"item\": {\"item\": \"minecraft:potion\"}}},"
             " \"water\": {\"trigger\": \"minecraft:consume_item\", \"conditions\": {\"item\": {\"potion\": \"minecraft:water\"}}}},"
             " \"requirements\": [[\"bottle\"], [\"water\"]]}"},
            {"advtest/world/data/advancements/minecraft/story/mine_stone.json",
             "{\"parent\": \"minecraft:story/root\", \"display\": {\"icon\": {\"item\": \"minecraft:cake\"}, \"title\": \"Overridden\","
             " \"description\": \"by the world\"}, \"criteria\": {\"never\": {\"trigger\": \"minecraft:impossible\"}}}"},
            {"advtest/world/data/advancements/advtest/broken.json", "{\"criteria\": {"},
            {"advtest/world/data/advancements/advtest/nocriteria.json", "{\"criteria\": {}}"},
            {"advtest/world/data/advancements/advtest/empty.json", ""},
            {"advtest/world/data/advancements/toplevel.json", "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:impossible\"}}}"},
            {"advtest/world/data/advancements/advtest/Sub Dir/Upper.json", "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:impossible\"}}}"},
            /* ItemPredicate.deserialize: an unknown enchantment or potion is a JsonSyntaxException - the file is left out */
            {"advtest/world/data/advancements/advtest/badench.json",
             "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:inventory_changed\", \"conditions\": {\"items\": [{\"enchantments\":"
             " [{\"enchantment\": \"minecraft:no_such_enchantment\"}]}]}}}}"},
            {"advtest/world/data/advancements/advtest/badpotion.json",
             "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:consume_item\", \"conditions\": {\"item\": {\"potion\": \"no_such_potion\"}}}}}"},
            /* "durability": {} bounds nothing, yet is not MinMaxBounds.UNBOUNDED: only a damageable stack matches */
            {"advtest/world/data/advancements/advtest/dur.json",
             "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:inventory_changed\", \"conditions\": {\"items\": [{\"durability\": {}}]}}}}"},
        };
        remove("advtest/world/data/advancements/advtest/later.json");   /* the /reload check below adds it: a rerun starts without */
        dir_create_all("advtest/world/data/advancements/advtest/Sub Dir");
        dir_create_all("advtest/world/data/advancements/minecraft/story");
        for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++)
            file_write(FILES[i][0], (const uint8_t *)FILES[i][1], strlen(FILES[i][1]));
        stack_free(&p->main[0]);
        p->main[0] = stack_make(58, 1, 0);   /* story/root done, so there is progress to carry across */
        adv_trigger_inventory_changed(p);
        int had_root = adv_is_done(adv_get("story/root"));
        advancements_save(g);
        advancements_server_open("advtest/world", 0);
        advancements_load(g);
        int count = adv_count();
        Advancement *drink = adv_get("advtest:drink"), *ms = adv_get("story/mine_stone");
        char t2[256] = "";
        if (ms) adv_title(ms, t2, sizeof t2);
        CHECK("custom: the world's advancements join the built-in ones", count == 488 + 3 && drink && adv_get("advtest:sub%20dir/upper"),
              "count %d, drink %p, %p", count, (void *)drink, (void *)adv_get("advtest:sub%20dir/upper"));
        CHECK("custom: a world's file overrides the built-in id", ms && !strcmp(t2, "Overridden") && ms->criteria_count == 1 &&
              !strcmp(ms->criteria[0].name, "never") && ms->parent == adv_get("story/root"), "'%s' %d", t2, ms ? ms->criteria_count : -1);
        CHECK("custom: broken, criterion-less, empty and namespace-less files are left out", !adv_get("advtest:broken") &&
              !adv_get("advtest:nocriteria") && !adv_get("advtest:empty") && !adv_get("minecraft:toplevel"), "-");
        CHECK("custom: an unknown enchantment or potion in an item predicate leaves the file out",
              !adv_get("advtest:badench") && !adv_get("advtest:badpotion") && adv_get("advtest:dur"), "-");
        {
            Advancement *dur = adv_get("advtest:dur");
            stack_free(&p->main[1]);
            p->main[1] = stack_make(280, 1, 0);   /* a stick: no durability to speak of */
            adv_trigger_inventory_changed(p);
            int stick_done = dur && adv_is_done(dur);
            stack_free(&p->main[1]);
            p->main[1] = stack_make(257, 1, 0);   /* an iron pickaxe */
            adv_trigger_inventory_changed(p);
            CHECK("custom: \"durability\": {} matches a damageable stack only", dur && !stick_done && adv_is_done(dur), "stick %d", stick_done);
            stack_free(&p->main[1]);
        }
        CHECK("custom: the progress file was read against the new list", had_root && adv_is_done(adv_get("story/root")), "%d", had_root);
        /* getAdvancements(): a HashMap of capacity 1024 iterated by bucket */
        int sorted = 1;
        uint32_t last = 0;
        for (int i = 0; i < count; i++) {
            uint32_t h = (uint32_t)adv_rl_hash(adv_at(i)->id), b = (h ^ h >> 16) & 1023u;
            if (b < last) sorted = 0;
            last = b;
        }
        CHECK("custom: getAdvancements() in HashMap order", sorted, "-");

        /* ItemPotion: CONSUME_ITEM after shrink(1) - the last potion is an emptied stack: no "item" match, the potion
         * (read from the tag it keeps) still matches */
        ItemStack *hand = &p->main[p->current_item];
        stack_free(hand);
        *hand = stack_make(373, 1, 0);
        hand->tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(hand->tag, "Potion", "minecraft:water");
        player_use_item(p, 0);
        player_item_use_finished(p);
        drink = adv_get("advtest:drink");
        int bottle1 = crit_obtained("advtest:drink", "bottle"), water1 = crit_obtained("advtest:drink", "water");
        CHECK("consume_item: the last potion does not match an item predicate", bottle1 == 0 && water1 == 1 && hand->id == 374,
              "bottle %d water %d held %d", bottle1, water1, hand->id);
        stack_free(hand);
        *hand = stack_make(373, 2, 0);
        hand->tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(hand->tag, "Potion", "minecraft:water");
        player_use_item(p, 0);
        player_item_use_finished(p);
        CHECK("consume_item: one of two potions does", crit_obtained("advtest:drink", "bottle") == 1 && hand->count == 1 &&
              adv_is_done(drink), "bottle %d count %d", crit_obtained("advtest:drink", "bottle"), hand->count);
        stack_free(hand); memset(hand, 0, sizeof *hand);
        for (int i = 0; i < INV_MAIN; i++) if (p->main[i].id == 374) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }

        /* /reload: the progress saved, the list made again from the folder as it is now, the progress read back */
        const char *later = "{\"criteria\": {\"x\": {\"trigger\": \"minecraft:impossible\"}}}";
        file_write("advtest/world/data/advancements/advtest/later.json", (const uint8_t *)later, strlen(later));
        remove("advtest/world/data/advancements/minecraft/story/mine_stone.json");
        int ran = commands_execute_console(g, "reload");
        ms = adv_get("story/mine_stone");
        CHECK("/reload: the folder is read again, the progress comes back", ran && adv_get("advtest:later") && ms &&
              strcmp(ms->criteria[0].name, "never") && adv_is_done(adv_get("advtest:drink")) && adv_is_done(adv_get("story/root")),
              "ran %d later %p mine_stone %s", ran, (void *)adv_get("advtest:later"), ms && ms->criteria_count ? ms->criteria[0].name : "-");
        /* back to the built-in list for what follows */
        advancements_server_open("", 0);
        advancements_load(g);
    }

    /* ------------------------------------------------------------ SlotCrafting.amountCrafted: a shift-click counts
     * stat.craftItem by what went into the inventory (onSlotChange) - one of four sticks here, the other three dropped
     * and counted for nothing - while a plain click on the result counts the whole stack */
    {
        int planks = item_by_name("planks")->id, stick = item_by_name("stick")->id;
        CraftState craft;
        memset(&craft, 0, sizeof craft);
        craft.w = craft.h = 2;
        craft.first_grid_slot = 1;
        Container pc;
        container_init(&pc, g);
        build_player_container(&pc, p, &craft);
        clear_inventory(p);
        for (int i = 0; i < INV_MAIN; i++) p->main[i] = stack_make(1, 64, 0);
        stack_free(&p->main[20]);
        p->main[20] = stack_make(stick, 63, 0);
        for (int pass = 0; pass < 2; pass++) {
            for (int k = 1; k <= 3; k += 2) {
                stack_free(&p->cursor);
                p->cursor = stack_make(planks, 1, 0);
                ItemStack r = container_slot_click(&pc, k, 0, CT_PICKUP);
                stack_free(&r);
            }
            stack_free(&p->cursor);
            int before = stat_get_player(p, "stat.craftItem.minecraft.stick");
            ItemStack r = container_slot_click(&pc, 0, 0, pass == 0 ? CT_QUICK_MOVE : CT_PICKUP);
            stack_free(&r);
            int got = stat_get_player(p, "stat.craftItem.minecraft.stick") - before;
            if (pass == 0)
                CHECK("SlotCrafting: a shift-click counts stat.craftItem for the one stick that fitted, not four",
                      got == 1 && p->main[20].count == 64 && craft.result.id == 0, "counted %d, sticks %d", got, p->main[20].count);
            else
                CHECK("SlotCrafting: a click on the result counts all four sticks", got == 4 && p->cursor.id == stick && p->cursor.count == 4,
                      "counted %d, cursor %d x%d", got, p->cursor.id, p->cursor.count);
            if (pass == 0) clear_inventory(p);
        }
        stack_free(&p->cursor);
        memset(&p->cursor, 0, sizeof p->cursor);
        clear_inventory(p);
        for (int i = 0; i < world_entity_count(w); i++) {   /* the three sticks that were dropped */
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_ITEM) e->isDead = 1;
        }
        world_remove_dead_entities(w);
    }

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
