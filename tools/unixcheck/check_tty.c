/* Syntax-checks the Unix branch of src/platform_tty.c - the terminal front end's termios input, the kitty keyboard
 * protocol, the X11 key state it loads with dlopen, SIGWINCH, and its side of the curses front end (the calls into
 * src/tty_curses.h) - on Windows. Same trick as check_x11.c: the real system headers are pulled in while _WIN32 is
 * still defined, then it is undefined and the file is compiled against the stub <termios.h>, <dlfcn.h> and
 * <poll.h>. mingw's <signal.h> has no sigaction, so the few POSIX signal names the file uses are declared here.
 *
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only -Isrc -Itools/unixcheck/stubs \
 *     tools/unixcheck/check_tty.c
 *   ... -DSC_STUB_NO_CURSES tools/unixcheck/check_tty.c     # a Unix build with TTY_CURSES=no, or no curses found
 *
 * src/tty_curses.c itself is check_tty_curses.c's. The Windows branch needs no check here: "make tty" on Windows
 * builds it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <dlfcn.h>
#include <poll.h>
struct sigaction { void (*sa_handler)(int); int sa_flags; };
int sigaction(int sig, const struct sigaction *act, struct sigaction *old);
#define SA_RESTART 0x10000000
#define SIGWINCH 28
#define SIGHUP 1
#define SIGQUIT 3
#define SIGPIPE 13
#define STDERR_FILENO 2
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 503
#endif
#undef _WIN32
#define SC_TTY 1   /* as every tty build passes it (Makefile): platform.h then declares tty_set_* */
#ifndef SC_STUB_NO_CURSES
#define SC_TTY_CURSES 1   /* as "make tty" passes it on Unix when tools/gen/curses.sh found a curses */
#endif
#include "../../src/platform_tty.c"
