/* platform_input.h - the part of platform.h every backend implements the same way: the event queue that
 * plat_poll_event drains, the key and button state plat_key_down and plat_mouse_down report, the pointer, and the
 * emitters that keep the three in step - plus the monotonic clock behind plat_time. platform_win32.c,
 * platform_x11.c, platform_headless.c, platform_tty.c and platform_drm.c each embed one PlatInput and call these
 * instead of carrying their own copies. Header-only (static inline), like sc_thread.h, so no link list changes.
 *
 * What still differs between the backends is a parameter, not an accident of which copy was edited last:
 *   q_cap, q_full  how many events wait and what happens to one that finds the queue full - the windowed backends
 *                  drop the OLDEST (1024: a stalled frame must not lose the key-up that ends a held key), the
 *                  terminal and DRM ones drop the NEW event (512), the headless one drops the new event and says
 *                  so in the log (256: injected input that overflows is a script bug worth hearing about);
 *   key_pointer    whether key events carry the pointer position too (Win32 and X11 put it on every event; the
 *                  others only on the pointer's own).
 * Each backend still builds the events that are its own business (EV_FOCUS, EV_RESIZE, EV_CLOSE, DRM's characters)
 * and pushes them with plat_input_push. */
#ifndef SC_PLATFORM_INPUT_H
#define SC_PLATFORM_INPUT_H

#include "platform.h"
#include "sc_thread.h"  /* sc_mono_time */
#include "util.h"       /* log_warn */

#include <string.h>

enum { PLAT_EVQ_MAX = 1024 };

/* what plat_input_push does with an event when q_cap events are already waiting */
typedef enum {
    PLAT_EVQ_DROP_OLDEST,       /* make room by dropping the oldest waiting event */
    PLAT_EVQ_DROP_NEW,          /* drop the new event */
    PLAT_EVQ_DROP_NEW_WARN      /* drop the new event and log a warning */
} PlatEvqFull;

typedef struct {
    Event queue[PLAT_EVQ_MAX];
    int q_head, q_count;
    int q_cap;                              /* at most PLAT_EVQ_MAX */
    PlatEvqFull q_full;
    int key_pointer;                        /* key events carry mouse_x / mouse_y */
    unsigned char keys[KEY_COUNT];          /* what the game has been told is down */
    unsigned char buttons[MOUSE_BUTTONS];
    int mouse_x, mouse_y;                   /* window coordinates, top-left origin */
    int focused;                            /* stamped on every event the emitters make */
} PlatInput;

/* Empties the queue and the state and sets the backend's parameters; focused starts at 0. */
static inline void plat_input_init(PlatInput *in, int cap, PlatEvqFull full, int key_pointer) {
    memset(in, 0, sizeof *in);
    in->q_cap = cap > 0 && cap <= PLAT_EVQ_MAX ? cap : PLAT_EVQ_MAX;
    in->q_full = full;
    in->key_pointer = key_pointer;
}

static inline void plat_input_push(PlatInput *in, const Event *e) {
    if (in->q_count >= in->q_cap) {
        if (in->q_full != PLAT_EVQ_DROP_OLDEST || in->q_count == 0) {
            if (in->q_full == PLAT_EVQ_DROP_NEW_WARN) log_warn("platform: event queue full, dropping an event");
            return;
        }
        in->q_head = (in->q_head + 1) % in->q_cap;
        in->q_count--;
    }
    in->queue[(in->q_head + in->q_count) % in->q_cap] = *e;
    in->q_count++;
}

/* plat_poll_event's dequeue: 0 when nothing is waiting */
static inline int plat_input_pop(PlatInput *in, Event *ev) {
    if (in->q_count == 0) return 0;
    *ev = in->queue[in->q_head];
    in->q_head = (in->q_head + 1) % in->q_cap;
    in->q_count--;
    return 1;
}

static inline int plat_input_key_down(const PlatInput *in, int key) {
    return (key > 0 && key < KEY_COUNT) ? in->keys[key] : 0;
}

static inline int plat_input_button_down(const PlatInput *in, int button) {
    return (button >= 0 && button < MOUSE_BUTTONS) ? in->buttons[button] : 0;
}

/* A key went down (repeat: an auto-repeat of a key already down) or up; out-of-range codes are ignored. */
static inline void plat_input_key(PlatInput *in, int key, int down, int repeat) {
    Event e;
    if (key <= 0 || key >= KEY_COUNT) return;
    in->keys[key] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = key;
    e.repeat = down ? repeat : 0;
    if (in->key_pointer) { e.x = in->mouse_x; e.y = in->mouse_y; }
    e.focused = in->focused;
    plat_input_push(in, &e);
}

/* A mouse button (MOUSE_*) went down or up, at the pointer's position. */
static inline void plat_input_button(PlatInput *in, int button, int down) {
    Event e;
    if (button < 0 || button >= MOUSE_BUTTONS) return;
    in->buttons[button] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    e.x = in->mouse_x;
    e.y = in->mouse_y;
    e.focused = in->focused;
    plat_input_push(in, &e);
}

/* The wheel turned by `notches` (+ away from the user), at the pointer's position. */
static inline void plat_input_wheel(PlatInput *in, int notches) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_MOUSE_WHEEL;
    e.wheel = notches;
    e.x = in->mouse_x;
    e.y = in->mouse_y;
    e.focused = in->focused;
    plat_input_push(in, &e);
}

/* A typed character. Which code points count as text is the caller's decision: each OS reports control
 * characters differently. */
static inline void plat_input_char(PlatInput *in, uint32_t cp) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_CHAR;
    e.chr = cp;
    e.focused = in->focused;
    plat_input_push(in, &e);
}

/* Everything held is let go - keys first, then buttons - as when the window loses the focus, so that nothing stays
 * down for an input the game will not hear the end of. */
static inline void plat_input_release_all(PlatInput *in) {
    for (int i = 1; i < KEY_COUNT; i++)
        if (in->keys[i]) plat_input_key(in, i, 0, 0);
    for (int i = 0; i < MOUSE_BUTTONS; i++)
        if (in->buttons[i]) plat_input_button(in, i, 0);
}

/* plat_inject_event's common part (the backends that take injected input: headless, terminal, DRM): key and button
 * events go through the emitters, so the state follows them. 0 for any other event, which the caller handles. */
static inline int plat_input_inject(PlatInput *in, const Event *e) {
    switch (e->type) {
    case EV_KEY_DOWN: plat_input_key(in, e->key, 1, e->repeat); return 1;
    case EV_KEY_UP: plat_input_key(in, e->key, 0, 0); return 1;
    case EV_MOUSE_DOWN: plat_input_button(in, e->key, 1); return 1;
    case EV_MOUSE_UP: plat_input_button(in, e->key, 0); return 1;
    default: return 0;
    }
}

/* plat_time: seconds on the monotonic clock since the first call */
static inline double plat_mono_seconds(void) {
    static double t0 = -1.0;
    double t = sc_mono_time();
    if (t0 < 0.0) t0 = t;
    return t - t0;
}

#endif
