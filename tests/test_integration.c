/* test_integration.c - headless end-to-end check: registries, assets, model baking, world loading, player physics.
 * World: the halloween copy under build/testgame/saves (tests/testworlds.h; never the user's saves). This one wants a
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

/* TextureUtil.generateMipmapData / blendColors exactly as vanilla writes them, with Math.pow on every channel: the
 * reference for model.c, whose blendColors remembers pow's answers (gamma_out). Every texel of the stitched atlas,
 * both branches (blendColors' transparent and opaque sums: the flag comes from the first pixels, forced each way). */
#include <math.h>
static float ref_gamma[256];
static void ref_blend(const uint8_t *p[4], int transparent, uint8_t *out) {
    if (transparent) {
        float fa = 0, fr = 0, fg = 0, fb = 0;
        for (int i = 0; i < 4; i++) {
            if (p[i][3] == 0) continue;
            fa += ref_gamma[p[i][3]]; fr += ref_gamma[p[i][0]]; fg += ref_gamma[p[i][1]]; fb += ref_gamma[p[i][2]];
        }
        fa /= 4.0f; fr /= 4.0f; fg /= 4.0f; fb /= 4.0f;
        int a = (int)(pow((double)fa, 0.45454545454545453) * 255.0);
        int r = (int)(pow((double)fr, 0.45454545454545453) * 255.0);
        int g = (int)(pow((double)fg, 0.45454545454545453) * 255.0);
        int b = (int)(pow((double)fb, 0.45454545454545453) * 255.0);
        if (a < 96) a = 0;
        out[0] = (uint8_t)r; out[1] = (uint8_t)g; out[2] = (uint8_t)b; out[3] = (uint8_t)a;
        return;
    }
    for (int c = 0; c < 4; c++) {
        float f = ref_gamma[p[0][c]], f2 = ref_gamma[p[1][c]], f3 = ref_gamma[p[2][c]], f4 = ref_gamma[p[3][c]];
        float f5 = (float)pow((double)(f + f2 + f3 + f4) * 0.25, 0.45454545454545453);
        out[c] = (uint8_t)(int)((double)f5 * 255.0);
    }
}

static int mips_check(void) {
    for (int n = 0; n < 256; n++) ref_gamma[n] = (float)pow((double)((float)n / 255.0f), 2.2);
    int w = g_block_atlas.width, h = g_block_atlas.height, levels = 4, bad = 0;
    if (!g_block_atlas.pixels || w < 16 || h < 16) return 0;
    uint8_t *img = xmalloc((size_t)w * (size_t)h * 4);
    for (int pass = 0; pass < 2; pass++) {
        memcpy(img, g_block_atlas.pixels, (size_t)w * (size_t)h * 4);
        for (int i = 0; i <= levels; i++) img[i * 4 + 3] = pass ? 255 : 0;   /* blendColors' transparent flag */
        uint8_t **got = models_generate_mips(img, w, h, levels);
        const uint8_t *prev = img;
        for (int l = 1; l <= levels; l++) {
            int pw = w >> (l - 1), n4 = w >> l, n5 = h >> l, n6 = n4 << 1;
            uint8_t *ref = xcalloc((size_t)((pw * (h >> (l - 1))) >> 2) + 1, 4);
            for (int i = 0; i < n4; i++)
                for (int j = 0; j < n5; j++) {
                    int n7 = 2 * (i + j * n6);
                    const uint8_t *p[4] = {prev + n7 * 4, prev + (n7 + 1) * 4, prev + (n7 + n6) * 4, prev + (n7 + 1 + n6) * 4};
                    ref_blend(p, !pass, ref + (i + j * n4) * 4);
                }
            if (memcmp(ref, got[l], (size_t)n4 * (size_t)n5 * 4)) bad++;
            if (l > 1) free((void *)prev);
            prev = ref;
        }
        free((void *)prev);
        for (int l = 1; l <= levels; l++) free(got[l]);
        free(got);
    }
    free(img);
    printf("atlas mipmaps (%dx%d, %d levels, both blendColors branches) against Math.pow: %d levels differ\n", w, h,
           levels, bad);
    return bad;
}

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
    int mips_bad = mips_check();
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

    /* build/testgame only: tests never open the user's own saves */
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
    if (mips_bad) { printf("FAIL: the atlas mipmaps differ from Math.pow's\n"); return 1; }
    return 0;
}
