/* Stub <dev/wscons/wsconsio.h>: the OpenBSD wscons event structure, event types and ioctls that
 * src/drm_input_wscons.c uses.  struct wscons_event has that system's layout and the WSCONS_EVENT_* numbers are
 * the real ones; the ioctl request words are not part of what this checks (they only ever go to ioctl(2)) and
 * are given plausible _IO-shaped values here.  What is being checked is that every name exists, that the
 * argument types match, and that the event fields are read the way the kernel fills them in. */
#ifndef STUB_WSCONSIO_H
#define STUB_WSCONSIO_H

#include <sys/types.h>
#include <time.h>

#ifndef _STUB_HAVE_U_INT
#define _STUB_HAVE_U_INT
typedef unsigned int u_int;
typedef unsigned char u_char;
#endif

typedef unsigned short kbd_t;

struct wscons_event {
    u_int type;
    int value;
    struct timespec time;
};

#define WSCONS_EVENT_KEY_UP          1   /* key code */
#define WSCONS_EVENT_KEY_DOWN        2   /* key code */
#define WSCONS_EVENT_ALL_KEYS_UP     3   /* void */
#define WSCONS_EVENT_MOUSE_UP        4   /* button number */
#define WSCONS_EVENT_MOUSE_DOWN      5   /* button number */
#define WSCONS_EVENT_MOUSE_DELTA_X   6   /* X delta */
#define WSCONS_EVENT_MOUSE_DELTA_Y   7   /* Y delta, positive upwards */
#define WSCONS_EVENT_MOUSE_ABSOLUTE_X 8
#define WSCONS_EVENT_MOUSE_ABSOLUTE_Y 9
#define WSCONS_EVENT_MOUSE_DELTA_Z   10  /* wheel */
#define WSCONS_EVENT_MOUSE_ABSOLUTE_Z 11
#define WSCONS_EVENT_SCREEN_SWITCH   12
#define WSCONS_EVENT_ASCII           13
#define WSCONS_EVENT_MOUSE_DELTA_W   16
#define WSCONS_EVENT_MOUSE_ABSOLUTE_W 17
#define WSCONS_EVENT_SYNC            18

/* wskbd */
#define WSKBDIO_GTYPE        0x40045700UL
#define WSKBDIO_GETLEDS      0x40045707UL
#define WSKBDIO_SETLEDS      0x80045708UL
#define WSKBDIO_GETENCODING  0x4002570fUL
#define WSKBDIO_SETENCODING  0x80025710UL
#define WSKBDIO_GETMODE      0x40045713UL
#define WSKBDIO_SETMODE      0x80045714UL
#define WSKBD_TRANSLATED 0
#define WSKBD_RAW        1

/* Keyboard encodings; only the base half of the value names the layout. */
#define KB_US 0
#define KB_DE 1
#define KB_FR 2
#define KB_DK 3
#define KB_UK 7

/* wsmouse */
#define WSMOUSEIO_GTYPE      0x40045720UL
#define WSMOUSEIO_SRES       0x80045721UL
#define WSMOUSEIO_SETVERSION 0x80045729UL
#define WSMOUSE_EVENT_VERSION 1

/* wsdisplay */
#define WSDISPLAYIO_GTYPE 0x40045740UL
#define WSDISPLAYIO_GMODE 0x4004574cUL
#define WSDISPLAYIO_SMODE 0x8004574dUL
#define WSDISPLAYIO_MODE_EMUL   0
#define WSDISPLAYIO_MODE_MAPPED 1
#define WSDISPLAYIO_MODE_DUMBFB 2

#endif
