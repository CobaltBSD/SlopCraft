/* platform_headless.c - the platform layer for a machine with no display at all.
 *
 * This is the third implementation of src/platform.h, beside platform_win32.c and platform_x11.c, and it is what
 * "make headless" links. It calls nothing from user32, gdi32, opengl32, Xlib or GLX - it does not even include
 * their headers - so the binary it is part of imports no windowing library and starts with no display server, no
 * DISPLAY, no session and no GPU anywhere near it. Drawing goes to src/gl_null.c (an OpenGL 1.1 that keeps state
 * but rasterises nothing), so the only thing missing from a headless run is the picture.
 *
 * Everything else is the whole client: worlds load and save, the server ticks, entities move, chunk meshes are
 * built, the GUI lays itself out, commands run, sounds are resolved and mixed. Input comes from plat_inject_event
 * and plat_inject_mouse, which put events into the same queue an OS backend would, and - in the game - from the
 * --script ops, which call the event handler directly. That is exactly what the tests already drive the client
 * with, so a test written against the windowed build runs here unchanged.
 *
 * Not implemented, because there is nothing to implement them against: fullscreen and vsync are recorded and
 * ignored, the mouse is never grabbed or warped (the pointer is a pair of integers plat_inject_mouse moves),
 * plat_gl_proc resolves nothing so the renderers take their GL 1.1 paths, and plat_open_url hands nothing to a
 * desktop that is not there. The clipboard is a buffer inside this process: what was set comes back, and it is
 * never shared with anything.
 *
 * The clock is the real monotonic one, not a virtual one. Scripted runs are made reproducible by --frames and by
 * script ops being indexed by frame number, not by the clock; meanwhile the sound loader thread, the network
 * timeouts and the integrated server's "can't keep up" backlog all reason about real elapsed time, and handing
 * them a clock that jumps would break them for no gain. */

#include "platform.h"
#include "platform_input.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

static struct {
    int inited;
    int width, height;
    PlatInput input;               /* 256 events; injected input that overflows them is dropped with a warning */
    int dx, dy;
    int grabbed, fullscreen, vsync;
    char *clip;
} H;

int plat_is_headless(void) { return 1; }

/* ------------------------------------------------------------ init / shutdown */

int plat_init(const char *title, int width, int height) {
    memset(&H, 0, sizeof H);
    H.width = width > 0 ? width : 1;
    H.height = height > 0 ? height : 1;
    plat_input_init(&H.input, 256, PLAT_EVQ_DROP_NEW_WARN, 0);
    H.input.mouse_x = H.width / 2;
    H.input.mouse_y = H.height / 2;
    H.input.focused = 1;
    H.inited = 1;
    log_info("platform: headless - \"%s\", %dx%d off-screen, no window system and no GL driver",
             title ? title : "", H.width, H.height);
    return 1;
}

void plat_shutdown(void) {
    free(H.clip);
    memset(&H, 0, sizeof H);
}

/* ------------------------------------------------------------ injected input */

void plat_inject_event(const Event *e) {
    Event ev;
    if (!e || plat_input_inject(&H.input, e)) return;   /* keys and buttons */
    if (e->type == EV_RESIZE) {
        /* The framebuffer cannot follow: a headless run draws at the size plat_init was given, for the whole run. */
        log_warn("platform: headless ignores an injected EV_RESIZE (the framebuffer is fixed at %dx%d)",
                 H.width, H.height);
        return;
    }
    ev = *e;
    ev.focused = (e->type == EV_FOCUS) ? e->focused : H.input.focused;
    if (ev.type == EV_FOCUS) H.input.focused = ev.focused ? 1 : 0;
    plat_input_push(&H.input, &ev);
}

void plat_inject_mouse(int x, int y, int dx, int dy) {
    if (x >= 0) H.input.mouse_x = x;
    if (y >= 0) H.input.mouse_y = y;
    H.dx += dx;
    H.dy += dy;
}

/* ------------------------------------------------------------ the interface the client uses */

int plat_poll_event(Event *ev) { return plat_input_pop(&H.input, ev); }

void plat_swap_buffers(void) {}

void plat_get_size(int *w, int *h) {
    if (w) *w = H.width;
    if (h) *h = H.height;
}

/* Nothing refreshes, so there is nothing to sync to; the flag is remembered only so the options screen reads back
 * what it wrote. The frame limiter above us still paces the loop off max_fps. */
void plat_set_vsync(int on) { H.vsync = on ? 1 : 0; }

/* No driver, so no entry point beyond 1.1 exists: the chunk renderer falls back to client arrays, the CPU lightmap
 * and one glDrawArrays per facing, which is the path a GL 1.1 driver would take as well. */
void *plat_gl_proc(const char *name) { (void)name; return NULL; }

void plat_set_fullscreen(int on) { H.fullscreen = on ? 1 : 0; }

int plat_key_down(int key) { return plat_input_key_down(&H.input, key); }

int plat_mouse_down(int button) { return plat_input_button_down(&H.input, button); }

void plat_get_mouse(int *x, int *y) {
    if (x) *x = H.input.mouse_x;
    if (y) *y = H.input.mouse_y;
}

void plat_set_mouse(int x, int y) { H.input.mouse_x = x; H.input.mouse_y = y; }   /* [fgmisc] Mouse.setCursorPosition */

/* Recorded, and that is all: there is no cursor to hide, confine or recentre. The pending delta is cleared the way
 * the windowed backends clear it on a grab change, so the first look after a grab does not jump. */
void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (grab == H.grabbed) return;
    H.grabbed = grab;
    H.dx = H.dy = 0;
}

void plat_mouse_delta(int *dx, int *dy) {
    if (dx) *dx = H.dx;
    if (dy) *dy = H.dy;
    H.dx = H.dy = 0;
}

/* ------------------------------------------------------------ clock */

double plat_time(void) { return plat_mono_seconds(); }

void plat_sleep_ms(int ms) { if (ms > 0) sc_sleep_ms(ms); }

/* ------------------------------------------------------------ clipboard, links */

/* A clipboard private to this process: the sign and book editors and the chat screen copy and paste within one run,
 * which is what a scripted test of them needs, and nothing leaves. */
const char *plat_clipboard_get(void) { return H.clip ? H.clip : ""; }

void plat_clipboard_set(const char *utf8) {
    size_t n = utf8 ? strlen(utf8) : 0;
    free(H.clip);
    H.clip = xmalloc(n + 1);
    memcpy(H.clip, utf8 ? utf8 : "", n);
    H.clip[n] = 0;
}

int plat_open_url(const char *url_or_path) {
    log_info("platform: headless, not opening %s", url_or_path ? url_or_path : "(null)");
    return 0;
}

/* --no-show (platform.h) is a Windows benchmarking option: this backend never puts anything on screen. */
void plat_set_no_show(int on) { (void)on; }

/* A GL thread of its own (platform.h): this backend has one context and no second to give, so the loading screen
 * draws on the main thread. */
PlatGLThread *plat_gl_thread_start(void (*fn)(PlatGLThread *t, void *arg), void *arg) { (void)fn; (void)arg; return NULL; }
void plat_gl_thread_size(PlatGLThread *t, int *w, int *h) { (void)t; plat_get_size(w, h); }
void plat_gl_thread_swap(PlatGLThread *t) { (void)t; }
void plat_gl_thread_lock(PlatGLThread *t) { (void)t; }
void plat_gl_thread_unlock(PlatGLThread *t) { (void)t; }
void plat_gl_thread_join(PlatGLThread *t) { (void)t; }
