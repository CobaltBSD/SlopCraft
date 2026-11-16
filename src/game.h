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
    void (*close)(Screen *s, Game *g);                       /* onGuiClosed; free s->data */
    int  pauses_game;                                        /* doesGuiPauseGame */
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
enum { GSE_OPEN, GSE_DRAW, GSE_MOUSE, GSE_RELEASE, GSE_KEY, GSE_WHEEL, GSE_CLOSE, GSE_KEY_POST };
/* [luaevents] the Lua mods' MouseInputEvent.Post, after the screen had a press, a release or the wheel (the Forge
 * layer's hook never sees these: mods_event_gui_screen only) */
enum { GSE_MOUSE_POST = 16, GSE_RELEASE_POST, GSE_WHEEL_POST };
extern int (*g_forge_screen_event_hook)(Game *g, int what, int a, int b, int c, float partial);
/* [fgmisc] LWJGL's Keyboard and Mouse queues, which the Forge layer's stand-ins keep as LWJGL fills them: each frame's
 * window events are queued there first (op 0, Display.update), then taken one at a time as the engine handles each
 * (op 1, Minecraft's while (Keyboard.next()) / (Mouse.next())), which makes it the current event a handler reads; 0
 * from op 1 means a mod's own next() took it, and the engine does not handle it. op 2, once a frame after the events:
 * the pointer's position, for a move event when it moved. NULL without the layer. */
extern int (*g_forge_input_hook)(Game *g, const Event *ev, int op);

struct Screen {
    const ScreenClass *cls;
    int width, height;          /* scaled size */
    void *data;
};

typedef struct ChatLine { char text[512]; int created_tick; int id; } ChatLine;   /* id: GuiNewChat chatLineID, 0 = none */

struct Game {
    int running;
    char root[1024];            /* game directory root containing libraries/, assets/, 1.12.2/ */
    char game_dir[1100];        /* <root>/1.12.2 */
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

#endif
