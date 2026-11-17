/* gui_credits.c - GuiWinGame: the end poem (texts/end.txt) and the credits (texts/credits.txt).
 *
 * Shown with the poem after the player first enters the End exit portal (NetHandlerPlayClient: SPacketChangeGameState
 * 4 with value 1), and without it from the main menu's copyright line. PLAYERNAME is replaced by the session name;
 * every "§f§k§a§b" marker of the poem becomes "§f§k" + 3..6 X (java.util.Random(8124371), one generator for the whole
 * file) so it renders as scrambled text; each file line is wrapped to 274 px and followed by an empty line, eight more
 * empty lines separate the poem from the credits, tabs in the credits become four spaces, "[C]" lines are centred.
 * The text scrolls up over a darkened, scrolling dirt background with the title logo on top and the vignette over it;
 * the poem scrolls at 0.5 px per time unit, the credits alone at 0.75. ESC or the end of the text runs on_finished
 * (PERFORM_RESPAWN) and closes the screen. While the screen is open the music ticker plays music.credits. */
#include "gui.h"
#include "gui_screens.h"
#include "net.h"
#include "assets.h"
#include "textures.h"
#include "sound.h"
#include "player.h"
#include <stdlib.h>
#include <string.h>

void sound_set_music_context(int credits_screen, int end_boss);   /* sound.c: Minecraft.getAmbientMusicType */

#define SECT "\xC2\xA7"

typedef struct {
    int poem;
    void (*on_finished)(Game *g);
    float time;
    char **lines;
    int count, cap;
    int total_scroll;          /* totalScrollLength = lines * 12 */
    float speed;
    int loaded, finished;
} WinGame;

static void push_line(char ***lines, int *count, int *cap, const char *s) {
    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 256;
        *lines = xrealloc(*lines, sizeof(char *) * (size_t)*cap);
    }
    (*lines)[(*count)++] = xstrdup(s);
}

/* String.replaceAll(literal, literal) for the markers used here */
static char *replace_all(const char *s, const char *what, const char *with) {
    size_t wl = strlen(what), ol = strlen(with), n = 0;
    for (const char *p = strstr(s, what); p; p = strstr(p + wl, what)) n++;
    char *out = xmalloc(strlen(s) + n * (ol > wl ? ol - wl : 0) + 1);
    char *o = out;
    const char *p = s;
    for (const char *q = strstr(p, what); q; q = strstr(p, what)) {
        memcpy(o, p, (size_t)(q - p)); o += q - p;
        memcpy(o, with, ol); o += ol;
        p = q + wl;
    }
    strcpy(o, p);
    return out;
}

/* FontRenderer.listFormattedStringToWidth: wrapFormattedStringToWidth(...).split("\n") (Java drops trailing empty
 * pieces, and a string without any newline is returned whole) */
static void add_wrapped(char ***lines, int *count, int *cap, const char *s) {
    static char buf[16384];
    font_wrap(s, 274, buf, sizeof buf);
    if (!strchr(buf, '\n')) { push_line(lines, count, cap, buf); return; }
    size_t len = strlen(buf);
    while (len > 0 && buf[len - 1] == '\n') buf[--len] = 0;   /* trailing empty strings removed */
    char *p = buf;
    for (;;) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        push_line(lines, count, cap, p);
        if (!nl) break;
        p = nl + 1;
    }
    (void)len;
}

/* BufferedReader.readLine over a whole file: \n, \r or \r\n end a line; no empty line after a final terminator */
static int next_line(const char **pp, char *out, size_t n) {
    const char *p = *pp;
    if (!*p) return 0;
    size_t k = 0;
    while (*p && *p != '\n' && *p != '\r') { if (k + 1 < n) out[k++] = *p; p++; }
    out[k] = 0;
    if (*p == '\r') { p++; if (*p == '\n') p++; }
    else if (*p == '\n') p++;
    *pp = p;
    return 1;
}

static const char *session_name(void) { return g_net.username[0] ? g_net.username : "Player"; }

/* GuiWinGame.initGui's text preparation */
static int load_lines(int poem, const char *name, char ***out_lines, int *out_cap) {
    char **lines = NULL;
    int count = 0, cap = 0;
    char line[8192];
    if (poem) {
        uint8_t *txt = assets_load("minecraft", "texts/end.txt", NULL);
        if (txt) {
            const char *marker = SECT "f" SECT "k" SECT "a" SECT "b";
            JRandom r;
            jr_seed(&r, 8124371LL);
            const char *p = (const char *)txt;
            while (next_line(&p, line, sizeof line)) {
                char *s = replace_all(line, "PLAYERNAME", name);
                char *m;
                while ((m = strstr(s, marker))) {
                    int nx = jr_next_int_n(&r, 4) + 3;
                    size_t pre = (size_t)(m - s);
                    char *t = xmalloc(strlen(s) + 16);
                    memcpy(t, s, pre);
                    snprintf(t + pre, strlen(s) + 16 - pre, SECT "f" SECT "k%.*s%s", nx, "XXXXXXXX", m + strlen(marker));
                    free(s);
                    s = t;
                }
                add_wrapped(&lines, &count, &cap, s);
                push_line(&lines, &count, &cap, "");
                free(s);
            }
            free(txt);
            for (int i = 0; i < 8; i++) push_line(&lines, &count, &cap, "");
        } else {
            log_warn("Couldn't load credits: texts/end.txt missing");
        }
    }
    uint8_t *txt = assets_load("minecraft", "texts/credits.txt", NULL);
    if (txt) {
        const char *p = (const char *)txt;
        while (next_line(&p, line, sizeof line)) {
            char *s = replace_all(line, "PLAYERNAME", name);
            char *t = replace_all(s, "\t", "    ");
            add_wrapped(&lines, &count, &cap, t);
            push_line(&lines, &count, &cap, "");
            free(s);
            free(t);
        }
        free(txt);
    } else {
        log_warn("Couldn't load credits: texts/credits.txt missing");
    }
    *out_lines = lines;
    if (out_cap) *out_cap = cap;
    return count;
}

int gui_win_game_lines(int poem, const char *player_name, char ***out_lines) {
    return load_lines(poem, player_name ? player_name : session_name(), out_lines, NULL);
}

static void win_init(Screen *s, Game *g) {
    (void)g;
    WinGame *d = s->data;
    if (d->loaded) return;   /* initGui: lines are prepared once */
    d->loaded = 1;
    d->count = load_lines(d->poem, session_name(), &d->lines, &d->cap);
    d->total_scroll = d->count * 12;
    sound_set_music_context(1, 0);
}

/* sendRespawnPacket */
static void win_finish(Screen *s, Game *g) {
    WinGame *d = s->data;
    if (d->finished) return;
    d->finished = 1;
    void (*fn)(Game *) = d->on_finished;
    if (fn) fn(g);
    game_display_screen(g, NULL);
}

static float end_time(Screen *s) {
    WinGame *d = s->data;
    return (float)(d->total_scroll + s->height + s->height + 24) / d->speed;
}

/* GuiWinGame.updateScreen: the screen pauses a single-player game, and a paused runTick updates neither the music
 * ticker nor the sound handler - so the screen does both itself, or music.credits would never start (and whatever
 * was playing would carry on). Vanilla does it unconditionally, so in multiplayer they run twice a tick there too. */
static void win_tick(Screen *s, Game *g) {
    sound_tick(g->player ? &g->player->e : NULL);
    if (((WinGame *)s->data)->time > end_time(s)) win_finish(s, g);
}

static void win_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)chr;
    if (key == KEY_ESCAPE) win_finish(s, g);
}

/* drawWinGameScreen: the dirt background scrolling with the text, brightening in and fading out at the end */
static void draw_background(Screen *s, WinGame *d) {
    int w = s->width, h = s->height;
    float f2 = -d->time * 0.5f * d->speed;
    float f3 = (float)h - d->time * 0.5f * d->speed;
    float f5 = d->time * 0.02f;
    float f7 = (end_time(s) - 20.0f - d->time) * 0.005f;
    if (f7 < f5) f5 = f7;
    if (f5 > 1.0f) f5 = 1.0f;
    f5 *= f5;
    f5 = f5 * 96.0f / 255.0f;
    tex_bind("textures/gui/options_background.png");
    glDisable(GL_BLEND);
    glColor4f(f5, f5, f5, 1.0f);
    const float k = 0.015625f;
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, f2 * k); glVertex2f(0.0f, (float)h);
    glTexCoord2f((float)w * k, f2 * k); glVertex2f((float)w, (float)h);
    glTexCoord2f((float)w * k, f3 * k); glVertex2f((float)w, 0.0f);
    glTexCoord2f(0.0f, f3 * k); glVertex2f(0.0f, 0.0f);
    glEnd();
    glColor4f(1, 1, 1, 1);
}

static void win_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my;
    WinGame *d = s->data;
    /* GuiWinGame.drawScreen: time += partialTicks, which for a screen is Minecraft.getTickLength - the frame's length
     * in ticks - so the scroll clock runs at 20 units a second whatever the frame rate, paused or not */
    d->time += partial;
    draw_background(s, d);
    int x0 = s->width / 2 - 137, y0 = s->height + 50;
    float f2 = -d->time * d->speed;
    glPushMatrix();
    glTranslatef(0.0f, f2, 0.0f);
    tex_bind("textures/gui/title/minecraft.png");
    glColor4f(1, 1, 1, 1);
    glEnable(GL_ALPHA_TEST);
    gui_draw_tex(x0, y0, 0, 0, 155, 44);
    gui_draw_tex(x0 + 155, y0, 0, 45, 155, 44);
    tex_bind("textures/gui/title/edition.png");
    gui_draw_tex_scaled(x0 + 88, y0 + 37, 0.0f, 0.0f, 98, 14, 98, 14, 128.0f, 16.0f);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    int y = y0 + 100;
    for (int i = 0; i < d->count; i++) {
        if (i == d->count - 1) {
            float f3 = (float)y + f2 - (float)(s->height / 2 - 6);
            if (f3 < 0.0f) glTranslatef(0.0f, -f3, 0.0f);   /* the last line stops in the middle of the screen */
        }
        if ((float)y + f2 + 12.0f + 8.0f > 0.0f && (float)y + f2 < (float)s->height) {
            const char *line = d->lines[i];
            if (!strncmp(line, "[C]", 3)) {
                font_draw_shadow(line + 3, (float)(x0 + (274 - font_width(line + 3)) / 2), (float)y, 0xFFFFFF);
            } else {
                font_set_random_seed((int64_t)((float)((int64_t)i * 4238972211LL) + d->time / 4.0f));
                font_draw_shadow(line, (float)x0, (float)y, 0xFFFFFF);
            }
        }
        y += 12;
    }
    glPopMatrix();
    /* the vignette darkens the edges: blendFunc(ZERO, ONE_MINUS_SRC_COLOR) */
    tex_bind("textures/misc/vignette.png");
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(0.0f, (float)s->height);
    glTexCoord2f(1, 1); glVertex2f((float)s->width, (float)s->height);
    glTexCoord2f(1, 0); glVertex2f((float)s->width, 0.0f);
    glTexCoord2f(0, 0); glVertex2f(0.0f, 0.0f);
    glEnd();
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_BLEND);
}

static void win_close(Screen *s, Game *g) {
    (void)g;
    WinGame *d = s->data;
    if (!d) return;
    for (int i = 0; i < d->count; i++) free(d->lines[i]);
    free(d->lines);
    free(d);
    s->data = NULL;
}

static void win_closed(Screen *s, Game *g) {
    (void)g;
    if (s->data) sound_set_music_context(0, 0);
}

static const ScreenClass WIN_GAME_CLASS = {"GuiWinGame", win_init, win_draw, win_tick, win_key, NULL, NULL, NULL, NULL,
                                           win_close, 1, win_closed};

Screen *screen_win_game(int poem, void (*on_finished)(Game *g)) {
    WinGame *d = xcalloc(1, sizeof *d);
    d->poem = poem;
    d->on_finished = on_finished;
    d->speed = poem ? 0.5f : 0.75f;
    return screen_new(&WIN_GAME_CLASS, d);
}
