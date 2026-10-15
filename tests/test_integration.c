/* test_integration.c - headless end-to-end check: registries, assets, model baking, world loading, player physics.
 * World: the halloween copy under build/testgame/saves (tests/testworlds.h; never 1.12.2/saves). This one wants a
 * save a real client wrote - real chunks, a real saved player - because loading one end to end is the point.
 * Pass another declared world name as the second argument to open that one instead.
 *
 * Build + run from the project root (Git Bash), after make:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_integration.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_integration.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm \
 *     && (cd build && ./test_integration.exe ..)
 */
#include "../src/world.h"
#include "../src/player.h"
#include "../src/model.h"
#include "../src/assets.h"
#include "testworlds.h"
#include "../src/platform.h"
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    const char *save = argc > 2 ? argv[2] : "halloween";   /* build/testgame/saves/halloween, a copy of the real save */
    double t0 = plat_time();
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init failed\n"); return 1; }
    double t1 = plat_time();
    if (!models_init()) { fprintf(stderr, "models_init failed\n"); return 1; }
    double t2 = plat_time();
    printf("blocks+items+assets %.2fs, models %.2fs, atlas %dx%d sprites %d\n", t1 - t0, t2 - t1,
           g_block_atlas.width, g_block_atlas.height, g_block_atlas.sprite_count);
    /* sanity: states without models */
    int missing = 0, total = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        const Block *b = BLOCKS[id];
        if (!b) continue;
        for (int i = 0; i < b->state_count; i++) {
            BState s = BS_MAKE(id, i);
            char f[128], v[256];
            if (!b->cls->model_location(b, s, f, sizeof f, v, sizeof v)) continue;
            const BakedModel *parts[8];
            total++;
            if (models_get_for_state(s, 0, 0, 0, parts, 8) <= 0) {
                if (missing < 15) printf("  no model: %s #%s\n", f, v);
                missing++;
            }
        }
    }
    printf("states with model locations: %d, missing models: %d\n", total, missing);

    /* build/testgame only: tests never open the real 1.12.2/saves */
    World *w = testworld_open(root, save);
    if (!w) return 1;
    w->read_only = 1;
    Player *p = player_create(w);
    player_load(p, w->info.player);
    if (!w->info.player) player_spawn_at_world_spawn(p);
    int pcx = floor_i(p->e.posX) >> 4, pcz = floor_i(p->e.posZ) >> 4;
    double t3 = plat_time();
    world_request_chunks(w, pcx, pcz, 6, 1000);
    printf("player at %.2f %.2f %.2f, loaded %d chunks in %.2fs\n", p->e.posX, p->e.posY, p->e.posZ, w->chunk_count, plat_time() - t3);
    {
        int sections = 0, nonair = 0;
        for (int i = 0; i < w->chunk_hash_cap; i++)
            for (Chunk *c = w->chunk_hash[i]; c; c = c->hash_next)
                for (int k = 0; k < CHUNK_SECTIONS; k++) if (c->sections[k]) { sections++; nonair += c->sections[k]->block_ref_count; }
        printf("sections %d, non-air blocks %d, game type %d flying %d, height at player %d\n", sections, nonair,
               p->game_type, p->is_flying, world_get_height(w, floor_i(p->e.posX), floor_i(p->e.posZ)));
    }
    int bx = floor_i(p->e.posX), by = floor_i(p->e.posY), bz = floor_i(p->e.posZ);
    for (int y = by + 2; y >= by - 3; y--) {
        char name[256];
        bs_to_string(world_get_actual_state(w, bx, y, bz), name, sizeof name);
        printf("  y=%d %s light sky=%d block=%d\n", y, name, world_get_light_for(w, LIGHT_SKY, bx, y, bz), world_get_light_for(w, LIGHT_BLOCK, bx, y, bz));
    }
    /* simulate 5 seconds of walking forward */
    double sy = p->e.posY;
    for (int t = 0; t < 100; t++) {
        p->input.move_forward = 1.0f;
        world_tick(w);
        player_tick(p);
    }
    printf("after walking 100 ticks: %.2f %.2f %.2f onGround=%d (start y %.2f) health %.1f\n", p->e.posX, p->e.posY, p->e.posZ, p->e.onGround, sy, p->e.health);
    printf("scheduled ticks pending: %d\n", w->tick_count);
    return 0;
}
