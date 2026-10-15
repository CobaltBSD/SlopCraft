/* test_physics.c - checks player movement against vanilla 1.12.2 reference values on a flat stone platform.
 *
 * World: flat_test (tests/testworlds.h), opened read-only - never 1.12.2/saves. Nothing of the world itself is
 * measured: the test lays its own stone platform at y 200 and walks on that, so it only needs chunks to exist.
 *
 * Build + run from the project root (Git Bash), after make:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_physics.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_physics.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm \
 *     && (cd build && ./test_physics.exe ..)
 */
#include "../src/world.h"
#include "../src/player.h"
#include "../src/assets.h"
#include "testworlds.h"
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK_NEAR(what, got, want, tol) do { double g_ = (got), w_ = (want); int ok_ = fabs(g_ - w_) <= (tol); \
    printf("%-34s %10.5f (vanilla %10.5f) %s\n", what, g_, w_, ok_ ? "ok" : "MISMATCH"); if (!ok_) fails++; } while (0)

static Player *setup(World *w, double y) {
    Player *p = player_create(w);
    player_set_game_type(p, 0);
    entity_set_position(&p->e, 8.5, y, 8.5);
    p->e.prevPosX = p->e.lastTickPosX = p->e.posX;
    p->e.prevPosY = p->e.lastTickPosY = p->e.posY;
    p->e.prevPosZ = p->e.lastTickPosZ = p->e.posZ;
    p->e.rotationYaw = -90.0f;  /* facing +X */
    return p;
}

static double steady_speed(World *w, Player *p, int sprint, int sneak) {
    double last = p->e.posX, v = 0;
    for (int t = 0; t < 120; t++) {
        p->input.move_forward = sneak ? 0.3f : 1.0f;
        p->input.move_strafe = 0;
        p->input.sneak = sneak;
        p->sprint_key_down = sprint;
        player_tick(p);
        v = p->e.posX - last;
        last = p->e.posX;
    }
    return v * 20.0;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) return 1;
    World *w = testworld_open(root, "flat_test");
    if (!w) return 1;
    w->read_only = 1;
    BState stone = block_by_name("stone")->default_state;
    for (int cx = -1; cx <= 4; cx++) for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
    for (int x = 0; x < 64; x++)
        for (int z = 0; z < 16; z++) world_set_state(w, x, 200, z, stone, 2);

    Player *p = setup(w, 201.0);
    for (int t = 0; t < 5; t++) player_tick(p);
    CHECK_NEAR("resting y", p->e.posY, 201.0, 1e-9);
    CHECK_NEAR("walk speed (blocks/s)", steady_speed(w, p, 0, 0), 4.3171, 0.01);

    p = setup(w, 201.0);
    CHECK_NEAR("sprint speed (blocks/s)", steady_speed(w, p, 1, 0), 5.6123, 0.01);

    p = setup(w, 201.0);
    CHECK_NEAR("sneak speed (blocks/s)", steady_speed(w, p, 0, 1), 1.2952, 0.01);

    p = setup(w, 201.0);
    player_tick(p);
    player_tick(p);   /* first tick has onGround == false, exactly like vanilla */
    double top = p->e.posY;
    for (int t = 0; t < 40; t++) {
        p->input.jump = t == 0;
        player_tick(p);
        if (p->e.posY > top) top = p->e.posY;
    }
    CHECK_NEAR("jump apex (blocks)", top - 201.0, 1.2522, 0.001);

    /* free fall terminal velocity: motionY -> -3.92 blocks/tick */
    p = setup(w, 250.0);
    entity_set_position(&p->e, 100.5, 250.0, 8.5);
    for (int cx = 5; cx <= 7; cx++) world_get_chunk(w, cx, 0);
    for (int t = 0; t < 40; t++) player_tick(p);
    {
        double v = 0.0;
        for (int t = 0; t < 40; t++) v = (v - 0.08) * (double)0.98f;
        CHECK_NEAR("fall motionY after 40 ticks", p->e.motionY, v, 1e-9);
    }

    /* sneaking must not walk off an edge */
    p = setup(w, 201.0);
    entity_set_position(&p->e, 62.5, 201.0, 8.5);
    for (int t = 0; t < 60; t++) { p->input.move_forward = 0.3f; p->input.sneak = 1; player_tick(p); }
    printf("%-34s %10.5f (edge at 64.3)  %s\n", "sneak edge x", p->e.posX, p->e.posY == 201.0 && p->e.posX < 64.31 ? "ok" : "MISMATCH");
    if (!(p->e.posY == 201.0 && p->e.posX < 64.31)) fails++;

    /* step up half slab height: walk into a 0.5 high slab */
    BState slab = block_by_name("stone_slab")->default_state;
    world_set_state(w, 20, 201, 12, slab, 2);
    p = setup(w, 201.0);
    entity_set_position(&p->e, 17.5, 201.0, 12.5);
    for (int t = 0; t < 30; t++) { p->input.move_forward = 1.0f; player_tick(p); }
    CHECK_NEAR("stepped onto slab y", p->e.posY >= 201.5 || p->e.posX > 21.2 ? 201.5 : p->e.posY, 201.5, 1e-6);

    printf(fails ? "%d MISMATCHES\n" : "all physics checks match vanilla\n", fails);
    return fails != 0;
}
