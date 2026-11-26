/* server.h - the Minecraft 1.12.2 server (protocol 340): vanilla clients and SlopCraft's own multiplayer client join
 * worlds hosted by SlopCraft.  There is one world model and one code path: the server owns the WorldServer, every
 * player - single player's own included - joins it over a connection, and "Open to LAN"
 * (IntegratedServer.shareToLAN) only opens a socket onto the server that is already running.  The dedicated
 * server (build target slopcraft-server) is the same code with its own main() and no client attached.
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
 *   server_progress.c  the per-player statistics, advancements, recipe book and the scoreboard packets
 *   server_main.c      DedicatedServer: main(), the console, the tick loop (only in slopcraft-server)
 *   server_headless.c  the server build's audio.h stand-in (the window and the GL 1.1 come from the headless
 *                      front end's platform_headless.c and gl_null.c); only in slopcraft-server
 *
 * There are two front doors to the same code: single player itself (Minecraft.launchIntegratedServer, which opens
 * the world and hands the client a loopback connection - the pause menu's "Open to LAN" then only binds a socket
 * and starts the multicast announcement) and build/slopcraft-server, built by "make server". The server build
 * links the same world, block, entity, generator and command code the client links and no window system, GL or
 * audio backend at all; "make server-check" proves that from the binary's import table.
 *
 * Implemented, which is all of it - single player is this code:
 *   server_net.c       the listening socket, the connection list, NetHandlerHandshakeTCP, NetHandlerStatusServer,
 *                      NetHandlerLoginServer in offline mode, MinecraftServer's lifecycle (server_start_split when
 *                      a world is opened, server_publish_split for shareToLAN, server_tick_pre / server_tick_post,
 *                      server_stop) and the shared helpers
 *   server_players.c   PlayerList: the join sequence packet for packet, the player list, chat, playerdata/<uuid>.dat,
 *                      the per-tick health / experience / abilities sync, keep-alive and logging out; respawning
 *                      (recreatePlayerEntity) and changing dimension (EntityPlayerMP.changeDimension /
 *                      PlayerList.changePlayerDimension / transferEntityToWorld): the SPacketRespawn, the bed and
 *                      world-spawn rules, the 8:1 coordinate scaling, the End's arrival platform and
 *                      Teleporter.placeInPortal (dimension.c), and the portal counter of Entity.onEntityUpdate
 *   server_send.c      the clientbound writers, the PlayerList broadcast helpers, and ServerWorldEventHandler:
 *                      the sounds and world events a world the server owns raises become SPacketSoundEffect /
 *                      SPacketCustomSound / SPacketEffect for the players in range (its generic particles show
 *                      nothing, as vanilla's); WorldServer.spawnParticle's SPacketParticles (sv_world_particles)
 *   server_chunks.c    PlayerChunkMap / PlayerChunkMapEntry: chunk streaming in vanilla's order and budgets, unload,
 *                      block and multi-block changes, SPacketChunkData
 *   server_play.c      NetHandlerPlayServer: the teleport handshake, movement (with handleFalling, so a remote
 *                      player takes fall damage), digging, using an item on a block, chat and commands,
 *                      keep-alive, client settings, the held slot, swings, sneak / sprint / the riding jumps and
 *                      OPEN_INVENTORY, abilities, CPacketUseEntity's ATTACK and INTERACT, the vehicle packets
 *                      (CPacketVehicleMove / SteerBoat / Input and SPacketMoveVehicle) and CPacketSpectate
 *   server_window.c    the server-side containers: a Container per open window built on the same
 *                      container_slot_click (gui_inventory.c) single player clicks through, window id allocation,
 *                      detectAndSendChanges, SPacketWindowItems / SetSlot / WindowProperty, the transaction
 *                      handshake of processClickWindow, and SPacketOpenWindow for every window kind vanilla has:
 *                      chest, ender chest, dispenser, dropper, hopper, shulker box, furnace, brewing stand,
 *                      crafting table, chest and hopper minecarts, the enchanting table, the anvil, the beacon,
 *                      villager trading (MC|TrList / MC|TrSel) and the horse inventory
 *   server_track.c     EntityTracker / EntityTrackerEntry: track's per-class range / frequency / velocity table,
 *                      the spawn packets of every entity kind with the metadata, attributes, equipment, effects
 *                      and passengers behind them, the fixed-point movement packets with the 400-tick forced
 *                      teleport and the "moved too far" fallback, head rotation, and SPacketDestroyEntities
 *                      batched per player.  It carries the server-side mirror of EntityDataManager: the whole
 *                      DataParameter set of an entity is built from the entity's own fields (the exact inverse of
 *                      entity_net.c's decoder) and diffed against the last set sent, so SPacketEntityMetadata,
 *                      SPacketEntityProperties and SPacketEntityEquipment carry what vanilla's dirty flags would
 *                      without any of the entity code knowing that a server exists
 *   server_progress.c  the four subsystems that used to belong to the local client alone, now per player:
 *                      StatisticsManagerServer (<world>/stats/<uuid>.json, SPacketStatistics on REQUEST_STATS),
 *                      PlayerAdvancements (<world>/advancements/<uuid>.json, SPacketAdvancementInfo with the
 *                      definitions on the first sync and CPacketSeenAdvancements / SPacketSelectAdvancementsTab),
 *                      RecipeBookServer (SPacketRecipeBook INIT / ADD, CPacketRecipeInfo, CPacketPlaceRecipe with
 *                      SPacketPlaceGhostRecipe) and ServerScoreboard (SPacketScoreboardObjective /
 *                      SPacketUpdateScore / SPacketDisplayObjective / SPacketTeams, driven by scoreboard.c's
 *                      SbListener).  It also sends SPacketMaps for the filled maps a player carries, off the
 *                      MapData.MapInfo maps.c keeps per player.
 *   server_props.c     server.properties (PropertyManager, with Properties.store's key order), eula.txt, and
 *                      ops.json / whitelist.json / banned-players.json / banned-ips.json / usercache.json in
 *                      Gson's pretty-printed format
 *   server_lan.c       ThreadLanServerPing's announcement, IntegratedServer.shareToLAN and GuiShareToLan
 *   server_commands.c  PlayerList.allowUserToConnect and the dedicated-server commands, registered into
 *                      commands.c's one table (commands_register_ext) rather than duplicated there
 *   server_main.c      DedicatedServer: main(), the console reader and MinecraftServer.run's tick loop
 *   server_headless.c  the audio.h stand-in that keeps the server build free of a sound backend
 * The one thing the server does not drive is the command block, structure block and command minecart editors,
 * which are not containers: vanilla answers them with the tile entity update the chunk map already sends.
 * tests/test_server.c drives all of it twice over, once over a real socket and once over the loopback below,
 * including the whole join-and-play sequence, remote combat, a portal to the Nether and a respawn.
 *
 * ---- the loopback path: single player through the server ------------------------------------------------------
 * Vanilla's single player does not share a World with its integrated server: the server owns a WorldServer, the
 * client owns a WorldClient, and packets cross a Netty LocalChannel.  Neither does this one, and there is no
 * other shape: game.c's game_load_world / game_create_world_with call server_start_split, which opens the world
 * and installs the hooks on it, and then net_connect_local logs the client in over a NetPipe.  g->world is always
 * a WorldClient, in single player exactly as in multiplayer, and the world tick, the random ticks, the entities,
 * the autosave, the statistics, the advancements and the gameLoopFunction all run on the server's copy.
 *
 * On top of that, server_thread_start puts MinecraftServer.run's tick loop on a thread of its own, so a slow
 * server tick is no longer a slow frame.  That is the default, as it is in vanilla; --no-server-thread /
 * SC_SERVER_THREAD=0 ticks the server from game.c's run_tick instead, between server_tick_pre and
 * server_tick_post, and a world with mods loaded does the same whatever the flag says (Lua runs on the game
 * thread and on no other).
 *
 * The transport: net.h's NetPipe is NetworkManager.provideLocalClient in C - two FIFO queues of already-serialised
 * (id, payload) records under one mutex, no length framing, no zlib, no AES and no socket. server_accept_local
 * (NetworkSystem.addLocalEndpoint) attaches the server end, which then joins the ordinary connection list and is
 * polled, disconnected and logged like any other; the client end (net_client_start_local, through the
 * net_local_endpoint pointer this file installs) speaks the same handshake, login and play sequence.
 * SPacketEnableCompression is not sent over it, exactly as NetHandlerLoginServer skips it for a local channel.
 *
 * One trap the split sets, worth knowing about before adding a handler: a client Player and the server's own
 * Player for the same human now live in one process, so net_active() is true for both. A NetHandlerPlayServer
 * handler that calls an EntityPlayerSP-flavoured function (player_swing_hand, player_use_item,
 * player_use_item_on_block) would run the client's "tell the server" line and hand itself back the packet it had
 * just processed, looping forever inside one conn_poll. player.c tests the acting Player's own world
 * (sends_to_server) instead, and the handlers here call the EntityLivingBase / PlayerInteractionManager level
 * that vanilla's server calls.
 *
 * ---- the server thread ----------------------------------------------------------------------------------------
 * sv_thread_main is MinecraftServer.run: an elapsed-milliseconds accumulator at 50 ms a tick, at most 2000 ms of
 * backlog (the rest dropped with "Can't keep up!", at most one warning every 15 s) and a sleep of max(1, 50 -
 * carried). The client keeps its own Timer and its ten-tick cap; the two clocks are independent, which is the
 * point - a slow server tick is no longer a slow frame.
 *
 * Everything the server does runs on that thread: the connection list, the worlds and their entities, the
 * PlayerChunkMap, the EntityTracker, the containers, the statistics, advancements and recipe books of every
 * player, the scoreboard, the commands players type and the saves. The client keeps the renderer, the sound
 * engine, the particle manager, the chat buffer and its own WorldClient - and its own copies of the statistics,
 * advancement and recipe book tables, which are what the GuiStats and GuiScreenAdvancements screens read and
 * which the server never touches (server_progress.c). The channel between them is the pipe, plus three words the client writes
 * and the thread reads at a tick boundary: thread_stop, pause_request (IntegratedServer.tick pauses the world
 * while a screen is open and the world is not shared to LAN) and publish_request (shareToLAN binds the socket on
 * the server's thread, not the client's).
 *
 * What the split needed before a thread could go under it, and where each piece is:
 *   - the host's connection is accepted before the thread starts (game.c), so only one thread ever touches the
 *     connection list;
 *   - the entity id counter and the entity list sequence are atomic, and the entity grid's query scratch buffer is
 *     thread-local (entity.c) - one shared buffer handed each thread the other's entities;
 *   - a World the renderer is not showing frees an unloaded chunk outright instead of queueing it on the
 *     renderer's deferred-free list (World.rendered, world.c), and the PlayerChunkMap drops its Chunk pointer when
 *     that happens (World.on_chunk_unload, server_chunks.c) - it used to keep one into freed memory, which only
 *     the deferred free was hiding;
 *   - the EntityTracker holds an Entity * per tracked entity. Vanilla drops the stale ones on its next tick
 *     because a chunk unloading only moves its entities to unloadedEntityList; ours are freed on the spot, so
 *     the tracker is told at the free instead (sv_track_entity_removed, called from entity.c's
 *     entity_forget_references - World.onEntityRemoved, which is where vanilla untracks too);
 *   - nothing in the world tick reaches into a client subsystem any more: sounds, world events and particles go
 *     out as packets (server_send.c), MovingSound and ParticleManager emitters are skipped for a world nobody is
 *     rendering, the statistics, advancements and recipe book of a served player are its own (ServerProgress
 *     below, never the client's tables), and a command that moves a player sends SPacketPlayerPosLook
 *     (EntityPlayerMP.setPositionAndUpdate) instead of writing into the client's Player.
 *     SC_THREADGUARD=1 (util.h) turns any remaining crossing into a warning naming the function.
 *   - mod code runs on both threads, one at a time, behind the mods' bus lock (mods.h, THREADING); with Lua mods
 *     loaded the server's thread holds it across each whole tick, so Lua never sees a server world mid-tick.
 *
 * Online mode (Mojang session authentication) needs sessionserver.mojang.com, so it is not supported: a dedicated server
 * with online-mode=true refuses to start, and a LAN world accepts players the way the integrated server does when the
 * session service cannot verify them (with offline profiles).
 *
 * Integration (small marked hooks elsewhere): game.c opens every world with server_start_split, calls
 * server_tick_pre / server_tick_post around the integrated server's world tick (both no-ops while the server has
 * a thread of its own), server_set_paused once a tick, and server_stop when the world is left, and its main() is
 * compiled out of the server build
 * (-DSC_SERVER) in favour of server_main.c's; gui_menus.c's pause menu opens screen_share_to_lan(); commands.c
 * carries the console and remote-player senders and the commands_register_ext table the dedicated commands go
 * into; server_players.c asks sv_allow_user_to_connect before accepting a login. */
#ifndef SC_SERVER_H
#define SC_SERVER_H

#include "net.h"
#include "entity.h"
#include "player.h"

#define SERVER_MAX_PLAYERS 256

/* connection states (EnumConnectionState) */
enum { SVC_HANDSHAKE, SVC_STATUS, SVC_LOGIN, SVC_PLAY };
/* NetHandlerLoginServer.LoginState */
enum { SVL_HELLO, SVL_KEY, SVL_AUTHENTICATING, SVL_READY_TO_ACCEPT, SVL_DELAY_ACCEPT, SVL_ACCEPTED };

typedef struct ServerPlayer ServerPlayer;

/* The per-player state of the three subsystems that are single-player globals otherwise: the statistics table
 * (stats.c), the advancement progress and the recipe book (advancements.c).  Each is created by its own module
 * on first use and freed when the player logs out; nothing here knows what is behind the pointers.  A player the
 * server serves has one of these, the local client has the module's own copy, and no entry point ever swaps
 * between them - which is what keeps a served player's counters on the server's thread. */
typedef struct ServerProgress {
    void *stats;
    void *adv;
    void *book;
} ServerProgress;
/* The progress of a player the server serves, allocated on first use; NULL for every other Entity (a client-side
 * player, or any non-player). */
ServerProgress *server_player_progress(const Entity *e);
/* the overworld a running server owns, NULL when none does (scoreboard.c: the scoreboard follows the save) */
World *server_overworld(void);
/* InventoryEnderChest of a player the server serves: its own 27 slots, which are the global in gui_containers.c
 * only while server_window.c has that player bound. NULL for every other Entity, and then the global (the local
 * client's own box, gui_ender_items()) is the right one. */
ItemStack *server_player_ender_items(const Entity *e);
/* EntityPlayerMP.getName, its GameProfile's: the name of a player the server serves. NULL for every other Entity,
 * and then the local session's own name is the right one. With more than one player in the world the local name
 * is only ever the host's, so anything that names a player - chat, death messages, scoreboard display - has to
 * ask here first. */
const char *server_player_name(const Entity *e);

/* PlayerAdvancements.grantCriterion's announcement for a player the server serves: to the whole player list as a
 * chat component. 0 when the entity is not a player the server serves. (Its client hears of the progress from the
 * player's next flushDirty, server_progress.c.) */
int server_advancement_announce(Entity *player, const char *key, const struct Advancement *advancement);
void sv_progress_reload_advancements(void);   /* PlayerList.reloadResources (/reload) */
/* MinecraftServer.getPlayerProfileCache (usercache.json): getProfileByUUID (1 with the name, 0 unknown) and
 * getGameProfileForUsername (1 with the UUID: an unknown name gets its offline profile, cached); -1 for both when
 * no server is running */
int server_profile_by_uuid(const char *uuid, char *name, size_t n);
int server_profile_by_name(const char *name, char uuid[37]);
/* EntityPlayer.getDisplayName as a JSON component (team name, "/msg" click, SHOW_ENTITY hover, insertion) */
void sv_player_display_json(Entity *e, const char *name, char *out, size_t n);

/* NetworkManager + the connection's current INetHandler */
typedef struct ServerConn {
    NetConn conn;
    int state;                 /* SVC_* */
    char addr[80];             /* NetworkManager.getRemoteAddress().toString(): "/127.0.0.1:54321" for a socket
                                * (InetSocketAddress), "local:E:1a2b3c4d" for the pipe (Netty's ephemeral
                                * LocalAddress of the client's end) */
    uint32_t profile_hash;     /* the login GameProfile's System.identityHashCode (sv_identity_hash) */
    int profile_complete;      /* tryAcceptPlayer replaced it with the offline profile, which has the UUID */
    char ip[64];               /* EntityPlayerMP.getPlayerIP */
    int io_thread;             /* the Netty IO thread a socket connection was given (accept order, round robin over
                                * NioEventLoopGroup's 2 x cores), for the debug lines that name it */
    int writer_wanted;         /* its writer thread is started when its first packet arrives (server_net.c) */
    int status_handled;        /* NetHandlerStatusServer.handled */
    int login_state;           /* SVL_* */
    int login_timer;           /* connectionTimer: 600 ticks */
    char name[17];             /* GameProfile */
    uint8_t uuid[16];
    ServerPlayer *delayed;     /* DELAY_ACCEPT: the new player waiting for the old one to leave */
    ServerPlayer *player;      /* SVC_PLAY */
    double last_read;          /* unused: ReadTimeoutHandler(30) is measured by the connection's reader thread */
    int closing;               /* a disconnect packet was queued: flush, then close */
    double close_deadline;
    int dead;                  /* closed; removed by the network tick */
    char reason[512];          /* disconnect reason (plain text, for the log) */
    int fml_marker;            /* [fgmisc] the handshake's address had FML's marker (C00Handshake.hasFMLMarker) */
    struct FmlConn *fml;       /* [fgmisc] FML's handshake with this client, while it runs (net_fml.c) */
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
    ServerConn *c;             /* its connection (the host's over the loopback) */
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
    /* portal.c: the world and the version of its portal set this player's client was last sent (SC|portal) */
    void *portal_world;
    unsigned portal_gen;
    Entity *lowest_ridden;
    double lowest_ridden_pos[3], lowest_ridden_pos1[3];
    int has_target;
    double target[3];
    int teleport_id, last_position_update;
    int floating, floating_ticks, vehicle_floating, vehicle_floating_ticks;
    int move_packets, last_move_packets;
    int invulnerable_dimension_change;
    int respawn_invulnerability_ticks;   /* EntityPlayerMP.respawnInvulnerabilityTicks: 60 for a new one */
    int queued_end_exit;
    /* World.removeEntity took the player out of its world (EntityPlayerMP.changeDimension's End exit): it is in
     * no entity list and nobody tracks it, but it keeps its world, its chunk map entry and its place in the player
     * list until recreatePlayerEntity (sv_player_in_world) */
    int removed_from_world;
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
    int *entity_remove_queue;  /* EntityPlayerMP.entityRemoveQueue: one SPacketDestroyEntities per tick */
    int remove_queue_count, remove_queue_cap;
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
    /* the player's own effects as its client last heard of them (sv_sync_effects): potion, amplifier, duration,
     * ambient, particles */
    struct { int potion, amplifier, duration, ambient, particles; } sent_effects[32];
    int sent_effect_count;
    /* the BossInfoServer bars this player's client has (sv_sync_boss_bars): the boss's entity id, and the name and
     * percent last sent */
    struct { int eid; uint8_t uuid[16]; char name[128]; float percent; } sent_bosses[8];
    int sent_boss_count;
    /* digging (PlayerInteractionManager) */
    int digging, dig_x, dig_y, dig_z, dig_start_tick, dig_last_progress;
    int dig_delayed, dig_delayed_x, dig_delayed_y, dig_delayed_z, dig_delayed_start;
    int dig_ticks;
    /* [gui] DemoPlayerInteractionManager: displayedIntro, demoTimeExpired, demoEndedReminder, gameModeTicks */
    int demo_intro_shown, demo_expired, demo_reminder, demo_ticks;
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

/* 3 vanilla dimensions plus one slot per mod dimension, as many as the mods register: Forge's DimensionManager has
 * no cap (Advent of Ascension alone has 22, and a pack of dynamic dimensions - RFTools', Mystcraft's - has as many as
 * its players make). The first SV_WORLDS_INITIAL slots are static storage; sv_worlds_reserve grows past them, and the
 * arrays it outgrows are kept (never freed), so a reader on another thread still holds valid memory. */
#define SV_WORLDS_INITIAL 67
#define SV_MAX_WORLDS (g_sv_world_cap)
extern int g_sv_world_cap;
void sv_worlds_reserve(int n);   /* at least n slots in g_server.worlds / world_owned (server_net.c) */
void sv_worlds_bind(void);       /* after g_server was cleared (memset): its slots point at the storage again */

typedef struct Server {
    int running;
    int dedicated;             /* DedicatedServer (else IntegratedServer shared to LAN) */
    int demo;                  /* [gui] MinecraftServer.isDemo: IntegratedServer.setDemo(Minecraft.isDemo) */
    /* the split single player (server_start_split): the server owns its worlds and the host plays through a
     * NetPipe like any other client, so there is no host player and no socket until the world is opened to LAN.
     * This is vanilla's ordinary IntegratedServer; the shared-world integrated server above is the deviation. */
    int paused;                /* IntegratedServer.isGamePaused: a screen is open and the world is not public */
    /* the server thread (server_thread_start). While it runs, everything below worlds[] belongs to it and the
     * client touches none of it; these four words are the whole hand-off besides the pipe, each written by one
     * side and read by the other at a tick boundary. */
    struct NetThread *thread;
    volatile int thread_stop;
    volatile int pause_request;
    int client_difficulty, client_difficulty_locked, client_difficulty_known;   /* server_set_client_difficulty */
    volatile int publish_request;   /* 0 none, 1 "any free port", else the port shareToLAN asked for */
    volatile int perm_refresh;      /* the world's allowCommands changed: re-send everybody's permission level */
    /* MinecraftServer.tick's autosave, for a split world: the client's Game fields are the client's, and the
     * server thread has no business writing them */
    int saving, autosave_timer;
    int stopping;
    const char *current_task;  /* MinecraftServer.currentTask / percentDone (outputPercentRemaining) */
    int percent_done;
    Game *g;                   /* the client (integrated) or the headless stand-in (dedicated) */
    char data_dir[1024];       /* MinecraftServer.getDataDirectory: where server.properties / ops.json live */
    char props_path[1200];     /* PropertyManager.getPropertiesFile */
    char world_dir[1100];      /* the save directory of the overworld */
    NetSocket listener;
    int port;
    char motd[256];
    int max_players;
    int view_distance;         /* PlayerList.viewDistance (3..32 when applied) */
    int compression_threshold;
    int online_mode;
    int allow_flight, pvp, spawn_animals, spawn_npcs, allow_nether, command_blocks, hardcore;
    int spawn_monsters;        /* DedicatedServer.allowSpawnMonsters ("spawn-monsters") */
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
    /* Worlds by dimension index: 0 overworld, 1 nether, 2 end, and one slot per mod dimension above that
     * (sv_dim_index). world_owned: opened (and freed) by the server. Before the mod slots existed,
     * sv_dim_index sent every dimension that was not -1 or 1 to slot 0, so travelling to a mod dimension
     * installed it over the overworld. */
    World **worlds;            /* SV_MAX_WORLDS of them (sv_worlds_reserve) */
    int *world_owned;
    /* connections and players */
    ServerConn **conns;        /* NetworkSystem.networkManagers: grows as needed, no fixed cap (server_net.c conn_add) */
    int conn_count, conn_cap;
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
    /* what WorldServerMulti's border listener would have copied into the Nether's and the End's borders since the
     * server started (server_send.c sv_world_border_changed); those worlds start from it when they are opened */
    WorldBorder border_derived;
} Server;

extern Server g_server;

/* ------------------------------------------------------------------ lifecycle (server_net.c) */
int  server_is_running(void);
/* opens the listening socket (ip "" = every interface; port 0 = any free port). 0 ok, -1 failed (message in err) */
int  server_listen(const char *ip, int port, char *err, size_t errlen);
void server_network_tick(void);                 /* accept, read, handle packets of every connection, flush */
/* NetworkSystem.addLocalEndpoint: attach a connection that uses no socket (net.h: NetPipe). The server end joins
 * the connection list; *client comes back as the other end, ready for the same handshake / login / play sequence
 * a socket client performs. This is the transport single player is meant to run over once the world is split
 * (see "the loopback path" below). 0 ok, -1 with the reason in err. */
int  server_accept_local(NetConn *client, char *err, size_t errlen);
void server_flush_all(void);
void server_close_listener(void);
/* Single player: the integrated server opens and owns the world (level_name / ws are used only when it has to be
 * created), nothing is shared with the client by reference, and no socket is bound - the host joins over a
 * NetPipe (net_client_start_local) exactly as a remote player would. Opening the world to LAN afterwards only
 * binds the listener. 0 ok, -1 with the reason in err. */
int  server_start_split(Game *g, const char *world_dir, const char *level_name, const struct WorldSettings *ws,
                        char *err, size_t errlen);
int  server_is_split(void);                       /* an integrated server runs (i.e. not the dedicated one) */
/* the integrated server owner's DifficultyInstance.getAdditionalDifficulty at its EntityPlayerMP, written once a
 * server tick (GuiOverlayDebug's Local Difficulty in single player); _set is 0 while the owner is not in the list */
extern volatile float g_sv_owner_difficulty;
extern volatile int g_sv_owner_difficulty_set;
/* MinecraftServer.setUserMessage while server_start_split runs on the client's thread: the language key of what
 * it is doing (menu.loadingLevel, then menu.generatingTerrain), for the client's loading screen. NULL: nobody asks. */
extern void (*g_server_user_message_hook)(const char *key);
/* IntegratedServer.shareToLAN's first half: bind the listening socket of an already-running integrated server.
 * port 0 picks a free ephemeral one (HttpUtil.getSuitableLanPort). */
int  server_publish_split(int port, char *err, size_t errlen);
void server_set_paused(int paused);               /* IntegratedServer.tick: only the network runs while paused */
void server_set_demo(int on);                     /* [gui] the next server is a demo one (--demo) */
void server_set_bonus_chest(int on);              /* the dedicated server's --bonusChest */
void server_set_owner(const char *name);          /* the dedicated server's --singleplayer <name> */
void server_set_universe(const char *dir);        /* the dedicated server's --universe <dir> */
/* IntegratedServer.tick's difficulty sync: the client's WorldClient difficulty and lock, recorded every client tick
 * and applied by the server's tick (setDifficultyForAllWorlds / the lock) */
void server_set_client_difficulty(int difficulty, int locked);
int  server_client_difficulty_known(void);   /* told since it started */
/* MinecraftServer.setDifficultyForAllWorlds: every world, hardcore ones held at hard, and SPacketServerDifficulty to all */
void server_set_difficulty_for_all_worlds(int difficulty);
/* The server's own thread, which is the default (--no-server-thread / SC_SERVER_THREAD=0 turns it off). Started
 * once the host's loopback connection has been accepted, stopped (and joined) before anything the thread owns is
 * taken apart. Without it the tick runs from game.c's run_tick, between server_tick_pre and server_tick_post. */
void server_thread_start(void);
void server_thread_stop(void);
int  server_has_thread(void);
/* WorldInfo.setAllowCommands on the server's overworld (the --script "cheats" developer op) */
void server_set_allow_commands(int on);
void server_exec_as_owner(const char *line);      /* --exec / script "cmd": run as the owner at level 4, server thread */
void sv_run_owner_commands(void);                 /* (the server thread, between ticks) */
/* IntegratedServer.shareToLAN (server_lan.c): server_publish_split plus the ThreadLanServerPing announcement, so
 * the world shows up in other players' server lists. port 0 = a free ephemeral one (HttpUtil.getSuitableLanPort). */
int  server_share_to_lan(Game *g, int port, int game_type, int allow_cheats, char *err, size_t errlen);
/* DedicatedServer (server_main.c): reads server.properties in `dir` (writing the defaults on the first run),
 * checks eula.txt, loads the operator / whitelist / ban lists, opens or creates the world named by level-name and
 * starts listening. `level` and `port` are the command line's overrides of level-name and server-port: NULL and
 * -1 mean "whatever the file says". 0 ok, -1 with the reason in err. */
int  server_start_dedicated(Game *g, const char *dir, const char *level, int port, char *err, size_t errlen);
void server_request_stop(void);                  /* /stop: the tick loop leaves after this tick */
void server_dedicated_tick(Game *g);             /* one MinecraftServer.tick on the dedicated server */
void server_stop(void);                          /* MinecraftServer.stopServer: kicks everybody, saves, closes */

/* called by game.c around the integrated server's part of run_tick (no-ops while no server runs) */
void server_tick_pre(Game *g);
void server_tick_post(Game *g);
int  server_lan_public(void);                    /* IntegratedServer.getPublic: the game does not pause */
/* all non-spectator players sleep long enough (WorldServer.areAllPlayersAsleep); single player: the local player */
int  server_all_players_asleep(World *w);
void server_wake_all_players(World *w);          /* WorldServer.wakeAllPlayers */

/* ------------------------------------------------------------------ connections (server_net.c) */
void sv_disconnect(ServerConn *c, const char *json_reason);   /* SPacketDisconnect (login or play) + close */
void sv_disconnect_tr(ServerConn *c, const char *key);        /* TextComponentTranslation(key) */
int  sv_send(ServerConn *c, int id, const Buf *payload);       /* 0 ok */
void sv_log(const char *fmt, ...);                             /* "[HH:MM:SS] [Server thread/INFO]: ..." */
extern void (*g_sv_log_hook)(const char *line);                /* every log line's message as well (tests) */
void sv_log_thread(const char *thread, const char *level, const char *fmt, ...);   /* "[HH:MM:SS] [<thread>/<level>]: ..." */
/* server_rcon.c: DedicatedServer's RCON (enable-rcon) and GS4 query (enable-query) listeners, polled from the
 * dedicated server's loop, and the ServerHangWatchdog thread (max-tick-time) */
void sv_remote_start(const char *props_path);
void sv_remote_poll(void);
void sv_remote_stop(void);
void sv_watchdog_mark(int64_t now_ms);                         /* MinecraftServer.currentTime, once per loop */
int  sv_watchdog_tripped(void);                                /* the watchdog called the server crashed: exit 1 */
/* server.properties keys outside the fixed table (rcon.port, rcon.password, query.port, ...) */
const char *sv_props_extra_get(const char *key);
void sv_props_extra_set(const char *key, const char *value);
void sv_props_save(const ServerProps *p, const char *path);
int  sv_props_flag(const char *key, int def);                  /* getBooleanProperty for such a key */
void sv_warn(const char *fmt, ...);
/* UUID.nameUUIDFromBytes("OfflinePlayer:" + name) */
void sv_offline_uuid(const char *name, uint8_t out[16]);
void sv_md5(const uint8_t *p, size_t n, uint8_t out[16]);
/* the status response JSON (ServerStatusResponse.Serializer); malloc'd */
char *sv_status_json(void);
void sv_refresh_status(void);                    /* refreshStatusNextTick */
/* LegacyPingHandler (server_net.c): which pre-1.7 ping the bytes of a connection's first read are (0 "<1.3", 1
 * "1.4-1.5", 2 "1.6"; -1 none: they go on to the decoder), and the kick packet that answers it */
int  sv_legacy_ping_kind(const uint8_t *p, size_t n);
void sv_legacy_ping_reply(int kind, const char *motd, int online, int max, Buf *out);
/* NettyPacketDecoder (server_net.c): Packet.readPacketData of serverbound packet id in connection state (SVC_*)
 * over body; 1 when the decoder refuses it, with disconnect.genericReason's text ("Internal Exception: ...") in out */
int  sv_decode_packet(int state, int compression, int id, const PRead *body, char *out, size_t n);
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

/* A Forge mod's Container as a server window (server_window.c, GUI_FORGE; the Java half is slopcraft.forge.Guis).
 * The Forge layer installs the hooks; stacks cross as NBT (an "Items" list with "Slot" ordinals). */
struct Container;
typedef struct SvForgeWindowHooks {
    uint8_t *(*read)(int handle, int tick, size_t *len);        /* malloc'd; tick runs detectAndSendChanges first */
    void (*write)(int handle, const uint8_t *nbt, size_t len);
    int  (*valid)(int handle, int ordinal, const ItemStack *st); /* Slot.isItemValid */
    int  (*limit)(int handle, int ordinal);                      /* Slot.getSlotStackLimit */
    int  (*can_interact)(int handle);                            /* Container.canInteractWith */
    void (*closed)(int handle);                                  /* Container.onContainerClosed */
    /* the click (CPacketClickWindow), when the mod's Container overrides slotClick: its own slotClick runs it, with
     * the player's cursor stack (*cursor, updated); 1 and *got set when it did, 0 to use the engine's port */
    int  (*click)(int handle, int slot, int button, int mode, ItemStack *cursor, ItemStack *got);
    int  (*can_take)(int handle, int ordinal);                   /* Slot.canTakeStack(player) */
    /* [luagui] the Lua API's containers (mod_lua_gui.c) are the same windows with hooks of their own - each window
     * keeps the set it was opened with (sv_window_open_forge_hooks) - and these are theirs, NULL in the Forge layer's
     * set: load / store move the own slots straight between the mirror and the mod's inventories in place of read /
     * write (load's tick as read's); transfer is the Container's transferStackInSlot over the window's real slots (1
     * and *ret, a copy, when it ran; 0 for the default rule); taken is Slot.onTake; button is Container.enchantItem
     * (CPacketEnchantItem: 1 when the container took it) */
    void (*load)(int handle, ItemStack *mirror, int n, int tick);
    void (*store)(int handle, ItemStack *mirror, int n);
    int  (*transfer)(int handle, struct Container *c, int index, ItemStack *ret);
    void (*taken)(int handle, int ordinal, const ItemStack *taken);
    int  (*button)(int handle, int id);
} SvForgeWindowHooks;
extern SvForgeWindowHooks g_sv_forge_window_hooks;
/* layout[i] >= 0: the mod's own slot of that ordinal; < 0: the player's inventory slot -1 - layout[i]. The window
 * id, or -1. */
int sv_window_attach_forge(ServerPlayer *sp, int handle, int window_id, const int *layout, int n);
int sv_window_next_id(ServerPlayer *sp);
/* [luaent] a Lua mod's container (server_window.c sv_window_open_mod): the mod layer's inventory and what a window
 * asks of it - Slot.isItemValid, getSlotStackLimit, markDirty after a click, isUsableByPlayer, closeInventory */
typedef struct SvModContainer {
    void *inv;
    int  (*valid)(void *inv, int slot, const ItemStack *st);
    int  (*limit)(void *inv, int slot);
    void (*changed)(void *inv, Entity *player);
    int  (*alive)(void *inv);
    void (*closed)(void *inv, Entity *player);
} SvModContainer;
int sv_window_open_mod(ServerPlayer *sp, ItemStack *items, int n, const char *type_id, const char *title_json,
                       const int *pos, const SvModContainer *mc);
void sv_window_property(ServerPlayer *sp, int window_id, int prop, int value);
int sv_window_open_forge(ServerPlayer *sp, int handle, const char *mod, int gui_id, int x, int y, int z,
                         const int *layout, int n);
/* [luagui] the same with the window's own hooks (the Forge layer's calls above use g_sv_forge_window_hooks) */
int sv_window_open_forge_hooks(ServerPlayer *sp, const SvForgeWindowHooks *hooks, int handle, const char *mod, int gui_id,
                               int x, int y, int z, const int *layout, int n);
void sv_send_payload(ServerPlayer *sp, const char *channel, const uint8_t *data, size_t len);   /* server_send.c */
void sv_accept_player(ServerConn *c);                          /* NetHandlerLoginServer.tryAcceptPlayer */
void sv_login_tick(ServerConn *c);                             /* NetHandlerLoginServer.update */
/* [fgmisc] FML's handshake on the server (net_fml.c): a client refused at the handshake packet (1), the handshake
 * started instead of the join (1: initializeConnectionToPlayer waits for it), a packet of it, its timeout, its end */
int  fml_server_refuses(ServerConn *c, int marker);
int  fml_server_begin(ServerConn *c, ServerPlayer *sp);
void fml_server_packet(ServerConn *c, int id, PRead *r);
void fml_server_tick(ServerConn *c);
void fml_conn_free(ServerConn *c);
void sv_initialize_connection(ServerConn *c, ServerPlayer *sp);   /* server_players.c: initializeConnectionToPlayer */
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

/* server_net.c */
int server_pvp_allowed(const Entity *victim);   /* EntityPlayerMP.canAttackPlayer's pvp check */

/* server_players.c */
int server_player_can_send_commands(Entity *e);
int server_send_player_json(Entity *player, const char *json);
void server_player_died(Entity *e);   /* SPacketCombatEvent + the death message in chat */
void server_player_item_use_finished(Entity *e);   /* EntityPlayerMP.onItemUseFinish's status 9 */
void server_player_slept(Entity *e, int x, int y, int z);
void server_player_game_state(Entity *e, int reason, float value);
void server_sync_player_position(Entity *e);   /* EntityPlayerMP.setPositionAndUpdate */
int server_queue_dimension_change(Entity *e, int dim);   /* 1 when the server took it */
int server_player_changing_dimension(const Entity *e);   /* isInvulnerableDimensionChange */
int server_player_respawn_invulnerable(const Entity *e, int dmg_type);   /* respawnInvulnerabilityTicks refuses it */
int server_send_own_velocity(Entity *e);   /* SPacketEntityVelocity to a served player itself (server_track.c) */
int sv_entity_change_dimension(Entity *e, int dim);   /* any other entity of a server world */
int sv_entity_change_dimension_to(Entity *e, int dim, Entity **out);   /* the same, with the copy it spawned */

/* server_progress.c */
void server_recipe_book_remove(Entity *player, const char *const *names, int n);

/* portal.h's hooks in the server (server_play.c's movement check, server_main.c's tick; portal.c sets them with the
 * first portal set of the process, NULL before): a move packet across a portal, checked on the near side and then
 * carried through (the portal's id, 0 none); and the players' copies of their worlds' portal sets kept current */
extern int  (*g_portal_player_packet_hook)(ServerPlayer *sp, double *x, double *y, double *z, float *yaw, float *pitch);
extern void (*g_portal_player_moved_hook)(ServerPlayer *sp, int portal);
extern void (*g_portal_server_tick_hook)(void);

#endif
