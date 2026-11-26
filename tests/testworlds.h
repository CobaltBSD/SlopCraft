/* testworlds.h - the one description of every world the tests open, under build/testgame/saves.
 *
 * Why this file exists. The tests used to open directories that somebody had made by hand months earlier and never
 * written down: deleting build/ took eight tests with it, and nothing in the tree said what the directories had to
 * contain. Every fixture is now declared here, and every test reaches its world through testworld_open(), so a
 * missing world is either rebuilt on the spot or reported with the command that rebuilds it.
 *
 * Two kinds of world:
 *
 *   TW_GENERATED  Our own generator makes it from the pinned seed, generator name and generator options below.
 *                 Nothing is copied and nothing is checked in: the same three numbers give the same world on any
 *                 machine. testworld_open() creates it if it is not there, so a generated world can never be the
 *                 stale hand-made state this file exists to prevent. Only level.dat is written; the chunks the
 *                 tests touch are generated on demand and (with World.read_only set) never saved.
 *
 *   TW_COPIED     A copy of one of the user's own saves, because the test needs data a real vanilla 1.12.2 client
 *                 wrote - which we cannot generate by definition. tests/testworlds.sh makes the copy; it is never
 *                 created here, and testworld_open() fails with that command in the message. `origin` names the
 *                 save it comes from and `why` says what the test needs out of it.
 *
 * Tests open worlds read-only (set World.read_only = 1 right after testworld_open) and never touch the user's own saves.
 * test_dragon is the exception: it writes into its own generated world, which is why dragontest is listed here.
 */
#ifndef SLOPCRAFT_TESTWORLDS_H
#define SLOPCRAFT_TESTWORLDS_H

#include "../src/world.h"
#include "../src/util.h"
#include <stdio.h>
#include <string.h>

enum { TW_GENERATED, TW_COPIED };

typedef struct TestWorldDef {
    const char *name;           /* folder under build/testgame/saves */
    int kind;                   /* TW_GENERATED or TW_COPIED */
    int64_t seed;               /* TW_GENERATED: pinned seed */
    const char *generator;      /* TW_GENERATED: "default", "flat", ... */
    const char *options;        /* TW_GENERATED: generatorOptions (the superflat preset, "" for default) */
    int game_type;
    const char *origin;         /* TW_COPIED: the save in the user's saves/ it is copied from */
    const char *why;            /* what the tests need from it */
} TestWorldDef;

/* The superflat preset for flat_test. 1.12.2 syntax: version;layers;biome;structures.
 *   3                                          preset version
 *   bedrock + 2 dirt + grass                   ground at y 0..3, so everything above y 4 is air and a test can
 *                                              place blocks at fixed coordinates without hitting terrain
 *   24                                         biome 24, Deep Ocean, so ocean monuments can generate
 *   village,biome_1,...,oceanmonument          ChunkGeneratorFlat's structure tokens. There is no "mansion" token
 *                                              in 1.12.2 (see ChunkGeneratorFlat's constructor: Village, Temple,
 *                                              Mineshaft, Stronghold and Monument are the only five it can make),
 *                                              which is why the cartographer trade test uses default_test. */
#define TW_FLAT_PRESET "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;24;village,biome_1,decoration,stronghold,mineshaft,dungeon,oceanmonument"

/* Seed 1234567890123 is the one tests/scripts/worldgen1.txt and worldgen2.txt already fly over: it has villages,
 * huts, a mesa, ocean monuments and a woodland mansion within reach of the origin. */
#define TW_SEED 1234567890123LL

static const TestWorldDef TEST_WORLDS[] = {
    { "flat_test", TW_GENERATED, TW_SEED, "flat", TW_FLAT_PRESET, 0, NULL,
      "a superflat world with nothing above y 4, so test_blocks, test_dispense, test_tiles and most of test_mobs "
      "can place blocks and mobs at fixed coordinates" },
    { "default_test", TW_GENERATED, TW_SEED, "default", "", 0, NULL,
      "the normal overworld generator with map features on, for the code paths a superflat world cannot reach - "
      "ChunkGeneratorFlat has no woodland mansion, so the cartographer's explorer-map trade needs this world" },
    { "dragontest", TW_GENERATED, 4242, "default", "", 1, NULL,
      "test_dragon's scratch world: the only test world that is written to (stronghold lookup, the End dimension, "
      "the DragonFight compound in level.dat)" },
    /* The only copy. test_core round-trips its level.dat through our NBT reader and writer byte for byte,
     * test_mobs scans its region files for chunks with entities and requires the entity list it writes back to be
     * identical to what the client wrote, and test_deflate uses every chunk in them as a java.util.zip.Deflater
     * oracle. None of that can be generated: the point is bytes a real vanilla 1.12.2 client produced. Only a
     * subset is copied - level.dat, data/ and the four region files around the origin; see tests/testworlds.sh. */
    { "halloween", TW_COPIED, 0, NULL, NULL, 0, "halloween - SolidState backup (question mark)",
      "three tests need chunk and level.dat bytes that a real vanilla 1.12.2 client wrote" },
};
#define TESTWORLD_COUNT ((int)(sizeof TEST_WORLDS / sizeof TEST_WORLDS[0]))

static inline const TestWorldDef *testworld_def(const char *name) {
    for (int i = 0; i < TESTWORLD_COUNT; i++)
        if (!strcmp(TEST_WORLDS[i].name, name)) return &TEST_WORLDS[i];
    return NULL;
}

/* <root>/build/testgame/saves/<name> */
static inline const char *testworld_dir(const char *root, const char *name, char *out, size_t n) {
    snprintf(out, n, "%s/build/testgame/saves/%s", root, name);
    return out;
}

static inline int testworld_exists(const char *root, const char *name) {
    char p[1200];
    char dir[1024];
    testworld_dir(root, name, dir, sizeof dir);
    snprintf(p, sizeof p, "%s/level.dat", dir);
    return file_exists(p);
}

/* Create a TW_GENERATED world's level.dat. Returns 1 if the world is there afterwards. */
static inline int testworld_create(const char *root, const char *name) {
    const TestWorldDef *d = testworld_def(name);
    char dir[1024];
    if (!d || d->kind != TW_GENERATED) return 0;
    testworld_dir(root, name, dir, sizeof dir);
    if (testworld_exists(root, name)) return 1;
    {
        char saves[1100];
        snprintf(saves, sizeof saves, "%s/build/testgame/saves", root);
        dir_create_all(saves);
    }
    {
        WorldSettings ws = {d->seed, d->game_type, 0, 1, 1, 0, d->generator, d->options};
        World *w = world_create_with(dir, d->name, &ws);
        if (!w) return 0;
        /* world_create_with has written level.dat already; read_only keeps world_close from also saving the
         * chunks gen_find_spawn happened to load, so the world on disk is level.dat and nothing else and every
         * test sees exactly the same set of generated chunks (none) - which findUnexplored depends on. */
        w->read_only = 1;
        world_close(w);
    }
    return testworld_exists(root, name);
}

/* The one way a test opens a test world. Generated worlds are created on demand; a missing copied world is a hard
 * error naming the script that makes it. The caller sets w->read_only (every test but test_dragon does). */
static inline World *testworld_open(const char *root, const char *name) {
    const TestWorldDef *d = testworld_def(name);
    char dir[1024];
    testworld_dir(root, name, dir, sizeof dir);
    if (!d) {
        fprintf(stderr, "test world '%s' is not declared in tests/testworlds.h\n", name);
        return NULL;
    }
    if (!testworld_exists(root, name)) {
        if (d->kind == TW_GENERATED) {
            if (!testworld_create(root, name)) {
                fprintf(stderr, "could not create the test world %s (seed %lld, generator %s)\n",
                        dir, (long long)d->seed, d->generator);
                return NULL;
            }
        } else {
            fprintf(stderr,
                    "\n*** missing test world: %s\n"
                    "    It is a copy of the save \"%s\" in your own game directory's saves/, kept\n"
                    "    because %s.\n"
                    "    Nothing creates it automatically. Run:  SAVES=<your saves folder> sh tests/testworlds.sh\n\n",
                    dir, d->origin ? d->origin : "?", d->why ? d->why : "the test needs real vanilla output");
            return NULL;
        }
    }
    {
        World *w = world_open(dir, 0);
        if (!w) fprintf(stderr, "could not open the test world %s\n", dir);
        return w;
    }
}

#endif
