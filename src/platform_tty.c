/* platform_tty.c - the platform layer for a terminal: the game drawn as text, with no display server anywhere.
 *
 * This is the fourth implementation of src/platform.h, beside platform_win32.c (WGL), platform_x11.c (Xlib + GLX)
 * and platform_headless.c. Like the headless one it opens no window and needs no DISPLAY; unlike it, there is a
 * picture. The GL under it draws into an ordinary RGBA framebuffer rather than onto a surface - src/gl_egl.c,
 * which is a real OpenGL through EGL with no window system at all and what a build prefers, or src/gl_soft.c,
 * this tree's own rasteriser and what a build with no EGL (always Windows) falls back to; the contract between
 * the two is src/gl_fb.h and nothing in this file knows which one it got. This file prints that framebuffer to
 * stdout as ANSI colour, reads the keyboard and the mouse from the terminal, and puts the terminal back the way
 * it found it on the way out - including when the process is killed or crashes.
 *
 * Why no curses and no libcaca. What this needs from a terminal is: the size, raw input, and colour runs written
 * to stdout. termios and TIOCGWINSZ give the first two in about eighty lines, and the third is a printf. curses
 * would help with neither the 24-bit colour (it models colour as a small palette of pairs, which is the wrong
 * shape for a per-pixel image) nor the half-block trick; libcaca would do the dithering, but the tree has no
 * third-party code in it at all, vendoring a library to emit escape sequences is a poor trade, and libcaca's own
 * output is a colour-quantised approximation of what is written directly here. Neither is installed on the
 * machine this was written on, so neither could have been tested either.
 *
 * The picture. A terminal cell is about twice as tall as it is wide, so one cell carries two stacked pixels:
 * U+2580 UPPER HALF BLOCK painted with the upper pixel as the foreground colour and the lower pixel as the
 * background. That is the best a text terminal offers, and it makes the pixel grid square. Three modes:
 *
 *   truecolor  SGR 38;2;r;g;b and 48;2;r;g;b - exact colours. Chosen when COLORTERM says truecolor or 24bit,
 *              and on Windows, where the console has had 24-bit SGR since Windows 10 1703.
 *   256        the xterm 6x6x6 cube plus the 24-step grey ramp, nearest match. Chosen when TERM mentions 256color.
 *   ascii      " .:-=+*#%@" by luminance, one character a cell, no colour at all. The fallback, and what you get
 *              with --tty-mode ascii or TERM=dumb.
 *
 * Resolution. The frame is not rasterised at the terminal's size. Minecraft's GUI is laid out in pixels and its
 * scale factor cannot go below 1, so a screen smaller than 320x240 does not shrink the interface, it crops it: at
 * the 100x58 pixels a default terminal comes to, a main-menu button alone (200 wide) runs off the edge and all
 * that lands in the frame is the top-left corner of the menu. So the game renders into a logical framebuffer of
 * its own, and that framebuffer is box-filtered down onto the cell grid when it is presented, letterboxed rather
 * than stretched. A cell is about twice as tall as it is wide and the half-block trick already puts two pixels in
 * one, so a grid pixel is square and the letterboxing is the ordinary kind; in ascii mode a grid pixel is a whole
 * cell and counts as twice as tall.
 *
 * How big that framebuffer is, by default: 320x240 - the smallest the GUI is laid out for - widened to the shape
 * of the terminal, so that the picture fills the cells instead of being letterboxed, and never below the grid's
 * own resolution. A hundred-odd columns comes to about 400x240. --tty-render WxH asks for another size, and
 * 854x480, the windowed client's, is the prettiest downscale there is - but it is five times the pixels, and this
 * rasteriser is in software: measured on one world, 10 frames a second at 401x240 against 2 at 854x480, for a
 * difference the box filter all but erases. --width and --height are still ignored here.
 *
 * The game is never told the grid's size: plat_get_size and every screenshot are the logical framebuffer, which
 * is fixed for the life of the process - a terminal resize rebuilds the scaler and nothing else, because a GUI
 * screen that re-laid itself out on every cell of window drag would be far worse than a letterbox. Mouse reports
 * arrive in whole cells and are mapped back through the same scaling, to the logical pixel under the centre of
 * the region that cell covers.
 *
 * The size of the grid. TIOCGWINSZ on Unix, GetConsoleScreenBufferInfo on a real Windows console. Neither answers
 * over a pseudo-terminal - Git Bash / MinTTY, and the terminal panes of editors, are pipes rather than consoles -
 * so there the cursor-position report does it instead: park the cursor past the bottom right, where the terminal
 * clamps it to the last cell, ask for it back with ESC[6n and read the row and column out of the reply. COLUMNS
 * and LINES are tried after that, and --tty-size overrides all of it. Which one answered is in the log. A pty is
 * re-asked once a second, which is how the picture follows a window that has neither SIGWINCH nor a console
 * resize event.
 *
 * Only the cells that changed since the last frame are written, each run preceded by one cursor move, and a colour
 * is only re-stated when it differs from the last one emitted - a full 200x50 frame is 200 kB of escape sequences
 * and almost none of it changes between two frames.
 *
 * Logging. The client logs to stderr, and stderr is the same terminal the picture is on. So when stderr is a
 * terminal it is redirected to a file (SC_TTY_LOG, default slopcraft-tty.log in the working directory) before the
 * alternate screen is entered, and the path is printed on the way in and on the way out. Redirect stderr yourself
 * and this file leaves it alone.
 *
 * Input. On Unix the terminal is put in raw mode and stdin is parsed as VT sequences: the printable characters,
 * the control characters, the arrow / navigation / function keys with their xterm modifier parameter, and SGR 1006
 * mouse reports (any-motion tracking, so looking around works). A terminal sends no key-up event, so a key is
 * released by this file after TTY_KEY_HOLD_MS without another report of it; auto-repeat keeps a held key down.
 * On Windows the console input records are read instead, which do carry key-up and the real modifier state, so
 * there the keyboard behaves exactly as it does in the windowed build. ENABLE_VIRTUAL_TERMINAL_INPUT would turn
 * those records back into the VT sequences the Unix path parses, i.e. throw that away, so only the output half of
 * virtual terminal processing is enabled. Over a Windows pseudo-terminal there is no console and therefore no
 * record to read, so the VT parser runs there too, on the bytes coming up the pipe.
 *
 * Not possible in a terminal, and not pretended: the pointer cannot be hidden, warped or confined, so a grab only
 * switches this file to relative motion; there is no fullscreen and nothing to vsync to; and a terminal has no
 * system clipboard, so the clipboard is a buffer inside this process, as in the headless build. */

#include "platform.h"
#include "gl_fb.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <signal.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601          /* GetFileInformationByHandleEx, for telling a pty pipe from any other pipe */
#endif
#include <windows.h>
#include <io.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#endif

enum { TTY_MODE_AUTO, TTY_MODE_TRUECOLOR, TTY_MODE_256, TTY_MODE_ASCII };
enum { TTY_KEY_HOLD_MS = 220 };          /* how long a Unix key stays down without another report */
enum { EVQ_SIZE = 512 };
enum { DEF_COLS = 100, DEF_ROWS = 30 };  /* when the size cannot be asked for at all */
enum { TTY_MIN_W = 320, TTY_MIN_H = 240 };   /* the smallest screen the vanilla GUI is laid out for */
enum { TTY_MAX_W = 3840, TTY_MAX_H = 2160 };
enum { SZ_DEFAULT, SZ_OPTION, SZ_NATIVE, SZ_CPR, SZ_ENV };   /* what answered the question "how big is the grid" */

typedef struct { unsigned char top[3], bot[3]; unsigned char ch; } Cell;

static struct {
    int inited;
    int mode;                   /* TTY_MODE_* after detection; never AUTO once inited */
    int forced_mode;            /* what --tty-mode asked for, TTY_MODE_AUTO when it did not */
    int forced_cols, forced_rows;
    int cols, rows;             /* terminal cells */
    int width, height;          /* the logical framebuffer: what the game renders into, and all it ever sees */
    int pix_w, pix_h;           /* the grid in pixels: cols x rows*2 (cols x rows in ascii mode) */
    int dst_x, dst_y, dst_w, dst_h;   /* the letterboxed picture inside that grid */
    unsigned char *scaled;      /* pix_w x pix_h RGB: the logical framebuffer box-filtered onto the grid */
    int size_source;            /* SZ_*: which of the four ways gave the cell count */
    double size_checked;        /* when a pty was last re-asked for its size */
    int is_pty;                 /* output is a pseudo-terminal: no console API, so the CPR answers instead */
    int use_vt_input;           /* parse stdin as VT sequences (every Unix terminal, and a Windows pty) */
    int out_is_tty, in_is_tty;
    Cell *prev;                 /* what the terminal currently shows, for the per-cell diff */
    int prev_valid;
    char *buf;                  /* the escape sequences for one frame */
    size_t buf_len, buf_cap;
    FILE *log_file;
    char log_path[512];

    Event queue[EVQ_SIZE];
    int q_head, q_count;
    unsigned char keys[KEY_COUNT];
    double key_time[KEY_COUNT];             /* Unix: when the key was last reported */
    unsigned char buttons[MOUSE_BUTTONS];
    int mouse_x, mouse_y, dx, dy, have_mouse;
    int grabbed, focused;
    char *clip;
    unsigned char in[256];                  /* partial VT sequence carried between polls */
    int in_len;
} T;

/* ============================================================ terminal setup and restore */

#ifdef _WIN32
static DWORD g_in_mode_saved, g_out_mode_saved;
static int g_modes_saved;
#else
static struct termios g_termios_saved;
static int g_termios_saved_ok;
static volatile sig_atomic_t g_winch;
static void on_winch(int sig) { (void)sig; g_winch = 1; }
#endif

static int g_raw_active, g_screen_active;

static void tty_write(const char *s, size_t n) {
    if (n) fwrite(s, 1, n, stdout);
}

static void tty_puts(const char *s) { tty_write(s, strlen(s)); }

/* Everything this file did to the terminal, undone, in the order that leaves it usable even if only some of it
 * ever happened. Safe to call twice. It is reached from a signal handler as well, where stdio is not strictly
 * async-signal-safe; a terminal left in raw mode with the mouse reporting is the worse outcome of the two, and
 * this is what every program that restores a terminal on a signal does. */
static void tty_restore(void) {
    if (g_screen_active) {
        tty_puts("\x1b[?1003l\x1b[?1006l");   /* mouse reporting off */
        tty_puts("\x1b[0m\x1b[?25h\x1b[?7h"); /* attributes, cursor, auto-wrap */
        tty_puts("\x1b[?1049l");              /* leave the alternate screen */
        fflush(stdout);
        g_screen_active = 0;
    }
    if (g_raw_active) {
#ifdef _WIN32
        if (g_modes_saved) {
            SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), g_in_mode_saved);
            SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), g_out_mode_saved);
        }
#else
        if (g_termios_saved_ok) tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_termios_saved);
#endif
        g_raw_active = 0;
    }
}

static void tty_fatal_signal(int sig) {
    tty_restore();
    if (T.log_path[0]) {
        fputs("slopcraft-tty: terminal restored after signal; the log is in ", stdout);
        fputs(T.log_path, stdout);
        fputc('\n', stdout);
        fflush(stdout);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void tty_install_handlers(void) {
    atexit(tty_restore);
    signal(SIGINT, tty_fatal_signal);
    signal(SIGTERM, tty_fatal_signal);
    signal(SIGSEGV, tty_fatal_signal);
    signal(SIGABRT, tty_fatal_signal);
    signal(SIGFPE, tty_fatal_signal);
    signal(SIGILL, tty_fatal_signal);
#ifndef _WIN32
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);
    signal(SIGHUP, tty_fatal_signal);
    signal(SIGQUIT, tty_fatal_signal);
    signal(SIGPIPE, SIG_IGN);
#endif
}

#ifndef _WIN32
static int env_has(const char *name, const char *needle) {
    const char *v = getenv(name);
    return v && strstr(v, needle) != NULL;
}
#endif

static int tty_detect_mode(void) {
    const char *term = getenv("TERM");
    if (T.forced_mode != TTY_MODE_AUTO) return T.forced_mode;
    if (term && (!strcmp(term, "dumb") || !*term)) return TTY_MODE_ASCII;
#ifdef _WIN32
    /* The Windows console (and Windows Terminal) has taken 24-bit SGR since 1703; if virtual terminal processing
     * could be turned on at all, it understands them. When it could not, nothing below works either. */
    return TTY_MODE_TRUECOLOR;
#else
    if (env_has("COLORTERM", "truecolor") || env_has("COLORTERM", "24bit")) return TTY_MODE_TRUECOLOR;
    if (term && strstr(term, "256color")) return TTY_MODE_256;
    if (term && (strstr(term, "xterm") || strstr(term, "screen") || strstr(term, "tmux"))) return TTY_MODE_256;
    return TTY_MODE_ASCII;
#endif
}

#ifdef _WIN32
/* Is this standard handle a pseudo-terminal rather than a console or a plain file? MSYS2 (Git Bash, MinTTY) and
 * Cygwin implement a pty as a named pipe called \...\msys-<id>-ptyN-{to,from}-master, and so does anything that
 * runs a shell inside a pane of its own. Every console call fails on one, but the far end is a terminal and
 * understands everything this file writes - it just has to be asked for its size a different way. A pipe that is
 * not a pty (a capture into a file, a program reading the escape sequences) must not be mistaken for one, or a
 * redirected run would sit waiting for a reply that is never coming and write the query into the capture. */
static int handle_is_pty(DWORD which) {
    HANDLE h = GetStdHandle(which);
    char buf[sizeof(FILE_NAME_INFO) + MAX_PATH * sizeof(WCHAR)];
    FILE_NAME_INFO *fni = (FILE_NAME_INFO *)buf;
    char name[MAX_PATH + 1];
    DWORD n, i;
    if (h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_PIPE) return 0;
    memset(buf, 0, sizeof buf);
    if (!GetFileInformationByHandleEx(h, FileNameInfo, fni, sizeof buf)) return 0;
    n = fni->FileNameLength / (DWORD)sizeof(WCHAR);
    if (n > MAX_PATH) n = MAX_PATH;
    for (i = 0; i < n; i++) {
        WCHAR c = fni->FileName[i];
        name[i] = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : (c < 128 ? c : '?'));
    }
    name[n] = 0;
    if (!strstr(name, "-pty")) return 0;
    return strstr(name, "msys-") != NULL || strstr(name, "cygwin-") != NULL;
}
#endif

/* The client logs to stderr; stderr is this terminal. Move it out of the way unless the caller already did. */
static void tty_redirect_log(void) {
    const char *path = getenv("SC_TTY_LOG");
    int is_tty;
#ifdef _WIN32
    is_tty = _isatty(_fileno(stderr)) || handle_is_pty(STD_ERROR_HANDLE);
#else
    is_tty = isatty(STDERR_FILENO);
#endif
    if (!is_tty) return;
    if (!path || !*path) path = "slopcraft-tty.log";
    snprintf(T.log_path, sizeof T.log_path, "%s", path);
    T.log_file = freopen(T.log_path, "w", stderr);
    if (!T.log_file) T.log_path[0] = 0;
}

static void tty_raw_on(void) {
#ifdef _WIN32
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE), hout = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD in_mode = 0, out_mode = 0;
    if (GetConsoleMode(hin, &in_mode) && GetConsoleMode(hout, &out_mode)) {
        g_in_mode_saved = in_mode;
        g_out_mode_saved = out_mode;
        g_modes_saved = 1;
        /* Window and mouse records, no line editing, no echo, no quick-edit stealing the mouse. The key records
         * are left as records (no ENABLE_VIRTUAL_TERMINAL_INPUT): they carry key-up and the modifier state. */
        DWORD want_in = ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS;
        SetConsoleMode(hin, want_in);
        SetConsoleMode(hout, out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT);
        g_raw_active = 1;
    }
#else
    struct termios raw;
    if (!T.in_is_tty) return;
    if (tcgetattr(STDIN_FILENO, &g_termios_saved) != 0) return;
    g_termios_saved_ok = 1;
    raw = g_termios_saved;
    raw.c_iflag &= (tcflag_t)~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return;
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL, 0) | O_NONBLOCK);
    g_raw_active = 1;
#endif
}

/* ============================================================ sizes: the grid, and the logical framebuffer
 *
 * Two sizes, and keeping them apart is the whole of this file's geometry. The logical size is what the game
 * renders into and the only one it is ever told about; the grid is how many cells the terminal has. The picture
 * is scaled from the first onto the second at presentation time. */

static double now_seconds(void);

static const char *size_source_name(int s) {
    switch (s) {
    case SZ_OPTION: return "--tty-size";
#ifdef _WIN32
    case SZ_NATIVE: return "GetConsoleScreenBufferInfo";
#else
    case SZ_NATIVE: return "TIOCGWINSZ";
#endif
    case SZ_CPR:    return "the cursor-position report";
    case SZ_ENV:    return "COLUMNS/LINES";
    default:        return "the built-in default";
    }
}

/* Bytes straight off the terminal, without blocking. This is both the input parser's reader and the one the
 * cursor-position report is read with, so that the two can never fight over stdin. */
static int tty_raw_read(unsigned char *buf, int max) {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD avail = 0, got = 0;
    if (h == INVALID_HANDLE_VALUE || max <= 0) return 0;
    /* A console handle is not a pipe and fails here, which is right: that path reads input records instead. */
    if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) || !avail) return 0;
    if (avail > (DWORD)max) avail = (DWORD)max;
    if (!ReadFile(h, buf, avail, &got, NULL)) return 0;
    return (int)got;
#else
    ssize_t got;
    if (max <= 0) return 0;
    got = read(STDIN_FILENO, buf, (size_t)max);
    return got > 0 ? (int)got : 0;
#endif
}

/* Input bytes that were read but are not ours, handed to the VT parser's buffer. */
static void tty_stash(const unsigned char *p, int n) {
    int room = (int)sizeof T.in - T.in_len;
    if (n > room) n = room;
    if (n <= 0) return;
    memcpy(T.in + T.in_len, p, (size_t)n);
    T.in_len += n;
}

/* The cursor-position report: the size a pseudo-terminal can still be asked for, since no ioctl and no console
 * call reaches the far end of a pipe. Park the cursor past the bottom right corner, where every terminal clamps
 * it to the last cell, ask where it ended up and put it back. A keystroke can arrive in the middle of the reply,
 * so whatever is not the reply is stashed for the parser rather than dropped. */
static int tty_query_cpr(int *cols, int *rows) {
    unsigned char buf[128];
    int have = 0;
    if (!T.is_pty || !T.in_is_tty) return 0;
    tty_puts("\x1b[s\x1b[999;999H\x1b[6n\x1b[u");
    fflush(stdout);
    for (int tries = 0; tries < 100 && have < (int)sizeof buf; tries++) {
        int n = tty_raw_read(buf + have, (int)sizeof buf - have);
        if (n <= 0) { plat_sleep_ms(2); continue; }
        have += n;
        if (memchr(buf, 'R', (size_t)have)) break;
    }
    for (int i = 0; i + 5 < have; i++) {
        int r = 0, c = 0, j;
        if (buf[i] != 0x1b || buf[i + 1] != '[') continue;
        for (j = i + 2; j < have && buf[j] >= '0' && buf[j] <= '9'; j++) r = r * 10 + (buf[j] - '0');
        if (j >= have || buf[j] != ';') continue;
        for (j++; j < have && buf[j] >= '0' && buf[j] <= '9'; j++) c = c * 10 + (buf[j] - '0');
        if (j >= have || buf[j] != 'R') continue;
        tty_stash(buf, i);
        tty_stash(buf + j + 1, have - j - 1);
        if (c <= 0 || r <= 0) return 0;
        *cols = c;
        *rows = r;
        return 1;
    }
    tty_stash(buf, have);
    return 0;
}

static int tty_query_native(int *cols, int *rows) {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(h, &csbi)) {
        int c = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        int r = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
        if (c > 0 && r > 0) { *cols = c; *rows = r; return 1; }
    }
#else
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
        return 1;
    }
#endif
    return 0;
}

/* Every shell that knows the size exports these; a pty that answers neither the ioctl nor the CPR still usually
 * has them, and they cost nothing to look at. */
static int tty_query_env(int *cols, int *rows) {
    const char *c = getenv("COLUMNS"), *r = getenv("LINES");
    int cv = c ? atoi(c) : 0, rv = r ? atoi(r) : 0;
    if (cv < 8 || rv < 4) return 0;
    *cols = cv;
    *rows = rv;
    return 1;
}

static void tty_query_size(int *cols, int *rows, int *source) {
    int c = DEF_COLS, r = DEF_ROWS;
    if (T.forced_cols > 0 && T.forced_rows > 0) {
        *cols = T.forced_cols;
        *rows = T.forced_rows;
        *source = SZ_OPTION;
        return;
    }
    if (tty_query_native(&c, &r)) *source = SZ_NATIVE;
    else if (tty_query_cpr(&c, &r)) *source = SZ_CPR;
    else if (tty_query_env(&c, &r)) *source = SZ_ENV;
    else *source = SZ_DEFAULT;
    *cols = c;
    *rows = r;
}

/* Where the picture sits on the grid: the logical framebuffer scaled to fit, letterboxed, centred. A grid pixel
 * is square in the half-block modes (two of them to a cell) and twice as tall as it is wide in ascii mode (one to
 * a cell), which is the only difference between the modes here. */
static void tty_layout(void) {
    int vunits = T.mode == TTY_MODE_ASCII ? 2 : 1;      /* square-pixel units one grid row is worth */
    long dw, dh;
    dw = T.pix_w;
    dh = (long)dw * T.height / ((long)T.width * vunits);
    if (dh > T.pix_h) {
        dh = T.pix_h;
        dw = (long)dh * vunits * T.width / T.height;
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (dw > T.pix_w) dw = T.pix_w;
    T.dst_w = (int)dw;
    T.dst_h = (int)dh;
    T.dst_x = (T.pix_w - T.dst_w) / 2;
    T.dst_y = (T.pix_h - T.dst_h) / 2;
}

/* The default logical size: the smallest screen the vanilla GUI is laid out for, stretched to the shape of the
 * terminal so that the picture fills the cells rather than sitting between two letterbox bars, and never below
 * what the grid can actually show. This is as cheap as a correct picture gets, which matters when the rasteriser
 * is software and every pixel is the CPU's; --tty-render buys a smoother downscale with CPU time. */
static void tty_default_logical(int *w, int *h) {
    int vunits = T.mode == TTY_MODE_ASCII ? 2 : 1;
    double aspect = (double)T.pix_w / ((double)T.pix_h * vunits);
    int lh = T.pix_h < TTY_MIN_H ? TTY_MIN_H : T.pix_h;
    int lw = (int)((double)lh * aspect + 0.5);
    if (lw < TTY_MIN_W) lw = TTY_MIN_W;
    if (lw > TTY_MAX_W) lw = TTY_MAX_W;
    *w = lw;
    *h = lh;
}

/* The logical framebuffer. Set once, at startup: a terminal resize must not move it, or every GUI screen would
 * re-lay itself out whenever the window changed by a cell. */
static void tty_apply_logical(int w, int h) {
    if (w < TTY_MIN_W) w = TTY_MIN_W;
    if (h < TTY_MIN_H) h = TTY_MIN_H;
    if (w > TTY_MAX_W) w = TTY_MAX_W;
    if (h > TTY_MAX_H) h = TTY_MAX_H;
    T.width = w;
    T.height = h;
    glfb_resize(w, h);
}

/* How many cells there are, and what that is in grid pixels. Nothing is allocated and nothing is laid out here,
 * because the default logical size is derived from this and has to be known before either. Returns 1 when the
 * cell count changed. The last row is left alone: writing its rightmost cell scrolls some terminals even with
 * auto-wrap off. */
static int tty_measure_grid(void) {
    int cols, rows, source = SZ_DEFAULT;
    tty_query_size(&cols, &rows, &source);
    if (rows > 1) rows--;
    if (cols < 8) cols = 8;
    if (rows < 4) rows = 4;
    T.size_source = source;
    if (cols == T.cols && rows == T.rows) return 0;
    T.cols = cols;
    T.rows = rows;
    T.pix_w = cols;
    T.pix_h = T.mode == TTY_MODE_ASCII ? rows : rows * 2;
    return 1;
}

/* The grid, and everything sized from it. Returns 1 when anything was rebuilt. */
static int tty_apply_grid(void) {
    if (!tty_measure_grid() && T.prev && T.scaled) return 0;
    tty_layout();
    free(T.prev);
    T.prev = (Cell *)calloc((size_t)T.cols * (size_t)T.rows, sizeof(Cell));
    T.prev_valid = 0;
    free(T.scaled);
    T.scaled = (unsigned char *)calloc((size_t)T.pix_w * (size_t)T.pix_h, 3);
    return 1;
}

/* A resize is entirely this file's business: the scaler is rebuilt and the screen cleared, and the game is not
 * told anything, because as far as it is concerned nothing moved. */
static void tty_resized(void) {
    if (!tty_apply_grid()) return;
    log_info("platform: terminal now %dx%d cells (%s); picture %dx%d at (%d,%d) of %dx%d grid pixels",
             T.cols, T.rows, size_source_name(T.size_source), T.dst_w, T.dst_h, T.dst_x, T.dst_y, T.pix_w, T.pix_h);
    if (g_screen_active) { tty_puts("\x1b[2J"); fflush(stdout); }
}

/* A terminal reports whole cells. The pointer goes to the logical pixel under the centre of the region that cell
 * covers, back through the same scaling the picture went through - without this the GUI is clicked in one space
 * and drawn in another. */
static void cell_to_logical(int c, int r, int *lx, int *ly) {
    int vunits = T.mode == TTY_MODE_ASCII ? 1 : 2;      /* grid pixels a cell is tall */
    double gx = (double)c + 0.5;
    double gy = (double)(r * vunits) + (double)vunits * 0.5;
    double x = (gx - T.dst_x) * (double)T.width / (double)(T.dst_w > 0 ? T.dst_w : 1);
    double y = (gy - T.dst_y) * (double)T.height / (double)(T.dst_h > 0 ? T.dst_h : 1);
    int ix = (int)x, iy = (int)y;
    if (ix < 0) ix = 0;
    if (ix > T.width - 1) ix = T.width - 1;
    if (iy < 0) iy = 0;
    if (iy > T.height - 1) iy = T.height - 1;
    *lx = ix;
    *ly = iy;
}

/* One cell's worth of logical pixels, for the keys that stand in for a pointer the terminal cannot move. */
static int look_step(int cells, int logical, int dst) {
    int s = cells * logical / (dst > 0 ? dst : 1);
    return s > 0 ? s : 1;
}

/* ============================================================ the frame buffer -> escape sequences */

static void ob_reserve(size_t extra) {
    if (T.buf_len + extra <= T.buf_cap) return;
    T.buf_cap = T.buf_cap ? T.buf_cap * 2 : 65536;
    while (T.buf_len + extra > T.buf_cap) T.buf_cap *= 2;
    T.buf = (char *)xrealloc(T.buf, T.buf_cap);
}

static void ob_put(const char *s, size_t n) {
    ob_reserve(n);
    memcpy(T.buf + T.buf_len, s, n);
    T.buf_len += n;
}

static void ob_num(int v) {
    char tmp[12];
    int n = 0;
    if (v < 0) v = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    ob_reserve((size_t)n);
    while (n) T.buf[T.buf_len++] = tmp[--n];
}

/* The xterm 256-colour index nearest to an RGB triple: the 6x6x6 cube or the 24-step grey ramp, whichever is
 * closer in plain squared distance. */
static int rgb256(const unsigned char c[3]) {
    static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
    int best = 16, bestd = 1 << 30;
    for (int r = 0; r < 6; r++)
        for (int g = 0; g < 6; g++)
            for (int b = 0; b < 6; b++) {
                int dr = lv[r] - c[0], dg = lv[g] - c[1], db = lv[b] - c[2];
                int d = dr * dr + dg * dg + db * db;
                if (d < bestd) { bestd = d; best = 16 + r * 36 + g * 6 + b; }
            }
    for (int i = 0; i < 24; i++) {
        int v = 8 + i * 10;
        int dr = v - c[0], dg = v - c[1], db = v - c[2];
        int d = dr * dr + dg * dg + db * db;
        if (d < bestd) { bestd = d; best = 232 + i; }
    }
    return best;
}

static void ob_color(const unsigned char c[3], int background) {
    if (T.mode == TTY_MODE_256) {
        ob_put(background ? "\x1b[48;5;" : "\x1b[38;5;", 7);
        ob_num(rgb256(c));
    } else {
        ob_put(background ? "\x1b[48;2;" : "\x1b[38;2;", 7);
        ob_num(c[0]); ob_put(";", 1);
        ob_num(c[1]); ob_put(";", 1);
        ob_num(c[2]);
    }
    ob_put("m", 1);
}

static unsigned char shade_char(const unsigned char c[3]) {
    static const char ramp[] = " .:-=+*#%@";
    int l = (c[0] * 30 + c[1] * 59 + c[2] * 11) / 100;
    int i = l * ((int)sizeof ramp - 2) / 255;
    return (unsigned char)ramp[i];
}

/* The box filter: every logical pixel that falls inside a grid pixel, averaged. At these ratios - 854 across down
 * to a hundred-odd cells - point sampling throws away most of the font and all of the thin lines, where averaging
 * keeps them as grey; and it costs one pass over the framebuffer, which is nothing beside rasterising it. The
 * letterbox bars are the memset. */
static void tty_downscale(const uint8_t *fb) {
    memset(T.scaled, 0, (size_t)T.pix_w * (size_t)T.pix_h * 3);
    for (int dy = 0; dy < T.dst_h; dy++) {
        int sy0 = (int)((long)dy * T.height / T.dst_h);
        int sy1 = (int)((long)(dy + 1) * T.height / T.dst_h);
        unsigned char *drow = T.scaled + ((size_t)(T.dst_y + dy) * (size_t)T.pix_w + (size_t)T.dst_x) * 3;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > T.height) sy1 = T.height;
        for (int dx = 0; dx < T.dst_w; dx++) {
            int sx0 = (int)((long)dx * T.width / T.dst_w);
            int sx1 = (int)((long)(dx + 1) * T.width / T.dst_w);
            unsigned r = 0, g = 0, b = 0, n = 0;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > T.width) sx1 = T.width;
            for (int sy = sy0; sy < sy1; sy++) {
                /* row 0 of a GL framebuffer is the bottom one */
                const uint8_t *p = fb + ((size_t)(T.height - 1 - sy) * (size_t)T.width + (size_t)sx0) * 4;
                for (int sx = sx0; sx < sx1; sx++, p += 4) { r += p[0]; g += p[1]; b += p[2]; n++; }
            }
            drow[dx * 3 + 0] = (unsigned char)(r / n);
            drow[dx * 3 + 1] = (unsigned char)(g / n);
            drow[dx * 3 + 2] = (unsigned char)(b / n);
        }
    }
}

/* Reads grid pixel (x, y_from_top) out of the downscaled picture. */
static void grid_pixel(int x, int y_top, unsigned char out[3]) {
    if (x < 0 || x >= T.pix_w || y_top < 0 || y_top >= T.pix_h) { out[0] = out[1] = out[2] = 0; return; }
    const unsigned char *p = T.scaled + ((size_t)y_top * (size_t)T.pix_w + (size_t)x) * 3;
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static void tty_present(void) {
    int fw, fh;
    const uint8_t *fb = glfb_pixels(&fw, &fh);
    int last_fg = -1, last_bg = -1;
    unsigned char fg[3] = { 0, 0, 0 }, bg[3] = { 0, 0, 0 };
    if (!fb || fw != T.width || fh != T.height || !T.prev || !T.scaled) return;
    tty_downscale(fb);
    T.buf_len = 0;
    ob_put("\x1b[H", 3);
    for (int r = 0; r < T.rows; r++) {
        int need_move = 1;
        for (int c = 0; c < T.cols; c++) {
            Cell cell;
            Cell *prev = &T.prev[(size_t)r * (size_t)T.cols + (size_t)c];
            memset(&cell, 0, sizeof cell);
            if (T.mode == TTY_MODE_ASCII) {
                grid_pixel(c, r, cell.top);
                cell.ch = shade_char(cell.top);
                memset(cell.top, 0, 3);
            } else {
                grid_pixel(c, r * 2, cell.top);
                grid_pixel(c, r * 2 + 1, cell.bot);
            }
            if (T.prev_valid && !memcmp(prev, &cell, sizeof cell)) { need_move = 1; continue; }
            *prev = cell;
            if (need_move) {
                ob_put("\x1b[", 2);
                ob_num(r + 1); ob_put(";", 1); ob_num(c + 1); ob_put("H", 1);
                need_move = 0;
                last_fg = last_bg = -1;
            }
            if (T.mode == TTY_MODE_ASCII) {
                ob_put((const char *)&cell.ch, 1);
                continue;
            }
            int fgk = cell.top[0] << 16 | cell.top[1] << 8 | cell.top[2];
            int bgk = cell.bot[0] << 16 | cell.bot[1] << 8 | cell.bot[2];
            if (fgk != last_fg) { memcpy(fg, cell.top, 3); ob_color(fg, 0); last_fg = fgk; }
            if (bgk != last_bg) { memcpy(bg, cell.bot, 3); ob_color(bg, 1); last_bg = bgk; }
            ob_put("\xe2\x96\x80", 3);     /* U+2580 UPPER HALF BLOCK */
        }
    }
    T.prev_valid = 1;
    ob_put("\x1b[0m", 4);
    tty_write(T.buf, T.buf_len);
    fflush(stdout);
}

/* ============================================================ the event queue */

static void push_event(const Event *e) {
    if (T.q_count >= EVQ_SIZE) return;
    T.queue[(T.q_head + T.q_count) % EVQ_SIZE] = *e;
    T.q_count++;
}

static void emit_key(int key, int down, int repeat) {
    Event e;
    if (key <= 0 || key >= KEY_COUNT) return;
    T.keys[key] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = key;
    e.repeat = down ? repeat : 0;
    e.focused = 1;
    push_event(&e);
}

static void emit_char(unsigned int cp) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_CHAR;
    e.chr = cp;
    e.focused = 1;
    push_event(&e);
}

static void emit_button(int button, int down, int x, int y) {
    Event e;
    if (button < 0 || button >= MOUSE_BUTTONS) return;
    T.buttons[button] = (unsigned char)(down ? 1 : 0);
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    e.x = x;
    e.y = y;
    e.focused = 1;
    push_event(&e);
}

static void emit_wheel(int notches) {
    Event e;
    memset(&e, 0, sizeof e);
    e.type = EV_MOUSE_WHEEL;
    e.wheel = notches;
    e.focused = 1;
    push_event(&e);
}

static void mouse_moved(int px, int py) {
    if (T.have_mouse) { T.dx += px - T.mouse_x; T.dy += py - T.mouse_y; }
    T.mouse_x = px;
    T.mouse_y = py;
    T.have_mouse = 1;
}

/* ============================================================ key tables */

/* ASCII -> LWJGL scancode, for the characters a terminal reports as themselves. 0 means "no key, character only". */
static int ascii_key(unsigned char c) {
    static const int digits[10] = { KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9 };
    static const int letters[26] = {
        KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
        KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
    };
    if (c >= 'a' && c <= 'z') return letters[c - 'a'];
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
    case ' ':  return KEY_SPACE;
    case '-': case '_': return KEY_MINUS;
    case '=': case '+': return KEY_EQUALS;
    case '[': case '{': return KEY_LBRACKET;
    case ']': case '}': return KEY_RBRACKET;
    case ';': case ':': return KEY_SEMICOLON;
    case '\'': case '"': return KEY_APOSTROPHE;
    case '`': case '~': return KEY_GRAVE;
    case '\\': case '|': return KEY_BACKSLASH;
    case ',': case '<': return KEY_COMMA;
    case '.': case '>': return KEY_PERIOD;
    case '/': case '?': return KEY_SLASH;
    case '*': return KEY_MULTIPLY;
    default: return 0;
    }
}

static int fkey(int n) {
    static const int f[12] = { KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
                               KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12 };
    return (n >= 1 && n <= 12) ? f[n - 1] : 0;
}

/* ============================================================ input: the VT parser
 *
 * Every Unix terminal, and a Windows pseudo-terminal, where there are no console input records to read because
 * there is no console - only a pipe with a terminal on the other end of it. */

/* An arrow key while the pointer is grabbed also turns the view: a terminal mouse reports whole cells, which is
 * far too coarse to aim with on its own. Four cells across, three down, in logical pixels. */
static void arrow_look(int key) {
    if (!T.grabbed) return;
    switch (key) {
    case KEY_LEFT:  T.dx -= look_step(4, T.width, T.dst_w); break;
    case KEY_RIGHT: T.dx += look_step(4, T.width, T.dst_w); break;
    case KEY_UP:    T.dy -= look_step(3, T.height, T.dst_h); break;
    case KEY_DOWN:  T.dy += look_step(3, T.height, T.dst_h); break;
    default: break;
    }
}

static void press(int key, int shift, int ctrl) {
    if (key <= 0) return;
    if (shift && !T.keys[KEY_LSHIFT]) emit_key(KEY_LSHIFT, 1, 0);
    if (ctrl && !T.keys[KEY_LCONTROL]) emit_key(KEY_LCONTROL, 1, 0);
    emit_key(key, 1, T.keys[key] ? 1 : 0);
    T.key_time[key] = now_seconds();
    if (shift) T.key_time[KEY_LSHIFT] = T.key_time[key];
    if (ctrl) T.key_time[KEY_LCONTROL] = T.key_time[key];
    arrow_look(key);
}

/* xterm's modifier parameter: 1 + 1*shift + 2*alt + 4*ctrl */
static void mods_of(int param, int *shift, int *ctrl) {
    int m = param > 0 ? param - 1 : 0;
    *shift = (m & 1) != 0;
    *ctrl = (m & 4) != 0;
}

/* Consumes one sequence from T.in starting at 0; returns how many bytes it took, or 0 when the buffer holds only
 * the start of a sequence and more input is needed. */
static int parse_one(void) {
    unsigned char *p = T.in;
    int n = T.in_len;
    if (n <= 0) return 0;
    if (p[0] != 0x1b) {
        unsigned char c = p[0];
        if (c == 0x0d || c == 0x0a) { press(KEY_RETURN, 0, 0); return 1; }
        if (c == 0x09) { press(KEY_TAB, 0, 0); return 1; }
        if (c == 0x7f || c == 0x08) { press(KEY_BACK, 0, 0); return 1; }
        if (c < 0x20) {                       /* Ctrl + letter */
            int key = ascii_key((unsigned char)('a' + c - 1));
            if (key) press(key, 0, 1);
            return 1;
        }
        press(ascii_key(c), c >= 'A' && c <= 'Z', 0);
        if (c >= 0x20 && c < 0x7f) emit_char(c);
        return 1;
    }
    if (n == 1) return 0;                     /* could be a lone ESC or the start of a sequence */
    if (p[1] == 'O' ) {
        if (n < 3) return 0;
        if (p[2] >= 'P' && p[2] <= 'S') { press(fkey(p[2] - 'P' + 1), 0, 0); return 3; }
        return 3;
    }
    if (p[1] != '[') {                        /* ESC then a character: Alt+key, treated as the bare key */
        press(ascii_key(p[1]), 0, 0);
        return 2;
    }
    /* CSI */
    int i = 2;
    if (i < n && p[i] == '<') {               /* SGR 1006 mouse: ESC [ < b ; x ; y M|m */
        int par[3] = { 0, 0, 0 }, np = 0;
        int j = i + 1;
        while (j < n && np < 3) {
            int v = 0, any = 0;
            while (j < n && p[j] >= '0' && p[j] <= '9') { v = v * 10 + (p[j] - '0'); j++; any = 1; }
            if (any) par[np++] = v;
            if (j < n && p[j] == ';') { j++; continue; }
            break;
        }
        if (j >= n) return 0;
        if (p[j] != 'M' && p[j] != 'm') return j + 1;
        int down = p[j] == 'M', b = par[0], px, py;
        cell_to_logical(par[1] - 1, par[2] - 1, &px, &py);
        mouse_moved(px, py);
        if (b & 64) {                          /* wheel */
            if (down) emit_wheel((b & 3) == 0 ? 1 : -1);
        } else if (!(b & 32)) {                /* a press or a release, not motion */
            int btn = b & 3;
            if (btn <= 2) emit_button(btn, down, px, py);
        }
        return j + 1;
    }
    int par[4] = { 0, 0, 0, 0 }, np = 0;
    while (i < n && np < 4) {
        int v = 0, any = 0;
        while (i < n && p[i] >= '0' && p[i] <= '9') { v = v * 10 + (p[i] - '0'); i++; any = 1; }
        if (any) par[np++] = v;
        if (i < n && p[i] == ';') { i++; continue; }
        break;
    }
    if (i >= n) return 0;
    int shift = 0, ctrl = 0, key = 0;
    mods_of(np >= 2 ? par[1] : 0, &shift, &ctrl);
    switch (p[i]) {
    case 'A': key = KEY_UP; break;
    case 'B': key = KEY_DOWN; break;
    case 'C': key = KEY_RIGHT; break;
    case 'D': key = KEY_LEFT; break;
    case 'H': key = KEY_HOME; break;
    case 'F': key = KEY_END; break;
    case 'Z': key = KEY_TAB; shift = 1; break;
    case '~':
        switch (par[0]) {
        case 1: case 7: key = KEY_HOME; break;
        case 2: key = KEY_INSERT; break;
        case 3: key = KEY_DELETE; break;
        case 4: case 8: key = KEY_END; break;
        case 5: key = KEY_PRIOR; break;
        case 6: key = KEY_NEXT; break;
        case 11: case 12: case 13: case 14: key = fkey(par[0] - 10); break;
        case 15: key = KEY_F5; break;
        case 17: case 18: case 19: case 20: case 21: key = fkey(par[0] - 11); break;
        case 23: case 24: key = fkey(par[0] - 12); break;
        default: break;
        }
        break;
    default: break;
    }
    if (key) press(key, shift, ctrl);
    return i + 1;
}

static void read_input_vt(void) {
    unsigned char tmp[256];
    int got;
    if (!T.in_is_tty) return;
    while ((got = tty_raw_read(tmp, (int)sizeof tmp)) > 0) {
        tty_stash(tmp, got);
        if (got == (int)sizeof tmp) continue;
        break;
    }
    for (;;) {
        int used;
        if (T.in_len <= 0) break;
        used = parse_one();
        if (used <= 0) {
            /* An incomplete sequence: a bare ESC is only a bare ESC once nothing follows it. */
            if (T.in_len == 1 && T.in[0] == 0x1b) { press(KEY_ESCAPE, 0, 0); T.in_len = 0; }
            break;
        }
        T.in_len -= used;
        memmove(T.in, T.in + used, (size_t)T.in_len);
    }
}

/* The terminal never says a key came up, so a key that has not been reported for TTY_KEY_HOLD_MS is released. */
static void expire_keys_vt(void) {
    double now = now_seconds();
    for (int k = 1; k < KEY_COUNT; k++) {
        if (!T.keys[k]) continue;
        if (now - T.key_time[k] < (double)TTY_KEY_HOLD_MS / 1000.0) continue;
        emit_key(k, 0, 0);
    }
}

#ifdef _WIN32   /* ==================================== input: Windows console records */

/* The console's virtual key codes, mapped onto the LWJGL scancodes platform.h uses. */
static int vk_to_key(WORD vk, WORD sc) {
    if (vk >= 'A' && vk <= 'Z') return ascii_key((unsigned char)vk);
    if (vk >= '0' && vk <= '9') return ascii_key((unsigned char)vk);
    if (vk >= VK_F1 && vk <= VK_F12) return fkey(vk - VK_F1 + 1);
    switch (vk) {
    case VK_ESCAPE: return KEY_ESCAPE;
    case VK_RETURN: return KEY_RETURN;
    case VK_SPACE: return KEY_SPACE;
    case VK_BACK: return KEY_BACK;
    case VK_TAB: return KEY_TAB;
    case VK_LEFT: return KEY_LEFT;
    case VK_RIGHT: return KEY_RIGHT;
    case VK_UP: return KEY_UP;
    case VK_DOWN: return KEY_DOWN;
    case VK_HOME: return KEY_HOME;
    case VK_END: return KEY_END;
    case VK_PRIOR: return KEY_PRIOR;
    case VK_NEXT: return KEY_NEXT;
    case VK_INSERT: return KEY_INSERT;
    case VK_DELETE: return KEY_DELETE;
    case VK_SHIFT: return sc == 0x36 ? KEY_RSHIFT : KEY_LSHIFT;
    case VK_LSHIFT: return KEY_LSHIFT;
    case VK_RSHIFT: return KEY_RSHIFT;
    case VK_CONTROL: case VK_LCONTROL: return KEY_LCONTROL;
    case VK_RCONTROL: return KEY_RCONTROL;
    case VK_MENU: case VK_LMENU: return KEY_LMENU;
    case VK_RMENU: return KEY_RMENU;
    case VK_CAPITAL: return KEY_CAPITAL;
    case VK_OEM_MINUS: return KEY_MINUS;
    case VK_OEM_PLUS: return KEY_EQUALS;
    case VK_OEM_4: return KEY_LBRACKET;
    case VK_OEM_6: return KEY_RBRACKET;
    case VK_OEM_1: return KEY_SEMICOLON;
    case VK_OEM_7: return KEY_APOSTROPHE;
    case VK_OEM_3: return KEY_GRAVE;
    case VK_OEM_5: return KEY_BACKSLASH;
    case VK_OEM_COMMA: return KEY_COMMA;
    case VK_OEM_PERIOD: return KEY_PERIOD;
    case VK_OEM_2: return KEY_SLASH;
    case VK_MULTIPLY: return KEY_MULTIPLY;
    default: return 0;
    }
}

static void read_input_console(void) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    INPUT_RECORD rec[64];
    DWORD avail = 0, got = 0;
    int org_x = 0, org_y = 0;
    static DWORD last_buttons;
    if (h == INVALID_HANDLE_VALUE || !T.in_is_tty) return;
    /* A mouse record carries a buffer coordinate; the picture starts at the window's top left corner, which is
     * the buffer's only when the console has not been scrolled. */
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
        org_x = csbi.srWindow.Left;
        org_y = csbi.srWindow.Top;
    }
    while (GetNumberOfConsoleInputEvents(h, &avail) && avail) {
        if (!ReadConsoleInput(h, rec, avail > 64 ? 64 : avail, &got) || !got) return;
        for (DWORD i = 0; i < got; i++) {
            if (rec[i].EventType == KEY_EVENT) {
                const KEY_EVENT_RECORD *k = &rec[i].Event.KeyEvent;
                int key = vk_to_key(k->wVirtualKeyCode, k->wVirtualScanCode);
                if (key) emit_key(key, k->bKeyDown, k->bKeyDown && k->wRepeatCount > 1);
                if (k->bKeyDown) {
                    WCHAR ch = k->uChar.UnicodeChar;
                    if (ch >= 0x20 && ch != 0x7f) emit_char((unsigned int)ch);
                }
            } else if (rec[i].EventType == MOUSE_EVENT) {
                const MOUSE_EVENT_RECORD *m = &rec[i].Event.MouseEvent;
                int px, py;
                cell_to_logical(m->dwMousePosition.X - org_x, m->dwMousePosition.Y - org_y, &px, &py);
                mouse_moved(px, py);
                if (m->dwEventFlags & MOUSE_WHEELED) {
                    emit_wheel((short)HIWORD(m->dwButtonState) > 0 ? 1 : -1);
                } else if (!(m->dwEventFlags & MOUSE_MOVED)) {
                    DWORD b = m->dwButtonState, changed = b ^ last_buttons;
                    if (changed & FROM_LEFT_1ST_BUTTON_PRESSED)
                        emit_button(MOUSE_LEFT, (b & FROM_LEFT_1ST_BUTTON_PRESSED) != 0, px, py);
                    if (changed & RIGHTMOST_BUTTON_PRESSED)
                        emit_button(MOUSE_RIGHT, (b & RIGHTMOST_BUTTON_PRESSED) != 0, px, py);
                    if (changed & FROM_LEFT_2ND_BUTTON_PRESSED)
                        emit_button(MOUSE_MIDDLE, (b & FROM_LEFT_2ND_BUTTON_PRESSED) != 0, px, py);
                    last_buttons = b;
                }
            } else if (rec[i].EventType == WINDOW_BUFFER_SIZE_EVENT) {
                tty_resized();
            }
        }
        avail = 0;
    }
}

#endif   /* _WIN32 */

static void read_input(void) {
#ifdef _WIN32
    if (!T.use_vt_input) { read_input_console(); return; }   /* the records carry key-up and the modifier state */
#endif
    read_input_vt();
}

/* Only the VT path has to invent key-up; a console record says so itself. */
static void expire_keys(void) {
    if (T.use_vt_input) expire_keys_vt();
}

/* ============================================================ platform.h */

int plat_is_headless(void) { return 0; }

/* --tty-mode / --tty-size / --tty-render are parsed by game.c's option loop, which runs long before plat_init;
 * they are parked here rather than in T, which plat_init clears. */
static int g_want_mode = TTY_MODE_AUTO, g_want_cols, g_want_rows, g_want_lw, g_want_lh;

void tty_set_mode(const char *mode) {
    if (!mode) return;
    if (!strcmp(mode, "truecolor") || !strcmp(mode, "24bit")) g_want_mode = TTY_MODE_TRUECOLOR;
    else if (!strcmp(mode, "256")) g_want_mode = TTY_MODE_256;
    else if (!strcmp(mode, "ascii")) g_want_mode = TTY_MODE_ASCII;
    else if (!strcmp(mode, "auto")) g_want_mode = TTY_MODE_AUTO;
    else log_warn("--tty-mode: '%s' is not one of auto, truecolor, 256, ascii", mode);
}

void tty_set_size(const char *spec) {
    int c = 0, r = 0;
    if (!spec || sscanf(spec, "%dx%d", &c, &r) != 2 || c < 8 || r < 4) {
        log_warn("--tty-size: expected COLSxROWS, got '%s'", spec ? spec : "(null)");
        return;
    }
    g_want_cols = c;
    g_want_rows = r + 1;        /* tty_apply_grid keeps the last row clear, so ask for one more */
}

/* The logical framebuffer the game renders into, which the cell grid no longer has anything to do with. */
void tty_set_render(const char *spec) {
    int w = 0, h = 0;
    if (!spec || sscanf(spec, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
        log_warn("--tty-render: expected WIDTHxHEIGHT, got '%s'", spec ? spec : "(null)");
        return;
    }
    g_want_lw = w;
    g_want_lh = h;
}

int plat_init(const char *title, int width, int height) {
    (void)title; (void)width; (void)height;   /* --width / --height are the window's; --tty-render is this one */
    int lw, lh;
    memset(&T, 0, sizeof T);
    T.focused = 1;
    T.forced_mode = g_want_mode;
    T.forced_cols = g_want_cols;
    T.forced_rows = g_want_rows;
#ifdef _WIN32
    T.is_pty = handle_is_pty(STD_OUTPUT_HANDLE) && handle_is_pty(STD_INPUT_HANDLE);
    T.out_is_tty = _isatty(_fileno(stdout)) || T.is_pty;
    T.in_is_tty = _isatty(_fileno(stdin)) || T.is_pty;
    T.use_vt_input = T.is_pty;      /* a console has records to read; a pipe has escape sequences */
#else
    T.out_is_tty = isatty(STDOUT_FILENO);
    T.in_is_tty = isatty(STDIN_FILENO);
    T.is_pty = T.out_is_tty;        /* every Unix terminal answers the CPR; the ioctl is only tried first */
    T.use_vt_input = 1;
#endif
    tty_redirect_log();
    if (T.log_path[0]) printf("slopcraft: the terminal front end; log in %s\n", T.log_path);
    fflush(stdout);
    tty_install_handlers();
    if (T.out_is_tty) tty_raw_on();
    T.mode = tty_detect_mode();
    /* The grid is measured first: with no --tty-render, the logical size is derived from the terminal's shape. */
    tty_measure_grid();
    if (g_want_lw > 0 && g_want_lh > 0) { lw = g_want_lw; lh = g_want_lh; }
    else tty_default_logical(&lw, &lh);
    tty_apply_logical(lw, lh);
    tty_apply_grid();
    if (T.out_is_tty) {
        tty_puts("\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[2J");   /* alternate screen, no cursor, no auto-wrap, clear */
        tty_puts("\x1b[?1003h\x1b[?1006h");                /* any-motion mouse tracking, SGR 1006 coordinates */
        g_screen_active = 1;
        fflush(stdout);
    }
    T.mouse_x = T.width / 2;
    T.mouse_y = T.height / 2;
    T.size_checked = now_seconds();
    T.inited = 1;
    log_info("platform: terminal - %dx%d cells from %s, %s, input %s", T.cols, T.rows,
             size_source_name(T.size_source),
             T.mode == TTY_MODE_TRUECOLOR ? "24-bit colour half-blocks" :
             T.mode == TTY_MODE_256 ? "256-colour half-blocks" : "ASCII shading",
             !T.in_is_tty ? "none (stdin is not a terminal)" :
             T.use_vt_input ? "raw VT sequences from the terminal" : "Windows console records");
    log_info("platform: rendering %dx%d%s, box-filtered to %dx%d at (%d,%d) of the %dx%d grid pixels",
             T.width, T.height, g_want_lw > 0 ? " (--tty-render)" : "",
             T.dst_w, T.dst_h, T.dst_x, T.dst_y, T.pix_w, T.pix_h);
    return 1;
}

void plat_shutdown(void) {
    tty_restore();
    if (T.log_path[0]) printf("slopcraft: terminal restored; the log is in %s\n", T.log_path);
    fflush(stdout);
    free(T.prev);
    free(T.scaled);
    free(T.buf);
    free(T.clip);
    memset(&T, 0, sizeof T);
}

void plat_inject_event(const Event *e) {
    if (!e) return;
    switch (e->type) {
    case EV_KEY_DOWN: emit_key(e->key, 1, e->repeat); break;
    case EV_KEY_UP:   emit_key(e->key, 0, 0); break;
    case EV_MOUSE_DOWN: emit_button(e->key, 1, T.mouse_x, T.mouse_y); break;
    case EV_MOUSE_UP:   emit_button(e->key, 0, T.mouse_x, T.mouse_y); break;
    case EV_RESIZE: log_warn("platform: --tty-render decides the framebuffer size; ignoring an injected resize"); break;
    default: push_event(e); break;
    }
}

void plat_inject_mouse(int x, int y, int dx, int dy) {
    if (x >= 0) T.mouse_x = x;
    if (y >= 0) T.mouse_y = y;
    T.dx += dx;
    T.dy += dy;
}

int plat_poll_event(Event *ev) {
    if (T.q_count == 0) {
        read_input();
        expire_keys();
#ifndef _WIN32
        if (g_winch) { g_winch = 0; tty_resized(); }
#endif
        /* A pty has neither SIGWINCH nor a console resize event, so its size is simply asked for again once a
         * second: the cursor-position report is two dozen bytes and a read that is already happening. */
        if (T.size_source == SZ_CPR && now_seconds() - T.size_checked >= 1.0) {
            T.size_checked = now_seconds();
            tty_resized();
        }
    }
    if (T.q_count == 0) return 0;
    *ev = T.queue[T.q_head];
    T.q_head = (T.q_head + 1) % EVQ_SIZE;
    T.q_count--;
    return 1;
}

/* Piped output gets the same escape sequences a terminal would, which is how a run is captured for inspection
 * (slopcraft-tty ... > frames.ansi) without a terminal being involved at all. */
void plat_swap_buffers(void) { tty_present(); }

void plat_get_size(int *w, int *h) {
    if (w) *w = T.width;
    if (h) *h = T.height;
}

void plat_set_vsync(int on) { (void)on; }
void plat_set_fullscreen(int on) { (void)on; }

void *plat_gl_proc(const char *name) { return glfb_proc(name); }

int plat_key_down(int key) { return (key > 0 && key < KEY_COUNT) ? T.keys[key] : 0; }
int plat_mouse_down(int button) { return (button >= 0 && button < MOUSE_BUTTONS) ? T.buttons[button] : 0; }

void plat_get_mouse(int *x, int *y) {
    if (x) *x = T.mouse_x;
    if (y) *y = T.mouse_y;
}

/* There is no cursor to hide and no way to warp one, so a grab only means "report relative motion from here". */
void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (grab == T.grabbed) return;
    T.grabbed = grab;
    T.dx = T.dy = 0;
}

void plat_mouse_delta(int *dx, int *dy) {
    if (dx) *dx = T.dx;
    if (dy) *dy = T.dy;
    T.dx = T.dy = 0;
}

/* ============================================================ clock, clipboard, links */

#ifdef _WIN32

static double now_seconds(void) {
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - start.QuadPart) / (double)freq.QuadPart;
}

void plat_sleep_ms(int ms) { if (ms > 0) Sleep((DWORD)ms); }

#else

static double now_seconds(void) {
    static struct timespec start;
    static int have_start;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!have_start) { start = now; have_start = 1; }
    return (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) * 1e-9;
}

void plat_sleep_ms(int ms) {
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

#endif

double plat_time(void) { return now_seconds(); }

const char *plat_clipboard_get(void) { return T.clip ? T.clip : ""; }

void plat_clipboard_set(const char *utf8) {
    size_t n = utf8 ? strlen(utf8) : 0;
    free(T.clip);
    T.clip = (char *)xmalloc(n + 1);
    memcpy(T.clip, utf8 ? utf8 : "", n);
    T.clip[n] = 0;
}

int plat_open_url(const char *url_or_path) {
    log_info("platform: terminal front end, not opening %s", url_or_path ? url_or_path : "(null)");
    return 0;
}

/* --no-show (platform.h) is a Windows benchmarking option: this backend never puts anything on screen. */
void plat_set_no_show(int on) { (void)on; }
