/* gui.h - FontRenderer, Gui drawing helpers, widgets (GuiButton, GuiSlider, GuiTextField) and the in-game HUD; I18n
 * itself is lang.h, included here. */
#ifndef SC_GUI_H
#define SC_GUI_H

#include <stddef.h>
#include <stdint.h>
#include "game.h"
#include "lang.h"

#define FONT_HEIGHT 9

/* ---- font (FontRenderer). Strings are UTF-8 and may contain section-sign formatting codes. ---- */
void font_init(int force_unicode);
int  font_draw(const char *s, float x, float y, uint32_t color);          /* returns end x */
int  font_draw_shadow(const char *s, float x, float y, uint32_t color);
void font_keep_run(int on);   /* 1: the next strings share one glyph run (gui.c); 0 before the last of them */
void font_draw_centered(const char *s, int cx, int y, uint32_t color);   /* drawCenteredString (with shadow) */
int  font_width(const char *s);
int  font_char_width(uint32_t cp);
void font_ascii_page(uint32_t codes[256], int widths[256]);   /* the ASCII page's code points and widths, copied */
/* trims to width, writes into out (listFormattedStringToWidth / trimStringToWidth) */
void font_trim(const char *s, int width, char *out, int out_len);
/* word-wraps into lines separated by '\n' written into out; returns line count */
int  font_wrap(const char *s, int width, char *out, int out_len);
/* FontRenderer.drawSplitString (no shadow; right-aligned lines with the bidi flag) */
void font_draw_split(const char *s, int x, int y, int width, uint32_t color);
/* GuiUtilRenderComponents.splitText(...)'s first line of a formatted component text (getFormattedText) */
void gui_split_first_line(const char *formatted, int width, int force_color, char *out, size_t n);
/* FontRenderer.setBidiFlag / getBidiFlag: right-to-left languages draw every string through bidiReorder */
void font_set_bidi(int on);
int  font_get_bidi(void);
/* FontRenderer.bidiReorder (gui_bidi.c, ICU4J 51.2's ArabicShaping + Bidi): UTF-8 in and out */
void font_bidi_reorder(const char *in, char *out, size_t out_max);

/* ---- the language as the GUI sees it (the translation table itself: lang.h) ---- */
int  gui_is_unicode(void);                                                /* Minecraft.isUnicode (+ forceUnicodeFont) */
int  gui_language_bidirectional(const char *code);                         /* Language.isBidirectional (gui_options.c) */

/* ---- drawing helpers (Gui / GuiScreen) in scaled GUI coordinates ---- */
void gui_begin_2d(Game *g);                                               /* ortho setup like EntityRenderer.setupOverlayRendering */
/* the same without its depth clear, where vanilla makes none or it could change no pixel (gui.c) */
void gui_begin_2d_keep_depth(Game *g);
void gui_draw_rect(int x0, int y0, int x1, int y1, uint32_t argb);
void gui_draw_gradient(int x0, int y0, int x1, int y1, uint32_t top, uint32_t bottom);
void gui_draw_tex(int x, int y, int u, int v, int w, int h);              /* drawTexturedModalRect, 256x256 textures */
void gui_draw_tex_scaled(int x, int y, float u, float v, int w, int h, int uw, int vh, float tex_w, float tex_h); /* drawScaledCustomSizeModalRect */
void gui_draw_background(Game *g, int tint);                              /* options_background dirt, or dim when in game */
void gui_draw_default_background(Game *g);                                /* drawDefaultBackground */
/* item stack in GUI (RenderItem.renderItemAndEffectIntoGUI + renderItemOverlays) */
void gui_draw_item(const ItemStack *st, int x, int y);
void gui_draw_item_overlay(const ItemStack *st, int x, int y);
void gui_draw_tooltip(Game *g, const char *const *lines, int count, int x, int y);
void gui_draw_item_tooltip(Game *g, const ItemStack *st, int x, int y);
char *gui_item_display_name(const ItemStack *st, char *out, int len);
/* ItemStack.getTooltip coloured like GuiScreen.getItemToolTip (rarity colour, then grey); returns the line count */
int  gui_item_tooltip_lines(const ItemStack *st, char out[][256], int max);

/* ---- widgets ---- */
typedef struct Button {
    int id, x, y, w, h;
    char label[128];
    int enabled, visible, hovered;
    /* [forgegui] the button's identity in GuiScreen.buttonList as the mods see it (game.h ScreenButton), and whether
     * a mod took it out of the list: kept where the screen finds it by id, but neither drawn nor pressed */
    unsigned serial;
    int removed;
} Button;
void button_init(Button *b, int id, int x, int y, int w, int h, const char *label);
void button_draw(Button *b, int mx, int my);
int  button_hit(const Button *b, int mx, int my);                         /* mousePressed (enabled & visible & inside) */
void gui_play_click(void);

typedef struct Slider {
    Button b;
    float value;           /* 0..1 */
    int dragging;
} Slider;
void slider_draw(Slider *s, int mx, int my);

#define TEXTFIELD_MAX 32500      /* GuiCommandBlock's setMaxStringLength(32500), the longest field vanilla uses */
typedef struct TextField {
    int x, y, w, h;
    char text[TEXTFIELD_MAX + 1];
    int max_len, cursor, sel_end, line_scroll, focused, enabled, bordered, cursor_counter;
    /* GuiTextField.setValidator: an edit whose result it refuses is not made (NULL takes everything) */
    int (*validator)(const char *text);
} TextField;
void textfield_init(TextField *t, int x, int y, int w, int h, int max_len);
void textfield_draw(TextField *t);
int  textfield_key(TextField *t, int key, uint32_t chr);                  /* returns 1 if consumed */
void textfield_click(TextField *t, int mx, int my, int button);
void textfield_tick(TextField *t);
void textfield_set(TextField *t, const char *s);
void textfield_write(TextField *t, const char *s);   /* writeText: at the cursor, replacing the selection */
int  text_u16_units(const char *s, int bytes);       /* String.length() (UTF-16 units) of the first `bytes` bytes */
void utf8_copy(char *dst, size_t n, const char *src); /* snprintf "%s" cut at a code point, never mid-sequence */

/* ---- potion effects shown by the HUD and by the inventory screen (Potion / PotionEffect) ---- */
typedef struct GuiEffect { int potion, duration, amplifier, ambient, particles; } GuiEffect;
#define GUI_MAX_EFFECTS 32   /* more than the 27 potions a living entity can have active at once */
/* the player's active effects, sorted by PotionEffect.compareTo (ascending); returns the count written */
int  gui_player_effects(Game *g, GuiEffect *out, int max);
int  gui_potion_icon_index(int potion);      /* Potion.getStatusIconIndex, -1 when the potion has no icon */
int  gui_potion_beneficial(int potion);      /* Potion.isBeneficial */
const char *gui_potion_duration_string(int ticks, char *out, int len);   /* Potion.getPotionDurationString */
float gui_player_absorption(Game *g);        /* EntityLivingBase.getAbsorptionAmount */

/* ---- CreativeSettings (gui_inventory.c): the saved hotbars of hotbar.nbt, read at start-up; hotbar key n with the
 * load / save toolbar key held (creative, no screen) is GuiContainerCreative.handleHotbarSnapshots ---- */
void creative_settings_read(Game *g);
void gui_handle_hotbar_snapshot(Game *g, int n, int load, int save);

/* GuiSleepMP (gui_chat.c). game.c opens it from its tick when no screen is open and the player sleeps:
 *   if (!g->screen && g->player && g->player->sleeping && g->world) game_display_screen(g, screen_sleep_mp());
 * The screen closes itself once the player leaves the bed. */
Screen *screen_sleep_mp(void);

/* RecipeToast.addOrUpdate (gui_advancements.c): "New Recipes Unlocked!" toast cycling through the unlocked outputs.
 * advancements.c calls it where a recipe becomes unlocked (adv_trigger_recipe_unlocked). */
void toasts_add_recipe(int item_id, int damage);
void recipe_book_recipes_updated(void);   /* gui_recipebook.c: IRecipeShownListener.recipesUpdated */
/* SystemToast.addOrUpdate (type: 0 TUTORIAL_HINT, 1 NARRATOR_TOGGLE); subtitle may be NULL */
enum { SYSTEM_TOAST_TUTORIAL_HINT, SYSTEM_TOAST_NARRATOR_TOGGLE };
void toasts_system(int type, const char *title, const char *subtitle);
/* TutorialToast (icon: 0 MOVEMENT_KEYS, 1 MOUSE, 2 TREE, 3 RECIPE_BOOK, 4 WOODEN_PLANKS) queued on the GuiToast; the
 * handle drives TutorialToast.hide / setProgress while the toast is queued or visible */
enum { TOAST_ICON_MOVEMENT_KEYS, TOAST_ICON_MOUSE, TOAST_ICON_TREE, TOAST_ICON_RECIPE_BOOK, TOAST_ICON_WOODEN_PLANKS };
int  toasts_add_tutorial(int icon, const char *title, const char *subtitle, int has_progress);
void toasts_tutorial_hide(int id);
void toasts_tutorial_progress(int id, float progress);
int  toasts_tutorial_visible(int id);   /* still queued or on screen (tests) */
int  toasts_queued_count(void);         /* visible + queued toasts (tests) */

/* ---- GuiSpectator + SpectatorMenu (gui_spectator.c). game.c routes spectator input here (Minecraft.java):
 *   processKeyBinds, hotbar key i while spectating      : gui_spectator_hotbar_selected(i);   (instead of current_item)
 *   runTickMouse, middle button pressed while spectating : gui_spectator_middle_click();       (instead of keys_on_press)
 *   mouse wheel while spectating, d = wheel > 0 ? 1 : -1 : if (gui_spectator_menu_active()) gui_spectator_scroll(-d);
 *                                                          else fly_speed = clamp(fly_speed + d * 0.005f, 0, 0.2f);
 * The HUD draws the menu in place of the hotbar. */
void gui_spectator_hotbar_selected(int slot);
void gui_spectator_middle_click(void);
void gui_spectator_scroll(int dir);
int  gui_spectator_menu_active(void);
void gui_spectator_draw_hotbar(Game *g, float partial);   /* GuiSpectator.renderTooltip */
void gui_spectator_draw_selected(Game *g);                /* GuiSpectator.renderSelectedItem */
/* test access: highlighted slot (-1 none / menu closed), page, a slot's name and isEnabled */
int  gui_spectator_selected_slot(void);
int  gui_spectator_page(void);
const char *gui_spectator_slot_name(int slot);
int  gui_spectator_slot_enabled(int slot);

/* ---- resource packs (gui_resourcepacks.c) ---- */
void resourcepacks_init(Game *g);          /* new ResourcePackRepository: the packs selected in options.txt */
void game_refresh_resources(Game *g);      /* Minecraft.refreshResources: every resource listener reloads */

/* ---- Tutorial (tutorial.c; see its header for the vanilla call sites) ---- */
void tutorial_update(Game *g);
void tutorial_handle_movement(int forward, int back, int left, int right, int jump);
void tutorial_handle_mouse(int dx, int dy);
void tutorial_on_mouse_hover(Game *g);
void tutorial_on_hit_block(World *w, int x, int y, int z, BState state, float progress);
void tutorial_open_inventory(void);
void tutorial_handle_set_slot(const ItemStack *st);
void tutorial_client_stats_updated(void);        /* SPacketStatistics reached the client's StatisticsManager */
int  tutorial_current_step(void);                 /* TutorialSteps ordinal of the running step, -1 none */
void tutorial_set_step(int step);                 /* Tutorial.setStep */
void tutorial_sp_resync(Player *p);               /* single player: a click changed slots (no SPacketSetSlot) */
void tutorial_sp_detect_changes(Player *p);       /* single player: detectAndSendChanges after the server tick */

/* ---- GuiSubtitleOverlay (gui_subtitle.c): registers itself with sound.c while "Show Subtitles" is on ---- */
void gui_subtitles_draw(Game *g);
/* ISoundEventListener.soundPlay (also callable directly by tests): subtitle key from sounds.json, sound position */
void gui_subtitles_sound_played(const char *subtitle_key, double x, double y, double z);
int  gui_subtitles_count(void);

/* ---- GuiWinGame (gui_credits.c): the end poem (poem = 1) and / or the credits. on_finished runs when the credits
 * end or ESC is pressed (NetHandlerPlayClient: PERFORM_RESPAWN), then the screen closes; NULL = nothing. ---- */
Screen *screen_win_game(int poem, void (*on_finished)(Game *g));
/* the prepared lines (after PLAYERNAME substitution, scrambling and wrapping to 274 px), for tests */
int  gui_win_game_lines(int poem, const char *player_name, char ***out_lines);
void font_set_random_seed(int64_t seed);                  /* FontRenderer.fontRandom.setSeed (obfuscated text) */

/* ---- GuiCommandBlock / GuiEditCommandBlockMinecart / GuiEditStructure (gui_command.c) ----
 * screen_container(30, x, y, z) opens the command block editor; screen_container(31, x, y, z) the structure block
 * editor; screen_container(104, entity_id, 0, 0) the command block minecart editor. They read and write the tile /
 * entity NBT the vanilla server handlers (MC|AutoCmd, MC|AdvCmd, MC|Struct) write. */
Screen *screen_command_block(int x, int y, int z);
Screen *screen_command_block_minecart(int entity_id);
Screen *screen_structure_block(int x, int y, int z);
/* TileEntityStructure save / load / detectSize for the structure editor's SAVE / LOAD / DETECT buttons, installed by
 * the owner of structure templates (action 2 save, 3 load, 4 detect size). Returns 1 on success; for load, 0 means
 * "not found" and -1 "prepared" (load_prepare). NULL: every action reports failure. */
extern int (*g_structure_block_action)(World *w, int x, int y, int z, int action);
/* The vanilla server's handlers behind those screens, on world w for player p (gui_command.c): MC|AutoCmd,
 * MC|AdvCmd and MC|Struct. perm_ok is the permission-level half of EntityPlayer.canUseCommandBlock (the creative
 * half is checked here); reply(ctx, text) is the player's chat. Single player calls them from the screens and the
 * server from its custom payload handler (server_play.c). */
void command_block_apply(World *w, Player *p, int perm_ok, int x, int y, int z, const char *command, int track_output,
                         int mode, int conditional, int automatic, void (*reply)(void *ctx, const char *text), void *ctx);
void command_minecart_apply(World *w, Player *p, int perm_ok, int entity_id, const char *command, int track_output,
                            void (*reply)(void *ctx, const char *text), void *ctx);
void structure_block_apply(World *w, Player *p, int perm_ok, int x, int y, int z, int action, const char *mode,
                           const char *name, const int pos[3], const int size[3], const char *mirror, const char *rotation,
                           const char *metadata, int ignore_entities, int show_air, int show_bb, float integrity, int64_t seed,
                           void (*reply)(void *ctx, const char *text), void *ctx);

/* ---- the loading screen before the main menu (gui_splash.c): Minecraft.drawSplashScreen, or FML's SplashProgress
 * when Forge mods load (forge 1). Redrawn from splash_pump and the bars' calls, at most 30 times a second and only on
 * the client thread; on_event gets the window's resize and focus events meanwhile. splash_push / step / pop are
 * ProgressManager's (a bar's handle, 0 when nothing is shown); splash_progress is the same for the Forge layer's
 * Native.progress (op 0 push, returning the handle, 1 step, 2 pop). splash_finish returns 1 when the window was
 * closed during loading. ---- */
void splash_start(Game *g, int forge, void (*on_event)(Game *g, const Event *ev));
void splash_pump(void);
int  splash_push(const char *title, int steps);
void splash_step(int bar, const char *message);
void splash_pop(int bar);
int  splash_progress(int op, int bar, const char *text, int steps);
int  splash_finish(void);

/* ---- the first-run screen (gui_fetch.c): what a windowed client shows when the default resources are missing -
 * what is missing, where the files come from, about how much, Download and Quit; then the download's progress with
 * Cancel, or its failure with Retry and Quit. Runs its own loop on the open window (nothing of the game is up yet)
 * and draws with a built-in font, needing no asset. on_event gets the window's resize and focus events. script_op
 * (may be NULL) hands over the --script's "fetch" operations: 1 with the next one's argument when it is due by this
 * frame of the screen, 0 when none is due yet (or there is no script), -1 when a script is there and has nothing
 * more for the screen. Returns FETCH_SCREEN_DONE when the files are in place (assets_init will now succeed),
 * FETCH_SCREEN_QUIT when the player quit or closed the window (a download in flight is cancelled first), and
 * FETCH_SCREEN_UNATTENDED when a script runs the game and has no operation left to press anything with. ---- */
enum { FETCH_SCREEN_QUIT, FETCH_SCREEN_DONE, FETCH_SCREEN_UNATTENDED };
typedef struct {
    void (*on_event)(Game *g, const Event *ev);
    int (*script_op)(Game *g, int frame, char *arg, size_t n);
} FetchScreenHooks;
int fetch_screen_run(Game *g, const char *root, const FetchScreenHooks *hooks);

/* ---- GuiErrorScreen (gui_menus.c) ---- */
Screen *screen_error(const char *title, const char *message);
/* FML's error screen after loading (GuiModsMissing, or a registry that overflowed): severe 0 for the missing mods'
 * lines, 1 for an overflow's. Nothing on it leads on; see gui_menus.c */
Screen *screen_mod_loading_error(int severe, const char *const *lines, int count);
/* that one, or FML's StartupQuery asking about a world (screen_startup_query): what start-up leaves up */
int screen_is_startup_screen(const Screen *s);

/* ---- HUD (GuiIngame) ---- */
void hud_draw(Game *g, float partial);
/* [luaevents] RenderGameOverlayEvent.ElementType, by ordinal: the parts of the HUD a Lua mod's render_overlay_pre may
 * keep from being drawn (mods_event_render_overlay; hud_draw asks before each part) */
enum { HUD_EL_ALL, HUD_EL_HELMET, HUD_EL_PORTAL, HUD_EL_CROSSHAIRS, HUD_EL_BOSSHEALTH, HUD_EL_BOSSINFO, HUD_EL_ARMOR,
       HUD_EL_HEALTH, HUD_EL_FOOD, HUD_EL_AIR, HUD_EL_HOTBAR, HUD_EL_EXPERIENCE, HUD_EL_TEXT, HUD_EL_HEALTHMOUNT,
       HUD_EL_JUMPBAR, HUD_EL_CHAT, HUD_EL_PLAYER_LIST, HUD_EL_DEBUG, HUD_EL_POTION_ICONS, HUD_EL_SUBTITLES,
       HUD_EL_FPS_GRAPH, HUD_EL_VIGNETTE, HUD_EL_COUNT };
extern int (*g_hud_overlay_hook)(int element, int phase, float partial, int width, int height);   /* 0: Pre cancelled */
void hud_tick(Game *g);
/* F3 extras: Minecraft.frameTimer.addFrame (call once per game loop iteration, feeds the Alt+F3 lagometer), the
 * Shift+F3 profiler pie (Minecraft.displayDebugInfo, call after the frame is drawn and before the swap; it also
 * turns the profiler on and off) and its 0-9 section navigation (updateDebugProfilerName) */
void gui_frame_timer_mark(void);
void gui_profiler_frame(Game *g);
void gui_debug_profiler_select(int n);
/* GuiNewChat (gui.c): printChatMessageWithOptionalDeletion (game_chat / game_chat_id call it), refreshChat (a chat
 * option changed), clearChatMessages' lines, and getChatComponent for the open chat - the message under the pointer
 * and the byte offset in it of the component under the pointer, NULL for none */
void hud_chat_print(Game *g, const char *text, int id);
void hud_chat_refresh(Game *g);
void hud_chat_clear(Game *g);
const char *hud_chat_component_at(Game *g, int *out_src);
/* r4: the drawn lines and the messages as ITextComponent JSON, for a Forge mod's view of GuiNewChat's lists (gui.c) */
unsigned hud_chat_version(void);
int  hud_chat_scroll_state(int *scrolled);
int  hud_chat_drawn_line(int k, int *created, int *id, char *json, size_t n);
int  hud_chat_message_json(Game *g, int i, char *json, size_t n);
/* GuiIngame.displayTitle: a title (re)starts the timer, a subtitle only replaces the text, NULL / NULL with all
 * times < 0 clears, NULL / NULL with times only changes the timings (restarting a title that is showing).
 * fade_in / stay / fade_out < 0 keep the current value. */
void hud_display_title(const char *title, const char *subtitle, int fade_in, int stay, int fade_out);
void hud_set_default_title_times(void);   /* GuiIngame.setDefaultTitlesTimes */
/* GuiIngame.setOverlayMessage / setRecordPlayingMessage (animate_color = the rainbow "Now playing" tint) */
void hud_set_overlay_message(Game *g, const char *msg, int animate_color);

/* defined in gui.c and used elsewhere (they had no prototype) */
void chat_scroll(int lines);
void chat_reset_scroll(void);
int gui_ingame_update_counter(void);

/* gui_advancements.c */
struct Advancement;
void gui_advancement_toast_hook(Game *g, struct Advancement *a);

/* gui_command.c */
void gui_command_block_updated(Game *g, int x, int y, int z);

/* gui_sysinfo.c */
void sysinfo_memory(uint64_t *in_use, uint64_t *allocated, uint64_t *physical);
const char *sysinfo_cpu(void);

#endif
