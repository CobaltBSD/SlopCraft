/* gui_menus.c - GuiMainMenu (panorama, splash), GuiWorldSelection (+GuiListWorldSelection, GuiWorldEdit, delete),
 * GuiCreateWorld, GuiIngameMenu, GuiGameOver, GuiDownloadTerrain-style loading screen, GuiYesNo, and the shared
 * GuiScreen button list / GuiSlot scrolling list helpers. */
#include "gui_screens.h"
#include "net.h"
#include "textures.h"
#include "assets.h"
#include "advancements.h"   /* Advancements / Statistics buttons */
#include "gen.h"            /* WorldSettings.setGeneratorOptions fixup in create_world_go */
#include "render.h"
#include "server.h"         /* GuiIngameMenu's "Open to LAN" button */
#include "mods.h"           /* the Lua half of the Mods screen */
#include "forge.h"          /* the Forge half; empty inline stubs in a build without it */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define STR_ESCAPE "\xC2\xA7"

/* GL_CLAMP_TO_EDGE: OpenGL 1.2, and GL_EXT_texture_edge_clamp before that. The GL 1.1 headers we build against do
 * not declare it, but the value is the same either way. */
#define SC_CLAMP_TO_EDGE 0x812F

/* ================================================================== directory helpers */
typedef struct { char name[256]; } DirName;

/* lists sub directories of path; returns count (caller frees *out) */
static int dir_list_subdirs(const char *path, DirName **out) {
    int n = 0, cap = 0;
    *out = NULL;
#ifdef _WIN32
    char pattern[1400];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (n == cap) { cap = cap ? cap * 2 : 16; *out = xrealloc(*out, sizeof(DirName) * (size_t)cap); }
        snprintf((*out)[n++].name, 256, "%s", fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1400];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (n == cap) { cap = cap ? cap * 2 : 16; *out = xrealloc(*out, sizeof(DirName) * (size_t)cap); }
        snprintf((*out)[n++].name, 256, "%s", e->d_name);
    }
    closedir(d);
#endif
    return n;
}

/* ================================================================== shared helpers */
void gui_save_options(Game *g) {
    char path[1300];
    snprintf(path, sizeof path, "%s/options.txt", g->game_dir);
    options_save(&g_options, path);
}

void gui_draw_string(const char *s, int x, int y, uint32_t color) { font_draw_shadow(s, (float)x, (float)y, color); }

void bl_clear(ButtonList *l) { l->n = 0; l->selected = -1; }

Button *bl_add(ButtonList *l, int id, int x, int y, int w, int h, const char *label) {
    if (l->n >= MAX_BUTTONS) return &l->b[MAX_BUTTONS - 1];
    Button *b = &l->b[l->n++];
    button_init(b, id, x, y, w, h, label);
    return b;
}

Button *bl_find(ButtonList *l, int id) {
    for (int i = 0; i < l->n; i++) if (l->b[i].id == id) return &l->b[i];
    return NULL;
}

void bl_draw(ButtonList *l, int mx, int my) {
    for (int i = 0; i < l->n; i++) button_draw(&l->b[i], mx, my);
}

Button *bl_press(ButtonList *l, int mx, int my, int button) {
    if (button != 0) return NULL;
    for (int i = 0; i < l->n; i++) {
        if (!button_hit(&l->b[i], mx, my)) continue;
        l->selected = i;
        gui_play_click();
        return &l->b[i];
    }
    return NULL;
}

/* ---- GuiSlot ---- */
void sl_init(ScrollList *l, int width, int height, int top, int bottom, int slot_height, int list_width, int scrollbar_x) {
    memset(l, 0, sizeof *l);
    l->width = width; l->height = height; l->top = top; l->bottom = bottom;
    l->left = 0; l->right = width;
    l->slot_height = slot_height;
    l->list_width = list_width;
    l->scrollbar_x = scrollbar_x;
    l->initial_click_y = -2;
    l->enabled = 1;
    l->selected = -1;
    l->show_selection_box = 1;
}

static int sl_content_height(ScrollList *l) { return l->size * l->slot_height + l->header_padding; }
static int sl_max_scroll(ScrollList *l) { int v = sl_content_height(l) - (l->bottom - l->top - 4); return v > 0 ? v : 0; }
static void sl_bind(ScrollList *l) { l->amount = clampf(l->amount, 0.0f, (float)sl_max_scroll(l)); }

int sl_mouse_in_bounds(ScrollList *l, int my) { return my >= l->top && my <= l->bottom && l->mouse_x >= l->left && l->mouse_x <= l->right; }
int sl_entry_x(ScrollList *l) { return l->left + l->width / 2 - l->list_width / 2 + 2; }
int sl_entry_y(ScrollList *l, int i) { return l->top + 4 - (int)l->amount + i * l->slot_height + l->header_padding; }

int sl_index_at(ScrollList *l, int mx, int my) {
    int x0 = l->left + l->width / 2 - l->list_width / 2, x1 = l->left + l->width / 2 + l->list_width / 2;
    int rel = my - l->top - l->header_padding + (int)l->amount - 4;
    int idx = rel / l->slot_height;
    if (mx < l->scrollbar_x && mx >= x0 && mx <= x1 && idx >= 0 && rel >= 0 && idx < l->size) return idx;
    return -1;
}

void sl_wheel(ScrollList *l, int delta) {
    if (!sl_mouse_in_bounds(l, l->mouse_y) || delta == 0) return;
    int d = delta > 0 ? -1 : 1;
    l->amount += (float)(d * l->slot_height / 2);
}

static void overlay_background(ScrollList *l, int y0, int y1, int a0, int a1) {
    tex_bind("textures/gui/options_background.png");
    glBegin(GL_QUADS);
    glColor4ub(64, 64, 64, (uint8_t)a1); glTexCoord2f(0.0f, (float)y1 / 32.0f); glVertex2i(l->left, y1);
    glColor4ub(64, 64, 64, (uint8_t)a1); glTexCoord2f((float)l->width / 32.0f, (float)y1 / 32.0f); glVertex2i(l->left + l->width, y1);
    glColor4ub(64, 64, 64, (uint8_t)a0); glTexCoord2f((float)l->width / 32.0f, (float)y0 / 32.0f); glVertex2i(l->left + l->width, y0);
    glColor4ub(64, 64, 64, (uint8_t)a0); glTexCoord2f(0.0f, (float)y0 / 32.0f); glVertex2i(l->left, y0);
    glEnd();
    glColor4f(1, 1, 1, 1);
}

static void sl_handle_mouse(ScrollList *l, int mx, int my) {
    if (!sl_mouse_in_bounds(l, my)) return;
    if (plat_mouse_down(0) && l->enabled) {
        if (l->initial_click_y == -1) {
            int header_click = 0;
            if (my >= l->top && my <= l->bottom) {
                int x0 = l->left + l->width / 2 - l->list_width / 2, x1 = l->left + l->width / 2 + l->list_width / 2;
                int rel = my - l->top - l->header_padding + (int)l->amount - 4;
                int idx = rel / l->slot_height;
                if (!(idx < l->size && mx >= x0 && mx <= x1 && idx >= 0 && rel >= 0) && mx >= x0 && mx <= x1 && rel < 0) header_click = 1;
                int sb = l->scrollbar_x, sb1 = sb + 6;
                if (mx >= sb && mx <= sb1) {
                    l->scroll_multiplier = -1.0f;
                    int ms = sl_max_scroll(l);
                    if (ms < 1) ms = 1;
                    int ch = sl_content_height(l);
                    int bar = (int)((float)((l->bottom - l->top) * (l->bottom - l->top)) / (float)(ch > 0 ? ch : 1));
                    bar = clampi(bar, 32, l->bottom - l->top - 8);
                    l->scroll_multiplier /= (float)(l->bottom - l->top - bar) / (float)ms;
                } else {
                    l->scroll_multiplier = 1.0f;
                }
                l->initial_click_y = !header_click ? my : -2;
            } else {
                l->initial_click_y = -2;
            }
        } else if (l->initial_click_y >= 0) {
            l->amount -= (float)(my - l->initial_click_y) * l->scroll_multiplier;
            l->initial_click_y = my;
        }
    } else {
        l->initial_click_y = -1;
    }
}

void sl_draw(ScrollList *l, Game *g, int mx, int my) {
    (void)g;
    l->mouse_x = mx;
    l->mouse_y = my;
    sl_handle_mouse(l, mx, my);
    int sb0 = l->scrollbar_x, sb1 = sb0 + 6;
    sl_bind(l);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_ALPHA_TEST);
    tex_bind("textures/gui/options_background.png");
    glBegin(GL_QUADS);
    glColor4ub(32, 32, 32, 255);
    glTexCoord2f((float)l->left / 32.0f, (float)(l->bottom + (int)l->amount) / 32.0f); glVertex2i(l->left, l->bottom);
    glTexCoord2f((float)l->right / 32.0f, (float)(l->bottom + (int)l->amount) / 32.0f); glVertex2i(l->right, l->bottom);
    glTexCoord2f((float)l->right / 32.0f, (float)(l->top + (int)l->amount) / 32.0f); glVertex2i(l->right, l->top);
    glTexCoord2f((float)l->left / 32.0f, (float)(l->top + (int)l->amount) / 32.0f); glVertex2i(l->left, l->top);
    glEnd();
    glColor4f(1, 1, 1, 1);
    glEnable(GL_ALPHA_TEST);
    int ex = sl_entry_x(l);
    if (l->draw_header) l->draw_header(l, ex, l->top + 4 - (int)l->amount);
    for (int i = 0; i < l->size; i++) {
        int ey = sl_entry_y(l, i);
        int eh = l->slot_height - 4;
        if (l->show_selection_box && l->selected == i) {
            int x0 = l->left + (l->width / 2 - l->list_width / 2), x1 = l->left + l->width / 2 + l->list_width / 2;
            gui_draw_rect(x0, ey - 2, x1, ey + eh + 2, 0xFF808080u);
            gui_draw_rect(x0 + 1, ey - 1, x1 - 1, ey + eh + 1, 0xFF000000u);
        }
        if (ey > l->bottom || ey + eh < l->top) continue;   /* hidden by overlays anyway */
        if (l->draw_entry) {
            int hovered = sl_mouse_in_bounds(l, my) && sl_index_at(l, mx, my) == i;
            l->draw_entry(l, i, ex, ey, l->list_width, eh, mx, my, hovered);
        }
    }
    glDisable(GL_DEPTH_TEST);
    overlay_background(l, 0, l->top, 255, 255);
    overlay_background(l, l->bottom, l->height, 255, 255);
    gui_draw_gradient(l->left, l->top, l->right, l->top + 4, 0xFF000000u, 0x00000000u);
    gui_draw_gradient(l->left, l->bottom - 4, l->right, l->bottom, 0x00000000u, 0xFF000000u);
    int ms = sl_max_scroll(l);
    if (ms > 0) {
        int span = l->bottom - l->top;
        int bar = span * span / sl_content_height(l);
        bar = clampi(bar, 32, span - 8);
        int by = (int)l->amount * (span - bar) / ms + l->top;
        if (by < l->top) by = l->top;
        gui_draw_rect(sb0, l->top, sb1, l->bottom, 0xFF000000u);
        gui_draw_rect(sb0, by, sb1, by + bar, 0xFF808080u);
        gui_draw_rect(sb0, by, sb1 - 1, by + bar - 1, 0xFFC0C0C0u);
    }
    glColor4f(1, 1, 1, 1);
}

/* ================================================================== GuiYesNo */
typedef struct {
    YesNoCallback cb;
    char line1[512], line2[1024], yes[128], no[128], arg[512];
    int id, delay;
    ButtonList buttons;
    int link, show_warning;          /* GuiConfirmOpenLink */
    char copy[128], warning[256];
} YesNoData;

static void yesno_init(Screen *s, Game *g) {
    (void)g;
    YesNoData *d = s->data;
    bl_clear(&d->buttons);
    if (d->link) {   /* GuiConfirmOpenLink.initGui replaces the two option buttons */
        bl_add(&d->buttons, 0, s->width / 2 - 50 - 105, s->height / 6 + 96, 100, 20, d->yes);
        bl_add(&d->buttons, 2, s->width / 2 - 50, s->height / 6 + 96, 100, 20, d->copy);
        bl_add(&d->buttons, 1, s->width / 2 - 50 + 105, s->height / 6 + 96, 100, 20, d->no);
        return;
    }
    Button *a = bl_add(&d->buttons, 0, s->width / 2 - 155, s->height / 6 + 96, 150, 20, d->yes);
    Button *b = bl_add(&d->buttons, 1, s->width / 2 - 155 + 160, s->height / 6 + 96, 150, 20, d->no);
    if (d->delay > 0) a->enabled = b->enabled = 0;
}

static void yesno_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    YesNoData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(d->line1, s->width / 2, 70, 0xFFFFFF);
    char wrapped[2048];
    font_wrap(d->line2, s->width - 50, wrapped, sizeof wrapped);
    int y = 90;
    for (char *line = wrapped; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        font_draw_centered(line, s->width / 2, y, 0xFFFFFF);
        y += FONT_HEIGHT;
        line = nl ? nl + 1 : NULL;
    }
    bl_draw(&d->buttons, mx, my);
    if (d->link && d->show_warning) font_draw_centered(d->warning, s->width / 2, 110, 0xFFCCCC);   /* GuiConfirmOpenLink */
}

static void yesno_tick(Screen *s, Game *g) {
    (void)g;
    YesNoData *d = s->data;
    if (d->delay > 0 && --d->delay == 0)
        for (int i = 0; i < d->buttons.n; i++) d->buttons.b[i].enabled = 1;
}

static void yesno_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    YesNoData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (!b) return;
    YesNoCallback cb = d->cb;
    int yes = b->id == 0, id = d->id;
    char arg[512];
    snprintf(arg, sizeof arg, "%s", d->arg);
    if (d->link && b->id == 2) plat_clipboard_set(d->line2);   /* GuiConfirmOpenLink.copyLinkToClipboard */
    cb(g, yes, id, arg);   /* may replace this screen: do not touch d afterwards */
}

static void yesno_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)chr;
    if (key == KEY_ESCAPE) { (void)s; game_display_screen(g, NULL); }
}

static void generic_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass YESNO_CLASS = {"GuiYesNo", yesno_init, yesno_draw, yesno_tick, yesno_key, yesno_mouse_down, NULL, NULL, NULL, generic_close, 1};

Screen *screen_yes_no(YesNoCallback cb, const char *line1, const char *line2, const char *yes, const char *no, int id, const char *arg, int delay) {
    YesNoData *d = xcalloc(1, sizeof *d);
    d->cb = cb;
    snprintf(d->line1, sizeof d->line1, "%s", line1 ? line1 : "");
    snprintf(d->line2, sizeof d->line2, "%s", line2 ? line2 : "");
    snprintf(d->yes, sizeof d->yes, "%s", yes ? yes : i18n("gui.yes"));
    snprintf(d->no, sizeof d->no, "%s", no ? no : i18n("gui.no"));
    snprintf(d->arg, sizeof d->arg, "%s", arg ? arg : "");
    d->id = id;
    d->delay = delay;
    return screen_new(&YESNO_CLASS, d);
}

/* GuiConfirmOpenLink(callback, link, id, trusted) */
Screen *screen_confirm_open_link(YesNoCallback cb, const char *link, int id, const char *arg, int trusted) {
    Screen *s = screen_yes_no(cb, i18n(trusted ? "chat.link.confirmTrusted" : "chat.link.confirm"), link,
                              i18n(trusted ? "chat.link.open" : "gui.yes"), i18n(trusted ? "gui.cancel" : "gui.no"), id, arg, 0);
    YesNoData *d = s->data;
    d->link = 1;
    d->show_warning = !trusted;   /* the main menu's trusted link calls disableSecurityWarning */
    snprintf(d->copy, sizeof d->copy, "%s", i18n("chat.copy"));
    snprintf(d->warning, sizeof d->warning, "%s", i18n("chat.link.warning"));
    return s;
}

/* ================================================================== panorama */
void gui_panorama_draw(Game *g, float timer) {
    static const char *const PANORAMA[6] = {
        "textures/gui/title/background/panorama_0.png", "textures/gui/title/background/panorama_1.png",
        "textures/gui/title/background/panorama_2.png", "textures/gui/title/background/panorama_3.png",
        "textures/gui/title/background/panorama_4.png", "textures/gui/title/background/panorama_5.png",
    };
    int w = g->display_width, h = g->display_height;
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    /* vanilla renders a 120 degree square view into 256x256 and shows the centre (120/256 of it per half axis) */
    double zn = 0.05, half = zn * tan(60.0 * M_PI / 180.0) * (120.0 / 128.0);
    double hx = w >= h ? half : half * (double)w / (double)h;
    double hy = h >= w ? half : half * (double)h / (double)w;
    glFrustum(-hx, hx, -hy, hy, zn, 10.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor4f(1, 1, 1, 1);
    glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
    /* GuiMainMenu.drawPanorama also does rotate(90, 0,0,1) here, but that roll only exists because everything
     * downstream of it transposes: drawPanorama renders into a 256x256 viewport, rotateAndBlurSkybox re-blits
     * that capture seven times sampling s from the screen's y axis, and renderSkybox's final blit does the same
     * (its u half-extent f3 comes from the height and its v half-extent f4 from the width). We draw straight to
     * the screen with no framebuffer capture and no blur passes, so the roll has nothing to cancel it and the
     * horizon comes out vertical. Drop it. */
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glRotatef(mh_sin(timer / 400.0f) * 25.0f + 20.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(-timer * 0.1f, 0.0f, 1.0f, 0.0f);
    for (int j = 0; j < 6; j++) {
        glPushMatrix();
        if (j == 1) glRotatef(90.0f, 0.0f, 1.0f, 0.0f);
        if (j == 2) glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        if (j == 3) glRotatef(-90.0f, 0.0f, 1.0f, 0.0f);
        if (j == 4) glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        if (j == 5) glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);
        tex_bind(PANORAMA[j]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        /* The faces are drawn with texture coordinates of exactly 0 and 1, and the panorama PNGs have no .mcmeta,
         * so TextureUtil leaves them GL_REPEAT: with GL_LINEAR the edge texel blends with the opposite edge of the
         * same face and every cube seam draws as a bright line. Vanilla never shows it because drawPanorama's
         * output goes through a 256x256 framebuffer and seven blur passes before it reaches the screen; drawing
         * straight to the screen needs the edge clamped instead. */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, SC_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, SC_CLAMP_TO_EDGE);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex3f(-1, -1, 1);
        glTexCoord2f(1, 0); glVertex3f(1, -1, 1);
        glTexCoord2f(1, 1); glVertex3f(1, 1, 1);
        glTexCoord2f(0, 1); glVertex3f(-1, 1, 1);
        glEnd();
        glPopMatrix();
    }
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glDepthMask(GL_TRUE);
    glEnable(GL_ALPHA_TEST);
    gui_begin_2d(g);
}

/* ================================================================== GuiMainMenu */
typedef struct {
    ButtonList buttons;
    char splash[256];
    float roll;
    float panorama_timer;
    int copyright_w, copyright_x;
    /* the "Old graphics card detected" notice (no OpenGL 2.0 and no shader + framebuffer support) */
    char gl_warning1[128], gl_warning2[128];
    int gl_x1, gl_y1, gl_x2, gl_y2, gl_w2;
} MainMenuData;

/* the GuiMainMenu object a sub screen returns to keeps its splash and logo roll (screen_main_menu_resume) */
static char g_menu_splash[256];
static float g_menu_roll;

/* OpenGlHelper.initializeTextures: GLContext capabilities from the driver's version and extension strings */
static int gl_has_ext(const char *exts, const char *name) {
    size_t l = strlen(name);
    for (const char *p = exts; p && (p = strstr(p, name)) != NULL; p += l)
        if ((p == exts || p[-1] == ' ') && (p[l] == ' ' || p[l] == 0)) return 1;
    return 0;
}

/* GuiMainMenu(): !OpenGL20 && !OpenGlHelper.areShadersSupported() */
static int gl_old_card(void) {
    const char *ver = (const char *)glGetString(GL_VERSION);
    const char *exts = (const char *)glGetString(GL_EXTENSIONS);
    if (!ver) return 0;
    int major = atoi(ver), minor = 0;
    const char *dot = strchr(ver, '.');
    if (dot) minor = atoi(dot + 1);
    int v = major * 10 + minor;
    int gl14 = v >= 14 || gl_has_ext(exts, "GL_EXT_blend_func_separate");
    int fbo = gl14 && (gl_has_ext(exts, "GL_ARB_framebuffer_object") || gl_has_ext(exts, "GL_EXT_framebuffer_object") || v >= 30);
    int shaders = v >= 21 || (gl_has_ext(exts, "GL_ARB_vertex_shader") && gl_has_ext(exts, "GL_ARB_fragment_shader") &&
                              gl_has_ext(exts, "GL_ARB_shader_objects"));
    return v < 20 && !(fbo && shaders);
}

static void load_splash(char *out, size_t n) {
    snprintf(out, n, "missingno");
    size_t len;
    char *text = (char *)assets_load("minecraft", "texts/splashes.txt", &len);
    if (!text) return;
    char *lines[4096];
    int count = 0;
    for (char *line = text; line && *line && count < 4096;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        while (*line == ' ' || *line == '\t') line++;
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t')) line[--l] = 0;
        if (l) lines[count++] = line;
        line = nl ? nl + 1 : NULL;
    }
    if (count > 0) {
        for (int tries = 0; tries < 16; tries++) {
            const char *pick = lines[rand() % count];
            snprintf(out, n, "%s", pick);
            /* "This message will never appear on the splash screen, isn't that weird?" hashes to 125780783 */
            if (!strstr(pick, "never appear on the splash")) break;
        }
    }
    free(text);
}

static void main_menu_init(Screen *s, Game *g) {
    (void)g;
    MainMenuData *d = s->data;
    if (!d->gl_warning1[0] && gl_old_card()) {
        snprintf(d->gl_warning1, sizeof d->gl_warning1, "%s", i18n("title.oldgl1"));
        snprintf(d->gl_warning2, sizeof d->gl_warning2, "%s", i18n("title.oldgl2"));
    }
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    if (lt) {
        if (lt->tm_mon + 1 == 12 && lt->tm_mday == 24) snprintf(d->splash, sizeof d->splash, "Merry X-mas!");
        else if (lt->tm_mon + 1 == 1 && lt->tm_mday == 1) snprintf(d->splash, sizeof d->splash, "Happy new year!");
        else if (lt->tm_mon + 1 == 10 && lt->tm_mday == 31) snprintf(d->splash, sizeof d->splash, "OOoooOOOoooo! Spooky!");
    }
    d->copyright_w = font_width("Copyright Mojang AB. Do not distribute!");
    d->copyright_x = s->width - d->copyright_w - 2;
    bl_clear(&d->buttons);
    int y = s->height / 4 + 48;
    bl_add(&d->buttons, 1, s->width / 2 - 100, y, 200, 20, i18n("menu.singleplayer"));
    bl_add(&d->buttons, 2, s->width / 2 - 100, y + 24, 200, 20, i18n("menu.multiplayer"));
    /* Forge's own main menu shrinks the Realms button to half width and puts "Mods" beside it; so does this one,
     * for the same reason - it is the only place a player can see what loaded. */
    bl_add(&d->buttons, 14, s->width / 2 - 100, y + 48, 98, 20, i18n("menu.online"))->enabled = 0;
    bl_add(&d->buttons, 6, s->width / 2 + 2, y + 48, 98, 20, "Mods");
    bl_add(&d->buttons, 0, s->width / 2 - 100, y + 72 + 12, 98, 20, i18n("menu.options"));
    bl_add(&d->buttons, 4, s->width / 2 + 2, y + 72 + 12, 98, 20, i18n("menu.quit"));
    bl_add(&d->buttons, 5, s->width / 2 - 124, y + 72 + 12, 20, 20, "");   /* GuiButtonLanguage -> GuiLanguage */
    if (d->gl_warning1[0]) {
        int w1 = font_width(d->gl_warning1), w2 = font_width(d->gl_warning2), m = w1 > w2 ? w1 : w2;
        d->gl_w2 = w2;
        d->gl_x1 = (s->width - m) / 2;
        d->gl_y1 = d->buttons.b[0].y - 24;
        d->gl_x2 = d->gl_x1 + m;
        d->gl_y2 = d->gl_y1 + 24;
    }
}

static void main_menu_draw(Screen *s, Game *g, int mx, int my, float partial) {
    MainMenuData *d = s->data;
    d->panorama_timer += partial > 0.0f ? partial : 0.05f;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    gui_panorama_draw(g, d->panorama_timer);
    int tx = s->width / 2 - 137;
    gui_draw_gradient(0, 0, s->width, s->height, 0x80FFFFFFu, 0x00FFFFFFu);
    gui_draw_gradient(0, 0, s->width, s->height, 0x00000000u, 0x80000000u);
    tex_bind("textures/gui/title/minecraft.png");
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if ((double)d->roll < 1.0e-4) {
        gui_draw_tex(tx + 0, 30, 0, 0, 99, 44);
        gui_draw_tex(tx + 99, 30, 129, 0, 27, 44);
        gui_draw_tex(tx + 99 + 26, 30, 126, 0, 3, 44);
        gui_draw_tex(tx + 99 + 26 + 3, 30, 99, 0, 26, 44);
        gui_draw_tex(tx + 155, 30, 0, 45, 155, 44);
    } else {
        gui_draw_tex(tx + 0, 30, 0, 0, 155, 44);
        gui_draw_tex(tx + 155, 30, 0, 45, 155, 44);
    }
    tex_bind("textures/gui/title/edition.png");
    gui_draw_tex_scaled(tx + 88, 67, 0.0f, 0.0f, 98, 14, 98, 14, 128.0f, 16.0f);
    glDisable(GL_BLEND);
    glPushMatrix();
    glTranslatef((float)(s->width / 2 + 90), 70.0f, 0.0f);
    glRotatef(-20.0f, 0.0f, 0.0f, 1.0f);
    double ms = fmod(plat_time() * 1000.0, 1000.0);
    float f = 1.8f - (float)fabs(mh_sin((float)(ms / 1000.0) * ((float)M_PI * 2.0f)) * 0.1f);
    f = f * 100.0f / (float)(font_width(d->splash) + 32);
    glScalef(f, f, f);
    font_draw_centered(d->splash, 0, -8, 0xFFFFFF00u);
    glPopMatrix();
    gui_draw_string("Minecraft 1.12.2", 2, s->height - 10, 0xFFFFFFFFu);
    gui_draw_string("Copyright Mojang AB. Do not distribute!", d->copyright_x, s->height - 10, 0xFFFFFFFFu);
    if (mx > d->copyright_x && mx < d->copyright_x + d->copyright_w && my > s->height - 10 && my < s->height)
        gui_draw_rect(d->copyright_x, s->height - 1, d->copyright_x + d->copyright_w, s->height, 0xFFFFFFFFu);
    if (d->gl_warning1[0]) {
        gui_draw_rect(d->gl_x1 - 2, d->gl_y1 - 2, d->gl_x2 + 2, d->gl_y2 - 1, 0x55200000u);
        gui_draw_string(d->gl_warning1, d->gl_x1, d->gl_y1, 0xFFFFFFFFu);
        gui_draw_string(d->gl_warning2, (s->width - d->gl_w2) / 2, d->buttons.b[0].y - 12, 0xFFFFFFFFu);
    }
    bl_draw(&d->buttons, mx, my);
    /* GuiButtonLanguage icon */
    Button *lang = bl_find(&d->buttons, 5);
    if (lang) {
        tex_bind("textures/gui/widgets.png");
        glColor4f(1, 1, 1, 1);
        int hov = mx >= lang->x && my >= lang->y && mx < lang->x + lang->w && my < lang->y + lang->h;
        gui_draw_tex(lang->x, lang->y, 0, 106 + (hov ? 20 : 0), lang->w, lang->h);
    }
}

#define OLDGL_LINK "https://help.mojang.com/customer/portal/articles/325948?ref=game"

/* GuiMainMenu.confirmClicked(13): open the help page on "Open in browser", then back to this menu */
static void oldgl_link_confirmed(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    if (yes) plat_open_url(OLDGL_LINK);
    game_display_screen(g, screen_main_menu_resume());
}

static void main_menu_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    MainMenuData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (!b && d->gl_warning1[0] && x >= d->gl_x1 && x <= d->gl_x2 && y >= d->gl_y1 && y <= d->gl_y2) {
        game_display_screen(g, screen_confirm_open_link(oldgl_link_confirmed, OLDGL_LINK, 13, "", 1));
        return;
    }
    if (!b) {
        /* clicking the copyright line shows the credits without the poem (GuiWinGame(false, doNothing)) */
        if (x > d->copyright_x && x < d->copyright_x + d->copyright_w && y > s->height - 10 && y < s->height)
            game_display_screen(g, screen_win_game(0, NULL));
        return;
    }
    switch (b->id) {
    case 0: game_display_screen(g, screen_options(s)); return;
    case 1: game_display_screen(g, screen_world_select()); return;
    case 2: game_display_screen(g, screen_multiplayer(NULL)); return;
    case 4: g->running = 0; return;
    case 5: game_display_screen(g, screen_language(s)); return;
    case 6: game_display_screen(g, screen_mod_list()); return;
    default: return;
    }
}

static void noop_key(Screen *s, Game *g, int key, uint32_t chr) { (void)s; (void)g; (void)key; (void)chr; }

const ScreenClass MAIN_MENU_CLASS = {"GuiMainMenu", main_menu_init, main_menu_draw, NULL, noop_key, main_menu_mouse_down, NULL, NULL, NULL, generic_close, 0};

/* Minecraft.displayGuiScreen(GuiMainMenu / GuiMultiplayer): debug info off, chat lines and sent history cleared */
void gui_menu_displayed(Game *g) {
    g_options.show_debug_info = 0;
    gui_chat_clear(g, 1);
}

Screen *screen_main_menu(void) {
    MainMenuData *d = xcalloc(1, sizeof *d);
    load_splash(d->splash, sizeof d->splash);
    d->roll = (float)rand() / ((float)RAND_MAX + 1.0f);
    snprintf(g_menu_splash, sizeof g_menu_splash, "%s", d->splash);
    g_menu_roll = d->roll;
    gui_menu_displayed(&g_game);
    return screen_new(&MAIN_MENU_CLASS, d);
}

/* back to the GuiMainMenu a sub screen was opened from: the same splash and logo */
Screen *screen_main_menu_resume(void) {
    if (!g_menu_splash[0]) return screen_main_menu();
    MainMenuData *d = xcalloc(1, sizeof *d);
    snprintf(d->splash, sizeof d->splash, "%s", g_menu_splash);
    d->roll = g_menu_roll;
    gui_menu_displayed(&g_game);
    return screen_new(&MAIN_MENU_CLASS, d);
}

/* ================================================================== GuiModList
 * Forge puts a "Mods" button on the main menu and a list behind it, and it is right to: a mod that loads
 * invisibly cannot be told apart from one that failed, which is the single most common "my mods are gone"
 * report. This is that screen for both halves of SlopCraft's modding at once - the Lua mods of mods.c, loaded
 * and failed, and the jars the optional Forge layer loaded (nothing at all in a build without it) - and when
 * there is nothing to list it says where the directory is rather than showing an empty box. */
#define MOD_LIST_MAX 128

typedef struct {
    char title[192];        /* "Example Mod 1.0.0" */
    char source[192];       /* "Lua  -  examplemod" / "Forge  -  hellomod.jar" */
    char detail[320];       /* the description, or why it did not load */
    int ok;                 /* 0: it is in the list because it failed */
    char forge_id[96];      /* a loaded Forge mod's id, "" otherwise */
    int config;             /* it has a config screen (FML's IModGuiFactory.hasConfigGui) */
} ModListEntry;

typedef struct {
    ButtonList buttons;
    ScrollList list;
    ModListEntry entries[MOD_LIST_MAX];
    int count;
    int loaded, failed;
    int filled;             /* laid out once: a resize keeps the pick */
} ModListData;

static ModListEntry *mod_list_add(ModListData *d) {
    if (d->count >= MOD_LIST_MAX) return NULL;
    ModListEntry *e = &d->entries[d->count++];
    memset(e, 0, sizeof *e);
    e->ok = 1;
    return e;
}

/* Host.modList packs a mod into one line of tab separated fields; field n of it, or "" */
static void forge_field(const char *line, int n, char *out, size_t len) {
    out[0] = 0;
    for (const char *p = line; p; ) {
        const char *tab = strchr(p, '\t');
        size_t l = tab ? (size_t)(tab - p) : strlen(p);
        if (n-- == 0) {
            if (l >= len) l = len - 1;
            memcpy(out, p, l);
            out[l] = 0;
            return;
        }
        p = tab ? tab + 1 : NULL;
    }
}

static void mod_list_fill(ModListData *d) {
    d->count = d->loaded = d->failed = 0;

    for (int i = 0; i < mods_count(); i++) {
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        snprintf(e->title, sizeof e->title, "%s %s", mods_name_at(i), mods_version_at(i));
        snprintf(e->source, sizeof e->source, "Lua  -  %s", mods_id_at(i));
        snprintf(e->detail, sizeof e->detail, "%s", mods_desc_at(i));
        d->loaded++;
    }
    for (int i = 0; i < mods_failed_count(); i++) {
        const char *reason = NULL;
        const char *id = mods_failed_at(i, &reason);
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        e->ok = 0;
        snprintf(e->title, sizeof e->title, "%s", id ? id : "?");
        snprintf(e->source, sizeof e->source, "Lua  -  did not load");
        snprintf(e->detail, sizeof e->detail, "%s", reason ? reason : "");
        d->failed++;
    }
    /* the Forge layer: nothing in a build without it, since forge_mod_count() is then an inline 0 */
    for (int i = 0; i < forge_mod_count(); i++) {
        const char *line = forge_mod_line(i);
        char id[96], name[128], version[64], desc[256], state[192], file[128];
        if (!line) break;
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        forge_field(line, 0, id, sizeof id);
        forge_field(line, 1, name, sizeof name);
        forge_field(line, 2, version, sizeof version);
        forge_field(line, 4, desc, sizeof desc);
        forge_field(line, 6, state, sizeof state);
        forge_field(line, 7, file, sizeof file);
        e->ok = !strcmp(state, "loaded");
        snprintf(e->title, sizeof e->title, "%s %s", name[0] ? name : id, version);
        snprintf(e->source, sizeof e->source, "Forge  -  %s", file[0] ? file : id);
        if (e->ok) snprintf(e->detail, sizeof e->detail, "%s", desc);
        else snprintf(e->detail, sizeof e->detail, "%s", state);
        if (e->ok) {
            snprintf(e->forge_id, sizeof e->forge_id, "%s", id);
            e->config = forge_mod_config(id, 0);
        }
        if (e->ok) d->loaded++; else d->failed++;
    }
    /* Every .jar the Forge layer did not claim. In a build with no layer that is all of them, and in a build
     * with one it is the jars that were there when the JVM or the shim jar was not - either way the file is in
     * the player's mods folder and has to be on this screen with the reason, not only in the log. */
    for (int i = 0; i < mods_jar_count(); i++) {
        const char *file = mods_jar_at(i);
        const char *why = forge_status();
        ModListEntry *e;
        int claimed = 0;
        if (!file || !why) continue;
        for (int k = 0; k < forge_mod_count(); k++) {
            char f[128];
            forge_field(forge_mod_line(k), 7, f, sizeof f);
            if (!strcmp(f, file)) { claimed = 1; break; }
        }
        if (claimed) continue;
        e = mod_list_add(d);
        if (!e) break;
        e->ok = 0;
        snprintf(e->title, sizeof e->title, "%s", file);
        snprintf(e->source, sizeof e->source, "Forge  -  not loaded");
        snprintf(e->detail, sizeof e->detail, "%s", why);
        d->failed++;
    }
    d->list.size = d->count;
}

static void mod_list_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    ModListData *d = l->ctx;
    ModListEntry *e = &d->entries[index];
    /* a description is free text out of a manifest, so it is cut to the list rather than drawn over the scrollbar */
    char title[192], source[192], detail[323];
    int room = l->list_width - 8;
    font_trim(e->title, room, title, (int)sizeof title);
    font_trim(e->source, room, source, (int)sizeof source);
    font_trim(e->detail, room - font_width("..."), detail, (int)sizeof detail - 3);
    if (strcmp(detail, e->detail)) strcat(detail, "...");   /* GuiScreen.trimStringToWidth + "..." */
    font_draw(title, (float)(x + 3), (float)(y + 1), e->ok ? 0xFFFFFF : 0xFF5555);
    font_draw(source, (float)(x + 3), (float)(y + FONT_HEIGHT + 3), 0x808080);
    font_draw(detail, (float)(x + 3), (float)(y + 2 * FONT_HEIGHT + 5), e->ok ? 0x808080 : 0xCC7777);
}

/* Config is there for a picked Forge mod that has a config screen */
static void mod_list_update_buttons(ModListData *d) {
    Button *b = bl_find(&d->buttons, 2);
    int i = d->list.selected;
    if (b) b->enabled = i >= 0 && i < d->count && d->entries[i].config;
}

static void mod_list_init(Screen *s, Game *g) {
    (void)g;
    ModListData *d = s->data;
    float amount = d->list.amount;
    int selected = d->filled ? d->list.selected : -1;
    sl_init(&d->list, s->width, s->height, 32, s->height - 56, 40, 300, s->width / 2 + 160);
    d->list.ctx = d;
    d->list.draw_entry = mod_list_draw_entry;
    d->list.amount = amount;
    mod_list_fill(d);
    d->filled = 1;
    /* a mod is picked to open its config screen, as on FML's list */
    d->list.selected = selected < d->count ? selected : -1;
    d->list.show_selection_box = 1;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 1, s->width / 2 - 154, s->height - 28, 100, 20, "Open mods folder");
    bl_add(&d->buttons, 2, s->width / 2 - 50, s->height - 28, 100, 20, "Config");
    bl_add(&d->buttons, 0, s->width / 2 + 54, s->height - 28, 100, 20, i18n("gui.done"));
    mod_list_update_buttons(d);
}

static void mod_list_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ModListData *d = s->data;
    char title[128];
    sl_draw(&d->list, g, mx, my);
    if (d->failed) snprintf(title, sizeof title, "Mods (%d loaded, %d failed)", d->loaded, d->failed);
    else snprintf(title, sizeof title, "Mods (%d)", d->loaded);
    font_draw_centered(title, s->width / 2, 16, 0xFFFFFF);
    if (!d->count) {
        char line[1200];
        font_draw_centered("No mods are loaded.", s->width / 2, s->height / 2 - 20, 0xFFFFFF);
        snprintf(line, sizeof line, "%s/mods", g->game_dir);
        font_draw_centered(line, s->width / 2, s->height / 2 - 4, 0xA0A0A0);
        font_draw_centered("Put a mod directory or .zip there for the Lua API, or a .jar for the Forge layer,",
                           s->width / 2, s->height / 2 + 12, 0x808080);
        font_draw_centered("then restart the game. Examples: docs/examples/mods in the source tree.",
                           s->width / 2, s->height / 2 + 24, 0x808080);
    }
    bl_draw(&d->buttons, mx, my);
}

static void mod_list_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ModListData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (!b) {
        int i = button == 0 && sl_mouse_in_bounds(&d->list, y) ? sl_index_at(&d->list, x, y) : -1;
        if (i >= 0 && i < d->count) {
            d->list.selected = i;
            mod_list_update_buttons(d);
        }
        return;
    }
    if (b->id == 0) { game_display_screen(g, screen_main_menu_resume()); return; }
    if (b->id == 2) {
        int i = d->list.selected;
        if (i >= 0 && i < d->count && d->entries[i].config) forge_mod_config(d->entries[i].forge_id, 1);
        return;
    }
    if (b->id == 1) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%s/mods", g->game_dir);
        dir_create_all(dir);          /* the point of the button is that it exists afterwards */
        plat_open_url(dir);
    }
}

static void mod_list_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    ModListData *d = s->data;
    sl_wheel(&d->list, delta);
}

static void mod_list_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, screen_main_menu_resume());
}

const ScreenClass MOD_LIST_CLASS = {"GuiModList", mod_list_init, mod_list_draw, NULL, mod_list_key,
                                    mod_list_mouse_down, NULL, NULL, mod_list_wheel, generic_close, 0};

Screen *screen_mod_list(void) {
    return screen_new(&MOD_LIST_CLASS, xcalloc(1, sizeof(ModListData)));
}

/* ================================================================== GuiWorldSelection */
typedef struct {
    char folder[256];
    char name[128];
    int64_t last_played;
    int game_type, hardcore, cheats;
    char version_name[64];
    int version_id;
    int storage_version;
    int valid;
    Texture icon;               /* GuiListWorldSelectionEntry.icon, from <savedir>/icon.png */
    int has_icon;
} WorldEntry;

typedef struct {
    ButtonList buttons;
    ScrollList list;
    WorldEntry *entries;
    int count;
    double last_click_time;
    char tooltip[512];
} WorldSelectData;

static int world_entry_cmp(const void *a, const void *b) {
    const WorldEntry *x = a, *y = b;
    if (x->valid != y->valid) return x->valid ? -1 : 1;
    if (x->last_played < y->last_played) return 1;
    if (x->last_played > y->last_played) return -1;
    return strcmp(x->folder, y->folder);
}

/* GuiListWorldSelectionEntry.loadServerIcon: <savedir>/icon.png, accepted only at 64x64 */
static void world_entry_load_icon(WorldEntry *e, const char *dir) {
    char path[1600];
    snprintf(path, sizeof path, "%s/icon.png", dir);
    size_t len;
    uint8_t *png = file_read(path, &len);
    if (!png) return;
    int w, h;
    uint8_t *rgba = png_decode(png, len, &w, &h);
    free(png);
    if (!rgba) return;
    if (w == 64 && h == 64) {
        e->icon = tex_create(rgba, w, h, 0, 1);
        e->has_icon = 1;
    } else {
        log_warn("Invalid icon for world %s", e->folder);
    }
    free(rgba);
}

static void world_entries_free(WorldSelectData *d) {
    for (int i = 0; i < d->count; i++)
        if (d->entries[i].has_icon) glDeleteTextures(1, &d->entries[i].icon.id);
    free(d->entries);
    d->entries = NULL;
    d->count = 0;
}

static void world_select_refresh(WorldSelectData *d, Game *g) {
    world_entries_free(d);
    d->entries = NULL;
    d->count = 0;
    char saves[1200];
    snprintf(saves, sizeof saves, "%s/saves", g->game_dir);
    DirName *dirs;
    int n = dir_list_subdirs(saves, &dirs);
    if (n > 0) d->entries = xcalloc((size_t)n, sizeof(WorldEntry));
    for (int i = 0; i < n; i++) {
        char dir[1500], level[1600];
        snprintf(dir, sizeof dir, "%s/%s", saves, dirs[i].name);
        snprintf(level, sizeof level, "%s/level.dat", dir);
        char level_old[1600];
        snprintf(level_old, sizeof level_old, "%s/level.dat_old", dir);
        if (!file_exists(level) && !file_exists(level_old)) continue;   /* not a world folder */
        WorldEntry *e = &d->entries[d->count++];
        memset(e, 0, sizeof *e);
        snprintf(e->folder, sizeof e->folder, "%s", dirs[i].name);
        WorldInfo info;
        memset(&info, 0, sizeof info);
        if (world_load_info(dir, &info)) {
            e->valid = 1;
            snprintf(e->name, sizeof e->name, "%s", info.level_name);
            e->game_type = info.game_type;
            e->hardcore = info.hardcore;
            e->cheats = info.allow_commands;
            Nbt *data = info.raw ? nbt_get(info.raw, "Data") : NULL;
            e->last_played = data ? nbt_int(data, "LastPlayed", 0) : 0;
            e->storage_version = data ? (int)nbt_int(data, "version", 0) : 0;
            Nbt *ver = data ? nbt_get(data, "Version") : NULL;
            e->version_id = ver ? (int)nbt_int(ver, "Id", 0) : 0;
            snprintf(e->version_name, sizeof e->version_name, "%s", ver ? nbt_string(ver, "Name", "") : "");
            nbt_free(info.raw);
            /* AnvilSaveConverter.getSaveList lists only McRegion (19132, shown as "must be converted") and Anvil
             * (19133) worlds */
            if (e->storage_version != 19132 && e->storage_version != 19133) { d->count--; continue; }
        } else {
            snprintf(e->name, sizeof e->name, "%s", dirs[i].name);
        }
        world_entry_load_icon(e, dir);
    }
    free(dirs);
    if (d->count > 1) qsort(d->entries, (size_t)d->count, sizeof(WorldEntry), world_entry_cmp);
    d->list.size = d->count;
    if (d->list.selected >= d->count) d->list.selected = -1;
}

static void world_select_update_buttons(WorldSelectData *d) {
    int sel = d->list.selected >= 0 && d->list.selected < d->count;
    int valid = sel && d->entries[d->list.selected].valid;
    Button *b;
    if ((b = bl_find(&d->buttons, 1))) b->enabled = valid;
    if ((b = bl_find(&d->buttons, 2))) b->enabled = sel;
    if ((b = bl_find(&d->buttons, 4))) b->enabled = valid;
    if ((b = bl_find(&d->buttons, 5))) b->enabled = valid;
}

static void format_date(int64_t millis, char *out, size_t n) {
    time_t t = (time_t)(millis / 1000);
    struct tm *lt = localtime(&t);
    if (!lt) { snprintf(out, n, "?"); return; }
    int hour = lt->tm_hour % 12;
    if (hour == 0) hour = 12;
    snprintf(out, n, "%d/%d/%02d %d:%02d %s", lt->tm_mon + 1, lt->tm_mday, lt->tm_year % 100, hour, lt->tm_min, lt->tm_hour < 12 ? "AM" : "PM");
}

static void world_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)w; (void)h; (void)my;
    WorldSelectData *d = l->ctx;
    WorldEntry *e = &d->entries[index];
    char name[256], line2[512], line3[512], date[64];
    if (e->name[0]) snprintf(name, sizeof name, "%s", e->name);
    else snprintf(name, sizeof name, "%s %d", i18n("selectWorld.world"), index + 1);
    if (!e->valid) {
        snprintf(line2, sizeof line2, "%s", e->folder);
        snprintf(line3, sizeof line3, STR_ESCAPE "cUnreadable world (level.dat is corrupted)");
    } else {
        format_date(e->last_played, date, sizeof date);
        snprintf(line2, sizeof line2, "%s (%s)", e->folder, date);
        if (e->storage_version != 19133) {
            snprintf(line3, sizeof line3, "%s ", i18n("selectWorld.conversion"));
        } else {
            static const char *const modes[4] = {"gameMode.survival", "gameMode.creative", "gameMode.adventure", "gameMode.spectator"};
            snprintf(line3, sizeof line3, "%s", i18n(modes[e->game_type & 3]));
            if (e->hardcore) snprintf(line3, sizeof line3, STR_ESCAPE "4%s" STR_ESCAPE "r", i18n("gameMode.hardcore"));
            if (e->cheats) { size_t k = strlen(line3); snprintf(line3 + k, sizeof line3 - k, ", %s", i18n("selectWorld.cheats")); }
            const char *vn = e->version_name[0] ? e->version_name : i18n("selectWorld.versionUnknown");
            size_t k = strlen(line3);
            /* WorldSummary.markVersionInList() is askToOpenWorld(), i.e. versionId > 1343: only a world from a
             * NEWER version is marked. An older one draws plainly, so vanilla's italic branch is dead in 1.12.2. */
            if (e->version_id > 1343)
                snprintf(line3 + k, sizeof line3 - k, ", %s " STR_ESCAPE "c%s" STR_ESCAPE "r", i18n("selectWorld.version"), vn);
            else
                snprintf(line3 + k, sizeof line3 - k, ", %s %s", i18n("selectWorld.version"), vn);
        }
    }
    font_draw(name, (float)(x + 32 + 3), (float)(y + 1), e->valid ? 0xFFFFFF : 0x808080);
    font_draw(line2, (float)(x + 32 + 3), (float)(y + FONT_HEIGHT + 3), 0x808080);
    font_draw(line3, (float)(x + 32 + 3), (float)(y + FONT_HEIGHT + FONT_HEIGHT + 3), 0x808080);
    glColor4f(1, 1, 1, 1);
    /* GuiListWorldSelectionEntry.drawEntry: bindTexture(icon != null ? iconLocation : ICON_MISSING) */
    if (e->has_icon) glBindTexture(GL_TEXTURE_2D, e->icon.id);
    else tex_bind("textures/misc/unknown_server.png");
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gui_draw_tex_scaled(x, y, 0.0f, 0.0f, 32, 32, 32, 32, 32.0f, 32.0f);
    glDisable(GL_BLEND);
    if (hovered && e->valid) {
        tex_bind("textures/gui/world_selection.png");
        gui_draw_rect(x, y, x + 32, y + 32, 0xA0909090u);
        glColor4f(1, 1, 1, 1);
        int rel = mx - x;
        int v = rel < 32 ? 32 : 0;
        tex_bind("textures/gui/world_selection.png");
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        /* GuiListWorldSelectionEntry.drawEntry: markVersionInList() is versionId > 1343, so only a world from a
         * newer version gets the warning overlay. The snapshot (64.0f) branch is dead in 1.12.2. */
        if (e->version_id > 1343) {
            gui_draw_tex_scaled(x, y, 32.0f, (float)v, 32, 32, 32, 32, 256.0f, 256.0f);
            gui_draw_tex_scaled(x, y, 96.0f, (float)v, 32, 32, 32, 32, 256.0f, 256.0f);
            if (rel < 32) snprintf(d->tooltip, sizeof d->tooltip, STR_ESCAPE "c%s\n" STR_ESCAPE "c%s", i18n("selectWorld.tooltip.fromNewerVersion1"), i18n("selectWorld.tooltip.fromNewerVersion2"));
        } else {
            gui_draw_tex_scaled(x, y, 0.0f, (float)v, 32, 32, 32, 32, 256.0f, 256.0f);
        }
        glDisable(GL_BLEND);
    }
}

static void world_select_join(Game *g, const WorldEntry *e);

static void world_version_confirm(Game *g, int yes, int id, const char *folder) {
    (void)id;
    if (yes) {
        gui_play_click();
        if (!game_load_world(g, folder)) game_display_screen(g, screen_world_select());
    } else {
        game_display_screen(g, screen_world_select());
    }
}

static void world_select_join(Game *g, const WorldEntry *e) {
    if (!e->valid) return;
    if (e->version_id > 1343) {
        char warn[512];
        snprintf(warn, sizeof warn, "%s", i18n_fmt("selectWorld.versionWarning", e->version_name));
        game_display_screen(g, screen_yes_no(world_version_confirm, i18n("selectWorld.versionQuestion"), warn,
                                             i18n("selectWorld.versionJoinButton"), i18n("gui.cancel"), 0, e->folder, 0));
        return;
    }
    char folder[256];
    snprintf(folder, sizeof folder, "%s", e->folder);
    gui_play_click();
    game_display_screen(g, screen_loading(i18n("menu.loadingLevel")));
    if (!game_load_world(g, folder)) {
        log_warn("could not load world %s", folder);
        /* GuiListWorldSelection: GuiErrorScreen("selectWorld.unable_to_load", reason) */
        char msg[400];
        snprintf(msg, sizeof msg, "Could not read level.dat of %s", folder);
        game_display_screen(g, screen_error(i18n("selectWorld.unable_to_load"), msg));
    }
}

static void world_delete_confirm(Game *g, int yes, int id, const char *folder) {
    (void)id;
    if (yes && folder[0]) {
        char dir[1400];
        snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
        if (!dir_delete_tree(dir)) log_warn("could not fully delete world folder %s", dir);
    }
    game_display_screen(g, screen_world_select());
}

Screen *screen_world_edit(const char *folder);
Screen *screen_create_world_copy(const char *folder);

static void world_select_init(Screen *s, Game *g) {
    WorldSelectData *d = s->data;
    int sel = d->list.size ? d->list.selected : -1;
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 64, 36, 220 + 50, s->width / 2 + 124 + 20);
    d->list.ctx = d;
    d->list.draw_entry = world_draw_entry;
    d->list.selected = sel;
    d->list.amount = amount;
    world_select_refresh(d, g);
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 1, s->width / 2 - 154, s->height - 52, 150, 20, i18n("selectWorld.select"));
    bl_add(&d->buttons, 3, s->width / 2 + 4, s->height - 52, 150, 20, i18n("selectWorld.create"));
    bl_add(&d->buttons, 4, s->width / 2 - 154, s->height - 28, 72, 20, i18n("selectWorld.edit"));
    bl_add(&d->buttons, 2, s->width / 2 - 76, s->height - 28, 72, 20, i18n("selectWorld.delete"));
    bl_add(&d->buttons, 5, s->width / 2 + 4, s->height - 28, 72, 20, i18n("selectWorld.recreate"));
    bl_add(&d->buttons, 0, s->width / 2 + 82, s->height - 28, 72, 20, i18n("gui.cancel"));
    world_select_update_buttons(d);
}

static void world_select_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    WorldSelectData *d = s->data;
    d->tooltip[0] = 0;
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("selectWorld.title"), s->width / 2, 20, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
    if (d->tooltip[0]) {
        const char *lines[2];
        char *nl = strchr(d->tooltip, '\n');
        lines[0] = d->tooltip;
        int n = 1;
        if (nl) { *nl = 0; lines[1] = nl + 1; n = 2; }
        gui_draw_tooltip(g, lines, n, mx, my);
    }
}

static void world_select_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    WorldSelectData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (b) {
        const WorldEntry *e = d->list.selected >= 0 && d->list.selected < d->count ? &d->entries[d->list.selected] : NULL;
        switch (b->id) {
        case 0: game_display_screen(g, screen_main_menu_resume()); return;   /* prevScreen */
        case 1: if (e) world_select_join(g, e); return;
        case 3: game_display_screen(g, screen_create_world()); return;
        case 2:
            if (e) {
                char line2[512];
                snprintf(line2, sizeof line2, "'%s' %s", e->name, i18n("selectWorld.deleteWarning"));
                game_display_screen(g, screen_yes_no(world_delete_confirm, i18n("selectWorld.deleteQuestion"), line2,
                                                     i18n("selectWorld.deleteButton"), i18n("gui.cancel"), 0, e->folder, 0));
            }
            return;
        case 4: if (e) game_display_screen(g, screen_world_edit(e->folder)); return;
        case 5: if (e) game_display_screen(g, screen_create_world_copy(e->folder)); return;
        default: return;
        }
    }
    /* GuiListExtended.mouseClicked -> GuiListWorldSelectionEntry.mousePressed */
    if (button != 0) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0) {
            int relx = x - sl_entry_x(l);
            l->selected = idx;
            world_select_update_buttons(d);
            double now = plat_time();
            if (relx <= 32 && relx < 32) {
                l->enabled = 0;
                world_select_join(g, &d->entries[idx]);
                return;
            }
            if (now - d->last_click_time < 0.25) {
                l->enabled = 0;
                world_select_join(g, &d->entries[idx]);
                return;
            }
            d->last_click_time = now;
        }
    }
}

static void world_select_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    WorldSelectData *d = s->data;
    if (button == 0) d->list.enabled = 1;
}

static void world_select_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    WorldSelectData *d = s->data;
    sl_wheel(&d->list, delta);
}

static void world_select_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

static void world_select_close(Screen *s, Game *g) {
    (void)g;
    WorldSelectData *d = s->data;
    if (d) world_entries_free(d);
    free(d);
    s->data = NULL;
}

const ScreenClass WORLD_SELECT_CLASS = {"GuiWorldSelection", world_select_init, world_select_draw, NULL, world_select_key,
                                        world_select_mouse_down, world_select_mouse_up, NULL, world_select_wheel, world_select_close, 1};

Screen *screen_world_select(void) {
    WorldSelectData *d = xcalloc(1, sizeof *d);
    d->list.selected = -1;
    return screen_new(&WORLD_SELECT_CLASS, d);
}

/* ---- GuiWorldEdit ---- */
typedef struct {
    ButtonList buttons;
    TextField name;
    char folder[256];
    int inited;
} WorldEditData;

static void world_edit_init(Screen *s, Game *g) {
    WorldEditData *d = s->data;
    char dir[1400], icon[1500];
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, d->folder);
    snprintf(icon, sizeof icon, "%s/icon.png", dir);
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 3, s->width / 2 - 100, s->height / 4 + 24 + 12, 200, 20, i18n("selectWorld.edit.resetIcon"))->enabled = file_exists(icon);
    bl_add(&d->buttons, 4, s->width / 2 - 100, s->height / 4 + 48 + 12, 200, 20, i18n("selectWorld.edit.openFolder"));
    bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 96 + 12, 200, 20, i18n("selectWorld.edit.save"));
    bl_add(&d->buttons, 1, s->width / 2 - 100, s->height / 4 + 120 + 12, 200, 20, i18n("gui.cancel"));
    /* initGui reads the name from level.dat every time (a resize drops what was typed) */
    char text[256] = "";
    WorldInfo info;
    if (world_load_info(dir, &info)) { snprintf(text, sizeof text, "%s", info.level_name); nbt_free(info.raw); }
    textfield_init(&d->name, s->width / 2 - 100, 60, 200, 20, 32);
    d->name.focused = 1;
    textfield_set(&d->name, text);
    d->inited = 1;
}

static void world_edit_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    WorldEditData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("selectWorld.edit.title"), s->width / 2, 20, 0xFFFFFF);
    gui_draw_string(i18n("selectWorld.enterName"), s->width / 2 - 100, 47, 0xA0A0A0);
    textfield_draw(&d->name);
    bl_draw(&d->buttons, mx, my);
}

static void world_edit_tick(Screen *s, Game *g) { (void)g; textfield_tick(&((WorldEditData *)s->data)->name); }

static void world_edit_save(Game *g, WorldEditData *d) {
    char path[1500], trimmed[256];
    snprintf(trimmed, sizeof trimmed, "%s", d->name.text);
    char *p = trimmed;
    while (*p == ' ') p++;
    size_t l = strlen(p);
    while (l && p[l - 1] == ' ') p[--l] = 0;
    snprintf(path, sizeof path, "%s/saves/%s/level.dat", g->game_dir, d->folder);
    Nbt *root = nbt_load_gzip(path);
    Nbt *data = root ? nbt_get(root, "Data") : NULL;
    if (data) {
        nbt_set_string(data, "LevelName", p);
        nbt_save_gzip(path, root);
    }
    nbt_free(root);
}

static void world_edit_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    WorldEditData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (b) {
        if (b->id == 1) { game_display_screen(g, screen_world_select()); return; }
        if (b->id == 0) { world_edit_save(g, d); game_display_screen(g, screen_world_select()); return; }
        if (b->id == 3) {
            char icon[1500];
            snprintf(icon, sizeof icon, "%s/saves/%s/icon.png", g->game_dir, d->folder);
            remove(icon);
            b->enabled = 0;
        }
        if (b->id == 4) {   /* OpenGlHelper.openFile(the world folder) */
            char dir[1400];
            snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, d->folder);
            plat_open_url(dir);
        }
        return;
    }
    textfield_click(&d->name, x, y, button);
}

static void world_edit_key(Screen *s, Game *g, int key, uint32_t chr) {
    WorldEditData *d = s->data;
    textfield_key(&d->name, key, chr);
    char t[256];
    snprintf(t, sizeof t, "%s", d->name.text);
    int nonblank = 0;
    for (char *p = t; *p; p++) if (*p != ' ') nonblank = 1;
    Button *save = bl_find(&d->buttons, 0);
    if (save) save->enabled = nonblank;
    if ((key == KEY_RETURN) && save && save->enabled) { world_edit_save(g, d); game_display_screen(g, screen_world_select()); }
}

static const ScreenClass WORLD_EDIT_CLASS = {"GuiWorldEdit", world_edit_init, world_edit_draw, world_edit_tick, world_edit_key,
                                             world_edit_mouse_down, NULL, NULL, NULL, generic_close, 1};

Screen *screen_world_edit(const char *folder) {
    WorldEditData *d = xcalloc(1, sizeof *d);
    snprintf(d->folder, sizeof d->folder, "%s", folder);
    return screen_new(&WORLD_EDIT_CLASS, d);
}

/* ================================================================== GuiCreateWorld */
/* WorldType.WORLD_TYPES in creation order. "default_1_1" is not creatable (canBeCreated) and is left out;
 * debug_all_block_states is only reachable while shift is held (GuiCreateWorld.canSelectCurWorldType). */
static const char *const WORLD_TYPES[] = {"default", "flat", "largeBiomes", "amplified", "customized", "debug_all_block_states"};
#define N_WORLD_TYPES 6
#define WT_IDX_FLAT 1
#define WT_IDX_CUSTOMIZED 4
#define WT_IDX_DEBUG 5

typedef struct {
    ButtonList buttons;
    TextField name_field, seed_field;
    char save_dir[256];
    char game_mode[16], saved_game_mode[16];
    int structures, allow_cheats, cheats_set_by_user, bonus_chest, hardcore, already_generated, more_options;
    int type_index;
    char world_name[256], world_seed[256];
    char desc1[256], desc2[256];
    char generator_options[4096];   /* GuiCreateWorld.chunkProviderSettingsJson */
    int inited;
} CreateWorldData;

/* GuiCreateWorld survives a trip to the flat / customize editors (screens are freed when replaced) */
static CreateWorldData g_create_world;

void gui_create_world_set_options(const char *options) {
    snprintf(g_create_world.generator_options, sizeof g_create_world.generator_options, "%s", options ? options : "");
}

const char *gui_create_world_options(void) { return g_create_world.generator_options; }

static const char ILLEGAL_FILE_CHARS[] = {'/', '\n', '\r', '\t', '\0', '\f', '`', '?', '*', '\\', '<', '>', '|', '"', ':'};

static void calc_save_dir(CreateWorldData *d, Game *g) {
    char name[256];
    const char *src = d->name_field.text;
    while (*src == ' ' || *src == '\t') src++;
    snprintf(name, sizeof name, "%s", src);
    size_t l = strlen(name);
    while (l && (name[l - 1] == ' ' || name[l - 1] == '\t')) name[--l] = 0;
    for (char *p = name; *p; p++)
        for (size_t k = 1; k < sizeof ILLEGAL_FILE_CHARS; k++) if (*p == ILLEGAL_FILE_CHARS[k]) *p = '_';
    if (!name[0]) snprintf(name, sizeof name, "World");
    /* getUncollidingSaveDirName */
    for (char *p = name; *p; p++) if (*p == '.' || *p == '/' || *p == '"') *p = '_';
    static const char *const DISALLOWED[] = {"CON", "COM", "PRN", "AUX", "CLOCK$", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
                                             "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    for (size_t i = 0; i < sizeof DISALLOWED / sizeof DISALLOWED[0]; i++) {
        int eq = strlen(name) == strlen(DISALLOWED[i]);
        for (size_t k = 0; eq && name[k]; k++) if (toupper((unsigned char)name[k]) != DISALLOWED[i][k]) eq = 0;
        if (eq) { char t[256]; snprintf(t, sizeof t, "_%s_", name); snprintf(name, sizeof name, "%s", t); }
    }
    for (;;) {
        char dir[1500];
        snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, name);
        WorldInfo info;
        int exists = world_load_info(dir, &info);
        if (exists) nbt_free(info.raw);
        /* deviation: an existing folder without a readable level.dat is also avoided so it never gets overwritten */
        if (!exists && !file_exists(dir)) break;
        size_t n = strlen(name);
        if (n + 1 >= sizeof name) break;
        name[n] = '-';
        name[n + 1] = 0;
    }
    snprintf(d->save_dir, sizeof d->save_dir, "%s", name);
}

static void cw_update_display(CreateWorldData *d) {
    char key[128];
    Button *b;
    snprintf(key, sizeof key, "selectWorld.gameMode.%s", d->game_mode);
    if ((b = bl_find(&d->buttons, 2))) snprintf(b->label, sizeof b->label, "%s: %s", i18n("selectWorld.gameMode"), i18n(key));
    snprintf(key, sizeof key, "selectWorld.gameMode.%s.line1", d->game_mode);
    snprintf(d->desc1, sizeof d->desc1, "%s", i18n(key));
    snprintf(key, sizeof key, "selectWorld.gameMode.%s.line2", d->game_mode);
    snprintf(d->desc2, sizeof d->desc2, "%s", i18n(key));
    if ((b = bl_find(&d->buttons, 4))) snprintf(b->label, sizeof b->label, "%s %s", i18n("selectWorld.mapFeatures"), i18n(d->structures ? "options.on" : "options.off"));
    if ((b = bl_find(&d->buttons, 7))) snprintf(b->label, sizeof b->label, "%s %s", i18n("selectWorld.bonusItems"), i18n(d->bonus_chest && !d->hardcore ? "options.on" : "options.off"));
    snprintf(key, sizeof key, "generator.%s", WORLD_TYPES[d->type_index]);
    if ((b = bl_find(&d->buttons, 5))) snprintf(b->label, sizeof b->label, "%s %s", i18n("selectWorld.mapType"), i18n(key));
    if ((b = bl_find(&d->buttons, 6))) snprintf(b->label, sizeof b->label, "%s %s", i18n("selectWorld.allowCommands"), i18n(d->allow_cheats && !d->hardcore ? "options.on" : "options.off"));
}

static void cw_show_more(CreateWorldData *d, int more) {
    d->more_options = more;
    Button *b;
    int debug = d->type_index == WT_IDX_DEBUG;
    if ((b = bl_find(&d->buttons, 2))) { b->visible = !more; b->enabled = !debug; }
    if (debug) {
        if (!d->saved_game_mode[0]) snprintf(d->saved_game_mode, sizeof d->saved_game_mode, "%s", d->game_mode);
        snprintf(d->game_mode, sizeof d->game_mode, "spectator");
    } else if (d->saved_game_mode[0]) {
        snprintf(d->game_mode, sizeof d->game_mode, "%s", d->saved_game_mode);
        d->saved_game_mode[0] = 0;
    }
    if ((b = bl_find(&d->buttons, 4))) b->visible = !debug && more && d->type_index != WT_IDX_CUSTOMIZED;
    if ((b = bl_find(&d->buttons, 7))) b->visible = !debug && more;
    if ((b = bl_find(&d->buttons, 5))) b->visible = more;
    if ((b = bl_find(&d->buttons, 6))) b->visible = !debug && more;
    /* Customize opens GuiCreateFlatWorld / GuiCustomizeWorldScreen (gui_customize.c) */
    if ((b = bl_find(&d->buttons, 8)))
        b->visible = !debug && more && (d->type_index == WT_IDX_FLAT || d->type_index == WT_IDX_CUSTOMIZED);
    cw_update_display(d);
    if ((b = bl_find(&d->buttons, 3))) snprintf(b->label, sizeof b->label, "%s", more ? i18n("gui.done") : i18n("selectWorld.moreWorldOptions"));
}

static void create_world_init(Screen *s, Game *g) {
    CreateWorldData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 155, s->height - 28, 150, 20, i18n("selectWorld.create"));
    bl_add(&d->buttons, 1, s->width / 2 + 5, s->height - 28, 150, 20, i18n("gui.cancel"));
    bl_add(&d->buttons, 2, s->width / 2 - 75, 115, 150, 20, i18n("selectWorld.gameMode"));
    bl_add(&d->buttons, 3, s->width / 2 - 75, 187, 150, 20, i18n("selectWorld.moreWorldOptions"));
    bl_add(&d->buttons, 4, s->width / 2 - 155, 100, 150, 20, i18n("selectWorld.mapFeatures"))->visible = 0;
    bl_add(&d->buttons, 7, s->width / 2 + 5, 151, 150, 20, i18n("selectWorld.bonusItems"))->visible = 0;
    bl_add(&d->buttons, 5, s->width / 2 + 5, 100, 150, 20, i18n("selectWorld.mapType"))->visible = 0;
    bl_add(&d->buttons, 6, s->width / 2 - 155, 151, 150, 20, i18n("selectWorld.allowCommands"))->visible = 0;
    bl_add(&d->buttons, 8, s->width / 2 + 5, 120, 150, 20, i18n("selectWorld.customizeType"))->visible = 0;
    /* GuiCreateWorld.initGui does not disable these; hardcore only changes their on/off label (see cw_relabel). */
    textfield_init(&d->name_field, s->width / 2 - 100, 60, 200, 20, 32);
    d->name_field.focused = 1;
    textfield_set(&d->name_field, d->world_name);
    textfield_init(&d->seed_field, s->width / 2 - 100, 60, 200, 20, 32);
    textfield_set(&d->seed_field, d->world_seed);
    cw_show_more(d, d->more_options);
    calc_save_dir(d, g);
    cw_update_display(d);
    bl_find(&d->buttons, 0)->enabled = d->name_field.text[0] != 0;
}

/* Long.parseLong: returns 1 on success */
static int java_parse_long(const char *s, int64_t *out) {
    const char *p = s;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = *p == '-'; p++; }
    if (!*p) return 0;
    uint64_t limit = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    uint64_t v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (limit - d) / 10u) return 0;
        v = v * 10u + d;
    }
    *out = neg ? (int64_t)(0u - v) : (int64_t)v;
    return 1;
}

static int64_t random_seed(void) {
    uint64_t a = (uint64_t)time(NULL), b = (uint64_t)(plat_time() * 1e9);
    uint64_t x = a * 0x9E3779B97F4A7C15ull ^ b ^ ((uint64_t)rand() << 32 | (uint64_t)rand());
    x ^= x >> 31; x *= 0xBF58476D1CE4E5B9ull; x ^= x >> 27; x *= 0x94D049BB133111EBull; x ^= x >> 31;
    return (int64_t)x;
}

static void create_world_go(Screen *s, Game *g) {
    CreateWorldData *d = s->data;
    if (d->already_generated) return;
    d->already_generated = 1;
    int64_t seed = random_seed();
    const char *st = d->seed_field.text;
    if (st[0]) {
        int64_t v;
        if (java_parse_long(st, &v)) { if (v != 0) seed = v; }
        else seed = java_string_hash(st);
    }
    int game_type = !strcmp(d->game_mode, "creative") ? 1 : !strcmp(d->game_mode, "spectator") ? 3 : 0;
    int hardcore = d->hardcore, cheats = d->allow_cheats && !d->hardcore, structures = d->structures;
    char folder[256], name[256];
    snprintf(folder, sizeof folder, "%s", d->save_dir);
    const char *src = d->name_field.text;
    while (*src == ' ') src++;
    snprintf(name, sizeof name, "%s", src);
    size_t l = strlen(name);
    while (l && name[l - 1] == ' ') name[--l] = 0;
    const char *generator = WORLD_TYPES[d->type_index];
    char options[4096];
    snprintf(options, sizeof options, "%s", d->generator_options);
    int bonus_chest = d->bonus_chest && !hardcore;
    /* this screen is freed by the display change below: only locals from here on */
    game_display_screen(g, screen_loading(i18n("menu.generatingLevel")));
    /* GuiCreateWorld.actionPerformed: WorldSettings(seed, gameType, mapFeatures, hardcore, worldType) with
     * enableCommands / enableBonusChest and the generator options (superflat / customized string) */
    WorldSettings ws;
    memset(&ws, 0, sizeof ws);
    ws.seed = seed;
    ws.game_type = game_type;
    ws.hardcore = hardcore;
    ws.allow_commands = cheats;
    ws.map_features = structures;
    ws.bonus_chest = bonus_chest;
    ws.generator = generator;
    ws.generator_options = options;
    if (!game_create_world_with(g, folder, name, &ws)) {
        log_warn("could not create world %s", folder);
        game_display_screen(g, screen_world_select());
    }
}

static void create_world_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    CreateWorldData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (b) {
        switch (b->id) {
        case 1: game_display_screen(g, screen_world_select()); return;
        case 0: create_world_go(s, g); return;
        case 3: cw_show_more(d, !d->more_options); return;
        case 2:
            if (!strcmp(d->game_mode, "survival")) {
                if (!d->cheats_set_by_user) d->allow_cheats = 0;
                snprintf(d->game_mode, sizeof d->game_mode, "hardcore");
                d->hardcore = 1;
                bl_find(&d->buttons, 6)->enabled = 0;
                bl_find(&d->buttons, 7)->enabled = 0;
            } else if (!strcmp(d->game_mode, "hardcore")) {
                if (!d->cheats_set_by_user) d->allow_cheats = 1;
                d->hardcore = 0;
                snprintf(d->game_mode, sizeof d->game_mode, "creative");
                bl_find(&d->buttons, 6)->enabled = 1;
                bl_find(&d->buttons, 7)->enabled = 1;
            } else {
                if (!d->cheats_set_by_user) d->allow_cheats = 0;
                snprintf(d->game_mode, sizeof d->game_mode, "survival");
                bl_find(&d->buttons, 6)->enabled = 1;
                bl_find(&d->buttons, 7)->enabled = 1;
                d->hardcore = 0;
            }
            cw_update_display(d);
            return;
        case 4: d->structures = !d->structures; cw_update_display(d); return;
        case 7: d->bonus_chest = !d->bonus_chest; cw_update_display(d); return;
        case 5:
            /* GuiCreateWorld: skip world types that cannot be selected (debug needs shift) */
            d->type_index = (d->type_index + 1) % N_WORLD_TYPES;
            while (d->type_index == WT_IDX_DEBUG && !(plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT)))
                d->type_index = (d->type_index + 1) % N_WORLD_TYPES;
            d->generator_options[0] = 0;
            cw_update_display(d);
            cw_show_more(d, d->more_options);
            return;
        case 8:
            if (d->type_index == WT_IDX_FLAT) game_display_screen(g, screen_create_flat_world(d->generator_options));
            else if (d->type_index == WT_IDX_CUSTOMIZED) game_display_screen(g, screen_customize_world(d->generator_options));
            return;
        case 6: d->cheats_set_by_user = 1; d->allow_cheats = !d->allow_cheats; cw_update_display(d); return;
        default: return;
        }
    }
    if (d->more_options) textfield_click(&d->seed_field, x, y, button);
    else textfield_click(&d->name_field, x, y, button);
}

static void create_world_key(Screen *s, Game *g, int key, uint32_t chr) {
    CreateWorldData *d = s->data;
    if (d->name_field.focused && !d->more_options) {
        textfield_key(&d->name_field, key, chr);
        snprintf(d->world_name, sizeof d->world_name, "%s", d->name_field.text);
    } else if (d->seed_field.focused && d->more_options) {
        textfield_key(&d->seed_field, key, chr);
        snprintf(d->world_seed, sizeof d->world_seed, "%s", d->seed_field.text);
    }
    bl_find(&d->buttons, 0)->enabled = d->name_field.text[0] != 0;
    calc_save_dir(d, g);
    if (key == KEY_RETURN && bl_find(&d->buttons, 0)->enabled) create_world_go(s, g);
}

static void create_world_tick(Screen *s, Game *g) {
    (void)g;
    CreateWorldData *d = s->data;
    textfield_tick(&d->name_field);
    textfield_tick(&d->seed_field);
}

static void create_world_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    CreateWorldData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("selectWorld.create"), s->width / 2, 20, 0xFFFFFFFFu);
    if (d->more_options) {
        gui_draw_string(i18n("selectWorld.enterSeed"), s->width / 2 - 100, 47, 0xFFA0A0A0u);
        gui_draw_string(i18n("selectWorld.seedInfo"), s->width / 2 - 100, 85, 0xFFA0A0A0u);
        Button *b4 = bl_find(&d->buttons, 4), *b6 = bl_find(&d->buttons, 6), *b5 = bl_find(&d->buttons, 5);
        if (b4->visible) gui_draw_string(i18n("selectWorld.mapFeatures.info"), s->width / 2 - 150, 122, 0xFFA0A0A0u);
        if (b6->visible) gui_draw_string(i18n("selectWorld.allowCommands.info"), s->width / 2 - 150, 172, 0xFFA0A0A0u);
        textfield_draw(&d->seed_field);
        if (!strcmp(WORLD_TYPES[d->type_index], "amplified")) {
            char wrapped[1024];
            font_wrap(i18n("generator.amplified.info"), b5->w, wrapped, sizeof wrapped);
            int y = b5->y + 22;
            for (char *line = wrapped; line && *line;) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                font_draw(line, (float)(b5->x + 2), (float)y, 0xA0A0A0);
                y += FONT_HEIGHT;
                line = nl ? nl + 1 : NULL;
            }
        }
    } else {
        char folder[512];
        gui_draw_string(i18n("selectWorld.enterName"), s->width / 2 - 100, 47, 0xFFA0A0A0u);
        snprintf(folder, sizeof folder, "%s %s", i18n("selectWorld.resultFolder"), d->save_dir);
        gui_draw_string(folder, s->width / 2 - 100, 85, 0xFFA0A0A0u);
        textfield_draw(&d->name_field);
        gui_draw_string(d->desc1, s->width / 2 - 100, 137, 0xFFA0A0A0u);
        gui_draw_string(d->desc2, s->width / 2 - 100, 149, 0xFFA0A0A0u);
    }
    bl_draw(&d->buttons, mx, my);
}

/* the state lives in g_create_world so the customize screens can return to it; nothing to free */
static void create_world_close(Screen *s, Game *g) { (void)g; s->data = NULL; }

const ScreenClass CREATE_WORLD_CLASS = {"GuiCreateWorld", create_world_init, create_world_draw, create_world_tick, create_world_key,
                                        create_world_mouse_down, NULL, NULL, NULL, create_world_close, 1};

static CreateWorldData *create_world_data(void) {
    CreateWorldData *d = &g_create_world;
    memset(d, 0, sizeof *d);
    snprintf(d->game_mode, sizeof d->game_mode, "survival");
    d->structures = 1;
    snprintf(d->world_name, sizeof d->world_name, "%s", i18n("selectWorld.newWorld"));
    return d;
}

Screen *screen_create_world(void) { return screen_new(&CREATE_WORLD_CLASS, create_world_data()); }

/* back from GuiCreateFlatWorld / GuiCustomizeWorldScreen: keep every field the user already entered */
Screen *screen_create_world_resume(void) { return screen_new(&CREATE_WORLD_CLASS, &g_create_world); }

/* GuiCreateWorld.recreateFromExistingWorld */
Screen *screen_create_world_copy(const char *folder) {
    CreateWorldData *d = create_world_data();
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/%s", g_game.game_dir, folder);
    WorldInfo info;
    if (world_load_info(dir, &info)) {
        snprintf(d->world_name, sizeof d->world_name, "%s", i18n_fmt("selectWorld.newWorld.copyOf", info.level_name));
        snprintf(d->world_seed, sizeof d->world_seed, "%lld", (long long)info.seed);
        for (int i = 0; i < N_WORLD_TYPES; i++) if (!strcmp(info.generator_name, WORLD_TYPES[i])) d->type_index = i;
        d->structures = info.map_features;
        d->allow_cheats = info.allow_commands;
        snprintf(d->generator_options, sizeof d->generator_options, "%s", info.generator_options);
        /* GuiCreateWorld.recreateFromExistingWorld sets only the label; hardCoreMode stays false, so
         * GameType.getByName("hardcore") falls back to SURVIVAL and bonus chest / cheats stay available. */
        if (info.hardcore) snprintf(d->game_mode, sizeof d->game_mode, "hardcore");
        else if (info.game_type == 0 || info.game_type == 2) snprintf(d->game_mode, sizeof d->game_mode, "survival");
        else if (info.game_type == 1) snprintf(d->game_mode, sizeof d->game_mode, "creative");
        nbt_free(info.raw);
    }
    return screen_new(&CREATE_WORLD_CLASS, d);
}

/* ================================================================== GuiIngameMenu */
typedef struct { ButtonList buttons; int visible_time; } PauseData;

static void pause_init(Screen *s, Game *g) {
    PauseData *d = s->data;
    bl_clear(&d->buttons);
    /* the first button reads "Disconnect" unless this client runs the integrated server (isIntegratedServerRunning) */
    bl_add(&d->buttons, 1, s->width / 2 - 100, s->height / 4 + 120 - 16, 200, 20,
           i18n(net_active() && !net_is_local() ? "menu.disconnect" : "menu.returnToMenu"));
    bl_add(&d->buttons, 4, s->width / 2 - 100, s->height / 4 + 24 - 16, 200, 20, i18n("menu.returnToGame"));
    bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 96 - 16, 98, 20, i18n("menu.options"));
    /* GuiIngameMenu: "Open to LAN" is enabled only in single player with the world not already shared
     * (mc.isSingleplayer() && !mc.getIntegratedServer().getPublic()) */
    /* "single player" is not "the world is local" once the split runs single player through the loopback: the
     * world is a WorldClient then, and net_is_local() is what tells the two apart (net.h). */
    int single_player = g->world && (net_is_local() || (!net_active() && !g->world->is_remote));
    bl_add(&d->buttons, 7, s->width / 2 + 2, s->height / 4 + 96 - 16, 98, 20, i18n("menu.shareToLan"))->enabled =
        single_player && !server_lan_public() && (net_is_local() || !server_is_running());
    bl_add(&d->buttons, 5, s->width / 2 - 100, s->height / 4 + 48 - 16, 98, 20, i18n("gui.advancements"));
    bl_add(&d->buttons, 6, s->width / 2 + 2, s->height / 4 + 48 - 16, 98, 20, i18n("gui.stats"));
}

static void pause_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    PauseData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("menu.game"), s->width / 2, 40, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

static void pause_tick(Screen *s, Game *g) { (void)g; ((PauseData *)s->data)->visible_time++; }

static void pause_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    PauseData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (!b) return;
    switch (b->id) {
    case 0: game_display_screen(g, screen_options(s)); return;
    case 1:
        b->enabled = 0;
        /* a loopback session is single player: "Save and Quit to Title", not "Disconnect" (net_is_local) */
        if (net_active() && !net_is_local()) { net_disconnect(g, NULL); game_display_screen(g, screen_multiplayer(NULL)); return; }
        game_display_screen(g, screen_loading(i18n("menu.savingLevel")));
        game_leave_world(g);   /* saves and shows the main menu */
        return;
    case 4: game_display_screen(g, NULL); return;
    case 5: game_display_screen(g, screen_advancements()); return;
    case 6: game_display_screen(g, screen_statistics()); return;
    case 7: game_display_screen(g, screen_share_to_lan()); return;   /* GuiShareToLan (server_lan.c) */
    default: return;
    }
}

static void escape_to_game(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

const ScreenClass PAUSE_CLASS = {"GuiIngameMenu", pause_init, pause_draw, pause_tick, escape_to_game, pause_mouse_down, NULL, NULL, NULL, generic_close, 1};

Screen *screen_pause(void) { return screen_new(&PAUSE_CLASS, xcalloc(1, sizeof(PauseData))); }

/* ================================================================== GuiGameOver */
typedef struct { ButtonList buttons; int enable_timer; char cause[512]; } GameOverData;   /* cause: GuiGameOver.causeOfDeath */

static void game_over_init(Screen *s, Game *g) {
    GameOverData *d = s->data;
    bl_clear(&d->buttons);
    d->enable_timer = 0;
    int hardcore = g->world && g->world->info.hardcore;
    if (hardcore) {
        bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 72, 200, 20, i18n("deathScreen.spectate"));
        bl_add(&d->buttons, 1, s->width / 2 - 100, s->height / 4 + 96, 200, 20, i18n(net_active() ? "deathScreen.leaveServer" : "deathScreen.deleteWorld"));
    } else {
        bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 72, 200, 20, i18n("deathScreen.respawn"));
        bl_add(&d->buttons, 1, s->width / 2 - 100, s->height / 4 + 96, 200, 20, i18n("deathScreen.titleScreen"));
    }
    for (int i = 0; i < d->buttons.n; i++) d->buttons.b[i].enabled = 0;
}

static void game_over_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    GameOverData *d = s->data;
    int hardcore = g->world && g->world->info.hardcore;
    gui_draw_gradient(0, 0, s->width, s->height, 0x60500000u, 0xA0803030u);
    glPushMatrix();
    glScalef(2.0f, 2.0f, 2.0f);
    font_draw_centered(i18n(hardcore ? "deathScreen.title.hardcore" : "deathScreen.title"), s->width / 2 / 2, 30, 0xFFFFFF);
    glPopMatrix();
    if (d->cause[0]) font_draw_centered(d->cause, s->width / 2, 85, 0xFFFFFF);
    char score[128];
    snprintf(score, sizeof score, "%s: " STR_ESCAPE "e%d", i18n("deathScreen.score"), g->player ? g->player->score : 0);
    font_draw_centered(score, s->width / 2, 100, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

static void game_over_tick(Screen *s, Game *g) {
    (void)g;
    GameOverData *d = s->data;
    if (++d->enable_timer == 20)
        for (int i = 0; i < d->buttons.n; i++) d->buttons.b[i].enabled = 1;
}

/* GuiGameOver.causeOfDeath as SPacketCombatEvent(ENTITY_DIED) delivered it; empty until it arrives (Minecraft.
 * displayGuiScreen opens GuiGameOver(null) for a client whose health reached 0 first) */
static char g_net_death_cause[512];

void screen_game_over_set_cause(const char *msg) { snprintf(g_net_death_cause, sizeof g_net_death_cause, "%s", msg ? msg : ""); }

static void respawn(Game *g) {
    g_net_death_cause[0] = 0;
    if (net_active()) { net_send_respawn(); game_display_screen(g, NULL); return; }
    game_respawn_player(g);   /* recreatePlayerEntity(player, 0, ...): always back to the overworld */
    game_display_screen(g, NULL);
}

static void game_over_confirm(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    if (yes) game_leave_world(g);
    else respawn(g);
}

static void game_over_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    GameOverData *d = s->data;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (!b) return;
    int hardcore = g->world && g->world->info.hardcore;
    if (b->id == 0) {
        if (hardcore && g->player && !net_active()) {
            /* NetHandlerPlayServer.processClientStatus(PERFORM_RESPAWN) on a hardcore server: spectator mode and
             * spectatorsGenerateChunks false, then the normal respawn (a served client just asks, respawn below) */
            game_respawn_player(g);
            player_set_game_type(g->player, 3);
            if (g->world->info.game_rules) nbt_set_string(g->world->info.game_rules, "spectatorsGenerateChunks", "false");
            game_display_screen(g, NULL);
        } else {
            respawn(g);
        }
    } else if (b->id == 1) {
        if (hardcore) {
            /* GuiGameOver.actionPerformed: the button says "Delete World" but 1.12.2 only shows a new GuiMainMenu. The
             * world is neither deleted nor unloaded: it keeps running behind the (non-pausing) title screen until
             * another world or a server is opened, or the game quits, and is saved then. */
            game_display_screen(g, screen_main_menu());
        } else {
            game_display_screen(g, screen_yes_no(game_over_confirm, i18n("deathScreen.quit.confirm"), "", i18n("deathScreen.titleScreen"),
                                                 i18n("deathScreen.respawn"), 0, NULL, 20));
        }
    }
}

const ScreenClass GAME_OVER_CLASS = {"GuiGameOver", game_over_init, game_over_draw, game_over_tick, noop_key, game_over_mouse_down, NULL, NULL, NULL, generic_close, 0};

Screen *screen_game_over(void) {
    GameOverData *d = xcalloc(1, sizeof *d);
    /* the death message is captured when the screen opens (CombatTracker.getDeathMessage); a client of a server
     * (single player included) has only what SPacketCombatEvent said - its own copy of the player has no tracker */
    if (net_active()) snprintf(d->cause, sizeof d->cause, "%s", g_net_death_cause);
    else if (g_game.player) entity_death_message(&g_game.player->e, d->cause, sizeof d->cause);
    return screen_new(&GAME_OVER_CLASS, d);
}

/* ================================================================== loading (GuiDownloadTerrain / GuiScreenWorking) */
typedef struct { char title[256]; } LoadingData;

static void loading_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    LoadingData *d = s->data;
    gui_draw_background(g, 0);
    font_draw_centered(d->title, s->width / 2, s->height / 2 - 50, 0xFFFFFF);
}

static const ScreenClass LOADING_CLASS = {"GuiDownloadTerrain", NULL, loading_draw, NULL, noop_key, NULL, NULL, NULL, NULL, generic_close, 0};

Screen *screen_loading(const char *title) {
    LoadingData *d = xcalloc(1, sizeof *d);
    snprintf(d->title, sizeof d->title, "%s", title ? title : i18n("multiplayer.downloadingTerrain"));
    return screen_new(&LOADING_CLASS, d);
}

/* LoadingScreenRenderer.setLoadingProgress drawing (no framebuffer): the dark dirt background, a 100x2 bar when
 * progress >= 0, currentlyDisplayedText and message centred with shadow. The caller presents the frame. */
void gui_draw_loading_screen(Game *g, const char *title, const char *message, int progress) {
    glViewport(0, 0, g->display_width, g->display_height);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gui_begin_2d(g);
    int w = g->scaled_width, h = g->scaled_height;
    gui_draw_background(g, 0);
    if (progress >= 0) {
        int x = w / 2 - 50, y = h / 2 + 16;
        gui_draw_rect(x, y, x + 100, y + 2, 0xFF808080u);
        gui_draw_rect(x, y, x + progress, y + 2, 0xFF80FF80u);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    font_draw_shadow(title, (float)((w - font_width(title)) / 2), (float)(h / 2 - 4 - 16), 0xFFFFFF);
    font_draw_shadow(message, (float)((w - font_width(message)) / 2), (float)(h / 2 - 4 + 8), 0xFFFFFF);
    glDisable(GL_BLEND);
}

/* ================================================================== GuiErrorScreen */
typedef struct {
    ButtonList buttons;
    char title[256], message[512];
} ErrorData;

static void error_init(Screen *s, Game *g) {
    (void)g;
    ErrorData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 100, 140, 200, 20, i18n("gui.cancel"));
}

static void error_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    ErrorData *d = s->data;
    gui_draw_gradient(0, 0, s->width, s->height, 0xFF402020u, 0xFF501010u);   /* -12574688, -11530224 */
    font_draw_centered(d->title, s->width / 2, 90, 0xFFFFFF);
    font_draw_centered(d->message, s->width / 2, 110, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

static void error_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ErrorData *d = s->data;
    if (bl_press(&d->buttons, x, y, button)) game_display_screen(g, NULL);   /* actionPerformed: any button */
}

/* keyTyped is empty: ESC does not close it */
static const ScreenClass ERROR_CLASS = {"GuiErrorScreen", error_init, error_draw, NULL, noop_key, error_mouse_down, NULL,
                                        NULL, NULL, generic_close, 1};

Screen *screen_error(const char *title, const char *message) {
    ErrorData *d = xcalloc(1, sizeof *d);
    snprintf(d->title, sizeof d->title, "%s", title ? title : "");
    snprintf(d->message, sizeof d->message, "%s", message ? message : "");
    return screen_new(&ERROR_CLASS, d);
}

/* ================================================================== navigation */
Screen *screen_recreate(const ScreenClass *cls, const ScreenClass *parent_cls) {
    if (!cls) return NULL;
    if (cls == &MAIN_MENU_CLASS) return screen_main_menu_resume();
    if (cls == &PAUSE_CLASS) return screen_pause();
    if (cls == &WORLD_SELECT_CLASS) return screen_world_select();
    if (cls == &CREATE_WORLD_CLASS) return screen_create_world();
    if (cls == &GAME_OVER_CLASS) return screen_game_over();
    if (cls == &MOD_LIST_CLASS) return screen_mod_list();
    if (cls == &OPTIONS_CLASS) return screen_options_for(parent_cls);
    return NULL;
}
