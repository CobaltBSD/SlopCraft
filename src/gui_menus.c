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
#include "ultrafps.h"       /* --ultrafps: no Forge layer, and the title screen label */
#include <limits.h>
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
/* GameSettings.saveOptions: options.txt, then sendSettingsToServer - CPacketClientSettings while there is a player
 * (single player too: the integrated server reads it from the pipe) */
void gui_save_options(Game *g) {
    char path[1300];
    snprintf(path, sizeof path, "%s/options.txt", g->game_dir);
    options_save(&g_options, path);
    if (g->player) net_send_client_settings();
}

void gui_draw_string(const char *s, int x, int y, uint32_t color) { font_draw_shadow(s, (float)x, (float)y, color); }

void bl_clear(ButtonList *l) { l->n = 0; l->selected = -1; screen_buttons_seen(l); }

Button *bl_add(ButtonList *l, int id, int x, int y, int w, int h, const char *label) {
    screen_buttons_seen(l);   /* [forgegui] the screen's buttonList, which the mods see (game.c) */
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

int bl_press(ButtonList *l, int mx, int my, int button, ScreenAction act) {
    unsigned shown = screen_shown();
    int pressed = 0;
    if (button != 0) return 0;
    for (int i = 0; i < l->n; i++) {
        if (!button_hit(&l->b[i], mx, my)) continue;
        /* [forgegui] Forge's mouseClicked: ActionPerformedEvent.Pre first - cancelled, the loop ends; setButton, the
         * screen acts on that one (game.c screen_button_pre), and .Post once it has */
        int k = screen_button_pre(l, i);
        if (screen_shown() != shown) return 2;
        if (k == -1) return pressed;
        gui_play_click();
        /* [forgegui2] actionPerformed(event.getButton()): one of the screen's buttons kept elsewhere, or a mod's
         * (its stand-in, by whose id the screen acts as vanilla's actionPerformed would) */
        Button *b = k >= 0 ? &l->b[k] : g_screen_action_button;
        if (k >= 0) l->selected = k;
        pressed |= b != NULL;
        /* [forgegui4] then on to the next button the press is on, as Forge's loop goes on past the one acted on */
        if (!screen_button_done(act, b)) return 2;
    }
    /* [forgegui3] then the mods' buttons in the list, when it is the screen's (and the screen keeps none elsewhere,
     * which come before them): actionPerformed gets each one pressed, as for its own (game.c screen_mods_press) */
    Screen *ls = screen_loop_screen();   /* [forgegui5] the press's, replaced or not */
    if (ls && ls->buttons == l && !ls->nrefs) {
        int r = screen_mods_press(mx, my, act);
        return r == 2 ? 2 : pressed | r;
    }
    return pressed;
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

static void yesno_action(Screen *s, Game *g, Button *b) {   /* GuiYesNo.actionPerformed */
    YesNoData *d = s->data;
    YesNoCallback cb = d->cb;
    int yes = b->id == 0, id = d->id;
    char arg[512];
    snprintf(arg, sizeof arg, "%s", d->arg);
    if (d->link && b->id == 2) plat_clipboard_set(d->line2);   /* GuiConfirmOpenLink.copyLinkToClipboard */
    cb(g, yes, id, arg);   /* may replace this screen: do not touch d afterwards */
}

static void yesno_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    YesNoData *d = s->data;
    bl_press(&d->buttons, x, y, button, yesno_action);
}

static void yesno_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)chr;
    if (key == KEY_ESCAPE) { (void)s; game_display_screen(g, NULL); }
}

static void generic_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass YESNO_CLASS = {.name = "GuiYesNo", .init = yesno_init, .draw = yesno_draw, .tick = yesno_tick,
    .key = yesno_key, .mouse_down = yesno_mouse_down, .close = generic_close, .pauses_game = 1};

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
/* GuiMainMenu.drawPanorama: the six faces of the title cube, through a 120 degree perspective into the 256 x 256
 * viewport at the window's corner, 64 times - each nudged by a 1/512 sub-pixel step on an 8 x 8 grid and drawn at
 * alpha 255 / (i + 1) - which averages them into a soft image (the colour mask keeps the alpha off after the first) */
static void panorama_draw_cube(float timer) {
    static const char *const PANORAMA[6] = {
        "textures/gui/title/background/panorama_0.png", "textures/gui/title/background/panorama_1.png",
        "textures/gui/title/background/panorama_2.png", "textures/gui/title/background/panorama_3.png",
        "textures/gui/title/background/panorama_4.png", "textures/gui/title/background/panorama_5.png",
    };
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    double top = 0.05 * tan(60.0 * M_PI / 180.0);   /* Project.gluPerspective(120, 1, 0.05, 10) */
    glFrustum(-top, top, -top, top, 0.05, 10.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor4f(1, 1, 1, 1);
    glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
    glEnable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    for (int i = 0; i < 64; i++) {
        glPushMatrix();
        float fx = ((float)(i % 8) / 8.0f - 0.5f) / 64.0f, fy = ((float)(i / 8) / 8.0f - 0.5f) / 64.0f;
        glTranslatef(fx, fy, 0.0f);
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
            glColor4ub(255, 255, 255, (GLubyte)(255 / (i + 1)));
            glBegin(GL_QUADS);
            glTexCoord2f(0, 0); glVertex3f(-1, -1, 1);
            glTexCoord2f(1, 0); glVertex3f(1, -1, 1);
            glTexCoord2f(1, 1); glVertex3f(1, 1, 1);
            glTexCoord2f(0, 1); glVertex3f(-1, 1, 1);
            glEnd();
            glPopMatrix();
        }
        glPopMatrix();
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glColor4f(1, 1, 1, 1);
}

/* GuiMainMenu.backgroundTexture: a 256 x 256 DynamicTexture the corner is copied into */
static GLuint panorama_texture(void) {
    static GLuint tex;
    if (!tex) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    return tex;
}

/* GuiMainMenu.rotateAndBlurSkybox: the viewport's picture is copied into the texture and drawn back over the whole
 * screen-sized quad (the GUI's projection on the 256 x 256 viewport) three times - shifted a texel left, centred, a
 * texel right, at alpha 1, 1/2, 1/3 - with u running down the screen, which turns the picture a quarter each time */
static void panorama_blur(Game *g) {
    glBindTexture(GL_TEXTURE_2D, panorama_texture());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 256, 256);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glDisable(GL_ALPHA_TEST);
    float w = (float)g->scaled_width, h = (float)g->scaled_height;
    glBegin(GL_QUADS);
    for (int i = 0; i < 3; i++) {
        float a = 1.0f / (float)(i + 1), du = (float)(i - 1) / 256.0f;
        glColor4f(1, 1, 1, a);
        glTexCoord2f(0.0f + du, 1.0f); glVertex2f(w, h);
        glTexCoord2f(1.0f + du, 1.0f); glVertex2f(w, 0.0f);
        glTexCoord2f(1.0f + du, 0.0f); glVertex2f(0.0f, 0.0f);
        glTexCoord2f(0.0f + du, 0.0f); glVertex2f(0.0f, h);
    }
    glEnd();
    glEnable(GL_ALPHA_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColor4f(1, 1, 1, 1);
}

/* GuiMainMenu.renderSkybox: the cube drawn small, blurred seven times, then the middle of the result stretched over
 * the screen (120 / the longer side's scale, the texture turned once more by its coordinates). It needs only
 * glCopyTexSubImage2D, which OpenGL 1.1 has. */
void gui_panorama_draw(Game *g, float timer) {
    glViewport(0, 0, 256, 256);
    panorama_draw_cube(timer);
    gui_begin_2d(g);   /* the GUI's projection, still on the small viewport */
    glDisable(GL_DEPTH_TEST);
    for (int i = 0; i < 7; i++) panorama_blur(g);
    glViewport(0, 0, g->display_width, g->display_height);
    float sw = (float)g->scaled_width, sh = (float)g->scaled_height;
    float k = 120.0f / (sw > sh ? sw : sh);
    float f3 = sh * k / 256.0f, f4 = sw * k / 256.0f;
    glBindTexture(GL_TEXTURE_2D, panorama_texture());
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0.5f - f3, 0.5f + f4); glVertex2f(0.0f, sh);
    glTexCoord2f(0.5f - f3, 0.5f - f4); glVertex2f(sw, sh);
    glTexCoord2f(0.5f + f3, 0.5f - f4); glVertex2f(sw, 0.0f);
    glTexCoord2f(0.5f + f3, 0.5f + f4); glVertex2f(0.0f, 0.0f);
    glEnd();
    glDisable(GL_BLEND);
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
static float g_menu_panorama;   /* the same GuiMainMenu object's panoramaTimer, kept while a sub screen is open */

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

/* ISaveFormat.getWorldInfo("Demo_World"): whether the demo world's level.dat reads, and its name */
static int demo_world_name(Game *g, char *name, size_t n) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/Demo_World", g->game_dir);
    WorldInfo info;
    memset(&info, 0, sizeof info);
    if (!world_load_info(dir, &info)) return 0;
    if (name) snprintf(name, n, "%s", info.level_name);
    nbt_free(info.raw);
    return 1;
}

/* GuiMainMenu.confirmClicked(12): yes deletes the demo world (ISaveFormat.deleteWorldDirectory); either way back to
 * the menu */
static void demo_reset_confirmed(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    if (yes) {
        char dir[1400];
        snprintf(dir, sizeof dir, "%s/saves/Demo_World", g->game_dir);
        if (!dir_delete_tree(dir)) log_warn("could not fully delete world folder %s", dir);
    }
    game_display_screen(g, screen_main_menu_resume());
}

static const char *fml_text(const char *key, const char *fallback);

/* String.replace(what, "").trim() */
static void str_replace_trim(const char *src, const char *what, char *out, size_t n) {
    size_t wl = strlen(what), o = 0;
    for (const char *p = src; *p && o + 1 < n;) {
        if (wl && !strncmp(p, what, wl)) { p += wl; continue; }
        out[o++] = *p++;
    }
    out[o] = 0;
    char *a = out;
    while (*a && (unsigned char)*a <= ' ') a++;
    size_t l = strlen(a);
    while (l && (unsigned char)a[l - 1] <= ' ') a[--l] = 0;
    memmove(out, a, l + 1);
}

static void main_menu_init(Screen *s, Game *g) {
    MainMenuData *d = s->data;
    if (!d->gl_warning1[0] && gl_old_card()) {
        snprintf(d->gl_warning1, sizeof d->gl_warning1, "%s", i18n("title.oldgl1"));
        snprintf(d->gl_warning2, sizeof d->gl_warning2, "%s", i18n("title.oldgl2"));
    }
    time_t t = time(NULL);
    struct tm *lt = util_localtime(&t, &(struct tm){0});
    if (lt) {
        if (lt->tm_mon + 1 == 12 && lt->tm_mday == 24) snprintf(d->splash, sizeof d->splash, "Merry X-mas!");
        else if (lt->tm_mon + 1 == 1 && lt->tm_mday == 1) snprintf(d->splash, sizeof d->splash, "Happy new year!");
        else if (lt->tm_mon + 1 == 10 && lt->tm_mday == 31) snprintf(d->splash, sizeof d->splash, "OOoooOOOoooo! Spooky!");
    }
    d->copyright_w = font_width("Copyright Mojang AB. Do not distribute!");
    d->copyright_x = s->width - d->copyright_w - 2;
    bl_clear(&d->buttons);
    int y = s->height / 4 + 48;
    if (game_is_demo()) {
        /* addDemoButtons: "Play Demo World", and "Reset Demo World" while Demo_World's level.dat reads */
        bl_add(&d->buttons, 11, s->width / 2 - 100, y, 200, 20, i18n("menu.playdemo"));
        Button *reset = bl_add(&d->buttons, 12, s->width / 2 - 100, y + 24, 200, 20, i18n("menu.resetdemo"));
        reset->enabled = demo_world_name(g, NULL, 0);
    } else {
        bl_add(&d->buttons, 1, s->width / 2 - 100, y, 200, 20, i18n("menu.singleplayer"));
        bl_add(&d->buttons, 2, s->width / 2 - 100, y + 24, 200, 20, i18n("menu.multiplayer"));
        /* Forge's own main menu (its GuiMainMenu patch) halves the Realms button, moves it right (width / 2 + 2) and
         * drops "Minecraft" from its label (menu.online's text with "Minecraft" replaced and trimmed), with "Mods"
         * (fml.menu.mods) where it was; so does this one, for the same reason - it is the only place a player can see
         * what loaded. With --no-mods, where nothing is loaded, the row is vanilla's: Realms alone, 200 wide. Realms
         * goes where vanilla's goes for a player without a Mojang session (screen_realms_main). */
        if (mods_disabled()) {
            bl_add(&d->buttons, 14, s->width / 2 - 100, y + 48, 200, 20, i18n("menu.online"));
        } else {
            char realms[128];
            str_replace_trim(i18n("menu.online"), "Minecraft", realms, sizeof realms);
            bl_add(&d->buttons, 14, s->width / 2 + 2, y + 48, 98, 20, realms);
            bl_add(&d->buttons, 6, s->width / 2 - 100, y + 48, 98, 20, fml_text("fml.menu.mods", "Mods"));
        }
    }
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
    d->panorama_timer += partial;   /* drawScreen: panoramaTimer += partialTicks (the frame's length in ticks) */
    g_menu_panorama = d->panorama_timer;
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
    gui_draw_string(game_is_demo() ? "Minecraft 1.12.2 Demo" : "Minecraft 1.12.2", 2, s->height - 10, 0xFFFFFFFFu);
    if (g_ultrafps) gui_draw_string(ULTRAFPS_LABEL, 2, s->height - 20, 0xFFFFFF55u);   /* ultrafps.h: SlopCraft's own */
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

static Screen *screen_realms_main(void);

static void main_menu_action(Screen *s, Game *g, Button *b) {   /* GuiMainMenu.actionPerformed */
    switch (b->id) {
    case 0: game_display_screen(g, screen_options(s)); return;
    case 1: game_display_screen(g, screen_world_select()); return;
    case 2: game_display_screen(g, screen_multiplayer(NULL)); return;
    case 4: g->running = 0; return;
    case 5: game_display_screen(g, screen_language(s)); return;
    case 6: game_display_screen(g, screen_mod_list()); return;
    case 14: if (b->visible) game_display_screen(g, screen_realms_main()); return;   /* switchToRealms */
    case 11:
        game_display_screen(g, screen_loading(i18n("menu.loadingLevel")));
        if (!game_launch_demo(g)) game_display_screen(g, screen_main_menu());
        return;
    case 12: {
        char name[256], line2[512];
        if (!demo_world_name(g, name, sizeof name)) return;
        snprintf(line2, sizeof line2, "'%s' %s", name, i18n("selectWorld.deleteWarning"));
        game_display_screen(g, screen_yes_no(demo_reset_confirmed, i18n("selectWorld.deleteQuestion"), line2,
                                             i18n("selectWorld.deleteButton"), i18n("gui.cancel"), 12, "", 0));
        return;
    }
    default: return;
    }
}

static void main_menu_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    MainMenuData *d = s->data;
    /* GuiMainMenu.mouseClicked: super.mouseClicked, then - [forgegui5] whatever the loop did, on this screen object
     * (game.h screen_press_keeps) - the OpenGL warning's link and the copyright line, any mouse button */
    bl_press(&d->buttons, x, y, button, main_menu_action);
    if (d->gl_warning1[0] && x >= d->gl_x1 && x <= d->gl_x2 && y >= d->gl_y1 && y <= d->gl_y2)
        game_display_screen(g, screen_confirm_open_link(oldgl_link_confirmed, OLDGL_LINK, 13, "", 1));
    /* clicking the copyright line shows the credits without the poem (GuiWinGame(false, doNothing)) */
    if (x > d->copyright_x && x < d->copyright_x + d->copyright_w && y > s->height - 10 && y < s->height)
        game_display_screen(g, screen_win_game(0, NULL));
}

/* ================================================================== Realms
 * The main menu's "Minecraft Realms" is RealmsBridge.switchToRealms: the realms library's RealmsMainScreen in a
 * GuiScreenRealmsProxy, whose first init starts "MCO Compatability Checker #1" (RealmsClient.clientCompatible,
 * GET /mco/client/compatible with the session's sid/user/version cookies). Realms is an online service (DESIGN
 * exception 1) and this client has no Mojang session, so nothing is asked of it: the checker's answer is the one
 * such a session gets, HTTP 401, at once - RealmsGenericErrorScreen("mco.error.invalid.session.title",
 * "mco.error.invalid.session.message") over the bridge, kept in the static realmsGenericErrorScreen, which every
 * later RealmsMainScreen.init puts straight back up for the rest of the run. Its "Ok" is Realms.setScreen(bridge),
 * and RealmsBridge.init shows the menu it was opened from. The library's text and textures are its jar's
 * (assets.c, assets_import_realms_jar). RealmsNotificationsScreen, the main menu's notifications, draws nothing for
 * such a session (its validClient stays false), so the menu has nothing of it to draw. */
static int g_realms_compat_checked;   /* RealmsMainScreen.checkedClientCompatability */
static int g_realms_error_screen;     /* RealmsMainScreen.realmsGenericErrorScreen != null */

static Screen *screen_realms_bridge(void);
static Screen *screen_realms_error(void);

/* RealmsBridge.init: displayGuiScreen(previousScreen) - the main menu it was opened from */
static void realms_bridge_init(Screen *s, Game *g) { (void)s; game_display_screen(g, screen_main_menu_resume()); }
static void realms_bridge_draw(Screen *s, Game *g, int mx, int my, float partial) { (void)s; (void)g; (void)mx; (void)my; (void)partial; }
static void realms_key_none(Screen *s, Game *g, int key, uint32_t chr) { (void)s; (void)g; (void)key; (void)chr; }   /* RealmsScreen.keyPressed */

static const ScreenClass REALMS_BRIDGE_CLASS = {.name = "GuiScreenRealmsProxy", .init = realms_bridge_init,
    .draw = realms_bridge_draw, .key = realms_key_none, .close = generic_close, .pauses_game = 1};

static Screen *screen_realms_bridge(void) { return screen_new(&REALMS_BRIDGE_CLASS, xcalloc(1, 1)); }

/* RealmsGenericErrorScreen(title, message, nextScreen): line1 white at 80, line2 red at 100, "Ok" (not translated) */
typedef struct { ButtonList buttons; } RealmsErrorData;

static void realms_error_init(Screen *s, Game *g) {
    (void)g;
    RealmsErrorData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 10, s->width / 2 - 100, s->height - 52, 200, 20, "Ok");   /* GuiButtonRealmsProxy */
}

static void realms_error_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    RealmsErrorData *d = s->data;
    gui_draw_default_background(g);   /* renderBackground */
    font_draw_centered(i18n("mco.error.invalid.session.title"), s->width / 2, 80, 0xFFFFFF);
    font_draw_centered(i18n("mco.error.invalid.session.message"), s->width / 2, 100, 0xFF0000);
    bl_draw(&d->buttons, mx, my);
}

static void realms_error_action(Screen *s, Game *g, Button *b) {   /* buttonClicked: Realms.setScreen(nextScreen) */
    (void)s;
    if (b->id == 10) game_display_screen(g, screen_realms_bridge());
}

static void realms_error_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    RealmsErrorData *d = s->data;
    bl_press(&d->buttons, x, y, button, realms_error_action);
}

static const ScreenClass REALMS_ERROR_CLASS = {.name = "GuiScreenRealmsProxy", .init = realms_error_init,
    .draw = realms_error_draw, .key = realms_key_none, .mouse_down = realms_error_mouse_down, .close = generic_close,
    .pauses_game = 1};

static Screen *screen_realms_error(void) { return screen_new(&REALMS_ERROR_CLASS, xcalloc(1, sizeof(RealmsErrorData))); }

/* RealmsMainScreen before any answer: no parental consent checked, no servers fetched, so no buttons and an empty
 * ServerSelectionList (a GuiClickableScrolledSelectionListProxy: width+15 wide from x -15, 32 to height-40, rows of
 * 36), the Realms logo, the news and the invitation icons with their tooltips */
typedef struct {
    ScrollList list;
    int anim_tick;
    int checking;     /* the compatibility check started by this init, answered on the next tick */
} RealmsMainData;

static void realms_main_init(Screen *s, Game *g) {
    RealmsMainData *d = s->data;
    if (g_realms_error_screen) { game_display_screen(g, screen_realms_error()); return; }
    if (!g_realms_compat_checked) { g_realms_compat_checked = 1; d->checking = 1; }
    /* postInit: the selection list (setLeftPos(-15)) */
    sl_init(&d->list, s->width + 15, s->height, 32, s->height - 40, 36, 220, s->width + 15 - 5);
    d->list.left = -15;
    d->list.right = -15 + d->list.width;
    d->list.size = 0;
}

static void realms_main_tick(Screen *s, Game *g) {
    RealmsMainData *d = s->data;
    d->anim_tick++;
    if (d->checking) {   /* the checker's RealmsServiceException(401): the invalid-session screen, kept */
        d->checking = 0;
        log_info("Realms: no Mojang session, so the compatibility check is answered as for an invalid session "
                 "(401) without asking the Realms service");
        g_realms_error_screen = 1;
        game_display_screen(g, screen_realms_error());
    }
}

/* RealmsMainScreen.renderMousehoverTooltip: left of the cursor when it fits, otherwise right of it */
static void realms_tooltip(const char *tip, int mx, int my) {
    int w = font_width(tip), x = mx - w - 5;
    if (x < 0) x = mx + 12;
    gui_draw_gradient(x - 3, my - 3, x + w + 3, my + 8 + 3, 0xC0000000u, 0xC0000000u);
    font_draw_shadow(tip, (float)x, (float)my, 0xFFFFFF);
}

static void realms_main_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    RealmsMainData *d = s->data;
    const char *tip = NULL;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    /* drawRealmsLogo(width/2 - 50, 7): realms.png, 200x50, at half scale */
    tex_bind("realms:textures/gui/title/realms.png");
    glPushMatrix();
    glScalef(0.5f, 0.5f, 0.5f);
    gui_draw_tex_scaled((s->width / 2 - 50) * 2, 7 * 2 - 5, 0.0f, 0.0f, 200, 50, 200, 50, 200.0f, 50.0f);
    glPopMatrix();
    /* renderNews: the 20x20 icon of news_icon.png (40x20) at width - 62, 6, its right half while hovered */
    int nx = s->width - 17 - 20 - 25;
    int nhov = mx >= nx && mx <= nx + 20 && my >= 6 && my <= 26;
    tex_bind("realms:textures/gui/realms/news_icon.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex_scaled(nx, 6, nhov ? 20.0f : 0.0f, 0.0f, 20, 20, 20, 20, 40.0f, 20.0f);
    if (nhov) tip = i18n("mco.news");
    /* drawInvitationPendingIcon with no invitations: invite_icon.png (31x25), its right half while hovered, and
     * "mco.invites.nopending" beside the cursor */
    int ix = s->width / 2 + 50;
    int ihov = mx >= ix && mx <= s->width / 2 + 66 && my >= 11 && my <= 23;
    tex_bind("realms:textures/gui/realms/invite_icon.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex_scaled(ix, 2, ihov ? 16.0f : 0.0f, 0.0f, 15, 25, 15, 25, 31.0f, 25.0f);
    if (ihov) {
        const char *t = i18n("mco.invites.nopending");
        int tw = font_width(t), x = mx + 12;
        gui_draw_gradient(x - 3, my - 3, x + tw + 3, my + 8 + 3, 0xC0000000u, 0xC0000000u);
        font_draw_shadow(t, (float)x, (float)my, 0xFFFFFFFFu);
    }
    if (tip) realms_tooltip(tip, mx, my);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}

static void realms_main_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, screen_realms_bridge());   /* Realms.setScreen(lastScreen) */
}

static const ScreenClass REALMS_MAIN_CLASS = {.name = "GuiScreenRealmsProxy", .init = realms_main_init,
    .draw = realms_main_draw, .tick = realms_main_tick, .key = realms_main_key, .close = generic_close,
    .pauses_game = 1};

/* GuiMainMenu.switchToRealms */
static Screen *screen_realms_main(void) { return screen_new(&REALMS_MAIN_CLASS, xcalloc(1, sizeof(RealmsMainData))); }

/* ================================================================== GuiMemoryErrorScreen
 * What Minecraft.run shows after an OutOfMemoryError (game.c): the explanation in vanilla's own English, "To title
 * screen" and "Quit game"; keys do nothing. */
typedef struct { ButtonList buttons; } MemErrData;

static void memerr_init(Screen *s, Game *g) {
    (void)g;
    MemErrData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 155, s->height / 4 + 120 + 12, 150, 20, i18n("gui.toTitle"));         /* GuiOptionButton */
    bl_add(&d->buttons, 1, s->width / 2 - 155 + 160, s->height / 4 + 120 + 12, 150, 20, i18n("menu.quit"));
}

static void memerr_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    MemErrData *d = s->data;
    static const char *const LINES[] = {
        "Minecraft has run out of memory.", NULL, "This could be caused by a bug in the game or by the",
        "Java Virtual Machine not being allocated enough", "memory.", NULL,
        "To prevent level corruption, the current game has quit.",
        "We've tried to free up enough memory to let you go back to",
        "the main menu and back to playing, but this may not have worked.", NULL,
        "Please restart the game if you see this message again."};
    static const int DY[] = {0, -1, 18, 27, 36, -1, 54, 63, 72, -1, 81};
    gui_draw_default_background(g);
    font_draw_centered("Out of memory!", s->width / 2, s->height / 4 - 60 + 20, 0xFFFFFF);
    for (int i = 0; i < (int)(sizeof LINES / sizeof LINES[0]); i++)
        if (LINES[i]) gui_draw_string(LINES[i], s->width / 2 - 140, s->height / 4 - 60 + 60 + DY[i], 0xA0A0A0);
    bl_draw(&d->buttons, mx, my);
}

static void memerr_action(Screen *s, Game *g, Button *b) {   /* GuiMemoryErrorScreen.actionPerformed */
    if (b->id == 0) game_display_screen(g, screen_main_menu());
    else if (b->id == 1) g->running = 0;   /* Minecraft.shutdown */
}

static void memerr_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    MemErrData *d = s->data;
    bl_press(&d->buttons, x, y, button, memerr_action);
}

static void memerr_key(Screen *s, Game *g, int key, uint32_t chr) { (void)s; (void)g; (void)key; (void)chr; }   /* keyTyped: nothing */

static const ScreenClass MEMORY_ERROR_CLASS = {.name = "GuiMemoryErrorScreen", .init = memerr_init,
    .draw = memerr_draw, .key = memerr_key, .mouse_down = memerr_mouse_down, .close = generic_close, .pauses_game = 1};

Screen *screen_memory_error(void) { return screen_new(&MEMORY_ERROR_CLASS, xcalloc(1, sizeof(MemErrData))); }

/* ================================================================== GuiScreenDemo
 * The demo's welcome: textures/gui/demo_background.png over the world, the controls with the keys' current names,
 * "Purchase Now!" (opens the store page in the browser and greys out) and "Continue Playing". */
typedef struct { ButtonList buttons; } DemoData;

static void demo_init(Screen *s, Game *g) {
    (void)g;
    DemoData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 1, s->width / 2 - 116, s->height / 2 + 62 - 16, 114, 20, i18n("demo.help.buy"));
    bl_add(&d->buttons, 2, s->width / 2 + 2, s->height / 2 + 62 - 16, 114, 20, i18n("demo.help.later"));
}

static void demo_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    DemoData *d = s->data;
    gui_draw_default_background(g);
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/demo_background.png");
    gui_draw_tex((s->width - 248) / 2, (s->height - 166) / 2, 0, 0, 248, 166);
    int x = (s->width - 248) / 2 + 10, y = (s->height - 166) / 2 + 8;
    font_draw(i18n("demo.help.title"), (float)x, (float)y, 0x1F1F1F);
    y += 12;
    char a[32], b[32], c[32], e[32];
    snprintf(a, sizeof a, "%s", key_display_name(g_options.keys[KB_FORWARD].code));
    snprintf(b, sizeof b, "%s", key_display_name(g_options.keys[KB_LEFT].code));
    snprintf(c, sizeof c, "%s", key_display_name(g_options.keys[KB_BACK].code));
    snprintf(e, sizeof e, "%s", key_display_name(g_options.keys[KB_RIGHT].code));
    font_draw(i18n_fmt("demo.help.movementShort", a, b, c, e), (float)x, (float)y, 0x4F4F4F);
    font_draw(i18n("demo.help.movementMouse"), (float)x, (float)(y + 12), 0x4F4F4F);
    snprintf(a, sizeof a, "%s", key_display_name(g_options.keys[KB_JUMP].code));
    font_draw(i18n_fmt("demo.help.jump", a), (float)x, (float)(y + 24), 0x4F4F4F);
    snprintf(a, sizeof a, "%s", key_display_name(g_options.keys[KB_INVENTORY].code));
    font_draw(i18n_fmt("demo.help.inventory", a), (float)x, (float)(y + 36), 0x4F4F4F);
    font_draw_split(i18n("demo.help.fullWrapped"), x, y + 68, 218, 0x1F1F1F);
    bl_draw(&d->buttons, mx, my);
}

static void demo_action(Screen *s, Game *g, Button *b) {   /* GuiScreenDemo.actionPerformed */
    if (b->id == 2) { game_display_screen(g, NULL); return; }   /* displayGuiScreen(null) + setIngameFocus */
    if (b->id == 1) {
        b->enabled = 0;
        if (!plat_open_url("http://www.minecraft.net/store?source=demo")) log_warn("Couldn't open link");
    }
}

static void demo_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    DemoData *d = s->data;
    bl_press(&d->buttons, x, y, button, demo_action);
}

static void demo_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);   /* GuiScreen.keyTyped */
}

static const ScreenClass DEMO_CLASS = {.name = "GuiScreenDemo", .init = demo_init, .draw = demo_draw, .key = demo_key,
    .mouse_down = demo_mouse_down, .close = generic_close, .pauses_game = 1};

Screen *screen_demo(void) { return screen_new(&DEMO_CLASS, xcalloc(1, sizeof(DemoData))); }

static void noop_key(Screen *s, Game *g, int key, uint32_t chr) { (void)s; (void)g; (void)key; (void)chr; }

const ScreenClass MAIN_MENU_CLASS = {.name = "GuiMainMenu", .init = main_menu_init, .draw = main_menu_draw,
    .key = noop_key, .mouse_down = main_menu_mouse_down, .close = generic_close, .pauses_game = 0};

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
    g_menu_panorama = 0.0f;
    gui_menu_displayed(&g_game);
    return screen_new(&MAIN_MENU_CLASS, d);
}

/* back to the GuiMainMenu a sub screen was opened from: the same splash and logo */
Screen *screen_main_menu_resume(void) {
    if (!g_menu_splash[0]) return screen_main_menu();
    MainMenuData *d = xcalloc(1, sizeof *d);
    snprintf(d->splash, sizeof d->splash, "%s", g_menu_splash);
    d->roll = g_menu_roll;
    d->panorama_timer = g_menu_panorama;
    gui_menu_displayed(&g_game);
    return screen_new(&MAIN_MENU_CLASS, d);
}

/* ================================================================== GuiModList
 * Forge puts a "Mods" button on the main menu and a list behind it, and it is right to: a mod that loads
 * invisibly cannot be told apart from one that failed, which is the single most common "my mods are gone"
 * report. This is FML's GuiModList for both halves of SlopCraft's modding at once - the Lua mods of mods.c, loaded
 * and failed, and the jars the optional Forge layer loaded (nothing at all in a build without it) - laid out as FML
 * lays it out: the mods on the left (GuiSlotModList: name, version, child mod count; a mod that did not load in
 * red), sort buttons above it and a search field below, and on the right the picked mod's information
 * (GuiModList.Info, a GuiScrollingList with no entries and everything in its header): the logo from its logoFile,
 * name, version, mod id and state, credits, authors, URL, child mods, and then the whole description, word-wrapped
 * to the panel and scrolled with the mouse wheel or the scrollbar. Web addresses in it are links, as
 * ForgeHooks.newChatWithLinks makes them. Where FML has a "Disable" button, which does nothing in 1.12.2, this
 * screen opens the mods folder; and with nothing installed it says where that folder is. A Forge mod that
 * config/fmlModState.properties turns off is FML's ModState.DISABLED: in red, "DISABLED" under it, "Mod State:
 * Disabled" and the line that turned it off beside it. */
#define MOD_LIST_MAX 128

typedef struct {
    char name[128];         /* GuiSlotModList's first line */
    char version[96];       /* its second: getDisplayVersion */
    char third[64];         /* its third: getChildModCountString, "Lua mod", or why it is not loaded */
    int ok;                 /* 0: it is in the list because it failed (drawn red, as FML's DISABLED) */
    int kind;               /* MOD_LUA, MOD_FORGE, MOD_LUA_FAILED, MOD_JAR, MOD_SELF */
    int index;              /* mods_*_at / forge_mod_line index */
    char id[96];
    char parent[96];        /* ModMetadata.parent: listed under that mod, not on its own */
    int config;             /* a loaded Forge mod with a config screen (IModGuiFactory.hasConfigGui) */
    int off;                /* a Forge mod config/fmlModState.properties switched off (ModState.DISABLED) */
} ModListEntry;

enum { MOD_LUA, MOD_FORGE, MOD_LUA_FAILED, MOD_JAR, MOD_SELF, MOD_LUA_OFF };

/* GuiScrollingList (Forge's own list, not vanilla's GuiSlot): both halves of the screen are one */
typedef struct {
    int left, top, bottom, width, slot_height;
    int header_height, has_header;
    float scroll, initial_click_y, scroll_factor;
    int mouse_x, mouse_y;
} FmlList;

typedef struct {
    ButtonList buttons;
    ModListEntry entries[MOD_LIST_MAX];
    int count, loaded, failed;
    int shown[MOD_LIST_MAX], shown_count;   /* GuiSlotModList.mods: filtered, sorted, no child mods */
    int selected;                           /* GuiModList.selectedMod, an entries index, -1 none */
    int sort;                               /* SortType: 0 NORMAL, 1 A_TO_Z, 2 Z_TO_A */
    int sorted;
    int list_width;
    FmlList list, info;
    int has_info;
    TextField search;
    char last_filter[TEXTFIELD_MAX + 1];
    char **lines;                           /* Info.lines: the wrapped, formatted lines; NULL entries are blank */
    int line_count;
    Texture logo;
    int logo_w, logo_h;
    int filled;
} ModListData;

static int g_mod_list_pick = -1;            /* the pick, kept across a link's GuiConfirmOpenLink */
static char g_mod_list_link[600];

static ModListEntry *mod_list_add(ModListData *d) {
    if (d->count >= MOD_LIST_MAX) return NULL;
    ModListEntry *e = &d->entries[d->count++];
    memset(e, 0, sizeof *e);
    e->ok = 1;
    return e;
}

/* Host.modList packs a mod into one line of tab separated fields; field n of it, or "". The free-text fields carry
 * their line breaks as U+001E, which become '\n' again here. */
static void forge_field(const char *line, int n, char *out, size_t len) {
    out[0] = 0;
    for (const char *p = line; p; ) {
        const char *tab = strchr(p, '\t');
        size_t l = tab ? (size_t)(tab - p) : strlen(p);
        if (n-- == 0) {
            if (l >= len) l = len - 1;
            memcpy(out, p, l);
            out[l] = 0;
            for (char *c = out; *c; c++) if (*c == '\x1e') *c = '\n';
            return;
        }
        p = tab ? tab + 1 : NULL;
    }
}

static void mod_list_fill(ModListData *d) {
    d->count = d->loaded = d->failed = 0;
    /* SlopCraft itself, first, as FML lists "Minecraft Forge" before the mods: its Config is the SlopCraft Settings
     * screen (gui_ultrafps.c), which is how normal mode reaches it without a button on a vanilla screen */
    ModListEntry *self = mod_list_add(d);
    self->kind = MOD_SELF;
    self->config = 1;
    snprintf(self->name, sizeof self->name, "SlopCraft");
    snprintf(self->version, sizeof self->version, "%s", SLOPCRAFT_BUILD);
    snprintf(self->id, sizeof self->id, "slopcraft");
    snprintf(self->third, sizeof self->third, "0 child mods");
    for (int i = 0; i < mods_count(); i++) {
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        e->kind = MOD_LUA;
        e->index = i;
        snprintf(e->name, sizeof e->name, "%s", mods_name_at(i));
        snprintf(e->version, sizeof e->version, "%s", mods_version_at(i));
        snprintf(e->id, sizeof e->id, "%s", mods_id_at(i));
        snprintf(e->third, sizeof e->third, "Lua mod");
        d->loaded++;
    }
    /* a Lua mod config/fmlModState.properties switched off: shown as the Forge layer's DISABLED mods are */
    for (int i = 0; i < mods_off_count(); i++) {
        const char *name = NULL, *version = NULL;
        const char *id = mods_off_at(i, &name, &version);
        ModListEntry *e = mod_list_add(d);
        if (!e || !id) break;
        e->ok = 0;
        e->off = 1;
        e->kind = MOD_LUA_OFF;
        e->index = i;
        snprintf(e->name, sizeof e->name, "%s", name ? name : id);
        snprintf(e->version, sizeof e->version, "%s", version ? version : "");
        snprintf(e->id, sizeof e->id, "%s", id);
        snprintf(e->third, sizeof e->third, "DISABLED");
    }
    for (int i = 0; i < mods_failed_count(); i++) {
        const char *reason = NULL;
        const char *id = mods_failed_at(i, &reason);
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        e->ok = 0;
        e->kind = MOD_LUA_FAILED;
        e->index = i;
        snprintf(e->name, sizeof e->name, "%s", id ? id : "?");
        snprintf(e->id, sizeof e->id, "%s", id ? id : "");
        snprintf(e->third, sizeof e->third, "NOT LOADED");
        d->failed++;
    }
    /* the Forge layer: nothing in a build without it, since forge_mod_count() is then an inline 0 */
    for (int i = 0; i < forge_mod_count(); i++) {
        const char *line = forge_mod_line(i);
        char state[192], disp[96];
        if (!line) break;
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        e->kind = MOD_FORGE;
        e->index = i;
        forge_field(line, 0, e->id, sizeof e->id);
        forge_field(line, 1, e->name, sizeof e->name);
        if (!e->name[0]) forge_field(line, 0, e->name, sizeof e->name);   /* no name: the id */
        forge_field(line, 2, e->version, sizeof e->version);
        forge_field(line, 10, disp, sizeof disp);
        if (disp[0]) snprintf(e->version, sizeof e->version, "%s", disp);
        forge_field(line, 6, state, sizeof state);
        forge_field(line, 11, e->parent, sizeof e->parent);
        e->ok = !strcmp(state, "loaded");
        if (e->ok) e->config = forge_mod_config(e->id, 0);
        if (!strcmp(state, "disabled")) {   /* Loader.disableRequestedMods: ModState.DISABLED, which is no error */
            e->off = 1;
            snprintf(e->third, sizeof e->third, "DISABLED");
            continue;
        }
        snprintf(e->third, sizeof e->third, "%s", e->ok ? "" : "ERRORED");
        if (e->ok) d->loaded++; else d->failed++;
    }
    /* Every .jar the Forge layer did not claim. In a build with no layer that is all of them, and in a build
     * with one it is the jars that were there when the JVM or the shim jar was not - either way the file is in
     * the player's mods folder and has to be on this screen with the reason, not only in the log. */
    for (int i = 0; i < mods_jar_count(); i++) {
        const char *file = mods_jar_at(i);
        int claimed = 0;
        if (!file || !(g_ultrafps ? ultra_forge_refusal() : forge_status())) continue;
        for (int k = 0; k < forge_mod_count(); k++) {
            char f[128];
            forge_field(forge_mod_line(k), 7, f, sizeof f);
            if (!strcmp(f, file)) { claimed = 1; break; }
        }
        if (claimed) continue;
        ModListEntry *e = mod_list_add(d);
        if (!e) break;
        e->ok = 0;
        e->kind = MOD_JAR;
        e->index = i;
        snprintf(e->name, sizeof e->name, "%s", file);
        snprintf(e->third, sizeof e->third, "NOT LOADED");
        d->failed++;
    }
    /* GuiModList's constructor: a mod whose parent is listed goes under it (ModMetadata.childMods) */
    for (int i = 0; i < d->count; i++) {
        ModListEntry *e = &d->entries[i];
        int children = 0, parent = -1;
        for (int k = 0; k < d->count; k++) {
            if (k == i) continue;
            if (d->entries[k].parent[0] && !strcmp(d->entries[k].parent, e->id) && d->entries[k].kind == MOD_FORGE) children++;
            if (e->parent[0] && d->entries[k].kind == MOD_FORGE && !strcmp(d->entries[k].id, e->parent)) parent = k;
        }
        if (parent < 0) e->parent[0] = 0;
        /* ModMetadata.getChildModCountString */
        if (e->kind == MOD_FORGE && e->ok) snprintf(e->third, sizeof e->third, "%d child mod%s", children, children == 1 ? "" : "s");
    }
}

/* ------------------------------------------------------------------ GuiScrollingList */

static int fml_list_content(const FmlList *l, int size) { return size * l->slot_height + l->header_height; }

static void fml_list_limits(FmlList *l, int content) {
    int h = content - (l->bottom - l->top - 4);
    if (h < 0) h /= 2;
    if (l->scroll < 0.0f) l->scroll = 0.0f;
    if (l->scroll > (float)h) l->scroll = (float)h;
}

/* handleMouseInput: the wheel scrolls the list under the mouse by half a slot a notch */
static void fml_list_wheel(FmlList *l, int delta) {
    int hovering = l->mouse_x >= l->left && l->mouse_x <= l->left + l->width && l->mouse_y >= l->top && l->mouse_y <= l->bottom;
    if (!hovering || !delta) return;
    l->scroll += (float)((delta > 0 ? -1 : 1) * l->slot_height / 2);
}

/* GuiScrollingList.drawScreen, up to (not including) the entries: the press handling, the scissor and the box.
 * Returns the slot clicked (or -2 for the header, with *hx / *hy set as clickHeader gets them; -1 nothing). */
static int fml_list_begin(FmlList *l, Game *g, int mx, int my, int size, int *hx, int *hy) {
    int clicked = -1;
    l->mouse_x = mx;
    l->mouse_y = my;
    int hovering = mx >= l->left && mx <= l->left + l->width && my >= l->top && my <= l->bottom;
    int bar_right = l->left + l->width, bar_left = bar_right - 6;
    int entry_left = l->left, entry_right = bar_left - 1;
    int view = l->bottom - l->top, border = 4;
    int content = fml_list_content(l, size);
    if (plat_mouse_down(0) || game_script_button_held(0)) {   /* Mouse.isButtonDown(0), a script's "down 0" too */
        if (l->initial_click_y == -1.0f) {
            if (hovering) {
                int list_y = my - l->top - l->header_height + (int)l->scroll - border;
                int slot = list_y / l->slot_height;
                if (mx >= entry_left && mx <= entry_right && slot >= 0 && list_y >= 0 && slot < size) clicked = slot;
                else if (mx >= entry_left && mx <= entry_right && list_y < 0) {
                    clicked = -2;
                    *hx = mx - entry_left;
                    *hy = my - l->top + (int)l->scroll - border;
                }
                if (mx >= bar_left && mx <= bar_right) {
                    l->scroll_factor = -1.0f;
                    int scroll_height = content - view - border;
                    if (scroll_height < 1) scroll_height = 1;
                    int bar = (int)((float)(view * view) / (float)content);
                    if (bar < 32) bar = 32;
                    if (bar > view - border * 2) bar = view - border * 2;
                    l->scroll_factor /= (float)(view - bar) / (float)scroll_height;
                } else {
                    l->scroll_factor = 1.0f;
                }
                l->initial_click_y = (float)my;
            } else {
                l->initial_click_y = -2.0f;
            }
        } else if (l->initial_click_y >= 0.0f) {
            l->scroll -= ((float)my - l->initial_click_y) * l->scroll_factor;
            l->initial_click_y = (float)my;
        }
    } else {
        l->initial_click_y = -1.0f;
    }
    fml_list_limits(l, content);
    /* glScissor in window pixels around the box */
    double sw = (double)g->display_width / g->scaled_width, sh = (double)g->display_height / g->scaled_height;
    glEnable(GL_SCISSOR_TEST);
    glScissor((int)(l->left * sw), (int)(g->display_height - l->bottom * sh), (int)(l->width * sw), (int)(view * sh));
    if (g->world) {
        gui_draw_gradient(l->left, l->top, l->left + l->width, l->bottom, 0xC0101010u, 0xD0101010u);
    } else {
        /* the dark dirt, scrolling with the list */
        glDisable(GL_LIGHTING);
        glDisable(GL_FOG);
        tex_bind("textures/gui/options_background.png");
        int right = l->left + l->width;
        float s = (float)(int)l->scroll;
        glBegin(GL_QUADS);
        glColor4ub(0x20, 0x20, 0x20, 0xFF);
        glTexCoord2f(l->left / 32.0f, (l->bottom + s) / 32.0f); glVertex2i(l->left, l->bottom);
        glTexCoord2f(right / 32.0f, (l->bottom + s) / 32.0f); glVertex2i(right, l->bottom);
        glTexCoord2f(right / 32.0f, (l->top + s) / 32.0f); glVertex2i(right, l->top);
        glTexCoord2f(l->left / 32.0f, (l->top + s) / 32.0f); glVertex2i(l->left, l->top);
        glEnd();
        glColor4f(1, 1, 1, 1);
    }
    return clicked;
}

/* the rest of drawScreen: the scrollbar, then the scissor off */
static void fml_list_end(FmlList *l, int size) {
    int view = l->bottom - l->top, border = 4;
    int content = fml_list_content(l, size);
    int bar_right = l->left + l->width, bar_left = bar_right - 6;
    int extra = content + border - view;
    if (extra > 0) {
        int h = view * view / content;
        if (h < 32) h = 32;
        if (h > view - border * 2) h = view - border * 2;
        int bar_top = (int)l->scroll * (view - h) / extra + l->top;
        if (bar_top < l->top) bar_top = l->top;
        gui_draw_rect(bar_left, l->top, bar_right, l->bottom, 0xFF000000u);
        gui_draw_rect(bar_left, bar_top, bar_right, bar_top + h, 0xFF808080u);
        gui_draw_rect(bar_left, bar_top, bar_right - 1, bar_top + h - 1, 0xFFC0C0C0u);
    }
    glDisable(GL_SCISSOR_TEST);
}

/* ------------------------------------------------------------------ GuiModList.Info */

static int is_url_word(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

/* ForgeHooks.URL_PATTERN, (?:(https?)://)?((?:[\w\d-]+\.)+[a-z]{2,}(?::\d+)?(?:/[^\s]*)?), matched at s: the
 * length of the match, 0 for none */
static int url_match(const char *s) {
    int j = 0;
    if (!strncmp(s, "http://", 7)) j = 7;
    else if (!strncmp(s, "https://", 8)) j = 8;
    int ends[64], n = 0;                           /* where a "label." run ends, for the backtracking */
    for (int k = j; n < 64; ) {
        int e = k;
        while (is_url_word(s[e])) e++;
        if (e == k || s[e] != '.') break;
        ends[n++] = e + 1;
        k = e + 1;
    }
    for (int i = n - 1; i >= 0; i--) {             /* greedy labels, then [a-z]{2,} */
        int t = ends[i], e = t;
        while (s[e] >= 'a' && s[e] <= 'z') e++;
        if (e - t < 2) continue;
        if (s[e] == ':' && isdigit((unsigned char)s[e + 1])) { e++; while (isdigit((unsigned char)s[e])) e++; }
        if (s[e] == '/') while (s[e] && s[e] != ' ' && s[e] != '\n' && s[e] != '\t') e++;
        return e;
    }
    return 0;
}

/* ForgeHooks.newChatWithLinks, as text: every web address blue and underlined (its click is found again by
 * position, mod_list_link_at) */
static void add_links(const char *in, char *out, size_t n) {
    size_t o = 0;
    for (const char *p = in; *p && o + 16 < n; ) {
        int m = (p == in || !is_url_word(p[-1])) ? url_match(p) : 0;
        if (m > 0 && o + (size_t)m + 16 < n) {
            o += (size_t)snprintf(out + o, n - o, "\xc2\xa7" "9" "\xc2\xa7" "n%.*s" "\xc2\xa7" "r", m, p);
            p += m;
        } else {
            out[o++] = *p++;
        }
    }
    out[o] = 0;
}

static void info_add(ModListData *d, const char *line) {
    d->lines = xrealloc(d->lines, sizeof *d->lines * (size_t)(d->line_count + 1));
    d->lines[d->line_count++] = line ? xstrdup(line) : NULL;
}

/* Info.resizeContent: one of GuiModList's lines, linked and wrapped to the panel (NULL: a blank line); links 0 for
 * a line of SlopCraft's own that names files, which newChatWithLinks would take for web addresses */
static void info_text(ModListData *d, const char *text, int links) {
    if (!text) { info_add(d, NULL); return; }
    size_t n = strlen(text) * 2 + 64;
    char *linked = xmalloc(n), *wrapped = xmalloc(n * 2);
    if (links) add_links(text, linked, n);
    else snprintf(linked, n, "%s", text);
    /* Info.resizeContent wraps at listWidth - 8, which runs the text 2 px under the scrollbar; 12 keeps it clear */
    font_wrap(linked, d->info.width - 12, wrapped, (int)(n * 2));
    if (!linked[0]) { free(linked); free(wrapped); return; }
    for (char *p = wrapped; p; ) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        info_add(d, p);
        p = nl ? nl + 1 : NULL;
    }
    free(linked);
    free(wrapped);
}

static void info_line(ModListData *d, const char *text) { info_text(d, text, 1); }

static void info_free(ModListData *d) {
    for (int i = 0; i < d->line_count; i++) free(d->lines[i]);
    free(d->lines);
    d->lines = NULL;
    d->line_count = 0;
    if (d->logo.id) glDeleteTextures(1, &d->logo.id);
    d->logo.id = 0;
    d->has_info = 0;
}

/* the mod's logoFile (a Forge mod's from its jar, FMLFileResourcePack.getPackImage; a Lua mod's from mod.json) */
static void info_logo(ModListData *d, const ModListEntry *e) {
    size_t len = 0;
    uint8_t *png = NULL;
    if (e->kind == MOD_LUA) png = mods_logo_at(e->index, &len);
    else if (e->kind == MOD_FORGE) {
        char logo[256];
        forge_field(forge_mod_line(e->index), 9, logo, sizeof logo);
        if (logo[0]) png = mods_forge_jar_file(e->id, logo, &len);
    }
    if (!png) return;
    int w, h;
    uint8_t *rgba = png_decode(png, len, &w, &h);
    free(png);
    if (!rgba) return;
    d->logo = tex_create(rgba, w, h, 0, 1);
    free(rgba);
    /* Info.getHeaderHeight: shrunk to fit 200x65 */
    double sx = w / 200.0, sy = h / 65.0, scale = 1.0;
    if (sx > 1 || sy > 1) scale = 1.0 / (sx > sy ? sx : sy);
    d->logo_w = (int)(w * scale);
    d->logo_h = (int)(h * scale);
}

/* GuiModList.updateCache: the picked mod's lines */
static void mod_list_update_cache(ModListData *d, Screen *s) {
    Button *config = bl_find(&d->buttons, 20);
    info_free(d);
    if (config) config->visible = 0;
    if (d->selected < 0 || d->selected >= d->count) return;
    ModListEntry *e = &d->entries[d->selected];
    d->has_info = 1;
    /* new Info(width - listWidth - 30, ...): GuiScrollingList(width, height, 32, height - 88 + 4, listWidth + 20, 60) */
    memset(&d->info, 0, sizeof d->info);
    d->info.width = s->width - d->list_width - 30;
    d->info.top = 32;
    d->info.bottom = s->height - 88 + 4;
    d->info.left = d->list_width + 20;
    d->info.slot_height = 60;
    d->info.initial_click_y = -2.0f;
    info_logo(d, e);
    char line[2048];
    if (e->kind == MOD_FORGE) {
        const char *ml = forge_mod_line(e->index);
        char version[96], disp[96], authors[512], url[512], credits[512], state[256], autogen[8], file[160];
        forge_field(ml, 2, version, sizeof version);
        forge_field(ml, 10, disp, sizeof disp);
        forge_field(ml, 3, authors, sizeof authors);
        forge_field(ml, 5, url, sizeof url);
        forge_field(ml, 6, state, sizeof state);
        forge_field(ml, 7, file, sizeof file);
        forge_field(ml, 8, credits, sizeof credits);
        forge_field(ml, 12, autogen, sizeof autogen);
        const char *mod_state = e->ok ? "Available" : e->off ? "Disabled" : "Errored";   /* Loader.getModState */
        if (config) { config->visible = 1; config->enabled = e->config; }
        if (autogen[0] != '1') {
            info_line(d, e->name);
            snprintf(line, sizeof line, "Version: %s (%s)", disp[0] ? disp : version, version);
            info_line(d, line);
            snprintf(line, sizeof line, "Mod ID: '%s' Mod State: %s", e->id, mod_state);
            info_line(d, line);
            if (credits[0]) { snprintf(line, sizeof line, "Credits: %s", credits); info_line(d, line); }
            snprintf(line, sizeof line, "Authors: %s", authors);
            info_line(d, line);
            snprintf(line, sizeof line, "URL: %s", url);
            info_line(d, line);
            /* metadata.getChildModList */
            line[0] = 0;
            for (int k = 0; k < d->count; k++) {
                if (d->entries[k].kind != MOD_FORGE || strcmp(d->entries[k].parent, e->id)) continue;
                size_t at = strlen(line);
                snprintf(line + at, sizeof line - at, "%s%s", at ? ", " : "Child mods: ", d->entries[k].name);
            }
            info_line(d, line[0] ? line : "No child mods for this mod");
            if (e->off)
                snprintf(line, sizeof line, "\xc2\xa7" "cTurned off by the line %s=false in config/fmlModState.properties", e->id);
            else if (!e->ok)
                snprintf(line, sizeof line, "\xc2\xa7" "c%s", state);
            if (!e->ok) info_text(d, line, e->off ? 0 : 1);
            info_line(d, NULL);
            size_t dl = (ml ? strlen(ml) : 0) + 1;   /* forge_field takes a missing line as empty fields */
            char *desc = xmalloc(dl);
            forge_field(ml, 4, desc, dl);
            info_line(d, desc);
            free(desc);
        } else {
            snprintf(line, sizeof line, "\xc2\xa7" "f%s", e->name);
            info_line(d, line);
            snprintf(line, sizeof line, "\xc2\xa7" "fVersion: %s", version);
            info_line(d, line);
            snprintf(line, sizeof line, "\xc2\xa7" "fMod State: %s", mod_state);
            info_line(d, line);
            if (!e->ok) { snprintf(line, sizeof line, "\xc2\xa7" "c%s", state); info_line(d, line); }
            info_line(d, NULL);
            info_line(d, "\xc2\xa7" "cNo mod information found");
            info_line(d, "\xc2\xa7" "cAsk your mod author to provide a mod mcmod.info file");
        }
    } else if (e->kind == MOD_LUA) {
        const char *credits = mods_info_at(e->index, 2);
        info_line(d, e->name);
        snprintf(line, sizeof line, "Version: %s (%s)", e->version, e->version);
        info_line(d, line);
        snprintf(line, sizeof line, "Mod ID: '%s' Mod State: Available", e->id);
        info_line(d, line);
        if (credits[0]) { snprintf(line, sizeof line, "Credits: %s", credits); info_line(d, line); }
        snprintf(line, sizeof line, "Authors: %s", mods_info_at(e->index, 0));
        info_line(d, line);
        snprintf(line, sizeof line, "URL: %s", mods_info_at(e->index, 1));
        info_line(d, line);
        info_line(d, "No child mods for this mod");
        info_line(d, NULL);
        info_line(d, mods_desc_at(e->index));
    } else if (e->kind == MOD_LUA_OFF) {
        info_line(d, e->name);
        snprintf(line, sizeof line, "Version: %s (%s)", e->version, e->version);
        info_line(d, line);
        snprintf(line, sizeof line, "Mod ID: '%s' Mod State: Disabled", e->id);
        info_line(d, line);
        info_line(d, "No child mods for this mod");
        snprintf(line, sizeof line, "\xc2\xa7" "cTurned off by the line %s=false in config/fmlModState.properties", e->id);
        info_text(d, line, 0);
    } else if (e->kind == MOD_SELF) {
        if (config) { config->visible = 1; config->enabled = 1; }
        info_line(d, e->name);
        snprintf(line, sizeof line, "Version: %s (%s)", e->version, e->version);
        info_line(d, line);
        info_line(d, "Mod ID: 'slopcraft' Mod State: Available");
        info_line(d, "No child mods for this mod");
        info_line(d, NULL);
        info_line(d, "Minecraft 1.12.2, reimplemented in C.");
        info_line(d, NULL);
        info_line(d, g_ultrafps ? "Config: the UltraFPS settings and the memory profile."
                                : "Config: SlopCraft's own settings - the memory profile, which changes how much memory "
                                  "the game keeps, never a world, a save or the picture.");
    } else {
        /* a mod that never loaded: what it is and why, which is the point of listing it */
        const char *reason = NULL;
        if (e->kind == MOD_LUA_FAILED) mods_failed_at(e->index, &reason);
        else reason = g_ultrafps ? ultra_forge_refusal() : forge_status();   /* --ultrafps: no Forge layer */
        snprintf(line, sizeof line, "\xc2\xa7" "f%s", e->name);
        info_line(d, line);
        info_line(d, e->kind == MOD_JAR ? "\xc2\xa7" "fA Forge mod (.jar)" : "\xc2\xa7" "fA Lua mod");
        info_line(d, "\xc2\xa7" "fMod State: Errored");
        info_line(d, NULL);
        snprintf(line, sizeof line, "\xc2\xa7" "c%s", reason ? reason : "");
        info_line(d, line);
    }
    /* Info's setHeaderInfo(true, getHeaderHeight()) */
    int h = d->logo.id ? d->logo_h + 10 : 0;
    h += d->line_count * 10;
    if (h < d->info.bottom - d->info.top - 8) h = d->info.bottom - d->info.top - 8;
    d->info.header_height = h;
    d->info.has_header = 1;
}

/* Info.drawHeader */
static void info_draw_header(ModListData *d, int top) {
    FmlList *l = &d->info;
    if (d->logo.id) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1, 1, 1, 1);
        glBindTexture(GL_TEXTURE_2D, d->logo.id);
        int x = l->left + l->width / 2 - d->logo_w / 2;
        glBegin(GL_QUADS);
        glTexCoord2f(0, 1); glVertex2i(x, top + d->logo_h);
        glTexCoord2f(1, 1); glVertex2i(x + d->logo_w, top + d->logo_h);
        glTexCoord2f(1, 0); glVertex2i(x + d->logo_w, top);
        glTexCoord2f(0, 0); glVertex2i(x, top);
        glEnd();
        glDisable(GL_BLEND);
        top += d->logo_h + 10;
    }
    for (int i = 0; i < d->line_count; i++) {
        if (d->lines[i] && top + 10 >= l->top && top <= l->bottom) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            font_draw_shadow(d->lines[i], (float)(l->left + 4), (float)top, 0xFFFFFF);
            glDisable(GL_BLEND);
        }
        top += 10;
    }
}

/* GuiConfirmOpenLink's answer: open it or not, then back to the list with the same mod picked */
static void link_confirmed(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    if (yes) plat_open_url(g_mod_list_link);
    game_display_screen(g, screen_mod_list());
}

/* Info.clickHeader: the link under (x, y) of the header, opened as GuiScreen.handleComponentClick opens it */
static void info_click_header(ModListData *d, Game *g, int x, int y) {
    int offset = y;
    if (d->logo.id) offset -= d->logo_h + 10;
    if (offset <= 0) return;
    int idx = offset / 10;
    if (idx >= d->line_count || !d->lines[idx]) return;
    /* the plain text of the line and the links in it: a run that starts with section-sign 9 then n */
    const char *s = d->lines[idx];
    char plain[2048], url[600];
    int px = 0, k = -4;
    size_t n = 0;
    for (const char *p = s; *p && n + 1 < sizeof plain; ) {
        if ((uint8_t)p[0] == 0xC2 && (uint8_t)p[1] == 0xA7 && p[2]) {
            if (p[2] == '9' && (uint8_t)p[3] == 0xC2 && (uint8_t)p[4] == 0xA7 && p[5] == 'n') {
                /* a link: its text runs to the next section sign */
                const char *q = p + 6, *end = q;
                while (*end && !((uint8_t)end[0] == 0xC2 && (uint8_t)end[1] == 0xA7)) end++;
                snprintf(plain + n, sizeof plain - n, "%.*s", (int)(end - q), q);
                int w = font_width(plain + n);
                n += strlen(plain + n);
                if (x >= k + px && x < k + px + w) {
                    snprintf(url, sizeof url, "%.*s", (int)(end - q), q);
                    goto found;
                }
                px += w;
                p = end;
                continue;
            }
            p += 3;
            continue;
        }
        char one[8];
        uint8_t lead = (uint8_t)p[0];
        const char *q = p + (lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4);
        for (const char *r = p + 1; r < q; r++) if (!*r) { q = r; break; }
        snprintf(one, sizeof one, "%.*s", (int)(q - p), p);
        px += font_width(one);
        memcpy(plain + n, p, (size_t)(q - p));
        n += (size_t)(q - p);
        plain[n] = 0;
        p = q;
    }
    return;
found:
    if (!g_options.chat_links) return;
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
        /* newChatWithLinks: an address without a scheme opens as http:// */
        char tmp[600];
        snprintf(tmp, sizeof tmp, "http://%s", url);
        snprintf(url, sizeof url, "%s", tmp);
    }
    snprintf(g_mod_list_link, sizeof g_mod_list_link, "%s", url);
    if (g_options.chat_links_prompt) {
        g_mod_list_pick = d->selected;
        game_display_screen(g, screen_confirm_open_link(link_confirmed, url, 31102009, "", 0));
    } else {
        plat_open_url(url);
    }
}

/* ------------------------------------------------------------------ GuiModList */

static const char *fml_text(const char *key, const char *fallback) { return i18n_has(key) ? i18n(key) : fallback; }

static int ci_contains(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return 1;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}

static ModListData *g_sort_data;
static int mod_cmp(const void *a, const void *b) {
    const ModListEntry *x = &g_sort_data->entries[*(const int *)a], *y = &g_sort_data->entries[*(const int *)b];
    char nx[128], ny[128];
    /* SortType.compare on StringUtils.stripControlCodes(name).toLowerCase() */
    snprintf(nx, sizeof nx, "%s", x->name);
    snprintf(ny, sizeof ny, "%s", y->name);
    for (char *c = nx; *c; c++) *c = (char)tolower((unsigned char)*c);
    for (char *c = ny; *c; c++) *c = (char)tolower((unsigned char)*c);
    int r = strcmp(nx, ny);
    if (!r) r = *(const int *)a - *(const int *)b;   /* qsort is not stable; Collections.sort is */
    return g_sort_data->sort == 2 ? -r : r;
}

/* reloadMods + Collections.sort(mods, sortType): the filter is the search field, child mods are left out */
static void mod_list_reload(ModListData *d) {
    d->shown_count = 0;
    for (int i = 0; i < d->count; i++)
        if (!d->entries[i].parent[0] && ci_contains(d->entries[i].name, d->search.text)) d->shown[d->shown_count++] = i;
    if (d->sort) {
        g_sort_data = d;
        qsort(d->shown, (size_t)d->shown_count, sizeof d->shown[0], mod_cmp);
    }
    snprintf(d->last_filter, sizeof d->last_filter, "%s", d->search.text);
    d->sorted = 1;
}

static void mod_list_init(Screen *s, Game *g) {
    (void)g;
    ModListData *d = s->data;
    if (!d->filled) {
        mod_list_fill(d);
        d->filled = 1;
        d->selected = g_mod_list_pick >= 0 && g_mod_list_pick < d->count ? g_mod_list_pick : -1;
        g_mod_list_pick = -1;
    }
    /* initGui: the list as wide as the widest name or version wants, at most 150 */
    int slot_height = 35;
    d->list_width = 0;
    for (int i = 0; i < d->count; i++) {
        int w1 = font_width(d->entries[i].name) + 10, w2 = font_width(d->entries[i].version) + 5 + slot_height;
        if (w1 > d->list_width) d->list_width = w1;
        if (w2 > d->list_width) d->list_width = w2;
    }
    if (d->list_width > 150) d->list_width = 150;
    if (d->list_width < 100) d->list_width = 100;   /* room for the three sort buttons and "Open mods folder" */
    float scroll = d->list.scroll;
    memset(&d->list, 0, sizeof d->list);
    d->list.width = d->list_width;
    d->list.top = 32;
    d->list.bottom = s->height - 88 + 4;
    d->list.left = 10;
    d->list.slot_height = slot_height;
    d->list.scroll = scroll;
    d->list.initial_click_y = -2.0f;
    int list_right = d->list.left + d->list.width;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 6, (list_right + s->width) / 2 - 100, s->height - 38, 200, 20, i18n("gui.done"));
    bl_add(&d->buttons, 20, 10, s->height - 49, d->list_width, 20, "Config");
    bl_add(&d->buttons, 21, 10, s->height - 27, d->list_width, 20, "Open mods folder");
    /* the search field keeps its text and focus over a resize */
    char text[TEXTFIELD_MAX + 1];
    snprintf(text, sizeof text, "%s", d->search.text);
    textfield_init(&d->search, 12, d->list.bottom + 17, d->list_width - 4, 14, 32);
    textfield_set(&d->search, text);
    d->search.focused = 1;
    int bw = d->list_width / 3, x = 10;
    const char *labels[3] = {fml_text("fml.menu.mods.normal", "Normal"), "A-Z", "Z-A"};
    for (int i = 0; i < 3; i++) {
        Button *b = bl_add(&d->buttons, 30 + i, x, 10, bw - 1, 20, labels[i]);
        if (b) b->enabled = d->sort != i;
        x += bw + 1;
    }
    mod_list_reload(d);
    mod_list_update_cache(d, s);
}

static void mod_list_tick(Screen *s, Game *g) {
    (void)g;
    ModListData *d = s->data;
    textfield_tick(&d->search);
    if (strcmp(d->search.text, d->last_filter)) d->sorted = 0;
    if (!d->sorted) mod_list_reload(d);
}

/* GuiSlotModList.drawSlot */
static void mod_list_draw_slot(ModListData *d, const ModListEntry *e, int top, int height) {
    char t[192];
    int left = d->list.left, lw = d->list_width;
    uint32_t c1 = e->ok ? 0xFFFFFF : 0xFF2222, c2 = e->ok ? 0xCCCCCC : 0xFF2222;
    font_trim(e->name, lw - 10, t, (int)sizeof t);
    font_draw(t, (float)(left + 3), (float)(top + 2), c1);
    font_trim(e->version, lw - (5 + height), t, (int)sizeof t);
    font_draw(t, (float)(left + 3), (float)(top + 12), c2);
    font_trim(e->third, lw - 10, t, (int)sizeof t);
    font_draw(t, (float)(left + 3), (float)(top + 22), c2);
}

static void mod_list_select(ModListData *d, Screen *s, int entry) {
    if (entry == d->selected) return;
    d->selected = entry;
    mod_list_update_cache(d, s);
}

static void mod_list_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ModListData *d = s->data;
    int hx = 0, hy = 0;
    /* modList.drawScreen: GuiSlotModList.drawBackground is the screen's default background */
    gui_draw_default_background(g);
    FmlList *l = &d->list;
    l->header_height = 0;
    int size = d->shown_count;
    int clicked = fml_list_begin(l, g, mx, my, size, &hx, &hy);
    if (clicked >= 0) mod_list_select(d, s, d->shown[clicked]);
    int base = l->top + 4 - (int)l->scroll;
    int entry_right = l->left + l->width - 6 - 1;
    for (int i = 0; i < size; i++) {
        int top = base + i * l->slot_height, buffer = l->slot_height - 4;
        if (top > l->bottom || top + buffer < l->top) continue;
        if (d->shown[i] == d->selected) {
            gui_draw_rect(l->left, top - 2, entry_right, top + buffer + 2, 0xFF808080u);
            gui_draw_rect(l->left + 1, top - 1, entry_right - 1, top + buffer + 1, 0xFF000000u);
        }
        mod_list_draw_slot(d, &d->entries[d->shown[i]], top, buffer);
    }
    fml_list_end(l, size);
    /* modInfo.drawScreen */
    if (d->has_info) {
        FmlList *in = &d->info;
        int c = fml_list_begin(in, g, mx, my, 0, &hx, &hy);
        info_draw_header(d, in->top + 4 - (int)in->scroll);
        fml_list_end(in, 0);
        if (c == -2) { info_click_header(d, g, hx, hy); return; }
    } else if (d->count <= 1) {   /* SlopCraft's own entry alone */
        /* nothing installed: where to put mods, where FML would show a mod's information */
        int cx = (d->list.left + d->list.width + s->width) / 2, cy = s->height / 2 - 30;
        char line[1200];
        font_draw_centered("No mods are loaded.", cx, cy - 20, 0xFFFFFF);
        snprintf(line, sizeof line, "%s/mods", g->game_dir);
        font_draw_centered(line, cx, cy - 4, 0xA0A0A0);
        font_draw_centered("Put a mod directory or .zip there for the Lua API,", cx, cy + 12, 0x808080);
        font_draw_centered("or a .jar for the Forge layer, then restart the game.", cx, cy + 24, 0x808080);
    }
    int left = (s->width - d->list_width - 38) / 2 + d->list_width + 30;
    font_draw_centered("Mod List", left, 16, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
    const char *text = fml_text("fml.menu.mods.search", "Search:");
    font_draw(text, (float)((10 + d->list.left + d->list.width) / 2 - font_width(text) / 2), (float)(d->list.bottom + 5), 0xFFFFFF);
    textfield_draw(&d->search);
}

static void mod_list_action(Screen *s, Game *g, Button *b) {   /* GuiModList.actionPerformed */
    ModListData *d = s->data;
    if (b->id >= 30 && b->id <= 32) {        /* SortType */
        d->sort = b->id - 30;
        for (int i = 0; i < 3; i++) { Button *o = bl_find(&d->buttons, 30 + i); if (o) o->enabled = d->sort != i; }
        d->sorted = 0;
        mod_list_reload(d);
        return;
    }
    if (b->id == 6) { game_display_screen(g, screen_main_menu_resume()); return; }
    if (b->id == 20) {
        if (d->selected >= 0 && d->selected < d->count && d->entries[d->selected].kind == MOD_SELF)
            game_display_screen(g, screen_slopcraft_settings_from_mods());
        else if (d->selected >= 0 && d->selected < d->count && d->entries[d->selected].config)
            forge_mod_config(d->entries[d->selected].id, 1);
        return;
    }
    if (b->id == 21) {
        char dir[1200];
        snprintf(dir, sizeof dir, "%s/mods", g->game_dir);
        dir_create_all(dir);          /* the point of the button is that it exists afterwards */
        plat_open_url(dir);
    }
}

/* GuiModList.mouseClicked: super.mouseClicked (the buttons), then the search field */
static void mod_list_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ModListData *d = s->data;
    /* GuiModList.mouseClicked: super.mouseClicked, then - [forgegui5] whatever the loop did - search.mouseClicked
     * (setCanLoseFocus(true): a press outside it takes its focus) and a right click in it empties it */
    if (bl_press(&d->buttons, x, y, button, mod_list_action) == 2) return;
    textfield_click(&d->search, x, y, button);
    if (button == 1 && x >= d->search.x && x < d->search.x + d->search.w && y >= d->search.y && y < d->search.y + d->search.h)
        textfield_set(&d->search, "");
}

static void mod_list_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    ModListData *d = s->data;
    if (d->has_info) fml_list_wheel(&d->info, delta);
    fml_list_wheel(&d->list, delta);
}

static void mod_list_key(Screen *s, Game *g, int key, uint32_t chr) {
    ModListData *d = s->data;
    if (key == KEY_ESCAPE) { game_display_screen(g, screen_main_menu_resume()); return; }
    textfield_key(&d->search, key, chr);
}

static void mod_list_close(Screen *s, Game *g) {
    ModListData *d = s->data;
    if (d) info_free(d);
    generic_close(s, g);
}

const ScreenClass MOD_LIST_CLASS = {.name = "GuiModList", .init = mod_list_init, .draw = mod_list_draw,
    .tick = mod_list_tick, .key = mod_list_key, .mouse_down = mod_list_mouse_down, .wheel = mod_list_wheel,
    .close = mod_list_close, .pauses_game = 0};

Screen *screen_mod_list(void) {
    ModListData *d = xcalloc(1, sizeof(ModListData));
    d->selected = -1;
    return screen_new(&MOD_LIST_CLASS, d);
}

Screen *screen_mod_list_back(void) {
    g_mod_list_pick = 0;   /* mod_list_fill's first entry is SlopCraft's own */
    return screen_mod_list();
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

#include "gui_dateformats.h"

/* Locale.getDefault(Locale.Category.FORMAT) as Java 8 finds it: the user's regional format on Windows
 * (GetUserDefaultLocaleName), LC_ALL / LC_CTYPE / LANG elsewhere ("C" and "POSIX" are English); the language in
 * Java's old codes (iw, in, ji) */
static void java_format_locale(char *lang, size_t ln, char *country, size_t cn) {
    char name[96] = "";
#ifdef _WIN32
    static int (WINAPI *get_name)(WCHAR *, int);
    static int looked;
    if (!looked) {
        looked = 1;
        HMODULE k = GetModuleHandleA("kernel32.dll");
        if (k) get_name = (int (WINAPI *)(WCHAR *, int))(void (*)(void))GetProcAddress(k, "GetUserDefaultLocaleName");
    }
    WCHAR w[85];
    if (get_name && get_name(w, 85) > 0) {
        size_t i = 0;
        for (; w[i] && i + 1 < sizeof name; i++) name[i] = w[i] < 128 ? (char)(w[i] == '-' ? '_' : w[i]) : '?';
        name[i] = 0;
    }
#else
    const char *e = getenv("LC_ALL");
    if (!e || !*e) e = getenv("LC_CTYPE");
    if (!e || !*e) e = getenv("LANG");
    snprintf(name, sizeof name, "%s", e ? e : "");
#endif
    name[strcspn(name, ".@")] = 0;   /* the encoding and modifier */
    if (!name[0] || !strcmp(name, "C") || !strcmp(name, "POSIX")) snprintf(name, sizeof name, "en");
    /* language_[Script_]COUNTRY: the first part and the last two-letter upper-case one */
    char *us = strchr(name, '_');
    if (us) *us = 0;
    snprintf(lang, ln, "%s", name);
    for (char *p = lang; *p; p++) *p = (char)tolower((unsigned char)*p);
    country[0] = 0;
    for (char *p = us ? us + 1 : NULL; p && *p;) {
        char *next = strchr(p, '_');
        size_t l = next ? (size_t)(next - p) : strlen(p);
        if (l == 2 || l == 3) snprintf(country, cn, "%.*s", (int)l, p);
        p = next ? next + 1 : NULL;
    }
    if (!strcmp(lang, "he")) snprintf(lang, ln, "iw");
    else if (!strcmp(lang, "id")) snprintf(lang, ln, "in");
    else if (!strcmp(lang, "yi")) snprintf(lang, ln, "ji");
    else if (!strcmp(lang, "nb") || !strcmp(lang, "nn")) snprintf(lang, ln, "no");
}

/* new SimpleDateFormat().format(date) for the default locale: the locale's DateFormat.SHORT pattern ("M/d/yy h:mm a"
 * in English), language_COUNTRY first, then the language alone, then the root's */
static void format_date(int64_t millis, char *out, size_t n) {
    static int pick = -1;
    if (pick < 0) {
        char lang[16], country[8], key[32];
        java_format_locale(lang, sizeof lang, country, sizeof country);
        snprintf(key, sizeof key, "%s_%s", lang, country);
        int count = (int)(sizeof JAVA_DATE_FORMATS / sizeof JAVA_DATE_FORMATS[0]);
        pick = 0;
        for (int i = 0; i < count; i++) if (!strcmp(JAVA_DATE_FORMATS[i].locale, lang)) pick = i;
        if (country[0]) for (int i = 0; i < count; i++) if (!strcmp(JAVA_DATE_FORMATS[i].locale, key)) pick = i;
    }
    time_t t = (time_t)(millis / 1000);
    struct tm *lt = util_localtime(&t, &(struct tm){0});
    if (!lt) { snprintf(out, n, "?"); return; }
    const char *p = JAVA_DATE_FORMATS[pick].pattern;
    size_t o = 0;
    out[0] = 0;
    #define PUT(...) do { if (o < n) { int w_ = snprintf(out + o, n - o, __VA_ARGS__); if (w_ > 0) o += (size_t)w_; } } while (0)
    while (*p) {
        if (*p == '\'') {   /* 'literal', '' a quote */
            if (p[1] == '\'') { PUT("'"); p += 2; continue; }
            const char *end = strchr(p + 1, '\'');
            size_t l = end ? (size_t)(end - p - 1) : strlen(p + 1);
            PUT("%.*s", (int)l, p + 1);
            p = end ? end + 1 : p + 1 + l;
            continue;
        }
        if (!isalpha((unsigned char)*p)) { PUT("%c", *p); p++; continue; }
        char c = *p;
        int count = 0;
        while (*p == c) { count++; p++; }
        int hour12 = lt->tm_hour % 12 == 0 ? 12 : lt->tm_hour % 12;
        switch (c) {
        case 'y':   /* two letters: the last two digits; otherwise the whole year */
            if (count == 2) PUT("%02d", (lt->tm_year + 1900) % 100);
            else PUT("%0*d", count, lt->tm_year + 1900);
            break;
        case 'M': PUT("%0*d", count, lt->tm_mon + 1); break;
        case 'd': PUT("%0*d", count, lt->tm_mday); break;
        case 'H': PUT("%0*d", count, lt->tm_hour); break;
        case 'h': PUT("%0*d", count, hour12); break;
        case 'm': PUT("%0*d", count, lt->tm_min); break;
        case 'a': PUT("%s", lt->tm_hour < 12 ? JAVA_DATE_FORMATS[pick].am : JAVA_DATE_FORMATS[pick].pm); break;
        default: break;
        }
    }
    #undef PUT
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

static Screen *screen_world_edit(const char *folder);
static Screen *screen_create_world_copy(const char *folder);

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

static void world_select_action(Screen *s, Game *g, Button *b) {   /* GuiWorldSelection.actionPerformed */
    WorldSelectData *d = s->data;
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

static void world_select_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    WorldSelectData *d = s->data;
    /* GuiWorldSelection.mouseClicked: super.mouseClicked, then - [forgegui5] whatever the loop did -
     * GuiListExtended.mouseClicked -> GuiListWorldSelectionEntry.mousePressed, for any mouse button */
    if (bl_press(&d->buttons, x, y, button, world_select_action) == 2) return;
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

const ScreenClass WORLD_SELECT_CLASS = {.name = "GuiWorldSelection", .init = world_select_init,
    .draw = world_select_draw, .key = world_select_key, .mouse_down = world_select_mouse_down,
    .mouse_up = world_select_mouse_up, .wheel = world_select_wheel, .close = world_select_close, .pauses_game = 1};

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

static void world_edit_action(Screen *s, Game *g, Button *b) {   /* GuiWorldEdit.actionPerformed */
    WorldEditData *d = s->data;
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

static void world_edit_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    WorldEditData *d = s->data;
    /* GuiWorldEdit.mouseClicked: super.mouseClicked, then nameEdit.mouseClicked ([forgegui5] whatever the loop did) */
    if (bl_press(&d->buttons, x, y, button, world_edit_action) == 2) return;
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
    if ((key == KEY_RETURN || key == 156) && save && save->enabled) {   /* Enter or keypad Enter */
        world_edit_save(g, d);
        game_display_screen(g, screen_world_select());
    }
}

static const ScreenClass WORLD_EDIT_CLASS = {.name = "GuiWorldEdit", .init = world_edit_init, .draw = world_edit_draw,
    .tick = world_edit_tick, .key = world_edit_key, .mouse_down = world_edit_mouse_down, .close = generic_close,
    .pauses_game = 1};

static Screen *screen_world_edit(const char *folder) {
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
        /* while (saveLoader.getWorldInfo(name) != null) name += "-": a folder is taken only when its level.dat (or
         * level.dat_old) loads, so a folder without one is used as it is, whatever else it holds */
        if (!exists) break;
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
        long long v;
        if (java_parse_long_range(st, LLONG_MIN, LLONG_MAX, &v)) { if (v != 0) seed = (int64_t)v; }   /* Long.parseLong */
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

static void create_world_action(Screen *s, Game *g, Button *b) {   /* GuiCreateWorld.actionPerformed */
    CreateWorldData *d = s->data;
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

static void create_world_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    CreateWorldData *d = s->data;
    /* GuiCreateWorld.mouseClicked: super.mouseClicked, then the field of the page the screen is on - [forgegui5]
     * whatever the loop did (More World Options switches the page first; the state lives on in g_create_world for a
     * trip to Customize and back, as the parent screen object does in vanilla) */
    if (bl_press(&d->buttons, x, y, button, create_world_action) == 2) return;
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
    if ((key == KEY_RETURN || key == 156) && bl_find(&d->buttons, 0)->enabled) create_world_go(s, g);   /* or keypad Enter */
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

const ScreenClass CREATE_WORLD_CLASS = {.name = "GuiCreateWorld", .init = create_world_init, .draw = create_world_draw,
    .tick = create_world_tick, .key = create_world_key, .mouse_down = create_world_mouse_down,
    .close = create_world_close, .pauses_game = 1};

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
static Screen *screen_create_world_copy(const char *folder) {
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
           i18n(net_is_local() ? "menu.returnToMenu" : "menu.disconnect"));
    bl_add(&d->buttons, 4, s->width / 2 - 100, s->height / 4 + 24 - 16, 200, 20, i18n("menu.returnToGame"));
    bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 96 - 16, 98, 20, i18n("menu.options"));
    /* GuiIngameMenu: "Open to LAN" is enabled only in single player with the world not already shared
     * (mc.isSingleplayer() && !mc.getIntegratedServer().getPublic()). Single player is a loopback connection to
     * the integrated server, which net_is_local() tells from any other (net.h). */
    bl_add(&d->buttons, 7, s->width / 2 + 2, s->height / 4 + 96 - 16, 98, 20, i18n("menu.shareToLan"))->enabled =
        g->world && net_is_local() && !server_lan_public();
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

static void pause_action(Screen *s, Game *g, Button *b) {   /* GuiIngameMenu.actionPerformed */
    switch (b->id) {
    case 0: game_display_screen(g, screen_options(s)); return;
    case 1:
        b->enabled = 0;
        /* a loopback session is single player: "Save and Quit to Title", not "Disconnect" (net_is_local) */
        if (!net_is_local()) { net_disconnect(g, NULL); game_display_screen(g, screen_multiplayer(NULL)); return; }
        game_draw_leaving_frame(g);
        game_leave_world(g);   /* saves and shows the main menu */
        return;
    case 4: game_display_screen(g, NULL); return;
    case 5: game_display_screen(g, screen_advancements()); return;
    case 6: game_display_screen(g, screen_statistics()); return;
    case 7: game_display_screen(g, screen_share_to_lan()); return;   /* GuiShareToLan (server_lan.c) */
    default: return;
    }
}

static void pause_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    PauseData *d = s->data;
    bl_press(&d->buttons, x, y, button, pause_action);
}

static void escape_to_game(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

const ScreenClass PAUSE_CLASS = {.name = "GuiIngameMenu", .init = pause_init, .draw = pause_draw, .tick = pause_tick,
    .key = escape_to_game, .mouse_down = pause_mouse_down, .close = generic_close, .pauses_game = 1};

Screen *screen_pause(void) { return screen_new(&PAUSE_CLASS, xcalloc(1, sizeof(PauseData))); }

/* ================================================================== GuiGameOver */
typedef struct { ButtonList buttons; int enable_timer; char cause[512]; } GameOverData;   /* cause: GuiGameOver.causeOfDeath */

static void game_over_init(Screen *s, Game *g) {
    GameOverData *d = s->data;
    bl_clear(&d->buttons);
    d->enable_timer = 0;
    int hardcore = g->world && g->world->info.hardcore;
    if (hardcore) {
        /* isIntegratedServerRunning: single player is a loopback connection too, so "is there a connection" would
         * say "Leave Server" there; net_is_local() is the integrated server's (net.h) */
        bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 72, 200, 20, i18n("deathScreen.spectate"));
        bl_add(&d->buttons, 1, s->width / 2 - 100, s->height / 4 + 96, 200, 20, i18n(net_is_local() ? "deathScreen.deleteWorld" : "deathScreen.leaveServer"));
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

/* EntityPlayerSP.respawnPlayer: CPacketClientStatus(PERFORM_RESPAWN). The server recreates the player in the
 * overworld, and on a hardcore server makes it a spectator (server_play.c), single player included. */
static void respawn(Game *g) {
    g_net_death_cause[0] = 0;
    net_send_respawn();
    game_display_screen(g, NULL);
}

static void game_over_confirm(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    if (yes) game_leave_world(g);
    else respawn(g);
}

static void game_over_action(Screen *s, Game *g, Button *b) {   /* GuiGameOver.actionPerformed */
    int hardcore = g->world && g->world->info.hardcore;
    if (b->id == 0) {
        respawn(g);   /* "Respawn", or on a hardcore world "Spectate World" */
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

static void game_over_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    GameOverData *d = s->data;
    bl_press(&d->buttons, x, y, button, game_over_action);
}

const ScreenClass GAME_OVER_CLASS = {.name = "GuiGameOver", .init = game_over_init, .draw = game_over_draw,
    .tick = game_over_tick, .key = noop_key, .mouse_down = game_over_mouse_down, .close = generic_close,
    .pauses_game = 0};

Screen *screen_game_over(void) {
    GameOverData *d = xcalloc(1, sizeof *d);
    /* the death message is captured when the screen opens: what SPacketCombatEvent said (CombatTracker.
     * getDeathMessage is the server's; the client's copy of the player has no tracker) */
    snprintf(d->cause, sizeof d->cause, "%s", g_net_death_cause);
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

static const ScreenClass LOADING_CLASS = {.name = "GuiDownloadTerrain", .draw = loading_draw, .key = noop_key,
    .close = generic_close, .pauses_game = 0};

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

static void error_action(Screen *s, Game *g, Button *b) { game_display_screen(g, NULL); }   /* actionPerformed: any button */

static void error_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ErrorData *d = s->data;
    bl_press(&d->buttons, x, y, button, error_action);
}

/* keyTyped is empty: ESC does not close it */
static const ScreenClass ERROR_CLASS = {.name = "GuiErrorScreen", .init = error_init, .draw = error_draw,
    .key = noop_key, .mouse_down = error_mouse_down, .close = generic_close, .pauses_game = 1};

Screen *screen_error(const char *title, const char *message) {
    ErrorData *d = xcalloc(1, sizeof *d);
    snprintf(d->title, sizeof d->title, "%s", title ? title : "");
    snprintf(d->message, sizeof d->message, "%s", message ? message : "");
    return screen_new(&ERROR_CLASS, d);
}

/* ================================================================== FML's error screens
 * FMLClientHandler.onInitializationComplete -> showGuiScreen(errorToDisplay.createGui()): GuiModsMissing when a
 * Forge mod's required mods are not installed (FML then loaded no mod at all), GuiMultipleModsErrored when several
 * mods are, and - for a registry that overflowed, which FML's haltGame turns into a crash report - the same screen
 * with that report. The game goes no further: GuiErrorScreen's keyTyped ignores ESC, and GuiErrorBase's two buttons
 * open the mods folder and the log; closing the window is the way out. */
typedef struct {
    ButtonList buttons;
    char **lines;
    int count;
    int severe;
} ModErrorData;

static const char *i18n_or(const char *key, const char *english) { return i18n_has(key) ? i18n(key) : english; }

static void mod_error_init(Screen *s, Game *g) {
    (void)g;
    ModErrorData *d = s->data;
    char log_label[96];
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 10, 50, s->height - 38, s->width / 2 - 55, 20, i18n_or("fml.button.open.mods.folder", "Open Mods Folder"));
    snprintf(log_label, sizeof log_label, "%s", i18n_has("fml.button.open.file") ? i18n_fmt("fml.button.open.file", "latest.log") : "Open latest.log");
    bl_add(&d->buttons, 11, s->width / 2 + 5, s->height - 38, s->width / 2 - 55, 20, log_label);
}

static void mod_error_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ModErrorData *d = s->data;
    gui_draw_default_background(g);
    int y;
    if (d->severe) {
        /* FMLClientHandler.haltGame's message, then what overflowed */
        y = 30;
        font_draw_centered("There was a severe problem during mod loading that has caused the game to fail", s->width / 2, y, 0xFFFFFF);
        y += 15;
        font_draw_centered("A registry is full: Forge's would throw \"Invalid id ... - maximum id range exceeded\".", s->width / 2, y, 0xEEEEEE);
        y += 15;
        for (int i = 0; i < d->count && y < s->height - 50; i++, y += 10) font_draw_centered(d->lines[i], s->width / 2, y, 0xEEEEEE);
    } else {
        /* GuiModsMissing.drawScreen: the first line at max(85 - 10 * entries, 10), the entries 10 apart below it */
        y = 85 - (d->count - 1) * 10;
        if (y < 10) y = 10;
        for (int i = 0; i < d->count && y < s->height - 50; i++) {
            font_draw_centered(d->lines[i], s->width / 2, y, i == 0 ? 0xFFFFFF : 0xEEEEEE);
            y += i == 0 ? 15 : 10;
        }
    }
    bl_draw(&d->buttons, mx, my);
}

static void mod_error_action(Screen *s, Game *g, Button *b) {
    char path[1200];
    if (b->id == 10) snprintf(path, sizeof path, "%s/mods", g->game_dir);
    else snprintf(path, sizeof path, "%s/logs/latest.log", g->game_dir);
    plat_open_url(path);   /* GuiErrorBase: Desktop.open */
}

static void mod_error_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ModErrorData *d = s->data;
    bl_press(&d->buttons, x, y, button, mod_error_action);
}

static void mod_error_close(Screen *s, Game *g) {
    (void)g;
    ModErrorData *d = s->data;
    for (int i = 0; i < d->count; i++) free(d->lines[i]);
    free(d->lines);
    generic_close(s, g);
}

static const ScreenClass MOD_ERROR_CLASS = {.name = "GuiModsMissing", .init = mod_error_init, .draw = mod_error_draw,
    .key = noop_key, .mouse_down = mod_error_mouse_down, .close = mod_error_close, .pauses_game = 1};

Screen *screen_mod_loading_error(int severe, const char *const *lines, int count) {
    ModErrorData *d = xcalloc(1, sizeof *d);
    d->severe = severe;
    d->lines = xcalloc((size_t)(count > 0 ? count : 1), sizeof *d->lines);
    for (int i = 0; i < count; i++) d->lines[d->count++] = xstrdup(lines[i] ? lines[i] : "");
    return screen_new(&MOD_ERROR_CLASS, d);
}

/* ================================================================== GuiConfirmation (FML's StartupQuery.confirm)
 * GuiNotification's text - its lines centred, the block centred in the space above the buttons, "..." where it
 * runs out - over Yes and No (GuiOptionButtons at height - 38). What FML asks before a world whose saved registry
 * has entries that are not registered now is opened (game.c game_load_world). */
typedef struct {
    YesNoCallback cb;
    ButtonList buttons;
    char *text;
    char arg[512];
} QueryData;

static void query_init(Screen *s, Game *g) {
    (void)g;
    QueryData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 155, s->height - 38, 150, 20, i18n("gui.yes"));
    bl_add(&d->buttons, 1, s->width / 2 - 155 + 160, s->height - 38, 150, 20, i18n("gui.no"));
}

static void query_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    QueryData *d = s->data;
    gui_draw_default_background(g);
    int lines = 1;
    for (const char *p = d->text; *p; p++) if (*p == '\n') lines++;
    int space = s->height - 38 - 20;
    int need = 10 + 10 * lines < space ? 10 + 10 * lines : space;
    int y = 10 + (space - need) / 2;
    for (const char *p = d->text; p; ) {
        const char *nl = strchr(p, '\n');
        char line[512];
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        if (y >= space) { font_draw_centered("...", s->width / 2, y, 0xFFFFFF); break; }
        if (line[0]) font_draw_centered(line, s->width / 2, y, 0xFFFFFF);
        y += 10;
        p = nl ? nl + 1 : NULL;
    }
    bl_draw(&d->buttons, mx, my);
}

static void query_action(Screen *s, Game *g, Button *b) {   /* GuiYesNo.actionPerformed */
    QueryData *d = s->data;
    YesNoCallback cb = d->cb;
    char arg[512];
    snprintf(arg, sizeof arg, "%s", d->arg);
    cb(g, b->id == 0, 0, arg);   /* replaces this screen: d is gone afterwards */
}

static void query_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    QueryData *d = s->data;
    bl_press(&d->buttons, x, y, button, query_action);
}

static void query_close(Screen *s, Game *g) {
    QueryData *d = s->data;
    if (d) free(d->text);
    generic_close(s, g);
}

static const ScreenClass QUERY_CLASS = {.name = "GuiConfirmation", .init = query_init, .draw = query_draw,
    .key = noop_key, .mouse_down = query_mouse_down, .close = query_close, .pauses_game = 1};

Screen *screen_startup_query(YesNoCallback cb, const char *text, const char *arg) {
    QueryData *d = xcalloc(1, sizeof *d);
    d->cb = cb;
    d->text = xstrdup(text ? text : "");
    snprintf(d->arg, sizeof d->arg, "%s", arg ? arg : "");
    return screen_new(&QUERY_CLASS, d);
}

int screen_is_startup_screen(const Screen *s) { return s && (s->cls == &MOD_ERROR_CLASS || s->cls == &QUERY_CLASS); }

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
