/* Syntax-checks src/gl_egl.c - the offscreen OpenGL the terminal front end takes whenever EGL is installed - on
 * a machine that has no EGL.  Same trick as check_x11.c and check_drm.c: pull the real system headers in while
 * _WIN32 is still defined, then undefine it and compile the file against the stub <EGL/egl.h>.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/unixcheck/stubs \
 *     tools/unixcheck/check_tty_egl.c
 *
 * <GL/gl.h> is deliberately NOT stubbed: the mingw toolchain's own is a plain OpenGL 1.1 header, which is the
 * worst case this file has to cope with anyway - everything it uses beyond 1.1 (framebuffer objects) it declares
 * itself and resolves through eglGetProcAddress.  Compiling against a header that already has those names, as
 * Mesa's does, is the easy case and is what "make tty" exercises on a real Unix.
 *
 * The software half of the choice, src/gl_soft.c, needs no check here: "make tty" on Windows builds it.
 */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#include <time.h>       /* util.h and sc_thread.h's: mingw's refuses to be included once _WIN32 is gone */
#undef _WIN32
#define __linux__ 1

#include "../../src/gl_egl.c"
