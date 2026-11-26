/* Syntax-checks the POSIX branches of portable files (directory listing, realpath, fork/exec) on Windows: the
 * system headers are pulled in while _WIN32 is still defined, then it is undefined for the source file itself. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <limits.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/wait.h>
char *realpath(const char *path, char *resolved);
#ifndef S_ISREG
#define S_ISREG(m) (((m) & 0170000) == 0100000)
#endif
#include <time.h>       /* util.h and sc_thread.h's: mingw's refuses to be included once _WIN32 is gone */
long sysconf(int name);     /* sc_thread.h's sc_cpu_count; mingw has neither */
#define _SC_NPROCESSORS_ONLN 503
#undef _WIN32
#include "../../src/assets.c"
