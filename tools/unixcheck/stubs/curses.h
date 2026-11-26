/* Stub <curses.h> for type-checking src/tty_curses.c on Windows (check_tty_curses.c), which has no curses.
 *
 * The prototypes are ncurses' own, copied from its curses.h for every function and constant that file uses; the
 * key codes and mouse masks are ncurses' values. Which curses to be is chosen with SC_STUB_CURSES, because the
 * file is compiled three ways and each must be right:
 *   6  ncurses 6.x (the default): Linux, FreeBSD, pkgsrc. Extended colours and pairs, mouse version 2 (wheel down
 *      is button 5), const char * in the terminfo calls.
 *   5  OpenBSD's base libcurses, which is ncurses 5.7 (20081102): no init_extended_pair, mouse version 1 (six bits
 *      a button, no button 5), NCURSES_CONST empty so the terminfo calls take a plain char *.
 *   0  an X/Open curses that is not ncurses, as NetBSD's base libcurses is: no NCURSES_* macros, no mouse, no
 *      keyok, key_defined or curses_version.
 * Placeholders where only the name matters (the WINDOW and SCREEN types are opaque, as they are to a program). */
#ifndef STUB_CURSES_H
#define STUB_CURSES_H

#include <stdio.h>
#include <wchar.h>

#ifndef SC_STUB_CURSES
#define SC_STUB_CURSES 6
#endif

#if SC_STUB_CURSES == 6
#define NCURSES_VERSION_MAJOR 6
#define NCURSES_VERSION_MINOR 5
#define NCURSES_VERSION_PATCH 20240427
#define NCURSES_VERSION "6.5"
#define NCURSES_EXT_FUNCS 20240427
#define NCURSES_EXT_COLORS 20240427
#define NCURSES_MOUSE_VERSION 2
#define NCURSES_CONST const
#elif SC_STUB_CURSES == 5
#define NCURSES_VERSION_MAJOR 5
#define NCURSES_VERSION_MINOR 7
#define NCURSES_VERSION_PATCH 20081102
#define NCURSES_VERSION "5.7"
#define NCURSES_EXT_FUNCS 20081102
#define NCURSES_MOUSE_VERSION 1
#define NCURSES_CONST /* nothing */
#else
#define NCURSES_CONST const
#endif

typedef unsigned char NCURSES_BOOL;
#ifndef bool
#define bool NCURSES_BOOL
#endif
#define TRUE 1
#define FALSE 0
#define OK 0
#define ERR (-1)

typedef unsigned int chtype;
typedef chtype attr_t;
#define A_NORMAL 0U
#define WA_NORMAL A_NORMAL

typedef struct _win_st WINDOW;
typedef struct screen SCREEN;
typedef struct {
    attr_t attr;
    wchar_t chars[5];
    int ext_color;
} cchar_t;

extern WINDOW *stdscr;
extern WINDOW *curscr;
extern int LINES;
extern int COLS;
extern int COLORS;
extern int COLOR_PAIRS;

/* key codes, ncurses' (octal, as its header writes them) */
#define KEY_CODE_YES 0400
#define KEY_MIN 0401
#define KEY_DOWN 0402
#define KEY_UP 0403
#define KEY_LEFT 0404
#define KEY_RIGHT 0405
#define KEY_HOME 0406
#define KEY_BACKSPACE 0407
#define KEY_F0 0410
#define KEY_F(n) (KEY_F0 + (n))
#define KEY_DC 0512
#define KEY_IC 0513
#define KEY_SF 0520
#define KEY_SR 0521
#define KEY_NPAGE 0522
#define KEY_PPAGE 0523
#define KEY_ENTER 0527
#define KEY_A1 0534
#define KEY_A3 0535
#define KEY_B2 0536
#define KEY_C1 0537
#define KEY_C3 0540
#define KEY_BTAB 0541
#define KEY_END 0550
#define KEY_SDC 0577
#define KEY_SEND 0602
#define KEY_SHOME 0607
#define KEY_SIC 0610
#define KEY_SLEFT 0611
#define KEY_SNEXT 0612
#define KEY_SPREVIOUS 0614
#define KEY_SRIGHT 0622
#define KEY_RESIZE 0632
#define KEY_MAX 0777

#ifdef NCURSES_MOUSE_VERSION
#define KEY_MOUSE 0631
typedef unsigned long mmask_t;
typedef struct {
    short id;
    int x, y, z;
    mmask_t bstate;
} MEVENT;
#if NCURSES_MOUSE_VERSION > 1
#define NCURSES_MOUSE_MASK(b, m) ((m) << (((b) - 1) * 5))
#else
#define NCURSES_MOUSE_MASK(b, m) ((m) << (((b) - 1) * 6))
#endif
#define NCURSES_BUTTON_RELEASED 001UL
#define NCURSES_BUTTON_PRESSED 002UL
#define NCURSES_BUTTON_CLICKED 004UL
#define BUTTON1_RELEASED NCURSES_MOUSE_MASK(1, NCURSES_BUTTON_RELEASED)
#define BUTTON1_PRESSED NCURSES_MOUSE_MASK(1, NCURSES_BUTTON_PRESSED)
#define BUTTON1_CLICKED NCURSES_MOUSE_MASK(1, NCURSES_BUTTON_CLICKED)
#define BUTTON2_RELEASED NCURSES_MOUSE_MASK(2, NCURSES_BUTTON_RELEASED)
#define BUTTON2_PRESSED NCURSES_MOUSE_MASK(2, NCURSES_BUTTON_PRESSED)
#define BUTTON2_CLICKED NCURSES_MOUSE_MASK(2, NCURSES_BUTTON_CLICKED)
#define BUTTON3_RELEASED NCURSES_MOUSE_MASK(3, NCURSES_BUTTON_RELEASED)
#define BUTTON3_PRESSED NCURSES_MOUSE_MASK(3, NCURSES_BUTTON_PRESSED)
#define BUTTON3_CLICKED NCURSES_MOUSE_MASK(3, NCURSES_BUTTON_CLICKED)
#define BUTTON4_RELEASED NCURSES_MOUSE_MASK(4, NCURSES_BUTTON_RELEASED)
#define BUTTON4_PRESSED NCURSES_MOUSE_MASK(4, NCURSES_BUTTON_PRESSED)
#if NCURSES_MOUSE_VERSION > 1
#define BUTTON5_RELEASED NCURSES_MOUSE_MASK(5, NCURSES_BUTTON_RELEASED)
#define BUTTON5_PRESSED NCURSES_MOUSE_MASK(5, NCURSES_BUTTON_PRESSED)
#define REPORT_MOUSE_POSITION NCURSES_MOUSE_MASK(6, 0010UL)
#else
#define REPORT_MOUSE_POSITION NCURSES_MOUSE_MASK(5, 0010UL)
#endif
#define ALL_MOUSE_EVENTS (REPORT_MOUSE_POSITION - 1)
extern mmask_t mousemask(mmask_t newmask, mmask_t *oldmask);
extern int getmouse(MEVENT *event);
extern int mouseinterval(int erval);
#endif

extern SCREEN *newterm(NCURSES_CONST char *type, FILE *outfd, FILE *infd);
extern SCREEN *set_term(SCREEN *new_screen);
extern void delscreen(SCREEN *sp);
extern int endwin(void);
extern int raw(void);
extern int noecho(void);
extern int nonl(void);
extern int intrflush(WINDOW *win, bool bf);
extern int keypad(WINDOW *win, bool bf);
extern int nodelay(WINDOW *win, bool bf);
extern int meta(WINDOW *win, bool bf);
extern int leaveok(WINDOW *win, bool bf);
extern int scrollok(WINDOW *win, bool bf);
extern int clearok(WINDOW *win, bool bf);
extern int typeahead(int fd);
extern int curs_set(int visibility);
extern bool has_colors(void);
extern int start_color(void);
extern int init_pair(short pair, short f, short b);
extern char *tigetstr(NCURSES_CONST char *capname);
extern int tigetnum(NCURSES_CONST char *capname);
extern int tigetflag(NCURSES_CONST char *capname);
extern int resizeterm(int lines_, int columns_);
extern int werase(WINDOW *win);
extern int wnoutrefresh(WINDOW *win);
extern int doupdate(void);
extern int wgetch(WINDOW *win);
extern int mvwaddch(WINDOW *win, int y, int x, const chtype ch);
extern int mvwadd_wch(WINDOW *win, int y, int x, const cchar_t *wch);
extern int getmaxx(const WINDOW *win);
extern int getmaxy(const WINDOW *win);
#define getmaxyx(win, y, x) ((y) = getmaxy(win), (x) = getmaxx(win))

#if SC_STUB_CURSES == 6
extern int setcchar(cchar_t *wcval, const wchar_t *wch, const attr_t attrs, short color_pair, const void *opts);
extern int init_extended_pair(int pair, int f, int b);
#else
extern int setcchar(cchar_t *wcval, const wchar_t *wch, const attr_t attrs, short color_pair, void *opts);
#endif

#ifdef NCURSES_VERSION
extern int keyok(int keycode, bool enable);
extern int key_defined(const char *definition);
extern const char *curses_version(void);
#endif

#endif /* STUB_CURSES_H */
