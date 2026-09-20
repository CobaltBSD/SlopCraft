#ifndef STUB_XKB_H
#define STUB_XKB_H
#include <X11/Xlib.h>
KeySym XkbKeycodeToKeysym(Display *d, KeyCode kc, int group, int level);
Bool XkbSetDetectableAutoRepeat(Display *d, Bool detectable, Bool *supported);
#endif
