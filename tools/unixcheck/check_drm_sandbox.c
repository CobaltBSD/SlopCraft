/* Syntax-checks src/sandbox.c as the DRM front end compiles it.  check_openbsd.c compiles the same file without
 * SC_DRM, which is what the X11 and headless builds do; "make drm" adds -DSC_DRM, and that turns on a second
 * block of unveil(2) calls (the wscons and wsdisplay device nodes) and a different pledge(2) promise list.  That
 * block would otherwise be compiled nowhere at all - it is OpenBSD-only code inside an OpenBSD-only file behind
 * a front-end-only macro - which is exactly the shape of code that rots.
 *
 *   clang -std=c99 -Wall -Wextra -fsyntax-only -Isrc -DSC_DRM tools/unixcheck/check_drm_sandbox.c
 *
 * It needs no stub headers, for the same reason check_openbsd.c does not.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>     /* mingw's, while it still compiles; sandbox.c includes it again behind its guard */

#include <time.h>       /* util.h and sc_thread.h's: mingw's refuses to be included once _WIN32 is gone */
#undef _WIN32
#define __OpenBSD__ 1
#ifndef SC_DRM
#define SC_DRM 1
#endif

/* <unistd.h> on OpenBSD; declarations only, and matching that system's prototypes. */
int pledge(const char *promises, const char *execpromises);
int unveil(const char *path, const char *permissions);
unsigned int getuid(void);

#include "../../src/sandbox.c"

/* The two calls main makes, so the header is checked against the definitions as well. */
void unixcheck_drm_sandbox_use(const char *root, const char *game_dir, const char *shot);
void unixcheck_drm_sandbox_use(const char *root, const char *game_dir, const char *shot) {
    sandbox_unveil(root, "r");
    sandbox_unveil_dir(game_dir);
    sandbox_unveil_parent(shot);
    sandbox_lock(0);
    sandbox_lock(1);
}
