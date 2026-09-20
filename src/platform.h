/* platform.h - thin OS abstraction. Implemented by platform_win32.c and platform_x11.c.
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

#endif
