/* tools/unixcheck/libc: declarations only (see README) */
#ifndef SC_STUB_UNISTD_H
#define SC_STUB_UNISTD_H
#include <sys/types.h>
#define _SC_NPROCESSORS_ONLN 84
#define _SC_PAGESIZE 30
#define _SC_PHYS_PAGES 85
long sysconf(int);
long syscall(long, ...);
int usleep(unsigned);
unsigned sleep(unsigned);
int close(int);
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
int unlink(const char *);
int access(const char *, int);
char *getcwd(char *, size_t);
pid_t getpid(void);
int isatty(int);
#endif
