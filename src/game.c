/* game.c - Minecraft.java: startup, runGameLoop/runTick, input dispatch, click handling, world session management,
 * and EntityRenderer.updateCameraAndRender / renderWorldPass orchestration. */
#include "portal.h"
#include "game.h"
#include "mods.h"
#include "gui.h"
#include "gui_screens.h"   /* [gui] narrator / options save for dispatchKeypresses */
#include "render.h"
#include "render_gl.h"   /* glx_switch: the "glpath" script op */
#include "ultrafps.h"   /* --ultrafps (a stand-in until section ucore's ultrafps.h is merged) */
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "assets.h"
#include "events.h"
#include "sound.h"
#include "audio.h"   /* sound_play_ex / sound_stop for jukebox records */
#include "particles.h"
#include "blocks_internal.h"
#include "net.h"
#include "server.h"
#include "render_tile.h"
#include "maps.h"
#include "advancements.h"
#include "commands.h"
#include "scoreboard.h"
#include "anvil_convert.h"
#include "dragon_fight.h"
#include "profiler.h"   /* Minecraft.profiler: the Shift+F3 pie chart sections */
#include "sandbox.h"    /* OpenBSD unveil + pledge; a no-op everywhere else */
#include "fetch.h"      /* --fetch-assets: the game files from Mojang's servers */
#include "forge.h"      /* the optional Forge compatibility layer; empty inline functions unless FORGE is defined */
#include "ultrafps.h"   /* --ultrafps: the UltraFPS mode and its settings (ultrafps.h) */
#include "memprofile.h" /* --memory-profile: the memory profile (memprofile.h) */
#include "render_lod.h" /* the far ring and the horizon (a mod's sc.view / sc.lod) */
#include "cpu.h"        /* run-time CPU feature detection for the SIMD paths */
#include "render_mobs.h"
#include "entity_internal.h"
#include "gui_container.h"
#include "tile_tick.h"   /* tile_entities_tick / tile_entities_tick_client */
#include "item.h"        /* item_use_action */
#include "server_internal.h"   /* sv_change_dimension (server_players.c) */
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>     /* _chdir */
#else
#include <unistd.h>     /* chdir */
#endif

Game g_game;

static double g_prof_frame;      /* SC_PROFILE: wall time of render_frame + buffer swap, summed over 20 frames */
static double g_render_start;    /* plat_time() when render_frame began: the chunk upload budget counts from here */
static double g_prof_ticks;      /* SC_PROFILE: wall time spent in run_tick (world ticks, chunk loading, saving) */

/* mods.h (mods_draw.c): the mods' drawing passes; NULL without the mod layer */
void (*g_mods_draw_pass_hook)(int pass, float partial, int width, int height);
void (*g_mods_draw_frame_hook)(int passes, float partial, int width, int height);
static void run_command_as_operator(Game *g, const char *line);

/* ------------------------------------------------------------------ screens */
Screen *screen_new(const ScreenClass *cls, void *data) {
    Screen *s = xcalloc(1, sizeof *s);
    s->cls = cls;
    s->data = data;
    return s;
}

static void update_scaled(Game *g) {
    int scale = 1;
    int limit = g_options.gui_scale ? g_options.gui_scale : 1000;
    while (scale < limit && g->display_width / (scale + 1) >= 320 && g->display_height / (scale + 1) >= 240) scale++;
    if (gui_is_unicode() && scale % 2 != 0 && scale != 1) scale--;   /* ScaledResolution: Minecraft.isUnicode */
    g->scale_factor = scale;
    g->scaled_width = (g->display_width + scale - 1) / scale;
    g->scaled_height = (g->display_height + scale - 1) / scale;
}

static void set_ingame_focus(Game *g) {
    if (g->in_game_has_focus || !g->focused) return;
    g->in_game_has_focus = 1;
    plat_grab_mouse(1);
    int dx, dy;
    plat_mouse_delta(&dx, &dy);
    g->left_click_counter = 10000;
}

static void set_ingame_not_focus(Game *g) {
    if (!g->in_game_has_focus) return;
    keys_unpress_all(&g_options);
    g->in_game_has_focus = 0;
    plat_grab_mouse(0);
}

/* game.h: Minecraft.setIngameFocus / setIngameNotInFocus as a Forge mod calls them */
void game_set_ingame_focus(Game *g, int on) {
    if (on) set_ingame_focus(g);
    else set_ingame_not_focus(g);
}

int (*g_forge_screen_open_hook)(Game *g, const char *vanilla_name);
int g_forge_screen_event_posted;
int (*g_forge_screen_event_hook)(Game *g, int what, int a, int b, int c, float partial);
int (*g_forge_input_hook)(Game *g, const Event *ev, int op);   /* [fgmisc] LWJGL's input queues (game.h) */

static int screen_event(Game *g, int what, int a, int b, int c, float partial);
static Screen *loop_screen(Game *g);
static Screen *kept_screen;   /* game_display_screen_over's (below) */

/* [forgegui] the screen whose initGui is running: the first ButtonList it fills is its buttonList (s->buttons) */
static Screen *g_screen_initing;
static int g_screen_init_seen;
unsigned g_screen_action_serial;

void screen_buttons_seen(struct ButtonList *l) {
    if (!g_screen_initing || g_screen_init_seen) return;
    g_screen_init_seen = 1;
    g_screen_initing->buttons = l;
}

/* GuiScreen.setWorldAndResolution as Forge patches it: InitGuiEvent.Pre (the Forge layer's bus, then the Lua mods',
 * which see its cancel) with the list as it stands - empty for a screen just made, the old layout's when it is laid
 * out again; cancelled, "this.buttonList.clear(); this.initGui();" are skipped; then InitGuiEvent.Post, the Forge
 * layer's and the Lua mods'. The mods' buttons of a screen are cleared with its own (mods.c, Guis.engineScreenInput). */
static void screen_init(Game *g, Screen *s, int again) {
    int cancelled = screen_event(g, GSE_OPEN, again, 0, 0, 0.0f);
    if (g->screen != s) return;
    if (mods_active()) cancelled = !mods_event_gui_init_ex(s->cls->name, 0, s->width, s->height, cancelled);
    if (g->screen != s) return;
    if (!cancelled && s->cls->init) {
        Screen *outer = g_screen_initing;
        int outer_seen = g_screen_init_seen;
        g_screen_initing = s;
        g_screen_init_seen = 0;
        s->nrefs = 0;   /* [forgegui2] "this.buttonList.clear()": initGui registers them again */
        s->cls->init(s, g);
        g_screen_initing = outer;
        g_screen_init_seen = outer_seen;
    }
    if (g->screen != s) return;
    screen_event(g, GSE_INIT_POST, !cancelled, 0, 0, 0.0f);
    if (g->screen == s && mods_active()) mods_event_gui_init_ex(s->cls->name, 1, s->width, s->height, 0);
}

static void screen_ref_add(Screen *s, Button *b) {
    if (!s || !b || s->nrefs >= (int)(sizeof s->refs / sizeof s->refs[0])) return;
    for (int i = 0; i < s->nrefs; i++) if (s->refs[i] == b) return;
    s->refs[s->nrefs++] = b;
}

/* [forgegui2] game.h: a button the screen keeps outside a ButtonList, in its buttonList after the ButtonList's */
void screen_button_ref(Button *b) { screen_ref_add(g_screen_initing, b); }

/* [forgegui3] game.h: "this.buttonList.add(b)" from the screen's updateScreen or actionPerformed (GuiBeacon's power
 * buttons), and "this.buttonList.clear()" from its actionPerformed - the mods' buttons go with its own (mods.c
 * gui_buttons_pull, Guis.pullEngineButtons follow g_screen_list_clears) */
unsigned g_screen_list_clears;

void screen_button_add(Button *b) { screen_ref_add(g_screen_initing ? g_screen_initing : loop_screen(&g_game), b); }

void screen_buttons_clear(void) {
    Screen *s = g_screen_initing ? g_screen_initing : loop_screen(&g_game);
    if (!s) return;
    s->nrefs = 0;
    if (s->buttons) { s->buttons->n = 0; s->buttons->selected = -1; }
    g_screen_list_clears++;
}

/* game.h: the screen's own buttons, those a mod took out of the list left out: the ButtonList's, then those kept
 * elsewhere */
int screen_buttons_get(const Screen *s, ScreenButton *out, int max) {
    const ButtonList *l = s ? s->buttons : NULL;
    int n = 0;
    for (int i = 0, all = (l ? l->n : 0) + (s ? s->nrefs : 0); i < all && n < max; i++) {
        const Button *b = l && i < l->n ? &l->b[i] : s->refs[i - (l ? l->n : 0)];
        if (b->removed) continue;
        ScreenButton *o = &out[n++];
        o->serial = b->serial;
        o->id = b->id; o->x = b->x; o->y = b->y; o->w = b->w; o->h = b->h;
        o->enabled = b->enabled; o->visible = b->visible;
        snprintf(o->label, sizeof o->label, "%s", b->label);
    }
    return n;
}

/* game.h: the list as a mod left it. A button it removed stays in the array, after the others (the screen finds its
 * own buttons by id: bl_find), neither drawn nor pressed; the pressed one (GuiScreen.selectedButton) followed. One kept
 * outside the ButtonList stays where the screen keeps it, its fields changed or marked removed. */
void screen_buttons_set(Screen *s, const ScreenButton *in, int n) {
    ButtonList *l = s ? s->buttons : NULL;
    static ButtonList was;
    int used[MAX_BUTTONS] = {0}, k = 0;
    if (!s) return;
    for (int r = 0; r < s->nrefs; r++) {
        Button *b = s->refs[r];
        int i;
        for (i = 0; i < n && in[i].serial != b->serial; i++) {}
        b->removed = i >= n;
        if (i >= n) continue;
        b->id = in[i].id; b->x = in[i].x; b->y = in[i].y; b->w = in[i].w; b->h = in[i].h;
        b->enabled = in[i].enabled; b->visible = in[i].visible;
        snprintf(b->label, sizeof b->label, "%s", in[i].label);
    }
    if (!l) return;
    was = *l;
    l->selected = -1;
    for (int i = 0; i < n && k < MAX_BUTTONS; i++) {
        int j;
        for (j = 0; j < was.n && (used[j] || was.b[j].serial != in[i].serial); j++) {}
        if (j >= was.n) continue;
        used[j] = 1;
        Button *b = &l->b[k];
        *b = was.b[j];
        b->id = in[i].id; b->x = in[i].x; b->y = in[i].y; b->w = in[i].w; b->h = in[i].h;
        b->enabled = in[i].enabled; b->visible = in[i].visible; b->removed = 0;
        snprintf(b->label, sizeof b->label, "%s", in[i].label);
        if (was.selected == j) l->selected = k;
        k++;
    }
    for (int j = 0; j < was.n && k < MAX_BUTTONS; j++) {
        if (used[j]) continue;
        l->b[k] = was.b[j];
        l->b[k].removed = 1;
        if (was.selected == j) l->selected = k;
        k++;
    }
    l->n = k;
}

/* [forgegui] the ActionPerformedEvent.Post owed once the screen has acted on its button (game_handle_event), and
 * [forgegui3] on which buses: 1 the Forge layer's, 2 the Lua mods' (a mod's button is in the list of its own kind) */
static unsigned g_action_post_serial, g_action_post_screen;
static int g_action_post_pending, g_action_post_buses;
/* [forgegui3] a left press under way (game_screen_mouse_down): 1 while GuiScreen.mouseClicked's loop is owed the mods'
 * buttons, 2 once it has had them or ended ("break" on a cancelled Pre); 0 outside a press */
static int g_mods_press;
int g_screen_mod_pressed;
static unsigned screen_serial;   /* counts the screens put up: whether the one an input went to is still up */

/* [forgegui5] the press under way (game_screen_mouse_down): the screen whose mouseClicked has it, and whether another
 * screen has replaced it since. Vanilla's and Forge's mouseClicked go on over the old screen object after an
 * actionPerformed (or an ActionPerformedEvent.Pre handler) put another screen up: the rest of its buttonList - Pre
 * (its gui the old screen), the press sound, its actionPerformed; no Post, it is not mc.currentScreen - and what the
 * subclass does after super.mouseClicked (its text fields, lists). So the replaced screen is closed as vanilla's
 * displayGuiScreen closes it (GSE_CLOSE, its class's closed: onGuiClosed), its memory (its class's close) kept until
 * the press is over (screen_release); the loops go on over it (screen_shown stays the same while it lives), and the
 * events of its loop are posted for it (screen_event_screen: the mods' view of it, its list of the mods' buttons). */
static Screen *g_press_screen;
static unsigned g_press_shown;
static int g_press_replaced;
static int g_displaying;   /* game_display_screen is putting a screen up: the events posted are the new screen's */

int screen_event_old(void) { return g_press_replaced && !g_displaying && g_game.screen != g_press_screen; }

Screen *screen_event_screen(void) { return screen_event_old() ? g_press_screen : g_game.screen; }

int screen_press_keeps(const Screen *s) { return s && s == g_press_screen; }

Screen *screen_loop_screen(void) { return loop_screen(&g_game); }

/* the screen GuiScreen.mouseClicked's loop runs on: the press's (replaced or not), else the one that is up */
static Screen *loop_screen(Game *g) { return g_press_screen ? g_press_screen : g->screen; }

/* a screen gone: its memory freed (its class's close) - [forgegui5] once the press is over for the press's own */
static void screen_release(Game *g, Screen *s) {
    if (!s) return;
    if (s == g_press_screen) { g_press_replaced = 1; return; }
    if (s->cls->close) s->cls->close(s, g);
    free(s);
}

/* [forgegui2] the mod's button a Pre handler's setButton picked: a stand-in the screen's actionPerformed is handed
 * (vanilla's switch on its id: GuiIngameMenu's case 0 opens the options for a mod's button of id 0 as for its own) */
static Button g_action_mod;
static int g_action_mod_set;
Button *g_screen_action_button;

void screen_action_mod_button(int id, int x, int y, int w, int h, int enabled, int visible, const char *label) {
    button_init(&g_action_mod, id, x, y, w, h, label ? label : "");
    g_action_mod.serial = 0;
    g_action_mod.enabled = enabled;
    g_action_mod.visible = visible;
    g_action_mod_set = 1;
}

/* the screen's own button of that serial, NULL for none */
static Button *screen_own_button(Screen *s, unsigned serial) {
    ButtonList *l = s->buttons;
    for (int k = 0; l && k < l->n; k++) if (l->b[k].serial == serial && !l->b[k].removed) return &l->b[k];
    for (int r = 0; r < s->nrefs; r++) if (s->refs[r]->serial == serial && !s->refs[r]->removed) return s->refs[r];
    return NULL;
}

/* the press goes on to actionPerformed: its Post owed on those buses, and the button the screen acts on - one of its
 * own (serial), or the mod's stand-in */
static Button *screen_action_owed(Game *g, unsigned serial, int buses) {
    Screen *s = loop_screen(g);
    /* [forgegui5] "if (this.equals(this.mc.currentScreen))": no Post for a screen another one has replaced */
    g_action_post_pending = s && s == g->screen;
    g_action_post_serial = serial;
    g_action_post_screen = screen_serial;
    g_action_post_buses = buses;
    if (!s) return NULL;
    return serial ? screen_own_button(s, serial) : g_action_mod_set ? &g_action_mod : NULL;
}

/* Forge's GuiScreen.mouseClicked for the screen's own button b: ActionPerformedEvent.Pre on the Forge layer's bus,
 * then the Lua mods' (seeing the first's setButton); 0 when cancelled, else 1 and the button the screen acts on */
static int screen_action_pre(Game *g, Button *b, Button **act) {
    unsigned shown = screen_shown(), serial = b->serial;
    int cancelled;
    g_screen_action_serial = serial;
    g_action_mod_set = 0;
    *act = NULL;
    cancelled = screen_event(g, GSE_ACTION_PRE, (int)serial, 0, 0, 0.0f);
    serial = g_screen_action_serial;
    if (!cancelled && screen_event_screen() && mods_active())
        cancelled = !mods_event_gui_action(screen_event_screen()->cls->name, 0, &serial);
    if (cancelled) {
        if (g_mods_press) g_mods_press = 2;   /* [forgegui3] "if (post(event)) break;": no mod's button is pressed */
        return 0;
    }
    /* [forgegui5] a handler that put another screen up does not end the press's loop (its screen lives on); outside
     * a press the screen is gone */
    if (!shown || screen_shown() != shown) return 0;
    *act = screen_action_owed(g, serial, 3);
    return 1;
}

/* "if (this.equals(this.mc.currentScreen)) post(new ActionPerformedEvent.Post(...))" */
static void screen_button_post(Game *g);

unsigned screen_shown(void) {
    if (g_press_screen) return g_press_shown;   /* [forgegui5] the press's screen lives until the press is over */
    return g_game.screen ? screen_serial + 1 : 0;
}

/* game.h: [forgegui4] actionPerformed for one button of the loop, then its Post */
int screen_button_done(ScreenAction act, Button *b) {
    Game *g = &g_game;
    unsigned shown = screen_shown();
    Screen *s = loop_screen(g);
    if (s && b && s->buttons && b >= s->buttons->b && b < s->buttons->b + s->buttons->n)
        s->buttons->selected = (int)(b - s->buttons->b);   /* this.selectedButton = guibutton */
    if (s && b && act) act(s, g, b);
    screen_button_post(g);
    return shown && screen_shown() == shown;
}

void screen_press_consumed(void) {
    if (g_mods_press) g_mods_press = 2;
}

/* game.h: the mods' buttons past the screen's own in GuiScreen.mouseClicked's loop - the Forge layer's
 * (Guis.engineScreenLifecycle: GSE_MOD_PRESS), then the Lua mods' (mods.c mods_gui_buttons_press_from) - every one the
 * press is on, from where the last one pressed was */
int screen_mods_press(int mx, int my, ScreenAction act) {
    Game *g = &g_game;
    unsigned shown = screen_shown(), serial = 0;
    int pressed = 0, from = 0, r;
    if (g_mods_press != 1 || !loop_screen(g)) return 0;
    g_mods_press = 2;
    while (g_forge_screen_event_hook) {
        g_action_mod_set = 0;
        g_screen_mod_pressed = 0;
        g_screen_action_serial = 0;
        r = g_forge_screen_event_hook(g, GSE_MOD_PRESS, mx, my, from, 0.0f);
        if (screen_shown() != shown) return 2;
        if (r) return pressed;   /* "if (post(event)) break;" */
        if (g_screen_mod_pressed <= from) break;
        from = g_screen_mod_pressed;
        pressed = 1;
        if (!screen_button_done(act, screen_action_owed(g, g_screen_action_serial, 1))) return 2;
    }
    for (from = 0; mods_active();) {
        r = mods_gui_buttons_press_from(loop_screen(g)->cls->name, mx, my, &serial, &from);
        if (screen_shown() != shown) return 2;
        if (r <= 0) break;   /* 0: Pre cancelled, the loop ends; -1: no more */
        pressed = 1;
        if (!screen_button_done(act, screen_action_owed(g, serial, 2))) return 2;
    }
    return pressed;
}

/* game.h: [forgegui4] buttons kept outside a ButtonList, then the mods' */
int screen_buttons_click(Button *const *bs, int n, int mx, int my, ScreenAction act) {
    unsigned shown = screen_shown();
    int pressed = 0, r;
    if (g_mods_press == 2) return 0;   /* the loop has ended (a cancelled Pre) */
    for (int i = 0; i < n; i++) {
        Button *b = bs[i], *a;
        if (!b || !button_hit(b, mx, my)) continue;
        int go = screen_button_act(b, &a);
        if (screen_shown() != shown) return 2;
        if (!go) return pressed;   /* "if (post(event)) break;" */
        gui_play_click();
        pressed |= a != NULL;
        if (!screen_button_done(act, a)) return 2;
    }
    r = screen_mods_press(mx, my, act);
    return r == 2 ? 2 : pressed | r;
}

int screen_button_act(Button *b, Button **act) {
    Game *g = &g_game;
    Screen *s = loop_screen(g);
    int own = 0;
    for (int r = 0; s && r < s->nrefs && !own; r++) own = s->refs[r] == b;
    for (int k = 0; s && s->buttons && k < s->buttons->n && !own; k++) own = &s->buttons->b[k] == b;
    *act = b;
    if (!own) return 1;
    return screen_action_pre(g, b, act);
}

int screen_button_pre(struct ButtonList *l, int i) {
    Game *g = &g_game;
    Button *act;
    g_screen_action_button = NULL;
    if (!loop_screen(g) || loop_screen(g)->buttons != l || i < 0 || i >= l->n) return i;
    if (!screen_action_pre(g, &l->b[i], &act)) return -1;
    if (act && act >= l->b && act < l->b + l->n) return (int)(act - l->b);
    g_screen_action_button = act;
    return -2;
}

/* game.h: a press on the screen that is up, at mx, my in its scaled coordinates (handle_event's EV_MOUSE_DOWN):
 * MouseInputEvent.Pre, the screen's mouseClicked - [forgegui3] whose loop over the buttonList has the screen's own
 * buttons, then the mods' (screen_mods_press), each acted on by the screen as Forge's mouseClicked hands every one to
 * actionPerformed - then MouseInputEvent.Post */
void game_screen_mouse_down(Game *g, int mx, int my, int key) {
    unsigned shown = screen_serial;
    Screen *s, *outer = g_press_screen;
    unsigned outer_shown = g_press_shown;
    int outer_replaced = g_press_replaced, outer_mods = g_mods_press;
    if (!g->screen || screen_event(g, GSE_MOUSE, mx, my, key, 0.0f)) return;
    if (!g->screen || screen_serial != shown) return;
    s = g->screen;
    g_action_post_pending = 0;
    g_mods_press = key == MOUSE_LEFT;
    /* [forgegui5] the screen keeps its memory until its mouseClicked is over, another screen put up or not */
    g_press_screen = s;
    g_press_shown = screen_serial + 1;
    g_press_replaced = 0;
    if (s->cls->mouse_down) s->cls->mouse_down(s, g, mx, my, key);
    screen_button_post(g);   /* [forgegui] ActionPerformedEvent.Post for a button the screen acted on itself */
    /* [forgegui4] the screen's mouseClicked did not come to its loop (one without buttons of its own that is not a
     * container screen): the mods' buttons, for whose press its actionPerformed (GuiScreen's) does nothing. Not when it
     * returned before super.mouseClicked (screen_press_consumed). */
    if (g_mods_press == 1) screen_mods_press(mx, my, NULL);
    g_mods_press = outer_mods;
    g_press_screen = outer;
    g_press_shown = outer_shown;
    if (g_press_replaced && g->screen != s) {   /* another screen replaced it: freed now its press is over */
        g_press_replaced = outer_replaced;
        if (s != kept_screen) screen_release(g, s);   /* (one a mod's screen was put up over is kept) */
        return;
    }
    g_press_replaced = outer_replaced;
    if (g->screen && screen_serial == shown)
        screen_event(g, GSE_MOUSE_POST, mx, my, key, 0.0f);   /* [luaevents] MouseInputEvent.Post */
}

static void screen_button_post(Game *g) {
    if (!g_action_post_pending) return;
    g_action_post_pending = 0;
    if (!g->screen || g_action_post_screen != screen_serial) return;
    unsigned serial = g_action_post_serial;
    if (g_action_post_buses & 1) screen_event(g, GSE_ACTION_POST, (int)serial, 0, 0, 0.0f);
    if ((g_action_post_buses & 2) && g->screen && g_action_post_screen == screen_serial && mods_active())
        mods_event_gui_action(g->screen->cls->name, 1, &serial);
}

static int screen_event(Game *g, int what, int a, int b, int c, float partial) {
    /* [forgegui5] the screen the event is for: the one that is up, or the press's another replaced (its loop's) */
    Screen *s = screen_event_screen();
    /* [forgegui3] the Forge layer's MouseInputEvent.Post too, after the screen had the input (GuiScreen.handleInput) */
    int taken = g_forge_screen_event_hook && s ? g_forge_screen_event_hook(g, what, a, b, c, partial) : 0;
    s = screen_event_screen();
    /* [luaevents] the Lua mods' GuiScreenEvents after the Forge layer's (mods.c: a cancelled Pre arrives cancelled) */
    if (s && mods_active())
        taken = mods_event_gui_screen(s->cls->name, what, a, b, c, partial, s->width, s->height, taken);
    return taken;
}

/* game_display_screen_over: the screen a Forge mod's screen was put up over, kept open; and whether the mod's is
 * being shown now */
static Screen *kept_screen;
static int showing_over;

static void close_kept_screen(Game *g) {
    Screen *k = kept_screen;
    kept_screen = NULL;
    if (!k) return;
    if (k->cls->closed) k->cls->closed(k, g);
    screen_release(g, k);
}

void game_display_screen(Game *g, Screen *s) {
    thread_guard_client_only("game_display_screen");
    /* Minecraft.displayGuiScreen posts GuiOpenEvent first: a mod may put its own screen up in place of this one
     * (IndustrialCraft's sound options), ask for none, or cancel the change */
    /* the Lua mods' GuiOpenEvent (the Forge layer posts its own, below): cancelled, the screen does not change */
    if ((s || g->screen) && !mods_event_gui_open(s ? s->cls->name : NULL)) {
        if (s) { free(s->data); free(s); }
        return;
    }
    if (g_forge_screen_open_hook && !g_forge_screen_event_posted && (s || g->screen)) {
        int r = g_forge_screen_open_hook(g, s ? s->cls->name : NULL);
        if (r) {
            if (s) { free(s->data); free(s); }
            if (r == 1) return;
            s = NULL;
        }
    }
    g_displaying++;
    /* a screen other than the mod's replaces the mod's: the one it was put up over closes as it would have then */
    if (kept_screen && !showing_over) close_kept_screen(g);
    screen_serial++;
    if (g->screen) {
        Screen *old = g->screen;
        /* [forgegui5] a 1: the press's screen, whose loop goes on over it (the mods keep their view of it) */
        screen_event(g, GSE_CLOSE, old == g_press_screen, 0, 0, 0.0f);
        if (old->cls->closed) old->cls->closed(old, g);   /* oldScreen.onGuiClosed() */
        g->screen = NULL;
        screen_release(g, old);
    }
    if (!s && !g->world) s = screen_main_menu();
    else if (!s && g->player && g->player->dead) s = screen_game_over();
    g->screen = s;
    if (s) {
        set_ingame_not_focus(g);
        keys_unpress_all(&g_options);
        s->width = g->scaled_width;
        s->height = g->scaled_height;
        screen_init(g, s, s->buttons != NULL);
    } else {
        sound_resume_all();     /* Minecraft.displayGuiScreen(null): SoundHandler.resumeSounds */
        set_ingame_focus(g);
    }
    g_displaying--;
}

/* game.h: Minecraft.displayGuiScreen of a Forge mod's screen over the screen that is up. Vanilla's displayGuiScreen
 * replaces a container screen without closing its container (only EntityPlayerSP.closeScreen tells the server), so
 * a mod's screen shown over a chest (JEI's recipes) goes back to it with displayGuiScreen(parent), and the chest is
 * still open. keep: the screen that is up is kept as it is - GSE_CLOSE only, for the mods' view of it - until
 * game_resume_screen puts it back or a screen other than the mod's own replaces the mod's. */
void game_display_screen_over(Game *g, Screen *s, int keep) {
    thread_guard_client_only("game_display_screen_over");
    if (keep && g->screen && !kept_screen) {
        /* [forgegui5] the press's screen: its loop goes on over it, as over one replaced */
        int pressed = g->screen == g_press_screen;
        screen_event(g, GSE_CLOSE, pressed, 0, 0, 0.0f);
        if (pressed) g_press_replaced = 1;
        kept_screen = g->screen;
        g->screen = NULL;
    }
    showing_over = 1;
    game_display_screen(g, s);
    showing_over = 0;
}

Screen *game_kept_screen(void) { return kept_screen; }

void game_resume_screen(Game *g) {
    Screen *k = kept_screen;
    if (!k) return;
    kept_screen = NULL;
    game_display_screen(g, k);
}

/* Minecraft.displayInGameMenu (Esc or lost focus with no screen open): GuiIngameMenu, and in single player
 * SoundHandler.pauseSounds */
static void display_in_game_menu(Game *g) {
    if (g->screen) return;
    game_display_screen(g, screen_pause());
    /* isSingleplayer() && !integratedServer.getPublic(): single player is a loopback connection here, so testing
     * for no connection at all never paused anything */
    if (net_is_local() && !server_lan_public()) sound_pause_all();
}

/* GuiNewChat.printChatMessageWithOptionalDeletion: the message and its drawn lines (gui.c), then the log line */
void game_chat_id(Game *g, int id, const char *text) {
    thread_guard_client_only("game_chat");
    hud_chat_print(g, text, id);
    char plain[512];   /* LOGGER.info("[CHAT] {}", getUnformattedText()): no formatting codes */
    snprintf(plain, sizeof plain, "%s", text);
    net_strip_formatting(plain);
    log_info("[CHAT] %s", plain);
}

void game_chat(Game *g, const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    game_chat_id(g, 0, text);
}

/* ------------------------------------------------------------------ hooks from game logic */
static void hook_play_sound(void *ctx, struct World *w, struct Entity *except, double x, double y, double z, const char *sound, int category, float vol, float pitch) {
    Game *g = ctx;
    (void)except;
    /* WorldClient.playSound: the client's own world plays what it is asked to, at any distance. The range test of
     * PlayerList.sendToAllNearExcept belongs to the server, which applies it before SPacketSoundEffect leaves
     * (server_send.c); Entity.playSound on a client copy never gets here (entity_play_sound). A World the renderer is
     * not showing is not this client's. */
    if (g && w && g->world && w != g->world) return;
    sound_play_at(sound, category, (float)x, (float)y, (float)z, vol, pitch);
}

void sound_play_ui(const char *name, float pitch) { sound_play_at(name, SC_MASTER, 0, 0, 0, 0.25f, pitch); }


/* RenderGlobal.mapSoundPositions: the record each jukebox position is playing (the handle, 0 none), so that a
 * jukebox stops its own record and no other one's */
static struct { int x, y, z; uint32_t handle; } g_record_sounds[64];
static uint32_t *record_sound_at(int x, int y, int z) {
    int free_slot = -1;
    for (int i = 0; i < 64; i++) {
        if (g_record_sounds[i].handle && g_record_sounds[i].x == x && g_record_sounds[i].y == y && g_record_sounds[i].z == z)
            return &g_record_sounds[i].handle;
        if (free_slot < 0 && (!g_record_sounds[i].handle || !sound_is_playing(g_record_sounds[i].handle))) free_slot = i;
    }
    if (free_slot < 0) free_slot = 0;
    g_record_sounds[free_slot].x = x;
    g_record_sounds[free_slot].y = y;
    g_record_sounds[free_slot].z = z;
    g_record_sounds[free_slot].handle = 0;
    return &g_record_sounds[free_slot].handle;
}

static void hook_play_event(void *ctx, struct World *w, struct Entity *except, int type, int x, int y, int z, int data) {
    (void)except;
    /* RenderGlobal.playEvent on the client's own world: no range test here either - ServerWorldEventHandler's 64
     * blocks (and playBroadcastSound's everybody) are applied by the server before SPacketEffect is sent */
    Game *g = ctx;
    if (g && w && g->world && w != g->world) return;
    /* RenderGlobal.playEvent (subset with sounds + particles) */
    const char *snd = NULL;
    float vol = 1.0f, pitch = 1.0f;
    int cat = SC_BLOCKS;
    JRandom *r = &w->rand;
    switch (type) {
    case 1000: snd = "block.dispenser.dispense"; break;
    case 1001: snd = "block.dispenser.fail"; pitch = 1.2f; break;
    case 1002: snd = "block.dispenser.launch"; pitch = 1.2f; break;
    case 1003: snd = "entity.endereye.launch"; cat = SC_NEUTRAL; pitch = 1.2f; break;
    case 1004: snd = "entity.firework.shoot"; cat = SC_NEUTRAL; pitch = 1.2f; break;
    case 1005: snd = "block.iron_door.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1006: snd = "block.wooden_door.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1007: snd = "block.wooden_trapdoor.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1008: snd = "block.fence_gate.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1009: snd = "block.fire.extinguish"; vol = 0.5f; pitch = 2.6f + jr_float_diff(r) * 0.8f; break;
    case 1011: snd = "block.iron_door.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1012: snd = "block.wooden_door.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1013: snd = "block.wooden_trapdoor.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1014: snd = "block.fence_gate.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1010: {                                /* BlockJukebox: start or stop the record (RenderGlobal.playRecord) */
        /* mapSoundPositions: the record playing at this position stops, and only that one */
        uint32_t *slot = record_sound_at(x, y, z);
        if (*slot) { sound_stop_handle(*slot); *slot = 0; }
        int playing = 0;
        if (data > 0) {
            const Item *rec = item_by_id(data);
            if (rec && rec->kind == ITEM_OTHER && rec->name && !strncmp(rec->name, "record_", 7)) {
                char ev[64], key[96];
                snprintf(ev, sizeof ev, "record.%s", rec->name + 7);
                /* GuiIngame.setRecordPlayingMessage(ItemRecord.getRecordNameLocal()): "Now playing: C418 - cat" in
                 * the action bar, its colour cycling through the hues */
                snprintf(key, sizeof key, "item.record.%s.desc", rec->name + 7);
                char name[160];
                snprintf(name, sizeof name, "%s", i18n(key));
                if (g) hud_set_overlay_message(g, i18n_fmt("record.nowPlaying", name), 1);
                /* PositionedSoundRecord.getRecordSoundRecord: at the block's corner, volume 4, linear falloff */
                *slot = sound_play_ex(ev, SC_RECORDS, (float)x, (float)y, (float)z, 4.0f, 1.0f, 1);
                playing = 1;
            }
        }
        /* RenderGlobal.playRecord: nearby parrots start (or stop) dancing */
        parrot_set_partying_near(w, x, y, z, playing);
        return;
    }
    /* The mob-noise group of RenderGlobal.playEvent, all with pitch (nextFloat - nextFloat) * 0.2 + 1. Without
     * these the emitting code ran and the sound was silently dropped: a ghast charging and firing, an enderdragon
     * or wither shooting, a zombie breaking a door, a villager being infected or cured, a bat taking off. */
    case 1015: snd = "entity.ghast.warn"; cat = SC_HOSTILE; vol = 10.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1016: snd = "entity.ghast.shoot"; cat = SC_HOSTILE; vol = 10.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1017: snd = "entity.enderdragon.shoot"; cat = SC_HOSTILE; vol = 10.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1018: snd = "entity.blaze.shoot"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1019: snd = "entity.zombie.attack_door_wood"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1020: snd = "entity.zombie.attack_iron_door"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1021: snd = "entity.zombie.break_door_wood"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1022: snd = "entity.wither.break_block"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1024: snd = "entity.wither.shoot"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1025: snd = "entity.bat.takeoff"; cat = SC_NEUTRAL; vol = 0.05f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1026: snd = "entity.zombie.infect"; cat = SC_HOSTILE; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1027: snd = "entity.zombie_villager.converted"; cat = SC_NEUTRAL; vol = 2.0f; pitch = jr_float_diff(r) * 0.2f + 1.0f; break;
    case 1033: snd = "block.chorus_flower.grow"; break;
    case 1034: snd = "block.chorus_flower.death"; break;
    case 1035: snd = "block.brewing_stand.brew"; break;
    case 3000:
        particles_spawn(w, PT_EXPLOSION_HUGE, x + 0.5, y + 0.5, z + 0.5, 0, 0, 0, 0);
        snd = "block.end_gateway.spawn";
        vol = 10.0f;
        pitch = (1.0f + jr_float_diff(r) * 0.2f) * 0.7f;
        break;
    case 3001: snd = "entity.enderdragon.growl"; cat = SC_HOSTILE; vol = 64.0f; pitch = 0.8f + jr_next_float(r) * 0.3f; break;
    case 1029: snd = "block.anvil.destroy"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1030: snd = "block.anvil.use"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1031: snd = "block.anvil.land"; vol = 0.3f; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1036: snd = "block.iron_trapdoor.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1037: snd = "block.iron_trapdoor.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 2000: {   /* dispenser smoke */
        int dx = data % 3 - 1, dz = data / 3 % 3 - 1;
        double px = x + (double)dx * 0.6 + 0.5, py = y + 0.5, pz = z + (double)dz * 0.6 + 0.5;
        for (int i = 0; i < 10; i++) {
            double sp = jr_next_double(r) * 0.2 + 0.01;
            double px2 = px + (double)dx * 0.01 + (jr_next_double(r) - 0.5) * (double)dz * 0.5;
            double py2 = py + (jr_next_double(r) - 0.5) * 0.5;
            double pz2 = pz + (double)dz * 0.01 + (jr_next_double(r) - 0.5) * (double)dx * 0.5;
            double rv0 = jr_next_gaussian(r);
            double rv1 = jr_next_gaussian(r);
            double rv2 = jr_next_gaussian(r);
            particles_spawn(w, PT_SMOKE_NORMAL, px2, py2, pz2, (double)dx * sp + rv0 * 0.01,
                            -0.03 + rv1 * 0.01, (double)dz * sp + rv2 * 0.01, 0);
        }
        return;
    }
    case 2002: case 2007: {
        /* a splash potion (2007: an instant one) or a bottle o' enchanting breaking: eight splash-potion ITEM_CRACKs,
         * then a hundred SPELL (SPELL_INSTANT) particles in the potion's colour, each shaded by 0.75 to 1 and sped
         * up by its own distance, and the break sound - all from the client world's Random */
        double px = x, py = y, pz = z;
        for (int i = 0; i < 8; i++) {
            double rv0 = jr_next_gaussian(r);
            double rv1 = jr_next_double(r);
            double rv2 = jr_next_gaussian(r);
            particles_spawn(w, PT_ITEM_CRACK, px, py, pz, rv0 * 0.15, rv1 * 0.2, rv2 * 0.15, 438);
        }
        float cr = (float)(data >> 16 & 0xFF) / 255.0f, cg = (float)(data >> 8 & 0xFF) / 255.0f, cb = (float)(data & 0xFF) / 255.0f;
        int pt = type == 2007 ? PT_SPELL_INSTANT : PT_SPELL;
        for (int i = 0; i < 100; i++) {
            double d16 = jr_next_double(r) * 4.0;
            double d17 = jr_next_double(r) * M_PI * 2.0;
            double d18 = cos(d17) * d16, d19 = 0.01 + jr_next_double(r) * 0.5, d20 = sin(d17) * d16;
            /* spawnParticle0's culling comes first; the shade is drawn only for a particle that was made */
            if (!particles_spawn_adjusted(w, pt, px + d18 * 0.1, py + 0.3, pz + d20 * 0.1, d18, d19, d20, 0, (float)d16)) continue;
            float f4 = 0.75f + jr_next_float(r) * 0.25f;
            particles_tint_last(cr * f4, cg * f4, cb * f4);
        }
        snd = "entity.splash_potion.break";
        cat = SC_NEUTRAL;
        pitch = jr_next_float(r) * 0.1f + 0.9f;
        break;
    }
    case 2003: {
        /* an eye of ender shattering: eight eye ITEM_CRACKs, and two rings of portal particles drawn in from 5 blocks */
        double px = x + 0.5, py = y, pz = z + 0.5;
        for (int i = 0; i < 8; i++) {
            double rv0 = jr_next_gaussian(r);
            double rv1 = jr_next_double(r);
            double rv2 = jr_next_gaussian(r);
            particles_spawn(w, PT_ITEM_CRACK, px, py, pz, rv0 * 0.15, rv1 * 0.2, rv2 * 0.15, 381);
        }
        for (double a = 0.0; a < M_PI * 2.0; a += 0.15707963267948966) {
            particles_spawn(w, PT_PORTAL, px + cos(a) * 5.0, py - 0.4, pz + sin(a) * 5.0, cos(a) * -5.0, 0.0, sin(a) * -5.0, 0);
            particles_spawn(w, PT_PORTAL, px + cos(a) * 5.0, py - 0.4, pz + sin(a) * 5.0, cos(a) * -7.0, 0.0, sin(a) * -7.0, 0);
        }
        return;
    }
    case 2004:   /* MobSpawnerBaseLogic's spawn: twenty smoke and flame pairs about the block, World.spawnParticle */
        for (int i = 0; i < 20; i++) {
            double px = x + 0.5 + ((double)jr_next_float(r) - 0.5) * 2.0;
            double py = y + 0.5 + ((double)jr_next_float(r) - 0.5) * 2.0;
            double pz = z + 0.5 + ((double)jr_next_float(r) - 0.5) * 2.0;
            world_spawn_particle(w, PT_SMOKE_NORMAL, px, py, pz, 0.0, 0.0, 0.0, 0);
            world_spawn_particle(w, PT_FLAME, px, py, pz, 0.0, 0.0, 0.0, 0);
        }
        return;
    case 2006:   /* a dragon fireball bursting: 200 DRAGON_BREATH particles, each sped up by its distance, and the sound */
        for (int i = 0; i < 200; i++) {
            float f = jr_next_float(r) * 4.0f;
            float f5 = jr_next_float(r) * 6.2831855f;
            double d = (double)(mh_cos(f5) * f), d23 = 0.01 + jr_next_double(r) * 0.5, d24 = (double)(mh_sin(f5) * f);
            particles_spawn_adjusted(w, PT_DRAGON_BREATH, x + d * 0.1, y + 0.3, z + d24 * 0.1, d, d23, d24, 0, f);
        }
        snd = "entity.enderdragon_fireball.explode";
        cat = SC_HOSTILE;
        pitch = jr_next_float(r) * 0.1f + 0.9f;
        break;
    case 2005: {   /* ItemDye.spawnBonemealParticles */
        int n = data == 0 ? 15 : data;
        BState gs = world_get_state(w, x, y, z);
        if (bs_block(gs)->material == &MAT_AIR) return;
        AABB bb = bs_block(gs)->cls->bounding_box(bs_block(gs), gs, w, x, y, z);
        for (int i = 0; i < n; i++) {
            double vx = jr_next_gaussian(r) * 0.02, vy = jr_next_gaussian(r) * 0.02, vz = jr_next_gaussian(r) * 0.02;
            float rv0 = jr_next_float(r);
            float rv1 = jr_next_float(r);
            float rv2 = jr_next_float(r);
            particles_spawn(w, PT_VILLAGER_HAPPY, (double)x + rv0, (double)y + (double)rv1 * bb.maxY,
                            (double)z + rv2, vx, vy, vz, 0);
        }
        return;
    }
    case 2001: {
        int id = data & 4095, meta = data >> 12 & 15;
        BState s = block_state_from_legacy(id, meta);
        const Block *b = bs_block(s);
        if (b->material != &MAT_AIR) {
            const char *sound_type_break(SoundTypeId t);
            float sound_type_volume(SoundTypeId t), sound_type_pitch(SoundTypeId t);
            sound_play_at(sound_type_break(b->sound), SC_BLOCKS, x + 0.5f, y + 0.5f, z + 0.5f,
                          (sound_type_volume(b->sound) + 1.0f) / 2.0f, sound_type_pitch(b->sound) * 0.8f);
            particles_add_block_destroy(w, x, y, z, s);
        }
        return;
    }
    default: break;
    }
    if (snd) sound_play_at(snd, cat, x + 0.5f, y + 0.5f, z + 0.5f, vol, pitch);
}

static void hook_particle(void *ctx, struct World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    Game *g = ctx;
    /* the same guard hook_play_sound and hook_play_event carry: a World the renderer is not showing (a split
     * single player's WorldServer) has no particles to draw - ServerWorldEventHandler.spawnParticle is empty, and
     * what the player sees comes from this client's own world or WorldServer.spawnParticle's SPacketParticles */
    if (g && g->world && w && w != g->world) return;
    particles_spawn(w, type, x, y, z, vx, vy, vz, param);
}

static void hook_open_container(void *ctx, Player *p, int x, int y, int z, int kind) {
    Game *g = ctx;
    if (p != g->player) return;
    /* in multiplayer the server decides which window opens (SPacketOpenWindow), so screen_container returns NULL */
    Screen *sc = screen_container(kind, x, y, z);
    if (sc) game_display_screen(g, sc);
}

static void hook_open_sign(void *ctx, Player *p, int x, int y, int z) {
    Game *g = ctx;
    if (p != g->player) return;
    game_display_screen(g, screen_sign_editor(x, y, z));
}

static void hook_status(void *ctx, Player *p, const StatusMessage *m, int action_bar) {
    Game *g = ctx;
    /* EntityPlayerMP.sendStatusMessage goes to that player's connection; only the local EntityPlayerSP's lands in
     * this chat. A player the integrated server serves has its own route (server_window.c's status hook, in
     * front of this one) - and once the server has a thread, this chat buffer is not the server's to write. */
    if (p && g->player && p != g->player) return;
    /* the same component the server would send, formatted as an SPacketChat's is (getFormattedText) */
    char *json = status_message_json(m);
    char *text = json ? net_text_format_json(json) : NULL;
    free(json);
    if (!text) return;
    if (action_bar) {
        snprintf(g->title_overlay, sizeof g->title_overlay, "%s", text);
        g->title_overlay_time = 60;
    } else {
        game_chat(g, "%s", text);
    }
    free(text);
}


/* Entity.changeDimension on the client.  A WorldClient never changes dimension by itself: the integrated server
 * does it and says so with SPacketRespawn, and the client-side prediction that walks into an End portal's
 * collision box is dropped here.  glue.c reaches the server's own path (server_queue_dimension_change) first. */
static void hook_dimension(void *ctx, Entity *e, int dim) {
    (void)ctx; (void)e; (void)dim;
}

/* the renderer's block / light listeners live with the client's world, which net_client.c creates through
 * gui_multiplayer.c's hook_world_created - single player included, because its world is a WorldClient too. */

/* ------------------------------------------------------------------ world sessions */
static RenderSettings render_settings(void) {
    RenderSettings rs;
    rs.render_distance = g_options.render_distance;
    rs.smooth_lighting = g_options.ao;
    rs.fancy_graphics = g_options.fancy_graphics;
    rs.mipmap_levels = g_options.mipmap_levels;
    rs.biome_blend = 1;
    return rs;
}


/* MinecraftServer.convertMapIfNeeded (IntegratedServer.loadAllWorlds): the server's IProgressUpdate only logs
 * "Converting... N%" at most once a second; Minecraft.launchIntegratedServer meanwhile redraws its
 * LoadingScreenRenderer every 200 ms with "Loading world" and the server's user message menu.convertingLevel
 * ("Converting world"), without a progress bar. The conversion runs synchronously here, so its progress callback
 * presents those frames and drains the window's events (resize / close / focus are applied, input is dropped).
 * SC_CONVERT_SHOT=<file.png> (developer aid) saves the first converting frame. */
typedef struct { Game *g; double log_time, draw_time; int shot_done; } ConvertProgress;
static void handle_event(Game *g, const Event *ev);
static void take_screenshot_to(Game *g, const char *path);

static void convert_draw(ConvertProgress *cp) {
    gui_draw_loading_screen(cp->g, i18n("menu.loadingLevel"), i18n("menu.convertingLevel"), -1);
    const char *shot = getenv("SC_CONVERT_SHOT");
    if (shot && shot[0] && !cp->shot_done) { take_screenshot_to(cp->g, shot); cp->shot_done = 1; }
    plat_swap_buffers();
    cp->draw_time = plat_time();
}

static void convert_progress(void *ctx, int percent) {
    ConvertProgress *cp = ctx;
    double now = plat_time();
    if (now - cp->log_time >= 1.0) { cp->log_time = now; log_info("Converting... %d%%", percent); }
    Event ev;
    while (plat_poll_event(&ev))
        if (ev.type == EV_RESIZE || ev.type == EV_CLOSE || ev.type == EV_FOCUS) handle_event(cp->g, &ev);
    if (now - cp->draw_time >= 0.2) convert_draw(cp);
}

static void convert_map_if_needed(Game *g, const char *dir) {
    if (!anvil_is_old_map_format(dir)) return;
    log_info("Converting map!");
    ConvertProgress cp = {g, plat_time(), 0.0, 0};
    convert_draw(&cp);
    anvil_convert_map_format(dir, convert_progress, &cp);
}

/* ------------------------------------------------------------------ single player (server.h)
 * Minecraft.launchIntegratedServer as vanilla writes it, and the only shape there is: the integrated server opens
 * the world and owns it, the client is handed a WorldClient over a loopback connection, and the two share nothing
 * by reference.  g->world is always a WorldClient in single player, exactly as it is in multiplayer. */
static int g_server_thread = -1;

/* the server's tick loop on a thread of its own */
void game_set_server_thread(int on) { g_server_thread = on ? 1 : 0; }

/* On by default, as vanilla's is: MinecraftServer.run has a thread of its own and the frame loop waits for no
 * world tick.  --no-server-thread (SC_SERVER_THREAD=0) puts it back on the frame loop, which is what a debugger
 * or a deterministic replay wants. A world with Lua mods keeps the thread too (mods.h, THREADING). */
int game_server_thread_enabled(void) {
    if (g_server_thread < 0) {
        const char *e = getenv("SC_SERVER_THREAD");
        g_server_thread = e && e[0] ? (e[0] != '0') : 1;
    }
    return g_server_thread;
}

/* Minecraft.launchIntegratedServer: while the server starts, the LoadingScreenRenderer shows "Loading world" over
 * the dirt and, under it, the server's user message (menu.loadingLevel, then menu.generatingTerrain "Building
 * terrain"), redrawn as it changes. Vanilla polls it from the client thread every 200 ms; the server starts on this
 * thread here, so it tells (server.h, g_server_user_message_hook: as it changes, and every 200 ms through the spawn
 * area's 625 chunks) and the frame is presented at once, the window's events handled as Display.update handles
 * them (a close is kept for after the start, as the game loop sees it then). Only in the game itself
 * (g_window_up), not in a test that opens a world without a window. */
static int g_window_up;
static int g_no_show;      /* --no-show: nobody sees the window, so nobody can be asked anything on it */
/* the window was closed while the client waited for the integrated server (start_split_session): the game ends, as
 * it does when the window is closed on the loading screen */
static int g_closed_at_login;

/* a LoadingScreenRenderer frame drawn outside the frame loop goes on screen now; SC_SPLASH_SHOTS (gui_splash.c's
 * developer aid) saves it as well, since no script frame runs meanwhile */
static void present_loading_frame(Game *g) {
    const char *shots = getenv("SC_SPLASH_SHOTS");
    if (shots && shots[0]) {
        static int n;
        char path[1200];
        snprintf(path, sizeof path, "%s/world-%04d.png", shots, n++);
        take_screenshot_to(g, path);
    }
    plat_swap_buffers();
}

/* r4: a frame drawn outside the frame loop by a mod (Minecraft.updateDisplay: its LoadingScreenRenderer's) goes on
 * screen now - in the game itself, on the client's thread; 0 when there is no window to put it on */
int game_present_frame(void) {
    Game *g = &g_game;
    if (!g_window_up || !thread_is_client() || g->display_width <= 0) return 0;
    present_loading_frame(g);
    return 1;
}

static void server_loading_frame(const char *key) {
    Game *g = &g_game;
    if (!g_window_up || !thread_is_client() || g->display_width <= 0) return;
    Event ev;
    while (plat_poll_event(&ev)) {
        if (ev.type == EV_CLOSE) g_closed_at_login = 1;
        if (ev.type == EV_RESIZE || ev.type == EV_FOCUS) handle_event(g, &ev);
    }
    gui_draw_loading_screen(g, i18n("menu.loadingLevel"), key && key[0] ? i18n(key) : "", -1);
    present_loading_frame(g);
}

/* Minecraft.loadWorld(null): LoadingScreenRenderer.resetProgressAndMessage("") + displayLoadingString("") - an empty
 * dirt screen - presented before the world is saved and unloaded (GuiIngameMenu's "Save and Quit to Title") */
void game_draw_leaving_frame(Game *g) {
    if (!g_window_up || !thread_is_client() || g->display_width <= 0) return;
    gui_draw_loading_screen(g, "", "", -1);
    present_loading_frame(g);
}

/* shared by game_load_world and game_create_world_with: start the server on `dir` (creating the world from `ws`
 * when there is nothing there yet) and log the client in over the pipe. 1 ok. */
static int start_split_session(Game *g, const char *folder, const char *dir, const char *name, const WorldSettings *ws) {
    if (g->world) {
        if (g->world->is_remote) net_disconnect(g, NULL);
        else game_leave_world(g);
    }
    if (server_is_running()) server_stop();
    char err[256] = "";
    server_set_demo(game_is_demo());   /* [gui] IntegratedServer.setDemo(Minecraft.isDemo) */
    /* the server starts on this thread, so its loading screen is drawn from inside it (server_loading_frame) */
    g_closed_at_login = 0;
    g_server_user_message_hook = server_loading_frame;
    int started = server_start_split(g, dir, name, ws, err, sizeof err);
    g_server_user_message_hook = NULL;
    if (started != 0) {
        log_warn("split: could not start the integrated server: %s", err);
        return 0;
    }
    snprintf(g->world_folder, sizeof g->world_folder, "%s", folder);
    if (!net_connect_local(g)) {
        server_stop();
        return 0;
    }
    /* the host's connection is in the list, so from here on only the server thread touches it (server.h) */
    if (game_server_thread_enabled()) server_thread_start();
    /* Minecraft.launchIntegratedServer holds its loading screen until the client has joined, and every caller of
     * game_load_world expects a world to be there when it returns (--exec and --look run straight after it). The
     * join is one round trip over the pipe, usually a handful of milliseconds - but the server's side of it runs
     * the mods' login handlers, and those may take their time: Advent of Ascension fetches its halo list from the
     * web there, with no read timeout, and a slow machine generates the chunks around a new world's spawn. A
     * local connection has no read timeout in vanilla (NetworkManager.provideLocalClient adds none), so the client
     * waits for as long as the server is running, as vanilla's does, over GuiScreenWorking's blank dirt; closing
     * the window gives up. */
    double start = plat_time(), drawn = start;
    int said = 0;
    while (net_active() && server_is_running() && !g_closed_at_login) {
        if (!server_has_thread()) server_tick_pre(g);
        net_poll(g);
        if (g->world && g->player) {
            if (said) log_info("split: logged in after %.1f s", plat_time() - start);
            return 1;
        }
        double now = plat_time();
        if (!said && now - start >= 10.0) {
            log_warn("split: the integrated server has not answered the login in %.0f s - still waiting (a mod's "
                     "login handler, or the spawn area being generated)", now - start);
            said = 1;
        }
        if (g_window_up && now - drawn >= 0.2) {
            Event ev;
            while (plat_poll_event(&ev)) {
                if (ev.type == EV_CLOSE) g_closed_at_login = 1;
                if (ev.type == EV_RESIZE || ev.type == EV_CLOSE || ev.type == EV_FOCUS) handle_event(g, &ev);
            }
            game_draw_leaving_frame(g);
            drawn = now;
        }
        plat_sleep_ms(5);
    }
    log_warn("split: the integrated server did not answer the login (%s)", g_closed_at_login ? "the window was closed"
             : !server_is_running() ? "it stopped" : "the connection closed");
    if (net_active()) net_disconnect(g, NULL);
    server_stop();
    return 0;
}

/* GameData.injectSnapshot, FML's StartupQuery: a world whose saved registries (level.dat FML/Registries) name what
 * is not registered now - a mod removed, or one that failed to register them - is not opened without asking.
 * [fgmisc] First a registry nobody has now ("missing/unknown registrie(s)": Yes opens it and the registry is not saved
 * again); then the mods are asked about each missing block and item (RegistryEvent.MissingMappings, the Forge
 * layer's g_mods_missing_hook: a remap, or ignore / warn / fail, none of which FML asks about), and what nobody
 * answered is asked about ("missing registry entries": every such block is air from then on in every chunk that is
 * saved, world.c block_ids_build) - Yes backs the world up into saves/<folder>-<date>-<time>.zip (ZipperUtil.
 * backupWorld) and opens it; No does not open it. The answers apply to the world as it opens (world_missing_apply). */
static char g_missing_confirmed[256];      /* the world the player said yes to the entries for, for the load after */
static char g_registries_confirmed[256];   /* ... and to the unknown registries */
static WorldMissing g_missing;             /* the world's missing mappings, with the mods' answers once asked */
static char g_missing_for[256];            /* the folder g_missing was read for */
static int g_missing_asked;                /* the mods have answered (MissingMappings was posted) */

static void missing_reset(void) {
    world_missing_free(&g_missing);
    g_missing_for[0] = g_missing_confirmed[0] = g_registries_confirmed[0] = 0;
    g_missing_asked = 0;
}

static void missing_registries_answer(Game *g, int yes, int id, const char *folder) {
    (void)id;
    if (!yes) {   /* StartupQuery.abort */
        log_info("%s: not opened (its missing registries were not accepted)", folder);
        missing_reset();
        game_display_screen(g, screen_world_select());
        return;
    }
    snprintf(g_registries_confirmed, sizeof g_registries_confirmed, "%s", folder);
    game_display_screen(g, screen_loading(i18n("menu.loadingLevel")));
    if (!game_load_world(g, folder)) game_display_screen(g, screen_world_select());
}

static void missing_entries_answer(Game *g, int yes, int id, const char *folder) {
    (void)id;
    if (!yes) {   /* StartupQuery.abort */
        log_info("%s: not opened (its missing registry entries were not accepted)", folder);
        missing_reset();
        game_display_screen(g, screen_world_select());
        return;
    }
    char dir[1400], zip[1600];
    time_t now = time(NULL);
    struct tm *tm = util_localtime(&now, &(struct tm){0});
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    snprintf(zip, sizeof zip, "%s/saves/%s-%04d%02d%02d-%02d%02d%02d.zip", g->game_dir, folder, tm ? tm->tm_year + 1900 : 0,
             tm ? tm->tm_mon + 1 : 0, tm ? tm->tm_mday : 0, tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0, tm ? tm->tm_sec : 0);
    if (!zip_write_dir(dir, folder, zip)) {
        log_warn("World backup failed: %s", zip);
        game_display_screen(g, screen_error("The world backup couldn't be created.", zip));   /* StartupQuery.notify, abort */
        return;
    }
    log_info("World backup created at %s.", zip);
    snprintf(g_missing_confirmed, sizeof g_missing_confirmed, "%s", folder);
    game_display_screen(g, screen_loading(i18n("menu.loadingLevel")));
    if (!game_load_world(g, folder)) game_display_screen(g, screen_world_select());
}

int game_load_world(Game *g, const char *folder) {
    /* [gui] Minecraft.launchIntegratedServer: loadWorld(null) first (a world is still loaded behind the title screen
     * after a hardcore "Delete World"), which start_split_session does */
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    if (strcmp(g_missing_for, folder)) {   /* read once per opening: the questions below come back here */
        missing_reset();
        world_missing_read(dir, &g_missing);
        snprintf(g_missing_for, sizeof g_missing_for, "%s", folder);
    }
    if (g_missing.unknown_count > 0 && strcmp(g_registries_confirmed, folder)) {
        size_t cap = 512 + (size_t)g_missing.unknown_count * 100, at;
        char *text = xmalloc(cap);
        at = (size_t)snprintf(text, cap, "Forge Mod Loader detected missing/unknown registrie(s).\n\n"
                                          "There are %d missing registries in this save.\n"
                                          "If you continue the missing registries will get removed.\n"
                                          "This may cause issues, it is advised that you create a world backup before continuing.\n\n"
                                          "Missing Registries:\n", g_missing.unknown_count);
        for (int i = 0; i < g_missing.unknown_count && at < cap; i++) at += (size_t)snprintf(text + at, cap - at, "%s\n", g_missing.unknown[i]);
        log_warn("%s: %d registr(ies) the world has are not in the game; asking before it is opened, as FML does", folder,
                 g_missing.unknown_count);
        game_display_screen(g, screen_startup_query(missing_registries_answer, text, folder));
        free(text);
        return 1;   /* the answer decides what happens: no error screen of the caller's */
    }
    if (!g_missing_asked) {   /* GameData.injectSnapshot: RegistryEvent.MissingMappings, a registry at a time */
        g_missing_asked = 1;
        if (g_missing.count > 0 && g_mods_missing_hook) g_mods_missing_hook(&g_missing);
    }
    int n = world_missing_defaulted(&g_missing);
    if (n > 0 && strcmp(g_missing_confirmed, folder)) {
        size_t cap = 512 + (size_t)g_missing.count * 180, at;
        char *text = xmalloc(cap);
        at = (size_t)snprintf(text, cap, "Forge Mod Loader detected missing registry entries.\n\nThere are %d missing entries in this save.\n"
                                          "If you continue the missing entries will get removed.\n"
                                          "A world backup will be automatically created in your saves directory.\n\n", n);
        /* r4: every registry with entries nobody answered, in the order FML walks them (world_missing_read keeps it) */
        for (int r = 0; r < g_missing.count; r++) {
            const char *reg = g_missing.e[r].registry;
            int seen = 0, head = 0;
            for (int k = 0; k < r && !seen; k++) seen = !strcmp(g_missing.e[k].registry, reg);
            if (seen) continue;
            for (int i = r; i < g_missing.count && at < cap; i++) {
                const WorldMissingEntry *e = &g_missing.e[i];
                if (e->action != MISSING_DEFAULT || strcmp(e->registry, reg)) continue;
                if (!head++) at += (size_t)snprintf(text + at, cap - at, "Missing %s:\n", reg);
                if (at < cap) at += (size_t)snprintf(text + at, cap - at, "    %s\n", e->name);
            }
        }
        log_warn("%s: %d registry entr(ies) the world has are not registered now; asking before it is opened, as FML does",
                 folder, n);
        game_display_screen(g, screen_startup_query(missing_entries_answer, text, folder));
        free(text);
        return 1;   /* the answer decides what happens: no error screen of the caller's */
    }
    world_missing_apply(dir, &g_missing);   /* the remaps and the registries let go, for the world that opens now */
    missing_reset();
    convert_map_if_needed(g, dir);
    return start_split_session(g, folder, dir, NULL, NULL);
}

int game_create_world_with(Game *g, const char *folder, const char *name, const WorldSettings *ws) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves", g->game_dir);
    dir_create(dir);
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    return start_split_session(g, folder, dir, name, ws);
}

/* GuiMainMenu's "Play Demo World": Minecraft.launchIntegratedServer("Demo_World", "Demo_World",
 * WorldServerDemo.DEMO_WORLD_SETTINGS) - the saved demo world when its level.dat reads, else a new one with those
 * settings (the seed "North Carolina".hashCode(), survival, structures, the bonus chest) */
int game_launch_demo(Game *g) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/Demo_World", g->game_dir);
    WorldInfo info;
    memset(&info, 0, sizeof info);
    if (world_load_info(dir, &info)) {
        nbt_free(info.raw);
        return game_load_world(g, "Demo_World");
    }
    WorldSettings ws = {(int64_t)java_string_hash("North Carolina"), 0, 0, 0, 1, 1, "default", ""};
    return game_create_world_with(g, "Demo_World", "Demo_World", &ws);
}

int game_create_world(Game *g, const char *folder, const char *name, int64_t seed, int game_type, const char *generator) {
    WorldSettings ws = {seed, game_type, 0, game_type == 1, 1, 0, generator, ""};
    return game_create_world_with(g, folder, name, &ws);
}

static void world_client_reset(void);

/* Minecraft.loadWorld(null): the world belongs to the integrated server (single player and multiplayer alike), so
 * leaving it is a disconnect followed by MinecraftServer.stopServer - which is what saves it
 * (server_stop -> sv_uninstall_world -> world_save_all). */
void game_leave_world(Game *g) {
    if (!g->world) return;
    if (net_active()) net_disconnect(g, NULL);
    if (server_is_running()) server_stop();
    sb_close();                 /* the client's scoreboard mirror */
    world_client_reset();
    game_display_screen(g, screen_main_menu());
}

/* ------------------------------------------------------------------ commands */
/* --script and --exec are developer tools: they run with operator permission even in a world without cheats */
static void run_command_as_operator(Game *g, const char *line) {
    if (!g->world) return;
    if (server_is_running() && server_is_split()) {
        server_exec_as_owner(line);     /* the integrated server decides the permission (server_players.c) */
        return;
    }
    game_run_command(g, line);          /* another server's: its own permission rules */
}

/* Every command goes to the server, single player's included (it runs over the loopback to the integrated one),
 * whose CommandHandler.executeCommand applies the vanilla permission rules (server_play.c, commands.c). */
void game_run_command(Game *g, const char *line) {
    if (!g->player) return;
    /* The server tells a command from a chat message by the leading '/', so it has to survive the trip. Callers
     * are allowed to leave it off (the --exec and script "cmd" documentation says so, and the chat screen strips
     * nothing), and once single player runs through the server every one of those became a chat message saying
     * "gamemode 3" instead of the command. */
    if (line[0] == '/') net_send_chat(line);
    else {
        char slashed[512];
        snprintf(slashed, sizeof slashed, "/%s", line);
        net_send_chat(slashed);
    }
}

/* ------------------------------------------------------------------ clicking (Minecraft.clickMouse etc.) */
/* PlayerControllerMP.getBlockReachDistance, Forge's [fgmisc]: the player's REACH_DISTANCE attribute (5 unless a mod's
 * modifier changes it) in creative, half a block less otherwise - vanilla's 5.0F and 4.5F for the attribute's 5 */
static float reach(Player *p) {
    float a = (float)player_reach_distance(&p->e);
    return p->is_creative ? a : a - 0.5F;
}

/* EntityRenderer.getMouseOver, over the reach above: the block the view entity looks at within it, then the entities
 * nearer than that block - within 6 blocks in creative (playerController.extendedReach), and, for a reach over 3, one
 * further than 3 blocks makes it a MISS where the entity was hit */
static void update_mouse_over(Game *g, float partial) {
    Player *p = g->player;
    Entity *view = rw_view_entity(p);   /* rendering (rnd): EntityRenderer.getMouseOver casts from the view entity */
    Vec3d eye = entity_eye_pos(view, partial);
    Vec3d look = entity_look(view, partial);
    double d = reach(p);
    Vec3d end = v3d_add(eye, v3d_scale(look, d));
    g->hit = world_ray_trace(g->world, eye, end, 0, 0, 1);   /* entity.rayTrace(d, partialTicks) */
    /* rayTraceBlocks(..., returnLastUncollidableBlock) answers null only for a ray ending in the block it starts in */
    int none = g->hit.type == HIT_MISS && floor_i(eye.x) == floor_i(end.x) && floor_i(eye.y) == floor_i(end.y) &&
               floor_i(eye.z) == floor_i(end.z);
    int far_check = 0;
    double d2 = d;
    if (p->is_creative) d = d2 = 6.0;
    else if (d2 > 3.0) far_check = 1;
    if (!none) {
        double dx = g->hit.hit.x - eye.x, dy = g->hit.hit.y - eye.y, dz = g->hit.hit.z - eye.z;
        d2 = sqrt(dx * dx + dy * dy + dz * dz);
    }
    Vec3d look1 = entity_look(view, 1.0f);   /* entity.getLook(1.0F) */
    Vec3d hit_pos;
    double d3 = 0.0;
    Entity *target = world_ray_trace_entities(g->world, view, eye, v3d_add(eye, v3d_scale(look1, d)), d2, &hit_pos, &d3);
    if (target && far_check) {
        double dx = hit_pos.x - eye.x, dy = hit_pos.y - eye.y, dz = hit_pos.z - eye.z;
        if (sqrt(dx * dx + dy * dy + dz * dz) > 3.0) {   /* new RayTraceResult(MISS, vec3d4, null, ...) */
            target = NULL;
            memset(&g->hit, 0, sizeof g->hit);
            none = 0;
        }
    }
    if (target && (d3 < d2 || none)) {
        memset(&g->hit, 0, sizeof g->hit);
        g->hit.type = HIT_ENTITY;
        g->hit.entity = target;
        g->hit.hit = hit_pos;
    }
    if (g->hit.type == HIT_MISS) memset(&g->hit, 0, sizeof g->hit);
}

static void click_mouse(Game *g) {
    Player *p = g->player;
    if (g->left_click_counter > 0) return;
    if (player_is_rowing_boat(p)) return;   /* Minecraft.clickMouse: no attack, dig or swing while rowing */
    if (g->hit.type == HIT_ENTITY && g->hit.entity) {
        /* PlayerControllerMP.attackEntity: CPacketUseEntity ATTACK, then the local attack */
        if (net_active()) net_send_use_entity(g->hit.entity->id, 1, 0, 0, 0, 0);
        if (p->game_type != 3) player_attack_entity(p, g->hit.entity);
        else rw_spectate_click(p, g->hit.entity);   /* rendering (rnd): EntityPlayerMP.setSpectatingEntity */
    } else if (g->hit.type == HIT_BLOCK) {
        if (blk_material(world_get_state(g->world, g->hit.x, g->hit.y, g->hit.z)) != &MAT_AIR) {
            player_click_block(p, g->hit.x, g->hit.y, g->hit.z, g->hit.face);
        }
    } else {
        if (!p->is_creative) g->left_click_counter = 10;
        player_reset_attack_cooldown(p);
        mods_event_click_empty(&p->e, 0, 0);   /* ForgeHooks.onEmptyLeftClick: PlayerInteractEvent.LeftClickEmpty */
    }
    player_swing_arm(p);
}

static void right_click_mouse(Game *g) {
    Player *p = g->player;
    if (p->is_hitting) return;
    g->right_click_delay_timer = 4;
    if (player_is_rowing_boat(p)) return;   /* EntityPlayerSP.isRowingBoat: the flag the last updateRidden set */
    for (int hand = 0; hand < 2; hand++) {
        ItemStack *st = hand ? &p->offhand : player_held(p);
        if (g->hit.type == HIT_ENTITY && g->hit.entity) {
            Entity *t = g->hit.entity;
            /* PlayerControllerMP.interactWithEntity(player, entity, ray, hand): CPacketUseEntity INTERACT_AT with the
             * hit position relative to the entity, then Entity.applyPlayerInteraction; only EntityArmorStand
             * overrides it, and on the client it answers SUCCESS unless it is a marker or a name tag is held (the
             * swap itself is the server's, from the packet). A spectator gets PASS without asking the entity. */
            Vec3d rel = {g->hit.hit.x - t->posX, g->hit.hit.y - t->posY, g->hit.hit.z - t->posZ};
            if (net_active()) net_send_use_entity(t->id, 2, hand, (float)rel.x, (float)rel.y, (float)rel.z);
            if (p->game_type != 3 && player_apply_entity_interaction(p, t, rel, hand)) return;
            if (net_active()) net_send_use_entity(t->id, 0, hand, 0, 0, 0);   /* interactWithEntity(player, entity, hand) */
            if (player_interact_entity(p, t, hand)) return;   /* EntityPlayer.interactOn: no swing */
        }
        if (g->hit.type == HIT_BLOCK && blk_material(world_get_state(g->world, g->hit.x, g->hit.y, g->hit.z)) != &MAT_AIR) {
            int before = st->count;
            int r = player_use_item_on_block(p, g->hit.x, g->hit.y, g->hit.z, g->hit.face, g->hit.hit, hand);
            if (r) {
                player_swing_hand(p, hand);
                if (!stack_empty(st) && (st->count != before || p->is_creative)) item_renderer_reset_equipped(hand);
                return;
            }
        }
        /* ForgeHooks.onEmptyClick: RightClickEmpty for an empty hand pointing at nothing */
        if (stack_empty(st) && g->hit.type != HIT_ENTITY && g->hit.type != HIT_BLOCK) mods_event_click_empty(&p->e, 1, hand);
        if (stack_empty(st)) continue;
        if (player_use_item(p, hand)) { item_renderer_reset_equipped(hand); return; }
    }
}

static void middle_click_mouse(Game *g) {
    if (g->hit.type == HIT_BLOCK) player_pick_block(g->player, g->hit.x, g->hit.y, g->hit.z);
    else if (g->hit.type == HIT_ENTITY && g->hit.entity) player_pick_entity(g->player, g->hit.entity);
}

static void send_click_block(Game *g, int left) {
    Player *p = g->player;
    if (!left) g->left_click_counter = 0;
    if (g->left_click_counter > 0) return;
    if (left && g->hit.type == HIT_BLOCK) {
        int x = g->hit.x, y = g->hit.y, z = g->hit.z;
        if (blk_material(world_get_state(g->world, x, y, z)) != &MAT_AIR && player_damage_block(p, x, y, z, g->hit.face)) {
            particles_add_block_hit(g->world, x, y, z, g->hit.face);
            player_swing_arm(p);
        }
    } else {
        player_reset_digging(p);
    }
}

/* ------------------------------------------------------------------ input */
/* [gui] Minecraft.dispatchKeypresses (in game before the key is handled, in a GUI after GuiScreen.keyTyped; never for
 * repeats): the fullscreen and screenshot keys, and ctrl+B cycling the narrator */
static void dispatch_keypresses(Game *g, int key) {
    if (key == 0) return;
    if (key == g_options.keys[KB_FULLSCREEN].code) {
        g_options.fullscreen = !g_options.fullscreen;
        plat_set_fullscreen(g_options.fullscreen);
    } else if (key == g_options.keys[KB_SCREENSHOT].code) {
        game_screenshot(g);
    } else if (key == KEY_B && (plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL))) {
        /* setOptionValue(NARRATOR, 1): without a text-to-speech engine the mode stays off and the toast says so */
        g_options.narrator = narrator_active() ? (g_options.narrator + 1) % 4 : 0;
        narrator_announce_mode(g_options.narrator);
        gui_save_options(g);
        if (g->screen && g->screen->cls->init && !strcmp(g->screen->cls->name, "ScreenChatOptions"))
            g->screen->cls->init(g->screen, g);   /* ScreenChatOptions.updateNarratorButton */
    }
}

static int script_f3_held;   /* rendering (rnd): the script op "f3 <key>" presses a key with F3 held */
static int action_key_f3;    /* Minecraft.actionKeyF3: F3 was used as a modifier, so its release must not toggle */

static unsigned char script_keys_held[256];   /* the script ops key / keyup, so modifier checks see them held */
static double debug_crash_key_press_time = -1.0;   /* Minecraft.debugCrashKeyPressTime (seconds, -1 = none) */

/* game.h: a key a --script "key" op holds (the container screens' shift-click reads it with the real keyboard) */
int game_script_key_held(int key) { return key > 0 && key < 256 && script_keys_held[key]; }

/* Minecraft.memoryReserve: 10 MB held back so that running out of memory can still be answered. The first
 * allocation the client thread cannot make gives it back and is retried (util.c), and the next frame does what
 * Minecraft.run's OutOfMemoryError catch does: freeMemory (the world is left) and GuiMemoryErrorScreen. */
static void *g_memory_reserve;
static int g_out_of_memory;

static int game_oom_hook(void) {
    if (!thread_is_client() || !g_memory_reserve) return 0;
    free(g_memory_reserve);   /* freeMemory: memoryReserve = new byte[0] */
    g_memory_reserve = NULL;
    g_out_of_memory = 1;
    return 1;
}

/* Minecraft.isDemo: GameConfiguration.GameInfo.isDemo, the launcher's --demo */
static int g_demo;
int game_is_demo(void) { return g_demo; }
void game_set_demo(int on) { g_demo = on != 0; }
static unsigned char script_buttons_held[8];   /* the script ops down / up, so a drag across slots sees the button held */
int game_script_button_held(int button) { return button >= 0 && button < 8 && script_buttons_held[button]; }

static int key_held(int key) {
    return plat_key_down(key) || (key > 0 && key < 256 && script_keys_held[key]) || (key == KEY_F3 && script_f3_held);
}
static int shift_key_down(void) { return key_held(KEY_LSHIFT) || key_held(KEY_RSHIFT); }   /* GuiScreen.isShiftKeyDown */
static int alt_key_down(void) { return key_held(KEY_LMENU) || key_held(KEY_RMENU); }       /* GuiScreen.isAltKeyDown */

/* Minecraft.debugFeedbackTranslated: bold yellow "[Debug]: " then the message */
static void debug_feedback_text(Game *g, const char *text) {
    game_chat(g, "\xc2\xa7" "e\xc2\xa7" "l%s\xc2\xa7" "r %s", i18n("debug.prefix"), text);
}
static void debug_feedback(Game *g, const char *key) { debug_feedback_text(g, i18n(key)); }

/* runTickKeyboard, at the top of every keyboard event: F3+C held for six seconds throws "Manually triggered debug
 * crash". The crash report goes where Minecraft.displayCrashReport writes it, then the game exits with -1. */
static void debug_crash_key_check(Game *g) {
    if (debug_crash_key_press_time > 0.0) {
        if (plat_time() - debug_crash_key_press_time >= 6.0) {
            char dir[1200], path[1300], stamp[32];
            time_t t = time(NULL);
            strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", util_localtime(&t, &(struct tm){0}));
            snprintf(dir, sizeof dir, "%s/crash-reports", g->game_dir);
            dir_create_all(dir);
            snprintf(path, sizeof path, "%s/crash-%s-client.txt", dir, stamp);
            char report[512];
            strftime(stamp, sizeof stamp, "%d/%m/%y %H:%M", util_localtime(&t, &(struct tm){0}));
            int n = snprintf(report, sizeof report,
                             "---- Minecraft Crash Report ----\n// Don't be sad, have a hug! <3\n\nTime: %s\n"
                             "Description: Manually triggered debug crash\n\njava.lang.Throwable\n", stamp);
            file_write(path, (const uint8_t *)report, (size_t)n);
            log_warn("#@!@# Game crashed! Crash report saved to: #@!@# %s", path);
            exit(-1);
        }
        if (!key_held(KEY_C) || !key_held(KEY_F3)) debug_crash_key_press_time = -1.0;
    } else if (key_held(KEY_C) && key_held(KEY_F3)) {
        action_key_f3 = 1;
        debug_crash_key_press_time = plat_time();
    }
}

/* Returns Minecraft.runTickKeyboard's bl2 (processKeyF3): the key was swallowed as an F3 combination, so its key
 * binding must NOT fire. Without that, F3+A also strafes left, F3+F swaps hands, F3+T opens chat, and so on.
 * 1.12.2 has A B D F G H N P Q T here; C is the crash key above, and there is no F3+I or F3+C copy yet. */
static int handle_key_in_game(Game *g, int key) {
    Player *p = g->player;
    if (key == KEY_ESCAPE) { display_in_game_menu(g); return 0; }
    if (key_held(KEY_F3)) {
        switch (key) {
        case KEY_D:   /* GuiNewChat.clearChatMessages(false): the lines only, the sent history stays */
            gui_chat_clear(g, 0);
            action_key_f3 = 1; return 1;
        case KEY_F: {   /* setOptionValue(RENDER_DISTANCE, shift ? -1 : 1), which also saves the options */
            int old = g_options.render_distance, rd = old + (shift_key_down() ? -1 : 1);
            g_options.render_distance = rd < 2 ? 2 : rd > g_view_max ? g_view_max : rd;   /* valueMax: 32 on a 64-bit JVM, or a mod's */
            if (g->world && g_options.render_distance != old) { RenderSettings rs = render_settings(); chunks_settings_changed(&rs); }
            gui_save_options(g);
            char num[16];
            snprintf(num, sizeof num, "%d", g_options.render_distance);
            debug_feedback_text(g, i18n_fmt("debug.cycle_renderdistance.message", num));
            action_key_f3 = 1; return 1;
        }
        case KEY_Q: {   /* the help list: the message through debugFeedbackTranslated, the lines as plain chat */
            static const char *const help[] = {
                "debug.reload_chunks.help", "debug.show_hitboxes.help", "debug.clear_chat.help",
                "debug.cycle_renderdistance.help", "debug.chunk_boundaries.help", "debug.advanced_tooltips.help",
                "debug.creative_spectator.help", "debug.pause_focus.help", "debug.help.help",
                "debug.reload_resourcepacks.help"};
            debug_feedback(g, "debug.help.message");
            for (size_t i = 0; i < sizeof help / sizeof *help; i++) game_chat(g, "%s", i18n(help[i]));
            action_key_f3 = 1; return 1;
        }
        case KEY_A:
            chunks_settings_changed(&(RenderSettings){g_options.render_distance, g_options.ao, g_options.fancy_graphics, g_options.mipmap_levels, 1});
            debug_feedback(g, "debug.reload_chunks.message");
            action_key_f3 = 1; return 1;
        case KEY_H:
            g_options.advanced_tooltips = !g_options.advanced_tooltips;
            debug_feedback(g, g_options.advanced_tooltips ? "debug.advanced_tooltips.on" : "debug.advanced_tooltips.off");
            gui_save_options(g);                     /* Minecraft.processKeyF3 H saves the options */
            action_key_f3 = 1; return 1;
        case KEY_N:
            /* processKeyF3 N: canUseCommand(2) or the error; then creative <-> spectator only, sent as the chat
             * command (so the server's permission rules and feedback apply), nothing in survival or adventure */
            if (!g->world || !g->world->info.allow_commands) debug_feedback(g, "debug.creative_spectator.error");
            else if (p->game_type == 1) game_run_command(g, "/gamemode spectator");
            else if (p->game_type == 3) game_run_command(g, "/gamemode creative");
            action_key_f3 = 1; return 1;
        /* rendering (rnd): Minecraft.processKeyF3 B (RenderManager.setDebugBoundingBox) and G (chunk borders) */
        case KEY_B:
            debug_feedback(g, rm_toggle_debug_bounding_box() ? "debug.show_hitboxes.on" : "debug.show_hitboxes.off");
            action_key_f3 = 1; return 1;
        case KEY_G:
            debug_feedback(g, rw_toggle_chunk_borders() ? "debug.chunk_boundaries.on" : "debug.chunk_boundaries.off");
            action_key_f3 = 1; return 1;
        case KEY_T:
            debug_feedback(g, "debug.reload_resourcepacks.message");
            game_refresh_resources(g);
            action_key_f3 = 1; return 1;
        case KEY_P:
            g_options.pause_on_lost_focus = !g_options.pause_on_lost_focus;
            debug_feedback(g, g_options.pause_on_lost_focus ? "debug.pause_focus.on" : "debug.pause_focus.off");
            gui_save_options(g);
            action_key_f3 = 1; return 1;
        default: break;
        }
    }
    if (key == KEY_F1) g_options.hide_gui = !g_options.hide_gui;
    /* processKeyBinds: keyBindSmoothCamera */
    if (g_options.keys[KB_SMOOTH_CAMERA].code && key == g_options.keys[KB_SMOOTH_CAMERA].code)
        g_options.smooth_camera = !g_options.smooth_camera;
    if (key == g_options.keys[KB_TOGGLE_PERSPECTIVE].code) {
        g_options.third_person_view = (g_options.third_person_view + 1) % 3;
        /* rendering (rnd): processKeyBinds reloads the view entity's shader in first person, drops it in third */
        if (g_options.third_person_view == 0) post_load_entity_shader(rw_view_entity(p));
        else if (g_options.third_person_view == 1) post_load_entity_shader(NULL);
    }
    for (int i = 0; i < 9; i++) {
        if (key != g_options.keys[KB_HOTBAR_1 + i].code) continue;
        int save = key_is_down(&g_options, KB_SAVE_TOOLBAR), load = key_is_down(&g_options, KB_LOAD_TOOLBAR);
        if (p->game_type == 3) gui_spectator_hotbar_selected(i);   /* GuiSpectator.onHotbarSelected */
        else if (p->game_type == 1 && !g->screen && (load || save)) gui_handle_hotbar_snapshot(g, i, load, save);
        else p->current_item = i;
    }
    return 0;
}

static void process_key_binds(Game *g) {
    Player *p = g->player;
    while (key_is_pressed(&g_options, KB_TOGGLE_PERSPECTIVE)) {}
    while (key_is_pressed(&g_options, KB_INVENTORY)) {
        /* PlayerControllerMP.isRidingHorse: EntityPlayerSP.sendHorseInventory instead of GuiInventory */
        if (p->e.riding && horse_open_inventory(p->e.riding, &p->e)) continue;
        tutorial_open_inventory();   /* [gui] Tutorial.openInventory */
        game_display_screen(g, screen_inventory());
    }
    while (key_is_pressed(&g_options, KB_ADVANCEMENTS)) game_display_screen(g, screen_advancements());
    while (key_is_pressed(&g_options, KB_SWAP_HANDS)) {
        if (p->game_type != 3) {
            if (net_active()) net_send_dig(DIG_SWAP_HANDS, 0, 0, 0, 0);
            ItemStack t = p->offhand; p->offhand = *player_held(p); *player_held(p) = t;
        }
    }
    while (key_is_pressed(&g_options, KB_DROP)) {
        if (p->game_type == 3) continue;
        /* EntityPlayerSP.dropItem: CPacketPlayerDigging DROP_ITEM / DROP_ALL_ITEMS, and the client's own stack shrinks
         * at once (the server drops the item) */
        int all = plat_key_down(KEY_LCONTROL);
        ItemStack *held = player_held(p);
        net_send_dig(all ? DIG_DROP_ALL : DIG_DROP_ITEM, 0, 0, 0, 0);
        if (!stack_empty(held)) { held->count -= all ? held->count : 1; if (held->count <= 0) { stack_free(held); memset(held, 0, sizeof *held); } }
    }
    if (g_options.chat_visibility != 2) {   /* [gui] Minecraft.processKeyBinds: not while the chat is Hidden */
        while (key_is_pressed(&g_options, KB_CHAT)) game_display_screen(g, screen_chat(""));
        if (!g->screen && key_is_pressed(&g_options, KB_COMMAND)) game_display_screen(g, screen_chat("/"));
    }
    if (g->screen) return;
    int using_item = player_is_hand_active(p);
    if (using_item) {
        if (!key_is_down(&g_options, KB_USE)) {
            if (net_active()) net_send_dig(DIG_RELEASE_USE_ITEM, 0, 0, 0, 0);
            player_stop_active_hand(p);
        }
        while (key_is_pressed(&g_options, KB_ATTACK)) {}
        while (key_is_pressed(&g_options, KB_USE)) {}
        while (key_is_pressed(&g_options, KB_PICK_ITEM)) {}
    } else {
        while (key_is_pressed(&g_options, KB_ATTACK)) click_mouse(g);
        while (key_is_pressed(&g_options, KB_USE)) right_click_mouse(g);
        while (key_is_pressed(&g_options, KB_PICK_ITEM)) middle_click_mouse(g);
    }
    if (key_is_down(&g_options, KB_USE) && g->right_click_delay_timer == 0 && !using_item) right_click_mouse(g);
    send_click_block(g, key_is_down(&g_options, KB_ATTACK) && g->in_game_has_focus);
}

/* Minecraft.resize: the display's size - the window's, or one a mod sets (Minecraft.resize, Quark's panoramas) - and the
 * screen laid out again for it */
void game_resize(Game *g, int width, int height) {
    g->display_width = width > 0 ? width : 1;
    g->display_height = height > 0 ? height : 1;
    update_scaled(g);
    if (g->screen) {
        g->screen->width = g->scaled_width;
        g->screen->height = g->scaled_height;
        screen_init(g, g->screen, 1);
    }
}

/* [fgmisc] Minecraft.launchIntegratedServer from a mod (its own main menu's button): the world opened at the start of
 * the next frame, once the handler that asked has returned - the Forge layer is not held across a world's start */
static struct {
    int pending, has_settings;
    char folder[256], name[256], generator[64], options[2048];
    WorldSettings ws;
} g_launch;

void game_request_launch(const char *folder, const char *name, const WorldSettings *ws) {
    snprintf(g_launch.folder, sizeof g_launch.folder, "%s", folder);
    snprintf(g_launch.name, sizeof g_launch.name, "%s", name && name[0] ? name : folder);
    g_launch.has_settings = ws != NULL;
    if (ws) {
        g_launch.ws = *ws;
        snprintf(g_launch.generator, sizeof g_launch.generator, "%s", ws->generator ? ws->generator : "default");
        snprintf(g_launch.options, sizeof g_launch.options, "%s", ws->generator_options ? ws->generator_options : "");
        g_launch.ws.generator = g_launch.generator;
        g_launch.ws.generator_options = g_launch.options;
    }
    g_launch.pending = 1;
}

/* vanilla's: loadWorld(null), then the folder's level.dat if it has one, else a new world of the settings */
static void run_pending_launch(Game *g) {
    if (!g_launch.pending) return;
    g_launch.pending = 0;
    char level[1400];
    snprintf(level, sizeof level, "%s/saves/%s/level.dat", g->game_dir, g_launch.folder);
    if (g->world) game_leave_world(g);
    int ok;
    if (file_exists(level) || !g_launch.has_settings) ok = game_load_world(g, g_launch.folder);
    else ok = game_create_world_with(g, g_launch.folder, g_launch.name, &g_launch.ws);
    if (!ok) {
        log_warn("could not open world '%s' (Minecraft.launchIntegratedServer)", g_launch.folder);
        game_display_screen(g, screen_world_select());
    }
}

static void handle_event(Game *g, const Event *ev) {
    g_keys_in_gui = g->screen != NULL;   /* Forge's KeyConflictContext.GUI / IN_GAME, for the key bindings */
    switch (ev->type) {
    case EV_CLOSE: g->running = 0; break;
    case EV_RESIZE:
        game_resize(g, ev->x, ev->y);
        break;
    case EV_FOCUS:
        g->focused = ev->focused;
        if (!ev->focused && g->world && !g->screen && g_options.pause_on_lost_focus) display_in_game_menu(g);
        if (!ev->focused) set_ingame_not_focus(g);
        break;
    case EV_KEY_DOWN:
        /* [gui] With a screen open, GuiScreen.handleInput takes every keyboard event first (Minecraft.runTick), so
         * runTickKeyboard - the F3+C crash check, F4's shader switch, F3's release - never sees one */
        if (!ev->repeat && !g->screen) debug_crash_key_check(g);   /* runTickKeyboard: first thing for every event */
        if (g->screen) {
            unsigned shown = screen_serial;
            if (screen_event(g, GSE_KEY, ev->key, 0, 0, 0.0f)) break;
            if (g->screen->cls->key) g->screen->cls->key(g->screen, g, ev->key, 0);
            /* GuiScreen.handleInput: KeyboardInputEvent.Post after the screen's handleKeyboardInput, while the
             * screen is still the one up (JEI shows the recipes of the slot under the pointer there) */
            if (screen_serial == shown) screen_event(g, GSE_KEY_POST, ev->key, 0, 0, 0.0f);
            if (!ev->repeat) dispatch_keypresses(g, ev->key);   /* [gui] after GuiScreen.keyTyped */
        } else if (g->world) {
            if (ev->key == KEY_F4 && !ev->repeat) post_switch_use_shader();   /* rendering (rnd): switchUseShader */
            if (!ev->repeat) {
                dispatch_keypresses(g, ev->key);   /* [gui] runTickKeyboard: before the key is handled */
                /* runTickKeyboard: a key consumed as an F3 combination has its binding cleared instead of set */
                if (handle_key_in_game(g, ev->key)) {
                    keys_set_state(&g_options, ev->key, 0);
                } else {
                    keys_set_state(&g_options, ev->key, 1);
                    keys_on_press(&g_options, ev->key);
                    if (!g->screen) mods_event_key_input(ev->key, 1);   /* FMLCommonHandler.fireKeyInput */
                }
                /* runTickKeyboard: with the pie chart up, 0 goes back to the parent section and 1-9 open a child */
                if (g_options.show_debug_profiler_chart) {
                    if (ev->key == KEY_0) gui_debug_profiler_select(0);
                    else if (ev->key >= KEY_1 && ev->key <= KEY_9) gui_debug_profiler_select(ev->key - KEY_1 + 1);
                }
            }
        }
        break;
    case EV_KEY_UP:
        keys_set_state(&g_options, ev->key, 0);
        if (g->screen) break;   /* [gui] the screen's handleInput had this release (see EV_KEY_DOWN) */
        debug_crash_key_check(g);
        if (g->world) mods_event_key_input(ev->key, 0);
        /* runTickKeyboard: the debug overlay toggles when F3 is RELEASED, and not at all if F3 was used as a
         * modifier meanwhile. Shift / Alt held at that moment open the profiler pie / the lagometer with it. */
        if (ev->key == KEY_F3) {
            if (action_key_f3) action_key_f3 = 0;
            else {
                g_options.show_debug_info = !g_options.show_debug_info;
                g_options.show_debug_profiler_chart = g_options.show_debug_info && shift_key_down();
                g_options.show_lagometer = g_options.show_debug_info && alt_key_down();
            }
        }
        break;
    case EV_CHAR:
        if (g->screen && !screen_event(g, GSE_KEY, 0, (int)ev->chr, 0, 0.0f) && g->screen) {
            unsigned shown = screen_serial;
            if (g->screen->cls->key) g->screen->cls->key(g->screen, g, 0, ev->chr);
            if (screen_serial == shown) screen_event(g, GSE_KEY_POST, 0, (int)ev->chr, 0, 0.0f);
        }
        break;
    case EV_MOUSE_DOWN:
        if (g->screen) {
            game_screen_mouse_down(g, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key);
        } else if (g->world) {
            if (!g->in_game_has_focus) { set_ingame_focus(g); break; }
            if (!mods_event_mouse(ev->key, 1, 0, 0, 0)) break;   /* ForgeHooksClient.postMouseEvent: MouseEvent */
            keys_set_state(&g_options, ev->key - 100, 1);
            /* Minecraft.runTickMouse: the middle button opens the spectator menu while spectating */
            if (g->player && g->player->game_type == 3 && ev->key == MOUSE_MIDDLE) gui_spectator_middle_click();
            else keys_on_press(&g_options, ev->key - 100);
            mods_event_key_input(ev->key - 100, 1);   /* FMLCommonHandler.fireMouseInput */
        }
        break;
    case EV_MOUSE_UP:
        if (!g->screen && g->world && !mods_event_mouse(ev->key, 0, 0, 0, 0)) break;   /* MouseEvent */
        keys_set_state(&g_options, ev->key - 100, 0);
        /* runTickMouse ends every event with FMLCommonHandler.fireMouseInput, a release too [fgmisc] */
        if (!g->screen && g->world) mods_event_key_input(ev->key - 100, 0);
        /* [forgegui3] MouseInputEvent.Pre cancelled: "continue" - no handleMouseInput, no Post */
        if (screen_event(g, GSE_RELEASE, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key, 0.0f)) break;
        if (g->screen && g->screen->cls->mouse_up) g->screen->cls->mouse_up(g->screen, g, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key);
        screen_event(g, GSE_RELEASE_POST, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key, 0.0f);   /* [luaevents] */
        break;
    case EV_MOUSE_WHEEL:
        if (g->screen) {
            if (screen_event(g, GSE_WHEEL, ev->wheel, 0, 0, 0.0f)) break;
            if (g->screen->cls->wheel) g->screen->cls->wheel(g->screen, g, ev->wheel);
            screen_event(g, GSE_WHEEL_POST, ev->wheel, 0, 0, 0.0f);   /* [luaevents] */
        } else if (g->world && ev->wheel && !mods_event_mouse(-1, 0, ev->wheel, 0, 0)) {
            /* a MouseEvent listener took the wheel (a mod's own scrolling) */
            break;
        } else if (g->player && g->player->game_type == 3 && ev->wheel) {
            /* spectators scroll the menu, or change their flying speed (PlayerCapabilities.setFlySpeed) */
            int d = ev->wheel > 0 ? 1 : -1;
            if (gui_spectator_menu_active()) gui_spectator_scroll(-d);
            else g->player->fly_speed = clampf(g->player->fly_speed + (float)d * 0.005f, 0.0f, 0.2f);
        } else if (g->player && g->player->game_type != 3) {
            int d = ev->wheel > 0 ? -1 : ev->wheel < 0 ? 1 : 0;
            g->player->current_item = (g->player->current_item + d + 9) % 9;
        }
        /* runTickMouse: fireMouseInput after the wheel's event too, unless a MouseEvent listener took it [fgmisc] */
        if (!g->screen && g->world && ev->wheel) mods_event_key_input(-101, 1);
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ ticking */
static void update_movement_input(Game *g) {
    Player *p = g->player;
    MovementInput *mi = &p->input;
    int active = !g->screen || !g->screen->cls->pauses_game;
    int f = active && key_is_down(&g_options, KB_FORWARD), b = active && key_is_down(&g_options, KB_BACK);
    int l = active && key_is_down(&g_options, KB_LEFT), r = active && key_is_down(&g_options, KB_RIGHT);
    if (g->screen) f = b = l = r = 0;
    mi->move_forward = (float)(f - b);
    mi->move_strafe = (float)(l - r);
    mi->forward_down = f; mi->back_down = b; mi->left_down = l; mi->right_down = r;
    mi->jump = !g->screen && key_is_down(&g_options, KB_JUMP);
    /* rendering (rnd): EntityPlayerSP.isCurrentViewEntity - no walking or jumping while the camera is elsewhere */
    if (rw_view_entity(p) != &p->e) { mi->move_forward = mi->move_strafe = 0.0f; mi->jump = 0; }
    mi->sneak = !g->screen && key_is_down(&g_options, KB_SNEAK);
    if (mi->sneak) {
        mi->move_strafe = (float)((double)mi->move_strafe * 0.3);
        mi->move_forward = (float)((double)mi->move_forward * 0.3);
    }
    p->sprint_key_down = !g->screen && key_is_down(&g_options, KB_SPRINT);
    if (player_is_hand_active(p) && !p->e.riding) {   /* EntityPlayerSP.onLivingUpdate: using an item slows walking */
        mi->move_strafe *= 0.2f;
        mi->move_forward *= 0.2f;
        p->sprint_toggle_timer = 0;
    }
    tutorial_handle_movement(mi->forward_down, mi->back_down, mi->left_down, mi->right_down, mi->jump);   /* [gui] */
}

/* ------------------------------------------------------------------ WorldClient.updateBlocks: cave mood sounds
 * Every client tick the visible chunk square (render distance around the player's chunk) is walked in the iteration
 * order of its java.util.HashSet (bucket of ChunkPos.hashCode, then insertion order), skipping the chunks already
 * visited in this round (previousActiveChunkSet), at most 10 per tick. While ambienceTicks is 0 each visited chunk draws
 * a position from the updateLCG; dark air there (block light <= rand(8), no sky light) between 2 and 16 blocks from
 * the player plays ambient.cave and waits rand(12000) + 6000 ticks. */
#define MOOD_MAX_CHUNKS (65 * 65)
#define MOOD_SET 16384
typedef struct { int cx, cz; uint32_t bucket; int order; } MoodChunk;
static struct {
    World *world;              /* the WorldClient this state belongs to (a new one per world / dimension) */
    JRandom rand;              /* WorldClient's World.rand (new Random()) */
    int ambience_ticks;        /* ambienceTicks = rand.nextInt(12000) */
    int32_t update_lcg;        /* World.updateLCG = new Random().nextInt() */
    uint32_t cap;              /* the visibleChunks HashMap table size (clear() never shrinks it) */
    int64_t prev[MOOD_SET];    /* previousActiveChunkSet (open addressing, INT64_MIN = empty) */
    int prev_n;
    MoodChunk vis[MOOD_MAX_CHUNKS];
} g_mood;

static int64_t mood_key(int cx, int cz) { return ((int64_t)cx << 32) ^ (int64_t)(uint32_t)cz; }
static uint32_t mood_slot(int64_t k) { uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ULL; return (uint32_t)(h >> 50) & (MOOD_SET - 1); }
static int mood_prev_has(int64_t k) {
    for (uint32_t i = mood_slot(k);; i = (i + 1) & (MOOD_SET - 1)) {
        if (g_mood.prev[i] == INT64_MIN) return 0;
        if (g_mood.prev[i] == k) return 1;
    }
}
static void mood_prev_clear(void) { for (int i = 0; i < MOOD_SET; i++) g_mood.prev[i] = INT64_MIN; g_mood.prev_n = 0; }
static void mood_prev_add(int64_t k) {
    uint32_t i = mood_slot(k);
    while (g_mood.prev[i] != INT64_MIN) { if (g_mood.prev[i] == k) return; i = (i + 1) & (MOOD_SET - 1); }
    g_mood.prev[i] = k;
    g_mood.prev_n++;
}

static int mood_cmp(const void *a, const void *b) {
    const MoodChunk *x = a, *y = b;
    if (x->bucket != y->bucket) return x->bucket < y->bucket ? -1 : 1;
    return x->order - y->order;
}

/* WorldClient.playMoodSoundAndCheckLight (the relight check part is done by the lighting code) */
static void mood_chunk(World *w, Player *p, int bx, int bz, Chunk *c) {
    /* World.playMoodSoundAndCheckLight (super call): chunk.enqueueRelightChecks() on the client's chunk */
    if (c) world_chunk_enqueue_relight_checks(w, c);
    if (g_mood.ambience_ticks != 0) return;
    g_mood.update_lcg = (int32_t)((uint32_t)g_mood.update_lcg * 3u + 1013904223u);
    int32_t n3 = g_mood.update_lcg >> 2;
    int x = (n3 & 15) + bx, z = (n3 >> 8 & 15) + bz, y = n3 >> 16 & 255;
    BState s = c ? world_get_state(w, x, y, z) : 0;   /* an unloaded (empty) chunk reads as air */
    if (blk_material(s) != &MAT_AIR) return;
    if (!(world_get_light(w, x, y, z, 0) <= jr_next_int_n(&g_mood.rand, 8))) return;
    if (world_get_light_for(w, LIGHT_SKY, x, y, z) > 0) return;
    double dx = p->e.posX - (x + 0.5), dy = p->e.posY - (y + 0.5), dz = p->e.posZ - (z + 0.5);
    double d = dx * dx + dy * dy + dz * dz;
    if (d > 4.0 && d < 256.0) {
        sound_play_at("ambient.cave", SC_AMBIENT, (float)(x + 0.5), (float)(y + 0.5), (float)(z + 0.5), 0.7f,
                      0.8f + jr_next_float(&g_mood.rand) * 0.2f);
        g_mood.ambience_ticks = jr_next_int_n(&g_mood.rand, 12000) + 6000;
    }
}

static void world_client_reset(void) { g_mood.world = NULL; }   /* the next world is a new WorldClient */

int world_client_ambience_ticks(int set) {
    if (set >= 0) g_mood.ambience_ticks = set;
    return g_mood.ambience_ticks;
}

void world_client_update_blocks(Game *g) {
    World *w = g->world;
    Player *p = g->player;
    if (g_mood.world != w) {   /* new WorldClient */
        g_mood.world = w;
        jr_seed(&g_mood.rand, (int64_t)(plat_time() * 1e9) ^ (int64_t)(intptr_t)w);
        g_mood.ambience_ticks = jr_next_int_n(&g_mood.rand, 12000);
        JRandom r;
        jr_seed(&r, (int64_t)(plat_time() * 1e6) * 6364136223846793005LL);
        g_mood.update_lcg = jr_next_int(&r);
        g_mood.cap = 16;
        mood_prev_clear();
    }
    /* refreshVisibleChunks */
    int n = g_options.render_distance;
    if (n > 32) n = 32;
    if (n < 0) n = 0;
    int pcx = floor_i(p->e.posX / 16.0), pcz = floor_i(p->e.posZ / 16.0);
    int count = (2 * n + 1) * (2 * n + 1);
    /* the set and its iteration order depend on the player's chunk, the distance and the table size only: built
     * again when one of them has changed since the last tick, otherwise the sorted array is the one it would build */
    uint32_t cap0 = g_mood.cap;
    while ((uint32_t)count > g_mood.cap / 4 * 3) g_mood.cap *= 2;   /* HashMap.resize at 0.75 load */
    static int vis_cx, vis_cz, vis_n = -1;
    static uint32_t vis_cap;
    if (n != vis_n || pcx != vis_cx || pcz != vis_cz || g_mood.cap != vis_cap || cap0 != g_mood.cap) {
        count = 0;
        for (int i = -n; i <= n; i++)
            for (int j = -n; j <= n; j++) {
                MoodChunk *m = &g_mood.vis[count];
                m->cx = i + pcx; m->cz = j + pcz;
                uint32_t h = (1664525u * (uint32_t)m->cx + 1013904223u) ^ (1664525u * ((uint32_t)m->cz ^ 0xDEADBEEFu) + 1013904223u);
                m->order = count++;
                m->bucket = (h ^ (h >> 16)) & (g_mood.cap - 1);   /* HashMap.hash, masked to the table */
            }
        qsort(g_mood.vis, (size_t)count, sizeof g_mood.vis[0], mood_cmp);
        vis_n = n; vis_cx = pcx; vis_cz = pcz; vis_cap = g_mood.cap;
    }
    if (g_mood.ambience_ticks > 0) g_mood.ambience_ticks--;
    /* previousActiveChunkSet.retainAll(visibleChunks); cleared once it holds all of them */
    int64_t keep[MOOD_MAX_CHUNKS];
    int kept = 0;
    for (int i = 0; i < MOOD_SET; i++) {
        int64_t k = g_mood.prev[i];
        if (k == INT64_MIN) continue;
        int cx = (int)(k >> 32), cz = (int)(int32_t)(uint32_t)k;
        if (abs(cx - pcx) <= n && abs(cz - pcz) <= n && kept < MOOD_MAX_CHUNKS) keep[kept++] = k;
    }
    mood_prev_clear();
    if (kept != count) for (int i = 0; i < kept; i++) mood_prev_add(keep[i]);
    int done = 0;
    for (int i = 0; i < count; i++) {
        MoodChunk *m = &g_mood.vis[i];
        int64_t k = mood_key(m->cx, m->cz);
        if (mood_prev_has(k)) continue;
        mood_chunk(w, p, m->cx * 16, m->cz * 16, world_get_chunk_if_loaded(w, m->cx, m->cz));
        mood_prev_add(k);
        if (++done >= 10) return;
    }
}

/* WorldClient.showBarrierParticles: one position in a (2*range)^3 cube around the player gets its block's
 * randomDisplayTick, and a barrier there a BARRIER particle at its centre while the player holds a barrier in
 * creative. The positions come from the WorldClient's own World.rand - g_mood.rand here, because this client has a
 * single World where vanilla has a WorldClient beside the server's WorldServer, and drawing 4002 values a tick from
 * w->rand would walk the server's random-tick stream away from vanilla's. */
static void show_block_particles(World *w, int px, int py, int pz, int range, JRandom *r, int barrier) {
    int x = px + jr_int_diff(&g_mood.rand, range);
    int y = py + jr_int_diff(&g_mood.rand, range);
    int z = pz + jr_int_diff(&g_mood.rand, range);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    b->cls->random_display_tick(b, s, w, x, y, z, r);
    if (barrier && BS_ID(s) == 166)   /* Blocks.BARRIER */
        world_spawn_particle(w, PT_BARRIER, (double)((float)x + 0.5f), (double)((float)y + 0.5f), (double)((float)z + 0.5f),
                             0.0, 0.0, 0.0, 0);
}

/* WorldClient.doVoidFogParticles, the "animateTick" section of Minecraft.runTick. Without it Block.randomDisplayTick
 * is never called at all, which silently kills every ambient particle and ambient sound the blocks emit: liquid
 * drips, torch and furnace smoke, portal and end-rod particles, mycelium spores, redstone ore sparkle, and the
 * water, lava, fire and portal ambience. */
static void world_client_animate_tick(Game *g) {
    World *w = g->world;
    Player *p = g->player;
    if (!w || !p) return;
    JRandom r;                        /* the fresh "new Random()" doVoidFogParticles hands to each block */
    jr_seed(&r, (int64_t)(plat_time() * 1e9));
    int px = floor_i(p->e.posX), py = floor_i(p->e.posY), pz = floor_i(p->e.posZ);
    /* playerController.getCurrentGameType() == CREATIVE and the main hand holds Item.getItemFromBlock(BARRIER) */
    const ItemStack *held = player_held(p);
    int barrier = p->game_type == 1 && held && !stack_empty(held) && held->id == 166;
    for (int i = 0; i < 667; i++) {
        show_block_particles(w, px, py, pz, 16, &r, barrier);
        show_block_particles(w, px, py, pz, 32, &r, barrier);
    }
}

/* SC_TICKLOG=1: once a second, the integrated server tick's cost split by phase (avg and max ms per tick), the
 * way WorldServer's profiler sections split it in vanilla's Shift+F3. Off, each mark is one predictable branch. */
enum { TP_PRE, TP_CHUNKLOAD, TP_PLAYER, TP_CLIENTBLOCKS, TP_WORLDTICK, TP_RANDOM, TP_BLOCKEVENTS, TP_ENTITIES,
       TP_MISC, TP_TILES, TP_ANIMATE, TP_SAVE, TP_UNLOAD, TP_SERVER, TP_COUNT };
/* "server" is server_tick_post: the integrated server's own world tick, entity tracker, chunk map and flush, which
 * is where the whole of the world's work is. The phases above it are the client's own tick - mostly the packets it
 * received. With --server-thread "server" is zero here, because that work is on the server's thread. */
static const char *const TP_NAMES[TP_COUNT] = { "pre", "chunkload", "player", "clientBlocks", "worldTick", "randomTicks",
    "blockEvents", "entities", "adv/stats/cmd", "tileEntities", "animate/particles", "save", "unload", "server" };
static int tp_enabled = -1;
static double tp_last, tp_cur[TP_COUNT], tp_sum[TP_COUNT], tp_max[TP_COUNT], tp_tick_sum, tp_tick_max, tp_window;
static int tp_ticks;
static void tp_mark(int phase) {
    if (!tp_enabled) return;
    double now = plat_time();
    tp_cur[phase] += now - tp_last;
    tp_last = now;
}
/* run_tick_body's last mark may be a long way back (it returns early for a remote world), so the server phase
 * starts its own clock rather than charging the gap to whatever ran before it. */
static void tp_mark_server_start(void) { if (tp_enabled) tp_last = plat_time(); }
static void tp_begin(void) {
    if (tp_enabled < 0) tp_enabled = getenv("SC_TICKLOG") != NULL;
    if (!tp_enabled) return;
    memset(tp_cur, 0, sizeof tp_cur);
    tp_last = plat_time();
}
static void tp_finish(Game *g) {
    if (!tp_enabled) return;
    double total = 0;
    for (int i = 0; i < TP_COUNT; i++) {
        total += tp_cur[i];
        tp_sum[i] += tp_cur[i];
        if (tp_cur[i] > tp_max[i]) tp_max[i] = tp_cur[i];
    }
    tp_tick_sum += total;
    if (total > tp_tick_max) tp_tick_max = total;
    tp_ticks++;
    double now = plat_time();
    if (tp_window == 0) tp_window = now;
    if (now - tp_window < 1.0) return;
    char buf[1024];
    int o = 0;
    for (int i = 0; i < TP_COUNT; i++)
        o += snprintf(buf + o, sizeof buf - (size_t)o, " %s %.2f/%.2f", TP_NAMES[i], tp_sum[i] / tp_ticks * 1e3, tp_max[i] * 1e3);
    log_info("ticktime: %d ticks, avg %.2f max %.2f ms, %d chunks, %d entities | avg/max ms:%s", tp_ticks,
             tp_tick_sum / tp_ticks * 1e3, tp_tick_max * 1e3, g->world ? g->world->chunk_count : 0,
             g->world ? world_entity_count(g->world) : 0, buf);
    memset(tp_sum, 0, sizeof tp_sum);
    memset(tp_max, 0, sizeof tp_max);
    tp_tick_sum = tp_tick_max = 0;
    tp_ticks = 0;
    tp_window = now;
}

static void run_tick_body(Game *g);

/* Minecraft.checkGLError (enableGLErrorChecking is on): the pending GL error, if any, logged with GLU's name for it */
static void check_gl_error(const char *where) {
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) {
        const char *name = e == GL_INVALID_ENUM ? "invalid enumerant" : e == GL_INVALID_VALUE ? "invalid value"
                         : e == GL_INVALID_OPERATION ? "invalid operation" : e == GL_STACK_OVERFLOW ? "stack overflow"
                         : e == GL_STACK_UNDERFLOW ? "stack underflow" : e == GL_OUT_OF_MEMORY ? "out of memory" : "unknown error";
        log_warn("########## GL ERROR ##########");
        log_warn("@ %s", where);
        log_warn("%u: %s", (unsigned)e, name);
    }
    /* SC_GLDEBUG (render_gl.h): the stage the error was raised in, and every error behind it (this reads one) */
    if (gl_debug_on()) gl_debug_report(where, (unsigned)e);
}

/* The animated sprites' frames (TextureManager.tick, one step a tick) are advanced after the frame's ticks rather than
 * inside each: they are GL uploads and no game state, so where in the frame they run changes nothing on screen, and
 * outside the ticks they are outside the turn the server stands aside for while Lua mods' tick events run
 * (mods.h, THREADING) - with the Twilight Forest's sprites they are ten milliseconds a tick of driver calls. */
static int g_anim_ticks_owed;
static double g_anim_seconds;   /* wall time in models_tick_animations_n, for SC_FRAMELOG */
/* SC_FRAMEPHASE=1 (development): each stretch of run_frame's wall time and of the main thread's own CPU time, summed
 * over a second and logged per frame ("framephase: ..."). Wall minus CPU is what the stretch waited (a lock, the
 * driver, the swap) or lost to other processes. */
enum { FPH_EVENTS, FPH_PACKETS, FPH_TICKS, FPH_PRE, FPH_WORLD, FPH_GUI, FPH_SWAP, FPH_TAIL, FPH_N };
static int g_fph_on = -1;
static double g_fph_wall[FPH_N], g_fph_cpu[FPH_N], g_fph_t, g_fph_c;
/* The world pass's glFlush (GL path "flush", render_gl.h). A driver may keep everything the frame submits in its
 * command buffer until the buffer swap and then make the swap wait until the GPU has drawn all of it: the frame is
 * then the CPU's time plus the GPU's, one after the other. The test GPU's Windows driver does exactly that - the swap
 * took 1.8 ms of a 3.4-3.9 ms frame, 1.5 of them waiting, for 0.9 ms of GPU work. A glFlush once the opaque terrain is
 * submitted, the bulk of the frame's GPU work, starts the GPU on it while the CPU goes on with the entities, the
 * translucent layer, the hand and the GUI; at the swap only the last of it is left to wait for. A flush changes no
 * pixel (it only hands the commands over sooner); more of them cost more submission than they saved (Chapter 16,
 * "The frame around the world"). Windows only by default: elsewhere it is unmeasured, and where the swap does not wait
 * for the GPU a flush is only a submission more. SC_FLUSHAT=MASK (development) picks the points, on any platform:
 * 1 sky, 2 terrain, 4 entities, 8 particles, 16 translucent, 32 hand; 0 none. */
static int g_flush_on = -1, g_flush_at = -1;
static void frame_flush(int point) {
    if (g_flush_on < 0) {
        glx_register("flush", &g_flush_on);
        const char *e = getenv("SC_FLUSHAT");
#ifdef _WIN32
        g_flush_at = e ? atoi(e) : 2;
#else
        g_flush_at = e ? atoi(e) : 0;   /* unmeasured outside Windows (see above) */
#endif
    }
    if (g_flush_on && (g_flush_at & point)) glFlush();
}
static void fph_mark(int phase) {
    if (g_fph_on <= 0) return;
    double t = plat_time(), c = net_thread_cpu_seconds();
    if (phase >= 0) { g_fph_wall[phase] += t - g_fph_t; g_fph_cpu[phase] += c - g_fph_c; }
    g_fph_t = t;
    g_fph_c = c;
}
/* Minecraft.isGamePaused: a screen that pauses is open, the session is not a real remote server, and the world is
 * not shared to LAN. For a split single player the integrated server is paused with it (IntegratedServer.tick),
 * which is why this is decided before the server's half of the tick rather than inside run_tick_body. */
static int g_script_freeze;   /* the developer script op "freeze 1": paused as if by a pausing screen, with none */
static int game_pauses(Game *g) {
    if (!g->world || !g->player) return 0;
    if (g_script_freeze) return 1;
    if (!g->screen || !g->screen->cls->pauses_game) return 0;
    return net_is_local() && !server_lan_public();   /* isSingleplayer() && !getIntegratedServer().getPublic() */
}

/* IntegratedServer.tick reads mc.world.getWorldInfo()'s difficulty and lock every tick, live. The server sees them
 * through server_set_client_difficulty, called on every frame (after the packets) and tick, but only when they
 * changed: IntegratedServer.setDifficultyForAllWorlds (a /difficulty) writes the client's WorldInfo and the server's
 * copy of it itself, and a value read here just before that must not be stored over it afterwards. */
static void sync_client_difficulty(Game *g) {
    static const World *last_w;
    static int last_d = -1, last_l = -1;
    if (!net_is_local() || !g->world) { last_w = NULL; return; }
    int d = g->world->info.difficulty, l = g->world->info.difficulty_locked;
    /* (a server that started since - a LAN share starts its state afresh - has not been told yet) */
    if (g->world == last_w && d == last_d && l == last_l && server_client_difficulty_known()) return;
    last_w = g->world; last_d = d; last_l = l;
    server_set_client_difficulty(d, l);
}

static void run_tick(Game *g) {
    tp_begin();
    server_set_paused(game_pauses(g));
    sync_client_difficulty(g);
    /* the integrated server (server.h): incoming packets and NetHandlerPlayServer.update before the world tick,
     * PlayerChunkMap.tick and the flush after it. Both are no-ops while no world is shared to LAN. */
    server_tick_pre(g);
    /* the mods' tick event brackets the client's tick (and the integrated server's too when it has no thread of its
     * own), on this thread; with Lua mods a server thread holds the bus lock across each of its ticks, so a
     * handler here never sees the server's worlds mid-tick (mods.h, THREADING). Both calls return on their first
     * line with no mods loaded. */
    mods_event_tick(0);
    run_tick_body(g);
    tp_mark_server_start();
    server_tick_post(g);
    tp_mark(TP_SERVER);
    mods_event_tick(1);
    tp_finish(g);
}

static void smooth_camera_tick(void);   /* the cinematic camera, below */

/* The Shift+F3 sections of Minecraft.runTick, under root.tick: gameMode (PlayerControllerMP.updateController, which
 * processes the connection's packets), textures (the screen's updateScreen), keyboard (processKeyBinds), gui
 * (GuiIngame.updateTick), gameRenderer, level, animateTick, particles - or pendingConnection with no world. The
 * pie lists a section's children by their share, so the order they run in here does not show. */
static void run_tick_body(Game *g) {
    prof_start(g->world ? "gameMode" : "pendingConnection");
    net_tick(g);
    if (g->right_click_delay_timer > 0) g->right_click_delay_timer--;
    prof_end_start("textures");
    if (g->screen && g->screen->cls->tick) g->screen->cls->tick(g->screen, g);
    if (g->world && g->player) tutorial_on_mouse_hover(g);   /* [gui] Minecraft.runTick after getMouseOver */
    prof_end();
    if (!g->world || !g->player) { sound_tick(NULL); return; }   /* the menus: MusicTicker + SoundHandler.update */
    Player *p = g->player;
    World *w = g->world;
    /* single player runs through the integrated server too (server.h), so g->world is always a WorldClient and
     * everything below is the client half of Minecraft.runTick.  The world tick, the random ticks, the entities,
     * the autosave, the statistics, the advancements and the gameLoopFunction are the server's, on its own world
     * and (with --server-thread) on its own thread. */
    /* IntegratedServer.getPublic: a world shared to LAN keeps running while the host has a screen open */
    int pauses = game_pauses(g);
    /* EntityPlayerMP.onDeath: the CombatTracker message goes to chat when showDeathMessages is on */
    if (p->dead && !g->death_announced) {
        g->death_announced = 1;
        /* scoreboard team deathMessageVisibility (commands agent): only "always" (or no team) reaches the dying player */
    } else if (!p->dead) {
        g->death_announced = 0;
    }
    if (p->dead && !g->screen) game_display_screen(g, screen_game_over());
    /* Minecraft.runTick: while sleeping the chat-with-Leave-Bed screen (GuiSleepMP) is shown */
    if (!g->screen && p->sleeping) game_display_screen(g, screen_sleep_mp());
    if (!pauses) {
        prof_start("keyboard");
        if (!g->screen) process_key_binds(g);
        if (g->left_click_counter > 0) g->left_click_counter--;
        prof_end();
    }
    /* Minecraft.runGameLoop: isGamePaused. Sounds are paused by displayInGameMenu and resumed when the screen closes
     * (game_display_screen), not here. */
    g->is_game_paused = pauses;
    if (g->is_game_paused) return;
    {   /* rendering (rnd): GuiBossOverlay flags drive the music, the sky darkening and the boss fog */
        int boss_flags = net_boss_overlay_flags();   /* the bars SPacketUpdateBossInfo announced */
        sound_set_end_boss_music(boss_flags & 2);
        rw_set_boss_flags(boss_flags);
    }
    prof_start("gui");
    hud_tick(g);
    prof_end_start("gameRenderer");
    rw_tick(w, p);
    item_renderer_update_equipped(p);   /* EntityRenderer.updateRenderer: itemRenderer.updateEquippedItem */
    smooth_camera_tick();
    rw_update_fov(p);
    prof_end_start("level");
    update_movement_input(g);
    int pcx = floor_i(p->e.posX) >> 4, pcz = floor_i(p->e.posZ) >> 4;
    /* Generating a chunk also populates its neighbours and can cost tens of milliseconds. Load at most once per
     * rendered frame and stop after 10 ms, so a slow frame cannot snowball: the tick catch-up loop below would
     * otherwise run this up to ten times before the next frame is drawn. */
    /* PlayerChunkMap.canGenerateChunks: a spectator loads nothing new unless spectatorsGenerateChunks is set */
    (void)pcx; (void)pcz;
    tp_mark(TP_PRE);
    tp_mark(TP_CHUNKLOAD);
    if (net_player_ready()) {
        player_tick(p);
        rw_spectate_tick(p);   /* rendering (rnd): EntityPlayerMP.onUpdate follows the spectated entity */
        dimension_tick(g);     /* the client half of a portal: the screen warp and the sound */
    }
    /* MusicTicker.update + SoundHandler.update, after World.updateEntities (the moving sounds' update() reads the
     * entities as this tick left them); getAmbientMusicType asks GuiBossOverlay.shouldPlayEndBossMusic, set above */
    sound_decode_ahead_allow(!chunks_builds_pending());   /* the high memory profile: sounds after meshes */
    sound_tick(&p->e);
    tutorial_update(g);              /* [gui] Minecraft.runTick: after updateEntities, before world.tick */
    tp_mark(TP_PLAYER);
    world_client_update_blocks(g);   /* WorldClient.tick -> updateBlocks */
    tile_entities_tick_client(w);    /* World.updateEntities: the client's ITickable tiles (pistons push the player) */
    if (g_mods_tile_tick_hook) g_mods_tile_tick_hook(w);   /* World.updateEntities: the mods' client-side ITickable tiles */
    tp_mark(TP_CLIENTBLOCKS);
    /* WorldClient: the server drives blocks, weather and entities */
    w->info.total_time++;
    if (g_net.daylight_cycle) w->info.world_time++;
    world_calculate_skylight_subtracted(w, 1.0f);
    prof_end_start("animateTick");
    world_client_animate_tick(g);    /* Minecraft.runTick: "animateTick", just before "particles" */
    prof_end_start("particles");
    particles_tick(w);
    prof_end();
    g_anim_ticks_owed++;             /* TextureManager.tick: after the frame's ticks (the main loop) */
    tp_mark(TP_ANIMATE);
    tp_mark(TP_WORLDTICK);
    tp_mark(TP_RANDOM);
    tp_mark(TP_BLOCKEVENTS);
    tp_mark(TP_ENTITIES);
    tp_mark(TP_MISC);
    tp_mark(TP_TILES);
    tp_mark(TP_SAVE);
    tp_mark(TP_UNLOAD);
    g->ticks++;
}

/* ------------------------------------------------------------------ the cinematic camera
 * EntityRenderer's smoothCamera (key.smoothCamera, unbound by default in 1.12): the mouse's turn is fed through two
 * MouseFilters once a tick and spread over the frames of the tick. */
typedef struct { float target, remaining, last; } MouseFilter;
static MouseFilter g_mf_x, g_mf_y;
static float g_cam_yaw_acc, g_cam_pitch_acc, g_cam_fx, g_cam_fy, g_cam_partial;

/* MouseFilter.smooth */
static float mf_smooth(MouseFilter *m, float v, float k) {
    m->target += v;
    v = (m->target - m->remaining) * k;
    m->last += (v - m->last) * 0.5f;
    if ((v > 0.0f && v > m->last) || (v < 0.0f && v < m->last)) v = m->last;
    m->remaining += v;
    return v;
}

static int camera_smooth(void) { return g_options.smooth_camera; }

/* EntityRenderer.updateRenderer, its smoothCamera half (once a tick) */
static void smooth_camera_tick(void) {
    if (camera_smooth()) {
        float f = g_options.mouse_sensitivity * 0.6f + 0.2f, f1 = f * f * f * 8.0f;
        g_cam_fx = mf_smooth(&g_mf_x, g_cam_yaw_acc, 0.05f * f1);
        g_cam_fy = mf_smooth(&g_mf_y, g_cam_pitch_acc, 0.05f * f1);
        g_cam_partial = 0.0f;
        g_cam_yaw_acc = g_cam_pitch_acc = 0.0f;
    } else {
        g_cam_fx = g_cam_fy = 0.0f;
        memset(&g_mf_x, 0, sizeof g_mf_x);
        memset(&g_mf_y, 0, sizeof g_mf_y);
    }
}

/* ------------------------------------------------------------------ rendering */
/* The far pass (render_lod.h): what a mod asked to see past vanilla's - the far ring's sections past 32 chunks and the
 * horizon past the loaded chunks - after the sky and before the clouds and the near terrain. It has a projection of its
 * own, the same field of view but a near plane far enough out (a quarter of the near terrain's square, at most 64
 * blocks) that the depth buffer keeps its precision two thousand blocks and more away, where the near terrain's 0.05
 * would leave it several blocks deep there; the depth is cleared after it. Nothing it draws can be in front of the near
 * terrain - it is all outside the square around the camera the near terrain covers - so drawing the near terrain over
 * it with the depth cleared is the right order for every pixel. The terrain's fog, which the horizon moves out to its
 * own distance (g_lod_fog_far), is the same in both passes. Without a mod neither is active and this never runs. */
static void render_far_pass(Game *g, World *w, Player *p, float partial, double cx, double cy, double cz) {
    prof_end_start("farterrain");
    int lod = lod_active();
    /* the player's view alone moves the horizon: a portal's view (render_portal.c) draws what it has, or every such
     * view would centre it on another column and have its tiles listed again, twice a frame */
    if (lod && !g_rw_view_proxy) lod_frame(w, cx, cy, cz);
    int rd = g_options.render_distance, nr = rd < 32 ? rd : 32;
    double zn = nr * 16 * 0.25;
    if (zn > 64.0) zn = 64.0;
    if (zn < 2.0) zn = 2.0;
    double zf = rd * 16 * 2.0;
    if (lod && lod_far_plane() > zf) zf = lod_far_plane();
    float fov = rw_fov(w, p, partial, 1);
    double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
    double top = zn * tan(fov * M_PI / 360.0);
    {   /* the far walk keeps to the view's cone (render_chunks.c): the half diagonal of this field of view */
        double tv = tan(fov * M_PI / 360.0), th = tv * aspect;
        chunks_set_far_cone((float)(atan(sqrt(tv * tv + th * th)) * 180.0 / M_PI));
    }
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    if (g_options.anaglyph) glTranslatef((float)(-(rw_anaglyph_pass() * 2 - 1)) * 0.07f, 0.0f, 0.0f);
    glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
    glMatrixMode(GL_MODELVIEW);
    Frustum ff;
    frustum_from_gl(&ff);
    if (g_rw_view_proxy && g_portal_frustum_hook) g_portal_frustum_hook(&ff);   /* a portal's view: as the near terrain's */
    rw_setup_fog(w, p, 0, partial);
    glShadeModel(GL_SMOOTH);
    glColor4f(1, 1, 1, 1);
    if (lod) lod_draw(cx, cy, cz, &ff);
    if (chunks_far_active()) {
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
        glDisable(GL_ALPHA_TEST);
        chunks_draw_far(LAYER_SOLID, cx, cy, cz, &ff);
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, 0.5f);
        chunks_draw_far(LAYER_CUTOUT_MIPPED, cx, cy, cz, &ff);
        models_atlas_no_mipmap();
        chunks_draw_far(LAYER_CUTOUT, cx, cy, cz, &ff);
        models_restore_atlas_filter();
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glAlphaFunc(GL_GREATER, 0.1f);
        glDepthMask(GL_FALSE);
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
        chunks_draw_far(LAYER_TRANSLUCENT, cx, cy, cz, &ff);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glDisable(GL_ALPHA_TEST);
    }
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glx_clear(GL_DEPTH_BUFFER_BIT);   /* render_gl.h: the depth as a quad */
    gpt_mark("farterrain");
}

/* EntityRenderer.renderWorldPass(pass): 2 normally, 0 and 1 the two eyes of "3D Anaglyph" */
static void render_world_pass(Game *g, float partial, int pass) {
    World *w = g->world;
    Player *p = g->player;
    /* portal.h: the views through the portals in sight, each a pass like this one from another camera, drawn first
     * and kept for the composite below (render_portal.c; NULL until a world has portals). In such a pass the view
     * entity is that camera (g_rw_view_proxy), and what only the player's own view has is left out. */
    if (g_portal_views_hook) g_portal_views_hook(g, partial, pass, render_world_pass);
    int remote = g_rw_view_proxy != NULL;
    Entity *e = rw_view_entity(p);   /* rendering (rnd): Minecraft.renderViewEntity (spectator camera) */
    prof_end_start("clear");   /* "center", then each pass's sections, closed by render_world */
    glViewport(0, 0, g->display_width, g->display_height);
    glEnable(GL_CULL_FACE);
    rw_update_fog_color(w, p, partial);
    /* not glx_clear: as the frame's first draw the quad takes on the validation the sky's first draw would have
     * made, and the colour clear costs half of what this one does - measured, it gains nothing here */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gpt_mark("clear");   /* SC_GPUTIME (render_gl.h): the GPU time of each stretch of the frame */
    prof_end_start("camera");
    rw_setup_camera(w, p, partial, g->display_width, g->display_height);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    /* cy is the feet position, as the camera matrix wants; the face-group test needs the eye (getPositionEyes) */
    chunks_set_eye_height(rw_camera_eye_height(p, partial));
    {
        /* setupTerrain(viewEntity, partial, camera, frameCount, mc.player.isSpectator()) and its getViewVector */
        Vec3d look = entity_look(e, partial);
        float sgn = g_options.third_person_view == 2 ? -1.0f : 1.0f;
        chunks_set_view(entity_is_spectator(&p->e), (float)look.x * sgn, (float)look.y * sgn, (float)look.z * sgn);
    }
    Frustum fr;
    prof_end_start("frustum");
    frustum_from_gl(&fr);
    if (remote && g_portal_frustum_hook) g_portal_frustum_hook(&fr);
    double t_sky0 = plat_time();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_TEXTURE_2D);
    prof_end_start("sky");
    if (g_options.render_distance >= 4) {
        rw_setup_fog(w, p, -1, partial);
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        {
            float fov = rw_fov(w, p, partial, 1);
            double zn = 0.05, zf = g_options.render_distance * 16 * 2.0, top = zn * tan(fov * M_PI / 360.0);
            double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
            glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
        }
        glMatrixMode(GL_MODELVIEW);
        rw_render_sky(w, p, partial);
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }
    static double prof_sky, prof_cloud; static int prof_split = -1;
    if (prof_split < 0) prof_split = getenv("SC_PROFILE_SKY") != NULL;
    if (prof_split) { glFinish(); prof_sky += plat_time() - t_sky0; }
    if (chunks_far_active() || lod_active()) render_far_pass(g, w, p, partial, cx, cy, cz);   /* a mod's (render_lod.h) */
    double t_cl = plat_time();
    rw_setup_fog(w, p, 0, partial);
    glShadeModel(GL_SMOOTH);
    prof_end_start("clouds");
    rw_render_clouds_check(w, p, partial, g->display_width, g->display_height, 0);
    if (prof_split) {
        glFinish();
        prof_cloud += plat_time() - t_cl;
        static int n;
        if (++n % 20 == 0) { log_info("sky %.1f clouds %.1f ms/frame", prof_sky * 50, prof_cloud * 50); prof_sky = prof_cloud = 0; }
    }
    rw_setup_fog(w, p, 0, partial);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
    static double prof[8];
    static int profiling = -1, prof_sync = -1;
    if (profiling < 0) profiling = getenv("SC_PROFILE") != NULL;
    /* SC_PROFILE alone attributes GPU time to each bucket by draining the pipeline; with SC_PROFILE_CPU the
     * glFinish calls are left out so the buckets measure what the CPU spends submitting instead. */
    if (prof_sync < 0) prof_sync = profiling && getenv("SC_PROFILE_CPU") == NULL;
    if (profiling) { if (prof_sync) glFinish(); prof[5] += plat_time() - t_sky0; }
    static int prof_frames;
    double t0 = plat_time();
    gpt_mark("sky");
    frame_flush(1);
    if (pass != 1 && !remote) {   /* renderWorldPass: updateChunks in pass 0 or 2 only (the main view's) */
        prof_end_start("updatechunks");
        /* EntityRenderer.updateCameraAndRender: updateChunks gets 1/max(min(debugFPS, limitFramerate), 60)/4 of a
         * second less what the frame has spent already, and runChunkUploads always does at least one upload.
         * Vanilla counts from the start of runGameLoop; here the integrated server ticks on this thread, so the
         * count starts at render_frame instead or a slow server tick would leave terrain one upload a frame. */
        int limit = g_options.max_fps > 0 ? g_options.max_fps : 260;
        int fps = g->fps < limit ? g->fps : limit;
        if (fps < 60) fps = 60;
        double budget = 1.0 / fps / 4.0 - (plat_time() - g_render_start);
        chunks_update(cx, cy, cz, budget > 0.0 ? budget : 0.0);
    }
    double t1 = plat_time();
    glDisable(GL_ALPHA_TEST);
    prof_end_start("terrain");
    int quads = chunks_draw_layer(LAYER_SOLID, cx, cy, cz, &fr);
    /* These glFinish calls only exist to attribute GPU time to the right profile bucket. Outside SC_PROFILE they
     * must not run: each one blocks the CPU until the GPU has drained, so the CPU cannot build the next frame
     * while the GPU works and the whole pipeline runs serially. */
    if (prof_sync) glFinish();
    double t2 = plat_time();
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    int qm = chunks_draw_layer(LAYER_CUTOUT_MIPPED, cx, cy, cz, &fr);
    if (prof_sync) glFinish();
    double t2b = plat_time();
    models_atlas_no_mipmap();   /* rendering (rnd): setBlurMipmap(false, false) around the CUTOUT layer */
    int qc = chunks_draw_layer(LAYER_CUTOUT, cx, cy, cz, &fr);
    models_restore_atlas_filter();
    quads += qm + qc;
    {   /* SC_TERRAIN_REPEAT=N (development): draw the three opaque layers N - 1 more times, over themselves (same
         * depth, GL_LEQUAL: the same pixels), so that terrain alone keeps the GPU busy and SC_GPUTIME's "terrain"
         * stretch divided by N is what one pass costs the GPU, without the bubbles a shared machine leaves in it */
        static int repeat = -1;
        if (repeat < 0) { const char *e = getenv("SC_TERRAIN_REPEAT"); repeat = e ? atoi(e) : 1; }
        for (int k = 1; k < repeat; k++) {
            glDisable(GL_ALPHA_TEST);
            chunks_draw_layer(LAYER_SOLID, cx, cy, cz, &fr);
            glEnable(GL_ALPHA_TEST);
            chunks_draw_layer(LAYER_CUTOUT_MIPPED, cx, cy, cz, &fr);
            models_atlas_no_mipmap();
            chunks_draw_layer(LAYER_CUTOUT, cx, cy, cz, &fr);
            models_restore_atlas_filter();
        }
    }
    if (prof_sync) glFinish();
    double t3 = plat_time();
    static int prof_quads[3];
    prof_quads[0] += quads - qm - qc; prof_quads[1] += qm; prof_quads[2] += qc;
    prof[0] += t1 - t0; prof[1] += t2 - t1; prof[2] += t2b - t2; prof[3] += t3 - t2b;
    gpt_mark("terrain");
    frame_flush(2);
    glShadeModel(GL_FLAT);
    glAlphaFunc(GL_GREATER, 0.1f);
    double t4 = plat_time();
    /* rendering (rnd): RenderGlobal.renderEntities draws the entities (items, falling blocks and TNT included) before
     * the tile entities */
    prof_end_start("entities");
    render_world_entities(w, p, partial, &fr);
    if (g_portal_ghosts_hook) g_portal_ghosts_hook(partial);   /* what is half through a portal, on its other side */
    render_tile_entities(w, p, partial, &fr);
    if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_TILES, partial, 0, 0);   /* the mods' tile renderers */
    if (g_portal_composite_hook) g_portal_composite_hook(partial);   /* the portals' views, in their outlines */
    if (profiling) {
        if (prof_sync) glFinish();
        prof[4] += plat_time() - t4;
        if (++prof_frames % 20 == 0) {
            log_info("profile/frame ms: update %.1f solid %.1f (%dq) leaves %.1f (%dq) cutout %.1f (%dq) entities %.1f "
                     "sky+clouds %.1f rest+swap %.1f ticks %.1f",
                     prof[0] * 50, prof[1] * 50, prof_quads[0] / 20, prof[2] * 50, prof_quads[1] / 20,
                     prof[3] * 50, prof_quads[2] / 20, prof[4] * 50, prof[5] * 50,
                     (g_prof_frame - prof[0] - prof[1] - prof[2] - prof[3] - prof[4] - prof[5]) * 50,
                     g_prof_ticks * 50);
            g_prof_frame = 0;
            g_prof_ticks = 0;
            memset(prof, 0, sizeof prof);
            memset(prof_quads, 0, sizeof prof_quads);
        }
    }
    gpt_mark("entities");
    frame_flush(4);
    if (g->hit.type == HIT_BLOCK && !g_options.hide_gui && !remote) {
        glDisable(GL_ALPHA_TEST);
        rw_draw_selection(w, p, &g->hit, partial);
        glEnable(GL_ALPHA_TEST);
    }
    if (!remote) rw_render_debug(w, p, partial);   /* rendering (rnd): DebugRenderer.renderDebug (F3+G chunk borders) */
    prof_end_start("destroyProgress");
    render_block_damage(g, partial);
    rw_setup_fog(w, p, 0, partial);
    prof_end_start("particles");
    particles_render(w, p, partial);
    prof_end_start("weather");
    render_weather(g, partial);
    render_world_border(g, partial);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.1f);
    glDepthMask(GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glShadeModel(GL_SMOOTH);
    gpt_mark("particles");
    frame_flush(8);
    prof_end_start("translucent");
    quads += chunks_draw_layer(LAYER_TRANSLUCENT, cx, cy, cz, &fr);
    gpt_mark("translucent");
    frame_flush(16);
    glShadeModel(GL_FLAT);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_FOG);
    prof_end_start("clouds");
    rw_render_clouds_check(w, p, partial, g->display_width, g->display_height, 1);
    /* ForgeHooksClient.dispatchRenderLast: RenderWorldLastEvent, sc.render.world */
    if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_WORLD, partial, 0, 0);
    if (remote) return;               /* a portal's view: no hand, and the frame's counts are the main view's */
    g->debug_fps_quads = quads;
    glx_clear(GL_DEPTH_BUFFER_BIT);   /* render_gl.h: the depth as a quad */
    prof_end_start("hand");
    render_hand(g, partial);
    gpt_mark("hand");
    frame_flush(32);
}

/* EntityRenderer.renderWorld: the lightmap, then one pass, or with "3D Anaglyph" a cyan pass (green and blue written)
 * and a red one, each from its own eye; the colour mask is left without alpha, as vanilla leaves it */
static void render_world(Game *g, float partial) {
    /* rendering (rnd): EntityRenderer.renderWorld -> updateLightmap on the first frame after a tick */
    prof_start("lightTex");       /* the Shift+F3 sections of EntityRenderer.renderWorld / renderWorldPass */
    if (rw_lightmap_update_needed()) chunks_set_lightmap(rw_update_lightmap(g->world, g->player, partial));
    prof_end();
    prof_start("center");
    if (g_options.anaglyph) {
        rw_set_anaglyph_pass(0);   /* anaglyphField = 0 */
        glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_FALSE);
        render_world_pass(g, partial, 0);
        rw_set_anaglyph_pass(1);
        glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);
        render_world_pass(g, partial, 1);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    } else {
        rw_set_anaglyph_pass(2);
        render_world_pass(g, partial, 2);
    }
    prof_end();
}

static void create_world_icon(Game *g);

/* UltraFPS "Render Scale" (ultrafps.h): the world pass drew into the bottom-left sw x sh of the back buffer; copy
 * that into a texture and draw it back over the whole window, filtered. OpenGL 1.1 throughout - glCopyTexSubImage2D
 * and one textured quad - so it works on every driver the client runs on; the texture is a power of two so that no
 * NPOT support is needed. What follows (outlines, the view entity's shader, the GUI) draws at full size on top. */
static void ultra_upscale(int sw, int sh, int w, int h) {
    static GLuint tex;
    static int tw, th;
    if (!tex) glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (tw < sw || th < sh) {
        tw = th = 1;
        while (tw < sw) tw <<= 1;
        while (th < sh) th <<= 1;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, tw, th, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, sw, sh);
    glPushAttrib(GL_ENABLE_BIT | GL_VIEWPORT_BIT | GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT);
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    float u = (float)sw / (float)tw, v = (float)sh / (float)th;
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex2f(-1.0f, -1.0f);
    glTexCoord2f(u, 0.0f);    glVertex2f(1.0f, -1.0f);
    glTexCoord2f(u, v);       glVertex2f(1.0f, 1.0f);
    glTexCoord2f(0.0f, v);    glVertex2f(-1.0f, 1.0f);
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopAttrib();
    glViewport(0, 0, w, h);   /* the attribute stack held the world pass's smaller viewport: the rest is full size */
}

static void render_frame_inner(Game *g, float partial);
/* Minecraft.runGameLoop: FMLCommonHandler.onRenderTickStart, EntityRenderer.updateCameraAndRender, onRenderTickEnd
 * ([luaevents]: the Lua mods' RenderTickEvent; the Forge layer posts its own from its drawing passes) */
static void render_frame(Game *g, float partial) {
    mods_event_render_tick(0, partial);
    render_frame_inner(g, partial);
    mods_event_render_tick(1, partial);
}

static void render_frame_inner(Game *g, float partial) {
    glViewport(0, 0, g->display_width, g->display_height);
    g_anaglyph_enable = g_options.anaglyph;   /* EntityRenderer.updateCameraAndRender: anaglyphEnable */
    if (g->world && g->player) {
        prof_start("mouse");         /* the Shift+F3 sections of EntityRenderer.updateCameraAndRender */
        if (g->in_game_has_focus && !g->screen) {
            int dx, dy;
            plat_mouse_delta(&dx, &dy);
            tutorial_handle_mouse(dx, dy);   /* [gui] EntityRenderer.updateCameraAndRender */
            float f = g_options.mouse_sensitivity * 0.6f + 0.2f;
            float f1 = f * f * f * 8.0f;
            float yaw = (float)dx * f1, pitch = (float)dy * f1;
            if (camera_smooth()) {
                /* the filtered turn of the last tick, by the share of it this frame covers */
                g_cam_yaw_acc += yaw;
                g_cam_pitch_acc += pitch;
                float f4 = partial - g_cam_partial;
                g_cam_partial = partial;
                yaw = g_cam_fx * f4;
                pitch = g_cam_fy * f4;
            } else {
                g_cam_yaw_acc = g_cam_pitch_acc = 0.0f;
            }
            pitch *= g_options.invert_mouse ? -1.0f : 1.0f;
            Entity *e = &g->player->e;
            float op = e->rotationPitch, oy = e->rotationYaw;
            e->rotationYaw = (float)((double)e->rotationYaw + (double)yaw * 0.15);
            e->rotationPitch = (float)((double)e->rotationPitch + (double)pitch * 0.15);
            e->rotationPitch = clampf(e->rotationPitch, -90.0f, 90.0f);
            e->prevRotationPitch += e->rotationPitch - op;
            e->prevRotationYaw += e->rotationYaw - oy;
            if (e->riding) entity_apply_orientation(e->riding, e);   /* [entities] Entity.turn: applyOrientationToEntity */
        }
        prof_end_start("level");
        {   /* rendering (rnd): SPacketCamera sets the view entity as it comes (setRenderViewEntity), so a mod's own
             * setRenderViewEntity holds until the server sends another [fgmisc] */
            static int camera_seen = -1;
            if (!net_active()) camera_seen = -1;
            else if (g_net.camera_entity_id != camera_seen) {
                camera_seen = g_net.camera_entity_id;
                rw_set_view_entity(camera_seen);
            }
        }
        prof_start("pick");
        update_mouse_over(g, partial);
        prof_end();
        post_view_entity(rw_view_entity(g->player));   /* rendering (rnd): setRenderViewEntity -> loadEntityShader */
        /* UltraFPS "Render Scale": the world pass sees a smaller window (its viewport, projection and the outline
         * targets all follow display_width/height), then ultra_upscale fills the real one */
        int scale = ultra_render_scale(), full_w = g->display_width, full_h = g->display_height;
        if (scale < 100) {
            g->display_width = full_w * scale / 100 > 0 ? full_w * scale / 100 : 1;
            g->display_height = full_h * scale / 100 > 0 ? full_h * scale / 100 : 1;
        }
        render_world(g, partial);
        if (scale < 100) {
            int sw = g->display_width, sh = g->display_height;
            g->display_width = full_w;
            g->display_height = full_h;
            ultra_upscale(sw, sh, full_w, full_h);
        }
        /* EntityRenderer.updateCameraAndRender takes the world icon here, between renderWorld and the first
         * setupOverlayRendering, so it holds the world alone and not the crosshair, hotbar or chat. */
        create_world_icon(g);
        /* rendering (rnd): EntityRenderer.updateCameraAndRender - with shaders, renderEntityOutlineFramebuffer and then
         * the view entity's ShaderGroup, before the GUI */
        render_entity_outline_overlay(g->display_width, g->display_height);
        post_apply(g->display_width, g->display_height, partial);
        fph_mark(FPH_WORLD);
        prof_end_start("gui");
        gui_begin_2d(g);
        /* rendering (rnd): EntityRenderer.renderItemActivation comes before GuiIngame.renderGameOverlay, and
         * EntityRenderer.updateCameraAndRender guards the two together with
         *     if (!this.mc.gameSettings.hideGUI || this.mc.currentScreen != null)
         * so F1 suppresses the whole overlay, not merely the hotbar. That matters beyond tidiness: the vignette,
         * the pumpkin blur and the portal swirl are all inside renderGameOverlay, so with F1 held down vanilla
         * draws none of them. Drawing the vignette anyway darkened the edges of every F1 screenshot, which is
         * exactly how a parity capture gets compared against a frame vanilla never produces. */
        if (!g_options.hide_gui || g->screen) {
            rw_render_item_activation(g->scaled_width, g->scaled_height, partial);
            /* [luaevents] GuiIngameForge.renderGameOverlay's pre(ALL) / post(ALL) for the Lua mods, the player list
             * between them as GuiIngameForge draws it (hud_draw asks before each of its own parts) */
            int sw = g->scaled_width, sh = g->scaled_height;
            if (mods_event_render_overlay(HUD_EL_ALL, 0, partial, sw, sh)) {
                hud_draw(g, partial);   /* (the portal swirl is GuiIngame.renderPortal's, drawn once, in there) */   /* GuiIngame.renderGameOverlay, the boss bars and the sidebar included */
                if (key_is_down(&g_options, KB_PLAYERLIST) && mods_event_render_overlay(HUD_EL_PLAYER_LIST, 0, partial, sw, sh)) {
                    net_tab_overlay_draw(g);
                    mods_event_render_overlay(HUD_EL_PLAYER_LIST, 1, partial, sw, sh);
                }
                mods_event_render_overlay(HUD_EL_ALL, 1, partial, sw, sh);
            }
            /* RenderGameOverlayEvent.Post(ALL), sc.render.hud */
            if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_HUD, partial, g->scaled_width, g->scaled_height);
        }
        prof_end();
    } else {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    if (g->screen) {
        gui_begin_2d_keep_depth(g);   /* the clear is the one below, vanilla's (gui.c: a second would change nothing) */
        int mx, my;
        if (!game_script_mouse(&mx, &my)) plat_get_mouse(&mx, &my);
        glx_clear(GL_DEPTH_BUFFER_BIT);   /* render_gl.h: the depth as a quad */
        /* EntityRenderer.updateCameraAndRender: currentScreen.drawScreen(x, y, Minecraft.getTickLength()) - the frame's
         * length in ticks, not the interpolation fraction the world is drawn at */
        /* [luaevents] ForgeHooksClient.drawScreen: DrawScreenEvent.Pre, which a Lua handler may cancel */
        if (!mods_active() || mods_event_gui_draw_pre(g->screen->cls->name, mx / g->scale_factor, my / g->scale_factor, g->tick_length))
            g->screen->cls->draw(g->screen, g, mx / g->scale_factor, my / g->scale_factor, g->tick_length);
        if (g->screen) screen_event(g, GSE_DRAW, mx / g->scale_factor, my / g->scale_factor, 0, g->tick_length);
    }
    prof_end_start("toasts");   /* root.toasts, after root.gameRenderer (the game loop ends it) */
    if (g->world && g->player) {
        /* GuiToast.drawToast sets up and clears nothing. The depth clear is left out here too (gui.c, "guiclear"):
         * every toast is drawn translated to z 500 and over, nearer than anything the HUD or a vanilla screen writes
         * depth for (items at 150, the one on the cursor at 200), so no depth test of a toast's can fail on what
         * is there instead of on the cleared buffer. A mod's screen may draw anywhere: with mods it clears. */
        if (g_hud_overlay_hook) gui_begin_2d(g);
        else gui_begin_2d_keep_depth(g);
        toasts_draw(g, partial);
    }
}

void game_screenshot(Game *g) {
    int w = g->display_width, h = g->display_height;
    uint8_t *px = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    uint8_t *flip = xmalloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    char dir[1200], path[1300], stamp[64], name[96];
    snprintf(dir, sizeof dir, "%s/screenshots", g->game_dir);
    dir_create(dir);
    time_t t = time(NULL);
    strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", util_localtime(&t, &(struct tm){0}));
    /* [gui] ScreenShotHelper.getTimestampedPNGFileForDirectory: the first free "<stamp>[_n].png" */
    for (int i = 1;; i++) {
        if (i == 1) snprintf(name, sizeof name, "%s.png", stamp);
        else snprintf(name, sizeof name, "%s_%d.png", stamp, i);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!file_exists(path)) break;
    }
    /* [luaevents] ScreenShotHelper.saveScreenshot's ScreenshotEvent: a handler may cancel it (its message is said
     * instead), name another file, or give the message said after it was written */
    char *mod_file = NULL, *mod_msg = NULL;
    if (!mods_event_screenshot_image(path, flip, w, h, &mod_file, &mod_msg)) {   /* [luagui] with the image */
        if (mod_msg) game_chat(g, "%s", mod_msg);
        free(mod_file); free(mod_msg); free(px); free(flip);
        return;
    }
    if (mod_file) {
        snprintf(path, sizeof path, "%s", mod_file);
        const char *slash = strrchr(path, '/');
        snprintf(name, sizeof name, "%s", slash ? slash + 1 : path);
        free(mod_file);
    }
    int written = png_write(path, flip, w, h);
    if (written && mod_msg) {
        game_chat(g, "%s", mod_msg);   /* ScreenshotEvent.getResultMessage */
    } else if (written) {
        /* TextComponentString(file name) underlined with ClickEvent(OPEN_FILE, absolute path) */
        char link[160], msg[512];
        snprintf(link, sizeof link, "\xC2\xA7n%s\xC2\xA7r", name);
        snprintf(msg, sizeof msg, "%s", i18n_fmt("screenshot.success", link));
        game_chat(g, "%s", msg);
        const char *at = strstr(msg, link);
        if (at) {
            NetTextEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.start = (int)(at - msg);
            ev.end = ev.start + (int)strlen(link);
            ev.click = NET_CLICK_OPEN_FILE;
            snprintf(ev.value, sizeof ev.value, "%s", path);
            chat_add_events(msg, &ev, 1);
        }
    } else {
        game_chat(g, "%s", i18n_fmt("screenshot.failure", "write error"));
    }
    free(mod_msg);
    free(px);
    free(flip);
}

/* ------------------------------------------------------------------ input scripts (automated testing)
 * Lines: "<frame> key <KEYCODE>" | "<frame> keyup <KEYCODE>" | "<frame> down <button>" | "<frame> up <button>" |
 *        "<frame> char <codepoint>" | "<frame> look <yaw> <pitch>" | "<frame> cmd /..." | "<frame> shot <file.png>" |
 *        "<frame> mouse <x> <y>" (window pixels) | "<frame> quit"
 *        developer ops: "wheel <n>", "cheats <0|1>", "pickup <item id>", "sound <event> <dx> <dz>",
 *        "open credits|cmd|struct|cart <x y z>|structhit|carthit|error" (see tests/scripts) */
typedef struct { int frame; char op[16]; char arg[256]; } ScriptLine;
static ScriptLine *script;
static int script_count, script_pos;
static int script_mouse_x = -1, script_mouse_y = -1;

static void script_load(const char *path) {
    size_t n;
    char *text = (char *)file_read(path, &n);
    if (!text) { log_warn("cannot read script %s", path); return; }
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        ScriptLine l = {0};
        if (sscanf(line, "%d %15s %255[^\n]", &l.frame, l.op, l.arg) < 2) continue;
        script = xrealloc(script, sizeof(ScriptLine) * (size_t)(script_count + 1));
        script[script_count++] = l;
    }
    free(text);
}

/* The directory the game was started from. The game runs in its game directory (main, as the vanilla launcher
 * starts it there), and a path given on the command line or in a --script is the user's, relative to where they
 * were: it is resolved against this. */
static char g_launch_dir[1200];

/* path, made absolute in place against the current directory (it is left as it is when that cannot be done) */
static void path_make_absolute(char *path, size_t n) {
#ifdef _WIN32
    char buf[1200];
    if (!_fullpath(buf, path, sizeof buf)) return;
    for (char *q = buf; *q; q++) if (*q == '\\') *q = '/';
    snprintf(path, n, "%s", buf);
#else
    char buf[PATH_MAX];
    if (!realpath(path, buf)) return;
    snprintf(path, n, "%s", buf);
#endif
}

static int path_is_absolute(const char *p) {
    return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':');
}

/* a user's path (a script's "shot", --screenshot), relative to where the game was started */
static const char *launch_path(const char *path, char *buf, size_t n) {
    if (!path || !path[0] || path_is_absolute(path) || !g_launch_dir[0]) return path;
    snprintf(buf, n, "%s/%s", g_launch_dir, path);
    return buf;
}

static void take_screenshot_to(Game *g, const char *path) {
    char at[1500];
    path = launch_path(path, at, sizeof at);
    int w = g->display_width, h = g->display_height;
    uint8_t *px = xmalloc((size_t)w * h * 4), *flip = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    png_write(path, flip, w, h);
    free(px);
    free(flip);
}

/* EntityRenderer.updateCameraAndRender: in single player, at most once a second, EntityRenderer.createWorldIcon
 * takes a screenshot, centre-crops it to a square, scales that to 64x64 and writes it to
 * MinecraftServer.getWorldIconFile() (<savedir>/icon.png) - but only once the world is actually drawn
 * (renderedChunks > 10 && hasNoChunkUpdates) and only while isWorldIconSet() is still false.
 * "Single player" is Minecraft.isSingleplayer - an integrated server is running - and the file is that server's:
 * the client's own world is a WorldClient with no save directory (single player is a split session, server.h),
 * so asking it, as this once did, never wrote an icon for any world made since the split. */
static void create_world_icon(Game *g) {
    static double last_attempt;
    if (!g->world || !server_is_split() || !g_server.world_dir[0]) return;
    double now = plat_time();
    if (now - last_attempt < 1.0) return;
    last_attempt = now;
    char path[1200];
    snprintf(path, sizeof path, "%s/icon.png", g_server.world_dir);   /* MinecraftServer.getWorldIconFile */
    if (file_exists(path)) return;                      /* MinecraftServer.isWorldIconSet */
    ChunkStats cs;
    chunks_stats(&cs);
    if (cs.sections_visible <= 10 || cs.sections_built_last != 0) return;
    int w = g->display_width, h = g->display_height;
    if (w <= 0 || h <= 0) return;
    uint8_t *px = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    int side = w < h ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;
    uint8_t *ico = xmalloc(64 * 64 * 4);
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            int sx = ox + x * side / 64;
            int sy = oy + (63 - y) * side / 64;         /* glReadPixels reads bottom-up */
            const uint8_t *s = px + ((size_t)sy * (size_t)w + (size_t)sx) * 4;
            uint8_t *d = ico + ((size_t)y * 64 + (size_t)x) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
        }
    }
    if (!png_write(path, ico, 64, 64)) log_warn("Couldn't save auto screenshot");
    free(ico);
    free(px);
}

/* The script op "settle": hold the script until the world is actually on screen. A script's frames advance with
 * the frame counter, not with the world, so on a loaded machine a shot can be taken while the terrain is still
 * being generated - the frame renders sky, HUD and the held item and nothing else, which reads as a rendering bug
 * and has been reported as one more than once. Waiting for a stable number of visible sections removes that whole
 * class of false result. */
static int script_settle_sections = -1;   /* sections wanted, -1 = not waiting */
static int script_settle_deadline;        /* frame at which to give up */
static int script_settle_stable;          /* consecutive checks with the visible count unchanged */
static int script_settle_last = -1;       /* the previous check's visible-section count */
static int script_settle_started;         /* the frame the wait began on */
static double script_settle_t0;           /* and the wall-clock time, for the log line: a turn's pop-in is timed so */
static int script_frame_shift;            /* how far the waits have pushed the rest of the script */

/* The script op "wait <seconds>": hold the script for that much wall-clock time. A script's own unit is frames,
 * which is exactly the wrong unit for a measurement - a faster build reaches frame 14000 sooner and so measures a
 * shorter stretch of world - so every timed arm of a comparison is bounded with this instead, and the arms then
 * cover the same seconds of the same travel whatever their frame rate. */
static double script_wait_until;          /* plat_time to resume at, 0 = not waiting */
static int script_wait_started;           /* the frame the wait began on */

static int script_waiting(int frame) {
    if (script_wait_until == 0.0) return 0;
    if (plat_time() < script_wait_until) return 1;
    script_wait_until = 0.0;
    script_frame_shift += frame - script_wait_started;   /* the rest of the script keeps its own spacing */
    return 0;
}

static int script_settling(int frame) {
    if (script_settle_sections < 0) return 0;
    ChunkStats cs;
    chunks_stats(&cs);
    /* "stopped changing" rather than "nothing built this second": the software rasteriser runs at a few frames
     * a second, so a large world always has a build in flight and a zero-builds test would never come true. */
    if (cs.sections_visible >= script_settle_sections && cs.sections_visible == script_settle_last) script_settle_stable++;
    else script_settle_stable = 0;
    script_settle_last = cs.sections_visible;
    if (script_settle_stable >= 3) {
        log_info("script: world settled at frame %d (%d sections visible) after %.3f s", frame, cs.sections_visible,
                 plat_time() - script_settle_t0);
        script_settle_sections = -1;
        script_frame_shift += frame - script_settle_started;   /* the rest of the script keeps its own spacing */
        return 0;
    }
    if (frame >= script_settle_deadline) {
        log_warn("script: settle gave up at frame %d (%d sections visible, wanted %d) - the run continues, but a "
                 "screenshot now may show an unfinished world", frame, cs.sections_visible, script_settle_sections);
        script_settle_sections = -1;
        script_frame_shift += frame - script_settle_started;
        return 0;
    }
    return 1;
}

/* Ops that do nothing without a world open. A script's frames are counted, and opening a world takes wall time,
 * so on a fast build (headless runs at a thousand frames a second) "5 cheats 1" and "6 cmd gamemode 3" can both
 * fire before the world exists - and used to be dropped in silence, leaving the run in the wrong game mode at the
 * wrong place while every later op succeeded. The script now waits for the world instead, and says so if it never
 * arrives rather than going on to photograph the wrong thing. */
static int op_needs_world(const char *op) {
    return !strcmp(op, "cmd") || !strcmp(op, "cheats") || !strcmp(op, "pickup") || !strcmp(op, "sound") ||
           !strcmp(op, "settle") || !strcmp(op, "look") || !strcmp(op, "key") || !strcmp(op, "keyup");
}

static int script_world_wait_started = -1;   /* the frame the wait began on, -1 = not waiting */

/* [fgmisc] a --script input op as the window delivers one: through LWJGL's queues while the Forge layer keeps them
 * (g_forge_input_hook), so a mod's handler reads it as Keyboard's / Mouse's current event */
static void script_event(Game *g, Event *ev) {
    if (g_forge_input_hook) {
        g_forge_input_hook(g, ev, 0);
        if (!g_forge_input_hook(g, ev, 1)) return;
    }
    handle_event(g, ev);
}

/* The first-run screen's part of a script (gui_fetch.c, FetchScreenHooks.script_op): the "fetch" lines at its head,
 * whose frame numbers count that screen's frames - it is over before the game's first frame, where the rest of the
 * script starts counting. "fetch shot <file>" is taken here; every other one is the screen's to carry out. */
static int script_fetch_op(Game *g, int frame, char *arg, size_t n) {
    for (;;) {
        if (!script_count) return 0;
        ScriptLine *l = script_pos < script_count ? &script[script_pos] : NULL;
        if (!l || strcmp(l->op, "fetch")) return -1;
        if (l->frame > frame) return 0;
        script_pos++;
        log_info("script fetch frame %d: %s", frame, l->arg);
        if (!strncmp(l->arg, "shot ", 5)) { take_screenshot_to(g, l->arg + 5); continue; }
        snprintf(arg, n, "%s", l->arg);
        return 1;
    }
}

static void script_run(Game *g, int frame) {
    if (script_waiting(frame)) return;
    if (script_settling(frame)) return;
    while (script_pos < script_count && script[script_pos].frame + script_frame_shift <= frame) {
        ScriptLine *l = &script[script_pos];
        if (!g->world && op_needs_world(l->op)) {
            if (script_world_wait_started < 0) script_world_wait_started = frame;
            if (frame - script_world_wait_started < 6000) return;    /* hold the script, keep the op */
            log_warn("script: no world opened after %d frames, running \"%s %s\" anyway - it will do nothing",
                     frame - script_world_wait_started, l->op, l->arg);
        }
        if (script_world_wait_started >= 0) {
            script_frame_shift += frame - script_world_wait_started;   /* later ops keep their spacing */
            log_info("script: world open at frame %d, resuming", frame);
            script_world_wait_started = -1;
        }
        script_pos++;
        log_info("script frame %d: %s %s", frame, l->op, l->arg);
        Event ev;
        memset(&ev, 0, sizeof ev);
        int mx = script_mouse_x >= 0 ? script_mouse_x : g->display_width / 2;
        int my = script_mouse_y >= 0 ? script_mouse_y : g->display_height / 2;
        /* key / keyup also hold the key for the F3 combos' modifier checks (Shift+F3, Alt+F3, F3+C) */
        if (!strcmp(l->op, "wait")) {     /* wait <seconds>: hold the script for that much wall-clock time */
            double secs = atof(l->arg);
            if (secs > 0.0) {
                script_wait_until = plat_time() + secs;
                script_wait_started = frame;
                if (script_waiting(frame)) return;
            }
        }
        else if (!strcmp(l->op, "settle")) {   /* settle [sections] [timeout frames]: wait for the world to be drawn */
            int need = 1, timeout = 3000;
            sscanf(l->arg, "%d %d", &need, &timeout);
            script_settle_sections = need > 0 ? need : 1;
            script_settle_deadline = frame + (timeout > 0 ? timeout : 3000);
            script_settle_stable = 0;
            script_settle_last = -1;
            script_settle_started = frame;
            script_settle_t0 = plat_time();
            if (script_settling(frame)) return;
        }
        else if (!strcmp(l->op, "key")) {
            ev.type = EV_KEY_DOWN; ev.key = atoi(l->arg);
            if (ev.key > 0 && ev.key < 256) script_keys_held[ev.key] = 1;
            script_event(g, &ev);
        }
        else if (!strcmp(l->op, "keyup")) {
            ev.type = EV_KEY_UP; ev.key = atoi(l->arg);
            if (ev.key > 0 && ev.key < 256) script_keys_held[ev.key] = 0;
            script_event(g, &ev);
        }
        else if (!strcmp(l->op, "f3")) {   /* rendering (rnd): "f3 <KEYCODE>" = the key with F3 held (F3+G, F3+B) */
            ev.type = EV_KEY_DOWN; ev.key = atoi(l->arg);
            script_f3_held = 1; handle_event(g, &ev); script_f3_held = 0;
            ev.type = EV_KEY_UP; handle_event(g, &ev);
        }
        else if (!strcmp(l->op, "char")) { ev.type = EV_CHAR; ev.chr = (uint32_t)atoi(l->arg); script_event(g, &ev); }
        else if (!strcmp(l->op, "down")) { ev.type = EV_MOUSE_DOWN; ev.key = atoi(l->arg); if (ev.key >= 0 && ev.key < 8) script_buttons_held[ev.key] = 1; ev.x = mx; ev.y = my; if (!g->screen) g->in_game_has_focus = 1; script_event(g, &ev); }   /* a screen's click is its own: forcing focus under one would let a click that closes it fall through to the world, which setIngameFocus's leftClickCounter prevents */
        else if (!strcmp(l->op, "up")) { ev.type = EV_MOUSE_UP; ev.key = atoi(l->arg); if (ev.key >= 0 && ev.key < 8) script_buttons_held[ev.key] = 0; ev.x = mx; ev.y = my; script_event(g, &ev); }
        else if (!strcmp(l->op, "mouse")) { sscanf(l->arg, "%d %d", &script_mouse_x, &script_mouse_y); }
        else if (!strcmp(l->op, "look") && g->player) {
            float yaw, pitch;
            if (sscanf(l->arg, "%f %f", &yaw, &pitch) == 2) {
                g->player->e.rotationYaw = g->player->e.prevRotationYaw = yaw;
                g->player->e.rotationPitch = g->player->e.prevRotationPitch = pitch;
            }
        }
        else if (!strcmp(l->op, "cmd")) run_command_as_operator(g, l->arg);
        else if (!strcmp(l->op, "shot")) take_screenshot_to(g, l->arg);
        else if (!strcmp(l->op, "quit")) g->running = 0;
        /* the first-run screen's (script_fetch_op): it was not shown, or it is over */
        else if (!strcmp(l->op, "fetch")) log_warn("script: fetch %s: the first-run screen is not open", l->arg);
        /* "leave": Save and Quit to Title; "join NAME": open the save NAME as the world list's Play button does -
         * together they repeat a session from the main menu, for the leak checks of the manual's ch. 16 */
        else if (!strcmp(l->op, "leave")) { if (g->world) game_leave_world(g); }
        else if (!strcmp(l->op, "join")) game_request_launch(l->arg, NULL, NULL);
        else if (!strcmp(l->op, "vis")) {     /* vis [label]: the visible-section count now (a turn's pop-in) */
            ChunkStats cs;
            chunks_stats(&cs);
            log_info("vis %s: %d sections visible of %d", l->arg, cs.sections_visible, cs.sections_total);
        }
        else if (!strcmp(l->op, "mem")) {     /* mem [label]: the process's memory now, for before/after comparisons */
            int64_t ws, peak, priv;
            util_process_memory(&ws, &peak, &priv);
            log_info("mem %s: resident %.1f MB, peak %.1f MB, committed %.1f MB", l->arg, ws / 1048576.0,
                     peak / 1048576.0, priv / 1048576.0);
            long long cpu[LAYER_COUNT], gpu, gpu_alloc;
            chunks_mesh_bytes(cpu, &gpu, &gpu_alloc);
            log_info("mem %s: section meshes on the CPU %.1f / %.1f / %.1f / %.1f MB (solid, mipped, cutout, translucent), "
                     "%.1f MB of vertices in %.1f MB of region buffers", l->arg, cpu[0] / 1048576.0, cpu[1] / 1048576.0,
                     cpu[2] / 1048576.0, cpu[3] / 1048576.0, gpu / 1048576.0, gpu_alloc / 1048576.0);
            int parked;
            long long parked_bytes;
            chunks_parked(&parked, &parked_bytes);
            if (parked || memp_get() != MEMP_BALANCED)   /* memprofile.h */
                log_info("mem %s: memory profile %s, %d parked columns (%.1f MB of meshes, counted in the above); the "
                         "machine has %.0f MB available, the margin is %.0f MB; the GPU has %.0f MB free (-1: not said)", l->arg,
                         memp_name(memp_get()), parked, parked_bytes / 1048576.0, memp_avail_bytes() / 1048576.0,
                         memp_margin_bytes() / 1048576.0, chunks_gpu_free() < 0 ? -1.0 : chunks_gpu_free() / 1048576.0);
            long long snd_bytes;
            int plays, cold, decodes;
            double decode_s;
            sound_cache_stats(&snd_bytes, &plays, &cold, &decodes, &decode_s);
            log_info("mem %s: decoded sounds %.1f MB; %d plays, %d of them waiting for the decode; %d decodes, %.1f ms "
                     "each", l->arg, snd_bytes / 1048576.0, plays, cold, decodes, decodes ? decode_s / decodes * 1e3 : 0.0);
            if (memp_trim_heap()) {   /* what the low profile's heap trim gives back, measured here and now */
                memp_heap_trim_now();
                int64_t ws2, peak2, priv2;
                util_process_memory(&ws2, &peak2, &priv2);
                log_info("mem %s: after trimming the heap: resident %.1f MB, committed %.1f MB", l->arg, ws2 / 1048576.0,
                         priv2 / 1048576.0);
            }
            if (g->world) {   /* the client's chunk store (the integrated server holds its own copy as well) */
                int chunks = 0, sections = 0;
                for (int h = 0; h < g->world->chunk_hash_cap; h++)
                    for (Chunk *c = g->world->chunk_hash[h]; c; c = c->hash_next, chunks++)
                        for (int s = 0; s < CHUNK_SECTIONS; s++) sections += c->sections[s] != NULL;
                log_info("mem %s: client world %d chunks, %d sections (%.1f MB of block and light arrays)", l->arg,
                         chunks, sections, sections * (double)sizeof(ChunkSection) / 1048576.0);
            }
            if (mods_count() > 0) log_info("mem %s: Lua heap %.1f MB", l->arg, modlua_memory_kb() / 1024.0);
            {   /* a mod's horizon (render_lod.h) */
                LodStats ls;
                lod_stats(&ls);
                if (ls.tiles)
                    log_info("mem %s: horizon: %d tiles, %d meshed, %d pending, %d cells drawn, %.1f MB GPU, %.1f MB CPU, "
                             "mesh %.2f ms a tile; samples: %d client chunks, %d saved chunks, %d generator points, "
                             "%d sampler points; %.2f ms a frame taking tiles in, %.2f ms drawing", l->arg, ls.tiles,
                             ls.tiles_meshed, ls.tiles_pending, ls.cells_drawn, ls.gpu_bytes / 1048576.0,
                             ls.cpu_bytes / 1048576.0, ls.mesh_ms, ls.samples_client, ls.samples_region,
                             ls.samples_generator, ls.samples_lua, ls.frame_ms, ls.draw_ms);
            }
            if (chunks_far_active()) {   /* a mod's render distance past 32 (render_lod.h) */
                ChunksFarStats fs;
                chunks_far_stats(&fs);
                World *sw = server_overworld();
                log_info("mem %s: far ring: render columns %d near / %d far, built sections %d / %d (%d reduced), "
                         "vertices %.1f / %.1f MB; last far walk %d sections, %.1f ms; %d columns freed; integrated "
                         "server %d chunks", l->arg, fs.columns[0], fs.columns[1], fs.built[0], fs.built[1], fs.lite,
                         fs.vertex_bytes[0] / 1048576.0, fs.vertex_bytes[1] / 1048576.0, fs.walk_entries, fs.walk_ms,
                         fs.freed, sw ? sw->chunk_count : -1);
                log_info("mem %s: far ring: %d built sections wholly below the surface, %.1f MB", l->arg, fs.buried,
                         fs.buried_bytes / 1048576.0);
            }
#ifdef SC_MEMTRACK
            memtrack_report(l->arg);
#endif
        }
        /* "freeze 1|0": hold the world still (ticks and the partial tick, as the pause menu does) without a screen
         * over it; "glpath NAME 1|0": switch one of the GL fast paths (render_gl.h) - together they draw one frame
         * both ways for a pixel comparison */
        else if (!strcmp(l->op, "freeze")) g_script_freeze = atoi(l->arg) != 0;
        else if (!strcmp(l->op, "glpath")) {
            char name[32] = "";
            int on = 1;
            if (sscanf(l->arg, "%31s %d", name, &on) < 1 || !glx_switch(name, on))
                log_warn("script: no GL path called \"%s\"", name);
        }
        else if (!strcmp(l->op, "stall")) {   /* stall <seconds>: block the client's thread, as a long frame would */
            double until = plat_time() + atof(l->arg);
            while (plat_time() < until) plat_sleep_ms(50);
        }
        else if (!strcmp(l->op, "wheel")) { ev.type = EV_MOUSE_WHEEL; ev.wheel = atoi(l->arg); script_event(g, &ev); }
        else if (!strcmp(l->op, "cheats") && g->world) {
            g->world->info.allow_commands = atoi(l->arg) != 0;
            server_set_allow_commands(atoi(l->arg) != 0);   /* the split world's real WorldInfo is the server's */
        }
        else if (!strcmp(l->op, "pickup") && g->player) {   /* gives 3 of an item id, as if picked up */
            ItemStack st = stack_make(atoi(l->arg), 3, 0);
            if (!player_add_item(g->player, &st)) stack_free(&st);
        }
        else if (!strcmp(l->op, "sound") && g->player) {    /* "sound <event> <dx> <dz>": a sound beside the player */
            char name[128] = "";
            float dx = 0.0f, dz = 0.0f;
            sscanf(l->arg, "%127s %f %f", name, &dx, &dz);
            sound_play_at(name, SC_NEUTRAL, (float)g->player->e.posX + dx, (float)g->player->e.posY, (float)g->player->e.posZ + dz, 1.0f, 1.0f);
        }
        else if (!strcmp(l->op, "open")) {                  /* opens a screen that has no key of its own */
            char what[32] = "";
            int a = 0, b = 0, c = 0;
            sscanf(l->arg, "%31s %d %d %d", what, &a, &b, &c);
            Screen *s = NULL;
            if (!strcmp(what, "credits")) s = screen_win_game(a, NULL);
            else if (!strcmp(what, "cmd")) s = screen_container(30, a, b, c);
            else if (!strcmp(what, "struct")) s = screen_container(31, a, b, c);
            else if (!strcmp(what, "structhit")) s = screen_container(31, g->hit.x, g->hit.y, g->hit.z);
            else if (!strcmp(what, "carthit") && g->hit.entity) s = screen_container(104, g->hit.entity->id, 0, 0);
            else if (!strcmp(what, "cart")) s = screen_container(104, a, b, c);
            else if (!strcmp(what, "error")) s = screen_error(i18n("selectWorld.unable_to_load"), "Test message");
            else if (!strcmp(what, "custompresets")) s = screen_customize_presets();   /* [gui] tests */
            else if (!strcmp(what, "sign")) s = screen_sign_editor(a, b, c);             /* [gui] tests */
            else if (!strcmp(what, "memoryerror")) s = screen_memory_error();            /* [gui] tests */
            else if (!strcmp(what, "demo")) s = screen_demo();                           /* [gui] tests */
            else if (!strcmp(what, "customize")) s = screen_customize_world("");          /* [gui] tests */
            else if (!strcmp(what, "ultrafps") && g_ultrafps) s = screen_ultrafps_settings(NULL);   /* ultrafps.h */
            if (s) game_display_screen(g, s);
        }
    }
}

int game_script_mouse(int *x, int *y) {
    if (script_mouse_x < 0) return 0;
    *x = script_mouse_x; *y = script_mouse_y;
    return 1;
}

/* SC_STREAMLOG=1: once a wall-clock second, how far the world has got. This is the responsiveness instrument -
 * the question it answers is "how long until the view is finished", which no frame-rate figure can answer, and it
 * is the one the travelling case is judged by. One line a second:
 *
 *   stream: t 12.0s fps 181 vis 2301/67600 built 31 chunks 4225 gen 8 (18.4ms) disk 0 (0.0ms) recv 8
 *           | provider 41ms/s (populate 22)
 *
 * t counts from the first frame drawn with a world open, vis/built are ChunkStats (the sections the visibility
 * walk reaches and the meshes swapped in this second), chunks is the client world's loaded count, gen/disk are
 * world.c's counters - chunks generated and chunks read off the region files in that second, with the wall time
 * each took - recv is the chunks the client took off the wire, and provider is the whole of world_get_chunk with
 * the part of it that is Chunk.populate beside it. A settled world reads "built 0" with vis and chunks unchanged;
 * the second that first happens is the time to a playable view.
 *
 * The provider figure is the one that says whether the chunk provider is the bottleneck: with the server on its
 * own thread it has 1000 ms of wall clock in every second, and a number far below that means the budget and not
 * the work is what is holding the world back. */
static void stream_log(Game *g) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("SC_STREAMLOG") != NULL;
    if (!enabled || !g->world) return;
    static double t0, window, cpu0;
    double now = plat_time();
    if (t0 == 0.0) { t0 = now; window = now; cpu0 = net_thread_cpu_seconds(); return; }
    if (now - window < 1.0) return;
    double cpu = net_thread_cpu_seconds(), client_cpu = (cpu - cpu0) / (now - window);
    cpu0 = cpu;
    window = now;
    ChunkStats cs;
    chunks_stats(&cs);
    int gen = 0, disk = 0;
    double gen_s = 0, disk_s = 0;
    world_stream_counters(&gen, &disk, &gen_s, &disk_s);
    double pop_s = 0, load_s = 0;
    world_stream_phases(&pop_s, &load_s);
    int nocol = 0, unbuilt = 0, inflight = 0, qdepth = 0;
    chunks_frontier(&nocol, &unbuilt, &inflight, &qdepth);
    log_info("stream: t %.2fs fps %d vis %d/%d built %d chunks %d gen %d (%.1fms) disk %d (%.1fms) recv %d "
             "| provider %.0fms/s (populate %.0f) | nocol %d unbuilt %d inflight %d q %d | client cpu %.0f ms/s",
             now - t0, g->fps, cs.sections_visible, cs.sections_total, g->debug_chunk_updates,
             g->world->chunk_count, gen, gen_s * 1e3, disk, disk_s * 1e3, world_stream_stub_count(),
             load_s * 1e3, pop_s * 1e3, nocol, unbuilt, inflight, qdepth, client_cpu * 1e3);
}

/* SC_FRAMELOG: once a second, the distribution of frame-to-frame intervals (what the eye sees, which an averaged
 * FPS counter hides) and the worst frame's chunk-renderer phases. SC_FRAMELOG=2 also logs every frame over twice
 * the median as it happens. */
static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
static void frame_log(double frame_start, double render, double swap) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("SC_FRAMELOG"); enabled = e ? atoi(e) ? atoi(e) : 1 : 0; }
    if (!enabled) return;
    static double prev = -1, t_window, dts[4096], rts[4096], worst_render, swap_sum;
    /* the chunk renderer's uploads (u_upload), translucent re-sort (list) and column drop summed over the window,
     * and the longest drop of any frame in it */
    static double upload_sum, list_sum, drop_sum, drop_max;
    static int n, uploads_sum;
    static ChunkTiming worst;
    ChunkTiming ct;
    chunks_timing(&ct);
    if (prev >= 0 && n < 4096) {
        double dt = frame_start - prev;
        rts[n] = render;
        swap_sum += swap;
        upload_sum += ct.u_upload;
        list_sum += ct.list;
        drop_sum += ct.u_drop;
        uploads_sum += ct.uploads;
        if (ct.u_drop > drop_max) drop_max = ct.u_drop;
        dts[n++] = dt;
        if (render > worst_render) { worst_render = render; worst = ct; }
        if (enabled >= 2 && n > 8) {
            static double med = 0.0;
            if (med > 0 && render + swap > med * 2.0)
                log_info("frame spike: render+swap %.2f ms (running mean %.2f): render %.2f swap %.2f | update %.2f (collect %.2f free %.2f "
                         "cols %.2f [drop %.2f x%d] scan %.2f queue %.2f) walk %.2f list %.2f draw %.2f uploads %d repack %d/%d",
                         (render + swap) * 1e3, med * 1e3, render * 1e3, swap * 1e3, ct.update * 1e3, ct.u_collect * 1e3,
                         ct.u_free * 1e3, ct.u_cols * 1e3, ct.u_drop * 1e3, ct.dropped, ct.u_scan * 1e3, ct.u_queue * 1e3, ct.walk * 1e3, ct.list * 1e3,
                         ct.draw * 1e3, ct.uploads, ct.repacks_cpu, ct.repacks);
            med = med > 0 ? med * 0.95 + (render + swap) * 0.05 : render + swap;
        }
    }
    prev = frame_start;
    if (t_window == 0) t_window = frame_start;
    if (frame_start - t_window >= 1.0 && n > 0) {
        qsort(dts, (size_t)n, sizeof(double), cmp_double);
        qsort(rts, (size_t)n, sizeof(double), cmp_double);
        double sum = 0, rsum = 0;
        for (int i = 0; i < n; i++) { sum += dts[i]; rsum += rts[i]; }
        int i99 = (n * 99) / 100 < n ? (n * 99) / 100 : n - 1;
        double p50 = dts[n / 2], p99 = dts[i99];
        int spikes = 0;
        for (int i = 0; i < n; i++) spikes += dts[i] > p50 * 2.0;
        /* ugl: the drawing thread's own CPU time per frame (GL submission and whatever the driver does on the
         * calling thread), which a machine shared with other work disturbs far less than the frame rate does */
        static double cpu_prev = -1.0;
        double cpu_now = net_thread_cpu_seconds();
        if (cpu_prev >= 0.0)
            log_info("framecpu: main thread %.3f ms/frame over %d frames, animated sprites %.3f ms/frame, chunk "
                     "uploads %.3f ms/frame (%d sections), translucent re-sort %.3f ms/frame, column drop %.3f "
                     "ms/frame (longest %.2f)", (cpu_now - cpu_prev) / n * 1e3, n, g_anim_seconds / n * 1e3,
                     upload_sum / n * 1e3, uploads_sum, list_sum / n * 1e3, drop_sum / n * 1e3, drop_max * 1e3);
        g_anim_seconds = 0.0;
        upload_sum = list_sum = drop_sum = drop_max = 0.0;
        uploads_sum = 0;
        cpu_prev = cpu_now;
        log_info("frametime: %d frames avg %.2f p50 %.2f p99 %.2f max %.2f ms, %d over 2x median | render avg %.2f "
                 "p50 %.2f p99 %.2f max %.2f, swap avg %.2f | worst render: update %.2f walk %.2f list %.2f draw %.2f "
                 "(collect %.2f free %.2f cols %.2f [drop %.2f x%d] scan %.2f queue %.2f) "
                 "uploads %d repack %d/%d (walks %d) | runs %d in %d regions",
                 n, sum / n * 1e3, p50 * 1e3, p99 * 1e3, dts[n - 1] * 1e3, spikes, rsum / n * 1e3, rts[n / 2] * 1e3,
                 rts[i99] * 1e3, rts[n - 1] * 1e3, swap_sum / n * 1e3,
                 worst.update * 1e3, worst.walk * 1e3, worst.list * 1e3, worst.draw * 1e3, worst.u_collect * 1e3, worst.u_free * 1e3,
                 worst.u_cols * 1e3, worst.u_drop * 1e3, worst.dropped, worst.u_scan * 1e3, worst.u_queue * 1e3, worst.uploads, worst.repacks_cpu, worst.repacks, ct.walks, ct.runs, ct.regions);
        int n_frames = n;
        n = 0;
        worst_render = 0;
        swap_sum = 0;
        t_window = frame_start;
        if (g_fph_on > 0) {
            static const char *const names[FPH_N] = { "events", "packets", "ticks", "pre", "world", "gui", "swap", "tail" };
            char buf[512];
            int o = 0;
            double tw = 0.0, tc = 0.0;
            for (int i = 0; i < FPH_N; i++) {
                o += snprintf(buf + o, sizeof buf - (size_t)o, " %s %.3f/%.3f", names[i], g_fph_wall[i] / n_frames * 1e3,
                              g_fph_cpu[i] / n_frames * 1e3);
                tw += g_fph_wall[i];
                tc += g_fph_cpu[i];
                g_fph_wall[i] = g_fph_cpu[i] = 0.0;
            }
            log_info("framephase: wall/cpu ms per frame: total %.3f/%.3f |%s", tw / n_frames * 1e3, tc / n_frames * 1e3, buf);
        }
    }
}

/* ------------------------------------------------------------------ main */
/* A root is a directory holding resources/index.txt (the default resources imported from the client jar) or
 * assets/indexes/1.12.json (the asset index). */
static int is_root(const char *dir) {
    char probe[1200];
    snprintf(probe, sizeof probe, "%s/resources/index.txt", dir);
    if (file_exists(probe)) return 1;
    snprintf(probe, sizeof probe, "%s/assets/indexes/1.12.json", dir);
    return file_exists(probe);
}

/* The directory holding the executable, from argv[0]: its directory part, or - for a bare name, which the shell
 * looked up - the directory it was found in (on Windows the current directory comes first, as cmd.exe searches
 * it first). 0 when it cannot be told. */
static int exe_dir(char *out, size_t n, const char *argv0) {
    if (!argv0 || !argv0[0]) return 0;
    const char *slash = NULL;
    for (const char *p = argv0; *p; p++) if (*p == '/' || *p == '\\') slash = p;
    if (slash) {
        snprintf(out, n, "%.*s", slash == argv0 ? 1 : (int)(slash - argv0), argv0);
        return 1;
    }
#ifdef _WIN32
    const char sep = ';';
    const char *path = getenv("PATH");
    char list[8192];
    snprintf(list, sizeof list, ".;%s", path ? path : "");
    path = list;
#else
    const char sep = ':';
    const char *path = getenv("PATH");
#endif
    for (const char *p = path; p && *p; ) {
        const char *e = strchr(p, sep);
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char dir[1024], probe[1300];
        snprintf(dir, sizeof dir, "%.*s", len ? (int)len : 1, len ? p : ".");   /* an empty entry is "." */
        snprintf(probe, sizeof probe, "%s/%s", dir, argv0);
        int found = file_exists(probe);
#ifdef _WIN32
        if (!found) { snprintf(probe, sizeof probe, "%s/%s.exe", dir, argv0); found = file_exists(probe); }
#endif
        if (found) { snprintf(out, n, "%s", dir); return 1; }
        p = e ? e + 1 : p + len;
    }
    return 0;
}

/* Where resources/ and assets/ live; --root overrides the search. Not static: the dedicated server build
 * (server_main.c) has its own main() and needs the same search. First match wins:
 *   1. the current directory, its parent, its grandparent: the repository root itself, or a game directory one
 *      or two levels below a root;
 *   2. the directory holding the executable, then its parent: build/slopcraft finds the repository root from
 *      wherever it is started, so a player can run it from a game folder of their own anywhere;
 *   3. otherwise, nothing having been fetched yet, the directory --fetch-assets fills: the executable's parent
 *      when that is a SlopCraft source tree (build/slopcraft in a checkout: the Forge layer's build reads the
 *      client jar from the repository's libraries/), else the executable's own directory - an unpacked release
 *      keeps its game files inside its own folder and never writes beside it.
 * The game directory (saves/, options.txt, ...) is not derived from the root: it is the current directory, or
 * --gamedir. */
void game_find_root(char *out, size_t n, const char *argv0) {
    const char *candidates[] = {".", "..", "../..", NULL};
    for (int i = 0; candidates[i]; i++)
        if (is_root(candidates[i])) { snprintf(out, n, "%s", candidates[i]); return; }
    char exe[1024];
    if (!exe_dir(exe, sizeof exe, argv0)) { snprintf(out, n, "."); return; }
    if (is_root(exe)) { snprintf(out, n, "%s", exe); return; }
    char probe[1100];
    snprintf(probe, sizeof probe, "%s/../src/game.c", exe);
    if (file_exists(probe)) snprintf(out, n, "%s/..", exe);
    else snprintf(out, n, "%s", exe);
}

/* OpenBSD: restrict the process once the window, the GL context and the audio device are up and every run-time
 * path is resolved. Off OpenBSD every call below is a no-op. The promise list and the reasoning behind each
 * promise are in src/sandbox.c; the game's own paths are here, because only main knows them.
 *
 *   root       resources/ and assets/, read-only - nothing writes under the root.
 *   game_dir   saves/, resourcepacks/, options.txt, screenshots/, crash-reports/, debug/, servers.dat. Created
 *              first: on a first run it does not exist yet, and unveil of a missing path fails with ENOENT.
 *   shot_arg   --screenshot names a file that is written at the end of the run; its directory has to be in.
 *
 * --script is not unveiled: script_load has already read the whole file by the time this runs. --fetch-assets
 * never reaches here, it exits from main long before, under a sandbox of its own (the root
 * writable, the network and the trust store: sandbox_lock_fetch). The download a player starts from the first-run
 * screen or the terminal's question (first_run) is over before this runs, and wrote under the root while nothing
 * was locked yet: from here on the root is read-only again, as on any other start. */
static void drop_privileges(const Game *g, const char *shot_arg) {
    sandbox_unveil(g->root, "r");
    sandbox_unveil_dir(g->game_dir);
    if (shot_arg) sandbox_unveil_parent(shot_arg);
    sandbox_lock(plat_is_headless());
}

/* ------------------------------------------------------------------ the command line
 * One table for the three things that have to agree: what --help prints, what a missing argument is reported
 * against, and what counts as a known option. The parser below is still a plain if-chain over the same names -
 * adding an option there means adding a row here, or --help stops being the truth.
 *   name  the long option, or NULL for a group heading (the heading is in help)
 *   alt   a short alias, or NULL
 *   args  the argument placeholders, "" when the option takes none
 * The environment variables are deliberately not here: there are some ninety of them, nearly all for development,
 * and slopcraft(6) has the room to say what each one does (tools/gen/envcheck.py, "make envcheck", fails when one
 * of them, or an option here, is missing from it). */
static const struct cli_option {
    const char *name, *alt, *args, *help;
} CLI_OPTIONS[] = {
    { NULL, NULL, NULL, "Directories" },
    { "--root",       NULL, "DIR",       "directory holding resources/ and assets/ (default: the first of ., ..," },
    { NULL,           NULL, NULL,        "  ../.., the executable's directory and its parent that has them)" },
    { "--gamedir",    NULL, "DIR",       "game directory: saves/, resourcepacks/, options.txt and the rest" },
    { NULL,           NULL, NULL,        "  (default: the current directory)" },
    { "--fetch-assets", NULL, "",        "download the 1.12.2 client jar, import its default resources, and" },
    { NULL,           NULL, NULL,        "  download the asset index and objects from Mojang's servers into" },
    { NULL,           NULL, NULL,        "  <root>, checking every SHA-1, then exit; needed once before the" },
    { NULL,           NULL, NULL,        "  first run, and a second run resumes" },
    { "--fetch-libraries", NULL, "",     "--fetch-assets, plus the client's libraries into <root>/libraries" },
    { NULL,           NULL, NULL,        "  (what the Forge layer's full build and skin signatures read)" },
    { NULL, NULL, NULL, "Startup" },
    { "--no-mods",    NULL, "",          "do not load <gamedir>/mods; the client is then exactly vanilla" },
    { "--ultrafps",   NULL, "",          "UltraFPS mode: trade fidelity for speed and memory, with the settings" },
    { NULL,           NULL, NULL,        "  in Video Settings > UltraFPS Settings (<gamedir>/ultrafps.txt);" },
    { NULL,           NULL, NULL,        "  worlds and servers stay vanilla, the simulation too unless one of" },
    { NULL,           NULL, NULL,        "  its settings is turned on (integrated server only); no Forge layer" },
    { "--memory-profile", NULL, "P",     "low, balanced (the default) or high: spend less memory, or more of it" },
    { NULL,           NULL, NULL,        "  to go faster, for this run (the saved choice is Mods > SlopCraft >" },
    { NULL,           NULL, NULL,        "  Config > Memory, slopcraftMemoryProfile in options.txt)" },
    { "--demo",      NULL, "",          "demo mode, as the launcher's --demo: the title screen offers only the" },
    { NULL,           NULL, NULL,        "  demo world, which can be played for five in-game days" },
    { "--world",      NULL, "NAME",      "open the save <gamedir>/saves/NAME instead of the main menu" },
    { "--new-world",  NULL, "NAME SEED", "create a world with that folder name and numeric seed, and open it" },
    { "--exec",       NULL, "COMMAND",   "run a command as operator once the world is open (repeatable, up to 16)" },
    { "--look",       NULL, "YAW PITCH", "initial view direction in degrees; positive pitch looks down" },
    { "--username",   NULL, "NAME",      "name sent when joining a server (default: Player)" },
    { "--no-server-thread", NULL, "",    "tick the integrated server from the frame loop instead of on a thread" },
    { NULL,           NULL, NULL,        "  of its own, which is the default (also SC_SERVER_THREAD=0). Single" },
    { NULL,           NULL, NULL,        "  player always runs through the server; this only moves its clock." },
    { NULL, NULL, NULL, "Window" },
    { "--width",      NULL, "N",         "window width in pixels (default: 854)" },
    { "--height",     NULL, "N",         "window height in pixels (default: 480)" },
#ifdef SC_TTY
    { "--tty-mode",   NULL, "MODE",      "terminal colour: auto, truecolor, 256, 16, 8 or ascii (default: auto)" },
    { "--tty-size",   NULL, "COLSxROWS", "draw on that many terminal cells instead of asking the terminal" },
    { "--tty-render", NULL, "WxH",       "render at that resolution and box-filter it down to the cells" },
    { NULL,           NULL, NULL,        "  (default: 320x240 widened to the terminal's shape; 854x480 is" },
    { NULL,           NULL, NULL,        "  the smoothest and about five times the cost)" },
#endif
#ifdef SC_DRM
    { "--drm-list",      NULL, "",         "list the DRM cards, connectors and modes, then exit" },
    { "--drm-device",    NULL, "PATH",     "use that card instead of scanning /dev/dri/card0..7" },
    { "--drm-connector", NULL, "NAME",     "drive that connector: HDMI-A-1, eDP-1, ... (default: first connected)" },
    { "--drm-mode",      NULL, "WxH[@HZ]", "use that video mode instead of the one the display prefers" },
    { "--drm-render",    NULL, "WxH",      "software build only: render at that size and scale it to the mode" },
    { "--drm-keyboard",  NULL, "PATH",     "read the keyboard from that device node instead of finding one" },
    { "--drm-mouse",     NULL, "PATH",     "read the mouse from that device node instead of finding one" },
#endif
    { NULL, NULL, NULL, "Automation" },
    { "--connect",    NULL, "ADDR",      "join a multiplayer server on start (\"host\", \"host:port\")" },
    { "--script",     NULL, "FILE",      "run a frame-timed input script" },
    { "--frames",     NULL, "N",         "quit after N frames, logging an fps line each second" },
    { "--screenshot", NULL, "FILE",      "write a PNG of the final frame of a --frames run" },
    { "--no-show",    NULL, "",          "render into a window that is never shown, fronted, focused or given" },
    { NULL,           NULL, NULL,        "  the mouse: a benchmark run on the real driver that takes nothing" },
    { NULL,           NULL, NULL,        "  from the screen (Windows only; use --script, there is no input)" },
    { "--debug-render", NULL, "VIEWS",   "developer views of vanilla's DebugRenderer that no key reaches: a comma" },
    { NULL,           NULL, NULL,        "  list of pathfinding, water, heightmap, collision, neighbors, solidface" },
    { NULL,           NULL, NULL,        "  or all (also SC_DEBUG_RENDER)" },
    { NULL, NULL, NULL, "Information" },
    { "--help",       "-h", "",          "print this help and exit" },
    { "--version",    "-V", "",          "print the build identifier and exit" },
};
enum { CLI_OPTION_COUNT = (int)(sizeof CLI_OPTIONS / sizeof CLI_OPTIONS[0]) };

/* argv[0] without its directory or .exe suffix, for the usage lines */
static char g_debug_render_spec[256];   /* --debug-render VIEWS */

static const char *prog_name(const char *argv0) {
    static char buf[128];
    const char *base = argv0 && argv0[0] ? argv0 : "slopcraft";
    for (const char *p = base; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    if (!base[0]) return "slopcraft";
    snprintf(buf, sizeof buf, "%s", base);
    size_t n = strlen(buf);
    if (n > 4 && !strcmp(buf + n - 4, ".exe")) buf[n - 4] = 0;
    return buf;
}

static const struct cli_option *cli_find(const char *arg) {
    for (int i = 0; i < CLI_OPTION_COUNT; i++) {
        const struct cli_option *o = &CLI_OPTIONS[i];
        if (o->name && (!strcmp(arg, o->name) || (o->alt && !strcmp(arg, o->alt)))) return o;
    }
    return NULL;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [option ...]\n", prog);
    printf("       %s --fetch-assets\n", prog);
    printf("\nA reimplementation of the Minecraft 1.12.2 client in C99. With no options it opens the\n");
    printf("main menu on the saves and settings in the current directory.\n");
    for (int i = 0; i < CLI_OPTION_COUNT; i++) {
        const struct cli_option *o = &CLI_OPTIONS[i];
        if (!o->name) {                      /* a heading, or a continuation line for the row above */
            if (o->help[0] == ' ') printf("  %-22s  %s\n", "", o->help + 2);
            else printf("\n%s:\n", o->help);
            continue;
        }
        char left[64];
        if (o->alt) snprintf(left, sizeof left, "%s, %s", o->alt, o->name);
        else snprintf(left, sizeof left, "%s", o->name);
        if (o->args[0]) {
            size_t n = strlen(left);
            snprintf(left + n, sizeof left - n, " %s", o->args);
        }
        printf("  %-22s  %s\n", left, o->help);
    }
    printf("\nThe development environment variables (SC_PROFILE, SC_FRAMELOG, SC_NO_OCCLUSION and the\n");
    printf("rest), the game directory layout and the script operations are in slopcraft(6).\n");
}

/* mods.h: the client half of sc.gui.open and sc.player.change_dimension. Kept here rather than in mods.c so that
 * the mod loader does not link against the GUI and the server's player list, which test_mods does not have. */

static int game_open_mod_gui(int index) {
    Screen *s = screen_mod_container(&g_game, index);
    if (!s) return 0;
    game_display_screen(&g_game, s);
    return 1;
}

/* The travel belongs to the server: the client's World is a WorldClient, single player's included, and
 * EntityPlayerMP.changeDimension is what moves the player - the host has an ordinary loopback connection, so it
 * applies to him too. A client of another server has no ServerPlayer here, and no dimension it could open. */
static int game_mod_change_dimension(int dim) {
    if (!g_game.world) return 0;
    ServerPlayer *sp = sv_player_by_name(g_net.username[0] ? g_net.username : "Player");
    if (!sp || (sp->p && sp->p->e.world && sp->p->e.world->dimension == dim)) return 0;
    sv_change_dimension(sp, dim);
    return 1;
}

/* SC_TIMELOG=1: the wall-clock seconds since main() at each step of the start-up, and at the first frames */
static double g_startup_t0;
static void startup_mark(const char *what) {
    if (g_window_up) gl_debug_check(what);   /* SC_GLDEBUG=2 (render_gl.h): the GL errors of the stage just ended */
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("SC_TIMELOG") != NULL;
    if (!enabled) return;
    int64_t ws, peak, priv;
    util_process_memory(&ws, &peak, &priv);
    log_info("startup: %s at %.2f s (memory %lld MB, peak %lld MB, committed %lld MB)", what, plat_time() - g_startup_t0,
             (long long)(ws >> 20), (long long)(peak >> 20), (long long)(priv >> 20));
}

/* the loading screen's window events (gui_splash.c): a resize and a focus change are the game's as always */
static void splash_event(Game *g, const Event *ev) { handle_event(g, ev); }

/* ------------------------------------------------------------------ main, in its phases
 * parse_command_line, early_setup (the root, and the one-time runs that exit there), open_game_dir, start_engine (the
 * window, the mods, the resources, the loading screen), open_first_world, then run_frame until the game stops. */

/* the command line, as parse_command_line leaves it */
typedef struct {
    const char *world_arg, *root_arg, *shot_arg;
    const char *gamedir_arg, *new_world_arg, *new_seed_arg;
    const char *connect_arg;
    const char *exec_args[16];
    int exec_count;
    float look_yaw, look_pitch;
    int have_look;
    int frames_arg, width, height;
    int fetch_arg;                 /* 1 --fetch-assets, 2 --fetch-libraries */
    const char *script_arg;
} CommandLine;

/* -1 to go on, or the status main exits with: 0 after --help or --version, 2 for a usage error */
static int parse_command_line(int argc, char **argv, const char *prog, CommandLine *a) {
    const char *world_arg = NULL, *root_arg = NULL, *shot_arg = NULL;
    const char *gamedir_arg = NULL, *new_world_arg = NULL, *new_seed_arg = NULL;
    const char *connect_arg = NULL;
    const char *exec_args[16];
    int exec_count = 0;
    float look_yaw = 0, look_pitch = 0;
    int have_look = 0;
    int frames_arg = 0, width = 854, height = 480;
    int fetch_arg = 0;                 /* 1 --fetch-assets, 2 --fetch-libraries */
    const char *script_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--world") && i + 1 < argc) world_arg = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root_arg = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames_arg = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) shot_arg = argv[++i];
        else if (!strcmp(argv[i], "--no-show")) { plat_set_no_show(1); g_no_show = 1; }
#ifdef SC_TTY
        else if (!strcmp(argv[i], "--tty-mode") && i + 1 < argc) tty_set_mode(argv[++i]);
        else if (!strcmp(argv[i], "--tty-size") && i + 1 < argc) tty_set_size(argv[++i]);
        else if (!strcmp(argv[i], "--tty-render") && i + 1 < argc) tty_set_render(argv[++i]);
#endif
#ifdef SC_DRM
        else if (!strcmp(argv[i], "--drm-list")) drm_set_list();
        else if (!strcmp(argv[i], "--drm-device") && i + 1 < argc) drm_set_device(argv[++i]);
        else if (!strcmp(argv[i], "--drm-connector") && i + 1 < argc) drm_set_connector(argv[++i]);
        else if (!strcmp(argv[i], "--drm-mode") && i + 1 < argc) drm_set_mode(argv[++i]);
        else if (!strcmp(argv[i], "--drm-render") && i + 1 < argc) drm_set_render(argv[++i]);
        else if (!strcmp(argv[i], "--drm-keyboard") && i + 1 < argc) drm_set_keyboard(argv[++i]);
        else if (!strcmp(argv[i], "--drm-mouse") && i + 1 < argc) drm_set_mouse(argv[++i]);
#endif
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) width = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) height = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--exec") && i + 1 < argc) {
            if (exec_count < 16) exec_args[exec_count++] = argv[++i];
            else { i++; log_warn("--exec: at most 16 commands, ignoring '%s'", argv[i]); }   /* not a usage error */
        }
        /* the script is loaded after the loop, not here: --help has to be able to print and exit without a file
         * named earlier on the line having been read first */
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script_arg = argv[++i];
        else if (!strcmp(argv[i], "--gamedir") && i + 1 < argc) gamedir_arg = argv[++i];
        else if (!strcmp(argv[i], "--fetch-assets")) { if (fetch_arg < 1) fetch_arg = 1; }
        else if (!strcmp(argv[i], "--fetch-libraries")) fetch_arg = 2;
        else if (!strcmp(argv[i], "--new-world") && i + 2 < argc) { new_world_arg = argv[++i]; new_seed_arg = argv[++i]; }
        else if (!strcmp(argv[i], "--connect") && i + 1 < argc) connect_arg = argv[++i];
        else if (!strcmp(argv[i], "--look") && i + 2 < argc) { look_yaw = (float)atof(argv[++i]); look_pitch = (float)atof(argv[++i]); have_look = 1; }
        /* net.minecraft.client.main.Main's --username: the launcher owns the session name in vanilla, so it arrives
         * on the command line. Without it the name is "Player", which a server that knows the account under another
         * spelling will refuse. */
        else if (!strcmp(argv[i], "--username") && i + 1 < argc) net_set_username(argv[++i]);
        else if (!strcmp(argv[i], "--no-mods")) mods_disable();
        else if (!strcmp(argv[i], "--ultrafps")) g_ultrafps = 1;
        else if (!strcmp(argv[i], "--memory-profile") && i + 1 < argc && memp_parse(argv[i + 1]) >= 0)
            memp_set_override(memp_parse(argv[++i]));   /* memprofile.h: this run only; a bad name falls to the usage error */
        else if (!strcmp(argv[i], "--demo")) game_set_demo(1);
        else if (!strcmp(argv[i], "--server-thread")) game_set_server_thread(1);       /* the default; kept so
                                                                                          * old command lines work */
        else if (!strcmp(argv[i], "--no-server-thread")) game_set_server_thread(0);
        else if (!strcmp(argv[i], "--debug-render") && i + 1 < argc)
            snprintf(g_debug_render_spec, sizeof g_debug_render_spec, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { print_usage(prog); return 0; }
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V")) {
            printf("SlopCraft %s %dbit\n", SLOPCRAFT_BUILD, (int)(sizeof(void *) * 8));
            return 0;
        }
        /* Anything left is either an option nobody knows or a known one whose arguments are missing - the tests
         * above all carry an "i + n < argc" guard, so a truncated line falls through to here rather than reading
         * past the end. Diagnose to stderr and exit non-zero; starting the game on a misspelt flag would silently
         * do the wrong thing, and with --gamedir that means the wrong saves. */
        else {
            const struct cli_option *o = cli_find(argv[i]);
            if (o && o->args[0]) fprintf(stderr, "%s: '%s' needs its argument: %s %s\n", prog, argv[i], o->name, o->args);
            else if (argv[i][0] == '-') fprintf(stderr, "%s: unknown option '%s'\n", prog, argv[i]);
            else fprintf(stderr, "%s: unexpected argument '%s' (options start with --)\n", prog, argv[i]);
            fprintf(stderr, "Try '%s --help' for the list of options.\n", prog);
            return 2;
        }
    }
    a->world_arg = world_arg; a->root_arg = root_arg; a->shot_arg = shot_arg;
    a->gamedir_arg = gamedir_arg; a->new_world_arg = new_world_arg; a->new_seed_arg = new_seed_arg;
    a->connect_arg = connect_arg;
    for (int i = 0; i < exec_count; i++) a->exec_args[i] = exec_args[i];
    a->exec_count = exec_count;
    a->look_yaw = look_yaw; a->look_pitch = look_pitch; a->have_look = have_look;
    a->frames_arg = frames_arg; a->width = width; a->height = height;
    a->fetch_arg = fetch_arg;
    a->script_arg = script_arg;
    return -1;
}

/* the script, the user name and the root; then the one-time setup runs, which exit: -1 to go on, or main's status */
static int early_setup(Game *g, const CommandLine *a, char **argv) {
    const char *script_arg = a->script_arg, *root_arg = a->root_arg;
    int fetch_arg = a->fetch_arg;
    if (script_arg) script_load(script_arg);
    if (!g_net.username[0]) {
        const char *env = getenv("SLOPCRAFT_USERNAME");
        if (env && env[0]) net_set_username(env);
    }
    if (root_arg) snprintf(g->root, sizeof g->root, "%s", root_arg);
    else game_find_root(g->root, sizeof g->root, argv[0]);
    snprintf(g_http_java_root, sizeof g_http_java_root, "%s", g->root);   /* https: the JRE's cacerts (net_http.c) */
    /* one-time setup: the client jar, the resources and the asset objects from Mojang's servers
     * (fetch.c), under a sandbox that can write only the root, then exit */
    if (fetch_arg) {
        sandbox_unveil_dir(g->root);
        sandbox_lock_fetch();
        return fetch_game_files(g->root, fetch_arg == 2) ? 0 : 1;
    }
    return -1;
}

/* the game directory, made the current one, and options.txt in it; returns options.txt's path */
static const char *open_game_dir(Game *g, CommandLine *a) {
    const char *gamedir_arg = a->gamedir_arg, *shot_arg = a->shot_arg;
    if (gamedir_arg) snprintf(g->game_dir, sizeof g->game_dir, "%s", gamedir_arg);
    else snprintf(g->game_dir, sizeof g->game_dir, ".");   /* Minecraft.gameDir: where the game was started */
    /* The game runs in its game directory, as the vanilla launcher starts it there: a Forge mod that writes to a
     * relative path (JourneyMap's journeymap/, Mixin's .mixin.out/, a mod's config/) writes into the game
     * directory, not wherever the game was started from. The engine's own paths are all under the root or the
     * game directory, which are made absolute first; a user's path from the command line or a script is resolved
     * against the directory the game was started in (launch_path). */
    path_make_absolute(g->root, sizeof g->root);
    dir_create_all(g->game_dir);
    path_make_absolute(g->game_dir, sizeof g->game_dir);
    snprintf(g_launch_dir, sizeof g_launch_dir, ".");
    path_make_absolute(g_launch_dir, sizeof g_launch_dir);
    static char shot_abs[1500];
    if (shot_arg) shot_arg = launch_path(shot_arg, shot_abs, sizeof shot_abs);
#ifdef _WIN32
    if (_chdir(g->game_dir) != 0)
#else
    if (chdir(g->game_dir) != 0)
#endif
        log_warn("could not change to the game directory %s", g->game_dir);
    static char opt_path[1300];
    snprintf(opt_path, sizeof opt_path, "%s/options.txt", g->game_dir);
    options_load(&g_options, opt_path);
    log_info("SlopCraft starting, game directory %s", g->game_dir);
    memp_set(g_options.memory_profile);   /* memprofile.h: --memory-profile and SC_MEMORY_PROFILE come first */
    if (memp_get() != MEMP_BALANCED) log_info("memory profile: %s", memp_name(memp_get()));
    if (g_ultrafps) {
        /* the UltraFPS settings have a file of their own: options.txt stays exactly what vanilla reads and writes */
        char ultra_path[1300];
        snprintf(ultra_path, sizeof ultra_path, "%s/ultrafps.txt", g->game_dir);
        ultra_set_path(ultra_path);
        ultra_load(&g_ultra, ultra_path);
        log_info("UltraFPS mode: settings from %s (worlds and servers stay vanilla; so does the simulation unless one of "
                 "its settings is on, and then only in this client's integrated server)", ultra_path);
    }
    cpu_log();   /* the CPU's instruction sets and the SIMD level the hot paths take (cpu.h) */
    a->shot_arg = shot_arg;
    return opt_path;
}

/* Display.create: the window and its GL context, once (the first-run screen opens it before its usual place) */
static void open_window(Game *g, int width, int height) {
    if (g_window_up) return;
    if (!plat_init("Minecraft 1.12.2", width, height)) fatal("could not create a window");
    g_window_up = 1;
    gl_debug_init();                  /* SC_GLDEBUG: the driver's debug messages, from here on */
    plat_set_vsync(g_options.vsync);
    plat_get_size(&g->display_width, &g->display_height);
    update_scaled(g);
}

static void first_run_event(Game *g, const Event *ev) { handle_event(g, ev); }

/* The default resources are missing (assets_init failed): offer to download them, and return once they are there
 * and read - start-up then goes on as if they always had been, in this process. Nothing is downloaded unasked:
 *   a windowed front end (Win32, X11, DRM)   the first-run screen (gui_fetch.c), on the window opened early for it;
 *                                            Quit there, or closing the window, ends the program with status 0
 *                                            like a window closed while loading
 *   the terminal and headless front ends     a y/N question on the terminal the game was started from, before the
 *                                            terminal front end takes it over (fetch.c fetch_offer_text)
 * and where nobody can answer - a --no-show window nobody sees or a script with no "fetch" operations for the
 * screen, stdin or stderr not a terminal - the fatal message and status 1 this always ended with.
 *
 * OpenBSD: all of this runs before drop_privileges, so the process is still unpledged and its view of the file
 * system unrestricted - the download has the network, the resolver's files, the trust store and a writable root
 * without any promise or unveil of its own, where --fetch-assets, which does nothing else, locks itself down to
 * exactly those first (sandbox_lock_fetch). It cannot do the same here: pledge and unveil only ever narrow, and
 * the start-up that follows needs far more than a download does (the GL driver, the audio device, the mods, the
 * JVM). The download's threads have all ended when fetch_run returns, the TLS context has read its trust store,
 * and the sandbox is then put up at its usual place at the end of start_engine with the root read-only, exactly
 * as on a start that found the files: nothing the download needed stays allowed because of it. */
static void first_run(Game *g, const CommandLine *a) {
    int got = 0;
#ifdef SC_TTY
    int text = 1;                     /* draws into the terminal, which is where the question is asked first */
#else
    int text = plat_is_headless();
#endif
    if (text) {
        got = fetch_offer_text(g->root);
    } else if (!g_no_show || (script_pos < script_count && !strcmp(script[script_pos].op, "fetch"))) {
        FetchScreenHooks hooks = { first_run_event, script_fetch_op };
        open_window(g, a->width, a->height);
        int r = fetch_screen_run(g, g->root, &hooks);
        if (r == FETCH_SCREEN_QUIT) {
            plat_shutdown();
            exit(0);
        }
        got = r == FETCH_SCREEN_DONE;
    }
    if (!got || !assets_init(g->root))
        fatal("no default resources under %s/resources: download them once with --fetch-assets",
              g->root);
}

/* Minecraft.init: the mods, the registries, the resources, the window and the loading screen, the sounds, the
 * models; then the sandbox. Returns 1 when the window was closed while it loaded. */
static int start_engine(Game *g, const CommandLine *a) {
    int width = a->width, height = a->height;
    const char *shot_arg = a->shot_arg;
    /* The mods load first: they register blocks and items, and blocks_init / item_init are where those
     * registrations are turned into real Block and Item objects. Nothing happens here without a mods directory. */
    /* The two client-side entry points the mod loader needs but must not link against directly (mods.h): opening
     * a mod screen and sending the player to another dimension. Assigned before mods_init so a mod's own init can
     * already use them. */
    g_mods_open_gui_impl = game_open_mod_gui;
    g_mods_change_dimension_impl = game_mod_change_dimension;
    mods_init(g->game_dir);
    startup_mark("lua mods loaded");
    blocks_init();
    item_init();
    portal_init();          /* portal.h: a save's portals are read as its worlds open */
    startup_mark("blocks and items");
    /* [forge] Loader.loadMods, between the registries existing and the resources being read: mod discovery,
     * construction, pre-initialisation and the registry events. Does nothing at all in a build without FORGE, and
     * nothing on a machine with no mods or no Java. */
    if (!assets_init(g->root)) first_run(g, a);   /* returns with them downloaded and read, or not at all */
    assets_set_game_dir(g->game_dir);   /* --gamedir: level:// and server-resource-packs/ live under it */
    /* the model loader's files, read and decoded on workers while the window, the mods and the sounds come up
     * (assets.c); models_init takes them */
    assets_prefetch_models();
    narrator_start();                 /* its engine search (COM and SAPI on Windows) runs meanwhile too */
    startup_mark("assets");
    /* The window and its GL context before the Forge mods load, as Minecraft.init creates the display before FML's
     * beginMinecraftLoading: a mod's constructor or pre-initialisation may make GL objects (a sky's vertex buffer,
     * a texture) and expects the context to be there. */
    open_window(g, width, height);    /* (the first-run screen has opened it already when it was shown) */
    /* Minecraft.drawSplashScreen - or, with Forge mods to load, FML's SplashProgress.start - before the slow part,
     * and kept on screen (redrawn with the progress bars) until the main menu's first frame (gui_splash.c) */
    /* UltraFPS: the Forge layer does not start (DESIGN.md), so neither does FML's splash; the Mods screen lists the
     * jars with the reason (gui_menus.c) */
    splash_start(g, g_ultrafps || mods_disabled() ? 0 : forge_will_boot(g->root, g->game_dir), splash_event);
    forge_set_splash_hooks(splash_progress, splash_pump);
    startup_mark("window");
    if (g_ultrafps) {
        if (mods_jar_count() > 0) log_warn("forge: %s", ultra_forge_refusal());
        else log_info("forge: the Forge layer is off in UltraFPS mode");
    } else if (mods_disabled()) {
        log_info("forge: the Forge layer is off (--no-mods)");   /* neither the Lua mods nor the Forge ones (slopcraft.6) */
    } else {
        forge_bridge_register();
        if (forge_boot(g->root, g->game_dir) > 0) g_keys_forge = 1;   /* KeyBinding.HASH is Forge's KeyBindingMap */
    }
    startup_mark("forge boot");
    resourcepacks_init(g);            /* [gui] ResourcePackRepository: the packs selected in options.txt stack on top */
    /* the loading screen's logo and font were read before the packs were chosen: what a pack replaces of them now */
    if (assets_active_pack_count() > 0) tex_reload_all();
    i18n_load(g_options.lang);        /* LanguageManager first: Minecraft.isUnicode decides the GUI scale */
    startup_mark("resource packs and language");
    /* The headless build takes over neither the screen nor the speakers: the sound engine runs exactly as usual
     * (events are still resolved, scheduled and mixed, so the "sound" script op and the sound code paths are
     * exercised), but no output device is opened, so a scripted run in the background stays silent - and a machine
     * with no display very likely has no sound card either. Started this early because it needs only the resources,
     * and opening the device (on a thread of its own, sound.c) then overlaps the window, the models and the mods. */
    if (plat_is_headless()) sound_init_offline();
    else sound_init(g->root);
    startup_mark("sound");
    /* (the window came before the mods: the atlas's stitch asks the driver for its largest usable texture, which
     * needs a context to ask, as in Minecraft.init) */
    plat_get_size(&g->display_width, &g->display_height);
    update_scaled(g);
    g->focused = 1;
    /* The stitch and the bake, once. Vanilla's Minecraft.init stitches and bakes as it registers the ModelManager,
     * and Forge 1.12's finishMinecraftLoading no longer reloads the resources after the mods' init and post-init
     * (fml.reloadResourcesOnStart). The engine pulls a Forge mod's quads out of its models at bake time rather than
     * drawing them lazily as Forge does, so with Forge mods the one pass comes after their init and post-init: what
     * a mod only has from a reload listener it registers there (IndustrialCraft's quads) is in it. */
    int forge_late = forge_mod_count() > 0;
    models_set_mipmap_levels(g_options.mipmap_levels);   /* TextureMap.setMipmapLevels, before the stitch */
    if (!forge_late) {
        if (!models_init()) fatal("model loading failed");
        startup_mark("models");
        item_models_init();
        models_upload_atlas(g_options.mipmap_levels);
        startup_mark("item models and atlas");
    }
    forge_finish_loading();           /* [forge] init, IMC, post-init (load complete after the bake, below) */
    startup_mark("forge finish loading");
    if (forge_late) {
        if (!models_init()) fatal("model loading failed");
        item_models_init();
        models_upload_atlas(g_options.mipmap_levels);
        startup_mark("models, item models and atlas (after the Forge mods)");
    }
    forge_loading_complete();         /* [forge] Loader.loadingComplete: load complete, and FML's "Loading" bar is done */
    startup_mark("forge load complete");
    mods_start(g);                    /* the Lua mods' "ready" phase, for the same reason */
    startup_mark("lua mods ready");
    rw_init();
    /* DebugRenderer's developer views: --debug-render, else SC_DEBUG_RENDER (render_world.c) */
    rw_debug_render_init(g_debug_render_spec[0] ? g_debug_render_spec : getenv("SC_DEBUG_RENDER"));
    startup_mark("world renderer");
    biome_colors_init();
    font_init(gui_is_unicode());      /* FontRenderer.setUnicodeFlag(Minecraft.isUnicode()) */
    font_set_bidi(gui_language_bidirectional(g_options.lang));   /* setBidiFlag(isCurrentLanguageBidirectional()) */
    narrator_init();                  /* GuiIngame -> NarratorChatListener.INSTANCE -> Narrator.getNarrator */
    creative_settings_read(g);        /* new CreativeSettings(this, gameDir): hotbar.nbt */
    startup_mark("colours and font");
    commands_init();                  /* also registers the command block and sign click command hooks */
    startup_mark("commands");
    g_event_hooks.ctx = g;
    g_event_hooks.play_sound = hook_play_sound;
    g_event_hooks.play_event = hook_play_event;
    g_event_hooks.spawn_particle = hook_particle;
    g_client_hooks.ctx = g;
    g_client_hooks.open_container = hook_open_container;
    g_client_hooks.open_sign_editor = hook_open_sign;
    g_client_hooks.status_message = hook_status;
    g_client_hooks.change_dimension = hook_dimension;
    glEnable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);
    glClearDepth(1.0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glCullFace(GL_BACK);
    if (g_options.fullscreen) plat_set_fullscreen(1);
    drop_privileges(g, shot_arg);
    startup_mark("engine ready");
    /* SplashProgress.finish: the loading screen gives way to the first screen (a window closed meanwhile is a quit) */
    forge_set_splash_hooks(NULL, NULL);
    int closed_while_loading = splash_finish();
    return closed_while_loading;
}

/* the first screen: FML's error screen, the world of --new-world or --world, the server of --connect, or the main
 * menu */
static void open_first_world(Game *g, const CommandLine *a) {
    const char *world_arg = a->world_arg, *new_world_arg = a->new_world_arg, *new_seed_arg = a->new_seed_arg;
    const char *connect_arg = a->connect_arg;
    const char *const *exec_args = a->exec_args;
    int exec_count = a->exec_count;
    float look_yaw = a->look_yaw, look_pitch = a->look_pitch;
    int have_look = a->have_look;
    /* FMLClientHandler.onInitializationComplete: a Forge mod whose required mods are not installed (FML loaded no mod
     * then), or a registry that overflowed, shows FML's error screen in place of everything else - no world is
     * created or opened, and nothing on it leads on (mods.h mods_registry_full, forge.h forge_halt_report) */
    {
        const char *const *report = NULL;
        int n = forge_halt_report(&report);
        if (n > 1 && !strcmp(report[0], "missing")) {
            log_warn("forge: the game stops here, as FML does: a mod's required mods are not installed (see above)");
            game_display_screen(g, screen_mod_loading_error(0, report + 1, n - 1));
            new_world_arg = world_arg = connect_arg = NULL;
        } else if (mods_registry_full_count() > 0 || (n > 1 && !strcmp(report[0], "severe"))) {
            const char *lines[80];
            char more[96];
            int k = 0;
            for (int i = 0; k < 70 && mods_registry_full_line(i); i++) lines[k++] = mods_registry_full_line(i);
            for (int i = 1; k < 78 && i < n; i++) lines[k++] = report[i];
            if (mods_registry_full_count() > 70) {
                snprintf(more, sizeof more, "... and %d more", mods_registry_full_count() - 70);
                lines[k++] = more;
            }
            log_warn("forge: the game stops here, as FML's haltGame would: %d registr%s could not be made (see above)",
                     mods_registry_full_count() + (n > 1 ? n - 1 : 0), mods_registry_full_count() + (n > 1 ? n - 1 : 0) == 1 ? "y entry" : "y entries");
            game_display_screen(g, screen_mod_loading_error(1, lines, k));
            new_world_arg = world_arg = connect_arg = NULL;
        }
    }

    if (new_world_arg) {
        if (!game_create_world(g, new_world_arg, new_world_arg, atoll(new_seed_arg), 0, "default")) log_warn("could not create world");
        world_arg = NULL;
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
    }
    if (world_arg && !connect_arg) {
        if (!game_load_world(g, world_arg)) log_warn("could not load world '%s'", world_arg);
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
        if (g->player && have_look) {
            g->player->e.rotationYaw = g->player->e.prevRotationYaw = look_yaw;
            g->player->e.rotationPitch = g->player->e.prevRotationPitch = look_pitch;
        }
    }
    if (connect_arg) {
        /* GuiMultiplayer's direct connect, from the command line: useful for driving two instances against each
         * other over loopback, which is how the integrated server (server.h) is tested. */
        char host[256];
        int port = NET_DEFAULT_PORT;
        net_parse_address(connect_arg, host, sizeof host, &port);
        net_connect(g, host, port);
    } else if (!g->world && !screen_is_startup_screen(g->screen)) game_display_screen(g, screen_main_menu());
    startup_mark(g->world ? "world open" : "main menu");
}

/* one pass of Minecraft.runGameLoop: the events, the packets, the ticks the frame owes, the frame, the frame cap.
 * last is the time of the previous pass and frame the number of frames drawn, both carried from one to the next. */
static void run_frame(Game *g, const CommandLine *a, double *last_time, int *frames_drawn) {
    double last = *last_time;
    int frame = *frames_drawn;
    int frames_arg = a->frames_arg;
    const char *shot_arg = a->shot_arg;
    if (g_out_of_memory) {   /* the OutOfMemoryError catch: freeMemory, then GuiMemoryErrorScreen */
        g_out_of_memory = 0;
        log_warn("Out of memory: the world is left and GuiMemoryErrorScreen shown");
        if (g->world) game_leave_world(g);   /* freeMemory: loadWorld(null) */
        game_display_screen(g, screen_memory_error());
    }
    if (g_fph_on < 0) {
        const char *e = getenv("SC_FRAMEPHASE");
        g_fph_on = e && atoi(e) > 0;
        fph_mark(-1);   /* the clocks start here */
    }
    fph_mark(FPH_TAIL);
    prof_start("root");         /* the Shift+F3 profiler sections follow Minecraft.runGameLoop's */
    Event ev;
    if (!g_forge_input_hook) {
        while (plat_poll_event(&ev)) handle_event(g, &ev);
    } else {
        /* [fgmisc] Display.update fills LWJGL's queues with the frame's events before Minecraft reads any of them:
         * the Forge layer's Keyboard and Mouse get them all first, and the engine then takes each as it handles it
         * (a mod's handler that calls Keyboard.next() takes the next one itself, as under LWJGL) */
        Event batch[64];
        int n;
        do {
            n = 0;
            while (n < 64 && plat_poll_event(&batch[n])) n++;
            for (int i = 0; i < n; i++) g_forge_input_hook(g, &batch[i], 0);
            for (int i = 0; i < n; i++) if (g_forge_input_hook(g, &batch[i], 1)) handle_event(g, &batch[i]);
        } while (n == 64);
        g_forge_input_hook(g, NULL, 2);
    }
    fph_mark(FPH_EVENTS);
    prof_start("scheduledExecutables");
    net_poll(g);                /* Minecraft.runGameLoop: the queued packet tasks, every frame before the ticks */
    sync_client_difficulty(g);
    mods_client_frame();        /* and what the mods' server-side handlers queued for this side (mods.h) */
    run_pending_launch(g);      /* [fgmisc] a world a mod's screen asked for */
    if (g_view_pending) {       /* sc.view (options.h): a mod moved the render distance or its maximum */
        g_view_pending = 0;
        if (g->world) { RenderSettings rs = render_settings(); chunks_settings_changed(&rs); }
    }
    prof_end();
    fph_mark(FPH_PACKETS);
    double now = plat_time();
    g->tick_accum += (now - last) * 20.0;
    /* Timer.elapsedPartialTicks: the frame's time on Minecraft.getSystemTime's millisecond clock, in ticks */
    g->tick_length = (float)(floor(now * 1000.0) - floor(last * 1000.0)) / 50.0f;
    last = now;
    /* Timer.updateTimer: at most 10 ticks of backlog, the rest is dropped. The integrated server is on this
     * thread (vanilla gives it its own, so a slow server tick never holds up a client frame), which makes the
     * vanilla "run every elapsed tick before rendering" rule freeze the picture for up to ten slow ticks in a
     * row. So a frame runs the ticks it owes only while they fit in TICK_FRAME_BUDGET (the first always runs);
     * the rest stay owed and run in the next frames, with a frame drawn between them. The tick rate is still 20 Hz
     * whenever the ticks and the frames fit in the time; when they do not, the game falls behind, as an
     * overloaded vanilla server does ("Can't keep up!"). */
    if (g->tick_accum > 10.0) {
        static double last_warn = -1e9;
        if (g->world && !g->is_game_paused && now - last_warn >= 15.0) {   /* MinecraftServer.run: every 15 s at most */
            log_warn("Can't keep up! Is the server overloaded? Running %.0fms or %.0f ticks behind",
                     g->tick_accum * 50.0, g->tick_accum);
            last_warn = now;
        }
        g->tick_accum = 10.0;
    }
    double t_ticks = plat_time();
    prof_start("tick");
    {
        enum { TICK_FRAME_BUDGET_MS = 25 };
        static double tick_cost = 0.0;   /* running estimate of one tick, seconds */
        int ran = 0;
        while (g->tick_accum >= 1.0) {
            double spent = plat_time() - t_ticks;
            if (ran > 0 && spent + tick_cost > TICK_FRAME_BUDGET_MS / 1000.0) break;
            double t0 = plat_time();
            (void)mods_tick_lock_waited();   /* only the tick's own waits count below */
            run_tick(g);
            double dt = plat_time() - t0;
            tick_cost = tick_cost > 0.0 ? tick_cost * 0.8 + dt * 0.2 : dt;
            g->tick_accum -= 1.0;
            /* With Lua mods the tick event waits for the server's tick lock (mods.h, THREADING). The two clocks
             * both run at 20 Hz, so a client tick that fell inside a server tick would fall inside the next one
             * too, and wait again, every tick: the wait is taken off the client's clock instead (and 2 ms more,
             * the server's own jitter), which puts the next tick after the server's. The picture is not moved -
             * the frame was late by the wait anyway. Only a short wait after a tick that did not wait (a server
             * that is behind runs its ticks back to back, and there is nothing to step past), and at most once a
             * second: the clocks do not drift apart, so one step holds, and the client's tick rate can lose no
             * more than the 27 ms a step is even if something keeps undoing it. */
            static int waited_before, since_step = 20;
            double waited = mods_tick_lock_waited();
            if (since_step < 20) since_step++;
            if (waited > 0.0 && waited < 0.025 && !waited_before && since_step >= 20) {
                g->tick_accum -= (waited + 0.002) * 20.0;
                if (g->tick_accum < 0.0) g->tick_accum = 0.0;
                since_step = 0;
            }
            waited_before = waited > 0.0;
            ran++;
        }
    }
    prof_end_start("preRenderErrors");
    check_gl_error("Pre render");   /* Minecraft.checkGLError */
    prof_end();
    g_prof_ticks += plat_time() - t_ticks;
    fph_mark(FPH_TICKS);
    /* ticks still owed: draw the newest tick's state rather than extrapolating past it. Pausing freezes the
     * fraction the world is drawn at (Minecraft.renderPartialTicksPaused) and unpausing puts it back into the
     * timer, as runGameLoop does when isGamePaused changes. */
    {
        static int was_paused;
        static float paused_partial;
        float live = g->tick_accum < 1.0 ? (float)g->tick_accum : 1.0f;
        if (g->is_game_paused != was_paused) {
            if (g->is_game_paused) paused_partial = g->partial;
            else g->tick_accum = floor(g->tick_accum) + (double)paused_partial;
            was_paused = g->is_game_paused;
            live = g->tick_accum < 1.0 ? (float)g->tick_accum : 1.0f;
        }
        g->partial = g->is_game_paused ? paused_partial : live;
    }
    if (script_count) script_run(g, frame);
    /* the mods' drawing callbacks for the whole frame, recorded before it is drawn (mod_lua_ext.c, THE FRAME'S
     * RECORDINGS) - the passes render_frame will draw: the world's two when there is a world, the HUD's unless F1
     * hides the overlay. After that the frame needs nothing of the server's tick lock, so a server that stood
     * aside for this frame's ticks (mods_lock_yield) may go on now rather than when the frame is on screen. */
    if (g_mods_draw_frame_hook) {
        int passes = 0;
        if (g->world && g->player) {
            passes = 1 << MOD_PASS_TILES | 1 << MOD_PASS_WORLD;
            if (!g_options.hide_gui || g->screen) passes |= 1 << MOD_PASS_HUD;
        }
        g_mods_draw_frame_hook(passes, g->partial, g->scaled_width, g->scaled_height);
    }
    mods_lock_turn_end();
    if (g_anim_ticks_owed > 0) {
        double ta = plat_time();
        models_tick_animations_n(g_anim_ticks_owed);
        g_anim_ticks_owed = 0;
        g_anim_seconds += plat_time() - ta;   /* SC_FRAMELOG's "anim" */
    }
    g->frame_id++;
    double t_frame = plat_time();
    g_render_start = t_frame;
    prof_start("sound");        /* runGameLoop: SoundHandler.setListener, after preRenderErrors and before render */
    sound_update(g->player ? &g->player->e : NULL, g->partial);
    prof_end();
    prof_start("render");
    prof_start("display");
    prof_end();
    prof_end_start("gameRenderer");   /* render_frame moves on to root.toasts itself */
    fph_mark(FPH_PRE);
    render_frame(g, g->partial);
    fph_mark(FPH_GUI);
    prof_end();
    prof_end();                 /* root: the pie chart reads the sections here, then a second root follows */
    gui_profiler_frame(g);      /* Minecraft.displayDebugInfo (Shift+F3) */
    prof_start("root");
    prof_start("display_update");
    double t_swap = plat_time();
    gpt_mark("gui");
    plat_swap_buffers();
    fph_mark(FPH_SWAP);
    gpt_frame_end();
    mods_lock_turn_end();       /* mods.h: the frame is on screen, the server may have the bus lock back */
    prof_end();
    check_gl_error("Post render");
    g_prof_frame += plat_time() - t_frame;
    frame_log(now, t_swap - t_frame, plat_time() - t_swap);
    stream_log(g);
    gui_frame_timer_mark();     /* Minecraft.frameTimer.addFrame, for the Alt+F3 lagometer */
    frame++;
    if (frame == 1) startup_mark("first frame");
    g->frame_counter++;
    if (plat_time() - g->fps_time >= 1.0) {
        g->fps = g->frame_counter;
        g->frame_counter = 0;
        g->debug_chunk_updates = chunks_take_updated_count();   /* RenderChunk.renderChunksUpdated, reset */
        if (frames_arg) {
            ChunkStats cs;
            chunks_stats(&cs);
            log_info("fps %d, sections %d/%d visible, built %d, quads %d", g->fps, cs.sections_visible, cs.sections_total, cs.sections_built_last, cs.quads);
        }
        g->fps_time = plat_time();
    }
    if (frames_arg && frame >= frames_arg) {
        if (shot_arg) {
            render_frame(g, g->partial);
            int w = g->display_width, h = g->display_height;
            uint8_t *px = xmalloc((size_t)w * h * 4);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
            uint8_t *flip = xmalloc((size_t)w * h * 4);
            for (int y = 0; y < h; y++) {
                memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
                for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
            }
            png_write(shot_arg, flip, w, h);
            free(px); free(flip);
        }
        g->running = 0;
    }
    /* Minecraft.runGameLoop: Display.sync(getLimitFramerate()) whenever that is below the slider's maximum -
     * with vsync on as well, and 30 on a menu with no world whatever the slider says. The main menu's
     * panorama turns by partialTicks a frame, so without the 30 it spins at the monitor's rate. */
    int fps_limit = (!g->world && g->screen) ? 30 : g_options.max_fps;
    if (g_ultrafps) fps_limit = ultra_frame_cap(fps_limit, !g->world && g->screen, g->focused);   /* ultrafps.h */
    if (fps_limit < 260) {
        double target = 1.0 / (double)fps_limit;
        double spent = plat_time() - now;
        prof_start("fpslimit_wait");
        if (spent < target) plat_sleep_ms((int)((target - spent) * 1000.0));
        prof_end();
    }
    prof_end();                 /* root */
    *last_time = last;
    *frames_drawn = frame;
}

/* The dedicated server build (-DSC_SERVER) has its own main(), in server_main.c. game.c is still linked there -
 * the server uses g_game, game_chat, the world session helpers and the hooks above - so the client's main is
 * renamed out of the way rather than dropped, and nothing in that build calls it. */
#ifdef SC_SERVER
#define main slopcraft_client_main
int main(int argc, char **argv);   /* its prototype, for -Wmissing-prototypes */
#endif
int main(int argc, char **argv) {
    Game *g = &g_game;
    g_startup_t0 = plat_time();
    thread_guard_set_client();     /* util.h: everything client-side belongs to this thread (SC_THREADGUARD=1) */
    thread_priority_main();        /* util.h: above the workers (Windows) */
    /* Math.random's new Random(): seedUniquifier ^ System.nanoTime */
    java_math_random_seed((int64_t)(UINT64_C(8682522807148012) * UINT64_C(1181783497276652981)) ^ (int64_t)(plat_time() * 1e9) ^
                          (int64_t)time(NULL));
    g_memory_reserve = calloc(10485760, 1);   /* Minecraft.memoryReserve = new byte[10485760] */
    g_util_oom_hook = game_oom_hook;
    memset(g, 0, sizeof *g);
    CommandLine cl;
    const char *prog = prog_name(argv[0]);
    int status = parse_command_line(argc, argv, prog, &cl);
    if (status >= 0) return status;
    status = early_setup(g, &cl, argv);
    if (status >= 0) return status;
    const char *opt_path = open_game_dir(g, &cl);
    int closed_while_loading = start_engine(g, &cl);
    open_first_world(g, &cl);

    g->running = !closed_while_loading && !g_closed_at_login;
    double last = plat_time();
    g->fps_time = last;
    int frame = 0;
    while (g->running) run_frame(g, &cl, &last, &frame);
    if (net_active()) net_disconnect(g, NULL);
    lod_reset();                /* a mod's horizon: its workers read the save and stop before the server does */
    /* Minecraft.shutdownMinecraftApplet -> loadWorld(null): the world belongs to the integrated server, and
     * stopping it is what saves it (the client's world above is a WorldClient). */
    if (server_is_running()) server_stop();
    if (g->world) {
        sb_close();             /* the client's scoreboard mirror */
        chunks_shutdown();
        maps_free(g->world);
        world_close(g->world);
    }
    options_save(&g_options, opt_path);
    ultra_save_current();
    forge_shutdown();
    sound_shutdown();
    mods_shutdown();
    plat_shutdown();
    return 0;
}
