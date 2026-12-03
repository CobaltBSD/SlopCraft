/* server_players.c - PlayerList and the EntityPlayerMP side of a connection: accepting a login, the join sequence,
 * the per-tick sync of the things the client cannot work out for itself (health, experience, abilities), chat, the
 * player list, playerdata/<uuid>.dat and logging out.
 *
 * The order of the join sequence is PlayerList.initializeConnectionToPlayer's, packet for packet:
 *
 *   SPacketJoinGame, SPacketCustomPayload("MC|Brand"), SPacketServerDifficulty, SPacketPlayerAbilities,
 *   SPacketHeldItemChange, SPacketEntityStatus(24 + permission level), the "multiplayer.player.joined" chat line,
 *   SPacketPlayerListItem(ADD) for the new player to everybody and for everybody to the new player, the chunk map
 *   is given the player, SPacketPlayerPosLook, SPacketWorldBorder(INITIALIZE), SPacketTimeUpdate,
 *   SPacketSpawnPosition, the weather packets when it is raining, and finally SPacketWindowItems for window 0
 *   (EntityPlayerMP.addSelfToInternalCraftingInventory -> Container.addListener).
 *
 * The host of a single player or LAN world joins like any other client, over the loopback to the integrated server
 * (dimension.c says the same of its travel), so every ServerPlayer is made with its connection (sv_accept_player
 * below); the "!sp->c" tests that remain are guards, from before the host had one. */
#include "server_internal.h"
#include "maps.h"
#include "commands.h"   /* commands_execute_remote: server_exec_as_owner */
#include "scoreboard.h"
#include "mods.h"
#include "world.h"
#include "util.h"
#include "advancements.h"
#include "stats.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ lookups */
static int ci_equal(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int ca = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        int cb = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (ca != cb) return 0;
    }
    return !*a && !*b;
}

ServerPlayer *sv_player_by_name(const char *name) {
    for (int i = 0; i < g_server.player_count; i++)
        if (ci_equal(g_server.players[i]->name, name)) return g_server.players[i];
    return NULL;
}

ServerPlayer *sv_player_by_uuid(const uint8_t uuid[16]) {
    for (int i = 0; i < g_server.player_count; i++)
        if (!memcmp(g_server.players[i]->uuid, uuid, 16)) return g_server.players[i];
    return NULL;
}

ServerPlayer *sv_player_of(const Entity *e) {
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->p && &g_server.players[i]->p->e == e) return g_server.players[i];
    /* a player whose connection is in SVC_PLAY but which PlayerList.playerLoggedIn has not reached yet: the
     * statistics, advancements and recipe book are read out of the save before that, and they have to land in
     * this player's own ServerProgress rather than in the local client's tables */
    for (int i = 0; i < g_server.conn_count; i++) {
        ServerPlayer *sp = g_server.conns[i]->player;
        if (sp && sp->p && &sp->p->e == e) return sp;
    }
    return NULL;
}

/* ------------------------------------------------------------------ chat (PlayerList.sendMessage) */
void sv_send_chat_json(ServerPlayer *sp, const char *json, int type) {
    if (!sp) return;
    if (!sp->c) {                                    /* no connection to send it over: straight into the local chat */
        Game *g = g_server.g;
        char *text = net_text_format_json(json);
        if (g && type != CHAT_GAME_INFO) game_chat(g, "%s", text);
        else if (g) { snprintf(g->title_overlay, sizeof g->title_overlay, "%s", text); g->title_overlay_time = 60; }
        free(text);
        return;
    }
    Buf b = {0};
    pw_string(&b, json);
    pw_u8(&b, type);
    sv_pkt(sp, SP_CHAT, &b);
}

void sv_send_chat_text(ServerPlayer *sp, const char *formatted, int type) {
    char *json = sv_text_json(formatted);
    sv_send_chat_json(sp, json, type);
    free(json);
}

void sv_broadcast_chat_json(const char *json, int type) {
    char *text = net_text_format_json(json);
    net_strip_formatting(text);   /* MinecraftServer.sendMessage logs getUnformattedText */
    sv_log("%s", text);
    free(text);
    for (int i = 0; i < g_server.player_count; i++) sv_send_chat_json(g_server.players[i], json, type);
}

void sv_broadcast_system_tr(const char *key, const char *color, int n, const char *const *args) {
    char *json = color ? sv_translate_json_color(key, color, n, args) : sv_translate_json(key, n, args);
    sv_broadcast_chat_json(json, CHAT_SYSTEM);
    free(json);
}

/* ------------------------------------------------------------------ permission levels */
int sv_can_send_commands(const char *name, const uint8_t uuid[16]) {
    /* PlayerList.canSendCommands: the owner of an integrated server, but only in a world that allows commands -
     * without that test a split single-player world would have cheats on whatever the world says */
    World *ow = sv_world(0);
    if (g_server.owner[0] && ci_equal(g_server.owner, name) && ow && ow->info.allow_commands)   /* isSinglePlayer */
        return 1;
    if (g_server.commands_allowed_for_all) return 1;
    char id[37];
    net_uuid_to_string(uuid, id);
    return sv_userlist_find(&g_server.ops, id, name) != NULL;   /* ops.json (UserListOps) */
}

int sv_player_perm(ServerPlayer *sp) { return sp ? sp->perm_level : 0; }

/* [blocks] PlayerList.canSendCommands(player.getGameProfile()) for a player entity (ItemBlock.setTileEntityNBT's
 * operator check): a served player by its profile; the player of a world nobody serves is the single-player owner,
 * who can when the world allows commands */
int server_player_can_send_commands(Entity *e) {
    ServerPlayer *sp = g_server.running && e ? sv_player_of(e) : NULL;
    if (sp) return sv_can_send_commands(sp->name, sp->uuid);
    return e && e->world && e->world->info.allow_commands;
}

/* PlayerList.getPermissionLevel: the level recorded in ops.json, else 4 for the owner of an integrated server,
 * else none. op-permission-level is what /op writes into the file, not a cap applied here. */
void sv_update_permission_level(ServerPlayer *sp) {
    char id[37];
    net_uuid_to_string(sp->uuid, id);
    ServerUser *op = sv_userlist_find(&g_server.ops, id, sp->name);
    World *w = sv_world(0);
    int n = op ? op->level : 0;
    /* MinecraftServer.getPermissionLevel: ops.json first, then the owner of an integrated server whose world
     * allows commands, then PlayerList.commandsAllowedForAll (which is what "Open to LAN" with Allow Cheats sets) */
    if (!op && g_server.owner[0] && ci_equal(g_server.owner, sp->name) && w && w->info.allow_commands)
        n = g_server.op_level;
    if (g_server.commands_allowed_for_all) n = 4;
    sp->perm_level = n;
    /* PlayerList.sendPlayerPermissionLevel: entity status 24 (no permissions) .. 28 (level 4) */
    sv_send_entity_status_self(sp, n <= 0 ? 24 : n >= 4 ? 28 : 24 + n);
}

/* ------------------------------------------------------------------ ServerProgress (server.h)
 * The statistics table, the advancement progress and the recipe book of a player the server serves live here
 * rather than in the single-player globals of stats.c / advancements.c, so that a LAN guest keeps its own and the
 * server thread never touches the client's.  Each module fills in its own pointer the first time it needs one;
 * this file only creates the holder and frees the three of them on logout. */
ServerProgress *server_player_progress(const Entity *e) {
    if (!g_server.running || !e || e->kind != ENT_PLAYER) return NULL;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c) return NULL;
    if (!sp->progress) sp->progress = xcalloc(1, sizeof(ServerProgress));
    return sp->progress;
}

/* InventoryEnderChest of a served player (server_window.c keeps one box per player; gui_containers.c's global is
 * only ever the local client's, or a served player's while bind has it swapped in). NULL when this entity is not a
 * player the server serves, and then the global is the right one. */
ItemStack *server_player_ender_items(const Entity *e) {
    if (!g_server.running || !e || e->kind != ENT_PLAYER) return NULL;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c) return NULL;
    return sv_window_ender_items(sp);
}

static void progress_free(ServerPlayer *sp) {
    ServerProgress *pr = sp ? sp->progress : NULL;
    if (!pr) return;
    sp->progress = NULL;
    stats_player_free(pr->stats);
    adv_player_free(pr->adv);
    adv_recipe_book_player_free(pr->book);
    free(pr);
}

/* ------------------------------------------------------------------ playerdata */
/* MinecraftServer.getServerOwner: the host of an integrated server, who is kept in level.dat rather than in
 * playerdata (PlayerList.readPlayerDataFromFile, PlayerList.java:259). A dedicated server has no owner. */
static int sv_is_host(const ServerPlayer *sp) {
    return sp && !g_server.dedicated && g_server.owner[0] && ci_equal(g_server.owner, sp->name);
}

/* PlayerList.readPlayerDataFromFile, and the setWorld that follows it: EntityPlayer.readFromNBT takes the
 * "Dimension" tag, and initializeConnectionToPlayer then puts the player in server.getWorld(player.dimension).
 * Returns the world the player ended up in, which is `w` unless it was saved somewhere else. */
static World *player_data_load(ServerPlayer *sp, World *w) {
    /* PlayerList.readPlayerDataFromFile (PlayerList.java:256-267): the host reads level.dat's Data/Player when the
     * world has one, and only falls back to playerdata when it has not. Every world a vanilla client wrote keeps
     * its single player exactly there, so without this branch opening one starts the player empty at the world
     * spawn - no inventory, experience, spawn point, health or ender chest - while the real data sits unread in
     * level.dat. */
    Nbt *tag = NULL;
    if (sv_is_host(sp)) {
        World *ow = server_overworld();
        Nbt *nbt_clone(const Nbt *t);                   /* item.c */
        if (ow && ow->info.player) tag = nbt_clone(ow->info.player);
    }
    if (!tag) tag = world_read_player_data(w, sp->uuid_str);
    if (!tag) {
        player_spawn_at_world_spawn(sp->p);
        sv_progress_read_nbt(sp, NULL);
        return w;
    }
    /* player_load fills the single-player InventoryEnderChest global; bind / unbind make that this player's own
     * copy for the duration (server_window.c), so "EnderItems" is per player and the host's is left alone */
    world_regids_player_translate(w, tag, 0);   /* its potions' and enchantments' numbers as the game's */
    sv_window_ender_bind(sp);
    player_load(sp->p, tag);
    sv_window_ender_unbind(sp);
    sv_progress_read_nbt(sp, tag);        /* RecipeBookServer.read, out of this player's own NBT */
    int dim = (int)nbt_int(tag, "Dimension", 0);
    nbt_free(tag);
    if (dim != w->dimension) {
        World *dw = sv_world_open(dim);
        if (dw && dw != w) {
            world_remove_entity_ptr(w, &sp->p->e);
            sp->p->e.world = dw;
            world_add_entity_id(dw, &sp->p->e, sp->p->e.id);
            w = dw;
        } else {
            sv_log("%s was saved in dimension %d, which this server does not host; putting it in dimension %d",
                   sp->name, dim, w->dimension);
        }
    }
    sp->p->e.dimension = w->dimension;
    return w;
}

void sv_save_player(ServerPlayer *sp) {
    if (!sp || !sp->p || !sp->c) return;
    World *w = sp->p->e.world;
    if (!w || g_server.saving_disabled) return;
    sv_window_ender_bind(sp);
    Nbt *tag = player_save(sp->p, NULL);
    sv_window_ender_unbind(sp);
    if (!tag) return;
    nbt_set_int(tag, TAG_INT, "Dimension", sp->p->e.dimension);
    sv_progress_write_nbt(sp, tag);       /* RecipeBookServer.write */
    world_regids_player_translate(w, tag, 1);   /* in the world's own numbers */
    world_write_player_data(w, tag, sp->uuid_str);
    /* IntegratedPlayerList.writePlayerData (IntegratedPlayerList.java:23-28) writes playerdata for everybody and
     * keeps the host's compound as well, for the Data/Player that WorldServer.saveLevel puts in level.dat. The
     * overworld's level.dat is the one that carries it, wherever the host happens to be standing. */
    if (sv_is_host(sp)) world_set_host_player(server_overworld(), tag);
    nbt_free(tag);
    /* StatisticsManagerServer.saveStatFile and PlayerAdvancements.save, which are their own files */
    sv_progress_save(sp);
}

void sv_save_all_players(void) {
    for (int i = 0; i < g_server.player_count; i++) sv_save_player(g_server.players[i]);
}

/* WorldServer.saveLevel: MapStorage.saveAllData, which is where the filled maps and ScoreboardSaveData both live.
 * It has to run while the worlds are still installed, because maps.c and scoreboard.c reach the save through the
 * server's overworld - after server_stop() there is nothing left to write from. */
void sv_save_level_data(void) {
    sb_save();
    for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) maps_save_all(g_server.worlds[i]);
}

/* ------------------------------------------------------------------ the inventory window (window 0) */
static void send_window_items(ServerPlayer *sp) {
    Player *p = sp->p;
    Buf b = {0};
    pw_u8(&b, 0);
    pw_i16(&b, 46);
    for (int i = 0; i < 46; i++) {
        const ItemStack *st = NULL;
        if (i >= 5 && i <= 8) st = &p->armor[8 - i];
        else if (i >= 9 && i <= 35) st = &p->main[i];
        else if (i >= 36 && i <= 44) st = &p->main[i - 36];
        else if (i == 45) st = &p->offhand;
        pw_slot(&b, st);                              /* 0..4 (result + crafting grid) are always empty on join */
    }
    sv_pkt(sp, SP_WINDOW_ITEMS, &b);
}

/* ------------------------------------------------------------------ the join sequence */
static void player_list_add(ServerPlayer *sp) {
    if (g_server.player_count >= SERVER_MAX_PLAYERS) return;
    g_server.players[g_server.player_count++] = sp;
}


static void initialize_connection(ServerConn *c, ServerPlayer *sp) {
    World *w = sv_world_open(0);
    if (!w) { sv_disconnect_tr(c, "multiplayer.disconnect.generic"); return; }
    sp->p = player_create(w);
    sp->p->is_mp = 1;
    sp->respawn_invulnerability_ticks = 60;
    sp->p->e.dimension = w->dimension;
    player_set_game_type(sp->p, g_server.game_type_override >= 0 ? g_server.game_type_override : w->info.game_type);
    /* before anything reads the save: sv_player_of has to find this player, so that its statistics, advancements
     * and recipe book go into its own ServerProgress and not into the local client's tables */
    c->player = sp;
    c->state = SVC_PLAY;
    /* EntityPlayer's constructor: the entity's UUID is its profile's, until readFromNBT gives it the saved one */
    sp->p->e.uuid_most = sp->p->e.uuid_least = 0;
    for (int i = 0; i < 8; i++) {
        sp->p->e.uuid_most = (int64_t)((uint64_t)sp->p->e.uuid_most << 8 | sp->uuid[i]);
        sp->p->e.uuid_least = (int64_t)((uint64_t)sp->p->e.uuid_least << 8 | sp->uuid[8 + i]);
    }
    w = player_data_load(sp, w);     /* the player may have logged out in the Nether or the End */
    sv_progress_load(sp);            /* stats/<uuid>.json and advancements/<uuid>.json */
    if (g_server.force_gamemode && g_server.game_type_override >= 0)
        player_set_game_type(sp->p, g_server.game_type_override);
    sv_log("%s[%s] logged in with entity id %d at (%.1f, %.1f, %.1f)", sp->name, c->addr, sp->p->e.id,
           sp->p->e.posX, sp->p->e.posY, sp->p->e.posZ);

    sv_send_join_game(sp);
    sv_send_brand(sp);
    sv_send_difficulty(sp);
    sv_send_abilities(sp);
    sv_send_held_item(sp);
    sv_update_permission_level(sp);
    sv_refresh_status();

    /* "<name> joined the game" - TextComponentTranslation("multiplayer.player.joined", getDisplayName()), yellow,
     * as a system message */
    char name[1024];
    sv_player_display_json(&sp->p->e, sp->name, name, sizeof name);
    const char *arg = name;
    sv_broadcast_system_tr("multiplayer.player.joined", "yellow", 1, &arg);

    /* PlayerList.playerLoggedIn */
    player_list_add(sp);
    for (int i = 0; i < g_server.player_count; i++) sv_send_player_list_add(g_server.players[i], sp);
    for (int i = 0; i < g_server.player_count; i++) sv_send_player_list_add(sp, g_server.players[i]);
    sv_chunkmap_add_player(sp);
    sv_track_player_added(sp);
    /* the mods' player-join event, once the player really is in the world and on the player list */
    mods_event_player_join(sp->name);
    world_get_chunk(w, (int)sp->p->e.posX >> 4, (int)sp->p->e.posZ >> 4);

    sv_set_player_location(sp, sp->p->e.posX, sp->p->e.posY, sp->p->e.posZ, sp->p->e.rotationYaw, sp->p->e.rotationPitch, 0);

    /* PlayerList.updateTimeAndWeatherForPlayer */
    sv_send_world_border_init(sp);
    sv_send_time(sp, w);
    sv_send_spawn_position(sp, w);
    /* worldServer.isRaining() (the strength, not WorldInfo's flag), getRainStrength(1.0f), getThunderStrength(1.0f):
     * the thunder strength is scaled by the rain's. A Nether or End keeps what it was given at load (sv_world_open). */
    if ((double)w->rain_strength > 0.2) {
        sv_send_game_state(sp, 1, 0.0f);
        sv_send_game_state(sp, 7, w->rain_strength);
        sv_send_game_state(sp, 8, w->thunder_strength * w->rain_strength);
    }
    if (g_server.resource_pack_url[0]) sv_send_resource_pack(sp, g_server.resource_pack_url, g_server.resource_pack_hash);
    /* PlayerList.initializeConnectionToPlayer's tail: the recipe book, the advancements and the scoreboard */
    sv_progress_join(sp);
    sv_send_effects(sp);
    send_window_items(sp);                 /* addSelfToInternalCraftingInventory */
    sv_window_init(sp);

    /* EntityPlayerMP's change detection starts fresh, so the first tick sends health and experience */
    sp->last_health = -1.0e8f;
    sp->last_food = -1;
    sp->last_experience = -1;
    sp->last_xp_total = -1;
    sp->last_game_type_known = 0;
    sp->keepalive_time = (int64_t)(net_time() * 1000.0);
    sp->last_active = sp->keepalive_time;
}

void sv_initialize_connection(ServerConn *c, ServerPlayer *sp) { initialize_connection(c, sp); }   /* [fgmisc] */

/* NetHandlerLoginServer.tryAcceptPlayer */
void sv_accept_player(ServerConn *c) {
    /* tryAcceptPlayer: getOfflineProfile makes a new GameProfile, with the id (the log lines print that one) */
    if (!c->profile_complete) { c->profile_complete = 1; c->profile_hash = sv_identity_hash(); }
    char uuid_check[37];
    net_uuid_to_string(c->uuid, uuid_check);
    /* PlayerList.allowUserToConnect: banned-players.json, the whitelist, banned-ips.json and max-players
     * (server_commands.c, next to the lists it reads) */
    char *refusal = sv_allow_user_to_connect(c->name, uuid_check, c->ip);
    if (refusal) {
        sv_disconnect(c, refusal);   /* NetHandlerLoginServer.disconnect logs "Disconnecting ..." */
        free(refusal);
        return;
    }
    sv_usercache_add(c->name, uuid_check);      /* PlayerProfileCache.addEntry */
    c->login_state = SVL_ACCEPTED;
    /* SPacketEnableCompression, then the threshold takes effect for everything after it. NetworkManager.isLocalChannel:
     * a loopback connection is never compressed, so single player pays nothing for a compressor it does not need. */
    if (g_server.compression_threshold >= 0 && !net_conn_is_pipe(&c->conn)) {
        Buf b = {0};
        pw_varint(&b, g_server.compression_threshold);
        sv_send(c, LOGIN_S_COMPRESSION, &b);
        buf_free(&b);
        net_conn_set_compression(&c->conn, g_server.compression_threshold);   /* before LoginSuccess goes out */
    }
    char uuid_str[37];
    net_uuid_to_string(c->uuid, uuid_str);
    Buf b = {0};
    pw_string(&b, uuid_str);
    pw_string(&b, c->name);
    sv_send(c, LOGIN_S_SUCCESS, &b);
    buf_free(&b);

    ServerPlayer *old = sv_player_by_uuid(c->uuid);
    ServerPlayer *sp = xcalloc(1, sizeof *sp);
    snprintf(sp->name, sizeof sp->name, "%s", c->name);
    memcpy(sp->uuid, c->uuid, 16);
    snprintf(sp->uuid_str, sizeof sp->uuid_str, "%s", uuid_str);
    sp->c = c;
    sp->dig_last_progress = -1;          /* PlayerInteractionManager.durabilityRemainingOnBlock */
    sp->settings.view_distance = 10;
    snprintf(sp->settings.language, sizeof sp->settings.language, "en_us");
    sp->settings.skin_parts = 0x7F;
    sp->settings.main_hand = 1;
    if (old && !old->c) {
        /* the host of the LAN world already has this profile, and it cannot be kicked: it is the local player */
        free(sp);
        sv_disconnect_tr(c, "multiplayer.disconnect.duplicate_login");
        return;
    }
    if (old) {
        /* LoginState.DELAY_ACCEPT: the old connection has to go first */
        c->login_state = SVL_DELAY_ACCEPT;
        c->delayed = sp;
        sv_disconnect_tr(old->c, "multiplayer.disconnect.duplicate_login");
        return;
    }
    /* FMLNetworkHandler.fmlServerHandshake: an FML client's join waits for FML's handshake [fgmisc] */
    if (fml_server_begin(c, sp)) return;
    initialize_connection(c, sp);
}

/* NetHandlerLoginServer.update */
void sv_login_tick(ServerConn *c) {
    if (c->login_state == SVL_READY_TO_ACCEPT) {
        sv_accept_player(c);
    } else if (c->login_state == SVL_DELAY_ACCEPT && !sv_player_by_uuid(c->uuid)) {
        c->login_state = SVL_READY_TO_ACCEPT;
        ServerPlayer *sp = c->delayed;
        c->delayed = NULL;
        if (sp && !fml_server_begin(c, sp)) initialize_connection(c, sp);
    }
    if (c->login_timer++ == 600) sv_disconnect_tr(c, "multiplayer.disconnect.slow_login");
}

/* ------------------------------------------------------------------ logging out */
void sv_player_disconnected(ServerPlayer *sp, const char *reason) {
    if (!sp || sp->disconnected) return;
    sp->disconnected = 1;
    sv_log("%s lost connection: %s", sp->name, reason ? reason : "Disconnected");
    sv_refresh_status();
    char name[1024];
    if (sp->p) sv_player_display_json(&sp->p->e, sp->name, name, sizeof name);
    else snprintf(name, sizeof name, "%s", sp->name);
    const char *arg = name;   /* NetHandlerPlayServer.onDisconnect: the player's getDisplayName, yellow */
    mods_event_player_leave(sp->name, sp->p ? &sp->p->e : NULL);   /* PlayerLoggedOutEvent */
    sv_broadcast_system_tr("multiplayer.player.left", "yellow", 1, &arg);
    World *w = sp->p ? sp->p->e.world : NULL;
    sv_save_player(sp);
    sv_window_free(sp);
    sv_track_player_removed(sp, w);        /* also frees the entityRemoveQueue, world or no world */
    if (w) sv_chunkmap_remove_player(sp, w);
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i] == sp) {
            memmove(g_server.players + i, g_server.players + i + 1,
                    sizeof *g_server.players * (size_t)(g_server.player_count - i - 1));
            g_server.player_count--;
            break;
        }
    for (int i = 0; i < g_server.player_count; i++) sv_send_player_list_remove(g_server.players[i], sp);
    if (sp->p) {
        maps_forget_player(sp->p);           /* the MapData.MapInfos this player owned */
        if (w) world_remove_entity_ptr(w, &sp->p->e);
        player_free(sp->p);
        sp->p = NULL;
    }
    if (sp->c) sp->c->player = NULL;
    progress_free(sp);
    free(sp);
}

/* ------------------------------------------------------------------ the per-tick player update */
void sv_mark_active(ServerPlayer *sp) { sp->last_active = (int64_t)(net_time() * 1000.0); }

void sv_player_update_moving(ServerPlayer *sp) { sv_chunkmap_update_moving(sp); }

void sv_player_set_game_type(ServerPlayer *sp, int gt) {
    player_set_game_type(sp->p, gt);
    if (entity_living(&sp->p->e)) entity_living(&sp->p->e)->potions_dirty = 1;   /* setGameType: markPotionsDirty */
    for (int i = 0; i < g_server.player_count; i++) sv_send_player_list_gamemode(g_server.players[i], sp);
    sv_send_game_state(sp, 3, (float)gt);
    sv_send_abilities(sp);
}

void sv_player_list_update_game_types(void) {
    if (g_server.game_type_override < 0) return;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.force_gamemode) sv_player_set_game_type(g_server.players[i], g_server.game_type_override);
}

/* EntityPlayerMP.onUpdateEntity's change detection (the part that is packets, not scoreboard criteria) */
void sv_player_sync(ServerPlayer *sp) {
    Player *p = sp->p;
    if (!p) return;
    int hungry_now = p->food.saturation == 0.0f;
    if (p->e.health != sp->last_health || p->food.food_level != sp->last_food || hungry_now != sp->last_saturation_zero)
        sv_send_health(sp);
    /* experienceTotal != lastExperience; addExperienceLevel and onEnchant (the /xp levels, the enchanting table, the
     * anvil), which leave the total alone, set lastExperience to -1 - the level they change stands for that here */
    if (p->xp_total != sp->last_experience || p->xp_level != sp->last_xp_level) sv_send_experience(sp);
    /* the capabilities and the selected slot can be changed by the game logic (a game mode change, /clear) */
    int caps = (p->disable_damage ? 1 : 0) | (p->is_flying ? 2 : 0) | (p->allow_flying ? 4 : 0) | (p->is_creative ? 8 : 0);
    if (caps != sp->last_caps) sv_send_abilities(sp);
    if (!sp->last_game_type_known || p->game_type != sp->last_game_type) {
        /* a mode changed by a path other than sv_player_set_game_type: still EntityPlayerMP.setGameType's
         * markPotionsDirty, so the spectator metadata and the trackers' visibility follow */
        if (sp->last_game_type_known && entity_living(&p->e)) entity_living(&p->e)->potions_dirty = 1;
        sp->last_game_type_known = 1;
        sp->last_game_type = p->game_type;
        /* EntityPlayerMP.setGameType: any mode but spectator lets go of the camera */
        if (p->game_type != 3 && sp->spectating) sv_set_spectating(sp, NULL);
    }
}

/* Entity.onEntityUpdate's portal section for an EntityPlayerMP, plus decrementTimeUntilPortal.
 *
 * The flag itself is set by BlockPortal.onEntityCollidedWithBlock, which server_play.c reaches by running
 * doBlockCollisions after it applies a movement packet - exactly where vanilla's player.move(MoverType.PLAYER)
 * does. The travel is not done from here: it is queued, because this runs inside the player loop and moving a
 * player between two worlds rearranges both worlds' entity lists. */
static void sv_player_portal_tick(ServerPlayer *sp) {
    Player *p = sp->p;
    PortalState *ps = &p->portal;
    if (ps->in_portal) {
        if (g_server.dedicated && !g_server.allow_nether) { ps->in_portal = 0; return; }   /* getAllowNether */
        int max_time = p->disable_damage ? 1 : 80;     /* EntityPlayer.getMaxInPortalTime */
        if (!p->e.riding && ps->portal_counter++ >= max_time) {
            ps->portal_counter = max_time;
            ps->time_until_portal = entity_portal_cooldown(&p->e);
            sp->has_pending_dimension = 1;
            sp->pending_dimension = p->e.world->dimension == -1 ? 0 : -1;
        }
        ps->in_portal = 0;
    } else {
        if (ps->portal_counter > 0) ps->portal_counter -= 4;
        if (ps->portal_counter < 0) ps->portal_counter = 0;
    }
    /* EntityPlayerMP.decrementTimeUntilPortal: held while the dimension change is still being confirmed */
    if (ps->time_until_portal > 0 && !sp->invulnerable_dimension_change) ps->time_until_portal--;
}

/* the name of a player the server serves, or NULL for any other entity (maps.c keys its decorations by it) */
const char *server_player_name(const Entity *e) {
    ServerPlayer *sp = g_server.running ? sv_player_of(e) : NULL;
    return sp && sp->c ? sp->name : NULL;
}

/* the same with an ITextComponent (JSON), e.g. a tamed pet's CombatTracker message to its owner */
int server_send_player_json(Entity *player, const char *json) {
    if (!g_server.running || !player || !json || !json[0]) return 0;
    ServerPlayer *sp = sv_player_of(player);
    if (!sp || !sp->c) return 0;
    sv_send_chat_json(sp, json, CHAT_SYSTEM);
    return 1;
}

/* EntityPlayerMP.onDeath, the part that is packets: SPacketCombatEvent(ENTITY_DIED) gives the player's own death
 * screen its message (an empty one when showDeathMessages is off), and the message goes to the player list the way
 * the dying player's team says - everybody (no team, ALWAYS), the other members of its team (HIDE_FOR_OTHER_TEAMS),
 * the players of every other team (HIDE_FOR_OWN_TEAM) or nobody (NEVER). Called by entity_living.c after the
 * CombatTracker message has been taken. */
void server_player_died(Entity *e) {
    if (!g_server.running || !e) return;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->p) return;
    int show = gamerule_bool(e->world, "showDeathMessages", 1);
    char *json = show ? entity_death_message_json(e) : sv_text_json("");   /* CombatTracker.getDeathMessage */
    Entity *killer = combat_death_attacker(e);        /* CombatTracker.getBestAttacker */
    Buf b = {0};
    pw_varint(&b, 2);                                 /* SPacketCombatEvent.Event.ENTITY_DIED */
    pw_varint(&b, e->id);
    pw_i32(&b, killer ? killer->id : -1);
    pw_string(&b, json);
    sv_pkt(sp, SP_COMBAT_EVENT, &b);
    if (show) {
        SbTeam *team = sb_entity_team(e);
        int vis = team ? team->death_messages : SB_ALWAYS;
        if (vis == SB_ALWAYS) {
            sv_broadcast_chat_json(json, CHAT_SYSTEM);
        } else if (vis == SB_HIDE_OTHER || vis == SB_HIDE_OWN) {
            for (int i = 0; i < g_server.player_count; i++) {
                ServerPlayer *q = g_server.players[i];
                if (q == sp || !q->p) continue;
                int same = sb_entity_team(&q->p->e) == team;
                if (vis == SB_HIDE_OTHER ? same : !same) sv_send_chat_json(q, json, CHAT_SYSTEM);
            }
        }
    }
    free(json);
}

/* EntityPlayerMP.onItemUseFinish: the food, the potion or the milk is used up on the server first, and the
 * player's own client, which is holding the same item up, finishes when it hears SPacketEntityStatus(9) */
void server_player_item_use_finished(Entity *e) {
    if (!g_server.running || !e) return;
    ServerPlayer *sp = sv_player_of(e);
    if (sp && sp->c) sv_send_entity_status_self(sp, 9);
}

/* EntityPlayerMP.trySleep after EntityPlayer.trySleep said OK: SPacketUseBed to every player tracking the sleeper,
 * its own position sent back to it (setPlayerLocation), then the same SPacketUseBed to its own client, which
 * puts its EntityPlayerSP in the bed (and GuiSleepMP up) */
void server_player_slept(Entity *e, int x, int y, int z) {
    if (!g_server.running || !e) return;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c) return;
    Buf b = {0};
    pw_varint(&b, e->id);
    pw_position(&b, x, y, z);
    sv_track_send_to_tracking(e, SP_USE_BED, &b, 0);
    sv_set_player_location(sp, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch, 0);
    sv_pkt(sp, SP_USE_BED, &b);
}

/* EntityPlayerMP.connection.sendPacket(new SPacketChangeGameState(reason, value)) for a player the server serves
 * (EntityArrow.onHit's "your arrow hit a player" ping, 6) */
void server_player_game_state(Entity *e, int reason, float value) {
    if (!g_server.running || !e) return;
    ServerPlayer *sp = sv_player_of(e);
    if (sp && sp->c) sv_send_game_state(sp, reason, value);
}

/* EntityPlayerMP.setPositionAndUpdate: something outside the network layer moved this player (a command, a
 * teleport), so its client has to be told, or the next CPacketPlayer puts it back where it thought it was. */
void server_sync_player_position(Entity *e) {
    if (!g_server.running || !e) return;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c || !sp->p) return;
    sv_set_player_location(sp, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch, 0);
}

/* glue.c: the End portal block and anything else that calls Entity.changeDimension directly. Queued rather than
 * done here, for the same reason as above - the caller is in the middle of an entity update. */
int server_queue_dimension_change(Entity *e, int dim) {
    if (!g_server.running) return 0;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c) return 0;                 /* not a served player: a WorldClient's, which the server moves */
    sp->has_pending_dimension = 1;
    sp->pending_dimension = dim;
    return 1;
}

/* EntityPlayerMP.isInvulnerableDimensionChange, for its attackEntityFrom (entity_living.c) */
int server_player_changing_dimension(const Entity *e) {
    if (!g_server.running || !e || e->kind != ENT_PLAYER) return 0;
    ServerPlayer *sp = sv_player_of(e);
    return sp && sp->c && sp->invulnerable_dimension_change;
}

/* EntityPlayerMP.attackEntityFrom's second test: for the first 60 ticks of a new EntityPlayerMP (the login, and
 * recreatePlayerEntity's respawn and End exit) nothing but the void hurts it - and on a dedicated server with pvp
 * on, a fall neither */
int server_player_respawn_invulnerable(const Entity *e, int dmg_type) {
    if (!g_server.running || !e || e->kind != ENT_PLAYER) return 0;
    ServerPlayer *sp = sv_player_of(e);
    if (!sp || !sp->c || sp->respawn_invulnerability_ticks <= 0 || dmg_type == DMG_OUT_OF_WORLD) return 0;
    return !(g_server.dedicated && g_server.pvp && dmg_type == DMG_FALL);
}

/* Entity.changeDimension for an entity that is not a player (Entity.onEntityUpdate's portal travel, BlockEndPortal):
 * the entity leaves its WorldServer and a copy of it (EntityList.newEntity + copyDataFromOld: its NBT, without
 * "Dimension") is spawned in the other one with forceSpawn, at the scaled coordinates moved into an existing portal
 * when one is found (Teleporter.placeInExistingPortal; nothing is built), at WorldProviderEnd.getSpawnCoordinate in
 * the End, and on top of the overworld spawn when it leaves the End. The old entity is set dead; passengers and the
 * vehicle stay behind (World.removeEntity). 1 when the server took it. */
/* PlayerList.transferEntityToWorld: the scaled position kept 16 blocks inside the destination's border */
static double border_clamp_x(World *to, double v) {
    WorldBorder *b = world_border(to);
    return clampd(v, wb_min_x(b) + 16.0, wb_max_x(b) - 16.0);
}
static double border_clamp_z(World *to, double v) {
    WorldBorder *b = world_border(to);
    return clampd(v, wb_min_z(b) + 16.0, wb_max_z(b) - 16.0);
}

int sv_entity_change_dimension(Entity *e, int dim) { return sv_entity_change_dimension_to(e, dim, NULL); }

/* the same, with the copy in the other world in *out (NULL when there is none: the journey was cancelled, the
 * world would not open, or the copy could not be made) - the Forge bridge's Entity.changeDimension hands it back */
int sv_entity_change_dimension_to(Entity *e, int dim, Entity **out) {
    if (out) *out = NULL;
    if (!g_server.running || !e || e->kind == ENT_PLAYER || e->isDead) return 0;
    World *from = e->world;
    if (!from || from->is_remote || sv_world(from->dimension) != from) return 0;
    /* Entity.changeDimension's first check: ForgeHooks.onTravelToDimension (EntityTravelToDimensionEvent); a
     * cancelled one stays where it is (taken: nothing else moves it) */
    if (!mods_event_travel_dimension(e, dim)) return 1;
    int i = from->dimension;
    int to_dim = (i == 1 && dim == 1) ? 0 : dim;
    World *to = sv_world_open(to_dim);
    if (!to) return 1;
    if (e->riding) entity_dismount(e);
    entity_remove_passengers(e);
    int bx, by, bz;
    if (dim == 1) {
        bx = 100; by = 50; bz = 0;                    /* WorldProviderEnd.getSpawnCoordinate */
    } else {
        double x = e->posX, z = e->posZ;
        if (dim == -1) {
            x = border_clamp_x(to, x / 8.0);
            z = border_clamp_z(to, z / 8.0);
        } else if (dim == 0) {
            x = border_clamp_x(to, x * 8.0);
            z = border_clamp_z(to, z * 8.0);
        }
        int ix = (int)x, iz = (int)z;
        ix = ix < -29999872 ? -29999872 : ix > 29999872 ? 29999872 : ix;
        iz = iz < -29999872 ? -29999872 : iz > 29999872 ? 29999872 : iz;
        float yaw = e->rotationYaw;
        entity_set_location_and_angles(e, (double)ix, e->posY, (double)iz, 90.0f, 0.0f);
        /* loads or generates every chunk its search covers, as vanilla's world.getBlockState does */
        dimension_place_in_existing_portal(to, e, yaw);
        bx = floor_i(e->posX); by = floor_i(e->posY); bz = floor_i(e->posZ);
    }
    /* EntityList.newEntity + copyDataFromOld */
    Nbt *tag = entity_to_nbt(e, NULL);
    Entity *ne = NULL;
    if (tag) {
        nbt_remove(tag, "Dimension");
        nbt_remove(tag, "Passengers");
        ne = entity_create_from_nbt(to, tag, 0);
        nbt_free(tag);
    }
    if (ne) {
        ne->dimension = to->dimension;
        ne->portal_cooldown = e->portal_cooldown;
        /* copyDataFromOld: lastPortalPos, lastPortalVec and teleportDirection, which no NBT carries */
        ne->last_portal_x = e->last_portal_x; ne->last_portal_y = e->last_portal_y; ne->last_portal_z = e->last_portal_z;
        ne->have_last_portal = e->have_last_portal;
        ne->portal_vec_x = e->portal_vec_x; ne->portal_vec_y = e->portal_vec_y;
        ne->teleport_direction = e->teleport_direction;
        if (i == 1 && dim == 1) {
            bx = to->info.spawn_x; bz = to->info.spawn_z;
            world_request_chunks(to, bx >> 4, bz >> 4, 0, 16);
            by = world_get_top_solid_or_liquid(to, bx, bz);
        }
        /* moveToBlockPosAndAngles: the middle of the block, its own rotation */
        entity_set_location_and_angles(ne, bx + 0.5, (double)by, bz + 0.5, ne->rotationYaw, ne->rotationPitch);
        /* spawnEntity with forceSpawn: whether or not the chunk was loaded, getChunkFromChunkCoords loads it */
        world_get_chunk(to, bx >> 4, bz >> 4);
        world_add_entity(to, ne);
        if (out) *out = ne;
    }
    e->isDead = 1;
    /* resetUpdateEntityTick on both worlds */
    from->update_entity_tick = 0;
    to->update_entity_tick = 0;
    return 1;
}

/* --exec and the --script "cmd" op (developer tools that run with operator permission even in a world without
 * cheats): the line is queued for the integrated server, which runs it as its owner at permission level 4 - on its
 * own thread, between two ticks - and puts the owner's own level back at once. The client's flag on its WorldClient
 * copy decides nothing in a split world, and raising the server's allow_commands instead would race the server
 * thread and could end up saved in level.dat. A line waits until the owner has joined. */
static NetMutex *g_owner_cmd_lock;
static char **g_owner_cmds;
static int g_owner_cmd_count, g_owner_cmd_cap;

void server_exec_as_owner(const char *line) {
    if (!line || !*line) return;
    if (!g_owner_cmd_lock) g_owner_cmd_lock = net_mutex_new();
    char *copy = xmalloc(strlen(line) + 2);
    copy[0] = '/';
    strcpy(copy + (line[0] == '/' ? 0 : 1), line);
    net_mutex_lock(g_owner_cmd_lock);
    if (g_owner_cmd_count == g_owner_cmd_cap) {
        g_owner_cmd_cap = g_owner_cmd_cap ? g_owner_cmd_cap * 2 : 8;
        g_owner_cmds = xrealloc(g_owner_cmds, sizeof *g_owner_cmds * (size_t)g_owner_cmd_cap);
    }
    g_owner_cmds[g_owner_cmd_count++] = copy;
    net_mutex_unlock(g_owner_cmd_lock);
    if (!server_has_thread()) sv_run_owner_commands();
}

void sv_run_owner_commands(void) {
    if (!g_owner_cmd_lock || !g_server.owner[0]) return;
    ServerPlayer *sp = sv_player_by_name(g_server.owner);
    if (!sp || !sp->p) return;                   /* not joined yet: the lines wait */
    net_mutex_lock(g_owner_cmd_lock);
    char **lines = g_owner_cmds;
    int n = g_owner_cmd_count;
    g_owner_cmds = NULL;
    g_owner_cmd_count = g_owner_cmd_cap = 0;
    net_mutex_unlock(g_owner_cmd_lock);
    for (int i = 0; i < n; i++) {
        int level = sp->perm_level;
        sp->perm_level = 4;
        sv_log("%s issued server command: %s", sp->name, lines[i]);
        commands_execute_remote(g_server.g, sp, lines[i]);
        /* the command may have moved or removed the owner (a dimension change keeps the ServerPlayer) */
        if (sv_player_by_name(g_server.owner) == sp) sp->perm_level = level;
        free(lines[i]);
    }
    free(lines);
}

/* the --script "cheats" op and shareToLAN's Allow Cheats: WorldInfo.setAllowCommands on the server's overworld,
 * and everybody's permission level re-sent. With a server thread the client only asks (one word, like the pause
 * and shareToLAN requests) and the thread does the sending. */
void server_set_allow_commands(int on) {
    if (!g_server.running || !g_server.worlds[0]) return;
    g_server.worlds[0]->info.allow_commands = on ? 1 : 0;
    if (server_has_thread()) { g_server.perm_refresh = 1; return; }
    for (int i = 0; i < g_server.player_count; i++) sv_update_permission_level(g_server.players[i]);
}

/* run after every world has been ticked (server_tick_post), so that nothing is iterating either entity list */
void sv_apply_pending_dimension_changes(void) {
    for (int i = g_server.player_count - 1; i >= 0; i--) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->has_pending_dimension) continue;
        sp->has_pending_dimension = 0;
        sv_change_dimension(sp, sp->pending_dimension);
    }
}

/* EntityPlayer.onUpdate's sleeping part for an EntityPlayerMP: the sleep timer the night skip waits for (a hundred
 * ticks, WorldServer.areAllPlayersAsleep), and out of bed when the bed is gone or it is day. The client's own
 * player counts its own timer (player.c) for the fade. */
static void sv_player_sleep_tick(ServerPlayer *sp) {
    Player *p = sp->p;
    if (p->sleeping) {
        if (++p->sleep_timer > 100) p->sleep_timer = 100;
        World *w = p->e.world;
        const Block *bed = block_by_name("bed");
        /* Forge: isInBed is SleepingLocationCheckEvent's answer (DEFAULT: the bed block is there), and
         * fireSleepingTimeCheck's ALLOW / DENY replaces !isDaytime */
        int loc = mods_event_sleep_check(1, &p->e, p->bed_x, p->bed_y, p->bed_z);
        int in_bed = loc > 0 || (loc == 0 && w && bed && bs_block(world_get_state(w, p->bed_x, p->bed_y, p->bed_z)) == bed);
        if (!in_bed) sv_wake_player(sp, 1, 0);                                  /* wakeUpPlayer(true, true, false) */
        else {
            int t = mods_event_sleep_check(0, &p->e, p->bed_x, p->bed_y, p->bed_z);
            if (t < 0 || (t == 0 && w && w->skylight_subtracted < 4)) sv_wake_player(sp, 0, 1);   /* (false, true, true) */
        }
    } else if (p->sleep_timer > 0 && ++p->sleep_timer >= 110) {
        p->sleep_timer = 0;
    }
}

/* NetHandlerPlayServer.update */
void sv_player_tick(ServerPlayer *sp) {
    if (!sp->c || !sp->p) return;
    /* captureCurrentPosition + EntityPlayerMP.onUpdateEntity; the movement itself is applied by server_play.c */
    sp->first_good[0] = sp->last_good[0] = sp->p->e.posX;
    sp->first_good[1] = sp->last_good[1] = sp->p->e.posY;
    sp->first_good[2] = sp->last_good[2] = sp->p->e.posZ;
    sv_capture_ridden(sp);
    /* EntityPlayerMP.onUpdate, which WorldServer.tickPlayers runs for the players in World.playerEntities - so not
     * for one the End's exit portal took out (remove_player_from_world): no digging, no spectator camera */
    int in_world = !sp->removed_from_world;
    if (in_world) {
        sv_dig_tick(sp);   /* EntityPlayerMP.onUpdate: interactionManager.updateBlockRemoving() first */
        /* then --respawnInvulnerabilityTicks and its own hurtResistantTime countdown - a second one beside
         * EntityLivingBase.onEntityUpdate's (player_server_tick), so a player's hit immunity lasts 10 ticks */
        sp->respawn_invulnerability_ticks--;
        if (sp->p->e.hurtResistantTime > 0) sp->p->e.hurtResistantTime--;
    }
    sv_player_portal_tick(sp);
    if (in_world) sv_spectator_tick(sp);
    sv_player_sync(sp);
    sp->network_tick_count++;
    sp->last_move_packets = sp->move_packets;
    /* NetHandlerPlayServer.update: hanging in the air without flight allowed for more than 80 ticks */
    if (sp->floating) {
        if (++sp->floating_ticks > 80) {
            sv_warn("%s was kicked for floating too long!", sp->name);
            sv_disconnect_tr(sp->c, "multiplayer.disconnect.flying");
            return;
        }
    } else {
        sp->floating_ticks = 0;
    }
    if (sp->lowest_ridden && sp->vehicle_floating) {
        if (++sp->vehicle_floating_ticks > 80) {
            sv_warn("%s was kicked for floating a vehicle too long!", sp->name);
            sv_disconnect_tr(sp->c, "multiplayer.disconnect.flying");
            return;
        }
    } else {
        sp->vehicle_floating = 0;
        sp->vehicle_floating_ticks = 0;
    }
    int64_t now = (int64_t)(net_time() * 1000.0);
    if (now - sp->keepalive_time >= 15000) {
        if (sp->keepalive_pending) {
            sv_disconnect_tr(sp->c, "disconnect.timeout");
            return;
        }
        sp->keepalive_pending = 1;
        sp->keepalive_time = now;
        sp->keepalive_key = now;
        Buf b = {0};
        pw_i64(&b, sp->keepalive_key);
        sv_pkt(sp, SP_KEEP_ALIVE, &b);
    }
    if (sp->chat_spam > 0) sp->chat_spam--;
    if (sp->item_drop_threshold > 0) sp->item_drop_threshold--;
    if (sp->last_active > 0 && g_server.player_idle_timeout > 0 &&
        now - sp->last_active > (int64_t)g_server.player_idle_timeout * 60000)
        sv_disconnect_tr(sp->c, "multiplayer.disconnect.idling");
    /* the open container's detectAndSendChanges is EntityPlayerMP.onUpdate's, run with the world's entities
     * (server_net.c sv_tick_world), after the pickups */
    sv_progress_tick(sp);
    {
        /* captureCurrentPosition / onUpdateEntity / setPositionAndRotation(firstGood): whatever the server-side
         * travel moved, the player is put back; only its motion is kept */
        Entity *pe = &sp->p->e;
        double gx = pe->posX, gy = pe->posY, gz = pe->posZ;
        player_server_tick(sp->p);   /* EntityPlayerMP.onUpdateEntity -> EntityPlayer.onUpdate (player.c) */
        /* the rest of EntityPlayer.onUpdate / onLivingUpdate (the effects counting down, the cooldowns, the items
         * it walks into) is run by the world's entity loop for everybody in it (entity.c); a player the End's exit
         * portal took out of the world is in no entity loop, but onUpdateEntity is NetHandlerPlayServer.update's
         * and goes on while the credits run */
        if (sp->p && sp->removed_from_world) entity_player_tick_extras(sp->p);
        if (sp->p && (pe->posX != gx || pe->posY != gy || pe->posZ != gz))
            entity_net_set_position_and_rotation(pe, gx, gy, gz, pe->rotationYaw, pe->rotationPitch);
    }
    sv_sync_effects(sp);
    sv_sync_boss_bars(sp);
    sv_player_sleep_tick(sp);
}

void sv_players_tick(void) {
    for (int i = g_server.player_count - 1; i >= 0; i--) sv_player_tick(g_server.players[i]);
    /* PlayerList.onTick: everyone's latency once playerPingIndex passes 600 (every 601 ticks) */
    if (++g_server.player_ping_index > 600) {
        sv_broadcast_player_list_latency();
        g_server.player_ping_index = 0;
    }
}

/* ------------------------------------------------------------------ respawning and changing dimension
 *
 * Both end in the same place: the EntityPlayerMP leaves one WorldServer, joins another (or the same one at a new
 * position), the client is told with SPacketRespawn - which makes it throw its WorldClient away - and everything
 * the join sequence sends about a world is sent again. The two differ in what decides the destination:
 * recreatePlayerEntity uses the bed / world spawn, changePlayerDimension uses the coordinate scaling and the
 * Teleporter.
 *
 * Vanilla builds a brand new EntityPlayerMP and copies the old one into it (copyFrom), keeping the entity id. The
 * Player here is kept instead and reset in place, which is the same thing on the wire: the id does not change and
 * the client rebuilds its own EntityPlayerSP from SPacketRespawn either way. */

int sv_player_in_world(const ServerPlayer *sp, const World *w) {
    return sp && sp->p && w && sp->p->e.world == w && !sp->removed_from_world;
}

/* World.removeEntity for an EntityPlayerMP, which is what the End's exit portal does to it (changeDimension):
 * removePassengers / dismountRidingEntity, setDead, playerEntities.remove (updateAllPlayersSleepingFlag works the
 * list out afresh here: server_all_players_asleep) and onEntityRemoved -> EntityTracker.untrack, whose
 * removeFromTrackedPlayers makes every entry forget the player (without destroy packets to it) and whose own entry
 * goes with an SPacketDestroyEntities to everybody who was tracking it; WorldServer.onEntityRemoved drops it from
 * entitiesById. Nothing else: EntityPlayerMP.world, dimension and position stay, so do its PlayerChunkMap entry
 * and its place in the PlayerList, and NetHandlerPlayServer.update goes on calling onUpdateEntity for it. What the
 * world did for it stops - WorldServer.tickPlayers' EntityPlayerMP.onUpdate (the open container's
 * detectAndSendChanges, the entityRemoveQueue), mobs and the dragon finding it, selectors, the boss bars - until
 * recreatePlayerEntity puts it in the overworld. A second call (it stands in the portal, so every tick's
 * collisions ask again) changes nothing. */
static void remove_player_from_world(ServerPlayer *sp, World *w) {
    Player *p = sp->p;
    if (!w || sp->removed_from_world) return;
    entity_remove_passengers(&p->e);
    if (p->e.riding) entity_dismount(&p->e);
    p->e.isDead = 1;
    sv_track_player_removed(sp, w);
    world_remove_entity_ptr(w, &p->e);
    sp->removed_from_world = 1;
}

/* the work shared by both: take the player out of `from`, put it into `to`, and move the server's per-world views
 * (EntityTracker, PlayerChunkMap) with it.
 *
 * `from` may have let the player go already (remove_player_from_world: the End exit, whose respawn lands here),
 * as recreatePlayerEntity's untrack and removeEntityDangerously find it gone in vanilla: the tracker has no entry
 * left to destroy and world_remove_entity_ptr finds nothing to take out, so nothing happens twice. The chunk map
 * is the one view World.removeEntity left alone, and it is let go of here. */
static void move_player_between_worlds(ServerPlayer *sp, World *from, World *to) {
    Player *p = sp->p;
    if (from) {
        sv_track_player_removed(sp, from);
        sv_chunkmap_remove_player(sp, from);
        world_remove_entity_ptr(from, &p->e);
    }
    sp->removed_from_world = 0;
    p->e.world = to;
    p->e.dimension = to->dimension;
    p->e.isDead = 0;
    /* recreatePlayerEntity / changePlayerDimension both leave the client with a brand new WorldClient, so the
     * destroy queue of the world it just left has nothing left to name (EntityPlayerMP.entityRemoveQueue is a
     * field of the new EntityPlayerMP in vanilla, and therefore empty) */
    sp->remove_queue_count = 0;
    /* World.spawnEntity waits for prepare_player, once the player stands where it arrives */
}

/* PlayerList.updateTimeAndWeatherForPlayer */
static void update_time_and_weather(ServerPlayer *sp, World *w) {
    sv_send_world_border_init(sp);
    sv_send_time(sp, w);
    sv_send_spawn_position(sp, w);
    /* worldServer.isRaining() (the strength, not WorldInfo's flag), getRainStrength(1.0f), getThunderStrength(1.0f):
     * the thunder strength is scaled by the rain's. A Nether or End keeps what it was given at load (sv_world_open). */
    if ((double)w->rain_strength > 0.2) {
        sv_send_game_state(sp, 1, 0.0f);
        sv_send_game_state(sp, 7, w->rain_strength);
        sv_send_game_state(sp, 8, w->thunder_strength * w->rain_strength);
    }
}

/* PlayerList.preparePlayer + ChunkProviderServer.provideChunk for the chunk the player lands in, with the
 * WorldServer.spawnEntity that goes with it in both callers (transferEntityToWorld's after placeInPortal,
 * recreatePlayerEntity's after addPlayer).
 *
 * The spawn comes last, at the position the player arrives at: World.onEntityAdded -> EntityTracker.track makes
 * its entry there and tests every player against it. Spawned where it left from - as the player used to be, in
 * move_player_between_worlds - the entry carried the old dimension's coordinates, nobody near the arrival point
 * was shown the player, and nothing tested them again until it had moved four blocks. */
static void prepare_player(ServerPlayer *sp, World *to) {
    sv_chunkmap_add_player(sp);
    /* World.spawnEntity with the id it already had: the client knows this player by that id and nothing about the
     * respawn changes it (EntityPlayerMP.setEntityId in recreatePlayerEntity) */
    world_add_entity_id(to, &sp->p->e, sp->p->e.id);
    sv_track_player_added(sp);
    world_get_chunk(to, floor_i(sp->p->e.posX) >> 4, floor_i(sp->p->e.posZ) >> 4);
}

/* PlayerList.recreatePlayerEntity(player, 0, false): the death screen's "Respawn" button.
 *
 * end_exit is EntityPlayerMP.queuedEndExit - leaving the End through the exit portal rather than dying - which
 * lands in the same code with the inventory kept (recreatePlayerEntity's conqueredEnd = true). */
void sv_respawn(ServerPlayer *sp, int end_exit) {
    if (!sp || !sp->p || !sp->c) return;
    Player *p = sp->p;
    World *from = p->e.world;
    /* a dead player is always recreated in dimension 0, and the bed spawn is validated against that world */
    World *to = sv_world_open(0);
    if (!to) { sv_disconnect_tr(sp->c, "multiplayer.disconnect.generic"); return; }
    sv_window_close(sp, 0);                          /* closeContainer: the container's world is about to go */
    move_player_between_worlds(sp, from, to);
    /* the new EntityPlayerMP starts with invulnerableDimensionChange false; the End exit had set it on the old one */
    sp->invulnerable_dimension_change = 0;
    sp->respawn_invulnerability_ticks = 60;            /* and respawnInvulnerabilityTicks 60 */
    if (end_exit) {
        /* conqueredEnd: the player keeps what it is carrying and is put at the world spawn (or its bed) */
        sp->queued_end_exit = 0;
        p->dead = 0;
        p->e.health = p->e.health > 0.0f ? p->e.health : 20.0f;
        p->e.isDead = 0;
    } else {
        /* a new EntityPlayerMP: copyFrom keeps lastPortalPos, lastPortalVec and teleportDirection only for keepEverything */
        p->e.have_last_portal = 0;
    }
    /* EntityPlayer.getBedSpawnLocation with its "tile.bed.notValid" fallback, the world-spawn search, the XP and
     * inventory rules of copyFrom, and the "move up out of anything solid" loop - all of it is player_respawn,
     * which single player has been running since before there was a server */
    int had_bed = p->has_spawn;
    player_respawn(p);
    p->sb_last_set = 0;   /* the new EntityPlayerMP's last...Score fields start from MIN_VALUE again */
    sv_player_set_game_type(sp, p->game_type);       /* setPlayerGameTypeBasedOnOther, before the packets below */
    /* recreatePlayerEntity: a bed that is no longer there is SPacketChangeGameState(0), which is what makes the
     * client print "tile.bed.notValid" (player_respawn's own status hook only serves the local player) */
    if (had_bed && !p->has_spawn) sv_send_game_state(sp, 0, 0.0f);
    sv_send_respawn(sp, to->dimension, to);
    sv_set_player_location(sp, p->e.posX, p->e.posY, p->e.posZ, p->e.rotationYaw, p->e.rotationPitch, 0);
    sv_send_spawn_position(sp, to);
    sv_send_experience(sp);
    update_time_and_weather(sp, to);
    sv_update_permission_level(sp);
    prepare_player(sp, to);
    /* EntityPlayerMP.copyFrom's last line: ForgeEventFactory.onPlayerClone(new, old, wasDeath). The engine keeps one
     * player, so to a Lua listener the two are the same entity; the Forge layer hands its handlers the view of the
     * player as it was and a new one from here on, as Forge's recreatePlayerEntity does. Posted once the player is
     * in its world again, where the new view can see it. */
    mods_event_player_clone(&p->e, &p->e, !end_exit);
    sv_window_init(sp);                              /* addSelfToInternalCraftingInventory */
    sv_window_send_all(sp);
    /* setHealth(getHealth()) - the change detection starts again, so the next tick sends health and food */
    sp->last_health = -1.0e8f;
    sp->last_food = -1;
    sp->last_experience = -1;
    sp->last_xp_total = -1;
    sp->last_caps = -1;
    sv_send_effects(sp);
    sv_log("%s respawned at (%.1f, %.1f, %.1f)", sp->name, p->e.posX, p->e.posY, p->e.posZ);
    mods_event_player_respawn(sp->name, sp->p ? &sp->p->e : NULL, end_exit);   /* PlayerRespawnEvent */
}

/* EntityPlayerMP.changeDimension + PlayerList.changePlayerDimension + transferEntityToWorld. */
void sv_change_dimension(ServerPlayer *sp, int dim) { sv_change_dimension_ex(sp, dim, 1); }

/* place = 0 is Forge's changeDimension(dim, teleporter) with a mod's own ITeleporter: the player arrives at the
 * scaled coordinates with no portal search, and the teleporter's placeEntity (run by the front end afterwards) puts
 * it where it wants */
/* transferEntityToWorld's clamp: 16 blocks inside the destination world's border */
void sv_change_dimension_ex(ServerPlayer *sp, int dim, int place) {
    if (!sp || !sp->p || !sp->c) return;
    Player *p = sp->p;
    World *from = p->e.world;
    if (!from) return;
    /* EntityPlayerMP.changeDimension's first line: ForgeHooks.onTravelToDimension */
    if (!mods_event_travel_dimension(&p->e, dim)) return;
    int old_dim = from->dimension;
    /* EntityPlayerMP.changeDimension: asking for dimension 1 while in it means "leave the End". The player leaves
     * the End's world there and then (World.removeEntity: nobody sees it standing in the portal while the credits
     * run, and nothing in the End can reach it), but goes nowhere yet: the credits are a client screen, so the
     * server only sends the game-state packet that opens them and waits for the CPacketClientStatus(PERFORM_RESPAWN)
     * that follows (recreatePlayerEntity, sv_respawn). invulnerableDimensionChange is changeDimension's first line,
     * and only a teleport confirmation clears it (processPlayer ignores the player while queuedEndExit is set), so
     * nothing hurts it meanwhile, /kill included. The host is an ordinary loopback client and comes this way too. */
    if (old_dim == 1 && dim == 1) {
        sp->invulnerable_dimension_change = 1;
        remove_player_from_world(sp, from);
        if (!sp->queued_end_exit) {
            sp->queued_end_exit = 1;
            sv_send_game_state(sp, 4, p->seen_credits ? 0.0f : 1.0f);
            p->seen_credits = 1;
        }
        return;
    }
    if (dim == old_dim) return;
    World *to = sv_world_open(dim);
    if (!to) {
        /* allow-nether=false, or the dimension could not be opened: vanilla's DimensionManager simply has no
         * world to hand back and the travel does not happen */
        sv_log("%s tried to travel to dimension %d, which this server does not host", sp->name, dim);
        return;
    }
    sp->invulnerable_dimension_change = 1;
    sv_window_close(sp, 1);
    float yaw = p->e.rotationYaw;
    double x = p->e.posX, y = p->e.posY, z = p->e.posZ;

    /* changePlayerDimension sends SPacketRespawn before the entity is moved, with the NEW dimension id and the
     * world the player is still standing in - which is what the client needs to rebuild its WorldClient */
    p->e.dimension = dim;
    sv_send_respawn(sp, dim, from);
    sv_update_permission_level(sp);
    move_player_between_worlds(sp, from, to);

    /* PlayerList.transferEntityToWorld, which branches on the dimension the entity is going to (it has already
     * been set above) and uses the one it came from only for the two tests vanilla uses it for */
    if (dim == -1) {                                  /* into the Nether: 8:1, kept inside its world border */
        x = border_clamp_x(to, x / 8.0);
        z = border_clamp_z(to, z / 8.0);
        entity_set_location_and_angles(&p->e, x, p->e.posY, z, p->e.rotationYaw, p->e.rotationPitch);
    } else if (dim == 0) {                            /* out of it: 1:8 */
        /* Forge scales by the two providers' movement factors instead, and a mod dimension's is 1 (only the
         * Nether's is 8), so from a mod dimension the coordinates are kept; from a vanilla one this is vanilla */
        double f = old_dim == -1 || old_dim == 0 || old_dim == 1 ? 8.0 : 1.0;
        x = border_clamp_x(to, x * f);
        z = border_clamp_z(to, z * f);
        entity_set_location_and_angles(&p->e, x, p->e.posY, z, p->e.rotationYaw, p->e.rotationPitch);
    } else if (dim == 1) {
        /* the End: getSpawnPoint when coming from the End, else WorldProviderEnd.getSpawnCoordinate (100, 50, 0) */
        if (old_dim == 1) { int sx, sy, sz; world_spawn_point(to, &sx, &sy, &sz); x = sx; y = sy; z = sz; }
        else { x = 100.0; y = 50.0; z = 0.0; }
        entity_set_location_and_angles(&p->e, x, y, z, 90.0f, 0.0f);
    } else {
        /* A mod dimension (mods.h). Vanilla has no case for one; Forge scales by the providers' movement
         * factors (1 for a mod dimension from anywhere but the Nether) and then places the player with the
         * destination's default Teleporter - vanilla's, which finds or builds a Nether portal, as below. Before
         * this branch existed a mod dimension fell into the End's and the player was put down at (100, 50, 0),
         * in chunks nobody had asked for. */
        if (old_dim == -1) { x = border_clamp_x(to, x * 8.0); z = border_clamp_z(to, z * 8.0); }
        entity_set_location_and_angles(&p->e, x, p->e.posY, z, p->e.rotationYaw, p->e.rotationPitch);
    }
    /* "placing": skipped only when the player came from the End. Teleporter.placeInPortal builds the obsidian
     * platform when the destination is the End, and finds or makes a portal otherwise (dimension.c). */
    if (!place)
        world_request_chunks(to, floor_i(p->e.posX) >> 4, floor_i(p->e.posZ) >> 4, 1, 64);
    else if (old_dim != 1) {
        x = clampd((double)(int)x, -29999872.0, 29999872.0);
        z = clampd((double)(int)z, -29999872.0, 29999872.0);
        entity_set_location_and_angles(&p->e, x, p->e.posY, z, p->e.rotationYaw, p->e.rotationPitch);
        /* the search loads or generates every chunk within 128 blocks first, as vanilla's does; then the chunks
         * around where the player ended up */
        dimension_place_in_portal(to, &p->e, yaw);
        world_request_chunks(to, floor_i(p->e.posX) >> 4, floor_i(p->e.posZ) >> 4, 1, 64);
    }
    else if (dim != -1 && dim != 0 && dim != 1)
        world_request_chunks(to, floor_i(p->e.posX) >> 4, floor_i(p->e.posZ) >> 4, 1, 64);
    /* lastPortalPos / lastPortalVec / teleportDirection stay as they are (the same EntityPlayerMP travels on) */
    p->portal.time_until_portal = entity_portal_cooldown(&p->e);

    prepare_player(sp, to);
    sv_set_player_location(sp, p->e.posX, p->e.posY, p->e.posZ, p->e.rotationYaw, p->e.rotationPitch, 0);
    sv_send_abilities(sp);
    update_time_and_weather(sp, to);
    sv_window_init(sp);                              /* syncPlayerInventory */
    sv_window_send_all(sp);
    sv_send_effects(sp);
    /* changeDimension's last three lines: the change detection is reset so health, food and XP go out again */
    sp->last_experience = -1;
    sp->last_xp_total = -1;
    sp->last_health = -1.0e8f;
    sp->last_food = -1;
    sv_send_effect_packet(sp, 1032, 0, 0, 0, 0, 0);  /* SPacketEffect(1032): the portal travel sound */
    sv_log("%s moved from dimension %d to %d at (%.1f, %.1f, %.1f)", sp->name, old_dim, dim,
           p->e.posX, p->e.posY, p->e.posZ);
    mods_event_dimension_change(sp->name, &p->e, old_dim, dim);   /* PlayerChangedDimensionEvent */
}

/* portal.h: a seamless portal into another dimension carries a player there. The world change is a portal's
 * (changeDimension: SPacketRespawn, the move between the worlds, the abilities, time and weather, the inventory and
 * effects sent again, PlayerChangedDimensionEvent), but the player lands exactly where the portal's transform puts
 * it, looking where it says and still moving: no scaling by 8, no Nether portal searched for or built, no travel
 * sound. The client is told first (SC|ptravel) so it changes worlds without the "Downloading terrain" screen. */
void sv_portal_transfer_player(ServerPlayer *sp, World *to, const double pos[3], float yaw, float pitch,
                               const double motion[3]) {
    if (!sp || !sp->p || !sp->c || !to) return;
    Player *p = sp->p;
    World *from = p->e.world;
    if (!from || from == to) return;
    if (!mods_event_travel_dimension(&p->e, to->dimension)) return;
    int old_dim = from->dimension;
    uint8_t note = 1;
    sv_send_payload(sp, "SC|ptravel", &note, 1);
    sp->invulnerable_dimension_change = 1;
    sv_window_close(sp, 1);
    p->e.dimension = to->dimension;
    sv_send_respawn(sp, to->dimension, from);
    sv_update_permission_level(sp);
    move_player_between_worlds(sp, from, to);
    entity_set_location_and_angles(&p->e, pos[0], pos[1], pos[2], yaw, pitch);
    world_request_chunks(to, floor_i(pos[0]) >> 4, floor_i(pos[2]) >> 4, 1, 64);
    prepare_player(sp, to);
    sv_set_player_location(sp, pos[0], pos[1], pos[2], yaw, pitch, 0);
    sv_send_abilities(sp);
    update_time_and_weather(sp, to);
    sv_window_init(sp);
    sv_window_send_all(sp);
    sv_send_effects(sp);
    sp->last_experience = -1;
    sp->last_xp_total = -1;
    sp->last_health = -1.0e8f;
    sp->last_food = -1;
    /* the motion it went through with (SPacketEntityVelocity: the client's respawn zeroed its own) */
    p->e.motionX = motion[0]; p->e.motionY = motion[1]; p->e.motionZ = motion[2];
    Buf v = {0};
    double m[3] = {motion[0], motion[1], motion[2]};
    pw_varint(&v, p->e.id);
    for (int k = 0; k < 3; k++) {
        double c = m[k] < -3.9 ? -3.9 : m[k] > 3.9 ? 3.9 : m[k];
        pw_i16(&v, (int)(c * 8000.0));
    }
    sv_pkt(sp, SP_ENTITY_VELOCITY, &v);
    sv_log("%s went through a portal from dimension %d to %d at (%.1f, %.1f, %.1f)", sp->name, old_dim,
           to->dimension, pos[0], pos[1], pos[2]);
    mods_event_dimension_change(sp->name, &p->e, old_dim, to->dimension);
}

/* the same for any other entity of a server world: copied into the other world (EntityList.newEntity +
 * copyDataFromOld, as Entity.changeDimension does) where the transform puts it; the copy, or NULL when the journey
 * was cancelled */
Entity *sv_portal_transfer_entity(Entity *e, World *to, const double pos[3], float yaw, float pitch,
                                  const double motion[3]) {
    if (!g_server.running || !e || e->kind == ENT_PLAYER || e->isDead || !to) return NULL;
    World *from = e->world;
    if (!from || from == to || from->is_remote) return NULL;
    if (!mods_event_travel_dimension(e, to->dimension)) return NULL;
    if (e->riding) entity_dismount(e);
    entity_remove_passengers(e);
    Nbt *tag = entity_to_nbt(e, NULL);
    Entity *ne = NULL;
    if (tag) {
        nbt_remove(tag, "Dimension");
        nbt_remove(tag, "Passengers");
        ne = entity_create_from_nbt(to, tag, 0);
        nbt_free(tag);
    }
    if (ne) {
        ne->dimension = to->dimension;
        ne->portal_cooldown = e->portal_cooldown;
        entity_set_location_and_angles(ne, pos[0], pos[1], pos[2], yaw, pitch);
        ne->motionX = motion[0]; ne->motionY = motion[1]; ne->motionZ = motion[2];
        world_get_chunk(to, floor_i(pos[0]) >> 4, floor_i(pos[2]) >> 4);
        world_add_entity(to, ne);
    }
    e->isDead = 1;
    from->update_entity_tick = 0;
    to->update_entity_tick = 0;
    return ne;
}

/* NetHandlerPlayServer.handleSpectate after the target is found: the spectator is put where the entity is - by a
 * teleport in the same world, and in another one by the hand-made world change handleSpectate does itself
 * (SPacketRespawn with the old world's difficulty and terrain type, the player taken out of one entity list and
 * into the other, preparePlayer, setPositionAndUpdate, updateTimeAndWeatherForPlayer and syncPlayerInventory -
 * no portal, no abilities packet, no effects and no travel sound, unlike a portal's changeDimension). */
void sv_spectate_teleport(ServerPlayer *sp, Entity *target) {
    Player *p = sp->p;
    World *from = p->e.world;
    World *to = target->world;
    if (!from || !to) return;
    if (from == to) {
        sv_set_player_location(sp, target->posX, target->posY, target->posZ, target->rotationYaw, target->rotationPitch, 0);
        return;
    }
    sv_window_close(sp, 0);
    p->e.dimension = to->dimension;
    sv_send_respawn(sp, to->dimension, from);
    sv_update_permission_level(sp);
    move_player_between_worlds(sp, from, to);
    entity_set_location_and_angles(&p->e, target->posX, target->posY, target->posZ, target->rotationYaw, target->rotationPitch);
    prepare_player(sp, to);
    sv_set_player_location(sp, target->posX, target->posY, target->posZ, p->e.rotationYaw, p->e.rotationPitch, 0);
    update_time_and_weather(sp, to);
    sv_window_init(sp);                              /* syncPlayerInventory: sendContainerToPlayer */
    sv_window_send_all(sp);
    sp->last_health = -1.0e8f;                       /* setPlayerHealthUpdated */
    sv_send_held_item(sp);
}

/* WorldServer.updateWeather's broadcasts. World.updateWeather (world_tick) has just moved the strengths, so
 * prev_rain_strength is what isRaining read before it: a change of either strength goes to the players in that
 * dimension (sendPacketToAllPlayersInDimension), and rain starting or stopping to every player, as vanilla sends it. */
void sv_weather_broadcast(World *w) {
    if (!g_server.running || !w) return;
    int was = (double)w->prev_rain_strength > 0.2, is = (double)w->rain_strength > 0.2;   /* World.isRaining */
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p) continue;
        World *pw = sp->p->e.world;
        int here = pw && pw->dimension == w->dimension;
        if (here && w->prev_rain_strength != w->rain_strength) sv_send_game_state(sp, 7, w->rain_strength);
        if (here && w->prev_thunder_strength != w->thunder_strength) sv_send_game_state(sp, 8, w->thunder_strength);
        if (was != is) {
            sv_send_game_state(sp, was ? 2 : 1, 0.0f);
            sv_send_game_state(sp, 7, w->rain_strength);
            sv_send_game_state(sp, 8, w->thunder_strength);
        }
    }
}
