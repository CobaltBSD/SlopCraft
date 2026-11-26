/* test_server.c - the SlopCraft server over a real loopback socket.
 *
 * Three parts. The first needs no world: the listening socket accepts, the handshake (NetHandlerHandshakeTCP) +
 * status (NetHandlerStatusServer) exchange a vanilla client performs before it joins produces the
 * ServerStatusResponse JSON and echoes the ping, a login is refused while nothing is hosted, and the offline UUID
 * (UUID.nameUUIDFromBytes("OfflinePlayer:" + name)), MD5 and the JSON text component helpers are checked directly.
 *
 * Between them come the dedicated server's configuration and the LAN announcement, all of which need no socket:
 * server.properties (the 1.12.2 defaults, Properties.store's key order, honouring what is set, clamping what is
 * out of range, keeping a key this build does not know, and the round trip), eula.txt, the five user-list files
 * against the exact bytes Gson's pretty printer produces, PlayerList.allowUserToConnect in all four refusal
 * cases, and ThreadLanServerPing's datagram byte for byte and back through the parser the multiplayer screen
 * uses.  The last part drives the console command path on a real world: built-in commands run as
 * MinecraftServer itself (op level 4, no player) and every dedicated-server command, including the
 * CommandExceptions the failure cases throw.
 *
 * The third part is the play stack end to end: a flat world is created under build/tmp and served with
 * server_start_split, and clients built straight on NetConn - one on the loopback NetPipe, one on a real socket -
 * log in and play.  It checks the join sequence
 * packet for packet in PlayerList.initializeConnectionToPlayer's order, that the chunk the player stands in
 * arrives as SPacketChunkData, that a movement packet moves the EntityPlayerMP on the server and that walking a
 * chunk further streams new chunks, that chat comes back as SPacketChat, that breaking a block reaches the world
 * and comes back as SPacketBlockChange, and that dropping the connection logs the player out of the player list.
 *
 * Build + run from the project root (Git Bash), after make:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain_srv.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include tests/test_server.c \
 *     $(find src -name "*.o" ! -name game.o) build/tmp/game_nomain_srv.o -o build/test_server.exe \
 *     -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm \
 *     && ./build/test_server.exe
 */
#include "../src/server_internal.h"
#include "../src/entity_internal.h"   /* Living.no_ai, to hold a mob still for the tracker checks */
#include "../src/world.h"
#include "../src/commands.h"
#include "../src/gui_screens.h"
#include "../src/util.h"
#include "../src/crafting.h"     /* tile_items_load / tile_items_save, for the chest the window test opens */
#include "../src/gui_enchant.h"   /* ContainerRepair, which the window test runs on its own side of the wire */
#include "../src/advancements.h"  /* the per-player progress the progress test reads back */
#include "../src/stats.h"
#include "../src/assets.h"
#include "../src/maps.h"
#include "../src/gui_container.h"   /* the client half of a Lua mod's container (test_lua_container) */
#include "../src/mods.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
void crash_trace_install(void);   /* crash_trace.h, included last: windows.h's macros stay out of the tests */

ItemStack *horse_inventory(Entity *e, int *size, int *columns, int *flags);   /* mobs_passive2.c */
void player_open_sign_editor(Entity *player, int x, int y, int z);            /* glue.c */
int player_is_hand_active(Player *p);                                         /* item_use.c */
void tile_container_use(World *w, int x, int y, int z, int delta, Entity *player);   /* tile_tick.c */

/* commands.c: a mod's command, as the dispatcher calls it (mod_lua.c installs the Lua mods' one) */
extern int (*g_mods_command_hook)(const char *name, const char *sender, Entity *who, World *w, int perm, int argc,
                                  char **argv, void (*reply)(void *ctx, const char *text), void *ctx);
static int g_fake_mod_calls, g_fake_mod_perm;
static Entity *g_fake_mod_who;
static int fake_mod_command(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                            void (*reply)(void *ctx, const char *text), void *ctx) {
    (void)w;
    if (strcmp(name, "fakemod")) return -1;
    g_fake_mod_calls++;
    g_fake_mod_who = who;
    g_fake_mod_perm = perm;
    char line[128];
    snprintf(line, sizeof line, "fakemod %s from %s", argc > 0 ? argv[0] : "-", sender ? sender : "?");
    reply(ctx, line);
    return 1;
}

static int fails;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s  %s\n", __FILE__, __LINE__, #c, what); fails++; } } while (0)

/* the server is polled by hand here; a real run does it once per tick from server_tick_pre. A remote connection is
 * read on a network thread of its own (ReadTimeoutHandler's, server_net.c), so a poll only sees what that thread has
 * decoded: each one is given a few milliseconds of wall time. */
static void pump(int times) {
    for (int i = 0; i < times; i++) { server_network_tick(); net_sleep_ms(5); }
}

/* polls until the first connection is in state, or two seconds have gone */
static int pump_for_state(int state) {
    double end = net_time() + 2.0;
    for (;;) {
        server_network_tick();
        if (g_server.conn_count == 1 && g_server.conns[0]->state == state) return 1;
        if (net_time() >= end) return 0;
        net_sleep_ms(5);
    }
}

/* accept(2) happens in the OS, not in our tick, so a fixed number of ticks is a race: on a loaded machine the
 * connection can still be in flight. Pump until the server has the connection, or give up after a deadline. */
static int pump_for_conns(int want, double secs) {
    double end = net_time() + secs;
    for (;;) {
        server_network_tick();
        if (g_server.conn_count == want) return 1;
        if (net_time() >= end) return 0;
        net_sleep_ms(5);
    }
}

/* reads one framed packet from a blocking client socket (no compression during status) */
static int client_recv(NetSocket s, Buf *frame) {
    uint8_t tmp[4096];
    Buf in = {0};
    for (int spin = 0; spin < 400; spin++) {
        int n = net_sock_recv(s, tmp, sizeof tmp);
        if (n > 0) {
            pw_bytes(&in, tmp, (size_t)n);
            char err[128];
            int used = net_unframe_packet(in.data, in.len, -1, frame, err, sizeof err);
            if (used > 0) { buf_free(&in); return 1; }
            if (used < 0) { buf_free(&in); return 0; }
        } else if (n < 0) break;
        pump(1);
    }
    buf_free(&in);
    return 0;
}

static void client_send(NetSocket s, int id, const Buf *payload) {
    Buf framed = {0};
    net_frame_packet(&framed, -1, id, payload ? payload->data : NULL, payload ? payload->len : 0);
    size_t off = 0;
    while (off < framed.len) {
        int n = net_sock_send(s, framed.data + off, framed.len - off);
        if (n > 0) off += (size_t)n;
        else if (n < 0) break;
        else pump(1);
    }
    buf_free(&framed);
}

/* ---------------------------------------------------------------- offline UUID / MD5 known answers */
static void hex16(const uint8_t *p, char *out) {
    for (int i = 0; i < 16; i++) snprintf(out + i * 2, 3, "%02x", p[i]);
}

static void test_md5(void) {
    uint8_t d[16];
    char hex[33];
    sv_md5((const uint8_t *)"", 0, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e"), "MD5(\"\") (RFC 1321 test suite)");
    sv_md5((const uint8_t *)"abc", 3, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "900150983cd24fb0d6963f7d28e17f72"), "MD5(\"abc\")");
    sv_md5((const uint8_t *)"The quick brown fox jumps over the lazy dog", 43, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "9e107d9d372bb6826bd81d3542a419d6"), "MD5(quick brown fox)");

    /* UUID.nameUUIDFromBytes("OfflinePlayer:" + name): the id an offline-mode server gives that name */
    uint8_t u[16];
    sv_offline_uuid("Notch", u);
    hex16(u, hex);
    CHECK(!strcmp(hex, "b50ad385829d3141a2167e7d7539ba7f"), "offline UUID of Notch");
    sv_offline_uuid("Steve", u);
    hex16(u, hex);
    CHECK(!strcmp(hex, "5627dd98e6be3c21b8a8e92344183641"), "offline UUID of Steve");
    CHECK((u[6] & 0xf0) == 0x30, "UUID version 3");
    CHECK((u[8] & 0xc0) == 0x80, "UUID variant 2");
}

static void test_json(void) {
    char *s = sv_text_json("hi \"there\"\n");
    CHECK(!strcmp(s, "{\"text\":\"hi \\\"there\\\"\\n\"}"), "sv_text_json escapes");
    free(s);
    const char *args[] = {"Steve"};
    s = sv_translate_json("multiplayer.player.joined", 1, args);
    CHECK(!strcmp(s, "{\"translate\":\"multiplayer.player.joined\",\"with\":[\"Steve\"]}"), "sv_translate_json");
    free(s);
    s = sv_translate_json_color("chat.type.admin", "gray", 0, NULL);
    CHECK(!strcmp(s, "{\"translate\":\"chat.type.admin\",\"color\":\"gray\"}"), "sv_translate_json_color");
    free(s);
}

/* ---------------------------------------------------------------- the real handshake + status exchange */
static void test_status_ping(void) {
    char err[256];
    snprintf(g_server.motd, sizeof g_server.motd, "SlopCraft test");
    g_server.max_players = 17;
    CHECK(server_listen("localhost", 0, err, sizeof err) == 0, "server_listen");
    CHECK(server_is_running(), "server_is_running after listen");
    if (!g_server.port) { fprintf(stderr, "no port, skipping\n"); return; }

    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    CHECK(s != NET_INVALID_SOCKET, "client connected");
    if (s == NET_INVALID_SOCKET) { server_close_listener(); return; }
    net_sock_set_blocking(s, 0);
    CHECK(pump_for_conns(1, 5.0), "the server accepted the connection");

    /* C->S handshake: protocol 340, address, port, next state 1 (status) */
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, (int)g_server.port);
    pw_varint(&hs, 1);
    client_send(s, 0x00, &hs);
    buf_free(&hs);
    CHECK(pump_for_state(SVC_STATUS), "handshake moved to STATUS");

    /* C->S request -> S->C response JSON */
    client_send(s, 0x00, NULL);
    Buf frame = {0};
    CHECK(client_recv(s, &frame), "status response arrived");
    if (frame.len) {
        PRead r;
        pr_init(&r, frame.data, frame.len);
        int id = pr_varint(&r);
        char json[2048];
        pr_string(&r, json, sizeof json, 32767);
        CHECK(id == 0x00, "response packet id");
        CHECK(strstr(json, "\"protocol\":340") != NULL, "protocol 340 in the status JSON");
        CHECK(strstr(json, "\"name\":\"1.12.2\"") != NULL, "version name 1.12.2");
        CHECK(strstr(json, "\"max\":17") != NULL, "max players from the server settings");
        CHECK(strstr(json, "\"online\":0") != NULL, "no players online");
        CHECK(strstr(json, "SlopCraft test") != NULL, "the MOTD is the description");
        printf("status: %s\n", json);
    }
    buf_free(&frame);

    /* C->S ping -> S->C pong with the same payload */
    Buf ping = {0};
    pw_i64(&ping, 1234567890123LL);
    client_send(s, 0x01, &ping);
    buf_free(&ping);
    Buf pong = {0};
    CHECK(client_recv(s, &pong), "pong arrived");
    if (pong.len) {
        PRead r;
        pr_init(&r, pong.data, pong.len);
        int id = pr_varint(&r);
        int64_t echoed = pr_i64(&r);
        CHECK(id == 0x01, "pong packet id");
        CHECK(echoed == 1234567890123LL, "pong echoes the client's time");
    }
    buf_free(&pong);

    net_sock_close(s);
    pump(4);
    server_close_listener();
    CHECK(!server_is_running(), "closed");
    CHECK(g_server.conn_count == 0, "connections dropped on close");
}

/* a second client asking for state 2 (login) is answered, not left hanging */
static void test_login_refused(void) {
    char err[256];
    CHECK(server_listen("localhost", 0, err, sizeof err) == 0, "server_listen (login case)");
    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    if (s == NET_INVALID_SOCKET) { server_close_listener(); return; }
    net_sock_set_blocking(s, 0);
    pump(4);
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, (int)g_server.port);
    pw_varint(&hs, 2);
    client_send(s, 0x00, &hs);
    buf_free(&hs);
    CHECK(pump_for_state(SVC_LOGIN), "handshake moved to LOGIN");
    Buf start = {0};
    pw_string(&start, "Steve");
    client_send(s, 0x00, &start);
    buf_free(&start);
    Buf frame = {0};
    CHECK(client_recv(s, &frame), "login start was answered (SPacketDisconnect)");
    if (frame.len) {
        PRead r;
        pr_init(&r, frame.data, frame.len);
        CHECK(pr_varint(&r) == 0x00, "login disconnect packet id");
    }
    buf_free(&frame);
    net_sock_close(s);
    server_close_listener();
}

/* ================================================================== the play stack, end to end
 * A client built directly on NetConn: the same codec the real client uses, but driven step by step so the test can
 * assert the order the server sends things in. */
typedef struct FakeClient {
    NetConn conn;
    int ids[512];              /* the play packet ids seen, in order */
    int id_count;
    int time_updates, effects_added, effects_removed, tab_completes;   /* counted whatever the ids log holds */
    int last_effect_potion, last_effect_duration, tab_complete_count;
    int join_eid, join_gamemode, join_dim;
    int chunks[512][2];
    int chunk_count;
    double pos[3];
    float yaw, pitch;
    int teleport_id, have_pos;
    char last_chat[512];
    int last_chat_type, chats;
    int block_changes;
    int last_block_x, last_block_y, last_block_z, last_block_state;
    /* When set, only SPacketBlockChange for this position is recorded. Same reason as watch_eid: the world is
     * alive, other blocks change, and "the last block change was the one I made" is only true if nothing else
     * happened in between - which on a loaded machine it sometimes is not. */
    int watch_block, watch_bx, watch_by, watch_bz;
    int window_items_slots;
    int unloaded;
    int in_play;
    /* entity tracking (server_track.c) */
    int spawn_mob_eid, spawn_mob_type, spawn_mob_meta_bytes;
    double spawn_mob_pos[3];
    int spawn_obj_eid, spawn_obj_type, spawn_obj_data;
    int spawn_player_eid;
    int spawn_players, spawn_mobs, spawn_objects;
    /* When set, SPacketSpawnMob is only recorded for this entity id. The test world spawns mobs of its own and
     * streams chunks on a wall-clock budget, so "exactly one spawn packet" over a global counter is really
     * "exactly one mob came into range", which a loaded machine makes false about one run in sixteen. */
    int watch_eid;
    int rel_moves, look_moves, teleports, head_looks, metadata_updates, velocities, properties, equipment;
    int destroyed[64], destroyed_n;
    int collect_item, collect_collector, collect_amount, collects;
    int last_move_dx;
    /* windows (server_window.c) */
    int window_open_id, window_slots, window_opens;
    char window_type[64];
    char window_title[1024];      /* SPacketOpenWindow's title component, raw */
    int win_items_window, win_items_count, win_items_packets;
    ItemStack win_items[96];
    int tx_window, tx_action, tx_accepted, tx_count;
    int set_slot_window, set_slot_slot, set_slots;
    ItemStack set_slot_item;
    ItemStack slot_of[64];        /* the last stack SPacketSetSlot put in each slot of the open window */
    int inv_slot_id[46];          /* the item id SPacketSetSlot last put in each slot of window 0 (ContainerPlayer) */
    int closed_window, closes;
    int prop_id, prop_value, props;
    int prop_of[16];              /* the last value of each window property id */
    /* statistics, advancements, the recipe book and the scoreboard (server_progress.c) */
    int stats_packets, stats_entries;
    char stat_names[64][96];
    int stat_values[64];
    int adv_packets, adv_first_sync, adv_added, adv_progress;
    int adv_sync_seen, adv_sync_added;      /* the firstSync packet of the join sequence, kept apart */
    int adv_saw_root, adv_saw_chat;         /* a progress update for story/root, and a completion announcement */
    int recipe_init_seen, recipe_init_count;
    char adv_last_id[160];
    int adv_last_done;
    int recipe_packets, recipe_state, recipe_count;
    int sb_objective_packets, sb_score_packets, sb_display_packets, sb_team_packets;
    char sb_last_objective[80], sb_last_score_entry[168], sb_last_team[80];
    int sb_last_score_value, sb_last_display_slot;
    /* vehicles, spectating and maps (server_play.c / server_progress.c) */
    int camera_packets, camera_entity;
    int map_packets, map_id, map_columns, map_rows, map_decos;
    int map_first_columns, map_first_rows;   /* the rectangle of the first packet of the current run */
    int move_vehicle_packets;
    double move_vehicle_pos[3];
    /* FML's OpenGui on the mod channel (server_window.c open_forge: a Forge or Lua mod's container) */
    int fml_opens, fml_window, fml_gui, fml_pos[3];
    char fml_mod[64];
    /* set: this client also runs the game's own client half of a mod's window (net_client.c's FML OpenGui, then
     * the window's packets into the open container screen's slots, the cursor and updateProgressBar), as a real
     * client would, so the screen the mod shows can be checked against what the server holds */
    int client_half;
    /* MC|TrList (server_window.c's merchant window) */
    int trade_payloads, trade_window, trade_count;
    int trade_uses[8], trade_max_uses[8], trade_disabled[8];
    ItemStack trade_buy[8], trade_sell[8];
    /* respawn and dimension change (server_players.c) */
    int respawns, respawn_dim, respawn_gamemode, respawn_difficulty;
    char respawn_level_type[24];
    int health_updates;
    float last_health;
    int game_states;
    int last_game_state_reason;
    float last_game_state_value;
    int credits;                  /* SPacketChangeGameState(4): the End's exit portal opened the credits */
    float credits_value;          /* 1 with the poem, 0 when the player has seen them */
    int effects;
    int last_effect_type;
    int watch_2001;               /* SPacketEffect 2001 at the watched block (watch_bx/by/bz) */
    int animations;
    int crit_anims, crit_anim_eid, crit_anim_id;   /* SPacketAnimation 4 / 5 */
    int use_beds, use_bed_eid, use_bed_pos[3];     /* SPacketUseBed */
    int difficulties, difficulty, difficulty_locked;   /* SPacketServerDifficulty */
    /* ServerWorldEventHandler (server_send.c) */
    int sounds, last_sound_id, last_sound_category;
    double last_sound_pos[3];
    int particles, last_particle_type;
    /* the last SPacketParticles in full: longDistance, the float position / offsets / speed, count, the arguments */
    int pt_long, pt_count, pt_nargs, pt_args[2];
    float pt_pos[3], pt_off[3], pt_speed;
    /* block actions, the sign editor, explosions and the death screen (server_send.c / server_players.c) */
    int block_actions, ba_x, ba_y, ba_z, ba_id, ba_param, ba_block;
    int sign_opens, sign_x, sign_y, sign_z;
    int explosions, expl_blocks;
    float expl_pos[3], expl_motion[3];
    int combat_events, combat_player, combat_killer;
    char combat_msg[512];
    int self_status_9;            /* SPacketEntityStatus(9) for the player itself: onItemUseFinish */
    int boss_adds, boss_removes, boss_updates, boss_color, boss_flags;
    int cooldowns, cooldown_item, cooldown_ticks;
    /* SPacketWorldBorder: the last one, by action (doubles in the order the action writes them) */
    int wb_packets, wb_action;
    double wb_d[4];
    int64_t wb_l;
    int wb_i[3];
    int break_anims, break_anim_eid, break_anim_progress;   /* SPacketBlockBreakAnim */
    int self_flags, self_flag_updates;   /* the player's own Entity flags (metadata index 0): bit 7 is isElytraFlying */
} FakeClient;

static Game g_test_game;

static void tick_server(int n) {
    for (int i = 0; i < n; i++) {
        server_tick_pre(&g_test_game);
        server_tick_post(&g_test_game);
    }
}

static void fc_send(FakeClient *fc, int id, Buf *b) {
    net_conn_send(&fc->conn, id, b->data, b->len);
    net_conn_flush(&fc->conn);
    buf_free(b);
    /* a real socket: the next server tick must find the packet there, however busy the machine is - wait (briefly)
     * until the server's end of this connection has bytes to read */
    if (fc->conn.sock != NET_INVALID_SOCKET) {
        int port = net_sock_local_port(fc->conn.sock);
        for (int i = 0; port && i < g_server.conn_count; i++) {
            NetConn *sc = &g_server.conns[i]->conn;
            if (sc->sock == NET_INVALID_SOCKET || net_sock_peer_port(sc->sock) != port) continue;
            /* everything sent so far has arrived once the server's end holds bytes and their count stops growing
             * (a burst of packets - twelve drops - must all be there for the same tick, as on a real connection
             * where they arrive together) */
            double t0 = net_time();
            int last = -1, steady = 0;
            while (net_time() - t0 < 0.2 && steady < 3) {
                int n = net_sock_pending(sc->sock);
                steady = n > 0 && n == last ? steady + 1 : 0;
                last = n;
                net_sleep_ms(1);
            }
            break;
        }
    }
}

/* CPacketCreativeInventoryAction: PlayerControllerMP.sendSlotPacket (slot >= 0) / sendPacketDropItem (slot -1) */
static void fc_creative(FakeClient *fc, int slot, const ItemStack *st) {
    Buf b = {0};
    pw_i16(&b, slot);
    pw_slot(&b, st);
    fc_send(fc, CP_CREATIVE_INVENTORY_ACTION, &b);
}

/* the items of one id lying in the world, counted as items rather than entities (EntityItem merges stacks) */
static int count_items_of(World *w, int id) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead && e->item.id == id) n += e->item.count;
    }
    return n;
}

static void kill_items_of(World *w, int id) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_ITEM && !e->isDead && e->item.id == id) entity_set_dead(e);
    }
}

/* the client half's SPacketWindowItems / SPacketSetSlot: into the open mod container screen's slot (a slot of the
 * window, its own or the player's inventory under it), or the cursor (window -1, slot -1), as
 * NetHandlerPlayClient.handleSetSlot puts them */
static ContainerScreen *client_half_screen(void) {
    return g_game.screen && g_game.screen->cls == &CONTAINER_SCREEN_CLASS ? g_game.screen->data : NULL;
}
static void client_half_slot(int window, int slot, const ItemStack *st) {
    ContainerScreen *cs = client_half_screen();
    ItemStack *dst = NULL;
    if (window == -1 && slot == -1 && g_game.player) dst = &g_game.player->cursor;
    else if (cs && window > 0 && window == g_net.window_id && slot >= 0 && slot < cs->c.count) dst = cs->c.slots[slot].st;
    if (!dst) return;
    stack_free(dst);
    *dst = stack_empty(st) ? stack_make(0, 0, 0) : stack_copy(st);
}

static void fc_read_play(FakeClient *fc, int id, PRead *r) {
    if (fc->id_count < 512) fc->ids[fc->id_count++] = id;
    if (id == SP_TIME_UPDATE) fc->time_updates++;
    if (id == SP_BLOCK_BREAK_ANIM) {
        PRead q = *r;
        fc->break_anim_eid = pr_varint(&q);
        int x, y, z;
        pr_position(&q, &x, &y, &z);
        fc->break_anim_progress = pr_u8(&q);
        fc->break_anims++;
    }
    if (id == SP_REMOVE_ENTITY_EFFECT) fc->effects_removed++;
    if (id == SP_ENTITY_EFFECT) {
        PRead q = *r;
        pr_varint(&q);
        fc->last_effect_potion = pr_i8(&q);
        pr_i8(&q);
        fc->last_effect_duration = pr_varint(&q);
        fc->effects_added++;
    }
    if (id == SP_TAB_COMPLETE) {
        PRead q = *r;
        fc->tab_complete_count = pr_varint(&q);
        fc->tab_completes++;
    }
    switch (id) {
    case SP_JOIN_GAME:
        fc->join_eid = pr_i32(r);
        fc->join_gamemode = pr_u8(r) & ~8;
        fc->join_dim = pr_i32(r);
        break;
    case SP_CHUNK_DATA: {
        int cx = pr_i32(r), cz = pr_i32(r), seen = 0;
        /* a second full chunk replaces the first, as on a real client: the server sends one again once its light
         * is populated (server_chunks.c, the unlit list), and that is the same chunk, not a new one */
        for (int k = 0; k < fc->chunk_count && !seen; k++) seen = fc->chunks[k][0] == cx && fc->chunks[k][1] == cz;
        if (!seen && fc->chunk_count < 512) { fc->chunks[fc->chunk_count][0] = cx; fc->chunks[fc->chunk_count][1] = cz; fc->chunk_count++; }
        break;
    }
    case SP_UNLOAD_CHUNK: fc->unloaded++; break;
    case SP_PLAYER_POS_LOOK:
        fc->pos[0] = pr_f64(r); fc->pos[1] = pr_f64(r); fc->pos[2] = pr_f64(r);
        fc->yaw = pr_f32(r); fc->pitch = pr_f32(r);
        pr_u8(r);
        fc->teleport_id = pr_varint(r);
        fc->have_pos = 1;
        break;
    case SP_CHAT: {
        char *json = pr_string_alloc(r, 32767);
        snprintf(fc->last_chat, sizeof fc->last_chat, "%s", json);   /* the raw component, so the test needs no I18n */
        fc->last_chat_type = pr_u8(r);
        fc->chats++;
        if (strstr(json, "chat.type.advancement")) fc->adv_saw_chat = 1;
        free(json);
        break;
    }
    case SP_BLOCK_CHANGE: {
        int bcx, bcy, bcz, state;
        pr_position(r, &bcx, &bcy, &bcz);
        state = pr_varint(r);
        if (fc->watch_block && (bcx != fc->watch_bx || bcy != fc->watch_by || bcz != fc->watch_bz)) break;
        fc->last_block_x = bcx; fc->last_block_y = bcy; fc->last_block_z = bcz;
        fc->last_block_state = state;
        fc->block_changes++;
        break;
    }
    case SP_WINDOW_ITEMS: {
        fc->win_items_window = pr_u8(r);
        int n = pr_i16(r);
        fc->window_items_slots = n;
        fc->win_items_count = n;
        fc->win_items_packets++;
        for (int i = 0; i < n && !r->err; i++) {
            ItemStack st = pr_slot(r);
            if (fc->client_half) client_half_slot(fc->win_items_window, i, &st);
            if (i < 96) { stack_free(&fc->win_items[i]); fc->win_items[i] = st; }
            else stack_free(&st);
        }
        break;
    }
    case SP_SPAWN_MOB: {
        int eid = pr_varint(r);
        if (fc->watch_eid && eid != fc->watch_eid) break;
        fc->spawn_mob_eid = eid;
        uint8_t u[16]; pr_uuid(r, u);
        fc->spawn_mob_type = pr_varint(r);
        fc->spawn_mob_pos[0] = pr_f64(r); fc->spawn_mob_pos[1] = pr_f64(r); fc->spawn_mob_pos[2] = pr_f64(r);
        pr_u8(r); pr_u8(r); pr_u8(r);
        pr_i16(r); pr_i16(r); pr_i16(r);
        fc->spawn_mob_meta_bytes = (int)(r->len - r->pos);
        fc->spawn_mobs++;
        break;
    }
    case SP_SPAWN_OBJECT: {
        fc->spawn_obj_eid = pr_varint(r);
        uint8_t u[16]; pr_uuid(r, u);
        fc->spawn_obj_type = pr_u8(r);
        pr_f64(r); pr_f64(r); pr_f64(r);
        pr_u8(r); pr_u8(r);
        fc->spawn_obj_data = pr_i32(r);
        fc->spawn_objects++;
        break;
    }
    case SP_SPAWN_PLAYER: fc->spawn_player_eid = pr_varint(r); fc->spawn_players++; break;
    case SP_ENTITY_REL_MOVE: pr_varint(r); fc->last_move_dx = pr_i16(r); fc->rel_moves++; break;
    case SP_ENTITY_LOOK_MOVE: pr_varint(r); fc->last_move_dx = pr_i16(r); fc->look_moves++; break;
    case SP_ENTITY_TELEPORT: fc->teleports++; break;
    case SP_ENTITY_HEAD_LOOK: fc->head_looks++; break;
    case SP_ENTITY_METADATA: {
        fc->metadata_updates++;
        /* the entries go out in index order, so the flags byte (index 0, serializer 0) leads when it changed */
        PRead q = *r;
        int eid = pr_varint(&q);
        int index = pr_u8(&q);
        if (!q.err && eid == fc->join_eid && index == 0 && pr_varint(&q) == 0) {
            int flags = pr_u8(&q);
            if (!q.err) { fc->self_flags = flags; fc->self_flag_updates++; }
        }
        break;
    }
    case SP_ENTITY_VELOCITY: fc->velocities++; break;
    case SP_ENTITY_PROPERTIES: fc->properties++; break;
    case SP_ENTITY_EQUIPMENT: fc->equipment++; break;
    case SP_DESTROY_ENTITIES: {
        int n = pr_varint(r);
        for (int i = 0; i < n && !r->err; i++) {
            int id = pr_varint(r);
            if (fc->destroyed_n < 64) fc->destroyed[fc->destroyed_n++] = id;
        }
        break;
    }
    case SP_COLLECT_ITEM:
        fc->collect_item = pr_varint(r);
        fc->collect_collector = pr_varint(r);
        fc->collect_amount = pr_varint(r);
        fc->collects++;
        break;
    case SP_OPEN_WINDOW: {
        fc->window_open_id = pr_u8(r);
        pr_string(r, fc->window_type, sizeof fc->window_type, 32);
        char *json = pr_string_alloc(r, 32767);
        snprintf(fc->window_title, sizeof fc->window_title, "%s", json ? json : "");
        free(json);
        fc->window_slots = pr_u8(r);
        fc->window_opens++;
        break;
    }
    case SP_CLOSE_WINDOW: fc->closed_window = pr_u8(r); fc->closes++; break;
    case SP_SET_SLOT: {
        fc->set_slot_window = (int)(int8_t)pr_u8(r);
        fc->set_slot_slot = pr_i16(r);
        stack_free(&fc->set_slot_item);
        fc->set_slot_item = pr_slot(r);
        if (fc->client_half) client_half_slot(fc->set_slot_window, fc->set_slot_slot, &fc->set_slot_item);
        if (fc->set_slot_window > 0 && fc->set_slot_slot >= 0 && fc->set_slot_slot < 64) {
            stack_free(&fc->slot_of[fc->set_slot_slot]);
            fc->slot_of[fc->set_slot_slot] = stack_copy(&fc->set_slot_item);
        }
        if (fc->set_slot_window == 0 && fc->set_slot_slot >= 0 && fc->set_slot_slot < 46)
            fc->inv_slot_id[fc->set_slot_slot] = stack_empty(&fc->set_slot_item) ? 0 : fc->set_slot_item.id;
        fc->set_slots++;
        break;
    }
    case SP_WINDOW_PROPERTY:
        pr_u8(r);
        fc->prop_id = pr_i16(r);
        fc->prop_value = pr_i16(r);
        if (fc->prop_id >= 0 && fc->prop_id < 16) fc->prop_of[fc->prop_id] = fc->prop_value;
        fc->props++;
        /* NetHandlerPlayClient.handleWindowProperty: openContainer.updateProgressBar */
        if (fc->client_half && g_net_hooks.window_property)
            g_net_hooks.window_property(&g_game, g_net.window_id, fc->prop_id, fc->prop_value);
        break;
    case SP_CUSTOM_PAYLOAD: {
        char channel[64];
        pr_string(r, channel, sizeof channel, 20);
        if (!r->err && !strcmp(channel, "FML")) {
            /* FMLMessage.OpenGui (discriminator 1): window id, mod id, the mod's gui id, x, y, z */
            if (pr_u8(r) != 1) break;
            fc->fml_window = pr_i32(r);
            pr_string(r, fc->fml_mod, sizeof fc->fml_mod, 32767);
            fc->fml_gui = pr_i32(r);
            for (int k = 0; k < 3; k++) fc->fml_pos[k] = pr_i32(r);
            if (r->err) break;
            fc->fml_opens++;
            if (fc->client_half && g_net_forge_open_gui) {
                g_net.window_id = fc->fml_window;   /* net_client.c: clear_window, then the window id */
                g_net_forge_open_gui(&g_game, fc->fml_window, fc->fml_mod, fc->fml_gui, fc->fml_pos[0], fc->fml_pos[1],
                                     fc->fml_pos[2]);
            }
            break;
        }
        if (r->err || strcmp(channel, "MC|TrList")) break;
        fc->trade_window = pr_i32(r);
        int n = pr_u8(r);
        for (int i = 0; i < 8; i++) { stack_free(&fc->trade_buy[i]); stack_free(&fc->trade_sell[i]); }
        memset(fc->trade_buy, 0, sizeof fc->trade_buy);
        memset(fc->trade_sell, 0, sizeof fc->trade_sell);
        fc->trade_count = 0;
        for (int i = 0; i < n && !r->err; i++) {
            ItemStack buy = pr_slot(r), sell = pr_slot(r), buy2 = stack_make(0, 0, 0);
            if (pr_bool(r)) buy2 = pr_slot(r);
            int disabled = pr_bool(r), uses = pr_i32(r), max_uses = pr_i32(r);
            if (i < 8) {
                fc->trade_buy[i] = buy;
                fc->trade_sell[i] = sell;
                fc->trade_disabled[i] = disabled;
                fc->trade_uses[i] = uses;
                fc->trade_max_uses[i] = max_uses;
                fc->trade_count = i + 1;
            } else {
                stack_free(&buy); stack_free(&sell);
            }
            stack_free(&buy2);
        }
        fc->trade_payloads++;
        break;
    }
    case SP_CONFIRM_TRANSACTION:
        fc->tx_window = pr_u8(r);
        fc->tx_action = pr_i16(r);
        fc->tx_accepted = pr_bool(r);
        fc->tx_count++;
        break;
    case SP_WORLD_BORDER: {
        fc->wb_action = pr_varint(r);
        memset(fc->wb_d, 0, sizeof fc->wb_d);
        memset(fc->wb_i, 0, sizeof fc->wb_i);
        fc->wb_l = 0;
        if (fc->wb_action == 0) fc->wb_d[0] = pr_f64(r);
        else if (fc->wb_action == 1) { fc->wb_d[0] = pr_f64(r); fc->wb_d[1] = pr_f64(r); fc->wb_l = pr_varlong(r); }
        else if (fc->wb_action == 2) { fc->wb_d[0] = pr_f64(r); fc->wb_d[1] = pr_f64(r); }
        else if (fc->wb_action == 3) {
            for (int i = 0; i < 4; i++) fc->wb_d[i] = pr_f64(r);
            fc->wb_l = pr_varlong(r);
            for (int i = 0; i < 3; i++) fc->wb_i[i] = pr_varint(r);
        } else if (fc->wb_action == 4 || fc->wb_action == 5) fc->wb_i[0] = pr_varint(r);
        fc->wb_packets++;
        break;
    }
    case SP_RESPAWN:
        fc->respawn_dim = pr_i32(r);
        fc->respawn_difficulty = pr_u8(r);
        fc->respawn_gamemode = pr_u8(r);
        pr_string(r, fc->respawn_level_type, sizeof fc->respawn_level_type, 16);
        fc->respawns++;
        break;
    case SP_UPDATE_HEALTH:
        fc->last_health = pr_f32(r);
        fc->health_updates++;
        break;
    case SP_USE_BED:
        fc->use_bed_eid = pr_varint(r);
        pr_position(r, &fc->use_bed_pos[0], &fc->use_bed_pos[1], &fc->use_bed_pos[2]);
        fc->use_beds++;
        break;
    case SP_SERVER_DIFFICULTY:
        fc->difficulty = pr_u8(r);
        fc->difficulty_locked = pr_bool(r);
        fc->difficulties++;
        break;
    case SP_CHANGE_GAME_STATE:
        fc->last_game_state_reason = pr_u8(r);
        fc->last_game_state_value = pr_f32(r);
        fc->game_states++;
        if (fc->last_game_state_reason == 4) { fc->credits++; fc->credits_value = fc->last_game_state_value; }
        break;
    case SP_EFFECT: {
        fc->last_effect_type = pr_i32(r);
        int ex, ey, ez;
        pr_position(r, &ex, &ey, &ez);
        if (fc->last_effect_type == 2001 && fc->watch_block && ex == fc->watch_bx && ey == fc->watch_by && ez == fc->watch_bz)
            fc->watch_2001++;
        fc->effects++;
        break;
    }
    case SP_ANIMATION: {
        fc->animations++;
        int eid = pr_varint(r), anim = pr_u8(r);
        if (anim == 4 || anim == 5) { fc->crit_anims++; fc->crit_anim_eid = eid; fc->crit_anim_id = anim; }
        break;
    }
    case SP_SOUND_EFFECT: {
        int id = pr_varint(r), cat = pr_varint(r);
        double sx = pr_i32(r) / 8.0, sy = pr_i32(r) / 8.0, sz = pr_i32(r) / 8.0;
        if (fc->sounds == 0) {   /* the first one after a reset, so the test knows which sound it is looking at */
            fc->last_sound_id = id;
            fc->last_sound_category = cat;
            fc->last_sound_pos[0] = sx; fc->last_sound_pos[1] = sy; fc->last_sound_pos[2] = sz;
        }
        fc->sounds++;
        break;
    }
    case SP_PARTICLES:
        fc->last_particle_type = pr_i32(r);
        fc->pt_long = pr_bool(r);
        for (int k = 0; k < 3; k++) fc->pt_pos[k] = pr_f32(r);
        for (int k = 0; k < 3; k++) fc->pt_off[k] = pr_f32(r);
        fc->pt_speed = pr_f32(r);
        fc->pt_count = pr_i32(r);
        /* EnumParticleTypes.getArgumentCount: ITEM_CRACK (36) two, BLOCK_CRACK / BLOCK_DUST / FALLING_DUST one */
        fc->pt_nargs = fc->last_particle_type == 36 ? 2 : (fc->last_particle_type == 37 || fc->last_particle_type == 38 ||
                                                            fc->last_particle_type == 46) ? 1 : 0;
        for (int k = 0; k < fc->pt_nargs; k++) fc->pt_args[k] = pr_varint(r);
        fc->particles++;
        break;
    case SP_BLOCK_ACTION:
        pr_position(r, &fc->ba_x, &fc->ba_y, &fc->ba_z);
        fc->ba_id = pr_u8(r);
        fc->ba_param = pr_u8(r);
        fc->ba_block = pr_varint(r);
        fc->block_actions++;
        break;
    case SP_SIGN_EDITOR_OPEN: pr_position(r, &fc->sign_x, &fc->sign_y, &fc->sign_z); fc->sign_opens++; break;
    case SP_BOSS_BAR: {
        uint8_t u[16];
        pr_uuid(r, u);
        int op = pr_varint(r);
        if (op == 0) {
            free(pr_string_alloc(r, 32767));
            pr_f32(r);
            fc->boss_color = pr_varint(r);
            pr_varint(r);
            fc->boss_flags = pr_u8(r);
            fc->boss_adds++;
        } else if (op == 1) fc->boss_removes++;
        else fc->boss_updates++;
        break;
    }
    case SP_COOLDOWN: fc->cooldown_item = pr_varint(r); fc->cooldown_ticks = pr_varint(r); fc->cooldowns++; break;
    case SP_ENTITY_STATUS: {
        int eid = pr_i32(r), st = pr_i8(r);
        if (!r->err && eid == fc->join_eid && st == 9) fc->self_status_9++;
        break;
    }
    case SP_EXPLOSION: {
        for (int i = 0; i < 3; i++) fc->expl_pos[i] = pr_f32(r);
        pr_f32(r);
        fc->expl_blocks = pr_i32(r);
        for (int i = 0; i < fc->expl_blocks && !r->err; i++) { pr_u8(r); pr_u8(r); pr_u8(r); }
        for (int i = 0; i < 3; i++) fc->expl_motion[i] = pr_f32(r);
        fc->explosions++;
        break;
    }
    case SP_COMBAT_EVENT:
        if (pr_varint(r) != 2) break;
        fc->combat_player = pr_varint(r);
        fc->combat_killer = pr_i32(r);
        pr_string(r, fc->combat_msg, sizeof fc->combat_msg, 32767);
        fc->combat_events++;
        break;
    case SP_CAMERA: fc->camera_entity = pr_varint(r); fc->camera_packets++; break;
    case SP_MOVE_VEHICLE:
        fc->move_vehicle_pos[0] = pr_f64(r);
        fc->move_vehicle_pos[1] = pr_f64(r);
        fc->move_vehicle_pos[2] = pr_f64(r);
        fc->move_vehicle_packets++;
        break;
    case SP_MAP: {
        fc->map_id = pr_varint(r);
        pr_i8(r);                                    /* scale */
        pr_bool(r);                                  /* tracking position */
        fc->map_decos = pr_varint(r);
        for (int i = 0; i < fc->map_decos && !r->err; i++) { pr_u8(r); pr_i8(r); pr_i8(r); }
        fc->map_columns = pr_u8(r);
        fc->map_rows = 0;
        if (fc->map_columns > 0) {
            fc->map_rows = pr_u8(r);
            pr_u8(r); pr_u8(r);
            size_t len = 0;
            uint8_t *data = pr_bytearray(r, &len, 16384);
            free(data);
        }
        if (fc->map_packets == 0) { fc->map_first_columns = fc->map_columns; fc->map_first_rows = fc->map_rows; }
        fc->map_packets++;
        break;
    }
    case SP_STATISTICS: {
        int n = pr_varint(r);
        fc->stats_entries = 0;
        for (int i = 0; i < n && !r->err; i++) {
            char name[96];
            pr_string(r, name, sizeof name, 32767);
            int v = pr_varint(r);
            if (fc->stats_entries < 64) {
                snprintf(fc->stat_names[fc->stats_entries], sizeof fc->stat_names[0], "%s", name);
                fc->stat_values[fc->stats_entries] = v;
                fc->stats_entries++;
            }
        }
        fc->stats_packets++;
        break;
    }
    case SP_ADVANCEMENT_INFO: {
        fc->adv_first_sync = pr_bool(r);
        int n = pr_varint(r);
        fc->adv_added = n;
        for (int i = 0; i < n && !r->err; i++) {
            free(pr_string_alloc(r, 32767));                 /* id */
            if (pr_bool(r)) free(pr_string_alloc(r, 32767));  /* parent */
            if (pr_bool(r)) {                                 /* DisplayInfo */
                free(pr_string_alloc(r, 32767));
                free(pr_string_alloc(r, 32767));
                ItemStack icon = pr_slot(r);
                stack_free(&icon);
                pr_varint(r);
                int flags = pr_i32(r);
                if (flags & 1) free(pr_string_alloc(r, 32767));
                pr_f32(r); pr_f32(r);
            }
            int crit = pr_varint(r);
            for (int k = 0; k < crit && !r->err; k++) free(pr_string_alloc(r, 32767));
            int reqs = pr_varint(r);
            for (int k = 0; k < reqs && !r->err; k++) {
                int m = pr_varint(r);
                for (int j = 0; j < m && !r->err; j++) free(pr_string_alloc(r, 32767));
            }
        }
        int removed = pr_varint(r);
        for (int i = 0; i < removed && !r->err; i++) free(pr_string_alloc(r, 32767));
        int prog = pr_varint(r);
        fc->adv_progress = prog;
        for (int i = 0; i < prog && !r->err; i++) {
            char *id = pr_string_alloc(r, 32767);
            int crit = pr_varint(r);
            int done = crit > 0;
            for (int k = 0; k < crit && !r->err; k++) {
                free(pr_string_alloc(r, 32767));
                if (pr_bool(r)) pr_i64(r);
                else done = 0;
            }
            if (!r->err) {
                snprintf(fc->adv_last_id, sizeof fc->adv_last_id, "%s", id ? id : "");
                fc->adv_last_done = done;
                if (id && !strcmp(id, "minecraft:story/root") && done) fc->adv_saw_root = 1;
            }
            free(id);
        }
        if (fc->adv_first_sync) { fc->adv_sync_seen = 1; fc->adv_sync_added = fc->adv_added; }
        fc->adv_packets++;
        break;
    }
    case SP_RECIPE_BOOK: {
        fc->recipe_state = pr_varint(r);
        pr_bool(r); pr_bool(r);
        fc->recipe_count = pr_varint(r);
        if (fc->recipe_state == 0) { fc->recipe_init_seen = 1; fc->recipe_init_count = fc->recipe_count; }
        fc->recipe_packets++;
        break;
    }
    case SP_SCOREBOARD_OBJECTIVE:
        pr_string(r, fc->sb_last_objective, sizeof fc->sb_last_objective, 32767);
        fc->sb_objective_packets++;
        break;
    case SP_UPDATE_SCORE: {
        pr_string(r, fc->sb_last_score_entry, sizeof fc->sb_last_score_entry, 32767);
        int action = pr_varint(r);
        char obj[80];
        pr_string(r, obj, sizeof obj, 32767);
        fc->sb_last_score_value = action != 1 ? pr_varint(r) : 0;
        fc->sb_score_packets++;
        break;
    }
    case SP_DISPLAY_OBJECTIVE:
        fc->sb_last_display_slot = pr_u8(r);
        pr_string(r, fc->sb_last_objective, sizeof fc->sb_last_objective, 32767);
        fc->sb_display_packets++;
        break;
    case SP_TEAMS:
        pr_string(r, fc->sb_last_team, sizeof fc->sb_last_team, 32767);
        fc->sb_team_packets++;
        break;
    default: break;
    }
}

static void fc_click(FakeClient *fc, int window, int slot, int button, int mode, int action, const ItemStack *claimed) {
    Buf b = {0};
    pw_u8(&b, window);
    pw_i16(&b, slot);
    pw_u8(&b, button);
    pw_i16(&b, action);
    pw_varint(&b, mode);
    pw_slot(&b, claimed);
    fc_send(fc, CP_CLICK_WINDOW, &b);
}

static int fc_was_destroyed(const FakeClient *fc, int id) {
    for (int i = 0; i < fc->destroyed_n; i++) if (fc->destroyed[i] == id) return 1;
    return 0;
}

/* a second client whose packets nobody reads: the pipe queue would grow without bound, so fc_pump drains it */
static NetConn *g_extra_conn;
/* the second player's chat, so a broadcast can be told from a message sent to one player */
static char g_extra_chat[512];
static int  g_extra_chats;
/* the SPacketBlockBreakAnim the second player was sent: how many, and the last one's breaker, position and the
 * unsigned byte it carried */
static int  g_extra_breaks, g_extra_break_eid, g_extra_break_x, g_extra_break_y, g_extra_break_z, g_extra_break_progress;
/* how many SPacketCameras the second player was sent (none: the camera is the spectator's own business) */
static int  g_extra_cameras;

/* NetHandlerPlayClient.handleKeepAlive: a client answers every SPacketKeepAlive with the same key. The fake clients
 * have to as well, or a run slower than NetHandlerPlayServer's 15-second timeout (a loaded machine, a sanitiser
 * build) loses them to "disconnect.timeout" part-way through - the host went first, and the checks after it failed. */
static void answer_keepalive(NetConn *c, PRead body) {
    int64_t key = pr_i64(&body);
    if (body.err) return;
    Buf b = {0};
    pw_i64(&b, key);
    net_conn_send(c, CP_KEEP_ALIVE, b.data, b.len);
    buf_free(&b);
}

static void drain_extra(void) {
    if (!g_extra_conn) return;
    for (;;) {
        int id;
        PRead body;
        if (net_conn_recv(g_extra_conn, &id, &body) <= 0) break;
        if (id == SP_KEEP_ALIVE) answer_keepalive(g_extra_conn, body);
        if (id == SP_CHAT) {
            char *json = pr_string_alloc(&body, 32767);
            if (json) { snprintf(g_extra_chat, sizeof g_extra_chat, "%s", json); g_extra_chats++; free(json); }
        }
        if (id == SP_BLOCK_BREAK_ANIM) {
            g_extra_break_eid = pr_varint(&body);
            pr_position(&body, &g_extra_break_x, &g_extra_break_y, &g_extra_break_z);
            g_extra_break_progress = pr_u8(&body);
            if (!body.err) g_extra_breaks++;
        }
        if (id == SP_CAMERA) g_extra_cameras++;
    }
    net_conn_flush(g_extra_conn);
}

/* one round: let the server run, then drain everything it sent */
/* the server's end of a fake client's socket (NULL over the pipe or when it is gone) */
static NetConn *fc_server_end(FakeClient *fc) {
    if (fc->conn.sock == NET_INVALID_SOCKET) return NULL;
    int port = net_sock_local_port(fc->conn.sock);
    for (int i = 0; port && i < g_server.conn_count; i++) {
        NetConn *sc = &g_server.conns[i]->conn;
        if (sc->sock != NET_INVALID_SOCKET && net_sock_peer_port(sc->sock) == port) return sc;
    }
    return NULL;
}

static void fc_pump(FakeClient *fc, int ticks) {
    for (int i = 0; i < ticks; i++) {
        tick_server(1);
        drain_extra();
        /* what this tick sent to the client: the server's writer thread has written all of it to the socket once
         * net_conn_flush_blocking returns, and the bytes are then on the loopback - wait (briefly) for them to be
         * readable, so a check made right after a one-tick pump does not race the writer on a busy machine */
        NetConn *sc = fc_server_end(fc);
        if (sc) {
            net_conn_flush_blocking(sc, 500);
            double t0 = net_time();
            int last = -1, steady = 0;
            while (net_time() - t0 < 0.05 && steady < 2) {
                int n = net_sock_pending(fc->conn.sock);
                steady = n == last ? steady + 1 : 0;
                last = n;
                if (steady < 2) net_sleep_ms(1);
            }
        }
        for (;;) {
            int id;
            PRead body;
            int rc = net_conn_recv(&fc->conn, &id, &body);
            if (rc <= 0) break;
            if (!fc->in_play) {
                if (id == LOGIN_S_COMPRESSION) fc->conn.compression = pr_varint(&body);
                else if (id == LOGIN_S_SUCCESS) fc->in_play = 1;
                else if (id == LOGIN_S_DISCONNECT) { char *j = pr_string_alloc(&body, 32767); fprintf(stderr, "login disconnect: %s\n", j); free(j); }
            } else {
                if (id == SP_KEEP_ALIVE) answer_keepalive(&fc->conn, body);
                fc_read_play(fc, id, &body);
            }
        }
        net_conn_flush(&fc->conn);
        /* the fake client's packets travel over a real loopback socket: give them the time to arrive before the
         * next server tick, which otherwise runs at once and may tick past a packet the client has just sent */
        net_sleep_ms(1);
    }
}

/* fc_wait: wait for a packet to actually arrive, then pump on for the caller's usual number of ticks.
 *
 * The fixed pump these replace assumed a tick does a fixed amount of work. It does not: the chunk map's send
 * budget is wall-clock (sv_chunk_budget), so on a loaded machine a watcher can still be waiting for the chunk an
 * entity stands in when the sixth tick goes by, and the tracker sends SPacketSpawnMob only once the watcher has
 * that chunk. Under six spinning CPU hogs this failed about one run in sixteen, on whichever check the pump
 * happened to starve. Pumping on afterwards matters as much as the wait: several of these are equalities, and
 * stopping the moment the packet arrives would stop them ever seeing a duplicate. */
static void fc_wait(FakeClient *fc, const int *counter, int want, int ticks) {
    for (int waited = 0; *counter < want && waited < 400; waited++) fc_pump(fc, 1);
    fc_pump(fc, ticks);
}

/* fc_barrier: pump until the server has handled everything fc sent so far. A packet the server refuses leaves
 * nothing to wait for, and over the real socket one sent before a single pump is not always read in that tick (the
 * connection's reader thread queues it when it arrives): it is then handled in a later one, under whatever state
 * the test has set up since. So two CPacketHeldItemChanges follow it - to the next hotbar slot and back, each
 * waited for - and the server handles a connection's packets in order. */
static void fc_barrier(FakeClient *fc, const Player *p) {
    int home = p->current_item;
    for (int pass = 0; pass < 2; pass++) {
        int slot = pass ? home : (home + 1) % 9;
        Buf b = {0};
        pw_i16(&b, slot);
        fc_send(fc, CP_HELD_ITEM_CHANGE, &b);
        for (int k = 0; k < 400 && p->current_item != slot; k++) fc_pump(fc, 1);
    }
}

static int fc_saw(const FakeClient *fc, int id) {
    for (int i = 0; i < fc->id_count; i++) if (fc->ids[i] == id) return i;
    return -1;
}

static int fc_has_chunk(const FakeClient *fc, int cx, int cz) {
    for (int i = 0; i < fc->chunk_count; i++) if (fc->chunks[i][0] == cx && fc->chunks[i][1] == cz) return 1;
    return 0;
}

/* ================================================================== the loopback transport (net.h: NetPipe)
 * The pipe on its own, without a server: FIFO per direction, the two directions independent, payloads preserved
 * byte for byte whatever their size, no framing on the wire (nothing is buffered in NetConn.out), and the close
 * rules - a send to a closed peer fails like a reset socket, a read drains what is already queued and only then
 * reports End of stream, and either end may close first. */
static int test_io_handler(int id, const uint8_t *payload, size_t len, int *reply_id, Buf *reply) {
    if (id != SP_KEEP_ALIVE) return 0;
    pw_bytes(reply, payload, len);
    *reply_id = CP_KEEP_ALIVE;
    return 1;
}

static void test_pipe_transport(void) {
    NetPipe *p = net_pipe_new();
    NetConn a, b;
    net_conn_init_pipe(&a, p, 0);
    net_conn_init_pipe(&b, p, 1);
    CHECK(net_conn_is_pipe(&a) && net_conn_is_pipe(&b), "both ends are pipes");
    CHECK(a.compression == -1 && b.compression == -1, "a pipe never compresses");

    int id;
    PRead r;
    CHECK(net_conn_recv(&a, &id, &r) == 0, "an empty pipe has nothing to read");

    /* order, and payloads from empty to larger than any frame the socket path would split */
    static uint8_t big[300000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 31 + 7);
    CHECK(net_conn_send(&a, 11, NULL, 0) == 0, "empty payload");
    CHECK(net_conn_send(&a, 22, big, 5) == 0, "short payload");
    CHECK(net_conn_send(&a, 33, big, sizeof big) == 0, "large payload");
    CHECK(a.out.len == 0, "nothing was framed into the byte buffer");
    CHECK(net_conn_pipe_pending(&a) == 3, "three packets are waiting for the peer");
    CHECK(net_conn_pipe_pending(&b) == 0, "the other direction is untouched");

    CHECK(net_conn_recv(&b, &id, &r) == 1 && id == 11 && pr_remaining(&r) == 0, "first packet, in order");
    CHECK(net_conn_recv(&b, &id, &r) == 1 && id == 22 && pr_remaining(&r) == 5, "second packet, in order");
    CHECK(net_conn_recv(&b, &id, &r) == 1 && id == 33 && pr_remaining(&r) == sizeof big, "third packet, in order");
    CHECK(memcmp(r.data, big, sizeof big) == 0, "the large payload survived byte for byte");
    CHECK(net_conn_recv(&b, &id, &r) == 0, "and then nothing");

    /* the reverse direction, while the forward one is idle */
    CHECK(net_conn_send(&b, 44, big, 9) == 0, "the peer can send too");
    CHECK(net_conn_recv(&a, &id, &r) == 1 && id == 44, "and it arrives the other way");

    /* closing one end: what it had already sent is still delivered, then End of stream */
    CHECK(net_conn_send(&b, 55, big, 3) == 0, "queued before the close");
    net_conn_close(&b);
    CHECK(net_conn_send(&a, 66, big, 3) == -1, "a send to a closed peer fails");
    CHECK(a.closed, "and marks this end closed, the way a reset socket does");
    CHECK(net_conn_recv(&a, &id, &r) == -1, "reading a closed pipe reports End of stream");
    CHECK(strstr(a.error, "reset") || strstr(a.error, "End of stream"), "with a reason");
    net_conn_close(&a);          /* the second close frees the pipe; a sanitiser run is what proves that */

    /* the other order: the reader closes first, and the writer's close is the one that frees */
    NetPipe *p2 = net_pipe_new();
    NetConn c, d;
    net_conn_init_pipe(&c, p2, 0);
    net_conn_init_pipe(&d, p2, 1);
    CHECK(net_conn_send(&c, 77, big, 100) == 0, "queued");
    net_conn_close(&d);
    CHECK(net_conn_send(&c, 78, big, 100) == -1, "the peer is gone");
    net_conn_close(&c);
    CHECK(c.closed && d.closed, "both ends closed");

    /* an end's I/O-thread handler (NetHandlerPlayClient.handleKeepAlive on Netty's event loop): the reply is in
     * the writer's queue the moment its packet is written, and the packet never reaches the reader's main thread */
    NetPipe *p3 = net_pipe_new();
    NetConn e, f;
    net_conn_init_pipe(&e, p3, 0);
    net_conn_init_pipe(&f, p3, 1);
    net_conn_set_pipe_io_handler(&e, test_io_handler);
    uint8_t key[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(net_conn_send(&f, SP_KEEP_ALIVE, key, 8) == 0, "keep-alive written");
    CHECK(net_conn_pipe_pending(&f) == 0, "the handler consumed it");
    CHECK(net_conn_recv(&f, &id, &r) == 1 && id == CP_KEEP_ALIVE && pr_remaining(&r) == 8 && !memcmp(r.data, key, 8),
          "and its answer is already waiting for the writer");
    CHECK(net_conn_send(&f, SP_CHAT, key, 3) == 0 && net_conn_recv(&e, &id, &r) == 1 && id == SP_CHAT,
          "anything else is delivered as before");
    net_conn_close(&e);
    net_conn_close(&f);
}

/* The whole join-and-play sequence, run twice: once over a real loopback socket, the way a second instance or a
 * vanilla client joins, and once over a NetPipe (server_accept_local), the way single player is meant to reach the
 * integrated server once the world is split. Every assertion below is shared, which is the point: the loopback is
 * not a second protocol, it is the same one with the framing, the compressor and the kernel taken out. */
/* logs the client out and back in under the same name, the way a player quitting and rejoining does. 1 when the
 * new connection reached play. */
static int fc_reconnect(FakeClient *fc, int local, const char *name) {
    char err[256] = "";
    net_conn_close(&fc->conn);
    tick_server(4);
    for (int i = 0; i < 96; i++) stack_free(&fc->win_items[i]);
    stack_free(&fc->set_slot_item);
    memset(fc, 0, sizeof *fc);
    if (local) {
        if (server_accept_local(&fc->conn, err, sizeof err) != 0) return 0;
    } else {
        NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
        if (s == NET_INVALID_SOCKET) return 0;
        net_sock_set_blocking(s, 0);
        net_conn_init(&fc->conn, s);
        fc->conn.compression = -1;
    }
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, g_server.port);
    pw_varint(&hs, 2);
    fc_send(fc, 0x00, &hs);
    Buf st = {0};
    pw_string(&st, name);
    fc_send(fc, 0x00, &st);
    /* a socket is read on the server's network thread: wait for the login in wall time as well as in ticks */
    for (int i = 0; i < 400 && !fc->in_play; i++) { fc_pump(fc, 1); if (!local) net_sleep_ms(5); }
    fc_pump(fc, local ? 60 : 20);
    if (!fc->in_play) return 0;
    Buf cb = {0};
    pw_varint(&cb, fc->teleport_id);
    fc_send(fc, CP_CONFIRM_TELEPORT, &cb);
    fc_pump(fc, 10);
    return 1;
}

static void test_play(int local) {
    char dir[1024];
    snprintf(dir, sizeof dir, "build/tmp/servertest%s", local ? "_local" : "");
    /* a flat world: generation is cheap, so the chunk map can be exercised without a long test */
    WorldSettings ws = {0};
    ws.seed = 1234;
    ws.game_type = 1;             /* creative, so digging is instant (PlayerInteractionManager) */
    ws.allow_commands = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    /* a fresh world every run: a leftover would change what the first login sees, and the items an earlier run
     * threw or dropped are saved with their chunks - the served player, which picks items up, would walk into them */
    dir_delete_tree(dir);                     /* nothing to remove is fine */
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");

    char err[256];
    /* single player is this: the integrated server opens the world and owns it, and every player - the host
     * included - comes in over a connection (server.h). */
    CHECK(server_start_split(&g_test_game, dir, "servertest", &ws, err, sizeof err) == 0, "server_start_split");
    if (!server_is_running()) return;
    World *w = sv_world(0);
    CHECK(w != NULL, "the server owns the overworld");
    if (!w) { server_stop(); return; }
    w->read_only = 1;             /* never write into the test tree from the server's autosave */
    sv_chunkmap_set_view(w, 3);   /* the smallest view distance vanilla allows: 7x7 chunks */
    if (!local) {
        CHECK(server_publish_split(0, err, sizeof err) == 0, "shareToLAN bound the listening socket");
        if (!g_server.listener) { server_stop(); return; }
    }

    /* the host: an ordinary pipe client, which is what single player is now.  Its packets are drained but not
     * inspected; it is here so the tracking checks below have a second player to see. */
    FakeClient hostc;
    memset(&hostc, 0, sizeof hostc);
    CHECK(server_accept_local(&hostc.conn, err, sizeof err) == 0, "the host's loopback connection");
    g_extra_conn = &hostc.conn;
    {
        Buf hhs = {0};
        pw_varint(&hhs, 340);
        pw_string(&hhs, "127.0.0.1");
        pw_i16(&hhs, 0);
        pw_varint(&hhs, 2);
        fc_send(&hostc, 0x00, &hhs);
        Buf hstart = {0};
        pw_string(&hstart, "Host");
        fc_send(&hostc, 0x00, &hstart);
    }
    for (int i = 0; i < 40; i++) { tick_server(1); drain_extra(); }
    ServerPlayer *host = sv_player_by_name("Host");
    CHECK(host != NULL, "the host joined over the pipe");
    if (!host) { server_stop(); return; }

    FakeClient fc;
    memset(&fc, 0, sizeof fc);
    if (local) {
        CHECK(server_accept_local(&fc.conn, err, sizeof err) == 0, "server_accept_local");
        CHECK(net_conn_is_pipe(&fc.conn), "the client end is a pipe");
        CHECK(fc.conn.sock == NET_INVALID_SOCKET, "the loopback client holds no socket");
        CHECK(g_server.conn_count == 2, "the server end joined the connection list beside the host's");
        if (!net_conn_is_pipe(&fc.conn)) { server_stop(); return; }
    } else {
        NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
        CHECK(s != NET_INVALID_SOCKET, "client connected");
        if (s == NET_INVALID_SOCKET) { server_stop(); return; }
        net_sock_set_blocking(s, 0);
        net_conn_init(&fc.conn, s);
        fc.conn.compression = -1;
    }

    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, g_server.port);
    pw_varint(&hs, 2);
    fc_send(&fc, 0x00, &hs);
    Buf start = {0};
    pw_string(&start, "Tester");
    fc_send(&fc, 0x00, &start);

    fc_wait(&fc, &fc.in_play, 1, 40);
    CHECK(fc.in_play, "SPacketLoginSuccess received");
    /* NetHandlerLoginServer.tryAcceptPlayer skips SPacketEnableCompression on a local channel */
    CHECK(fc.conn.compression == (local ? -1 : 256), "compression threshold enabled iff the connection is a socket");
    CHECK(g_server.player_count == 2, "the player joined the player list beside the host");
    ServerPlayer *sp = sv_player_by_name("Tester");
    CHECK(sp != NULL, "the player is findable by name");
    {   /* there is no host player without a connection any more: everybody comes in over one */
        int connless = 0;
        for (int i = 0; i < g_server.player_count; i++) connless += g_server.players[i]->c == NULL;
        CHECK(connless == 0, "every player in the list has a connection of its own");
    }
    if (!fc.in_play || !sp) { server_stop(); return; }

    /* PlayerList.initializeConnectionToPlayer's order */
    CHECK(fc.id_count >= 5 && fc.ids[0] == SP_JOIN_GAME, "JoinGame first");
    CHECK(fc.id_count >= 5 && fc.ids[1] == SP_CUSTOM_PAYLOAD, "MC|Brand second");
    CHECK(fc.id_count >= 5 && fc.ids[2] == SP_SERVER_DIFFICULTY, "ServerDifficulty third");
    CHECK(fc.id_count >= 5 && fc.ids[3] == SP_PLAYER_ABILITIES, "PlayerAbilities fourth");
    CHECK(fc.id_count >= 5 && fc.ids[4] == SP_HELD_ITEM_CHANGE, "HeldItemChange fifth");
    CHECK(fc.join_eid == sp->p->e.id, "JoinGame carries the server entity id");
    CHECK(fc.join_gamemode == 1, "JoinGame carries the game mode");
    CHECK(fc.join_dim == 0, "JoinGame carries the dimension");
    CHECK(fc_saw(&fc, SP_ENTITY_STATUS) > 0, "permission level sent");
    CHECK(fc_saw(&fc, SP_PLAYER_LIST_ITEM) > 0, "player list item sent");
    CHECK(fc_saw(&fc, SP_WORLD_BORDER) > fc_saw(&fc, SP_PLAYER_POS_LOOK), "world border after the position");
    CHECK(fc_saw(&fc, SP_TIME_UPDATE) > 0, "time update sent");
    CHECK(fc_saw(&fc, SP_SPAWN_POSITION) > 0, "spawn position sent");
    CHECK(fc.window_items_slots == 46, "the inventory window went out with 46 slots");
    CHECK(fc.have_pos, "SPacketPlayerPosLook sent");
    CHECK(fc_saw(&fc, SP_UPDATE_HEALTH) > 0, "health sent by the first player tick");

    /* the teleport handshake, then the chunk the player stands in */
    Buf cb = {0};
    pw_varint(&cb, fc.teleport_id);
    fc_send(&fc, CP_CONFIRM_TELEPORT, &cb);
    fc_pump(&fc, 120);
    int pcx = (int)floor(fc.pos[0]) >> 4, pcz = (int)floor(fc.pos[2]) >> 4;
    CHECK(fc.chunk_count > 0, "chunks streamed");
    CHECK(fc_has_chunk(&fc, pcx, pcz), "the player's own chunk arrived");
    CHECK(fc.chunk_count == 49, "a view radius of 3 is 7x7 chunks");
    CHECK(!sp->has_target, "the teleport was confirmed");

    /* movement: the client's position becomes the server's. Nine blocks a packet: far enough to pass
     * PlayerChunkMap.updateMovingPlayer's 64-square threshold, short enough for the speed check (81 < 100). */
    int before = fc.chunk_count;
    double nx = fc.pos[0], nz = fc.pos[2];
    for (int step = 0; step < 3; step++) {
        nx += 9.0;
        Buf mv = {0};
        pw_f64(&mv, nx);
        pw_f64(&mv, fc.pos[1]);
        pw_f64(&mv, nz);
        pw_f32(&mv, 90.0f);
        pw_f32(&mv, 0.0f);
        pw_u8(&mv, 1);
        fc_send(&fc, CP_PLAYER_POSITION_ROTATION, &mv);
        fc_pump(&fc, 20);
    }
    CHECK(fabs(sp->p->e.posX - nx) < 1.0e-6, "the server moved the player");
    CHECK(sp->p->e.rotationYaw == 90.0f, "the server took the rotation");
    CHECK(fc.chunk_count > before, "moving streamed new chunks");
    CHECK(fc.unloaded > 0, "moving unloaded the chunks left behind");

    /* the superflat world spawns slimes, and one that wanders over kills the Tester the inventory, crafting and
     * advancement checks below need alive (it did, once): no monster spawns until the bow section turns it back on,
     * and none is left from before */
    commands_execute_console_in(g_server.g, w, "gamerule doMobSpawning false");
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *m = world_entity_at(w, i);
        if (m->type && m->type->category == CAT_MONSTER) m->isDead = 1;
    }

    /* chat */
    Buf ch = {0};
    pw_string(&ch, "hello server");
    fc_send(&fc, CP_CHAT, &ch);
    fc_pump(&fc, 5);
    CHECK(strstr(fc.last_chat, "hello server") != NULL, "chat came back");
    CHECK(strstr(fc.last_chat, "Tester") != NULL, "chat carries the sender");
    CHECK(strstr(fc.last_chat, "chat.type.text") != NULL, "chat is a TextComponentTranslation");
    CHECK(strstr(g_extra_chat, "hello server") != NULL, "and reached the other player too");

    /* CommandBroadcast: PlayerList.sendMessage, so /say reaches every player, not only the sender; and the
     * sender's own name, not the local session's (EntityPlayerMP.getName is its GameProfile's). Neither test
     * player is the server owner, so give both the permission "Open to LAN with cheats" would. */
    g_server.commands_allowed_for_all = 1;
    sv_update_permission_level(sp);
    if (host) sv_update_permission_level(host);
    fc.last_chat[0] = 0;
    g_extra_chat[0] = 0;
    {
        Buf sy = {0};
        pw_string(&sy, "/say SAYS-HELLO");
        fc_send(&fc, CP_CHAT, &sy);
    }
    fc_pump(&fc, 5);
    CHECK(strstr(fc.last_chat, "SAYS-HELLO") != NULL, "/say came back to the sender");
    CHECK(strstr(g_extra_chat, "SAYS-HELLO") != NULL, "/say reached the other player");
    CHECK(strstr(fc.last_chat, "Tester") != NULL, "/say names the player who typed it");
    /* CommandMessageRaw: Entity.sendMessage on the player the command names, and on nobody else */
    fc.last_chat[0] = 0;
    g_extra_chat[0] = 0;
    int chats_before_raw = g_extra_chats;
    {
        Buf tr = {0};
        pw_string(&tr, "/tellraw Host {\"text\":\"RAW-FOR-HOST\"}");
        fc_send(&fc, CP_CHAT, &tr);
    }
    fc_pump(&fc, 5);
    CHECK(strstr(g_extra_chat, "RAW-FOR-HOST") != NULL, "/tellraw reached the player it names");
    CHECK(g_extra_chats == chats_before_raw + 1, "as exactly one SPacketChat");
    CHECK(strstr(fc.last_chat, "RAW-FOR-HOST") == NULL, "and not the sender");
    g_server.commands_allowed_for_all = 0;
    sv_update_permission_level(sp);
    if (host) sv_update_permission_level(host);

    /* --exec / script "cmd" (server_exec_as_owner): run as the owner at level 4 even where the world allows no
     * commands, and the owner's own level is put back */
    if (host) {
        char owner_was[sizeof g_server.owner];
        snprintf(owner_was, sizeof owner_was, "%s", g_server.owner);
        snprintf(g_server.owner, sizeof g_server.owner, "%s", host->name);
        World *w0 = sv_world(0);
        int allow = w0->info.allow_commands;
        w0->info.allow_commands = 0;
        sv_update_permission_level(host);
        int level_before = host->perm_level;
        int diamonds = 0;
        for (int i = 0; i < 36; i++) if (host->p->main[i].id == 264) diamonds += host->p->main[i].count;
        server_exec_as_owner("give Host minecraft:diamond 2");
        fc_pump(&fc, 2);
        int after = 0;
        for (int i = 0; i < 36; i++) if (host->p->main[i].id == 264) after += host->p->main[i].count;
        CHECK(after == diamonds + 2, "an --exec command runs as the owner with operator permission (no cheats)");
        CHECK(host->perm_level == level_before, "and the owner's own permission level is back afterwards");
        w0->info.allow_commands = allow;
        snprintf(g_server.owner, sizeof g_server.owner, "%s", owner_was);
        sv_update_permission_level(host);
    }

    /* breaking a block: creative destroys it on START_DESTROY_BLOCK */
    int bx = (int)floor(sp->p->e.posX), bz = (int)floor(sp->p->e.posZ);
    int by = world_get_height(w, bx, bz) - 1;
    CHECK(!world_is_air(w, bx, by, bz), "there is a block to break");
    fc.watch_block = 1; fc.watch_bx = bx; fc.watch_by = by; fc.watch_bz = bz;
    fc.block_changes = 0;
    fc.watch_2001 = 0;
    Buf dig = {0};
    pw_varint(&dig, DIG_START);
    pw_position(&dig, bx, by, bz);
    pw_u8(&dig, 1);
    fc_send(&fc, CP_PLAYER_DIGGING, &dig);
    fc_wait(&fc, &fc.block_changes, 1, 5);
    CHECK(world_is_air(w, bx, by, bz), "the server broke the block");
    CHECK(fc.block_changes > 0, "SPacketBlockChange came back");
    /* PlayerInteractionManager.tryHarvestBlock: world.playEvent(player, 2001, ...) - the break sound and particles
     * reach every player within 64 blocks EXCEPT the one who broke it, whose client already played them itself
     * (sending it back is how every block came to break with its sound twice) */
    /* (counted at the dug position: a 2001 from anything else breaking a block in range - the superflat world's
     * mobs, a falling block - is not this one) */
    CHECK(fc.watch_2001 == 0, "no SPacketEffect 2001 to the player who broke the block");
    CHECK(fc.last_block_x == bx && fc.last_block_y == by && fc.last_block_z == bz, "block change at the dug position");
    CHECK(fc.last_block_state == 0, "block change says air");

    /* the host sets a block: the watcher is told */
    fc.block_changes = 0;
    world_set_state(w, bx, by, bz, block_state_from_legacy(1, 0), 3);
    fc_wait(&fc, &fc.block_changes, 1, 5);
    CHECK(fc.block_changes > 0, "a world edit reaches the watcher");
    CHECK(fc.last_block_state == (1 << 4), "the state id is id << 4 | meta");
    fc.watch_block = 0;

    /* ============================================================ particles
     * ServerWorldEventHandler.spawnParticle is empty: a WorldServer's World.spawnParticle sends nothing at all (each
     * client spawns those particles from its own world). WorldServer.spawnParticle(type, x, y, z, count, dx, dy, dz,
     * speed, args) sends one SPacketParticles, floats and count as given, to each player of the world whose
     * getPosition() - BlockPos(posX, posY + 0.5, posZ) - is within distanceSq 1024 of the point. */
    {
        Entity *pe = &sp->p->e;
        double bxp = (double)floor_i(pe->posX), byp = (double)floor_i(pe->posY + 0.5), bzp = (double)floor_i(pe->posZ);
        fc_pump(&fc, 2);
        fc.particles = 0;
        world_spawn_particle(w, PT_FLAME, pe->posX, pe->posY + 1.0, pe->posZ, 0.0, 0.0, 0.0, 0);
        world_spawn_particle(w, PT_HEART | PT_FLAG_LONG_DISTANCE, pe->posX, pe->posY + 1.0, pe->posZ, 0.1, 0.0, 0.1, 0);
        fc_pump(&fc, 3);
        CHECK(fc.particles == 0, "particles: a server world's World.spawnParticle sends nothing");

        fc.particles = 0;
        world_server_particles(w, PT_DAMAGE_INDICATOR, pe->posX + 0.25, pe->posY + 0.9, pe->posZ - 0.75, 7, 0.1, 0.0, 0.1, 0.2, 0);
        fc_wait(&fc, &fc.particles, 1, 2);
        CHECK(fc.particles == 1, "particles: WorldServer.spawnParticle sends one SPacketParticles");
        CHECK(fc.last_particle_type == PT_DAMAGE_INDICATOR && !fc.pt_long && fc.pt_count == 7 && fc.pt_nargs == 0,
              "particles: type, longDistance false and the count, unexpanded");
        CHECK(fc.pt_pos[0] == (float)(pe->posX + 0.25) && fc.pt_pos[1] == (float)(pe->posY + 0.9) && fc.pt_pos[2] == (float)(pe->posZ - 0.75),
              "particles: the position as floats");
        CHECK(fc.pt_off[0] == 0.1f && fc.pt_off[1] == 0.0f && fc.pt_off[2] == 0.1f && fc.pt_speed == 0.2f,
              "particles: the offsets and the speed as floats");

        /* ITEM_CRACK's two arguments (item id, metadata), BLOCK_DUST's one (the state id) */
        fc.particles = 0;
        world_server_particles(w, PT_ITEM_CRACK, pe->posX, pe->posY, pe->posZ, 0, 0.5, 0.25, 0.5, 1.0, 373 | (8197 << 16));
        fc_wait(&fc, &fc.particles, 1, 2);
        CHECK(fc.particles == 1 && fc.last_particle_type == PT_ITEM_CRACK && fc.pt_count == 0 && fc.pt_nargs == 2 &&
              fc.pt_args[0] == 373 && fc.pt_args[1] == 8197, "particles: ITEM_CRACK carries the item id and the metadata");
        fc.particles = 0;
        world_server_particles(w, PT_BLOCK_DUST, pe->posX, pe->posY, pe->posZ, 30, 0.0, 0.0, 0.0, (double)0.15f, 2 | (1 << 12));
        fc_wait(&fc, &fc.particles, 1, 2);
        CHECK(fc.particles == 1 && fc.last_particle_type == PT_BLOCK_DUST && fc.pt_count == 30 && fc.pt_nargs == 1 &&
              fc.pt_args[0] == (2 | (1 << 12)) && fc.pt_speed == 0.15f, "particles: BLOCK_DUST carries the state id");

        /* the reach: from the block position, distanceSq <= 1024 - 32 blocks exactly still gets it, a hair more not */
        fc.particles = 0;
        world_server_particles(w, PT_CRIT, bxp + 32.0, byp, bzp, 1, 0.0, 0.0, 0.0, 0.0, 0);
        fc_wait(&fc, &fc.particles, 1, 2);
        CHECK(fc.particles == 1, "particles: 32 blocks from the player's block position is in reach");
        fc.particles = 0;
        world_server_particles(w, PT_CRIT, bxp + 32.01, byp, bzp, 1, 0.0, 0.0, 0.0, 0.0, 0);
        world_server_particles(w, PT_CRIT, bxp, byp - 40.0, bzp, 1, 0.0, 0.0, 0.0, 0.0, 0);
        fc_pump(&fc, 3);
        CHECK(fc.particles == 0, "particles: further than 32 blocks gets nothing");
    }

    /* ============================================================ survival digging (PlayerInteractionManager)
     * The stone under the player's feet, dug by hand: 1 / 1.5 / 100 of the block per tick, 150 ticks in all. The
     * host is the other player: it is told how far the digging has got with SPacketBlockBreakAnim (breaker = the
     * digging player's entity id), the cracks go away on ABORT, a STOP that comes before 70 % of the work leaves
     * the block standing until the server has counted the rest itself, and a STOP for another block does nothing. */
    {
        sv_player_set_game_type(sp, 0);
        /* the host watches from two blocks away (ServerWorldEventHandler sends to players closer than 32) */
        entity_net_set_position_and_rotation(&host->p->e, sp->p->e.posX + 2.0, sp->p->e.posY, sp->p->e.posZ, 0.0f, 0.0f);
        fc_pump(&fc, 2);
        g_extra_breaks = 0;
        int own_before = fc.break_anims;
        Buf d1 = {0};
        pw_varint(&d1, DIG_START);
        pw_position(&d1, bx, by, bz);
        pw_u8(&d1, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &d1);
        fc_pump(&fc, 2);
        CHECK(g_extra_breaks >= 1, "START_DESTROY_BLOCK in survival: the other player gets SPacketBlockBreakAnim");
        CHECK(g_extra_break_eid == sp->p->e.id, "naming the digging player as the breaker");
        CHECK(g_extra_break_x == bx && g_extra_break_y == by && g_extra_break_z == bz, "at the block being dug");
        CHECK(g_extra_break_progress == 0, "starting at stage 0");
        CHECK(!world_is_air(w, bx, by, bz), "and the block is still there");
        fc_pump(&fc, 40);
        /* (int)(f * 10) with f = 1/150 * (n + 1): stage 2 after 30 ticks, 2 still at 44 */
        CHECK(g_extra_break_progress >= 2 && g_extra_break_progress <= 3, "updateBlockRemoving moved the stage on");
        int sends = g_extra_breaks;
        fc_pump(&fc, 3);
        CHECK(g_extra_breaks - sends <= 1, "only a changed stage is sent");
        Buf d2 = {0};
        pw_varint(&d2, DIG_ABORT);
        pw_position(&d2, bx, by, bz);
        pw_u8(&d2, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &d2);
        fc_pump(&fc, 2);
        CHECK(g_extra_break_progress == 255, "ABORT_DESTROY_BLOCK sends -1 (255 on the wire): the cracks go");
        CHECK(!world_is_air(w, bx, by, bz), "an aborted dig leaves the block");
        int after_abort = g_extra_breaks;
        fc_pump(&fc, 5);
        CHECK(g_extra_breaks == after_abort, "nothing more is sent after an abort");
        CHECK(fc.break_anims == own_before, "the digging player is never sent its own progress");

        /* STOP straight after START: far from 70 %, so the server keeps counting (receivedFinishDiggingPacket) */
        Buf d3 = {0};
        pw_varint(&d3, DIG_START);
        pw_position(&d3, bx, by, bz);
        pw_u8(&d3, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &d3);
        Buf d4 = {0};
        pw_varint(&d4, DIG_STOP);
        pw_position(&d4, bx + 1, by, bz);       /* the wrong block: blockRemoving ignores it */
        pw_u8(&d4, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &d4);
        Buf d5 = {0};
        pw_varint(&d5, DIG_STOP);
        pw_position(&d5, bx, by, bz);
        pw_u8(&d5, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &d5);
        fc_pump(&fc, 3);
        CHECK(!world_is_air(w, bx + 1, by, bz), "STOP_DESTROY_BLOCK for a block nobody was digging breaks nothing");
        CHECK(!world_is_air(w, bx, by, bz), "a STOP before 70 % of the digging time does not break the block yet");
        fc_pump(&fc, 160);
        CHECK(world_is_air(w, bx, by, bz), "the server broke it itself once the full time had passed");
        CHECK(g_extra_break_progress >= 9 && g_extra_break_progress < 255, "the stages kept coming up to the last one");
        world_set_state(w, bx, by, bz, block_state_from_legacy(1, 0), 3);
        sv_player_set_game_type(sp, 1);
        fc_pump(&fc, 2);
    }
    /* a zombie's door breaking (EntityAIBreakDoor -> World.sendBlockBreakProgress) on a server world goes out the
     * same way, to everybody within 32 blocks */
    {
        g_extra_breaks = 0;
        void world_send_block_break_progress(World *w, int breaker, int x, int y, int z, int progress);
        world_send_block_break_progress(w, 4242, bx, by + 1, bz, 7);
        fc_pump(&fc, 1);
        CHECK(g_extra_breaks == 1 && g_extra_break_eid == 4242 && g_extra_break_progress == 7,
              "a mob's block break progress reaches the other players");
        CHECK(fc.break_anims >= 1 && fc.break_anim_eid == 4242, "and the player beside it");
    }

    /* ============================================================ entity tracking (server_track.c)
     * The host's own EntityPlayerMP is in the world, so the joining player is told about it, and a mob spawned in
     * the chunk the player is standing in arrives as SPacketSpawnMob with its metadata behind it. */
    CHECK(fc.spawn_players >= 1, "the host player was spawned for the joining player");
    CHECK(fc.spawn_player_eid == host->p->e.id, "SPacketSpawnPlayer carries the host's entity id");

    double mx = sp->p->e.posX + 2.0, my = sp->p->e.posY, mz = sp->p->e.posZ;
    Entity *pig = world_spawn_mob_at(w, "pig", mx, my, mz);
    CHECK(pig != NULL, "a pig was spawned next to the player");
    fc.watch_eid = pig ? pig->id : 0;
    fc.spawn_mobs = 0;
    fc_wait(&fc, &fc.spawn_mobs, 1, 6);
    CHECK(fc.spawn_mobs == 1, "SPacketSpawnMob for the pig");
    CHECK(pig && fc.spawn_mob_eid == pig->id, "the spawn packet carries the pig entity id");
    CHECK(pig && pig->type && fc.spawn_mob_type == pig->type->legacy_id, "the spawn packet carries the EntityList id");
    CHECK(fabs(fc.spawn_mob_pos[0] - mx) < 1.0e-6, "the spawn packet carries the position");
    CHECK(fc.spawn_mob_meta_bytes > 1, "the spawn packet carries the EntityDataManager entries");
    CHECK(fc.properties > 0, "SPacketEntityProperties followed the spawn (the watched attributes)");
    fc.watch_eid = 0;

    /* moving it a little is a relative move; moving it far is a teleport */
    fc.rel_moves = fc.look_moves = fc.teleports = fc.head_looks = 0;
    if (pig) entity_set_position(pig, mx + 0.5, my, mz);
    /* the head is held at 90 across the pump rather than set once: EntityLookHelper turns it back towards the body
     * every tick and the tracker only samples it every third one (EntityTrackerEntry's updateFrequency), so a
     * single write can be undone before it is ever seen. The pig's AI is switched off for this stretch as well -
     * with it on, whether a sample lands on a tick the helper has not already reverted depends on the wander
     * target the world RNG happened to roll, which made this check fail about one run in five. */
    int had_ai = pig && entity_living(pig) ? !entity_living(pig)->no_ai : 0;
    if (pig && entity_living(pig)) entity_living(pig)->no_ai = 1;
    /* The tracker samples the head every third tick (updateFrequency), and how much of a tick its sampling
     * pass gets through is wall-clock bounded further up, so eight ticks is the usual case and not a
     * guarantee: under load this still missed about one run in forty. Hold the head and keep pumping until
     * the sample lands. */
    /* A quarter turn from wherever the head already is, rather than a fixed 90 degrees. The tracker sends
     * SPacketEntityHeadLook when the packed angle differs from the one it last sent (server_track.c), and
     * the one it last sent is the pig's spawn yaw, which is random: a fixed target collides with it now and
     * then and then nothing is ever sent. A quarter turn is 64 of the 256 packed units, so it always differs. */
    float head_target = pig ? pig->rotationYawHead + 90.0f : 0.0f;
    for (int i = 0; i < 8 || (fc.head_looks == 0 && i < 200); i++) {
        if (pig) pig->rotationYawHead = head_target;
        fc_pump(&fc, 1);
    }
    if (had_ai && pig && entity_living(pig)) entity_living(pig)->no_ai = 0;
    CHECK(fc.rel_moves + fc.look_moves > 0, "moving the pig sent a relative move packet");
    CHECK(fc.head_looks > 0, "turning its head sent SPacketEntityHeadLook");
    fc.teleports = 0;
    if (pig) entity_set_position(pig, mx + 20.0, my, mz);
    fc_wait(&fc, &fc.teleports, 1, 8);
    CHECK(fc.teleports > 0, "a move of more than 8 blocks became SPacketEntityTeleport");

    /* a changed watched value is one dirty DataParameter, not the whole set */
    fc.metadata_updates = 0;
    if (pig) pig->health = 5.0f;
    fc_wait(&fc, &fc.metadata_updates, 1, 6);
    CHECK(fc.metadata_updates > 0, "changing the health sent SPacketEntityMetadata");

    /* an item entity is an object spawn (type 2), and picking it up is SPacketCollectItem */
    ItemStack drop = stack_make(1, 3, 0);            /* three stone */
    Entity *item = entity_spawn_item(w, sp->p->e.posX, sp->p->e.posY, sp->p->e.posZ, drop);
    CHECK(item != NULL, "an item entity was spawned");
    fc.spawn_objects = 0;
    fc_wait(&fc, &fc.spawn_objects, 1, 6);
    CHECK(fc.spawn_objects >= 1, "SPacketSpawnObject for the item entity");
    CHECK(item && fc.spawn_obj_eid == item->id, "the object spawn carries the item entity id");
    CHECK(fc.spawn_obj_type == 2, "EntityItem is object type 2");
    CHECK(fc.spawn_obj_data == 1, "EntityItem object data is 1, so the client reads the velocity");
    int item_id = item ? item->id : 0;
    fc.collects = 0;
    fc.destroyed_n = 0;
    if (item) {
        entity_on_item_pickup(&host->p->e, item, 3);
        entity_set_dead(item);
        world_remove_dead_entities(w);
    }
    fc_wait(&fc, &fc.collects, 1, 6);
    CHECK(fc.collects == 1, "SPacketCollectItem when the item was picked up");
    CHECK(fc.collect_item == item_id, "the collect packet names the item entity");
    CHECK(fc.collect_amount == 3, "the collect packet carries the amount");
    CHECK(fc_was_destroyed(&fc, item_id), "the item entity was destroyed afterwards");

    /* leaving the tracking range destroys the entity on the client (batched per player) */
    fc.destroyed_n = 0;
    int pig_id = pig ? pig->id : 0;
    if (pig) entity_set_position(pig, sp->p->e.posX + 400.0, my, mz);
    fc_pump(&fc, 8);
    CHECK(fc_was_destroyed(&fc, pig_id), "walking out of range sent SPacketDestroyEntities");

    /* ============================================================ windows (server_window.c) */
    int cx = (int)floor(sp->p->e.posX) + 2, cz = (int)floor(sp->p->e.posZ);
    int cy = world_get_height(w, cx, cz);
    world_set_state(w, cx, cy, cz, block_state_from_legacy(54, 2), 3);     /* a chest facing north */
    world_set_state(w, cx, cy + 1, cz, block_state_from_legacy(0, 0), 3);  /* nothing on top of it */
    Nbt *chest = tile_get_or_create(w, cx, cy, cz);
    CHECK(chest != NULL, "the chest has a tile entity");
    {
        ItemStack contents[27];
        memset(contents, 0, sizeof contents);
        contents[0] = stack_make(1, 5, 0);              /* five stone in the first slot */
        tile_items_save(w, chest, contents, 27);
        for (int i = 0; i < 27; i++) stack_free(&contents[i]);
    }
    fc_pump(&fc, 4);
    fc.window_opens = 0;
    fc.win_items_packets = 0;
    Buf use = {0};
    pw_position(&use, cx, cy, cz);
    pw_varint(&use, 1);              /* face up */
    pw_varint(&use, 0);              /* main hand */
    pw_f32(&use, 0.5f); pw_f32(&use, 1.0f); pw_f32(&use, 0.5f);
    fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &use);
    fc_wait(&fc, &fc.window_opens, 1, 6);
    CHECK(fc.window_opens == 1, "right-clicking the chest sent SPacketOpenWindow");
    CHECK(!strcmp(fc.window_type, "minecraft:chest"), "the window type is minecraft:chest");
    CHECK(fc.window_slots == 27, "a single chest is 27 slots");
    CHECK(fc.window_open_id >= 1 && fc.window_open_id <= 100, "the window id is in the 1..100 range");
    CHECK(fc.win_items_packets >= 1, "SPacketWindowItems followed it");
    CHECK(fc.win_items_count == 63, "the window is 27 chest slots + 36 player slots");
    CHECK(fc.win_items[0].id == 1 && fc.win_items[0].count == 5, "slot 0 holds the five stone of the chest");
    CHECK(sv_window_id(sp) == fc.window_open_id, "the server agrees about the window id");
    int win = fc.window_open_id;

    /* PICKUP: take the whole stack onto the cursor, then put it in an inventory slot */
    ItemStack claimed = stack_make(1, 5, 0);
    fc.tx_count = 0;
    fc_click(&fc, win, 0, 0, 0, 1, &claimed);          /* ClickType.PICKUP, left button */
    stack_free(&claimed);
    fc_wait(&fc, &fc.tx_count, 1, 4);
    CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "the click was confirmed (SPacketConfirmTransaction accepted)");
    CHECK(fc.tx_action == 1 && fc.tx_window == win, "the confirmation echoes the window and action number");
    CHECK(sp->p->cursor.id == 1 && sp->p->cursor.count == 5, "the stack is on the cursor of the server player");
    ItemStack empty = stack_make(0, 0, 0);
    fc_click(&fc, win, 30, 0, 0, 2, &empty);           /* an empty slot of the player inventory */
    fc_wait(&fc, &fc.tx_accepted, 1, 4);
    CHECK(fc.tx_accepted == 1, "the second click was confirmed");
    CHECK(stack_empty(&sp->p->cursor), "the cursor is empty again");

    /* the chest tile entity was written back */
    {
        ItemStack back[27];
        memset(back, 0, sizeof back);
        tile_items_load(tile_get(w, cx, cy, cz), back, 27);
        CHECK(stack_empty(&back[0]), "the chest slot is empty in the tile entity NBT");
        for (int i = 0; i < 27; i++) stack_free(&back[i]);
    }

    /* QUICK_MOVE (shift-click) moves it back into the chest */
    int inv_slot = -1;
    for (int i = 0; i < 36; i++) if (sp->p->main[i].id == 1) { inv_slot = i; break; }
    CHECK(inv_slot >= 0, "the stone is somewhere in the inventory");
    if (inv_slot >= 0) {
        int cslot = inv_slot < 9 ? 27 + 27 + inv_slot : 27 + (inv_slot - 9);
        fc_click(&fc, win, cslot, 0, 1, 3, &empty);    /* ClickType.QUICK_MOVE */
        fc_wait(&fc, &fc.tx_accepted, 1, 4);
        CHECK(fc.tx_accepted == 1, "the shift-click was confirmed");
        ItemStack back[27];
        memset(back, 0, sizeof back);
        tile_items_load(tile_get(w, cx, cy, cz), back, 27);
        CHECK(back[0].id == 1 && back[0].count == 5, "shift-click moved the stack back into the chest");
        for (int i = 0; i < 27; i++) stack_free(&back[i]);
    }

    /* CLONE (creative middle click) fills the cursor with a full stack */
    fc_click(&fc, win, 0, 2, 3 /* CT_CLONE */, 4, &empty);
    fc_pump(&fc, 4);
    CHECK(sp->p->cursor.id == 1 && sp->p->cursor.count == 64, "CLONE put a full stack on the cursor");

    /* QUICK_CRAFT: start (button 0), add two slots (button 1), end (button 2) */
    fc_click(&fc, win, -999, 0, 5, 5, &empty);        /* start left drag */
    fc_click(&fc, win, 1, 1, 5, 6, &empty);
    fc_click(&fc, win, 2, 1, 5, 7, &empty);
    fc_click(&fc, win, -999, 2, 5, 8, &empty);        /* end */
    fc_pump(&fc, 4);
    {
        ItemStack back[27];
        memset(back, 0, sizeof back);
        tile_items_load(tile_get(w, cx, cy, cz), back, 27);
        CHECK(back[1].id == 1 && back[2].id == 1, "the drag spread the cursor stack over the two slots");
        CHECK(back[1].count == 32 && back[2].count == 32, "an even split of 64 over two slots");
        for (int i = 0; i < 27; i++) stack_free(&back[i]);
    }
    CHECK(stack_empty(&sp->p->cursor), "the drag consumed the cursor stack");

    /* SWAP with a hotbar slot, and THROW */
    fc_click(&fc, win, 1, 0, 2 /* CT_SWAP */, 9, &empty);
    fc_pump(&fc, 4);
    CHECK(sp->p->main[0].id == 1 && sp->p->main[0].count == 32, "SWAP moved the stack into hotbar slot 0");
    fc_click(&fc, win, 2, 1, 4 /* CT_THROW, whole stack */, 10, &empty);
    fc_pump(&fc, 4);
    {
        ItemStack back[27];
        memset(back, 0, sizeof back);
        tile_items_load(tile_get(w, cx, cy, cz), back, 27);
        CHECK(stack_empty(&back[2]), "THROW emptied the slot");
        for (int i = 0; i < 27; i++) stack_free(&back[i]);
    }

    /* a click whose claimed stack does not match is refused, and the window is re-sent until the client
     * answers with the same action number */
    fc.tx_count = 0;
    fc.win_items_packets = 0;
    ItemStack wrong = stack_make(264, 7, 0);          /* the client claims seven diamonds came off slot 0 */
    fc_click(&fc, win, 0, 0, 0, 11, &wrong);
    stack_free(&wrong);
    fc_wait(&fc, &fc.tx_count, 1, 4);
    CHECK(fc.tx_count == 1 && fc.tx_accepted == 0, "the mismatched click was refused");
    CHECK(fc.win_items_packets >= 1, "the whole window was re-sent after the refusal");
    fc.tx_count = 0;
    fc_click(&fc, win, 0, 0, 0, 12, &empty);
    fc_pump(&fc, 4);
    CHECK(fc.tx_count == 0, "clicks are ignored until the refused transaction is answered");
    Buf conf = {0};
    pw_u8(&conf, win);
    pw_i16(&conf, 11);
    pw_bool(&conf, 1);
    fc_send(&fc, CP_CONFIRM_TRANSACTION, &conf);
    fc_pump(&fc, 4);
    fc_click(&fc, win, 30, 0, 0, 13, &empty);
    fc_wait(&fc, &fc.tx_count, 1, 4);
    CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "after the answer the container accepts clicks again");

    /* a change made by somebody else shows up through detectAndSendChanges */
    fc.set_slots = 0;
    {
        ItemStack put[27];
        memset(put, 0, sizeof put);
        put[5] = stack_make(264, 2, 0);
        tile_items_save(w, tile_get_or_create(w, cx, cy, cz), put, 27);
        for (int i = 0; i < 27; i++) stack_free(&put[i]);
    }
    fc_wait(&fc, &fc.set_slots, 1, 4);
    CHECK(fc.set_slots > 0, "a tile entity edit reached the open window as SPacketSetSlot");

    /* closing it */
    Buf cw = {0};
    pw_u8(&cw, win);
    fc_send(&fc, CP_CLOSE_WINDOW, &cw);
    fc_pump(&fc, 4);
    CHECK(sv_window_id(sp) == 0, "the window closed: window 0 (the inventory) is current again");
    CHECK(sp->window == NULL, "the server dropped the container");

    /* ---- a pickup reaches the client in the tick it happens: EntityPlayerMP.onUpdate's detectAndSendChanges runs
     * after the world's entities, the pickups among them. When it ran before the worlds, a click that arrived
     * before the next tick got there first and its isChangingQuantityOnly pass recorded the picked-up stack as
     * sent: the client never heard of it, and used what it thought was in that slot while the server used the
     * pickup (an Eye of Ender that would not go into a frame, a placed block that vanished). ---- */
    {
        Player *pp = sp->p;
        int j = -1, other = -1;
        for (int i = 0; i < 36; i++) {
            if (!stack_empty(&pp->main[i]) && pp->main[i].id == 38) { stack_free(&pp->main[i]); memset(&pp->main[i], 0, sizeof pp->main[i]); }
        }
        for (int i = 0; i < 36; i++) if (stack_empty(&pp->main[i])) { if (j < 0) j = i; else if (other < 0) other = i; }
        CHECK(j >= 0 && other >= 0 && stack_empty(&pp->cursor), "two empty inventory slots and an empty cursor");
        fc_pump(&fc, 2);                              /* the emptied slots reach the client first */
        int cslot = j < 9 ? 36 + j : j, cother = other < 9 ? 36 + other : other;
        int host_mode = host->p->game_type;
        host->p->game_type = 3;                       /* a spectator picks nothing up: only the served player may */
        Entity *fl = entity_spawn_item(w, pp->e.posX, pp->e.posY, pp->e.posZ, stack_make(38, 1, 0));
        CHECK(fl != NULL, "a red flower item next to the player");
        if (fl) fl->pickupDelay = 0;
        fc.inv_slot_id[cslot] = -1;
        tick_server(1);                               /* picked up in this tick's entity update */
        CHECK(j >= 0 && pp->main[j].id == 38, "the server player picked the flower up into the first empty slot");
        ItemStack none = stack_make(0, 0, 0);
        fc.tx_count = 0;
        fc_click(&fc, 0, cother, 0, 0, 90, &none);    /* PICKUP on an empty slot, before the client has read a thing */
        fc_wait(&fc, &fc.tx_count, 1, 4);
        CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "the click on the inventory was accepted");
        CHECK(fc.inv_slot_id[cslot] == 38, "the client was sent the picked-up flower's slot (SPacketSetSlot, window 0)");
        host->p->game_type = host_mode;

        /* ---- closing the inventory: ContainerPlayer.onContainerClosed puts the 2x2 grid back
         * (clearContainer) and Container.onContainerClosed drops the cursor stack - which the client does too,
         * so a server that kept them had items the client no longer showed ---- */
        ItemStack flower = stack_make(38, 1, 0);
        fc_click(&fc, 0, cslot, 0, 0, 91, &flower);   /* the flower onto the cursor */
        fc_click(&fc, 0, 1, 0, 0, 92, &none);         /* into the crafting grid's first slot */
        fc_pump(&fc, 2);
        CHECK(j >= 0 && stack_empty(&pp->main[j]) && stack_empty(&pp->cursor), "the flower left the inventory for the grid");
        Buf ic = {0};
        pw_u8(&ic, 0);
        fc_send(&fc, CP_CLOSE_WINDOW, &ic);           /* CPacketCloseWindow(0): GuiInventory closed */
        fc_pump(&fc, 2);
        int back = -1;
        for (int i = 0; i < 36; i++) if (!stack_empty(&pp->main[i]) && pp->main[i].id == 38) back = i;
        CHECK(back >= 0, "closing the inventory put the crafting grid's flower back into the inventory");
        fc_click(&fc, 0, back < 9 ? 36 + back : back, 0, 0, 93, &flower);   /* onto the cursor again */
        fc_pump(&fc, 2);
        CHECK(pp->cursor.id == 38, "the flower is on the server player's cursor");
        Buf ic2 = {0};
        pw_u8(&ic2, 0);
        fc_send(&fc, CP_CLOSE_WINDOW, &ic2);
        fc_pump(&fc, 2);   /* two, as for the other closes: one tick can end before the packet is read (the
                            * dropped stack has a 40-tick pickup delay, so it is not picked up again meanwhile) */
        CHECK(stack_empty(&pp->cursor), "closing the inventory dropped the cursor stack");
        stack_free(&flower);
        int dropped = 0;   /* the dropped flower goes, or the player would pick it up again in the checks below */
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_ITEM && !e->isDead && e->item.id == 38) { entity_set_dead(e); dropped++; }
        }
        CHECK(dropped == 1, "the cursor's flower was dropped as an item entity");
        fc_pump(&fc, 2);

        /* ---- the 2x2 grid's result: ContainerPlayer.slotChangedCraftingGrid sends it as SPacketSetSlot every time the
         * grid changes - the client works none out itself - so a second batch the same as the first, after the
         * client's click took one, comes again ---- */
        int a = -1, b = -1;
        for (int i = 9; i < 36; i++) if (stack_empty(&pp->main[i])) { if (a < 0) a = i; else if (b < 0) b = i; }
        CHECK(a >= 0 && b >= 0, "two empty main inventory slots for the stone");
        if (a >= 0 && b >= 0) {
            int stone_before = 0;   /* the player has stone of its own from the checks above */
            for (int i = 0; i < 36; i++) if (pp->main[i].id == 1) stone_before += pp->main[i].count;
            pp->main[a] = stack_make(1, 2, 0);
            pp->main[b] = stack_make(1, 2, 0);
            fc_pump(&fc, 2);
            ItemStack two = stack_make(1, 2, 0), plate = stack_make(70, 1, 0);
            fc.inv_slot_id[0] = -1;
            fc_click(&fc, 0, a, 0, 0, 100, &two);       /* two stone onto the cursor */
            fc_click(&fc, 0, 1, 0, 0, 101, &none);      /* into the grid's top left */
            fc_click(&fc, 0, b, 0, 0, 102, &two);
            fc_click(&fc, 0, 2, 0, 0, 103, &none);      /* and its top right */
            fc_pump(&fc, 2);
            CHECK(fc.inv_slot_id[0] == 70, "the grid's result (a stone pressure plate) came as SPacketSetSlot(0, 0)");
            fc.inv_slot_id[0] = -1;
            fc_click(&fc, 0, 0, 0, 0, 104, &plate);    /* the result taken onto the cursor */
            fc_pump(&fc, 2);
            CHECK(pp->cursor.id == 70 && pp->cursor.count == 1, "the server crafted a pressure plate onto the cursor");
            CHECK(fc.inv_slot_id[0] == 70, "the same result for the grid's second batch was sent again");
            fc_click(&fc, 0, a, 0, 0, 105, &none);      /* the plate into the emptied slot */
            Buf ic3 = {0};
            pw_u8(&ic3, 0);
            fc_send(&fc, CP_CLOSE_WINDOW, &ic3);        /* the grid's stone goes back */
            fc_pump(&fc, 2);
            int stone_back = 0;
            for (int i = 0; i < 36; i++) if (pp->main[i].id == 1) stone_back += pp->main[i].count;
            CHECK(stone_back == stone_before + 2 && pp->main[a].id == 70, "closing returned the two stone left in the grid");
            stack_free(&pp->main[a]);
            memset(&pp->main[a], 0, sizeof pp->main[a]);
            for (int i = 35, left = 2; i >= 0 && left > 0; i--)   /* the two returned stone go again */
                while (pp->main[i].id == 1 && pp->main[i].count > 0 && left > 0) { pp->main[i].count--; left--; }
            for (int i = 0; i < 36; i++) if (pp->main[i].count <= 0) { stack_free(&pp->main[i]); memset(&pp->main[i], 0, sizeof pp->main[i]); }
            fc_pump(&fc, 2);
            stack_free(&two);
            stack_free(&plate);
        }
    }

    /* ============================================================ the creative inventory: CPacketCreativeInventoryAction
     * (NetHandlerPlayServer.processCreativeInventoryAction). GuiContainerCreative tells the server of every hotbar
     * change with it - a drag by its end event, which sends the whole hotbar - and drops with slot -1. A stack the
     * client showed in its hotbar but never sent was a block that vanished when placed (the server had nothing in
     * that hand), and a drop that the client also spawned was two items of which one could not be picked up. */
    {
        Player *pp = sp->p;
        CHECK(pp->game_type == 1, "creative: the served player is in creative mode");
        int hot = pp->current_item;
        int hslot = 36 + hot;
        ItemStack none = stack_make(0, 0, 0);
        for (int i = 0; i < 9; i++) fc_creative(&fc, 36 + i, &none);
        fc_pump(&fc, 2);
        ItemStack furnace = stack_make(61, 1, 0);
        fc_creative(&fc, hslot, &furnace);
        fc.inv_slot_id[hslot] = -1;
        fc_pump(&fc, 2);
        CHECK(pp->main[hot].id == 61 && pp->main[hot].count == 1, "creative: the slot packet put the furnace in the held hotbar slot");
        CHECK(fc.inv_slot_id[hslot] == 61, "creative: detectAndSendChanges echoed it (putStackInSlot leaves inventoryItemStacks behind)");

        /* the drag's packets in the order the creative screen sends them: each slot the drag passes over with its
         * old contents (empty), then the end event's nine hotbar slots with the item in */
        int other = (hot + 1) % 9;
        fc_creative(&fc, 36 + other, &none);
        for (int i = 0; i < 9; i++) fc_creative(&fc, 36 + i, i == hot || i == other ? &furnace : &none);
        fc_pump(&fc, 2);
        CHECK(pp->main[other].id == 61 && pp->main[hot].id == 61, "creative: the drag's end event filled the dragged-to slot");

        /* PacketBuffer.readItemStack: an unregistered id is ItemStack.EMPTY, which clears the slot; a count over 64
         * is refused and leaves it alone */
        ItemStack bogus = stack_make(31999, 1, 0);
        fc_creative(&fc, 36 + other, &bogus);
        fc_pump(&fc, 2);
        CHECK(stack_empty(&pp->main[other]), "creative: an unknown item id reads as an empty stack and clears the slot");
        ItemStack big = stack_make(1, 65, 0);
        fc_creative(&fc, hslot, &big);
        fc_pump(&fc, 2);
        CHECK(pp->main[hot].id == 61, "creative: a stack of 65 is refused");
        stack_free(&big);
        stack_free(&bogus);

        /* the furnace given that way is the one in the server player's hand: placing it works, and keeps it */
        int px = cx, pz = cz - 2;
        int py = world_get_height(w, px, pz);
        world_set_state(w, px, py, pz, BS_AIR, 3);
        Buf pu = {0};
        pw_position(&pu, px, py - 1, pz);
        pw_varint(&pu, 1);               /* face up */
        pw_varint(&pu, 0);               /* main hand */
        pw_f32(&pu, 0.5f); pw_f32(&pu, 1.0f); pw_f32(&pu, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &pu);
        fc_pump(&fc, 3);
        CHECK(BS_ID(world_get_state(w, px, py, pz)) == 61, "creative: the furnace given through the creative inventory was placed");
        CHECK(pp->main[hot].id == 61 && pp->main[hot].count == 1, "creative: placing it in creative mode kept the stack");
        world_set_state(w, px, py, pz, BS_AIR, 3);

        /* a drop is one item entity, of the creative despawn age (EntityItem.setAgeToCreativeDespawnTime) */
        fc_pump(&fc, 30);                /* itemDropThreshold back to 0 */
        kill_items_of(w, 4);
        int before = count_items_of(w, 4);
        ItemStack cobble = stack_make(4, 1, 0);
        fc_creative(&fc, -1, &cobble);
        fc_pump(&fc, 2);
        CHECK(count_items_of(w, 4) == before + 1, "creative: a drop (slot -1) is exactly one item");
        Entity *dropped = NULL;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_ITEM && !e->isDead && e->item.id == 4) dropped = e;
        }
        CHECK(dropped && dropped->age >= 4800 && dropped->age < 4900, "creative: the dropped item starts at age 4800");
        CHECK(dropped && dropped->item_thrower && !strcmp(dropped->item_thrower, sp->name), "creative: the drop names its thrower");
        kill_items_of(w, 4);
        fc_pump(&fc, 30);
        /* itemDropThreshold: twenty a drop, one back a tick, none past 200 - ten drops in one go */
        for (int i = 0; i < 12; i++) fc_creative(&fc, -1, &cobble);
        fc_pump(&fc, 2);
        if (count_items_of(w, 4) != 10) fprintf(stderr, "  twelve creative drops left %d items\n", count_items_of(w, 4));
        CHECK(count_items_of(w, 4) == 10, "creative: twelve drops at once make ten items (itemDropThreshold)");
        kill_items_of(w, 4);
        stack_free(&cobble);

        /* a Ctrl+pick-block chest: the BlockEntityTag with x, y, z is replaced by the server's own tile entity,
         * items and all (the client never had them) */
        ItemStack picked = stack_make(54, 1, 0);
        picked.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *bet = nbt_add(picked.tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
        nbt_set_string(bet, "id", "minecraft:chest");
        nbt_set_int(bet, TAG_INT, "x", cx);
        nbt_set_int(bet, TAG_INT, "y", cy);
        nbt_set_int(bet, TAG_INT, "z", cz);
        Nbt *items = nbt_add(bet, nbt_new(TAG_LIST, "Items"));
        items->list_type = TAG_COMPOUND;
        fc_creative(&fc, 36 + other, &picked);
        fc_pump(&fc, 2);
        const Nbt *got = pp->main[other].tag ? nbt_get(pp->main[other].tag, "BlockEntityTag") : NULL;
        const Nbt *got_items = got ? nbt_get(got, "Items") : NULL;
        CHECK(pp->main[other].id == 54 && got && !nbt_get(got, "x") && got_items && got_items->count > 0,
              "creative: a picked chest's BlockEntityTag is the server's tile entity, with its items and without x/y/z");
        stack_free(&picked);
        for (int i = 0; i < 9; i++) fc_creative(&fc, 36 + i, &none);
        fc_pump(&fc, 2);
        stack_free(&furnace);
    }

    /* ============================================================ the enchanting table, anvil, beacon,
     * villager trading and the horse inventory (server_window.c's second slice) */
    {
        /* ---- the enchanting table: ContainerEnchantment's ten window properties and CPacketEnchantItem ---- */
        int ex = cx, ez = cz + 2, ey = world_get_height(w, cx, cz + 2);
        world_set_state(w, ex, ey, ez, block_state_from_legacy(116, 0), 3);   /* an enchanting table */
        world_set_state(w, ex, ey + 1, ez, BS_AIR, 3);
        fc_pump(&fc, 4);
        sp->p->xp_level = 30;
        /* EntityPlayer.xpSeed is a random int on first use, and the three offers come out of it: pin it so the
         * offers are the same on every run (and the same in both halves of this test) */
        player_set_xp_seed(sp->p, 1234567);
        fc.window_opens = 0;
        fc.props = 0;
        memset(fc.prop_of, 0, sizeof fc.prop_of);
        Buf eo = {0};
        pw_position(&eo, ex, ey, ez);
        pw_varint(&eo, 1);
        pw_varint(&eo, 0);
        pw_f32(&eo, 0.5f); pw_f32(&eo, 1.0f); pw_f32(&eo, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &eo);
        fc_wait(&fc, &fc.window_opens, 1, 6);
        CHECK(fc.window_opens == 1, "right-clicking the enchanting table opened a window");
        CHECK(!strcmp(fc.window_type, "minecraft:enchanting_table"), "the window type is minecraft:enchanting_table");
        CHECK(fc.window_slots == 2, "ContainerEnchantment has two container slots");
        CHECK(fc.win_items_count == 38, "2 table slots + 36 player slots");
        CHECK(fc.props >= 10, "all ten ContainerEnchantment window properties went out");
        int ewin = fc.window_open_id;
        /* a diamond pickaxe onto the item slot: the three offers stop being zero */
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        stack_free(&sp->p->cursor);
        memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
        sp->p->main[0] = stack_make(278, 1, 0);        /* Items.DIAMOND_PICKAXE */
        ItemStack none = stack_make(0, 0, 0);
        ItemStack pick = stack_make(278, 1, 0);
        fc_click(&fc, ewin, 29, 0, 0, 40, &pick);      /* PICKUP off hotbar slot 0 (2 + 27 = 29) */
        fc_pump(&fc, 3);
        fc_click(&fc, ewin, 0, 0, 0, 41, &none);       /* PICKUP into the table's item slot */
        fc_pump(&fc, 4);
        CHECK(fc.prop_of[0] > 0, "the first enchanting offer is a real level requirement");
        /* ContainerEnchantment zeroes an offer whose level is below its own index; take the best real one */
        int slot = fc.prop_of[2] > 0 ? 2 : fc.prop_of[1] > 0 ? 1 : 0;
        int offer = fc.prop_of[slot];
        CHECK(fc.prop_of[4 + slot] >= 0, "the offer carries an enchantment clue");
        /* CPacketEnchantItem (creative pays neither lapis nor levels) */
        Buf en = {0};
        pw_u8(&en, ewin);
        pw_u8(&en, slot);
        fc_send(&fc, CP_ENCHANT_ITEM, &en);
        fc_pump(&fc, 4);
        CHECK(offer > 0, "there was an offer to click");
        CHECK(fc.slot_of[0].id == 278, "the enchanted pickaxe is still in the table item slot");
        CHECK(fc.slot_of[0].tag != NULL && nbt_get(fc.slot_of[0].tag, "ench") != NULL,
              "the item the server sent back carries an enchantment list");
        /* closing gives the item back to the player (Container.clearContainer) */
        Buf ec = {0};
        pw_u8(&ec, ewin);
        fc_send(&fc, CP_CLOSE_WINDOW, &ec);
        fc_pump(&fc, 4);
        CHECK(sp->window == NULL, "the enchanting window closed");
        int found = 0;
        for (int i = 0; i < 36; i++) if (sp->p->main[i].id == 278) found = 1;
        CHECK(found, "the enchanted pickaxe went back into the inventory");
        stack_free(&none);
        stack_free(&pick);
        world_set_state(w, ex, ey, ez, BS_AIR, 3);
    }
    {
        /* ---- the anvil: ContainerRepair's cost, the output slot and MC|ItemName ---- */
        int ax = cx + 2, az = cz, ay = world_get_height(w, cx + 2, cz);
        world_set_state(w, ax, ay, az, block_state_from_legacy(145, 0), 3);   /* an anvil */
        world_set_state(w, ax, ay + 1, az, BS_AIR, 3);
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        stack_free(&sp->p->cursor);
        memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
        sp->p->main[0] = stack_make(267, 1, 50);       /* a damaged iron sword */
        sp->p->main[1] = stack_make(265, 3, 0);        /* three iron ingots */
        sv_player_set_game_type(sp, 0);                /* survival: the anvil only charges levels outside creative */
        sp->p->xp_level = 30;
        fc.window_opens = 0;
        fc.props = 0;
        memset(fc.prop_of, 0, sizeof fc.prop_of);
        Buf ao = {0};
        pw_position(&ao, ax, ay, az);
        pw_varint(&ao, 1);
        pw_varint(&ao, 0);
        pw_f32(&ao, 0.5f); pw_f32(&ao, 1.0f); pw_f32(&ao, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &ao);
        fc_wait(&fc, &fc.window_opens, 1, 6);
        CHECK(fc.window_opens == 1, "right-clicking the anvil opened a window");
        CHECK(!strcmp(fc.window_type, "minecraft:anvil"), "the window type is minecraft:anvil");
        CHECK(fc.window_slots == 3, "ContainerRepair has three container slots");
        int awin = fc.window_open_id;
        ItemStack none = stack_make(0, 0, 0);
        ItemStack sword = stack_make(267, 1, 50), iron = stack_make(265, 3, 0);
        fc_click(&fc, awin, 30, 0, 0, 50, &sword);     /* hotbar slot 0 is container slot 3 + 27 */
        fc_pump(&fc, 3);
        fc_click(&fc, awin, 0, 0, 0, 51, &none);
        fc_pump(&fc, 3);
        fc_click(&fc, awin, 31, 0, 0, 52, &iron);
        fc_pump(&fc, 3);
        fc_click(&fc, awin, 1, 0, 0, 53, &none);
        fc_pump(&fc, 4);
        CHECK(fc.prop_of[0] > 0, "ContainerRepair charged a level cost for the repair");
        /* the output slot is never sent: EntityPlayerMP.sendSlotContents suppresses every slot while it answers a
         * click, so a vanilla client (and net_gui.c) runs its own ContainerRepair.  Run it here and claim the
         * stack it produces, which is only accepted if the server computed exactly the same one. */
        AnvilLogic local;
        memset(&local, 0, sizeof local);
        {
            ItemStack left = stack_make(267, 1, 50), right = stack_make(265, 3, 0);
            ItemStack expect = anvil_update_output(&local, &left, &right, 0);
            CHECK(expect.id == 267 && expect.damage < 50, "ContainerRepair repairs the sword with the ingots");
            CHECK(local.maximum_cost == fc.prop_of[0], "the client and the server agree about the cost");
            stack_free(&expect); stack_free(&left); stack_free(&right);
        }
        /* MC|ItemName renames it and raises the cost by one */
        int cost_before = fc.prop_of[0];
        Buf nm = {0};
        pw_string(&nm, "MC|ItemName");
        pw_string(&nm, "Stabby");
        fc_send(&fc, CP_CUSTOM_PAYLOAD, &nm);
        fc_pump(&fc, 4);
        CHECK(fc.prop_of[0] == cost_before + 1, "renaming costs one more level");
        /* taking the output charges the levels and clears the inputs */
        int levels_before = sp->p->xp_level;
        fc.tx_count = 0;
        {
            AnvilLogic named;
            memset(&named, 0, sizeof named);
            ItemStack left = stack_make(267, 1, 50), right = stack_make(265, 3, 0);
            anvil_set_item_name(&named, NULL, "Stabby");
            ItemStack out = anvil_update_output(&named, &left, &right, 0);
            CHECK(named.maximum_cost == fc.prop_of[0], "the renamed cost matches too");
            CHECK(out.tag != NULL && nbt_get(out.tag, "display") != NULL, "the output carries the display name");
            fc_click(&fc, awin, 2, 0, 0, 54, &out);
            stack_free(&out); stack_free(&left); stack_free(&right);
        }
        fc_wait(&fc, &fc.tx_count, 1, 4);
        CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "the server produced exactly the same output stack");
        CHECK(sp->p->xp_level < levels_before, "taking the anvil output spent the levels");
        CHECK(sp->p->cursor.id == 267, "the repaired sword is on the cursor");
        {
            /* two Sharpness III diamond swords make one Sharpness IV for four levels; taken with a shift-click, the
             * levels go, both inputs go and, the player's Random rolling under 0.12, the anvil takes a step of
             * damage (ContainerRepair's output Slot.onTake) */
            fc_click(&fc, awin, 30, 0, 0, 60, &none);   /* the repaired sword into hotbar slot 0 */
            fc_pump(&fc, 3);
            fc_click(&fc, awin, 1, 0, 1, 59, &none);    /* QUICK_MOVE: the ingots the repair left in the right slot */
            fc_pump(&fc, 3);
            ItemStack l = stack_make(276, 1, 0), r = stack_make(276, 1, 0);
            ench_add_to_stack(&l, 16, 3);
            ench_add_to_stack(&r, 16, 3);
            stack_free(&sp->p->main[1]);
            stack_free(&sp->p->main[2]);
            sp->p->main[1] = stack_copy(&l);
            sp->p->main[2] = stack_copy(&r);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 31, 0, 0, 61, &l);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 0, 0, 0, 62, &none);
            fc_pump(&fc, 2);
            {   /* GuiRepair's field follows the new left item (the name it had: no renaming), so "Stabby" goes */
                Buf nm2 = {0};
                pw_string(&nm2, "MC|ItemName");
                pw_string(&nm2, "");
                fc_send(&fc, CP_CUSTOM_PAYLOAD, &nm2);
                fc_pump(&fc, 2);
            }
            fc_click(&fc, awin, 32, 0, 0, 63, &r);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 1, 0, 0, 64, &none);
            fc_pump(&fc, 3);
            CHECK(fc.prop_of[0] == 4, "two Sharpness III swords cost four levels");
            sp->p->xp_level = 10;
            int id0, meta0 = block_state_to_legacy(world_get_state(w, ax, ay, az), &id0);
            fc.tx_count = 0;
            fc_click(&fc, awin, 2, 0, 1, 65, &none);    /* QUICK_MOVE the output */
            /* the player's Random, seeded once the click is waiting on the server's end: the next tick reads the network
             * before anything else draws from it */
            for (int64_t i = 1; i < 100000; i++) {
                int64_t seed = i * 0x9E3779B97F4ALL;
                JRandom tr;
                jr_seed(&tr, seed);
                if (jr_next_float(&tr) < 0.12f) { jr_seed(&sp->p->e.rand, seed); break; }
            }
            fc_wait(&fc, &fc.tx_count, 1, 4);
            fc_pump(&fc, 2);
            int got = 0;
            for (int i = 0; i < 36; i++)
                if (sp->p->main[i].id == 276 && sp->p->main[i].tag && nbt_get(sp->p->main[i].tag, "ench")) {
                    const Nbt *en = nbt_get(sp->p->main[i].tag, "ench");
                    if (en->count == 1 && nbt_int(en->children[0], "lvl", 0) == 4) got = 1;
                }
            int id, meta = block_state_to_legacy(world_get_state(w, ax, ay, az), &id);
            CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "the shift-click on the output was accepted");
            CHECK(got && sp->p->xp_level == 6, "shift-taking the output: the Sharpness IV sword, four levels spent");
            CHECK(stack_empty(&sp->p->main[1]) && stack_empty(&sp->p->main[2]) && fc.prop_of[0] == 0, "both inputs went");
            if (id0 == 145 && (meta0 >> 2) < 2)
                CHECK(id == 145 && (meta >> 2) == (meta0 >> 2) + 1, "the anvil took one step of damage (the roll under 0.12)");
            else
                CHECK(id == 0, "the anvil broke at its third step of damage");
            if (id == id0 && meta == meta0) fprintf(stderr, "  (the anvil: id %d, meta %d before and after)\n", id, meta);
            /* without the levels the output stays where it is */
            sp->p->main[1] = stack_copy(&l);
            sp->p->main[2] = stack_copy(&r);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 31, 0, 0, 66, &l);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 0, 0, 0, 67, &none);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 32, 0, 0, 68, &r);
            fc_pump(&fc, 2);
            fc_click(&fc, awin, 1, 0, 0, 69, &none);
            fc_pump(&fc, 3);
            sp->p->xp_level = 2;
            AnvilLogic lg;
            memset(&lg, 0, sizeof lg);
            ItemStack out = anvil_update_output(&lg, &l, &r, 0);
            fc.tx_count = 0;
            fc_click(&fc, awin, 2, 0, 0, 70, &out);     /* PICKUP: slotClick answers the slot's stack, takes nothing */
            fc_wait(&fc, &fc.tx_count, 1, 4);
            CHECK(fc.tx_accepted == 1 && stack_empty(&sp->p->cursor) && sp->p->xp_level == 2,
                  "the output is locked without enough levels");
            stack_free(&out);
            stack_free(&l);
            stack_free(&r);
        }
        Buf ac = {0};
        pw_u8(&ac, awin);
        fc_send(&fc, CP_CLOSE_WINDOW, &ac);
        fc_pump(&fc, 4);
        stack_free(&none); stack_free(&sword); stack_free(&iron);
        sv_player_set_game_type(sp, 1);
        world_set_state(w, ax, ay, az, BS_AIR, 3);
    }
    {
        /* ---- the crafting table: a shift-click out of the grid is onCraftMatrixChanged, which empties the result
         * (the result once stayed, to be taken for nothing) ---- */
        int tx = cx + 2, tz = cz, ty = world_get_height(w, cx + 2, cz);
        world_set_state(w, tx, ty, tz, block_state_from_legacy(58, 0), 3);
        world_set_state(w, tx, ty + 1, tz, BS_AIR, 3);
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        stack_free(&sp->p->cursor);
        memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
        sp->p->main[0] = stack_make(17, 1, 0);         /* one oak log */
        sv_player_set_game_type(sp, 0);
        fc.window_opens = 0;
        Buf to = {0};
        pw_position(&to, tx, ty, tz);
        pw_varint(&to, 1);
        pw_varint(&to, 0);
        pw_f32(&to, 0.5f); pw_f32(&to, 1.0f); pw_f32(&to, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &to);
        fc_wait(&fc, &fc.window_opens, 1, 6);
        CHECK(fc.window_opens == 1 && !strcmp(fc.window_type, "minecraft:crafting_table"), "right-clicking the crafting table opened it");
        int cwin = fc.window_open_id;
        ItemStack none = stack_make(0, 0, 0), log = stack_make(17, 1, 0);
        stack_free(&fc.slot_of[0]);
        memset(&fc.slot_of[0], 0, sizeof fc.slot_of[0]);
        fc_click(&fc, cwin, 37, 0, 0, 80, &log);       /* hotbar slot 0 is container slot 10 + 27 */
        fc_pump(&fc, 2);
        fc_click(&fc, cwin, 1, 0, 0, 81, &none);       /* into the grid */
        fc_pump(&fc, 3);
        CHECK(fc.slot_of[0].id == 5 && fc.slot_of[0].count == 4, "a log in the grid: four planks in the result");
        fc.tx_count = 0;
        fc_click(&fc, cwin, 1, 0, 1, 82, &none);       /* QUICK_MOVE the log out of the grid */
        fc_wait(&fc, &fc.tx_count, 1, 4);
        fc_pump(&fc, 2);
        CHECK(fc.tx_accepted == 1 && stack_empty(&fc.slot_of[0]), "the log out of the grid: the result went (SPacketSetSlot)");
        fc_click(&fc, cwin, 0, 0, 0, 83, &none);       /* and there is nothing to take */
        fc_pump(&fc, 3);
        int logs = 0, planks = 0;
        for (int i = 0; i < 36; i++) {
            if (sp->p->main[i].id == 17) logs += sp->p->main[i].count;
            if (sp->p->main[i].id == 5) planks += sp->p->main[i].count;
        }
        if (sp->p->cursor.id == 5) planks += sp->p->cursor.count;
        CHECK(logs == 1 && planks == 0, "one log and no planks: the emptied grid crafts nothing");
        Buf tc = {0};
        pw_u8(&tc, cwin);
        fc_send(&fc, CP_CLOSE_WINDOW, &tc);
        fc_pump(&fc, 3);
        world_set_state(w, tx, ty, tz, BS_AIR, 3);

        /* ---- the furnace: taking the output with a shift-click is SlotFurnaceOutput.onCrafting too - the
         * experience of the smelted stack ---- */
        world_set_state(w, tx, ty, tz, block_state_from_legacy(61, 2), 3);
        Nbt *ft = tile_get_or_create(w, tx, ty, tz);
        CHECK(ft != NULL, "the furnace has a tile entity");
        if (ft) {
            ItemStack fi[3];
            memset(fi, 0, sizeof fi);
            fi[2] = stack_make(265, 5, 0);             /* five iron ingots waiting in the output */
            tile_items_save(w, ft, fi, 3);
            stack_free(&fi[2]);
        }
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        fc_pump(&fc, 2);
        fc.window_opens = 0;
        Buf fo = {0};
        pw_position(&fo, tx, ty, tz);
        pw_varint(&fo, 1);
        pw_varint(&fo, 0);
        pw_f32(&fo, 0.5f); pw_f32(&fo, 1.0f); pw_f32(&fo, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &fo);
        fc_wait(&fc, &fc.window_opens, 1, 6);
        CHECK(fc.window_opens == 1 && !strcmp(fc.window_type, "minecraft:furnace"), "right-clicking the furnace opened it");
        int fwin = fc.window_open_id;
        int orbs0 = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_XP_ORB && !e->isDead) orbs0++;
        }
        int xp0 = sp->p->xp_total;
        fc.tx_count = 0;
        fc_click(&fc, fwin, 2, 0, 1, 84, &none);       /* QUICK_MOVE the ingots */
        fc_wait(&fc, &fc.tx_count, 1, 4);
        int orbs = 0, ingots = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_XP_ORB && !e->isDead) orbs++;
        }
        for (int i = 0; i < 36; i++) if (sp->p->main[i].id == 265) ingots += sp->p->main[i].count;
        CHECK(fc.tx_accepted == 1 && ingots == 5, "shift-click took the five ingots");
        CHECK(orbs > orbs0 || sp->p->xp_total > xp0, "... and their experience came with them");
        Buf fcl = {0};
        pw_u8(&fcl, fwin);
        fc_send(&fc, CP_CLOSE_WINDOW, &fcl);
        fc_pump(&fc, 3);
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        world_set_state(w, tx, ty, tz, BS_AIR, 3);
        stack_free(&none);
        stack_free(&log);
        sv_player_set_game_type(sp, 1);
    }
    {
        /* ---- the beacon: the three fields out of TileEntityBeacon and the MC|Beacon payment ---- */
        int bx2 = cx, bz2 = cz - 2, by2 = world_get_height(w, cx, cz - 2);
        world_set_state(w, bx2, by2, bz2, block_state_from_legacy(138, 0), 3);
        world_set_state(w, bx2, by2 + 1, bz2, BS_AIR, 3);
        Nbt *bt = tile_get_or_create(w, bx2, by2, bz2);
        CHECK(bt != NULL, "the beacon has a tile entity");
        if (bt) nbt_set_int(bt, TAG_INT, "Levels", 4);
        /* TileEntityBeacon recounts its pyramid (there is none here) when the total time is a multiple of 80: start
         * just past one, so the window opens and reports long before the next recount */
        w->info.total_time = (w->info.total_time / 80 + 1) * 80 + 1;
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        stack_free(&sp->p->cursor);
        memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
        sp->p->main[0] = stack_make(388, 1, 0);        /* one emerald */
        fc.window_opens = 0;
        memset(fc.prop_of, 0, sizeof fc.prop_of);
        Buf bo = {0};
        pw_position(&bo, bx2, by2, bz2);
        pw_varint(&bo, 1);
        pw_varint(&bo, 0);
        pw_f32(&bo, 0.5f); pw_f32(&bo, 1.0f); pw_f32(&bo, 0.5f);
        fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &bo);
        fc_wait(&fc, &fc.window_opens, 1, 6);
        CHECK(fc.window_opens == 1, "right-clicking the beacon opened a window");
        CHECK(!strcmp(fc.window_type, "minecraft:beacon"), "the window type is minecraft:beacon");
        CHECK(fc.window_slots == 1, "ContainerBeacon has one container slot");
        CHECK(fc.prop_of[0] == 4, "the beacon reported its four levels");
        int bwin = fc.window_open_id;
        ItemStack none = stack_make(0, 0, 0);
        ItemStack em = stack_make(388, 1, 0);
        fc_click(&fc, bwin, 28, 0, 0, 60, &em);        /* hotbar slot 0 is container slot 1 + 27 */
        fc_pump(&fc, 3);
        fc_click(&fc, bwin, 0, 0, 0, 61, &none);
        fc_pump(&fc, 3);
        Buf bp = {0};
        pw_string(&bp, "MC|Beacon");
        pw_i32(&bp, 1);                                /* Potion.SPEED */
        pw_i32(&bp, 10);                               /* Potion.REGENERATION */
        fc_send(&fc, CP_CUSTOM_PAYLOAD, &bp);
        fc_pump(&fc, 4);
        Nbt *bt2 = tile_get(w, bx2, by2, bz2);
        CHECK(bt2 && (int)nbt_int(bt2, "Primary", 0) == 1, "MC|Beacon wrote Primary into the tile entity");
        CHECK(bt2 && (int)nbt_int(bt2, "Secondary", 0) == 10, "MC|Beacon wrote Secondary too");
        CHECK(fc.prop_of[1] == 1, "the beacon window reported the new primary effect");
        CHECK(stack_empty(&fc.slot_of[0]), "the payment was taken");
        /* [items] /replaceitem on the beacon writes TileEntityBeacon.payment, which the open ContainerBeacon's slot is:
         * its detectAndSendChanges sends the new stack */
        g_server.commands_allowed_for_all = 1;
        sv_update_permission_level(sp);
        {
            char cmd[128];
            snprintf(cmd, sizeof cmd, "/replaceitem block %d %d %d slot.container.0 gold_ingot 3", bx2, by2, bz2);
            Buf rc = {0};
            pw_string(&rc, cmd);
            fc_send(&fc, CP_CHAT, &rc);
        }
        fc_pump(&fc, 4);
        g_server.commands_allowed_for_all = 0;
        sv_update_permission_level(sp);
        CHECK(fc.slot_of[0].id == 266 && fc.slot_of[0].count == 3, "/replaceitem's payment reached the open beacon window");
        Buf bc = {0};
        pw_u8(&bc, bwin);
        fc_send(&fc, CP_CLOSE_WINDOW, &bc);
        fc_pump(&fc, 4);
        stack_free(&none); stack_free(&em);
        world_set_state(w, bx2, by2, bz2, BS_AIR, 3);
    }
    {
        /* ---- villager trading: the window, MC|TrList and a trade over the result slot ---- */
        /* the profession is random and a nitwit trades nothing, and the career is rolled at spawn: keep spawning
         * farmers until one of them has a trade list */
        Entity *vil = NULL;
        int recipes = 0;
        MerchantRecipe *list = NULL;
        for (int attempt = 0; attempt < 16 && recipes == 0; attempt++) {
            if (vil) { vil->isDead = 1; fc_pump(&fc, 1); }
            vil = world_spawn_mob_at(w, "villager", sp->p->e.posX + 1.0, sp->p->e.posY, sp->p->e.posZ + 1.0);
            if (!vil) break;
            entity_set_int(vil, "villager.profession", 0);
            list = villager_get_recipes(vil, &recipes);
        }
        CHECK(vil != NULL, "a villager was spawned within reach");
        if (vil) {
            CHECK(list != NULL && recipes > 0, "the villager has trades");
            for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
            stack_free(&sp->p->cursor);
            memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
            fc.window_opens = 0;
            fc.trade_payloads = 0;
            Buf ue = {0};
            pw_varint(&ue, vil->id);
            pw_varint(&ue, 0);                         /* INTERACT */
            pw_varint(&ue, 0);                         /* main hand */
            fc_send(&fc, CP_USE_ENTITY, &ue);
            fc_wait(&fc, &fc.window_opens, 1, 6);
            CHECK(fc.window_opens == 1, "right-clicking the villager opened a window");
            CHECK(!strcmp(fc.window_type, "minecraft:villager"), "the window type is minecraft:villager");
            CHECK(fc.window_slots == 3, "InventoryMerchant is three slots");
            CHECK(fc.trade_payloads == 1, "MC|TrList followed the window");
            CHECK(fc.trade_window == fc.window_open_id, "MC|TrList carries the window id");
            CHECK(fc.trade_count == recipes, "MC|TrList carries every recipe");
            CHECK(list && fc.trade_buy[0].id == list[0].buy1.id, "the first recipe buy item round-tripped");
            CHECK(list && fc.trade_max_uses[0] == list[0].max_uses, "and its maximum uses");
            int vwin = fc.window_open_id;
            if (list) {
                sp->p->main[0] = stack_copy(&list[0].buy1);
                ItemStack none = stack_make(0, 0, 0);
                ItemStack pay = stack_copy(&sp->p->main[0]);
                fc_click(&fc, vwin, 30, 0, 0, 70, &pay);   /* hotbar slot 0 is container slot 3 + 27 */
                fc_pump(&fc, 3);
                fc_click(&fc, vwin, 0, 0, 0, 71, &none);
                fc_pump(&fc, 4);
                int uses_before = list[0].uses;
                int sell_id = list[0].sell.id;
                /* InventoryMerchant's result slot is computed on both sides (net_gui.c runs the same
                 * resetRecipeAndSlots), so the claimed stack is the one the recipe promises */
                ItemStack sell = stack_copy(&list[0].sell);
                fc.tx_count = 0;
                fc_click(&fc, vwin, 2, 0, 0, 72, &sell);
                stack_free(&sell);
                fc_wait(&fc, &fc.tx_count, 1, 4);
                CHECK(fc.tx_count == 1 && fc.tx_accepted == 1, "the server offered exactly the promised stack");
                CHECK(list[0].uses == uses_before + 1, "the trade was counted against the recipe");
                CHECK(sp->p->cursor.id == sell_id, "the sold item is on the cursor");
                stack_free(&none);
                stack_free(&pay);
            }
            Buf vc = {0};
            pw_u8(&vc, vwin);
            fc_send(&fc, CP_CLOSE_WINDOW, &vc);
            fc_pump(&fc, 4);
            CHECK(villager_customer(vil) == NULL, "closing the window let the villager go");
            vil->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- the horse inventory: ContainerHorseInventory's saddle and armour slots ---- */
        Entity *horse = world_spawn_mob_at(w, "horse", sp->p->e.posX + 1.0, sp->p->e.posY, sp->p->e.posZ - 1.0);
        CHECK(horse != NULL, "a horse was spawned within reach");
        if (horse) {
            int hsize = 0, hcols = 0, hflags = 0;
            CHECK(horse_inventory(horse, &hsize, &hcols, &hflags) != NULL, "the horse has an inventory");
            fc.window_opens = 0;
            sv_window_open_entity(sp, horse, GUI_ENTITY_HORSE);   /* AbstractHorse.openGUI, past the taming check */
            fc_wait(&fc, &fc.window_opens, 1, 4);
            CHECK(fc.window_opens == 1, "the horse inventory opened a window");
            CHECK(!strcmp(fc.window_type, "EntityHorse"), "the window type is EntityHorse");
            CHECK(fc.window_slots == hsize, "the window carries the horse inventory size");
            int hwin = fc.window_open_id;
            for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
            stack_free(&sp->p->cursor);
            memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
            sp->p->main[0] = stack_make(329, 1, 0);    /* a saddle */
            sp->p->main[1] = stack_make(1, 1, 0);      /* a stone block, which the saddle slot must refuse */
            ItemStack none = stack_make(0, 0, 0);
            ItemStack saddle = stack_make(329, 1, 0), stone = stack_make(1, 1, 0);
            /* the stone first: the saddle slot refuses it, so it stays on the cursor */
            fc_click(&fc, hwin, hsize + 28, 0, 0, 80, &stone);
            fc_pump(&fc, 3);
            fc_click(&fc, hwin, 0, 0, 0, 81, &none);   /* the saddle slot is empty, so PICKUP claims nothing */
            fc_pump(&fc, 3);
            CHECK(sp->p->cursor.id == 1, "the saddle slot refused the stone");
            fc_click(&fc, hwin, hsize + 28, 0, 0, 82, &none);    /* put it back */
            fc_pump(&fc, 3);
            fc_click(&fc, hwin, hsize + 27, 0, 0, 83, &saddle);
            fc_pump(&fc, 3);
            fc_click(&fc, hwin, 0, 0, 0, 84, &none);
            fc_pump(&fc, 4);
            {
                int s2 = 0, c2 = 0, f2 = 0;
                ItemStack *inv = horse_inventory(horse, &s2, &c2, &f2);
                CHECK(inv && inv[0].id == 329, "the saddle went into the horse own inventory");
            }
            Buf hc = {0};
            pw_u8(&hc, hwin);
            fc_send(&fc, CP_CLOSE_WINDOW, &hc);
            fc_pump(&fc, 4);
            CHECK(sp->window == NULL, "the horse window closed");
            stack_free(&none); stack_free(&saddle); stack_free(&stone);
            horse->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- a chest minecart: EntityPlayerMP.displayGUIChest. A spectator is refused while its loot table is
         * pending ("container.spectatorCantOpen", red, on the action bar), and the window title is the cart's
         * Entity.getDisplayName - "Minecart with Chest" or its custom name, with the UUID as the insertion and a
         * show_entity hover - never a container.* key. ---- */
        Nbt *lt = nbt_parse_snbt("{LootTable:\"minecraft:chests/simple_dungeon\"}");
        Entity *cart = lt ? entity_summon_nbt(w, "chest_minecart", sp->p->e.posX + 1.0, sp->p->e.posY,
                                              sp->p->e.posZ + 1.0, lt) : NULL;
        if (lt) nbt_free(lt);
        CHECK(cart != NULL, "a chest minecart with a loot table was summoned within reach");
        if (cart) {
            int was = sp->p->game_type;
            char uuid[37], want[1024];
            uuid_format(cart->uuid_most, cart->uuid_least, uuid);
            for (int round = 0; round < 4; round++) {
                /* 0: a spectator, loot pending; 1: creative, which rolls the loot; 2: a spectator again, now
                 * allowed to look; 3: creative on the cart once it has a custom name */
                if (round == 3) { free(cart->custom_name); cart->custom_name = xstrdup("Bob's \"Cart\""); }
                sv_player_set_game_type(sp, round == 0 || round == 2 ? 3 : 1);
                fc.window_opens = 0;
                fc.last_chat[0] = 0;
                fc.last_chat_type = -1;
                fc.chats = 0;
                /* what Minecraft.rightClickMouse sends: INTERACT_AT (applyPlayerInteraction, PASS for a cart), then
                 * INTERACT (interactOn) */
                Buf ua = {0};
                pw_varint(&ua, cart->id);
                pw_varint(&ua, 2);                          /* INTERACT_AT */
                pw_f32(&ua, 0.0f); pw_f32(&ua, 0.5f); pw_f32(&ua, 0.0f);
                pw_varint(&ua, 0);                          /* the main hand */
                fc_send(&fc, CP_USE_ENTITY, &ua);
                Buf ue = {0};
                pw_varint(&ue, cart->id);
                pw_varint(&ue, 0);                          /* INTERACT */
                pw_varint(&ue, 0);                          /* the main hand */
                fc_send(&fc, CP_USE_ENTITY, &ue);
                if (round == 0) {
                    fc_pump(&fc, 3);
                    CHECK(fc.window_opens == 0, "a spectator did not open a cart whose loot is pending");
                    if (strcmp(fc.last_chat, "{\"translate\":\"container.spectatorCantOpen\",\"color\":\"red\"}"))
                        fprintf(stderr, "  the spectator was told: %s\n", fc.last_chat);
                    CHECK(!strcmp(fc.last_chat, "{\"translate\":\"container.spectatorCantOpen\",\"color\":\"red\"}"),
                          "it was told container.spectatorCantOpen in red");
                    CHECK(fc.last_chat_type == 2, "on the action bar");
                    if (fc.chats != 1) fprintf(stderr, "  the spectator was told %d times\n", fc.chats);
                    CHECK(fc.chats == 1, "once: INTERACT_AT is not a second interaction");
                    continue;
                }
                fc_wait(&fc, &fc.window_opens, 1, 4);
                fc_pump(&fc, 2);
                CHECK(fc.window_opens == 1 && !strcmp(fc.window_type, "minecraft:chest") && fc.window_slots == 27,
                      "the cart opened its 27-slot chest window, once");
                if (round == 3)
                    snprintf(want, sizeof want, "{\"insertion\":\"%s\",\"hoverEvent\":{\"action\":\"show_entity\","
                             "\"value\":{\"text\":\"{name:\\\"Bob's \\\\\\\"Cart\\\\\\\"\\\",id:\\\"%s\\\","
                             "type:\\\"minecraft:chest_minecart\\\"}\"}},\"text\":\"Bob's \\\"Cart\\\"\"}", uuid, uuid);
                else {
                    const char *nm = i18n("entity.MinecartChest.name");
                    snprintf(want, sizeof want, "{\"insertion\":\"%s\",\"hoverEvent\":{\"action\":\"show_entity\","
                             "\"value\":{\"text\":\"{name:\\\"%s\\\",id:\\\"%s\\\",type:\\\"minecraft:chest_minecart\\\"}\"}},"
                             "\"text\":\"%s\"}", uuid, nm, uuid, nm);
                }
                if (strcmp(fc.window_title, want))
                    fprintf(stderr, "  round %d title\n  got  %s\n  want %s\n", round, fc.window_title, want);
                CHECK(!strcmp(fc.window_title, want), "the title is the cart's display name");
                CHECK(strstr(fc.window_title, "container.minecart") == NULL, "no container.minecart key in the title");
                Buf cc = {0};
                pw_u8(&cc, fc.window_open_id);
                fc_send(&fc, CP_CLOSE_WINDOW, &cc);
                fc_pump(&fc, 3);
            }
            sv_player_set_game_type(sp, was);
            cart->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- a lead on a cow, as the client sends it: INTERACT_AT then INTERACT. Only the second is interactOn;
         * when both ran it, the first leashed the cow and the second took the lead straight off again. ---- */
        Entity *cow = entity_summon(w, "cow", sp->p->e.posX + 1.5, sp->p->e.posY, sp->p->e.posZ);
        CHECK(cow != NULL, "a cow was summoned within reach");
        if (cow) {
            if (cow->lv) cow->lv->no_ai = 1;
            ItemStack *hand = &sp->p->main[sp->p->current_item];
            ItemStack keep = *hand;
            *hand = stack_make(420, 1, 0);                 /* Items.LEAD */
            Buf ua = {0};
            pw_varint(&ua, cow->id);
            pw_varint(&ua, 2);                              /* INTERACT_AT */
            pw_f32(&ua, 0.0f); pw_f32(&ua, 0.7f); pw_f32(&ua, 0.0f);
            pw_varint(&ua, 0);
            fc_send(&fc, CP_USE_ENTITY, &ua);
            Buf ue = {0};
            pw_varint(&ue, cow->id);
            pw_varint(&ue, 0);                              /* INTERACT */
            pw_varint(&ue, 0);
            fc_send(&fc, CP_USE_ENTITY, &ue);
            fc_pump(&fc, 3);
            CHECK(leash_is_leashed(cow) && leash_get_holder(cow) == &sp->p->e, "the cow is on the player's lead");
            stack_free(hand);
            *hand = keep;
            leash_clear(cow, 1, 0);
            cow->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- an armour stand, as the client sends it. INTERACT_AT is EntityArmorStand.applyPlayerInteraction with the
         * packet's hit vector (a helmet goes on; an empty hand at head height takes it back); a held name tag makes it
         * PASS, and the INTERACT that follows is the tag's interactWithEntity - once: two tags used to go for one
         * stand, the name tag interaction running for both packets. ---- */
        Entity *stand = entity_summon(w, "armor_stand", sp->p->e.posX + 1.5, sp->p->e.posY, sp->p->e.posZ);
        CHECK(stand != NULL, "an armour stand was summoned within reach");
        if (stand) {
            int was = sp->p->game_type;
            sv_player_set_game_type(sp, 0);
            ItemStack *hand = &sp->p->main[sp->p->current_item];
            ItemStack keep = *hand;
            for (int round = 0; round < 3; round++) {
                /* 0: a named tag (INTERACT_AT, INTERACT); 1: an iron helmet (INTERACT_AT only, as the client stops at
                 * its SUCCESS); 2: an empty hand at head height (INTERACT_AT only) */
                memset(hand, 0, sizeof *hand);
                if (round == 0) {
                    *hand = stack_make(421, 2, 0);
                    hand->tag = nbt_parse_snbt("{display:{Name:\"Stan\"}}");
                } else if (round == 1) {
                    *hand = stack_make(306, 1, 0);
                }
                Buf ua = {0};
                pw_varint(&ua, stand->id);
                pw_varint(&ua, 2);                              /* INTERACT_AT */
                pw_f32(&ua, 0.0f); pw_f32(&ua, 1.8f); pw_f32(&ua, 0.0f);
                pw_varint(&ua, 0);
                fc_send(&fc, CP_USE_ENTITY, &ua);
                if (round == 0) {
                    Buf ue = {0};
                    pw_varint(&ue, stand->id);
                    pw_varint(&ue, 0);                          /* INTERACT */
                    pw_varint(&ue, 0);
                    fc_send(&fc, CP_USE_ENTITY, &ue);
                }
                fc_pump(&fc, 3);
                const ItemStack *head = entity_equipment(stand, EQ_HEAD);
                if (round == 0) {
                    if (hand->count != 1) fprintf(stderr, "  name tags left: %d\n", hand->count);
                    CHECK(stand->custom_name && !strcmp(stand->custom_name, "Stan"), "the name tag named the stand");
                    CHECK(hand->id == 421 && hand->count == 1, "one name tag was used, not one per packet");
                    CHECK(stack_empty(head), "the name tag did not go on the stand's head");
                } else if (round == 1) {
                    CHECK(head && head->id == 306 && stack_empty(hand), "INTERACT_AT put the helmet on the stand");
                } else {
                    CHECK(stack_empty(head) && hand->id == 306, "an empty hand at head height took the helmet back");
                }
                stack_free(hand);
            }
            *hand = keep;
            sv_player_set_game_type(sp, was);
            stand->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- a locked chest: EntityPlayerMP.displayGUIChest answers TextComponentTranslation("container.isLocked",
         * getDisplayName()) on the action bar. The display name is a TextComponentString of the custom name - one
         * with a dot and no spaces is still text, not a key to translate - or the chest's own translation. ---- */
        int lx = (int)floor(sp->p->e.posX) - 2, lz = (int)floor(sp->p->e.posZ) + 1;
        int ly = world_get_height(w, lx, lz);
        world_set_state(w, lx, ly, lz, block_state_from_legacy(54, 2), 3);
        world_set_state(w, lx, ly + 1, lz, BS_AIR, 3);
        Nbt *lt = tile_get_or_create(w, lx, ly, lz);
        CHECK(lt != NULL, "the locked chest has a tile entity");
        int was = sp->p->game_type;
        sv_player_set_game_type(sp, 0);
        for (int round = 0; lt && round < 2; round++) {
            nbt_set_string(lt, "Lock", "secret");
            if (round == 0) nbt_set_string(lt, "CustomName", "tile.stone.name");
            else nbt_remove(lt, "CustomName");
            fc_pump(&fc, 2);
            fc.window_opens = 0;
            fc.last_chat[0] = 0;
            fc.last_chat_type = -1;
            Buf lu = {0};
            pw_position(&lu, lx, ly, lz);
            pw_varint(&lu, 1);
            pw_varint(&lu, 0);
            pw_f32(&lu, 0.5f); pw_f32(&lu, 1.0f); pw_f32(&lu, 0.5f);
            fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &lu);
            fc_pump(&fc, 4);
            const char *want = round == 0 ? "{\"translate\":\"container.isLocked\",\"with\":[{\"text\":\"tile.stone.name\"}]}"
                                          : "{\"translate\":\"container.isLocked\",\"with\":[{\"translate\":\"container.chest\"}]}";
            if (strcmp(fc.last_chat, want)) fprintf(stderr, "  locked chest round %d said: %s\n", round, fc.last_chat);
            CHECK(fc.window_opens == 0, "the locked chest did not open");
            CHECK(!strcmp(fc.last_chat, want), "container.isLocked names the chest as text or as its own translation");
            CHECK(fc.last_chat_type == 2, "on the action bar");
        }
        if (lt) { nbt_remove(lt, "Lock"); nbt_remove(lt, "CustomName"); }
        world_set_state(w, lx, ly, lz, BS_AIR, 3);
        sv_player_set_game_type(sp, was);
        fc_pump(&fc, 2);
    }
    {
        /* ---- NetHandlerPlayServer.handleSlashCommand hands every command to the dispatcher whatever the
         * player's level: at level 0 /help still answers, and /gamemode is refused by its own checkPermission ---- */
        CHECK(sp->perm_level == 0, "the test player is not an operator here");
        const char *refused = i18n("commands.generic.permission");
        fc.last_chat[0] = 0;
        Buf hc = {0};
        pw_string(&hc, "/help 1");
        fc_send(&fc, CP_CHAT, &hc);
        fc_pump(&fc, 4);
        int help_refused = !fc.last_chat[0] || strstr(fc.last_chat, refused) ||
                           strstr(fc.last_chat, "commands.generic.permission");
        if (help_refused) fprintf(stderr, "  /help at level 0 said: %s\n", fc.last_chat);
        CHECK(!help_refused, "/help at level 0 answered rather than being refused");
        fc.last_chat[0] = 0;
        Buf gc = {0};
        pw_string(&gc, "/gamemode 1");
        fc_send(&fc, CP_CHAT, &gc);
        fc_pump(&fc, 4);
        if (!strstr(fc.last_chat, refused)) fprintf(stderr, "  /gamemode at level 0 said: %s\n", fc.last_chat);
        CHECK(strstr(fc.last_chat, refused) != NULL, "/gamemode at level 0 was refused by its own permission check");

        /* ---- a mod's command (the Lua mods' sc.commands, commands.c's g_mods_command_hook) typed by a served
         * player: it runs on the server as that player, at that player's level, and its reply comes back as chat.
         * The level-0 gate in front of the dispatcher used to answer "no permission" before any mod was asked. */
        g_fake_mod_calls = 0;
        g_fake_mod_who = NULL;
        g_fake_mod_perm = -1;
        g_mods_command_hook = fake_mod_command;
        fc.last_chat[0] = 0;
        Buf mc = {0};
        pw_string(&mc, "/fakemod ping");
        fc_send(&fc, CP_CHAT, &mc);
        fc_pump(&fc, 4);
        g_mods_command_hook = NULL;
        CHECK(g_fake_mod_calls == 1, "the mod's command ran once");
        CHECK(g_fake_mod_who == &sp->p->e && g_fake_mod_perm == 0, "as the served player, at its own level");
        if (!strstr(fc.last_chat, "fakemod ping from ")) fprintf(stderr, "  /fakemod said: %s\n", fc.last_chat);
        CHECK(strstr(fc.last_chat, "fakemod ping from ") != NULL, "its reply reached that player's chat");
    }

    /* ============================================================ statistics, advancements, the recipe book and
     * the scoreboard (server_progress.c) */
    {
        /* ---- the join sequence: SPacketRecipeBook INIT. The advancements wait for the player's first flushDirty,
         * which sends nothing at all to a player that can see none of them yet (PlayerAdvancements.visible) ---- */
        CHECK(!fc.adv_sync_seen, "no SPacketAdvancementInfo for a new player with nothing visible");
        CHECK(fc.recipe_init_seen, "SPacketRecipeBook INIT arrived on join");

        /* ---- statistics: the per-player table is the server's, not the local client's ---- */
        int before = stat_get("stat.playOneMinute");
        fc_pump(&fc, 30);
        CHECK(stat_get("stat.playOneMinute") == before,
              "the served player's play time did not land in the local client's table");
        fc.stats_packets = 0;
        fc.stats_entries = 0;
        Buf rs = {0};
        pw_varint(&rs, 1);                             /* CPacketClientStatus REQUEST_STATS */
        fc_send(&fc, CP_CLIENT_STATUS, &rs);
        fc_wait(&fc, &fc.stats_packets, 1, 6);
        CHECK(fc.stats_packets == 1, "REQUEST_STATS answered with one SPacketStatistics");
        int play = -1, walk = -1;
        for (int i = 0; i < fc.stats_entries; i++) {
            if (!strcmp(fc.stat_names[i], "stat.playOneMinute")) play = fc.stat_values[i];
            if (!strcmp(fc.stat_names[i], "stat.walkOneCm")) walk = fc.stat_values[i];
        }
        CHECK(play > 0, "the player's own play time came back in it");
        CHECK(walk >= 0, "stat.walkOneCm is tracked for a served player");
        /* getDirty: a second request straight afterwards carries only what changed since */
        fc.stats_packets = 0;
        int first_entries = fc.stats_entries;
        Buf rs2 = {0};
        pw_varint(&rs2, 1);
        fc_send(&fc, CP_CLIENT_STATUS, &rs2);
        fc_wait(&fc, &fc.stats_packets, 1, 3);
        CHECK(fc.stats_packets == 1, "the second request was answered too");
        CHECK(fc.stats_entries < first_entries, "the second packet carried only the entries that changed since");

        /* the table is written to <world>/stats/<uuid>.json beside the player data */
        {
            char old[1300];
            snprintf(old, sizeof old, "%s/stats/%s.json", dir, sp->uuid_str);
            remove(old);
        }
        w->read_only = 0;                              /* the test tree is read-only; let this one save through */
        sv_save_player(sp);
        w->read_only = 1;
        {
            char path[1300];
            snprintf(path, sizeof path, "%s/stats/%s.json", dir, sp->uuid_str);
            size_t len = 0;
            char *txt = (char *)file_read(path, &len);
            CHECK(txt != NULL, "the statistics file was written");
            CHECK(txt && strstr(txt, "stat.playOneMinute") != NULL, "it carries the play time");
            free(txt);
        }

        /* ---- advancements: an inventory change grants minecraft:story/root ---- */
        Advancement *root = adv_get("minecraft:story/root");
        CHECK(root != NULL, "minecraft:story/root is in the registry");
        if (root) {
            CHECK(!adv_player_is_done(sp->p, root), "the served player has not earned it yet");
            CHECK(!adv_is_done(root), "and neither has the local client");
            fc.adv_packets = 0;
            fc.adv_last_id[0] = 0;
            fc.adv_saw_root = 0;
            fc.adv_saw_chat = 0;
            fc.last_chat[0] = 0;
            for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
            sp->p->main[0] = stack_make(58, 1, 0);     /* a crafting table: story/root's one criterion */
            sp->p->main[1] = stack_make(4, 1, 0);      /* cobblestone: story/mine_stone, which does announce */
            fc_pump(&fc, 6);
            CHECK(adv_player_is_done(sp->p, root), "the inventory trigger granted it to the served player");
            CHECK(!adv_is_done(root), "the local client's progress was left alone");
            CHECK(fc.adv_packets >= 1 && !fc.adv_first_sync, "an SPacketAdvancementInfo without firstSync went out");
            CHECK(fc.adv_added >= 2, "carrying the definitions of story/root and of the children it made visible");
            CHECK(fc.adv_saw_root, "one of them was story/root, with its criterion obtained");
            CHECK(fc.adv_saw_chat, "the completion was announced to the player list");
            /* the progress file is the player's own */
            w->read_only = 0;                          /* the test tree is read-only; let this one save through */
            sv_save_player(sp);
            w->read_only = 1;
            char path[1300];
            snprintf(path, sizeof path, "%s/advancements/%s.json", dir, sp->uuid_str);
            size_t len = 0;
            char *txt = (char *)file_read(path, &len);
            CHECK(txt != NULL, "the advancement file was written");
            CHECK(txt && strstr(txt, "story/root") != NULL, "it carries the advancement just earned");
            CHECK(txt && strstr(txt, "\"done\": true") != NULL, "with done: true, read off this player's own progress");
            free(txt);
            /* ---- /reload: saveAllPlayerData, AdvancementManager.reload, then every PlayerAdvancements.reload -
             * its file read back against the new list, and a firstSync with everything visible again ---- */
            fc.adv_sync_seen = 0;
            fc.adv_sync_added = 0;
            fc.adv_saw_root = 0;
            w->read_only = 0;
            sv_console_command("reload");
            fc_pump(&fc, 4);
            w->read_only = 1;
            root = adv_get("minecraft:story/root");    /* the list was made again */
            CHECK(root && adv_player_is_done(sp->p, root), "/reload read the player's progress back");
            CHECK(fc.adv_sync_seen && fc.adv_sync_added >= 2 && fc.adv_saw_root, "and sent it all again as a firstSync");
        }

        /* ---- the recipe book: unlocking one sends SPacketRecipeBook ADD ---- */
        fc.recipe_packets = 0;
        adv_trigger_recipe_unlocked(sp->p, "minecraft:stick");
        fc_wait(&fc, &fc.recipe_packets, 1, 4);
        CHECK(fc.recipe_packets >= 1 && fc.recipe_state == 1, "unlocking a recipe sent an ADD");
        CHECK(fc.recipe_count == 1, "carrying the one recipe");
        CHECK(adv_player_recipe_unlocked(sp->p, "minecraft:stick"), "the server's book has it");
        CHECK(!adv_recipe_unlocked("minecraft:stick"), "the local client's book does not");
        /* CPacketRecipeInfo SETTINGS round-trips into the player's own book */
        Buf ri = {0};
        pw_varint(&ri, 1);
        pw_bool(&ri, 1);
        pw_bool(&ri, 1);
        fc_send(&fc, CP_RECIPE_INFO, &ri);
        fc_pump(&fc, 3);
        CHECK(adv_player_recipe_book_gui_open(sp->p), "CPacketRecipeInfo set isGuiOpen");
        CHECK(adv_player_recipe_book_filtering(sp->p), "and isFilteringCraftable");
        /* it is saved inside the player's own NBT, like vanilla's RecipeBookServer */
        {
            Nbt *book = adv_player_recipe_book_write(sp->p, "recipeBook");
            CHECK(book != NULL && nbt_get(book, "recipes") != NULL, "the book writes a \"recipes\" list");
            nbt_free(book);
        }

        /* ---- the scoreboard: ServerScoreboard's broadcast points become packets ---- */
        fc.sb_objective_packets = 0;
        fc.sb_display_packets = 0;
        fc.sb_score_packets = 0;
        fc.sb_team_packets = 0;
        sv_console_command("scoreboard objectives add svtest dummy Server Test");
        sv_console_command("scoreboard objectives setdisplay sidebar svtest");
        fc_wait(&fc, &fc.sb_objective_packets, 1, 4);
        CHECK(fc.sb_objective_packets >= 1, "SPacketScoreboardObjective reached the player");
        CHECK(!strcmp(fc.sb_last_objective, "svtest"), "naming the objective");
        CHECK(fc.sb_display_packets >= 1 && fc.sb_last_display_slot == 1, "SPacketDisplayObjective for the sidebar");
        {
            char cmd[128];
            snprintf(cmd, sizeof cmd, "scoreboard players set %s svtest 7", sp->name);
            sv_console_command(cmd);
        }
        fc_wait(&fc, &fc.sb_score_packets, 1, 4);
        CHECK(fc.sb_score_packets >= 1, "SPacketUpdateScore reached the player");
        CHECK(fc.sb_last_score_value == 7, "with the score that was set");
        sv_console_command("scoreboard teams add svteam");
        fc_wait(&fc, &fc.sb_team_packets, 1, 4);
        CHECK(fc.sb_team_packets >= 1, "SPacketTeams reached the player");
        CHECK(!strcmp(fc.sb_last_team, "svteam"), "naming the team");
        /* a player joining later is sent the whole thing (PlayerList.sendScoreboard) */
        fc.sb_objective_packets = 0;
        fc.sb_team_packets = 0;
        sv_send_scoreboard(sp);
        fc_wait(&fc, &fc.sb_objective_packets, 1, 3);
        CHECK(fc.sb_objective_packets >= 1 && fc.sb_team_packets >= 1, "sendScoreboard resent everything");
        sv_console_command("scoreboard objectives remove svtest");
        sv_console_command("scoreboard teams remove svteam");
        fc_pump(&fc, 3);
    }

    /* ---- /gamemode reaches the client ----
     * CommandGameMode runs EntityPlayerMP.setGameType, which sends SPacketChangeGameState(3, mode) and the
     * player-list update as well as setting the capabilities. Setting the server player alone leaves the client
     * on its old game_type, and player_click_block then refuses to break blocks. */
    {
        int was = sp->p->game_type;
        fc.game_states = 0;
        fc.last_game_state_reason = -1;
        fc.last_game_state_value = -1.0f;
        char gm[128];
        snprintf(gm, sizeof gm, "gamemode 0 %s", sp->name);
        sv_console_command(gm);
        fc_pump(&fc, 3);
        CHECK(sp->p->game_type == 0, "/gamemode changed the server player's game type");
        CHECK(fc.last_game_state_reason == 3 && fc.last_game_state_value == 0.0f,
              "/gamemode sent SPacketChangeGameState(3) so the client follows");
        sv_player_set_game_type(sp, was);
        fc_pump(&fc, 2);
    }

    /* ============================================================ fall damage, vehicles, spectating and maps */
    {
        /* ---- handleFalling: a remote player takes fall damage like a local one ---- */
        sv_player_set_game_type(sp, 0);                 /* survival */
        sp->p->e.health = 20.0f;
        sp->p->dead = 0;
        double fx = sp->p->e.posX, fz = sp->p->e.posZ;
        int ground = world_get_height(w, (int)floor(fx), (int)floor(fz));
        sv_set_player_location(sp, fx, (double)ground + 20.0, fz, 0.0f, 0.0f, 0);
        fc_pump(&fc, 3);
        Buf ct = {0};
        pw_varint(&ct, fc.teleport_id);
        fc_send(&fc, CP_CONFIRM_TELEPORT, &ct);
        fc_pump(&fc, 3);
        CHECK(sp->p->e.fallDistance == 0.0f, "the teleport left no fall distance behind");
        /* fall in four steps, then land */
        for (int step = 1; step <= 4; step++) {
            Buf mv = {0};
            pw_f64(&mv, fx);
            pw_f64(&mv, (double)ground + 20.0 - (double)step * 5.0);
            pw_f64(&mv, fz);
            pw_bool(&mv, 0);
            fc_send(&fc, CP_PLAYER_POSITION, &mv);
            fc_pump(&fc, 2);
        }
        CHECK(sp->p->e.fallDistance > 15.0f, "the movement packets accumulated fall distance");
        float hp_before = sp->p->e.health;
        Buf land = {0};
        pw_f64(&land, fx);
        pw_f64(&land, (double)ground);
        pw_f64(&land, fz);
        pw_bool(&land, 1);
        fc_send(&fc, CP_PLAYER_POSITION, &land);
        fc_pump(&fc, 3);
        CHECK(sp->p->e.health < hp_before, "landing dealt fall damage");
        CHECK(sp->p->e.fallDistance == 0.0f, "and reset the fall distance");
        sp->p->e.health = 20.0f;
        sv_player_set_game_type(sp, 1);
    }
    {
        /* ---- elytra: CPacketEntityAction START_FALL_FLYING (NetHandlerPlayServer.processEntityAction) starts a
         * glide only in the air, falling, with a usable elytra in the chest slot; the flag (Entity flags bit 7)
         * reaches the player's own client through its metadata, and while it is on processPlayer's speed check
         * allows 300 instead of 100 ----
         * the player is on the ground where the fall above landed it */
        sv_player_set_game_type(sp, 0);
        Player *pp = sp->p;
        double fx = pp->e.posX, fz = pp->e.posZ;
        int ground = world_get_height(w, (int)floor(fx), (int)floor(fz));
        ItemStack old_chest = pp->armor[2];
        memset(&pp->armor[2], 0, sizeof pp->armor[2]);
        const Item *ely = item_by_id(443);
        int ely_max = ely ? ely->max_damage : 0;
        Buf ef = {0};
        pw_varint(&ef, pp->e.id);
        pw_varint(&ef, EA_START_FALL_FLYING);
        pw_varint(&ef, 0);
        Buf efc = {0};
        pw_bytes(&efc, ef.data, ef.len);       /* the packet is sent several times: fc_send frees what it sends */
        pp->armor[2] = stack_make(443, 1, 0);
        CHECK(pp->e.onGround, "elytra: the player stands on the ground");
        fc_send(&fc, CP_ENTITY_ACTION, &ef);
        fc_pump(&fc, 2);
        /* each refused START_FALL_FLYING has to have been handled before the test changes what it would see: one
         * the socket delivered a tick late found the next setup instead - e2 the good elytra, which started the
         * glide that e3 then ended (the else branch), and the elytra checks below failed now and then */
        fc_barrier(&fc, pp);
        CHECK(!entity_is_elytra_flying(&pp->e), "elytra: START_FALL_FLYING on the ground is refused");
        /* up into the air and falling: the server's own motion (EntityPlayerMP's travel) is what motionY < 0 reads */
        sv_set_player_location(sp, fx, (double)ground + 40.0, fz, 0.0f, 0.0f, 0);
        fc_pump(&fc, 2);
        Buf ct = {0};
        pw_varint(&ct, fc.teleport_id);
        fc_send(&fc, CP_CONFIRM_TELEPORT, &ct);
        fc_pump(&fc, 2);
        double y = (double)ground + 40.0;
        for (int step = 0; step < 3; step++) {
            y -= 0.5;
            Buf mv = {0};
            pw_f64(&mv, fx); pw_f64(&mv, y); pw_f64(&mv, fz); pw_bool(&mv, 0);
            fc_send(&fc, CP_PLAYER_POSITION, &mv);
            fc_pump(&fc, 1);
        }
        CHECK(!pp->e.onGround && pp->e.motionY < 0.0, "elytra: the server sees the player falling");
        /* without an elytra, and with a broken one (ItemElytra.isUsable: damage < max - 1), nothing happens */
        stack_free(&pp->armor[2]);
        memset(&pp->armor[2], 0, sizeof pp->armor[2]);
        Buf e1 = {0};
        pw_bytes(&e1, efc.data, efc.len);
        fc_send(&fc, CP_ENTITY_ACTION, &e1);
        fc_pump(&fc, 1);
        fc_barrier(&fc, pp);
        CHECK(!entity_is_elytra_flying(&pp->e), "elytra: no glide without an elytra on");
        pp->armor[2] = stack_make(443, 1, ely_max - 1);
        Buf e2 = {0};
        pw_bytes(&e2, efc.data, efc.len);
        fc_send(&fc, CP_ENTITY_ACTION, &e2);
        fc_pump(&fc, 1);
        fc_barrier(&fc, pp);
        CHECK(ely_max > 0 && !entity_is_elytra_flying(&pp->e), "elytra: no glide on a broken elytra");
        stack_free(&pp->armor[2]);
        pp->armor[2] = stack_make(443, 1, 0);
        fc.self_flags = 0;
        Buf e3 = {0};
        pw_bytes(&e3, efc.data, efc.len);
        fc_send(&fc, CP_ENTITY_ACTION, &e3);
        for (int k = 0; k < 50 && !(fc.self_flags & 0x80); k++) fc_pump(&fc, 1);
        fc_pump(&fc, 1);
        CHECK(entity_is_elytra_flying(&pp->e), "elytra: START_FALL_FLYING while falling with an elytra starts the glide");
        CHECK(fc.self_flags & 0x80, "elytra: the flag reached the player's own client");
        /* gliding speeds: 15 blocks a packet (225 > 100, < 300) passes the speed check while the flag is on */
        double gx = fx;
        for (int step = 0; step < 2; step++) {
            gx += 15.0;
            y -= 1.0;
            Buf mv = {0};
            pw_f64(&mv, gx); pw_f64(&mv, y); pw_f64(&mv, fz); pw_bool(&mv, 0);
            fc_send(&fc, CP_PLAYER_POSITION, &mv);
            /* one packet a tick, as a client sends them: over a socket two sent a pump apart can land in one tick,
             * and then the second is 30 blocks from that tick's first good position */
            for (int k = 0; k < 50 && fabs(pp->e.posX - gx) > 1.0e-6 && !sp->has_target; k++) fc_pump(&fc, 1);
            fc_pump(&fc, 1);
        }
        CHECK(fabs(pp->e.posX - gx) < 1.0e-6 && !sp->has_target, "elytra: a glide of 15 blocks a tick is not \"moved too quickly\"");
        CHECK(entity_is_elytra_flying(&pp->e), "elytra: and the glide goes on");
        /* updateElytra wears it out by 1 every 20 ticks of flight */
        fc_pump(&fc, 22);
        CHECK(entity_is_elytra_flying(&pp->e) && pp->armor[2].damage >= 1, "elytra: a glide wears the elytra");
        /* a second START_FALL_FLYING while gliding is the else branch: clearElytraFlying */
        Buf e4 = {0};
        pw_bytes(&e4, efc.data, efc.len);
        fc_send(&fc, CP_ENTITY_ACTION, &e4);
        for (int k = 0; k < 50 && entity_is_elytra_flying(&pp->e); k++) fc_pump(&fc, 1);
        CHECK(!entity_is_elytra_flying(&pp->e), "elytra: START_FALL_FLYING while already gliding ends the glide");
        /* and without the flag the same step is refused */
        int tid = fc.teleport_id;
        Buf mv = {0};
        pw_f64(&mv, gx + 15.0); pw_f64(&mv, y - 1.0); pw_f64(&mv, fz); pw_bool(&mv, 0);
        fc_send(&fc, CP_PLAYER_POSITION, &mv);
        for (int k = 0; k < 50 && fc.teleport_id == tid; k++) fc_pump(&fc, 1);
        fc_pump(&fc, 2);
        CHECK(fabs(pp->e.posX - gx) < 1.0e-6 && fc.teleport_id != tid, "elytra: the same step without the glide moved too quickly");
        CHECK(!(fc.self_flags & 0x80), "elytra: the cleared flag reached the client too");
        /* back on the ground: landing ends a glide, and a START_FALL_FLYING there clears it */
        sv_set_player_location(sp, fx, (double)ground, fz, 0.0f, 0.0f, 0);
        fc_pump(&fc, 2);
        Buf ct2 = {0};
        pw_varint(&ct2, fc.teleport_id);
        fc_send(&fc, CP_CONFIRM_TELEPORT, &ct2);
        fc_pump(&fc, 1);
        Buf land = {0};
        pw_f64(&land, fx); pw_f64(&land, (double)ground); pw_f64(&land, fz); pw_bool(&land, 1);
        fc_send(&fc, CP_PLAYER_POSITION, &land);
        fc_pump(&fc, 2);
        entity_living(&pp->e)->fall_flying = 1;
        fc_send(&fc, CP_ENTITY_ACTION, &efc);
        fc_pump(&fc, 2);
        CHECK(!entity_is_elytra_flying(&pp->e), "elytra: START_FALL_FLYING on the ground clears the flag");
        stack_free(&pp->armor[2]);
        pp->armor[2] = old_chest;
        pp->e.health = 20.0f;
        sv_player_set_game_type(sp, 1);
        fc_pump(&fc, 2);
    }
    {
        /* ---- vehicles: the client drives the boat and the server follows (CPacketVehicleMove) ---- */
        double bx3 = sp->p->e.posX + 1.0, bz3 = sp->p->e.posZ;
        Entity *boat = entity_summon(w, "boat", bx3, sp->p->e.posY, bz3);
        CHECK(boat != NULL, "a boat was spawned within reach");
        if (boat) {
            Buf ride = {0};
            pw_varint(&ride, boat->id);
            pw_varint(&ride, 0);                        /* INTERACT */
            pw_varint(&ride, 0);                        /* main hand */
            fc_send(&fc, CP_USE_ENTITY, &ride);
            fc_pump(&fc, 4);
            CHECK(sp->p->e.riding == boat, "right-clicking the boat mounted the player");
            if (sp->p->e.riding == boat) {
                fc.move_vehicle_packets = 0;
                double nx3 = boat->posX + 2.0;
                Buf vm = {0};
                pw_f64(&vm, nx3);
                pw_f64(&vm, boat->posY);
                pw_f64(&vm, boat->posZ);
                pw_f32(&vm, 0.0f);
                pw_f32(&vm, 0.0f);
                fc_send(&fc, CP_VEHICLE_MOVE, &vm);
                fc_pump(&fc, 3);
                CHECK(fabs(boat->posX - nx3) < 1.0e-6, "CPacketVehicleMove moved the boat on the server");
                CHECK(fc.move_vehicle_packets == 0, "and was not refused");
                /* too far in one packet: refused, and the server sends the boat back */
                Buf far_move = {0};
                pw_f64(&far_move, boat->posX + 500.0);
                pw_f64(&far_move, boat->posY);
                pw_f64(&far_move, boat->posZ);
                pw_f32(&far_move, 0.0f);
                pw_f32(&far_move, 0.0f);
                fc_send(&fc, CP_VEHICLE_MOVE, &far_move);
                fc_wait(&fc, &fc.move_vehicle_packets, 1, 3);
                CHECK(fc.move_vehicle_packets == 1, "a jump of 500 blocks was refused with SPacketMoveVehicle");
                CHECK(fabs(boat->posX - nx3) < 1.0e-6, "and the boat did not move");
                /* CPacketInput only counts while riding */
                Buf in = {0};
                pw_f32(&in, 0.5f);
                pw_f32(&in, 1.0f);
                pw_u8(&in, 1);
                fc_send(&fc, CP_INPUT, &in);
                fc_pump(&fc, 2);
                /* onLivingUpdate takes 2 % off every tick until the next CPacketInput, as vanilla's does */
                CHECK(sp->p->e.moveForward > 0.9f && sp->p->e.moveForward <= 1.0f, "CPacketInput set moveForward on the server");
                CHECK(sp->p->e.isJumping, "and isJumping");
                /* CPacketSteerBoat sets the paddles */
                Buf sb = {0};
                pw_bool(&sb, 1);
                pw_bool(&sb, 0);
                fc_send(&fc, CP_STEER_BOAT, &sb);
                fc_pump(&fc, 2);
                CHECK(entity_get_int(boat, "boat.paddle_left_moving", 0) == 1, "the left paddle is moving");
                CHECK(entity_get_int(boat, "boat.paddle_right_moving", 1) == 0, "the right one is not");
            }
            entity_dismount(&sp->p->e);
            boat->isDead = 1;
            fc_pump(&fc, 3);
        }
    }
    {
        /* ---- spectating: a spectator's attack (CPacketUseEntity ATTACK -> EntityPlayerMP.attackTargetEntity-
         * WithCurrentItem -> setSpectatingEntity) puts the camera on an entity; sneaking or the entity's death
         * gives it back. CPacketSpectate (the spectator menu) is a teleport, into another world if need be. ---- */
        Entity *target = world_spawn_mob_at(w, "cow", sp->p->e.posX + 3.0, sp->p->e.posY, sp->p->e.posZ);
        CHECK(target != NULL, "a cow to spectate");
        /* with its AI on, the cow wanders during the very tick the camera syncs the player to it, and
         * whether the two end the tick on the same posX depends on the wander the world RNG rolled -
         * about one run in forty. The camera is what is under test here, not EntityAIWander. */
        if (target && entity_living(target)) entity_living(target)->no_ai = 1;
        if (target) {
            /* EntityPlayerMP.isSpectatedByPlayer: once it is a spectator, the other players stop tracking it
             * (setGameType -> markPotionsDirty -> updatePotionMetadata -> EntityTracker.updateVisibility) */
            ServerPlayer *other = NULL;
            for (int i = 0; i < g_server.player_count; i++)
                if (g_server.players[i] != sp && g_server.players[i]->p && g_server.players[i]->p->e.world == w) other = g_server.players[i];
            int other_tracked = other && sv_track_is_tracking(other, &sp->p->e);
            sv_player_set_game_type(sp, 3);              /* spectator */
            fc_pump(&fc, 2);
            if (other_tracked)
                CHECK(!sv_track_is_tracking(other, &sp->p->e), "a spectator is no longer tracked by a non-spectator");
            else
                fprintf(stderr, "  (no other player tracked the spectator: the visibility check was skipped)\n");
            fc.camera_packets = 0;
            int extra_cameras = g_extra_cameras;
            Buf atk = {0};
            pw_varint(&atk, target->id);
            pw_varint(&atk, 1);                          /* ATTACK */
            fc_send(&fc, CP_USE_ENTITY, &atk);
            fc_wait(&fc, &fc.camera_packets, 1, 4);
            CHECK(fc.camera_packets == 1, "a spectator's attack sent SPacketCamera");
            CHECK(g_extra_cameras == extra_cameras, "to the spectator only, not to the other player");
            CHECK(fc.camera_entity == target->id, "pointing at the entity it hit");
            CHECK(sp->spectating == target, "the server remembers what the camera is on");
            CHECK(entity_living(target) && target->health == entity_max_health(target), "and the cow took no damage");
            /* the camera follows the target */
            target->posX += 4.0;
            fc_pump(&fc, 3);
            CHECK(fabs(sp->p->e.posX - target->posX) < 1.0e-6, "the player follows the entity it spectates");
            /* sneaking lets go */
            fc.camera_packets = 0;
            Buf sn = {0};
            pw_varint(&sn, sp->p->e.id);
            pw_varint(&sn, EA_START_SNEAKING);
            pw_varint(&sn, 0);
            fc_send(&fc, CP_ENTITY_ACTION, &sn);
            fc_pump(&fc, 3);
            CHECK(sp->spectating == NULL, "sneaking hands the camera back");
            CHECK(fc.camera_packets == 1 && fc.camera_entity == sp->p->e.id, "with an SPacketCamera for the player itself");
            Buf us = {0};
            pw_varint(&us, sp->p->e.id);
            pw_varint(&us, EA_STOP_SNEAKING);
            pw_varint(&us, 0);
            fc_send(&fc, CP_ENTITY_ACTION, &us);
            fc_pump(&fc, 2);
            /* and the target's death lets go */
            Buf atk2 = {0};
            pw_varint(&atk2, target->id);
            pw_varint(&atk2, 1);
            fc_send(&fc, CP_USE_ENTITY, &atk2);
            fc_pump(&fc, 3);
            CHECK(sp->spectating == target, "spectating the cow again");
            fc.camera_packets = 0;
            target->isDead = 1;
            fc_pump(&fc, 3);
            CHECK(sp->spectating == NULL, "a dead target hands the camera back");
            CHECK(fc.camera_packets == 1, "again with an SPacketCamera for the player itself");

            /* CPacketSpectate: no camera, a teleport onto the entity - here the host player */
            Entity *he = &host->p->e;
            uint8_t uu[16];
            for (int i = 0; i < 8; i++) uu[i] = (uint8_t)(he->uuid_most >> (56 - i * 8));
            for (int i = 0; i < 8; i++) uu[8 + i] = (uint8_t)(he->uuid_least >> (56 - i * 8));
            fc.camera_packets = 0;
            int tp_before = fc.teleport_id;
            Buf spc = {0};
            pw_uuid(&spc, uu);
            fc_send(&fc, CP_SPECTATE, &spc);
            fc_pump(&fc, 3);
            CHECK(fc.camera_packets == 0, "CPacketSpectate sends no SPacketCamera");
            CHECK(sp->spectating == NULL, "and leaves no camera behind");
            CHECK(fc.teleport_id != tp_before, "it teleports the spectator (SPacketPlayerPosLook)");
            CHECK(fabs(fc.pos[0] - he->posX) < 1.0e-6 && fabs(fc.pos[2] - he->posZ) < 1.0e-6, "to the entity's position");
            {
                Buf ct = {0};
                pw_varint(&ct, fc.teleport_id);
                fc_send(&fc, CP_CONFIRM_TELEPORT, &ct);
                fc_pump(&fc, 2);
            }
            /* an entity in another world: handleSpectate moves the spectator there itself */
            World *nether = sv_world_open(-1);
            CHECK(nether != NULL, "the Nether opened");
            Entity *pig_n = nether ? world_spawn_mob_at(nether, "pig", 8.5, 70.0, 8.5) : NULL;
            if (pig_n && entity_living(pig_n)) entity_living(pig_n)->no_ai = 1;
            CHECK(pig_n != NULL, "a pig in the Nether");
            if (pig_n) {
                int respawns_before = fc.respawns;
                uint8_t pu[16];
                for (int i = 0; i < 8; i++) pu[i] = (uint8_t)(pig_n->uuid_most >> (56 - i * 8));
                for (int i = 0; i < 8; i++) pu[8 + i] = (uint8_t)(pig_n->uuid_least >> (56 - i * 8));
                Buf spn = {0};
                pw_uuid(&spn, pu);
                fc_send(&fc, CP_SPECTATE, &spn);
                fc_pump(&fc, 4);
                CHECK(fc.respawns == respawns_before + 1 && fc.respawn_dim == -1, "spectating into the Nether sent SPacketRespawn(-1)");
                CHECK(sp->p->e.world == nether, "and the spectator is in the Nether's entity list");
                CHECK(fabs(fc.pos[0] - pig_n->posX) < 1.0e-6 && fabs(fc.pos[2] - pig_n->posZ) < 1.0e-6, "at the pig");
                /* done with the pig: it goes now, while the spectator still holds its chunk. Not once the spectator
                 * has left: with nobody watching it any more, the Nether's ChunkProviderServer.tick unloads the
                 * pig's chunk (world_unload_far_chunks - a tick or two later, depending on its 2 ms budget), the
                 * pig is saved with it and freed (world_remove_dead_entities), and pig_n dangles. Setting isDead
                 * through it then wrote into the freed block (every run, under AddressSanitizer), which the Windows
                 * heap sometimes found corrupt a while later: the crash after "gen: 2 terrain generation worker(s)
                 * for dimension -1", the last line logged before it. */
                pig_n->isDead = 1;
                pig_n = NULL;
                Buf ct = {0};
                pw_varint(&ct, fc.teleport_id);
                fc_send(&fc, CP_CONFIRM_TELEPORT, &ct);
                fc_pump(&fc, 2);
                /* and back to the host in the overworld */
                Buf spb = {0};
                pw_uuid(&spb, uu);
                fc_send(&fc, CP_SPECTATE, &spb);
                fc_pump(&fc, 4);
                CHECK(fc.respawns == respawns_before + 2 && fc.respawn_dim == 0, "and back to the overworld with SPacketRespawn(0)");
                CHECK(sp->p->e.world == w, "into the overworld's entity list");
                Buf ct2 = {0};
                pw_varint(&ct2, fc.teleport_id);
                fc_send(&fc, CP_CONFIRM_TELEPORT, &ct2);
                fc_pump(&fc, 2);
            }
            sv_player_set_game_type(sp, 1);
        }
    }
    {
        /* ---- filled maps: SPacketMaps for what the player carries ---- */
        for (int i = 0; i < 36; i++) { stack_free(&sp->p->main[i]); memset(&sp->p->main[i], 0, sizeof sp->p->main[i]); }
        stack_free(&sp->p->cursor);
        memset(&sp->p->cursor, 0, sizeof sp->p->cursor);
        w->read_only = 0;                                /* maps_unique_id writes idcounts.dat */
        sp->p->main[0] = maps_setup_new_map(w, sp->p->e.posX, sp->p->e.posZ, 3, 1, 0);
        w->read_only = 1;
        sp->p->current_item = 0;
        fc.map_packets = 0;
        fc.map_first_columns = fc.map_first_rows = -1;
        fc_wait(&fc, &fc.map_packets, 1, 6);
        CHECK(fc.map_packets >= 1, "carrying a filled map sent SPacketMaps");
        CHECK(fc.map_id == sp->p->main[0].damage, "for the map the player is holding");
        CHECK(fc.map_first_columns == 128 && fc.map_first_rows == 128,
              "the first packet carried the whole map (MapInfo starts dirty over 0..127)");
        CHECK(fc.map_decos >= 1, "with the player's own marker on it");
        /* the exploration loads or generates the chunks it reaches (World.getChunk), so the map keeps changing until
         * every column has been scanned (16 ticks of MapInfo.step); after that only decorations go out */
        for (int k = 0; k < 80 && !(fc.map_packets > 1 && fc.map_columns == 0); k++) fc_pump(&fc, 1);
        CHECK(fc.map_packets > 1 && fc.map_columns == 0,
              "later packets carry decorations only (MapInfo.getPacket every fifth tick)");
    }
    stack_free(&empty);

    /* ============================================================ SPacketServerDifficulty for every world */
    {
        int was = w->info.difficulty;
        fc.difficulties = 0;
        server_set_difficulty_for_all_worlds(was == 3 ? 2 : 3);
        fc_wait(&fc, &fc.difficulties, 1, 1);
        CHECK(fc.difficulties >= 1 && fc.difficulty == (was == 3 ? 2 : 3), "a difficulty change reached the client");
        CHECK(sv_world(-1) && sv_world(-1)->info.difficulty == (was == 3 ? 2 : 3), "and every world has it");
        /* IntegratedServer.setDifficultyForAllWorlds sets the client's WorldInfo too, so the IntegratedServer.tick
         * check after the command's tick does not take the client's old difficulty for a change and put it back
         * (it did: /difficulty never held in single player, the log saying "Changing difficulty to NORMAL, from
         * HARD") */
        server_set_client_difficulty(was, 0);
        server_set_difficulty_for_all_worlds(was == 3 ? 1 : 3);
        fc_pump(&fc, 3);
        CHECK(w->info.difficulty == (was == 3 ? 1 : 3), "a difficulty set by the server holds over the next ticks");
        server_set_difficulty_for_all_worlds(was);
        fc_pump(&fc, 1);
    }

    /* ============================================================ commands across dimensions */
    {
        World *nether = sv_world(-1);
        int64_t t0 = w->info.world_time;
        /* CommandTime sets every world's time - the Nether's DerivedWorldInfo ignores it, so it is the overworld's */
        if (nether) commands_execute_console_in(g_server.g, nether, "time set 6000");
        fc_pump(&fc, 1);
        CHECK(nether && w->info.world_time >= 6000 && w->info.world_time <= 6001, "/time set from the Nether sets the overworld's time");
        w->info.world_time = t0;
        /* CommandExecuteAt runs its command in the entity's world (CommandSenderWrapper.getEntityWorld), and a
         * selector's UUID is looked up in every world (MinecraftServer.getEntityFromUuid) */
        if (nether) {
            world_get_chunk(nether, 0, 0);
            commands_execute_console_in(g_server.g, nether, "summon armor_stand 0.5 70 0.5 {Tags:[\"exe\"],NoGravity:1b}");
            commands_execute_console_in(g_server.g, w, "execute @e[tag=exe] ~ ~ ~ setblock ~ ~2 ~ gold_block");
            CHECK(BS_ID(world_get_state(nether, 0, 72, 0)) == 41 && BS_ID(world_get_state(w, 0, 72, 0)) != 41,
                  "/execute from the overworld at an entity in the Nether acts in the Nether");
            commands_execute_console_in(g_server.g, w, "kill @e[tag=exe]");
            commands_execute_console_in(g_server.g, nether, "setblock 0 72 0 air");
        }
    }

    /* ============================================================ EntityPlayerMP.trySleep (SPacketUseBed) */
    {
        int bx = (int)floor(sp->p->e.posX) + 1, by = (int)floor(sp->p->e.posY), bz = (int)floor(sp->p->e.posZ);
        int64_t time0 = w->info.world_time;
        int skylight0 = w->skylight_subtracted;
        w->info.world_time = 18000;
        w->skylight_subtracted = 11;                      /* night: World.isDaytime() is false */
        world_set_state(w, bx, by, bz, block_state_from_legacy(26, 3), 3);       /* the foot, facing east */
        world_set_state(w, bx + 1, by, bz, block_state_from_legacy(26, 11), 3);  /* the head */
        int player_try_sleep(Entity *e, int x, int y, int z);
        fc.use_beds = 0;
        int r = player_try_sleep(&sp->p->e, bx + 1, by, bz);
        fc_wait(&fc, &fc.use_beds, 1, 1);
        CHECK(r == 0, "the player went to bed");
        CHECK(fc.use_beds >= 1 && fc.use_bed_eid == sp->p->e.id && fc.use_bed_pos[0] == bx + 1 && fc.use_bed_pos[2] == bz,
              "its own client was sent SPacketUseBed with its entity id and the bed");
        void player_wake_up(Player *p);
        player_wake_up(sp->p);
        w->info.world_time = time0;
        w->skylight_subtracted = skylight0;
        world_set_state(w, bx, by, bz, 0, 3);
        world_set_state(w, bx + 1, by, bz, 0, 3);
        fc_pump(&fc, 2);
    }

    /* ============================================================ remote combat (CPacketUseEntity ATTACK) */
    double kx = sp->p->e.posX + 1.0, ky = sp->p->e.posY, kz = sp->p->e.posZ;
    Entity *cow = world_spawn_mob_at(w, "cow", kx, ky, kz);
    CHECK(cow != NULL, "a cow was spawned within reach");
    if (cow) {
        float before_hp = cow->health;
        fc.animations = 0;
        fc.sounds = 0;
        Buf atk = {0};
        pw_varint(&atk, cow->id);
        pw_varint(&atk, 1);                       /* ATTACK */
        fc_send(&fc, CP_USE_ENTITY, &atk);
        fc_pump(&fc, 4);
        CHECK(cow->health < before_hp, "the attack took health off the cow");
        CHECK(cow->hurtTime > 0, "the cow was hurt (EntityLivingBase.attackEntityFrom)");
        /* the hurt sound the world raised became SPacketSoundEffect for the watching player */
        CHECK(fc.sounds > 0, "World.playSound reached the client as SPacketSoundEffect");
        CHECK(fc.crit_anims == 0, "a hit standing on the ground is no critical hit");
        /* a falling, fully cooled hit is critical: EntityPlayerMP.onCriticalHit sends SPacketAnimation(target, 4)
         * to the attacker's trackers and to the attacker itself */
        fc_pump(&fc, 25);
        if (cow->health > 0.0f) {
            /* attackTargetEntityWithCurrentItem straight on the server's EntityPlayerMP, in the air: through a
             * CPacketUseEntity the player's own server-side tick could land it on the ground first */
            void player_attack_entity(Player *p, Entity *target);
            sp->p->e.onGround = 0;
            sp->p->e.fallDistance = 1.0f;
            sp->p->e.sprinting = 0;
            sp->p->ticks_since_last_swing = 100;
            player_attack_entity(sp->p, cow);
            fc_pump(&fc, 4);
            CHECK(fc.crit_anims >= 1 && fc.crit_anim_eid == cow->id && fc.crit_anim_id == 4,
                  "a critical hit sent SPacketAnimation 4 for the target to the attacker");
        }
        CHECK(fc.last_sound_id >= 0, "the sound went out by SoundEvent registry id");
        CHECK(fabs(fc.last_sound_pos[0] - kx) < 4.0 && fabs(fc.last_sound_pos[2] - kz) < 4.0,
              "the sound carries its position (1/8 block fixed point)");
        /* attacking something that can never be attacked is a disconnect, not a silent drop */
        ItemStack junk = stack_make(1, 1, 0);
        Entity *drop_e = entity_spawn_item(w, kx, ky, kz, junk);
        CHECK(drop_e != NULL, "an item entity to attack");
        if (drop_e) {
            Buf bad = {0};
            pw_varint(&bad, drop_e->id);
            pw_varint(&bad, 1);
            fc_send(&fc, CP_USE_ENTITY, &bad);
            fc_pump(&fc, 4);
            CHECK(sv_player_by_name("Tester") == NULL || g_server.player_count == 1,
                  "attacking an EntityItem disconnected the client");
        }
    }
    /* that disconnect ends this connection, so the rest of the test needs a fresh one */
    CHECK(fc_reconnect(&fc, local, "Tester"), "the player rejoined");
    sp = sv_player_by_name("Tester");
    CHECK(sp != NULL, "the rejoined player is in the player list");
    if (!sp || !fc.in_play) { server_stop(); g_test_game.world = NULL; return; }   /* the server owns w and closes it */

    /* ============================================================ the Nether (PlayerList.changePlayerDimension)
     * A real portal under the player's feet, a movement packet so that the server runs doBlockCollisions where
     * player.move(MoverType.PLAYER, ...) does, and then the portal counter of a creative player (getMaxInPortalTime
     * is 1 when damage is disabled) fires on the next tick. */
    /* MinecraftServer.loadAllWorlds: the Nether and the End were opened with the server, not by the first visit */
    CHECK(sv_world(-1) != NULL && sv_world(1) != NULL, "the Nether and the End are open from the start");
    int portal_px, portal_py, portal_pz;
    {
        int px = (int)floor(sp->p->e.posX), pz = (int)floor(sp->p->e.posZ);
        int py = (int)floor(sp->p->e.posY);
        portal_px = px; portal_py = py; portal_pz = pz;
        /* a real 4x5 frame: BlockPortal.neighborChanged tears a portal block out of an incomplete one */
        BState portal = block_state_from_legacy(90, 1);        /* minecraft:portal, axis X */
        BState obsidian = block_state_from_legacy(49, 0);
        for (int dy = -1; dy <= 3; dy++)
            for (int dx = -1; dx <= 2; dx++) {
                int frame = dx == -1 || dx == 2 || dy == -1 || dy == 3;
                world_set_state(w, px + dx, py + dy, pz, frame ? obsidian : portal, 2);
            }
        CHECK(BS_ID(world_get_state(w, px, py, pz)) == 90, "the portal block is standing");
        /* a position packet every tick, as a real client sends: the counter is reset by any tick spent out of
         * the portal (Entity.onEntityUpdate subtracts 4), so it has to be two ticks in a row */
        fc.respawns = 0;
        for (int i = 0; i < 12 && !fc.respawns; i++) {
            Buf mv = {0};
            pw_f64(&mv, sp->p->e.posX);
            pw_f64(&mv, sp->p->e.posY);
            pw_f64(&mv, sp->p->e.posZ);
            pw_bool(&mv, 1);
            fc_send(&fc, CP_PLAYER_POSITION, &mv);
            fc_pump(&fc, 1);
        }
    }
    CHECK(fc.respawns == 1, "the portal sent one SPacketRespawn");
    CHECK(fc.respawn_dim == -1, "SPacketRespawn carries dimension -1");
    CHECK(fc.respawn_gamemode == 1, "SPacketRespawn carries the game mode");
    CHECK(sv_world(-1) != NULL, "the server opened the Nether");
    World *nether = sv_world(-1);
    if (nether) {
        CHECK(nether->dimension == -1, "it really is dimension -1");
        CHECK(nether->derived_from == w, "the Nether reads the overworld's WorldInfo (WorldServerMulti)");
        CHECK(nether->session_lock_time == w->session_lock_time, "one SaveHandler, one session lock");
        CHECK(sp->p->e.world == nether, "the player's entity moved into the Nether's entity list");
        CHECK(sp->p->e.dimension == -1, "the player's dimension field followed");
        CHECK(world_entity_by_id(w, sp->p->e.id) == NULL, "and left the overworld's");
        CHECK(world_entity_by_id(nether, sp->p->e.id) == &sp->p->e, "with the same entity id");
        CHECK(g_server.world_owned[1], "the Nether is the server's own world");
        /* DerivedWorldInfo.getGameRulesInstance: the Nether reads and writes the overworld's GameRules, so a
         * /gamerule in the overworld is what the Nether's entities read in the same tick (they used to keep the
         * copy of the rules the Nether was opened with) - and the readers' parsed rules follow every writer */
        char keep_cram[32], keep_grief[32], keep_inv[32], keep_rts[32];
        snprintf(keep_cram, sizeof keep_cram, "%s", nbt_string(w->info.game_rules, "maxEntityCramming", "24"));
        snprintf(keep_grief, sizeof keep_grief, "%s", nbt_string(w->info.game_rules, "mobGriefing", "true"));
        snprintf(keep_inv, sizeof keep_inv, "%s", nbt_string(w->info.game_rules, "keepInventory", "false"));
        snprintf(keep_rts, sizeof keep_rts, "%s", nbt_string(w->info.game_rules, "randomTickSpeed", "3"));
        int cram0 = gamerule_int_value(nether, "maxEntityCramming", -1), grief0 = gamerule_bool(nether, "mobGriefing", -1);
        CHECK(cram0 == atoi(keep_cram) && grief0 == 1, "the Nether reads the overworld's rules");
        commands_execute_console_in(g_server.g, w, "gamerule maxEntityCramming 3");
        commands_execute_console_in(g_server.g, w, "gamerule mobGriefing false");
        CHECK(gamerule_int_value(nether, "maxEntityCramming", -1) == 3, "/gamerule maxEntityCramming in the overworld reaches the Nether's entities at once");
        CHECK(gamerule_bool(nether, "mobGriefing", -1) == 0, "/gamerule mobGriefing in the overworld reaches the Nether's entities at once");
        CHECK(gamerule_int(sv_world(1), "maxEntityCramming", -1) == 3, "and the End's");
        /* run in the Nether, the command changes the overworld's rules (there is only the one GameRules) */
        commands_execute_console_in(g_server.g, nether, "gamerule maxEntityCramming 5");
        CHECK(gamerule_int_value(w, "maxEntityCramming", -1) == 5 && !strcmp(nbt_string(w->info.game_rules, "maxEntityCramming", ""), "5"),
              "/gamerule run in the Nether sets the overworld's rule");
        /* a command block's /gamerule in the middle of a tick: the very next read has the new value */
        CHECK(gamerule_bool(nether, "doFireTick", -1) == 1, "doFireTick is on");
        commands_execute_in(g_server.g, w, NULL, 0.5, 64.0, 0.5, "gamerule doFireTick false", 2, 0);
        CHECK(gamerule_bool(nether, "doFireTick", -1) == 0, "a command block's /gamerule is seen by the next read");
        commands_execute_in(g_server.g, w, NULL, 0.5, 64.0, 0.5, "gamerule doFireTick true", 2, 0);
        CHECK(gamerule_bool(nether, "doFireTick", -1) == 1, "and its change back");
        /* GameRules.Value.setValue: Boolean.parseBoolean ignores case; getInt is parseInt, or 1/0 from the boolean when
         * the string is no int (setOrCreateGameRule takes any string - a mod's, or /gamerule on a number rule) */
        gamerule_set(nether, "keepInventory", "TRUE");
        CHECK(gamerule_bool(w, "keepInventory", -1) == 1 && gamerule_int(w, "keepInventory", -1) == 1, "TRUE is true (Boolean.parseBoolean)");
        gamerule_set(w, "keepInventory", "yes");
        CHECK(gamerule_bool(nether, "keepInventory", -1) == 0, "yes is false");
        static const struct { const char *v; int n; } INTS[] = {
            {"7", 7}, {"+12", 12}, {"-4", -4}, {"007", 7}, {"abc", 0}, {"TRUE", 1}, {"true", 1}, {"false", 0},
            {" 5", 0}, {"5 ", 0}, {"5x", 0}, {"", 0}, {"-", 0}, {"2147483647", 2147483647}, {"2147483648", 0},
            {"-2147483648", -2147483647 - 1}, {"-2147483649", 0}, {"99999999999999999999", 0}, {"1.5", 0},
        };
        for (size_t i = 0; i < sizeof INTS / sizeof INTS[0]; i++) {
            gamerule_set(w, "randomTickSpeed", INTS[i].v);
            int got = gamerule_int(nether, "randomTickSpeed", -99);
            char what[96];
            snprintf(what, sizeof what, "GameRules.getInt of \"%s\" is %d (got %d)", INTS[i].v, INTS[i].n, got);
            CHECK(got == INTS[i].n, what);
        }
        /* a rule only a mod has: not in the parsed set, read from the NBT, the same parse */
        gamerule_set(nether, "perf2TestRule", "TrUe");
        CHECK(gamerule_bool(w, "perf2TestRule", 0) == 1 && gamerule_int(w, "perf2TestRule", 0) == 1, "a mod's rule parses the same");
        CHECK(gamerule_bool(w, "noSuchRule", 7) == 7 && gamerule_int(nether, "noSuchRule", 8) == 8, "a rule nobody made reads as the default given");
        gamerule_set(w, "maxEntityCramming", keep_cram);
        gamerule_set(w, "mobGriefing", keep_grief);
        gamerule_set(w, "keepInventory", keep_inv);
        gamerule_set(w, "randomTickSpeed", keep_rts);
        nbt_remove(w->info.game_rules, "perf2TestRule");
        /* the weather: WorldServerMulti runs World.calculateInitialWeather through DerivedWorldInfo when it is opened and
         * nothing after that - WorldProviderHell's and WorldProviderEnd's init() never set hasSkyLight, so
         * World.updateWeather returns at once there. The overworld's rain starting or stopping leaves the Nether's
         * strengths where they were (they used to be copied from the overworld every tick). */
        {
            float nr = nether->rain_strength, nt = nether->thunder_strength, npr = nether->prev_rain_strength;
            float er = sv_world(1) ? sv_world(1)->rain_strength : -1.0f;
            float wr = w->rain_strength, wpr = w->prev_rain_strength, wt = w->thunder_strength, wpt = w->prev_thunder_strength;
            int raining = w->info.raining, rain_time = w->info.rain_time, clear_time = w->info.clear_weather_time;
            w->info.raining = !(nr > 0.5f);         /* the other way from what the Nether was opened with */
            w->info.rain_time = 100000;
            w->info.clear_weather_time = 0;
            for (int i = 0; i < 30; i++) world_update_weather(w);
            fc_pump(&fc, 2);                         /* two server ticks of every world: the old copy happened in each */
            CHECK(fabsf(w->rain_strength - wr) > 0.25f, "the overworld's rain strength moved");
            CHECK(nether->rain_strength == nr && nether->thunder_strength == nt && nether->prev_rain_strength == npr,
                  "the Nether's rain and thunder strengths did not follow it");
            CHECK(!sv_world(1) || sv_world(1)->rain_strength == er, "nor did the End's");
            w->info.raining = raining;
            w->info.rain_time = rain_time;
            w->info.clear_weather_time = clear_time;
            w->rain_strength = wr; w->prev_rain_strength = wpr; w->thunder_strength = wt; w->prev_thunder_strength = wpt;
            /* calculateInitialWeather itself: full rain when the overworld's WorldInfo says it rains, full thunder only
             * with the rain, and Java's 0 for the previous strengths, which a world without sky light keeps */
            World *probe = calloc(1, sizeof *probe);
            World *fake = calloc(1, sizeof *fake);
            probe->derived_from = fake;
            fake->info.raining = 1; fake->info.thundering = 1;
            world_initial_weather(probe);
            world_update_weather(probe);
            CHECK(probe->rain_strength == 1.0f && probe->thunder_strength == 1.0f && probe->prev_rain_strength == 0.0f &&
                  probe->prev_thunder_strength == 0.0f, "a dimension opened in a thunderstorm keeps full rain and thunder");
            fake->info.raining = 0;
            world_initial_weather(probe);
            CHECK(probe->rain_strength == 0.0f && probe->thunder_strength == 0.0f, "thunder without rain is none");
            free(probe);
            free(fake);
        }
        /* transferEntityToWorld: 8:1 coordinate scaling, then Teleporter.placeInPortal */
        CHECK(fabs(sp->p->e.posX) < fabs(fc.pos[0]) + 1.0e9, "a position was chosen");
        int nx = (int)floor(sp->p->e.posX), ny = (int)floor(sp->p->e.posY), nz = (int)floor(sp->p->e.posZ);
        int found = 0;
        for (int dy = -2; dy <= 2 && !found; dy++)
            for (int dx = -2; dx <= 2 && !found; dx++)
                for (int dz = -2; dz <= 2 && !found; dz++)
                    if (BS_ID(world_get_state(nether, nx + dx, ny + dy, nz + dz)) == 90) found = 1;
        CHECK(found, "Teleporter built (or found) a portal at the arrival point");
    }
    CHECK(fc.have_pos, "SPacketPlayerPosLook followed the respawn");
    CHECK(fc.effects > 0 && fc.last_effect_type == 1032, "SPacketEffect(1032) - the portal travel sound");
    /* Entity.changeDimension for anything else: an item lying in the overworld's portal comes out in the Nether,
     * as a new entity with the same stack, and the overworld's copy is gone */
    if (nether) {
        /* an item already lying where it arrives (a stack an earlier step left in the Nether) would merge with it
         * (EntityItem.searchForOtherItemsNearby), as in vanilla: none is left there */
        for (int i = 0; i < world_entity_count(nether); i++)
            if (world_entity_at(nether, i)->kind == ENT_ITEM) world_entity_at(nether, i)->isDead = 1;
        ItemStack st = stack_make(264, 3, 0);
        Entity *it = entity_spawn_item(w, portal_px + 0.5, portal_py + 0.05, portal_pz + 0.5, st);
        CHECK(it != NULL, "an item dropped into the portal");
        int item_id = it ? it->id : -1;
        if (it) { it->motionX = it->motionY = it->motionZ = 0.0; it->pickupDelay = 40; }
        Entity *arrived = NULL;
        for (int t = 0; t < 12 && !arrived; t++) {
            fc_pump(&fc, 1);
            for (int i = 0; i < world_entity_count(nether); i++) {
                Entity *e = world_entity_at(nether, i);
                if (e->kind == ENT_ITEM && !e->isDead && e->item.id == 264 && e->item.count >= 3) arrived = e;   /* (or merged with another stack) */
            }
        }
        CHECK(arrived != NULL, "the item travelled to the Nether (Entity.changeDimension)");
        CHECK(world_entity_by_id(w, item_id) == NULL, "and the overworld's entity was removed");
        if (arrived) {
            CHECK(arrived->dimension == -1 && arrived->id != item_id, "a new entity in dimension -1");
            CHECK(arrived->portal_cooldown > 0, "carrying its portal cooldown (timeUntilPortal)");
            /* the 8:1 scaled position, then Teleporter.placeInExistingPortal: the player's arrival portal is there */
            int ax = (int)floor(arrived->posX), ay = (int)floor(arrived->posY), az = (int)floor(arrived->posZ), near = 0;
            for (int dy = -2; dy <= 2 && !near; dy++)
                for (int dx = -2; dx <= 2 && !near; dx++)
                    for (int dz = -2; dz <= 2 && !near; dz++)
                        if (BS_ID(world_get_state(nether, ax + dx, ay + dy, az + dz)) == 90) near = 1;
            CHECK(near, "put into the portal that is already there (placeInExistingPortal)");
        }
    }
    /* PlayerList.readPlayerDataFromFile: the "Dimension" tag decides which world a returning player joins, so a
     * player who logged out in the Nether comes back to the Nether and not to the overworld */
    {
        double nx = sp->p->e.posX, nz = sp->p->e.posZ;
        /* the playerdata has to reach the disk for this one: the test tree is read-only everywhere else */
        int ro_w = w->read_only, ro_n = nether ? nether->read_only : 0;
        w->read_only = 0;
        if (nether) nether->read_only = 0;
        int rejoined = fc_reconnect(&fc, local, "Tester");
        w->read_only = ro_w;
        if (nether) nether->read_only = ro_n;
        CHECK(rejoined, "the player rejoined after logging out in the Nether");
        sp = sv_player_by_name("Tester");
        CHECK(sp != NULL, "and is in the player list");
        if (!sp) { server_stop(); g_test_game.world = NULL; return; }   /* the server owns w and closes it */
        CHECK(fc.join_dim == -1, "SPacketJoinGame says dimension -1");
        CHECK(sp->p->e.dimension == -1, "the EntityPlayerMP is in dimension -1");
        CHECK(sv_world(-1) != NULL && sp->p->e.world == sv_world(-1), "and its entity is in the Nether's list");
        CHECK(fabs(sp->p->e.posX - nx) < 1.0 && fabs(sp->p->e.posZ - nz) < 1.0, "at the position it logged out at");
        nether = sv_world(-1);
    }
    /* the chunk map and the tracker moved with the player */
    CHECK(sv_chunkmap_player_count(w) == 1, "the overworld chunk map lost the player (the host stays)");
    CHECK(nether && sv_chunkmap_player_count(nether) == 1, "the Nether chunk map has it");
    /* fc_reconnect starts a fresh FakeClient, so this is what the rejoin streamed */
    CHECK(fc.chunk_count > 0, "the Nether streamed chunks to the player that rejoined in it");

    /* ============================================================ respawning (PlayerList.recreatePlayerEntity)
     * A player who dies in the Nether is always recreated in dimension 0. */
    fc.respawns = 0;
    fc.health_updates = 0;
    sp->p->e.health = 0.0f;
    sp->p->dead = 1;
    {
        Buf st = {0};
        pw_varint(&st, 0);           /* PERFORM_RESPAWN */
        fc_send(&fc, CP_CLIENT_STATUS, &st);
    }
    fc_wait(&fc, &fc.respawns, 1, 8);
    CHECK(fc.respawns == 1, "the respawn sent one SPacketRespawn");
    CHECK(fc.respawn_dim == 0, "a dead player is recreated in the overworld");
    CHECK(sp->p->e.world == w, "the player's entity is back in the overworld");
    CHECK(sp->p->e.health == 20.0f, "the player came back at full health");
    CHECK(!sp->p->dead, "and is alive");
    CHECK(fc.health_updates > 0, "SPacketUpdateHealth followed");
    CHECK(sv_chunkmap_player_count(w) == 2, "the overworld chunk map has the player again");
    CHECK(nether == NULL || sv_chunkmap_player_count(nether) == 0, "the Nether's does not");
    {
        int sx = w->info.spawn_x, sz = w->info.spawn_z;
        CHECK(fabs(sp->p->e.posX - (sx + 0.5)) < 64.0 && fabs(sp->p->e.posZ - (sz + 0.5)) < 64.0,
              "the player respawned near the world spawn");
    }

    /* ============================================================ what a client keeps a copy of
     * MinecraftServer.updateTimeLightAndEntities sends the clock every twentieth tick (how /time set and a night
     * slept through reach a client); EntityPlayerMP.onNewPotionEffect / onFinishedPotionEffect tell the player's own
     * client of an effect it gains and one it loses; processTabComplete answers CPacketTabComplete. */
    {
        int t0 = fc.time_updates;
        fc_pump(&fc, 45);
        CHECK(fc.time_updates - t0 >= 2, "SPacketTimeUpdate every twentieth tick");
        int a0 = fc.effects_added, r0 = fc.effects_removed;
        entity_add_potion(&sp->p->e, EFF_NIGHT_VISION, 400, 0, 0, 1);
        fc_pump(&fc, 2);
        CHECK(fc.effects_added == a0 + 1 && fc.last_effect_potion == EFF_NIGHT_VISION, "a new effect is sent to the player once");
        fc_pump(&fc, 5);
        CHECK(fc.effects_added == a0 + 1, "an effect counting down is not sent again");
        entity_add_potion(&sp->p->e, EFF_NIGHT_VISION, 800, 0, 0, 1);
        fc_pump(&fc, 2);
        CHECK(fc.effects_added == a0 + 2 && fc.last_effect_duration > 700, "a longer duration (PotionEffect.combine) is sent");
        entity_remove_potion(&sp->p->e, EFF_NIGHT_VISION);
        fc_pump(&fc, 2);
        CHECK(fc.effects_removed == r0 + 1, "a removed effect is sent as SPacketRemoveEntityEffect");
        int c0 = fc.tab_completes;
        Buf tc = {0};
        pw_string(&tc, "/");
        pw_bool(&tc, 0);
        pw_bool(&tc, 0);
        fc_send(&fc, CP_TAB_COMPLETE, &tc);
        fc_pump(&fc, 2);
        CHECK(fc.tab_completes == c0 + 1, "CPacketTabComplete is answered");
        CHECK(fc.tab_complete_count > 0, "with the commands the player may use");
    }

    /* ============================================================ what a shared world used to do for the client
     * WorldServer.sendQueuedBlockEvents -> SPacketBlockAction (a chest's lid, a note block's note, a piston), the
     * sign editor (EntityPlayerMP.openEditSign / processUpdateSign), WorldServer.newExplosion's SPacketExplosion with
     * the player's knockback, and EntityPlayerMP.onDeath's SPacketCombatEvent + the death message in chat. */
    {
        int bx = (int)floor(sp->p->e.posX) + 2, by = (int)floor(sp->p->e.posY), bz = (int)floor(sp->p->e.posZ);
        world_set_state(w, bx, by, bz, block_state_from_legacy(54, 2), 3);   /* a chest */
        fc_pump(&fc, 2);
        fc.block_actions = 0;
        tile_container_use(w, bx, by, bz, 1, &sp->p->e);          /* TileEntityChest.openInventory */
        fc_pump(&fc, 3);
        CHECK(fc.block_actions == 1 && fc.ba_id == 1 && fc.ba_param == 1 && fc.ba_block == 54 &&
              fc.ba_x == bx && fc.ba_y == by && fc.ba_z == bz, "opening a chest is SPacketBlockAction(1, 1) for its lid");
        tile_container_use(w, bx, by, bz, -1, &sp->p->e);
        fc_pump(&fc, 3);
        CHECK(fc.block_actions == 2 && fc.ba_param == 0, "closing it is SPacketBlockAction(1, 0)");
        world_set_state(w, bx, by, bz, block_state_from_legacy(25, 0), 3);   /* a note block */
        fc_pump(&fc, 2);
        fc.block_actions = 0;
        world_add_block_event(w, bx, by, bz, block_by_id(25), 4, 7);
        fc_pump(&fc, 3);
        CHECK(fc.block_actions == 1 && fc.ba_block == 25 && fc.ba_id == 4 && fc.ba_param == 7, "a note is SPacketBlockAction");

        /* the sign editor: only for the sign the player placed, and formatting codes are stripped */
        world_set_state(w, bx, by, bz, block_state_from_legacy(63, 0), 3);   /* a standing sign */
        Nbt *te = tile_get_or_create(w, bx, by, bz);
        fc.sign_opens = 0;
        player_open_sign_editor(&sp->p->e, bx, by, bz);
        fc_pump(&fc, 2);
        CHECK(fc.sign_opens == 1 && fc.sign_x == bx && fc.sign_y == by && fc.sign_z == bz,
              "ItemSign.onItemUse -> openEditSign sends SPacketSignEditorOpen");
        {
            Buf us = {0};
            pw_position(&us, bx, by, bz);
            pw_string(&us, "\xC2\xA7" "chello");
            pw_string(&us, "two");
            pw_string(&us, "");
            pw_string(&us, "");
            fc_send(&fc, CP_UPDATE_SIGN, &us);
            fc_pump(&fc, 2);
        }
        te = tile_get(w, bx, by, bz);
        CHECK(te && !strcmp(nbt_string(te, "Text1", ""), "{\"text\":\"hello\"}") && !strcmp(nbt_string(te, "Text2", ""), "{\"text\":\"two\"}"),
              "CPacketUpdateSign wrote the lines, without formatting codes");
        {
            Buf us = {0};
            pw_position(&us, bx, by, bz);
            for (int i = 0; i < 4; i++) pw_string(&us, "griefed");
            fc_send(&fc, CP_UPDATE_SIGN, &us);
            fc_pump(&fc, 2);
        }
        te = tile_get(w, bx, by, bz);
        CHECK(te && !strcmp(nbt_string(te, "Text1", ""), "{\"text\":\"hello\"}"), "a sign nobody opened the editor for cannot be changed");
        world_set_state(w, bx, by, bz, 0, 3);

        /* an explosion east of the player pushes it west, through the packet */
        fc.explosions = 0;
        sp->p->is_flying = 0;
        double ex = sp->p->e.posX + 3.0, ey = sp->p->e.posY, ez = sp->p->e.posZ;
        void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
        world_new_explosion(w, NULL, ex, ey, ez, 2.0f, 0, 1);
        fc_pump(&fc, 2);
        CHECK(fc.explosions == 1, "WorldServer.newExplosion sent SPacketExplosion");
        CHECK(fabs(fc.expl_pos[0] - (float)ex) < 1e-3 && fc.expl_blocks > 0, "at the explosion, with the blocks it affected");
        CHECK(fc.expl_motion[0] < -0.01f, "carrying the player's knockback (playerKnockbackMap)");

        /* dying: the death screen's message, and the same message in everybody's chat */
        fc.combat_events = 0;
        fc.chats = 0;
        fc.last_chat[0] = 0;
        entity_attack(&sp->p->e, DMG_OUT_OF_WORLD, 1000.0f);
        fc_pump(&fc, 2);
        CHECK(fc.combat_events == 1 && fc.combat_player == sp->p->e.id, "EntityPlayerMP.onDeath sent SPacketCombatEvent(ENTITY_DIED)");
        CHECK(strstr(fc.combat_msg, "Tester") != NULL, "with the CombatTracker's death message");
        CHECK(fc.chats >= 1 && strstr(fc.last_chat, "Tester") != NULL, "and the death message went to the chat (showDeathMessages)");
        Buf st = {0};
        pw_varint(&st, 0);           /* PERFORM_RESPAWN */
        fc_send(&fc, CP_CLIENT_STATUS, &st);
        fc_pump(&fc, 4);
        CHECK(!sp->p->dead, "and the player respawned");

        /* EntityAnimal's love cause is World.getPlayerEntityByUUID: the served player, not the local client's */
        Entity *c1 = entity_summon(w, "cow", sp->p->e.posX + 1.5, sp->p->e.posY, sp->p->e.posZ);
        Entity *c2 = entity_summon(w, "cow", sp->p->e.posX - 1.5, sp->p->e.posY, sp->p->e.posZ);
        Entity *c3 = entity_summon(w, "cow", sp->p->e.posX, sp->p->e.posY, sp->p->e.posZ + 1.5);
        CHECK(c1 && c2 && c3 && c1->lv, "three cows to breed");
        if (c1 && c2 && c3 && c1->lv) {
            c1->lv->has_love_cause = 1;
            c1->lv->love_most = sp->p->e.uuid_most;
            c1->lv->love_least = sp->p->e.uuid_least;
            adv_on_bred(c1, c2, c3);
            fc.stats_packets = 0;
            fc.stats_entries = 0;
            Buf rs = {0};
            pw_varint(&rs, 1);                         /* CPacketClientStatus REQUEST_STATS */
            fc_send(&fc, CP_CLIENT_STATUS, &rs);
            fc_wait(&fc, &fc.stats_packets, 1, 6);
            int bred = -1;
            for (int i = 0; i < fc.stats_entries; i++) if (!strcmp(fc.stat_names[i], "stat.animalsBred")) bred = fc.stat_values[i];
            CHECK(bred == 1, "breeding counted stat.animalsBred for the player who fed the animal");
        }

        /* EntityPlayerMP.onUpdateEntity -> EntityPlayer.onUpdate for a served player (player_server_tick) */
        Player *sp_p = sp->p;
        Entity *pe = &sp_p->e;
        /* the superflat world spawns slimes, and one that wanders over kills the survival player these checks need
         * alive, as it would in vanilla: no new monster for this stretch, and none left from before */
        commands_execute_console_in(g_server.g, w, "gamerule doMobSpawning false");
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *m = world_entity_at(w, i);
            if (m->type && m->type->category == CAT_MONSTER) m->isDead = 1;
        }
        sv_player_set_game_type(sp, 0);
        fc_pump(&fc, 2);
        sp->respawn_invulnerability_ticks = 0;   /* the respawn above: its 60 invulnerable ticks are not the point here */
        pe->health = 20.0f;
        pe->hurtResistantTime = 0;
        sp_p->food.food_level = 17;               /* below 18: no regeneration between the two hits */
        sp_p->food.saturation = 0.0f;
        sp_p->food.exhaustion = 0.0f;
        entity_attack(pe, DMG_MAGIC, 4.0f);
        float after_one = pe->health;
        fc_pump(&fc, 15);                          /* hurtResistantTime 20 -> 5, below maxHurtResistantTime / 2 */
        entity_attack(pe, DMG_MAGIC, 4.0f);
        CHECK(after_one == 16.0f && pe->health == 12.0f, "hurtResistantTime counts down: a second hit 15 ticks later lands");
        /* EntityPlayerMP.onUpdate counts hurtResistantTime down a second time (EntityLivingBase.onEntityUpdate is the
         * first): 6 ticks after a hit it is 8, below 10, so the next hit lands in full */
        pe->health = 20.0f;
        pe->hurtResistantTime = 0;
        entity_attack(pe, DMG_MAGIC, 4.0f);
        fc_pump(&fc, 6);
        float h6 = pe->health;
        entity_attack(pe, DMG_MAGIC, 4.0f);
        CHECK(h6 == 16.0f && pe->health == 12.0f && pe->hurtResistantTime == 20,
              "a served player's hurtResistantTime counts down twice a tick (a hit 6 ticks later lands)");
        /* EntityPlayerMP.respawnInvulnerabilityTicks: for 60 ticks after the login or a respawn only the void hurts */
        sp->respawn_invulnerability_ticks = 60;
        pe->hurtResistantTime = 0;
        entity_attack(pe, DMG_MAGIC, 4.0f);
        int refused = pe->health == 12.0f;
        fc_pump(&fc, 61);
        pe->hurtResistantTime = 0;
        entity_attack(pe, DMG_MAGIC, 0.5f);
        CHECK(refused && pe->health == 11.5f, "respawnInvulnerabilityTicks refuses damage for 60 ticks, then not");
        pe->health = 12.0f;
        sp_p->food.exhaustion = 4.5f;
        fc_pump(&fc, 2);
        CHECK(sp_p->food.food_level == 16, "FoodStats.onUpdate runs for a served player (exhaustion took a food point)");
        pe->fire = 40;
        fc_pump(&fc, 25);
        CHECK(pe->fire < 40 && pe->health < 12.0f, "a burning served player counts its fire down and takes fire damage");
        pe->fire = 0;

        /* eating: CPacketPlayerTryUseItem starts it on the server, the countdown finishes it there and
         * SPacketEntityStatus(9) tells the client */
        pe->health = 20.0f;
        sp_p->food.food_level = 10;
        stack_free(player_held(sp_p));
        *player_held(sp_p) = stack_make(297, 3, 0);   /* bread */
        fc.self_status_9 = 0;
        {
            Buf u = {0};
            pw_varint(&u, 0);                      /* MAIN_HAND */
            fc_send(&fc, CP_TRY_USE_ITEM, &u);
        }
        fc_pump(&fc, 40);
        CHECK(sp_p->food.food_level == 15 && player_held(sp_p)->count == 2, "the served player ate the bread (32 ticks)");
        CHECK(fc.self_status_9 == 1, "and its client was told to finish eating (status 9)");

        /* a bow: drawn on CPacketPlayerTryUseItem, shot on CPacketPlayerDigging(RELEASE_USE_ITEM) - by the server */
        stack_free(player_held(sp_p));
        *player_held(sp_p) = stack_make(261, 1, 0);   /* bow */
        stack_free(&sp_p->main[(sp_p->current_item + 1) % 9]);
        sp_p->main[(sp_p->current_item + 1) % 9] = stack_make(262, 16, 0);   /* arrows */
        /* new arrows only (entity ids only grow): an older arrow that despawns in the same ticks must not hide it */
        int last_id_before = 0;
        for (int i = 0; i < world_entity_count(w); i++) if (world_entity_at(w, i)->id > last_id_before) last_id_before = world_entity_at(w, i)->id;
        {
            Buf u = {0};
            pw_varint(&u, 0);
            fc_send(&fc, CP_TRY_USE_ITEM, &u);
        }
        fc_pump(&fc, 25);
        pe->rotationPitch = -90.0f;               /* straight up: nothing in the test world to hit */
        /* ...and nobody beside the shooter. EntityArrow.findEntityOnPath grows every other entity's box by 0.3, so the
         * three cows bred above (summoned 1.5 blocks away, then free to wander) stand in the arrow's path from its
         * first tick once one leans against the player: it takes the hit and the arrow is gone - an arrow used, none
         * flying, as in vanilla. No mob within 4 blocks of the shooter, then. */
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *o = world_entity_at(w, i);
            double dx = o->posX - pe->posX, dz = o->posZ - pe->posZ;
            if (o != pe && o->kind != ENT_PLAYER && o->lv && dx * dx + dz * dz < 16.0) o->isDead = 1;
        }
        {
            Buf d = {0};
            pw_varint(&d, DIG_RELEASE_USE_ITEM);
            pw_position(&d, 0, 0, 0);
            pw_u8(&d, 0);
            fc_send(&fc, CP_PLAYER_DIGGING, &d);
        }
        /* the release is handled once the arrow is used: then two ticks of flight (the shooter's arrow, alive) */
        for (int waited = 0; sp_p->main[(sp_p->current_item + 1) % 9].count == 16 && waited < 400; waited++) fc_pump(&fc, 1);
        fc_pump(&fc, 2);
        int arrows_new = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *a = world_entity_at(w, i);
            if (a->kind == ENT_ARROW && a->id > last_id_before && !a->isDead && projectile_thrower(a) == pe) arrows_new++;
        }
        if (arrows_new != 1) {
            /* (diagnostics for an intermittent failure: every arrow in the world, old ones included) */
            for (int i = 0; i < world_entity_count(w); i++) {
                Entity *a = world_entity_at(w, i);
                if (a->kind == ENT_ARROW)
                    fprintf(stderr, "  arrow id %d (newest before %d) dead %d at %.2f %.2f %.2f\n", a->id, last_id_before,
                            a->isDead, a->posX, a->posY, a->posZ);
            }
        }
        CHECK(arrows_new == 1, "releasing the bow shot an arrow on the server");
        CHECK(sp_p->main[(sp_p->current_item + 1) % 9].count == 15, "and used one arrow");

        /* dying spills the inventory (EntityPlayer.onDeath) - a served player used to keep it */
        stack_free(player_held(sp_p));
        *player_held(sp_p) = stack_make(3, 7, 0);   /* dirt */
        entity_attack(pe, DMG_OUT_OF_WORLD, 1000.0f);
        fc_pump(&fc, 3);
        int dirt = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *it = world_entity_at(w, i);
            if (it->kind == ENT_ITEM && !it->isDead && it->item.id == 3 && it->item.count == 7) dirt++;
        }
        CHECK(dirt == 1, "the dead player's inventory was dropped");
        CHECK(stack_empty(player_held(sp_p)), "and is gone from the player");
        commands_execute_console_in(g_server.g, w, "gamerule doMobSpawning true");
        Buf st2 = {0};
        pw_varint(&st2, 0);                        /* PERFORM_RESPAWN */
        fc_send(&fc, CP_CLIENT_STATUS, &st2);
        fc_pump(&fc, 4);
        sv_player_set_game_type(sp, 1);
        fc_pump(&fc, 2);

        /* the MC|... payloads single player used to handle on its own world: now the server's */
        {
            Player *pp = sp->p;
            /* MC|PickItem: a stack from the main inventory is swapped into the hotbar */
            for (int i = 0; i < INV_MAIN; i++) { stack_free(&pp->main[i]); memset(&pp->main[i], 0, sizeof pp->main[i]); }
            pp->current_item = 0;
            pp->main[0] = stack_make(1, 1, 0);
            pp->main[20] = stack_make(41, 5, 0);   /* gold blocks */
            Buf pk = {0};
            pw_varint(&pk, 20);
            Buf pl = {0};
            pw_string(&pl, "MC|PickItem");
            pw_bytes(&pl, pk.data, pk.len);
            buf_free(&pk);
            fc_send(&fc, CP_CUSTOM_PAYLOAD, &pl);
            fc_pump(&fc, 2);
            CHECK(player_held(pp)->id == 41 && player_held(pp)->count == 5, "MC|PickItem swapped the picked stack into the hotbar");

            /* MC|BSign: the held writable book becomes a written book by this player */
            stack_free(&pp->main[pp->current_item]);
            pp->main[pp->current_item] = stack_make(386, 1, 0);
            ItemStack sent = stack_make(386, 1, 0);
            sent.tag = nbt_new(TAG_COMPOUND, "tag");
            Nbt *pages = nbt_add(sent.tag, nbt_new(TAG_LIST, "pages"));
            Nbt *pg = nbt_new(TAG_STRING, NULL);
            free(pg->str);
            pg->str = xstrdup("hello book");
            nbt_add(pages, pg);
            nbt_set_string(sent.tag, "title", "My Book");
            Buf bs = {0};
            pw_string(&bs, "MC|BSign");
            pw_slot(&bs, &sent);
            stack_free(&sent);
            fc_send(&fc, CP_CUSTOM_PAYLOAD, &bs);
            fc_pump(&fc, 2);
            ItemStack *hb = player_held(pp);
            CHECK(hb->id == 387 && hb->tag && !strcmp(nbt_string(hb->tag, "title", ""), "My Book") &&
                  !strcmp(nbt_string(hb->tag, "author", ""), "Tester"), "MC|BSign made a written book signed by the player");

            /* MC|AutoCmd: a creative player with permission level 2 sets a command block's command */
            int cbx = (int)floor(pp->e.posX) + 3, cby = (int)floor(pp->e.posY) + 2, cbz = (int)floor(pp->e.posZ);
            world_set_state(w, cbx, cby, cbz, block_state_from_legacy(137, 0), 3);
            tile_get_or_create(w, cbx, cby, cbz);
            int perm_was = sp->perm_level;
            sp->perm_level = 2;
            Buf ac = {0};
            pw_string(&ac, "MC|AutoCmd");
            pw_i32(&ac, cbx); pw_i32(&ac, cby); pw_i32(&ac, cbz);
            pw_string(&ac, "say hi");
            pw_bool(&ac, 1);
            pw_string(&ac, "AUTO");
            pw_bool(&ac, 0);
            pw_bool(&ac, 0);
            fc_send(&fc, CP_CUSTOM_PAYLOAD, &ac);
            fc_pump(&fc, 2);
            Nbt *cbt = tile_get(w, cbx, cby, cbz);
            int cbid = 0;
            block_state_to_legacy(world_get_state(w, cbx, cby, cbz), &cbid);
            CHECK(cbt && !strcmp(nbt_string(cbt, "Command", ""), "say hi") && cbid == 210,
                  "MC|AutoCmd set the command and made it a repeating command block");
            sp->perm_level = perm_was;
            world_set_state(w, cbx, cby, cbz, 0, 3);
        }

        /* CooldownTrackerServer: SPacketCooldown (an axe disabling the shield) */
        fc.cooldowns = 0;
        player_cooldown_set(&sp->p->e, 442, 100);
        fc_pump(&fc, 1);
        CHECK(fc.cooldowns == 1 && fc.cooldown_item == 442 && fc.cooldown_ticks == 100, "a server-side cooldown is sent as SPacketCooldown");

        /* BossInfoServer: a wither the player tracks shows its purple, sky-darkening bar; it goes when the wither does */
        fc.boss_adds = fc.boss_removes = 0;
        Entity *wither = entity_summon(w, "wither", sp->p->e.posX + 4.0, sp->p->e.posY + 3.0, sp->p->e.posZ);
        CHECK(wither != NULL, "a wither was summoned");
        if (wither) {
            if (wither->lv) wither->lv->no_ai = 1;
            fc_pump(&fc, 4);
            CHECK(fc.boss_adds == 1 && fc.boss_color == 5 && fc.boss_flags == 1, "SPacketUpdateBossInfo ADD: purple, darkens the sky");
            wither->health = entity_max_health(wither) / 2.0f;
            fc.boss_updates = 0;
            fc_pump(&fc, 2);
            CHECK(fc.boss_updates >= 1, "a health change is UPDATE_PCT");
            entity_set_dead(wither);
            fc_pump(&fc, 3);
            CHECK(fc.boss_removes == 1, "and the bar is removed with the wither");
        }
    }

    /* WorldServer.tick runs playerChunkMap.tick between updateBlocks and the villages, inside the world's own tick and
     * before updateEntities and the EntityTracker - the Profiler shows it as root.levels.<world>.tick.chunkMap. It ran
     * after the trackers, at the end of the server tick, outside every world's section. */
    if (sp->p && sp->p->e.world == w) {
        const char *lv = w->info.level_name[0] ? w->info.level_name : "world";
        char sect[300], trk[300];
        snprintf(sect, sizeof sect, "root.levels.%s.tick.chunkMap", lv);
        snprintf(trk, sizeof trk, "root.levels.%s.tracker", lv);
        commands_execute_console_in(g_server.g, w, "debug start");
        fc_pump(&fc, 3);
        long long ns = commands_profiler_ns(sect), tns = commands_profiler_ns(trk);
        commands_execute_console_in(g_server.g, w, "debug stop");
        CHECK(ns >= 0 && tns >= 0, "the Profiler has the chunk map inside the world's tick, apart from the tracker");
        if (ns < 0 || tns < 0) fprintf(stderr, "  %s %lld, %s %lld\n", sect, ns, trk, tns);
    }

    /* logging out. On the pipe this also proves the lifetime rule: the client end drops its reference, the server
     * end sees End of stream on its next poll and drops the other, and nothing is leaked or read after the free
     * (the soak under a sanitiser is what actually checks that; this checks the visible behaviour). */
    if (local) CHECK(net_conn_pipe_pending(&fc.conn) == 0, "nothing of the client's is left unread");
    net_conn_close(&fc.conn);
    for (int i = 0; i < 6; i++) { tick_server(1); drain_extra(); }
    CHECK(g_server.player_count == 1, "the player left the player list (the host stays)");
    CHECK(g_server.conn_count == 1, "its connection was dropped and the host's was not");

    net_conn_close(&hostc.conn);
    g_extra_conn = NULL;
    tick_server(6);
    CHECK(g_server.player_count == 0, "the host left too");

    server_stop();                /* MinecraftServer.stopServer: the server owns the world and closes it */
    CHECK(!server_is_running(), "server_stop");
    /* who closes the World: the server that opened it, in server_stop - nobody after it. A second close used to
     * read the freed World (the test's own early-return paths did exactly that once a check failed in the Nether,
     * and crashed); now it is refused by pointer. */
    CHECK(!world_is_open(w), "server_stop closed the world the server owned");
    world_close(w);               /* refused with a warning, not a use after free */
    CHECK(!world_is_open(w), "and a second close changed nothing");
    g_test_game.world = NULL;
}


/* ================================================================== the world border (world.h: WorldBorder)
 * CommandWorldBorder on the server's overworld border, the SPacketWorldBorder each change sends to every player
 * (PlayerList's listener) and the copy WorldServerMulti's listener makes into the Nether's border (centre / 8),
 * collision (World.getCollisionBoxes meets a position outside as stone), damage beyond the buffer
 * (EntityLivingBase.onEntityUpdate), the refused dig and use outside it (NetHandlerPlayServer), and level.dat's
 * Border* keys across a restart (WorldServer.saveLevel / init). On the way, the portal timer of a survival player
 * who stands still in a portal without sending a single movement packet. */
static int fc_join_local(FakeClient *fc, const char *name) {
    char err[256] = "";
    memset(fc, 0, sizeof *fc);
    if (server_accept_local(&fc->conn, err, sizeof err) != 0) return 0;
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, 0);
    pw_varint(&hs, 2);
    fc_send(fc, 0x00, &hs);
    Buf st = {0};
    pw_string(&st, name);
    fc_send(fc, 0x00, &st);
    fc_wait(fc, &fc->in_play, 1, 20);
    if (!fc->in_play) return 0;
    Buf cb = {0};
    pw_varint(&cb, fc->teleport_id);
    fc_send(fc, CP_CONFIRM_TELEPORT, &cb);
    fc_pump(fc, 6);
    return 1;
}

static void fc_command(FakeClient *fc, const char *cmd) {
    Buf b = {0};
    pw_string(&b, cmd);
    fc_send(fc, CP_CHAT, &b);
    fc_pump(fc, 3);
}

static void test_world_border(void) {
    const char *dir = "build/tmp/bordertest";
    WorldSettings ws = {0};
    ws.seed = 4321;
    ws.game_type = 0;             /* survival: border damage, the dig timer, the 80-tick portal */
    ws.allow_commands = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    dir_delete_tree(dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "bordertest", &ws, err, sizeof err) == 0, "border: server_start_split");
    if (!server_is_running()) return;
    World *w = sv_world(0);
    sv_chunkmap_set_view(w, 3);
    g_server.commands_allowed_for_all = 1;
    static FakeClient fc;
    CHECK(fc_join_local(&fc, "Walker"), "border: the player joined");
    ServerPlayer *sp = sv_player_by_name("Walker");
    if (!sp || !fc.in_play) { server_stop(); return; }
    sv_update_permission_level(sp);
    Player *p = sp->p;
    WorldBorder *b = world_border(w);
    /* PlayerList.updateTimeAndWeatherForPlayer: INITIALIZE with the constructor's values */
    CHECK(fc.wb_packets >= 1 && fc.wb_action == 3, "border: INITIALIZE on joining");
    CHECK(fc.wb_d[2] == 6.0E7 && fc.wb_d[3] == 6.0E7 && fc.wb_l == 0, "border: the default diameter, not resizing");
    CHECK(fc.wb_i[0] == 29999984 && fc.wb_i[1] == 5 && fc.wb_i[2] == 15, "border: world size, warning blocks, warning time");

    int bx = floor_i(p->e.posX), bz = floor_i(p->e.posZ);
    int gy = world_get_height(w, bx, bz) - 1;           /* the grass under the player */
    double cx = bx + 0.5, cz = bz + 0.5;

    /* /worldborder center ~ ~ and set 10: SET_CENTER and SET_SIZE to everybody */
    fc_command(&fc, "/worldborder center ~ ~");
    CHECK(strstr(fc.last_chat, "Set world border center to ") != NULL, "border: center success message");
    CHECK(fc.wb_action == 2 && fc.wb_d[0] == cx && fc.wb_d[1] == cz, "border: SET_CENTER with the block centre");
    CHECK(wb_center_x(b) == cx && wb_center_z(b) == cz, "border: the server's border moved");
    fc_command(&fc, "/worldborder set 10");
    CHECK(strstr(fc.last_chat, "Set world border to 10.0 blocks wide (from 60000000.0 blocks)") != NULL,
          "border: set success, 10.0 from 60000000.0");
    CHECK(fc.wb_action == 0 && fc.wb_d[0] == 10.0, "border: SET_SIZE 10");
    CHECK(wb_diameter(b) == 10.0 && wb_status(b) == WB_STATIONARY, "border: 10 wide, standing");
    CHECK(wb_min_x(b) == cx - 5.0 && wb_max_z(b) == cz + 5.0, "border: the extents are the centre +- half");
    CHECK(wb_contains_block(b, bx + 5, bz) && !wb_contains_block(b, bx + 6, bz), "border: block +5 inside, +6 outside");
    CHECK(wb_contains_block(b, bx - 5, bz) && !wb_contains_block(b, bx - 6, bz), "border: block -5 inside, -6 outside");

    /* a resize: LERP_SIZE carries from, to and the time left */
    fc_command(&fc, "/worldborder set 20 30");
    CHECK(strstr(fc.last_chat, "Growing world border to 20.0 blocks wide (up from 10.0 blocks) over 30 seconds") != NULL,
          "border: grow message");
    CHECK(fc.wb_action == 1 && fc.wb_d[0] == 10.0 && fc.wb_d[1] == 20.0 && fc.wb_l > 29000 && fc.wb_l <= 30000,
          "border: LERP_SIZE 10 -> 20 over 30 s");
    CHECK(wb_status(b) == WB_GROWING && wb_target_size(b) == 20.0, "border: growing towards 20");
    CHECK(wb_diameter(b) >= 10.0 && wb_diameter(b) < 11.0, "border: and barely started");
    fc_command(&fc, "/worldborder add -6");
    CHECK(fc.wb_action == 1, "border: add during a resize keeps resizing (getTimeUntilTarget is added)");
    fc_command(&fc, "/worldborder set 10");
    CHECK(fc.wb_action == 0 && wb_status(b) == WB_STATIONARY && wb_diameter(b) == 10.0, "border: set ends the resize");

    /* the warnings go to the clients, the damage settings do not */
    fc_command(&fc, "/worldborder warning time 30");
    CHECK(fc.wb_action == 4 && fc.wb_i[0] == 30 && b->warning_time == 30, "border: SET_WARNING_TIME 30");
    fc_command(&fc, "/worldborder warning distance 9");
    CHECK(fc.wb_action == 5 && fc.wb_i[0] == 9 && b->warning_distance == 9, "border: SET_WARNING_BLOCKS 9");
    int before = fc.wb_packets;
    fc_command(&fc, "/worldborder damage buffer 0");
    fc_command(&fc, "/worldborder damage amount 1");
    CHECK(strstr(fc.last_chat, "Set world border damage amount to 1.00 per block (from 0.20 per block)") != NULL,
          "border: damage amount message");
    CHECK(fc.wb_packets == before, "border: no packet for the damage settings");
    CHECK(b->damage_buffer == 0.0 && b->damage_amount == 1.0, "border: damage buffer 0, amount 1");
    fc_command(&fc, "/worldborder get");
    CHECK(strstr(fc.last_chat, "World border is currently 10 blocks wide") != NULL, "border: get says 10");

    /* World.getCollisionBoxes: for an entity inside, a block position outside is stone */
    {
        AABB at_edge = {bx + 5.9, gy + 1.0, bz + 0.2, bx + 6.4, gy + 2.0, bz + 0.8};
        AABB inside = {bx + 3.9, gy + 1.0, bz + 0.2, bx + 4.4, gy + 2.0, bz + 0.8};
        BoxList l = {0};
        world_get_collision_boxes(w, &p->e, at_edge, &l);
        int edge_boxes = l.count;
        free(l.boxes);
        BoxList l2 = {0};
        world_get_collision_boxes(w, &p->e, inside, &l2);
        int inside_boxes = l2.count;
        free(l2.boxes);
        CHECK(world_is_air(w, bx + 6, gy + 1, bz), "border: the air beyond the edge");
        CHECK(edge_boxes > 0, "border: the air beyond the edge collides for an entity inside");
        CHECK(inside_boxes == 0, "border: the air inside does not");
        BoxList l3 = {0};
        world_get_collision_boxes(w, NULL, at_edge, &l3);
        CHECK(l3.count == 0, "border: and nothing collides for no entity at all");
        free(l3.boxes);
        CHECK(!p->e.outside_border, "border: the player is not outside the border");
        /* moving into the wall: entity_move stops at the block edge */
        /* an adult: summoned bare, onInitialSpawn makes one zombie in twenty a baby (world.rand, seeded from the
         * clock), half as wide, which stops 0.15 from the block and failed the check below now and then. With a
         * tag, as CommandSummon does, there is no onInitialSpawn. */
        Nbt *adult = nbt_parse_snbt("{IsBaby:0b}");
        Entity *z = adult ? entity_summon_nbt(w, "zombie", bx + 4.5, gy + 1.0, bz + 0.5, adult) : NULL;
        if (adult) nbt_free(adult);
        CHECK(z != NULL, "border: a zombie to push");
        if (z) {
            if (z->lv) z->lv->no_ai = 1;
            entity_move(z, 0, 4.0, 0.0, 0.0);
            CHECK(z->posX <= bx + 6.0 - 0.3 + 1.0e-6 && z->posX > bx + 5.0, "border: the zombie stops at the border's block");
            entity_set_dead(z);
        }
    }

    /* the dig and the use outside the border are refused, inside they are not (the dig from 3 blocks away: the
     * reach test, 6 blocks from the eyes, comes first) */
    {
        entity_set_position(&p->e, cx + 3.0, p->e.posY, cz);
        fc_pump(&fc, 1);
        sp->digging = 0;
        fc.watch_block = 1; fc.watch_bx = bx + 6; fc.watch_by = gy; fc.watch_bz = bz;
        fc.block_changes = 0;
        Buf dig = {0};
        pw_varint(&dig, DIG_START);
        pw_position(&dig, bx + 6, gy, bz);
        pw_u8(&dig, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &dig);
        fc_wait(&fc, &fc.block_changes, 1, 2);
        CHECK(!sp->digging, "border: no digging started outside the border");
        CHECK(fc.block_changes > 0, "border: the client is told the block is still there");
        Buf dig2 = {0};
        pw_varint(&dig2, DIG_START);
        pw_position(&dig2, bx + 4, gy, bz);
        pw_u8(&dig2, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &dig2);
        fc_pump(&fc, 2);
        CHECK(sp->digging && sp->dig_x == bx + 4, "border: inside, the survival dig timer starts");
        Buf ab = {0};
        pw_varint(&ab, DIG_ABORT);
        pw_position(&ab, bx + 4, gy, bz);
        pw_u8(&ab, 1);
        fc_send(&fc, CP_PLAYER_DIGGING, &ab);
        fc_pump(&fc, 1);

        stack_free(&p->main[p->current_item]);
        p->main[p->current_item] = stack_make(1, 10, 0);   /* ten stone */
        for (int k = 0; k < 2; k++) {
            int ux = k ? bx - 4 : bx - 6;
            Buf use = {0};
            pw_position(&use, ux, gy, bz);
            pw_varint(&use, 1);
            pw_varint(&use, 0);
            pw_f32(&use, 0.5f); pw_f32(&use, 1.0f); pw_f32(&use, 0.5f);
            fc_send(&fc, CP_TRY_USE_ITEM_ON_BLOCK, &use);
            fc_pump(&fc, 2);
        }
        CHECK(world_is_air(w, bx - 6, gy + 1, bz), "border: nothing placed outside the border");
        CHECK(BS_ID(world_get_state(w, bx - 4, gy + 1, bz)) == 1, "border: the stone placed inside it");
        CHECK(p->main[p->current_item].count == 9, "border: one stone used");
        entity_set_position(&p->e, cx, p->e.posY, cz);
    }

    /* damage: 3 blocks outside with no buffer at 1 per block is 3 a hit, IN_WALL */
    {
        float h0 = p->e.health;
        entity_set_position(&p->e, cx + 5.0 + 3.0, p->e.posY, cz);
        fc_pump(&fc, 1);
        CHECK(p->e.health <= h0 - 3.0f + 1.0e-4f && p->e.health > h0 - 3.5f, "border: 3 damage outside the border");
        entity_set_position(&p->e, cx, p->e.posY, cz);
        p->e.health = h0;
        fc_pump(&fc, 2);
    }

    /* standing still in a portal, survival, not one movement packet: 80 ticks in it and off to the Nether. The
     * collisions the server runs for its own player every tick are what keep it "in" the portal. Meanwhile the
     * border's centre goes far off, so the Nether's border has a centre to divide. */
    fc_command(&fc, "/worldborder set 4000");
    fc_command(&fc, "/worldborder center 800 -1600");
    CHECK(fc.wb_action == 2 && fc.wb_d[0] == 800.5 && fc.wb_d[1] == -1599.5, "border: SET_CENTER 800.5 -1599.5");
    CHECK(!p->dead && wb_contains_bb(b, p->e.bb), "border: the player is still inside it");
    {
        int px = floor_i(p->e.posX), py = floor_i(p->e.posY), pz = floor_i(p->e.posZ);
        BState portal = block_state_from_legacy(90, 1), obsidian = block_state_from_legacy(49, 0);
        for (int dy = -1; dy <= 3; dy++)
            for (int dx = -1; dx <= 2; dx++) {
                int frame = dx == -1 || dx == 2 || dy == -1 || dy == 3;
                world_set_state(w, px + dx, py + dy, pz, frame ? obsidian : portal, 2);
            }
        entity_set_position(&p->e, px + 0.5, py, pz + 0.5);
        p->portal.time_until_portal = 0;
        p->portal.portal_counter = 0;
        fc.respawns = 0;
        int ticks = 0;
        while (!fc.respawns && ticks < 120) { fc_pump(&fc, 1); ticks++; }
        CHECK(fc.respawns == 1 && fc.respawn_dim == -1, "border: standing still in the portal took the player to the Nether");
        CHECK(ticks >= 78 && ticks <= 84, "border: after getMaxInPortalTime (80) ticks");
    }
    World *nether = sv_world(-1);
    CHECK(nether != NULL, "border: the Nether is open");
    if (nether) {
        WorldBorder *nb = world_border(nether);
        /* opened only now, it starts from what the overworld's listener has sent since the server started */
        CHECK(nb->scale8 && wb_center_x(nb) == 800.5 / 8.0 && wb_center_z(nb) == -1599.5 / 8.0, "border: the Nether's centre is / 8");
        CHECK(wb_diameter(nb) == 4000.0 && nb->warning_time == 30 && nb->damage_amount == 1.0, "border: and the rest copied as is");
        /* the arrival point is clamped 16 blocks inside the Nether's border */
        CHECK(p->e.posX >= wb_min_x(nb) + 16.0 - 1.0 && p->e.posX <= wb_max_x(nb) - 16.0 + 1.0, "border: arrived inside the Nether's border");
        /* INITIALIZE after the respawn is the overworld's border (raw centre); the client's Nether border divides it */
        CHECK(fc.wb_action == 3 && fc.wb_d[0] == 800.5 && fc.wb_d[2] == 4000.0, "border: INITIALIZE of the overworld's border in the Nether");
        fc_command(&fc, "/worldborder center 80 160");
        CHECK(fc.wb_action == 2 && fc.wb_d[0] == 80.5, "border: SET_CENTER reaches a player in the Nether, undivided");
        CHECK(wb_center_x(nb) == 80.5 / 8.0 && wb_center_z(nb) == 160.5 / 8.0, "border: the Nether's border followed");
    }

    /* level.dat: WorldServer.saveLevel writes the border, WorldServer.init reads it back */
    fc_command(&fc, "/worldborder set 300 1000");
    net_conn_close(&fc.conn);
    tick_server(4);
    server_stop();
    {
        char path[1100];
        snprintf(path, sizeof path, "%s/level.dat", dir);
        region_flush();
        Nbt *root = nbt_load_gzip(path);
        Nbt *d = root ? nbt_get(root, "Data") : NULL;
        CHECK(d != NULL, "border: level.dat was written");
        CHECK(nbt_double(d, "BorderCenterX", 0) == 80.5 && nbt_double(d, "BorderCenterZ", 0) == 160.5, "border: BorderCenterX/Z");
        CHECK(nbt_double(d, "BorderSizeLerpTarget", 0) == 300.0, "border: BorderSizeLerpTarget");
        double sz = nbt_double(d, "BorderSize", 0);
        CHECK(sz <= 4000.0 && sz > 3900.0, "border: BorderSize is the diameter at the save");
        int64_t lt = nbt_int(d, "BorderSizeLerpTime", 0);
        CHECK(lt > 990000 && lt <= 1000000, "border: BorderSizeLerpTime is the time left");
        CHECK(nbt_double(d, "BorderSafeZone", -1) == 0.0 && nbt_double(d, "BorderDamagePerBlock", 0) == 1.0, "border: damage keys");
        Nbt *wt = nbt_get(d, "BorderWarningTime"), *wd = nbt_get(d, "BorderWarningBlocks");
        CHECK(wt && wt->type == TAG_DOUBLE && wt->v.d == 30.0 && wd && wd->type == TAG_DOUBLE && wd->v.d == 9.0,
              "border: the warning keys, as doubles");
        nbt_free(root);
    }
    CHECK(server_start_split(&g_test_game, dir, "bordertest", &ws, err, sizeof err) == 0, "border: the server again");
    if (!server_is_running()) return;
    w = sv_world(0);
    b = world_border(w);
    CHECK(wb_center_x(b) == 80.5 && wb_target_size(b) == 300.0 && wb_status(b) == WB_SHRINKING, "border: loaded, still shrinking");
    CHECK(b->warning_time == 30 && b->warning_distance == 9 && b->damage_buffer == 0.0, "border: and the settings");
    CHECK(fc_join_local(&fc, "Walker"), "border: rejoined");
    CHECK(fc.wb_action == 3 && fc.wb_d[0] == 80.5 && fc.wb_d[3] == 300.0 && fc.wb_l > 900000 && fc.wb_i[2] == 30,
          "border: INITIALIZE carries the loaded border");
    net_conn_close(&fc.conn);
    tick_server(4);
    server_stop();
    g_test_game.world = NULL;
}

/* ================================================================== the time-outs of a remote connection
 * NetworkSystem puts ReadTimeoutHandler(30) on every socket connection, in every state, and it runs on the network
 * thread: a client that sends nothing for 30 s is closed with disconnect.timeout however the server's ticks are
 * going, and one that keeps talking is not, even across a 30-second gap in the ticks. NetHandlerPlayServer drops a
 * player whose keep-alive is still unanswered when the next is due (15 s), and NetHandlerLoginServer one still logging
 * in after 600 ticks. The integrated server's own pipe has no read time-out at all (test_play's host idles on it). */
static char g_to_log[16][320];
static int g_to_logs;
static void timeouts_log_hook(const char *line) {
    if (strstr(line, "lost connection") || strstr(line, "Disconnecting") || strstr(line, "logged in with"))
        snprintf(g_to_log[g_to_logs++ % 16], sizeof g_to_log[0], "%s", line);
}
static int timeouts_logged(const char *what) {
    for (int i = 0; i < 16 && i < g_to_logs; i++) if (strstr(g_to_log[i], what)) return 1;
    return 0;
}

/* the shape of a log line with Java's variable parts in it: in pat, '#' matches one or more hex digits (an
 * identity hash), '%' one or more decimal digits (a port); everything else literally, and the line must end there */
static int shape_match(const char *line, const char *pat) {
    while (*pat) {
        if (*pat == '#' || *pat == '%') {
            int n = 0;
            while (*pat == '#' ? isxdigit((unsigned char)*line) : isdigit((unsigned char)*line)) { line++; n++; }
            if (!n) return 0;
            pat++;
        } else if (*pat++ != *line++) return 0;
    }
    return *line == 0;
}
static int timeouts_logged_shape(const char *pat) {
    for (int i = 0; i < 16 && i < g_to_logs; i++) if (shape_match(g_to_log[i], pat)) return 1;
    return 0;
}

static int fc_join_socket(FakeClient *fc, const char *name) {
    char err[256];
    memset(fc, 0, sizeof *fc);
    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    if (s == NET_INVALID_SOCKET) return 0;
    net_sock_set_blocking(s, 0);
    net_conn_init(&fc->conn, s);
    fc->conn.compression = -1;
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, g_server.port);
    pw_varint(&hs, 2);
    fc_send(fc, 0x00, &hs);
    Buf st = {0};
    pw_string(&st, name);
    fc_send(fc, 0x00, &st);
    /* the server reads a socket on a network thread now, so give it wall time as well as ticks */
    for (int i = 0; i < 400 && !fc->in_play; i++) { fc_pump(fc, 1); net_sleep_ms(5); }
    if (!fc->in_play) return 0;
    Buf cb = {0};
    pw_varint(&cb, fc->teleport_id);
    fc_send(fc, CP_CONFIRM_TELEPORT, &cb);
    for (int i = 0; i < 6; i++) { fc_pump(fc, 1); net_sleep_ms(5); }
    return 1;
}

/* reads (and answers the keep-alives of, when answer is set) without ticking the server */
static void fc_drain(FakeClient *fc, int answer) {
    int id;
    PRead body;
    while (net_conn_recv(&fc->conn, &id, &body) > 0) {
        if (id == SP_KEEP_ALIVE && answer) answer_keepalive(&fc->conn, body);
        fc_read_play(fc, id, &body);
    }
    net_conn_flush(&fc->conn);
}

static void fc_on_ground(FakeClient *fc) {   /* CPacketPlayer: the least a client says */
    Buf b = {0};
    pw_bool(&b, 1);
    fc_send(fc, CP_PLAYER, &b);
}

static NetSocket raw_login_handshake(void) {
    char err[256];
    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    if (s == NET_INVALID_SOCKET) return s;
    Buf frame = {0}, hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, g_server.port);
    pw_varint(&hs, 2);
    net_frame_packet(&frame, -1, 0x00, hs.data, hs.len);
    net_sock_send(s, frame.data, frame.len);
    buf_free(&frame);
    buf_free(&hs);
    return s;
}

static void test_timeouts(void) {
    const char *dir = "build/tmp/timeouttest";
    WorldSettings ws = {0};
    ws.seed = 99;
    ws.game_type = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    dir_delete_tree(dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "timeouttest", &ws, err, sizeof err) == 0, "timeouts: server");
    if (!server_is_running()) return;
    World *w = sv_world(0);
    w->read_only = 1;
    sv_chunkmap_set_view(w, 3);
    CHECK(server_publish_split(0, err, sizeof err) == 0, "timeouts: listening");
    g_to_logs = 0;
    g_sv_log_hook = timeouts_log_hook;

    /* server-ip empty is Java's wildcard, "::", dual-stack: an IPv4 client arrives as an IPv4-mapped peer and prints
     * as Java's Inet4Address, an IPv6 one as Inet6Address with all eight groups; EntityPlayerMP.getPlayerIP (what
     * the IP bans go by) is the text between "/" and the first ":", so "0" for IPv6, as in vanilla */
    {
        int base = g_server.conn_count;
        char cerr[256];
        NetSocket v4 = net_sock_connect("127.0.0.1", g_server.port, 2000, cerr, sizeof cerr);
        NetSocket v6 = net_sock_connect("::1", g_server.port, 2000, cerr, sizeof cerr);
        CHECK(v4 != NET_INVALID_SOCKET, "dual stack: an IPv4 client connects");
        if (v6 == NET_INVALID_SOCKET) printf("dual stack: no IPv6 loopback here (%s), the IPv6 checks are skipped\n", cerr);
        int want = base + (v4 != NET_INVALID_SOCKET) + (v6 != NET_INVALID_SOCKET);
        for (int i = 0; i < 400 && g_server.conn_count < want; i++) { tick_server(1); net_sleep_ms(5); }
        CHECK(g_server.conn_count == want, "dual stack: the server accepted them");
        int seen4 = 0, seen6 = 0;
        for (int i = base; i < g_server.conn_count; i++) {
            ServerConn *c = g_server.conns[i];
            if (shape_match(c->addr, "/127.0.0.1:%") && !strcmp(c->ip, "127.0.0.1")) seen4 = 1;
            if (shape_match(c->addr, "/0:0:0:0:0:0:0:1:%") && !strcmp(c->ip, "0")) seen6 = 1;
            printf("dual stack: accepted %s (ip %s)\n", c->addr, c->ip);
        }
        CHECK(seen4, "dual stack: /127.0.0.1:<port>, ip 127.0.0.1");
        if (v6 != NET_INVALID_SOCKET) CHECK(seen6, "dual stack: /0:0:0:0:0:0:0:1:<port>, ip 0");
        net_sock_close(v4);
        net_sock_close(v6);
        for (int i = 0; i < 400 && g_server.conn_count > base; i++) { tick_server(1); net_sleep_ms(5); }
        g_to_logs = 0;
    }

    /* NetHandlerLoginServer: still logging in after 600 ticks (the ticks come fast here, so this is the login timer
     * and not the read time-out) */
    {
        NetSocket s = raw_login_handshake();
        CHECK(s != NET_INVALID_SOCKET, "timeouts: a client that only says hello");
        int conns = g_server.conn_count;
        ServerConn *hello = NULL;
        for (int i = 0; i < 400 && !hello; i++) {
            tick_server(1);
            for (int k = 0; k < g_server.conn_count; k++)
                if (g_server.conns[k]->state == SVC_LOGIN) hello = g_server.conns[k];
            if (!hello) net_sleep_ms(5);
        }
        CHECK(hello && g_server.conn_count == conns + 1, "timeouts: it is in the connection list, logging in");
        tick_server(598);
        CHECK(g_server.conn_count == conns + 1, "timeouts: still there after 599 ticks");
        tick_server(2);
        CHECK(g_server.conn_count == conns, "timeouts: dropped after 600 ticks");
        /* getConnectionInfo with no profile yet: the remote address, InetSocketAddress.toString */
        CHECK(timeouts_logged_shape("Disconnecting /127.0.0.1:%: Took too long to log in"), "timeouts: NetHandlerLoginServer.disconnect's line");
        CHECK(timeouts_logged_shape("/127.0.0.1:% lost connection: Took too long to log in"), "timeouts: and onDisconnect's");
        net_sock_close(s);
    }

    /* ReadTimeoutHandler, measured off the server thread: no tick at all for 31 s. The silent client is gone at
     * the first tick after; the one that kept sending stays, and its keep-alives go on. */
    /* a refused login: tryAcceptPlayer has made the offline profile (with its id) before allowUserToConnect, and
     * getConnectionInfo prints it with GameProfile.toString and the address with its port */
    {
        g_to_logs = 0;
        g_server.whitelist_enforced = 1;
        NetSocket s = raw_login_handshake();
        Buf frame = {0}, st = {0};
        pw_string(&st, "Stranger");
        net_frame_packet(&frame, -1, 0x00, st.data, st.len);
        net_sock_send(s, frame.data, frame.len);
        buf_free(&frame);
        buf_free(&st);
        for (int i = 0; i < 400 && g_to_logs < 2; i++) { tick_server(1); net_sleep_ms(5); }
        uint8_t u[16];
        char uuid[37], want[320];
        sv_offline_uuid("Stranger", u);
        net_uuid_to_string(u, uuid);
        /* the reason as the server words it (the test has no language file: the key, a real run the English) */
        char *rj = sv_translate_json("multiplayer.disconnect.not_whitelisted", 0, NULL);
        char *why = net_text_format_json(rj);
        net_strip_formatting(why);
        snprintf(want, sizeof want, "Disconnecting com.mojang.authlib.GameProfile@#[id=%s,name=Stranger,properties={},legacy=false] "
                 "(/127.0.0.1:%%): %s", uuid, why);
        CHECK(timeouts_logged_shape(want), "timeouts: Disconnecting <GameProfile> (<address>): <reason>");
        snprintf(want, sizeof want, "com.mojang.authlib.GameProfile@#[id=%s,name=Stranger,properties={},legacy=false] "
                 "(/127.0.0.1:%%) lost connection: %s", uuid, why);
        free(rj);
        free(why);
        CHECK(timeouts_logged_shape(want), "timeouts: <GameProfile> (<address>) lost connection: <reason>");
        if (g_to_logs < 2) for (int i = 0; i < g_to_logs; i++) fprintf(stderr, "logged: %s\n", g_to_log[i]);
        g_server.whitelist_enforced = 0;
        net_sock_close(s);
    }

    static FakeClient talker;
    g_to_logs = 0;
    CHECK(fc_join_socket(&talker, "Talker"), "timeouts: Talker joined over a socket");
    {   /* PlayerList.initializeConnectionToPlayer: name[remote address] */
        int found = 0;
        for (int i = 0; i < 16 && i < g_to_logs; i++) {
            const char *l = g_to_log[i];
            if (strncmp(l, "Talker[/127.0.0.1:", 18)) continue;
            l += 18;
            while (isdigit((unsigned char)*l)) l++;
            found |= !strncmp(l, "] logged in with entity id ", 27);
        }
        CHECK(found, "timeouts: PlayerList's logged-in line names the address with its port");
    }
    NetSocket silent = raw_login_handshake();
    CHECK(silent != NET_INVALID_SOCKET, "timeouts: a silent client");
    tick_server(2);
    int conns = g_server.conn_count;
    g_to_logs = 0;
    double t0 = net_time();
    while (net_time() - t0 < 31.0) {
        fc_on_ground(&talker);
        for (int i = 0; i < 10; i++) { fc_drain(&talker, 1); net_sleep_ms(100); }
    }
    CHECK(g_server.conn_count == conns, "timeouts: nothing is dropped while the server is not ticking");
    tick_server(1);
    CHECK(g_server.conn_count == conns - 1, "timeouts: the silent connection went at the next tick");
    CHECK(timeouts_logged_shape("/127.0.0.1:% lost connection: Timed out"), "timeouts: lost connection: Timed out");
    CHECK(sv_player_by_name("Talker") != NULL, "timeouts: the talking player is still there");
    net_sock_close(silent);

    /* NetHandlerPlayServer's keep-alive: Quiet sends a position every second (so the read time-out never fires)
     * but answers no keep-alive: the second one, 15 s after the first, finds it pending and drops it with
     * disconnect.timeout. Talker answers and stays. */
    static FakeClient quiet;
    CHECK(fc_join_socket(&quiet, "Quiet"), "timeouts: Quiet joined");
    g_to_logs = 0;
    t0 = net_time();
    double kicked_at = 0, said = 0;
    while (net_time() - t0 < 40.0 && !kicked_at) {
        tick_server(1);
        fc_drain(&talker, 1);
        fc_drain(&quiet, 0);
        if (net_time() - said >= 1.0) { said = net_time(); fc_on_ground(&talker); fc_on_ground(&quiet); }
        if (!sv_player_by_name("Quiet")) kicked_at = net_time() - t0;
        net_sleep_ms(50);
    }
    CHECK(kicked_at > 0, "timeouts: Quiet was dropped");
    CHECK(kicked_at >= 15.0 && kicked_at <= 31.0, "timeouts: when its keep-alive was due again");
    CHECK(timeouts_logged("Quiet lost connection: Timed out"), "timeouts: Quiet lost connection: Timed out");
    CHECK(sv_player_by_name("Talker") != NULL, "timeouts: Talker, who answered, is still there");

    g_sv_log_hook = NULL;
    net_conn_close(&talker.conn);
    net_conn_close(&quiet.conn);
    tick_server(4);
    server_stop();
    g_test_game.world = NULL;
}


/* ================================================================== NettyPacketDecoder (server_net.c sv_decode_packet)
 * Every serverbound packet a vanilla 1.12.2 client sends, written as its writePacketData writes it: each must decode
 * with nothing left over, one byte more is the decoder's "larger than I expected" IOException, one byte less is what
 * the ByteBuf read past the end threw, and an enum index out of range is readEnumValue's
 * ArrayIndexOutOfBoundsException. */
static int vanilla_cpacket(int id, Buf *b) {
    switch (id) {
    case CP_CONFIRM_TELEPORT: pw_varint(b, 7); return 1;
    case CP_TAB_COMPLETE: pw_string(b, "/gamem"); pw_bool(b, 0); pw_bool(b, 1); pw_position(b, 1, 64, -3); return 1;
    case CP_CHAT: pw_string(b, "hello"); return 1;
    case CP_CLIENT_STATUS: pw_varint(b, 1); return 1;
    case CP_CLIENT_SETTINGS:
        pw_string(b, "en_us"); pw_u8(b, 12); pw_varint(b, 0); pw_bool(b, 1); pw_u8(b, 0x7F); pw_varint(b, 1);
        return 1;
    case CP_CONFIRM_TRANSACTION: pw_u8(b, 1); pw_i16(b, 5); pw_u8(b, 1); return 1;
    case CP_ENCHANT_ITEM: pw_u8(b, 2); pw_u8(b, 1); return 1;
    case CP_CLICK_WINDOW: {
        ItemStack st = {0};
        st.id = 1; st.count = 3;
        pw_u8(b, 0); pw_i16(b, 36); pw_u8(b, 0); pw_i16(b, 4); pw_varint(b, 0); pw_slot(b, &st);
        return 1;
    }
    case CP_CLOSE_WINDOW: pw_u8(b, 0); return 1;
    case CP_CUSTOM_PAYLOAD: pw_string(b, "MC|Brand"); pw_string(b, "vanilla"); return 1;
    case CP_USE_ENTITY: pw_varint(b, 42); pw_varint(b, 2); pw_f32(b, 0.5f); pw_f32(b, 1.0f); pw_f32(b, 0.25f); pw_varint(b, 1); return 1;
    case CP_KEEP_ALIVE: pw_i64(b, 123456789LL); return 1;
    case CP_PLAYER: pw_u8(b, 1); return 1;
    case CP_PLAYER_POSITION: pw_f64(b, 1.5); pw_f64(b, 64.0); pw_f64(b, -2.5); pw_u8(b, 1); return 1;
    case CP_PLAYER_POSITION_ROTATION:
        pw_f64(b, 1.5); pw_f64(b, 64.0); pw_f64(b, -2.5); pw_f32(b, 90.0f); pw_f32(b, 10.0f); pw_u8(b, 0);
        return 1;
    case CP_PLAYER_ROTATION: pw_f32(b, 90.0f); pw_f32(b, 10.0f); pw_u8(b, 1); return 1;
    case CP_VEHICLE_MOVE: pw_f64(b, 1.0); pw_f64(b, 2.0); pw_f64(b, 3.0); pw_f32(b, 4.0f); pw_f32(b, 5.0f); return 1;
    case CP_STEER_BOAT: pw_bool(b, 1); pw_bool(b, 0); return 1;
    case CP_PLACE_RECIPE: pw_u8(b, 1); pw_varint(b, 12); pw_bool(b, 1); return 1;
    case CP_PLAYER_ABILITIES: pw_u8(b, 2 | 4); pw_f32(b, 0.05f); pw_f32(b, 0.1f); return 1;
    case CP_PLAYER_DIGGING: pw_varint(b, 0); pw_position(b, 3, 60, 3); pw_u8(b, 1); return 1;
    case CP_ENTITY_ACTION: pw_varint(b, 42); pw_varint(b, 5); pw_varint(b, 77); return 1;
    case CP_INPUT: pw_f32(b, 0.98f); pw_f32(b, 0.0f); pw_u8(b, 1); return 1;
    case CP_RECIPE_INFO: pw_varint(b, 1); pw_bool(b, 1); pw_bool(b, 0); return 1;
    case CP_RESOURCE_PACK_STATUS: pw_varint(b, 3); return 1;
    case CP_SEEN_ADVANCEMENTS: pw_varint(b, 0); pw_string(b, "minecraft:story/root"); return 1;
    case CP_HELD_ITEM_CHANGE: pw_i16(b, 4); return 1;
    case CP_CREATIVE_INVENTORY_ACTION: {
        ItemStack st = {0};
        st.id = 276; st.count = 1;
        st.tag = nbt_new(TAG_COMPOUND, "");
        nbt_set_int(st.tag, TAG_INT, "RepairCost", 1);
        pw_i16(b, 36); pw_slot(b, &st);
        nbt_free(st.tag);
        return 1;
    }
    case CP_UPDATE_SIGN:
        pw_position(b, 1, 2, 3);
        pw_string(b, "one"); pw_string(b, ""); pw_string(b, "three"); pw_string(b, "");
        return 1;
    case CP_ANIMATION: pw_varint(b, 0); return 1;
    case CP_SPECTATE: { uint8_t u[16] = {1, 2, 3}; pw_uuid(b, u); return 1; }
    case CP_TRY_USE_ITEM_ON_BLOCK:
        pw_position(b, 3, 60, 3); pw_varint(b, 1); pw_varint(b, 0); pw_f32(b, 0.5f); pw_f32(b, 1.0f); pw_f32(b, 0.5f);
        return 1;
    case CP_TRY_USE_ITEM: pw_varint(b, 1); return 1;
    default: return 0;
    }
}

static int decodes(int state, int id, const Buf *b, char *why, size_t n) {
    PRead r;
    pr_init(&r, b->data, b->len);
    return sv_decode_packet(state, -1, id, &r, why, n) == 0;
}

static void test_decoder(void) {
    static const char *const NAMES[CP_COUNT] = {
        "CPacketConfirmTeleport", "CPacketTabComplete", "CPacketChatMessage", "CPacketClientStatus", "CPacketClientSettings",
        "CPacketConfirmTransaction", "CPacketEnchantItem", "CPacketClickWindow", "CPacketCloseWindow", "CPacketCustomPayload",
        "CPacketUseEntity", "CPacketKeepAlive", "CPacketPlayer", "Position", "PositionRotation", "Rotation",
        "CPacketVehicleMove", "CPacketSteerBoat", "CPacketPlaceRecipe", "CPacketPlayerAbilities", "CPacketPlayerDigging",
        "CPacketEntityAction", "CPacketInput", "CPacketRecipeInfo", "CPacketResourcePackStatus", "CPacketSeenAdvancements",
        "CPacketHeldItemChange", "CPacketCreativeInventoryAction", "CPacketUpdateSign", "CPacketAnimation", "CPacketSpectate",
        "CPacketPlayerTryUseItemOnBlock", "CPacketPlayerTryUseItem"
    };
    char why[512], want[512], label[160];
    int all_exact = 1, all_extra = 1, all_short = 1;
    for (int id = 0; id < CP_COUNT; id++) {
        Buf b = {0};
        CHECK(vanilla_cpacket(id, &b), "decoder: the test writes every serverbound play packet");
        snprintf(label, sizeof label, "decoder: %s as a vanilla client writes it decodes whole", NAMES[id]);
        if (!decodes(SVC_PLAY, id, &b, why, sizeof why)) { CHECK(0, label); fprintf(stderr, "  %s\n", why); all_exact = 0; }
        /* one byte more */
        if (id != CP_CUSTOM_PAYLOAD) {   /* its data is whatever follows the channel: never anything left */
            Buf more = {0};
            pw_bytes(&more, b.data, b.len);
            pw_u8(&more, 0);
            snprintf(want, sizeof want, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: "
                     "Packet 0/%d (%s) was larger than I expected, found 1 bytes extra whilst reading packet %d", id, NAMES[id], id);
            int refused = !decodes(SVC_PLAY, id, &more, why, sizeof why);
            if (!refused || strcmp(why, want)) {
                snprintf(label, sizeof label, "decoder: %s with a byte extra is refused with vanilla's message", NAMES[id]);
                CHECK(0, label);
                fprintf(stderr, "  got:  %s\n  want: %s\n", refused ? why : "(accepted)", want);
                all_extra = 0;
            }
            buf_free(&more);
        }
        /* one byte less: every packet reads its last byte, so it runs short (an empty CPacketPlayerTryUseItem too) */
        if (b.len > 0 && id != CP_CUSTOM_PAYLOAD) {
            Buf less = {0};
            pw_bytes(&less, b.data, b.len - 1);
            int refused = !decodes(SVC_PLAY, id, &less, why, sizeof why);
            if (!refused || strncmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: ", 61)) {
                snprintf(label, sizeof label, "decoder: %s a byte short is refused", NAMES[id]);
                CHECK(0, label);
                fprintf(stderr, "  got: %s\n", refused ? why : "(accepted)");
                all_short = 0;
            }
            buf_free(&less);
        }
        buf_free(&b);
    }
    CHECK(all_exact, "decoder: all 33 serverbound play packets decode whole");
    CHECK(all_extra, "decoder: each with a byte extra is \"larger than I expected\"");
    CHECK(all_short, "decoder: each a byte short is refused");

    /* the variants with a field of their own */
    struct { int id; const char *what; } variants[] = {{CP_USE_ENTITY, "ATTACK"}, {CP_USE_ENTITY, "INTERACT"},
        {CP_RECIPE_INFO, "SHOWN"}, {CP_SEEN_ADVANCEMENTS, "CLOSED_SCREEN"}, {CP_TAB_COMPLETE, "no position"}};
    for (int i = 0; i < 5; i++) {
        Buf b = {0};
        switch (i) {
        case 0: pw_varint(&b, 9); pw_varint(&b, 1); break;
        case 1: pw_varint(&b, 9); pw_varint(&b, 0); pw_varint(&b, 0); break;
        case 2: pw_varint(&b, 0); pw_i32(&b, 17); break;
        case 3: pw_varint(&b, 1); break;
        case 4: pw_string(&b, "/"); pw_bool(&b, 1); pw_bool(&b, 0); break;
        }
        snprintf(label, sizeof label, "decoder: %s %s decodes whole", NAMES[variants[i].id], variants[i].what);
        CHECK(decodes(SVC_PLAY, variants[i].id, &b, why, sizeof why), label);
        buf_free(&b);
    }

    /* the exact messages */
    Buf b = {0};
    pw_u8(&b, 2); pw_f32(&b, 0.05f); pw_bytes(&b, (const uint8_t *)"\0\0\0", 3);   /* walkSpeed a byte short */
    CHECK(!decodes(SVC_PLAY, CP_PLAYER_ABILITIES, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.IndexOutOfBoundsException: "
                       "readerIndex(6) + length(4) exceeds writerIndex(9): PooledUnsafeDirectByteBuf(ridx: 6, widx: 9, cap: 9)"),
          "decoder: CPacketPlayerAbilities without its last byte: AbstractByteBuf's IndexOutOfBoundsException");
    b.len = 0;
    pw_varint(&b, 2);                                     /* EnumHand has two values */
    CHECK(!decodes(SVC_PLAY, CP_TRY_USE_ITEM, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.ArrayIndexOutOfBoundsException: 2"),
          "decoder: readEnumValue out of range is Java 8's ArrayIndexOutOfBoundsException");
    b.len = 0;
    pw_varint(&b, -1);
    CHECK(!decodes(SVC_PLAY, CP_ANIMATION, &b, why, sizeof why) && strstr(why, "ArrayIndexOutOfBoundsException: -1"),
          "decoder: and a negative index too");
    b.len = 0;
    pw_varint(&b, 42); pw_varint(&b, 9); pw_varint(&b, 0);   /* nine actions, 0..8 */
    CHECK(!decodes(SVC_PLAY, CP_ENTITY_ACTION, &b, why, sizeof why) && strstr(why, "ArrayIndexOutOfBoundsException: 9"),
          "decoder: CPacketEntityAction action 9");
    b.len = 0;
    pw_string(&b, "MC|Brand");
    for (int i = 0; i < 32768; i++) pw_u8(&b, 'x');
    CHECK(!decodes(SVC_PLAY, CP_CUSTOM_PAYLOAD, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Payload may not be larger than 32767 bytes"),
          "decoder: a custom payload of 32768 bytes");
    b.len = 0;
    pw_string(&b, "MC|Brand");
    for (int i = 0; i < 32767; i++) pw_u8(&b, 'x');
    CHECK(decodes(SVC_PLAY, CP_CUSTOM_PAYLOAD, &b, why, sizeof why), "decoder: and one of 32767 is fine");
    b.len = 0;
    char longchat[300];
    memset(longchat, 'a', 257);
    longchat[257] = 0;
    pw_string(&b, longchat);
    CHECK(!decodes(SVC_PLAY, CP_CHAT, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: The received string length is longer than maximum allowed (257 > 256)"),
          "decoder: a chat message of 257 chars is readString(256)'s DecoderException");
    b.len = 0;
    pw_varint(&b, 1);
    CHECK(!decodes(SVC_PLAY, CP_COUNT, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Bad packet id 33"),
          "decoder: id 33 is a bad packet id");

    /* the other states: C00Handshake (-1), CPacketPing (1), CPacketLoginStart / CPacketEncryptionResponse (2) */
    b.len = 0;
    pw_varint(&b, 340); pw_string(&b, "localhost"); pw_i16(&b, 25565); pw_varint(&b, 1);
    CHECK(decodes(SVC_HANDSHAKE, 0, &b, why, sizeof why), "decoder: C00Handshake decodes whole");
    pw_u8(&b, 0);
    CHECK(!decodes(SVC_HANDSHAKE, 0, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Packet -1/0 (C00Handshake) "
                       "was larger than I expected, found 1 bytes extra whilst reading packet 0"), "decoder: C00Handshake with a byte extra");
    b.len = 0;
    CHECK(decodes(SVC_STATUS, 0, &b, why, sizeof why), "decoder: CPacketServerQuery is empty");
    pw_i64(&b, 99);
    CHECK(!decodes(SVC_STATUS, 0, &b, why, sizeof why) && strstr(why, "Packet 1/0 (CPacketServerQuery) was larger than I expected, found 8 bytes"),
          "decoder: CPacketServerQuery with a long in it");
    CHECK(decodes(SVC_STATUS, 1, &b, why, sizeof why), "decoder: CPacketPing decodes whole");
    b.len = 0;
    pw_string(&b, "Steve");
    CHECK(decodes(SVC_LOGIN, 0, &b, why, sizeof why), "decoder: CPacketLoginStart decodes whole");
    pw_u8(&b, 0);
    CHECK(!decodes(SVC_LOGIN, 0, &b, why, sizeof why) && strstr(why, "Packet 2/0 (CPacketLoginStart) was larger than I expected, found 1 bytes"),
          "decoder: CPacketLoginStart with a byte extra");
    b.len = 0;
    pw_string(&b, " \t ");
    CHECK(!decodes(SVC_LOGIN, 0, &b, why, sizeof why) &&
          !strcmp(why, "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.IllegalArgumentException: Name and ID cannot both be blank"),
          "decoder: a blank name is GameProfile's IllegalArgumentException");
    b.len = 0;
    pw_bytearray(&b, (const uint8_t *)"0123456789abcdef", 16);
    pw_bytearray(&b, (const uint8_t *)"0123", 4);
    CHECK(decodes(SVC_LOGIN, 1, &b, why, sizeof why), "decoder: CPacketEncryptionResponse decodes whole");
    buf_free(&b);
}

/* ================================================================== LegacyPingHandler and the connection list */
static char g_dl_log[64][400];
static int g_dl_logs;
static void dl_log_hook(const char *line) { snprintf(g_dl_log[g_dl_logs++ % 64], sizeof g_dl_log[0], "%s", line); }
static int dl_logged(const char *what) {
    for (int i = 0; i < 64 && i < g_dl_logs; i++) if (strstr(g_dl_log[i], what)) return 1;
    return 0;
}

/* everything the server sends a raw socket until it closes it (or two seconds go by) */
static size_t raw_read_all(NetSocket s, uint8_t *out, size_t cap, int *closed) {
    size_t n = 0;
    *closed = 0;
    double end = net_time() + 2.0;
    while (net_time() < end) {
        server_network_tick();
        int r = net_sock_recv(s, out + n, cap - n);
        if (r < 0) { *closed = 1; break; }
        if (r > 0) n += (size_t)r;
        else net_sleep_ms(5);
    }
    return n;
}

/* the kick packet LegacyPingHandler writes: 0xFF, the char count, UTF-16BE */
static void legacy_expect(Buf *b, const char *ascii_with_nuls, size_t chars) {
    pw_u8(b, 0xFF);
    pw_i16(b, (int)chars);
    for (size_t i = 0; i < chars; i++) {
        unsigned char c = (unsigned char)ascii_with_nuls[i];
        pw_i16(b, c == 0xA7 ? 0xA7 : c);
    }
}

static void legacy_one(const uint8_t *msg, size_t len, const Buf *want, const char *what) {
    char err[256];
    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    CHECK(s != NET_INVALID_SOCKET, what);
    if (s == NET_INVALID_SOCKET) return;
    net_sock_set_blocking(s, 0);
    net_sock_send(s, msg, len);
    static uint8_t got[4096];
    int closed = 0;
    size_t n = raw_read_all(s, got, sizeof got, &closed);
    char label[200];
    snprintf(label, sizeof label, "legacy ping: %s is answered with the kick packet", what);
    CHECK(n == want->len && !memcmp(got, want->data, n), label);
    if (n != want->len || memcmp(got, want->data, n)) fprintf(stderr, "  got %d bytes, want %d\n", (int)n, (int)want->len);
    snprintf(label, sizeof label, "legacy ping: %s - and the connection is closed", what);
    CHECK(closed, label);
    net_sock_close(s);
}

static void test_legacy_and_conns(void) {
    const char *dir = "build/tmp/legacytest";
    WorldSettings ws = {0};
    ws.seed = 7;
    ws.game_type = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    dir_delete_tree(dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "legacytest", &ws, err, sizeof err) == 0, "legacy: server");
    if (!server_is_running()) return;
    World *w = sv_world(0);
    w->read_only = 1;
    sv_chunkmap_set_view(w, 3);
    CHECK(server_publish_split(0, err, sizeof err) == 0, "legacy: listening");
    snprintf(g_server.motd, sizeof g_server.motd, "Legacy MOTD");
    g_server.max_players = 20;
    g_dl_logs = 0;
    g_sv_log_hook = dl_log_hook;
    tick_server(1);                                       /* the network thread's copy of the server's fields */

    /* the three forms, with the replies byte for byte */
    {
        Buf want = {0};
        static const char OLD[] = "Legacy MOTD\xA7" "0\xA7" "20";
        legacy_expect(&want, OLD, sizeof OLD - 1);
        static const uint8_t FE[] = {0xFE};
        legacy_one(FE, 1, &want, "FE (<1.3)");
        want.len = 0;
        static const char NEW[] = "\xA7" "1\0" "127\0" "1.12.2\0" "Legacy MOTD\0" "0\0" "20";
        legacy_expect(&want, NEW, sizeof NEW - 1);
        static const uint8_t FE01[] = {0xFE, 0x01};
        legacy_one(FE01, 2, &want, "FE 01 (1.4-1.5)");
        /* 1.6: FE 01 FA, "MC|PingHost" as a short-prefixed UTF-16BE string, the length of the rest, protocol 78, the
         * host (also UTF-16BE) and the port as an int */
        Buf p16 = {0};
        pw_u8(&p16, 0xFE); pw_u8(&p16, 0x01); pw_u8(&p16, 0xFA);
        const char *tag = "MC|PingHost", *host = "localhost";
        pw_i16(&p16, (int)strlen(tag));
        for (const char *c = tag; *c; c++) pw_i16(&p16, *c);
        pw_i16(&p16, 7 + 2 * (int)strlen(host));
        pw_u8(&p16, 78);
        pw_i16(&p16, (int)strlen(host));
        for (const char *c = host; *c; c++) pw_i16(&p16, *c);
        pw_i32(&p16, 25565);
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == 2, "legacy ping: the 1.6 form is recognised");
        legacy_one(p16.data, p16.len, &want, "FE 01 FA MC|PingHost (1.6)");
        /* each of LegacyPingHandler's checks */
        p16.data[3 + 2 + 22 + 2] = 72;                    /* a protocol below 73 */
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == -1, "legacy ping: protocol 72 is not a 1.6 ping");
        p16.data[3 + 2 + 22 + 2] = 78;
        pw_u8(&p16, 0);
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == -1, "legacy ping: nothing may follow the port");
        p16.len--;
        p16.data[p16.len - 4] = 0x80;                     /* readInt() <= 65535: a negative port passes */
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == 2, "legacy ping: a negative port is <= 65535");
        p16.data[p16.len - 4] = 0x00; p16.data[p16.len - 3] = 0x01;
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == -1, "legacy ping: port 65536+ is refused");
        p16.data[5] = 'm';
        CHECK(sv_legacy_ping_kind(p16.data, p16.len) == -1, "legacy ping: the channel must be MC|PingHost");
        CHECK(sv_legacy_ping_kind(p16.data, 10) == -1, "legacy ping: a short read (an exception) goes on to the decoder");
        static const uint8_t FE02[] = {0xFE, 0x02};
        CHECK(sv_legacy_ping_kind(FE02, 2) == -1, "legacy ping: FE 02 is not one");
        buf_free(&p16);
        buf_free(&want);
        Buf r0 = {0};
        sv_legacy_ping_reply(0, "\xC3\xA9t\xC3\xA9", 3, 9, &r0);   /* a MOTD outside ASCII: chars, not bytes */
        static const uint8_t R0[] = {0xFF, 0, 7, 0, 0xE9, 0, 't', 0, 0xE9, 0, 0xA7, 0, '3', 0, 0xA7, 0, '9'};
        CHECK(r0.len == sizeof R0 && !memcmp(r0.data, R0, sizeof R0), "legacy ping: the MOTD goes out as UTF-16 chars");
        buf_free(&r0);
    }
    /* not a legacy ping: the bytes go on to the frame decoder and the connection stays (FE 02 is a frame of 382 bytes
     * still to come), and a modern status request on another connection is answered as always */
    {
        NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
        int base = g_server.conn_count;
        static const uint8_t FE02[] = {0xFE, 0x02};
        net_sock_set_blocking(s, 0);
        net_sock_send(s, FE02, 2);
        uint8_t got[64];
        int closed = 0;
        size_t n = raw_read_all(s, got, sizeof got, &closed);
        CHECK(n == 0 && !closed, "legacy ping: FE 02 is passed on to the decoder, which waits for the frame");
        CHECK(g_server.conn_count == base + 1, "legacy ping: that connection is still in the list");
        net_sock_close(s);
        for (int i = 0; i < 200 && g_server.conn_count > base; i++) { tick_server(1); net_sleep_ms(5); }
    }
    CHECK(!dl_logged("Ping:"), "legacy ping: LOGGER.debug prints nothing at vanilla's log level");

    /* the connection list grows: 300 silent sockets (more than the 256 the list used to hold) are all accepted and
     * a player still gets in while they are held open */
    {
        enum { N = 300 };
        static NetSocket held[N];
        int base = g_server.conn_count, opened = 0;
        for (int i = 0; i < N; i++) {
            held[i] = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
            if (held[i] != NET_INVALID_SOCKET) opened++;
            if (i % 32 == 31) server_network_tick();     /* the listen backlog is not unbounded */
        }
        for (int i = 0; i < 600 && g_server.conn_count < base + opened; i++) { server_network_tick(); net_sleep_ms(5); }
        CHECK(opened == N, "conns: 300 sockets connected");
        CHECK(g_server.conn_count == base + opened, "conns: the server accepted every one of them");
        CHECK(g_server.conn_cap >= g_server.conn_count, "conns: the list grew to hold them");
        static FakeClient joiner;
        CHECK(fc_join_socket(&joiner, "Joiner"), "conns: a player joins past 300 idle connections");
        CHECK(sv_player_by_name("Joiner") != NULL, "conns: and is in the player list");

        /* CPacketPlayerAbilities read whole (flags, flySpeed, walkSpeed) keeps a vanilla client connected; one byte
         * more is the decoder's IOException, and onDisconnect logs it */
        Buf ab = {0};
        pw_u8(&ab, 0); pw_f32(&ab, 0.05f); pw_f32(&ab, 0.1f);
        fc_send(&joiner, CP_PLAYER_ABILITIES, &ab);
        for (int i = 0; i < 10; i++) { fc_pump(&joiner, 1); net_sleep_ms(5); }
        CHECK(sv_player_by_name("Joiner") != NULL, "decoder: a whole CPacketPlayerAbilities keeps the player");
        ab.len = 0;
        pw_u8(&ab, 0); pw_f32(&ab, 0.05f); pw_f32(&ab, 0.1f); pw_u8(&ab, 0);
        g_dl_logs = 0;
        fc_send(&joiner, CP_PLAYER_ABILITIES, &ab);
        buf_free(&ab);
        for (int i = 0; i < 200 && sv_player_by_name("Joiner"); i++) { fc_pump(&joiner, 1); net_sleep_ms(5); }
        CHECK(sv_player_by_name("Joiner") == NULL, "decoder: one byte more and the player is dropped");
        CHECK(dl_logged("Joiner lost connection: Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: "
                        "Packet 0/19 (CPacketPlayerAbilities) was larger than I expected, found 1 bytes extra whilst reading packet 19"),
              "decoder: <name> lost connection: Internal Exception: ... larger than I expected ...");
        net_conn_close(&joiner.conn);
        for (int i = 0; i < N; i++) if (held[i] != NET_INVALID_SOCKET) net_sock_close(held[i]);
        for (int i = 0; i < 600 && g_server.conn_count > base; i++) { tick_server(1); net_sleep_ms(5); }
        CHECK(g_server.conn_count == base, "conns: all of them gone again once closed");
    }

    /* a blank login name: the decoder's exception, logged by the login handler with the bare address */
    {
        g_dl_logs = 0;
        NetSocket s = raw_login_handshake();
        Buf frame = {0}, st = {0};
        pw_string(&st, "   ");
        net_frame_packet(&frame, -1, 0x00, st.data, st.len);
        net_sock_send(s, frame.data, frame.len);
        buf_free(&frame);
        buf_free(&st);
        for (int i = 0; i < 400 && !dl_logged("lost connection"); i++) { tick_server(1); net_sleep_ms(5); }
        int found = 0;
        for (int i = 0; i < 64 && i < g_dl_logs; i++)
            found |= shape_match(g_dl_log[i], "/127.0.0.1:% lost connection: Internal Exception: io.netty.handler.codec.DecoderException: "
                                              "java.lang.IllegalArgumentException: Name and ID cannot both be blank");
        CHECK(found, "decoder: /<address> lost connection: ... Name and ID cannot both be blank");
        net_sock_close(s);
    }

    g_sv_log_hook = NULL;
    tick_server(4);
    server_stop();
    g_test_game.world = NULL;
}
/* ================================================================== server.properties (server_props.c) */
#define PROPS_DIR "build/tmp/srvcfg"

static void rmfile(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    remove(path);
}

static char *slurp(const char *path) {
    size_t n = 0;
    return (char *)file_read(path, &n);
}

/* server.properties as Properties.store wrote it: every line ends in line.separator (CRLF on Windows, LF
 * elsewhere), checked here and then turned into LF so the checks below read the same everywhere */
static int g_props_bad_newlines;
static char *slurp_props(const char *path) {
    char *t = slurp(path);
    if (!t) return NULL;
    size_t k = 0;
    for (size_t i = 0; t[i]; i++) {
#ifdef _WIN32
        if (t[i] == '\n' && (i == 0 || t[i - 1] != '\r')) g_props_bad_newlines++;
        if (t[i] == '\r') { if (t[i + 1] != '\n') g_props_bad_newlines++; continue; }
#else
        if (t[i] == '\r') g_props_bad_newlines++;
#endif
        t[k++] = t[i];
    }
    t[k] = 0;
    return t;
}

/* the keys of a properties text, in the order they are written */
static int props_keys_in_order(const char *text, const char *const *want, int n) {
    const char *at = text;
    for (int i = 0; i < n; i++) {
        char needle[160];
        snprintf(needle, sizeof needle, "\n%s=", want[i]);
        const char *f = strstr(at, needle);
        if (!f) return 0;
        at = f + 1;
    }
    return 1;
}

static void test_props(void) {
    dir_create_all(PROPS_DIR);
    rmfile(PROPS_DIR, "server.properties");
    snprintf(g_server.data_dir, sizeof g_server.data_dir, "%s", PROPS_DIR);

    ServerProps p;
    sv_props_defaults(&p);
    CHECK(p.server_port == 25565 && p.max_players == 20 && p.view_distance == 10, "the 1.12.2 defaults");
    CHECK(!strcmp(p.motd, "A Minecraft Server") && !strcmp(p.level_name, "world"), "default motd / level-name");
    CHECK(!strcmp(p.level_type, "DEFAULT") && p.difficulty == 1 && p.gamemode == 0, "default level-type/difficulty");
    CHECK(p.pvp == 1 && p.allow_flight == 0, "default pvp / allow-flight");
    CHECK(p.online_mode == 0, "online-mode defaults to false: there is no Mojang authentication");
    CHECK(p.network_compression_threshold == 256 && p.op_permission_level == 4, "default compression / op level");
    CHECK(p.spawn_protection == 16, "spawn-protection defaults to 16 even though it is not written");

    /* the first run writes the file; PropertyManager's key order is Properties.store's, not the file's */
    char path[512];
    snprintf(path, sizeof path, "%s/server.properties", PROPS_DIR);
    CHECK(sv_props_load(&p, path) == 0, "the first load reports 'no file yet'");
    char *text = slurp_props(path);
    CHECK(text != NULL, "server.properties was written");
    if (text) {
        CHECK(!strncmp(text, "#Minecraft server properties\n", 29), "the Properties.store header comment");
        CHECK(strstr(text, "\nmax-players=20\n") != NULL, "max-players written");
        CHECK(strstr(text, "\nmotd=A Minecraft Server\n") != NULL, "motd written");
        CHECK(strstr(text, "\ngenerator-settings=\n") != NULL, "an empty value is written as nothing");
        CHECK(strstr(text, "spawn-protection") == NULL, "spawn-protection is not written unless it was present");
        const char *gen = strstr(text, "generator-settings=");
        const char *lvl = strstr(text, "level-name=");
        const char *port = strstr(text, "server-port=");
        const char *motd = strstr(text, "motd=");
        CHECK(gen && lvl && port && motd && gen < lvl && lvl < port && port < motd, "the Hashtable key order");
        /* the whole order: java.util.Hashtable's after DedicatedServer's getters put the keys in (checked against
         * Java 8's Properties.store) */
        static const char *const FRESH[] = {"generator-settings", "op-permission-level", "allow-nether", "level-name",
            "enable-query", "allow-flight", "prevent-proxy-connections", "server-port", "max-world-size", "level-type",
            "enable-rcon", "level-seed", "force-gamemode", "server-ip", "network-compression-threshold",
            "max-build-height", "spawn-npcs", "white-list", "spawn-animals", "hardcore", "snooper-enabled",
            "resource-pack-sha1", "online-mode", "resource-pack", "pvp", "difficulty", "enable-command-block",
            "gamemode", "player-idle-timeout", "max-players", "max-tick-time", "spawn-monsters", "generate-structures",
            "view-distance", "motd"};
        CHECK(props_keys_in_order(text, FRESH, 35), "a new file has vanilla's key order, key for key");
        free(text);
    }

    /* what is set is honoured; what is out of range is clamped; an unknown key is kept and reported */
    static const char custom[] =
        "#Minecraft server properties\n"
        "level-name=my\xE9world\n"                     /* ISO-8859-1, as Properties.load(InputStream) reads it */
        "motd=Hello \\u00A76there\n"                    /* Properties.store's \uXXXX */
        "max-players=3\n"
        "view-distance=99\n"
        "difficulty=2\n"
        "gamemode=1\n"
        "online-mode=false\n"
        "pvp:false\n"                                   /* ':' separates as well as '=' */
        "  allow-flight = \\\n"                         /* a continued line */
        "     true\n"
        "resource-pack=http\\://example.invalid/p.zip\n"
        "level-seed=12345\n"
        "level-type=FLAT\n"
        "generator-settings=3;minecraft:bedrock,2*minecraft:dirt;1\n"
        "spawn-protection=0\n"
        "white-list=true\n"
        "server-port=25599\n"
        "some-future-key=keepme\n";
    CHECK(file_write(path, (const uint8_t *)custom, sizeof custom - 1), "wrote a hand-made server.properties");
    CHECK(sv_props_load(&p, path) == 1, "the second load found the file");
    CHECK(!strcmp(p.level_name, "my\xC3\xA9world"), "level-name honoured, read as ISO-8859-1");
    CHECK(!strcmp(p.motd, "Hello \xC2\xA7" "6there"), "motd honoured, colour codes and all (\\u00A7)");
    CHECK(!strcmp(p.resource_pack, "http://example.invalid/p.zip"), "the escaped ':' of a URL is unescaped");
    CHECK(p.max_players == 3, "max-players honoured");
    CHECK(p.view_distance == 32, "view-distance=99 clamped to 32");
    CHECK(p.difficulty == 2 && p.gamemode == 1, "difficulty and gamemode honoured");
    CHECK(p.online_mode == 0 && p.pvp == 0 && p.allow_flight == 1, "the booleans honoured");
    CHECK(!strcmp(p.level_seed, "12345") && !strcmp(p.level_type, "FLAT"), "level-seed / level-type honoured");
    CHECK(strstr(p.generator_settings, "minecraft:bedrock") != NULL, "generator-settings honoured");
    CHECK(p.spawn_protection == 0, "spawn-protection honoured when present");
    CHECK(p.white_list == 1 && p.server_port == 25599, "white-list and server-port honoured");
    text = slurp_props(path);
    CHECK(text && strstr(text, "some-future-key=keepme") != NULL, "an unknown key survives the rewrite");
    /* the file's keys went in first, in its order, then the missing ones as the getters ask: 37 keys, so the table
     * grew to 95 buckets and the order is a different one (Java 8's, for this history) */
    static const char *const CUSTOM[] = {"spawn-protection", "max-tick-time", "generator-settings", "force-gamemode",
        "allow-nether", "gamemode", "enable-query", "player-idle-timeout", "difficulty", "some-future-key",
        "spawn-monsters", "op-permission-level", "pvp", "snooper-enabled", "level-type", "hardcore",
        "enable-command-block", "network-compression-threshold", "max-players", "max-world-size", "resource-pack-sha1",
        "server-port", "server-ip", "spawn-npcs", "allow-flight", "level-name", "view-distance", "resource-pack",
        "spawn-animals", "white-list", "generate-structures", "online-mode", "max-build-height", "level-seed",
        "prevent-proxy-connections", "motd", "enable-rcon"};
    CHECK(text && props_keys_in_order(text, CUSTOM, 37), "an unknown key goes where Properties.store puts it");
    CHECK(g_props_bad_newlines == 0, "every line ends in the platform's line.separator");
    CHECK(text && strstr(text, "spawn-protection=0") != NULL, "spawn-protection is written back once it is present");
    CHECK(text && strstr(text, "view-distance=32") != NULL, "the clamped value is written back");
    CHECK(text && strstr(text, "\nmotd=Hello \\u00A76there\n") != NULL, "Properties.store writes non-ASCII as \\uXXXX");
    CHECK(text && strstr(text, "\nlevel-name=my\\u00E9world\n") != NULL, "including what was read as ISO-8859-1");
    CHECK(text && strstr(text, "\nresource-pack=http\\://example.invalid/p.zip\n") != NULL, "and escapes ':'");
    CHECK(text && strstr(text, "\ngenerator-settings=3;minecraft\\:bedrock,2*minecraft\\:dirt;1\n") != NULL,
          "in every value");
    free(text);

    /* eula.txt (ServerEula): a missing file is created with eula=false and the server does not start; eula=true in
     * any case lets it; anything else does not */
    rmfile(PROPS_DIR, "eula.txt");
    CHECK(sv_eula_check(PROPS_DIR) == 0, "a missing eula.txt is not accepted");
    char epath[512];
    snprintf(epath, sizeof epath, "%s/eula.txt", PROPS_DIR);
    text = slurp(epath);
    CHECK(text && strncmp(text, "#By changing the setting below to TRUE you are indicating your agreement to our EULA "
                                "(https://account.mojang.com/documents/minecraft_eula).", 139) == 0,
          "it is created with vanilla's comment");
    CHECK(text && strstr(text, "\neula=false") != NULL, "and eula=false");
    free(text);
    CHECK(sv_eula_check(PROPS_DIR) == 0, "eula=false is honoured");
    CHECK(file_write(epath, (const uint8_t *)"eula=TRUE\n", 10), "wrote eula=TRUE");
    CHECK(sv_eula_check(PROPS_DIR) == 1, "Boolean.parseBoolean: TRUE in any case is accepted");
    CHECK(file_write(epath, (const uint8_t *)"eula=yes\n", 9), "wrote eula=yes");
    CHECK(sv_eula_check(PROPS_DIR) == 0, "anything else is not");
}

/* ================================================================== ops / whitelist / bans (vanilla's JSON) */
static void test_userlists(void) {
    dir_create_all(PROPS_DIR);
    snprintf(g_server.data_dir, sizeof g_server.data_dir, "%s", PROPS_DIR);
    rmfile(PROPS_DIR, "ops.json");
    rmfile(PROPS_DIR, "whitelist.json");
    rmfile(PROPS_DIR, "banned-players.json");
    rmfile(PROPS_DIR, "banned-ips.json");
    rmfile(PROPS_DIR, "usercache.json");
    sv_userlists_load();
    CHECK(g_server.ops.n == 0 && g_server.whitelist.n == 0, "the lists start empty");
    char path[512];
    snprintf(path, sizeof path, "%s/ops.json", PROPS_DIR);
    char *text = slurp(path);
    CHECK(text && !strcmp(text, "[]"), "an empty UserList is written as []");
    free(text);

    uint8_t uid[16];
    char uuid[37];
    sv_offline_uuid("Notch", uid);
    net_uuid_to_string(uid, uuid);

    ServerUser *u = sv_userlist_add(&g_server.ops);
    snprintf(u->name, sizeof u->name, "Notch");
    snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
    u->level = 4;
    u->bypass = 0;
    sv_userlist_save(&g_server.ops);
    text = slurp(path);
    CHECK(text != NULL, "ops.json written");
    if (text) {
        /* Gson with setPrettyPrinting(): two-space indent, ": " after the key, one object per entry */
        CHECK(!strncmp(text, "[\n  {\n    \"uuid\": \"", 19), "ops.json is pretty-printed Gson");
        CHECK(strstr(text, "\"name\": \"Notch\"") != NULL, "the name field");
        CHECK(strstr(text, "\"level\": 4") != NULL, "level is a number, not a string");
        CHECK(strstr(text, "\"bypassesPlayerLimit\": false") != NULL, "bypassesPlayerLimit is a boolean");
        free(text);
    }
    /* a ban carries created / source / expires / reason */
    u = sv_userlist_add(&g_server.banned_players);
    snprintf(u->name, sizeof u->name, "Griefer");
    snprintf(u->uuid, sizeof u->uuid, "00000000-0000-3000-8000-000000000001");
    snprintf(u->source, sizeof u->source, "Server");
    snprintf(u->reason, sizeof u->reason, "Banned by an operator.");
    snprintf(u->expires, sizeof u->expires, "forever");
    sv_userlist_save(&g_server.banned_players);
    u = sv_userlist_add(&g_server.banned_ips);
    snprintf(u->ip, sizeof u->ip, "10.0.0.7");
    snprintf(u->source, sizeof u->source, "Server");
    snprintf(u->reason, sizeof u->reason, "Banned by an operator.");
    sv_userlist_save(&g_server.banned_ips);
    snprintf(path, sizeof path, "%s/banned-ips.json", PROPS_DIR);
    text = slurp(path);
    CHECK(text && strstr(text, "\"ip\": \"10.0.0.7\"") != NULL, "banned-ips.json is keyed by ip, not uuid");
    CHECK(text && strstr(text, "\"expires\": \"forever\"") != NULL, "a permanent ban expires \"forever\"");
    CHECK(text && strstr(text, "\"uuid\"") == NULL, "an ip ban has no uuid field");
    free(text);

    /* everything survives a reload, and the checks the login path makes work off it */
    sv_userlists_load();
    CHECK(g_server.ops.n == 1 && !strcmp(g_server.ops.v[0].name, "Notch"), "ops.json round-trips");
    CHECK(g_server.ops.v[0].level == 4, "the level round-trips");
    CHECK(g_server.banned_players.n == 1 && g_server.banned_ips.n == 1, "the ban lists round-trip");
    char reason[256] = "";
    CHECK(sv_is_banned(NULL, "Griefer", reason, sizeof reason) == 1, "the banned player is banned");
    CHECK(!strcmp(reason, "Banned by an operator."), "the ban reason comes back");
    CHECK(sv_is_banned(NULL, "Notch", reason, sizeof reason) == 0, "somebody else is not");
    CHECK(sv_is_ip_banned("10.0.0.7", reason, sizeof reason) == 1, "the banned address is banned");
    CHECK(sv_is_ip_banned("10.0.0.8", reason, sizeof reason) == 0, "another address is not");
    CHECK(sv_can_send_commands("Notch", uid) == 1, "an operator may use commands");
    uint8_t other[16];
    sv_offline_uuid("Steve", other);
    CHECK(sv_can_send_commands("Steve", other) == 0, "somebody who is not opped may not");

    /* PlayerList.allowUserToConnect */
    int saved_max = g_server.max_players, saved_wl = g_server.whitelist_enforced;
    g_server.max_players = 8;
    g_server.whitelist_enforced = 0;
    char *refusal = sv_allow_user_to_connect("Steve", "00000000-0000-3000-8000-000000000002", "127.0.0.1");
    CHECK(refusal == NULL, "a normal player may join");
    free(refusal);
    refusal = sv_allow_user_to_connect("Griefer", NULL, "127.0.0.1");
    CHECK(refusal && strstr(refusal, "multiplayer.disconnect.banned.reason") != NULL, "a banned player is refused");
    free(refusal);
    refusal = sv_allow_user_to_connect("Steve", NULL, "10.0.0.7");
    CHECK(refusal && strstr(refusal, "multiplayer.disconnect.banned_ip.reason") != NULL, "a banned address is refused");
    free(refusal);
    g_server.whitelist_enforced = 1;
    refusal = sv_allow_user_to_connect("Steve", NULL, "127.0.0.1");
    CHECK(refusal && strstr(refusal, "not_whitelisted") != NULL, "the whitelist refuses an unknown name");
    free(refusal);
    refusal = sv_allow_user_to_connect("Notch", uuid, "127.0.0.1");
    CHECK(refusal == NULL, "an operator is let in even without a whitelist entry");
    free(refusal);
    u = sv_userlist_add(&g_server.whitelist);
    snprintf(u->name, sizeof u->name, "Steve");
    sv_userlist_save(&g_server.whitelist);
    refusal = sv_allow_user_to_connect("Steve", NULL, "127.0.0.1");
    CHECK(refusal == NULL, "a whitelisted name is let in");
    free(refusal);
    g_server.max_players = 0;
    refusal = sv_allow_user_to_connect("Steve", NULL, "127.0.0.1");
    CHECK(refusal && strstr(refusal, "server_full") != NULL, "a full server is full");
    free(refusal);
    g_server.max_players = saved_max;
    g_server.whitelist_enforced = saved_wl;

    /* usercache.json: PlayerProfileCache, a plain Gson (one line) */
    sv_usercache_add("Notch", uuid);
    snprintf(path, sizeof path, "%s/usercache.json", PROPS_DIR);
    text = slurp(path);
    CHECK(text && text[0] == '[' && !strchr(text, '\n'), "usercache.json is one line, not pretty-printed");
    CHECK(text && strstr(text, "\"expiresOn\":") != NULL, "usercache entries carry expiresOn");
    free(text);
    char back[37] = "", real[17] = "";
    CHECK(sv_usercache_lookup("notch", back, real) == 1, "the cache is looked up case-insensitively");
    CHECK(!strcmp(back, uuid) && !strcmp(real, "Notch"), "the cached profile comes back");

    /* leave nothing behind for the next test */
    g_server.ops.n = g_server.whitelist.n = g_server.banned_players.n = g_server.banned_ips.n = 0;
    g_server.usercache.n = 0;
}

/* ================================================================== ThreadLanServerPing's datagram */
static void test_lan_ping(void) {
    char msg[256];
    int n = sv_lan_ping_response("Steve - New World", "25601", msg, sizeof msg);
    CHECK(n == (int)strlen(msg), "the length is the byte count sent");
    CHECK(!strcmp(msg, "[MOTD]Steve - New World[/MOTD][AD]25601[/AD]"), "getPingResponse, byte for byte");

    /* and the listening half of the same protocol reads it back */
    char motd[256], ad[64];
    CHECK(lan_parse_ping(msg, motd, sizeof motd, ad, sizeof ad) == 1, "the client parses our announcement");
    CHECK(!strcmp(motd, "Steve - New World"), "the MOTD survives the round trip");
    CHECK(!strcmp(ad, "25601"), "the port survives the round trip");

    lan_clear();
    lan_add_server(msg, "192.168.1.5");
    CHECK(lan_server_count() == 1, "the multiplayer screen lists it once");
    const LanServer *ls = lan_server_at(0);
    CHECK(ls && !strcmp(ls->address, "192.168.1.5:25601"), "listed as <sender ip>:<announced port>");
    CHECK(ls && !strcmp(ls->motd, "Steve - New World"), "listed with the MOTD");
    lan_add_server(msg, "192.168.1.5");
    CHECK(lan_server_count() == 1, "a repeat only refreshes the entry");
    lan_clear();

    /* an empty MOTD is still a valid announcement (a world whose name is empty) */
    sv_lan_ping_response("", "1", msg, sizeof msg);
    CHECK(!strcmp(msg, "[MOTD][/MOTD][AD]1[/AD]"), "an empty MOTD");
}

/* ================================================================== the host player lives in level.dat
 * Vanilla's integrated server keeps the host - and only the host - in level.dat's Data/Player:
 * IntegratedPlayerList.writePlayerData (IntegratedPlayerList.java:23-28) stashes his compound, and
 * WorldServer.saveLevel hands it to SaveHandler.saveWorldInfoWithPlayer (WorldServer.java:776), which writes it
 * there; PlayerList.readPlayerDataFromFile (PlayerList.java:256-267) reads it back for him in preference to
 * playerdata/<uuid>.dat. Every world a vanilla client wrote has its single player there and nowhere else, so
 * without both halves opening one starts the player empty at the world spawn. */
static void test_host_player(void) {
    const char *dir = "build/tmp/hostplayer";
    dir_delete_tree(dir);                     /* nothing to remove is fine */
    dir_create_all("build/tmp");
    WorldSettings ws;
    memset(&ws, 0, sizeof ws);
    ws.seed = 99;
    ws.game_type = 1;
    ws.allow_commands = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    World *w = world_create_with(dir, "hostplayer", &ws);
    CHECK(w != NULL, "a scratch world for the host-player test");
    if (!w) return;

    /* the Player compound a vanilla client would have left behind */
    Nbt *pl = nbt_new(TAG_COMPOUND, "Player");
    nbt_set_int(pl, TAG_INT, "XpLevel", 37);
    nbt_set_int(pl, TAG_INT, "XpTotal", 1234);
    nbt_set_int(pl, TAG_INT, "SpawnX", 111);
    nbt_set_int(pl, TAG_INT, "SpawnY", 71);
    nbt_set_int(pl, TAG_INT, "SpawnZ", -222);
    nbt_set_int(pl, TAG_FLOAT, "Health", 7);
    Nbt *pos = nbt_new(TAG_LIST, "Pos");
    pos->list_type = TAG_DOUBLE;
    for (int i = 0; i < 3; i++) {
        Nbt *d = nbt_new(TAG_DOUBLE, NULL);
        d->v.d = i == 0 ? 33.5 : i == 1 ? 5.0 : -44.5;
        nbt_add(pos, d);
    }
    nbt_add(pl, pos);
    world_set_host_player(w, pl);
    nbt_free(pl);
    CHECK(w->info.player != NULL, "the world info carries a host player compound");
    world_save_all(w);
    world_close(w);

    /* it is in level.dat, where a vanilla client would look for it */
    World *check = world_open(dir, 0);
    CHECK(check != NULL, "the scratch world reopens");
    CHECK(check && check->info.player && nbt_int(check->info.player, "XpLevel", -1) == 37,
          "level.dat Data/Player survived the save");
    if (check) world_close(check);

    /* and the split server gives it to the host on login, rather than starting him empty */
    char saved_user[17];
    snprintf(saved_user, sizeof saved_user, "%s", g_net.username);
    snprintf(g_net.username, sizeof g_net.username, "HostP");
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "hostplayer", NULL, err, sizeof err) == 0, "server_start_split on the scratch world");
    if (!server_is_running()) { snprintf(g_net.username, sizeof g_net.username, "%s", saved_user); return; }
    CHECK(!strcmp(g_server.owner, "HostP"), "the server owner is the host's name");

    FakeClient hc;
    memset(&hc, 0, sizeof hc);
    CHECK(server_accept_local(&hc.conn, err, sizeof err) == 0, "the host's loopback connection");
    g_extra_conn = &hc.conn;
    {
        Buf hs = {0};
        pw_varint(&hs, 340);
        pw_string(&hs, "127.0.0.1");
        pw_i16(&hs, 0);
        pw_varint(&hs, 2);
        fc_send(&hc, 0x00, &hs);
        Buf st = {0};
        pw_string(&st, "HostP");
        fc_send(&hc, 0x00, &st);
    }
    for (int i = 0; i < 40; i++) { tick_server(1); drain_extra(); }
    ServerPlayer *sp = sv_player_by_name("HostP");
    CHECK(sp != NULL && sp->p != NULL, "the host joined");
    if (sp && sp->p) {
        CHECK(sp->p->xp_level == 37, "the host's experience level came from level.dat");
        CHECK(sp->p->has_spawn && sp->p->spawn_x == 111 && sp->p->spawn_z == -222, "and his spawn point");
        CHECK(sp->p->e.posX == 33.5 && sp->p->e.posZ == -44.5, "and his position");
        /* a change he makes goes back into level.dat, not only into playerdata */
        sp->p->xp_level = 41;
        sv_save_player(sp);
        World *ow = server_overworld();
        CHECK(ow && ow->info.player && nbt_int(ow->info.player, "XpLevel", -1) == 41,
              "saving the host refreshed level.dat's Data/Player");
    }
    g_extra_conn = NULL;
    server_stop();
    net_conn_close(&hc.conn);
    snprintf(g_net.username, sizeof g_net.username, "%s", saved_user);
    dir_delete_tree(dir);                     /* best effort */
}

/* ================================================================== the console command path */
static void test_rcon(World *w);
static void test_console(void) {
    dir_create_all(PROPS_DIR);
    dir_create_all("build/tmp/srvconsole");
    memset(&g_server, 0, sizeof g_server);
    sv_worlds_bind();   /* the world slots are storage outside the struct (server.h SV_MAX_WORLDS) */
    snprintf(g_server.data_dir, sizeof g_server.data_dir, "%s", PROPS_DIR);
    g_server.dedicated = 1;
    g_server.max_players = 8;
    g_server.op_level = 4;
    rmfile(PROPS_DIR, "ops.json");
    rmfile(PROPS_DIR, "whitelist.json");
    rmfile(PROPS_DIR, "banned-players.json");
    rmfile(PROPS_DIR, "banned-ips.json");
    sv_userlists_load();
    sv_commands_register();

    WorldSettings ws;
    memset(&ws, 0, sizeof ws);
    ws.seed = 7;
    ws.generator = "flat";
    ws.generator_options = "";
    World *w = world_create_with("build/tmp/srvconsole/world", "console", &ws);
    CHECK(w != NULL, "a world for the console test");
    if (!w) return;
    memset(&g_test_game, 0, sizeof g_test_game);
    g_test_game.world = w;
    w->game = &g_test_game;
    g_server.g = &g_test_game;
    g_server.worlds[0] = w;

    /* a built-in command, run as MinecraftServer (op level 4, no player) */
    CHECK(commands_execute_console(&g_test_game, "time set 1234") == 1, "/time set ran from the console");
    CHECK(w->info.world_time == 1234, "the console command reached the world");
    CHECK(commands_execute_console(&g_test_game, "weather thunder 60") == 1, "/weather ran from the console");
    CHECK(w->info.thundering == 1, "the weather changed");
    CHECK(commands_execute_console(&g_test_game, "gamerule keepInventory true") == 1, "/gamerule ran");
    CHECK(gamerule_int(w, "keepInventory", 0) == 1, "the gamerule was set");

    /* the dedicated-server-only commands, which exist only because sv_commands_register ran */
    CHECK(commands_execute_console(&g_test_game, "save-off") == 1, "/save-off");
    CHECK(g_server.saving_disabled == 1, "auto-saving is off");
    CHECK(commands_execute_console(&g_test_game, "save-off") == 0, "/save-off twice is a CommandException");
    CHECK(commands_execute_console(&g_test_game, "save-on") == 1, "/save-on");
    CHECK(g_server.saving_disabled == 0, "auto-saving is on again");
    CHECK(commands_execute_console(&g_test_game, "list") == 1, "/list");
    CHECK(commands_execute_console(&g_test_game, "op Notch") == 1, "/op");
    CHECK(g_server.ops.n == 1 && !strcmp(g_server.ops.v[0].name, "Notch"), "/op wrote ops.json");
    CHECK(commands_execute_console(&g_test_game, "op Notch") == 0, "/op twice fails");
    CHECK(commands_execute_console(&g_test_game, "whitelist on") == 1, "/whitelist on");
    CHECK(g_server.whitelist_enforced == 1, "the whitelist is enforced");
    CHECK(commands_execute_console(&g_test_game, "whitelist add Steve") == 1, "/whitelist add");
    CHECK(g_server.whitelist.n == 1, "whitelist.json has the entry");
    CHECK(commands_execute_console(&g_test_game, "whitelist off") == 1, "/whitelist off");
    CHECK(g_server.whitelist_enforced == 0, "the whitelist is off again");
    CHECK(commands_execute_console(&g_test_game, "ban Griefer griefing") == 1, "/ban");
    CHECK(g_server.banned_players.n == 1, "banned-players.json has the entry");
    CHECK(!strcmp(g_server.banned_players.v[0].reason, "griefing"), "the ban reason is the rest of the line");
    CHECK(!strcmp(g_server.banned_players.v[0].source, "Server"), "the source is the console sender's name");
    CHECK(commands_execute_console(&g_test_game, "pardon Griefer") == 1, "/pardon");
    CHECK(g_server.banned_players.n == 0, "the ban was lifted");
    CHECK(commands_execute_console(&g_test_game, "ban-ip 10.0.0.9") == 1, "/ban-ip");
    CHECK(g_server.banned_ips.n == 1, "banned-ips.json has the entry");
    CHECK(commands_execute_console(&g_test_game, "ban-ip nonsense") == 0, "/ban-ip on a name nobody has fails");
    CHECK(commands_execute_console(&g_test_game, "pardon-ip 10.0.0.9") == 1, "/pardon-ip");
    CHECK(g_server.banned_ips.n == 0, "the ip ban was lifted");
    CHECK(commands_execute_console(&g_test_game, "banlist") == 1, "/banlist");
    CHECK(commands_execute_console(&g_test_game, "setidletimeout 5") == 1, "/setidletimeout");
    CHECK(g_server.player_idle_timeout == 5, "the idle timeout was set");
    CHECK(commands_execute_console(&g_test_game, "deop Notch") == 1, "/deop");
    CHECK(g_server.ops.n == 0, "ops.json is empty again");
    CHECK(commands_execute_console(&g_test_game, "nosuchcommand") == 0, "an unknown command is a failure");

    /* /stop only asks; the tick loop does the stopping */
    g_server.stopping = 0;
    CHECK(commands_execute_console(&g_test_game, "stop") == 1, "/stop");
    CHECK(g_server.stopping == 1, "/stop asked the tick loop to shut down");
    g_server.stopping = 0;

    /* sv_console_command is what the reader thread feeds: a leading slash is optional, blanks are ignored */
    w->info.world_time = 0;
    sv_console_command("/time set 99");
    CHECK(w->info.world_time == 99, "sv_console_command accepts a leading slash");
    sv_console_command("   ");
    CHECK(w->info.world_time == 99, "a blank console line does nothing");

    test_rcon(w);

    g_test_game.world = NULL;
    g_server.g = NULL;
    g_server.worlds[0] = NULL;
    world_free_entities(w);
    world_close(w);
    memset(&g_server, 0, sizeof g_server);
    sv_worlds_bind();
}

/* ---- RCON (server_rcon.c) against the dedicated server's console world ---- */
static int rcon_write(NetSocket s, int32_t id, int32_t type, const char *body) {
    uint8_t b[600];
    size_t n = strlen(body);
    int32_t len = (int32_t)n + 10;
    int32_t v[3] = {len, id, type};
    for (int k = 0; k < 3; k++) for (int i = 0; i < 4; i++) b[k * 4 + i] = (uint8_t)(v[k] >> (8 * i));
    memcpy(b + 12, body, n);
    b[12 + n] = b[13 + n] = 0;
    return net_sock_send(s, b, n + 14) == (int)(n + 14);
}

/* polls the server side (sv_remote_poll, as server_main.c's loop does) until a whole response has arrived */
static int rcon_read(NetSocket s, int32_t *id, int32_t *type, char *body, size_t cap) {
    uint8_t b[5000];
    size_t have = 0;
    for (int t = 0; t < 400; t++) {
        sv_remote_poll();
        if (net_sock_wait_readable(s, 5) > 0) {
            int r = net_sock_recv(s, b + have, sizeof b - have);
            if (r < 0) return 0;
            have += (size_t)r;
        }
        if (have >= 4) {
            int32_t len = (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
            if (have >= (size_t)len + 4) {
                *id = (int32_t)((uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24);
                *type = (int32_t)((uint32_t)b[8] | (uint32_t)b[9] << 8 | (uint32_t)b[10] << 16 | (uint32_t)b[11] << 24);
                size_t bl = (size_t)len - 10;
                if (bl >= cap) bl = cap - 1;
                memcpy(body, b + 12, bl);
                body[bl] = 0;
                return 1;
            }
        }
    }
    return 0;
}

/* a UDP client for the query test (the test's own; the server's is in server_rcon.c) */
#ifdef _WIN32
#  include <winsock2.h>
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <unistd.h>
#endif
static int query_socket_open(void) { return (int)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); }
static void query_socket_close(int q) {
#ifdef _WIN32
    closesocket((SOCKET)q);
#else
    close(q);
#endif
}
static int query_exchange(int q, int port, const uint8_t *msg, size_t n, uint8_t *ans, size_t cap) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    a.sin_port = htons((unsigned short)port);
    if (sendto(q, (const char *)msg, (int)n, 0, (struct sockaddr *)&a, sizeof a) < 0) return -1;
    if (net_sock_wait_readable((NetSocket)q, 3000) <= 0) return -1;
    return (int)recvfrom(q, (char *)ans, (int)cap - 1, 0, NULL, NULL);
}

static void test_rcon(World *w) {
    char path[600];
    snprintf(path, sizeof path, "%s/server.properties", PROPS_DIR);
    static const char props[] = "enable-rcon=true\nrcon.port=45173\nrcon.password=hunter2\n"
                                "enable-query=true\nquery.port=45174\n";
    file_write(path, (const uint8_t *)props, sizeof props - 1);
    sv_props_load(&g_server.props, path);
    CHECK(g_server.props.enable_rcon == 1, "enable-rcon read");
    g_server.port = 45163;
    sv_remote_start(path);
    char err[200] = "";
    NetSocket s = net_sock_connect("127.0.0.1", 45173, 3000, err, sizeof err);
    CHECK(s != NET_INVALID_SOCKET, "RConThreadMain accepts a connection on rcon.port");
    if (s == NET_INVALID_SOCKET) { sv_remote_stop(); return; }
    int32_t id = 0, type = 0;
    char body[4200];
    rcon_write(s, 5, 2, "list");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == -1 && type == 2 && !body[0],
          "a command before SERVERDATA_AUTH gets the login-failed answer (id -1, type 2)");
    rcon_write(s, 6, 3, "wrong");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == -1 && type == 2, "a wrong password is refused");
    rcon_write(s, 7, 3, "hunter2");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == 7 && type == 2 && !body[0],
          "the right password is answered with the request id and type 2");
    rcon_write(s, 8, 2, "time set 4321");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == 8 && type == 0, "a command gets a type 0 response");
    CHECK(!strcmp(body, "Set the time to 4321"), "carrying what the command sent to RConConsoleSource");
    CHECK(w->info.world_time == 4321, "and the command ran on the world");
    rcon_write(s, 9, 2, "/nosuchcommand");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == 9 && strstr(body, "Unknown command") != NULL,
          "an unknown command answers with the CommandNotFoundException text");
    rcon_write(s, 10, 7, "");
    CHECK(rcon_read(s, &id, &type, body, sizeof body) && id == 10 && type == 0 && !strcmp(body, "Unknown request 7"),
          "an unknown packet type answers \"Unknown request <hex>\"");
    net_sock_close(s);

    /* the GS4 query, answered by its own thread: the handshake's challenge, then the basic status */
    {
        int q = query_socket_open();
        CHECK(q >= 0, "a UDP socket for the query");
        uint8_t hs[7] = {0xFE, 0xFD, 9, 1, 2, 3, 4}, ans[1460];
        int n = q >= 0 ? query_exchange(q, 45174, hs, sizeof hs, ans, sizeof ans) : -1;
        CHECK(n > 6 && ans[0] == 9 && !memcmp(ans + 1, hs + 3, 4), "the handshake was answered with the request id");
        if (n > 6) {
            ans[n] = 0;
            long ch = strtol((const char *)ans + 5, NULL, 10);
            uint8_t st[11] = {0xFE, 0xFD, 0, 1, 2, 3, 4, (uint8_t)(ch >> 24), (uint8_t)(ch >> 16), (uint8_t)(ch >> 8), (uint8_t)ch};
            sv_remote_poll();                     /* the server thread's copy of what the query reports */
            int m = query_exchange(q, 45174, st, sizeof st, ans, sizeof ans);
            CHECK(m > 5 && ans[0] == 0 && !memcmp(ans + 1, hs + 3, 4), "the basic status came back for that challenge");
            if (m > 5) {
                ans[m] = 0;
                CHECK(!strcmp((const char *)ans + 5 + strlen((const char *)ans + 5) + 1, "SMP"), "with the game type SMP after the MOTD");
            }
        }
        if (q >= 0) query_socket_close(q);
    }
    sv_remote_stop();
    s = net_sock_connect("127.0.0.1", 45173, 500, err, sizeof err);
    CHECK(s == NET_INVALID_SOCKET, "the RCON port is closed once the listener stops");
    if (s != NET_INVALID_SOCKET) net_sock_close(s);
}

/* java_chm_order against Java 8: the iteration order of a ConcurrentHashMap after 24 put()s (it has grown to 64
 * buckets where a HashMap would still have 32) - StatisticsManager.statsData's order, which stats files follow */
static void test_chm_order(void) {
    static const char *const K[24] = {"stat.k31190", "stat.k77678", "stat.k71333", "stat.k17094", "stat.k48490",
        "stat.k79157", "stat.k62135", "stat.k82014", "stat.k76133", "stat.k8588", "stat.k79377", "stat.k1725",
        "stat.k61503", "stat.k33994", "stat.k72192", "stat.k30714", "stat.k25132", "stat.k93998", "stat.k61638",
        "stat.k70906", "stat.k72041", "stat.k62436", "stat.k52053", "stat.k83763"};
    static const char *const JAVA[24] = {"stat.k71333", "stat.k72041", "stat.k17094", "stat.k79377", "stat.k79157",
        "stat.k52053", "stat.k61503", "stat.k72192", "stat.k62436", "stat.k77678", "stat.k33994", "stat.k62135",
        "stat.k70906", "stat.k1725", "stat.k93998", "stat.k31190", "stat.k76133", "stat.k8588", "stat.k48490",
        "stat.k61638", "stat.k82014", "stat.k25132", "stat.k83763", "stat.k30714"};
    int32_t h[24];
    int perm[24];
    for (int i = 0; i < 24; i++) h[i] = java_string_hash(K[i]);
    java_chm_order(h, 24, -1, perm);
    int same = 1;
    for (int i = 0; i < 24; i++) if (strcmp(K[perm[i]], JAVA[i])) same = 0;
    CHECK(same, "ConcurrentHashMap iteration order matches Java 8's for 24 statistics");
}

/* ================================================================== leaving the End
 * EntityPlayerMP.changeDimension(1) in the End - the exit portal - takes the player out of the End's world there and
 * then (World.removeEntity): whoever was watching it is told it is gone, nothing in the End can find it, and it goes
 * nowhere until its client has shown the credits and sent CPacketClientStatus(PERFORM_RESPAWN), which recreates it
 * in the overworld with what it carried (PlayerList.recreatePlayerEntity(player, 0, true)). Meanwhile it is still in
 * the player list: /kill finds it by name and does nothing (invulnerableDimensionChange), @a does not find it, and
 * logging out saves it where it stood - so it comes back in the End, in the portal, and leaves through it again. */
static void end_pump(FakeClient *a, FakeClient *b, int ticks) {   /* ticks the server for a, keeps b drained */
    for (int i = 0; i < ticks; i++) { fc_pump(a, 1); fc_drain(b, 1); }
}

static void end_confirm(FakeClient *fc) {           /* CPacketConfirmTeleport for the last SPacketPlayerPosLook */
    Buf b = {0};
    pw_varint(&b, fc->teleport_id);
    fc_send(fc, CP_CONFIRM_TELEPORT, &b);
}

static int end_in_list(World *w, Entity *e) {
    for (int i = 0; i < world_entity_count(w); i++) if (world_entity_at(w, i) == e) return 1;
    return 0;
}

static int end_diamonds(const Player *p) {
    int n = 0;
    for (int i = 0; i < INV_MAIN; i++) if (!stack_empty(&p->main[i]) && p->main[i].id == 264) n += p->main[i].count;
    return n;
}

static void end_respawn(FakeClient *fc) {          /* the credits screen closing: CPacketClientStatus(PERFORM_RESPAWN) */
    Buf st = {0};
    pw_varint(&st, 0);
    fc_send(fc, CP_CLIENT_STATUS, &st);
}

static void test_end_exit(void) {
    const char *dir = "build/tmp/endexittest";
    WorldSettings ws = {0};
    ws.seed = 2468;
    ws.game_type = 1;             /* creative: the dragon leaves both players alone (getNearestAttackablePlayer) */
    ws.allow_commands = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    dir_delete_tree(dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "endexittest", &ws, err, sizeof err) == 0, "end exit: server_start_split");
    if (!server_is_running()) return;
    World *w = sv_world(0), *end = sv_world(1);
    CHECK(w && end, "end exit: the overworld and the End are open");
    if (!w || !end) { server_stop(); return; }
    sv_chunkmap_set_view(w, 3);
    sv_chunkmap_set_view(end, 3);
    g_server.commands_allowed_for_all = 1;
    static FakeClient lc, wc;     /* the player who leaves, and one who watches it go */
    CHECK(fc_join_local(&wc, "Watcher"), "end exit: the watcher joined");
    CHECK(fc_join_local(&lc, "Leaver"), "end exit: the leaver joined");
    ServerPlayer *ls = sv_player_by_name("Leaver"), *wsp = sv_player_by_name("Watcher");
    if (!ls || !wsp || !lc.in_play || !wc.in_play) { server_stop(); return; }
    sv_update_permission_level(wsp);

    /* both into the End, onto the obsidian platform; the watcher steps two blocks along it */
    sv_change_dimension(wsp, 1);
    end_pump(&wc, &lc, 2);
    end_confirm(&wc);
    sv_change_dimension(ls, 1);
    end_pump(&lc, &wc, 2);
    end_confirm(&lc);
    end_pump(&lc, &wc, 4);
    CHECK(ls->p->e.world == end && wsp->p->e.world == end, "end exit: both players are in the End");
    if (ls->p->e.world != end || wsp->p->e.world != end) { server_stop(); return; }
    int lid = ls->p->e.id;
    double px = ls->p->e.posX, py = ls->p->e.posY, pz = ls->p->e.posZ;
    sv_set_player_location(wsp, px + 2.0, py, pz, 0.0f, 0.0f, 0);
    end_pump(&wc, &lc, 2);
    end_confirm(&wc);
    for (int i = 0; i < 400 && !sv_track_is_tracking(wsp, &ls->p->e); i++) end_pump(&wc, &lc, 1);
    end_pump(&wc, &lc, 4);
    CHECK(sv_track_is_tracking(wsp, &ls->p->e) && wc.spawn_player_eid == lid, "end exit: the watcher sees the leaver");
    CHECK(sv_chunkmap_player_count(end) == 2, "end exit: both are in the End's chunk map");

    /* five diamonds to carry out, and the exit portal under the leaver's feet: the collisions the server runs for its
     * player every tick (player_server_tick) find it without a movement packet */
    stack_free(&ls->p->main[3]);
    ls->p->main[3] = stack_make(264, 5, 0);
    BState portal = block_state_from_legacy(119, 0);   /* minecraft:end_portal */
    world_set_state(end, floor_i(px), floor_i(py), floor_i(pz), portal, 2);
    wc.destroyed_n = 0;
    for (int i = 0; i < 100 && lc.credits == 0; i++) end_pump(&lc, &wc, 1);
    end_pump(&lc, &wc, 2);
    fc_drain(&wc, 1);
    CHECK(lc.credits == 1 && lc.credits_value == 1.0f, "end exit: the portal sent SPacketChangeGameState(4, 1): the credits, with the poem");
    CHECK(ls->queued_end_exit && ls->p->seen_credits, "end exit: queuedEndExit, seenCredits");
    CHECK(!end_in_list(end, &ls->p->e) && world_entity_by_id(end, lid) == NULL,
          "end exit: the leaver is out of the End's entity list at once (World.removeEntity)");
    CHECK(ls->p->e.world == end && ls->p->e.dimension == 1, "end exit: but keeps its world and dimension until the respawn");
    CHECK(sv_player_by_name("Leaver") == ls && g_server.player_count == 2, "end exit: and its place in the player list");
    CHECK(fc_was_destroyed(&wc, lid), "end exit: the watcher was sent SPacketDestroyEntities for it");
    CHECK(!sv_track_is_tracking(wsp, &ls->p->e), "end exit: and tracks it no more");
    CHECK(sv_chunkmap_player_count(end) == 2, "end exit: its chunk map entry stays until recreatePlayerEntity");

    /* the credits run: it still stands in the portal, which asks again every tick, and nothing changes */
    int spawns = wc.spawn_players, credits = lc.credits, health_before = lc.health_updates;
    ls->p->e.health = 15.0f;                           /* onUpdateEntity's change detection goes on */
    end_pump(&lc, &wc, 40);
    fc_drain(&wc, 1);
    CHECK(lc.credits == credits, "end exit: one SPacketChangeGameState(4) however long it stands in the portal");
    CHECK(!end_in_list(end, &ls->p->e) && ls->removed_from_world, "end exit: and it stays out of the End's world");
    CHECK(wc.spawn_players == spawns && !sv_track_is_tracking(wsp, &ls->p->e), "end exit: the watcher is not shown it again");
    CHECK(lc.health_updates > health_before, "end exit: NetHandlerPlayServer.update still runs onUpdateEntity (SPacketUpdateHealth)");

    /* commands: @a goes through the worlds' player lists and does not find it; a name goes through the player list */
    fc_command(&wc, "/effect @a minecraft:speed 30 1");
    fc_drain(&lc, 1);
    CHECK(entity_potion_amplifier(&wsp->p->e, EFF_SPEED) == 1, "end exit: /effect @a reached the watcher");
    CHECK(entity_potion_amplifier(&ls->p->e, EFF_SPEED) < 0, "end exit: but not the player who is out of the world");
    float hp = ls->p->e.health;
    fc_command(&wc, "/kill Leaver");
    fc_drain(&lc, 1);
    CHECK(strstr(wc.last_chat, "Killed Leaver") != NULL, "end exit: /kill finds it by name");
    CHECK(!ls->p->dead && ls->p->e.health == hp, "end exit: and does nothing (invulnerableDimensionChange)");

    /* the credits end: PERFORM_RESPAWN recreates it in the overworld, carrying everything */
    lc.respawns = 0;
    end_respawn(&lc);
    for (int i = 0; i < 100 && lc.respawns == 0; i++) end_pump(&lc, &wc, 1);
    end_pump(&lc, &wc, 4);
    CHECK(lc.respawns == 1 && lc.respawn_dim == 0, "end exit: PERFORM_RESPAWN sent SPacketRespawn(0)");
    CHECK(ls->p->e.world == w && ls->p->e.dimension == 0 && end_in_list(w, &ls->p->e) && world_entity_by_id(w, lid) == &ls->p->e,
          "end exit: the player is in the overworld's entity list, with its id");
    CHECK(!end_in_list(end, &ls->p->e), "end exit: and in the End's no more");
    CHECK(!ls->queued_end_exit && !ls->removed_from_world && !ls->p->e.isDead && !ls->p->dead, "end exit: alive, nothing queued");
    CHECK(end_diamonds(ls->p) == 5, "end exit: with its inventory (conqueredEnd)");
    CHECK(sv_chunkmap_player_count(end) == 1 && sv_chunkmap_player_count(w) == 1, "end exit: the chunk maps moved with it");
    CHECK(!ls->invulnerable_dimension_change, "end exit: the recreated player is not invulnerable");

    /* back in, out again, and logging out during the (second) credits: saved where it stood, in the End */
    sv_change_dimension(ls, 1);
    end_pump(&lc, &wc, 2);
    end_confirm(&lc);
    end_pump(&lc, &wc, 4);
    CHECK(ls->p->e.world == end, "end exit: into the End again");
    px = ls->p->e.posX; py = ls->p->e.posY; pz = ls->p->e.posZ;
    world_set_state(end, floor_i(px), floor_i(py), floor_i(pz), portal, 2);   /* the arrival cleared the platform */
    for (int i = 0; i < 100 && lc.credits == credits; i++) end_pump(&lc, &wc, 1);
    CHECK(lc.credits == credits + 1 && lc.credits_value == 0.0f, "end exit: the second time the credits come without the poem");
    CHECK(ls->removed_from_world && !end_in_list(end, &ls->p->e), "end exit: and the player is out of the End's world again");
    char uuid[37];
    snprintf(uuid, sizeof uuid, "%s", ls->uuid_str);
    net_conn_close(&lc.conn);
    for (int i = 0; i < 6; i++) { tick_server(1); fc_drain(&wc, 1); }
    CHECK(sv_player_by_name("Leaver") == NULL && g_server.player_count == 1, "end exit: logging out during the credits");
    CHECK(sv_chunkmap_player_count(end) == 1, "end exit: let go of the End's chunk map");
    {
        Nbt *t = world_read_player_data(w, uuid);
        CHECK(t != NULL, "end exit: the player was saved");
        if (t) {
            Nbt *pos = nbt_get(t, "Pos");
            CHECK(nbt_int(t, "Dimension", -9) == 1, "end exit: in the End, where it stood (writePlayerData of the player as it is)");
            CHECK(pos && pos->count == 3 && fabs(pos->children[0]->v.d - px) < 0.01 && fabs(pos->children[2]->v.d - pz) < 0.01,
                  "end exit: at the portal");
            CHECK(nbt_int(t, "seenCredits", 0) == 1, "end exit: having seen the credits");
            int dia = 0;
            Nbt *inv = nbt_get(t, "Inventory");
            for (int i = 0; inv && i < inv->count; i++)
                if (!strcmp(nbt_string(inv->children[i], "id", ""), "minecraft:diamond")) dia += (int)nbt_int(inv->children[i], "Count", 0);
            CHECK(dia == 5, "end exit: with its inventory");
            nbt_free(t);
        }
    }
    /* readPlayerDataFromFile: back in the End, in the portal - which takes it out again, straight to the respawn */
    CHECK(fc_join_local(&lc, "Leaver"), "end exit: the leaver rejoined");
    ls = sv_player_by_name("Leaver");
    if (!ls) { server_stop(); g_test_game.world = NULL; return; }
    CHECK(lc.join_dim == 1, "end exit: SPacketJoinGame says dimension 1");
    for (int i = 0; i < 100 && lc.credits == 0; i++) end_pump(&lc, &wc, 1);
    CHECK(lc.credits == 1 && lc.credits_value == 0.0f && ls->removed_from_world,
          "end exit: the portal it stands in takes it out again, without the poem");
    lc.respawns = 0;
    end_respawn(&lc);
    for (int i = 0; i < 100 && lc.respawns == 0; i++) end_pump(&lc, &wc, 1);
    CHECK(lc.respawns == 1 && ls->p->e.world == w && end_in_list(w, &ls->p->e) && end_diamonds(ls->p) == 5,
          "end exit: and the client's PERFORM_RESPAWN brings it to the overworld");
    net_conn_close(&lc.conn);
    net_conn_close(&wc.conn);
    tick_server(4);
    server_stop();
    g_test_game.world = NULL;
}

/* ================================================================== Teleporter (net.minecraft.world.Teleporter)
 * placeInExistingPortal searches every column within 128 blocks, and vanilla's world.getBlockState loads or generates
 * the chunks it touches: a portal in a chunk nobody has loaded is still found (it used to be skipped, and a player
 * coming back from the Nether got a new portal built beside the old one). The entity comes out lined up by its
 * lastPortalVec and turned by teleportDirection against the portal's facing; destinationCoordinateCache keeps the
 * find per arrival column until removeStalePortalLocations drops it, 300 ticks unused, on a hundredth tick. */
#define TP_CHECKF(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                                           fprintf(stderr, "\n"); fails++; } } while (0)

/* the pig that came through last: the newest entity id (the chunks the search generated may have pigs of their own,
 * spawned before the traveller's copy is made), unless that is one seen before */
static Entity *tp_pig_other_than(World *w, int a, int b) {
    Entity *best = NULL;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && e->type && entity_is_type(e, "pig") && (!best || e->id > best->id)) best = e;
    }
    return best && best->id != a && best->id != b ? best : NULL;
}

static Entity *tp_send_pig(World *nether) {
    Entity *pig = entity_summon(nether, "pig", 258.5, 64.0, 258.5);   /* 8:1 -> (2068, 2068) in the overworld */
    if (pig && sv_entity_change_dimension(pig, 0) != 1) return NULL;
    return pig;
}

static void test_teleporter(void) {
    const char *dir = "build/tmp/teleportertest";
    WorldSettings ws = {0};
    ws.seed = 97531;
    ws.game_type = 1;
    ws.generator = "flat";   /* grass at y = 3, air from 4 up; cheap to generate across the search's 17 x 17 chunks */
    ws.generator_options = "";
    dir_delete_tree(dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    char err[256];
    CHECK(server_start_split(&g_test_game, dir, "teleportertest", &ws, err, sizeof err) == 0, "teleporter: server_start_split");
    if (!server_is_running()) return;
    World *w = sv_world(0), *nether = sv_world(-1);
    CHECK(w && nether, "teleporter: the overworld and the Nether are open");
    if (!w || !nether) { server_stop(); return; }

    /* a 4 x 5 portal along X at x 2000..2003, z 2000, 68 blocks from where the pigs arrive, its chunk saved and
     * unloaded (a fresh world of the test's own, so it may save) */
    BState portal = block_state_from_legacy(90, 1), obsidian = block_state_from_legacy(49, 0);
    world_get_chunk(w, 125, 125);
    for (int dy = 0; dy <= 4; dy++)
        for (int dx = 0; dx <= 3; dx++)
            world_set_state(w, 2000 + dx, 4 + dy, 2000, dx == 0 || dx == 3 || dy == 0 || dy == 4 ? obsidian : portal, 2);
    CHECK(BS_ID(world_get_state(w, 2001, 5, 2000)) == 90 && BS_ID(world_get_state(w, 2002, 7, 2000)) == 90, "teleporter: the portal stands");
    world_unload_chunk(w, 125, 125);
    region_flush();
    CHECK(!world_is_chunk_loaded(w, 125, 125), "teleporter: and its chunk is not loaded");
    CHECK(!world_is_chunk_loaded(w, 2068 >> 4, 2068 >> 4), "teleporter: nor is the arrival chunk");

    /* a pig that went into a portal facing south, a quarter of the way across and at its bottom, looking 30 degrees
     * and moving (0.1, 0, 0.2) */
    world_get_chunk(nether, 16, 16);
    Entity *pig = entity_summon(nether, "pig", 258.5, 64.0, 258.5);
    CHECK(pig != NULL, "teleporter: a pig in the Nether");
    if (!pig) { server_stop(); g_test_game.world = NULL; return; }
    pig->have_last_portal = 1;
    pig->last_portal_x = 258; pig->last_portal_y = 64; pig->last_portal_z = 258;
    pig->portal_vec_x = 0.25;
    pig->portal_vec_y = 1.0;
    pig->teleport_direction = FACE_SOUTH;
    pig->rotationYaw = 30.0f;
    pig->motionX = 0.1; pig->motionY = 0.0; pig->motionZ = 0.2;
    CHECK(sv_entity_change_dimension(pig, 0) == 1, "teleporter: the pig travels to the overworld");
    Entity *a = tp_pig_other_than(w, -1, -1);
    CHECK(a != NULL, "teleporter: and arrives");
    CHECK(world_is_chunk_loaded(w, 125, 125), "teleporter: the search loaded the portal's chunk");
    int cx = 0, cy = 0, cz = 0;
    CHECK(dimension_portal_cached(w, 2068, 2068, &cx, &cy, &cz) && cx == 2002 && cy == 5 && cz == 2000,
          "teleporter: the find is cached for the arrival column: the bottom of the nearest portal column");
    int a_id = a ? a->id : -1;
    if (a) {
        /* both sides open: the pattern faces south (positive on a tie), its front top left the east column's top;
         * 1 - 0.25 of the width back from x 2003 is 2001.5, the bottom is y 5, and moveToBlockPosAndAngles centres it */
        TP_CHECKF(a->posX == 2001.5 && a->posY == 5.0 && a->posZ == 2000.5,
               "teleporter: the pig came out of the existing portal at (2001.5, 5, 2000.5), not (%.2f, %.2f, %.2f)", a->posX, a->posY, a->posZ);
        /* forwards SOUTH, teleportDirection SOUTH: forwards.getOpposite() == teleportDirection.getOpposite() */
        TP_CHECKF(a->rotationYaw == -150.0f, "teleporter: yaw 30 - 2 * 90 + 0 * 90 = -150, not %.2f", a->rotationYaw);
        TP_CHECKF(fabs(a->motionX + 0.1) < 1e-9 && fabs(a->motionZ + 0.2) < 1e-9,
               "teleporter: the motion reversed to (-0.1, -0.2), not (%.3f, %.3f)", a->motionX, a->motionZ);
    }
    /* nothing was built near the arrival point: placeInExistingPortal never builds */
    int built = 0;
    for (int dx = -20; dx <= 20 && !built; dx++)
        for (int dz = -20; dz <= 20 && !built; dz++)
            for (int y = 4; y < 80 && !built; y++)
                if (BS_ID(world_get_state(w, 2068 + dx, y, 2068 + dz)) == 90) built = 1;
    CHECK(!built, "teleporter: and no portal was built where it arrived");

    /* the cache is used as it is: with the portal gone, a pig arriving at the same column goes where it was (the
     * 1 x 1 pattern of a block that is no portal now, facing north) and refreshes the entry */
    for (int dy = 0; dy <= 4; dy++)
        for (int dx = 0; dx <= 3; dx++) world_set_state(w, 2000 + dx, 4 + dy, 2000, BS_AIR, 2);
    w->info.total_time += 250;
    int64_t used = w->info.total_time;
    tp_send_pig(nether);
    Entity *b = tp_pig_other_than(w, a_id, -1);
    CHECK(b != NULL, "teleporter: a second pig arrives");
    int b_id = b ? b->id : -1;
    if (b) TP_CHECKF(b->posX == 2002.5 && b->posY == 5.0 && b->posZ == 2000.5,
                  "teleporter: at the cached portal (2002.5, 5, 2000.5), not (%.2f, %.2f, %.2f)", b->posX, b->posY, b->posZ);

    /* removeStalePortalLocations from WorldServer.tick: a hundredth tick less than 300 after the use keeps it, the
     * first one after drops it */
    w->info.total_time = (used / 100) * 100 + 99;
    tick_server(1);
    CHECK(w->info.total_time % 100 == 0 && dimension_portal_cached(w, 2068, 2068, &cx, &cy, &cz),
          "teleporter: an entry used within 300 ticks stays");
    w->info.total_time = ((used + 300) / 100) * 100 + 99;
    tick_server(1);
    CHECK(!dimension_portal_cached(w, 2068, 2068, &cx, &cy, &cz), "teleporter: one unused for over 300 ticks goes");
    /* and the next pig searches again, finds no portal anywhere, and stays at the scaled position */
    tp_send_pig(nether);
    Entity *c = tp_pig_other_than(w, a_id, b_id);
    CHECK(c != NULL, "teleporter: a third pig arrives");
    if (c) TP_CHECKF(c->posX == 2068.5 && c->posZ == 2068.5,
                  "teleporter: with no portal left it stays at (2068.5, 2068.5), not (%.2f, %.2f)", c->posX, c->posZ);
    CHECK(!dimension_portal_cached(w, 2068, 2068, &cx, &cy, &cz), "teleporter: and nothing is cached for a search that found nothing");
    server_stop();
    g_test_game.world = NULL;
}

/* ================================================================== a Lua mod's container over the network
 * tests/luasys/lgui: a container of the mod's own (mod_lua_gui.lua / mod_lua_gui.c) opened for a player of the
 * server with sc.gui.open, as FMLNetworkHandler.openGui opens a Forge mod's: FML's OpenGui on the mod channel, then
 * SPacketWindowItems. The client runs the game's own client half too (FakeClient.client_half): the Lua screen
 * net_client.c's FML handler opens, its slots where the mod put them, its prediction of each click by the mod's slot
 * rules and transferStackInSlot ranges (which the server must accept), the window properties into the mod's
 * updateProgressBar, the buttons as CPacketEnchantItem, and closing from either side. */
/* CHECK with the values that failed */
#define CHECKF(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                                        fprintf(stderr, "\n"); fails++; } } while (0)
static char g_lgui_reply[256];
static void lgui_reply(void *ctx, const char *text) { (void)ctx; snprintf(g_lgui_reply, sizeof g_lgui_reply, "%s", text); }
static const char *lgui(World *w, const char *a0, const char *a1, const char *a2) {
    char *argv[3] = {(char *)a0, (char *)a1, (char *)a2};
    int argc = a2 ? 3 : a1 ? 2 : 1;
    g_lgui_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook("lgui", "Boxer", NULL, w, 4, argc, argv, lgui_reply, NULL) != 1)
        snprintf(g_lgui_reply, sizeof g_lgui_reply, "(the command failed)");
    return g_lgui_reply;
}

/* the client's click: its own prediction (Container.slotClick on the screen's container, as
 * PlayerControllerMP.windowClick runs it), then CPacketClickWindow with the predicted stack; 1 when the server
 * accepted it (SPacketConfirmTransaction true) */
static int lgui_click(FakeClient *fc, ContainerScreen *cs, int window, int slot, int button, int mode, int action) {
    ItemStack claimed = container_slot_click(&cs->c, slot, button, mode);
    fc->tx_count = 0;
    fc_click(fc, window, slot, button, mode, action, &claimed);
    stack_free(&claimed);
    fc_wait(fc, &fc->tx_count, 1, 4);
    fc_pump(fc, 1);
    return fc->tx_count == 1 && fc->tx_action == action && fc->tx_accepted;
}

/* the client's screen against the server: the player's 36 slots under the window and the cursor */
static int lgui_agrees(ContainerScreen *cs, const Player *sp_p) {
    int bad = 0;
    for (int i = 3; i < cs->c.count; i++) {
        const ItemStack *c = cs->c.slots[i].st, *s = &sp_p->main[cs->c.slots[i].index];
        if (stack_empty(c) != stack_empty(s) || (!stack_empty(c) && (c->id != s->id || c->count != s->count))) bad++;
    }
    const ItemStack *cc = &g_game.player->cursor, *sc = &sp_p->cursor;
    if (stack_empty(cc) != stack_empty(sc) || (!stack_empty(cc) && (cc->id != sc->id || cc->count != sc->count))) bad++;
    return bad == 0;
}

static void test_lua_container(void) {
    const char *dir = "build/tmp/luagui";
    dir_delete_tree(dir);
    dir_create_all("build/tmp/luagui/mods/lgui");
    const char *files[2] = {"mod.json", "init.lua"};
    for (int i = 0; i < 2; i++) {
        char src[256], dst[256];
        size_t len = 0;
        snprintf(src, sizeof src, "tests/luasys/lgui/%s", files[i]);
        snprintf(dst, sizeof dst, "%s/mods/lgui/%s", dir, files[i]);
        uint8_t *data = file_read(src, &len);
        CHECKF(data && file_write(dst, data, len), "lua container: copied the test mod's %s", files[i]);
        free(data);
    }
    mods_init(dir);
    CHECKF(mods_count() == 1, "lua container: the test mod loaded (tests/luasys/lgui; the log says why not)");
    if (mods_count() != 1) { mods_shutdown(); return; }
    mods_start(&g_game);

    WorldSettings ws = {0};
    ws.seed = 77;
    ws.game_type = 0;
    ws.allow_commands = 1;
    ws.generator = "flat";
    ws.generator_options = "";
    char wdir[128], err[256];
    snprintf(wdir, sizeof wdir, "%s/world", dir);
    memset(&g_test_game, 0, sizeof g_test_game);
    snprintf(g_test_game.game_dir, sizeof g_test_game.game_dir, "build/tmp");
    CHECKF(server_start_split(&g_test_game, wdir, "luagui", &ws, err, sizeof err) == 0, "lua container: server_start_split");
    if (!server_is_running()) { mods_shutdown(); return; }
    World *w = sv_world(0);
    static FakeClient fc;
    static Player client_player;
    Player *saved_player = g_game.player;
    Game *saved_net_game = g_net.game;
    CHECKF(fc_join_local(&fc, "Boxer"), "lua container: the player joined");
    ServerPlayer *sp = sv_player_by_name("Boxer");
    if (!sp || !sp->p || !fc.in_play) { server_stop(); mods_shutdown(); return; }
    Player *p = sp->p;
    int coal = item_by_name("minecraft:coal")->id, stone = item_by_name("minecraft:stone")->id;
    int diamond = item_by_name("minecraft:diamond")->id;
    for (int i = 0; i < 36; i++) { stack_free(&p->main[i]); p->main[i] = stack_make(0, 0, 0); }
    p->main[0] = stack_make(coal, 20, 0);
    p->main[1] = stack_make(stone, 5, 0);

    /* the client: a player of its own whose inventory the window's packets fill, the screen net_client.c opens */
    memset(&client_player, 0, sizeof client_player);
    g_game.player = &client_player;
    g_net.game = &g_game;
    fc.client_half = 1;
    fc.fml_opens = fc.win_items_packets = 0;
    int opened = atoi(lgui(w, "open", "Boxer", NULL));
    fc_wait(&fc, &fc.win_items_packets, 1, 6);
    CHECKF(fc.fml_opens == 1 && !strcmp(fc.fml_mod, "lgui") && fc.fml_gui == 0,
          "lua container: FML's OpenGui on the mod channel (%d, %s, gui %d)", fc.fml_opens, fc.fml_mod, fc.fml_gui);
    int win = fc.fml_window;
    CHECKF(win > 0 && win == opened && sv_window_id(sp) == win, "lua container: one window id on both sides (%d, %d, %d)",
          win, opened, sv_window_id(sp));
    CHECKF(fc.win_items_window == win && fc.win_items_count == 39, "lua container: SPacketWindowItems: 3 own + 36 player slots (%d)",
          fc.win_items_count);
    CHECKF(fc.win_items[30].id == coal && fc.win_items[30].count == 20 && fc.win_items[31].id == stone,
          "lua container: the hotbar under the mod's slots (30: %d x%d)", fc.win_items[30].id, fc.win_items[30].count);
    ContainerScreen *cs = client_half_screen();
    CHECKF(cs != NULL, "lua container: the client shows the mod's GuiContainer");
    if (!cs) goto done;
    CHECKF(cs->c.count == 39 && cs->xsize == 176 && cs->ysize == 166, "lua container: the screen's 39 slots, 176x166");
    CHECKF(cs->c.slots[0].inv == INV_TILE && cs->c.slots[0].x == 56 && cs->c.slots[0].y == 17 && cs->c.slots[2].x == 116 &&
          cs->c.slots[3].inv == INV_PLAYER && cs->c.slots[3].index == 9 && cs->c.slots[3].x == 8 && cs->c.slots[3].y == 84 &&
          cs->c.slots[30].index == 0 && cs->c.slots[30].y == 142, "lua container: the slots where the mod put them");
    CHECKF(cs->c.slots[30].st->id == coal && cs->c.slots[30].st->count == 20, "lua container: the client's hotbar from the window");
    /* detectAndSendChanges' ints, on the next tick: SPacketWindowProperty into updateProgressBar (gui.data) */
    fc_pump(&fc, 2);
    CHECKF(fc.prop_of[0] == 5 && fc.prop_of[1] == 200, "lua container: the window properties went out (%d, %d)", fc.prop_of[0], fc.prop_of[1]);
    char want[64];
    snprintf(want, sizeof want, "%d 5 200", win);
    CHECKF(!strcmp(lgui(w, "client", NULL, NULL), want), "lua container: the client's gui.data: %s", g_lgui_reply);

    /* the client's rules are the server's: coal only, 16 at most, in the fuel slot; nothing into the output */
    ItemStack st_coal = stack_make(coal, 1, 0), st_stone = stack_make(stone, 1, 0);
    CHECKF(cs->c.custom_valid(&cs->c, 0, &st_coal) && !cs->c.custom_valid(&cs->c, 0, &st_stone) &&
          !cs->c.custom_valid(&cs->c, 2, &st_coal) && cs->c.custom_valid(&cs->c, 1, &st_stone) &&
          cs->c.custom_limit(&cs->c, 0) == 16, "lua container: Slot.isItemValid / getSlotStackLimit on the client");
    stack_free(&st_coal);
    stack_free(&st_stone);
    int action = 1;
    /* stone onto the fuel slot: refused there by both, put back */
    CHECKF(lgui_click(&fc, cs, win, 31, 0, 0, action++), "lua container: picking up the stone accepted");
    CHECKF(lgui_click(&fc, cs, win, 0, 0, 0, action++), "lua container: the stone onto the fuel slot: both refuse it alike");
    CHECKF(!strcmp(lgui(w, "store", NULL, NULL), "- - -"), "lua container: the fuel slot stayed empty: %s", g_lgui_reply);
    CHECKF(lgui_click(&fc, cs, win, 31, 0, 0, action++), "lua container: the stone put back");
    /* coal: 16 of the 20 go in (getSlotStackLimit), 4 stay on the cursor and go back */
    CHECKF(lgui_click(&fc, cs, win, 30, 0, 0, action++), "lua container: picking up the coal");
    CHECKF(lgui_click(&fc, cs, win, 0, 0, 0, action++), "lua container: the coal into the fuel slot, 16 of it");
    CHECKF(!strcmp(lgui(w, "store", NULL, NULL), "minecraft:coalx16 - -"), "lua container: the mod's storage: %s", g_lgui_reply);
    CHECKF(lgui_click(&fc, cs, win, 30, 0, 0, action++), "lua container: the rest back on the hotbar");
    CHECKF(lgui_agrees(cs, p), "lua container: the client's inventory and cursor are the server's");
    /* shift-click: the fuel slot into the player's slots, from the end, merging with the coal there */
    CHECKF(lgui_click(&fc, cs, win, 0, 0, 1, action++), "lua container: shift-click out of the fuel slot");
    CHECKF(!strcmp(lgui(w, "store", NULL, NULL), "- - -") && p->main[0].id == coal && p->main[0].count == 20,
          "lua container: transferStackInSlot merged it back onto the hotbar's coal (%s, %d)", g_lgui_reply, p->main[0].count);
    /* and back: the player's coal into the fuel slot first - 16 of it, getSlotStackLimit - and the QUICK_MOVE loop's
     * second transferStackInSlot then tops that stack up to 20: mergeItemStack's first pass stops at the item's
     * maximum only, not the slot's, in vanilla's Container as here (the plain slot's range is never reached) */
    CHECKF(lgui_click(&fc, cs, win, 30, 0, 1, action++), "lua container: shift-click from the hotbar");
    CHECKF(!strcmp(lgui(w, "store", NULL, NULL), "minecraft:coalx20 - -") && stack_empty(&p->main[0]),
          "lua container: the transfer ranges in order: %s", g_lgui_reply);
    /* the stone: not valid for the fuel slot, so into the second range, the plain slot */
    CHECKF(lgui_click(&fc, cs, win, 31, 0, 1, action++), "lua container: shift-click of the stone");
    CHECKF(!strcmp(lgui(w, "store", NULL, NULL), "minecraft:coalx20 minecraft:stonex5 -") && stack_empty(&p->main[1]),
          "lua container: the stone passed the fuel slot's range: %s", g_lgui_reply);
    CHECKF(lgui_agrees(cs, p), "lua container: client and server agree after the shift-clicks");
    /* the output slot: the machine fills it; canTakeStack refuses until a button unlocks it, then onTake */
    lgui(w, "put", "minecraft:diamond", "2");
    fc_pump(&fc, 2);
    CHECKF(fc.slot_of[2].id == diamond && cs->c.slots[2].st->id == diamond, "lua container: the output reached the client (SPacketSetSlot)");
    CHECKF(lgui_click(&fc, cs, win, 2, 0, 0, action++), "lua container: a locked output: both leave it");
    CHECKF(stack_empty(&p->cursor) && !strcmp(lgui(w, "store", NULL, NULL), "minecraft:coalx20 minecraft:stonex5 minecraft:diamondx2"),
          "lua container: canTakeStack kept the diamonds in (%s)", g_lgui_reply);
    /* a button: CPacketEnchantItem -> Container.enchantItem; detectAndSendChanges runs at once */
    fc.props = 0;
    Buf en = {0};
    pw_u8(&en, win);
    pw_u8(&en, 3);
    fc_send(&fc, CP_ENCHANT_ITEM, &en);
    fc_pump(&fc, 1);
    CHECKF(fc.prop_of[0] == 35, "lua container: the button's change went out with it (%d)", fc.prop_of[0]);
    snprintf(want, sizeof want, "%d 35 200", win);
    CHECKF(!strcmp(lgui(w, "client", NULL, NULL), want), "lua container: and reached gui.data: %s", g_lgui_reply);
    Buf en2 = {0};
    pw_u8(&en2, win + 1);   /* another window's: not this container's */
    pw_u8(&en2, 9);
    fc_send(&fc, CP_ENCHANT_ITEM, &en2);
    fc_pump(&fc, 1);
    CHECKF(!strncmp(lgui(w, "state", NULL, NULL), "1 0 0 3 ", 8), "lua container: one press, of button 3: %s", g_lgui_reply);
    CHECKF(lgui_click(&fc, cs, win, 2, 0, 0, action++), "lua container: the unlocked output taken");
    CHECKF(p->cursor.id == diamond && p->cursor.count == 2 && !strcmp(lgui(w, "state", NULL, NULL), "1 0 0 3 2"),
          "lua container: Slot.onTake with the two diamonds (%s)", g_lgui_reply);
    CHECKF(lgui_agrees(cs, p), "lua container: client and server agree after taking the output");
    CHECKF(lgui_click(&fc, cs, win, 33, 0, 0, action++), "lua container: the diamonds into the hotbar");
    /* closing from the client: CPacketCloseWindow, Container.onContainerClosed on the server */
    game_display_screen(&g_game, NULL);
    CHECKF(client_half_screen() == NULL, "lua container: the client's screen closed");
    Buf cw = {0};
    pw_u8(&cw, win);
    fc_send(&fc, CP_CLOSE_WINDOW, &cw);
    fc_pump(&fc, 2);
    CHECKF(sv_window_id(sp) == 0, "lua container: the server closed the window");
    CHECKF(!strcmp(lgui(w, "state", NULL, NULL), "1 1 1 3 2"), "lua container: on_close on both sides: %s", g_lgui_reply);
    /* and from the server: EntityPlayer.closeScreen (sc.gui.close) sends SPacketCloseWindow */
    fc.fml_opens = 0;
    lgui(w, "open", "Boxer", NULL);
    fc_wait(&fc, &fc.fml_opens, 1, 6);
    CHECKF(fc.fml_opens == 1 && fc.fml_window != win && client_half_screen() != NULL, "lua container: opened again, the next window id");
    fc.closes = 0;
    lgui(w, "close", "Boxer", NULL);
    fc_wait(&fc, &fc.closes, 1, 4);
    CHECKF(fc.closes == 1 && fc.closed_window == fc.fml_window && sv_window_id(sp) == 0,
          "lua container: sc.gui.close sent SPacketCloseWindow (%d)", fc.closes);
    if (client_half_screen()) game_display_screen(&g_game, NULL);   /* NetHandlerPlayClient.handleCloseWindow */
    CHECKF(!strncmp(lgui(w, "state", NULL, NULL), "2 2 2 ", 6), "lua container: closed on both sides again: %s", g_lgui_reply);
done:
    fc.client_half = 0;
    g_game.player = saved_player;
    g_net.game = saved_net_game;
    g_net.window_id = 0;
    for (int i = 0; i < 36; i++) stack_free(&client_player.main[i]);
    stack_free(&client_player.cursor);
    server_stop();
    net_conn_close(&fc.conn);
    mods_shutdown();
    dir_delete_tree(dir);
}

int main(void) {
    crash_trace_install();
    net_sock_init();
    blocks_init();
    item_init();
    /* the advancement registry, the crafting recipes and the translations all come out of the default resources;
     * without them the progress checks below would be testing an empty registry */
    if (!assets_init(".")) printf("test_server: no default resources - the progress checks are skipped\n");
    else i18n_load("en_us");
    test_md5();
    test_json();
    test_props();
    test_userlists();
    test_lan_ping();
    test_status_ping();
    test_login_refused();
    test_play(0);              /* over a real loopback socket */
    test_play(1);              /* the same sequence over a NetPipe, with no socket anywhere */
    test_pipe_transport();
    test_host_player();
    test_console();
    test_world_border();
    test_end_exit();
    test_teleporter();
    test_decoder();
    test_legacy_and_conns();
    test_timeouts();
    test_chm_order();
    test_lua_container();
    printf("test_server: %s\n", fails ? "FAILURES" : "all checks passed");
    return fails ? 1 : 0;
}

#include "crash_trace.h"   /* a backtrace when a run crashes (link -ldbghelp) */
