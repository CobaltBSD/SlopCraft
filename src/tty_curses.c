/* tty_curses.c - the terminal front end's curses half: terminal setup and teardown, terminfo, the frame's cells,
 * colour pairs, and the keys and mouse reports curses decodes. Everything else about the front end - the scaler,
 * the keyboard tiers, the kitty protocol, the X11 key state - is src/platform_tty.c, which calls this file through
 * src/tty_curses.h and never includes <curses.h> (see that header for why).
 *
 * What curses brings over writing escape sequences by hand:
 *   - the terminal is described by terminfo, not assumed to be an xterm: the alternate screen, cursor movement,
 *     colour, keypad mode and the cursor's visibility are each the entry's own string, and a terminal that lacks
 *     one is driven without it;
 *   - output is diffed: the frame goes into stdscr, and doupdate() sends only what differs from what the terminal
 *     shows, with the cheapest cursor motion the entry offers (relative moves, a repeated character, a rewrite of
 *     a couple of unchanged cells in place of a move), which is what matters over ssh;
 *   - the bottom-right cell is drawn like any other (curses knows how to write it without scrolling), so the whole
 *     window is picture where the escape-sequence writer had to leave the last row empty;
 *   - the keys come decoded from the entry (keypad mode, kcuu1, kf1 and the modifier forms kUP5, kf13 ...), and the
 *     mouse too where curses can decode the SGR 1006 form (ncurses 6 with an entry whose XM capability asks for it).
 *
 * Colour. curses draws in colour PAIRS (tty_curses.h explains the cache). On a 256-colour entry the picture is the
 * xterm cube as before, and with ncurses 6's 65536 pairs every (upper, lower) combination of the 240 colours fits
 * at once, so a pair is defined the first time it is seen and never again. 24-bit colour is possible only through a
 * DIRECT-colour terminfo entry (xterm-direct, tmux-direct, kitty-direct, foot-direct ...: colors#0x1000000, the
 * colour number is the RGB value) and ncurses 6.1's extended pairs, and exact colours mean that nearly every changed
 * cell is a combination never seen before: pairs are then recycled constantly, and ncurses repaints every cell of a
 * redefined pair, scanning the screen for them. So 24-bit through curses costs CPU in proportion to the cells that
 * change, and is the default only where it can be had at all: when $COLORTERM says truecolor or 24bit and $TERM is
 * not a direct-colour entry, the entry's -direct sibling is used for it if terminfo has one. Where it has not, or
 * the curses is older than 6.1 (OpenBSD's base curses is ncurses 5.7), the picture is 256 colours, and the log
 * says why. The escape-sequence writer in src/platform_tty.c, which sends SGR 38;2 itself, is still what a Windows
 * build uses and what a Unix build uses when curses cannot start ($TERM unknown) or stdout is not a terminal. */

#ifdef SC_TTY_CURSES
/* The wide-character half of curses (cchar_t, setcchar, wadd_wch): ncurses shows it with NCURSES_WIDECHAR, an X/Open
 * curses with _XOPEN_SOURCE_EXTENDED. Both before the first header. */
#ifndef NCURSES_WIDECHAR
#define NCURSES_WIDECHAR 1
#endif
#ifndef _XOPEN_SOURCE_EXTENDED
#define _XOPEN_SOURCE_EXTENDED 1
#endif
#endif

#include "tty_curses.h"

#include <stdlib.h>
#include <string.h>

/* ============================================================ the colour pair cache (no curses here) */

static unsigned tcp_hash(const TcPairs *p, int fg, int bg) {
    unsigned h = (unsigned)fg * 0x9E3779B1u ^ ((unsigned)bg + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15;
    return h & p->hmask;
}

int tcp_init(TcPairs *p, int npairs) {
    unsigned nb = 16;
    size_t m;
    memset(p, 0, sizeof *p);
    if (npairs < 1) return 0;
    while (nb < (unsigned)npairs * 2u) nb <<= 1;
    m = (size_t)npairs + 1;
    p->n = npairs;
    p->fresh = 1;
    p->hmask = nb - 1;
    p->fg = (int *)calloc(m, sizeof(int));
    p->bg = (int *)calloc(m, sizeof(int));
    p->refs = (int *)calloc(m, sizeof(int));
    p->lru_prev = (int *)calloc(m, sizeof(int));
    p->lru_next = (int *)calloc(m, sizeof(int));
    p->chain = (int *)calloc(m, sizeof(int));
    p->bucket = (int *)calloc(nb, sizeof(int));
    if (!p->fg || !p->bg || !p->refs || !p->lru_prev || !p->lru_next || !p->chain || !p->bucket) {
        tcp_free(p);
        return 0;
    }
    return 1;
}

void tcp_free(TcPairs *p) {
    free(p->fg);
    free(p->bg);
    free(p->refs);
    free(p->lru_prev);
    free(p->lru_next);
    free(p->chain);
    free(p->bucket);
    memset(p, 0, sizeof *p);
}

static void tcp_unlink(TcPairs *p, int i) {
    int a = p->lru_prev[i], b = p->lru_next[i];
    if (a) p->lru_next[a] = b; else p->lru_head = b;
    if (b) p->lru_prev[b] = a; else p->lru_tail = a;
    p->lru_prev[i] = p->lru_next[i] = 0;
}

static void tcp_append(TcPairs *p, int i) {
    p->lru_prev[i] = p->lru_tail;
    p->lru_next[i] = 0;
    if (p->lru_tail) p->lru_next[p->lru_tail] = i; else p->lru_head = i;
    p->lru_tail = i;
}

static void tcp_unhash(TcPairs *p, int i) {
    int *link = &p->bucket[tcp_hash(p, p->fg[i], p->bg[i])];
    while (*link && *link != i) link = &p->chain[*link];
    if (*link) *link = p->chain[i];
    p->chain[i] = 0;
}

int tcp_get(TcPairs *p, int fg, int bg, int *define) {
    unsigned h = tcp_hash(p, fg, bg);
    int i;
    for (i = p->bucket[h]; i; i = p->chain[i]) {
        if (p->fg[i] != fg || p->bg[i] != bg) continue;
        if (!p->refs[i]++) tcp_unlink(p, i);        /* it was unused: off the list */
        p->hits++;
        *define = 0;
        return i;
    }
    if (p->fresh <= p->n) {
        i = p->fresh++;
    } else if (p->lru_head) {
        i = p->lru_head;
        tcp_unlink(p, i);
        tcp_unhash(p, i);
        p->recycled++;
    } else {
        /* Every pair is on the screen. Take one anyway, round robin: the cells it is on are repainted in these
         * colours until they are drawn again, and its references carry over to them. */
        i = 1 + p->steal_at++ % p->n;
        tcp_unhash(p, i);
        p->stolen++;
    }
    p->fg[i] = fg;
    p->bg[i] = bg;
    p->chain[i] = p->bucket[h];
    p->bucket[h] = i;
    p->refs[i]++;
    p->defined++;
    *define = 1;
    return i;
}

void tcp_put(TcPairs *p, int pair) {
    if (pair <= 0 || pair > p->n || p->refs[pair] <= 0) return;
    if (!--p->refs[pair]) tcp_append(p, pair);
}

#ifdef SC_TTY_CURSES   /* ============================================ curses */

#include <stdio.h>
#include <locale.h>
#include <langinfo.h>
#include <unistd.h>
#include <wchar.h>
#include <curses.h>
#include <term.h>       /* setupterm, del_curterm. Last: it defines a macro for every capability name */

/* ncurses 6.1 and later: init_extended_pair, pair numbers beyond 32767 in a cchar_t, colour numbers beyond 32767
 * (a direct-colour entry's 0xRRGGBB). Older, and every other curses: short pairs and colours. */
#if defined(NCURSES_VERSION_MAJOR) && defined(NCURSES_EXT_FUNCS) && \
    (NCURSES_VERSION_MAJOR > 6 || (NCURSES_VERSION_MAJOR == 6 && NCURSES_VERSION_MINOR >= 1))
#define TC_EXT 1
#else
#define TC_EXT 0
#endif

#if defined(NCURSES_MOUSE_VERSION) && NCURSES_MOUSE_VERSION > 1
#define TC_MOUSE 1
#else
#define TC_MOUSE 0
#endif

enum { TC_XKEYS = 96 };

static struct {
    SCREEN *scr;
    int open, ended;
    int color;                  /* TC_COLOR_* */
    int ncols, nrows;           /* stdscr's size, which is what `cell` covers */
    int *cell;                  /* the pair each cell is drawn in, 0 for none */
    TcPairs pairs;
    struct { int code; unsigned char key, mods; } xkeys[TC_XKEYS];   /* the modifier forms terminfo names */
    int nxkeys;
} C;

#ifdef NCURSES_VERSION      /* the extended capabilities it checks are ncurses' */
static int tc_valid(const char *s) { return s && s != (const char *)-1 && *s; }
#endif

/* ------------------------------------------------------------ the locale */

static int tc_codeset_utf8(void) {
    const char *cs = nl_langinfo(CODESET);
    return cs && (strstr(cs, "UTF-8") || strstr(cs, "utf-8") || strstr(cs, "UTF8") || strstr(cs, "utf8"));
}

/* curses writes a wide character in the multibyte encoding of LC_CTYPE, so U+2580 needs a UTF-8 one. The
 * environment's is taken when it is UTF-8. When it is not - typically nothing set at all, which is the "C" locale,
 * as on an OpenBSD box reached over ssh from a UTF-8 terminal - a UTF-8 locale is set instead, which is what the
 * escape-sequence writer always assumed anyway (it sent U+2580 as UTF-8 whatever the locale). It goes into the
 * environment as well: the Forge layer's JVM calls setlocale(LC_ALL, "") when it starts, which would otherwise put
 * the old one back under curses' feet. */
static void tc_locale(TcInfo *info) {
    static const char *const utf8[] = { "C.UTF-8", "en_US.UTF-8", "C.utf8", "en_US.utf8" };
    const char *env = setlocale(LC_CTYPE, "");
    char was[64];
    size_t i;
    snprintf(was, sizeof was, "%s", env ? env : "C");
    if (env && tc_codeset_utf8()) {
        snprintf(info->locale, sizeof info->locale, "%s, from the environment", was);
        info->utf8 = 1;
        return;
    }
    for (i = 0; i < sizeof utf8 / sizeof utf8[0]; i++) {
        const char *all = getenv("LC_ALL");
        if (!setlocale(LC_CTYPE, utf8[i]) || !tc_codeset_utf8()) continue;
        setenv(all && *all ? "LC_ALL" : "LC_CTYPE", utf8[i], 1);
        snprintf(info->locale, sizeof info->locale, "%s, set because the environment's (%s) is not UTF-8", utf8[i],
                 was);
        info->utf8 = 1;
        return;
    }
    setlocale(LC_CTYPE, env ? "" : "C");
    snprintf(info->locale, sizeof info->locale, "%s, which is not UTF-8, and no UTF-8 locale is installed", was);
}

/* ------------------------------------------------------------ choosing the terminfo entry */

/* How many colours an entry declares, -1 when terminfo has no such entry; *direct when it is a direct-colour
 * one that this curses can use. Read with setupterm alone, which loads the entry and sends nothing. */
static int tc_probe(const char *name, int *direct) {
    int err = 0, n;
    *direct = 0;
    if (setupterm((char *)name, STDOUT_FILENO, &err) != OK) return -1;
    n = tigetnum((char *)"colors");
    *direct = TC_EXT && n >= 0x1000000;
    del_curterm(cur_term);
    return n < 0 ? 0 : n;
}

/* $TERM without its colour suffix: xterm-256color -> xterm, tmux-direct -> tmux. */
static void tc_base(const char *term, char *out, size_t n) {
    static const char *const suffix[] = { "-256color", "-88color", "-16color", "-color", "-direct" };
    size_t len, i;
    snprintf(out, n, "%s", term);
    len = strlen(out);
    for (i = 0; i < sizeof suffix / sizeof suffix[0]; i++) {
        size_t sl = strlen(suffix[i]);
        if (len > sl && !strcmp(out + len - sl, suffix[i])) { out[len - sl] = 0; return; }
    }
}

/* What the escape-sequence writer took for a 256-colour terminal whatever $TERM said, and still does. */
static int tc_xtermish(const char *term) {
    return strstr(term, "xterm") || strstr(term, "screen") || strstr(term, "tmux");
}

static void tc_choose(const char *term, int want, int colorterm_direct, char *chosen, size_t n, TcInfo *info) {
    char base[64], cand[80];
    int colors, direct, d2 = 0;
    colors = tc_probe(term, &direct);
    snprintf(chosen, n, "%s", term);
    tc_base(term, base, sizeof base);
    if (want == TC_WANT_NONE || want == TC_WANT_16 || want == TC_WANT_8) return;
    if (!direct && (want == TC_WANT_DIRECT || (want == TC_WANT_AUTO && colorterm_direct))) {
        if (!TC_EXT) {
            snprintf(info->note, sizeof info->note, "%s 24-bit colour, but this curses has no direct colour "
                     "(ncurses 6.1 or later has it): %d colours", want == TC_WANT_DIRECT ? "--tty-mode asks for" :
                     "COLORTERM says the terminal has", colors);
        } else {
            snprintf(cand, sizeof cand, "%s-direct", base);
            (void)tc_probe(cand, &d2);
            if (!d2 && !strncmp(base, "xterm", 5) && strcmp(base, "xterm")) {
                snprintf(cand, sizeof cand, "xterm-direct");      /* xterm-kitty, xterm-ghostty ... */
                (void)tc_probe(cand, &d2);
            }
            if (d2) {
                snprintf(info->note, sizeof info->note, "TERM=%s has %d colours and %s 24-bit, so its "
                         "direct-colour entry %s is used", term, colors, want == TC_WANT_DIRECT ?
                         "--tty-mode asks for" : "COLORTERM says the terminal has", cand);
                snprintf(chosen, n, "%s", cand);
                return;
            }
            snprintf(info->note, sizeof info->note, "%s 24-bit colour, but terminfo has no direct-colour entry "
                     "%s-direct: %d colours (TERM=xterm-direct, say, if the terminal is one)",
                     want == TC_WANT_DIRECT ? "--tty-mode asks for" : "COLORTERM says the terminal has", base,
                     colors);
        }
    }
    if (!direct && colors < 256 &&
        (want == TC_WANT_256 || want == TC_WANT_DIRECT || (want == TC_WANT_AUTO && tc_xtermish(term)))) {
        snprintf(cand, sizeof cand, "%s-256color", base);
        if (tc_probe(cand, &d2) >= 256) {
            snprintf(info->note, sizeof info->note, "TERM=%s has %d colours; its 256-colour entry %s is used, as "
                     "every %s-like terminal has 256", term, colors, cand, base);
            snprintf(chosen, n, "%s", cand);
        }
    }
}

/* ------------------------------------------------------------ keys */

#if defined(NCURSES_VERSION) && defined(NCURSES_EXT_FUNCS)
/* terminfo's names for the modified cursor and editing keys (xterm's CSI 1;m A and CSI n;m ~ forms) and for the
 * focus reports, each with the code curses gave it: they are extended capabilities, numbered when the entry is
 * loaded, so key_defined is the only way to learn them. */
static void tc_ext_keys(void) {
    static const struct { const char *cap; unsigned char key; } caps[] = {
        { "kUP", TC_K_UP }, { "kDN", TC_K_DOWN }, { "kLFT", TC_K_LEFT }, { "kRIT", TC_K_RIGHT },
        { "kHOM", TC_K_HOME }, { "kEND", TC_K_END }, { "kIC", TC_K_INS }, { "kDC", TC_K_DEL },
        { "kPRV", TC_K_PGUP }, { "kNXT", TC_K_PGDN },
    };
    char name[16];
    size_t i;
    int m, code;
    const char *s;
    for (i = 0; i < sizeof caps / sizeof caps[0]; i++)
        for (m = 2; m <= 8 && C.nxkeys < TC_XKEYS; m++) {
            snprintf(name, sizeof name, "%s%d", caps[i].cap, m);
            s = tigetstr(name);
            if (!tc_valid(s) || (code = key_defined(s)) <= 0) continue;
            C.xkeys[C.nxkeys].code = code;
            C.xkeys[C.nxkeys].key = caps[i].key;
            C.xkeys[C.nxkeys].mods = (unsigned char)(m - 1);
            C.nxkeys++;
        }
    for (i = 0; i < 2 && C.nxkeys < TC_XKEYS; i++) {
        s = tigetstr((char *)(i ? "kxOUT" : "kxIN"));
        if (!tc_valid(s) || (code = key_defined(s)) <= 0) continue;
        C.xkeys[C.nxkeys].code = code;
        C.xkeys[C.nxkeys].key = (unsigned char)(i ? TC_K_FOCUS_OUT : TC_K_FOCUS_IN);
        C.xkeys[C.nxkeys].mods = 0;
        C.nxkeys++;
    }
}
#endif

static int tc_key(int code, int *key, int *mods) {
    static const struct { int code; unsigned char key, mods; } fixed[] = {
        { KEY_UP, TC_K_UP, 0 }, { KEY_DOWN, TC_K_DOWN, 0 }, { KEY_LEFT, TC_K_LEFT, 0 },
        { KEY_RIGHT, TC_K_RIGHT, 0 }, { KEY_HOME, TC_K_HOME, 0 }, { KEY_END, TC_K_END, 0 },
        { KEY_PPAGE, TC_K_PGUP, 0 }, { KEY_NPAGE, TC_K_PGDN, 0 }, { KEY_IC, TC_K_INS, 0 },
        { KEY_DC, TC_K_DEL, 0 }, { KEY_BACKSPACE, TC_K_BACKSPACE, 0 }, { KEY_ENTER, TC_K_ENTER, 0 },
        { KEY_BTAB, TC_K_TAB, TC_MOD_SHIFT },
        { KEY_SR, TC_K_UP, TC_MOD_SHIFT }, { KEY_SF, TC_K_DOWN, TC_MOD_SHIFT },      /* xterm's kri and kind */
        { KEY_SLEFT, TC_K_LEFT, TC_MOD_SHIFT }, { KEY_SRIGHT, TC_K_RIGHT, TC_MOD_SHIFT },
        { KEY_SHOME, TC_K_HOME, TC_MOD_SHIFT }, { KEY_SEND, TC_K_END, TC_MOD_SHIFT },
        { KEY_SIC, TC_K_INS, TC_MOD_SHIFT }, { KEY_SDC, TC_K_DEL, TC_MOD_SHIFT },
        { KEY_SPREVIOUS, TC_K_PGUP, TC_MOD_SHIFT }, { KEY_SNEXT, TC_K_PGDN, TC_MOD_SHIFT },
        { KEY_A1, TC_K_HOME, 0 }, { KEY_A3, TC_K_PGUP, 0 }, { KEY_C1, TC_K_END, 0 }, { KEY_C3, TC_K_PGDN, 0 },
    };
    /* F13 and up are the modified F1-F12 in xterm's numbering: shift, ctrl, ctrl+shift, alt, alt+shift */
    static const unsigned char fmods[6] = { 0, TC_MOD_SHIFT, TC_MOD_CTRL, TC_MOD_CTRL | TC_MOD_SHIFT, TC_MOD_ALT,
                                            TC_MOD_ALT | TC_MOD_SHIFT };
    size_t i;
    int k;
    if (code > KEY_F0 && code <= KEY_F0 + 63) {
        k = code - KEY_F0 - 1;
        if (k / 12 >= 6) return 0;
        *key = TC_K_F1 + k % 12;
        *mods = fmods[k / 12];
        return 1;
    }
    for (i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (fixed[i].code == code) { *key = fixed[i].key; *mods = fixed[i].mods; return 1; }
    for (k = 0; k < C.nxkeys; k++)
        if (C.xkeys[k].code == code) { *key = C.xkeys[k].key; *mods = C.xkeys[k].mods; return 1; }
    return 0;
}

#if TC_MOUSE
static void tc_mouse(const MEVENT *m, TcInput *in) {
    mmask_t b = m->bstate;
    in->type = TC_IN_MOUSE;
    in->x = m->x;
    in->y = m->y;
    if (b & (BUTTON1_PRESSED | BUTTON1_CLICKED)) in->down |= 1;
    if (b & (BUTTON1_RELEASED | BUTTON1_CLICKED)) in->up |= 1;
    if (b & (BUTTON2_PRESSED | BUTTON2_CLICKED)) in->down |= 2;
    if (b & (BUTTON2_RELEASED | BUTTON2_CLICKED)) in->up |= 2;
    if (b & (BUTTON3_PRESSED | BUTTON3_CLICKED)) in->down |= 4;
    if (b & (BUTTON3_RELEASED | BUTTON3_CLICKED)) in->up |= 4;
    if (b & BUTTON4_PRESSED) in->wheel = 1;
    if (b & BUTTON5_PRESSED) in->wheel = -1;
}
#endif

/* ------------------------------------------------------------ opening and closing */

int tc_open(int want, int colorterm_direct, TcInfo *info) {
    const char *term = getenv("TERM");
    char chosen[80];
    int direct, colors, npairs;
    memset(info, 0, sizeof *info);
    memset(&C, 0, sizeof C);
    if (!term || !*term) { snprintf(info->note, sizeof info->note, "TERM is not set"); return 0; }
    tc_locale(info);
    if (tc_probe(term, &direct) < 0) {
        snprintf(info->note, sizeof info->note, "terminfo has no entry for TERM=%s", term);
        return 0;
    }
    tc_choose(term, want, colorterm_direct, chosen, sizeof chosen, info);
    snprintf(info->term, sizeof info->term, "%s", chosen);
#ifdef NCURSES_VERSION
    snprintf(info->version, sizeof info->version, "%s", curses_version());
#else
    snprintf(info->version, sizeof info->version, "X/Open curses");
#endif
    /* An Escape on its own is told from the start of a key's sequence by waiting: ncurses waits ESCDELAY, a whole
     * second unless this says otherwise, and a game cannot. Before newterm, which reads it. */
    setenv("ESCDELAY", "25", 0);
    C.scr = newterm((char *)chosen, stdout, stdin);
    if (!C.scr) {
        snprintf(info->note, sizeof info->note, "newterm(\"%s\") failed", chosen);
        return 0;
    }
    set_term(C.scr);
    C.open = 1;
    raw();                      /* no line editing and no signals from ^C ^Z ^\: they are keys */
    noecho();
    nonl();                     /* Enter arrives as CR, and nothing is translated on the way out */
    intrflush(stdscr, FALSE);
    keypad(stdscr, TRUE);       /* keypad transmit mode (smkx), and the keys decoded from the entry */
    nodelay(stdscr, TRUE);
    meta(stdscr, TRUE);
    leaveok(stdscr, TRUE);      /* the cursor is hidden; wherever an update leaves it is fine */
    scrollok(stdscr, FALSE);
    typeahead(-1);              /* never cut an update short because a key is waiting: a held key always is */
    curs_set(0);

    colors = 0;
    if (want != TC_WANT_NONE && info->utf8 && has_colors() && start_color() == OK) {
        info->colors = colors = COLORS;
        info->pairs = COLOR_PAIRS;
    }
    info->rgb_numbers = TC_EXT && colors >= 0x1000000;
    if (info->rgb_numbers) C.color = TC_COLOR_DIRECT;
    else if (colors >= 256) C.color = TC_COLOR_256;
    else if (colors >= 16) C.color = TC_COLOR_16;
    else if (colors >= 8) C.color = TC_COLOR_8;
    if (want == TC_WANT_256 && C.color > TC_COLOR_256) C.color = TC_COLOR_256;
    if (want == TC_WANT_16 && C.color > TC_COLOR_16) C.color = TC_COLOR_16;
    if (want == TC_WANT_8 && C.color > TC_COLOR_8) C.color = TC_COLOR_8;
    npairs = info->pairs - 1;
    if (npairs > (TC_EXT ? 65535 : 32767)) npairs = TC_EXT ? 65535 : 32767;
    if (C.color != TC_COLOR_NONE && !tcp_init(&C.pairs, npairs)) C.color = TC_COLOR_NONE;
    info->color = C.color;

#if TC_MOUSE
    /* curses decodes the mouse when it decodes the form the terminal will send: the SGR 1006 one, which carries
     * any column and says which button came up. An entry whose XM asks for 1006 and whose kmous is its prefix is
     * one ncurses 6 reads that way; it sends XM's 1000 mode itself, and the caller adds 1003 (any motion). */
    {
        const char *xm = tigetstr((char *)"XM"), *km = tigetstr((char *)"kmous");
        if (tc_valid(xm) && strstr(xm, "1006") && tc_valid(km) && !strncmp(km, "\033[<", 3)) {
            mouseinterval(0);   /* press and release as they happen, never folded into clicks */
            info->curses_mouse = mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL) != 0;
        }
    }
#endif
#if defined(NCURSES_VERSION) && defined(KEY_MOUSE)
    /* Otherwise the reports come through as bytes, for src/platform_tty.c's own SGR parser - and an entry's kmous
     * must not swallow their first bytes as a key it cannot decode. */
    if (!info->curses_mouse) keyok(KEY_MOUSE, FALSE);
#endif
#if defined(NCURSES_VERSION) && defined(NCURSES_EXT_FUNCS)
    tc_ext_keys();
#endif

    getmaxyx(stdscr, C.nrows, C.ncols);
    C.cell = (int *)calloc((size_t)(C.nrows > 0 ? C.nrows : 1) * (size_t)(C.ncols > 0 ? C.ncols : 1), sizeof(int));
    /* The alternate screen and the clear go out now, before the caller sends anything of its own: the kitty
     * keyboard flags belong to the screen they are pushed on. */
    wnoutrefresh(stdscr);
    doupdate();
    return 1;
}

void tc_end(void) {
    if (!C.open || C.ended) return;
    C.ended = 1;
    endwin();
}

void tc_close(void) {
    tc_end();
    if (C.scr) delscreen(C.scr);
    free(C.cell);
    tcp_free(&C.pairs);
    memset(&C, 0, sizeof C);
}

const TcPairs *tc_pairs(void) { return &C.pairs; }

/* ------------------------------------------------------------ the screen */

void tc_size(int *cols, int *rows) {
    int r = 0, c = 0;
    if (C.open) getmaxyx(stdscr, r, c);
    *cols = c;
    *rows = r;
}

void tc_resize(int cols, int rows) {
    size_t i, n;
    if (!C.open || cols < 1 || rows < 1) return;
    if (rows != LINES || cols != COLS) resizeterm(rows, cols);
    n = (size_t)C.nrows * (size_t)C.ncols;
    for (i = 0; C.cell && i < n; i++) tcp_put(&C.pairs, C.cell[i]);
    free(C.cell);
    getmaxyx(stdscr, C.nrows, C.ncols);
    C.cell = (int *)calloc((size_t)(C.nrows > 0 ? C.nrows : 1) * (size_t)(C.ncols > 0 ? C.ncols : 1), sizeof(int));
    werase(stdscr);             /* every cell back to pair 0, so that no cell outside the picture keeps a pair */
    clearok(curscr, TRUE);
}

void tc_redraw(void) { if (C.open) clearok(curscr, TRUE); }

static void tc_define(int pair, int fg, int bg) {
#if TC_EXT
    init_extended_pair(pair, fg, bg);
#else
    init_pair((short)pair, (short)fg, (short)bg);
#endif
}

void tc_cell(int col, int row, int fg, int bg) {
    static const wchar_t half[2] = { 0x2580, 0 };   /* U+2580 UPPER HALF BLOCK */
    cchar_t cc;
    int pair = 0, define = 0;
    size_t i;
    if (!C.cell || col < 0 || row < 0 || col >= C.ncols || row >= C.nrows) return;
    i = (size_t)row * (size_t)C.ncols + (size_t)col;
    if (C.color != TC_COLOR_NONE) {
        pair = tcp_get(&C.pairs, fg, bg, &define);
        if (define) tc_define(pair, fg, bg);
    }
    tcp_put(&C.pairs, C.cell[i]);       /* after the get, so that a cell keeping its pair never frees it */
    C.cell[i] = pair;
#if TC_EXT
    setcchar(&cc, half, WA_NORMAL, 0, &pair);
#else
    setcchar(&cc, half, WA_NORMAL, (short)pair, NULL);
#endif
    /* At the bottom-right cell this returns ERR, the cursor having nowhere to go; the cell is set all the same. */
    mvwadd_wch(stdscr, row, col, &cc);
}

void tc_char(int col, int row, int ch) {
    size_t i;
    if (!C.cell || col < 0 || row < 0 || col >= C.ncols || row >= C.nrows) return;
    i = (size_t)row * (size_t)C.ncols + (size_t)col;
    tcp_put(&C.pairs, C.cell[i]);
    C.cell[i] = 0;
    mvwaddch(stdscr, row, col, (chtype)(unsigned char)ch);
}

void tc_flush(void) {
    if (!C.open || C.ended) return;
    wnoutrefresh(stdscr);
    doupdate();
}

/* ------------------------------------------------------------ input */

int tc_read(TcInput *in) {
    if (!C.open || C.ended) return 0;
    for (;;) {
        int ch = wgetch(stdscr);
        memset(in, 0, sizeof *in);
        if (ch == ERR) return 0;
        if (ch >= 0 && ch < 256) {      /* a byte that is no key of the entry's: text, or a sequence for the VT
                                         * parser (the kitty protocol, focus, SGR mouse when curses does not) */
            in->type = TC_IN_BYTE;
            in->value = ch;
            return 1;
        }
#ifdef KEY_RESIZE
        if (ch == KEY_RESIZE) { in->type = TC_IN_RESIZE; return 1; }
#endif
#if TC_MOUSE
        if (ch == KEY_MOUSE) {
            MEVENT m;
            if (getmouse(&m) != OK) continue;
            tc_mouse(&m, in);
            return 1;
        }
#endif
        if (tc_key(ch, &in->value, &in->mods)) { in->type = TC_IN_KEY; return 1; }
    }
}

#endif /* SC_TTY_CURSES */
