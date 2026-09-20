/* Stub of <sys/wait.h> (plus the unistd.h process calls mingw lacks) so the Xlib front end can be syntax-checked on
 * Windows. Declarations only. */
#ifndef STUB_SYS_WAIT_H
#define STUB_SYS_WAIT_H
#include <sys/types.h>
pid_t fork(void);
pid_t setsid(void);
pid_t waitpid(pid_t pid, int *status, int options);
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#endif
