/* test_platform.c - smoke test for the platform layer. Which of the three implementations of src/platform.h it
 * tests is decided by which one is linked, and the test asks plat_is_headless() which that was.
 *
 * Linked against src/platform_headless.c + src/gl_null.c (what the recipe below builds, and what the suite runs)
 * it is the unattended mode: no window, no window system, no GL driver, nothing read from the desktop, so it runs
 * on a machine with no display and while the machine is in use. It pushes a scripted burst of input through
 * plat_inject_event / plat_inject_mouse and checks that the events come back out of plat_poll_event with the right
 * fields, that plat_key_down / plat_mouse_down / plat_get_mouse / plat_mouse_delta track them, that grab,
 * fullscreen and plat_open_url are inert, and that the null GL keeps the state the client reads back: the matrix
 * stack, the enable set, the strings, and a glClear / glReadPixels pair that yields the clear colour and nothing
 * else. It does not check a picture - the headless build rasterises nothing, so there is none. Exit status is the
 * verdict.
 *
 * Linked against src/platform_win32.c or src/platform_x11.c it is the interactive smoke test instead: a spinning
 * triangle in a real window, events printed as they arrive, G toggles mouse grab, F11 fullscreen, V vsync, Escape
 * or closing the window exits.
 *
 * --frames N   stop after N frames (default 300 headless, unlimited interactive)
 * --dump FILE  write the raw RGBA of the final frame (top row first). Windowed that is the rendered scene;
 *              headless it is the flat clear colour, so the two are not comparable.
 *
 * Build + run (Git Bash, project root):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Isrc/headless -DSC_HEADLESS \
 *     tests/test_platform.c src/platform_headless.c src/gl_null.c \
 *     src/util.c src/png.c src/compress.c src/assets.c src/json.c src/zip.c -Itools/deps/include \
 *     -o build/test_platform.exe -Ltools/deps/lib -lpng -lz && ./build/test_platform.exe
 *   (Unix: the same, plus -lm -lpthread -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE.)
 *
 * For the interactive window instead, drop -Isrc/headless -DSC_HEADLESS and src/gl_null.c, and link the windowed
 * backend: src/platform_win32.c with -lopengl32 -lgdi32 -luser32 -lwinmm, or src/platform_x11.c with
 * -lX11 -lGL -lm -lpthread. That one wants a desktop and does not belong in an unattended run.
 */
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *ev_name(EventType t) {
    switch (t) {
    case EV_KEY_DOWN: return "KEY_DOWN";
    case EV_KEY_UP: return "KEY_UP";
    case EV_CHAR: return "CHAR";
    case EV_MOUSE_DOWN: return "MOUSE_DOWN";
    case EV_MOUSE_UP: return "MOUSE_UP";
    case EV_MOUSE_WHEEL: return "WHEEL";
    case EV_RESIZE: return "RESIZE";
    case EV_FOCUS: return "FOCUS";
    case EV_CLOSE: return "CLOSE";
    default: return "NONE";
    }
}

static const char *gl_str(GLenum e) {
    const GLubyte *s = glGetString(e);
    return s ? (const char *)s : "(null)";
}

/* The scene both modes draw. `angle` is the only thing that moves, so passing a constant makes the frame - and the
 * --dump of it - reproducible across runs and across backends. */
static void draw_scene(int w, int h, float angle, int draw_cursor, int mx, int my, int pressed) {
    glViewport(0, 0, w > 0 ? w : 1, h > 0 ? h : 1);
    glClearColor(0.1f, 0.12f, 0.18f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    if (w > 0 && h > 0) glOrtho(-(double)w / h, (double)w / h, -1, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotatef(angle, 0, 0, 1);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(0.0f, 0.8f);
    glColor3f(0, 1, 0); glVertex2f(-0.7f, -0.5f);
    glColor3f(0, 0, 1); glVertex2f(0.7f, -0.5f);
    glEnd();

    if (draw_cursor && w > 0 && h > 0) {
        glLoadIdentity();
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, w, h, 0, -1, 1);
        glPointSize(6.0f);
        glBegin(GL_POINTS);
        glColor3f(1, 1, (float)pressed);
        glVertex2i(mx, my);
        glEnd();
    }
}

/* glReadPixels reads bottom-up; hand back a top-row-first RGBA buffer, opaque, like the game's screenshots. */
static unsigned char *read_frame(int w, int h) {
    unsigned char *px = malloc((size_t)w * h * 4), *flip = malloc((size_t)w * h * 4);
    int x, y;
    if (!px || !flip) { free(px); free(flip); return NULL; }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    free(px);
    return flip;
}

static void px_at(const unsigned char *fb, int w, int x, int y, int *r, int *g, int *b) {
    const unsigned char *p = fb + ((size_t)y * (size_t)w + (size_t)x) * 4;
    *r = p[0]; *g = p[1]; *b = p[2];
}

static void inject_key(int key, int down) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = key;
    plat_inject_event(&e);
}

static void inject_button(int button, int down) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    plat_inject_event(&e);
}

/* Checks that what was injected comes back out of the queue, in order, with the state accessors agreeing. */
static void check_input(void) {
    Event ev, e;
    int mx = 0, my = 0, dx = 0, dy = 0, n = 0;

    while (plat_poll_event(&ev)) {}                     /* drain anything the backend queued at start-up */

    inject_key(KEY_W, 1);
    CHECK(plat_key_down(KEY_W) == 1);
    inject_key(KEY_W, 0);
    CHECK(plat_key_down(KEY_W) == 0);
    inject_button(MOUSE_LEFT, 1);
    CHECK(plat_mouse_down(MOUSE_LEFT) == 1);
    inject_button(MOUSE_LEFT, 0);
    CHECK(plat_mouse_down(MOUSE_LEFT) == 0);

    memset(&e, 0, sizeof e); e.type = EV_CHAR; e.chr = 0x263A;         /* a non-ASCII codepoint */
    plat_inject_event(&e);
    memset(&e, 0, sizeof e); e.type = EV_MOUSE_WHEEL; e.wheel = -2;
    plat_inject_event(&e);

    while (plat_poll_event(&ev)) {
        switch (n++) {
        case 0: CHECK(ev.type == EV_KEY_DOWN && ev.key == KEY_W); break;
        case 1: CHECK(ev.type == EV_KEY_UP && ev.key == KEY_W); break;
        case 2: CHECK(ev.type == EV_MOUSE_DOWN && ev.key == MOUSE_LEFT); break;
        case 3: CHECK(ev.type == EV_MOUSE_UP && ev.key == MOUSE_LEFT); break;
        case 4: CHECK(ev.type == EV_CHAR && ev.chr == 0x263A); break;
        case 5: CHECK(ev.type == EV_MOUSE_WHEEL && ev.wheel == -2); break;
        default: CHECK(!"unexpected extra event"); break;
        }
    }
    CHECK(n == 6);

    /* The pointer is synthetic: it goes where it is told and never touches the desktop's cursor. */
    plat_inject_mouse(123, 45, 0, 0);
    plat_get_mouse(&mx, &my);
    CHECK(mx == 123 && my == 45);
    plat_mouse_delta(&dx, &dy);                          /* clear whatever was pending */
    plat_inject_mouse(-1, -1, 7, -9);
    plat_inject_mouse(-1, -1, 3, 1);
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 10 && dy == -8);                         /* accumulated, then reset */
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0 && dy == 0);

    /* Grab and fullscreen must be inert: no cursor is hidden, warped or confined, no window is raised. */
    plat_grab_mouse(1);
    plat_inject_mouse(200, 100, 0, 0);
    plat_get_mouse(&mx, &my);
    CHECK(mx == 200 && my == 100);                       /* not recentred behind our back */
    plat_grab_mouse(0);
    plat_set_fullscreen(1);
    plat_set_fullscreen(0);
    CHECK(plat_is_headless() == 1);
    CHECK(plat_open_url("https://example.invalid/") == 0);   /* headless never hands anything to the desktop */

    /* The clipboard is this process's own: what goes in comes back, and nothing else can see it. */
    plat_clipboard_set("headless clip");
    CHECK(plat_clipboard_get() != NULL && !strcmp(plat_clipboard_get(), "headless clip"));

    /* There is no driver to resolve anything beyond GL 1.1 from, so the renderers must take their fallback paths. */
    CHECK(plat_gl_proc("glGenBuffers") == NULL);
    CHECK(plat_gl_proc("glActiveTexture") == NULL);
}

/* What src/gl_null.c promises the client: the state it reads back is real, even though nothing is drawn. This is
 * what makes a headless run take the same branches a windowed one does. */
static void check_null_gl(void) {
    float m[16], got[16];
    int i;
    GLint iv = 0;

    /* Every string the client prints with %s must be there: a NULL would be undefined behaviour, not a blank. */
    CHECK(glGetString(GL_VENDOR) != NULL);
    CHECK(glGetString(GL_RENDERER) != NULL);
    CHECK(glGetString(GL_VERSION) != NULL);
    CHECK(glGetString(GL_EXTENSIONS) != NULL);

    /* The matrix stack: frustum_from_gl reads GL_PROJECTION_MATRIX and GL_MODELVIEW_MATRIX back out of GL, so the
     * whole chunk visibility pass depends on these being the matrices that were actually built. */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(1.0f, 2.0f, 3.0f);
    glGetFloatv(GL_MODELVIEW_MATRIX, got);
    CHECK(got[12] == 1.0f && got[13] == 2.0f && got[14] == 3.0f && got[15] == 1.0f);
    glPushMatrix();
    glScalef(2.0f, 2.0f, 2.0f);
    glGetFloatv(GL_MODELVIEW_MATRIX, got);
    CHECK(got[0] == 2.0f && got[12] == 1.0f);            /* scale applied, translation still there */
    glPopMatrix();
    glGetFloatv(GL_MODELVIEW_MATRIX, got);
    CHECK(got[0] == 1.0f && got[12] == 1.0f);            /* and popped back off again */
    /* 90 degrees about Z takes the x axis onto the y axis */
    glLoadIdentity();
    glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
    glGetFloatv(GL_MODELVIEW_MATRIX, got);
    CHECK(got[0] > -0.001f && got[0] < 0.001f && got[1] > 0.999f && got[1] < 1.001f);
    /* Projection is a separate stack from modelview. */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 100, 100, 0, -1, 1);
    glGetFloatv(GL_PROJECTION_MATRIX, m);
    glGetFloatv(GL_MODELVIEW_MATRIX, got);
    CHECK(m[0] == 0.02f);                                /* 2 / (100 - 0) */
    CHECK(got[1] > 0.999f);                              /* the modelview was not touched */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    /* The enable set and the attribute stack the renderers save and restore through. */
    glDisable(GL_BLEND);
    CHECK(glIsEnabled(GL_BLEND) == 0);
    glEnable(GL_BLEND);
    CHECK(glIsEnabled(GL_BLEND) != 0);
    glPushAttrib(GL_ENABLE_BIT);
    glDisable(GL_BLEND);
    CHECK(glIsEnabled(GL_BLEND) == 0);
    glPopAttrib();
    CHECK(glIsEnabled(GL_BLEND) != 0);
    glDisable(GL_BLEND);

    /* Fog is set, then read back: render_mobs and render_tile save it exactly this way. */
    {
        float fog[4] = { 0.25f, 0.5f, 0.75f, 1.0f }, back[4] = { 0, 0, 0, 0 }, one = 0;
        glFogfv(GL_FOG_COLOR, fog);
        glFogf(GL_FOG_START, 8.0f);
        glGetFloatv(GL_FOG_COLOR, back);
        glGetFloatv(GL_FOG_START, &one);
        CHECK(back[0] == 0.25f && back[1] == 0.5f && back[2] == 0.75f && back[3] == 1.0f);
        CHECK(one == 8.0f);
    }

    /* Names are distinct and never zero: the client uses them as keys into its own tables. */
    {
        GLuint t[4] = { 0, 0, 0, 0 };
        glGenTextures(4, t);
        CHECK(t[0] && t[1] && t[2] && t[3]);
        CHECK(t[0] != t[1] && t[1] != t[2] && t[2] != t[3]);
        glDeleteTextures(4, t);
        CHECK(glGenLists(4) != 0);
    }

    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &iv);
    CHECK(iv >= 1024);
    iv = 0;
    glGetIntegerv(GL_STENCIL_BITS, &iv);
    CHECK(iv > 0);

    /* An unknown query must still write something: the client does not check, and uninitialised is worse than 0. */
    for (i = 0; i < 16; i++) got[i] = -12345.0f;
    glGetFloatv(0x7FFF, got);
    CHECK(got[0] == 0.0f);
}

/* The unattended mode: no window, scripted input, the null GL's state checked. Returns the process exit status. */
static int run_headless(long max_frames, const char *dump) {
    unsigned char *fb;
    int w = 0, h = 0, i, r, g, b;

    if (!plat_init("SlopCraft platform test", 854, 480)) {
        fprintf(stderr, "plat_init failed in headless mode\n");
        return 1;
    }
    CHECK(plat_is_headless() == 1);
    plat_get_size(&w, &h);
    printf("GL_VENDOR:   %s\n", gl_str(GL_VENDOR));
    printf("GL_RENDERER: %s\n", gl_str(GL_RENDERER));
    printf("GL_VERSION:  %s\n", gl_str(GL_VERSION));
    printf("headless framebuffer: %dx%d\n", w, h);
    CHECK(w == 854 && h == 480);
    plat_set_vsync(1);                                   /* nothing to sync to; must not hang or crash */

    check_input();
    check_null_gl();

    for (i = 0; i < (max_frames > 0 ? (int)max_frames : 1); i++) {
        Event ev;
        while (plat_poll_event(&ev)) {}                  /* nothing should ever arrive from the desktop */
        draw_scene(w, h, 0.0f, 0, 0, 0, 0);
        plat_swap_buffers();
    }
    /* The back buffer after a swap is undefined, so draw the frame that is read back without swapping after it -
     * this is exactly what the game's "shot" script op relies on. Headless there is no rasteriser, so what comes
     * back is the glClear colour everywhere: the triangle is not drawn and must not be looked for. What this does
     * check is that the read-back is defined and is the colour that was asked for - the property the game's
     * screenshot paths need in order to write a defined PNG instead of a picture of the heap. */
    draw_scene(w, h, 0.0f, 0, 0, 0, 0);
    glFinish();
    fb = read_frame(w, h);
    CHECK(fb != NULL);
    if (fb) {
        int x, y, uniform = 1;
        px_at(fb, w, 4, 4, &r, &g, &b);                  /* the clear colour, 0.1/0.12/0.18 */
        printf("corner pixel rgb %d %d %d\n", r, g, b);
        CHECK(r >= 20 && r <= 31 && g >= 26 && g <= 36 && b >= 40 && b <= 51);
        for (y = 0; y < h && uniform; y += 7) {
            for (x = 0; x < w; x += 11) {
                int r2, g2, b2;
                px_at(fb, w, x, y, &r2, &g2, &b2);
                if (r2 != r || g2 != g || b2 != b) { uniform = 0; break; }
            }
        }
        printf("frame is %s\n", uniform ? "uniformly the clear colour (nothing is rasterised)" : "NOT uniform");
        CHECK(uniform);
        if (dump) {
            FILE *f = fopen(dump, "wb");
            if (!f) { fprintf(stderr, "cannot write %s\n", dump); fails++; }
            else { fwrite(fb, 1, (size_t)w * h * 4, f); fclose(f); printf("wrote %s (%d bytes)\n", dump, w * h * 4); }
        }
        free(fb);
    }
    plat_shutdown();
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    long max_frames = -1;
    long frame = 0;
    int running = 1, grab = 0, fullscreen = 0, vsync = 1;
    int i, w, h;
    const char *dump = NULL;
    double t0, last_report;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = strtol(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc) dump = argv[++i];
    }
    /* The linked backend decides the mode; there is no flag that turns one into the other. */
    if (plat_is_headless()) return run_headless(max_frames > 0 ? max_frames : 300, dump);

    if (!plat_init("SlopCraft platform test", 854, 480)) {
        fprintf(stderr, "plat_init failed\n");
        return 1;
    }
    printf("GL_VENDOR:   %s\n", gl_str(GL_VENDOR));
    printf("GL_RENDERER: %s\n", gl_str(GL_RENDERER));
    printf("GL_VERSION:  %s\n", gl_str(GL_VERSION));
    plat_get_size(&w, &h);
    printf("window size: %dx%d\n", w, h);
    fflush(stdout);
    plat_set_vsync(vsync);

    t0 = plat_time();
    last_report = t0;
    while (running) {
        Event ev;
        int dx, dy, mx, my;
        double t;

        while (plat_poll_event(&ev)) {
            switch (ev.type) {
            case EV_KEY_DOWN: case EV_KEY_UP:
                printf("%s key=%d repeat=%d\n", ev_name(ev.type), ev.key, ev.repeat);
                if (ev.type == EV_KEY_DOWN && !ev.repeat) {
                    if (ev.key == KEY_ESCAPE) running = 0;
                    else if (ev.key == KEY_G) { grab = !grab; plat_grab_mouse(grab); printf("grab=%d\n", grab); }
                    else if (ev.key == KEY_F11) { fullscreen = !fullscreen; plat_set_fullscreen(fullscreen); printf("fullscreen=%d\n", fullscreen); }
                    else if (ev.key == KEY_V) { vsync = !vsync; plat_set_vsync(vsync); printf("vsync=%d\n", vsync); }
                }
                break;
            case EV_CHAR:
                printf("CHAR U+%04X\n", (unsigned)ev.chr);
                break;
            case EV_MOUSE_DOWN: case EV_MOUSE_UP:
                printf("%s button=%d at %d,%d\n", ev_name(ev.type), ev.key, ev.x, ev.y);
                break;
            case EV_MOUSE_WHEEL:
                printf("WHEEL %d\n", ev.wheel);
                break;
            case EV_RESIZE:
                printf("RESIZE %dx%d\n", ev.x, ev.y);
                break;
            case EV_FOCUS:
                printf("FOCUS %d\n", ev.focused);
                break;
            case EV_CLOSE:
                printf("CLOSE\n");
                running = 0;
                break;
            default:
                break;
            }
        }
        plat_mouse_delta(&dx, &dy);
        if (dx || dy) printf("delta %d,%d\n", dx, dy);
        fflush(stdout);

        t = plat_time();
        plat_get_size(&w, &h);
        plat_get_mouse(&mx, &my);
        /* --dump wants the same fixed frame the headless run produces, so the two can be compared byte for byte. */
        draw_scene(w, h, dump ? 0.0f : (float)((t - t0) * 90.0),
                   dump ? 0 : !grab, mx, my, plat_mouse_down(MOUSE_LEFT));
        plat_swap_buffers();

        frame++;
        if (t - last_report >= 1.0) {
            last_report = t;
            printf("frame %ld, t=%.2f\n", frame, t - t0);
        }
        if (max_frames >= 0 && frame >= max_frames) running = 0;
        if (!vsync) plat_sleep_ms(1);
    }
    if (dump) {   /* the un-swapped frame, as in the headless path */
        unsigned char *fb;
        plat_get_size(&w, &h);
        draw_scene(w, h, 0.0f, 0, 0, 0, 0);
        glFinish();
        fb = read_frame(w, h);
        if (fb) {
            FILE *f = fopen(dump, "wb");
            if (f) { fwrite(fb, 1, (size_t)w * h * 4, f); fclose(f); printf("wrote %s (%d bytes)\n", dump, w * h * 4); }
            else fprintf(stderr, "cannot write %s\n", dump);
            free(fb);
        }
    }
    printf("exiting after %ld frames, %.2fs\n", frame, plat_time() - t0);
    plat_shutdown();
    return 0;
}
