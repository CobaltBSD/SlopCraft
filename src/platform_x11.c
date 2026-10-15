/* platform_x11.c - Xlib + GLX implementation of platform.h.
 * Legacy (compatibility) OpenGL context via glXCreateContext, LWJGL2 key codes. */
#define _POSIX_C_SOURCE 200809L

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <GL/glx.h>

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform.h"
#include "util.h"
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>

#define EVQ_SIZE 1024

static struct {
    Display *dpy;
    int screen;
    Window root, win;
    Colormap cmap;
    XVisualInfo *vi;
    GLXContext ctx;
    Cursor invisible_cursor;
    XIM im;
    XIC ic;

    Atom wm_protocols, wm_delete_window;
    Atom net_wm_state, net_wm_state_fullscreen, net_wm_name;
    Atom utf8_string, string_atom, atom_atom, clipboard, targets, incr, sel_property;

    int width, height;
    int mapped;
    int focused;
    int detectable_repeat;

    Event queue[EVQ_SIZE];
    int q_head, q_count;
    int pumped;

    unsigned char keycode_map[256];   /* X keycode -> LWJGL code */
    unsigned char keys[KEY_COUNT];
    unsigned char buttons[MOUSE_BUTTONS];
    Time press_time[256];
    unsigned char press_time_valid[256];
    int mouse_x, mouse_y;

    int grabbed;        /* grab requested by the game */
    int grab_active;     /* XGrabPointer currently in effect */
    int last_x, last_y;  /* last pointer position seen while grabbed */
    int warp_pending;
    long dx, dy;

    int swap_ext;        /* 1 EXT, 2 MESA, 3 SGI */
    void (*swap_interval_ext)(Display *, GLXDrawable, int);
    int (*swap_interval_mesa)(unsigned int);
    int (*swap_interval_sgi)(int);

    int fullscreen;
    int fs_legacy;       /* fullscreen is the override-redirect window, not the window manager's (see below) */
    int kbd_grabbed;     /* XGrabKeyboard in effect: legacy fullscreen only */
    int saved_x, saved_y, saved_w, saved_h;   /* the window's place before legacy fullscreen */

    char *sel_text;      /* text we own on CLIPBOARD */
    char *clip_buf;
} X;

/* This backend is the windowed one; src/platform_headless.c is the build that answers 1 (see platform.h). */
int plat_is_headless(void) { return 0; }

/* ------------------------------------------------------------------ events */

static void push_event(const Event *e) {
    if (X.q_count == EVQ_SIZE) {
        X.q_head = (X.q_head + 1) % EVQ_SIZE;
        X.q_count--;
    }
    X.queue[(X.q_head + X.q_count) % EVQ_SIZE] = *e;
    X.q_count++;
}

static void emit_key(int code, int down, int repeat) {
    Event e;
    if (code <= 0 || code >= KEY_COUNT) return;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = code;
    e.repeat = repeat;
    e.x = X.mouse_x; e.y = X.mouse_y;
    e.focused = X.focused;
    X.keys[code] = (unsigned char)(down ? 1 : 0);
    push_event(&e);
}

static void emit_button(int button, int down) {
    Event e;
    if (button < 0 || button >= MOUSE_BUTTONS) return;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    e.x = X.mouse_x; e.y = X.mouse_y;
    e.focused = X.focused;
    X.buttons[button] = (unsigned char)(down ? 1 : 0);
    push_event(&e);
}

static void emit_wheel(int notches) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_MOUSE_WHEEL;
    e.wheel = notches;
    e.x = X.mouse_x; e.y = X.mouse_y;
    e.focused = X.focused;
    push_event(&e);
}

static void emit_char(uint32_t cp) {
    Event e;
    if (cp < 32 || cp == 127 || (cp >= 0x80 && cp < 0xA0) || cp > 0x10FFFF) return;
    memset(&e, 0, sizeof e);
    e.type = EV_CHAR;
    e.chr = cp;
    e.focused = X.focused;
    push_event(&e);
}

static void release_all_input(void) {
    int i;
    for (i = 0; i < KEY_COUNT; i++)
        if (X.keys[i]) emit_key(i, 0, 0);
    for (i = 0; i < MOUSE_BUTTONS; i++)
        if (X.buttons[i]) emit_button(i, 0);
}

/* ------------------------------------------------------------ key mapping */

static int keysym_to_lwjgl(KeySym ks) {
    if (ks >= XK_a && ks <= XK_z) ks = ks - XK_a + XK_A;
    switch (ks) {
    case XK_Escape: return KEY_ESCAPE;
    case XK_1: return KEY_1; case XK_2: return KEY_2; case XK_3: return KEY_3;
    case XK_4: return KEY_4; case XK_5: return KEY_5; case XK_6: return KEY_6;
    case XK_7: return KEY_7; case XK_8: return KEY_8; case XK_9: return KEY_9;
    case XK_0: return KEY_0;
    case XK_minus: return KEY_MINUS;
    case XK_equal: return KEY_EQUALS;
    case XK_BackSpace: return KEY_BACK;
    case XK_Tab: case XK_ISO_Left_Tab: return KEY_TAB;
    case XK_Q: return KEY_Q; case XK_W: return KEY_W; case XK_E: return KEY_E;
    case XK_R: return KEY_R; case XK_T: return KEY_T; case XK_Y: return KEY_Y;
    case XK_U: return KEY_U; case XK_I: return KEY_I; case XK_O: return KEY_O;
    case XK_P: return KEY_P;
    case XK_bracketleft: return KEY_LBRACKET;
    case XK_bracketright: return KEY_RBRACKET;
    case XK_Return: return KEY_RETURN;
    case XK_Control_L: return KEY_LCONTROL;
    case XK_A: return KEY_A; case XK_S: return KEY_S; case XK_D: return KEY_D;
    case XK_F: return KEY_F; case XK_G: return KEY_G; case XK_H: return KEY_H;
    case XK_J: return KEY_J; case XK_K: return KEY_K; case XK_L: return KEY_L;
    case XK_semicolon: return KEY_SEMICOLON;
    case XK_apostrophe: return KEY_APOSTROPHE;
    case XK_grave: return KEY_GRAVE;
    case XK_Shift_L: return KEY_LSHIFT;
    case XK_backslash: return KEY_BACKSLASH;
    case XK_Z: return KEY_Z; case XK_X: return KEY_X; case XK_C: return KEY_C;
    case XK_V: return KEY_V; case XK_B: return KEY_B; case XK_N: return KEY_N;
    case XK_M: return KEY_M;
    case XK_comma: return KEY_COMMA;
    case XK_period: return KEY_PERIOD;
    case XK_slash: return KEY_SLASH;
    case XK_Shift_R: return KEY_RSHIFT;
    case XK_KP_Multiply: return KEY_MULTIPLY;
    case XK_Alt_L: case XK_Meta_L: return KEY_LMENU;
    case XK_space: return KEY_SPACE;
    case XK_Caps_Lock: return KEY_CAPITAL;
    case XK_F1: return KEY_F1; case XK_F2: return KEY_F2; case XK_F3: return KEY_F3;
    case XK_F4: return KEY_F4; case XK_F5: return KEY_F5; case XK_F6: return KEY_F6;
    case XK_F7: return KEY_F7; case XK_F8: return KEY_F8; case XK_F9: return KEY_F9;
    case XK_F10: return KEY_F10;
    case XK_Num_Lock: return 0x45;                 /* NUMLOCK */
    case XK_Scroll_Lock: return 0x46;              /* SCROLL */
    case XK_KP_7: case XK_KP_Home: return 0x47;    /* NUMPAD7 */
    case XK_KP_8: case XK_KP_Up: return 0x48;
    case XK_KP_9: case XK_KP_Prior: return 0x49;
    case XK_KP_Subtract: return 0x4A;              /* SUBTRACT */
    case XK_KP_4: case XK_KP_Left: return 0x4B;
    case XK_KP_5: case XK_KP_Begin: return 0x4C;
    case XK_KP_6: case XK_KP_Right: return 0x4D;
    case XK_KP_Add: return 0x4E;                   /* ADD */
    case XK_KP_1: case XK_KP_End: return 0x4F;
    case XK_KP_2: case XK_KP_Down: return 0x50;
    case XK_KP_3: case XK_KP_Next: return 0x51;
    case XK_KP_0: case XK_KP_Insert: return 0x52;
    case XK_KP_Decimal: case XK_KP_Delete: return 0x53;  /* DECIMAL */
    case XK_less: return 0x56;                     /* ISO 102nd key */
    case XK_F11: return KEY_F11;
    case XK_F12: return KEY_F12;
    case XK_F13: return 0x64; case XK_F14: return 0x65; case XK_F15: return 0x66;
    case XK_F16: return 0x67; case XK_F17: return 0x68; case XK_F18: return 0x69;
    case XK_F19: return 0x71;
    case XK_KP_Equal: return 0x8D;                 /* NUMPADEQUALS */
    case XK_KP_Enter: return 0x9C;                 /* NUMPADENTER */
    case XK_Control_R: return KEY_RCONTROL;
    case XK_KP_Separator: return 0xB3;             /* NUMPADCOMMA */
    case XK_KP_Divide: return 0xB5;                /* DIVIDE */
    case XK_Print: case XK_Sys_Req: return 0xB7;   /* SYSRQ */
    case XK_Alt_R: case XK_Meta_R: case XK_ISO_Level3_Shift: case XK_Mode_switch: return KEY_RMENU;
    case XK_Pause: case XK_Break: return 0xC5;     /* PAUSE */
    case XK_Home: return KEY_HOME;
    case XK_Up: return KEY_UP;
    case XK_Prior: return KEY_PRIOR;
    case XK_Left: return KEY_LEFT;
    case XK_Right: return KEY_RIGHT;
    case XK_End: return KEY_END;
    case XK_Down: return KEY_DOWN;
    case XK_Next: return KEY_NEXT;
    case XK_Insert: return KEY_INSERT;
    case XK_Delete: return KEY_DELETE;
    case XK_Clear: return 0xDA;                    /* CLEAR */
    case XK_Super_L: return 0xDB;                  /* LMETA */
    case XK_Super_R: return 0xDC;                  /* RMETA */
    case XK_Menu: return 0xDD;                     /* APPS */
    default: return 0;
    }
}

static void build_keymap(void) {
    int min_kc, max_kc, kc;
    memset(X.keycode_map, 0, sizeof X.keycode_map);
    XDisplayKeycodes(X.dpy, &min_kc, &max_kc);
    if (min_kc < 0) min_kc = 0;
    if (max_kc > 255) max_kc = 255;
    for (kc = min_kc; kc <= max_kc; kc++) {
        /* group 0 level 0 is the unshifted symbol: layout letters, KP_Home for keypad etc. */
        KeySym ks = XkbKeycodeToKeysym(X.dpy, (KeyCode)kc, 0, 0);
        int code = keysym_to_lwjgl(ks);
        if (!code) code = keysym_to_lwjgl(XkbKeycodeToKeysym(X.dpy, (KeyCode)kc, 0, 1));
        X.keycode_map[kc] = (unsigned char)code;
    }
}

/* Latin-1 / Unicode keysyms -> code point, for the XIM-less fallback path. */
static uint32_t keysym_to_ucs(KeySym ks) {
    if ((ks >= 0x20 && ks <= 0x7E) || (ks >= 0xA0 && ks <= 0xFF)) return (uint32_t)ks;
    if ((ks & 0xFF000000UL) == 0x01000000UL) return (uint32_t)(ks & 0x00FFFFFFUL);
    if (ks == XK_KP_Space) return ' ';
    if (ks >= XK_KP_0 && ks <= XK_KP_9) return (uint32_t)('0' + (ks - XK_KP_0));
    switch (ks) {
    case XK_KP_Multiply: return '*';
    case XK_KP_Add: return '+';
    case XK_KP_Separator: return ',';
    case XK_KP_Subtract: return '-';
    case XK_KP_Decimal: return '.';
    case XK_KP_Divide: return '/';
    case XK_KP_Equal: return '=';
    case XK_EuroSign: return 0x20AC;
    default: return 0;
    }
}

static void emit_utf8(const char *s, int len) {
    int i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        int n, k;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; n = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; n = 4; }
        else { i++; continue; }
        if (i + n > len) break;
        for (k = 1; k < n; k++) {
            unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0) != 0x80) break;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (k != n) { i++; continue; }
        emit_char(cp);
        i += n;
    }
}

/* ------------------------------------------------------------- mouse grab */

static void center_of_window(int *cx, int *cy) {
    *cx = X.width / 2;
    *cy = X.height / 2;
}

static void update_grab(void) {
    int want = X.grabbed && X.focused && X.mapped;
    if (want && !X.grab_active) {
        int r = XGrabPointer(X.dpy, X.win, True,
                             (unsigned int)(ButtonPressMask | ButtonReleaseMask | PointerMotionMask),
                             GrabModeAsync, GrabModeAsync, X.win, X.invisible_cursor, CurrentTime);
        if (r == GrabSuccess) {
            int cx, cy;
            XEvent junk;
            X.grab_active = 1;
            XDefineCursor(X.dpy, X.win, X.invisible_cursor);
            center_of_window(&cx, &cy);
            XWarpPointer(X.dpy, None, X.win, 0, 0, 0, 0, cx, cy);
            /* discard motion from before the grab, including the warp's own event */
            XSync(X.dpy, False);
            while (XCheckTypedWindowEvent(X.dpy, X.win, MotionNotify, &junk)) {}
            X.last_x = cx; X.last_y = cy;
            X.mouse_x = cx; X.mouse_y = cy;
            X.warp_pending = 0;
            X.dx = X.dy = 0;
        }
        /* on failure (e.g. another client holds a grab) retry on the next pump */
    } else if (!want && X.grab_active) {
        XUngrabPointer(X.dpy, CurrentTime);
        XUndefineCursor(X.dpy, X.win);
        X.grab_active = 0;
        X.warp_pending = 0;
        X.dx = X.dy = 0;
    }
    XFlush(X.dpy);
}

static void recenter_pointer(void) {
    int cx, cy;
    if (!X.grab_active) return;
    center_of_window(&cx, &cy);
    if (X.last_x != cx || X.last_y != cy) {
        XWarpPointer(X.dpy, None, X.win, 0, 0, 0, 0, cx, cy);
        X.warp_pending = 1;
    }
}

static void handle_motion(int x, int y) {
    if (!X.grab_active) {
        X.mouse_x = x;
        X.mouse_y = y;
        return;
    }
    {
        int cx, cy;
        center_of_window(&cx, &cy);
        if (X.warp_pending && x == cx && y == cy) {
            /* the event generated by our own XWarpPointer: no motion */
            X.warp_pending = 0;
        } else {
            X.dx += x - X.last_x;
            X.dy += y - X.last_y;
        }
        X.last_x = x;
        X.last_y = y;
    }
}

static void set_focus(int f) {
    Event e;
    f = f ? 1 : 0;
    if (f == X.focused) return;
    X.focused = f;
    if (X.ic) {
        if (f) XSetICFocus(X.ic);
        else XUnsetICFocus(X.ic);
    }
    if (!f) release_all_input();
    X.dx = X.dy = 0;
    update_grab();
    memset(&e, 0, sizeof e);
    e.type = EV_FOCUS;
    e.focused = f;
    push_event(&e);
}

/* -------------------------------------------------------------- selection */

static void answer_selection_request(XSelectionRequestEvent *req) {
    XSelectionEvent reply;
    Atom property = req->property != None ? req->property : req->target;   /* obsolete clients */

    memset(&reply, 0, sizeof reply);
    reply.type = SelectionNotify;
    reply.display = req->display;
    reply.requestor = req->requestor;
    reply.selection = req->selection;
    reply.target = req->target;
    reply.property = None;
    reply.time = req->time;

    if (X.sel_text && req->selection == X.clipboard) {
        if (req->target == X.targets) {
            Atom list[3];
            list[0] = X.targets;
            list[1] = X.utf8_string;
            list[2] = X.string_atom;
            XChangeProperty(X.dpy, req->requestor, property, X.atom_atom, 32, PropModeReplace,
                            (unsigned char *)list, 3);
            reply.property = property;
        } else if (req->target == X.utf8_string || req->target == X.string_atom) {
            XChangeProperty(X.dpy, req->requestor, property, req->target, 8, PropModeReplace,
                            (unsigned char *)X.sel_text, (int)strlen(X.sel_text));
            reply.property = property;
        }
    }
    XSendEvent(X.dpy, req->requestor, False, 0, (XEvent *)&reply);
}

/* ------------------------------------------------------------ event pump */

static void handle_event(XEvent *ev) {
    int filtered = XFilterEvent(ev, None);

    switch (ev->type) {
    case KeyPress: {
        int kc = (int)ev->xkey.keycode;
        int code = (kc >= 0 && kc < 256) ? X.keycode_map[kc] : 0;
        int report = 1;
        if (X.ic && kc >= 0 && kc < 256) {
            /* input methods (e.g. IBus) re-send filtered presses with the same timestamp */
            if (X.press_time_valid[kc] && X.press_time[kc] == ev->xkey.time) report = 0;
            X.press_time[kc] = ev->xkey.time;
            X.press_time_valid[kc] = 1;
        }
        if (code && report) emit_key(code, 1, X.keys[code] ? 1 : 0);   /* already down => auto-repeat */
        if (filtered) break;
        if (X.ic) {
            char buf[64];
            char *p = buf;
            KeySym ks;
            Status st;
            int n = Xutf8LookupString(X.ic, &ev->xkey, buf, (int)sizeof buf - 1, &ks, &st);
            if (st == XBufferOverflow) {
                p = xmalloc((size_t)n + 1);
                n = Xutf8LookupString(X.ic, &ev->xkey, p, n, &ks, &st);
            }
            if ((st == XLookupChars || st == XLookupBoth) && n > 0) emit_utf8(p, n);
            if (p != buf) free(p);
        } else {
            char buf[32];
            KeySym ks = NoSymbol;
            uint32_t cp;
            XLookupString(&ev->xkey, buf, (int)sizeof buf, &ks, NULL);
            cp = keysym_to_ucs(ks);
            if (cp) emit_char(cp);
        }
        break;
    }
    case KeyRelease: {
        int kc = (int)ev->xkey.keycode;
        int code = (kc >= 0 && kc < 256) ? X.keycode_map[kc] : 0;
        if (!X.detectable_repeat && XEventsQueued(X.dpy, QueuedAfterReading)) {
            /* legacy auto-repeat: a release immediately followed by a press of the same key */
            XEvent next;
            XPeekEvent(X.dpy, &next);
            if (next.type == KeyPress && next.xkey.window == ev->xkey.window &&
                next.xkey.keycode == ev->xkey.keycode && (next.xkey.time - ev->xkey.time) < 20)
                break;
        }
        if (code && X.keys[code]) emit_key(code, 0, 0);
        break;
    }
    case ButtonPress:
    case ButtonRelease: {
        int down = ev->type == ButtonPress;
        unsigned int b = ev->xbutton.button;
        if (!X.grab_active) { X.mouse_x = ev->xbutton.x; X.mouse_y = ev->xbutton.y; }
        switch (b) {
        case Button1: emit_button(MOUSE_LEFT, down); break;
        case Button2: emit_button(MOUSE_MIDDLE, down); break;
        case Button3: emit_button(MOUSE_RIGHT, down); break;
        case Button4: if (down) emit_wheel(1); break;
        case Button5: if (down) emit_wheel(-1); break;
        case 8: emit_button(3, down); break;
        case 9: emit_button(4, down); break;
        default: break;   /* 6/7 horizontal scroll ignored */
        }
        break;
    }
    case MotionNotify:
        handle_motion(ev->xmotion.x, ev->xmotion.y);
        break;
    case ConfigureNotify:
        if (ev->xconfigure.window == X.win &&
            (ev->xconfigure.width != X.width || ev->xconfigure.height != X.height)) {
            Event e;
            /* Logged because a window manager that resizes the frame without resizing this window, or that sends
             * the configure to the frame only, looks from inside the game exactly like a renderer that ignored
             * the resize - and the two need different fixes. */
            log_info("x11: window resized %dx%d -> %dx%d", X.width, X.height,
                     ev->xconfigure.width, ev->xconfigure.height);
            X.width = ev->xconfigure.width;
            X.height = ev->xconfigure.height;
            /* the driver resizes the back buffers itself - on OpenBSD only if the sandbox lets it create its
             * xshmfence files (sandbox.c, unveil_system_paths) */
            memset(&e, 0, sizeof e);
            e.type = EV_RESIZE;
            e.x = X.width; e.y = X.height;
            e.focused = X.focused;
            push_event(&e);
        }
        break;
    case MapNotify:
        if (ev->xmap.window == X.win) { X.mapped = 1; update_grab(); }
        break;
    case UnmapNotify:
        if (ev->xunmap.window == X.win) { X.mapped = 0; update_grab(); }
        break;
    case FocusIn:
        if (ev->xfocus.mode == NotifyGrab || ev->xfocus.mode == NotifyUngrab) break;
        if (ev->xfocus.detail == NotifyPointer) break;
        set_focus(1);
        break;
    case FocusOut:
        if (ev->xfocus.mode == NotifyGrab || ev->xfocus.mode == NotifyUngrab) break;
        if (ev->xfocus.detail == NotifyPointer) break;
        memset(X.press_time_valid, 0, sizeof X.press_time_valid);
        set_focus(0);
        break;
    case ClientMessage:
        if (ev->xclient.message_type == X.wm_protocols && ev->xclient.format == 32 &&
            (Atom)ev->xclient.data.l[0] == X.wm_delete_window) {
            Event e;
            memset(&e, 0, sizeof e);
            e.type = EV_CLOSE;
            push_event(&e);
        }
        break;
    case MappingNotify:
        if (ev->xmapping.request == MappingKeyboard || ev->xmapping.request == MappingModifier) {
            XRefreshKeyboardMapping(&ev->xmapping);
            build_keymap();
        }
        break;
    case SelectionRequest:
        answer_selection_request(&ev->xselectionrequest);
        break;
    case SelectionClear:
        if (ev->xselectionclear.selection == X.clipboard) {
            free(X.sel_text);
            X.sel_text = NULL;
        }
        break;
    default:
        break;
    }
}

static void pump_events(void) {
    XEvent ev;
    while (XPending(X.dpy)) {
        XNextEvent(X.dpy, &ev);
        handle_event(&ev);
    }
    update_grab();
    recenter_pointer();
    XFlush(X.dpy);
}

/* ------------------------------------------------------------------- init */

static int x_error_handler(Display *dpy, XErrorEvent *e) {
    char msg[256];
    XGetErrorText(dpy, e->error_code, msg, (int)sizeof msg);
    log_warn("platform: X error: %s (request %d.%d)", msg, e->request_code, e->minor_code);
    return 0;
}

static int has_ext(const char *list, const char *name) {
    size_t n = strlen(name);
    const char *p = list;
    if (!list) return 0;
    while ((p = strstr(p, name)) != NULL) {
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
        p += n;
    }
    return 0;
}

static void lookup_swap_interval(void) {
    const char *exts = glXQueryExtensionsString(X.dpy, X.screen);
    void (*fn)(void);
    if (has_ext(exts, "GLX_EXT_swap_control") &&
        (fn = glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalEXT")) != NULL) {
        X.swap_interval_ext = (void (*)(Display *, GLXDrawable, int))fn;
        X.swap_ext = 1;
    } else if (has_ext(exts, "GLX_MESA_swap_control") &&
               (fn = glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalMESA")) != NULL) {
        X.swap_interval_mesa = (int (*)(unsigned int))fn;
        X.swap_ext = 2;
    } else if (has_ext(exts, "GLX_SGI_swap_control") &&
               (fn = glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalSGI")) != NULL) {
        X.swap_interval_sgi = (int (*)(int))fn;
        X.swap_ext = 3;
    } else {
        log_warn("platform: no GLX swap control extension, vsync cannot be changed");
    }
}

static void init_input_method(void) {
    if (!setlocale(LC_CTYPE, "")) setlocale(LC_CTYPE, "C");
    if (!XSupportsLocale()) {
        log_warn("platform: X does not support the current locale, falling back to XLookupString");
        return;
    }
    XSetLocaleModifiers("");
    X.im = XOpenIM(X.dpy, NULL, NULL, NULL);
    if (!X.im) {
        XSetLocaleModifiers("@im=none");
        X.im = XOpenIM(X.dpy, NULL, NULL, NULL);
    }
    if (!X.im) return;
    X.ic = XCreateIC(X.im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                     XNClientWindow, X.win, XNFocusWindow, X.win, (char *)NULL);
    if (!X.ic) {
        XCloseIM(X.im);
        X.im = NULL;
        return;
    }
    {
        /* the IM may need extra events on our window */
        unsigned long im_mask = 0;
        XWindowAttributes wa;
        if (XGetICValues(X.ic, XNFilterEvents, &im_mask, (char *)NULL) == NULL &&
            XGetWindowAttributes(X.dpy, X.win, &wa))
            XSelectInput(X.dpy, X.win, wa.your_event_mask | (long)im_mask);
    }
}

int plat_init(const char *title, int width, int height) {
    static int attr_full[] = { GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
                               GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, GLX_DEPTH_SIZE, 24,
                               GLX_STENCIL_SIZE, 8, None };
    static int attr_noalpha[] = { GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
                                  GLX_BLUE_SIZE, 8, GLX_DEPTH_SIZE, 24, GLX_STENCIL_SIZE, 8, None };
    static int attr_min[] = { GLX_RGBA, GLX_DOUBLEBUFFER, GLX_DEPTH_SIZE, 16, None };
    XSetWindowAttributes swa;
    XSizeHints *hints;
    XClassHint *class_hint;
    Pixmap blank;
    XColor black;
    static char blank_bits[1] = { 0 };
    int i, repeat_supported = 0;
    Bool detectable = False;

    memset(&X, 0, sizeof X);
    if (width <= 0) width = 854;
    if (height <= 0) height = 480;
    if (!title) title = "";

    X.dpy = XOpenDisplay(NULL);
    if (!X.dpy) {
        log_warn("platform: cannot open X display");
        return 0;
    }
    XSetErrorHandler(x_error_handler);
    X.screen = DefaultScreen(X.dpy);
    X.root = RootWindow(X.dpy, X.screen);

    X.vi = glXChooseVisual(X.dpy, X.screen, attr_full);
    if (!X.vi) X.vi = glXChooseVisual(X.dpy, X.screen, attr_noalpha);
    if (!X.vi) X.vi = glXChooseVisual(X.dpy, X.screen, attr_min);
    if (!X.vi) {
        log_warn("platform: no suitable GLX visual");
        XCloseDisplay(X.dpy);
        X.dpy = NULL;
        return 0;
    }

    X.cmap = XCreateColormap(X.dpy, X.root, X.vi->visual, AllocNone);
    memset(&swa, 0, sizeof swa);
    swa.colormap = X.cmap;
    swa.border_pixel = 0;
    swa.background_pixmap = None;
    swa.event_mask = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask | StructureNotifyMask | FocusChangeMask | ExposureMask |
                     PropertyChangeMask;
    X.win = XCreateWindow(X.dpy, X.root, 0, 0, (unsigned int)width, (unsigned int)height, 0,
                          X.vi->depth, InputOutput, X.vi->visual,
                          CWColormap | CWBorderPixel | CWBackPixmap | CWEventMask, &swa);
    if (!X.win) {
        log_warn("platform: XCreateWindow failed");
        plat_shutdown();
        return 0;
    }
    X.width = width;
    X.height = height;

    X.wm_protocols = XInternAtom(X.dpy, "WM_PROTOCOLS", False);
    X.wm_delete_window = XInternAtom(X.dpy, "WM_DELETE_WINDOW", False);
    X.net_wm_state = XInternAtom(X.dpy, "_NET_WM_STATE", False);
    X.net_wm_state_fullscreen = XInternAtom(X.dpy, "_NET_WM_STATE_FULLSCREEN", False);
    X.net_wm_name = XInternAtom(X.dpy, "_NET_WM_NAME", False);
    X.utf8_string = XInternAtom(X.dpy, "UTF8_STRING", False);
    X.string_atom = XInternAtom(X.dpy, "STRING", False);
    X.atom_atom = XInternAtom(X.dpy, "ATOM", False);
    X.clipboard = XInternAtom(X.dpy, "CLIPBOARD", False);
    X.targets = XInternAtom(X.dpy, "TARGETS", False);
    X.incr = XInternAtom(X.dpy, "INCR", False);
    X.sel_property = XInternAtom(X.dpy, "SLOPCRAFT_SELECTION", False);
    XSetWMProtocols(X.dpy, X.win, &X.wm_delete_window, 1);

    hints = XAllocSizeHints();
    class_hint = XAllocClassHint();
    if (hints) {
        hints->flags = PMinSize;
        hints->min_width = 64;
        hints->min_height = 64;
    }
    if (class_hint) {
        class_hint->res_name = (char *)"slopcraft";
        class_hint->res_class = (char *)"SlopCraft";
    }
    Xutf8SetWMProperties(X.dpy, X.win, title, title, NULL, 0, hints, NULL, class_hint);
    XChangeProperty(X.dpy, X.win, X.net_wm_name, X.utf8_string, 8, PropModeReplace,
                    (const unsigned char *)title, (int)strlen(title));
    if (hints) XFree(hints);
    if (class_hint) XFree(class_hint);

    blank = XCreateBitmapFromData(X.dpy, X.win, blank_bits, 1, 1);
    memset(&black, 0, sizeof black);
    X.invisible_cursor = XCreatePixmapCursor(X.dpy, blank, blank, &black, &black, 0, 0);
    XFreePixmap(X.dpy, blank);

    X.ctx = glXCreateContext(X.dpy, X.vi, NULL, True);
    if (!X.ctx) X.ctx = glXCreateContext(X.dpy, X.vi, NULL, False);
    if (!X.ctx || !glXMakeCurrent(X.dpy, X.win, X.ctx)) {
        log_warn("platform: failed to create GLX context");
        plat_shutdown();
        return 0;
    }
    {
        int d = 0, s = 0, a = 0;
        glXGetConfig(X.dpy, X.vi, GLX_DEPTH_SIZE, &d);
        glXGetConfig(X.dpy, X.vi, GLX_STENCIL_SIZE, &s);
        glXGetConfig(X.dpy, X.vi, GLX_ALPHA_SIZE, &a);
        log_info("platform: GLX visual 0x%lx: alpha %d, depth %d, stencil %d, %s",
                 (unsigned long)X.vi->visualid, a, d, s,
                 glXIsDirect(X.dpy, X.ctx) ? "direct" : "indirect");
    }
    lookup_swap_interval();

    detectable = XkbSetDetectableAutoRepeat(X.dpy, True, &repeat_supported);
    X.detectable_repeat = (detectable && repeat_supported) ? 1 : 0;

    build_keymap();
    init_input_method();

    XMapRaised(X.dpy, X.win);
    XFlush(X.dpy);

    /* wait (bounded) for the window to be mapped so grabs and fullscreen work right away */
    for (i = 0; i < 2000 && !X.mapped; i++) {
        while (XPending(X.dpy)) {
            XEvent ev;
            XNextEvent(X.dpy, &ev);
            handle_event(&ev);
        }
        if (!X.mapped) plat_sleep_ms(1);
    }
    return 1;
}

void plat_shutdown(void) {
    if (!X.dpy) return;
    if (X.grab_active) XUngrabPointer(X.dpy, CurrentTime);
    X.grab_active = 0;
    if (X.ctx) {
        glXMakeCurrent(X.dpy, None, NULL);
        glXDestroyContext(X.dpy, X.ctx);
        X.ctx = NULL;
    }
    if (X.ic) { XDestroyIC(X.ic); X.ic = NULL; }
    if (X.im) { XCloseIM(X.im); X.im = NULL; }
    if (X.invisible_cursor) { XFreeCursor(X.dpy, X.invisible_cursor); X.invisible_cursor = 0; }
    if (X.win) { XDestroyWindow(X.dpy, X.win); X.win = 0; }
    if (X.cmap) { XFreeColormap(X.dpy, X.cmap); X.cmap = 0; }
    if (X.vi) { XFree(X.vi); X.vi = NULL; }
    XCloseDisplay(X.dpy);
    X.dpy = NULL;
    free(X.sel_text);
    X.sel_text = NULL;
    free(X.clip_buf);
    X.clip_buf = NULL;
}

int plat_poll_event(Event *ev) {
    if (X.q_count == 0 && !X.pumped && X.dpy) {
        pump_events();
        X.pumped = 1;
    }
    if (X.q_count == 0) {
        X.pumped = 0;
        return 0;
    }
    *ev = X.queue[X.q_head];
    X.q_head = (X.q_head + 1) % EVQ_SIZE;
    X.q_count--;
    return 1;
}

void plat_swap_buffers(void) {
    if (X.dpy && X.win) glXSwapBuffers(X.dpy, X.win);
}

void plat_get_size(int *w, int *h) {
    if (w) *w = X.width;
    if (h) *h = X.height;
}

/* An OpenGL entry point above 1.1 (ARB_vertex_buffer_object); glXGetProcAddressARB resolves both core and
 * extension names, so no fallback is needed here. */
void *plat_gl_proc(const char *name) {
    return (void *)glXGetProcAddressARB((const GLubyte *)name);
}

void plat_set_vsync(int on) {
    int iv = on ? 1 : 0;
    if (!X.dpy) return;
    switch (X.swap_ext) {
    case 1: X.swap_interval_ext(X.dpy, X.win, iv); break;
    case 2: X.swap_interval_mesa((unsigned int)iv); break;
    case 3: if (iv) X.swap_interval_sgi(iv); break;   /* SGI rejects 0 */
    default: break;
    }
}

/* Fullscreen, as LWJGL 2 (vanilla 1.12.2's Display) does it on X11. With a window manager that does EWMH
 * fullscreen - one listing _NET_WM_STATE_FULLSCREEN in the root window's _NET_SUPPORTED - the window asks it to,
 * which is LWJGL's WINDOWMODE_FULLSCREEN_NETWM. Without one the request would be ignored and nothing would happen:
 * OpenBSD's default session runs xenocara's fvwm (2.2.x), which predates EWMH, as does twm. There LWJGL takes its
 * legacy path, and so does this: the window is withdrawn, turned override-redirect so no window manager touches it,
 * mapped again over the whole screen and given the keyboard (no window manager will focus it); leaving undoes each
 * step and puts it back where it was. LWJGL also switches the video mode through XRandR there; this keeps the
 * screen's mode, which is what "fullscreen" means in every other front end of this client. */
static int wm_net_fullscreen(void) {
    Atom supported = XInternAtom(X.dpy, "_NET_SUPPORTED", True);
    Atom type = None;
    int format = 0, found = 0;
    unsigned long n = 0, after = 0, i;
    unsigned char *data = NULL;
    if (supported == None) return 0;
    if (XGetWindowProperty(X.dpy, X.root, supported, 0, 4096, False, XA_ATOM, &type, &format, &n, &after,
                           &data) == Success && data) {
        if (type == XA_ATOM && format == 32)
            for (i = 0; i < n && !found; i++) found = ((Atom *)(void *)data)[i] == X.net_wm_state_fullscreen;
        XFree(data);
    }
    return found;
}

/* Pump events until the window's mapped state is `want` (MapNotify / UnmapNotify), for at most a second. */
static void wait_mapped(int want) {
    int i;
    XFlush(X.dpy);
    for (i = 0; i < 1000 && X.mapped != want; i++) {
        while (XPending(X.dpy)) {
            XEvent ev;
            XNextEvent(X.dpy, &ev);
            handle_event(&ev);
        }
        if (X.mapped != want) plat_sleep_ms(1);
    }
}

static void legacy_fullscreen(int on) {
    XSetWindowAttributes swa;
    XSizeHints *hints;
    if (on) {
        XWindowAttributes wa;
        Window child;
        int x = 0, y = 0;
        memset(&wa, 0, sizeof wa);
        XGetWindowAttributes(X.dpy, X.win, &wa);
        XTranslateCoordinates(X.dpy, X.win, X.root, 0, 0, &x, &y, &child);
        X.saved_x = x; X.saved_y = y;
        X.saved_w = wa.width > 0 ? wa.width : X.width;
        X.saved_h = wa.height > 0 ? wa.height : X.height;
    } else if (X.kbd_grabbed) {
        XUngrabKeyboard(X.dpy, CurrentTime);
        X.kbd_grabbed = 0;
    }
    XUnmapWindow(X.dpy, X.win);
    wait_mapped(0);
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = on ? True : False;
    XChangeWindowAttributes(X.dpy, X.win, CWOverrideRedirect, &swa);
    if (on) {
        XMoveResizeWindow(X.dpy, X.win, 0, 0, (unsigned int)DisplayWidth(X.dpy, X.screen),
                          (unsigned int)DisplayHeight(X.dpy, X.screen));
    } else {
        /* back where it was: USPosition/USSize make the window manager honour the place when it manages it again */
        hints = XAllocSizeHints();
        if (hints) {
            hints->flags = PMinSize | USPosition | USSize;
            hints->min_width = 64;
            hints->min_height = 64;
            hints->x = X.saved_x; hints->y = X.saved_y;
            hints->width = X.saved_w; hints->height = X.saved_h;
            XSetWMNormalHints(X.dpy, X.win, hints);
            XFree(hints);
        }
        XMoveResizeWindow(X.dpy, X.win, X.saved_x, X.saved_y, (unsigned int)X.saved_w, (unsigned int)X.saved_h);
    }
    XMapRaised(X.dpy, X.win);
    wait_mapped(1);
    if (on) {
        XSetInputFocus(X.dpy, X.win, RevertToParent, CurrentTime);
        X.kbd_grabbed = XGrabKeyboard(X.dpy, X.win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
    }
    XFlush(X.dpy);
}

void plat_set_fullscreen(int on) {
    XEvent ev;
    on = on ? 1 : 0;
    if (!X.dpy || on == X.fullscreen) return;
    if (on ? !wm_net_fullscreen() : X.fs_legacy) {
        log_info("x11: %s fullscreen without the window manager (it does not offer _NET_WM_STATE_FULLSCREEN)",
                 on ? "entering" : "leaving");
        legacy_fullscreen(on);
        X.fs_legacy = on;
        X.fullscreen = on;
        return;
    }
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.serial = 0;
    ev.xclient.send_event = True;
    ev.xclient.display = X.dpy;
    ev.xclient.window = X.win;
    ev.xclient.message_type = X.net_wm_state;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = on ? 1 : 0;   /* _NET_WM_STATE_ADD / _REMOVE */
    ev.xclient.data.l[1] = (long)X.net_wm_state_fullscreen;
    ev.xclient.data.l[2] = 0;
    ev.xclient.data.l[3] = 1;            /* source: normal application */
    XSendEvent(X.dpy, X.root, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(X.dpy);
    X.fullscreen = on;
}

/* Injected input belongs to the headless build (platform_headless.c). Here there is a real keyboard and a real
 * pointer to read, and mixing synthetic events into their state would only make the two disagree. */
void plat_inject_event(const Event *e) { (void)e; }
void plat_inject_mouse(int x, int y, int dx, int dy) { (void)x; (void)y; (void)dx; (void)dy; }

int plat_key_down(int key) {
    return (key > 0 && key < KEY_COUNT) ? X.keys[key] : 0;
}

int plat_mouse_down(int button) {
    return (button >= 0 && button < MOUSE_BUTTONS) ? X.buttons[button] : 0;
}

void plat_get_mouse(int *x, int *y) {
    if (x) *x = X.mouse_x;
    if (y) *y = X.mouse_y;
}

void plat_set_mouse(int x, int y) {   /* [fgmisc] Mouse.setCursorPosition (platform.h) */
    X.mouse_x = x;
    X.mouse_y = y;
    if (!X.dpy || X.grabbed || !X.mapped) return;
    XWarpPointer(X.dpy, None, X.win, 0, 0, 0, 0, x, y);
    XFlush(X.dpy);
}

void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (!X.dpy || grab == X.grabbed) return;
    X.grabbed = grab;
    X.dx = X.dy = 0;
    update_grab();
    if (!grab) {
        Window r, c;
        int rx, ry, wx, wy;
        unsigned int mask;
        if (XQueryPointer(X.dpy, X.win, &r, &c, &rx, &ry, &wx, &wy, &mask)) {
            X.mouse_x = wx;
            X.mouse_y = wy;
        }
    }
}

void plat_mouse_delta(int *dx, int *dy) {
    if (X.grab_active) {
        if (dx) *dx = (int)X.dx;
        if (dy) *dy = (int)X.dy;
    } else {
        if (dx) *dx = 0;
        if (dy) *dy = 0;
    }
    X.dx = X.dy = 0;
}

double plat_time(void) {
    static struct timespec start;
    static int have_start;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!have_start) { start = now; have_start = 1; }
    return (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) * 1e-9;
}

void plat_sleep_ms(int ms) {
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

/* -------------------------------------------------------------- a GL thread of its own (platform.h) */

/* Xlib is used from one thread per connection, so the thread gets a connection of its own (the game's X.dpy is
 * never touched from it, and XInitThreads, which would have to come before the first Xlib call, is not needed),
 * and a GLX context of the window's own visual on that connection, made current on the game's window: a window is
 * the server's, whichever connection draws into it. */
struct PlatGLThread {
    pthread_t thread;
    pthread_mutex_t lock;
    Display *dpy;
    GLXContext ctx;
    Window win;
    void (*fn)(PlatGLThread *t, void *arg);
    void *arg;
};

static void *gl_thread_main(void *p) {
    PlatGLThread *t = (PlatGLThread *)p;
    if (glXMakeCurrent(t->dpy, t->win, t->ctx)) {
        t->fn(t, t->arg);
        glXMakeCurrent(t->dpy, None, NULL);    /* flushes what it drew */
    } else {
        log_warn("platform: the GL thread could not make its context current");
    }
    return NULL;
}

PlatGLThread *plat_gl_thread_start(void (*fn)(PlatGLThread *t, void *arg), void *arg) {
    if (!X.dpy || !X.win || !X.vi || !fn) return NULL;
    Display *dpy = XOpenDisplay(DisplayString(X.dpy));
    if (!dpy) {
        log_warn("platform: no second connection to the display for the GL thread");
        return NULL;
    }
    XVisualInfo tmpl, *vi;
    int n = 0;
    memset(&tmpl, 0, sizeof tmpl);
    tmpl.visualid = X.vi->visualid;
    tmpl.screen = X.screen;
    vi = XGetVisualInfo(dpy, VisualIDMask | VisualScreenMask, &tmpl, &n);
    GLXContext ctx = vi ? glXCreateContext(dpy, vi, NULL, True) : NULL;
    if (vi && !ctx) ctx = glXCreateContext(dpy, vi, NULL, False);
    if (vi) XFree(vi);
    if (!ctx) {
        log_warn("platform: no second GLX context for the window");
        XCloseDisplay(dpy);
        return NULL;
    }
    PlatGLThread *t = (PlatGLThread *)xcalloc(1, sizeof *t);
    t->dpy = dpy;
    t->ctx = ctx;
    t->win = X.win;
    t->fn = fn;
    t->arg = arg;
    pthread_mutex_init(&t->lock, NULL);
    if (pthread_create(&t->thread, NULL, gl_thread_main, t) != 0) {
        pthread_mutex_destroy(&t->lock);
        glXDestroyContext(dpy, ctx);
        XCloseDisplay(dpy);
        free(t);
        return NULL;
    }
    return t;
}

void plat_gl_thread_size(PlatGLThread *t, int *w, int *h) {
    Window root;
    int x, y;
    unsigned int ww = 0, hh = 0, border, depth;
    if (t && XGetGeometry(t->dpy, t->win, &root, &x, &y, &ww, &hh, &border, &depth)) {
        *w = (int)ww;
        *h = (int)hh;
    } else {
        *w = X.width;
        *h = X.height;
    }
}

void plat_gl_thread_swap(PlatGLThread *t) { if (t) glXSwapBuffers(t->dpy, t->win); }
void plat_gl_thread_lock(PlatGLThread *t) { if (t) pthread_mutex_lock(&t->lock); }
void plat_gl_thread_unlock(PlatGLThread *t) { if (t) pthread_mutex_unlock(&t->lock); }

void plat_gl_thread_join(PlatGLThread *t) {
    if (!t) return;
    pthread_join(t->thread, NULL);
    glXDestroyContext(t->dpy, t->ctx);
    XCloseDisplay(t->dpy);
    pthread_mutex_destroy(&t->lock);
    free(t);
}

/* -------------------------------------------------------------- clipboard */

static const char *set_clip_buf(const char *s, size_t n) {
    free(X.clip_buf);
    X.clip_buf = xmalloc(n + 1);
    memcpy(X.clip_buf, s, n);
    X.clip_buf[n] = 0;
    return X.clip_buf;
}

/* Requests CLIPBOARD as `target`; returns 1 and fills clip_buf on success. */
static int request_selection(Atom target) {
    XEvent ev;
    int i, got = 0;
    XDeleteProperty(X.dpy, X.win, X.sel_property);
    XConvertSelection(X.dpy, X.clipboard, target, X.sel_property, X.win, CurrentTime);
    XFlush(X.dpy);
    for (i = 0; i < 1000; i++) {   /* ~1 second timeout */
        if (XCheckTypedWindowEvent(X.dpy, X.win, SelectionNotify, &ev)) { got = 1; break; }
        plat_sleep_ms(1);
    }
    if (!got || ev.xselection.property == None) return 0;
    {
        Atom type;
        int format;
        unsigned long nitems, after;
        unsigned char *data = NULL;
        int ok = 0;
        if (XGetWindowProperty(X.dpy, X.win, X.sel_property, 0, LONG_MAX / 4, True, AnyPropertyType,
                               &type, &format, &nitems, &after, &data) == Success && data) {
            if (type == X.incr) {
                log_warn("platform: clipboard content too large (INCR transfer not supported)");
            } else if (format == 8 && type == X.string_atom) {
                /* ISO-8859-1 -> UTF-8 */
                char *out = xmalloc(nitems * 2 + 1);
                size_t j = 0;
                unsigned long k;
                for (k = 0; k < nitems; k++) {
                    unsigned char c = data[k];
                    if (c < 0x80) out[j++] = (char)c;
                    else { out[j++] = (char)(0xC0 | (c >> 6)); out[j++] = (char)(0x80 | (c & 0x3F)); }
                }
                set_clip_buf(out, j);
                free(out);
                ok = 1;
            } else if (format == 8) {
                set_clip_buf((const char *)data, (size_t)nitems);
                ok = 1;
            }
            XFree(data);
        }
        return ok;
    }
}

const char *plat_clipboard_get(void) {
    Window owner;
    if (!X.dpy) return "";
    owner = XGetSelectionOwner(X.dpy, X.clipboard);
    if (owner == None) return set_clip_buf("", 0);
    if (owner == X.win) {
        const char *s = X.sel_text ? X.sel_text : "";
        return set_clip_buf(s, strlen(s));
    }
    if (request_selection(X.utf8_string)) return X.clip_buf;
    if (request_selection(X.string_atom)) return X.clip_buf;
    return set_clip_buf("", 0);
}

void plat_clipboard_set(const char *utf8) {
    size_t n;
    if (!X.dpy) return;
    if (!utf8) utf8 = "";
    n = strlen(utf8);
    free(X.sel_text);
    X.sel_text = xmalloc(n + 1);
    memcpy(X.sel_text, utf8, n + 1);
    XSetSelectionOwner(X.dpy, X.clipboard, X.win, CurrentTime);
    if (XGetSelectionOwner(X.dpy, X.clipboard) != X.win) {
        log_warn("platform: failed to take ownership of CLIPBOARD");
        free(X.sel_text);
        X.sel_text = NULL;
    }
    XFlush(X.dpy);
}

/* OpenGlHelper.openFile / GuiScreen.openWebLink: xdg-open in a detached grandchild (the double fork leaves no zombie),
 * firefox when xdg-open is not installed. The child only execs; nothing of the game runs in it. */
int plat_open_url(const char *target) {
    pid_t pid, st;
    int status = 0;
    if (!target || !*target) return 0;
    pid = fork();
    if (pid < 0) { log_warn("platform: fork failed, cannot open %s", target); return 0; }
    if (pid == 0) {
        pid_t g = fork();
        if (g == 0) {
            setsid();
            execlp("xdg-open", "xdg-open", target, (char *)NULL);
            execlp("firefox", "firefox", target, (char *)NULL);
            _exit(127);
        }
        _exit(g < 0 ? 1 : 0);
    }
    do st = waitpid(pid, &status, 0); while (st < 0 && errno == EINTR);
    return st == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* --no-show (platform.h). Not implemented here: an unmapped X window is not a valid GLX drawable to render
 * into, so the off-screen equivalent is a GLXPbuffer, which this backend does not create. Under X11 the same
 * job is done by "make tty", which renders through Mesa EGL into a pbuffer and takes no screen at all. */
void plat_set_no_show(int on) {
    if (on) log_warn("platform: --no-show is not implemented on X11; use the tty build for an off-screen run");
}
