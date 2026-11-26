/* game.h - the client (net.minecraft.client.Minecraft): main loop state, screens, world session. */
#ifndef SC_GAME_H
#define SC_GAME_H

#include "world.h"
#include "player.h"
#include "options.h"
#include "platform.h"

typedef struct Screen Screen;
typedef struct Game Game;

/* GuiScreen vtable. Coordinates are in scaled GUI pixels (ScaledResolution). */
typedef struct ScreenClass {
    const char *name;
    void (*init)(Screen *s, Game *g);                        /* initGui: (re)layout; called on open and resize */
    void (*draw)(Screen *s, Game *g, int mouse_x, int mouse_y, float partial);
    void (*tick)(Screen *s, Game *g);                        /* updateScreen, 20 Hz */
    void (*key)(Screen *s, Game *g, int key, uint32_t chr);  /* keyTyped: key = KEY_* or 0 with chr for text */
    void (*mouse_down)(Screen *s, Game *g, int x, int y, int button);
    void (*mouse_up)(Screen *s, Game *g, int x, int y, int button);
    void (*mouse_drag)(Screen *s, Game *g, int x, int y, int button);
    void (*wheel)(Screen *s, Game *g, int delta);
    void (*close)(Screen *s, Game *g);                       /* free s->data (the whole onGuiClosed without closed) */
    int  pauses_game;                                        /* doesGuiPauseGame */
    /* [forgegui5] onGuiClosed's effects beyond freeing (a container's close, a sign's update, the options saved), run
     * when the screen goes (Minecraft.displayGuiScreen); close then only frees. A screen replaced while its
     * mouseClicked runs is closed then, but freed (close) once the press is over (game.c screen_release). */
    void (*closed)(Screen *s, Game *g);
} ScreenClass;

/* the Forge layer's GuiOpenEvent for one of the engine's own screens, by its vanilla class name (NULL: none, the
 * game resumes): 0 opens it, 1 means a mod cancelled it or put a screen of its own up instead, 2 that it asked for
 * none. g_forge_screen_event_posted is set while the Forge layer opens a screen it has posted the event for itself.
 * NULL without the Forge layer. */
extern int (*g_forge_screen_open_hook)(Game *g, const char *vanilla_name);
extern int g_forge_screen_event_posted;
/* the Forge layer's GuiScreenEvents for the engine's own screen in g->screen, by what happens to it: GSE_OPEN (it
 * opened or was resized: InitGuiEvent), GSE_DRAW (it drew itself, a and b the mouse: DrawScreenEvent, and what the
 * mods draw over it), GSE_MOUSE (a press at a, b of button c), GSE_RELEASE, GSE_KEY (key a, char b), GSE_WHEEL (a
 * notches) - each of those 1 when a mod took the input, which the screen then does not get - GSE_CLOSE, and
 * GSE_KEY_POST (the screen has had key a, char b and is still up: KeyboardInputEvent.Post). NULL without the
 * layer. */
enum { GSE_OPEN, GSE_DRAW, GSE_MOUSE, GSE_RELEASE, GSE_KEY, GSE_WHEEL, GSE_CLOSE, GSE_KEY_POST,
       GSE_INIT_POST, GSE_ACTION_PRE, GSE_ACTION_POST, GSE_MOD_PRESS };
/* GuiScreen.setWorldAndResolution as Forge patches it: GSE_OPEN is InitGuiEvent.Pre, before initGui (a 1 when the
 * screen is laid out again, its old buttonList still there; the answer 1 when a handler cancelled it - initGui and
 * the list's clear() are skipped), GSE_INIT_POST InitGuiEvent.Post after it (a 1 when the list was cleared). Forge's
 * GuiScreen.mouseClicked for a button of the screen's own list (g->screen->buttons, below): GSE_ACTION_PRE
 * (ActionPerformedEvent.Pre, a = the button's serial; 1 = cancelled, and g_screen_action_serial the button
 * setButton left, 0 a mod's) before the screen acts on it, GSE_ACTION_POST (a = that serial) after. */
extern unsigned g_screen_action_serial;
/* [forgegui3] GuiScreen.mouseClicked's loop past the screen's own buttons, over the Forge mods' (a, b the press;
 * [forgegui4] c the first of them, by its place among the Forge mods' buttons, the loop is at): GSE_MOD_PRESS answers
 * 1 when the Pre of the first from there the press is on was cancelled (the loop ends), else 0 with
 * g_screen_mod_pressed set when one was pressed - its place among them + 1, where the loop goes on from (its sound
 * played; g_screen_action_serial / the mod's stand-in the button setButton left, as after GSE_ACTION_PRE) - and
 * GSE_ACTION_POST (a = 0 for a mod's) owed after its action */
extern int g_screen_mod_pressed;
/* [luaevents] the Lua mods' MouseInputEvent.Post, after the screen had a press, a release or the wheel (the Forge
 * layer's hook never sees these: mods_event_gui_screen only) */
enum { GSE_MOUSE_POST = 16, GSE_RELEASE_POST, GSE_WHEEL_POST };
/* [forgegui5] GSE_CLOSE's a: 1 for the screen a press is under way on (game_screen_mouse_down), whose loop goes on
 * over it - the mods keep their view of it and their buttons on it for that; GSE_OLD or'ed into what the Forge layer's
 * Guis gets (forge_ext.c) for an event of that loop (GSE_ACTION_PRE, GSE_MOD_PRESS) once another screen replaced it */
enum { GSE_OLD = 64 };
extern int (*g_forge_screen_event_hook)(Game *g, int what, int a, int b, int c, float partial);
/* [fgmisc] LWJGL's Keyboard and Mouse queues, which the Forge layer's stand-ins keep as LWJGL fills them: each frame's
 * window events are queued there first (op 0, Display.update), then taken one at a time as the engine handles each
 * (op 1, Minecraft's while (Keyboard.next()) / (Mouse.next())), which makes it the current event a handler reads; 0
 * from op 1 means a mod's own next() took it, and the engine does not handle it. op 2, once a frame after the events:
 * the pointer's position, for a move event when it moved. NULL without the layer. */
extern int (*g_forge_input_hook)(Game *g, const Event *ev, int op);

struct ButtonList;
struct Button;
struct Screen {
    const ScreenClass *cls;
    int width, height;          /* scaled size */
    void *data;
    /* GuiScreen.buttonList: the screen's own list (gui_screens.h), the one its initGui first fills (bl_clear / bl_add,
     * recorded by game.c's screen_init); NULL for a screen that keeps its buttons otherwise */
    struct ButtonList *buttons;
    /* [forgegui2] the rest of GuiScreen.buttonList: buttons the screen keeps elsewhere (an options screen's sliders
     * and option buttons, a container's recipe-book button, the creative screen's page buttons), registered by its
     * initGui with screen_button_ref, after the ButtonList's in the list */
    struct Button *refs[48];
    int nrefs;
};

/* [forgegui] the screen's own buttons as the mods see them in GuiScreen.buttonList (InitGuiEvent,
 * ActionPerformedEvent; the Lua API and the Forge layer alike): read, and set back - the list becomes the buttons
 * given, matched by serial (Button.serial) in that order with their fields changed, the others removed. */
#define MAX_SCREEN_BUTTONS 48   /* gui_screens.h MAX_BUTTONS */
typedef struct ScreenButton { unsigned serial; int id, x, y, w, h, enabled, visible; char label[128]; } ScreenButton;
int  screen_buttons_get(const Screen *s, ScreenButton *out, int max);   /* the count (at most max); 0 for none */
void screen_buttons_set(Screen *s, const ScreenButton *in, int n);
/* gui_screens.h bl_clear / bl_add: the list a screen's initGui fills becomes s->buttons */
void screen_buttons_seen(struct ButtonList *l);
/* gui_screens.h bl_press: ActionPerformedEvent.Pre for button i of l when l is the screen's own list: the index in l
 * of the button the screen acts on, -1 none (cancelled: no sound, no other button), -2 another (the press sound;
 * [forgegui2] the button the screen acts on in g_screen_action_button, NULL for none: one of its own outside l, or a
 * mod's that setButton picked); i itself for any other list */
extern struct Button *g_screen_action_button;
int  screen_button_pre(struct ButtonList *l, int i);
/* [forgegui2] a button the screen keeps outside a ButtonList is in its buttonList (called while its initGui runs;
 * nothing otherwise), and GuiScreen.mouseClicked for one just pressed: ActionPerformedEvent.Pre on both buses, 0
 * when cancelled (no sound, the press loop ends), else 1 with *act the button the screen's actionPerformed gets - b,
 * another of its own the handlers' setButton picked, a mod's (screen_action_mod_button's stand-in, its id what the
 * screen switches on) or NULL (none); ActionPerformedEvent.Post follows once the screen has acted. A button that is
 * not the screen's is passed through (*act = b). */
void screen_button_ref(struct Button *b);
int  screen_button_act(struct Button *b, struct Button **act);
/* the mod's button (a Lua mod's or a Forge mod's) an ActionPerformedEvent.Pre handler's setButton picked: what the
 * screen's actionPerformed is handed (mods.c, forge_ext.c call this from their Pre) */
void screen_action_mod_button(int id, int x, int y, int w, int h, int enabled, int visible, const char *label);
/* a press of mouse button key (MOUSE_*) on the screen that is up, at mx, my in its scaled coordinates: the mods'
 * MouseInputEvent, their buttons, the screen's mouseClicked and its own buttons' ActionPerformedEvent */
void game_screen_mouse_down(Game *g, int mx, int my, int key);
/* [forgegui4] GuiScreen.actionPerformed of the screen that is up, for one button of mouseClicked's loop: its own,
 * or a mod's stand-in (its id what the screen switches on - nothing for an id it does not know) */
typedef void (*ScreenAction)(Screen *s, Game *g, struct Button *b);
/* [forgegui4] Forge's GuiScreen.mouseClicked hands every button of buttonList the press is on to actionPerformed, in
 * the list's order: after a button's Pre (screen_button_act / screen_button_pre) and its click sound, the screen's
 * actionPerformed with the button Pre left (act(s, g, b); nothing for b NULL), then ActionPerformedEvent.Post while
 * the screen is up. 1 when the screen is still up (the loop goes on), 0 when it is not (the loop's screen is gone). */
int  screen_button_done(ScreenAction act, struct Button *b);
/* [forgegui4] the screen up now as an identity a loop compares after an action (0 for none) - [forgegui5] while a
 * press is under way (game_screen_mouse_down), the press's screen, which lives until the press is over even when an
 * action put another screen up: the loop goes on over it as Forge's mouseClicked goes on over the old screen object */
unsigned screen_shown(void);
/* [forgegui5] the screen the GuiScreenEvents posted now are for (the hooks', Engine.screenButtons', the Lua list's):
 * the one that is up, or - while the press's loop goes on over a screen another one replaced, outside
 * game_display_screen - that old screen (screen_event_old 1) */
Screen *screen_event_screen(void);
int screen_event_old(void);
/* [forgegui5] s is the screen a press is under way on: put another screen up, it is closed but lives (its data too)
 * until the press is over - an actionPerformed may go on with it as vanilla's goes on with its old screen object */
int screen_press_keeps(const Screen *s);
/* [forgegui5] the screen GuiScreen.mouseClicked's loop runs on: the press's (replaced or not), else the one up */
Screen *screen_loop_screen(void);
/* [forgegui4] the loop over buttons a screen keeps outside a ButtonList (bs[0..n), in buttonList's order), then the
 * mods' (screen_mods_press): each the press is on (GuiButton.mousePressed: button_hit) gets its Pre (cancelled: the
 * loop ends), the click, act and Post (screen_button_done). 0 when no button was acted on, 1 when one was, 2 when the
 * screen is no longer up. Nothing once the press's loop has ended. */
int  screen_buttons_click(struct Button *const *bs, int n, int mx, int my, ScreenAction act);
/* [forgegui3] GuiScreen.mouseClicked's loop past the screen's own buttons: the mods' buttons in its buttonList (the
 * Forge layer's, then the Lua mods'), for a left press under way in game_screen_mouse_down - [forgegui4] every one the
 * press is on, in the list's order: ActionPerformedEvent.Pre (cancelled: the loop ends), its click sound, the
 * screen's actionPerformed (act) with the button Pre left (the mod's stand-in, or one of the screen's own a
 * handler's setButton picked), ActionPerformedEvent.Post. A screen calls it where its own buttons' loop ends
 * (gui_screens.h bl_press does for its ButtonList when it keeps no button elsewhere; a container screen's
 * cs_mouse_down where GuiContainer.mouseClicked calls super.mouseClicked); where a screen did not reach it,
 * game_screen_mouse_down runs it after the screen had the press, acting on nothing. 0 when no button was pressed, 1
 * when one was, 2 when the screen is no longer up; 0 outside a press, and once the loop has run or ended. */
int  screen_mods_press(int mx, int my, ScreenAction act);
/* [forgegui4] the screen's mouseClicked returned before calling super.mouseClicked (GuiChat's component click,
 * GuiControls' key being bound or its key list's button, GuiContainerCreative's tab, GuiInventory's and
 * GuiCrafting's recipe book): the loop over buttonList does not run - none of the mods' buttons is pressed */
void screen_press_consumed(void);
/* [forgegui3] "this.buttonList.add(b)" outside initGui (GuiBeacon.updateScreen's power buttons): b joins the buttons
 * the screen that is up keeps elsewhere, after the others; and "this.buttonList.clear()" outside
 * setWorldAndResolution (GuiBeacon.actionPerformed): its buttons kept elsewhere and the mods' buttons leave the list.
 * g_screen_list_clears counts those clears, which the Lua list and the Forge layer's view follow. */
void screen_button_add(struct Button *b);
void screen_buttons_clear(void);
extern unsigned g_screen_list_clears;

typedef struct ChatLine { char text[512]; int created_tick; int id; } ChatLine;   /* id: GuiNewChat chatLineID, 0 = none */

struct Game {
    int running;
    char root[1024];            /* the data root: resources/, assets/, libraries/ (game_find_root, --root) */
    char game_dir[1100];        /* the game directory: the current directory, or --gamedir */
    int display_width, display_height;
    int scale_factor, scaled_width, scaled_height;   /* ScaledResolution */
    int focused;
    World *world;
    Player *player;
    Screen *screen;             /* NULL when in game */
    int in_game_has_focus;
    double tick_accum;
    int64_t ticks;
    float partial;
    float tick_length;          /* Minecraft.getTickLength: this frame's Timer.elapsedPartialTicks (ms / 50) */
    int left_click_counter, right_click_delay_timer;
    RayHit hit;                 /* objectMouseOver */
    int fps, frame_counter;
    unsigned frame_id, chunk_req_frame;   /* chunk loading runs at most once per rendered frame */
    int saving;                           /* an incremental autosave sweep is in progress */
    int death_announced;                  /* the death message for the current death is in chat */
    double fps_time;
    int debug_fps_quads;
    int debug_chunk_updates;    /* RenderChunk.renderChunksUpdated over the last second (Minecraft.debug) */
    ChatLine chat[100];
    int chat_count;
    char status_message[256];
    int status_message_time;
    char title_overlay[256];    /* action bar */
    int title_overlay_time;
    int hotbar_highlight_ticks;
    int prev_hotbar_item;
    int is_game_paused;
    int autosave_timer;
    char world_folder[256];     /* folder name under saves/ */
    int stats_open_container;   /* gui kind of open container or -1 */
};

extern Game g_game;

/* The build identifier: the F3 overlay's first right-hand line and what --version prints, so the two agree.
 * SLOPCRAFT_GIT may be passed in CFLAGS as a string literal (-DSLOPCRAFT_GIT='"g1a2b3c"'); without it the build
 * date stands in, which is all a from-scratch tree with no version number has. */
#ifdef SLOPCRAFT_GIT
#define SLOPCRAFT_BUILD SLOPCRAFT_GIT
#else
#define SLOPCRAFT_BUILD __DATE__
#endif

/* screen management (Minecraft.displayGuiScreen) */
void game_display_screen(Game *g, Screen *s);   /* NULL closes to game (or main menu when no world) */
/* a Forge mod's screen shown over the one that is up, which with keep stays open behind it (a container screen
 * under JEI's recipes, as vanilla's displayGuiScreen leaves the container open) until game_resume_screen puts it
 * back or another screen replaces the mod's; game_kept_screen is that screen, NULL none */
void game_display_screen_over(Game *g, Screen *s, int keep);
Screen *game_kept_screen(void);
void game_resume_screen(Game *g);
Screen *screen_new(const ScreenClass *cls, void *data);

/* worlds */
int  game_load_world(Game *g, const char *folder_name);   /* folder under saves/ */
int  game_script_key_held(int key);   /* a key the --script ops hold down (key / keyup), besides the keyboard's */
int  game_script_button_held(int button);   /* a mouse button the --script ops hold down (down / up) */
int  game_script_mouse(int *x, int *y);   /* the pointer a --script "mouse" op put (window pixels); 0: none */
int  game_create_world(Game *g, const char *folder_name, const char *display_name, int64_t seed, int game_type, const char *generator);
/* Full GuiCreateWorld settings (hardcore, cheats, structures, bonus chest, generator options) */
int  game_create_world_with(Game *g, const char *folder_name, const char *display_name, const WorldSettings *ws);
void game_leave_world(Game *g);                           /* saves & returns to main menu */
/* Minecraft.resize: the display's size, the screen laid out again */
void game_resize(Game *g, int width, int height);
/* Minecraft.launchIntegratedServer from a mod: the folder's world, or a new one of ws, at the start of the next frame */
void game_request_launch(const char *folder, const char *name, const WorldSettings *ws);
/* Minecraft.isDemo: started with --demo (the demo world, its main menu buttons, its HUD timer) */
int game_launch_demo(Game *g);   /* the main menu's "Play Demo World" */
int  game_is_demo(void);
void game_set_demo(int on);
/* Minecraft.setIngameFocus (on: the mouse grabbed, when the window has the focus) / setIngameNotInFocus */
void game_set_ingame_focus(Game *g, int on);
/* Does the integrated server tick on a thread of its own (server.h)? It does by default, as vanilla's does;
 * --no-server-thread / SC_SERVER_THREAD=0 puts its tick back on the frame loop. Single player always runs through
 * the server over a loopback connection either way; this only moves the server's clock. Set before a world is
 * opened. */
void game_set_server_thread(int on);
int  game_server_thread_enabled(void);
void game_chat(Game *g, const char *fmt, ...);
/* WorldClient.updateBlocks: the cave mood sound walk (called by run_tick); world_client_ambience_ticks reads
 * ambienceTicks and sets it when set >= 0 (tests) */
void world_client_update_blocks(Game *g);
int  world_client_ambience_ticks(int set);
/* GuiNewChat.printChatMessageWithOptionalDeletion: removes the earlier lines with the same non-zero id first */
void game_chat_id(Game *g, int id, const char *text);
void game_run_command(Game *g, const char *line);         /* "/gamemode 1" etc. */
void game_screenshot(Game *g);

/* screens implemented in gui_screens*.c */
Screen *screen_main_menu(void);
Screen *screen_world_select(void);
Screen *screen_create_world(void);
Screen *screen_pause(void);
Screen *screen_options(Screen *parent);
Screen *screen_video_settings(Screen *parent);
Screen *screen_controls(Screen *parent);
Screen *screen_chat(const char *initial);
Screen *screen_inventory(void);            /* survival inventory or creative inventory depending on game mode */
Screen *screen_container(int gui_kind, int x, int y, int z);
Screen *screen_sign_editor(int x, int y, int z);
Screen *screen_game_over(void);
void screen_game_over_set_cause(const char *msg);   /* SPacketCombatEvent(ENTITY_DIED)'s message */
Screen *screen_loading(const char *title);
/* LoadingScreenRenderer.setLoadingProgress (gui_menus.c): draws one loading frame; progress < 0 draws no bar */
void gui_draw_loading_screen(Game *g, const char *title, const char *message, int progress);
int  game_present_frame(void);   /* r4: game.c - a frame a mod drew outside the frame loop, swapped onto the window */
/* Minecraft.loadWorld(null)'s empty loading screen, presented at once (game.c): before a world is saved and left */
void game_draw_leaving_frame(Game *g);

/* defined in game.c and used elsewhere (they had no prototype) */
void game_find_root(char *out, size_t n, const char *argv0);
void sound_play_ui(const char *name, float pitch);

/* dimension.c */
void dimension_tick(Game *g);

/* render_entities.c */
void render_hand(Game *g, float partial);
void render_block_break_hook(Game *g, int breaker, int x, int y, int z, int progress);
void render_block_damage(Game *g, float partial);
void render_weather(Game *g, float partial);
void render_world_border(Game *g, float partial);   /* RenderGlobal.renderWorldBorder */

#endif
