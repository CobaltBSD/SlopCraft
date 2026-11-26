/* Syntax-checks the OpenBSD sandbox (src/sandbox.c) on a machine that is not OpenBSD.
 *
 * Same trick as check_sndio.c: pull the real system headers in while _WIN32 is still defined, then undefine it,
 * define __OpenBSD__ and compile the guarded body.  pledge(2), unveil(2) and getuid(2) exist nowhere else, so
 * they are declared here with their OpenBSD signatures - a call written against the wrong prototype is exactly
 * the sort of mistake this file is for.
 *
 *   clang -std=c99 -Wall -Wextra -fsyntax-only -Isrc tools/unixcheck/check_openbsd.c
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

/* <unistd.h> on OpenBSD; declarations only, and matching that system's prototypes. */
int pledge(const char *promises, const char *execpromises);
int unveil(const char *path, const char *permissions);
unsigned int getuid(void);

#include "../../src/sandbox.c"

/* The calls the two mains make (game.c, server_main.c), so the header is checked against the definitions as well. */
void unixcheck_openbsd_use(const char *root, const char *game_dir, const char *shot);
void unixcheck_openbsd_use(const char *root, const char *game_dir, const char *shot) {
    sandbox_unveil(root, "r");
    sandbox_unveil_dir(game_dir);
    sandbox_unveil_parent(shot);
    sandbox_lock(0);
    sandbox_lock(1);
    sandbox_lock_server();
    sandbox_lock_fetch();
}
