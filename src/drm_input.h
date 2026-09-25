/* drm_input.h - the one part of the DRM front end that is genuinely different on every system: the keyboard,
 * the mouse, and who owns the console while the game has the screen.
 *
 * src/platform_drm.c does the mode setting, the page flipping and everything the client can see; it never reads a
 * device node itself.  Below this header sit two implementations that share no code at all, because the two
 * systems share no API:
 *
 *   src/drm_input_evdev.c   Linux.  /dev/input/event* delivering struct input_event, and the console owned
 *                           through /dev/tty with KDSETMODE, KDSKBMODE and the VT_PROCESS switch protocol.
 *   src/drm_input_wscons.c  OpenBSD.  /dev/wskbd and /dev/wsmouse delivering struct wscons_event, and the
 *                           console owned through /dev/ttyC0 with WSDISPLAYIO_SETMODE and WSKBDIO_SETMODE.
 *
 * Both files compile to nothing at all on the other system, so both can be on the link line always - which is
 * what the Makefile's drm target does, rather than choosing an object per host.
 *
 * Events are pushed, not polled: the backend calls the sink while drmin_poll() is draining its descriptors, and
 * the sink is platform_drm.c's event queue.  Keys arrive as the project's own key codes (platform.h's KEY_*,
 * which are LWJGL 2 / DirectInput scancodes, the same set options.txt stores), never as the system's - the
 * translation is the backend's job and is the interesting half of each file.  Characters are NOT a backend's job:
 * neither evdev nor wscons in the mode used here hands out characters, so platform_drm.c turns key codes into
 * codepoints with one US layout table shared by both.  Key repeat is synthesised by platform_drm.c for the same
 * reason - the kernel repeat that evdev offers and wscons does not would otherwise make the two systems behave
 * differently for no gain.
 */
#ifndef SC_DRM_INPUT_H
#define SC_DRM_INPUT_H

#include <stdint.h>

/* Where a backend delivers what it read.  ctx is passed back untouched. */
typedef struct {
    void *ctx;
    void (*key)(void *ctx, int key, int down);       /* platform.h KEY_*, no repeats */
    void (*button)(void *ctx, int button, int down); /* platform.h MOUSE_* */
    void (*motion)(void *ctx, int dx, int dy);       /* relative, +y is down as the client wants it */
    void (*wheel)(void *ctx, int notches);           /* +1 is a notch away from the user */
} DrmInputSink;

/* "evdev", "wscons", or "none" on a system that has neither. */
const char *drmin_name(void);

/* Opens the input devices and starts delivering to sink.  kbd_path and mouse_path override the enumeration when
 * they are not NULL (--drm-keyboard / --drm-mouse), which is the escape hatch for a machine where the guess is
 * wrong.  Returns 1 when at least one device was opened; 0 with a warning logged otherwise - the caller carries
 * on, because a running game with no keyboard is still better than no picture and no explanation, and the quit
 * key is not the only way out (SIGTERM from another terminal works). */
int drmin_open(const DrmInputSink *sink, const char *kbd_path, const char *mouse_path);

/* Drains every descriptor without blocking.  Calls the sink zero or more times. */
void drmin_poll(void);

/* Closes the devices and undoes everything drmin_open did to them.  Safe to call twice, and safe to call when
 * drmin_open failed. */
void drmin_close(void);

/* ---- console ownership -------------------------------------------------------------------------------------
 * Taking the screen from the kernel's text console, and giving it back.  Kept here rather than in
 * platform_drm.c because the ioctls are per-system: Linux has KDSETMODE/KDSKBMODE/VT_SETMODE on /dev/tty,
 * OpenBSD has WSDISPLAYIO_SETMODE on /dev/ttyC0 and WSKBDIO_SETMODE on /dev/wskbd. */

/* Puts the console into graphics mode and asks to be told about VT switches.  relsig is raised when the kernel
 * wants the screen back (the user pressed Ctrl+Alt+F2), acqsig when it is handing it back.  Returns 1 when there
 * is a virtual terminal to do this with, 0 when there is not - over ssh, or under a terminal multiplexer, there
 * is no VT, the game still runs, and switching away is simply not offered. */
int drmin_console_enter(int relsig, int acqsig);

/* Releases the console back to the kernel: text mode, the keyboard translating again, VT switching automatic. */
void drmin_console_leave(void);

/* Answers the kernel after relsig / acqsig.  The caller has already dropped or taken DRM master. */
void drmin_console_ack_release(void);
void drmin_console_ack_acquire(void);

/* Asks for a switch to virtual terminal number vt (1..63).  Taking the keyboard away from the kernel also takes
 * away its Ctrl+Alt+Fn handling, so platform_drm.c watches for that combination and calls this; the switch then
 * proceeds exactly as a kernel-initiated one, through relsig and drmin_console_ack_release.  Does nothing when
 * there is no VT. */
void drmin_console_switch(int vt);

/* Everything above that can be done with a bare ioctl and no allocation, logging or free(3), for the fatal
 * signal handler.  A console left in graphics mode with the keyboard in raw mode is a machine the user has to
 * reboot, so this runs even from SIGSEGV.  It is also the only part that has to be async-signal-safe.
 * Note that it is belt and braces: both kernels put the console back by themselves when the last descriptor is
 * closed, and closing happens on _exit whatever else went wrong. */
void drmin_emergency_restore(void);

#endif
