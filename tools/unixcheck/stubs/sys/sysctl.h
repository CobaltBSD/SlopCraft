/* unixcheck stub: OpenBSD's <sys/sysctl.h>, what src/memprofile.c uses of it */
#ifndef SC_STUB_SYS_SYSCTL_H
#define SC_STUB_SYS_SYSCTL_H
#include <stddef.h>
#define CTL_VM 2
#define VM_UVMEXP 4
int sysctl(const int *name, unsigned int namelen, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
#endif
