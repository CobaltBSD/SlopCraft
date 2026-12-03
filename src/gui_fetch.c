/* gui_fetch.c - the first-run screen: what a windowed client shows when the default resources are missing, in place
 * of the fatal "download them once with --fetch-assets". It says what is missing, where the files come from and
 * about how much is downloaded, and has two buttons, Download and Quit; nothing is downloaded before Download is
 * pressed. While the download runs (fetch.c's fetch_run, on a thread of its own, so the window keeps answering) it
 * shows the stage, the files and bytes done of it, a progress bar and Cancel; a failed run shows the reason with
 * Retry and Quit; a complete one returns to the caller, and start-up goes on in the same process (game.c
 * first_run). Cancel keeps what was downloaded - every file is in place whole or not at all (fetch.h) - and
 * Download then resumes from there.
 *
 * The screen cannot use anything it is there to download: no font texture, no GUI textures, no language file, no
 * sounds. It draws flat rectangles with the fixed-function GL every front end has, and its text with the 5x7 bitmap
 * font below, in English. The font is this file's own (drawn for it, one bit per pixel): the printable ASCII, which
 * is all a path, a URL and these messages need; any other byte draws as "?".
 *
 * Scripts (--script): the screen runs before the game's first frame, where the script's frame numbers do not count
 * yet, so it has an operation of its own, "fetch", whose lines at the head of a script are counted in the screen's
 * frames (FetchScreenHooks.script_op, game.c):
 *   fetch download | retry | cancel | quit     the button of that name, when the screen has it now
 *   fetch click <x> <y>                        a left click at that window pixel
 *   fetch wait <state> [seconds]               hold the script until the screen is idle, running, objects (running,
 *                                              with at least one asset object done) or error; 120 seconds at most
 *   fetch shot <file.png>                      (game.c) the frame as drawn */
#include "gui.h"
#include "fetch.h"
#include "gl_include.h"
#include "net.h"
#include "platform.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the font: 5 pixels wide, 7 high, a row per byte with bit 4 the leftmost pixel; ' ' to '~'. The four letters
 * with a tail (g p q y) are drawn two rows lower, their bowls on the line and the tails under it. */
enum { FONT_W = 5, FONT_H = 7, FONT_ADVANCE = 6, FONT_LINE = 11 };
static const unsigned char FONT[95][FONT_H] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /*   */ {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}, /* ! */
    {0x0A, 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00}, /* " */ {0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A}, /* # */
    {0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04}, /* $ */ {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}, /* % */
    {0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D}, /* & */ {0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ' */
    {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}, /* ( */ {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}, /* ) */
    {0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00}, /* * */ {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}, /* + */
    {0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08}, /* , */ {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, /* - */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}, /* . */ {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00}, /* / */
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 0 */ {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, /* 2 */ {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, /* 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 4 */ {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, /* 5 */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 6 */ {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 8 */ {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, /* 9 */
    {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}, /* : */ {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x04, 0x08}, /* ; */
    {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}, /* < */ {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}, /* = */
    {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}, /* > */ {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}, /* ? */
    {0x0E, 0x11, 0x01, 0x0D, 0x15, 0x15, 0x0E}, /* @ */ {0x0E, 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11}, /* A */
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */ {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
    {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}, /* D */ {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */ {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, /* G */
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */ {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* I */
    {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}, /* J */ {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */ {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
    {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11}, /* N */ {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */ {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */ {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */ {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */ {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, /* W */
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */ {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, /* Y */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, /* Z */ {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}, /* [ */
    {0x00, 0x10, 0x08, 0x04, 0x02, 0x01, 0x00}, /* \ */ {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}, /* ] */
    {0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00}, /* ^ */ {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}, /* _ */
    {0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00}, /* ` */ {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}, /* a */
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E}, /* b */ {0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E}, /* c */
    {0x01, 0x01, 0x0D, 0x13, 0x11, 0x11, 0x0F}, /* d */ {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}, /* e */
    {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08}, /* f */ {0x0F, 0x11, 0x11, 0x11, 0x0F, 0x01, 0x0E}, /* g */
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11}, /* h */ {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E}, /* i */
    {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C}, /* j */ {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12}, /* k */
    {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* l */ {0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11}, /* m */
    {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11}, /* n */ {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E}, /* o */
    {0x1E, 0x11, 0x11, 0x11, 0x1E, 0x10, 0x10}, /* p */ {0x0F, 0x11, 0x11, 0x11, 0x0F, 0x01, 0x01}, /* q */
    {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10}, /* r */ {0x00, 0x00, 0x0E, 0x10, 0x0E, 0x01, 0x1E}, /* s */
    {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06}, /* t */ {0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D}, /* u */
    {0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* v */ {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A}, /* w */
    {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}, /* x */ {0x11, 0x11, 0x11, 0x11, 0x0F, 0x01, 0x0E}, /* y */
    {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F}, /* z */ {0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02}, /* { */
    {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* | */ {0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08}, /* } */
    {0x00, 0x00, 0x08, 0x15, 0x02, 0x00, 0x00}, /* ~ */
};

/* the colours, 0xRRGGBB */
enum {
    COL_BACK = 0x1D2025, COL_PANEL = 0x2A2E35, COL_TEXT = 0xE8E8E8, COL_DIM = 0x9BA1A8, COL_TITLE = 0xFFFFFF,
    COL_BUTTON = 0x4A4F58, COL_BUTTON_HOVER = 0x666C78, COL_PRIMARY = 0x3B7F2A, COL_PRIMARY_HOVER = 0x4C9E37,
    COL_BAR_BACK = 0x14161A, COL_BAR = 0x56A63C, COL_ERROR = 0xF07070, COL_EDGE = 0x0C0D0F
};

static void set_colour(int rgb) {
    glColor4f((float)((rgb >> 16) & 255) / 255.0f, (float)((rgb >> 8) & 255) / 255.0f, (float)(rgb & 255) / 255.0f,
              1.0f);
}

static void fill_rect(int x0, int y0, int x1, int y1, int rgb) {
    set_colour(rgb);
    glBegin(GL_QUADS);
    glVertex2f((float)x0, (float)y0);
    glVertex2f((float)x0, (float)y1);
    glVertex2f((float)x1, (float)y1);
    glVertex2f((float)x1, (float)y0);
    glEnd();
}

/* n bytes of s at (x, y), each font pixel px window pixels: a quad per run of set pixels in a row */
static void draw_text_n(int x, int y, int px, int rgb, const char *s, int n) {
    set_colour(rgb);
    glBegin(GL_QUADS);
    for (int i = 0; i < n; i++, x += FONT_ADVANCE * px) {
        unsigned char c = (unsigned char)s[i];
        const unsigned char *rows = FONT[(c >= 32 && c < 127 ? c : '?') - 32];
        int top = y + (c == 'g' || c == 'p' || c == 'q' || c == 'y' ? 2 * px : 0);
        for (int r = 0; r < FONT_H; r++) {
            for (int b = 0; b < FONT_W; b++) {
                if (!(rows[r] & (0x10 >> b))) continue;
                int e = b + 1;
                while (e < FONT_W && (rows[r] & (0x10 >> e))) e++;
                float x0 = (float)(x + b * px), x1 = (float)(x + e * px);
                float y0 = (float)(top + r * px), y1 = (float)(top + (r + 1) * px);
                glVertex2f(x0, y0);
                glVertex2f(x0, y1);
                glVertex2f(x1, y1);
                glVertex2f(x1, y0);
                b = e;
            }
        }
    }
    glEnd();
}

static void draw_text(int x, int y, int px, int rgb, const char *s) {
    draw_text_n(x, y, px, rgb, s, (int)strlen(s));
}

/* s in lines of at most cols characters, broken at spaces where there are some (a path or a URL longer than a line
 * is cut where the line ends); returns the y under the last line */
static int draw_wrapped(int x, int y, int px, int rgb, const char *s, int cols) {
    if (cols < 8) cols = 8;
    while (*s) {
        while (*s == ' ') s++;
        int len = (int)strlen(s), n = len;
        if (n > cols) {
            n = cols;
            while (n > 0 && s[n] != ' ') n--;
            if (n < cols / 2) n = cols;     /* no space worth breaking at */
        }
        draw_text_n(x, y, px, rgb, s, n);
        y += FONT_LINE * px;
        s += n;
    }
    return y;
}

/* ---- the download, on its thread */
enum { ST_IDLE, ST_RUNNING, ST_CANCELLING, ST_ERROR, ST_DONE };
enum { ACT_NONE, ACT_DOWNLOAD, ACT_RETRY, ACT_CANCEL, ACT_QUIT };

typedef struct { int x0, y0, x1, y1, action; } FetchButton;

static struct {
    const char *root;
    NetMutex *lock;            /* st, result and finished, between the download's threads and the screen's */
    NetThread *thread;
    FetchStatus st;
    int result, finished;
    volatile int cancel;
    int state;
    int was_cancelled;         /* idle after a Cancel: the screen says that the files are kept */
    char error[sizeof ((FetchStatus *)0)->error];
    FetchButton buttons[4];
    int button_count;
} F;

/* fetch_run's progress callback: under the run's lock, on one of its threads */
static void job_progress(void *ctx, const FetchStatus *st) {
    (void)ctx;
    net_mutex_lock(F.lock);
    F.st = *st;
    net_mutex_unlock(F.lock);
}

static void job_main(void *arg) {
    (void)arg;
    FetchOptions o;
    FetchStatus last;
    memset(&o, 0, sizeof o);
    memset(&last, 0, sizeof last);
    o.progress = job_progress;
    o.cancel = &F.cancel;
    int r = fetch_run(F.root, &o, &last);
    net_mutex_lock(F.lock);
    F.st = last;
    F.result = r;
    F.finished = 1;
    net_mutex_unlock(F.lock);
}

static void job_start(void) {
    memset(&F.st, 0, sizeof F.st);
    F.cancel = 0;
    F.finished = 0;
    F.was_cancelled = 0;
    F.error[0] = 0;
    F.state = ST_RUNNING;
    log_info("first run: the player asked for the download");
    F.thread = net_thread_start(job_main, NULL);
    if (!F.thread) job_main(NULL);          /* no thread to be had: the window waits for it */
}

/* the thread's end, seen from the screen's loop */
static void job_poll(void) {
    if (F.state != ST_RUNNING && F.state != ST_CANCELLING) return;
    net_mutex_lock(F.lock);
    int finished = F.finished, result = F.result;
    net_mutex_unlock(F.lock);
    if (!finished) return;
    if (F.thread) net_thread_join(F.thread);
    F.thread = NULL;
    if (result == FETCH_OK) {
        F.state = ST_DONE;
    } else if (result == FETCH_CANCELLED) {
        F.state = ST_IDLE;
        F.was_cancelled = 1;
    } else {
        F.state = ST_ERROR;
        snprintf(F.error, sizeof F.error, "%s", F.st.error);
    }
}

static void act(int action) {
    switch (action) {
    case ACT_DOWNLOAD: if (F.state == ST_IDLE) job_start(); break;
    case ACT_RETRY:    if (F.state == ST_ERROR) job_start(); break;
    case ACT_CANCEL:
        if (F.state == ST_RUNNING) {
            log_info("first run: the player cancelled the download");
            F.cancel = 1;
            F.state = ST_CANCELLING;
        }
        break;
    default: break;
    }
}

/* ---- the picture */
static int g_mx, g_my;

static void add_button(int x, int y, int w, int h, int px, const char *label, int action, int primary) {
    int hover = g_mx >= x && g_mx < x + w && g_my >= y && g_my < y + h;
    int rgb = primary ? (hover ? COL_PRIMARY_HOVER : COL_PRIMARY) : (hover ? COL_BUTTON_HOVER : COL_BUTTON);
    fill_rect(x - px, y - px, x + w + px, y + h + px, COL_EDGE);
    fill_rect(x, y, x + w, y + h, rgb);
    int tw = (int)strlen(label) * FONT_ADVANCE * px - px;
    draw_text(x + (w - tw) / 2, y + (h - FONT_H * px) / 2, px, COL_TITLE, label);
    if (F.button_count < (int)(sizeof F.buttons / sizeof F.buttons[0])) {
        FetchButton *b = &F.buttons[F.button_count++];
        b->x0 = x; b->y0 = y; b->x1 = x + w; b->y1 = y + h;
        b->action = action;
    }
}

static void megabytes(char *out, size_t n, int64_t bytes) {
    snprintf(out, n, "%.1f", (double)bytes / 1e6);
}

static void draw_screen(int w, int h) {
    int px = 1;
    while (px < 4 && w / (px + 1) >= 420 && h / (px + 1) >= 230) px++;
    int margin = 12 * px;
    int cw = w - 2 * margin;
    if (cw > 400 * px) cw = 400 * px;
    int x = (w - cw) / 2, cols = cw / (FONT_ADVANCE * px);
    /* the buttons along the bottom, where they are whatever the text above them wraps to */
    int bh = 20 * px, bw = 96 * px, gap = 8 * px, by = h - bh - 12 * px;
    char line[1800], src[1100], a[32], b[32];

    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(0x1D / 255.0f, 0x20 / 255.0f, 0x25 / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    F.button_count = 0;

    int y = 14 * px;
    draw_text(x, y, 2 * px, COL_TITLE, "SlopCraft");
    y += 2 * FONT_LINE * px + 4 * px;
    fill_rect(x, y, x + cw, y + px, COL_PANEL);
    y += 7 * px;

    net_mutex_lock(F.lock);
    FetchStatus st = F.st;
    net_mutex_unlock(F.lock);
    fetch_manifest_source(src, sizeof src);

    if (F.state == ST_IDLE || F.state == ST_ERROR) {
        if (F.state == ST_ERROR) {
            y = draw_wrapped(x, y, px, COL_ERROR, "The download failed:", cols);
            y = draw_wrapped(x, y, px, COL_TEXT, F.error, cols);
            y += 5 * px;
            draw_wrapped(x, y, px, COL_DIM, "What was downloaded is kept: Retry fetches only what is still missing.",
                         cols);
        } else {
            y = draw_wrapped(x, y, px, COL_TEXT, "The game files are missing.", cols);
            snprintf(line, sizeof line, "There are no default resources under %s/resources.", F.root);
            y = draw_wrapped(x, y, px, COL_DIM, line, cols);
            y += 5 * px;
            snprintf(line, sizeof line, "SlopCraft can download them now: Minecraft 1.12.2's client jar and its "
                     "assets, about %d MB, from Mojang's public servers (%s).", FETCH_APPROX_MB, src);
            y = draw_wrapped(x, y, px, COL_TEXT, line, cols);
            y += 5 * px;
            snprintf(line, sizeof line, "They are saved under %s, and every file is checked against the SHA-1 that "
                     "Mojang's manifests name. Nothing is downloaded before you press Download.", F.root);
            y = draw_wrapped(x, y, px, COL_DIM, line, cols);
            if (F.was_cancelled) {
                y += 5 * px;
                draw_wrapped(x, y, px, COL_TEXT, "Cancelled. What was downloaded is kept: Download resumes from there.",
                             cols);
            }
        }
        if (F.state == ST_ERROR) add_button(x, by, bw, bh, px, "Retry", ACT_RETRY, 1);
        else add_button(x, by, bw, bh, px, "Download", ACT_DOWNLOAD, 1);
        add_button(x + bw + gap, by, bw, bh, px, "Quit", ACT_QUIT, 0);
        return;
    }

    /* running, or stopping: the stage, its files and bytes, the bar */
    int stage = st.stage < 0 || st.stage >= FETCH_STAGE_COUNT ? 0 : st.stage;
    int steps = FETCH_STAGE_LIBRARIES;           /* the stages a run without the libraries has */
    snprintf(line, sizeof line, "%s (step %d of %d): %s", F.state == ST_CANCELLING ? "Cancelling" : "Downloading",
             stage + 1 > steps ? steps : stage + 1, steps, fetch_stage_name(stage));
    y = draw_wrapped(x, y, px, COL_TEXT, line, cols);
    snprintf(line, sizeof line, "from %s into %s", src, F.root);
    y = draw_wrapped(x, y, px, COL_DIM, line, cols);
    y += 5 * px;
    megabytes(a, sizeof a, st.bytes_done);
    megabytes(b, sizeof b, st.bytes_total);
    if (st.files_total > 0 && st.bytes_total > 0)
        snprintf(line, sizeof line, "%d of %d files, %s of %s MB", st.files_done, st.files_total, a, b);
    else if (st.files_total > 0)
        snprintf(line, sizeof line, "%d of %d files, %s MB", st.files_done, st.files_total, a);
    else
        snprintf(line, sizeof line, "%s MB", a);
    if (st.files_failed > 0) {
        size_t l = strlen(line);
        snprintf(line + l, sizeof line - l, " (%d failed)", st.files_failed);
    }
    y = draw_wrapped(x, y, px, COL_TEXT, line, cols);
    y += 3 * px;
    double part = 0.0;
    if (st.bytes_total > 0) part = (double)st.bytes_done / (double)st.bytes_total;
    else if (st.files_total > 0) part = (double)st.files_done / (double)st.files_total;
    if (part < 0.0) part = 0.0;
    if (part > 1.0) part = 1.0;
    fill_rect(x - px, y - px, x + cw + px, y + 10 * px + px, COL_EDGE);
    fill_rect(x, y, x + cw, y + 10 * px, COL_BAR_BACK);
    fill_rect(x, y, x + (int)(cw * part + 0.5), y + 10 * px, COL_BAR);
    y += 10 * px + 5 * px;
    megabytes(a, sizeof a, st.bytes_downloaded);
    snprintf(line, sizeof line, "%d%% of this step, %s MB downloaded so far", (int)(part * 100.0), a);
    y = draw_wrapped(x, y, px, COL_DIM, line, cols);
    if (st.error[0]) draw_wrapped(x, y + 3 * px, px, COL_ERROR, st.error, cols);
    if (F.state == ST_RUNNING) add_button(x, by, bw, bh, px, "Cancel", ACT_CANCEL, 0);
}

static int button_at(int x, int y) {
    for (int i = 0; i < F.button_count; i++) {
        const FetchButton *b = &F.buttons[i];
        if (x >= b->x0 && x < b->x1 && y >= b->y0 && y < b->y1) return b->action;
    }
    return ACT_NONE;
}

static int has_button(int action) {
    for (int i = 0; i < F.button_count; i++) if (F.buttons[i].action == action) return 1;
    return 0;
}

/* a script's "fetch wait <state>": 1 when the screen is in it */
static int in_state(const char *name) {
    if (!strcmp(name, "idle")) return F.state == ST_IDLE;
    if (!strcmp(name, "running")) return F.state == ST_RUNNING;
    if (!strcmp(name, "error")) return F.state == ST_ERROR;
    if (!strcmp(name, "objects")) {
        net_mutex_lock(F.lock);
        int there = F.st.stage == FETCH_STAGE_OBJECTS && F.st.files_done > 0;
        net_mutex_unlock(F.lock);
        return F.state == ST_RUNNING && there;
    }
    return 1;       /* an unknown state is not waited for */
}

int fetch_screen_run(Game *g, const char *root, const FetchScreenHooks *hooks) {
    memset(&F, 0, sizeof F);
    F.root = root;
    F.lock = net_mutex_new();
    F.state = ST_IDLE;
    int quit = 0, unattended = 0, sframe = 0;
    char wait_for[32] = "";
    double wait_until = 0.0;
    log_info("first run: no default resources under %s/resources; offering to download them", root);
    while (F.state != ST_DONE) {
        Event ev;
        int action = ACT_NONE;
        while (plat_poll_event(&ev)) {
            if (ev.type == EV_CLOSE) action = ACT_QUIT;
            else if (ev.type == EV_RESIZE || ev.type == EV_FOCUS) {
                if (hooks && hooks->on_event) hooks->on_event(g, &ev);
            }
            else if (ev.type == EV_MOUSE_DOWN && ev.key == MOUSE_LEFT) action = button_at(ev.x, ev.y);
            else if (ev.type == EV_KEY_DOWN && ev.key == KEY_RETURN && !ev.repeat)
                action = F.state == ST_IDLE ? ACT_DOWNLOAD : F.state == ST_ERROR ? ACT_RETRY : ACT_NONE;
            else if (ev.type == EV_KEY_DOWN && ev.key == KEY_ESCAPE && !ev.repeat) action = ACT_CANCEL;
            if (action == ACT_QUIT) quit = 1;
            else act(action);
            action = ACT_NONE;
        }
        job_poll();
        if (F.state == ST_DONE) break;
        plat_get_size(&g->display_width, &g->display_height);
        plat_get_mouse(&g_mx, &g_my);
        if (g->display_width > 0 && g->display_height > 0) draw_screen(g->display_width, g->display_height);
        /* the script's ops for this frame, after the picture so that "shot" has it and a click finds its button */
        if (hooks && hooks->script_op) {
            char arg[256];
            if (wait_for[0] && (in_state(wait_for) || plat_time() >= wait_until)) {
                if (!in_state(wait_for)) log_warn("script: fetch wait %s gave up", wait_for);
                wait_for[0] = 0;
            }
            int r = 0;
            while (!wait_for[0] && !quit && (r = hooks->script_op(g, sframe, arg, sizeof arg)) > 0) {
                int cx = 0, cy = 0;
                double secs = 120.0;
                char name[32] = "";
                if (!strcmp(arg, "download") || !strcmp(arg, "retry") || !strcmp(arg, "cancel")) {
                    int want = arg[0] == 'd' ? ACT_DOWNLOAD : arg[0] == 'r' ? ACT_RETRY : ACT_CANCEL;
                    if (has_button(want)) act(want);
                    else log_warn("script: fetch %s: the screen has no such button now", arg);
                } else if (!strcmp(arg, "quit")) {
                    quit = 1;
                } else if (sscanf(arg, "click %d %d", &cx, &cy) == 2) {
                    int hit = button_at(cx, cy);
                    if (hit == ACT_QUIT) quit = 1;
                    else act(hit);
                } else if (sscanf(arg, "wait %31s %lf", name, &secs) >= 1) {
                    snprintf(wait_for, sizeof wait_for, "%s", name);
                    wait_until = plat_time() + secs;
                } else {
                    log_warn("script: fetch %s: not an operation of the first-run screen", arg);
                }
                job_poll();
                if (F.state == ST_DONE) break;
            }
            /* a script with nothing more for this screen and no download going on: nobody will press anything */
            if (r < 0 && (F.state == ST_IDLE || F.state == ST_ERROR)) unattended = 1;
            if (!wait_for[0]) sframe++;
        }
        plat_swap_buffers();
        if (quit || unattended) break;
        plat_sleep_ms(10);
    }
    if (F.state == ST_RUNNING || F.state == ST_CANCELLING) {      /* Quit or the window's close mid-download */
        F.cancel = 1;
        while (F.state == ST_RUNNING || F.state == ST_CANCELLING) {
            job_poll();
            if (F.state == ST_DONE) break;
            plat_sleep_ms(10);
        }
    }
    int done = F.state == ST_DONE;
    net_mutex_free(F.lock);
    F.lock = NULL;
    /* what the screen changed of the GL's state, as a new context has it: the loading screen comes next */
    glClearColor(0, 0, 0, 0);
    glColor4f(1, 1, 1, 1);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    if (done) { log_info("first run: the game files are in place; starting"); return FETCH_SCREEN_DONE; }
    if (quit) { log_info("first run: the player quit without the game files"); return FETCH_SCREEN_QUIT; }
    return FETCH_SCREEN_UNATTENDED;
}
