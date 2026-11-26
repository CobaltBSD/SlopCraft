/* Syntax-checks the Forge compatibility layer (the four files of src/forge, -DFORGE) as a Unix build compiles it,
 * on a machine that has no Unix headers: its dlopen of the JVM (forge_jvm.c), the directory listing and OpenBSD's
 * W^X check of the executable's own program headers (forge_main.c, dl_iterate_phdr), the GLX half of the GL natives
 * and the program's own symbols (forge_ext.c), and the rest of the layer against the terminal and DRM front ends' GL
 * headers - which is how "make tty" and "make drm" build it in (FORGE=auto or yes). Same trick as check_tty.c: the real system headers
 * are pulled in while _WIN32 is still defined, then it is undefined and the system's own macro defined, and the
 * file is compiled against the stub headers - <dlfcn.h>, <link.h>, and <jni_md.h>, the Unix half of the JDK's jni.h
 * (a Windows JDK's include/win32 one declares JNIEXPORT with __declspec).
 *
 * The four files of the layer define statics of the same names, so each is compiled on its own: SC_CHECK_FORGE is
 * 1 to 4 (forge_main.c, forge_jvm.c, forge_bridge.c, forge_ext.c), and "make unixcheck" compiles this file four times
 * for each of its two front ends -
 *
 *   forge_tty   OpenBSD, the terminal front end with src/gl_soft.c (-Isrc/soft -DSC_SOFTGL -DSC_TTY)
 *   forge_drm   Linux, the DRM front end with GBM + EGL and the system's <GL/gl.h> (-DSC_DRM; the toolchain's own,
 *               a plain OpenGL 1.1 header, as check_tty_egl.c uses it)
 *
 * with -DFORGE and -I<the JDK's include> (tools/gen/findjdk.sh); without a JDK the checks are skipped, as
 * check_openbsd_lua.c is without LuaJIT.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/unixcheck/stubs \
 *     -I<jdk>/include -DFORGE -DSC_CHECK_FORGE=4 -DSC_CHECK_OPENBSD -Isrc/soft -DSC_SOFTGL -DSC_TTY \
 *     tools/unixcheck/check_forge.c
 */
#include <pthread.h>
#include <stdarg.h>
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
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <GL/gl.h>   /* the system's OpenGL 1.1 header (mingw's is a plain one), or src/soft's with -Isrc/soft */

long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 503
#endif
#undef _WIN32
#ifdef SC_CHECK_OPENBSD
#define __OpenBSD__ 1
#else
#define __linux__ 1
#endif

char *realpath(const char *path, char *resolved);   /* POSIX; forge_jvm.c resolves libjvm's path with it */

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
int clock_gettime(int clk_id, struct timespec *tp);
int nanosleep(const struct timespec *req, struct timespec *rem);
#endif

#if SC_CHECK_FORGE == 1
#include "../../src/forge/forge_main.c"
#elif SC_CHECK_FORGE == 2
#include "../../src/forge/forge_jvm.c"
#elif SC_CHECK_FORGE == 3
/* the JDK's own jvmti.h has a declaration without a prototype, which -pedantic -Werror would hold against the
 * layer; it is read first, with that one diagnostic off, and its include guard keeps it from being read again */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wstrict-prototypes"
#include <jvmti.h>
#pragma clang diagnostic pop
#include "../../src/forge/forge_bridge.c"
#elif SC_CHECK_FORGE == 4
#include "../../src/forge/forge_ext.c"
#else
#error "SC_CHECK_FORGE is 1 to 4: the file of the layer to check"
#endif
