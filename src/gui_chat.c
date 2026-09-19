/* gui_chat.c - GuiChat: the chat input line with sent-message history (GuiNewChat.getSentMessages), tab completion
 * (TabCompleter / ChatTabCompleter, shared with gui_command.c: the integrated server's commands_tab_complete_at in
 * single player, CPacketTabComplete on a server) and the GuiNewChat scroll position used by the HUD chat drawing.
 *
 * Lines starting with '/' run through game_run_command, anything else is sent as chat (or echoed as
 * "<Player> message" in single player). Chat components that would open a web browser are never followed: the URL
 * is printed as plain text instead (net_gui.c does the same for server side click events). */
#include "gui_screens.h"
#include "net.h"
#include "commands.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SENT 100

void player_wake_up(Player *p);   /* glue.c */

static char g_sent[MAX_SENT][257];
static int g_sent_count;

/* GuiNewChat.addToSentMessages: skips repeats of the last entry */
static void add_sent(const char *msg) {
    if (g_sent_count > 0 && !strcmp(g_sent[g_sent_count - 1], msg)) return;
    if (g_sent_count == MAX_SENT) {
        memmove(g_sent, g_sent + 1, sizeof g_sent[0] * (MAX_SENT - 1));
        g_sent_count--;
    }
    snprintf(g_sent[g_sent_count++], sizeof g_sent[0], "%s", msg);
}

/* ---- GuiNewChat.scroll / resetScroll: how many lines the HUD chat is scrolled back ---- */
static int g_chat_scroll;

int chat_scroll_offset(void) { return g_chat_scroll; }
void chat_reset_scroll(void) { g_chat_scroll = 0; }

/* GuiNewChat.scroll: clamped to drawnChatLines.size() - getLineCount() (both from the last HUD frame, gui.c) */
extern int hud_chat_drawn_lines, hud_chat_line_count;
void chat_scroll(int lines) {
    g_chat_scroll += lines;
    int max = hud_chat_drawn_lines - hud_chat_line_count;
    if (g_chat_scroll > max) g_chat_scroll = max;
    if (g_chat_scroll < 0) g_chat_scroll = 0;
}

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

static void tf_write(TextField *t, const char *s) {   /* writeText at the cursor, within the maximum length */
    size_t len = strlen(t->text), add = strlen(s);
    if (len + add > (size_t)t->max_len) add = (size_t)t->max_len - len;
    memmove(t->text + t->cursor + add, t->text + t->cursor, len - (size_t)t->cursor + 1);
    memcpy(t->text + t->cursor, s, add);
    t->cursor += (int)add;
    t->sel_end = t->cursor;
}

static void tabcomp_complete(TabCompleter *tc, TextField *t);

/* TabCompleter.setCompletions */
static void tabcomp_set(TabCompleter *tc, TextField *t, char words[][64], int n) {
    if (!tc->requested) return;
    tc->did_complete = 0;
    tc->count = 0;
    for (int i = 0; i < n && tc->count < TC_MAX; i++) if (words[i][0]) snprintf(tc->words[tc->count++], 64, "%s", words[i]);
    char common[64] = "";
    if (n > 0) {   /* StringUtils.getCommonPrefix */
        snprintf(common, sizeof common, "%s", words[0]);
        for (int i = 1; i < n; i++) {
            int k = 0;
            while (common[k] && common[k] == words[i][k]) k++;
            common[k] = 0;
        }
    }
    const char *word = t->text + word_start(t);   /* substring(wordStart): to the end of the text */
    int same = 1;
    for (int k = 0; same; k++) {
        if (tolower((unsigned char)word[k]) != tolower((unsigned char)common[k])) same = 0;
        else if (!word[k]) break;
    }
    if (common[0] && !same) {
        tf_delete_to(t, word_start(t));
        tf_write(t, common);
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
        /* requestCompletions: CPacketTabComplete(prefix, getTargetBlockPos(), hasTargetBlock) */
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
        /* the integrated server (MinecraftServer.getTabCompletions) answers at once */
        static char words[TC_MAX][64];
        int pos[3] = {x, y, z};
        int n = commands_tab_complete_at(g, prefix, tc->has_target_block, has_pos ? pos : NULL, words, TC_MAX);
        tabcomp_set(tc, t, words, n);
        return;
    }
    if (tc->count) tf_write(t, tc->words[tc->idx++]);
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
    for (int i = 0; i < n; i++) snprintf(words[i], 64, "%s", g_net.completions[i]);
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

static void chat_init(Screen *s, Game *g) {
    (void)g;
    ChatData *d = s->data;
    char keep[257];
    snprintf(keep, sizeof keep, "%s", d->inited ? d->input.text : d->initial);
    if (!d->inited) d->history_cursor = g_sent_count;
    textfield_init(&d->input, 4, s->height - 12, s->width - 4, 12, 256);
    d->input.bordered = 0;
    d->input.focused = 1;
    textfield_set(&d->input, keep);
    d->inited = 1;
    bl_clear(&d->buttons);
    if (d->sleep) bl_add(&d->buttons, 1, s->width / 2 - 100, s->height - 40, 200, 20, i18n("multiplayer.stopSleeping"));
}

/* GuiSleepMP.wakeFromSleep: CPacketEntityAction STOP_SLEEPING (the integrated server wakes the player) */
static void sleep_wake(Game *g) {
    if (net_active()) net_send_entity_action(EA_STOP_SLEEPING);
    else if (g->player && g->player->sleeping) player_wake_up(g->player);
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

/* GuiScreen.sendChatMessage */
static void send_message(Game *g, const char *msg) {
    add_sent(msg);
    if (msg[0] == '/') game_run_command(g, msg);
    else if (net_active()) net_send_chat(msg);
    else game_chat(g, "<Player> %s", msg);
}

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
    } else if (key == KEY_RETURN) {
        char msg[257];
        const char *p = d->input.text;
        while (*p && (unsigned char)*p <= ' ') p++;
        snprintf(msg, sizeof msg, "%s", p);
        size_t l = strlen(msg);
        while (l && (unsigned char)msg[l - 1] <= ' ') msg[--l] = 0;
        game_display_screen(g, NULL);   /* frees this screen */
        if (msg[0]) send_message(g, msg);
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

static void chat_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ChatData *d = s->data;
    gui_draw_rect(2, s->height - 14, s->width - 2, s->height - 2, 0x80000000u);
    textfield_draw(&d->input);
    bl_draw(&d->buttons, mx, my);
    /* GuiChat.drawScreen: the hover text of the chat component under the cursor (server driven chat only) */
    char tip[512];
    if (net_active() && net_chat_hover(g, mx, my, tip, sizeof tip)) {
        const char *lines[1] = {tip};
        gui_draw_tooltip(g, lines, 1, mx, my);
    }
}

static void chat_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ChatData *d = s->data;
    /* GuiChat.mouseClicked -> handleComponentClick. net_gui.c prints URLs as plain text instead of opening a
     * browser, and this client never launches one either. */
    if (button == 0 && net_active() && net_chat_click(g, x, y)) return;
    textfield_click(&d->input, x, y, button);
    Button *b = bl_press(&d->buttons, x, y, button);
    if (b && b->id == 1) { sleep_wake(g); return; }
    d->input.focused = 1;   /* setCanLoseFocus(false) */
}

static void chat_wheel(Screen *s, Game *g, int delta) {
    (void)s; (void)g;
    if (delta == 0) return;
    int d = delta > 0 ? 1 : -1;
    if (!(plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT))) d *= 7;
    chat_scroll(d);
}

static void chat_close(Screen *s, Game *g) {
    (void)g;
    chat_reset_scroll();          /* GuiNewChat.resetScroll on close */
    free(s->data);
    s->data = NULL;
}

static const ScreenClass CHAT_CLASS = {"GuiChat", chat_init, chat_draw, chat_tick, chat_key, chat_mouse_down,
                                       NULL, NULL, chat_wheel, chat_close, 0};

Screen *screen_chat(const char *initial) {
    ChatData *d = xcalloc(1, sizeof *d);
    d->comp.chat = 1;
    snprintf(d->initial, sizeof d->initial, "%s", initial ? initial : "");
    chat_reset_scroll();
    return screen_new(&CHAT_CLASS, d);
}

/* GuiSleepMP: GuiChat plus a "Leave Bed" button; opened by Minecraft.runTick while the player sleeps */
static const ScreenClass SLEEP_CLASS = {"GuiSleepMP", chat_init, chat_draw, chat_tick, chat_key, chat_mouse_down,
                                        NULL, NULL, chat_wheel, chat_close, 0};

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
