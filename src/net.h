/* net.h - multiplayer client for vanilla 1.12.2 servers (protocol 340).
 *
 *   net_socket.c    sockets (Winsock / BSD), async connect with timeout, tiny thread / mutex helpers
 *   net_protocol.c  VarInt / VarLong, PacketBuffer-style readers & writers, framing + zlib compression,
 *                   AES/CFB8 stream encryption hookup, text component JSON -> section-sign formatted string,
 *                   network chunk section (BlockStateContainer) decoding
 *   net_crypto.c    SHA-1, Minecraft signed hex digest, AES-128 / CFB8, RSA (PKCS#1 v1.5) public key encryption
 *   net_client.c    connection state machine (handshake -> login -> play), clientbound play packet handlers
 *                   (NetHandlerPlayClient), server list ping (status protocol), the server resource pack
 *                   (handleResourcePack: level:// packs, the PROMPT screen, CPacketResourcePackStatus)
 *   net_play.c      serverbound packets (PlayerControllerMP / EntityPlayerSP.onUpdateWalkingPlayer)
 *   gui_multiplayer.c  GuiMultiplayer / server list (servers.dat) / add-edit server / direct connect /
 *                   GuiConnecting / GuiDisconnected, and the game-side hooks (renderer, screens)
 *
 * Online-mode (Mojang session) authentication is NOT supported: the encryption handshake is performed, but
 * the HTTPS "join" request to sessionserver.mojang.com is not, so online-mode servers reject the login. */
#ifndef SC_NET_H
#define SC_NET_H

#include <stddef.h>
#include <stdint.h>
#include "util.h"
#include "game.h"

#define NET_PROTOCOL_VERSION 340
#define NET_VERSION_NAME "1.12.2"
#define NET_DEFAULT_PORT 25565

/* ================================================================== game integration (called by game.c) */
int  net_connect(Game *g, const char *host, int port);     /* shows GuiConnecting, starts async connection */
/* Minecraft.launchIntegratedServer's client half for the split single player: installs the same NetHooks a
 * multiplayer session uses and logs in to the integrated server over the loopback (net_client_start_local). */
int  net_connect_local(Game *g);
/* Minecraft.setCurrentServerData / getCurrentServerData, as far as handleResourcePackSend needs it: the joined
 * server's ServerData.ServerResourceMode (ServerData.acceptTextures in servers.dat). gui_multiplayer.c sets it
 * before net_connect; direct connect and LAN worlds leave it at PROMPT, as vanilla's fresh ServerData does. */
#define NET_RESOURCE_PROMPT   (-1)
#define NET_RESOURCE_DISABLED 0
#define NET_RESOURCE_ENABLED  1
void net_set_server_resource_mode(int mode);
/* the answer to the ->resource_pack_prompt GuiYesNo: accepts (and applies) or declines the pack the server sent,
 * and moves the server out of PROMPT the way GuiYesNoCallback.confirmClicked does. */
void net_resource_pack_confirm(int accept);
/* GuiScreenWorking's title, stage and percentage for the pack being downloaded; 0 once it is done (or none is) */
int  net_resource_pack_working(char *title, size_t tn, char *stage, size_t sn, int *progress);
void net_tick(Game *g);                                      /* start of run_tick: incoming packets + movement */
void net_poll(Game *g);      /* every frame (Minecraft.runGameLoop's scheduled tasks): connector + all arrived packets */
void net_disconnect(Game *g, const char *reason);            /* reason NULL: user quit (no GuiDisconnected) */
int  net_active(void);                                       /* connecting or connected */
/* NetworkManager.provideLocalClient: join the integrated server already running in this process over a NetPipe.
 * The caller has started it (server_start_split) and set up g_net_hooks. 1 ok, 0 with the reason logged. */
int  net_client_start_local(Game *g, const char *username);
int  net_is_local(void);                                     /* this session is that loopback one */
/* NetworkSystem.addLocalEndpoint, installed by the integrated server while it runs (server.h's server_accept_local).
 * A pointer rather than a direct call so the client half links without the server, as tests/test_net.c does. */
struct NetConn;
extern int (*net_local_endpoint)(struct NetConn *client, char *err, size_t errlen);
int  net_in_play(void);                                      /* world received (JoinGame done) */
int  net_player_ready(void);   /* terrain loaded and the chunk under the player exists: tick the player */

/* serverbound hooks, called from the player action code paths when net_active() */
void net_send_dig(int status, int x, int y, int z, int face);
void net_send_use_item_on_block(int x, int y, int z, int face, int hand, float hx, float hy, float hz);
void net_send_use_item(int hand);
void net_send_held_item(int slot);
void net_sync_held_item(void);                               /* PlayerControllerMP.syncCurrentPlayItem */
void net_send_swing(int hand);
void net_send_chat(const char *msg);
void net_send_entity_action(int action);
void net_send_entity_action_aux(int action, int aux);   /* auxData: the horse jump boost 0..100 for START_RIDING_JUMP */
void net_send_click_window(int window_id, int slot, int button, int mode, int action_number, const ItemStack *clicked);
void net_send_close_window(int window_id);
void net_send_creative_slot(int slot, const ItemStack *stack);
void net_send_respawn(void);
void net_send_update_sign(int x, int y, int z, const char *const lines[4]);
void net_send_use_entity(int entity_id, int action, int hand, float hx, float hy, float hz); /* 0 interact 1 attack 2 interact_at */
void net_send_player_abilities(int flying);
void net_send_confirm_transaction(int window_id, int action_number, int accepted);
void net_send_client_settings(void);
short net_next_action_number(void);                          /* Container.getNextTransactionID for window clicks */
void net_send_enchant_item(int window_id, int button);       /* CPacketEnchantItem (enchantment table button) */
void net_send_tab_complete(const char *text, int assume_command, int has_pos, int x, int y, int z);
void net_send_steer_boat(int left, int right);
void net_send_vehicle_move(double x, double y, double z, float yaw, float pitch);
void net_send_input(float strafe, float forward, int jump, int sneak);   /* CPacketInput (riding) */
void net_send_spectate(const uint8_t uuid[16]);
void net_send_client_status(int action);                     /* 0 respawn, 1 request stats, 2 open inventory achievement */
void net_send_seen_advancements(const char *opened_tab);      /* CPacketSeenAdvancements; NULL = CLOSED_SCREEN */
void net_send_recipe_shown(int recipe_id);                   /* CPacketRecipeInfo SHOWN */
void net_send_recipe_settings(int gui_open, int filtering_craftable);   /* CPacketRecipeInfo SETTINGS */
void net_send_place_recipe(int window_id, int recipe_id, int make_all); /* CPacketPlaceRecipe */

/* ---- custom payloads (CPacketCustomPayload); channel names are the vanilla "MC|..." ones ---- */
void net_send_custom_payload(const char *channel, const uint8_t *data, size_t len);
void net_send_book_edit(const ItemStack *book);              /* MC|BEdit  (GuiScreenBook.sendBookToServer) */
void net_send_book_sign(const ItemStack *book);              /* MC|BSign */
void net_send_trade_select(int recipe_index);                /* MC|TrSel  (GuiMerchant.setCurrentRecipeIndex) */
void net_send_beacon(int primary_effect, int secondary_effect);  /* MC|Beacon (GuiBeacon done button) */
void net_send_item_name(const char *name);                   /* MC|ItemName (GuiRepair name field) */
void net_send_pick_item(int slot);                           /* MC|PickItem (container slot pick block) */
/* MC|AdvCmd: command block minecart editing (the command block's MC|AutoCmd is gui_command.c's) */
void net_send_command_minecart(int entity_id, const char *command, int track_output);

/* CPacketPlayerDigging.Action */
enum { DIG_START = 0, DIG_ABORT = 1, DIG_STOP = 2, DIG_DROP_ALL = 3, DIG_DROP_ITEM = 4, DIG_RELEASE_USE_ITEM = 5, DIG_SWAP_HANDS = 6 };
/* CPacketEntityAction.Action */
enum { EA_START_SNEAKING, EA_STOP_SNEAKING, EA_STOP_SLEEPING, EA_START_SPRINTING, EA_STOP_SPRINTING,
       EA_START_RIDING_JUMP, EA_STOP_RIDING_JUMP, EA_OPEN_INVENTORY, EA_START_FALL_FLYING };
/* ClickType */
enum { CLICK_PICKUP, CLICK_QUICK_MOVE, CLICK_SWAP, CLICK_CLONE, CLICK_THROW, CLICK_QUICK_CRAFT, CLICK_PICKUP_ALL };

Screen *screen_multiplayer(Screen *parent);
/* SPacketOpenWindow's work (net_client.c): the window shown as vanilla's screen of its type */
void net_client_open_window(Game *g, int window, const char *type, const char *title, int slots, int entity);
/* Set by net_gui.c: builds the GuiContainer for an SPacketOpenWindow (NULL = unsupported, the window is closed). */
extern Screen *(*net_container_screen_factory)(Game *g, int window_id, const char *type, const char *title, int slots);

/* ================================================================== packet ids (EnumConnectionState registration order) */
/* login */
enum { LOGIN_S_DISCONNECT = 0x00, LOGIN_S_ENCRYPTION_REQUEST = 0x01, LOGIN_S_SUCCESS = 0x02, LOGIN_S_COMPRESSION = 0x03 };
enum { LOGIN_C_START = 0x00, LOGIN_C_ENCRYPTION_RESPONSE = 0x01 };
/* status */
enum { STATUS_C_QUERY = 0x00, STATUS_C_PING = 0x01, STATUS_S_INFO = 0x00, STATUS_S_PONG = 0x01 };
/* play, clientbound */
enum {
    SP_SPAWN_OBJECT = 0x00, SP_SPAWN_XP_ORB, SP_SPAWN_GLOBAL_ENTITY, SP_SPAWN_MOB, SP_SPAWN_PAINTING, SP_SPAWN_PLAYER,
    SP_ANIMATION, SP_STATISTICS, SP_BLOCK_BREAK_ANIM, SP_UPDATE_TILE_ENTITY, SP_BLOCK_ACTION, SP_BLOCK_CHANGE,
    SP_BOSS_BAR, SP_SERVER_DIFFICULTY, SP_TAB_COMPLETE, SP_CHAT, SP_MULTI_BLOCK_CHANGE, SP_CONFIRM_TRANSACTION,
    SP_CLOSE_WINDOW, SP_OPEN_WINDOW, SP_WINDOW_ITEMS, SP_WINDOW_PROPERTY, SP_SET_SLOT, SP_COOLDOWN, SP_CUSTOM_PAYLOAD,
    SP_CUSTOM_SOUND, SP_DISCONNECT, SP_ENTITY_STATUS, SP_EXPLOSION, SP_UNLOAD_CHUNK, SP_CHANGE_GAME_STATE, SP_KEEP_ALIVE,
    SP_CHUNK_DATA, SP_EFFECT, SP_PARTICLES, SP_JOIN_GAME, SP_MAP, SP_ENTITY, SP_ENTITY_REL_MOVE, SP_ENTITY_LOOK_MOVE,
    SP_ENTITY_LOOK, SP_MOVE_VEHICLE, SP_SIGN_EDITOR_OPEN, SP_PLACE_GHOST_RECIPE, SP_PLAYER_ABILITIES, SP_COMBAT_EVENT,
    SP_PLAYER_LIST_ITEM, SP_PLAYER_POS_LOOK, SP_USE_BED, SP_RECIPE_BOOK, SP_DESTROY_ENTITIES, SP_REMOVE_ENTITY_EFFECT,
    SP_RESOURCE_PACK, SP_RESPAWN, SP_ENTITY_HEAD_LOOK, SP_SELECT_ADVANCEMENT_TAB, SP_WORLD_BORDER, SP_CAMERA,
    SP_HELD_ITEM_CHANGE, SP_DISPLAY_OBJECTIVE, SP_ENTITY_METADATA, SP_ENTITY_ATTACH, SP_ENTITY_VELOCITY,
    SP_ENTITY_EQUIPMENT, SP_SET_EXPERIENCE, SP_UPDATE_HEALTH, SP_SCOREBOARD_OBJECTIVE, SP_SET_PASSENGERS, SP_TEAMS,
    SP_UPDATE_SCORE, SP_SPAWN_POSITION, SP_TIME_UPDATE, SP_TITLE, SP_SOUND_EFFECT, SP_PLAYER_LIST_HEADER_FOOTER,
    SP_COLLECT_ITEM, SP_ENTITY_TELEPORT, SP_ADVANCEMENT_INFO, SP_ENTITY_PROPERTIES, SP_ENTITY_EFFECT,
    SP_COUNT
};
/* play, serverbound */
enum {
    CP_CONFIRM_TELEPORT = 0x00, CP_TAB_COMPLETE, CP_CHAT, CP_CLIENT_STATUS, CP_CLIENT_SETTINGS, CP_CONFIRM_TRANSACTION,
    CP_ENCHANT_ITEM, CP_CLICK_WINDOW, CP_CLOSE_WINDOW, CP_CUSTOM_PAYLOAD, CP_USE_ENTITY, CP_KEEP_ALIVE, CP_PLAYER,
    CP_PLAYER_POSITION, CP_PLAYER_POSITION_ROTATION, CP_PLAYER_ROTATION, CP_VEHICLE_MOVE, CP_STEER_BOAT,
    CP_PLACE_RECIPE, CP_PLAYER_ABILITIES, CP_PLAYER_DIGGING, CP_ENTITY_ACTION, CP_INPUT, CP_RECIPE_INFO,
    CP_RESOURCE_PACK_STATUS, CP_SEEN_ADVANCEMENTS, CP_HELD_ITEM_CHANGE, CP_CREATIVE_INVENTORY_ACTION, CP_UPDATE_SIGN,
    CP_ANIMATION, CP_SPECTATE, CP_TRY_USE_ITEM_ON_BLOCK, CP_TRY_USE_ITEM,
    CP_COUNT
};

/* ================================================================== sockets & threads (net_socket.c) */
typedef intptr_t NetSocket;
#define NET_INVALID_SOCKET ((NetSocket)-1)

int       net_sock_init(void);
NetSocket net_sock_connect(const char *host, int port, int timeout_ms, char *err, size_t errlen); /* blocking */
int       net_sock_send(NetSocket s, const uint8_t *p, size_t n);   /* bytes sent (0 = would block), -1 error */
int       net_sock_recv(NetSocket s, uint8_t *p, size_t n);         /* bytes read (0 = would block), -1 closed/error */
void      net_sock_close(NetSocket s);
void      net_sock_set_blocking(NetSocket s, int blocking);
void      net_sock_set_recv_timeout(NetSocket s, int timeout_ms);    /* SO_RCVTIMEO: a blocking read gives up after it */
NetSocket net_sock_listen(int *port);                                /* 127.0.0.1, port 0 = pick a free one */
/* NULL / "" = every interface, dual-stack where the system allows (server-ip=), else an address or a name */
NetSocket net_sock_listen_on(const char *ip, int *port);
int       net_sock_peer_ip(NetSocket s, char *out, size_t n);         /* InetAddress.getHostAddress of the peer */
int       net_sock_peer_port(NetSocket s);                            /* the peer's port, 0 when unknown */
int       net_sock_local_port(NetSocket s);                           /* this end's own port, 0 when unknown */
int       net_sock_pending(NetSocket s);                              /* bytes received and not yet read, -1 error */
/* InetSocketAddress.toString of the peer: "/127.0.0.1:54321", "/0:0:0:0:0:0:0:1:54321" (an IPv4-mapped peer prints as
 * its IPv4 address, as Java makes it an Inet4Address) */
int       net_sock_peer_string(NetSocket s, char *out, size_t n);
NetSocket net_sock_accept(NetSocket listener, int timeout_ms);
int       net_sock_wait_readable(NetSocket s, int timeout_ms);        /* 1 readable, 0 timeout, -1 error */
int       net_sock_wait_readwrite(NetSocket s, int timeout_ms);       /* 1 readable or writable, 0 timeout, -1 error */

/* Heap handles over sc_thread.h's primitives (src/net_socket.c), for callers that keep a pointer. A thread started
 * here gets a 16 MiB stack: the integrated server runs the game, and the Forge layer's Java, on one. */
typedef struct NetThread NetThread;
NetThread *net_thread_start(void (*fn)(void *), void *arg);
int        net_thread_is_current(NetThread *t);                       /* the caller is that thread */
void       net_thread_join(NetThread *t);
void       net_thread_detach(NetThread *t);                           /* frees the handle; the thread runs to completion */
typedef struct NetMutex NetMutex;
NetMutex  *net_mutex_new(void);
void       net_mutex_lock(NetMutex *m);
void       net_mutex_unlock(NetMutex *m);
void       net_mutex_free(NetMutex *m);
int        net_mutex_trylock(NetMutex *m);                            /* 1 when it was taken */
double     net_thread_cpu_seconds(void);                              /* CPU time of the calling thread */
void       net_sleep_ms(int ms);
double     net_time(void);                                            /* seconds, monotonic */

/* Resolve + connect on a background thread (GuiConnecting's connector thread). */
typedef struct NetConnector NetConnector;
NetConnector *net_connector_start(const char *host, int port, int timeout_ms);
/* 0 pending, 1 ok, -1 failed; frees on != 0. host / port (optional) get the address actually used: the SRV target
 * and port when port 25565 had a _minecraft._tcp record. */
int  net_connector_poll(NetConnector *c, NetSocket *out, char *err, size_t errlen, char *host, size_t host_len, int *port);
void net_connector_cancel(NetConnector *c);                                          /* frees (socket closed if it connects) */

/* ================================================================== HTTP (net_http.c) - HttpUtil.downloadResourcePack's GET */
/* the TLS client src/tls/net_tls.c registers for https:// (NULL in a build without it) */
typedef struct NetTlsOps {
    void *(*open)(NetSocket s, const char *host, char *err, size_t errlen);   /* handshake + certificate check */
    int (*read)(void *t, uint8_t *p, size_t n);                              /* >0 bytes, 0 end, -1 error */
    int (*write)(void *t, const uint8_t *p, size_t n);                       /* >0 bytes, -1 error */
    void (*close)(void *t);                                                  /* also frees */
} NetTlsOps;
extern const NetTlsOps *g_http_tls;
/* the game's root: the TLS client looks for a Java 8's cacerts under <root>/tools when $JAVA_HOME has none */
extern char g_http_java_root[1024];
/* how long a download may wait for its next bytes before it fails ("Read timed out"); 0, HttpURLConnection's default
 * and the game's, waits for ever. --fetch-assets (fetch.c) sets it, so that a stalled connection is retried. */
extern int g_http_read_timeout_ms;
enum { NET_HTTP_LENGTH, NET_HTTP_BYTES };   /* progress: the Content-Length (-1: none), then the bytes so far */
typedef void (*NetHttpProgress)(void *ctx, int what, int64_t value);
/* GET url into path. headers: nheaders key/value pairs. Returns 1 on success (including "the file already there has
 * the advertised length"), 0 with the Java exception text in err. Blocking: run it on a thread of its own. */
int net_http_download(const char *url, const char *const *headers, int nheaders, const char *path, int64_t max_size,
                      NetHttpProgress progress, void *ctx, volatile int *cancel, char *err, size_t errlen);

/* ================================================================== crypto (net_crypto.c) */
typedef struct { uint32_t h[5]; uint64_t total; uint8_t buf[64]; size_t n; } Sha1;
void sha1_init(Sha1 *s);
void sha1_update(Sha1 *s, const uint8_t *p, size_t n);
void sha1_final(Sha1 *s, uint8_t out[20]);
void sha1(const uint8_t *p, size_t n, uint8_t out[20]);
/* new BigInteger(digest).toString(16): two's complement signed hex without leading zeros ("-7c9d...") */
void mc_hex_digest(const uint8_t digest[20], char out[42]);
/* NetHandlerLoginClient: sha1(serverId (ISO-8859-1) + secret + encoded public key) as signed hex */
void mc_server_hash(const char *server_id, const uint8_t *secret, size_t secret_len, const uint8_t *pubkey, size_t pubkey_len, char out[42]);

void aes128_expand_key(const uint8_t key[16], uint8_t rk[176]);
void aes128_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]);
typedef struct { uint8_t rk[176]; uint8_t iv[16]; } Cfb8;
void cfb8_init(Cfb8 *c, const uint8_t key[16], const uint8_t iv[16]);
void cfb8_encrypt(Cfb8 *c, uint8_t *data, size_t n);   /* in place */
void cfb8_decrypt(Cfb8 *c, uint8_t *data, size_t n);   /* in place */

#define RSA_MAX_LIMBS 130   /* up to 4160-bit moduli */
typedef struct { uint32_t n[RSA_MAX_LIMBS]; int limbs; size_t n_bytes; uint8_t e[RSA_MAX_LIMBS * 4]; size_t e_len; } RsaKey;
int  rsa_key_set(RsaKey *k, const uint8_t *mod_be, size_t mod_len, const uint8_t *exp_be, size_t exp_len);
int  rsa_key_from_der(RsaKey *k, const uint8_t *der, size_t len);  /* X.509 SubjectPublicKeyInfo or PKCS#1 RSAPublicKey */
/* out = base^exp mod n, big endian, n_bytes long. base must be < n. Returns 0 on success. */
int  rsa_modexp(const RsaKey *k, const uint8_t *base_be, size_t base_len, const uint8_t *exp_be, size_t exp_len, uint8_t *out);
/* PKCS#1 v1.5 type 2 padding + public exponent. Returns ciphertext length (n_bytes) or -1. */
int  rsa_encrypt_pkcs1(const RsaKey *k, const uint8_t *msg, size_t len, uint8_t *out, size_t out_cap);
int  net_random_bytes(uint8_t *out, size_t n);

/* ================================================================== protocol codecs (net_protocol.c) */
int  net_varint_size(int32_t v);
int  net_varint_encode(int32_t v, uint8_t *out);                            /* returns bytes (1..5) */
int  net_varint_decode(const uint8_t *p, size_t len, int32_t *out);         /* >0 consumed, 0 incomplete, -1 too long */
int  net_varlong_encode(int64_t v, uint8_t *out);                           /* 1..10 */
int  net_varlong_decode(const uint8_t *p, size_t len, int64_t *out);
int64_t net_pos_encode(int x, int y, int z);
void net_pos_decode(int64_t v, int *x, int *y, int *z);

/* writers append to a Buf (util.h) */
void pw_u8(Buf *b, int v);
void pw_bool(Buf *b, int v);
void pw_i16(Buf *b, int v);
void pw_i32(Buf *b, int32_t v);
void pw_i64(Buf *b, int64_t v);
void pw_f32(Buf *b, float v);
void pw_f64(Buf *b, double v);
void pw_varint(Buf *b, int32_t v);
void pw_varlong(Buf *b, int64_t v);
void pw_bytes(Buf *b, const uint8_t *p, size_t n);
void pw_bytearray(Buf *b, const uint8_t *p, size_t n);   /* varint length + bytes */
void pw_string(Buf *b, const char *s);
void pw_position(Buf *b, int x, int y, int z);
void pw_uuid(Buf *b, const uint8_t uuid[16]);
void pw_nbt(Buf *b, const Nbt *compound);                  /* NULL writes TAG_End */
void pw_slot(Buf *b, const ItemStack *s);                  /* short id (-1 empty), byte count, short damage, nbt */
/* [luaent] Item.getNBTShareTag for a stack whose tag holds capabilities ("ForgeCaps"): a new tag with only the synced
 * ones (NULL: none at all); the mod layer sets it */
extern struct Nbt *(*g_stack_share_tag_hook)(const ItemStack *s);

/* fail says why a read failed the way vanilla's PacketBuffer would have thrown (NetHandler decoders turn it into
 * the DecoderException text, pr_exception_text): PR_FAIL_* with the reader index of the failing read and its
 * numbers. err alone (fail 0) is a handler's own refusal, which vanilla has no exception for. */
enum { PR_FAIL_NONE, PR_FAIL_BOUNDS, PR_FAIL_VARINT, PR_FAIL_VARLONG, PR_FAIL_STRING_LONG, PR_FAIL_STRING_NEGATIVE,
       PR_FAIL_STRING_INDEX, PR_FAIL_STRING_CHARS, PR_FAIL_ARRAY_LONG, PR_FAIL_ARRAY_NEGATIVE, PR_FAIL_NBT_EOF,
       PR_FAIL_NBT_BIG };
typedef struct { const uint8_t *data; size_t len, pos; int err; int fail; size_t fail_pos; long long fail_a, fail_b; } PRead;
/* the Java exception a failed read stands for, as Throwable.toString prints it ("java.lang.IndexOutOfBoundsException:
 * readerIndex(...) + length(...) exceeds writerIndex(...): <ByteBuf>"), for a packet whose id took id_len bytes and
 * whose decoded buffer was a pooled direct one (heap: the Unpooled.wrappedBuffer of an inflated frame); 0 when the
 * failure has no exception behind it */
int pr_exception_text(const PRead *r, size_t id_len, int heap, char *out, size_t n);
void     pr_init(PRead *r, const uint8_t *data, size_t len);
size_t   pr_remaining(const PRead *r);
int      pr_u8(PRead *r);
int      pr_i8(PRead *r);
int      pr_bool(PRead *r);
int      pr_i16(PRead *r);
int      pr_u16(PRead *r);
int32_t  pr_i32(PRead *r);
int64_t  pr_i64(PRead *r);
float    pr_f32(PRead *r);
double   pr_f64(PRead *r);
int32_t  pr_varint(PRead *r);
int64_t  pr_varlong(PRead *r);
int      pr_bytes(PRead *r, uint8_t *out, size_t n);
const uint8_t *pr_ptr(PRead *r, size_t n);                  /* consumes n bytes, returns pointer or NULL */
uint8_t *pr_bytearray(PRead *r, size_t *len, size_t max);   /* malloc'd */
int      pr_string(PRead *r, char *out, size_t out_size, int max_chars);  /* truncates into out, returns byte length */
char    *pr_string_alloc(PRead *r, int max_chars);          /* malloc'd, never NULL ("" on error) */
void     pr_position(PRead *r, int *x, int *y, int *z);
void     pr_uuid(PRead *r, uint8_t out[16]);
Nbt     *pr_nbt(PRead *r);                                  /* NULL for TAG_End or error (err set on error) */
ItemStack pr_slot(PRead *r);
size_t   net_nbt_size(const uint8_t *p, size_t len);        /* length of one named tag, 0 if malformed/incomplete */

/* uuid string "xxxxxxxx-xxxx-..." <-> bytes */
void net_uuid_to_string(const uint8_t uuid[16], char out[37]);
int  net_uuid_parse(const char *s, uint8_t out[16]);

/* A framed connection: [varint length][ (varint data length)(zlib) ][varint id][payload], optionally AES/CFB8.
 * A connection made with net_conn_init_pipe instead carries no frames at all - see NetPipe below. */
typedef struct NetPipe NetPipe;
typedef struct NetConn {
    NetSocket sock;
    Buf in;                  /* decrypted, not yet parsed bytes */
    size_t in_pos;
    Buf out;                 /* encrypted bytes waiting for the socket */
    size_t out_pos;
    Buf frame;               /* last decoded packet (id + payload) */
    int compression;         /* threshold, -1 disabled */
    int encrypted;
    Cfb8 enc, dec;
    int closed;
    char error[256];
    uint64_t bytes_in, bytes_out, packets_in, packets_out;
    NetPipe *pipe;           /* loopback (net_conn_init_pipe): sock is invalid and none of the fields above apply */
    int pipe_side;           /* 0 or 1 */
    /* a socket connection's reader thread (net_conn_start_reader): while there is one, it alone touches in, in_pos,
     * dec and the socket's read side; out, out_pos, enc and the write side are taken under its send lock */
    struct NetReader *reader;
    int timed_out;           /* the reader's ReadTimeoutHandler fired (error says "Timed out") */
    int id_limit;            /* NettyPacketDecoder: ids from here on are a "Bad packet id" (0: not checked) */
    struct NetWriter *writer;   /* net_conn_start_writer: the thread that frames, compresses and writes the sends */
    /* net_conn_set_first_read_handler: looked at the connection's first read only (reader thread), then cleared */
    int (*first_read)(struct NetConn *c, const uint8_t *p, size_t n, Buf *reply);
} NetConn;
void net_conn_init(NetConn *c, NetSocket sock);
void net_conn_close(NetConn *c);                               /* closes socket, frees buffers */
int  net_conn_send(NetConn *c, int id, const uint8_t *payload, size_t len);   /* 0 ok, -1 error */
int  net_conn_flush(NetConn *c);                               /* 0 ok (maybe partial), -1 error */
int  net_conn_flush_blocking(NetConn *c, int timeout_ms);
/* 1: packet in *id / *body (valid until the next call), 0: need more data, -1: error or closed (c->error) */
int  net_conn_recv(NetConn *c, int *id, PRead *body);
void net_conn_enable_encryption(NetConn *c, const uint8_t secret[16]);   /* not once a reader runs (below) */
/* NetworkManager.setCompressionThreshold: the threshold for what is sent from now on and what is decoded from now on
 * (-1 off); safe while a reader thread decodes (net_conn_start_reader). Nothing for a pipe. */
void net_conn_set_compression(NetConn *c, int threshold);

/* ---- the loopback connection (NetworkManager.provideLocalClient / NetworkSystem.addLocalEndpoint) ----
 * Vanilla's single player does not use a socket. The client and the integrated server are joined by a Netty
 * LocalChannel whose pipeline holds nothing but the packet handler, so Packet objects are handed across as they
 * are: no length framing, no zlib, no AES, no kernel. NetPipe is that in C. It is a pair of queues of
 * already-serialised (id, payload) records - C has no Packet object to pass, so the payload is still written and
 * re-read, but the framing, the compressor and the cipher are all skipped, and so is the socket.
 *
 * Both queues live under one mutex, so the two ends may sit on different threads; that is what makes this the
 * transport a server thread would use. Ordering is FIFO per direction, which is the guarantee the protocol needs
 * (a LocalChannel gives the same). Nothing is bounded: a side that never reads grows the peer's queue, exactly as
 * an unread LocalChannel grows Netty's outbound buffer.
 *
 * Lifetime: net_pipe_new hands out two references, one per side, and each net_conn_init_pipe takes one. The pipe
 * is freed when both ends have called net_conn_close, in either order. A send to an end that has closed fails the
 * way a send to a reset socket does, so the disconnect paths above need no special case. */
NetPipe *net_pipe_new(void);
/* side 0 reads what side 1 writes and the other way round; takes one of the pipe's two references */
void net_conn_init_pipe(NetConn *c, NetPipe *p, int side);
int  net_conn_is_pipe(const NetConn *c);
int  net_conn_pipe_pending(const NetConn *c);   /* packets this end has written that the peer has not taken */
/* The handlers an end runs on its I/O thread rather than its main thread. A Netty handler that does not go through
 * PacketThreadUtil.checkThreadAndEnqueue runs on the channel's event loop the moment the packet arrives, whatever the
 * receiving side's main thread is doing - NetHandlerPlayClient.handleKeepAlive is one, which is why a vanilla client
 * whose main thread is stuck for a while still answers its integrated server's keep-alives. A pipe has no event
 * loop, so the handler is called by the writer instead: on the writer's thread, with the pipe's lock held, as the
 * packet is written to this end. Returning 1 consumes the packet (this end's main thread never sees it); *reply_id
 * set to a packet id (>= 0) then sends *reply back to the writer. NULL removes the handler. */
typedef int (*NetPipeIoHandler)(int id, const uint8_t *payload, size_t len, int *reply_id, Buf *reply);
void net_conn_set_pipe_io_handler(NetConn *c, NetPipeIoHandler fn);

/* ---- a socket connection's network thread (Netty's event loop for a remote connection) ----
 * Vanilla reads a socket on Netty's I/O thread: the frames are decoded there, ReadTimeoutHandler(30) measures the
 * silence there, and the handlers that skip checkThreadAndEnqueue (handleKeepAlive) run there, so none of it waits
 * for the client's main thread. net_conn_start_reader gives a socket NetConn the same: a thread that reads, decrypts
 * and unframes everything that arrives, answers what io consumes (the keep-alive) straight back through the send
 * path, and queues every other packet, in order, for net_conn_recv on the main thread. read_timeout > 0 ends the
 * connection after that many seconds without a byte read (net_conn_recv then fails with timed_out set). The cipher
 * must be settled before it starts (the thread owns the decrypting half); the compression threshold may change later
 * only through net_conn_set_compression, and only where the peer cannot have compressed anything yet - the server
 * switching it on before SPacketLoginSuccess, which is vanilla's order. io may be NULL.
 * Sends and flushes from either thread are serialised by the reader's send lock; the thread also drains what is
 * waiting to be written, so a send left half-written by a busy main thread still goes out. net_conn_close stops
 * and joins it. 0 ok, -1 when it could not start (the connection then stays as it was). */
int  net_conn_start_reader(NetConn *c, NetPipeIoHandler io, double read_timeout);
/* A handler in front of the frame decoder that sees only the bytes of the connection's first read (one Netty
 * channelRead), as LegacyPingHandler, the first handler of a server's child pipeline, does. It is called on the
 * reader thread. Returning 1 with bytes in *reply writes those bytes to the socket as they are (no frame, no
 * compression) and ends the connection (writeAndFlush(...).addListener(CLOSE)); net_conn_recv then fails with
 * "Legacy ping". Returning 0 hands the same bytes on to the frame decoder, and the handler is gone either way
 * (pipeline().remove("legacy_query")). Set it before net_conn_start_reader; a connection without a reader never
 * calls it. */
typedef int (*NetFirstReadHandler)(NetConn *c, const uint8_t *p, size_t n, Buf *reply);
void net_conn_set_first_read_handler(NetConn *c, NetFirstReadHandler fn);
/* The write side of the same event loop: NettyCompressionEncoder and NettyEncryptingEncoder run on Netty's I/O
 * thread, so the thread that sends a packet only serialises it. net_conn_start_writer gives a socket NetConn with a
 * reader (above) a thread of its own that takes the sent packets in order, frames, compresses and encrypts them and
 * writes them out; net_conn_send then copies the payload and returns. The bytes on the wire are the same in the same
 * order: each packet is framed with the compression threshold that was set when it was sent. net_conn_flush reports
 * a write failure, net_conn_flush_blocking also waits for the thread to have written everything sent before it, and
 * net_conn_close lets it finish what was sent (briefly) before it stops and joins it. 0 ok, -1 when it could not
 * start (the sends then stay on the caller's thread, as before). The server starts one for every remote
 * connection; the client keeps its few, small sends on its own thread. */
int  net_conn_start_writer(NetConn *c);
/* NettyPacketDecoder's getPacket(direction, id) == null check, made where the frame is decoded - on the reader
 * thread when there is one: an id at or past count ends the connection with the decoder's IOException ("Bad packet
 * id N", wrapped as NetworkManager.exceptionCaught words it), after the packets before it were delivered. 0 turns
 * it off. Set it before net_conn_start_reader. */
void net_conn_set_id_limit(NetConn *c, int count);
/* "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Bad packet id N" */
void net_bad_packet_id_text(int id, char *out, size_t n);

/* Frame helpers usable without a socket (tests, fake servers). */
void net_frame_packet(Buf *out, int compression, int id, const uint8_t *payload, size_t len);
/* Decodes one frame at p. >0 consumed (packet appended to frame_out as id+payload), 0 incomplete, -1 error. */
int  net_unframe_packet(const uint8_t *p, size_t len, int compression, Buf *frame_out, char *err, size_t errlen);

/* ---- text components (ITextComponent.Serializer -> getFormattedText) ---- */
extern const char *(*net_translate)(const char *key);        /* NULL: keys shown verbatim (I18n) */
/* TextComponentKeybind: keybind id ("key.jump") -> the bound key's display name. NULL: the id is shown verbatim. */
extern const char *(*net_keybind_name)(const char *keybind_id);
/* TextComponentScore without a "value": scoreboard lookup (set by net_client.c). NULL / no score: "". */
extern const char *(*net_score_lookup)(const char *entry, const char *objective);
char *net_text_format_json(const char *json);                /* malloc'd formatted text; plain text if not JSON */
char *net_text_format(const JVal *component);                /* malloc'd */
void  net_strip_formatting(char *s);                         /* TextFormatting.getTextWithoutFormattingCodes, in place */

/* ClickEvent.Action */
enum { NET_CLICK_NONE, NET_CLICK_OPEN_URL, NET_CLICK_OPEN_FILE, NET_CLICK_RUN_COMMAND, NET_CLICK_SUGGEST_COMMAND,
       NET_CLICK_CHANGE_PAGE };
/* HoverEvent.Action */
enum { NET_HOVER_NONE, NET_HOVER_TEXT, NET_HOVER_ITEM, NET_HOVER_ENTITY };
/* One span of a formatted component whose style has a clickEvent, a hoverEvent or an insertion (Style.getClickEvent /
 * getHoverEvent / getInsertion, each inherited from the parent style when the component does not set its own). Spans
 * nest: the innermost one at a position is the one that applies. */
typedef struct NetTextEvent {
    int start, end;          /* byte range inside the formatted string */
    int click;               /* NET_CLICK_* */
    char value[256];         /* click value (command / url / page) */
    int hover_action;        /* NET_HOVER_* */
    char hover[1024];        /* show_text: the value's formatted text; show_item / show_entity: its unformatted text
                              * (the item's or the entity's NBT as JsonToNBT reads it) */
    char insertion[256];     /* shift-click text, "" when absent */
} NetTextEvent;
/* Like net_text_format_json, but also records up to max click/hover spans; *count gets the number written. */
char *net_text_format_events(const char *json, NetTextEvent *events, int max, int *count);
/* The same, and *failed is set when a TextComponentTranslation could not be formatted even from the en_us fallback
 * (an unsupported conversion, a stray '%'): vanilla's formatting throws there, and the chat line is lost. */
char *net_text_format_events_ex(const char *json, NetTextEvent *events, int max, int *count, int *failed);
/* One component as ITextComponent's iterator yields it (a TextComponentTranslation: its children; empty ones too),
 * what GuiUtilRenderComponents.splitText walks: Style.getFormattingCode, getUnformattedComponentText, and the index
 * of its click / hover span in the events (-1 none; spans are not compacted here) */
typedef struct NetTextComp { char code[24]; char *text; int ev; } NetTextComp;
/* ITextComponent.Serializer.jsonToComponent's components in iteration order (malloc'd, *n of them; NULL when json is
 * not a component's JSON); up to max events recorded as net_text_format_events records them, *nevents of them */
NetTextComp *net_text_components(const char *json, int *n, NetTextEvent *events, int max, int *nevents);
void net_text_components_free(NetTextComp *c, int n);
/* I18n.translateToFallback: the en_us string of a key (NULL when unset; then the key itself is the fallback) */
extern const char *(*net_translate_fallback)(const char *key);

/* ---- chunk sections (BlockStateContainer.read) ----
 * Reads bits-per-block, palette and the packed long array into legacy (id << 4 | meta) values. 0 ok, -1 error. */
int  net_read_block_states(PRead *r, uint16_t blocks[4096]);
/* Encoder used by tests / fake servers: palette of distinct values, bits = max(4, ceil(log2 n)) (13 = global) */
void net_write_block_states(Buf *b, const uint16_t blocks[4096]);

/* ================================================================== client state (net_client.c) */
typedef enum { NET_IDLE, NET_CONNECTING, NET_LOGIN, NET_PLAY } NetState;

/* ---- [fgmisc] FML's handshake and registry sync (net_fml.c) ------------------------------------------------------
 * A game with a mod loaded is a Forge game on the wire: g_fml_hooks (mods.c sets it once a mod is loaded; NULL keeps
 * every byte vanilla's) gives the mods this side presents, checks the other side's list as FML's NetworkModHolders
 * do, says whether a peer without FML is taken, lists the mod channels for REGISTER and asks the mods about
 * registry entries the server has and this client lacks (RegistryEvent.MissingMappings). */
typedef struct { char id[64], version[64]; } FmlMod;
struct WorldMissing;
typedef struct FmlHooks {
    int   (*mods)(FmlMod *out, int max);                              /* the mods after FML's own containers */
    char *(*check)(const FmlMod *remote, int n, int from_client);     /* NULL, or the rejection (malloc'd) */
    int   (*vanilla_ok)(int from_client, char *refusing, size_t n);   /* 1: a peer without FML may connect */
    int   (*channels)(const char **out, int max);                     /* this side's mod channels */
    void  (*missing)(struct WorldMissing *m);                         /* the client's missing entries, answered */
} FmlHooks;
extern const FmlHooks *g_fml_hooks;
/* C00Handshake's address, with FML's marker when modded; whether an address read from one carries it */
void fml_write_handshake_host(Buf *b, const char *host);
/* the server's ping: ",\"modinfo\":{...}" (FMLNetworkHandler.enhanceStatusQuery) when modded, nothing otherwise */
void fml_status_modinfo(Buf *b);
int  fml_has_marker(const char *addr, size_t len);
/* the client: the handshake starts at LoginSuccess (local: the integrated server's pipe), a payload of FML's
 * channels is taken (1), JoinGame ends it (1: a modded connection), and a disconnect forgets it; the rejection
 * text a failed one ended with */
void fml_client_begin(int local);
int  fml_client_payload(struct Game *g, const char *channel, const uint8_t *data, size_t len);
int  fml_client_join_game(void);
void fml_client_reset(void);
/* the server's numbers on the wire as this client's (identity unless a remote server's registry data came; the tables
 * are net_protocol.c's, set by net_fml.c - a NULL ends them) */
extern int g_fml_remap;
void fml_set_tables(uint16_t *block_in, int32_t *item_in, int32_t *item_out);
/* the messages both halves write (net_fml.c): the mod list (FML's own containers, then the front ends'), FML|HS's
 * ModList, REGISTER's channel list, a list for the log */
int  fml_mod_list(FmlMod *out, int max);
void fml_write_mod_list(Buf *b);
int  fml_read_mod_list(PRead *r, FmlMod *out, int max);
void fml_write_register(Buf *b);
void fml_mods_text(const FmlMod *m, int n, char *out, size_t cap);
int  fml_block_in(int state);      /* a block state id << 4 | meta */
int  fml_state_id_in(int sid);     /* Block.getStateId: id | meta << 12 */
int  fml_item_in(int id);
int  fml_item_out(int id);

typedef struct NetPlayerInfo {
    uint8_t uuid[16];
    char name[17];
    char display[256];        /* formatted display name or "" */
    int game_mode, ping;
    /* rendering (rnd): the "textures" property's SKIN / CAPE / ELYTRA hashes ("" when absent or refused) and the
     * skin's model (skins.c, NetworkPlayerInfo.loadPlayerTextures) */
    char tex_hash[3][72];
    uint8_t skin_slim;
} NetPlayerInfo;

typedef struct NetBossBar {
    uint8_t uuid[16];
    int used;
    char name[256];
    float percent;
    int color, overlay, flags;   /* flags: 1 darken sky, 2 end boss music, 4 fog */
    unsigned serial;             /* insertion order (GuiBossOverlay's LinkedHashMap) */
} NetBossBar;

#define NET_MAX_BOSS_BARS 8
#define NET_MAX_WINDOW_SLOTS 128

/* ---- scoreboard (net.minecraft.scoreboard) ----
 * [items] The client's Scoreboard has no limits: objectives, scores, teams and team members grow as the server sends
 * them (a server that gives every player a team of its own has hundreds). NET_MAX_TEAMS / NET_MAX_TEAM_MEMBERS only
 * size the spectator menu's own pages. */
#define NET_MAX_TEAMS 24
#define NET_MAX_TEAM_MEMBERS 32
#define NET_DISPLAY_SLOTS 19     /* 0 list, 1 sidebar, 2 belowName, 3..18 sidebar.team.<colour> */

/* Name buffers hold readString(n)'s worst case of 4n UTF-8 bytes: score holders are often colour-coded fake
 * entries whose section-sign colour codes take two bytes per sign. */
typedef struct NetObjective {
    int used;
    char name[65];
    char display[128];       /* formatted display name */
    int render_type;         /* 0 integer, 1 hearts */
} NetObjective;

typedef struct NetScore {
    int used;
    char entry[161];         /* score holder (player name or entity name) */
    char objective[65];
    int value;
} NetScore;

typedef struct NetTeam {
    int used;
    char name[65];
    char display[128], prefix[64], suffix[64];
    int color;               /* TextFormatting index, 21 = reset/none */
    int friendly_flags;      /* 1 friendly fire, 2 see friendly invisibles */
    char visibility[32];     /* "always" / "hideForOtherTeams" / "hideForOwnTeam" / "never" */
    char collision[32];
    char (*members)[161];
    int member_count, member_cap;
} NetTeam;

/* ---- villager trades (MC|TrList) ---- */
#define NET_MAX_TRADES 16
typedef struct NetTrade {
    ItemStack buy, buy2, sell;
    int disabled, uses, max_uses;
} NetTrade;

/* ---- chat tab completion (SPacketTabComplete) ---- */
#define NET_MAX_COMPLETIONS 64

typedef struct NetClient {
    NetState state;
    NetConnector *connector;
    NetConn conn;
    Game *game;
    char host[256];
    int port;
    /* NetworkManager.isLocalChannel: this session runs over a NetPipe to the integrated server in this process
     * (the split single player). Everything else about it is an ordinary multiplayer session, but the GUI has to
     * tell the two apart - leaving the world goes to the main menu, not to the server list. */
    int local;
    char username[17];
    uint8_t uuid[16];          /* LoginSuccess: the profile the server assigned, the local player entity's UUID */
    int have_uuid;
    char status[256];          /* GuiConnecting message */
    double state_time, last_packet_time;
    char server_brand[64];
    /* JoinGame */
    int entity_id, dimension, max_players, hardcore, difficulty, reduced_debug;
    char level_type[17];
    int done_loading_terrain;
    int daylight_cycle;        /* 0 when the server sends a negative world time */
    /* EntityPlayerSP.onUpdateWalkingPlayer */
    double last_x, last_y, last_z;
    float last_yaw, last_pitch;
    int position_ticks, prev_on_ground, server_sprint, server_sneak, have_last;
    int last_held_slot;        /* PlayerControllerMP.currentPlayerItem */
    int server_flying;         /* PlayerCapabilities.isFlying as last agreed with the server (sendPlayerAbilities) */
    /* inventory container (window 0): its result and crafting grid are the inventory screen's own
     * (gui_inventory.c inventory_craft_slot), the rest is the Player's */
    /* open container */
    int window_id;             /* 0 = none/player inventory */
    char window_type[64];
    char window_title[256];
    int window_slot_count, window_entity_id;
    ItemStack window_items[NET_MAX_WINDOW_SLOTS];
    /* a Forge window (FML's OpenGui): its slots' layout, as the mod's client Container gives it - >= 0 one of the
     * window's own slots, < 0 the player's inventory slot -1 - layout[i]; 0 slots = a vanilla window's layout */
    int window_layout[NET_MAX_WINDOW_SLOTS];
    int window_layout_count;
    int window_item_count;
    int window_props[16];
    short action_number;
    int close_suppress;        /* the container screen already sent CPacketCloseWindow for this window */
    /* villager trades of the open merchant window (MC|TrList) */
    NetTrade trades[NET_MAX_TRADES];
    int trade_count, trade_window, trade_serial;
    /* HUD state */
    char title[512], subtitle[512];
    int title_fade_in, title_stay, title_fade_out, title_ticks;
    char tab_header[1024], tab_footer[1024];
    NetBossBar boss_bars[NET_MAX_BOSS_BARS];
    NetPlayerInfo *players;
    int player_count, player_cap;
    /* scoreboard */
    NetObjective *objectives;   /* objective_cap entries, "used" marks a live one */
    NetScore *scores;
    NetTeam *teams;
    int objective_cap, score_cap, team_cap;
    char display_slot[NET_DISPLAY_SLOTS][65];
    /* chat tab completion */
    char completions[NET_MAX_COMPLETIONS][80];
    int completion_count, completion_serial;
    /* spectator camera (SPacketCamera) and item use cooldowns (SPacketCooldown) */
    int camera_entity_id;
    struct { int item, ticks; } cooldowns[16];
    /* stats (tests / debug screen) */
    int keep_alives_answered, teleports_confirmed, chunks_received, chat_received;
    int statistics_received, advancements_received, maps_received, payloads_ignored;
    int effects_received, attributes_received, vehicle_moves, books_opened;
    int recipe_book_packets, ghost_recipes;   /* SPacketRecipeBook / SPacketPlaceGhostRecipe handled */
    int valid_health;          /* EntityPlayerSP.hasValidHealth (a fresh player on join / respawn) */
    int permission_level;      /* EntityPlayerSP.permissionLevel (entity status 24..28) */
    char last_chat[512];
    char selected_advancement_tab[128];
} NetClient;

extern NetClient g_net;

/* Hooks into the game / renderer / screens. gui_multiplayer.c installs the real ones in net_connect;
 * headless drivers (tests) may leave any of them NULL. */
struct Advancement;   /* advancements.h */
/* MC|DebugPath's Path (Path.read): PathPoint.createFromBuffer's fields the DebugRendererPathfinding draws */
typedef struct { int x, y, z; float cost_malus; int node_type; } NetPathPoint;   /* node_type: PathNodeType ordinal */
typedef struct {
    int index;                                   /* currentPathIndex */
    NetPathPoint target;
    NetPathPoint *pts, *open, *closed;           /* points, openSet, closedSet */
    int npts, nopen, nclosed;
} NetDebugPath;
typedef struct NetHooks {
    void (*world_created)(Game *g, World *w);          /* after g->world / g->player are set (renderer init) */
    void (*world_destroying)(Game *g, World *w);       /* before a world is freed (renderer shutdown) */
    void (*disconnected)(Game *g, const char *reason); /* show GuiDisconnected (formatted reason) */
    void (*status)(Game *g, const char *message);      /* connecting progress */
    void (*terrain_loaded)(Game *g);                   /* first position packet: close GuiDownloadTerrain */
    void (*download_terrain)(Game *g);                 /* show GuiDownloadTerrain (SPacketChangeGameState 4 / 0) */
    void (*open_window)(Game *g, int window_id, const char *type, const char *title, int slots, int entity_id);
    void (*close_window)(Game *g);
    void (*window_items_changed)(Game *g, int window_id);
    void (*open_sign_editor)(Game *g, int x, int y, int z);
    void (*game_over)(Game *g, const char *death_message);
    void (*show_credits)(Game *g);
    void (*block_break_progress)(Game *g, int breaker_id, int x, int y, int z, int progress);
    /* ClientAdvancementManager.read: an AdvancementToast for an advancement the update left done (gui_advancements.c) */
    void (*advancement_toast)(Game *g, struct Advancement *a);
    /* SPacketUpdateTileEntity 2 for a command block: GuiCommandBlock.updateGui (gui_command.c) */
    void (*command_block_updated)(Game *g, int x, int y, int z);
    void (*chat)(Game *g, int type, const char *formatted);  /* default (NULL): game_chat / action bar */
    /* [gui] after the chat line is out: NarratorChatListener.say (ChatType 0 CHAT, 1 SYSTEM) with the packet's JSON */
    void (*narrate)(Game *g, int type, const char *json);
    /* called before ->chat / the default output: records the click / hover spans of the line (net_gui.c) */
    void (*chat_events)(Game *g, int type, const char *formatted, const NetTextEvent *events, int count);
    void (*window_property)(Game *g, int window_id, int property, int value);
    void (*trade_list)(Game *g, int window_id);              /* MC|TrList applied to g_net.trades */
    void (*tab_complete)(Game *g);                            /* SPacketTabComplete: g_net.completions filled */
    void (*stop_sound)(Game *g, const char *category, const char *sound);  /* MC|StopSound ("" = all) */
    void (*open_book)(Game *g, int hand);                     /* MC|BOpen: GuiScreenBook for the held written book */
    /* SPacketTitle -> GuiIngame.displayTitle (same arguments: NULL / -1 = unchanged) and setOverlayMessage */
    void (*display_title)(Game *g, const char *title, const char *subtitle, int fade_in, int stay, int fade_out);
    void (*default_title_times)(Game *g);                      /* [gui] GuiIngame.setDefaultTitlesTimes (RESET) */
    void (*overlay_message)(Game *g, const char *text);       /* action bar (SPacketTitle ACTIONBAR, chat type 2) */
    void (*place_ghost_recipe)(Game *g, int recipe);          /* SPacketPlaceGhostRecipe: crafting recipe index */
    void (*stats_updated)(Game *g);                           /* SPacketStatistics applied (IProgressMeter) */
    /* SPacketResourcePackSend with the server in PROMPT mode: show the GuiYesNo of
     * multiplayer.texturePrompt.line1 / line2 and answer with net_resource_pack_confirm. */
    void (*resource_pack_prompt)(Game *g);
    /* an http(s) pack started downloading: show GuiScreenWorking, which reads net_resource_pack_working */
    void (*resource_pack_working)(Game *g);
    /* a server pack was applied or dropped: Minecraft.refreshResources (gui_resourcepacks.c) */
    void (*resources_reloaded)(Game *g);
    /* [gui] SPacketChangeGameState 5: 0 opens GuiScreenDemo, 101 / 102 / 103 print the demo's help lines */
    void (*demo_event)(Game *g, float value);
    /* NetHandlerPlayClient.handleCustomPayload's two debug channels: DebugRendererPathfinding.addPath (MC|DebugPath:
     * the entity id, the box half-size and the path) and DebugRendererNeighborsUpdate.addUpdate (MC|DebugNeighborsUpdate:
     * the world time and the block); the path's arrays are only valid during the call */
    void (*debug_path)(Game *g, int entity_id, float max_distance, const NetDebugPath *path);
    void (*debug_neighbor_update)(Game *g, int64_t time, int x, int y, int z);
} NetHooks;
extern NetHooks g_net_hooks;
/* FML's OpenGui (a Forge mod's screen); the Forge layer sets it, NULL without one */
extern void (*g_net_forge_open_gui)(Game *g, int window_id, const char *mod, int gui_id, int x, int y, int z);

/* Starts connecting without any GUI (tests use this directly). */
int  net_client_start(Game *g, const char *host, int port, const char *username);
void net_set_username(const char *name);
/* ItemStack slot of the open container (or window 0) as synchronised by the server, NULL if out of range. */
ItemStack *net_window_slot(int window_id, int slot);
/* Container slot index -> Player storage for window 0 (PlayerContainer layout), NULL if not stored in Player. */
ItemStack *net_player_container_slot(Player *p, int slot);

/* ---- scoreboard queries (Scoreboard / ScorePlayerTeam), usable from the renderer and the HUD ---- */
/* the mirror's storage (net_client.c): a free entry (zeroed, used set), growing the arrays as needed */
NetObjective *net_mirror_new_objective(void);
NetScore *net_mirror_new_score(void);
NetTeam *net_mirror_new_team(void);
void net_mirror_team_add_member(NetTeam *t, const char *entry);
void net_mirror_clear(void);   /* every objective, score, team and display slot gone */
const NetObjective *net_display_objective(int slot);             /* NULL when the slot shows nothing */
int  net_score_value(const char *entry, const char *objective, int *out);   /* 1 if the score exists */
const NetTeam *net_team_of(const char *entry);                   /* Scoreboard.getPlayersTeam */
/* ScorePlayerTeam.formatPlayerName: prefix + colour + name + suffix. Returns out (name copied when no team). */
const char *net_team_decorate(const char *entry, char *out, size_t n);
/* Below-name display slot text for an entity name tag ("12 Health"); 0 when nothing should be drawn. */
int  net_below_name_text(const char *entry, char *out, size_t n);
/* Sidebar rows, highest score first (Scoreboard.getSortedScores, at most 15 rows as in GuiIngame). */
int  net_sidebar_rows(const NetScore **rows, int max);
const NetObjective *net_sidebar_objective(void);                /* team-colour sidebar slot, else slot 1 */

/* ---- net_gui.c: server driven screens and overlays ---- */
void net_gui_init(void);                                         /* installs net_container_screen_factory */
void net_tab_overlay_draw(Game *g);                              /* GuiPlayerTabOverlay (player-list key held) */
void net_sidebar_draw(Game *g);                                  /* GuiIngame.renderScoreboard sidebar (hud_draw calls it) */
void net_boss_overlay_draw(Game *g);                             /* GuiBossOverlay for SPacketUpdateBossInfo */
int  net_boss_overlay_flags(void);                                /* OR of the flags of the server's boss bars */
/* GuiNewChat.getChatComponent: chat line hit testing (mouse in scaled GUI pixels), in single player too. */
const NetTextEvent *chat_event_at(Game *g, int mouse_x, int mouse_y);          /* the click / hover span, or NULL */
const NetTextEvent *chat_event_in(const char *message, int off);               /* r4: a message's span at off, or NULL */
void chat_add_events(const char *formatted, const NetTextEvent *events, int count);   /* styles of a chat line */

/* ---- server list ping (GuiMultiplayer / ServerPinger), blocking ---- */
typedef struct NetServerStatus {
    int ok;
    char error[256];
    char motd[1024];           /* formatted */
    char version_name[64];
    int protocol;
    int online, max;
    char player_sample[1024];  /* names separated by '\n' */
    uint8_t *favicon_png;      /* decoded PNG bytes (malloc'd) or NULL */
    size_t favicon_len;
    int64_t ping_ms;
    int legacy;                /* answered only the pre-1.7 ping (ServerPinger.tryCompatibilityPing): protocol -1 */
} NetServerStatus;
int  net_status_ping(const char *host, int port, int timeout_ms, NetServerStatus *out);
void net_status_free(NetServerStatus *s);
/* "host", "host:port", "[v6]:port" (ServerAddress.fromString) */
void net_parse_address(const char *s, char *host, size_t host_len, int *port);

/* ---- net_dns.c: ServerAddress.getServerAddress (the _minecraft._tcp SRV record) ---- */
/* Port 25565 only: host / port become the SRV target and port when DNS has a record, else they stay. Blocking (up to
 * one second per name server), so it runs on the connector / pinger thread. */
void net_resolve_server_address(char *host, size_t host_len, int *port);
int  net_srv_lookup(const char *host, char *target, size_t tcap, int *port);   /* system name servers */
int  net_srv_lookup_with(const char (*servers)[64], int nservers, int dns_port, const char *host, char *target,
                         size_t tcap, int *port, int timeout_ms);
size_t net_dns_make_query(const char *name, int xid, uint8_t *out, size_t cap);
/* 1 SRV found, 0 answer without SRV, -2 NXDOMAIN, -1 error; *truncated = TC bit */
int  net_dns_parse_srv(const uint8_t *m, size_t len, int xid, char *target, size_t tcap, int *port, int *truncated);
uint8_t *net_base64_decode(const char *s, size_t *out_len);

/* sound event registry id -> "entity.generic.explode" (SoundEvent.REGISTRY), NULL if unknown */
const char *net_sound_name(int id);

/* ---- entity_net.c helpers for the living-entity packets (NetHandlerPlayClient) ---- */
int     entity_net_add_effect(Entity *e, int potion, int amplifier, int duration, int flags);   /* SPacketEntityEffect */
int     entity_net_remove_effect(Entity *e, int potion);                                        /* SPacketRemoveEntityEffect */
int     entity_net_attribute_begin(Entity *e, const char *name, double base);                   /* SPacketEntityProperties */
void    entity_net_attribute_modifier(Entity *e, int attr, int64_t most, int64_t least, double amount, int op);
Entity *entity_net_steered_vehicle(Entity *player);                                              /* SPacketMoveVehicle */
int     entity_net_can_passenger_steer(const Entity *e);   /* Entity.canPassengerSteer: the local player controls e */
/* EntityPlayer.getName for a player entity: the GameProfile name (other players: from the player list entry at spawn;
 * the local player: the session name); NULL for non-players */
const char *net_player_entity_name(const Entity *e);
/* another player lying in a bed (SPacketUseBed until SPacketAnimation 2): 1 and the bed position */
int net_player_entity_bed(const Entity *e, int *x, int *y, int *z);
void    entity_net_set_last_damage(Entity *e, float f);   /* EntityLivingBase.lastDamage */
/* EntityLivingBase.handleStatusUpdate hurt (2/33/36/37), death (3), shield (29/30), teleport (46); 1 if handled */
int     entity_net_living_status(Entity *e, int op);
void    entity_net_set_position_and_rotation(Entity *e, double x, double y, double z, float yaw, float pitch);

/* net_client.c */
void net_adopt_window(int window_id, const char *type);

#endif
