/* platform_drm.c - the fifth implementation of src/platform.h: the game on a bare console, drawn straight onto a
 * display through DRM/KMS, with no X server, no Wayland compositor and no terminal.
 *
 * Start it from a text console on a machine with nothing else running and it takes the screen, sets a video
 * mode, and draws.  That is the whole point: a machine with a GPU and no desktop.
 *
 * ============================================================================================================
 * The two rendering paths, and why there are two
 *
 * The client renders through fixed-function OpenGL 1.1 (plus a handful of extensions it resolves at run time and
 * does without when they are missing).  There are exactly two ways to put that on a DRM device:
 *
 *   (a) HARDWARE - libdrm + GBM + EGL.  gbm_create_device on the DRM descriptor, gbm_surface_create for a
 *       scanout-capable colour buffer, EGL on the GBM platform, eglBindAPI(EGL_OPENGL_API) for a DESKTOP GL
 *       context rather than GLES, and the existing renderer runs completely unchanged on the GPU.  After each
 *       eglSwapBuffers the front buffer is locked out of the GBM surface, wrapped in a DRM framebuffer, and page
 *       flipped.  This is what a Wayland compositor does, minus the compositing.  It is fast.  It depends on
 *       Mesa: GBM is Mesa's, EGL_OPENGL_API needs a driver that offers desktop GL (every Mesa gallium driver
 *       does; a GLES-only vendor blob does not).
 *
 *   (b) SOFTWARE - DRM dumb buffers.  DRM_IOCTL_MODE_CREATE_DUMB gives an ordinary linear buffer that every KMS
 *       driver can scan out, it is mmapped, and src/gl_soft.c - the software rasteriser the terminal front end
 *       already uses - draws into its own framebuffer which is then scaled into the dumb buffer and flipped.
 *       No Mesa, no EGL, no GBM: libdrm and nothing else, which means it works on any machine where DRM works at
 *       all, including one with no 3D driver.  It is far slower, so it renders at 854x480 by default and scales
 *       that up to the mode rather than rasterising two million pixels a frame.
 *
 * (a) is preferred and (b) is the fallback - but the choice is made when the client is BUILT, not when it runs,
 * and that is not a shortcut, it is forced.  src/gl_soft.c defines glBegin, glVertex3f and the rest as real
 * symbols; libGL defines the same symbols.  A binary can link one or the other and there is no third option
 * short of routing every GL call in the client through a function pointer table, which would slow the windowed
 * builds down to pay for a case that does not arise.  So "make drm" probes for GBM and EGL exactly as the
 * Makefile probes for zlib and libpng: found, it builds path (a) and links libGL; not found, it builds path (b)
 * and links only libdrm.  "make drm DRM_GL=soft" forces (b) on a machine that has Mesa.  Which one a binary is
 * is printed at start-up and is in --version, and a hardware build whose EGL fails at run time says to rebuild
 * with DRM_GL=soft rather than pretending it can fall back.
 *
 * Everything below this paragraph except the two clearly marked sections is shared between the two paths: the
 * device, the connector, the mode, the CRTC, page flipping, DRM master, VT switching, signals and input.
 *
 * ============================================================================================================
 * Mode setting
 *
 * /dev/dri/card0..7 are tried in turn (or the one --drm-device names) and the first that has a connected
 * connector with at least one mode wins - a machine with an integrated GPU and a discrete one has two cards and
 * only one of them has the cable in it.  --drm-connector picks by name ("HDMI-A-1", "eDP-1", "DP-2"), which is
 * how a two-monitor machine is told which monitor; --drm-mode picks by size and optional refresh ("1920x1080",
 * "1280x720@60").  Without either, the connected connector is taken and the mode the display says it prefers -
 * for a flat panel that is its native resolution, which is the only sensible default.  --drm-list prints the
 * cards, their connectors and every mode, and exits; on a machine with no picture yet that is the first thing
 * to run.
 *
 * The CRTC comes from the connector's current encoder when it has one (the console is already lit, so it does),
 * and otherwise from the first CRTC allowed by any of the connector's encoders' possible_crtcs masks.
 *
 * Two buffers, flipped with drmModePageFlip, which is where the frame rate comes from: the flip completes at the
 * next vertical blank and the completion event is read off the DRM descriptor before the next frame starts, so
 * the game is paced by the monitor and the picture never tears.  With vsync off
 * (options.txt, or --vsync) DRM_MODE_PAGE_FLIP_ASYNC is added, which flips immediately and does tear; drivers
 * that reject it fall back to the ordinary flip, and a flip that fails outright falls back to drmModeSetCrtc,
 * which always works.  A flip that never completes (a driver bug, a monitor unplugged mid-frame) is abandoned
 * after 200ms rather than hanging the game forever.
 *
 * Atomic modesetting (DRM_CLIENT_CAP_ATOMIC and drmModeAtomicCommit) is deliberately not used.  It would buy
 * nothing here - one plane, one CRTC, one connector, no overlays, no properties to change per frame - and it is
 * not available on every driver that KMS is, which is exactly the set this front end is for.  The legacy API
 * used here is the one that works everywhere.
 *
 * ============================================================================================================
 * Not leaving the user with a dead machine
 *
 * This is the part that matters more than the picture.  A program that sets a video mode and exits without
 * restoring it leaves a console that is on, blank, and not accepting keystrokes, and the only way out is the
 * power switch.  So:
 *
 *   - drmModeGetCrtc saves the console's CRTC configuration before anything is changed, into plain file-scope
 *     variables (not into an allocation) so that a signal handler can read them.
 *   - Every fatal signal - SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL as well as SIGINT, SIGTERM, SIGHUP and
 *     SIGQUIT - restores that CRTC, drops DRM master, puts the console back into text mode, and re-raises the
 *     signal so the shell still sees the real cause of death.
 *   - atexit does the same for an ordinary exit, so a fatal() from anywhere in the client is covered too.
 *   - And underneath all of that: both kernels restore the console by themselves when the last descriptor is
 *     closed - DRM drops master and the fbdev helper restores the console on last close, wscons returns to
 *     emulation mode, Linux's VT driver undoes KD_GRAPHICS - and closing happens on _exit whatever else went
 *     wrong.  The explicit restores are belt and braces over a guarantee the kernel already makes, which is why
 *     even SIGKILL leaves a usable machine.
 *
 * DRM master.  Only one process at a time may set modes on a card.  drmSetMaster is taken at start-up (it
 * succeeds for root, and for anyone when nothing else holds it and the descriptor is the first opened), dropped
 * on the way out, and - the interesting case - dropped and retaken around a virtual terminal switch, because the
 * program on the other VT needs it.  See below.
 *
 * VT switching.  Taking the keyboard away from the kernel takes away its Ctrl+Alt+Fn handling too, so this file
 * watches for that combination itself and asks for the switch (drmin_console_switch).  The switch then goes
 * through the kernel's VT_PROCESS protocol: SIGUSR1 means "give the screen back", and it is answered by dropping
 * DRM master, releasing every held key (or the player would still be walking forward when they came back) and
 * acknowledging; SIGUSR2 means "it is yours again", and it is answered by taking master and setting the CRTC
 * again from scratch, because whatever ran on the other VT will have changed it.  While switched away nothing is
 * drawn and no flip is queued - a flip without master fails with EACCES.
 *
 * Ctrl+Alt+Backspace quits, always, wherever the game is and whatever screen is open.  On a bare console with
 * the keyboard in the game's hands there is no terminal to press Ctrl+C in, and a player who has managed to open
 * a modal screen with a broken mouse needs a way out that does not depend on the GUI.  SIGTERM from another VT
 * or over ssh does the same thing and is the documented remote answer.
 *
 * ============================================================================================================
 * Input
 *
 * Per system, and behind src/drm_input.h: evdev on Linux, wscons on OpenBSD.  Read that header and the two
 * files under it; the differences are real and are the reason this front end exists in the shape it does.  What
 * is done HERE, once, for both, because neither system offers it and doing it twice would let the two drift:
 *
 *   Characters.  A key code is not a character.  X11 has XLookupString and a terminal delivers characters
 *   already; a raw input device delivers neither.  So key codes are turned into codepoints by one table below,
 *   which is a US QWERTY layout with Shift and Caps Lock.  A player on a different layout gets the right letters
 *   and digits (they are in the same places) and the wrong punctuation, and is told so in the log.  Doing better
 *   means reading the kernel keymap on Linux (KDGKBENT, which K_OFF does not disable) and the wscons keymap on
 *   OpenBSD (WSKBDIO_GETMAP, giving keysyms that would then need their own table) - two more per-system code
 *   paths for chat text, which is where this stops being worth it.  It is a documented limitation.
 *
 *   Key repeat.  Held keys repeat after 500ms at 30 a second, timed here.  evdev offers the kernel's repeat
 *   (EV_KEY value 2) and wscons in event mode offers none, so using what each system gives would make the two
 *   behave differently for no gain; the evdev backend drops the kernel's repeats on the floor.
 *
 *   The pointer.  There is no cursor on a bare console and nothing to warp, so both backends deliver relative
 *   motion only and this file keeps a pointer position of its own, clamped to the framebuffer, for the GUI
 *   screens.  plat_grab_mouse therefore only decides whether that position keeps moving; the deltas the mouse
 *   look code reads are the device's, unaccelerated and unfiltered, which is what it wants.
 *
 * ============================================================================================================
 * NOT TESTED ON HARDWARE.  Every line of this file was written and compile-checked on a Windows machine that has
 * neither DRM nor evdev nor wscons; see tools/unixcheck.  It compiles clean against faithful stub headers under
 * -Wall -Wextra for both paths and both systems, and nothing more than that can honestly be claimed.  The first
 * person to run it should read docs/manual/ch/03-running.tex first, and should be able to reach another terminal
 * over the network.
 */

#include "platform.h"
#include "drm_input.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/types.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

#ifdef SC_DRM_SOFT
#include "gl_fb.h"
#include <sys/mman.h>
#else
#include <gbm.h>
#include <EGL/egl.h>
#ifndef EGL_PLATFORM_GBM_KHR
#define EGL_PLATFORM_GBM_KHR 0x31D7
#endif
#endif

enum { EVQ_SIZE = 512 };
enum { MAX_CARDS = 8 };
enum { REPEAT_DELAY_MS = 500, REPEAT_RATE_MS = 33 };
enum { FLIP_TIMEOUT_US = 200000 };          /* give up on a flip event rather than hang the game */
enum { DRM_MIN_W = 320, DRM_MIN_H = 240 };  /* the smallest screen the vanilla GUI is laid out for */

static struct {
    int inited;
    int fd;
    uint32_t conn_id, crtc_id;
    drmModeModeInfo mode;
    char conn_name[32];
    char card_path[64];

    int width, height;          /* what the client renders into and everything it is ever told */
    int scan_w, scan_h;         /* the CRTC mode, which for the hardware path is the same thing */
    int vsync;
    int have_vt;
    int suspended;              /* switched away to another virtual terminal */
    int crtc_set;               /* drmModeSetCrtc has run since the last acquire */
    int flip_pending;
    int async_flip_ok;

    Event queue[EVQ_SIZE];
    int q_head, q_count;
    unsigned char keys[KEY_COUNT];
    double repeat_at[KEY_COUNT];
    unsigned char buttons[MOUSE_BUTTONS];
    int mouse_x, mouse_y, dx, dy;
    int grabbed, focused;
    int caps_on, num_on;
    char *clip;
} D;

/* What the fatal signal handler is allowed to touch: no allocations, no stdio, no locks. */
static int g_fd = -1;
static int g_saved_valid;
static uint32_t g_saved_crtc, g_saved_fb, g_saved_conn, g_saved_x, g_saved_y;
static int g_saved_mode_valid;
static drmModeModeInfo g_saved_mode;
static volatile sig_atomic_t g_vt_release, g_vt_acquire, g_term_count;

/* Options, parked before plat_init the way the terminal front end parks its own. */
static const char *g_want_device, *g_want_conn, *g_want_mode, *g_want_kbd, *g_want_mouse;
static int g_want_list, g_want_rw, g_want_rh;

void drm_set_device(const char *path)     { g_want_device = path; }
void drm_set_connector(const char *name)  { g_want_conn = name; }
void drm_set_mode(const char *spec)       { g_want_mode = spec; }
void drm_set_keyboard(const char *path)   { g_want_kbd = path; }
void drm_set_mouse(const char *path)      { g_want_mouse = path; }
void drm_set_list(void)                   { g_want_list = 1; }

void drm_set_render(const char *spec) {
    int w = 0, h = 0;
    if (!spec || sscanf(spec, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
        log_warn("--drm-render: expected WIDTHxHEIGHT, got '%s'", spec ? spec : "(null)");
        return;
    }
    g_want_rw = w;
    g_want_rh = h;
}

/* ============================================================ clock */

static double now_seconds(void) {
    static struct timespec start;
    static int have_start;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!have_start) { start = now; have_start = 1; }
    return (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) * 1e-9;
}

double plat_time(void) { return now_seconds(); }

void plat_sleep_ms(int ms) {
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

/* ============================================================ restoring the console */

/* Everything that has to happen before this process stops existing, in the order that leaves the machine usable
 * if only some of it works.  Reached from atexit, from plat_shutdown and from a signal handler, so: ioctls only,
 * no allocation, no logging, and safe to run twice. */
static void drm_restore(void) {
    if (g_fd >= 0) {
        if (g_saved_valid && g_saved_mode_valid)
            drmModeSetCrtc(g_fd, g_saved_crtc, g_saved_fb, g_saved_x, g_saved_y, &g_saved_conn, 1, &g_saved_mode);
        else if (g_saved_valid)
            drmModeSetCrtc(g_fd, g_saved_crtc, 0, 0, 0, NULL, 0, NULL);
        drmDropMaster(g_fd);
    }
    drmin_emergency_restore();
}

static void fatal_signal(int sig) {
    drm_restore();
    signal(sig, SIG_DFL);
    raise(sig);
}

/* SIGINT / SIGTERM: the polite version.  The first one asks the game to quit through the ordinary event queue so
 * the world is saved; a second one, or one that arrives while the game is wedged, is taken at face value. */
static void term_signal(int sig) {
    (void)sig;
    if (++g_term_count >= 2) {
        drm_restore();
        _exit(1);
    }
}

static void vt_release_signal(int sig) { (void)sig; g_vt_release = 1; }
static void vt_acquire_signal(int sig) { (void)sig; g_vt_acquire = 1; }

static void install_handlers(void) {
    atexit(drm_restore);
    signal(SIGINT, term_signal);
    signal(SIGTERM, term_signal);
    signal(SIGHUP, fatal_signal);
    signal(SIGQUIT, fatal_signal);
    signal(SIGSEGV, fatal_signal);
    signal(SIGABRT, fatal_signal);
    signal(SIGFPE, fatal_signal);
    signal(SIGILL, fatal_signal);
#ifdef SIGBUS
    signal(SIGBUS, fatal_signal);
#endif
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, vt_release_signal);
    signal(SIGUSR2, vt_acquire_signal);
}

/* ============================================================ the event queue */

static void push_event(const Event *e) {
    if (D.q_count >= EVQ_SIZE) return;
    D.queue[(D.q_head + D.q_count) % EVQ_SIZE] = *e;
    D.q_count++;
}

/* The US QWERTY table, applied to the project's key codes.  Two entries per code: unshifted and shifted.  0
 * means "this key produces no character", which is most of them. */
static void key_to_chars(int key, uint32_t *plain, uint32_t *shifted) {
    static const char *rows[] = {
        /* code, plain, shifted - grouped as they sit on the keyboard */
        "\x02" "1!", "\x03" "2@", "\x04" "3#", "\x05" "4$", "\x06" "5%",
        "\x07" "6^", "\x08" "7&", "\x09" "8*", "\x0a" "9(", "\x0b" "0)",
        "\x0c" "-_", "\x0d" "=+",
        "\x1a" "[{", "\x1b" "]}", "\x27" ";:", "\x28" "'\"", "\x29" "`~", "\x2b" "\\|",
        "\x33" ",<", "\x34" ".>", "\x35" "/?", "\x37" "**", "\x39" "  ",
        "\x4a" "--", "\x4e" "++", "\xb5" "//", "\x8d" "==", "\xb3" ",,",
        NULL
    };
    static const char *letters = "qwertyuiop";          /* codes 0x10..0x19 */
    static const char *home    = "asdfghjkl";           /* codes 0x1e..0x26 */
    static const char *bottom  = "zxcvbnm";             /* codes 0x2c..0x32 */
    static const char *numpad  = "7894561230.";         /* codes 0x47..0x53, with the gaps skipped below */

    *plain = *shifted = 0;
    if (key >= 0x10 && key <= 0x19) { *plain = (uint32_t)letters[key - 0x10]; *shifted = *plain - 32; return; }
    if (key >= 0x1e && key <= 0x26) { *plain = (uint32_t)home[key - 0x1e];    *shifted = *plain - 32; return; }
    if (key >= 0x2c && key <= 0x32) { *plain = (uint32_t)bottom[key - 0x2c];  *shifted = *plain - 32; return; }
    if (key >= 0x47 && key <= 0x53 && D.num_on) {
        /* 0x47..0x53 is NUMPAD7 8 9 SUBTRACT 4 5 6 ADD 1 2 3 0 DECIMAL; the two operators are in the table
         * above, so they are -1 here and the rest index "7894561230.". */
        static const signed char np[] = { 0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, 9, 10 };
        int idx = np[key - 0x47];
        if (idx >= 0) { *plain = *shifted = (uint32_t)numpad[idx]; }
        return;
    }
    for (int i = 0; rows[i]; i++) {
        if ((unsigned char)rows[i][0] == (unsigned)key) {
            *plain = (unsigned char)rows[i][1];
            *shifted = (unsigned char)rows[i][2];
            return;
        }
    }
}

static uint32_t char_for_key(int key) {
    uint32_t plain = 0, shifted = 0;
    int shift = D.keys[KEY_LSHIFT] || D.keys[KEY_RSHIFT];
    key_to_chars(key, &plain, &shifted);
    if (!plain) return 0;
    if (D.caps_on && plain >= 'a' && plain <= 'z') shift = !shift;
    return shift ? shifted : plain;
}

static void emit_key(int key, int down, int repeat) {
    Event e;
    if (key <= 0 || key >= KEY_COUNT) return;
    D.keys[key] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = key;
    e.repeat = repeat;
    e.focused = D.focused;
    push_event(&e);
    if (down) {
        uint32_t cp = char_for_key(key);
        if (cp) {
            Event c;
            memset(&c, 0, sizeof c);
            c.type = EV_CHAR;
            c.chr = cp;
            c.key = key;
            c.repeat = repeat;
            push_event(&c);
        }
    }
}

static void release_all_keys(void) {
    for (int k = 1; k < KEY_COUNT; k++) if (D.keys[k]) emit_key(k, 0, 0);
    for (int b = 0; b < MOUSE_BUTTONS; b++) {
        if (D.buttons[b]) {
            Event e;
            memset(&e, 0, sizeof e);
            e.type = EV_MOUSE_UP;
            e.key = b;
            e.x = D.mouse_x; e.y = D.mouse_y;
            D.buttons[b] = 0;
            push_event(&e);
        }
    }
}

static void quit_now(void) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_CLOSE;
    push_event(&e);
}

/* ---- the input sink -------------------------------------------------------------------------------------- */

static void sink_key(void *ctx, int key, int down) {
    int ctrl, alt;
    (void)ctx;
    if (key <= 0 || key >= KEY_COUNT) return;
    if (down && D.keys[key]) return;          /* a backend that repeats anyway; ours is the only repeat */

    if (down) {
        if (key == KEY_CAPITAL) D.caps_on = !D.caps_on;
        if (key == 0x45 /* NUMLOCK */) D.num_on = !D.num_on;
    }

    ctrl = D.keys[KEY_LCONTROL] || D.keys[KEY_RCONTROL];
    alt  = D.keys[KEY_LMENU] || D.keys[KEY_RMENU];
    if (down && ctrl && alt) {
        if (key == KEY_BACK) {           /* Ctrl+Alt+Backspace: the quit key that always works */
            log_info("platform: Ctrl+Alt+Backspace - quitting");
            release_all_keys();
            quit_now();
            return;
        }
        if (key >= KEY_F1 && key <= KEY_F10) { drmin_console_switch(key - KEY_F1 + 1); return; }
        if (key == KEY_F11) { drmin_console_switch(11); return; }
        if (key == KEY_F12) { drmin_console_switch(12); return; }
    }

    emit_key(key, down, 0);
    D.repeat_at[key] = down ? now_seconds() + REPEAT_DELAY_MS / 1000.0 : 0.0;
}

static void sink_button(void *ctx, int button, int down) {
    Event e;
    (void)ctx;
    if (button < 0 || button >= MOUSE_BUTTONS) return;
    D.buttons[button] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    e.x = D.mouse_x;
    e.y = D.mouse_y;
    e.focused = D.focused;
    push_event(&e);
}

static void sink_motion(void *ctx, int dx, int dy) {
    (void)ctx;
    D.dx += dx;
    D.dy += dy;
    /* The pointer the GUI screens use.  While the mouse is grabbed the game is looking around and the pointer is
     * meaningless, so it is parked in the middle - which is also where the GUI wants it when a screen opens. */
    if (D.grabbed) {
        D.mouse_x = D.width / 2;
        D.mouse_y = D.height / 2;
    } else {
        D.mouse_x += dx;
        D.mouse_y += dy;
        if (D.mouse_x < 0) D.mouse_x = 0;
        if (D.mouse_y < 0) D.mouse_y = 0;
        if (D.mouse_x > D.width - 1) D.mouse_x = D.width - 1;
        if (D.mouse_y > D.height - 1) D.mouse_y = D.height - 1;
    }
}

static void sink_wheel(void *ctx, int notches) {
    Event e;
    (void)ctx;
    if (!notches) return;
    memset(&e, 0, sizeof e);
    e.type = EV_MOUSE_WHEEL;
    e.wheel = notches;
    e.x = D.mouse_x;
    e.y = D.mouse_y;
    push_event(&e);
}

/* ============================================================ connectors and modes */

static const char *conn_type_name(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_VGA:         return "VGA";
    case DRM_MODE_CONNECTOR_DVII:        return "DVI-I";
    case DRM_MODE_CONNECTOR_DVID:        return "DVI-D";
    case DRM_MODE_CONNECTOR_DVIA:        return "DVI-A";
    case DRM_MODE_CONNECTOR_Composite:   return "Composite";
    case DRM_MODE_CONNECTOR_SVIDEO:      return "SVIDEO";
    case DRM_MODE_CONNECTOR_LVDS:        return "LVDS";
    case DRM_MODE_CONNECTOR_Component:   return "Component";
    case DRM_MODE_CONNECTOR_9PinDIN:     return "DIN";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
    case DRM_MODE_CONNECTOR_HDMIA:       return "HDMI-A";
    case DRM_MODE_CONNECTOR_HDMIB:       return "HDMI-B";
    case DRM_MODE_CONNECTOR_TV:          return "TV";
    case DRM_MODE_CONNECTOR_eDP:         return "eDP";
    case DRM_MODE_CONNECTOR_VIRTUAL:     return "Virtual";
    case DRM_MODE_CONNECTOR_DSI:         return "DSI";
    default:                             return "Connector";
    }
}

static void conn_name(const drmModeConnector *c, char *out, size_t n) {
    snprintf(out, n, "%s-%u", conn_type_name(c->connector_type), (unsigned)c->connector_type_id);
}

static int name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

/* The preferred mode, or the largest; --drm-mode overrides both. */
static int pick_mode(const drmModeConnector *c, const char *want, drmModeModeInfo *out) {
    int best = -1;
    if (want) {
        int w = 0, h = 0, hz = 0;
        int got = sscanf(want, "%dx%d@%d", &w, &h, &hz);
        if (got < 2) {
            log_warn("--drm-mode: expected WIDTHxHEIGHT or WIDTHxHEIGHT@HZ, got '%s'; using the preferred mode",
                     want);
        } else {
            for (int i = 0; i < c->count_modes; i++) {
                const drmModeModeInfo *m = &c->modes[i];
                if (m->hdisplay != w || m->vdisplay != h) continue;
                if (got == 3 && (int)m->vrefresh != hz) continue;
                *out = *m;
                return 1;
            }
            log_warn("--drm-mode: the display has no %s mode; using the preferred one instead", want);
        }
    }
    for (int i = 0; i < c->count_modes; i++) {
        if (c->modes[i].type & DRM_MODE_TYPE_PREFERRED) { *out = c->modes[i]; return 1; }
    }
    for (int i = 0; i < c->count_modes; i++) {
        if (best < 0) { best = i; continue; }
        long a = (long)c->modes[i].hdisplay * c->modes[i].vdisplay;
        long b = (long)c->modes[best].hdisplay * c->modes[best].vdisplay;
        if (a > b || (a == b && c->modes[i].vrefresh > c->modes[best].vrefresh)) best = i;
    }
    if (best < 0) return 0;
    *out = c->modes[best];
    return 1;
}

static int pick_crtc(int fd, drmModeRes *res, const drmModeConnector *c, uint32_t *out) {
    if (c->encoder_id) {
        drmModeEncoder *enc = drmModeGetEncoder(fd, c->encoder_id);
        if (enc) {
            uint32_t id = enc->crtc_id;
            drmModeFreeEncoder(enc);
            if (id) { *out = id; return 1; }
        }
    }
    for (int i = 0; i < c->count_encoders; i++) {
        drmModeEncoder *enc = drmModeGetEncoder(fd, c->encoders[i]);
        if (!enc) continue;
        for (int j = 0; j < res->count_crtcs; j++) {
            if (enc->possible_crtcs & (1u << j)) {
                *out = res->crtcs[j];
                drmModeFreeEncoder(enc);
                return 1;
            }
        }
        drmModeFreeEncoder(enc);
    }
    return 0;
}

/* Does this card have a connected connector with a mode?  Used to skip the card that has no cable in it. */
static int card_is_usable(int fd) {
    drmModeRes *res = drmModeGetResources(fd);
    int ok = 0;
    if (!res) return 0;
    for (int i = 0; i < res->count_connectors && !ok; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) ok = 1;
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);
    return ok;
}

static int open_card(char *path_out, size_t path_n) {
    if (g_want_device) {
        int fd = open(g_want_device, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            log_warn("platform: %s: %s", g_want_device, strerror(errno));
            return -1;
        }
        snprintf(path_out, path_n, "%s", g_want_device);
        return fd;
    }
    for (int i = 0; i < MAX_CARDS; i++) {
        char path[64];
        int fd;
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno == EACCES)
                log_warn("platform: %s: permission denied - the DRM front end needs the 'video' group "
                         "(Linux) or root (OpenBSD)", path);
            continue;
        }
        if (!card_is_usable(fd)) {
            log_info("platform: %s has no connected display; trying the next card", path);
            close(fd);
            continue;
        }
        snprintf(path_out, path_n, "%s", path);
        return fd;
    }
    return -1;
}

/* --drm-list: every card, every connector, every mode, then exit.  This is what someone with a black screen
 * runs first, so it goes to stdout and not to the log. */
static void list_and_exit(void) {
    int found = 0;
    for (int i = 0; i < MAX_CARDS; i++) {
        char path[64];
        int fd;
        drmModeRes *res;
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno == EACCES) printf("%s: permission denied\n", path);
            continue;
        }
        res = drmModeGetResources(fd);
        if (!res) { printf("%s: no KMS resources (not a modesetting device)\n", path); close(fd); continue; }
        found = 1;
        printf("%s: %d connector%s, %d crtc%s\n", path, res->count_connectors,
               res->count_connectors == 1 ? "" : "s", res->count_crtcs, res->count_crtcs == 1 ? "" : "s");
        for (int k = 0; k < res->count_connectors; k++) {
            drmModeConnector *c = drmModeGetConnector(fd, res->connectors[k]);
            char name[32];
            if (!c) continue;
            conn_name(c, name, sizeof name);
            printf("  %-12s %s, %d mode%s\n", name,
                   c->connection == DRM_MODE_CONNECTED ? "connected" :
                   c->connection == DRM_MODE_DISCONNECTED ? "disconnected" : "unknown",
                   c->count_modes, c->count_modes == 1 ? "" : "s");
            for (int m = 0; m < c->count_modes; m++)
                printf("      %4ux%-4u @%3u%s\n", (unsigned)c->modes[m].hdisplay, (unsigned)c->modes[m].vdisplay,
                       (unsigned)c->modes[m].vrefresh,
                       (c->modes[m].type & DRM_MODE_TYPE_PREFERRED) ? "   (preferred)" : "");
            drmModeFreeConnector(c);
        }
        drmModeFreeResources(res);
        close(fd);
    }
    if (!found)
        printf("No usable /dev/dri/card* found. Check that a KMS driver is loaded and that you may open it.\n");
    exit(0);
}

/* ============================================================ presenting */

static void page_flip_handler(int fd, unsigned int frame, unsigned int sec, unsigned int usec, void *data) {
    (void)fd; (void)frame; (void)sec; (void)usec;
    if (data) *(int *)data = 0;
}

static void wait_for_flip(void) {
    drmEventContext ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.version = 2;                       /* 2 is the version that has page_flip_handler and nothing newer */
    ctx.page_flip_handler = page_flip_handler;
    while (D.flip_pending) {
        fd_set fds;
        struct timeval tv;
        int r;
        FD_ZERO(&fds);
        FD_SET(D.fd, &fds);
        tv.tv_sec = 0;
        tv.tv_usec = FLIP_TIMEOUT_US;
        r = select(D.fd + 1, &fds, NULL, NULL, &tv);
        if (r < 0 && errno == EINTR) continue;    /* a VT switch signal; the flip is still coming */
        if (r <= 0) {
            log_warn("platform: no page flip completion in %d ms; carrying on without it", FLIP_TIMEOUT_US / 1000);
            D.flip_pending = 0;
            break;
        }
        drmHandleEvent(D.fd, &ctx);
    }
}

static void present_fb(uint32_t fb) {
    uint32_t flags = DRM_MODE_PAGE_FLIP_EVENT;

    wait_for_flip();
    if (D.suspended) return;

    if (!D.crtc_set) {
        if (drmModeSetCrtc(D.fd, D.crtc_id, fb, 0, 0, &D.conn_id, 1, &D.mode) != 0) {
            log_warn("platform: drmModeSetCrtc failed: %s", strerror(errno));
            return;
        }
        D.crtc_set = 1;
        return;
    }
    if (!D.vsync && D.async_flip_ok) flags |= DRM_MODE_PAGE_FLIP_ASYNC;
    D.flip_pending = 1;
    if (drmModePageFlip(D.fd, D.crtc_id, fb, flags, &D.flip_pending) == 0) return;

    if (flags & DRM_MODE_PAGE_FLIP_ASYNC) {
        /* The driver does not do tearing flips.  Say so once and stop asking. */
        log_info("platform: this driver has no asynchronous page flip; presenting at the refresh rate instead");
        D.async_flip_ok = 0;
        if (drmModePageFlip(D.fd, D.crtc_id, fb, DRM_MODE_PAGE_FLIP_EVENT, &D.flip_pending) == 0) return;
    }
    D.flip_pending = 0;
    /* Last resort: a blocking mode set with the new buffer.  Slower and it tears, but it is never rejected. */
    if (drmModeSetCrtc(D.fd, D.crtc_id, fb, 0, 0, &D.conn_id, 1, &D.mode) != 0)
        log_warn("platform: cannot present the frame: %s", strerror(errno));
}

/* ============================================================ path (b): DRM dumb buffers + gl_soft.c */
#ifdef SC_DRM_SOFT

typedef struct {
    uint32_t handle, pitch, fb;
    uint64_t size;
    uint8_t *map;
} DumbBuf;

static DumbBuf S_buf[2];
static int S_back;
static int *S_xmap, *S_ymap;
static int S_dx, S_dy, S_dw, S_dh;          /* the letterboxed picture inside the scanout */

static void dumb_free(int fd, DumbBuf *b) {
    if (b->map) munmap(b->map, (size_t)b->size);
    if (b->fb) drmModeRmFB(fd, b->fb);
    if (b->handle) drmModeDestroyDumbBuffer(fd, b->handle);
    memset(b, 0, sizeof *b);
}

static int dumb_create(int fd, int w, int h, DumbBuf *b) {
    uint64_t off = 0;
    void *p;
    memset(b, 0, sizeof *b);
    if (drmModeCreateDumbBuffer(fd, (uint32_t)w, (uint32_t)h, 32, 0, &b->handle, &b->pitch, &b->size) != 0) {
        log_warn("platform: dumb buffer creation failed: %s", strerror(errno));
        return 0;
    }
    if (drmModeAddFB(fd, (uint32_t)w, (uint32_t)h, 24, 32, b->pitch, b->handle, &b->fb) != 0) {
        log_warn("platform: drmModeAddFB failed: %s", strerror(errno));
        dumb_free(fd, b);
        return 0;
    }
    if (drmModeMapDumbBuffer(fd, b->handle, &off) != 0) {
        log_warn("platform: dumb buffer map ioctl failed: %s", strerror(errno));
        dumb_free(fd, b);
        return 0;
    }
    p = mmap(NULL, (size_t)b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    if (p == MAP_FAILED) {
        log_warn("platform: mmap of the dumb buffer failed: %s", strerror(errno));
        b->map = NULL;
        dumb_free(fd, b);
        return 0;
    }
    b->map = (uint8_t *)p;
    memset(b->map, 0, (size_t)b->size);     /* the letterbox bars, painted once */
    return 1;
}

/* The logical framebuffer, letterboxed into the scanout, with a nearest-neighbour map per axis.  The scaling is
 * nearest rather than filtered on purpose: this path is already the slow one, and a box filter over an upscale
 * is a blur, not detail. */
static void build_scaler(void) {
    long sw = D.scan_w, sh = D.scan_h;
    long fw = D.width, fh = D.height;
    long w = sw, h = fh * sw / fw;
    if (h > sh) { h = sh; w = fw * sh / fh; }
    S_dw = (int)(w < 1 ? 1 : w);
    S_dh = (int)(h < 1 ? 1 : h);
    S_dx = (D.scan_w - S_dw) / 2;
    S_dy = (D.scan_h - S_dh) / 2;
    free(S_xmap);
    free(S_ymap);
    S_xmap = (int *)xmalloc((size_t)S_dw * sizeof *S_xmap);
    S_ymap = (int *)xmalloc((size_t)S_dh * sizeof *S_ymap);
    for (int x = 0; x < S_dw; x++) S_xmap[x] = (int)((long)x * D.width / S_dw);
    for (int y = 0; y < S_dh; y++) S_ymap[y] = (int)((long)y * D.height / S_dh);
}

static void present_soft(void) {
    int fw = 0, fh = 0;
    const uint8_t *src = glfb_pixels(&fw, &fh);
    DumbBuf *b = &S_buf[S_back];
    if (!src || fw <= 0 || fh <= 0 || !b->map) return;

    for (int y = 0; y < S_dh; y++) {
        int sy = S_ymap[y];
        const uint8_t *srow;
        uint8_t *drow;
        if (sy >= fh) sy = fh - 1;
        /* gl_soft.c keeps row 0 at the bottom, as OpenGL does; the scanout has row 0 at the top. */
        srow = src + (size_t)(fh - 1 - sy) * (size_t)fw * 4;
        drow = b->map + (size_t)(S_dy + y) * (size_t)b->pitch + (size_t)S_dx * 4;
        for (int x = 0; x < S_dw; x++) {
            int sx = S_xmap[x];
            const uint8_t *p;
            if (sx >= fw) sx = fw - 1;
            p = srow + (size_t)sx * 4;
            /* XRGB8888 is little-endian by definition, so the bytes are written B, G, R, x rather than a
             * uint32 - which keeps this correct on a big-endian host as well. */
            drow[x * 4 + 0] = p[2];
            drow[x * 4 + 1] = p[1];
            drow[x * 4 + 2] = p[0];
            drow[x * 4 + 3] = 0;
        }
    }
    present_fb(b->fb);
    S_back ^= 1;
}

static int gfx_init(void) {
    if (!dumb_create(D.fd, D.scan_w, D.scan_h, &S_buf[0])) return 0;
    if (!dumb_create(D.fd, D.scan_w, D.scan_h, &S_buf[1])) { dumb_free(D.fd, &S_buf[0]); return 0; }
    glfb_resize(D.width, D.height);
    build_scaler();
    log_info("platform: software path - gl_soft.c renders %dx%d, scaled to %dx%d at (%d,%d) of the %dx%d "
             "scanout, two dumb buffers", D.width, D.height, S_dw, S_dh, S_dx, S_dy, D.scan_w, D.scan_h);
    return 1;
}

static void gfx_shutdown(void) {
    dumb_free(D.fd, &S_buf[0]);
    dumb_free(D.fd, &S_buf[1]);
    free(S_xmap); S_xmap = NULL;
    free(S_ymap); S_ymap = NULL;
}

static void gfx_present(void) { present_soft(); }
static void *gfx_proc(const char *name) { return glfb_proc(name); }
static const char *gfx_name(void) { return "dumb buffers + gl_soft.c"; }

/* ============================================================ path (a): GBM + EGL + the real GL */
#else

static struct gbm_device *G_dev;
static struct gbm_surface *G_surf;
static EGLDisplay G_dpy = EGL_NO_DISPLAY;
static EGLContext G_ctx = EGL_NO_CONTEXT;
static EGLSurface G_egl_surf = EGL_NO_SURFACE;
static struct gbm_bo *G_front;

/* The DRM framebuffer for a GBM buffer object, made once and hung off the bo, so that the two or three buffers
 * GBM rotates through are wrapped once each and not once a frame. */
static void bo_destroy_fb(struct gbm_bo *bo, void *data) {
    uint32_t *fb = (uint32_t *)data;
    (void)bo;
    if (fb) {
        if (*fb) drmModeRmFB(g_fd, *fb);
        free(fb);
    }
}

static uint32_t fb_for_bo(struct gbm_bo *bo) {
    uint32_t *fb = (uint32_t *)gbm_bo_get_user_data(bo);
    uint32_t handle, stride, w, h;
    if (fb) return *fb;
    w = gbm_bo_get_width(bo);
    h = gbm_bo_get_height(bo);
    stride = gbm_bo_get_stride(bo);
    handle = gbm_bo_get_handle(bo).u32;
    fb = (uint32_t *)xmalloc(sizeof *fb);
    *fb = 0;
    if (drmModeAddFB(D.fd, w, h, 24, 32, stride, handle, fb) != 0) {
        log_warn("platform: drmModeAddFB for the GBM buffer failed: %s", strerror(errno));
        free(fb);
        return 0;
    }
    gbm_bo_set_user_data(bo, fb, bo_destroy_fb);
    return *fb;
}

/* eglChooseConfig does not understand "and the native visual has to be the GBM format I asked for", so the
 * matching configs are walked and the one whose EGL_NATIVE_VISUAL_ID is XRGB8888 is taken. */
static int choose_config(EGLConfig *out) {
    static const EGLint attrs[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_DEPTH_SIZE,      16,
        EGL_NONE
    };
    EGLConfig list[64];
    EGLint n = 0;
    if (!eglChooseConfig(G_dpy, attrs, list, 64, &n) || n <= 0) return 0;
    for (EGLint i = 0; i < n; i++) {
        EGLint id = 0;
        if (!eglGetConfigAttrib(G_dpy, list[i], EGL_NATIVE_VISUAL_ID, &id)) continue;
        if ((uint32_t)id == GBM_FORMAT_XRGB8888) { *out = list[i]; return 1; }
    }
    *out = list[0];     /* no exact match: the driver may still accept it, and a warning is better than a refusal */
    log_warn("platform: no EGL config whose native visual is XRGB8888; taking the first one and hoping");
    return 1;
}

static int gfx_init(void) {
    EGLConfig cfg;
    EGLint major = 0, minor = 0;
    EGLDisplay (*get_platform_display)(EGLenum, void *, const EGLint *);

    G_dev = gbm_create_device(D.fd);
    if (!G_dev) {
        log_warn("platform: gbm_create_device failed - this build needs Mesa's GBM");
        return 0;
    }
    G_surf = gbm_surface_create(G_dev, (uint32_t)D.scan_w, (uint32_t)D.scan_h, GBM_FORMAT_XRGB8888,
                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    if (!G_surf) {
        log_warn("platform: gbm_surface_create %dx%d failed", D.scan_w, D.scan_h);
        return 0;
    }
    /* eglGetPlatformDisplayEXT is the correct call and has been in Mesa for a decade; eglGetDisplay with a GBM
     * device is the older spelling and still works, so it is the fallback rather than a failure. */
    get_platform_display = (EGLDisplay (*)(EGLenum, void *, const EGLint *))(uintptr_t)
        eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (get_platform_display) G_dpy = get_platform_display(EGL_PLATFORM_GBM_KHR, G_dev, NULL);
    else G_dpy = eglGetDisplay((EGLNativeDisplayType)G_dev);
    if (G_dpy == EGL_NO_DISPLAY) { log_warn("platform: no EGL display on the GBM device"); return 0; }
    if (!eglInitialize(G_dpy, &major, &minor)) { log_warn("platform: eglInitialize failed"); return 0; }

    /* The whole reason this path exists: a DESKTOP GL context, so the fixed-function renderer runs unchanged.
     * A driver that only offers GLES fails here, and that is the honest place to fail. */
    if (!eglBindAPI(EGL_OPENGL_API)) {
        log_warn("platform: this EGL has no desktop OpenGL (eglBindAPI(EGL_OPENGL_API) failed). The client "
                 "renders with fixed-function GL 1.1, which GLES does not have; rebuild with "
                 "\"make drm DRM_GL=soft\" for the software path.");
        return 0;
    }
    if (!choose_config(&cfg)) { log_warn("platform: no usable EGL config"); return 0; }
    G_ctx = eglCreateContext(G_dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (G_ctx == EGL_NO_CONTEXT) { log_warn("platform: eglCreateContext failed"); return 0; }
    G_egl_surf = eglCreateWindowSurface(G_dpy, cfg, (EGLNativeWindowType)G_surf, NULL);
    if (G_egl_surf == EGL_NO_SURFACE) { log_warn("platform: eglCreateWindowSurface failed"); return 0; }
    if (!eglMakeCurrent(G_dpy, G_egl_surf, G_egl_surf, G_ctx)) {
        log_warn("platform: eglMakeCurrent failed");
        return 0;
    }
    log_info("platform: hardware path - EGL %d.%d on GBM, desktop GL context, %s", (int)major, (int)minor,
             eglQueryString(G_dpy, EGL_VENDOR) ? eglQueryString(G_dpy, EGL_VENDOR) : "unknown vendor");
    return 1;
}

static void gfx_present(void) {
    struct gbm_bo *bo;
    uint32_t fb;

    if (!eglSwapBuffers(G_dpy, G_egl_surf)) {
        log_warn("platform: eglSwapBuffers failed");
        return;
    }
    bo = gbm_surface_lock_front_buffer(G_surf);
    if (!bo) { log_warn("platform: gbm_surface_lock_front_buffer returned nothing"); return; }
    fb = fb_for_bo(bo);
    if (fb) present_fb(fb);
    /* Released only after the flip that replaced it has completed, which present_fb waited for. */
    if (G_front) gbm_surface_release_buffer(G_surf, G_front);
    G_front = bo;
}

static void gfx_shutdown(void) {
    if (G_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(G_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (G_egl_surf != EGL_NO_SURFACE) eglDestroySurface(G_dpy, G_egl_surf);
        if (G_ctx != EGL_NO_CONTEXT) eglDestroyContext(G_dpy, G_ctx);
        eglTerminate(G_dpy);
    }
    G_dpy = EGL_NO_DISPLAY;
    G_ctx = EGL_NO_CONTEXT;
    G_egl_surf = EGL_NO_SURFACE;
    if (G_front && G_surf) gbm_surface_release_buffer(G_surf, G_front);
    G_front = NULL;
    if (G_surf) gbm_surface_destroy(G_surf);
    G_surf = NULL;
    if (G_dev) gbm_device_destroy(G_dev);
    G_dev = NULL;
}

static void *gfx_proc(const char *name) { return (void *)(uintptr_t)eglGetProcAddress(name); }
static const char *gfx_name(void) { return "GBM + EGL, desktop GL"; }

#endif /* SC_DRM_SOFT */

/* ============================================================ platform.h */

int plat_is_headless(void) { return 0; }

int plat_init(const char *title, int width, int height) {
    drmModeRes *res = NULL;
    drmModeConnector *conn = NULL;
    drmModeCrtc *saved;
    DrmInputSink sink;

    (void)title;
    if (g_want_list) list_and_exit();

    memset(&D, 0, sizeof D);
    D.fd = -1;
    D.focused = 1;
    D.vsync = 1;
    D.async_flip_ok = 1;

    D.fd = open_card(D.card_path, sizeof D.card_path);
    if (D.fd < 0) {
        log_warn("platform: no usable DRM device. Run with --drm-list to see what is there; the usual causes "
                 "are no KMS driver loaded, no display connected, or no permission on /dev/dri/card*.");
        return 0;
    }
    g_fd = D.fd;

    /* Master is needed to set a mode.  Root has it, and so does the first process to open the card when nothing
     * else holds it; an X server or a compositor on another VT does not give it up, which is the usual reason
     * this fails, so the message says so. */
    if (drmSetMaster(D.fd) != 0)
        log_info("platform: drmSetMaster: %s (carrying on - this is normal when we are already master, and "
                 "fatal only if a mode set fails below)", strerror(errno));

    res = drmModeGetResources(D.fd);
    if (!res) {
        log_warn("platform: %s has no KMS resources: %s", D.card_path, strerror(errno));
        close(D.fd);
        D.fd = g_fd = -1;
        return 0;
    }
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnector *c = drmModeGetConnector(D.fd, res->connectors[i]);
        char name[32];
        if (!c) continue;
        conn_name(c, name, sizeof name);
        log_info("platform: connector %s: %s, %d modes", name,
                 c->connection == DRM_MODE_CONNECTED ? "connected" : "not connected", c->count_modes);
        if (!conn) {
            int match = g_want_conn ? name_eq(name, g_want_conn)
                                    : (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0);
            if (match && c->count_modes > 0) {
                conn = c;
                snprintf(D.conn_name, sizeof D.conn_name, "%s", name);
                continue;
            }
        }
        drmModeFreeConnector(c);
    }
    if (!conn) {
        log_warn("platform: %s has no usable connector%s%s. --drm-list shows what is available.",
                 D.card_path, g_want_conn ? " called " : "", g_want_conn ? g_want_conn : "");
        drmModeFreeResources(res);
        close(D.fd);
        D.fd = g_fd = -1;
        return 0;
    }
    if (!pick_mode(conn, g_want_mode, &D.mode) || !pick_crtc(D.fd, res, conn, &D.crtc_id)) {
        log_warn("platform: connector %s has no mode or no CRTC to drive it", D.conn_name);
        drmModeFreeConnector(conn);
        drmModeFreeResources(res);
        close(D.fd);
        D.fd = g_fd = -1;
        return 0;
    }
    D.conn_id = conn->connector_id;
    D.scan_w = D.mode.hdisplay;
    D.scan_h = D.mode.vdisplay;
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);

    /* The console's own CRTC configuration, copied into the plain variables the signal handler may read. */
    saved = drmModeGetCrtc(D.fd, D.crtc_id);
    if (saved) {
        g_saved_crtc = saved->crtc_id;
        g_saved_fb = saved->buffer_id;
        g_saved_x = saved->x;
        g_saved_y = saved->y;
        g_saved_conn = D.conn_id;
        g_saved_mode_valid = saved->mode_valid;
        g_saved_mode = saved->mode;
        g_saved_valid = 1;
        drmModeFreeCrtc(saved);
    } else {
        log_warn("platform: could not read the console's current CRTC; it cannot be restored exactly on exit "
                 "(the kernel still restores the console when the device is closed)");
    }

    install_handlers();

    /* What the client renders into.  The hardware path renders at the mode's own resolution - the GBM surface is
     * that size and there is nothing to gain from anything else.  The software path rasterises every pixel on
     * the CPU, so it renders small and is scaled up. */
#ifdef SC_DRM_SOFT
    D.width = g_want_rw > 0 ? g_want_rw : (width > 0 ? width : 854);
    D.height = g_want_rh > 0 ? g_want_rh : (height > 0 ? height : 480);
    if (D.width < DRM_MIN_W) D.width = DRM_MIN_W;
    if (D.height < DRM_MIN_H) D.height = DRM_MIN_H;
#else
    if (g_want_rw > 0 || g_want_rh > 0)
        log_warn("platform: --drm-render only applies to the software build; this one renders at the mode size");
    if ((width > 0 && width != D.scan_w) || (height > 0 && height != D.scan_h))
        log_info("platform: --width/--height do not apply on a DRM console; rendering at the mode's %dx%d",
                 D.scan_w, D.scan_h);
    D.width = D.scan_w;
    D.height = D.scan_h;
#endif

    /* The console before the picture: graphics mode has to be on before the first mode set, or the kernel's text
     * console and this process fight over the CRTC. */
    D.have_vt = drmin_console_enter(SIGUSR1, SIGUSR2);

    if (!gfx_init()) {
        log_warn("platform: could not set up the rendering path on %s", D.card_path);
        drmin_console_leave();
        drm_restore();
        close(D.fd);
        D.fd = g_fd = -1;
        return 0;
    }

    sink.ctx = NULL;
    sink.key = sink_key;
    sink.button = sink_button;
    sink.motion = sink_motion;
    sink.wheel = sink_wheel;
    drmin_open(&sink, g_want_kbd, g_want_mouse);

    D.mouse_x = D.width / 2;
    D.mouse_y = D.height / 2;
    D.num_on = 1;
    D.inited = 1;

    log_info("platform: DRM/KMS - %s, connector %s, mode %dx%d@%u, %s", D.card_path, D.conn_name,
             D.scan_w, D.scan_h, (unsigned)D.mode.vrefresh, gfx_name());
    log_info("platform: input %s, %s; Ctrl+Alt+Backspace quits, Ctrl+Alt+F1..F12 switches terminal",
             drmin_name(), D.have_vt ? "on a virtual terminal" : "with no virtual terminal to switch to");
    log_info("platform: characters are translated with a US QWERTY table; a different keyboard layout will "
             "type the right letters and the wrong punctuation");
    return 1;
}

void plat_shutdown(void) {
    if (!D.inited) return;
    wait_for_flip();
    drmin_close();
    gfx_shutdown();
    drmin_console_leave();
    drm_restore();
    if (D.fd >= 0) close(D.fd);
    D.fd = g_fd = -1;
    g_saved_valid = 0;
    free(D.clip);
    memset(&D, 0, sizeof D);
}

/* A virtual terminal switch, handled between frames rather than in the signal handler, because dropping master
 * and setting a CRTC are not things to do from one. */
static void handle_vt_switch(void) {
    if (g_vt_release) {
        g_vt_release = 0;
        release_all_keys();
        D.suspended = 1;
        D.flip_pending = 0;
        drmDropMaster(D.fd);
        drmin_console_ack_release();
        log_info("platform: switched away; DRM master dropped");
    }
    if (g_vt_acquire) {
        g_vt_acquire = 0;
        if (drmSetMaster(D.fd) != 0) log_warn("platform: drmSetMaster on switching back: %s", strerror(errno));
        drmin_console_ack_acquire();
        D.suspended = 0;
        D.crtc_set = 0;             /* whatever ran on the other terminal changed the mode; set it again */
        log_info("platform: switched back; DRM master retaken");
    }
}

int plat_poll_event(Event *ev) {
    if (D.q_count == 0) {
        handle_vt_switch();
        if (g_term_count) { g_term_count = 0; quit_now(); }
        drmin_poll();
        /* Key repeat, timed here so that evdev and wscons behave the same; see the header comment. */
        {
            double t = now_seconds();
            for (int k = 1; k < KEY_COUNT; k++) {
                if (!D.keys[k] || D.repeat_at[k] <= 0.0 || t < D.repeat_at[k]) continue;
                D.repeat_at[k] = t + REPEAT_RATE_MS / 1000.0;
                emit_key(k, 1, 1);
            }
        }
    }
    if (D.q_count == 0) return 0;
    *ev = D.queue[D.q_head];
    D.q_head = (D.q_head + 1) % EVQ_SIZE;
    D.q_count--;
    return 1;
}

void plat_swap_buffers(void) {
    if (D.suspended) {
        /* Switched away: nothing to draw on, and a flip without master fails.  Do not spin. */
        plat_sleep_ms(50);
        return;
    }
    gfx_present();
}

void plat_get_size(int *w, int *h) {
    if (w) *w = D.width;
    if (h) *h = D.height;
}

void plat_set_vsync(int on) { D.vsync = on ? 1 : 0; }

/* There is no window, so the game is always fullscreen and there is nothing to toggle. */
void plat_set_fullscreen(int on) {
    if (on) return;
    log_info("platform: a DRM console has no windows; the game stays fullscreen");
}

void *plat_gl_proc(const char *name) { return gfx_proc(name); }

int plat_key_down(int key) { return (key > 0 && key < KEY_COUNT) ? D.keys[key] : 0; }
int plat_mouse_down(int button) { return (button >= 0 && button < MOUSE_BUTTONS) ? D.buttons[button] : 0; }

void plat_get_mouse(int *x, int *y) {
    if (x) *x = D.mouse_x;
    if (y) *y = D.mouse_y;
}

void plat_set_mouse(int x, int y) { D.mouse_x = x; D.mouse_y = y; }   /* [fgmisc] Mouse.setCursorPosition */

/* Nothing to hide and nothing to warp: the devices only ever give relative motion.  A grab therefore only parks
 * the GUI pointer in the middle and stops it wandering. */
void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (grab == D.grabbed) return;
    D.grabbed = grab;
    D.dx = D.dy = 0;
    if (grab) { D.mouse_x = D.width / 2; D.mouse_y = D.height / 2; }
}

void plat_mouse_delta(int *dx, int *dy) {
    if (dx) *dx = D.dx;
    if (dy) *dy = D.dy;
    D.dx = D.dy = 0;
}

/* A bare console has no clipboard, so this is a buffer inside the process - as in the headless and terminal
 * builds.  Copy and paste within the game's own text fields therefore works; nothing crosses the process. */
const char *plat_clipboard_get(void) { return D.clip ? D.clip : ""; }

void plat_clipboard_set(const char *utf8) {
    size_t n = utf8 ? strlen(utf8) : 0;
    free(D.clip);
    D.clip = (char *)xmalloc(n + 1);
    memcpy(D.clip, utf8 ? utf8 : "", n);
    D.clip[n] = 0;
}

/* No desktop, so no opener.  Forking xdg-open here would put a browser on a machine that has no window system,
 * and the URL would be lost; logging it is the useful thing. */
int plat_open_url(const char *url_or_path) {
    log_info("platform: no desktop on a DRM console, not opening %s", url_or_path ? url_or_path : "(null)");
    return 0;
}

/* Scripted runs work here exactly as they do in the terminal build: --script drives the same queue the devices
 * feed.  A run with no keyboard at all is then still useful. */
void plat_inject_event(const Event *e) {
    if (!e) return;
    switch (e->type) {
    case EV_KEY_DOWN: emit_key(e->key, 1, e->repeat); break;
    case EV_KEY_UP:   emit_key(e->key, 0, 0); break;
    case EV_MOUSE_DOWN: sink_button(NULL, e->key, 1); break;
    case EV_MOUSE_UP:   sink_button(NULL, e->key, 0); break;
    case EV_RESIZE:
        log_warn("platform: the DRM mode decides the framebuffer size; ignoring an injected resize");
        break;
    default: push_event(e); break;
    }
}

void plat_inject_mouse(int x, int y, int dx, int dy) {
    if (x >= 0) D.mouse_x = x;
    if (y >= 0) D.mouse_y = y;
    D.dx += dx;
    D.dy += dy;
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
