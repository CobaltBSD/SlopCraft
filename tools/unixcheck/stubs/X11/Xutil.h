#ifndef STUB_XUTIL_H
#define STUB_XUTIL_H
#include <X11/Xlib.h>
typedef struct { unsigned char *value; Atom encoding; int format; unsigned long nitems; } XTextProperty;
#define XLookupNone 1
#define XLookupChars 2
#define XLookupKeySym 3
#define XLookupBoth 4
#define XUTF8StringStyle 4
#define VisualIDMask 0x1
#define VisualScreenMask 0x2
XVisualInfo *XGetVisualInfo(Display *d, long mask, XVisualInfo *tmpl, int *n);
Status Xutf8TextListToTextProperty(Display *d, char **list, int count, int style, XTextProperty *prop);
void Xutf8SetWMProperties(Display *d, Window w, const char *window_name, const char *icon_name,
                          char **argv, int argc, XSizeHints *normal_hints, void *wm_hints, XClassHint *class_hints);
void XSetWMName(Display *d, Window w, XTextProperty *prop);
#endif
