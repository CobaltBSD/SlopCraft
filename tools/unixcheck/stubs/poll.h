/* Stub <poll.h> for type-checking Unix code on Windows: src/platform_tty.c polls stdin before reading it
 * (check_tty.c). The layout is POSIX's; the values are placeholders. */
#ifndef STUB_POLL_H
#define STUB_POLL_H
typedef unsigned int nfds_t;
struct pollfd { int fd; short events, revents; };
#define POLLIN 0x0001
int poll(struct pollfd *fds, nfds_t nfds, int timeout);
#endif
