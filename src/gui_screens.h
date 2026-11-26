/* gui_screens.h - internal helpers shared by gui_menus.c / gui_options.c / gui_chat.c / gui_sign.c:
 * GuiScreen button list, GuiSlot scrolling list, GuiYesNo and screen re-creation for "back" navigation. */
#ifndef SC_GUI_SCREENS_H
#define SC_GUI_SCREENS_H

#include "gui.h"

/* ---- GuiScreen.buttonList ---- */
#define MAX_BUTTONS 48
typedef struct ButtonList {
    Button b[MAX_BUTTONS];
    int n;
    int selected;          /* index of the pressed button (GuiScreen.selectedButton) or -1 */
} ButtonList;
void    bl_clear(ButtonList *l);
Button *bl_add(ButtonList *l, int id, int x, int y, int w, int h, const char *label);
Button *bl_find(ButtonList *l, int id);
void    bl_draw(ButtonList *l, int mx, int my);
/* GuiScreen.mouseClicked's loop (Forge's): [forgegui4] every button of l the press is on, in its order - Pre
 * (game.c screen_button_pre; cancelled, the loop ends), the click, the screen's actionPerformed (act) with the button
 * Pre left, Post - then, when l is the screen's buttonList and it keeps no button elsewhere, the mods' (game.c
 * screen_mods_press). 0 when no button was acted on, 1 when one was, 2 when the screen is no longer up (its data
 * gone: do not touch it). */
int bl_press(ButtonList *l, int mx, int my, int button, ScreenAction act);

/* ---- GuiSlot / GuiListExtended ---- */
typedef struct ScrollList ScrollList;
struct ScrollList {
    int width, height, top, bottom, left, right;
    int slot_height, header_padding;
    int list_width, scrollbar_x;
    float amount;
    int initial_click_y;
    float scroll_multiplier;
    int enabled;
    int mouse_x, mouse_y;
    int size;
    int selected;          /* isSelected index (selection box), -1 none */
    int show_selection_box;
    void *ctx;
    /* drawEntry(index, x, y, listWidth, slotHeight(-4), mouseX, mouseY, hovered) */
    void (*draw_entry)(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered);
    /* GuiSlot.drawListHeader(insideLeft, insideTop) when set (before the entries, under the overlays) */
    void (*draw_header)(ScrollList *l, int x, int y);
};
void sl_init(ScrollList *l, int width, int height, int top, int bottom, int slot_height, int list_width, int scrollbar_x);
void sl_draw(ScrollList *l, Game *g, int mx, int my);                 /* GuiSlot.drawScreen + handleMouseInput drag/scroll */
int  sl_index_at(ScrollList *l, int mx, int my);                       /* getSlotIndexFromScreenCoords */
int  sl_mouse_in_bounds(ScrollList *l, int my);                        /* isMouseYWithinSlotBounds */
int  sl_entry_x(ScrollList *l);                                        /* left + width/2 - listWidth/2 + 2 */
int  sl_entry_y(ScrollList *l, int index);
void sl_wheel(ScrollList *l, int delta);

/* ---- GuiYesNo ---- */
typedef void (*YesNoCallback)(Game *g, int yes, int id, const char *arg);
Screen *screen_yes_no(YesNoCallback cb, const char *line1, const char *line2, const char *yes, const char *no, int id, const char *arg, int button_delay);
/* FML's GuiConfirmation (StartupQuery.confirm): text of '\n' separated lines over Yes / No; cb gets arg */
Screen *screen_startup_query(YesNoCallback cb, const char *text, const char *arg);
/* GuiConfirmOpenLink: "Yes" / "Copy to Clipboard" / "No" (trusted: "Open in browser" / copy / "Cancel" without the
 * security warning); the callback gets yes = 1 only for the first button. Nothing is opened here. */
Screen *screen_confirm_open_link(YesNoCallback cb, const char *link, int id, const char *arg, int trusted);

/* ---- a text component's events on any screen (gui_chat.c) ---- */
struct NetTextEvent;
/* GuiScreen.handleComponentClick for the component whose events are ev (NULL: none): shift held gives the insertion
 * to set_text(s, text, 0) and is not used; OPEN_URL (with "Web Links" on) goes through GuiConfirmOpenLink when
 * "Prompt on Links" is on, whose answer shows reopen(arg) again (confirmClicked's displayGuiScreen(this)), OPEN_FILE
 * opens, SUGGEST_COMMAND is set_text(s, value, 1), RUN_COMMAND is sendChatMessage(value, false). set_text NULL is
 * GuiScreen.setText (nothing). 1 when the click was used. */
int  gui_component_click(Screen *s, Game *g, const struct NetTextEvent *ev, void (*set_text)(Screen *s, const char *text, int replace),
                         Screen *(*reopen)(const char *arg), const char *arg);
/* GuiScreen.handleComponentHover: show_text, show_item, show_entity (advanced tooltips only) at mx, my */
void gui_component_hover(Screen *s, Game *g, const struct NetTextEvent *ev, int mx, int my);

/* ---- navigation: recreate a screen of a known class (screens are freed when replaced) ---- */
extern const ScreenClass MAIN_MENU_CLASS, WORLD_SELECT_CLASS, CREATE_WORLD_CLASS, PAUSE_CLASS, GAME_OVER_CLASS;
extern const ScreenClass OPTIONS_CLASS, VIDEO_SETTINGS_CLASS, CONTROLS_CLASS, SOUNDS_CLASS;
Screen *screen_recreate(const ScreenClass *cls, const ScreenClass *parent_cls);
Screen *screen_options_for(const ScreenClass *parent_cls);
const ScreenClass *screen_options_parent(const Screen *options_screen);
Screen *screen_sounds(Screen *parent);

/* ---- gui_customize.c: the world generator editors reached from GuiCreateWorld's "Customize" button ---- */
Screen *screen_create_flat_world(const char *preset);        /* GuiCreateFlatWorld */
Screen *screen_customize_world(const char *settings);        /* GuiCustomizeWorldScreen */
Screen *screen_customize_presets(void);                      /* GuiScreenCustomizePresets */
Screen *screen_creative_inventory(void);                     /* GuiContainerCreative (gui_inventory.c) */
/* GuiCreateWorld keeps its state across a trip to those screens (screens are freed when replaced) */
Screen *screen_create_world_resume(void);
void gui_create_world_set_options(const char *generator_options);

/* ---- gui_options.c: sub screens of GuiOptions ---- */
Screen *screen_language(Screen *parent);        /* GuiLanguage */
Screen *screen_chat_options(Screen *parent);    /* GuiScreenOptionsChat */
Screen *screen_resource_packs(Screen *parent);  /* GuiScreenResourcePacks (gui_resourcepacks.c) */
Screen *screen_skin_customisation(Screen *parent);  /* GuiCustomizeSkin */

/* ---- gui_chat.c ---- */
/* net.minecraft.util.TabCompleter, shared by GuiChat (ChatTabCompleter: hasTargetBlock = false, the target is the
 * block under the crosshair, the candidates are printed as chat line 1) and the command block editors (hasTargetBlock
 * = true, the target is the command block). Single player asks commands_tab_complete_at directly (the integrated
 * server's answer); on a server CPacketTabComplete is sent and tabcomp_poll applies SPacketTabComplete. */
#define TC_MAX 64
typedef struct TabCompleter {
    int has_target_block;      /* hasTargetBlock */
    int chat;                  /* ChatTabCompleter: getTargetBlockPos = objectMouseOver, complete() prints the list */
    int did_complete, requested, idx, count;
    char words[TC_MAX][64];
    int serial;                /* g_net.completion_serial when the request was sent (multiplayer) */
    int tx, ty, tz;            /* getTargetBlockPos of a command block editor */
} TabCompleter;
void tabcomp_key(TabCompleter *tc, TextField *t, int key);   /* keyTyped prologue: resetRequested, complete / resetDidComplete */
void tabcomp_poll(TabCompleter *tc, TextField *t);           /* ITabCompleter.setCompletions from SPacketTabComplete */
int  gui_screen_is_chat(const Screen *s);          /* GuiChat or its subclass GuiSleepMP (GuiNewChat.getChatOpen) */

/* ---- net_lan.c: LanServerDetector / LanServerList for GuiMultiplayer ---- */
#define LAN_MAX_SERVERS 64
typedef struct LanServer {           /* LanServerInfo */
    char motd[256];
    char address[320];               /* "<sender ip>:<announced port>" */
    double last_seen;
    double last_click;               /* ServerListEntryLanDetected.lastClickTime (GUI copy only) */
} LanServer;
int  lan_detector_start(void);       /* joins 224.0.2.60:4445 and clears the list; 0 = unavailable (logged) */
void lan_detector_stop(void);
void lan_detector_poll(void);        /* receives pending announcements (call every tick) */
int  lan_was_updated(void);          /* LanServerList.getWasUpdated / setWasNotUpdated */
void lan_set_not_updated(void);
int  lan_server_count(void);
const LanServer *lan_server_at(int i);
void lan_clear(void);
/* ThreadLanServerPing.getMotdFromPingResponse / getAdFromPingResponse; returns 1 when the announcement has a port */
int  lan_parse_ping(const char *msg, char *motd, size_t motd_len, char *ad, size_t ad_len);
void lan_add_server(const char *msg, const char *host_address);   /* LanServerList.addServer */

/* GuiScreenAddServer.addressFilter: the address field takes an edit only when IDN.toASCII accepts the host part */
int gui_add_server_address_ok(const char *text);

/* ---- server_lan.c: GuiShareToLan, the pause menu's "Open to LAN" ---- */
Screen *screen_share_to_lan(void);

/* ---- gui_menus.c ---- */
Screen *screen_demo(void);                 /* GuiScreenDemo: the demo's welcome */
Screen *screen_memory_error(void);         /* GuiMemoryErrorScreen: after running out of memory */
Screen *screen_main_menu_resume(void);     /* back to the same GuiMainMenu (splash kept) */
/* GuiModList, the main menu's "Mods" button: the Lua mods that loaded and failed, plus the Forge layer's jars */
Screen *screen_mod_list(void);
Screen *screen_mod_list_back(void);   /* the Mods screen again with the "SlopCraft" entry picked */
extern const ScreenClass MOD_LIST_CLASS;
void gui_menu_displayed(Game *g);          /* displayGuiScreen(GuiMainMenu / GuiMultiplayer) side effects */
/* ---- gui_chat.c: GuiNewChat.clearChatMessages and NarratorChatListener ---- */
void gui_chat_clear(Game *g, int sent);
void gui_chat_add_sent(const char *msg);                   /* GuiNewChat.addToSentMessages */
int  gui_chat_sent(const char ***out);                     /* GuiNewChat.getSentMessages */
/* narrator.c: text2speech's Narrator - init at start-up, active() when the system has a speech engine, say() queues,
 * clear() empties the queue */
void narrator_start(void);   /* the engine search, on the narrator's thread, early (narrator.c) */
void narrator_init(void);
int  narrator_active(void);
void narrator_say(const char *text);
void narrator_clear(void);
void narrator_announce_mode(int mode);     /* NarratorChatListener.announceMode (the SystemToast) */
void narrator_chat(int type, const char *narrate_text);   /* NarratorChatListener.say for ChatType CHAT (0) / SYSTEM (1) */
/* ---- gui_options.c ---- */
/* [fgmisc] GameSettings' option calls by GameSettings.Options ordinal (getOptionFloatValue, getOptionOrdinalValue,
 * getKeyBinding, setOptionFloatValue, setOptionValue), and what follows a field a mod set (options.txt key) */
float gui_option_float(int opt);
int   gui_option_bool(int opt);
void  gui_option_label(int opt, char *out, size_t n);
void  gui_option_set_float(Game *g, int opt, float f);
void  gui_option_cycle(Game *g, int opt, int n);
void  gui_option_changed(Game *g, const char *key);
Screen *screen_snooper(Screen *parent);    /* GuiSnooper */
/* UltraFPS (gui_ultrafps.c, ultrafps.h): the settings screen Video Settings opens, which goes back to a Video Settings
 * whose GuiOptions goes back to options_parent; and the chunk renderer told the settings changed, as Graphics does */
Screen *screen_ultrafps_settings(const ScreenClass *options_parent);
Screen *screen_video_settings_back(const ScreenClass *options_parent);
/* the same screen as the Config of the Mods screen's "SlopCraft" entry (normal mode's way to it), which goes back
 * to the Mods screen with that entry picked */
Screen *screen_slopcraft_settings_from_mods(void);
void gui_apply_render_settings(Game *g);
/* ---- misc ---- */
void gui_save_options(Game *g);
void gui_draw_string(const char *s, int x, int y, uint32_t color);    /* Gui.drawString (with shadow) */
void gui_panorama_draw(Game *g, float timer);                           /* GuiMainMenu.renderSkybox */

/* gui_inventory.c: the creative screen's selected tab (vanilla's CreativeTabs index; a mod's tabs from 12) */
int gui_creative_selected_tab(void);
int gui_item_creative_tab(int item_id);   /* Item.getCreativeTab as a CreativeTabs index, -1 none */
int gui_item_sub_damages(int item_id, int *out, int max);   /* getSubItems(SEARCH)'s metadata values */

#endif
