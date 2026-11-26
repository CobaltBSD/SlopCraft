/* Syntax-checks the Unix (OpenBSD) backends on Windows: pull in the real system headers while _WIN32 is still
 * defined, then undefine it so the guarded bodies are compiled against the stub X11/GLX/sndio headers. */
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
#include <sndio.h>
long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 503
#endif
#undef _WIN32
#include "../../src/audio_sndio.c"
