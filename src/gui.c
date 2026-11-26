/* gui.c - FontRenderer, I18n, Gui helpers, GuiButton/GuiSlider/GuiTextField, GUI item rendering and GuiIngame (HUD). */
#include "maps.h"
#include "entity.h"
#include "render_tile.h"
#include "render_mobs.h"    /* g_rm: the GUI item pass has to neutralise the folded-in lightmap */
#include "gui.h"
#include "mods.h"
#include "textures.h"
#include "assets.h"
#include "model.h"
#include "render.h"
#include "render_gl.h"
#include "render_world.h"
#include "blocks_internal.h"
#include "particles.h"
#include "net.h"
#include "profiler.h"
#include "ultrafps.h"   /* the F3 line in UltraFPS mode */
#include "tile_tick.h"
#include "enchant.h"
#include "gen_biome.h"
#include "entity_internal.h"
#include <ctype.h>
#include "server.h"         /* the integrated server's Local Difficulty */
#include "render_shader.h"  /* sg_supported: isShaderActive */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

extern int g_rm_entities_rendered, g_rm_entities_total;                           /* render_mobs.c */
static uint32_t hsv_to_rgb(float h, float s, float v);         /* MathHelper.hsvToRGB (below) */

/* ------------------------------------------------------------------ UTF-8 */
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

/* ------------------------------------------------------------------ font */
static const uint16_t ASCII_TABLE[256] = {
    0xC0, 0xC1, 0xC2, 0xC8, 0xCA, 0xCB, 0xCD, 0xD3, 0xD4, 0xD5, 0xDA, 0xDF, 0xE3, 0xF5, 0x11F, 0x130,
    0x131, 0x152, 0x153, 0x15E, 0x15F, 0x174, 0x175, 0x17E, 0x207, 0, 0, 0, 0, 0, 0, 0,
    ' ', '!', '"', '#', '$', '%', '&', '\'', '(', ')', '*', '+', ',', '-', '.', '/',
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', ';', '<', '=', '>', '?',
    '@', 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O',
    'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', '[', '\\', ']', '^', '_',
    '`', 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o',
    'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', '{', '|', '}', '~', 0,
    0xC7, 0xFC, 0xE9, 0xE2, 0xE4, 0xE0, 0xE5, 0xE7, 0xEA, 0xEB, 0xE8, 0xEF, 0xEE, 0xEC, 0xC4, 0xC5,
    0xC9, 0xE6, 0xC6, 0xF4, 0xF6, 0xF2, 0xFB, 0xF9, 0xFF, 0xD6, 0xDC, 0xF8, 0xA3, 0xD8, 0xD7, 0x192,
    0xE1, 0xED, 0xF3, 0xFA, 0xF1, 0xD1, 0xAA, 0xBA, 0xBF, 0xAE, 0xAC, 0xBD, 0xBC, 0xA1, 0xAB, 0xBB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x3B1, 0x3B2, 0x393, 0x3C0, 0x3A3, 0x3C3, 0x3BC, 0x3C4, 0x3A6, 0x398, 0x3A9, 0x3B4, 0x221E, 0x2205, 0x2208, 0x2229,
    0x2261, 0xB1, 0x2265, 0x2264, 0x2320, 0x2321, 0xF7, 0x2248, 0xB0, 0x2219, 0xB7, 0x221A, 0x207F, 0xB2, 0x25A0, 0,
};

static int char_width[256];
static uint8_t glyph_width[65536];
static int color_code[32];
static int unicode_flag;
static JRandom font_rand;

static int ascii_index(uint32_t c) {
    if (c == 0) return -1;
    for (int i = 0; i < 256; i++) if (ASCII_TABLE[i] == c) return i;
    return -1;
}

void font_set_random_seed(int64_t seed) { jr_seed(&font_rand, seed); }

void font_init(int force_unicode) {
    unicode_flag = force_unicode;
    jr_seed(&font_rand, 0);
    int w, h;
    uint8_t *px = tex_pixels("textures/font/ascii.png", &w, &h);
    if (px) {
        int ch = h / 16, cw = w / 16;
        float scale = 8.0f / (float)cw;
        for (int i = 0; i < 256; i++) {
            int col = i % 16, row = i / 16;
            int x;
            for (x = cw - 1; x >= 0; x--) {
                int empty = 1;
                for (int y = 0; y < ch && empty; y++)
                    if (px[((row * cw + y) * w + col * cw + x) * 4 + 3]) empty = 0;
                if (!empty) break;
            }
            x++;
            char_width[i] = (int)(0.5 + (double)((float)x * scale)) + 1;
        }
        char_width[32] = 4;
        free(px);
    }
    size_t n;
    uint8_t *g = assets_load("minecraft", "font/glyph_sizes.bin", &n);
    if (g) { memcpy(glyph_width, g, n < 65536 ? n : 65536); free(g); }
    /* FontRenderer's constructor fills colorCode once, with "3D Anaglyph" as it is then: a resource reload (which
     * toggling the option does) reads the glyphs again but keeps these */
    static int colors_made;
    for (int i = 0; i < 32 && !colors_made; i++) {
        int j = (i >> 3 & 1) * 85;
        int r = (i >> 2 & 1) * 170 + j, gg = (i >> 1 & 1) * 170 + j, b = (i & 1) * 170 + j;
        if (i == 6) r += 85;
        if (g_options.anaglyph) {
            int ar = (r * 30 + gg * 59 + b * 11) / 100, ag = (r * 30 + gg * 70) / 100, ab = (r * 30 + b * 70) / 100;
            r = ar; gg = ag; b = ab;
        }
        if (i >= 16) { r /= 4; gg /= 4; b /= 4; }
        color_code[i] = (r & 255) << 16 | (gg & 255) << 8 | (b & 255);
    }
    colors_made = 1;
}

/* The ASCII page as font_init measured it - the code point and the width of each of its 256 glyphs - copied, for a
 * renderer of its own on another thread (the loading screen's, gui_splash.c), which must not read these tables
 * while the main thread's font_init writes them again. */
void font_ascii_page(uint32_t codes[256], int widths[256]) {
    for (int i = 0; i < 256; i++) {
        codes[i] = ASCII_TABLE[i];
        widths[i] = char_width[i];
    }
}

int font_char_width(uint32_t c) {
    if (c == 0xA7) return -1;
    if (c == ' ') return 4;
    int idx = ascii_index(c);
    if (c > 0 && idx != -1 && !unicode_flag) return char_width[idx];
    if (c < 65536 && glyph_width[c]) {
        int gw = glyph_width[c], start = gw >> 4, end = (gw & 15) + 1;
        return (end - start) / 2 + 1;
    }
    return 0;
}

int font_width(const char *s) {
    int w = 0, bold = 0;
    const char *p = s;
    while (*p) {
        uint32_t c = utf8_next(&p);
        int cw = font_char_width(c);
        if (cw < 0 && *p) {
            uint32_t code = utf8_next(&p);
            if (code == 'l' || code == 'L') bold = 1;
            else if (code == 'r' || code == 'R') bold = 0;
            cw = 0;
        }
        w += cw;
        if (bold && cw > 0) w++;
    }
    return w;
}

typedef struct { float x, y; float r, g, b, a; int bold, italic, random, strike, underline; } FontState;

/* One bind and one glBegin per RUN of glyphs, not per glyph.
 *
 * Vanilla's FontRenderer also binds its font texture for every character, but the bind goes through
 * GlStateManager.bindTexture, which drops the call when the name has not changed, and the lookup behind it is a
 * HashMap on a cached ResourceLocation. Here the bind was a linear strcmp walk of the whole texture table
 * followed by a real glBindTexture, and every character was its own glBegin/glEnd pair. On the F3 screen -
 * around four thousand glyphs a frame, counting the shadow pass - that is four thousand binds, eight thousand
 * primitive blocks and a few hundred thousand string comparisons per frame.
 *
 * The geometry submitted is unchanged: the same four vertices, the same texture coordinates, in the same order.
 * The only differences are that the quads of one run share a primitive block (GL_QUADS in place of a four-vertex
 * GL_TRIANGLE_STRIP - the same rectangle, and the GUI runs with GL_CULL_FACE off, so winding cannot matter) and
 * that a redundant bind is skipped. A run ends when the page changes, when an underline or strikethrough rule
 * has to be drawn untextured, or when the string does. */
static const char *font_batch_tex;     /* the page currently bound inside a run, NULL when no run is open */
static float font_rgba[4];             /* the colour the glyphs take: FontRenderer's red, green, blue, alpha */

/* A run is one render_gl.h batch, so its glyphs reach GL in one glDrawArrays as vanilla's Tessellator would
 * draw them (BufferBuilder per glyph in FontRenderer, but the driver cost here is the per-vertex call, which the
 * batch removes). The run's colour is an array from its first vertex, so a colour code in the middle of a run is
 * a colour change between two of its quads, as glColor between glBegin and glEnd was. */
static void font_color(float r, float g, float b, float a) {
    font_rgba[0] = r; font_rgba[1] = g; font_rgba[2] = b; font_rgba[3] = a;
    rb_color4f(r, g, b, a);   /* inside a run: the next glyph's colour; outside one: glColor4f */
}

/* SC_FONTBATCH=0 restores the old one-bind-one-primitive-block-per-glyph submission, for an A/B measurement. */
static int font_batching(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SC_FONTBATCH"); on = e ? atoi(e) != 0 : 1; }
    return on;
}

static void font_batch_end(void) {
    if (!font_batch_tex) return;
    rb_end();
    font_batch_tex = NULL;
}

/* font_keep_run(1): the strings drawn from here on leave their run open, for the next string's glyphs to join
 * while they are on the same page; font_keep_run(0) before the last of them, whose end closes it. For a shadowed
 * string's two passes, and for strings a caller draws one after the other with nothing between them but
 * font_draw's own glEnable(GL_ALPHA_TEST), which the first string has already made. The glyphs, their order and
 * their colours (a per-vertex array) are the same, in one glDrawArrays instead of two - and on the driver of the
 * manual's measurements (ch. 16, "The HUD, the frame's edges and the animated sprites") a draw costs the drawing
 * thread some microseconds even when nothing changed before it. Only with render_gl.h's batches (with glBegin open,
 * a GL call between the strings would be an error). "fontjoin" (SC_GLOFF=fontjoin) closes every run with its
 * string. */
static int font_keep, font_join_on = -1;
void font_keep_run(int on) {
    if (font_join_on < 0) glx_register("fontjoin", &font_join_on);
    font_keep = on && font_join_on && rb_enabled();
}

static void font_batch_use(const char *path) {
    if (font_batch_tex == path && font_batching()) return;   /* page literals are unique pointers: font_page_path */
    font_batch_end();
    tex_bind(path);
    font_batch_tex = path;
    rb_begin(GL_QUADS);
    rb_color4f(font_rgba[0], font_rgba[1], font_rgba[2], font_rgba[3]);
}

/* The unicode page paths, formatted once each instead of once per character drawn - vanilla holds the same 256
 * in FontRenderer.UNICODE_PAGE_LOCATIONS. Returning a stable pointer is also what lets font_batch_use compare
 * pages with == rather than strcmp. */
static const char *font_page_path(unsigned page) {
    static char paths[256][40];
    if (!paths[page][0]) snprintf(paths[page], sizeof paths[page], "textures/font/unicode_page_%02x.png", page);
    return paths[page];
}

static float render_default_char(FontState *st, int idx) {
    int u = idx % 16 * 8, v = idx / 16 * 8;
    int k = st->italic ? 1 : 0;
    int l = char_width[idx];
    float f = (float)l - 0.01f;
    font_batch_use("textures/font/ascii.png");
    rb_texcoord2f((float)u / 128.0f, (float)v / 128.0f); rb_vertex3f(st->x + k, st->y, 0);
    rb_texcoord2f((float)u / 128.0f, ((float)v + 7.99f) / 128.0f); rb_vertex3f(st->x - k, st->y + 7.99f, 0);
    rb_texcoord2f(((float)u + f - 1.0f) / 128.0f, ((float)v + 7.99f) / 128.0f); rb_vertex3f(st->x + f - 1.0f - k, st->y + 7.99f, 0);
    rb_texcoord2f(((float)u + f - 1.0f) / 128.0f, (float)v / 128.0f); rb_vertex3f(st->x + f - 1.0f + k, st->y, 0);
    return (float)l;
}

static float render_unicode_char(FontState *st, uint32_t c) {
    if (c >= 65536) return 0.0f;
    int gw = glyph_width[c];
    if (!gw) return 0.0f;
    font_batch_use(font_page_path(c / 256));
    float start = (float)(gw >> 4), end = (float)((gw & 15) + 1);
    float u = (float)(c % 16 * 16) + start, v = (float)((c & 255) / 16 * 16);
    float wd = end - start - 0.02f;
    float k = st->italic ? 1.0f : 0.0f;
    rb_texcoord2f(u / 256.0f, v / 256.0f); rb_vertex3f(st->x + k, st->y, 0);
    rb_texcoord2f(u / 256.0f, (v + 15.98f) / 256.0f); rb_vertex3f(st->x - k, st->y + 7.99f, 0);
    rb_texcoord2f((u + wd) / 256.0f, (v + 15.98f) / 256.0f); rb_vertex3f(st->x + wd / 2.0f - k, st->y + 7.99f, 0);
    rb_texcoord2f((u + wd) / 256.0f, v / 256.0f); rb_vertex3f(st->x + wd / 2.0f + k, st->y, 0);
    return (end - start) / 2.0f + 1.0f;
}

static float render_char(FontState *st, uint32_t c) {
    if (c == ' ') return 4.0f;
    int idx = ascii_index(c);
    if (idx != -1 && !unicode_flag) return render_default_char(st, idx);
    return render_unicode_char(st, c);
}

static void draw_line_quad(float x0, float y0, float x1, float y1) {
    font_batch_end();               /* the rule is drawn untextured, so the glyph run has to close first */
    glDisable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    glVertex2f(x0, y1); glVertex2f(x1, y1); glVertex2f(x1, y0); glVertex2f(x0, y0);
    glEnd();
    glEnable(GL_TEXTURE_2D);
}

/* FontRenderer.bidiFlag: Minecraft sets it from LanguageManager.isCurrentLanguageBidirectional (the language's
 * "bidirectional" in pack.mcmeta: Arabic, Hebrew, Persian); GuiLanguage turns it on for each entry it draws */
static int bidi_flag;
void font_set_bidi(int on) { bidi_flag = on != 0; }
int  font_get_bidi(void) { return bidi_flag; }

/* FontRenderer.bidiReorder into a buffer of the font's own (the GUI draws on the main thread only) */
static const char *font_bidi(const char *s) {
    static char *buf;
    static size_t cap;
    size_t need = strlen(s) * 3 + 16;   /* shaping and mirroring keep every unit within three UTF-8 bytes */
    if (need > cap) { cap = need * 2; buf = xrealloc(buf, cap); }
    font_bidi_reorder(s, buf, cap);
    return buf;
}

static int render_string(const char *s, float x, float y, uint32_t color, int shadow) {
    if (!s) {
        if (!font_keep) font_batch_end();   /* the last of a joined run (font_keep_run) closes it all the same */
        return 0;
    }
    if (bidi_flag) s = font_bidi(s);   /* FontRenderer.renderString: the reordered text is what is drawn */
    if ((color & 0xFC000000u) == 0) color |= 0xFF000000u;
    if (shadow) color = (color & 0xFCFCFC) >> 2 | (color & 0xFF000000u);
    FontState st = {0};
    st.r = (float)(color >> 16 & 255) / 255.0f;
    st.g = (float)(color >> 8 & 255) / 255.0f;
    st.b = (float)(color & 255) / 255.0f;
    st.a = (float)(color >> 24 & 255) / 255.0f;
    font_color(st.r, st.g, st.b, st.a);
    st.x = x; st.y = y;
    const char *p = s;
    while (*p) {
        uint32_t c = utf8_next(&p);
        if (c == 0xA7 && *p) {
            const char *q = p;
            uint32_t code = utf8_next(&q);
            static const char codes[] = "0123456789abcdefklmnor";
            if (code >= 'A' && code <= 'Z') code += 32;
            const char *f = code < 128 ? strchr(codes, (int)code) : NULL;
            int n = f && code ? (int)(f - codes) : -1;
            if (n < 16) {
                st.random = st.bold = st.strike = st.underline = st.italic = 0;
                if (n < 0 || n > 15) n = 15;
                if (shadow) n += 16;
                int cc = color_code[n];
                font_color((float)(cc >> 16) / 255.0f, (float)(cc >> 8 & 255) / 255.0f, (float)(cc & 255) / 255.0f, st.a);
            } else if (n == 16) st.random = 1;
            else if (n == 17) st.bold = 1;
            else if (n == 18) st.strike = 1;
            else if (n == 19) st.underline = 1;
            else if (n == 20) st.italic = 1;
            else if (n == 21) {
                /* GlStateManager.color(red, blue, green, alpha): vanilla's renderString stores green in its "blue"
                 * field and blue in "green", so the swapped call is the colour the string began with */
                st.random = st.bold = st.strike = st.underline = st.italic = 0;
                font_color(st.r, st.g, st.b, st.a);
            }
            p = q;
            continue;
        }
        int idx = ascii_index(c);
        if (st.random && idx != -1) {
            int w0 = font_char_width(c);
            uint32_t c2;
            do { c2 = ASCII_TABLE[jr_next_int_n(&font_rand, 256)]; } while (w0 != font_char_width(c2));
            c = c2;
        }
        float half = unicode_flag ? 0.5f : 1.0f;
        int shift = (c == 0 || idx == -1 || unicode_flag) && shadow;
        if (shift) { st.x -= half; st.y -= half; }
        float adv = render_char(&st, c);
        if (shift) { st.x += half; st.y += half; }
        if (st.bold) {
            st.x += half;
            if (shift) { st.x -= half; st.y -= half; }
            render_char(&st, c);
            st.x -= half;
            if (shift) { st.x += half; st.y += half; }
            adv += 1.0f;
        }
        if (st.strike) draw_line_quad(st.x, st.y + (float)(FONT_HEIGHT / 2) - 1.0f, st.x + adv, st.y + (float)(FONT_HEIGHT / 2));
        if (st.underline) draw_line_quad(st.x - 1.0f, st.y + (float)FONT_HEIGHT - 1.0f, st.x + adv, st.y + (float)FONT_HEIGHT);
        st.x += (float)(int)adv;
    }
    if (!font_keep) font_batch_end();
    return (int)st.x;
}

int font_draw(const char *s, float x, float y, uint32_t color) {
    glEnable(GL_ALPHA_TEST);
    return render_string(s, x, y, color, 0);
}

int font_draw_shadow(const char *s, float x, float y, uint32_t color) {
    glEnable(GL_ALPHA_TEST);
    int keep = font_keep;
    font_keep_run(1);   /* the shadow's run goes on into the string's (font_keep_run) */
    int a = render_string(s, x + 1.0f, y + 1.0f, color, 1);
    font_keep_run(keep);
    int b = render_string(s, x, y, color, 0);
    return a > b ? a : b;
}

void font_draw_centered(const char *s, int cx, int y, uint32_t color) { font_draw_shadow(s, (float)(cx - font_width(s) / 2), (float)y, color); }

/* FontRenderer.drawSplitString: trailing newlines trimmed, wrapped to the width (listFormattedStringToWidth), each
 * line drawn without a shadow - right-aligned within the width when the bidi flag is on (renderStringAligned, which
 * measures the reordered line) */
void font_draw_split(const char *s, int x, int y, int width, uint32_t color) {
    static char trimmed[8192], wrapped[16384];
    snprintf(trimmed, sizeof trimmed, "%s", s);
    size_t l = strlen(trimmed);
    while (l && trimmed[l - 1] == '\n') trimmed[--l] = 0;
    font_wrap(trimmed, width, wrapped, sizeof wrapped);
    for (char *line = wrapped; line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        int lx = x;
        if (bidi_flag) lx = x + width - font_width(font_bidi(line));
        render_string(line, (float)lx, (float)y, color, 0);
        y += FONT_HEIGHT;
        line = nl ? nl + 1 : NULL;
    }
}

/* FontRenderer.trimStringToWidth(text, width, false): the format code after a section sign is copied but costs
 * nothing; stops as soon as the running width reaches the limit. */
void font_trim(const char *s, int width, char *out, int len) {
    int w = 0, code_next = 0, bold = 0, n = 0;
    const char *p = s;
    while (*p && w < width) {
        const char *start = p;
        uint32_t c = utf8_next(&p);
        int cw = font_char_width(c);
        if (code_next) {
            code_next = 0;
            if (c == 'l' || c == 'L') bold = 1;
            else if (c == 'r' || c == 'R') bold = 0;
        } else if (cw < 0) {
            code_next = 1;
        } else {
            w += cw;
            if (bold) w++;
        }
        if (w > width) break;
        int bytes = (int)(p - start);
        if (n + bytes >= len) break;
        memcpy(out + n, start, (size_t)bytes);
        n += bytes;
    }
    out[n] = 0;
}

static int is_format_color(uint32_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_format_special(uint32_t c) { return (c >= 'k' && c <= 'o') || (c >= 'K' && c <= 'O') || c == 'r' || c == 'R'; }

/* FontRenderer.sizeStringToWidth: byte index where a line of at most `width` pixels ends (at the last space when the
 * line has to be broken inside a word, at a newline, or at the end) */
static int size_string_to_width(const char *s, int width) {
    const char *p = s, *space = NULL;
    int w = 0, bold = 0;
    while (*p) {
        const char *c0 = p;
        uint32_t c = utf8_next(&p);
        if (c == 0xA7) {
            if (*p) {
                uint32_t code = utf8_next(&p);
                if (code == 'l' || code == 'L') bold = 1;
                else if (code == 'r' || code == 'R' || is_format_color(code)) bold = 0;
            }
            continue;
        }
        if (c == '\n') return (int)(c0 - s);
        if (c == ' ') space = c0;
        w += font_char_width(c);
        if (bold) w++;
        if (w > width) return (int)((space && space < c0 ? space : c0) - s);
    }
    return (int)(p - s);
}

/* FontRenderer.getFormatFromString over the first n bytes: the last colour plus the style codes after it */
static void format_from_string(const char *s, int n, char *out, int len) {
    int k = 0;
    out[0] = 0;
    for (int i = 0; i + 2 < n; i++) {
        if ((uint8_t)s[i] != 0xC2 || (uint8_t)s[i + 1] != 0xA7) continue;
        uint32_t c = (uint8_t)s[i + 2];
        if (is_format_color(c)) k = 0;
        else if (!is_format_special(c)) continue;
        if (k + 4 < len) { out[k++] = (char)0xC2; out[k++] = (char)0xA7; out[k++] = (char)c; out[k] = 0; }
    }
}

/* FontRenderer.wrapFormattedStringToWidth / listFormattedStringToWidth: lines joined by '\n', each continuation
 * line starting with the colour and styles in effect where the previous one was cut */
int font_wrap(const char *s, int width, char *out, int len) {
    static char cur[8192], next[8192];
    snprintf(cur, sizeof cur, "%s", s);
    int n = 0, lines = 1;
    out[0] = 0;
    for (;;) {
        int L = (int)strlen(cur);
        int i = size_string_to_width(cur, width);
        if (L <= i) {
            if (n + L + 1 < len) { memcpy(out + n, cur, (size_t)L); n += L; }
            break;
        }
        int skip = cur[i] == ' ' || cur[i] == '\n';
        /* first glyph after any leading format codes */
        const char *g0 = cur;
        while ((uint8_t)g0[0] == 0xC2 && (uint8_t)g0[1] == 0xA7 && g0[2]) { g0 += 2; utf8_next(&g0); }
        if (i <= (int)(g0 - cur) && !skip) {   /* a single glyph wider than the line: vanilla would recurse forever */
            const char *q = g0;
            if (*q) utf8_next(&q);
            i = (int)(q - cur);
            if (i >= L) { if (n + L + 1 < len) { memcpy(out + n, cur, (size_t)L); n += L; } break; }
            skip = cur[i] == ' ' || cur[i] == '\n';
        }
        if (n + i + 2 >= len) break;
        memcpy(out + n, cur, (size_t)i);
        n += i;
        out[n++] = '\n';
        lines++;
        char fmt[64];
        format_from_string(cur, i, fmt, sizeof fmt);
        snprintf(next, sizeof next, "%s%s", fmt, cur + i + skip);
        memcpy(cur, next, sizeof cur);
    }
    out[n] = 0;
    return lines;
}

/* ------------------------------------------------------------------ i18n (Locale / LanguageManager) */
static StrMap lang_map;

void (*g_mods_lang_hook)(void);     /* mods.h */
static int g_locale_unicode;

/* Locale.loadLocaleData: "key=value" lines (value up to the end, '=' allowed), '#' comments, and every %d / %.2f
 * style argument rewritten to %s (PATTERN "%(\d+\$)?[\d\.]*[df]" -> "%$1s") */
static void lang_parse_copy(void *ctx, const uint8_t *data, size_t len) {
    (void)len;
    StrMap *map = ctx ? (StrMap *)ctx : &lang_map;
    const char *line = (const char *)data;
    while (line && *line) {
        const char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;   /* IOUtils.readLines: \n, \r\n or \r */
        const char *eq = line[0] != '#' ? memchr(line, '=', (size_t)(end - line)) : NULL;
        if (eq && end > line) {
            char key[256];
            size_t kl = (size_t)(eq - line);
            if (kl >= sizeof key) kl = sizeof key - 1;
            memcpy(key, line, kl);
            key[kl] = 0;
            Buf v = {0};
            for (const char *p = eq + 1; p < end; p++) {
                if (*p == '%') {
                    const char *q = p + 1;
                    const char *dig = q;
                    while (q < end && *q >= '0' && *q <= '9') q++;
                    const char *pos_end = q < end && *q == '$' && q > dig ? q + 1 : dig;   /* (\d+\$)? */
                    q = pos_end;
                    while (q < end && ((*q >= '0' && *q <= '9') || *q == '.')) q++;
                    if (q < end && (*q == 'd' || *q == 'f')) {
                        buf_push(&v, "%", 1);
                        buf_push(&v, dig, (size_t)(pos_end - dig));
                        buf_push(&v, "s", 1);
                        p = q;
                        continue;
                    }
                }
                buf_push(&v, p, 1);
            }
            buf_push(&v, "", 1);
            free(strmap_get(map, key));
            strmap_put(map, key, v.data);
        }
        line = *end == '\r' && end[1] == '\n' ? end + 2 : *end ? end + 1 : end;
    }
}

/* Locale.checkUnicode: more than a tenth of the UTF-16 units in all values are outside Latin-1 */
static void lang_check_unicode(void) {
    long wide = 0, total = 0;
    for (uint32_t i = 0; i < lang_map.cap; i++) {
        if (!lang_map.keys[i]) continue;
        const unsigned char *s = lang_map.vals[i];
        while (*s) {
            uint32_t cp = *s;
            int n = cp < 0x80 ? 1 : (cp >> 5) == 6 ? 2 : (cp >> 4) == 14 ? 3 : (cp >> 3) == 30 ? 4 : 1;
            if (n == 2) cp = (cp & 0x1F) << 6 | (s[1] & 0x3F);
            else if (n == 3) cp = (cp & 0x0F) << 12 | (s[1] & 0x3F) << 6 | (s[2] & 0x3F);
            else if (n == 4) cp = 0x10000;
            for (int k = 1; k < n; k++) if (!s[k]) { n = k; break; }
            int units = cp >= 0x10000 ? 2 : 1;
            total += units;
            if (cp >= 0x100) wide += units;
            s += n;
        }
    }
    g_locale_unicode = (double)((float)wide / (float)total) > 0.1;
}

/* LanguageManager.onResourceManagerReload -> Locale.loadLocaleDataFiles(["en_us", current]): each language file of
 * every resource domain (minecraft, realms, then the packs' own), every copy from the default resources up */
/* net.minecraft.util.text.translation.I18n's fallbackTranslator: a LanguageMap of the default en_us.lang alone, read
 * once (the resource packs never reach it). TextComponentTranslation falls back to it when the current language's
 * string cannot be formatted. */
static StrMap fallback_map;
static int fallback_loaded;

static void fallback_first_copy(void *ctx, const uint8_t *data, size_t len) {
    int *seen = ctx;
    if ((*seen)++ == 0) lang_parse_copy(&fallback_map, data, len);
}

const char *i18n_fallback(const char *key) { return strmap_get(&fallback_map, key); }

void i18n_load(const char *lang) {
    options_translate = i18n;
    if (!fallback_loaded) {
        int seen = 0;
        fallback_loaded = 1;
        assets_load_all("minecraft", "lang/en_us.lang", fallback_first_copy, &seen);
        net_translate_fallback = i18n_fallback;
    }
    for (uint32_t i = 0; i < lang_map.cap; i++) if (lang_map.keys[i]) free(lang_map.vals[i]);
    strmap_free(&lang_map);
    const char *langs[2] = {"en_us", lang};
    for (int li = 0; li < 2; li++) {
        if (li == 1 && !strcmp(lang, "en_us")) break;
        char path[64];
        snprintf(path, sizeof path, "lang/%s.lang", langs[li]);
        const char *domains[34];
        int nd = 0;
        domains[nd++] = "minecraft";
        domains[nd++] = "realms";
        for (int p = 0; p < assets_active_pack_count(); p++) {
            const AssetPack *pk = assets_active_pack_at(p);
            for (int d = 0; d < pk->domain_count && nd < 34; d++) {
                int seen = 0;
                for (int k = 0; k < nd && !seen; k++) seen = !strcmp(domains[k], pk->domains[d]);
                if (!seen) domains[nd++] = pk->domains[d];
            }
        }
        for (int d = 0; d < nd; d++) assets_load_all(domains[d], path, lang_parse_copy, NULL);
    }
    /* the mods' display names, for anything they did not ship a .lang file for. Nothing happens with no mods. */
    if (g_mods_lang_hook) g_mods_lang_hook();
    lang_check_unicode();
}

/* mods.c: one translation, straight into the table. A mod's own assets/lang/<code>.lang has already been merged
 * above by the time this is called, so i18n_has lets the file win over the name given in Lua. */
void i18n_put(const char *key, const char *value) {
    char *old = strmap_get(&lang_map, key);
    strmap_put(&lang_map, key, xstrdup(value));
    free(old);
}
int i18n_has(const char *key) { return strmap_get(&lang_map, key) != NULL; }

int i18n_is_unicode(void) { return g_locale_unicode; }

/* Minecraft.isUnicode: the language is mostly outside Latin-1, or "Force Unicode Font" is on */
int gui_is_unicode(void) { return g_locale_unicode || g_options.force_unicode_font; }

const char *i18n(const char *key) {
    const char *v = strmap_get(&lang_map, key);
    return v ? v : key;
}

const char *i18n_fmt(const char *key, ...) {
    /* per thread: the server thread formats command replies with it while the client formats chat and the GUI */
    static SC_THREAD_LOCAL char bufs[8][512];
    static SC_THREAD_LOCAL int slot;
    char *out = bufs[slot++ & 7];
    const char *fmt = i18n(key);
    const char *args[8] = {0};
    /* Read exactly as many arguments as the translation actually consumes. Reading a fixed eight is undefined
     * behaviour for the callers that pass fewer - it walks off the end of the argument list into whatever is next
     * on the stack - and the values it invents are then used as char pointers. */
    int need = 0, seq = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') continue;
        if (p[1] == '%') { p++; continue; }
        const char *q = p + 1;
        int idx = -1;
        if (*q >= '1' && *q <= '9' && q[1] == '$') { idx = *q - '1'; q += 2; }
        if (*q != 's' && *q != 'd') continue;
        if (idx < 0) idx = seq++;
        if (idx + 1 > need) need = idx + 1;
        p = q;
    }
    if (need > 8) need = 8;
    va_list ap;
    va_start(ap, key);
    for (int i = 0; i < need; i++) args[i] = va_arg(ap, const char *);
    va_end(ap);
    int n = 0, next = 0;
    for (const char *p = fmt; *p && n < 510; p++) {
        if (*p == '%' && p[1] == '%') { out[n++] = '%'; p++; continue; }
        if (*p == '%') {
            int idx = -1;
            const char *q = p + 1;
            if (*q >= '1' && *q <= '9' && q[1] == '$') { idx = *q - '1'; q += 2; }
            if (*q == 's' || *q == 'd') {
                if (idx < 0) idx = next++;
                const char *a = idx < 8 && args[idx] ? args[idx] : "";
                n += snprintf(out + n, 512 - (size_t)n, "%s", a);
                if (n > 510) n = 510;
                p = q;
                continue;
            }
        }
        out[n++] = *p;
    }
    out[n] = 0;
    return out;
}

/* ------------------------------------------------------------------ drawing helpers */
/* EntityRenderer.setupOverlayRendering, its GlStateManager.clear(256) included - which on the test GPU's Windows driver
 * costs 32 microseconds of the calling thread each time (it asks the window manager for the foreground window on
 * every clear). gui_begin_2d_keep_depth is the same set-up without it, for the callers where vanilla makes no clear
 * or where the clear cannot change a pixel (each says why: the HUD, a screen, the toasts). GL path "guiclear"
 * (SC_GLOFF=guiclear clears every time, as before). */
static int g_gui_skip_clear = -1;
static void gui_setup_2d(Game *g, int clear_depth) {
    if (g_gui_skip_clear < 0) glx_register("guiclear", &g_gui_skip_clear);
    if (clear_depth || !g_gui_skip_clear) glx_clear(GL_DEPTH_BUFFER_BIT);   /* render_gl.h: the depth as a quad */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (double)g->display_width / g->scale_factor, (double)g->display_height / g->scale_factor, 0.0, 1000.0, 3000.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -2000.0f);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glColor4f(1, 1, 1, 1);
}
void gui_begin_2d(Game *g) { gui_setup_2d(g, 1); }
void gui_begin_2d_keep_depth(Game *g) { gui_setup_2d(g, 0); }

void gui_draw_rect(int x0, int y0, int x1, int y1, uint32_t c) {
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    glEnable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4ub((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c, (uint8_t)(c >> 24));
    glBegin(GL_QUADS);
    glVertex2i(x0, y1); glVertex2i(x1, y1); glVertex2i(x1, y0); glVertex2i(x0, y0);
    glEnd();
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}

void gui_draw_gradient(int x0, int y0, int x1, int y1, uint32_t top, uint32_t bottom) {
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glShadeModel(GL_SMOOTH);
    glBegin(GL_QUADS);
    glColor4ub((uint8_t)(top >> 16), (uint8_t)(top >> 8), (uint8_t)top, (uint8_t)(top >> 24));
    glVertex2i(x1, y0); glVertex2i(x0, y0);
    glColor4ub((uint8_t)(bottom >> 16), (uint8_t)(bottom >> 8), (uint8_t)bottom, (uint8_t)(bottom >> 24));
    glVertex2i(x0, y1); glVertex2i(x1, y1);
    glEnd();
    glShadeModel(GL_FLAT);
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
}

void gui_draw_tex(int x, int y, int u, int v, int w, int h) {
    const float f = 0.00390625f;
    glBegin(GL_QUADS);
    glTexCoord2f(u * f, (v + h) * f); glVertex2i(x, y + h);
    glTexCoord2f((u + w) * f, (v + h) * f); glVertex2i(x + w, y + h);
    glTexCoord2f((u + w) * f, v * f); glVertex2i(x + w, y);
    glTexCoord2f(u * f, v * f); glVertex2i(x, y);
    glEnd();
}

void gui_draw_tex_scaled(int x, int y, float u, float v, int w, int h, int uw, int vh, float tw, float th) {
    float fu = 1.0f / tw, fv = 1.0f / th;
    glBegin(GL_QUADS);
    glTexCoord2f(u * fu, (v + vh) * fv); glVertex2i(x, y + h);
    glTexCoord2f((u + uw) * fu, (v + vh) * fv); glVertex2i(x + w, y + h);
    glTexCoord2f((u + uw) * fu, v * fv); glVertex2i(x + w, y);
    glTexCoord2f(u * fu, v * fv); glVertex2i(x, y);
    glEnd();
}

void gui_draw_background(Game *g, int tint) {
    glDisable(GL_FOG);
    tex_bind("textures/gui/options_background.png");
    glColor4f(1, 1, 1, 1);
    float w = (float)g->scaled_width, h = (float)g->scaled_height;
    glBegin(GL_QUADS);
    glColor4ub(64, 64, 64, 255);
    glTexCoord2f(0.0f, h / 32.0f + tint); glVertex2f(0, h);
    glTexCoord2f(w / 32.0f, h / 32.0f + tint); glVertex2f(w, h);
    glTexCoord2f(w / 32.0f, (float)tint); glVertex2f(w, 0);
    glTexCoord2f(0.0f, (float)tint); glVertex2f(0, 0);
    glEnd();
    glColor4f(1, 1, 1, 1);
}

void gui_draw_default_background(Game *g) {
    if (g->world) gui_draw_gradient(0, 0, g->scaled_width, g->scaled_height, 0xC0101010u, 0xD0101010u);
    else gui_draw_background(g, 0);
}

/* ------------------------------------------------------------------ items in GUI */
static void apply_display(const BakedModel *m, int slot) {
    if (!m->has_display[slot]) return;
    const float *d = m->display[slot];
    glTranslatef(d[3], d[4], d[5]);
    glRotatef(d[0], 1, 0, 0);
    glRotatef(d[1], 0, 1, 0);
    glRotatef(d[2], 0, 0, 1);
    glScalef(d[6], d[7], d[8]);
}

static void gui_item_lighting(int on) {
    if (!on) { glDisable(GL_LIGHTING); glDisable(GL_LIGHT0); glDisable(GL_LIGHT1); glDisable(GL_COLOR_MATERIAL); return; }
    /* RenderHelper.enableGUIStandardItemLighting */
    glPushMatrix();
    glLoadIdentity();
    glRotatef(-30.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(165.0f, 1.0f, 0.0f, 0.0f);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    float l0[4] = {0.2f, 1.0f, -0.7f, 0.0f}, l1[4] = {-0.2f, 1.0f, 0.7f, 0.0f};
    float n0 = (float)sqrt(0.04 + 1 + 0.49);
    for (int i = 0; i < 3; i++) { l0[i] /= n0; l1[i] /= n0; }
    float dif[4] = {0.6f, 0.6f, 0.6f, 1.0f}, zero[4] = {0, 0, 0, 1}, amb[4] = {0.4f, 0.4f, 0.4f, 1.0f};
    glLightfv(GL_LIGHT0, GL_POSITION, l0);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_SPECULAR, zero);
    glLightfv(GL_LIGHT1, GL_POSITION, l1);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT1, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT1, GL_SPECULAR, zero);
    glShadeModel(GL_FLAT);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glPopMatrix();
}


void gui_draw_item(const ItemStack *st, int x, int y) {
    if (stack_empty(st)) return;
    const BakedModel *m = item_model_for(st, g_game.player ? &g_game.player->e : NULL, g_game.world);
    if (!m) return;
    glPushMatrix();
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    glTranslatef((float)x, (float)y, 100.0f + 50.0f);
    glTranslatef(8.0f, 8.0f, 0.0f);
    glScalef(1.0f, -1.0f, 1.0f);
    glScalef(16.0f, 16.0f, 16.0f);
    glEnable(GL_NORMALIZE);
    gui_item_lighting(m->gui_3d);
    apply_display(m, 0);
    glTranslatef(-0.5f, -0.5f, -0.5f);
    glEnable(GL_DEPTH_TEST);
    if (m->builtin == 1) {
        /* TileEntityItemStackRenderer.renderByItem goes through TileEntityRendererDispatcher's no-lightmap
         * overload, because EntityRenderer.disableLightmap() has turned the lightmap unit off for the whole GUI
         * pass; RenderItem.renderItem then only sets colour white. Here the lightmap is folded into glColor via
         * g_rm.light (rm_color), and nothing on this path resets it - it keeps whatever the last block entity of
         * the world pass left behind, which is black for anything in shadow. Same idiom as gui_entity.c's
         * draw_entity_on_screen and render_player.c. */
        RenderMgr saved = g_rm;
        g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
        g_rm.alpha = 0.0f;
        g_rm.overlay_active = 0;
        render_item_stack_builtin(st, 0);
        g_rm = saved;
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    } else {
        blockrender_item_model(m, st->id, st->damage, 1.0f);
        if (item_has_effect(st)) render_item_glint(m);
    }
    glDisable(GL_DEPTH_TEST);
    gui_item_lighting(0);
    glDisable(GL_NORMALIZE);
    glDisable(GL_BLEND);
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
}

void gui_draw_item_overlay(const ItemStack *st, int x, int y) {
    if (stack_empty(st)) return;
    glDisable(GL_DEPTH_TEST);
    if (st->count != 1) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d", st->count);
        font_draw_shadow(buf, (float)(x + 19 - 2 - font_width(buf)), (float)(y + 6 + 3), 0xFFFFFF);
    }
    /* ItemStack.isItemDamaged: damageable (max damage, not Unbreakable) and damaged */
    const Item *it = item_by_id(st->id);
    int show;
    float health;
    uint32_t mod_rgb;
    /* a mod's item draws its own bar (Item.showDurabilityBar: an electric tool's charge) */
    if (it && it->mod_handle > 0 && g_item_mod_hooks && g_item_mod_hooks->bar && g_item_mod_hooks->bar(st, &show, &health, &mod_rgb)) {
        if (show) {
            int bar = (int)lroundf(health * 13.0f);
            gui_draw_rect(x + 2, y + 13, x + 15, y + 15, 0xFF000000u);
            gui_draw_rect(x + 2, y + 13, x + 2 + bar, y + 14, 0xFF000000u | mod_rgb);
        }
    } else if (it && it->max_damage > 0 && st->damage > 0 && !(st->tag && nbt_int(st->tag, "Unbreakable", 0))) {
        float dmg = (float)st->damage, max = (float)it->max_damage;
        float health = fmaxf(0.0f, (max - dmg) / max);
        int bar = (int)lroundf(13.0f - dmg * 13.0f / max);
        uint32_t rgb = hsv_to_rgb(health / 3.0f, 1.0f, 1.0f);
        gui_draw_rect(x + 2, y + 13, x + 15, y + 15, 0xFF000000u);
        gui_draw_rect(x + 2, y + 13, x + 2 + bar, y + 14, 0xFF000000u | rgb);
    }
    /* CooldownTracker.getCooldown: white translucent curtain from the bottom (ender pearl, chorus fruit, shield) */
    if (g_game.player) {
        float f = player_cooldown_fraction(&g_game.player->e, st->id, g_game.partial);
        if (f > 0.0f) {
            int top = y + (int)floorf(16.0f * (1.0f - f));
            gui_draw_rect(x, top, x + 16, top + (int)ceilf(16.0f * f), 0x7FFFFFFFu);
        }
    }
}

/* ItemStack.getDisplayName: display.Name, else Item.getItemStackDisplayName (item.c: potion / banner / skull /
 * spawn egg / written book overrides included) */
char *gui_item_display_name(const ItemStack *st, char *out, int len) {
    Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
    const char *custom = disp ? nbt_string(disp, "Name", NULL) : NULL;
    if (custom) { snprintf(out, (size_t)len, "%s", custom); return out; }
    /* [entities] display.LocName (ItemStack.setTranslatableName, e.g. filled_map.monument on explorer maps) */
    const char *loc = disp ? nbt_string(disp, "LocName", NULL) : NULL;
    if (loc) { snprintf(out, (size_t)len, "%s", i18n(loc)); return out; }
    return item_display_name(st, out, len);
}

void gui_draw_tooltip(Game *g, const char *const *lines, int count, int x, int y) {
    if (count <= 0) return;
    int w = 0;
    for (int i = 0; i < count; i++) { int lw = font_width(lines[i]); if (lw > w) w = lw; }
    int tx = x + 12, ty = y - 12, h = 8;
    if (count > 1) h += 2 + (count - 1) * 10;
    if (tx + w > g->scaled_width) tx -= 28 + w;
    if (ty + h + 6 > g->scaled_height) ty = g->scaled_height - h - 6;
    uint32_t bg = 0xF0100010u, b0 = 0x505000FFu, b1 = (b0 & 0xFEFEFE) >> 1 | (b0 & 0xFF000000u);
    gui_draw_gradient(tx - 3, ty - 4, tx + w + 3, ty - 3, bg, bg);
    gui_draw_gradient(tx - 3, ty + h + 3, tx + w + 3, ty + h + 4, bg, bg);
    gui_draw_gradient(tx - 3, ty - 3, tx + w + 3, ty + h + 3, bg, bg);
    gui_draw_gradient(tx - 4, ty - 3, tx - 3, ty + h + 3, bg, bg);
    gui_draw_gradient(tx + w + 3, ty - 3, tx + w + 4, ty + h + 3, bg, bg);
    gui_draw_gradient(tx - 3, ty - 3 + 1, tx - 3 + 1, ty + h + 3 - 1, b0, b1);
    gui_draw_gradient(tx + w + 2, ty - 3 + 1, tx + w + 3, ty + h + 3 - 1, b0, b1);
    gui_draw_gradient(tx - 3, ty - 3, tx + w + 3, ty - 3 + 1, b0, b0);
    gui_draw_gradient(tx - 3, ty + h + 2, tx + w + 3, ty + h + 3, b1, b1);
    for (int i = 0; i < count; i++) {
        font_draw_shadow(lines[i], (float)tx, (float)ty, 0xFFFFFFFF);
        if (i == 0) ty += 2;
        ty += 10;
    }
}

/* DecimalFormat("#.##") */
static void fmt_decimal(double d, char *out, size_t n) {
    snprintf(out, n, "%.2f", d);
    char *dot = strchr(out, '.');
    if (!dot) return;
    char *e = out + strlen(out) - 1;
    while (e > dot && *e == '0') *e-- = 0;
    if (e == dot) *e = 0;
}

#define TIP_MAX 40
typedef struct { char text[TIP_MAX][256]; int n; } TipLines;
static void tip_add(TipLines *t, const char *fmt, ...) {
    if (t->n >= TIP_MAX) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->text[t->n++], sizeof t->text[0], fmt, ap);
    va_end(ap);
}

/* ItemStack.getTooltip */
/* Block.getLocalizedName incl. the overrides of BlockStone / BlockPrismarine / BlockSapling (default variant),
 * BlockBanner, BlockBrewingStand, BlockDoor, BlockFlowerPot, BlockRedstoneComparator / Repeater and BlockSkull */
static const char *block_localized_name(const Block *b) {
    static char key[160];
    const char *n = b->name;
    size_t l = strlen(n);
    if (!strcmp(n, "stone")) return i18n("tile.stone.stone.name");
    if (!strcmp(n, "prismarine")) return i18n("tile.prismarine.rough.name");
    if (!strcmp(n, "sapling")) return i18n("tile.sapling.oak.name");
    if (!strcmp(n, "standing_banner") || !strcmp(n, "wall_banner")) return i18n("item.banner.white.name");
    if (!strcmp(n, "brewing_stand")) return i18n("item.brewingStand.name");
    if (!strcmp(n, "flower_pot")) return i18n("item.flowerPot.name");
    if (strstr(n, "comparator")) return i18n("item.comparator.name");
    if (strstr(n, "repeater")) return i18n("item.diode.name");
    if (!strcmp(n, "skull")) return i18n("tile.skull.skeleton.name");
    if (l > 5 && !strcmp(n + l - 5, "_door")) { snprintf(key, sizeof key, "item.%s.name", b->translation_key); return i18n(key); }
    snprintf(key, sizeof key, "tile.%s.name", b->translation_key);
    return i18n(key);
}

/* ItemStack.getTooltip + GuiScreen.getItemToolTip (rarity colour on the first line, grey on the rest) */
static void tip_block_list(TipLines *t, const ItemStack *st, const char *key, const char *title_key) {
    Nbt *list = nbt_get(st->tag, key);
    if (!list || list->type != TAG_LIST || list->count == 0) return;
    tip_add(t, "%s", "");
    tip_add(t, "\xC2\xA7" "7%s", i18n(title_key));
    for (int i = 0; i < list->count; i++) {
        const char *name = list->children[i]->str;
        const Block *b = name ? block_by_name(name) : NULL;
        if (b) {
            tip_add(t, "\xC2\xA7" "8%s", block_localized_name(b));
        } else {
            tip_add(t, "\xC2\xA7" "8missingno");
        }
    }
}

int gui_item_tooltip_lines(const ItemStack *st, char out[][256], int max) {
    TipLines t;
    t.n = 0;
    char name[256];
    Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
    int custom_name = disp && nbt_get(disp, "Name");
    if (custom_name) gui_item_display_name(st, name, sizeof name);
    else item_display_name(st, name, sizeof name);
    const Item *it = item_by_id(st->id);
    int hide = st->tag ? (int)nbt_int(st->tag, "HideFlags", 0) : 0;
    char first[256];
    snprintf(first, sizeof first, "%s%s", custom_name ? "\xC2\xA7" "o" : "", name);
    if (g_options.advanced_tooltips && it) {
        if (it->has_subtypes) tip_add(&t, "%s\xC2\xA7r (#%04d/%d)", first, st->id, st->damage);
        else tip_add(&t, "%s\xC2\xA7r (#%04d)", first, st->id);
    } else if (!custom_name && st->id == 358) {
        tip_add(&t, "%s\xC2\xA7r #%d", first, st->damage);
    } else {
        tip_add(&t, "%s\xC2\xA7r", first);
    }
    char buf[256];
    if ((hide & 0x20) == 0) {
        /* Item.addInformation: maps / written books, enchanted books, then the item agent's list (potions, tipped
         * arrows, records, fireworks, firework stars, banners, shields) */
        char extra[8][128];
        int ne = maps_item_tooltip(st, g_options.advanced_tooltips, extra, 8);
        for (int i = 0; i < ne; i++) tip_add(&t, "%s", extra[i]);
        if (st->tag && st->id == 403) {
            Nbt *stored = nbt_get(st->tag, "StoredEnchantments");
            for (int i = 0; stored && i < stored->count; i++) {
                Nbt *e = stored->children[i];
                ench_translated_name((int)nbt_int(e, "id", 0), (int)nbt_int(e, "lvl", 0), buf, sizeof buf);
                if (buf[0]) tip_add(&t, "%s", buf);
            }
        }
        ne = item_add_information(st, g_options.advanced_tooltips, extra, 8);
        for (int i = 0; i < ne; i++) tip_add(&t, "%s", extra[i]);
    }
    if (st->tag) {
        Nbt *ench = nbt_get(st->tag, "ench");
        if ((hide & 1) == 0)
            for (int i = 0; ench && i < ench->count; i++) {
                Nbt *e = ench->children[i];
                ench_translated_name((int)nbt_int(e, "id", 0), (int)nbt_int(e, "lvl", 0), buf, sizeof buf);
                if (buf[0]) tip_add(&t, "%s", buf);
            }
        if (disp) {
            Nbt *color = nbt_get(disp, "color");
            if (color && color->type == TAG_INT) {
                if (g_options.advanced_tooltips) {
                    char hex[16];
                    snprintf(hex, sizeof hex, "#%06X", (unsigned)(color->v.i & 0xFFFFFF));
                    tip_add(&t, "%s", i18n_fmt("item.color", hex));
                } else {
                    tip_add(&t, "\xC2\xA7" "o%s", i18n("item.dyed"));
                }
            }
            Nbt *lore = nbt_get(disp, "Lore");
            for (int i = 0; lore && lore->type == TAG_LIST && i < lore->count; i++)
                if (lore->children[i]->str) tip_add(&t, "\xC2\xA7" "5\xC2\xA7" "o%s", lore->children[i]->str);
        }
    }
    /* [items] ItemStack.getTooltip's attribute part: for each EntityEquipmentSlot (MAINHAND, OFFHAND, FEET, LEGS, CHEST,
     * HEAD) the stack's getAttributeModifiers (the AttributeModifiers NBT list, else the item's own modifiers) in
     * HashMultimap order. With a player (getTooltip(playerIn, ...): Minecraft.player), only the item's own
     * ATTACK_DAMAGE_MODIFIER / ATTACK_SPEED_MODIFIER objects (compared by reference, so not an NBT modifier with the
     * same UUID) get the player's base value - and for damage EnchantmentHelper.getModifierForCreature(UNDEFINED) - and
     * an "equals" line; the rest are blue "plus" or red "take" lines, and a zero amount shows nothing. Operations 1
     * and 2 are shown times 100. */
    if (it && (hide & 2) == 0) {
        for (int slot = 0; slot < 6; slot++) {
            ItemAttrMod mods[16];
            int nm = stack_attribute_modifiers(st, slot, mods, 16);
            if (nm <= 0) continue;
            char key[96];
            snprintf(key, sizeof key, "item.modifiers.%s", equipment_slot_name(slot));
            tip_add(&t, "%s", "");
            tip_add(&t, "%s", i18n(key));
            for (int i = 0; i < nm; i++) {
                const ItemAttrMod *m = &mods[i];
                double d = m->amount;
                int base = 0;
                if (g_game.player && m->is_default && !strcmp(m->attr, "generic.attackDamage")) {
                    d += entity_attribute_base(&g_game.player->e, ATTR_ATTACK_DAMAGE);
                    d += (double)ench_modifier_for_creature(st, 0);   /* EnumCreatureAttribute.UNDEFINED */
                    base = 1;
                } else if (g_game.player && m->is_default && !strcmp(m->attr, "generic.attackSpeed")) {
                    d += entity_attribute_base(&g_game.player->e, ATTR_ATTACK_SPEED);
                    base = 1;
                }
                double shown = m->op == 1 || m->op == 2 ? d * 100.0 : d;
                char num[32], fmt[48], an[96];
                snprintf(an, sizeof an, "attribute.name.%s", m->attr);
                const char *name = i18n(an);
                if (base) {
                    fmt_decimal(shown, num, sizeof num);
                    snprintf(fmt, sizeof fmt, "attribute.modifier.equals.%d", m->op);
                    tip_add(&t, " %s", i18n_fmt(fmt, num, name));
                } else if (d > 0.0) {
                    fmt_decimal(shown, num, sizeof num);
                    snprintf(fmt, sizeof fmt, "attribute.modifier.plus.%d", m->op);
                    tip_add(&t, "§" "9 %s", i18n_fmt(fmt, num, name));
                } else if (d < 0.0) {
                    fmt_decimal(-shown, num, sizeof num);
                    snprintf(fmt, sizeof fmt, "attribute.modifier.take.%d", m->op);
                    tip_add(&t, "§" "c %s", i18n_fmt(fmt, num, name));
                }
            }
        }
    }
    if (st->tag && nbt_int(st->tag, "Unbreakable", 0) && (hide & 4) == 0) tip_add(&t, "\xC2\xA7" "9%s", i18n("item.unbreakable"));
    if (st->tag && (hide & 8) == 0) tip_block_list(&t, st, "CanDestroy", "item.canBreak");
    if (st->tag && (hide & 16) == 0) tip_block_list(&t, st, "CanPlaceOn", "item.canPlace");
    if (g_options.advanced_tooltips && it) {
        if (it->max_damage > 0 && st->damage > 0) {
            char a[16], b[16];
            snprintf(a, sizeof a, "%d", it->max_damage - st->damage);
            snprintf(b, sizeof b, "%d", it->max_damage);
            tip_add(&t, "%s", i18n_fmt("item.durability", a, b));
        }
        /* Item.REGISTRY.getNameForObject: a mod item's name has its own namespace [luaent] */
        tip_add(&t, strchr(it->name, ':') ? "\xC2\xA7" "8%s" : "\xC2\xA7" "8minecraft:%s", it->name);
        /* getTagCompound().getKeySet().size(): the stack's capabilities ("ForgeCaps", kept in the tag) are not in it */
        int keys = st->tag ? st->tag->count - (nbt_get(st->tag, "ForgeCaps") != NULL) : 0;
        if (keys > 0) {
            char c[16];
            snprintf(c, sizeof c, "%d", keys);
            tip_add(&t, "\xC2\xA7" "8%s", i18n_fmt("item.nbt_tags", c));
        }
    }
    /* ItemStack.getTooltip's last step: Forge's ItemTooltipEvent over the lines after the name */
    if (t.n > 0) {
        int rest = t.n - 1;
        mods_event_item_tooltip(st, g_game.player ? &g_game.player->e : NULL, g_options.advanced_tooltips, &t.text[1], &rest, TIP_MAX - 1);
        t.n = rest + 1;
    }
    /* GuiScreen.getItemToolTip */
    int n = 0;
    for (int i = 0; i < t.n && n < max; i++, n++) {
        if (i == 0) snprintf(out[n], 256, "\xC2\xA7%c%s", (char)item_rarity_code(st), t.text[i]);
        else snprintf(out[n], 256, "\xC2\xA7" "7%s", t.text[i]);
    }
    return n;
}

void gui_draw_item_tooltip(Game *g, const ItemStack *st, int x, int y) {
    static char text[TIP_MAX][256];
    const char *lines[TIP_MAX];
    int n = gui_item_tooltip_lines(st, text, TIP_MAX);
    for (int i = 0; i < n; i++) lines[i] = text[i];
    gui_draw_tooltip(g, lines, n, x, y);
}

/* ------------------------------------------------------------------ widgets */
void gui_play_click(void) { sound_play_ui("ui.button.click", 1.0f); }

void button_init(Button *b, int id, int x, int y, int w, int h, const char *label) {
    static unsigned serials;
    memset(b, 0, sizeof *b);
    b->id = id; b->x = x; b->y = y; b->w = w; b->h = h;
    b->enabled = b->visible = 1;
    if (!++serials) serials = 1;   /* [forgegui] (0 stands for a mod's button) */
    b->serial = serials;
    snprintf(b->label, sizeof b->label, "%s", label);
}

void button_draw(Button *b, int mx, int my) {
    if (!b->visible || b->removed) return;
    tex_bind("textures/gui/widgets.png");
    glColor4f(1, 1, 1, 1);
    b->hovered = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
    int state = !b->enabled ? 0 : b->hovered ? 2 : 1;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gui_draw_tex(b->x, b->y, 0, 46 + state * 20, b->w / 2, b->h);
    gui_draw_tex(b->x + b->w / 2, b->y, 200 - b->w / 2, 46 + state * 20, b->w / 2, b->h);
    glDisable(GL_BLEND);
    uint32_t color = !b->enabled ? 0xA0A0A0 : b->hovered ? 0xFFFFA0 : 0xE0E0E0;
    font_draw_centered(b->label, b->x + b->w / 2, b->y + (b->h - 8) / 2, color);
}

int button_hit(const Button *b, int mx, int my) {
    return b->enabled && b->visible && !b->removed && mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
}

void slider_draw(Slider *s, int mx, int my) {
    Button *b = &s->b;
    if (!b->visible || b->removed) return;
    int en = b->enabled;
    b->enabled = 0;   /* slider track uses the disabled button texture */
    int hovered = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
    tex_bind("textures/gui/widgets.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(b->x, b->y, 0, 46, b->w / 2, b->h);
    gui_draw_tex(b->x + b->w / 2, b->y, 200 - b->w / 2, 46, b->w / 2, b->h);
    b->enabled = en;
    int kx = b->x + (int)(s->value * (float)(b->w - 8));
    gui_draw_tex(kx, b->y, 0, 66, 4, 20);
    gui_draw_tex(kx + 4, b->y, 196, 66, 4, 20);
    font_draw_centered(b->label, b->x + b->w / 2, b->y + (b->h - 8) / 2, hovered ? 0xFFFFA0 : 0xE0E0E0);
}

/* ------------------------------------------------------------------ GuiTextField
 * The text is UTF-8; positions (cursor, sel_end, line_scroll) are byte offsets on code point boundaries, while the
 * maximum length counts UTF-16 units like String.length(). */

/* FontRenderer.trimStringToWidth(text, width, true): the byte offset where the longest suffix that fits starts */
static int font_trim_reverse_start(const char *s, int width) {
    int len = (int)strlen(s), w = 0, code_next = 0, bold = 0, start = len;
    int i = len;
    while (i > 0 && w < width) {
        int b = i - 1;
        while (b > 0 && ((unsigned char)s[b] & 0xC0) == 0x80) b--;
        const char *p = s + b;
        uint32_t c = utf8_next(&p);
        int cw = font_char_width(c);
        if (code_next) {
            code_next = 0;
            if (c == 'l' || c == 'L') bold = 1;
            else if (c == 'r' || c == 'R') bold = 0;
        } else if (cw < 0) {
            code_next = 1;
        } else {
            w += cw;
            if (bold) w++;
        }
        if (w > width) break;
        start = b;
        i = b;
    }
    return start;
}

static int u16_units(const char *s, int bytes) {   /* String.length() of the first `bytes` bytes */
    int n = 0;
    for (int i = 0; i < bytes && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xC0) == 0x80) continue;
        n += c >= 0xF0 ? 2 : 1;
    }
    return n;
}
int text_u16_units(const char *s, int bytes) { return u16_units(s, bytes); }

/* snprintf(dst, n, "%s", src) that never ends inside a UTF-8 sequence (a Java String is cut between chars) */
void utf8_copy(char *dst, size_t n, const char *src) {
    if (!n) return;
    size_t len = strlen(src);
    if (len >= n) {
        len = n - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    memmove(dst, src, len);
    dst[len] = 0;
}

static int tf_len(const TextField *t) { return (int)strlen(t->text); }
static int tf_prev(const TextField *t, int i) { if (i > 0) i--; while (i > 0 && ((unsigned char)t->text[i] & 0xC0) == 0x80) i--; return i; }
static int tf_next(const TextField *t, int i) {
    int len = tf_len(t);
    if (i < len) i++;
    while (i < len && ((unsigned char)t->text[i] & 0xC0) == 0x80) i++;
    return i;
}
static int tf_inner_width(const TextField *t) { return t->bordered ? t->w - 8 : t->w; }   /* getWidth */
static int ctrl_down(void) { return plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL); }
static int shift_down(void) { return plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT); }
static int alt_down(void) { return plat_key_down(KEY_LMENU) || plat_key_down(KEY_RMENU); }

void textfield_init(TextField *t, int x, int y, int w, int h, int max_len) {
    memset(t, 0, sizeof *t);
    t->x = x; t->y = y; t->w = w; t->h = h;
    t->max_len = max_len > TEXTFIELD_MAX ? TEXTFIELD_MAX : max_len;
    t->enabled = t->bordered = 1;
}

/* setSelectionPos: clamps, then keeps the selection end inside the visible part (lineScrollOffset) */
static void tf_set_selection_pos(TextField *t, int n) {
    int len = tf_len(t);
    if (n > len) n = len;
    if (n < 0) n = 0;
    t->sel_end = n;
    if (t->line_scroll > len) t->line_scroll = len;
    int wdt = tf_inner_width(t);
    char vis[TEXTFIELD_MAX + 1];
    font_trim(t->text + t->line_scroll, wdt, vis, sizeof vis);
    int end = (int)strlen(vis) + t->line_scroll;
    if (n == t->line_scroll) t->line_scroll -= len - font_trim_reverse_start(t->text, wdt);
    if (n > end) t->line_scroll += n - end;
    else if (n <= t->line_scroll) t->line_scroll -= t->line_scroll - n;
    if (t->line_scroll < 0) t->line_scroll = 0;
    if (t->line_scroll > len) t->line_scroll = len;
    while (t->line_scroll > 0 && ((unsigned char)t->text[t->line_scroll] & 0xC0) == 0x80) t->line_scroll--;
}

static void tf_set_cursor(TextField *t, int n) {   /* setCursorPosition */
    int len = tf_len(t);
    t->cursor = n < 0 ? 0 : n > len ? len : n;
    tf_set_selection_pos(t, t->cursor);
}

static void tf_move_cursor_by(TextField *t, int chars) {   /* moveCursorBy: from the selection end */
    int p = t->sel_end;
    for (; chars < 0; chars++) p = tf_prev(t, p);
    for (; chars > 0; chars--) p = tf_next(t, p);
    tf_set_cursor(t, p);
}

void textfield_set(TextField *t, const char *s) {   /* setText: cut to the maximum length, cursor to the end */
    if (t->validator && !t->validator(s)) return;
    int bytes = 0, units = 0;
    while (s[bytes]) {
        const char *p = s + bytes;
        uint32_t c = utf8_next(&p);
        int u = c >= 0x10000 ? 2 : 1;
        if (units + u > t->max_len || (int)(p - s) > TEXTFIELD_MAX) break;
        units += u;
        bytes = (int)(p - s);
    }
    memcpy(t->text, s, (size_t)bytes);
    t->text[bytes] = 0;
    tf_set_cursor(t, bytes);
}

/* writeText: ChatAllowedCharacters.filterAllowedCharacters, replaces the selection, stops at the maximum length */
static void tf_write(TextField *t, const char *s);
void textfield_write(TextField *t, const char *s) { tf_write(t, s); }   /* GuiTextField.writeText */
static void tf_write(TextField *t, const char *s) {
    char filtered[TEXTFIELD_MAX + 1];
    int fn = 0;
    for (const char *p = s; *p && fn < TEXTFIELD_MAX - 4;) {
        const char *st = p;
        uint32_t c = utf8_next(&p);
        if (c < 32 || c == 127 || c == 0xA7) continue;
        memcpy(filtered + fn, st, (size_t)(p - st));
        fn += (int)(p - st);
    }
    filtered[fn] = 0;
    int lo = t->cursor < t->sel_end ? t->cursor : t->sel_end, hi = t->cursor < t->sel_end ? t->sel_end : t->cursor;
    int len = tf_len(t);
    int room = t->max_len - u16_units(t->text, len) + u16_units(t->text + lo, hi - lo);
    int take = 0, units = 0;
    while (filtered[take]) {
        const char *p = filtered + take;
        uint32_t c = utf8_next(&p);
        int u = c >= 0x10000 ? 2 : 1;
        if (units + u > room || len - (hi - lo) + (int)(p - filtered) > TEXTFIELD_MAX) break;
        units += u;
        take = (int)(p - filtered);
    }
    if (t->validator) {   /* the text this edit would leave, checked first */
        static char next[TEXTFIELD_MAX + 1];
        snprintf(next, sizeof next, "%.*s%.*s%s", lo, t->text, take, filtered, t->text + hi);
        if (!t->validator(next)) return;
    }
    memmove(t->text + lo + take, t->text + hi, (size_t)(len - hi + 1));
    memcpy(t->text + lo, filtered, (size_t)take);
    t->sel_end = lo;   /* moveCursorBy(start - selectionEnd + inserted) from the selection end */
    tf_set_cursor(t, lo + take);
}

static void tf_delete_from_cursor(TextField *t, int chars) {   /* deleteFromCursor */
    if (!t->text[0]) return;
    if (t->sel_end != t->cursor) { tf_write(t, ""); return; }
    int a = t->cursor, b = t->cursor;
    for (int i = 0; i < -chars; i++) a = tf_prev(t, a);
    for (int i = 0; i < chars; i++) b = tf_next(t, b);
    if (t->validator) {
        static char next[TEXTFIELD_MAX + 1];
        snprintf(next, sizeof next, "%.*s%s", a, t->text, t->text + b);
        if (!t->validator(next)) return;
    }
    memmove(t->text + a, t->text + b, strlen(t->text + b) + 1);
    if (chars < 0) tf_set_cursor(t, a);   /* moveCursorBy(n) from the old selection end (= cursor) */
}

/* getNthWordFromPosWS(n, pos, skipWs=true) */
static int tf_nth_word(const TextField *t, int n, int pos) {
    int len = tf_len(t);
    for (int i = 0; i < (n < 0 ? -n : n); i++) {
        if (n < 0) {
            while (pos > 0 && t->text[pos - 1] == ' ') pos--;
            while (pos > 0 && t->text[pos - 1] != ' ') pos--;
        } else {
            const char *sp = strchr(t->text + pos, ' ');
            if (!sp) { pos = len; continue; }
            pos = (int)(sp - t->text);
            while (pos < len && t->text[pos] == ' ') pos++;
        }
    }
    return pos;
}

static void tf_delete_words(TextField *t, int n) {   /* deleteWords */
    if (!t->text[0]) return;
    if (t->sel_end != t->cursor) { tf_write(t, ""); return; }
    int target = tf_nth_word(t, n, t->cursor);
    int a = target < t->cursor ? target : t->cursor, b = target < t->cursor ? t->cursor : target;
    if (t->validator) {
        static char next[TEXTFIELD_MAX + 1];
        snprintf(next, sizeof next, "%.*s%s", a, t->text, t->text + b);
        if (!t->validator(next)) return;
    }
    memmove(t->text + a, t->text + b, strlen(t->text + b) + 1);
    if (target < t->cursor) tf_set_cursor(t, a);
}

static void tf_copy_selection(TextField *t) {   /* GuiScreen.setClipboardString(getSelectedText()) */
    int lo = t->cursor < t->sel_end ? t->cursor : t->sel_end, hi = t->cursor < t->sel_end ? t->sel_end : t->cursor;
    char *sel = xmalloc((size_t)(hi - lo) + 1);
    memcpy(sel, t->text + lo, (size_t)(hi - lo));
    sel[hi - lo] = 0;
    plat_clipboard_set(sel);
    free(sel);
}

void textfield_tick(TextField *t) { t->cursor_counter++; }

/* GuiTextField.drawTextBox, with the selection drawn in OR_REVERSE logic-op blue */
void textfield_draw(TextField *t) {
    if (t->bordered) {
        gui_draw_rect(t->x - 1, t->y - 1, t->x + t->w + 1, t->y + t->h + 1, 0xFFA0A0A0u);
        gui_draw_rect(t->x, t->y, t->x + t->w, t->y + t->h, 0xFF000000u);
    }
    uint32_t color = t->enabled ? 0xE0E0E0 : 0x707070;
    int len = tf_len(t);
    if (t->line_scroll > len) t->line_scroll = len;
    int n2 = t->cursor - t->line_scroll, n3 = t->sel_end - t->line_scroll;
    static char vis[TEXTFIELD_MAX + 1];
    font_trim(t->text + t->line_scroll, tf_inner_width(t), vis, sizeof vis);
    int vlen = (int)strlen(vis);
    int in_view = n2 >= 0 && n2 <= vlen;
    int blink = t->focused && t->cursor_counter / 6 % 2 == 0 && in_view;
    int n4 = t->bordered ? t->x + 4 : t->x, n5 = t->bordered ? t->y + (t->h - 8) / 2 : t->y;
    int n6 = n4;
    if (n3 > vlen) n3 = vlen;
    char part[TEXTFIELD_MAX + 1];
    if (vlen) {
        snprintf(part, sizeof part, "%.*s", in_view ? n2 : vlen, vis);
        n6 = font_draw_shadow(part, (float)n6, (float)n5, color);
    }
    int bar = t->cursor < len || u16_units(t->text, len) >= t->max_len;
    int n7 = n6;
    if (!in_view) n7 = n2 > 0 ? n4 + t->w : n4;
    else if (bar) { n7--; n6--; }
    if (vlen && in_view && n2 < vlen) n6 = font_draw_shadow(vis + n2, (float)n6, (float)n5, color);
    if (blink) {
        if (bar) gui_draw_rect(n7, n5 - 1, n7 + 1, n5 + 1 + FONT_HEIGHT, 0xFFD0D0D0u);
        else font_draw_shadow("_", (float)n7, (float)n5, color);
    }
    if (n3 != n2) {
        snprintf(part, sizeof part, "%.*s", n3 < 0 ? 0 : n3, vis);
        int n8 = n4 + font_width(part);
        int x0 = n7, y0 = n5 - 1, x1 = n8 - 1, y1 = n5 + 1 + FONT_HEIGHT;   /* drawSelectionBox */
        if (x0 < x1) { int k = x0; x0 = x1; x1 = k; }
        if (y0 < y1) { int k = y0; y0 = y1; y1 = k; }
        if (x1 > t->x + t->w) x1 = t->x + t->w;
        if (x0 > t->x + t->w) x0 = t->x + t->w;
        glDisable(GL_TEXTURE_2D);
        glColor4f(0.0f, 0.0f, 1.0f, 1.0f);
        glEnable(GL_COLOR_LOGIC_OP);
        glLogicOp(GL_OR_REVERSE);
        glBegin(GL_QUADS);
        glVertex2i(x0, y1); glVertex2i(x1, y1); glVertex2i(x1, y0); glVertex2i(x0, y0);
        glEnd();
        glDisable(GL_COLOR_LOGIC_OP);
        glEnable(GL_TEXTURE_2D);
        glColor4f(1, 1, 1, 1);
    }
}

/* GuiTextField.textboxKeyTyped: returns 1 when the key was used */
int textfield_key(TextField *t, int key, uint32_t chr) {
    if (!t->focused) return 0;
    int ctrl_only = ctrl_down() && !shift_down() && !alt_down();   /* GuiScreen.isKeyComboCtrl* */
    if (key == KEY_A && ctrl_only) { tf_set_cursor(t, tf_len(t)); tf_set_selection_pos(t, 0); return 1; }
    if (key == KEY_C && ctrl_only) { tf_copy_selection(t); return 1; }
    if (key == KEY_V && ctrl_only) { if (t->enabled) tf_write(t, plat_clipboard_get() ? plat_clipboard_get() : ""); return 1; }
    if (key == KEY_X && ctrl_only) { tf_copy_selection(t); if (t->enabled) tf_write(t, ""); return 1; }
    switch (key) {
    case KEY_LEFT:
        if (shift_down()) tf_set_selection_pos(t, ctrl_down() ? tf_nth_word(t, -1, t->sel_end) : tf_prev(t, t->sel_end));
        else if (ctrl_down()) tf_set_cursor(t, tf_nth_word(t, -1, t->cursor));
        else tf_move_cursor_by(t, -1);
        return 1;
    case KEY_RIGHT:
        if (shift_down()) tf_set_selection_pos(t, ctrl_down() ? tf_nth_word(t, 1, t->sel_end) : tf_next(t, t->sel_end));
        else if (ctrl_down()) tf_set_cursor(t, tf_nth_word(t, 1, t->cursor));
        else tf_move_cursor_by(t, 1);
        return 1;
    case KEY_BACK:
        if (t->enabled) { if (ctrl_down()) tf_delete_words(t, -1); else tf_delete_from_cursor(t, -1); }
        return 1;
    case KEY_DELETE:
        if (t->enabled) { if (ctrl_down()) tf_delete_words(t, 1); else tf_delete_from_cursor(t, 1); }
        return 1;
    case KEY_HOME:
        if (shift_down()) tf_set_selection_pos(t, 0); else tf_set_cursor(t, 0);
        return 1;
    case KEY_END:
        if (shift_down()) tf_set_selection_pos(t, tf_len(t)); else tf_set_cursor(t, tf_len(t));
        return 1;
    default: break;
    }
    if (key == 0 && chr >= 32 && chr != 127 && chr != 0xA7) {   /* ChatAllowedCharacters.isAllowedCharacter */
        if (t->enabled) {
            char enc[5];
            int n;
            if (chr < 0x80) { enc[0] = (char)chr; n = 1; }
            else if (chr < 0x800) { enc[0] = (char)(0xC0 | chr >> 6); enc[1] = (char)(0x80 | (chr & 63)); n = 2; }
            else if (chr < 0x10000) { enc[0] = (char)(0xE0 | chr >> 12); enc[1] = (char)(0x80 | (chr >> 6 & 63)); enc[2] = (char)(0x80 | (chr & 63)); n = 3; }
            else { enc[0] = (char)(0xF0 | chr >> 18); enc[1] = (char)(0x80 | (chr >> 12 & 63)); enc[2] = (char)(0x80 | (chr >> 6 & 63)); enc[3] = (char)(0x80 | (chr & 63)); n = 4; }
            enc[n] = 0;
            tf_write(t, enc);
        }
        return 1;
    }
    return 0;
}

/* GuiTextField.mouseClicked (canLoseFocus); setFocused restarts the blink when the field gains focus */
void textfield_click(TextField *t, int mx, int my, int button) {
    int inside = mx >= t->x && mx < t->x + t->w && my >= t->y && my < t->y + t->h;
    if (inside && !t->focused) t->cursor_counter = 0;
    t->focused = inside;
    if (t->focused && button == 0) {
        int rel = mx - t->x - (t->bordered ? 4 : 0);
        static char vis[TEXTFIELD_MAX + 1], tmp[TEXTFIELD_MAX + 1];
        font_trim(t->text + t->line_scroll, tf_inner_width(t), vis, sizeof vis);
        font_trim(vis, rel, tmp, sizeof tmp);
        tf_set_cursor(t, t->line_scroll + (int)strlen(tmp));
    }
}

/* ------------------------------------------------------------------ potion effects (Potion / PotionEffect) */
/* Potion.setIconIndex(col, row) -> statusIconIndex = col + row * 8; -1 = hasStatusIcon() == false. */
static const signed char POTION_ICON[EFF_COUNT] = {
    [EFF_SPEED] = 0, [EFF_SLOWNESS] = 1, [EFF_HASTE] = 2, [EFF_MINING_FATIGUE] = 3, [EFF_STRENGTH] = 4,
    [EFF_INSTANT_HEALTH] = -1, [EFF_INSTANT_DAMAGE] = -1, [EFF_JUMP_BOOST] = 10, [EFF_NAUSEA] = 11,
    [EFF_REGENERATION] = 7, [EFF_RESISTANCE] = 14, [EFF_FIRE_RESISTANCE] = 15, [EFF_WATER_BREATHING] = 16,
    [EFF_INVISIBILITY] = 8, [EFF_BLINDNESS] = 13, [EFF_NIGHT_VISION] = 12, [EFF_HUNGER] = 9, [EFF_WEAKNESS] = 5,
    [EFF_POISON] = 6, [EFF_WITHER] = 17, [EFF_HEALTH_BOOST] = 23, [EFF_ABSORPTION] = 18, [EFF_SATURATION] = -1,
    [EFF_GLOWING] = 20, [EFF_LEVITATION] = 19, [EFF_LUCK] = 21, [EFF_UNLUCK] = 22,
};
/* Potion.isBeneficial(): set by setBeneficial(), not the inverse of isBadEffect (instant_damage is "beneficial"). */
static const unsigned char POTION_GOOD[EFF_COUNT] = {
    [EFF_SPEED] = 1, [EFF_HASTE] = 1, [EFF_STRENGTH] = 1, [EFF_INSTANT_HEALTH] = 1, [EFF_INSTANT_DAMAGE] = 1,
    [EFF_JUMP_BOOST] = 1, [EFF_REGENERATION] = 1, [EFF_RESISTANCE] = 1, [EFF_FIRE_RESISTANCE] = 1,
    [EFF_WATER_BREATHING] = 1, [EFF_INVISIBILITY] = 1, [EFF_NIGHT_VISION] = 1, [EFF_HEALTH_BOOST] = 1,
    [EFF_ABSORPTION] = 1, [EFF_SATURATION] = 1, [EFF_LUCK] = 1,
};

int gui_potion_icon_index(int potion) {
    if (potion_is_mod(potion)) return g_mod_potion_hooks->icon(potion);
    return potion > 0 && potion < EFF_COUNT ? POTION_ICON[potion] : -1;
}
int gui_potion_beneficial(int potion) {
    if (potion_is_mod(potion)) return g_mod_potion_hooks->beneficial(potion);
    return potion > 0 && potion < EFF_COUNT ? POTION_GOOD[potion] : 0;
}

/* PotionEffect.compareTo (ascending) */
static int effect_cmp(const void *pa, const void *pb) {
    const GuiEffect *a = pa, *b = pb;
    if (a->ambient != b->ambient) return a->ambient - b->ambient;
    if (!((a->duration > 32147 && b->duration > 32147) || (a->ambient && b->ambient))) {
        if (a->duration != b->duration) return a->duration < b->duration ? -1 : 1;
    }
    int ca = potion_liquid_color(a->potion), cb = potion_liquid_color(b->potion);
    return ca < cb ? -1 : ca > cb ? 1 : 0;
}

int gui_player_effects(Game *g, GuiEffect *out, int max) {
    if (!g->player) return 0;
    const Entity *e = &g->player->e;
    int total = entity_effect_count(e), n = 0;
    for (int i = 0; i < total && n < max; i++) {
        PotionSpec ps;
        if (!entity_effect_at(e, i, &ps)) continue;
        out[n].potion = ps.potion;
        out[n].duration = ps.duration;
        out[n].amplifier = ps.amplifier;
        out[n].ambient = ps.ambient;
        out[n].particles = ps.particles;
        n++;
    }
    qsort(out, (size_t)n, sizeof *out, effect_cmp);
    return n;
}

/* Potion.getPotionDurationString: "m:ss" of duration * factor, or "**:**" past 32767 ticks */
const char *gui_potion_duration_string(int ticks, char *out, int len) {
    if (ticks > 32767) { snprintf(out, (size_t)len, "**:**"); return out; }
    int s = ticks / 20;
    snprintf(out, (size_t)len, "%d:%02d", s / 60, s % 60);
    return out;
}

float gui_player_absorption(Game *g) { return g->player ? entity_absorption(&g->player->e) : 0.0f; }

/* ------------------------------------------------------------------ HUD */
static int hud_update_counter, hud_player_health, hud_last_health, hud_health_counter;
static double hud_last_time;
static char highlight_name[256];
static int highlight_ticks;
static ItemStack highlight_stack;
/* GuiIngame title / subtitle (SPacketTitle) */
static char hud_title[256], hud_subtitle[256];
static int hud_titles_timer, hud_title_fade_in = 10, hud_title_display = 70, hud_title_fade_out = 20;
static int hud_overlay_animate;

/* GuiIngame.displayTitle: no text and all three times negative clears both texts and stops the timer; a title
 * (re)starts the timer; a subtitle only replaces the subtitle; otherwise each non-negative time replaces its own,
 * and a title on screen restarts with the new total. (NetHandlerPlayClient: SPacketTitle RESET is
 * displayTitle("", "", -1, -1, -1) - an empty title restarting with the old subtitle - and then the default times;
 * CLEAR from a server reads its times as 0, so it goes down the last branch.) */
void hud_display_title(const char *title, const char *subtitle, int fade_in, int stay, int fade_out) {
    if (!title && !subtitle && fade_in < 0 && stay < 0 && fade_out < 0) {
        hud_title[0] = hud_subtitle[0] = 0;
        hud_titles_timer = 0;
    } else if (title) {
        snprintf(hud_title, sizeof hud_title, "%s", title);
        hud_titles_timer = hud_title_fade_in + hud_title_display + hud_title_fade_out;
    } else if (subtitle) {
        snprintf(hud_subtitle, sizeof hud_subtitle, "%s", subtitle);
    } else {
        if (fade_in >= 0) hud_title_fade_in = fade_in;
        if (stay >= 0) hud_title_display = stay;
        if (fade_out >= 0) hud_title_fade_out = fade_out;
        if (hud_titles_timer > 0) hud_titles_timer = hud_title_fade_in + hud_title_display + hud_title_fade_out;
    }
}

/* GuiIngame.setDefaultTitlesTimes: 10 / 70 / 20 ticks, nothing restarted */
void hud_set_default_title_times(void) {
    hud_title_fade_in = 10;
    hud_title_display = 70;
    hud_title_fade_out = 20;
}

void hud_set_overlay_message(Game *g, const char *msg, int animate_color) {
    snprintf(g->title_overlay, sizeof g->title_overlay, "%s", msg ? msg : "");
    g->title_overlay_time = 60;
    hud_overlay_animate = animate_color;
}

/* MathHelper.hsvToRGB */
static uint32_t hsv_to_rgb(float h, float s, float v) {
    int i = (int)(h * 6.0f) % 6;
    float f = h * 6.0f - (float)(int)(h * 6.0f);
    float p = v * (1.0f - s), q = v * (1.0f - f * s), t = v * (1.0f - (1.0f - f) * s);
    float r, g, b;
    switch (i) {
    case 0: r = v; g = t; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = t; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = t; g = p; b = v; break;
    case 5: r = v; g = p; b = q; break;
    default: r = g = b = 0; break;
    }
    int ri = clampi((int)(r * 255.0f), 0, 255), gi = clampi((int)(g * 255.0f), 0, 255), bi = clampi((int)(b * 255.0f), 0, 255);
    return (uint32_t)(ri << 16 | gi << 8 | bi);
}

/* ItemStack.hasDisplayName: display.Name present */
static int stack_has_display_name(const ItemStack *st) {
    const Nbt *d = st->tag ? nbt_get(st->tag, "display") : NULL;
    return d && nbt_get(d, "Name") != NULL;
}

/* EntityPlayerSP.isRidingHorse(): riding an IJumpingMount that canJump - an AbstractHorse with a saddle (the same
 * test player.c's jump charging makes) */
static int hud_riding_horse(const Player *p) {
    Entity *m = p->e.riding;
    if (!m) return 0;
    static const char *const HORSES[] = {"horse", "donkey", "mule", "skeleton_horse", "zombie_horse", "llama"};
    for (int i = 0; i < 6; i++) if (entity_is_type(m, HORSES[i])) return entity_get_int(m, "horse.saddled", 0) != 0;
    return 0;
}

/* GuiIngame.renderAttackIndicator's spectator test: a block whose tile entity is an IInventory (a chest, a furnace,
 * a dispenser or dropper, a hopper, a brewing stand, a beacon, a shulker box) */
static int hud_block_has_inventory(World *w, int x, int y, int z) {
    static const char *const IDS[] = {"minecraft:chest", "minecraft:furnace", "minecraft:dispenser", "minecraft:dropper",
                                      "minecraft:hopper", "minecraft:brewing_stand", "minecraft:beacon",
                                      "minecraft:shulker_box"};
    Nbt *t = w ? tile_get(w, x, y, z) : NULL;
    const char *id = t ? nbt_string(t, "id", NULL) : NULL;
    if (!id) return 0;
    for (size_t i = 0; i < sizeof IDS / sizeof IDS[0]; i++) if (!strcmp(id, IDS[i])) return 1;
    return 0;
}

/* OpenGlHelper.renderDirections(n): the debug screen's crosshair, the three axes from the camera's point of view -
 * black 4 px lines under red X, green Y and light blue Z lines 2 px wide */
static void render_directions(float n) {
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    glLineWidth(4.0f);
    glBegin(GL_LINES);
    glColor4ub(0, 0, 0, 255);
    glVertex3f(0, 0, 0); glVertex3f(n, 0, 0);
    glVertex3f(0, 0, 0); glVertex3f(0, n, 0);
    glVertex3f(0, 0, 0); glVertex3f(0, 0, n);
    glEnd();
    glLineWidth(2.0f);
    glBegin(GL_LINES);
    glColor4ub(255, 0, 0, 255); glVertex3f(0, 0, 0); glVertex3f(n, 0, 0);
    glColor4ub(0, 255, 0, 255); glVertex3f(0, 0, 0); glVertex3f(0, n, 0);
    glColor4ub(127, 127, 255, 255); glVertex3f(0, 0, 0); glVertex3f(0, 0, n);
    glEnd();
    glLineWidth(1.0f);
    glDepthMask(GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
}
/* EntityPlayerSP.getHorseJumpPower(): the charge accumulated by the jump key in player.c */
static float hud_horse_jump_power(const Player *p) { return player_horse_jump_power(p); }

/* GuiIngame.getUpdateCounter (commands agent: the tab list health blink in net_gui.c) */
int gui_ingame_update_counter(void) { return hud_update_counter; }

void hud_tick(Game *g) {
    hud_update_counter++;
    Player *p = g->player;
    if (!p) return;
    if (g->title_overlay_time > 0) g->title_overlay_time--;
    if (hud_titles_timer > 0 && --hud_titles_timer <= 0) { hud_title[0] = hud_subtitle[0] = 0; }
    /* GuiIngame.updateTick: the name reappears when the held item changes (item, NBT, or metadata of an item that
     * cannot take damage - wearing a tool down does not count) */
    ItemStack *held = player_held(p);
    if (stack_empty(held)) {
        highlight_ticks = 0;
    } else {
        const Item *it = item_by_id(held->id);
        int damageable = it && it->max_damage > 0 && !(held->tag && nbt_int(held->tag, "Unbreakable", 0));
        if (!stack_empty(&highlight_stack) && held->id == highlight_stack.id && stack_tags_equal(held, &highlight_stack) &&
            (damageable || held->damage == highlight_stack.damage)) {
            if (highlight_ticks > 0) highlight_ticks--;
        } else {
            highlight_ticks = 40;
        }
    }
    stack_free(&highlight_stack);
    highlight_stack = stack_copy(held);
    if (!stack_empty(held)) {
        /* renderSelectedItem: a renamed item is shown in italics */
        int off = 0;
        if (stack_has_display_name(held)) { memcpy(highlight_name, "\xC2\xA7" "o", 3); off = 3; }
        gui_item_display_name(held, highlight_name + off, (int)sizeof highlight_name - off);
    }
}

/* [luagui] while the HUD's text goes through RenderGameOverlayEvent.Text (GuiIngameForge.renderHUDText), the debug
 * screen's lines are collected into its lists (GuiOverlayDebugForge.getLeft / getRight) instead of drawn */
static ModHudInfo *debug_collect;

static void hud_text_add(char ***list, int *n, const char *s) {
    *list = xrealloc(*list, sizeof **list * (size_t)(*n + 1));
    (*list)[(*n)++] = xstrdup(s);
}

/* GuiOverlayDebug.renderDebugInfoLeft / Right */
static void debug_column(char lines[][256], int n, int right_side, int sw) {
    if (debug_collect) {
        for (int i = 0; i < n; i++) {
            if (right_side) hud_text_add(&debug_collect->right, &debug_collect->nright, lines[i]);
            else hud_text_add(&debug_collect->left, &debug_collect->nleft, lines[i]);
        }
        return;
    }
    for (int i = 0; i < n; i++) {
        if (!lines[i][0]) continue;
        int wdt = font_width(lines[i]);
        int x = right_side ? sw - 2 - wdt : 2, y = 2 + FONT_HEIGHT * i;
        gui_draw_rect(x - 1, y - 1, x + wdt + 1, y + FONT_HEIGHT - 1, 0x90505050u);
        font_draw(lines[i], (float)x, (float)y, 0xE0E0E0);
    }
}

/* GuiOverlayDebug: reduced when the option is set or when EntityPlayer.hasReducedDebug() (the reducedDebugInfo game
 * rule, sent as entity status 22/23; in multiplayer the Join Game packet flag) */
static int debug_info_reduced(Game *g) {
    if (g_options.reduced_debug_info) return 1;
    if (net_active()) return g_net.reduced_debug;
    return g->world && gamerule_int(g->world, "reducedDebugInfo", 0);
}

/* Minecraft.frameTimer (FrameTimer): the last 240 frame times in nanoseconds, measured from the end of one game
 * loop iteration to the end of the next */
static int64_t ft_frames[240];
static int ft_last_index, ft_counter, ft_index;
static double ft_start = -1.0;   /* Minecraft.startNanoTime */

void gui_frame_timer_mark(void) {
    double now = plat_time();
    if (ft_start >= 0.0) {
        ft_frames[ft_index] = (int64_t)((now - ft_start) * 1e9);   /* FrameTimer.addFrame */
        if (++ft_index == 240) ft_index = 0;
        if (ft_counter < 240) { ft_last_index = 0; ft_counter++; }
        else ft_last_index = (ft_index + 1) % 240;
    }
    ft_start = now;
}

/* Gui.drawHorizontalLine / drawVerticalLine */
static void hline(int x1, int x2, int y, uint32_t c) { if (x2 < x1) { int t = x1; x1 = x2; x2 = t; } gui_draw_rect(x1, y, x2 + 1, y + 1, c); }
static void vline(int x, int y1, int y2, uint32_t c) { if (y2 < y1) { int t = y1; y1 = y2; y2 = t; } gui_draw_rect(x, y1 + 1, x + 1, y2, c); }

/* GuiOverlayDebug.blendColors / getFrameColor */
static uint32_t blend_colors(uint32_t a, uint32_t b, float f) {
    uint32_t out = 0;
    for (int sh = 24; sh >= 0; sh -= 8) {
        int ca = (int)(a >> sh & 255), cb = (int)(b >> sh & 255);
        int v = (int)((float)ca + (float)(cb - ca) * f);
        out |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << sh;
    }
    return out;
}
static uint32_t frame_color(int n, int mid, int max) {
    if (n < mid) return blend_colors(0xFF00FF00u, 0xFFFFFF00u, (float)n / (float)mid);
    return blend_colors(0xFFFFFF00u, 0xFFFF0000u, (float)(n - mid) / (float)(max - mid));
}

/* GuiOverlayDebug.renderLagometer (Alt+F3): one column per frame, 30 px = 1/60 s */
static void render_lagometer(Game *g) {
    int h = g->scaled_height;
    glDisable(GL_DEPTH_TEST);
    gui_draw_rect(0, h - 60, 240, h, 0x90505050u);
    for (int i = ft_last_index, x = 0; i != ft_index; i = (i + 1) % 240, x++) {
        int v = (int)((double)ft_frames[i] / 1.6666666E7 * 30.0);   /* FrameTimer.getLagometerValue(l, 30) */
        vline(x, h, h - v, frame_color(v < 0 ? 0 : v > 60 ? 60 : v, 30, 60));
    }
    gui_draw_rect(1, h - 30 + 1, 14, h - 30 + 10, 0x90505050u);
    font_draw("60", 2, (float)(h - 30 + 2), 0xE0E0E0);
    hline(0, 239, h - 30, 0xFFFFFFFFu);
    gui_draw_rect(1, h - 60 + 1, 14, h - 60 + 10, 0x90505050u);
    font_draw("30", 2, (float)(h - 60 + 2), 0xE0E0E0);
    hline(0, 239, h - 60, 0xFFFFFFFFu);
    hline(0, 239, h - 1, 0xFFFFFFFFu);
    vline(0, h - 60, h, 0xFFFFFFFFu);
    vline(239, h - 60, h, 0xFFFFFFFFu);
    if (g_options.max_fps <= 120) hline(0, 239, h - 60 + g_options.max_fps / 2, 0xFF00FFFFu);
    glEnable(GL_DEPTH_TEST);
}

/* Minecraft.debugProfilerName: the section the pie chart shows; keys 0-9 walk it (updateDebugProfilerName) */
static char debug_profiler_name[160] = "root";
#define PIE_MAX 64

void gui_debug_profiler_select(int n) {
    static ProfResult list[PIE_MAX];
    int count = prof_get_data(debug_profiler_name, list, PIE_MAX);
    if (count == 0) return;
    ProfResult *head = &list[0], *rest = list + 1;
    count--;
    if (n == 0) {
        char *dot = strrchr(debug_profiler_name, '.');
        if (head->name[0] && dot) *dot = 0;
    } else if (--n < count && strcmp(rest[n].name, "unspecified")) {
        size_t len = strlen(debug_profiler_name);
        snprintf(debug_profiler_name + len, sizeof debug_profiler_name - len, "%s%s", len ? "." : "", rest[n].name);
    }
}

/* Minecraft.displayDebugInfo: the Shift+F3 profiler pie, drawn in window pixels (not GUI-scaled) */
static void display_debug_info(Game *g) {
    static ProfResult list[PIE_MAX];
    if (!prof_enabled) return;
    int count = prof_get_data(debug_profiler_name, list, PIE_MAX);
    if (count == 0) return;
    ProfResult *head = &list[0], *rest = list + 1;
    count--;
    glClear(GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, g->display_width, g->display_height, 0.0, 1000.0, 3000.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -2000.0f);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_ALPHA_TEST);
    glLineWidth(1.0f);
    glDisable(GL_TEXTURE_2D);
    float n3 = (float)(g->display_width - 160 - 10), n4 = (float)(g->display_height - 320);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBegin(GL_QUADS);   /* color(200, 0, 0, 0): fully transparent, so the chart has no backdrop */
    glColor4ub(200, 0, 0, 0);
    glVertex2f(n3 - 176.0f, n4 - 96.0f - 16.0f);
    glVertex2f(n3 - 176.0f, n4 + 320.0f);
    glVertex2f(n3 + 176.0f, n4 + 320.0f);
    glVertex2f(n3 + 176.0f, n4 - 96.0f - 16.0f);
    glEnd();
    glDisable(GL_BLEND);
    double d = 0.0;
    for (int i = 0; i < count; i++) {
        ProfResult *r = &rest[i];
        int segs = (int)floor(r->use_percentage / 4.0) + 1;
        int c = prof_result_color(r);
        int cr = c >> 16 & 255, cg = c >> 8 & 255, cb = c & 255;
        glBegin(GL_TRIANGLE_FAN);
        glColor4ub((uint8_t)cr, (uint8_t)cg, (uint8_t)cb, 255);
        glVertex2f(n3, n4);
        for (int k = segs; k >= 0; k--) {
            float a = (float)((d + r->use_percentage * (double)k / (double)segs) * 6.2831854820251465 / 100.0);
            glVertex2f(n3 + sinf(a) * 160.0f, n4 - cosf(a) * 160.0f * 0.5f);
        }
        glEnd();
        glBegin(GL_TRIANGLE_STRIP);   /* the rim, half as bright */
        glColor4ub((uint8_t)(cr >> 1), (uint8_t)(cg >> 1), (uint8_t)(cb >> 1), 255);
        for (int k = segs; k >= 0; k--) {
            float a = (float)((d + r->use_percentage * (double)k / (double)segs) * 6.2831854820251465 / 100.0);
            float x = n3 + sinf(a) * 160.0f, y = n4 - cosf(a) * 160.0f * 0.5f;
            glVertex2f(x, y);
            glVertex2f(x, y + 10.0f);
        }
        glEnd();
        d += r->use_percentage;
    }
    glColor4f(1, 1, 1, 1);
    glEnable(GL_TEXTURE_2D);
    char s[200];
    int ix = (int)n3, iy = (int)n4;
    snprintf(s, sizeof s, "%s%s ", strcmp(head->name, "unspecified") ? "[0] " : "", head->name[0] ? head->name : "ROOT");
    font_draw_shadow(s, (float)(ix - 160), (float)(iy - 80 - 16), 0xFFFFFF);
    snprintf(s, sizeof s, "%.2f%%", head->total_use_percentage);   /* DecimalFormat("##0.00") */
    font_draw_shadow(s, (float)(ix + 160 - font_width(s)), (float)(iy - 80 - 16), 0xFFFFFF);
    for (int i = 0; i < count; i++) {
        ProfResult *r = &rest[i];
        uint32_t c = (uint32_t)prof_result_color(r);
        if (!strcmp(r->name, "unspecified")) snprintf(s, sizeof s, "[?] %s", r->name);
        else snprintf(s, sizeof s, "[%d] %s", i + 1, r->name);
        font_draw_shadow(s, (float)(ix - 160), (float)(iy + 80 + i * 8 + 20), c);
        snprintf(s, sizeof s, "%.2f%%", r->use_percentage);
        font_draw_shadow(s, (float)(ix + 160 - 50 - font_width(s)), (float)(iy + 80 + i * 8 + 20), c);
        snprintf(s, sizeof s, "%.2f%%", r->total_use_percentage);
        font_draw_shadow(s, (float)(ix + 160 - font_width(s)), (float)(iy + 80 + i * 8 + 20), c);
    }
}

/* Minecraft.runGameLoop between the render section and updateDisplay: the profiler records only while the pie is
 * on screen, and starts from a clean map each time it is turned on */
void gui_profiler_frame(Game *g) {
    if (g_options.show_debug_info && g_options.show_debug_profiler_chart && !g_options.hide_gui) {
        if (!prof_enabled) prof_clear();
        prof_enabled = 1;
        display_debug_info(g);
    } else if (!prof_forced()) {   /* SC_PROFDUMP keeps it recording with no pie on screen (profiler.h) */
        prof_enabled = 0;
    } else {
        prof_enabled = 1;
    }
}

static void draw_debug(Game *g) {
    Player *p = g->player;
    World *w = g->world;
    Entity *e = rw_view_entity(p);   /* Minecraft.getRenderViewEntity: the spectated entity's place and facing */
    char lines[32][256];
    int n = 0;
    ChunkStats cs;
    chunks_stats(&cs);
    int reduced = debug_info_reduced(g);
    int bx = floor_i(e->posX), by = floor_i(e->bb.minY), bz = floor_i(e->posZ);
    int ents = world_entity_count(w);
    /* "Minecraft 1.12.2 (" + getVersion() + "/" + ClientBrandRetriever.getClientModName() + ")": the launched version
     * and the brand MC|Brand sends, "vanilla" */
    snprintf(lines[n++], 256, "Minecraft 1.12.2 (%s/%s)", "1.12.2", "vanilla");
    /* UltraFPS (ultrafps.h): SlopCraft's own line, with the two settings that change the picture most */
    if (g_ultrafps)
        snprintf(lines[n++], 256, "%s: scale %d%%, particles %d", ULTRAFPS_LABEL, ultra_render_scale(), g_ultra.particle_limit);
    /* Minecraft.debug: the fps and RenderChunk.renderChunksUpdated, both counted over a second and refreshed once a
     * second by the game loop */
    char tpart[32];
    if (g_options.max_fps >= 260) snprintf(tpart, sizeof tpart, "inf"); else snprintf(tpart, sizeof tpart, "%d", g_options.max_fps);
    snprintf(lines[n++], 256, "%d fps (%d chunk update%s) T: %s%s%s%s%s", g->fps, g->debug_chunk_updates, g->debug_chunk_updates == 1 ? "" : "s",
             tpart, g_options.vsync ? " vsync" : "", g_options.fancy_graphics ? "" : " fast",
             g_options.render_clouds == 0 ? "" : g_options.render_clouds == 1 ? " fast-clouds" : " fancy-clouds",
             g_options.use_vbo ? " vbo" : "");
    /* RenderGlobal.getDebugInfoRenders ("(s) ": Minecraft.renderChunksMany, never turned off; L: the light updates
     * waiting, setLightUpdates.size()) and ChunkRenderDispatcher.getDebugInfo; then
     * getDebugInfoEntities (B: countEntitiesHidden, which 1.12.2 never counts) */
    {
        int pc, pu, ab, threads;
        chunks_dispatch_info(&pc, &pu, &ab, &threads);
        if (threads > 0)
            snprintf(lines[n++], 256, "C: %d/%d (s) D: %d, L: %d, pC: %03d, pU: %1d, aB: %1d", cs.sections_visible,
                     cs.sections_total, g_options.render_distance, chunks_light_pending(), pc, pu, ab);
        else
            snprintf(lines[n++], 256, "C: %d/%d (s) D: %d, L: %d, pC: %03d, single-threaded", cs.sections_visible,
                     cs.sections_total, g_options.render_distance, chunks_light_pending(), pc);
    }
    snprintf(lines[n++], 256, "E: %d/%d, B: 0", g_rm_entities_rendered, g_rm_entities_total);
    snprintf(lines[n++], 256, "P: %d. T: All: %d", particles_count(), ents);
    snprintf(lines[n++], 256, "MultiplayerChunkCache: %d, %d", w->chunk_count, w->chunk_count);
    lines[n++][0] = 0;
    if (reduced) {
        snprintf(lines[n++], 256, "Chunk-relative: %d %d %d", bx & 15, by & 15, bz & 15);
    } else {
        snprintf(lines[n++], 256, "XYZ: %.3f / %.5f / %.3f", e->posX, e->bb.minY, e->posZ);
        snprintf(lines[n++], 256, "Block: %d %d %d", bx, by, bz);
        snprintf(lines[n++], 256, "Chunk: %d %d %d in %d %d %d", bx & 15, by & 15, bz & 15, bx >> 4, by >> 4, bz >> 4);
        static const char *const dirs[4] = {"south (Towards positive Z)", "west (Towards negative X)", "north (Towards negative Z)", "east (Towards positive X)"};
        int hd = floor_i((double)(e->rotationYaw * 4.0f / 360.0f) + 0.5) & 3;
        snprintf(lines[n++], 256, "Facing: %s (%.1f / %.1f)", dirs[hd], wrap_degrees(e->rotationYaw), wrap_degrees(e->rotationPitch));
        /* WorldClient.isChunkLoaded(x, z, allowEmpty = true) is always true, so only the height is "Outside of
         * world"; a column the client has no chunk for is ChunkProviderClient's EmptyChunk, "Waiting for chunk" */
        if (by < 0 || by >= 256) {
            snprintf(lines[n++], 256, "Outside of world...");
        } else if (!world_is_chunk_loaded(w, bx >> 4, bz >> 4)) {
            snprintf(lines[n++], 256, "Waiting for chunk...");
        } else {
            snprintf(lines[n++], 256, "Biome: %s", gen_biome_name(world_get_biome(w, bx, bz)));
            snprintf(lines[n++], 256, "Light: %d (%d sky, %d block)", world_get_light(w, bx, by, bz, 0),
                     world_get_light_for(w, LIGHT_SKY, bx, by, bz), world_get_light_for(w, LIGHT_BLOCK, bx, by, bz));
            /* World.getDifficultyForLocation -> DifficultyInstance: the client world's at the block, or - with the
             * integrated server running and the player in its list - the server's at its EntityPlayerMP */
            float add = difficulty_additional_at(w, bx, by, bz);
            if (server_is_split() && g_sv_owner_difficulty_set) add = g_sv_owner_difficulty;
            float clamped = add < 2.0f ? 0.0f : add > 4.0f ? 1.0f : (add - 2.0f) / 2.0f;
            snprintf(lines[n++], 256, "Local Difficulty: %.2f // %.2f (Day %lld)", add, clamped, (long long)(w->info.world_time / 24000));
        }
        /* EntityRenderer.isShaderActive: "Shader: " + the group's name (a spectated mob's view, or a mod's group) */
        if (sg_supported() && post_shader_name()) snprintf(lines[n++], 256, "Shader: %s", post_shader_name());
        if (g->hit.type == HIT_BLOCK) snprintf(lines[n++], 256, "Looking at: %d %d %d", g->hit.x, g->hit.y, g->hit.z);
    }
    lines[n++][0] = 0;
    snprintf(lines[n++], 256, "Debug: Pie [shift]: %s FPS [alt]: %s", g_options.show_debug_profiler_chart ? "visible" : "hidden",
             g_options.show_lagometer ? "visible" : "hidden");
    snprintf(lines[n++], 256, "For help: press F3 + Q");
    debug_column(lines, n, 0, g->scaled_width);

    /* right column: system information, then the targeted block state */
    char right[40][256];
    int m = 0;
    /* GuiOverlayDebug.getDebugInfoRight: "Java: <java.version> <32|64>bit". With the Forge layer the game runs a JVM,
     * and that one is named exactly so; without it there is no Java runtime to name, and the line names the client
     * and its build instead (SLOPCRAFT_GIT may be passed in CFLAGS as a string). The memory lines are the process's
     * (gui_sysinfo.c): in use and committed against the machine's memory, in vanilla's format. */
    if (g_jvm_java_version[0]) snprintf(right[m++], 256, "Java: %s %dbit", g_jvm_java_version, (int)(sizeof(void *) * 8));
    else snprintf(right[m++], 256, "SlopCraft %s %dbit", SLOPCRAFT_BUILD, (int)(sizeof(void *) * 8));
    {
        uint64_t used, alloc, total;
        sysinfo_memory(&used, &alloc, &total);
        if (total == 0) total = alloc > used ? alloc : used;
        if (total == 0) total = 1;
        snprintf(right[m++], 256, "Mem: % 2d%% %03d/%03dMB", (int)(used * 100 / total), (int)(used / 1024 / 1024),
                 (int)(total / 1024 / 1024));
        snprintf(right[m++], 256, "Allocated: % 2d%% %03dMB", (int)(alloc * 100 / total), (int)(alloc / 1024 / 1024));
    }
    right[m++][0] = 0;
    snprintf(right[m++], 256, "CPU: %s", sysinfo_cpu());   /* OpenGlHelper.getCpu */
    right[m++][0] = 0;
    snprintf(right[m++], 256, "Display: %dx%d (%s)", g->display_width, g->display_height, (const char *)glGetString(GL_VENDOR));
    snprintf(right[m++], 256, "%s", (const char *)glGetString(GL_RENDERER));
    snprintf(right[m++], 256, "%s", (const char *)glGetString(GL_VERSION));
    if (!reduced && g->hit.type == HIT_BLOCK) {
        BState s = world_get_actual_state(w, g->hit.x, g->hit.y, g->hit.z);
        const Block *b = bs_block(s);
        right[m++][0] = 0;
        snprintf(right[m++], 256, strchr(b->name, ':') ? "%s" : "minecraft:%s", b->name);   /* a mod block carries its own namespace */
        for (int i = 0; i < b->prop_count && m < 40; i++) {
            const Property *pr = b->props[i];
            const char *val = pr->values[bs_get(s, pr)];
            const char *color = !strcmp(val, "true") ? "\xC2\xA7" "a" : !strcmp(val, "false") ? "\xC2\xA7" "c" : "";
            snprintf(right[m++], 256, "%s: %s%s", pr->name, color, val);
        }
    }
    debug_column(right, m, 1, g->scaled_width);
    if (g_options.show_lagometer && !debug_collect) render_lagometer(g);   /* (Forge's: FPS_GRAPH, hud_draw) */
}

/* GuiIngameForge.renderHUDText's drawing of the Text event's lists: each line on its grey box, down the left and the
 * right edge, a null (in Lua: anything but a string) skipped without its row */
static void hud_text_draw(const ModHudInfo *t, int sw) {
    int top = 2;
    for (int i = 0; i < t->nleft; i++) {
        if (!t->left[i]) continue;
        int w = font_width(t->left[i]);
        gui_draw_rect(1, top - 1, 2 + w + 1, top + FONT_HEIGHT - 1, 0x90505050u);
        font_draw(t->left[i], 2.0f, (float)top, 0xE0E0E0);
        top += FONT_HEIGHT;
    }
    top = 2;
    for (int i = 0; i < t->nright; i++) {
        if (!t->right[i]) continue;
        int w = font_width(t->right[i]), left = sw - 2 - w;
        gui_draw_rect(left - 1, top - 1, left + w + 1, top + FONT_HEIGHT - 1, 0x90505050u);
        font_draw(t->right[i], (float)left, (float)top, 0xE0E0E0);
        top += FONT_HEIGHT;
    }
}

/* ------------------------------------------------------------------ GuiNewChat
 * chatLines is Game.chat (oldest first, at most 100 messages, kept by game.c). drawnChatLines is kept here, newest
 * first, at most 100: every message is split to the chat width by GuiUtilRenderComponents.splitText when it
 * arrives (setChatLine), and the whole list is rebuilt from chatLines only by refreshChat - when a chat option
 * changes. A message is the formatted text of its components (getFormattedText: each component's style codes, its
 * text and a reset); the components are found again by those resets. */
#define CHAT_DRAWN_MAX 100
#define CHAT_PIECES_MAX 32
typedef struct {
    char text[1024];                 /* getFormattedText of the line's components, as drawn */
    int created_tick, id;
    int npieces;
    struct { int width, src, toff; } pieces[CHAT_PIECES_MAX];   /* each component's width and where it came from,
                                                                  * and (r4) where its text is in text, -1 empty */
    char source[512];                /* the whole message, for its click / hover events (net_gui.c) */
} DrawnChatLine;
static DrawnChatLine g_drawn[CHAT_DRAWN_MAX];
static int g_drawn_count;
static int g_chat_scroll, g_chat_scrolled;   /* GuiNewChat.scrollPos, isScrolled */
static unsigned g_chat_version;               /* r4: bumped whenever the drawn lines, the messages or the scroll change */
int hud_chat_line_count = 10;                /* GuiNewChat.getLineCount of the last frame */

static int chat_is_open(Game *g) {   /* GuiNewChat.getChatOpen: a GuiChat (or GuiSleepMP) is up */
    return g->screen && g->screen->cls->name &&
           (!strcmp(g->screen->cls->name, "GuiChat") || !strcmp(g->screen->cls->name, "GuiSleepMP"));
}
static float chat_scale(void) { return g_options.chat_scale; }
static int chat_width(void) { return (int)floorf(g_options.chat_width * 280.0f + 40.0f); }     /* calculateChatboxWidth */
static int chat_line_count(Game *g) {                                                           /* getLineCount */
    float h = chat_is_open(g) ? g_options.chat_height_focused : g_options.chat_height_unfocused;
    return (int)floorf(h * 160.0f + 20.0f) / 9;
}

/* GuiNewChat.resetScroll / scroll(n) */
void chat_reset_scroll(void) { g_chat_scroll = 0; g_chat_scrolled = 0; g_chat_version++; }
void chat_scroll(int lines) {
    g_chat_version++;
    g_chat_scroll += lines;
    int max = g_drawn_count - chat_line_count(&g_game);
    if (g_chat_scroll > max) g_chat_scroll = max;
    if (g_chat_scroll <= 0) { g_chat_scroll = 0; g_chat_scrolled = 0; }
}

/* TextFormatting.getTextWithoutFormattingCodes: every section sign and the code after it ("(?i)§[0-9A-FK-OR]") */
static void strip_codes(char *s) {
    char *w = s;
    for (char *r = s; *r;) {
        if ((unsigned char)r[0] == 0xC2 && (unsigned char)r[1] == 0xA7 && r[2] && strchr("0123456789abcdefklmnorABCDEFKLMNOR", r[2])) {
            r += 3;
            continue;
        }
        *w++ = *r++;
    }
    *w = 0;
}

/* GuiUtilRenderComponents.removeTextColorsIfConfigured(text, false): the "Colors" chat option off strips them */
static void chat_colours(char *s) { if (!g_options.chat_colors) strip_codes(s); }

typedef struct { char style[64]; char text[512]; int src; } ChatComp;

/* The components of a formatted message: each runs up to a reset ("§r"), its style the codes it starts with. A
 * string with no reset is one component. */
static int chat_components(const char *msg, ChatComp *out, int max) {
    int n = 0;
    const char *p = msg;
    while (*p && n < max) {
        ChatComp *c = &out[n++];
        c->src = (int)(p - msg);
        int sl = 0;
        while ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xA7 && p[2] && p[2] != 'r' && p[2] != 'R' &&
               sl + 3 < (int)sizeof c->style) {
            memcpy(c->style + sl, p, 3);
            sl += 3;
            p += 3;
        }
        c->style[sl] = 0;
        const char *end = strstr(p, "\xC2\xA7r");
        size_t tl = end ? (size_t)(end - p) : strlen(p);
        if (tl >= sizeof c->text) tl = sizeof c->text - 1;
        memcpy(c->text, p, tl);
        c->text[tl] = 0;
        p += end ? (size_t)(end - p) + 3 : strlen(p);
    }
    return n;
}

typedef struct { DrawnChatLine line; int width; } ChatLineBuild;

static void chat_line_append(DrawnChatLine *d, const char *style, const char *text, int width, int src) {
    size_t l = strlen(d->text);
    if (d->npieces < CHAT_PIECES_MAX) {
        d->pieces[d->npieces].width = width;
        d->pieces[d->npieces].src = src;
        d->pieces[d->npieces].toff = text[0] ? (int)l : -1;
        d->npieces++;
    }
    if (!text[0]) return;   /* getFormattedText skips an empty component */
    snprintf(d->text + l, sizeof d->text - l, "%s%s\xC2\xA7r", style, text);
}

/* GuiUtilRenderComponents.splitText(component, width, font, trimSpace false, forceTextColor false): the components
 * fill a line one after another; one that does not fit is cut at the last space inside what fits (the space goes to
 * the next line), moved whole to the next line when it has no space and the line is not empty, or else cut where
 * the width runs out. A newline in a component ends the line there. Returns the lines (oldest first). */
static int chat_split(const char *msg, int max_width, DrawnChatLine *lines, int max_lines, int force_color) {
    static ChatComp comps[160];
    int nc = chat_components(msg, comps, 128), n = 0, w = 0;
    DrawnChatLine *cur = &lines[0];
    memset(cur, 0, sizeof *cur);
    for (int j = 0; j < nc && n < max_lines; j++) {
        ChatComp *c = &comps[j];
        int flag = 0;
        char *nl = strchr(c->text, '\n');
        if (nl && nc < 160) {   /* the rest after the newline becomes the next component */
            memmove(&comps[j + 2], &comps[j + 1], sizeof comps[0] * (size_t)(nc - j - 1));
            nc++;
            comps[j + 1] = *c;
            snprintf(comps[j + 1].text, sizeof comps[j + 1].text, "%s", nl + 1);
            nl[1] = 0;
            flag = 1;
        }
        char s4[600], s5[600], s2[600];
        snprintf(s4, sizeof s4, "%s%s", c->style, c->text);
        if (!force_color) chat_colours(s4);
        snprintf(s5, sizeof s5, "%s", s4);
        size_t l5 = strlen(s5);
        if (l5 && s5[l5 - 1] == '\n') s5[l5 - 1] = 0;
        int i1 = font_width(s5);
        const char *piece = s5;
        if (w + i1 > max_width) {
            font_trim(s4, max_width - w, s2, sizeof s2);
            size_t l2 = strlen(s2), l4 = strlen(s4);
            if (l2 < l4 && s4[l2]) {
                char s3[600];
                snprintf(s3, sizeof s3, "%s", s4 + l2);
                char *sp = strrchr(s2, ' ');
                if (sp) {
                    char head[600];
                    snprintf(head, sizeof head, "%.*s", (int)(sp - s2), s4);
                    if (font_width(head) > 0) {
                        snprintf(s3, sizeof s3, "%s", s4 + (sp - s2));
                        snprintf(s2, sizeof s2, "%s", head);
                    } else sp = NULL;
                }
                if (!sp && w > 0 && !strchr(s4, ' ')) {
                    snprintf(s3, sizeof s3, "%s", s4);
                    s2[0] = 0;
                }
                if (nc < 160) {   /* what did not fit comes next, with the same style */
                    memmove(&comps[j + 2], &comps[j + 1], sizeof comps[0] * (size_t)(nc - j - 1));
                    nc++;
                    snprintf(comps[j + 1].style, sizeof comps[j + 1].style, "%s", c->style);
                    snprintf(comps[j + 1].text, sizeof comps[j + 1].text, "%s", s3);
                    comps[j + 1].src = c->src;
                }
            }
            i1 = font_width(s2);
            piece = s2;
            flag = 1;
            /* nothing of it fits on an empty line (a first glyph wider than the line): vanilla would hand the same
             * text back forever; the first glyph goes on a line of its own instead */
            if (w == 0 && i1 == 0 && j + 1 < nc && comps[j + 1].src == c->src) {
                const char *q = s4;
                while ((unsigned char)q[0] == 0xC2 && (unsigned char)q[1] == 0xA7 && q[2]) q += 3;
                if (*q) utf8_next(&q);
                snprintf(s2, sizeof s2, "%.*s", (int)(q - s4), s4);
                snprintf(comps[j + 1].text, sizeof comps[j + 1].text, "%s", q);
                i1 = font_width(s2);
                chat_line_append(cur, c->style, s2, i1, c->src);
                i1 = -1;
            }
        }
        if (i1 >= 0) {   /* (-1: the glyph went on its line above) */
            if (w + i1 <= max_width) {
                w += i1;
                chat_line_append(cur, c->style, piece, i1, c->src);
            } else {
                flag = 1;
            }
        }
        if (flag) {
            if (++n >= max_lines) return n;
            cur = &lines[n];
            memset(cur, 0, sizeof *cur);
            w = 0;
        }
    }
    return n + 1;
}

/* GuiNewChat.deleteChatLine: every drawn line of that id, and the newest message of it */
static void chat_delete_id(Game *g, int id) {
    int k = 0;
    g_chat_version++;
    for (int i = 0; i < g_drawn_count; i++) if (g_drawn[i].id != id) g_drawn[k++] = g_drawn[i];
    g_drawn_count = k;
    for (int i = g->chat_count - 1; i >= 0; i--) {
        if (g->chat[i].id != id) continue;
        memmove(&g->chat[i], &g->chat[i + 1], sizeof g->chat[0] * (size_t)(g->chat_count - i - 1));
        g->chat_count--;
        break;
    }
}

/* GuiNewChat.setChatLine for the message g->chat[index] (already stored when display_only is 0) */
static void chat_set_line(Game *g, const char *text, int id, int created, int display_only) {
    static DrawnChatLine split[CHAT_DRAWN_MAX];
    g_chat_version++;
    char msg[512];
    snprintf(msg, sizeof msg, "%s", text);   /* the delete below can move chatLines under the caller */
    if (id != 0) chat_delete_id(g, id);
    int width = (int)floorf((float)chat_width() / chat_scale());
    int n = chat_split(msg, width, split, CHAT_DRAWN_MAX, 0);
    int open = chat_is_open(g);
    for (int k = 0; k < n; k++) {
        if (open && g_chat_scroll > 0) {   /* a scrolled view stays where it is */
            g_chat_scrolled = 1;
            chat_scroll(1);
        }
        if (g_drawn_count == CHAT_DRAWN_MAX) g_drawn_count--;   /* the oldest drawn line goes */
        memmove(&g_drawn[1], &g_drawn[0], sizeof g_drawn[0] * (size_t)g_drawn_count);
        g_drawn[0] = split[k];
        g_drawn[0].created_tick = created;
        g_drawn[0].id = id;
        snprintf(g_drawn[0].source, sizeof g_drawn[0].source, "%s", msg);
        g_drawn_count++;
    }
    if (!display_only) {   /* GuiNewChat.chatLines: the message itself, at most 100 */
        if (g->chat_count == 100) {
            memmove(g->chat, g->chat + 1, sizeof(ChatLine) * 99);
            g->chat_count--;
        }
        ChatLine *c = &g->chat[g->chat_count++];
        snprintf(c->text, sizeof c->text, "%s", msg);
        c->created_tick = created;
        c->id = id;
    }
}

/* GuiUtilRenderComponents.splitText(component, width, font, false, forceTextColor)'s first line, formatted - what
 * TileEntitySignRenderer draws of each line */
void gui_split_first_line(const char *formatted, int width, int force_color, char *out, size_t n) {
    static DrawnChatLine lines[4];
    int k = chat_split(formatted, width, lines, 4, force_color);
    snprintf(out, n, "%s", k > 0 ? lines[0].text : "");
}

/* GuiNewChat.printChatMessageWithOptionalDeletion (game_chat / game_chat_id) */
void hud_chat_print(Game *g, const char *text, int id) {
    chat_set_line(g, text, id, (int)g->ticks, 0);
}

/* GuiNewChat.refreshChat: the drawn lines again from the messages, oldest first (a message with an id deletes the
 * newest of its id from chatLines on the way, as vanilla's does) */
void hud_chat_refresh(Game *g) {
    g_drawn_count = 0;
    chat_reset_scroll();
    for (int i = 0; i < g->chat_count; i++) {
        int before = g->chat_count;
        ChatLine c = g->chat[i];
        chat_set_line(g, c.text, c.id, c.created_tick, 1);
        if (g->chat_count < before) i--;   /* this one (or a newer one of its id) left chatLines */
    }
}

/* GuiNewChat.clearChatMessages: the drawn lines and the messages (the sent history is gui_chat.c's) */
void hud_chat_clear(Game *g) {
    g_chat_version++;
    g_drawn_count = 0;
    g->chat_count = 0;
}

/* r4 ---- the lines as a Forge mod reads them: GuiNewChat.drawnChatLines (and chatLines) by reflection, each a
 * ChatLine of an ITextComponent - Quark draws the item an item link in the chat names beside it. A line is given as
 * JSON (ITextComponent.Serializer's) as GuiUtilRenderComponents.splitText makes one: a TextComponentString "" whose
 * siblings are the line's pieces, each with its style - the colour and the formats of its codes - and its events, the
 * message's click and hover spans where the piece came from (net_gui.c chat_event_in). */
static size_t json_put(char *out, size_t n, size_t at, const char *s) {
    for (; *s; s++) if (at + 1 < n) out[at++] = *s;
    if (at < n) out[at] = 0;
    return at;
}

static size_t chat_json_str(char *out, size_t n, size_t at, const char *s) {
    at = json_put(out, n, at, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char e[8];
        if (*p == '"' || *p == '\\') { e[0] = '\\'; e[1] = (char)*p; e[2] = 0; }
        else if (*p < 0x20) snprintf(e, sizeof e, "\\u%04x", *p);
        else { e[0] = (char)*p; e[1] = 0; }
        at = json_put(out, n, at, e);
    }
    return json_put(out, n, at, "\"");
}

/* a piece: its style codes (Style.getFormattingCode) and its text, the event of the message at src */
static size_t chat_piece_json(char *out, size_t n, size_t at, const char *style, const char *text, const char *message, int src) {
    static const char *const COLORS[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
                                           "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
                                           "yellow", "white"};
    const char *color = NULL;
    int fmt[5] = {0};   /* obfuscated bold strikethrough underlined italic */
    for (const char *p = style; p[0] && p[1] && p[2]; ) {
        if ((unsigned char)p[0] != 0xC2 || (unsigned char)p[1] != 0xA7) { p++; continue; }
        char c = (char)tolower((unsigned char)p[2]);
        const char *hex = "0123456789abcdef", *f = "klmno", *q;
        if ((q = strchr(hex, c)) && c) { color = COLORS[q - hex]; memset(fmt, 0, sizeof fmt); }
        else if ((q = strchr(f, c)) && c) fmt[q - f] = 1;
        p += 3;
    }
    at = json_put(out, n, at, "{\"text\":");
    at = chat_json_str(out, n, at, text);
    if (color) { at = json_put(out, n, at, ",\"color\":"); at = chat_json_str(out, n, at, color); }
    static const char *const FMT[5] = {"obfuscated", "bold", "strikethrough", "underlined", "italic"};
    for (int i = 0; i < 5; i++) if (fmt[i]) { at = json_put(out, n, at, ",\""); at = json_put(out, n, at, FMT[i]); at = json_put(out, n, at, "\":true"); }
    const NetTextEvent *ev = message ? chat_event_in(message, src) : NULL;
    if (ev && ev->click != NET_CLICK_NONE) {
        static const char *const CLICK[6] = {"", "open_url", "open_file", "run_command", "suggest_command", "change_page"};
        at = json_put(out, n, at, ",\"clickEvent\":{\"action\":");
        at = chat_json_str(out, n, at, CLICK[ev->click < 6 ? ev->click : 0]);
        at = json_put(out, n, at, ",\"value\":");
        at = chat_json_str(out, n, at, ev->value);
        at = json_put(out, n, at, "}");
    }
    if (ev && ev->hover_action != NET_HOVER_NONE) {
        static const char *const HOVER[4] = {"", "show_text", "show_item", "show_entity"};
        at = json_put(out, n, at, ",\"hoverEvent\":{\"action\":");
        at = chat_json_str(out, n, at, HOVER[ev->hover_action < 4 ? ev->hover_action : 0]);
        at = json_put(out, n, at, ",\"value\":{\"text\":");
        at = chat_json_str(out, n, at, ev->hover);
        at = json_put(out, n, at, "}}");
    }
    if (ev && ev->insertion[0]) { at = json_put(out, n, at, ",\"insertion\":"); at = chat_json_str(out, n, at, ev->insertion); }
    return json_put(out, n, at, "}");
}

unsigned hud_chat_version(void) { return g_chat_version; }
int hud_chat_scroll_state(int *scrolled) { if (scrolled) *scrolled = g_chat_scrolled; return g_chat_scroll; }

/* drawnChatLines.get(k) (0 the newest): its updateCounter, its id and its component; 0 past the end */
int hud_chat_drawn_line(int k, int *created, int *id, char *json, size_t n) {
    if (k < 0 || k >= g_drawn_count || !json || !n) return 0;
    const DrawnChatLine *d = &g_drawn[k];
    *created = d->created_tick;
    *id = d->id;
    size_t at = json_put(json, n, 0, "{\"text\":\"\",\"extra\":[");
    for (int i = 0; i < d->npieces; i++) {
        char style[64] = "", text[600] = "";
        int off = d->pieces[i].toff;
        if (off >= 0 && off < (int)sizeof d->text) {
            const char *p = d->text + off;
            size_t sl = 0;
            while ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xA7 && p[2] && sl + 3 < sizeof style) {
                memcpy(style + sl, p, 3);
                sl += 3;
                p += 3;
            }
            style[sl] = 0;
            const char *end = strstr(p, "\xC2\xA7r");
            size_t tl = end ? (size_t)(end - p) : strlen(p);
            if (tl >= sizeof text) tl = sizeof text - 1;
            memcpy(text, p, tl);
            text[tl] = 0;
        }
        if (i) at = json_put(json, n, at, ",");
        at = chat_piece_json(json, n, at, style, text, d->source, d->pieces[i].src);
    }
    json_put(json, n, at, "]}");
    return 1;
}

/* chatLines.get(i) (0 the oldest, as Game.chat keeps them): its component, its parts as getFormattedText made them */
int hud_chat_message_json(Game *g, int i, char *json, size_t n) {
    static ChatComp comps[160];
    if (i < 0 || i >= g->chat_count || !json || !n) return 0;
    const char *msg = g->chat[i].text;
    int nc = chat_components(msg, comps, 128);
    size_t at = json_put(json, n, 0, "{\"text\":\"\",\"extra\":[");
    for (int k = 0; k < nc; k++) {
        if (k) at = json_put(json, n, at, ",");
        at = chat_piece_json(json, n, at, comps[k].style, comps[k].text, msg, comps[k].src);
    }
    json_put(json, n, at, "]}");
    return 1;
}

/* GuiNewChat.getChatComponent(Mouse.getX(), Mouse.getY()) for the open chat: the message under the pointer and the
 * byte offset in it where the component under the pointer came from, or NULL */
const char *hud_chat_component_at(Game *g, int *out_src) {
    if (!chat_is_open(g)) return NULL;
    int mx, my;
    if (!game_script_mouse(&mx, &my)) plat_get_mouse(&mx, &my);
    int sf = g->scale_factor > 0 ? g->scale_factor : 1;
    float scale = chat_scale();
    int x = mx / sf - 2, y = (g->display_height - my - 1) / sf - 40;   /* LWJGL's Mouse.getY counts from the bottom */
    x = (int)floorf((float)x / scale);
    y = (int)floorf((float)y / scale);
    if (x < 0 || y < 0) return NULL;
    int lines = chat_line_count(g) < g_drawn_count ? chat_line_count(g) : g_drawn_count;
    if (x > (int)floorf((float)chat_width() / scale) || y >= FONT_HEIGHT * lines + lines) return NULL;
    int idx = y / FONT_HEIGHT + g_chat_scroll;
    if (idx < 0 || idx >= g_drawn_count) return NULL;
    int sum = 0;
    for (int k = 0; k < g_drawn[idx].npieces; k++) {
        sum += g_drawn[idx].pieces[k].width;
        if (sum > x) {
            if (out_src) *out_src = g_drawn[idx].pieces[k].src;
            return g_drawn[idx].source;
        }
    }
    return NULL;
}

/* GuiNewChat.drawChat */
/* [luagui] GuiIngameForge.renderChat's corner (RenderGameOverlayEvent.Chat's posX / posY): vanilla's (0, height - 48)
 * unless a handler moved it */
static int hud_chat_x, hud_chat_y, hud_chat_set;

static void draw_chat(Game *g) {
    hud_chat_line_count = chat_line_count(g);
    if (g_options.chat_visibility == 2) return;       /* EnumChatVisibility.HIDDEN */
    int n6 = hud_chat_line_count, n7 = g_drawn_count;
    if (n7 <= 0) return;
    float opacity = g_options.chat_opacity * 0.9f + 0.1f;
    int open = chat_is_open(g);
    float scale = chat_scale();
    int n8 = (int)ceilf((float)chat_width() / scale);
    glPushMatrix();
    if (hud_chat_set) glTranslatef((float)hud_chat_x, (float)hud_chat_y, 0.0f);
    else glTranslatef(0.0f, (float)(g->scaled_height - 48), 0.0f);
    glTranslatef(2.0f, 8.0f, 0.0f);
    glScalef(scale, scale, 1.0f);
    int shown = 0;
    for (int k = 0; k + g_chat_scroll < n7 && k < n6; k++) {
        DrawnChatLine *d = &g_drawn[k + g_chat_scroll];
        int age = (int)g->ticks - d->created_tick;
        if (age >= 200 && !open) continue;
        double f = clampd((1.0 - (double)age / 200.0) * 10.0, 0.0, 1.0);
        f *= f;
        int alpha = open ? 255 : (int)(255.0 * f);
        alpha = (int)((float)alpha * opacity);
        shown++;
        if (alpha <= 3) continue;
        int y = -k * 9;
        gui_draw_rect(-2, y - 9, n8 + 4, y, (uint32_t)(alpha / 2) << 24);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        font_draw_shadow(d->text, 0.0f, (float)(y - 8), 0xFFFFFFu + ((uint32_t)alpha << 24));
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_BLEND);
    }
    /* the scroll bar while the chat is open: red while lines have arrived under a scrolled view */
    if (open) {
        glTranslatef(-3.0f, 0.0f, 0.0f);
        int total = n7 * FONT_HEIGHT + n7;
        int visible = shown * FONT_HEIGHT + shown;
        int pos = g_chat_scroll * visible / n7;
        int len = total > 0 ? visible * visible / total : 0;
        if (total != visible) {
            int a = pos > 0 ? 170 : 96;
            uint32_t col = g_chat_scrolled ? 0xCC3333u : 0x3333AAu;
            gui_draw_rect(0, -pos, 2, -pos - len, col + ((uint32_t)a << 24));
            gui_draw_rect(2, -pos, 1, -pos - len, 0xCCCCCCu + ((uint32_t)a << 24));
        }
    }
    glPopMatrix();
}

/* GuiIngame.renderHotbarItem: a stack that just received items (animationsToGo) is squashed horizontally and
 * stretched vertically about (x + 8, y + 12) for 5 ticks; the count / durability overlay is not scaled. */
static void hud_hotbar_item(const ItemStack *st, int x, int y, float partial) {
    if (stack_empty(st)) return;
    float f = (float)st->animations_to_go - partial;
    if (f > 0.0f) {
        float s = 1.0f + f / 5.0f;
        glPushMatrix();
        glTranslatef((float)(x + 8), (float)(y + 12), 0.0f);
        glScalef(1.0f / s, (s + 1.0f) / 2.0f, 1.0f);
        glTranslatef((float)(-(x + 8)), (float)(-(y + 12)), 0.0f);
    }
    gui_draw_item(st, x, y);
    if (f > 0.0f) glPopMatrix();
    gui_draw_item_overlay(st, x, y);
}

/* [luaevents] GuiIngameForge's pre(type) / post(type) around each part of the HUD, for the Lua mods' render_overlay
 * events (mods.c sets it once a mod is loaded; NULL without mods, and then every part is drawn as before) */
int (*g_hud_overlay_hook)(int element, int phase, float partial, int width, int height);
#define HUD_PRE(el)  (!g_hud_overlay_hook || g_hud_overlay_hook((el), 0, partial, sw, sh))
#define HUD_POST(el) do { if (g_hud_overlay_hook) g_hud_overlay_hook((el), 1, partial, sw, sh); } while (0)

/* The parts of GuiIngame.renderGameOverlay, one function each, named after GuiIngame's (and GuiIngameForge's) methods
 * and called by hud_draw in vanilla's order. Each takes the scaled size and the partial tick under the names the
 * HUD_PRE / HUD_POST macros use. */

/* GuiIngame.renderVignette(player.getBrightness()), fancy graphics only */
static void hud_render_vignette(Game *g, Player *p, int sw, int sh, float partial) {
    if (!g_options.fancy_graphics || !HUD_PRE(HUD_EL_VIGNETTE)) return;
    float bright = clampf(1.0f - entity_brightness(&p->e), 0.0f, 1.0f);
    /* the world border warning: within warningDistance blocks of the border - or of where a shrinking border
     * will be warningTime seconds from now - the vignette turns red, deeper the closer the border is */
    WorldBorder *wb = world_border(g->world);
    float warn = (float)wb_closest_distance(wb, p->e.posX, p->e.posZ);
    double ahead = fmin(wb_resize_speed(wb) * (double)wb->warning_time * 1000.0, fabs(wb_target_size(wb) - wb_diameter(wb)));
    double reach = fmax((double)wb->warning_distance, ahead);
    warn = (double)warn < reach ? 1.0f - (float)((double)warn / reach) : 0.0f;
    static float vignette = 1.0f;
    vignette = (float)((double)vignette + (double)(bright - vignette) * 0.01);
    /* UltraFPS "Vignette: OFF" leaves the darkening out but not the world border's warning */
    if (warn > 0.0f || UF_ON(vignette)) {
        /* In full light the darkening eases towards 0 and soon holds no more than a rounding error: under
         * (GL_ZERO, GL_ONE_MINUS_SRC_COLOR) a source colour below 2^-25 leaves 1 - src exactly 1.0 even in single
         * precision, so the quad multiplies every pixel's colour by one (and writes no depth). It is not drawn then
         * ("vignettenoop"; SC_GLOFF=vignettenoop draws it): what it would still change is the destination's alpha
         * (times 1 - the texture's), which nothing reads after it - the window is shown and read back opaque and no
         * GUI draw blends with the destination's alpha - unless a mod draws over the HUD, when it is drawn. Same
         * state either way, the texture bound included. */
        static int noop_on = -1;
        if (noop_on < 0) glx_register("vignettenoop", &noop_on);
        int noop = noop_on && warn <= 0.0f && vignette < 1.0e-9f && !g_hud_overlay_hook && !g_mods_draw_pass_hook;
        glDepthMask(GL_FALSE);
        glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
        if (warn > 0.0f) glColor4f(0.0f, warn, warn, 1.0f);
        else glColor4f(vignette, vignette, vignette, 1.0f);
        tex_bind("textures/misc/vignette.png");
        if (!noop) {
            glBegin(GL_QUADS);
            glTexCoord2f(0, 1); glVertex2f(0, (float)sh);
            glTexCoord2f(1, 1); glVertex2f((float)sw, (float)sh);
            glTexCoord2f(1, 0); glVertex2f((float)sw, 0);
            glTexCoord2f(0, 0); glVertex2f(0, 0);
            glEnd();
        }
        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1, 1, 1, 1);
    }
    HUD_POST(HUD_EL_VIGNETTE);
}

/* GuiIngame.renderPumpkinOverlay: a carved pumpkin worn on the head, first person only */
static void hud_render_pumpkin_overlay(Player *p, int sw, int sh, float partial) {
    if (g_options.third_person_view != 0 || p->armor[3].id != 86 || !HUD_PRE(HUD_EL_HELMET)) return;
    glDepthMask(GL_FALSE);
    glDisable(GL_ALPHA_TEST);
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/misc/pumpkinblur.png");
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(0, (float)sh);
    glTexCoord2f(1, 1); glVertex2f((float)sw, (float)sh);
    glTexCoord2f(1, 0); glVertex2f((float)sw, 0);
    glTexCoord2f(0, 0); glVertex2f(0, 0);
    glEnd();
    glDepthMask(GL_TRUE);
    glEnable(GL_ALPHA_TEST);
    HUD_POST(HUD_EL_HELMET);
}

/* GuiIngame.renderPortal: the nether portal swirl while standing in a portal (suppressed by nausea) */
static void hud_render_portal(Player *p, int sw, int sh, float partial) {
    float tp = p->prev_time_in_portal + (p->time_in_portal - p->prev_time_in_portal) * partial;
    if (tp <= 0.0f || entity_potion_duration(&p->e, EFF_NAUSEA) > 0 || !HUD_PRE(HUD_EL_PORTAL)) return;
    if (tp < 1.0f) { tp *= tp; tp *= tp; tp = tp * 0.8f + 0.2f; }
    int idx = models_find_sprite("blocks/portal");
    const Sprite *sp = idx >= 0 ? models_sprite(idx) : NULL;
    if (sp) {
        glDisable(GL_ALPHA_TEST);
        glDepthMask(GL_FALSE);
        glColor4f(1, 1, 1, tp);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
        glBegin(GL_QUADS);
        glTexCoord2f(sp->u0, sp->v1); glVertex2f(0, (float)sh);
        glTexCoord2f(sp->u1, sp->v1); glVertex2f((float)sw, (float)sh);
        glTexCoord2f(sp->u1, sp->v0); glVertex2f((float)sw, 0);
        glTexCoord2f(sp->u0, sp->v0); glVertex2f(0, 0);
        glEnd();
        glDepthMask(GL_TRUE);
        glEnable(GL_ALPHA_TEST);
        glColor4f(1, 1, 1, 1);
    }
    HUD_POST(HUD_EL_PORTAL);
}

/* GuiIngame.renderHotbar, with the attack indicator's "hotbar" clock beside it; a spectator's is
 * GuiSpectator.renderTooltip */
static void hud_render_hotbar(Game *g, Player *p, int sw, int sh, float partial) {
    if (!HUD_PRE(HUD_EL_HOTBAR)) return;
    if (p->game_type == 3) {
        gui_spectator_draw_hotbar(g, partial);
        HUD_POST(HUD_EL_HOTBAR);
        return;
    }
    int off_left = g_options.main_hand_right;    /* getPrimaryHand().opposite() == LEFT */
    tex_bind("textures/gui/widgets.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(sw / 2 - 91, sh - 22, 0, 0, 182, 22);
    gui_draw_tex(sw / 2 - 91 - 1 + p->current_item * 20, sh - 22 - 1, 0, 22, 24, 22);
    if (!stack_empty(&p->offhand)) {
        if (off_left) gui_draw_tex(sw / 2 - 91 - 29, sh - 23, 24, 22, 29, 24);
        else          gui_draw_tex(sw / 2 + 91, sh - 23, 53, 22, 29, 24);
    }
    for (int i = 0; i < 9; i++) hud_hotbar_item(&p->main[i], sw / 2 - 90 + i * 20 + 2, sh - 16 - 3, partial);
    if (!stack_empty(&p->offhand))
        hud_hotbar_item(&p->offhand, off_left ? sw / 2 - 91 - 26 : sw / 2 + 91 + 10, sh - 16 - 3, partial);
    /* attackIndicator == 2 ("hotbar"): the cooldown clock beside the hotbar */
    if (g_options.attack_indicator == 2) {
        float f = player_attack_strength(p, 0.0f);
        if (f < 1.0f) {
            int y = sh - 20, x = off_left ? sw / 2 + 91 + 6 : sw / 2 - 91 - 22;
            int fill = (int)(f * 19.0f);
            tex_bind("textures/gui/icons.png");
            glColor4f(1, 1, 1, 1);
            gui_draw_tex(x, y, 0, 94, 18, 18);
            gui_draw_tex(x, y + 18 - fill, 18, 112 - fill, 18, fill);
        }
    }
    HUD_POST(HUD_EL_HOTBAR);
}

/* GuiIngame.renderAttackIndicator: the crosshair, and the attack cooldown under it. A spectator gets one only over
 * an entity or a block with an inventory; with the debug screen up it is the camera's axes instead. Leaves the
 * icons bound, as the parts after it expect. */
static void hud_render_attack_indicator(Game *g, Player *p, int sw, int sh, float partial) {
    glEnable(GL_BLEND);
    tex_bind("textures/gui/icons.png");
    int crosshair = g_options.third_person_view == 0;
    if (crosshair && p->game_type == 3 && g->hit.type != HIT_ENTITY)
        crosshair = g->hit.type == HIT_BLOCK && hud_block_has_inventory(g->world, g->hit.x, g->hit.y, g->hit.z);
    int crosshair_ev = crosshair && g_hud_overlay_hook;
    if (crosshair) crosshair = HUD_PRE(HUD_EL_CROSSHAIRS);
    if (crosshair && g_options.show_debug_info && !g_options.hide_gui && !debug_info_reduced(g)) {
        Entity *view = rw_view_entity(p);
        glPushMatrix();
        glTranslatef((float)(sw / 2), (float)(sh / 2), 0.0f);
        glRotatef(view->prevRotationPitch + (view->rotationPitch - view->prevRotationPitch) * partial, -1.0f, 0.0f, 0.0f);
        glRotatef(view->prevRotationYaw + (view->rotationYaw - view->prevRotationYaw) * partial, 0.0f, 1.0f, 0.0f);
        glScalef(-1.0f, -1.0f, -1.0f);
        render_directions(10.0f);
        glPopMatrix();
        tex_bind("textures/gui/icons.png");
    } else if (crosshair) {
        glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_COLOR);
        glColor4f(1, 1, 1, 1);
        gui_draw_tex(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
        if (g_options.attack_indicator == 1) {
            float f = player_attack_strength(p, 0.0f);
            int full = 0;
            if (g->hit.type == HIT_ENTITY && g->hit.entity && f >= 1.0f) {
                full = (float)(20.0 / entity_attribute(&p->e, ATTR_ATTACK_SPEED)) > 5.0f && entity_is_alive(g->hit.entity);
            }
            int x = sw / 2 - 8, y = sh / 2 - 7 + 16;
            if (full) {
                gui_draw_tex(x, y, 68, 94, 16, 16);
            } else if (f < 1.0f) {
                gui_draw_tex(x, y, 36, 94, 16, 4);
                gui_draw_tex(x, y, 52, 94, (int)(f * 17.0f), 4);
            }
        }
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    if (crosshair_ev && crosshair) HUD_POST(HUD_EL_CROSSHAIRS);
}

/* GuiBossOverlay.renderBossHealth, between the attack indicator and the player's stats: a client of a server
 * (single player included) draws the server's bars (net_gui.c) */
static void hud_render_boss_health(Game *g, Player *p, int sw, int sh, float partial) {
    if (!HUD_PRE(HUD_EL_BOSSHEALTH)) return;
    if (net_in_play()) {
        net_boss_overlay_draw(g);   /* (renderGameOverlay runs at all only without F1 or with a screen open) */
        HUD_POST(HUD_EL_BOSSHEALTH);
        return;
    }
    BossBarInfo bar = entity_boss_bar(g->world, &p->e);
    ModHudInfo bi;
    memset(&bi, 0, sizeof bi);
    bi.boss_name = bar.name ? bar.name : "";
    bi.boss_percent = bar.percent;
    bi.boss_color = bar.color;
    bi.boss_overlay = bar.overlay;
    bi.boss_x = sw / 2 - 91;
    bi.boss_y = 12;
    bi.boss_increment = 10 + FONT_HEIGHT;
    /* [luagui] GuiBossOverlay: ForgeHooksClient.bossBarRenderPre (RenderGameOverlayEvent.BossInfo) per bar */
    if (bar.visible && g_hud_overlay_hook && !mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, partial, sw, sh, &bi))
        bar.visible = -1;
    if (bar.visible == -1) {
    } else if (bar.visible) {
        int x = sw / 2 - 91, y = 12;
        tex_bind("textures/gui/bars.png");
        glColor4f(1, 1, 1, 1);
        gui_draw_tex(x, y, 0, bar.color * 5 * 2, 182, 5);
        if (bar.overlay > 0) gui_draw_tex(x, y, 0, 80 + (bar.overlay - 1) * 5 * 2, 182, 5);
        int w = (int)(bar.percent * 183.0f);
        if (w > 0) {
            gui_draw_tex(x, y, 0, bar.color * 5 * 2 + 5, w, 5);
            if (bar.overlay > 0) gui_draw_tex(x, y, 0, 80 + (bar.overlay - 1) * 5 * 2 + 5, w, 5);
        }
        const char *name = bar.name ? bar.name : "";
        font_draw_shadow(name, (float)(sw / 2 - font_width(name) / 2), (float)(y - 9), 0xFFFFFF);
        tex_bind("textures/gui/icons.png");
    }
    if (bar.visible && g_hud_overlay_hook) mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 1, partial, sw, sh, NULL);
    HUD_POST(HUD_EL_BOSSHEALTH);
}

/* GuiIngame.renderPlayerStats (GuiIngameForge's renderArmor, renderHealth, renderFood and renderAir): survival and
 * adventure only. One function because the hearts and the food bar draw from one Random, in that order. */
static void hud_render_player_stats(Game *g, Player *p, int sw, int sh, float partial) {
    tex_bind("textures/gui/icons.png");
    glColor4f(1, 1, 1, 1);
    int health = (int)ceil(p->e.health);
    int blink = hud_health_counter > hud_update_counter && (hud_health_counter - hud_update_counter) / 3 % 2 == 1;
    double now = plat_time();
    if (health < hud_player_health && p->e.hurtResistantTime > 0) { hud_last_time = now; hud_health_counter = hud_update_counter + 20; }
    else if (health > hud_player_health && p->e.hurtResistantTime > 0) { hud_last_time = now; hud_health_counter = hud_update_counter + 10; }
    if (now - hud_last_time > 1.0) { hud_player_health = health; hud_last_health = health; hud_last_time = now; }
    hud_player_health = health;
    int last = hud_last_health;
    JRandom r;
    jr_seed(&r, (int64_t)hud_update_counter * 312871);
    int left = sw / 2 - 91, right = sw / 2 + 91, top = sh - 39;
    float max_health = entity_max_health(&p->e);
    int absorb = (int)ceil(gui_player_absorption(g));
    int rows = (int)ceil((max_health + (float)absorb) / 2.0f / 10.0f);
    int row_h = 10 - (rows - 2) > 3 ? 10 - (rows - 2) : 3;
    int armor_y = top - (rows - 1) * row_h - 10;
    int air_y = top - 10;
    int absorb_left = absorb;
    /* EntityPlayer.getTotalArmorValue: the generic.armor attribute, every slot's modifiers in (an ItemArmor's
     * damageReduceAmount, a mod's armour's own, an NBT AttributeModifiers list's) */
    int armor = (int)floor(entity_attribute(&p->e, ATTR_ARMOR));
    /* the heart that bobs up as regeneration ticks round the bar */
    int regen_heart = -1;
    if (entity_potion_duration(&p->e, EFF_REGENERATION) > 0)
        regen_heart = hud_update_counter % (int)ceil(max_health + 5.0f);
    /* poison tints the hearts yellow-green, wither black */
    int heart_u = 16;
    if (entity_potion_duration(&p->e, EFF_POISON) > 0) heart_u += 36;
    else if (entity_potion_duration(&p->e, EFF_WITHER) > 0) heart_u += 72;
    int el_armor = HUD_PRE(HUD_EL_ARMOR);
    for (int i = 0; el_armor && i < 10 && armor > 0; i++) {
        int x = left + i * 8;
        if (i * 2 + 1 < armor) gui_draw_tex(x, armor_y, 34, 9, 9, 9);
        if (i * 2 + 1 == armor) gui_draw_tex(x, armor_y, 25, 9, 9, 9);
        if (i * 2 + 1 > armor) gui_draw_tex(x, armor_y, 16, 9, 9, 9);
    }
    if (el_armor) HUD_POST(HUD_EL_ARMOR);
    int hardcore = g->world->info.hardcore ? 5 : 0;
    int el_health = HUD_PRE(HUD_EL_HEALTH);
    for (int i = el_health ? (int)ceil((max_health + (float)absorb) / 2.0f) - 1 : -1; i >= 0; i--) {
        int row = (int)ceil((float)(i + 1) / 10.0f) - 1;
        int x = left + i % 10 * 8, y = top - row * row_h;
        if (health <= 4) y += jr_next_int_n(&r, 2);
        if (absorb_left <= 0 && i == regen_heart) y -= 2;
        gui_draw_tex(x, y, 16 + blink * 9, 9 * hardcore, 9, 9);
        if (blink) {
            if (i * 2 + 1 < last) gui_draw_tex(x, y, heart_u + 54, 9 * hardcore, 9, 9);
            if (i * 2 + 1 == last) gui_draw_tex(x, y, heart_u + 63, 9 * hardcore, 9, 9);
        }
        if (absorb_left > 0) {
            /* golden absorption hearts are drawn over the normal row, highest first */
            if (absorb_left == absorb && absorb % 2 == 1) { gui_draw_tex(x, y, heart_u + 153, 9 * hardcore, 9, 9); absorb_left--; }
            else { gui_draw_tex(x, y, heart_u + 144, 9 * hardcore, 9, 9); absorb_left -= 2; }
            continue;
        }
        if (i * 2 + 1 < health) gui_draw_tex(x, y, heart_u + 36, 9 * hardcore, 9, 9);
        if (i * 2 + 1 == health) gui_draw_tex(x, y, heart_u + 45, 9 * hardcore, 9, 9);
    }
    if (el_health) HUD_POST(HUD_EL_HEALTH);
    /* the food bar is replaced by the mount's health while riding a living entity */
    int riding_living = p->e.riding && p->e.riding->lv;
    if (!riding_living && HUD_PRE(HUD_EL_FOOD)) {
        int food = p->food.food_level;
        int hunger_icon = entity_potion_duration(&p->e, EFF_HUNGER) > 0 ? 13 : 0;
        int food_u = 16 + (hunger_icon ? 36 : 0);
        for (int i = 0; i < 10; i++) {
            int y = top;
            if (p->food.saturation <= 0.0f && hud_update_counter % (food * 3 + 1) == 0) y += jr_next_int_n(&r, 3) - 1;
            int x = right - i * 8 - 9;
            gui_draw_tex(x, y, 16 + hunger_icon * 9, 27, 9, 9);
            if (i * 2 + 1 < food) gui_draw_tex(x, y, food_u + 36, 27, 9, 9);
            if (i * 2 + 1 == food) gui_draw_tex(x, y, food_u + 45, 27, 9, 9);
        }
        HUD_POST(HUD_EL_FOOD);
    }
    /* air bubbles: only while the eyes are under the water's surface (Entity.isInsideOfMaterial(WATER)) */
    if (HUD_PRE(HUD_EL_AIR)) {
        if (entity_is_inside_of_material(&p->e, &MAT_WATER)) {
            int air = p->e.air;
            int full = (int)ceil((double)(air - 2) * 10.0 / 300.0), partial_b = (int)ceil((double)air * 10.0 / 300.0) - full;
            for (int i = 0; i < full + partial_b; i++) {
                if (i < full) gui_draw_tex(right - i * 8 - 9, air_y, 16, 18, 9, 9);
                else gui_draw_tex(right - i * 8 - 9, air_y, 25, 18, 9, 9);
            }
        }
        HUD_POST(HUD_EL_AIR);
    }
}

/* GuiIngame.renderMountHealth: the ridden mob's hearts in place of the food bar */
static void hud_render_mount_health(Player *p, int sw, int sh, float partial) {
    if (!p->e.riding || !p->e.riding->lv || !HUD_PRE(HUD_EL_HEALTHMOUNT)) return;
    Entity *m = p->e.riding;
    tex_bind("textures/gui/icons.png");
    glColor4f(1, 1, 1, 1);
    int mh = (int)ceil(m->health);
    int hearts = (int)(entity_max_health(m) + 0.5f) / 2;
    if (hearts > 30) hearts = 30;
    int y = sh - 39, rx = sw / 2 + 91, base = 0;
    while (hearts > 0) {
        int n = hearts < 10 ? hearts : 10;
        hearts -= n;
        for (int i = 0; i < n; i++) {
            int x = rx - i * 8 - 9;
            gui_draw_tex(x, y, 52, 9, 9, 9);
            if (i * 2 + 1 + base < mh) gui_draw_tex(x, y, 88, 9, 9, 9);
            if (i * 2 + 1 + base == mh) gui_draw_tex(x, y, 97, 9, 9, 9);
        }
        y -= 10;
        base += 20;
    }
    HUD_POST(HUD_EL_HEALTHMOUNT);
}

/* the sleep fade (renderGameOverlay's own, drawn under the experience bar and the item name) */
static void hud_render_sleep_fade(const Player *p, int sw, int sh) {
    if (p->sleep_timer <= 0) return;
    float f = (float)p->sleep_timer / 100.0f;
    if (f > 1.0f) f = 1.0f - (float)(p->sleep_timer - 100) / 10.0f;
    glDisable(GL_ALPHA_TEST);
    gui_draw_rect(0, 0, sw, sh, (uint32_t)((int)(220.0f * f) << 24) | 0x101020);
    glEnable(GL_ALPHA_TEST);
}

/* GuiIngame.renderHorseJumpBar, or renderExpBar: riding a horse replaces the experience bar with the jump charge */
static void hud_render_jump_or_exp_bar(Player *p, int sw, int sh, float partial) {
    int survival = p->game_type == 0 || p->game_type == 2;
    if (!survival && !hud_riding_horse(p)) return;
    tex_bind("textures/gui/icons.png");
    glColor4f(1, 1, 1, 1);
    int bar_x = sw / 2 - 91;
    float jump = hud_riding_horse(p) ? hud_horse_jump_power(p) : -1.0f;
    if (jump >= 0.0f) {
        if (HUD_PRE(HUD_EL_JUMPBAR)) {
            int filled = (int)(jump * 183.0f), y = sh - 32 + 3;
            gui_draw_tex(bar_x, y, 0, 84, 182, 5);
            if (filled > 0) gui_draw_tex(bar_x, y, 0, 89, filled, 5);
            HUD_POST(HUD_EL_JUMPBAR);
        }
    } else if (survival && HUD_PRE(HUD_EL_EXPERIENCE)) {
        int cap = p->xp_level >= 30 ? 112 + (p->xp_level - 30) * 9 : p->xp_level >= 15 ? 37 + (p->xp_level - 15) * 5 : 7 + p->xp_level * 2;
        if (cap > 0) {
            int filled = (int)(p->xp * 183.0f);
            int y = sh - 32 + 3;
            gui_draw_tex(bar_x, y, 0, 64, 182, 5);
            if (filled > 0) gui_draw_tex(bar_x, y, 0, 69, filled, 5);
        }
        if (p->xp_level > 0) {
            char lvl[16];
            snprintf(lvl, sizeof lvl, "%d", p->xp_level);
            int x = (sw - font_width(lvl)) / 2, y = sh - 31 - 4;
            font_keep_run(1);   /* the five passes in one glyph run */
            font_draw(lvl, (float)(x + 1), (float)y, 0);
            font_draw(lvl, (float)(x - 1), (float)y, 0);
            font_draw(lvl, (float)x, (float)(y + 1), 0);
            font_draw(lvl, (float)x, (float)(y - 1), 0);
            font_keep_run(0);
            font_draw(lvl, (float)x, (float)y, 8453920);
        }
        HUD_POST(HUD_EL_EXPERIENCE);
    }
}

/* GuiIngame.renderSelectedItem (GuiSpectator.renderSelectedItem for spectators) */
static void hud_render_selected_item(Game *g, Player *p, int sw, int sh) {
    if (p->game_type == 3) { gui_spectator_draw_selected(g); return; }
    if (!g_options.held_item_tooltips || highlight_ticks <= 0 || stack_empty(player_held(p))) return;
    int alpha = (int)((float)highlight_ticks * 256.0f / 10.0f);
    if (alpha > 255) alpha = 255;
    if (alpha > 0) {
        int x = (sw - font_width(highlight_name)) / 2, y = sh - 59;
        if (p->game_type != 0 && p->game_type != 2) y += 14;
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        font_draw_shadow(highlight_name, (float)x, (float)y, 0xFFFFFF | (uint32_t)(alpha << 24));
    }
}

/* GuiIngame.renderDemo: the time left (StringUtils.ticksToElapsedTime) or that it is over, top right */
static void hud_render_demo(Game *g, int sw, int sh, float partial) {
    if (!game_is_demo() || !g->world || !HUD_PRE(HUD_EL_TEXT)) return;
    int64_t t = g->world->info.total_time;
    char line[256];
    if (t >= 120500) {
        snprintf(line, sizeof line, "%s", i18n("demo.demoExpired"));
    } else {
        int s = (int)(120500 - t) / 20;
        char el[32];
        snprintf(el, sizeof el, "%d:%02d", s / 60, s % 60);
        snprintf(line, sizeof line, "%s", i18n_fmt("demo.remainingTime", el));
    }
    font_draw_shadow(line, (float)(sw - font_width(line) - 10), 5.0f, 0xFFFFFF);
    HUD_POST(HUD_EL_TEXT);
}

/* GuiIngame.renderPotionEffects: beneficial icons along the top right, harmful ones on a second row */
static void hud_render_potion_effects(Game *g, Player *p, int sw, int sh, float partial) {
    if (!HUD_PRE(HUD_EL_POTION_ICONS)) return;
    GuiEffect eff[GUI_MAX_EFFECTS];
    int n = gui_player_effects(g, eff, GUI_MAX_EFFECTS);
    int good = 0, bad = 0;
    if (n > 0) {
        tex_bind("textures/gui/container/inventory.png");
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    for (int k = n - 1; k >= 0; k--) {          /* Ordering.natural().reverse() */
        const GuiEffect *ef = &eff[k];
        int icon = gui_potion_icon_index(ef->potion);
        int mod = potion_is_mod(ef->potion);     /* Forge: a potion with no icon of vanilla's draws its own */
        if ((icon < 0 && !mod) || !ef->particles) continue;
        int x = sw, y = 1;
        if (game_is_demo()) y += 15;   /* under the demo's remaining-time line */
        if (gui_potion_beneficial(ef->potion)) x -= 25 * ++good;
        else { x -= 25 * ++bad; y += 26; }
        glColor4f(1, 1, 1, 1);
        float a = 1.0f;
        /* PotionEffect.getIsAmbient (beacon effects) picks the ambient frame */
        if (entity_potion_ambient(&p->e, ef->potion) > 0) gui_draw_tex(x, y, 165, 166, 24, 24);
        else {
            gui_draw_tex(x, y, 141, 166, 24, 24);
            if (ef->duration <= 200) {
                int left_s = 10 - ef->duration / 20;
                a = clampf((float)ef->duration / 10.0f / 5.0f * 0.5f, 0.0f, 0.5f) +
                    cosf((float)ef->duration * (float)M_PI / 5.0f) * clampf((float)left_s / 10.0f * 0.25f, 0.0f, 0.25f);
            }
        }
        glColor4f(1, 1, 1, a);
        if (icon >= 0) gui_draw_tex(x + 3, y + 3, icon % 8 * 18, 198 + icon / 8 * 18, 18, 18);
        if (mod) {
            /* Potion.renderHUDEffect, then the effects' texture again (GuiIngameForge rebinds it) */
            g_mod_potion_hooks->draw(ef->potion, ef->duration, ef->amplifier, ef->ambient, x, y, a, 0);
            tex_bind("textures/gui/container/inventory.png");
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
    }
    glColor4f(1, 1, 1, 1);
    HUD_POST(HUD_EL_POTION_ICONS);
}

/* GuiIngameForge.renderHUDText: the demo's line and the debug screen's into the lists, the Text event (TEXT's Pre: a
 * handler adds to them, or cancels), the lists drawn, Post(TEXT); then renderFPSGraph */
static void hud_render_hud_text(Game *g, int sw, int sh, float partial) {
    ModHudInfo ti;
    memset(&ti, 0, sizeof ti);
    if (game_is_demo() && g->world) {
        int64_t t = g->world->info.total_time;
        char line[256], el[32];
        int sec = (int)(120500 - t) / 20;
        snprintf(el, sizeof el, "%d:%02d", sec / 60, sec % 60);
        snprintf(line, sizeof line, "%s", t >= 120500 ? i18n("demo.demoExpired") : i18n_fmt("demo.remainingTime", el));
        hud_text_add(&ti.right, &ti.nright, line);
    }
    if (g_options.show_debug_info && HUD_PRE(HUD_EL_DEBUG)) {
        debug_collect = &ti;
        draw_debug(g);
        debug_collect = NULL;
        HUD_POST(HUD_EL_DEBUG);
    }
    if (mods_event_render_overlay_ex(HUD_EL_TEXT, 0, partial, sw, sh, &ti)) hud_text_draw(&ti, sw);
    mods_hud_info_free(&ti);
    HUD_POST(HUD_EL_TEXT);
    if (g_options.show_debug_info && g_options.show_lagometer && HUD_PRE(HUD_EL_FPS_GRAPH)) {
        render_lagometer(g);
        HUD_POST(HUD_EL_FPS_GRAPH);
    }
}

/* the overlay message: the action bar, or a record's "Now playing" (which cycles through hues) */
static void hud_render_overlay_message(Game *g, int sw, int sh, float partial) {
    if (g->title_overlay_time <= 0) return;
    float t = (float)g->title_overlay_time - partial;
    int alpha = (int)(t * 255.0f / 20.0f);
    if (alpha > 255) alpha = 255;
    if (alpha > 8) {
        uint32_t col = 0xFFFFFF;
        if (hud_overlay_animate) col = hsv_to_rgb(t / 50.0f, 0.7f, 0.6f) & 0xFFFFFF;
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        font_draw(g->title_overlay, (float)(sw / 2 - font_width(g->title_overlay) / 2), (float)(sh - 68 - 4), col | (uint32_t)alpha << 24);
    }
}

/* the title (4x) and subtitle (2x) centred on the screen */
static void hud_render_titles(int sw, int sh, float partial) {
    if (hud_titles_timer <= 0) return;
    float t = (float)hud_titles_timer - partial;
    int alpha = 255;
    if (hud_titles_timer > hud_title_fade_out + hud_title_display) {
        float in = (float)(hud_title_fade_in + hud_title_display + hud_title_fade_out) - t;
        alpha = hud_title_fade_in > 0 ? (int)(in * 255.0f / (float)hud_title_fade_in) : 255;
    }
    if (hud_titles_timer <= hud_title_fade_out) alpha = hud_title_fade_out > 0 ? (int)(t * 255.0f / (float)hud_title_fade_out) : 0;
    alpha = clampi(alpha, 0, 255);
    if (alpha <= 8) return;
    uint32_t a = (uint32_t)alpha << 24;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPushMatrix();
    glTranslatef((float)(sw / 2), (float)(sh / 2), 0.0f);
    glPushMatrix();
    glScalef(4.0f, 4.0f, 4.0f);
    font_draw_shadow(hud_title, (float)(-font_width(hud_title) / 2), -10.0f, 0xFFFFFF | a);
    glPopMatrix();
    glPushMatrix();
    glScalef(2.0f, 2.0f, 2.0f);
    font_draw_shadow(hud_subtitle, (float)(-font_width(hud_subtitle) / 2), 5.0f, 0xFFFFFF | a);
    glPopMatrix();
    glPopMatrix();
}

/* GuiIngameForge.renderChat: RenderGameOverlayEvent.Chat (CHAT's Pre) at (0, height - 48), a corner a handler may
 * move ([luagui]) */
static void hud_render_chat(Game *g, int sw, int sh, float partial) {
    ModHudInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.pos_y = sh - 48;
    if (!g_hud_overlay_hook || mods_event_render_overlay_ex(HUD_EL_CHAT, 0, partial, sw, sh, &ci)) {
        hud_chat_x = ci.pos_x;
        hud_chat_y = ci.pos_y;
        hud_chat_set = 1;
        draw_chat(g);
        hud_chat_set = 0;
        HUD_POST(HUD_EL_CHAT);
    }
}

/* GuiIngame.renderGameOverlay. No hide_gui test here: GuiIngame.renderGameOverlay has none. Its caller skips the
 * whole method when the HUD is hidden (EntityRenderer.updateCameraAndRender, and game.c's render path does the same),
 * and when a screen is open it runs in full even with F1 down - so the hotbar is still drawn behind the inventory. */
void hud_draw(Game *g, float partial) {
    Player *p = g->player;
    if (!p) return;
    int sw = g->scaled_width, sh = g->scaled_height;
    /* GuiIngame.renderGameOverlay clears nothing: its caller's setupOverlayRendering has, and only the totem's
     * renderItemActivation can have drawn since - whose depth vanilla's HUD then draws over. GuiIngameForge's
     * renderGameOverlay calls setupOverlayRendering again, so with mods the clear is made. */
    if (g_hud_overlay_hook) gui_begin_2d(g);
    else gui_begin_2d_keep_depth(g);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    hud_render_vignette(g, p, sw, sh, partial);
    hud_render_pumpkin_overlay(p, sw, sh, partial);
    hud_render_portal(p, sw, sh, partial);
    hud_render_hotbar(g, p, sw, sh, partial);
    hud_render_attack_indicator(g, p, sw, sh, partial);
    hud_render_boss_health(g, p, sw, sh, partial);
    if (p->game_type == 0 || p->game_type == 2) hud_render_player_stats(g, p, sw, sh, partial);
    hud_render_mount_health(p, sw, sh, partial);
    hud_render_sleep_fade(p, sw, sh);
    hud_render_jump_or_exp_bar(p, sw, sh, partial);
    hud_render_selected_item(g, p, sw, sh);
    /* [luagui] with a mod listening for the HUD's events, its text is GuiIngameForge.renderHUDText's */
    int forge_text = g_hud_overlay_hook && (mods_listened(MOD_EV_RENDER_OVERLAY_PRE) || mods_listened(MOD_EV_RENDER_OVERLAY_POST));
    if (!forge_text) hud_render_demo(g, sw, sh, partial);
    hud_render_potion_effects(g, p, sw, sh, partial);
    if (forge_text) hud_render_hud_text(g, sw, sh, partial);
    else if (g_options.show_debug_info && HUD_PRE(HUD_EL_DEBUG)) { draw_debug(g); HUD_POST(HUD_EL_DEBUG); }
    hud_render_overlay_message(g, sw, sh, partial);
    if (HUD_PRE(HUD_EL_SUBTITLES)) { gui_subtitles_draw(g); HUD_POST(HUD_EL_SUBTITLES); }   /* GuiSubtitleOverlay.renderSubtitles */
    hud_render_titles(sw, sh, partial);
    net_sidebar_draw(g);   /* GuiIngame.renderScoreboard: the sidebar objective after the titles and before the chat */
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    hud_render_chat(g, sw, sh, partial);
    glEnable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}
