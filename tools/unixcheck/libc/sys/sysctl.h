/* tools/unixcheck/libc: declarations only (see README) */
#ifndef SC_STUB_SYS_SYSCTL_H
#define SC_STUB_SYS_SYSCTL_H
#include <stddef.h>
#define CTL_KERN 1
#define CTL_HW 6
#define CTL_MACHDEP 7
#define HW_MODEL 2
#if defined(__OpenBSD__)
int sysctl(const int *, unsigned int, void *, size_t *, void *, size_t);
#else
int sysctl(const int *, unsigned int, void *, size_t *, const void *, size_t);
#endif
#endif
