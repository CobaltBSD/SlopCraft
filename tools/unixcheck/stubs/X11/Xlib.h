
/* Minimal Xlib stub so the OpenBSD/Xlib front end can be syntax-checked on a machine without X11. Not for linking. */
#ifndef STUB_XLIB_H
#define STUB_XLIB_H
#include <stddef.h>
typedef unsigned long XID, Atom, Window, Colormap, Cursor, Pixmap, Drawable, Time, VisualID, KeySym;
typedef unsigned char KeyCode;
typedef int Bool;
typedef int Status;
typedef struct _XDisplay Display;
typedef struct { int dummy; } Visual;
typedef struct { int dummy; } Screen;
typedef struct { Visual *visual; VisualID visualid; int screen, depth, class; unsigned long red_mask, green_mask, blue_mask;
                 int colormap_size, bits_per_rgb; } XVisualInfo;
typedef struct { Pixmap background_pixmap; unsigned long border_pixel; Colormap colormap; long event_mask;
                 Bool override_redirect; int backing_store; } XSetWindowAttributes;
typedef struct { int x, y, width, height, depth; Visual *visual; long your_event_mask; int map_state; } XWindowAttributes;
typedef struct { char *res_name, *res_class; } XClassHint;
typedef struct { long flags; int x, y, width, height, min_width, min_height, max_width, max_height; } XSizeHints;
typedef struct { unsigned long pixel; unsigned short red, green, blue; char flags, pad; } XColor;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; } XAnyEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Window root, subwindow;
                 Time time; int x, y, x_root, y_root; unsigned int state, keycode; Bool same_screen; } XKeyEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Window root, subwindow;
                 Time time; int x, y, x_root, y_root; unsigned int state, button; Bool same_screen; } XButtonEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Window root, subwindow;
                 Time time; int x, y, x_root, y_root; unsigned int state; char is_hint; Bool same_screen; } XMotionEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; int mode, detail; } XFocusChangeEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window event, window;
                 int x, y, width, height, border_width; Window above; Bool override_redirect; } XConfigureEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window event, window;
                 Bool override_redirect; } XMapEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window event, window;
                 Bool from_configure; } XUnmapEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window;
                 int request, first_keycode, count; } XMappingEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Atom message_type;
                 int format; union { char b[20]; short s[10]; long l[5]; } data; } XClientMessageEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Atom atom;
                 Time time; int state; } XPropertyEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window owner, requestor;
                 Atom selection, target, property; Time time; } XSelectionRequestEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window requestor;
                 Atom selection, target, property; Time time; } XSelectionEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; Atom selection;
                 Time time; } XSelectionClearEvent;
typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window;
                 int x, y, width, height, count; } XExposeEvent;
typedef union _XEvent {
    int type;
    XAnyEvent xany; XKeyEvent xkey; XButtonEvent xbutton; XMotionEvent xmotion; XFocusChangeEvent xfocus;
    XConfigureEvent xconfigure; XMapEvent xmap; XUnmapEvent xunmap; XMappingEvent xmapping;
    XClientMessageEvent xclient; XPropertyEvent xproperty; XSelectionRequestEvent xselectionrequest;
    XSelectionEvent xselection; XSelectionClearEvent xselectionclear; XExposeEvent xexpose;
    long pad[24];
} XEvent;
typedef struct _XIM *XIM;
typedef struct _XIC *XIC;
typedef struct { int type; Display *display; XID resourceid; unsigned long serial;
                 unsigned char error_code, request_code, minor_code; } XErrorEvent;
typedef int (*XErrorHandler)(Display *, XErrorEvent *);
typedef int XContext;

#define GrabSuccess 0
#define NoSymbol 0L
#define XBufferOverflow -1
#define XLookupNone 1
#define Button1 1
#define Button2 2
#define Button3 3
#define Button4 4
#define Button5 5
#define Button1Mask (1<<8)
#define NotifyPointer 5
#define NotifyAncestor 0
#define NotifyVirtual 1
#define NotifyNonlinear 3
#define NotifyNonlinearVirtual 4
#define AnyPropertyType 0L
#define Success 0
#define BadWindow 3
#define None 0L
#define True 1
#define False 0
#define CurrentTime 0L
#define AllocNone 0
#define InputOutput 1
#define CopyFromParent 0L
#define PropModeReplace 0
#define GrabModeAsync 1
#define RevertToParent 2
#define QueuedAfterReading 1
#define QueuedAlready 0
#define ZPixmap 2
#define IsUnmapped 0
#define IsViewable 2
#define NotifyNormal 0
#define NotifyGrab 1
#define NotifyUngrab 2
#define NotifyInferior 2
#define MappingModifier 0
#define MappingKeyboard 1
#define KeyPress 2
#define KeyRelease 3
#define ButtonPress 4
#define ButtonRelease 5
#define MotionNotify 6
#define EnterNotify 7
#define LeaveNotify 8
#define FocusIn 9
#define FocusOut 10
#define Expose 12
#define UnmapNotify 18
#define MapNotify 19
#define ConfigureNotify 22
#define PropertyNotify 28
#define SelectionClear 29
#define SelectionRequest 30
#define SelectionNotify 31
#define ClientMessage 33
#define MappingNotify 34
#define NoEventMask 0L
#define KeyPressMask (1L<<0)
#define KeyReleaseMask (1L<<1)
#define ButtonPressMask (1L<<2)
#define ButtonReleaseMask (1L<<3)
#define PointerMotionMask (1L<<6)
#define ExposureMask (1L<<15)
#define StructureNotifyMask (1L<<17)
#define SubstructureNotifyMask (1L<<19)
#define SubstructureRedirectMask (1L<<20)
#define FocusChangeMask (1L<<21)
#define PropertyChangeMask (1L<<22)
#define CWBackPixmap (1L<<0)
#define CWBorderPixel (1L<<3)
#define CWOverrideRedirect (1L<<9)
#define CWEventMask (1L<<11)
#define CWColormap (1L<<13)
#define PSize (1L<<3)
#define USPosition (1L<<0)
#define USSize (1L<<1)
#define PMinSize (1L<<4)
#define XA_ATOM ((Atom)4)
#define XA_STRING ((Atom)31)
#define XNInputStyle "inputStyle"
#define XNClientWindow "clientWindow"
#define XNFocusWindow "focusWindow"
#define XNFilterEvents "filterEvents"
#define XIMPreeditNothing 0x0008L
#define XIMStatusNothing 0x0400L
#define DefaultScreen(d) 0
#define RootWindow(d, s) ((Window)0)
#define DefaultDepth(d, s) 24
#define DefaultVisual(d, s) ((Visual *)0)
#define DisplayWidth(d, s) 1920
#define DisplayHeight(d, s) 1080
#define ScreenOfDisplay(d, s) ((Screen *)0)

Display *XOpenDisplay(const char *name);
int XCloseDisplay(Display *d);
int XFlush(Display *d);
int XSync(Display *d, Bool discard);
int XPending(Display *d);
int XEventsQueued(Display *d, int mode);
int XNextEvent(Display *d, XEvent *e);
int XPeekEvent(Display *d, XEvent *e);
Bool XCheckTypedWindowEvent(Display *d, Window w, int type, XEvent *e);
Bool XFilterEvent(XEvent *e, Window w);
int XSelectInput(Display *d, Window w, long mask);
Status XSendEvent(Display *d, Window w, Bool propagate, long mask, XEvent *e);
Window XCreateWindow(Display *d, Window parent, int x, int y, unsigned int width, unsigned int height,
                     unsigned int border, int depth, unsigned int class_, Visual *visual,
                     unsigned long valuemask, XSetWindowAttributes *attrs);
int XDestroyWindow(Display *d, Window w);
int XMapRaised(Display *d, Window w);
int XUnmapWindow(Display *d, Window w);
int XMoveResizeWindow(Display *d, Window w, int x, int y, unsigned int width, unsigned int height);
int XChangeWindowAttributes(Display *d, Window w, unsigned long valuemask, XSetWindowAttributes *attrs);
Bool XTranslateCoordinates(Display *d, Window src, Window dst, int sx, int sy, int *dx, int *dy, Window *child);
Colormap XCreateColormap(Display *d, Window w, Visual *v, int alloc);
int XFreeColormap(Display *d, Colormap c);
Atom XInternAtom(Display *d, const char *name, Bool only_if_exists);
int XChangeProperty(Display *d, Window w, Atom prop, Atom type, int format, int mode,
                    const unsigned char *data, int nelements);
int XDeleteProperty(Display *d, Window w, Atom prop);
int XGetWindowProperty(Display *d, Window w, Atom prop, long offset, long length, Bool delete_, Atom req_type,
                       Atom *actual_type, int *actual_format, unsigned long *nitems, unsigned long *bytes_after,
                       unsigned char **prop_return);
Status XGetWindowAttributes(Display *d, Window w, XWindowAttributes *attrs);
int XConvertSelection(Display *d, Atom selection, Atom target, Atom property, Window requestor, Time time);
Window XGetSelectionOwner(Display *d, Atom selection);
int XSetSelectionOwner(Display *d, Atom selection, Window owner, Time time);
Status XSetWMProtocols(Display *d, Window w, Atom *protocols, int count);
XClassHint *XAllocClassHint(void);
XSizeHints *XAllocSizeHints(void);
void XSetClassHint(Display *d, Window w, XClassHint *hint);
void XSetWMNormalHints(Display *d, Window w, XSizeHints *hints);
int XFree(void *p);
Pixmap XCreateBitmapFromData(Display *d, Drawable drawable, const char *data, unsigned int w, unsigned int h);
Cursor XCreatePixmapCursor(Display *d, Pixmap src, Pixmap mask, XColor *fg, XColor *bg, unsigned int x, unsigned int y);
int XFreePixmap(Display *d, Pixmap p);
int XFreeCursor(Display *d, Cursor c);
int XDefineCursor(Display *d, Window w, Cursor c);
int XUndefineCursor(Display *d, Window w);
int XGrabPointer(Display *d, Window grab, Bool owner_events, unsigned int mask, int pointer_mode, int keyboard_mode,
                 Window confine, Cursor cursor, Time time);
int XUngrabPointer(Display *d, Time time);
int XGrabKeyboard(Display *d, Window grab, Bool owner_events, int pointer_mode, int keyboard_mode, Time time);
int XUngrabKeyboard(Display *d, Time time);
Bool XQueryPointer(Display *d, Window w, Window *root, Window *child, int *rx, int *ry, int *wx, int *wy,
                   unsigned int *mask);
int XWarpPointer(Display *d, Window src, Window dst, int sx, int sy, unsigned int sw, unsigned int sh, int dx, int dy);
int XSetInputFocus(Display *d, Window focus, int revert_to, Time time);
int XLookupString(XKeyEvent *e, char *buf, int len, KeySym *keysym, void *status);
int XRefreshKeyboardMapping(XMappingEvent *e);
int XDisplayKeycodes(Display *d, int *min, int *max);
XErrorHandler XSetErrorHandler(XErrorHandler handler);
int XGetErrorText(Display *d, int code, char *buf, int len);
Bool XSupportsLocale(void);
char *XSetLocaleModifiers(const char *modifiers);
XIM XOpenIM(Display *d, void *db, char *res_name, char *res_class);
Status XCloseIM(XIM im);
XIC XCreateIC(XIM im, ...);
void XDestroyIC(XIC ic);
void XSetICFocus(XIC ic);
void XUnsetICFocus(XIC ic);
char *XGetICValues(XIC ic, ...);
int Xutf8LookupString(XIC ic, XKeyEvent *e, char *buf, int len, KeySym *keysym, Status *status);
char *XDisplayString(Display *d);
#define DisplayString(d) XDisplayString(d)
Status XGetGeometry(Display *d, Drawable w, Window *root, int *x, int *y, unsigned int *width, unsigned int *height,
                    unsigned int *border, unsigned int *depth);
#endif
