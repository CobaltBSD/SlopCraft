/* Stub <sys/ioctl.h>.  Windows has no such header; everything that includes it here is Unix-only code being
 * type-checked, and all it needs is the prototype. */
#ifndef STUB_SYS_IOCTL_H
#define STUB_SYS_IOCTL_H
int ioctl(int fd, unsigned long request, ...);
#endif
