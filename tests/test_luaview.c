/* test_luaview.c - sc.view and sc.lod (mod_lua_view.c) and what they reach in the engine: the render distance's maximum
 * and where it holds (options.txt, the slider's range, the integrated server's view), the simulation distance, the far
 * ring's detail, the horizon's settings and a mod's sampler; and the horizon's own parts that need no GL - the mesher
 * (the same cells give the same vertices, the walls and their shading) and the generator's heights (the very surface
 * setBlocksInChunk makes, at the points the horizon samples). The far ring's renderer is tests/test_render_chunks.c's.
 *
 * The mod it loads is tests/luaview/lview, copied into build/tmp/luaviewtest/mods by the test itself; the API's own
 * rules are asserts inside the mod (a failed one fails its load), the rest run through its /lview command. The
 * objects are the client's own, built with LuaJIT.
 *
 * Usage: test_luaview [root]   (sh tests/run.sh luaview, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/mods.h"
#include "../src/options.h"
#include "../src/render_lod.h"
#include "../src/gen.h"
#include "../src/gen_biome.h"
#include "../src/world.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void blocks_init(void);
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)

static void rm_tree_cb(void *ctx, const char *name, int is_dir);
static void rm_tree(const char *path) {
    dir_list(path, rm_tree_cb, (void *)path);
    remove(path);
    rmdir(path);
}
static void rm_tree_cb(void *ctx, const char *name, int is_dir) {
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", (const char *)ctx, name);
    if (is_dir) rm_tree(p);
    else remove(p);
}

typedef struct { const char *src, *dst; } CopyCtx;
static void copy_tree(const char *src, const char *dst);
static void copy_cb(void *ctx, const char *name, int is_dir) {
    const CopyCtx *c = ctx;
    char s[1400], d[1400];
    snprintf(s, sizeof s, "%s/%s", c->src, name);
    snprintf(d, sizeof d, "%s/%s", c->dst, name);
    if (is_dir) { copy_tree(s, d); return; }
    size_t len = 0;
    uint8_t *data = file_read(s, &len);
    if (!data || !file_write(d, data, len)) { printf("FAIL could not copy %s\n", s); fails++; }
    free(data);
}
static void copy_tree(const char *src, const char *dst) {
    CopyCtx c = {src, dst};
    dir_create_all(dst);
    dir_list(src, copy_cb, &c);
}

static char g_reply[1024];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }
static const char *lview(const char *a0, const char *a1) {
    char *argv[2] = {(char *)a0, (char *)a1};
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook("lview", "Tester", NULL, NULL, 4, a1 ? 2 : 1, argv, reply, NULL) != 1)
        snprintf(g_reply, sizeof g_reply, "(the command failed)");
    return g_reply;
}

/* ------------------------------------------------------------------ the distances */
static void test_distances(const char *dir) {
    /* what the mod's init left (its asserts ran through every clamp on the way) */
    CHECK(g_view_max == 96, "the maximum the mod set: %d", g_view_max);
    CHECK(g_options.render_distance == 48, "the distance the mod set: %d", g_options.render_distance);
    CHECK(g_view_sim == 16, "the simulation distance the mod set: %d", g_view_sim);
    CHECK(g_view_pending == 1, "the client's frame is told the distance moved");
    g_view_pending = 0;

    /* options.txt asking for more than the maximum in force: held to it, and let in when a larger one comes */
    char path[1200];
    snprintf(path, sizeof path, "%s/options.txt", dir);
    const char *text = "version:1343\nrenderDistance:120\n";
    file_write(path, (const uint8_t *)text, strlen(text));
    Options o;
    options_defaults(&o);
    options_load(&o, path);
    CHECK(o.render_distance == 96 && g_view_wanted == 120, "renderDistance:120 under a maximum of 96: %d (wanted %d)",
          o.render_distance, g_view_wanted);
    CHECK(options_set_view_max(&o, 128) == 1 && o.render_distance == 120, "a maximum of 128 lets the file's 120 in: %d",
          o.render_distance);
    CHECK(options_set_view_max(&o, 40) == 1 && o.render_distance == 40, "a smaller maximum takes the distance down: %d",
          o.render_distance);
    options_set_view_max(&o, 96);
    CHECK(o.render_distance == 40, "and a larger one again leaves it (the file's wish was met once): %d", o.render_distance);
    CHECK(options_set_view_distance(&o, 7) == 1 && o.render_distance == 7, "sc.view.set_distance's own clamp");

    /* the command, from the server's side as any mod code may be */
    CHECK(!strcmp(lview("max", "64"), "64") && g_view_max == 64, "set_max_distance from a command: %s", g_reply);
    CHECK(g_options.render_distance == 48, "48 fits under 64: %d", g_options.render_distance);
    CHECK(!strcmp(lview("max", "40"), "40") && g_options.render_distance == 40, "and is taken down to 40: %d",
          g_options.render_distance);
}

/* ------------------------------------------------------------------ the sampler */
static void test_sampler(void) {
    CHECK(g_lod_sampler_hook != NULL, "the mod's sampler is the horizon's");
    if (!g_lod_sampler_hook) return;
    int h = 0;
    uint32_t rgb = 0;
    mods_lock();
    int ok = g_lod_sampler_hook(16, 32, 8, &h, &rgb);
    int none = g_lod_sampler_hook(-16, 32, 8, &h, &rgb);
    mods_unlock();
    CHECK(ok == 1 && h == 78 && rgb == 0x123456, "the sampler's answer: %d %d %06x", ok, h, (unsigned)rgb);
    CHECK(none == 0, "nil from the sampler is no answer");
    CHECK(!strcmp(lview("asked", NULL), "2"), "asked twice: %s", g_reply);
    lview("nosampler", NULL);
    CHECK(g_lod_sampler_hook == NULL, "sc.lod.sampler(nil) takes it away");
}

/* ------------------------------------------------------------------ the frame's question
 * lod_active is asked every frame, mod or no mod: it reads one word that lod_configure keeps beside the settings */
static void test_switch(void) {
    LodSettings was, s;
    lod_get_settings(&was);
    s = was;
    s.enabled = 0;
    lod_configure(&s);
    CHECK(lod_active() == 0, "no horizon switched on: the frame's test says no");
    s.enabled = 1;
    lod_configure(&s);
    CHECK(lod_active() == 1, "switched on: the frame's test follows the settings");
    s.enabled = 0;
    lod_configure(&s);
    CHECK(lod_active() == 0, "and off again");
    lod_configure(&was);
}

/* ------------------------------------------------------------------ the mesher */
static void test_mesher(void) {
    enum { N = 8 };                     /* cells of 16 blocks: 8 x 8 a tile */
    uint8_t h[N * N];
    uint32_t rgb[N * N];
    int border[4 * 128];
    for (int i = 0; i < N * N; i++) { h[i] = 70; rgb[i] = 0x7FB238; }
    for (int i = 0; i < 4 * N; i++) border[i] = -1;
    uint32_t h1 = 0, h2 = 0;
    /* the tiles round it unknown: a skirt along each edge, as deep as a cell is wide, so no top floats over a gap */
    int v0 = lod_debug_mesh(16, h, rgb, border, &h1);
    CHECK(v0 == (N * N + 4 * N) * 6, "a flat tile among unknown ones: its tops and an edge of skirts: %d vertices", v0);
    float sk[6];
    int skirt_low = 0;
    for (int i = 0; i < v0; i++) { lod_debug_vertex(i, sk); skirt_low += sk[1] == 54.0f; }
    CHECK(skirt_low == 4 * N * 3, "the skirts reach 16 blocks down: %d corners at 54", skirt_low);
    for (int i = 0; i < 4 * N; i++) border[i] = 70;       /* the tiles round it as high: no walls at all */
    int v1 = lod_debug_mesh(16, h, rgb, border, &h1);
    CHECK(v1 == N * N * 6, "a flat tile is its tops alone: %d vertices", v1);
    /* one cell raised by 10: four walls round it, north/south shaded 0.8 and east/west 0.6 */
    h[3 * N + 4] = 80;
    int v2 = lod_debug_mesh(16, h, rgb, border, &h2);
    CHECK(v2 == (N * N + 4) * 6, "one raised cell adds its four walls: %d vertices", v2);
    int shades[3] = {0, 0, 0};
    float v[6];
    for (int i = 0; i < v2; i++) {
        lod_debug_vertex(i, v);
        if (v[3] == 0x7F && v[4] == 0xB2 && v[5] == 0x38) shades[0]++;
        else if (v[3] == (int)(0x7F * 0.8f + 0.5f) && v[4] == (int)(0xB2 * 0.8f + 0.5f)) shades[1]++;
        else if (v[3] == (int)(0x7F * 0.6f + 0.5f) && v[4] == (int)(0xB2 * 0.6f + 0.5f)) shades[2]++;
    }
    CHECK(shades[0] == N * N * 6 && shades[1] == 12 && shades[2] == 12, "tops, north/south and east/west walls: %d %d %d",
          shades[0], shades[1], shades[2]);
    /* the walls run from the neighbours' height to the cell's */
    int lo = 0, hi = 0;
    for (int i = N * N * 6; i < v2; i++) { lod_debug_vertex(i, v); if (v[1] == 70.0f) lo++; if (v[1] == 80.0f) hi++; }
    CHECK(lo + hi >= 24 && lo >= 12, "the walls span 70..80: %d low, %d high corners", lo, hi);
    /* the same cells mesh to the same bytes */
    uint32_t h3 = 0;
    int v3 = lod_debug_mesh(16, h, rgb, border, &h3);
    CHECK(v3 == v2 && h3 == h2, "deterministic: %08x %08x", (unsigned)h2, (unsigned)h3);
    /* a known neighbour across the tile's edge: a wall down to it, none where it is higher */
    for (int i = 0; i < N; i++) border[i] = 60;          /* -z: lower */
    for (int i = 0; i < N; i++) border[N + i] = 90;      /* +z: higher */
    uint32_t h4 = 0;
    int v4 = lod_debug_mesh(16, h, rgb, border, &h4);
    CHECK(v4 == v2 + N * 6, "walls down to a lower tile across the edge, none up to a higher: %d", v4);
    /* an unknown cell is not drawn, and its two neighbours skirt down beside it */
    for (int i = 0; i < 4 * N; i++) border[i] = 70;
    h[0] = 255;
    int v5 = lod_debug_mesh(16, h, rgb, border, NULL);
    CHECK(v5 == v2 + 6, "an unknown cell: no top of its own, a skirt from each of its two neighbours: %d", v5);
    /* finer cells: 2 blocks, 64 x 64 a tile */
    uint8_t *hf = xmalloc(64 * 64);
    uint32_t *cf = xmalloc(sizeof(uint32_t) * 64 * 64);
    for (int i = 0; i < 64 * 64; i++) { hf[i] = (uint8_t)(64 + (i % 64) / 8); cf[i] = 0x808080; }
    int bf[4 * 128];
    for (int i = 0; i < 4 * 64; i++) bf[i] = -1;
    int vf = lod_debug_mesh(2, hf, cf, bf, NULL);
    CHECK(vf == (64 * 64 + 7 * 64 + 4 * 64) * 6, "2-block cells, terraced in x, skirted: %d vertices", vf);
    /* 1-block cells: 128 x 128 a tile, next to the loaded terrain */
    uint8_t *h1b = xmalloc(128 * 128);
    uint32_t *c1b = xmalloc(sizeof(uint32_t) * 128 * 128);
    for (int i = 0; i < 128 * 128; i++) { h1b[i] = 64; c1b[i] = 0x808080; }
    for (int i = 0; i < 4 * 128; i++) bf[i] = 64;
    int v1b = lod_debug_mesh(1, h1b, c1b, bf, NULL);
    CHECK(v1b == 128 * 128 * 6, "1-block cells: one top each: %d vertices", v1b);
    free(h1b);
    free(c1b);
    free(hf);
    free(cf);
}

/* ------------------------------------------------------------------ a cell from its columns
 * What the user saw: on a plain, a horizon cell 16 blocks wide as high as the one tall column in it - a grey tower
 * reaching past the top of the screen. A cell is now as high as its columns but for the highest sixteenth, coloured
 * by what is at that height, and water when half of it is. */
static void test_reduce(void) {
    uint16_t hs[256];
    uint32_t cs[256];
    uint8_t ws[256];
    uint16_t h = 0;
    for (int i = 0; i < 256; i++) { hs[i] = 70; cs[i] = 0x7FB238; ws[i] = 0; }
    hs[37] = 200; cs[37] = 0x7D7D7D;                     /* one pillar of stone */
    uint32_t c = lod_debug_reduce(16, hs, cs, ws, &h);
    CHECK(h == 70 && c == 0x7FB238, "one tall column does not raise a 16-block cell: %d %06x", h, (unsigned)c);
    for (int i = 0; i < 40; i++) { hs[i * 6] = 76; cs[i * 6] = 0x3F6B2A; }   /* a wood: 40 canopy columns */
    c = lod_debug_reduce(16, hs, cs, ws, &h);
    CHECK(h == 76 && c == 0x3F6B2A, "a canopy over a sixteenth of the cell is its height and its colour: %d %06x", h, (unsigned)c);
    for (int i = 0; i < 256; i++) { hs[i] = i < 160 ? 63 : 70; cs[i] = i < 160 ? 0x3F76E4 : 0x7FB238; ws[i] = i < 160; }
    c = lod_debug_reduce(16, hs, cs, ws, &h);
    CHECK(h == 63 && c == 0x3F76E4, "a lake over half the cell keeps its level and its colour: %d %06x", h, (unsigned)c);
    uint16_t one = 91;
    uint32_t onec = 0x123456;
    c = lod_debug_reduce(1, &one, &onec, NULL, &h);
    CHECK(h == 91 && c == 0x123456, "a 1-block cell is its column: %d %06x", h, (unsigned)c);
}

/* ------------------------------------------------------------------ the seam's colours */
static void test_colours(void) {
    /* a tinted top: the sprite's average times the tint, rounded as the fixed-function modulate rounds */
    uint32_t c = lod_debug_top_color(0x8C8C8C, 0x91BD59);
    uint32_t want = (uint32_t)((0x8C * 0x91 + 127) / 255) << 16 | (uint32_t)((0x8C * 0xBD + 127) / 255) << 8 |
                    (uint32_t)((0x8C * 0x59 + 127) / 255);
    CHECK(c == want, "grass: %06x, wanted %06x", (unsigned)c, (unsigned)want);
    CHECK(lod_debug_top_color(0x123456, -1) == 0x123456, "untinted: the sprite's own");
    CHECK(lod_debug_top_color(0xFFFFFF, 0x3F76E4) == 0x3F76E4, "white under a tint is the tint");
}

/* ------------------------------------------------------------------ the generator's heights */
static void test_generator_heights(void) {
    ChunkGenerator *g = gen_create("default", "", 1234567, 0, 0);
    CHECK(g != NULL, "a generator");
    if (!g) return;
    int match = 0, total = 0, worst = 0;
    Primer *p = xcalloc(1, sizeof *p);
    for (int cx = -3; cx <= 3; cx += 3)
        for (int cz = -2; cz <= 4; cz += 3) {
            memset(p, 0, sizeof *p);
            overworld_fill_primer(g, cx, cz, p);
            int xs[16], zs[16], hs[16], bs[16];
            uint16_t tops[16];
            for (int i = 0; i < 16; i++) { xs[i] = cx * 16 + (i & 3) * 4; zs[i] = cz * 16 + (i >> 2) * 4; }
            CHECK(gen_lod_heights(g, xs, zs, 16, hs, tops, bs) == 1, "the overworld answers");
            for (int i = 0; i < 16; i++) {
                int lx = (i & 3) * 4, lz = (i >> 2) * 4, top = 0;
                for (int y = 255; y >= 0 && !top; y--) if (primer_get(p, lx, y, lz)) top = y + 1;
                if (top < gen_sea_level(g)) top = gen_sea_level(g);
                int d = abs(top - hs[i]);
                if (d > worst) worst = d;
                match += d == 0;
                total++;
            }
        }
    free(p);
    printf("generator heights: %d of %d points exactly setBlocksInChunk's surface, worst %d blocks off\n", match, total, worst);
    CHECK(match * 100 >= total * 95 && worst <= 1, "the horizon's heights are the terrain's: %d/%d, worst %d", match, total, worst);
    /* a flat world: its layers' top, the same everywhere */
    ChunkGenerator *f = gen_create("flat", "", 1, 0, 0);
    int xs[2] = {0, 5000}, zs[2] = {0, -7000}, hs[2], bs[2];
    uint16_t tops[2];
    CHECK(f && gen_lod_heights(f, xs, zs, 2, hs, tops, bs) == 1 && hs[0] == 4 && hs[1] == 4 && (tops[0] >> 4) == 2,
          "the flat world's top: grass at 4 (%d %d %d)", hs[0], hs[1], tops[0] >> 4);
    ChunkGenerator *n = gen_create("default", "", 1, -1, 0);
    CHECK(n && gen_lod_heights(n, xs, zs, 2, hs, tops, bs) == 0, "the Nether has no horizon");
    gen_destroy(n);
    gen_destroy(f);
    gen_destroy(g);
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char dir[1024], path[1200], src[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(dir, sizeof dir, "%s/build/tmp/luaviewtest", root);
    rm_tree(dir);
    snprintf(path, sizeof path, "%s/mods/lview", dir);
    snprintf(src, sizeof src, "%s/tests/luaview/lview", root);
    copy_tree(src, path);
    options_defaults(&g_options);
    g_options.render_distance = 12;

    mods_init(dir);
    CHECK(mods_count() == 1, "the test mod did not load (its asserts are in tests/luaview/lview/init.lua; see the log)");
    blocks_init();
    if (mods_count() == 1) {
        test_distances(dir);
        test_sampler();
    }
    test_mesher();
    test_switch();
    test_reduce();
    test_colours();
    test_generator_heights();

    mods_shutdown();
    LodSettings s;
    lod_get_settings(&s);
    CHECK(g_view_max == 32 && g_view_sim == 32 && !s.enabled, "the mods gone, the view is vanilla's again: %d %d %d",
          g_view_max, g_view_sim, s.enabled);
    printf("test_luaview: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
