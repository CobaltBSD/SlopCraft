/* test_tty_input.c - the terminal front end's keyboard (src/platform_tty.c), without a terminal.
 *
 * A terminal sends key presses and auto-repeats and, unless it speaks the kitty keyboard protocol, never a key
 * release; platform_tty.c works the releases out in one of three ways (its "Input" comment). None of that can be
 * watched happening from here - there is no interactive terminal to type into - so this file includes
 * platform_tty.c itself with SC_TTY_TEST defined, which swaps three things for seams and nothing else: the bytes
 * read from the terminal are the ones fed in here, what is written to it is kept in a buffer, and the clock is
 * the one set here. Each check then feeds a byte stream at chosen times, drains plat_poll_event as the game does
 * once a frame, and compares the events that came out, written as a string:
 *
 *   +W  key down    *W  key repeat    -W  key up    'w  text character (U+xxxx when not ASCII)
 *
 * What is checked:
 *   kitty tier   press / repeat / release for w, space, shift, escape, arrows, F-keys, keypad; text from the
 *                associated-text field, from the shifted-key field and from the codepoint; a double tap of space
 *                inside one frame comes out as down, up, down with a tick between each; no key ever expires; focus
 *                out lets everything go; pasted bytes are text only; a sequence split between two reads; the
 *                terminal's replies are not keys.
 *   the query    CSI ? u / CSI c and the stash of keys typed meanwhile; push (CSI > 31 u) when the flags took and
 *                pop (CSI < u) on restore, before the alternate screen is left; pop and fall back when the
 *                terminal took the flags without event types, or did not answer at all.
 *   timing tier  a held key with X's 660 ms delay and 40 ms repeats does not stutter, at 60 fps and at 10 fps;
 *                hold W then Space: W stays down while Space is held, and both go when Space stops; a double tap
 *                of space within 300 ms is down, up, down; a tap is let go once its first repeat is overdue; the
 *                Linux console's 250 ms delay is measured after one misjudged repeat; Shift and Ctrl implied by a
 *                character ride on their key.
 *   X11 tier     x11_apply, the pure half of it, with made-up keymaps: down and up with the bits, everything up
 *                when the focus is elsewhere, terminal reports become repeats, a tap shorter than a poll still
 *                comes through, and the tail of a released key does not come back as a press.
 *   mouse        SGR button numbers (left, middle, right) map onto platform.h's MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT.
 *   pairs        the curses half's colour pair cache (src/tty_curses.c, which compiles to just that without
 *                SC_TTY_CURSES): reference counts, least recently released first, stealing only when every pair
 *                is on the screen, and a long random run whose counts and definitions must always agree.
 * The dlopen / Xlib half of the X11 tier cannot run here; it is type-checked against Cygwin's real X headers.
 * Nothing of curses itself runs here either: src/tty_curses.c is type-checked (tools/unixcheck/check_tty_curses.c).
 *
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_tty_input.c src/util.c \
 *     -o build/tmp/test_tty_input.exe && ./build/tmp/test_tty_input.exe
 *   (Unix: the same with cc, plus -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -lm.)
 * Exit status is the verdict; every failure is printed with what came out and what was expected.
 */
#define SC_TTY_TEST 1
#include "../src/platform_tty.c"
/* The colour pair cache of the curses half; without SC_TTY_CURSES that is all of src/tty_curses.c that compiles. */
#include "../src/tty_curses.c"

/* platform_tty.c draws through src/gl_fb.h; nothing here draws. */
const uint8_t *glfb_pixels(int *w, int *h) { if (w) *w = 0; if (h) *h = 0; return NULL; }
void glfb_resize(int w, int h) { (void)w; (void)h; }
void *glfb_proc(const char *name) { (void)name; return NULL; }

static int g_checks, g_fails;
static char g_ev[8192];

static const char *key_name(int k) {
    static char buf[16];
    static const struct { int key; const char *name; } names[] = {
        { KEY_SPACE, "SPACE" }, { KEY_LSHIFT, "LSHIFT" }, { KEY_RSHIFT, "RSHIFT" }, { KEY_LCONTROL, "LCTRL" },
        { KEY_LMENU, "LALT" }, { KEY_ESCAPE, "ESC" }, { KEY_RETURN, "RET" }, { KEY_TAB, "TAB" }, { KEY_BACK, "BACK" },
        { KEY_UP, "UP" }, { KEY_DOWN, "DOWN" }, { KEY_LEFT, "LEFT" }, { KEY_RIGHT, "RIGHT" }, { KEY_HOME, "HOME" },
        { KEY_END, "END" }, { KEY_DELETE, "DEL" }, { KEY_F1, "F1" }, { KEY_F2, "F2" }, { KEY_F3, "F3" },
        { KEY_F4, "F4" }, { KEY_F5, "F5" }, { KEY_F11, "F11" }, { KEY_F12, "F12" }, { 0x4B, "KP4" },
        { 0x9C, "KPENTER" }, { KEY_1, "1" },
    };
    static const char letters[] = "QWERTYUIOP";
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].key == k) return names[i].name;
    if (k >= KEY_Q && k <= KEY_P) { buf[0] = letters[k - KEY_Q]; buf[1] = 0; return buf; }
    if (k >= KEY_A && k <= KEY_L) { buf[0] = "ASDFGHJKL"[k - KEY_A]; buf[1] = 0; return buf; }
    if (k >= KEY_Z && k <= KEY_M) { buf[0] = "ZXCVBNM"[k - KEY_Z]; buf[1] = 0; return buf; }
    snprintf(buf, sizeof buf, "#%d", k);
    return buf;
}

static void ev_add(const char *s) {
    size_t n = strlen(g_ev);
    snprintf(g_ev + n, sizeof g_ev - n, "%s%s", n ? " " : "", s);
}

/* The game's once-a-frame drain. */
static void drain(void) {
    Event e;
    char tmp[32];
    while (plat_poll_event(&e)) {
        switch (e.type) {
        case EV_KEY_DOWN: snprintf(tmp, sizeof tmp, "%c%s", e.repeat ? '*' : '+', key_name(e.key)); break;
        case EV_KEY_UP:   snprintf(tmp, sizeof tmp, "-%s", key_name(e.key)); break;
        case EV_CHAR:
            if (e.chr == ' ') snprintf(tmp, sizeof tmp, "'_");
            else if (e.chr > 0x20 && e.chr < 0x7f) snprintf(tmp, sizeof tmp, "'%c", (char)e.chr);
            else snprintf(tmp, sizeof tmp, "U+%04X", (unsigned)e.chr);
            break;
        case EV_MOUSE_DOWN: snprintf(tmp, sizeof tmp, "M%d", e.key); break;
        case EV_MOUSE_UP:   snprintf(tmp, sizeof tmp, "m%d", e.key); break;
        default: snprintf(tmp, sizeof tmp, "?%d", (int)e.type); break;
        }
        ev_add(tmp);
    }
}

/* At time t (seconds from the start of the case), the terminal sends `bytes` and the game polls. */
static void at(double t, const char *bytes) {
    g_test_now = 100.0 + t;
    if (bytes && *bytes) tty_test_feed(bytes, (int)strlen(bytes));
    drain();
}

static void setup(int tier) {
    memset(&T, 0, sizeof T);
    tty_input_reset();
    T.use_vt_input = 1;
    T.in_is_tty = T.out_is_tty = T.is_pty = 1;
    T.focused = 1;
    T.width = T.dst_w = 320;
    T.height = T.dst_h = 240;
    T.input_tier = tier;
    g_test_in_len = g_test_in_pos = 0;
    g_test_out_len = 0;
    g_test_nreplies = 0;
    g_kitty_pushed = 0;
    g_screen_active = 0;
    g_test_now = 100.0;
    g_ev[0] = 0;
}

static void expect_ev(const char *what, const char *want, int line) {
    g_checks++;
    if (!strcmp(g_ev, want)) return;
    g_fails++;
    printf("FAIL line %d, %s:\n   got  [%s]\n   want [%s]\n", line, what, g_ev, want);
}
#define EXPECT(what, want) expect_ev(what, want, __LINE__)
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("FAIL line %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static int out_find(const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= g_test_out_len; i++)
        if (!memcmp(g_test_out + i, needle, n)) return (int)i;
    return -1;
}

/* Of the events so far, does `tok` occur, and where (index in g_ev, -1 if not)? */
static int ev_pos(const char *tok) {
    const char *p = strstr(g_ev, tok);
    return p ? (int)(p - g_ev) : -1;
}

/* ---------------------------------------------------------------- the kitty protocol */

static void test_kitty(void) {
    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[119u");                 /* w pressed, no associated text: the codepoint is the text */
    at(0.10, "\x1b[119;1:2u");             /* repeat */
    at(0.20, "\x1b[119;1:3u");             /* released */
    EXPECT("kitty w press, repeat, release", "+W 'w *W 'w -W");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[32;1;32u");             /* space, with its text */
    at(5.00, "");                          /* nothing expires under the kitty protocol */
    CHECK(plat_key_down(KEY_SPACE), "space let go with no release reported");
    at(5.10, "\x1b[32;1:3u");
    EXPECT("kitty space held 5 s", "+SPACE '_ -SPACE");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[57441;2u");             /* left shift down (its own bit is set in its press) */
    at(0.10, "\x1b[119;2u");               /* shift+w, no text field: uppercase from the modifier */
    at(0.20, "\x1b[49:33;2u");             /* shift+1 with the alternate key: '!' */
    at(0.30, "\x1b[119;2:3u\x1b[49:33;2:3u");
    at(0.40, "\x1b[57441;1:3u");
    EXPECT("kitty shift", "+LSHIFT +W 'W +1 '! -W -1 -LSHIFT");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[27u");                  /* Escape is CSI 27 u, and types nothing */
    at(0.10, "\x1b[27;1:3u");
    at(0.20, "\x1b[A");                    /* the arrows keep their legacy final, with the event after the mods */
    at(0.30, "\x1b[1;1:2A");
    at(0.40, "\x1b[1;1:3A\x1b[1;5D");      /* up released, ctrl+left pressed */
    at(0.50, "\x1b[1;5:3D");
    EXPECT("kitty escape, arrows", "+ESC -ESC +UP *UP -UP +LEFT -LEFT");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[P");                    /* F1 */
    at(0.10, "\x1b[1;1:3P\x1b[13~");       /* F1 up, F3 down (CSI 13 ~ under the protocol) */
    at(0.20, "\x1b[13;1:3~\x1b[15;2~");    /* F3 up, shift+F5 down */
    at(0.30, "\x1b[15;2:3~\x1b[24~");      /* F5 up, F12 down */
    at(0.40, "\x1b[24;1:3~\x1b[57417u\x1b[57414u");   /* F12 up; keypad 4 (as left) and keypad Enter down */
    at(0.50, "\x1b[57417;1:3u\x1b[57414;1:3u");
    EXPECT("kitty F-keys and keypad", "+F1 -F1 +F3 -F3 +F5 -F5 +F12 -F12 +KP4 +KPENTER -KP4 -KPENTER");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[97;2;65u");             /* shift+a with associated text "A" */
    at(0.10, "\x1b[97;2:3u");
    at(0.20, "\x1b[1081::113;1;1081u");    /* a Russian layout's key: the text is U+0439, the key is Q's */
    at(0.30, "\x1b[1081::113;1:3u");
    at(0.40, "\x1b[13u\x1b[13;1:3u");      /* Enter: a key, never text */
    at(0.50, "\x1b[99;5u");                /* ctrl+c: the key and the modifier, no text */
    at(0.60, "\x1b[99;5:3u");
    EXPECT("kitty text", "+A 'A -A +Q U+0439 -Q +RET +C -RET -C");

    /* A double tap of space inside a single frame - press, release, press in one read - must still show the game a
     * tick of space up between the two presses, or the flight toggle never sees it. */
    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[32u\x1b[32;1:3u\x1b[32u");
    EXPECT("kitty double tap, first frame", "+SPACE '_ '_");
    at(0.03, "");
    EXPECT("kitty double tap, too soon for the release", "+SPACE '_ '_");
    at(0.06, "");
    EXPECT("kitty double tap, release a tick later", "+SPACE '_ '_ -SPACE");
    at(0.09, "");
    at(0.12, "");
    EXPECT("kitty double tap, second press a tick after that", "+SPACE '_ '_ -SPACE +SPACE");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b[119u\x1b[57441;2u");
    at(0.10, "\x1b[O");                    /* focus went to another window */
    at(0.20, "hi");                        /* pasted text: characters, not keys */
    at(0.30, "\x1b[I\x1b[?31u\x1b[?62;22c");   /* focus back; late query replies are not keys */
    EXPECT("kitty focus out, paste, replies", "+W 'w +LSHIFT -W -LSHIFT 'h 'i");

    setup(TTY_IN_KITTY);
    at(0.00, "\x1b");                      /* a sequence split between two reads */
    at(0.03, "[100u");
    at(0.10, "\x1b[100;1:3u");
    at(0.20, "\x1b");                      /* and a lone ESC, which in the end is taken as the Escape key */
    at(0.24, "");
    EXPECT("kitty split sequence, lone ESC pending", "+D 'd -D");
    at(0.30, "");
    at(0.40, "");
    EXPECT("kitty lone ESC", "+D 'd -D +ESC -ESC");
}

/* ---------------------------------------------------------------- the query, push and pop */

static void test_query(void) {
    int flags;
    setup(TTY_IN_NONE);
    g_test_replies[0] = "\x1b[?0u" "w" "\x1b[?62;22c";      /* a key typed while the answers came in */
    g_test_nreplies = 1;
    flags = tty_query_kitty();
    CHECK(flags == 0, "kitty query: flags %d, want 0", flags);
    CHECK(out_find("\x1b[?u\x1b[c") >= 0, "kitty query not sent");
    CHECK(T.in_len == 1 && T.in[0] == 'w', "the key typed during the query was not stashed (%d bytes)", T.in_len);

    /* A kitty terminal: the flags are pushed, re-asked, and taken. */
    setup(TTY_IN_NONE);
    g_screen_active = 1;
    g_test_replies[0] = "\x1b[?0u\x1b[?62;22c";
    g_test_replies[1] = "\x1b[?31u\x1b[?62;22c";
    g_test_nreplies = 2;
    tty_input_select();
    CHECK(T.input_tier == TTY_IN_KITTY, "kitty terminal: tier %d", T.input_tier);
    CHECK(T.kitty_flags == 31 && g_kitty_pushed, "kitty terminal: flags %d, pushed %d", T.kitty_flags, g_kitty_pushed);
    CHECK(out_find("\x1b[>31u") >= 0, "kitty flags not pushed");
    tty_restore();
    {
        int pop = out_find("\x1b[<u"), leave = out_find("\x1b[?1049l");
        CHECK(pop >= 0 && leave > pop, "restore: pop at %d, leaving the alternate screen at %d", pop, leave);
        CHECK(out_find("\x1b[?1004l") >= 0, "restore: focus reports not turned off");
    }
    CHECK(!g_kitty_pushed, "restore left the flags marked pushed");
    g_test_out_len = 0;
    tty_restore();
    CHECK(out_find("\x1b[<u") < 0, "a second restore popped again");

    /* A terminal that knows the protocol but took only "disambiguate": no releases, so popped, and timed. */
    setup(TTY_IN_NONE);
    g_test_replies[0] = "\x1b[?0u\x1b[?62c";
    g_test_replies[1] = "\x1b[?1u\x1b[?62c";
    g_test_nreplies = 2;
    tty_input_select();
    CHECK(T.input_tier == TTY_IN_TIMING, "partial kitty terminal: tier %d", T.input_tier);
    CHECK(out_find("\x1b[>31u") >= 0 && out_find("\x1b[<u") > out_find("\x1b[>31u") && !g_kitty_pushed,
          "partial kitty terminal: not pushed and popped");

    /* xterm: answers the device attributes only, at once. */
    setup(TTY_IN_NONE);
    g_test_replies[0] = "\x1b[?64;1;2;6;9;15;16;17;18;21;22;28c";
    g_test_nreplies = 1;
    tty_input_select();
    CHECK(T.input_tier == TTY_IN_TIMING, "xterm: tier %d", T.input_tier);
    CHECK(out_find("\x1b[>") < 0, "xterm: flags pushed anyway");
    CHECK(g_test_now - 100.0 < 0.01, "xterm: waited %.3f s for an answer that had come", g_test_now - 100.0);

    /* Nothing answers at all: a timeout, then timing. */
    setup(TTY_IN_NONE);
    tty_input_select();
    CHECK(T.input_tier == TTY_IN_TIMING, "silent terminal: tier %d", T.input_tier);
    CHECK(g_test_now - 100.0 >= TTY_QUERY_MS / 1000.0 - 0.01 && g_test_now - 100.0 < 0.5,
          "silent terminal: waited %.3f s", g_test_now - 100.0);
}

/* ---------------------------------------------------------------- the timing tier */

/* A key held from t0 to t1 on a terminal with the given auto-repeat, polled every `frame` seconds: the reports
 * the terminal sends land in the poll after them. `ch` is the byte the key sends. */
static void hold_stream(char ch, double t0, double t1, double delay, double interval, double frame, double *tp) {
    char one[2] = { ch, 0 };
    double next = t0, t = *tp;
    char batch[256];
    int nb = 0;
    while (t < t1 + 0.0001) {
        while (next <= t && next <= t1 + 0.0001 && nb < 250) {
            batch[nb++] = one[0];
            next = next == t0 ? t0 + delay : next + interval;
        }
        batch[nb] = 0;
        at(t, batch);
        nb = 0;
        t += frame;
    }
    *tp = t;
}

static void test_timing(void) {
    double t;
    int pos;

    /* Held 2 s with X's 660 ms / 40 ms: down once, repeats, and up only after the reports stop. At 60 fps and at
     * a software-rendered 10 fps, where the reports arrive several to a frame. */
    for (int pass = 0; pass < 2; pass++) {
        double frame = pass ? 0.1 : 1.0 / 60.0;
        setup(TTY_IN_TIMING);
        t = 0.0;
        hold_stream('w', 0.0, 2.0, 0.66, 0.04, frame, &t);
        CHECK(plat_key_down(KEY_W), "held w let go before the stream stopped (frame %.3f)", frame);
        CHECK(ev_pos("-W") < 0, "held w stuttered (frame %.3f): [%s]", frame, g_ev);
        CHECK(!strncmp(g_ev, "+W 'w *W", 8), "held w start: [%.40s]", g_ev);
        while (t < 2.6) {
            at(t, "");
            if (!plat_key_down(KEY_W)) break;
            t += frame;
        }
        /* the last report was sent at 1.98 s: two intervals and the margin, plus up to a frame each to be read
         * and to be noticed */
        CHECK(!plat_key_down(KEY_W) && t - 1.98 <= 0.14 + 2.0 * frame + 0.001, "held w let go %.3f s after its last "
              "report (frame %.3f)", t - 1.98, frame);
        CHECK(T.delay_measured && T.rep_delay >= 0.64 && T.rep_delay <= 0.66 + frame + 0.001,
              "delay measured as %.3f (frame %.3f)", T.rep_delay, frame);
    }

    /* Hold W, then Space: the terminal stops repeating W, and W must not come up while Space is held. */
    setup(TTY_IN_TIMING);
    t = 0.0;
    hold_stream('w', 0.0, 1.0, 0.66, 0.04, 1.0 / 60.0, &t);
    hold_stream(' ', 1.02, 2.5, 0.66, 0.04, 1.0 / 60.0, &t);
    CHECK(plat_key_down(KEY_W) && plat_key_down(KEY_SPACE), "hold W then Space: W %d, Space %d", plat_key_down(KEY_W),
          plat_key_down(KEY_SPACE));
    CHECK(ev_pos("-W") < 0 && ev_pos("-SPACE") < 0, "hold W then Space: something came up: [%s]", g_ev);
    while (t < 3.0) { at(t, ""); t += 1.0 / 60.0; }
    pos = ev_pos("-W");
    CHECK(pos >= 0 && ev_pos("-SPACE") >= 0, "hold W then Space: not let go after the stream stopped");
    CHECK(!plat_key_down(KEY_W) && !plat_key_down(KEY_SPACE), "hold W then Space: still down at the end");

    /* The same, with Space only tapped: W is kept for as long as Space is, then let go (documented). */
    setup(TTY_IN_TIMING);
    t = 0.0;
    hold_stream('w', 0.0, 1.0, 0.66, 0.04, 1.0 / 60.0, &t);
    at(1.05, " ");
    for (t = 1.06; t < 1.7; t += 0.02) {
        at(t, "");
        if (!plat_key_down(KEY_W)) break;
    }
    CHECK(plat_key_down(KEY_W) || t > 1.05 + 0.66, "hold W, tap Space: W let go at %.3f, before Space was due", t);
    for (; t < 2.0; t += 0.02) at(t, "");
    CHECK(!plat_key_down(KEY_W) && !plat_key_down(KEY_SPACE), "hold W, tap Space: not let go");

    /* A double tap of space within 300 ms: down, up, down. */
    setup(TTY_IN_TIMING);
    at(0.00, " ");
    at(0.10, "");
    at(0.25, " ");
    at(0.27, "");
    at(0.32, "");
    EXPECT("double tap", "+SPACE '_ -SPACE '_ +SPACE");
    for (t = 0.33; t < 1.2; t += 0.02) at(t, "");
    EXPECT("double tap, then let go", "+SPACE '_ -SPACE '_ +SPACE -SPACE");
    pos = 0;

    /* At 10 fps the second press still shows a tick of space up first. */
    setup(TTY_IN_TIMING);
    at(0.0, " ");
    at(0.2, " ");
    EXPECT("double tap at 10 fps, frame of the second", "+SPACE '_ -SPACE '_");
    at(0.3, "");
    EXPECT("double tap at 10 fps, a frame later", "+SPACE '_ -SPACE '_ +SPACE");

    /* A tap: held until its first repeat is overdue (the assumed 660 ms + 60), then let go. */
    setup(TTY_IN_TIMING);
    at(0.0, "a");
    for (t = 0.02; t < 0.70; t += 0.02) at(t, "");
    CHECK(plat_key_down(KEY_A), "tap let go before its first repeat was due");
    for (; t < 0.76; t += 0.02) at(t, "");
    CHECK(!plat_key_down(KEY_A), "tap still down at %.2f s", t);
    EXPECT("tap", "+A 'a -A");

    /* The Linux console: 250 ms, 30 a second. The first hold's first repeat is taken for a new press (the delay
     * is still the assumed 660 ms); the repeat right after it corrects the delay, and the next hold is clean. */
    setup(TTY_IN_TIMING);
    t = 0.0;
    hold_stream('d', 0.0, 1.0, 0.25, 0.033, 1.0 / 60.0, &t);
    CHECK(T.delay_measured && T.rep_delay > 0.24 && T.rep_delay < 0.29, "console delay measured as %.3f", T.rep_delay);
    for (; t < 1.5; t += 1.0 / 60.0) at(t, "");
    g_ev[0] = 0;
    hold_stream('d', 2.0, 3.0, 0.25, 0.033, 1.0 / 60.0, &t);
    CHECK(ev_pos("-D") < 0, "console, second hold stuttered: [%.80s]", g_ev);
    CHECK(T.interval_measured && T.rep_interval > 0.025 && T.rep_interval < 0.045, "console interval %.3f",
          T.rep_interval);

    /* Shift and Ctrl implied by a character ride on their key. */
    setup(TTY_IN_TIMING);
    at(0.0, "W");                          /* shift+w */
    at(0.1, "s");                          /* shift let go */
    at(0.2, "\x04");                       /* ctrl+d */
    at(0.3, "\x1b[A");                     /* up arrow: ctrl let go */
    EXPECT("implied modifiers", "+LSHIFT +W 'W -LSHIFT +S 's +LCTRL +D -LCTRL +UP");
    /* W, S and D were interrupted before they repeated: each keeps its own deadline, UP its own */
    for (t = 0.32; t < 0.70; t += 0.02) at(t, "");
    CHECK(plat_key_down(KEY_W) && plat_key_down(KEY_S) && plat_key_down(KEY_D) && plat_key_down(KEY_UP),
          "implied modifiers: let go early");
    for (; t < 0.96; t += 0.02) at(t, "");
    CHECK(!plat_key_down(KEY_W) && !plat_key_down(KEY_S) && !plat_key_down(KEY_D) && plat_key_down(KEY_UP),
          "interrupted keys: W %d S %d D %d UP %d at 0.96 s", plat_key_down(KEY_W), plat_key_down(KEY_S),
          plat_key_down(KEY_D), plat_key_down(KEY_UP));
    for (; t < 1.2; t += 0.02) at(t, "");
    EXPECT("implied modifiers, all let go", "+LSHIFT +W 'W -LSHIFT +S 's +LCTRL +D -LCTRL +UP -W -S -D -UP");

    /* Shift held with a repeating capital: Shift stays down for as long as the key does. */
    setup(TTY_IN_TIMING);
    t = 0.0;
    hold_stream('W', 0.0, 2.0, 0.66, 0.04, 1.0 / 60.0, &t);
    CHECK(plat_key_down(KEY_LSHIFT) && ev_pos("-LSHIFT") < 0, "shift let go under a repeating capital: [%.60s]", g_ev);

    /* A key reported again after another key interrupted it was let go and pressed again - in its first delay,
     * and when it had been repeating, which a gap in its reports would otherwise pass for. */
    setup(TTY_IN_TIMING);
    at(0.0, "a");
    at(0.2, "d");
    at(0.3, "a");
    at(0.4, "");
    EXPECT("re-pressed after an interruption", "+A 'a +D 'd -A 'a +A");
    setup(TTY_IN_TIMING);
    t = 0.0;
    hold_stream('a', 0.0, 1.0, 0.66, 0.04, 1.0 / 60.0, &t);
    at(1.05, "d");
    g_ev[0] = 0;
    at(1.5, "a");
    at(1.6, "");
    EXPECT("re-pressed after interrupting a repeat", "-A 'a +A");
}

/* ---------------------------------------------------------------- the X11 tier's decision */

static void keymap_set(unsigned char km[32], int kc) { km[kc >> 3] |= (unsigned char)(1u << (kc & 7)); }

static void test_x11(void) {
    unsigned char km[32];
    setup(TTY_IN_X11);
    T.x_key_of[25] = KEY_W;     T.x_owns[KEY_W] = 1;
    T.x_key_of[65] = KEY_SPACE; T.x_owns[KEY_SPACE] = 1;
    T.x_key_of[50] = KEY_LSHIFT; T.x_owns[KEY_LSHIFT] = 1;
    T.x_focused = 1;

    memset(km, 0, sizeof km);
    keymap_set(km, 25);
    g_test_now = 100.0;
    x11_apply(km, 1);
    at(0.00, "w");                         /* the terminal's report of the same press: text only */
    at(0.70, "ww");                        /* its auto-repeat: repeats */
    memset(km, 0, sizeof km);
    g_test_now = 100.8;
    x11_apply(km, 1);
    at(0.80, "");
    at(0.85, "w");                         /* a repeat that was still in the pipe: not a new press */
    EXPECT("x11 hold", "+W 'w *W 'w *W 'w -W 'w");

    /* Space and W together, then the focus goes elsewhere: everything comes up. */
    g_ev[0] = 0;
    memset(km, 0, sizeof km);
    keymap_set(km, 25);
    keymap_set(km, 65);
    keymap_set(km, 50);
    g_test_now = 102.0;
    x11_apply(km, 1);
    at(2.0, "");
    g_test_now = 102.5;
    x11_apply(km, 0);
    at(2.5, "");
    EXPECT("x11 chord, then focus lost", "+W +LSHIFT +SPACE -W -LSHIFT -SPACE");

    /* A tap shorter than a poll: the keymap never saw it, the terminal did. */
    g_ev[0] = 0;
    memset(km, 0, sizeof km);
    g_test_now = 103.0;
    x11_apply(km, 1);
    at(3.0, " ");
    g_test_now = 103.01;
    x11_apply(km, 1);
    at(3.01, "");
    at(3.06, "");
    EXPECT("x11 short tap", "+SPACE '_ -SPACE");

    /* Double tap seen by the keymap, with the release and the second press one poll apart. */
    g_ev[0] = 0;
    keymap_set(km, 65);
    g_test_now = 104.0;  x11_apply(km, 1); at(4.0, "");
    memset(km, 0, sizeof km);
    g_test_now = 104.1;  x11_apply(km, 1); at(4.1, "");
    keymap_set(km, 65);
    g_test_now = 104.12; x11_apply(km, 1); at(4.12, "");
    EXPECT("x11 double tap, second press too soon", "+SPACE -SPACE");
    at(4.16, "");
    EXPECT("x11 double tap", "+SPACE -SPACE +SPACE");

    /* Keys arriving while X says the window is not focused (a stale WINDOWID): timed, not dropped. */
    setup(TTY_IN_X11);
    T.x_key_of[25] = KEY_W; T.x_owns[KEY_W] = 1;
    T.x_focused = 0;
    at(0.0, "w");
    for (double t = 0.02; t < 0.8; t += 0.02) at(t, "");
    EXPECT("x11 unfocused, timed instead", "+W 'w -W");
}

/* Looking around without X: the pointer's reports, and the window's edges turning on. */
static void test_edges(void) {
    int dx, dy;
    setup(TTY_IN_TIMING);
    T.cols = 100;
    T.rows = 30;
    at(0.0, "\x1b[<35;50;15M");                /* the pointer in the middle, before the grab */
    plat_grab_mouse(1);
    at(0.1, "\x1b[<35;52;15M");                /* two cells right: plain relative motion */
    plat_mouse_delta(&dx, &dy);
    CHECK(dx > 0 && dy == 0, "report motion: dx %d dy %d", dx, dy);
    at(0.2, "\x1b[<35;100;15M");               /* onto the right edge, then nothing more is reported */
    plat_mouse_delta(&dx, &dy);
    at(0.3, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx >= 15 && dx <= 17 && dy == 0, "right edge, 0.1 s: dx %d (want 16) dy %d", dx, dy);
    at(0.35, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx >= 7 && dx <= 9, "right edge keeps turning: dx %d (want 8)", dx);
    at(0.4, "\x1b[<35;50;1M");                 /* back across to the top edge */
    plat_mouse_delta(&dx, &dy);
    at(0.5, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0 && dy <= -15, "top edge: dx %d dy %d", dx, dy);
    at(0.6, "\x1b[<35;50;15M");                /* the middle: the turning stops */
    plat_mouse_delta(&dx, &dy);
    at(0.7, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0 && dy == 0, "middle, no turning: dx %d dy %d", dx, dy);

    /* A grab that begins with the pointer left on an edge does not turn until it is moved. */
    at(0.8, "\x1b[<35;1;15M");
    plat_grab_mouse(0);
    plat_grab_mouse(1);
    at(0.9, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0 && dy == 0, "edge left over from before the grab: dx %d dy %d", dx, dy);
    at(1.0, "\x1b[<35;1;15M");
    plat_mouse_delta(&dx, &dy);
    at(1.1, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx <= -15, "left edge once reported: dx %d", dx);
    T.focused = 0;                             /* focus gone (CSI O): no turning */
    at(1.2, "");
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0, "unfocused: dx %d", dx);
    plat_grab_mouse(0);
    at(1.3, "");
    T.focused = 1;
    plat_mouse_delta(&dx, &dy);
    CHECK(dx == 0 && dy == 0, "not grabbed: dx %d dy %d", dx, dy);
}

/* SGR mouse buttons: 0 left, 1 middle, 2 right on the wire; platform.h has MOUSE_RIGHT 1 and MOUSE_MIDDLE 2. */
static void test_buttons(void) {
    setup(TTY_IN_TIMING);
    T.cols = 100;
    T.rows = 30;
    at(0.0, "\x1b[<0;10;10M\x1b[<0;10;10m\x1b[<1;10;10M\x1b[<1;10;10m\x1b[<2;10;10M\x1b[<2;10;10m");
    {
        char want[64];
        snprintf(want, sizeof want, "M%d m%d M%d m%d M%d m%d", MOUSE_LEFT, MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_MIDDLE,
                 MOUSE_RIGHT, MOUSE_RIGHT);
        EXPECT("SGR buttons", want);
    }
}

/* The curses half's colour pair cache (src/tty_curses.c): reference counts, least recently released first, and
 * stealing only when every pair is on the screen. Then a long random run against a screen of cells, checking that
 * the counts always add up and that a pair is always defined as the colours it was handed out for. */
static void test_pairs(void) {
    TcPairs p;
    int d, a, b, c, e, f, g, i, step;
    CHECK(tcp_init(&p, 4), "tcp_init failed");
    a = tcp_get(&p, 1, 2, &d);   CHECK(a == 1 && d == 1, "first pair %d define %d", a, d);
    b = tcp_get(&p, 1, 2, &d);   CHECK(b == 1 && d == 0 && p.refs[1] == 2, "same colours: pair %d define %d", b, d);
    c = tcp_get(&p, 2, 1, &d);   CHECK(c == 2 && d == 1, "swapped colours are another pair: %d", c);
    e = tcp_get(&p, 3, 3, &d);
    f = tcp_get(&p, 4, 4, &d);   CHECK(e == 3 && f == 4 && p.fresh == 5, "pairs 3 and 4: %d %d", e, f);
    tcp_put(&p, c);                                              /* (2,1) unused now */
    tcp_put(&p, e);                                              /* then (3,3) */
    g = tcp_get(&p, 2, 1, &d);   CHECK(g == 2 && d == 0, "an unused pair found again: %d define %d", g, d);
    g = tcp_get(&p, 9, 9, &d);   CHECK(g == 3 && d == 1 && p.recycled == 1, "recycled %d define %d", g, d);
    g = tcp_get(&p, 3, 3, &d);   CHECK(d == 1 && p.stolen == 1, "everything on screen: stolen %ld", p.stolen);
    tcp_put(&p, 0);                                              /* pair 0 is curses' own: ignored */
    tcp_free(&p);

    {
        enum { CELLS = 200, NPAIRS = 300 };     /* fewer cells than pairs: nothing is ever stolen */
        static int cell[CELLS], cfg[CELLS], cbg[CELLS];
        unsigned rnd = 12345;
        int bad = 0;
        CHECK(tcp_init(&p, NPAIRS), "tcp_init(%d) failed", NPAIRS);
        for (step = 0; step < 200000 && !bad; step++) {
            int k, fg, bg, pr;
            rnd = rnd * 1103515245u + 12345u;
            k = (int)((rnd >> 8) % CELLS);
            fg = (int)((rnd >> 20) % 20);            /* 400 combinations: more than the pairs */
            bg = (int)((rnd >> 26) % 20);
            pr = tcp_get(&p, fg, bg, &d);
            tcp_put(&p, cell[k]);
            cell[k] = pr; cfg[k] = fg; cbg[k] = bg;
            if (step % 997 == 0) {
                long sum = 0;
                for (i = 1; i <= p.n; i++) sum += p.refs[i];
                for (i = 0; i < CELLS; i++)
                    if (cell[i] && (p.fg[cell[i]] != cfg[i] || p.bg[cell[i]] != cbg[i])) bad = 1;
                {
                    long cells_with_pairs = 0;
                    for (i = 0; i < CELLS; i++) cells_with_pairs += cell[i] != 0;
                    if (sum != cells_with_pairs) bad = 2;
                }
            }
        }
        CHECK(!bad, "pair cache inconsistent (%d) at step %d", bad, step);
        CHECK(p.hits > 0 && p.recycled > 0 && !p.stolen, "random run: hits %ld recycled %ld stolen %ld", p.hits,
              p.recycled, p.stolen);
        tcp_free(&p);
    }
}

int main(void) {
    test_kitty();
    test_query();
    test_timing();
    test_x11();
    test_edges();
    test_buttons();
    test_pairs();
    printf("test_tty_input: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
