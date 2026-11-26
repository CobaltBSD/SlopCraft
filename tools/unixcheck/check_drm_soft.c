/* Syntax-checks the DRM/KMS front end's SOFTWARE path (DRM dumb buffers scanned out with src/gl_soft.c doing the
 * rasterising) together with its OPENBSD input backend (wscons), on a machine that has neither.  The pair of
 * check_drm.c; between them the whole of src/platform_drm.c, src/drm_input_evdev.c and src/drm_input_wscons.c is
 * compiled.  See check_drm.c's header for why those two combinations are enough.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/unixcheck/stubs \
 *     tools/unixcheck/check_drm_soft.c
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>

long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 503
#endif
#undef _WIN32
#define __OpenBSD__ 1
#define SC_DRM 1
#define SC_DRM_SOFT 1

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
int clock_gettime(int clk_id, struct timespec *tp);
int nanosleep(const struct timespec *req, struct timespec *rem);
#endif

/* As in check_drm.c: the signals and open(2) flags Windows has no names for. */
#ifndef SIGHUP
#define SIGHUP 1
#endif
#ifndef SIGQUIT
#define SIGQUIT 3
#endif
#ifndef SIGBUS
#define SIGBUS 10
#endif
#ifndef SIGUSR1
#define SIGUSR1 30
#endif
#ifndef SIGUSR2
#define SIGUSR2 31
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x0004
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0x10000
#endif

#include "../../src/platform_drm.c"
#include "../../src/drm_input_wscons.c"
