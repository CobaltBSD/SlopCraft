/* Syntax-checks the DRM/KMS front end's HARDWARE path (libdrm + GBM + EGL) together with its LINUX input
 * backend (evdev), on a machine that has none of them.  Same trick as check_x11.c and check_sndio.c: pull the
 * real system headers in while _WIN32 is still defined, then undefine it, define __linux__, and compile the
 * guarded bodies against the stub headers.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/unixcheck/stubs \
 *     tools/unixcheck/check_drm.c
 *
 * Its pair is check_drm_soft.c, which compiles the other corner of the matrix: the software path (DRM dumb
 * buffers + src/gl_soft.c) with the OpenBSD input backend (wscons).  Between them every line of
 * src/platform_drm.c, src/drm_input_evdev.c and src/drm_input_wscons.c is compiled.  The two combinations that
 * are not built here - Linux with the software path, OpenBSD with the hardware path - contain no code the other
 * two do not: the rendering path is chosen by SC_DRM_SOFT inside platform_drm.c, which has no per-system code in
 * it at all, and the input files have no per-path code in them.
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
#include <dirent.h>

long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 503
#endif
#undef _WIN32
#define __linux__ 1
#define SC_DRM 1

/* clock_gettime(2) and nanosleep(2) are POSIX and are what the clock is built on; mingw's headers may or may
 * not have them depending on the threading model it was configured with, so they are declared here the way
 * every Unix declares them rather than left to chance. */
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
int clock_gettime(int clk_id, struct timespec *tp);
int nanosleep(const struct timespec *req, struct timespec *rem);
#endif

/* Signals and open(2) flags every Unix has and Windows does not.  The values are Linux's; nothing here depends
 * on them being right, only on the names existing, but wrong numbers in a check file are a trap for the next
 * person so they are the real ones.  SIGBUS is defined on purpose: platform_drm.c guards it with #ifdef, and
 * without it that line would never be compiled anywhere. */
#ifndef SIGHUP
#define SIGHUP 1
#endif
#ifndef SIGQUIT
#define SIGQUIT 3
#endif
#ifndef SIGBUS
#define SIGBUS 7
#endif
#ifndef SIGUSR1
#define SIGUSR1 10
#endif
#ifndef SIGUSR2
#define SIGUSR2 12
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 04000
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 02000000
#endif

#include "../../src/platform_drm.c"
#include "../../src/drm_input_evdev.c"
