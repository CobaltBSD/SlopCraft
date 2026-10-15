/* Stub <termios.h>, with the TIOCGWINSZ bits of <sys/ioctl.h>, for type-checking the Unix branch of
 * src/platform_tty.c on Windows (check_tty.c). Values are placeholders; only the names and types matter. */
#ifndef STUB_TERMIOS_H
#define STUB_TERMIOS_H
typedef unsigned int tcflag_t;
typedef unsigned char cc_t;
struct termios { tcflag_t c_iflag, c_oflag, c_cflag, c_lflag; cc_t c_cc[20]; };
enum { IXON = 1, ICRNL = 2, BRKINT = 4, INPCK = 8, ISTRIP = 16, OPOST = 1, ECHO = 1, ICANON = 2, IEXTEN = 4,
       ISIG = 8, VMIN = 6, VTIME = 5, TCSAFLUSH = 2 };
int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
struct winsize { unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel; };
#define TIOCGWINSZ 0x5413
#endif
