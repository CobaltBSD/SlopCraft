/* drm_input_wscons.c - the OpenBSD half of src/drm_input.h: the keyboard and the mouse through wscons, and the
 * console taken from the display emulation with the wsdisplay ioctls.  Compiles to nothing anywhere else.
 *
 * This is not the Linux file with the names changed.  wscons is a different design from evdev, and the two files
 * differ in every part that matters:
 *
 *   evdev                                    wscons
 *   one node per physical device, found by   one multiplexer node for all keyboards (/dev/wskbd) and one for all
 *   enumerating /dev/input/event* and        pointing devices (/dev/wsmouse); no enumeration, no capability
 *   asking each what it can do               bitmaps, nothing to classify
 *   struct input_event {type,code,value},    struct wscons_event {type,value,time}: one field, the type says what
 *   packets terminated by SYN_REPORT         it means; motion arrives as separate DELTA_X and DELTA_Y events
 *   EVIOCGRAB to stop the events also        opening /dev/wskbd is itself exclusive: the kernel stops translating
 *   reaching the console                     keystrokes into characters for the console while it is open
 *   KDSETMODE / KDSKBMODE / VT_SETMODE       WSDISPLAYIO_SMODE, plus the USL VT ioctls wscons also provides
 *   relative Y grows downwards               relative Y grows UPWARDS, and must be negated
 *   buttons 0=left 1=right 2=middle          buttons 0=left 1=MIDDLE 2=RIGHT
 *
 * Key codes.  Opening /dev/wskbd puts it in event mode, and each event's value is the wscons keycode.  For
 * pckbd(4) those codes are the AT scan code set 1 numbers with 0x80 added for what the keyboard sends with an E0
 * prefix (pckbd_decode ORs its "extended" flag, 0x80, into the code), and ukbd(4) translates USB HID usages into
 * the same numbering so that one keymap serves both.  That is precisely DirectInput's DIK_* numbering, which is
 * LWJGL 2's, which is what platform.h uses and what options.txt stores - so the mapping is the identity, with
 * nothing to look up at all.  The keycode is validated against KEY_COUNT and otherwise passed straight through.
 * A machine whose keyboard driver is neither pckbd nor ukbd (a sun or hppa console keyboard) uses a different
 * code space and would need its own table; there is none, which is stated in the manual rather than guessed at.
 *
 * WSKBDIO_SETMODE / WSKBD_RAW is deliberately not used.  It exists to hand up the untranslated scan codes from
 * the keyboard controller, which is a layer below what is wanted here, is only implemented for PC keyboards, and
 * would replace an identity mapping with a scan-code decoder this file would then have to carry.  The encoding
 * (WSKBDIO_GETENCODING) is read once and logged, because the character translation in platform_drm.c is a US
 * layout and a user on a different keymap deserves to be told so rather than to wonder.
 *
 * WSMOUSEIO_SETVERSION is mandatory before reading /dev/wsmouse: without it the kernel speaks the old protocol
 * for compatibility and the SYNC events that mark the end of a motion packet never arrive.
 *
 * The console.  wscons provides the same USL virtual-terminal ioctls as Linux (VT_GETSTATE, VT_SETMODE with
 * VT_PROCESS, VT_RELDISP, VT_ACTIVATE) in <dev/wscons/wsdisplay_usl_io.h>, so the switching protocol is the one
 * platform_drm.c already implements, and only the "stop drawing text on this screen" call differs: WSDISPLAYIO_
 * SMODE with WSDISPLAYIO_MODE_MAPPED instead of KDSETMODE.  It is put back to WSDISPLAYIO_MODE_EMUL on the way
 * out, from the fatal signal handler as well; and if even that does not run, the kernel restores the emulation
 * itself when the last descriptor is closed, which _exit does.
 */

#ifdef __OpenBSD__

#include "drm_input.h"
#include "platform.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/ioctl.h>
#include <dev/wscons/wsconsio.h>
#include <dev/wscons/wsdisplay_usl_io.h>

static struct {
    DrmInputSink sink;
    int kbd_fd, mouse_fd;
    int acc_dx, acc_dy;
    int opened;
} W;

/* The console.  Plain statics: the fatal signal handler reads them. */
static int C_fd = -1;
static int C_have;
static u_int C_old_mode = WSDISPLAYIO_MODE_EMUL;
static struct vt_mode C_old_vtmode;
static int C_old_vtmode_ok;
static int C_vt;

/* ------------------------------------------------------------------ opening */

static int open_kbd(const char *path) {
    static const char *cands[] = { "/dev/wskbd", "/dev/wskbd0", NULL };
    kbd_t enc;
    int fd = -1;

    if (path) {
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { log_warn("platform: %s: %s", path, strerror(errno)); return -1; }
    } else {
        for (int i = 0; cands[i]; i++) {
            fd = open(cands[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0) { path = cands[i]; break; }
            if (errno == EACCES)
                log_warn("platform: %s: permission denied - the wscons devices belong to root, so the DRM front "
                         "end is normally started as root or from a setuid wrapper", cands[i]);
        }
        if (fd < 0) return -1;
    }
    /* Not fatal: it is only for the log line about the layout. */
    if (ioctl(fd, WSKBDIO_GETENCODING, &enc) == 0) {
        unsigned base = (unsigned)enc & 0x000000ffu;
        log_info("platform: input: %s - wscons keyboard, encoding %u%s", path, base,
                 base == KB_US ? " (us; the character table is a US layout, so this matches)"
                               : " (NOT us: letters and digits are right, punctuation and dead keys are not - "
                                 "the DRM front end translates characters with a US table)");
    } else {
        log_info("platform: input: %s - wscons keyboard", path);
    }
    return fd;
}

static int open_mouse(const char *path) {
    static const char *cands[] = { "/dev/wsmouse", "/dev/wsmouse0", NULL };
    int fd = -1, version = WSMOUSE_EVENT_VERSION;

    if (path) {
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { log_warn("platform: %s: %s", path, strerror(errno)); return -1; }
    } else {
        for (int i = 0; cands[i]; i++) {
            fd = open(cands[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0) { path = cands[i]; break; }
        }
        if (fd < 0) return -1;
    }
    /* Without this the kernel keeps speaking the pre-2017 protocol: no SYNC events, and touchpads report
     * absolute coordinates the old way.  A failure here is worth a warning but not worth refusing the mouse. */
    if (ioctl(fd, WSMOUSEIO_SETVERSION, &version) < 0)
        log_warn("platform: %s: WSMOUSEIO_SETVERSION failed (%s); motion may be coarse", path, strerror(errno));
    log_info("platform: input: %s - wscons mouse, protocol version %d", path, version);
    return fd;
}

const char *drmin_name(void) { return "wscons"; }

int drmin_open(const DrmInputSink *sink, const char *kbd_path, const char *mouse_path) {
    if (!sink) return 0;
    memset(&W, 0, sizeof W);
    W.sink = *sink;
    W.kbd_fd = W.mouse_fd = -1;
    W.opened = 1;

    W.kbd_fd = open_kbd(kbd_path);
    W.mouse_fd = open_mouse(mouse_path);

    if (W.kbd_fd < 0 && W.mouse_fd < 0) {
        log_warn("platform: neither /dev/wskbd nor /dev/wsmouse could be opened - the game will run with no "
                 "keyboard and no mouse.  They are owned by root:wheel and mode 600 by default.");
        return 0;
    }
    if (W.kbd_fd < 0) log_warn("platform: no wscons keyboard; the mouse still works");
    if (W.mouse_fd < 0) log_warn("platform: no wscons mouse; the keyboard still works");
    return 1;
}

void drmin_close(void) {
    /* Closing /dev/wskbd is what gives the console its keystrokes back; there is no mode to restore. */
    if (W.kbd_fd >= 0) close(W.kbd_fd);
    if (W.mouse_fd >= 0) close(W.mouse_fd);
    W.kbd_fd = W.mouse_fd = -1;
    W.opened = 0;
}

/* ------------------------------------------------------------------ reading */

static void flush_motion(void) {
    if ((W.acc_dx || W.acc_dy) && W.sink.motion) W.sink.motion(W.sink.ctx, W.acc_dx, W.acc_dy);
    W.acc_dx = W.acc_dy = 0;
}

static void handle_key(const struct wscons_event *e) {
    int down = e->type == WSCONS_EVENT_KEY_DOWN;
    int key = e->value;
    if (e->type == WSCONS_EVENT_ALL_KEYS_UP) {
        /* Sent when the keyboard is taken away (a VT switch).  Everything goes up, or the player keeps walking
         * into a wall after switching back. */
        if (W.sink.key) for (int k = 1; k < KEY_COUNT; k++) W.sink.key(W.sink.ctx, k, 0);
        return;
    }
    if (e->type != WSCONS_EVENT_KEY_DOWN && e->type != WSCONS_EVENT_KEY_UP) return;
    if (key > 0 && key < KEY_COUNT && W.sink.key) W.sink.key(W.sink.ctx, key, down);
}

/* wscons button numbers are 0 left, 1 middle, 2 right - not the order platform.h uses. */
static int wscons_to_button(int n) {
    switch (n) {
    case 0: return MOUSE_LEFT;
    case 1: return MOUSE_MIDDLE;
    case 2: return MOUSE_RIGHT;
    default: return n < MOUSE_BUTTONS ? n : -1;
    }
}

static void handle_mouse(const struct wscons_event *e) {
    switch (e->type) {
    case WSCONS_EVENT_MOUSE_DOWN:
    case WSCONS_EVENT_MOUSE_UP: {
        int b = wscons_to_button(e->value);
        if (b >= 0 && b < MOUSE_BUTTONS && W.sink.button)
            W.sink.button(W.sink.ctx, b, e->type == WSCONS_EVENT_MOUSE_DOWN);
        break;
    }
    case WSCONS_EVENT_MOUSE_DELTA_X:
        W.acc_dx += e->value;
        break;
    case WSCONS_EVENT_MOUSE_DELTA_Y:
        W.acc_dy -= e->value;      /* wscons Y grows upwards; the client wants downwards */
        break;
    case WSCONS_EVENT_MOUSE_DELTA_Z:
        /* Negative Z is a notch away from the user, which is the direction plat wheel calls positive. */
        if (W.sink.wheel) W.sink.wheel(W.sink.ctx, -e->value);
        break;
    case WSCONS_EVENT_SYNC:
        flush_motion();
        break;
    default:
        /* The ABSOLUTE_* events come from touchscreens and from touchpads in absolute mode.  There is no cursor
         * on a DRM console to warp, and the client only ever asks for relative motion, so they are ignored. */
        break;
    }
}

static void drain(int fd, void (*fn)(const struct wscons_event *)) {
    struct wscons_event buf[64];
    if (fd < 0) return;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        for (size_t i = 0; i < (size_t)n / sizeof buf[0]; i++) fn(&buf[i]);
        if ((size_t)n < sizeof buf) break;
    }
}

void drmin_poll(void) {
    if (!W.opened) return;
    drain(W.kbd_fd, handle_key);
    drain(W.mouse_fd, handle_mouse);
    flush_motion();      /* a device that sends no SYNC still gets its motion through */
}

/* ------------------------------------------------------------------ the console */

int drmin_console_enter(int relsig, int acqsig) {
    struct vt_stat st;
    struct vt_mode vm;
    u_int mapped = WSDISPLAYIO_MODE_MAPPED;

    C_fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (C_fd < 0) C_fd = open("/dev/ttyC0", O_RDWR | O_CLOEXEC);
    if (C_fd < 0) {
        log_warn("platform: no wsdisplay terminal (%s): not taking the console, and VT switching is off",
                 strerror(errno));
        return 0;
    }
    memset(&st, 0, sizeof st);
    if (ioctl(C_fd, VT_GETSTATE, &st) < 0) {
        log_info("platform: this terminal is not a wsdisplay screen (%s): the console is left alone and VT "
                 "switching is not offered", strerror(errno));
        close(C_fd);
        C_fd = -1;
        return 0;
    }
    C_vt = st.v_active;

    if (ioctl(C_fd, WSDISPLAYIO_GMODE, &C_old_mode) < 0) C_old_mode = WSDISPLAYIO_MODE_EMUL;
    memset(&C_old_vtmode, 0, sizeof C_old_vtmode);
    C_old_vtmode_ok = ioctl(C_fd, VT_GETMODE, &C_old_vtmode) == 0;

    /* WSDISPLAYIO_MODE_MAPPED tells the wsdisplay emulation to stop drawing: it is the call X makes.  There is
     * no keyboard call to match it - holding /dev/wskbd open is already enough. */
    if (ioctl(C_fd, WSDISPLAYIO_SMODE, &mapped) < 0)
        log_warn("platform: WSDISPLAYIO_SMODE failed (%s): the text console may draw over the picture",
                 strerror(errno));

    memset(&vm, 0, sizeof vm);
    vm.mode = VT_PROCESS;
    vm.waitv = 0;
    vm.relsig = (short)relsig;
    vm.acqsig = (short)acqsig;
    if (ioctl(C_fd, VT_SETMODE, &vm) < 0) {
        log_warn("platform: VT_SETMODE failed (%s): switching away from the game will not be safe, so it is "
                 "left to the kernel", strerror(errno));
        C_have = 1;
        return 1;
    }
    C_have = 1;
    log_info("platform: console: wsdisplay screen %d - mapped mode, VT switches signalled", C_vt);
    return 1;
}

void drmin_console_ack_release(void) {
    if (C_fd >= 0) ioctl(C_fd, VT_RELDISP, 1);
}

void drmin_console_ack_acquire(void) {
    if (C_fd >= 0) ioctl(C_fd, VT_RELDISP, VT_ACKACQ);
}

void drmin_console_switch(int vt) {
    if (C_fd < 0 || vt < 1 || vt > 63) return;
    if (ioctl(C_fd, VT_ACTIVATE, vt) < 0)
        log_warn("platform: VT_ACTIVATE %d failed: %s", vt, strerror(errno));
}

void drmin_emergency_restore(void) {
    /* ioctl(2) only.  Reached from SIGSEGV. */
    if (C_fd >= 0) {
        struct vt_mode vm;
        u_int emul = WSDISPLAYIO_MODE_EMUL;
        memset(&vm, 0, sizeof vm);
        vm.mode = VT_AUTO;
        ioctl(C_fd, VT_SETMODE, &vm);
        ioctl(C_fd, WSDISPLAYIO_SMODE, &emul);
    }
}

void drmin_console_leave(void) {
    if (C_fd < 0) return;
    if (C_have) {
        if (C_old_vtmode_ok) ioctl(C_fd, VT_SETMODE, &C_old_vtmode);
        else { struct vt_mode vm; memset(&vm, 0, sizeof vm); vm.mode = VT_AUTO; ioctl(C_fd, VT_SETMODE, &vm); }
        ioctl(C_fd, WSDISPLAYIO_SMODE, &C_old_mode);
    }
    close(C_fd);
    C_fd = -1;
    C_have = 0;
}

#else

/* Not OpenBSD: an empty translation unit is not C, so here is one declaration to make it one. */
typedef int sc_drm_input_wscons_unused;

#endif /* __OpenBSD__ */
