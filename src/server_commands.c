/* server_commands.c - the commands ServerCommandManager registers only on a dedicated server, and the console.
 *
 *   /stop /save-all /save-on /save-off /list /op /deop /kick /ban /ban-ip /pardon /pardon-ip /banlist
 *   /whitelist /setidletimeout
 *
 * They are registered with commands.c's commands_register_ext (see commands.h) rather than implemented there, so
 * a client build has exactly the single player command set and nothing else; commands.c stays the one dispatcher,
 * so /stop from the console, from a remote operator's chat and from a command block all take the same path
 * through CommandHandler.executeCommand.
 *
 * PlayerList.allowUserToConnect - the ban lists, the whitelist and the player limit - lives here too, next to the
 * lists it reads; server_players.c calls it from NetHandlerLoginServer.tryAcceptPlayer.
 *
 * The console itself is MinecraftServer as an ICommandSender (commands_execute_console): getName() is "Server",
 * the permission level is 4 and output goes to the server log. server_main.c reads the lines. */
#include "server_internal.h"
#include "commands.h"
#include "world.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

/* rotating scratch for the translation arguments (they are all strings) */
static char g_ring[16][320];
static int g_ring_i;
static char *ring(void) { return g_ring[g_ring_i++ & 15]; }
static const char *S_int(long long v) { char *b = ring(); snprintf(b, 320, "%lld", v); return b; }

/* CommandBase.buildString(args, start) */
static const char *join_args(int argc, char **argv, int from) {
    char *b = ring();
    size_t o = 0;
    for (int i = from; i < argc; i++) {
        int n = snprintf(b + o, 320 - o, "%s%s", i > from ? " " : "", argv[i]);
        if (n < 0 || (size_t)n >= 320 - o) break;
        o += (size_t)n;
    }
    b[o] = 0;
    return b;
}

/* SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z") */
static void now_stamp(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm *tm = util_localtime(&t, &(struct tm){0});
    if (!tm || !strftime(out, n, "%Y-%m-%d %H:%M:%S %z", tm)) snprintf(out, n, "1970-01-01 00:00:00 +0000");
}

/* the name a command argument refers to, resolved to the profile the lists are keyed by: an online player first
 * (PlayerList.getPlayerByUsername), then usercache.json (PlayerProfileCache.getGameProfileForUsername) */
static void resolve_profile(const char *arg, char name[17], char uuid[37]) {
    ServerPlayer *sp = sv_player_by_name(arg);
    if (sp) { snprintf(name, 17, "%s", sp->name); snprintf(uuid, 37, "%s", sp->uuid_str); return; }
    if (sv_usercache_lookup(arg, uuid, name)) return;
    snprintf(name, 17, "%s", arg);
    uint8_t id[16];
    sv_offline_uuid(arg, id);           /* offline mode: the profile id follows from the name */
    net_uuid_to_string(id, uuid);
}

/* ------------------------------------------------------------------ PlayerList.allowUserToConnect */
char *sv_allow_user_to_connect(const char *name, const char *uuid, const char *ip) {
    char reason[512];
    if (sv_is_banned(uuid, name, reason, sizeof reason)) {
        const char *arg = reason;
        return sv_translate_json("multiplayer.disconnect.banned.reason", 1, &arg);
    }
    if (g_server.whitelist_enforced && !sv_userlist_find(&g_server.whitelist, uuid, name) &&
        !sv_userlist_find(&g_server.ops, uuid, name))
        return sv_translate_json("multiplayer.disconnect.not_whitelisted", 0, NULL);
    if (ip && sv_is_ip_banned(ip, reason, sizeof reason)) {
        const char *arg = reason;
        return sv_translate_json("multiplayer.disconnect.banned_ip.reason", 1, &arg);
    }
    /* bypassesPlayerLimit lets an operator in over max-players */
    if (g_server.player_count >= g_server.max_players) {
        ServerUser *op = sv_userlist_find(&g_server.ops, uuid, name);
        if (!op || !op->bypass) return sv_translate_json("multiplayer.disconnect.server_full", 0, NULL);
    }
    return NULL;
}

int sv_kick_player(const char *name, const char *json_reason) {
    ServerPlayer *sp = sv_player_by_name(name);
    if (!sp || !sp->c) return 0;                 /* the host of a LAN world plays locally and cannot be kicked */
    sv_disconnect(sp->c, json_reason);
    return 1;
}

/* ------------------------------------------------------------------ the commands */

/* CommandServerStop */
static void c_stop(void *x, int argc, char **argv) {
    (void)argc; (void)argv;
    cmdx_notify(x, "commands.stop.start", 0);
    server_request_stop();
}

/* CommandSaveAll: "flush" only changes the log line in vanilla; the write itself is the same */
static void c_save_all(void *x, int argc, char **argv) {
    cmdx_notify(x, "commands.save.start", 0);
    int saving_was_off = g_server.saving_disabled;
    g_server.saving_disabled = 0;
    for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) world_save_all(g_server.worlds[i]);
    sv_queue_unwatched_chunks();          /* saveAllChunks, with disableLevelSaving lifted for it */
    sv_save_all_players();
    g_server.saving_disabled = saving_was_off;
    (void)argc; (void)argv;
    cmdx_notify(x, "commands.save.success", 0);
}

/* CommandSaveOn / CommandSaveOff */
static void c_save_on(void *x, int argc, char **argv) {
    (void)argc; (void)argv;
    if (!g_server.saving_disabled) cmdx_fail(x, "commands.save-on.alreadyOn", 0);
    g_server.saving_disabled = 0;
    cmdx_notify(x, "commands.save.enabled", 0);
}
static void c_save_off(void *x, int argc, char **argv) {
    (void)argc; (void)argv;
    if (g_server.saving_disabled) cmdx_fail(x, "commands.save-off.alreadyOff", 0);
    g_server.saving_disabled = 1;
    cmdx_notify(x, "commands.save.disabled", 0);
}

/* CommandListPlayers: the count, then the names (with the uuids when asked) */
static void c_list(void *x, int argc, char **argv) {
    int uuids = argc > 0 && !strcmp(argv[0], "uuids");
    cmdx_say(x, "", "commands.players.list", 2, S_int(g_server.player_count), S_int(g_server.max_players));
    char line[1024] = "";
    size_t o = 0;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        int n = uuids ? snprintf(line + o, sizeof line - o, "%s%s (%s)", i ? ", " : "", sp->name, sp->uuid_str)
                      : snprintf(line + o, sizeof line - o, "%s%s", i ? ", " : "", sp->name);
        if (n < 0 || (size_t)n >= sizeof line - o) break;
        o += (size_t)n;
    }
    cmdx_say_raw(x, line);
}
static void t_list(void *c, int argc, char **argv) {
    (void)argv;
    if (argc == 1) { static const char *const v[] = {"uuids"}; cmdx_complete(c, v, 1); }
}

/* tab completion over the names in the player list */
static void t_players(void *c, int argc, char **argv) {
    (void)argv;
    if (argc != 1) return;
    const char *v[SERVER_MAX_PLAYERS];
    int n = 0;
    for (int i = 0; i < g_server.player_count && n < SERVER_MAX_PLAYERS; i++) v[n++] = g_server.players[i]->name;
    cmdx_complete(c, v, n);
}

/* CommandOp */
static void c_op(void *x, int argc, char **argv) {
    if (argc != 1 || !argv[0][0]) cmdx_usage(x, "commands.op.usage");
    char name[17], uuid[37];
    resolve_profile(argv[0], name, uuid);
    if (sv_userlist_find(&g_server.ops, uuid, name)) cmdx_fail(x, "commands.op.failed", 1, name);
    ServerUser *u = sv_userlist_add(&g_server.ops);
    snprintf(u->name, sizeof u->name, "%s", name);
    snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
    u->level = g_server.props.op_permission_level ? g_server.props.op_permission_level : 4;
    u->bypass = 0;
    sv_userlist_save(&g_server.ops);
    ServerPlayer *sp = sv_player_by_name(name);
    if (sp) sv_update_permission_level(sp);
    cmdx_notify(x, "commands.op.success", 1, name);
}

/* CommandDeOp */
static void c_deop(void *x, int argc, char **argv) {
    if (argc != 1 || !argv[0][0]) cmdx_usage(x, "commands.deop.usage");
    char name[17], uuid[37];
    resolve_profile(argv[0], name, uuid);
    ServerUser *u = sv_userlist_find(&g_server.ops, uuid, name);
    if (!u) cmdx_fail(x, "commands.deop.failed", 1, name);
    snprintf(name, sizeof name, "%s", u->name[0] ? u->name : name);
    sv_userlist_remove(&g_server.ops, u);
    ServerPlayer *sp = sv_player_by_name(name);
    if (sp) sv_update_permission_level(sp);
    cmdx_notify(x, "commands.deop.success", 1, name);
}
static void t_ops(void *c, int argc, char **argv) {
    (void)argv;
    if (argc != 1) return;
    const char *v[256];
    int n = 0;
    for (int i = 0; i < g_server.ops.n && n < 256; i++) v[n++] = g_server.ops.v[i].name;
    cmdx_complete(c, v, n);
}

/* CommandKickPlayer */
static void c_kick(void *x, int argc, char **argv) {
    if (argc < 1 || !argv[0][0]) cmdx_usage(x, "commands.kick.usage");
    ServerPlayer *sp = sv_player_by_name(argv[0]);
    if (!sp) cmdx_fail(x, "commands.generic.player.notFound", 1, argv[0]);
    const char *reason = argc >= 2 ? join_args(argc, argv, 1) : NULL;
    char *json = reason ? sv_text_json(reason) : sv_translate_json("multiplayer.disconnect.kicked", 0, NULL);
    sv_kick_player(sp->name, json);
    free(json);
    if (reason) cmdx_notify(x, "commands.kick.success.reason", 2, sp->name, reason);
    else cmdx_notify(x, "commands.kick.success", 1, sp->name);
}

/* CommandBanPlayer */
static void c_ban(void *x, int argc, char **argv) {
    if (argc < 1 || !argv[0][0]) cmdx_usage(x, "commands.ban.usage");
    char name[17], uuid[37];
    resolve_profile(argv[0], name, uuid);
    if (sv_userlist_find(&g_server.banned_players, uuid, name)) cmdx_fail(x, "commands.ban.failed", 1, name);
    ServerUser *u = sv_userlist_add(&g_server.banned_players);
    snprintf(u->name, sizeof u->name, "%s", name);
    snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
    now_stamp(u->created, sizeof u->created);
    snprintf(u->source, sizeof u->source, "%s", cmdx_sender_name(x));
    snprintf(u->expires, sizeof u->expires, "forever");
    snprintf(u->reason, sizeof u->reason, "%s", argc >= 2 ? join_args(argc, argv, 1) : "Banned by an operator.");
    sv_userlist_save(&g_server.banned_players);
    char *json = sv_translate_json("multiplayer.disconnect.banned", 0, NULL);
    sv_kick_player(name, json);
    free(json);
    cmdx_notify(x, "commands.ban.success", 1, name);
}

/* CommandBanIp: an address, or the address a connected player is on */
static int looks_like_ip(const char *s) {
    int dots = 0, digits = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '.') { if (!digits) return 0; dots++; digits = 0; }
        else if (isdigit((unsigned char)*p)) { if (++digits > 3) return 0; }
        else return 0;
    }
    return dots == 3 && digits > 0;
}

static void ban_ip(void *x, const char *ip, const char *reason, const char *who) {
    if (sv_is_ip_banned(ip, NULL, 0)) cmdx_fail(x, "commands.banip.failed", 1, ip);
    ServerUser *u = sv_userlist_add(&g_server.banned_ips);
    snprintf(u->ip, sizeof u->ip, "%s", ip);
    now_stamp(u->created, sizeof u->created);
    snprintf(u->source, sizeof u->source, "%s", cmdx_sender_name(x));
    snprintf(u->expires, sizeof u->expires, "forever");
    snprintf(u->reason, sizeof u->reason, "%s", reason);
    sv_userlist_save(&g_server.banned_ips);
    /* every player on that address goes */
    char names[512] = "";
    size_t o = 0;
    for (int i = g_server.player_count - 1; i >= 0; i--) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->c || strcmp(sp->c->ip, ip)) continue;
        int n = snprintf(names + o, sizeof names - o, "%s%s", o ? ", " : "", sp->name);
        if (n > 0 && (size_t)n < sizeof names - o) o += (size_t)n;
        char *json = sv_translate_json("multiplayer.disconnect.banned", 0, NULL);
        sv_disconnect(sp->c, json);
        free(json);
    }
    (void)who;
    if (names[0]) cmdx_notify(x, "commands.banip.success.players", 2, ip, names);
    else cmdx_notify(x, "commands.banip.success", 1, ip);
}

static void c_ban_ip(void *x, int argc, char **argv) {
    if (argc < 1 || !argv[0][0]) cmdx_usage(x, "commands.banip.usage");
    const char *reason = argc >= 2 ? join_args(argc, argv, 1) : "Banned by an operator.";
    if (looks_like_ip(argv[0])) { ban_ip(x, argv[0], reason, NULL); return; }
    ServerPlayer *sp = sv_player_by_name(argv[0]);
    if (!sp || !sp->c) cmdx_fail(x, "commands.banip.invalid", 0);
    ban_ip(x, sp->c->ip, reason, sp->name);
}

/* CommandPardonPlayer */
static void c_pardon(void *x, int argc, char **argv) {
    if (argc != 1 || !argv[0][0]) cmdx_usage(x, "commands.unban.usage");
    char name[17], uuid[37];
    resolve_profile(argv[0], name, uuid);
    ServerUser *u = sv_userlist_find(&g_server.banned_players, uuid, name);
    if (!u) cmdx_fail(x, "commands.unban.failed", 1, name);
    snprintf(name, sizeof name, "%s", u->name[0] ? u->name : name);
    sv_userlist_remove(&g_server.banned_players, u);
    cmdx_notify(x, "commands.unban.success", 1, name);
}
static void t_banned(void *c, int argc, char **argv) {
    (void)argv;
    if (argc != 1) return;
    const char *v[256];
    int n = 0;
    for (int i = 0; i < g_server.banned_players.n && n < 256; i++) v[n++] = g_server.banned_players.v[i].name;
    cmdx_complete(c, v, n);
}

/* CommandPardonIp */
static void c_pardon_ip(void *x, int argc, char **argv) {
    if (argc != 1 || !argv[0][0]) cmdx_usage(x, "commands.unbanip.usage");
    if (!looks_like_ip(argv[0])) cmdx_fail(x, "commands.unbanip.invalid", 0);
    ServerUserList *l = &g_server.banned_ips;
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].ip, argv[0])) {
            sv_userlist_remove(l, &l->v[i]);
            cmdx_notify(x, "commands.unbanip.success", 1, argv[0]);
            return;
        }
    cmdx_fail(x, "commands.unbanip.invalid", 0);
}
static void t_banned_ips(void *c, int argc, char **argv) {
    (void)argv;
    if (argc != 1) return;
    const char *v[256];
    int n = 0;
    for (int i = 0; i < g_server.banned_ips.n && n < 256; i++) v[n++] = g_server.banned_ips.v[i].ip;
    cmdx_complete(c, v, n);
}

/* CommandListBans */
static void list_names(void *x, ServerUserList *l, int ips) {
    char line[1024] = "";
    size_t o = 0;
    for (int i = 0; i < l->n; i++) {
        int n = snprintf(line + o, sizeof line - o, "%s%s", i ? ", " : "", ips ? l->v[i].ip : l->v[i].name);
        if (n < 0 || (size_t)n >= sizeof line - o) break;
        o += (size_t)n;
    }
    cmdx_say_raw(x, line);
}
static void c_banlist(void *x, int argc, char **argv) {
    int ips = argc > 0 && !strcmp(argv[0], "ips");
    if (argc > 0 && !ips && strcmp(argv[0], "players")) cmdx_usage(x, "commands.banlist.usage");
    if (ips) {
        cmdx_say(x, "", "commands.banlist.ips", 1, S_int(g_server.banned_ips.n));
        list_names(x, &g_server.banned_ips, 1);
    } else {
        cmdx_say(x, "", "commands.banlist.players", 1, S_int(g_server.banned_players.n));
        list_names(x, &g_server.banned_players, 0);
    }
}
static void t_banlist(void *c, int argc, char **argv) {
    (void)argv;
    if (argc == 1) { static const char *const v[] = {"ips", "players"}; cmdx_complete(c, v, 2); }
}

/* CommandWhitelist */
static void c_whitelist(void *x, int argc, char **argv) {
    if (argc < 1) cmdx_usage(x, "commands.whitelist.usage");
    const char *sub = argv[0];
    if (!strcmp(sub, "on")) {
        if (argc != 1) cmdx_usage(x, "commands.whitelist.usage");
        g_server.whitelist_enforced = 1;
        g_server.props.white_list = 1;
        cmdx_notify(x, "commands.whitelist.enabled", 0);
    } else if (!strcmp(sub, "off")) {
        if (argc != 1) cmdx_usage(x, "commands.whitelist.usage");
        g_server.whitelist_enforced = 0;
        g_server.props.white_list = 0;
        cmdx_notify(x, "commands.whitelist.disabled", 0);
    } else if (!strcmp(sub, "list")) {
        cmdx_say(x, "", "commands.whitelist.list", 2, S_int(g_server.whitelist.n), S_int(g_server.usercache.n));
        list_names(x, &g_server.whitelist, 0);
    } else if (!strcmp(sub, "reload")) {
        sv_userlists_load();
        g_server.whitelist_enforced = g_server.props.white_list;
        cmdx_notify(x, "commands.whitelist.reloaded", 0);
    } else if (!strcmp(sub, "add")) {
        if (argc != 2) cmdx_usage(x, "commands.whitelist.add.usage");
        char name[17], uuid[37];
        resolve_profile(argv[1], name, uuid);
        if (!sv_userlist_find(&g_server.whitelist, uuid, name)) {
            ServerUser *u = sv_userlist_add(&g_server.whitelist);
            snprintf(u->name, sizeof u->name, "%s", name);
            snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
            sv_userlist_save(&g_server.whitelist);
        }
        cmdx_notify(x, "commands.whitelist.add.success", 1, name);
    } else if (!strcmp(sub, "remove")) {
        if (argc != 2) cmdx_usage(x, "commands.whitelist.remove.usage");
        char name[17], uuid[37];
        resolve_profile(argv[1], name, uuid);
        ServerUser *u = sv_userlist_find(&g_server.whitelist, uuid, name);
        if (u) sv_userlist_remove(&g_server.whitelist, u);
        cmdx_notify(x, "commands.whitelist.remove.success", 1, name);
        /* PlayerList.reloadWhitelist: whoever is no longer allowed is dropped */
        if (g_server.whitelist_enforced) {
            ServerPlayer *sp = sv_player_by_name(name);
            if (sp && sp->c && !sv_userlist_find(&g_server.ops, uuid, name)) {
                char *json = sv_translate_json("multiplayer.disconnect.not_whitelisted", 0, NULL);
                sv_disconnect(sp->c, json);
                free(json);
            }
        }
    } else cmdx_usage(x, "commands.whitelist.usage");
}
static void t_whitelist(void *c, int argc, char **argv) {
    if (argc == 1) {
        static const char *const v[] = {"on", "off", "list", "add", "remove", "reload"};
        cmdx_complete(c, v, 6);
        return;
    }
    if (argc == 2 && !strcmp(argv[0], "add")) { t_players(c, 1, argv + 1); return; }
    if (argc == 2 && !strcmp(argv[0], "remove")) {
        const char *v[256];
        int n = 0;
        for (int i = 0; i < g_server.whitelist.n && n < 256; i++) v[n++] = g_server.whitelist.v[i].name;
        cmdx_complete(c, v, n);
    }
}

/* CommandSetPlayerTimeout */
static void c_setidletimeout(void *x, int argc, char **argv) {
    if (argc != 1) cmdx_usage(x, "commands.setidletimeout.usage");
    char *end = NULL;
    long v = strtol(argv[0], &end, 10);
    if (!end || *end || v < 0) cmdx_fail(x, "commands.generic.num.invalid", 1, argv[0]);
    g_server.player_idle_timeout = (int)v;
    cmdx_notify(x, "commands.setidletimeout.success", 1, S_int(v));
}

static const CmdExt SERVER_COMMANDS[] = {
    {"stop", NULL, "commands.stop.usage", 4, c_stop, NULL},
    {"save-all", NULL, "commands.save.usage", 4, c_save_all, NULL},
    {"save-off", NULL, "commands.save-off.usage", 4, c_save_off, NULL},
    {"save-on", NULL, "commands.save-on.usage", 4, c_save_on, NULL},
    {"list", NULL, "commands.players.usage", 0, c_list, t_list},
    {"op", NULL, "commands.op.usage", 3, c_op, t_players},
    {"deop", NULL, "commands.deop.usage", 3, c_deop, t_ops},
    {"kick", NULL, "commands.kick.usage", 3, c_kick, t_players},
    {"ban", NULL, "commands.ban.usage", 3, c_ban, t_players},
    {"ban-ip", NULL, "commands.banip.usage", 3, c_ban_ip, t_players},
    {"pardon", NULL, "commands.unban.usage", 3, c_pardon, t_banned},
    {"pardon-ip", NULL, "commands.unbanip.usage", 3, c_pardon_ip, t_banned_ips},
    {"banlist", NULL, "commands.banlist.usage", 3, c_banlist, t_banlist},
    {"whitelist", NULL, "commands.whitelist.usage", 3, c_whitelist, t_whitelist},
    {"setidletimeout", NULL, "commands.setidletimeout.usage", 3, c_setidletimeout, NULL},
};
#define SERVER_COMMAND_COUNT ((int)(sizeof SERVER_COMMANDS / sizeof SERVER_COMMANDS[0]))

void sv_commands_register(void) {
    static int done;
    if (done) return;
    done = 1;
    commands_init();
    commands_register_ext(SERVER_COMMANDS, SERVER_COMMAND_COUNT);
}

/* DedicatedServer.executePendingCommands: one line from the console, run as the server itself. An empty line is
 * ignored; a leading '/' is optional, as it is in vanilla's console. */
void sv_console_command(const char *line) {
    if (!line) return;
    while (*line == ' ' || *line == '\t') line++;
    if (!*line) return;
    World *w = server_overworld();
    if (!w) w = g_server.g ? g_server.g->world : NULL;
    if (!g_server.g || !w) { sv_warn("No world is loaded; cannot run '%s'", line); return; }
    commands_execute_console_in(g_server.g, w, line[0] == '/' ? line + 1 : line);
}
