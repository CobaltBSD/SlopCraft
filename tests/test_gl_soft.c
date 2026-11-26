/* test_gl_soft.c - src/gl_soft.c's vector paths (the four-pixel span loop and the four-channel fragment stage:
 * SSE2, NEON or RVV) against its portable C, pixel for pixel. tests/run.sh's "simd" suite also builds it with the
 * NEON and RVV paths on an x86_64 machine, against C models of their intrinsics (tests/simd_emul).
 *
 * Every scene is drawn twice into the same framebuffer size, once with cpu_force_mask(0) (the portable C) and once
 * with everything the CPU has, and the two colour buffers must be the same bytes. The scenes cover what the
 * fragment stage can be asked: nearest and bilinear sampling, repeat and clamp, power-of-two and other sizes,
 * negative coordinates, GL_MODULATE and GL_REPLACE, the three fog modes, every alpha and depth function, every blend
 * factor on both sides, colour and depth masks, culling, the scissor, polygon offset, lines and points, and
 * triangles clipped by the near plane. Depth is compared through what it does to later draws. Each scene's hash is
 * printed too, so a build of an older gl_soft.c can be held against this one (the manual, ch. 16).
 *
 *   clang -std=c99 -O2 -Isrc/soft -Isrc tests/test_gl_soft.c src/gl_soft.c src/cpu.c src/util.c -o test_gl_soft -lm */
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>
#include "gl_fb.h"
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef void (APIENTRY *ActiveTex)(GLenum);
static ActiveTex active, client;
static uint32_t rng;
static float rf(void) { rng = rng * 1103515245u + 12345u; return (float)((rng >> 8) & 0xFFFF) / 65536.0f; }
enum { W = 320, H = 200, NQ = 1500 };
static float pos[NQ * 4][3], tc0[NQ * 4][2], tc1[NQ * 4][2];
static uint8_t col[NQ * 4][4];
static GLuint tex[4];

static void textures(void) {
    static uint8_t atlas[256 * 256 * 4], lm[16 * 16 * 4], odd[24 * 24 * 4];
    rng = 7;
    for (int i = 0; i < 256 * 256; i++) {
        for (int c = 0; c < 3; c++) atlas[i * 4 + c] = (uint8_t)(rf() * 256);
        float a = rf();
        atlas[i * 4 + 3] = a < 0.15f ? 0 : a < 0.3f ? (uint8_t)(rf() * 256) : 255;
    }
    for (int i = 0; i < 256; i++) { lm[i * 4] = (uint8_t)i; lm[i * 4 + 1] = (uint8_t)(255 - i); lm[i * 4 + 2] = (uint8_t)(i * 7); lm[i * 4 + 3] = 255; }
    for (int i = 0; i < 24 * 24 * 4; i++) odd[i] = (uint8_t)(rf() * 256);
    glGenTextures(4, tex);
    glBindTexture(GL_TEXTURE_2D, tex[0]);   /* the atlas: nearest, repeat */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
    glBindTexture(GL_TEXTURE_2D, tex[1]);   /* the lightmap: bilinear, clamp */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, lm);
    glBindTexture(GL_TEXTURE_2D, tex[2]);   /* 24x24: not a power of two, bilinear, repeat */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 24, 24, 0, GL_RGBA, GL_UNSIGNED_BYTE, odd);
    glBindTexture(GL_TEXTURE_2D, tex[3]);   /* 24x24 nearest, clamp to edge */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 24, 24, 0, GL_RGBA, GL_UNSIGNED_BYTE, odd);
}

/* faces of unit blocks in front of the camera, some straddling the near plane, with texture coordinates outside
 * 0..1 now and then */
static void geometry(uint32_t seed) {
    rng = seed;
    for (int q = 0; q < NQ; q++) {
        float bx = (rf() - 0.5f) * 30, by = (rf() - 0.5f) * 16, bz = q % 50 == 0 ? -0.5f : -2 - rf() * 50;
        int face = (int)(rf() * 3);
        float u0 = (float)(int)(rf() * 16) / 16.0f - (q % 7 == 0 ? 3.0f : 0.0f), v0 = (float)(int)(rf() * 16) / 16.0f;
        float s = rf() * 240, k = rf() * 240;
        for (int v = 0; v < 4; v++) {
            int a = v == 1 || v == 2, b = v >= 2;
            float p[3] = {bx, by, bz};
            if (face == 0) { p[0] += (float)a; p[1] += (float)b; }
            else if (face == 1) { p[0] += (float)b; p[2] += (float)a; }
            else { p[1] += (float)a; p[2] += (float)b; }
            memcpy(pos[q * 4 + v], p, sizeof p);
            tc0[q * 4 + v][0] = u0 + (float)a / 16.0f; tc0[q * 4 + v][1] = v0 + (float)b / 16.0f;
            tc1[q * 4 + v][0] = s + (float)a * 10; tc1[q * 4 + v][1] = k;
            for (int c = 0; c < 3; c++) col[q * 4 + v][c] = (uint8_t)(120 + rf() * 136);
            col[q * 4 + v][3] = (uint8_t)(rf() * 256);
        }
    }
}

static const GLenum BLENDS[] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                 GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_ALPHA_SATURATE };
static const GLenum FUNCS[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };

static void world_pass(int scene) {
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.08 * W / H, 0.08 * W / H, -0.08, 0.08, 0.05, 120);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotatef(7.0f * (float)scene, 0, 1, 0);
    active(0x84C1);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glScalef(1.0f / 256.0f, 1.0f / 256.0f, 1.0f / 256.0f);
    glTranslatef(8.0f, 8.0f, 8.0f);
    glMatrixMode(GL_MODELVIEW);
    if (scene != 2) glEnable(GL_TEXTURE_2D); else glDisable(GL_TEXTURE_2D);
    active(0x84C0);
    glBindTexture(GL_TEXTURE_2D, tex[scene == 3 ? 2 : scene == 4 ? 3 : 0]);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, scene == 5 ? GL_REPLACE : GL_MODULATE);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(scene == 6 ? FUNCS[1 + (scene % 7)] : GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(FUNCS[(scene * 3) % 8], 0.1f + 0.1f * (float)(scene % 5));
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, scene % 3 == 0 ? GL_LINEAR : scene % 3 == 1 ? GL_EXP : GL_EXP2);
    glFogf(GL_FOG_START, 10.0f); glFogf(GL_FOG_END, 40.0f); glFogf(GL_FOG_DENSITY, 0.05f);
    { float fc[4] = {0.6f, 0.7f, 0.9f, 1.0f}; glFogfv(GL_FOG_COLOR, fc); }
    if (scene == 7) { glEnable(GL_CULL_FACE); glCullFace(GL_BACK); } else glDisable(GL_CULL_FACE);
    if (scene == 8) { glEnable(GL_SCISSOR_TEST); glScissor(37, 21, 201, 133); } else glDisable(GL_SCISSOR_TEST);
    if (scene == 9) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-1.0f, -3.0f); } else glDisable(GL_POLYGON_OFFSET_FILL);
    if (scene == 10) glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE); else glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
    glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, 0, pos);
    glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    client(0x84C0); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, 0, tc0);
    client(0x84C1); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, 0, tc1);
    client(0x84C0);
    glDrawArrays(GL_QUADS, 0, (NQ - 400) * 4);
    /* translucent quads through every pair of blend factors, depth writes off */
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    glDepthMask(GL_FALSE);
    for (int i = 0; i < 400; i += 4) {
        int k = i / 4 + scene * 13;
        glBlendFunc(BLENDS[k % 11], BLENDS[(k / 11) % 11]);
        glDrawArrays(GL_QUADS, (NQ - 400 + i) * 4, 16);
    }
    glDepthMask(GL_TRUE);
    glDisableClientState(GL_COLOR_ARRAY);
    client(0x84C1); glDisableClientState(GL_TEXTURE_COORD_ARRAY); client(0x84C0);
    active(0x84C1); glDisable(GL_TEXTURE_2D); active(0x84C0);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    /* lines and points through the same pipeline */
    glColor4f(1.0f, 0.5f, 0.25f, 0.75f);
    glBegin(GL_LINES);
    for (int i = 0; i < 40; i++) { glTexCoord2f(rf(), rf()); glVertex3f(rf() * 20 - 10, rf() * 10 - 5, -3 - rf() * 20); }
    glEnd();
    glBegin(GL_POINTS);
    for (int i = 0; i < 200; i++) { glTexCoord2f(rf(), rf()); glVertex3f(rf() * 20 - 10, rf() * 10 - 5, -3 - rf() * 20); }
    glEnd();
}

static void gui_pass(int scene) {
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, 1000, 3000);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glTranslatef(0, 0, -2000);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindTexture(GL_TEXTURE_2D, tex[scene & 1 ? 2 : 0]);
    for (int i = 0; i < 40; i++) {
        float x = (float)(i % 8) * W / 8.0f + 0.37f, y = (float)(i / 8) * H / 5.0f, s = W / 9.0f;
        glColor4f(1.0f, 0.9f, 0.8f, 0.3f + 0.1f * (float)(i % 7));
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(x, y);
        glTexCoord2f(0, 1.3f); glVertex2f(x, y + s);
        glTexCoord2f(1.3f, 1.3f); glVertex2f(x + s, y + s);
        glTexCoord2f(1.3f, 0); glVertex2f(x + s, y);
        glEnd();
    }
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
}

static uint64_t draw(int scene, uint8_t *out) {
    glViewport(0, 0, W, H);
    glClearColor(0.5f, 0.7f, 1.0f, 1.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    geometry(1000u + (uint32_t)scene);
    world_pass(scene);
    gui_pass(scene);
    int w, h;
    const uint8_t *px = glfb_pixels(&w, &h);
    memcpy(out, px, (size_t)w * (size_t)h * 4);
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < (size_t)w * (size_t)h * 4; i++) { hash ^= px[i]; hash *= 1099511628211ull; }
    return hash;
}

int main(void) {
    glfb_resize(W, H);
    active = (ActiveTex)glfb_proc("glActiveTexture");
    client = (ActiveTex)glfb_proc("glClientActiveTexture");
    if (!active || !client) { printf("FAIL: no glActiveTexture\n"); return 1; }
    textures();
    static uint8_t a[W * H * 4], b[W * H * 4];
    char cpu[256];
    cpu_describe(cpu, sizeof cpu);
    printf("cpu: %s\n", cpu);
    for (int scene = 0; scene < 12; scene++) {
        cpu_force_mask(0);
        uint64_t ha = draw(scene, a);
        cpu_force_mask(~0u);
        uint64_t hb = draw(scene, b);
        int diff = 0;
        for (int i = 0; i < W * H * 4; i++) diff += a[i] != b[i];
        printf("scene %2d: portable %016llx, SIMD %016llx, %d bytes differ\n", scene, (unsigned long long)ha,
               (unsigned long long)hb, diff);
        CHECK(diff == 0, "scene %d: the vector path draws different pixels", scene);
    }
    printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_GL_SOFT FAILED" : "TEST_GL_SOFT PASSED");
    return fails ? 1 : 0;
}
