/* Syntax-checks the Unix branches of src/memprofile.c on Windows: how the high memory profile asks the system how much
 * memory is available. By default the Linux / generic POSIX branch (/proc/meminfo's MemAvailable, sysconf's
 * _SC_AVPHYS_PAGES); with -DCHECK_OPENBSD the OpenBSD one (sysctl vm.uvmexp, behind pledge's "vminfo"), against the
 * stub <sys/sysctl.h> and <uvm/uvmexp.h>, which declare what that system's headers do and nothing more.
 *
 *   clang $F tools/unixcheck/check_memprofile.c
 *   clang $F -DCHECK_OPENBSD tools/unixcheck/check_memprofile.c
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>       /* mingw's refuses to be included once _WIN32 is gone */
#include <unistd.h>
#include <malloc.h>
/* <unistd.h> on Linux and the BSDs; mingw has none of it */
long sysconf(int name);
#define _SC_PAGESIZE 30
#define _SC_PHYS_PAGES 85
#define _SC_AVPHYS_PAGES 86
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
#undef _WIN32
#ifdef CHECK_OPENBSD
#define __OpenBSD__ 1
#endif

#include "../../src/memprofile.c"
