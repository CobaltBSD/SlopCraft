/* gui.h - FontRenderer, Gui drawing helpers, widgets (GuiButton, GuiSlider, GuiTextField), I18n, and the in-game HUD. */
#ifndef SC_GUI_H
#define SC_GUI_H

#include <stdint.h>
#include "game.h"

#define FONT_HEIGHT 9

/* ---- font (FontRenderer). Strings are UTF-8 and may contain section-sign formatting codes. ---- */
void font_init(int force_unicode);
int  font_draw(const char *s, float x, float y, uint32_t color);          /* returns end x */
int  font_draw_shadow(const char *s, float x, float y, uint32_t color);
void font_draw_centered(const char *s, int cx, int y, uint32_t color);   /* drawCenteredString (with shadow) */
int  font_width(const char *s);
int  font_char_width(uint32_t cp);
/* trims to width, writes into out (listFormattedStringToWidth / trimStringToWidth) */
void font_trim(const char *s, int width, char *out, int out_len);
/* word-wraps into lines separated by '\n' written into out; returns line count */
int  font_wrap(const char *s, int width, char *out, int out_len);

/* ---- I18n (lang/en_us.lang or selected language) ---- */
void i18n_load(const char *lang);                                        /* also re-reads on a resource reload */
int  i18n_is_unicode(void);                                               /* Locale.isUnicode */
int  gui_is_unicode(void);                                                /* Minecraft.isUnicode (+ forceUnicodeFont) */
const char *i18n(const char *key);                                        /* returns key if missing */
const char *i18n_fmt(const char *key, ...);                               /* %s/%d/%1$s formats; static rotating buffer */
void i18n_put(const char *key, const char *value);                        /* mods.c: add or replace one entry */
int  i18n_has(const char *key);

/* ---- drawing helpers (Gui / GuiScreen) in scaled GUI coordinates ---- */
void gui_begin_2d(Game *g);                                               /* ortho setup like EntityRenderer.setupOverlayRendering */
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
int  slider_press(Slider *s, int mx, int my);                             /* starts drag; returns 1 if changed */
void slider_drag(Slider *s, int mx);

#define TEXTFIELD_MAX 32500      /* GuiCommandBlock's setMaxStringLength(32500), the longest field vanilla uses */
typedef struct TextField {
    int x, y, w, h;
    char text[TEXTFIELD_MAX + 1];
    int max_len, cursor, sel_end, line_scroll, focused, enabled, bordered, cursor_counter;
} TextField;
void textfield_init(TextField *t, int x, int y, int w, int h, int max_len);
void textfield_draw(TextField *t);
int  textfield_key(TextField *t, int key, uint32_t chr);                  /* returns 1 if consumed */
void textfield_click(TextField *t, int mx, int my, int button);
void textfield_tick(TextField *t);
void textfield_set(TextField *t, const char *s);

/* ---- potion effects shown by the HUD and by the inventory screen (Potion / PotionEffect) ---- */
typedef struct GuiEffect { int potion, duration, amplifier, ambient, particles; } GuiEffect;
#define GUI_MAX_EFFECTS 32   /* more than the 27 potions a living entity can have active at once */
/* the player's active effects, sorted by PotionEffect.compareTo (ascending); returns the count written */
int  gui_player_effects(Game *g, GuiEffect *out, int max);
int  gui_potion_icon_index(int potion);      /* Potion.getStatusIconIndex, -1 when the potion has no icon */
int  gui_potion_beneficial(int potion);      /* Potion.isBeneficial */
const char *gui_potion_duration_string(int ticks, char *out, int len);   /* Potion.getPotionDurationString */
float gui_player_absorption(Game *g);        /* EntityLivingBase.getAbsorptionAmount */

/* ---- InventoryEnderChest of the local player (gui_containers.c); player.c persists it as "EnderItems" ---- */
ItemStack *gui_ender_items(void);                 /* the 27 slots */
void gui_ender_items_load(const Nbt *player_tag); /* call from player_load(p, tag) */
void gui_ender_items_save(Nbt *player_tag);       /* call from player_save(p, name) on the returned compound */

/* GuiSleepMP (gui_chat.c). game.c opens it from its tick when no screen is open and the player sleeps:
 *   if (!g->screen && g->player && g->player->sleeping && g->world) game_display_screen(g, screen_sleep_mp());
 * The screen closes itself once the player leaves the bed. */
Screen *screen_sleep_mp(void);

/* RecipeToast.addOrUpdate (gui_advancements.c): "New Recipes Unlocked!" toast cycling through the unlocked outputs.
 * advancements.c calls it where a recipe becomes unlocked (adv_trigger_recipe_unlocked). */
void toasts_add_recipe(int item_id, int damage);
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

/* ---- GuiErrorScreen (gui_menus.c) ---- */
Screen *screen_error(const char *title, const char *message);

/* ---- HUD (GuiIngame) ---- */
void hud_draw(Game *g, float partial);
void hud_tick(Game *g);
/* F3 extras: Minecraft.frameTimer.addFrame (call once per game loop iteration, feeds the Alt+F3 lagometer), the
 * Shift+F3 profiler pie (Minecraft.displayDebugInfo, call after the frame is drawn and before the swap; it also
 * turns the profiler on and off) and its 0-9 section navigation (updateDebugProfilerName) */
void gui_frame_timer_mark(void);
void gui_profiler_frame(Game *g);
void gui_debug_profiler_select(int n);
/* GuiNewChat.getChatComponent geometry: index into Game.chat of the message under the mouse while the chat is open,
 * and the pixel column inside that message's full text; -1 when none. */
int  hud_chat_line_at(Game *g, int mouse_x, int mouse_y, int *out_col);
/* GuiIngame.displayTitle: a title (re)starts the timer, a subtitle only replaces the text, NULL / NULL with all
 * times < 0 clears, NULL / NULL with times only changes the timings (restarting a title that is showing).
 * fade_in / stay / fade_out < 0 keep the current value. */
void hud_display_title(const char *title, const char *subtitle, int fade_in, int stay, int fade_out);
/* GuiIngame.setOverlayMessage / setRecordPlayingMessage (animate_color = the rainbow "Now playing" tint) */
void hud_set_overlay_message(Game *g, const char *msg, int animate_color);

#endif
