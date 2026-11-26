/* Syntax-checks src/tty_curses.c - the terminal front end's curses half - on Windows, which has no curses. Same
 * trick as check_tty.c: the real system headers are pulled in while _WIN32 is still defined, then it is undefined
 * and the file is compiled against the stub <curses.h>, <term.h> and <langinfo.h>. mingw has no setenv, so it is
 * declared here with POSIX's prototype.
 *
 * Three times, once for each kind of curses the file has to build against (the stub's header says what differs):
 *
 *   F='-std=c99 -Wall -Wextra -Wno-unused-parameter -Wmissing-prototypes -fsyntax-only -Isrc -Itools/unixcheck/stubs'
 *   clang $F tools/unixcheck/check_tty_curses.c                     # ncurses 6: Linux, FreeBSD, pkgsrc
 *   clang $F -DSC_STUB_CURSES=5 tools/unixcheck/check_tty_curses.c  # ncurses 5.7: OpenBSD's base libcurses
 *   clang $F -DSC_STUB_CURSES=0 tools/unixcheck/check_tty_curses.c  # an X/Open curses: NetBSD's base libcurses
 *
 * src/platform_tty.c's calls into it are checked by check_tty.c, which defines SC_TTY_CURSES too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>
#include <wchar.h>
#include <unistd.h>
int setenv(const char *name, const char *value, int overwrite);
#undef _WIN32
#define SC_TTY_CURSES 1     /* as "make tty" passes it when tools/gen/curses.sh found a curses */
#include "../../src/tty_curses.c"
