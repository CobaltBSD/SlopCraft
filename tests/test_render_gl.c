/* test_render_gl.c - the GL fast paths' pure parts (src/render_gl.c, src/render_terrain_glsl.c), with no GL context:
 *   - rb_*: the batch captures exactly the vertices and attributes immediate mode would have sent, in order, and only
 *     the attributes the batch set become arrays;
 *   - glx_*: SC_GLOFF turns a path off at registration, glx_switch flips it, unknown names are refused;
 *   - TerrainVertex16 (UltraFPS): positions on the 1/16-block grid, atlas coordinates on a power-of-two atlas's
 *     texel grid (and its 1/16 subdivisions) and integral lightmap coordinates survive tsh_pack exactly; anything
 *     else rounds by at most half a step.
 *
 * Build (Git Bash, project root):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc tests/test_render_gl.c src/render_gl.c \
 *     src/render_terrain_glsl.c src/util.c -o build/test_render_gl.exe -lopengl32 && ./build/test_render_gl.exe
 */
#include "../src/render_gl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the platform layer render_gl.c reaches: no GL entry points beyond 1.1, a clock */
void *plat_gl_proc(const char *name) { (void)name; return NULL; }
double plat_time(void) { return 0.0; }

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_batch_capture(void) {
    /* rb_begin opens a batch; the vertices are read back before rb_end submits them */
    rb_begin(GL_QUADS);
    CHECK(g_rb.open == 1, "batch open");
    rb_color4f(0.25f, 0.5f, 0.75f, 1.0f);
    rb_texcoord2f(0.125f, 0.5f);
    rb_vertex3f(1, 2, 3);
    rb_texcoord2d(0.25, 0.75);
    rb_vertex3f(4, 5, 6);
    rb_color4ub(255, 0, 51, 128);
    rb_vertex2f(7, 8);
    CHECK(g_rb.n == 3, "three vertices, got %d", g_rb.n);
    CHECK(g_rb.used == (RB_COLOR | RB_TEX), "colour and texture used, normal not (used %u)", g_rb.used);
    const RbVertex *v = g_rb.v;
    CHECK(v[0].x == 1 && v[0].y == 2 && v[0].z == 3, "vertex 0 position");
    CHECK(v[0].r == 0.25f && v[0].g == 0.5f && v[0].b == 0.75f && v[0].a == 1.0f, "vertex 0 colour");
    CHECK(v[0].u == 0.125f && v[0].v == 0.5f, "vertex 0 texcoord");
    CHECK(v[1].u == 0.25f && v[1].v == 0.75f, "vertex 1 texcoord (glTexCoord2d as floats)");
    CHECK(v[1].r == 0.25f, "vertex 1 keeps the current colour");
    CHECK(v[2].r == 1.0f && v[2].g == 0.0f && v[2].b == 51.0f / 255.0f && v[2].a == 128.0f / 255.0f,
          "glColor4ub is c / 255");
    CHECK(v[2].z == 0.0f && v[2].u == 0.25f, "glVertex2f is z 0; texcoord stays current");
    rb_end();
    CHECK(g_rb.open == 0 && g_rb.n == 0 && g_rb.used == 0, "rb_end closes and empties the batch");

    /* a second rb_begin inside an open batch closes the first */
    rb_begin(GL_QUADS);
    rb_vertex3f(0, 0, 0);
    rb_begin(GL_LINES);
    CHECK(g_rb.n == 0 && g_rb.mode == GL_LINES, "nested begin flushes the open batch");
    rb_normal3f(0, 1, 0);
    rb_vertex3f(1, 1, 1);
    CHECK(g_rb.used == RB_NORMAL && g_rb.v[0].ny == 1.0f, "normal captured");
    rb_end();

    /* a batch whose colour is first set after a vertex back-fills the earlier vertices with GL's current colour
     * (no context here: glGetFloatv leaves its default, opaque black) */
    rb_begin(GL_QUADS);
    rb_vertex3f(0, 0, 0);
    rb_color4f(1, 1, 1, 1);
    rb_vertex3f(1, 0, 0);
    CHECK(g_rb.used == RB_COLOR, "colour used");
    CHECK(g_rb.v[1].r == 1.0f, "vertex after the colour takes it");
    CHECK(g_rb.v[0].a == 1.0f, "vertex before it is back-filled");
    rb_end();
}

static void test_switches(void) {
    static int a = -1, b = -1;
    glx_register("testa", &a);
    glx_register("testb", &b);
    CHECK(a == 1, "testa on by default");
    CHECK(b == 0, "testb off through SC_GLOFF");
    CHECK(glx_switch("testa", 0) == 1 && a == 0, "testa switched off");
    CHECK(glx_switch("testb", 1) == 1 && b == 1, "testb switched on");
    CHECK(glx_switch("nosuchpath", 1) == 0, "unknown path refused");
    CHECK(rb_enabled() == 1, "batching on by default");
    CHECK(glx_switch("batch", 0) == 1 && rb_enabled() == 0, "batching switched off");
    rb_begin(GL_QUADS);        /* off: immediate mode, nothing collected (no context: the GL calls do nothing) */
    CHECK(g_rb.open == 0, "no batch opened while off");
    rb_end();
    glx_switch("batch", 1);
}

static void test_terrain_vertex(void) {
    const uint8_t rgba[4] = {10, 20, 30, 255};
    TerrainVertex16 o;
    int bad = 0;
    /* every 1/16 of a block over a region (128 columns of 16) with a block of slack each side, all heights */
    for (int xi = -16 * 16; xi <= 129 * 16 && bad < 5; xi += 3)
        for (int yi = 0; yi <= 256 * 16 && bad < 5; yi += 7) {
            float x = (float)xi / 16.0f, y = (float)yi / 16.0f, z = (float)(xi + yi % 32) / 16.0f;
            tsh_pack(&o, x, y, z, 0, 0, rgba, 0, 0);
            float dx = (float)o.x / 128.0f, dy = (float)o.y / 128.0f + 128.0f, dz = (float)o.z / 128.0f;
            if (dx != x || dy != y || dz != z) { bad++; CHECK(0, "position %g %g %g came back %g %g %g", x, y, z, dx, dy, dz); }
        }
    CHECK(bad == 0, "grid positions exact");
    /* off-grid positions round to the nearest 1/128 */
    float worst = 0.0f;
    for (int i = 0; i < 10000; i++) {
        float x = (float)i * 0.0127f;
        tsh_pack(&o, x, 64.3333f, 0, 0, 0, rgba, 0, 0);
        float e = fabsf((float)o.x / 128.0f - x);
        if (e > worst) worst = e;
    }
    CHECK(worst <= 1.0f / 256.0f + 1e-6f, "off-grid error %g above half a step", worst);
    /* atlas coordinates: texel edges of atlases up to 8192 wide, and sixteenths of a texel of a 1024 atlas */
    bad = 0;
    for (int w = 16; w <= 8192 && bad < 5; w *= 2)
        for (int k = 0; k < w && bad < 5; k += (w > 1024 ? 7 : 1)) {
            float u = (float)k / (float)w;
            tsh_pack(&o, 0, 0, 0, u, u, rgba, 0, 0);
            if ((float)o.u / 65536.0f != u || (float)o.v / 65536.0f != u) { bad++; CHECK(0, "uv %g (atlas %d) came back %g", u, w, (float)o.u / 65536.0f); }
        }
    for (int k = 0; k < 1024 * 16 && bad < 5; k++) {
        float u = (float)k / (1024.0f * 16.0f);
        tsh_pack(&o, 0, 0, 0, u, 0, rgba, 0, 0);
        if ((float)o.u / 65536.0f != u) { bad++; CHECK(0, "sub-texel uv %g came back %g", u, (float)o.u / 65536.0f); }
    }
    CHECK(bad == 0, "atlas coordinates exact");
    tsh_pack(&o, 0, 0, 0, 1.0f, 1.0f, rgba, 0, 0);
    CHECK(o.u == 65535 && o.v == 65535, "u = 1 clamps to the last step");
    for (int l = 0; l <= 240; l += 16) {
        tsh_pack(&o, 0, 0, 0, 0, 0, rgba, (float)l, (float)(240 - l));
        CHECK(o.sky == l && o.blk == 240 - l, "lightmap coordinates %d exact", l);
    }
    tsh_pack(&o, 0, 0, 0, 0, 0, rgba, 0, 0);
    CHECK(o.r == 10 && o.g == 20 && o.b == 30 && o.a == 255, "colour copied");
    CHECK(sizeof(TerrainVertex16) == 16, "the vertex is 16 bytes (%d)", (int)sizeof(TerrainVertex16));
    CHECK(tsh_init(0) == 0 && !tsh_active(), "the program stays off without UltraFPS");
}

int main(void) {
#ifdef _WIN32
    _putenv("SC_GLOFF=testb,other");
#else
    setenv("SC_GLOFF", "testb,other", 1);
#endif
    test_batch_capture();
    test_switches();
    test_terrain_vertex();
    printf("test_render_gl: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
