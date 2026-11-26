/* gui_chat.c - GuiChat: the chat input line with sent-message history (GuiNewChat.getSentMessages), tab completion
 * (TabCompleter / ChatTabCompleter, shared with gui_command.c: CPacketTabComplete to the server, single player's
 * integrated one included; commands_tab_complete_at answers directly only where there is no connection at all, the
 * tests' in-process world) and the GuiNewChat scroll position used by the HUD chat drawing.
 *
 * Lines starting with '/' run through game_run_command, anything else is sent to the server as chat (single player
 * too: it runs over the loopback). Clicking a chat component runs GuiScreen.handleComponentClick: web links
 * (only with "Web Links" on) go through GuiConfirmOpenLink when "Prompt on Links" is on, then to the platform opener;
 * file links (the screenshot message) open directly.
 *
 * Also NarratorChatListener: the messages and the mode toasts go to narrator.c's text2speech narrator (SAPI on
 * Windows, as vanilla's NarratorWindows; eSpeak or speech-dispatcher elsewhere); where no engine is found it is
 * vanilla's NarratorDummy - never active, the option reads "Not available", and toggling it only shows the
 * "Narrator Disabled / Not available" toast. */
#include "gui_screens.h"
#include "mods.h"
#include "net.h"
#include "commands.h"
#include "scoreboard.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>


/* GuiNewChat.sentMessages: every line sent since the chat was last cleared */
static char **g_sent;
static int g_sent_count, g_sent_cap;

/* GuiNewChat.addToSentMessages: skips repeats of the last entry */
static void add_sent(const char *msg) {
    if (g_sent_count > 0 && !strcmp(g_sent[g_sent_count - 1], msg)) return;
    if (g_sent_count == g_sent_cap) {
        g_sent_cap = g_sent_cap ? g_sent_cap * 2 : 64;
        g_sent = xrealloc(g_sent, sizeof *g_sent * (size_t)g_sent_cap);
    }
    g_sent[g_sent_count++] = xstrdup(msg);
}

/* GuiNewChat.addToSentMessages / getSentMessages for the mod layers: add one (NULL: none), and the list */
void gui_chat_add_sent(const char *msg) { if (msg && *msg) add_sent(msg); }
int gui_chat_sent(const char ***out) { *out = (const char **)g_sent; return g_sent_count; }

/* GuiNewChat.clearChatMessages: the lines, and with sent the input history too (GuiMainMenu / GuiMultiplayer) */
void gui_chat_clear(Game *g, int sent) {
    hud_chat_clear(g);
    chat_reset_scroll();
    if (!sent) return;
    for (int i = 0; i < g_sent_count; i++) free(g_sent[i]);
    g_sent_count = 0;
}

/* ================================================================== NarratorChatListener (narrator.c speaks) */
static const char *const NARRATOR_MODES[4] = {"options.narrator.off", "options.narrator.all", "options.narrator.chat",
                                              "options.narrator.system"};

/* NarratorChatListener.announceMode: the queue cleared, "Narrator : <mode>" said, then the SystemToast */
void narrator_announce_mode(int mode) {
    const char *const *MODES = NARRATOR_MODES;
    char title[256];
    narrator_clear();
    snprintf(title, sizeof title, "%s : %s", i18n("options.narrator"), i18n(MODES[mode & 3]));
    narrator_say(title);
    if (narrator_active()) {
        snprintf(title, sizeof title, "%s", i18n(mode == 0 ? "narrator.toast.disabled" : "narrator.toast.enabled"));
        toasts_system(SYSTEM_TOAST_NARRATOR_TOGGLE, title, mode == 0 ? NULL : i18n(MODES[mode & 3]));
    } else {
        snprintf(title, sizeof title, "%s", i18n("narrator.toast.disabled"));
        toasts_system(SYSTEM_TOAST_NARRATOR_TOGGLE, title, i18n("options.narrator.notavailable"));
    }
}

/* NarratorChatListener.say(chatType, message): with the narrator on "All", or on "Chat" for player chat and
 * "System" for the rest, the message's unformatted text is spoken - player chat (chat.type.text) as
 * chat.type.text.narrate, "<name> says <message>". text is the formatted message, narrate_text the narration's. */
void narrator_chat(int type, const char *narrate_text) {
    int mode = g_options.narrator;
    if (mode == 0 || !narrator_active() || !narrate_text) return;
    if (mode == 1 || (mode == 2 && type == 0) || (mode == 3 && type == 1)) narrator_say(narrate_text);
}

/* GuiNewChat.scroll / resetScroll live with the drawn lines in gui.c (chat_scroll, chat_reset_scroll) */
extern int hud_chat_line_count;

/* ================================================================== TabCompleter (net.minecraft.util.TabCompleter) */
static int word_start(const TextField *t) {   /* getNthWordFromPosWS(-1, cursor, false) */
    int i = t->cursor;
    while (i > 0 && t->text[i - 1] != ' ') i--;
    return i;
}

static void tf_delete_to(TextField *t, int start) {   /* deleteFromCursor(0), then deleteFromCursor(start - cursor) */
    if (t->sel_end != t->cursor) {                     /* deleteFromCursor(0) removes a selection */
        int a = t->cursor < t->sel_end ? t->cursor : t->sel_end, b = t->cursor < t->sel_end ? t->sel_end : t->cursor;
        memmove(t->text + a, t->text + b, strlen(t->text + b) + 1);
        t->cursor = t->sel_end = a;
        start = word_start(t);
    }
    if (start >= t->cursor) return;
    memmove(t->text + start, t->text + t->cursor, strlen(t->text + t->cursor) + 1);
    t->cursor = t->sel_end = start;
}

static void tabcomp_complete(TabCompleter *tc, TextField *t);

/* [luagui] ClientCommandHandler.latestAutoComplete: the client commands' completions of the last request (grey, as
 * autoComplete formats them), which setCompletions puts in front of the server's */
int (*g_mods_client_complete_hook)(const char *line, char out[][64], int max);
static char g_latest_auto[TC_MAX][64];
static int g_latest_auto_n;

/* TextFormatting.getTextWithoutFormattingCodes: "\u00a7" and one of 0-9 a-f k-o r taken out, in place */
static void strip_formatting(char *s) {
    char *o = s;
    for (const char *p = s; *p; ) {
        if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xA7 && p[2] && strchr("0123456789abcdefklmnorABCDEFKLMNOR", p[2])) {
            p += 3;
            continue;
        }
        *o++ = *p++;
    }
    *o = 0;
}

/* TabCompleter.setCompletions */
static void tabcomp_set(TabCompleter *tc, TextField *t, char words_in[][64], int n_in) {
    if (!tc->requested) return;
    tc->did_complete = 0;
    tc->count = 0;
    /* Forge: newCompl = concat(ClientCommandHandler.instance.latestAutoComplete, newCompl) */
    static char words[TC_MAX][64];
    int n = 0;
    for (int i = 0; i < g_latest_auto_n && n < TC_MAX; i++) memcpy(words[n++], g_latest_auto[i], 64);
    for (int i = 0; i < n_in && n < TC_MAX; i++) memmove(words[n++], words_in[i], 64);
    for (int i = 0; i < n && tc->count < TC_MAX; i++) if (words[i][0]) utf8_copy(tc->words[tc->count++], 64, words[i]);
    char common[64] = "";
    if (n > 0) {   /* StringUtils.getCommonPrefix */
        utf8_copy(common, sizeof common, words[0]);
        for (int i = 1; i < n; i++) {
            int k = 0;
            while (common[k] && common[k] == words[i][k]) k++;
            while (k > 0 && ((unsigned char)common[k] & 0xC0) == 0x80) k--;   /* Java compares whole chars */
            common[k] = 0;
        }
    }
    strip_formatting(common);   /* Forge: s2 = TextFormatting.getTextWithoutFormattingCodes(s2) */
    const char *word = t->text + word_start(t);   /* substring(wordStart): to the end of the text */
    int same = 1;
    for (int k = 0; same; k++) {
        if (tolower((unsigned char)word[k]) != tolower((unsigned char)common[k])) same = 0;
        else if (!word[k]) break;
    }
    if (common[0] && !same) {
        tf_delete_to(t, word_start(t));
        textfield_write(t, common);   /* GuiTextField.writeText: UTF-16 maximum length, filtered */
    } else if (tc->count) {
        tc->did_complete = 1;
        tabcomp_complete(tc, t);
    }
}

/* TabCompleter.complete (+ ChatTabCompleter.complete) */
static void tabcomp_complete(TabCompleter *tc, TextField *t) {
    Game *g = &g_game;
    if (tc->did_complete) {
        tf_delete_to(t, word_start(t));
        if (tc->idx >= tc->count) tc->idx = 0;
    } else {
        tc->count = tc->idx = 0;
        char prefix[TEXTFIELD_MAX + 1];
        snprintf(prefix, sizeof prefix, "%.*s", t->cursor, t->text);
        if (!prefix[0]) return;
        /* requestCompletions: ClientCommandHandler.instance.autoComplete(prefix) first ([luagui]: in the chat only, as
         * it asks mc.currentScreen instanceof GuiChat), then CPacketTabComplete(prefix, getTargetBlockPos(),
         * hasTargetBlock) */
        g_latest_auto_n = tc->chat && prefix[0] == '/' && g_mods_client_complete_hook
                        ? g_mods_client_complete_hook(prefix + 1, g_latest_auto, TC_MAX) : 0;
        int has_pos = 1, x = tc->tx, y = tc->ty, z = tc->tz;
        if (tc->chat) {   /* ChatTabCompleter.getTargetBlockPos: the block under the crosshair, if any */
            has_pos = g->hit.type == HIT_BLOCK;
            x = g->hit.x; y = g->hit.y; z = g->hit.z;
        }
        tc->requested = 1;
        if (net_active()) {   /* the answer arrives in tabcomp_poll */
            net_send_tab_complete(prefix, tc->has_target_block, has_pos, x, y, z);
            tc->serial = g_net.completion_serial;
            return;
        }
        /* no connection (a test's in-process world): MinecraftServer.getTabCompletions answers at once */
        static char words[TC_MAX][64];
        int pos[3] = {x, y, z};
        int n = commands_tab_complete_at(g, prefix, tc->has_target_block, has_pos ? pos : NULL, words, TC_MAX);
        tabcomp_set(tc, t, words, n);
        return;
    }
    if (tc->count) {   /* Forge: setText(getTextWithoutFormattingCodes(completions.get(idx++))) */
        char w[64];
        snprintf(w, sizeof w, "%s", tc->words[tc->idx++]);
        strip_formatting(w);
        textfield_write(t, w);
    }
    /* ChatTabCompleter: more than one candidate prints the list as chat line 1 (replacing the previous list) */
    if (tc->chat && tc->count > 1) {
        char msg[1024];
        size_t k = 0;
        msg[0] = 0;
        for (int i = 0; i < tc->count && k + 1 < sizeof msg; i++)
            k += (size_t)snprintf(msg + k, sizeof msg - k, "%s%s", i ? ", " : "", tc->words[i]);
        game_chat_id(g, 1, msg);
    }
}

void tabcomp_poll(TabCompleter *tc, TextField *t) {
    if (!net_active() || !tc->requested || g_net.completion_serial == tc->serial) return;
    tc->serial = g_net.completion_serial;
    static char words[TC_MAX][64];
    int n = g_net.completion_count < TC_MAX ? g_net.completion_count : TC_MAX;
    for (int i = 0; i < n; i++) utf8_copy(words[i], 64, g_net.completions[i]);
    tabcomp_set(tc, t, words, n);
}

void tabcomp_key(TabCompleter *tc, TextField *t, int key) {
    tc->requested = 0;                  /* resetRequested */
    if (key == KEY_TAB) tabcomp_complete(tc, t);
    else tc->did_complete = 0;          /* resetDidComplete */
}

typedef struct {
    TextField input;
    char initial[257];
    char history_buffer[257];
    int history_cursor;
    int inited;
    TabCompleter comp;     /* GuiChat.tabCompleter (a ChatTabCompleter) */
    int sleep;             /* GuiSleepMP: the "Leave Bed" variant */
    ButtonList buttons;
} ChatData;

/* GuiChat.initGui (also on a resize, which starts over from the default text like vanilla) */
static void chat_init(Screen *s, Game *g) {
    (void)g;
    ChatData *d = s->data;
    d->history_cursor = g_sent_count;
    textfield_init(&d->input, 4, s->height - 12, s->width - 4, 12, 256);
    d->input.bordered = 0;
    d->input.focused = 1;
    textfield_set(&d->input, d->initial);
    memset(&d->comp, 0, sizeof d->comp);   /* a new ChatTabCompleter */
    d->comp.chat = 1;
    d->inited = 1;
    bl_clear(&d->buttons);
    if (d->sleep) bl_add(&d->buttons, 1, s->width / 2 - 100, s->height - 40, 200, 20, i18n("multiplayer.stopSleeping"));
}

/* GuiSleepMP.wakeFromSleep: CPacketEntityAction STOP_SLEEPING (the server wakes the player) */
static void sleep_wake(Game *g) {
    (void)g;
    net_send_entity_action(EA_STOP_SLEEPING);
}

static void chat_tick(Screen *s, Game *g) {
    ChatData *d = s->data;
    textfield_tick(&d->input);
    tabcomp_poll(&d->comp, &d->input);
    /* Minecraft.runTick: a GuiSleepMP closes itself once the player is no longer in bed */
    if (d->sleep && (!g->player || !g->player->sleeping)) game_display_screen(g, NULL);
}

static void chat_history(ChatData *d, int dir) {
    int n = clampi(d->history_cursor + dir, 0, g_sent_count);
    if (n == d->history_cursor) return;
    if (n == g_sent_count) {
        d->history_cursor = g_sent_count;
        textfield_set(&d->input, d->history_buffer);
        return;
    }
    if (d->history_cursor == g_sent_count) snprintf(d->history_buffer, sizeof d->history_buffer, "%s", d->input.text);
    textfield_set(&d->input, g_sent[n]);
    d->history_cursor = n;
}

/* [luaevents] mods.h: a Lua mod's client command (1 = it was one) */
int (*g_mods_client_command_hook)(const char *line);

/* GuiScreen.sendChatMessage(msg, addToChat). The mods' chat event and NetHandlerPlayServer.processChatMessage's
 * "<name> message" are the server's (server_play.c), single player's integrated one included. With no connection
 * at all - only a test's in-process world - the line is echoed the way that handler would print it. */
static void send_message_ex(Game *g, const char *msg, int add_to_history);

static void send_message_ex(Game *g, const char *msg, int add_to_history) {
    if (add_to_history) add_sent(msg);
    /* [luaevents] ClientCommandHandler.executeCommand, before the line goes to the server: a Lua mod's client command
     * (sc.commands.register{client = true}) is run here and the server never sees it */
    if (msg[0] == '/' && g_mods_client_command_hook && g_mods_client_command_hook(msg + 1)) return;
    if (msg[0] == '/') game_run_command(g, msg);
    else if (net_active()) net_send_chat(msg);
    else if (g->player) {
        /* chat.type.text with the player's display name, formatted by its scoreboard team */
        char name[160];
        sb_display_name(&g->player->e, sb_player_name(), name, sizeof name);
        game_chat(g, "%s", i18n_fmt("chat.type.text", name, msg));
    }
}

static void send_message(Game *g, const char *msg) { send_message_ex(g, msg, 1); }

/* GuiNewChat.getLineCount: one visible page of the chat window */
static int chat_page_lines(void) { return hud_chat_line_count; }

static void chat_key(Screen *s, Game *g, int key, uint32_t chr) {
    ChatData *d = s->data;
    tabcomp_key(&d->comp, &d->input, key);   /* GuiChat.keyTyped: resetRequested; Tab completes, other keys resetDidComplete */
    if (key == KEY_TAB) return;
    if (d->sleep && key == KEY_ESCAPE) {
        sleep_wake(g);
    } else if (d->sleep && (key == KEY_RETURN || key == 156)) {
        /* GuiSleepMP keeps the screen open after sending */
        char msg[257];
        const char *p = d->input.text;
        while (*p && (unsigned char)*p <= ' ') p++;
        snprintf(msg, sizeof msg, "%s", p);
        size_t l = strlen(msg);
        while (l && (unsigned char)msg[l - 1] <= ' ') msg[--l] = 0;
        textfield_set(&d->input, "");
        chat_reset_scroll();
        if (msg[0]) send_message(g, msg);
    } else if (key == KEY_ESCAPE) {
        game_display_screen(g, NULL);
    } else if (key == KEY_RETURN || key == 156) {
        /* Enter or keypad Enter: sendChatMessage, then displayGuiScreen(null) - in that order, so a screen the message
         * opens (a mod's client command) is closed again, as vanilla closes it */
        char msg[257];
        const char *p = d->input.text;
        while (*p && (unsigned char)*p <= ' ') p++;
        snprintf(msg, sizeof msg, "%s", p);
        size_t l = strlen(msg);
        while (l && (unsigned char)msg[l - 1] <= ' ') msg[--l] = 0;
        if (msg[0]) send_message(g, msg);
        game_display_screen(g, NULL);   /* frees this screen (or the one the message opened) */
    } else if (key == KEY_UP) {
        chat_history(d, -1);
    } else if (key == KEY_DOWN) {
        chat_history(d, 1);
    } else if (key == KEY_PRIOR) {
        chat_scroll(chat_page_lines() - 1);
    } else if (key == KEY_NEXT) {
        chat_scroll(-(chat_page_lines() - 1));
    } else {
        textfield_key(&d->input, key, chr);
    }
}

/* GuiScreen.handleComponentHover: show_item draws the item's tooltip (JsonToNBT of the value's text, then new
 * ItemStack(compound)), "Invalid Item!" when that is empty; show_entity, only with advanced tooltips (F3+H), its name,
 * "Type: <type>" when the compound has a string type, and its id, or "Invalid Entity!"; show_text the value wrapped to
 * max(width / 2, 200) (FontRenderer.listFormattedStringToWidth) */
void gui_component_hover(Screen *s, Game *g, const NetTextEvent *ev, int mx, int my) {
    if (!ev) return;
    if (ev->hover_action == NET_HOVER_ITEM) {
        Nbt *t = commands_parse_snbt(ev->hover, NULL, 0);
        ItemStack st = t ? stack_from_nbt(t) : stack_make(0, 0, 0);
        nbt_free(t);
        if (stack_empty(&st)) {
            const char *line = "\xC2\xA7" "cInvalid Item!";
            gui_draw_tooltip(g, &line, 1, mx, my);
        } else {
            gui_draw_item_tooltip(g, &st, mx, my);
        }
        stack_free(&st);
    } else if (ev->hover_action == NET_HOVER_ENTITY) {
        if (!g_options.advanced_tooltips) return;
        Nbt *t = commands_parse_snbt(ev->hover, NULL, 0);
        if (!t) {
            const char *line = "\xC2\xA7" "cInvalid Entity!";
            gui_draw_tooltip(g, &line, 1, mx, my);
            return;
        }
        char type[160];
        const char *lines[3];
        int n = 0;
        lines[n++] = nbt_string(t, "name", "");
        const Nbt *ty = nbt_get(t, "type");
        if (ty && ty->type == TAG_STRING) { snprintf(type, sizeof type, "Type: %s", ty->str ? ty->str : ""); lines[n++] = type; }
        lines[n++] = nbt_string(t, "id", "");
        gui_draw_tooltip(g, lines, n, mx, my);
        nbt_free(t);
    } else if (ev->hover_action == NET_HOVER_TEXT) {
        static char wrapped[4096];
        const char *lines[64];
        int n = 0;
        font_wrap(ev->hover, s->width / 2 > 200 ? s->width / 2 : 200, wrapped, sizeof wrapped);
        for (char *p = wrapped; n < 64;) {
            lines[n++] = p;
            char *nl = strchr(p, '\n');
            if (!nl) break;
            *nl = 0;
            p = nl + 1;
        }
        gui_draw_tooltip(g, lines, n, mx, my);
    }
}

static void chat_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ChatData *d = s->data;
    gui_draw_rect(2, s->height - 14, s->width - 2, s->height - 2, 0x80000000u);
    textfield_draw(&d->input);
    bl_draw(&d->buttons, mx, my);
    /* GuiChat.drawScreen: GuiScreen.handleComponentHover for the chat component under the cursor */
    const NetTextEvent *ev = chat_event_at(g, mx, my);
    if (ev && ev->hover_action != NET_HOVER_NONE) gui_component_hover(s, g, ev, mx, my);
}

/* GuiScreen.confirmClicked(31102009): open the remembered link (clickedLinkURI) on "Yes", then show the screen
 * again (displayGuiScreen(this): the screen's reopen makes it from the arg it gave; GuiChat's initGui restores its
 * default text) */
static char g_clicked_link[512];
static Screen *(*g_link_reopen)(const char *arg);
static void link_confirmed(Game *g, int yes, int id, const char *arg) {
    if (id != 31102009) return;
    if (yes && g_clicked_link[0]) plat_open_url(g_clicked_link);
    g_clicked_link[0] = 0;
    Screen *(*reopen)(const char *) = g_link_reopen;
    g_link_reopen = NULL;
    game_display_screen(g, reopen ? reopen(arg) : NULL);
}

/* java.net.URI: the scheme ("alpha *( alpha / digit / + / - / . )" before ':') or 0 when the text is not a URI */
static int uri_scheme(const char *s, char *scheme, size_t n) {
    for (const unsigned char *c = (const unsigned char *)s; *c; c++)
        if (*c <= ' ' || strchr("\"<>\\^`{|}", *c)) return 0;   /* URISyntaxException: illegal character */
    scheme[0] = 0;
    const char *colon = strchr(s, ':');
    if (!colon || colon == s || !isalpha((unsigned char)s[0])) return 1;   /* relative: no scheme */
    for (const char *c = s; c < colon; c++)
        if (!isalnum((unsigned char)*c) && *c != '+' && *c != '-' && *c != '.') return 1;
    size_t l = (size_t)(colon - s) < n - 1 ? (size_t)(colon - s) : n - 1;
    for (size_t i = 0; i < l; i++) scheme[i] = (char)tolower((unsigned char)s[i]);   /* toLowerCase(Locale.ROOT) */
    scheme[l] = 0;
    return 1;
}

/* gui_screens.h: GuiScreen.handleComponentClick; returns 1 when the click was used */
int gui_component_click(Screen *s, Game *g, const NetTextEvent *ev, void (*set_text)(Screen *s, const char *text, int replace),
                        Screen *(*reopen)(const char *arg), const char *arg) {
    if (!ev) return 0;
    if (plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT)) {
        /* the insertion goes to setText(text, false), and the click is not used */
        if (ev->insertion[0] && set_text) set_text(s, ev->insertion, 0);
        return 0;
    }
    if (ev->click == NET_CLICK_NONE) return 0;
    switch (ev->click) {
    case NET_CLICK_OPEN_URL: {
        if (!g_options.chat_links) return 0;
        char scheme[32];
        if (!uri_scheme(ev->value, scheme, sizeof scheme) || !scheme[0] || (strcmp(scheme, "http") && strcmp(scheme, "https"))) {
            log_warn("Can't open url for %s", ev->value);   /* URISyntaxException: missing / unsupported protocol */
            return 1;
        }
        if (g_options.chat_links_prompt) {
            snprintf(g_clicked_link, sizeof g_clicked_link, "%s", ev->value);
            g_link_reopen = reopen;
            game_display_screen(g, screen_confirm_open_link(link_confirmed, ev->value, 31102009, arg, 0));
        } else {
            plat_open_url(ev->value);
        }
        return 1;
    }
    case NET_CLICK_OPEN_FILE: plat_open_url(ev->value); return 1;
    case NET_CLICK_SUGGEST_COMMAND: if (set_text) set_text(s, ev->value, 1); return 1;
    case NET_CLICK_RUN_COMMAND: send_message_ex(g, ev->value, 0); return 1;
    default: log_warn("Don't know how to handle click event %d", ev->click); return 1;
    }
}

/* GuiChat.setText(text, replace): the whole input, or written in at the cursor */
static void chat_set_text(Screen *s, const char *text, int replace) {
    ChatData *d = s->data;
    if (replace) textfield_set(&d->input, text);
    else textfield_write(&d->input, text);
}

/* the chat (or GuiSleepMP) shown again after GuiConfirmOpenLink: arg is 'S' or 'C' and the default text */
static Screen *chat_reopen(const char *arg) { return arg[0] == 'S' ? screen_sleep_mp() : screen_chat(arg + 1); }

static int handle_component_click(Screen *s, Game *g, const NetTextEvent *ev) {
    ChatData *d = s->data;
    char arg[260];
    snprintf(arg, sizeof arg, "%c%s", d->sleep ? 'S' : 'C', d->initial);
    return gui_component_click(s, g, ev, chat_set_text, chat_reopen, arg);
}

/* GuiSleepMP.actionPerformed: id 1 wakes the player (GuiChat's is GuiScreen's: nothing) */
static void chat_action(Screen *s, Game *g, Button *b) {
    if (b->id == 1) sleep_wake(g);
}

static void chat_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ChatData *d = s->data;
    /* GuiChat.mouseClicked: the chat component under the mouse first, which handled returns before
     * super.mouseClicked - [forgegui4] no button of the list is pressed, the mods' neither */
    if (button == 0 && handle_component_click(s, g, chat_event_at(g, x, y))) { screen_press_consumed(); return; }
    /* then inputField.mouseClicked (setCanLoseFocus(false): it keeps the focus), then super.mouseClicked */
    textfield_click(&d->input, x, y, button);
    d->input.focused = 1;
    bl_press(&d->buttons, x, y, button, chat_action);
}

static void chat_wheel(Screen *s, Game *g, int delta) {
    (void)s; (void)g;
    if (delta == 0) return;
    int d = delta > 0 ? 1 : -1;
    if (!(plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT))) d *= 7;
    chat_scroll(d);
}

static void chat_closed(Screen *s, Game *g) {
    (void)s; (void)g;
    chat_reset_scroll();          /* GuiNewChat.resetScroll on close */
}

static void chat_close(Screen *s, Game *g) {
    (void)g;
    free(s->data);
    s->data = NULL;
}

static const ScreenClass CHAT_CLASS = {.name = "GuiChat", .init = chat_init, .draw = chat_draw, .tick = chat_tick,
    .key = chat_key, .mouse_down = chat_mouse_down, .wheel = chat_wheel, .close = chat_close, .pauses_game = 0,
    .closed = chat_closed};

Screen *screen_chat(const char *initial) {
    ChatData *d = xcalloc(1, sizeof *d);
    d->comp.chat = 1;
    snprintf(d->initial, sizeof d->initial, "%s", initial ? initial : "");
    chat_reset_scroll();
    return screen_new(&CHAT_CLASS, d);
}

/* GuiSleepMP: GuiChat plus a "Leave Bed" button; opened by Minecraft.runTick while the player sleeps */
static const ScreenClass SLEEP_CLASS = {.name = "GuiSleepMP", .init = chat_init, .draw = chat_draw, .tick = chat_tick,
    .key = chat_key, .mouse_down = chat_mouse_down, .wheel = chat_wheel, .close = chat_close, .pauses_game = 0,
    .closed = chat_closed};

Screen *screen_sleep_mp(void) {
    ChatData *d = xcalloc(1, sizeof *d);
    d->comp.chat = 1;
    d->sleep = 1;
    chat_reset_scroll();
    return screen_new(&SLEEP_CLASS, d);
}

int gui_screen_is_chat(const Screen *s) {
    return s && s->cls && (s->cls == &CHAT_CLASS || s->cls == &SLEEP_CLASS);
}
