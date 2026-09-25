/* Stub <sys/select.h>: select(2) and fd_set, used to wait for a DRM page-flip completion event.  Windows has
 * these only inside winsock2.h, which this cannot include without dragging the whole socket API in. */
#ifndef STUB_SYS_SELECT_H
#define STUB_SYS_SELECT_H
#include <sys/types.h>
#include <sys/time.h>

#ifndef FD_SETSIZE
#define FD_SETSIZE 1024
#endif

typedef struct stub_fd_set {
    unsigned long fds_bits[(FD_SETSIZE + 8 * sizeof(unsigned long) - 1) / (8 * sizeof(unsigned long))];
} stub_fd_set_t;
#define fd_set stub_fd_set_t

#define FD_ZERO(s) do { unsigned stub_i; for (stub_i = 0; stub_i < sizeof((s)->fds_bits) / sizeof((s)->fds_bits[0]); stub_i++) (s)->fds_bits[stub_i] = 0; } while (0)
#define FD_SET(d, s)   ((s)->fds_bits[(d) / (8 * sizeof(unsigned long))] |= (1UL << ((d) % (8 * sizeof(unsigned long)))))
#define FD_CLR(d, s)   ((s)->fds_bits[(d) / (8 * sizeof(unsigned long))] &= ~(1UL << ((d) % (8 * sizeof(unsigned long)))))
#define FD_ISSET(d, s) ((s)->fds_bits[(d) / (8 * sizeof(unsigned long))] & (1UL << ((d) % (8 * sizeof(unsigned long)))))

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout);
#endif
