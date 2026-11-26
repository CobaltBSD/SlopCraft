/* gui_advancements.c - GuiScreenAdvancements, GuiAdvancementTab, GuiAdvancement, AdvancementTabType and the toast
 * overlay (GuiToast + AdvancementToast) for the local player's advancements (advancements.c). Content clipping uses
 * glScissor instead of vanilla's depth-buffer mask (GL 1.1). */
#include "advancements.h"
#include "gui.h"
#include "textures.h"
#include "net.h"            /* CPacketSeenAdvancements, SPacketSelectAdvancementsTab */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WIN_W 252
#define WIN_H 140
#define IN_W 234
#define IN_H 113
#define MAX_TABS 26

/* ================================================================== AdvancementTabType */
typedef struct { int u, v, w, h, max; } TabType;
static const TabType TAB_TYPES[4] = {{0, 0, 28, 32, 8}, {84, 0, 28, 32, 8}, {0, 64, 32, 28, 5}, {96, 64, 32, 28, 5}};

static int tab_x(int type, int i) {
    const TabType *t = &TAB_TYPES[type];
    switch (type) {
    case 0: case 1: return (t->w + 4) * i;
    case 2: return -t->w + 4;
    default: return 248;
    }
}

static int tab_y(int type, int i) {
    const TabType *t = &TAB_TYPES[type];
    switch (type) {
    case 0: return -t->h + 4;
    case 1: return 136;
    default: return t->h * i;
    }
}

/* ================================================================== GuiAdvancement */
typedef struct Widget Widget;
struct Widget {
    Advancement *adv;
    Widget *parent;
    int x, y, width;
    char title[256];
    char lines[8][256];
    int line_count;
};

static int split_lines(const char *text, int width, char out[][256], int max) {
    char buf[2048];
    if (!text[0]) return 0;
    font_wrap(text, width, buf, sizeof buf);
    int n = 0;
    char *save = buf;
    for (char *p = buf;; p++) {
        if (*p == '\n' || *p == 0) {
            int end = *p == 0;
            *p = 0;
            if (n < max) snprintf(out[n++], 256, "%s", save);
            if (end) break;
            save = p + 1;
        }
    }
    return n;
}

/* GuiAdvancement.findOptimalLines */
static int optimal_lines(const char *desc, int width, char out[][256], int max) {
    int n = split_lines(desc, width, out, max);
    if (n < 2) return n;
    char first_word[256], joined[520];
    snprintf(first_word, sizeof first_word, "%s", out[1]);
    char *sp = strchr(first_word, ' ');
    if (sp) *sp = 0;
    snprintf(joined, sizeof joined, "%s %s", out[0], first_word);
    int w3 = font_width(joined);
    if (w3 - width <= 10) return split_lines(desc, w3, out, max);
    char head[256];
    snprintf(head, sizeof head, "%s", out[0]);
    char *last = strrchr(head, ' ');
    if (last && last != head && last[1] && !strchr(last + 1, ' ')) {
        *last = 0;
        int w2 = font_width(head);
        if (width - w2 <= 10) return split_lines(desc, w2, out, max);
    }
    return n;
}

static void widget_init(Widget *w, Advancement *a) {
    memset(w, 0, sizeof *w);
    w->adv = a;
    char title[256], desc[1024];
    adv_title(a, title, sizeof title);
    font_trim(title, 163, w->title, sizeof w->title);
    w->x = (int)floor(a->x * 28.0f);
    w->y = (int)floor(a->y * 27.0f);
    int n = a->requirement_count;
    char digits[16];
    int n2 = snprintf(digits, sizeof digits, "%d", n);
    int n3 = n > 1 ? font_width("  ") + font_width("0") * n2 * 2 + font_width("/") : 0;
    int n4 = 29 + font_width(w->title) + n3;
    adv_description(a, desc, sizeof desc);
    w->line_count = optimal_lines(desc, n4, w->lines, 8);
    for (int i = 0; i < w->line_count; i++) { int lw = font_width(w->lines[i]); if (lw > n4) n4 = lw; }
    w->width = n4 + 3 + 5;
}

static int widget_obtained(const Widget *w) { return adv_percent(w->adv) >= 1.0f; }
static int widget_shown(const Widget *w) { return !w->adv->hidden || adv_is_done(w->adv); }

static void hline(int x1, int x2, int y, uint32_t c) { if (x2 < x1) { int t = x1; x1 = x2; x2 = t; } gui_draw_rect(x1, y, x2 + 1, y + 1, c); }
static void vline(int x, int y1, int y2, uint32_t c) { if (y2 < y1) { int t = y1; y1 = y2; y2 = t; } gui_draw_rect(x, y1 + 1, x + 1, y2, c); }

static void widget_connectivity(const Widget *w, int sx, int sy, int back) {
    if (!w->parent) return;
    int n4 = sx + w->parent->x + 13, n5 = sx + w->parent->x + 26 + 4, n6 = sy + w->parent->y + 13;
    int n7 = sx + w->x + 13, n8 = sy + w->y + 13;
    uint32_t c = back ? 0xFF000000u : 0xFFFFFFFFu;
    if (back) {
        hline(n5, n4, n6 - 1, c); hline(n5 + 1, n4, n6, c); hline(n5, n4, n6 + 1, c);
        hline(n7, n5 - 1, n8 - 1, c); hline(n7, n5 - 1, n8, c); hline(n7, n5 - 1, n8 + 1, c);
        vline(n5 - 1, n8, n6, c); vline(n5 + 1, n8, n6, c);
    } else {
        hline(n5, n4, n6, c); hline(n7, n5, n8, c); vline(n5, n8, n6, c);
    }
}

static void bind_widgets(void) {
    tex_bind("textures/gui/advancements/widgets.png");
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void widget_draw(const Widget *w, int sx, int sy) {
    if (!widget_shown(w)) return;
    int state = widget_obtained(w) ? 0 : 1;
    bind_widgets();
    gui_draw_tex(sx + w->x + 3, sy + w->y, (int)w->adv->frame * 26, 128 + state * 26, 26, 26);
    gui_draw_item(&w->adv->icon, sx + w->x + 8, sy + w->y + 5);
}

static void repeat_tex(int x, int y, int w, int h, int u, int v, int tw, int th) {
    for (int i = 0; i < w; i += tw) {
        int cw = tw < w - i ? tw : w - i;
        for (int j = 0; j < h; j += th) {
            int ch = th < h - j ? th : h - j;
            gui_draw_tex(x + i, y + j, u, v, cw, ch);
        }
    }
}

static void nine_sprite(int x, int y, int w, int h, int c, int tw, int th, int u, int v) {
    gui_draw_tex(x, y, u, v, c, c);
    repeat_tex(x + c, y, w - c - c, c, u + c, v, tw - c - c, th);
    gui_draw_tex(x + w - c, y, u + tw - c, v, c, c);
    gui_draw_tex(x, y + h - c, u, v + th - c, c, c);
    repeat_tex(x + c, y + h - c, w - c - c, c, u + c, v + th - c, tw - c - c, th);
    gui_draw_tex(x + w - c, y + h - c, u + tw - c, v + th - c, c, c);
    repeat_tex(x, y + c, c, h - c - c, u, v + c, tw, th - c - c);
    repeat_tex(x + c, y + c, w - c - c, h - c - c, u + c, v + c, tw - c - c, th - c - c);
    repeat_tex(x + w - c, y + c, c, h - c - c, u + tw - c, v + c, tw, th - c - c);
}

/* GuiAdvancement.drawHover (coordinates relative to the tab contents origin) */
static void widget_hover(const Widget *w, int sx, int sy, int screen_w, int win_x) {
    char progress[32];
    int has_progress = adv_progress_text(w->adv, progress, sizeof progress) > 0;
    int flip = win_x + sx + w->x + w->width + 26 >= screen_w;
    int pw = has_progress ? font_width(progress) : 0;
    int above = 113 - sy - w->y - 26 <= 6 + w->line_count * FONT_HEIGHT;
    float f = adv_percent(w->adv);
    int n6 = (int)floor(f * (float)w->width);
    int s3, s2, s1;
    if (f >= 1.0f) { n6 = w->width / 2; s3 = s2 = s1 = 0; }
    else if (n6 < 2) { n6 = w->width / 2; s3 = s2 = s1 = 1; }
    else if (n6 > w->width - 2) { n6 = w->width / 2; s3 = s2 = 0; s1 = 1; }
    else { s3 = 0; s2 = s1 = 1; }
    int n7 = w->width - n6;
    bind_widgets();
    int n8 = sy + w->y;
    int n9 = flip ? sx + w->x - w->width + 26 + 6 : sx + w->x;
    int n10 = 32 + w->line_count * FONT_HEIGHT;
    if (w->line_count > 0) nine_sprite(n9, above ? n8 + 26 - n10 : n8, w->width, n10, 10, 200, 26, 0, 52);
    gui_draw_tex(n9, n8, 0, s3 * 26, n6, 26);
    gui_draw_tex(n9 + n6, n8, 200 - n7, s2 * 26, n7, 26);
    gui_draw_tex(sx + w->x + 3, sy + w->y, (int)w->adv->frame * 26, 128 + s1 * 26, 26, 26);
    if (flip) {
        font_draw_shadow(w->title, (float)(n9 + 5), (float)(sy + w->y + 9), 0xFFFFFFFFu);
        if (has_progress) font_draw_shadow(progress, (float)(sx + w->x - pw), (float)(sy + w->y + 9), 0xFFFFFFFFu);
    } else {
        font_draw_shadow(w->title, (float)(sx + w->x + 32), (float)(sy + w->y + 9), 0xFFFFFFFFu);
        if (has_progress) font_draw_shadow(progress, (float)(sx + w->x + w->width - pw - 5), (float)(sy + w->y + 9), 0xFFFFFFFFu);
    }
    glEnable(GL_BLEND);
    for (int i = 0; i < w->line_count; i++) {
        int ly = above ? n8 + 26 - n10 + 7 + i * FONT_HEIGHT : sy + w->y + 9 + 17 + i * FONT_HEIGHT;
        font_draw(w->lines[i], (float)(n9 + 5), (float)ly, 0xFFAAAAAAu);
    }
    glDisable(GL_BLEND);
    gui_draw_item(&w->adv->icon, sx + w->x + 8, sy + w->y + 5);
}

static int widget_mouse_over(const Widget *w, int sx, int sy, int mx, int my) {
    if (!widget_shown(w)) return 0;
    int x0 = sx + w->x, y0 = sy + w->y;
    return mx >= x0 && mx <= x0 + 26 && my >= y0 && my <= y0 + 26;
}

/* ================================================================== GuiAdvancementTab */
typedef struct {
    Advancement *root;
    int type, index;
    Widget *widgets;
    int count, cap;
    int scroll_x, scroll_y, min_x, min_y, max_x, max_y;
    float fade;
    int centered;
    char title[256];
} Tab;

typedef struct {
    Tab tabs[MAX_TABS];
    int tab_count;
    int selected;
    int scrolling, last_mx, last_my;
    unsigned generation;       /* adv_client_generation() the tabs were built from */
} AdvScreen;

static Widget *tab_widget(Tab *t, const Advancement *a) {
    for (int i = 0; i < t->count; i++) if (t->widgets[i].adv == a) return &t->widgets[i];
    return NULL;
}

static void tab_add(Tab *t, Advancement *a) {
    if (!a->has_display) return;
    if (t->count == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 16;
        t->widgets = xrealloc(t->widgets, sizeof(Widget) * (size_t)t->cap);
        /* parents point into the array: rebind */
        for (int i = 0; i < t->count; i++) t->widgets[i].parent = NULL;
    }
    Widget *w = &t->widgets[t->count++];
    widget_init(w, a);
    if (w->x < t->min_x) t->min_x = w->x;
    if (w->x + 28 > t->max_x) t->max_x = w->x + 28;
    if (w->y < t->min_y) t->min_y = w->y;
    if (w->y + 27 > t->max_y) t->max_y = w->y + 27;
    /* attachToParent: first ancestor with a display */
    for (int i = 0; i < t->count; i++) {
        Widget *c = &t->widgets[i];
        if (c->parent || !c->adv->parent) continue;
        Advancement *p = c->adv->parent;
        while (p && !p->has_display) p = p->parent;
        c->parent = p ? tab_widget(t, p) : NULL;
    }
}

static void tab_draw_contents(Tab *t, Game *g, int ox, int oy) {
    if (!t->centered) {
        t->scroll_x = 117 - (t->max_x + t->min_x) / 2;
        t->scroll_y = 56 - (t->max_y + t->min_y) / 2;
        t->centered = 1;
    }
    int sf = g->scale_factor > 0 ? g->scale_factor : 1;
    glEnable(GL_SCISSOR_TEST);
    glScissor(ox * sf, g->display_height - (oy + IN_H) * sf, IN_W * sf, IN_H * sf);
    gui_draw_rect(ox, oy, ox + IN_W, oy + IN_H, 0xFF000000u);
    if (t->root->background[0]) {
        tex_bind(t->root->background);
        glColor4f(1, 1, 1, 1);
        int n = t->scroll_x % 16, n2 = t->scroll_y % 16;
        for (int i = -1; i <= 15; i++)
            for (int j = -1; j <= 8; j++)
                gui_draw_tex_scaled(ox + n + 16 * i, oy + n2 + 16 * j, 0, 0, 16, 16, 16, 16, 16.0f, 16.0f);
    }
    int sx = ox + t->scroll_x, sy = oy + t->scroll_y;
    for (int pass = 1; pass >= 0; pass--)
        for (int i = 0; i < t->count; i++)
            widget_connectivity(&t->widgets[i], sx, sy, pass);
    for (int i = 0; i < t->count; i++) widget_draw(&t->widgets[i], sx, sy);
    glDisable(GL_SCISSOR_TEST);
}

static void tab_draw_tooltips(Tab *t, Game *g, int ox, int oy, int mx, int my, int win_x) {
    int alpha = (int)floor(t->fade * 255.0f);
    if (alpha > 0) {
        glDisable(GL_DEPTH_TEST);
        gui_draw_rect(ox, oy, ox + IN_W, oy + IN_H, (uint32_t)alpha << 24);
    }
    int hovering = 0;
    int rx = mx - ox, ry = my - oy;
    if (rx > 0 && rx < IN_W && ry > 0 && ry < IN_H) {
        for (int i = 0; i < t->count; i++) {
            Widget *w = &t->widgets[i];
            if (!widget_mouse_over(w, t->scroll_x, t->scroll_y, rx, ry)) continue;
            hovering = 1;
            glPushMatrix();
            glTranslatef((float)ox, (float)oy, 0.0f);
            widget_hover(w, t->scroll_x, t->scroll_y, g->scaled_width, win_x);
            glPopMatrix();
            break;
        }
    }
    float f = hovering ? t->fade + 0.02f : t->fade - 0.04f;
    t->fade = f < 0.0f ? 0.0f : f > (hovering ? 0.3f : 1.0f) ? (hovering ? 0.3f : 1.0f) : f;
}

static void tab_scroll(Tab *t, int dx, int dy) {
    if (t->max_x - t->min_x > IN_W) {
        int v = t->scroll_x + dx, lo = -(t->max_x - IN_W);
        t->scroll_x = v < lo ? lo : v > 0 ? 0 : v;
    }
    if (t->max_y - t->min_y > IN_H) {
        int v = t->scroll_y + dy, lo = -(t->max_y - IN_H);
        t->scroll_y = v < lo ? lo : v > 0 ? 0 : v;
    }
}

static int tab_mouse_over(const Tab *t, int wx, int wy, int mx, int my) {
    const TabType *tt = &TAB_TYPES[t->type];
    int x = wx + tab_x(t->type, t->index), y = wy + tab_y(t->type, t->index);
    return mx > x && mx < x + tt->w && my > y && my < y + tt->h;
}

/* ================================================================== GuiScreenAdvancements */
static void free_tabs(AdvScreen *d) {
    for (int i = 0; i < d->tab_count; i++) free(d->tabs[i].widgets);
    d->tab_count = 0;
}

/* The tabs are the client's list (adv_visible_list) laid out as GuiScreenAdvancements' listener calls lay it out:
 * rootAdvancementAdded makes a tab, nonRootAdvancementAdded a widget in its root's. They are made again when the
 * list changed (an SPacketAdvancementInfo added, removed or started over: the old Advancements may be gone) and every
 * 10 ticks for the progress; a tab keeps its scroll and fade, found again by its root's id. */
static void rebuild(AdvScreen *d) {
    char selected[112] = "";
    if (d->selected >= 0 && d->selected < d->tab_count) snprintf(selected, sizeof selected, "%s", d->tabs[d->selected].root->id);
    int keep_x[MAX_TABS], keep_y[MAX_TABS], keep_c[MAX_TABS];
    float keep_fade[MAX_TABS];
    char keep_root[MAX_TABS][112];
    int keep_n = d->tab_count;
    d->generation = adv_client_generation();
    for (int i = 0; i < keep_n; i++) {
        snprintf(keep_root[i], sizeof keep_root[i], "%s", d->tabs[i].root->id);
        keep_x[i] = d->tabs[i].scroll_x; keep_y[i] = d->tabs[i].scroll_y; keep_c[i] = d->tabs[i].centered;
        /* A GuiAdvancementTab lives as long as the screen in vanilla - onUpdateAdvancementProgress mutates the
         * existing GuiAdvancement rather than rebuilding anything - so its fade keeps converging on 0.3 while the
         * cursor stays put. Rebuilding the tabs here every 10 ticks resets it, and the hover tint visibly
         * sawtooths twice a second. */
        keep_fade[i] = d->tabs[i].fade;
    }
    free_tabs(d);
    Advancement **list;
    int n = adv_visible_list(&list);
    for (int i = 0; i < n; i++) {
        Advancement *a = list[i];
        if (a->parent || !a->has_display) continue;
        int idx = d->tab_count, type = 0;
        /* GuiAdvancementTab.create */
        while (type < 4 && idx >= TAB_TYPES[type].max) { idx -= TAB_TYPES[type].max; type++; }
        if (type >= 4) continue;
        Tab *t = &d->tabs[d->tab_count++];
        memset(t, 0, sizeof *t);
        t->root = a; t->type = type; t->index = idx;
        t->min_x = t->min_y = 0x7FFFFFFF;
        t->max_x = t->max_y = -0x7FFFFFFF;
        adv_title(a, t->title, sizeof t->title);
        for (int k = 0; k < keep_n; k++)
            if (!strcmp(keep_root[k], a->id)) { t->scroll_x = keep_x[k]; t->scroll_y = keep_y[k]; t->centered = keep_c[k]; t->fade = keep_fade[k]; }
        tab_add(t, a);
    }
    for (int i = 0; i < n; i++) {
        Advancement *a = list[i];
        if (!a->parent) continue;
        Advancement *root = a;
        while (root->parent) root = root->parent;
        for (int k = 0; k < d->tab_count; k++) if (d->tabs[k].root == root) tab_add(&d->tabs[k], a);
    }
    free(list);
    /* widget arrays may have moved while growing: re-attach every parent */
    for (int k = 0; k < d->tab_count; k++) {
        Tab *t = &d->tabs[k];
        for (int i = 0; i < t->count; i++) {
            Widget *c = &t->widgets[i];
            Advancement *p = c->adv->parent;
            while (p && !p->has_display) p = p->parent;
            c->parent = p ? tab_widget(t, p) : NULL;
        }
    }
    d->selected = d->tab_count ? 0 : -1;
    for (int k = 0; k < d->tab_count; k++) if (!strcmp(d->tabs[k].root->id, selected)) d->selected = k;
}

/* the list changed under the screen: its widgets may point at advancements that are gone */
static void sync_list(AdvScreen *d) {
    if (d->generation != adv_client_generation()) rebuild(d);
}

/* ClientAdvancementManager.selectedTab: kept for the connection, so the screen reopens on the same tab. On a server
 * it is g_net.selected_advancement_tab, which SPacketSelectAdvancementsTab also sets (setSelectedTab(tab, false)). */
static char g_sp_selected_tab[128];
static char *manager_tab(void) { return net_active() ? g_net.selected_advancement_tab : g_sp_selected_tab; }

/* GuiScreenAdvancements.setSelectedTab from a mod (Botania's lexicon): the manager's tab, which the screen shows when
 * it is open (its tick takes it up) or as it opens [fgmisc] */
void gui_advancements_select_tab(const char *id) {
    if (id) snprintf(manager_tab(), 128, "%s", id);
}

static int tab_by_id(const AdvScreen *d, const char *id) {
    for (int k = 0; id && id[0] && k < d->tab_count; k++) if (!strcmp(d->tabs[k].root->id, id)) return k;
    return -1;
}

/* ClientAdvancementManager.setSelectedTab(advancement, true): CPacketSeenAdvancements OPENED_TAB, then the new tab */
static void select_tab(AdvScreen *d, int k) {
    if (k < 0 || k >= d->tab_count) return;
    if (net_active()) net_send_seen_advancements(d->tabs[k].root->id);
    snprintf(manager_tab(), 128, "%s", d->tabs[k].root->id);
    d->selected = k;
}

/* GuiScreenAdvancements.initGui: setListener hands over the manager's tab, then the first tab is chosen when there is
 * none, and either way setSelectedTab(..., true) reports it (every initGui, a resize included) */
static void adv_screen_init(Screen *s, Game *g) {
    (void)g;
    AdvScreen *d = s->data;
    rebuild(d);
    d->selected = tab_by_id(d, manager_tab());
    select_tab(d, d->selected < 0 ? 0 : d->selected);
}

static void adv_screen_tick(Screen *s, Game *g) {
    (void)g;
    AdvScreen *d = s->data;
    /* progress may change while the screen is open (the game keeps ticking behind a non-pausing screen) */
    static int counter;
    if (++counter % 10 == 0) rebuild(d);
    else sync_list(d);
    /* a tab selected by the server (SPacketSelectAdvancementsTab) while the screen is open: listener.setSelectedTab */
    int k = tab_by_id(d, manager_tab());
    if (manager_tab()[0] && k >= 0 && k != d->selected) d->selected = k;
}

static void adv_screen_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    AdvScreen *d = s->data;
    sync_list(d);
    int wx = (s->width - WIN_W) / 2, wy = (s->height - WIN_H) / 2;
    Tab *sel = d->selected >= 0 && d->selected < d->tab_count ? &d->tabs[d->selected] : NULL;
    if (plat_mouse_down(0)) {
        if (!d->scrolling) d->scrolling = 1;
        else if (sel) tab_scroll(sel, mx - d->last_mx, my - d->last_my);
        d->last_mx = mx;
        d->last_my = my;
    } else {
        d->scrolling = 0;
    }
    gui_draw_default_background(g);
    /* renderInside */
    int ox = wx + 9, oy = wy + 18;
    if (!sel) {
        gui_draw_rect(ox, oy, ox + IN_W, oy + IN_H, 0xFF000000u);
        const char *e = i18n("advancements.empty");
        font_draw(e, (float)(ox + 117 - font_width(e) / 2), (float)(oy + 56 - FONT_HEIGHT / 2), 0xFFFFFFFFu);
        font_draw(":(", (float)(ox + 117 - font_width(":(") / 2), (float)(oy + IN_H - FONT_HEIGHT), 0xFFFFFFFFu);
    } else {
        tab_draw_contents(sel, g, ox, oy);
    }
    /* renderWindow */
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    tex_bind("textures/gui/advancements/window.png");
    gui_draw_tex(wx, wy, 0, 0, WIN_W, WIN_H);
    if (d->tab_count > 1) {
        tex_bind("textures/gui/advancements/tabs.png");
        for (int i = 0; i < d->tab_count; i++) {
            const Tab *t = &d->tabs[i];
            const TabType *tt = &TAB_TYPES[t->type];
            int u = tt->u + (t->index > 0 ? tt->w : 0) + (t->index == tt->max - 1 ? tt->w : 0);
            int v = i == d->selected ? tt->v + tt->h : tt->v;
            gui_draw_tex(wx + tab_x(t->type, t->index), wy + tab_y(t->type, t->index), u, v, tt->w, tt->h);
        }
        for (int i = 0; i < d->tab_count; i++) {
            const Tab *t = &d->tabs[i];
            int ix = wx + tab_x(t->type, t->index), iy = wy + tab_y(t->type, t->index);
            switch (t->type) {
            case 0: ix += 6; iy += 9; break;
            case 1: ix += 6; iy += 6; break;
            case 2: ix += 10; iy += 5; break;
            default: ix += 6; iy += 5; break;
            }
            gui_draw_item(&t->root->icon, ix, iy);
        }
    }
    glDisable(GL_BLEND);
    font_draw(i18n("gui.advancements"), (float)(wx + 8), (float)(wy + 6), 0x404040);
    /* renderToolTips */
    glClear(GL_DEPTH_BUFFER_BIT);
    if (sel) tab_draw_tooltips(sel, g, ox, oy, mx, my, wx);
    if (d->tab_count > 1) {
        for (int i = 0; i < d->tab_count; i++) {
            if (!tab_mouse_over(&d->tabs[i], wx, wy, mx, my)) continue;
            const char *line = d->tabs[i].title;
            gui_draw_tooltip(g, &line, 1, mx, my);
        }
    }
}

static void adv_screen_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    (void)g;
    AdvScreen *d = s->data;
    if (button != 0) return;
    sync_list(d);
    int wx = (s->width - WIN_W) / 2, wy = (s->height - WIN_H) / 2;
    for (int i = 0; i < d->tab_count; i++)
        if (tab_mouse_over(&d->tabs[i], wx, wy, mx, my)) { select_tab(d, i); break; }
}

static void adv_screen_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == 0) return;
    if (key == KEY_ESCAPE || key == g_options.keys[KB_ADVANCEMENTS].code) game_display_screen(g, NULL);
}

/* onGuiClosed: CPacketSeenAdvancements.closedScreen() */
static void adv_screen_closed(Screen *s, Game *g) {
    (void)g;
    if (s->data && net_active()) net_send_seen_advancements(NULL);
}

static void adv_screen_close(Screen *s, Game *g) {
    (void)g;
    AdvScreen *d = s->data;
    if (!d) return;
    free_tabs(d);
    free(d);
    s->data = NULL;
}

static const ScreenClass ADV_SCREEN_CLASS = {.name = "GuiScreenAdvancements", .init = adv_screen_init,
    .draw = adv_screen_draw, .tick = adv_screen_tick, .key = adv_screen_key, .mouse_down = adv_screen_mouse_down,
    .close = adv_screen_close, .pauses_game = 1, .closed = adv_screen_closed};

Screen *screen_advancements(void) {
    AdvScreen *d = xcalloc(1, sizeof *d);
    d->selected = -1;
    return screen_new(&ADV_SCREEN_CLASS, d);
}

/* ================================================================== GuiToast / AdvancementToast / RecipeToast */
#define RECIPE_TOAST_MAX 32
typedef struct {
    int kind;                              /* 0 AdvancementToast, 1 RecipeToast, 2 SystemToast, 3 TutorialToast */
    int id;                                /* handle for the tutorial steps (toasts_tutorial_*) */
    /* AdvancementToast: the advancement's DisplayInfo as it was when the toast was made (title in title[]) - the
     * client's list may forget the advancement while the toast is still up */
    int adv_frame;
    ItemStack adv_icon;
    ItemStack outputs[RECIPE_TOAST_MAX];   /* RecipeToast.recipesOutputs (id / damage only) */
    int output_count, has_new_outputs;
    double first_draw_time;
    double animation_time, visible_time;   /* ms, -1 unset */
    int hide;
    int played;
    /* SystemToast (type, title, subtitle, newDisplay) and TutorialToast (icon, title, subtitle, progress bar) */
    int sys_type, icon, has_subtitle, new_display, has_progress, toast_hide;
    char title[256], subtitle[256];
    double last_delta;
    float displayed_progress, current_progress;
} ToastInstance;

static ToastInstance toast_slots[5];
static int toast_used[5];
static ToastInstance toast_queue[64];
static int toast_head, toast_count;

/* NetHooks.advancement_toast: the toast ClientAdvancementManager.read raises for a completed advancement */
void gui_advancement_toast_hook(Game *g, struct Advancement *a) { (void)g; toasts_add_advancement(a); }

void toasts_add_advancement(const Advancement *a) {
    if (!a || toast_count == 64) return;
    ToastInstance *t = &toast_queue[(toast_head + toast_count++) % 64];
    memset(t, 0, sizeof *t);
    adv_title(a, t->title, sizeof t->title);
    t->adv_frame = (int)a->frame;
    t->adv_icon = stack_make(a->icon.id, a->icon.count > 0 ? a->icon.count : 1, a->icon.damage);
}

/* RecipeToast.addOrUpdate: joins a recipe toast that is visible or still queued, else queues a new one */
void toasts_add_recipe(int item_id, int damage) {
    ToastInstance *t = NULL;
    for (int i = 0; i < 5 && !t; i++) if (toast_used[i] && toast_slots[i].kind == 1) t = &toast_slots[i];
    for (int i = 0; i < toast_count && !t; i++) if (toast_queue[(toast_head + i) % 64].kind == 1) t = &toast_queue[(toast_head + i) % 64];
    if (t) {
        if (t->output_count < RECIPE_TOAST_MAX) {
            t->outputs[t->output_count++] = stack_make(item_id, 1, damage);
            t->has_new_outputs = 1;
        }
        return;
    }
    if (toast_count == 64) return;
    t = &toast_queue[(toast_head + toast_count++) % 64];
    memset(t, 0, sizeof *t);
    t->kind = 1;
    t->outputs[0] = stack_make(item_id, 1, damage);
    t->output_count = 1;
}

void toasts_clear(void) {
    memset(toast_used, 0, sizeof toast_used);
    toast_count = toast_head = 0;
}

/* GuiToast.getToast(class, type): a visible toast first, then the queue */
static ToastInstance *toast_find(int kind, int sys_type, int id) {
    for (int i = 0; i < 5; i++)
        if (toast_used[i] && toast_slots[i].kind == kind && (id ? toast_slots[i].id == id : toast_slots[i].sys_type == sys_type))
            return &toast_slots[i];
    for (int i = 0; i < toast_count; i++) {
        ToastInstance *t = &toast_queue[(toast_head + i) % 64];
        if (t->kind == kind && (id ? t->id == id : t->sys_type == sys_type)) return t;
    }
    return NULL;
}

static void toast_set_text(ToastInstance *t, const char *title, const char *subtitle) {
    snprintf(t->title, sizeof t->title, "%s", title ? title : "");
    t->has_subtitle = subtitle != NULL;
    snprintf(t->subtitle, sizeof t->subtitle, "%s", subtitle ? subtitle : "");
}

/* SystemToast.addOrUpdate: a toast of that type (visible or queued) gets the new text and restarts its 5 s */
void toasts_system(int type, const char *title, const char *subtitle) {
    ToastInstance *t = toast_find(2, type, 0);
    if (t) {
        toast_set_text(t, title, subtitle);
        t->new_display = 1;
        return;
    }
    if (toast_count == 64) return;
    t = &toast_queue[(toast_head + toast_count++) % 64];
    memset(t, 0, sizeof *t);
    t->kind = 2;
    t->sys_type = type;
    toast_set_text(t, title, subtitle);
}

static int toast_next_id = 1;

/* new TutorialToast(icon, title, subtitle, hasProgressBar) + GuiToast.add; returns a handle (0 when the queue is full) */
int toasts_add_tutorial(int icon, const char *title, const char *subtitle, int has_progress) {
    if (toast_count == 64) return 0;
    ToastInstance *t = &toast_queue[(toast_head + toast_count++) % 64];
    memset(t, 0, sizeof *t);
    t->kind = 3;
    t->id = toast_next_id++;
    if (toast_next_id <= 0) toast_next_id = 1;
    t->icon = icon;
    t->has_progress = has_progress;
    toast_set_text(t, title, subtitle);
    return t->id;
}

void toasts_tutorial_hide(int id) {                       /* TutorialToast.hide */
    ToastInstance *t = id ? toast_find(3, 0, id) : NULL;
    if (t) t->toast_hide = 1;
}

void toasts_tutorial_progress(int id, float progress) {   /* TutorialToast.setProgress */
    ToastInstance *t = id ? toast_find(3, 0, id) : NULL;
    if (t) t->current_progress = progress;
}

int toasts_tutorial_visible(int id) { return id && toast_find(3, 0, id) != NULL; }

int toasts_queued_count(void) {
    int n = toast_count;
    for (int i = 0; i < 5; i++) n += toast_used[i];
    return n;
}

static double toast_visibility(const ToastInstance *t, double now) {
    double f = (now - t->animation_time) / 600.0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    f *= f;
    return t->hide ? 1.0 - f : f;
}

/* AdvancementToast.draw; returns 1 = HIDE */
static int advancement_toast_draw(ToastInstance *t, double l) {
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/toasts.png");
    gui_draw_tex(0, 0, 0, 0, 160, 32);
    char lines[4][256], key[64];
    const char *title = t->title;
    int n = split_lines(title, 125, lines, 4);
    uint32_t col = t->adv_frame == FRAME_CHALLENGE ? 0xFF88FF : 0xFFFF00;
    static const char *const FRAMES[3] = {"task", "challenge", "goal"};
    snprintf(key, sizeof key, "advancements.toast.%s", FRAMES[t->adv_frame >= 0 && t->adv_frame <= 2 ? t->adv_frame : 0]);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (n <= 1) {
        font_keep_run(1);   /* one glyph run for the two lines (gui.c) */
        font_draw(i18n(key), 30.0f, 7.0f, col | 0xFF000000u);
        font_keep_run(0);
        font_draw(title, 30.0f, 18.0f, 0xFFFFFFFFu);
    } else if (l < 1500.0) {
        double f = (1500.0 - l) / 300.0;
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        uint32_t alpha = (uint32_t)floor(f * 255.0) << 24 | 0x4000000u;
        font_draw(i18n(key), 30.0f, 11.0f, col | alpha);
    } else {
        double f = (l - 1500.0) / 300.0;
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        uint32_t alpha = (uint32_t)floor(f * 252.0) << 24 | 0x4000000u;
        int y = 16 - n * FONT_HEIGHT / 2;
        for (int i = 0; i < n; i++, y += FONT_HEIGHT) font_draw(lines[i], 30.0f, (float)y, 0xFFFFFF | alpha);
    }
    glDisable(GL_BLEND);
    if (!t->played && l > 0.0) {
        t->played = 1;
        if (t->adv_frame == FRAME_CHALLENGE) sound_play_ui("ui.toast.challenge_complete", 1.0f);
    }
    gui_draw_item(&t->adv_icon, 8, 8);
    return l >= 5000.0;
}

/* RecipeToast.draw; returns 1 = HIDE */
static int recipe_toast_draw(ToastInstance *t, double l) {
    if (t->has_new_outputs) { t->first_draw_time = l; t->has_new_outputs = 0; }
    if (t->output_count == 0) return 1;
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/toasts.png");
    gui_draw_tex(0, 0, 0, 32, 160, 32);
    font_keep_run(1);
    font_draw(i18n("recipe.toast.title"), 30.0f, 7.0f, (uint32_t)-11534256);
    font_keep_run(0);
    font_draw(i18n("recipe.toast.description"), 30.0f, 18.0f, (uint32_t)-16777216);
    long long per = 5000 / t->output_count;
    int idx = (int)(((long long)l / (per > 0 ? per : 1)) % t->output_count);
    gui_draw_item(&t->outputs[idx], 8, 8);
    return l - t->first_draw_time >= 5000.0;
}

/* SystemToast.draw; returns 1 = HIDE */
static int system_toast_draw(ToastInstance *t, double l) {
    if (t->new_display) { t->first_draw_time = l; t->new_display = 0; }
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/toasts.png");
    gui_draw_tex(0, 0, 0, 64, 160, 32);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!t->has_subtitle) {
        font_draw(t->title, 18.0f, 12.0f, (uint32_t)-256);
    } else {
        font_keep_run(1);
        font_draw(t->title, 18.0f, 7.0f, (uint32_t)-256);
        font_keep_run(0);
        font_draw(t->subtitle, 18.0f, 18.0f, (uint32_t)-1);
    }
    glDisable(GL_BLEND);
    return l - t->first_draw_time >= 5000.0;
}

/* TutorialToast.draw (Icons.draw: 20 x 20 from toasts.png at 176 + column * 20, row * 20); returns 1 = HIDE */
static int tutorial_toast_draw(ToastInstance *t, double l) {
    static const int ICONS[5][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {1, 1}};   /* MOVEMENT_KEYS, MOUSE, TREE, RECIPE_BOOK, WOODEN_PLANKS */
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/toasts.png");
    gui_draw_tex(0, 0, 0, 96, 160, 32);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    int ic = t->icon >= 0 && t->icon < 5 ? t->icon : 0;
    gui_draw_tex(6, 6, 176 + ICONS[ic][0] * 20, ICONS[ic][1] * 20, 20, 20);
    if (!t->has_subtitle) {
        font_draw(t->title, 30.0f, 12.0f, (uint32_t)-11534256);
    } else {
        font_keep_run(1);
        font_draw(t->title, 30.0f, 7.0f, (uint32_t)-11534256);
        font_keep_run(0);
        font_draw(t->subtitle, 30.0f, 18.0f, (uint32_t)-16777216);
    }
    if (t->has_progress) {
        gui_draw_rect(3, 28, 157, 29, 0xFFFFFFFFu);
        double d = (l - t->last_delta) / 100.0;   /* MathHelper.clampedLerp(displayed, current, (float)(l - lastDelta) / 100) */
        float s = (float)d;
        float f = s < 0.0f ? t->displayed_progress : s > 1.0f ? t->current_progress
                : t->displayed_progress + (t->current_progress - t->displayed_progress) * s;
        uint32_t col = t->current_progress >= t->displayed_progress ? (uint32_t)-16755456 : (uint32_t)-11206656;
        gui_draw_rect(3, 28, (int)(3.0f + 154.0f * f), 29, col);
        t->displayed_progress = f;
        t->last_delta = l;
    }
    glDisable(GL_BLEND);
    return t->toast_hide;
}

/* GuiToast.ToastInstance.render; returns 1 when the toast finished */
static int toast_render(ToastInstance *t, int width, int slot, double now) {
    if (t->animation_time < 0) {
        t->animation_time = now;
        sound_play_ui("ui.toast.in", 1.0f);
    }
    if (!t->hide && now - t->animation_time <= 600.0) t->visible_time = now;
    glPushMatrix();
    glTranslatef((float)width - 160.0f * (float)toast_visibility(t, now), (float)(slot * 32), (float)(500 + slot));
    double l = now - t->visible_time;
    int hide = t->kind == 1 ? recipe_toast_draw(t, l) : t->kind == 2 ? system_toast_draw(t, l)
             : t->kind == 3 ? tutorial_toast_draw(t, l) : advancement_toast_draw(t, l);
    glPopMatrix();
    if (hide != t->hide) {
        t->animation_time = now - (double)(int)((1.0 - toast_visibility(t, now)) * 600.0);
        t->hide = hide;
        sound_play_ui(hide ? "ui.toast.out" : "ui.toast.in", 1.0f);
    }
    return t->hide && now - t->animation_time > 600.0;
}

void toasts_draw(Game *g, float partial) {
    (void)partial;
    if (!g || g_options.hide_gui) return;
    double now = plat_time() * 1000.0;
    for (int i = 0; i < 5; i++) {
        if (toast_used[i] && toast_render(&toast_slots[i], g->scaled_width, i, now)) toast_used[i] = 0;
        if (toast_used[i] || toast_count == 0) continue;
        memset(&toast_slots[i], 0, sizeof toast_slots[i]);
        toast_slots[i] = toast_queue[toast_head];
        toast_slots[i].animation_time = toast_slots[i].visible_time = -1.0;
        toast_head = (toast_head + 1) % 64;
        toast_count--;
        toast_used[i] = 1;
    }
    glColor4f(1, 1, 1, 1);
}
