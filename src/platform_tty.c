/* platform_tty.c - the platform layer for a terminal: the game drawn as text, with no display server anywhere.
 *
 * This is the fourth implementation of src/platform.h, beside platform_win32.c (WGL), platform_x11.c (Xlib + GLX)
 * and platform_headless.c. Like the headless one it opens no window and needs no DISPLAY; unlike it, there is a
 * picture. The GL under it draws into an ordinary RGBA framebuffer rather than onto a surface - src/gl_egl.c,
 * which is a real OpenGL through EGL with no window system at all and what a build prefers, or src/gl_soft.c,
 * this tree's own rasteriser and what a build with no EGL (always Windows) falls back to; the contract between
 * the two is src/gl_fb.h and nothing in this file knows which one it got. This file puts that framebuffer on the
 * terminal in colour, reads the keyboard and the mouse from the terminal, and puts the terminal back the way it
 * found it on the way out - including when the process is killed or crashes.
 *
 * Two ways to drive the terminal. On Unix it is curses (ncurses; "make tty" probes for it and links it): setup and
 * teardown, the terminfo entry's own sequences for everything, the frame diffed by doupdate(), the keys and the
 * mouse decoded from terminfo. All of that is src/tty_curses.c, because <curses.h> and platform.h both define
 * KEY_UP and its kind and cannot meet in one file; its header comment says what curses does and does not do for
 * the picture's colour. The other way is this file's own escape-sequence writer: SGR colour runs to stdout and a
 * termios raw mode, which is what Windows uses (there is no curses there; the console has understood VT sequences
 * since Windows 10), and what a Unix build falls back to when curses cannot start - $TERM unset or unknown to
 * terminfo - or when stdout is not a terminal, which is how a run is captured to a file. Everything else - the
 * scaler, the input tiers, the X11 key state - is the same code whichever drives the terminal.
 *
 * The picture. A terminal cell is about twice as tall as it is wide, so one cell carries two stacked pixels:
 * U+2580 UPPER HALF BLOCK painted with the upper pixel as the foreground colour and the lower pixel as the
 * background. That is the best a text terminal offers, and it makes the pixel grid square. The modes:
 *
 *   truecolor  exact colours. Through curses, where terminfo has a direct-colour entry for the terminal and the
 *              curses is ncurses 6.1 or later (src/tty_curses.c); by hand, SGR 38;2;r;g;b and 48;2;r;g;b. Chosen
 *              when COLORTERM says truecolor or 24bit, and on Windows, where the console has had 24-bit SGR since
 *              Windows 10 1703.
 *   256        the xterm 6x6x6 cube plus the 24-step grey ramp, nearest match. Through curses whenever the entry
 *              has 256 colours (an "xterm" entry with 8 gives way to its -256color sibling, as every xterm has 256);
 *              by hand, when TERM mentions 256color, xterm, screen or tmux.
 *   16, 8      the nearest of the terminal's sixteen or eight ANSI colours: what curses finds on an entry with no
 *              more, or --tty-mode 16 / 8.
 *   ascii      " .:-=+*#%@" by luminance, one character a cell, no colour at all. The fallback, and what you get
 *              with --tty-mode ascii or TERM=dumb, or through curses without a UTF-8 locale.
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
 * Only the cells that changed since the last frame are touched - a full 200x50 frame is 200 kB of escape sequences
 * and almost none of it changes between two frames. By hand, each run of them is preceded by one cursor move and a
 * colour is only re-stated when it differs from the last one emitted; through curses, they go into stdscr and
 * doupdate() works out the cheapest way to send them, with whatever motion and repeat strings the entry has. Under
 * curses the last row is drawn too: curses knows how to write the bottom-right cell without scrolling, where the
 * writer by hand leaves that row empty.
 *
 * Logging. The client logs to stderr, and stderr is the same terminal the picture is on. So when stderr is a
 * terminal it is redirected to a file (SC_TTY_LOG, default slopcraft-tty.log in the working directory) before the
 * alternate screen is entered, and the path is printed on the way in and on the way out. Redirect stderr yourself
 * and this file leaves it alone.
 *
 * Input. On Unix the terminal is put in raw mode and stdin is parsed as VT sequences: the printable characters
 * (UTF-8 included), the control characters, the arrow / navigation / function keys with their xterm modifier
 * parameter, SGR 1006 mouse reports (any-motion tracking, so looking around works) and focus reports (DECSET 1004).
 * Under curses the bytes come through wgetch with keypad mode on, so what the terminfo entry names as a key -
 * the arrows, the function keys, their modifier forms (kUP5, kf13 ...), the focus reports where it has kxIN - is
 * decoded by curses, and so is the mouse when curses can read the SGR form; the rest (the kitty protocol, the
 * terminal's replies, anything the entry does not name) still reaches the VT parser below as bytes. Either way
 * the same key events come out.
 * On Windows the console input records are read instead, which do carry key-up and the real modifier state, so
 * there the keyboard behaves exactly as it does in the windowed build. ENABLE_VIRTUAL_TERMINAL_INPUT would turn
 * those records back into the VT sequences the Unix path parses, i.e. throw that away, so only the output half of
 * virtual terminal processing is enabled. Over a Windows pseudo-terminal there is no console and therefore no
 * record to read, so the VT parser runs there too, on the bytes coming up the pipe.
 *
 * What a VT stream does not have is a key release. A terminal sends a key when it goes down and again on every
 * auto-repeat - after the repeat delay, then every interval - and nothing when it comes up, and while two keys are
 * held it repeats only the last. The game needs the releases: walking is "W is down", walking and jumping is two
 * keys at once, and creative flight is a double tap of jump - a release and a second press inside seven ticks. So
 * where releases come from is chosen at start-up, the best the terminal allows, and logged in slopcraft-tty.log
 * as "platform: keyboard: ..."; SC_TTY_INPUT=kitty, x11 or timing restricts the choice to that tier (and timing).
 *
 *   kitty    The kitty keyboard protocol (kitty, foot, WezTerm with enable_kitty_keyboard, Ghostty, Alacritty
 *            0.13+ ...). Asked with CSI ? u followed by CSI c: a terminal that knows the protocol
 *            answers the first with its flags, and every terminal answers the second, so one that does not know it
 *            is found out without waiting for a timeout. Flags 31 are pushed with CSI > 31 u - disambiguate, event
 *            types, alternate keys, every key as an escape code, associated text - and asked for again: unless the
 *            event types and the escape codes took, they are popped and the next tier is tried. Then every key,
 *            letters, Space, Enter and the modifiers themselves included, arrives as CSI code;mods:event u (or its
 *            legacy final, CSI 1;mods:event A for an arrow) with event 1 press, 2 repeat, 3 release: real downs and
 *            ups, and nothing ever expires. The text comes from the associated-text field (or the codepoint, shifted
 *            by the modifiers, from a terminal without it); a plain byte in this mode is pasted text. The flags
 *            belong to the screen they were pushed on, so they go on after the alternate screen is entered and come
 *            off (CSI < u) before it is left, in tty_restore - which every exit path, the signals included, runs.
 *   x11      The terminal runs under X (DISPLAY) and says which window it is (WINDOWID: xterm, urxvt, st and others
 *            set it). libX11 is dlopened at run time - the build neither links it nor needs its headers - and every
 *            poll reads the server's key state with XQueryKeymap, for the keycodes XKeysymToKeycode gives the keys
 *            the game knows, while the input focus is the terminal's window or an ancestor or a descendant of it
 *            (XGetInputFocus, then XQueryTree up both ways); when it is elsewhere, every key is up. The VT stream is
 *            still read for the text, for the auto-repeat (passed on as repeats) and for a tap too short for two
 *            polls to see, and for the mouse buttons. The connection is opened in plat_init, before game.c's
 *            drop_privileges locks the OpenBSD sandbox; afterwards there are only reads and writes on its socket,
 *            which pledge's stdio covers, and the unveil list in src/sandbox.c has /tmp/.X11-unix, the XAUTHORITY
 *            file and /usr/X11R6 (where OpenBSD's libX11.so.* lives) for the front ends that share it anyway.
 *   timing   Neither: the Linux console, a terminal over ssh, xterm with no WINDOWID, tmux. The releases are
 *            guessed from the auto-repeat, which is measured as the session goes: a key is held until its next
 *            report is due and let go when it does not come; a report too early to be an auto-repeat is a new
 *            press (up, then down: the double tap); a key that was repeating when another key came in stays down
 *            as long as that key does. The rules and what they cannot do are with the code, "the timing tier".
 *
 * Whatever the tier, one key's changes reach the game at most once every TTY_DWELL_MS (a little over a tick), so
 * that a release and a new press read in the same frame are still two presses to the tick that reads the keys.
 *
 * Looking around. A terminal reports the pointer only while it is over the terminal's window, in whole cells, so
 * mouse look on its own would stop dead at the window's edge. Two ways round that, the first that works:
 *   x11      Under X with WINDOWID set, the same dlopened libX11 connection as the keyboard's X11 tier (opened
 *            for the pointer whichever keyboard tier won): while the pointer is grabbed and the terminal has the
 *            focus, every poll reads the pointer with XQueryPointer and puts it back in the middle of the
 *            terminal's window with XWarpPointer - what the windowed X11 client does, and with the same raw
 *            pixels of motion. The terminal's own motion reports are then ignored for looking; its button reports
 *            still click. The pointer stays visible: its shape belongs to the terminal's window, and this file
 *            has no way to put the terminal's own shape back afterwards.
 *   edges    Anywhere else: while the last report put the pointer in the outermost cells of the window, the view
 *            keeps turning that way, at TTY_EDGE_TURN of the picture's width a second. A terminal stops reporting
 *            once the pointer leaves it, so pushing the pointer against or past an edge turns on. A grab does
 *            not turn until a report has come in since it began - the pointer may be left on an edge by the
 *            inventory screen the grab came back from.
 * plat_init logs which with "platform: pointer:".
 *
 * Not possible in a terminal, and not pretended: there is no fullscreen and nothing to vsync to; and a terminal
 * has no system clipboard, so the clipboard is a buffer inside this process, as in the headless build. */

#include "platform.h"
#include "platform_input.h"
#include "gl_fb.h"
#include "tty_curses.h"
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
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#endif

/* libX11 for the keyboard's real state (see "Input" above): only where there can be an X server, and never in the
 * unit test, which feeds this file its bytes and its clock and has no display to ask. */
#if !defined(_WIN32) && !defined(SC_TTY_TEST)
#define TTY_HAVE_X11 1
#include <dlfcn.h>
#endif

/* curses (src/tty_curses.c) where the build found one; never in the unit test, which reads and writes bytes. */
#if defined(SC_TTY_CURSES) && !defined(_WIN32) && !defined(SC_TTY_TEST)
#define TTY_CURSES 1
#endif

enum { TTY_MODE_AUTO, TTY_MODE_TRUECOLOR, TTY_MODE_256, TTY_MODE_16, TTY_MODE_8, TTY_MODE_ASCII };
/* Where a key's releases come from - the tiers of the "Input" comment above, best first. */
enum { TTY_IN_NONE, TTY_IN_CONSOLE, TTY_IN_KITTY, TTY_IN_X11, TTY_IN_TIMING };
enum { KSRC_NONE, KSRC_TIMER, KSRC_KITTY, KSRC_X11 };   /* which tier holds a key down, and so may let it go */
enum { TTY_KITTY_FLAGS = 31 };           /* disambiguate | event types | alternate keys | all keys as escapes | text */
enum { TTY_DWELL_MS = 55 };              /* least time between two changes of one key the game is told about */
enum { TTY_DELAY_ASSUMED_MS = 660, TTY_INTERVAL_ASSUMED_MS = 40 };   /* X's default auto-repeat, until measured */
enum { TTY_HOLD_MARGIN_MS = 60 };        /* how late a key's next report may be before the key is let go */
enum { TTY_FAST_GAP_MS = 60 };           /* two reports of a key this close are auto-repeat: nobody taps that fast */
enum { TTY_QUERY_MS = 300 };             /* how long to wait for the terminal to answer a query */
enum { TTY_X11_POLL_MS = 4, TTY_X11_STALE_MS = 150 };
#define TTY_EDGE_TURN 0.5                /* the edges' turning speed: this much of the logical width a second */
#define TTY_FRESH_FRACTION 0.6           /* a report sooner than this much of the repeat delay is a new press */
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
    double bytes_out;           /* by hand: what the frames came to, for the log on the way out */
    long frames;
    int curses;                 /* the terminal is curses' (src/tty_curses.c), not this file's */
#ifdef TTY_CURSES
    TcInfo cinfo;
#endif
    FILE *log_file;
    char log_path[512];

    /* The queue (512, a new event dropped when full), the keys and buttons the game has been told of and the
     * pointer. Its events all say focused: the terminal's own focus (focused below) only stops the edges. */
    PlatInput input;
    int dx, dy, have_mouse;
    int mouse_col, mouse_row;               /* the cell of the last report, for the edges */
    int edge_armed;                         /* a report came in since the grab began */
    double edge_last, edge_acc_x, edge_acc_y;
    int x_pointer;                          /* the X pointer is being kept centred: look by it, not by reports */
    int x_geom_stale;                       /* the terminal changed size: its window's geometry is asked again */
    int grabbed, focused;
    char *clip;
    unsigned char in[256];                  /* partial VT sequence carried between polls */
    int in_len;
    int esc_waiting;                        /* kitty tier: a lone ESC, waiting to see whether more follows */
    double esc_since;

    /* The keyboard, for the VT tiers. See "Input" above and the input sections below. */
    int input_tier;                         /* TTY_IN_* */
    int kitty_flags;                        /* the flags the terminal reported once ours were pushed */
    unsigned char key_src[KEY_COUNT];       /* KSRC_*: which tier holds the key down */
    double key_edge[KEY_COUNT];             /* when the game was last told this key changed */
    unsigned char key_q[KEY_COUNT][4];      /* changes waiting for TTY_DWELL_MS to pass since key_edge */
    unsigned char key_qn[KEY_COUNT];
    double key_time[KEY_COUNT];             /* timing tier: when the key was last reported */
    double key_first[KEY_COUNT];            /* timing tier: the report this hold began with */
    double key_rep_start[KEY_COUNT];        /* timing tier: this hold's first auto-repeat */
    int key_reports[KEY_COUNT];             /* timing tier: reports in this hold; 1 until auto-repeat starts */
    double key_fresh_gap[KEY_COUNT];        /* timing tier: the gap this hold was judged a new press on, or 0 */
    int last_key;                           /* timing tier: the key reported most recently */
    double rep_delay, rep_interval;         /* timing tier: the terminal's auto-repeat, in seconds */
    double delay_sample[4];
    int n_delay_samples, delay_measured, interval_measured;
    unsigned char x_key_of[256];            /* X11 tier: X keycode -> KEY_* */
    unsigned char x_owns[KEY_COUNT];        /* X11 tier: the key state decides this key */
    unsigned char key_vt_seen[KEY_COUNT];   /* X11 tier: the terminal has sent this hold's first report */
    double key_x_up[KEY_COUNT];             /* X11 tier: when the key state last showed the key come up */
    int x_focused;                          /* X11 tier: the terminal's window has the input focus */
    int x_warned;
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
static int g_kitty_pushed;      /* our kitty keyboard flags are on the terminal's stack and have to come off */

#ifdef SC_TTY_TEST
/* The unit test's seams (tests/test_tty_input.c includes this file): what is written to the terminal is kept for
 * it to look at, the bytes read from the terminal are what it fed in, and the clock is the one it sets. Nothing
 * else in the file knows. */
static char g_test_out[4096];
static size_t g_test_out_len;
static unsigned char g_test_in[4096];
static int g_test_in_len, g_test_in_pos;
static double g_test_now;
static const char *g_test_replies[4];       /* what the terminal answers each device-attributes query with */
static int g_test_nreplies;
static void tty_test_feed(const char *s, int n) {
    if (g_test_in_pos == g_test_in_len) g_test_in_pos = g_test_in_len = 0;
    if (n > (int)sizeof g_test_in - g_test_in_len) n = (int)sizeof g_test_in - g_test_in_len;
    memcpy(g_test_in + g_test_in_len, s, (size_t)n);
    g_test_in_len += n;
}
#endif

static void tty_write(const char *s, size_t n) {
#ifdef SC_TTY_TEST
    for (size_t i = 0; i + 3 <= n; i++)
        if (!memcmp(s + i, "\x1b[c", 3) && g_test_nreplies > 0) {
            tty_test_feed(g_test_replies[0], (int)strlen(g_test_replies[0]));
            memmove(g_test_replies, g_test_replies + 1, sizeof g_test_replies - sizeof g_test_replies[0]);
            g_test_nreplies--;
        }
    if (n > sizeof g_test_out - g_test_out_len) n = sizeof g_test_out - g_test_out_len;
    memcpy(g_test_out + g_test_out_len, s, n);
    g_test_out_len += n;
    return;
#endif
    if (n) fwrite(s, 1, n, stdout);
}

static void tty_puts(const char *s) { tty_write(s, strlen(s)); }

/* Everything this file did to the terminal, undone, in the order that leaves it usable even if only some of it
 * ever happened. Safe to call twice. It is reached from a signal handler as well, where stdio is not strictly
 * async-signal-safe; a terminal left in raw mode with the mouse reporting is the worse outcome of the two, and
 * this is what every program that restores a terminal on a signal does. */
static void tty_restore(void) {
    /* The kitty keyboard flags first, while still on the alternate screen: the terminal keeps one flag stack per
     * screen, so popping after leaving it would pop the shell's. Every way out comes through here - exit, the
     * fatal signals, plat_shutdown - so a shell is never left receiving CSI u for every key it is typed. */
    if (g_kitty_pushed) {
        tty_puts("\x1b[<u");
        g_kitty_pushed = 0;
    }
    if (g_screen_active) {
        tty_puts("\x1b[?1004l");              /* focus reports off */
        tty_puts("\x1b[?1003l\x1b[?1006l");   /* mouse reporting off */
#ifdef TTY_CURSES
        if (T.curses) {
            /* The rest is endwin's: attributes, the cursor, curses' own mouse mode, keypad transmit mode, the
             * alternate screen and the termios modes, each with the terminfo entry's own string. */
            fflush(stdout);
            tc_end();
            g_screen_active = 0;
        }
#endif
        if (g_screen_active) {
            tty_puts("\x1b[0m\x1b[?25h\x1b[?7h"); /* attributes, cursor, auto-wrap */
            tty_puts("\x1b[?1049l");              /* leave the alternate screen */
            fflush(stdout);
            g_screen_active = 0;
        }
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
    /* SA_RESTART: a frame write blocked on a busy terminal - which is what resizing a large one usually
     * interrupts - goes on after the handler instead of failing with EINTR and leaving the frame half written */
    sa.sa_flags = SA_RESTART;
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

/* The escape-sequence writer's guess. Under curses, terminfo answers instead (tty_curses_open). */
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
    /* VMIN 0 and VTIME 0 are what make a read return at once when no key is waiting - not O_NONBLOCK, which this
     * once set as well. A terminal's stdin and stdout are usually one open file description (the shell opened
     * the tty once and dup'ed it), and O_NONBLOCK belongs to the description: stdout became non-blocking too, so
     * a frame bigger than the terminal's buffer - the first full frame of a large terminal is megabytes of
     * escape sequences - ended in EAGAIN part of the way down, and since later frames only send the cells that
     * changed, the rest of the screen was never painted: only the top of the picture ever showed. Nothing put
     * the flag back on the way out either, so the shell was left with a non-blocking terminal. */
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return;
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
#ifdef SC_TTY_TEST
    int n = g_test_in_len - g_test_in_pos;
    if (n > max) n = max;
    if (n <= 0) return 0;
    memcpy(buf, g_test_in + g_test_in_pos, (size_t)n);
    g_test_in_pos += n;
    return n;
#elif defined(_WIN32)
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD avail = 0, got = 0;
    if (h == INVALID_HANDLE_VALUE || max <= 0) return 0;
    /* A console handle is not a pipe and fails here, which is right: that path reads input records instead. */
    if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) || !avail) return 0;
    if (avail > (DWORD)max) avail = (DWORD)max;
    if (!ReadFile(h, buf, avail, &got, NULL)) return 0;
    return (int)got;
#else
    /* poll first: the raw mode set here reads with VMIN 0 and returns at once anyway, but curses' raw() leaves
     * VMIN at 1, where a read with nothing waiting would block until a key came (the start-up queries, the CPR). */
    struct pollfd pfd;
    ssize_t got;
    if (max <= 0) return 0;
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLIN)) return 0;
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
 * cell count changed. By hand, the last row is left alone: writing its rightmost cell scrolls some terminals even
 * with auto-wrap off. curses writes that cell safely, so under curses the grid is the whole window; and curses is
 * told the size the terminal really has (resizeterm), which --tty-size does not change. */
static int tty_measure_grid(void) {
    int cols, rows, source = SZ_DEFAULT;
    tty_query_size(&cols, &rows, &source);
#ifdef TTY_CURSES
    if (T.curses) {
        int rc = cols, rr = rows, cc, cr;
        if (source == SZ_OPTION && !tty_query_native(&rc, &rr)) tc_size(&rc, &rr);
        tc_size(&cc, &cr);
        if (rc != cc || rr != cr) {
            tc_resize(rc, rr);
            T.prev_valid = 0;       /* curses' screen was cleared: every cell is drawn again */
        }
    }
#endif
    if (rows > 1 && source != SZ_OPTION && !T.curses) rows--;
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
    T.x_geom_stale = 1;
    if (!tty_apply_grid()) return;
    log_info("platform: terminal now %dx%d cells (%s); picture %dx%d at (%d,%d) of %dx%d grid pixels",
             T.cols, T.rows, size_source_name(T.size_source), T.dst_w, T.dst_h, T.dst_x, T.dst_y, T.pix_w, T.pix_h);
#ifdef TTY_CURSES
    if (T.curses) { tc_redraw(); return; }
#endif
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

/* xterm's default sixteen: what "red" and "bright blue" usually are, for picking the nearest in 16 and 8 colours.
 * A themed terminal shows its own, which is the nature of these modes. */
static const unsigned char ansi16[16][3] = {
    { 0, 0, 0 }, { 205, 0, 0 }, { 0, 205, 0 }, { 205, 205, 0 }, { 0, 0, 238 }, { 205, 0, 205 }, { 0, 205, 205 },
    { 229, 229, 229 }, { 127, 127, 127 }, { 255, 0, 0 }, { 0, 255, 0 }, { 255, 255, 0 }, { 92, 92, 255 },
    { 255, 0, 255 }, { 0, 255, 255 }, { 255, 255, 255 },
};

static int rgb_ansi(const unsigned char c[3], int n) {
    int best = 0, bestd = 1 << 30;
    for (int i = 0; i < n; i++) {
        int dr = ansi16[i][0] - c[0], dg = ansi16[i][1] - c[1], db = ansi16[i][2] - c[2];
        int d = dr * dr + dg * dg + db * db;
        if (d < bestd) { bestd = d; best = i; }
    }
    return best;
}

static void ob_color(const unsigned char c[3], int background) {
    if (T.mode == TTY_MODE_16 || T.mode == TTY_MODE_8) {
        int i = rgb_ansi(c, T.mode == TTY_MODE_16 ? 16 : 8);
        ob_put("\x1b[", 2);
        ob_num(i < 8 ? (background ? 40 : 30) + i : (background ? 100 : 90) + i - 8);
    } else if (T.mode == TTY_MODE_256) {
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

#ifdef TTY_CURSES
/* A grid pixel's colour as a curses colour number: the cube or ANSI index, or 0xRRGGBB on a direct-colour entry -
 * where 0 to 7 still mean the palette's eight (its setaf says "below 8, SGR 30+n"), so a blue of 0-7 in black is
 * nudged to 8: one level of blue, which no eye will find. */
static int curses_rgb_number(int rgb) { return rgb < 8 ? 8 : rgb; }

static int curses_color(const unsigned char c[3]) {
    static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
    int i;
    if (T.mode == TTY_MODE_TRUECOLOR) return curses_rgb_number(c[0] << 16 | c[1] << 8 | c[2]);
    i = T.mode == TTY_MODE_256 ? rgb256(c) : rgb_ansi(c, T.mode == TTY_MODE_16 ? 16 : 8);
    if (!T.cinfo.rgb_numbers) return i;
    if (i < 16) return curses_rgb_number(ansi16[i][0] << 16 | ansi16[i][1] << 8 | ansi16[i][2]);
    if (i >= 232) return curses_rgb_number((8 + (i - 232) * 10) * 0x010101);
    i -= 16;
    return curses_rgb_number(lv[i / 36] << 16 | lv[i / 6 % 6] << 8 | lv[i % 6]);
}
#endif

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
#ifdef TTY_CURSES
            if (T.curses) {             /* into stdscr; doupdate decides what reaches the terminal */
                if (T.mode == TTY_MODE_ASCII) tc_char(c, r, cell.ch);
                else tc_cell(c, r, curses_color(cell.top), curses_color(cell.bot));
                continue;
            }
#endif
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
    T.frames++;
#ifdef TTY_CURSES
    if (T.curses) { tc_flush(); return; }
#endif
    ob_put("\x1b[0m", 4);
    T.bytes_out += (double)T.buf_len;
    tty_write(T.buf, T.buf_len);
    fflush(stdout);
}

/* ============================================================ the event queue */

/* platform_input.h's emitters: a button and the wheel at the pointer, which every report moves first (mouse_moved) */
static void emit_key(int key, int down, int repeat) { plat_input_key(&T.input, key, down, repeat); }
static void emit_char(unsigned int cp) { plat_input_char(&T.input, cp); }
static void emit_button(int button, int down) { plat_input_button(&T.input, button, down); }
static void emit_wheel(int notches) { plat_input_wheel(&T.input, notches); }

/* A report's position, in logical pixels. While the X pointer is kept centred, its moves are the warps' echoes. */
static void mouse_moved(int px, int py) {
    if (T.have_mouse && !T.x_pointer) { T.dx += px - T.input.mouse_x; T.dy += py - T.input.mouse_y; }
    T.input.mouse_x = px;
    T.input.mouse_y = py;
    T.have_mouse = 1;
}

/* The same report's cell, 0-based from the window's top left, for the edges. */
static void mouse_cell(int col, int row) {
    T.mouse_col = col;
    T.mouse_row = row;
    T.edge_armed = 1;
}

/* How many cells deep an edge is: the last report before the pointer leaves the window may be a few cells short
 * of it when the pointer moves fast, since the terminal reports motion only as often as X delivers it. */
static int edge_depth(int cells) {
    int e = cells / 40;
    return e < 1 ? 1 : e;
}

/* The edges' turning, added to the motion each time the game takes it. See "Looking around" above. */
static void edge_turn(void) {
    double now = now_seconds(), dt = now - T.edge_last, step;
    int ix, iy;
    T.edge_last = now;
    if (!T.grabbed || T.x_pointer || !T.edge_armed || !T.focused || T.cols < 3 || T.rows < 3) {
        T.edge_acc_x = T.edge_acc_y = 0.0;
        return;
    }
    if (dt <= 0.0) return;
    if (dt > 0.1) dt = 0.1;                 /* a long frame, or the first: no lurch */
    step = TTY_EDGE_TURN * (double)T.width * dt;
    if (T.mouse_col < edge_depth(T.cols)) T.edge_acc_x -= step;
    else if (T.mouse_col >= T.cols - edge_depth(T.cols)) T.edge_acc_x += step;
    else T.edge_acc_x = 0.0;
    if (T.mouse_row < edge_depth(T.rows)) T.edge_acc_y -= step;
    else if (T.mouse_row >= T.rows - edge_depth(T.rows)) T.edge_acc_y += step;
    else T.edge_acc_y = 0.0;
    ix = (int)T.edge_acc_x;
    iy = (int)T.edge_acc_y;
    T.dx += ix;
    T.dy += iy;
    T.edge_acc_x -= ix;
    T.edge_acc_y -= iy;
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

/* The kitty keyboard protocol's numbers for the keys that are not text, as far as LWJGL has a code for them,
 * then the text keys by their unshifted codepoint. `base` is the key's position on a US layout (the protocol's
 * alternate-keys field), which is what a letter a US keyboard does not have is bound by. */
static int kitty_key(int cp, int base) {
    switch (cp) {
    case 27:  return KEY_ESCAPE;
    case 13:  return KEY_RETURN;
    case 9:   return KEY_TAB;
    case 127: case 8: return KEY_BACK;
    case 57358: return KEY_CAPITAL;
    case 57359: return 0x46;            /* SCROLL */
    case 57360: return 0x45;            /* NUMLOCK */
    case 57361: return 0xB7;            /* SYSRQ: Print Screen */
    case 57362: return 0xC5;            /* PAUSE */
    case 57363: return 0xDD;            /* APPS: the menu key */
    case 57376: return 0x64; case 57377: return 0x65; case 57378: return 0x66;   /* F13 - F15 */
    case 57379: return 0x67; case 57380: return 0x68; case 57381: return 0x69;   /* F16 - F18 */
    case 57382: return 0x71;                                                     /* F19 */
    case 57399: return 0x52; case 57400: return 0x4F; case 57401: return 0x50;   /* keypad 0 - 2 */
    case 57402: return 0x51; case 57403: return 0x4B; case 57404: return 0x4C;   /* keypad 3 - 5 */
    case 57405: return 0x4D; case 57406: return 0x47; case 57407: return 0x48;   /* keypad 6 - 8 */
    case 57408: return 0x49;                                                     /* keypad 9 */
    case 57409: return 0x53;            /* DECIMAL */
    case 57410: return 0xB5;            /* DIVIDE */
    case 57411: return KEY_MULTIPLY;
    case 57412: return 0x4A;            /* SUBTRACT */
    case 57413: return 0x4E;            /* ADD */
    case 57414: return 0x9C;            /* NUMPADENTER */
    case 57415: return 0x8D;            /* NUMPADEQUALS */
    case 57416: return 0xB3;            /* NUMPADCOMMA */
    case 57417: return 0x4B; case 57418: return 0x4D; case 57419: return 0x48;   /* keypad left, right, up */
    case 57420: return 0x50; case 57421: return 0x49; case 57422: return 0x51;   /* down, page up, page down */
    case 57423: return 0x47; case 57424: return 0x4F; case 57425: return 0x52;   /* home, end, insert */
    case 57426: return 0x53; case 57427: return 0x4C;                            /* delete, begin */
    case 57441: return KEY_LSHIFT;
    case 57442: return KEY_LCONTROL;
    case 57443: return KEY_LMENU;
    case 57444: return 0xDB;            /* LMETA: the left Super / Windows key */
    case 57447: return KEY_RSHIFT;
    case 57448: return KEY_RCONTROL;
    case 57449: return KEY_RMENU;
    case 57450: return 0xDC;            /* RMETA */
    case 57453: return KEY_RMENU;       /* ISO_Level3_Shift (AltGr), as platform_x11.c maps it */
    default: break;
    }
    if (cp > 0 && cp < 128) {
        int k = ascii_key((unsigned char)cp);
        if (k) return k;
    }
    if (base > 0 && base < 128) return ascii_key((unsigned char)base);
    return 0;
}

/* ============================================================ input: what the game is told about a key
 *
 * Every tier below says that a key went down or came up through key_request, never through emit_key. The game
 * does not look at the keyboard as events arrive: it drains the queue once a frame and then reads the key state
 * once a tick (game.c's main loop; the movement input is read that way). A release and a new press that land in
 * the same frame would therefore never be seen as two presses - and that is exactly what creative flight is, two
 * presses of jump with a tick of no jump between them. So each key's changes are passed on at most once every
 * TTY_DWELL_MS, a little over a tick: a change that comes sooner waits, in order, for the first poll late enough.
 * Nothing is lost or reordered, repeats go straight through, and the first press and the final release of a held
 * key - which is what walking is made of - are not delayed at all. */

static int key_wanted(int key) {
    return T.key_qn[key] ? T.key_q[key][T.key_qn[key] - 1] : T.input.keys[key];
}

static void key_request(int key, int down, int repeat) {
    double now;
    if (key <= 0 || key >= KEY_COUNT) return;
    down = down ? 1 : 0;
    if (key_wanted(key) == down) {
        if (down && repeat && !T.key_qn[key]) emit_key(key, 1, 1);
        return;
    }
    now = now_seconds();
    if (!T.key_qn[key] && now - T.key_edge[key] >= TTY_DWELL_MS / 1000.0) {
        emit_key(key, down, 0);
        T.key_edge[key] = now;
        return;
    }
    if (T.key_qn[key] >= 4) {           /* hammered faster than ticks can show: keep the first change and the last */
        T.key_q[key][1] = T.key_q[key][3];
        T.key_qn[key] = 2;
    }
    T.key_q[key][T.key_qn[key]++] = (unsigned char)down;
}

/* The changes that had to wait, each once its key's last change is TTY_DWELL_MS old. */
static void key_flush(void) {
    double now = now_seconds();
    for (int k = 1; k < KEY_COUNT; k++) {
        if (!T.key_qn[k] || now - T.key_edge[k] < TTY_DWELL_MS / 1000.0) continue;
        emit_key(k, T.key_q[k][0], 0);
        T.key_edge[k] = now;
        T.key_qn[k]--;
        memmove(T.key_q[k], T.key_q[k] + 1, T.key_qn[k]);
    }
}

/* ============================================================ input: the timing tier
 *
 * A terminal with neither the kitty protocol nor an X server behind it says when a key goes down and, while it
 * is held, once per auto-repeat - after the repeat delay, then every repeat interval - and nothing when it comes
 * up. So a key is held until it is due to be reported again, and let go when a report it was due does not come:
 * its first report holds it for the delay plus TTY_HOLD_MARGIN_MS, every later one for two intervals plus the
 * margin. Both are measured as the session goes - the delay as the gap between a hold's first two reports, the
 * interval over each hold's repeats - and until then X's defaults (660 ms, 25 a second) are assumed, which are
 * also the longest anyone usually has; the Linux console's are 250 ms and 30 a second.
 *
 * The timestamps are when a poll read the bytes, not when the terminal sent them, so they are a frame coarse. That
 * costs nothing when a key is let go - a poll reads before it expires anything, and a report due by then has long
 * been sent - and only blurs the measurements, which is why the delay is the largest of the last four samples:
 * holding a key a frame too long is better than letting it go a frame early and stuttering.
 *
 * Two more rules make the common cases work.
 *   A report that comes sooner than TTY_FRESH_FRACTION of the delay cannot be the auto-repeat: it is the key let
 *   go and pressed again, so the game is told so, up then down - which is what makes a double tap of jump fly.
 *   (Until the delay is measured, a terminal with a much shorter one has its first repeat taken for a new press
 *   once; the repeat right after it, too close to be a finger, corrects the delay.)
 *   A terminal auto-repeats only the last key pressed. So a key that was repeating when another key came in is
 *   still held as far as anyone can tell, and is kept down for as long as that key is, then let go with it: hold
 *   W and press Space, and you walk and jump. What cannot be done is to know that W is still held once Space has
 *   come up - nothing reports W any more - so W is let go then, and has to be pressed again. A key interrupted
 *   before it started repeating keeps its own deadline. And a key reported again after another key interrupted it
 *   was let go and pressed again, since an interrupted key is never repeated. */

static double hold_interval(int key) {
    double iv = T.rep_interval;
    if (T.key_reports[key] >= 4) {
        double own = (T.key_time[key] - T.key_rep_start[key]) / (double)(T.key_reports[key] - 2);
        if (own > iv) iv = own;
    }
    return iv;
}

static double hold_deadline(int key) {
    double margin = TTY_HOLD_MARGIN_MS / 1000.0;
    if (T.key_reports[key] <= 1) return T.key_first[key] + T.rep_delay + margin;
    return T.key_time[key] + 2.0 * hold_interval(key) + margin;
}

static void delay_sample(double dt) {
    double d = 0.0, old = T.rep_delay;
    if (dt < 0.15) dt = 0.15;
    if (dt > 1.0) dt = 1.0;
    T.delay_sample[T.n_delay_samples++ % 4] = dt;
    for (int i = 0; i < 4 && i < T.n_delay_samples; i++)
        if (T.delay_sample[i] > d) d = T.delay_sample[i];
    T.rep_delay = d;
    if (!T.delay_measured || d - old > 0.05 || old - d > 0.05)
        log_info("platform: keyboard: auto-repeat delay measured at %d ms", (int)(d * 1000.0 + 0.5));
    T.delay_measured = 1;
}

static void hold_start(int key, double now) {
    T.key_src[key] = KSRC_TIMER;
    T.key_first[key] = T.key_time[key] = now;
    T.key_reports[key] = 1;
    T.key_fresh_gap[key] = 0.0;
}

/* A hold is over: what its repeats said about the interval is kept. */
static void hold_end(int key) {
    if (T.key_src[key] == KSRC_TIMER && T.key_reports[key] >= 5) {
        double iv = (T.key_time[key] - T.key_rep_start[key]) / (double)(T.key_reports[key] - 2);
        if (iv < 0.01) iv = 0.01;
        if (iv > 0.15) iv = 0.15;
        T.rep_interval = T.interval_measured ? (T.rep_interval + iv) * 0.5 : iv;
        if (!T.interval_measured)
            log_info("platform: keyboard: auto-repeat interval measured at %d ms", (int)(iv * 1000.0 + 0.5));
        T.interval_measured = 1;
    }
    T.key_src[key] = KSRC_NONE;
    T.key_reports[key] = 0;
    T.key_fresh_gap[key] = 0.0;
}

static void timer_release(int key) {
    hold_end(key);
    key_request(key, 0, 0);
}

static int timer_held(int key) { return T.key_src[key] == KSRC_TIMER && key_wanted(key); }

/* One report of a key from the terminal. */
static void timer_report(int key) {
    double now = now_seconds(), dt;
    if (!timer_held(key)) {
        if (T.key_src[key] != KSRC_TIMER) T.key_reports[key] = 0;
        hold_start(key, now);
        key_request(key, 1, 0);
        T.last_key = key;
        return;
    }
    dt = now - T.key_time[key];
    if (T.last_key != key) {
        /* interrupted by another key, and reported again: pressed again */
        hold_end(key);
        key_request(key, 0, 0);
        key_request(key, 1, 0);
        hold_start(key, now);
    } else if (T.key_reports[key] <= 1) {
        if (dt < TTY_FAST_GAP_MS / 1000.0) {
            /* auto-repeat cadence; if this hold began as a "new press", that was the first repeat after all */
            if (T.key_fresh_gap[key] > 0.0) delay_sample(T.key_fresh_gap[key]);
            T.key_reports[key] = 2;
            T.key_rep_start[key] = now;
            key_request(key, 1, 1);
        } else if (dt < TTY_FRESH_FRACTION * T.rep_delay) {
            key_request(key, 0, 0);
            key_request(key, 1, 0);
            hold_start(key, now);
            T.key_fresh_gap[key] = dt;
        } else {
            delay_sample(dt);
            T.key_reports[key] = 2;
            T.key_rep_start[key] = now;
            key_request(key, 1, 1);
        }
    } else {
        T.key_reports[key]++;
        key_request(key, 1, 1);
    }
    T.key_time[key] = now;
    T.last_key = key;
}

/* Shift or Ctrl, as implied by the character or the modifier parameter a key came with. Never a report of its
 * own: it rides on the key it came with, is let go with it, and is let go at once when a key comes without it. */
static void timer_modifier(int mod, int on) {
    if (on) {
        if (!timer_held(mod)) {
            hold_start(mod, now_seconds());
            key_request(mod, 1, 0);
        }
        T.key_time[mod] = now_seconds();
    } else if (timer_held(mod)) {
        timer_release(mod);
    }
}

/* The keys this tier holds, let go when they are due. Only the last key reported has a deadline that matters to
 * the rest: everything else it interrupted goes when it goes. */
static void expire_keys_vt(void) {
    double now = now_seconds();
    int lk = T.last_key;
    int last_alive = lk > 0 && timer_held(lk) && now < hold_deadline(lk);
    for (int k = 1; k < KEY_COUNT; k++) {
        if (T.key_src[k] != KSRC_TIMER) continue;
        if (!key_wanted(k)) { hold_end(k); continue; }
        if (!last_alive || k == lk) {
            if (!last_alive) timer_release(k);
            continue;
        }
        if (k == KEY_LSHIFT || k == KEY_LCONTROL) continue;          /* riding on the last key */
        if (T.key_reports[k] <= 1 && now >= hold_deadline(k)) timer_release(k);
    }
    if (!last_alive) T.last_key = 0;
}

/* ============================================================ input: the X11 tier
 *
 * The X server knows which keys are down; the terminal's window has the focus or it does not. x11_apply is the
 * whole decision, kept free of Xlib so that the unit test can hand it a made-up keymap: every key the keymap
 * covers is down exactly when its bit is set and the terminal is focused. The VT stream is still read, for the
 * text, for auto-repeat (a report of a key the keymap holds is passed on as a repeat, after the first, which is the
 * press itself) and for a tap shorter than the gap between two polls, which the keymap never sees: a report of a
 * key it shows up is taken as a press, and the next keymap read lets it go - unless the key came up in the last
 * TTY_X11_STALE_MS, when the report is the tail of a hold the keymap has already ended (a spurious tap there would
 * be a spurious double tap of jump, and flight switched off in mid-air). */

static int x11_covers(int key) {
    return T.input_tier == TTY_IN_X11 && T.x_focused && T.x_owns[key];
}

#if defined(TTY_HAVE_X11) || defined(SC_TTY_TEST)
static void x11_apply(const unsigned char km[32], int focused) {
    unsigned char want[KEY_COUNT];
    double now = now_seconds();
    memset(want, 0, sizeof want);
    if (focused)
        for (int kc = 8; kc < 256; kc++)
            if (T.x_key_of[kc] && ((km[kc >> 3] >> (kc & 7)) & 1)) want[T.x_key_of[kc]] = 1;
    for (int k = 1; k < KEY_COUNT; k++) {
        if (!T.x_owns[k]) continue;
        if (want[k]) {
            if (!key_wanted(k)) {
                T.key_vt_seen[k] = 0;
                key_request(k, 1, 0);
            } else if (T.key_src[k] == KSRC_TIMER) {
                T.key_reports[k] = 0;               /* taken over from the timing tier: it was reported already */
                T.key_vt_seen[k] = 1;
            }
            T.key_src[k] = KSRC_X11;
        } else if (key_wanted(k) && (T.key_src[k] == KSRC_X11 || (focused && T.key_src[k] == KSRC_TIMER))) {
            if (T.key_src[k] == KSRC_TIMER) hold_end(k);
            key_request(k, 0, 0);
            T.key_src[k] = KSRC_NONE;
            T.key_vt_seen[k] = 0;
            T.key_x_up[k] = now;
        }
    }
}
#endif

/* The terminal reported a key the keymap decides. */
static void x11_vt_report(int key) {
    double now = now_seconds();
    if (key_wanted(key)) {
        if (T.key_src[key] != KSRC_X11) {
            if (T.key_src[key] == KSRC_TIMER) T.key_reports[key] = 0;
            T.key_src[key] = KSRC_X11;
            T.key_vt_seen[key] = 1;
        } else if (T.key_vt_seen[key]) {
            key_request(key, 1, 1);
        } else {
            T.key_vt_seen[key] = 1;
        }
        return;
    }
    if (now - T.key_x_up[key] < TTY_X11_STALE_MS / 1000.0) return;
    T.key_src[key] = KSRC_X11;
    T.key_vt_seen[key] = 1;
    key_request(key, 1, 0);
}

#ifdef TTY_HAVE_X11
/* Xlib, as far as these calls use it, declared here rather than taken from <X11/Xlib.h> so that the terminal
 * build neither needs the X headers nor links libX11: Display is opaque, Window and KeySym are XIDs (unsigned
 * long), KeyCode is an unsigned char, Bool and Status are ints. */
typedef void *(*XOpenDisplay_fn)(const char *);
typedef int (*XCloseDisplay_fn)(void *);
typedef int (*XQueryKeymap_fn)(void *, char *);
typedef unsigned char (*XKeysymToKeycode_fn)(void *, unsigned long);
typedef int (*XGetInputFocus_fn)(void *, unsigned long *, int *);
typedef int (*XQueryTree_fn)(void *, unsigned long, unsigned long *, unsigned long *, unsigned long **,
                             unsigned int *);
typedef int (*XFree_fn)(void *);
typedef int (*XErrorHandler_fn)(void *, void *);
typedef XErrorHandler_fn (*XSetErrorHandler_fn)(XErrorHandler_fn);
typedef int (*XQueryPointer_fn)(void *, unsigned long, unsigned long *, unsigned long *, int *, int *, int *, int *,
                                unsigned int *);
typedef int (*XWarpPointer_fn)(void *, unsigned long, unsigned long, int, int, unsigned int, unsigned int, int, int);
typedef int (*XGetGeometry_fn)(void *, unsigned long, unsigned long *, int *, int *, unsigned int *, unsigned int *,
                               unsigned int *, unsigned int *);
typedef int (*XFlush_fn)(void *);

static struct {
    void *lib, *dpy;
    XOpenDisplay_fn OpenDisplay;
    XCloseDisplay_fn CloseDisplay;
    XQueryKeymap_fn QueryKeymap;
    XKeysymToKeycode_fn KeysymToKeycode;
    XGetInputFocus_fn GetInputFocus;
    XQueryTree_fn QueryTree;
    XFree_fn Free;
    XSetErrorHandler_fn SetErrorHandler;
    XQueryPointer_fn QueryPointer;  /* the pointer's four: optional, the keyboard does without them */
    XWarpPointer_fn WarpPointer;
    XGetGeometry_fn GetGeometry;
    XFlush_fn Flush;
    int can_warp;
    unsigned long term;             /* WINDOWID */
    unsigned long focus;            /* the focus window last asked about, and whether it was the terminal's */
    int focus_known;
    double polled;
    unsigned int win_w, win_h;      /* the terminal window's size, for its middle */
    double geom_at;
} X;

static volatile int g_x_error;

/* Xlib's default error handler exits the process. A window that went away between two calls is not worth that. */
static int x11_on_error(void *dpy, void *ev) { (void)dpy; (void)ev; g_x_error = 1; return 0; }

/* A window's parent, or 0 at the root or on an error. */
static unsigned long x11_parent(unsigned long w, unsigned long *root_out) {
    unsigned long root = 0, parent = 0, *kids = NULL;
    unsigned int nkids = 0;
    g_x_error = 0;
    if (!X.QueryTree(X.dpy, w, &root, &parent, &kids, &nkids) || g_x_error) return 0;
    if (kids) X.Free(kids);
    if (root_out) *root_out = root;
    return parent == root ? 0 : parent;
}

/* Is the focus window the terminal's? xterm puts the focus on its top-level shell window, which is an ancestor of
 * the VT100 widget WINDOWID names; a terminal could as well put it on a child. Either way, but never the root. */
static int x11_is_terminal(unsigned long focus) {
    unsigned long w;
    int depth;
    if (focus == 0) return 0;                       /* None */
    if (focus == 1) return 1;                       /* PointerRoot: the focus follows the pointer; cannot tell */
    for (w = X.term, depth = 0; w && depth < 64; w = x11_parent(w, NULL), depth++)
        if (w == focus) return 1;
    for (w = focus, depth = 0; w && depth < 64; w = x11_parent(w, NULL), depth++)
        if (w == X.term) return 1;
    return 0;
}

static int x11_sym(const char *name, void *out) {
    void *s = dlsym(X.lib, name);
    if (!s) return 0;
    memcpy(out, &s, sizeof s);      /* object pointer to function pointer, the way POSIX says dlsym is used */
    return 1;
}

/* Opened in plat_init - before game.c's drop_privileges, after which OpenBSD's pledge allows no new connection
 * and unveil no new library. What is done with it later is reads and writes on the socket it already has. */
static int x11_open(char *why, size_t whyn) {
    static const char *const libs[] = { "libX11.so.6", "libX11.so", "/usr/X11R6/lib/libX11.so" };
    static const struct { unsigned char key; unsigned long sym; } syms[] = {
        { KEY_ESCAPE, 0xff1b }, { KEY_MINUS, '-' }, { KEY_EQUALS, '=' }, { KEY_BACK, 0xff08 },
        { KEY_TAB, 0xff09 }, { KEY_TAB, 0xfe20 /* ISO_Left_Tab */ }, { KEY_LBRACKET, '[' }, { KEY_RBRACKET, ']' },
        { KEY_RETURN, 0xff0d }, { KEY_LCONTROL, 0xffe3 }, { KEY_SEMICOLON, ';' }, { KEY_APOSTROPHE, '\'' },
        { KEY_GRAVE, '`' }, { KEY_LSHIFT, 0xffe1 }, { KEY_BACKSLASH, '\\' }, { KEY_COMMA, ',' },
        { KEY_PERIOD, '.' }, { KEY_SLASH, '/' }, { KEY_RSHIFT, 0xffe2 }, { KEY_MULTIPLY, 0xffaa },
        { KEY_LMENU, 0xffe9 }, { KEY_LMENU, 0xffe7 /* Meta_L */ }, { KEY_SPACE, ' ' }, { KEY_CAPITAL, 0xffe5 },
        { KEY_RCONTROL, 0xffe4 }, { KEY_RMENU, 0xffea }, { KEY_RMENU, 0xfe03 /* ISO_Level3_Shift */ },
        { KEY_HOME, 0xff50 }, { KEY_LEFT, 0xff51 }, { KEY_UP, 0xff52 }, { KEY_RIGHT, 0xff53 },
        { KEY_DOWN, 0xff54 }, { KEY_PRIOR, 0xff55 }, { KEY_NEXT, 0xff56 }, { KEY_END, 0xff57 },
        { KEY_INSERT, 0xff63 }, { KEY_DELETE, 0xffff },
    };
    const char *disp = getenv("DISPLAY"), *wid = getenv("WINDOWID"), *lib_name = NULL;
    char *end = NULL;
    int nkeys = 0;
    size_t i;
    if (!disp || !*disp) { snprintf(why, whyn, "DISPLAY is not set"); return 0; }
    if (!wid || !*wid) {
        snprintf(why, whyn, "WINDOWID is not set, so the terminal's X window is unknown");
        return 0;
    }
    X.term = strtoul(wid, &end, 0);
    if (!X.term || (end && *end)) { snprintf(why, whyn, "WINDOWID=\"%s\" is not a window id", wid); return 0; }
    for (i = 0; i < sizeof libs / sizeof libs[0] && !X.lib; i++) {
        X.lib = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
        lib_name = libs[i];
    }
    if (!X.lib) { snprintf(why, whyn, "libX11 could not be loaded"); return 0; }
    if (!x11_sym("XOpenDisplay", &X.OpenDisplay) || !x11_sym("XCloseDisplay", &X.CloseDisplay) ||
        !x11_sym("XQueryKeymap", &X.QueryKeymap) || !x11_sym("XKeysymToKeycode", &X.KeysymToKeycode) ||
        !x11_sym("XGetInputFocus", &X.GetInputFocus) || !x11_sym("XQueryTree", &X.QueryTree) ||
        !x11_sym("XFree", &X.Free) || !x11_sym("XSetErrorHandler", &X.SetErrorHandler)) {
        snprintf(why, whyn, "%s lacks a function this needs", lib_name);
        goto fail;
    }
    X.can_warp = x11_sym("XQueryPointer", &X.QueryPointer) && x11_sym("XWarpPointer", &X.WarpPointer) &&
                 x11_sym("XGetGeometry", &X.GetGeometry) && x11_sym("XFlush", &X.Flush);
    X.dpy = X.OpenDisplay(NULL);
    if (!X.dpy) { snprintf(why, whyn, "cannot open display \"%s\"", disp); goto fail; }
    X.SetErrorHandler(x11_on_error);
    {
        unsigned long root = 0, parent = 0, *kids = NULL;
        unsigned int nkids = 0;
        g_x_error = 0;
        if (!X.QueryTree(X.dpy, X.term, &root, &parent, &kids, &nkids) || g_x_error) {
            snprintf(why, whyn, "WINDOWID=0x%lx is not a window on display \"%s\"", X.term, disp);
            goto fail;
        }
        if (kids) X.Free(kids);
    }
    memset(T.x_key_of, 0, sizeof T.x_key_of);
    memset(T.x_owns, 0, sizeof T.x_owns);
    for (i = 0; i < 26 + 10 + sizeof syms / sizeof syms[0]; i++) {
        unsigned long sym;
        int key;
        unsigned char kc;
        if (i < 26) { sym = 'a' + i; key = ascii_key((unsigned char)sym); }
        else if (i < 36) { sym = '0' + (i - 26); key = ascii_key((unsigned char)sym); }
        else { sym = syms[i - 36].sym; key = syms[i - 36].key; }
        kc = X.KeysymToKeycode(X.dpy, sym);
        if (!kc || !key || T.x_key_of[kc]) continue;
        T.x_key_of[kc] = (unsigned char)key;
        if (!T.x_owns[key]) nkeys++;
        T.x_owns[key] = 1;
    }
    for (i = 0; i < 12; i++) {
        unsigned char kc = X.KeysymToKeycode(X.dpy, 0xffbe + i);          /* F1 - F12 */
        if (!kc || T.x_key_of[kc]) continue;
        T.x_key_of[kc] = (unsigned char)fkey((int)i + 1);
        T.x_owns[fkey((int)i + 1)] = 1;
        nkeys++;
    }
    if (!nkeys) { snprintf(why, whyn, "the X keyboard map has none of the keys this needs"); goto fail; }
    snprintf(why, whyn, "%s on display \"%s\", terminal window 0x%lx (WINDOWID), %d keys", lib_name, disp,
             X.term, nkeys);
    return 1;
fail:
    if (X.dpy) X.CloseDisplay(X.dpy);
    dlclose(X.lib);
    memset(&X, 0, sizeof X);
    return 0;
}

static void x11_close(void) {
    if (X.dpy) X.CloseDisplay(X.dpy);
    if (X.lib) dlclose(X.lib);
    memset(&X, 0, sizeof X);
}

/* The pointer, while it is grabbed: its motion since the last poll, then back to the middle of the terminal's
 * window. It is first taken only from inside that window - WINDOWID could name the wrong one, and the pointer is
 * never pulled in from elsewhere - and let go when the focus leaves. */
static void x11_pointer(double now) {
    unsigned long root = 0, child = 0;
    int rx = 0, ry = 0, wx = 0, wy = 0, cx, cy;
    unsigned int mask = 0;
    if (!X.can_warp || !T.grabbed || !T.x_focused || !T.focused) { T.x_pointer = 0; return; }
    if (!X.win_w || T.x_geom_stale || now - X.geom_at >= 1.0) {
        unsigned long groot = 0;
        int gx = 0, gy = 0;
        unsigned int w = 0, h = 0, bw = 0, depth = 0;
        T.x_geom_stale = 0;
        X.geom_at = now;
        g_x_error = 0;
        if (!X.GetGeometry(X.dpy, X.term, &groot, &gx, &gy, &w, &h, &bw, &depth) || g_x_error) w = h = 0;
        X.win_w = w;
        X.win_h = h;
    }
    if (X.win_w < 2 || X.win_h < 2) { T.x_pointer = 0; return; }
    g_x_error = 0;
    if (!X.QueryPointer(X.dpy, X.term, &root, &child, &rx, &ry, &wx, &wy, &mask) || g_x_error) {
        T.x_pointer = 0;                    /* on another screen */
        return;
    }
    cx = (int)(X.win_w / 2);
    cy = (int)(X.win_h / 2);
    if (T.x_pointer) {
        T.dx += wx - cx;
        T.dy += wy - cy;
    } else if (wx < 0 || wy < 0 || wx >= (int)X.win_w || wy >= (int)X.win_h) {
        return;
    } else {
        T.x_pointer = 1;
    }
    if (wx != cx || wy != cy) {
        X.WarpPointer(X.dpy, 0, X.term, 0, 0, 0, 0, cx, cy);
        X.Flush(X.dpy);
    }
}

/* Once a poll, at most every TTY_X11_POLL_MS: a round trip to the X server for the focus, one for the key state
 * when the keyboard is this tier's, and one or two for the pointer while it is grabbed. */
static void x11_poll(void) {
    char km[32];
    unsigned long focus = 0;
    int revert = 0;
    double now = now_seconds();
    if (!X.dpy || now - X.polled < TTY_X11_POLL_MS / 1000.0) return;
    X.polled = now;
    X.GetInputFocus(X.dpy, &focus, &revert);
    if (!X.focus_known || focus != X.focus) {
        X.focus = focus;
        X.focus_known = 1;
        T.x_focused = x11_is_terminal(focus);
    }
    if (T.input_tier == TTY_IN_X11) {
        memset(km, 0, sizeof km);
        X.QueryKeymap(X.dpy, km);
        x11_apply((const unsigned char *)km, T.x_focused);
    }
    x11_pointer(now);
}
#endif   /* TTY_HAVE_X11 */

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

/* A key the terminal reported in the legacy encoding, which says only "this key, now" - the X11 tier's keymap
 * decides it when it can, the timing tier otherwise. */
static void press(int key, int shift, int ctrl) {
    if (key <= 0) return;
    if (x11_covers(key)) {
        x11_vt_report(key);
        arrow_look(key);
        return;
    }
    if (T.input_tier == TTY_IN_X11 && !T.x_focused && T.x_owns[key] && !T.x_warned) {
        log_warn("platform: keyboard: keys arrive while X says the terminal window does not have the focus - "
                 "WINDOWID may name another window (tmux, screen?); timing those keys instead");
        T.x_warned = 1;
    }
    if (!x11_covers(KEY_LSHIFT)) timer_modifier(KEY_LSHIFT, shift);
    if (!x11_covers(KEY_LCONTROL)) timer_modifier(KEY_LCONTROL, ctrl);
    timer_report(key);
    arrow_look(key);
}

/* A key event of the kitty protocol: 1 press, 2 repeat, 3 release. Real releases, so nothing here expires. */
static void kitty_event(int key, int event) {
    if (key <= 0) return;
    if (event == 3) {
        key_request(key, 0, 0);
        T.key_src[key] = KSRC_NONE;
        return;
    }
    T.key_src[key] = KSRC_KITTY;
    key_request(key, 1, event == 2);
    arrow_look(key);
}

static void text_char(unsigned int cp) {
    if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp < 0xa0) || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff)
        return;
    if (cp >= 57344 && cp <= 63743) return;     /* the private use area: the kitty protocol's functional keys */
    emit_char(cp);
}

/* The focus went to another window (DECSET 1004's CSI O): nothing is reported while it is away, so nothing this
 * file holds down on its own account can stay down. The X11 tier's keys follow X's focus instead. */
static void focus_lost(void) {
    for (int k = 1; k < KEY_COUNT; k++) {
        if (T.key_src[k] != KSRC_TIMER && T.key_src[k] != KSRC_KITTY) continue;
        hold_end(k);
        key_request(k, 0, 0);
    }
    T.last_key = 0;
}

/* One CSI sequence, split up: the private marker ('<', '=', '>' or '?', else 0), the parameters as fields of
 * ':'-separated sub-parameters (-1 where one is left out), and the final byte (0 for a malformed sequence). */
enum { CSI_FIELDS = 4, CSI_SUBS = 8 };
typedef struct {
    int marker, final, nf;
    int ns[CSI_FIELDS];
    int f[CSI_FIELDS][CSI_SUBS];
} Csi;

static int csi_get(const Csi *c, int field, int sub, int dflt) {
    if (field >= c->nf || sub >= c->ns[field] || c->f[field][sub] < 0) return dflt;
    return c->f[field][sub];
}

static void csi_store(Csi *c, int field, int sub, int v) {
    if (field >= CSI_FIELDS || sub >= CSI_SUBS) return;
    c->f[field][sub] = v;
    if (c->ns[field] < sub + 1) c->ns[field] = sub + 1;
    if (c->nf < field + 1) c->nf = field + 1;
}

/* p is what follows "ESC [". Returns the bytes the sequence takes, final included, or 0 when it is not all there
 * yet; one that runs past 64 bytes without a final byte is junk and is dropped whole. */
static int csi_scan(const unsigned char *p, int n, Csi *c) {
    int j = 0, field = 0, sub = 0, have = 0, v = 0;
    memset(c, 0, sizeof *c);
    for (int a = 0; a < CSI_FIELDS; a++)
        for (int b = 0; b < CSI_SUBS; b++) c->f[a][b] = -1;
    if (j < n && p[j] >= '<' && p[j] <= '?') c->marker = p[j++];
    for (; j < n && p[j] >= 0x30 && p[j] <= 0x3f; j++) {
        unsigned char b = p[j];
        if (b >= '0' && b <= '9') {
            if (v < 10000000) v = v * 10 + (b - '0');
            have = 1;
        } else if (b == ':' || b == ';') {
            csi_store(c, field, sub, have ? v : -1);
            if (b == ':') sub++;
            else { field++; sub = 0; }
            v = 0;
            have = 0;
        }
    }
    if (have || field || sub) csi_store(c, field, sub, have ? v : -1);
    while (j < n && p[j] >= 0x20 && p[j] <= 0x2f) j++;      /* intermediate bytes */
    if (j >= n) return n >= 64 ? n : 0;
    if (p[j] >= 0x40 && p[j] <= 0x7e) {
        c->final = p[j];
        return j + 1;
    }
    return j > 0 ? j : 1;           /* a control byte inside a sequence: drop what came before it */
}

/* CSI code[:shifted[:base]] ; mods[:event] ; text u - a key in the kitty protocol, or, from a terminal not
 * speaking it (xterm's formatOtherKeys, say), a key with its modifiers in the same layout. */
static void parse_csi_u(const Csi *c) {
    int cp = csi_get(c, 0, 0, 0), shifted = csi_get(c, 0, 1, 0), base = csi_get(c, 0, 2, 0);
    int mods = csi_get(c, 1, 0, 1) - 1, event = csi_get(c, 1, 1, 1);
    int key = kitty_key(cp, base);
    if (mods < 0) mods = 0;
    if (T.input_tier != TTY_IN_KITTY) {
        if (key) press(key, (mods & 1) != 0, (mods & 4) != 0);
        if (!(mods & (2 | 4 | 8)) && cp >= 0x20) text_char((unsigned)((mods & 1) && shifted > 0 ? shifted : cp));
        return;
    }
    kitty_event(key, event);
    if (event == 3) return;
    if (c->nf >= 3 && c->ns[2] > 0 && c->f[2][0] > 0) {      /* the text it typed, as the terminal worked it out */
        for (int i = 0; i < c->ns[2]; i++)
            if (c->f[2][i] > 0) text_char((unsigned)c->f[2][i]);
        return;
    }
    /* No associated text (a terminal without flag 16): the codepoint, shifted the way the modifiers say. */
    if (mods & (2 | 4 | 8) || cp < 0x20) return;
    if ((mods & 1) && shifted > 0) cp = shifted;
    else if ((((mods & 1) != 0) != ((mods & 64) != 0)) && cp >= 'a' && cp <= 'z') cp -= 32;   /* shift, caps lock */
    text_char((unsigned)cp);
}

/* A plain byte, or a UTF-8 sequence, outside any escape sequence. Returns the bytes used, or 0 when a UTF-8
 * sequence is not all there yet. */
static int parse_plain(const unsigned char *p, int n) {
    unsigned char c = p[0];
    if (c >= 0x80) {
        int len = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 1;
        unsigned int cp = len == 4 ? c & 0x07u : len == 3 ? c & 0x0fu : c & 0x1fu;
        if (len == 1 || c > 0xf4) return 1;
        if (n < len) return 0;
        for (int i = 1; i < len; i++) {
            if ((p[i] & 0xc0) != 0x80) return i;
            cp = cp << 6 | (p[i] & 0x3fu);
        }
        text_char(cp);
        return len;
    }
    if (T.input_tier == TTY_IN_KITTY) {
        /* With every key reported as an escape sequence, a plain byte is not a key: it is pasted text. */
        if (c >= 0x20 && c < 0x7f) text_char(c);
        return 1;
    }
    if (c == 0x0d || c == 0x0a) { press(KEY_RETURN, 0, 0); return 1; }
    if (c == 0x09) { press(KEY_TAB, 0, 0); return 1; }
    if (c == 0x7f || c == 0x08) { press(KEY_BACK, 0, 0); return 1; }
    if (c < 0x20) {                           /* Ctrl + letter */
        int key = ascii_key((unsigned char)('a' + c - 1));
        if (key) press(key, 0, 1);
        return 1;
    }
    press(ascii_key(c), c >= 'A' && c <= 'Z', 0);
    if (c >= 0x20 && c < 0x7f) emit_char(c);
    return 1;
}

/* Consumes one sequence from T.in starting at 0; returns how many bytes it took, or 0 when the buffer holds only
 * the start of a sequence and more input is needed. */
static int parse_one(void) {
    unsigned char *p = T.in;
    int n = T.in_len, len, key = 0, shift = 0, ctrl = 0, mods;
    Csi c;
    if (n <= 0) return 0;
    if (p[0] != 0x1b) return parse_plain(p, n);
    if (n == 1) return 0;                     /* could be a lone ESC or the start of a sequence */
    if (p[1] == 'O' ) {
        if (n < 3) return 0;
        if (p[2] >= 'P' && p[2] <= 'S') press(fkey(p[2] - 'P' + 1), 0, 0);
        return 3;
    }
    if (p[1] != '[') {                        /* ESC then a character: Alt+key, treated as the bare key */
        if (T.input_tier != TTY_IN_KITTY) press(ascii_key(p[1]), 0, 0);
        return 2;
    }
    len = csi_scan(p + 2, n - 2, &c);
    if (len == 0) return 0;
    if (!c.final) return 2 + len;
    if (c.marker == '<') {                    /* SGR 1006 mouse: ESC [ < b ; x ; y M|m */
        int down = c.final == 'M', b = csi_get(&c, 0, 0, 0), px, py;
        if (c.final != 'M' && c.final != 'm') return 2 + len;
        mouse_cell(csi_get(&c, 1, 0, 0) - 1, csi_get(&c, 2, 0, 0) - 1);
        cell_to_logical(csi_get(&c, 1, 0, 0) - 1, csi_get(&c, 2, 0, 0) - 1, &px, &py);
        mouse_moved(px, py);
        if (b & 64) {                          /* wheel */
            if (down) emit_wheel((b & 3) == 0 ? 1 : -1);
        } else if (!(b & 32)) {                /* a press or a release, not motion */
            /* SGR numbers the buttons left, middle, right; platform.h has right before middle */
            static const int button_of[3] = { MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT };
            int btn = b & 3;
            if (btn <= 2) emit_button(button_of[btn], down);
        }
        return 2 + len;
    }
    if (c.marker) return 2 + len;             /* replies: CSI ? flags u (kitty), CSI ? ... c (device attributes) */
    if (c.final == 'I' && !c.nf) { T.focused = 1; return 2 + len; }
    if (c.final == 'O' && !c.nf) { T.focused = 0; focus_lost(); return 2 + len; }
    if (c.final == 'u') { parse_csi_u(&c); return 2 + len; }
    /* xterm's modifier parameter, 1 + 1*shift + 2*alt + 4*ctrl; under the kitty protocol, with the event type
     * after it as a sub-parameter */
    mods = csi_get(&c, 1, 0, 1) - 1;
    if (mods < 0) mods = 0;
    shift = (mods & 1) != 0;
    ctrl = (mods & 4) != 0;
    switch (c.final) {
    case 'A': key = KEY_UP; break;
    case 'B': key = KEY_DOWN; break;
    case 'C': key = KEY_RIGHT; break;
    case 'D': key = KEY_LEFT; break;
    case 'H': key = KEY_HOME; break;
    case 'F': key = KEY_END; break;
    case 'P': key = KEY_F1; break;
    case 'Q': key = KEY_F2; break;
    case 'S': key = KEY_F4; break;           /* not 'R': CSI 1;m R is also a cursor-position report */
    case 'Z': key = KEY_TAB; shift = 1; break;
    case '~':
        switch (csi_get(&c, 0, 0, 0)) {
        case 1: case 7: key = KEY_HOME; break;
        case 2: key = KEY_INSERT; break;
        case 3: key = KEY_DELETE; break;
        case 4: case 8: key = KEY_END; break;
        case 5: key = KEY_PRIOR; break;
        case 6: key = KEY_NEXT; break;
        case 11: case 12: case 13: case 14: key = fkey(csi_get(&c, 0, 0, 0) - 10); break;
        case 15: key = KEY_F5; break;
        case 17: case 18: case 19: case 20: case 21: key = fkey(csi_get(&c, 0, 0, 0) - 11); break;
        case 23: case 24: key = fkey(csi_get(&c, 0, 0, 0) - 12); break;
        default: break;
        }
        break;
    default: break;
    }
    if (!key) return 2 + len;
    if (T.input_tier == TTY_IN_KITTY) kitty_event(key, csi_get(&c, 1, 1, 1));
    else press(key, shift, ctrl);
    return 2 + len;
}

/* The bytes stashed in T.in, parsed as far as they go. `last`: nothing more arrives in this poll, so an ESC left
 * on its own is decided now. */
static void parse_stash(int last) {
    for (;;) {
        int used;
        if (T.in_len <= 0) break;
        used = parse_one();
        if (used <= 0) {
            /* An incomplete sequence: a bare ESC is only a bare ESC once nothing follows it. Under the kitty
             * protocol the Escape key is CSI 27 u, so a lone ESC there is far more likely the first byte of a
             * sequence split between two reads, and it is given until the next poll 50 ms on to be completed. */
            if (last && T.in_len == 1 && T.in[0] == 0x1b) {
                if (T.input_tier != TTY_IN_KITTY) {
                    press(KEY_ESCAPE, 0, 0);
                    T.in_len = 0;
                } else if (!T.esc_waiting) {
                    T.esc_waiting = 1;
                    T.esc_since = now_seconds();
                } else if (now_seconds() - T.esc_since >= 0.05) {
                    key_request(KEY_ESCAPE, 1, 0);
                    key_request(KEY_ESCAPE, 0, 0);
                    T.in_len = 0;
                    T.esc_waiting = 0;
                }
            }
            break;
        }
        T.esc_waiting = 0;
        T.in_len -= used;
        memmove(T.in, T.in + used, (size_t)T.in_len);
    }
}

#ifdef TTY_CURSES
/* The keys curses decoded from the terminfo entry, as platform.h's. */
static int curses_key(int k) {
    switch (k) {
    case TC_K_UP: return KEY_UP;
    case TC_K_DOWN: return KEY_DOWN;
    case TC_K_LEFT: return KEY_LEFT;
    case TC_K_RIGHT: return KEY_RIGHT;
    case TC_K_HOME: return KEY_HOME;
    case TC_K_END: return KEY_END;
    case TC_K_PGUP: return KEY_PRIOR;
    case TC_K_PGDN: return KEY_NEXT;
    case TC_K_INS: return KEY_INSERT;
    case TC_K_DEL: return KEY_DELETE;
    case TC_K_BACKSPACE: return KEY_BACK;
    case TC_K_ENTER: return KEY_RETURN;
    case TC_K_TAB: return KEY_TAB;
    default: return k >= TC_K_F1 && k < TC_K_F1 + 12 ? fkey(k - TC_K_F1 + 1) : 0;
    }
}

/* One thing curses read, handled as the VT parser handles the same thing arriving as bytes. */
static void curses_input(const TcInput *in) {
    static const int button_of[3] = { MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT };
    int key, px, py, b;
    switch (in->type) {
    case TC_IN_KEY:
        if (in->value == TC_K_FOCUS_IN) { T.focused = 1; break; }
        if (in->value == TC_K_FOCUS_OUT) { T.focused = 0; focus_lost(); break; }
        key = curses_key(in->value);
        if (!key) break;
        /* Under the kitty protocol curses only ever matches a key's legacy form, which the protocol keeps for a
         * press with no modifiers; its repeats and releases are CSI u forms no entry names, and come as bytes. */
        if (T.input_tier == TTY_IN_KITTY) kitty_event(key, 1);
        else press(key, (in->mods & TC_MOD_SHIFT) != 0, (in->mods & TC_MOD_CTRL) != 0);
        break;
    case TC_IN_MOUSE:
        mouse_cell(in->x, in->y);
        cell_to_logical(in->x, in->y, &px, &py);
        mouse_moved(px, py);
        /* Only changes: curses reports a drag (motion with a button held) as that button pressed again, which the
         * game must not see as a second click. */
        for (b = 0; b < 3; b++)
            if ((in->down & (1 << b)) && !T.input.buttons[button_of[b]]) emit_button(button_of[b], 1);
        for (b = 0; b < 3; b++)
            if ((in->up & (1 << b)) && T.input.buttons[button_of[b]]) emit_button(button_of[b], 0);
        if (in->wheel) emit_wheel(in->wheel);
        break;
    case TC_IN_RESIZE:
        tty_resized();
        break;
    default:
        break;
    }
}
#endif

static void read_input_vt(void) {
    unsigned char tmp[256];
    int got;
    if (!T.in_is_tty) return;
#ifdef TTY_HAVE_X11
    /* The key state first: the reports read below are then of keys it has already seen go down. The pointer
     * too, whichever tier the keyboard is. */
    x11_poll();
#endif
#ifdef TTY_CURSES
    if (T.curses) {
        /* Bytes are stashed for the parser; a decoded key, a mouse event or a resize first lets the parser have
         * the bytes that came before it, so that the order things were typed in is kept. */
        TcInput in;
        while (tc_read(&in)) {
            if (in.type == TC_IN_BYTE) {
                unsigned char byte = (unsigned char)in.value;
                tty_stash(&byte, 1);
                if (T.in_len >= (int)sizeof T.in - 16) parse_stash(0);
                continue;
            }
            parse_stash(0);
            curses_input(&in);
        }
        parse_stash(1);
        return;
    }
#endif
    while ((got = tty_raw_read(tmp, (int)sizeof tmp)) > 0) {
        tty_stash(tmp, got);
        if (got == (int)sizeof tmp) continue;
        break;
    }
    parse_stash(1);
}

/* ============================================================ input: choosing the tier
 *
 * Asked once, after the alternate screen is entered (the kitty flags belong to the screen they are pushed on) and
 * before game.c locks the OpenBSD sandbox (the X11 tier connects to the X server). */

/* CSI ? u, then CSI c. A terminal that knows the kitty protocol answers the first with its current flags; every
 * terminal answers the second (primary device attributes), so one that does not know the first is found out by
 * the second answer rather than by waiting out a timeout. Like the cursor-position report, anything else read
 * meanwhile - a key typed during start-up - is stashed for the parser. Returns the flags, or -1. */
static int tty_query_kitty(void) {
    unsigned char buf[512], rest[512];
    int have = 0, nrest = 0, flags = -1, got_da = 0;
    tty_puts("\x1b[?u\x1b[c");
    fflush(stdout);
    for (int waited = 0; waited < TTY_QUERY_MS && !got_da && have < (int)sizeof buf; ) {
        int n = tty_raw_read(buf + have, (int)sizeof buf - have);
        if (n <= 0) { plat_sleep_ms(2); waited += 2; continue; }
        have += n;
        for (int i = 0; i + 2 < have; i++) {
            Csi c;
            if (buf[i] != 0x1b || buf[i + 1] != '[') continue;
            if (csi_scan(buf + i + 2, have - i - 2, &c) > 0 && c.marker == '?' && c.final == 'c') got_da = 1;
        }
    }
    for (int i = 0; i < have; ) {
        Csi c;
        int len;
        if (buf[i] == 0x1b && i + 1 < have && buf[i + 1] == '[' &&
            (len = csi_scan(buf + i + 2, have - i - 2, &c)) > 0 && c.marker == '?' &&
            (c.final == 'u' || c.final == 'c')) {
            if (c.final == 'u') flags = csi_get(&c, 0, 0, 0);
            i += 2 + len;
            continue;
        }
        rest[nrest++] = buf[i++];
    }
    tty_stash(rest, nrest);
    return flags;
}

/* How looking around gets past the window's edge (see "Looking around" above): the X connection when there is one
 * that can warp - opened here for the pointer alone if the keyboard did not need it - else the edges. */
static void tty_pointer_select(void) {
    char why[256];
    snprintf(why, sizeof why, "not under X");
#ifdef TTY_HAVE_X11
    if (X.dpy || x11_open(why, sizeof why)) {
        if (X.can_warp) {
            log_info("platform: pointer: X11 - while grabbed, kept in the middle of terminal window 0x%lx with "
                     "XWarpPointer; motion in X pixels", X.term);
            return;
        }
        snprintf(why, sizeof why, "libX11 lacks XQueryPointer, XWarpPointer, XGetGeometry or XFlush");
    }
#endif
    log_info("platform: pointer: terminal reports only (%s) - at the window's edges the view keeps turning", why);
}

static void tty_input_select(void) {
    const char *want = getenv("SC_TTY_INPUT");
    char why[256];
    int flags;
    snprintf(why, sizeof why, "the terminal did not answer the kitty keyboard protocol query");
    if (want && (!*want || !strcmp(want, "auto"))) want = NULL;
    if (want && strcmp(want, "kitty") && strcmp(want, "x11") && strcmp(want, "timing")) {
        log_warn("platform: SC_TTY_INPUT=%s is not one of auto, kitty, x11, timing", want);
        want = NULL;
    }
#ifdef _WIN32
    if (!T.use_vt_input) {
        T.input_tier = T.in_is_tty ? TTY_IN_CONSOLE : TTY_IN_NONE;
        if (T.in_is_tty) log_info("platform: keyboard: Windows console records - real key presses and releases");
        return;
    }
#endif
    if (!T.in_is_tty) { T.input_tier = TTY_IN_NONE; return; }
    if (!want || !strcmp(want, "kitty")) {
        int can_ask = T.out_is_tty;
#if !defined(_WIN32) && !defined(SC_TTY_TEST)
        can_ask = can_ask && (g_raw_active || T.curses);    /* outside raw mode an answer would wait for a line */
#endif
        if (can_ask && tty_query_kitty() >= 0) {
            /* Pushed, then asked again: a terminal that took only some of the flags - no event types, say -
             * would never send a release, and is better served by the next tier. */
            char push[24];
            snprintf(push, sizeof push, "\x1b[>%du", (int)TTY_KITTY_FLAGS);
            tty_puts(push);
            g_kitty_pushed = 1;
            flags = tty_query_kitty();
            if (flags >= 0 && (flags & 2) && (flags & 8)) {
                T.input_tier = TTY_IN_KITTY;
                T.kitty_flags = flags;
                log_info("platform: keyboard: kitty keyboard protocol (flags %d) - real key presses, repeats and "
                         "releases", flags);
                tty_pointer_select();
                return;
            }
            tty_puts("\x1b[<u");
            fflush(stdout);
            g_kitty_pushed = 0;
            snprintf(why, sizeof why, "the terminal knows the kitty keyboard protocol but took flags %d, without "
                     "release events", flags);
        } else if (!can_ask) {
            snprintf(why, sizeof why, "the terminal cannot be asked anything (stdout is not it, or raw mode failed)");
        }
    } else {
        snprintf(why, sizeof why, "SC_TTY_INPUT=%s", want);
    }
#ifdef TTY_HAVE_X11
    if (!want || !strcmp(want, "x11")) {
        char xwhy[256];
        if (x11_open(xwhy, sizeof xwhy)) {
            T.input_tier = TTY_IN_X11;
            log_info("platform: keyboard: X11 key state - %s; the terminal gives the text (%s)", xwhy, why);
            tty_pointer_select();
            return;
        }
        size_t l = strlen(why);
        snprintf(why + l, sizeof why - l, "; no X11 key state: %s", xwhy);
    }
#endif
    T.input_tier = TTY_IN_TIMING;
    log_info("platform: keyboard: no key releases from this terminal (%s) - timing the auto-repeat instead; "
             "a key is held until its next report is due (repeat delay %d ms until measured)", why,
             (int)TTY_DELAY_ASSUMED_MS);
    tty_pointer_select();
}

static void tty_input_reset(void) {
    plat_input_init(&T.input, 512, PLAT_EVQ_DROP_NEW, 0);
    T.input.focused = 1;
    for (int k = 0; k < KEY_COUNT; k++) {
        T.key_edge[k] = -1.0;
        T.key_x_up[k] = -1.0;
    }
    T.rep_delay = TTY_DELAY_ASSUMED_MS / 1000.0;
    T.rep_interval = TTY_INTERVAL_ASSUMED_MS / 1000.0;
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
                mouse_cell(m->dwMousePosition.X - org_x, m->dwMousePosition.Y - org_y);
                cell_to_logical(m->dwMousePosition.X - org_x, m->dwMousePosition.Y - org_y, &px, &py);
                mouse_moved(px, py);
                if (m->dwEventFlags & MOUSE_WHEELED) {
                    emit_wheel((short)HIWORD(m->dwButtonState) > 0 ? 1 : -1);
                } else if (!(m->dwEventFlags & MOUSE_MOVED)) {
                    DWORD b = m->dwButtonState, changed = b ^ last_buttons;
                    if (changed & FROM_LEFT_1ST_BUTTON_PRESSED)
                        emit_button(MOUSE_LEFT, (b & FROM_LEFT_1ST_BUTTON_PRESSED) != 0);
                    if (changed & RIGHTMOST_BUTTON_PRESSED)
                        emit_button(MOUSE_RIGHT, (b & RIGHTMOST_BUTTON_PRESSED) != 0);
                    if (changed & FROM_LEFT_2ND_BUTTON_PRESSED)
                        emit_button(MOUSE_MIDDLE, (b & FROM_LEFT_2ND_BUTTON_PRESSED) != 0);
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

/* Only the VT path has to invent key-up, and only for the keys the timing tier holds; a console record says so
 * itself. Then the changes key_request held back for a tick go out. */
static void expire_keys(void) {
    if (!T.use_vt_input) return;
    expire_keys_vt();
    key_flush();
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
    else if (!strcmp(mode, "16")) g_want_mode = TTY_MODE_16;
    else if (!strcmp(mode, "8")) g_want_mode = TTY_MODE_8;
    else if (!strcmp(mode, "ascii")) g_want_mode = TTY_MODE_ASCII;
    else if (!strcmp(mode, "auto")) g_want_mode = TTY_MODE_AUTO;
    else log_warn("--tty-mode: '%s' is not one of auto, truecolor, 256, 16, 8, ascii", mode);
}

void tty_set_size(const char *spec) {
    int c = 0, r = 0;
    if (!spec || sscanf(spec, "%dx%d", &c, &r) != 2 || c < 8 || r < 4) {
        log_warn("--tty-size: expected COLSxROWS, got '%s'", spec ? spec : "(null)");
        return;
    }
    g_want_cols = c;
    g_want_rows = r;            /* the grid itself: the last-row reservation does not apply to it */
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

#ifdef TTY_CURSES
/* curses takes the terminal (src/tty_curses.c): the terminfo entry, the alternate screen, raw mode, keypad mode,
 * colours and the mouse, and the mode from what the entry turned out to have. Not for TERM=dumb, which has no
 * cursor addressing to draw with, and never for a stdout that is not a terminal (the caller checks): a capture is
 * the escape-sequence writer's job. Returns 1 when curses has it; 0, logged, when the writer by hand takes over. */
static int tty_curses_open(void) {
    const char *term = getenv("TERM");
    int want, colorterm = env_has("COLORTERM", "truecolor") || env_has("COLORTERM", "24bit");
    if (term && !strcmp(term, "dumb")) return 0;
    switch (T.forced_mode) {
    case TTY_MODE_TRUECOLOR: want = TC_WANT_DIRECT; break;
    case TTY_MODE_256:       want = TC_WANT_256; break;
    case TTY_MODE_16:        want = TC_WANT_16; break;
    case TTY_MODE_8:         want = TC_WANT_8; break;
    case TTY_MODE_ASCII:     want = TC_WANT_NONE; break;
    default:                 want = TC_WANT_AUTO; break;
    }
    if (!tc_open(want, colorterm, &T.cinfo)) {
        log_warn("platform: curses: %s - writing escape sequences by hand instead", T.cinfo.note);
        return 0;
    }
    T.curses = 1;
    g_screen_active = 1;
    switch (T.cinfo.color) {
    case TC_COLOR_DIRECT: T.mode = TTY_MODE_TRUECOLOR; break;
    case TC_COLOR_256:    T.mode = TTY_MODE_256; break;
    case TC_COLOR_16:     T.mode = TTY_MODE_16; break;
    case TC_COLOR_8:      T.mode = TTY_MODE_8; break;
    default:              T.mode = TTY_MODE_ASCII; break;
    }
    log_info("platform: curses: %s, terminfo entry %s, %d colours and %d pairs; mouse %s", T.cinfo.version,
             T.cinfo.term, T.cinfo.colors, T.cinfo.pairs,
             T.cinfo.curses_mouse ? "decoded by curses (SGR 1006)" : "SGR 1006, decoded here");
    log_info("platform: curses: locale %s", T.cinfo.locale);
    if (T.cinfo.note[0]) log_info("platform: curses: %s", T.cinfo.note);
    if (!T.cinfo.utf8) log_warn("platform: curses: without a UTF-8 locale U+2580 cannot be drawn - ASCII shading");
    return 1;
}
#define TTY_CURSES_MOUSE (T.curses && T.cinfo.curses_mouse)
#else
#define TTY_CURSES_MOUSE 0
#endif

int plat_init(const char *title, int width, int height) {
    (void)title; (void)width; (void)height;   /* --width / --height are the window's; --tty-render is this one */
    int lw, lh;
    memset(&T, 0, sizeof T);
    tty_input_reset();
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
#ifdef TTY_CURSES
    if (T.out_is_tty) tty_curses_open();
#endif
    if (!T.curses) {
        if (T.out_is_tty) tty_raw_on();
        T.mode = tty_detect_mode();
    }
    /* The grid is measured first: with no --tty-render, the logical size is derived from the terminal's shape. */
    tty_measure_grid();
    if (g_want_lw > 0 && g_want_lh > 0) { lw = g_want_lw; lh = g_want_lh; }
    else tty_default_logical(&lw, &lh);
    tty_apply_logical(lw, lh);
    tty_apply_grid();
    if (T.out_is_tty) {
        /* curses has already entered the alternate screen and hidden the cursor, each the entry's own way; the
         * modes below are in no terminfo entry, so they are sent as they are either way. */
        if (!T.curses) tty_puts("\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[2J");   /* alternate screen, no cursor, no
                                                                          * auto-wrap, clear */
        /* any-motion mouse tracking; and SGR 1006 coordinates unless curses asked for them itself (its XM) */
        tty_puts(TTY_CURSES_MOUSE ? "\x1b[?1003h" : "\x1b[?1003h\x1b[?1006h");
        if (T.use_vt_input) tty_puts("\x1b[?1004h");      /* focus reports, CSI I / CSI O */
        g_screen_active = 1;
        fflush(stdout);
    }
    /* Here and not earlier: the kitty flags are pushed on the screen they are for, the alternate one. And not
     * later: game.c locks the OpenBSD sandbox once this returns, and the X11 tier needs its connection by then. */
    tty_input_select();
    T.input.mouse_x = T.width / 2;
    T.input.mouse_y = T.height / 2;
    T.size_checked = now_seconds();
    T.inited = 1;
    log_info("platform: terminal - %dx%d cells from %s, %s, drawn %s, input %s", T.cols, T.rows,
             size_source_name(T.size_source),
             T.mode == TTY_MODE_TRUECOLOR ? "24-bit colour half-blocks" :
             T.mode == TTY_MODE_256 ? "256-colour half-blocks" :
             T.mode == TTY_MODE_16 ? "16-colour half-blocks" :
             T.mode == TTY_MODE_8 ? "8-colour half-blocks" : "ASCII shading",
             T.curses ? "through curses" : "by hand (escape sequences)",
             !T.in_is_tty ? "none (stdin is not a terminal)" :
             T.curses ? "curses' keys and the VT parser" :
             T.use_vt_input ? "raw VT sequences from the terminal" : "Windows console records");
    log_info("platform: rendering %dx%d%s, box-filtered to %dx%d at (%d,%d) of the %dx%d grid pixels",
             T.width, T.height, g_want_lw > 0 ? " (--tty-render)" : "",
             T.dst_w, T.dst_h, T.dst_x, T.dst_y, T.pix_w, T.pix_h);
    return 1;
}

void plat_shutdown(void) {
    tty_restore();
#ifdef TTY_HAVE_X11
    x11_close();
#endif
    if (T.input_tier == TTY_IN_TIMING)
        log_info("platform: keyboard: auto-repeat delay %d ms (%s), interval %d ms (%s)",
                 (int)(T.rep_delay * 1000.0 + 0.5), T.delay_measured ? "measured" : "assumed",
                 (int)(T.rep_interval * 1000.0 + 0.5), T.interval_measured ? "measured" : "assumed");
#ifdef TTY_CURSES
    if (T.curses) {
        const TcPairs *p = tc_pairs();
        log_info("platform: curses: %ld frames; colour pairs: %d of %d used, %ld defined, %ld found again, %ld "
                 "recycled, %ld taken from cells still showing them", T.frames, p->fresh - 1, p->n, p->defined,
                 p->hits, p->recycled, p->stolen);
        tc_close();
    }
#endif
    if (!T.curses && T.frames > 0)
        log_info("platform: %ld frames, %.0f bytes of escape sequences, %.0f a frame", T.frames, T.bytes_out,
                 T.bytes_out / (double)T.frames);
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
    case EV_MOUSE_DOWN: emit_button(e->key, 1); break;   /* at the pointer plat_inject_mouse put */
    case EV_MOUSE_UP:   emit_button(e->key, 0); break;
    case EV_RESIZE: log_warn("platform: --tty-render decides the framebuffer size; ignoring an injected resize"); break;
    default: plat_input_push(&T.input, e); break;
    }
}

void plat_inject_mouse(int x, int y, int dx, int dy) {
    if (x >= 0) T.input.mouse_x = x;
    if (y >= 0) T.input.mouse_y = y;
    T.dx += dx;
    T.dy += dy;
}

int plat_poll_event(Event *ev) {
    if (T.input.q_count == 0) {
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
    return plat_input_pop(&T.input, ev);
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

int plat_key_down(int key) { return plat_input_key_down(&T.input, key); }
int plat_mouse_down(int button) { return plat_input_button_down(&T.input, button); }

void plat_get_mouse(int *x, int *y) {
    if (x) *x = T.input.mouse_x;
    if (y) *y = T.input.mouse_y;
}

void plat_set_mouse(int x, int y) { T.input.mouse_x = x; T.input.mouse_y = y; }   /* [fgmisc] Mouse.setCursorPosition */

/* A grab means "report relative motion from here": by the X pointer, or the reports and the edges. */
void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (grab == T.grabbed) return;
    T.grabbed = grab;
    T.dx = T.dy = 0;
    T.x_pointer = 0;
    T.edge_armed = 0;
    T.edge_acc_x = T.edge_acc_y = 0.0;
    T.edge_last = now_seconds();
}

void plat_mouse_delta(int *dx, int *dy) {
    edge_turn();
    if (dx) *dx = T.dx;
    if (dy) *dy = T.dy;
    T.dx = T.dy = 0;
}

/* ============================================================ clock, clipboard, links */

#ifdef SC_TTY_TEST

static double now_seconds(void) { return g_test_now; }      /* the unit test's clock; sleeping advances it */
void plat_sleep_ms(int ms) { if (ms > 0) g_test_now += ms / 1000.0; }

#else

static double now_seconds(void) { return plat_mono_seconds(); }
void plat_sleep_ms(int ms) { if (ms > 0) sc_sleep_ms(ms); }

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

/* A GL thread of its own (platform.h): this backend has one context and no second to give, so the loading screen
 * draws on the main thread. */
PlatGLThread *plat_gl_thread_start(void (*fn)(PlatGLThread *t, void *arg), void *arg) { (void)fn; (void)arg; return NULL; }
void plat_gl_thread_size(PlatGLThread *t, int *w, int *h) { (void)t; plat_get_size(w, h); }
void plat_gl_thread_swap(PlatGLThread *t) { (void)t; }
void plat_gl_thread_lock(PlatGLThread *t) { (void)t; }
void plat_gl_thread_unlock(PlatGLThread *t) { (void)t; }
void plat_gl_thread_join(PlatGLThread *t) { (void)t; }
