/* Syntax-checks the Xlib/GLX front end on Windows against the stub headers (see check_sndio.c). */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <math.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <GL/glx.h>
#undef _WIN32
#include "../../src/platform_x11.c"
