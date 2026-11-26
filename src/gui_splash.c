/* gui_splash.c - what is on the screen while the game loads, before the first frame of the main menu.
 *
 * Without Forge mods it is vanilla's Minecraft.drawSplashScreen: the Mojang logo, 256x256 in GUI units, centred on
 * white, drawn once and left there while the models and the atlas are made. With Forge mods it is FML's
 * SplashProgress (FMLClientHandler.beginMinecraftLoading .. finishMinecraftLoading), drawn as FML draws it, in window
 * pixels around a 640x480 centre: the Mojang logo at 512x512, a "Memory Used / Total" bar at the top (the JVM's
 * heap), up to three progress bars - ProgressManager's first, second-to-last and last, "title - message" over a
 * box with step/steps - and the animated Forge anvil in the bottom right corner. config/splash.properties is read
 * as FML reads it (enabled, rotate, showMemory, logoOffset and the colours; FML writes it with its defaults when it
 * is missing, and so does this); enabled=false falls back to vanilla's screen, as SplashProgress.drawVanillaScreen.
 *
 * Threads. FML draws its splash on a thread of its own, at up to 100 frames a second, while the main thread loads,
 * so the anvil turns and the memory bar moves however long one mod takes. So does this: SplashProgress.start's
 * thread is a thread with a GL context of its own on the window (plat_gl_thread_start), which draws a frame every
 * SPLASH_THREAD_FRAME seconds and samples the JVM's heap for each (Runtime.maxMemory / totalMemory / freeMemory, as
 * drawMemoryBar does: forge_memory attaches the thread to the JVM). Its context shares nothing with the game's -
 * the logo, the font page and the anvil are its own textures, decoded on the main thread at the start - so the GL
 * state and the objects the engine and the mods make on the main thread meanwhile (textures, display lists, the
 * atlas, a mod's own GL calls through the bridge) are untouched by it, and nothing has to be saved or put back;
 * FML needs SplashProgress.mutex and pause() because its splash takes over the main thread's own context, which
 * this one never does. What the two threads share is the bars and the messages, under the thread's lock: the main
 * thread changes them (ProgressManager's push / step / pop through Native.progress, and the engine's own phases,
 * splash_push / splash_step around the model bake), the splash thread copies what it draws. The window stays the
 * main thread's: its events are drained there (Display.processMessages, from the same calls and from every line the
 * Java side logs, at most every SPLASH_FRAME seconds) - a resize is applied, a close is remembered for when loading
 * ends, input is dropped. splash_finish stops the thread and waits for it, before the main menu's first frame.
 *
 * Where there is no second context (the headless, terminal and DRM builds, a driver that refuses one, or
 * SC_SPLASH_THREAD=0), the screen is drawn on the main thread instead, from the loading itself: from those same
 * calls, at most every SPLASH_FRAME seconds, never inside another redraw, and never while a framebuffer object or a
 * shader program is bound (a mod in the middle of drawing to one); such a redraw saves and restores every GL state
 * it touches, matrices and the texture binding included, so the GL state a mod's code (or Forge's GlStateManager
 * cache) has set up is the same after it. A long stretch inside one mod with no progress step and no log line then
 * shows the last frame until the next one. Vanilla's screen (no Forge mods) is always drawn that way - once, as
 * Minecraft.drawSplashScreen draws it, and again only when the window's size or focus or the logo changes (pump).
 *
 * SC_SPLASH_SHOTS=<directory> (developer aid) saves what is drawn there as splash-NNNN.png - every redraw on the
 * main thread, and at most SPLASH_SHOTS_PER_SECOND frames a second of the splash thread's: script frames do not run
 * while the game loads, so this is how a scripted run sees the loading screen. */
#include "gui.h"
#include "textures.h"
#include "assets.h"
#include "forge.h"
#include "options.h"
#include "render_shader.h"   /* gl_caps: glActiveTexture only where the GL has multitexture */
#include "render_gl.h"       /* gl_debug_check: SC_GLDEBUG */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_CURRENT_PROGRAM
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_ACTIVE_TEXTURE
#define GL_ACTIVE_TEXTURE 0x84E0
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#define SPLASH_FRAME (1.0 / 30.0)          /* a main-thread redraw costs the loading time: at most this often */
#define SPLASH_THREAD_FRAME (1.0 / 60.0)   /* the splash thread's frame (FML's runs at Display.sync(100)) */
#define SPLASH_SHOTS_PER_SECOND 10         /* SC_SPLASH_SHOTS from the splash thread */
#define SPLASH_BARS 32
#define SPLASH_FEW_STEPS 64                /* a bar with at most this many steps is drawn at every step */

typedef struct {
    int id;
    char title[128];
    char message[192];
    int step, steps;
} SplashBar;

static struct {
    int active, forge, closed, drawing;
    Game *g;
    void (*on_event)(Game *g, const Event *ev);
    double t0, last_draw, last_events;
    SplashBar bars[SPLASH_BARS];
    int count, next_id;
    char shots[1024];
    int shot_no;
    /* config/splash.properties */
    int rotate, show_memory, logo_offset;
    uint32_t background, font, bar_border, bar, bar_background, mem_good, mem_warn, mem_low;
    float mem_percent;
    double mem_change_time;
    /* the Forge screen's own textures (made in the context that draws it), from pixels decoded at the start */
    uint8_t *logo_px, *font_px, *anvil_px;
    int logo_w, logo_h, font_w, font_h, anvil_w, anvil_h, anvil_frames;
    GLuint logo_tex, font_tex, anvil_tex;
    uint32_t font_codes[256];
    int font_widths[256];
    /* the splash thread (SplashProgress.start's), or NULL when the main thread draws */
    PlatGLThread *thread;
    volatile int stop;
    double last_shot;
    int frames;
    double main_draw_time;   /* SC_TIMELOG: what the main thread's redraws cost */
    /* vanilla's screen: what the last main-thread redraw showed (pump draws it again only when that changed) */
    int drawn_w, drawn_h, drawn_gen, stale;
    double longest_gap, last_frame;   /* SC_TIMELOG: the splash thread's longest time between two frames */
} S;

/* ------------------------------------------------------------------ config/splash.properties */

/* Integer.decode, and Boolean.parseBoolean */
static uint32_t prop_hex(const char *v, uint32_t def) {
    if (!v) return def;
    while (*v == ' ') v++;
    if (*v == '#') return (uint32_t)strtoul(v + 1, NULL, 16);
    return (uint32_t)strtoul(v, NULL, 0);
}

static int prop_bool(const char *v, int def) {
    if (!v) return def;
    while (*v == ' ') v++;
    return (v[0] == 't' || v[0] == 'T') && (v[1] == 'r' || v[1] == 'R') && (v[2] == 'u' || v[2] == 'U') &&
           (v[3] == 'e' || v[3] == 'E') && (v[4] == 0 || v[4] == ' ' || v[4] == '\r');
}

/* the value of key in a java.util.Properties text ("key=value" or "key: value" lines, # and ! comments), or NULL */
static const char *prop_get(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *line = text; line && *line; ) {
        const char *next = strchr(line, '\n');
        while (*line == ' ' || *line == '\t') line++;
        if (*line != '#' && *line != '!' && !strncmp(line, key, kl) &&
            (line[kl] == '=' || line[kl] == ':' || line[kl] == ' ' || line[kl] == '\t')) {
            const char *v = line + kl;
            while (*v == ' ' || *v == '\t') v++;
            if (*v == '=' || *v == ':') v++;
            while (*v == ' ' || *v == '\t') v++;
            size_t l = next ? (size_t)(next - v) : strlen(v);
            while (l && (v[l - 1] == '\r' || v[l - 1] == ' ')) l--;
            if (l >= n) l = n - 1;
            memcpy(out, v, l);
            out[l] = 0;
            return out;
        }
        line = next ? next + 1 : NULL;
    }
    return NULL;
}

/* SplashProgress.start: read the file, take FML's defaults for what it does not say, and write a default file when
 * there is none. Returns "enabled". */
static int splash_config(const char *game_dir) {
    char dir[1200], path[1300], v[64];
    snprintf(dir, sizeof dir, "%s/config", game_dir);
    snprintf(path, sizeof path, "%s/splash.properties", dir);
    size_t len = 0;
    char *text = (char *)file_read(path, &len);
    const char *t = text ? text : "";
    int enabled = prop_bool(prop_get(t, "enabled", v, sizeof v), 1);
    S.rotate = prop_bool(prop_get(t, "rotate", v, sizeof v), 0);
    S.show_memory = prop_bool(prop_get(t, "showMemory", v, sizeof v), 1);
    S.logo_offset = prop_get(t, "logoOffset", v, sizeof v) ? atoi(v) : 0;
    S.background = prop_hex(prop_get(t, "background", v, sizeof v), 0xFFFFFF);
    S.font = prop_hex(prop_get(t, "font", v, sizeof v), 0x000000);
    S.bar_border = prop_hex(prop_get(t, "barBorder", v, sizeof v), 0xC0C0C0);
    S.bar = prop_hex(prop_get(t, "bar", v, sizeof v), 0xCB3D35);
    S.bar_background = prop_hex(prop_get(t, "barBackground", v, sizeof v), 0xFFFFFF);
    S.mem_good = prop_hex(prop_get(t, "memoryGood", v, sizeof v), 0x78CB34);
    S.mem_warn = prop_hex(prop_get(t, "memoryWarn", v, sizeof v), 0xE6E84A);
    S.mem_low = prop_hex(prop_get(t, "memoryLow", v, sizeof v), 0xE42F2F);
    if (!text) {
        dir_create_all(dir);
        FILE *f = fopen(path, "wb");
        if (f) {
            fputs("#Splash screen properties\n"
                  "enabled=true\nrotate=false\nshowMemory=true\nlogoOffset=0\n"
                  "background=0xFFFFFF\nfont=0x0\nbarBorder=0xC0C0C0\nbar=0xCB3D35\nbarBackground=0xFFFFFF\n"
                  "memoryGood=0x78CB34\nmemoryWarn=0xE6E84A\nmemoryLow=0xE42F2F\n"
                  "fontTexture=textures/font/ascii.png\nforgeTexture=fml\\:textures/gui/forge.png\n"
                  "resourcePackPath=resources\n", f);
            fclose(f);
        }
    }
    free(text);
    return enabled;
}

/* ------------------------------------------------------------------ the Forge screen's own textures */

/* FML's forgeTexture: fml:textures/gui/forge.png, square frames stacked downwards (the anvil), out of the shim jar */
static void read_anvil(void) {
    size_t len = 0;
    uint8_t *png = NULL;
    Zip *z = forge_shim_jar()[0] ? zip_open(forge_shim_jar()) : NULL;
    if (z) {
        png = zip_read(z, "assets/fml/textures/gui/forge.png", &len);
        zip_close(z);
    }
    if (!png) png = assets_load("fml", "textures/gui/forge.png", &len);
    if (!png) return;
    S.anvil_px = png_decode(png, len, &S.anvil_w, &S.anvil_h);
    free(png);
    if (S.anvil_px) S.anvil_frames = (S.anvil_h > S.anvil_w && S.anvil_h % S.anvil_w == 0) ? S.anvil_h / S.anvil_w : 1;
}

/* SplashProgress's Texture objects: the logo, the font page (SplashFontRenderer, the ASCII page at the widths the
 * game's FontRenderer measures) and the anvil, decoded here on the main thread, as FML reads them from the default
 * resources rather than the selected packs; made into textures by whichever thread draws */
static void read_pixels(void) {
    S.logo_px = tex_pixels("textures/gui/title/mojang.png", &S.logo_w, &S.logo_h);
    S.font_px = tex_pixels("textures/font/ascii.png", &S.font_w, &S.font_h);
    font_ascii_page(S.font_codes, S.font_widths);
    read_anvil();
}

static GLuint make_texture(const uint8_t *px, int w, int h) {
    GLuint id = 0;
    if (!px || w <= 0 || h <= 0) return 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return id;
}

static void make_textures(void) {
    if (!S.logo_tex) S.logo_tex = make_texture(S.logo_px, S.logo_w, S.logo_h);
    if (!S.font_tex) S.font_tex = make_texture(S.font_px, S.font_w, S.font_h);
    if (!S.anvil_tex) S.anvil_tex = make_texture(S.anvil_px, S.anvil_w, S.anvil_h);
}

static void delete_textures(void) {
    GLuint ids[3] = {S.logo_tex, S.font_tex, S.anvil_tex};
    for (int i = 0; i < 3; i++) if (ids[i]) glDeleteTextures(1, &ids[i]);
    S.logo_tex = S.font_tex = S.anvil_tex = 0;
}

/* ------------------------------------------------------------------ drawing */

static void set_color(uint32_t c) { glColor4ub((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c, 255); }

static void draw_box(int w, int h) {
    glBegin(GL_QUADS);
    glVertex2f(0, 0);
    glVertex2f(0, (float)h);
    glVertex2f((float)w, (float)h);
    glVertex2f((float)w, 0);
    glEnd();
}

static uint32_t utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    uint32_t c = s[0];
    int n = 1;
    if (c >= 0xF0 && s[1] && s[2] && s[3]) { c = (c & 7) << 18 | (s[1] & 63) << 12 | (s[2] & 63) << 6 | (s[3] & 63); n = 4; }
    else if (c >= 0xE0 && s[1] && s[2]) { c = (c & 15) << 12 | (s[1] & 63) << 6 | (s[2] & 63); n = 3; }
    else if (c >= 0xC0 && s[1]) { c = (c & 31) << 6 | (s[1] & 63); n = 2; }
    *p += n;
    return c;
}

/* the glyph of the ASCII page for a code point, -1 when it has none (FontRenderer.getCharWidth's lookup) */
static int glyph_of(uint32_t c) {
    if (c == 0) return -1;
    for (int i = 0; i < 256; i++) if (S.font_codes[i] == c) return i;
    return -1;
}

/* FontRenderer.getStringWidth on the ASCII page (a character it does not have takes no room) */
static int text_width(const char *s) {
    int w = 0;
    while (*s) {
        uint32_t c = utf8_next(&s);
        int g = c == ' ' ? -1 : glyph_of(c);
        w += c == ' ' ? 4 : g >= 0 ? S.font_widths[g] : 0;
    }
    return w;
}

/* SplashFontRenderer.drawString: FontRenderer.renderDefaultChar per glyph, in the font colour */
static void draw_text(const char *s, float x, float y) {
    if (!S.font_tex) return;
    set_color(S.font);
    glEnable(GL_ALPHA_TEST);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, S.font_tex);
    glBegin(GL_QUADS);
    while (*s) {
        uint32_t c = utf8_next(&s);
        if (c == ' ') { x += 4; continue; }
        int g = glyph_of(c);
        if (g < 0) continue;
        float u = (float)(g % 16 * 8), v = (float)(g / 16 * 8), f = (float)S.font_widths[g] - 0.01f;
        glTexCoord2f(u / 128.0f, v / 128.0f); glVertex2f(x, y);
        glTexCoord2f(u / 128.0f, (v + 7.99f) / 128.0f); glVertex2f(x, y + 7.99f);
        glTexCoord2f((u + f - 1.0f) / 128.0f, (v + 7.99f) / 128.0f); glVertex2f(x + f - 1.0f, y + 7.99f);
        glTexCoord2f((u + f - 1.0f) / 128.0f, v / 128.0f); glVertex2f(x + f - 1.0f, y);
        x += (float)S.font_widths[g];
    }
    glEnd();
    glDisable(GL_TEXTURE_2D);
}

/* SplashFontRenderer at glScalef(2, 2, 1) */
static void draw_text2(const char *s, float x, float y) {
    glPushMatrix();
    glTranslatef(x, y, 0);
    glScalef(2, 2, 1);
    draw_text(s, 0, 0);
    glPopMatrix();
}

enum { BAR_WIDTH = 400, BAR_HEIGHT = 20, TEXT_HEIGHT2 = 20, BAR_OFFSET = 55 };

/* SplashProgress.drawBar */
static void draw_bar(const SplashBar *b) {
    char line[400], progress[32];
    snprintf(line, sizeof line, "%s - %s", b->title, b->message);
    draw_text2(line, 0, 0);
    glPushMatrix();
    glTranslatef(0, TEXT_HEIGHT2, 0);
    set_color(S.bar_border);
    draw_box(BAR_WIDTH, BAR_HEIGHT);
    set_color(S.bar_background);
    glTranslatef(1, 1, 0);
    draw_box(BAR_WIDTH - 2, BAR_HEIGHT - 2);
    set_color(S.bar);
    draw_box((BAR_WIDTH - 2) * (b->step + 1) / (b->steps + 1), BAR_HEIGHT - 2);   /* step can be 0 */
    snprintf(progress, sizeof progress, "%d/%d", b->step, b->steps);
    draw_text2(progress, (float)((BAR_WIDTH - 2) / 2 - text_width(progress)), 2);
    glPopMatrix();
}

/* SplashProgress.drawMemoryBar: the JVM's heap - used, the total it has taken (a 2 px mark) and its maximum, read
 * from the JVM's Runtime for every frame, as FML reads them */
static void draw_memory_bar(void) {
    long long max = 0, total = 0, free_b = 0;
    if (!forge_memory(&max, &total, &free_b) || max <= 0) return;
    int max_mb = (int)(max / (1024 * 1024)), total_mb = (int)(total / (1024 * 1024)), used_mb = total_mb - (int)(free_b / (1024 * 1024));
    if (max_mb <= 0) return;
    float used_percent = (float)used_mb / (float)max_mb;
    draw_text2("Memory Used / Total", 0, 0);
    glPushMatrix();
    glTranslatef(0, TEXT_HEIGHT2, 0);
    set_color(S.bar_border);
    draw_box(BAR_WIDTH, BAR_HEIGHT);
    set_color(S.bar_background);
    glTranslatef(1, 1, 0);
    draw_box(BAR_WIDTH - 2, BAR_HEIGHT - 2);
    double now = plat_time();
    if (used_percent > S.mem_percent || now - S.mem_change_time > 1.0) {
        S.mem_change_time = now;
        S.mem_percent = used_percent;
    }
    uint32_t c = S.mem_percent < 0.75f ? S.mem_good : S.mem_percent < 0.85f ? S.mem_warn : S.mem_low;
    set_color(S.mem_low);
    glPushMatrix();
    glTranslatef((float)((BAR_WIDTH - 2) * total_mb / max_mb - 2), 0, 0);
    draw_box(2, BAR_HEIGHT - 2);
    glPopMatrix();
    set_color(c);
    draw_box((BAR_WIDTH - 2) * used_mb / max_mb, BAR_HEIGHT - 2);
    char progress[64];
    snprintf(progress, sizeof progress, "%4d MB / %4d MB", used_mb, max_mb);   /* StringUtils.leftPad(.., 4) + " MB" */
    draw_text2(progress, (float)((BAR_WIDTH - 2) / 2 - text_width(progress)), 2);
    glPopMatrix();
}

static void textured_quad(float x0, float y0, float x1, float y1, float v0, float v1) {
    glBegin(GL_QUADS);
    glTexCoord2f(0, v0); glVertex2f(x0, y0);
    glTexCoord2f(0, v1); glVertex2f(x0, y1);
    glTexCoord2f(1, v1); glVertex2f(x1, y1);
    glTexCoord2f(1, v0); glVertex2f(x1, y0);
    glEnd();
}

/* ProgressManager.barIterator's first, penultimate and last bar, copied under the lock (the main thread changes
 * them while the splash thread draws); returns how many */
static int snapshot_bars(SplashBar out[3]) {
    int n = 0;
    plat_gl_thread_lock(S.thread);
    if (S.count > 0) out[n++] = S.bars[0];
    if (S.count > 2) out[n++] = S.bars[S.count - 2];
    if (S.count > 1) out[n++] = S.bars[S.count - 1];
    plat_gl_thread_unlock(S.thread);
    return n;
}

/* the SplashProgress thread's loop body */
static void draw_forge(int w, int h) {
    make_textures();
    glClearColor((float)((S.background >> 16) & 255) / 255.0f, (float)((S.background >> 8) & 255) / 255.0f,
                 (float)(S.background & 255) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(320 - w / 2, 320 + w / 2, 240 + h / 2, 240 - h / 2, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    /* the Mojang logo, tinted with the background colour */
    if (S.logo_tex) {
        set_color(S.background);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, S.logo_tex);
        textured_quad(320 - 256, 240 - 256, 320 + 256, 240 + 256, 0, 1);
        glDisable(GL_TEXTURE_2D);
    }
    if (S.show_memory) {
        glPushMatrix();
        glTranslatef(320 - (float)BAR_WIDTH / 2, 20, 0);
        draw_memory_bar();
        glPopMatrix();
    }
    SplashBar bars[3];
    int n = snapshot_bars(bars);
    if (n) {
        glPushMatrix();
        glTranslatef(320 - (float)BAR_WIDTH / 2, 310, 0);
        draw_bar(&bars[0]);
        for (int i = 1; i < n; i++) { glTranslatef(0, BAR_OFFSET, 0); draw_bar(&bars[i]); }
        glPopMatrix();
    }
    /* the anvil: FML advances "angle" once a frame at 100 frames a second, a frame of the animation per 5 */
    if (S.anvil_tex) {
        int angle = (int)((plat_time() - S.t0) * 100.0);
        float fw = (float)S.anvil_w / 2, fh = (float)S.anvil_w / 2;   /* one square frame */
        glColor4f(1, 1, 1, 1);
        glPushMatrix();
        if (S.rotate) {
            float sh = fw > fh ? fw : fh;
            glTranslatef(320 + w / 2 - sh - S.logo_offset, 240 + h / 2 - sh - S.logo_offset, 0);
            glRotatef((float)angle, 0, 0, 1);
        } else {
            glTranslatef(320 + w / 2 - fw - S.logo_offset, 240 + h / 2 - fh - S.logo_offset, 0);
        }
        int f = (angle / 5) % S.anvil_frames;
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, S.anvil_tex);
        textured_quad(-fw, -fh, fw, fh, (float)f / S.anvil_frames, (float)(f + 1) / S.anvil_frames);
        glDisable(GL_TEXTURE_2D);
        glPopMatrix();
    }
}

/* Minecraft.drawSplashScreen: white, and the logo's 256x256 in GUI units in the middle */
static void draw_vanilla(int w, int h) {
    int scale = 1, limit = g_options.gui_scale ? g_options.gui_scale : 1000;
    while (scale < limit && w / (scale + 1) >= 320 && h / (scale + 1) >= 240) scale++;
    int sw = (w + scale - 1) / scale, sh = (h + scale - 1) / scale;
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, sw, sh, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor4f(1, 1, 1, 1);
    glEnable(GL_TEXTURE_2D);
    tex_bind("textures/gui/title/mojang.png");
    int x = (sw - 256) / 2, y = (sh - 256) / 2;
    textured_quad((float)x, (float)y, (float)(x + 256), (float)(y + 256), 0, 1);
    glDisable(GL_TEXTURE_2D);
}

static void save_shot(int w, int h) {
    char path[1200];
    uint8_t *px = xmalloc((size_t)w * h * 4), *flip = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    snprintf(path, sizeof path, "%s/splash-%04d.png", S.shots, S.shot_no++);
    png_write(path, flip, w, h);
    free(px);
    free(flip);
}

/* a frame on the main thread, in the game's own context: everything it changes is put back */
static void redraw(void) {
    GLint fbo = 0, program = 0, active = GL_TEXTURE0, bound = 0, matrix_mode = GL_MODELVIEW;
    double t0 = plat_time();
    gl_debug_check("loading");                           /* SC_GLDEBUG: what the drain below would hide */
    while (glGetError() != GL_NO_ERROR) {}
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    while (glGetError() != GL_NO_ERROR) {}               /* a GL 1.x driver knows neither: both stay 0 */
    if (fbo || program) return;                          /* a mod is drawing somewhere: leave it alone */
    S.drawing = 1;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    while (glGetError() != GL_NO_ERROR) {}
    glGetIntegerv(GL_MATRIX_MODE, &matrix_mode);
    GLfloat proj[16], model[16], tex[16];
    glGetFloatv(GL_PROJECTION_MATRIX, proj);
    glGetFloatv(GL_MODELVIEW_MATRIX, model);
    glGetFloatv(GL_TEXTURE_MATRIX, tex);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    void (*active_texture)(GLenum) = (void (*)(GLenum))(uintptr_t)gl_proc_checked(gl_caps()->version >= 13, "glActiveTexture",
                                                                       gl_caps()->multitexture, "glActiveTextureARB");
    if (active != GL_TEXTURE0) {
        if (active_texture) active_texture(GL_TEXTURE0); else active = GL_TEXTURE0;
    }
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    int w = S.g->display_width, h = S.g->display_height;
    glViewport(0, 0, w, h);
    glDisable(GL_LIGHTING);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(1, 1, 1, 1);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    if (S.forge) draw_forge(w, h);
    else draw_vanilla(w, h);
    if (S.shots[0]) save_shot(w, h);
    plat_swap_buffers();
    glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
    if (active != GL_TEXTURE0 && active_texture) active_texture((GLenum)active);
    glPopAttrib();
    glMatrixMode(GL_TEXTURE);
    glLoadMatrixf(tex);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(model);
    glMatrixMode((GLenum)matrix_mode);
    S.last_draw = plat_time();
    S.main_draw_time += S.last_draw - t0;
    S.drawn_w = w;
    S.drawn_h = h;
    S.drawn_gen = assets_generation();
    S.stale = 0;
    S.frames++;
    S.drawing = 0;
    gl_debug_check("a loading screen frame");
}

/* SplashProgress.start's thread: a frame every SPLASH_THREAD_FRAME seconds in a context of its own, until
 * splash_finish. Its GL state is its own, so it is set once and never put back. */
static void splash_thread(PlatGLThread *t, void *arg) {
    (void)arg;
    glDisable(GL_LIGHTING);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.1f);
    double next = plat_time();
    while (!S.stop) {
        int w = 0, h = 0;
        plat_gl_thread_size(t, &w, &h);
        if (w > 0 && h > 0) {
            glViewport(0, 0, w, h);
            draw_forge(w, h);
            double now = plat_time();
            if (S.shots[0] && now - S.last_shot >= 1.0 / SPLASH_SHOTS_PER_SECOND) {
                S.last_shot = now;
                save_shot(w, h);
            }
            plat_gl_thread_swap(t);
            now = plat_time();
            if (S.frames++ && now - S.last_frame > S.longest_gap) S.longest_gap = now - S.last_frame;
            S.last_frame = now;
        }
        /* Display.sync: the next frame's time, without catching up after a slow one (a swap that waited for the
         * display, a frame that waited for the JVM's garbage collector to finish) */
        next += SPLASH_THREAD_FRAME;
        double now = plat_time();
        if (next > now) plat_sleep_ms((int)((next - now) * 1000.0 + 0.5));
        else next = now;
    }
    delete_textures();
    forge_thread_detach();                               /* forge_memory attached this thread to the JVM */
}

/* Display.processMessages: the window's events while the game is busy */
static void drain_events(void) {
    Event ev;
    S.last_events = plat_time();
    while (plat_poll_event(&ev)) {
        if (ev.type == EV_CLOSE) S.closed = 1;
        if (ev.type == EV_RESIZE || ev.type == EV_FOCUS) {
            if (S.on_event) S.on_event(S.g, &ev);
            S.last_draw = 0;                             /* a new size: draw it now */
            S.stale = 1;
        }
    }
}

/* ------------------------------------------------------------------ the interface (gui.h) */

void splash_start(Game *g, int forge, void (*on_event)(Game *g, const Event *ev)) {
    memset(&S, 0, sizeof S);
    S.g = g;
    S.on_event = on_event;
    S.forge = forge && splash_config(g->game_dir);
    S.next_id = 1;
    S.t0 = plat_time();
    const char *shots = getenv("SC_SPLASH_SHOTS");
    if (shots && shots[0]) {
        snprintf(S.shots, sizeof S.shots, "%s", shots);
        dir_create_all(S.shots);
    }
    font_init(0);                     /* SplashFontRenderer: the ASCII font, before the resource packs and language */
    S.active = 1;
    if (S.forge) {
        read_pixels();
        const char *th = getenv("SC_SPLASH_THREAD");
        if (thread_is_client() && !(th && th[0] == '0')) S.thread = plat_gl_thread_start(splash_thread, NULL);
        if (S.thread) return;
    }
    if (thread_is_client()) redraw();
}

/* force: draw even inside the frame interval. A bar with few steps (FML's "Loading", one step per mod) moves at the
 * start of what may be a long stretch inside one mod, and that has to be on the screen through it; a bar with
 * thousands (a model per step) is drawn at the frame rate. With the splash thread drawing, only the window's
 * events are taken here. */
static void pump(int force) {
    if (!S.active || S.drawing || !thread_is_client()) return;
    double now = plat_time();
    if (S.thread) {
        if (force || now - S.last_events >= SPLASH_FRAME) drain_events();
        return;
    }
    if (!S.forge) {
        /* Minecraft.drawSplashScreen draws vanilla's screen once and leaves it there. It is a still picture, and
         * drawing the same picture again costs the loading a buffer swap each time - with vsync on, a display
         * frame, which was a second of the model load (ten redraws from splash_push / splash_pop). So it is drawn
         * again only when what it shows has changed: the window's size or focus (a window uncovered), or a
         * resource pack that replaces the logo. The window's events are taken as often as before. */
        if (!force && now - S.last_events < SPLASH_FRAME) return;
        S.drawing = 1;
        drain_events();
        S.drawing = 0;
        if (S.stale || S.g->display_width != S.drawn_w || S.g->display_height != S.drawn_h ||
            assets_generation() != S.drawn_gen)
            redraw();
        return;
    }
    if (!force && now - S.last_draw < SPLASH_FRAME) return;
    S.drawing = 1;
    drain_events();
    S.drawing = 0;
    redraw();
}

void splash_pump(void) { pump(0); }

int splash_push(const char *title, int steps) {
    if (!S.active || !thread_is_client() || S.count >= SPLASH_BARS) return 0;
    plat_gl_thread_lock(S.thread);
    SplashBar *b = &S.bars[S.count++];
    memset(b, 0, sizeof *b);
    b->id = S.next_id++;
    snprintf(b->title, sizeof b->title, "%s", title ? title : "");
    b->steps = steps < 0 ? 0 : steps;
    int id = b->id;
    plat_gl_thread_unlock(S.thread);
    pump(1);
    return id;
}

void splash_step(int bar, const char *message) {
    if (!S.active || !bar || !thread_is_client()) return;
    int few = -1;
    plat_gl_thread_lock(S.thread);
    for (int i = 0; i < S.count; i++) {
        if (S.bars[i].id != bar) continue;
        if (S.bars[i].step < S.bars[i].steps) S.bars[i].step++;
        snprintf(S.bars[i].message, sizeof S.bars[i].message, "%s", message ? message : "");
        few = S.bars[i].steps <= SPLASH_FEW_STEPS;
        break;
    }
    plat_gl_thread_unlock(S.thread);
    if (few >= 0) pump(few);
}

void splash_pop(int bar) {
    if (!S.active || !bar || !thread_is_client()) return;
    plat_gl_thread_lock(S.thread);
    for (int i = 0; i < S.count; i++) {
        if (S.bars[i].id != bar) continue;
        memmove(&S.bars[i], &S.bars[i + 1], (size_t)(S.count - i - 1) * sizeof S.bars[0]);
        S.count--;
        break;
    }
    plat_gl_thread_unlock(S.thread);
    pump(1);
}

/* forge_set_splash_hooks's: ProgressManager from the Java side */
int splash_progress(int op, int bar, const char *text, int steps) {
    if (op == 0) return splash_push(text, steps);
    if (op == 1) splash_step(bar, text);
    else if (op == 2) splash_pop(bar);
    return 0;
}

int splash_finish(void) {
    if (!S.active) return 0;
    if (thread_is_client()) drain_events();
    if (S.thread) {                   /* SplashProgress.finish: the thread's last frame stays until the menu's first */
        S.stop = 1;
        plat_gl_thread_join(S.thread);
        S.thread = NULL;
    } else if (S.forge) {
        delete_textures();
    }
    if (getenv("SC_TIMELOG")) {
        if (S.forge && !S.main_draw_time)
            log_info("splash: %d frame(s) drawn on the splash thread, %.1f a second, the longest gap %.0f ms", S.frames,
                     S.frames / (plat_time() - S.t0), S.longest_gap * 1e3);
        else log_info("splash: %d frame(s) drawn on the main thread, %.0f ms", S.frames, S.main_draw_time * 1e3);
    }
    S.active = 0;
    free(S.logo_px);
    free(S.font_px);
    free(S.anvil_px);
    S.logo_px = S.font_px = S.anvil_px = NULL;
    glClearColor(0, 0, 0, 1);
    return S.closed;
}
