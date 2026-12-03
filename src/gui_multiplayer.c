/* gui_multiplayer.c - GuiMultiplayer (ServerSelectionList / ServerListEntryNormal, ServerList = servers.dat, ServerPinger),
 * GuiScreenAddServer, GuiScreenServerList (direct connect), GuiConnecting, GuiDisconnected, and the game-side NetHooks
 * (renderer setup for the remote world, GuiDownloadTerrain, game over, sign editor). */
#include "portal.h"
#include "net.h"
#include "gui.h"
#include "gui_screens.h"
#include "render.h"
#include "render_lod.h"   /* lod_reset: a mod's horizon goes with the world */
#include "render_world.h"
#include "textures.h"
#include "particles.h"
#include "options.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SECT "\xC2\xA7"

static Screen *screen_connecting(const char *address);
static Screen *screen_disconnected(const char *title, const char *reason);

/* Optional: a multiplayer container screen for SPacketOpenWindow (window id, type, title, slot count). When NULL,
 * server-opened containers are closed again right away. */
Screen *(*net_container_screen_factory)(Game *g, int window_id, const char *type, const char *title, int slots) = NULL;

/* ================================================================== servers.dat */
typedef struct {
    char name[128];
    char ip[512];            /* the 128-char address field: up to 384 bytes of UTF-8 */
    char *icon_b64;          /* "icon" tag (base64 PNG without prefix), malloc'd or NULL */
    int accept_textures;     /* -1 prompt (tag absent), 0 disabled, 1 enabled */
} ServerData;

typedef struct {
    ServerData *items;
    int count, cap;
} ServerList;

static void serverlist_free(ServerList *l) {
    for (int i = 0; i < l->count; i++) free(l->items[i].icon_b64);
    free(l->items);
    memset(l, 0, sizeof *l);
}

static ServerData *serverlist_add(ServerList *l) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = xrealloc(l->items, sizeof(ServerData) * (size_t)l->cap);
    }
    ServerData *d = &l->items[l->count++];
    memset(d, 0, sizeof *d);
    d->accept_textures = -1;
    return d;
}

static void serverlist_remove(ServerList *l, int i) {
    if (i < 0 || i >= l->count) return;
    free(l->items[i].icon_b64);
    memmove(l->items + i, l->items + i + 1, sizeof(ServerData) * (size_t)(l->count - i - 1));
    l->count--;
}

static void servers_path(Game *g, char *out, size_t n) { snprintf(out, n, "%s/servers.dat", g->game_dir); }

static void serverlist_load(ServerList *l, Game *g) {
    serverlist_free(l);
    char path[1300];
    servers_path(g, path, sizeof path);
    size_t len;
    uint8_t *data = file_read(path, &len);
    if (!data) return;
    Nbt *root = nbt_parse(data, len);
    if (!root) {   /* tolerate gzip'd files written by other tools */
        size_t un;
        uint8_t *u = gzip_decompress(data, len, &un);
        if (u) { root = nbt_parse(u, un); free(u); }
    }
    free(data);
    Nbt *list = nbt_get(root, "servers");
    for (int i = 0; list && list->type == TAG_LIST && i < list->count; i++) {
        Nbt *c = list->children[i];
        ServerData *d = serverlist_add(l);
        snprintf(d->name, sizeof d->name, "%s", nbt_string(c, "name", ""));
        snprintf(d->ip, sizeof d->ip, "%s", nbt_string(c, "ip", ""));
        const char *icon = nbt_string(c, "icon", NULL);
        if (icon && icon[0]) d->icon_b64 = xstrdup(icon);
        if (nbt_get(c, "acceptTextures")) d->accept_textures = nbt_int(c, "acceptTextures", 0) ? 1 : 0;
    }
    nbt_free(root);
}

static void serverlist_save(ServerList *l, Game *g) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *list = nbt_new(TAG_LIST, "servers");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < l->count; i++) {
        ServerData *d = &l->items[i];
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(c, "name", d->name);
        nbt_set_string(c, "ip", d->ip);
        if (d->icon_b64) nbt_set_string(c, "icon", d->icon_b64);
        if (d->accept_textures >= 0) nbt_set_int(c, TAG_BYTE, "acceptTextures", d->accept_textures);
        nbt_add(list, c);
    }
    nbt_add(root, list);
    size_t n;
    uint8_t *raw = nbt_serialize(root, &n);
    char path[1300];
    servers_path(g, path, sizeof path);
    if (!file_write(path, raw, n)) log_warn("could not write %s", path);
    free(raw);
    nbt_free(root);
}

static char *base64_encode(const uint8_t *p, size_t n) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = xmalloc((n + 2) / 3 * 4 + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[k++] = T[(v >> 18) & 63];
        out[k++] = T[(v >> 12) & 63];
        out[k++] = i + 1 < n ? T[(v >> 6) & 63] : '=';
        out[k++] = i + 2 < n ? T[v & 63] : '=';
    }
    out[k] = 0;
    return out;
}

/* ================================================================== ServerPinger (background threads) */
typedef struct PingJob {
    NetMutex *lock;
    char host[256];
    int port;
    int done, cancelled;
    NetServerStatus status;
} PingJob;

static void ping_job_free(PingJob *j) {
    net_status_free(&j->status);
    net_mutex_free(j->lock);
    free(j);
}

static void ping_thread(void *arg) {
    PingJob *j = arg;
    NetServerStatus st;
    net_status_ping(j->host, j->port, 5000, &st);
    net_mutex_lock(j->lock);
    int cancelled = j->cancelled;
    if (!cancelled) { j->status = st; j->done = 1; }
    net_mutex_unlock(j->lock);
    if (cancelled) {
        net_status_free(&st);
        ping_job_free(j);
    }
}

/* ================================================================== GuiMultiplayer */
typedef struct {
    PingJob *job;
    int pinged;              /* ServerData.pinged */
    int64_t ping;            /* -2 pinging, -1 failed, else ms */
    char motd[1024];
    char population[128];
    char version[64];
    int protocol;
    char player_list[1024];
    Texture icon;
    int has_icon;
    double last_click;       /* ServerListEntryNormal.lastClickTime */
} PingState;

typedef struct {
    ButtonList buttons;
    ScrollList list;
    ServerList servers;
    PingState *ping;
    int ping_cap;
    char tooltip[1100];
    int loaded;
    LanServer lan[LAN_MAX_SERVERS];   /* ServerSelectionList.serverListLan */
    int lan_count;
} MultiplayerData;

/* the GuiMultiplayer to come back to (see screen_multiplayer_resume) */
static MultiplayerData *g_mp_kept;
static int g_mp_keep;   /* the GuiMultiplayer being closed is the one to come back to */

static void ping_state_reset(PingState *ps) {
    if (ps->job) {
        net_mutex_lock(ps->job->lock);
        int done = ps->job->done;
        if (!done) ps->job->cancelled = 1;
        net_mutex_unlock(ps->job->lock);
        if (done) ping_job_free(ps->job);
        ps->job = NULL;
    }
    if (ps->has_icon) glDeleteTextures(1, &ps->icon.id);
    memset(ps, 0, sizeof *ps);
}

static void mp_sync_ping_array(MultiplayerData *d) {
    if (d->ping_cap < d->servers.count) {
        int ncap = d->servers.count + 8;
        d->ping = xrealloc(d->ping, sizeof(PingState) * (size_t)ncap);
        memset(d->ping + d->ping_cap, 0, sizeof(PingState) * (size_t)(ncap - d->ping_cap));
        d->ping_cap = ncap;
    }
}

static void mp_reset_all_pings(MultiplayerData *d) {
    for (int i = 0; i < d->ping_cap; i++) ping_state_reset(&d->ping[i]);
}

static void icon_from_png(PingState *ps, const uint8_t *png, size_t len) {
    int w, h;
    uint8_t *rgba = png_decode(png, len, &w, &h);
    if (!rgba) return;
    if (w == 64 && h == 64) {   /* ServerListEntryNormal.prepareServerIcon: must be 64x64 */
        if (ps->has_icon) glDeleteTextures(1, &ps->icon.id);
        ps->icon = tex_create(rgba, w, h, 0, 1);
        ps->has_icon = 1;
    }
    free(rgba);
}

static void mp_start_ping(MultiplayerData *d, int i) {
    PingState *ps = &d->ping[i];
    ServerData *sd = &d->servers.items[i];
    ps->pinged = 1;
    ps->ping = -2;
    ps->motd[0] = 0;
    ps->population[0] = 0;
    if (sd->icon_b64 && !ps->has_icon) {
        size_t n;
        uint8_t *png = net_base64_decode(sd->icon_b64, &n);
        icon_from_png(ps, png, n);
        free(png);
    }
    PingJob *j = xcalloc(1, sizeof *j);
    j->lock = net_mutex_new();
    net_parse_address(sd->ip, j->host, sizeof j->host, &j->port);
    NetThread *t = net_thread_start(ping_thread, j);
    if (!t) { ping_job_free(j); ps->ping = -1; return; }
    net_thread_detach(t);
    ps->job = j;
}

/* collect finished pings (main thread) */
static void mp_poll_pings(MultiplayerData *d, Game *g) {
    int changed_icons = 0;
    for (int i = 0; i < d->servers.count; i++) {
        PingState *ps = &d->ping[i];
        if (!ps->job) continue;
        net_mutex_lock(ps->job->lock);
        int done = ps->job->done;
        net_mutex_unlock(ps->job->lock);
        if (!done) continue;
        NetServerStatus *st = &ps->job->status;
        if (st->ok) {
            snprintf(ps->motd, sizeof ps->motd, "%s", st->motd);
            ps->protocol = st->protocol;
            snprintf(ps->version, sizeof ps->version, "%s", st->version_name);
            snprintf(ps->population, sizeof ps->population, SECT "7%d" SECT "8/" SECT "7%d", st->online, st->max);
            snprintf(ps->player_list, sizeof ps->player_list, "%s", st->player_sample);
            ps->ping = st->ping_ms >= 0 ? st->ping_ms : 0;
            ServerData *sd = &d->servers.items[i];
            if (st->favicon_png) {
                char *b64 = base64_encode(st->favicon_png, st->favicon_len);
                if (!sd->icon_b64 || strcmp(sd->icon_b64, b64)) {
                    free(sd->icon_b64);
                    sd->icon_b64 = b64;
                    icon_from_png(ps, st->favicon_png, st->favicon_len);
                    changed_icons = 1;
                } else {
                    free(b64);
                }
            } else if (sd->icon_b64) {
                free(sd->icon_b64);
                sd->icon_b64 = NULL;
                if (ps->has_icon) { glDeleteTextures(1, &ps->icon.id); ps->has_icon = 0; }
                changed_icons = 1;
            }
        } else {
            ps->ping = -1;
            int unknown = strstr(st->error, "Unknown host") != NULL;
            snprintf(ps->motd, sizeof ps->motd, SECT "4%s", i18n(unknown ? "multiplayer.status.cannot_resolve" : "multiplayer.status.cannot_connect"));
            ps->population[0] = 0;
        }
        ping_job_free(ps->job);
        ps->job = NULL;
    }
    if (changed_icons) serverlist_save(&d->servers, g);   /* GuiMultiplayer saves the list when icons change */
}

/* ServerSelectionList: saved servers, then the "Scanning for games" entry, then the LAN worlds found so far */
enum { ENTRY_NONE, ENTRY_NORMAL, ENTRY_SCAN, ENTRY_LAN };

static int mp_entry_kind(MultiplayerData *d, int i) {
    if (i < 0) return ENTRY_NONE;
    if (i < d->servers.count) return ENTRY_NORMAL;
    if (i == d->servers.count) return ENTRY_SCAN;
    if (i - d->servers.count - 1 < d->lan_count) return ENTRY_LAN;
    return ENTRY_NONE;
}

static void mp_sync_size(MultiplayerData *d) { d->list.size = d->servers.count + 1 + d->lan_count; }

/* GuiMultiplayer.selectServer */
static void mp_select(MultiplayerData *d, int n) {
    int kind = mp_entry_kind(d, n);
    d->list.selected = kind == ENTRY_NONE ? -1 : n;
    Button *sel = bl_find(&d->buttons, 1), *edit = bl_find(&d->buttons, 7), *del = bl_find(&d->buttons, 2);
    if (sel) sel->enabled = kind == ENTRY_NORMAL || kind == ENTRY_LAN;
    if (edit) edit->enabled = kind == ENTRY_NORMAL;
    if (del) del->enabled = kind == ENTRY_NORMAL;
}

/* ServerListEntryLanScan.drawEntry */
static void mp_draw_scan(ScrollList *l, int y, int h) {
    int ty = y + h / 2 - FONT_HEIGHT / 2;
    const char *msg = i18n("lanServer.scanning");
    font_draw(msg, (float)(l->width / 2 - font_width(msg) / 2), (float)ty, 0xFFFFFF);
    const char *dots;
    switch ((int)((int64_t)(plat_time() * 1000.0) / 300 % 4)) {
    case 1: case 3: dots = "o O o"; break;
    case 2: dots = "o o O"; break;
    default: dots = "O o o"; break;
    }
    font_draw(dots, (float)(l->width / 2 - font_width(dots) / 2), (float)(ty + FONT_HEIGHT), 0x808080);
}

/* ServerListEntryLanDetected.drawEntry */
static void mp_draw_lan(MultiplayerData *d, int lan, int x, int y) {
    const LanServer *s = &d->lan[lan];
    font_draw(i18n("lanServer.title"), (float)(x + 32 + 3), (float)(y + 1), 0xFFFFFF);
    font_draw(s->motd, (float)(x + 32 + 3), (float)(y + 12), 0x808080);
    font_draw(g_options.hide_server_address ? i18n("selectServer.hiddenAddress") : s->address, (float)(x + 32 + 3),
              (float)(y + 12 + 11), 0x303030);
}

static int mp_can_move_up(MultiplayerData *d, int n) { (void)d; return n > 0; }
static int mp_can_move_down(MultiplayerData *d, int n) { return n < d->servers.count - 1; }

static void mp_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    MultiplayerData *d = l->ctx;
    int kind = mp_entry_kind(d, index);
    if (kind == ENTRY_SCAN) { mp_draw_scan(l, y, h); return; }
    if (kind == ENTRY_LAN) { mp_draw_lan(d, index - d->servers.count - 1, x, y); return; }
    if (kind != ENTRY_NORMAL) return;
    ServerData *sd = &d->servers.items[index];
    PingState *ps = &d->ping[index];
    if (!ps->pinged) mp_start_ping(d, index);
    int list_width = w;
    int incompatible = ps->ping >= 0 && ps->protocol > NET_PROTOCOL_VERSION;
    int outdated = ps->ping >= 0 && ps->protocol < NET_PROTOCOL_VERSION;
    int bad = incompatible || outdated;
    font_draw(sd->name, (float)(x + 32 + 3), (float)(y + 1), 0xFFFFFF);
    char wrapped[2048];
    int lines = font_wrap(ps->motd, list_width - 32 - 2, wrapped, sizeof wrapped);
    char *line = wrapped;
    for (int i = 0; i < lines && i < 2 && line; i++) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        font_draw(line, (float)(x + 32 + 3), (float)(y + 12 + FONT_HEIGHT * i), 0x808080);
        line = nl ? nl + 1 : NULL;
    }
    char right[128];
    if (bad) snprintf(right, sizeof right, SECT "4%s", ps->version);
    else snprintf(right, sizeof right, "%s", ps->population);
    int rw = font_width(right);
    font_draw(right, (float)(x + list_width - rw - 15 - 2), (float)(y + 1), 0x808080);
    int col = 0, row;
    char tip1[256], tip2[1024];
    tip2[0] = 0;
    if (bad) {
        row = 5;
        snprintf(tip1, sizeof tip1, "%s", i18n(incompatible ? "multiplayer.status.client_out_of_date" : "multiplayer.status.server_out_of_date"));
        snprintf(tip2, sizeof tip2, "%s", ps->player_list);
    } else if (ps->pinged && ps->ping != -2) {
        row = ps->ping < 0 ? 5 : ps->ping < 150 ? 0 : ps->ping < 300 ? 1 : ps->ping < 600 ? 2 : ps->ping < 1000 ? 3 : 4;
        if (ps->ping < 0) snprintf(tip1, sizeof tip1, "%s", i18n("multiplayer.status.no_connection"));
        else { snprintf(tip1, sizeof tip1, "%lldms", (long long)ps->ping); snprintf(tip2, sizeof tip2, "%s", ps->player_list); }
    } else {
        col = 1;
        row = (int)((int64_t)(net_time() * 10.0) + index * 2) & 7;
        if (row > 4) row = 8 - row;
        snprintf(tip1, sizeof tip1, "%s", i18n("multiplayer.status.pinging"));
    }
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    tex_bind("textures/gui/icons.png");
    gui_draw_tex_scaled(x + list_width - 15, y, (float)(col * 10), (float)(176 + row * 8), 10, 8, 10, 8, 256.0f, 256.0f);
    if (ps->has_icon) glBindTexture(GL_TEXTURE_2D, ps->icon.id);
    else tex_bind("textures/misc/unknown_server.png");
    gui_draw_tex_scaled(x, y, 0.0f, 0.0f, 32, 32, 32, 32, 32.0f, 32.0f);
    glDisable(GL_BLEND);
    int relx = mx - x, rely = my - y;
    if (relx >= list_width - 15 && relx <= list_width - 5 && rely >= 0 && rely <= 8) snprintf(d->tooltip, sizeof d->tooltip, "%s", tip1);
    else if (relx >= list_width - rw - 15 - 2 && relx <= list_width - 15 - 2 && rely >= 0 && rely <= 8) snprintf(d->tooltip, sizeof d->tooltip, "%s", tip2);
    if (hovered) {
        /* the join arrow, and the move up / down arrows (server_selection.png) */
        gui_draw_rect(x, y, x + 32, y + 32, 0xA0909090u);
        glColor4f(1, 1, 1, 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        tex_bind("textures/gui/server_selection.png");
        gui_draw_tex_scaled(x, y, 0.0f, relx < 32 && relx > 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
        if (mp_can_move_up(d, index))
            gui_draw_tex_scaled(x, y, 96.0f, relx < 16 && rely < 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
        if (mp_can_move_down(d, index))
            gui_draw_tex_scaled(x, y, 64.0f, relx < 16 && rely > 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
        glDisable(GL_BLEND);
    }
    (void)h;
}

/* GuiMultiplayer.connectToSelected */
static void mp_join(Game *g, MultiplayerData *d, int index) {
    int kind = mp_entry_kind(d, index);
    const char *addr = kind == ENTRY_NORMAL ? d->servers.items[index].ip
                     : kind == ENTRY_LAN ? d->lan[index - d->servers.count - 1].address : NULL;
    if (!addr) return;
    char host[256];
    int port;
    net_parse_address(addr, host, sizeof host, &port);
    /* Minecraft.setCurrentServerData: a LAN entry has no ServerData, so it keeps the fresh-ServerData default */
    net_set_server_resource_mode(kind == ENTRY_NORMAL ? d->servers.items[index].accept_textures : NET_RESOURCE_PROMPT);
    g_mp_keep = 1;   /* GuiConnecting's previousGuiScreen: this GuiMultiplayer */
    net_connect(g, host, port);
}

/* ServerList.swapServers (saves the list); the ping state moves with its server */
static void mp_swap(MultiplayerData *d, Game *g, int a, int b) {
    if (a == b || a < 0 || b < 0 || a >= d->servers.count || b >= d->servers.count) return;
    ServerData t = d->servers.items[a];
    d->servers.items[a] = d->servers.items[b];
    d->servers.items[b] = t;
    PingState p = d->ping[a];
    d->ping[a] = d->ping[b];
    d->ping[b] = p;
    serverlist_save(&d->servers, g);
}

static void mp_move_up(MultiplayerData *d, Game *g, int n, int shift) {       /* moveServerUp */
    int n2 = shift ? 0 : n - 1;
    mp_swap(d, g, n, n2);
    if (d->list.selected == n) mp_select(d, n2);
}

static void mp_move_down(MultiplayerData *d, Game *g, int n, int shift) {     /* moveServerDown */
    int n2 = shift ? d->servers.count - 1 : n + 1;
    mp_swap(d, g, n, n2);
    if (d->list.selected == n) mp_select(d, n2);
}

/* The GuiMultiplayer a sub screen (add / edit / delete / direct connect) or a connection attempt was opened from:
 * vanilla comes back to that same object - its server list, the pings it made (a server is pinged once per
 * GuiMultiplayer, ServerData.pinged), its selection and scroll, the LAN worlds found - and its initGui does not start
 * the LAN detector again (onGuiClosed stopped it). Only a new GuiMultiplayer (the main menu, Refresh, F5, the pause
 * menu's Disconnect) starts over. */
static const ScreenClass MULTIPLAYER_CLASS;

static void mp_free(MultiplayerData *d) {
    if (!d) return;
    mp_reset_all_pings(d);
    free(d->ping);
    serverlist_free(&d->servers);
    free(d);
}

static void mp_drop_kept(void) {
    mp_free(g_mp_kept);
    g_mp_kept = NULL;
}

static void mp_init(Screen *s, Game *g) {
    MultiplayerData *d = s->data;
    if (!d->loaded) {
        serverlist_load(&d->servers, g);
        d->loaded = 1;
        d->list.selected = -1;
        lan_detector_start();   /* ThreadLanServerFind; a failure is logged and the scan entry just stays */
    }
    mp_sync_ping_array(d);
    int sel = d->list.selected;
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 64, 36, 220 + 85, s->width / 2 + 124 + 30);
    d->list.ctx = d;
    d->list.draw_entry = mp_draw_entry;
    mp_sync_size(d);
    d->list.amount = amount;
    bl_clear(&d->buttons);
    int w = s->width, h = s->height;
    bl_add(&d->buttons, 7, w / 2 - 154, h - 28, 70, 20, i18n("selectServer.edit"));
    bl_add(&d->buttons, 2, w / 2 - 74, h - 28, 70, 20, i18n("selectServer.delete"));
    bl_add(&d->buttons, 1, w / 2 - 154, h - 52, 100, 20, i18n("selectServer.select"));
    bl_add(&d->buttons, 4, w / 2 - 50, h - 52, 100, 20, i18n("selectServer.direct"));
    bl_add(&d->buttons, 3, w / 2 + 4 + 50, h - 52, 100, 20, i18n("selectServer.add"));
    bl_add(&d->buttons, 8, w / 2 + 4, h - 28, 70, 20, i18n("selectServer.refresh"));
    bl_add(&d->buttons, 0, w / 2 + 4 + 76, h - 28, 75, 20, i18n("gui.cancel"));
    mp_select(d, sel);
}

/* GuiMultiplayer.updateScreen: new LAN worlds replace the LAN part of the list */
static void mp_tick(Screen *s, Game *g) {
    (void)g;
    MultiplayerData *d = s->data;
    lan_detector_poll();
    if (lan_was_updated()) {
        int n = lan_server_count();
        for (int i = 0; i < n; i++) d->lan[i] = *lan_server_at(i);
        d->lan_count = n;
        lan_set_not_updated();
        mp_sync_size(d);
    }
}

static void mp_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    MultiplayerData *d = s->data;
    mp_poll_pings(d, g);
    d->tooltip[0] = 0;
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("multiplayer.title"), s->width / 2, 20, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
    if (d->tooltip[0]) {
        const char *lines[16];
        int n = 0;
        char *p = d->tooltip;
        while (p && n < 16) {
            lines[n++] = p;
            char *nl = strchr(p, '\n');
            if (nl) { *nl = 0; p = nl + 1; } else p = NULL;
        }
        gui_draw_tooltip(g, lines, n, mx, my);
    }
}

static void mp_closed(Screen *s, Game *g) {
    (void)g;
    if (s->data) lan_detector_stop();   /* onGuiClosed: lanServerDetector.interrupt() */
}

static void mp_close(Screen *s, Game *g) {
    (void)g;
    MultiplayerData *d = s->data;
    if (!d) return;
    s->data = NULL;
    if (g_mp_keep) {       /* kept for the screens that come back to it */
        g_mp_keep = 0;
        if (g_mp_kept != d) mp_drop_kept();
        g_mp_kept = d;
        return;
    }
    mp_free(d);
}

/* navigation targets need the list index; screens are re-created on return */
static Screen *screen_add_server(int edit_index, const ServerData *initial);
static Screen *screen_direct_connect(void);

/* back to the same GuiMultiplayer (displayGuiScreen(this) / a previousGuiScreen), or a new one when there is none */
static Screen *screen_multiplayer_resume(void) {
    if (!g_mp_kept) return screen_multiplayer(NULL);
    MultiplayerData *d = g_mp_kept;
    g_mp_kept = NULL;
    gui_menu_displayed(&g_game);
    return screen_new(&MULTIPLAYER_CLASS, d);
}

static void mp_to_sub_screen(Game *g, Screen *sub) {
    g_mp_keep = 1;
    game_display_screen(g, sub);
}

/* ServerSelectionList.updateOnlineServers: new entries for the same ServerData (their last click time starts over) */
static void mp_entries_rebuilt(MultiplayerData *d) {
    for (int i = 0; i < d->ping_cap; i++) d->ping[i].last_click = 0;
}

/* GuiMultiplayer.confirmClicked (deletingServer): the entry and its ping state go, the selection is cleared */
static void mp_delete_confirm(Game *g, int yes, int id, const char *arg) {
    (void)arg;
    MultiplayerData *d = g_mp_kept;
    if (yes && d && id >= 0 && id < d->servers.count) {
        serverlist_remove(&d->servers, id);
        ping_state_reset(&d->ping[id]);
        memmove(d->ping + id, d->ping + id + 1, sizeof(PingState) * (size_t)(d->ping_cap - id - 1));
        memset(&d->ping[d->ping_cap - 1], 0, sizeof(PingState));
        serverlist_save(&d->servers, g);
        d->list.selected = -1;
        mp_entries_rebuilt(d);
    }
    game_display_screen(g, screen_multiplayer_resume());
}

static void mp_action(Screen *s, Game *g, Button *b) {   /* GuiMultiplayer.actionPerformed */
    MultiplayerData *d = s->data;
    int sel = d->list.selected;
    switch (b->id) {
    case 0: game_display_screen(g, screen_main_menu_resume()); return;   /* parentScreen */
    case 1: mp_join(g, d, sel); return;
    case 2:
        if (mp_entry_kind(d, sel) == ENTRY_NORMAL) {
            char q[256], warn[512];
            snprintf(q, sizeof q, "%s", i18n("selectServer.deleteQuestion"));
            snprintf(warn, sizeof warn, "'%s' %s", d->servers.items[sel].name, i18n("selectServer.deleteWarning"));
            mp_to_sub_screen(g, screen_yes_no(mp_delete_confirm, q, warn, i18n("selectServer.deleteButton"), i18n("gui.cancel"), sel, NULL, 0));
        }
        return;
    case 3: mp_to_sub_screen(g, screen_add_server(-1, NULL)); return;
    case 4: mp_to_sub_screen(g, screen_direct_connect()); return;
    case 7: if (mp_entry_kind(d, sel) == ENTRY_NORMAL) mp_to_sub_screen(g, screen_add_server(sel, &d->servers.items[sel])); return;
    case 8: game_display_screen(g, screen_multiplayer(NULL)); return;   /* refreshServerList: a new GuiMultiplayer */
    default: return;
    }
}

static void mp_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    MultiplayerData *d = s->data;
    /* GuiMultiplayer.mouseClicked: super.mouseClicked, then - [forgegui5] whatever the loop did -
     * GuiListExtended.mouseClicked -> IGuiListEntry.mousePressed(slot, x, y, button, relX, relY) */
    if (bl_press(&d->buttons, x, y, button, mp_action) == 2) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (!sl_mouse_in_bounds(l, y)) return;
    int idx = sl_index_at(l, x, y);
    if (idx < 0) return;
    int relx = x - sl_entry_x(l), rely = y - sl_entry_y(l, idx);
    double now = plat_time();
    int kind = mp_entry_kind(d, idx);
    if (kind == ENTRY_NORMAL) {   /* ServerListEntryNormal.mousePressed */
        int shift = plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT);
        if (relx <= 32) {
            if (relx < 32 && relx > 16) { mp_select(d, idx); mp_join(g, d, idx); l->enabled = 0; return; }
            if (relx < 16 && rely < 16 && mp_can_move_up(d, idx)) { mp_move_up(d, g, idx, shift); l->enabled = 0; return; }
            if (relx < 16 && rely > 16 && mp_can_move_down(d, idx)) { mp_move_down(d, g, idx, shift); l->enabled = 0; return; }
        }
        mp_select(d, idx);
        if (now - d->ping[idx].last_click < 0.25) { mp_join(g, d, idx); return; }
        d->ping[idx].last_click = now;
    } else if (kind == ENTRY_LAN) {   /* ServerListEntryLanDetected.mousePressed */
        LanServer *ls = &d->lan[idx - d->servers.count - 1];
        mp_select(d, idx);
        if (now - ls->last_click < 0.25) { mp_join(g, d, idx); return; }
        ls->last_click = now;
    }
}

static void mp_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    if (button == 0) ((MultiplayerData *)s->data)->list.enabled = 1;
}

static void mp_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    sl_wheel(&((MultiplayerData *)s->data)->list, delta);
}

/* GuiMultiplayer.keyTyped */
static void mp_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)chr;
    MultiplayerData *d = s->data;
    ScrollList *l = &d->list;
    int n2 = l->selected;
    int kind = mp_entry_kind(d, n2);
    int shift = plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT);
    if (key == KEY_F5) { game_display_screen(g, screen_multiplayer(NULL)); return; }
    if (n2 >= 0 && key == KEY_UP) {
        if (shift) {
            if (n2 > 0 && kind == ENTRY_NORMAL) {
                mp_swap(d, g, n2, n2 - 1);
                mp_select(d, l->selected - 1);
                l->amount -= (float)l->slot_height;
            }
        } else if (n2 > 0) {
            mp_select(d, l->selected - 1);
            l->amount -= (float)l->slot_height;
            if (mp_entry_kind(d, l->selected) == ENTRY_SCAN) {
                if (l->selected > 0) { mp_select(d, l->size - 1); l->amount -= (float)l->slot_height; }
                else mp_select(d, -1);
            }
        } else {
            mp_select(d, -1);
        }
        return;
    }
    if (n2 >= 0 && key == KEY_DOWN) {
        if (shift) {
            if (n2 < d->servers.count - 1) {
                mp_swap(d, g, n2, n2 + 1);
                mp_select(d, n2 + 1);
                l->amount += (float)l->slot_height;
            }
        } else if (n2 < l->size) {
            mp_select(d, l->selected + 1);
            l->amount += (float)l->slot_height;
            if (mp_entry_kind(d, l->selected) == ENTRY_SCAN) {
                /* vanilla selects getSize() + 1 here, an index past the list (IndexOutOfBounds when LAN worlds are
                 * listed); nothing is selected instead */
                mp_select(d, -1);
            }
        } else {
            mp_select(d, -1);
        }
        return;
    }
    if (n2 >= 0 && (key == KEY_RETURN || key == 156)) {   /* Enter or keypad Enter: actionPerformed(buttonList.get(2)), "Join Server" */
        Button *b = bl_find(&d->buttons, 1);
        if (b && b->enabled) mp_join(g, d, n2);
        return;
    }
    if (key == KEY_ESCAPE) game_display_screen(g, screen_main_menu());
}

static const ScreenClass MULTIPLAYER_CLASS = {.name = "GuiMultiplayer", .init = mp_init, .draw = mp_draw,
    .tick = mp_tick, .key = mp_key, .mouse_down = mp_mouse_down, .mouse_up = mp_mouse_up, .wheel = mp_wheel,
    .close = mp_close, .pauses_game = 1, .closed = mp_closed};

Screen *screen_multiplayer(Screen *parent) {
    (void)parent;   /* screens are freed when replaced; "Cancel" returns to the main menu like GuiMultiplayer's parent */
    mp_drop_kept();   /* a new GuiMultiplayer: the old one is not come back to */
    MultiplayerData *d = xcalloc(1, sizeof *d);
    d->list.selected = -1;
    gui_menu_displayed(&g_game);   /* Minecraft.displayGuiScreen: GuiMultiplayer clears the chat */
    return screen_new(&MULTIPLAYER_CLASS, d);
}

/* ================================================================== GuiScreenAddServer */
#include "gui_idna_tables.h"

static int idna_in(const uint32_t (*t)[2], int n, uint32_t c) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (c < t[mid][0]) hi = mid - 1;
        else if (c > t[mid][1]) lo = mid + 1;
        else return 1;
    }
    return 0;
}
#define IDNA_IN(table, c) idna_in(table, (int)(sizeof table / sizeof table[0]), c)

/* RFC 3492 Punycode.encode: only the length of the result matters here */
static int punycode_length(const uint32_t *cp, int n) {
    enum { BASE = 36, TMIN = 1, TMAX = 26, SKEW = 38, DAMP = 700 };
    int out = 0, b = 0;
    for (int i = 0; i < n; i++) if (cp[i] < 0x80) out++;
    b = out;
    if (b > 0) out++;   /* the delimiter */
    uint32_t nn = 0x80, delta = 0, bias = 72;
    int h = b;
    while (h < n) {
        uint32_t m = 0xFFFFFFFFu;
        for (int i = 0; i < n; i++) if (cp[i] >= nn && cp[i] < m) m = cp[i];
        if ((uint64_t)(m - nn) * (uint64_t)(h + 1) + delta > 0x7FFFFFFFu) return 1000;   /* overflow: ParseException */
        delta += (m - nn) * (uint32_t)(h + 1);
        nn = m;
        for (int i = 0; i < n; i++) {
            if (cp[i] < nn) delta++;
            if (cp[i] == nn) {
                uint32_t q = delta;
                for (uint32_t k = BASE;; k += BASE) {
                    uint32_t t = k <= bias ? TMIN : k >= bias + TMAX ? TMAX : k - bias;
                    if (q < t) break;
                    out++;
                    q = (q - t) / (BASE - t);
                }
                out++;
                /* adapt */
                uint32_t d = h == b ? delta / DAMP : delta / 2, k = 0;
                d += d / (uint32_t)(h + 1);
                while (d > ((BASE - TMIN) * TMAX) / 2) { d /= BASE - TMIN; k += BASE; }
                bias = k + (BASE - TMIN + 1) * d / (d + SKEW);
                delta = 0;
                h++;
            }
        }
        delta++;
        nn++;
    }
    return out;
}

/* java.net.IDN.toASCII(label) for one label: 1 when it would not throw. An all-ASCII label only has to be 1 to 63
 * characters; any other goes through nameprep (unassigned code points refused, B.1 dropped, B.2 case folding and
 * NFKC, the prohibited ones and the bidi rule) and Punycode, "xn--" in front, and then has to be 63 at most. NFKC is
 * applied a character at a time: what it would compose across characters (a letter and a combining accent) only
 * shortens the Punycode, which can matter only to a label right at the 63 limit. */
static int idn_label_ok(const uint32_t *cp, int n) {
    int ascii = 1;
    for (int i = 0; i < n; i++) if (cp[i] >= 0x80) ascii = 0;
    if (ascii) return n >= 1 && n <= 63;
    static uint32_t m[1024];
    int k = 0;
    for (int i = 0; i < n; i++) {
        uint32_t c = cp[i];
        if (IDNA_IN(IDNA_A1, c)) return 0;           /* StringPrep without ALLOW_UNASSIGNED */
        if (IDNA_IN(IDNA_B1, c)) continue;
        int lo = 0, hi = (int)(sizeof IDNA_MAP / sizeof IDNA_MAP[0]) - 1, found = -1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (IDNA_MAP[mid][0] == c) { found = mid; break; }
            if (IDNA_MAP[mid][0] < c) lo = mid + 1; else hi = mid - 1;
        }
        if (found >= 0) {
            for (uint32_t j = 0; j < IDNA_MAP[found][2] && k < 1024; j++) m[k++] = IDNA_MAP_DATA[IDNA_MAP[found][1] + j];
        } else if (k < 1024) {
            m[k++] = c;
        }
    }
    int ral = 0, l = 0;
    for (int i = 0; i < k; i++) {
        if (IDNA_IN(IDNA_PROHIBITED, m[i])) return 0;
        if (IDNA_IN(IDNA_D1, m[i])) ral = 1;
        if (IDNA_IN(IDNA_D2, m[i])) l = 1;
    }
    if (ral && (l || !IDNA_IN(IDNA_D1, m[0]) || !IDNA_IN(IDNA_D1, m[k - 1]))) return 0;
    if (k == 0) return 0;   /* "Empty label is not a legal name" */
    ascii = 1;
    for (int i = 0; i < k; i++) if (m[i] >= 0x80) ascii = 0;
    if (ascii) return k <= 63;
    if (k >= 4 && (m[0] | 32) == 'x' && (m[1] | 32) == 'n' && m[2] == '-' && m[3] == '-') return 0;   /* the ACE prefix */
    return 4 + punycode_length(m, k) <= 63;
}

/* GuiScreenAddServer.addressFilter: empty, or the part before the first ':' (String.split(":")) passes
 * IDN.toASCII - its labels split at the four full stops IDNA knows, a single one being the root */
int gui_add_server_address_ok(const char *text) {
    if (!text[0]) return 1;
    const char *colon = strchr(text, ':');
    if (colon == text) {   /* split drops trailing empty strings: all colons gives none */
        const char *p = text;
        while (*p == ':') p++;
        if (!*p) return 1;
    }
    static uint32_t cp[TEXTFIELD_MAX + 1];
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p && *p != ':' && n < TEXTFIELD_MAX;) {
        uint32_t c = *p++;
        if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = (c & 7) << 18 | (p[0] & 63u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u); p += 3; }
        else if (c >= 0xE0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u); p += 2; }
        else if (c >= 0xC0 && p[0]) { c = (c & 31) << 6 | (p[0] & 63u); p += 1; }
        cp[n++] = c;
    }
    #define IS_DOT(c) ((c) == 0x2E || (c) == 0x3002 || (c) == 0xFF0E || (c) == 0xFF61)
    if (n == 1 && IS_DOT(cp[0])) return 1;   /* isRootLabel */
    for (int p = 0; p < n;) {
        int q = p;
        while (q < n && !IS_DOT(cp[q])) q++;
        if (!idn_label_ok(cp + p, q - p)) return 0;
        p = q + 1;
    }
    #undef IS_DOT
    return 1;
}

typedef struct {
    ButtonList buttons;
    TextField name, ip;
    int edit_index;          /* -1 add */
    int accept_textures;
    char init_name[128], init_ip[512];
    int inited;
} AddServerData;

static int address_has_part(const char *ip) {   /* String.split(":").length > 0 */
    for (const char *p = ip; *p; p++) if (*p != ':') return 1;
    return 0;
}

static void add_update(AddServerData *d) {
    Button *b = bl_find(&d->buttons, 0);
    if (b) b->enabled = d->ip.text[0] && address_has_part(d->ip.text) && d->name.text[0];
    Button *rp = bl_find(&d->buttons, 2);
    if (rp) {
        const char *mode = d->accept_textures < 0 ? "addServer.resourcePack.prompt" : d->accept_textures ? "addServer.resourcePack.enabled" : "addServer.resourcePack.disabled";
        snprintf(rp->label, sizeof rp->label, "%s: %s", i18n("addServer.resourcePack"), i18n(mode));
    }
}

static void add_init(Screen *s, Game *g) {
    (void)g;
    AddServerData *d = s->data;
    char name[256], ip[512];
    if (d->inited) { snprintf(name, sizeof name, "%s", d->name.text); snprintf(ip, sizeof ip, "%s", d->ip.text); }
    else { snprintf(name, sizeof name, "%s", d->init_name); snprintf(ip, sizeof ip, "%s", d->init_ip); }
    int w = s->width, h = s->height;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, w / 2 - 100, h / 4 + 96 + 18, 200, 20, i18n("addServer.add"));
    bl_add(&d->buttons, 1, w / 2 - 100, h / 4 + 120 + 18, 200, 20, i18n("gui.cancel"));
    bl_add(&d->buttons, 2, w / 2 - 100, h / 4 + 72, 200, 20, "");
    textfield_init(&d->name, w / 2 - 100, 66, 200, 20, 32);
    textfield_set(&d->name, name);
    textfield_init(&d->ip, w / 2 - 100, 106, 200, 20, 128);
    d->ip.validator = gui_add_server_address_ok;   /* serverIPField.setValidator(addressFilter) */
    textfield_set(&d->ip, ip);
    d->name.focused = !d->inited || d->name.focused;
    d->inited = 1;
    add_update(d);
}

static void add_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    AddServerData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("addServer.title"), s->width / 2, 17, 0xFFFFFF);
    gui_draw_string(i18n("addServer.enterName"), s->width / 2 - 100, 53, 0xA0A0A0);
    gui_draw_string(i18n("addServer.enterIp"), s->width / 2 - 100, 94, 0xA0A0A0);
    textfield_draw(&d->name);
    textfield_draw(&d->ip);
    bl_draw(&d->buttons, mx, my);
}

static void add_tick(Screen *s, Game *g) {
    (void)g;
    AddServerData *d = s->data;
    textfield_tick(&d->name);
    textfield_tick(&d->ip);
}

/* GuiMultiplayer.confirmClicked (addingServer / editingServer): a new ServerData at the end (not pinged yet, the
 * selection cleared), or the edited one's name, address and resource mode - it keeps its ping, as copyFrom leaves
 * ServerData.pinged alone */
static void add_commit(Game *g, AddServerData *d) {
    MultiplayerData *m = g_mp_kept;
    ServerList l = {0}, *list = m ? &m->servers : &l;
    if (!m) serverlist_load(&l, g);
    int edit = d->edit_index >= 0 && d->edit_index < list->count;
    ServerData *sd = edit ? &list->items[d->edit_index] : serverlist_add(list);
    snprintf(sd->name, sizeof sd->name, "%s", d->name.text);
    snprintf(sd->ip, sizeof sd->ip, "%s", d->ip.text);
    sd->accept_textures = d->accept_textures;
    serverlist_save(list, g);
    if (m) {
        mp_sync_ping_array(m);
        if (!edit) m->list.selected = -1;
        mp_entries_rebuilt(m);
    } else {
        serverlist_free(&l);
    }
    game_display_screen(g, screen_multiplayer_resume());
}

static void add_action(Screen *s, Game *g, Button *b) {   /* GuiScreenAddServer.actionPerformed */
    AddServerData *d = s->data;
    if (b->id == 1) { game_display_screen(g, screen_multiplayer_resume()); return; }
    if (b->id == 0) { add_commit(g, d); return; }
    if (b->id == 2) { d->accept_textures = d->accept_textures < 0 ? 1 : d->accept_textures == 1 ? 0 : -1; add_update(d); }
    return;
}

static void add_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    AddServerData *d = s->data;
    /* GuiScreenAddServer.mouseClicked: super.mouseClicked, serverIPField's, serverNameField's - [forgegui5] in that
     * order, the fields whatever the loop did */
    if (bl_press(&d->buttons, x, y, button, add_action) == 2) return;
    textfield_click(&d->ip, x, y, button);
    textfield_click(&d->name, x, y, button);
}

/* GuiScreenAddServer.keyTyped: no ESC; Tab flips both fields' focus; Enter presses "Done" with the enabled state from
 * before this key; then Done is enabled for a name and an address that is not only colons */
static void add_key(Screen *s, Game *g, int key, uint32_t chr) {
    AddServerData *d = s->data;
    textfield_key(&d->name, key, chr);
    textfield_key(&d->ip, key, chr);
    if (key == KEY_TAB) { d->name.focused = !d->name.focused; d->ip.focused = !d->ip.focused; }
    Button *done = bl_find(&d->buttons, 0);
    if ((key == KEY_RETURN || key == 156) && done && done->enabled) { add_commit(g, d); return; }
    add_update(d);
}

static void generic_free(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass ADD_SERVER_CLASS = {.name = "GuiScreenAddServer", .init = add_init, .draw = add_draw,
    .tick = add_tick, .key = add_key, .mouse_down = add_mouse_down, .close = generic_free, .pauses_game = 1};

static Screen *screen_add_server(int edit_index, const ServerData *initial) {
    AddServerData *d = xcalloc(1, sizeof *d);
    d->edit_index = edit_index;
    d->accept_textures = initial ? initial->accept_textures : -1;
    snprintf(d->init_name, sizeof d->init_name, "%s", initial ? initial->name : i18n("selectServer.defaultName"));
    snprintf(d->init_ip, sizeof d->init_ip, "%s", initial ? initial->ip : "");
    return screen_new(&ADD_SERVER_CLASS, d);
}

/* ================================================================== GuiScreenServerList (direct connect) */
typedef struct {
    ButtonList buttons;
    TextField ip;
    int inited;
} DirectData;

static void direct_update(DirectData *d) {
    Button *b = bl_find(&d->buttons, 0);
    if (b) b->enabled = d->ip.text[0] != 0 && address_has_part(d->ip.text);
}

static void direct_init(Screen *s, Game *g) {
    (void)g;
    DirectData *d = s->data;
    char text[512];
    snprintf(text, sizeof text, "%s", g_options.last_server);   /* initGui: setText(gameSettings.lastServer) */
    int w = s->width, h = s->height;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, w / 2 - 100, h / 4 + 96 + 12, 200, 20, i18n("selectServer.select"));
    bl_add(&d->buttons, 1, w / 2 - 100, h / 4 + 120 + 12, 200, 20, i18n("gui.cancel"));
    textfield_init(&d->ip, w / 2 - 100, 116, 200, 20, 128);
    d->ip.focused = 1;
    textfield_set(&d->ip, text);
    d->inited = 1;
    direct_update(d);
}

static void direct_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    DirectData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("selectServer.direct"), s->width / 2, 20, 0xFFFFFF);
    gui_draw_string(i18n("addServer.enterIp"), s->width / 2 - 100, 100, 0xA0A0A0);
    textfield_draw(&d->ip);
    bl_draw(&d->buttons, mx, my);
}

static void direct_tick(Screen *s, Game *g) { (void)g; textfield_tick(&((DirectData *)s->data)->ip); }

static void direct_go(Game *g, DirectData *d) {
    char host[256];
    int port;
    net_parse_address(d->ip.text, host, sizeof host, &port);
    net_set_server_resource_mode(NET_RESOURCE_PROMPT);   /* GuiScreenServerList makes a fresh ServerData */
    net_connect(g, host, port);
}

static void direct_action(Screen *s, Game *g, Button *b) {   /* GuiScreenServerList.actionPerformed */
    DirectData *d = s->data;
    if (b->id == 1) { game_display_screen(g, screen_multiplayer_resume()); return; }
    if (b->id == 0) { direct_go(g, d); return; }
    return;
}

static void direct_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    DirectData *d = s->data;
    /* GuiScreenServerList.mouseClicked: super.mouseClicked, then ipEdit's - [forgegui5] whatever the loop did */
    if (bl_press(&d->buttons, x, y, button, direct_action) == 2) return;
    textfield_click(&d->ip, x, y, button);
}

/* GuiScreenServerList.keyTyped: the field takes the key, else Enter presses "Join Server"; ESC does nothing */
static void direct_key(Screen *s, Game *g, int key, uint32_t chr) {
    DirectData *d = s->data;
    if (textfield_key(&d->ip, key, chr)) {
        direct_update(d);
    } else if (key == KEY_RETURN || key == 156) {
        Button *b = bl_find(&d->buttons, 0);
        if (b && b->enabled) direct_go(g, d);
    }
}

/* GuiScreenServerList.onGuiClosed: gameSettings.lastServer = the field, saveOptions */
/* GuiScreenServerList.onGuiClosed: lastServer and saveOptions */
static void direct_closed(Screen *s, Game *g) {
    DirectData *d = s->data;
    if (d) {
        snprintf(g_options.last_server, sizeof g_options.last_server, "%s", d->ip.text);
        gui_save_options(g);
    }
}

static void direct_close(Screen *s, Game *g) {
    DirectData *d = s->data;
    (void)g;
    free(d);
    s->data = NULL;
}

static const ScreenClass DIRECT_CLASS = {.name = "GuiScreenServerList", .init = direct_init, .draw = direct_draw,
    .tick = direct_tick, .key = direct_key, .mouse_down = direct_mouse_down, .close = direct_close, .pauses_game = 1,
    .closed = direct_closed};

static Screen *screen_direct_connect(void) { return screen_new(&DIRECT_CLASS, xcalloc(1, sizeof(DirectData))); }

/* ================================================================== GuiConnecting */
typedef struct {
    ButtonList buttons;
    char address[300];
} ConnectingData;

static void connecting_init(Screen *s, Game *g) {
    (void)g;
    ConnectingData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 120 + 12, 200, 20, i18n("gui.cancel"));
}

static void connecting_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ConnectingData *d = s->data;
    gui_draw_default_background(g);
    /* networkManager == null while the connector thread runs, then "authorizing" until the play state */
    const char *msg = g_net.state == NET_CONNECTING ? i18n("connect.connecting") : i18n("connect.authorizing");
    font_draw_centered(msg, s->width / 2, s->height / 2 - 50, 0xFFFFFF);
    (void)d;
    bl_draw(&d->buttons, mx, my);
}

static void connecting_cancel(Game *g) {
    net_disconnect(g, NULL);
    game_display_screen(g, screen_multiplayer_resume());   /* previousGuiScreen */
}

static void connecting_action(Screen *s, Game *g, Button *b) {   /* GuiConnecting.actionPerformed */
    if (b->id == 0) connecting_cancel(g);
}

static void connecting_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ConnectingData *d = s->data;
    bl_press(&d->buttons, x, y, button, connecting_action);
}

static void connecting_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)g; (void)key; (void)chr;   /* GuiConnecting.keyTyped is empty: only the Cancel button aborts */
}

static const ScreenClass CONNECTING_CLASS = {.name = "GuiConnecting", .init = connecting_init, .draw = connecting_draw,
    .key = connecting_key, .mouse_down = connecting_mouse_down, .close = generic_free, .pauses_game = 0};

static Screen *screen_connecting(const char *address) {
    ConnectingData *d = xcalloc(1, sizeof *d);
    snprintf(d->address, sizeof d->address, "%s", address);
    return screen_new(&CONNECTING_CLASS, d);
}

/* ================================================================== GuiDisconnected */
typedef struct {
    ButtonList buttons;
    char title[256];
    char reason[2048];
    char wrapped[4096];
    int lines;
} DisconnectedData;

static void disconnected_init(Screen *s, Game *g) {
    (void)g;
    DisconnectedData *d = s->data;
    d->lines = font_wrap(d->reason, s->width - 50, d->wrapped, sizeof d->wrapped);
    int text_h = d->lines * FONT_HEIGHT;
    int y = s->height / 2 + text_h / 2 + FONT_HEIGHT;
    if (y > s->height - 30) y = s->height - 30;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 100, y, 200, 20, i18n("gui.toMenu"));
}

static void disconnected_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    DisconnectedData *d = s->data;
    gui_draw_default_background(g);
    int text_h = d->lines * FONT_HEIGHT;
    font_draw_centered(d->title, s->width / 2, s->height / 2 - text_h / 2 - FONT_HEIGHT * 2, 0xAAAAAA);
    int y = s->height / 2 - text_h / 2;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", d->wrapped);
    char *line = tmp;
    for (int i = 0; i < d->lines && line; i++) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        font_draw_centered(line, s->width / 2, y, 0xFFFFFF);
        y += FONT_HEIGHT;
        line = nl ? nl + 1 : NULL;
    }
    bl_draw(&d->buttons, mx, my);
}

static void disconnected_action(Screen *s, Game *g, Button *b) {   /* GuiDisconnected.actionPerformed */
    if (b->id == 0) game_display_screen(g, screen_multiplayer_resume());   /* GuiDisconnected.parentScreen */
}

static void disconnected_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    DisconnectedData *d = s->data;
    bl_press(&d->buttons, x, y, button, disconnected_action);
}

static void disconnected_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)g; (void)key; (void)chr;   /* GuiDisconnected.keyTyped is empty: ESC does nothing */
}

static const ScreenClass DISCONNECTED_CLASS = {.name = "GuiDisconnected", .init = disconnected_init,
    .draw = disconnected_draw, .key = disconnected_key, .mouse_down = disconnected_mouse_down, .close = generic_free,
    .pauses_game = 0};

static Screen *screen_disconnected(const char *title, const char *reason) {
    DisconnectedData *d = xcalloc(1, sizeof *d);
    snprintf(d->title, sizeof d->title, "%s", title);
    snprintf(d->reason, sizeof d->reason, "%s", reason ? reason : "");
    return screen_new(&DISCONNECTED_CLASS, d);
}

/* ================================================================== NetHooks for the real game */
static int g_joined;   /* a world was received during this connection (disconnect.lost vs connect.failed) */

static void on_block_change(void *ctx, int x, int y, int z, BState o, BState n, int flags) {
    (void)ctx; (void)o; (void)n; (void)flags;
    chunks_mark_dirty(x, y, z, x, y, z);
}

static void on_light_change(void *ctx, int x, int y, int z) {
    (void)ctx;
    chunks_light_set(x, y, z);   /* RenderGlobal.notifyLightSet */
}

static void hook_world_created(Game *g, World *w) {
    g_joined = 1;
    w->game = g;
    w->on_block_change = on_block_change;
    w->on_light_change = on_light_change;
    w->listener_ctx = g;
    RenderSettings rs;
    memset(&rs, 0, sizeof rs);
    rs.render_distance = g_options.render_distance;
    rs.smooth_lighting = g_options.ao;
    rs.fancy_graphics = g_options.fancy_graphics;
    rs.mipmap_levels = g_options.mipmap_levels;
    rs.biome_blend = 1;
    chunks_init(w, &rs);
    rw_set_nether_brightness(w->dimension);
    /* g->ticks is GuiIngame.updateCounter (and EntityRenderer.rendererUpdateCount), which no world change resets:
     * chat lines fade by their age against it, so zeroing it here made every old line count as new again and the
     * whole chat came back on each dimension change */
    /* portal.h: through a seamless portal into another dimension the view goes on - no loading screen (the new
     * world's chunks arrive as the server sends them; the player waits for the one it stands in, as ever) */
    if (g_net_quiet_world_change) {
        g_net_quiet_world_change = 0;
        log_info("net: through a portal into dimension %d (no loading screen)", w->dimension);
        return;
    }
    game_display_screen(g, screen_loading(i18n("multiplayer.downloadingTerrain")));
}

static void hook_world_destroying(Game *g, World *w) {
    (void)g; (void)w;
    lod_reset();        /* a mod's horizon (render_lod.h): its tiles were of this world */
    chunks_shutdown();
    particles_clear();
}

static void hook_disconnected(Game *g, const char *reason) {
    const char *title = g_joined ? i18n("disconnect.lost") : i18n("connect.failed");
    g_joined = 0;
    game_display_screen(g, screen_disconnected(title, reason));
}

static void hook_terrain_loaded(Game *g) { game_display_screen(g, NULL); }

static void hook_open_window(Game *g, int window_id, const char *type, const char *title, int slots, int entity_id) {
    (void)entity_id;
    Screen *s = net_container_screen_factory ? net_container_screen_factory(g, window_id, type, title, slots) : NULL;
    if (s) { game_display_screen(g, s); return; }
    log_warn("net: no multiplayer GUI for container '%s' (%s); closing it", type, title);
    net_send_close_window(window_id);
}

static void hook_close_window(Game *g) {
    if (g->screen && g->screen->cls != &MULTIPLAYER_CLASS && g->world) game_display_screen(g, NULL);
}

static void hook_open_sign(Game *g, int x, int y, int z) { game_display_screen(g, screen_sign_editor(x, y, z)); }

static void hook_game_over(Game *g, const char *msg) {
    screen_game_over_set_cause(msg);
    if (g->player) g->player->dead = 1;
    game_display_screen(g, screen_game_over());
}

static void credits_done(Game *g) { (void)g; net_send_respawn(); }   /* CPacketClientStatus PERFORM_RESPAWN */

/* SPacketChangeGameState 4 with value 1: GuiWinGame(true, PERFORM_RESPAWN) */
static void hook_credits(Game *g) { game_display_screen(g, screen_win_game(1, credits_done)); }

/* SPacketResourcePackSend in PROMPT mode: GuiYesNo, then confirmClicked answers and stores the new mode on the
 * server entry (ServerList.saveSingleServer). */
static void resource_pack_confirmed(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    net_resource_pack_confirm(yes);
    ServerList list = {0};
    serverlist_load(&list, g);   /* the joined entry, matched by address, as ServerList.saveSingleServer does */
    for (int i = 0; i < list.count; i++) {
        char host[256];
        int port;
        net_parse_address(list.items[i].ip, host, sizeof host, &port);
        if (!strcmp(host, g_net.host) && port == g_net.port) {
            list.items[i].accept_textures = yes ? 1 : 0;
            serverlist_save(&list, g);
            break;
        }
    }
    serverlist_free(&list);
    game_display_screen(g, NULL);
}

static void hook_resource_pack_prompt(Game *g) {
    game_display_screen(g, screen_yes_no(resource_pack_confirmed, i18n("multiplayer.texturePrompt.line1"),
                                         i18n("multiplayer.texturePrompt.line2"), NULL, NULL, 0, NULL, 0));
}

/* GuiScreenWorking, as ResourcePackRepository.downloadResourcePack shows it: the title at y 70, the stage and the
 * percentage at y 90; once setDoneWorking has been called the next frame closes it */
static void working_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    char title[160], stage[200];
    int progress = 0;
    if (!net_resource_pack_working(title, sizeof title, stage, sizeof stage, &progress)) {
        if (g->screen == s) game_display_screen(g, NULL);
        return;
    }
    gui_draw_default_background(g);
    font_draw_centered(title, s->width / 2, 70, 0xFFFFFF);
    if (stage[0] && progress != 0) {   /* only a non-empty stage with some progress */
        char line[260];
        snprintf(line, sizeof line, "%s %d%%", stage, progress);
        font_draw_centered(line, s->width / 2, 90, 0xFFFFFF);
    }
}

static void working_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);     /* GuiScreen.keyTyped */
}

static const ScreenClass WORKING_CLASS = {.name = "GuiScreenWorking", .draw = working_draw, .key = working_key,
    .pauses_game = 1};

static void hook_resource_pack_working(Game *g) { game_display_screen(g, screen_new(&WORKING_CLASS, NULL)); }

static void hook_status(Game *g, const char *msg) { (void)g; (void)msg; }

/* the client-side reactions a play session needs, whether it is a real server or the integrated one */
static void install_net_hooks(void) {
    net_translate = i18n;
    memset(&g_net_hooks, 0, sizeof g_net_hooks);
    g_net_hooks.world_created = hook_world_created;
    g_net_hooks.world_destroying = hook_world_destroying;
    g_net_hooks.disconnected = hook_disconnected;
    g_net_hooks.status = hook_status;
    g_net_hooks.terrain_loaded = hook_terrain_loaded;
    g_net_hooks.open_window = hook_open_window;
    g_net_hooks.close_window = hook_close_window;
    g_net_hooks.open_sign_editor = hook_open_sign;
    g_net_hooks.game_over = hook_game_over;
    g_net_hooks.show_credits = hook_credits;
    g_net_hooks.resource_pack_prompt = hook_resource_pack_prompt;
    g_net_hooks.resource_pack_working = hook_resource_pack_working;
    g_net_hooks.resources_reloaded = game_refresh_resources;
    {   /* rendering (rnd): handleBlockBreakAnim -> RenderGlobal.sendBlockBreakProgress (render_entities.c) */
        void render_block_break_hook(Game *g, int breaker, int x, int y, int z, int progress);
        g_net_hooks.block_break_progress = render_block_break_hook;
    }
    {   /* ClientAdvancementManager.read -> GuiToast.add(new AdvancementToast) (gui_advancements.c) */
        void gui_advancement_toast_hook(Game *g, struct Advancement *a);
        g_net_hooks.advancement_toast = gui_advancement_toast_hook;
    }
    {   /* handleUpdateTileEntity 2 -> GuiCommandBlock.updateGui (gui_command.c) */
        void gui_command_block_updated(Game *g, int x, int y, int z);
        g_net_hooks.command_block_updated = gui_command_block_updated;
    }
    net_gui_init();   /* net_gui.c: container screen factory, chat components, keybind components */
    g_joined = 0;
}

/* The session name: --username (as net.minecraft.client.main.Main takes it from the launcher) has already been
 * applied to g_net.username, and SLOPCRAFT_USERNAME still works as a fallback. Passing NULL keeps whichever
 * of those was set, or "Player" when neither was. */
static const char *session_username(void) {
    const char *user = g_net.username[0] ? g_net.username : getenv("SLOPCRAFT_USERNAME");
    return user && user[0] ? user : NULL;
}

/* the split single player: the integrated server is already running (server_start_split), so this is the whole of
 * Minecraft.launchIntegratedServer's client half - the same hooks, the same login, over a pipe instead of a socket */
int net_connect_local(Game *g) {
    install_net_hooks();
    game_display_screen(g, screen_loading(i18n("menu.loadingLevel")));
    return net_client_start_local(g, session_username());
}

int net_connect(Game *g, const char *host, int port) {
    if (g->world && !g->world->is_remote) game_leave_world(g);
    install_net_hooks();
    const char *user = session_username();
    log_info("net: connecting to %s:%d as %s", host, port, user ? user : "Player");
    char addr[300];
    snprintf(addr, sizeof addr, "%s:%d", host, port);
    game_display_screen(g, screen_connecting(addr));
    return net_client_start(g, host, port, user);
}
