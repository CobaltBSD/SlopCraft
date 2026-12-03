/* test_mobs.c - headless checks for the entity system (mobs, AI, pathfinding, combat, persistence, spawning, XP).
 * Test worlds: flat_test and default_test (both generated from a pinned seed) and halloween (a copy of one of the
 * user's saves), all under build/testgame/saves and opened read-only; never the user's own. They are declared in
 * tests/testworlds.h and made by tests/testworlds.sh - run that if a world is reported missing.
 * Usage: test_mobs [root [group]]   (root = directory containing assets / build; default ".."; group = run only the
 *        test groups whose name contains this substring, e.g. "audit_projectiles")
 * Build (Git Bash, project root, after make):
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Isrc tests/test_mobs.c $(find src -name '*.o' ! -name game.o) build/tmp/game_nomain.o \
 *     -o build/test_mobs.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && (cd build && ./test_mobs.exe ..) */
#include "../src/entity_internal.h"
#include "testworlds.h"
#include "../src/assets.h"
#include "../src/village.h"
#include "../src/gen.h"
#include "../src/advancements.h"
#include "../src/sound.h"
#include "../src/audio.h"
#include "../src/options.h"
#include "../src/maps.h"
#include "../src/mods.h"
#include "../src/gen_biome.h"
#include "../src/ultrafps.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void ench_add_to_stack(ItemStack *st, int id, int level);
ItemStack *horse_inventory(Entity *e, int *size, int *columns, int *flags);   /* mobs_passive2.c */
ItemStack *minecart_inventory(Entity *e, int *count);                        /* mobs_misc.c */
int minecart_loot_pending(Entity *e);                                        /* mobs_misc.c */   /* gui_enchant.h (pulling in gui.h is not wanted here) */

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-58s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

/* ------------------------------------------------------------------ helpers */
typedef struct { char name[64]; int count; } TypeCount;
static TypeCount g_counts[128];
static int g_count_n;
static void count_type(const char *name) {
    for (int i = 0; i < g_count_n; i++) if (!strcmp(g_counts[i].name, name)) { g_counts[i].count++; return; }
    if (g_count_n < 128) { snprintf(g_counts[g_count_n].name, 64, "%s", name); g_counts[g_count_n].count = 1; g_count_n++; }
}

static void tick_world(World *w, Player *p) {
    w->info.total_time++;
    w->info.world_time++;
    world_calculate_skylight_subtracted(w, 1.0f);
    if (p) {
        memset(&p->input, 0, sizeof p->input);
        player_tick(p);
    }
    world_tick_entities(w);
}

static void set_rule(World *w, const char *name, const char *value) {
    gamerule_set(w, name, value);
}

static void kill_all_non_players(World *w) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind != ENT_PLAYER) e->isDead = 1;
    }
    world_remove_dead_entities(w);
}

static BState g_stone;
static void build_platform(World *w) {
    for (int x = -16; x < 48; x++)
        for (int z = -16; z < 32; z++) {
            world_set_state(w, x, 99, z, g_stone, 2);
            for (int y = 100; y < 104; y++) if (!world_is_air(w, x, y, z)) world_set_air(w, x, y, z);
        }
}

static void reset_player(Player *p, double x, double y, double z) {
    p->dead = 0;
    p->e.isDead = 0;
    p->e.health = 20.0f;
    p->e.hurtResistantTime = 0;
    p->e.fire = 0;
    p->e.deathTime = 0;
    if (p->e.lv) { p->e.lv->dead = 0; entity_clear_potions(&p->e); }
    entity_set_position(&p->e, x, y, z);
    p->e.motionX = p->e.motionY = p->e.motionZ = 0.0;
    p->e.fallDistance = 0.0f;
    p->e.prevPosX = p->e.lastTickPosX = x;
    p->e.prevPosY = p->e.lastTickPosY = y;
    p->e.prevPosZ = p->e.lastTickPosZ = z;
}

/* dead, or already out of the world's list (and freed: it is not read then) - World.updateEntities removes an entity
 * that died in its own turn in the same tick, so a pointer kept across a tick may point at nothing */
static int dead_or_gone(World *w, const Entity *e) {
    for (int i = 0; i < world_entity_count(w); i++) if (world_entity_at(w, i) == e) return e->isDead;
    return 1;
}

static int count_type_live(World *w, const char *name) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && entity_is_type(e, name)) n++;
    }
    return n;
}

/* first differing path between two NBT trees (debug output for round-trip mismatches) */
static int nbt_diff(const Nbt *a, const Nbt *b, char *path, size_t cap) {
    size_t base = strlen(path);
    if (a->type != b->type) { snprintf(path + base, cap - base, " type %d vs %d", (int)a->type, (int)b->type); return 1; }
    switch (a->type) {
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: case TAG_LONG:
        if (a->v.i != b->v.i) { snprintf(path + base, cap - base, " = %lld vs %lld", (long long)a->v.i, (long long)b->v.i); return 1; }
        return 0;
    case TAG_FLOAT: case TAG_DOUBLE:
        if (a->v.d != b->v.d) { snprintf(path + base, cap - base, " = %.17g vs %.17g", a->v.d, b->v.d); return 1; }
        return 0;
    case TAG_STRING:
        if (strcmp(a->str ? a->str : "", b->str ? b->str : "")) { snprintf(path + base, cap - base, " = '%s' vs '%s'", a->str, b->str); return 1; }
        return 0;
    case TAG_LIST: case TAG_COMPOUND:
        if (a->count != b->count) { snprintf(path + base, cap - base, " count %d vs %d", a->count, b->count); return 1; }
        for (int i = 0; i < a->count; i++) {
            const char *an = a->children[i]->name ? a->children[i]->name : "", *bn = b->children[i]->name ? b->children[i]->name : "";
            snprintf(path + base, cap - base, "/%s[%d]", an, i);
            if (strcmp(an, bn)) { snprintf(path + strlen(path), cap - strlen(path), " name '%s' vs '%s'", an, bn); return 1; }
            if (nbt_diff(a->children[i], b->children[i], path, cap)) {
                if (base == 0 && a->children[i]->type == TAG_COMPOUND) printf("      entity %s\n", nbt_string(a->children[i], "id", "?"));
                if (!strcmp(an, "Modifiers")) for (int q = 0; q < a->children[i]->count; q++) printf("      modifier %s\n", nbt_string(a->children[i]->children[q], "Name", "?"));
                return 1;
            }
            path[base] = 0;
        }
        return 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ halloween: chunk entities + NBT round trip */
static void test_halloween(const char *root) {
    char dir[1024], region[1100];
    testworld_dir(root, "halloween", dir, sizeof dir);
    snprintf(region, sizeof region, "%s/region", dir);
    World *w = testworld_open(root, "halloween");
    if (!w) { CHECK("open the halloween copy", 0, "%s (run tests/testworlds.sh)", dir); return; }
    w->read_only = 1;

    typedef struct { int cx, cz, n; } CE;
    CE found[512];
    int nfound = 0, raw_total = 0;
    int scx = w->info.spawn_x >> 4, scz = w->info.spawn_z >> 4;
    for (int r = 0; r <= 48 && nfound < 512; r++) {
        for (int dx = -r; dx <= r && nfound < 512; dx++)
            for (int dz = -r; dz <= r && nfound < 512; dz++) {
                if (abs(dx) != r && abs(dz) != r) continue;
                int cx = scx + dx, cz = scz + dz;
                Nbt *root_tag = region_read_chunk(region, cx, cz);
                if (!root_tag) continue;
                Nbt *lvl = nbt_get(root_tag, "Level");
                Nbt *ents = lvl ? nbt_get(lvl, "Entities") : NULL;
                if (ents && ents->count > 0) {
                    found[nfound].cx = cx; found[nfound].cz = cz; found[nfound].n = ents->count;
                    nfound++;
                    raw_total += ents->count;
                }
                nbt_free(root_tag);
            }
    }
    CHECK("halloween: chunks with entities found", nfound > 0, "%d chunks, %d entities in raw NBT", nfound, raw_total);

    int loaded = 0, identical = 0, compared = 0, unknown = 0;
    for (int i = 0; i < nfound && i < 512; i++) {
        /* world_get_chunk loads the chunk's entities itself, so the original list comes from the region file */
        Nbt *raw = region_read_chunk(region, found[i].cx, found[i].cz);
        Nbt *raw_lvl = raw ? nbt_get(raw, "Level") : NULL;
        Nbt *raw_ents = raw_lvl ? nbt_get(raw_lvl, "Entities") : NULL;
        if (!raw_ents) { nbt_free(raw); continue; }
        int before = world_entity_count(w);
        Chunk *c = world_get_chunk(w, found[i].cx, found[i].cz);
        int after = world_entity_count(w);
        if (!c) { nbt_free(raw); continue; }
        size_t len0;
        uint8_t *orig = nbt_serialize(raw_ents, &len0);
        for (int k = before; k < after; k++) {
            Entity *e = world_entity_at(w, k);
            count_type(entity_type_name(e));
            if (e->type && (e->type->flags & ETF_UNKNOWN)) unknown++;
            loaded++;
        }
        entities_save_chunk(w, c);
        if (!c->entities_nbt) { free(orig); nbt_free(raw); continue; }
        free(c->entities_nbt->name);
        c->entities_nbt->name = xstrdup(raw_ents->name ? raw_ents->name : "");
        size_t len1;
        uint8_t *now = nbt_serialize(c->entities_nbt, &len1);
        compared++;
        if (len0 == len1 && !memcmp(orig, now, len0)) identical++;
        else if (compared - identical <= 60) {
            size_t k = 0;
            while (k < len0 && k < len1 && orig[k] == now[k]) k++;
            printf("    round trip differs: chunk %d,%d len %zu vs %zu, first diff at byte %zu\n", found[i].cx, found[i].cz, len0, len1, k);
            Nbt *a = nbt_parse(orig, len0), *b = nbt_parse(now, len1);
            char path[512] = "";
            if (a && b && nbt_diff(a, b, path, sizeof path)) printf("      at %s\n", path);
            nbt_free(a);
            nbt_free(b);
        }
        free(orig);
        free(now);
        nbt_free(raw);
    }
    printf("  live entity counts by type (%d loaded, %d unknown ids kept raw):\n", loaded, unknown);
    int kinds = 0;
    for (int i = 0; i < g_count_n; i++) {
        printf("    %-34s %d\n", g_counts[i].name, g_counts[i].count);
        if (g_counts[i].count > 0) kinds++;
    }
    CHECK("halloween: entities loaded for several types", loaded > 0 && kinds >= 3, "%d entities, %d types", loaded, kinds);
    CHECK("halloween: NBT round trip byte-identical (>= 1 chunk)", identical >= 1, "%d of %d chunks identical", identical, compared);
    world_free_entities(w);
    world_close(w);
}

/* ------------------------------------------------------------------ entity_persist: entities survive a save
 * In vanilla the entities belong to the chunk, so Chunk.onUnload (Chunk.java:593) can hand them to
 * World.unloadEntities and the save ChunkProviderServer.tick makes straight afterwards
 * (ChunkProviderServer.java:180-182) still writes them out of Chunk.entityLists
 * (AnvilChunkLoader.writeChunkToNBT, AnvilChunkLoader.java:252). Here the Entities list is rebuilt from the
 * world's entity list at write time, so a save made after the live entities have gone used to replace a good
 * list with an empty one - which is what every save did, by two routes:
 *   world_unload_chunk: entities_unload_chunk snapshots the entities and removes them, then chunk_save runs;
 *   world_close:        world_save_all, then world_free_entities, then world_close -> world_save_all again
 *                       (sv_uninstall_world at shutdown, and dimension.c on a dimension change).
 * The effect was that no entity anywhere survived a save. This walks both routes over a scratch world. */
static void test_entity_persist(const char *root) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/build/tmp/entity_persist", root);
    char rm[1200];
    snprintf(rm, sizeof rm, "rm -rf \"%s\" 2>/dev/null", dir);   /* region.c may still hold the file open */
    if (system(rm)) { /* a missing directory is not a failure */ }
    char mk[1200];
    snprintf(mk, sizeof mk, "%s/build/tmp", root);
    dir_create_all(mk);

    World *w = world_create(dir, "entity_persist", 4242, 1, "flat");
    if (!w) { CHECK("entity_persist: scratch world created", 0, "%s", dir); return; }
    set_rule(w, "doMobSpawning", "false");
    for (int cx = -1; cx <= 1; cx++)
        for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
    kill_all_non_players(w);

    const EntityType *ty = entity_type_by_name("minecraft:sheep");
    Entity *e = ty ? entity_create(w, ty) : NULL;
    if (!e) { CHECK("entity_persist: a sheep was created", 0, ""); world_close(w); return; }
    entity_set_position(e, 8.5, 80.0, 8.5);
    e->custom_name = xstrdup("PersistSheep");
    world_add_entity(w, e);
    CHECK("entity_persist: the sheep is in chunk 0,0", e->chunk_x == 0 && e->chunk_z == 0, "chunk %d,%d", e->chunk_x, e->chunk_z);

    /* route 1: unload the chunk (entities_unload_chunk + chunk_save), then read the region file back */
    world_unload_chunk(w, 0, 0);
    char region[1100];
    snprintf(region, sizeof region, "%s/region", dir);
    Nbt *raw = region_read_chunk(region, 0, 0);
    Nbt *lvl = raw ? nbt_get(raw, "Level") : NULL;
    Nbt *ents = lvl ? nbt_get(lvl, "Entities") : NULL;
    CHECK("entity_persist: an unloaded chunk is written with its entities", ents && ents->count == 1,
          "%d entities in r.0.0.mca chunk 0,0", ents ? ents->count : -1);
    nbt_free(raw);

    /* it comes back when the chunk is loaded again */
    Chunk *c = world_get_chunk(w, 0, 0);
    entities_load_chunk(w, c);
    int found = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *q = world_entity_at(w, i);
        const char *n = q->custom_name;
        if (n && !strcmp(n, "PersistSheep")) found++;
    }
    CHECK("entity_persist: the sheep comes back when the chunk reloads", found == 1, "%d found", found);

    /* route 2: world_save_all, then the entity list goes, then world_close saves once more */
    world_save_all(w);
    world_free_entities(w);
    world_close(w);                       /* world_close saves again with no entity list at all */
    raw = region_read_chunk(region, 0, 0);
    lvl = raw ? nbt_get(raw, "Level") : NULL;
    ents = lvl ? nbt_get(lvl, "Entities") : NULL;
    CHECK("entity_persist: a second save after world_free_entities keeps them", ents && ents->count == 1,
          "%d entities in r.0.0.mca chunk 0,0", ents ? ents->count : -1);
    if (ents && ents->count == 1)
        CHECK("entity_persist: it is the same sheep", !strcmp(nbt_string(ents->children[0], "id", "?"), "minecraft:sheep"),
              "id %s", nbt_string(ents->children[0], "id", "?"));
    nbt_free(raw);
    if (system(rm)) { /* best-effort: the region file may still be open */ }
}

/* ------------------------------------------------------------------ flat_test gameplay */
static void test_flat(const char *root) {
    World *w = testworld_open(root, "flat_test");
    if (!w) { CHECK("open flat_test", 0, "see tests/testworlds.h"); return; }
    w->read_only = 1;
    w->info.difficulty = 2;
    w->info.raining = 0; w->info.thundering = 0; w->rain_strength = 0; w->thunder_strength = 0;
    set_rule(w, "doMobSpawning", "false");
    set_rule(w, "doDaylightCycle", "true");
    for (int cx = -9; cx <= 10; cx++)
        for (int cz = -9; cz <= 10; cz++) {
            Chunk *c = world_get_chunk(w, cx, cz);
            if (c) entities_load_chunk(w, c);
        }
    kill_all_non_players(w);
    build_platform(w);
    w->info.world_time = 18000;
    /* World.getTotalWorldTime: pinned, not inherited from level.dat. A freshly generated world starts at 0,
     * and code that compares totalWorldTime against a timestamp initialised to 0 - EntityArmorStand's
     * punchCooldown, for one (l - punchCooldown > 5) - then behaves as if the event had just happened. */
    w->info.total_time = 6000;
    world_calculate_skylight_subtracted(w, 1.0f);

    Player *p = player_create(w);
    player_set_game_type(p, 0);
    reset_player(p, 24.5, 100.0, 8.5);

    /* zombie paths to and damages the player */
    Entity *z = entity_summon(w, "zombie", 6.5, 100.0, 8.5);
    int hit_tick = -1;
    for (int t = 0; t < 600 && z; t++) {
        tick_world(w, p);
        if (p->e.health < 20.0f) { hit_tick = t; break; }
        if (dead_or_gone(w, z)) break;
    }
    CHECK("zombie paths to and damages player (18 blocks away)", hit_tick >= 0, "hit after %d ticks, player health %.1f, zombie at %.1f,%.1f",
          hit_tick, p->e.health, z ? z->posX : 0.0, z ? z->posZ : 0.0);
    kill_all_non_players(w);

    /* cow milked */
    reset_player(p, 24.5, 100.0, 8.5);
    Entity *cow = entity_summon(w, "cow", 26.5, 100.0, 8.5);
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    p->current_item = 0;
    p->main[0] = stack_make(325, 1, 0);
    int r = cow ? player_interact_entity(p, cow, 0) : 0;
    CHECK("cow milked with bucket", r == 1 && p->main[0].id == 335 && p->main[0].count == 1, "result %d, held item %d", r, p->main[0].id);
    kill_all_non_players(w);

    /* creeper explodes near the player */
    reset_player(p, 24.5, 100.0, 8.5);
    Entity *cr = entity_summon(w, "creeper", 22.5, 100.0, 8.5);
    int exploded = -1, swelled = 0;
    for (int t = 0; t < 300 && cr; t++) {
        tick_world(w, p);
        /* gone first: the tick that exploded it also freed it (World.updateEntities removes the dead) */
        if (count_type_live(w, "creeper") == 0) { exploded = t; break; }
        if (creeper_state(cr) > 0) swelled = 1;
    }
    CHECK("creeper swells and explodes near player", exploded >= 0 && swelled && p->e.health < 20.0f,
          "exploded at tick %d, player health %.1f", exploded, p->e.health);
    kill_all_non_players(w);
    build_platform(w);

    /* skeleton shoots an arrow */
    reset_player(p, 24.5, 100.0, 8.5);
    Entity *sk = entity_summon(w, "skeleton", 14.5, 100.0, 8.5);
    int shot = -1;
    const ItemStack *bow = sk ? entity_equipment(sk, EQ_MAINHAND) : NULL;
    for (int t = 0; t < 400 && sk; t++) {
        tick_world(w, p);
        if (count_type_live(w, "arrow") > 0) { shot = t; break; }
    }
    CHECK("skeleton (with bow) shoots an arrow", shot >= 0 && bow && bow->id == 261, "first arrow at tick %d", shot);
    kill_all_non_players(w);

    /* XP orb: 7 XP -> level 1, progress 0 */
    reset_player(p, 24.5, 100.0, 8.5);
    p->xp_level = 0; p->xp = 0.0f; p->xp_total = 0; p->xp_orb_cooldown = 0;
    entity_spawn_xp_orb(w, 24.5, 100.2, 8.5, 7);
    int picked = -1;
    for (int t = 0; t < 100; t++) {
        tick_world(w, p);
        if (count_type_live(w, "xp_orb") == 0) { picked = t; break; }
    }
    CHECK("xp orb worth 7 -> level 1, progress 0", picked >= 0 && p->xp_level == 1 && p->xp == 0.0f,
          "picked at tick %d, level %d, progress %.3f, total %d", picked, p->xp_level, p->xp, p->xp_total);
    kill_all_non_players(w);

    /* natural spawning at night produces hostiles within the cap */
    reset_player(p, 8.5, 100.0, 8.5);
    set_rule(w, "doMobSpawning", "true");
    w->info.world_time = 18000;
    int monsters = 0, others = 0, cap = 70 * 289 / 289, violations = 0, peak = 0;
    for (int t = 0; t < 200; t++) {
        w->info.world_time = 18000;
        int before = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (!e->isDead && e->kind != ENT_PLAYER && e->type && e->type->category == CAT_MONSTER) before++;
        }
        tick_world(w, p);
        int after = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (!e->isDead && e->kind != ENT_PLAYER && e->type && e->type->category == CAT_MONSTER) after++;
        }
        if (before > cap && after > before) violations++;   /* no hostile spawning once the cap is exceeded */
        if (after > peak) peak = after;
    }
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || e->kind == ENT_PLAYER) continue;
        if (e->type && e->type->category == CAT_MONSTER) monsters++;
        else others++;
    }
    CHECK("night natural spawning produces hostiles within cap", monsters > 0 && violations == 0,
          "%d monsters (cap %d checked before each pass like vanilla, peak %d, %d violations), %d others", monsters, cap, peak, violations, others);
    g_count_n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && e->kind != ENT_PLAYER) count_type(entity_type_name(e));
    }
    for (int i = 0; i < g_count_n; i++) printf("    spawned %-30s %d\n", g_counts[i].name, g_counts[i].count);

    world_remove_entity_ptr(w, &p->e);
    world_free_entities(w);
    player_free(p);
    world_close(w);
}

/* ------------------------------------------------------------------ leashes, elytra, minecarts, villages, fishing */

static void test_leash(World *w, Player *p) {
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
    Entity *cow = entity_summon(w, "cow", 25.5, 100.0, 8.5);
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    p->current_item = 0;
    p->main[0] = stack_make(420, 2, 0);   /* lead */
    int r = cow ? player_interact_entity(p, cow, 0) : 0;
    CHECK("lead on a cow leashes it to the player", r == 1 && cow && leash_is_leashed(cow) && leash_get_holder(cow) == &p->e && p->main[0].count == 1,
          "interact %d, leashed %d, leads left %d", r, cow ? leash_is_leashed(cow) : -1, p->main[0].count);

    /* 6 < distance <= 10: EntityCreature.updateLeashedState pulls the mob toward the holder, it does not break */
    entity_set_position(cow, 24.5 + 8.0, 100.0, 8.5);
    cow->motionX = cow->motionY = cow->motionZ = 0.0;
    tick_world(w, p);
    int pulled = leash_is_leashed(cow) && cow->motionX < 0.0;
    CHECK("leash at 8 blocks pulls the mob back (no break)", pulled, "leashed %d, motionX %.4f", leash_is_leashed(cow), cow->motionX);

    /* > 10 blocks: clearLeashed(true, true) - the leash breaks and the lead drops as an item */
    entity_set_position(cow, 24.5 + 12.0, 100.0, 8.5);
    tick_world(w, p);
    Entity *dropped = NULL;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && e->kind == ENT_ITEM && e->item.id == 420) dropped = e;
    }
    CHECK("leash breaks past 10 blocks and drops the lead", !leash_is_leashed(cow) && dropped != NULL,
          "leashed %d, dropped lead %d", leash_is_leashed(cow), dropped != NULL);
    kill_all_non_players(w);
}

static void test_elytra(World *w, Player *p) {
    /* EntityLivingBase.travel fall-flying branch, hand-computed from the 1.12.2 source with float/double precision
     * exactly as Java does it: yaw 0, pitch -20, motion (0, -0.5, 0.6), no gravity/levitation interference. */
    reset_player(p, 24.5, 140.0, 8.5);
    Living *lv = entity_living(&p->e);
    lv->fall_flying = 1;
    p->e.rotationYaw = 0.0f;
    p->e.rotationPitch = -20.0f;
    p->e.motionX = 0.0; p->e.motionY = -0.5; p->e.motionZ = 0.6;
    p->e.onGround = 0;
    entity_travel(&p->e, 0.0f, 0.0f, 0.0f);
    /* MathHelper.cos / sin are the 65536-entry table (the expected values are the formula evaluated in float with that table) */
    double ex = 0.0, ey = -0.4451370618363862, ez = 0.6281520662932947;
    int ok = fabs(p->e.motionX - ex) < 1e-9 && fabs(p->e.motionY - ey) < 1e-9 && fabs(p->e.motionZ - ez) < 1e-9;
    CHECK("elytra travel matches hand-computed vanilla motion", ok,
          "got %.17g %.17g %.17g", p->e.motionX, p->e.motionY, p->e.motionZ);

    /* updateElytra: no elytra in the chest slot -> flag 7 is cleared again */
    living_update_elytra(&p->e);
    int cleared = !entity_is_elytra_flying(&p->e);
    /* with a usable elytra and airborne it stays set, and starting needs a falling, airborne player */
    living_set_slot(&p->e, EQ_CHEST, stack_make(443, 1, 0));
    p->e.motionY = -0.2;
    int started = entity_try_start_elytra(&p->e);
    living_update_elytra(&p->e);
    CHECK("elytra flag needs an elytra; jump while falling starts it", cleared && started && entity_is_elytra_flying(&p->e),
          "cleared %d, started %d, flying %d", cleared, started, entity_is_elytra_flying(&p->e));
    /* landing ends the flight (travel clears flag 7 when onGround) */
    entity_stop_elytra(&p->e);
    living_set_slot(&p->e, EQ_CHEST, (ItemStack){0});
    lv->fall_flying = 0;
    reset_player(p, 24.5, 100.0, 8.5);
}

static void test_minecart_tnt(World *w, Player *p) {
    kill_all_non_players(w);
    reset_player(p, 8.5, 100.0, 8.5);
    Entity *cart = entity_summon(w, "tnt_minecart", 40.5, 100.0, 24.5);
    int lit = cart && entity_set_int(cart, "minecart.fuse", 80);
    int died = -1;
    for (int t = 1; t <= 90 && cart; t++) {
        tick_world(w, p);
        /* gone, not cart->isDead: the tick that blew it up also freed it */
        if (count_type_live(w, "tnt_minecart") == 0) { died = t; break; }
    }
    /* EntityMinecartTNT: the fuse counts down one per tick and explodes on the tick it reaches 0 */
    CHECK("tnt minecart explodes 81 ticks after a fuse of 80", lit && died == 81, "lit %d, died on tick %d", lit, died);
    kill_all_non_players(w);
    build_platform(w);
}

/* EntityMinecartContainer loot tables: a mineshaft chest minecart carries LootTable / LootTableSeed until the first
 * inventory access (addLoot), which rolls chests/abandoned_mineshaft into its 27 slots. */
static Nbt *cart_loot_tag(const char *id, double x, double y, double z, const char *table, int64_t seed) {
    Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(tag, "id", id);
    Nbt *pos = nbt_new(TAG_LIST, "Pos");
    pos->list_type = TAG_DOUBLE;
    nbt_set_double(pos, TAG_DOUBLE, NULL, x);
    nbt_set_double(pos, TAG_DOUBLE, NULL, y);
    nbt_set_double(pos, TAG_DOUBLE, NULL, z);
    nbt_add(tag, pos);
    if (table) nbt_set_string(tag, "LootTable", table);
    if (seed) nbt_set_int(tag, TAG_LONG, "LootTableSeed", seed);
    return tag;
}

static void test_minecart_loot(World *w, Player *p) {
    (void)p;
    kill_all_non_players(w);
    const char *table = "minecraft:chests/abandoned_mineshaft";
    Nbt *tag = cart_loot_tag("minecraft:chest_minecart", 36.5, 100.5, 24.5, table, 4242);
    Entity *cart = entity_create_from_nbt(w, tag, 1);
    nbt_free(tag);

    /* writeEntityToNBT while the table is pending: LootTable / LootTableSeed round-trip and Items is not written.
     * entity_to_nbt (not the raw write_nbt) so the merge that keeps unknown keys is covered too. */
    Nbt *out = cart ? entity_to_nbt(cart, NULL) : nbt_new(TAG_COMPOUND, NULL);
    int kept = cart && minecart_loot_pending(cart) && nbt_get(out, "Items") == NULL &&
               nbt_string(out, "LootTable", "") && !strcmp(nbt_string(out, "LootTable", ""), table) &&
               nbt_int(out, "LootTableSeed", 0) == 4242;
    nbt_free(out);
    CHECK("EntityMinecartContainer NBT keeps LootTable until addLoot", kept, "pending %d", cart ? minecart_loot_pending(cart) : -1);

    /* the first inventory access rolls the table (getStackInSlot -> addLoot) */
    int count = 0;
    ItemStack *inv = cart ? minecart_inventory(cart, &count) : NULL;
    static const char *const allowed[] = {"golden_apple", "name_tag", "book", "iron_pickaxe", "iron_ingot", "gold_ingot",
                                          "redstone", "dye", "diamond", "coal", "bread", "melon_seeds", "pumpkin_seeds",
                                          "beetroot_seeds", "rail", "golden_rail", "detector_rail", "activator_rail", "torch"};
    int filled = 0, stray = 0;
    char strayname[64] = "";
    for (int i = 0; inv && i < count; i++) {
        if (stack_empty(&inv[i])) continue;
        filled++;
        int known = 0;
        for (int k = 0; k < (int)(sizeof allowed / sizeof allowed[0]); k++) {
            const Item *it = item_by_name(allowed[k]);
            if (it && it->id == inv[i].id) { known = 1; break; }
        }
        if (!known && !stray++) snprintf(strayname, sizeof strayname, "id %d", inv[i].id);
    }
    /* pool 1 rolls 1 (one entry is empty), pool 2 rolls 2-4, pool 3 rolls 3, then LootTable.fillInventory splits */
    CHECK("chests/abandoned_mineshaft fills a chest minecart", count == 27 && filled >= 5 && !stray,
          "%d stacks over %d slots%s%s", filled, count, stray ? ", stray " : "", strayname);
    CHECK("addLoot clears the pending table", cart && !minecart_loot_pending(cart), "pending %d", cart ? minecart_loot_pending(cart) : -1);

    /* and now the save writes the rolled Items instead: the stale LootTable must not survive the NBT merge */
    out = cart ? entity_to_nbt(cart, NULL) : nbt_new(TAG_COMPOUND, NULL);
    const Nbt *items = nbt_get(out, "Items");
    int saved = items && items->count == filled && !nbt_get(out, "LootTable") && !nbt_get(out, "LootTableSeed");
    int entries = items ? items->count : -1;   /* read before out (which holds items) is freed */
    nbt_free(out);
    CHECK("a rolled minecart writes Items, not LootTable", saved, "%d entries", entries);

    /* LootTableSeed is deterministic: the same seed gives the same contents */
    Nbt *tag2 = cart_loot_tag("minecraft:chest_minecart", 38.5, 100.5, 24.5, table, 4242);
    Entity *cart2 = entity_create_from_nbt(w, tag2, 1);
    nbt_free(tag2);
    int c2 = 0;
    ItemStack *inv2 = cart2 ? minecart_inventory(cart2, &c2) : NULL;
    int same = inv && inv2 && c2 == count;
    for (int i = 0; same && i < count; i++)
        same = inv[i].id == inv2[i].id && inv[i].count == inv2[i].count && inv[i].damage == inv2[i].damage;
    CHECK("LootTableSeed makes the roll reproducible", same, "%s", same ? "identical" : "differs");

    /* a hopper minecart takes a loot table too (5 slots); a furnace cart has no inventory at all */
    Nbt *tag3 = cart_loot_tag("minecraft:hopper_minecart", 40.5, 100.5, 24.5, table, 77);
    Entity *hop = entity_create_from_nbt(w, tag3, 1);
    nbt_free(tag3);
    int hc = 0;
    ItemStack *hinv = hop ? minecart_inventory(hop, &hc) : NULL;
    int hfilled = 0;
    for (int i = 0; hinv && i < hc; i++) if (!stack_empty(&hinv[i])) hfilled++;
    Entity *furnace = entity_summon(w, "furnace_minecart", 42.5, 100.0, 24.5);
    int fc = -1;
    minecart_inventory(furnace, &fc);
    CHECK("hopper minecart rolls loot, furnace minecart has no inventory", hc == 5 && hfilled > 0 && fc == 0,
          "hopper %d/%d, furnace slots %d", hfilled, hc, fc);

    kill_all_non_players(w);
    build_platform(w);
}

static void test_village_roundtrip(World *w, Player *p) {
    /* Build one door with an asymmetric sky view on both axes so it is accepted whichever way it faces. */
    const Block *door = block_by_id(64);
    if (!door) { CHECK("village NBT round trip", 0, "no wooden_door block"); return; }
    int dx = 40, dy = 100, dz = 20;
    world_set_state(w, dx, dy, dz, door->default_state, 2);
    for (int i = 1; i <= 5; i++) {
        world_set_state(w, dx + i, dy + 1, dz, g_stone, 2);
        world_set_state(w, dx, dy + 1, dz + i, g_stone, 2);
    }
    village_add_villager_position(w, dx, dy, dz);
    for (int t = 0; t < 4; t++) village_tick(w);
    Village *v = village_at(w, 0);
    if (!v) { CHECK("village NBT round trip (save + reload)", 0, "no village formed around the door"); return; }
    int cx = v->cx, cy = v->cy, cz = v->cz, radius = v->radius, doors = v->door_count;
    int door_x = doors ? v->doors[0]->x : 0, door_z = doors ? v->doors[0]->z : 0;
    int inside = doors ? (int)v->doors[0]->inside : -1;
    village_modify_reputation(v, &p->e, 7);
    village_modify_reputation_uuid(v, 0x1234, 0x5678, -20);   /* an offline player, kept by UUID */

    int was_ro = w->read_only;
    w->read_only = 0;
    villages_free(w);                       /* saves data/villages.dat, then drops the in-memory collection */
    w->read_only = was_ro;
    Village *v2 = village_at(w, 0);         /* re-creates the collection, which loads the file back */
    int ok = v2 && v2->cx == cx && v2->cy == cy && v2->cz == cz && v2->radius == radius && v2->door_count == doors &&
             village_reputation(v2, &p->e) == 7 && v2->rep_count == 2 && v2->reps[1].s == -20 &&
             village_modify_reputation_uuid(v2, 0x1234, 0x5678, 0) == -20 && doors && v2->doors[0]->x == door_x && v2->doors[0]->z == door_z &&
             (int)v2->doors[0]->inside == inside;
    CHECK("village NBT round trip (save + reload)", ok,
          "%d doors at (%d,%d,%d) r%d rep %d -> %s", doors, cx, cy, cz, radius, 7,
          v2 ? "reloaded" : "nothing reloaded");
    villages_free(w);
    world_set_air(w, dx, dy, dz);
}

/* WorldEntitySpawner walks eligibleChunksForSpawning, a HashSet<ChunkPos> that clear() never shrinks, in its own
 * order - every spawner draw follows it. The expected orders are what java.util.HashSet gives (JDK 8, run on the
 * same insertion order): two 15 x 15 squares (450 chunks, a 1024 table), then one square in that same table. */
static void test_spawn_chunk_order(World *w) {
    static const int want1[12][2] = {{1,-6},{0,-1},{-1,-2},{-3,2},{-2,-9},{5,-8},{-1,4},{3,-4},{-3,4},{-3,-2},{-2,5},{2,-7}};
    static const int want2[12][2] = {{40,4},{42,2},{35,9},{40,2},{42,4},{39,3},{41,1},{36,6},{36,0},{35,7},{38,11},{45,5}};
    int saved = w->spawner_set_cap;
    w->spawner_set_cap = 0;
    int ok = 1;
    for (int pass = 0; pass < 2; pass++) {
        int xz[2 * 450], n = 0;
        int px = pass == 0 ? 3 : 40, pz = pass == 0 ? -2 : 7, players = pass == 0 ? 2 : 1;
        for (int p = 0; p < players; p++)
            for (int i = -7; i <= 7; i++)
                for (int j = -7; j <= 7; j++) { xz[2 * n] = px + p * 20 + i; xz[2 * n + 1] = pz + j; n++; }
        spawner_order_chunks(w, xz, n);
        const int (*want)[2] = pass == 0 ? want1 : want2;
        for (int k = 0; k < 12; k++) if (xz[2 * k] != want[k][0] || xz[2 * k + 1] != want[k][1]) ok = 0;
    }
    CHECK("spawner walks its chunks in java.util.HashSet order (table kept)", ok && w->spawner_set_cap == 1024, "cap %d", w->spawner_set_cap);
    w->spawner_set_cap = saved;
}

static void test_structure_spawn_lists(const char *root) {
    World *w = testworld_open(root, "halloween");
    if (!w) { CHECK("structure spawn list selection", 0, "cannot open the halloween copy (run tests/testworlds.sh)"); return; }
    w->read_only = 1;
    const char *names[12];
    int weights[12];
    /* away from any structure the biome's own monster list is used */
    int n = spawner_possible_creatures(w, CAT_MONSTER, 40, 64, 40, names, weights, 12);
    int has_zombie = 0;
    for (int i = 0; i < n; i++) if (!strcmp(names[i], "zombie")) has_zombie = 1;
    CHECK("biome monster list used away from structures", n > 1 && has_zombie, "%d entries, zombie %d", n, has_zombie);

    int mx = 0, mz = 0;
    int found = w->generator && w->info.map_features && structs_find_nearest(w->generator, w, "Monument", 0, 0, &mx, &mz);
    if (!found) {
        CHECK("ocean monument overrides the spawn list with guardians", 0, "no monument found (map_features %d)", w->info.map_features);
    } else {
        n = spawner_possible_creatures(w, CAT_MONSTER, mx, 45, mz, names, weights, 12);
        int only_guardian = n == 1 && !strcmp(names[0], "guardian");
        CHECK("ocean monument overrides the spawn list with guardians", only_guardian,
              "monument at %d,%d -> %d entries, first '%s'", mx, mz, n, n ? names[0] : "-");
        /* just outside the 58x58 start box the biome list is back */
        n = spawner_possible_creatures(w, CAT_MONSTER, mx + 40, 45, mz + 40, names, weights, 12);
        int back = n != 1 || strcmp(names[0], "guardian") != 0;
        CHECK("monument spawn list stops at the structure bounds", back, "%d entries outside", n);
    }
    world_free_entities(w);
    world_close(w);
}

/* Natural spawning where a mod decides what spawns (mods.h g_mods_possible_creatures_hook): a dimension of a mod's own
 * generator, or a mod's biome, gets the mod's list (Twilight Forest: nothing on the surface of most biomes, its
 * underground list below y 31) and none of the engine's vanilla tables - whose slime entry (and the slime-chunk rule
 * under y 40, where TF's ground is) put slimes on TF's surface. A vanilla world's biomes never ask. */
static int g_spawn_hook_calls, g_spawn_hook_answer;
static int test_spawn_hook(World *w, int what, int cat, int x, int y, int z, ModSpawnEntry *out, int max, float *chance) {
    (void)w; (void)what; (void)x; (void)z; (void)chance;
    g_spawn_hook_calls++;
    if (!g_spawn_hook_answer) return -1;
    if (cat != CAT_MONSTER || y >= 31 || max < 2) return 0;
    out[0].name = "twilightforest:kobold"; out[0].weight = 10; out[0].min = 4; out[0].max = 8; out[0].placement = 0;
    out[1].name = "minecraft:skeleton"; out[1].weight = 10; out[1].min = 4; out[1].max = 4; out[1].placement = 0;
    return 2;
}

static void test_mod_spawn_lists(const char *root) {
    World *w = testworld_open(root, "halloween");
    if (!w) { CHECK("mod spawn lists", 0, "cannot open the halloween copy (run tests/testworlds.sh)"); return; }
    w->read_only = 1;
    const char *names[32];
    int weights[32], n, has_slime = 0;
    g_mods_possible_creatures_hook = test_spawn_hook;
    g_spawn_hook_answer = 1;
    g_spawn_hook_calls = 0;
    /* a vanilla biome of the engine's own generator: vanilla's list, the mod is not asked */
    n = spawner_possible_creatures(w, CAT_MONSTER, 40, 64, 40, names, weights, 32);
    for (int i = 0; i < n; i++) if (!strcmp(names[i], "slime")) has_slime = 1;
    CHECK("vanilla biome keeps vanilla's list without asking the mod", g_spawn_hook_calls == 0 && has_slime,
          "%d entries, slime %d, %d calls", n, has_slime, g_spawn_hook_calls);
    /* the same place in a dimension a mod's generator makes: the mod's answer, empty on the surface */
    ChunkGenerator *g = (ChunkGenerator *)w->generator;
    int kind = g ? g->kind : 0;
    if (g) g->kind = GEN_MOD;
    n = spawner_possible_creatures(w, CAT_MONSTER, 40, 64, 40, names, weights, 32);
    CHECK("mod dimension: the mod's (empty) surface list", g && n == 0 && g_spawn_hook_calls == 1, "%d entries, %d calls", n,
          g_spawn_hook_calls);
    n = spawner_possible_creatures(w, CAT_MONSTER, 40, 20, 40, names, weights, 32);
    CHECK("mod dimension: the mod's underground list", n == 2 && !strcmp(names[0], "twilightforest:kobold") && weights[0] == 10 &&
          !strcmp(names[1], "minecraft:skeleton"), "%d entries, first '%s'", n, n ? names[0] : "-");
    g_spawn_hook_answer = 0;   /* not answered (no Java): the engine's own list stands */
    n = spawner_possible_creatures(w, CAT_MONSTER, 40, 64, 40, names, weights, 32);
    CHECK("an unanswered mod list falls back to the engine's", n > 1, "%d entries", n);
    g_spawn_hook_answer = 1;
    if (g) g->kind = kind;
    /* a mod's biome in a vanilla generator's world asks the mod too */
    gen_biome_register_mod(100, "test:biome", 0.5f, 0.5f, 0x3F76E4, -1, -1, 0, 1);
    Chunk *c = world_get_chunk(w, 2, 2);
    int bi = ((40 & 15) << 4) | (40 & 15);
    uint8_t old = c ? c->biomes[bi] : 0;
    if (c) c->biomes[bi] = 100;
    g_spawn_hook_calls = 0;
    n = spawner_possible_creatures(w, CAT_MONSTER, 40, 20, 40, names, weights, 32);
    CHECK("mod biome: the mod's list", c && g_spawn_hook_calls == 1 && n == 2, "%d entries, %d calls", n, g_spawn_hook_calls);
    if (c) c->biomes[bi] = old;
    g_mods_possible_creatures_hook = NULL;
    world_free_entities(w);
    world_close(w);
}

static void test_fishing_wait(World *w, Player *p) {
    kill_all_non_players(w);
    /* a water pool to fish in */
    const Block *water = block_by_id(9);
    if (!water) { CHECK("fishing wait time distribution", 0, "no water block"); return; }
    /* audit_proj: two blocks deep - EntityFishHook.checkCollision ignores liquids, so a one-deep pool lets the cast's
     * ray reach the pool floor in the tick it enters the water (inGround, motion zeroed: the bobber stays on the edge) */
    for (int x = 24; x <= 40; x++)
        for (int z = 24; z <= 40; z++) {
            world_set_state(w, x, 98, z, g_stone, 2);
            world_set_state(w, x, 99, z, water->default_state, 2);
            world_set_state(w, x, 100, z, water->default_state, 2);
        }
    const int SAMPLES = 80;
    int samples[80], got = 0;
    long long sum = 0;
    int lo = 1 << 30, hi = -(1 << 30);
    for (int s = 0; s < SAMPLES; s++) {
        reset_player(p, 32.5, 101.0, 20.5);
        p->e.rotationYaw = 0.0f;         /* +Z, toward the pool */
        p->e.rotationPitch = 35.0f;      /* downward */
        for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
        p->current_item = 0;
        p->main[0] = stack_make(346, 1, 0);   /* fishing rod, no Lure */
        if (entity_item_right_click(w, &p->e, &p->main[0], 0) != 1) break;
        int v = 0;
        for (int t = 0; t < 200; t++) {
            tick_world(w, p);
            Entity *h = p->fishing_hook;
            if (!h || h->isDead) break;
            v = entity_get_int(h, "fishing_hook.caught_delay", 0);
            if (v > 0) break;
        }
        if (p->fishing_hook) entity_item_right_click(w, &p->e, &p->main[0], 0);   /* retract */
        if (v <= 0) continue;
        samples[got++] = v;
        sum += v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    double mean = got ? (double)sum / got : 0.0;
    /* MathHelper.getInt(rand, 100, 600) minus Lure * 100: uniform over [100, 600], mean 350 */
    int in_range = got > 0;
    for (int i = 0; i < got; i++) if (samples[i] < 100 || samples[i] > 600) in_range = 0;
    CHECK("fishing wait time is uniform over [100, 600]", got >= 20 && in_range && mean > 280.0 && mean < 420.0,
          "%d samples, min %d, max %d, mean %.1f", got, got ? lo : 0, got ? hi : 0, mean);

    /* Lure shortens the wait by 100 ticks per level (lure * 20 * 5) */
    reset_player(p, 32.5, 101.0, 20.5);
    p->e.rotationPitch = 35.0f;
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    p->main[0] = stack_make(346, 1, 0);
    ench_add_to_stack(&p->main[0], 62 /* lure */, 3);
    int lure_seen = -1, lure_level = 0, delay = 0;
    if (entity_item_right_click(w, &p->e, &p->main[0], 0) == 1) {
        for (int t = 0; t < 400; t++) {
            tick_world(w, p);
            Entity *h = p->fishing_hook;
            if (!h || h->isDead) break;
            lure_level = entity_get_int(h, "fishing_hook.lure", -1);
            delay = entity_get_int(h, "fishing_hook.caught_delay", 0);
            if (entity_get_int(h, "fishing_hook.state", 0) == 2) { lure_seen = delay; if (delay != 0) break; }
        }
        if (p->fishing_hook) entity_item_right_click(w, &p->e, &p->main[0], 0);
    }
    /* ticksCaughtDelay = getInt(rand, 100, 600) - lureSpeed * 20 * 5, so with Lure III it lands in [-200, 300]
     * (a negative roll simply means the fish is already interested and the value is rolled again next tick). */
    CHECK("Lure III is read from the rod and shortens the wait", lure_level == 3 && lure_seen != 0 && delay >= -200 && delay <= 300,
          "lure %d, first delay %d (expected -200..300, unenchanted 100..600)", lure_level, delay);
    kill_all_non_players(w);
}

/* ------------------------------------------------------------------ parity fixes (entities audit) */
void player_set_active_hand(Entity *e, int hand);   /* item_use.c */
void player_stop_active_hand(Player *p);
void i18n_load(const char *lang);                   /* gui.c */

static ItemStack enchanted(int id, int ench, int level) {
    ItemStack s = stack_make(id, 1, 0);
    ench_add_to_stack(&s, ench, level);
    return s;
}

static void test_parity_potions(World *w, Player *p) {
    (void)w;
    reset_player(p, 24.5, 100.0, 8.5);
    /* PotionHealth.isReady(duration >= 1): saturation performs every tick. Duration 2, amplifier 0 from food 10 /
     * saturation 0: addStats(1, 1.0) twice -> food 12, saturation min(0+2+2, 12) = 4 */
    p->food.food_level = 10; p->food.saturation = 0.0f;
    entity_add_potion(&p->e, EFF_SATURATION, 2, 0, 0, 1);
    potion_tick_effects(&p->e);
    potion_tick_effects(&p->e);
    CHECK("saturation effect feeds every tick (PotionHealth.isReady)", p->food.food_level == 12 && fabsf(p->food.saturation - 4.0f) < 1e-6f &&
          entity_potion_amplifier(&p->e, EFF_SATURATION) < 0, "food %d sat %.2f", p->food.food_level, p->food.saturation);
    /* an instant_health EFFECT (as a witch or /effect adds it) heals 4 << amp on its tick */
    p->e.health = 10.0f;
    entity_add_potion(&p->e, EFF_INSTANT_HEALTH, 1, 0, 0, 1);
    potion_tick_effects(&p->e);
    CHECK("instant_health added as an effect heals 4", fabsf(p->e.health - 14.0f) < 1e-6f, "health %.2f", p->e.health);
    /* Potion.affectEntity ignores saturation: a splashed / drunk saturation potion does nothing */
    p->food.food_level = 10; p->food.saturation = 0.0f;
    potion_apply_instant(&p->e, EFF_SATURATION, 0, NULL, NULL, 1.0);
    CHECK("splashed saturation does nothing (affectEntity)", p->food.food_level == 10, "food %d", p->food.food_level);
    reset_player(p, 24.5, 100.0, 8.5);
}

/* EntityAreaEffectCloud.readEntityFromNBT: setPotion (the registry name, and the colour follows while no Color was
 * set), and Effects REPLACES the list - a cloud re-read from its own tag (an /entitydata) keeps one copy of each */
static int cloud_effect_count(Entity *c, char *potion, size_t n) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    entity_vt(c)->write_nbt(c, t);
    const Nbt *l = nbt_get(t, "Effects");
    int k = l ? l->count : 0;
    snprintf(potion, n, "%s", nbt_string(t, "Potion", ""));
    nbt_free(t);
    return k;
}
static void test_cloud_nbt(World *w) {
    Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(tag, "Potion", "Poison");
    nbt_set_int(tag, TAG_INT, "Duration", 600);
    nbt_set_double(tag, TAG_FLOAT, "Radius", 3.0);
    Nbt *ef = nbt_list("Effects", TAG_COMPOUND);
    Nbt *e1 = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(e1, TAG_BYTE, "Id", 1);
    nbt_set_int(e1, TAG_INT, "Duration", 100);
    nbt_add(ef, e1);
    nbt_add(tag, ef);
    Entity *c = entity_summon_nbt(w, "area_effect_cloud", 30.5, 100.0, 30.5, tag);
    nbt_free(tag);
    if (!c) { CHECK("area effect cloud summoned", 0, " "); return; }
    int color = entity_get_int(c, "cloud.color", 0);
    Nbt *cur = nbt_new(TAG_COMPOUND, NULL);
    entity_vt(c)->write_nbt(c, cur);
    entity_read_nbt_live(c, cur);
    entity_read_nbt_live(c, cur);
    nbt_free(cur);
    char potion[64];
    int k = cloud_effect_count(c, potion, sizeof potion);
    CHECK("cloud NBT: colour from its potion, Effects replaced, registry name", color != 0 && k == 1 &&
          !strcmp(potion, "minecraft:poison"), "color %d effects %d potion %s", color, k, potion);
    entity_set_dead(c);
}

static void test_parity_combat(World *w, Player *p) {
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
    /* Thorns XII on helmet and boots: two rolls (0.15 * 12 > 1, always hit), each damages a random enchanted armour
     * piece by 3 -> 6 durability in total; the attacker takes 12 - 10 = 2 once (the second hit is inside its i-frames) */
    Entity *z = entity_summon(w, "zombie", 26.5, 100.0, 8.5);
    Entity *cow = entity_summon(w, "cow", 22.5, 100.0, 8.5);
    int ok = z && cow;
    if (ok) {
        living_set_slot(z, EQ_HEAD, enchanted(306, 7, 12));
        living_set_slot(z, EQ_FEET, enchanted(309, 7, 12));
        living_set_slot(z, EQ_MAINHAND, (ItemStack){0});
        cow->health = 10.0f; cow->hurtResistantTime = 0;
        combat_apply_thorns(z, cow);
        int dur = living_slot(z, EQ_HEAD)->damage + living_slot(z, EQ_FEET)->damage;
        CHECK("thorns rolls once per enchanted piece (applyThornEnchantments)", dur == 6 && fabsf(cow->health - 8.0f) < 1e-6f,
              "durability %d (want 6), cow health %.2f (want 8)", dur, cow->health);
    } else CHECK("thorns test mobs", 0, "summon failed");
    /* EnchantmentHelper.getEnchantedItem(THORNS): the piece nextInt picks is an index into thorns' own slot list,
     * HEAD, CHEST, LEGS, FEET (it was FEET first) */
    if (ok) {
        int seed = 0, want_head = 0, want_feet = 0;
        for (int sd = 1; sd < 200 && want_head == want_feet; sd++) {
            JRandom r;
            jr_seed(&r, sd);
            want_head = want_feet = 0;
            for (int k = 0; k < 2; k++) {
                int idx = jr_next_int_n(&r, 2);
                int d = 1;
                if (jr_next_float(&r) < 0.15f) { jr_next_int_n(&r, 4); d = 3; }
                if (idx == 0) want_head += d; else want_feet += d;
            }
            seed = sd;
        }
        living_set_slot(z, EQ_HEAD, enchanted(306, 7, 1));
        living_set_slot(z, EQ_FEET, enchanted(309, 7, 1));
        cow->health = 20.0f; cow->hurtResistantTime = 0;
        jr_seed(&z->rand, seed);
        combat_apply_thorns(z, cow);
        int head = living_slot(z, EQ_HEAD)->damage, feet = living_slot(z, EQ_FEET)->damage;
        CHECK("thorns wears the piece its index picks in HEAD..FEET order", head == want_head && feet == want_feet,
              "seed %d head %d feet %d (want %d %d)", seed, head, feet, want_head, want_feet);
    }

    /* EntityAnimal.attackEntityFrom clears love mode */
    if (cow) {
        cow->hurtResistantTime = 0; cow->health = 10.0f;
        animal_set_in_love(cow, &p->e);
        int before = animal_is_in_love(cow);
        entity_attack(cow, DMG_GENERIC, 1.0f);
        CHECK("hitting an animal cancels love mode", before && !animal_is_in_love(cow), "before %d after %d", before, animal_is_in_love(cow));
    }

    /* EntityPlayer.damageShield: shield raised >= 5 ticks facing a zombie at +Z (yaw 0 looks south): 3 damage
     * (normal difficulty) is fully blocked and costs the shield 1 + floor(3) = 4 durability */
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.rotationYaw = 0.0f; p->e.rotationPitch = 0.0f;
    Entity *zz = entity_summon(w, "zombie", 24.5, 100.0, 10.5);
    for (int i = 0; i < 2; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    p->current_item = 0;
    stack_free(&p->offhand);
    p->offhand = stack_make(442, 1, 0);
    player_set_active_hand(&p->e, 1);
    p->item_in_use_count -= 10;
    if (zz) {
        living_set_slot(zz, EQ_MAINHAND, (ItemStack){0});
        living_attack_entity_as_mob(zz, &p->e);
    }
    CHECK("raised shield blocks and takes 1+floor(dmg) durability", zz && fabsf(p->e.health - 20.0f) < 1e-6f && p->offhand.damage == 4,
          "health %.2f, shield damage %d", p->e.health, p->offhand.damage);
    /* a shield raised for fewer than 5 ticks does not block (isActiveItemStackBlocking) */
    player_stop_active_hand(p);
    reset_player(p, 24.5, 100.0, 8.5);
    player_set_active_hand(&p->e, 1);
    p->item_in_use_count -= 2;
    if (zz) { zz->hurtResistantTime = 0; living_attack_entity_as_mob(zz, &p->e); }
    CHECK("shield raised < 5 ticks does not block", fabsf(p->e.health - 17.0f) < 1e-6f, "health %.2f (want 17)", p->e.health);
    player_stop_active_hand(p);
    stack_free(&p->offhand); memset(&p->offhand, 0, sizeof p->offhand);
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
}

/* EnchantmentProtection.calcModifierDamage (1.12): Protection L, Fire 2L vs fire, Feather Falling 3L vs falls, Blast
 * 2L vs explosions, Projectile 2L vs projectiles, 0 vs the void; summed over the armour (getEnchantmentModifierDamage)
 * and applied as damage * (1 - clamp(sum, 0, 20) / 25) (CombatRules.getDamageAfterMagicAbsorb). */
static void test_parity_protection(World *w, Player *p) {
    kill_all_non_players(w);
    Entity *z = entity_summon(w, "zombie", 26.5, 100.0, 8.5);
    if (!z) { CHECK("protection test zombie", 0, "summon failed"); return; }
    living_set_slot(z, EQ_HEAD, enchanted(310, 1, 4));    /* Fire Protection IV */
    living_set_slot(z, EQ_CHEST, enchanted(311, 0, 4));   /* Protection IV */
    living_set_slot(z, EQ_LEGS, enchanted(312, 3, 3));    /* Blast Protection III */
    ItemStack boots = enchanted(313, 2, 4);               /* Feather Falling IV + Projectile Protection II */
    ench_add_to_stack(&boots, 4, 2);
    living_set_slot(z, EQ_FEET, boots);
    DamageSource gen = ds_generic(DMG_GENERIC), fall = ds_generic(DMG_FALL), fire = ds_generic(DMG_IN_FIRE);
    DamageSource boom = ds_explosion(NULL), arrow = ds_arrow(NULL, NULL), voidd = ds_generic(DMG_OUT_OF_WORLD);
    int mg = ench_protection_modifier(z, &gen), mf = ench_protection_modifier(z, &fall), mi = ench_protection_modifier(z, &fire);
    int me = ench_protection_modifier(z, &boom), ma = ench_protection_modifier(z, &arrow), mv = ench_protection_modifier(z, &voidd);
    CHECK("protection modifiers use the 1.12 values (L, 2L fire, 3L fall, 2L blast/projectile)",
          mg == 4 && mf == 4 + 12 && mi == 4 + 8 && me == 4 + 6 && ma == 4 + 4 && mv == 0,
          "generic %d fall %d fire %d blast %d projectile %d void %d (want 4 16 12 10 8 0)", mg, mf, mi, me, ma, mv);
    CHECK("getDamageAfterMagicAbsorb: 10 * (1 - 16/25) = 3.6, capped at 20 -> 2",
          fabsf(combat_damage_after_magic_absorb(10.0f, 16.0f) - 3.6f) < 1e-5f && fabsf(combat_damage_after_magic_absorb(10.0f, 28.0f) - 2.0f) < 1e-5f,
          "%.4f %.4f", combat_damage_after_magic_absorb(10.0f, 16.0f), combat_damage_after_magic_absorb(10.0f, 28.0f));
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
}

/* Entity.move -> dealFireDamage(1) skips isImmuneToFire entities; Entity.onEntityUpdate's lava check likewise
 * (setOnFireFromLava). A zombie standing in fire loses health, a pigman and a magma cube do not; primed TNT and
 * area effect clouds are fire immune too (EntityTNTPrimed, EntityAreaEffectCloud constructors). */
static void test_parity_fire_immune(World *w, Player *p) {
    kill_all_non_players(w);
    const char *names[3] = {"zombie", "zombie_pigman", "magma_cube"};
    float lost[3] = {0};
    for (int i = 0; i < 3; i++) {
        double x = 30.5 + i * 3, z = 20.5;
        world_set_state(w, (int)x, 100, (int)z, block_by_name("fire")->default_state, 2);
        Entity *e = entity_summon(w, names[i], x, 100.0, z);
        if (!e) { CHECK("fire immunity mob", 0, "%s", names[i]); continue; }
        float h = e->health;
        e->hurtResistantTime = 0;
        entity_move(e, 0, 0.0, 0.0, 0.0);
        lost[i] = h - e->health;
        world_set_state(w, (int)x, 100, (int)z, BS_AIR, 2);
    }
    Entity *tnt = entity_create(w, entity_type_by_name("minecraft:tnt"));
    Entity *cloud = entity_create(w, entity_type_by_name("minecraft:area_effect_cloud"));
    CHECK("fire contact: zombie hurt, pigman and magma cube immune (dealFireDamage)",
          lost[0] > 0.0f && lost[1] == 0.0f && lost[2] == 0.0f, "lost %.2f %.2f %.2f", lost[0], lost[1], lost[2]);
    CHECK("primed TNT and area effect clouds are fire immune", tnt && cloud && tnt->isImmuneToFire && cloud->isImmuneToFire, "");
    if (tnt) entity_free(tnt);
    if (cloud) entity_free(cloud);
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
}

/* CombatTracker.getDeathMessage is an ITextComponent: its text as the client draws it, without the formatting codes */
void net_strip_formatting(char *s);
static void death_text(Player *p, char *msg, size_t n) {
    entity_death_message(&p->e, msg, n);
    net_strip_formatting(msg);
}

static void test_parity_death_messages(World *w, Player *p) {
    i18n_load("en_us");
    combat_set_player_name("Steve");
    char msg[256];
    kill_all_non_players(w);
    /* slain by a zombie: EntityDamageSource("mob").getDeathMessage */
    reset_player(p, 24.5, 100.0, 8.5);
    Entity *z = entity_summon(w, "zombie", 24.5, 100.0, 10.5);
    if (z) living_set_slot(z, EQ_MAINHAND, (ItemStack){0});
    p->e.health = 2.0f;
    if (z) living_attack_entity_as_mob(z, &p->e);
    death_text(p, msg, sizeof msg);
    CHECK("death message: slain by a zombie", !strcmp(msg, "Steve was slain by Zombie"), "'%s'", msg);
    {
        /* the component: TextComponentTranslation("death.attack.mob", victim, attacker); the zombie's display name has
         * its SHOW_ENTITY hover (type minecraft:zombie) and its UUID as insertion; the player's the /msg suggestion */
        char *json = entity_death_message_json(&p->e);
        char uuid[40];
        if (z) uuid_format(z->uuid_most, z->uuid_least, uuid);
        CHECK("death message component: translate key and hovers", json && strstr(json, "\"translate\":\"death.attack.mob\"") &&
              strstr(json, "\"action\":\"show_entity\"") && strstr(json, "minecraft:zombie") && z && strstr(json, uuid) &&
              strstr(json, "\"value\":\"/msg Steve \""), "%.300s", json ? json : "(null)");
        free(json);
    }
    /* a custom-named weapon: EntityDamageSource.getDeathMessage only adds it when "<key>.item" translates - there is
     * no death.attack.mob.item in 1.12, so a zombie's named sword is not mentioned */
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.ticksExisted += 400;
    combat_tracker_tick(&p->e);
    combat_clear_death_message(&p->e);
    if (z) {
        ItemStack sword = stack_make(276, 1, 0);
        sword.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *disp = nbt_new(TAG_COMPOUND, "display");
        nbt_set_string(disp, "Name", "Ouch");
        nbt_add(sword.tag, disp);
        living_set_slot(z, EQ_MAINHAND, sword);
        z->hurtResistantTime = 0;
        p->e.hurtResistantTime = 0;
        p->e.health = 1.0f;
        living_attack_entity_as_mob(z, &p->e);
    }
    death_text(p, msg, sizeof msg);
    CHECK("death message: a zombie's named sword is not named", !strcmp(msg, "Steve was slain by Zombie"), "'%s'", msg);
    if (z) living_set_slot(z, EQ_MAINHAND, (ItemStack){0});

    /* a long fall on its own: death.fell.accident.generic */
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.ticksExisted += 400;   /* past the tracker's 100/300-tick memory */
    combat_tracker_tick(&p->e);
    p->e.fallDistance = 30.0f;
    entity_attack(&p->e, DMG_FALL, 27.0f);
    death_text(p, msg, sizeof msg);
    CHECK("death message: fell from a high place", !strcmp(msg, "Steve fell from a high place"), "'%s'", msg);

    /* hit by a zombie, then a 10-block fall: getBestCombatEntry picks the entry before the fall -> doomed to fall */
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.ticksExisted += 400;
    combat_tracker_tick(&p->e);
    if (z) { z->hurtResistantTime = 0; living_attack_entity_as_mob(z, &p->e); }
    p->e.hurtResistantTime = 0;
    p->e.fallDistance = 10.0f;
    entity_attack(&p->e, DMG_FALL, 20.0f);
    death_text(p, msg, sizeof msg);
    /* EntityPlayer.damageEntity lowers the health before CombatTracker.trackDamage, whose reset() then sees a fighter
     * that is no longer alive and clears the zombie's entry: a lethal fall leaves only itself, so 1.12.2 says "fell
     * from a high place" (assist messages need the fall's entry to survive, which a lethal one never does) */
    CHECK("death message: a lethal fall after a zombie's hit", !strcmp(msg, "Steve fell from a high place"), "'%s'", msg);

    /* indirect source: an arrow from a skeleton names the shooter */
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.ticksExisted += 400;
    combat_tracker_tick(&p->e);
    Entity *sk = entity_summon(w, "skeleton", 24.5, 100.0, 14.5);
    DamageSource s = ds_arrow(NULL, sk);
    p->e.health = 1.0f;
    entity_attack_from(&p->e, &s, 5.0f);
    death_text(p, msg, sizeof msg);
    CHECK("death message: shot by a skeleton", sk && !strcmp(msg, "Steve was shot by Skeleton"), "'%s'", msg);
    /* EntityDamageSourceIndirect with a custom-named bow in the shooter's hand: death.attack.arrow.item and
     * ItemStack.getTextComponent ("[" + italic name + "]", SHOW_ITEM hover, rarity colour) */
    reset_player(p, 24.5, 100.0, 8.5);
    p->e.ticksExisted += 400;
    combat_tracker_tick(&p->e);
    combat_clear_death_message(&p->e);
    if (sk) {
        ItemStack bow = stack_make(261, 1, 0);
        bow.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *disp = nbt_new(TAG_COMPOUND, "display");
        nbt_set_string(disp, "Name", "Twang");
        nbt_add(bow.tag, disp);
        living_set_slot(sk, EQ_MAINHAND, bow);
        p->e.health = 1.0f;
        entity_attack_from(&p->e, &s, 5.0f);
    }
    death_text(p, msg, sizeof msg);
    {
        char *json = entity_death_message_json(&p->e);
        CHECK("death message: shot by a skeleton using [Twang]", sk && !strcmp(msg, "Steve was shot by Skeleton using [Twang]") && json &&
              strstr(json, "\"show_item\"") && strstr(json, "\"italic\":true") && strstr(json, "\"color\":\"white\""), "'%s'", msg);
        free(json);
    }
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
    combat_clear_death_message(&p->e);
}

int area_effect_cloud_bottle_breath(World *w, Entity *player);   /* mobs_misc.c */
Entity *area_effect_cloud_create(World *w, double x, double y, double z);
void area_effect_cloud_set_owner(Entity *c, Entity *owner, int particle);
int player_active_hand(Player *p);

static void clear_inventory(Player *p) {
    for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
    stack_free(&p->offhand); memset(&p->offhand, 0, sizeof p->offhand);
    p->current_item = 0;
}

static void test_parity_cooldowns(World *w, Player *p) {
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);
    clear_inventory(p);
    /* ItemEnderPearl: throwing sets a 20-tick cooldown; while it runs the pearl cannot be thrown (processRightClick) */
    p->main[0] = stack_make(368, 2, 0);
    int first = entity_item_right_click(w, &p->e, &p->main[0], 0);
    int second = entity_item_right_click(w, &p->e, &p->main[0], 0);
    for (int i = 0; i < 10; i++) entity_player_tick_extras(p);
    float half = player_cooldown_fraction(&p->e, 368, 0.0f);
    for (int i = 0; i < 10; i++) entity_player_tick_extras(p);
    CHECK("ender pearl: 20-tick cooldown blocks a second throw", first == 1 && second == 0 && p->main[0].count == 1 &&
          fabsf(half - 0.5f) < 1e-6f && !player_cooldown_active(&p->e, 368),
          "throws %d/%d, left %d, fraction after 10 ticks %.3f, active after 20: %d", first, second, p->main[0].count, half,
          player_cooldown_active(&p->e, 368));
    kill_all_non_players(w);

    /* EntityPlayer.blockUsingShield -> disableShield(true): blocking an axe always lowers the shield for 100 ticks */
    reset_player(p, 24.5, 100.0, 8.5);
    clear_inventory(p);
    p->e.rotationYaw = 0.0f; p->e.rotationPitch = 0.0f;
    p->offhand = stack_make(442, 1, 0);
    player_set_active_hand(&p->e, 1);
    p->item_in_use_count -= 10;
    Entity *z = entity_summon(w, "zombie", 24.5, 100.0, 10.5);
    if (z) { living_set_slot(z, EQ_MAINHAND, stack_make(258, 1, 0)); living_attack_entity_as_mob(z, &p->e); }
    CHECK("blocking an axe disables the shield (100-tick cooldown)", z && fabsf(p->e.health - 20.0f) < 1e-6f &&
          player_cooldown_active(&p->e, 442) && player_active_hand(p) < 0,
          "health %.1f, cooldown %d, active hand %d", p->e.health, player_cooldown_active(&p->e, 442), player_active_hand(p));
    player_stop_active_hand(p);
    player_cooldown_remove(&p->e, 442);
    kill_all_non_players(w);

    /* ItemGlassBottle: a dragon-owned cloud within reach shrinks by 0.5 and the bottle becomes dragon's breath */
    reset_player(p, 24.5, 100.0, 8.5);
    clear_inventory(p);
    p->main[0] = stack_make(374, 3, 0);
    Entity *dragon = entity_summon(w, "ender_dragon", 24.5, 130.0, 8.5);
    Entity *cloud = area_effect_cloud_create(w, 25.5, 100.0, 8.5);
    if (cloud) { area_effect_cloud_set_owner(cloud, dragon, PT_DRAGON_BREATH); world_add_entity(w, cloud); }
    int r = entity_item_right_click(w, &p->e, &p->main[0], 0);
    int breath = 0;
    for (int i = 0; i < INV_MAIN; i++) if (p->main[i].id == 437) breath += p->main[i].count;
    CHECK("glass bottle fills with dragon's breath from a dragon cloud", dragon && cloud && r == 1 && p->main[0].count == 2 &&
          breath == 1 && fabsf(cloud->width - 5.0f) < 1e-5f, "r %d, bottles %d, breath %d, cloud width %.2f (want 5)", r,
          p->main[0].count, breath, cloud ? cloud->width : -1.0f);
    kill_all_non_players(w);
    clear_inventory(p);

    /* adventure mode: CanDestroy / CanPlaceOn (the platform is stone) */
    player_set_game_type(p, 2);
    ItemStack pick = stack_make(274, 1, 0);
    p->main[0] = stack_copy(&pick);
    int plain = player_can_destroy_block(&p->e, 24, 99, 8);
    p->main[0].tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *cd = nbt_list("CanDestroy", TAG_STRING);
    Nbt *s1 = nbt_new(TAG_STRING, NULL); s1->str = xstrdup("minecraft:stone"); nbt_add(cd, s1);
    nbt_add(p->main[0].tag, cd);
    int listed = player_can_destroy_block(&p->e, 24, 99, 8);
    ItemStack blk = stack_make(3, 1, 0);
    int place_plain = player_can_edit(&p->e, 24, 100, 8, FACE_UP, &blk);
    blk.tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *cp = nbt_list("CanPlaceOn", TAG_STRING);
    Nbt *s2 = nbt_new(TAG_STRING, NULL); s2->str = xstrdup("stone"); nbt_add(cp, s2);
    nbt_add(blk.tag, cp);
    int place_listed = player_can_edit(&p->e, 24, 100, 8, FACE_UP, &blk);
    CHECK("adventure mode honours CanDestroy / CanPlaceOn", !plain && listed && !place_plain && place_listed,
          "destroy plain %d listed %d, place plain %d listed %d", plain, listed, place_plain, place_listed);
    stack_free(&blk); stack_free(&pick);
    player_set_game_type(p, 0);
    clear_inventory(p);
    reset_player(p, 24.5, 100.0, 8.5);
}

/* applyEntityAttributes base values, copied from every monster / passive / boss class (float literals like 0.23f
 * are widened exactly as Java's setBaseValue(0.23f) does). */
static void test_parity_attributes(World *w) {
    static const struct { const char *name; int attr; double v; } T[] = {
        {"blaze", ATTR_ATTACK_DAMAGE, 6.0}, {"blaze", ATTR_MOVEMENT_SPEED, (double)0.23f}, {"blaze", ATTR_FOLLOW_RANGE, 48.0},
        {"cave_spider", ATTR_MAX_HEALTH, 12.0}, {"cave_spider", ATTR_MOVEMENT_SPEED, (double)0.3f},
        {"chicken", ATTR_MAX_HEALTH, 4.0}, {"chicken", ATTR_MOVEMENT_SPEED, 0.25},
        {"cow", ATTR_MAX_HEALTH, 10.0}, {"cow", ATTR_MOVEMENT_SPEED, (double)0.2f}, {"mooshroom", ATTR_MAX_HEALTH, 10.0},
        {"creeper", ATTR_MOVEMENT_SPEED, 0.25}, {"creeper", ATTR_MAX_HEALTH, 20.0},
        {"elder_guardian", ATTR_MOVEMENT_SPEED, (double)0.3f}, {"elder_guardian", ATTR_ATTACK_DAMAGE, 8.0}, {"elder_guardian", ATTR_MAX_HEALTH, 80.0},
        {"enderman", ATTR_MAX_HEALTH, 40.0}, {"enderman", ATTR_MOVEMENT_SPEED, (double)0.3f}, {"enderman", ATTR_ATTACK_DAMAGE, 7.0}, {"enderman", ATTR_FOLLOW_RANGE, 64.0},
        {"endermite", ATTR_MAX_HEALTH, 8.0}, {"endermite", ATTR_MOVEMENT_SPEED, 0.25}, {"endermite", ATTR_ATTACK_DAMAGE, 2.0},
        {"evocation_illager", ATTR_MOVEMENT_SPEED, 0.5}, {"evocation_illager", ATTR_FOLLOW_RANGE, 12.0}, {"evocation_illager", ATTR_MAX_HEALTH, 24.0},
        {"ghast", ATTR_MAX_HEALTH, 10.0}, {"ghast", ATTR_FOLLOW_RANGE, 100.0},
        {"giant", ATTR_MAX_HEALTH, 100.0}, {"giant", ATTR_MOVEMENT_SPEED, 0.5}, {"giant", ATTR_ATTACK_DAMAGE, 50.0},
        {"guardian", ATTR_ATTACK_DAMAGE, 6.0}, {"guardian", ATTR_MOVEMENT_SPEED, 0.5}, {"guardian", ATTR_FOLLOW_RANGE, 16.0}, {"guardian", ATTR_MAX_HEALTH, 30.0},
        {"illusion_illager", ATTR_MOVEMENT_SPEED, 0.5}, {"illusion_illager", ATTR_FOLLOW_RANGE, 18.0}, {"illusion_illager", ATTR_MAX_HEALTH, 32.0},
        {"villager_golem", ATTR_MAX_HEALTH, 100.0}, {"villager_golem", ATTR_MOVEMENT_SPEED, 0.25}, {"villager_golem", ATTR_KNOCKBACK_RESISTANCE, 1.0},
        {"llama", ATTR_FOLLOW_RANGE, 40.0},
        {"ocelot", ATTR_MAX_HEALTH, 10.0}, {"ocelot", ATTR_MOVEMENT_SPEED, (double)0.3f},
        {"parrot", ATTR_MAX_HEALTH, 6.0}, {"parrot", ATTR_FLYING_SPEED, (double)0.4f}, {"parrot", ATTR_MOVEMENT_SPEED, (double)0.2f},
        {"pig", ATTR_MAX_HEALTH, 10.0}, {"pig", ATTR_MOVEMENT_SPEED, 0.25},
        {"zombie_pigman", ATTR_MOVEMENT_SPEED, (double)0.23f}, {"zombie_pigman", ATTR_ATTACK_DAMAGE, 5.0}, {"zombie_pigman", ATTR_SPAWN_REINFORCEMENTS, 0.0},
        {"polar_bear", ATTR_MAX_HEALTH, 30.0}, {"polar_bear", ATTR_FOLLOW_RANGE, 20.0}, {"polar_bear", ATTR_MOVEMENT_SPEED, 0.25}, {"polar_bear", ATTR_ATTACK_DAMAGE, 6.0},
        {"rabbit", ATTR_MAX_HEALTH, 3.0}, {"rabbit", ATTR_MOVEMENT_SPEED, (double)0.3f},
        {"sheep", ATTR_MAX_HEALTH, 8.0}, {"sheep", ATTR_MOVEMENT_SPEED, (double)0.23f},
        {"shulker", ATTR_MAX_HEALTH, 30.0},
        {"silverfish", ATTR_MAX_HEALTH, 8.0}, {"silverfish", ATTR_MOVEMENT_SPEED, 0.25}, {"silverfish", ATTR_ATTACK_DAMAGE, 1.0},
        /* wither skeleton: 4.0 is set in onInitialSpawn, a bare constructor keeps EntityMob's 2.0 */
        {"skeleton", ATTR_MOVEMENT_SPEED, 0.25}, {"stray", ATTR_MOVEMENT_SPEED, 0.25}, {"wither_skeleton", ATTR_ATTACK_DAMAGE, 2.0},
        {"skeleton_horse", ATTR_MAX_HEALTH, 15.0}, {"skeleton_horse", ATTR_MOVEMENT_SPEED, (double)0.2f},
        {"zombie_horse", ATTR_MAX_HEALTH, 15.0}, {"zombie_horse", ATTR_MOVEMENT_SPEED, (double)0.2f},
        {"snowman", ATTR_MAX_HEALTH, 4.0}, {"snowman", ATTR_MOVEMENT_SPEED, (double)0.2f},
        {"spider", ATTR_MAX_HEALTH, 16.0}, {"spider", ATTR_MOVEMENT_SPEED, (double)0.3f},
        {"squid", ATTR_MAX_HEALTH, 10.0}, {"bat", ATTR_MAX_HEALTH, 6.0},
        {"vex", ATTR_MAX_HEALTH, 14.0}, {"vex", ATTR_ATTACK_DAMAGE, 4.0},
        {"villager", ATTR_MOVEMENT_SPEED, 0.5},
        {"vindication_illager", ATTR_MOVEMENT_SPEED, (double)0.35f}, {"vindication_illager", ATTR_FOLLOW_RANGE, 12.0},
        {"vindication_illager", ATTR_MAX_HEALTH, 24.0}, {"vindication_illager", ATTR_ATTACK_DAMAGE, 5.0},
        {"witch", ATTR_MAX_HEALTH, 26.0}, {"witch", ATTR_MOVEMENT_SPEED, 0.25},
        {"wither", ATTR_MAX_HEALTH, 300.0}, {"wither", ATTR_MOVEMENT_SPEED, (double)0.6f}, {"wither", ATTR_FOLLOW_RANGE, 40.0}, {"wither", ATTR_ARMOR, 4.0},
        /* the EntityWolf constructor calls setTamed(false), which sets ATTACK_DAMAGE to 4.0 even when untamed */
        {"wolf", ATTR_MOVEMENT_SPEED, (double)0.3f}, {"wolf", ATTR_MAX_HEALTH, 8.0}, {"wolf", ATTR_ATTACK_DAMAGE, 4.0},
        {"zombie", ATTR_FOLLOW_RANGE, 35.0}, {"zombie", ATTR_MOVEMENT_SPEED, (double)0.23f}, {"zombie", ATTR_ATTACK_DAMAGE, 3.0}, {"zombie", ATTR_ARMOR, 2.0},
        {"husk", ATTR_ATTACK_DAMAGE, 3.0}, {"zombie_villager", ATTR_ARMOR, 2.0},
        {"ender_dragon", ATTR_MAX_HEALTH, 200.0},
    };
    int bad = 0, n = (int)(sizeof T / sizeof T[0]);
    char first[160] = "";
    for (int i = 0; i < n; i++) {
        const EntityType *t = entity_type_by_name(T[i].name);
        Entity *e = t ? entity_create(w, t) : NULL;
        double v = e ? living_attr_base(e, T[i].attr) : -1.0;
        if (!e || fabs(v - T[i].v) > 1e-12) {
            printf("      %s attr %d = %.9g (want %.9g)\n", T[i].name, T[i].attr, v, T[i].v);
            if (!bad) snprintf(first, sizeof first, "%s attr %d = %.9g (want %.9g)", T[i].name, T[i].attr, v, T[i].v);
            bad++;
        }
        if (e) entity_free(e);
    }
    CHECK("applyEntityAttributes base values (all mobs)", bad == 0, "%d of %d differ%s%s", bad, n, bad ? "; first: " : "", first);
    /* EntitySlime.setSlimeSize(4): max health 16, speed 0.2f + 0.1f * 4 (float sum); EntityMagmaCube adds armor 3 * 4 */
    Entity *sl = entity_create(w, entity_type_by_name("slime")), *mc = entity_create(w, entity_type_by_name("magma_cube"));
    int ok = sl && mc && entity_set_int(sl, "slime.size", 4) && entity_set_int(mc, "slime.size", 4);
    double want_ms = (double)(0.2f + 0.1f * 4.0f);
    ok = ok && living_attr_base(sl, ATTR_MAX_HEALTH) == 16.0 && living_attr_base(sl, ATTR_MOVEMENT_SPEED) == want_ms &&
         living_attr_base(mc, ATTR_ARMOR) == 12.0 && living_attr_base(mc, ATTR_MOVEMENT_SPEED) == want_ms;
    CHECK("slime / magma cube size 4 attributes", ok, "slime mh %.3f ms %.9g, magma armor %.3f ms %.9g (want 16, %.9g, 12)",
          sl ? living_attr_base(sl, ATTR_MAX_HEALTH) : -1, sl ? living_attr_base(sl, ATTR_MOVEMENT_SPEED) : -1,
          mc ? living_attr_base(mc, ATTR_ARMOR) : -1, mc ? living_attr_base(mc, ATTR_MOVEMENT_SPEED) : -1, want_ms);
    if (sl) entity_free(sl);
    if (mc) entity_free(mc);
}

static void test_new_features(const char *root) {
    World *w = testworld_open(root, "flat_test");
    if (!w) { CHECK("open flat_test (new features)", 0, "see tests/testworlds.h"); return; }
    w->read_only = 1;
    w->info.difficulty = 2;
    w->info.raining = 0; w->info.thundering = 0; w->rain_strength = 0; w->thunder_strength = 0;
    set_rule(w, "doMobSpawning", "false");
    set_rule(w, "doDaylightCycle", "false");
    set_rule(w, "mobGriefing", "false");
    for (int cx = -4; cx <= 5; cx++)
        for (int cz = -4; cz <= 5; cz++) {
            Chunk *c = world_get_chunk(w, cx, cz);
            if (c) entities_load_chunk(w, c);
        }
    kill_all_non_players(w);
    build_platform(w);
    w->info.world_time = 6000;
    /* World.getTotalWorldTime: pinned, not inherited from level.dat. A freshly generated world starts at 0,
     * and code that compares totalWorldTime against a timestamp initialised to 0 - EntityArmorStand's
     * punchCooldown, for one (l - punchCooldown > 5) - then behaves as if the event had just happened. */
    w->info.total_time = 6000;
    world_calculate_skylight_subtracted(w, 1.0f);

    Player *p = player_create(w);
    player_set_game_type(p, 0);
    reset_player(p, 24.5, 100.0, 8.5);

    test_leash(w, p);
    test_elytra(w, p);
    test_minecart_tnt(w, p);
    test_minecart_loot(w, p);
    test_village_roundtrip(w, p);
    test_fishing_wait(w, p);
    test_parity_potions(w, p);
    test_parity_combat(w, p);
    test_spawn_chunk_order(w);
    test_cloud_nbt(w);
    test_parity_protection(w, p);
    test_parity_fire_immune(w, p);
    test_parity_death_messages(w, p);
    test_parity_attributes(w);
    test_parity_cooldowns(w, p);

    world_remove_entity_ptr(w, &p->e);
    world_free_entities(w);
    player_free(p);
    world_close(w);
}

/* ------------------------------------------------------------------ line-by-line audit groups
 * Each group opens its own read-only test world (flat_test unless it asks for another; tests/testworlds.h) with a
 * stone platform at y 99 (x -16..47, z -16..31, air above), normal difficulty, day 6000, no mob spawning/daylight/
 * griefing, and a survival player at 24.5,100,8.5. */
static World *audit_open_named(const char *root, const char *world, Player **pp) {
    World *w = testworld_open(root, world);
    if (!w) { CHECK("open the test world (audit)", 0, "%s", world); *pp = NULL; return NULL; }
    w->read_only = 1;
    w->info.difficulty = 2;
    w->info.raining = 0; w->info.thundering = 0; w->rain_strength = 0; w->thunder_strength = 0;
    set_rule(w, "doMobSpawning", "false");
    set_rule(w, "doDaylightCycle", "false");
    set_rule(w, "mobGriefing", "false");
    for (int cx = -4; cx <= 5; cx++)
        for (int cz = -4; cz <= 5; cz++) {
            Chunk *c = world_get_chunk(w, cx, cz);
            if (c) entities_load_chunk(w, c);
        }
    kill_all_non_players(w);
    build_platform(w);
    w->info.world_time = 6000;
    /* World.getTotalWorldTime: pinned, not inherited from level.dat. A freshly generated world starts at 0,
     * and code that compares totalWorldTime against a timestamp initialised to 0 - EntityArmorStand's
     * punchCooldown, for one (l - punchCooldown > 5) - then behaves as if the event had just happened. */
    w->info.total_time = 6000;
    world_calculate_skylight_subtracted(w, 1.0f);
    Player *p = player_create(w);
    player_set_game_type(p, 0);
    reset_player(p, 24.5, 100.0, 8.5);
    *pp = p;
    return w;
}

static World *audit_open(const char *root, Player **pp) { return audit_open_named(root, "flat_test", pp); }

static void audit_close(World *w, Player *p) {
    if (!w) return;
    if (p) { world_remove_entity_ptr(w, &p->e); }
    world_free_entities(w);
    if (p) player_free(p);
    world_close(w);
}

/* ------------------------------------------------------------------ audit_path: net.minecraft.pathfinding */
PathNodeType nav_node_type_for_entity(Entity *e, int x, int y, int z);            /* pathfinding.c */
void nav_on_block_update(World *w, int x, int y, int z, BState old, BState s);   /* pathfinding.c (PathWorldListener) */

static void path_put(World *w, int x, int y, int z, int id, int meta) { world_set_state(w, x, y, z, block_state_from_meta(id, meta), 2); }

/* 1 if p holds exactly the n points pts (x, y, z) */
static int path_is(const Path *p, const int (*pts)[3], int n) {
    if (!p || p->count != n || p->length != n) return 0;
    for (int i = 0; i < n; i++)
        if (p->pts[i].x != pts[i][0] || p->pts[i].y != pts[i][1] || p->pts[i].z != pts[i][2]) return 0;
    return 1;
}

static void path_print(const char *what, const Path *p) {
    printf("      %s:", what);
    if (!p) { printf(" (null)\n"); return; }
    for (int i = 0; i < p->count; i++) printf(" (%d,%d,%d)", p->pts[i].x, p->pts[i].y, p->pts[i].z);
    printf("\n");
}

static Entity *path_mob(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    if (!e) return NULL;
    entity_set_position(e, x, y, z);
    e->onGround = 1;
    return e;
}

/* ------------------------------------------------------------------ UltraFPS Far Mob AI */
/* ultrafps.h's "Far Mob AI": a mob farther than the range from every player runs its two task lists (EntityAITasks:
 * targetTasks, tasks) every Nth tick only, a mob inside the range every tick; with the setting off, or the mode off,
 * every mob every tick. The task lists' own tick counters (tickCount) count the calls. */
static void test_far_mob_ai(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    reset_player(p, 0.5, 100.0, 0.5);
    Entity *near = path_mob(w, "cow", 8.5, 100.0, 0.5), *far = path_mob(w, "zombie", 40.5, 100.0, 24.5);   /* 8 and 46.6 */
    if (!near || !far) { CHECK("far mob ai: create mobs", 0, "missing type"); audit_close(w, p); return; }
    world_add_entity(w, near);
    world_add_entity(w, far);
    int saved = g_ultrafps;
    UltraSettings su = g_ultra;
    int counts[3][2];
    for (int arm = 0; arm < 3; arm++) {
        g_ultrafps = arm != 0;
        ultra_defaults(&g_ultra);
        g_ultra.mob_ai_rate = arm == 2 ? 4 : 1;
        g_ultra.mob_ai_distance = 32;
        int n0 = near->lv->task_tick + near->lv->ttask_tick, f0 = far->lv->task_tick + far->lv->ttask_tick;
        for (int t = 0; t < 40; t++) {
            entity_set_position(near, 8.5, 100.0, 0.5);       /* where the range puts them, whatever they do */
            entity_set_position(far, 40.5, 100.0, 24.5);
            tick_world(w, p);
        }
        counts[arm][0] = near->lv->task_tick + near->lv->ttask_tick - n0;
        counts[arm][1] = far->lv->task_tick + far->lv->ttask_tick - f0;
    }
    CHECK("far mob ai: off (normal mode) - both lists of both mobs every tick", counts[0][0] == 80 && counts[0][1] == 80,
          "near %d far %d", counts[0][0], counts[0][1]);
    CHECK("far mob ai: UltraFPS, setting off - every tick", counts[1][0] == 80 && counts[1][1] == 80, "near %d far %d",
          counts[1][0], counts[1][1]);
    CHECK("far mob ai: every 4th tick beyond 32 blocks, every tick inside", counts[2][0] == 80 && counts[2][1] == 20,
          "near %d far %d", counts[2][0], counts[2][1]);
    g_ultra = su;
    g_ultrafps = saved;
    audit_close(w, p);
}

static void test_audit_path(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    /* ids: 1 stone, 9 water, 11 lava, 37 dandelion, 51 fire, 64 wooden door, 66 rail, 71 iron door, 81 cactus, 85 fence,
     * 96 trapdoor, 107 fence gate, 111 lily pad, 139 cobblestone wall, 213 magma */
    Entity *zb = path_mob(w, "zombie", 40.5, 100.0, -14.5), *ch = path_mob(w, "chicken", 40.5, 100.0, -14.5);
    Entity *pa = path_mob(w, "parrot", 40.5, 100.0, -14.5), *sp = path_mob(w, "spider", 40.5, 100.0, -14.5);
    Entity *bl = path_mob(w, "blaze", 40.5, 100.0, -14.5), *en = path_mob(w, "enderman", 40.5, 100.0, -14.5);
    if (!zb || !ch || !pa || !sp || !bl || !en) { CHECK("audit_path: create mobs", 0, "missing type"); audit_close(w, p); return; }

    /* PathNodeType malus defaults and the vanilla setPathPriority overrides (EntityBlaze, EntityEnderman, EntityChicken) */
    CHECK("PathNodeType default malus (zombie)",
          path_priority(zb, PNT_BLOCKED) == -1.0f && path_priority(zb, PNT_OPEN) == 0.0f && path_priority(zb, PNT_WALKABLE) == 0.0f &&
          path_priority(zb, PNT_TRAPDOOR) == 0.0f && path_priority(zb, PNT_FENCE) == -1.0f && path_priority(zb, PNT_LAVA) == -1.0f &&
          path_priority(zb, PNT_WATER) == 8.0f && path_priority(zb, PNT_RAIL) == 0.0f && path_priority(zb, PNT_DANGER_FIRE) == 8.0f &&
          path_priority(zb, PNT_DAMAGE_FIRE) == 16.0f && path_priority(zb, PNT_DANGER_CACTUS) == 8.0f &&
          path_priority(zb, PNT_DAMAGE_CACTUS) == -1.0f && path_priority(zb, PNT_DANGER_OTHER) == 8.0f &&
          path_priority(zb, PNT_DAMAGE_OTHER) == -1.0f && path_priority(zb, PNT_DOOR_OPEN) == 0.0f &&
          path_priority(zb, PNT_DOOR_WOOD_CLOSED) == -1.0f && path_priority(zb, PNT_DOOR_IRON_CLOSED) == -1.0f, "17 values");
    CHECK("setPathPriority overrides (blaze, enderman, chicken)",
          path_priority(bl, PNT_WATER) == -1.0f && path_priority(bl, PNT_LAVA) == 8.0f && path_priority(bl, PNT_DANGER_FIRE) == 0.0f &&
          path_priority(bl, PNT_DAMAGE_FIRE) == 0.0f && path_priority(en, PNT_WATER) == -1.0f && path_priority(ch, PNT_WATER) == 0.0f,
          "blaze water %.0f lava %.0f, enderman water %.0f, chicken water %.0f", path_priority(bl, PNT_WATER),
          path_priority(bl, PNT_LAVA), path_priority(en, PNT_WATER), path_priority(ch, PNT_WATER));
    /* EntityAISwimming's constructor: setCanSwim(true) (ground / climber) or setCanFloat(true) (flying); zombie, spider, parrot
     * and chicken all add it; PathNavigateGround.setCanEnterDoors(true) in getPathFinder; canOpenDoors false by default */
    CHECK("navigator flags (canSwim from EntityAISwimming, enterDoors)",
          zb->lv->nav.can_swim && sp->lv->nav.can_swim && pa->lv->nav.can_swim && ch->lv->nav.can_swim &&
          zb->lv->nav.can_enter_doors && !zb->lv->nav.can_open_doors && sp->lv->nav.kind == NAV_CLIMBER && pa->lv->nav.kind == NAV_FLYING,
          "swim z%d s%d p%d c%d, zombie enter %d open %d", zb->lv->nav.can_swim, sp->lv->nav.can_swim, pa->lv->nav.can_swim,
          ch->lv->nav.can_swim, zb->lv->nav.can_enter_doors, zb->lv->nav.can_open_doors);
    /* Path.getVectorFromIndex: x + (int)(width + 1) * 0.5 -> zombie 0.6: +0.5, spider 1.4: +1.0; y unchanged */
    {
        Path pp; PathPt pt = {3, 100, -4};
        pp.pts = &pt; pp.count = pp.length = 1; pp.index = 0;
        Vec3d a = path_vector_at(&pp, zb, 0), b = path_vector_at(&pp, sp, 0);
        CHECK("Path.getVectorFromIndex offset (int)(width+1)*0.5", a.x == 3.5 && a.z == -3.5 && a.y == 100.0 && b.x == 4.0 && b.z == -3.0,
              "zombie %.2f,%.2f spider %.2f,%.2f (want 3.5,-3.5 and 4,-3)", a.x, a.z, b.x, b.z);
    }

    /* ---- WalkNodeProcessor.getPathNodeType(world, x, y, z) on single blocks (row z 20 / 24, stone floor at y 99) */
    path_put(w, 12, 100, 20, 51, 0);                 /* fire */
    path_put(w, 18, 100, 20, 81, 0);                 /* cactus */
    path_put(w, 21, 99, 20, 213, 0);                 /* magma floor */
    path_put(w, 24, 100, 20, 11, 0);                 /* lava */
    path_put(w, 27, 100, 20, 9, 0);                  /* water */
    path_put(w, 30, 100, 20, 66, 0);                 /* rail */
    path_put(w, 0, 100, 24, 64, 0); path_put(w, 0, 101, 24, 64, 8);   /* closed oak door (upper half meta 8) */
    path_put(w, 3, 100, 24, 64, 4); path_put(w, 3, 101, 24, 64, 8);   /* open oak door: only the lower half stores OPEN */
    path_put(w, 6, 100, 24, 71, 0); path_put(w, 6, 101, 24, 71, 8);   /* closed iron door */
    path_put(w, 9, 100, 24, 96, 0);                  /* trapdoor */
    path_put(w, 12, 100, 24, 111, 0);                /* lily pad */
    path_put(w, 15, 100, 24, 85, 0);                 /* fence */
    path_put(w, 18, 100, 24, 139, 0);                /* cobblestone wall */
    path_put(w, 21, 100, 24, 107, 0);                /* closed fence gate */
    path_put(w, 24, 100, 24, 107, 4);                /* open fence gate */
    path_put(w, 27, 101, 24, 1, 0);                  /* 1-block-high gap under stone at 27,100,24 */
    {
        static const struct { int x, y, z; PathNodeType want; const char *what; } T[] = {
            {0, 100, 20, PNT_WALKABLE, "air on stone"}, {0, 101, 20, PNT_OPEN, "air on air"},
            {12, 100, 20, PNT_DAMAGE_FIRE, "fire"}, {13, 100, 20, PNT_DANGER_FIRE, "next to fire"},
            {13, 100, 21, PNT_DANGER_FIRE, "diagonal to fire"}, {12, 101, 20, PNT_DAMAGE_FIRE, "above fire"},
            {18, 100, 20, PNT_DAMAGE_CACTUS, "cactus"}, {19, 100, 20, PNT_DANGER_CACTUS, "next to cactus"},
            {18, 101, 20, PNT_DAMAGE_CACTUS, "above cactus"}, {21, 100, 20, PNT_DAMAGE_FIRE, "on magma"},
            {24, 100, 20, PNT_LAVA, "lava"}, {24, 101, 20, PNT_OPEN, "above lava (walk)"},
            {27, 100, 20, PNT_WATER, "water"}, {27, 101, 20, PNT_OPEN, "above water"}, {30, 100, 20, PNT_RAIL, "rail"},
            {0, 100, 24, PNT_DOOR_WOOD_CLOSED, "closed oak door"}, {0, 101, 24, PNT_DOOR_WOOD_CLOSED, "closed oak door top"},
            {3, 100, 24, PNT_DOOR_OPEN, "open oak door"}, {3, 101, 24, PNT_DOOR_WOOD_CLOSED, "open oak door top (raw)"},
            {6, 100, 24, PNT_DOOR_IRON_CLOSED, "closed iron door"}, {9, 100, 24, PNT_TRAPDOOR, "trapdoor"},
            {12, 100, 24, PNT_TRAPDOOR, "lily pad"}, {15, 100, 24, PNT_FENCE, "fence"}, {15, 101, 24, PNT_WALKABLE, "on fence"},
            {18, 100, 24, PNT_FENCE, "wall"}, {21, 100, 24, PNT_FENCE, "closed gate"}, {24, 100, 24, PNT_WALKABLE, "open gate"},
        };
        int bad = 0, n = (int)(sizeof T / sizeof T[0]);
        for (int i = 0; i < n; i++) {
            PathNodeType got = nav_node_type_at(zb, T[i].x, T[i].y, T[i].z);
            if (got != T[i].want) { printf("      %s at %d,%d,%d: %d (want %d)\n", T[i].what, T[i].x, T[i].y, T[i].z, got, T[i].want); bad++; }
        }
        CHECK("WalkNodeProcessor.getPathNodeType classification", bad == 0, "%d of %d differ", bad, n);
        /* FlyingNodeProcessor.getPathNodeType: air over lava is DAMAGE_FIRE, air over water OPEN */
        PathNodeType f1 = nav_node_type_at(pa, 24, 101, 20), f2 = nav_node_type_at(pa, 27, 101, 20), f3 = nav_node_type_at(pa, 0, 100, 20);
        CHECK("FlyingNodeProcessor.getPathNodeType (lava below, water below, floor)",
              f1 == PNT_DAMAGE_FIRE && f2 == PNT_OPEN && f3 == PNT_WALKABLE, "%d %d %d (want %d %d %d)", f1, f2, f3, PNT_DAMAGE_FIRE,
              PNT_OPEN, PNT_WALKABLE);
    }
    /* ---- getPathNodeType(entity, ...) sampled over floor(w+1) x floor(h+1) x floor(w+1): zombie 1x2x1, chicken 1x1x1.
     * Open door: lower DOOR_OPEN + upper (raw, not open) DOOR_WOOD_CLOSED -> the -1 type wins unless canOpenDoors. */
    {
        Navigator *n = &zb->lv->nav;
        PathNodeType s_closed = nav_node_type_for_entity(zb, 0, 100, 24), s_open = nav_node_type_for_entity(zb, 3, 100, 24);
        PathNodeType s_iron = nav_node_type_for_entity(zb, 6, 100, 24), s_rail = nav_node_type_for_entity(zb, 30, 100, 20);
        PathNodeType s_gap = nav_node_type_for_entity(zb, 27, 100, 24), c_gap = nav_node_type_for_entity(ch, 27, 100, 24);
        PathNodeType c_open = nav_node_type_for_entity(ch, 3, 100, 24), s_water = nav_node_type_for_entity(zb, 27, 100, 20);
        n->can_open_doors = 1;
        PathNodeType o_closed = nav_node_type_for_entity(zb, 0, 100, 24), o_open = nav_node_type_for_entity(zb, 3, 100, 24);
        PathNodeType o_iron = nav_node_type_for_entity(zb, 6, 100, 24);
        n->can_enter_doors = 0;
        PathNodeType x_closed = nav_node_type_for_entity(zb, 0, 100, 24), x_open = nav_node_type_for_entity(zb, 3, 100, 24);
        n->can_open_doors = 0; n->can_enter_doors = 1;
        CHECK("sized node types: doors vs canOpenDoors/canEnterDoors",
              s_closed == PNT_DOOR_WOOD_CLOSED && s_open == PNT_DOOR_WOOD_CLOSED && s_iron == PNT_DOOR_IRON_CLOSED && c_open == PNT_DOOR_OPEN &&
              o_closed == PNT_WALKABLE && o_open == PNT_DOOR_OPEN && o_iron == PNT_DOOR_IRON_CLOSED && x_closed == PNT_DOOR_WOOD_CLOSED &&
              x_open == PNT_BLOCKED,
              "default %d/%d/%d chicken-open %d, open %d/%d/%d, open-no-enter %d/%d", s_closed, s_open, s_iron, c_open, o_closed, o_open,
              o_iron, x_closed, x_open);
        CHECK("sized node types: rail off-rail = FENCE, low gap, water",
              s_rail == PNT_FENCE && s_gap == PNT_BLOCKED && c_gap == PNT_WALKABLE && s_water == PNT_WATER,
              "rail %d gap zombie %d chicken %d water %d (want %d %d %d %d)", s_rail, s_gap, c_gap, s_water, PNT_FENCE, PNT_BLOCKED,
              PNT_WALKABLE, PNT_WATER);
    }

    /* ---- PathFinder: fenced 1-wide L corridor (0..4,-8) + (4,-9..-12). Fences (FENCE, 1.5 high) are never nodes or
     * step-ups; a missing (fence) side neighbour does not open the diagonal because the other side is WALKABLE with
     * malus 0, so the only path is the corridor itself: 9 points. */
    for (int x = -1; x <= 5; x++)
        for (int z = -13; z <= -7; z++) {
            int corridor = (z == -8 && x >= 0 && x <= 4) || (x == 4 && z >= -12 && z <= -9);
            if (!corridor) path_put(w, x, 100, z, 85, 0);
        }
    static const int L[9][3] = {{0, 100, -8}, {1, 100, -8}, {2, 100, -8}, {3, 100, -8}, {4, 100, -8},
                                {4, 100, -9}, {4, 100, -10}, {4, 100, -11}, {4, 100, -12}};
    entity_set_position(zb, 0.5, 100.0, -7.5);
    zb->onGround = 1;
    Path *pl = nav_path_to_pos(zb, 4, 100, -12);
    if (!path_is(pl, L, 9)) path_print("L corridor", pl);
    CHECK("PathFinder: L corridor path (9 points)", path_is(pl, L, 9), "%d points", pl ? pl->count : -1);
    path_free(pl);
    zb->lv->nav.has_target = 0;

    /* ---- costs: row z -8 (10..16) with water at 13 (malus 8), detour row z -10 (11..15) via (11,-9) and (15,-9).
     * Zombie: straight 6 + 8 = 14 > detour 10 -> 11-point detour. Chicken (water malus 0): straight, 7 points, the water
     * node at y 100. */
    for (int x = 9; x <= 17; x++)
        for (int z = -11; z <= -7; z++) {
            int open = (z == -8 && x >= 10 && x <= 16) || (z == -10 && x >= 11 && x <= 15) || (z == -9 && (x == 11 || x == 15));
            if (!open) path_put(w, x, 100, z, 85, 0);
        }
    path_put(w, 13, 100, -8, 9, 0);
    static const int DZ[11][3] = {{10, 100, -8}, {11, 100, -8}, {11, 100, -9}, {11, 100, -10}, {12, 100, -10}, {13, 100, -10},
                                  {14, 100, -10}, {15, 100, -10}, {15, 100, -9}, {15, 100, -8}, {16, 100, -8}};
    static const int DC[7][3] = {{10, 100, -8}, {11, 100, -8}, {12, 100, -8}, {13, 100, -8}, {14, 100, -8}, {15, 100, -8}, {16, 100, -8}};
    entity_set_position(zb, 10.5, 100.0, -7.5);
    zb->onGround = 1;
    entity_set_position(ch, 10.5, 100.0, -7.5);
    ch->onGround = 1;
    Path *pz = nav_path_to_pos(zb, 16, 100, -8), *pc = nav_path_to_pos(ch, 16, 100, -8);
    if (!path_is(pz, DZ, 11)) path_print("zombie water detour", pz);
    if (!path_is(pc, DC, 7)) path_print("chicken through water", pc);
    CHECK("PathFinder costs: zombie avoids 1 water (malus 8)", path_is(pz, DZ, 11), "%d points", pz ? pz->count : -1);
    CHECK("PathFinder costs: chicken (water 0) walks through", path_is(pc, DC, 7), "%d points", pc ? pc->count : -1);
    path_free(pz);
    path_free(pc);
    zb->lv->nav.has_target = 0;

    /* ---- getSafePoint drop: getMaxFallHeight 3 without an attack target. From a 3-block tower (standing at y 103) the
     * fall loop checks 102, 101 (OPEN) and finds WALKABLE at 100 on its third step -> path (-10,103) (-9,100) (-8,100).
     * From a 4-block tower (y 104) the fourth step hits n5 >= 3 -> no neighbour at all -> no path.
     * (flat_test is solid above the carved y 100..103 layer: clear 104..106 around the towers first) */
    for (int x = -12; x <= -6; x++)
        for (int z = -12; z <= -2; z++)
            for (int y = 104; y <= 106; y++) world_set_state(w, x, y, z, BS_AIR, 2);
    for (int y = 100; y <= 102; y++) path_put(w, -10, y, -10, 1, 0);
    for (int y = 100; y <= 103; y++) path_put(w, -10, y, -4, 1, 0);
    static const int D3[3][3] = {{-10, 103, -10}, {-9, 100, -10}, {-8, 100, -10}};
    entity_set_position(zb, -9.5, 103.0, -9.5);
    zb->onGround = 1;
    Path *p3 = nav_path_to_pos(zb, -8, 100, -10);
    if (!path_is(p3, D3, 3)) path_print("3-block drop", p3);
    CHECK("getSafePoint: 3-block drop allowed", path_is(p3, D3, 3), "%d points", p3 ? p3->count : -1);
    path_free(p3);
    zb->lv->nav.has_target = 0;
    entity_set_position(zb, -9.5, 104.0, -3.5);
    zb->onGround = 1;
    Path *p4 = nav_path_to_pos(zb, -8, 100, -4);
    if (p4) path_print("4-block drop", p4);
    CHECK("getSafePoint: 4-block drop refused (maxFallHeight 3)", p4 == NULL, "%s", p4 ? "got a path" : "null");
    path_free(p4);
    zb->lv->nav.has_target = 0;

    /* ---- PathWorldListener.notifyBlockUpdate. Zombie in the world following the L corridor path (9 points, index 0):
     * final point (4,100,-12), entity (0.5,100,-7.5) -> midpoint (2.25, 100, -9.75); threshold (9 - 0)^2 = 81. */
    entity_set_position(zb, 0.5, 100.0, -7.5);
    zb->onGround = 1;
    world_add_entity(w, zb);
    Navigator *zn = &zb->lv->nav;
    nav_set_path(zb, nav_path_to_pos(zb, 4, 100, -12), 1.0);
    zn->last_time_updated = w->info.total_time;          /* within 20 ticks -> updatePath only sets tryUpdatePath */
    zn->try_update_path = 0;
    /* same collision box (null -> null): didBlockChange false */
    nav_on_block_update(w, 2, 100, -8, BS_AIR, block_state_from_meta(37, 0));
    int flag_same = zn->try_update_path;
    /* (40,100,20): (40-2.25)^2 + (20+9.75)^2 = 2310.1 >= 81 -> ignored */
    nav_on_block_update(w, 40, 100, 20, BS_AIR, g_stone);
    int flag_far = zn->try_update_path;
    /* (2,100,-8) on the path: 0.25^2 + 1.75^2 = 3.125 < 81 -> updatePath -> tryUpdatePath */
    path_put(w, 2, 100, -8, 1, 0);
    nav_on_block_update(w, 2, 100, -8, BS_AIR, g_stone);
    int flag_near = zn->try_update_path;
    CHECK("PathWorldListener: didBlockChange / distance / recent update",
          !flag_same && !flag_far && flag_near, "same-box %d far %d near %d (want 0 0 1)", flag_same, flag_far, flag_near);
    /* more than 20 ticks since the last update: the path is recomputed at once; the stone at (2,100,-8) is stepped over
     * (getSafePoint step-up: 101 - 100 = 1 <= 1.125, box above clear) and the drop back to y 100 is an OPEN fall. */
    static const int LS[9][3] = {{0, 100, -8}, {1, 100, -8}, {2, 101, -8}, {3, 100, -8}, {4, 100, -8},
                                 {4, 100, -9}, {4, 100, -10}, {4, 100, -11}, {4, 100, -12}};
    zn->last_time_updated = w->info.total_time - 21;
    zn->try_update_path = 0;
    nav_on_block_update(w, 2, 100, -8, BS_AIR, g_stone);
    if (!path_is(zn->path, LS, 9)) path_print("recomputed path", zn->path);
    CHECK("PathWorldListener: path recomputed over the new block", path_is(zn->path, LS, 9) && !zn->try_update_path &&
          zn->last_time_updated == w->info.total_time, "%d points, try %d", zn->path ? zn->path->count : -1, zn->try_update_path);

    entity_free(ch);
    entity_free(pa);
    entity_free(sp);
    entity_free(bl);
    entity_free(en);
    kill_all_non_players(w);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_aiA: net.minecraft.entity.ai (AttackMelee..LookIdle,
 * EntityAITarget) */
static Entity *aiA_spawn(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    if (!e) return NULL;
    entity_set_position(e, x, y, z);
    e->onGround = 1;
    world_add_entity(w, e);
    return e;
}
static void aiA_clear_senses(Entity *e) { e->lv->seen_count = 0; e->lv->unseen_count = 0; }

static void test_audit_aiA(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;
    reset_player(p, 14.5, 100.0, 10.5);

    /* ---- EntityAIHurtByTarget: super(creature, true) -> shouldCheckSight. Zombie at 10.5, player at 14.5, stone wall at
     * x=12 (y 100..102): the revenge target cannot be seen, so isSuitableTarget fails; without the wall it succeeds. */
    Entity *za = aiA_spawn(w, "zombie", 10.5, 100.0, 10.5);
    AITask *hbt = za ? ai_find(za, &AI_HURT_BY_TARGET, 1) : NULL;
    if (!za || !hbt) { CHECK("audit_aiA: zombie + HurtByTarget", 0, "missing"); audit_close(w, p); return; }
    for (int y = 100; y <= 102; y++) for (int z = 8; z <= 13; z++) world_set_state(w, 12, y, z, g_stone, 2);
    za->ticksExisted = 5;
    living_set_revenge_target(za, pe);           /* revengeTimer 5 != revengeTimerOld 0 */
    aiA_clear_senses(za);
    int behind_wall = hbt->cls->should_execute(za, hbt);
    for (int y = 100; y <= 102; y++) for (int z = 8; z <= 13; z++) world_set_air(w, 12, y, z);
    aiA_clear_senses(za);
    int in_view = hbt->cls->should_execute(za, hbt);
    CHECK("HurtByTarget checks sight (shouldCheckSight = true)", !behind_wall && in_view, "behind wall %d (want 0), in view %d (want 1)",
          behind_wall, in_view);

    /* ---- alertOthers: box = (pos, pos+1).grow(followRange 35, 10, 35), class EntityZombie incl. subclasses, excluded
     * EntityPigZombie (exact class). Husk B and zombie D helped; pigman C excluded; zombie F (minY 110.5 < 111) inside,
     * zombie E (minY 111.5 >= 111) outside the 10-block vertical reach. */
    Entity *zb = aiA_spawn(w, "husk", 20.5, 100.0, 10.5), *zc = aiA_spawn(w, "zombie_pigman", 10.5, 100.0, 14.5);
    Entity *zd = aiA_spawn(w, "zombie", 0.5, 100.0, 20.5), *ze = aiA_spawn(w, "zombie", 10.5, 111.5, 10.5);
    Entity *zf = aiA_spawn(w, "zombie", 10.5, 110.5, 5.5);
    if (zb && zc && zd && ze && zf) {
        hbt->cls->start(za, hbt);
        CHECK("HurtByTarget.alertOthers (subclasses, excluded class, 10-block y)",
              living_attack_target(za) == pe && living_attack_target(zb) == pe && !living_attack_target(zc) && living_attack_target(zd) == pe &&
              !living_attack_target(ze) && living_attack_target(zf) == pe && hbt->unseen_memory == 300,
              "self %d husk %d pigman %d zombie %d above %d edge %d memory %d", living_attack_target(za) == pe, living_attack_target(zb) == pe,
              living_attack_target(zc) != NULL, living_attack_target(zd) == pe, living_attack_target(ze) != NULL, living_attack_target(zf) == pe,
              hbt->unseen_memory);
    } else CHECK("audit_aiA: alert mobs", 0, "missing");

    /* ---- alertOthers for EntityTameable: getOwner() must match (untamed B helps untamed A, tamed C does not) */
    Entity *wa = aiA_spawn(w, "wolf", 40.5, 100.0, 25.5), *wb = aiA_spawn(w, "wolf", 43.5, 100.0, 25.5);
    Entity *wc = aiA_spawn(w, "wolf", 44.5, 100.0, 28.5), *sk = aiA_spawn(w, "skeleton", 46.5, 100.0, 20.5);
    AITask *whbt = wa ? ai_find(wa, &AI_HURT_BY_TARGET, 1) : NULL;
    if (wa && wb && wc && sk && whbt) {
        tameable_set_tamed_by(wc, pe);
        wa->ticksExisted = 5;
        living_set_revenge_target(wa, sk);
        whbt->cls->start(wa, whbt);
        CHECK("HurtByTarget.alertOthers owner match (wolves)", living_attack_target(wb) == sk && !living_attack_target(wc),
              "untamed helper %d, tamed helper %d (want 1, 0)", living_attack_target(wb) == sk, living_attack_target(wc) != NULL);
        /* isSuitableTarget: a tamed wolf never targets its owner; a tamed llama is not IEntityOwnable and is on no team
         * with its owner, so the owner is a suitable (spit) target */
        Entity *ll = aiA_spawn(w, "llama", 30.5, 100.0, -14.5);
        if (ll) {
            ll->lv->tamed = 1; ll->lv->has_owner = 1; ll->lv->owner_most = pe->uuid_most; ll->lv->owner_least = pe->uuid_least;
            int wolf_owner = ai_is_suitable_target(wc, pe, 0, 0), llama_owner = ai_is_suitable_target(ll, pe, 0, 0);
            CHECK("isSuitableTarget owner rule (IEntityOwnable only)", !wolf_owner && llama_owner, "wolf->owner %d (want 0), llama->owner %d (want 1)",
                  wolf_owner, llama_owner);
        }
    } else CHECK("audit_aiA: wolves", 0, "missing");

    /* ---- EntityAIFollowParent: getEntitiesWithinAABB(EntityCow.class) also returns EntityMooshroom */
    Entity *calf = aiA_spawn(w, "cow", -10.5, 100.0, 25.5), *moo = aiA_spawn(w, "mooshroom", -5.5, 100.0, 25.5);
    AITask *fp = calf ? ai_find(calf, &AI_FOLLOW_PARENT, 0) : NULL;
    if (calf && moo && fp) {
        ageable_set_growing_age(calf, -24000);
        int ok = fp->cls->should_execute(calf, fp);
        CHECK("FollowParent: cow calf follows adult mooshroom (d2 25 >= 9)", ok && fp->target == moo, "exec %d target %s", ok,
              fp->target == moo ? "mooshroom" : "other");
    } else CHECK("audit_aiA: calf", 0, "missing");

    /* ---- EntityAILeapAtTarget (spider, 0.4f). shouldExecute: d2 < 4 or > 16 -> false before any RNG; else onGround and
     * rand.nextInt(5) == 0. startExecuting with target 3,4 away (f = 5), motionX 0.1:
     *   motionX = 0.1 + 3/5*0.5*(double)0.8f + 0.1*(double)0.2f = 0.1 + 0.2400000035762787 + 0.020000000298023225
     *           = 0.3600000038743019;  motionZ = 4/5*0.5*(double)0.8f = 0.32000000476837158;  motionY = (double)0.4f */
    Entity *spd = aiA_spawn(w, "spider", -10.5, 100.0, -10.5), *pig = aiA_spawn(w, "pig", -9.0, 100.0, -10.5);
    AITask *lp = spd ? ai_find(spd, &AI_LEAP_AT_TARGET, 0) : NULL;
    if (spd && pig && lp) {
        entity_vt(spd)->set_attack_target(spd, pig);
        JRandom r0 = spd->rand;
        int near = lp->cls->should_execute(spd, lp);
        int near_rng = spd->rand.seed == r0.seed;
        entity_set_position(pig, -5.5, 100.0, -10.5);
        int far = lp->cls->should_execute(spd, lp);
        int far_rng = spd->rand.seed == r0.seed;
        entity_set_position(pig, -7.5, 100.0, -10.5);
        JRandom r1 = spd->rand;
        int want = jr_next_int_n(&r1, 5) == 0;
        int mid = lp->cls->should_execute(spd, lp);
        CHECK("LeapAtTarget.shouldExecute range 4..16 then nextInt(5)", !near && near_rng && !far && far_rng && mid == want && spd->rand.seed == r1.seed,
              "d2 2.25 -> %d, d2 25 -> %d, d2 9 -> %d (want %d)", near, far, mid, want);
        entity_set_position(pig, -7.5, 100.0, -6.5);
        lp->target = pig;
        spd->motionX = 0.1; spd->motionY = 0.0; spd->motionZ = 0.0;
        lp->cls->start(spd, lp);
        CHECK("LeapAtTarget.startExecuting motion", fabs(spd->motionX - 0.3600000038743019) < 1e-12 && fabs(spd->motionZ - 0.32000000476837158) < 1e-12 &&
              spd->motionY == (double)0.4f, "motion %.16f %.16f %.16f", spd->motionX, spd->motionY, spd->motionZ);
    } else CHECK("audit_aiA: spider", 0, "missing");

    /* ---- EntityAIEatGrass: shouldExecute rand.nextInt(isChild ? 50 : 1000) != 0 -> false; eatingGrassTimer 40, grass
     * turns to dirt when the timer reaches 4 (36th update) with mobGriefing */
    Entity *sh = aiA_spawn(w, "sheep", 0.5, 100.0, -14.5);
    AITask *eg = sh ? ai_find(sh, &AI_EAT_GRASS, 0) : NULL;
    if (sh && eg) {
        world_set_state(w, 0, 99, -15, block_state_from_meta(2, 0), 2);
        int okr = 1;
        for (int i = 0; i < 200; i++) {
            JRandom c = sh->rand;
            int want = jr_next_int_n(&c, 1000) == 0;
            int got = eg->cls->should_execute(sh, eg);
            if (got != want || c.seed != sh->rand.seed) okr = 0;
        }
        ageable_set_growing_age(sh, -24000);
        for (int i = 0; i < 200; i++) {
            JRandom c = sh->rand;
            int want = jr_next_int_n(&c, 50) == 0;
            int got = eg->cls->should_execute(sh, eg);
            if (got != want || c.seed != sh->rand.seed) okr = 0;
        }
        ageable_set_growing_age(sh, 0);
        CHECK("EatGrass.shouldExecute nextInt(1000) adult / nextInt(50) child", okr, "400 draws");
        set_rule(w, "mobGriefing", "true");
        eg->cls->start(sh, eg);
        int t0 = eg->timer;
        for (int i = 0; i < 35; i++) eg->cls->update(sh, eg);
        int before = BS_ID(world_get_state(w, 0, 99, -15));
        eg->cls->update(sh, eg);
        int after = BS_ID(world_get_state(w, 0, 99, -15));
        CHECK("EatGrass timer 40, grass -> dirt at timer 4", t0 == 40 && before == 2 && after == 3 && eg->timer == 4 && eg->cls->should_continue(sh, eg),
              "timer0 %d, block after 35 updates %d, after 36 %d, timer %d", t0, before, after, eg->timer);
        set_rule(w, "mobGriefing", "false");
    } else CHECK("audit_aiA: sheep", 0, "missing");

    /* ---- EntityAIBreakDoor.shouldContinueExecuting: getDistanceSq(BlockPos) is to the block corner (no +0.5): door at
     * 10,101,-5 (upper half); zombie at 9,100,-4 -> 1+1+1 = 3 < 4 (continue; the centre would give 6.75);
     * zombie at 11.9,100,-4.5 -> 3.61+1+0.25 = 4.86 (stop) */
    Entity *zz = aiA_spawn(w, "zombie", 9.0, 100.0, -4.0);
    if (zz) {
        world_set_state(w, 10, 100, -5, block_state_from_meta(64, 0), 2);
        world_set_state(w, 10, 101, -5, block_state_from_meta(64, 8), 2);
        AITask bd; memset(&bd, 0, sizeof bd);
        bd.cls = &AI_BREAK_DOOR; bd.bx = 10; bd.by = 101; bd.bz = -5;
        int c1 = AI_BREAK_DOOR.should_continue(zz, &bd);
        entity_set_position(zz, 11.9, 100.0, -4.5);
        int c2 = AI_BREAK_DOOR.should_continue(zz, &bd);
        bd.timer = 241;
        entity_set_position(zz, 9.0, 100.0, -4.0);
        int c3 = AI_BREAK_DOOR.should_continue(zz, &bd);
        CHECK("BreakDoor continue: corner distance < 4, breakingTime <= 240", c1 && !c2 && !c3, "d2 3 -> %d, d2 4.86 -> %d, time 241 -> %d", c1, c2, c3);
        world_set_air(w, 10, 101, -5);
        world_set_air(w, 10, 100, -5);
    }

    kill_all_non_players(w);
    audit_close(w, p);
}

/* Structure entities built by world generation: gen.c's gw_spawn_entity_nbt (AnvilChunkLoader.readWorldEntity on a
 * save-file compound) and gw_spawn_structure_mob (construct + onInitialSpawn + persistence + profession). */
static Nbt *audit_entity_tag(const char *id, double x, double y, double z) {
    Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(tag, "id", id);
    Nbt *pos = nbt_new(TAG_LIST, "Pos");
    pos->list_type = TAG_DOUBLE;
    nbt_set_double(pos, TAG_DOUBLE, NULL, x);
    nbt_set_double(pos, TAG_DOUBLE, NULL, y);
    nbt_set_double(pos, TAG_DOUBLE, NULL, z);
    nbt_add(tag, pos);
    return tag;
}

static int audit_in_world(World *w, const Entity *e) {
    for (int i = 0; i < world_entity_count(w); i++) if (world_entity_at(w, i) == e) return 1;
    return 0;
}

/* Framework pieces fixed while merging the audits: MoverType.PISTON, EntityFallingBlock.onUpdate, EntityXPOrb RNG. */
static Entity *audit_find_item(World *w, int id) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && e->kind == ENT_ITEM && e->item.id == id) return e;
    }
    return NULL;
}

static void test_audit_framework(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    /* Entity.move(PISTON): x 0.3 then 0.3 in one tick -> the second is clamped to 0.51 - 0.3 = 0.21 (sum 0.51); a new
     * game tick resets pistonDeltas, so 0.3 moves the full 0.3 again. */
    Entity *cow = entity_create_by_name(w, "cow");
    entity_set_location_and_angles(cow, 4.5, 100.0, 20.5, 0.0f, 0.0f);
    world_add_entity(w, cow);
    double x0 = cow->posX;
    entity_move(cow, 2, 0.3, 0.0, 0.0);
    entity_move(cow, 2, 0.3, 0.0, 0.0);
    double first = cow->posX - x0;
    w->info.total_time++;
    double x1 = cow->posX;
    entity_move(cow, 2, 0.3, 0.0, 0.0);
    double second = cow->posX - x1;
    CHECK("MoverType.PISTON clamps the per-tick sum to 0.51 per axis", fabs(first - 0.51) < 1e-9 && fabs(second - 0.3) < 1e-9,
          "two pushes of 0.3 -> %.4f (want 0.51), next tick %.4f (want 0.3)", first, second);

    /* EntityFallingBlock: gravel landing in a torch's block cannot be placed (circuits are not replaceable), so it drops
     * as new ItemStack(block) - gravel (13), never flint from getItemDropped */
    /* (the first update removes the source block, and dies if it is not there - so place it first, as BlockFalling does) */
    world_set_state(w, 8, 100, 20, block_by_id(ID_TORCH)->default_state, 3);
    world_set_state(w, 8, 103, 20, block_by_id(ID_GRAVEL)->default_state, 2);
    entity_spawn_falling_block(w, 8.5, 103.0, 20.5, block_by_id(ID_GRAVEL)->default_state);
    for (int t = 0; t < 60; t++) tick_world(w, p);
    Entity *gravel = audit_find_item(w, ID_GRAVEL);
    CHECK("falling gravel onto a torch drops the gravel block itself", gravel && BS_ID(world_get_state(w, 8, 100, 20)) == ID_TORCH,
          "gravel item %d, block at torch %d", gravel != NULL, BS_ID(world_get_state(w, 8, 100, 20)));

    /* concrete powder landing in a water source: World.mayPlace (water is replaceable) + onEndFalling -> concrete */
    world_set_state(w, 12, 100, 20, block_by_id(ID_WATER)->default_state, 3);
    world_set_state(w, 12, 99, 20, g_stone, 3);
    world_set_state(w, 12, 104, 20, block_state_from_meta(ID_CONCRETE_POWDER, 14), 2);
    entity_spawn_falling_block(w, 12.5, 104.0, 20.5, block_state_from_meta(ID_CONCRETE_POWDER, 14));
    for (int t = 0; t < 60; t++) tick_world(w, p);
    BState got = world_get_state(w, 12, 100, 20);
    int meta = block_state_to_legacy(got, &(int){0});
    CHECK("falling concrete powder hardens in water (onEndFalling)", BS_ID(got) == ID_CONCRETE && meta == 14,
          "block %d meta %d (want %d meta 14)", BS_ID(got), meta, ID_CONCRETE);
    world_set_air(w, 12, 100, 20);

    /* EntityXPOrb(World, x, y, z, n) rolls yaw and motion with Math.random: the world Random is untouched */
    JRandom before = w->rand;
    Entity *orb = entity_spawn_xp_orb(w, 4.5, 101.0, 4.5, 3);
    CHECK("xp orb creation does not consume World.rand (Math.random, new Random())", orb && before.seed == w->rand.seed,
          "seed before %lld after %lld", (long long)before.seed, (long long)w->rand.seed);
    kill_all_non_players(w);
    audit_close(w, p);
}

static void test_audit_structmobs(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    /* entity_create_from_nbt: the four structure entities gen builds as compounds */
    static const char *const nbt_ids[] = {"minecraft:chest_minecart", "minecraft:item_frame", "minecraft:shulker", "minecraft:ender_crystal"};
    char bad[256] = "";
    int ok = 1;
    for (int i = 0; i < 4; i++) {
        Nbt *tag = audit_entity_tag(nbt_ids[i], 4.5 + 3 * i, 100.5, -8.5);
        if (i == 1) {   /* hanging entity: TileX/Y/Z + Facing, as the end-ship elytra frame */
            nbt_set_int(tag, TAG_INT, "TileX", 7); nbt_set_int(tag, TAG_INT, "TileY", 101); nbt_set_int(tag, TAG_INT, "TileZ", -9);
            nbt_set_int(tag, TAG_BYTE, "Facing", 3);
            world_set_state(w, 7, 101, -10, g_stone, 2);
        }
        if (i == 2) { nbt_set_int(tag, TAG_INT, "APX", 10); nbt_set_int(tag, TAG_INT, "APY", 100); nbt_set_int(tag, TAG_INT, "APZ", -9); nbt_set_int(tag, TAG_BYTE, "AttachFace", 0); }
        Entity *e = entity_create_from_nbt(w, tag, 1);
        nbt_free(tag);
        const char *want = nbt_ids[i] + 10;
        int good = e && entity_is_type(e, want) && audit_in_world(w, e) && !e->isDead;
        if (!good) { ok = 0; snprintf(bad + strlen(bad), sizeof bad - strlen(bad), " %s(%s)", want, e ? (e->isDead ? "dead" : "wrong/missing") : "NULL"); }
    }
    /* one world tick: the entities must survive their first update (surface checks, attachment) */
    tick_world(w, p);
    CHECK("entity_create_from_nbt: chest_minecart, item_frame, shulker, ender_crystal", ok, "%s", ok ? "all created" : bad);

    static const char *const mobs[] = {"villager", "zombie_villager", "witch", "elder_guardian", "evocation_illager", "vindication_illager"};
    ok = 1; bad[0] = 0;
    for (int i = 0; i < 6; i++) {
        Entity *e = entity_spawn_structure_mob(w, mobs[i], 4.5 + 3 * i, 100.0, 12.5, i < 2 ? 2 : -1);
        /* StructureVillagePieces.spawnVillagers: only the zombie villager gets enablePersistence(); plain villagers
         * never despawn anyway (EntityVillager.canDespawn false). Witch/guardian/illagers are made persistent. */
        int good = e && entity_is_type(e, mobs[i]) && audit_in_world(w, e) && e->lv && (i == 0 || e->lv->persistence_required);
        if (good && i == 0) good = entity_get_int(e, "villager.profession", -1) == 2;
        if (good && i == 1) good = entity_get_int(e, "zombie.villager_profession", -1) == 2;
        if (!good) { ok = 0; snprintf(bad + strlen(bad), sizeof bad - strlen(bad), " %s(%s)", mobs[i], e ? "props" : "NULL"); }
    }
    CHECK("entity_spawn_structure_mob: villager..vindication_illager, persistent, profession", ok, "%s", ok ? "all spawned" : bad);
    kill_all_non_players(w);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_hostileA: zombies, skeletons, creeper, spiders */
static int hA_items(World *w, int id, int meta) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead && e->item.id == id && (meta < 0 || e->item.damage == meta)) n += e->item.count;
    }
    return n;
}
static void hA_kill_items(World *w) {
    for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (e->kind == ENT_ITEM) e->isDead = 1; }
    world_remove_dead_entities(w);
}
static double hA_mod_sum(Entity *e, int attr, const char *name, int *count) {
    double s = 0.0; int n = 0;
    Attr *at = &e->lv->attr[attr];
    for (int i = 0; i < at->mod_count; i++) if (!strcmp(at->mods[i].name, name)) { s += at->mods[i].amount; n++; }
    if (count) *count = n;
    return s;
}
void entity_set_in_web(Entity *e);   /* entity.c (Entity.setInWeb) */
static AITask *hA_task_named(Entity *e, const char *name) {
    for (int i = 0; i < e->lv->task_count; i++) if (!strcmp(e->lv->tasks[i].cls->name, name)) return &e->lv->tasks[i];
    return NULL;
}

static void test_audit_hostileA(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;

    /* EntityGiantZombie: setSize(0.6f * 6, 1.8f * 6) from Entity's defaults; extends EntityMob -> UNDEFINED attribute */
    Entity *g = entity_create(w, entity_type_by_name("giant"));
    CHECK("giant size 3.6000001 x 10.799999, not undead", g && g->width == 0.6f * 6.0f && g->height == 1.8f * 6.0f &&
          entity_vt(g)->creature_attribute(g) == CREATURE_UNDEFINED, "%.9g x %.9g attr %d", g ? g->width : -1.0f,
          g ? g->height : -1.0f, g ? entity_vt(g)->creature_attribute(g) : -1);
    if (g) entity_free(g);

    /* EntityZombie.getEyeHeight child: (float)((double)1.74f - 0.81) */
    Entity *z = entity_summon(w, "zombie", 2.5, 100.0, 2.5);
    if (z) entity_set_int(z, "zombie.child", 1);
    float want_eye = (float)((double)1.74f - 0.81);
    CHECK("baby zombie eye height (float)(1.74f - 0.81)", z && entity_get_eye_height(z) == want_eye, "%.9g (want %.9g)",
          z ? entity_get_eye_height(z) : -1.0f, want_eye);

    /* charged-creeper skulls: stray has no onDeath override (no skull, charge kept); husk uses the charge but has no
     * skull; zombie 2, skeleton 0, wither skeleton 1; one skull per creeper (droppedSkulls < 1) */
    hA_kill_items(w);
    const char *victims[] = {"stray", "husk", "zombie", "skeleton", "wither_skeleton", "zombie"};
    int got[6], used[6];
    Entity *cr = NULL;
    for (int i = 0; i < 6; i++) {
        if (i != 1 && i != 5) { cr = entity_summon(w, "creeper", 0.5 + i, 100.0, -10.5); if (cr) entity_set_int(cr, "creeper.powered", 1); }
        Entity *v = entity_summon(w, victims[i], 0.5 + i, 100.0, -6.5);
        if (!cr || !v) { got[i] = used[i] = -1; continue; }
        DamageSource ds = ds_mob(cr);
        int before = hA_items(w, 397, -1);
        entity_vt(v)->on_death(v, &ds);
        got[i] = hA_items(w, 397, -1) - before;
        used[i] = !entity_get_int(cr, "creeper.skull_drop_ok", 1);
    }
    CHECK("charged creeper skulls (stray none, husk eats charge, zombie/skel/wither)",
          got[0] == 0 && !used[0] && got[1] == 0 && used[1] && got[2] == 1 && hA_items(w, 397, 2) == 1 && got[3] == 1 &&
          hA_items(w, 397, 0) == 1 && got[4] == 1 && hA_items(w, 397, 1) == 1 && got[5] == 0,
          "stray %d/%d husk %d/%d zombie %d skel %d wither %d second %d", got[0], used[0], got[1], used[1], got[2], got[3], got[4], got[5]);

    /* EntityCreeper.onDeath: record only for `instanceof EntitySkeleton` (not strays); id 2256 + nextInt(12) */
    hA_kill_items(w);
    Entity *c1 = entity_summon(w, "creeper", 8.5, 100.0, -10.5), *c2 = entity_summon(w, "creeper", 9.5, 100.0, -10.5);
    Entity *st = entity_summon(w, "stray", 8.5, 100.0, -14.5), *sk = entity_summon(w, "skeleton", 9.5, 100.0, -14.5);
    int rec_stray = -1, rec_skel = -1;
    if (c1 && c2 && st && sk) {
        DamageSource d1 = ds_mob(st), d2 = ds_mob(sk);
        entity_vt(c1)->on_death(c1, &d1);
        rec_stray = 0; for (int id = 2256; id <= 2267; id++) rec_stray += hA_items(w, id, -1);
        entity_vt(c2)->on_death(c2, &d2);
        rec_skel = -rec_stray; for (int id = 2256; id <= 2267; id++) rec_skel += hA_items(w, id, -1);
    }
    CHECK("creeper music disc: skeleton yes, stray no", rec_stray == 0 && rec_skel == 1, "stray %d skeleton %d", rec_stray, rec_skel);

    /* EntityZombieVillager: golden apple + weakness on hard -> converting 3600..6000 ticks, Strength amplifier
     * Math.min(3 - 1, 0) = 0, weakness removed, apple used */
    w->info.difficulty = 3;
    Entity *zv = entity_summon(w, "zombie_villager", 20.5, 100.0, 4.5);
    int cured = 0, ct = -1, amp = -2, weak = -2, apples = -1;
    if (zv) {
        entity_add_potion(zv, EFF_WEAKNESS, 600, 0, 0, 1);
        living_set_slot(pe, EQ_MAINHAND, stack_make(322, 2, 0));
        cured = entity_vt(zv)->process_interact(zv, pe, 0);
        ct = entity_get_int(zv, "zombie.conversion_time", -1);
        amp = entity_potion_amplifier(zv, EFF_STRENGTH);
        weak = entity_potion_amplifier(zv, EFF_WEAKNESS);
        apples = living_slot(pe, EQ_MAINHAND)->count;
    }
    CHECK("zombie villager cure (hard: Strength I, 3600..6000)", cured && entity_get_int(zv, "zombie.converting", 0) &&
          ct >= 3600 && ct <= 6000 && amp == 0 && weak == -1 && apples == 1,
          "ok %d time %d strength amp %d (want 0) weakness %d apples %d", cured, ct, amp, weak, apples);

    /* finishConversion from NBT {ConversionTime:1, Profession:8}: getProfession = 8 % 6 = 2; one tick converts; the
     * villager gets populateBuyingList once (CareerLevel 1) and no copied equipment */
    Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(tag, TAG_INT, "ConversionTime", 1);
    nbt_set_int(tag, TAG_INT, "Profession", 8);
    Entity *zv2 = entity_summon_nbt(w, "zombie_villager", 26.5, 100.0, 4.5, tag);
    nbt_free(tag);
    int prof_nbt = -1, conv_nbt = -99;
    if (zv2) {
        Nbt *out = entity_to_nbt(zv2, NULL);
        if (out) { prof_nbt = (int)nbt_int(out, "Profession", -1); conv_nbt = (int)nbt_int(out, "ConversionTime", -99); nbt_free(out); }
        living_set_slot(zv2, EQ_HEAD, stack_make(298, 1, 0));
    }
    int villagers_before = count_type_live(w, "villager");
    if (zv2) entity_vt(zv2)->tick(zv2);
    Entity *nv = NULL;
    for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (!e->isDead && entity_is_type(e, "villager")) nv = e; }
    int career_level = -1, vprof = -1, head = -1;
    if (nv) {
        Nbt *out = entity_to_nbt(nv, NULL);
        if (out) { career_level = (int)nbt_int(out, "CareerLevel", -1); nbt_free(out); }
        vprof = entity_get_int(nv, "villager.profession", -1);
        head = living_slot(nv, EQ_HEAD)->id;
    }
    CHECK("zombie villager finishConversion (profession %6, one career level)", zv2 && prof_nbt == 2 && conv_nbt == 1 &&
          zv2->isDead && count_type_live(w, "villager") == villagers_before + 1 && vprof == 2 && career_level == 1 && head == 0,
          "nbt prof %d conv %d, dead %d, villager prof %d careerLevel %d head %d", prof_nbt, conv_nbt, zv2 ? zv2->isDead : -1,
          vprof, career_level, head);

    /* EntityZombie.onKillEntity is inherited by pigmen: on hard every killed villager becomes a zombie villager */
    Entity *pg = entity_summon(w, "zombie_pigman", 30.5, 100.0, 20.5);
    Entity *vv = entity_summon(w, "villager", 31.5, 100.0, 22.5);
    int zvs = count_type_live(w, "zombie_villager");
    if (pg && vv) entity_vt(pg)->on_kill_entity(pg, vv);
    CHECK("pigman converts a killed villager (hard)", vv && vv->isDead && count_type_live(w, "zombie_villager") == zvs + 1,
          "villager dead %d, zombie villagers %d -> %d", vv ? vv->isDead : -1, zvs, count_type_live(w, "zombie_villager"));
    w->info.difficulty = 2;

    /* EntityPigZombie.becomeAngryAt: anger 400 + nextInt(400), HurtBy recorded; AIHurtByAggressor makes the pigman nearby
     * angry as well (setEntityAttackTarget -> becomeAngryAt) */
    Entity *pb = entity_summon(w, "zombie_pigman", 34.5, 100.0, 20.5);
    int anger_a = -1, anger_b = -1;
    char hurt_by[64] = "", want_uuid[40] = "?";
    if (pg && pb) {
        DamageSource ds = ds_player(pe);
        pg->hurtResistantTime = 0;
        pg->ticksExisted = 5;   /* revengeTimer must differ from the task's revengeTimerOld 0 */
        entity_attack_from(pg, &ds, 1.0f);
        anger_a = entity_get_int(pg, "pigman.anger", -1);
        Nbt *out = entity_to_nbt(pg, NULL);
        if (out) { snprintf(hurt_by, sizeof hurt_by, "%s", nbt_string(out, "HurtBy", "")); nbt_free(out); }
        uuid_format(pe->uuid_most, pe->uuid_least, want_uuid);
        for (int i = 0; i < 6; i++) tick_world(w, p);
        anger_b = entity_get_int(pb, "pigman.anger", -1);
    }
    CHECK("pigman anger + HurtBy + AIHurtByAggressor alert", anger_a >= 400 && anger_a < 800 && !strcmp(hurt_by, want_uuid) &&
          anger_b > 380 && pb && living_attack_target(pb) == pe, "anger %d, HurtBy '%s' (want '%s'), helper anger %d target %d", anger_a,
          hurt_by, want_uuid, anger_b, pb ? living_attack_target(pb) == pe : -1);
    kill_all_non_players(w);
    reset_player(p, 24.5, 100.0, 8.5);

    /* wither skeleton onInitialSpawn: stone sword only (no armor roll, no enchantments), attack 4.0; can take Wither
     * (no isPotionApplicable override in 1.12). Skeleton with a sword -> the melee combat task at priority 4. */
    w->info.difficulty = 3;
    int ws_ok = 1;
    Entity *ws = NULL;
    for (int i = 0; i < 12 && ws_ok; i++) {
        ws = entity_summon(w, "wither_skeleton", -10.5 + i, 100.0, 25.5);
        if (!ws) { ws_ok = 0; break; }
        const ItemStack *mh = living_slot(ws, EQ_MAINHAND);
        for (int s = EQ_FEET; s <= EQ_HEAD; s++) if (!stack_empty(living_slot(ws, s)) && !(s == EQ_HEAD && living_slot(ws, s)->id == 86)) ws_ok = 0;
        if (mh->id != 272 || mh->tag || living_attr_base(ws, ATTR_ATTACK_DAMAGE) != 4.0) ws_ok = 0;
    }
    if (ws) entity_add_potion(ws, EFF_WITHER, 100, 0, 0, 1);
    CHECK("wither skeleton spawn gear + Wither applicable", ws_ok && ws && entity_potion_amplifier(ws, EFF_WITHER) == 0,
          "gear ok %d wither amp %d", ws_ok, ws ? entity_potion_amplifier(ws, EFF_WITHER) : -2);
    w->info.difficulty = 2;
    Entity *sk2 = entity_summon(w, "skeleton", 4.5, 100.0, 25.5);
    int bow_task = sk2 && ai_find(sk2, &AI_ATTACK_RANGED_BOW, 0) != NULL;
    AITask *mt = NULL;
    if (sk2) {
        living_set_slot(sk2, EQ_MAINHAND, stack_make(267, 1, 0));
        Nbt *empty = nbt_new(TAG_COMPOUND, NULL);
        entity_vt(sk2)->read_nbt(sk2, empty);   /* readEntityFromNBT -> setCombatTask */
        nbt_free(empty);
        mt = hA_task_named(sk2, "SkeletonAttackMelee");
    }
    CHECK("skeleton setCombatTask bow -> melee (priority 4, speed 1.2)", bow_task && mt && mt->priority == 4 && mt->speed == 1.2 &&
          !ai_find(sk2, &AI_ATTACK_RANGED_BOW, 0), "bow %d melee %d pri %d", bow_task, mt != NULL, mt ? mt->priority : -1);

    /* EntityCaveSpider.onInitialSpawn skips super: no follow-range "Random spawn bonus"; the spider gets one */
    Entity *cs = entity_summon(w, "cave_spider", 10.5, 100.0, 25.5), *sp = entity_summon(w, "spider", 14.5, 100.0, 25.5);
    int ncs = -1, nsp = -1;
    if (cs) hA_mod_sum(cs, ATTR_FOLLOW_RANGE, "Random spawn bonus", &ncs);
    if (sp) hA_mod_sum(sp, ATTR_FOLLOW_RANGE, "Random spawn bonus", &nsp);
    CHECK("cave spider onInitialSpawn does nothing", ncs == 0 && nsp == 1, "cave spider %d spider %d modifiers", ncs, nsp);

    /* EntitySpider.isOnLadder = isBesideClimbableBlock only; setInWeb is empty */
    int ladder_off = -1, ladder_on = -1, web = -1;
    if (sp) {
        world_set_state(w, 14, 100, 25, block_by_name("ladder")->default_state, 2);
        entity_set_position(sp, 14.5, 100.0, 25.5);
        entity_set_int(sp, "spider.climbing", 0);
        ladder_off = entity_is_on_ladder(sp);
        entity_set_int(sp, "spider.climbing", 1);
        ladder_on = entity_is_on_ladder(sp);
        world_set_air(w, 14, 100, 25);
        sp->isInWeb = 0;
        entity_set_in_web(sp);
        web = sp->isInWeb;
    }
    CHECK("spider ladder = climbing flag, cobweb ignored", ladder_off == 0 && ladder_on == 1 && web == 0, "ladder %d/%d web %d",
          ladder_off, ladder_on, web);

    /* EntityCreeper.readEntityFromNBT: hasKey("Fuse", 99) accepts any numeric tag, getShort converts */
    Nbt *ctag = nbt_new(TAG_COMPOUND, NULL);
    Nbt *fz = nbt_new(TAG_FLOAT, "Fuse"); fz->v.d = 40.0; nbt_add(ctag, fz);
    Entity *cf = entity_summon_nbt(w, "creeper", 18.5, 100.0, 25.5, ctag);
    nbt_free(ctag);
    CHECK("creeper float Fuse tag", cf && entity_get_int(cf, "creeper.fuse", -1) == 40, "fuse %d", cf ? entity_get_int(cf, "creeper.fuse", -1) : -1);
    kill_all_non_players(w);

    /* EntityZombie.attackEntityFrom reinforcements (hard, night, doMobSpawning): always plain zombies, even for a husk
     * caller; each spawn adds a -0.05f caller charge (value = min(1, base) + n * (double)-0.05f) */
    w->info.difficulty = 3;
    set_rule(w, "doMobSpawning", "true");
    w->info.world_time = 18000;
    world_calculate_skylight_subtracted(w, 1.0f);
    reset_player(p, 45.5, 100.0, 30.5);
    Entity *hk = entity_summon(w, "husk", 16.5, 100.0, 8.5);
    int spawned = 0, husks_before = count_type_live(w, "husk"), zombies_before = count_type_live(w, "zombie");
    if (hk) {
        living_set_base(hk, ATTR_SPAWN_REINFORCEMENTS, 1.0);
        for (int i = 0; i < 40; i++) {
            DamageSource ds = ds_player(pe);
            hk->hurtResistantTime = 0;
            hk->health = 20.0f;
            entity_attack_from(hk, &ds, 0.5f);
        }
        spawned = count_type_live(w, "zombie") - zombies_before;
    }
    int ncharge = 0;
    double charge = hk ? hA_mod_sum(hk, ATTR_SPAWN_REINFORCEMENTS, "Zombie reinforcement caller charge", &ncharge) : 0.0;
    CHECK("zombie reinforcements: plain zombies, one -0.05f charge each", hk && spawned > 0 && count_type_live(w, "husk") == husks_before &&
          fabs(charge - spawned * (double)-0.05f) < 1e-9 && ncharge == spawned,
          "spawned %d, husks %d->%d, charge %.12f (want %.12f) in %d modifiers", spawned, husks_before, count_type_live(w, "husk"),
          charge, spawned * (double)-0.05f, ncharge);
    set_rule(w, "doMobSpawning", "false");
    w->info.world_time = 6000;
    world_calculate_skylight_subtracted(w, 1.0f);
    w->info.difficulty = 2;
    kill_all_non_players(w);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_hostileB: enderman, silverfish/endermite,
 * witch, blaze, ghast, slime/magma cube (src/mobs_hostile.c) */
Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);   /* projectiles.c */

static int hb_task_pri(Entity *e, int target, const char *cls) {
    Living *lv = e->lv;
    AITask *l = target ? lv->ttasks : lv->tasks;
    int n = target ? lv->ttask_count : lv->task_count;
    for (int i = 0; i < n; i++) if (!strcmp(l[i].cls->name, cls)) return l[i].priority;
    return -1;
}
static AITask *hb_task(Entity *e, int target, const char *cls) {
    Living *lv = e->lv;
    AITask *l = target ? lv->ttasks : lv->tasks;
    int n = target ? lv->ttask_count : lv->task_count;
    for (int i = 0; i < n; i++) if (!strcmp(l[i].cls->name, cls)) return &l[i];
    return NULL;
}
static Entity *hb_mob(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, 0.0f, 0.0f);
    world_add_entity(w, e);
    return e;
}
static ItemStack hb_potion(int id, const char *type) {
    ItemStack s = stack_make(id, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(s.tag, "Potion", type);
    return s;
}
/* first item entity in the world (the drop under test), its id/damage; the item is then removed */
static int hb_take_item(World *w, int *id, int *dmg) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead) { *id = e->item.id; *dmg = e->item.damage; e->isDead = 1; world_remove_dead_entities(w); return 1; }
    }
    return 0;
}
/* player rotation that looks from its eyes at the enderman's eyes (vanilla yaw: look = (-sin yaw, ., cos yaw)) */
static void hb_look_at(Player *p, Entity *t) {
    double dx = t->posX - p->e.posX, dz = t->posZ - p->e.posZ;
    double dy = t->bb.minY + (double)entity_get_eye_height(t) - (p->e.posY + (double)entity_get_eye_height(&p->e));
    p->e.rotationYaw = p->e.rotationYawHead = (float)(atan2(-dx, dz) * 180.0 / 3.141592653589793);
    p->e.rotationPitch = (float)(-atan2(dy, sqrt(dx * dx + dz * dz)) * 180.0 / 3.141592653589793);
    p->e.prevRotationYaw = p->e.rotationYaw; p->e.prevRotationPitch = p->e.rotationPitch;
}

static void test_audit_hostileB(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    char buf[256];

    /* ---- EntityEnderman.initEntityAI: tasks 0 swim, 2 melee, 7 wander(avoid water), 8 watch, 8 look idle, 10 place,
     * 11 take; targets 1 AIFindPlayer, 2 HurtByTarget, 3 NearestAttackableTarget(endermite, chance 10, checkSight) */
    Entity *en = hb_mob(w, "enderman", 0.5, 100.0, -12.5);
    if (!en) { CHECK("audit_hostileB: create enderman", 0, "missing"); audit_close(w, p); return; }
    AITask *nt = hb_task(en, 1, "NearestAttackableTarget");
    {   /* EntityAIWanderAvoidWater(this, 1.0, 0.0F): f1 < 0 encodes the explicit 0.0f probability (entity_ai.c) */
        Entity *bw = entity_create(w, entity_type_by_name("blaze"));
        AITask *ew = hb_task(en, 0, "Wander"), *bwt = bw ? hb_task(bw, 0, "Wander") : NULL;
        CHECK("EntityEnderman / EntityBlaze wander probability 0.0f", ew && ew->b1 && ew->f1 < 0.0f && bwt && bwt->b1 && bwt->f1 < 0.0f &&
              bwt->priority == 7, "enderman f1 %.1f, blaze f1 %.1f", ew ? ew->f1 : 99.0f, bwt ? bwt->f1 : 99.0f);
    }
    CHECK("EntityEnderman task / target priorities",
          hb_task_pri(en, 0, "Swimming") == 0 && hb_task_pri(en, 0, "AttackMelee") == 2 && hb_task_pri(en, 0, "Wander") == 7 &&
          hb_task_pri(en, 0, "EndermanPlace") == 10 && hb_task_pri(en, 0, "EndermanTake") == 11 &&
          hb_task_pri(en, 1, "EndermanFindPlayer") == 1 && hb_task_pri(en, 1, "HurtByTarget") == 2 && nt && nt->priority == 3 &&
          nt->b1 == 1 && nt->i1 == 10,
          "findPlayer %d hurtBy %d endermite %d (sight %d chance %d)", hb_task_pri(en, 1, "EndermanFindPlayer"),
          hb_task_pri(en, 1, "HurtByTarget"), nt ? nt->priority : -1, nt ? nt->b1 : -1, nt ? nt->i1 : -1);

    /* ---- dropEquipment: Item.getItemFromBlock + (getHasSubtypes ? meta : 0): podzol (3:2) keeps meta 2 (dirt has
     * subtypes; damageDropped would give 0), pumpkin (86:1, facing) drops meta 0 (no subtypes) */
    {
        int id1 = -1, d1 = -1, id2 = -1, d2 = -1;
        const EntityVT *vt = entity_vt(en);
        for (int i = 0; i < world_entity_count(w); i++) if (world_entity_at(w, i)->kind == ENT_ITEM) world_entity_at(w, i)->isDead = 1;
        world_remove_dead_entities(w);   /* drops left by the platform building (seeds) */
        entity_set_int(en, "enderman.carried_state", (3 << 4) | 2);
        vt->drop_equipment(en, 0, 0);
        int got1 = hb_take_item(w, &id1, &d1);
        entity_set_int(en, "enderman.carried_state", (86 << 4) | 1);
        vt->drop_equipment(en, 0, 0);
        int got2 = hb_take_item(w, &id2, &d2);
        entity_set_int(en, "enderman.carried_state", 0);
        CHECK("EntityEnderman.dropEquipment carried block meta rule", got1 && id1 == 3 && d1 == 2 && got2 && id2 == 86 && d2 == 0,
              "podzol -> %d:%d, pumpkin -> %d:%d (want 3:2, 86:0)", id1, d1, id2, d2);
    }

    /* ---- attackEntityFrom: every EntityDamageSourceIndirect (here indirectMagic, i.e. splash harming) teleports and
     * deals no damage */
    {
        double ox = en->posX, oz = en->posZ;
        DamageSource s = ds_indirect_magic(NULL, &p->e);
        int r = entity_attack_from(en, &s, 6.0f);
        CHECK("EntityEnderman indirect damage -> teleport, no damage", r == 1 && en->health == 40.0f && (en->posX != ox || en->posZ != oz),
              "ret %d health %.1f moved %.1f,%.1f -> %.1f,%.1f", r, en->health, ox, oz, en->posX, en->posZ);
    }
    en->isDead = 1; world_remove_dead_entities(w);

    /* ---- AIFindPlayer stare: the player (24.5,100,8.5) looks at the eyes of an enderman 6 blocks south
     * (dot > 1 - 0.025/6); after aggroTime 5 the enderman screams, targets the player and gets the 0.15f speed boost
     * (0.3f + 0.15f = 0.45000001788 as doubles). With a pumpkin on the head it never aggroes. */
    for (int pumpkin = 0; pumpkin < 2; pumpkin++) {
        reset_player(p, 24.5, 100.0, 8.5);
        if (pumpkin) living_set_slot(&p->e, EQ_HEAD, stack_make(86, 1, 0));
        Entity *st = hb_mob(w, "enderman", 24.5, 100.0, 14.5);
        int t = 0, scream = 0;
        for (t = 0; t < 60 && !scream; t++) {
            hb_look_at(p, st);
            tick_world(w, p);
            scream = entity_get_int(st, "enderman.screaming", 0);
        }
        double spd = entity_attribute(st, ATTR_MOVEMENT_SPEED);
        if (!pumpkin)
            CHECK("EntityEnderman.AIFindPlayer stare -> scream, target, speed boost",
                  scream && living_attack_target(st) == &p->e && fabs(spd - ((double)0.3f + (double)0.15f)) < 1e-12,
                  "scream %d after %d ticks, target %s, speed %.11f", scream, t, living_attack_target(st) == &p->e ? "player" : "other", spd);
        else
            CHECK("EntityEnderman.shouldAttackPlayer: pumpkin head blocks the stare", !scream && living_attack_target(st) == NULL,
                  "scream %d target %p", scream, (void *)living_attack_target(st));
        st->isDead = 1; world_remove_dead_entities(w);
    }
    living_set_slot(&p->e, EQ_HEAD, (ItemStack){0});
    reset_player(p, 24.5, 100.0, 8.5);

    /* ---- EntityWitch.applyPotionDamageCalculations: magic x0.15 after armor, own potions 0; hurt resistance still
     * compares with the full 6 (a 3-damage hit inside the 10-tick window is ignored) */
    {
        Entity *wi = hb_mob(w, "witch", 0.5, 100.0, -12.5);
        DamageSource s = ds_indirect_magic(NULL, NULL);
        entity_attack_from(wi, &s, 6.0f);
        float want = 26.0f - (float)((double)6.0f * 0.15);   /* 26 - 0.9 = 25.1 */
        float h1 = wi->health;
        DamageSource m = ds_player(&p->e);
        entity_attack_from(wi, &m, 3.0f);
        CHECK("EntityWitch magic x0.15, lastDamage keeps the raw 6", h1 == want && wi->health == h1,
              "after magic 6: %.4f (want %.4f), after 3 melee: %.4f", h1, want, wi->health);
        Entity *wo = hb_mob(w, "witch", 3.5, 100.0, -12.5);
        DamageSource own = ds_indirect_magic(NULL, wo);
        entity_attack_from(wo, &own, 6.0f);
        CHECK("EntityWitch own potion deals 0", wo->health == 26.0f, "health %.2f", wo->health);
        wi->isDead = 1; wo->isDead = 1; world_remove_dead_entities(w);
    }
    /* ---- EntityWitch.onLivingUpdate: when potionUseTimer runs out the potion's effects are applied (fire resistance
     * 3600 ticks) and the hand is emptied; instant healing (4 << 0 = 4) is applied through the effect map one tick later */
    {
        Entity *wf = hb_mob(w, "witch", 0.5, 100.0, -12.5), *wh = hb_mob(w, "witch", 4.5, 100.0, -12.5);
        living_set_slot(wf, EQ_MAINHAND, hb_potion(373, "minecraft:fire_resistance"));
        entity_set_int(wf, "witch.drinking", 1);
        living_set_slot(wh, EQ_MAINHAND, hb_potion(373, "minecraft:healing"));
        entity_set_int(wh, "witch.drinking", 1);
        wh->health = 20.0f;
        tick_world(w, p);
        float h1 = wh->health;
        tick_world(w, p);
        CHECK("EntityWitch drinks: effects applied, hand emptied",
              entity_potion_amplifier(wf, EFF_FIRE_RESISTANCE) == 0 && stack_empty(living_slot(wf, EQ_MAINHAND)) && wh->health == 24.0f,
              "fire res amp %d, hand %d, healing: %.1f -> %.1f (want 24)", entity_potion_amplifier(wf, EFF_FIRE_RESISTANCE),
              living_slot(wf, EQ_MAINHAND)->id, h1, wh->health);
        wf->isDead = 1; wh->isDead = 1; world_remove_dead_entities(w);
    }

    /* ---- blaze: getBrightness 1.0, isBurning == isCharged; getCanSpawnHere needs 0.5 - brightness(light 15 = 1.0) >= 0 */
    /* an open-sky platform column with light 15 at y 100, more than 6 blocks from the player (flat_test has roofs) */
    int skx = 0, skz = 0, have_sky = 0;
    for (int x = -14; x < 46 && !have_sky; x++)
        for (int z = -14; z < 30 && !have_sky; z++)
            if (world_can_see_sky(w, x, 100, z) && world_get_light(w, x, 100, z, 1) == 15 && world_can_see_sky(w, x + 4, 100, z) &&
                world_get_light(w, x + 4, 100, z, 1) == 15 && (x - 24) * (x - 24) + (z - 8) * (z - 8) > 100) { skx = x; skz = z; have_sky = 1; }
    CHECK("audit_hostileB: open-sky light-15 test column found", have_sky, "(%d, 100, %d)", skx, skz);
    {
        Entity *bz = hb_mob(w, "blaze", skx + 0.5, 100.0, skz + 0.5);
        int b0 = entity_is_burning(bz);
        entity_set_int(bz, "blaze.on_fire", 1);
        int b1 = entity_is_burning(bz);
        entity_set_int(bz, "blaze.on_fire", 0);
        int sp = entity_vt(bz)->can_spawn_here(bz);
        CHECK("EntityBlaze brightness 1, isBurning = charged, no spawn in daylight",
              entity_brightness(bz) == 1.0f && !b0 && b1 && !sp, "brightness %.2f burning %d/%d spawn %d", entity_brightness(bz), b0, b1, sp);
        bz->isDead = 1; world_remove_dead_entities(w);
    }
    /* ---- silverfish getBlockPathWeight 10 on stone (spawns in daylight), endermite uses EntityMob 0.5 - 1.0 < 0 */
    {
        Entity *sf = hb_mob(w, "silverfish", skx + 0.5, 100.0, skz + 0.5), *em = hb_mob(w, "endermite", skx + 4.5, 100.0, skz + 0.5);
        int a = entity_vt(sf)->can_spawn_here(sf), b = entity_vt(em)->can_spawn_here(em);
        float pw = entity_vt(sf)->block_path_weight(sf, skx, 100, skz);
        CHECK("EntitySilverfish path weight 10 on stone; spawn checks ignore light level", pw == 10.0f && a && !b,
              "weight %.1f silverfish %d endermite %d", pw, a, b);
        AITask *h = hb_task(sf, 0, "SilverfishHide");
        CHECK("EntitySilverfish.AIHideInStone is EntityAIWander(1.0, 10) priority 5", h && h->priority == 5 && h->i1 == 10 && h->speed == 1.0,
              "pri %d chance %d speed %.1f", h ? h->priority : -1, h ? h->i1 : -1, h ? h->speed : -1.0);
        sf->isDead = 1; em->isDead = 1; world_remove_dead_entities(w);
    }

    /* ---- ghast: a player's large fireball deals 1000 (always true), a small fireball the plain amount (10 - 5) */
    {
        Entity *g1 = hb_mob(w, "ghast", 0.5, 110.0, -12.5), *g2 = hb_mob(w, "ghast", 10.5, 110.0, -12.5);
        Entity *lf = fireball_create(w, "fireball", &p->e, 0.0, 0.0, 1.0), *sf = fireball_create(w, "small_fireball", &p->e, 0.0, 0.0, 1.0);
        DamageSource s1 = ds_fireball(lf, &p->e), s2 = ds_fireball(sf, &p->e);
        int r1 = entity_attack_from(g1, &s1, 6.0f);
        entity_attack_from(g2, &s2, 5.0f);
        CHECK("EntityGhast.attackEntityFrom large fireball x1000, small fireball plain", r1 == 1 && g1->health <= 0.0f && g2->health == 5.0f,
              "ret %d health %.1f / %.1f", r1, g1->health, g2->health);
        /* IMob but not EntityMob: no attackDamage attribute; ghast HOSTILE (override), slime / magma NEUTRAL */
        Entity *sl = hb_mob(w, "slime", 0.5, 100.0, -6.5), *mc = hb_mob(w, "magma_cube", 4.5, 100.0, -6.5);
        CHECK("slime/magma/ghast: no attackDamage attr, sound categories",
              !g2->lv->attr[ATTR_ATTACK_DAMAGE].registered && !sl->lv->attr[ATTR_ATTACK_DAMAGE].registered &&
              living_sound_category(g2) == SC_HOSTILE && living_sound_category(sl) == SC_NEUTRAL && living_sound_category(mc) == SC_NEUTRAL,
              "attr ghast %d slime %d, category ghast %d slime %d magma %d", g2->lv->attr[ATTR_ATTACK_DAMAGE].registered,
              sl->lv->attr[ATTR_ATTACK_DAMAGE].registered, living_sound_category(g2), living_sound_category(sl), living_sound_category(mc));
        /* magma cube loot: small -> empty; setSlimeSize armor = 3 * size */
        entity_set_int(mc, "slime.size", 2);
        CHECK("EntityMagmaCube loot table and armor", !strcmp(entity_vt(mc)->loot_table(mc), "minecraft:entities/magma_cube") &&
              entity_attribute(mc, ATTR_ARMOR) == 6.0, "size 2: %s armor %.1f", entity_vt(mc)->loot_table(mc), entity_attribute(mc, ATTR_ARMOR));
        g1->isDead = 1; g2->isDead = 1; sl->isDead = 1; mc->isDead = 1; world_remove_dead_entities(w);
        kill_all_non_players(w);
    }

    /* ---- EntitySlime.onInitialSpawn: size roll nextInt(3), (i < 2: nextFloat < 0.5 * clamped) BEFORE super.onInitialSpawn */
    {
        int ok = 1;
        buf[0] = 0;
        for (int k = 0; k < 8; k++) {
            Entity *s = entity_create(w, entity_type_by_name("slime"));
            jr_seed(&s->rand, 12345 + 7919 * k);
            JRandom r = s->rand;
            entity_vt(s)->on_initial_spawn(s, 0.0f);
            int i = jr_next_int_n(&r, 3);
            if (i < 2) (void)jr_next_float(&r);   /* < 0.5 * 0 is never true */
            int got = entity_get_int(s, "slime.size", 0);
            if (got != 1 << i) { ok = 0; snprintf(buf + strlen(buf), sizeof buf - strlen(buf), " k%d:%d/%d", k, got, 1 << i); }
            world_add_entity(w, s);
            s->isDead = 1;
        }
        world_remove_dead_entities(w);
        CHECK("EntitySlime.onInitialSpawn size roll first", ok, "%s", ok ? "8 seeds match" : buf);
    }
    /* ---- EntitySlime.setDead split: 2 + nextInt(3) children of size n/2 at +-n/4 * 0.5, name copied, visibility not */
    {
        Entity *big = hb_mob(w, "slime", 0.5, 100.0, -12.5);
        entity_set_int(big, "slime.size", 4);
        free(big->custom_name); big->custom_name = xstrdup("Bob"); big->custom_name_visible = 1;
        big->health = 0.0f;
        entity_vt(big)->set_dead(big);
        int n = 0, good = 1;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *c = world_entity_at(w, i);
            if (c == big || !entity_is_type(c, "slime") || c->isDead) continue;
            n++;
            double ox = c->posX - 0.5, oz = c->posZ + 12.5;
            if (entity_get_int(c, "slime.size", 0) != 2 || !c->custom_name || strcmp(c->custom_name, "Bob") || c->custom_name_visible ||
                fabs(fabs(ox) - 0.5) > 1e-6 || fabs(fabs(oz) - 0.5) > 1e-6 || c->health != 4.0f) good = 0;
        }
        CHECK("EntitySlime.setDead split (2..4 x size 2, name, offsets +-0.5, full health)", good && n >= 2 && n <= 4, "%d children, props %s", n, good ? "ok" : "BAD");
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_proj: projectiles.c + leash.c */
float fishing_hook_liquid_height(World *w, int x, int y, int z);   /* projectiles.c */
float leash_distance(const Entity *e, const Entity *h);            /* leash.c */
Vec3d leash_follow_offset(const Entity *e, const Entity *h, float f);

static void test_audit_proj(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;

    /* IProjectile.shoot: v = (v / |v|) + gaussian * (double)0.0075f * inaccuracy per axis (x, y, z order), times
     * velocity. (0, 0, 2), velocity 1.5, inaccuracy 1: x = g1 * 0.007499999832361937 * 1.5, z = (1 + g3 * ...) * 1.5 */
    {
        Entity *a = arrow_create(w, NULL, 0);
        jr_seed(&a->rand, 42);
        JRandom r; jr_seed(&r, 42);
        double g1 = jr_next_gaussian(&r), g2 = jr_next_gaussian(&r), g3 = jr_next_gaussian(&r);
        projectile_shoot(a, 0.0, 0.0, 2.0, 1.5f, 1.0f);
        double ex = (0.0 + g1 * 0.007499999832361937) * 1.5, ey = (0.0 + g2 * 0.007499999832361937) * 1.5;
        double ez = (1.0 + g3 * 0.007499999832361937) * 1.5;
        CHECK("proj: IProjectile.shoot gaussian spread", a->motionX == ex && a->motionY == ey && a->motionZ == ez,
              "motion %.9f %.9f %.9f expected %.9f %.9f %.9f", a->motionX, a->motionY, a->motionZ, ex, ey, ez);
        entity_free(a);
    }

    /* EntityArrow.onHit entity: damage = ceil(|motion| * damage) = ceil(3 * 2.0) = 6 on a pig (10 hp, no armour) */
    {
        Entity *pig = entity_summon(w, "pig", 20.5, 100.0, 8.5);
        Entity *a = arrow_create(w, NULL, 0);
        entity_set_position(a, 17.5, 100.5, 8.5);
        a->motionX = 3.0; a->motionY = 0.0; a->motionZ = 0.0;
        world_add_entity(w, a);
        tick_world(w, p);
        int a_dead = dead_or_gone(w, a);
        CHECK("proj: arrow damage ceil(3 * 2.0) = 6", pig && fabsf(pig->health - 4.0f) < 1e-4f && a_dead,
              "pig health %.2f (expected 4), arrow dead %d", pig ? pig->health : -1.0f, a_dead);
        CHECK("proj: arrow count in entity", pig && pig->lv && pig->lv->arrow_count == 1, "count %d", pig && pig->lv ? pig->lv->arrow_count : -1);
        kill_all_non_players(w);
    }

    /* onHit block then the same tick's move: motion = (float)(hit - pos) = (0, 0, 1.5), pos -= dir * 0.05, pos += motion
     * -> z = 12 - 0.05 = 11.95; then motion *= 0.99 -> 1.485, in ground */
    {
        world_set_state(w, 20, 101, 12, g_stone, 2);
        Entity *a = arrow_create(w, NULL, 0);
        entity_set_position(a, 20.5, 101.5, 10.5);
        a->motionX = 0.0; a->motionY = 0.0; a->motionZ = 3.0;
        a->no_gravity = 1;
        world_add_entity(w, a);
        tick_world(w, p);
        CHECK("proj: arrow stops 0.05 short of the block face", fabs(a->posZ - 11.95) < 1e-6 && entity_get_int(a, "arrow.in_ground", 0) == 1 &&
              fabs(a->motionZ - 1.5 * (double)0.99f) < 1e-9, "z %.6f in_ground %d motionZ %.6f", a->posZ, entity_get_int(a, "arrow.in_ground", 0), a->motionZ);
        kill_all_non_players(w);
        world_set_air(w, 20, 101, 12);
    }

    /* EntityDamageSourceIndirect is never difficulty scaled: a skeleton's arrow (damage 2, speed 3) does 6 on Hard
     * (a scaled source would do 6 * 1.5 = 9) */
    {
        w->info.difficulty = 3;
        reset_player(p, 24.5, 100.0, 8.5);
        Entity *sk = entity_summon(w, "skeleton", 0.5, 100.0, 28.5);
        Entity *a = arrow_create(w, sk, 0);
        entity_set_position(a, 21.5, 101.0, 8.5);
        a->motionX = 3.0; a->motionY = 0.0; a->motionZ = 0.0;
        world_add_entity(w, a);
        tick_world(w, p);
        CHECK("proj: skeleton arrow not difficulty scaled (hard)", fabsf(p->e.health - 14.0f) < 1e-4f, "player health %.2f (expected 14)", p->e.health);
        w->info.difficulty = 2;
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* EntityTippedArrow.readEntityFromNBT without "Color" calls refreshColor: an empty merged list -> 3694022 */
    {
        Entity *a = arrow_create(w, NULL, 0);
        entity_set_position(a, 10.5, 101.0, 20.5);
        int before = entity_get_int(a, "arrow.color", 0);
        Nbt *t = entity_to_nbt(a, NULL);
        Entity *b = t ? entity_summon_nbt(w, "arrow", 10.5, 101.0, 20.5, t) : NULL;
        CHECK("proj: plain arrow colour -1, reloaded 3694022", before == -1 && b && entity_get_int(b, "arrow.color", 0) == 3694022,
              "before %d after %d", before, b ? entity_get_int(b, "arrow.color", 0) : 0);
        if (t) nbt_free(t);
        entity_free(a);
        kill_all_non_players(w);
    }

    /* EntityThrowable: rayTraceBlocks(from, to) also stops at tall grass (no collision box). A snowball falling from
     * 101.5 to 100.5 onto grass at y 100 (box 0..0.8) breaks there; without the grass it would still be in the air. */
    {
        world_set_state(w, 22, 100, 8, block_state_from_meta(31, 1), 2);
        Entity *s = throwable_create(w, "snowball", NULL);
        entity_set_position(s, 22.5, 101.5, 8.5);
        s->motionX = 0.0; s->motionY = -1.0; s->motionZ = 0.0;
        world_add_entity(w, s);
        tick_world(w, p);
        int s_dead = dead_or_gone(w, s);
        CHECK("proj: snowball hits tall grass", s_dead, "dead %d", s_dead);
        kill_all_non_players(w);
        world_set_air(w, 22, 100, 8);
    }

    /* BlockLiquid.getBlockLiquidHeight: source with air above 1 - 1/9, with water above 1.0, level 3: 1 - 4/9,
     * falling level 9: (9 & 7) != 0 -> 1 - (0 + 1) / 9 */
    {
        world_set_state(w, 30, 100, 20, block_state_from_meta(9, 0), 2);
        float h0 = fishing_hook_liquid_height(w, 30, 100, 20);
        world_set_state(w, 30, 101, 20, block_state_from_meta(9, 0), 2);
        float h1 = fishing_hook_liquid_height(w, 30, 100, 20);
        world_set_air(w, 30, 101, 20);
        world_set_state(w, 30, 100, 20, block_state_from_meta(8, 3), 2);
        float h3 = fishing_hook_liquid_height(w, 30, 100, 20);
        world_set_state(w, 30, 100, 20, block_state_from_meta(8, 9), 2);
        float h9 = fishing_hook_liquid_height(w, 30, 100, 20);
        world_set_air(w, 30, 100, 20);
        CHECK("proj: fishing bobber liquid height", h0 == 1.0f - 1.0f / 9.0f && h1 == 1.0f && h3 == 1.0f - 4.0f / 9.0f && h9 == 1.0f - 1.0f / 9.0f,
              "src %.4f under %.4f lvl3 %.4f lvl9 %.4f", h0, h1, h3, h9);
    }

    /* EntityCreature.updateLeashedState: f = 8 > 6 -> motion += d * |d| * 0.4 with d = 8 / 8 = 1 -> 0.4;
     * f = 11 > 10 -> leash breaks (lead dropped); follow offset at f = 5: normalize(5, 0, 0) * (5 - 2) = (3, 0, 0) */
    {
        reset_player(p, 24.5, 100.0, 8.5);
        Entity *pig = entity_summon(w, "pig", 16.5, 100.0, 8.5);
        leash_set_holder(pig, &p->e, 1);
        pig->motionX = pig->motionY = pig->motionZ = 0.0;
        leash_update_state(pig);
        CHECK("proj: leash pull at 8 blocks", fabs(pig->motionX - 0.4) < 1e-12 && pig->motionY == 0.0 && pig->motionZ == 0.0 && leash_is_leashed(pig),
              "motion %.6f %.6f %.6f", pig->motionX, pig->motionY, pig->motionZ);
        Entity *pig2 = entity_summon(w, "pig", 19.5, 100.0, 8.5);
        Vec3d off = leash_follow_offset(pig2, &p->e, leash_distance(pig2, &p->e));
        CHECK("proj: leash follow offset at 5 blocks", fabs(off.x - 3.0) < 1e-6 && off.y == 0.0 && off.z == 0.0, "offset %.6f %.6f %.6f", off.x, off.y, off.z);
        entity_set_position(pig, 13.5, 100.0, 8.5);
        leash_update_state(pig);
        CHECK("proj: leash breaks past 10 blocks", !leash_is_leashed(pig), "leashed %d", leash_is_leashed(pig));
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_aiB: net.minecraft.entity.ai (Mate..ZombieAttack,
 * RandomPositionGenerator, EntityAITasks and the move/look/jump helpers) */
static Entity *aiB_spawn(World *w, const char *name, double x, double y, double z) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    if (!e) return NULL;
    entity_set_position(e, x, y, z);
    e->onGround = 1;
    world_add_entity(w, e);
    return e;
}

static void test_audit_aiB(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;

    /* ---- EntityAIMate.mateClass: AbstractHorse passes AbstractHorse.class, so a tamed horse in love finds a tamed donkey
     * in love 2 blocks away (EntityHorse.canMateWith accepts EntityDonkey). With the default (own class) it finds none. */
    Entity *ho = aiB_spawn(w, "horse", 30.5, 100.0, 25.5), *dk = aiB_spawn(w, "donkey", 32.5, 100.0, 25.5);
    /* (the horse list itself uses its own AI_HORSE_MATE in mobs_passive2.c; this checks the shared task's mateClass) */
    AITask mate_task;
    memset(&mate_task, 0, sizeof mate_task);
    mate_task.cls = &AI_MATE; mate_task.mutex = AI_MATE.mutex; mate_task.speed = 1.0;
    AITask *mt = &mate_task;
    if (ho && dk) {
        horse_set_tamed_by(ho, pe); horse_set_tamed_by(dk, pe);
        animal_set_in_love(ho, pe); animal_set_in_love(dk, pe);
        mt->type_name = NULL;
        int own = mt->cls->should_execute(ho, mt);
        mt->type_name = "*horse";
        int horse_class = mt->cls->should_execute(ho, mt);
        CHECK("Mate mateClass AbstractHorse (horse finds donkey)", !own && horse_class && mt->target == dk,
              "own class %d (want 0), AbstractHorse %d target donkey %d (want 1 1)", own, horse_class, mt->target == dk);
        mt->target = NULL;
    } else CHECK("audit_aiB: horse + donkey", 0, "missing");
    kill_all_non_players(w);

    /* ---- EntityAINearestAttackableTarget skull function: `taskOwner instanceof EntityZombie` includes EntityHusk. Husk at
     * 4.5 and player at 24.5 (same y): d1 = 20^2 = 400. followRange 35 -> 35^2 = 1225 > 400 (found); wearing a zombie
     * head (skull meta 2) the range is 35 * 0.5 = 17.5 -> 306.25 < 400 (never found). targetChance 10: 200 tries. */
    Entity *hu = aiB_spawn(w, "husk", 4.5, 100.0, 8.5);
    AITask *nt = hu ? ai_find(hu, &AI_NEAREST_ATTACKABLE_TARGET, 1) : NULL;
    if (hu && nt && nt->type_name && !strcmp(nt->type_name, "player")) {
        reset_player(p, 24.5, 100.0, 8.5);
        int bare = 0, skull = 0;
        for (int i = 0; i < 200 && !bare; i++) { hu->lv->seen_count = hu->lv->unseen_count = 0; bare = nt->cls->should_execute(hu, nt); }
        living_set_slot(pe, EQ_HEAD, stack_make(397, 1, 2));
        for (int i = 0; i < 200 && !skull; i++) { hu->lv->seen_count = hu->lv->unseen_count = 0; skull = nt->cls->should_execute(hu, nt); }
        living_set_slot(pe, EQ_HEAD, stack_make(0, 0, 0));
        CHECK("NearestAttackableTarget zombie head halves husk range", bare && !skull, "bare head found %d (want 1), zombie head found %d (want 0)",
              bare, skull);
    } else CHECK("audit_aiB: husk + NearestAttackableTarget(player)", 0, "missing");
    kill_all_non_players(w);

    /* ---- EntityAIMoveIndoors: gives up when isDaytime() && (!isRaining() || biome.canRain()); otherwise nextInt(50) is
     * drawn. Day + raining: plains (can rain) gives up without an RNG draw, desert (enableRain false) draws; dry day none. */
    Entity *vi = aiB_spawn(w, "villager", -10.5, 100.0, -10.5);
    AITask *mi = vi ? ai_find(vi, &AI_MOVE_INDOORS, 0) : NULL;
    Chunk *vc = world_get_chunk(w, -1, -1);
    if (vi && mi && vc) {
        int bi = ((-11 & 15) << 4) | (-11 & 15);
        uint8_t old_biome = vc->biomes[bi];
        w->info.raining = 1; w->rain_strength = 1.0f; w->prev_rain_strength = 1.0f;
        vc->biomes[bi] = 1;                                 /* plains */
        int64_t s0 = vi->rand.seed;
        mi->cls->should_execute(vi, mi);
        int plains_draw = vi->rand.seed != s0;
        vc->biomes[bi] = 2;                                 /* desert */
        s0 = vi->rand.seed;
        mi->cls->should_execute(vi, mi);
        int desert_draw = vi->rand.seed != s0;
        w->info.raining = 0; w->rain_strength = 0.0f; w->prev_rain_strength = 0.0f;
        s0 = vi->rand.seed;
        mi->cls->should_execute(vi, mi);
        int dry_draw = vi->rand.seed != s0;
        vc->biomes[bi] = old_biome;
        CHECK("MoveIndoors daytime rain / Biome.canRain test", !plains_draw && desert_draw && !dry_draw,
              "RNG drawn: rainy plains %d, rainy desert %d, dry %d (want 0 1 0)", plains_draw, desert_draw, dry_draw);
    } else CHECK("audit_aiB: villager + MoveIndoors", 0, "missing");

    /* ---- EntityAIOpenDoor(villager, closeDoor = true): startExecuting does not call super, so entityPositionX/Z stay 0 and
     * walking past the door never stops the task; it runs exactly closeDoorTemporisation = 20 updates, then closes. */
    AITask *od = vi ? ai_find(vi, &AI_OPEN_DOOR, 0) : NULL;
    if (vi && od) {
        world_set_state(w, -10, 100, -8, block_state_from_meta(64, 0), 2);
        world_set_state(w, -10, 101, -8, block_state_from_meta(64, 8), 2);
        entity_set_position(vi, -10.5, 100.0, -9.5);
        od->bx = -10; od->by = 100; od->bz = -8;
        od->cls->start(vi, od);
        int opened = bs_get(world_get_state(w, -10, 100, -8), &PROP_OPEN) == 1;
        entity_set_position(vi, -10.5, 100.0, -6.5);       /* walked through the doorway */
        int updates = 0;
        while (updates < 40 && od->cls->should_continue(vi, od)) { od->cls->update(vi, od); updates++; }
        od->cls->reset(vi, od);
        int closed = bs_get(world_get_state(w, -10, 100, -8), &PROP_OPEN) == 0;
        CHECK("OpenDoor holds the door 20 ticks (no super.startExecuting)", opened && updates == 20 && closed,
              "opened %d, updates %d (want 20), closed %d", opened, updates, closed);
    } else CHECK("audit_aiB: villager + OpenDoor", 0, "missing");
    kill_all_non_players(w);

    /* ---- EntityAIWanderAvoidWaterFlying.getTreePos: getAllInBoxMutable walks x fastest, then y, then z. Parrot at 30.5,
     * 100, -10.5; leaves at 33,100,-13 (spot 33,101,-13: its z row comes first) and 27,100,-7 (spot 27,101,-7: first in an
     * x-outer loop). mustUpdate skips the idle / nextInt(120) gate; nextFloat() >= 0.001 picks the tree position. */
    Entity *pa = aiB_spawn(w, "parrot", 30.5, 100.0, -10.5);
    AITask *wf = pa ? ai_find(pa, &AI_WANDER_FLYING, 0) : NULL;
    if (pa && wf) {
        world_set_state(w, 33, 100, -13, block_state_from_meta(18, 0), 2);
        world_set_state(w, 27, 100, -7, block_state_from_meta(18, 0), 2);
        int ok = 0;
        for (int i = 0; i < 3 && !ok; i++) {             /* a nextFloat() < 0.001 draw would fall back: retry */
            wf->state = 1;
            if (wf->cls->should_execute(pa, wf) && wf->x == 33.0 && wf->y == 101.0 && wf->z == -13.0) ok = 1;
        }
        CHECK("WanderAvoidWaterFlying tree search order (x, y, z)", ok, "picked %.0f,%.0f,%.0f (want 33,101,-13)", wf->x, wf->y, wf->z);
        world_set_air(w, 33, 100, -13); world_set_air(w, 27, 100, -7);
    } else CHECK("audit_aiB: parrot + WanderFlying", 0, "missing");
    kill_all_non_players(w);

    /* ---- EntityAISkeletonRiders: a player within 10 blocks triggers it once; the trap task is removed and 3 more
     * skeleton horses spawn; each of the 4 horses carries a persistent skeleton with an iron helmet (306); the bow and the
     * helmet get addRandomEnchantment at level (int)(5 + clamped * nextInt(18)) >= 5, which always yields at least one
     * enchantment for a bow (enchantability 1) and an iron helmet (9). */
    Entity *th = aiB_spawn(w, "skeleton_horse", 20.5, 100.0, 8.5);
    if (th) {
        reset_player(p, 24.5, 100.0, 8.5);
        skeleton_horse_set_trap(th, 1);
        AITask *sr = ai_find(th, &AI_SKELETON_RIDERS, 0);
        int exec = sr && sr->cls->should_execute(th, sr);
        if (exec) sr->cls->update(th, sr);
        int horses = 0, riders = 0, helmets = 0, ench_bows = 0, ench_helmets = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *o = world_entity_at(w, i);
            if (entity_is_type(o, "skeleton_horse")) horses++;
            if (!entity_is_type(o, "skeleton")) continue;
            if (o->riding && entity_is_type(o->riding, "skeleton_horse") && o->lv->persistence_required) riders++;
            const ItemStack *hd = living_slot(o, EQ_HEAD), *mh = living_slot(o, EQ_MAINHAND);
            if (hd->id == 306) helmets++;
            if (hd->tag && nbt_get(hd->tag, "ench")) ench_helmets++;
            if (mh->id == 261 && mh->tag && nbt_get(mh->tag, "ench")) ench_bows++;
        }
        int trap_task_gone = ai_find(th, &AI_SKELETON_RIDERS, 0) == NULL;
        CHECK("SkeletonRiders: 4 horses, 4 riders, helmets, enchanted gear", exec && horses == 4 && riders == 4 && helmets == 4 &&
              ench_bows == 4 && ench_helmets == 4 && trap_task_gone && th->lv->tamed,
              "exec %d horses %d riders %d helmets %d ench bows %d helmets %d task gone %d tamed %d", exec, horses, riders, helmets,
              ench_bows, ench_helmets, trap_task_gone, th->lv->tamed);
    } else CHECK("audit_aiB: skeleton horse", 0, "missing");
    kill_all_non_players(w);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_passiveC: villager, iron golem, snow golem */
/* World.isChunkGeneratedAt as EntityVillager.TreasureMapForEmeralds uses it (loaded, or saved in the region file) */
static int tm_generated(World *w, int cx, int cz) {
    if (world_get_chunk_if_loaded(w, cx, cz)) return 1;
    if (!w->dir[0]) return 0;
    char rd[1100];
    if (w->dimension == 0) snprintf(rd, sizeof rd, "%s/region", w->dir);
    else snprintf(rd, sizeof rd, "%s/DIM%d/region", w->dir, w->dimension);
    Nbt *root = region_read_chunk(rd, cx, cz);
    if (!root) return 0;
    nbt_free(root);
    return 1;
}
static Entity *pC_villager(World *w, double x, int prof, int career, int level, Nbt *extra) {
    Nbt *tag = extra ? extra : nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(tag, TAG_INT, "Profession", prof);
    nbt_set_int(tag, TAG_INT, "Career", career);
    nbt_set_int(tag, TAG_INT, "CareerLevel", level);
    Entity *e = entity_summon_nbt(w, "villager", x, 100.0, 20.5, tag);
    nbt_free(tag);
    return e;
}
static Entity *pC_newest(World *w, const char *type) {
    for (int i = world_entity_count(w) - 1; i >= 0; i--) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && e->type && entity_is_type(e, type)) return e;
    }
    return NULL;
}

/* cartographer (Career 2) level 3 -> 4: two TreasureMapForEmeralds (monument 12..20, mansion 16..28 emeralds + a
 * compass). Each rolls its price from the villager's Random, then World.findNearestStructure(dest, BlockPos(villager),
 * findUnexplored) - which reseeds World.rand - makes a scale 2 unlimited tracking map centred on the target with the
 * biome preview, a "+" decoration of the monument / mansion type, display.MapColor and LocName; no offer without a
 * structure. The expected targets come from the same search run beforehand.
 *
 * This is the one audit group that does NOT run in flat_test. ChunkGeneratorFlat can only make five structures
 * (Village, Temple, Mineshaft, Stronghold, Monument - see its constructor), so in a superflat world
 * findNearestStructure("Mansion") returns null without ever reaching MapGenStructure.findNearestStructurePosBySpacing,
 * and World.rand is left untouched: correct, but it makes the World.rand half of this check vacuous and its
 * expected value depend on whatever the monument search happened to leave behind. default_test (tests/testworlds.h)
 * is the normal overworld generator at a pinned seed with no region files at all, so both searches really run, the
 * set of already-generated chunks findUnexplored skips is exactly the ones this test loads, and the check has
 * something to say. */
static void pC_cartographer(const char *root) {
    Player *p;
    World *w = audit_open_named(root, "default_test", &p);
    if (!w) return;
    {
        Entity *v = pC_villager(w, 4.5, 1, 2, 3, NULL);
        jr_seed(&v->rand, 4242);
        JRandom r; jr_seed(&r, 4242);
        int p1 = 12 + jr_next_int_n(&r, 9), p2 = 16 + jr_next_int_n(&r, 13);
        int mx = 0, mz = 0, nx = 0, nz = 0;
        JRandom wr1, wr2;
        jr_seed(&wr1, 1); jr_seed(&wr2, 1);
        int has_m = w->generator && structs_find_nearest_ex(w->generator, w, "Monument", 4, 20, 1, tm_generated, &wr1, &mx, &mz);
        int has_n = w->generator && structs_find_nearest_ex(w->generator, w, "Mansion", 4, 20, 1, tm_generated, &wr2, &nx, &nz);
        int n = -1;
        MerchantRecipe *m = villager_get_recipes(v, &n);
        int want = jr_next_int(&r), got = jr_next_int(&v->rand);
        int wr_ok = !w->generator || jr_next_int(&wr2) == jr_next_int(&w->rand);
        int ok = n == has_m + has_n && got == want && wr_ok;
        for (int k = 0; ok && k < n; k++) {
            int mon = has_m && k == 0;
            const MerchantRecipe *t = &m[k];
            const Nbt *deco = t->sell.tag ? nbt_get(t->sell.tag, "Decorations") : NULL;
            const Nbt *d0 = deco && deco->count == 1 ? deco->children[0] : NULL;
            const Nbt *disp = t->sell.tag ? nbt_get(t->sell.tag, "display") : NULL;
            const char *loc = disp ? nbt_string(disp, "LocName", "") : "";
            MapData *md = t->sell.id == ITEM_FILLED_MAP ? maps_get(w, t->sell.damage) : NULL;
            int tx = mon ? mx : nx, tz = mon ? mz : nz, span = 128 * 4;
            ok = t->buy1.id == item_by_name("emerald")->id && t->buy1.count == (mon ? p1 : p2) && t->buy2.id == item_by_name("compass")->id &&
                 t->buy2.count == 1 && d0 && nbt_int(d0, "type", -1) == (mon ? MAPDECO_MONUMENT : MAPDECO_MANSION) &&
                 !strcmp(nbt_string(d0, "id", ""), "+") && nbt_double(d0, "x", 0) == tx && nbt_double(d0, "z", 0) == tz &&
                 nbt_double(d0, "rot", 0) == 180.0 && disp && nbt_int(disp, "MapColor", 0) == (mon ? 3830373 : 5393476) &&
                 !strcmp(loc, mon ? "filled_map.monument" : "filled_map.mansion") && md && md->scale == 2 && md->tracking_position &&
                 md->unlimited_tracking && md->x_center == (int)floor((tx + 64.0) / span) * span + span / 2 - 64 &&
                 md->z_center == (int)floor((tz + 64.0) / span) * span + span / 2 - 64;
        }
        CHECK("EntityVillager cartographer L4: explorer maps (price, unexplored target, decoration, World.rand)", ok,
              "n=%d (monument %d at %d,%d, mansion %d at %d,%d) villager rand %s, world rand %s", n, has_m, mx, mz, has_n, nx, nz,
              got == want ? "in step" : "OFF", wr_ok ? "in step" : "OFF");
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

static void test_audit_passiveC(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    int item_pumpkin = item_by_name("pumpkin")->id, item_pie = item_by_name("pumpkin_pie")->id, item_emerald = item_by_name("emerald")->id;

    /* populateBuyingList, farmer (Career 1) level 1 -> 2: EmeraldForItems(PUMPKIN, PriceInfo(8, 13)) = 8 + nextInt(6)
     * pumpkins for 1 emerald, then ListItemForEmeralds(PUMPKIN_PIE, PriceInfo(-3, -2)) = -3 + nextInt(2) < 0 ->
     * 1 emerald for -n pies; both rolls from the villager's rand in this order */
    {
        Entity *v = pC_villager(w, 4.5, 0, 1, 1, NULL);
        jr_seed(&v->rand, 12345);
        JRandom r; jr_seed(&r, 12345);
        int a = 8 + jr_next_int_n(&r, 6), b = -3 + jr_next_int_n(&r, 2);
        int n = 0;
        MerchantRecipe *m = villager_get_recipes(v, &n);
        int ok = v && m && n == 2 && m[0].buy1.id == item_pumpkin && m[0].buy1.count == a && m[0].sell.id == item_emerald && m[0].sell.count == 1
                 && m[1].buy1.id == item_emerald && m[1].buy1.count == 1 && m[1].sell.id == item_pie && m[1].sell.count == -b
                 && m[0].max_uses == 7 && m[0].reward_exp == 1 && entity_get_int(v, "villager.career", 0) == 1;
        CHECK("EntityVillager farmer L2 trades (PriceInfo rolls, order)", ok, "n=%d pumpkin %d (want %d) pie %d (want %d)", n,
              m && n > 0 ? m[0].buy1.count : -1, a, m && n > 1 ? m[1].sell.count : -1, -b);
        /* useRecipe: getSoundPitch (2 nextFloat), n = 3 + nextInt(4); first use -> +5 (no nextInt(5) roll); one
         * EntityXPOrb of value n at posY + 0.5 */
        jr_seed(&v->rand, 777); jr_seed(&r, 777);
        jr_next_float(&r); jr_next_float(&r);
        int xp = 3 + jr_next_int_n(&r, 4) + 5;
        villager_use_recipe(v, 0);
        Entity *orb = pC_newest(w, "xp_orb");
        m = villager_get_recipes(v, &n);
        CHECK("EntityVillager.useRecipe XP orb 3+nextInt(4)+5, uses 1", orb && entity_get_int(orb, "xp_orb.value", -1) == xp && m[0].uses == 1,
              "orb %d want %d uses %d", orb ? entity_get_int(orb, "xp_orb.value", -1) : -1, xp, m[0].uses);
        kill_all_non_players(w);
    }
    pC_cartographer(root);
    /* getProfession = max(p % 6, 0): 7 -> 1 (NBT writes getProfession()); hasEnoughItems/wantsMoreFood use it:
     * Profession 6 -> farmer (wheat counts, 9 * 5 = 45 needed), 7 -> librarian (wheat ignored).
     * Inventory read through InventoryBasic.addItem: [wheat 60, carrot 5, wheat 10] -> slot0 merges 4 (64), the
     * carrot slot is skipped, 6 go to slot 2 */
    {
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        Nbt *inv = nbt_list("Inventory", TAG_COMPOUND);
        ItemStack s1 = stack_make(item_by_name("wheat")->id, 60, 0), s2 = stack_make(item_by_name("carrot")->id, 5, 0), s3 = stack_make(item_by_name("wheat")->id, 10, 0);
        nbt_add(inv, stack_to_nbt(&s1, NULL)); nbt_add(inv, stack_to_nbt(&s2, NULL)); nbt_add(inv, stack_to_nbt(&s3, NULL));
        nbt_add(tag, inv);
        Entity *v = pC_villager(w, 6.5, 6, 1, 1, tag);
        int cnt = 0;
        ItemStack *iv = villager_inventory(v, &cnt);
        int ok_inv = iv[0].count == 64 && iv[1].id == s2.id && iv[1].count == 5 && iv[2].id == s1.id && iv[2].count == 6 && stack_empty(&iv[3]);
        CHECK("EntityVillager inventory via InventoryBasic.addItem", ok_inv, "%d %d %d", iv[0].count, iv[1].count, iv[2].count);
        int farmer_full = !villager_wants_more_food(v);
        entity_vt(v)->set_int(v, "villager.profession", 7);
        Nbt *out = nbt_new(TAG_COMPOUND, NULL);
        entity_vt(v)->write_nbt(v, out);
        int wrote = (int)nbt_int(out, "Profession", -1);
        nbt_free(out);
        CHECK("EntityVillager getProfession %6 (NBT, wantsMoreFood)", farmer_full && villager_wants_more_food(v) && wrote == 1
              && entity_get_int(v, "villager.profession", -1) == 1, "farmer_full %d wrote %d", farmer_full, wrote);
        kill_all_non_players(w);
    }
    /* MerchantRecipe.readFromTags: rewardExp only as a byte tag (an int tag leaves true), maxUses default 7 */
    {
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        Nbt *offers = nbt_new(TAG_COMPOUND, "Offers");
        Nbt *list = nbt_list("Recipes", TAG_COMPOUND);
        Nbt *rc = nbt_new(TAG_COMPOUND, NULL);
        ItemStack em = stack_make(item_emerald, 2, 0), br = stack_make(item_by_name("bread")->id, 1, 0);
        nbt_add(rc, stack_to_nbt(&em, "buy")); nbt_add(rc, stack_to_nbt(&br, "sell"));
        nbt_set_int(rc, TAG_INT, "uses", 3);
        nbt_set_int(rc, TAG_INT, "rewardExp", 0);
        nbt_add(list, rc); nbt_add(offers, list); nbt_add(tag, offers);
        Entity *v = pC_villager(w, 8.5, 0, 1, 1, tag);
        int n = 0;
        MerchantRecipe *m = villager_get_recipes(v, &n);
        CHECK("MerchantRecipe.readFromTags (uses, maxUses 7, rewardExp byte only)", n == 1 && m[0].uses == 3 && m[0].max_uses == 7 && m[0].reward_exp == 1
              && stack_empty(&m[0].buy2), "n=%d uses %d max %d rx %d", n, n ? m[0].uses : -1, n ? m[0].max_uses : -1, n ? m[0].reward_exp : -1);
        /* readEntityFromNBT replaces the list with the tag's Offers (an /entitydata merge carries them all) */
        Nbt *cur = nbt_new(TAG_COMPOUND, NULL);
        entity_vt(v)->write_nbt(v, cur);
        entity_read_nbt_live(v, cur);
        nbt_free(cur);
        villager_get_recipes(v, &n);
        CHECK("villager Offers replace the trade list on a second read", n == 1, "n=%d", n);
        kill_all_non_players(w);
    }
    /* EntityIronGolem.attackEntityAsMob: 7 + nextInt(15) damage (a golem target: no armour, knockback resistance 1 so
     * no knockBack), motionY += 0.4f, attackTimer 10 */
    {
        Entity *g1 = entity_summon(w, "villager_golem", 10.5, 100.0, 20.5), *g2 = entity_summon(w, "villager_golem", 12.5, 100.0, 20.5);
        g2->health = 100.0f; g2->motionY = 0.0;
        jr_seed(&g1->rand, 31337);
        JRandom r; jr_seed(&r, 31337);
        int dmg = 7 + jr_next_int_n(&r, 15);
        int ok = entity_vt(g1)->attack_entity_as_mob(g1, g2);
        CHECK("EntityIronGolem.attackEntityAsMob 7+nextInt(15), +0.4f up, timer 10", ok && g2->health == 100.0f - (float)dmg && g2->motionY == (double)0.4f
              && entity_get_int(g1, "iron_golem.attack_timer", 0) == 10, "health %.1f want %d motionY %.4f", g2->health, 100 - dmg, g2->motionY);
        /* collideWithEntity: IMob (not creeper) -> setAttackTarget when nextInt(20) == 0; creepers roll nothing */
        Entity *z = entity_summon(w, "zombie", 10.5, 100.0, 21.0), *c = entity_summon(w, "creeper", 10.5, 100.0, 20.0);
        entity_vt(g1)->set_attack_target(g1, NULL);
        jr_seed(&g1->rand, 5); jr_seed(&r, 5);
        for (int i = 0; i < 10; i++) entity_vt(g1)->collide_with_entity(g1, c);
        int creeper_ok = !living_attack_target(g1) && jr_next_int(&g1->rand) == jr_next_int(&r);
        jr_seed(&g1->rand, 5); jr_seed(&r, 5);
        int want = -1, got = -1;
        for (int i = 0; i < 200 && want < 0; i++) if (jr_next_int_n(&r, 20) == 0) want = i;
        for (int i = 0; i < 200 && got < 0; i++) { entity_vt(g1)->collide_with_entity(g1, z); if (living_attack_target(g1) == z) got = i; }
        CHECK("EntityIronGolem.collideWithEntity 1/20 IMob target, creeper skipped", creeper_ok && got == want && want >= 0, "creeper %d target at %d want %d", creeper_ok, got, want);
        CHECK("EntityGolem talk interval 120, iron golem never loses air", entity_vt(g1)->talk_interval(g1) == 120 && entity_vt(g1)->can_breathe_underwater(g1),
              "%d", entity_vt(g1)->talk_interval(g1));
        kill_all_non_players(w);
    }
    /* EntitySnowman: talk interval 120 (EntityGolem); snowball from eye - 0.1 aimed at target eye - 1.1 + dist * 0.2,
     * velocity 1.6 (inaccuracy 12 -> gaussian * 0.09 per axis); shears remove the pumpkin and take 1 durability but
     * processInteract still returns false */
    {
        Entity *s = entity_summon(w, "snowman", 4.5, 100.0, 24.5), *z = entity_summon(w, "zombie", 14.5, 100.0, 24.5);
        entity_vt(s)->ranged_attack(s, z, 1.0f);
        Entity *sb = pC_newest(w, "snowball");
        double speed = sb ? sqrt(sb->motionX * sb->motionX + sb->motionY * sb->motionY + sb->motionZ * sb->motionZ) : 0.0;
        CHECK("EntitySnowman snowball (from eye-0.1, speed ~1.6 toward target)", sb && fabs(sb->posY - (100.0 + 1.7 - 0.1)) < 1e-6 && sb->motionX > 1.0
              && fabs(sb->motionZ) < 0.6 && speed > 1.1 && speed < 2.1, "y %.3f v %.3f,%.3f,%.3f", sb ? sb->posY : 0.0, sb ? sb->motionX : 0.0, sb ? sb->motionY : 0.0, sb ? sb->motionZ : 0.0);
        ItemStack *hand = &p->main[p->current_item];
        stack_free(hand);
        *hand = stack_make(359, 1, 0);
        int r = entity_vt(s)->process_interact(s, &p->e, 0);
        CHECK("EntitySnowman shears: pumpkin off, shears damage 1, returns false", r == 0 && entity_get_int(s, "snowman.pumpkin", 1) == 0 && hand->damage == 1
              && entity_vt(s)->talk_interval(s) == 120, "r %d pumpkin %d dmg %d", r, entity_get_int(s, "snowman.pumpkin", 1), hand->damage);
        stack_free(hand); memset(hand, 0, sizeof *hand);
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_hostileC: guardian, shulker, vex, illagers,
 * evoker fangs, wither, dragon glue, boss bars (mobs_hostile2.c) */
Entity *evoker_fangs_create(World *w, double x, double y, double z, float yaw, int warmup, Entity *owner);
void vex_setup(Entity *vex, Entity *owner, int bx, int by, int bz, int life);
static void test_audit_hostileC(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;

    /* ---- EntityGuardian / EntityElderGuardian.initEntityAI: wander chance 80 (elder: setExecutionChance(400)),
     * MoveTowardsRestriction and wander mutex 3; experienceValue 10 (an EntityMob, not an EntityWaterMob) */
    {
        Entity *g = entity_summon(w, "guardian", 0.5, 100.0, 0.5), *eg = entity_summon(w, "elder_guardian", 4.5, 100.0, 0.5);
        AITask *gw = g ? ai_find(g, &AI_WANDER, 0) : NULL, *ew = eg ? ai_find(eg, &AI_WANDER, 0) : NULL;
        AITask *gr = g ? ai_find(g, &AI_MOVE_TOWARDS_RESTRICTION, 0) : NULL;
        int xp = g ? entity_vt(g)->experience(g, &p->e) : -1;
        CHECK("EntityGuardian wander 80 / elder 400, restriction mutex 3, 10 XP", gw && ew && gr && gw->i1 == 80 && ew->i1 == 400 &&
              gw->mutex == 3 && gr->mutex == 3 && xp == 10, "wander %d elder %d mutex %d/%d xp %d", gw ? gw->i1 : -1, ew ? ew->i1 : -1,
              gw ? gw->mutex : -1, gr ? gr->mutex : -1, xp);
        /* attackEntityFrom while not moving: a living immediate source takes causeThornsDamage 2.0 (magic, armour
         * applies: a skeleton has 0 armour -> 20 - 2 = 18); magic damage never triggers it */
        Entity *sk = entity_summon(w, "skeleton", 0.5, 100.0, 3.5);
        if (g && sk) {
            DamageSource m = ds_mob(sk);
            entity_attack_from(g, &m, 1.0f);
            float h1 = sk->health;
            g->hurtResistantTime = 0;
            DamageSource im = ds_indirect_magic(sk, sk);
            entity_attack_from(g, &im, 1.0f);
            CHECK("EntityGuardian thorns 2.0 on a melee attacker, none for magic", h1 == 18.0f && sk->health == 18.0f,
                  "after melee %.2f after magic %.2f (want 18, 18)", h1, sk->health);
        }
        kill_all_non_players(w);
    }

    /* ---- EntityShulker: COLOR registers PURPLE (10); a missing Color tag reads byte 0; AttachFace byIndex(abs(-1 % 6))
     * = 1; the unsaved covered-armour modifier is absent until the first updateArmorModifier(0); closed shulkers
     * ignore arrows */
    {
        Entity *sh = entity_summon(w, "shulker", 0.5, 100.0, 0.5);
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(tag, TAG_BYTE, "AttachFace", -1);
        Entity *sh2 = entity_summon_nbt(w, "shulker", 4.5, 100.0, 0.5, tag);
        nbt_free(tag);
        CHECK("EntityShulker colour / AttachFace NBT", sh && sh2 && entity_get_int(sh, "shulker.color", -1) == 10 &&
              entity_get_int(sh2, "shulker.color", -1) == 0 && entity_get_int(sh2, "shulker.attach_face", -1) == 1,
              "fresh colour %d, loaded colour %d face %d (want 10, 0, 1)", sh ? entity_get_int(sh, "shulker.color", -1) : -1,
              sh2 ? entity_get_int(sh2, "shulker.color", -1) : -1, sh2 ? entity_get_int(sh2, "shulker.attach_face", -1) : -1);
        if (sh) {
            Entity *arrow = arrow_create(w, NULL, 0);
            DamageSource a = ds_arrow(arrow, NULL);
            int r = entity_attack_from(sh, &a, 4.0f);
            CHECK("EntityShulker fresh: armour 0, closed shell ignores arrows", entity_attribute(sh, ATTR_ARMOR) == 0.0 && r == 0 && sh->health == 30.0f,
                  "armor %.1f ret %d health %.1f", entity_attribute(sh, ATTR_ARMOR), r, sh->health);
            if (arrow) entity_free(arrow);
        }
        kill_all_non_players(w);
    }

    /* ---- EntityVex: HurtByTarget excludes EntityVex; onInitialSpawn iron sword with drop chance 0 */
    {
        Entity *v = entity_summon(w, "vex", 0.5, 101.0, 0.5);
        AITask *hb = v ? ai_find(v, &AI_HURT_BY_TARGET, 1) : NULL;
        const ItemStack *held = v ? entity_equipment(v, EQ_MAINHAND) : NULL;
        CHECK("EntityVex hurt-by exclusion + iron sword (drop 0)", hb && hb->i1 == 1 && hb->type_name2 && !strcmp(hb->type_name2, "vex") &&
              held && held->id == 267 && v->lv->hand_drop[0] == 0.0f, "excl %s held %d drop %.2f", hb && hb->type_name2 ? hb->type_name2 : "-",
              held ? held->id : -1, v ? v->lv->hand_drop[0] : -1.0f);
        kill_all_non_players(w);
    }

    /* ---- isOnSameTeam: every illager with every ILLAGER entity; only the evoker adds vexes, and only owned ones */
    {
        Entity *ev = entity_summon(w, "evocation_illager", 0.5, 100.0, 0.5), *vi = entity_summon(w, "vindication_illager", 4.5, 100.0, 0.5);
        Entity *vx = entity_summon(w, "vex", 8.5, 101.0, 0.5);
        if (ev && vi && vx) {
            int a = entity_vt(ev)->is_on_same_team(ev, vx);
            vex_setup(vx, ev, 8, 101, 0, 600);
            int b = entity_vt(ev)->is_on_same_team(ev, vx), c = entity_vt(vi)->is_on_same_team(vi, vx), d = entity_vt(vi)->is_on_same_team(vi, ev);
            CHECK("illager isOnSameTeam (evoker/vex owner, vindicator)", a == 0 && b == 1 && c == 0 && d == 1,
                  "evoker-ownerless vex %d, evoker-owned vex %d, vindicator-vex %d, vindicator-evoker %d (want 0 1 0 1)", a, b, c, d);
            /* setCustomNameTag("Johnny") -> johnny; AIJohnnyAttack = NAT(EntityLivingBase, chance 0, checkSight, nearbyOnly) */
            vi->custom_name = malloc(7);
            if (vi->custom_name) memcpy(vi->custom_name, "Johnny", 7);
            tick_world(w, p);
            AITask *jt = NULL;
            for (int i = 0; i < vi->lv->ttask_count; i++) if (vi->lv->ttasks[i].priority == 4) jt = &vi->lv->ttasks[i];
            CHECK("EntityVindicator Johnny name + AIJohnnyAttack args", entity_get_int(vi, "vindicator.johnny", 0) == 1 && jt &&
                  jt->b1 == 1 && jt->b2 == 1 && jt->i1 == -1, "johnny %d sight %d nearby %d chance %d", entity_get_int(vi, "vindicator.johnny", 0),
                  jt ? jt->b1 : -1, jt ? jt->b2 : -1, jt ? jt->i1 : -9);
        }
        kill_all_non_players(w);
    }

    /* ---- EntityEvokerFangs: no caster -> DamageSource.MAGIC 6 at warmup -8 (skeleton 20 -> 14); server lifeTicks 22
     * -> dead on the 23rd tick after the warmup. The client lifeTicks (animation) are the client copy's alone: the
     * server's copy only sends status 4, so its own stays at 22. */
    {
        Entity *sk = entity_summon(w, "skeleton", 12.5, 100.0, 0.5);
        Entity *f = evoker_fangs_create(w, 12.5, 100.0, 0.5, 0.0f, 0, NULL);
        if (f) world_add_entity(w, f);
        if (sk && f) {
            entity_vt(f)->tick(f);
            int life1 = entity_get_int(f, "fangs.lifetime", -1);
            for (int i = 1; i < 8; i++) entity_vt(f)->tick(f);
            float h = sk->health;
            for (int i = 8; i < 22; i++) entity_vt(f)->tick(f);
            int dead22 = f->isDead;
            entity_vt(f)->tick(f);
            CHECK("EntityEvokerFangs damage / lifetime", life1 == 22 && h == 14.0f && !dead22 && f->isDead,
                  "anim life %d, skeleton %.1f, dead after 22 %d, after 23 %d (want 22, 14, 0, 1)", life1, h, dead22, f->isDead);
        }
        kill_all_non_players(w);
    }

    /* ---- EntityWither: swim task at 1; target task picks EntityLiving (never players); another wither's damage is
     * ignored; the nether star gets setNoDespawn (age -6000) */
    {
        Entity *w1 = entity_summon(w, "wither", 0.5, 100.0, 0.5), *w2 = entity_summon(w, "wither", 6.5, 100.0, 0.5);
        Entity *pig = entity_summon(w, "pig", 10.5, 100.0, 0.5);
        if (w1 && w2 && pig) {
            AITask *sw = ai_find(w1, &AI_SWIMMING, 0), *nt = ai_find(w1, &AI_NEAREST_ATTACKABLE_TARGET, 1);
            CHECK("EntityWither swim 1, NAT(EntityLiving, NOT_UNDEAD)", sw && sw->priority == 1 && nt && nt->pred &&
                  !nt->pred(w1, &p->e) && nt->pred(w1, pig) && !nt->pred(w1, w2), "swim %d, player %d pig %d wither %d",
                  sw ? sw->priority : -1, nt && nt->pred ? nt->pred(w1, &p->e) : -1, nt && nt->pred ? nt->pred(w1, pig) : -1,
                  nt && nt->pred ? nt->pred(w1, w2) : -1);
            DamageSource s = ds_mob(w2);
            int r = entity_attack_from(w1, &s, 5.0f);
            entity_vt(w1)->drop_few_items(w1, 1, 0);
            int age = 1;
            for (int i = world_entity_count(w) - 1; i >= 0; i--) {
                Entity *it = world_entity_at(w, i);
                if (it->kind == ENT_ITEM && it->item.id == 399) { age = it->age; break; }
            }
            CHECK("EntityWither ignores withers, nether star no-despawn age", r == 0 && w1->health == 300.0f && age == -6000,
                  "ret %d health %.1f star age %d (want 0, 300, -6000)", r, w1->health, age);
            /* boss bar: tracked within 80 blocks in x and z (square), so 70 blocks away still shows it */
            kill_all_non_players(w);
            Entity *w3 = entity_summon(w, "wither", 24.5 + 70.0, 100.0, 8.5);
            BossBarInfo b1 = entity_boss_bar(w, &p->e);
            if (w3) entity_set_position(w3, 24.5 + 85.0, 100.0, 8.5);
            BossBarInfo b2 = entity_boss_bar(w, &p->e);
            CHECK("wither boss bar: tracking square of 80", w3 && b1.visible && b1.color == 5 && !b2.visible, "70 away %d, 85 away %d", b1.visible, b2.visible);
        }
        kill_all_non_players(w);
    }

    /* ---- EntityDragon glue: potion-style magic reaches attackEntityFrom (no damage); /kill is onKillCommand (dead at
     * once, no dying phase); an overworld dragon has no boss bar (no DragonFightManager) */
    {
        Entity *dr = entity_summon(w, "ender_dragon", 0.5, 120.0, 0.5);
        if (dr) {
            DamageSource m = ds_indirect_magic(NULL, &p->e);
            int r = entity_attack_from(dr, &m, 10.0f);
            BossBarInfo b = entity_boss_bar(w, &p->e);
            entity_attack(dr, DMG_OUT_OF_WORLD, 3.40282347e+38f);
            CHECK("EntityDragon magic ignored, /kill removes at once, no overworld bar", r == 0 && dr->health == 200.0f && dr->isDead && !b.visible,
                  "ret %d health %.1f dead %d bar %d", r, dr->health, dr->isDead, b.visible);
        }
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_passiveB: AbstractHorse family, llama, parrot,
 * bat, polar bear (mobs_passive2.c) */
void horse_set_jump_power(Entity *e, int n);                              /* mobs_passive2.c */
int horse_temper(Entity *e);
const char *parrot_mimic_key_at(int i);
void parrot_set_partying_near(World *w, int x, int y, int z, int playing);

static Entity *pb_mob(World *w, const char *name, double x, double y, double z, int frozen) {
    Entity *e = entity_create_by_name(w, name);   /* no onInitialSpawn: horses would roll a 1-in-5 baby */
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, 0.0f, 0.0f);
    world_add_entity(w, e);
    if (frozen) living_set_base(e, ATTR_MOVEMENT_SPEED, 0.0);
    return e;
}
static void pb_hold(Player *p, ItemStack st) {
    p->current_item = 0;
    stack_free(&p->main[0]);
    p->main[0] = st;
}
static int pb_spits_new(World *w, int *seen, int *nseen) {
    int added = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!entity_is_type(e, "llama_spit")) continue;
        int known = 0;
        for (int k = 0; k < *nseen; k++) if (seen[k] == e->id) known = 1;
        if (!known && *nseen < 64) { seen[(*nseen)++] = e->id; added++; }
    }
    return added;
}

/* keeps a mob on its spot at y 100 for range checks */
static void pin_mob(Entity *e, double x, double z) {
    entity_set_position(e, x, 100.0, z);
    e->motionX = e->motionZ = 0.0;
}

static void test_audit_passiveB(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;

    /* AbstractHorse.setJumpPower: ignored without a saddle; n = 45 -> 0.4f + 0.4f * 45 / 90 = 0.6f, n >= 90 -> 1.0,
     * n >= 0 also rears the horse (makeHorseRear) */
    {
        Entity *h = pb_mob(w, "horse", 10.5, 100.0, 0.5, 1);
        horse_set_jump_power(h, 45);
        float unsaddled = entity_get_float(h, "horse.jump_power", -1.0f);
        entity_set_int(h, "horse.status", 4);   /* saddled */
        horse_set_jump_power(h, 45);
        float half = entity_get_float(h, "horse.jump_power", -1.0f);
        int rear = entity_get_int(h, "horse.rearing", 0);
        horse_set_jump_power(h, 95);
        float full = entity_get_float(h, "horse.jump_power", -1.0f);
        CHECK("passiveB: AbstractHorse.setJumpPower (45 -> 0.6, 95 -> 1, saddle needed, rears)",
              unsaddled == 0.0f && half == 0.4f + 0.4f * 45.0f / 90.0f && full == 1.0f && rear,
              "unsaddled %.3f, 45 -> %.4f, 95 -> %.3f, rearing %d", unsaddled, half, full, rear);
        kill_all_non_players(w);
    }

    /* handleEating: a baby horse fed a hay bale ages 180 s (addGrowth: -24000 + 180 * 20 = -20400) and eats it;
     * an untamed adult fed wheat gains 3 temper; a llama's temper caps at getMaxTemper() 30 */
    {
        Entity *foal = pb_mob(w, "horse", 20.5, 100.0, 0.5, 1);
        ageable_set_growing_age(foal, -24000);
        pb_hold(p, stack_make(170, 1, 0));
        int r = player_interact_entity(p, foal, 0);
        int age = ageable_growing_age(foal);
        CHECK("passiveB: foal eats hay: growingAge -24000 + 180*20", r == 1 && age == -20400 && stack_empty(&p->main[0]),
              "interact %d, age %d, hay left %d", r, age, p->main[0].count);
        Entity *h = pb_mob(w, "horse", 18.5, 100.0, 0.5, 1);
        pb_hold(p, stack_make(296, 1, 0));
        r = player_interact_entity(p, h, 0);
        CHECK("passiveB: untamed horse eats wheat: temper 0 -> 3", r == 1 && horse_temper(h) == 3, "interact %d, temper %d", r, horse_temper(h));
        Entity *l = pb_mob(w, "llama", 16.5, 100.0, 0.5, 1);
        horse_increase_temper(l, 100);
        CHECK("passiveB: llama temper clamps at 30", horse_temper(l) == 30, "temper %d", horse_temper(l));
        kill_all_non_players(w);
    }

    /* ItemStack.interactWithEntity: a named name tag names an untamed horse (it is not made mad / mounted) */
    {
        Entity *h = pb_mob(w, "horse", 20.5, 100.0, 0.5, 1);
        ItemStack tagst = stack_make(421, 1, 0);
        tagst.tag = nbt_new(TAG_COMPOUND, NULL);
        Nbt *disp = nbt_new(TAG_COMPOUND, "display");
        nbt_set_string(disp, "Name", "Spirit");
        nbt_add(tagst.tag, disp);
        pb_hold(p, tagst);
        int r = player_interact_entity(p, h, 0);
        CHECK("passiveB: name tag names an untamed horse (no rear, no mount)",
              r == 1 && h->custom_name && !strcmp(h->custom_name, "Spirit") && !entity_get_int(h, "horse.rearing", 0) && !pe->riding,
              "interact %d, name %s, rearing %d, riding %d", r, h->custom_name ? h->custom_name : "(none)", entity_get_int(h, "horse.rearing", 0), pe->riding != NULL);
        kill_all_non_players(w);
    }

    /* AbstractChestHorse.processInteract ends in mountTo for a llama too (canBeSteered() is false, riding is allowed) */
    {
        Entity *l = pb_mob(w, "llama", 22.5, 100.0, 8.5, 1);
        pb_hold(p, (ItemStack){0});
        int r = player_interact_entity(p, l, 0);
        CHECK("passiveB: empty hand mounts a llama", r == 1 && pe->riding == l, "interact %d, riding llama %d", r, pe->riding == l);
        if (pe->riding) entity_dismount(pe);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* EntityAIMate(horse, 1.0, AbstractHorse.class): a tamed horse and donkey in love breed a mule */
    {
        Entity *h = pb_mob(w, "horse", 0.5, 100.0, -10.5, 0), *d = pb_mob(w, "donkey", 1.5, 100.0, -10.5, 0);
        horse_set_tamed_by(h, pe); horse_set_tamed_by(d, pe);
        h->health = entity_max_health(h); d->health = entity_max_health(d);
        animal_set_in_love(h, pe); animal_set_in_love(d, pe);
        int mules = 0;
        for (int i = 0; i < 200 && !mules; i++) { tick_world(w, p); mules = count_type_live(w, "mule"); }
        CHECK("passiveB: horse x donkey breeds a mule (mate class AbstractHorse)", mules == 1, "mules %d", mules);
        kill_all_non_players(w);
    }

    /* EntitySkeletonHorse.onLivingUpdate: isTrap() && skeletonTrapTime++ >= 18000 -> setDead (17999: alive one tick) */
    {
        Entity *s = pb_mob(w, "skeleton_horse", -10.5, 100.0, -10.5, 1);
        Nbt *t = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(t, TAG_BYTE, "SkeletonTrap", 1);
        nbt_set_int(t, TAG_INT, "SkeletonTrapTime", 17999);
        entity_vt(s)->read_nbt(s, t);
        nbt_free(t);
        tick_world(w, p);
        int alive1 = !dead_or_gone(w, s);
        tick_world(w, p);
        int dead2 = dead_or_gone(w, s);
        CHECK("passiveB: skeleton trap horse despawns at trap time 18000", alive1 && dead2, "after 1 tick alive %d, after 2 dead %d", alive1, dead2);
        kill_all_non_players(w);
    }

    /* EntityPolarBear.onInitialSpawn does not call super: no "Random spawn bonus" follow-range modifier (base 20) */
    {
        Entity *b = entity_summon(w, "polar_bear", 0.5, 100.0, 20.5);
        int mods = b ? b->lv->attr[ATTR_FOLLOW_RANGE].mod_count : -1;
        double fr = b ? entity_attribute(b, ATTR_FOLLOW_RANGE) : 0.0;
        CHECK("passiveB: polar bear onInitialSpawn skips EntityLiving's (no follow range bonus)", mods == 0 && fr == 20.0, "mods %d, follow %.3f", mods, fr);
        kill_all_non_players(w);
    }

    /* EntityPolarBear.AIAttackPlayer: getTargetDistance = 20 * 0.5 = 10 and a cub within grow(8, 4, 8) is required */
    {
        Entity *b = pb_mob(w, "polar_bear", 10.5, 100.0, 20.5, 1), *c = pb_mob(w, "polar_bear", 11.5, 100.0, 20.5, 1);
        ageable_set_growing_age(c, -24000);
        int far = 0, near = 0;
        /* the bears are pinned every tick: wandering would otherwise carry them across the 10 / 8 block limits */
        for (int i = 0; i < 300; i++) { reset_player(p, 25.5, 100.0, 20.5); pin_mob(b, 10.5, 20.5); pin_mob(c, 11.5, 20.5); tick_world(w, p); if (living_attack_target(b) == pe) far = 1; }
        /* AIAttackPlayer tries one tick in targetChance (20), the tasks re-select every third tick, and a failed
         * canEasilyReach waits 10-14 ticks: the time to the first target is random, so this phase may take long */
        for (int i = 0; i < 3000 && !near; i++) { reset_player(p, 16.5, 100.0, 20.5); pin_mob(b, 10.5, 20.5); pin_mob(c, 11.5, 20.5); tick_world(w, p); if (living_attack_target(b) == pe) near = 1; }
        c->isDead = 1;
        world_remove_dead_entities(w);
        entity_vt(b)->set_attack_target(b, NULL);
        int nocub = 0;
        for (int i = 0; i < 300; i++) { reset_player(p, 16.5, 100.0, 20.5); pin_mob(b, 10.5, 20.5); tick_world(w, p); if (living_attack_target(b) == pe) nocub = 1; }
        if (!near)   /* (diagnosis of a rare failure seen only inside full test runs) */
            fprintf(stderr, "diag polar bear: bear %.2f %.2f %.2f dead %d hp %.1f; player %.2f %.2f %.2f type %d dead %d "
                    "invisible %d; world entities %d, time %lld, difficulty %d\n", b->posX, b->posY, b->posZ, b->isDead,
                    b->health, pe->posX, pe->posY, pe->posZ, p->game_type, pe->isDead, pe->invisible,
                    world_entity_count(w), (long long)w->info.world_time, w->info.difficulty);
        CHECK("passiveB: polar bear targets players within 10 only, only with a cub near", !far && near && !nocub,
              "15 blocks %d, 6 blocks %d, 6 blocks without cub %d", far, near, nocub);
        kill_all_non_players(w);
    }

    /* EntityPolarBear.AIHurtByTarget: a hurt cub alerts the adults (setEntityAttackTarget) and drops its own target.
     * The player stands 13 blocks from the adult (outside AIAttackPlayer's 10). */
    {
        Entity *a = pb_mob(w, "polar_bear", 0.5, 100.0, 20.5, 1), *c = pb_mob(w, "polar_bear", 2.5, 100.0, 20.5, 1);
        ageable_set_growing_age(c, -24000);
        /* revengeTimer = ticksExisted: a mob hurt on its first tick matches revengeTimerOld 0 and would not react */
        for (int i = 0; i < 5; i++) { reset_player(p, 13.5, 100.0, 20.5); tick_world(w, p); }
        DamageSource s = ds_player(pe);
        entity_attack_from(c, &s, 1.0f);
        int alerted = 0, cub_target = 0;
        for (int i = 0; i < 6 && !alerted; i++) {
            reset_player(p, 13.5, 100.0, 20.5);
            tick_world(w, p);
            if (living_attack_target(a) == pe) { alerted = 1; cub_target = living_attack_target(c) != NULL; }
        }
        CHECK("passiveB: hurt polar bear cub alerts the adult, keeps no target", alerted && !cub_target, "adult alerted %d, cub target %d", alerted, cub_target);
        kill_all_non_players(w);
    }

    /* EntityLlama.AIDefendTarget: wolves within 40 * 0.25 = 10 blocks, untamed only */
    {
        Entity *l = pb_mob(w, "llama", 0.5, 100.0, 20.5, 1);
        Entity *wf = pb_mob(w, "wolf", 15.5, 100.0, 20.5, 1);
        int far = 0, near = 0, tamed = 0;
        for (int i = 0; i < 300; i++) { tick_world(w, p); if (living_attack_target(l) == wf) far = 1; }
        entity_set_position(wf, 8.5, 100.0, 20.5);
        for (int i = 0; i < 300 && !near; i++) { tick_world(w, p); if (living_attack_target(l) == wf) near = 1; }
        kill_all_non_players(w);
        l = pb_mob(w, "llama", 0.5, 100.0, 20.5, 1);
        wf = pb_mob(w, "wolf", 5.5, 100.0, 20.5, 1);
        tameable_set_tamed_by(wf, pe);
        for (int i = 0; i < 300; i++) { tick_world(w, p); if (living_attack_target(l) == wf) tamed = 1; }
        CHECK("passiveB: llama defends against untamed wolves within 10 blocks", !far && near && !tamed,
              "15 blocks %d, 8 blocks %d, tamed at 5 %d", far, near, tamed);
        kill_all_non_players(w);
    }

    /* EntityLlama.AIHurtByTarget.shouldContinueExecuting: after one spit the task stops (target cleared) */
    {
        Entity *l = pb_mob(w, "llama", 0.5, 100.0, 20.5, 1);
        for (int i = 0; i < 5; i++) { reset_player(p, 6.5, 100.0, 20.5); tick_world(w, p); }
        DamageSource s = ds_player(pe);
        entity_attack_from(l, &s, 1.0f);
        int seen[64], nseen = 0, spits = 0;
        for (int i = 0; i < 200; i++) { reset_player(p, 6.5, 100.0, 20.5); tick_world(w, p); spits += pb_spits_new(w, seen, &nseen); }
        CHECK("passiveB: a hit llama spits back once", spits == 1 && living_attack_target(l) == NULL, "spits %d, target %d", spits, living_attack_target(l) != NULL);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* EntityParrot.getAmbientSound 1-in-1000 imitation: keySet order of Int2ObjectOpenHashMap(32) keyed by EntityList id,
     * computed independently (python: mix = id * 0x9E3779B9, h ^ h >>> 16, & 63, linear probe, top slot first) */
    {
        const char *k0 = parrot_mimic_key_at(0), *k9 = parrot_mimic_key_at(9), *k27 = parrot_mimic_key_at(27), *k28 = parrot_mimic_key_at(28);
        CHECK("passiveB: parrot imitation key order (witch .. blaze@9 .. wither_skeleton@27, 28 keys)",
              k0 && !strcmp(k0, "witch") && k9 && !strcmp(k9, "blaze") && k27 && !strcmp(k27, "wither_skeleton") && !k28,
              "%s / %s / %s / %s", k0 ? k0 : "-", k9 ? k9 : "-", k27 ? k27 : "-", k28 ? k28 : "-");
    }

    /* EntityParrot party: setPartying from a jukebox record; stops when the jukebox is gone */
    {
        world_set_state(w, 5, 100, -5, block_by_name("jukebox")->default_state, 2);
        Entity *pa = pb_mob(w, "parrot", 5.5, 100.0, -3.5, 1);
        parrot_set_partying_near(w, 5, 100, -5, 1);
        tick_world(w, p);
        int party1 = entity_get_int(pa, "parrot.party", 0);
        world_set_air(w, 5, 100, -5);
        tick_world(w, p);
        int party2 = entity_get_int(pa, "parrot.party", 0);
        CHECK("passiveB: parrot dances to a jukebox, stops when it is removed", party1 == 1 && party2 == 0, "party %d then %d", party1, party2);
        kill_all_non_players(w);
    }

    /* EntityBat.updateAITasks: a hanging bat wakes for the nearest non-creative, non-spectator player within 4 */
    {
        world_set_state(w, 0, 104, -12, g_stone, 2);
        Entity *bat = pb_mob(w, "bat", 0.5, 103.1, -11.5, 0);
        player_set_game_type(p, 1);
        int still = 1;
        for (int i = 0; i < 5; i++) { reset_player(p, 0.5, 100.0, -12.5); tick_world(w, p); if (!entity_get_int(bat, "bat.hanging", 0)) still = 0; }
        player_set_game_type(p, 0);
        reset_player(p, 0.5, 100.0, -12.5);
        tick_world(w, p);
        int woke = !entity_get_int(bat, "bat.hanging", 1);
        CHECK("passiveB: hanging bat ignores creative players, wakes for survival", still && woke, "creative: still hanging %d, survival: woke %d", still, woke);
        world_set_air(w, 0, 104, -12);
        kill_all_non_players(w);
    }
    reset_player(p, 24.5, 100.0, 8.5);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ audit_passiveA: mobs_passive.c (pig, cow, mooshroom,
 * sheep, chicken, rabbit, wolf, ocelot), EntityAnimal / EntityAgeable spawn egg, EntityLightningBolt */
int pig_boost(Entity *e);                          /* mobs_passive.c */

static int pA_items(World *w, int id, int meta, int *pickup_delay) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead && e->item.id == id && (meta < 0 || e->item.damage == meta)) {
            n += e->item.count;
            if (pickup_delay) *pickup_delay = e->pickupDelay;
        }
    }
    return n;
}
static void pA_clear(World *w) { kill_all_non_players(w); }
static ItemStack *pA_hold(Player *p, int id, int count, int damage) {
    ItemStack *st = &p->main[p->current_item];
    stack_free(st);
    *st = stack_make(id, count, damage);
    return st;
}
static AITask *pA_task(Entity *e, const char *name) {
    for (int i = 0; i < e->lv->task_count; i++) if (!strcmp(e->lv->tasks[i].cls->name, name)) return &e->lv->tasks[i];
    return NULL;
}
static int pA_nbt_int(Entity *e, const char *key) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    entity_vt(e)->write_nbt(e, t);
    int v = (int)nbt_int(t, key, -12345);
    nbt_free(t);
    return v;
}

static void test_audit_passiveA(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;

    /* ---- EntityAnimal.getYOffset 0.14 (seat height in boats / minecarts) */
    {
        const char *names[] = {"pig", "cow", "mooshroom", "sheep", "chicken", "rabbit", "wolf", "ocelot"};
        int ok = 1;
        for (int i = 0; i < 8; i++) {
            Entity *e = entity_create(w, entity_type_by_name(names[i]));
            if (!e || !entity_vt(e)->y_offset || entity_vt(e)->y_offset(e) != 0.14) ok = 0;
            if (e) entity_free(e);
        }
        CHECK("passiveA: EntityAnimal.getYOffset 0.14 (8 animals)", ok, "%s", ok ? "all 0.14" : "missing");
    }

    /* ---- EntityBoat.updatePassenger: Vec3d(f, 0, 0).rotateYaw(-yaw - PI/2) puts the first of two riders ahead along
     * the boat's facing (yaw 0 faces +z): an animal at f = 0.2 + 0.2, the second at -0.6 + 0.2 */
    {
        Entity *boat = entity_summon(w, "boat", 10.5, 100.0, 2.5);
        Entity *a = entity_summon(w, "pig", 10.5, 100.0, 2.5), *b = entity_summon(w, "pig", 10.5, 100.0, 2.5);
        if (boat && a && b) {
            boat->rotationYaw = 0.0f;
            entity_start_riding(a, boat, 1);
            entity_start_riding(b, boat, 1);
            entity_vt(boat)->update_passenger(boat, a);
            entity_vt(boat)->update_passenger(boat, b);
            CHECK("passiveA: boat seats along the facing (front +z at yaw 0)",
                  fabs(a->posZ - (boat->posZ + 0.4)) < 1e-6 && fabs(b->posZ - (boat->posZ - 0.4)) < 1e-6 && fabs(a->posX - boat->posX) < 1e-6,
                  "front z %+.4f back z %+.4f x %+.4f", a->posZ - boat->posZ, b->posZ - boat->posZ, a->posX - boat->posX);
        } else {
            CHECK("passiveA: boat seats along the facing (front +z at yaw 0)", 0, "could not summon");
        }
        if (a) entity_set_dead(a);
        if (b) entity_set_dead(b);
        if (boat) entity_set_dead(boat);
    }

    /* ---- EntityPig.boost: totalBoostTime = nextInt(841) + 140, only when not boosting. travel with a carrot-on-a-stick
     * rider: boostTime++ then f4 = speed * 0.225f, f4 += f4 * 1.15f * sin(boostTime / total * PI); at boostTime ==
     * total / 2 this is 0.25 * 0.225 * (1 + 1.15 * sin(~PI/2)) */
    {
        Entity *pig = entity_summon(w, "pig", 10.5, 100.0, 2.5);
        jr_seed(&pig->rand, 1234);
        JRandom r; jr_seed(&r, 1234);
        int want_total = jr_next_int_n(&r, 841) + 140;
        int b1 = pig_boost(pig), b2 = pig_boost(pig);
        int total = entity_get_int(pig, "pig.total_boost_time", 0);
        CHECK("passiveA: pig boost 140 + nextInt(841), not while boosting", b1 == 1 && b2 == 0 && total == want_total && total >= 140 && total <= 980,
              "boost %d/%d total %d (want %d)", b1, b2, total, want_total);
        pA_hold(p, 398, 1, 0);
        reset_player(p, 10.5, 100.0, 2.5);
        entity_start_riding(pe, pig, 1);
        entity_set_int(pig, "pig.boost_time", total / 2 - 1);
        entity_vt(pig)->travel(pig, 0.0f, 0.0f, 0.0f);
        int bt = entity_get_int(pig, "pig.boost_time", 0);
        float f4 = (float)0.25 * 0.225f;
        f4 += f4 * 1.15f * mh_sin((float)bt / (float)total * (float)M_PI);
        CHECK("passiveA: pig steering speed with boost (0.225 * (1 + 1.15 sin))", pig->riding == NULL && pe->riding == pig && bt == total / 2 &&
              pig->landMovementFactor == f4 && pig->stepHeight == 1.0f,
              "boostTime %d speed %.9g (want %.9g) step %.2f", bt, pig->landMovementFactor, f4, pig->stepHeight);
        entity_dismount(pe);
        pA_clear(w);
    }

    /* ---- EntityChicken: timeUntilNextEgg = nextInt(6000) + 6000; at 0 an egg drops and the timer re-rolls; babies and
     * jockeys never lay (and do not count down) */
    {
        Entity *c = entity_summon(w, "chicken", 12.5, 100.0, 4.5);
        int t0 = pA_nbt_int(c, "EggLayTime");
        Nbt *t = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(t, TAG_INT, "EggLayTime", 1);
        entity_vt(c)->read_nbt(c, t);
        int before = pA_items(w, 344, -1, NULL);
        entity_vt(c)->living_update(c);
        int eggs = pA_items(w, 344, -1, NULL) - before, t1 = pA_nbt_int(c, "EggLayTime");
        Entity *baby = entity_summon(w, "chicken", 14.5, 100.0, 4.5), *jockey = entity_summon(w, "chicken", 16.5, 100.0, 4.5);
        ageable_set_growing_age(baby, -24000);
        entity_vt(baby)->read_nbt(baby, t);
        Nbt *tj = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(tj, TAG_INT, "EggLayTime", 1);
        nbt_set_int(tj, TAG_BYTE, "IsChickenJockey", 1);
        entity_vt(jockey)->read_nbt(jockey, tj);
        int before2 = pA_items(w, 344, -1, NULL);
        entity_vt(baby)->living_update(baby);
        entity_vt(jockey)->living_update(jockey);
        int eggs2 = pA_items(w, 344, -1, NULL) - before2;
        CHECK("passiveA: chicken egg timer 6000..11999, lays at 0, re-rolls", t0 >= 6000 && t0 <= 11999 && eggs == 1 && t1 >= 6000 && t1 <= 11999,
              "initial %d, eggs %d, next %d", t0, eggs, t1);
        CHECK("passiveA: baby / jockey chicken never lays nor counts down", eggs2 == 0 && pA_nbt_int(baby, "EggLayTime") == 1 &&
              pA_nbt_int(jockey, "EggLayTime") == 1 && entity_vt(jockey)->experience(jockey, pe) == 10,
              "eggs %d, baby timer %d, jockey timer %d", eggs2, pA_nbt_int(baby, "EggLayTime"), pA_nbt_int(jockey, "EggLayTime"));
        nbt_free(t); nbt_free(tj);
        pA_clear(w);
    }

    /* ---- EntityCow milking with a full inventory: shrink the bucket stack, then EntityPlayer.dropItem (delay 40) */
    {
        reset_player(p, 20.5, 100.0, 8.5);
        for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); p->main[i] = stack_make(1, 64, 0); }
        pA_hold(p, 325, 2, 0);
        Entity *cow = entity_summon(w, "cow", 21.5, 100.0, 8.5);
        int r = player_interact_entity(p, cow, 0), delay = -1;
        int milk = pA_items(w, 335, -1, &delay);
        CHECK("passiveA: cow milk with full inventory is tossed (pickup delay 40)", r == 1 && p->main[p->current_item].count == 1 && milk == 1 && delay == 40,
              "r %d buckets %d milk dropped %d delay %d", r, p->main[p->current_item].count, milk, delay);
        for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
        pA_clear(w);
    }

    /* ---- EntityAgeable spawn egg: same class -> named baby; any other egg still consumes the click */
    {
        Entity *cow = entity_summon(w, "cow", 21.5, 100.0, 8.5);
        ItemStack *egg = pA_hold(p, 383, 2, 0);
        egg->tag = nbt_new(TAG_COMPOUND, NULL);
        Nbt *et = nbt_new(TAG_COMPOUND, "EntityTag"); nbt_set_string(et, "id", "minecraft:cow"); nbt_add(egg->tag, et);
        Nbt *disp = nbt_new(TAG_COMPOUND, "display"); nbt_set_string(disp, "Name", "Bessie"); nbt_add(egg->tag, disp);
        int r = player_interact_entity(p, cow, 0);
        Entity *baby = NULL;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e != cow && entity_is_type(e, "cow") && !e->isDead) baby = e;
        }
        CHECK("passiveA: cow spawn egg on a cow -> baby named from the egg", r == 1 && baby && ageable_growing_age(baby) == -24000 &&
              baby->custom_name && !strcmp(baby->custom_name, "Bessie") && p->main[p->current_item].count == 1,
              "r %d baby %d name %s eggs %d", r, baby != NULL, baby && baby->custom_name ? baby->custom_name : "-", p->main[p->current_item].count);
        ItemStack *pegg = pA_hold(p, 383, 1, 0);
        pegg->tag = nbt_new(TAG_COMPOUND, NULL);
        Nbt *pt = nbt_new(TAG_COMPOUND, "EntityTag"); nbt_set_string(pt, "id", "minecraft:pig"); nbt_add(pegg->tag, pt);
        int n_before = count_type_live(w, "pig");
        int r2 = entity_vt(cow)->process_interact(cow, pe, 0);
        CHECK("passiveA: other-class spawn egg on a cow: handled, nothing spawned", r2 == 1 && count_type_live(w, "pig") == n_before &&
              p->main[p->current_item].count == 1, "r %d pigs %d", r2, count_type_live(w, "pig"));
        pA_clear(w);
    }

    /* ---- EntityMooshroom shearing: cow with the same health, 5 red mushrooms (plain new EntityItem: pickup delay 0) */
    {
        Entity *m = entity_summon(w, "mooshroom", 22.5, 100.0, 8.5);
        m->health = 7.0f;
        pA_hold(p, 359, 1, 0);
        int r = player_interact_entity(p, m, 0), delay = -1;
        int shrooms = pA_items(w, 40, -1, &delay);
        Entity *cow = NULL;
        for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (entity_is_type(e, "cow") && !e->isDead) cow = e; }
        CHECK("passiveA: mooshroom shear -> cow (same health) + 5 mushrooms, delay 0", r == 1 && m->isDead && cow && cow->health == 7.0f &&
              shrooms == 5 && delay == 0 && p->main[p->current_item].damage == 1,
              "r %d dead %d cow %d health %.1f mushrooms %d delay %d shears dmg %d", r, m->isDead, cow != NULL, cow ? cow->health : -1.0f,
              shrooms, delay, p->main[p->current_item].damage);
        pA_clear(w);
    }

    /* ---- EntitySheep: shearing drops 1 + nextInt(3) wool of the fleece colour; getRandomSheepColor weights; dye mix */
    {
        Entity *s = entity_summon(w, "sheep", 22.5, 100.0, 8.5);
        entity_set_int(s, "sheep.color", 14);
        jr_seed(&s->rand, 77);
        JRandom r; jr_seed(&r, 77);
        int want = 1 + jr_next_int_n(&r, 3);
        pA_hold(p, 359, 1, 0);
        player_interact_entity(p, s, 0);
        int wool = pA_items(w, 35, 14, NULL);
        player_interact_entity(p, s, 0);
        int wool2 = pA_items(w, 35, 14, NULL);
        CHECK("passiveA: sheep shear 1 + nextInt(3) wool, once", wool == want && wool2 == want && entity_get_int(s, "sheep.sheared", 0) == 1,
              "wool %d (want %d), after 2nd %d", wool, want, wool2);
        /* getRandomSheepColor(world.rand) after EntityLiving.onInitialSpawn (which only uses the entity's rand) */
        int bad = 0, black = 0, pink = 0;
        for (int seed = 0; seed < 400; seed++) {
            Entity *e = entity_create(w, entity_type_by_name("sheep"));
            entity_set_position(e, 22.5, 100.0, 8.5);
            jr_seed(&w->rand, seed);
            JRandom q; jr_seed(&q, seed);
            int n = jr_next_int_n(&q, 100);
            int c = n < 5 ? 15 : n < 10 ? 7 : n < 15 ? 8 : n < 18 ? 12 : (jr_next_int_n(&q, 500) == 0 ? 6 : 0);
            entity_after_spawn_init(e);
            if (entity_get_int(e, "sheep.color", -1) != c) bad++;
            black += c == 15; pink += c == 6;
            entity_free(e);
        }
        CHECK("passiveA: getRandomSheepColor weights (400 seeds)", bad == 0 && black > 0, "%d mismatches, %d black %d pink", bad, black, pink);
        Entity *a = entity_create(w, entity_type_by_name("sheep")), *b = entity_create(w, entity_type_by_name("sheep"));
        entity_set_int(a, "sheep.color", 14); entity_set_int(b, "sheep.color", 0);   /* red + white -> pink (dye 1 + 15 -> 9) */
        Entity *child = entity_vt(a)->create_child(a, b);
        entity_set_int(a, "sheep.color", 11); entity_set_int(b, "sheep.color", 13);   /* blue + green -> cyan (4 + 2 -> 6) */
        Entity *child2 = entity_vt(a)->create_child(a, b);
        CHECK("passiveA: sheep child colour from the dye recipe (pink, cyan)", entity_get_int(child, "sheep.color", -1) == 6 &&
              entity_get_int(child2, "sheep.color", -1) == 9, "%d %d (want 6 9)", entity_get_int(child, "sheep.color", -1),
              entity_get_int(child2, "sheep.color", -1));
        entity_free(a); entity_free(b); entity_free(child); entity_free(child2);
        pA_clear(w);
    }

    /* ---- EntityRabbit */
    {
        /* RabbitMoveHelper.setMoveTo: 1.5 in water, positive speeds remembered as nextJumpSpeed */
        Entity *rb = entity_summon(w, "rabbit", 30.5, 100.0, 20.5);
        rb->inWater = 1;
        living_move_to(rb, 31.0, 100.0, 20.0, 1.0);
        double s1 = rb->lv->move.speed; float n1 = entity_get_float(rb, "rabbit.next_jump_speed", -1.0f);
        rb->inWater = 0;
        living_move_to(rb, 31.0, 100.0, 20.0, 0.6);
        living_move_to(rb, 31.0, 100.0, 20.0, 0.0);
        float n2 = entity_get_float(rb, "rabbit.next_jump_speed", -1.0f);
        CHECK("passiveA: rabbit setMoveTo (water 1.5, nextJumpSpeed keeps last > 0)", s1 == 1.5 && n1 == 1.5f && n2 == (float)0.6 && rb->lv->move.speed == 0.0,
              "water speed %.2f next %.2f then %.2f", s1, n1, n2);

        /* AIRaidFarm: farmland + ripe carrots under the rabbit; eats one age step, then canRaid is cleared (runDelay 10) */
        world_set_state(w, 30, 99, 20, block_by_id(ID_FARMLAND)->default_state, 2);
        world_set_state(w, 30, 100, 20, bs_with(block_by_id(ID_CARROTS)->default_state, &PROP_AGE7, 7), 2);
        AITask *raid = pA_task(rb, "RaidFarm");
        int no_grief = raid ? raid->cls->should_execute(rb, raid) : -1;
        set_rule(w, "mobGriefing", "true");
        if (raid) raid->timer2 = 0;
        int ex = raid ? raid->cls->should_execute(rb, raid) : 0;
        int dest_ok = raid && raid->bx == 30 && raid->by == 99 && raid->bz == 20 && raid->b2;
        if (ex) { raid->cls->start(rb, raid); entity_set_position(rb, 30.5, 100.0, 20.5); raid->cls->update(rb, raid); }
        BState cs = world_get_state(w, 30, 100, 20);
        int age = BS_ID(cs) == ID_CARROTS ? bs_get(cs, &PROP_AGE7) : -1;
        CHECK("passiveA: rabbit AIRaidFarm eats a ripe carrot (age 7 -> 6)", raid && no_grief == 0 && ex && dest_ok && age == 6 &&
              raid->timer2 == 10 && !raid->b2, "task %d nogrief %d exec %d dest %d age %d delay %d", raid != NULL, no_grief, ex, dest_ok, age,
              raid ? raid->timer2 : -1);
        set_rule(w, "mobGriefing", "false");

        /* killer bunny: armor 8, name, 8 damage with the attack sound, extra melee/target tasks */
        Entity *k = entity_summon(w, "rabbit", 26.5, 100.0, 20.5);
        free(k->custom_name); k->custom_name = NULL;
        int ttasks = k->lv->ttask_count;
        entity_set_int(k, "rabbit.type", 99);
        Entity *cow = entity_summon(w, "cow", 27.5, 100.0, 20.5);
        entity_vt(k)->attack_entity_as_mob(k, cow);
        CHECK("passiveA: killer bunny (armor 8, name, 8 damage, 3 target tasks)", entity_attribute(k, ATTR_ARMOR) == 8.0 && k->custom_name &&
              !strcmp(k->custom_name, "The Killer Bunny") && cow->health == 2.0f && k->lv->ttask_count == ttasks + 3,
              "armor %.1f name %s cow %.1f targets %d", entity_attribute(k, ATTR_ARMOR), k->custom_name ? k->custom_name : "-", cow->health,
              k->lv->ttask_count - ttasks);

        /* RabbitTypeData: the first rabbit of a spawner pack rolls the type, the rest copy it and are babies */
        SpawnGroupData pack = {SGD_NONE, 0};
        Entity *r1 = entity_create(w, entity_type_by_name("rabbit")), *r2 = entity_create(w, entity_type_by_name("rabbit"));
        entity_set_position(r1, 20.5, 100.0, 20.5); entity_set_position(r2, 20.5, 100.0, 20.5);
        entity_after_spawn_init_group(r1, &pack);
        entity_set_int(r2, "rabbit.type", (entity_get_int(r1, "rabbit.type", 0) + 1) % 6);
        entity_after_spawn_init_group(r2, &pack);
        int slot = pack.kind == SGD_RABBIT ? pack.value : -1;
        CHECK("passiveA: rabbit spawn pack shares the type, later ones are babies", slot == entity_get_int(r1, "rabbit.type", -1) &&
              entity_get_int(r2, "rabbit.type", -2) == slot && ageable_growing_age(r1) == 0 && ageable_growing_age(r2) == -24000,
              "slot %d types %d %d ages %d %d", slot, entity_get_int(r1, "rabbit.type", -1), entity_get_int(r2, "rabbit.type", -1),
              ageable_growing_age(r1), ageable_growing_age(r2));
        entity_free(r1); entity_free(r2);
        pA_clear(w);
    }

    /* ---- EntityWolf */
    {
        reset_player(p, 24.5, 100.0, 8.5);
        Entity *wolf = entity_summon(w, "wolf", 25.5, 100.0, 8.5);
        float dh0 = entity_get_float(wolf, "wolf.data_health", -1.0f);
        /* taming: bone shrinks first, then rand.nextInt(3) == 0 tames (seed chosen so the first roll fails, second hits).
         * The failed try's playTameEffect(false) draws its seven smokes from the wolf's Random on the server too (three
         * gaussians and three floats each) before the second roll, as vanilla's does - and in this world, which no server
         * owns, setEntityState(6) runs handleStatusUpdate in place, whose seven come from the same Random. */
        int seed = 0;
        for (int s = 1; s < 1000 && !seed; s++) {
            JRandom q; jr_seed(&q, s);
            if (jr_next_int_n(&q, 3) == 0) continue;
            for (int i = 0; i < 14; i++) {
                jr_next_gaussian(&q); jr_next_gaussian(&q); jr_next_gaussian(&q);
                jr_next_float(&q); jr_next_float(&q); jr_next_float(&q);
            }
            if (jr_next_int_n(&q, 3) == 0) seed = s;
        }
        jr_seed(&wolf->rand, seed);
        pA_hold(p, 352, 5, 0);
        player_interact_entity(p, wolf, 0);
        int tamed1 = wolf->lv->tamed;
        player_interact_entity(p, wolf, 0);
        CHECK("passiveA: wolf tames on rand.nextInt(3) == 0 (20 hp, sitting, bone used each try)", !tamed1 && wolf->lv->tamed &&
              tameable_owner(wolf) == pe && entity_max_health(wolf) == 20.0f && wolf->health == 20.0f && wolf->lv->ai_sit_flag &&
              p->main[p->current_item].count == 3 && dh0 == 1.0f,
              "first %d then %d max %.0f hp %.0f sit %d bones %d dataHealth0 %.1f", tamed1, wolf->lv->tamed, entity_max_health(wolf), wolf->health,
              wolf->lv->ai_sit_flag, p->main[p->current_item].count, dh0);
        /* collar dye: dye damage 4 (lapis) -> BLUE (meta 11), NBT CollarColor stores the dye damage; out of range -> black */
        pA_hold(p, 351, 2, 4);
        player_interact_entity(p, wolf, 0);
        int collar = entity_get_int(wolf, "wolf.collar", -1), nbt_collar = pA_nbt_int(wolf, "CollarColor");
        Nbt *t = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(t, TAG_BYTE, "CollarColor", 20);
        entity_vt(wolf)->read_nbt(wolf, t);
        nbt_free(t);
        CHECK("passiveA: wolf collar dye (blue: meta 11, NBT 4; byte 20 -> black)", collar == 11 && nbt_collar == 4 && p->main[p->current_item].count == 1 &&
              entity_get_int(wolf, "wolf.collar", -1) == 15, "collar %d nbt %d dye left %d bad-byte collar %d", collar, nbt_collar,
              p->main[p->current_item].count, entity_get_int(wolf, "wolf.collar", -1));
        /* tail: tamed (0.55 - (maxHealth - dataHealth) * 0.02) * PI */
        entity_set_float(wolf, "wolf.data_health", 14.0f);
        float tail = entity_get_float(wolf, "wolf.tail_rotation", 0.0f), want_tail = (0.55f - (20.0f - 14.0f) * 0.02f) * (float)M_PI;
        CHECK("passiveA: tamed wolf tail from DATA_HEALTH", tail == want_tail, "%.9g (want %.9g)", tail, want_tail);
        /* damage: attackEntityAsMob (int) ATTACK_DAMAGE 4; hurt by a non-player, non-arrow source: (f + 1) / 2 */
        Entity *cow = entity_summon(w, "cow", 26.5, 100.0, 8.5);
        entity_vt(wolf)->attack_entity_as_mob(wolf, cow);
        Entity *z = entity_summon(w, "zombie", 26.5, 100.0, 10.5);
        DamageSource ds = ds_mob(z);
        wolf->hurtResistantTime = 0;
        entity_attack_from(wolf, &ds, 5.0f);
        CHECK("passiveA: wolf bite 4, mob hit (5 + 1) / 2 = 3", cow->health == 6.0f && wolf->health == 17.0f, "cow %.1f wolf %.1f", cow->health, wolf->health);
        /* shouldAttackEntity: players are fair game without scoreboard teams; angry wolves cannot be leashed */
        int sa = entity_vt(wolf)->should_attack_entity(wolf, pe, pe);
        Entity *wild = entity_summon(w, "wolf", 20.5, 100.0, 12.5);
        int leash_calm = entity_vt(wild)->can_be_leashed(wild, pe);
        entity_set_int(wild, "wolf.angry", 1);
        int leash_angry = entity_vt(wild)->can_be_leashed(wild, pe);
        CHECK("passiveA: wolf shouldAttackEntity(player) true, angry wolf not leashable", sa == 1 && leash_calm == 1 && leash_angry == 0,
              "attack %d leash %d/%d", sa, leash_calm, leash_angry);
        pA_clear(w);
    }

    /* ---- EntityOcelot: fish taming only while the tempt task runs and the player is within 3 blocks; cat type 1..3 */
    {
        reset_player(p, 24.5, 100.0, 8.5);
        Entity *oc = entity_summon(w, "ocelot", 25.5, 100.0, 8.5);
        pA_hold(p, 349, 5, 0);
        int r_idle = player_interact_entity(p, oc, 0);
        int fish_idle = p->main[p->current_item].count;
        AITask *tt = ai_find(oc, &AI_TEMPT, 0);
        if (tt) tt->state = 1;
        int seed = 0;
        for (int s = 1; s < 1000 && !seed; s++) { JRandom q; jr_seed(&q, s); if (jr_next_int_n(&q, 3) == 0) seed = s; }
        jr_seed(&oc->rand, seed);
        int r = player_interact_entity(p, oc, 0);
        int type = entity_get_int(oc, "cat.type", 0);
        /* not tempted: falls through to EntityAnimal.processInteract, where fish is the breeding item (love mode) */
        CHECK("passiveA: ocelot tames with fish during tempt (1 in 3), cat type 1..3", r_idle == 1 && fish_idle == 4 && r == 1 && oc->lv->tamed &&
              type >= 1 && type <= 3 && oc->lv->ai_sit_flag && p->main[p->current_item].count == 3 && !ai_find(oc, &AI_AVOID_ENTITY, 0),
              "idle %d/%d tamed %d type %d sit %d fish %d avoid-task %d", r_idle, fish_idle, oc->lv->tamed, type, oc->lv->ai_sit_flag,
              p->main[p->current_item].count, ai_find(oc, &AI_AVOID_ENTITY, 0) != NULL);
        pA_clear(w);
    }

    /* ---- EntityLightningBolt: a pig inside the strike box becomes a zombie pigman with a golden sword */
    {
        Entity *pig = entity_summon(w, "pig", 5.5, 100.0, 20.5);
        free(pig->custom_name); pig->custom_name = xstrdup("Porky");
        Entity *bolt = world_spawn_lightning(w, 5.5, 100.0, 21.5, 0);
        if (bolt) entity_vt(bolt)->tick(bolt);   /* state 2 -> 1: thunder, then the entity pass */
        Entity *pz = NULL;
        for (int i = 0; i < world_entity_count(w); i++) { Entity *e = world_entity_at(w, i); if (entity_is_type(e, "zombie_pigman") && !e->isDead) pz = e; }
        const ItemStack *sw = pz ? entity_equipment(pz, EQ_MAINHAND) : NULL;
        CHECK("passiveA: lightning turns a pig into a named zombie pigman with a golden sword", bolt && pig->isDead && pz && sw && sw->id == 283 &&
              pz->custom_name && !strcmp(pz->custom_name, "Porky"), "bolt %d pig dead %d pigman %d sword %d", bolt != NULL, pig->isDead, pz != NULL,
              sw ? sw->id : -1);
        for (int x = 3; x <= 8; x++) for (int y = 99; y <= 102; y++) for (int z = 18; z <= 24; z++)
            if (BS_ID(world_get_state(w, x, y, z)) == ID_FIRE) world_set_air(w, x, y, z);
        pA_clear(w);
    }

    stack_free(&p->main[p->current_item]);
    memset(&p->main[p->current_item], 0, sizeof p->main[p->current_item]);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ hooks: cross-file integration items */
int  player_try_sleep(Entity *player, int x, int y, int z);                    /* glue.c: SleepResult ordinal */
void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
Entity *throwable_create(World *w, const char *name, Entity *thrower);        /* projectiles.c */
int  end_gateway_teleport_entity(World *w, int x, int y, int z, Entity *e);  /* end_gateway.c */
Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
extern int (*g_structure_block_action)(World *w, int x, int y, int z, int action);   /* gui.h */
void stats_reset(void);
int  stat_get(const char *name);

static int has_effect(const Entity *e, int potion) {
    for (int i = 0; e->lv && i < e->lv->effect_count; i++) if (e->lv->effects[i].potion == potion) return 1;
    return 0;
}

static Entity *pack_spawn(World *w, const char *name, double x, double z, SpawnGroupData *g) {
    Entity *e = entity_create(w, entity_type_by_name(name));
    entity_set_location_and_angles(e, x, 100.0, z, 0.0f, 0.0f);
    entity_after_spawn_init_group(e, g);
    return world_add_entity(w, e);
}

static void test_hooks(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;

    /* ---- IEntityLivingData per WorldEntitySpawner pack */
    {
        SpawnGroupData g = {SGD_NONE, 0};
        Entity *z1 = pack_spawn(w, "zombie", 10.5, 2.5, &g);
        int first_child = entity_vt(z1)->is_child(z1);
        int same = g.kind == SGD_ZOMBIE && g.value == first_child;
        g.value = 1;   /* a pack whose first zombie rolled the 5 % child */
        Entity *z2 = pack_spawn(w, "zombie", 12.5, 2.5, &g), *z3 = pack_spawn(w, "husk", 14.5, 2.5, &g);
        CHECK("hooks: zombie GroupData isChild shared by the pack", same && entity_vt(z2)->is_child(z2) && entity_vt(z3)->is_child(z3),
              "kind %d first %d later %d %d", g.kind, first_child, entity_vt(z2)->is_child(z2), entity_vt(z3)->is_child(z3));
        Entity *z4 = entity_summon(w, "zombie", 16.5, 100.0, 2.5);
        CHECK("hooks: summoned zombie gets null data (own roll)", z4 && entity_spawn_group() == NULL, "group %p", (void *)entity_spawn_group());

        SpawnGroupData sg = {SGD_SPIDER, EFF_SPEED};
        Entity *sp = pack_spawn(w, "spider", 18.5, 2.5, &sg);
        CHECK("hooks: spider GroupData effect applied to every pack member", has_effect(sp, EFF_SPEED), "speed %d", has_effect(sp, EFF_SPEED));

        SpawnGroupData hg = {SGD_NONE, 0};
        Entity *h1 = pack_spawn(w, "horse", 20.5, 4.5, &hg), *h2 = pack_spawn(w, "horse", 22.5, 4.5, &hg),
               *h3 = pack_spawn(w, "horse", 24.5, 4.5, &hg);
        int v1 = entity_get_int(h1, "horse.variant", -1), v2 = entity_get_int(h2, "horse.variant", -1), v3 = entity_get_int(h3, "horse.variant", -1);
        CHECK("hooks: horse pack shares the base colour", hg.kind == SGD_HORSE && (v1 & 0xFF) == hg.value && (v2 & 0xFF) == hg.value &&
              (v3 & 0xFF) == hg.value, "pack %d variants %x %x %x", hg.value, v1, v2, v3);

        SpawnGroupData lg = {SGD_NONE, 0};
        Entity *l1 = pack_spawn(w, "llama", 20.5, 8.5, &lg), *l2 = pack_spawn(w, "llama", 22.5, 8.5, &lg);
        CHECK("hooks: llama pack shares the variant", lg.kind == SGD_LLAMA && entity_get_int(l1, "llama.variant", -1) == lg.value &&
              entity_get_int(l2, "llama.variant", -1) == lg.value, "pack %d variants %d %d", lg.value,
              entity_get_int(l1, "llama.variant", -1), entity_get_int(l2, "llama.variant", -1));

        SpawnGroupData bg = {SGD_NONE, 0};
        Entity *b1 = pack_spawn(w, "polar_bear", 20.5, 12.5, &bg), *b2 = pack_spawn(w, "polar_bear", 23.5, 12.5, &bg);
        CHECK("hooks: polar bear pack: first adult (madeParent), second a cub", ageable_growing_age(b1) == 0 && ageable_growing_age(b2) == -24000,
              "ages %d %d", ageable_growing_age(b1), ageable_growing_age(b2));
        Entity *b3 = entity_summon(w, "polar_bear", 26.5, 100.0, 12.5);
        CHECK("hooks: summoned polar bear (null data) is adult", ageable_growing_age(b3) == 0, "age %d", ageable_growing_age(b3));
        kill_all_non_players(w);
    }

    /* ---- EntityPlayer.trySleep: EntityMob within 8/5/8 of the bed -> NOT_SAFE (5); a calm pigman does not count */
    {
        int64_t t0 = w->info.world_time;
        w->info.world_time = 18000;
        world_calculate_skylight_subtracted(w, 1.0f);
        reset_player(p, 20.5, 100.0, 20.5);
        Entity *pig = entity_summon(w, "zombie_pigman", 26.5, 100.0, 20.5);
        int r_calm = player_try_sleep(&p->e, 20, 100, 20);
        p->sleeping = 0;
        reset_player(p, 20.5, 100.0, 20.5);
        DamageSource hit = ds_player(&p->e);
        entity_attack_from(pig, &hit, 1.0f);   /* EntityPigZombie.attackEntityFrom by a player: becomeAngryAt */
        int r_angry = pig && entity_get_int(pig, "pigman.anger", 0) > 0 ? player_try_sleep(&p->e, 20, 100, 20) : -1;
        kill_all_non_players(w);
        Entity *zb = entity_summon(w, "zombie", 27.5, 104.0, 27.5);   /* box reaches x/z 28 and y 105 */
        int r_zombie = player_try_sleep(&p->e, 20, 100, 20);
        kill_all_non_players(w);
        Entity *sl = entity_summon(w, "slime", 22.5, 100.0, 20.5);    /* IMob but not EntityMob */
        int r_slime = player_try_sleep(&p->e, 20, 100, 20);
        p->sleeping = 0;
        CHECK("hooks: trySleep NOT_SAFE for a zombie / an angry pigman, not a calm pigman or a slime",
              r_calm == 0 && r_angry == 5 && zb && r_zombie == 5 && sl && r_slime == 0,
              "calm %d angry %d zombie %d slime %d", r_calm, r_angry, r_zombie, r_slime);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
        w->info.world_time = t0;
        world_calculate_skylight_subtracted(w, 1.0f);
    }

    /* ---- EntityDamageSource.isDifficultyScaled: the (immediate) damage source entity is a non-player living */
    {
        Entity *sk = entity_summon(w, "skeleton", 30.5, 100.0, 4.5), *zb = entity_summon(w, "zombie", 32.5, 100.0, 4.5);
        Entity *gu = entity_summon(w, "guardian", 34.5, 100.0, 4.5);
        Entity *arrow = entity_create(w, entity_type_by_name("arrow"));
        DamageSource a = ds_arrow(arrow, sk), m = ds_mob(zb), g = ds_indirect_magic(gu, gu), fb = ds_fireball(arrow, sk);
        DamageSource ep = ds_explosion(&p->e), ez = ds_explosion(zb), en = ds_explosion(NULL), pl = ds_player(&p->e);
        int ok = !(a.flags & DS_DIFFICULTY_SCALED) && (m.flags & DS_DIFFICULTY_SCALED) && (g.flags & DS_DIFFICULTY_SCALED) &&
                 !(fb.flags & DS_DIFFICULTY_SCALED) && !(ep.flags & DS_DIFFICULTY_SCALED) && (ez.flags & DS_DIFFICULTY_SCALED) &&
                 (en.flags & DS_DIFFICULTY_SCALED) && !(pl.flags & DS_DIFFICULTY_SCALED);
        CHECK("hooks: difficulty scaling: mob / guardian beam / mob and plain explosions only", ok, "arrow %d mob %d beam %d fireball %d "
              "expl(player) %d expl(zombie) %d expl %d", !!(a.flags & DS_DIFFICULTY_SCALED), !!(m.flags & DS_DIFFICULTY_SCALED),
              !!(g.flags & DS_DIFFICULTY_SCALED), !!(fb.flags & DS_DIFFICULTY_SCALED), !!(ep.flags & DS_DIFFICULTY_SCALED),
              !!(ez.flags & DS_DIFFICULTY_SCALED), !!(en.flags & DS_DIFFICULTY_SCALED));
        /* hard: an arrow does its raw damage, a zombie hit is x1.5 */
        w->info.difficulty = 3;
        reset_player(p, 24.5, 100.0, 8.5);
        entity_attack_from(&p->e, &a, 4.0f);
        float after_arrow = p->e.health;
        reset_player(p, 24.5, 100.0, 8.5);
        entity_attack_from(&p->e, &m, 4.0f);
        float after_mob = p->e.health;
        w->info.difficulty = 2;
        CHECK("hooks: hard difficulty: arrow 4 -> 4, zombie 4 -> 6", after_arrow == 16.0f && after_mob == 14.0f,
              "health after arrow %.2f, after zombie %.2f", after_arrow, after_mob);
        entity_free(arrow);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* ---- creeper explosion kills: "explosion.player" names the creeper (causeExplosionDamage(explosion)) */
    {
        i18n_load("en_us");
        combat_set_player_name("Steve");
        reset_player(p, 24.5, 100.0, 8.5);
        p->e.ticksExisted += 400;
        combat_tracker_tick(&p->e);
        Entity *cr = entity_summon(w, "creeper", 25.5, 100.0, 8.5);
        p->e.health = 1.0f;
        world_new_explosion(w, cr, cr->posX, cr->posY, cr->posZ, 3.0f, 0, 0);
        char msg[256];
        death_text(p, msg, sizeof msg);
        CHECK("hooks: death message: blown up by Creeper", !strcmp(msg, "Steve was blown up by Creeper"), "'%s'", msg);
        /* llama spit: indirect "mob" source named after the llama */
        reset_player(p, 24.5, 100.0, 8.5);
        p->e.ticksExisted += 400;
        combat_tracker_tick(&p->e);
        Entity *ll = entity_summon(w, "llama", 28.5, 100.0, 8.5), *spit = entity_create(w, entity_type_by_name("llama_spit"));
        DamageSource sp = {DMG_SPIT, "mob", spit, ll, DS_PROJECTILE, 0.1f};
        p->e.health = 1.0f;
        entity_attack_from(&p->e, &sp, 1.0f);
        death_text(p, msg, sizeof msg);
        CHECK("hooks: death message: llama spit names the llama", !strcmp(msg, "Steve was slain by Llama"), "'%s'", msg);
        if (spit) entity_free(spit);
        combat_clear_death_message(&p->e);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* ---- stat.damageDealt (melee: round((before - after) * 10)) and stat.damageTaken */
    {
        stats_reset();
        reset_player(p, 24.5, 100.0, 8.5);
        p->ticks_since_last_swing = 100;
        Entity *cow = entity_summon(w, "cow", 25.5, 100.0, 8.5);
        float before = cow->health;
        player_attack_entity(p, cow);
        int dealt = (int)floorf((before - cow->health) * 10.0f + 0.5f);
        Entity *zb = entity_summon(w, "zombie", 23.5, 100.0, 8.5);
        living_set_slot(zb, EQ_MAINHAND, (ItemStack){0});
        float hp = p->e.health;
        living_attack_entity_as_mob(zb, &p->e);
        int taken = (int)floorf((hp - p->e.health) * 10.0f + 0.5f);
        CHECK("hooks: stat.damageDealt / stat.damageTaken in tenths", dealt > 0 && stat_get("stat.damageDealt") == dealt &&
              taken > 0 && stat_get("stat.damageTaken") == taken, "dealt %d (stat %d) taken %d (stat %d)", dealt,
              stat_get("stat.damageDealt"), taken, stat_get("stat.damageTaken"));
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* ---- EntityOcelot.getName: a tamed ocelot is a Cat */
    {
        Entity *oc = entity_summon(w, "ocelot", 26.5, 100.0, 4.5);
        char wild[64], tame[64];
        entity_display_name(oc, wild, sizeof wild);
        tameable_set_tamed_by(oc, &p->e);
        entity_display_name(oc, tame, sizeof tame);
        CHECK("hooks: tamed ocelot is called Cat", !strcmp(wild, "Ocelot") && !strcmp(tame, "Cat"), "'%s' -> '%s'", wild, tame);
        kill_all_non_players(w);
    }

    /* ---- EntityWitherSkull.getExplosionResistance: a blue skull's explosion breaks obsidian, a black one does not */
    {
        int bx = 30, by = 101, bz = 30;
        world_set_state(w, bx + 1, by, bz, block_by_id(ID_OBSIDIAN)->default_state, 2);
        Entity *sk = entity_create(w, entity_type_by_name("wither_skull"));
        entity_set_position(sk, bx + 0.5, by + 0.5, bz + 0.5);
        world_new_explosion(w, sk, bx + 0.5, by + 0.5, bz + 0.5, 1.0f, 0, 1);
        int black = BS_ID(world_get_state(w, bx + 1, by, bz));
        entity_set_int(sk, "wither_skull.invulnerable", 1);
        world_new_explosion(w, sk, bx + 0.5, by + 0.5, bz + 0.5, 1.0f, 0, 1);
        int blue = BS_ID(world_get_state(w, bx + 1, by, bz));
        CHECK("hooks: blue wither skull caps resistance at 0.8 (obsidian breaks)", black == ID_OBSIDIAN && blue == 0,
              "after black %d, after blue %d", black, blue);
        world_set_air(w, bx + 1, by, bz);
        entity_free(sk);
        kill_all_non_players(w);
    }

    /* ---- TALKED_TO_VILLAGER: main hand only, counted once per interaction (not again when the trade GUI opens) */
    {
        stats_reset();
        Entity *v = entity_summon(w, "villager", 26.5, 100.0, 6.5);
        villager_set_profession(v, 0);
        reset_player(p, 25.5, 100.0, 6.5);
        entity_vt(v)->process_interact(v, &p->e, 0);
        villager_set_customer(v, NULL);
        entity_vt(v)->process_interact(v, &p->e, 1);
        villager_set_customer(v, NULL);
        CHECK("hooks: stat.talkedToVillager +1 for the main hand only", stat_get("stat.talkedToVillager") == 1, "stat %d",
              stat_get("stat.talkedToVillager"));
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* ---- EntityArmorStand.onStruckByLightning is empty; EntityAnimal.getYOffset 0.14 for horses, llamas, parrots, bears */
    {
        Entity *st = entity_summon(w, "armor_stand", 26.5, 100.0, 2.5);
        entity_vt(st)->on_struck_by_lightning(st, NULL);
        CHECK("hooks: armor stand survives lightning", !st->isDead && st->fire <= 0, "dead %d fire %d", st->isDead, st->fire);
        const char *names[] = {"horse", "donkey", "llama", "parrot", "polar_bear", "skeleton_horse"};
        int ok = 1;
        for (int i = 0; i < 6; i++) {
            Entity *e = entity_create(w, entity_type_by_name(names[i]));
            if (!e || !entity_vt(e)->y_offset || entity_vt(e)->y_offset(e) != 0.14) ok = 0;
            if (e) entity_free(e);
        }
        CHECK("hooks: EntityAnimal.getYOffset 0.14 for horses, llamas, parrots, polar bears", ok, "%s", ok ? "all 0.14" : "missing");
        kill_all_non_players(w);
    }

    /* ---- per-player village reputation keyed by UUID; golems target a player whose reputation is too low */
    {
        Village v;
        memset(&v, 0, sizeof v);
        int a = village_modify_reputation(&v, &p->e, -20), b = village_modify_reputation(&v, &p->e, -20);
        village_set_default_reputation(&v, 5);
        Entity *g = entity_summon(w, "villager_golem", 26.5, 100.0, 10.5);
        Entity *target = village_nearest_target_player(&v, g);
        CHECK("hooks: village reputation clamps at -30, setDefault adds to every entry, too low -> golem target",
              a == -20 && b == -30 && village_reputation(&v, &p->e) == -25 && village_reputation_too_low(&v, &p->e) &&
              target == &p->e, "%d %d %d target %p", a, b, village_reputation(&v, &p->e), (void *)target);
        free(v.reps);
        kill_all_non_players(w);
    }

    /* ---- TileEntityEndGateway.teleportEntity for an ender pearl's thrower */
    {
        int gx = 40, gy = 101, gz = 40;
        world_set_state(w, gx, gy, gz, block_by_id(ID_END_GATEWAY)->default_state, 2);
        Nbt *t = tile_get_or_create(w, gx, gy, gz);
        Nbt *ep = nbt_new(TAG_COMPOUND, "ExitPortal");
        nbt_set_int(ep, TAG_INT, "X", 10); nbt_set_int(ep, TAG_INT, "Y", 110); nbt_set_int(ep, TAG_INT, "Z", 10);
        nbt_add(t, ep);
        nbt_set_int(t, TAG_BYTE, "ExactTeleport", 1);
        reset_player(p, gx + 0.5, 100.0, gz - 4.5);
        Entity *pearl = throwable_create(w, "ender_pearl", &p->e);
        entity_set_location_and_angles(pearl, gx + 0.5, gy + 0.5, gz - 1.5, 0.0f, 0.0f);
        pearl->motionZ = 1.0;
        world_add_entity(w, pearl);
        for (int i = 0; i < 3 && !pearl->isDead; i++) entity_vt(pearl)->tick(pearl);
        int moved = fabs(p->e.posX - 10.5) < 0.01 && fabs(p->e.posY - 110.5) < 0.01 && fabs(p->e.posZ - 10.5) < 0.01;
        int again = end_gateway_teleport_entity(w, gx, gy, gz, &p->e);   /* cooling down now */
        CHECK("hooks: pearl into an end gateway teleports the thrower (then the gateway cools down)", pearl->isDead && moved && !again,
              "pearl dead %d player %.1f %.1f %.1f again %d", pearl->isDead, p->e.posX, p->e.posY, p->e.posZ, again);
        world_set_air(w, gx, gy, gz);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* ---- EntityPlayer.canUseCommandBlock (creative + cheats) for command blocks, structure blocks, command carts */
    {
        int cx = 44, cy = 101, cz = 44;
        world_set_state(w, cx, cy, cz, block_by_id(137)->default_state, 2);
        const Block *cb = block_by_id(137);
        int allow = w->info.allow_commands;
        player_set_game_type(p, 1);
        w->info.allow_commands = 0;
        int no_cheats = cb->cls->on_activated(cb, w, cx, cy, cz, world_get_state(w, cx, cy, cz), &p->e, 0, FACE_UP, 0.5f, 1.0f, 0.5f);
        w->info.allow_commands = 1;
        int cheats = cb->cls->on_activated(cb, w, cx, cy, cz, world_get_state(w, cx, cy, cz), &p->e, 0, FACE_UP, 0.5f, 1.0f, 0.5f);
        player_set_game_type(p, 0);
        int survival = cb->cls->on_activated(cb, w, cx, cy, cz, world_get_state(w, cx, cy, cz), &p->e, 0, FACE_UP, 0.5f, 1.0f, 0.5f);
        w->info.allow_commands = allow;
        CHECK("hooks: command block GUI needs creative and cheats", !no_cheats && cheats && !survival, "%d %d %d", no_cheats, cheats, survival);
        world_set_air(w, cx, cy, cz);
    }

    /* ---- TileEntityStructure: redstone SAVE into the template cache, LOAD (prepare, then place), DETECT with corners */
    {
        int sx = 50, sy = 101, sz = 50;
        const Block *sb = block_by_id(255);
        world_set_state(w, sx, sy, sz, sb->cls->state_from_meta(sb, 0), 2);
        Nbt *t = tile_get_or_create(w, sx, sy, sz);
        nbt_set_string(t, "name", "hooktest");
        nbt_set_string(t, "mode", "SAVE");
        nbt_set_int(t, TAG_INT, "posX", 1); nbt_set_int(t, TAG_INT, "posY", 0); nbt_set_int(t, TAG_INT, "posZ", 0);
        nbt_set_int(t, TAG_INT, "sizeX", 2); nbt_set_int(t, TAG_INT, "sizeY", 1); nbt_set_int(t, TAG_INT, "sizeZ", 1);
        world_set_state(w, sx + 1, sy, sz, g_stone, 2);
        world_set_state(w, sx + 2, sy, sz, block_by_id(20)->default_state, 2);
        world_set_state(w, sx - 1, sy, sz, block_by_id(152)->default_state, SET_DEFAULT);   /* rising edge: save(false) */
        world_set_air(w, sx - 1, sy, sz);
        int lx = sx, ly = sy, lz = sz + 4;
        world_set_state(w, lx, ly, lz, sb->cls->state_from_meta(sb, 1), 2);
        Nbt *lt = tile_get_or_create(w, lx, ly, lz);
        nbt_set_string(lt, "name", "hooktest");
        nbt_set_string(lt, "mode", "LOAD");
        nbt_set_int(lt, TAG_INT, "posX", 1); nbt_set_int(lt, TAG_INT, "posY", 0); nbt_set_int(lt, TAG_INT, "posZ", 0);
        int r1 = g_structure_block_action(w, lx, ly, lz, 3);
        int size_x = (int)nbt_int(tile_get(w, lx, ly, lz), "sizeX", -1);
        int r2 = g_structure_block_action(w, lx, ly, lz, 3);
        int b1 = BS_ID(world_get_state(w, lx + 1, ly, lz)), b2 = BS_ID(world_get_state(w, lx + 2, ly, lz));
        CHECK("hooks: structure block redstone SAVE -> LOAD prepares the size, then places the blocks",
              r1 == -1 && size_x == 2 && r2 == 1 && b1 == 1 && b2 == 20, "load %d (size %d) then %d, blocks %d %d", r1, size_x, r2, b1, b2);
        /* DETECT: a SAVE block and one CORNER block with the same name span position (1,1,1) size (2,2,2) */
        int dx = 60, dy = 101, dz = 60;
        world_set_state(w, dx, dy, dz, sb->cls->state_from_meta(sb, 0), 2);
        Nbt *dt = tile_get_or_create(w, dx, dy, dz);
        nbt_set_string(dt, "name", "box"); nbt_set_string(dt, "mode", "SAVE");
        world_set_state(w, dx + 3, dy + 3, dz + 3, sb->cls->state_from_meta(sb, 2), 2);
        Nbt *ct = tile_get_or_create(w, dx + 3, dy + 3, dz + 3);
        nbt_set_string(ct, "name", "box"); nbt_set_string(ct, "mode", "CORNER");
        int det = g_structure_block_action(w, dx, dy, dz, 4);
        dt = tile_get(w, dx, dy, dz);
        CHECK("hooks: structure block DETECT from a corner block", det == 1 && nbt_int(dt, "posX", 0) == 1 && nbt_int(dt, "posY", 0) == 1 &&
              nbt_int(dt, "sizeX", 0) == 2 && nbt_int(dt, "sizeY", 0) == 2 && nbt_int(dt, "sizeZ", 0) == 2, "detect %d pos %d size %d %d %d", det,
              (int)nbt_int(dt, "posX", 0), (int)nbt_int(dt, "sizeX", 0), (int)nbt_int(dt, "sizeY", 0), (int)nbt_int(dt, "sizeZ", 0));
        int cleanup[][3] = {{sx, sy, sz}, {sx + 1, sy, sz}, {sx + 2, sy, sz}, {lx, ly, lz}, {lx + 1, ly, lz}, {lx + 2, ly, lz},
                            {dx, dy, dz}, {dx + 3, dy + 3, dz + 3}};
        for (int i = 0; i < 8; i++) world_set_air(w, cleanup[i][0], cleanup[i][1], cleanup[i][2]);
    }

    /* ---- EntityEvokerFangs client side (entity_net.c): status 4 and the client lifeTicks countdown */
    {
        Entity *f = entity_create(w, entity_type_by_name("evocation_fangs"));
        entity_set_int(f, "fangs.client_side_attack_started", 1);
        entity_set_int(f, "fangs.client_tick", 1);
        CHECK("hooks: fangs client state via set_int", entity_get_int(f, "fangs.client_side_attack_started", 0) == 1 &&
              entity_get_int(f, "fangs.lifetime", 0) == 21, "started %d life %d", entity_get_int(f, "fangs.client_side_attack_started", 0),
              entity_get_int(f, "fangs.lifetime", 0));
        entity_free(f);
    }

    /* ---- potion attribute modifiers are server side only (a client gets SPacketEntityProperties) */
    {
        Entity *c = entity_summon(w, "cow", 26.5, 100.0, 4.5);
        double base = entity_attribute(c, ATTR_MOVEMENT_SPEED);
        w->is_remote = 1;
        entity_add_potion(c, EFF_SPEED, 200, 1, 0, 1);
        double remote = entity_attribute(c, ATTR_MOVEMENT_SPEED);
        entity_remove_potion(c, EFF_SPEED);
        w->is_remote = 0;
        entity_add_potion(c, EFF_SPEED, 200, 1, 0, 1);
        double local = entity_attribute(c, ATTR_MOVEMENT_SPEED);
        CHECK("hooks: potion attribute modifiers only on the server world", remote == base && local > base, "%.4f %.4f %.4f", base, remote, local);
        kill_all_non_players(w);
    }

    audit_close(w, p);
}

/* ------------------------------------------------------------------ player_save: the "Player" compound of level.dat */
static const Nbt *find_named(const Nbt *list, const char *key, const char *value) {
    for (int i = 0; list && list->type == TAG_LIST && i < list->count; i++) {
        const char *s = nbt_string(list->children[i], key, NULL);
        if (s && !strcmp(s, value)) return list->children[i];
    }
    return NULL;
}

static int list_has_string(const Nbt *list, const char *value) {
    for (int i = 0; list && list->type == TAG_LIST && i < list->count; i++)
        if (list->children[i]->type == TAG_STRING && !strcmp(list->children[i]->str, value)) return 1;
    return 0;
}

static void test_player_save(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    advancements_init();
    adv_reset_progress();
    entity_add_potion(&p->e, EFF_SPEED, 400, 1, 0, 1);
    entity_add_potion(&p->e, EFF_LUCK, 300, 0, 1, 0);
    double speed = entity_attribute(&p->e, ATTR_MOVEMENT_SPEED), luck = entity_attribute(&p->e, ATTR_LUCK);
    adv_trigger_recipe_unlocked(p, "minecraft:stick");
    adv_trigger_recipe_unlocked(p, "minecraft:torch");
    adv_recipe_mark_seen("minecraft:torch");
    adv_recipe_book_set_settings(1, 1);
    Entity *horse = entity_summon(w, "horse", 24.5, 100.0, 8.5);
    Entity *chick = entity_summon(w, "chicken", 24.5, 100.0, 8.5);
    entity_start_riding(chick, horse, 1);             /* a second passenger rides along in the vehicle's NBT */
    entity_start_riding(&p->e, horse, 1);
    int64_t hm = horse->uuid_most, hl = horse->uuid_least;

    /* through the binary format, like level.dat */
    Nbt *saved = player_save(p, "Player");
    Nbt *wrap = nbt_new(TAG_COMPOUND, "");
    nbt_add(wrap, saved);
    size_t len;
    uint8_t *bin = nbt_serialize(wrap, &len);
    nbt_free(wrap);
    Nbt *back = nbt_parse(bin, len);
    free(bin);
    const Nbt *t = back ? nbt_get(back, "Player") : NULL;
    CHECK("player_save: level.dat Player compound round trips", t != NULL, "");
    if (!t) { audit_close(w, p); return; }

    const Nbt *el = nbt_get(t, "ActiveEffects");
    int ok_eff = el && el->type == TAG_LIST && el->count == 2;
    for (int i = 0; ok_eff && i < el->count; i++) {
        const Nbt *c = el->children[i];
        int id = (int)nbt_int(c, "Id", 0);
        if (id == EFF_SPEED) ok_eff = nbt_int(c, "Amplifier", -1) == 1 && nbt_int(c, "Duration", 0) == 400 && nbt_int(c, "Ambient", -1) == 0 &&
                                      nbt_int(c, "ShowParticles", -1) == 1 && nbt_get(c, "Id")->type == TAG_BYTE;
        else if (id == EFF_LUCK) ok_eff = nbt_int(c, "Amplifier", -1) == 0 && nbt_int(c, "Ambient", -1) == 1 && nbt_int(c, "ShowParticles", -1) == 0;
        else ok_eff = 0;
    }
    CHECK("player_save: ActiveEffects (Id, Amplifier, Duration, Ambient, ShowParticles)", ok_eff, "%d effects", el ? el->count : -1);

    const Nbt *attrs = nbt_get(t, "Attributes");
    const Nbt *ms = find_named(attrs, "Name", "generic.movementSpeed"), *mh = find_named(attrs, "Name", "generic.maxHealth");
    const Nbt *mods = ms ? nbt_get(ms, "Modifiers") : NULL;
    const Nbt *mod = mods && mods->count ? mods->children[0] : NULL;
    CHECK("player_save: Attributes with base values and the Speed modifier",
          attrs && attrs->count == 8 && mh && nbt_double(mh, "Base", 0) == 20.0 && fabs(nbt_double(ms, "Base", 0) - 0.1) < 1e-9 &&
          mod && nbt_int(mod, "UUIDMost", 0) == (int64_t)0x91AEAA56376B4498LL && nbt_int(mod, "UUIDLeast", 0) == (int64_t)0x935B2F7F68070635LL &&
          nbt_int(mod, "Operation", -1) == 2 && fabs(nbt_double(mod, "Amount", 0) - 0.4) < 1e-6 && !strcmp(nbt_string(mod, "Name", ""), "effect.moveSpeed 1"),
          "%d attributes, modifier %s %.3f", attrs ? attrs->count : -1, mod ? nbt_string(mod, "Name", "?") : "none", mod ? nbt_double(mod, "Amount", 0) : 0.0);

    const Nbt *rb = nbt_get(t, "recipeBook");
    CHECK("player_save: recipeBook (recipes, toBeDisplayed, isGuiOpen, isFilteringCraftable)",
          rb && list_has_string(nbt_get(rb, "recipes"), "minecraft:stick") && list_has_string(nbt_get(rb, "recipes"), "minecraft:torch") &&
          list_has_string(nbt_get(rb, "toBeDisplayed"), "minecraft:stick") && !list_has_string(nbt_get(rb, "toBeDisplayed"), "minecraft:torch") &&
          nbt_int(rb, "isGuiOpen", 0) == 1 && nbt_int(rb, "isFilteringCraftable", 0) == 1, "");

    const Nbt *rv = nbt_get(t, "RootVehicle");
    const Nbt *ve = rv ? nbt_get(rv, "Entity") : NULL;
    const Nbt *vp = ve ? nbt_get(ve, "Passengers") : NULL;
    CHECK("player_save: RootVehicle (Attach UUID, Entity with its other passengers)",
          rv && nbt_int(rv, "AttachMost", 0) == hm && nbt_int(rv, "AttachLeast", 0) == hl && ve && !strcmp(nbt_string(ve, "id", ""), "minecraft:horse") &&
          vp && vp->count == 1 && !strcmp(nbt_string(vp->children[0], "id", ""), "minecraft:chicken"), "");

    /* PlayerList.playerLoggedOut: the vehicle leaves the world, then a new session reads everything back */
    player_remove_vehicle_on_logout(p);
    CHECK("player_save: logout removes the vehicle and its passengers", !p->e.riding && horse->isDead && chick->isDead, "");
    world_remove_dead_entities(w);
    world_remove_entity_ptr(w, &p->e);
    player_free(p);
    adv_reset_progress();
    p = player_create(w);
    player_load(p, t);
    player_load_recipe_book(p, t);
    player_load_vehicle(p, t);
    CHECK("player_load: effects and attribute modifiers back",
          entity_potion_amplifier(&p->e, EFF_SPEED) == 1 && entity_potion_amplifier(&p->e, EFF_LUCK) == 0 &&
          fabs(entity_attribute(&p->e, ATTR_MOVEMENT_SPEED) - speed) < 1e-9 && fabs(entity_attribute(&p->e, ATTR_LUCK) - luck) < 1e-9,
          "speed %.4f (%.4f) luck %.1f (%.1f)", entity_attribute(&p->e, ATTR_MOVEMENT_SPEED), speed, entity_attribute(&p->e, ATTR_LUCK), luck);
    CHECK("player_load: recipe book back", adv_recipe_unlocked("minecraft:stick") && adv_recipe_unlocked("minecraft:torch") &&
          adv_recipe_is_new("minecraft:stick") && !adv_recipe_is_new("minecraft:torch") && adv_recipe_book_gui_open() && adv_recipe_book_filtering(), "");
    Entity *v = p->e.riding;
    CHECK("player_load: the player remounts the saved horse", v && v->uuid_most == hm && v->uuid_least == hl && entity_is_type(v, "horse") &&
          v->passenger_count == 2 && v->passengers[0] == &p->e && entity_is_type(v->passengers[1], "chicken"),
          "riding %s passengers %d", v && v->type ? v->type->name : "nothing", v ? v->passenger_count : -1);
    nbt_free(back);
    adv_reset_progress();
    audit_close(w, p);
}

/* ------------------------------------------------------------------ sound_hooks: music.dragon and ambient.cave */
typedef struct { char event[64]; float x, y, z, volume; int count; } HeardSound;
static HeardSound g_heard_music, g_heard_cave;
static void heard(void *ctx, const char *event, const char *subtitle, float x, float y, float z, float volume, int positional) {
    (void)ctx; (void)subtitle; (void)positional;
    HeardSound *h = !strncmp(event, "music.", 6) ? &g_heard_music : !strcmp(event, "ambient.cave") ? &g_heard_cave : NULL;
    if (!h) return;
    snprintf(h->event, sizeof h->event, "%s", event);
    h->x = x; h->y = y; h->z = z; h->volume = volume;
    h->count++;
}

static void test_sound_hooks(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    sound_init_offline();                     /* registry + offline mixer: the listeners hear every started event */
    sound_add_listener(heard, NULL);

    /* Minecraft.getAmbientMusicType: the End with the dragon's bar (playEndBossMusic) -> END_BOSS (music.dragon) */
    w->dimension = 1;
    Entity *dragon = entity_summon(w, "ender_dragon", 0.5, 128.0, 0.5);
    BossBarInfo bar = entity_boss_bar(w, &p->e);
    sound_set_end_boss_music(bar.all_flags & 2);
    memset(&g_heard_music, 0, sizeof g_heard_music);
    sound_tick(&p->e);
    CHECK("sound_hooks: dragon bar in the End plays music.dragon", (bar.all_flags & 2) && !strcmp(g_heard_music.event, "music.dragon"),
          "flags %d heard '%s'", bar.all_flags, g_heard_music.event);
    entity_set_dead(dragon);
    world_remove_dead_entities(w);
    bar = entity_boss_bar(w, &p->e);
    sound_set_end_boss_music(bar.all_flags & 2);
    CHECK("sound_hooks: no bar, no boss music flag", !bar.visible && !(bar.all_flags & 2), "");
    Entity *wither = entity_summon(w, "wither", 30.5, 100.0, 8.5);
    bar = entity_boss_bar(w, &p->e);
    CHECK("sound_hooks: wither bar darkens the sky but has no music", bar.visible && bar.all_flags == 1, "flags %d", bar.all_flags);
    entity_set_dead(wither);
    world_remove_dead_entities(w);
    w->dimension = 0;

    /* WorldClient.playMoodSoundAndCheckLight: a dark covered air layer under the player's chunk */
    int cx = 1, cz = 0;                       /* chunk of (24, 8) */
    for (int x = cx * 16; x < cx * 16 + 16; x++)
        for (int z = cz * 16; z < cz * 16 + 16; z++) {
            world_set_state(w, x, 40, z, block_by_name("bedrock")->default_state, 3);
            world_set_state(w, x, 41, z, 0, 3);
            world_set_state(w, x, 42, z, 0, 3);
            for (int y = 43; y < 46; y++) world_set_state(w, x, y, z, g_stone, 3);
        }
    for (int x = cx * 16 - 1; x <= cx * 16 + 16; x++)
        for (int z = cz * 16 - 1; z <= cz * 16 + 16; z++)
            if (x < cx * 16 || x > cx * 16 + 15 || z < cz * 16 || z > cz * 16 + 15)
                for (int y = 41; y < 43; y++) world_set_state(w, x, y, z, g_stone, 3);
    int sky = world_get_light_for(w, LIGHT_SKY, 20, 41, 5), blk = world_get_light_for(w, LIGHT_BLOCK, 20, 41, 5);
    reset_player(p, 24.5, 41.0, 8.5);
    Game *g = &g_game;
    World *saved_world = g->world;
    Player *saved_player = g->player;
    g->world = w;
    g->player = p;
    int saved_rd = g_options.render_distance;
    g_options.render_distance = 1;
    world_client_update_blocks(g);            /* a new WorldClient: ambienceTicks = rand(12000) */
    world_client_ambience_ticks(0);
    memset(&g_heard_cave, 0, sizeof g_heard_cave);
    int ticks = 0;
    while (ticks < 20000 && !g_heard_cave.count) { world_client_update_blocks(g); ticks++; }
    int after = world_client_ambience_ticks(-1);
    int hx = floor_i(g_heard_cave.x), hy = floor_i(g_heard_cave.y), hz = floor_i(g_heard_cave.z);
    double dx = g_heard_cave.x - p->e.posX, dy = g_heard_cave.y - p->e.posY, dz = g_heard_cave.z - p->e.posZ;
    double d = dx * dx + dy * dy + dz * dz;
    /* the position comes from the unseeded updateLCG (new Random() in vanilla), so any dark air of the world qualifies -
     * the covered layer or a cave of the world copy; check the rule itself, not the place (it was flaky) */
    int dark_air = world_is_air(w, hx, hy, hz) && world_get_light_for(w, LIGHT_SKY, hx, hy, hz) == 0 &&
                   world_get_light(w, hx, hy, hz, 0) <= 7;
    CHECK("sound_hooks: ambient.cave in dark air 2..16 blocks away, volume 0.7", g_heard_cave.count == 1 && sky == 0 && blk == 0 &&
          dark_air && d > 4.0 && d < 256.0 && g_heard_cave.volume == 0.7f,
          "after %d ticks at %d %d %d (d2 %.1f, sky %d)", ticks, hx, hy, hz, d, sky);
    CHECK("sound_hooks: ambienceTicks = rand(12000) + 6000 afterwards", after >= 6000 && after < 18000, "%d", after);
    /* while ambienceTicks runs down nothing plays */
    memset(&g_heard_cave, 0, sizeof g_heard_cave);
    for (int i = 0; i < 1000; i++) world_client_update_blocks(g);
    CHECK("sound_hooks: nothing while ambienceTicks counts down", g_heard_cave.count == 0 && world_client_ambience_ticks(-1) == after - 1000, "");
    g_options.render_distance = saved_rd;
    g->world = saved_world;
    g->player = saved_player;
    sound_remove_listener(heard, NULL);
    sound_shutdown();
    audit_close(w, p);
}

/* ------------------------------------------------------------------ player_actions: adventure breaking, speed / jump */
void  rw_update_fov(Player *p);                                   /* render_world.c */
float rw_fov(World *w, Player *p, float partial, int use_setting);

static void settle(World *w, Player *p, int ticks) { for (int i = 0; i < ticks; i++) tick_world(w, p); }

static void test_player_actions(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    /* adventure mode: a CanDestroy pickaxe breaks the listed block all the way; a plain one does not start */
    player_set_game_type(p, 2);
    for (int pass = 0; pass < 2; pass++) {
        int x = 26 + pass, y = 99, z = 8;
        world_set_state(w, x, y, z, g_stone, 3);
        clear_inventory(p);
        p->main[0] = stack_make(274, 1, 0);
        p->current_item = 0;
        if (pass == 0) {
            p->main[0].tag = nbt_new(TAG_COMPOUND, "tag");
            Nbt *cd = nbt_list("CanDestroy", TAG_STRING);
            Nbt *s1 = nbt_new(TAG_STRING, NULL); s1->str = xstrdup("minecraft:stone"); nbt_add(cd, s1);
            nbt_add(p->main[0].tag, cd);
        }
        player_click_block(p, x, y, z, FACE_UP);
        int t = 0;
        while (t < 400 && BS_ID(world_get_state(w, x, y, z)) != 0) { player_damage_block(p, x, y, z, FACE_UP); t++; }
        int broken = BS_ID(world_get_state(w, x, y, z)) == 0;
        if (pass == 0) CHECK("adventure: a CanDestroy pickaxe finishes breaking stone", broken, "after %d ticks", t);
        else CHECK("adventure: a plain pickaxe cannot break stone", !broken, "");
        player_reset_digging(p);
    }
    clear_inventory(p);
    player_set_game_type(p, 0);

    /* MOVEMENT_SPEED attribute: Speed II x1.4, sprinting x1.3 more, Slowness I x0.85 (EntityPlayer.setAIMoveSpeed) */
    reset_player(p, 24.5, 100.0, 8.5);
    settle(w, p, 5);
    float plain = p->e.landMovementFactor;
    entity_add_potion(&p->e, EFF_SPEED, 400, 1, 0, 1);
    settle(w, p, 1);
    float fast = p->e.landMovementFactor;
    p->e.sprinting = 1;                       /* kept while running forward (moveForward >= 0.8) */
    tick_world(w, NULL);
    memset(&p->input, 0, sizeof p->input);
    p->input.move_forward = 1.0f;
    player_tick(p);
    float sprint = p->e.landMovementFactor;
    settle(w, p, 1);                          /* no forward input: setSprinting(false) drops the boost */
    for (int i = 0; i < 30; i++) rw_update_fov(p);
    float fov_speed = rw_fov(w, p, 1.0f, 1) / options_fov_degrees(&g_options);
    entity_remove_potion(&p->e, EFF_SPEED);
    entity_add_potion(&p->e, EFF_SLOWNESS, 400, 0, 0, 1);
    settle(w, p, 1);
    float slow = p->e.landMovementFactor;
    entity_remove_potion(&p->e, EFF_SLOWNESS);
    settle(w, p, 1);
    CHECK("player speed follows the attribute (plain, Speed II, + sprint, Slowness I)",
          fabsf(plain - 0.1f) < 1e-6f && fabsf(fast - 0.14f) < 1e-6f && fabsf(sprint - 0.182f) < 1e-6f && fabsf(slow - 0.085f) < 1e-6f &&
          fabsf(p->e.landMovementFactor - 0.1f) < 1e-6f, "%.5f %.5f %.5f %.5f", plain, fast, sprint, slow);
    CHECK("FOV modifier with Speed II: (0.14 / 0.1 + 1) / 2 = 1.2", fabsf(fov_speed - 1.2f) < 1e-3f, "%.4f", fov_speed);
    /* EntityLivingBase.jump: Jump Boost II adds 0.3 to the take-off motion (0.3 * 0.98 left after this tick's travel) */
    double jy[2];
    for (int k = 0; k < 2; k++) {
        reset_player(p, 24.5, 100.0, 8.5);
        settle(w, p, 15);
        if (k) entity_add_potion(&p->e, EFF_JUMP_BOOST, 400, 1, 0, 1);
        memset(&p->input, 0, sizeof p->input);
        p->input.jump = 1;
        player_tick(p);
        jy[k] = p->e.motionY;
    }
    entity_remove_potion(&p->e, EFF_JUMP_BOOST);
    CHECK("Jump Boost II raises the jump by (1 + 1) * 0.1 per level", fabs((jy[1] - jy[0]) - (double)(2.0f * 0.1f) * 0.98) < 1e-6,
          "%.5f vs %.5f", jy[0], jy[1]);
    audit_close(w, p);
}

/* ------------------------------------------------------------------ parity_entities: the entity parity pass
 * (replaceItemInInventory overrides, squid seed, armor stand slots, slime size notify, creative vs Invulnerable,
 * EntityTracker ranges, ...). Values follow the Java; each check says which method it covers. */
static int pe_has_task(Entity *e, const char *cls) { return hb_task_pri(e, 0, cls) >= 0; }

/* ------------------------------------------------------------------ sweep_mobs: the DESIGN.md parity sweep (mobs) */
void vex_setup(Entity *vex, Entity *owner, int bx, int by, int bz, int life);         /* mobs_hostile2.c */
void shulker_client_set_attached(Entity *e, int present, int x, int y, int z);       /* mobs_hostile2.c */

/* EntityLivingBase.setActiveHand / updateActiveHand for a mob: activeItemStack is kept by reference (ItemStack.uid),
 * so a bow damaged in place stays drawn while any replacement - another bow too - ends the use; on a client the
 * reset leaves HAND_STATES alone */
static void test_items2_active_hand(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *sk = entity_summon(w, "skeleton", 34.5, 100.0, 8.5);
    if (!sk) { CHECK("active hand: skeleton summoned", 0, "-"); audit_close(w, p); return; }
    sk->lv->no_ai = 1;
    entity_set_equipment(sk, EQ_MAINHAND, stack_make(261, 1, 0));
    living_set_active_hand(sk, 0);
    int c0 = sk->lv->item_in_use_count;
    for (int i = 0; i < 3; i++) living_update_active_hand(sk);
    CHECK("active hand: a bow drawn counts down from 72000", sk->lv->active_hand == 0 && c0 == 72000 && living_item_in_use_max_count(sk) == 3,
          "hand %d start %d drawn %d", sk->lv->active_hand, c0, living_item_in_use_max_count(sk));
    living_slot(sk, EQ_MAINHAND)->damage = 7;   /* changed in place: the same object */
    living_update_active_hand(sk);
    CHECK("active hand: the same bow damaged keeps it drawn", sk->lv->active_hand == 0 && living_active_stack(sk) == living_slot(sk, EQ_MAINHAND),
          "hand %d", sk->lv->active_hand);
    entity_set_equipment(sk, EQ_MAINHAND, stack_make(261, 1, 7));   /* an equal bow, another object */
    living_update_active_hand(sk);
    CHECK("active hand: an equal replacement bow stops the use", sk->lv->active_hand < 0 && !living_active_stack(sk) &&
          living_item_in_use_max_count(sk) == 0, "hand %d count %d", sk->lv->active_hand, sk->lv->item_in_use_count);
    /* an item without a use: the countdown starts at 0 and the hand stays active (getMaxItemUseDuration 0) */
    entity_set_equipment(sk, EQ_MAINHAND, stack_make(280, 1, 0));
    living_set_active_hand(sk, 0);
    living_update_active_hand(sk);
    living_update_active_hand(sk);
    CHECK("active hand: a stick's use never finishes", sk->lv->active_hand == 0 && sk->lv->item_in_use_count == -2 &&
          living_item_in_use_max_count(sk) == 2, "hand %d count %d", sk->lv->active_hand, sk->lv->item_in_use_count);
    living_reset_active_hand(sk);
    /* a client's mob: the replaced stack drops activeItemStack, while the hand flag waits for the server */
    entity_set_equipment(sk, EQ_MAINHAND, stack_make(261, 1, 0));
    living_set_active_hand(sk, 0);
    w->is_remote = 1;
    entity_set_equipment(sk, EQ_MAINHAND, stack_make(261, 1, 0));
    living_update_active_hand(sk);
    int flag = sk->lv->active_hand, uid = (int)sk->lv->active_uid, count = sk->lv->item_in_use_count;
    w->is_remote = 0;
    CHECK("active hand: on a client the flag stays, the stack goes", flag == 0 && uid == 0 && count == 0 && !living_active_stack(sk),
          "flag %d uid %d count %d", flag, uid, count);
    living_reset_active_hand(sk);
    audit_close(w, p);
}

static void test_sweep_mobs(const char *root) {
    /* MathHelper.atan2, bit for bit against a Java 8 HotSpot run of the decompiled method (the second column of the
     * comment is java.lang.Math.atan2, which the old libm call matched instead) */
    {
        static const double in[][2] = {{1, 2}, {-3, 0.5}, {0.1, -7}, {-2, -2}, {5, 0}, {0.3, 0.30000001}};
        static const uint64_t want[] = {0x3fddac65925c792dULL /* Math: ...670561bb4f */, 0xbff67d88de8c16bdULL,
                                        0x400904b98b613ffbULL, 0xc002d97c82ca78ccULL, 0x3ff921fb54442d18ULL, 0x3fe921fb034f4775ULL};
        int bad = -1;
        for (int i = 0; i < 6 && bad < 0; i++) {
            double r = mh_atan2(in[i][0], in[i][1]);
            uint64_t b;
            memcpy(&b, &r, sizeof b);
            if (b != want[i]) bad = i;
        }
        CHECK("MathHelper.atan2 bits (table, fastInvSqrt, cubic step)", bad < 0, "first mismatch at %d", bad);
    }
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;

    /* EntityPig.processInteract: a name tag is SUCCESS even when it names nothing; ItemSaddle answers true for a pig
     * that is saddled already, ItemDye for a sheep of that colour already */
    {
        Entity *pig = entity_summon(w, "pig", 26.5, 100.0, 8.5), *sheep = entity_summon(w, "sheep", 28.5, 100.0, 8.5);
        for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
        p->current_item = 0;
        p->main[0] = stack_make(421, 1, 0);
        int r1 = pig ? player_interact_entity(p, pig, 0) : -1;
        int kept = p->main[0].id == 421 && p->main[0].count == 1;
        stack_free(&p->main[0]);
        p->main[0] = stack_make(329, 2, 0);
        int r2 = pig ? player_interact_entity(p, pig, 0) : -1;   /* saddles it, one used */
        int c2 = p->main[0].count;
        int r3 = pig ? player_interact_entity(p, pig, 0) : -1;   /* saddled and nobody rides: the player gets on */
        if (pig) entity_dismount(&p->e);
        Entity *piglet = entity_summon(w, "pig", 30.5, 100.0, 8.5);
        if (piglet) ageable_set_growing_age(piglet, -24000);
        int r4 = piglet ? player_interact_entity(p, piglet, 0) : -1;   /* a piglet: nothing happens, still true */
        stack_free(&p->main[0]);
        p->main[0] = stack_make(351, 1, 15);   /* bone meal = white dye, the colour of a fresh white sheep */
        if (sheep) entity_set_int(sheep, "sheep.color", 0);
        int r5 = sheep ? player_interact_entity(p, sheep, 0) : -1;
        CHECK("pig name tag / saddle and sheep dye interactions answer true", r1 == 1 && kept && r2 == 1 && c2 == 1 && r3 == 1 &&
              r4 == 1 && r5 == 1 && p->main[0].count == 1, "tag %d kept %d saddle %d (%d left) ride %d piglet %d dye %d (%d left)",
              r1, kept, r2, c2, r3, r4, r5, p->main[0].count);
        stack_free(&p->main[0]);
        memset(&p->main[0], 0, sizeof p->main[0]);
        kill_all_non_players(w);
        reset_player(p, 24.5, 100.0, 8.5);
    }

    /* EntityLiving.updateEntityActionState: a rider hands its mount its own Path object (setPath keeps a different
     * object only when the points differ), so the two navigators share it */
    {
        Entity *ch = entity_summon(w, "chicken", 4.5, 100.0, 4.5), *z = entity_summon(w, "zombie", 4.5, 100.0, 4.5);
        int same = 0;
        if (ch && z) {
            entity_start_riding(z, ch, 1);
            nav_try_move_to_xyz(z, 12.5, 100.0, 4.5, 1.0);
            living_update_entity_action_state(z);
            same = z->lv->nav.path && ch->lv->nav.path == z->lv->nav.path && z->lv->nav.path->refs == 1;
        }
        CHECK("jockey: the mount navigates the rider's own Path", same, "rider %p mount %p", ch && z ? (void *)z->lv->nav.path : NULL,
              ch ? (void *)ch->lv->nav.path : NULL);
        kill_all_non_players(w);
    }

    /* EntityShulker on a client: the first ATTACHED_BLOCK_POS is taken as is, a change starts the 6-tick slide that
     * RenderShulker draws from the old block */
    {
        Entity *sh = entity_summon(w, "shulker", 6.5, 100.0, 6.5);
        if (sh) {
            shulker_client_set_attached(sh, 1, 6, 100, 6);
            int t0 = entity_get_int(sh, "shulker.tp_interp", -1);
            shulker_client_set_attached(sh, 1, 9, 101, 6);
            int t1 = entity_get_int(sh, "shulker.tp_interp", -1);
            CHECK("shulker client attachment: first taken, then a 6-tick slide from the old block",
                  t0 == 0 && t1 == 6 && entity_get_int(sh, "shulker.old_x", 0) == 6 && entity_get_int(sh, "shulker.ax", 0) == 9 &&
                  sh->posX == 9.5 && sh->posY == 101.0, "interp %d -> %d old x %d new x %d pos %.1f %.1f", t0, t1,
                  entity_get_int(sh, "shulker.old_x", 0), entity_get_int(sh, "shulker.ax", 0), sh->posX, sh->posY);
        }
        kill_all_non_players(w);
    }

    /* EntityVex.owner outlives the evoker: AICopyOwnerTarget keeps copying the dead evoker's attack target */
    {
        Entity *ev = entity_summon(w, "evocation_illager", 4.5, 100.0, 4.5), *vex = entity_summon(w, "vex", 6.5, 101.0, 4.5);
        Entity *cow = entity_summon(w, "cow", 10.5, 100.0, 4.5);
        Entity *got = NULL;
        if (ev && vex && cow) {
            vex_setup(vex, ev, 6, 101, 4, 20 * (30 + 30));
            entity_vt(ev)->set_attack_target(ev, cow);
            tick_world(w, p);
            ev->isDead = 1;
            tick_world(w, p);   /* the evoker leaves the world */
            entity_vt(vex)->set_attack_target(vex, NULL);
            for (int i = 0; i < 6 && !got; i++) { tick_world(w, p); got = living_attack_target(vex); }
        }
        CHECK("vex copies its removed evoker's target", got == cow, "vex target %s", got ? entity_type_name(got) : "none");
        kill_all_non_players(w);
    }

    /* EntityList: no spawn egg for the illusioner */
    {
        const EntityType *t = entity_type_by_name("illusion_illager"), *e = entity_type_by_name("evocation_illager");
        CHECK("illusioner has no spawn egg, the evoker has", t && e && !t->egg_primary && !t->egg_secondary && e->egg_primary,
              "illusioner %d/%d evoker %d", t ? t->egg_primary : -1, t ? t->egg_secondary : -1, e ? e->egg_primary : -1);
    }
    audit_close(w, p);
}

static void test_parity_entities(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *pe = &p->e;
    int emerald = item_by_name("emerald")->id, saddle = item_by_name("saddle")->id;
    /* EntityVillager.replaceItemInInventory: EntityLiving's slots first (98 = main hand), then 300..307 */
    {
        Entity *v = entity_summon(w, "villager", 4.5, 100.0, 4.5);
        int a = entity_replace_item_in_inventory(v, 300, stack_make(emerald, 3, 0));
        int b = entity_replace_item_in_inventory(v, 307, stack_make(emerald, 99, 0));
        ItemStack s308 = stack_make(emerald, 1, 0);
        int c = entity_replace_item_in_inventory(v, 308, s308);
        stack_free(&s308);
        int d = entity_replace_item_in_inventory(v, 98, stack_make(267, 1, 0));
        int n = 0;
        ItemStack *inv = villager_inventory(v, &n);
        CHECK("replaceitem villager: 300 / 307 inventory (count cut to 64), 308 refused, 98 main hand",
              a && b && !c && d && n == 8 && inv[0].id == emerald && inv[0].count == 3 && inv[7].count == 64 &&
              entity_equipment(v, EQ_MAINHAND)->id == 267, "%d %d %d %d n %d counts %d %d", a, b, c, d, n, inv[0].count, inv[7].count);
        kill_all_non_players(w);
    }
    /* AbstractHorse / AbstractChestHorse.replaceItemInInventory: 400 saddle only, 401 armor that fits, 499 chest,
     * 500 + i chest slots, no hand / armour slots */
    {
        Entity *h = entity_summon(w, "horse", 4.5, 100.0, 4.5);
        ItemStack dirt = stack_make(3, 1, 0), sw = stack_make(267, 1, 0);
        int s1 = entity_replace_item_in_inventory(h, 400, dirt);
        int s2 = entity_replace_item_in_inventory(h, 400, stack_make(saddle, 1, 0));
        int s3 = entity_replace_item_in_inventory(h, 401, stack_make(418, 1, 0));   /* golden horse armor */
        int s4 = entity_replace_item_in_inventory(h, 98, sw);
        int s5 = entity_replace_item_in_inventory(h, 500, dirt);
        CHECK("replaceitem horse: saddle / armor accepted (saddled, armor 7), dirt as saddle, 98 and 500 refused",
              !s1 && s2 && s3 && !s4 && !s5 && entity_get_int(h, "horse.saddled", 0) && entity_get_int(h, "horse.armor", 0) == 2 &&
              entity_attribute(h, ATTR_ARMOR) == 7.0, "%d %d %d %d %d saddled %d armor %d (%.1f)", s1, s2, s3, s4, s5,
              entity_get_int(h, "horse.saddled", 0), entity_get_int(h, "horse.armor", 0), entity_attribute(h, ATTR_ARMOR));
        Entity *d = entity_summon(w, "donkey", 8.5, 100.0, 4.5);
        int size = 0, cols = 0, flags = 0;
        ItemStack *hi;
        ItemStack horse_armor = stack_make(417, 1, 0), empty = stack_make(0, 0, 0);
        int t1 = entity_replace_item_in_inventory(d, 401, horse_armor);
        int t2 = entity_replace_item_in_inventory(d, 499, stack_make(ID_CHEST, 1, 0));
        int t3 = entity_replace_item_in_inventory(d, 514, stack_make(3, 5, 0));
        int t4 = entity_replace_item_in_inventory(d, 515, dirt);
        hi = horse_inventory(d, &size, &cols, &flags);
        int chest_size = size, last = hi && size == 17 ? hi[16].count : -1;
        int t5 = entity_replace_item_in_inventory(d, 499, empty);
        hi = horse_inventory(d, &size, &cols, &flags);
        CHECK("replaceitem donkey: no armor, 499 adds the chest (17 slots, 514 last), empty 499 removes it and its items",
              !t1 && t2 && t3 && !t4 && t5 && chest_size == 17 && last == 5 && size == 2 && hi && stack_empty(&hi[16]) &&
              !entity_get_int(d, "horse.chest", 1), "%d %d %d %d %d size %d->%d last %d", t1, t2, t3, t4, t5, chest_size, size, last);
        Entity *l = entity_summon(w, "llama", 12.5, 100.0, 4.5);
        int u1 = entity_replace_item_in_inventory(l, 401, stack_make(171, 1, 14));   /* red carpet */
        CHECK("replaceitem llama: 401 takes a carpet (decor colour 14)", u1 && entity_get_int(l, "llama.carpet", -1) == 14,
              "%d carpet %d", u1, entity_get_int(l, "llama.carpet", -1));
        stack_free(&dirt); stack_free(&sw); stack_free(&horse_armor);
        kill_all_non_players(w);
    }
    /* AbstractSkeleton.setItemStackToSlot: a main-hand store from /replaceitem re-runs setCombatTask */
    {
        Entity *s = entity_summon(w, "skeleton", 4.5, 100.0, 4.5);
        int bow0 = pe_has_task(s, "AttackRangedBow");
        int ok1 = entity_replace_item_in_inventory(s, 98, stack_make(267, 1, 0));
        int melee = pe_has_task(s, "SkeletonAttackMelee"), bow1 = pe_has_task(s, "AttackRangedBow");
        int ok2 = entity_replace_item_in_inventory(s, 103, stack_make(3, 1, 0));   /* the head takes anything */
        int ok3 = entity_replace_item_in_inventory(s, 98, stack_make(261, 1, 0));
        int bow2 = pe_has_task(s, "AttackRangedBow"), melee2 = pe_has_task(s, "SkeletonAttackMelee");
        CHECK("replaceitem skeleton: sword -> melee task, bow -> bow task (setCombatTask on MAINHAND)",
              bow0 && ok1 && melee && !bow1 && ok2 && ok3 && bow2 && !melee2, "bow %d / %d melee %d / %d / %d", bow0, bow2, melee, bow1, melee2);
        kill_all_non_players(w);
    }
    /* EntitySquid: rand.setSeed(1 + entityId) before rotationVelocity = 1 / (nextFloat + 1) * 0.2 */
    {
        Entity *q = entity_create(w, entity_type_by_name("squid"));
        JRandom r;
        jr_seed(&r, (int64_t)(1 + q->id));
        float want = 1.0f / (jr_next_float(&r) + 1.0f) * 0.2f;
        int next_ok = jr_next_int(&r) == jr_next_int(&q->rand);
        /* the squid keeps rotationVelocity private; the roll speed is observable through the first living update */
        CHECK("EntitySquid seeds its Random with 1 + entity id", next_ok && q->id > 0, "id %d want rv %.6f", q->id, want);
        entity_free(q);
    }
    /* EntitySlime.notifyDataManagerChange: a size change snaps the body yaw to the head */
    {
        Entity *sl = entity_summon(w, "slime", 4.5, 100.0, 4.5);
        entity_set_int(sl, "slime.size", 1);
        sl->rotationYawHead = 30.0f; sl->rotationYaw = 100.0f; sl->renderYawOffset = 50.0f;
        entity_set_int(sl, "slime.size", 3);
        float y1 = sl->rotationYaw, r1 = sl->renderYawOffset;
        sl->rotationYaw = 100.0f;
        entity_set_int(sl, "slime.size", 3);   /* no change: no notify */
        CHECK("EntitySlime size change snaps rotationYaw / renderYawOffset to the head (only on a change)",
              y1 == 30.0f && r1 == 30.0f && sl->rotationYaw == 100.0f, "%.1f %.1f then %.1f", y1, r1, sl->rotationYaw);
        kill_all_non_players(w);
    }
    /* Entity.isEntityInvulnerable: Invulnerable stops everything but the void and creative players */
    {
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(tag, TAG_BYTE, "Invulnerable", 1);
        Entity *z = entity_summon_nbt(w, "zombie", 4.5, 100.0, 4.5, tag);
        nbt_free(tag);
        DamageSource ds = ds_player(pe);
        float h0 = z->health;
        entity_attack_from(z, &ds, 4.0f);
        float h1 = z->health;
        player_set_game_type(p, 1);
        z->hurtResistantTime = 0;
        entity_attack_from(z, &ds, 4.0f);
        float h2 = z->health;
        player_set_game_type(p, 0);
        CHECK("Invulnerable mob: a survival hit does nothing, a creative player's hit hurts (isCreativePlayer)",
              h1 == h0 && h2 < h1, "%.1f %.1f %.1f", h0, h1, h2);
        kill_all_non_players(w);
    }
    /* EntityArmorStand.applyPlayerInteraction / swapItem with DisabledSlots in EntityEquipmentSlot.getSlotIndex order
     * (head = 4: +0 locked, +8 no taking out, +16 no putting in) */
    {
        int res[4], placed[4];
        static const int DIS[4] = {0, 1 << 4, 1 << (4 + 16), 1 << 5};   /* none, head locked, head no-put, off hand locked */
        for (int k = 0; k < 4; k++) {
            Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_int(tag, TAG_INT, "DisabledSlots", DIS[k]);
            Entity *st = entity_summon_nbt(w, "armor_stand", 4.5 + k * 2, 100.0, 4.5, tag);
            nbt_free(tag);
            clear_inventory(p);
            p->main[0] = stack_make(306, 1, 0);   /* iron helmet */
            p->current_item = 0;
            res[k] = entity_vt(st)->apply_player_interaction(st, pe, (Vec3d){0.0, 1.8, 0.0}, 0);
            placed[k] = entity_equipment(st, EQ_HEAD)->id == 306 && stack_empty(&p->main[0]);
        }
        CHECK("armor stand DisabledSlots: head bit 4 locks, bit 20 forbids putting in, bit 5 (off hand) does not matter",
              placed[0] && !placed[1] && !res[1] && !placed[2] && res[2] && placed[3], "placed %d %d %d %d res %d %d %d %d",
              placed[0], placed[1], placed[2], placed[3], res[0], res[1], res[2], res[3]);
        Entity *st = entity_summon(w, "armor_stand", 20.5, 100.0, 4.5);
        clear_inventory(p);
        p->main[0] = stack_make(421, 1, 0);   /* name tag: PASS */
        int nt = entity_vt(st)->apply_player_interaction(st, pe, (Vec3d){0.0, 1.8, 0.0}, 0);
        DamageSource ds = ds_player(pe);
        st->invisible = 1;
        int hit_inv = entity_attack_from(st, &ds, 1.0f);
        int alive_inv = !st->isDead;
        st->invisible = 0;
        int hit = entity_attack_from(st, &ds, 1.0f);
        CHECK("armor stand: a name tag passes, invisible stands ignore hits, a punch returns false (no-damage sound)",
              !nt && !hit_inv && alive_inv && !hit && !st->isDead, "nt %d inv %d/%d hit %d dead %d", nt, hit_inv, alive_inv, hit, st->isDead);
        clear_inventory(p);
        kill_all_non_players(w);
    }
    /* EntityTracker: IAnimals 80, items 64, square in x / z, capped by view distance * 16 - 16 */
    {
        int saved = g_options.render_distance;
        g_options.render_distance = 12;
        reset_player(p, -40.5, 100.0, 8.5);
        Entity *z1 = entity_summon(w, "zombie", -40.5 + 70.0, 100.0, 8.5 + 20.0);
        Entity *z2 = entity_summon(w, "zombie", -40.5 + 79.0, 100.0, 8.5 - 20.0);
        Entity *z3 = entity_summon(w, "zombie", -40.5 + 81.0, 100.0, 8.5);
        Entity *it = entity_spawn_item(w, -40.5 + 66.0, 100.0, 8.5, stack_make(3, 1, 0));
        Entity *it2 = entity_spawn_item(w, -40.5 + 60.0, 100.0, 8.5, stack_make(3, 1, 0));
        world_tick_entities(w);
        int a = entity_client_tracked(z1), b = entity_client_tracked(z2), c = entity_client_tracked(z3);
        int d = entity_client_tracked(it), e2 = entity_client_tracked(it2);
        g_options.render_distance = 4;   /* max 48: re-tested only after a move of more than 4 blocks */
        world_tick_entities(w);
        int kept = entity_client_tracked(z1);
        reset_player(p, -40.5 + 5.0, 100.0, 8.5);
        world_tick_entities(w);
        int dropped = !entity_client_tracked(z1);
        CHECK("EntityTracker: zombies within 80 (square), not 81; items within 64; view cap re-tested after a 4-block move",
              a && b && !c && !d && e2 && kept && dropped, "%d %d %d %d %d kept %d dropped %d", a, b, c, d, e2, kept, dropped);
        g_options.render_distance = saved;
        reset_player(p, 24.5, 100.0, 8.5);
        kill_all_non_players(w);
    }
    audit_close(w, p);
}

/* [simperf] world_remove_dead_entities forgets the dead in one pass over the world (entity.c
 * forget_references_batch) where it used to call entity_forget_references once per dead entity; what that leaves
 * must be what the one-by-one removal (world_remove_entity_ptr, which still forgets one at a time) leaves: targets
 * cleared, the leashed let go with their leads dropped in the same order, riders off, nothing else touched. */
typedef struct { int kind, type, alive, leashed, ridden; double x, y, z; int ta, tr, tl, tg; } RmSnap;
/* The zombies are summoned from NBT, which skips onInitialSpawn: its world.rand roll for a child (5 %) and then for a
 * chicken jockey's new chicken (5 % of those) put a ninth entity into one scene and not the other about once in 140
 * runs (the world's Random is seeded from the clock), and "batch 8 entities, one by one 9" was that chicken, not the
 * removal. The world's Random is also set to the same seed for both scenes, so nothing else in them can differ. */
static int rm_scene(World *w, Entity **dead, int *ndead) {
    kill_all_non_players(w);
    jr_seed(&w->rand, 4242);
    Nbt *adult = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(adult, TAG_BYTE, "IsBaby", 0);
    Entity *cow = entity_summon(w, "cow", 20.5, 100.0, 4.5), *pig = entity_summon(w, "pig", 22.5, 100.0, 4.5);
    Entity *sheep = entity_summon(w, "sheep", 24.5, 100.0, 4.5);
    Entity *za = entity_summon_nbt(w, "zombie", 26.5, 100.0, 4.5, adult), *zb = entity_summon_nbt(w, "zombie", 28.5, 100.0, 4.5, adult);
    nbt_free(adult);
    Entity *wa = entity_summon(w, "wolf", 20.5, 100.0, 7.5), *wb = entity_summon(w, "wolf", 22.5, 100.0, 7.5);
    Entity *ch = entity_summon(w, "chicken", 24.5, 100.0, 7.5);
    if (!cow || !pig || !sheep || !za || !zb || !wa || !wb || !ch || !za->lv || !zb->lv) return 0;
    za->lv->attack_target = cow; za->lv->revenge_target = pig; za->lv->last_attacked = sheep;
    zb->lv->attack_target = pig; zb->lv->last_attacked = cow; zb->lv->revenge_target = sheep;
    leash_set_holder(wb, cow, 0);   /* the later wolf to the earlier dead one: the leads drop in forget order */
    leash_set_holder(wa, pig, 0);
    entity_start_riding(ch, cow, 1);
    dead[0] = cow; dead[1] = pig;   /* world_remove_dead_entities forgets in list order */
    *ndead = 2;
    return 1;
}
static int rm_snap(World *w, RmSnap *s, int max) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w) && n < max; i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER) continue;
        RmSnap *r = &s[n++];
        memset(r, 0, sizeof *r);
        r->kind = e->kind;
        r->type = e->type ? (int)(e->type - entity_type_by_name("minecraft:pig")) : 0;
        r->alive = !e->isDead;
        r->x = e->posX; r->y = e->posY; r->z = e->posZ;
        r->ridden = e->passenger_count;
        if (e->lv) {
            r->leashed = e->lv->leashed;
            r->ta = e->lv->attack_target != NULL; r->tr = e->lv->revenge_target != NULL; r->tl = e->lv->last_attacked != NULL;
            r->tg = e->lv->leash_holder != NULL;
        }
        if (e->kind == ENT_ITEM) r->ta = e->item.id;
    }
    return n;
}
/* entity_is_type's per-call-site cache (entity_types.c, entity_is_type_cached) against the plain compare: every
 * registered type (with a few mod-style ones), a player, a type-less entity and an unknown-id entity, asked for every
 * type's name with and without the namespace, its 1.10 name and some names nothing has - through one cache per name
 * shared by all of them, so slots are filled, hit and taken over by other types, twice round. */
static void test_is_type_cache(const char *root) {
    (void)root;
    static const EntityType MODS[] = {
        {-1, "mymod:zombie", "MyZombie", 0.6f, 1.95f, 0, 0, CAT_MONSTER, ENT_OTHER, NULL, 0, NULL, ETF_LIVING},
        {-1, "othermod:zombie_x", "ZombieX", 0.6f, 1.95f, 0, 0, CAT_MISC, ENT_OTHER, NULL, 0, NULL, 0},
    };
    for (size_t i = 0; i < sizeof MODS / sizeof MODS[0]; i++) entity_type_register_mod(&MODS[i], entity_type_by_name("zombie"));
    int nt = entity_type_count();
    enum { EXTRA = 3 };
    Entity *ents = calloc((size_t)(nt + EXTRA), sizeof *ents);
    for (int i = 0; i < nt; i++) { ents[i].type = entity_type_at(i); ents[i].kind = ents[i].type->kind; }
    ents[nt].kind = ENT_PLAYER;                                 /* a player: "minecraft:player" whatever its type */
    ents[nt].type = entity_type_by_name("zombie");
    ents[nt + 1].kind = ENT_XP_ORB;                             /* type-less: the kind's name */
    Nbt *raw = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(raw, "id", "somemod:thing");
    for (int i = 0; i < nt; i++)
        if (entity_type_at(i)->flags & ETF_UNKNOWN) { ents[nt + 2].type = entity_type_at(i); ents[nt + 2].kind = entity_type_at(i)->kind; }
    ents[nt + 2].raw_nbt = raw;                                 /* an unknown id: the NBT's */
    const char *names[600];
    int nn = 0;
    static const char *const EXTRA_NAMES[] = {"player", "minecraft:player", "xp_orb", "somemod:thing", "thing", "zombie",
                                              "mymod:zombie", "minecraft:mymod:zombie", "", "minecraft:", "Zombie"};
    for (size_t i = 0; i < sizeof EXTRA_NAMES / sizeof EXTRA_NAMES[0]; i++) names[nn++] = EXTRA_NAMES[i];
    char stripped[300][64];
    for (int i = 0; i < nt && nn < 590; i++) {
        const EntityType *t = entity_type_at(i);
        names[nn++] = t->name;
        if (t->old_name) names[nn++] = t->old_name;
        if (!strncmp(t->name, "minecraft:", 10) && i < 300) { snprintf(stripped[i], 64, "%s", t->name + 10); names[nn++] = stripped[i]; }
    }
    uintptr_t (*caches)[8] = calloc((size_t)nn, sizeof *caches);
    int asked = 0, wrong = 0, yes = 0;
    for (int round = 0; round < 2; round++)
        for (int k = 0; k < nn; k++)
            for (int i = 0; i < nt + EXTRA; i++) {
                int want = (entity_is_type)(&ents[i], names[k]);
                int got = entity_is_type_cached(&ents[i], names[k], caches[k]);
                asked++;
                yes += want;
                if (got != want) wrong++;
            }
    CHECK("entity_is_type: the per-call-site cache answers as the compare does", wrong == 0 && yes > 2 * nt,
          "%d of %d differ (%d types, %d names, %d matches)", wrong, asked, nt, nn, yes);
    CHECK("entity_is_type: a literal goes through the cache with the same answers",
          entity_is_type(&ents[nt], "player") && !entity_is_type(&ents[nt], "zombie") && entity_is_type(&ents[nt + 1], "minecraft:xp_orb")
          && entity_is_type(&ents[nt + 2], "somemod:thing") && !entity_is_type(&ents[nt + 2], "thing"), "player, orb, unknown id");
    free(caches);
    nbt_free(raw);
    free(ents);
}

static void test_removal_batch(const char *root) {
    Player *p;
    World *w = audit_open(root, &p);
    if (!w) return;
    Entity *dead[4];
    int nd = 0;
    RmSnap a[64], b[64];
    int ok = rm_scene(w, dead, &nd);
    for (int i = 0; i < nd; i++) dead[i]->isDead = 1;
    world_remove_dead_entities(w);   /* the batch */
    int na = rm_snap(w, a, 64);
    int ok2 = rm_scene(w, dead, &nd);
    for (int i = 0; i < nd; i++) {   /* the dismounting world_remove_dead_entities does first */
        dead[i]->isDead = 1;
        if (dead[i]->riding) entity_dismount(dead[i]);
        entity_remove_passengers(dead[i]);
    }
    for (int i = 0; i < nd; i++) world_remove_entity_ptr(w, dead[i]);   /* then one at a time, in the same order */
    for (int i = 0; i < nd; i++) entity_free(dead[i]);
    int nb = rm_snap(w, b, 64);
    int same = ok && ok2 && na == nb && !memcmp(a, b, sizeof a[0] * (size_t)na);
    /* the list: sheep, the two zombies, the two wolves, the chicken, then the leads; what pointed at the sheep stays */
    int cleared = na == 8 && !a[1].ta && !a[1].tr && a[1].tl && !a[2].ta && a[2].tr && !a[2].tl, leads = 0;
    for (int i = 0; i < na; i++) {
        cleared &= !a[i].tg && !a[i].leashed && !a[i].ridden;
        leads += a[i].kind == ENT_ITEM && a[i].ta == 420;
    }
    CHECK("entity removal: the batch leaves what one-by-one removal leaves", same, "batch %d entities, one by one %d", na, nb);
    CHECK("entity removal: targets and leashes let go, two leads dropped, the rider off", cleared && leads == 2 && na == 6 + 2,
          "cleared %d leads %d entities %d", cleared, leads, na);
    kill_all_non_players(w);
    audit_close(w, p);
}

/* [perf3] world_is_entity_area_loaded (World.updateEntityWithOptionalForce's isAreaLoaded, kept with the middle chunk
 * while no chunk comes or goes) against the 25 look-ups it stands for: with every chunk of the square there, after
 * one of them is unloaded (every position whose 5 x 5 holds it must turn to no, the others stay), and after it is
 * back; block positions on both sides of zero and on chunk edges */
static int area_cache_agrees(World *w, int *yes) {
    int bad = 0;
    *yes = 0;
    for (int x = -70; x <= 70; x += 7)
        for (int z = -70; z <= 70; z += 5) {
            int plain = world_is_area_loaded(w, x - 32, 0, z - 32, x + 32, 0, z + 32);
            /* twice: the answer worked out, then the answer kept */
            if (world_is_entity_area_loaded(w, x, z) != plain || world_is_entity_area_loaded(w, x, z) != plain) bad++;
            *yes += plain;
        }
    return bad;
}
static void test_area_cache(const char *root) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/build/tmp/area_cache", root);
    char rm[1200];
    snprintf(rm, sizeof rm, "rm -rf \"%s\" 2>/dev/null", dir);
    if (system(rm)) { /* a missing directory is not a failure */ }
    char mk[1200];
    snprintf(mk, sizeof mk, "%s/build/tmp", root);
    dir_create_all(mk);
    World *w = world_create(dir, "area_cache", 4243, 1, "flat");
    if (!w) { CHECK("area cache: scratch world created", 0, "%s", dir); return; }
    for (int cx = -5; cx <= 4; cx++)
        for (int cz = -5; cz <= 4; cz++) world_get_chunk(w, cx, cz);
    int y0, y1, y2;
    int b0 = area_cache_agrees(w, &y0);
    world_unload_chunk(w, 1, -2);
    int b1 = area_cache_agrees(w, &y1);
    world_get_chunk(w, 1, -2);
    int b2 = area_cache_agrees(w, &y2);
    CHECK("area cache: the kept answer is the 25 look-ups' with the square loaded", b0 == 0 && y0 > 0, "%d differ, %d yes", b0, y0);
    CHECK("area cache: and after a chunk of it is unloaded", b1 == 0 && y1 > 0 && y1 < y0, "%d differ, %d yes (%d before)", b1, y1, y0);
    CHECK("area cache: and after it is loaded again", b2 == 0 && y2 == y0, "%d differ, %d yes (%d before)", b2, y2, y0);
    world_close(w);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    g_stone = block_by_name("stone")->default_state;
    printf("entity types registered: %d\n", entity_type_count());
    /* optional argv[2]: run only the groups whose name contains it (e.g. "audit" or "audit_projectiles") */
    const char *only = argc > 2 ? argv[2] : NULL;
#define RUN_GROUP(name, call) do { if (!only || strstr(name, only)) { call; } } while (0)
    RUN_GROUP("items2_active_hand", test_items2_active_hand(root));
    RUN_GROUP("halloween", test_halloween(root));
    RUN_GROUP("entity_persist", test_entity_persist(root));
    RUN_GROUP("flat", test_flat(root));
    RUN_GROUP("new_features", test_new_features(root));
    RUN_GROUP("structure_spawn_lists", test_structure_spawn_lists(root));
    RUN_GROUP("mod_spawn_lists", test_mod_spawn_lists(root));
    /* per-area line-by-line audit groups; each uses audit_open()/audit_close() */
    RUN_GROUP("audit_path", test_audit_path(root));
    RUN_GROUP("audit_aiA", test_audit_aiA(root));
    RUN_GROUP("audit_structmobs", test_audit_structmobs(root));
    RUN_GROUP("audit_framework", test_audit_framework(root));
    RUN_GROUP("audit_hostileA", test_audit_hostileA(root));
    RUN_GROUP("audit_hostileB", test_audit_hostileB(root));
    RUN_GROUP("audit_aiB", test_audit_aiB(root));
    RUN_GROUP("audit_proj", test_audit_proj(root));
    RUN_GROUP("audit_passiveC", test_audit_passiveC(root));
    RUN_GROUP("audit_hostileC", test_audit_hostileC(root));
    RUN_GROUP("audit_passiveB", test_audit_passiveB(root));
    RUN_GROUP("audit_passiveA", test_audit_passiveA(root));
    RUN_GROUP("hooks", test_hooks(root));
    RUN_GROUP("player_save", test_player_save(root));
    RUN_GROUP("sound_hooks", test_sound_hooks(root));
    RUN_GROUP("player_actions", test_player_actions(root));
    RUN_GROUP("parity_entities", test_parity_entities(root));
    RUN_GROUP("sweep_mobs", test_sweep_mobs(root));
    RUN_GROUP("removal_batch", test_removal_batch(root));
    RUN_GROUP("is_type_cache", test_is_type_cache(root));
    RUN_GROUP("area_cache", test_area_cache(root));
    RUN_GROUP("far_mob_ai", test_far_mob_ai(root));
#undef RUN_GROUP
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
