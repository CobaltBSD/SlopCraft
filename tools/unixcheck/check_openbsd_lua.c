/* Syntax-checks the OpenBSD-only half of src/mod_lua.c - the SIGILL guard around LuaJIT's first call, which is
 * what keeps a LuaJIT with no BTCFI landing pads from killing the client at startup (see the BTCFI section of
 * docs/manual/ch/02-building.tex).  That block is inside #ifdef __OpenBSD__ and would otherwise never be
 * compiled on this machine at all.
 *
 * Same trick as check_openbsd.c: pull the real system headers in while _WIN32 is still defined, then undefine
 * it and define __OpenBSD__.  <signal.h> and <setjmp.h> are included here first so that mod_lua.c's own
 * includes of them are no-ops, and the pieces OpenBSD has and mingw does not - sigaction(2) with SA_SIGINFO,
 * siginfo_t, sigsetjmp/siglongjmp, ILL_BTCFI - are declared below with that system's shapes.  A call written
 * against the wrong prototype is exactly the sort of mistake this file is for.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/deps/include \
 *         -DSC_HAVE_LUA tools/unixcheck/check_openbsd_lua.c
 *
 * It needs LuaJIT's headers, which on this machine come from "make deps" (tools/deps/include).  Without them
 * there is nothing to check and the file is simply not compiled.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <setjmp.h>
#include <signal.h>

#include <time.h>       /* util.h and sc_thread.h's: mingw's refuses to be included once _WIN32 is gone */
#undef _WIN32
#define __OpenBSD__ 1

/* <signal.h> on OpenBSD, for the parts mingw has no equivalent of. */
#ifndef SA_SIGINFO
#define SA_SIGINFO 0x0040
#endif
#define ILL_BTCFI 9                      /* <sys/siginfo.h>: IBT missing on indirect call */

typedef struct { unsigned int __bits[4]; } sc_sigset_t;
#define sigset_t sc_sigset_t

typedef struct {
    int si_signo;
    int si_code;
    int si_errno;
    void *si_addr;
} siginfo_t;

struct sigaction {
    union {
        void (*__sa_handler)(int);
        void (*__sa_sigaction)(int, siginfo_t *, void *);
    } __sigaction_u;
    sigset_t sa_mask;
    int sa_flags;
};
#define sa_handler   __sigaction_u.__sa_handler
#define sa_sigaction __sigaction_u.__sa_sigaction

int sigaction(int, const struct sigaction *, struct sigaction *);
int sigemptyset(sigset_t *);

/* sigsetjmp(3): a distinct buffer type from jmp_buf, and sigsetjmp is a macro on the real system. */
typedef long sigjmp_buf[16];
int sigsetjmp(sigjmp_buf, int);
void siglongjmp(sigjmp_buf, int);

#include "../../src/mod_lua.c"

/* The entry points mods.c calls, so the header is checked against the definitions as well. */
void unixcheck_openbsd_lua_use(void);
void unixcheck_openbsd_lua_use(void) {
    if (modlua_available() && modlua_open()) modlua_close();
}
