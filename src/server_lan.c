/* server_lan.c - the announcing half of "Open to LAN", and the screen that starts it.
 *
 *   ThreadLanServerPing   a daemon thread that sends one UDP datagram - the bytes of
 *                         "[MOTD]" + motd + "[/MOTD][AD]" + port + "[/AD]" - to the multicast group 224.0.2.60
 *                         port 4445 every 1.5 s, from a DatagramSocket bound to an ephemeral port.  The string is
 *                         built once, before the loop, exactly as ThreadLanServerPing.getPingResponse does, and
 *                         the same bytes go out every time: a real 1.12.2 client's ThreadLanServerFind
 *                         (net_lan.c here) reads them with getMotdFromPingResponse / getAdFromPingResponse and
 *                         lists "<sender ip>:<port>" under "Scanning for games on your local network".
 *   GuiShareToLan         the screen behind the pause menu's "Open to LAN": a game mode selector, an "Allow
 *                         Cheats" toggle and "Start LAN World", laid out as vanilla lays them out.  Starting it
 *                         calls IntegratedServer.shareToLAN, which opens the listening socket on a free port
 *                         (HttpUtil.getSuitableLanPort - a ServerSocket on port 0), starts the pinger, sets the
 *                         game mode joining players get and whether cheats are allowed, and prints
 *                         commands.publish.started in chat.
 *
 * Both halves are in the client as well as the dedicated server build: a dedicated server never announces (vanilla
 * has no pinger there), but the screen and the string helper are small and the file is one unit. */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <unistd.h>
#endif
#include "server_internal.h"
#include "gui_screens.h"
#include "commands.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LAN_GROUP "224.0.2.60"
#define LAN_PING_PORT 4445
#define LAN_PING_INTERVAL_MS 1500

#ifdef _WIN32
typedef SOCKET PingSock;
#define PING_BAD INVALID_SOCKET
#define ping_close closesocket
#else
typedef int PingSock;
#define PING_BAD (-1)
#define ping_close close
#endif

/* ThreadLanServerPing.getPingResponse(motd, ad) */
int sv_lan_ping_response(const char *motd, const char *ad, char *out, size_t n) {
    return snprintf(out, n, "[MOTD]%s[/MOTD][AD]%s[/AD]", motd ? motd : "", ad ? ad : "");
}

typedef struct LanPinger {
    char message[600];
    size_t len;
    volatile int *stop;
} LanPinger;

static LanPinger g_pinger;

static void lan_ping_thread(void *arg) {
    LanPinger *p = arg;
    if (!net_sock_init()) return;
    PingSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == PING_BAD) { log_warn("LanServerPinger: no UDP socket"); return; }
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(LAN_PING_PORT);
    to.sin_addr.s_addr = inet_addr(LAN_GROUP);
    /* DatagramSocket's default TTL is 1: the announcement stays on the local segment */
    unsigned char ttl = 1;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof ttl);
    unsigned char loop = 1;      /* so a second client on this machine sees the world too */
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *)&loop, sizeof loop);
    while (!*p->stop) {
        if (sendto(s, p->message, (int)p->len, 0, (struct sockaddr *)&to, sizeof to) < 0) {
            log_warn("LanServerPinger: %s", "cannot send the announcement, stopping");
            break;
        }
        for (int slept = 0; slept < LAN_PING_INTERVAL_MS && !*p->stop; slept += 50) net_sleep_ms(50);
    }
    ping_close(s);
}

int sv_lan_start(const char *motd, int port) {
    sv_lan_stop();
    char ad[16];
    snprintf(ad, sizeof ad, "%d", port);
    int n = sv_lan_ping_response(motd, ad, g_pinger.message, sizeof g_pinger.message);
    if (n < 0) return 0;
    g_pinger.len = (size_t)n < sizeof g_pinger.message ? (size_t)n : sizeof g_pinger.message - 1;
    g_server.lan_stop = 0;
    g_pinger.stop = &g_server.lan_stop;
    g_server.lan_thread = (struct NetThread *)net_thread_start(lan_ping_thread, &g_pinger);
    if (!g_server.lan_thread) { log_warn("Unable to start the LAN server pinger"); return 0; }
    return 1;
}

void sv_lan_stop(void) {
    if (!g_server.lan_thread) return;
    g_server.lan_stop = 1;
    net_thread_join((NetThread *)g_server.lan_thread);
    g_server.lan_thread = NULL;
}

/* ================================================================== GuiShareToLan */

typedef struct {
    ButtonList buttons;
    char game_mode[16];      /* GuiShareToLan.gameMode, "survival" by default */
    int allow_commands;      /* GuiShareToLan.allowCommands */
} ShareData;

enum { SHARE_START = 101, SHARE_CANCEL = 102, SHARE_COMMANDS = 103, SHARE_MODE = 104 };

/* GuiShareToLan.updateDisplayNames */
static void share_update_names(ShareData *d) {
    Button *mode = bl_find(&d->buttons, SHARE_MODE);
    Button *cheats = bl_find(&d->buttons, SHARE_COMMANDS);
    if (mode) {
        char key[64];
        snprintf(key, sizeof key, "selectWorld.gameMode.%s", d->game_mode);
        snprintf(mode->label, sizeof mode->label, "%s: %s", i18n("selectWorld.gameMode"), i18n(key));
    }
    if (cheats)
        snprintf(cheats->label, sizeof cheats->label, "%s %s", i18n("selectWorld.allowCommands"),
                 i18n(d->allow_commands ? "options.on" : "options.off"));
}

static void share_init(Screen *s, Game *g) {
    (void)g;
    ShareData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, SHARE_START, s->width / 2 - 155, s->height - 28, 150, 20, i18n("lanServer.start"));
    bl_add(&d->buttons, SHARE_CANCEL, s->width / 2 + 5, s->height - 28, 150, 20, i18n("gui.cancel"));
    bl_add(&d->buttons, SHARE_MODE, s->width / 2 - 155, 100, 150, 20, "");
    bl_add(&d->buttons, SHARE_COMMANDS, s->width / 2 + 5, 100, 150, 20, "");
    share_update_names(d);
}

static void share_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ShareData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("lanServer.title"), s->width / 2, 50, 0xFFFFFF);
    font_draw_centered(i18n("lanServer.otherPlayers"), s->width / 2, 82, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

/* GameType.getByName */
static int share_game_type(const char *name) {
    if (!strcmp(name, "creative")) return 1;
    if (!strcmp(name, "adventure")) return 2;
    if (!strcmp(name, "spectator")) return 3;
    return 0;
}

static void share_action(Screen *s, Game *g, Button *b) {   /* GuiShareToLan.actionPerformed */
    ShareData *d = s->data;
    switch (b->id) {
    case SHARE_CANCEL:
        game_display_screen(g, screen_pause());
        return;
    case SHARE_MODE:
        if (!strcmp(d->game_mode, "spectator")) snprintf(d->game_mode, sizeof d->game_mode, "creative");
        else if (!strcmp(d->game_mode, "creative")) snprintf(d->game_mode, sizeof d->game_mode, "adventure");
        else if (!strcmp(d->game_mode, "adventure")) snprintf(d->game_mode, sizeof d->game_mode, "survival");
        else snprintf(d->game_mode, sizeof d->game_mode, "spectator");
        share_update_names(d);
        return;
    case SHARE_COMMANDS:
        d->allow_commands = !d->allow_commands;
        share_update_names(d);
        return;
    case SHARE_START: {
        int game_type = share_game_type(d->game_mode);
        int allow = d->allow_commands;
        game_display_screen(g, NULL);                  /* displayGuiScreen(null) before shareToLAN */
        char err[160] = "";
        if (server_share_to_lan(g, 0, game_type, allow, err, sizeof err) == 0) {
            char port[16];
            snprintf(port, sizeof port, "%d", g_server.port);
            game_chat(g, "%s", i18n_fmt("commands.publish.started", port));
        } else {
            /* GuiShareToLan prints the untranslated key when shareToLAN returns null */
            log_warn("Open to LAN failed: %s", err);
            game_chat(g, "commands.publish.failed");
        }
        return;
    }
    default: return;
    }
}

static void share_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ShareData *d = s->data;
    bl_press(&d->buttons, x, y, button, share_action);
}

static void share_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);   /* GuiScreen.keyTyped: GuiShareToLan has no keyTyped of its own */
}

static void share_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass SHARE_TO_LAN_CLASS = {"GuiShareToLan", share_init, share_draw, NULL, share_key,
                                               share_mouse_down, NULL, NULL, NULL, share_close, 1, NULL};

Screen *screen_share_to_lan(void) {
    ShareData *d = xcalloc(1, sizeof *d);
    snprintf(d->game_mode, sizeof d->game_mode, "survival");
    return screen_new(&SHARE_TO_LAN_CLASS, d);
}

/* IntegratedServer.shareToLAN: a free ephemeral port (HttpUtil.getSuitableLanPort, a ServerSocket on port 0;
 * 25564 when even that fails), the listening socket, the pinger, the game mode joining players get and whether
 * they may use commands.  Returns 0 and leaves g_server.port set, or -1 with the reason in err. */
int server_publish_split(int port, char *err, size_t errlen);   /* server_net.c */

/* Single player is already an IntegratedServer (server.h), so shareToLAN only opens the socket.  With a server
 * thread the socket, the announcement and everybody's new permission level are the thread's work, so
 * server_publish_split leaves a request behind and returns; only the two settings below are the client's, and the
 * thread reads them after it sees the request. */
int server_share_to_lan(Game *g, int port, int game_type, int allow_cheats, char *err, size_t errlen) {
    (void)g;
    if (!server_is_split()) { snprintf(err, errlen, "no integrated server"); return -1; }
    if (g_server.listener || g_server.publish_request) return 0;   /* shareToLAN is not reached twice */
    g_server.game_type_override = game_type;
    g_server.commands_allowed_for_all = allow_cheats;
    if (server_publish_split(port, err, errlen) != 0 &&
        (port != 0 || server_publish_split(25564, err, errlen) != 0)) return -1;
    if (server_has_thread()) return 0;
    if (allow_cheats && g_server.worlds[0]) g_server.worlds[0]->info.allow_commands = 1;
    sv_lan_start(g_server.motd, g_server.port);
    /* PlayerList.setCommandsAllowedForAll(allowCheats) + everybody's new permission level */
    for (int i = 0; i < g_server.player_count; i++) sv_update_permission_level(g_server.players[i]);
    sv_player_list_update_game_types();
    return 0;
}
