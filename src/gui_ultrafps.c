/* gui_ultrafps.c - the "UltraFPS Settings" screen, reached from Video Settings when the client runs with --ultrafps
 * (ultrafps.h), and without the flag the "SlopCraft Settings" screen, which holds the one SlopCraft setting that is
 * not UltraFPS's: the memory profile (memprofile.h), the last row of the first and the only row of the second.
 * Without the flag Video Settings is vanilla's, so the screen is reached as the Config of the "SlopCraft" entry on
 * the Mods screen (gui_menus.c), as Forge's own settings are of its entry there; in both modes that entry opens it. It is SlopCraft's own screen, so there is no vanilla class behind it, but it is built the way
 * GuiVideoSettings is: a GuiOptionsRowList of two 150-wide GuiOptionButton / GuiOptionSlider widgets a row (slot
 * height 25, the list from y 32 to height - 32), the title centred at y 5, and Done (200 wide) at height - 27. A
 * button cycles forward on a click as GameSettings.setOptionValue does; a slider follows the mouse while it is held.
 *
 * A change applies at once where it can. One that needs the chunk meshes rebuilt (biome blend, mesh copies) rebuilds
 * them as Graphics or Smooth Lighting does; one that needs the textures stitched again (texture resolution, atlas
 * limit) waits for Done, as Mipmap Levels' resource reload in vanilla happens once the slider is let go; the chunk
 * builder count takes effect at the next start, which the screen says under its title. The file is written on Done,
 * Escape and every change, as options.txt is. */
#include "gui_screens.h"
#include "render.h"
#include "ultrafps.h"
#include "memprofile.h"
#include <stdlib.h>
#include <string.h>

#define UOPT_MEMORY (-1)   /* the memory profile's row, which is not in ultrafps.c's table */

typedef struct {
    int opt;               /* ultra_opt index, or UOPT_MEMORY */
    Slider s;              /* s.b is the button for both kinds */
} UWidget;

#define UROWS 20
typedef struct {
    Button done;
    ScrollList list;
    UWidget rows[UROWS][2];
    int has[UROWS][2];
    int nrows;
    int resources_dirty;   /* a texture setting changed: reload on Done */
    int threads_at_start;  /* the chunk builder setting the running pool was made with */
    const ScreenClass *options_parent;   /* what Video Settings' GuiOptions goes back to */
    int from_mods;         /* opened as the Mods screen's Config (GuiConfig): Done and Escape go back there */
} UltraData;

static void uw_label(UWidget *w) {
    if (w->opt == UOPT_MEMORY) {
        snprintf(w->s.b.label, sizeof w->s.b.label, "Memory: %s", memp_label(memp_get()));
        return;
    }
    ultra_label(ultra_opt(w->opt), w->s.b.label, (int)sizeof w->s.b.label, i18n("options.on"), i18n("options.off"));
}

static float range_norm(const UltraOpt *o, int v) {
    if (o->max <= o->min) return 0.0f;
    float f = (float)(v - o->min) / (float)(o->max - o->min);
    return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
}

static int range_denorm(const UltraOpt *o, float f) {
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return o->min + (int)(f * (float)(o->max - o->min) + 0.5f);
}

static void uw_make(UWidget *w, int opt, int x) {
    memset(w, 0, sizeof *w);
    w->opt = opt;
    button_init(&w->s.b, 100 + opt, x, 0, 150, 20, "");
    const UltraOpt *o = ultra_opt(opt);
    if (o && o->kind == UOPT_RANGE) w->s.value = range_norm(o, ultra_get(o));
    uw_label(w);
}

/* a setting changed: what it needs now, and the file */
static void apply_change(Game *g, UltraData *d, const UltraOpt *o, int old) {
    if (ultra_get(o) == old) return;
    if (o->apply == UAPPLY_CHUNKS) gui_apply_render_settings(g);
    else if (o->apply == UAPPLY_RESOURCES) d->resources_dirty = 1;
    ultra_save_current();
}

/* The memory profile: low, balanced, high, wrapping. A choice made here replaces --memory-profile's for the rest of
 * the run, and is saved in options.txt (slopcraftMemoryProfile) as the other options are, at once. What it changes
 * applies at once too: the renderer drops or stops keeping what the new profile does not allow
 * (chunks_memory_profile_changed) and the sound cache is trimmed on the next tick. Nothing waits for a restart. */
static void memory_cycle(Game *g) {
    int next = (memp_get() + 1) % MEMP_COUNT;
    memp_set_override(-1);
    memp_set(next);
    g_options.memory_profile = next;
    chunks_memory_profile_changed();
    gui_save_options(g);
}

/* GuiOptionButton: the next value, wrapping */
static void uw_cycle(Game *g, UltraData *d, UWidget *w) {
    if (w->opt == UOPT_MEMORY) { memory_cycle(g); uw_label(w); return; }
    const UltraOpt *o = ultra_opt(w->opt);
    int old = ultra_get(o), v = old;
    if (o->kind == UOPT_BOOL) v = !old;
    else if (o->kind == UOPT_CHOICE) {
        int i = 0;
        while (i < o->nchoices && o->values[i] != old) i++;
        v = o->values[i < o->nchoices ? (i + 1) % o->nchoices : 0];
    }
    ultra_set(o, v);
    uw_label(w);
    apply_change(g, d, o, old);
}

/* GuiOptionSlider: the value under the mouse */
static void uw_slide(Game *g, UltraData *d, UWidget *w, int mx) {
    const UltraOpt *o = ultra_opt(w->opt);
    int old = ultra_get(o);
    float f = (float)(mx - (w->s.b.x + 4)) / (float)(w->s.b.w - 8);
    ultra_set(o, range_denorm(o, f));
    w->s.value = range_norm(o, ultra_get(o));
    uw_label(w);
    apply_change(g, d, o, old);
}

static void uw_draw(Game *g, UltraData *d, UWidget *w, int mx, int my) {
    const UltraOpt *o = ultra_opt(w->opt);
    if (o && o->kind == UOPT_RANGE) {
        if (w->s.dragging) uw_slide(g, d, w, mx);
        slider_draw(&w->s, mx, my);
    } else {
        button_draw(&w->s.b, mx, my);
    }
}

static void ultra_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)x; (void)w; (void)h; (void)hovered;
    UltraData *d = l->ctx;
    for (int c = 0; c < 2; c++) {
        if (!d->has[index][c]) continue;
        d->rows[index][c].s.b.y = y;
        uw_draw(&g_game, d, &d->rows[index][c], mx, my);
    }
}

static void ultra_init(Screen *s, Game *g) {
    (void)g;
    UltraData *d = s->data;
    button_init(&d->done, 200, s->width / 2 - 100, s->height - 27, 200, 20, i18n("gui.done"));
    screen_button_ref(&d->done);   /* [forgegui2] the screen's buttonList, as Video Settings' Done (the rows are a list) */
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 32, 25, 400, s->width / 2 + 124 + 32);
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = ultra_draw_entry;
    /* UltraFPS's settings (none without the flag), then the memory profile */
    int n = g_ultrafps ? ultra_opt_count() : 0, total = n + 1;
    d->nrows = 0;
    for (int i = 0; i < total && d->nrows < UROWS; i += 2) {
        int r = d->nrows++;
        d->has[r][0] = 1;
        d->has[r][1] = i + 1 < total;
        uw_make(&d->rows[r][0], i < n ? i : UOPT_MEMORY, s->width / 2 - 155);
        if (d->has[r][1]) uw_make(&d->rows[r][1], i + 1 < n ? i + 1 : UOPT_MEMORY, s->width / 2 - 155 + 160);
    }
    d->list.size = d->nrows;
}

static void ultra_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    UltraData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(g_ultrafps ? "UltraFPS Settings" : "SlopCraft Settings", s->width / 2, 5, 0xFFFFFF);
    static const char *const MEMORY_NOTE[MEMP_COUNT] = {
        "Memory: Low caps the sound cache and trims the heap",
        "Memory: Balanced is SlopCraft's usual use of memory",
        "Memory: High fills free memory with meshes and sounds"};
    if (g_ultrafps && g_ultra.builder_threads != d->threads_at_start)
        font_draw_centered("Chunk Builders applies at the next start", s->width / 2, 17, 0xA0A0A0);
    else if (d->resources_dirty)
        font_draw_centered("Textures reload on Done", s->width / 2, 17, 0xA0A0A0);
    else if (!g_ultrafps)
        font_draw_centered(MEMORY_NOTE[memp_get()], s->width / 2, 17, 0xA0A0A0);
    button_draw(&d->done, mx, my);
}

/* leaving: the reload a texture setting waits for, the file, and back to Video Settings */
static void ultra_leave(Screen *s, Game *g, int to_video) {
    UltraData *d = s->data;
    const ScreenClass *back = d->options_parent;
    if (d->resources_dirty) { d->resources_dirty = 0; game_refresh_resources(g); }
    ultra_save_current();
    gui_save_options(g);
    if (d->from_mods) game_display_screen(g, screen_mod_list_back());   /* GuiConfig: parentScreen, either way */
    else game_display_screen(g, to_video ? screen_video_settings_back(back) : NULL);
}

static void ultra_action(Screen *s, Game *g, Button *b) {   /* actionPerformed: Done, id 200 ([forgegui3] a mod's too) */
    if (b->id == 200) ultra_leave(s, g, 1);
}

static void ultra_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    UltraData *d = s->data;
    if (button != 0) return;
    /* Done, then [forgegui3] the mods' buttons (game.c screen_buttons_click: [forgegui4] each the press is on) */
    Button *done[1] = {&d->done};
    int on_done = button_hit(&d->done, x, y);
    if (screen_buttons_click(done, 1, x, y, ultra_action) == 2 || on_done) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (!sl_mouse_in_bounds(l, y)) return;
    int idx = sl_index_at(l, x, y);
    if (idx < 0) return;
    for (int c = 0; c < 2; c++) {
        if (!d->has[idx][c]) continue;
        UWidget *w = &d->rows[idx][c];
        w->s.b.y = sl_entry_y(l, idx);
        if (!button_hit(&w->s.b, x, y)) continue;
        if (ultra_opt(w->opt) && ultra_opt(w->opt)->kind == UOPT_RANGE) {
            uw_slide(g, d, w, x);
            w->s.dragging = 1;
        } else {
            uw_cycle(g, d, w);
        }
        gui_play_click();
        l->enabled = 0;
        break;
    }
}

static void ultra_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y; (void)button;
    UltraData *d = s->data;
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) if (d->has[r][c]) d->rows[r][c].s.dragging = 0;
    d->list.enabled = 1;
}

static void ultra_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((UltraData *)s->data)->list, delta); }

/* GuiScreen.keyTyped: Escape closes the screen to the game, as it does from Video Settings */
static void ultra_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)chr;
    if (key == KEY_ESCAPE) ultra_leave(s, g, 0);
}

static void ultra_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass ULTRAFPS_CLASS = {.name = "UltraFPSSettings", .init = ultra_init, .draw = ultra_draw,
    .key = ultra_key, .mouse_down = ultra_mouse_down, .mouse_up = ultra_mouse_up, .wheel = ultra_wheel,
    .close = ultra_close, .pauses_game = 1};

Screen *screen_ultrafps_settings(const ScreenClass *options_parent) {
    static int threads_at_start = -1;   /* the setting the batcher pool was started with: only this screen changes it */
    if (threads_at_start < 0) threads_at_start = g_ultra.builder_threads;
    UltraData *d = xcalloc(1, sizeof *d);
    d->options_parent = options_parent;
    d->threads_at_start = threads_at_start;
    return screen_new(&ULTRAFPS_CLASS, d);
}

/* the same screen as the Config of the Mods screen's "SlopCraft" entry, which is where it is reached in normal mode
 * (Video Settings stays vanilla's there) */
Screen *screen_slopcraft_settings_from_mods(void) {
    Screen *s = screen_ultrafps_settings(NULL);
    ((UltraData *)s->data)->from_mods = 1;
    return s;
}
