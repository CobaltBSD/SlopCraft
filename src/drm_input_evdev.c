/* drm_input_evdev.c - the Linux half of src/drm_input.h: the keyboard and the mouse straight off
 * /dev/input/event*, and the console taken from the kernel with the VT ioctls.  Compiles to nothing anywhere
 * else, so it can sit on the link line of every DRM build.
 *
 * Why evdev and not libinput.  libinput is the right answer for a desktop compositor: it does pointer
 * acceleration, tap-to-click, natural scrolling, palm rejection, per-device configuration from a udev database,
 * and hotplug through libudev.  Of that list this client wants exactly none.  It asks the platform layer for
 * plat_mouse_delta - raw relative motion, which it scales by the player's own sensitivity setting, and which
 * acceleration would actively ruin - and for key down / key up by scancode.  That is two read(2) loops.  Against
 * that, libinput costs a dependency on libinput and libudev, a seat name to pass, and a device it will not open
 * without logind or root anyway; and this project vendors nothing and links four libraries in total.  So: evdev
 * directly.  What is given up is hotplug (a keyboard plugged in after start-up is not noticed, see below), the
 * udev quirks database, and touchpad gestures, which a Minecraft client does not use.
 *
 * Which devices.  /dev/input/event* is enumerated once at start-up and each node is asked what it can do with
 * EVIOCGBIT: a node that reports the letter keys is taken as a keyboard, a node that reports relative X and Y
 * plus a left button is taken as a mouse, and a node can be both (gaming mice with macro keys usually are).
 * Everything that matches is opened and read - a laptop typically has three or four keyboard nodes (the built-in
 * one, the lid switch's "power button", the video bus) and reading them all is how a key is not missed.
 * --drm-keyboard / --drm-mouse override the whole enumeration with one node each, which is the escape hatch for a
 * machine where the guess is wrong.  There is no hotplug: catching a device appearing needs either libudev or an
 * inotify watch on /dev/input plus a rescan, and a console game that is started after its keyboard is plugged in
 * does not need it.  It is listed in the manual as a limitation rather than pretended away.
 *
 * EVIOCGRAB is taken on every device opened.  Without it the events also reach anything else reading the same
 * node, and - more to the point - a second copy of them reaches the kernel's own VT keyboard handler, so typing
 * "WWWWWW" while walking forward would leave that text on the shell prompt underneath.  KDSKBMODE K_OFF below
 * covers the same ground from the other end; both are cheap and neither is reliable alone (K_OFF applies to our
 * VT, the grab applies to our device).
 *
 * Key codes.  This is the part that needs no work at all, and it is worth saying why.  The client's key codes
 * (platform.h) are LWJGL 2's, which are DirectInput's DIK_* codes, which are IBM PC scan code set 1 with the
 * E0-prefixed keys moved to 0x80 + code.  Linux input event codes are also scan code set 1 for everything up to
 * KEY_KPDOT (83), and KEY_102ND, KEY_F11 and KEY_F12 kept their set 1 numbers too (86, 87, 88).  So codes 1..88
 * are the identity map, and only the keys that were E0-prefixed on the AT keyboard - the arrows, the navigation
 * block, the right-hand modifiers, the keypad enter and slash - need a table, because Linux packed them into
 * 89..127 instead.  That table is thirty lines and is checked against src/platform_x11.c's keysym mapping, which
 * is the same set of codes arrived at from the other direction.
 *
 * Characters and key repeat are deliberately not done here; see src/drm_input.h.  The kernel's EV_KEY value 2
 * (auto-repeat) is dropped on the floor so that Linux and OpenBSD behave identically.
 *
 * The console.  /dev/tty is the process's own terminal; VT_GETSTATE on it is the test for "this is a virtual
 * terminal" and fails harmlessly over ssh, under screen, or in a terminal emulator - in which case the game runs,
 * draws on the DRM device, and simply does not offer VT switching.  When it is a VT: KDSKBMODE K_OFF stops the
 * kernel interpreting the keyboard at all, KDSETMODE KD_GRAPHICS stops it drawing text over the picture, and
 * VT_SETMODE VT_PROCESS asks for a signal instead of an instant switch when the user presses Ctrl+Alt+F2, so
 * that DRM master can be dropped before the screen changes hands.  K_OFF also disables the kernel's own
 * Ctrl+Alt+Fn handling, so platform_drm.c watches for that combination itself and calls drmin_console_switch.
 * All three are restored on the way out, and again from the fatal signal handler; and if even that does not run,
 * closing the descriptor makes the kernel do it.
 */

#ifdef __linux__

#include "drm_input.h"
#include "platform.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>

enum { MAX_DEVS = 32 };

#define BITS_PER_LONG (int)(sizeof(unsigned long) * 8)
#define NBITS(x) (((x) - 1) / BITS_PER_LONG + 1)
#define TESTBIT(bit, arr) (((arr)[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

static struct {
    DrmInputSink sink;
    int fd[MAX_DEVS];
    int grabbed[MAX_DEVS];
    int n;
    int acc_dx, acc_dy;          /* relative motion accumulated until SYN_REPORT */
    int opened;
} E;

/* The console.  Kept in plain statics rather than in E: the fatal signal handler reads them. */
static int  C_fd = -1;
static int  C_have;              /* /dev/tty really is a virtual terminal */
static long C_old_kbmode = K_UNICODE;
static long C_old_kdmode = KD_TEXT;
static struct vt_mode C_old_vtmode;
static int  C_old_vtmode_ok;
static int  C_vt;                /* which VT we are on, for the log */

/* ------------------------------------------------------------------ key codes */

/* Linux input event code -> platform.h key code.  1..88 is the identity (see the header comment); this covers
 * what Linux renumbered.  Anything not listed and not in the identity range is dropped. */
static int evdev_to_key(int code) {
    if (code >= 1 && code <= 88) {
        if (code == 85) return 0;                  /* KEY_ZENKAKUHANKAKU: no DirectInput code */
        return code;
    }
    switch (code) {
    case 89:  return 0x73;      /* KEY_RO               DIK_ABNT_C1 / the Japanese ro key */
    case 93:  return 0x70;      /* KEY_KATAKANAHIRAGANA DIK_KANA */
    case 92:  return 0x79;      /* KEY_HENKAN           DIK_CONVERT */
    case 94:  return 0x7B;      /* KEY_MUHENKAN         DIK_NOCONVERT */
    case 95:  return 0xB3;      /* KEY_KPJPCOMMA        DIK_NUMPADCOMMA */
    case 96:  return 0x9C;      /* KEY_KPENTER          DIK_NUMPADENTER */
    case 97:  return KEY_RCONTROL;
    case 98:  return 0xB5;      /* KEY_KPSLASH          DIK_DIVIDE */
    case 99:  return 0xB7;      /* KEY_SYSRQ            DIK_SYSRQ */
    case 100: return KEY_RMENU;
    case 102: return KEY_HOME;
    case 103: return KEY_UP;
    case 104: return KEY_PRIOR;
    case 105: return KEY_LEFT;
    case 106: return KEY_RIGHT;
    case 107: return KEY_END;
    case 108: return KEY_DOWN;
    case 109: return KEY_NEXT;
    case 110: return KEY_INSERT;
    case 111: return KEY_DELETE;
    case 113: return 0xA0;      /* KEY_MUTE             DIK_MUTE */
    case 114: return 0xAE;      /* KEY_VOLUMEDOWN       DIK_VOLUMEDOWN */
    case 115: return 0xB0;      /* KEY_VOLUMEUP         DIK_VOLUMEUP */
    case 116: return 0xDE;      /* KEY_POWER            DIK_POWER */
    case 117: return 0x8D;      /* KEY_KPEQUAL          DIK_NUMPADEQUALS */
    case 119: return 0xC5;      /* KEY_PAUSE            DIK_PAUSE */
    case 124: return 0x7D;      /* KEY_YEN              DIK_YEN */
    case 125: return 0xDB;      /* KEY_LEFTMETA         DIK_LWIN */
    case 126: return 0xDC;      /* KEY_RIGHTMETA        DIK_RWIN */
    case 127: return 0xDD;      /* KEY_COMPOSE          DIK_APPS */
    default:  return 0;
    }
}

/* The mouse buttons are EV_KEY too, in the BTN_ block. */
static int evdev_to_button(int code) {
    switch (code) {
    case 0x110: return MOUSE_LEFT;      /* BTN_LEFT */
    case 0x111: return MOUSE_RIGHT;     /* BTN_RIGHT */
    case 0x112: return MOUSE_MIDDLE;    /* BTN_MIDDLE */
    case 0x113: return 3;               /* BTN_SIDE */
    case 0x114: return 4;               /* BTN_EXTRA */
    case 0x115: return 5;               /* BTN_FORWARD */
    case 0x116: return 6;               /* BTN_BACK */
    default:    return -1;
    }
}

/* ------------------------------------------------------------------ opening the devices */

static int dev_add(const char *path, int want_kbd, int want_mouse, int force) {
    unsigned long evbits[NBITS(EV_MAX + 1)], keybits[NBITS(KEY_MAX + 1)], relbits[NBITS(REL_MAX + 1)];
    char name[128];
    int fd, is_kbd = 0, is_mouse = 0;

    if (E.n >= MAX_DEVS) return 0;
    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        /* EACCES here is the single most common way this front end fails to see a keyboard, so it is named. */
        if (errno == EACCES)
            log_warn("platform: %s: permission denied - add yourself to the 'input' group, or run as root", path);
        else if (errno != ENOENT && errno != ENODEV)
            log_warn("platform: %s: %s", path, strerror(errno));
        return 0;
    }
    memset(evbits, 0, sizeof evbits);
    memset(keybits, 0, sizeof keybits);
    memset(relbits, 0, sizeof relbits);
    if (ioctl(fd, EVIOCGBIT(0, (int)sizeof evbits), evbits) < 0) { close(fd); return 0; }
    if (TESTBIT(EV_KEY, evbits))
        ioctl(fd, EVIOCGBIT(EV_KEY, (int)sizeof keybits), keybits);
    if (TESTBIT(EV_REL, evbits))
        ioctl(fd, EVIOCGBIT(EV_REL, (int)sizeof relbits), relbits);

    /* A keyboard is a node that reports letter keys; a mouse is a node that reports relative X and Y and a left
     * button.  Both tests are what every evdev consumer uses, and a node can pass both. */
    if (TESTBIT(EV_KEY, evbits) && TESTBIT(16 /* KEY_Q */, keybits) && TESTBIT(57 /* KEY_SPACE */, keybits))
        is_kbd = 1;
    if (TESTBIT(EV_REL, evbits) && TESTBIT(REL_X, relbits) && TESTBIT(REL_Y, relbits) &&
        TESTBIT(0x110 /* BTN_LEFT */, keybits))
        is_mouse = 1;
    if (!force && !((want_kbd && is_kbd) || (want_mouse && is_mouse))) { close(fd); return 0; }

    name[0] = 0;
    if (ioctl(fd, EVIOCGNAME((int)sizeof name), name) < 0) snprintf(name, sizeof name, "(unnamed)");
    name[sizeof name - 1] = 0;

    E.fd[E.n] = fd;
    /* The grab can fail when something else already holds one (a running X server, a compositor).  That is not
     * fatal - the events still arrive here - so it is noted and the device kept. */
    E.grabbed[E.n] = ioctl(fd, EVIOCGRAB, (void *)1) == 0;
    E.n++;
    log_info("platform: input: %s - %s%s%s%s", path, name,
             is_kbd ? " [keyboard]" : "", is_mouse ? " [mouse]" : "",
             E.grabbed[E.n - 1] ? "" : " (not grabbed: another program is reading it)");
    return 1;
}

const char *drmin_name(void) { return "evdev"; }

int drmin_open(const DrmInputSink *sink, const char *kbd_path, const char *mouse_path) {
    DIR *d;

    if (!sink) return 0;
    memset(&E, 0, sizeof E);
    E.sink = *sink;
    E.opened = 1;

    /* A node named on the command line is opened whatever EVIOCGBIT says about it. */
    if (kbd_path) dev_add(kbd_path, 1, 1, 1);
    if (mouse_path && (!kbd_path || strcmp(kbd_path, mouse_path))) dev_add(mouse_path, 1, 1, 1);
    if (kbd_path && mouse_path) {
        /* Both named: nothing is enumerated, and what the nodes actually are is the user's statement. */
        log_info("platform: input: enumeration skipped, using the two nodes given on the command line");
        return E.n > 0;
    }

    d = opendir("/dev/input");
    if (!d) {
        log_warn("platform: /dev/input: %s - no keyboard and no mouse", strerror(errno));
        return E.n > 0;
    }
    for (;;) {
        struct dirent *ent = readdir(d);
        char path[280];
        if (!ent) break;
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        snprintf(path, sizeof path, "/dev/input/%s", ent->d_name);
        if (kbd_path && !strcmp(path, kbd_path)) continue;
        if (mouse_path && !strcmp(path, mouse_path)) continue;
        dev_add(path, kbd_path == NULL, mouse_path == NULL, 0);
    }
    closedir(d);

    if (E.n == 0)
        log_warn("platform: no usable device under /dev/input - the game will run with no keyboard and no "
                 "mouse.  Check that you are in the 'input' group, or pass --drm-keyboard / --drm-mouse.");
    else
        log_info("platform: input: evdev, %d device%s", E.n, E.n == 1 ? "" : "s");
    return E.n > 0;
}

void drmin_close(void) {
    for (int i = 0; i < E.n; i++) {
        if (E.grabbed[i]) ioctl(E.fd[i], EVIOCGRAB, (void *)0);
        close(E.fd[i]);
    }
    E.n = 0;
    E.opened = 0;
}

/* ------------------------------------------------------------------ reading */

static void flush_motion(void) {
    if ((E.acc_dx || E.acc_dy) && E.sink.motion) E.sink.motion(E.sink.ctx, E.acc_dx, E.acc_dy);
    E.acc_dx = E.acc_dy = 0;
}

static void handle_event(const struct input_event *ie) {
    switch (ie->type) {
    case EV_KEY: {
        int btn = evdev_to_button(ie->code);
        if (ie->value == 2) break;                  /* the kernel's auto-repeat; platform_drm.c does its own */
        if (btn >= 0) {
            if (btn < MOUSE_BUTTONS && E.sink.button) E.sink.button(E.sink.ctx, btn, ie->value ? 1 : 0);
        } else {
            int k = evdev_to_key(ie->code);
            if (k > 0 && k < KEY_COUNT && E.sink.key) E.sink.key(E.sink.ctx, k, ie->value ? 1 : 0);
        }
        break;
    }
    case EV_REL:
        /* REL_Y grows downwards in evdev, which is the direction the client wants, so no sign flip. */
        if (ie->code == REL_X) E.acc_dx += ie->value;
        else if (ie->code == REL_Y) E.acc_dy += ie->value;
        else if (ie->code == REL_WHEEL) { if (E.sink.wheel) E.sink.wheel(E.sink.ctx, ie->value); }
        break;
    case EV_SYN:
        if (ie->code == SYN_REPORT) flush_motion();
        break;
    default:
        break;
    }
}

void drmin_poll(void) {
    struct input_event buf[64];
    if (!E.opened) return;
    for (int i = 0; i < E.n; i++) {
        for (;;) {
            ssize_t n = read(E.fd[i], buf, sizeof buf);
            if (n <= 0) {
                /* EAGAIN is the normal end of the queue.  ENODEV means the device was unplugged; the descriptor
                 * is kept (closing it here would renumber the array mid-poll) and simply stops producing. */
                break;
            }
            for (size_t k = 0; k < (size_t)n / sizeof buf[0]; k++) handle_event(&buf[k]);
            if ((size_t)n < sizeof buf) break;
        }
    }
    flush_motion();      /* a device that never sends SYN_REPORT still gets its motion through */
}

/* ------------------------------------------------------------------ the console */

int drmin_console_enter(int relsig, int acqsig) {
    struct vt_stat st;
    struct vt_mode vm;

    C_fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (C_fd < 0) C_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (C_fd < 0) {
        log_warn("platform: no /dev/tty (%s): not taking the console, and VT switching is off", strerror(errno));
        return 0;
    }
    memset(&st, 0, sizeof st);
    if (ioctl(C_fd, VT_GETSTATE, &st) < 0) {
        log_info("platform: stdin is not a virtual terminal (%s): the console is left alone and VT switching "
                 "is not offered", strerror(errno));
        close(C_fd);
        C_fd = -1;
        return 0;
    }
    C_vt = st.v_active;

    if (ioctl(C_fd, KDGKBMODE, &C_old_kbmode) < 0) C_old_kbmode = K_UNICODE;
    if (ioctl(C_fd, KDGETMODE, &C_old_kdmode) < 0) C_old_kdmode = KD_TEXT;
    memset(&C_old_vtmode, 0, sizeof C_old_vtmode);
    C_old_vtmode_ok = ioctl(C_fd, VT_GETMODE, &C_old_vtmode) == 0;

    /* K_OFF: the kernel stops looking at the keyboard entirely - no characters on the shell underneath, no
     * Ctrl+Alt+Del, and no Ctrl+Alt+Fn either, which is why platform_drm.c implements that combination itself.
     * Older kernels without K_OFF take K_RAW, which is nearly as good (it still hands scancodes to whoever reads
     * the tty, but nothing is echoed and nothing is acted on). */
    if (ioctl(C_fd, KDSKBMODE, K_OFF) < 0 && ioctl(C_fd, KDSKBMODE, K_RAW) < 0)
        log_warn("platform: KDSKBMODE failed (%s): keystrokes may reach the shell under the game",
                 strerror(errno));
    if (ioctl(C_fd, KDSETMODE, KD_GRAPHICS) < 0)
        log_warn("platform: KDSETMODE KD_GRAPHICS failed (%s): the text console may draw over the picture",
                 strerror(errno));

    memset(&vm, 0, sizeof vm);
    vm.mode = VT_PROCESS;
    vm.waitv = 0;
    vm.relsig = (char)relsig;
    vm.acqsig = (char)acqsig;
    if (ioctl(C_fd, VT_SETMODE, &vm) < 0) {
        log_warn("platform: VT_SETMODE failed (%s): switching away from the game will not be safe, so it is "
                 "left to the kernel", strerror(errno));
        C_have = 1;
        return 1;      /* graphics mode is still on; only the switch protocol is missing */
    }
    C_have = 1;
    log_info("platform: console: /dev/tty is VT %d - graphics mode, keyboard off, VT switches signalled", C_vt);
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
    /* VT_ACTIVATE starts the switch; the kernel then raises relsig and waits for VT_RELDISP, which is handled in
     * the ordinary way by platform_drm.c.  It does not block. */
    if (ioctl(C_fd, VT_ACTIVATE, vt) < 0)
        log_warn("platform: VT_ACTIVATE %d failed: %s", vt, strerror(errno));
}

void drmin_emergency_restore(void) {
    /* ioctl(2) only: no stdio, no free, nothing that takes a lock.  Reached from SIGSEGV. */
    if (C_fd >= 0) {
        struct vt_mode vm;
        memset(&vm, 0, sizeof vm);
        vm.mode = VT_AUTO;
        ioctl(C_fd, VT_SETMODE, &vm);
        ioctl(C_fd, KDSKBMODE, C_old_kbmode);
        ioctl(C_fd, KDSETMODE, KD_TEXT);
    }
    for (int i = 0; i < E.n; i++) ioctl(E.fd[i], EVIOCGRAB, (void *)0);
}

void drmin_console_leave(void) {
    if (C_fd < 0) return;
    if (C_have) {
        if (C_old_vtmode_ok) ioctl(C_fd, VT_SETMODE, &C_old_vtmode);
        else { struct vt_mode vm; memset(&vm, 0, sizeof vm); vm.mode = VT_AUTO; ioctl(C_fd, VT_SETMODE, &vm); }
        ioctl(C_fd, KDSKBMODE, C_old_kbmode);
        ioctl(C_fd, KDSETMODE, (int)C_old_kdmode);
    }
    close(C_fd);
    C_fd = -1;
    C_have = 0;
}

#else

/* Not Linux: an empty translation unit is not C, so here is one declaration to make it one. */
typedef int sc_drm_input_evdev_unused;

#endif /* __linux__ */
