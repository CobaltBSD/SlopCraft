/* tty_curses.h - ncurses beneath the terminal front end (src/platform_tty.c, make tty on Unix).
 *
 * Why a file of its own: <curses.h> defines KEY_UP, KEY_LEFT, KEY_F(n), KEY_HOME, KEY_END and many more as macros,
 * and platform.h defines the same names as the game's key codes, so the two can never meet in one translation unit.
 * Everything that touches curses is in src/tty_curses.c; what crosses over is this header, in names of its own.
 *
 * The colour pair cache (TcPairs) is plain C with no curses in it, so that tests/test_tty_input.c can drive it on a
 * machine with no curses at all. The rest is compiled only with -DSC_TTY_CURSES, which "make tty" passes when the
 * curses probe (tools/gen/curses.sh) finds a wide-character curses to link. */
#ifndef SC_TTY_CURSES_H
#define SC_TTY_CURSES_H

#include <stddef.h>

/* ------------------------------------------------------------------------------------- the colour pair cache
 *
 * curses draws a cell in a colour PAIR, a numbered (foreground, background) slot the program defines with
 * init_pair, and a terminal has a fixed number of them (COLOR_PAIRS: 64 on an 8-colour terminal, 32767 or 65536 on
 * a 256-colour or direct-colour one). The half-block picture needs one pair per distinct (upper, lower) colour
 * combination on the screen. So pairs are handed out on demand and taken back by reference count: a pair is in use
 * while some cell of the screen is drawn in it, and one that no cell uses any more goes on a least-recently-released
 * list, from which the next new combination takes its slot. Redefining a pair that a cell still shows would repaint
 * that cell in the wrong colours (curses repaints every cell of a redefined pair), so that only happens - "stolen" -
 * when every pair is on the screen at once, i.e. on a terminal with more cells than pairs. */
typedef struct {
    int n;                      /* usable pairs, numbered 1..n (pair 0 is curses' own default) */
    int fresh;                  /* the lowest pair never handed out yet */
    int *fg, *bg;               /* what each pair is defined as */
    int *refs;                  /* how many cells use it */
    int *lru_prev, *lru_next;   /* the unused list, least recently released at the head */
    int lru_head, lru_tail;
    int *chain, *bucket;        /* hash of (fg, bg) -> pair */
    unsigned hmask;
    int steal_at;
    long hits, defined, recycled, stolen;
} TcPairs;

int  tcp_init(TcPairs *p, int npairs);          /* 1, or 0 when out of memory */
void tcp_free(TcPairs *p);
/* The pair for (fg, bg), with one more reference. *define is set to 1 when the pair is new or reused and has to be
 * (re)defined with init_pair before it is drawn with; to 0 when it already shows exactly these colours. */
int  tcp_get(TcPairs *p, int fg, int bg, int *define);
void tcp_put(TcPairs *p, int pair);             /* one reference fewer; pair 0 is ignored */

/* ------------------------------------------------------------------------------------- the curses half */

/* How many colours the terminal was found to have, best first. */
enum { TC_COLOR_NONE, TC_COLOR_8, TC_COLOR_16, TC_COLOR_256, TC_COLOR_DIRECT };
/* What --tty-mode asked for, in this file's terms. */
enum { TC_WANT_AUTO, TC_WANT_DIRECT, TC_WANT_256, TC_WANT_16, TC_WANT_8, TC_WANT_NONE };

/* The keys curses decodes from terminfo, in names that do not collide with either side's KEY_*. */
enum {
    TC_K_NONE, TC_K_UP, TC_K_DOWN, TC_K_LEFT, TC_K_RIGHT, TC_K_HOME, TC_K_END, TC_K_PGUP, TC_K_PGDN,
    TC_K_INS, TC_K_DEL, TC_K_BACKSPACE, TC_K_ENTER, TC_K_TAB, TC_K_FOCUS_IN, TC_K_FOCUS_OUT,
    TC_K_F1 = 32                /* TC_K_F1 + n - 1 for F1..F12 */
};
enum { TC_MOD_SHIFT = 1, TC_MOD_ALT = 2, TC_MOD_CTRL = 4 };   /* xterm's modifier parameter minus one */

enum { TC_IN_BYTE = 1, TC_IN_KEY, TC_IN_MOUSE, TC_IN_RESIZE };
typedef struct {
    int type;                   /* TC_IN_* */
    int value;                  /* TC_IN_BYTE: the byte. TC_IN_KEY: TC_K_* */
    int mods;                   /* TC_IN_KEY: TC_MOD_* */
    int x, y;                   /* TC_IN_MOUSE: the cell, 0-based from the top left */
    int down, up;               /* TC_IN_MOUSE: buttons pressed and released, bit 0 left, 1 middle, 2 right */
    int wheel;                  /* TC_IN_MOUSE: +1 a notch up, -1 down */
} TcInput;

typedef struct {
    char term[64];              /* the terminfo entry in use, which is $TERM unless `note` says otherwise */
    char note[200];             /* why another entry was taken, or why curses could not start at all */
    char version[64];           /* curses_version() */
    char locale[160];           /* LC_CTYPE as curses will use it, and where it came from */
    int utf8;                   /* the locale is UTF-8: U+2580 can be drawn */
    int color;                  /* TC_COLOR_* */
    int colors, pairs;          /* COLORS and COLOR_PAIRS */
    int rgb_numbers;            /* a direct-colour entry: colour numbers are 0xRRGGBB, except that 0-7 are still the
                                 * terminal's eight palette colours (terminfo's setaf says so) */
    int curses_mouse;           /* mouse reports are decoded by curses (KEY_MOUSE); else the caller enables SGR 1006
                                 * itself and the reports come through as bytes */
} TcInfo;

#ifdef SC_TTY_CURSES
/* Sets the terminal up: locale, terminfo entry, newterm on stdout/stdin, raw, no echo, keypad, no delay, no
 * cursor, colours, mouse. `colorterm_direct` is whether $COLORTERM says truecolor or 24bit. Returns 1, or 0 with
 * info->note saying why - nothing has been done to the terminal then. */
int  tc_open(int want, int colorterm_direct, TcInfo *info);
void tc_end(void);              /* endwin: the terminal as it was. Twice is harmless; so is a signal handler */
void tc_close(void);            /* tc_end, then everything freed */
void tc_size(int *cols, int *rows);
void tc_resize(int cols, int rows);              /* resizeterm, and every cell forgotten */
void tc_cell(int col, int row, int fg, int bg);  /* U+2580 with fg above and bg below, in curses colour numbers */
void tc_char(int col, int row, int ch);          /* one ASCII character in the default colours */
void tc_flush(void);            /* wnoutrefresh + doupdate: what changed goes out */
void tc_redraw(void);           /* the whole screen again at the next flush */
int  tc_read(TcInput *in);      /* 1 and the next thing typed, or 0 when there is nothing */
const TcPairs *tc_pairs(void);
#endif

#endif /* SC_TTY_CURSES_H */
