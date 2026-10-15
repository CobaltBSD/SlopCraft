/* platform.h - thin OS abstraction. Implemented five times: platform_win32.c (WGL), platform_x11.c (Xlib + GLX),
 * platform_headless.c, which has no window system under it at all, platform_tty.c (a terminal, drawing through
 * src/gl_egl.c or, where there is no EGL, src/gl_soft.c - see src/gl_fb.h) and platform_drm.c (DRM/KMS on a bare
 * console, with either EGL on GBM or that same software rasteriser).
 * The rest of the client only talks to the OS through this interface. */
#ifndef SC_PLATFORM_H
#define SC_PLATFORM_H

#include <stdint.h>

/* Key codes follow LWJGL 2 / Minecraft 1.12.2 keyboard scancodes so that
 * options.txt key bindings can be read unchanged. */
enum {
    KEY_NONE = 0, KEY_ESCAPE = 1, KEY_1 = 2, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,
    KEY_MINUS = 12, KEY_EQUALS = 13, KEY_BACK = 14, KEY_TAB = 15,
    KEY_Q = 16, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P,
    KEY_LBRACKET = 26, KEY_RBRACKET = 27, KEY_RETURN = 28, KEY_LCONTROL = 29,
    KEY_A = 30, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L,
    KEY_SEMICOLON = 39, KEY_APOSTROPHE = 40, KEY_GRAVE = 41, KEY_LSHIFT = 42, KEY_BACKSLASH = 43,
    KEY_Z = 44, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M,
    KEY_COMMA = 51, KEY_PERIOD = 52, KEY_SLASH = 53, KEY_RSHIFT = 54, KEY_MULTIPLY = 55,
    KEY_LMENU = 56, KEY_SPACE = 57, KEY_CAPITAL = 58,
    KEY_F1 = 59, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_F11 = 87, KEY_F12 = 88,
    KEY_RCONTROL = 157, KEY_RMENU = 184, KEY_HOME = 199, KEY_UP = 200, KEY_PRIOR = 201,
    KEY_LEFT = 203, KEY_RIGHT = 205, KEY_END = 207, KEY_DOWN = 208, KEY_NEXT = 209,
    KEY_INSERT = 210, KEY_DELETE = 211,
    KEY_COUNT = 256
};

enum { MOUSE_LEFT = 0, MOUSE_RIGHT = 1, MOUSE_MIDDLE = 2, MOUSE_BUTTONS = 8 };

typedef enum {
    EV_NONE, EV_KEY_DOWN, EV_KEY_UP, EV_CHAR, EV_MOUSE_DOWN, EV_MOUSE_UP,
    EV_MOUSE_WHEEL, EV_RESIZE, EV_FOCUS, EV_CLOSE
} EventType;

typedef struct {
    EventType type;
    int key;        /* KEY_* for key events, MOUSE_* for mouse buttons */
    uint32_t chr;   /* unicode codepoint for EV_CHAR */
    int repeat;     /* key auto-repeat */
    int wheel;      /* +/- notches */
    int x, y;       /* mouse position / new size */
    int focused;
} Event;

/* 1 in the headless build (make headless: platform_headless.c + gl_null.c), 0 in the windowed ones. It is decided
 * by which platform object was linked, not at run time - there is no flag that turns a windowed build headless.
 * A headless build opens no window, reads nothing from the desktop and draws through a GL that rasterises nothing;
 * input comes only from plat_inject_* and, in the game, from the --script ops. */
int     plat_is_headless(void);
/* Queue an event exactly as an OS backend would deliver it, updating the key / button state that plat_key_down and
 * plat_mouse_down report. EV_RESIZE is refused - the headless framebuffer is fixed at the size plat_init was given
 * and cannot follow. The windowed backends ignore the whole call: they have a real keyboard to read. */
void    plat_inject_event(const Event *ev);
/* Move the synthetic pointer to (x, y) and add (dx, dy) to what plat_mouse_delta will return. Pass x or y < 0 to
 * leave the position alone. Ignored by the windowed backends. */
void    plat_inject_mouse(int x, int y, int dx, int dy);

/* --no-show (benchmarking): create the window but never show it, never front it, never focus it and never take
 * the mouse. Windows needs a window for a WGL context, so this is how a run gets the machine's real driver and
 * real GPU timings without putting anything on the user's screen; it has to be called before plat_init. The
 * backends that have nothing to hide - headless, tty, DRM - ignore it. An off-screen window cannot be typed at,
 * so a run that uses this wants --script and --frames. */
void    plat_set_no_show(int on);

int     plat_init(const char *title, int width, int height);
void    plat_shutdown(void);
int     plat_poll_event(Event *ev);          /* returns 0 when queue empty */
void    plat_swap_buffers(void);
void    plat_get_size(int *w, int *h);
void    plat_set_vsync(int on);
/* Resolves an OpenGL entry point beyond 1.1 (ARB_vertex_buffer_object); NULL when the driver has no such function. */
void   *plat_gl_proc(const char *name);
void    plat_set_fullscreen(int on);
int     plat_key_down(int key);
int     plat_mouse_down(int button);
void    plat_get_mouse(int *x, int *y);      /* window coords, top-left origin */
/* [fgmisc] LWJGL's Mouse.setCursorPosition: the pointer to (x, y) of the window (top-left origin). While the mouse is
 * grabbed only the position the game reads moves; an off-screen (--no-show) window never moves the desktop's cursor */
void    plat_set_mouse(int x, int y);
void    plat_grab_mouse(int grab);           /* hide cursor + relative motion */
void    plat_mouse_delta(int *dx, int *dy);  /* accumulated since last call */
double  plat_time(void);                     /* seconds, monotonic */
void    plat_sleep_ms(int ms);
const char *plat_clipboard_get(void);
void    plat_clipboard_set(const char *utf8);
/* GuiScreen.openWebLink / OpenGlHelper.openFile: hands a URL ("https://...") or a file / folder path to the desktop's
 * opener (Windows: ShellExecuteA "open"; Unix: xdg-open, falling back to firefox, in a detached child). Returns 1 when
 * the request was handed over. Never called unless the player asked for it. */
int     plat_open_url(const char *url_or_path);

/* A thread with a GL context of its own on the game's window, for the loading screen (gui_splash.c), which FML's
 * SplashProgress draws on a thread of its own while the main thread loads. plat_gl_thread_start (main thread, after
 * plat_init) makes a second context for the window - shared with nothing, so the game's GL state and objects are
 * not touched, and every texture the thread uses it makes itself - and starts fn on a new thread with that context
 * current; it returns NULL where the backend has none to give (headless, tty, DRM) or the driver refused one, and
 * the caller then draws on the main thread as before. On that thread fn may call plat_gl_thread_size (the window's
 * size now), plat_gl_thread_swap (presents what it drew), plat_time and plat_sleep_ms, and nothing else of the
 * platform. plat_gl_thread_lock / unlock are a mutex the two threads share for whatever state they share.
 * plat_gl_thread_join (main thread) waits for fn to return, then deletes the context and the handle.
 *   Win32: a second WGL context on the window's pixel format, made current on the thread with the window's DC.
 *   X11: a second connection to the display (Xlib's calls stay one thread's each, so XInitThreads is not needed)
 *        and a GLX context of the window's visual on it; the window is drawn into from both connections. */
typedef struct PlatGLThread PlatGLThread;
PlatGLThread *plat_gl_thread_start(void (*fn)(PlatGLThread *t, void *arg), void *arg);
void    plat_gl_thread_size(PlatGLThread *t, int *w, int *h);
void    plat_gl_thread_swap(PlatGLThread *t);
void    plat_gl_thread_lock(PlatGLThread *t);
void    plat_gl_thread_unlock(PlatGLThread *t);
void    plat_gl_thread_join(PlatGLThread *t);

/* The terminal front end only (make tty, which compiles with -DSC_TTY): --tty-mode, --tty-size and --tty-render,
 * which have to be recorded before plat_init sets the terminal up. Implemented in platform_tty.c; no other
 * backend has them, and the options do not exist in a build that is not linking it. */
#ifdef SC_TTY
void    tty_set_mode(const char *mode);    /* "auto", "truecolor", "256" or "ascii" */
void    tty_set_size(const char *spec);    /* "COLSxROWS", overriding what the terminal reports */
void    tty_set_render(const char *spec);  /* "WIDTHxHEIGHT", the framebuffer the game renders into */
#endif

/* The DRM/KMS front end only (make drm, which compiles with -DSC_DRM): which card, which connector, which mode
 * and which input devices, all of which have to be recorded before plat_init opens anything. Implemented in
 * platform_drm.c; no other backend has them, and the options do not exist in a build that is not linking it. */
#ifdef SC_DRM
void    drm_set_device(const char *path);      /* "/dev/dri/card1" instead of scanning card0..7 */
void    drm_set_connector(const char *name);   /* "HDMI-A-1", "eDP-1", ... instead of the first connected one */
void    drm_set_mode(const char *spec);        /* "1920x1080" or "1920x1080@60" instead of the preferred mode */
void    drm_set_render(const char *spec);      /* "WIDTHxHEIGHT"; the software build only, as --tty-render is */
void    drm_set_keyboard(const char *path);    /* one input node instead of enumerating them */
void    drm_set_mouse(const char *path);
void    drm_set_list(void);                    /* print the cards, connectors and modes, then exit */
#endif

#endif
