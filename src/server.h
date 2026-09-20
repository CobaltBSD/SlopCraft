/* server.h - the Minecraft 1.12.2 server (protocol 340): vanilla clients and SlopCraft's own multiplayer client join
 * worlds hosted by SlopCraft, either opened to LAN from single player (IntegratedServer.shareToLAN) or run headless by
 * the dedicated server (build target slopcraft-server).
 *
 *   server_net.c       NetworkSystem / NetworkManager: listening socket (Winsock / BSD, non-blocking), connections,
 *                      NetHandlerHandshakeTCP, NetHandlerStatusServer (server list ping, favicon), LegacyPingHandler,
 *                      NetHandlerLoginServer (offline mode, compression), keep-alive, timeouts, disconnects
 *   server_players.c   PlayerList / EntityPlayerMP: joining, playerdata/<uuid>.dat, respawn, dimension change, chat
 *                      broadcast, permission levels, the per-player sync (health, XP, abilities, time, weather)
 *   server_play.c      NetHandlerPlayServer: every serverbound play packet, PlayerInteractionManager
 *   server_send.c      the clientbound packet encoders (SPacket*.writePacketData)
 *   server_chunks.c    PlayerChunkMap / PlayerChunkMapEntry: SPacketChunkData, unload, block and multi-block changes
 *   server_track.c     EntityTracker / EntityTrackerEntry: spawn, movement, metadata, equipment, passengers, effects
 *   server_window.c    server-side containers: SPacketOpenWindow, window clicks with transaction ids, detectAndSendChanges
 *   server_props.c     server.properties, eula.txt, ops.json / whitelist.json / banned-players.json / banned-ips.json /
 *                      usercache.json (PropertyManager, ServerEula, UserList*, PlayerProfileCache)
 *   server_lan.c       ThreadLanServerPing (the "[MOTD]..[/MOTD][AD]port[/AD]" multicast) and GuiShareToLan
 *   server_commands.c  the dedicated-server-only commands (op, deop, kick, ban, ban-ip, pardon, pardon-ip, banlist,
 *                      list, whitelist, stop, save-all, save-on, save-off, setidletimeout)
 *   server_main.c      DedicatedServer: main(), the console, the tick loop (only in slopcraft-server)
 *   server_headless.c  the headless build's stand-ins for the client (window, GL 1.1, audio) (only in slopcraft-server)
 *
 * Implemented so far: server_net.c holds the listening socket, the connection list, NetHandlerHandshakeTCP and
 * NetHandlerStatusServer, so a vanilla client's server list shows the server with its MOTD, version and player
 * count, and the shared helpers (sv_send / sv_disconnect / sv_log / the JSON text components / offline UUIDs).
 * A client that asks for the login state is answered with SPacketDisconnect saying joining is not available yet:
 * everything from NetHandlerLoginServer.tryAcceptPlayer onwards - the player list, the play handler, the chunk map,
 * the entity tracker, the windows, server.properties and the user lists - is still to be written, in the files
 * listed above.  tests/test_server.c drives the parts that exist over a real socket.
 *
 * Online mode (Mojang session authentication) needs sessionserver.mojang.com, so it is not supported: a dedicated server
 * with online-mode=true refuses to start, and a LAN world accepts players the way the integrated server does when the
 * session service cannot verify them (with offline profiles).
 *
 * Integration (small marked hooks elsewhere): game.c calls server_tick_pre / server_tick_post around the integrated
 * server's world tick and server_stop when the world is left; the pause menu opens screen_share_to_lan(). */
#ifndef SC_SERVER_H
#define SC_SERVER_H

#include "net.h"
#include "entity.h"
#include "player.h"

#define SERVER_MAX_CONNS 256
#define SERVER_MAX_PLAYERS 256

/* connection states (EnumConnectionState) */
enum { SVC_HANDSHAKE, SVC_STATUS, SVC_LOGIN, SVC_PLAY };
/* NetHandlerLoginServer.LoginState */
enum { SVL_HELLO, SVL_KEY, SVL_AUTHENTICATING, SVL_READY_TO_ACCEPT, SVL_DELAY_ACCEPT, SVL_ACCEPTED };

typedef struct ServerPlayer ServerPlayer;

/* NetworkManager + the connection's current INetHandler */
typedef struct ServerConn {
    NetConn conn;
    int state;                 /* SVC_* */
    char addr[80];             /* SocketAddress.toString(): "/127.0.0.1:54321" */
    char ip[64];               /* EntityPlayerMP.getPlayerIP */
    int first_read_done;       /* LegacyPingHandler only looks at the first read */
    int status_handled;        /* NetHandlerStatusServer.handled */
    int login_state;           /* SVL_* */
    int login_timer;           /* connectionTimer: 600 ticks */
    char name[17];             /* GameProfile */
    uint8_t uuid[16];
    ServerPlayer *delayed;     /* DELAY_ACCEPT: the new player waiting for the old one to leave */
    ServerPlayer *player;      /* SVC_PLAY */
    double last_read;          /* ReadTimeoutHandler(30) */
    int closing;               /* a disconnect packet was queued: flush, then close */
    double close_deadline;
    int dead;                  /* closed; removed by the network tick */
    char reason[256];          /* disconnect reason (plain text, for the log) */
} ServerConn;

/* Client settings (CPacketClientSettings) */
typedef struct ServerClientSettings {
    char language[17];
    int view_distance, chat_visibility, chat_colors, skin_parts, main_hand;
} ServerClientSettings;

/* EntityPlayerMP + NetHandlerPlayServer state of a player in the player list. The host of a LAN world has one too
 * (c == NULL): it plays through the local client, so nothing is sent to it. */
struct ServerPlayer {
    Player *p;
    ServerConn *c;             /* NULL for the host */
    char name[17];
    uint8_t uuid[16];
    char uuid_str[37];
    int ping;
    int perm_level;            /* sent with SPacketEntityStatus 24..28 */
    ServerClientSettings settings;
    int64_t last_active;       /* EntityPlayerMP.playerLastActiveTime (ms) */
    /* NetHandlerPlayServer */
    int network_tick_count;
    int64_t keepalive_time, keepalive_key;
    int keepalive_pending;
    int chat_spam, item_drop_threshold;
    double first_good[3], last_good[3];
    Entity *lowest_ridden;
    double lowest_ridden_pos[3], lowest_ridden_pos1[3];
    int has_target;
    double target[3];
    int teleport_id, last_position_update;
    int floating, floating_ticks, vehicle_floating, vehicle_floating_ticks;
    int move_packets, last_move_packets;
    int invulnerable_dimension_change;
    int queued_end_exit;
    int disconnected;          /* onDisconnect ran */
    /* PlayerChunkMap */
    int chunk_map_added;
    double managed_x, managed_z;
    int managed_radius;
    /* EntityPlayerMP.onUpdateEntity change detection */
    float last_health;
    int last_food, last_saturation_zero, last_experience, last_level_sent;
    float last_absorption;
    int last_armor, last_xp_level, last_xp_total;
    int last_held_slot;
    int abilities_dirty;
    /* windows (server_window.c) */
    int window_counter;        /* currentWindowId (1..100) */
    void *window;              /* open container (NULL = the inventory container, window 0) */
    void *inv_window;          /* the player inventory container (window 0) */
    int pending_tx_window, pending_tx;   /* pendingTransactions (one entry per window id is enough: the client waits) */
    int pending_tx_valid;
    int changing_quantity_only;
    /* entity tracking of this player's own view (server_track.c) */
    int tracked_self;
    /* statistics requests / advancement tab */
    int adv_sent;              /* the first SPacketAdvancementInfo (reset = true) went out */
    char selected_tab[128];
    /* spectator camera */
    Entity *spectating;
    /* resource pack */
    int resource_pack_status;
    /* sign editing (TileEntitySign.getPlayer / isEditable) */
    int sign_editing, sign_x, sign_y, sign_z;
    /* a portal asked for a dimension change during the entity update: done after it */
    int has_pending_dimension, pending_dimension;
    /* capability / game mode / held slot changes made by the game logic (sent from sv_player_sync) */
    int last_caps, last_game_type, last_game_type_known, held_known;
    /* digging (PlayerInteractionManager) */
    int digging, dig_x, dig_y, dig_z, dig_start_tick, dig_last_progress;
    int dig_delayed, dig_delayed_x, dig_delayed_y, dig_delayed_z, dig_delayed_start;
    int dig_ticks;
    /* per-player state kept for the single-player globals (ender chest; advancements / stats / recipe book) */
    void *selected_tab_extra;
    void *progress;
};

typedef struct ServerProps {
    /* server.properties (PropertyManager), with the 1.12.2 defaults */
    char generator_settings[4096];
    int op_permission_level;
    int allow_nether;
    char level_name[128];
    int enable_query;
    int allow_flight;
    int prevent_proxy_connections;
    int server_port;
    int max_world_size;
    char level_type[32];
    int enable_rcon;
    char level_seed[128];
    int force_gamemode;
    char server_ip[64];
    int network_compression_threshold;
    int max_build_height;
    int spawn_npcs;
    int white_list;
    int spawn_animals;
    int hardcore;
    int snooper_enabled;
    char resource_pack_sha1[64];
    int online_mode;
    char resource_pack[512];
    int pvp;
    int difficulty;
    int enable_command_block;
    int gamemode;
    int player_idle_timeout;
    int max_players;
    int max_tick_time;
    int spawn_monsters;
    int generate_structures;
    int view_distance;
    char motd[256];
    int spawn_protection;      /* only written/read when present (DedicatedServer.getSpawnProtectionSize, default 16) */
} ServerProps;

/* a UserList entry (ops.json / whitelist.json / banned-players.json / banned-ips.json / usercache.json) */
typedef struct ServerUser {
    char uuid[37];
    char name[17];
    char ip[64];               /* banned-ips */
    int level;                 /* ops: permission level */
    int bypass;                /* ops: bypassesPlayerLimit */
    char created[40], source[64], expires[40], reason[256];   /* bans ("forever" expiry) */
    char expires_on[40];       /* usercache: "yyyy-MM-dd HH:mm:ss Z" */
} ServerUser;

typedef struct ServerUserList {
    ServerUser *v;
    int n, cap;
    char file[64];
} ServerUserList;

typedef struct Server {
    int running;
    int dedicated;             /* DedicatedServer (else IntegratedServer shared to LAN) */
    int stopping;
    Game *g;                   /* the client (integrated) or the headless stand-in (dedicated) */
    char data_dir[1024];       /* MinecraftServer.getDataDirectory: where server.properties / ops.json live */
    char world_dir[1100];      /* the save directory of the overworld */
    NetSocket listener;
    int port;
    char motd[256];
    int max_players;
    int view_distance;         /* PlayerList.viewDistance (3..32 when applied) */
    int compression_threshold;
    int online_mode;
    int allow_flight, pvp, spawn_animals, spawn_npcs, allow_nether, command_blocks, hardcore;
    int build_limit;
    int spawn_protection;
    int player_idle_timeout;   /* minutes, 0 = never */
    int game_type_override;    /* PlayerList.gameType (-1 none) */
    int commands_allowed_for_all;
    int force_gamemode;
    int op_level;
    int whitelist_enforced;
    int saving_disabled;       /* save-off */
    char resource_pack_url[512], resource_pack_hash[64];
    char owner[17];            /* integrated: the host's name (getServerOwner) */
    ServerProps props;
    /* worlds by dimension index (0 overworld, 1 nether, 2 end); world_owned: opened (and freed) by the server */
    World *worlds[3];
    int world_owned[3];
    /* connections and players */
    ServerConn *conns[SERVER_MAX_CONNS];
    int conn_count;
    ServerPlayer *players[SERVER_MAX_PLAYERS];   /* playerEntityList, in join order */
    int player_count;
    int64_t tick_counter;
    int player_ping_index;
    int64_t status_refresh_ns;  /* nanoTimeSinceStatusRefresh */
    char *status_players_json;  /* the cached "players" sample */
    char *favicon;              /* "data:image/png;base64,..." or NULL */
    JRandom rand;
    /* user lists */
    ServerUserList ops, whitelist, banned_players, banned_ips, usercache;
    /* LAN */
    int lan_public;
    struct NetThread *lan_thread;
    volatile int lan_stop;
} Server;

extern Server g_server;

/* ------------------------------------------------------------------ lifecycle (server_net.c) */
int  server_is_running(void);
/* opens the listening socket (ip "" = every interface; port 0 = any free port). 0 ok, -1 failed (message in err) */
int  server_listen(const char *ip, int port, char *err, size_t errlen);
void server_network_tick(void);                 /* accept, read, handle packets of every connection, flush */
void server_flush_all(void);
void server_close_listener(void);
/* the integrated server: installs the hooks on the host's world and starts listening (shareToLAN) */
int  server_start_integrated(Game *g, int port, int game_type, int allow_cheats, char *err, size_t errlen);
void server_stop(void);                          /* MinecraftServer.stopServer: kicks everybody, saves, closes */
/* called by game.c around the integrated server's part of run_tick (no-ops while no server runs) */
void server_tick_pre(Game *g);
void server_tick_post(Game *g);
int  server_lan_public(void);                    /* IntegratedServer.getPublic: the game does not pause */
/* all non-spectator players sleep long enough (WorldServer.areAllPlayersAsleep); single player: the local player */
int  server_all_players_asleep(World *w);
void server_wake_all_players(World *w);          /* WorldServer.wakeAllPlayers */
/* world.c hook: a chunk is within radius chunks of any player of w (random ticks, unloading) */
int  server_chunk_near_player(World *w, int cx, int cz, int radius);

/* ------------------------------------------------------------------ connections (server_net.c) */
void sv_disconnect(ServerConn *c, const char *json_reason);   /* SPacketDisconnect (login or play) + close */
void sv_disconnect_tr(ServerConn *c, const char *key);        /* TextComponentTranslation(key) */
int  sv_send(ServerConn *c, int id, const Buf *payload);       /* 0 ok */
void sv_log(const char *fmt, ...);                             /* "[HH:MM:SS] [Server thread/INFO]: ..." */
void sv_warn(const char *fmt, ...);
/* UUID.nameUUIDFromBytes("OfflinePlayer:" + name) */
void sv_offline_uuid(const char *name, uint8_t out[16]);
void sv_md5(const uint8_t *p, size_t n, uint8_t out[16]);
/* the status response JSON (ServerStatusResponse.Serializer); malloc'd */
char *sv_status_json(void);
void sv_refresh_status(void);                    /* refreshStatusNextTick */
int  sv_load_favicon(const char *path);          /* server-icon.png: must be 64x64 */

/* ------------------------------------------------------------------ JSON text components */
void sv_json_escape(Buf *b, const char *s);                  /* "..." with escapes */
char *sv_text_json(const char *text);                        /* {"text":"..."} (malloc'd) */
/* {"translate":key,"with":[args...]}; each arg is JSON already when it starts with '{', else a string */
char *sv_translate_json(const char *key, int n, const char *const *args);
char *sv_translate_json_color(const char *key, const char *color, int n, const char *const *args);

/* ------------------------------------------------------------------ players (server_players.c) */
ServerPlayer *sv_player_by_name(const char *name);           /* case insensitive */
ServerPlayer *sv_player_by_uuid(const uint8_t uuid[16]);
ServerPlayer *sv_player_of(const Entity *e);                  /* NULL when e is not a player in the list */
void sv_accept_player(ServerConn *c);                          /* NetHandlerLoginServer.tryAcceptPlayer */
void sv_login_tick(ServerConn *c);                             /* NetHandlerLoginServer.update */
void sv_player_disconnected(ServerPlayer *sp, const char *reason);   /* NetHandlerPlayServer.onDisconnect */
void sv_players_tick(void);                                    /* NetHandlerPlayServer.update for everyone + onTick */
void sv_broadcast_chat_json(const char *json, int type);       /* PlayerList.sendMessage (host: game_chat) */
void sv_send_chat_json(ServerPlayer *sp, const char *json, int type);   /* type 0 chat, 1 system, 2 game info */
void sv_send_chat_text(ServerPlayer *sp, const char *formatted, int type);
void sv_save_all_players(void);
void sv_update_permission_level(ServerPlayer *sp);
int  sv_can_send_commands(const char *name, const uint8_t uuid[16]);

/* ------------------------------------------------------------------ play (server_play.c) */
void sv_handle_play(ServerPlayer *sp, int id, PRead *r);
void sv_set_player_location(ServerPlayer *sp, double x, double y, double z, float yaw, float pitch, int flags);

#endif
